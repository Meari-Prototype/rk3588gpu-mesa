/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * Godot 首次编译断言的离线复现与回归单测。
 *
 * 开发板实测：Godot 4.7.2（Vulkan Forward+，RK_VK_GS 未设）第一次编着色器时，
 * 35 个 SPIR-V 里只有顶点着色器 0xcae7ae56… 没打编译行就断言 nir.c
 * （is_instr_between 里往回走指令链走出块头）。它声明长度为 1 的 ClipDistance 与
 * CullDistance 却只写 Position；CTS 里视口高度为 0 或负数的 6 条用例是同一个断言。
 * 本测按驱动次序把这份 SPIR-V 走一遍 spirv_to_nir 与 panvk 的预处理（vk_compile_
 * shaders 在调 panvk_compile_shader 之前运行的那段，开发板崩在这段里），断言不再触发、
 * 各步之后 NIR 都通过校验，最后编出一份非空二进制。
 *
 * 另一组输入是 CTS clipping.user_defined 的 vert_geom 用例（源码
 * vktClippingTests.cpp 的 ClipDistance::initPrograms，glslc 编出、无 OpName）：
 * 顶点着色器编软件变体，几何着色器按驱动次序拆成四段并各自编出二进制，覆盖
 * 距离数组占两个 vec4 槽与动态下标两种形状。
 *
 * 再一组是 CTS draw.*.linear_interpolation 的片元着色器（interpolateAtOffset 与
 * interpolateAtSample 读 noperspective 输入）：走过驱动的片元注入后，每一条
 * noperspective 读取都要正好乘一次片元坐标的 w。
 */
// 文档：VK-RAST-CLIP

#include "genxml/gen_macros.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/glsl_types.h"
/* mesa 的 nir_builder.h 有一处缩进告警，与本测无关；这里只关掉这一条 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop
#include "compiler/spirv/nir_spirv.h"
#include "panfrost/compiler/pan_compiler.h"
#include "panfrost/compiler/pan_nir.h"

#include "panvk_clip_cull.h"
#include "panvk_nir_lower_gs.h"
#include "panvk_nir_lower_poly.h"
#include "panvk_offline.h"
#include "panvk_polygon_mode_gs.h"
#include "panvk_spirv_options.h"
#include "panvk_viewport_array.h"

#include "godot_spv/cts_clip1_geom_spv.h"
#include "godot_spv/cts_clip1_vert_spv.h"
#include "godot_spv/cts_clip_cull_vert_spv.h"
#include "godot_spv/cts_cc17_geom_spv.h"
#include "godot_spv/cts_cc17fsrv_frag_spv.h"
#include "godot_spv/cts_cc17fsrv_vert_spv.h"
#include "godot_spv/cts_cc44fsr_frag_spv.h"
#include "godot_spv/cts_cc44fsr_geom_spv.h"
#include "godot_spv/cts_cc44fsr_vert_spv.h"
#include "godot_spv/cts_cc17_vert_spv.h"
#include "godot_spv/cts_cc17dyn_geom_spv.h"
#include "godot_spv/cts_cc17dyn_vert_spv.h"
#include "godot_spv/cts_clip5_geom_spv.h"
#include "godot_spv/cts_clip5_vert_spv.h"
#include "godot_spv/cts_clip5dyn_geom_spv.h"
#include "godot_spv/cts_clip5dyn_vert_spv.h"
#include "godot_spv/cts_layered_geom_spv.h"
#include "godot_spv/cts_layered_vert_spv.h"
#include "godot_spv/cts_linterp_frag_spv.h"
#include "godot_spv/cts_scissor_mv_vert_spv.h"
#include "godot_spv/godot_spv_list.h"
#include "poly_shaders/xfb_fuzz_2_level_array_vec4_spv.h"

/* 本开发板的 GPU_ID（arch 10、PROD 0x6、VER 0x700），与其它 panvk 单测同一个值。 */
#define BOARD_GPU_ID 0xa8670005u
#define GPU_ARCH     10u

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 每步打一行名字再运行：断言复现时最后一行就是出事的 pass。 */
#define PASS_MARKER(name)                                                      \
   do {                                                                        \
      printf("pass %s\n", name);                                               \
      fflush(stdout);                                                          \
   } while (0)

static int
glsl_type_size(const struct glsl_type *type, bool bindless)
{
   return glsl_count_attribute_slots(type, false);
}

/* 离线设备（panvk_offline.h）：本测用它调运行时与驱动自己的函数，把 SPIR-V 变成
 * 驱动的编译函数收到的那份 NIR，不在这里另写一份步骤。GPU 参数取本开发板的实测值；
 * 已启用的特性保持全关，这一段不读它。 */
static struct panvk_offline *offline;

/* 驱动给 spirv_to_nir 的选项，健壮性全关（Godot 不开 robustness2） */
static struct spirv_to_nir_options
board_spirv_options(void)
{
   struct vk_device *device = &offline->dev.vk;
   struct vk_pipeline_robustness_state rs;

   vk_pipeline_robustness_state_fill(device, &rs, NULL, NULL);
   return device->shader_ops->get_spirv_options(device->physical,
                                                MESA_SHADER_VERTEX, &rs);
}

/* 建管线时驱动的编译函数收到的 NIR：运行时的 vk_pipeline_shader_stage_to_nir、
 * 驱动的预处理（panvk_preprocess_nir）与 NIR 的序列化往返，步骤在
 * panvk_per_arch(offline_stage_to_nir) 里，与工具 panvk_spv_to_pnir 共用。
 * 开发板该次断言出在这一段：输入有问题时进程在这里中止，上一行打出的名字就是
 * 出事的着色器。 */
static nir_shader *
spirv_to_nir_for_test(const uint32_t *words, unsigned word_count,
                      mesa_shader_stage stage, const char *name)
{
   const VkShaderModuleCreateInfo module_info = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = (size_t)word_count * sizeof(uint32_t),
      .pCode = words,
   };
   const VkPipelineShaderStageCreateInfo stage_info = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
      .pNext = &module_info,
      .stage = mesa_to_vk_shader_stage(stage),
      .pName = "main",
   };
   struct vk_pipeline_robustness_state rs;
   nir_shader *nir = NULL;

   PASS_MARKER("driver spirv to preprocessed nir");
   VkResult result = panvk_per_arch(offline_stage_to_nir)(
      offline, &stage_info, NULL, &rs, NULL, NULL, &nir);
   CHECK(result == VK_SUCCESS && nir != NULL,
         "spirv to nir failed for %s: VkResult=%d", name, result);
   if (result != VK_SUCCESS)
      return NULL;

   nir_validate_shader(nir, "after the driver's preprocessing");
   return nir;
}

/* 代替驱动里的 panvk_lower_sysvals + lower_load_push_consts：这里不装 FAU，
 * 把注入段读的推常量（base == 替身的 sysval_base）换成常数。 */
static bool
substitute_push_consts(nir_builder *b, nir_intrinsic_instr *intr,
                       UNUSED void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_push_constant)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def_replace(&intr->def,
                   nir_imm_zero(b, intr->def.num_components,
                                intr->def.bit_size));
   return true;
}

/* 全部 35 个板件输入按各自阶段走一遍驱动的预处理；出事的输入会在它名字
 * 打出来之后断言。片元再走驱动的片元注入（开发板能力全开，四段都编进）。 */
static void
test_all_godot_spv(void)
{
   /* 驱动的 layout 按 panvk_graphics_sysvals 的 offsetof 填（panvk_vX_shader.c
    * :70-100），单测不链接那个头，按 panvk_viewport_array_test 的做法给一对
    * 8 字节对齐的相邻值当偏移。 */
   const struct panvk_fs_viewport_scissor_layout fs_scissor_layout = {
      .sysval_base = 128u,
      .addr_offset = 0x120u,
      .count_offset = 0x128u,
      .entry_stride = PANVK_FS_VIEWPORT_SCISSOR_ENTRY_SIZE,
   };
   const struct panvk_fs_clip_cull_layout fs_clip_cull_layout = {
      .sysval_base = 128u,
      .clip_count_offset = 0x130u,
      .cull_count_offset = 0x134u,
   };
   const struct panvk_fs_polygon_facing_layout fs_facing_layout = {
      .sysval_base = 128u,
      .facing_offset = 0x138u,
   };

   for (size_t i = 0; i < ARRAY_SIZE(godot_spv_entries); i++) {
      const struct godot_spv_entry *e = &godot_spv_entries[i];

      printf("== %s %s ==\n", e->stage, e->blake3);
      fflush(stdout);

      mesa_shader_stage stage = strcmp(e->stage, "vert") == 0
                                   ? MESA_SHADER_VERTEX
                                   : (strcmp(e->stage, "frag") == 0
                                         ? MESA_SHADER_FRAGMENT
                                         : MESA_SHADER_COMPUTE);

      nir_shader *nir = spirv_to_nir_for_test(e->words, e->word_count, stage,
                                              e->blake3);
      if (nir == NULL)
         continue;

      /* 片元注入四段（panvk_vX_shader.c 的 v10 分支，开发板能力全开） */
      if (stage == MESA_SHADER_FRAGMENT) {
         PASS_MARKER("fs lower_fs_viewport_scissor");
         (void)panvk_nir_lower_fs_viewport_scissor(nir, &fs_scissor_layout);
         PASS_MARKER("fs clip/cull to vec4s");
         (void)panvk_nir_lower_clip_cull_distance_to_vec4s(nir);
         PASS_MARKER("fs lower_fs_clip_distances");
         (void)panvk_nir_lower_fs_clip_distances(
            nir, &fs_clip_cull_layout, true, true);
         PASS_MARKER("fs lower_fs_polygon_facing");
         (void)panvk_nir_lower_fs_polygon_facing(nir, &fs_facing_layout);

         PASS_MARKER("fs assign locations + lower io");
         nir_assign_io_var_locations(nir, nir_var_shader_in);
         nir_assign_io_var_locations(nir, nir_var_shader_out);
         nir_lower_io(nir, nir_var_shader_in | nir_var_shader_out,
                      glsl_type_size,
                      nir_lower_io_use_interpolated_input_intrinsics);

         /* 驱动在 panvk_compile_nir 里降系统值推常量，在 FRAGMENT 一支末尾
          * 做常数折叠与 pan_nir_lower_fs_outputs（panvk_vX_shader.c），
          * 这里按同一处次序替身。再往后的 load_input 降低与 FAU 装配要驱动结构，
          * 离线不编二进制，以 NIR 校验收尾。 */
         PASS_MARKER("fs sysval substitute + fs outputs");
         nir_shader_intrinsics_pass(nir, substitute_push_consts,
                                    nir_metadata_control_flow, NULL);
         NIR_PASS(_, nir, nir_opt_constant_folding);
         NIR_PASS(_, nir, pan_nir_lower_fs_outputs, false);

         PASS_MARKER("fs postprocess");
         panvk_nir_postprocess(nir, BOARD_GPU_ID, false);
         pan_nir_lower_texture_late(nir, BOARD_GPU_ID);
         pan_postprocess_nir(nir, BOARD_GPU_ID);

         nir_validate_shader(nir, "after the fragment injection chain");
      }

      ralloc_free(nir);
   }
}

/* CTS clip_distance.vert_geom.1 的两份着色器（开发板实测 64 条 vert_geom 崩溃的形状）：
 * 顶点写 1 个裁剪距离，几何原样下传。几何段走驱动的 GEOMETRY 一支里 poly 拆段
 * 之前的两步距离降低（panvk_vX_shader.c），每步之后 NIR 校验。
 * compact 数组在几何段里被按标量处理的降低会在这里触发 nir_validate.c。 */
static void
test_cts_vert_geom(void)
{
   printf("== cts clip_distance.vert_geom.1 ==\n");

   nir_shader *vs = spirv_to_nir_for_test(
      cts_clip1_vert_spv, CTS_CLIP1_VERT_SPV_WORDS, MESA_SHADER_VERTEX,
      "cts clip1 vert");
   if (vs != NULL) {
      PASS_MARKER("vs clip/cull to vec4s");
      NIR_PASS(_, vs, panvk_nir_lower_clip_cull_distance_to_vec4s);
      PASS_MARKER("vs cull distances");
      NIR_PASS(_, vs, panvk_nir_lower_vs_cull_distances);

      nir_validate_shader(vs, "after the vertex distance lowering");
      ralloc_free(vs);
   }

   nir_shader *gs = spirv_to_nir_for_test(
      cts_clip1_geom_spv, CTS_CLIP1_GEOM_SPV_WORDS, MESA_SHADER_GEOMETRY,
      "cts clip1 geom");
   if (gs != NULL) {
      PASS_MARKER("gs clip/cull to vec4s");
      NIR_PASS(_, gs, panvk_nir_lower_clip_cull_distance_to_vec4s);
      PASS_MARKER("gs cull distances");
      NIR_PASS(_, gs, panvk_nir_lower_vs_cull_distances);

      nir_validate_shader(gs, "after the geometry distance lowering");

      /* poly 拆段（panvk_vX_shader.c 之后）：显式 I/O 降一次，拆四段，
       * 每段运行驱动编译前的形态转换，rast 另做一遍 pan_preprocess_nir。驱动在
       * panvk_lower_nir 里降描述符，这对着色器没有描述符，替身只剩 io。 */
      PASS_MARKER("gs assign locations + lower io");
      nir_assign_io_var_locations(gs, nir_var_shader_in);
      nir_assign_io_var_locations(gs, nir_var_shader_out);
      nir_lower_io(gs, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                   nir_lower_io_use_interpolated_input_intrinsics);

      PASS_MARKER("gs poly split");
      struct panvk_gs_nir gs_nir;
      CHECK(panvk_nir_lower_gs(gs, &gs_nir), "poly split failed");

      static const char *seg_names[] = {"rast", "main", "count", "pre"};
      nir_shader *segs[] = {gs_nir.rast, gs_nir.main, gs_nir.count, gs_nir.pre};
      for (unsigned i = 0; i < 4; i++) {
         nir_shader *seg = segs[i];
         if (seg == NULL)
            continue;

         printf("pass gs segment %s\n", seg_names[i]);
         fflush(stdout);

         if (i == 0) {
            PASS_MARKER("gs rast pan_preprocess_nir");
            pan_preprocess_nir(seg, BOARD_GPU_ID);
         }

         PASS_MARKER("gs rast panvk_nir_postprocess");
         panvk_nir_postprocess(seg, BOARD_GPU_ID, false);
         nir_validate_shader(seg, "after the gs segment postprocess");
      }

      ralloc_free(gs_nir.count);
      ralloc_free(gs_nir.rast);
      ralloc_free(gs_nir.pre);
      ralloc_free(gs);
   }
}

/* CTS clip_cull_distance 纯顶点组合的顶点着色器（4+4，无名）：开发板实测 28 条同类
 * 用例画错过，原因是按名字匹配的剔除降低在无 OpName 的 SPIR-V 上落空，插值量
 * 根本没写。这里核对降完之后插值量的换算确实运行了：程序里出现 b2f32（"≥0 为 1"
 * 换算的算子）。 */
static void
test_cts_clip_cull_vert(void)
{
   printf("== cts clip_cull vert-only ==\n");

   nir_shader *vs = spirv_to_nir_for_test(
      cts_clip_cull_vert_spv, CTS_CLIP_CULL_VERT_SPV_WORDS, MESA_SHADER_VERTEX,
      "cts clip_cull vert");
   if (vs == NULL)
      return;

   PASS_MARKER("vcc clip/cull to vec4s");
   NIR_PASS(_, vs, panvk_nir_lower_clip_cull_distance_to_vec4s);
   PASS_MARKER("vcc cull distances");
   NIR_PASS(_, vs, panvk_nir_lower_vs_cull_distances);

   unsigned b2f32_count = 0;
   nir_foreach_function_impl(impl, vs) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_alu &&
                nir_instr_as_alu(instr)->op == nir_op_b2f32)
               b2f32_count++;
         }
      }
   }

   CHECK(b2f32_count >= 4,
         "the cull conversion must run on nameless SPIR-V (%u b2f32)",
         b2f32_count);

   nir_validate_shader(vs, "after the clip_cull vertex lowering");
   ralloc_free(vs);
}

/* 一个 SSA 值是不是 b2f32 的结果，或是由 b2f32 结果拼成的向量（未写分量是
 * undef）。剔除插值量就是这个形状。 */
static bool
def_is_quantity(nir_def *def)
{
   nir_instr *instr = nir_def_instr(def);

   if (instr->type != nir_instr_type_alu)
      return false;

   nir_alu_instr *alu = nir_instr_as_alu(instr);

   if (alu->op == nir_op_b2f32)
      return true;

   if (!nir_op_is_vec(alu->op))
      return false;

   bool any = false;

   for (unsigned i = 0; i < nir_op_infos[alu->op].num_inputs; i++) {
      nir_instr *src = nir_def_instr(alu->src[i].src.ssa);

      if (src->type == nir_instr_type_undef)
         continue;
      if (src->type != nir_instr_type_alu ||
          nir_instr_as_alu(src)->op != nir_op_b2f32)
         return false;
      any = true;
   }

   return any;
}

/* 距离降低之后、I/O 降低之前核对剔除输出：写 gl_CullDistanceMESA（CULL_DIST0/1）
 * 的值是应用写的原值，不是插值量；每条这样的写旁边有一条写插值量槽
 * （panvk_CullInsideMESA）的 b2f32 结果。片元着色器读 gl_CullDistance、几何着色器
 * 读 gl_in[].gl_CullDistance 拿到的都是 CULL_DIST0/1 里的值。 */
static void
check_cull_outputs(nir_shader *nir, bool has_cull, const char *name)
{
   unsigned raw = 0, inside = 0, raw_quantity = 0, inside_other = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_deref)
               continue;

            nir_variable *var =
               nir_deref_instr_get_variable(nir_src_as_deref(intr->src[0]));
            if (var == NULL || var->data.mode != nir_var_shader_out)
               continue;

            if (var->data.location == VARYING_SLOT_CULL_DIST0) {
               raw++;
               raw_quantity += def_is_quantity(intr->src[1].ssa);
            } else if (var->data.location == PANVK_CULL_INSIDE_SLOT0) {
               inside++;
               inside_other += !def_is_quantity(intr->src[1].ssa);
            }
         }
      }
   }

   if (!has_cull) {
      CHECK(raw == 0 && inside == 0,
            "%s: a shader without cull distances must not write cull slots "
            "(%u raw, %u inside)",
            name, raw, inside);
      return;
   }

   CHECK(raw > 0, "%s: the cull distances must still be written", name);
   CHECK(raw_quantity == 0,
         "%s: CULL_DIST0/1 must keep the application's values, %u of %u "
         "stores carry the inside quantity",
         name, raw_quantity, raw);
   CHECK(inside == raw,
         "%s: every cull store needs an inside-quantity store (%u vs %u)", name,
         inside, raw);
   CHECK(inside_other == 0,
         "%s: the inside slots must only receive b2f32 quantities, %u do not",
         name, inside_other);
}

/* 开发板的全能力组合（多视口、裁剪、剔除、多边形模式都报）下的固定槽掩码，与
 * panvk_compile_shader 给 pan_compile_inputs 的取值同一个算式。 */
static uint32_t
board_fixed_varying_mask(void)
{
   return panvk_fixed_varying_mask(true) |
          panvk_clip_cull_fixed_varying_mask(true, true) |
          panvk_polygon_mode_fixed_varying_mask(true);
}

/* 代替驱动里的 panvk_lower_sysvals 与 lower_load_push_consts：几何段的参数缓冲
 * 地址、几个动态状态与统计地址用固定值，推常量一律换成 0，再交给后端。 */
static bool
substitute_gs_sysvals(nir_builder *b, nir_intrinsic_instr *intr,
                      UNUSED void *data)
{
   b->cursor = nir_before_instr(&intr->instr);

   switch (intr->intrinsic) {
   case nir_intrinsic_load_viewport_scale:
      nir_def_replace(&intr->def, nir_imm_vec3(b, 32.0f, 32.0f, 1.0f));
      return true;
   case nir_intrinsic_load_viewport_offset:
      nir_def_replace(&intr->def, nir_imm_vec3(b, 32.0f, 32.0f, 0.0f));
      return true;
   case nir_intrinsic_load_stat_query_address_poly:
      nir_def_replace(&intr->def,
                      panvk_nir_stat_query_address(
                         b, nir_imm_int64(b, 0x30000000ull),
                         nir_imm_int(b, 0x7ff), nir_intrinsic_base(intr),
                         nir_imm_int(b, 1)));
      return true;
   case nir_intrinsic_load_push_constant:
      nir_def_replace(&intr->def, nir_imm_zero(b, intr->def.num_components,
                                               intr->def.bit_size));
      return true;
   default:
      return false;
   }
}

static void
substitute_sysvals_for_backend(nir_shader *s)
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
   nir_shader_intrinsics_pass(s, substitute_gs_sysvals, nir_metadata_none,
                              NULL);
}

/* panvk_compile_nir 的后段：后处理、贴图晚期降低、sysval 替身，再按 v10 编出
 * 二进制。allow_empty 为真时接受空二进制（静态形状的主 GS 会被 poly 折空）。 */
static void
compile_segment_v10(nir_shader *s, bool allow_empty, const char *where)
{
   panvk_nir_postprocess(s, BOARD_GPU_ID, false);
   pan_nir_lower_texture_late(s, BOARD_GPU_ID);
   substitute_sysvals_for_backend(s);
   nir_validate_shader(s, where);

   struct pan_compile_inputs inputs = {
      .gpu_id = BOARD_GPU_ID,
      .gpu_variant = 0,
      .fixed_varying_mask = board_fixed_varying_mask(),
   };
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;

   pan_shader_compile(s, &inputs, &binary, &info);

   const unsigned size = util_dynarray_num_elements(&binary, uint8_t);
   CHECK(allow_empty || size > 0, "%s: compiled to an empty binary", where);
   util_dynarray_fini(&binary);
}

/* CTS clipping.user_defined 的 vert_geom 组里，几何着色器按驱动 GEOMETRY 一支的
 * 原样次序走完（panvk_vX_shader.c 的 panvk_compile_shader）：预处理、两步距离
 * 降低、panvk_lower_nir 里与这类着色器有关的几步（没有描述符与推常量，只剩
 * 拷贝降低与全局变量转局部）、panvk_nir_lower_gs（I/O 降低在它里面，前面不
 * 预先降），四段各自编出 v10 二进制。
 *
 * 开发板实测  的 44 条崩溃在这里复现：裁剪或剔除距离超过 4 个时 vec4
 * 数组占两个槽，nir_lower_io 给的槽偏移是没折叠的 iadd，poly 拆段时
 * collect_components 对它取 nir_src_as_uint，断言 nir.h
 * nir_src_is_const(src)。 */
static void
run_cts_gs_driver_order(const uint32_t *words, unsigned word_count,
                        const char *name)
{
   printf("== cts gs %s ==\n", name);
   fflush(stdout);

   nir_shader *gs =
      spirv_to_nir_for_test(words, word_count, MESA_SHADER_GEOMETRY, name);
   if (gs == NULL)
      return;

   PASS_MARKER("gs clip/cull to vec4s");
   (void)panvk_nir_lower_clip_cull_distance_to_vec4s(gs);
   PASS_MARKER("gs cull distances");
   (void)panvk_nir_lower_vs_cull_distances(gs);
   nir_validate_shader(gs, "after the geometry distance lowering");
   check_cull_outputs(gs, gs->info.cull_distance_array_size > 0, name);

   PASS_MARKER("gs panvk_lower_nir mirror");
   (void)nir_split_var_copies(gs);
   (void)nir_lower_var_copies(gs);
   (void)nir_lower_global_vars_to_local(gs);
   nir_shader_gather_info(gs, nir_shader_get_entrypoint(gs));

   /* 开发板打开 multiViewport，驱动给没写视口号的几何着色器在每个发射的顶点上
    * 补写 0 号视口；rast 段要把这个槽写进 varying。 */
   PASS_MARKER("gs init viewport index");
   CHECK(panvk_nir_init_viewport_index(gs),
         "%s: a geometry shader without gl_ViewportIndex must get viewport 0",
         name);

   PASS_MARKER("gs poly split");
   struct panvk_gs_nir gs_nir;
   const bool split = panvk_nir_lower_gs(gs, &gs_nir);
   CHECK(split, "poly split failed for %s", name);
   if (!split) {
      ralloc_free(gs);
      return;
   }

   CHECK(gs_nir.rast != NULL &&
            (gs_nir.rast->info.outputs_written & VARYING_BIT_VIEWPORT),
         "%s: the rast segment must write the viewport index slot", name);

   static const char *seg_names[] = {"rast", "main", "count", "pre"};
   nir_shader *segs[] = {gs_nir.rast, gs_nir.main, gs_nir.count, gs_nir.pre};
   for (unsigned i = 0; i < ARRAY_SIZE(segs); i++) {
      if (segs[i] == NULL)
         continue;

      printf("pass gs segment %s\n", seg_names[i]);
      fflush(stdout);

      /* rast 是 poly 新建的硬件 VS，驱动编译前再预处理一遍 */
      if (i == 0)
         pan_preprocess_nir(segs[i], BOARD_GPU_ID);

      compile_segment_v10(segs[i], i == 1, seg_names[i]);
   }

   ralloc_free(gs_nir.count);
   ralloc_free(gs_nir.rast);
   ralloc_free(gs_nir.pre);
   ralloc_free(gs);
}

/* 代替驱动里的 panvk_lower_load_vs_input（静态函数）：把 load_input 降成
 * load_attribute_pan(顶点号, 实例号, 偏移)。 */
static bool
lower_vs_input_to_attribute(nir_builder *b, nir_intrinsic_instr *intr,
                            UNUSED void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_input)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def *ld = nir_load_attribute_pan(
      b, intr->def.num_components, intr->def.bit_size, nir_load_vertex_id(b),
      nir_load_instance_id(b), nir_get_io_offset_src(intr)->ssa,
      .base = nir_intrinsic_base(intr),
      .component = nir_intrinsic_component(intr),
      .dest_type = nir_intrinsic_dest_type(intr));
   nir_def_replace(&intr->def, ld);
   return true;
}

/* 同一组用例的顶点着色器按驱动 VERTEX 一支编：两步距离降低、输入输出的驱动
 * 位置、panvk_lower_nir_io 的三步，再编 v10 二进制。sw_vs 为真时编软件变体
 * （有几何着色器时派发链的第一步就是它，no_idvs），否则编硬件变体（IDVS）。 */
static unsigned
run_cts_vs_driver_order(const uint32_t *words, unsigned word_count,
                        const char *name, bool sw_vs)
{
   printf("== cts vs %s %s ==\n", sw_vs ? "sw" : "hw", name);
   fflush(stdout);

   nir_shader *vs =
      spirv_to_nir_for_test(words, word_count, MESA_SHADER_VERTEX, name);
   if (vs == NULL)
      return 0;

   PASS_MARKER("vs clip/cull to vec4s");
   (void)panvk_nir_lower_clip_cull_distance_to_vec4s(vs);
   PASS_MARKER("vs cull distances");
   (void)panvk_nir_lower_vs_cull_distances(vs);
   check_cull_outputs(vs, vs->info.cull_distance_array_size > 0, name);

   PASS_MARKER("vs lower io");
   (void)nir_lower_global_vars_to_local(vs);
   nir_shader_gather_info(vs, nir_shader_get_entrypoint(vs));
   nir_foreach_shader_in_variable(var, vs)
      var->data.driver_location = var->data.location - VERT_ATTRIB_GENERIC0;
   /* 开发板打开 multiViewport，驱动给没写视口号的顶点着色器补写 0 号视口 */
   (void)panvk_nir_init_viewport_index(vs);
   nir_assign_io_var_locations(vs, nir_var_shader_out);
   (void)nir_lower_var_copies(vs);
   (void)nir_lower_indirect_derefs_to_if_else_trees(
      vs, nir_var_shader_in | nir_var_shader_out, UINT32_MAX);
   (void)nir_lower_io(vs, nir_var_shader_in | nir_var_shader_out,
                      glsl_type_size,
                      nir_lower_io_use_interpolated_input_intrinsics);

   PASS_MARKER("vs variant");
   /* 软件变体的输出先改写进顶点输出缓冲，再后处理（panvk_compile_nir 开头） */
   panvk_nir_postprocess(vs, BOARD_GPU_ID, sw_vs);
   nir_shader_intrinsics_pass(vs, lower_vs_input_to_attribute,
                              nir_metadata_control_flow, NULL);
   /* 实例基数的推常量位置是替身值（驱动里是图形 sysval 的 vs_sw.instance_base），
    * 下面的 substitute_sysvals_for_backend 把它代成 0。 */
   if (sw_vs)
      panvk_nir_lower_vs_sw(vs, 128u, 0x1a8);
   pan_nir_lower_texture_late(vs, BOARD_GPU_ID);
   substitute_sysvals_for_backend(vs);
   nir_validate_shader(vs, "after the vertex variant lowering");

   struct pan_compile_inputs inputs = {
      .gpu_id = BOARD_GPU_ID,
      .gpu_variant = 0,
      .no_idvs = sw_vs,
      .fixed_varying_mask = board_fixed_varying_mask(),
   };
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;

   pan_shader_compile(vs, &inputs, &binary, &info);
   const unsigned size = util_dynarray_num_elements(&binary, uint8_t);
   printf("vs %s binary %u bytes\n", sw_vs ? "sw" : "hw", size);
   util_dynarray_fini(&binary);
   ralloc_free(vs);
   return size;
}

/* 开发板实测  崩溃的 44 条：裁剪 5～8 个（两组各 4 条），裁剪加剔除合计
 * 8 个且其中一组超过 4 个（两组各 7 条），静态与动态下标各一组。每组取一条做
 * 输入，另带开发板通过的 1 个裁剪距离作对照。 */
static void
test_cts_vert_geom_distances(void)
{
   static const struct {
      const char *name;
      const uint32_t *vert;
      unsigned vert_words;
      const uint32_t *geom;
      unsigned geom_words;
   } cases[] = {
      {"clip_distance.vert_geom.1", cts_clip1_vert_spv,
       CTS_CLIP1_VERT_SPV_WORDS, cts_clip1_geom_spv, CTS_CLIP1_GEOM_SPV_WORDS},
      {"clip_distance.vert_geom.5", cts_clip5_vert_spv,
       CTS_CLIP5_VERT_SPV_WORDS, cts_clip5_geom_spv, CTS_CLIP5_GEOM_SPV_WORDS},
      {"clip_distance_dynamic_index.vert_geom.5", cts_clip5dyn_vert_spv,
       CTS_CLIP5DYN_VERT_SPV_WORDS, cts_clip5dyn_geom_spv,
       CTS_CLIP5DYN_GEOM_SPV_WORDS},
      {"clip_cull_distance.vert_geom.1_7", cts_cc17_vert_spv,
       CTS_CC17_VERT_SPV_WORDS, cts_cc17_geom_spv, CTS_CC17_GEOM_SPV_WORDS},
      {"clip_cull_distance_dynamic_index.vert_geom.1_7", cts_cc17dyn_vert_spv,
       CTS_CC17DYN_VERT_SPV_WORDS, cts_cc17dyn_geom_spv,
       CTS_CC17DYN_GEOM_SPV_WORDS},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      CHECK(run_cts_vs_driver_order(cases[i].vert, cases[i].vert_words,
                                    cases[i].name, true) > 0,
            "%s: the vertex sw variant compiled to an empty binary",
            cases[i].name);
      run_cts_gs_driver_order(cases[i].geom, cases[i].geom_words,
                              cases[i].name);
   }
}

/* 片元着色器按驱动 FRAGMENT 一支走四段注入与 I/O 降低，再编 v10 二进制。核对
 * 应用读 gl_CullDistance 的那条读取：位置在 CULL_DIST0/1（生产者写原值的槽），
 * 插值方式是应用的（不是驱动给插值量用的线性插值）；驱动的剔除判断另读两个
 * 插值量槽。 */
static void
run_cts_fs_driver_order(const uint32_t *words, unsigned word_count,
                        const char *name)
{
   const struct panvk_fs_viewport_scissor_layout fs_scissor_layout = {
      .sysval_base = 128u,
      .addr_offset = 0x120u,
      .count_offset = 0x128u,
      .entry_stride = PANVK_FS_VIEWPORT_SCISSOR_ENTRY_SIZE,
   };
   const struct panvk_fs_clip_cull_layout fs_clip_cull_layout = {
      .sysval_base = 128u,
      .clip_count_offset = 0x130u,
      .cull_count_offset = 0x134u,
   };

   printf("== cts fs %s ==\n", name);
   fflush(stdout);

   nir_shader *fs =
      spirv_to_nir_for_test(words, word_count, MESA_SHADER_FRAGMENT, name);
   if (fs == NULL)
      return;

   PASS_MARKER("fs lower_fs_viewport_scissor");
   (void)panvk_nir_lower_fs_viewport_scissor(fs, &fs_scissor_layout);
   PASS_MARKER("fs clip/cull to vec4s");
   (void)panvk_nir_lower_clip_cull_distance_to_vec4s(fs);
   PASS_MARKER("fs lower_fs_clip_distances");
   (void)panvk_nir_lower_fs_clip_distances(fs, &fs_clip_cull_layout, true,
                                           true);

   PASS_MARKER("fs assign locations + lower io");
   nir_assign_io_var_locations(fs, nir_var_shader_in);
   nir_assign_io_var_locations(fs, nir_var_shader_out);
   (void)nir_lower_io(fs, nir_var_shader_in | nir_var_shader_out,
                      glsl_type_size,
                      nir_lower_io_use_interpolated_input_intrinsics);

   unsigned raw_loads = 0, raw_noperspective = 0;
   unsigned inside_loads = 0, inside_noperspective = 0;

   nir_foreach_function_impl(impl, fs) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_load_interpolated_input)
               continue;

            const unsigned loc = nir_intrinsic_io_semantics(intr).location;
            nir_intrinsic_instr *bary = nir_src_as_intrinsic(intr->src[0]);
            const bool noperspective =
               bary != NULL && nir_intrinsic_interp_mode(bary) ==
                                  INTERP_MODE_NOPERSPECTIVE;

            if (loc == VARYING_SLOT_CULL_DIST0 ||
                loc == VARYING_SLOT_CULL_DIST1) {
               raw_loads++;
               raw_noperspective += noperspective;
            } else if (loc == PANVK_CULL_INSIDE_SLOT0 ||
                       loc == PANVK_CULL_INSIDE_SLOT1) {
               inside_loads++;
               inside_noperspective += noperspective;
            }
         }
      }
   }

   CHECK(raw_loads > 0, "%s: the application's gl_CullDistance read is missing",
         name);
   CHECK(raw_noperspective == 0,
         "%s: the application's cull read must keep its own interpolation",
         name);
   /* 两个插值量槽各读三次：像素中心与两个偏移点。 */
   CHECK(inside_loads == 6 && inside_noperspective == 6,
         "%s: the cull test must read both inside slots at three points, "
         "noperspective (%u, %u)",
         name, inside_loads, inside_noperspective);

   PASS_MARKER("fs sysval substitute + fs outputs");
   nir_shader_intrinsics_pass(fs, substitute_push_consts,
                              nir_metadata_control_flow, NULL);
   (void)nir_opt_constant_folding(fs);
   (void)pan_nir_lower_fs_outputs(fs, false);

   PASS_MARKER("fs postprocess + compile");
   panvk_nir_postprocess(fs, BOARD_GPU_ID, false);
   pan_nir_lower_texture_late(fs, BOARD_GPU_ID);
   nir_validate_shader(fs, "after the fragment injection chain");

   struct pan_compile_inputs inputs = {
      .gpu_id = BOARD_GPU_ID,
      .gpu_variant = 0,
      .fixed_varying_mask = board_fixed_varying_mask(),
   };
   inputs.valhall.use_ld_var_buf = fs->num_inputs <= 16;
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;

   pan_shader_compile(fs, &inputs, &binary, &info);
   CHECK(util_dynarray_num_elements(&binary, uint8_t) > 0,
         "%s: the fragment shader compiled to an empty binary", name);
   util_dynarray_fini(&binary);
   ralloc_free(fs);
}

/* 开发板实测  画错的 16 条片元读剔除距离用例：纯顶点组合 7 条（1_7～7_1）
 * 与 _dynamic_index 同样 7 条、两组 vert_geom.4_4_fragmentshader_read 各 1 条。
 * CTS 的片元着色器把 gl_CullDistance[n/2] 写进颜色的 b 分量，期望是顶点写的
 * ±0.5 的线性插值；驱动把 CULL_DIST0/1 换成 0/1 插值量时读到的是 1.0。几何
 * 着色器还要读 gl_in[].gl_CullDistance 与顶点写的 0.1 比较，同样要读到原值。
 * 每组取一条：顶点着色器编硬件变体（纯顶点）或软件变体（有几何着色器），几何
 * 着色器拆四段编完，片元着色器走注入编完。 */
static void
test_cts_fragment_reads_cull(void)
{
   CHECK(run_cts_vs_driver_order(
            cts_cc17fsrv_vert_spv, CTS_CC17FSRV_VERT_SPV_WORDS,
            "clip_cull_distance.vert.1_7_fragmentshader_read", false) > 0,
         "the vertex hw variant compiled to an empty binary");
   run_cts_fs_driver_order(cts_cc17fsrv_frag_spv, CTS_CC17FSRV_FRAG_SPV_WORDS,
                           "clip_cull_distance.vert.1_7_fragmentshader_read");

   CHECK(run_cts_vs_driver_order(
            cts_cc44fsr_vert_spv, CTS_CC44FSR_VERT_SPV_WORDS,
            "clip_cull_distance.vert_geom.4_4_fragmentshader_read", true) > 0,
         "the vertex sw variant compiled to an empty binary");
   run_cts_gs_driver_order(
      cts_cc44fsr_geom_spv, CTS_CC44FSR_GEOM_SPV_WORDS,
      "clip_cull_distance.vert_geom.4_4_fragmentshader_read");
   run_cts_fs_driver_order(
      cts_cc44fsr_frag_spv, CTS_CC44FSR_FRAG_SPV_WORDS,
      "clip_cull_distance.vert_geom.4_4_fragmentshader_read");
}

/* CTS geometry.layered 全组（与 geometry.varying.vertex_no_op_geometry_out_1）的
 * 顶点着色器是空的 main，几何着色器按常数位置发三角形带。开发板实测  这
 * 100 条全部画错，连不写层号的 render_to_default_layer 也是：硬件顶点变体编出空
 * 二进制，绘制入口按"没有顶点着色器"把整次绘制跳过了，几何着色器根本没运行。这里
 * 钉住这个前提（硬件变体 0 字节、软件变体非空、几何四段都编得出），绘制侧的判定
 * 见 panvk_cmd_gs_params_test 的 panvk_draw_skip_without_vs。 */
static void
test_cts_layered_empty_vs(void)
{
   const char *name = "geometry.layered.2d_array.64_64_4.render_to_default_layer";

   CHECK(run_cts_vs_driver_order(cts_layered_vert_spv,
                                 CTS_LAYERED_VERT_SPV_WORDS, name, false) == 0,
         "%s: the empty vertex shader is expected to compile to an empty "
         "hardware binary",
         name);
   CHECK(run_cts_vs_driver_order(cts_layered_vert_spv,
                                 CTS_LAYERED_VERT_SPV_WORDS, name, true) > 0,
         "%s: the software vertex variant must not be empty", name);
   run_cts_gs_driver_order(cts_layered_geom_spv, CTS_LAYERED_GEOM_SPV_WORDS,
                           name);

   /* fragment_operations.scissor.multi_viewport 的顶点着色器只传颜色、不写
    * gl_Position，几何着色器按常数位置发全屏四边形：同一个前提。 */
   const char *mv = "fragment_operations.scissor.multi_viewport";
   CHECK(run_cts_vs_driver_order(cts_scissor_mv_vert_spv,
                                 CTS_SCISSOR_MV_VERT_SPV_WORDS, mv, false) == 0,
         "%s: a vertex shader without gl_Position is expected to compile to "
         "an empty hardware binary",
         mv);
   CHECK(run_cts_vs_driver_order(cts_scissor_mv_vert_spv,
                                 CTS_SCISSOR_MV_VERT_SPV_WORDS, mv, true) > 0,
         "%s: the software vertex variant must not be empty", mv);
}

/* 只写流输出的顶点着色器（CTS dEQP-VK.transform_feedback.fuzz.2_level_array.vec4
 * .vertex，开发板实测读回 64 字节全 0）：只写带 xfb_offset 的输出块，不写
 * gl_Position。后端在 IDVS 的位置段为空时连 varying 段也不编（bifrost_compile.c 的
 * bi_compile_variant），硬件变体因此是 0 字节、SPD 不分配；软件变体把四个输出写进
 * 顶点输出缓冲，非空。这里钉住这个前提：绘制入口不能只凭硬件变体的空二进制跳过
 * 这种绘制，判定见 panvk_cmd_gs_params_test 的 panvk_draw_skip_without_vs。 */
static void
test_cts_xfb_only_vs(void)
{
   const char *name = "transform_feedback.fuzz.2_level_array.vec4.vertex";

   CHECK(run_cts_vs_driver_order(xfb_fuzz_2_level_array_vec4_spv,
                                 XFB_FUZZ_2_LEVEL_ARRAY_VEC4_SPV_WORDS, name,
                                 false) == 0,
         "%s: a vertex shader that only writes transform feedback outputs is "
         "expected to compile to an empty hardware binary",
         name);
   CHECK(run_cts_vs_driver_order(xfb_fuzz_2_level_array_vec4_spv,
                                 XFB_FUZZ_2_LEVEL_ARRAY_VEC4_SPV_WORDS, name,
                                 true) > 0,
         "%s: the software vertex variant must not be empty", name);
}

/* 数应用槽（VARYING_SLOT_VAR0 起）上的 noperspective 读取：total 是条数，
 * lowered 是"只被一条 fmul 用、另一个乘数是 load_frag_coord_zw_pan"的条数，即
 * 正好乘了一次片元坐标的 w。 */
static void
count_noperspective_loads(nir_shader *fs, unsigned *total, unsigned *lowered)
{
   *total = 0;
   *lowered = 0;

   nir_foreach_function_impl(impl, fs) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_load_interpolated_input)
               continue;

            nir_intrinsic_instr *bary = nir_src_as_intrinsic(intr->src[0]);
            if (bary == NULL ||
                nir_intrinsic_interp_mode(bary) != INTERP_MODE_NOPERSPECTIVE ||
                nir_intrinsic_io_semantics(intr).location < VARYING_SLOT_VAR0)
               continue;

            (*total)++;

            if (list_length(&intr->def.uses) != 1)
               continue;

            nir_src *use =
               list_first_entry(&intr->def.uses, nir_src, use_link);
            if (nir_src_is_if(use))
               continue;

            nir_instr *user = nir_src_parent_instr(use);
            if (user->type != nir_instr_type_alu ||
                nir_instr_as_alu(user)->op != nir_op_fmul)
               continue;

            nir_alu_instr *mul = nir_instr_as_alu(user);
            nir_def *other = mul->src[0].src.ssa == &intr->def
                                ? mul->src[1].src.ssa
                                : mul->src[0].src.ssa;

            if (nir_def_is_intrinsic(other) &&
                nir_def_as_intrinsic(other)->intrinsic ==
                   nir_intrinsic_load_frag_coord_zw_pan)
               (*lowered)++;
         }
      }
   }
}

/* 数 load_frag_coord_zw_pan 的 w 分量（component 3）读取。 */
static unsigned
count_frag_w_loads(nir_shader *fs)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, fs) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic == nir_intrinsic_load_frag_coord_zw_pan &&
                nir_intrinsic_component(intr) == 3)
               n++;
         }
      }
   }

   return n;
}

/* 走到 panvk_compile_nir 入口为止的片元路径：驱动的预处理、inject 为真时加开发板
 * 能力全开的四段注入、I/O 降低与输出降低。注入段读的推常量留着（驱动里它们是
 * 运行期的值），注入的分支因此留在程序里，与开发板相同。 */
static nir_shader *
linterp_fs_until_compile(bool inject, const char *name)
{
   const struct panvk_fs_viewport_scissor_layout fs_scissor_layout = {
      .sysval_base = 128u,
      .addr_offset = 0x120u,
      .count_offset = 0x128u,
      .entry_stride = PANVK_FS_VIEWPORT_SCISSOR_ENTRY_SIZE,
   };
   const struct panvk_fs_clip_cull_layout fs_clip_cull_layout = {
      .sysval_base = 128u,
      .clip_count_offset = 0x130u,
      .cull_count_offset = 0x134u,
   };
   const struct panvk_fs_polygon_facing_layout fs_facing_layout = {
      .sysval_base = 128u,
      .facing_offset = 0x138u,
   };

   nir_shader *fs = spirv_to_nir_for_test(
      cts_linterp_frag_spv, CTS_LINTERP_FRAG_SPV_WORDS, MESA_SHADER_FRAGMENT,
      name);
   if (fs == NULL)
      return NULL;

   if (inject) {
      (void)panvk_nir_lower_fs_viewport_scissor(fs, &fs_scissor_layout);
      (void)panvk_nir_lower_clip_cull_distance_to_vec4s(fs);
      (void)panvk_nir_lower_fs_clip_distances(fs, &fs_clip_cull_layout, true,
                                              true);
      (void)panvk_nir_lower_fs_polygon_facing(fs, &fs_facing_layout);
   }

   nir_assign_io_var_locations(fs, nir_var_shader_in);
   nir_assign_io_var_locations(fs, nir_var_shader_out);
   (void)nir_lower_io(fs, nir_var_shader_in | nir_var_shader_out,
                      glsl_type_size,
                      nir_lower_io_use_interpolated_input_intrinsics);
   (void)pan_nir_lower_fs_outputs(fs, false);
   nir_validate_shader(fs, "linear_interpolation fs before compile");
   return fs;
}

/* 开发板实测  画错的 5 条 draw.*.linear_interpolation（最大差约 0.47）：
 * 片元着色器三处读 noperspective 输入（interpolateAtOffset 两处、
 * interpolateAtSample 一处）。后端的 pan_nir_lower_noperspective_fs 只在入口块里找
 * 这类读取；驱动的注入在开头加了分支，读取落在后面的块里，后端一条都不乘
 * （复现开发板的错），顶点端照乘。panvk_nir_postprocess 先补上，后端不再重复。
 * 不注入时读取都在入口块，仍由后端处理。 */
static void
test_cts_linear_interpolation(void)
{
   const char *name = "draw.renderpass.linear_interpolation.offset_min_1_sample";

   printf("== cts fs %s ==\n", name);
   fflush(stdout);

   for (int inject = 0; inject <= 1; inject++) {
      unsigned total, lowered;

      /* 只有后端那一步：注入时复现开发板的错（一条都不乘）。 */
      nir_shader *fs = linterp_fs_until_compile(inject, name);
      if (fs == NULL)
         return;

      const bool backend_only = pan_nir_lower_noperspective_fs(fs);
      count_noperspective_loads(fs, &total, &lowered);
      CHECK(total == 3, "inject=%d: %u noperspective reads, want 3", inject,
            total);
      if (inject) {
         CHECK(!backend_only && lowered == 0,
               "inject=%d: the backend alone is expected to skip all reads "
               "(lowered %u of %u)",
               inject, lowered, total);
      } else {
         CHECK(backend_only && lowered == total,
               "inject=%d: the backend alone must lower all reads (%u of %u)",
               inject, lowered, total);
      }
      ralloc_free(fs);

      /* 驱动次序：panvk_nir_postprocess 先运行 panvk_nir_lower_fs_noperspective，
       * 再进 pan_postprocess_nir（里面是后端那一步）。逐条核对正好乘一次。 */
      fs = linterp_fs_until_compile(inject, name);
      if (fs == NULL)
         return;

      const bool ours = panvk_nir_lower_fs_noperspective(fs);
      const bool backend = pan_nir_lower_noperspective_fs(fs);
      count_noperspective_loads(fs, &total, &lowered);
      CHECK(ours == (inject != 0) && backend == !inject,
            "inject=%d: exactly one of the two passes must run (panvk %d, "
            "backend %d)",
            inject, ours, backend);
      CHECK(total == 3 && lowered == total,
            "inject=%d: every noperspective read must be multiplied by w once "
            "(%u of %u)",
            inject, lowered, total);
      ralloc_free(fs);

      /* 整条 panvk_nir_postprocess 走完：三处读取各有一条取 w。 */
      fs = linterp_fs_until_compile(inject, name);
      if (fs == NULL)
         return;

      panvk_nir_postprocess(fs, BOARD_GPU_ID, false);
      nir_validate_shader(fs, "linear_interpolation fs after postprocess");
      const unsigned w_loads = count_frag_w_loads(fs);
      CHECK(w_loads == 3, "inject=%d: %u frag w reads after postprocess, want 3",
            inject, w_loads);
      ralloc_free(fs);
   }
}

/* 被写坏的 SPIR-V：解析失败要返回 NULL，进程不能终止。
 *
 * 开发板实测：一致性测试的着色器缓存文件被并行的几个 deqp-vk 进程写坏，读回的
 * SPIR-V 前一段是原样，从缓存记录的第 4096 或 8192 字节（记录头 16 字节，即
 * SPIR-V 的第 4080 或 8176 字节）起是另一条记录的内容。两次的出错行：
 *   SPIR-V id 1087651569 is out-of-bounds，4076 bytes into the SPIR-V binary
 *   SPIR-V id 1634684016 is out-of-bounds，8172 bytes into the SPIR-V binary
 * 1087651569 是 0x40D43EF1；1634684016 是 0x616F4C70，按小端是 ASCII "pLoa"。
 * 驱动没有 skip_os_break_in_debug_build，带断言的构建在 _vtn_fail 的
 * os_break 终止进程。
 *
 * 这里取开发板存下的真实 SPIR-V，按同样的两种形态写坏：
 *   形态一：第 4080 字节起 4096 字节换成另一条缓存记录的开头（记录长度、哈希
 *     0x40D43EF1、格式、SPIR-V 长度，后接另一份 SPIR-V 的开头）。
 *   形态二：第 8176 字节起 4096 字节换成 ASCII 文本，每 4 字节是 "pLoa"。
 * 按驱动的选项解析，两种形态都必须返回 NULL；本用例之后的输出仍然出现。 */
static void
test_corrupt_spirv_returns_null(void)
{
   enum { COVER_WORDS = 4096 / 4 };
   static const unsigned offsets_B[2] = {4080, 8176};
   const struct spirv_to_nir_options opts = board_spirv_options();
   const struct godot_spv_entry *donor = &godot_spv_entries[0];
   unsigned tested = 0;

   CHECK(opts.skip_os_break_in_debug_build,
         "the driver's SPIR-V options skip the breakpoint on a parse failure");

   for (size_t i = 0; i < ARRAY_SIZE(godot_spv_entries); i++) {
      const struct godot_spv_entry *e = &godot_spv_entries[i];

      /* 两段覆盖都要落在码流里面 */
      if (e == donor || e->word_count < (8176 + 4096) / 4 ||
          strcmp(e->stage, "comp") != 0)
         continue;

      for (unsigned form = 0; form < 2; form++) {
         uint32_t *words = malloc(e->word_count * sizeof(uint32_t));
         const unsigned at = offsets_B[form] / 4;

         CHECK(words != NULL, "allocation of %u words", e->word_count);
         if (words == NULL)
            return;

         memcpy(words, e->words, e->word_count * sizeof(uint32_t));

         if (form == 0) {
            words[at + 0] = 16 + donor->word_count * 4 + 4;
            words[at + 1] = 0x40D43EF1u;
            words[at + 2] = 0;
            words[at + 3] = donor->word_count * 4;
            memcpy(&words[at + 4], donor->words,
                   (COVER_WORDS - 4) * sizeof(uint32_t));
         } else {
            for (unsigned w = 0; w < COVER_WORDS; w++)
               words[at + w] = 0x616F4C70u;
         }

         printf("== corrupt form %u of %s ==\n", form + 1, e->blake3);
         fflush(stdout);

         nir_shader *nir =
            spirv_to_nir(words, e->word_count, NULL, 0, MESA_SHADER_COMPUTE,
                         "main", &opts,
                         pan_get_nir_shader_compiler_options(GPU_ARCH));

         CHECK(nir == NULL,
               "corrupt SPIR-V (form %u, %u bytes in) of %s must not parse",
               form + 1, offsets_B[form], e->blake3);
         ralloc_free(nir);
         free(words);
         tested++;
      }

      /* 两份样本各两种形态 */
      if (tested >= 4)
         break;
   }

   CHECK(tested == 4, "four corrupt inputs were parsed, got %u", tested);
}

int
main(void)
{
   char err[256] = "";

   glsl_type_singleton_init_or_ref();

   offline = malloc(sizeof(*offline));
   if (offline == NULL ||
       !panvk_per_arch(offline_init)(offline, PANVK_OFFLINE_BOARD_GPU_ID,
                                     PANVK_OFFLINE_BOARD_GPU_VARIANT,
                                     PANVK_OFFLINE_BOARD_SHADER_PRESENT, err,
                                     sizeof(err))) {
      printf("RESULT fail (offline device: %s)\n", err);
      return 1;
   }

   test_all_godot_spv();
   fflush(stdout);
   test_cts_vert_geom();
   fflush(stdout);
   test_cts_clip_cull_vert();
   fflush(stdout);
   test_cts_vert_geom_distances();
   fflush(stdout);
   test_cts_fragment_reads_cull();
   fflush(stdout);
   test_cts_layered_empty_vs();
   fflush(stdout);
   test_cts_xfb_only_vs();
   fflush(stdout);
   test_cts_linear_interpolation();
   fflush(stdout);
   test_corrupt_spirv_returns_null();
   fflush(stdout);

   printf("RESULT %s (%d failure(s))\n", failures ? "fail" : "pass", failures);

   free(offline);
   glsl_type_singleton_decref();
   return failures ? 1 : 0;
}
