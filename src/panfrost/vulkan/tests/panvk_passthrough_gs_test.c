/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 内部直通几何着色器的离线编译单测。
 *
 * 用例直接在 NIR 上生成（与应用无关，没有 SPIR-V）：点、线、三角形、带流输出，
 * 外加两种邻接图元（邻接时只输出中间属于图元的顶点）。每个用例走驱动同序的降低
 * （panvk_nir_lower_gs，内部调 poly 拆四段），按 v10 把四段各编一遍，断言：
 *   1. 输入与输出图元、顶点数、调用次数与非空流掩码；
 *   2. 邻接时取的是哪几个输入顶点；
 *   3. 带流输出时着色器与 poly 都看到流输出信息；
 *   4. 各段编出非空二进制（静态形状的主 GS 允许为空，绘制时按 main == NULL 不派发）。
 *
 * 另有一个用例取开发板的顶点着色器（SPIR-V 嵌入，见 poly_shaders/）：顶点着色器
 * 带流输出、不写位置、没有几何着色器，核对键的输出位、流输出的偏移、rast 段里的
 * 捕获写与这次绘制的 rast 段发不发（test_xfb_vs_without_position）。
 *
 * test_xfb_clip_cull_distances 取捕获裁剪距离与剔除距离的顶点着色器（一份是开发板
 * 的 SPIR-V），核对流输出表指向顶点着色器实际写这两种距离的位置与分量。
 *
 * test_vs_chain_criteria 不编译着色器：核对绘制时绑不绑直通几何着色器与编译时编不编
 * 顶点着色器软件变体两个判据对得上。
 *
 * 运行时的参数缓冲地址与两个光栅化动态状态在这里用固定值代替（同
 * panvk_nir_lower_poly_test.c），离线编译只看指令降干净了、码编得出来。
 */
// 文档：VK-GTS-XFB

#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "compiler/glsl_types.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop
#include "compiler/nir/nir_xfb_info.h"
#include "compiler/shader_enums.h"
#include "compiler/spirv/nir_spirv.h"
#include "panfrost/compiler/pan_compiler.h"
#include "panfrost/compiler/pan_nir.h"
#include "util/bitscan.h"

#include "poly/nir/poly_nir.h"

#include "panvk_clip_cull.h"
#include "panvk_cmd_gs_params.h"
#include "panvk_cmd_tess_params.h"
#include "panvk_nir_lower_gs.h"
#include "panvk_nir_lower_poly.h"
#include "panvk_passthrough_gs.h"
#include "panvk_tess.h"
#include "panvk_vs_sidefx.h"

#include "poly_shaders/xfb_clip_2_cull_6_spv.h"
#include "poly_shaders/xfb_clip_and_cull_1_spv.h"
#include "poly_shaders/xfb_culldistance_7_spv.h"
#include "poly_shaders/xfb_fuzz_2_level_array_vec4_spv.h"

/* 本开发板的 GPU_ID（arch 10、PROD 0x6、VER 0x700） */
#define BOARD_GPU_ID 0xa8670005u
#define GPU_ARCH     10u

static int failures;

/* 没有 16 位 varying 的键：下面这些用例的顶点着色器输出全是 32 位。 */
static const struct panvk_io16_slots no_io16 = {0, 0};

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 统计地址按驱动同一个算式降；flags 全开，与运行时打开全部统计时同形。 */
static bool
lower_stat_query_for_test(nir_builder *b, nir_intrinsic_instr *intr,
                          UNUSED void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_stat_query_address_poly)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def *addr = panvk_nir_stat_query_address(
      b, nir_imm_int64(b, 0x30000000ull), nir_imm_int(b, 0x7ff),
      nir_intrinsic_base(intr), nir_imm_int(b, 1));
   nir_def_replace(&intr->def, addr);
   return true;
}

static bool
substitute_viewport(nir_builder *b, nir_intrinsic_instr *intr, UNUSED void *data)
{
   b->cursor = nir_before_instr(&intr->instr);

   switch (intr->intrinsic) {
   case nir_intrinsic_load_viewport_scale:
      nir_def_replace(&intr->def, nir_imm_vec3(b, 1.0f, 1.0f, 1.0f));
      return true;
   case nir_intrinsic_load_viewport_offset:
      nir_def_replace(&intr->def, nir_imm_vec3(b, 0.0f, 0.0f, 0.0f));
      return true;
   default:
      return false;
   }
}

/* 代替驱动里的 panvk_lower_sysvals：参数缓冲地址与两个动态状态用固定值。 */
static void
substitute_sysvals_for_test(nir_shader *s)
{
   nir_inline_sysval(s, nir_intrinsic_load_vertex_param_buffer_poly,
                     0x10000000ull);
   nir_inline_sysval(s, nir_intrinsic_load_geometry_param_buffer_poly,
                     0x20000000ull);
   nir_inline_sysval(s, nir_intrinsic_load_provoking_last, 0);
   nir_inline_sysval(s, nir_intrinsic_load_rasterization_stream, 0);
   nir_inline_sysval(s, nir_intrinsic_load_first_vertex, 0);
   nir_inline_sysval(s, nir_intrinsic_load_base_instance, 0);
   nir_inline_sysval(s, nir_intrinsic_load_noperspective_varyings_pan, 0);

   nir_shader_intrinsics_pass(s, lower_stat_query_for_test,
                              nir_metadata_control_flow, NULL);
   nir_shader_intrinsics_pass(s, substitute_viewport, nir_metadata_control_flow,
                              NULL);
}

/* 按 v10 编一遍，返回二进制字节数。静态形状的主 GS 允许为空。 */
static unsigned
compile_v10(nir_shader *s, bool allow_empty, const char *where)
{
   struct pan_compile_inputs inputs = {
      .gpu_id = BOARD_GPU_ID,
      .gpu_variant = 0,
   };
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;

   pan_postprocess_nir(s, BOARD_GPU_ID);
   substitute_sysvals_for_test(s);
   pan_shader_compile(s, &inputs, &binary, &info);

   unsigned size = util_dynarray_num_elements(&binary, uint8_t);

   CHECK(allow_empty || size > 0, "%s: compiled to an empty binary", where);

   util_dynarray_fini(&binary);

   return size;
}

/* 收集 load_per_vertex_input 的顶点号操作数（邻接时只取中间几个顶点）。 */
static void
collect_input_vertices(nir_shader *s, unsigned *num, unsigned *const verts)
{
   *num = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic != nir_intrinsic_load_per_vertex_input)
               continue;

            if (!nir_src_is_const(intr->src[0]))
               continue;

            unsigned vert = nir_src_as_uint(intr->src[0]);

            bool seen = false;

            for (unsigned i = 0; i < *num; i++)
               seen |= verts[i] == vert;

            if (!seen && *num < 8)
               verts[(*num)++] = vert;
         }
      }
   }
}

/* prim 是 MESA_PRIM_PATCHES 的用例（没有细分的补丁列表直送流输出）每个补丁的控制
 * 点数；其余用例不读。 */
static unsigned case_patch_vertices;

/* 一个用例：prim 是分解后的输入图元。xfb 为真时带一个流输出的输出项。trace 为真
 * 时按 RK_GS_XFB_TRACE 打开的形态拆四段：rast 段多出写记录的内存写，四段仍要编得
 * 出来。 */
static void
test_case_traced(enum mesa_prim prim, enum mesa_prim expected_out,
                 uint64_t outputs, bool xfb, bool trace, const char *name)
{
   /* 键与流输出信息都按"最多一个流输出项"留空间：MSVC 不支持边长数组。 */
   union {
      struct panvk_passthrough_gs_key key;
      uint8_t bytes[sizeof(struct panvk_passthrough_gs_key) +
                    sizeof(nir_xfb_output_info)];
   } key_mem;
   union {
      nir_xfb_info info;
      uint8_t bytes[sizeof(nir_xfb_info) + sizeof(nir_xfb_output_info)];
   } xfb_mem = {0};
   uint16_t xfb_stride[MAX_XFB_BUFFERS] = {0};

   nir_xfb_info *xfb_info = &xfb_mem.info;

   if (xfb) {
      xfb_info->buffers_written = 1;
      xfb_info->streams_written = 1;
      xfb_info->buffers[0].stride = 48;
      xfb_info->buffers[0].varying_count = 1;
      xfb_info->buffer_to_stream[0] = 0;
      xfb_info->output_count = 1;
      xfb_info->outputs[0] = (nir_xfb_output_info){
         .buffer = 0,
         .offset = 0,
         .location = VARYING_SLOT_VAR0,
         .component_mask = 0xf,
      };

      /* 键里的步长与驱动保存的 xfb_stride 一样，按真实 xfb_info 的字节步长 /4。 */
      for (unsigned i = 0; i < MAX_XFB_BUFFERS; i++)
         xfb_stride[i] = (uint16_t)(xfb_info->buffers[i].stride / 4);
   }

   panvk_passthrough_gs_key_init(&key_mem.key, prim, outputs, no_io16, 0, 0,
                                 xfb ? xfb_info : NULL, xfb_stride);
   if (prim == MESA_PRIM_PATCHES)
      key_mem.key.patch_vertices = (uint8_t)case_patch_vertices;

   /* 补丁每个控制点作一个点输出：输入与输出都是控制点数个顶点。 */
   const unsigned want_in = prim == MESA_PRIM_PATCHES
                               ? case_patch_vertices
                               : mesa_vertices_per_prim(prim);
   const unsigned want_out = prim == MESA_PRIM_PATCHES
                                ? case_patch_vertices
                                : mesa_vertices_per_prim(expected_out);

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "%s", name);

   panvk_nir_passthrough_gs(&b, &key_mem.key);

   CHECK(b.shader->info.stage == MESA_SHADER_GEOMETRY,
         "%s: stage %u", name, b.shader->info.stage);
   CHECK(b.shader->info.gs.input_primitive == prim,
         "%s: input primitive %u, want %u", name,
         b.shader->info.gs.input_primitive, prim);
   CHECK(b.shader->info.gs.output_primitive == expected_out,
         "%s: output primitive %u, want %u", name,
         b.shader->info.gs.output_primitive, expected_out);
   CHECK(b.shader->info.gs.vertices_in == want_in,
         "%s: vertices_in %u, want %u", name, b.shader->info.gs.vertices_in,
         want_in);
   CHECK(b.shader->info.gs.vertices_out == want_out,
         "%s: vertices_out %u, want %u", name, b.shader->info.gs.vertices_out,
         want_out);
   CHECK(b.shader->info.gs.invocations == 1, "%s: invocations %u", name,
         b.shader->info.gs.invocations);
   CHECK(b.shader->info.gs.active_stream_mask == 1,
         "%s: active_stream_mask 0x%x", name,
         b.shader->info.gs.active_stream_mask);
   CHECK(b.shader->info.outputs_written == outputs,
         "%s: outputs_written 0x%" PRIx64 ", want 0x%" PRIx64, name,
         b.shader->info.outputs_written, outputs);

   if (xfb) {
      CHECK(b.shader->xfb_info != NULL, "%s: no transform feedback info", name);
      CHECK(b.shader->info.has_transform_feedback_varyings,
            "%s: has_transform_feedback_varyings is false", name);
      CHECK(b.shader->xfb_info != NULL &&
               b.shader->xfb_info->output_count == 1,
            "%s: transform feedback outputs %u", name,
            b.shader->xfb_info ? b.shader->xfb_info->output_count : 0);
      for (unsigned i = 0; i < MAX_XFB_BUFFERS; i++) {
         CHECK(b.shader->info.xfb_stride[i] == xfb_stride[i],
               "%s: xfb_stride[%u] %u, want %u", name, i,
               b.shader->info.xfb_stride[i], xfb_stride[i]);
      }
   } else {
      CHECK(b.shader->xfb_info == NULL, "%s: unexpected transform feedback",
            name);
      CHECK(!b.shader->info.has_transform_feedback_varyings,
            "%s: has_transform_feedback_varyings is true without XFB", name);
   }

   /* 邻接图元只输出属于图元的顶点：线取第 1、2 个，三角形取第 0、2、4 个。补丁
    * 依次输出每个控制点（收集最多 8 个顶点号，控制点数不超过 8 时核）。 */
   if (mesa_prim_has_adjacency(prim) ||
       (prim == MESA_PRIM_PATCHES && case_patch_vertices <= 8)) {
      unsigned num, verts[8];
      const unsigned start = prim == MESA_PRIM_LINES_ADJACENCY ? 1 : 0;
      const unsigned step = prim == MESA_PRIM_TRIANGLES_ADJACENCY ? 2 : 1;

      collect_input_vertices(b.shader, &num, verts);

      CHECK(num == b.shader->info.gs.vertices_out,
            "%s: %u input vertices for %u output vertices", name, num,
            b.shader->info.gs.vertices_out);

      for (unsigned i = 0; i < num; i++) {
         const unsigned want = start + i * step;

         CHECK(verts[i] == want,
               "%s: output vertex %u reads input vertex %u, want %u", name, i,
               verts[i], want);
      }
   }

   /* 走驱动同序的降低：拆四段，四段各自检查后编译。 */
   struct panvk_gs_nir segs;

   CHECK(panvk_nir_lower_gs_traced(b.shader, &segs, trace),
         "%s: panvk_nir_lower_gs failed", name);
   CHECK(segs.rast != NULL && segs.pre != NULL,
         "%s: poly did not create the rast and pre-GS programs", name);
   CHECK(segs.info.xfb == xfb, "%s: poly xfb %d, want %d", name, segs.info.xfb,
         xfb);
   CHECK((segs.count != NULL) == (segs.info.count_words > 0),
         "%s: count segment %p with count_words %u", name, (void *)segs.count,
         segs.info.count_words);

   const bool static_shape = segs.info.shape != POLY_GS_SHAPE_DYNAMIC_INDEXED;

   const unsigned main_size = compile_v10(b.shader, static_shape, name);

   /* 静态形状的主 GS 被 poly 折成空二进制，绘制时按空二进制跳过派发。 */
   CHECK(!static_shape || main_size == 0,
         "%s: static-shape main GS compiled to %u bytes, want empty", name,
         main_size);

   if (segs.count != NULL)
      compile_v10(segs.count, false, "count");

   compile_v10(segs.pre, false, "pre-gs");

   if (segs.rast != NULL) {
      /* rast 是 poly 新建的硬件 VS，编译前再预处理一遍（与驱动同序）。 */
      pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
      compile_v10(segs.rast, false, "rast");
   }

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(b.shader);
}

/* pre-GS 里形如 (x, 0, 0, 0) 的 32 位 vec4 常量有几个。poly 建 pre-GS 时把
 * poly_pre_gs 的函数体内联进来（libpoly 生成的构建函数），参数里的
 * static_count（每次调用发出的图元数，每流一个分量；本用例只有流 0）是一条
 * nir_imm_ivec4，不经优化原样留在 pre-GS 里。同一程序里其余 vec4 常量是
 * buffer_to_stream (0,0,0,0)、count_index (-1,-1,-1,-1)、stride (24,0,0,0) 与
 * output_end (16,0,0,0)，与 (1,0,0,0)、(3,0,0,0) 不会混淆。 */
static unsigned
count_vec4_x000(nir_shader *pre, uint32_t x)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, pre) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_load_const)
               continue;
            nir_load_const_instr *lc = nir_instr_as_load_const(instr);
            if (lc->def.num_components != 4 || lc->def.bit_size != 32)
               continue;
            if (lc->value[0].u32 == x && lc->value[1].u32 == 0 &&
                lc->value[2].u32 == 0 && lc->value[3].u32 == 0)
               n++;
         }
      }
   }
   return n;
}

/* 按 pre-GS 的记账算一次绘制写进流输出缓冲的顶点数（poly 的 poly_pre_gs）：
 * 放得下的整图元数是 poly_xfb_buffer_prims_fit 的结果，写的图元数取它与提交的
 * 图元数中较小的一个，写的顶点数（xfb_verts，也是偏移推进的顶点数）是图元数乘
 * 每图元顶点数。 */
static uint32_t
xfb_written_vertices(uint32_t size_B, uint32_t stride_B, uint32_t output_end_B,
                     uint32_t vertices_per_prim, uint32_t submitted_prims)
{
   const uint32_t fit = poly_xfb_buffer_prims_fit(size_B, 0, stride_B,
                                                  output_end_B,
                                                  vertices_per_prim);

   return MIN2(fit, submitted_prims) * vertices_per_prim;
}

/* 建一个带流输出的补丁直通几何着色器（每个控制点一个点，步长 24，VAR0 的 4 个
 * 分量写在偏移 0），经 poly 拆段，回 pre-GS 里 static_count 为 (per_patch,0,0,0)
 * 与 (patch_vertices,0,0,0) 的常量个数。internal 为假时模拟应用的几何着色器以
 * 补丁为输入。 */
static void
patch_xfb_pre_gs_counts(unsigned patch_vertices, bool internal,
                        const char *name, unsigned *per_patch,
                        unsigned *per_point)
{
   union {
      struct panvk_passthrough_gs_key key;
      uint8_t bytes[sizeof(struct panvk_passthrough_gs_key) +
                    sizeof(nir_xfb_output_info)];
   } key_mem;
   union {
      nir_xfb_info info;
      uint8_t bytes[sizeof(nir_xfb_info) + sizeof(nir_xfb_output_info)];
   } xfb_mem = {0};
   uint16_t xfb_stride[MAX_XFB_BUFFERS] = {0};

   *per_patch = 0;
   *per_point = 0;

   xfb_mem.info.buffers_written = 1;
   xfb_mem.info.streams_written = 1;
   xfb_mem.info.buffers[0].stride = 24;
   xfb_mem.info.buffers[0].varying_count = 1;
   xfb_mem.info.output_count = 1;
   xfb_mem.info.outputs[0] = (nir_xfb_output_info){
      .buffer = 0,
      .offset = 0,
      .location = VARYING_SLOT_VAR0,
      .component_mask = 0xf,
   };
   xfb_stride[0] = 24 / 4;

   panvk_passthrough_gs_key_init(
      &key_mem.key, MESA_PRIM_PATCHES,
      BITFIELD64_BIT(VARYING_SLOT_POS) | BITFIELD64_BIT(VARYING_SLOT_VAR0),
      no_io16, 0, 0, &xfb_mem.info, xfb_stride);
   key_mem.key.patch_vertices = patch_vertices;

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "%s", name);
   panvk_nir_passthrough_gs(&b, &key_mem.key);
   CHECK(b.shader->info.internal, "%s: passthrough GS is not internal", name);
   b.shader->info.internal = internal;

   struct panvk_gs_nir segs;

   CHECK(panvk_nir_lower_gs(b.shader, &segs), "%s: panvk_nir_lower_gs failed",
         name);
   CHECK(segs.info.patch_vertices == patch_vertices,
         "%s: poly_gs_info patch_vertices %u, want %u", name,
         segs.info.patch_vertices, patch_vertices);
   CHECK(segs.pre != NULL, "%s: no pre-GS program", name);
   if (segs.pre != NULL) {
      *per_patch = count_vec4_x000(segs.pre, 1);
      *per_point = count_vec4_x000(segs.pre, patch_vertices);
   }

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(b.shader);
}

/* 补丁直送流输出的流输出记账。D3D11.3 功能规范 11.8.1.2："only complete patches
 * get written out; if there is not enough room to store a complete patch, it is
 * discarded"，同一规范的流输出一节"a given primitive is written only if there
 * is enough space for its entire contents"；Vulkan 规范 vertexpostproc.adoc 同样
 * 不写放不下的图元。WARP 实测按整补丁写或丢，SO_STATISTICS 按补丁计。
 *
 * 内部直通几何着色器把每个控制点作一个点发出，poly 的 pre-GS 按整补丁记账：每次
 * 调用记 1 块补丁（static_count = (1,0,0,0)、每图元顶点数是控制点数），不再出现
 * 按点记账的 (N,0,0,0)。应用的几何着色器以补丁为输入时照输出图元（点）记账。
 *
 * 写进缓冲的顶点数用 pre-GS 同一个算式核对，步长 24、输出末端 16（VAR0 的 4 个
 * 分量）：3 个控制点、缓冲剩 8 个顶点（192 字节）、提交 3 块 → 写 2 块 6 个顶点；
 * 4 个控制点、剩 7 个顶点、提交 2 块 → 写 1 块 4 个顶点；三角形列表、剩 8 个顶点、
 * 提交 3 个 → 写 2 个三角形 6 个顶点，与当前实现相同；同样的 3 控制点补丁按点记账时
 * 会写 8 个点（半块补丁）。gts_patch_so_full 的缓冲 120 字节（5 个顶点）、提交
 * 2 块 3 控制点补丁，声明写满 24 字节的步长（输出末端 24）→ 写 1 块 3 个顶点（探针在
 * WARP 上实测填充大小 72）。 */
static void
test_patch_xfb_patch_accounting(void)
{
   static const unsigned sizes[] = {3, 4, 32};

   for (unsigned i = 0; i < ARRAY_SIZE(sizes); i++) {
      char name[64];
      unsigned per_patch, per_point;

      snprintf(name, sizeof(name), "patch %u xfb patch accounting", sizes[i]);
      patch_xfb_pre_gs_counts(sizes[i], true, name, &per_patch, &per_point);
      CHECK(per_patch == 1 && per_point == 0,
            "%s: pre-GS static_count (1,0,0,0) appears %u time(s) and "
            "(%u,0,0,0) %u time(s), want 1 and 0 (per-patch accounting)",
            name, per_patch, sizes[i], per_point);
   }

   /* 应用的几何着色器以补丁为输入：照输出的点记账 */
   {
      unsigned per_patch, per_point;

      patch_xfb_pre_gs_counts(3, false, "app gs patch 3 point accounting",
                              &per_patch, &per_point);
      CHECK(per_point == 1 && per_patch == 0,
            "app gs patch 3: pre-GS static_count (3,0,0,0) appears %u time(s) "
            "and (1,0,0,0) %u time(s), want 1 and 0 (per-point accounting)",
            per_point, per_patch);
   }

   static const struct {
      const char *name;
      uint32_t size_B, output_end_B, vertices_per_prim, submitted;
      uint32_t want_vertices;
   } cases[] = {
      {"3-point patches, 8 vertices left", 8 * 24, 16, 3, 3, 6},
      {"4-point patches, 7 vertices left", 7 * 24, 16, 4, 2, 4},
      {"triangles, 8 vertices left", 8 * 24, 16, 3, 3, 6},
      {"3-point patches counted as points", 8 * 24, 16, 1, 9, 8},
      {"gts_patch_so_full", 120, 24, 3, 2, 3},
      {"3-point patches, buffer of 2 vertices", 2 * 24, 16, 3, 3, 0},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const uint32_t got =
         xfb_written_vertices(cases[i].size_B, 24, cases[i].output_end_B,
                              cases[i].vertices_per_prim, cases[i].submitted);

      CHECK(got == cases[i].want_vertices,
            "xfb accounting, %s: %u vertices written, want %u", cases[i].name,
            got, cases[i].want_vertices);
   }
}

static void
test_case(enum mesa_prim prim, enum mesa_prim expected_out, uint64_t outputs,
          bool xfb, const char *name)
{
   test_case_traced(prim, expected_out, outputs, xfb, false, name);
}

/* clip=2、cull=1：两项按合在一起的数组搬；同一个键的哈希与比较一致。 */
static void
test_clip_cull_key(void)
{
   /* 两个相同键，键与流输出信息都按"最多一个流输出项"留空间。 */
   union {
      struct panvk_passthrough_gs_key key;
      uint8_t bytes[sizeof(struct panvk_passthrough_gs_key) +
                    sizeof(nir_xfb_output_info)];
   } key_mem[2];
   union {
      nir_xfb_info info;
      uint8_t bytes[sizeof(nir_xfb_info) + sizeof(nir_xfb_output_info)];
   } xfb_mem = {0};
   const uint16_t xfb_stride[MAX_XFB_BUFFERS] = {12, 0, 0, 0};
   const uint64_t outputs = BITFIELD64_BIT(VARYING_SLOT_POS) |
                            BITFIELD64_BIT(VARYING_SLOT_CLIP_DIST0);

   xfb_mem.info.buffers_written = 1;
   xfb_mem.info.streams_written = 1;
   xfb_mem.info.buffers[0].stride = 48;
   xfb_mem.info.buffers[0].varying_count = 1;
   xfb_mem.info.buffer_to_stream[0] = 0;
   xfb_mem.info.output_count = 1;
   xfb_mem.info.outputs[0] = (nir_xfb_output_info){
      .buffer = 0,
      .offset = 4,
      .location = VARYING_SLOT_VAR1,
      .component_mask = 0x3,
   };

   for (unsigned i = 0; i < 2; i++)
      panvk_passthrough_gs_key_init(&key_mem[i].key, MESA_PRIM_TRIANGLES,
                                    outputs, no_io16, 2, 1, &xfb_mem.info,
                                    xfb_stride);

   CHECK(panvk_passthrough_gs_key_hash(&key_mem[0].key) ==
            panvk_passthrough_gs_key_hash(&key_mem[1].key),
         "clip/cull key: hash differs for identical keys");
   CHECK(panvk_passthrough_gs_key_equal(&key_mem[0].key, &key_mem[1].key),
         "clip/cull key: identical keys compare unequal");

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "pass gs clip cull");

   panvk_nir_passthrough_gs(&b, &key_mem[0].key);

   CHECK(b.shader->info.clip_distance_array_size == 2,
         "clip/cull: clip_distance_array_size %u, want 2",
         b.shader->info.clip_distance_array_size);
   CHECK(b.shader->info.cull_distance_array_size == 1,
         "clip/cull: cull_distance_array_size %u, want 1",
         b.shader->info.cull_distance_array_size);

   CHECK(b.shader->xfb_info != NULL, "clip/cull: no transform feedback info");

   if (b.shader->xfb_info != NULL) {
      const nir_xfb_output_info *out = &b.shader->xfb_info->outputs[0];

      CHECK(out->buffer == 0, "clip/cull: output buffer %u, want 0",
            out->buffer);
      CHECK(out->offset == 4, "clip/cull: output offset %u, want 4",
            out->offset);
      CHECK(out->location == VARYING_SLOT_VAR1,
            "clip/cull: output location %u, want %u", out->location,
            VARYING_SLOT_VAR1);
      CHECK(out->component_mask == 0x3,
            "clip/cull: output component mask 0x%x, want 0x3",
            out->component_mask);
      CHECK(b.shader->xfb_info->buffers[0].varying_count == 1,
            "clip/cull: buffer 0 varying count %u, want 1",
            b.shader->xfb_info->buffers[0].varying_count);
   }

   ralloc_free(b.shader);
}

/* 顶点段写了剔除距离时，插值量在 PANVK_CULL_INSIDE_SLOT0/1（BOUNDING_BOX0/1）。
 * 直通着色器要把这两个槽与 CULL_DIST0 一起原样搬，片元着色器的剔除判断读的是
 * 它们；剔掉的话 rast 段不写，片元端读到 0，整块图元都被当成在外侧。 */
static void
test_cull_inside_slots_moved(void)
{
   union {
      struct panvk_passthrough_gs_key key;
      uint8_t bytes[sizeof(struct panvk_passthrough_gs_key) +
                    sizeof(nir_xfb_output_info)];
   } key_mem;
   const uint16_t xfb_stride[MAX_XFB_BUFFERS] = {0};
   const uint64_t outputs = BITFIELD64_BIT(VARYING_SLOT_POS) |
                            BITFIELD64_BIT(VARYING_SLOT_CULL_DIST0) |
                            BITFIELD64_BIT(PANVK_CULL_INSIDE_SLOT0);

   panvk_passthrough_gs_key_init(&key_mem.key, MESA_PRIM_TRIANGLES, outputs,
                                 no_io16, 0, 3, NULL, xfb_stride);

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "pass gs cull inside");

   panvk_nir_passthrough_gs(&b, &key_mem.key);

   CHECK(b.shader->info.outputs_written == outputs,
         "cull inside: outputs_written 0x%" PRIx64 ", want 0x%" PRIx64,
         b.shader->info.outputs_written, outputs);

   unsigned inside_stores = 0;

   nir_foreach_function_impl(impl, b.shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic == nir_intrinsic_store_output &&
                nir_intrinsic_io_semantics(intr).location ==
                   PANVK_CULL_INSIDE_SLOT0)
               inside_stores++;
         }
      }
   }

   /* 三个输出顶点，每个顶点的插值量槽按 vec4 逐分量搬 */
   CHECK(inside_stores == 3 * 4,
         "cull inside: %u stores to the inside slot, want 12", inside_stores);

   ralloc_free(b.shader);
}

/* 某个槽的读位宽与写位宽。want_load_bits 为 0 时只核对写。16 位槽按 16 位读写，
 * 其余槽按 32 位（panvk_io16.h）。 */
static void
check_slot_io(nir_shader *s, gl_varying_slot loc, unsigned want_load_bits,
              unsigned want_store_bits, nir_alu_type want_type,
              const char *name)
{
   unsigned loads = 0, stores = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic == nir_intrinsic_load_per_vertex_input &&
                nir_intrinsic_io_semantics(intr).location == loc) {
               loads++;
               CHECK(intr->def.bit_size == want_load_bits,
                     "%s: slot %u is read at %u bits, want %u", name, loc,
                     intr->def.bit_size, want_load_bits);
            } else if (intr->intrinsic == nir_intrinsic_store_output &&
                       nir_intrinsic_io_semantics(intr).location == loc) {
               stores++;
               CHECK(nir_src_bit_size(intr->src[0]) == want_store_bits,
                     "%s: slot %u is written at %u bits, want %u", name, loc,
                     nir_src_bit_size(intr->src[0]), want_store_bits);
               CHECK(nir_intrinsic_src_type(intr) == want_type,
                     "%s: slot %u is written with type 0x%x, want 0x%x", name,
                     loc, (unsigned)nir_intrinsic_src_type(intr),
                     (unsigned)want_type);
            }
         }
      }
   }

   CHECK(stores > 0, "%s: nothing is written to slot %u", name, loc);

   if (want_load_bits != 0)
      CHECK(loads > 0, "%s: slot %u is never read", name, loc);
}

/* 一个值直接或经由 vec 拼接、临时变量读写依赖 NaN 常数。poly 的 rast 段把逐分量的
 * 位置写先存进临时变量、再拼成 vec4 写输出，x 分量是 NaN；直通几何着色器自己写的是
 * 整份 NaN 常数。 */
static bool
def_has_nan(nir_shader *s, nir_def *def, unsigned depth)
{
   if (def == NULL || depth == 0)
      return false;

   nir_instr *parent = nir_def_instr(def);

   if (parent->type == nir_instr_type_load_const) {
      nir_load_const_instr *lc = nir_instr_as_load_const(parent);

      for (unsigned i = 0; i < def->num_components; i++) {
         if (isnan(lc->value[i].f32))
            return true;
      }

      return false;
   }

   if (parent->type == nir_instr_type_alu) {
      nir_alu_instr *alu = nir_instr_as_alu(parent);

      for (unsigned i = 0; i < nir_op_infos[alu->op].num_inputs; i++) {
         if (def_has_nan(s, alu->src[i].src.ssa, depth - 1))
            return true;
      }

      return false;
   }

   if (parent->type != nir_instr_type_intrinsic)
      return false;

   nir_intrinsic_instr *intr = nir_instr_as_intrinsic(parent);

   if (intr->intrinsic != nir_intrinsic_load_deref)
      return false;

   nir_variable *var = nir_intrinsic_get_var(intr, 0);

   if (var == NULL)
      return false;

   /* 找写这个临时变量的 store，看来源里有没有 NaN。 */
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *store = nir_instr_as_intrinsic(instr);

            if (store->intrinsic != nir_intrinsic_store_deref ||
                nir_intrinsic_get_var(store, 0) != var)
               continue;

            if (def_has_nan(s, store->src[1].ssa, depth - 1))
               return true;
         }
      }
   }

   return false;
}

/* 数一个程序里写位置的次数，以及其中来源里有 NaN 的次数。 */
static void
check_position_nan(nir_shader *s, unsigned *stores, unsigned *nan_stores)
{
   *stores = 0;
   *nan_stores = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_output ||
                nir_intrinsic_io_semantics(intr).location != VARYING_SLOT_POS)
               continue;

            (*stores)++;

            if (def_has_nan(s, intr->src[0].ssa, 6))
               (*nan_stores)++;
         }
      }
   }
}

/* 顶点（或域）着色器不写位置时，直通几何着色器给每个输出顶点
 * 补一个 NaN 位置。输入取开发板 np1 / np4 的形态（explicit_declarations 的顶点
 * 着色器只做一次原子加、不写位置，见 vk-one/np1.qpa 与 np4.qpa）：输出位里没有
 * 位置。补位置之后 rast 段有一份合法位置（位置 FIFO 不空，tiler 不报
 * DATA_INVALID_FAULT），NaN 位置又被光栅化器丢弃，图元一个都不产生。 */
static void
test_no_position_nan(void)
{
   union {
      struct panvk_passthrough_gs_key key;
      uint8_t bytes[sizeof(struct panvk_passthrough_gs_key) +
                    sizeof(nir_xfb_output_info)];
   } key_mem;
   const uint16_t xfb_stride[MAX_XFB_BUFFERS] = {0};

   /* np1 / np4：只写存储缓冲，输出位为空。 */
   panvk_passthrough_gs_key_init(&key_mem.key, MESA_PRIM_TRIANGLES, 0, no_io16,
                                 0, 0, NULL, xfb_stride);

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "pass gs no position");

   panvk_nir_passthrough_gs(&b, &key_mem.key);

   /* 位置补进输出位；输入位不变（不从顶点输出缓冲读位置）。 */
   CHECK(b.shader->info.outputs_written == BITFIELD64_BIT(VARYING_SLOT_POS),
         "no position: outputs_written 0x%" PRIx64 ", want only the position",
         b.shader->info.outputs_written);
   CHECK(b.shader->info.inputs_read == 0,
         "no position: inputs_read 0x%" PRIx64 ", want 0",
         b.shader->info.inputs_read);

   /* 三个输出顶点各一个位置写，来源是 NaN。 */
   unsigned pos_stores = 0, pos_nan = 0;

   check_position_nan(b.shader, &pos_stores, &pos_nan);
   CHECK(pos_stores == 3, "no position: %u position stores, want 3",
         pos_stores);
   CHECK(pos_nan == 3, "no position: %u of %u position stores come from NaN",
         pos_nan, pos_stores);

   /* 走 poly 的降低：rast 段写位置，来源里有 NaN，光栅化器据此丢弃全部图元。 */
   struct panvk_gs_nir segs;

   CHECK(panvk_nir_lower_gs(b.shader, &segs),
         "no position: panvk_nir_lower_gs failed");
   CHECK(segs.rast != NULL, "no position: poly did not create the rast program");

   unsigned rast_pos = 0, rast_nan = 0;

   if (segs.rast != NULL)
      check_position_nan(segs.rast, &rast_pos, &rast_nan);

   CHECK(rast_pos > 0, "no position: the rast program writes no position");
   CHECK(rast_nan > 0,
         "no position: none of the %u position stores in the rast program come "
         "from NaN", rast_pos);

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(b.shader);
}

/* 顶点着色器写 16 位向量的槽：直通几何着色器按 16 位读、按 16 位写，rast 段再收窄
 * 回 16 位；其余槽按 32 位。格式取顶点着色器硬件变体 varying 输出表的两种形状
 * （CTS 16 位浮点与整数向量子组），掩码由 panvk_io16_slots_from_varyings 算出。
 * 两种着色器一律按 32 位搬时，这两个槽的写位宽会是 32。 */
static void
test_io16(void)
{
   const struct pan_shader_varying varyings[] = {
      {.location = VARYING_SLOT_VAR0, .format = PIPE_FORMAT_R16G16B16A16_FLOAT},
      {.location = VARYING_SLOT_VAR1, .format = PIPE_FORMAT_R16G16_FLOAT},
      {.location = VARYING_SLOT_VAR2, .format = PIPE_FORMAT_R32G32B32A32_FLOAT},
   };
   const struct panvk_io16_slots io16 =
      panvk_io16_slots_from_varyings(varyings, ARRAY_SIZE(varyings));

   CHECK(io16.slots == (BITFIELD64_BIT(VARYING_SLOT_VAR0) |
                        BITFIELD64_BIT(VARYING_SLOT_VAR1)),
         "io16: slots 0x%" PRIx64 ", want VAR0 and VAR1", io16.slots);
   /* 顶点阶段的表把 16 位输出一律记成浮点（pan_nir_collect_varyings.c 的 auto32
    * 判断），后端写 varying 时 16 位一律用 F16 格式，所以两类是同一组槽。 */
   CHECK(io16.float_slots == (BITFIELD64_BIT(VARYING_SLOT_VAR0) |
                              BITFIELD64_BIT(VARYING_SLOT_VAR1)),
         "io16: float slots 0x%" PRIx64 ", want VAR0 and VAR1", io16.float_slots);

   const uint64_t outputs = BITFIELD64_BIT(VARYING_SLOT_POS) |
                            BITFIELD64_BIT(VARYING_SLOT_VAR0) |
                            BITFIELD64_BIT(VARYING_SLOT_VAR1) |
                            BITFIELD64_BIT(VARYING_SLOT_VAR2);
   const uint16_t xfb_stride[MAX_XFB_BUFFERS] = {0};
   union {
      struct panvk_passthrough_gs_key key;
      uint8_t bytes[sizeof(struct panvk_passthrough_gs_key) +
                    sizeof(nir_xfb_output_info)];
   } key_mem, other_mem;

   panvk_passthrough_gs_key_init(&key_mem.key, MESA_PRIM_TRIANGLES, outputs,
                                 io16, 0, 0, NULL, xfb_stride);
   panvk_passthrough_gs_key_init(&other_mem.key, MESA_PRIM_TRIANGLES, outputs,
                                 no_io16, 0, 0, NULL, xfb_stride);

   CHECK(!panvk_passthrough_gs_key_equal(&key_mem.key, &other_mem.key),
         "io16: keys with and without the 16-bit slots compare equal");
   CHECK(panvk_passthrough_gs_key_hash(&key_mem.key) !=
            panvk_passthrough_gs_key_hash(&other_mem.key),
         "io16: keys with and without the 16-bit slots hash the same");

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "pass gs io16");

   panvk_nir_passthrough_gs(&b, &key_mem.key);

   check_slot_io(b.shader, VARYING_SLOT_VAR0, 16, 16, nir_type_float16,
                 "pass gs io16");
   check_slot_io(b.shader, VARYING_SLOT_VAR1, 16, 16, nir_type_float16,
                 "pass gs io16");
   check_slot_io(b.shader, VARYING_SLOT_VAR2, 32, 32, nir_type_uint32,
                 "pass gs io16");
   check_slot_io(b.shader, VARYING_SLOT_POS, 32, 32, nir_type_uint32,
                 "pass gs io16");

   /* 走驱动同序的降低：16 位的写被放宽成 32 位交给 poly，rast 段写硬件 varying 时
    * 按掩码收窄回 16 位，其余槽写 32 位浮点。 */
   struct panvk_gs_nir segs;

   CHECK(panvk_nir_lower_gs(b.shader, &segs),
         "io16: panvk_nir_lower_gs failed");

   if (segs.rast != NULL) {
      check_slot_io(segs.rast, VARYING_SLOT_VAR0, 0, 16, nir_type_float16,
                    "pass gs io16 rast");
      check_slot_io(segs.rast, VARYING_SLOT_VAR1, 0, 16, nir_type_float16,
                    "pass gs io16 rast");
      check_slot_io(segs.rast, VARYING_SLOT_VAR2, 0, 32, nir_type_float32,
                    "pass gs io16 rast");
   }

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(b.shader);
}

/* 一个键：生成直通几何着色器、拆段、核对点大小按 32 位搬、编译 rast 段。
 * outputs 是域着色器软件变体写进顶点输出缓冲的输出位（键的输出位就取它）。 */
static void
run_point_size_key(uint64_t outputs, struct panvk_io16_slots io16,
                   const char *name)
{
   const uint16_t xfb_stride[MAX_XFB_BUFFERS] = {0};
   union {
      struct panvk_passthrough_gs_key key;
      uint8_t bytes[sizeof(struct panvk_passthrough_gs_key) +
                    sizeof(nir_xfb_output_info)];
   } key_mem;

   panvk_passthrough_gs_key_init(&key_mem.key, MESA_PRIM_TRIANGLES, outputs, io16,
                                 0, 0, NULL, xfb_stride);

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "%s", name);

   panvk_nir_passthrough_gs(&b, &key_mem.key);

   /* 生成器按 32 位搬点大小。 */
   check_slot_io(b.shader, VARYING_SLOT_PSIZ, 32, 32, nir_type_uint32, name);

   struct panvk_gs_nir segs;

   CHECK(panvk_nir_lower_gs(b.shader, &segs), "%s: lower_gs failed", name);

   if (segs.rast != NULL) {
      /* rast 段按 32 位写点大小：后端随后夹取并收窄成 f16。 */
      check_slot_io(segs.rast, VARYING_SLOT_PSIZ, 0, 32, nir_type_float32, name);

      /* 一般 varying 的 16 位槽照旧按 16 位写。 */
      if (outputs & BITFIELD64_BIT(VARYING_SLOT_VAR0))
         check_slot_io(segs.rast, VARYING_SLOT_VAR0, 0, 16, nir_type_float16,
                       name);

      pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
      compile_v10(segs.rast, false, name);
   }

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(b.shader);
}

/* 域着色器声明点模式、自己写 gl_PointSize、又写内存时，细分链之后的直通几何着色器
 * 搬 gl_PointSize。域着色器硬件变体的 varying 表把点大小记成 16 位（后端把点大小收窄
 * 成 f16），软件变体写进顶点输出缓冲的却是 32 位浮点，所以键里要去掉这一位
 * （panvk_poly_buffer_io16_slots）。不去掉时 rast 段先把点大小收窄成 16 位，后端随后
 * 的 nir_lower_point_size 用 32 位常量夹取，触发 nir_builder 的位宽断言（开发板实测：
 * 同一用例里写 gl_PointSize 的那份域着色器以 0xC0000409 中止）。
 *
 * 两种键都核对：开发板实际出现的是只含点大小的键（软件变体只写点大小），另一种带
 * 一般 varying，用来核对 16 位槽照旧按 16 位搬。
 */
static void
test_point_size(void)
{
   const struct pan_shader_varying psiz_only[] = {
      {.location = VARYING_SLOT_PSIZ, .format = PIPE_FORMAT_R16_FLOAT},
   };
   const struct pan_shader_varying mixed[] = {
      {.location = VARYING_SLOT_PSIZ, .format = PIPE_FORMAT_R16_FLOAT},
      {.location = VARYING_SLOT_VAR0, .format = PIPE_FORMAT_R16G16_FLOAT},
      {.location = VARYING_SLOT_VAR1, .format = PIPE_FORMAT_R32_FLOAT},
   };
   const struct panvk_io16_slots from_hw =
      panvk_io16_slots_from_varyings(mixed, ARRAY_SIZE(mixed));
   const struct panvk_io16_slots io16 = panvk_poly_buffer_io16_slots(mixed);

   /* 硬件变体的表里点大小是 16 位；键里去掉它，一般 varying 的 16 位槽保留。 */
   CHECK(panvk_io16_slot_is16(VARYING_SLOT_PSIZ, from_hw),
         "psiz: the hardware variant's varying table does not mark the point "
         "size as 16-bit");
   CHECK(!panvk_io16_slot_is16(VARYING_SLOT_PSIZ, io16),
         "psiz: the point size is still a 16-bit slot");
   CHECK(panvk_io16_slot_is16(VARYING_SLOT_VAR0, io16) &&
            panvk_io16_slot_is_float(VARYING_SLOT_VAR0, io16),
         "psiz: the 16-bit float varying was dropped from the slot mask");
   CHECK(!panvk_io16_slot_is16(VARYING_SLOT_VAR1, io16),
         "psiz: the 32-bit varying is marked as a 16-bit slot");

   /* 开发板实际的键：软件变体只写点大小。 */
   run_point_size_key(BITFIELD64_BIT(VARYING_SLOT_PSIZ),
                      panvk_poly_buffer_io16_slots(psiz_only),
                      "pass gs psiz only");

   /* 点大小与一般 varying 一起搬：16 位槽照旧按 16 位。 */
   run_point_size_key(BITFIELD64_BIT(VARYING_SLOT_PSIZ) |
                         BITFIELD64_BIT(VARYING_SLOT_VAR0) |
                         BITFIELD64_BIT(VARYING_SLOT_VAR1),
                      io16, "pass gs psiz mixed");
}

static int
glsl_type_size_for_test(const struct glsl_type *type, UNUSED bool bindless)
{
   return glsl_count_attribute_slots(type, false);
}

/* 数一个程序里写全局内存的指令条数，并核对每条写的分量数。 */
static unsigned
count_global_stores(nir_shader *s, unsigned want_comps, const char *name)
{
   unsigned stores = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic != nir_intrinsic_store_global)
               continue;

            stores++;
            CHECK(nir_src_num_components(intr->src[0]) == want_comps,
                  "%s: a global store writes %u components, want %u", name,
                  nir_src_num_components(intr->src[0]), want_comps);
         }
      }
   }

   return stores;
}

/* 没有几何着色器、顶点着色器带流输出又不写位置的绘制，整条路按开发板
 * dEQP-VK.transform_feedback.fuzz.2_level_array.vec4.vertex 的着色器走一遍
 * （poly_shaders/xfb_fuzz_2_level_array_vec4.vert；开发板实测读回 64 字节全 0）。
 *
 * 开发板实测的块布局：Block { buffer = 0, offset = 0, size = 64 }，
 * var[0][0] { vec4, arraySize = 2, offset = 0, arrayStride = 16 }，
 * var[1][0] { vec4, arraySize = 2, offset = 32, arrayStride = 16 }。四个 vec4 各占
 * 一个输出位置，流输出的偏移是 0、16、32、48。
 *
 * 核对四件事：
 *   1. 顶点着色器的输出位是四个一般输出、没有位置；软件变体与硬件变体两条降低
 *      路径得到同一份输出位，软件变体把四个输出各写进顶点输出缓冲一次。
 *   2. 流输出信息的四项与开发板的布局相同，键里带着全部四个位置。
 *   3. 直通几何着色器经 poly 拆段后，rast 段有四条流输出的写（点图元每个图元一个
 *      顶点、四个输出），位置是补的 NaN。
 *   4. 这次绘制的 rast 段要发（panvk_gs_rast_needed）。流输出是 rast 段写的，不发
 *      就是开发板的全 0。
 */
static void
test_xfb_vs_without_position(void)
{
   const char *name = "xfb fuzz 2_level_array vec4";
   const struct spirv_to_nir_options opts = {
      .environment = NIR_SPIRV_VULKAN,
   };
   const uint64_t want_outputs = BITFIELD64_RANGE(VARYING_SLOT_VAR0, 4);

   nir_shader *vs = spirv_to_nir(
      xfb_fuzz_2_level_array_vec4_spv, XFB_FUZZ_2_LEVEL_ARRAY_VEC4_SPV_WORDS,
      NULL, 0, MESA_SHADER_VERTEX, "main", &opts,
      pan_get_nir_shader_compiler_options(GPU_ARCH));

   CHECK(vs != NULL, "%s: spirv_to_nir returned NULL", name);
   if (vs == NULL)
      return;

   /* 与 vk_spirv_to_nir 同序：内联、只留入口、把输出块拆成逐成员变量，再收集流
    * 输出信息。 */
   (void)nir_lower_variable_initializers(vs, nir_var_function_temp);
   (void)nir_lower_returns(vs);
   (void)nir_inline_functions(vs);
   (void)nir_opt_deref(vs);
   nir_remove_non_entrypoints(vs);
   (void)nir_lower_variable_initializers(vs, ~0);
   (void)nir_split_var_copies(vs);
   (void)nir_split_per_member_structs(vs);
   nir_shader_gather_xfb_info(vs);

   /* 与驱动的预处理和 panvk_lower_nir 同序：输出先写临时变量、末尾拷出，拷贝拆成
    * 逐元素的写，再收集输出位。 */
   (void)nir_lower_io_vars_to_temporaries(vs, nir_shader_get_entrypoint(vs),
                                          nir_var_shader_out);
   (void)nir_lower_global_vars_to_local(vs);
   (void)nir_split_var_copies(vs);
   (void)nir_lower_var_copies(vs);
   nir_shader_gather_info(vs, nir_shader_get_entrypoint(vs));

   CHECK(vs->info.outputs_written == want_outputs,
         "%s: the vertex shader writes outputs 0x%" PRIx64 ", want 0x%" PRIx64,
         name, vs->info.outputs_written, want_outputs);

   /* 流输出信息：四项，偏移 0、16、32、48，步长 64 字节。 */
   const nir_xfb_info *xfb = vs->xfb_info;

   CHECK(xfb != NULL && xfb->output_count == 4,
         "%s: %u transform feedback outputs, want 4", name,
         xfb ? xfb->output_count : 0);
   if (xfb == NULL || xfb->output_count != 4) {
      ralloc_free(vs);
      return;
   }

   CHECK(xfb->buffers_written == 1 && xfb->buffers[0].stride == 64,
         "%s: buffers written 0x%x, buffer 0 stride %u, want 0x1 and 64", name,
         xfb->buffers_written, xfb->buffers[0].stride);

   for (unsigned i = 0; i < 4; i++) {
      const nir_xfb_output_info *out = &xfb->outputs[i];

      CHECK(out->buffer == 0 && out->offset == i * 16 &&
               out->location == VARYING_SLOT_VAR0 + i &&
               out->component_mask == 0xf && out->component_offset == 0,
            "%s: transform feedback output %u is buffer %u offset %u location "
            "%u mask 0x%x component %u, want buffer 0 offset %u location %u "
            "mask 0xf component 0",
            name, i, out->buffer, out->offset, out->location,
            out->component_mask, out->component_offset, i * 16,
            VARYING_SLOT_VAR0 + i);
   }

   /* 驱动存在着色器上的那一份：dword 步长与流输出信息的副本。软件变体随后清掉
    * NIR 上的流输出信息，所以这里先拷。 */
   uint16_t xfb_stride[MAX_XFB_BUFFERS];
   union {
      nir_xfb_info info;
      uint8_t bytes[sizeof(nir_xfb_info) + 4 * sizeof(nir_xfb_output_info)];
   } xfb_mem;

   for (unsigned i = 0; i < MAX_XFB_BUFFERS; i++)
      xfb_stride[i] = (uint16_t)(xfb->buffers[i].stride / 4);

   memcpy(&xfb_mem, xfb, nir_xfb_info_size(4));

   /* 硬件变体与软件变体各用一份 NIR，都经驱动的 I/O 降低；软件变体再把输出写改成
    * 写顶点输出缓冲。 */
   nir_shader *hw = nir_shader_clone(NULL, vs);
   nir_shader *sw = vs;

   nir_assign_io_var_locations(hw, nir_var_shader_out);
   (void)nir_lower_io(hw, nir_var_shader_in | nir_var_shader_out,
                      glsl_type_size_for_test,
                      nir_lower_io_use_interpolated_input_intrinsics);

   nir_assign_io_var_locations(sw, nir_var_shader_out);
   (void)nir_lower_io(sw, nir_var_shader_in | nir_var_shader_out,
                      glsl_type_size_for_test,
                      nir_lower_io_use_interpolated_input_intrinsics);
   panvk_nir_lower_vs_sw_outputs(sw);

   CHECK(hw->info.outputs_written == want_outputs,
         "%s: the hardware variant writes outputs 0x%" PRIx64 ", want 0x%"
         PRIx64, name, hw->info.outputs_written, want_outputs);
   CHECK(sw->info.outputs_written == want_outputs,
         "%s: the software variant writes outputs 0x%" PRIx64 ", want 0x%"
         PRIx64, name, sw->info.outputs_written, want_outputs);
   CHECK(sw->xfb_info == NULL,
         "%s: the software variant still carries transform feedback info",
         name);

   const unsigned sw_stores = count_global_stores(sw, 4, "software variant");

   CHECK(sw_stores == 4,
         "%s: the software variant writes the vertex output buffer %u times, "
         "want 4", name, sw_stores);

   /* 键的输出位：软件变体写进顶点输出缓冲的那一份。 */
   const uint64_t outputs = panvk_internal_gs_source_outputs(
      sw->info.outputs_written, sw_stores > 0, hw->info.outputs_written);
   const bool writes_position =
      hw->info.outputs_written & BITFIELD64_BIT(VARYING_SLOT_POS);

   ralloc_free(hw);
   ralloc_free(sw);

   CHECK(outputs == want_outputs,
         "%s: key outputs 0x%" PRIx64 ", want 0x%" PRIx64, name, outputs,
         want_outputs);
   CHECK(!writes_position, "%s: the vertex shader writes the position", name);

   union {
      struct panvk_passthrough_gs_key key;
      uint8_t bytes[sizeof(struct panvk_passthrough_gs_key) +
                    4 * sizeof(nir_xfb_output_info)];
   } key_mem;

   /* 用例的管线是点列表、1 个顶点。 */
   panvk_passthrough_gs_key_init(&key_mem.key, MESA_PRIM_POINTS, outputs,
                                 no_io16, 0, 0, &xfb_mem.info, xfb_stride);

   for (unsigned i = 0; i < key_mem.key.xfb_info.output_count; i++) {
      const nir_xfb_output_info *out = &key_mem.key.xfb_info.outputs[i];

      CHECK(key_mem.key.outputs & BITFIELD64_BIT(out->location),
            "%s: the key does not move location %u captured at offset %u",
            name, out->location, out->offset);
   }

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "%s", name);

   panvk_nir_passthrough_gs(&b, &key_mem.key);

   CHECK(b.shader->info.inputs_read == want_outputs,
         "%s: the passthrough geometry shader reads inputs 0x%" PRIx64
         ", want 0x%" PRIx64, name, b.shader->info.inputs_read, want_outputs);
   CHECK(b.shader->xfb_info != NULL &&
            b.shader->xfb_info->output_count == 4 &&
            b.shader->info.xfb_stride[0] == 16,
         "%s: the passthrough geometry shader has %u transform feedback "
         "outputs and dword stride %u, want 4 and 16", name,
         b.shader->xfb_info ? b.shader->xfb_info->output_count : 0,
         b.shader->info.xfb_stride[0]);

   struct panvk_gs_nir segs;

   CHECK(panvk_nir_lower_gs(b.shader, &segs), "%s: panvk_nir_lower_gs failed",
         name);
   CHECK(segs.info.xfb, "%s: poly does not see the transform feedback", name);
   CHECK(segs.rast != NULL, "%s: poly did not create the rast program", name);

   if (segs.rast != NULL) {
      /* 捕获在 rast 段：每个输出顶点四条写，每条一个 vec4。 */
      const unsigned rast_stores = count_global_stores(segs.rast, 4, "rast");

      CHECK(rast_stores == 4,
            "%s: the rast program has %u transform feedback stores, want 4",
            name, rast_stores);

      unsigned rast_pos = 0, rast_nan = 0;

      check_position_nan(segs.rast, &rast_pos, &rast_nan);
      CHECK(rast_pos > 0 && rast_nan > 0,
            "%s: %u position stores in the rast program, %u from NaN; want "
            "the NaN position", name, rast_pos, rast_nan);
   }

   /* 不写位置，但带流输出：rast 段要发。 */
   CHECK(panvk_gs_rast_needed(writes_position, segs.info.xfb),
         "%s: the rast segment is not emitted, so nothing is captured (the "
         "64 bytes read back as zero)", name);

   compile_v10(segs.pre, false, "xfb fuzz pre-gs");

   if (segs.rast != NULL) {
      pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
      compile_v10(segs.rast, false, "xfb fuzz rast");
   }

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(b.shader);
}

/* 流输出缓冲里的一个 32 位字取自哪个输出位置的哪个分量。 */
struct xfb_word_source {
   uint8_t location;
   uint8_t component;
};

#define XFB_DISTANCE_MAX_WORDS 8

struct xfb_distance_case {
   const char *name;
   const uint32_t *words;
   unsigned word_count;
   /* 着色器声明的两种距离的个数。 */
   unsigned clip_count;
   unsigned cull_count;
   /* 每个顶点捕获的字数，以及按缓冲偏移排列的各字的来源。 */
   unsigned capture_words;
   struct xfb_word_source want[XFB_DISTANCE_MAX_WORDS];
};

/* 把流输出表展开成"缓冲 0 里第 n 个字取自哪个位置的哪个分量"。一项捕获
 * component_mask 里的各个分量，从 offset 起依次排。返回没有被任何一项覆盖、或被
 * 覆盖两次的字数。 */
static unsigned
xfb_expand_buffer0(const nir_xfb_info *xfb, struct xfb_word_source *map,
                   unsigned words)
{
   unsigned covered[XFB_DISTANCE_MAX_WORDS] = {0};
   unsigned bad = 0;

   for (unsigned i = 0; i < xfb->output_count; i++) {
      const nir_xfb_output_info *out = &xfb->outputs[i];
      unsigned word = out->offset / 4;

      if (out->buffer != 0)
         continue;

      u_foreach_bit(c, out->component_mask) {
         if (word >= words) {
            bad++;
            break;
         }

         map[word].location = out->location;
         map[word].component = (uint8_t)c;
         covered[word]++;
         word++;
      }
   }

   for (unsigned w = 0; w < words; w++)
      bad += covered[w] != 1;

   return bad;
}

/* 收集一个 I/O 已降低的程序写了哪些输出分量：written[位置] 的第 c 位表示写了第 c
 * 个分量。槽偏移不是常量的写计入返回值。 */
static unsigned
collect_written_components(nir_shader *s, uint8_t written[VARYING_SLOT_MAX])
{
   unsigned non_const = 0;

   memset(written, 0, VARYING_SLOT_MAX);

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic != nir_intrinsic_store_output)
               continue;

            const nir_src *offset = nir_get_io_offset_src(intr);

            if (!nir_src_is_const(*offset)) {
               non_const++;
               continue;
            }

            const unsigned slot = nir_intrinsic_io_semantics(intr).location +
                                  nir_src_as_uint(*offset);

            if (slot < VARYING_SLOT_MAX) {
               written[slot] |= (uint8_t)(nir_intrinsic_write_mask(intr)
                                          << nir_intrinsic_component(intr));
            }
         }
      }
   }

   return non_const;
}

/* 一个程序里全部全局内存写的分量数之和。 */
static unsigned
sum_global_store_components(nir_shader *s)
{
   unsigned comps = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic == nir_intrinsic_store_global)
               comps += nir_src_num_components(intr->src[0]);
         }
      }
   }

   return comps;
}

/* 顶点着色器把 gl_ClipDistance、gl_CullDistance 放进带 xfb_offset 的输出块，没有几何
 * 着色器：整条路按驱动的次序走一遍，核对流输出表指向的位置与分量就是顶点着色器写
 * 这个距离的位置与分量。
 *
 * 通用层在收集流输出表之前把剔除距离并进裁剪距离的数组（剔除距离排在裁剪距离
 * 后面），表里剔除距离的位置因此落在 CLIP_DIST0/1；驱动随后把剔除距离换回独立的
 * CULL_DIST0/1 槽。表不跟着换时，直通几何着色器的 rast 段按表去读 CLIP_DIST 槽里
 * 没有人写的分量，捕获到 0（开发板实测：xfb_clip_and_cull_1_131072 报
 * Failed at item 2 received:0 expected:6.10352e-05）。
 *
 * 核对四件事：
 *   1. 两种距离的个数与着色器声明的相同。
 *   2. 流输出表展开后，每个字的来源与着色器的块布局相同：第 i 个剔除距离取自
 *      CULL_DIST0 + i / 4 的第 i % 4 个分量，第 i 个裁剪距离取自 CLIP_DIST0 + i / 4
 *      的第 i % 4 个分量。
 *   3. 表里每个被捕获的分量，降低后的顶点着色器都写了它。
 *   4. 直通几何着色器的键搬了表里的每个位置；rast 段的捕获写合计的分量数等于每个
 *      顶点捕获的字数，各段编得出来。
 */
static void
run_xfb_distance_case(const struct xfb_distance_case *tc)
{
   const char *name = tc->name;
   const struct spirv_to_nir_options opts = {
      .environment = NIR_SPIRV_VULKAN,
   };

   nir_shader *vs = spirv_to_nir(
      tc->words, tc->word_count, NULL, 0, MESA_SHADER_VERTEX, "main", &opts,
      pan_get_nir_shader_compiler_options(GPU_ARCH));

   CHECK(vs != NULL, "%s: spirv_to_nir returned NULL", name);
   if (vs == NULL)
      return;

   /* 与 vk_spirv_to_nir 同序：内联、只留入口、把输出块拆成逐成员变量、删掉没用的
    * 变量，收集两种距离的个数并把两个数组合并，再收集流输出信息。 */
   (void)nir_lower_variable_initializers(vs, nir_var_function_temp);
   (void)nir_lower_returns(vs);
   (void)nir_inline_functions(vs);
   (void)nir_opt_copy_prop(vs);
   (void)nir_opt_constant_folding(vs);
   (void)nir_opt_deref(vs);
   nir_remove_non_entrypoints(vs);
   (void)nir_lower_variable_initializers(vs, ~0);
   (void)nir_split_var_copies(vs);
   (void)nir_split_per_member_structs(vs);
   nir_gather_clip_cull_distance_sizes_from_vars(vs);
   (void)nir_merge_clip_cull_distance_vars(vs);
   nir_shader_gather_xfb_info(vs);

   CHECK(vs->info.clip_distance_array_size == tc->clip_count &&
            vs->info.cull_distance_array_size == tc->cull_count,
         "%s: %u clip and %u cull distances, want %u and %u", name,
         vs->info.clip_distance_array_size, vs->info.cull_distance_array_size,
         tc->clip_count, tc->cull_count);

   /* 与驱动的预处理同序：输出先写临时变量、末尾拷出，拷贝拆成逐元素的写。 */
   (void)nir_lower_io_vars_to_temporaries(vs, nir_shader_get_entrypoint(vs),
                                          nir_var_shader_out);
   (void)nir_lower_global_vars_to_local(vs);
   (void)nir_split_var_copies(vs);
   (void)nir_lower_var_copies(vs);

   /* 驱动编顶点着色器的第一步：两种距离换成各自的 vec4 槽，再写剔除插值量。 */
   (void)panvk_nir_lower_clip_cull_distance_to_vec4s(vs);
   (void)panvk_nir_lower_vs_cull_distances(vs);
   nir_shader_gather_info(vs, nir_shader_get_entrypoint(vs));

   const nir_xfb_info *xfb = vs->xfb_info;

   CHECK(xfb != NULL, "%s: no transform feedback info", name);
   if (xfb == NULL) {
      ralloc_free(vs);
      return;
   }

   CHECK(xfb->buffers_written == 1 &&
            xfb->buffers[0].stride == tc->capture_words * 4,
         "%s: buffers written 0x%x, buffer 0 stride %u, want 0x1 and %u", name,
         xfb->buffers_written, xfb->buffers[0].stride, tc->capture_words * 4);

   /* 2. 表里每个字的来源。 */
   struct xfb_word_source got[XFB_DISTANCE_MAX_WORDS] = {0};
   const unsigned bad_words =
      xfb_expand_buffer0(xfb, got, tc->capture_words);

   CHECK(bad_words == 0,
         "%s: %u of the %u captured words are not covered exactly once by the "
         "transform feedback table", name, bad_words, tc->capture_words);

   for (unsigned w = 0; w < tc->capture_words; w++) {
      CHECK(got[w].location == tc->want[w].location &&
               got[w].component == tc->want[w].component,
            "%s: the word at byte offset %u is captured from location %u "
            "component %u, want location %u component %u", name, w * 4,
            got[w].location, got[w].component, tc->want[w].location,
            tc->want[w].component);
   }

   /* 每一项的 component_offset 是掩码里最低的分量：通用层按"offset 对应
    * component_offset 那个分量"换算偏移（nir_io_add_intrinsic_xfb_info）。 */
   for (unsigned i = 0; i < xfb->output_count; i++) {
      const nir_xfb_output_info *out = &xfb->outputs[i];

      CHECK(out->component_mask != 0 &&
               out->component_offset == (unsigned)ffs(out->component_mask) - 1,
            "%s: transform feedback output %u has component mask 0x%x and "
            "component offset %u", name, i, out->component_mask,
            out->component_offset);
   }

   /* 驱动存在着色器上的那一份：软件变体随后清掉 NIR 上的流输出信息，先拷。 */
   uint16_t xfb_stride[MAX_XFB_BUFFERS];
   union {
      nir_xfb_info info;
      uint8_t bytes[sizeof(nir_xfb_info) +
                    2 * XFB_DISTANCE_MAX_WORDS * sizeof(nir_xfb_output_info)];
   } xfb_mem;
   const unsigned xfb_count = xfb->output_count;

   CHECK(xfb_count <= 2 * XFB_DISTANCE_MAX_WORDS,
         "%s: %u transform feedback outputs do not fit the test's copy", name,
         xfb_count);
   if (xfb_count > 2 * XFB_DISTANCE_MAX_WORDS) {
      ralloc_free(vs);
      return;
   }

   for (unsigned i = 0; i < MAX_XFB_BUFFERS; i++)
      xfb_stride[i] = (uint16_t)(xfb->buffers[i].stride / 4);

   memcpy(&xfb_mem, xfb, nir_xfb_info_size(xfb_count));

   const uint8_t clip_count = vs->info.clip_distance_array_size;
   const uint8_t cull_count = vs->info.cull_distance_array_size;

   /* 硬件变体与软件变体各用一份 NIR，都经驱动的 I/O 降低。 */
   nir_shader *hw = nir_shader_clone(NULL, vs);
   nir_shader *sw = vs;

   nir_assign_io_var_locations(hw, nir_var_shader_out);
   (void)nir_lower_io(hw, nir_var_shader_in | nir_var_shader_out,
                      glsl_type_size_for_test,
                      nir_lower_io_use_interpolated_input_intrinsics);
   (void)nir_opt_constant_folding(hw);

   /* 3. 表里每个被捕获的分量，顶点着色器都写了。 */
   uint8_t written[VARYING_SLOT_MAX];
   const unsigned non_const = collect_written_components(hw, written);

   CHECK(non_const == 0,
         "%s: %u output stores of the vertex shader have a non-constant slot "
         "offset", name, non_const);

   for (unsigned w = 0; w < tc->capture_words; w++) {
      CHECK(got[w].location < VARYING_SLOT_MAX &&
               (written[got[w].location] & BITFIELD_BIT(got[w].component)),
            "%s: the word at byte offset %u is captured from location %u "
            "component %u, which the vertex shader does not write (it writes "
            "components 0x%x of that location)", name, w * 4, got[w].location,
            got[w].component,
            got[w].location < VARYING_SLOT_MAX ? written[got[w].location] : 0);
   }

   nir_assign_io_var_locations(sw, nir_var_shader_out);
   (void)nir_lower_io(sw, nir_var_shader_in | nir_var_shader_out,
                      glsl_type_size_for_test,
                      nir_lower_io_use_interpolated_input_intrinsics);
   panvk_nir_lower_vs_sw_outputs(sw);

   const uint64_t outputs = panvk_internal_gs_source_outputs(
      sw->info.outputs_written, true, hw->info.outputs_written);

   ralloc_free(hw);
   ralloc_free(sw);

   /* 4. 直通几何着色器：用例的管线是点列表。 */
   union {
      struct panvk_passthrough_gs_key key;
      uint8_t bytes[sizeof(struct panvk_passthrough_gs_key) +
                    2 * XFB_DISTANCE_MAX_WORDS * sizeof(nir_xfb_output_info)];
   } key_mem;

   panvk_passthrough_gs_key_init(&key_mem.key, MESA_PRIM_POINTS, outputs,
                                 no_io16, clip_count, cull_count,
                                 &xfb_mem.info, xfb_stride);

   for (unsigned i = 0; i < key_mem.key.xfb_info.output_count; i++) {
      const nir_xfb_output_info *out = &key_mem.key.xfb_info.outputs[i];

      CHECK(key_mem.key.outputs & BITFIELD64_BIT(out->location),
            "%s: the passthrough geometry shader does not move location %u "
            "captured at byte offset %u (it moves outputs 0x%" PRIx64 ")",
            name, out->location, out->offset, key_mem.key.outputs);
   }

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "%s", name);

   panvk_nir_passthrough_gs(&b, &key_mem.key);

   struct panvk_gs_nir segs;

   CHECK(panvk_nir_lower_gs(b.shader, &segs), "%s: panvk_nir_lower_gs failed",
         name);
   CHECK(segs.info.xfb, "%s: poly does not see the transform feedback", name);
   CHECK(segs.rast != NULL, "%s: poly did not create the rast program", name);

   if (segs.rast != NULL) {
      const unsigned rast_comps = sum_global_store_components(segs.rast);

      CHECK(rast_comps == tc->capture_words,
            "%s: the rast program captures %u words per vertex, want %u", name,
            rast_comps, tc->capture_words);
   }

   compile_v10(segs.pre, false, name);

   if (segs.rast != NULL) {
      pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
      compile_v10(segs.rast, false, name);
   }

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(b.shader);
}

static void
test_xfb_clip_cull_distances(void)
{
#define CULL(i)                                                                \
   {VARYING_SLOT_CULL_DIST0 + (i) / 4, (i) % 4}
#define CLIP(i)                                                                \
   {VARYING_SLOT_CLIP_DIST0 + (i) / 4, (i) % 4}
#define PSIZ                                                                   \
   {VARYING_SLOT_PSIZ, 0}

   static const struct xfb_distance_case cases[] = {
      /* 开发板实测失败的用例 xfb_clip_and_cull_1_131072 的着色器：剔除距离 4 个在
       * 偏移 0～12，裁剪距离 1 个在 16，点大小在 20。 */
      {
         .name = "xfb clip_and_cull_1",
         .words = xfb_clip_and_cull_1_spv,
         .word_count = XFB_CLIP_AND_CULL_1_SPV_WORDS,
         .clip_count = 1,
         .cull_count = 4,
         .capture_words = 6,
         .want = {CULL(0), CULL(1), CULL(2), CULL(3), CLIP(0), PSIZ},
      },
      /* xfb_culldistance_1_* 的着色器：只有剔除距离 7 个，点大小在 28。 */
      {
         .name = "xfb culldistance 7",
         .words = xfb_culldistance_7_spv,
         .word_count = XFB_CULLDISTANCE_7_SPV_WORDS,
         .clip_count = 0,
         .cull_count = 7,
         .capture_words = 8,
         .want = {CULL(0), CULL(1), CULL(2), CULL(3), CULL(4), CULL(5),
                  CULL(6), PSIZ},
      },
      /* 裁剪距离 2 个在前、剔除距离 6 个在后：合并数组里剔除距离跨过槽边界，
       * 表的一项要拆成两项。 */
      {
         .name = "xfb clip 2 cull 6",
         .words = xfb_clip_2_cull_6_spv,
         .word_count = XFB_CLIP_2_CULL_6_SPV_WORDS,
         .clip_count = 2,
         .cull_count = 6,
         .capture_words = 8,
         .want = {CLIP(0), CLIP(1), CULL(0), CULL(1), CULL(2), CULL(3),
                  CULL(4), CULL(5)},
      },
   };

#undef CULL
#undef CLIP
#undef PSIZ

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const int before = failures;

      run_xfb_distance_case(&cases[i]);
      printf("%s: %s\n", cases[i].name, failures == before ? "ok" : "FAILED");
      fflush(stdout);
   }
}

/* 内部几何着色器的输出位取软件变体的那一份；软件变体没有二进制时取硬件变体的。 */
static void
test_source_outputs(void)
{
   const uint64_t sw = BITFIELD64_RANGE(VARYING_SLOT_VAR0, 4);
   const uint64_t hw = sw | BITFIELD64_BIT(VARYING_SLOT_PSIZ);

   CHECK(panvk_internal_gs_source_outputs(sw, true, hw) == sw,
         "source outputs: the software variant's outputs are not used");
   CHECK(panvk_internal_gs_source_outputs(0, false, hw) == hw,
         "source outputs: without a software binary the hardware variant's "
         "outputs are not used");
}

/* "绘制时绑不绑内部直通几何着色器"与"编译时编不编顶点着色器的软件变体"两个判据
 * 要对得上：绑了直通几何着色器，派发链第一步就是软件变体，它没有编时顶点输出
 * 缓冲没有人写，rast 段从汇点页读每个顶点的位置。
 *
 * 1. 只用邻接拓扑的管线：应用打开 geometryShader（邻接拓扑要这项能力），没有
 *    几何着色器与细分（下一阶段只有片元着色器），不带流输出，不打开
 *    fillModeNonSolid，顶点着色器不写内存。VkPrimitiveTopology 的 11 个取值各
 *    核一遍：四种邻接拓扑绘制时要绑，编译时就必须编。
 * 2. 全组合：能力位（geometryShader、fillModeNonSolid、
 *    vertexPipelineStoresAndAtomics）、流输出、写内存、多视图、写位置与 11 种
 *    拓扑，凡绘制时要绑的，编译时都要编。
 * 3. 没开 geometryShader 的设备：邻接拓扑不可用，两处都不为它动。
 */
static void
test_vs_chain_criteria(void)
{
   /* 拓扑到 mesa_prim 的对应与 src/vulkan/util/vk_util.c 的 vk_topology_to_mesa
    * 相同；驱动绘制时按分解后的图元判邻接。 */
   static const struct {
      VkPrimitiveTopology topology;
      enum mesa_prim prim;
      bool adjacency;
   } topologies[] = {
      {VK_PRIMITIVE_TOPOLOGY_POINT_LIST, MESA_PRIM_POINTS, false},
      {VK_PRIMITIVE_TOPOLOGY_LINE_LIST, MESA_PRIM_LINES, false},
      {VK_PRIMITIVE_TOPOLOGY_LINE_STRIP, MESA_PRIM_LINE_STRIP, false},
      {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, MESA_PRIM_TRIANGLES, false},
      {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, MESA_PRIM_TRIANGLE_STRIP, false},
      {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN, MESA_PRIM_TRIANGLE_FAN, false},
      {VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY,
       MESA_PRIM_LINES_ADJACENCY, true},
      {VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY,
       MESA_PRIM_LINE_STRIP_ADJACENCY, true},
      {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY,
       MESA_PRIM_TRIANGLES_ADJACENCY, true},
      {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY,
       MESA_PRIM_TRIANGLE_STRIP_ADJACENCY, true},
      {VK_PRIMITIVE_TOPOLOGY_PATCH_LIST, MESA_PRIM_PATCHES, false},
   };
   static const bool values[2] = {false, true};
   unsigned bound = 0;

   for (unsigned t = 0; t < ARRAY_SIZE(topologies); t++) {
      const bool adjacency =
         mesa_prim_has_adjacency(u_decomposed_prim(topologies[t].prim));

      CHECK(adjacency == topologies[t].adjacency,
            "vs chain: topology %u decomposes to a primitive with adjacency %d, "
            "want %d",
            (unsigned)topologies[t].topology, (int)adjacency,
            (int)topologies[t].adjacency);

      /* 1. 只用邻接拓扑的管线。 */
      const bool compiled = panvk_vs_sw_variant_needed(
         VK_SHADER_STAGE_FRAGMENT_BIT, false, false, false, true);
      const bool binds =
         panvk_vs_passthrough_needed(false, false, true, adjacency);

      CHECK(binds == topologies[t].adjacency,
            "vs chain: topology %u with geometryShader enabled binds the "
            "passthrough geometry shader %d, want %d",
            (unsigned)topologies[t].topology, (int)binds,
            (int)topologies[t].adjacency);
      CHECK(!binds || compiled,
            "vs chain: topology %u binds the passthrough geometry shader, but "
            "the vertex shader of a pipeline with geometryShader enabled, no "
            "geometry shader, no transform feedback, no fillModeNonSolid and no "
            "memory writes has no software variant: nothing writes the vertex "
            "output buffer",
            (unsigned)topologies[t].topology);

      /* 3. 没开 geometryShader：邻接拓扑不可用，不绑也不编。 */
      CHECK(!panvk_vs_passthrough_needed(false, false, false, adjacency),
            "vs chain: topology %u binds the passthrough geometry shader "
            "without geometryShader",
            (unsigned)topologies[t].topology);

      /* 2. 全组合。 */
      for (unsigned m = 0; m < 32; m++) {
         const bool gs_feature = values[m & 1];
         const bool fill_feature = values[(m >> 1) & 1];
         const bool stores_feature = values[(m >> 2) & 1];
         const bool xfb = values[(m >> 3) & 1];
         const bool writes_memory = values[(m >> 4) & 1];

         /* 为副作用编软件变体与为副作用绑直通几何着色器是同一个判断，多视图与
          * 写不写位置都不是它的输入。 */
         const bool sidefx =
            panvk_vs_sidefx_sw_variant_needed(stores_feature, writes_memory);
         const bool sw = panvk_vs_sw_variant_needed(
            VK_SHADER_STAGE_FRAGMENT_BIT, xfb, fill_feature, sidefx, gs_feature);
         const bool pass =
            panvk_vs_passthrough_needed(xfb, sidefx, gs_feature, adjacency);

         bound += pass;
         CHECK(!pass || sw,
               "vs chain: topology %u, geometryShader %d, fillModeNonSolid %d, "
               "vertexPipelineStoresAndAtomics %d, transform feedback %d, "
               "writes memory %d: the draw binds the passthrough geometry "
               "shader but the software variant is not compiled",
               (unsigned)topologies[t].topology, (int)gs_feature,
               (int)fill_feature, (int)stores_feature, (int)xfb,
               (int)writes_memory);
      }
   }

   /* 没开 geometryShader、其余各项也都不成立时不编：变体个数与只有硬件变体时
    * 相同。 */
   CHECK(!panvk_vs_sw_variant_needed(VK_SHADER_STAGE_FRAGMENT_BIT, false, false,
                                     false, false),
         "vs chain: a software variant is compiled although nothing needs it");

   printf("vs chain criteria: %u topologies, %u combination(s) bind the "
          "passthrough geometry shader\n",
          (unsigned)ARRAY_SIZE(topologies), bound);
}

/* 重心坐标两项的键（用例 6、7）。
 *
 * 两项缺省的键：参与哈希与比较的字节数与没有这两项时相同，第 31 字节的
 * bary_flags 为 0，所以键的字节与哈希与当前实现逐字相同。barycentric 一项不为缺省
 * 时键与缺省键不相等，生成的几何着色器经 rast 段后含重心坐标槽的写出。 */
static unsigned
count_store_output(const nir_shader *shader, int location)
{
   unsigned count = 0;
   nir_shader *s = (nir_shader *)shader;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            const nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic != nir_intrinsic_store_output)
               continue;

            if (nir_intrinsic_io_semantics(intr).location == location)
               count++;
         }
      }
   }

   return count;
}

static void
test_bary_key(void)
{
   const uint64_t outputs = BITFIELD64_BIT(VARYING_SLOT_POS) |
                            BITFIELD64_BIT(VARYING_SLOT_VAR0);
   const uint16_t xfb_stride[MAX_XFB_BUFFERS] = {0};
   union {
      struct panvk_passthrough_gs_key key;
      /* 键按带尾部的上限留空间：MSVC 不支持边长数组，sizeof 是常量，尾部与对齐
       * 填隙最多再占 8 字节（见 panvk_passthrough_gs_key_tail_offset）。 */
      uint8_t bytes[sizeof(struct panvk_passthrough_gs_key) + 8 +
                    sizeof(struct panvk_passthrough_gs_key_bary)];
   } default_mem, bary_mem;

   panvk_passthrough_gs_key_init(&default_mem.key, MESA_PRIM_TRIANGLES, outputs,
                                 no_io16, 0, 0, NULL, xfb_stride);
   panvk_passthrough_gs_key_init(&bary_mem.key, MESA_PRIM_TRIANGLES, outputs,
                                 no_io16, 0, 0, NULL, xfb_stride);

   /* 用例 6：两项缺省。参与哈希与比较的字节数就是当前实现的键大小，bary_flags 为
    * 0：哈希的输入与当前实现逐字相同。 */
   CHECK(default_mem.key.bary_flags == 0,
         "bary key: a key without the barycentric items has bary_flags 0x%x",
         default_mem.key.bary_flags);
   CHECK(panvk_passthrough_gs_key_total_size(&default_mem.key) ==
            panvk_passthrough_gs_key_size(0),
         "bary key: a key without the barycentric items hashes %zu bytes, want "
         "%zu (the size before these items)",
         panvk_passthrough_gs_key_total_size(&default_mem.key),
         panvk_passthrough_gs_key_size(0));

   /* 用例 7：barycentric 真、按顶点槽与应用 varying 掩码非 0。键变长、与缺省键
    * 不相等，哈希也不同。 */
   const uint64_t per_vertex = BITFIELD64_BIT(VARYING_SLOT_VAR0);

   panvk_passthrough_gs_key_set_bary(&bary_mem.key, true, per_vertex, per_vertex);

   CHECK((bary_mem.key.bary_flags & PANVK_BARY_FLAG_READS) != 0 &&
            (bary_mem.key.bary_flags & PANVK_BARY_FLAG_TAIL) != 0,
         "bary key: the barycentric key has bary_flags 0x%x",
         bary_mem.key.bary_flags);
   CHECK(panvk_passthrough_gs_key_total_size(&bary_mem.key) >
            panvk_passthrough_gs_key_size(0),
         "bary key: the barycentric key hashes %zu bytes, want more than %zu",
         panvk_passthrough_gs_key_total_size(&bary_mem.key),
         panvk_passthrough_gs_key_size(0));
   CHECK(!panvk_passthrough_gs_key_equal(&bary_mem.key, &default_mem.key),
         "bary key: the barycentric key compares equal to the default key");
   CHECK(panvk_passthrough_gs_key_hash(&bary_mem.key) !=
            panvk_passthrough_gs_key_hash(&default_mem.key),
         "bary key: the barycentric key hashes the same as the default key");
   CHECK(panvk_passthrough_gs_key_equal(&bary_mem.key, &bary_mem.key),
         "bary key: the barycentric key compares unequal to itself");

   /* 尾部的两项照键里的取值填进槽表（与 panvk_bary_assign_slots 对同一份入参的取
    * 法相同：从 VAR31 往下取，跳过应用 varying 与按顶点槽用的 VAR0）。 */
   struct poly_bary_slots slots;

   for (unsigned i = 0; i < NUM_TOTAL_VARYING_SLOTS; i++) {
      slots.copy1[i] = -1;
      slots.copy2[i] = -1;
   }

   slots.bary_persp = VARYING_SLOT_VAR31;
   slots.bary_linear = VARYING_SLOT_VAR30;
   slots.copy1[VARYING_SLOT_VAR0] = VARYING_SLOT_VAR29;
   slots.copy2[VARYING_SLOT_VAR0] = VARYING_SLOT_VAR28;

   const struct panvk_gs_lower_debug debug = {
      .barycentric = true,
      .per_vertex_slots = per_vertex,
      .bary_slots = &slots,
   };

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "pass gs bary");

   panvk_nir_passthrough_gs(&b, &bary_mem.key);

   struct panvk_gs_nir segs;

   CHECK(panvk_nir_lower_gs_debug(b.shader, &segs, &debug),
         "bary key: panvk_nir_lower_gs_debug failed");
   CHECK(segs.info.rast_expand_vertices == 3,
         "bary key: the rast segment expands %u vertices per primitive, want 3",
         segs.info.rast_expand_vertices);
   CHECK(count_store_output(segs.rast, slots.bary_persp) > 0,
         "bary key: the rast segment writes the perspective barycentric slot %d "
         "0 times", slots.bary_persp);
   CHECK(count_store_output(segs.rast, slots.bary_linear) > 0,
         "bary key: the rast segment writes the linear barycentric slot %d 0 "
         "times", slots.bary_linear);
   CHECK(count_store_output(segs.rast, slots.copy1[VARYING_SLOT_VAR0]) > 0,
         "bary key: the rast segment writes the first copy slot %d 0 times",
         slots.copy1[VARYING_SLOT_VAR0]);

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(b.shader);
}

/* A4.1：流输出步长用 16 位存储。D3D12 的合法步长到 2048 字节；改前以
 * (uint8_t)(stride / 4) 保存，1024 与 2048 都截成 0。改后键里是 256 与 512 个
 * dword：两个步长的键哈希不同，生成的几何着色器按 xfb_info 的字节步长写；上游
 * shader_info.xfb_stride 仍是 8 位 dword，放不下的夹到 255，不参与地址计算。 */
static void
test_xfb_stride_16bit(void)
{
   static const uint16_t strides[] = {1024, 2048};
   uint16_t key_strides[ARRAY_SIZE(strides)][MAX_XFB_BUFFERS];
   union {
      nir_xfb_info info;
      uint8_t bytes[sizeof(nir_xfb_info) + sizeof(nir_xfb_output_info)];
   } xfb_mem[ARRAY_SIZE(strides)];
   uint32_t hashes[ARRAY_SIZE(strides)];

   for (unsigned c = 0; c < ARRAY_SIZE(strides); c++) {
      memset(&xfb_mem[c], 0, sizeof(xfb_mem[c]));
      xfb_mem[c].info.output_count = 1;
      xfb_mem[c].info.buffers_written = 1;
      xfb_mem[c].info.streams_written = 1;
      xfb_mem[c].info.buffers[0].stride = strides[c];
      xfb_mem[c].info.buffers[0].varying_count = 1;
      xfb_mem[c].info.outputs[0].buffer = 0;
      xfb_mem[c].info.outputs[0].offset = 0;
      xfb_mem[c].info.outputs[0].location = VARYING_SLOT_VAR0;
      xfb_mem[c].info.outputs[0].component_mask = 0xf;

      memset(key_strides[c], 0, sizeof(key_strides[c]));
      key_strides[c][0] = (uint16_t)(strides[c] / 4);

      union {
         struct panvk_passthrough_gs_key key;
         uint8_t bytes[sizeof(struct panvk_passthrough_gs_key) +
                       1 * sizeof(nir_xfb_output_info)];
      } key_mem;

      memset(&key_mem, 0, sizeof(key_mem));
      panvk_passthrough_gs_key_init(&key_mem.key, MESA_PRIM_POINTS, 0, no_io16,
                                    0, 0, &xfb_mem[c].info, key_strides[c]);

      CHECK(key_mem.key.xfb_stride[0] == strides[c] / 4,
            "xfb stride %u: the key stores %u dwords, want %u", strides[c],
            key_mem.key.xfb_stride[0], strides[c] / 4);

      hashes[c] = panvk_passthrough_gs_key_hash(&key_mem.key);
   }

   CHECK(hashes[0] != hashes[1],
         "xfb stride: 1024 and 2048 byte strides hash to the same key (both "
         "were truncated to 0 dwords before the 16-bit change)");

   /* 生成的几何着色器：地址按 xfb_info 的字节步长，shader_info 的字段夹到 255。 */
   union {
      struct panvk_passthrough_gs_key key;
      uint8_t bytes[sizeof(struct panvk_passthrough_gs_key) +
                     1 * sizeof(nir_xfb_output_info)];
   } key_mem;

   memset(&key_mem, 0, sizeof(key_mem));
   panvk_passthrough_gs_key_init(&key_mem.key, MESA_PRIM_POINTS, 0, no_io16, 0, 0,
                                 &xfb_mem[1].info, key_strides[1]);

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "xfb stride 2048");

   panvk_nir_passthrough_gs(&b, &key_mem.key);

   CHECK(b.shader->xfb_info != NULL &&
            b.shader->xfb_info->buffers[0].stride == 2048,
         "xfb stride 2048: the geometry shader carries byte stride %u, want "
         "2048",
         b.shader->xfb_info ? b.shader->xfb_info->buffers[0].stride : 0);
   CHECK(b.shader->info.xfb_stride[0] == 255,
         "xfb stride 2048: shader_info dword stride %u, want the 8-bit field "
         "clamped to 255", b.shader->info.xfb_stride[0]);

   ralloc_free(b.shader);
}

/* 数一个程序里某条 intrinsic 的条数。 */
static unsigned
count_intrinsics_op(nir_shader *s, nir_intrinsic_op op)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_instr_as_intrinsic(instr)->intrinsic == op)
               n++;
         }
      }
   }

   return n;
}

/* 主 GS 里把外部内存读的结果写进转交区的 store_global 条数。 */
static unsigned
count_forwarded_load_stores(nir_shader *s)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_global)
               continue;

            nir_instr *value = nir_def_instr(intr->src[0].ssa);
            if (value->type != nir_instr_type_intrinsic)
               continue;

            const nir_intrinsic_op op = nir_instr_as_intrinsic(value)->intrinsic;
            if (op == nir_intrinsic_load_ssbo || op == nir_intrinsic_load_global)
               n++;
         }
      }
   }

   return n;
}

/* G4b：几何着色器读写同一个存储缓冲再经流输出给出结果
 * （KHR-GL46.geometry_shader.api.max_shader_storage_blocks 的 GS 对 32 个 SSBO 的
 * value++ 求和）。主 GS 做写，rast 段重跑 GS 体时应用的写已经去掉
 * （strip_rast_app_writes），读却留着，会读到主 GS 写过的新值而不是应用语义里的旧值。
 *
 * 这里建一份最小的对应形态：两条被用到结果的外部读（一条 SSBO 读、一条全局内存读），
 * 结果相加送进位置输出。核对：
 *   1. poly 给每次调用 2 个字的转交区（每条读 1 个字）；删掉外部读的转交，字数变 0；
 *   2. 主 GS 每条读之后各写一次转交区（共 2 条）；删掉转交后为 0；
 *   3. rast 里不再留外部读：load_ssbo 条数为 0，并且编得出来。 */
static void
test_gs_external_load_result(void)
{
   const char *name = "gs external load result";
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_GEOMETRY, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "%s", name);
   nir_shader *s = b.shader;

   s->info.gs.input_primitive = MESA_PRIM_POINTS;
   s->info.gs.output_primitive = MESA_PRIM_POINTS;
   s->info.gs.vertices_in = 1;
   s->info.gs.vertices_out = 1;
   s->info.gs.invocations = 1;
   s->info.gs.active_stream_mask = 1;

   nir_variable *pos = nir_create_variable_with_location(
      s, nir_var_shader_out, VARYING_SLOT_POS, glsl_vec4_type());

   nir_def *ssbo = nir_load_ssbo(&b, 1, 32, nir_imm_int(&b, 0x40000000),
                                 nir_imm_int(&b, 0), .access = 0,
                                 .align_mul = 4);
   nir_def *g =
      nir_load_global(&b, 1, 32, nir_imm_int64(&b, 0x5000), .align_mul = 4);
   nir_def *sum = nir_iadd(&b, ssbo, g);
   nir_def *f = nir_i2f32(&b, sum);

   nir_store_var(&b, pos,
                 nir_vec4(&b, f, nir_imm_float(&b, 0.0f),
                          nir_imm_float(&b, 0.0f), nir_imm_float(&b, 1.0f)),
                 0xf);
   nir_emit_vertex(&b, 0);
   nir_end_primitive(&b, 0);

   pan_preprocess_nir(s, BOARD_GPU_ID);

   struct panvk_gs_nir segs;
   CHECK(panvk_nir_lower_gs(s, &segs), "%s: panvk_nir_lower_gs failed", name);
   if (segs.rast == NULL) {
      CHECK(false, "%s: poly did not create the rast program", name);
      ralloc_free(segs.count);
      ralloc_free(segs.rast);
      ralloc_free(segs.pre);
      ralloc_free(s);
      return;
   }

   CHECK(segs.info.atomic_result_words == 2,
         "%s: %u result words per call, want 2 (one per external load)", name,
         segs.info.atomic_result_words);
   CHECK(count_intrinsics_op(s, nir_intrinsic_load_ssbo) == 1 &&
            count_intrinsics_op(s, nir_intrinsic_load_global) == 1,
         "%s: main keeps %u load_ssbo / %u load_global, want 1 / 1", name,
         count_intrinsics_op(s, nir_intrinsic_load_ssbo),
         count_intrinsics_op(s, nir_intrinsic_load_global));
   CHECK(count_forwarded_load_stores(s) == 2,
         "%s: main forwards %u external loads, want 2", name,
         count_forwarded_load_stores(s));
   CHECK(count_intrinsics_op(segs.rast, nir_intrinsic_load_ssbo) == 0,
         "%s: rast keeps %u load_ssbo, want 0 (read back from the forwarding "
         "area)",
         name, count_intrinsics_op(segs.rast, nir_intrinsic_load_ssbo));
   CHECK(count_intrinsics_op(segs.rast, nir_intrinsic_load_global) >= 2,
         "%s: rast has %u load_global, want at least 2 (one per forwarded load)",
         name, count_intrinsics_op(segs.rast, nir_intrinsic_load_global));

   compile_v10(s, true, name);
   pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
   compile_v10(segs.rast, false, name);

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(s);
}

static int
test_glsl_type_size(const struct glsl_type *type, bool bindless)
{
   return glsl_count_attribute_slots(type, false);
}

static unsigned
count_shader_blocks(nir_shader *s)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         (void)block;
         n++;
      }
   }

   return n;
}

/* 数一条 intrinsic 里动态（非常量）顶点/数组下标的条数；src_idx 是下标源的下标。 */
static unsigned
count_dynamic_io_indices(nir_shader *s, nir_intrinsic_op op, unsigned src_idx)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic == op && !nir_src_is_const(intr->src[src_idx]))
               n++;
         }
      }
   }

   return n;
}

/* G5a：Zink 在管线没有户用外壳着色器时生成 32 个输出顶点的直通 TCS，它把域着色器
 * 的每个数组输入原样写到同名数组输出（这里三组 array[32]：位置、ivec4、vec4）。
 * 数组 I/O 的外层是每顶点维度，PanVK 的 nir_lower_io 下降应留在
 * load_per_vertex_input / store_per_vertex_output 的变量顶点号源上，不能先展开
 * 成每个常量下标一支的 if-else 树（旧路径每份 32 元素写展开 32 支，三份近一百支，
 * 指令与编译时间翻十几倍，GLCTS max_patch_vertices 在板上超过 180 秒超时）。
 *
 * 这里直接喂同样的 NIR：检查
 *   1. 三个数组输出各留一条 store_per_vertex_output 且顶点号源非常量（旧路径是
 *      3×32 条常量顶点号，测试变红）；
 *   2. 紧凑数组 gl_TessLevelOuter 的动态下标仍展开成四条常量分量的 store_output
 *      （不能整个跳过间接下标下降）；
 *   3. 块数不随数组长度涨到几十上百支。
 *
 * 另验域着色器侧：数组输入 array[32] 的动态下标留成一条 vertex 源非常量的
 * load_per_vertex_input。
 */
static void
test_tess_io_no_indirect_expansion(void)
{
   const char *name = "tess io no indirect expansion";

   {
      nir_builder b = nir_builder_init_simple_shader(
         MESA_SHADER_TESS_CTRL, pan_get_nir_shader_compiler_options(GPU_ARCH),
         "tcs32 io");
      nir_shader *s = b.shader;

      s->info.tess.tcs_vertices_out = 32;

      const struct glsl_type *types[3] = {glsl_vec4_type(), glsl_ivec4_type(),
                                          glsl_vec4_type()};
      const unsigned locs[3] = {VARYING_SLOT_POS, VARYING_SLOT_VAR0,
                                VARYING_SLOT_VAR1};

      for (unsigned i = 0; i < 3; i++) {
         nir_variable *in = nir_variable_create(
            s, nir_var_shader_in, glsl_array_type(types[i], 32, 0), "in");
         in->data.location = locs[i];
         nir_variable *out = nir_variable_create(
            s, nir_var_shader_out, glsl_array_type(types[i], 32, 0), "out");
         out->data.location = locs[i];
      }

      nir_variable *outer = nir_variable_create(
         s, nir_var_shader_out, glsl_array_type(glsl_float_type(), 4, 0),
         "gl_TessLevelOuter");
      outer->data.location = VARYING_SLOT_TESS_LEVEL_OUTER;
      outer->data.patch = 1;
      outer->data.compact = 1;

      nir_def *inv = nir_load_invocation_id(&b);
      unsigned v = 0;
      nir_foreach_variable_with_modes(var, s, nir_var_shader_in) {
         nir_variable *out = nir_find_variable_with_location(
            s, nir_var_shader_out, var->data.location);
         nir_deref_instr *src =
            nir_build_deref_array(&b, nir_build_deref_var(&b, var), inv);
         nir_def *val = nir_load_deref(&b, src);
         nir_deref_instr *dst =
            nir_build_deref_array(&b, nir_build_deref_var(&b, out), inv);
         nir_store_deref(&b, dst, val, 0xf);
         v++;
      }
      CHECK(v == 3, "%s: built %u array inputs, want 3", name, v);

      nir_def *idx = nir_iand(&b, inv, nir_imm_int(&b, 3));
      nir_store_deref(
         &b,
         nir_build_deref_array(&b, nir_build_deref_var(&b, outer), idx),
         nir_imm_float(&b, 1.0f), 0x1);

      nir_shader_gather_info(s, nir_shader_get_entrypoint(s));
      nir_assign_io_var_locations(s, nir_var_shader_in);
      nir_assign_io_var_locations(s, nir_var_shader_out);

      panvk_tess_lower_nir_io(s, test_glsl_type_size);
      nir_validate_shader(s, "tcs32 after panvk_tess_lower_nir_io");

      const unsigned stores = count_intrinsics_op(
         s, nir_intrinsic_store_per_vertex_output);
      const unsigned dynamic_stores = count_dynamic_io_indices(
         s, nir_intrinsic_store_per_vertex_output, 1);

      CHECK(stores == 3 && dynamic_stores == 3,
            "%s: %u store_per_vertex_output (%u dynamic), want 3 (3 dynamic); "
            "arrayed outputs were expanded or not lowered",
            name, stores, dynamic_stores);
      CHECK(count_intrinsics_op(s, nir_intrinsic_store_output) == 4,
            "%s: %u store_output for the compact gl_TessLevelOuter dynamic "
            "write, want 4",
            name, count_intrinsics_op(s, nir_intrinsic_store_output));
      CHECK(count_shader_blocks(s) <= 16,
            "%s: %u blocks after lowering, want <= 16 (no 32-way ladders)",
            name, count_shader_blocks(s));

      ralloc_free(s);
   }

   {
      nir_builder b = nir_builder_init_simple_shader(
         MESA_SHADER_TESS_EVAL, pan_get_nir_shader_compiler_options(GPU_ARCH),
         "tes32 io");
      nir_shader *s = b.shader;

      s->info.tess._primitive_mode = TESS_PRIMITIVE_ISOLINES;
      s->info.tess.spacing = TESS_SPACING_EQUAL;
      s->info.tess.ccw = true;
      s->info.tess.point_mode = true;
      s->info.tess.tcs_vertices_out = 32;

      nir_variable *in = nir_variable_create(
         s, nir_var_shader_in, glsl_array_type(glsl_vec4_type(), 32, 0),
         "in_pos");
      in->data.location = VARYING_SLOT_VAR0;
      nir_variable *out = nir_variable_create(
         s, nir_var_shader_out, glsl_vec4_type(), "result");
      out->data.location = VARYING_SLOT_POS;

      nir_def *idx = nir_iand(&b, nir_load_primitive_id(&b),
                              nir_imm_int(&b, 31));
      nir_deref_instr *src =
         nir_build_deref_array(&b, nir_build_deref_var(&b, in), idx);
      nir_def *val = nir_load_deref(&b, src);
      nir_store_deref(&b, nir_build_deref_var(&b, out), val, 0xf);

      nir_shader_gather_info(s, nir_shader_get_entrypoint(s));
      nir_assign_io_var_locations(s, nir_var_shader_in);
      nir_assign_io_var_locations(s, nir_var_shader_out);

      panvk_tess_lower_nir_io(s, test_glsl_type_size);
      nir_validate_shader(s, "tes32 after panvk_tess_lower_nir_io");

      const unsigned loads =
         count_intrinsics_op(s, nir_intrinsic_load_per_vertex_input);
      const unsigned dynamic_loads = count_dynamic_io_indices(
         s, nir_intrinsic_load_per_vertex_input, 0);

      CHECK(loads == 1 && dynamic_loads == 1,
            "%s: %u load_per_vertex_input (%u dynamic), want 1 (1 dynamic); "
            "arrayed input was expanded or not lowered",
            name, loads, dynamic_loads);
      CHECK(count_shader_blocks(s) <= 8,
            "%s TES: %u blocks after lowering, want <= 8", name,
            count_shader_blocks(s));

      ralloc_free(s);
   }
}

/* G5a：等值线 + 点模式 + 两个分开的流输出缓冲的直通几何着色器（输入图元是细分器
 * 输出的点，输出图元是点，位置与两个 XFB 输出各一槽）。核对拆段结果走静态形状
 * STATIC_PER_INSTANCE、每图元 1 个输出顶点、不开前缀和，主段为空而 pre-GS 与
 * rast 段都编得出非空二进制。 */
static void
test_g5_points_two_xfb_buffers(void)
{
   const char *name = "g5 points two xfb buffers";
   const uint16_t output_count = 2;
   struct panvk_passthrough_gs_key *key =
      calloc(1, panvk_passthrough_gs_key_alloc_size(output_count));
   struct nir_xfb_info *xfb = calloc(1, nir_xfb_info_size(output_count));
   uint16_t xfb_stride[MAX_XFB_BUFFERS] = {0};

   CHECK(key != NULL && xfb != NULL, "%s: allocation failed", name);
   if (key == NULL || xfb == NULL)
      return;

   xfb->buffers_written = 3;
   xfb->streams_written = 1;
   xfb->buffers[0].stride = 16;
   xfb->buffers[1].stride = 16;
   xfb->buffers[0].varying_count = 1;
   xfb->buffers[1].varying_count = 1;
   xfb->buffer_to_stream[0] = 0;
   xfb->buffer_to_stream[1] = 0;
   xfb->output_count = output_count;
   xfb->outputs[0] = (nir_xfb_output_info){
      .buffer = 0,
      .offset = 0,
      .location = VARYING_SLOT_VAR0,
      .component_mask = 0xf,
   };
   xfb->outputs[1] = (nir_xfb_output_info){
      .buffer = 1,
      .offset = 0,
      .location = VARYING_SLOT_VAR1,
      .component_mask = 0xf,
   };
   xfb_stride[0] = 4;
   xfb_stride[1] = 4;

   const uint64_t outputs = BITFIELD64_BIT(VARYING_SLOT_POS) |
                            BITFIELD64_BIT(VARYING_SLOT_VAR0) |
                            BITFIELD64_BIT(VARYING_SLOT_VAR1);
   panvk_passthrough_gs_key_init(key, MESA_PRIM_POINTS, outputs, no_io16, 0, 0,
                                 xfb, xfb_stride);

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH), "%s",
      name);
   panvk_nir_passthrough_gs(&b, key);
   pan_preprocess_nir(b.shader, BOARD_GPU_ID);

   struct panvk_gs_nir segs;
   CHECK(panvk_nir_lower_gs(b.shader, &segs), "%s: lowering failed", name);
   CHECK(segs.info.shape == POLY_GS_SHAPE_STATIC_PER_INSTANCE,
         "%s: shape %d, want STATIC_PER_INSTANCE (%d)", name,
         (int)segs.info.shape, (int)POLY_GS_SHAPE_STATIC_PER_INSTANCE);
   CHECK(segs.info.mode == MESA_PRIM_POINTS, "%s: mode %u, want POINTS",
         name, (unsigned)segs.info.mode);
   CHECK(segs.info.max_indices == 1, "%s: max_indices %u, want 1", name,
         segs.info.max_indices);
   CHECK(segs.info.xfb && !segs.info.prefix_sum &&
            segs.info.count_words == 0,
         "%s: xfb %d prefix_sum %d count_words %u, want 1 0 0", name,
         segs.info.xfb, segs.info.prefix_sum, segs.info.count_words);
   CHECK(segs.count == NULL, "%s: count segment built for static counts", name);
   CHECK(segs.pre != NULL && segs.rast != NULL,
         "%s: missing pre-GS or rast segment", name);

   const unsigned main_size = compile_v10(b.shader, true, name);
   CHECK(main_size == 0, "%s: static-shape main compiled to %u bytes, want 0",
         name, main_size);
   compile_v10(segs.pre, false, "g5 pre-gs");
   if (segs.rast != NULL) {
      pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
      compile_v10(segs.rast, false, "g5 rast");
   }

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(b.shader);
   free(xfb);
   free(key);
}

int
main(void)
{
   /* SPIR-V 的降低要用 glsl 类型表，进程里用之前先引用一次（驱动在建设备时做） */
   glsl_type_singleton_init_or_ref();

   test_vs_chain_criteria();
   fflush(stdout);

   test_xfb_vs_without_position();
   fflush(stdout);

   test_xfb_stride_16bit();
   fflush(stdout);

   test_xfb_clip_cull_distances();
   fflush(stdout);

   test_source_outputs();
   fflush(stdout);

   test_point_size();
   fflush(stdout);

   test_no_position_nan();
   fflush(stdout);

   test_gs_external_load_result();
   fflush(stdout);

   test_tess_io_no_indirect_expansion();
   fflush(stdout);

   test_g5_points_two_xfb_buffers();
   fflush(stdout);

   /* 点、线、三角形：没有流输出。 */
   test_case(MESA_PRIM_POINTS, MESA_PRIM_POINTS, BITFIELD64_BIT(VARYING_SLOT_POS),
             false, "pass gs points");
   fflush(stdout);

   test_case(MESA_PRIM_LINES, MESA_PRIM_LINE_STRIP,
             BITFIELD64_BIT(VARYING_SLOT_POS), false, "pass gs lines");
   fflush(stdout);

   test_case(MESA_PRIM_TRIANGLES, MESA_PRIM_TRIANGLE_STRIP,
             BITFIELD64_BIT(VARYING_SLOT_POS), false, "pass gs triangles");
   fflush(stdout);

   /* 带流输出：写位置与一个普通输出，只捕获普通输出。 */
   test_case(MESA_PRIM_TRIANGLES, MESA_PRIM_TRIANGLE_STRIP,
             BITFIELD64_BIT(VARYING_SLOT_POS) | BITFIELD64_BIT(VARYING_SLOT_VAR0),
             true, "pass gs xfb");
   fflush(stdout);

   /* 同一个键，打开流输出的写记录；点图元是只有顶点着色器的流输出用例的形状。 */
   test_case_traced(MESA_PRIM_TRIANGLES, MESA_PRIM_TRIANGLE_STRIP,
                    BITFIELD64_BIT(VARYING_SLOT_POS) |
                       BITFIELD64_BIT(VARYING_SLOT_VAR0),
                    true, true, "pass gs xfb traced");
   fflush(stdout);

   test_case_traced(MESA_PRIM_POINTS, MESA_PRIM_POINTS,
                    BITFIELD64_BIT(VARYING_SLOT_POS) |
                       BITFIELD64_BIT(VARYING_SLOT_VAR0),
                    true, true, "pass gs points xfb traced");
   fflush(stdout);

   test_clip_cull_key();
   fflush(stdout);

   test_cull_inside_slots_moved();
   fflush(stdout);

   test_io16();
   fflush(stdout);

   /* 邻接： 接上拓扑分流后走这条。 */
   test_case(MESA_PRIM_LINES_ADJACENCY, MESA_PRIM_LINE_STRIP,
             BITFIELD64_BIT(VARYING_SLOT_POS), false,
             "pass gs lines adjacency");
   fflush(stdout);

   test_case(MESA_PRIM_TRIANGLES_ADJACENCY, MESA_PRIM_TRIANGLE_STRIP,
             BITFIELD64_BIT(VARYING_SLOT_POS), false,
             "pass gs triangles adjacency");
   fflush(stdout);

   /* 没有细分的补丁列表直送流输出（D3D11.3 功能规范 11.8.1.2）：每个控制点一个点，
    * 四段仍然拆、仍然编。3 与 4 个控制点核顶点次序，32 个是上限。 */
   static const unsigned patch_sizes[] = {3, 4, 32};

   for (unsigned i = 0; i < ARRAY_SIZE(patch_sizes); i++) {
      char name[48];

      case_patch_vertices = patch_sizes[i];
      snprintf(name, sizeof(name), "pass gs patch %u xfb", patch_sizes[i]);
      test_case(MESA_PRIM_PATCHES, MESA_PRIM_POINTS,
                BITFIELD64_BIT(VARYING_SLOT_POS) |
                   BITFIELD64_BIT(VARYING_SLOT_VAR0),
                true, name);
      fflush(stdout);
   }
   case_patch_vertices = 0;

   test_patch_xfb_patch_accounting();
   fflush(stdout);

   /* 重心坐标两项的键（缺省的键不变、带两项的键另算一条）。 */
   test_bary_key();
   fflush(stdout);

   glsl_type_singleton_decref();

   printf("RESULT %s (%d failure(s))\n", failures ? "fail" : "pass", failures);
   return failures ? 1 : 0;
}
