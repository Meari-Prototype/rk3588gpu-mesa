/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 多边形模式几何着色器的离线编译单测。
 *
 * 用例直接在 NIR 上生成（与应用无关，没有 SPIR-V）：LINE 与 POINT 两种模式，输出
 * 位取"只有位置"与"位置加普通 varying、点大小、视口号、裁剪与剔除距离"两组，距离
 * 个数取 0 与"裁剪 5 加剔除 3"。每个用例走驱动同序的降低（panvk_nir_lower_gs，
 * 内部调 poly 拆四段），按 v10 把四段各编一遍，断言：
 *   1. 输入图元是三角形、输出图元是线带或点、输入 3 个输出顶点 4 或 3 个；
 *   2. 剔除是运行时的（cullMode 与 frontFace 走 sysval、不进键）：替身值非 0 时
 *      poly 拆出的形状是动态索引，count 与主 GS 两段都在；替身值为 0（NONE）时
 *      折成静态、主 GS 折空；
 *   3. 朝向输出占 VARYING_SLOT_FACE（槽号 24），每个输出顶点写一次，不是输入；
 *   4. cullMode 与正面方向两个 sysval 各读一次（32 位推常量读取）；
 *   5. POINT 模式点大小写 1.0、不搬应用写的点大小；LINE 模式没有点大小的输出
 *      （poly 会把线带的点大小剔掉）。
 *
 * 四种剔除模式（NONE、FRONT、BACK、FRONT_AND_BACK）与两种正面方向
 * （COUNTER_CLOCKWISE、CLOCKWISE）按 SDK 头文件每个取值都过一遍生成与编译：这些
 * 取值是动态状态，绘制时写进 sysval（由绘制入口接），同一个键生成的着色器相同。
 * 单测把它们当替身值在拆四段前代进 NIR（驱动在 panvk_compile_nir 里把推常量换成
 * FAU 的读，这一步单测里没有）：cullMode 为 0（NONE）时剔除折成常数、poly 把形状
 * 折成静态（count 段没有、主 GS 折空），其余取值剔除的顶点数仍是运行时的、形状
 * 保持动态索引。剔除的行为核对靠 vkgeom -raster 的六个用例
 * （rk3588gpu-win/docs/vulkan/raster/fill-mode/testing.md）与开发板 CTS。
 *
 * 另有三个独立小节：朝向算式的数值钉（三角形位置当常量代进，朝向输出折成常数后
 * 核对取值）、固定槽掩码（fillModeNonSolid 打开时朝向槽进掩码，各槽的偏移
 * 互不相同、不与视口号和距离槽冲突；不打开时不加位）与键的哈希与比较。
 *
 * 另测多边形模式选路（test_route，panvk_polygon_mode_route 纯函数，输入取开发板
 * vkgeom 点模式三笔与绕向一笔的实际管线状态）。
 *
 * 深度偏移一节（test_depth_bias 等三个函数）：硬件只对三角形图元加深度偏移，
 * 线框与点填充的偏移由这个几何着色器按原三角形加在输出顶点的深度上。三角形位置、
 * 视口参数与偏移参数当常量代进，折叠后核对每个输出顶点的窗口深度。输入取开发板
 * 上失败的两条 CTS 用例的状态（深度 0.18、BIAS constant -700、D16_UNORM、视口
 * 100×100），判据取用例自己的：量化成 16 位后要小于先画的 0.17。另核斜率项、
 * depthBiasClamp、24 位与浮点深度的最小可分辨差、视口深度范围、近平面内的夹持、
 * w 不为 1 的顶点，以及没开偏移时深度的位形不变。
 *
 * 线带顶点序一节（test_line_strip_order）：线模式的线带按应用给出的顶点序输出，
 * 三角形带的奇数号三角形要把 poly 对调的两个顶点换回。输入取开发板失败的 CTS
 * 剔除用例的 6 个顶点；输入拓扑、图元号与 provoking 顶点约定当常量代进，折叠后
 * 核输出位置的次序、属性取自同一个输入顶点、朝向不变。图元重启的索引带
 * （test_unrolled_strip_order）先由展开的 CPU 版（src/poly/prim.h 的
 * poly_unroll_restart_swapped_cpu，逐图元的顶点映射与对调标志同展开内核）换成
 * 列表，核展开后的索引与对调标志，再把每个图元连同它的标志交给生成器，核线带
 * 仍按应用给出的顶点序输出。
 *
 * 应用几何着色器的多边形模式变体一节（test_app_gs_pure、test_app_gs_lowering）：
 * 选路的纯函数之外，在一个发两条条带（两个逆时针、一个顺时针三角形）的应用几何
 * 着色器上并进换法，四种剔除模式、两种正面方向与三种输出（线带、线段列表、点）
 * 各折成常数一次，核对换出的顶点次序、位置、属性与朝向，背面三角形在剔除打开
 * 时不出；另走一遍驱动同序的拆段并按 v10 编译。尚未上板运行，剔除与正面方向的
 * 取值按 SDK 头文件的每个枚举值各输入一遍。
 *
 * 运行时的参数缓冲地址与视口 sysval 在这里用固定值代替（同 panvk_passthrough_gs_
 * test.c）；cullMode、正面方向与视口数组这些图形 sysval 用替身值，深度偏移的几个
 * 字只在深度偏移的用例里用替身值，其余用例留成推常量读取，离线编译原样保留。
 */
// 文档：VK-RAST-FILL

#include "genxml/gen_macros.h"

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
#include "panfrost/compiler/pan_compiler.h"
#include "panfrost/compiler/pan_nir.h"
#include "util/macros.h"

#include "poly/geometry.h"
#include "poly/nir/poly_nir.h"

#include "panvk_clip_cull.h"
#include "panvk_cmd_gs_params.h"
#include "panvk_nir_lower_gs.h"
#include "panvk_nir_lower_poly.h"
#include "panvk_polygon_mode_draw.h"
#include "panvk_polygon_mode_gs.h"
#include "panvk_viewport_array.h"

/* 本开发板的 GPU_ID（arch 10、PROD 0x6、VER 0x700） */
#define BOARD_GPU_ID 0xa8670005u
#define GPU_ARCH     10u

/* 驱动填 panvk_polygon_mode_gs_layout 的来源（panvk_vX_device.c）：
 * sysval_base 取 SYSVALS_PUSH_CONST_BASE，各偏移取图形 sysval 结构体里的 offsetof。
 * 单测不链 panvk_shader.h（要 vulkan 运行时的一组头），偏移当标签用：核对生成出来
 * 的推常量读取与传进去的标签一致。 */
#define TEST_SYSVAL_BASE        128u
#define TEST_CULL_MODE_OFFSET   0x130u
#define TEST_FRONT_CCW_OFFSET   0x134u
#define TEST_VP_ADDR_OFFSET     0x138u
#define TEST_VP_COUNT_OFFSET    0x140u
#define TEST_VP_SCALE_OFFSET    0x148u
#define TEST_VP_OFFSET_OFFSET   0x154u
#define TEST_DEPTH_BIAS_OFFSET  0x160u
#define TEST_NDC_MIN_OFFSET     0x170u
#define TEST_SWAPPED_FLAGS_OFFSET 0x174u

static const struct panvk_polygon_mode_gs_layout layout = {
   .sysval_base = TEST_SYSVAL_BASE,
   .cull_mode_offset = TEST_CULL_MODE_OFFSET,
   .front_ccw_offset = TEST_FRONT_CCW_OFFSET,
   .viewport_addr_offset = TEST_VP_ADDR_OFFSET,
   .viewport_count_offset = TEST_VP_COUNT_OFFSET,
   .viewport_scale_offset = TEST_VP_SCALE_OFFSET,
   .viewport_offset_offset = TEST_VP_OFFSET_OFFSET,
   .viewport_entry_stride = PANVK_VIEWPORT_ARRAY_ENTRY_SIZE,
   .depth_bias_offset = TEST_DEPTH_BIAS_OFFSET,
   .depth_ndc_min_offset = TEST_NDC_MIN_OFFSET,
   .swapped_flags_offset = TEST_SWAPPED_FLAGS_OFFSET,
};

static int failures;

/* 没有 16 位 varying 的键：下面这些用例的顶点（或域）着色器输出全是 32 位。 */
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

/* 图形 sysval 替身的取值。cull_mode 与 front_ccw 按用例给；视口数组给 1 个活动
 * 视口、地址 0x40000000（load_global 保留，编译器折不动）；视口 0 的缩放给
 * 1.0f 的位形（0x3F800000）。 */
struct stub_values {
   uint32_t cull_mode;
   uint32_t front_ccw;

   /* 深度偏移的用例才给下面这一组：视口 0 的缩放（x、y、z）与偏移的 z、深度偏移
    * 的四个字、裁剪空间深度的下界。depth 为假时视口缩放的 x、y 给 1.0，其余的
    * 字不换，留成推常量读取（与运行时同形，偏移的计算不被折掉）。 */
   bool depth;
   float scale[3];
   float offset_z;
   struct panvk_polygon_mode_depth_bias bias;
   float ndc_min;
};

static bool
stub_polygon_sysval(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   const struct stub_values *v = data;

   if (intr->intrinsic != nir_intrinsic_load_push_constant)
      return false;
   if (nir_intrinsic_base(intr) != TEST_SYSVAL_BASE)
      return false;
   if (!nir_src_is_const(intr->src[0]))
      return false;

   const uint32_t offset = nir_src_as_uint(intr->src[0]);

   /* 先落光标再造替身值：造值用的就是这把构建器，光标没落时会插到上一次替换
    * 留下的已释放位置。 */
   b->cursor = nir_before_instr(&intr->instr);

   nir_def *val = NULL;

   if (offset == TEST_CULL_MODE_OFFSET)
      val = nir_imm_int(b, v->cull_mode);
   else if (offset == TEST_FRONT_CCW_OFFSET)
      val = nir_imm_int(b, v->front_ccw);
   else if (offset == TEST_VP_COUNT_OFFSET)
      val = nir_imm_int(b, 1);
   else if (offset == TEST_VP_ADDR_OFFSET)
      val = nir_imm_int64(b, 0x40000000ull);
   else if (offset == TEST_VP_SCALE_OFFSET)
      val = v->depth ? nir_imm_vec2(b, v->scale[0], v->scale[1])
                     : nir_imm_ivec2(b, 0x3F800000, 0x3F800000);
   else if (!v->depth)
      /* 留成运行时的推常量读取：编译器只认基准为 0 的读法（驱动在
       * panvk_compile_nir 里把图形 sysval 换成 FAU 的读，这一步单测里没有），
       * 这里按原偏移换成基准 0。 */
      val = nir_load_push_constant(b, intr->def.num_components,
                                   intr->def.bit_size, nir_imm_int(b, offset),
                                   .base = 0, .range = 0);
   else if (offset == TEST_VP_SCALE_OFFSET + 8)
      val = nir_imm_float(b, v->scale[2]);
   else if (offset == TEST_VP_OFFSET_OFFSET + 8)
      val = nir_imm_float(b, v->offset_z);
   else if (offset == TEST_DEPTH_BIAS_OFFSET +
                         offsetof(struct panvk_polygon_mode_depth_bias, constant))
      val = nir_imm_float(b, v->bias.constant);
   else if (offset == TEST_DEPTH_BIAS_OFFSET +
                         offsetof(struct panvk_polygon_mode_depth_bias, slope))
      val = nir_imm_float(b, v->bias.slope);
   else if (offset == TEST_DEPTH_BIAS_OFFSET +
                         offsetof(struct panvk_polygon_mode_depth_bias, clamp))
      val = nir_imm_float(b, v->bias.clamp);
   else if (offset == TEST_DEPTH_BIAS_OFFSET +
                         offsetof(struct panvk_polygon_mode_depth_bias, float_r))
      val = nir_imm_int(b, v->bias.float_r);
   else if (offset == TEST_NDC_MIN_OFFSET)
      val = nir_imm_float(b, v->ndc_min);
   else
      return false;

   nir_def_replace(&intr->def, val);
   return true;
}

static void
stub_polygon_sysvals(nir_shader *s, const struct stub_values *v)
{
   nir_shader_intrinsics_pass(s, stub_polygon_sysval, nir_metadata_none,
                              (void *)v);
}

/* 线带顶点序读的运行时输入的替身：输入拓扑（enum mesa_prim）、图元号与
 * provoking 顶点约定（1 为取最后一个顶点）。驱动里前两个由 poly 降成几何参数
 * 缓冲与调用号的读取，第三个是图形 sysval；这里在拆段之前直接代成常数，折叠后
 * 输出顶点的次序是确定的。
 *
 * 图元重启的索引带另有两个：has_flags 是图形 sysval 的展开标志开关，
 * swapped_flag 是展开内核为这个图元存的对调标志（生成器里唯一的 8 位
 * load_global）。flat_mask 是片元着色器的平直输入槽（nir_load_flat_mask，驱动里
 * 由 poly 降成几何参数缓冲的 flat_outputs）。 */
struct draw_inputs {
   enum mesa_prim topology;
   uint32_t primitive_id;
   uint32_t provoking_last;
   uint32_t has_flags;
   uint32_t swapped_flag;
   uint64_t flat_mask;
};

static bool
stub_draw_input(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   const struct draw_inputs *in = data;
   uint64_t val;

   switch (intr->intrinsic) {
   case nir_intrinsic_load_push_constant:
      if (nir_intrinsic_base(intr) != TEST_SYSVAL_BASE ||
          !nir_src_is_const(intr->src[0]) ||
          nir_src_as_uint(intr->src[0]) != TEST_SWAPPED_FLAGS_OFFSET)
         return false;
      val = in->has_flags;
      break;
   case nir_intrinsic_load_global:
      if (intr->def.bit_size != 8)
         return false;
      val = in->swapped_flag;
      break;
   case nir_intrinsic_load_input_topology_poly:
      val = in->topology;
      break;
   case nir_intrinsic_load_primitive_id:
      val = in->primitive_id;
      break;
   case nir_intrinsic_load_provoking_last:
      val = in->provoking_last;
      break;
   case nir_intrinsic_load_flat_mask:
      val = in->flat_mask;
      break;
   default:
      return false;
   }

   b->cursor = nir_before_instr(&intr->instr);
   nir_def_replace(&intr->def, nir_imm_intN_t(b, val, intr->def.bit_size));
   return true;
}

static void
stub_draw_inputs(nir_shader *s, const struct draw_inputs *in)
{
   nir_shader_intrinsics_pass(s, stub_draw_input, nir_metadata_none, (void *)in);
}

/* 替身代进以后把常数折到底。读对调标志的那一段在条件分支里（开关为 0 时不能
 * 去读），条件成了常数以后要连分支一起消掉，输出的值才是常数。 */
static void
fold_constants(nir_shader *s)
{
   bool progress;

   do {
      progress = nir_opt_constant_folding(s);
      progress |= nir_opt_dead_cf(s);
   } while (progress);
}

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

/* 按 v10 编一遍，返回二进制字节数。allow_empty 为真时接受空二进制（静态形状的
 * 主 GS 被 poly 折空，绘制时按空二进制跳过派发）。 */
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

/* 数 store_output 里某个 varying 槽的条数。 */
static unsigned
count_stores_at_location(nir_shader *s, gl_varying_slot location)
{
   unsigned num = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic == nir_intrinsic_store_output &&
                nir_intrinsic_io_semantics(intr).location == location)
               num++;
         }
      }
   }

   return num;
}

/* 数 base 加 offset 处的 32 位推常量读取（图形 sysval 的读法）。 */
static unsigned
count_sysval_loads(nir_shader *s, uint32_t offset)
{
   unsigned num = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic != nir_intrinsic_load_push_constant)
               continue;

            if (nir_intrinsic_base(intr) != TEST_SYSVAL_BASE)
               continue;

            if (nir_src_is_const(intr->src[0]) &&
                nir_src_as_uint(intr->src[0]) == offset)
               num++;
         }
      }
   }

   return num;
}

/* 一个用例。point_mode 为真时是 VK_POLYGON_MODE_POINT，否则是 VK_POLYGON_MODE_LINE；
 * line_strip 为真时按缺省做法输出线带，为假时按对照做法输出线段列表。 */
static void
test_case_one(bool point_mode, bool line_strip, uint64_t outputs,
              uint8_t clip_count, uint8_t cull_count, uint32_t cull_stub,
              uint32_t front_stub, const char *name)
{
   struct panvk_polygon_mode_gs_key key;

   panvk_polygon_mode_gs_key_init(&key, MESA_PRIM_TRIANGLES, outputs, no_io16,
                                  clip_count, cull_count, point_mode);
   key.line_list = !line_strip;

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "%s", name);

   panvk_nir_polygon_mode_gs(&b, &key, &layout);

   /* 线模式缺省是线带（每个三角形 4 个输出顶点），对照做法是线段列表（6 个）。 */
   const enum mesa_prim want_out =
      point_mode ? MESA_PRIM_POINTS
                 : (line_strip ? MESA_PRIM_LINE_STRIP : MESA_PRIM_LINES);
   const unsigned want_vertices_out = point_mode ? 3 : (line_strip ? 4 : 6);

   CHECK(b.shader->info.stage == MESA_SHADER_GEOMETRY,
         "%s: stage %u", name, b.shader->info.stage);
   CHECK(b.shader->info.gs.input_primitive == MESA_PRIM_TRIANGLES,
         "%s: input primitive %u, want %u", name,
         b.shader->info.gs.input_primitive, MESA_PRIM_TRIANGLES);
   CHECK(b.shader->info.gs.output_primitive == want_out,
         "%s: output primitive %u, want %u", name,
         b.shader->info.gs.output_primitive, want_out);
   CHECK(b.shader->info.gs.vertices_in == 3, "%s: vertices_in %u, want 3",
         name, b.shader->info.gs.vertices_in);
   CHECK(b.shader->info.gs.vertices_out == want_vertices_out,
         "%s: vertices_out %u, want %u", name, b.shader->info.gs.vertices_out,
         want_vertices_out);
   CHECK(b.shader->info.gs.invocations == 1, "%s: invocations %u", name,
         b.shader->info.gs.invocations);
   CHECK(b.shader->info.gs.active_stream_mask == 1,
         "%s: active_stream_mask 0x%x", name,
         b.shader->info.gs.active_stream_mask);
   CHECK(b.shader->info.clip_distance_array_size == clip_count,
         "%s: clip_distance_array_size %u, want %u", name,
         b.shader->info.clip_distance_array_size, clip_count);
   CHECK(b.shader->info.cull_distance_array_size == cull_count,
         "%s: cull_distance_array_size %u, want %u", name,
         b.shader->info.cull_distance_array_size, cull_count);

   /* 朝向输出：每个输出顶点写一次 FACE 槽，朝向不是输入。 */
   CHECK(b.shader->info.outputs_written & VARYING_BIT_FACE,
         "%s: facing output missing", name);
   CHECK(!(b.shader->info.inputs_read & VARYING_BIT_FACE),
         "%s: facing slot read as an input", name);
   CHECK(count_stores_at_location(b.shader, PANVK_POLYGON_MODE_GS_FACING_SLOT) ==
            want_vertices_out,
         "%s: %u facing stores, want %u", name,
         count_stores_at_location(b.shader, PANVK_POLYGON_MODE_GS_FACING_SLOT),
         want_vertices_out);

   /* 剔除模式与正面方向各读一次 sysval。 */
   CHECK(count_sysval_loads(b.shader, TEST_CULL_MODE_OFFSET) == 1,
         "%s: %u cull mode sysval loads, want 1",
         name, count_sysval_loads(b.shader, TEST_CULL_MODE_OFFSET));
   CHECK(count_sysval_loads(b.shader, TEST_FRONT_CCW_OFFSET) == 1,
         "%s: %u front face sysval loads, want 1",
         name, count_sysval_loads(b.shader, TEST_FRONT_CCW_OFFSET));

   if (point_mode) {
      /* POINT 模式点大小写 1.0，不搬应用写的点大小。 */
      CHECK(count_stores_at_location(b.shader, VARYING_SLOT_PSIZ) == 3,
            "%s: %u point size stores, want 3",
            name, count_stores_at_location(b.shader, VARYING_SLOT_PSIZ));
   } else if (!(outputs & VARYING_BIT_PSIZ)) {
      CHECK(count_stores_at_location(b.shader, VARYING_SLOT_PSIZ) == 0,
            "%s: line mode writes %u point size values, want 0",
            name, count_stores_at_location(b.shader, VARYING_SLOT_PSIZ));
   }

   /* 图形 sysval 换成替身值（驱动在 panvk_compile_nir 里把推常量换成 FAU 的读，
    * 这一步单测里没有，同 panvk_clip_cull_test.c 的替身）。替身放在拆四段之前：
    * cullMode 为 0（NONE）时剔除折成常数，poly 能把形状折成静态；其余取值剔出
    * 的顶点数仍是运行时的，形状保持动态索引——替身值因此是有作用的输入，不是
    * 摆设。运行时 sysval 不是常数，绘制时四种取值都走动态路径。
    *
    * 线模式另有一处运行时分支：展开标志开关为 1 时才读对调标志，开关留成推
    * 常量读取。poly 只在发出图元的指令都在入口块里时才折成静态形状
    * （src/poly/nir/poly_nir_lower_gs.c 的 evaluate_topology），所以线模式在
    * cullMode 为 0 的替身下形状也是动态索引；输出顶点数这时仍是常数，不需要
    * count 段。点模式没有这一段分支。 */
   const struct stub_values stub = {.cull_mode = cull_stub,
                                    .front_ccw = front_stub};
   const bool runtime_cull = cull_stub != 0;
   const bool dynamic_shape = runtime_cull || !point_mode;

   stub_polygon_sysvals(b.shader, &stub);

   /* 走驱动同序的降低：拆四段，四段各自检查后编译。 */
   struct panvk_gs_nir segs;

   CHECK(panvk_nir_lower_gs(b.shader, &segs), "%s: panvk_nir_lower_gs failed",
         name);
   CHECK(segs.rast != NULL && segs.pre != NULL,
         "%s: poly did not create the rast and pre-GS programs", name);
   CHECK((segs.count != NULL) == runtime_cull,
         "%s: count segment %p with runtime cull %d", name, (void *)segs.count,
         (int)runtime_cull);
   CHECK((segs.info.shape == POLY_GS_SHAPE_DYNAMIC_INDEXED) == dynamic_shape,
         "%s: shape %d with runtime cull %d in %s mode", name, segs.info.shape,
         (int)runtime_cull, point_mode ? "point" : "line");
   CHECK(segs.info.xfb == false, "%s: unexpected transform feedback", name);

   compile_v10(b.shader, !dynamic_shape, name);

   if (segs.count != NULL)
      compile_v10(segs.count, false, "count");

   compile_v10(segs.pre, false, "pre-gs");

   if (segs.rast != NULL) {
      /* rast 是 poly 新建的硬件 VS，编译前再预处理一遍（与驱动同序）。 */
      pan_preprocess_nir(segs.rast, BOARD_GPU_ID);

      /* 朝向槽要被 rast 段送到 varying 缓冲。 */
      CHECK(segs.rast->info.outputs_written & VARYING_BIT_FACE,
            "%s: rast does not forward the facing output", name);

      compile_v10(segs.rast, false, "rast");
   }

   /* poly 按输出图元定每个图元的索引槽数与交给硬件的绘制模式：线段列表与线带都
    * 是"输出顶点数 + 每个输出图元一个重启值"的上限（线段列表 6 + 3、线带
    * 4 + 2），点没有重启值。只核运行时剔除的替身：驱动里 cullMode 总是运行时
    * 读的，输出顶点数编译时定不下来，poly 按这个上限分槽；cullMode 代成 0 时
    * 输出顶点数是常数，poly 按实际的索引数分槽。 */
   if (runtime_cull) {
      const unsigned want_max_indices =
         point_mode ? 3 : (line_strip ? 6 : 9);

      CHECK(segs.info.mode == want_out &&
               segs.info.max_indices == want_max_indices,
            "%s: poly mode %u with %u index slot(s), want mode %u with %u",
            name, (unsigned)segs.info.mode, segs.info.max_indices,
            (unsigned)want_out, want_max_indices);
   }

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(b.shader);
}

static void
test_case(bool point_mode, uint64_t outputs, uint8_t clip_count,
          uint8_t cull_count, uint32_t cull_stub, uint32_t front_stub,
          const char *name)
{
   test_case_one(point_mode, true, outputs, clip_count, cull_count, cull_stub,
                 front_stub, name);

   if (!point_mode) {
      char list_name[160];

      snprintf(list_name, sizeof(list_name), "%s (line list)", name);
      test_case_one(false, false, outputs, clip_count, cull_count, cull_stub,
                    front_stub, list_name);
   }
}

/* 四种剔除模式与两种正面方向，LINE 与 POINT 各过一遍生成与编译。取值是动态
 * 状态，绘制时写进 sysval，同一个键生成的着色器相同；这里核对每种取值组合都
 * 能走完整个生成与编译路径。
 *
 * 取值按 SDK 头文件写死数值（单测不链 vulkan 头，同 panvk_clip_cull_test.c）：
 * VkCullModeFlagBits 的 NONE=0、FRONT_BIT=1、BACK_BIT=2、FRONT_AND_BACK=3
 * [SDK: vulkan_core.h]；
 * VkFrontFace 的 COUNTER_CLOCKWISE=0、CLOCKWISE=1 [SDK: vulkan_core.h]。 */
static void
test_cull_and_front_face_values(void)
{
   static const uint32_t cull_modes[] = {0, 1, 2, 3};
   static const uint32_t front_faces[] = {0, 1};
   const uint64_t outputs = BITFIELD64_BIT(VARYING_SLOT_POS);

   for (unsigned mode = 0; mode < 2; mode++) {
      for (unsigned c = 0; c < ARRAY_SIZE(cull_modes); c++) {
         for (unsigned f = 0; f < ARRAY_SIZE(front_faces); f++) {
            char name[64];

            snprintf(name, sizeof(name), "polygon gs %s cull %u face %u",
                     mode ? "point" : "line", cull_modes[c], front_faces[f]);

            /* 替身值按枚举取值给：cullMode 为 0 时折成静态形状，其余保持动态。 */
            test_case(mode != 0, outputs, 0, 0, cull_modes[c], front_faces[f],
                      name);
            fflush(stdout);
         }
      }
   }
}

/* 朝向算式的数值钉：三角形位置当常量代进 NIR，图形 sysval 用替身值（cullMode
 * 取 NONE 不剔图元、正面方向取 1 即"逆时针是正面"，按 sysval 的编码；视口缩放
 * 的替身是 (1.0, 1.0)），常数折叠到不动点后核对朝向输出折出的常数。
 *
 * 三个用例共用同一组 x、y（z 全 0），投影到屏幕上都是 (0,0)→(0,1)→(1,0)：屏幕
 * y 向下，这是逆时针，正面方向取"逆时针是正面"时朝向输出是正面（1.0）。用例 2
 * 只把第 1 个顶点的 w 取负：投影出的屏幕三角形不变，朝向也不该变——w0 在算式里
 * 以平方出现、不进符号，多乘 sign(w0) 的写法会在这里把朝向翻转成背面（0.0）。
 * 用例 3 把 v1、v2 对调，屏幕上变成顺时针，朝向输出是背面。 */
struct facing_case {
   const char *name;
   float pos[3][4];
   float want;
};

/* 把位置输入换成用例的常数顶点：生成的着色器按常数顶点号读位置。 */
static bool
substitute_const_position(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   const struct facing_case *c = data;

   if (intr->intrinsic != nir_intrinsic_load_per_vertex_input)
      return false;
   if (nir_intrinsic_io_semantics(intr).location != VARYING_SLOT_POS)
      return false;
   if (!nir_src_is_const(intr->src[0]))
      return false;

   const unsigned v = nir_src_as_uint(intr->src[0]);

   if (v >= 3)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def_replace(&intr->def,
                   nir_imm_vec4(b, c->pos[v][0], c->pos[v][1], c->pos[v][2],
                                c->pos[v][3]));
   return true;
}

static void
test_facing_case(const struct facing_case *c)
{
   struct panvk_polygon_mode_gs_key key;

   panvk_polygon_mode_gs_key_init(&key, MESA_PRIM_TRIANGLES,
                                  BITFIELD64_BIT(VARYING_SLOT_POS), no_io16, 0, 0,
                                  false);

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "%s", c->name);

   panvk_nir_polygon_mode_gs(&b, &key, &layout);

   const struct stub_values stub = {.cull_mode = 0, .front_ccw = 1};

   nir_shader_intrinsics_pass(b.shader, substitute_const_position,
                              nir_metadata_none, (void *)c);
   stub_polygon_sysvals(b.shader, &stub);

   while (nir_opt_constant_folding(b.shader))
      ;

   bool found = false;

   nir_foreach_function_impl(impl, b.shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic != nir_intrinsic_store_output ||
                nir_intrinsic_io_semantics(intr).location !=
                   PANVK_POLYGON_MODE_GS_FACING_SLOT)
               continue;

            nir_const_value *v = nir_src_as_const_value(intr->src[0]);

            found = true;
            CHECK(v != NULL && v->f32 == c->want,
                  "%s: facing folds to %f, want %f", c->name,
                  v ? v->f32 : 0.0f, c->want);
         }
      }
   }

   CHECK(found, "%s: no store to the facing slot", c->name);

   ralloc_free(b.shader);
}

static void
test_facing_formula(void)
{
   static const struct facing_case cases[] = {
      {"facing front, all three in front of the eye",
       {{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f, 1.0f}, {1.0f, 0.0f, 0.0f, 1.0f}},
       PANVK_POLYGON_MODE_GS_FRONT},
      {"facing front, first vertex behind the eye",
       {{0.0f, 0.0f, 0.0f, -1.0f}, {0.0f, 1.0f, 0.0f, 1.0f}, {1.0f, 0.0f, 0.0f, 1.0f}},
       PANVK_POLYGON_MODE_GS_FRONT},
      {"facing back, all three in front of the eye",
       {{0.0f, 0.0f, 0.0f, 1.0f}, {1.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f, 1.0f}},
       PANVK_POLYGON_MODE_GS_BACK},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      test_facing_case(&cases[i]);
      fflush(stdout);
   }
}

/* 固定槽掩码：fillModeNonSolid 打开时朝向槽进掩码，各槽的字节偏移互不相同
 * （算式与编译器的 bi_varying_base_bytes 一致，用 panvk_viewport_array.h 的
 * 镜像函数核对）；不打开时不加位。 */
static void
test_fixed_mask(void)
{
   for (unsigned mv = 0; mv < 2; mv++) {
      for (unsigned clip = 0; clip < 2; clip++) {
         for (unsigned cull = 0; cull < 2; cull++) {
            const uint32_t base_mask =
               panvk_fixed_varying_mask(mv != 0) |
               panvk_clip_cull_fixed_varying_mask(clip != 0, cull != 0);

            CHECK(panvk_polygon_mode_fixed_varying_mask(false) == 0,
                  "mask: face bit present without the capability");
            CHECK(panvk_polygon_mode_fixed_varying_mask(true) == VARYING_BIT_FACE,
                  "mask: face bit missing with the capability");

            const uint32_t mask =
               base_mask | panvk_polygon_mode_fixed_varying_mask(true);

            /* 能共存的槽：朝向槽与一般槽总有，其余按能力位。 */
            const gl_varying_slot slots[] = {
               VARYING_SLOT_CLIP_DIST0, VARYING_SLOT_CLIP_DIST1,
               VARYING_SLOT_CULL_DIST0, VARYING_SLOT_CULL_DIST1,
               PANVK_CULL_INSIDE_SLOT0, PANVK_CULL_INSIDE_SLOT1,
               VARYING_SLOT_VIEWPORT,   PANVK_POLYGON_MODE_GS_FACING_SLOT,
               VARYING_SLOT_VAR0,       VARYING_SLOT_VAR1,
            };
            const bool present[] = {
               clip != 0, clip != 0, cull != 0, cull != 0, cull != 0,
               cull != 0, mv != 0,   true,      true,      true,
            };

            for (unsigned i = 0; i < ARRAY_SIZE(slots); i++) {
               if (!present[i])
                  continue;

               for (unsigned j = i + 1; j < ARRAY_SIZE(slots); j++) {
                  if (!present[j])
                     continue;

                  CHECK(panvk_varying_byte_offset(slots[i], mask) !=
                           panvk_varying_byte_offset(slots[j], mask),
                        "mask: slots %u and %u share byte offset %u with mask 0x%x",
                        (unsigned)slots[i], (unsigned)slots[j],
                        panvk_varying_byte_offset(slots[i], mask), mask);
               }
            }
         }
      }
   }
}

/* 内部 GS 已经剔除，DCD 的正面与背面剔除都必须关上；其它绘制原样保留。 */
static void
test_hardware_cull_gate(void)
{
   for (unsigned bound = 0; bound < 2; bound++) {
      for (unsigned front = 0; front < 2; front++) {
         for (unsigned back = 0; back < 2; back++) {
            CHECK(panvk_polygon_mode_hw_cull_face(bound, front) ==
                     (!bound && front),
                  "hardware front cull gate: bound=%u front=%u", bound, front);
            CHECK(panvk_polygon_mode_hw_cull_face(bound, back) ==
                     (!bound && back),
                  "hardware back cull gate: bound=%u back=%u", bound, back);
         }
      }
   }
}

/* 内部 GS 已经按原三角形加了深度偏移，DEPTH_STENCIL 描述符的 depth_bias_enable
 * 必须关上；其它绘制原样保留。 */
static void
test_hardware_depth_bias_gate(void)
{
   for (unsigned bound = 0; bound < 2; bound++) {
      for (unsigned enable = 0; enable < 2; enable++) {
         CHECK(panvk_polygon_mode_hw_depth_bias(bound, enable) ==
                  (!bound && enable),
               "hardware depth bias gate: bound=%u enable=%u", bound, enable);
      }
   }
}

/* 深度偏移参数按深度附件格式的取法：定点深度把最小可分辨差 2^-位数 乘进常量项，
 * 浮点深度留给几何着色器按图元乘；没开偏移、没有深度附件或格式没有深度时全 0。
 * -700 与 D16 是开发板失败的两条用例的取值（开发板实测：
 * dEQP-VK.draw.renderpass.depth_bias.depth_bias_triangle_list_point 与
 * depth_bias_patch_list_tri_point，BIAS constant -700.0 clamp 0.0 slope 0.0，
 * 深度附件 D16_UNORM）。 */
static void
test_depth_bias_params(void)
{
   static const struct {
      enum pipe_format format;
      bool enable;
      float want_constant;
      uint32_t want_float_r;
   } cases[] = {
      {PIPE_FORMAT_Z16_UNORM, true, -700.0f / 65536.0f, 0},
      {PIPE_FORMAT_Z24_UNORM_S8_UINT, true, -700.0f / 16777216.0f, 0},
      {PIPE_FORMAT_Z24X8_UNORM, true, -700.0f / 16777216.0f, 0},
      {PIPE_FORMAT_Z32_FLOAT, true, -700.0f, 1},
      {PIPE_FORMAT_Z32_FLOAT_S8X24_UINT, true, -700.0f, 1},
      {PIPE_FORMAT_Z16_UNORM, false, 0.0f, 0},
      {PIPE_FORMAT_NONE, true, 0.0f, 0},
      {PIPE_FORMAT_S8_UINT, true, 0.0f, 0},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const struct panvk_polygon_mode_depth_bias bias =
         panvk_polygon_mode_depth_bias_init(cases[i].enable, -700.0f, 1.5f,
                                            -0.25f, cases[i].format);
      const bool live = cases[i].want_constant != 0.0f;

      CHECK(bias.constant == cases[i].want_constant,
            "depth bias params %u: constant %g, want %g", i, bias.constant,
            cases[i].want_constant);
      CHECK(bias.float_r == cases[i].want_float_r,
            "depth bias params %u: float_r %u, want %u", i, bias.float_r,
            cases[i].want_float_r);
      CHECK(bias.slope == (live ? 1.5f : 0.0f),
            "depth bias params %u: slope %g", i, bias.slope);
      CHECK(bias.clamp == (live ? -0.25f : 0.0f),
            "depth bias params %u: clamp %g", i, bias.clamp);
   }
}

/* 深度偏移的数值钉：三角形位置、视口参数与偏移参数当常量代进 NIR，常数折叠到
 * 不动点后读每个输出顶点位置的四个分量，换成窗口深度
 * （缩放 z × z / w + 偏移 z）与期望比。x、y、w 必须与输入位形相同。 */
struct depth_case {
   const char *name;
   bool point_mode;

   float pos[3][4];

   /* 视口 0 的缩放与偏移的 z、裁剪空间深度的下界 */
   float scale[3];
   float offset_z;
   float ndc_min;

   /* 应用的深度偏移状态与深度附件格式 */
   bool enable;
   float constant_factor, slope_factor, clamp;
   enum pipe_format zs_format;

   /* 三个输入顶点各自期望的窗口深度与容差 */
   float want_zw[3];
   float tolerance;

   /* 不为 0 时再按 CTS 的判法核一遍：按 16 位定点量化后，每个输出顶点的窗口
    * 深度都要小于这个深度（用例的深度比较是 less）。 */
   float must_be_less_than_d16;
};

static void
test_depth_case(const struct depth_case *c)
{
   struct panvk_polygon_mode_gs_key key;

   panvk_polygon_mode_gs_key_init(&key, MESA_PRIM_TRIANGLES,
                                  BITFIELD64_BIT(VARYING_SLOT_POS) |
                                     BITFIELD64_BIT(VARYING_SLOT_PSIZ) |
                                     BITFIELD64_BIT(VARYING_SLOT_VAR0),
                                  no_io16, 0, 0, c->point_mode);

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "%s", c->name);

   panvk_nir_polygon_mode_gs(&b, &key, &layout);

   struct facing_case positions = {.name = c->name};

   memcpy(positions.pos, c->pos, sizeof(positions.pos));

   const struct stub_values stub = {
      .cull_mode = 0,
      .front_ccw = 1,
      .depth = true,
      .scale = {c->scale[0], c->scale[1], c->scale[2]},
      .offset_z = c->offset_z,
      .bias = panvk_polygon_mode_depth_bias_init(
         c->enable, c->constant_factor, c->slope_factor, c->clamp, c->zs_format),
      .ndc_min = c->ndc_min,
   };

   /* 线带的顶点序在运行时按输入拓扑取：这一节的三角形按三角形列表给，线带的
    * 顶点序就是输入的顶点序。 */
   const struct draw_inputs list = {.topology = MESA_PRIM_TRIANGLES};

   nir_shader_intrinsics_pass(b.shader, substitute_const_position,
                              nir_metadata_none, (void *)&positions);
   stub_polygon_sysvals(b.shader, &stub);
   stub_draw_inputs(b.shader, &list);

   fold_constants(b.shader);

   /* 位置的 store_output 按输出顶点的次序出现，每个顶点四条（分量 0～3）。线模式
    * 按缺省的线带核，4 个输出顶点。 */
   const enum mesa_prim out_prim =
      panvk_polygon_mode_gs_output_prim(c->point_mode, key.line_list);
   const unsigned want_vertices = panvk_polygon_mode_gs_vertices_out(out_prim);
   float out[6][4] = {{0}};
   unsigned stores = 0;
   bool all_const = true;

   nir_foreach_function_impl(impl, b.shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic != nir_intrinsic_store_output ||
                nir_intrinsic_io_semantics(intr).location != VARYING_SLOT_POS)
               continue;

            nir_const_value *v = nir_src_as_const_value(intr->src[0]);
            const unsigned comp = nir_intrinsic_component(intr);

            if (v == NULL)
               all_const = false;
            else if (stores / 4 < 6 && comp < 4)
               out[stores / 4][comp] = v->f32;

            stores++;
         }
      }
   }

   CHECK(stores == 4 * want_vertices, "%s: %u position stores, want %u",
         c->name, stores, 4 * want_vertices);
   CHECK(all_const, "%s: a position store does not fold to a constant",
         c->name);

   for (unsigned i = 0; i < want_vertices && stores == 4 * want_vertices; i++) {
      /* 第 i 个输出顶点取三角形的哪个顶点：线段列表 0 1 1 2 2 0，点 0 1 2。 */
      const unsigned in = panvk_polygon_mode_gs_output_corner(out_prim, i);

      CHECK(memcmp(&out[i][0], &c->pos[in][0], sizeof(float)) == 0 &&
               memcmp(&out[i][1], &c->pos[in][1], sizeof(float)) == 0 &&
               memcmp(&out[i][3], &c->pos[in][3], sizeof(float)) == 0,
            "%s: vertex %u x/y/w (%g, %g, %g) differ from the input (%g, %g, %g)",
            c->name, i, out[i][0], out[i][1], out[i][3], c->pos[in][0],
            c->pos[in][1], c->pos[in][3]);

      const float zw = c->scale[2] * out[i][2] / out[i][3] + c->offset_z;

      CHECK(fabsf(zw - c->want_zw[in]) <= c->tolerance,
            "%s: vertex %u window depth %.9g, want %.9g (clip z %.9g, input %.9g)",
            c->name, i, zw, c->want_zw[in], out[i][2], c->pos[in][2]);

      if (c->tolerance == 0.0f) {
         CHECK(memcmp(&out[i][2], &c->pos[in][2], sizeof(float)) == 0,
               "%s: vertex %u clip z bits changed with the bias off", c->name, i);
      }

      if (c->must_be_less_than_d16 != 0.0f) {
         const long got = lroundf(zw * 65535.0f);
         const long ref = lroundf(c->must_be_less_than_d16 * 65535.0f);

         CHECK(got < ref,
               "%s: vertex %u D16 depth %ld is not less than %ld, the depth "
               "test (less) keeps the fragment drawn first",
               c->name, i, got, ref);
      }
   }

   ralloc_free(b.shader);
}

static void
test_depth_bias(void)
{
   /* 视口 100×100、深度 0～1（两条用例的 VIEWPORT 0.0 0.0 SIZE 100.0 100.0）：
    * 缩放 (50, 50, 1)，偏移的 z 是 0。 */
#define CTS_VIEWPORT .scale = {50.0f, 50.0f, 1.0f}, .offset_z = 0.0f, .ndc_min = 0.0f

   /* 开发板实测失败的两条用例第二次绘制的状态：深度 0.18 的三角形，
    * BIAS constant -700.0 clamp 0.0 slope 0.0，深度附件 D16_UNORM；先画的是深度
    * 0.17 的同形三角形、偏移 0，深度比较 less。期望的窗口深度是
    * 0.18 - 700 × 2^-16 = 0.169318848，按 16 位量化后小于 0.17 的量化值，后画的
    * 才盖得住先画的（用例的探测点 24,24 是顶点 -0.5,-0.5 上的那个点）。 */
   const float cts_zw = 0.18f - 700.0f / 65536.0f;

   static const float cts_tri[3][4] = {
      {-0.5f, -0.5f, 0.18f, 1.0f},
      {0.5f, -0.5f, 0.18f, 1.0f},
      {0.5f, 0.5f, 0.18f, 1.0f},
   };

   /* depth_bias_patch_list_tri_point：同一个三角形经细分（内层 2、外层 1）之后，
    * 细分器给出的图元之一是两个角与重心。域着色器按重心坐标插值，深度仍是 0.18。 */
   static const float cts_tess_tri[3][4] = {
      {-0.5f, -0.5f, 0.18f, 1.0f},
      {0.5f, -0.5f, 0.18f, 1.0f},
      {0.5f / 3.0f, -0.5f / 3.0f, 0.18f, 1.0f},
   };

   struct depth_case cases[] = {
      {.name = "depth bias: CTS depth_bias_triangle_list_point",
       .point_mode = true, CTS_VIEWPORT,
       .enable = true, .constant_factor = -700.0f,
       .zs_format = PIPE_FORMAT_Z16_UNORM,
       .want_zw = {cts_zw, cts_zw, cts_zw}, .tolerance = 1e-6f,
       .must_be_less_than_d16 = 0.17f},
      {.name = "depth bias: CTS depth_bias_triangle_list_line",
       .point_mode = false, CTS_VIEWPORT,
       .enable = true, .constant_factor = -700.0f,
       .zs_format = PIPE_FORMAT_Z16_UNORM,
       .want_zw = {cts_zw, cts_zw, cts_zw}, .tolerance = 1e-6f,
       .must_be_less_than_d16 = 0.17f},
      {.name = "depth bias: CTS depth_bias_patch_list_tri_point",
       .point_mode = true, CTS_VIEWPORT,
       .enable = true, .constant_factor = -700.0f,
       .zs_format = PIPE_FORMAT_Z16_UNORM,
       .want_zw = {cts_zw, cts_zw, cts_zw}, .tolerance = 1e-6f,
       .must_be_less_than_d16 = 0.17f},

      /* 没开深度偏移：深度的位形与输入完全相同（容差 0 表示按位比）。 */
      {.name = "depth bias: disabled keeps the depth bits",
       .point_mode = true, CTS_VIEWPORT,
       .enable = false, .constant_factor = -700.0f, .slope_factor = 3.0f,
       .zs_format = PIPE_FORMAT_Z16_UNORM,
       .want_zw = {0.18f, 0.18f, 0.18f}, .tolerance = 0.0f},

      /* 斜率项按原三角形算：窗口 x 从 25 到 75，深度从 0.2 到 0.4，
       * 深度对 x 的斜率是 0.2 / 50 = 0.004，对 y 是 0；slope 取 2，偏移 0.008。 */
      {.name = "depth bias: slope of the source triangle",
       .point_mode = false, CTS_VIEWPORT,
       .enable = true, .slope_factor = 2.0f,
       .zs_format = PIPE_FORMAT_Z16_UNORM,
       .want_zw = {0.208f, 0.408f, 0.408f}, .tolerance = 1e-6f},

      /* 深度范围是 0.25～0.75 的视口（缩放 z 0.5、偏移 z 0.25）：窗口深度是
       * 0.25 + 0.5 × 0.18 = 0.34，加的偏移仍是 -700 × 2^-16。 */
      {.name = "depth bias: viewport depth range 0.25..0.75",
       .point_mode = true,
       .scale = {50.0f, 50.0f, 0.5f}, .offset_z = 0.25f, .ndc_min = 0.0f,
       .enable = true, .constant_factor = -700.0f,
       .zs_format = PIPE_FORMAT_Z16_UNORM,
       .want_zw = {0.34f - 700.0f / 65536.0f, 0.34f - 700.0f / 65536.0f,
                   0.34f - 700.0f / 65536.0f},
       .tolerance = 1e-6f},

      /* depthBiasClamp 为负：偏移不低于它。-700 × 2^-16 = -0.0107 夹成 -0.005。 */
      {.name = "depth bias: negative clamp",
       .point_mode = true, CTS_VIEWPORT,
       .enable = true, .constant_factor = -700.0f, .clamp = -0.005f,
       .zs_format = PIPE_FORMAT_Z16_UNORM,
       .want_zw = {0.175f, 0.175f, 0.175f}, .tolerance = 1e-6f},

      /* 24 位定点：r = 2^-24，1048576 × 2^-24 = 0.0625。 */
      {.name = "depth bias: 24-bit depth",
       .point_mode = true, CTS_VIEWPORT,
       .enable = true, .constant_factor = 1048576.0f,
       .zs_format = PIPE_FORMAT_Z24_UNORM_S8_UINT,
       .want_zw = {0.2425f, 0.2425f, 0.2425f}, .tolerance = 1e-6f},

      /* 浮点深度：r = 2^(e - 23)，0.18 = 1.44 × 2^-3，e = -3，r = 2^-26；
       * 4194304 × 2^-26 = 0.0625。 */
      {.name = "depth bias: float depth",
       .point_mode = true, CTS_VIEWPORT,
       .enable = true, .constant_factor = 4194304.0f,
       .zs_format = PIPE_FORMAT_Z32_FLOAT,
       .want_zw = {0.2425f, 0.2425f, 0.2425f}, .tolerance = 1e-6f},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      if (i == 2)
         memcpy(cases[i].pos, cts_tess_tri, sizeof(cts_tess_tri));
      else
         memcpy(cases[i].pos, cts_tri, sizeof(cts_tri));
   }

   /* 斜率用例的三角形：左边的顶点深度 0.2，右边两个 0.4。 */
   cases[4].pos[0][2] = 0.2f;
   cases[4].pos[1][2] = 0.4f;
   cases[4].pos[2][2] = 0.4f;

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      test_depth_case(&cases[i]);
      fflush(stdout);
   }

   /* 偏移不会把原来在近、远平面之内的顶点推出去：深度 0.005 加 -700 × 2^-16
    * 小于 0，夹在 0 上（规范里偏移在裁剪之后，片元不会因此被裁掉）。 */
   struct depth_case near_case = {
      .name = "depth bias: stays inside the near plane",
      .point_mode = true, CTS_VIEWPORT,
      .enable = true, .constant_factor = -700.0f,
      .zs_format = PIPE_FORMAT_Z16_UNORM,
      .want_zw = {0.0f, 0.0f, 0.0f}, .tolerance = 1e-7f,
   };

   memcpy(near_case.pos, cts_tri, sizeof(cts_tri));
   for (unsigned v = 0; v < 3; v++)
      near_case.pos[v][2] = 0.005f;
   test_depth_case(&near_case);

   /* w 不是 1 的顶点：裁剪坐标乘了 w，窗口深度与偏移不变。 */
   struct depth_case w_case = {
      .name = "depth bias: w = 2",
      .point_mode = false, CTS_VIEWPORT,
      .enable = true, .constant_factor = -700.0f,
      .zs_format = PIPE_FORMAT_Z16_UNORM,
      .want_zw = {cts_zw, cts_zw, cts_zw}, .tolerance = 1e-6f,
      .must_be_less_than_d16 = 0.17f,
   };

   for (unsigned v = 0; v < 3; v++) {
      for (unsigned k = 0; k < 4; k++)
         w_case.pos[v][k] = cts_tri[v][k] * 2.0f;
   }
   test_depth_case(&w_case);
   fflush(stdout);

#undef CTS_VIEWPORT
}

/* ===================== 线带的输出顶点序 ===================== */

/* 开发板失败的两条 CTS 用例（dEQP-VK.rasterization.culling.
 * back_triangle_strip_line 与 front_triangle_strip_reverse_line）的 6 个顶点。
 * CullingTestInstance::generateVertices 对每种拓扑都用 de::Random(543210)，这里
 * 按 deRandom.c 的 float32 运算重放原始裁剪坐标。getFloat(min, max) 是
 * min + (max - min) * f：表里是乘、加分开舍入的结果；编译器把它合成一次乘加时
 * v0.x、v1.x、v1.y、v2.y、v5.x 的末位不同，v3、v4 两种结果相同。x/y 的位形依次为 3F467BB4/3D3B7130、BE185714/3DFE87B0、
 * BEA5C7DA/3EE95418、BF315A72/3F3EB77E、BF1914F6/BDEC2F18、
 * 3EBCA460/3F65A90A。 */
static const float cts_clip[6][4] = {
   {0.77532505989074707f, 0.045762240886688232f, 0.0f, 1.0f},
   {-0.14876967668533325f, 0.12428224086761475f, 0.0f, 1.0f},
   {-0.32379037141799927f, 0.4557197093963623f, 0.0f, 1.0f},
   {-0.69278633594512939f, 0.7449873685836792f, 0.0f, 1.0f},
   {-0.59797608852386475f, -0.11532419919967651f, 0.0f, 1.0f},
   {0.36844158172607422f, 0.89711058139801025f, 0.0f, 1.0f},
};

/* 同一幅图里带的 4 个三角形是不是正面（正面方向取逆时针）：开发板剔除背面时
 * 画出 tri0、tri1、tri3，剔掉 tri2。 */
static const bool cts_strip_front[4] = {true, true, false, true};

struct order_case {
   const char *name;
   bool point_mode;

   /* 绘制的输入拓扑、图元号与 provoking 顶点约定 */
   enum mesa_prim topology;
   uint32_t primitive_id;
   bool provoking_last;

   /* 几何着色器读到的三个输入顶点是 6 个顶点里的哪三个：按 poly 的输入拓扑映射
    * （src/poly/cl/geometry.cl 的 poly_vertex_id_for_tri_class）写出。 */
   unsigned in[3];

   /* 期望的输出顶点，同样写成 6 个顶点里的序号；线模式 4 个，点模式 3 个。 */
   unsigned want[4];

   /* 图元重启展开出来的图元：展开标志开关与这个图元的对调标志。 */
   bool has_flags;
   bool swapped_flag;
};

/* 沿 mov 往回找，返回这条 store_output 的值取自哪个输入顶点（常数顶点号）；
 * 找不到返回 -1。 */
static int
store_source_vertex(nir_intrinsic_instr *store)
{
   nir_def *def = store->src[0].ssa;

   for (;;) {
      nir_instr *parent = nir_def_instr(def);

      if (parent->type == nir_instr_type_alu) {
         nir_alu_instr *alu = nir_instr_as_alu(parent);

         if (alu->op != nir_op_mov)
            return -1;

         def = alu->src[0].src.ssa;
         continue;
      }

      if (parent->type != nir_instr_type_intrinsic)
         return -1;

      nir_intrinsic_instr *load = nir_instr_as_intrinsic(parent);

      if (load->intrinsic != nir_intrinsic_load_per_vertex_input ||
          !nir_src_is_const(load->src[0]))
         return -1;

      return nir_src_as_uint(load->src[0]);
   }
}

static unsigned
count_intrinsics(nir_shader *s, nir_intrinsic_op op)
{
   unsigned num = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_instr_as_intrinsic(instr)->intrinsic == op)
               num++;
         }
      }
   }

   return num;
}

/* line_strip 为真时按缺省做法（线带）核 c->want；为假时按对照的线段列表核：三条
 * 线段 want[0] want[1]、want[1] want[2]、want[2] want[0]，与线带的三段相同。 */
static void
test_order_case_one(const struct order_case *c, bool line_strip)
{
   struct panvk_polygon_mode_gs_key key;

   panvk_polygon_mode_gs_key_init(&key, MESA_PRIM_TRIANGLES,
                                  BITFIELD64_BIT(VARYING_SLOT_POS) |
                                     BITFIELD64_BIT(VARYING_SLOT_VAR0),
                                  no_io16, 0, 0, c->point_mode);
   key.line_list = !line_strip;

   unsigned want_order[6];
   const unsigned want_vertices = c->point_mode ? 3 : (line_strip ? 4 : 6);

   for (unsigned i = 0; i < want_vertices; i++) {
      want_order[i] =
         c->point_mode || line_strip ? c->want[i] : c->want[((i + 1) / 2) % 3];
   }

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "%s", c->name);

   panvk_nir_polygon_mode_gs(&b, &key, &layout);

   /* 用例的顶点着色器把上面的裁剪坐标原样写给 gl_Position。 */
   struct facing_case positions = {.name = c->name};

   for (unsigned v = 0; v < 3; v++)
      memcpy(positions.pos[v], cts_clip[c->in[v]], sizeof(positions.pos[v]));

   /* 不剔除、逆时针是正面、视口缩放 (1, 1)、没开深度偏移。 */
   const struct stub_values stub = {
      .cull_mode = 0,
      .front_ccw = 1,
      .depth = true,
      .scale = {1.0f, 1.0f, 1.0f},
   };
   const struct draw_inputs draw = {
      .topology = c->topology,
      .primitive_id = c->primitive_id,
      .provoking_last = c->provoking_last,
      .has_flags = c->has_flags,
      .swapped_flag = c->swapped_flag,
   };

   nir_shader_intrinsics_pass(b.shader, substitute_const_position,
                              nir_metadata_none, (void *)&positions);
   stub_polygon_sysvals(b.shader, &stub);
   stub_draw_inputs(b.shader, &draw);

   fold_constants(b.shader);

   /* 每个输出顶点：位置四条 store（分量 0～3）、朝向一条、VAR0 四条，都按输出
    * 顶点的次序出现。 */
   unsigned pos_stores = 0, var_stores = 0, face_stores = 0;

   /* 朝向按读到的顶点序（保持绕向）算：屏幕 y 向下，有向面积小于 0 是逆时针。
    * 输出的次序改了以后朝向不能跟着变。 */
   const float *p0 = cts_clip[c->in[0]], *p1 = cts_clip[c->in[1]],
               *p2 = cts_clip[c->in[2]];
   const double area = ((double)p1[0] - p0[0]) * ((double)p2[1] - p0[1]) -
                       ((double)p1[1] - p0[1]) * ((double)p2[0] - p0[0]);
   const float want_facing =
      area < 0.0 ? PANVK_POLYGON_MODE_GS_FRONT : PANVK_POLYGON_MODE_GS_BACK;

   nir_foreach_function_impl(impl, b.shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic != nir_intrinsic_store_output)
               continue;

            const unsigned loc = nir_intrinsic_io_semantics(intr).location;
            const unsigned comp = nir_intrinsic_component(intr);
            nir_const_value *v = nir_src_as_const_value(intr->src[0]);

            if (loc == VARYING_SLOT_POS) {
               const unsigned vertex = pos_stores++ / 4;

               if (vertex >= want_vertices || comp > 3)
                  continue;

               const float want = cts_clip[want_order[vertex]][comp];

               CHECK(v != NULL && memcmp(&v->f32, &want, sizeof(float)) == 0,
                     "%s (%s): output vertex %u position[%u] is %g, want %g "
                     "(vertex v%u)",
                     c->name, line_strip ? "line strip" : "default", vertex,
                     comp, v ? v->f32 : NAN, want, want_order[vertex]);
            } else if (loc == VARYING_SLOT_VAR0) {
               const unsigned vertex = var_stores++ / 4;

               if (vertex >= want_vertices || comp != 0)
                  continue;

               /* 属性要取自位置所在的同一个输入顶点。 */
               const int got = store_source_vertex(intr);

               CHECK(got >= 0 && got < 3 &&
                        c->in[got] == want_order[vertex],
                     "%s (%s): output vertex %u varying comes from input vertex "
                     "%d, want the input vertex that holds v%u",
                     c->name, line_strip ? "line strip" : "default", vertex, got,
                     want_order[vertex]);
            } else if (loc == PANVK_POLYGON_MODE_GS_FACING_SLOT) {
               face_stores++;
               CHECK(v != NULL && v->f32 == want_facing,
                     "%s: facing folds to %g, want %g", c->name,
                     v ? v->f32 : NAN, want_facing);
            }
         }
      }
   }

   CHECK(pos_stores == 4 * want_vertices, "%s: %u position stores, want %u",
         c->name, pos_stores, 4 * want_vertices);
   CHECK(var_stores == 4 * want_vertices, "%s: %u varying stores, want %u",
         c->name, var_stores, 4 * want_vertices);
   CHECK(face_stores == want_vertices, "%s: %u facing stores, want %u", c->name,
         face_stores, want_vertices);

   /* 带的用例再与开发板的剔除结果对一遍：朝向与图元号对应的那个三角形相同。 */
   if (c->topology == MESA_PRIM_TRIANGLE_STRIP) {
      CHECK((want_facing == PANVK_POLYGON_MODE_GS_FRONT) ==
               cts_strip_front[c->primitive_id],
            "%s: the test's input vertices do not wind like strip triangle %u "
            "on the board",
            c->name, c->primitive_id);
   }

   ralloc_free(b.shader);
}

static void
test_order_case(const struct order_case *c)
{
   test_order_case_one(c, true);

   if (!c->point_mode)
      test_order_case_one(c, false);
}

/* 线模式的线带按应用给出的顶点序 (i, i+1, i+2, i) 输出：带的奇数号三角形与
 * 三角形列表画同一个三角形时，交给硬件的线带相同。开发板带的第 4 个三角形
 * （图元号 3）的边 v4—v3 上有 3 个像素落在参考不允许的列上；线带按 poly 映射后
 * 的顶点序 (v3, v5, v4, v3) 与按应用的顶点序 (v3, v4, v5, v3) 输出时图像相同，
 * 这 3 个像素与次序无关。
 *
 * 带、两种 provoking 顶点约定下奇数号与偶数号三角形各核一遍；列表（含图元号为
 * 奇数的）与扇的输出不变；点模式不改。展开标志开关为 0 的列表不读对调标志，
 * 按读到的顶点序输出（最后一项）；图元重启的索引带见 test_unrolled_strip_order。 */
static void
test_line_strip_order(void)
{
   static const struct order_case cases[] = {
      {"line order: strip, provoking first, even triangle 2", false,
       MESA_PRIM_TRIANGLE_STRIP, 2, false, {2, 3, 4}, {2, 3, 4, 2}},
      {"line order: strip, provoking first, odd triangle 1", false,
       MESA_PRIM_TRIANGLE_STRIP, 1, false, {1, 3, 2}, {1, 2, 3, 1}},
      {"line order: strip, provoking first, odd triangle 3 (the board failure)",
       false, MESA_PRIM_TRIANGLE_STRIP, 3, false, {3, 5, 4}, {3, 4, 5, 3}},
      {"line order: strip, provoking last, even triangle 0", false,
       MESA_PRIM_TRIANGLE_STRIP, 0, true, {0, 1, 2}, {0, 1, 2, 0}},
      {"line order: strip, provoking last, odd triangle 1", false,
       MESA_PRIM_TRIANGLE_STRIP, 1, true, {2, 1, 3}, {1, 2, 3, 1}},
      {"line order: strip, provoking last, odd triangle 3", false,
       MESA_PRIM_TRIANGLE_STRIP, 3, true, {4, 3, 5}, {3, 4, 5, 3}},
      {"line order: list, triangle 1", false, MESA_PRIM_TRIANGLES, 1, false,
       {3, 4, 5}, {3, 4, 5, 3}},
      {"line order: list, provoking last, triangle 1", false,
       MESA_PRIM_TRIANGLES, 1, true, {3, 4, 5}, {3, 4, 5, 3}},
      {"line order: fan, provoking first, triangle 1", false,
       MESA_PRIM_TRIANGLE_FAN, 1, false, {2, 3, 0}, {2, 3, 0, 2}},
      {"line order: fan, provoking last, triangle 1", false,
       MESA_PRIM_TRIANGLE_FAN, 1, true, {0, 2, 3}, {0, 2, 3, 0}},
      {"point order: strip, provoking first, odd triangle 3", true,
       MESA_PRIM_TRIANGLE_STRIP, 3, false, {3, 5, 4}, {3, 5, 4}},
      {"line order: list read as (3, 5, 4) without swap flags, triangle 3",
       false, MESA_PRIM_TRIANGLES, 3, false, {3, 5, 4}, {3, 5, 4, 3}},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      test_order_case(&cases[i]);
      fflush(stdout);
   }

   /* 线模式的生成器在运行时读输入拓扑、图元号、provoking 顶点约定、展开标志
    * 开关与对调标志各一次（都可以随绘制变）；点模式不读。另外两种模式都为平直
    * 输出再读一次 provoking 顶点约定（panvk_polygon_mode_flat_corner）。 */
   for (unsigned point = 0; point < 2; point++) {
      struct panvk_polygon_mode_gs_key key;

      panvk_polygon_mode_gs_key_init(&key, MESA_PRIM_TRIANGLES,
                                     BITFIELD64_BIT(VARYING_SLOT_POS), no_io16,
                                     0, 0, point != 0);

      nir_builder b = nir_builder_init_simple_shader(
         MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
         "line order inputs");

      panvk_nir_polygon_mode_gs(&b, &key, &layout);

      const unsigned want = point ? 0 : 1;
      static const nir_intrinsic_op ops[] = {
         nir_intrinsic_load_input_topology_poly,
         nir_intrinsic_load_primitive_id,
         nir_intrinsic_load_provoking_last,
      };

      for (unsigned i = 0; i < ARRAY_SIZE(ops); i++) {
         const unsigned want_op =
            want + (ops[i] == nir_intrinsic_load_provoking_last);

         CHECK(count_intrinsics(b.shader, ops[i]) == want_op,
               "line order inputs: %s mode reads %s %u time(s), want %u",
               point ? "point" : "line", nir_intrinsic_infos[ops[i]].name,
               count_intrinsics(b.shader, ops[i]), want_op);
      }

      CHECK(count_sysval_loads(b.shader, TEST_SWAPPED_FLAGS_OFFSET) == want,
            "line order inputs: %s mode reads the swap flag switch %u time(s), "
            "want %u",
            point ? "point" : "line",
            count_sysval_loads(b.shader, TEST_SWAPPED_FLAGS_OFFSET), want);

      unsigned byte_loads = 0;

      nir_foreach_function_impl(impl, b.shader) {
         nir_foreach_block(block, impl) {
            nir_foreach_instr(instr, block) {
               if (instr->type != nir_instr_type_intrinsic)
                  continue;

               nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

               if (intr->intrinsic == nir_intrinsic_load_global &&
                   intr->def.bit_size == 8)
                  byte_loads++;
            }
         }
      }

      CHECK(byte_loads == want,
            "line order inputs: %s mode reads %u swap flag byte(s), want %u",
            point ? "point" : "line", byte_loads, want);

      ralloc_free(b.shader);
   }

   /* 奇数号三角形的换回表：与 poly 的映射互为逆。 */
   static const unsigned first[3] = {0, 2, 1}, last[3] = {1, 0, 2};

   for (unsigned k = 0; k < 3; k++) {
      CHECK(panvk_polygon_mode_odd_strip_vertex(k, false) == first[k],
            "odd strip vertex %u with the first provoking vertex: %u, want %u",
            k, panvk_polygon_mode_odd_strip_vertex(k, false), first[k]);
      CHECK(panvk_polygon_mode_odd_strip_vertex(k, true) == last[k],
            "odd strip vertex %u with the last provoking vertex: %u, want %u",
            k, panvk_polygon_mode_odd_strip_vertex(k, true), last[k]);
   }
}

/* 图元重启的一组索引：先核展开的结果，再核每个展开出来的图元的输出顶点序。
 *
 * want_out 是展开后的索引（每个图元 3 个），want_swapped 是每个图元的对调标志，
 * want_app 是每个图元在应用的索引里的顶点序（每个图元 3 个）。三者都手写，不由
 * 被测的代码算。索引直接当顶点号用（0～5，开发板失败用例的 6 个顶点）。 */
struct unroll_case {
   const char *name;
   enum mesa_prim mode;
   bool provoking_last;
   bool point_mode;
   uint32_t restart;
   unsigned count;
   uint32_t in[20];
   unsigned want_prims;
   uint32_t want_out[18];
   uint8_t want_swapped[6];
   uint32_t want_app[18];
};

static void
test_unroll_case(const struct unroll_case *c)
{
   uint32_t out[60], plain[60];
   uint8_t swapped[20];

   memset(out, 0xee, sizeof(out));
   memset(plain, 0xee, sizeof(plain));
   memset(swapped, 0xee, sizeof(swapped));

   const unsigned prims = poly_unroll_restart_swapped_cpu(
      c->mode, !c->provoking_last, c->in, c->count, true, c->restart, out,
      swapped);

   CHECK(prims == c->want_prims, "%s: unrolled to %u primitive(s), want %u",
         c->name, prims, c->want_prims);
   if (prims != c->want_prims)
      return;

   for (unsigned i = 0; i < 3 * prims; i++) {
      CHECK(out[i] == c->want_out[i],
            "%s: unrolled index %u (primitive %u vertex %u) is %u, want %u",
            c->name, i, i / 3, i % 3, out[i], c->want_out[i]);
   }

   for (unsigned p = 0; p < prims; p++) {
      CHECK(swapped[p] == c->want_swapped[p],
            "%s: swap flag of unrolled primitive %u is %u, want %u", c->name, p,
            swapped[p], c->want_swapped[p]);
   }

   /* 不存标志的展开（填充模式与其他使用者）：索引与存标志时逐个相同。 */
   const unsigned plain_prims = poly_unroll_restart_cpu(
      c->mode, !c->provoking_last, c->in, c->count, true, c->restart, plain);

   CHECK(plain_prims == prims &&
            memcmp(plain, out, 3 * prims * sizeof(uint32_t)) == 0,
         "%s: unrolled indices differ when the swap flags are not requested",
         c->name);

   /* 驱动按这个函数决定存不存、读不读标志：只有线模式画三角形带才存。 */
   const bool has_flags = panvk_polygon_mode_swapped_flags(
      true, !c->point_mode, true, c->mode);

   for (unsigned p = 0; p < prims; p++) {
      char name[160];

      snprintf(name, sizeof(name), "%s: unrolled primitive %u", c->name, p);

      struct order_case order = {
         .name = name,
         .point_mode = c->point_mode,
         .topology = MESA_PRIM_TRIANGLES,
         .primitive_id = p,
         .provoking_last = c->provoking_last,
         .in = {out[3 * p], out[3 * p + 1], out[3 * p + 2]},
         .has_flags = has_flags,
         .swapped_flag = has_flags && swapped[p],
      };

      /* 线模式按应用的顶点序走一圈回到第一个顶点；点模式按读到的顶点序。 */
      for (unsigned k = 0; k < 4; k++) {
         order.want[k] = c->point_mode ? out[3 * p + (k % 3)]
                                       : c->want_app[3 * p + (k % 3)];
      }

      test_order_case(&order);
   }
}

/* 图元重启打开的索引三角形带：展开成列表以后，线带仍按应用给出的顶点序输出。
 *
 * 索引 0 1 2 3 4 R 1 2 3 4 R R 0 1 R 1 3 5（R 是重启值）分成四段：第一段 3 个
 * 三角形；第二段 2 个，它们展开后的图元号是 3 与 4，段内是第 0 与第 1 个——
 * 图元号 3 是奇数但没有对调，图元号 4 是偶数但对调过，按图元号的奇偶判断会
 * 两个都错；两个重启之间的空段与只有 2 个索引的段不出图元；最后一段 1 个。
 * 两种 provoking 顶点约定、16 位与 32 位的重启值各核一遍。
 *
 * 列表与扇经展开后不对调，不存标志，输出与读到的顶点序相同；点模式不存标志。 */
static void
test_unrolled_strip_order(void)
{
#define R16 0xffffu
#define R32 0xffffffffu
   static const struct unroll_case cases[] = {
      {
         .name = "unrolled strip, provoking first, 16-bit restart index",
         .mode = MESA_PRIM_TRIANGLE_STRIP,
         .provoking_last = false,
         .restart = R16,
         .count = 18,
         .in = {0, 1, 2, 3, 4, R16, 1, 2, 3, 4, R16, R16, 0, 1, R16, 1, 3, 5},
         .want_prims = 6,
         .want_out = {0, 1, 2, 1, 3, 2, 2, 3, 4, 1, 2, 3, 2, 4, 3, 1, 3, 5},
         .want_swapped = {0, 1, 0, 0, 1, 0},
         .want_app = {0, 1, 2, 1, 2, 3, 2, 3, 4, 1, 2, 3, 2, 3, 4, 1, 3, 5},
      },
      {
         .name = "unrolled strip, provoking last, 32-bit restart index",
         .mode = MESA_PRIM_TRIANGLE_STRIP,
         .provoking_last = true,
         .restart = R32,
         .count = 18,
         .in = {0, 1, 2, 3, 4, R32, 1, 2, 3, 4, R32, R32, 0, 1, R32, 1, 3, 5},
         .want_prims = 6,
         .want_out = {0, 1, 2, 2, 1, 3, 2, 3, 4, 1, 2, 3, 3, 2, 4, 1, 3, 5},
         .want_swapped = {0, 1, 0, 0, 1, 0},
         .want_app = {0, 1, 2, 1, 2, 3, 2, 3, 4, 1, 2, 3, 2, 3, 4, 1, 3, 5},
      },
      {
         .name = "unrolled strip, point mode",
         .mode = MESA_PRIM_TRIANGLE_STRIP,
         .provoking_last = false,
         .point_mode = true,
         .restart = R16,
         .count = 9,
         .in = {0, 1, 2, 3, R16, 2, 3, 4, 5},
         .want_prims = 4,
         .want_out = {0, 1, 2, 1, 3, 2, 2, 3, 4, 3, 5, 4},
         .want_swapped = {0, 1, 0, 1},
      },
      {
         .name = "unrolled list",
         .mode = MESA_PRIM_TRIANGLES,
         .provoking_last = false,
         .restart = R16,
         .count = 9,
         .in = {0, 1, 2, R16, 3, 4, 5, R16, 1},
         .want_prims = 2,
         .want_out = {0, 1, 2, 3, 4, 5},
         .want_swapped = {0, 0},
         .want_app = {0, 1, 2, 3, 4, 5},
      },
      {
         .name = "unrolled fan, provoking first",
         .mode = MESA_PRIM_TRIANGLE_FAN,
         .provoking_last = false,
         .restart = R16,
         .count = 8,
         .in = {0, 1, 2, 3, R16, 1, 3, 5},
         .want_prims = 3,
         .want_out = {1, 2, 0, 2, 3, 0, 3, 5, 1},
         .want_swapped = {0, 0, 0},
         .want_app = {1, 2, 0, 2, 3, 0, 3, 5, 1},
      },
   };
#undef R16
#undef R32

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      test_unroll_case(&cases[i]);
      fflush(stdout);
   }

   /* 存不存对调标志的四个条件，缺一个都不存。 */
   CHECK(panvk_polygon_mode_swapped_flags(true, true, true,
                                          MESA_PRIM_TRIANGLE_STRIP),
         "swap flags: line mode, restart, triangle strip must store flags");
   CHECK(!panvk_polygon_mode_swapped_flags(false, true, true,
                                           MESA_PRIM_TRIANGLE_STRIP),
         "swap flags: no polygon mode geometry shader bound");
   CHECK(!panvk_polygon_mode_swapped_flags(true, false, true,
                                           MESA_PRIM_TRIANGLE_STRIP),
         "swap flags: point mode");
   CHECK(!panvk_polygon_mode_swapped_flags(true, true, false,
                                           MESA_PRIM_TRIANGLE_STRIP),
         "swap flags: draw without primitive restart");

   static const enum mesa_prim others[] = {
      MESA_PRIM_TRIANGLES,
      MESA_PRIM_TRIANGLE_FAN,
      MESA_PRIM_TRIANGLE_STRIP_ADJACENCY,
      MESA_PRIM_LINE_STRIP,
      MESA_PRIM_PATCHES,
   };

   for (unsigned i = 0; i < ARRAY_SIZE(others); i++) {
      CHECK(!panvk_polygon_mode_swapped_flags(true, true, true, others[i]),
            "swap flags: topology %u is not a triangle strip", others[i]);
   }

   /* 标志字节的位置：紧贴在展开后的索引区之前，倒着放。 */
   CHECK(poly_unrolled_swapped_flag_address(0x1000, 0) == 0xfff &&
            poly_unrolled_swapped_flag_address(0x1000, 5) == 0xffa,
         "swap flags: flag byte address");
}

/* ===================== 拆段之后光栅化段的线带顶点序 ===================== */

/* 上面两节在拆段之前把输入拓扑与图元号代成常数，核的是生成器本身。硬件画的
 * 是 poly 拆出来的光栅化段：它按顶点号重运行一遍几何着色器，图元号由顶点号解出，
 * 输入拓扑从几何参数缓冲读，输入顶点从顶点输出缓冲读。这一节走完拆段，在
 * 光栅化段上按一次绘制的实际内存内容求值，核硬件收到的线带。
 *
 * 三块内存的替身：顶点参数缓冲、几何参数缓冲（都由驱动填直接绘制用的
 * panvk_gs_fill_direct_params 填，工作组大小与数量因此与驱动实际写的相同）与
 * 顶点输出缓冲（每个顶点两格 vec4：位置、VAR0）。 */
#define RAST_VP_ADDR  0x10000000ull
#define RAST_GP_ADDR  0x20000000ull
#define RAST_OUT_ADDR 0x50000000ull

/* 位置记录缓冲的地址（只写，不在可读的替身内存里）。 */
#define RAST_TRACE_ADDR 0x60000000ull

/* 光栅化段按哪种变体编、位置记录给多少槽。 */
enum rast_trace_mode {
   /* 缺省的变体：不加记录写。 */
   RAST_TRACE_OFF,
   /* 诊断变体，这次绘制有记录缓冲。 */
   RAST_TRACE_ON,
   /* 诊断变体，这次绘制没有分到记录缓冲（槽数 0）。 */
   RAST_TRACE_NO_SLOTS,
};

struct rast_memory {
   struct poly_vertex_params vp;
   struct poly_geometry_params gp;
   float out[6][2][4];
};

struct rast_inputs {
   const struct rast_memory *mem;
   uint32_t vertex_id;
};

static bool
rast_memory_read(const struct rast_memory *m, uint64_t addr, unsigned bytes,
                 void *dst)
{
   const struct {
      uint64_t base;
      const void *data;
      size_t size;
   } regions[] = {
      {RAST_VP_ADDR, &m->vp, sizeof(m->vp)},
      {RAST_GP_ADDR, &m->gp, sizeof(m->gp)},
      {RAST_OUT_ADDR, m->out, sizeof(m->out)},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(regions); i++) {
      if (addr >= regions[i].base &&
          addr + bytes <= regions[i].base + regions[i].size) {
         memcpy(dst, (const uint8_t *)regions[i].data + (addr - regions[i].base),
                bytes);
         return true;
      }
   }

   return false;
}

/* 光栅化段的运行时输入换成这次绘制的值：顶点号、实例号 0、展开标志开关 0（直接
 * 绘制没有标志区），地址已是常数的内存读取换成替身内存里的内容。 */
static bool
stub_rast_input(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   const struct rast_inputs *in = data;
   nir_const_value value[NIR_MAX_VEC_COMPONENTS] = {0};

   switch (intr->intrinsic) {
   case nir_intrinsic_load_vertex_id:
   case nir_intrinsic_load_vertex_id_zero_base:
   case nir_intrinsic_load_raw_vertex_id_pan:
      value[0].u32 = in->vertex_id;
      break;
   case nir_intrinsic_load_instance_id:
      break;
   case nir_intrinsic_load_push_constant:
      if (!nir_src_is_const(intr->src[0]) ||
          nir_src_as_uint(intr->src[0]) != TEST_SWAPPED_FLAGS_OFFSET)
         return false;
      break;
   case nir_intrinsic_load_global:
   case nir_intrinsic_load_global_constant: {
      if (!nir_src_is_const(intr->src[0]))
         return false;

      const unsigned comp_bytes = intr->def.bit_size / 8;
      uint8_t bytes[NIR_MAX_VEC_COMPONENTS * 8];

      if (!rast_memory_read(in->mem, nir_src_as_uint(intr->src[0]),
                            comp_bytes * intr->def.num_components, bytes))
         return false;

      for (unsigned c = 0; c < intr->def.num_components; c++)
         memcpy(&value[c], bytes + c * comp_bytes, comp_bytes);
      break;
   }
   default:
      return false;
   }

   b->cursor = nir_before_instr(&intr->instr);
   nir_def_replace(&intr->def, nir_build_imm(b, intr->def.num_components,
                                             intr->def.bit_size, value));
   return true;
}

struct rast_order_case {
   const char *name;
   enum mesa_prim topology;
   uint32_t cull_mode;
   uint32_t primitive_id;

   /* 期望的线带，写成 6 个顶点里的序号。 */
   unsigned want[4];
};

/* got_bits 不为 NULL 时带回各输出顶点的位置（xyzw 的位形，线带 4 个、线段列表
 * 6 个，其余行填 ff），供两种拓扑对照。line_strip 选缺省做法（线带）还是对照的
 * 线段列表；c->want 写的是线带，线段列表按同一组边展开成 want[0] want[1]、
 * want[1] want[2]、want[2] want[0]。trace 选变体：诊断变体除位置输出不变之外，
 * 还核记录写的槽位与内容。 */
static void
test_rast_order_case(const struct rast_order_case *c, bool line_strip,
                     uint32_t got_bits[6][4], enum rast_trace_mode trace)
{
   const uint64_t outputs =
      BITFIELD64_BIT(VARYING_SLOT_POS) | BITFIELD64_BIT(VARYING_SLOT_VAR0);
   const enum mesa_prim want_mode =
      line_strip ? MESA_PRIM_LINE_STRIP : MESA_PRIM_LINES;
   const unsigned vertices = line_strip ? 4 : 6;
   const unsigned stride = line_strip ? 4 : 8;
   const unsigned want_max_indices = line_strip ? 6 : 9;

   if (got_bits != NULL)
      memset(got_bits, 0xff, 6 * 4 * sizeof(uint32_t));

   for (unsigned k = 0; k < vertices; k++) {
      struct panvk_polygon_mode_gs_key key;

      panvk_polygon_mode_gs_key_init(&key, MESA_PRIM_TRIANGLES, outputs, no_io16,
                                     0, 0, false);
      key.line_list = !line_strip;

      const unsigned want_vertex =
         line_strip ? c->want[k] : c->want[((k + 1) / 2) % 3];

      nir_builder b = nir_builder_init_simple_shader(
         MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
         "%s", c->name);

      panvk_nir_polygon_mode_gs(&b, &key, &layout);

      /* 剔除状态与视口按开发板该次绘制：正面方向取逆时针，视口 256×256，
       * 没开深度偏移。展开标志的开关留到拆段之后再代。 */
      const struct stub_values stub = {
         .cull_mode = c->cull_mode,
         .front_ccw = 1,
         .depth = true,
         .scale = {128.0f, 128.0f, 1.0f},
      };

      stub_polygon_sysvals(b.shader, &stub);

      struct panvk_gs_nir segs;

      const struct panvk_gs_lower_debug lower_debug = {
         .rast_positions = trace != RAST_TRACE_OFF,
      };

      CHECK(panvk_nir_lower_gs_debug(b.shader, &segs, &lower_debug) &&
               segs.rast != NULL,
            "%s: panvk_nir_lower_gs_debug failed", c->name);
      if (segs.rast == NULL) {
         ralloc_free(b.shader);
         return;
      }

      CHECK(segs.info.shape == POLY_GS_SHAPE_DYNAMIC_INDEXED,
            "%s: shape %d, want dynamic indexed", c->name, segs.info.shape);

      /* 每个输入图元的索引槽数、数量缓冲的字数、不做前缀和：panvk_cmd_gs_params 的
       * 单测按这组取值对照列表与带的绘制参数。 */
      CHECK(segs.info.max_indices == want_max_indices &&
               segs.info.count_words == 1 && !segs.info.prefix_sum &&
               segs.info.mode == want_mode,
            "%s: max_indices %u, count_words %u, prefix_sum %u, mode %u "
            "(line strip %d)",
            c->name, segs.info.max_indices, segs.info.count_words,
            (unsigned)segs.info.prefix_sum, (unsigned)segs.info.mode,
            (int)line_strip);
      CHECK(panvk_polygon_mode_gs_vertex_stride(want_mode) == stride,
            "%s: vertex id stride %u, want %u", c->name,
            panvk_polygon_mode_gs_vertex_stride(want_mode), stride);

      /* 6 个顶点、1 个实例的非索引直接绘制，两个参数缓冲由驱动的同一个函数填。 */
      const struct panvk_gs_direct_draw draw = {
         .input_prim = c->topology,
         .shape = segs.info.shape,
         .max_indices = segs.info.max_indices,
         .count_words = segs.info.count_words,
         .prefix_sum = segs.info.prefix_sum,
         .vertex_count = 6,
         .instance_count = 1,
         .vertex_outputs = outputs,
      };
      struct panvk_gs_direct_params params;
      struct rast_memory mem;

      CHECK(panvk_gs_fill_direct_params(&params, &draw),
            "%s: panvk_gs_fill_direct_params: %s", c->name,
            panvk_gs_direct_status_str(params.status));

      memset(&mem, 0, sizeof(mem));
      mem.vp = params.vp;
      mem.vp.output_buffer = RAST_OUT_ADDR;
      mem.gp = params.gp;

      /* 驱动对不记录的绘制填槽数 0；记录的绘制填缓冲地址与槽数。 */
      mem.gp.xfb_trace = RAST_TRACE_ADDR;
      mem.gp.xfb_trace_records =
         trace == RAST_TRACE_ON ? PANVK_POLYGON_MODE_TRACE_SLOTS : 0;

      for (unsigned v = 0; v < 6; v++) {
         memcpy(mem.out[v][0], cts_clip[v], sizeof(mem.out[v][0]));
         mem.out[v][1][0] = (float)v;
      }

      /* 动态索引形状：主段写的索引是"图元号 × 输出顶点数取整到 2 的幂 + 输出
       * 顶点号"，线带 4 个输出顶点时步长是 4，线段列表 6 个时是 8。 */
      const struct rast_inputs in = {
         .mem = &mem,
         .vertex_id = c->primitive_id * stride + k,
      };

      pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
      substitute_sysvals_for_test(segs.rast);

      bool progress;

      do {
         progress = nir_shader_intrinsics_pass(segs.rast, stub_rast_input,
                                               nir_metadata_none, (void *)&in);
         progress |= nir_opt_constant_folding(segs.rast);
         progress |= nir_opt_algebraic(segs.rast);
         progress |= nir_opt_copy_prop(segs.rast);
         progress |= nir_opt_remove_phis(segs.rast);
         progress |= nir_opt_dead_cf(segs.rast);
         progress |= nir_opt_dce(segs.rast);
      } while (progress);

      /* 位置按位形比较：线框的像素取决于交给硬件的浮点值本身。 */
      uint32_t got[4] = {~0u, ~0u, ~0u, ~0u};
      unsigned stores = 0;

      /* 记录写：按地址分成槽的前半（位置）与后半（标记、顶点号、实例号、保留）。 */
      uint32_t traced[2][4] = {{~0u, ~0u, ~0u, ~0u}, {~0u, ~0u, ~0u, ~0u}};
      unsigned global_stores = 0, traced_halves = 0;
      const uint64_t slot_addr =
         RAST_TRACE_ADDR +
         (uint64_t)in.vertex_id * PANVK_POLYGON_MODE_TRACE_SLOT_WORDS * 4;

      nir_foreach_function_impl(impl, segs.rast) {
         nir_foreach_block(block, impl) {
            nir_foreach_instr(instr, block) {
               if (instr->type != nir_instr_type_intrinsic)
                  continue;

               nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

               if (intr->intrinsic == nir_intrinsic_store_global) {
                  global_stores++;

                  if (!nir_src_is_const(intr->src[0]) ||
                      !nir_src_is_const(intr->src[1]) ||
                      nir_src_num_components(intr->src[0]) != 4)
                     continue;

                  const uint64_t addr = nir_src_as_uint(intr->src[1]);

                  if (addr != slot_addr && addr != slot_addr + 16)
                     continue;

                  for (unsigned i = 0; i < 4; i++) {
                     traced[addr != slot_addr][i] =
                        (uint32_t)nir_src_comp_as_uint(intr->src[0], i);
                  }
                  traced_halves++;
                  continue;
               }

               if (intr->intrinsic != nir_intrinsic_store_output ||
                   nir_intrinsic_io_semantics(intr).location != VARYING_SLOT_POS)
                  continue;

               stores++;

               if (!nir_src_is_const(intr->src[0]))
                  continue;

               const unsigned first = nir_intrinsic_component(intr);

               for (unsigned i = 0; i < nir_src_num_components(intr->src[0]); i++) {
                  if (first + i < 4) {
                     got[first + i] =
                        (uint32_t)nir_src_comp_as_uint(intr->src[0], i);
                  }
               }
            }
         }
      }

      uint32_t want[4];

      memcpy(want, mem.out[want_vertex][0], sizeof(want));

      CHECK(stores > 0 && memcmp(got, want, sizeof(want)) == 0,
            "%s: %s vertex %u (rast vertex id %u) is "
            "%08x %08x %08x %08x, want v%u = %08x %08x %08x %08x; "
            "%u position store(s)",
            c->name, line_strip ? "line strip" : "line list", k, in.vertex_id,
            got[0], got[1], got[2], got[3], want_vertex, want[0], want[1],
            want[2], want[3], stores);

      if (got_bits != NULL)
         memcpy(got_bits[k], got, sizeof(got));

      /* 缺省的变体与没有记录缓冲的绘制一个字都不写；有记录缓冲时恰好写这个
       * 顶点号的一槽：前半是交给硬件的位置，后半是标记、顶点号与实例号 0。 */
      if (trace == RAST_TRACE_ON) {
         const uint32_t want_tail[4] = {PANVK_POLYGON_MODE_TRACE_MAGIC,
                                        in.vertex_id, 0, 0};

         CHECK(global_stores == 2 && traced_halves == 2 &&
                  memcmp(traced[0], want, sizeof(want)) == 0 &&
                  memcmp(traced[1], want_tail, sizeof(want_tail)) == 0,
               "%s: position trace of rast vertex id %u: %u global store(s), "
               "%u in its slot, position %08x %08x %08x %08x, tail %08x %08x "
               "%08x %08x",
               c->name, in.vertex_id, global_stores, traced_halves,
               traced[0][0], traced[0][1], traced[0][2], traced[0][3],
               traced[1][0], traced[1][1], traced[1][2], traced[1][3]);
      } else {
         CHECK(global_stores == 0,
               "%s: %u global store(s) in the rast segment without a trace "
               "buffer (trace mode %d)",
               c->name, global_stores, (int)trace);
      }

      ralloc_free(segs.count);
      ralloc_free(segs.rast);
      ralloc_free(segs.pre);
      ralloc_free(b.shader);
   }
}

/* 开发板失败的该次绘制：6 个顶点的三角形带、非索引的直接绘制、剔除背面、
 * provoking 顶点取第一个。带的 tri0、tri1、tri3 不被剔除，各核一遍硬件收到的
 * 线带；三角形列表的第二个三角形（同样是 v3、v4、v5，剔除正面时画出）作对照。
 *
 * 开发板实测：列表用例（front_triangles_line）的边 v3—v4 在第 116、125、134 行画
 * 在第 51、50、49 列，与线段相符；带用例画在第 50、49、48 列。这里核两种拓扑下
 * 光栅化段对这个三角形输出的 4 个位置逐位相同，且就是顶点着色器写的值：差别
 * 不出在生成器、拆段与参数缓冲的内容上。 */
static void
test_rast_strip_order(void)
{
   static const struct rast_order_case cases[] = {
      {"rast order: strip, even triangle 0", MESA_PRIM_TRIANGLE_STRIP, 2, 0,
       {0, 1, 2, 0}},
      {"rast order: strip, odd triangle 1", MESA_PRIM_TRIANGLE_STRIP, 2, 1,
       {1, 2, 3, 1}},
      {"rast order: strip, odd triangle 3 (the board failure)",
       MESA_PRIM_TRIANGLE_STRIP, 2, 3, {3, 4, 5, 3}},
      {"rast order: list, triangle 1", MESA_PRIM_TRIANGLES, 1, 1, {3, 4, 5, 3}},
   };

   for (unsigned strip = 0; strip < 2; strip++) {
      uint32_t bits[ARRAY_SIZE(cases)][6][4];
      const char *how = strip ? "line strip" : "line list";

      for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
         test_rast_order_case(&cases[i], strip != 0, bits[i], RAST_TRACE_OFF);
         fflush(stdout);
      }

      CHECK(memcmp(bits[2], bits[3], sizeof(bits[2])) == 0,
            "rast order (%s): strip triangle 3 and list triangle 1 give the "
            "hardware different positions",
            how);

      /* 边 v3—v4 两端的位形（重放用例的随机数得到）：线带与线段列表的第 0、1 个
       * 输出顶点都是这条边。 */
      CHECK(bits[2][0][0] == 0xBF315A72 && bits[2][0][1] == 0x3F3EB77E &&
               bits[2][1][0] == 0xBF1914F6 && bits[2][1][1] == 0xBDEC2F18 &&
               bits[2][0][2] == 0 && bits[2][0][3] == 0x3F800000 &&
               bits[2][1][2] == 0 && bits[2][1][3] == 0x3F800000,
            "rast order (%s): edge v3-v4 of strip triangle 3 is "
            "%08x %08x %08x %08x - %08x %08x %08x %08x",
            how, bits[2][0][0], bits[2][0][1], bits[2][0][2], bits[2][0][3],
            bits[2][1][0], bits[2][1][1], bits[2][1][2], bits[2][1][3]);
   }
}

/* 对照做法线段列表（PANVK_DEBUG=polygon_mode_line_list）在开发板失败的该次绘制上
 * 交给硬件的内容：带的第 3 个三角形的 6 个输出顶点依次是 v3 v4、v4 v5、v5 v3，
 * 图元号 3 的顶点号是 24～29（步长 8），poly 给每个图元分 9 个索引槽、按
 * MESA_PRIM_LINES 画。键的缺省值是线带：缺省改成线段列表时本项失败。 */
static void
test_rast_line_list(void)
{
   static const struct rast_order_case board = {
      "line list: strip, odd triangle 3 (the board failure)",
      MESA_PRIM_TRIANGLE_STRIP, 2, 3, {3, 4, 5, 3}};
   static const unsigned want[6] = {3, 4, 4, 5, 5, 3};
   uint32_t bits[6][4];

   test_rast_order_case(&board, false, bits, RAST_TRACE_OFF);

   for (unsigned k = 0; k < 6; k++) {
      CHECK(memcmp(bits[k], cts_clip[want[k]], sizeof(bits[k])) == 0,
            "line list: output vertex %u is %08x %08x %08x %08x, want v%u", k,
            bits[k][0], bits[k][1], bits[k][2], bits[k][3], want[k]);
   }

   /* 键的缺省值是线带加图元重启；线段列表的开关只改这一项。 */
   struct panvk_polygon_mode_gs_key key;

   panvk_polygon_mode_gs_key_init(&key, MESA_PRIM_TRIANGLES,
                                  BITFIELD64_BIT(VARYING_SLOT_POS), no_io16, 0,
                                  0, false);
   CHECK(!key.line_list &&
            panvk_polygon_mode_gs_output_prim(false, key.line_list) ==
               MESA_PRIM_LINE_STRIP,
         "line strip: the key does not default to the line strip");
   CHECK(panvk_polygon_mode_gs_output_prim(false, true) == MESA_PRIM_LINES &&
            panvk_polygon_mode_gs_output_prim(true, false) == MESA_PRIM_POINTS &&
            panvk_polygon_mode_gs_output_prim(true, true) == MESA_PRIM_POINTS,
         "line list: output primitive of the line list switch and of points");

   /* 线段列表与缺省做法的键不同，设备级缓存分开编。 */
   struct panvk_polygon_mode_gs_key list = key;

   list.line_list = true;
   CHECK(!panvk_polygon_mode_gs_key_equal(&key, &list),
         "line list: the line list shares the cache key with the default");

   /* 每个输出顶点取三角形的哪个顶点、每个图元占几个顶点号。 */
   static const unsigned list_corner[6] = {0, 1, 1, 2, 2, 0};
   static const unsigned strip_corner[4] = {0, 1, 2, 0};

   for (unsigned i = 0; i < 6; i++) {
      CHECK(panvk_polygon_mode_gs_output_corner(MESA_PRIM_LINES, i) ==
               list_corner[i],
            "line list: output vertex %u takes corner %u", i,
            panvk_polygon_mode_gs_output_corner(MESA_PRIM_LINES, i));
   }
   for (unsigned i = 0; i < 4; i++) {
      CHECK(panvk_polygon_mode_gs_output_corner(MESA_PRIM_LINE_STRIP, i) ==
               strip_corner[i],
            "line strip: output vertex %u takes corner %u", i,
            panvk_polygon_mode_gs_output_corner(MESA_PRIM_LINE_STRIP, i));
   }
   CHECK(panvk_polygon_mode_gs_vertices_out(MESA_PRIM_LINES) == 6 &&
            panvk_polygon_mode_gs_vertices_out(MESA_PRIM_LINE_STRIP) == 4 &&
            panvk_polygon_mode_gs_vertices_out(MESA_PRIM_POINTS) == 3 &&
            panvk_polygon_mode_gs_vertex_stride(MESA_PRIM_LINES) == 8 &&
            panvk_polygon_mode_gs_vertex_stride(MESA_PRIM_LINE_STRIP) == 4 &&
            panvk_polygon_mode_gs_vertex_stride(MESA_PRIM_POINTS) == 4,
         "line list: vertex counts and vertex id strides");
}

/* ===================== 位置记录 ===================== */

/* PANVK_DEBUG=polygon_mode_positions 的诊断变体，按开发板的两次绘制（带的第 3 个
 * 三角形与列表的第 1 个三角形）核：交给硬件的位置与缺省的变体逐位相同；有记录
 * 缓冲时每个顶点号写自己的一槽，内容是同一个位置；没有记录缓冲时不写。 */
static void
test_rast_position_trace(void)
{
   static const struct rast_order_case cases[] = {
      {"position trace: strip, odd triangle 3", MESA_PRIM_TRIANGLE_STRIP, 2, 3,
       {3, 4, 5, 3}},
      {"position trace: list, triangle 1", MESA_PRIM_TRIANGLES, 1, 1,
       {3, 4, 5, 3}},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      for (unsigned strip = 0; strip < 2; strip++) {
         uint32_t off[6][4], on[6][4], no_slots[6][4];

         test_rast_order_case(&cases[i], strip != 0, off, RAST_TRACE_OFF);
         test_rast_order_case(&cases[i], strip != 0, on, RAST_TRACE_ON);
         test_rast_order_case(&cases[i], strip != 0, no_slots,
                              RAST_TRACE_NO_SLOTS);

         CHECK(memcmp(off, on, sizeof(off)) == 0 &&
                  memcmp(off, no_slots, sizeof(off)) == 0,
               "%s (line strip %u): the diagnostic variant changes the "
               "positions given to the hardware",
               cases[i].name, strip);
         fflush(stdout);
      }
   }
}

/* 位置记录写进日志的一行。第一项是开发板失败的该次绘制预期的原文：三角形带
 * 的第 3 个三角形，4 个顶点的位置就是用例的 v3、v4、v5、v3。第二项是被剔除的
 * 图元（槽里没有标记）与点模式的 3 个顶点。 */
static void
test_positions_format(void)
{
   char line[512];
   uint32_t slots[4][PANVK_POLYGON_MODE_TRACE_SLOT_WORDS];
   static const unsigned strip3[4] = {3, 4, 5, 3};

   memset(slots, 0, sizeof(slots));

   for (unsigned k = 0; k < 4; k++) {
      memcpy(slots[k], cts_clip[strip3[k]], 4 * sizeof(uint32_t));
      slots[k][4] = PANVK_POLYGON_MODE_TRACE_MAGIC;
      slots[k][5] = 12 + k;
   }

   int len = panvk_polygon_mode_positions_format(
      line, sizeof(line), 1, MESA_PRIM_TRIANGLE_STRIP, 3, slots[0], 4);
   static const char want_strip[] =
      "panvk: polygon mode positions #1: topology TRIANGLE_STRIP, primitive 3, "
      "rast output xyzw: bf315a72 3f3eb77e 00000000 3f800000 | "
      "bf1914f6 bdec2f18 00000000 3f800000 | "
      "3ebca460 3f65a90a 00000000 3f800000 | "
      "bf315a72 3f3eb77e 00000000 3f800000";

   CHECK(len == (int)strlen(want_strip) && strcmp(line, want_strip) == 0,
         "positions format: strip triangle 3 gives \"%s\"", line);

   memset(slots, 0, sizeof(slots));
   memcpy(slots[1], cts_clip[4], 4 * sizeof(uint32_t));
   slots[1][4] = PANVK_POLYGON_MODE_TRACE_MAGIC;

   len = panvk_polygon_mode_positions_format(
      line, sizeof(line), 7, MESA_PRIM_TRIANGLES, 0, slots[0], 3);
   static const char want_list[] =
      "panvk: polygon mode positions #7: topology TRIANGLE_LIST, primitive 0, "
      "rast output xyzw: not shaded | bf1914f6 bdec2f18 00000000 3f800000 | "
      "not shaded";

   CHECK(len == (int)strlen(want_list) && strcmp(line, want_list) == 0,
         "positions format: culled vertices give \"%s\"", line);

   /* 缓冲不够长时不越界，返回值仍是完整的长度（同 snprintf）。 */
   char small[40];

   memset(small, 0x55, sizeof(small));
   len = panvk_polygon_mode_positions_format(
      small, 32, 7, MESA_PRIM_TRIANGLES, 0, slots[0], 3);
   CHECK(len == (int)strlen(want_list) && small[31] == '\0' &&
            small[32] == 0x55 && strncmp(small, want_list, 31) == 0,
         "positions format: truncated output is \"%.31s\" (length %d)", small,
         len);
}

/* ===================== 对照变体 ===================== */

/* 开发板实测的两次绘制里主几何段写的索引（位置记录的 rast indices 行）：三角形带
 * 4 个图元、图元 2 被剔除；三角形列表 2 个图元、图元 0 被剔除。每个图元 6 个索引槽。 */
#define RST 0xffffffffu
static const uint32_t board_strip_indices[4 * 6] = {
   0x0, 0x1, 0x2, 0x3, RST, RST, 0x4, 0x5, 0x6, 0x7, RST, RST,
   RST, RST, RST, RST, RST, RST, 0xc, 0xd, 0xe, 0xf, RST, RST,
};
static const uint32_t board_list_indices[2 * 6] = {
   RST, RST, RST, RST, RST, RST, 0x4, 0x5, 0x6, 0x7, RST, RST,
};

/* 按变体改写一份索引，与命令流里做的相同（csf/panvk_vX_cmd_draw.c 的
 * polygon_mode_variant_apply）：重排变体先把原索引整段拷出，再按
 * panvk_polygon_mode_variant_copy_source 逐字取回；其余变体按
 * panvk_polygon_mode_variant_index 写定值。 */
static void
apply_variant_mask(enum panvk_polygon_mode_variant variant, uint32_t keep_mask,
                   uint32_t *idx, uint32_t prims, uint32_t max_indices)
{
   uint32_t orig[PANVK_POLYGON_MODE_VARIANT_MAX_WORDS];
   const uint32_t words = prims * max_indices;

   CHECK(words <= ARRAY_SIZE(orig), "apply variant: %u words", words);
   if (words > ARRAY_SIZE(orig))
      return;
   memcpy(orig, idx, words * sizeof(uint32_t));

   for (uint32_t w = 0; w < words; w++) {
      uint32_t v;

      if (panvk_polygon_mode_variant_copies(variant)) {
         if (panvk_polygon_mode_variant_copy_source(variant, prims, max_indices,
                                                    w, &v))
            idx[w] = orig[v];
      } else if (panvk_polygon_mode_variant_index(variant, keep_mask, prims,
                                                  max_indices, w, &v)) {
         idx[w] = v;
      }
   }
}

static void
apply_variant(enum panvk_polygon_mode_variant variant, uint32_t *idx,
              uint32_t prims, uint32_t max_indices)
{
   apply_variant_mask(variant, 0, idx, prims, max_indices);
}

/* 两个对照变体按开发板的索引改写：
 * - KEEP_LAST 下带只剩图元 3 的 0c～0f，列表不变（图元 0 本来就被剔除）。
 * - SHIFT_LAST 下列表图元 1 的索引变成带的图元 3 的 0c～0f，顶点偏移 -8：硬件的
 *   顶点号 = 索引值 + 顶点偏移，仍是 4～7，光栅化段按顶点号算位置。
 * 另核不适用的条件各有原因、NONE 不改写。 */
static void
test_polygon_mode_variants(void)
{
   uint32_t idx[4 * 6];

   memcpy(idx, board_strip_indices, sizeof(idx));
   apply_variant(PANVK_POLYGON_MODE_VARIANT_KEEP_LAST, idx, 4, 6);
   for (unsigned w = 0; w < 18; w++)
      CHECK(idx[w] == RST, "variant keep_last: strip word %u is %08x", w,
            idx[w]);
   CHECK(memcmp(idx + 18, board_strip_indices + 18, 6 * sizeof(uint32_t)) == 0,
         "variant keep_last: strip primitive 3 changed to %08x %08x %08x %08x",
         idx[18], idx[19], idx[20], idx[21]);

   memcpy(idx, board_list_indices, sizeof(board_list_indices));
   apply_variant(PANVK_POLYGON_MODE_VARIANT_KEEP_LAST, idx, 2, 6);
   CHECK(memcmp(idx, board_list_indices, sizeof(board_list_indices)) == 0,
         "variant keep_last: the list draw changed");

   memcpy(idx, board_list_indices, sizeof(board_list_indices));
   apply_variant(PANVK_POLYGON_MODE_VARIANT_SHIFT_LAST, idx, 2, 6);
   CHECK(memcmp(idx, board_list_indices, 6 * sizeof(uint32_t)) == 0 &&
            memcmp(idx + 6, board_strip_indices + 18, 6 * sizeof(uint32_t)) ==
               0,
         "variant shift_last: list primitive 1 is %08x %08x %08x %08x %08x "
         "%08x",
         idx[6], idx[7], idx[8], idx[9], idx[10], idx[11]);

   const int32_t off = panvk_polygon_mode_variant_vertex_offset(
      PANVK_POLYGON_MODE_VARIANT_SHIFT_LAST);
   CHECK(off == -8, "variant shift_last: vertex offset %d", off);
   for (unsigned k = 0; k < 4; k++) {
      CHECK(idx[6 + k] + (uint32_t)off == board_list_indices[6 + k],
            "variant shift_last: hardware vertex id of slot %u is %08x", k,
            idx[6 + k] + (uint32_t)off);
   }
   CHECK(panvk_polygon_mode_variant_vertex_offset(
            PANVK_POLYGON_MODE_VARIANT_KEEP_LAST) == 0 &&
            panvk_polygon_mode_variant_vertex_offset(
               PANVK_POLYGON_MODE_VARIANT_NONE) == 0,
         "variant: keep_last and none must keep vertex offset 0");

   memcpy(idx, board_strip_indices, sizeof(idx));
   apply_variant(PANVK_POLYGON_MODE_VARIANT_NONE, idx, 4, 6);
   CHECK(memcmp(idx, board_strip_indices, sizeof(idx)) == 0,
         "variant none: indices changed");

   /* 开发板两次绘制的参数都适用；其余每一项不适用的条件各给出原因。线段列表
    * （对照做法，每个图元 9 个索引槽）不适用 shift_last（按线带写）。keep 的
    * 保留集合是 {0, 3}：只有两个图元的列表没有图元 3。重排变体要至少两个图元。 */
   static const struct {
      enum mesa_prim out;
      uint32_t instances, prims, max_indices;
      bool dynamic;
      /* keep_last、shift_last、keep、last_first、far_edge */
      bool rejected[5];
   } cases[] = {
      /* 带（开发板实测，线带） */
      {MESA_PRIM_LINE_STRIP, 1, 4, 6, true, {false, false, false, false, false}},
      /* 列表（开发板实测，线带） */
      {MESA_PRIM_LINE_STRIP, 1, 2, 6, true, {false, false, true, false, false}},
      /* 带，线段列表 */
      {MESA_PRIM_LINES, 1, 4, 9, true, {false, true, false, false, false}},
      /* 只有一个图元 */
      {MESA_PRIM_LINE_STRIP, 1, 1, 6, true, {false, false, true, true, true}},
      /* 点模式 */
      {MESA_PRIM_POINTS, 1, 2, 3, true, {true, true, true, true, true}},
      /* 两个实例 */
      {MESA_PRIM_LINE_STRIP, 2, 2, 6, true, {true, true, true, true, true}},
      /* 没有图元 */
      {MESA_PRIM_LINE_STRIP, 1, 0, 6, true, {true, true, true, true, true}},
      /* 索引槽少于线带的 4 个输出顶点 */
      {MESA_PRIM_LINE_STRIP, 1, 2, 3, true, {true, true, true, true, true}},
      /* 索引槽少于线段列表的 6 个输出顶点 */
      {MESA_PRIM_LINES, 1, 2, 5, true, {true, true, true, true, true}},
      /* 超过 96 个字 */
      {MESA_PRIM_LINE_STRIP, 1, 17, 6, true, {true, true, true, true, true}},
      {MESA_PRIM_LINES, 1, 11, 9, true, {true, true, true, true, true}},
      /* 不读主几何段写的索引 */
      {MESA_PRIM_LINE_STRIP, 1, 2, 6, false, {true, true, true, true, true}},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      for (unsigned v = PANVK_POLYGON_MODE_VARIANT_KEEP_LAST;
           v <= PANVK_POLYGON_MODE_VARIANT_FAR_EDGE; v++) {
         const char *why = panvk_polygon_mode_variant_reject(
            (enum panvk_polygon_mode_variant)v, cases[i].out, 0x9,
            cases[i].instances, cases[i].prims, cases[i].max_indices,
            cases[i].dynamic);

         CHECK((why != NULL) ==
                  cases[i].rejected[v - PANVK_POLYGON_MODE_VARIANT_KEEP_LAST],
               "variant %s case %u: reject reason %s",
               panvk_polygon_mode_variant_name(
                  (enum panvk_polygon_mode_variant)v),
               i, why ? why : "(none)");
      }

      CHECK(panvk_polygon_mode_variant_reject(
               PANVK_POLYGON_MODE_VARIANT_NONE, cases[i].out, 0,
               cases[i].instances, cases[i].prims, cases[i].max_indices,
               cases[i].dynamic) == NULL,
            "variant none case %u is rejected", i);
   }

   /* keep 的保留集合为空（环境变量没有设或不合法）时不适用。 */
   CHECK(panvk_polygon_mode_variant_reject(
            PANVK_POLYGON_MODE_VARIANT_KEEP_SET, MESA_PRIM_LINE_STRIP, 0, 1, 4,
            6, true) != NULL,
         "variant keep: an empty keep set is applied");

   CHECK(strcmp(panvk_polygon_mode_variant_name(
                   PANVK_POLYGON_MODE_VARIANT_KEEP_LAST),
                "keep_last") == 0 &&
            strcmp(panvk_polygon_mode_variant_name(
                      PANVK_POLYGON_MODE_VARIANT_SHIFT_LAST),
                   "shift_last") == 0 &&
            strcmp(panvk_polygon_mode_variant_name(
                      PANVK_POLYGON_MODE_VARIANT_NONE),
                   "none") == 0,
         "variant names");
}

/* 按开发板的索引核四个判读用的对照变体：
 * - keep：保留 {0,3}、{1,3}、{3} 时其余图元全是重启值、保留的图元不变；{3} 与
 *   keep_last 相同。保留集合按环境变量的写法解析。
 * - last_first：带按 3 0 1 2 的次序画，被剔除的图元 2 仍全是重启值；线段列表
 *   （每个图元 9 个槽）同样只搬次序。
 * - far_edge：列表关剔除后图元 0 也有索引（"图元号 × 4 + 第几个顶点"，按主几何段
 *   的写法推出 [推断]），改写后图元 1 在前、图元 0 在后。
 * - 变体的说明一行、开关的先后、位置 FIFO 的查找。 */
static void
test_polygon_mode_order_variants(void)
{
   uint32_t mask;

   CHECK(panvk_polygon_mode_keep_parse("0,3", &mask) == NULL && mask == 0x9,
         "keep parse: \"0,3\" gives %08x", mask);
   CHECK(panvk_polygon_mode_keep_parse("1, 3", &mask) == NULL && mask == 0xa,
         "keep parse: \"1, 3\" gives %08x", mask);
   CHECK(panvk_polygon_mode_keep_parse("3", &mask) == NULL && mask == 0x8,
         "keep parse: \"3\" gives %08x", mask);
   CHECK(panvk_polygon_mode_keep_parse("31", &mask) == NULL &&
            mask == 0x80000000u,
         "keep parse: \"31\" gives %08x", mask);
   static const char *const bad[] = {"", ",,", "a", "0;3", "32", "-1", "999"};
   for (unsigned i = 0; i < ARRAY_SIZE(bad); i++) {
      mask = 0x1234;
      CHECK(panvk_polygon_mode_keep_parse(bad[i], &mask) != NULL && mask == 0,
            "keep parse: \"%s\" is accepted (%08x)", bad[i], mask);
   }
   mask = 0x1234;
   CHECK(panvk_polygon_mode_keep_parse(NULL, &mask) != NULL && mask == 0,
         "keep parse: an unset variable is accepted");

   uint32_t idx[4 * 9];
   static const uint32_t keep_sets[3] = {0x9, 0xa, 0x8};

   for (unsigned k = 0; k < ARRAY_SIZE(keep_sets); k++) {
      memcpy(idx, board_strip_indices, sizeof(board_strip_indices));
      apply_variant_mask(PANVK_POLYGON_MODE_VARIANT_KEEP_SET, keep_sets[k], idx,
                         4, 6);
      for (unsigned w = 0; w < 24; w++) {
         const bool kept = keep_sets[k] & BITFIELD_BIT(w / 6);

         CHECK(idx[w] == (kept ? board_strip_indices[w] : RST),
               "variant keep %08x: strip word %u is %08x", keep_sets[k], w,
               idx[w]);
      }
   }

   uint32_t last[4 * 6];

   memcpy(last, board_strip_indices, sizeof(last));
   apply_variant(PANVK_POLYGON_MODE_VARIANT_KEEP_LAST, last, 4, 6);
   CHECK(memcmp(idx, last, sizeof(last)) == 0,
         "variant keep {3} differs from keep_last");

   static const uint32_t want_last_first[4 * 6] = {
      0xc, 0xd, 0xe, 0xf, RST, RST, 0x0, 0x1, 0x2, 0x3, RST, RST,
      0x4, 0x5, 0x6, 0x7, RST, RST, RST, RST, RST, RST, RST, RST,
   };

   memcpy(idx, board_strip_indices, sizeof(board_strip_indices));
   apply_variant(PANVK_POLYGON_MODE_VARIANT_LAST_FIRST, idx, 4, 6);
   CHECK(memcmp(idx, want_last_first, sizeof(want_last_first)) == 0,
         "variant last_first: strip is %08x %08x %08x %08x | %08x %08x %08x "
         "%08x | %08x %08x %08x %08x | %08x",
         idx[0], idx[1], idx[2], idx[3], idx[6], idx[7], idx[8], idx[9],
         idx[12], idx[13], idx[14], idx[15], idx[18]);

   /* 线段列表：带的四个图元，步长 8、每个图元 6 个顶点号与 3 个重启值。 */
   uint32_t list_idx[4 * 9];

   for (unsigned p = 0; p < 4; p++) {
      for (unsigned k = 0; k < 9; k++)
         list_idx[p * 9 + k] = p != 2 && k < 6 ? p * 8 + k : RST;
   }
   memcpy(idx, list_idx, sizeof(list_idx));
   apply_variant(PANVK_POLYGON_MODE_VARIANT_LAST_FIRST, idx, 4, 9);
   static const unsigned order[4] = {3, 0, 1, 2};
   for (unsigned q = 0; q < 4; q++) {
      CHECK(memcmp(idx + q * 9, list_idx + order[q] * 9,
                   9 * sizeof(uint32_t)) == 0,
            "variant last_first: line list primitive %u is not the old %u", q,
            order[q]);
   }

   /* 列表关剔除之后，两个三角形都有索引。 */
   static const uint32_t list_no_cull[2 * 6] = {
      0x0, 0x1, 0x2, 0x3, RST, RST, 0x4, 0x5, 0x6, 0x7, RST, RST,
   };
   static const uint32_t want_far_edge[2 * 6] = {
      0x4, 0x5, 0x6, 0x7, RST, RST, 0x0, 0x1, 0x2, 0x3, RST, RST,
   };

   memcpy(idx, list_no_cull, sizeof(list_no_cull));
   apply_variant(PANVK_POLYGON_MODE_VARIANT_FAR_EDGE, idx, 2, 6);
   CHECK(memcmp(idx, want_far_edge, sizeof(want_far_edge)) == 0,
         "variant far_edge: list is %08x %08x %08x %08x | %08x %08x %08x %08x",
         idx[0], idx[1], idx[2], idx[3], idx[6], idx[7], idx[8], idx[9]);

   /* 重排变体不写定值，定值变体不重排。 */
   uint32_t v;

   CHECK(!panvk_polygon_mode_variant_index(PANVK_POLYGON_MODE_VARIANT_LAST_FIRST,
                                           0, 4, 6, 0, &v) &&
            !panvk_polygon_mode_variant_index(
               PANVK_POLYGON_MODE_VARIANT_FAR_EDGE, 0, 2, 6, 0, &v) &&
            !panvk_polygon_mode_variant_copy_source(
               PANVK_POLYGON_MODE_VARIANT_KEEP_SET, 4, 6, 0, &v) &&
            !panvk_polygon_mode_variant_copy_source(
               PANVK_POLYGON_MODE_VARIANT_LAST_FIRST, 4, 6, 24, &v),
         "variant: constant and copy variants mixed up");
   CHECK(panvk_polygon_mode_variant_vertex_offset(
            PANVK_POLYGON_MODE_VARIANT_KEEP_SET) == 0 &&
            panvk_polygon_mode_variant_vertex_offset(
               PANVK_POLYGON_MODE_VARIANT_LAST_FIRST) == 0 &&
            panvk_polygon_mode_variant_vertex_offset(
               PANVK_POLYGON_MODE_VARIANT_FAR_EDGE) == 0,
         "variant: only shift_last moves the vertex offset");

   /* 说明一行：日志与绘制转储的 variant 一行用它。 */
   static const struct {
      enum panvk_polygon_mode_variant variant;
      uint32_t keep_mask, prims;
      const char *want;
   } descs[] = {
      {PANVK_POLYGON_MODE_VARIANT_NONE, 0, 0, "none"},
      {PANVK_POLYGON_MODE_VARIANT_KEEP_LAST, 0, 4, "keep_last"},
      {PANVK_POLYGON_MODE_VARIANT_KEEP_SET, 0x9, 4, "keep (primitives 0,3 of 4)"},
      {PANVK_POLYGON_MODE_VARIANT_KEEP_SET, 0x8, 4, "keep (primitives 3 of 4)"},
      {PANVK_POLYGON_MODE_VARIANT_LAST_FIRST, 0, 4,
       "last_first (primitive order 3 0 1 2)"},
      {PANVK_POLYGON_MODE_VARIANT_FAR_EDGE, 0, 2,
       "far_edge (culling off, primitive order 1 0)"},
   };
   char buf[96];

   for (unsigned i = 0; i < ARRAY_SIZE(descs); i++) {
      const int len = panvk_polygon_mode_variant_describe(
         buf, sizeof(buf), descs[i].variant, descs[i].keep_mask,
         descs[i].prims);

      CHECK(len == (int)strlen(descs[i].want) && strcmp(buf, descs[i].want) == 0,
            "variant describe %u: \"%s\" (%d), want \"%s\"", i, buf, len,
            descs[i].want);
   }

   char small[12];

   memset(small, 0x55, sizeof(small));
   const int len = panvk_polygon_mode_variant_describe(
      small, 8, PANVK_POLYGON_MODE_VARIANT_LAST_FIRST, 0, 4);
   CHECK(len == (int)strlen("last_first (primitive order 3 0 1 2)") &&
            small[7] == '\0' && (unsigned char)small[8] == 0x55 &&
            strncmp(small, "last_fi", 7) == 0,
         "variant describe: truncated output is \"%.7s\" (%d)", small, len);

   /* 开关同时打开时的先后。 */
   CHECK(panvk_polygon_mode_variant_pick(true, true, true, true, true, true) ==
               PANVK_POLYGON_MODE_VARIANT_INDICES &&
            panvk_polygon_mode_variant_pick(false, true, true, true, true,
                                            true) ==
               PANVK_POLYGON_MODE_VARIANT_SHIFT_LAST &&
            panvk_polygon_mode_variant_pick(false, false, true, true, true,
                                            true) ==
               PANVK_POLYGON_MODE_VARIANT_KEEP_LAST &&
            panvk_polygon_mode_variant_pick(false, false, false, true, true,
                                            true) ==
               PANVK_POLYGON_MODE_VARIANT_KEEP_SET &&
            panvk_polygon_mode_variant_pick(false, false, false, false, true,
                                            true) ==
               PANVK_POLYGON_MODE_VARIANT_FAR_EDGE &&
            panvk_polygon_mode_variant_pick(false, false, false, false, false,
                                            true) ==
               PANVK_POLYGON_MODE_VARIANT_LAST_FIRST &&
            panvk_polygon_mode_variant_pick(false, false, false, false, false,
                                            false) ==
               PANVK_POLYGON_MODE_VARIANT_NONE,
         "variant pick order");

   /* 位置 FIFO 的查找：v4 的裁剪坐标（开发板实测 BF1914F6 BDEC2F18）按 256×256
    * 视口换成窗口坐标约 (51.459, 113.239)。设想的拷贝里第 10 个字起是偏了
    * (-0.15, -0.02) 像素的窗口坐标，第 40 个字起是裁剪坐标原样，第 3 个字只有 x
    * 相近、第 4 个字不是 y（不应算一处）。 */
   uint32_t fifo[64] = {0};
   const float cx = uif(0xbf1914f6u), cy = uif(0xbdec2f18u);
   const float wx = cx * 128.0f + 128.0f, wy = cy * 128.0f + 128.0f;
   unsigned hits[PANVK_POLYGON_MODE_FIFO_MAX_HITS];

   fifo[3] = fui(wx);
   fifo[4] = fui(200.0f);
   fifo[10] = fui(wx - 0.15f);
   fifo[11] = fui(wy - 0.02f);
   fifo[12] = 0;
   fifo[13] = fui(1.0f);
   fifo[40] = 0xbf1914f6u;
   fifo[41] = 0xbdec2f18u;
   fifo[50] = 0x7fc00000u; /* NaN 不算 */
   fifo[51] = fui(wy);

   unsigned n = panvk_polygon_mode_fifo_find(fifo, ARRAY_SIZE(fifo), wx, wy,
                                             PANVK_POLYGON_MODE_FIFO_TOLERANCE,
                                             false, hits, ARRAY_SIZE(hits));
   CHECK(n == 1 && hits[0] == 10, "fifo find: window %u hit(s), first %u", n,
         n ? hits[0] : 0);

   n = panvk_polygon_mode_fifo_find(fifo, ARRAY_SIZE(fifo), cx, cy, 0.0f, true,
                                    hits, ARRAY_SIZE(hits));
   CHECK(n == 1 && hits[0] == 40, "fifo find: clip bits %u hit(s), first %u", n,
         n ? hits[0] : 0);

   /* 找到的个数全部计，下标只写前 max_hits 个。 */
   uint32_t many[2 * 12];
   for (unsigned i = 0; i < ARRAY_SIZE(many); i += 2) {
      many[i] = fui(wx);
      many[i + 1] = fui(wy);
   }
   hits[1] = 0xdead;
   n = panvk_polygon_mode_fifo_find(many, ARRAY_SIZE(many), wx, wy, 0.5f, false,
                                    hits, 1);
   CHECK(n == 12 && hits[0] == 0 && hits[1] == 0xdead,
         "fifo find: %u hit(s) in the repeated buffer", n);
}
#undef RST

/* ===================== 线框交给硬件的索引与绘制模式 ===================== */

/* 拆段之后的形状参数：poly 的分槽、输出图元与每个输出图元的顶点数，取自真实的
 * 生成与拆段（cullMode 留成运行时读取，与驱动相同）。 */
struct rast_index_shape {
   struct poly_gs_info info;
   unsigned vertices_out;
};

static struct rast_index_shape
lower_line_shape(bool line_strip)
{
   struct rast_index_shape shape = {0};
   struct panvk_polygon_mode_gs_key key;

   panvk_polygon_mode_gs_key_init(&key, MESA_PRIM_TRIANGLES,
                                  BITFIELD64_BIT(VARYING_SLOT_POS), no_io16, 0,
                                  0, false);
   key.line_list = !line_strip;

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "line indices");

   panvk_nir_polygon_mode_gs(&b, &key, &layout);
   shape.vertices_out = b.shader->info.gs.vertices_out;

   /* 剔除模式不代常数：留成运行时的推常量读取，输出顶点数编译时定不下来。 */
   const struct stub_values stub = {.cull_mode = 2, .front_ccw = 1};
   struct panvk_gs_nir segs;

   stub_polygon_sysvals(b.shader, &stub);
   CHECK(panvk_nir_lower_gs(b.shader, &segs), "line indices: lowering failed");
   shape.info = segs.info;

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(b.shader);
   return shape;
}

/* 主几何段写的索引，按 poly 动态索引形状的写法在 CPU 上重放：每个图元先占
 * max_indices 个槽、全写重启值（poly_pad_index_gs 填的是本图元写过的索引之后的
 * 槽），没被剔除的图元再调一次 poly 自己的 _poly_write_strip
 * （src/poly/geometry.h），顶点号的起点是"(实例号 << 图元号位数 + 图元号) × 步长"
 * （src/poly/nir/poly_nir_lower_gs.c 的 calc_unrolled_index_id）。 */
static void
replay_rast_indices(const struct rast_index_shape *shape, uint32_t prims,
                    uint32_t prims_log2, uint32_t instances, const bool *drawn,
                    uint32_t *out)
{
   const uint32_t max_indices = shape->info.max_indices;
   const enum mesa_prim mode = shape->info.mode;
   const unsigned stride = panvk_polygon_mode_gs_vertex_stride(mode);

   for (uint32_t inst = 0; inst < instances; inst++) {
      for (uint32_t p = 0; p < prims; p++) {
         const uint32_t base = (inst * prims + p) * max_indices;

         for (uint32_t i = 0; i < max_indices; i++)
            out[base + i] = 0xffffffffu;

         if (drawn[p]) {
            _poly_write_strip(out, base, ((inst << prims_log2) + p) * stride,
                              shape->vertices_out, 0, 1,
                              mesa_vertices_per_prim(mode));
         }
      }
   }
}

/* 开发板失败的该次绘制（6 个顶点的三角形带、剔除背面，图元 2 被剔除）与对照的
 * 三角形列表（图元 0 被剔除）在两种做法下交给硬件的索引与绘制模式：
 * - 线段列表（对照做法）：每个图元 9 个槽，没被剔除的图元写 6 个顶点号（三条
 *   线段的端点）与 3 个重启值，带的索引数 36、列表 18；绘制模式
 *   MALI_DRAW_MODE_LINES。
 * - 线带（缺省做法）：重放的结果与开发板实测的索引逐字相同（带 24 个、列表
 *   12 个），绘制模式 MALI_DRAW_MODE_LINE_STRIP。这一项证明重放与主几何段的
 *   写法一致。
 * 另核两个实例的列表：实例 1 的顶点号从 (1 << 1) × 8 起。
 * 把线段列表的生成改回线带时，线段列表的各项失败。 */
static void
test_line_list_indices(void)
{
#define R 0xffffffffu
   static const bool strip_drawn[4] = {true, true, false, true};
   static const bool list_drawn[2] = {false, true};
   static const uint32_t want_strip[4 * 9] = {
      0,  1,  2,  3,  4,  5,  R, R, R, 8, 9, 10, 11, 12, 13, R, R, R,
      R,  R,  R,  R,  R,  R,  R, R, R, 24, 25, 26, 27, 28, 29, R, R, R,
   };
   static const uint32_t want_list[2 * 9] = {
      R, R, R, R, R, R, R, R, R, 8, 9, 10, 11, 12, 13, R, R, R,
   };
   static const uint32_t want_list_2inst[2 * 2 * 9] = {
      R, R, R, R,  R,  R,  R,  R,  R, 8, 9, 10, 11, 12, 13, R, R, R,
      R, R, R, R,  R,  R,  R,  R,  R, 24, 25, 26, 27, 28, 29, R, R, R,
   };
#undef R
   uint32_t got[2 * 4 * 9];

   const struct rast_index_shape list = lower_line_shape(false);

   CHECK(list.info.shape == POLY_GS_SHAPE_DYNAMIC_INDEXED &&
            list.info.mode == MESA_PRIM_LINES && list.info.max_indices == 9 &&
            list.vertices_out == 6,
         "line indices: line list shape %d, mode %u, %u slot(s), %u vertices",
         list.info.shape, (unsigned)list.info.mode, list.info.max_indices,
         list.vertices_out);
   CHECK(panvk_gs_rast_draw_mode(list.info.mode) == MALI_DRAW_MODE_LINES,
         "line indices: line list draw mode %u",
         (unsigned)panvk_gs_rast_draw_mode(list.info.mode));

   if (list.info.max_indices == 9) {
      replay_rast_indices(&list, 4, 2, 1, strip_drawn, got);
      CHECK(memcmp(got, want_strip, sizeof(want_strip)) == 0,
            "line indices: line list, strip draw: primitive 3 is %08x %08x "
            "%08x %08x %08x %08x %08x",
            got[27], got[28], got[29], got[30], got[31], got[32], got[33]);

      replay_rast_indices(&list, 2, 1, 1, list_drawn, got);
      CHECK(memcmp(got, want_list, sizeof(want_list)) == 0,
            "line indices: line list, list draw: primitive 1 is %08x %08x "
            "%08x %08x %08x %08x %08x",
            got[9], got[10], got[11], got[12], got[13], got[14], got[15]);

      replay_rast_indices(&list, 2, 1, 2, list_drawn, got);
      CHECK(memcmp(got, want_list_2inst, sizeof(want_list_2inst)) == 0,
            "line indices: line list, 2 instances: instance 1 primitive 1 is "
            "%08x %08x %08x %08x %08x %08x %08x",
            got[27], got[28], got[29], got[30], got[31], got[32], got[33]);
   }

   /* 缺省做法：重放与开发板实测（位置记录的 rast indices 行）相同。 */
   const struct rast_index_shape strip = lower_line_shape(true);

   CHECK(strip.info.mode == MESA_PRIM_LINE_STRIP &&
            strip.info.max_indices == 6 && strip.vertices_out == 4,
         "line indices: line strip mode %u, %u slot(s), %u vertices",
         (unsigned)strip.info.mode, strip.info.max_indices,
         strip.vertices_out);
   CHECK(panvk_gs_rast_draw_mode(strip.info.mode) == MALI_DRAW_MODE_LINE_STRIP,
         "line indices: line strip draw mode %u",
         (unsigned)panvk_gs_rast_draw_mode(strip.info.mode));

   if (strip.info.max_indices == 6) {
      replay_rast_indices(&strip, 4, 2, 1, strip_drawn, got);
      CHECK(memcmp(got, board_strip_indices, sizeof(board_strip_indices)) == 0,
            "line indices: line strip replay differs from the board (strip)");

      replay_rast_indices(&strip, 2, 1, 1, list_drawn, got);
      CHECK(memcmp(got, board_list_indices, sizeof(board_list_indices)) == 0,
            "line indices: line strip replay differs from the board (list)");
   }

   /* 点模式不改：3 个点，没有重启值。 */
   CHECK(panvk_gs_rast_draw_mode(panvk_polygon_mode_gs_output_prim(true, false)) ==
            MALI_DRAW_MODE_POINTS,
         "line indices: point mode draw mode");
}

/* ===================== 绘制转储 ===================== */

struct draw_lines {
   char text[24][640];
   unsigned count;
};

static void
collect_line(void *ctx, const char *line)
{
   struct draw_lines *l = ctx;

   if (l->count < ARRAY_SIZE(l->text))
      snprintf(l->text[l->count], sizeof(l->text[0]), "%s", line);
   l->count++;
}

static const char *
find_line(const struct draw_lines *l, const char *prefix)
{
   for (unsigned i = 0; i < MIN2(l->count, ARRAY_SIZE(l->text)); i++) {
      if (strncmp(l->text[i], prefix, strlen(prefix)) == 0)
         return l->text[i];
   }
   return NULL;
}

/* 按开发板带的该次绘制可知的取值拼一份转储：24 个索引、1 个实例、线带、图元
 * 重启开、帧缓冲 256×256、线宽 1、单采样。寄存器的其余字没有开发板实测值，地址
 * 写成能逐项认出的标签。 */
static void
fill_board_strip_dump(uint32_t *w, int32_t vertex_offset)
{
   memset(w, 0, PANVK_POLYGON_MODE_DRAW_WORDS * sizeof(uint32_t));

   w[MALI_IDVS_SR_INDEX_COUNT] = 24;
   w[MALI_IDVS_SR_INSTANCE_COUNT] = 1;
   w[MALI_IDVS_SR_VERTEX_OFFSET] = (uint32_t)vertex_offset;
   w[MALI_IDVS_SR_INDEX_BUFFER] = 0x12345640u;
   w[MALI_IDVS_SR_INDEX_BUFFER + 1] = 0x7fu;
   w[MALI_IDVS_SR_INDEX_BUFFER_SIZE] = 96;
   w[MALI_IDVS_SR_TILER_CTX] = 0xabcd0000u;
   w[MALI_IDVS_SR_TILER_CTX + 1] = 0x7fu;
   w[MALI_IDVS_SR_LOW_DEPTH_CLAMP] = 0;
   w[MALI_IDVS_SR_HIGH_DEPTH_CLAMP] = 0x3f800000u;
   w[MALI_IDVS_SR_PRIMITIVE_SIZE] = 0x3f800000u;

   struct mali_primitive_flags_packed pf;
   pan_pack(&pf, PRIMITIVE_FLAGS, cfg) {
      cfg.draw_mode = MALI_DRAW_MODE_LINE_STRIP;
      cfg.primitive_restart = true;
      cfg.position_fifo_format = MALI_FIFO_FORMAT_BASIC;
   }
   w[MALI_IDVS_SR_TILER_FLAGS] = pf.opaque[0];

   struct mali_dcd_flags_0_packed dcd0;
   pan_pack(&dcd0, DCD_FLAGS_0, cfg) {
      cfg.front_face_ccw = true;
   }
   w[MALI_IDVS_SR_DCD0] = dcd0.opaque[0];

   struct mali_dcd_flags_1_packed dcd1;
   pan_pack(&dcd1, DCD_FLAGS_1, cfg) {
      cfg.sample_mask = 0xffff;
      cfg.render_target_mask = 1;
   }
   w[MALI_IDVS_SR_DCD1] = dcd1.opaque[0];

   struct mali_scissor_packed sc;
   pan_pack(&sc, SCISSOR, cfg) {
      cfg.scissor_maximum_x = 255;
      cfg.scissor_maximum_y = 255;
   }
   w[MALI_IDVS_SR_SCISSOR_BOX] = sc.opaque[0];
   w[MALI_IDVS_SR_SCISSOR_BOX + 1] = sc.opaque[1];

   struct mali_tiler_context_packed tc;
   pan_pack(&tc, TILER_CONTEXT, cfg) {
      cfg.polygon_list = 0x7f00001000ull;
      cfg.hierarchy_mask = 0xffe;
      cfg.sample_pattern = MALI_SAMPLE_PATTERN_SINGLE_SAMPLED;
      cfg.first_provoking_vertex = true;
      cfg.fb_width = 256;
      cfg.fb_height = 256;
      cfg.heap = 0x7f00002000ull;
   }
   memcpy(w + PANVK_POLYGON_MODE_DRAW_TILER_OFFSET, &tc,
          PANVK_POLYGON_MODE_DRAW_TILER_WORDS * sizeof(uint32_t));
}

/* 转储的格式化：按字段解码的各行与原始字。另核命令流没有执行时只写一行原因，
 * 以及 genxml 枚举里"None"与越界的取值（寄存器还没有开发板实测值）。 */
static void
test_polygon_mode_draw_format(void)
{
   uint32_t w[PANVK_POLYGON_MODE_DRAW_WORDS];
   struct mali_primitive_flags_packed ov;

   pan_pack_nodefaults(&ov, PRIMITIVE_FLAGS, cfg) {
      cfg.index_type = MALI_INDEX_TYPE_UINT32;
   }

   fill_board_strip_dump(w, 0);

   struct panvk_polygon_mode_draw_dump dump = {
      .serial = 1,
      .words = w,
      .flags_override = ov.opaque[0],
      .viewport_scale = {128.0f, 128.0f, 1.0f},
      .viewport_offset = {128.0f, 128.0f, 0.0f},
      .variant = "none",
   };
   static struct draw_lines lines;

   lines.count = 0;
   panvk_v10_polygon_mode_draw_format(&dump, collect_line, &lines);

   /* variant、draw、primitive flags、dcd0、dcd1、raster、tiler context、pointers，
    * 再加寄存器 4 行（61 个字）与 tiler 描述符 1 行。 */
   CHECK(lines.count == 13, "draw format: %u line(s)", lines.count);

   static const struct {
      const char *prefix;
      const char *want;
   } fields[] = {
      {"panvk: polygon mode draw #1: variant",
       "variant none, flags override 00000300, driver viewport sysvals scale "
       "43000000 43000000 3f800000 (128 128 1) offset 43000000 43000000 "
       "00000000 (128 128 0)"},
      {"panvk: polygon mode draw #1: draw:",
       "index_count 24 instance_count 1 index_offset 0 vertex_offset 0 "
       "instance_offset 0 global_attribute_offset 0 index_buffer "
       "0x0000007f12345640 index_buffer_size 96"},
      {"panvk: polygon mode draw #1: primitive flags:",
       "(index_type UINT32) draw_mode Line strip index_type None"},
      {"panvk: polygon mode draw #1: primitive flags:", "primitive_restart 1"},
      {"panvk: polygon mode draw #1: dcd0:",
       "front_face_ccw 1 cull_front_face 0 cull_back_face 0 "
       "multisample_enable 0"},
      {"panvk: polygon mode draw #1: dcd1:",
       "sample_mask ffff render_target_mask 01"},
      {"panvk: polygon mode draw #1: raster:",
       "scissor_box min (0,0) max (255,255) low_depth_clamp 00000000 (0) "
       "high_depth_clamp 3f800000 (1) primitive_size 3f800000 (1)"},
      {"panvk: polygon mode draw #1: tiler context",
       "@0x0000007fabcd0000: polygon_list 0x0000007f00001000 hierarchy_mask "
       "ffe sample_pattern Single-sampled sample_test_disable 0 "
       "first_provoking_vertex 1 fb_width 256 fb_height 256 layer_count 1 "
       "layer_offset 0 heap 0x0000007f00002000"},
      {"panvk: polygon mode draw #1: idvs sr [32..47]:",
       " 00000000 00000018 00000001 00000000 00000000"},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(fields); i++) {
      const char *line = find_line(&lines, fields[i].prefix);

      CHECK(line != NULL && strstr(line, fields[i].want) != NULL,
            "draw format: line \"%s\" lacks \"%s\"",
            line ? line : "(missing)", fields[i].want);
   }

   /* 对照变体 shift_last 的顶点偏移按有符号数写。 */
   fill_board_strip_dump(w, -8);
   lines.count = 0;
   panvk_v10_polygon_mode_draw_format(&dump, collect_line, &lines);
   const char *draw = find_line(&lines, "panvk: polygon mode draw #1: draw:");
   CHECK(draw != NULL && strstr(draw, " vertex_offset -8 ") != NULL,
         "draw format: shift_last line is \"%s\"", draw ? draw : "(missing)");

   /* 没有开发板实测值的枚举：draw_mode 为 None 与越界值都按 genxml 的字样写。 */
   w[MALI_IDVS_SR_TILER_FLAGS] = 0xffu;
   lines.count = 0;
   panvk_v10_polygon_mode_draw_format(&dump, collect_line, &lines);
   const char *pf =
      find_line(&lines, "panvk: polygon mode draw #1: primitive flags:");
   CHECK(pf != NULL && strstr(pf, "draw_mode XXX: INVALID") != NULL,
         "draw format: out-of-range draw mode gives \"%s\"",
         pf ? pf : "(missing)");

   w[MALI_IDVS_SR_TILER_FLAGS] = 0;
   lines.count = 0;
   panvk_v10_polygon_mode_draw_format(&dump, collect_line, &lines);
   pf = find_line(&lines, "panvk: polygon mode draw #1: primitive flags:");
   CHECK(pf != NULL && strstr(pf, "draw_mode None index_type None") != NULL,
         "draw format: zero draw mode gives \"%s\"", pf ? pf : "(missing)");

   /* 命令流没有执行到存寄存器的指令：缓冲全 0，只写一行并说明原因。 */
   memset(w, 0, sizeof(w));
   lines.count = 0;
   panvk_v10_polygon_mode_draw_format(&dump, collect_line, &lines);
   CHECK(lines.count == 1 &&
            strstr(lines.text[0], "registers not captured (the command "
                                  "stream did not run this draw)") != NULL,
         "draw format: empty dump gives %u line(s), first \"%s\"", lines.count,
         lines.count ? lines.text[0] : "");
}

/* ===================== 选路的诊断行 ===================== */

/* 诊断行的原文与限次用的组合序号。第一项是开发板失败的该次绘制的状态
 * （开发板实测：三角形带、polygonMode LINE、provoking 顶点取第一个、没有细分、
 * 图元重启关），核整行原文；其余各项把每个字段的另一种取值各过一遍，核对应的
 * 字样与"线带按应用的顶点序输出"一项和生成器的分支一致。64 种组合的序号互不
 * 相同。 */
static void
test_route_diag(void)
{
   char line[512];

   const struct panvk_polygon_mode_diag board = {
      .topology = MESA_PRIM_TRIANGLE_STRIP,
   };
   const char *want_board =
      "panvk: polygon mode route: internal polygon mode GS bound, input from "
      "the vertex shader, topology TRIANGLE_STRIP (class triangles), "
      "polygonMode LINE, provoking vertex first, primitive restart off, odd "
      "strip triangles emitted in application vertex order: yes (topology and "
      "primitive id)";

   int len = panvk_polygon_mode_diag_format(line, sizeof(line), &board);

   CHECK(len == (int)strlen(want_board) && strcmp(line, want_board) == 0,
         "route diag: board draw line is \"%s\", want \"%s\"", line, want_board);

   static const struct {
      struct panvk_polygon_mode_diag diag;
      const char *want[2];
   } cases[] = {
      {{.topology = MESA_PRIM_TRIANGLES},
       {"topology TRIANGLE_LIST (class triangles)", "order: yes (topology"}},
      {{.topology = MESA_PRIM_TRIANGLE_FAN},
       {"topology TRIANGLE_FAN (class triangles)", "order: yes (topology"}},
      {{.topology = MESA_PRIM_PATCHES},
       {"topology mesa_prim 14", "polygonMode LINE"}},
      {{.topology = MESA_PRIM_TRIANGLE_STRIP, .point_mode = true},
       {"polygonMode POINT", "order: n/a (points"}},
      {{.topology = MESA_PRIM_TRIANGLE_STRIP, .provoking_last = true},
       {"provoking vertex last", "order: yes (topology"}},
      {{.topology = MESA_PRIM_TRIANGLES, .from_tes = true},
       {"input from the tess eval shader", "primitive restart off"}},
      {{.topology = MESA_PRIM_TRIANGLE_STRIP, .primitive_restart = true},
       {"primitive restart on", "indexed triangle strips: unroll swap flags"}},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      len = panvk_polygon_mode_diag_format(line, sizeof(line), &cases[i].diag);

      CHECK(len > 0 && len < (int)sizeof(line), "route diag: case %u length %d",
            i, len);

      for (unsigned k = 0; k < 2; k++) {
         CHECK(strstr(line, cases[i].want[k]) != NULL,
               "route diag: case %u line \"%s\" lacks \"%s\"", i, line,
               cases[i].want[k]);
      }
   }

   CHECK(panvk_polygon_mode_line_app_order(false) &&
            !panvk_polygon_mode_line_app_order(true),
         "route diag: line mode emits the application order, point mode does "
         "not reorder");

   static const enum mesa_prim topologies[] = {
      MESA_PRIM_TRIANGLES, MESA_PRIM_TRIANGLE_STRIP, MESA_PRIM_TRIANGLE_FAN,
      MESA_PRIM_PATCHES,
   };
   uint64_t seen = 0;

   for (unsigned t = 0; t < ARRAY_SIZE(topologies); t++) {
      for (unsigned bits = 0; bits < 16; bits++) {
         const struct panvk_polygon_mode_diag d = {
            .topology = topologies[t],
            .point_mode = (bits & 1) != 0,
            .provoking_last = (bits & 2) != 0,
            .from_tes = (bits & 4) != 0,
            .primitive_restart = (bits & 8) != 0,
         };
         const unsigned slot = panvk_polygon_mode_diag_slot(&d);

         CHECK(slot < PANVK_POLYGON_MODE_DIAG_SLOTS &&
                  !(seen & BITFIELD64_BIT(slot)),
               "route diag: slot %u of topology %u bits %u is out of range or "
               "used twice",
               slot, (unsigned)topologies[t], bits);
         seen |= BITFIELD64_BIT(slot);
      }
   }
}

/* 键的哈希与比较：相同键一致；模式、图元、输出位、距离个数任一不同都不等。 */
static void
test_key(void)
{
   struct panvk_polygon_mode_gs_key a, b;

   panvk_polygon_mode_gs_key_init(&a, MESA_PRIM_TRIANGLES,
                                  BITFIELD64_BIT(VARYING_SLOT_POS), no_io16, 2, 1,
                                  false);
   panvk_polygon_mode_gs_key_init(&b, MESA_PRIM_TRIANGLES,
                                  BITFIELD64_BIT(VARYING_SLOT_POS), no_io16, 2, 1,
                                  false);

   CHECK(panvk_polygon_mode_gs_key_hash(&a) == panvk_polygon_mode_gs_key_hash(&b),
         "key: hash differs for identical keys");
   CHECK(panvk_polygon_mode_gs_key_equal(&a, &b),
         "key: identical keys compare unequal");

   /* 每项只有一个字段与 a 不同。键经 panvk_polygon_mode_gs_key_init 建出（与驱动
    * 相同），填隙清零，比较的结果只取决于这一个字段。 */
   static const struct panvk_io16_slots pos_io16 = {
      BITFIELD64_BIT(VARYING_SLOT_POS), BITFIELD64_BIT(VARYING_SLOT_POS)};
   const struct {
      const char *what;
      enum mesa_prim prim;
      uint64_t outputs;
      struct panvk_io16_slots io16;
      uint8_t clip, cull;
      bool point_mode;
   } different[] = {
      /* POINT 模式 */
      {"mode", MESA_PRIM_TRIANGLES, BITFIELD64_BIT(VARYING_SLOT_POS), no_io16,
       2, 1, true},
      /* 带邻接的三角形 */
      {"prim", MESA_PRIM_TRIANGLES_ADJACENCY, BITFIELD64_BIT(VARYING_SLOT_POS),
       no_io16, 2, 1, false},
      /* 输出位多一个普通 varying */
      {"outputs", MESA_PRIM_TRIANGLES,
       BITFIELD64_BIT(VARYING_SLOT_POS) | BITFIELD64_BIT(VARYING_SLOT_VAR0),
       no_io16, 2, 1, false},
      /* 位置按 16 位浮点读写 */
      {"io16", MESA_PRIM_TRIANGLES, BITFIELD64_BIT(VARYING_SLOT_POS), pos_io16,
       2, 1, false},
      /* 裁剪距离个数不同 */
      {"clip count", MESA_PRIM_TRIANGLES, BITFIELD64_BIT(VARYING_SLOT_POS),
       no_io16, 3, 1, false},
      /* 剔除距离个数不同 */
      {"cull count", MESA_PRIM_TRIANGLES, BITFIELD64_BIT(VARYING_SLOT_POS),
       no_io16, 2, 2, false},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(different); i++) {
      struct panvk_polygon_mode_gs_key k;

      panvk_polygon_mode_gs_key_init(&k, different[i].prim, different[i].outputs,
                                     different[i].io16, different[i].clip,
                                     different[i].cull, different[i].point_mode);
      CHECK(!panvk_polygon_mode_gs_key_equal(&a, &k),
            "key: differs only in %s but compares equal", different[i].what);
   }
}

/* 多边形模式选路（panvk_polygon_mode_route）。细分一侧的输入取
 * 开发板 vkgeom 1.7 的各笔绘制（50-tess-arm64.txt）：
 *
 *   - 点模式三笔 tess-point-equal/frac-even/frac-odd 按填充画（48 列 48 行，want
 *     7/8/9 列）：管线是四边形域补丁列表、无应用几何段、无流输出，细分输出图元
 *     是三角形——正确的选路应取域着色器（TES）。
 *   - 绕向用例 tess-winding-lower-left 是 FILL：不进选路。
 *   - 等值线域（tess-xfb 一类）细分输出是线、点模式细分（TES 声明 point_mode）
 *     输出是点：多边形模式对它们不起作用，不进选路。
 * 无细分的普通三角形与选不了路的两类原因照旧；没有应用几何着色器时的邻接三角形
 * 取顶点着色器。流输出不是选路的输入：顶点或域着色器带流输出时内部多边形模式
 * 几何着色器的键带上流输出信息（test_vs_xfb），应用几何着色器带流输出时绑它的
 * 变体（test_app_gs_xfb）。选路不区分直接与间接绘制：
 * 细分接几何链同样由间接路径运行（间接细分的输出绘制参数是几何链的输入绘制命令）。
 */
static void
test_route(void)
{
   /* 开发板的点模式用例：quads 域、补丁列表、多边形模式 POINT，细分输出是三角形 */
   CHECK(panvk_polygon_mode_route(true, MESA_PRIM_TRIANGLES, true,
                                  PANVK_PM_APP_GS_NONE,
                                  false) == PANVK_PM_SOURCE_TES,
         "route: the board point-mode draw must take the TES");
   /* 绕向用例：FILL 不进选路 */
   CHECK(panvk_polygon_mode_route(false, MESA_PRIM_TRIANGLES, true,
                                  PANVK_PM_APP_GS_NONE,
                                  false) == PANVK_PM_SOURCE_NONE,
         "route: the board winding draw is FILL and must not route");
   /* 等值线域：细分输出是线，多边形模式不起作用 */
   CHECK(panvk_polygon_mode_route(true, MESA_PRIM_LINES, true,
                                  PANVK_PM_APP_GS_NONE,
                                  false) == PANVK_PM_SOURCE_NONE,
         "route: isoline tessellation must not route");
   /* 点模式细分（TES 声明 point_mode）：细分输出是点 */
   CHECK(panvk_polygon_mode_route(true, MESA_PRIM_POINTS, true,
                                  PANVK_PM_APP_GS_NONE,
                                  false) == PANVK_PM_SOURCE_NONE,
         "route: point-mode tessellation must not route");
   /* 应用几何段：线框与点、有无细分四种组合，输出三角形带且有变体时绑变体
    * （这四种都按填充画时会返回 SKIP_APP_GS）。prim 取几何链的输入图元：
    * 细分输出的三角形、没有细分时的三角形列表与点列表（应用几何着色器把点扩成
    * 三角形带时同样要换），都不影响结论。 */
   for (unsigned point = 0; point < 2; point++) {
      for (unsigned tess = 0; tess < 2; tess++) {
         static const enum mesa_prim inputs[] = {MESA_PRIM_TRIANGLES,
                                                 MESA_PRIM_POINTS};

         for (unsigned i = 0; i < ARRAY_SIZE(inputs); i++) {
            CHECK(panvk_polygon_mode_route(true, inputs[i], tess != 0,
                                           PANVK_PM_APP_GS_VARIANT,
                                  false) == PANVK_PM_SOURCE_APP_GS,
                  "route: %s mode, tess %u, input primitive %u with an "
                  "application geometry shader variant must bind the variant",
                  point ? "point" : "line", tess, (unsigned)inputs[i]);
         }
      }
   }
   /* 应用几何段输出点或线：多边形模式不起作用 */
   CHECK(panvk_polygon_mode_route(true, MESA_PRIM_TRIANGLES, false,
                                  PANVK_PM_APP_GS_NOT_TRIANGLES,
                                  false) == PANVK_PM_SOURCE_NONE,
         "route: an application geometry shader that emits lines or points "
         "must not route");
   /* 应用几何段没有变体（写多条流或换法并不进去） */
   CHECK(panvk_polygon_mode_route(true, MESA_PRIM_TRIANGLES, true,
                                  PANVK_PM_APP_GS_NO_VARIANT,
                                  false) == PANVK_PM_SOURCE_SKIP_APP_GS,
         "route: an application geometry shader without a variant must keep filling");
   /* 应用几何段的邻接输入不影响：光栅化的是它的输出 */
   CHECK(panvk_polygon_mode_route(true, MESA_PRIM_TRIANGLES_ADJACENCY, false,
                                  PANVK_PM_APP_GS_VARIANT,
                                  false) == PANVK_PM_SOURCE_APP_GS,
         "route: adjacency input to an application geometry shader must "
         "bind the variant");
   /* FILL 时应用几何段同样不进选路 */
   CHECK(panvk_polygon_mode_route(false, MESA_PRIM_TRIANGLES, false,
                                  PANVK_PM_APP_GS_VARIANT,
                                  false) == PANVK_PM_SOURCE_NONE,
         "route: FILL with an application geometry shader must not route");
   /* 多视图渲染通道 */
   CHECK(panvk_polygon_mode_route(true, MESA_PRIM_TRIANGLES, true,
                                  PANVK_PM_APP_GS_NONE,
                                  true) == PANVK_PM_SOURCE_SKIP_MULTIVIEW,
         "route: a multiview render pass must keep filling");
   /* 无细分的普通三角形仍取顶点着色器 */
   CHECK(panvk_polygon_mode_route(true, MESA_PRIM_TRIANGLES, false,
                                  PANVK_PM_APP_GS_NONE,
                                  false) == PANVK_PM_SOURCE_VS,
         "route: a plain triangle draw must take the VS");
   /* 无细分的线拓扑不进选路 */
   CHECK(panvk_polygon_mode_route(true, MESA_PRIM_LINES, false,
                                  PANVK_PM_APP_GS_NONE,
                                  false) == PANVK_PM_SOURCE_NONE,
         "route: a plain line draw must not route");
   /* 无细分的邻接三角形：调用方传分解后的图元（两种带邻接的三角形拓扑都是
    * MESA_PRIM_TRIANGLES_ADJACENCY），取顶点着色器 */
   CHECK(panvk_polygon_mode_route(true, MESA_PRIM_TRIANGLES_ADJACENCY, false,
                                  PANVK_PM_APP_GS_NONE,
                                  false) == PANVK_PM_SOURCE_VS,
         "route: triangles with adjacency must take the VS");
   /* 线邻接：多边形模式不起作用 */
   CHECK(panvk_polygon_mode_route(true, MESA_PRIM_LINES_ADJACENCY, false,
                                  PANVK_PM_APP_GS_NONE,
                                  false) == PANVK_PM_SOURCE_NONE,
         "route: lines with adjacency must not route");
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

/* 顶点着色器写 16 位向量的槽：多边形模式几何着色器按 16 位读、按 16 位写，rast 段
 * 再收窄回 16 位；其余槽按 32 位。掩码由 panvk_io16_slots_from_varyings 按顶点
 * 着色器硬件变体的 varying 输出表算出。两种内部几何着色器一律按 32 位搬时，写位宽 32。 */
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

   const uint64_t outputs = BITFIELD64_BIT(VARYING_SLOT_POS) |
                            BITFIELD64_BIT(VARYING_SLOT_VAR0) |
                            BITFIELD64_BIT(VARYING_SLOT_VAR1) |
                            BITFIELD64_BIT(VARYING_SLOT_VAR2);
   struct panvk_polygon_mode_gs_key key, other;

   panvk_polygon_mode_gs_key_init(&key, MESA_PRIM_TRIANGLES, outputs, io16, 0,
                                  0, false);
   panvk_polygon_mode_gs_key_init(&other, MESA_PRIM_TRIANGLES, outputs, no_io16,
                                  0, 0, false);

   CHECK(!panvk_polygon_mode_gs_key_equal(&key, &other),
         "polygon gs io16: keys with and without the 16-bit slots compare equal");
   CHECK(panvk_polygon_mode_gs_key_hash(&key) !=
            panvk_polygon_mode_gs_key_hash(&other),
         "polygon gs io16: keys with and without the 16-bit slots hash the same");

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "polygon gs io16");

   panvk_nir_polygon_mode_gs(&b, &key, &layout);

   check_slot_io(b.shader, VARYING_SLOT_VAR0, 16, 16, nir_type_float16,
                 "polygon gs io16");
   check_slot_io(b.shader, VARYING_SLOT_VAR1, 16, 16, nir_type_float16,
                 "polygon gs io16");
   check_slot_io(b.shader, VARYING_SLOT_VAR2, 32, 32, nir_type_uint32,
                 "polygon gs io16");
   check_slot_io(b.shader, VARYING_SLOT_POS, 32, 32, nir_type_uint32,
                 "polygon gs io16");

   /* 走驱动同序的降低：16 位的写被放宽成 32 位交给 poly，rast 段收窄回 16 位。 */
   struct panvk_gs_nir segs;

   CHECK(panvk_nir_lower_gs(b.shader, &segs),
         "polygon gs io16: panvk_nir_lower_gs failed");

   if (segs.rast != NULL) {
      check_slot_io(segs.rast, VARYING_SLOT_VAR0, 0, 16, nir_type_float16,
                    "polygon gs io16 rast");
      check_slot_io(segs.rast, VARYING_SLOT_VAR1, 0, 16, nir_type_float16,
                    "polygon gs io16 rast");
      check_slot_io(segs.rast, VARYING_SLOT_VAR2, 0, 32, nir_type_float32,
                    "polygon gs io16 rast");
   }

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(b.shader);
}

/* ===================== 命令流的改写、索引覆盖与候选修法 ===================== */

/* 重启值，与上面对照变体一节的写法相同。 */
#define RST 0xffffffffu

/* 开发板 STORE_MULTIPLE 的写法：掩码选出的寄存器依次写到从 offset 起的连续字上
 * （与开发板 keep 0,3 的结果相符，见 panvk_polygon_mode_store_runs 的注释）。
 * regs[j] 是数据元组第 j 个寄存器的值。 */
static void
model_store_multiple(uint32_t *mem, uint32_t offset, const uint32_t *regs,
                     uint32_t mask)
{
   unsigned k = 0;

   u_foreach_bit(j, mask)
      mem[offset + k++] = regs[j];
}

/* 照 csf/panvk_vX_cmd_draw.c 的 polygon_mode_variant_apply 在 CPU 上重放命令流：
 * 每组按 panvk_polygon_mode_variant_group 取值装进寄存器，存出时按
 * panvk_polygon_mode_store_runs 分段（by_runs 为真），或者整组一次、
 * 掩码带空位（by_runs 为假）。存出都按 model_store_multiple。 */
static void
replay_variant_cs(const struct panvk_polygon_mode_variant_args *args,
                  uint32_t *idx, bool by_runs)
{
   const uint32_t words = args->primitives * args->max_indices;
   uint32_t tmp[PANVK_POLYGON_MODE_VARIANT_MAX_WORDS];

   memcpy(tmp, idx, words * sizeof(uint32_t));

   for (uint32_t base = 0; base < words;
        base += PANVK_POLYGON_MODE_VARIANT_GROUP) {
      uint32_t values[PANVK_POLYGON_MODE_VARIANT_GROUP];
      uint32_t regs[PANVK_POLYGON_MODE_VARIANT_GROUP] = {0};
      const uint32_t mask = panvk_polygon_mode_variant_group(args, base, values);

      u_foreach_bit(j, mask) {
         regs[j] = panvk_polygon_mode_variant_copies(args->variant)
                      ? tmp[values[j]]
                      : values[j];
      }

      if (!by_runs) {
         if (mask)
            model_store_multiple(idx, base, regs, mask);
         continue;
      }

      struct panvk_polygon_mode_store_run runs[PANVK_POLYGON_MODE_VARIANT_GROUP];
      const unsigned n =
         panvk_polygon_mode_store_runs(mask, runs, ARRAY_SIZE(runs));

      for (unsigned r = 0; r < n; r++) {
         model_store_multiple(idx, base + runs[r].first, regs + runs[r].first,
                              BITFIELD_MASK(runs[r].count));
      }
   }
}

/* keep 的缺陷与修法：
 * - 按整组一次的写法（掩码带空位）重放开发板实测的带（4 个图元、每个 6 个
 *   槽），保留 {0,3} 得到的就是开发板 keep 0,3 的 rast indices：图元 0 全是重启
 *   值、图元 1 仍是 04～07。
 * - 按分段写，{0,3}、{0}、{3} 三种集合都只留集合里的图元；其余变体分段写与逐字
 *   改写的结果相同。 */
static void
test_variant_store_runs(void)
{
   static const struct {
      uint32_t mask;
      unsigned n;
      uint8_t first[3], count[3];
   } run_cases[] = {
      {0xfc0, 1, {6}, {6}},
      {0xfff, 1, {0}, {12}},
      {0x03f, 1, {0}, {6}},
      {0x02d, 3, {0, 2, 5}, {1, 2, 1}},
      {0x000, 0, {0}, {0}},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(run_cases); i++) {
      struct panvk_polygon_mode_store_run runs[12];
      const unsigned n =
         panvk_polygon_mode_store_runs(run_cases[i].mask, runs, 12);
      bool ok = n == run_cases[i].n;

      for (unsigned r = 0; ok && r < n; r++)
         ok = runs[r].first == run_cases[i].first[r] &&
              runs[r].count == run_cases[i].count[r];
      CHECK(ok, "store runs: mask %03x gives %u run(s)", run_cases[i].mask, n);
   }

   /* 开发板实测（keep 0,3 的 rast indices）。 */
   static const uint32_t board_keep03[4 * 6] = {
      RST, RST, RST, RST, RST, RST, 0x4, 0x5, 0x6, 0x7, RST, RST,
      RST, RST, RST, RST, RST, RST, 0xc, 0xd, 0xe, 0xf, RST, RST,
   };
   struct panvk_polygon_mode_variant_args args = {
      .variant = PANVK_POLYGON_MODE_VARIANT_KEEP_SET,
      .keep_mask = 0x9,
      .primitives = 4,
      .max_indices = 6,
   };
   uint32_t idx[4 * 6];

   memcpy(idx, board_strip_indices, sizeof(board_strip_indices));
   replay_variant_cs(&args, idx, false);
   CHECK(memcmp(idx, board_keep03, sizeof(board_keep03)) == 0,
         "keep 0,3 with a gapped mask: %08x %08x | %08x %08x does not match "
         "the board",
         idx[0], idx[3], idx[6], idx[9]);

   static const uint32_t keep_sets[3] = {0x9, 0x1, 0x8};

   for (unsigned k = 0; k < ARRAY_SIZE(keep_sets); k++) {
      args.keep_mask = keep_sets[k];
      memcpy(idx, board_strip_indices, sizeof(board_strip_indices));
      replay_variant_cs(&args, idx, true);
      for (unsigned w = 0; w < 24; w++) {
         const bool kept = keep_sets[k] & BITFIELD_BIT(w / 6);

         CHECK(idx[w] == (kept ? board_strip_indices[w] : RST),
               "keep %08x by runs: strip word %u is %08x", keep_sets[k], w,
               idx[w]);
      }
   }

   /* 其余变体：分段写与逐字改写（apply_variant_mask）相同。 */
   static const enum panvk_polygon_mode_variant others[] = {
      PANVK_POLYGON_MODE_VARIANT_KEEP_LAST,
      PANVK_POLYGON_MODE_VARIANT_SHIFT_LAST,
      PANVK_POLYGON_MODE_VARIANT_LAST_FIRST,
      PANVK_POLYGON_MODE_VARIANT_FAR_EDGE,
   };
   uint32_t want[4 * 6];

   for (unsigned i = 0; i < ARRAY_SIZE(others); i++) {
      args.variant = others[i];
      args.keep_mask = 0;
      memcpy(idx, board_strip_indices, sizeof(board_strip_indices));
      memcpy(want, board_strip_indices, sizeof(board_strip_indices));
      replay_variant_cs(&args, idx, true);
      apply_variant(others[i], want, 4, 6);
      CHECK(memcmp(idx, want, sizeof(want)) == 0,
            "variant %s by runs differs from the word-by-word rewrite",
            panvk_polygon_mode_variant_name(others[i]));
   }
}

/* 索引覆盖：上板判据的五组值（取自开发板实测的带：图元 0 是 00～03 即 v0 v1 v2 v0，
 * 图元 1 是 04～07，图元 3 是 0c～0f 即 v3 v4 v5 v3；0d 是 v4，00 是 v0）。每组按
 * 环境变量的写法解析、核能用、按命令流重放，结果是给出的值后接重启值。 */
static void
test_indices_override(void)
{
   static const struct {
      const char *env;
      unsigned count;
      uint32_t head[10];
   } sets[] = {
      /* 槽 0 与槽 3，槽 0 在前 */
      {"00000000,00000001,00000002,00000003,ffffffff,ffffffff,0000000c,"
       "0000000d,0000000e,0000000f",
       10, {0x0, 0x1, 0x2, 0x3, RST, RST, 0xc, 0xd, 0xe, 0xf}},
      /* 槽 3 在前，再画槽 1 */
      {"0000000c,0000000d,0000000e,0000000f,ffffffff,ffffffff,00000004,"
       "00000005,00000006,00000007",
       10, {0xc, 0xd, 0xe, 0xf, RST, RST, 0x4, 0x5, 0x6, 0x7}},
      /* 槽 3 之前一条两个端点都是 v4 的退化线 */
      {"0000000d,0000000d,ffffffff,0000000c,0000000d,0000000e,0000000f",
       7, {0xd, 0xd, RST, 0xc, 0xd, 0xe, 0xf}},
      /* 槽 3 之前一条两个端点都是 v0 的远处的退化线 */
      {"00000000,00000000,ffffffff,0000000c,0000000d,0000000e,0000000f",
       7, {0x0, 0x0, RST, 0xc, 0xd, 0xe, 0xf}},
      /* 槽 3 画两遍 */
      {"0000000c,0000000d,0000000e,0000000f,ffffffff,0000000c,0000000d,"
       "0000000e,0000000f",
       9, {0xc, 0xd, 0xe, 0xf, RST, 0xc, 0xd, 0xe, 0xf}},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(sets); i++) {
      uint32_t values[PANVK_POLYGON_MODE_VARIANT_MAX_WORDS];
      uint32_t count = 0;
      const char *why = panvk_polygon_mode_indices_parse(
         sets[i].env, values, ARRAY_SIZE(values), &count);

      CHECK(why == NULL && count == sets[i].count &&
               memcmp(values, sets[i].head, count * sizeof(uint32_t)) == 0,
            "indices set %u: parse gives %u value(s), %s", i, count,
            why ? why : "(no reason)");

      why = panvk_polygon_mode_indices_reject(values, count,
                                              MESA_PRIM_LINE_STRIP, 4, 6);
      CHECK(why == NULL, "indices set %u is rejected: %s", i,
            why ? why : "(none)");

      const struct panvk_polygon_mode_variant_args args = {
         .variant = PANVK_POLYGON_MODE_VARIANT_INDICES,
         .indices = values,
         .index_count = count,
         .primitives = 4,
         .max_indices = 6,
      };
      uint32_t idx[4 * 6];

      memcpy(idx, board_strip_indices, sizeof(idx));
      replay_variant_cs(&args, idx, true);
      for (unsigned w = 0; w < 24; w++) {
         CHECK(idx[w] == (w < count ? sets[i].head[w] : RST),
               "indices set %u: word %u is %08x", i, w, idx[w]);
      }
   }

   /* 写法：大小写都认、空格也能分开；不合法的写法各有原因、个数写 0。 */
   uint32_t values[PANVK_POLYGON_MODE_VARIANT_MAX_WORDS];
   uint32_t count = 0;

   CHECK(panvk_polygon_mode_indices_parse("C, d ffffffff", values, 96,
                                          &count) == NULL &&
            count == 3 && values[0] == 0xc && values[1] == 0xd &&
            values[2] == RST,
         "indices parse: \"C, d ffffffff\" gives %u value(s)", count);

   static const char *const bad[] = {"", ",", "0x0c", "g", "123456789", "-1"};
   for (unsigned i = 0; i < ARRAY_SIZE(bad); i++) {
      count = 7;
      CHECK(panvk_polygon_mode_indices_parse(bad[i], values, 96, &count) !=
                  NULL &&
               count == 0,
            "indices parse: \"%s\" is accepted", bad[i]);
   }
   count = 7;
   CHECK(panvk_polygon_mode_indices_parse(NULL, values, 96, &count) != NULL &&
            count == 0,
         "indices parse: an unset variable is accepted");

   char many[97 * 2];
   for (unsigned i = 0; i < 97; i++) {
      many[2 * i] = '0';
      many[2 * i + 1] = ',';
   }
   many[sizeof(many) - 1] = '\0';
   count = 7;
   CHECK(panvk_polygon_mode_indices_parse(many, values, 96, &count) != NULL &&
            count == 0,
         "indices parse: 97 values are accepted");

   /* 值的范围：带的 4 个图元在线带下有顶点号 00～0f，线段列表下有 00～1f。 */
   static const uint32_t over[1] = {0x10};
   static const uint32_t list_ok[1] = {0x1f};
   uint32_t too_many[25];

   for (unsigned i = 0; i < ARRAY_SIZE(too_many); i++)
      too_many[i] = RST;
   CHECK(panvk_polygon_mode_indices_reject(over, 1, MESA_PRIM_LINE_STRIP, 4,
                                           6) != NULL &&
            panvk_polygon_mode_indices_reject(list_ok, 1, MESA_PRIM_LINES, 4,
                                              9) == NULL &&
            panvk_polygon_mode_indices_reject(too_many, 25,
                                              MESA_PRIM_LINE_STRIP, 4,
                                              6) != NULL &&
            panvk_polygon_mode_indices_reject(too_many, 24,
                                              MESA_PRIM_LINE_STRIP, 4,
                                              6) == NULL,
         "indices reject: value range or count");

   /* 生效行的说明：写出改写后的全部槽。 */
   static const uint32_t two[2] = {0xd, 0xd};
   char buf[256];
   const char *want = "indices (8 slots: 0000000d 0000000d ffffffff ffffffff "
                      "ffffffff ffffffff ffffffff ffffffff)";
   const int len =
      panvk_polygon_mode_indices_describe(buf, sizeof(buf), two, 2, 8);

   CHECK(len == (int)strlen(want) && strcmp(buf, want) == 0,
         "indices describe: \"%s\"", buf);
   CHECK(strcmp(panvk_polygon_mode_variant_name(
                   PANVK_POLYGON_MODE_VARIANT_INDICES),
                "indices") == 0,
         "indices name");
   CHECK(panvk_polygon_mode_variant_reject(PANVK_POLYGON_MODE_VARIANT_INDICES,
                                           MESA_PRIM_LINE_STRIP, 0, 1, 4, 6,
                                           true) == NULL &&
            panvk_polygon_mode_variant_reject(
               PANVK_POLYGON_MODE_VARIANT_INDICES, MESA_PRIM_POINTS, 0, 1, 4,
               3, true) != NULL,
         "indices: draw conditions");
}

/* 候选修法的开关：
 * - 分次绘制：开发板实测的带（索引数 24、每个图元 6 个槽、实例数 1）拆成 4 次，
 *   列表（索引数 12）拆成 2 次；不能拆的情形各有原因。
 * - 图元屏障：只在线模式的多边形模式绘制上、开关打开时改，其余取值不变。位置
 *   FIFO 格式由 test_position_fifo_format 核。 */
static void
test_candidate_fixes(void)
{
   const char *why = NULL;

   CHECK(panvk_polygon_mode_split_count(false, true, false, false, 1, 24, 6,
                                        &why) == 4 &&
            why == NULL,
         "split: the board strip draw is not split into 4");
   CHECK(panvk_polygon_mode_split_count(false, true, false, false, 1, 12, 6,
                                        &why) == 2 &&
            why == NULL,
         "split: the board list draw is not split into 2");

   static const struct {
      bool point, dyn_indexed, gpu, multi_td;
      uint32_t instances, count, max;
   } bad[] = {
      {true, true, false, false, 1, 9, 3},
      {false, false, false, false, 1, 24, 6},
      {false, true, true, false, 1, 24, 6},
      {false, true, false, true, 1, 24, 6},
      {false, true, false, false, 2, 24, 6},
      {false, true, false, false, 1, 25, 6},
      {false, true, false, false, 1, 0, 6},
      {false, true, false, false, 1, 24, 0},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(bad); i++) {
      why = NULL;
      CHECK(panvk_polygon_mode_split_count(bad[i].point, bad[i].dyn_indexed,
                                           bad[i].gpu, bad[i].multi_td,
                                           bad[i].instances, bad[i].count,
                                           bad[i].max, &why) == 0 &&
               why != NULL,
            "split case %u: split without a reason", i);
   }

   CHECK(panvk_polygon_mode_hw_primitive_barrier(true, true) &&
            !panvk_polygon_mode_hw_primitive_barrier(true, false) &&
            !panvk_polygon_mode_hw_primitive_barrier(false, true),
         "primitive barrier gate");
}

/* 按开发板转储里线模式该次绘制的其余位（线带、两个深度剔除位、secondary shader、
 * 图元重启）打包 PRIMITIVE_FLAGS，位置 FIFO 格式按 panvk_polygon_mode_extended_fifo
 * 的结果取，与绘制路径 set_tiler_idvs_flags 的写法相同。 */
static uint32_t
board_line_primitive_flags(bool extended_fifo)
{
   struct mali_primitive_flags_packed pf;
   pan_pack(&pf, PRIMITIVE_FLAGS, cfg) {
      cfg.draw_mode = MALI_DRAW_MODE_LINE_STRIP;
      cfg.low_depth_cull = cfg.high_depth_cull = true;
      cfg.secondary_shader = true;
      cfg.primitive_restart = true;
      cfg.position_fifo_format =
         extended_fifo ? MALI_FIFO_FORMAT_EXTENDED : MALI_FIFO_FORMAT_BASIC;
   }
   return pf.opaque[0];
}

/* 位置 FIFO 格式：
 * - 线模式的多边形模式绘制缺省写 Extended；PANVK_DEBUG 含 polygon_mode_fifo_basic
 *   时写 Basic。打包出的寄存器与开发板实测相同：Basic 004f0004（转储
 *   position_fifo_format 1），Extended 008f0004（转储 position_fifo_format 2）。
 * - 三角形（没绑多边形模式几何着色器）、点模式与应用直接画的线和点不论开关都与
 *   上游相同：着色器不要扩展格式时写 Basic，要时（点模式写点大小，写层号或图元
 *   号）写 Extended。 */
static void
test_position_fifo_format(void)
{
   CHECK(panvk_polygon_mode_extended_fifo(false, true, false),
         "fifo: line polygon mode draw does not default to Extended");
   CHECK(!panvk_polygon_mode_extended_fifo(false, true, true),
         "fifo: polygon_mode_fifo_basic does not restore Basic");
   CHECK(panvk_polygon_mode_extended_fifo(true, true, true),
         "fifo: fallback drops the Extended format a shader needs");

   /* 不是线模式的多边形模式绘制：两种开关取值都与上游相同。 */
   for (unsigned basic = 0; basic < 2; basic++) {
      CHECK(!panvk_polygon_mode_extended_fifo(false, false, basic),
            "fifo: non-line draw without extended outputs gets Extended "
            "(fifo_basic %u)", basic);
      CHECK(panvk_polygon_mode_extended_fifo(true, false, basic),
            "fifo: non-line draw with extended outputs gets Basic "
            "(fifo_basic %u)", basic);
   }

   uint32_t def = board_line_primitive_flags(
      panvk_polygon_mode_extended_fifo(false, true, false));
   uint32_t fallback = board_line_primitive_flags(
      panvk_polygon_mode_extended_fifo(false, true, true));
   CHECK(def == 0x008f0004u, "fifo: default line flags %08x, board 008f0004",
         def);
   CHECK(fallback == 0x004f0004u,
         "fifo: fallback line flags %08x, board 004f0004", fallback);

   struct mali_primitive_flags_packed packed = {.opaque = {def}};
   pan_unpack(&packed, PRIMITIVE_FLAGS, unpacked);
   CHECK((unsigned)unpacked.position_fifo_format == 2,
         "fifo: default line flags decode to format %u, board 2",
         (unsigned)unpacked.position_fifo_format);
}

#undef RST

/* ===================== 应用几何着色器的多边形模式变体 ===================== */

/* 几个纯函数：要不要编变体、条带三角形的绕向次序、变体的最多输出顶点数。 */
static void
test_app_gs_pure(void)
{
   /* 要不要编：只有打开 fillModeNonSolid、多边形模式可能非 FILL、输出三角形带、
    * 只写 0 号流（或一个顶点都不发）时才编；带流输出的同样编（流输出捕获换法
    * 之前的三角形）。 */
   CHECK(panvk_polygon_mode_app_gs_variants_needed(false, true, true,
                                                   MESA_PRIM_TRIANGLE_STRIP, 1),
         "variants: a triangle strip geometry shader must get variants");
   CHECK(panvk_polygon_mode_app_gs_variants_needed(false, true, true,
                                                   MESA_PRIM_TRIANGLE_STRIP, 0),
         "variants: a geometry shader that emits nothing still gets variants");
   CHECK(!panvk_polygon_mode_app_gs_variants_needed(false, false, true,
                                                    MESA_PRIM_TRIANGLE_STRIP, 1),
         "variants: fillModeNonSolid off must not build variants");
   CHECK(!panvk_polygon_mode_app_gs_variants_needed(false, true, false,
                                                    MESA_PRIM_TRIANGLE_STRIP, 1),
         "variants: a known FILL pipeline must not build variants");
   CHECK(!panvk_polygon_mode_app_gs_variants_needed(false, true, true,
                                                    MESA_PRIM_LINE_STRIP, 1),
         "variants: a line strip geometry shader must not build variants");
   CHECK(!panvk_polygon_mode_app_gs_variants_needed(false, true, true,
                                                    MESA_PRIM_POINTS, 1),
         "variants: a point geometry shader must not build variants");
   CHECK(!panvk_polygon_mode_app_gs_variants_needed(false, true, true,
                                                    MESA_PRIM_TRIANGLE_STRIP, 3),
         "variants: two vertex streams must not build variants");
   CHECK(!panvk_polygon_mode_app_gs_variants_needed(true, true, true,
                                                    MESA_PRIM_TRIANGLE_STRIP, 1),
         "variants: an internal passthrough geometry shader must not build "
         "variants");

   /* 绕向次序：偶数号三角形不变；奇数号三角形 (前一个, 前前一个, 当前)。 */
   static const unsigned want_even[3] = {0, 1, 2};
   static const unsigned want_odd[3] = {1, 0, 2};

   for (unsigned k = 0; k < 3; k++) {
      for (unsigned tri = 0; tri < 4; tri++) {
         const unsigned want = (tri & 1) ? want_odd[k] : want_even[k];

         CHECK(panvk_polygon_mode_strip_winding_vertex(tri, k) == want,
               "winding: triangle %u vertex %u is %u, want %u", tri, k,
               panvk_polygon_mode_strip_winding_vertex(tri, k), want);
      }
   }

   /* 最多输出顶点数：7 个顶点的条带 5 个三角形；不足 3 个按 1 个留位。 */
   CHECK(panvk_polygon_mode_app_gs_vertices_out(7, MESA_PRIM_LINE_STRIP) == 20,
         "vertices out: 7 -> line strip %u, want 20",
         panvk_polygon_mode_app_gs_vertices_out(7, MESA_PRIM_LINE_STRIP));
   CHECK(panvk_polygon_mode_app_gs_vertices_out(7, MESA_PRIM_POINTS) == 15,
         "vertices out: 7 -> points %u, want 15",
         panvk_polygon_mode_app_gs_vertices_out(7, MESA_PRIM_POINTS));
   CHECK(panvk_polygon_mode_app_gs_vertices_out(7, MESA_PRIM_LINES) == 30,
         "vertices out: 7 -> line list %u, want 30",
         panvk_polygon_mode_app_gs_vertices_out(7, MESA_PRIM_LINES));
   CHECK(panvk_polygon_mode_app_gs_vertices_out(2, MESA_PRIM_LINE_STRIP) == 4,
         "vertices out: 2 -> line strip %u, want 4",
         panvk_polygon_mode_app_gs_vertices_out(2, MESA_PRIM_LINE_STRIP));

   /* 每条换出条带的顶点数：线带 4（每个三角形 4 个索引加 1 个重启），线段列表与点
    * 按 poly 的缺省。 */
   CHECK(panvk_polygon_mode_app_gs_strip_vertices(MESA_PRIM_LINE_STRIP) == 4 &&
            panvk_polygon_mode_app_gs_strip_vertices(MESA_PRIM_LINES) == 0 &&
            panvk_polygon_mode_app_gs_strip_vertices(MESA_PRIM_POINTS) == 0,
         "strip vertices: line strip %u, line list %u, points %u, want 4 0 0",
         panvk_polygon_mode_app_gs_strip_vertices(MESA_PRIM_LINE_STRIP),
         panvk_polygon_mode_app_gs_strip_vertices(MESA_PRIM_LINES),
         panvk_polygon_mode_app_gs_strip_vertices(MESA_PRIM_POINTS));

   /* 剔除距离按三角形判：某个距离在三个顶点上都小于 0 才剔除。inside 的第 i 位是
    * 第 i 个距离不小于 0。 */
   static const struct {
      uint8_t inside[3];
      unsigned count;
      bool culled;
   } cull_cases[] = {
      {{0x0, 0x0, 0x0}, 0, false},    /* 没有剔除距离 */
      {{0x0, 0x0, 0x0}, 1, true},     /* 一个距离，三个顶点都在外 */
      {{0x0, 0x0, 0x1}, 1, false},    /* 两个端点在外、第三个顶点在内：不剔除 */
      {{0x1, 0x2, 0x1}, 2, false},    /* 两个距离各有顶点在内 */
      {{0x1, 0x1, 0x1}, 2, true},     /* 第 2 个距离三个顶点都在外 */
      {{0x7f, 0x7f, 0x7f}, 8, true},  /* 第 8 个距离三个顶点都在外 */
      {{0xff, 0x00, 0x00}, 8, false}, /* 8 个距离都有一个顶点在内 */
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cull_cases); i++) {
      const bool got = panvk_polygon_mode_tri_cull_distance_culled(
         cull_cases[i].inside, cull_cases[i].count);

      CHECK(got == cull_cases[i].culled,
            "cull distance case %u: inside 0x%x 0x%x 0x%x, count %u: culled %d, "
            "want %d",
            i, cull_cases[i].inside[0], cull_cases[i].inside[1],
            cull_cases[i].inside[2], cull_cases[i].count, (int)got,
            (int)cull_cases[i].culled);
   }
}

/* 换法之后光栅化段的索引放不放得下 32 位（panvk_gs_direct_draw_rast_fits）。期望值
 * 由 Python 按 poly 的算式算出：
 *   每实例图元数 P = 2^27 + 1（三角形列表 3P = 402653187 个顶点），实例数 3，
 *   primitives_log2 = 28；
 *   应用几何着色器输出 4 个顶点的三角形带：索引值跨度 4、每图元 5 个索引槽，
 *     索引数 5 × P × 3 = 2013265935，索引值上界 ((3 - 1) × 2^28 + P) × 4 =
 *     2684354564，都放得下；
 *   它的线模式变体输出 (4 - 2) × 4 = 8 个顶点：跨度 8、每图元 8 + 8 / 4 = 10 个
 *     索引槽，索引数 4026531870 放得下，索引值上界 5368709128 放不下，按填充画；
 *   同一个变体、实例数 1：索引数 1342177290，索引值上界 1073741832，放得下；
 *   每图元 40 个索引槽时索引数 16106127480 先放不下；
 *   静态形状不判索引值；顶点数超过 INT32_MAX 的绘制留给 fill_direct_params。 */
static void
test_app_gs_index_range(void)
{
   const uint32_t prims = (1u << 27) + 1;
   const uint32_t vertices = 3 * prims;
   uint64_t value;
   enum panvk_gs_direct_status st;

   st = panvk_gs_direct_draw_rast_fits(POLY_GS_SHAPE_DYNAMIC_INDEXED, 5, 4,
                                       MESA_PRIM_TRIANGLES, vertices, 0, 3,
                                       &value);
   CHECK(st == PANVK_GS_DIRECT_OK,
         "index range: filled draw status %d value %" PRIu64 ", want ok",
         (int)st, value);

   st = panvk_gs_direct_draw_rast_fits(POLY_GS_SHAPE_DYNAMIC_INDEXED, 10, 8,
                                       MESA_PRIM_TRIANGLES, vertices, 0, 3,
                                       &value);
   CHECK(st == PANVK_GS_DIRECT_INDEX_VALUE && value == 5368709128ull,
         "index range: line variant status %d value %" PRIu64
         ", want index value 5368709128",
         (int)st, value);
   CHECK(panvk_gs_rast_vertices64(POLY_GS_SHAPE_DYNAMIC_INDEXED, 10, prims, 3) ==
            4026531870ull,
         "index range: line variant index count %" PRIu64 ", want 4026531870",
         panvk_gs_rast_vertices64(POLY_GS_SHAPE_DYNAMIC_INDEXED, 10, prims, 3));

   st = panvk_gs_direct_draw_rast_fits(POLY_GS_SHAPE_DYNAMIC_INDEXED, 10, 8,
                                       MESA_PRIM_TRIANGLES, vertices, 0, 1,
                                       &value);
   CHECK(st == PANVK_GS_DIRECT_OK,
         "index range: one instance status %d value %" PRIu64 ", want ok",
         (int)st, value);
   CHECK(panvk_gs_index_value_end64(POLY_GS_SHAPE_DYNAMIC_INDEXED, 8, prims, 1) ==
            1073741832ull,
         "index range: one instance index value end %" PRIu64
         ", want 1073741832",
         panvk_gs_index_value_end64(POLY_GS_SHAPE_DYNAMIC_INDEXED, 8, prims, 1));

   st = panvk_gs_direct_draw_rast_fits(POLY_GS_SHAPE_DYNAMIC_INDEXED, 40, 8,
                                       MESA_PRIM_TRIANGLES, vertices, 0, 3,
                                       &value);
   CHECK(st == PANVK_GS_DIRECT_RAST_VERTICES && value == 16106127480ull,
         "index range: index count status %d value %" PRIu64
         ", want index count 16106127480",
         (int)st, value);

   st = panvk_gs_direct_draw_rast_fits(POLY_GS_SHAPE_STATIC_INDEXED, 10, 0,
                                       MESA_PRIM_TRIANGLES, vertices, 0, 3,
                                       &value);
   CHECK(st == PANVK_GS_DIRECT_OK,
         "index range: static shape status %d, want ok", (int)st);

   st = panvk_gs_direct_draw_rast_fits(POLY_GS_SHAPE_DYNAMIC_INDEXED, 10, 8,
                                       MESA_PRIM_TRIANGLES, 0x80000000u, 0, 3,
                                       &value);
   CHECK(st == PANVK_GS_DIRECT_OK,
         "index range: oversized vertex count status %d, want ok", (int)st);

   /* 未细分的 3 控制点补丁：图元数按顶点数 / 3 算（与 fill_direct_params 相同），
    * 同样 3P 个顶点得 P 个补丁，线模式变体的索引值上界与三角形列表相同。按填充
    * 落进 u_decomposed_prims_for_vertices 的缺省分支，图元数为 0（少估）并打印
    * "Invalid decomposition primitive!"。 */
   st = panvk_gs_direct_draw_rast_fits(POLY_GS_SHAPE_DYNAMIC_INDEXED, 10, 8,
                                       MESA_PRIM_PATCHES, vertices, 3, 3,
                                       &value);
   CHECK(st == PANVK_GS_DIRECT_INDEX_VALUE && value == 5368709128ull,
         "index range: 3-point patch status %d value %" PRIu64
         ", want index value 5368709128",
         (int)st, value);
   CHECK(poly_decomposed_prims_for_vertices_with_tess(MESA_PRIM_PATCHES,
                                                      (int)vertices, 3) == prims,
         "index range: 3-point patches per instance %u, want %u",
         poly_decomposed_prims_for_vertices_with_tess(MESA_PRIM_PATCHES,
                                                      (int)vertices, 3),
         prims);

   /* fill_direct_params 用同一个判断：线模式变体那一笔丢弃并报索引值。 */
   const struct panvk_gs_direct_draw in = {
      .input_prim = MESA_PRIM_TRIANGLES,
      .shape = POLY_GS_SHAPE_DYNAMIC_INDEXED,
      .max_indices = 10,
      .index_value_stride = 8,
      .vertex_count = vertices,
      .instance_count = 3,
   };
   struct panvk_gs_direct_params params;

   CHECK(!panvk_gs_fill_direct_params(&params, &in) &&
            params.status == PANVK_GS_DIRECT_INDEX_VALUE &&
            params.fail_value == 5368709128ull,
         "index range: fill_direct_params status %d value %" PRIu64
         ", want index value 5368709128",
         (int)params.status, params.fail_value);
}

/* 用例的应用几何着色器：输入三角形、输出三角形带，不读输入，发两条条带：
 * 条带 A 4 个顶点 (0,0) (0,1) (1,0) (1,1)，两个三角形都是屏幕上的逆时针（偶数号
 * 三角形按 v0 v1 v2，奇数号按 v2 v1 v3 算绕向）；结束条带；条带 B 3 个顶点
 * (0,0) (1,0) (0,1)，屏幕上的顺时针；结束条带。位置 w 为 1，视口缩放的替身是
 * (1, 1)，朝向算式与 test_facing_formula 的相同。每个顶点在 VAR0 的 x 里写自己
 * 的序号（A 是 0～3，B 是 4～6），换出的顶点按它认是哪个原顶点。 */
static const float app_gs_vertices[7][2] = {
   {0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 0.0f}, {1.0f, 1.0f},
   {0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, 1.0f},
};

/* inside 不为 NULL 时，每个顶点另在剔除插值量槽 0 的分量 0 写 inside[v]（1.0 或
 * 0.0，模拟 panvk_nir_lower_vs_cull_distances 写的一个剔除距离）；mixed 为真时在
 * VAR1 的分量 0 写浮点、分量 1 写整数（两条类型不同的 store_output）。 */
static nir_shader *
build_app_gs_ex(bool write_position, const float *inside, bool mixed)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "application gs");
   nir_shader *s = b.shader;

   s->info.stage = MESA_SHADER_GEOMETRY;
   s->info.gs.input_primitive = MESA_PRIM_TRIANGLES;
   s->info.gs.output_primitive = MESA_PRIM_TRIANGLE_STRIP;
   s->info.gs.vertices_in = 3;
   s->info.gs.vertices_out = 7;
   s->info.gs.invocations = 1;
   s->info.gs.active_stream_mask = 1;
   s->info.outputs_written =
      VARYING_BIT_VAR(0) | (write_position ? VARYING_BIT_POS : 0) |
      (inside != NULL ? BITFIELD64_BIT(PANVK_CULL_INSIDE_SLOT0) : 0) |
      (mixed ? VARYING_BIT_VAR(1) : 0);

   nir_def *zero = nir_imm_int(&b, 0);

   for (unsigned v = 0; v < ARRAY_SIZE(app_gs_vertices); v++) {
      if (write_position) {
         /* 位置按一条 vec4 写（写掩码 0xf），走换法的多分量一支。 */
         nir_store_output(&b,
                          nir_imm_vec4(&b, app_gs_vertices[v][0],
                                       app_gs_vertices[v][1], 0.5f, 1.0f),
                          zero, .io_semantics.location = VARYING_SLOT_POS,
                          .src_type = nir_type_float32);
      }

      nir_store_output(&b, nir_imm_float(&b, (float)v), zero,
                       .io_semantics.location = VARYING_SLOT_VAR0,
                       .src_type = nir_type_float32, .component = 0);

      if (inside != NULL) {
         nir_store_output(&b, nir_imm_float(&b, inside[v]), zero,
                          .io_semantics.location = PANVK_CULL_INSIDE_SLOT0,
                          .src_type = nir_type_float32, .component = 0);
      }

      if (mixed) {
         nir_store_output(&b, nir_imm_float(&b, 0.25f), zero,
                          .io_semantics.location = VARYING_SLOT_VAR1,
                          .src_type = nir_type_float32, .component = 0);
         nir_store_output(&b, nir_imm_int(&b, (int)v), zero,
                          .io_semantics.location = VARYING_SLOT_VAR1,
                          .src_type = nir_type_int32, .component = 1);
      }

      nir_emit_vertex(&b, 0);

      if (v == 3 || v == 6)
         nir_end_primitive(&b, 0);
   }

   return s;
}

static nir_shader *
build_app_gs(bool write_position)
{
   return build_app_gs_ex(write_position, NULL, false);
}

/* 换出的一个输出顶点：x、y、w 与 VAR0 的序号、朝向（未写时为 -1）、剔除插值量槽 0
 * 分量 0 的值（未写时为 -1），VAR1 两个分量写回的源类型（未写时为 0），流输出
 * 原值槽里位置的 x 与 w、VAR0 的原值槽（第一个一般原值槽）里的序号（未写时为 -1）。 */
struct app_gs_out_vertex {
   float x, y, w, id, face, inside;
   float shadow_x, shadow_w, shadow_id;
   nir_alu_type var1_type[2];
};

#define APP_GS_MAX_OUT 64

struct app_gs_result {
   unsigned vertices;
   unsigned primitives_ended;
   bool non_const;
   struct app_gs_out_vertex v[APP_GS_MAX_OUT];
};

/* 剔除与正面方向的替身代进后把常数折到底，按次序收输出顶点。in 给出 provoking
 * 顶点约定与平直输入槽的替身。 */
static void
eval_app_gs_with(nir_shader *s, struct app_gs_result *r,
                 const struct draw_inputs *in)
{
   bool progress;

   stub_draw_inputs(s, in);

   do {
      progress = nir_lower_vars_to_ssa(s);
      progress |= nir_opt_copy_prop(s);
      progress |= nir_opt_constant_folding(s);
      progress |= nir_opt_algebraic(s);
      progress |= nir_opt_dead_cf(s);
      progress |= nir_opt_dce(s);
   } while (progress);

   memset(r, 0, sizeof(*r));

   const struct app_gs_out_vertex blank = {
      .face = -1.0f, .inside = -1.0f, .shadow_x = -1.0f, .shadow_w = -1.0f,
      .shadow_id = -1.0f};
   struct app_gs_out_vertex cur = blank;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic == nir_intrinsic_emit_vertex) {
               if (r->vertices < APP_GS_MAX_OUT)
                  r->v[r->vertices] = cur;
               r->vertices++;
               cur = blank;
               continue;
            }

            if (intr->intrinsic == nir_intrinsic_end_primitive) {
               r->primitives_ended++;
               continue;
            }

            if (intr->intrinsic != nir_intrinsic_store_output)
               continue;

            const unsigned loc = nir_intrinsic_io_semantics(intr).location;
            const unsigned c = nir_intrinsic_component(intr);
            nir_const_value *val = nir_src_as_const_value(intr->src[0]);

            if (loc == VARYING_SLOT_POS && (c < 2 || c == 3)) {
               if (val == NULL)
                  r->non_const = true;
               else if (c == 0)
                  cur.x = val->f32;
               else if (c == 1)
                  cur.y = val->f32;
               else
                  cur.w = val->f32;
            } else if (loc == PANVK_POLYGON_MODE_XFB_SHADOW_POS &&
                       (c == 0 || c == 3)) {
               if (val == NULL)
                  r->non_const = true;
               else if (c == 0)
                  cur.shadow_x = val->f32;
               else
                  cur.shadow_w = val->f32;
            } else if (loc == VARYING_SLOT_VAR0 && c == 0) {
               if (val == NULL)
                  r->non_const = true;
               else
                  cur.id = val->f32;
            } else if (loc == PANVK_POLYGON_MODE_XFB_SHADOW_GENERIC_FIRST &&
                       c == 0) {
               if (val == NULL)
                  r->non_const = true;
               else
                  cur.shadow_id = val->f32;
            } else if (loc == PANVK_POLYGON_MODE_GS_FACING_SLOT) {
               if (val == NULL)
                  r->non_const = true;
               else
                  cur.face = val->f32;
            } else if (loc == PANVK_CULL_INSIDE_SLOT0 && c == 0) {
               if (val == NULL)
                  r->non_const = true;
               else
                  cur.inside = val->f32;
            } else if (loc == VARYING_SLOT_VAR1 && c < 2) {
               cur.var1_type[c] = nir_intrinsic_src_type(intr);
            }
         }
      }
   }
}

/* 取第一个顶点为 provoking、没有平直输入槽。 */
static void
eval_app_gs(nir_shader *s, struct app_gs_result *r)
{
   const struct draw_inputs in = {.topology = MESA_PRIM_TRIANGLES};

   eval_app_gs_with(s, r, &in);
}

/* 换法本身：线带、线段列表与点三种输出，四种剔除模式与两种正面方向（取值按
 * SDK 头文件，见 test_cull_and_front_face_values）都折成常数后核对输出顶点的
 * 次序、位置、属性与朝向。期望由用例的绕向直接推出：条带 A 的两个三角形是
 * 逆时针，B 是顺时针；正面方向取"逆时针是正面"（替身 1）时 A 是正面。 */
static void
test_app_gs_lowering_case(enum mesa_prim out, uint32_t cull_mode,
                          uint32_t front_ccw)
{
   const bool point_mode = out == MESA_PRIM_POINTS;
   const struct panvk_polygon_mode_app_gs_options opts = {
      .point_mode = point_mode,
      .line_list = out == MESA_PRIM_LINES,
      .layout = &layout,
   };
   char name[96];

   snprintf(name, sizeof(name), "app gs %s cull %u front_ccw %u",
            point_mode ? "point" : (opts.line_list ? "line list" : "line strip"),
            cull_mode, front_ccw);

   nir_shader *s = build_app_gs(true);

   CHECK(panvk_nir_lower_gs_polygon_mode(s, &opts, NULL) ==
            PANVK_PM_APP_GS_LOWER_OK,
         "%s: lowering refused", name);
   CHECK(s->info.gs.output_primitive == out, "%s: output primitive %u, want %u",
         name, (unsigned)s->info.gs.output_primitive, (unsigned)out);
   CHECK(s->info.gs.vertices_out ==
            panvk_polygon_mode_app_gs_vertices_out(7, out),
         "%s: vertices_out %u, want %u", name, s->info.gs.vertices_out,
         panvk_polygon_mode_app_gs_vertices_out(7, out));
   CHECK(s->info.outputs_written & VARYING_BIT_FACE,
         "%s: facing output missing", name);

   const struct stub_values stub = {.cull_mode = cull_mode,
                                    .front_ccw = front_ccw};

   stub_polygon_sysvals(s, &stub);

   struct app_gs_result r;

   eval_app_gs(s, &r);

   CHECK(!r.non_const, "%s: an output did not fold to a constant", name);
   /* 期望的输出：按三角形依次列出没被剔除的那些。三角形按应用的顶点序给出
    * 原顶点序号，正面与否由绕向与正面方向定。 */
   static const struct {
      unsigned v[3];
      bool ccw;
   } tris[3] = {
      {{0, 1, 2}, true},
      {{1, 2, 3}, true},
      {{4, 5, 6}, false},
   };
   struct app_gs_out_vertex want[APP_GS_MAX_OUT];
   unsigned want_n = 0, want_ends = 0;
   const unsigned per_tri = panvk_polygon_mode_gs_vertices_out(out);

   for (unsigned t = 0; t < ARRAY_SIZE(tris); t++) {
      const bool front = front_ccw ? tris[t].ccw : !tris[t].ccw;

      if (cull_mode & (front ? 1u : 2u))
         continue;

      for (unsigned i = 0; i < per_tri; i++) {
         const unsigned id =
            tris[t].v[panvk_polygon_mode_gs_output_corner(out, i)];

         want[want_n++] = (struct app_gs_out_vertex){
            .x = app_gs_vertices[id][0],
            .y = app_gs_vertices[id][1],
            .id = (float)id,
            .face = front ? PANVK_POLYGON_MODE_GS_FRONT
                          : PANVK_POLYGON_MODE_GS_BACK,
         };
      }

      want_ends += out != MESA_PRIM_POINTS;
   }

   /* 应用自己的两条 end_primitive 被换法拿掉，留下的都是换法写的。 */
   CHECK(r.vertices == want_n, "%s: %u output vertices, want %u", name,
         r.vertices, want_n);
   CHECK(r.primitives_ended == want_ends, "%s: %u strips ended, want %u", name,
         r.primitives_ended, want_ends);

   for (unsigned i = 0; i < MIN2(r.vertices, want_n); i++) {
      CHECK(r.v[i].x == want[i].x && r.v[i].y == want[i].y &&
               r.v[i].id == want[i].id && r.v[i].face == want[i].face,
            "%s: output vertex %u is (%g, %g) id %g face %g, want (%g, %g) "
            "id %g face %g",
            name, i, r.v[i].x, r.v[i].y, r.v[i].id, r.v[i].face, want[i].x,
            want[i].y, want[i].id, want[i].face);
   }

   ralloc_free(s);
}

/* 并进换法的几何着色器经驱动同序的降低（panvk_nir_lower_gs_debug）拆四段并按
 * v10 编得出来：形状是动态索引，rast 段送出朝向槽。 */
static void
test_app_gs_compile_case(enum mesa_prim out)
{
   const struct panvk_polygon_mode_app_gs_options opts = {
      .point_mode = out == MESA_PRIM_POINTS,
      .line_list = out == MESA_PRIM_LINES,
      .layout = &layout,
   };
   struct panvk_polygon_mode_app_gs_refusal refusal;
   const struct panvk_gs_lower_debug debug = {
      .polygon_mode = &opts,
      .polygon_mode_refusal = &refusal,
   };
   char name[64];

   snprintf(name, sizeof(name), "app gs compile, output primitive %u",
            (unsigned)out);

   nir_shader *s = build_app_gs(true);

   /* 换法读的图形 sysval 在拆段之前换成替身（同 test_case_one）：编译器只认
    * 基准为 0 的推常量读法。 */
   const struct stub_values stub = {.cull_mode = 2, .front_ccw = 1};
   struct panvk_gs_nir segs;

   CHECK(panvk_nir_lower_gs_debug(s, &segs, &debug),
         "%s: panvk_nir_lower_gs_debug failed", name);
   CHECK(segs.info.mode == out, "%s: poly mode %u", name,
         (unsigned)segs.info.mode);
   CHECK(segs.info.shape == POLY_GS_SHAPE_DYNAMIC_INDEXED, "%s: shape %d",
         name, (int)segs.info.shape);

   /* 7 个顶点的条带换出 5 个三角形。每图元的索引槽：线带每个三角形 4 个索引加
    * 1 个重启（20 + 20 / 4 = 25），线段列表按 poly 的缺省（30 + 30 / 2 = 45），
    * 点没有重启（15）。索引值跨度是输出顶点数取整到 2 的幂：32、32、16。 */
   const unsigned want_max_indices =
      out == MESA_PRIM_LINE_STRIP ? 25 : (out == MESA_PRIM_LINES ? 45 : 15);
   const unsigned want_stride = out == MESA_PRIM_POINTS ? 16 : 32;

   CHECK(segs.info.max_indices == want_max_indices &&
            segs.info.index_value_stride == want_stride,
         "%s: %u index slot(s), index value stride %u, want %u and %u", name,
         segs.info.max_indices, segs.info.index_value_stride, want_max_indices,
         want_stride);
   CHECK(refusal.reason == PANVK_PM_APP_GS_LOWER_OK, "%s: refusal %d", name,
         (int)refusal.reason);

   stub_polygon_sysvals(segs.main, &stub);
   compile_v10(segs.main, false, name);

   if (segs.count != NULL) {
      stub_polygon_sysvals(segs.count, &stub);
      compile_v10(segs.count, false, "app gs count");
   }

   compile_v10(segs.pre, false, "app gs pre-gs");

   CHECK(segs.rast->info.outputs_written & VARYING_BIT_FACE,
         "%s: rast does not forward the facing output", name);
   stub_polygon_sysvals(segs.rast, &stub);
   pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
   compile_v10(segs.rast, false, "app gs rast");

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(s);
}

static void
test_app_gs_lowering(void)
{
   static const enum mesa_prim outs[] = {MESA_PRIM_LINE_STRIP, MESA_PRIM_LINES,
                                         MESA_PRIM_POINTS};

   for (unsigned o = 0; o < ARRAY_SIZE(outs); o++) {
      for (uint32_t cull = 0; cull < 4; cull++) {
         for (uint32_t front = 0; front < 2; front++)
            test_app_gs_lowering_case(outs[o], cull, front);
      }

      test_app_gs_compile_case(outs[o]);
      fflush(stdout);
   }

   /* 不写位置的几何着色器并不进去：返回原因，着色器不变。 */
   const struct panvk_polygon_mode_app_gs_options opts = {.layout = &layout};
   struct panvk_polygon_mode_app_gs_refusal refusal;
   nir_shader *s = build_app_gs(false);

   CHECK(panvk_nir_lower_gs_polygon_mode(s, &opts, &refusal) ==
               PANVK_PM_APP_GS_LOWER_NO_POSITION &&
            refusal.reason == PANVK_PM_APP_GS_LOWER_NO_POSITION &&
            refusal.slot == VARYING_SLOT_POS,
         "app gs: a shader without a position output must be refused for no "
         "position (reason %d, slot %u)",
         (int)refusal.reason, refusal.slot);
   CHECK(s->info.gs.output_primitive == MESA_PRIM_TRIANGLE_STRIP,
         "app gs: a refused shader must keep its output primitive");
   ralloc_free(s);

   /* 写 16 位输出的几何着色器并不进去，原因写出槽号与位宽。 */
   s = build_app_gs(true);
   {
      nir_function_impl *impl = nir_shader_get_entrypoint(s);
      nir_builder b = nir_builder_at(nir_before_impl(impl));

      nir_store_output(&b, nir_imm_float16(&b, 1.0f), nir_imm_int(&b, 0),
                       .io_semantics.location = VARYING_SLOT_VAR2,
                       .src_type = nir_type_float16, .component = 0);
   }
   CHECK(panvk_nir_lower_gs_polygon_mode(s, &opts, &refusal) ==
               PANVK_PM_APP_GS_LOWER_BIT_SIZE &&
            refusal.slot == VARYING_SLOT_VAR2 && refusal.value == 16,
         "app gs: a 16-bit output must be refused for its bit size (reason "
         "%d, slot %u, value %u)",
         (int)refusal.reason, refusal.slot, refusal.value);
   ralloc_free(s);
}

/* 剔除距离按三角形判，输出的剔除插值量写成 1.0；同一个槽里类型不同的两个分量各按
 * 自己的类型写回。用例的条带 A 两个三角形 (0,1,2)、(1,2,3)，B 一个 (4,5,6)；
 * 插值量 0 0 0 1 | 0 1 0：A 的第一个三角形三个顶点都在外，剔除；A 的第二个只有
 * 顶点 3 在内，B 只有顶点 5 在内，都不剔除（按边判时边 1-2、4-6 会被剔除）。
 * 线带输出，剔除模式 NONE。 */
static void
test_app_gs_cull_distance(void)
{
   static const float inside[7] = {0, 0, 0, 1, 0, 1, 0};
   const struct panvk_polygon_mode_app_gs_options opts = {
      .cull_distance_array_size = 1,
      .layout = &layout,
   };
   const char *name = "app gs cull distance";
   nir_shader *s = build_app_gs_ex(true, inside, true);

   CHECK(panvk_nir_lower_gs_polygon_mode(s, &opts, NULL) ==
            PANVK_PM_APP_GS_LOWER_OK,
         "%s: lowering refused", name);

   const struct stub_values stub = {.cull_mode = 0, .front_ccw = 1};

   stub_polygon_sysvals(s, &stub);

   struct app_gs_result r;

   eval_app_gs(s, &r);

   static const unsigned want_ids[8] = {1, 2, 3, 1, 4, 5, 6, 4};

   CHECK(!r.non_const, "%s: an output did not fold to a constant", name);
   CHECK(r.vertices == ARRAY_SIZE(want_ids) && r.primitives_ended == 2,
         "%s: %u output vertices and %u strips, want 8 and 2", name,
         r.vertices, r.primitives_ended);

   for (unsigned i = 0; i < MIN2(r.vertices, ARRAY_SIZE(want_ids)); i++) {
      CHECK(r.v[i].id == (float)want_ids[i] && r.v[i].inside == 1.0f,
            "%s: output vertex %u id %g inside %g, want id %u inside 1", name,
            i, r.v[i].id, r.v[i].inside, want_ids[i]);
      CHECK(r.v[i].var1_type[0] == nir_type_float32 &&
               r.v[i].var1_type[1] == nir_type_int32,
            "%s: output vertex %u VAR1 types 0x%x 0x%x, want float32 int32",
            name, i, (unsigned)r.v[i].var1_type[0],
            (unsigned)r.v[i].var1_type[1]);
   }

   ralloc_free(s);
}

/* ===================== 平直输出、邻接三角形与流输出 ===================== */

/* 在生成器的输出里收每个输出顶点的 VAR0、VAR1 取自哪个输入顶点（常数顶点号），
 * 以及所有逐顶点输入读取用到的顶点号的并集。 */
struct source_trace {
   unsigned vertices;
   int var0[8];
   int var1[8];
   uint64_t inputs_used;
   bool non_const;
};

static void
trace_sources(nir_shader *s, struct source_trace *t)
{
   unsigned var0 = 0, var1 = 0;

   memset(t, 0, sizeof(*t));

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic == nir_intrinsic_load_per_vertex_input) {
               if (nir_src_is_const(intr->src[0]))
                  t->inputs_used |= BITFIELD64_BIT(nir_src_as_uint(intr->src[0]));
               else
                  t->non_const = true;
               continue;
            }

            if (intr->intrinsic == nir_intrinsic_emit_vertex) {
               t->vertices++;
               continue;
            }

            if (intr->intrinsic != nir_intrinsic_store_output ||
                nir_intrinsic_component(intr) != 0)
               continue;

            const unsigned loc = nir_intrinsic_io_semantics(intr).location;

            if (loc == VARYING_SLOT_VAR0 && var0 < ARRAY_SIZE(t->var0))
               t->var0[var0++] = store_source_vertex(intr);
            else if (loc == VARYING_SLOT_VAR1 && var1 < ARRAY_SIZE(t->var1))
               t->var1[var1++] = store_source_vertex(intr);
         }
      }
   }
}

/* 内部多边形模式几何着色器生成一次、代进替身并折到底。 */
static nir_shader *
build_folded_pm_gs(enum mesa_prim prim, bool point_mode, bool line_list,
                   const struct draw_inputs *in, const char *name)
{
   struct panvk_polygon_mode_gs_key key;

   panvk_polygon_mode_gs_key_init(&key, prim,
                                  BITFIELD64_BIT(VARYING_SLOT_POS) |
                                     BITFIELD64_BIT(VARYING_SLOT_VAR0) |
                                     BITFIELD64_BIT(VARYING_SLOT_VAR1),
                                  no_io16, 0, 0, point_mode);
   key.line_list = line_list;

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "%s", name);

   panvk_nir_polygon_mode_gs(&b, &key, &layout);

   /* 不剔除：三角形总是换出。depth 为真时其余图形 sysval 不改基准，展开标志
    * 开关留给 stub_draw_inputs 代成常数（同 test_order_case_one）。 */
   const struct stub_values stub = {
      .cull_mode = 0,
      .front_ccw = 1,
      .depth = true,
      .scale = {1.0f, 1.0f, 1.0f},
   };

   stub_polygon_sysvals(b.shader, &stub);
   stub_draw_inputs(b.shader, in);
   fold_constants(b.shader);

   return b.shader;
}

/* 平直输出（第 1 项）：线框下一个三角形三个顶点的平直值分别为 1、2、3（第 v 个
 * 输入顶点的值是 v + 1），provoking 为第一个时三条边的平直值都是 1，为最后一个时
 * 都是 3；不平直的 VAR1 仍取各输出顶点自己的顶点。三种输出（线带、线段列表、点）
 * 与"没有平直槽"各核一遍。规范：vertexpostproc.adoc:735-738。 */
static void
test_flat_provoking(void)
{
   static const struct {
      bool point_mode, line_list;
   } outs[] = {{false, false}, {false, true}, {true, false}};

   for (unsigned o = 0; o < ARRAY_SIZE(outs); o++) {
      for (unsigned last = 0; last < 2; last++) {
         for (unsigned flat = 0; flat < 2; flat++) {
            const struct draw_inputs in = {
               .topology = MESA_PRIM_TRIANGLES,
               .provoking_last = last,
               .flat_mask = flat ? BITFIELD64_BIT(VARYING_SLOT_VAR0) : 0,
            };
            char name[96];

            snprintf(name, sizeof(name), "flat: %s, provoking %s, VAR0 %s",
                     outs[o].point_mode ? "point"
                     : outs[o].line_list ? "line list"
                                         : "line strip",
                     last ? "last" : "first", flat ? "flat" : "smooth");

            nir_shader *s = build_folded_pm_gs(MESA_PRIM_TRIANGLES,
                                               outs[o].point_mode,
                                               outs[o].line_list, &in, name);
            const enum mesa_prim out = panvk_polygon_mode_gs_output_prim(
               outs[o].point_mode, outs[o].line_list);
            const unsigned n = panvk_polygon_mode_gs_vertices_out(out);
            struct source_trace t;

            trace_sources(s, &t);

            CHECK(t.vertices == n, "%s: %u output vertices, want %u", name,
                  t.vertices, n);

            for (unsigned i = 0; i < MIN2(t.vertices, n); i++) {
               const unsigned corner = panvk_polygon_mode_gs_output_corner(out, i);
               const unsigned want_flat =
                  panvk_polygon_mode_flat_corner(flat, last, corner);

               CHECK(t.var0[i] == (int)want_flat,
                     "%s: output vertex %u flat value is %d, want %u", name, i,
                     t.var0[i] + 1, want_flat + 1);
               CHECK(t.var1[i] == (int)corner,
                     "%s: output vertex %u smooth VAR1 comes from vertex %d, "
                     "want %u",
                     name, i, t.var1[i], corner);
            }

            ralloc_free(s);
         }
      }
   }

   /* 纯函数：provoking 第一个取 0、最后一个取 2；不平直时取自己。 */
   for (unsigned c = 0; c < 3; c++) {
      CHECK(panvk_polygon_mode_flat_corner(true, false, c) == 0 &&
               panvk_polygon_mode_flat_corner(true, true, c) == 2 &&
               panvk_polygon_mode_flat_corner(false, true, c) == c,
            "flat corner: corner %u", c);
   }
}

/* 带邻接的三角形（第 2 项）：带邻接三角形列表的一个图元 6 个输入顶点，换出的三条边
 * 只用第 0、2、4 个；平直输出在 provoking 第一个时取第 0 个、最后一个时取第 4 个
 * （drawing.adoc:673-675、:687、:694）。 */
static void
test_adjacency_corners(void)
{
   for (unsigned last = 0; last < 2; last++) {
      const struct draw_inputs in = {
         .topology = MESA_PRIM_TRIANGLES_ADJACENCY,
         .provoking_last = last,
         .flat_mask = BITFIELD64_BIT(VARYING_SLOT_VAR0),
      };
      char name[80];

      snprintf(name, sizeof(name), "adjacency: line strip, provoking %s",
               last ? "last" : "first");

      nir_shader *s = build_folded_pm_gs(MESA_PRIM_TRIANGLES_ADJACENCY, false,
                                         false, &in, name);
      struct source_trace t;

      trace_sources(s, &t);

      static const int want_strip[4] = {0, 2, 4, 0};

      CHECK(s->info.gs.vertices_in == 6 &&
               s->info.gs.input_primitive == MESA_PRIM_TRIANGLES_ADJACENCY,
            "%s: vertices_in %u input primitive %u", name,
            s->info.gs.vertices_in, (unsigned)s->info.gs.input_primitive);
      CHECK(!t.non_const && t.inputs_used == 0x15,
            "%s: input vertices read 0x%" PRIx64 ", want 0x15 (0, 2, 4)", name,
            t.inputs_used);
      CHECK(t.vertices == 4, "%s: %u output vertices, want 4", name, t.vertices);

      for (unsigned i = 0; i < MIN2(t.vertices, 4u); i++) {
         CHECK(t.var1[i] == want_strip[i],
               "%s: output vertex %u comes from input vertex %d, want %d", name,
               i, t.var1[i], want_strip[i]);
         CHECK(t.var0[i] == (last ? 4 : 0),
               "%s: output vertex %u flat VAR0 comes from input vertex %d, "
               "want %d",
               name, i, t.var0[i], last ? 4 : 0);
      }

      ralloc_free(s);
   }

   for (unsigned k = 0; k < 3; k++) {
      CHECK(panvk_polygon_mode_corner_input(MESA_PRIM_TRIANGLES_ADJACENCY, k) ==
                  2 * k &&
               panvk_polygon_mode_corner_input(MESA_PRIM_TRIANGLES, k) == k,
            "corner input: corner %u", k);
   }

   /* 带邻接的三角形仍然生成并经 poly 拆段、按 v10 编得出来。 */
   struct panvk_polygon_mode_gs_key key;

   panvk_polygon_mode_gs_key_init(&key, MESA_PRIM_TRIANGLES_ADJACENCY,
                                  BITFIELD64_BIT(VARYING_SLOT_POS) |
                                     BITFIELD64_BIT(VARYING_SLOT_VAR0),
                                  no_io16, 0, 0, false);

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "adjacency compile");

   panvk_nir_polygon_mode_gs(&b, &key, &layout);

   const struct stub_values stub = {.cull_mode = 2, .front_ccw = 1};

   stub_polygon_sysvals(b.shader, &stub);

   struct panvk_gs_nir segs;

   CHECK(panvk_nir_lower_gs(b.shader, &segs), "adjacency compile: lowering");
   CHECK(segs.info.mode == MESA_PRIM_LINE_STRIP, "adjacency compile: mode %u",
         (unsigned)segs.info.mode);
   compile_v10(segs.main, false, "adjacency compile main");
   if (segs.count != NULL)
      compile_v10(segs.count, false, "adjacency compile count");
   pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
   compile_v10(segs.rast, false, "adjacency compile rast");

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(b.shader);
}

/* 应用几何着色器的变体的平直输出：条带三角形的 provoking 顶点取第一个时是三角形
 * 的第一个顶点，取最后一个时是第三个，换出的每个顶点的平直 VAR0 都取它。线带，
 * 不剔除。 */
static void
test_app_gs_flat(void)
{
   static const unsigned tris[3][3] = {{0, 1, 2}, {1, 2, 3}, {4, 5, 6}};

   for (unsigned last = 0; last < 2; last++) {
      const struct panvk_polygon_mode_app_gs_options opts = {.layout = &layout};
      const struct draw_inputs in = {
         .topology = MESA_PRIM_TRIANGLES,
         .provoking_last = last,
         .flat_mask = BITFIELD64_BIT(VARYING_SLOT_VAR0),
      };
      const char *name = last ? "app gs flat, provoking last"
                              : "app gs flat, provoking first";
      nir_shader *s = build_app_gs(true);

      CHECK(panvk_nir_lower_gs_polygon_mode(s, &opts, NULL) ==
               PANVK_PM_APP_GS_LOWER_OK,
            "%s: lowering refused", name);

      const struct stub_values stub = {.cull_mode = 0, .front_ccw = 1};

      stub_polygon_sysvals(s, &stub);

      struct app_gs_result r;

      eval_app_gs_with(s, &r, &in);

      CHECK(!r.non_const && r.vertices == 12,
            "%s: non_const %d, %u output vertices, want 12", name, r.non_const,
            r.vertices);

      for (unsigned i = 0; i < MIN2(r.vertices, 12u); i++) {
         const unsigned want = tris[i / 4][last ? 2 : 0];
         const unsigned corner =
            panvk_polygon_mode_gs_output_corner(MESA_PRIM_LINE_STRIP, i % 4);

         CHECK(r.v[i].id == (float)want &&
                  r.v[i].x == app_gs_vertices[tris[i / 4][corner]][0] &&
                  r.v[i].y == app_gs_vertices[tris[i / 4][corner]][1],
               "%s: output vertex %u flat id %g at (%g, %g), want id %u at "
               "vertex %u",
               name, i, r.v[i].id, r.v[i].x, r.v[i].y, want,
               tris[i / 4][corner]);
      }

      ralloc_free(s);
   }
}

/* 给 build_app_gs 的几何着色器挂流输出信息：0 号缓冲步长 20 字节，位置（16 字节）
 * 与 VAR0 的 x（4 字节）。 */
static void
attach_app_gs_xfb(nir_shader *s)
{
   nir_xfb_info *xfb = rzalloc_size(s, nir_xfb_info_size(2));

   xfb->output_count = 2;
   xfb->buffers_written = 1;
   xfb->streams_written = 1;
   xfb->buffers[0].stride = 20;
   xfb->buffers[0].varying_count = 2;
   xfb->buffer_to_stream[0] = 0;
   xfb->outputs[0] = (nir_xfb_output_info){
      .buffer = 0, .offset = 0, .location = VARYING_SLOT_POS,
      .component_mask = 0xf};
   xfb->outputs[1] = (nir_xfb_output_info){
      .buffer = 0, .offset = 16, .location = VARYING_SLOT_VAR0,
      .component_mask = 0x1};
   s->xfb_info = xfb;
   s->info.has_transform_feedback_varyings = true;
}

/* 带流输出的变体（第 3 项）：流输出捕获的是三角形（每图元 3 个顶点），光栅化的是
 * 线。用例的条带 A 两个逆时针三角形、B 一个顺时针三角形，背面剔除、逆时针为正面：
 *   - 三个三角形都发出（被剔除的 B 位置 w 为 NaN），每个三角形一条 4 个顶点的线带；
 *   - 顶点按流输出的次序：偶数号三角形不变，A 的奇数号三角形 (1, 2, 3) 在 provoking
 *     第一个时是 (1, 3, 2)、最后一个时是 (2, 1, 3)（drawing.adoc 的 Triangle Strips）；
 *   - 位置与 VAR0 被流输出捕获：流输出信息改指原值槽，原值槽写原位置（w 为 1，B
 *     也是）与各顶点自己的 VAR0；
 *   - 经驱动同序的拆段，poly 按三角形记账：每次调用 3 个流输出图元，与应用几何着色器
 *     本身数出的相同；rast 不把原值槽交给光栅化，按 v10 编得出来。 */
static void
test_app_gs_xfb(void)
{
   for (unsigned last = 0; last < 2; last++) {
      const char *name =
         last ? "app gs xfb, provoking last" : "app gs xfb, provoking first";
      const struct panvk_polygon_mode_app_gs_options opts = {.layout = &layout};
      nir_shader *s = build_app_gs(true);

      attach_app_gs_xfb(s);

      CHECK(panvk_nir_lower_gs_polygon_mode(s, &opts, NULL) ==
               PANVK_PM_APP_GS_LOWER_OK,
            "%s: lowering refused", name);
      CHECK(s->info.gs.output_primitive == MESA_PRIM_LINE_STRIP,
            "%s: rasterized primitive %u, want line strip", name,
            (unsigned)s->info.gs.output_primitive);
      CHECK(s->xfb_info->outputs[0].location == PANVK_POLYGON_MODE_XFB_SHADOW_POS &&
               s->xfb_info->outputs[1].location ==
                  PANVK_POLYGON_MODE_XFB_SHADOW_GENERIC_FIRST,
            "%s: xfb outputs capture slots %u and %u", name,
            s->xfb_info->outputs[0].location, s->xfb_info->outputs[1].location);

      const struct stub_values stub = {.cull_mode = 2, .front_ccw = 1};
      const struct draw_inputs in = {.topology = MESA_PRIM_TRIANGLES,
                                     .provoking_last = last};

      stub_polygon_sysvals(s, &stub);

      struct app_gs_result r;

      eval_app_gs_with(s, &r, &in);

      const unsigned want_ids[3][4] = {
         {0, 1, 2, 0},
         {last ? 2u : 1u, last ? 1u : 3u, last ? 3u : 2u, last ? 2u : 1u},
         {4, 5, 6, 4},
      };

      CHECK(!r.non_const && r.vertices == 12 && r.primitives_ended == 3,
            "%s: non_const %d, %u output vertices and %u strips, want 12 and 3",
            name, r.non_const, r.vertices, r.primitives_ended);

      for (unsigned i = 0; i < MIN2(r.vertices, 12u); i++) {
         const unsigned id = want_ids[i / 4][i % 4];
         const bool culled = i / 4 == 2;

         CHECK(r.v[i].id == (float)id && r.v[i].shadow_id == (float)id &&
                  r.v[i].x == app_gs_vertices[id][0] &&
                  r.v[i].shadow_x == app_gs_vertices[id][0] &&
                  r.v[i].shadow_w == 1.0f &&
                  (culled ? isnan(r.v[i].w) : r.v[i].w == 1.0f),
               "%s: output vertex %u id %g x %g w %g shadow (%g, w %g), want id "
               "%u x %g w %s",
               name, i, r.v[i].id, r.v[i].x, r.v[i].w, r.v[i].shadow_x,
               r.v[i].shadow_w, id, app_gs_vertices[id][0],
               culled ? "NaN" : "1");
      }

      ralloc_free(s);
   }

   /* 拆段：应用几何着色器本身与它的变体各数一遍计数布局。 */
   struct panvk_gs_nir parent;
   nir_shader *app = build_app_gs(true);

   attach_app_gs_xfb(app);
   CHECK(panvk_nir_lower_gs(app, &parent), "app gs xfb: parent lowering");

   const struct panvk_polygon_mode_app_gs_options opts = {.layout = &layout};
   struct panvk_polygon_mode_app_gs_refusal refusal;
   const struct panvk_gs_lower_debug debug = {
      .polygon_mode = &opts,
      .polygon_mode_refusal = &refusal,
      .count_layout = &parent.count_layout,
   };
   struct panvk_gs_nir segs;
   nir_shader *s = build_app_gs(true);
   const struct stub_values stub = {.cull_mode = 2, .front_ccw = 1};

   attach_app_gs_xfb(s);
   CHECK(panvk_nir_lower_gs_debug(s, &segs, &debug),
         "app gs xfb: variant lowering (refusal %d)", (int)refusal.reason);
   CHECK(parent.count_layout.static_count[0] == 3 &&
            segs.count_layout.static_count[0] == 3,
         "app gs xfb: transform feedback primitives per invocation %d "
         "(application) and %d (variant), want 3 triangles",
         parent.count_layout.static_count[0], segs.count_layout.static_count[0]);
   CHECK(segs.info.xfb && segs.info.mode == MESA_PRIM_LINE_STRIP,
         "app gs xfb: variant xfb %d mode %u", segs.info.xfb,
         (unsigned)segs.info.mode);
   CHECK(!(segs.rast->info.outputs_written & PANVK_POLYGON_MODE_XFB_SHADOW_BITS) &&
            (segs.rast->info.outputs_written & VARYING_BIT_POS),
         "app gs xfb: rast outputs 0x%" PRIx64
         " must have the position but no transform feedback shadow slot",
         segs.rast->info.outputs_written);

   stub_polygon_sysvals(segs.main, &stub);
   /* 被剔除的三角形也发出，数量是静态的，主 GS 可以折空。 */
   compile_v10(segs.main, true, "app gs xfb main");
   stub_polygon_sysvals(segs.rast, &stub);
   pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
   compile_v10(segs.rast, false, "app gs xfb rast");

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(s);
   ralloc_free(parent.count);
   ralloc_free(parent.rast);
   ralloc_free(parent.pre);
   ralloc_free(app);

   /* 纯函数：偶数号三角形不变；奇数号按 provoking 顶点约定对调两个非 provoking
    * 顶点。 */
   static const unsigned want_odd_first[3] = {0, 2, 1};
   static const unsigned want_odd_last[3] = {1, 0, 2};

   for (unsigned k = 0; k < 3; k++) {
      CHECK(panvk_polygon_mode_xfb_strip_vertex(false, false, k) == k &&
               panvk_polygon_mode_xfb_strip_vertex(false, true, k) == k &&
               panvk_polygon_mode_xfb_strip_vertex(true, false, k) ==
                  want_odd_first[k] &&
               panvk_polygon_mode_xfb_strip_vertex(true, true, k) ==
                  want_odd_last[k],
            "xfb strip vertex: k %u", k);
   }
}

/* 线框 + 流输出 + 同一个槽平直（应用几何着色器的变体）：VAR0 既被流输出捕获，又被
 * 片元着色器声明为平直。流输出捕获各顶点自己的值（原值槽），光栅化的线带三条边的
 * 平直值都是原三角形 provoking 顶点的值（vertexpostproc.adoc:735-738）。不剔除，
 * provoking 顶点约定两个取值各一遍；顶点按流输出的次序发出，次序同
 * test_app_gs_xfb。 */
static void
test_app_gs_xfb_flat(void)
{
   static const unsigned tris[3][3] = {{0, 1, 2}, {1, 2, 3}, {4, 5, 6}};

   for (unsigned last = 0; last < 2; last++) {
      const char *name = last ? "app gs xfb flat, provoking last"
                              : "app gs xfb flat, provoking first";
      const struct panvk_polygon_mode_app_gs_options opts = {.layout = &layout};
      nir_shader *s = build_app_gs(true);

      attach_app_gs_xfb(s);

      CHECK(panvk_nir_lower_gs_polygon_mode(s, &opts, NULL) ==
               PANVK_PM_APP_GS_LOWER_OK,
            "%s: lowering refused", name);
      CHECK(s->xfb_info->outputs[1].location ==
                  PANVK_POLYGON_MODE_XFB_SHADOW_GENERIC_FIRST &&
               (s->info.outputs_written &
                BITFIELD64_BIT(PANVK_POLYGON_MODE_XFB_SHADOW_GENERIC_FIRST)),
            "%s: VAR0 capture not redirected (slot %u, outputs 0x%" PRIx64 ")",
            name, s->xfb_info->outputs[1].location, s->info.outputs_written);

      const struct stub_values stub = {.cull_mode = 0, .front_ccw = 1};
      const struct draw_inputs in = {
         .topology = MESA_PRIM_TRIANGLES,
         .provoking_last = last,
         .flat_mask = BITFIELD64_BIT(VARYING_SLOT_VAR0),
      };

      stub_polygon_sysvals(s, &stub);

      struct app_gs_result r;

      eval_app_gs_with(s, &r, &in);

      const unsigned own[3][4] = {
         {0, 1, 2, 0},
         {last ? 2u : 1u, last ? 1u : 3u, last ? 3u : 2u, last ? 2u : 1u},
         {4, 5, 6, 4},
      };

      CHECK(!r.non_const && r.vertices == 12,
            "%s: non_const %d, %u output vertices, want 12", name, r.non_const,
            r.vertices);

      for (unsigned i = 0; i < MIN2(r.vertices, 12u); i++) {
         const unsigned pv = tris[i / 4][last ? 2 : 0];
         const unsigned self = own[i / 4][i % 4];

         CHECK(r.v[i].id == (float)pv && r.v[i].shadow_id == (float)self,
               "%s: output vertex %u rasterized flat VAR0 %g (want %u), "
               "captured VAR0 %g (want %u)",
               name, i, r.v[i].id, pv, r.v[i].shadow_id, self);
      }

      ralloc_free(s);
   }
}

/* 带流输出的内部多边形模式几何着色器的键：键的缓冲后面留出流输出项的位置。 */
struct xfb_pm_key {
   struct panvk_polygon_mode_gs_key key;
   nir_xfb_output_info more[3];
};

/* 顶点（或域）着色器的流输出信息：缓冲 0 捕获位置（vec4）与 VAR0 的 x，步长
 * 20 字节；with_psize 时再捕获点大小（偏移 20，步长 24）。 */
static void
fill_source_xfb(struct xfb_pm_key *mem, bool with_psize,
                uint16_t xfb_stride[MAX_XFB_BUFFERS])
{
   struct {
      nir_xfb_info info;
      nir_xfb_output_info outputs[3];
   } src;

   memset(&src, 0, sizeof(src));
   src.info.buffers_written = 1;
   src.info.streams_written = 1;
   src.info.buffers[0].stride = with_psize ? 24 : 20;
   src.info.buffers[0].varying_count = with_psize ? 3 : 2;
   src.info.output_count = with_psize ? 3 : 2;
   src.info.outputs[0] = (nir_xfb_output_info){
      .buffer = 0, .offset = 0, .location = VARYING_SLOT_POS,
      .component_mask = 0xf};
   src.info.outputs[1] = (nir_xfb_output_info){
      .buffer = 0, .offset = 16, .location = VARYING_SLOT_VAR0,
      .component_mask = 0x1};
   src.info.outputs[2] = (nir_xfb_output_info){
      .buffer = 0, .offset = 20, .location = VARYING_SLOT_PSIZ,
      .component_mask = 0x1};

   memset(xfb_stride, 0, sizeof(uint16_t) * MAX_XFB_BUFFERS);
   xfb_stride[0] = (uint16_t)(src.info.buffers[0].stride / 4);

   panvk_polygon_mode_gs_key_set_xfb(&mem->key, &src.info, xfb_stride);
}

/* 一个输出顶点上折成常数以后写的值。var0、var1、shadow_var0、shadow_psize 是源输入
 * 顶点号（-1 表示不是按常数顶点号读的输入；shadow_var0 是 VAR0 的原值槽，即第一个
 * 一般原值槽）；pos_x、pos_w 是交给光栅化的位置，out_psize 是交给光栅化的点大小，
 * shadow 是位置原值槽的四个分量。 */
struct xfb_pm_vertex {
   int var0, var1, shadow_var0, shadow_psize;
   float pos_x, pos_w, out_psize;
   float shadow[4];
   unsigned shadow_mask;
};

struct xfb_pm_trace {
   unsigned vertices;
   struct xfb_pm_vertex v[8];
   bool non_const;
};

static float
const_f32(nir_intrinsic_instr *store, bool *ok)
{
   nir_const_value *c = nir_src_as_const_value(store->src[0]);

   if (c == NULL) {
      *ok = false;
      return 0.0f;
   }

   return c->f32;
}

/* 按指令次序走一遍（带流输出时没有分支），每个 emit_vertex 收一个顶点。 */
static void
trace_xfb_pm(nir_shader *s, struct xfb_pm_trace *t)
{
   const struct xfb_pm_vertex init = {
      .var0 = -1, .var1 = -1, .shadow_var0 = -1, .shadow_psize = -1};
   struct xfb_pm_vertex cur = init;
   bool ok = true;

   memset(t, 0, sizeof(*t));

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic == nir_intrinsic_emit_vertex) {
               if (t->vertices < ARRAY_SIZE(t->v))
                  t->v[t->vertices] = cur;
               t->vertices++;
               cur = init;
               continue;
            }

            if (intr->intrinsic != nir_intrinsic_store_output)
               continue;

            const unsigned loc = nir_intrinsic_io_semantics(intr).location;
            const unsigned c = nir_intrinsic_component(intr);

            if (loc == VARYING_SLOT_VAR0 && c == 0) {
               cur.var0 = store_source_vertex(intr);
            } else if (loc == VARYING_SLOT_VAR1 && c == 0) {
               cur.var1 = store_source_vertex(intr);
            } else if (loc == VARYING_SLOT_POS && c == 0) {
               cur.pos_x = const_f32(intr, &ok);
            } else if (loc == VARYING_SLOT_POS && c == 3) {
               cur.pos_w = const_f32(intr, &ok);
            } else if (loc == VARYING_SLOT_PSIZ) {
               cur.out_psize = const_f32(intr, &ok);
            } else if (loc == PANVK_POLYGON_MODE_XFB_SHADOW_POS) {
               cur.shadow[c] = const_f32(intr, &ok);
               cur.shadow_mask |= 1u << c;
            } else if (loc == PANVK_POLYGON_MODE_XFB_SHADOW_PSIZ) {
               cur.shadow_psize = store_source_vertex(intr);
            } else if (loc == PANVK_POLYGON_MODE_XFB_SHADOW_GENERIC_FIRST &&
                       c == 0) {
               cur.shadow_var0 = store_source_vertex(intr);
            }
         }
      }
   }

   t->non_const = !ok;
}

/* 带流输出的内部多边形模式几何着色器生成一次：位置换成 pos 的常数顶点，图形
 * sysval 与绘制输入代成常数，折到底。with_psize 时顶点着色器写点大小、流输出
 * 捕获它。 */
static nir_shader *
build_xfb_pm_gs(bool point_mode, bool with_psize, const struct facing_case *pos,
                uint32_t cull_mode, const struct draw_inputs *in,
                const char *name)
{
   struct xfb_pm_key mem;
   uint16_t xfb_stride[MAX_XFB_BUFFERS];

   panvk_polygon_mode_gs_key_init(
      &mem.key, MESA_PRIM_TRIANGLES,
      BITFIELD64_BIT(VARYING_SLOT_POS) | BITFIELD64_BIT(VARYING_SLOT_VAR0) |
         BITFIELD64_BIT(VARYING_SLOT_VAR1) |
         (with_psize ? BITFIELD64_BIT(VARYING_SLOT_PSIZ) : 0),
      no_io16, 0, 0, point_mode);
   fill_source_xfb(&mem, with_psize, xfb_stride);

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "%s", name);

   panvk_nir_polygon_mode_gs(&b, &mem.key, &layout);

   const struct stub_values stub = {
      .cull_mode = cull_mode,
      .front_ccw = 1,
      .depth = true,
      .scale = {1.0f, 1.0f, 1.0f},
   };

   nir_shader_intrinsics_pass(b.shader, substitute_const_position,
                              nir_metadata_none, (void *)pos);
   stub_polygon_sysvals(b.shader, &stub);
   stub_draw_inputs(b.shader, in);
   fold_constants(b.shader);

   return b.shader;
}

/* 没有应用几何着色器、顶点（或域）着色器带流输出时的多边形模式：内部多边形模式
 * 几何着色器的键带上流输出信息，流输出按原三角形捕获（每图元 3 个顶点），光栅化
 * 换出的线或点（primsrast.adoc:3642-3644：多边形模式只影响最后的光栅化）。
 *   - 键：同样的输出位，带与不带流输出的两个键不等、哈希不同；不带流输出的键
 *     哈希与比较只算到 prim 为止（与开发板的哈希逐位相同，见
 *     panvk_nir_lower_poly_test.c 的 io16 一节）；
 *   - 生成：线模式输出线带 4 个顶点、点模式 3 个点；背面剔除打开时背面的三角形
 *     照样发出、位置 w 为 NaN，原值槽写原位置（w 为 1）；被捕获又平直的 VAR0
 *     的捕获项改指原值槽、原值槽取各顶点自己的值，光栅化的 VAR0 与没被捕获的平直
 *     VAR1 都取 provoking 顶点的值；三角形带的奇数号
 *     三角形按读到的顶点序（流输出的次序）发出，不换回应用顶点序；点模式捕获点
 *     大小时原值槽取输入的点大小、光栅化的点大小是 1.0；
 *   - 拆段：拆段选项 polygon_mode_gs 为真时 poly 每次调用记 1 个流输出图元（一个
 *     三角形，每图元 3 个顶点），不给时按输出图元记 3 个（线带的三条线段或三个
 *     点）；rast 不把原值槽交给光栅化；顶点着色器与域着色器两种来源（域着色器
 *     一例的流输出信息另给两个缓冲）各按 v10 编一遍；
 *   - 选路：顶点与域着色器带流输出时分别取 VS、TES，不再按填充画。
 * 尚未上板运行；剔除模式取 VK_CULL_MODE_NONE 与 VK_CULL_MODE_BACK_BIT，provoking
 * 顶点约定两个取值各一遍。 */
static void
test_vs_xfb(void)
{
   /* 键 */
   struct xfb_pm_key a, plain;
   uint16_t xfb_stride[MAX_XFB_BUFFERS];
   const uint64_t outputs = BITFIELD64_BIT(VARYING_SLOT_POS) |
                            BITFIELD64_BIT(VARYING_SLOT_VAR0);

   panvk_polygon_mode_gs_key_init(&a.key, MESA_PRIM_TRIANGLES, outputs,
                                  no_io16, 0, 0, false);
   fill_source_xfb(&a, false, xfb_stride);
   panvk_polygon_mode_gs_key_init(&plain.key, MESA_PRIM_TRIANGLES, outputs,
                                  no_io16, 0, 0, false);

   CHECK(a.key.xfb_info.output_count == 2 && a.key.xfb_stride[0] == 5,
         "vs xfb key: %u outputs, stride %u dwords, want 2 and 5",
         a.key.xfb_info.output_count, a.key.xfb_stride[0]);
   CHECK(!panvk_polygon_mode_gs_key_equal(&a.key, &plain.key) &&
            !panvk_polygon_mode_gs_key_equal(&plain.key, &a.key) &&
            panvk_polygon_mode_gs_key_hash(&a.key) !=
               panvk_polygon_mode_gs_key_hash(&plain.key),
         "vs xfb key: keys with and without transform feedback must differ");
   CHECK(panvk_polygon_mode_gs_key_size(0) ==
               offsetof(struct panvk_polygon_mode_gs_key, xfb_stride) &&
            panvk_polygon_mode_gs_key_alloc_size(2) >=
               panvk_polygon_mode_gs_key_size(2),
         "vs xfb key: sizes %zu / %zu", panvk_polygon_mode_gs_key_size(0),
         panvk_polygon_mode_gs_key_alloc_size(2));

   /* 生成：逆时针（正面）与顺时针（背面）的一个三角形，背面剔除。 */
   static const struct facing_case front = {
      "vs xfb front", {{0, 0, 0.5f, 1}, {0, 1, 0.5f, 1}, {1, 0, 0.5f, 1}}, 1.0f};
   static const struct facing_case back = {
      "vs xfb back", {{0, 0, 0.5f, 1}, {1, 0, 0.5f, 1}, {0, 1, 0.5f, 1}}, 0.0f};

   for (unsigned point = 0; point < 2; point++) {
      for (unsigned culled = 0; culled < 2; culled++) {
         for (unsigned last = 0; last < 2; last++) {
            const struct facing_case *c = culled ? &back : &front;
            const struct draw_inputs in = {
               .topology = MESA_PRIM_TRIANGLES,
               .provoking_last = last,
               .flat_mask = BITFIELD64_BIT(VARYING_SLOT_VAR0) |
                            BITFIELD64_BIT(VARYING_SLOT_VAR1),
            };
            char name[96];

            snprintf(name, sizeof(name), "vs xfb: %s, %s, provoking %s",
                     point ? "point" : "line strip",
                     culled ? "back face culled" : "front face",
                     last ? "last" : "first");

            nir_shader *s = build_xfb_pm_gs(point, point, c, 2, &in, name);
            struct xfb_pm_trace t;

            trace_xfb_pm(s, &t);

            const unsigned want_n = point ? 3 : 4;
            const unsigned pv = last ? 2 : 0;

            CHECK(s->xfb_info != NULL &&
                     s->xfb_info->output_count == 2 + point &&
                     s->xfb_info->outputs[0].location ==
                        PANVK_POLYGON_MODE_XFB_SHADOW_POS &&
                     s->xfb_info->outputs[1].location ==
                        PANVK_POLYGON_MODE_XFB_SHADOW_GENERIC_FIRST &&
                     (!point || s->xfb_info->outputs[2].location ==
                                   PANVK_POLYGON_MODE_XFB_SHADOW_PSIZ) &&
                     s->info.xfb_stride[0] == (point ? 6 : 5),
                  "%s: transform feedback info not redirected to the shadow "
                  "slots",
                  name);
            CHECK((s->info.outputs_written &
                   BITFIELD64_BIT(PANVK_POLYGON_MODE_XFB_SHADOW_POS)) &&
                     (s->info.outputs_written &
                      BITFIELD64_BIT(
                         PANVK_POLYGON_MODE_XFB_SHADOW_GENERIC_FIRST)) &&
                     !!(s->info.outputs_written &
                        BITFIELD64_BIT(PANVK_POLYGON_MODE_XFB_SHADOW_PSIZ)) ==
                        !!point,
                  "%s: outputs 0x%" PRIx64 " miss the shadow slots", name,
                  s->info.outputs_written);
            CHECK(!t.non_const && t.vertices == want_n,
                  "%s: non_const %d, %u output vertices, want %u", name,
                  t.non_const, t.vertices, want_n);

            for (unsigned i = 0; i < MIN2(t.vertices, want_n); i++) {
               const unsigned k = i % 3;
               const struct xfb_pm_vertex *v = &t.v[i];

               CHECK(v->var0 == (int)pv && v->shadow_var0 == (int)k &&
                        v->var1 == (int)pv,
                     "%s: output vertex %u rasterized flat VAR0 from vertex %d "
                     "(want %u), captured VAR0 from vertex %d (want %u), "
                     "uncaptured flat VAR1 from vertex %d (want %u)",
                     name, i, v->var0, pv, v->shadow_var0, k, v->var1, pv);
               CHECK(v->pos_x == c->pos[k][0] &&
                        (culled ? isnan(v->pos_w) : v->pos_w == 1.0f),
                     "%s: output vertex %u rasterized position x %g w %g, want "
                     "x %g w %s",
                     name, i, v->pos_x, v->pos_w, c->pos[k][0],
                     culled ? "NaN" : "1");
               CHECK(v->shadow_mask == 0xf && v->shadow[0] == c->pos[k][0] &&
                        v->shadow[1] == c->pos[k][1] &&
                        v->shadow[2] == c->pos[k][2] && v->shadow[3] == 1.0f,
                     "%s: output vertex %u shadow position mask 0x%x (%g %g %g "
                     "%g), want vertex %u",
                     name, i, v->shadow_mask, v->shadow[0], v->shadow[1],
                     v->shadow[2], v->shadow[3], k);
               if (point) {
                  CHECK(v->out_psize == 1.0f && v->shadow_psize == (int)k,
                        "%s: output vertex %u point size %g, shadow point size "
                        "from vertex %d, want 1.0 and vertex %u",
                        name, i, v->out_psize, v->shadow_psize, k);
               }
            }

            ralloc_free(s);
         }
      }
   }

   /* 三角形带的奇数号三角形：读到的顶点序就是流输出的次序，带流输出时原样发出；
    * 不带流输出的同一绘制按应用顶点序换回（对照）。 */
   for (unsigned last = 0; last < 2; last++) {
      const struct draw_inputs in = {
         .topology = MESA_PRIM_TRIANGLE_STRIP,
         .primitive_id = 1,
         .provoking_last = last,
      };
      nir_shader *s = build_xfb_pm_gs(false, false, &front, 0, &in,
                                      "vs xfb odd strip triangle");
      struct xfb_pm_trace t;

      trace_xfb_pm(s, &t);

      static const int want[4] = {0, 1, 2, 0};

      CHECK(t.vertices == 4, "vs xfb odd strip: %u output vertices", t.vertices);
      for (unsigned i = 0; i < MIN2(t.vertices, 4u); i++) {
         CHECK(t.v[i].var1 == want[i],
               "vs xfb odd strip, provoking %s: output vertex %u from input "
               "vertex %d, want %d (transform feedback order)",
               last ? "last" : "first", i, t.v[i].var1, want[i]);
      }
      ralloc_free(s);

      nir_shader *plain_gs = build_folded_pm_gs(
         MESA_PRIM_TRIANGLES, false, false, &in, "vs no xfb odd strip");
      struct source_trace pt;

      trace_sources(plain_gs, &pt);
      CHECK(pt.vertices == 4 && pt.var1[1] != 1,
            "vs no xfb odd strip, provoking %s: second vertex from input %d, "
            "want the application order (swapped)",
            last ? "last" : "first", pt.var1[1]);
      ralloc_free(plain_gs);
   }

   /* 拆段：顶点着色器与域着色器两种来源。域着色器一例的流输出信息另给两个缓冲
    * （位置写缓冲 1），与顶点着色器的不同。 */
   for (unsigned src = 0; src < 2; src++) {
      const char *name = src ? "tes xfb lowering" : "vs xfb lowering";

      for (unsigned point = 0; point < 2; point++) {
         struct xfb_pm_key mem;

         panvk_polygon_mode_gs_key_init(
            &mem.key, MESA_PRIM_TRIANGLES,
            outputs | BITFIELD64_BIT(VARYING_SLOT_VAR1), no_io16, 0, 0, point);
         fill_source_xfb(&mem, false, xfb_stride);
         if (src) {
            mem.key.xfb_info.buffers_written = 3;
            mem.key.xfb_info.buffers[0].stride = 4;
            mem.key.xfb_info.buffers[0].varying_count = 1;
            mem.key.xfb_info.buffers[1].stride = 16;
            mem.key.xfb_info.buffers[1].varying_count = 1;
            mem.key.xfb_info.outputs[0].buffer = 1;
            mem.key.xfb_info.outputs[1].offset = 0;
            mem.key.xfb_stride[0] = 1;
            mem.key.xfb_stride[1] = 4;
         }

         for (unsigned flag = 0; flag < 2; flag++) {
            nir_builder b = nir_builder_init_simple_shader(
               MESA_SHADER_COMPUTE,
               pan_get_nir_shader_compiler_options(GPU_ARCH), "%s", name);

            panvk_nir_polygon_mode_gs(&b, &mem.key, &layout);

            const struct stub_values stub = {.cull_mode = 2, .front_ccw = 1};

            stub_polygon_sysvals(b.shader, &stub);

            const struct panvk_gs_lower_debug debug = {.polygon_mode_gs = flag};
            struct panvk_gs_nir segs;

            CHECK(panvk_nir_lower_gs_debug(b.shader, &segs, &debug),
                  "%s: lowering (%s, flag %u)", name, point ? "point" : "line",
                  flag);

            /* 每次调用的流输出图元数：给选项时是 1 个三角形；不给时 poly 按输出
             * 图元数，线带 4 个顶点是 3 条线段、3 个点是 3 个点。 */
            const int want = flag ? 1 : 3;

            CHECK(segs.info.xfb &&
                     segs.info.mode ==
                        (point ? MESA_PRIM_POINTS : MESA_PRIM_LINE_STRIP) &&
                     segs.count_layout.static_count[0] == want,
                  "%s, %s, polygon_mode_gs %u: xfb %d mode %u, %d transform "
                  "feedback primitive(s) per invocation, want %d",
                  name, point ? "point" : "line", flag, segs.info.xfb,
                  (unsigned)segs.info.mode, segs.count_layout.static_count[0],
                  want);
            CHECK(!flag || (!(segs.rast->info.outputs_written &
                              PANVK_POLYGON_MODE_XFB_SHADOW_BITS) &&
                            (segs.rast->info.outputs_written & VARYING_BIT_POS)),
                  "%s: rast outputs 0x%" PRIx64
                  " must have the position but no shadow slot",
                  name, segs.rast->info.outputs_written);

            if (flag) {
               compile_v10(segs.main, true, name);
               if (segs.count != NULL)
                  compile_v10(segs.count, false, name);
               pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
               compile_v10(segs.rast, false, name);
            }

            ralloc_free(segs.count);
            ralloc_free(segs.rast);
            ralloc_free(segs.pre);
            ralloc_free(b.shader);
         }
      }
   }

   /* 选路：顶点或域着色器带流输出不再是选路的输入，取 VS 与 TES。 */
   CHECK(panvk_polygon_mode_route(true, MESA_PRIM_TRIANGLES, false,
                                  PANVK_PM_APP_GS_NONE,
                                  false) == PANVK_PM_SOURCE_VS &&
            panvk_polygon_mode_route(true, MESA_PRIM_TRIANGLES, true,
                                     PANVK_PM_APP_GS_NONE,
                                     false) == PANVK_PM_SOURCE_TES,
         "vs xfb route: vertex and tessellation evaluation sources");
}

/* 原值槽分完：顶点着色器的流输出捕获位置与 VAR0～VAR6 七个一般槽，七个都被片元
 * 着色器声明为平直。一般原值槽只有 PANVK_POLYGON_MODE_XFB_SHADOW_GENERIC_COUNT（6）
 * 个，按槽号从小到大分给 VAR0～VAR5；VAR6 的捕获项不改，它退回不按平直取值（光栅化
 * 取各输出顶点自己的顶点），驱动写一行原因。线带，provoking 顶点取第一个。 */
#define SHORTAGE_SLOTS 7

static void
test_xfb_shadow_shortage(void)
{
   struct {
      struct panvk_polygon_mode_gs_key key;
      nir_xfb_output_info more[SHORTAGE_SLOTS + 1];
   } mem;
   struct {
      nir_xfb_info info;
      nir_xfb_output_info outputs[SHORTAGE_SLOTS + 1];
   } src;
   uint16_t xfb_stride[MAX_XFB_BUFFERS] = {0};
   uint64_t outputs = BITFIELD64_BIT(VARYING_SLOT_POS);

   memset(&src, 0, sizeof(src));
   src.info.buffers_written = 1;
   src.info.streams_written = 1;
   src.info.buffers[0].stride = 16 + 4 * SHORTAGE_SLOTS;
   src.info.buffers[0].varying_count = SHORTAGE_SLOTS + 1;
   src.info.output_count = SHORTAGE_SLOTS + 1;
   src.info.outputs[0] = (nir_xfb_output_info){
      .buffer = 0, .offset = 0, .location = VARYING_SLOT_POS,
      .component_mask = 0xf};

   for (unsigned i = 0; i < SHORTAGE_SLOTS; i++) {
      src.info.outputs[1 + i] = (nir_xfb_output_info){
         .buffer = 0, .offset = 16 + 4 * i, .location = VARYING_SLOT_VAR0 + i,
         .component_mask = 0x1};
      outputs |= BITFIELD64_BIT(VARYING_SLOT_VAR0 + i);
   }

   xfb_stride[0] = (uint16_t)(src.info.buffers[0].stride / 4);

   panvk_polygon_mode_gs_key_init(&mem.key, MESA_PRIM_TRIANGLES, outputs,
                                  no_io16, 0, 0, false);
   panvk_polygon_mode_gs_key_set_xfb(&mem.key, &src.info, xfb_stride);

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "xfb shadow shortage");

   panvk_nir_polygon_mode_gs(&b, &mem.key, &layout);

   nir_shader *s = b.shader;

   for (unsigned i = 0; i < SHORTAGE_SLOTS; i++) {
      const unsigned want = i < PANVK_POLYGON_MODE_XFB_SHADOW_GENERIC_COUNT
                               ? PANVK_POLYGON_MODE_XFB_SHADOW_GENERIC_FIRST + i
                               : VARYING_SLOT_VAR0 + i;

      CHECK(s->xfb_info->outputs[1 + i].location == want,
            "xfb shadow shortage: capture of VAR%u goes to slot %u, want %u", i,
            s->xfb_info->outputs[1 + i].location, want);
   }

   const struct stub_values stub = {
      .cull_mode = 0,
      .front_ccw = 1,
      .depth = true,
      .scale = {1.0f, 1.0f, 1.0f},
   };
   const struct draw_inputs in = {
      .topology = MESA_PRIM_TRIANGLES,
      .flat_mask = BITFIELD64_RANGE(VARYING_SLOT_VAR0, SHORTAGE_SLOTS),
   };

   stub_polygon_sysvals(s, &stub);
   stub_draw_inputs(s, &in);
   fold_constants(s);

   /* srcv[v][loc]：第 v 个输出顶点在 loc 槽写的值取自哪个输入顶点。 */
   int srcv[4][64];
   unsigned v = 0;

   memset(srcv, 0xff, sizeof(srcv));

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic == nir_intrinsic_emit_vertex) {
               v++;
               continue;
            }

            if (intr->intrinsic != nir_intrinsic_store_output ||
                nir_intrinsic_component(intr) != 0 || v >= 4)
               continue;

            srcv[v][nir_intrinsic_io_semantics(intr).location] =
               store_source_vertex(intr);
         }
      }
   }

   CHECK(v == 4, "xfb shadow shortage: %u output vertices, want 4", v);

   for (unsigned o = 0; o < MIN2(v, 4u); o++) {
      const int corner =
         (int)panvk_polygon_mode_gs_output_corner(MESA_PRIM_LINE_STRIP, o);

      for (unsigned i = 0; i < SHORTAGE_SLOTS; i++) {
         const bool shadowed = i < PANVK_POLYGON_MODE_XFB_SHADOW_GENERIC_COUNT;
         const int rast = srcv[o][VARYING_SLOT_VAR0 + i];
         const int want = shadowed ? 0 : corner;

         CHECK(rast == want,
               "xfb shadow shortage: output vertex %u rasterized VAR%u from "
               "vertex %d, want %d",
               o, i, rast, want);

         if (shadowed) {
            const int own =
               srcv[o][PANVK_POLYGON_MODE_XFB_SHADOW_GENERIC_FIRST + i];

            CHECK(own == corner,
                  "xfb shadow shortage: output vertex %u captured VAR%u from "
                  "vertex %d, want %d",
                  o, i, own, corner);
         }
      }
   }

   ralloc_free(s);
}

/* 片元着色器的平直输入槽：平直的 VAR0、平滑的 VAR1、平直的两槽数组 VAR2～VAR3。 */
static void
test_fs_flat_input_slots(void)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_FRAGMENT, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "flat inputs");
   nir_variable *v0 = nir_variable_create(b.shader, nir_var_shader_in,
                                          glsl_vec4_type(), "flat0");
   nir_variable *v1 = nir_variable_create(b.shader, nir_var_shader_in,
                                          glsl_vec4_type(), "smooth1");
   nir_variable *v2 = nir_variable_create(
      b.shader, nir_var_shader_in, glsl_array_type(glsl_vec4_type(), 2, 0),
      "flat2");

   v0->data.location = VARYING_SLOT_VAR0;
   v0->data.interpolation = INTERP_MODE_FLAT;
   v1->data.location = VARYING_SLOT_VAR1;
   v1->data.interpolation = INTERP_MODE_SMOOTH;
   v2->data.location = VARYING_SLOT_VAR2;
   v2->data.interpolation = INTERP_MODE_FLAT;

   const uint64_t want = BITFIELD64_BIT(VARYING_SLOT_VAR0) |
                         BITFIELD64_BIT(VARYING_SLOT_VAR2) |
                         BITFIELD64_BIT(VARYING_SLOT_VAR3);
   const uint64_t got = panvk_fs_flat_input_slots(b.shader);

   CHECK(got == want, "fs flat inputs: 0x%" PRIx64 ", want 0x%" PRIx64, got,
         want);
   ralloc_free(b.shader);
}

int
main(void)
{
   /* SPIR-V 的降低要用 glsl 类型表，进程里用之前先引用一次（驱动在建设备时做） */
   glsl_type_singleton_init_or_ref();

   /* LINE、POINT：只有位置。替身取 VK_CULL_MODE_BACK_BIT 与
    * VK_FRONT_FACE_COUNTER_CLOCKWISE，剔除是运行时的，形状保持动态索引。 */
   test_case(false, BITFIELD64_BIT(VARYING_SLOT_POS), 0, 0, 2, 0,
             "polygon gs line");
   fflush(stdout);

   test_case(true, BITFIELD64_BIT(VARYING_SLOT_POS), 0, 0, 2, 0,
             "polygon gs point");
   fflush(stdout);

   /* 带普通 varying、点大小、视口号与距离槽的输出：LINE。 */
   test_case(false,
             BITFIELD64_BIT(VARYING_SLOT_POS) |
                BITFIELD64_BIT(VARYING_SLOT_VAR0) |
                BITFIELD64_BIT(VARYING_SLOT_PSIZ) |
                BITFIELD64_BIT(VARYING_SLOT_VIEWPORT) |
                BITFIELD64_BIT(VARYING_SLOT_CLIP_DIST0),
             5, 3, 1, 0, "polygon gs line full outputs");
   fflush(stdout);

   /* 同上一组输出：POINT。 */
   test_case(true,
             BITFIELD64_BIT(VARYING_SLOT_POS) |
                BITFIELD64_BIT(VARYING_SLOT_VAR0) |
                BITFIELD64_BIT(VARYING_SLOT_PSIZ) |
                BITFIELD64_BIT(VARYING_SLOT_VIEWPORT) |
                BITFIELD64_BIT(VARYING_SLOT_CLIP_DIST0),
             5, 3, 3, 1, "polygon gs point full outputs");
   fflush(stdout);

   /* 四种剔除模式与两种正面方向各编一遍。 */
   test_cull_and_front_face_values();

   /* 朝向算式的数值钉。 */
   test_facing_formula();

   test_fixed_mask();
   fflush(stdout);

   test_hardware_cull_gate();
   fflush(stdout);

   /* 深度偏移：硬件开关、按格式取参数、按原三角形加在输出顶点上的数值。 */
   test_hardware_depth_bias_gate();
   test_depth_bias_params();
   test_depth_bias();
   fflush(stdout);

   /* 线带按应用给出的顶点序输出。 */
   test_line_strip_order();
   fflush(stdout);

   /* 图元重启的索引带展开以后同样按应用给出的顶点序输出。 */
   test_unrolled_strip_order();
   fflush(stdout);

   /* 拆段之后光栅化段实际交给硬件的线带。 */
   test_rast_strip_order();
   test_rast_line_list();
   test_rast_position_trace();
   test_positions_format();
   fflush(stdout);

   /* 上板对照：对照变体改写的索引、说明与位置 FIFO 的查找，绘制转储的格式化。 */
   test_polygon_mode_variants();
   test_polygon_mode_order_variants();
   test_line_list_indices();
   test_polygon_mode_draw_format();
   test_variant_store_runs();
   test_indices_override();
   test_candidate_fixes();
   test_position_fifo_format();
   fflush(stdout);

   test_route_diag();
   fflush(stdout);

   test_key();
   fflush(stdout);

   test_route();
   fflush(stdout);

   /* 应用几何着色器的多边形模式变体。 */
   test_app_gs_pure();
   test_app_gs_index_range();
   test_app_gs_lowering();
   test_app_gs_cull_distance();
   test_flat_provoking();
   test_adjacency_corners();
   test_app_gs_flat();
   test_app_gs_xfb();
   test_app_gs_xfb_flat();
   test_vs_xfb();
   test_xfb_shadow_shortage();
   test_fs_flat_input_slots();
   fflush(stdout);

   test_io16();
   fflush(stdout);

   glsl_type_singleton_decref();

   printf("RESULT %s (%d failure(s))\n", failures ? "fail" : "pass", failures);
   return failures ? 1 : 0;
}
