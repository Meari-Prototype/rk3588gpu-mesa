/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 有副作用的顶点着色器的选路与软件变体单测。
 *
 * 驱动做三件事：应用打开 vertexPipelineStoresAndAtomics 时，写内存的顶点着色器多
 * 编一份软件变体（panvk_vX_shader.c 的顶点一支）；绘制时没有应用的几何着色器，就
 * 绑不带流输出的直通几何着色器，让软件变体在计算路径上执行（csf/panvk_vX_cmd_gs.c
 * 的 cmd_gs_bind_passthrough）；多视图渲染里绑了几何着色器的绘制每个视图发一遍
 * （csf/panvk_vX_cmd_draw.c 的 draw_per_view）。判断都是纯函数，放在
 * panvk_vs_sidefx.h 与 panvk_view_index.h，这里直接传入取值。
 *
 * 用例：
 *   1. 真实输入：七个写着色器（存储、原子、图像写、vkgeom 的原样副本、开发板 np1 /
 *      np4 与 np3 的不写位置形态、开发板多视图写位置的 v1）经 spirv_to_nir 之后的
 *      writes_memory 都是真；
 *      flow15 的 sw_vs 是假。驱动就是按这一位决定编不编软件变体、改不改路，这一条
 *      直接钉住输入侧。
 *   2. 编译条件：能力打开与否 × writes_memory，四种组合。
 *   3. 绘制选路与逐视图：能力 × writes_memory 四种组合里只有两项都成立才绑直通
 *      几何着色器，与多视图、写不写位置无关；绑了几何着色器的多视图绘制拆成每个
 *      视图一遍，每一遍的 view_mask 只有一位、视图号是这一位的位号。
 *   4. 软件变体编得出来：七个写着色器各按驱动的次序编一遍软件变体（no_idvs），
 *      二进制非空；两个多视图的按多视图管线编。
 *   5. 能力不打开时不变：硬件变体按冻结的起点次序编出的二进制，与按当前驱动次序
 *      编出的逐字节相同；同一个着色器打开与不打开能力，硬件变体的二进制也相同。
 *      顶点路径上没有降低步骤，两条路径相同；这条用例挡住以后往
 *      顶点路径上加步骤时不小心让硬件变体跟着变。
 *   6. 多视图里副作用按视图、按顶点各执行一次：开发板 np3（不写位置）与 v1（写
 *      位置）的软件变体不做按视图的循环，函数体里只有一份原子、不在循环里，
 *      gl_ViewIndex 读 sysval；每一遍的派发网格按顶点数×实例数。
 *
 * 子组运算走计算（panvk_vs_sidefx.h 的子组一项）：
 *   7. 子组一项的条件：阶段位 × 用没用子组运算，四种组合里只有两项都成立为真。
 *   8. 与副作用一项合成：两项的四个输入共十六种组合，选路是两项之"或"；编译时
 *      多编软件变体（顶点与域两个阶段）与绘制时绑直通几何着色器跟着这个结果。
 *   9. NIR 判断，手工构造的输入：reduce、ballot、read_first_invocation、
 *      load_subgroup_invocation、load_subgroup_eq_mask、系统值变量形态的通道号为
 *      真；load_subgroup_size、系统值变量形态的子组大小、没有子组运算为假。
 *  10. NIR 判断，SPIR-V 输入：glslangValidator 编的 subgroupAdd(gl_VertexIndex)
 *      经 spirv_to_nir 为真，降系统值前后都为真；用例 1 的八个真实输入（都没有
 *      子组运算）为假，这些着色器的变体个数与二进制因此不变。
 */
// 文档：VK-GTS-VSSE

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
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

#include "util/u_dynarray.h"

#include "poly/geometry.h"

#include "panvk_nir_lower_poly.h"
#include "panvk_tess.h"
#include "panvk_view_index.h"
#include "panvk_vs_sidefx.h"

#include "poly_shaders/sw_vs_spv.h"
#include "poly_shaders/vs_lane_ops_spv.h"
#include "poly_shaders/vs_sidefx_atomic_spv.h"
#include "poly_shaders/vs_sidefx_image_spv.h"
#include "poly_shaders/vs_sidefx_nopos_explicit_spv.h"
#include "poly_shaders/vs_sidefx_nopos_multiview_spv.h"
#include "poly_shaders/vs_sidefx_pos_multiview_spv.h"
#include "poly_shaders/vs_sidefx_store_spv.h"
#include "poly_shaders/vs_sidefx_vkgeom_spv.h"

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

static int
glsl_type_size(const struct glsl_type *type, bool bindless)
{
   return glsl_count_attribute_slots(type, false);
}

static nir_shader *
spirv_to_nir_for_test(const uint32_t *words, unsigned word_count,
                      const char *name)
{
   struct spirv_to_nir_options opts = {
      .environment = NIR_SPIRV_VULKAN,
      /* 驱动给存储缓冲的地址格式是 vec2_index_32bit_offset（资源表下标 + 偏移），
       * 由描述符降低换成资源表里的地址。这里不建资源表，改用 64 位全局地址：
       * 描述符换成常数之后，两种格式降出来的都是同一个 store_global。 */
      .ssbo_addr_format = nir_address_format_64bit_global,
      .phys_ssbo_addr_format = nir_address_format_64bit_global,
   };

   nir_shader *nir = spirv_to_nir(words, word_count, NULL, 0,
                                  MESA_SHADER_VERTEX, "main", &opts,
                                  pan_get_nir_shader_compiler_options(GPU_ARCH));
   CHECK(nir != NULL, "spirv_to_nir returned NULL for %s", name);
   if (nir == NULL)
      return NULL;

   /* spirv_to_nir 不收集 writes_memory，驱动在 panvk_lower_nir 末尾收集一次。
    * 这里按驱动的做法收集，判的就是驱动读到的那一位。 */
   nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));

   return nir;
}

/* 用例 1 的一个输入：SPIR-V、期望的 writes_memory，以及开发板那条用例的渲染通道
 * viewMask（不是多视图用例的填 0）。 */
struct vs_input {
   const char *name;
   const uint32_t *words;
   unsigned word_count;
   bool writes_memory;
   uint32_t view_mask;
};

/* 单测里代替 sysval 的推常量位置。驱动传的是 SYSVALS_PUSH_CONST_BASE 与
 * sysval_offset(graphics, vs_sw.view_index)，这两个值要按架构编的驱动头才有。 */
#define TEST_SYSVAL_BASE       256u
#define TEST_VIEW_INDEX_OFFSET 0x1a4u
/* 软件变体的实例基数（驱动里是 vs_sw.instance_base）。 */
#define TEST_INSTANCE_BASE_OFFSET 0x1a8u

static const struct vs_input vs_inputs[] = {
   /* vkgeom -sidefx 组的顶点段（存储缓冲写 + 原子），按原样复制进来的真实着色器 */
   {"vkgeom sidefx_vs", vs_sidefx_vkgeom_spv, VS_SIDEFX_VKGEOM_SPV_WORDS, true},
   {"store only", vs_sidefx_store_spv, VS_SIDEFX_STORE_SPV_WORDS, true},
   {"atomic with result", vs_sidefx_atomic_spv, VS_SIDEFX_ATOMIC_SPV_WORDS, true},
   {"image write", vs_sidefx_image_spv, VS_SIDEFX_IMAGE_SPV_WORDS, true},
   /* 开发板 np1 / np4：显式声明 gl_PerVertex、函数体只做一次原子加、不写位置 */
   {"no position explicit", vs_sidefx_nopos_explicit_spv,
    VS_SIDEFX_NOPOS_EXPLICIT_SPV_WORDS, true},
   /* 开发板 np3：隐式声明、多视图按 gl_ViewIndex 计数、不写位置 */
   {"no position multiview", vs_sidefx_nopos_multiview_spv,
    VS_SIDEFX_NOPOS_MULTIVIEW_SPV_WORDS, true, 0x3},
   /* 开发板 multiview.v1：隐式声明、两个视图、写位置并按 gl_ViewIndex 计数 */
   {"position multiview", vs_sidefx_pos_multiview_spv,
    VS_SIDEFX_POS_MULTIVIEW_SPV_WORDS, true, 0x3},
   /* flow15 的软件顶点着色器：只写顶点输出，不写内存 */
   {"flow15 sw_vs", sw_vs_spv, SW_VS_SPV_WORDS, false},
};

#define VS_INPUT_COUNT ARRAY_SIZE(vs_inputs)
#define VS_INPUT_NOPOS_MULTIVIEW 5
#define VS_INPUT_POS_MULTIVIEW   6

/* 用例 1：真实输入的 writes_memory。 */
static void
test_real_inputs(void)
{
   for (unsigned i = 0; i < VS_INPUT_COUNT; i++) {
      nir_shader *vs = spirv_to_nir_for_test(vs_inputs[i].words,
                                             vs_inputs[i].word_count,
                                             vs_inputs[i].name);
      if (vs == NULL)
         continue;

      CHECK(vs->info.writes_memory == vs_inputs[i].writes_memory,
            "%s: writes_memory is %d, expected %d", vs_inputs[i].name,
            vs->info.writes_memory, vs_inputs[i].writes_memory);

      ralloc_free(vs);
   }
}

/* 用例 2：编译时要不要多编一份软件变体。 */
static void
test_sw_variant_condition(void)
{
   static const bool values[] = {false, true};

   for (unsigned c = 0; c < 2; c++) {
      for (unsigned w = 0; w < 2; w++) {
         const bool needed =
            panvk_vs_sidefx_sw_variant_needed(values[c], values[w]);

         CHECK(needed == (values[c] && values[w]),
               "sw variant: capability %d, writes memory %d -> %d",
               values[c], values[w], needed);
      }
   }
}

/* 用例 3：绘制时绑不绑直通几何着色器，以及多视图渲染里怎样拆。 */
static void
test_draw_route(void)
{
   static const bool values[] = {false, true};

   /* 没有流输出、不是邻接拓扑的绘制：只有"能力打开且写内存"才绑。多视图与写
    * 不写位置都不是判据的输入——多视图里写位置的绘制同样绑（这一种走硬件
    * 顶点着色器，开发板实测每个视图多执行一次）。 */
   for (unsigned c = 0; c < 2; c++) {
      for (unsigned w = 0; w < 2; w++) {
         const bool bound = panvk_vs_passthrough_needed(
            false, panvk_vs_sidefx_sw_variant_needed(values[c], values[w]),
            false, false);

         CHECK(bound == (values[c] && values[w]),
               "route: capability %d, writes memory %d -> passthrough %d",
               values[c], values[w], (int)bound);
      }
   }

   /* 拆不拆。开发板实测的两种渲染通道：multiview.v1 的 viewMask 是 0x3，
    * device_index_as_view_index.v1 的是 0x1（一台物理设备，一个子通道一位）。 */
   CHECK(panvk_gs_view_passes(true, 0x3) == 0x3,
         "view passes: geometry shader bound, viewMask 0x3 -> 0x%x, want 0x3",
         panvk_gs_view_passes(true, 0x3));
   CHECK(panvk_gs_view_passes(true, 0x1) == 0x1,
         "view passes: geometry shader bound, viewMask 0x1 -> 0x%x, want 0x1",
         panvk_gs_view_passes(true, 0x1));
   /* 没有几何链的多视图绘制不拆：硬件顶点着色器一次画完。 */
   CHECK(panvk_gs_view_passes(false, 0x3) == 0,
         "view passes: no geometry shader, viewMask 0x3 -> 0x%x, want 0",
         panvk_gs_view_passes(false, 0x3));
   /* 非多视图渲染不拆。 */
   CHECK(panvk_gs_view_passes(true, 0) == 0,
         "view passes: geometry shader bound, viewMask 0 -> 0x%x, want 0",
         panvk_gs_view_passes(true, 0));

   /* 不拆的绘制：view_mask 照渲染通道的写，软件变体的视图号是 0。 */
   CHECK(panvk_view_pass_tiler_mask(0x3, 0) == 0x3 &&
            panvk_view_pass_tiler_mask(0, 0) == 0,
         "view passes: an unsplit draw does not keep the render pass view mask");
   CHECK(panvk_view_pass_index(0) == 0,
         "view passes: an unsplit draw has view index %u, want 0",
         panvk_view_pass_index(0));

   /* 逐遍：每一遍的 view_mask 只有一位，视图号是这一位的位号；各遍合起来正好是
    * 渲染通道的掩码。0xa 是有空位的掩码（视图 1 与 3）。3 个顶点、1 个实例的绘制
    * 每一遍派发 3 次顶点调用，所以每个视图的调用数是 3。 */
   static const uint32_t masks[] = {0x1, 0x3, 0xa, 0xff};

   for (unsigned i = 0; i < ARRAY_SIZE(masks); i++) {
      const uint32_t passes = panvk_gs_view_passes(true, masks[i]);
      uint32_t covered = 0;
      unsigned invocations[8] = {0};
      unsigned grid[3];

      poly_wg_fold_y(3, 1, grid);

      u_foreach_bit(view, passes) {
         const uint32_t pass = BITFIELD_BIT(view);
         const uint32_t tiler = panvk_view_pass_tiler_mask(masks[i], pass);
         const uint32_t index = panvk_view_pass_index(pass);

         CHECK(util_bitcount(tiler) == 1 && (tiler & masks[i]) == tiler,
               "view passes: viewMask 0x%x, pass 0x%x draws view mask 0x%x",
               masks[i], pass, tiler);
         CHECK(tiler == BITFIELD_BIT(index),
               "view passes: viewMask 0x%x, pass 0x%x: view index %u does not "
               "match the tiler view mask 0x%x",
               masks[i], pass, index, tiler);

         covered |= tiler;
         invocations[index] += grid[0] * grid[1] * grid[2];
      }

      CHECK(covered == masks[i],
            "view passes: viewMask 0x%x, the passes cover 0x%x", masks[i],
            covered);

      u_foreach_bit(view, masks[i]) {
         CHECK(invocations[view] == 3,
               "view passes: viewMask 0x%x, view %u runs the vertex shader %u "
               "times for 3 vertices, want 3",
               masks[i], view, invocations[view]);
      }
   }
}

/* 下面这一段是驱动那一边的镜像：panvk_compile_shader 的顶点一支与
 * panvk_compile_nir。驱动改了就跟着改。
 *
 * 与驱动不同的三处，都是驱动里要设备对象或描述符、离线测不了的：
 *   1. 驱动在编译框架里调 panvk_preprocess_nir（要物理设备）。这里按它的次序调
 *      公共的那几步：输出搬临时变量、系统值降成 intrinsic、pan_preprocess_nir。
 *   2. 驱动在 panvk_lower_nir 里调 nir_lower_descriptors，把存储缓冲与图像的访问
 *      降成后端看到的形式。这里把描述符换成常数地址，再用 nir_lower_explicit_io
 *      与 nir_rewrite_image_intrinsic 降成同样的 store_global 与 image_store：
 *      单测不关心运行时地址，只关心后端收到的指令形状。
 *   3. 驱动在 panvk_lower_sysvals 里把参数缓冲地址与几个动态状态降成 FAU 的读。
 *      这里用固定值代替。
 */
static bool
inline_vulkan_descriptor(nir_builder *b, nir_intrinsic_instr *intr,
                         UNUSED void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_vulkan_descriptor)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def_replace(&intr->def, nir_imm_int64(b, 0x10000000ull));
   return true;
}

static bool
rewrite_image_handle(nir_builder *b, nir_intrinsic_instr *intr, UNUSED void *data)
{
   if (intr->intrinsic != nir_intrinsic_image_deref_store)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   /* 驱动在 panvk_vX_nir_lower_descriptors.c 的 lower_img_intrinsic 里调
    * nir_rewrite_image_intrinsic(intr, 描述符下标, false)。这里给常数下标 0。 */
   nir_rewrite_image_intrinsic(intr, nir_imm_int(b, 0), false);
   return true;
}

static void
lower_memory_access_for_test(nir_shader *s)
{
   /* 存储缓冲：描述符换成常数地址，再把 deref 形式的访问降成全局地址的读
    * （驱动在 panvk_lower_nir 里对 nir_var_mem_ssbo 做的同一步）。 */
   nir_shader_intrinsics_pass(s, inline_vulkan_descriptor,
                              nir_metadata_control_flow, NULL);
   nir_lower_explicit_io(s, nir_var_mem_ssbo, nir_address_format_64bit_global);
   /* 图像：把 image_deref_store 换成带句柄的 image_store，句柄给常数。 */
   nir_shader_intrinsics_pass(s, rewrite_image_handle, nir_metadata_control_flow,
                              NULL);
   nir_opt_dce(s);
}

static bool
substitute_graphics_sysvals(nir_builder *b, nir_intrinsic_instr *intr,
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
   case nir_intrinsic_load_push_constant:
      /* 软件变体的视图号（panvk_nir_lower_sw_view_index 生成）：给视图 1。
       * 实例基数（panvk_nir_lower_vs_sw 生成）：只派发一次的绘制是 0。 */
      nir_def_replace(
         &intr->def,
         nir_imm_intN_t(b,
                        nir_src_is_const(intr->src[0]) &&
                              nir_src_as_uint(intr->src[0]) ==
                                 TEST_INSTANCE_BASE_OFFSET
                           ? 0
                           : 1,
                        intr->def.bit_size));
      return true;
   default:
      return false;
   }
}

/* 代替驱动里的 panvk_lower_sysvals：地址与动态状态用固定值。 */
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

   nir_shader_intrinsics_pass(s, substitute_graphics_sysvals,
                              nir_metadata_control_flow, NULL);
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

/* 驱动在多视图管线里对顶点着色器做的那一步：硬件变体做按视图的循环，软件变体
 * 不做（panvk_vs_variant_loops_views）。返回做了没有。 */
static bool
lower_multiview_for_variant(nir_shader *s, uint32_t view_mask, bool sw_vs)
{
   if (!panvk_vs_variant_loops_views(view_mask, sw_vs))
      return false;

   nir_lower_multiview_options options = {
      .view_mask = view_mask,
      .allowed_per_view_outputs = ~0,
   };

   /* 驱动次序：多视图降低之前先降 return，降完再把输出搬进临时变量。 */
   nir_lower_returns(s);
   nir_lower_multiview(s, options);
   nir_lower_io_vars_to_temporaries(s, nir_shader_get_entrypoint(s),
                                    nir_var_shader_out);
   return true;
}

/* 按驱动次序编一遍顶点着色器，二进制放进 binary。sw_vs 为真时编软件变体；
 * view_mask 是管线的 viewMask，这里只给软件变体传非 0 值。s 由调用方释放。 */
static void
vs_compile(nir_shader *s, bool sw_vs, uint32_t view_mask,
           struct util_dynarray *binary)
{
   nir_lower_io_vars_to_temporaries(s, nir_shader_get_entrypoint(s),
                                    nir_var_shader_out);
   nir_lower_system_values(s);
   pan_preprocess_nir(s, BOARD_GPU_ID);

   (void)lower_multiview_for_variant(s, view_mask, sw_vs);

   lower_memory_access_for_test(s);

   nir_assign_io_var_locations(s, nir_var_shader_out);
   nir_lower_io(s, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);

   panvk_nir_postprocess(s, BOARD_GPU_ID, sw_vs);
   nir_shader_intrinsics_pass(s, lower_vs_input_to_attribute,
                              nir_metadata_control_flow, NULL);
   if (sw_vs) {
      panvk_nir_lower_vs_sw(s, TEST_SYSVAL_BASE, TEST_INSTANCE_BASE_OFFSET);

      if (view_mask != 0)
         (void)panvk_nir_lower_sw_view_index(s, TEST_SYSVAL_BASE,
                                             TEST_VIEW_INDEX_OFFSET);
   }

   pan_nir_lower_texture_late(s, BOARD_GPU_ID);

   substitute_sysvals_for_test(s);

   struct pan_compile_inputs inputs = {
      .gpu_id = BOARD_GPU_ID,
      .gpu_variant = 0,
      .no_idvs = sw_vs,
      .view_mask = view_mask,
   };
   struct pan_shader_info info;

   pan_postprocess_nir(s, BOARD_GPU_ID);
   /* 后处理里的视口变换会新生成取视口 sysval 的指令，这里再替身一次 */
   substitute_sysvals_for_test(s);
   pan_shader_compile(s, &inputs, binary, &info);
}

/* 参照编法：不含副作用的顶点着色器编法，是 vs_compile 的一份镜像。
 *
 * 这条比对挡的是"以后往顶点路径加降低步骤时只改一边"：两份镜像一字不差时它恒为
 * 真，只改一边就报出来。它证明不了驱动那一侧没变——单测目标不链接
 * panvk_vX_shader.c（见 meson.build 的 panvk_vs_sidefx）。驱动侧"能力不打开时
 * 硬件变体不变"的依据是顶点路径没有新增降低步骤：顶点一支只多了一次
 * nir_shader_gather_info 与一个布尔判断，没有加 NIR 降低。
 *
 * 冻结的意思是不要往这里加调用：驱动在顶点路径上加了东西，改上面的 vs_compile，
 * 由用例 5 报出两份镜像分叉。
 */
static void
vs_compile_baseline(nir_shader *s, bool sw_vs, struct util_dynarray *binary)
{
   nir_lower_io_vars_to_temporaries(s, nir_shader_get_entrypoint(s),
                                    nir_var_shader_out);
   nir_lower_system_values(s);
   pan_preprocess_nir(s, BOARD_GPU_ID);

   lower_memory_access_for_test(s);

   nir_assign_io_var_locations(s, nir_var_shader_out);
   nir_lower_io(s, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);

   panvk_nir_postprocess(s, BOARD_GPU_ID, sw_vs);
   nir_shader_intrinsics_pass(s, lower_vs_input_to_attribute,
                              nir_metadata_control_flow, NULL);
   if (sw_vs)
      panvk_nir_lower_vs_sw(s, TEST_SYSVAL_BASE, TEST_INSTANCE_BASE_OFFSET);

   pan_nir_lower_texture_late(s, BOARD_GPU_ID);

   substitute_sysvals_for_test(s);

   struct pan_compile_inputs inputs = {
      .gpu_id = BOARD_GPU_ID,
      .gpu_variant = 0,
      .no_idvs = sw_vs,
   };
   struct pan_shader_info info;

   pan_postprocess_nir(s, BOARD_GPU_ID);
   /* 后处理里的视口变换会新生成取视口 sysval 的指令，这里再替身一次 */
   substitute_sysvals_for_test(s);
   pan_shader_compile(s, &inputs, binary, &info);
}

/* 编一个输入的一份变体，返回二进制。软件变体按这个输入的 viewMask 编；硬件变体
 * 按非多视图编（多视图的硬件变体要驱动的描述符与 sysval 降低，离线测不了）。 */
static void
compile_input(const struct vs_input *in, bool sw_vs, bool baseline,
              struct util_dynarray *binary)
{
   nir_shader *s = spirv_to_nir_for_test(in->words, in->word_count, in->name);
   if (s == NULL)
      return;

   if (baseline)
      vs_compile_baseline(s, sw_vs, binary);
   else
      vs_compile(s, sw_vs, sw_vs ? in->view_mask : 0, binary);

   ralloc_free(s);
}

/* 用例 4：写内存的顶点着色器各编出一份软件变体（按 VERTEX 阶段、no_idvs 编，由
 * RUN_COMPUTE 派发），二进制非空。 */
static void
test_sw_variant_compiles(void)
{
   for (unsigned i = 0; i < VS_INPUT_COUNT; i++) {
      if (!vs_inputs[i].writes_memory)
         continue;

      struct util_dynarray binary = UTIL_DYNARRAY_INIT;

      compile_input(&vs_inputs[i], true, false, &binary);

      const unsigned size = util_dynarray_num_elements(&binary, uint8_t);

      CHECK(size > 0, "%s: the software vertex shader compiled to an empty "
                      "binary", vs_inputs[i].name);

      util_dynarray_fini(&binary);
   }
}

/* 用例 5：能力不打开时硬件变体不变。三件事：
 *   - 按当前次序编出的硬件变体与冻结的起点次序逐字节相同；
 *   - 能力打开与不打开，硬件变体的二进制相同（多编一个变体，不改硬件变体）；
 *   - 能力不打开时驱动不编软件变体（用例 2 已判条件，这里判它对每个输入都为假）。
 */
static void
test_hardware_variant_unchanged(void)
{
   for (unsigned i = 0; i < VS_INPUT_COUNT; i++) {
      struct util_dynarray current = UTIL_DYNARRAY_INIT;
      struct util_dynarray baseline = UTIL_DYNARRAY_INIT;

      compile_input(&vs_inputs[i], false, false, &current);
      compile_input(&vs_inputs[i], false, true, &baseline);

      const unsigned cur_size = util_dynarray_num_elements(&current, uint8_t);
      const unsigned base_size = util_dynarray_num_elements(&baseline, uint8_t);

      CHECK(cur_size > 0 && cur_size == base_size &&
               memcmp(util_dynarray_element(&current, uint8_t, 0),
                      util_dynarray_element(&baseline, uint8_t, 0),
                      cur_size) == 0,
            "%s: the hardware variant (%u vs %u bytes) differs from the "
            "pre-T9 baseline",
            vs_inputs[i].name, cur_size, base_size);

      /* 能力不打开时不多编软件变体：条件对每个输入都为假。 */
      CHECK(!panvk_vs_sidefx_sw_variant_needed(false,
                                               vs_inputs[i].writes_memory),
            "%s: the software variant is compiled without the capability",
            vs_inputs[i].name);

      util_dynarray_fini(&current);
      util_dynarray_fini(&baseline);
   }
}

/* 块在不在循环里。多视图降低把整个函数体包进一个按视图循环的 loop。 */
static bool
block_in_loop(nir_block *block)
{
   for (nir_cf_node *n = &block->cf_node; n != NULL; n = n->parent) {
      if (n->type == nir_cf_node_loop)
         return true;
   }

   return false;
}

/* 用例 6：多视图渲染里，写内存的顶点着色器的副作用按视图、按顶点各执行一次。
 *
 * 输入取开发板的两个着色器：np3（multiview.v0，不写位置）与 multiview.v1（写
 * 位置），都按 gl_ViewIndex 给每个视图一个计数槽，渲染通道的 viewMask 是 0x3。开发板
 * 两条用例走硬件顶点着色器时的失败原文都是"got 4 but expected 3"——硬件为 3 个
 * 顶点的绘制发起了 4 次顶点着色。
 *
 * 做法（panvk_view_index.h）：这种绘制绑直通几何着色器，拆成每个视图一遍，每一遍
 * 派发一次软件变体，网格是（顶点数，实例数，1）。所以软件变体的函数体里副作用要
 * 正好一份、不在按视图的循环里，gl_ViewIndex 读 sysval 里这一遍的视图号；硬件
 * 变体仍做按视图的循环（没有几何链的多视图绘制用它一次画完）。
 */
static void
test_multiview_sidefx_once_per_view(void)
{
   static const unsigned inputs[] = {VS_INPUT_NOPOS_MULTIVIEW,
                                     VS_INPUT_POS_MULTIVIEW};

   for (unsigned n = 0; n < ARRAY_SIZE(inputs); n++) {
      const struct vs_input *in = &vs_inputs[inputs[n]];
      const bool want_position = inputs[n] == VS_INPUT_POS_MULTIVIEW;
      nir_shader *s = spirv_to_nir_for_test(in->words, in->word_count, in->name);

      if (s == NULL)
         continue;

      /* 真实输入：写内存；写不写位置按用例。 */
      const bool writes_position =
         s->info.outputs_written & BITFIELD64_BIT(VARYING_SLOT_POS);

      CHECK(s->info.writes_memory, "multiview sidefx: %s does not write memory",
            in->name);
      CHECK(writes_position == want_position,
            "multiview sidefx: %s writes position %d, want %d", in->name,
            (int)writes_position, (int)want_position);

      /* 写不写位置都绑直通几何着色器，绘制拆成两遍。 */
      CHECK(panvk_vs_passthrough_needed(
               false,
               panvk_vs_sidefx_sw_variant_needed(true, s->info.writes_memory),
               false, false),
            "multiview sidefx: %s does not take the compute path", in->name);
      CHECK(util_bitcount(panvk_gs_view_passes(true, in->view_mask)) == 2,
            "multiview sidefx: %s is not drawn once per view", in->name);

      /* 每一遍的派发网格按顶点数×实例数：3 个顶点、1 个实例是（3，1，1），没有
       * 投机执行多出来的顶点。 */
      unsigned grid[3];

      poly_wg_fold_y(3, 1, grid);
      CHECK(grid[0] == 3 && grid[1] == 1 && grid[2] == 1,
            "multiview sidefx: dispatch grid is (%u, %u, %u), want (3, 1, 1)",
            grid[0], grid[1], grid[2]);

      /* 硬件变体做按视图的循环，软件变体不做。 */
      CHECK(panvk_vs_variant_loops_views(in->view_mask, false),
            "multiview sidefx: the hardware variant does not loop over views");

      const bool sw_loops = panvk_vs_variant_loops_views(in->view_mask, true);

      CHECK(!sw_loops,
            "multiview sidefx: %s: the software variant loops over views, so "
            "one dispatch runs the side effects once per view and the per-view "
            "passes repeat them",
            in->name);
      if (sw_loops) {
         ralloc_free(s);
         continue;
      }

      /* 驱动次序里软件变体的那几步：输出搬临时变量、系统值降成 intrinsic、
       * 存储缓冲访问、视图号。按视图的循环不做（上面判过）。 */
      nir_lower_io_vars_to_temporaries(s, nir_shader_get_entrypoint(s),
                                       nir_var_shader_out);
      nir_lower_system_values(s);
      lower_memory_access_for_test(s);
      (void)panvk_nir_lower_sw_view_index(s, TEST_SYSVAL_BASE,
                                          TEST_VIEW_INDEX_OFFSET);

      unsigned atomics = 0, atomics_in_loop = 0;
      unsigned view_index_loads = 0, view_index_sysvals = 0;

      nir_foreach_function_impl(impl, s) {
         nir_foreach_block(block, impl) {
            nir_foreach_instr(instr, block) {
               if (instr->type != nir_instr_type_intrinsic)
                  continue;

               nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

               switch (intr->intrinsic) {
               case nir_intrinsic_global_atomic:
                  atomics++;
                  atomics_in_loop += block_in_loop(block);
                  break;
               case nir_intrinsic_load_view_index:
                  view_index_loads++;
                  break;
               case nir_intrinsic_load_push_constant:
                  if (nir_intrinsic_base(intr) == TEST_SYSVAL_BASE &&
                      nir_src_is_const(intr->src[0]) &&
                      nir_src_as_uint(intr->src[0]) == TEST_VIEW_INDEX_OFFSET)
                     view_index_sysvals++;
                  break;
               default:
                  break;
               }
            }
         }
      }

      /* 副作用正好一份，不在循环里：一次派发每个顶点执行一次。 */
      CHECK(atomics == 1, "multiview sidefx: %s: %u atomics, want 1", in->name,
            atomics);
      CHECK(atomics_in_loop == 0,
            "multiview sidefx: %s: %u atomic(s) inside a loop, want 0", in->name,
            atomics_in_loop);
      /* 视图号读 sysval，没有留给后端的 load_view_index。 */
      CHECK(view_index_loads == 0,
            "multiview sidefx: %s: %u load_view_index left for the backend",
            in->name, view_index_loads);
      CHECK(view_index_sysvals == 1,
            "multiview sidefx: %s: %u read(s) of the view index sysval, want 1",
            in->name, view_index_sysvals);

      ralloc_free(s);
   }
}

/* 用例 7：子组一项的条件。 */
static void
test_lane_ops_condition(void)
{
   static const bool values[] = {false, true};

   for (unsigned s = 0; s < 2; s++) {
      for (unsigned u = 0; u < 2; u++) {
         const bool needed =
            panvk_vs_lane_ops_sw_variant_needed(values[s], values[u]);

         CHECK(needed == (values[s] && values[u]),
               "lane ops: stage supported %d, uses lane ops %d -> %d",
               values[s], values[u], needed);
      }
   }
}

/* 用例 8：副作用与子组两项合成。四个输入依次是 vertexPipelineStoresAndAtomics、
 * writes_memory、阶段位含该阶段、用了子组运算。 */
static void
test_compute_route(void)
{
   for (unsigned m = 0; m < 16; m++) {
      const bool stores = m & 1;
      const bool writes = (m >> 1) & 1;
      const bool stage = (m >> 2) & 1;
      const bool lanes = (m >> 3) & 1;
      const bool want = (stores && writes) || (stage && lanes);
      const bool route =
         panvk_vs_compute_route_needed(stores, writes, stage, lanes);

      CHECK(route == want,
            "compute route: stores %d, writes %d, stage %d, lanes %d -> %d, "
            "want %d",
            stores, writes, stage, lanes, route, want);

      /* 没有流输出、不是邻接拓扑、下一阶段只有片元段的绘制：编译时多编软件变体
       * 与绘制时绑直通几何着色器都只取决于这一项。 */
      const bool vs_sw = panvk_vs_sw_variant_needed(
         VK_SHADER_STAGE_FRAGMENT_BIT, false, false, route, false);
      const bool tes_sw = panvk_tes_sw_variant_needed(
         VK_SHADER_STAGE_FRAGMENT_BIT, false, false, route);
      const bool bound = panvk_vs_passthrough_needed(false, route, false, false);

      CHECK(vs_sw == want && tes_sw == want && bound == want,
            "compute route: stores %d, writes %d, stage %d, lanes %d -> vertex "
            "sw variant %d, tess eval sw variant %d, passthrough %d, want %d",
            stores, writes, stage, lanes, vs_sw, tes_sw, bound, want);

      /* 绑了直通几何着色器的绘制，软件变体一定编了。 */
      CHECK(!bound || vs_sw,
            "compute route: m=%u binds the passthrough geometry shader without "
            "a software variant",
            m);
   }
}

/* 用例 9 的一种输入：在空的顶点着色器里放一条指令。 */
enum lane_case {
   LANE_REDUCE,
   LANE_BALLOT,
   LANE_READ_FIRST,
   LANE_SUBGROUP_INVOCATION,
   LANE_EQ_MASK,
   LANE_SYSVAL_VAR_INVOCATION,
   LANE_SUBGROUP_SIZE,
   LANE_SYSVAL_VAR_SIZE,
   LANE_NONE,
};

static nir_shader *
build_lane_case(enum lane_case c, const char *name)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_VERTEX, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "lane ops %s", name);
   nir_def *id = nir_load_vertex_id(&b);
   nir_variable *var;

   switch (c) {
   case LANE_REDUCE:
      nir_reduce(&b, id, .reduction_op = nir_op_iadd);
      break;
   case LANE_BALLOT:
      nir_ballot(&b, 4, 32, nir_ieq_imm(&b, id, 0));
      break;
   case LANE_READ_FIRST:
      nir_read_first_invocation(&b, id);
      break;
   case LANE_SUBGROUP_INVOCATION:
      nir_load_subgroup_invocation(&b);
      break;
   case LANE_EQ_MASK:
      nir_load_subgroup_eq_mask(&b, 1, 32);
      break;
   case LANE_SYSVAL_VAR_INVOCATION:
   case LANE_SYSVAL_VAR_SIZE:
      var = nir_variable_create(b.shader, nir_var_system_value, glsl_uint_type(),
                                "sysval");
      var->data.location = c == LANE_SYSVAL_VAR_INVOCATION
                              ? SYSTEM_VALUE_SUBGROUP_INVOCATION
                              : SYSTEM_VALUE_SUBGROUP_SIZE;
      nir_load_var(&b, var);
      break;
   case LANE_SUBGROUP_SIZE:
      nir_load_subgroup_size(&b);
      break;
   case LANE_NONE:
      nir_iadd_imm(&b, id, 1);
      break;
   }

   return b.shader;
}

/* 用例 9：NIR 判断，手工构造的输入。 */
static void
test_lane_ops_nir_cases(void)
{
   static const struct {
      enum lane_case c;
      const char *name;
      bool want;
   } cases[] = {
      {LANE_REDUCE, "reduce", true},
      {LANE_BALLOT, "ballot", true},
      {LANE_READ_FIRST, "read_first_invocation", true},
      {LANE_SUBGROUP_INVOCATION, "load_subgroup_invocation", true},
      {LANE_EQ_MASK, "load_subgroup_eq_mask", true},
      {LANE_SYSVAL_VAR_INVOCATION, "subgroup invocation sysval variable", true},
      {LANE_SUBGROUP_SIZE, "load_subgroup_size", false},
      {LANE_SYSVAL_VAR_SIZE, "subgroup size sysval variable", false},
      {LANE_NONE, "no subgroup operation", false},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      nir_shader *s = build_lane_case(cases[i].c, cases[i].name);
      const bool got = panvk_nir_uses_lane_dependent_subgroup_ops(s);

      CHECK(got == cases[i].want, "lane ops nir: %s -> %d, want %d",
            cases[i].name, got, cases[i].want);

      ralloc_free(s);
   }
}

/* 用例 10：NIR 判断，SPIR-V 输入。 */
static void
test_lane_ops_spirv(void)
{
   nir_shader *s =
      spirv_to_nir_for_test(vs_lane_ops_spv, VS_LANE_OPS_SPV_WORDS, "lane ops");

   if (s != NULL) {
      CHECK(panvk_nir_uses_lane_dependent_subgroup_ops(s),
            "lane ops spirv: subgroupAdd(gl_VertexIndex) is not recognised "
            "after spirv_to_nir");

      /* 驱动判断时系统值已经降成 intrinsic（panvk_preprocess_nir 调
       * nir_lower_system_values），降过之后同样认得出。 */
      nir_lower_system_values(s);
      CHECK(panvk_nir_uses_lane_dependent_subgroup_ops(s),
            "lane ops spirv: subgroupAdd(gl_VertexIndex) is not recognised "
            "after nir_lower_system_values");

      ralloc_free(s);
   }

   for (unsigned i = 0; i < VS_INPUT_COUNT; i++) {
      nir_shader *vs = spirv_to_nir_for_test(vs_inputs[i].words,
                                             vs_inputs[i].word_count,
                                             vs_inputs[i].name);
      if (vs == NULL)
         continue;

      CHECK(!panvk_nir_uses_lane_dependent_subgroup_ops(vs),
            "lane ops spirv: %s has no subgroup operation but is reported as "
            "using one",
            vs_inputs[i].name);

      ralloc_free(vs);
   }
}

int
main(void)
{
   /* SPIR-V 的降低要用 glsl 类型表，进程里用之前先引用一次（驱动在建设备时做） */
   glsl_type_singleton_init_or_ref();

   test_real_inputs();
   fflush(stdout);
   test_sw_variant_condition();
   fflush(stdout);
   test_draw_route();
   fflush(stdout);
   test_multiview_sidefx_once_per_view();
   fflush(stdout);
   test_sw_variant_compiles();
   fflush(stdout);
   test_hardware_variant_unchanged();
   fflush(stdout);
   test_lane_ops_condition();
   test_compute_route();
   test_lane_ops_nir_cases();
   test_lane_ops_spirv();
   fflush(stdout);

   glsl_type_singleton_decref();

   printf("RESULT %s (%d failure(s))\n", failures ? "fail" : "pass", failures);
   return failures ? 1 : 0;
}
