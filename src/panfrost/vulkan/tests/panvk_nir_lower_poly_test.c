/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 几何着色器各段与软件顶点着色器的离线编译单测。
 *
 * 用例来自 GLSL 编好的 SPIR-V（poly_shaders/ 下的 .geom / .vert，命令写在文件头），
 * 经 spirv_to_nir 进 NIR，再走驱动同序的降低（panvk_nir_lower_poly.c 与
 * panvk_nir_lower_gs.c），最后用 pan_shader_compile 按 v10 编一遍。断言四件事：
 *   1. 本测试该降的内部指令降干净了，剩下的只是留给 sysval 的那几条；
 *   2. 拿 sysval 的替身值降掉之后，一条 *_poly 内部指令都不剩；
 *   3. 各段编出非空二进制（静态形状的主 GS 允许为空，见下）；
 *   4. rast 输出修正的字段与流输出写的段判断按设计改过；
 *   5. 软件顶点着色器按驱动的次序降低后，写进顶点输出缓冲的 gl_Position 没做视口
 *      变换。
 *   6. 主体为空的计算着色器编出 0 字节，驱动据此跳过派发，计算调用统计不能跟着
 *      跳过。
 *   7. 软件顶点着色器里逐实例属性的顶点号操作数按掩码换成实例号
 *      （test_sw_vs_instance_attribs，用 vkgeom gs-inst-attr 的顶点着色器）。
 *
 * 驱动里取这些地址与动态状态的是 panvk_lower_sysvals（本测试接上）；这里用固定值
 * 代替，统计地址走驱动同一个算式。离线编译只关心指令没了、编出码，不关心运行时
 * 地址。
 */
// 文档：VK-RAST-FILL

#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "compiler/glsl_types.h"
#include "gallium/include/pipe/p_defines.h"
/* mesa 的 nir_builder.h 有一处缩进告警，与本测无关；这里只关掉这一条 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop
#include "compiler/nir/nir_xfb_info.h"
#include "compiler/spirv/nir_spirv.h"
#include "panfrost/compiler/pan_compiler.h"
#include "panfrost/compiler/pan_nir.h"
#include "panfrost/compiler/pan_nir_poly.h"
#include "util/bitscan.h"
#include "util/format/u_format.h"

#include "poly/geometry.h"
#include "poly/nir/poly_nir.h"
#include "poly/tessellator.h"

#include "panvk_clip_cull.h"
#include "panvk_cmd_gs_params.h"
#include "panvk_nir_lower_gs.h"
#include "panvk_nir_lower_poly.h"
#include "panvk_passthrough_gs.h"
#include "panvk_polygon_mode_gs.h"
#include "panvk_tess.h"
#include "panvk_view_index.h"

#include "poly_shaders/clip_cull_tess_tesc_spv.h"
#include "poly_shaders/clip_cull_tess_tese_spv.h"
#include "poly_shaders/clip_tess_tesc_spv.h"
#include "poly_shaders/clip_tess_tese_spv.h"
#include "poly_shaders/clip_tess_vs_spv.h"
#include "poly_shaders/tess_iso_spv.h"
#include "poly_shaders/tess_iso_xfb_spv.h"
#include "poly_shaders/tess_modes_iso_even_spv.h"
#include "poly_shaders/tess_modes_iso_odd_spv.h"
#include "poly_shaders/tess_modes_iso_point_spv.h"
#include "poly_shaders/tess_modes_quad_even_spv.h"
#include "poly_shaders/tess_modes_quad_odd_spv.h"
#include "poly_shaders/tess_modes_quad_point_spv.h"
#include "poly_shaders/tess_modes_tri_even_spv.h"
#include "poly_shaders/tess_modes_tri_odd_spv.h"
#include "poly_shaders/tess_modes_tri_point_spv.h"
#include "poly_shaders/tess_patch_consts_spv.h"
#include "poly_shaders/tess_patch_spv.h"
#include "poly_shaders/tess_quad_spv.h"
#include "poly_shaders/tess_tesc1_spv.h"
#include "poly_shaders/tess_tesc32_spv.h"
#include "poly_shaders/tess_tesc4_spv.h"
#include "poly_shaders/tess_tesc_barrier_spv.h"
#include "poly_shaders/tess_tesc_neighbors_spv.h"
#include "poly_shaders/tess_tesc_patch_consts_spv.h"
#include "poly_shaders/tess_tesc_patch_spv.h"
#include "poly_shaders/tess_tesc_spv.h"
#include "poly_shaders/tess_tri_spv.h"

#include "poly_shaders/gs_atomic_index_spv.h"
#include "poly_shaders/gs_dynamic_spv.h"
#include "poly_shaders/gs_invocations_spv.h"
#include "poly_shaders/gs_primid_spv.h"
#include "poly_shaders/gs_multistream_spv.h"
#include "poly_shaders/gs_mutable_ssbo_spv.h"
#include "poly_shaders/gs_static_lines_spv.h"
#include "poly_shaders/gs_static_points_spv.h"
#include "poly_shaders/gs_xfb_dynamic_spv.h"
#include "poly_shaders/gs_xfb_static_spv.h"
#include "poly_shaders/gs_sidefx_spv.h"
#include "poly_shaders/gs_sidefx_vkgeom_spv.h"
#include "poly_shaders/fs_stats_spv.h"
#include "poly_shaders/stats_cs_spv.h"
#include "poly_shaders/sw_vs_spv.h"
#include "poly_shaders/inst_vs_vkgeom_spv.h"

#include "poly_shaders/io16_gs_f16_spv.h"
#include "poly_shaders/io16_gs_i16vec4_spv.h"
#include "poly_shaders/io16_tcs_i16_spv.h"
#include "poly_shaders/io16_tes_i16_spv.h"
#include "poly_shaders/io16_vs_f16_spv.h"
#include "poly_shaders/io16_vs_f16vec4_spv.h"
#include "poly_shaders/io16_vs_i16vec2_spv.h"

/* 本开发板的 GPU_ID（arch 10、PROD 0x6、VER 0x700），
 * 编 v10 的架构分支与型号表都用它。 */
#define BOARD_GPU_ID 0xa8670005u
#define GPU_ARCH     10u

static int failures;

/* 断言失败时立刻把消息刷出去：后面的用例可能触发后端的断言而中止，缓冲里的
 * 失败消息会丢。
 */
#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         fflush(stdout);                                                       \
         failures++;                                                           \
      }                                                                        \
   } while (0)

static int
glsl_type_size(const struct glsl_type *type, bool bindless)
{
   return glsl_count_attribute_slots(type, false);
}

/* 打印一段程序的 NIR。核对"没有副作用的几何着色器生成的 NIR 逐字不变"时，用环境
 * 变量 PANVK_TEST_DUMP_NIR 打开，把标准输出重定向到文件后比较两次导出的结果。 */
static void
dump_nir(nir_shader *s, const char *where)
{
   if (s == NULL || getenv("PANVK_TEST_DUMP_NIR") == NULL)
      return;

   printf("=== %s ===\n", where);
   nir_print_shader(s, stdout);
   printf("=== end %s ===\n", where);
   fflush(stdout);
}

static nir_shader *
spirv_to_nir_for_test(const uint32_t *words, unsigned word_count,
                      mesa_shader_stage stage)
{
   struct spirv_to_nir_options opts = {
      .environment = NIR_SPIRV_VULKAN,
   };

   nir_shader *nir = spirv_to_nir(words, word_count, NULL, 0, stage, "main",
                                  &opts,
                                  pan_get_nir_shader_compiler_options(GPU_ARCH));
   CHECK(nir != NULL, "spirv_to_nir returned NULL for %s",
         mesa_shader_stage_name(stage));
   return nir;
}

/* CTS 的 SPIR-V 带函数调用、函数内与私有变量的初值。驱动拿到的 NIR 已经由 Vulkan
 * 运行库内联并去掉这些（vk_nir.c 的 vk_spirv_to_nir），这里照同样的次序做一遍。 */
static void
vk_nir_cleanup_for_test(nir_shader *nir)
{
   nir_lower_variable_initializers(nir, nir_var_function_temp);
   nir_lower_returns(nir);
   nir_inline_functions(nir);
   nir_opt_copy_prop(nir);
   nir_opt_constant_folding(nir);
   nir_opt_deref(nir);
   nir_remove_non_entrypoints(nir);
   nir_lower_variable_initializers(nir, ~0);
   nir_split_var_copies(nir);
   nir_split_per_member_structs(nir);
   nir_remove_dead_variables(nir,
                             nir_var_shader_in | nir_var_shader_out |
                                nir_var_system_value,
                             NULL);
}

static nir_shader *
spirv_to_nir_vk_for_test(const uint32_t *words, unsigned word_count,
                         mesa_shader_stage stage)
{
   nir_shader *nir = spirv_to_nir_for_test(words, word_count, stage);
   if (nir == NULL)
      return NULL;

   vk_nir_cleanup_for_test(nir);
   return nir;
}

/* 记录的指令名是否属于"本测试要降干净的"一类：*_poly 内部指令，以及由 sysval 取得的
 * 两个动态状态。参数缓冲与统计缓冲的地址不算（那几个是 sysval 内容）。 */
static bool
intr_name_interesting(nir_intrinsic_op op, const char **name_out)
{
   const char *name = nir_intrinsic_infos[op].name;
   size_t len = strlen(name);

   if ((len > 5 && !strcmp(name + len - 5, "_poly")) ||
       op == nir_intrinsic_load_provoking_last ||
       op == nir_intrinsic_load_rasterization_stream) {
      *name_out = name;
      return true;
   }

   return false;
}

/* 本测试不降、留给 sysval 取值的五条：参数缓冲与统计缓冲的地址，以及两个动态状态。
 * 各段用到的只是其中一部分，最后要求四条程序合起来把五条都用上。 */
static const char *const sysval_intrinsics[] = {
   "load_vertex_param_buffer_poly",
   "load_geometry_param_buffer_poly",
   "load_stat_query_address_poly",
   "load_provoking_last",
   "load_rasterization_stream",
};

static unsigned sysval_intrinsic_seen[ARRAY_SIZE(sysval_intrinsics)];

/* 断言本测试降完之后只剩上面五条（allow_sysvals 为假表示一条都不许剩）。 */
static void
check_leftover_intrinsics(nir_shader *s, bool allow_sysvals, const char *where)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            const char *name;
            if (!intr_name_interesting(nir_instr_as_intrinsic(instr)->intrinsic,
                                       &name))
               continue;

            bool listed = false;
            for (unsigned i = 0; allow_sysvals && i < ARRAY_SIZE(sysval_intrinsics);
                 i++) {
               if (!strcmp(name, sysval_intrinsics[i])) {
                  sysval_intrinsic_seen[i]++;
                  listed = true;
               }
            }

            CHECK(listed, "%s: intrinsic %s left after lowering", where, name);
         }
      }
   }
}

static void
check_all_sysvals_exercised(void)
{
   for (unsigned i = 0; i < ARRAY_SIZE(sysval_intrinsics); i++) {
      CHECK(sysval_intrinsic_seen[i] > 0,
            "test: no segment uses %s, the four-segment output changed",
            sysval_intrinsics[i]);
   }
}

/* 视口 sysval 的替身。后处理里的视口变换会新生成这两条。 */
static bool
substitute_graphics_sysvals(nir_builder *b, nir_intrinsic_instr *intr,
                            UNUSED void *data)
{
   b->cursor = nir_before_instr(&intr->instr);

   switch (intr->intrinsic) {
   case nir_intrinsic_load_viewport_scale:
      /* 视口变换用的一组比例与偏移，取 1 与 0 即可，编出的码与真实取值同形 */
      nir_def_replace(&intr->def, nir_imm_vec3(b, 1.0f, 1.0f, 1.0f));
      return true;

   case nir_intrinsic_load_viewport_offset:
      nir_def_replace(&intr->def, nir_imm_vec3(b, 0.0f, 0.0f, 0.0f));
      return true;

   default:
      return false;
   }
}

/* 代替驱动里的 panvk_lower_sysvals 与 sysval 接线：离线编译给固定地址与
 * 固定取值。运行时这些值来自图形 sysval 缓冲，写不写内存不影响编出的码。
 * 统计地址用驱动同一个算式（panvk_nir_stat_query_address），所以这里也测到它。 */
static bool
lower_stat_query_for_test(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_stat_query_address_poly)
      return false;

   const uint32_t flags = *(const uint32_t *)data;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def *addr = panvk_nir_stat_query_address(
      b, nir_imm_int64(b, 0x30000000ull), nir_imm_int(b, flags),
      nir_intrinsic_base(intr), nir_imm_int(b, 1));
   nir_def_replace(&intr->def, addr);
   return true;
}

static void
substitute_sysvals_for_test_with(nir_shader *s, uint32_t provoking_last,
                                 uint32_t rasterization_stream)
{
   /* 返回值只表示这一趟有没有改动，这里不看 */
   nir_inline_sysval(s, nir_intrinsic_load_vertex_param_buffer_poly,
                     0x10000000ull);
   nir_inline_sysval(s, nir_intrinsic_load_geometry_param_buffer_poly,
                     0x20000000ull);
   /* 细分的参数缓冲。驱动在绘制时接上 sysval，这里给固定
    * 地址；外壳与域着色器降完之后只剩这一条要驱动的地址。 */
   nir_inline_sysval(s, nir_intrinsic_load_tess_param_buffer_poly,
                     0x40000000ull);
   nir_inline_sysval(s, nir_intrinsic_load_provoking_last, provoking_last);
   nir_inline_sysval(s, nir_intrinsic_load_rasterization_stream,
                     rasterization_stream);
   nir_inline_sysval(s, nir_intrinsic_load_first_vertex, 0);
   nir_inline_sysval(s, nir_intrinsic_load_base_instance, 0);
   nir_inline_sysval(s, nir_intrinsic_load_noperspective_varyings_pan, 0);

   /* 统计的每一位都开，编出的码与运行时全开统计时同形 */
   uint32_t stat_flags = 0x7ff;

   nir_shader_intrinsics_pass(s, lower_stat_query_for_test,
                              nir_metadata_control_flow, &stat_flags);
   nir_shader_intrinsics_pass(s, substitute_graphics_sysvals,
                              nir_metadata_control_flow, NULL);
}

static void
substitute_sysvals_for_test(nir_shader *s)
{
   substitute_sysvals_for_test_with(s, 0, 0);
}

/* 已经做过 pan_postprocess_nir 的程序：替身 sysval 后按 v10 编译。 */
static void
compile_v10_postprocessed(nir_shader *s, bool no_idvs, bool allow_empty,
                          const char *where)
{
   struct pan_compile_inputs inputs = {
      .gpu_id = BOARD_GPU_ID,
      .gpu_variant = 0,
      .no_idvs = no_idvs,
   };
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;

   /* 后处理里的视口变换会新生成取 sysval 的指令，这里再替身一次 */
   substitute_sysvals_for_test(s);
   pan_shader_compile(s, &inputs, &binary, &info);

   unsigned size = util_dynarray_num_elements(&binary, uint8_t);
   /* 静态形状的主 GS 允许为空：poly 的静态拓扑优化会把它整个折掉，绘制时按
    * main == NULL 不派发。
    */
   CHECK(allow_empty || size > 0, "%s: compiled to an empty binary", where);

   /* 设 PANVK_TEST_DUMP_ASM 时打印编出的指令，人工核对操作数用 */
   if (size > 0 && getenv("PANVK_TEST_DUMP_ASM") != NULL) {
      printf("=== asm %s ===\n", where);
      pan_disassemble(stdout, binary.data, size, BOARD_GPU_ID, false);
      printf("=== end asm %s ===\n", where);
      fflush(stdout);
   }

   util_dynarray_fini(&binary);
}

static void
compile_v10(nir_shader *s, bool no_idvs, bool allow_empty, const char *where)
{
   pan_postprocess_nir(s, BOARD_GPU_ID);
   compile_v10_postprocessed(s, no_idvs, allow_empty, where);
}

/* 程序里有几条取视口 sysval 的指令。有就说明做过视口变换。 */
static unsigned
count_viewport_sysvals(nir_shader *s)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_op op = nir_instr_as_intrinsic(instr)->intrinsic;
            if (op == nir_intrinsic_load_viewport_scale ||
                op == nir_intrinsic_load_viewport_offset)
               n++;
         }
      }
   }

   return n;
}

/* 代替驱动里的 panvk_lower_load_vs_input（静态函数）：把 load_input 降成
 * load_attribute_pan(顶点号, 实例号, 偏移)。软件变体要换的就是这两个号。 */
static bool
lower_vs_input_to_attribute(nir_builder *b, nir_intrinsic_instr *intr,
                            UNUSED void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_input)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def *ld = nir_load_attribute_pan(
      b, intr->def.num_components, intr->def.bit_size,
      PAN_ARCH < 9 ? nir_load_raw_vertex_id_pan(b) : nir_load_vertex_id(b),
      nir_load_instance_id(b), nir_get_io_offset_src(intr)->ssa,
      .base = nir_intrinsic_base(intr),
      .component = nir_intrinsic_component(intr),
      .dest_type = nir_intrinsic_dest_type(intr));
   nir_def_replace(&intr->def, ld);
   return true;
}

/* 单测里代替图形 sysval 的推常量位置。驱动传的是 SYSVALS_PUSH_CONST_BASE 与各
 * sysval 的偏移，这些值要按架构编的驱动头才有。实例基数在驱动里是
 * vs_sw.instance_base。 */
#define TEST_SYSVAL_BASE        256u
#define TEST_INSTANCE_BASE_OFFS 72u

struct instance_base_sub {
   uint32_t value;
   unsigned replaced;
};

/* 把取实例基数的那条 load_push_constant 换成常数。 */
static bool
substitute_instance_base(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   struct instance_base_sub *sub = data;

   if (intr->intrinsic != nir_intrinsic_load_push_constant ||
       nir_intrinsic_base(intr) != TEST_SYSVAL_BASE ||
       !nir_src_is_const(intr->src[0]) ||
       nir_src_as_uint(intr->src[0]) != TEST_INSTANCE_BASE_OFFS)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def_replace(&intr->def, nir_imm_int(b, (int32_t)sub->value));
   sub->replaced++;
   return true;
}

/* 驱动的 panvk_nir_lower_vs_sw，实例基数代成 instance_base。返回代掉的条数：
 * 程序用到实例号（行号、gl_InstanceIndex、属性的实例号操作数）时不为 0。 */
static unsigned
lower_vs_sw_for_test_with(nir_shader *vs, uint32_t instance_base)
{
   struct instance_base_sub sub = {.value = instance_base};

   panvk_nir_lower_vs_sw(vs, TEST_SYSVAL_BASE, TEST_INSTANCE_BASE_OFFS);
   nir_shader_intrinsics_pass(vs, substitute_instance_base,
                              nir_metadata_control_flow, &sub);
   return sub.replaced;
}

/* 只派发一次的绘制：实例基数是 0。 */
static void
lower_vs_sw_for_test(nir_shader *vs)
{
   (void)lower_vs_sw_for_test_with(vs, 0);
}

/* 软件顶点着色器的用例：GLSL 的 VS 走驱动的预处理与 I/O 降低，再按
 * panvk_compile_nir 的次序走本测试的降低：后处理（含改输出），再降输入与换号。 */
static void
test_software_vs(void)
{
   nir_shader *vs =
      spirv_to_nir_for_test(sw_vs_spv, SW_VS_SPV_WORDS, MESA_SHADER_VERTEX);
   if (vs == NULL)
      return;

   nir_lower_io_vars_to_temporaries(vs, nir_shader_get_entrypoint(vs),
                                    nir_var_shader_out);
   /* 与 panvk_preprocess_nir 同序：gl_VertexIndex 这类系统值先降成 intrinsic */
   nir_lower_system_values(vs);
   pan_preprocess_nir(vs, BOARD_GPU_ID);
   nir_assign_io_var_locations(vs, nir_var_shader_out);
   nir_lower_io(vs, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);

   /* 驱动的 panvk_compile_nir 调的同一个函数 */
   panvk_nir_postprocess(vs, BOARD_GPU_ID, true);

   /* 写进顶点输出缓冲的 gl_Position 是裁剪坐标，没做
    * 视口变换。 */
   CHECK(count_viewport_sysvals(vs) == 0,
         "sw vs: the vertex output buffer gets a viewport-transformed position");

   nir_shader_intrinsics_pass(vs, lower_vs_input_to_attribute,
                              nir_metadata_control_flow, NULL);
   lower_vs_sw_for_test(vs);

   /* 顶点号、实例号、行号都换过了，只留参数缓冲地址给 sysval */
   check_leftover_intrinsics(vs, true, "sw vs");

   substitute_sysvals_for_test(vs);
   check_leftover_intrinsics(vs, false, "sw vs after sysvals");

   /* 软件变体按 VERTEX 阶段、非 IDVS 编，由 RUN_COMPUTE 派发 */
   compile_v10_postprocessed(vs, true, false, "sw vs");

   ralloc_free(vs);
}

/* vkgeom 的视口（64×64、深度 0～1）：比例 (32, 32, 1)、偏移 (32, 32, 0)，取法见
 * panvk_vX_cmd_draw.c 的视口 sysval。 */
static bool
substitute_vkgeom_viewport(nir_builder *b, nir_intrinsic_instr *intr,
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
   default:
      return false;
   }
}

/* 只写常量 gl_Position 的 VS 走软件变体的降低，读出写进顶点输出缓冲的 4 个分量。
 * driver_order 为真时走驱动的 panvk_nir_postprocess，为假时走 vk-gts-geom.t1 的
 * 次序（先后处理、再改输出）。读不出常量时返回 false。 */
static bool
sw_vs_stored_position(const float pos[4], bool driver_order, float out[4])
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_VERTEX, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "sw vs position");
   nir_shader *s = b.shader;

   nir_store_output(&b, nir_imm_vec4(&b, pos[0], pos[1], pos[2], pos[3]),
                    nir_imm_int(&b, 0), .base = 0, .write_mask = 0xf,
                    .src_type = nir_type_float32,
                    .io_semantics.location = VARYING_SLOT_POS,
                    .io_semantics.num_slots = 1);
   s->info.outputs_written = VARYING_BIT_POS;

   if (driver_order) {
      panvk_nir_postprocess(s, BOARD_GPU_ID, true);
   } else {
      pan_postprocess_nir(s, BOARD_GPU_ID);
      panvk_nir_lower_vs_sw_outputs(s);
   }

   nir_shader_intrinsics_pass(s, substitute_vkgeom_viewport,
                              nir_metadata_control_flow, NULL);
   nir_opt_constant_folding(s);

   /* 后处理可能把 vec4 的写拆成几次，按指令次序（即地址次序）拼回 4 个分量。 */
   unsigned comps = 0;
   bool ok = true;
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_global)
               continue;

            for (unsigned c = 0; c < intr->src[0].ssa->num_components; c++) {
               nir_scalar v = nir_scalar_resolved(intr->src[0].ssa, c);

               if (comps >= 4 || !nir_scalar_is_const(v)) {
                  ok = false;
                  continue;
               }
               out[comps++] = (float)nir_scalar_as_float(v);
            }
         }
      }
   }

   ralloc_free(s);
   return ok && comps == 4;
}

/* 开发板 xfb-streams2 的 0 号流三个顶点读到 (12,12)、
 * (52,12)、(52,52)，后两个的 z 是 0，期望是 (±0.625,±0.625) 的裁剪坐标：读到的是按 vkgeom 视口变换
 * 后的窗口坐标。gs-static 的几何段读到同样的窗口坐标，当裁剪坐标再变换一次就落到
 * 画布外，一个像素都画不上。这里按开发板的三个顶点各走两种次序：错误次序得到开发板读到的
 * 值（w 开发板没打，按变换式是 1/w = 1），正确次序是原值。 */
static void
test_sw_vs_position_board(void)
{
   static const struct {
      float pos[4];
      float board[4];
   } cases[] = {
      {{-0.625f, -0.625f, 0.0f, 1.0f}, {12.0f, 12.0f, 0.0f, 1.0f}},
      {{0.625f, -0.625f, 0.0f, 1.0f}, {52.0f, 12.0f, 0.0f, 1.0f}},
      {{0.625f, 0.625f, 0.0f, 1.0f}, {52.0f, 52.0f, 0.0f, 1.0f}},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      float got[4] = {0};

      CHECK(sw_vs_stored_position(cases[i].pos, true, got),
            "sw vs position %u: no constant store after the driver order", i);
      for (unsigned c = 0; c < 4; c++) {
         CHECK(got[c] == cases[i].pos[c],
               "sw vs position %u component %u: stored %f, want %f", i, c,
               got[c], cases[i].pos[c]);
      }

      CHECK(sw_vs_stored_position(cases[i].pos, false, got),
            "sw vs position %u: no constant store after the old order", i);
      for (unsigned c = 0; c < 4; c++) {
         CHECK(got[c] == cases[i].board[c],
               "sw vs position %u component %u: old order stored %f, the "
               "board read %f",
               i, c, got[c], cases[i].board[c]);
      }
   }
}

/* 逐实例属性掩码在推常量里的位置：单测自定的值，驱动里是图形 sysval 的
 * vs.instance_attribs（SYSVALS_PUSH_CONST_BASE 与它的偏移）。 */
#define TEST_INSTANCE_MASK_OFFS 68u

/* 把取掩码的那条 load_push_constant 换成常数。 */
static bool
substitute_instance_mask(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_push_constant ||
       nir_intrinsic_base(intr) != TEST_SYSVAL_BASE ||
       !nir_src_is_const(intr->src[0]) ||
       nir_src_as_uint(intr->src[0]) != TEST_INSTANCE_MASK_OFFS)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def_replace(&intr->def, nir_imm_int(b, *(const uint32_t *)data));
   return true;
}

/* 程序里的 load_attribute_pan，按出现次序最多取 max 条。 */
static unsigned
collect_attribute_loads(nir_shader *s, nir_intrinsic_instr **out, unsigned max)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_load_attribute_pan)
               continue;

            if (n < max)
               out[n] = intr;
            n++;
         }
      }
   }

   return n;
}

/* 降低前的软件顶点着色器：与 test_software_vs 同一套前处理，再降输入、换号。
 * SPIR-V 按 Vulkan 运行库的次序转成 NIR（spirv_to_nir_vk_for_test）：gl_PerVertex
 * 拆成逐成员的变量，outputs_written 与驱动一致，只含真正写到的槽；不拆时整个块
 * 占 POS 起的 4 个槽，顶点输出缓冲的列偏移与驱动不同。 */
static nir_shader *
sw_vs_lowered_with(const uint32_t *spv, unsigned words, uint32_t instance_base)
{
   nir_shader *vs = spirv_to_nir_vk_for_test(spv, words, MESA_SHADER_VERTEX);
   if (vs == NULL)
      return NULL;

   nir_lower_io_vars_to_temporaries(vs, nir_shader_get_entrypoint(vs),
                                    nir_var_shader_out);
   nir_lower_system_values(vs);
   pan_preprocess_nir(vs, BOARD_GPU_ID);

   /* 与驱动（panvk_vX_shader.c 编顶点着色器的那一段）相同：属性的驱动位置就是
    * 它的 location，load_attribute_pan 的 base 因此是属性号。这里的 SPIR-V 没经
    * 运行时改成 VERT_ATTRIB_GENERIC0 起的编号，location 直接是 0、1。 */
   nir_foreach_shader_in_variable(var, vs) {
      var->data.driver_location =
         var->data.location >= VERT_ATTRIB_GENERIC0
            ? var->data.location - VERT_ATTRIB_GENERIC0
            : var->data.location;
   }

   nir_assign_io_var_locations(vs, nir_var_shader_out);
   nir_lower_io(vs, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);
   /* 驱动在 panvk_lower_nir 的末尾收集一次，outputs_written 在该处算出来；改输出
    * （poly_nir_lower_vs_before_gs）按它算顶点输出缓冲里的列偏移。 */
   nir_shader_gather_info(vs, nir_shader_get_entrypoint(vs));
   panvk_nir_postprocess(vs, BOARD_GPU_ID, true);
   nir_shader_intrinsics_pass(vs, lower_vs_input_to_attribute,
                              nir_metadata_control_flow, NULL);
   (void)lower_vs_sw_for_test_with(vs, instance_base);
   return vs;
}

/* 只派发一次的绘制：实例基数是 0。 */
static nir_shader *
sw_vs_lowered(const uint32_t *spv, unsigned words)
{
   return sw_vs_lowered_with(spv, words, 0);
}

/* 软件顶点着色器的逐实例属性：每条 load_attribute_pan 的顶点号操作数按掩码换成
 * 实例号。用例是 vkgeom gs-inst-attr 的顶点着色器（inst_vs.vert 编出的 SPIR-V 原样
 * 拷来）：位置与颜色两个属性都取自按实例前进的 0 号绑定。
 *
 * 掩码按真实输入各代一遍：0x3 是开发板 gs-inst-attr 的顶点输入（两个属性都按
 * 实例，第 2 个实例起取不到自己那一项），0x0 是同一个着色器配按顶点前进的绑定，
 * 0x1 只换位置。代进常数、折叠之后，置位的属性的顶点号操作数就是实例号操作数，
 * 没置位的保持原顶点号；最后按 v10、非 IDVS 编一遍。 */
static void
test_sw_vs_instance_attribs(void)
{
   nir_shader *vs = sw_vs_lowered(inst_vs_vkgeom_spv, INST_VS_VKGEOM_SPV_WORDS);
   if (vs == NULL)
      return;

   nir_intrinsic_instr *before[4];
   const unsigned n_before = collect_attribute_loads(vs, before, 4);
   nir_def *old_vertex[4];

   CHECK(n_before == 2, "inst vs: %u attribute loads, want 2 (a_pos, a_col)",
         n_before);
   for (unsigned i = 0; i < n_before && i < 4; i++)
      old_vertex[i] = before[i]->src[0].ssa;

   CHECK(panvk_nir_lower_vs_sw_instance_attribs(vs, TEST_SYSVAL_BASE,
                                                TEST_INSTANCE_MASK_OFFS),
         "inst vs: the instance attribute pass made no progress");

   /* 每条的顶点号操作数都成了 bcsel(条件, 实例号操作数, 原顶点号) */
   nir_intrinsic_instr *after[4];
   const unsigned n_after = collect_attribute_loads(vs, after, 4);

   CHECK(n_after == n_before, "inst vs: %u attribute loads after the pass, "
         "want %u", n_after, n_before);
   for (unsigned i = 0; i < n_after && i < 4 && i < n_before; i++) {
      nir_alu_instr *sel = nir_def_as_alu_or_null(after[i]->src[0].ssa);

      CHECK(sel != NULL && sel->op == nir_op_bcsel &&
               sel->src[1].src.ssa == after[i]->src[1].ssa &&
               sel->src[2].src.ssa == old_vertex[i],
            "inst vs attribute load %u: vertex operand is not "
            "bcsel(mask bit, instance, vertex)", i);
   }
   dump_nir(vs, "sw vs instance attribs");

   static const struct {
      uint32_t mask;
      bool swapped[2]; /* 按属性号：a_pos（0 号属性）、a_col（1 号属性） */
      const char *what;
   } masks[] = {
      {0x3, {true, true}, "vkgeom gs-inst-attr (both per-instance)"},
      {0x0, {false, false}, "per-vertex binding"},
      {0x1, {true, false}, "only a_pos per-instance"},
   };

   for (unsigned m = 0; m < ARRAY_SIZE(masks); m++) {
      nir_shader *s = nir_shader_clone(NULL, vs);
      uint32_t mask = masks[m].mask;

      nir_shader_intrinsics_pass(s, substitute_instance_mask,
                                 nir_metadata_control_flow, &mask);
      /* 两个操作数各自从 load_global_invocation_id 取 y 分量，CSE 之后才是同一个
       * 值；条件代成常数后 bcsel 由代数化简折掉 */
      bool progress;
      do {
         progress = false;
         progress |= nir_opt_copy_prop(s);
         progress |= nir_opt_constant_folding(s);
         progress |= nir_opt_algebraic(s);
         progress |= nir_opt_cse(s);
         progress |= nir_opt_dce(s);
      } while (progress);

      nir_intrinsic_instr *ld[4];
      const unsigned n = collect_attribute_loads(s, ld, 4);
      uint32_t seen = 0;

      CHECK(n == 2, "%s: %u attribute loads after folding, want 2",
            masks[m].what, n);
      for (unsigned i = 0; i < n && i < 2; i++) {
         const unsigned attrib =
            pan_res_handle_get_index(nir_intrinsic_base(ld[i]));
         const bool same = ld[i]->src[0].ssa == ld[i]->src[1].ssa;

         CHECK(attrib < 2, "%s: attribute load %u has attribute %u",
               masks[m].what, i, attrib);
         if (attrib >= 2)
            continue;

         seen |= 1u << attrib;
         CHECK(same == masks[m].swapped[attrib],
               "%s: attribute %u vertex operand %s the instance operand",
               masks[m].what, attrib, same ? "is" : "is not");
      }
      CHECK(seen == 0x3, "%s: attribute loads cover attributes 0x%x, want 0x3",
            masks[m].what, seen);

      dump_nir(s, masks[m].what);
      compile_v10_postprocessed(s, true, false, masks[m].what);
      ralloc_free(s);
   }

   ralloc_free(vs);
}

static void
inject_global_store(nir_shader *s)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(s);
   nir_builder b = nir_builder_create(impl);

   b.cursor = nir_before_block(nir_start_block(impl));
   nir_store_global(&b, nir_imm_int(&b, 1), nir_imm_int64(&b, 0x1000),
                    .write_mask = 0x1);
}

/* 插一条全局原子。used 为真时结果被另一条写用到，用来核对"结果被用到的原子不包进
 * 条件"。 */
static void
inject_global_atomic(nir_shader *s, bool used)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(s);
   nir_builder b = nir_builder_create(impl);

   b.cursor = nir_before_block(nir_start_block(impl));
   nir_def *res = nir_global_atomic(&b, 32, nir_imm_int64(&b, 0x2000),
                                    nir_imm_int(&b, 1),
                                    .atomic_op = nir_atomic_op_iadd);

   if (used) {
      nir_store_global(&b, res, nir_imm_int64(&b, 0x3000), .write_mask = 0x1);
   }
}

/* if 的条件是 load_shader_output_pan & 1：guard_rast_writes_impl 写的形式。 */
static bool
if_tests_position_stage(nir_if *nif)
{
   nir_scalar cond = nir_scalar_resolved(nif->condition.ssa, 0);

   /* nir_i2b 在 NIR 里是 ne(x, 0)。 */
   if (nir_scalar_is_alu(cond) && nir_scalar_alu_op(cond) == nir_op_ine) {
      nir_scalar rhs = nir_scalar_chase_alu_src(cond, 1);

      if (nir_scalar_is_const(rhs) && nir_scalar_as_uint(rhs) == 0)
         cond = nir_scalar_chase_alu_src(cond, 0);
   }

   if (!nir_scalar_is_alu(cond) || nir_scalar_alu_op(cond) != nir_op_iand)
      return false;

   bool load_stage = false;
   bool imm_one = false;

   for (unsigned i = 0; i < 2; i++) {
      nir_scalar src = nir_scalar_chase_alu_src(cond, i);

      if (nir_scalar_is_intrinsic(src) &&
          nir_scalar_intrinsic_op(src) == nir_intrinsic_load_shader_output_pan)
         load_stage = true;
      else if (nir_scalar_is_const(src) && nir_scalar_as_uint(src) == 1)
         imm_one = true;
   }

   return load_stage && imm_one;
}

/* 主 GS 的整段越界线程条件：iand(ult(x, 网格.x), ult(y, 网格.y))，网格是从几何参数
 * 缓冲读来的两个 32 位字（panvk_nir_guard_poly_threads）。网格是运行时读的值，不是
 * 编译时常量：直接绘制时 CPU 填，间接绘制与细分接几何着色器时 setup 内核在 GPU 上
 * 填。主 GS 里应用的写套在这层条件里，每次调用恰好执行一遍，两种绘制相同。 */
static bool
if_tests_thread_grid(nir_if *nif)
{
   nir_scalar cond = nir_scalar_resolved(nif->condition.ssa, 0);

   if (!nir_scalar_is_alu(cond) || nir_scalar_alu_op(cond) != nir_op_iand)
      return false;

   for (unsigned i = 0; i < 2; i++) {
      nir_scalar src = nir_scalar_chase_alu_src(cond, i);

      if (!nir_scalar_is_alu(src) || nir_scalar_alu_op(src) != nir_op_ult)
         return false;

      /* 网格的两个分量经 mov 取出，要先越过 mov。 */
      nir_scalar grid = nir_scalar_chase_movs(nir_scalar_chase_alu_src(src, 1));
      if (!nir_scalar_is_intrinsic(grid) ||
          nir_scalar_intrinsic_op(grid) != nir_intrinsic_load_global_constant ||
          grid.def->num_components != 2)
         return false;
   }

   return true;
}

/* 这条指令外面是否套着条件满足 guard 的 if。 */
static bool
in_guard_scope(nir_block *block, bool (*guard)(nir_if *))
{
   if (guard == NULL)
      return false;

   for (nir_cf_node *n = block->cf_node.parent; n != NULL; n = n->parent) {
      if (n->type == nir_cf_node_if && guard(nir_cf_node_as_if(n)))
         return true;
   }

   return false;
}

/* 测试侧的分类与 poly 的 strip_app_side_effect 一致：原子按结果有没有被用到
 * 分两类，其余写（存储缓冲写、图像写）算一类。 */
static bool
is_atomic_op(nir_intrinsic_op op)
{
   switch (op) {
   case nir_intrinsic_deref_atomic:
   case nir_intrinsic_deref_atomic_swap:
   case nir_intrinsic_ssbo_atomic:
   case nir_intrinsic_ssbo_atomic_swap:
   case nir_intrinsic_global_atomic:
   case nir_intrinsic_global_atomic_swap:
   case nir_intrinsic_image_atomic:
   case nir_intrinsic_image_atomic_swap:
   case nir_intrinsic_image_deref_atomic:
   case nir_intrinsic_image_deref_atomic_swap:
   case nir_intrinsic_bindless_image_atomic:
   case nir_intrinsic_bindless_image_atomic_swap:
      return true;

   default:
      return false;
   }
}

struct write_stats {
   unsigned store, store_guarded;
   unsigned atomic_unused, atomic_unused_guarded;
   unsigned atomic_used, atomic_used_guarded;
};

/* 数 rast 里的内存写，按类分开，并数其中被 guard 套住的条数。 */
static void
count_rast_writes(nir_shader *s, bool (*guard)(nir_if *),
                  struct write_stats *st)
{
   memset(st, 0, sizeof(*st));

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (!nir_intrinsic_writes_external_memory(intr))
               continue;

            bool guarded = in_guard_scope(block, guard);

            if (is_atomic_op(intr->intrinsic)) {
               if (list_is_empty(&intr->def.uses)) {
                  st->atomic_unused++;
                  st->atomic_unused_guarded += guarded;
               } else {
                  st->atomic_used++;
                  st->atomic_used_guarded += guarded;
               }
            } else {
               st->store++;
               st->store_guarded += guarded;
            }
         }
      }
   }
}

/* 这条写是不是 poly 自己的：主 GS 写输出索引缓冲用的是 store_global，地址由几何参数
 * 里的指针算出，不是常数。用例里应用的写要么是 SPIR-V 描述符形式（store_deref、
 * image_deref_store、deref_atomic、store_ssbo 等），要么是 inject_global_* 插的常数
 * 地址的 store_global / global_atomic，与 poly 的写分得开。 */
static bool
is_poly_index_store(nir_intrinsic_instr *intr)
{
   return intr->intrinsic == nir_intrinsic_store_global &&
          !nir_src_is_const(intr->src[1]);
}

/* 数一段程序里应用的内存写（不算 poly 自己的输出索引缓冲写），按类分开，并数其中
 * 被 guard 套住的条数。分类同 count_rast_writes。 */
static void
count_app_writes(nir_shader *s, bool (*guard)(nir_if *), struct write_stats *st)
{
   memset(st, 0, sizeof(*st));

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (!nir_intrinsic_writes_external_memory(intr) ||
                is_poly_index_store(intr))
               continue;

            bool guarded = in_guard_scope(block, guard);

            if (is_atomic_op(intr->intrinsic)) {
               if (list_is_empty(&intr->def.uses)) {
                  st->atomic_unused++;
                  st->atomic_unused_guarded += guarded;
               } else {
                  st->atomic_used++;
                  st->atomic_used_guarded += guarded;
               }
            } else {
               st->store++;
               st->store_guarded += guarded;
            }
         }
      }
   }
}

/* 一段程序里写外部内存的指令总条数，含 poly 自己的写。rast 里没有流输出时应为 0。 */
static unsigned
count_external_writes(nir_shader *s)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_intrinsic_writes_external_memory(
                   nir_instr_as_intrinsic(instr)))
               n++;
         }
      }
   }

   return n;
}

/* 数 rast 里的 store_global，以及不在位置段条件里的条数。 */
static void
count_global_stores(nir_shader *s, unsigned *total, unsigned *unguarded)
{
   *total = 0;
   *unguarded = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic ||
                nir_instr_as_intrinsic(instr)->intrinsic !=
                   nir_intrinsic_store_global)
               continue;

            (*total)++;

            bool guarded = false;

            for (nir_cf_node *n = block->cf_node.parent; n != NULL;
                 n = n->parent) {
               if (n->type == nir_cf_node_if &&
                   if_tests_position_stage(nir_cf_node_as_if(n)))
                  guarded = true;
            }

            if (!guarded)
               (*unguarded)++;
         }
      }
   }
}

static uint64_t
collect_store_output_mask(nir_shader *s)
{
   uint64_t mask = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic == nir_intrinsic_store_output) {
               mask |= BITFIELD64_BIT(
                  nir_intrinsic_io_semantics(intr).location);
            }
         }
      }
   }

   return mask;
}

/* rast 输出修正：槽数、base 编号、分量类型，层号与图元号只留 .x。io16 是几何着色器
 * 原来写 16 位的槽，这些槽的分量类型是 16 位（panvk_io16_rast_src_type）。 */
static void
check_rast_outputs_io16(nir_shader *s, struct panvk_io16_slots io16)
{
   uint64_t mask = collect_store_output_mask(s);

   CHECK(s->info.outputs_written == mask,
         "rast: outputs_written 0x%" PRIx64 " does not match stores 0x%" PRIx64,
         s->info.outputs_written, mask);

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_output)
               continue;

            nir_io_semantics sem = nir_intrinsic_io_semantics(intr);
            unsigned expected_base =
               util_bitcount64(mask & BITFIELD64_MASK(sem.location));
            bool scalar_int = sem.location == VARYING_SLOT_LAYER ||
                              sem.location == VARYING_SLOT_VIEWPORT ||
                              sem.location == VARYING_SLOT_PRIMITIVE_ID;

            CHECK(sem.num_slots == 1, "rast: location %u has %u slots",
                  sem.location, sem.num_slots);
            CHECK(nir_intrinsic_base(intr) == expected_base,
                  "rast: location %u base %u, want %u", sem.location,
                  nir_intrinsic_base(intr), expected_base);
            const nir_alu_type want_type =
               panvk_io16_rast_src_type(sem.location, io16);

            CHECK(nir_intrinsic_src_type(intr) == want_type &&
                     nir_src_bit_size(intr->src[0]) ==
                        nir_alu_type_get_type_size(want_type),
                  "rast: location %u has the wrong src_type", sem.location);
            CHECK(scalar_int == (want_type == nir_type_uint32),
                  "rast: location %u is typed as a scalar integer slot",
                  sem.location);

            if (scalar_int) {
               CHECK(intr->num_components == 1,
                     "rast: scalar location %u has %u components", sem.location,
                     intr->num_components);
            }
         }
      }
   }
}

static void
check_rast_outputs(nir_shader *s)
{
   const struct panvk_io16_slots none = {0, 0};

   check_rast_outputs_io16(s, none);
}

/* 带副作用的用例该有几条哪一类写。分类见 count_rast_writes。 */
struct write_want {
   unsigned store, atomic_unused, atomic_used;
};

/* 一个几何着色器用例：按驱动的次序预处理，交给 panvk_nir_lower_gs 拆四段，
 * 逐段检查、替身、编译。want_shape 是 poly 应选出的形状，want_mode 是拆段后的
 * 输出图元：驱动按它选 TILER_FLAGS 的 draw_mode 与线宽。
 * 静态拓扑优化把带拆成列表时，线带会分解成 LINES。want_writes 非空表示这个着色器写
 * 内存：这些写全部留在主 GS 里、套在主 GS 的越界线程条件里，rast 里一条都不剩。
 *
 * 主 GS、count、pre-GS 是计算程序，rast 是 IDVS 的硬件 VS。不写内存的静态形状，
 * 主 GS 允许编出空二进制（见 compile_v10）。
 */
static void
test_gs_case(const uint32_t *spv, unsigned words, const char *name,
             enum poly_gs_shape want_shape, enum mesa_prim want_mode,
             bool want_xfb, bool want_multistream,
             const struct write_want *want_writes)
{
   nir_shader *gs = spirv_to_nir_for_test(spv, words, MESA_SHADER_GEOMETRY);
   if (gs == NULL)
      return;

   /* 与 vk_nir.c 同序：Vulkan 运行库收顶点/几何/细分读的流输出信息 */
   nir_shader_gather_xfb_info(gs);

   /* 与 panvk_preprocess_nir / panfrost_gs_prepare_nir 同序。系统值先降成
    * intrinsic（gl_PrimitiveIDIn → load_primitive_id），poly 认这些；
    * I/O 降低在 panvk_nir_lower_gs 里做（nir_lower_gs_io）。
    */
   nir_lower_system_values(gs);
   pan_preprocess_nir(gs, BOARD_GPU_ID);
   pan_nir_lower_texture_early(gs, BOARD_GPU_ID);

   struct panvk_gs_nir segs;
   bool lowered = panvk_nir_lower_gs(gs, &segs);

   CHECK(lowered, "%s: panvk_nir_lower_gs failed", name);
   if (!lowered) {
      ralloc_free(gs);
      return;
   }

   CHECK(segs.info.shape == want_shape, "%s: shape %u, want %u", name,
         segs.info.shape, want_shape);
   CHECK(segs.info.mode == want_mode, "%s: output mode %u, want %u", name,
         segs.info.mode, want_mode);
   CHECK(segs.rast != NULL && segs.pre != NULL,
         "%s: poly did not create the rast and pre-GS programs", name);
   CHECK(segs.info.xfb == want_xfb, "%s: xfb %d, want %d", name, segs.info.xfb,
         want_xfb);
   CHECK(segs.info.multistream == want_multistream,
         "%s: multistream %d, want %d", name, segs.info.multistream,
         want_multistream);

   /* 数量不固定时才有 count 段；带流输出且有 count 段时要前缀和 */
   CHECK((segs.count != NULL) == (segs.info.count_words > 0),
         "%s: count segment %p with count_words %u", name, (void *)segs.count,
         segs.info.count_words);
   CHECK(segs.info.prefix_sum == (want_xfb && segs.info.count_words > 0),
         "%s: prefix_sum %d with xfb %d and count_words %u", name,
         segs.info.prefix_sum, want_xfb, segs.info.count_words);

   if (segs.rast == NULL || segs.pre == NULL) {
      ralloc_free(segs.count);
      ralloc_free(segs.rast);
      ralloc_free(segs.pre);
      ralloc_free(gs);
      return;
   }

   check_rast_outputs(segs.rast);

   /* 核对"没有副作用（或没有子组运算）的几何着色器生成的 NIR 逐字不变"时打开
    * PANVK_TEST_DUMP_NIR，比较两次导出。三段都导出。 */
   char where[96];

   dump_nir(segs.rast, name);
   snprintf(where, sizeof(where), "%s main", name);
   dump_nir(gs, where);
   snprintf(where, sizeof(where), "%s count", name);
   dump_nir(segs.count, where);

   /* 带流输出时 rast 的每个 store_global 都只在位置段运行；没有流输出时 rast 不写 */
   unsigned stores, unguarded;
   count_global_stores(segs.rast, &stores, &unguarded);
   if (want_xfb) {
      CHECK(stores > 0 && unguarded == 0,
            "%s: %u of %u rast global stores are not wrapped in the "
            "position stage test",
            name, unguarded, stores);
   } else {
      CHECK(stores == 0,
            "%s: rast has %u global stores without transform feedback", name,
            stores);
   }

   /* 几何着色器自己的内存写只在主 GS 里执行：rast 段会按输出顶点重新执行，IDVS 还
    * 可能被 GPU 整次重新执行，写放在那里会重复。主 GS 里每条写都套在越界线程条件
    * 里，结果被用到的原子原样保留。逐条核对，不抽样。
    */
   struct write_stats w;
   if (want_writes != NULL) {
      count_app_writes(gs, if_tests_thread_grid, &w);
      CHECK(w.store == want_writes->store &&
               w.atomic_unused == want_writes->atomic_unused &&
               w.atomic_used == want_writes->atomic_used,
            "%s: the main GS has %u stores, %u unused and %u used atomics, "
            "want %u, %u and %u",
            name, w.store, w.atomic_unused, w.atomic_used, want_writes->store,
            want_writes->atomic_unused, want_writes->atomic_used);
      CHECK(w.store_guarded == w.store &&
               w.atomic_unused_guarded == w.atomic_unused &&
               w.atomic_used_guarded == w.atomic_used,
            "%s: main GS writes outside the thread grid test: %u of %u stores, "
            "%u of %u unused atomics, %u of %u used atomics",
            name, w.store - w.store_guarded, w.store,
            w.atomic_unused - w.atomic_unused_guarded, w.atomic_unused,
            w.atomic_used - w.atomic_used_guarded, w.atomic_used);
   }

   /* rast：应用的写一条都不剩，有没有副作用都一样。流输出写是 poly 自己的，地址
    * 不是常数，不算。 */
   count_app_writes(segs.rast, NULL, &w);
   CHECK(w.store == 0 && w.atomic_unused == 0 && w.atomic_used == 0,
         "%s: rast keeps %u stores, %u unused and %u used atomics of the "
         "application",
         name, w.store, w.atomic_unused, w.atomic_used);
   if (!want_xfb) {
      CHECK(count_external_writes(segs.rast) == 0,
            "%s: rast writes memory without transform feedback", name);
   }

   /* 各段剩下的应当只是参数与统计缓冲的地址，以及两个动态状态 */
   const bool static_shape = segs.info.shape != POLY_GS_SHAPE_DYNAMIC_INDEXED;

   /* 带副作用的用例走 SPIR-V 的描述符写（store_deref 这类），离线编译要先运行驱动的
    * 描述符降低，而它要设备。这类用例只核对 NIR 的形态；同样几类写在驱动里降到
    * store_global 之后的样子由 test_gs_sidefx_global 编一遍。
    */
   const bool compilable = want_writes == NULL;

   check_leftover_intrinsics(gs, true, name);
   substitute_sysvals_for_test(gs);
   check_leftover_intrinsics(gs, false, name);
   if (compilable)
      compile_v10(gs, false, static_shape, name);

   if (segs.count != NULL) {
      check_leftover_intrinsics(segs.count, true, "gs count");
      substitute_sysvals_for_test(segs.count);
      check_leftover_intrinsics(segs.count, false, "gs count after sysvals");
      if (compilable)
         compile_v10(segs.count, false, false, "gs count");
   }

   check_leftover_intrinsics(segs.pre, true, "pre-gs");
   substitute_sysvals_for_test(segs.pre);
   check_leftover_intrinsics(segs.pre, false, "pre-gs after sysvals");
   if (compilable)
      compile_v10(segs.pre, false, false, "pre-gs");

   /* rast 是 poly 新建的，编译前再预处理一遍（与驱动同序） */
   pan_preprocess_nir(segs.rast, BOARD_GPU_ID);

   check_leftover_intrinsics(segs.rast, true, "gs rast");
   substitute_sysvals_for_test(segs.rast);
   check_leftover_intrinsics(segs.rast, false, "gs rast after sysvals");
   if (compilable)
      compile_v10(segs.rast, false, false, "gs rast");

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(gs);
}

/* 人为插存储与原子，核对位置段判断包住了该包的、没包用到结果的原子。 */
static void
test_rast_write_guard(void)
{
   nir_shader *gs = spirv_to_nir_for_test(gs_dynamic_spv, GS_DYNAMIC_SPV_WORDS,
                                          MESA_SHADER_GEOMETRY);
   if (gs == NULL)
      return;

   nir_lower_system_values(gs);
   pan_preprocess_nir(gs, BOARD_GPU_ID);
   pan_nir_lower_texture_early(gs, BOARD_GPU_ID);

   struct panvk_gs_nir segs;
   CHECK(panvk_nir_lower_gs(gs, &segs), "guard: panvk_nir_lower_gs failed");

   if (segs.rast != NULL) {
      unsigned stores, unguarded;
      struct write_stats w;

      count_global_stores(segs.rast, &stores, &unguarded);
      CHECK(stores == 0,
            "guard: rast has %u global stores before one is injected", stores);

      inject_global_store(segs.rast);
      inject_global_atomic(segs.rast, false /* result unused */);
      inject_global_atomic(segs.rast, true /* result used */);

      panvk_nir_guard_rast_writes(segs.rast);

      count_global_stores(segs.rast, &stores, &unguarded);
      CHECK(stores == 2 && unguarded == 0,
            "guard: %u of %u global stores are not wrapped in the stage test",
            unguarded, stores);

      /* 注入的两条原子都写同一个地址，用到结果的那条同时传入了另一条写，两条都在
       * 同一次注入里。这里只核对位置段判断覆盖了哪几条。 */
      count_rast_writes(segs.rast, if_tests_position_stage, &w);
      CHECK(w.atomic_unused == 1 && w.atomic_unused_guarded == 1,
            "guard: %u of %u unused atomics are not wrapped in the stage test",
            w.atomic_unused - w.atomic_unused_guarded, w.atomic_unused);
      CHECK(w.atomic_used == 1 && w.atomic_used_guarded == 0,
            "guard: the atomic whose result is used is wrapped in the stage "
            "test (%u of %u)",
            w.atomic_used_guarded, w.atomic_used);
   }

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(gs);
}

/* 驱动把描述符写降成 store_global / global_atomic 之后才交给 poly（panvk_lower_nir
 * 的 nir_lower_explicit_io）。这里直接往 SPIR-V 的几何着色器里插这几类写，走同一套
 * 降低与编译：核对写都在主 GS 里、rast 里没有，并确认各段编得出码。
 */
static void
test_gs_sidefx_global(void)
{
   nir_shader *gs = spirv_to_nir_for_test(gs_dynamic_spv, GS_DYNAMIC_SPV_WORDS,
                                          MESA_SHADER_GEOMETRY);
   if (gs == NULL)
      return;

   nir_lower_system_values(gs);
   pan_preprocess_nir(gs, BOARD_GPU_ID);
   pan_nir_lower_texture_early(gs, BOARD_GPU_ID);

   inject_global_store(gs);
   inject_global_atomic(gs, false /* result unused */);
   inject_global_atomic(gs, true /* result used */);

   struct panvk_gs_nir segs;
   CHECK(panvk_nir_lower_gs(gs, &segs),
         "sidefx global: panvk_nir_lower_gs failed");

   if (segs.rast == NULL) {
      CHECK(false, "sidefx global: poly did not create the rast program");
      return;
   }

   struct write_stats w;

   /* 主 GS：插的存储一条、结果没用到的原子一条、结果被用到的原子一条连同它传入的
    * 存储一条，都在越界线程条件里。 */
   count_app_writes(gs, if_tests_thread_grid, &w);
   CHECK(w.store == 2 && w.store_guarded == 2 && w.atomic_unused == 1 &&
            w.atomic_unused_guarded == 1 && w.atomic_used == 1 &&
            w.atomic_used_guarded == 1,
         "sidefx global: main GS writes %u/%u stores, %u/%u unused and %u/%u "
         "used atomics inside the thread grid test, want 2/2, 1/1 and 1/1",
         w.store_guarded, w.store, w.atomic_unused_guarded, w.atomic_unused,
         w.atomic_used_guarded, w.atomic_used);

   /* rast：没有流输出，一条写都不剩。 */
   CHECK(count_external_writes(segs.rast) == 0,
         "sidefx global: rast keeps %u memory writes",
         count_external_writes(segs.rast));

   substitute_sysvals_for_test(gs);
   compile_v10(gs, false, false, "sidefx global main");

   substitute_sysvals_for_test(segs.pre);
   compile_v10(segs.pre, false, false, "sidefx global pre");

   pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
   substitute_sysvals_for_test(segs.rast);
   compile_v10(segs.rast, false, false, "sidefx global rast");

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(gs);
}

/* 一段程序里有没有地址为常数 addr 的写（store_global 取源 1，global_atomic 取源 0）。
 * 用来认出 inject_global_* 插的那几条。 */
static unsigned
count_writes_at(nir_shader *s, nir_intrinsic_op op, uint64_t addr)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != op)
               continue;

            nir_src *a =
               &intr->src[op == nir_intrinsic_store_global ? 1 : 0];
            if (nir_src_is_const(*a) && nir_src_as_uint(*a) == addr)
               n++;
         }
      }
   }

   return n;
}

/* 几何着色器的写每次调用只执行一遍，与 IDVS 被 GPU 重新执行几遍无关：写全部留在
 * 主 GS（计算作业，每次调用恰好一遍），rast 里一条都不剩。四种形状各一份：
 *
 * - 动态形状：主 GS 本来就派发，写与输出索引缓冲的写在同一段。
 * - 三种静态形状：主 GS 原来被 poly 折成空程序、驱动不派发。写留下以后主 GS 不再为空，
 *   驱动按二进制非空派发（csf/panvk_vX_cmd_gs.c 的 cmd_gs_launch_compute），所以这里
 *   要求编出的二进制非空。
 *
 * 间接绘制与直接绘制用同一份程序，区别只在网格由谁填：主 GS 的越界线程条件读几何参数
 * 缓冲里的网格（if_tests_thread_grid），间接绘制时由 setup 内核在 GPU 上填，写照样
 * 每次调用一遍。
 *
 * 每个用例插一条存储（地址 0x1000）与一条结果被用到的原子（地址 0x2000，结果写到
 * 0x3000）。几何着色器实例化（invocations）由 poly 改成循环，循环展开后每份调用各有
 * 一组写，三条的条数按份数成倍、彼此相等。
 */
static void
test_gs_writes_in_main_only(void)
{
   static const struct {
      const uint32_t *spv;
      unsigned words;
      const char *name;
      enum poly_gs_shape want_shape;
   } cases[] = {
      {gs_dynamic_spv, GS_DYNAMIC_SPV_WORDS, "writes in main dynamic",
       POLY_GS_SHAPE_DYNAMIC_INDEXED},
      {gs_static_lines_spv, GS_STATIC_LINES_SPV_WORDS,
       "writes in main static lines", POLY_GS_SHAPE_STATIC_PER_INSTANCE},
      {gs_invocations_spv, GS_INVOCATIONS_SPV_WORDS,
       "writes in main invocations", POLY_GS_SHAPE_STATIC_PER_PRIM},
      {gs_multistream_spv, GS_MULTISTREAM_SPV_WORDS,
       "writes in main multistream", POLY_GS_SHAPE_STATIC_INDEXED},
   };

   for (unsigned c = 0; c < ARRAY_SIZE(cases); c++) {
      const char *name = cases[c].name;
      nir_shader *gs = spirv_to_nir_for_test(cases[c].spv, cases[c].words,
                                             MESA_SHADER_GEOMETRY);
      if (gs == NULL)
         continue;

      nir_lower_system_values(gs);
      pan_preprocess_nir(gs, BOARD_GPU_ID);
      pan_nir_lower_texture_early(gs, BOARD_GPU_ID);
      inject_global_store(gs);
      inject_global_atomic(gs, true /* result used */);

      struct panvk_gs_nir segs;
      bool lowered = panvk_nir_lower_gs(gs, &segs);
      CHECK(lowered && segs.rast != NULL, "%s: panvk_nir_lower_gs failed",
            name);
      if (!lowered || segs.rast == NULL) {
         ralloc_free(gs);
         continue;
      }

      CHECK(segs.info.shape == cases[c].want_shape, "%s: shape %u, want %u",
            name, segs.info.shape, cases[c].want_shape);

      /* 主 GS：三条写都在，且都在越界线程条件里。 */
      const unsigned st1 =
         count_writes_at(gs, nir_intrinsic_store_global, 0x1000);
      const unsigned at2 =
         count_writes_at(gs, nir_intrinsic_global_atomic, 0x2000);
      const unsigned st3 =
         count_writes_at(gs, nir_intrinsic_store_global, 0x3000);
      CHECK(at2 > 0 && st1 == at2 && st3 == at2,
            "%s: the main GS has %u, %u and %u of the injected store, atomic "
            "and result store, want the same non-zero count",
            name, st1, at2, st3);

      struct write_stats w;
      count_app_writes(gs, if_tests_thread_grid, &w);
      CHECK(w.store == 2 * at2 && w.store_guarded == w.store &&
               w.atomic_used == at2 && w.atomic_used_guarded == at2,
            "%s: main GS writes outside the thread grid test: %u of %u "
            "stores, %u of %u used atomics",
            name, w.store - w.store_guarded, w.store,
            w.atomic_used - w.atomic_used_guarded, w.atomic_used);

      /* rast：一条写都不剩（这几份着色器都不带流输出）。 */
      const unsigned rast_writes = count_external_writes(segs.rast);
      CHECK(rast_writes == 0, "%s: rast keeps %u memory writes", name,
            rast_writes);

      /* 各段按 v10 编一遍；主 GS 不许为空，静态形状也一样。 */
      substitute_sysvals_for_test(gs);
      compile_v10(gs, false, false, name);

      pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
      substitute_sysvals_for_test(segs.rast);
      compile_v10(segs.rast, false, false, name);

      ralloc_free(segs.count);
      ralloc_free(segs.rast);
      ralloc_free(segs.pre);
      ralloc_free(gs);
   }
}

/* 下面三个函数是驱动描述符降低的镜像（panvk_lower_nir）：v10 上存储缓冲与 uniform
 * 缓冲的地址格式是 vec2_index_32bit_offset，访问降成 load_ubo、load_ssbo、store_ssbo、
 * ssbo_atomic 与 ssbo_atomic_swap，不是 store_global。驱动的描述符降低要设备对象，这里把资源句柄
 * 换成常数：指令的形态与驱动相同，运行时的句柄取值不影响拆段。 */
static nir_shader *
spirv_to_nir_v10_buffers_for_test(const uint32_t *words, unsigned word_count,
                                  mesa_shader_stage stage)
{
   const struct spirv_to_nir_options opts = {
      .environment = NIR_SPIRV_VULKAN,
      .ubo_addr_format = nir_address_format_vec2_index_32bit_offset,
      .ssbo_addr_format = nir_address_format_vec2_index_32bit_offset,
      .phys_ssbo_addr_format = nir_address_format_64bit_global,
   };

   nir_shader *nir = spirv_to_nir(words, word_count, NULL, 0, stage, "main",
                                  &opts,
                                  pan_get_nir_shader_compiler_options(GPU_ARCH));
   CHECK(nir != NULL, "spirv_to_nir returned NULL for %s",
         mesa_shader_stage_name(stage));
   if (nir == NULL)
      return NULL;

   vk_nir_cleanup_for_test(nir);
   return nir;
}

static bool
lower_buffer_descriptor_for_test(nir_builder *b, nir_intrinsic_instr *intr,
                                 UNUSED void *data)
{
   b->cursor = nir_before_instr(&intr->instr);

   switch (intr->intrinsic) {
   case nir_intrinsic_vulkan_resource_index: {
      /* 驱动的 build_res_index：（资源句柄，数组下标，数组上限）。资源句柄的高 8 位
       * 是资源表号，集合 n 在第 n + 1 张表，第 0 张是驱动集。 */
      const uint32_t handle = ((nir_intrinsic_desc_set(intr) + 1) << 24) |
                              nir_intrinsic_binding(intr);

      nir_def_replace(&intr->def,
                      nir_vec3(b, nir_imm_int(b, handle), intr->src[0].ssa,
                               nir_imm_int(b, 0)));
      return true;
   }

   case nir_intrinsic_load_vulkan_descriptor: {
      /* 驱动的 build_buffer_addr_for_res_index：（资源句柄，数组下标，偏移 0）。 */
      nir_def *res = intr->src[0].ssa;

      nir_def_replace(&intr->def,
                      nir_vec3(b, nir_channel(b, res, 0), nir_channel(b, res, 1),
                               nir_imm_int(b, 0)));
      return true;
   }

   default:
      return false;
   }
}

/* 驱动的 valhall_pack_buf_idx：后端要的缓冲下标是一个标量。 */
static bool
pack_buffer_index_for_test(nir_builder *b, nir_intrinsic_instr *intr,
                           UNUSED void *data)
{
   unsigned index_src;

   switch (intr->intrinsic) {
   case nir_intrinsic_load_ubo:
   case nir_intrinsic_load_ssbo:
   case nir_intrinsic_ssbo_atomic:
   case nir_intrinsic_ssbo_atomic_swap:
      index_src = 0;
      break;

   case nir_intrinsic_store_ssbo:
      index_src = 1;
      break;

   default:
      return false;
   }

   nir_def *index = intr->src[index_src].ssa;
   if (index->num_components == 1)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_src_rewrite(&intr->src[index_src],
                   nir_iadd(b, nir_channel(b, index, 0),
                            nir_channel(b, index, 1)));
   return true;
}

static void
lower_buffer_access_for_test(nir_shader *s)
{
   nir_shader_intrinsics_pass(s, lower_buffer_descriptor_for_test,
                              nir_metadata_control_flow, NULL);
   nir_lower_explicit_io(s, nir_var_mem_ssbo | nir_var_mem_ubo,
                         nir_address_format_vec2_index_32bit_offset);
   nir_shader_intrinsics_pass(s, pack_buffer_index_for_test,
                              nir_metadata_control_flow, NULL);
}

/* 一段程序里写应用存储缓冲的指令条数：存储缓冲写、原子比较交换、其余原子。 */
struct ssbo_write_counts {
   unsigned stores, swaps, atomics;
};

static struct ssbo_write_counts
count_ssbo_writes(nir_shader *s)
{
   struct ssbo_write_counts n = {0, 0, 0};

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            switch (nir_instr_as_intrinsic(instr)->intrinsic) {
            case nir_intrinsic_store_ssbo:
               n.stores++;
               break;

            case nir_intrinsic_ssbo_atomic_swap:
               n.swaps++;
               break;

            case nir_intrinsic_ssbo_atomic:
               n.atomics++;
               break;

            default:
               break;
            }
         }
      }
   }

   return n;
}

/* 几何着色器的内存写只能执行一遍，执行的是主 GS；rast 段与 count 段是另几遍执行，
 * 里面不能留应用的写。
 *
 * 输入是 CTS dEQP-VK.binding_model.mutable_descriptor.single.storage_buffer.*.geom 的
 * 几何着色器（开发板实测：30 条都是 "expected 2 and found 1"）。它先用原子比较交换把
 * 输出缓冲从 0 换成 1，换成功的那一次调用读存储缓冲、把读到的值写回、核对通过再给
 * 输出缓冲加 1。两段里都留着这几条写时，先执行的一段把输出缓冲换成 1，后执行的
 * 一段每次调用都换不成功，加 1 没有执行，输出缓冲停在 1。三条写只留在主 GS 里时，
 * 比较交换、写回与加 1 在同一遍里执行，输出缓冲为 2。
 */
static void
test_gs_mutable_ssbo(void)
{
   const char *name = "gs mutable ssbo";
   nir_shader *gs = spirv_to_nir_v10_buffers_for_test(
      gs_mutable_ssbo_spv, GS_MUTABLE_SSBO_SPV_WORDS, MESA_SHADER_GEOMETRY);
   if (gs == NULL)
      return;

   nir_lower_system_values(gs);
   pan_preprocess_nir(gs, BOARD_GPU_ID);
   pan_nir_lower_texture_early(gs, BOARD_GPU_ID);
   lower_buffer_access_for_test(gs);

   /* 拆段之前：存储缓冲写、比较交换、加 1 各一条。这一条核对的是用例的前提：访问
    * 确实降成了 v10 驱动里的 store_ssbo、ssbo_atomic_swap 与 ssbo_atomic 形态。 */
   struct ssbo_write_counts n = count_ssbo_writes(gs);
   CHECK(n.stores == 1 && n.swaps == 1 && n.atomics == 1,
         "%s: %u store_ssbo, %u ssbo_atomic_swap and %u ssbo_atomic before the "
         "split, want 1 of each",
         name, n.stores, n.swaps, n.atomics);

   struct panvk_gs_nir segs;
   bool lowered = panvk_nir_lower_gs(gs, &segs);

   CHECK(lowered, "%s: panvk_nir_lower_gs failed", name);
   if (!lowered || segs.rast == NULL || segs.pre == NULL) {
      CHECK(!lowered, "%s: poly did not create the rast and pre-GS programs",
            name);
      ralloc_free(gs);
      return;
   }

   dump_nir(gs, "gs mutable ssbo main");
   dump_nir(segs.rast, "gs mutable ssbo rast");

   /* 主 GS：三条写都在，且都在越界线程条件里。 */
   n = count_ssbo_writes(gs);
   CHECK(n.stores == 1 && n.swaps == 1 && n.atomics == 1,
         "%s: the main GS has %u store_ssbo, %u ssbo_atomic_swap and %u "
         "ssbo_atomic, want 1 of each",
         name, n.stores, n.swaps, n.atomics);

   struct write_stats w;

   count_app_writes(gs, if_tests_thread_grid, &w);
   CHECK(w.store == 1 && w.store_guarded == 1 && w.atomic_unused == 1 &&
            w.atomic_unused_guarded == 1 && w.atomic_used == 1 &&
            w.atomic_used_guarded == 1,
         "%s: main GS writes outside the thread grid test: %u of %u stores, "
         "%u of %u unused atomics, %u of %u used atomics",
         name, w.store - w.store_guarded, w.store,
         w.atomic_unused - w.atomic_unused_guarded, w.atomic_unused,
         w.atomic_used - w.atomic_used_guarded, w.atomic_used);

   /* rast 段：应用的写一条都不剩。 */
   n = count_ssbo_writes(segs.rast);
   CHECK(n.stores == 0 && n.swaps == 0 && n.atomics == 0,
         "%s: the rast program keeps %u store_ssbo, %u ssbo_atomic_swap and "
         "%u ssbo_atomic; IDVS may run them again",
         name, n.stores, n.swaps, n.atomics);
   CHECK(count_external_writes(segs.rast) == 0,
         "%s: rast keeps %u memory writes", name,
         count_external_writes(segs.rast));

   /* 形状仍是动态：发出顶点在比较交换的分支之后，poly 判形状时分支汇合处还留着
    * 两边取值相同的 phi（主 GS 的 NIR 里可以看到），数不出常数个索引。主 GS 既写
    * 输出索引缓冲、又执行应用的写。 */
   CHECK(segs.info.shape == POLY_GS_SHAPE_DYNAMIC_INDEXED,
         "%s: shape %u, want the dynamic shape", name, segs.info.shape);

   substitute_sysvals_for_test(gs);
   compile_v10(gs, false, false, "gs mutable ssbo main");

   /* 这个着色器每次调用发出的数量固定，没有 count 段。count 段的去写由
    * test_gs_count_segment_writes 核对。 */
   CHECK(segs.count == NULL && segs.info.count_words == 0,
         "%s: count program %p with count_words %u, want none", name,
         (void *)segs.count, segs.info.count_words);

   substitute_sysvals_for_test(segs.pre);
   compile_v10(segs.pre, false, false, "gs mutable ssbo pre");

   pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
   substitute_sysvals_for_test(segs.rast);
   compile_v10(segs.rast, false, false, "gs mutable ssbo rast");

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(gs);
}

/* 往几何着色器开头插一段与 test_gs_mutable_ssbo 的着色器同形态的存储缓冲访问：原子
 * 比较交换把一个字从 0 换成 1，换成功的调用写存储缓冲，再给那个字原子加 1（结果没有
 * 使用者）。三条指令都不影响发出的顶点数。 */
static void
inject_guarded_ssbo_write(nir_shader *s)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(s);
   nir_builder b = nir_builder_at(nir_before_impl(impl));
   nir_def *out_buf = nir_imm_int(&b, 2 << 24);
   nir_def *data_buf = nir_imm_int(&b, 1 << 24);
   nir_def *zero = nir_imm_int(&b, 0);
   nir_def *one = nir_imm_int(&b, 1);

   nir_def *flag = nir_ssbo_atomic_swap(&b, 32, out_buf, zero, zero, one,
                                        .atomic_op = nir_atomic_op_cmpxchg);

   nir_push_if(&b, nir_ieq_imm(&b, flag, 0));
   nir_store_ssbo(&b, nir_imm_int(&b, 0x5a), data_buf, zero, .write_mask = 0x1,
                  .align_mul = 4);
   nir_pop_if(&b, NULL);

   nir_ssbo_atomic(&b, 32, out_buf, zero, one, .atomic_op = nir_atomic_op_iadd);
}

/* count 段是同一个几何着色器的又一遍执行，只用来数每个输入图元发出多少顶点与图元；
 * 带流输出或打开几何、裁剪统计的绘制才派发它。里面留着应用的内存写时，这种绘制里
 * 应用的写多执行一遍；写由原子比较交换保护时，count 段先换成功，主 GS 的每次调用都
 * 换不成功。
 *
 * count 段只在发出的数量不是常数时存在。test_gs_mutable_ssbo 的着色器每次调用发出
 * 的数量固定，没有 count 段，所以这里取发出数量随输入变的两份着色器（不带与带流输出
 * 各一份），往里插与那份着色器同形态的三条存储缓冲访问。带流输出的一份有前缀和，
 * poly 自己的数量写是 store_global；不带的一份是 global_atomic。
 */
static void
test_gs_count_strips_writes(const uint32_t *spv, unsigned words,
                            const char *name, bool want_prefix_sum)
{
   nir_shader *gs = spirv_to_nir_for_test(spv, words, MESA_SHADER_GEOMETRY);
   if (gs == NULL)
      return;

   nir_shader_gather_xfb_info(gs);
   nir_lower_system_values(gs);
   pan_preprocess_nir(gs, BOARD_GPU_ID);
   pan_nir_lower_texture_early(gs, BOARD_GPU_ID);
   inject_guarded_ssbo_write(gs);

   struct panvk_gs_nir segs;
   bool lowered = panvk_nir_lower_gs(gs, &segs);

   CHECK(lowered, "%s: panvk_nir_lower_gs failed", name);
   CHECK(!lowered || (segs.count != NULL && segs.rast != NULL),
         "%s: poly did not create the count and rast programs (count_words %u)",
         name, segs.info.count_words);
   if (!lowered || segs.count == NULL || segs.rast == NULL) {
      ralloc_free(gs);
      return;
   }

   dump_nir(segs.count, name);

   /* count 段与 rast 段：应用的写一条都不剩。主 GS：三条都在。 */
   struct ssbo_write_counts n = count_ssbo_writes(segs.count);
   CHECK(n.stores == 0 && n.swaps == 0 && n.atomics == 0,
         "%s: the count program keeps %u store_ssbo, %u ssbo_atomic_swap and "
         "%u ssbo_atomic; draws that dispatch it run them once more",
         name, n.stores, n.swaps, n.atomics);

   n = count_ssbo_writes(gs);
   CHECK(n.stores == 1 && n.swaps == 1 && n.atomics == 1,
         "%s: the main GS has %u store_ssbo, %u ssbo_atomic_swap and %u "
         "ssbo_atomic, want 1 of each",
         name, n.stores, n.swaps, n.atomics);

   n = count_ssbo_writes(segs.rast);
   CHECK(n.stores == 0 && n.swaps == 0 && n.atomics == 0,
         "%s: the rast program keeps %u store_ssbo, %u ssbo_atomic_swap and "
         "%u ssbo_atomic",
         name, n.stores, n.swaps, n.atomics);

   /* poly 自己的数量写还在：每个 count 字一条。 */
   const nir_intrinsic_op count_op = want_prefix_sum
                                        ? nir_intrinsic_store_global
                                        : nir_intrinsic_global_atomic;
   unsigned count_writes = 0;

   nir_foreach_function_impl(impl, segs.count) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_instr_as_intrinsic(instr)->intrinsic == count_op)
               count_writes++;
         }
      }
   }

   CHECK(segs.info.prefix_sum == want_prefix_sum &&
            segs.info.count_words > 0 &&
            count_writes == segs.info.count_words,
         "%s: %u %s for %u count words (prefix_sum %d, want %d), want one per "
         "count word",
         name, count_writes, nir_intrinsic_infos[count_op].name,
         segs.info.count_words, segs.info.prefix_sum, want_prefix_sum);

   substitute_sysvals_for_test(segs.count);
   compile_v10(segs.count, false, false, name);

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(gs);
}

/* 一段程序里某种 intrinsic 的条数。 */
static unsigned
count_intrinsics(nir_shader *s, nir_intrinsic_op op)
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

/* rast 里 location 那个输出的 x 分量：*found 为是否写了这个输出，返回值为 x 分量
 * 是否是编译时常量。 */
static bool
rast_output_x_is_const(nir_shader *s, gl_varying_slot location, bool *found)
{
   bool is_const = false;

   *found = false;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_output ||
                nir_intrinsic_io_semantics(intr).location != location)
               continue;

            *found = true;
            is_const = nir_scalar_is_const(
               nir_scalar_resolved(intr->src[0].ssa, 0));
         }
      }
   }

   return is_const;
}

/* 主 GS 里把结果写进转交区的 store_global：写的值是一条 op 指令的结果。返回这种写
 * 的条数；每条结果只该写一次，addrs 收各条写的地址，核对互不相同。 */
static unsigned
count_result_stores(nir_shader *s, nir_intrinsic_op op, nir_def **addrs,
                    unsigned max)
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
            if (value->type != nir_instr_type_intrinsic ||
                nir_instr_as_intrinsic(value)->intrinsic != op)
               continue;

            if (n < max)
               addrs[n] = intr->src[1].ssa;
            n++;
         }
      }
   }

   return n;
}

static unsigned
count_atomic_result_stores(nir_shader *s, nir_def **addrs, unsigned max)
{
   return count_result_stores(s, nir_intrinsic_ssbo_atomic, addrs, max);
}

/* 几何着色器把原子的返回值经输出交给片元着色器时，rast 段的输出要是主 GS 那一遍
 * 原子的返回值，不能是常量。
 *
 * 输入是开发板单条重新运行 dEQP-VK.glsl.opaque_type_indexing.atomic_counter.
 * uniform_geometry 的 qpa 日志里的几何着色器原文（poly_shaders/gs_atomic_index.spvasm）：
 * 对 counter[index0..3] 各做一次 atomicAdd(…, 1)，返回值写到 location 0～3 的 flat
 * 输出。开发板实测：rast 把四个原子都换成 0 时，64 次调用的返回值全是 0
 * （"Duplicate result value from counter 0. Value 0 found 64 times."）。
 *
 * 核对：
 *   1. poly 给出每次调用 4 个字的转交区（四条 32 位原子，都不在循环里）。
 *   2. 主 GS：四条原子都在，每条的返回值各写进转交区一次，四个地址互不相同。
 *   3. rast：一条原子、一条内存写都不剩，换成四条读转交区的 load_global；四个输出
 *      的 x 分量不是常量。
 *   4. 不打开转交（gallium 驱动的调用方式）时 poly 的行为不变：没有转交区，rast 的
 *      四个输出是常量 0。
 */
static void
test_gs_atomic_result(void)
{
   const char *name = "gs atomic result";
   static const gl_varying_slot outputs[] = {
      VARYING_SLOT_VAR0, VARYING_SLOT_VAR1, VARYING_SLOT_VAR2,
      VARYING_SLOT_VAR3,
   };
   nir_shader *gs = spirv_to_nir_v10_buffers_for_test(
      gs_atomic_index_spv, GS_ATOMIC_INDEX_SPV_WORDS, MESA_SHADER_GEOMETRY);
   if (gs == NULL)
      return;

   nir_lower_system_values(gs);
   pan_preprocess_nir(gs, BOARD_GPU_ID);
   pan_nir_lower_texture_early(gs, BOARD_GPU_ID);
   lower_buffer_access_for_test(gs);

   CHECK(count_intrinsics(gs, nir_intrinsic_ssbo_atomic) == 4,
         "%s: %u ssbo_atomic before the split, want 4", name,
         count_intrinsics(gs, nir_intrinsic_ssbo_atomic));

   /* 不打开转交的一份：从同一份输入克隆，直接交给 poly。 */
   nir_shader *gs_off = nir_shader_clone(NULL, gs);

   struct panvk_gs_nir segs;
   bool lowered = panvk_nir_lower_gs(gs, &segs);
   CHECK(lowered && segs.rast != NULL, "%s: panvk_nir_lower_gs failed", name);
   if (!lowered || segs.rast == NULL) {
      ralloc_free(gs_off);
      ralloc_free(gs);
      return;
   }

   dump_nir(gs, "gs atomic result main");
   dump_nir(segs.rast, "gs atomic result rast");

   CHECK(segs.info.atomic_result_words == 4,
         "%s: %u atomic result words per call, want 4", name,
         segs.info.atomic_result_words);

   /* 主 GS */
   nir_def *addrs[8] = {NULL};
   const unsigned stores = count_atomic_result_stores(gs, addrs, 8);
   CHECK(count_intrinsics(gs, nir_intrinsic_ssbo_atomic) == 4 && stores == 4,
         "%s: the main GS has %u ssbo_atomic and %u result stores, want 4 "
         "and 4",
         name, count_intrinsics(gs, nir_intrinsic_ssbo_atomic), stores);
   for (unsigned i = 0; i < MIN2(stores, 8); i++) {
      for (unsigned j = i + 1; j < MIN2(stores, 8); j++) {
         CHECK(addrs[i] != addrs[j],
               "%s: result stores %u and %u share one address", name, i, j);
      }
   }

   /* rast */
   CHECK(count_intrinsics(segs.rast, nir_intrinsic_ssbo_atomic) == 0 &&
            count_external_writes(segs.rast) == 0,
         "%s: rast keeps %u ssbo_atomic and %u memory writes", name,
         count_intrinsics(segs.rast, nir_intrinsic_ssbo_atomic),
         count_external_writes(segs.rast));

   pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
   dump_nir(segs.rast, "gs atomic result rast preprocessed");

   CHECK(count_intrinsics(segs.rast, nir_intrinsic_load_global) == 4,
         "%s: rast has %u load_global, want 4 (one per atomic result)", name,
         count_intrinsics(segs.rast, nir_intrinsic_load_global));

   for (unsigned i = 0; i < ARRAY_SIZE(outputs); i++) {
      bool found;
      const bool is_const = rast_output_x_is_const(segs.rast, outputs[i], &found);

      CHECK(found && !is_const,
            "%s: rast output %s found %d, constant %d; want the atomic result "
            "read back",
            name, gl_varying_slot_name_for_stage(outputs[i],
                                                 MESA_SHADER_GEOMETRY),
            found, is_const);
   }

   substitute_sysvals_for_test(gs);
   compile_v10(gs, false, false, "gs atomic result main");

   substitute_sysvals_for_test(segs.rast);
   compile_v10(segs.rast, false, false, "gs atomic result rast");

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(gs);

   /* 不打开转交 */
   const struct poly_gs_debug off = {0};
   nir_shader *count_off = NULL, *rast_off = NULL, *pre_off = NULL;
   struct poly_gs_info info_off;

   panvk_nir_lower_gs_io(gs_off);
   lowered = poly_nir_lower_gs(gs_off, &count_off, &rast_off, &pre_off,
                               &info_off, &off);
   CHECK(lowered && rast_off != NULL, "%s: poly_nir_lower_gs (off) failed",
         name);

   if (lowered && rast_off != NULL) {
      CHECK(info_off.atomic_result_words == 0,
            "%s: %u atomic result words with forwarding off, want 0", name,
            info_off.atomic_result_words);

      pan_preprocess_nir(rast_off, BOARD_GPU_ID);
      CHECK(count_intrinsics(rast_off, nir_intrinsic_load_global) == 0,
            "%s: rast reads %u words with forwarding off, want 0", name,
            count_intrinsics(rast_off, nir_intrinsic_load_global));

      for (unsigned i = 0; i < ARRAY_SIZE(outputs); i++) {
         bool found;
         const bool is_const =
            rast_output_x_is_const(rast_off, outputs[i], &found);

         CHECK(found && is_const,
               "%s: forwarding off: rast output %u found %d, constant %d; want "
               "the constant 0",
               name, i, found, is_const);
      }
   }

   ralloc_free(count_off);
   ralloc_free(rast_off);
   ralloc_free(pre_off);
   ralloc_free(gs_off);
}

/*
 * 几何着色器里子组运算结果的转交。
 *
 * 主 GS 是 64×1×1 工作组的计算作业，rast 是 IDVS 的位置段，同一次调用在两边落在
 * 不同的子组与通道上：rast 重算的 ballot、reduce 与主 GS 不同。poly 照原子返回值的
 * 做法，主 GS 在子组运算之后把结果写进转交区，rast 换成读回的值；原子与子组运算共用
 * 一个序号，字数相加，合计不超过 POLY_GS_ATOMIC_RESULT_MAX_WORDS（poly_nir_lower_gs.c
 * 里是 1024，这里照抄）。count 段与主 GS 的调用到通道的映射相同，不转交。
 */
#define LANE_TEST_LOOP_CALLS 32
#define LANE_TEST_MAX_WORDS  1024

/* 有没有一个 phi 的某个来源是"这个 phi + step"：主 GS 的转交序号是循环头的 phi，
 * 回边上的值是它加上每转一次转交的字数。 */
static bool
has_phi_step(nir_shader *s, uint64_t step)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_phi(phi, block) {
            nir_foreach_phi_src(src, phi) {
               nir_instr *instr = nir_def_instr(src->src.ssa);
               if (instr->type != nir_instr_type_alu)
                  continue;

               nir_alu_instr *alu = nir_instr_as_alu(instr);
               if (alu->op != nir_op_iadd)
                  continue;

               for (unsigned i = 0; i < 2; i++) {
                  if (alu->src[i].src.ssa == &phi->def &&
                      nir_src_is_const(alu->src[1 - i].src) &&
                      nir_src_as_uint(alu->src[1 - i].src) == step)
                     return true;
               }
            }
         }
      }
   }

   return false;
}

/* rast 里有没有"序号超出每次调用的字数时取 0"的判断：atomic_result_slot 的
 * seq_ok 写成 nir_ule_imm(seq + words, words_per_call)，即 uge(words_per_call, …)。 */
static bool
has_seq_bound(nir_shader *s, uint64_t words_per_call)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_alu)
               continue;

            nir_alu_instr *alu = nir_instr_as_alu(instr);
            if (alu->op == nir_op_uge && nir_src_is_const(alu->src[0].src) &&
                nir_src_as_uint(alu->src[0].src) == words_per_call)
               return true;
         }
      }
   }

   return false;
}

/* rast 里读回 comps 个 32 位分量的值：if 的 phi，一边是 load_global，另一边是常量 0
 * （地址不合法时取 0）。返回这种 phi 的个数。 */
static unsigned
count_readback_phis(nir_shader *s, unsigned comps)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_phi(phi, block) {
            if (phi->def.num_components != comps || phi->def.bit_size != 32)
               continue;

            bool load = false, zero = false;

            nir_foreach_phi_src(src, phi) {
               nir_instr *instr = nir_def_instr(src->src.ssa);

               if (instr->type == nir_instr_type_intrinsic &&
                   nir_instr_as_intrinsic(instr)->intrinsic ==
                      nir_intrinsic_load_global)
                  load = true;
               else if (instr->type == nir_instr_type_load_const &&
                        nir_src_is_const(src->src) &&
                        nir_const_value_as_uint(
                           nir_instr_as_load_const(instr)->value[0], 32) == 0)
                  zero = true;
            }

            if (load && zero)
               n++;
         }
      }
   }

   return n;
}

struct lane_reduce_inject {
   nir_def *keep;
   nir_def *sum;
};

static bool
replace_primitive_id(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   struct lane_reduce_inject *st = data;

   if (intr->intrinsic != nir_intrinsic_load_primitive_id ||
       &intr->def == st->keep)
      return false;

   nir_def_replace(&intr->def, st->sum);
   return true;
}

/* 把几何着色器里读 gl_PrimitiveIDIn 的地方换成 subgroupAdd(gl_PrimitiveIDIn)：入口处
 * 读一次图元号、做一次 reduce，其余的读都换成这个和。 */
static void
inject_primid_reduce(nir_shader *s)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(s);
   nir_builder b = nir_builder_at(nir_before_impl(impl));
   struct lane_reduce_inject st;

   st.keep = nir_load_primitive_id(&b);
   st.sum = nir_reduce(&b, st.keep, .reduction_op = nir_op_iadd);

   nir_shader_intrinsics_pass(s, replace_primitive_id, nir_metadata_control_flow,
                              &st);
}

static void
free_segs(struct panvk_gs_nir *segs)
{
   ralloc_free(segs->count);
   ralloc_free(segs->rast);
   ralloc_free(segs->pre);
}

/* 用例 1：gs_primid 的输出改成 subgroupAdd(gl_PrimitiveIDIn)，发三个顶点。
 *   - 每次调用 1 个字；
 *   - 主 GS：reduce 留着，结果写进转交区一次；
 *   - rast：reduce 换成一次读回（load_global），一条 reduce 都不剩；
 *   - count 段：数量固定，没有 count 段；有的话里面没有转交写。
 */
static void
test_gs_lane_result_reduce(void)
{
   const char *name = "gs lane reduce";
   nir_shader *gs = spirv_to_nir_for_test(gs_primid_spv, GS_PRIMID_SPV_WORDS,
                                          MESA_SHADER_GEOMETRY);
   if (gs == NULL)
      return;

   nir_lower_system_values(gs);
   pan_preprocess_nir(gs, BOARD_GPU_ID);
   pan_nir_lower_texture_early(gs, BOARD_GPU_ID);
   inject_primid_reduce(gs);

   CHECK(count_intrinsics(gs, nir_intrinsic_reduce) == 1,
         "%s: %u reduce before the split, want 1", name,
         count_intrinsics(gs, nir_intrinsic_reduce));

   struct panvk_gs_nir segs;
   bool lowered = panvk_nir_lower_gs(gs, &segs);
   CHECK(lowered && segs.rast != NULL, "%s: panvk_nir_lower_gs failed", name);
   if (!lowered || segs.rast == NULL) {
      ralloc_free(gs);
      return;
   }

   CHECK(segs.info.atomic_result_words == 1,
         "%s: %u result words per call, want 1", name,
         segs.info.atomic_result_words);

   nir_def *addrs[2];
   const unsigned stores = count_result_stores(gs, nir_intrinsic_reduce, addrs, 2);
   CHECK(count_intrinsics(gs, nir_intrinsic_reduce) == 1 && stores == 1,
         "%s: the main GS has %u reduce and %u result stores, want 1 and 1",
         name, count_intrinsics(gs, nir_intrinsic_reduce), stores);

   CHECK(count_intrinsics(segs.rast, nir_intrinsic_reduce) == 0,
         "%s: rast keeps %u reduce, want 0", name,
         count_intrinsics(segs.rast, nir_intrinsic_reduce));
   CHECK(count_readback_phis(segs.rast, 1) == 1,
         "%s: rast has %u read-back phis, want 1", name,
         count_readback_phis(segs.rast, 1));

   CHECK(segs.count == NULL ||
            count_result_stores(segs.count, nir_intrinsic_reduce, addrs, 2) == 0,
         "%s: the count segment forwards the reduce result", name);

   pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
   CHECK(count_intrinsics(segs.rast, nir_intrinsic_load_global) == 1,
         "%s: rast has %u load_global, want 1", name,
         count_intrinsics(segs.rast, nir_intrinsic_load_global));

   substitute_sysvals_for_test(gs);
   compile_v10(gs, false, false, "gs lane reduce main");
   substitute_sysvals_for_test(segs.rast);
   compile_v10(segs.rast, false, false, "gs lane reduce rast");

   free_segs(&segs);
   ralloc_free(gs);
}

/* 循环里发顶点的几何着色器（点进点出，最多 4 个顶点）：
 *
 *   n = (subgroupBroadcastFirst(gl_PrimitiveIDIn) & 3) + 1;
 *   for (uint i = 0; i < n; i++) {
 *      [uint a = atomicAdd(*0x2000, 1);]            with_atomic 时
 *      uvec4 m = subgroupBallot(i + 0 < gl_PrimitiveIDIn) ^ … ^
 *                subgroupBallot(i + ballots - 1 < gl_PrimitiveIDIn) [^ uvec4(a)];
 *      out_mask = m; gl_Position = vec4(i, 0, 0, 1); EmitVertex();
 *   }
 *
 * 发几个顶点由 read_first_invocation 决定、不是常数，有 count 段。 */
static nir_shader *
build_gs_lane_loop(unsigned ballots, bool with_atomic)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_GEOMETRY, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "gs lane loop");
   nir_shader *s = b.shader;

   s->info.gs.input_primitive = MESA_PRIM_POINTS;
   s->info.gs.output_primitive = MESA_PRIM_POINTS;
   s->info.gs.vertices_in = 1;
   s->info.gs.vertices_out = 4;
   s->info.gs.invocations = 1;
   s->info.gs.active_stream_mask = 1;

   nir_variable *pos = nir_create_variable_with_location(
      s, nir_var_shader_out, VARYING_SLOT_POS, glsl_vec4_type());
   nir_variable *mask = nir_create_variable_with_location(
      s, nir_var_shader_out, VARYING_SLOT_VAR0, glsl_uvec4_type());
   mask->data.interpolation = INTERP_MODE_FLAT;
   nir_variable *iv = nir_local_variable_create(b.impl, glsl_uint_type(), "i");

   nir_def *prim = nir_load_primitive_id(&b);
   nir_def *n = nir_iadd_imm(
      &b, nir_iand_imm(&b, nir_read_first_invocation(&b, prim), 3), 1);

   nir_store_var(&b, iv, nir_imm_int(&b, 0), 0x1);
   nir_push_loop(&b);
   {
      nir_def *i = nir_load_var(&b, iv);
      nir_break_if(&b, nir_uge(&b, i, n));

      nir_def *m = NULL;
      if (with_atomic) {
         nir_def *a = nir_global_atomic(&b, 32, nir_imm_int64(&b, 0x2000),
                                        nir_imm_int(&b, 1),
                                        .atomic_op = nir_atomic_op_iadd);
         m = nir_replicate(&b, a, 4);
      }

      for (unsigned k = 0; k < ballots; k++) {
         nir_def *bal =
            nir_ballot(&b, 4, 32, nir_ult(&b, nir_iadd_imm(&b, i, k), prim));
         m = m != NULL ? nir_ixor(&b, m, bal) : bal;
      }

      nir_store_var(&b, mask, m, 0xf);
      nir_store_var(&b, pos,
                    nir_vec4(&b, nir_u2f32(&b, i), nir_imm_float(&b, 0.0f),
                             nir_imm_float(&b, 0.0f), nir_imm_float(&b, 1.0f)),
                    0xf);
      nir_emit_vertex(&b, 0);
      nir_store_var(&b, iv, nir_iadd_imm(&b, i, 1), 0x1);
   }
   nir_pop_loop(&b, NULL);
   nir_end_primitive(&b, 0);

   pan_preprocess_nir(s, BOARD_GPU_ID);
   return s;
}

/* 用例 2：循环里每次发顶点之前 subgroupBallot。
 *   - 字数：循环外的 read_first_invocation 1 个字，循环里的 ballot（uvec4）按
 *     LANE_TEST_LOOP_CALLS 次留位，共 1 + 4 × 32 = 129；
 *   - 主 GS：两条各写转交区一次；循环里的序号每转一次加 4（回边上的 phi + 4）；
 *   - rast：ballot 与 read_first_invocation 都换成读回，读回的 vec4 是"读到的值或 0"
 *     的 phi，且有"序号 + 4 不超过 129"的判断：超过 32 次的部分取 0；
 *   - count 段：read_first_invocation 决定发几个顶点，留在 count 段里由它自己算（与
 *     主 GS 的通道映射相同）；ballot 只流进输出，count 段里没有；没有转交写。
 */
static void
test_gs_lane_result_loop(void)
{
   const char *name = "gs lane loop";
   const unsigned want_words = 1 + 4 * LANE_TEST_LOOP_CALLS;
   nir_shader *gs = build_gs_lane_loop(1, false);

   struct panvk_gs_nir segs;
   bool lowered = panvk_nir_lower_gs(gs, &segs);
   CHECK(lowered && segs.rast != NULL && segs.count != NULL,
         "%s: panvk_nir_lower_gs failed or made no count segment", name);
   if (!lowered || segs.rast == NULL || segs.count == NULL) {
      free_segs(&segs);
      ralloc_free(gs);
      return;
   }

   CHECK(segs.info.atomic_result_words == want_words,
         "%s: %u result words per call, want %u", name,
         segs.info.atomic_result_words, want_words);

   nir_def *addrs[2];
   CHECK(count_result_stores(gs, nir_intrinsic_ballot, addrs, 2) == 1 &&
            count_result_stores(gs, nir_intrinsic_read_first_invocation, addrs,
                                2) == 1,
         "%s: the main GS has %u ballot and %u read_first_invocation result "
         "stores, want 1 and 1",
         name, count_result_stores(gs, nir_intrinsic_ballot, addrs, 2),
         count_result_stores(gs, nir_intrinsic_read_first_invocation, addrs, 2));
   CHECK(has_phi_step(gs, 4),
         "%s: the main GS sequence does not advance by 4 per loop iteration",
         name);

   CHECK(count_intrinsics(segs.rast, nir_intrinsic_ballot) == 0 &&
            count_intrinsics(segs.rast, nir_intrinsic_read_first_invocation) ==
               0,
         "%s: rast keeps %u ballot and %u read_first_invocation", name,
         count_intrinsics(segs.rast, nir_intrinsic_ballot),
         count_intrinsics(segs.rast, nir_intrinsic_read_first_invocation));
   CHECK(count_readback_phis(segs.rast, 4) == 1,
         "%s: rast has %u vec4 read-back phis, want 1", name,
         count_readback_phis(segs.rast, 4));
   CHECK(has_seq_bound(segs.rast, want_words),
         "%s: rast has no sequence bound against %u words", name, want_words);

   CHECK(count_intrinsics(segs.count, nir_intrinsic_read_first_invocation) == 1 &&
            count_intrinsics(segs.count, nir_intrinsic_ballot) == 0,
         "%s: the count segment has %u read_first_invocation and %u ballot, "
         "want 1 and 0",
         name, count_intrinsics(segs.count, nir_intrinsic_read_first_invocation),
         count_intrinsics(segs.count, nir_intrinsic_ballot));
   CHECK(count_result_stores(segs.count, nir_intrinsic_read_first_invocation,
                             addrs, 2) == 0,
         "%s: the count segment forwards a subgroup result", name);

   substitute_sysvals_for_test(gs);
   compile_v10(gs, false, false, "gs lane loop main");
   pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
   substitute_sysvals_for_test(segs.rast);
   compile_v10(segs.rast, false, false, "gs lane loop rast");

   free_segs(&segs);
   ralloc_free(gs);
}

/* 用例 3：原子与子组运算同时有。
 *
 * (a) gs_atomic_index（开发板 CTS 用例的几何着色器，四条 32 位原子）里第一条原子的
 *     结果再做一次 subgroupAdd 才写输出：两类共用序号，每次调用 4 + 1 = 5 个字，
 *     主 GS 五次写的地址互不相同，rast 五处换成读回，原子与 reduce 一条不剩。
 * (b) 合计超过上限：循环里一条原子与 8 条 ballot，按 32 次留位是
 *     1 + 32 × (1 + 8 × 4) = 1057 个字，截到 1024；超出部分由序号判断取 0。
 */
static void
test_gs_lane_result_with_atomics(void)
{
   const char *name = "gs lane atomic";
   nir_shader *gs = spirv_to_nir_v10_buffers_for_test(
      gs_atomic_index_spv, GS_ATOMIC_INDEX_SPV_WORDS, MESA_SHADER_GEOMETRY);
   if (gs == NULL)
      return;

   nir_lower_system_values(gs);
   pan_preprocess_nir(gs, BOARD_GPU_ID);
   pan_nir_lower_texture_early(gs, BOARD_GPU_ID);
   lower_buffer_access_for_test(gs);

   nir_intrinsic_instr *first = NULL;
   nir_foreach_block(block, nir_shader_get_entrypoint(gs)) {
      nir_foreach_instr(instr, block) {
         if (first == NULL && instr->type == nir_instr_type_intrinsic &&
             nir_instr_as_intrinsic(instr)->intrinsic ==
                nir_intrinsic_ssbo_atomic)
            first = nir_instr_as_intrinsic(instr);
      }
   }

   CHECK(first != NULL, "%s: no ssbo_atomic in the input", name);
   if (first == NULL) {
      ralloc_free(gs);
      return;
   }

   nir_builder b = nir_builder_at(nir_after_instr(&first->instr));
   nir_def *sum = nir_reduce(&b, &first->def, .reduction_op = nir_op_iadd);
   nir_def_rewrite_uses_after(&first->def, sum);

   struct panvk_gs_nir segs;
   bool lowered = panvk_nir_lower_gs(gs, &segs);
   CHECK(lowered && segs.rast != NULL, "%s: panvk_nir_lower_gs failed", name);

   if (lowered && segs.rast != NULL) {
      CHECK(segs.info.atomic_result_words == 5,
            "%s: %u result words per call, want 5 (4 atomics + 1 reduce)", name,
            segs.info.atomic_result_words);

      nir_def *addrs[8] = {NULL};
      const unsigned atomics = count_result_stores(gs, nir_intrinsic_ssbo_atomic,
                                                   addrs, 8);
      const unsigned reduces = count_result_stores(gs, nir_intrinsic_reduce,
                                                   addrs + MIN2(atomics, 4), 4);
      CHECK(atomics == 4 && reduces == 1,
            "%s: the main GS has %u atomic and %u reduce result stores, want 4 "
            "and 1",
            name, atomics, reduces);
      for (unsigned i = 0; i < 5; i++) {
         for (unsigned j = i + 1; j < 5; j++) {
            CHECK(addrs[i] == NULL || addrs[i] != addrs[j],
                  "%s: result stores %u and %u share one address", name, i, j);
         }
      }

      CHECK(count_intrinsics(segs.rast, nir_intrinsic_ssbo_atomic) == 0 &&
               count_intrinsics(segs.rast, nir_intrinsic_reduce) == 0,
            "%s: rast keeps %u ssbo_atomic and %u reduce", name,
            count_intrinsics(segs.rast, nir_intrinsic_ssbo_atomic),
            count_intrinsics(segs.rast, nir_intrinsic_reduce));

      CHECK(count_readback_phis(segs.rast, 1) == 5,
            "%s: rast has %u read-back phis, want 5", name,
            count_readback_phis(segs.rast, 1));

      /* 第一条原子读回的值只给 reduce 用，reduce 也换成了读回，它随之没有使用者，
       * 优化后剩 4 次读。 */
      pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
      CHECK(count_intrinsics(segs.rast, nir_intrinsic_load_global) == 4,
            "%s: rast has %u load_global, want 4", name,
            count_intrinsics(segs.rast, nir_intrinsic_load_global));

      substitute_sysvals_for_test(gs);
      compile_v10(gs, false, false, "gs lane atomic main");
      substitute_sysvals_for_test(segs.rast);
      compile_v10(segs.rast, false, false, "gs lane atomic rast");
   }

   free_segs(&segs);
   ralloc_free(gs);

   /* (b) 合计超过上限 */
   name = "gs lane atomic cap";
   gs = build_gs_lane_loop(8, true);
   lowered = panvk_nir_lower_gs(gs, &segs);
   CHECK(lowered && segs.rast != NULL, "%s: panvk_nir_lower_gs failed", name);

   if (lowered && segs.rast != NULL) {
      CHECK(1 + LANE_TEST_LOOP_CALLS * (1 + 8 * 4) > LANE_TEST_MAX_WORDS &&
               segs.info.atomic_result_words == LANE_TEST_MAX_WORDS,
            "%s: %u result words per call, want the cap %u", name,
            segs.info.atomic_result_words, LANE_TEST_MAX_WORDS);

      nir_def *addrs[16];
      CHECK(count_result_stores(gs, nir_intrinsic_global_atomic, addrs, 16) ==
                  1 &&
               count_result_stores(gs, nir_intrinsic_ballot, addrs, 16) == 8,
            "%s: the main GS has %u atomic and %u ballot result stores, want 1 "
            "and 8",
            name, count_result_stores(gs, nir_intrinsic_global_atomic, addrs, 16),
            count_result_stores(gs, nir_intrinsic_ballot, addrs, 16));
      CHECK(has_phi_step(gs, 1 + 8 * 4),
            "%s: the main GS sequence does not advance by %u per iteration",
            name, 1 + 8 * 4);
      CHECK(has_seq_bound(segs.rast, LANE_TEST_MAX_WORDS),
            "%s: rast has no sequence bound against %u words", name,
            LANE_TEST_MAX_WORDS);
      CHECK(count_intrinsics(segs.rast, nir_intrinsic_global_atomic) == 0 &&
               count_intrinsics(segs.rast, nir_intrinsic_ballot) == 0,
            "%s: rast keeps %u global_atomic and %u ballot", name,
            count_intrinsics(segs.rast, nir_intrinsic_global_atomic),
            count_intrinsics(segs.rast, nir_intrinsic_ballot));
   }

   free_segs(&segs);
   ralloc_free(gs);
}

/* 用例 4（没有子组运算的几何着色器生成的三段 NIR 应逐字不变）不在程序里
 * 判：用 PANVK_TEST_DUMP_NIR 导出 test_gs_case 各用例的三段与 test_gs_atomic_result
 * 的主 GS 与 rast，与参照导出逐字比较。 */
static void
test_gs_lane_results(void)
{
   test_gs_lane_result_reduce();
   test_gs_lane_result_loop();
   test_gs_lane_result_with_atomics();
}

static void
test_gs_count_segment_writes(void)
{
   test_gs_count_strips_writes(gs_dynamic_spv, GS_DYNAMIC_SPV_WORDS,
                               "gs count ssbo", false);
   test_gs_count_strips_writes(gs_xfb_dynamic_spv, GS_XFB_DYNAMIC_SPV_WORDS,
                               "gs count ssbo xfb", true);
}

/* 几何着色器的用例集合：静态与动态形状、多流、带流输出、带内存副作用。 */
static void
test_geometry_shader(void)
{
   test_gs_case(gs_dynamic_spv, GS_DYNAMIC_SPV_WORDS, "gs dynamic",
                POLY_GS_SHAPE_DYNAMIC_INDEXED, MESA_PRIM_TRIANGLE_STRIP, false,
                false, NULL);
   fflush(stdout);

   test_gs_case(gs_static_points_spv, GS_STATIC_POINTS_SPV_WORDS,
                "gs static points", POLY_GS_SHAPE_STATIC_PER_INSTANCE,
                MESA_PRIM_POINTS, false, false, NULL);
   fflush(stdout);

   /* 开发板 vkgeom gs-static 的 P_LINE 就是这个形态：输出 line_strip 两个顶点，
    * 静态数量。poly 把带拆成列表，输出模式分解成 LINES；rast 的绘制按 LINES
    * 画，要写线宽。
    */
   test_gs_case(gs_static_lines_spv, GS_STATIC_LINES_SPV_WORDS,
                "gs static lines", POLY_GS_SHAPE_STATIC_PER_INSTANCE,
                MESA_PRIM_LINES, false, false, NULL);
   fflush(stdout);

   test_gs_case(gs_invocations_spv, GS_INVOCATIONS_SPV_WORDS, "gs invocations",
                POLY_GS_SHAPE_STATIC_PER_PRIM, MESA_PRIM_POINTS, false, false,
                NULL);
   fflush(stdout);

   test_gs_case(gs_multistream_spv, GS_MULTISTREAM_SPV_WORDS, "gs multistream",
                POLY_GS_SHAPE_STATIC_INDEXED, MESA_PRIM_TRIANGLE_STRIP, false,
                true, NULL);
   fflush(stdout);

   test_gs_case(gs_xfb_static_spv, GS_XFB_STATIC_SPV_WORDS, "gs xfb static",
                POLY_GS_SHAPE_STATIC_PER_PRIM, MESA_PRIM_TRIANGLE_STRIP, true,
                false, NULL);
   fflush(stdout);

   test_gs_case(gs_xfb_dynamic_spv, GS_XFB_DYNAMIC_SPV_WORDS, "gs xfb dynamic",
                POLY_GS_SHAPE_DYNAMIC_INDEXED, MESA_PRIM_TRIANGLE_STRIP, true,
                false, NULL);
   fflush(stdout);

   /* 带内存副作用的几何着色器。四类写各一条：两条存储缓冲写、一条图像写、两条
    * 原子（一条结果用到）。写都在 EmitVertex 之前，全部留在主 GS 里。发顶点之前有
    * 写存储缓冲的 if，poly 判形状时数不出常数个索引，形状为动态。
    */
   static const struct write_want sidefx_writes = {
      .store = 3, .atomic_unused = 1, .atomic_used = 1,
   };

   test_gs_case(gs_sidefx_spv, GS_SIDEFX_SPV_WORDS, "gs sidefx",
                POLY_GS_SHAPE_DYNAMIC_INDEXED, MESA_PRIM_TRIANGLE_STRIP, false,
                false, &sidefx_writes);
   fflush(stdout);

   /* 主仓库 mesa/tests/vkgeom/sidefx_gs.geom 的原样副本（逐字节相同）：真实用例里
    * 的存储缓冲写与原子，写同样在 EmitVertex 之前。
    */
   static const struct write_want vkgeom_writes = {
      .store = 1, .atomic_unused = 1, .atomic_used = 0,
   };

   test_gs_case(gs_sidefx_vkgeom_spv, GS_SIDEFX_VKGEOM_SPV_WORDS,
                "gs sidefx vkgeom", POLY_GS_SHAPE_DYNAMIC_INDEXED,
                MESA_PRIM_TRIANGLE_STRIP, false, false, &vkgeom_writes);
   fflush(stdout);

   test_rast_write_guard();
   fflush(stdout);

   test_gs_sidefx_global();
   fflush(stdout);

   test_gs_writes_in_main_only();
   fflush(stdout);

   test_gs_mutable_ssbo();
   fflush(stdout);

   test_gs_count_segment_writes();
   fflush(stdout);

   test_gs_atomic_result();
   fflush(stdout);

   test_gs_lane_results();
   fflush(stdout);

   /* 所有用例合起来把留给 sysval 的五条都用上了：少一条说明四段的形态变了 */
   check_all_sysvals_exercised();
}


/* 统计地址：每一位单独打开一次、全部打开一次、全部关闭一次。基址固定，第 q 个
 * 计数器的地址 = 基址 + 8 × 比它低的启用位数；没启用时是只读汇点。这段算式与
 * 驱动共用（panvk_nir_stat_query_address），所以这里的结果就是运行时用的地址。
 */
#define STAT_QUERY_TEST_BASE 0x30000000ull
#define STAT_QUERY_TEST_COUNT 11

/* 驱动侧的三个下标必须与 src/poly 用的 pipe 枚举一致。 */
static_assert(PANVK_STAT_QUERY_GS_INVOCATIONS == PIPE_STAT_QUERY_GS_INVOCATIONS,
              "GS invocation counter index changed");
static_assert(PANVK_STAT_QUERY_GS_PRIMITIVES == PIPE_STAT_QUERY_GS_PRIMITIVES,
              "GS primitive counter index changed");
static_assert(PANVK_STAT_QUERY_PS_INVOCATIONS == PIPE_STAT_QUERY_PS_INVOCATIONS,
              "fragment invocation counter index changed");

static uint64_t
stat_query_address_for_test(uint32_t flags, unsigned query, int api_gs)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "stat query address");

   b.shader->info.workgroup_size[0] = 1;
   b.shader->info.workgroup_size[1] = 1;
   b.shader->info.workgroup_size[2] = 1;

   nir_def *addr = panvk_nir_stat_query_address(
      &b, nir_imm_int64(&b, STAT_QUERY_TEST_BASE), nir_imm_int(&b, flags),
      query, api_gs >= 0 ? nir_imm_int(&b, api_gs) : NULL);

   /* 地址要有人用，否则常量折叠把整条链当死代码删掉。折叠后从这条写的地址
    * 操作数取结果。
    */
   nir_store_global(&b, nir_imm_int(&b, 1), addr, .write_mask = 0x1);
   nir_opt_constant_folding(b.shader);

   nir_intrinsic_instr *store = NULL;

   nir_foreach_function_impl(impl, b.shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_instr_as_intrinsic(instr)->intrinsic ==
                   nir_intrinsic_store_global)
               store = nir_instr_as_intrinsic(instr);
         }
      }
   }

   CHECK(store != NULL, "stat query: the store of the address disappeared");

   nir_scalar s = store != NULL ? nir_scalar_resolved(store->src[1].ssa, 0)
                                : nir_scalar_resolved(nir_imm_int(&b, 0), 0);
   bool is_const = nir_scalar_is_const(s);
   uint64_t val = is_const ? nir_scalar_as_uint(s) : 0;

   CHECK(is_const, "stat query: flags 0x%x query %u did not fold to a constant",
         flags, query);

   ralloc_free(b.shader);
   return val;
}

static void
test_stat_query_address(void)
{
   for (unsigned q = 0; q < STAT_QUERY_TEST_COUNT; q++) {
      uint64_t addr = stat_query_address_for_test(0, q, 1);

      CHECK(addr == PAN_SHADER_OOB_ADDRESS,
            "stat query: query %u with no counter enabled = 0x%" PRIx64
            ", want the read-only sink",
            q, addr);
   }

   for (unsigned on = 0; on < STAT_QUERY_TEST_COUNT; on++) {
      for (unsigned q = 0; q < STAT_QUERY_TEST_COUNT; q++) {
         uint64_t want = q == on ? STAT_QUERY_TEST_BASE
                                 : PAN_SHADER_OOB_ADDRESS;
         uint64_t addr = stat_query_address_for_test(1u << on, q, 1);

         CHECK(addr == want,
               "stat query: only counter %u on, query %u = 0x%" PRIx64
               ", want 0x%" PRIx64,
               on, q, addr, want);
      }
   }

   /* 两个计数器：低的在基址，高的往后挪一个槽，其余仍是汇点 */
   for (unsigned a = 0; a < STAT_QUERY_TEST_COUNT; a++) {
      for (unsigned b = a + 1; b < STAT_QUERY_TEST_COUNT; b++) {
         uint32_t flags = (1u << a) | (1u << b);

         for (unsigned q = 0; q < STAT_QUERY_TEST_COUNT; q++) {
            uint64_t want;

            if (q == a)
               want = STAT_QUERY_TEST_BASE;
            else if (q == b)
               want = STAT_QUERY_TEST_BASE + sizeof(uint64_t);
            else
               want = PAN_SHADER_OOB_ADDRESS;

            uint64_t addr = stat_query_address_for_test(flags, q, 1);

            CHECK(addr == want,
                  "stat query: counters %u,%u on, query %u = 0x%" PRIx64
                  ", want 0x%" PRIx64,
                  a, b, q, addr, want);
         }
      }
   }

   for (unsigned q = 0; q < STAT_QUERY_TEST_COUNT; q++) {
      uint64_t want = STAT_QUERY_TEST_BASE + sizeof(uint64_t) * q;
      uint64_t addr = stat_query_address_for_test(0x7ff, q, 1);

      CHECK(addr == want,
            "stat query: all counters on, query %u = 0x%" PRIx64
            ", want 0x%" PRIx64,
            q, addr, want);
   }

   /* api_gs 为 0（内部直通几何着色器）时，只有几何调用与几何
    * 图元两项指汇点；裁剪两项的地址与 api_gs 为 1 时相同。驱动只对几何两项传这个
 * 条件，所以下面裁剪两项按不传条件（NULL）算，核对压缩寻址没有被这个条件影响。
    */
   const uint32_t four_bits =
      (1u << PANVK_STAT_QUERY_GS_INVOCATIONS) |
      (1u << PANVK_STAT_QUERY_GS_PRIMITIVES) |
      (1u << 5 /* 裁剪调用 */) | (1u << 6 /* 裁剪图元 */);

   CHECK(stat_query_address_for_test(four_bits, PANVK_STAT_QUERY_GS_INVOCATIONS,
                                     0) == PAN_SHADER_OOB_ADDRESS,
         "stat query: api_gs 0 must send GS invocations to the sink");
   CHECK(stat_query_address_for_test(four_bits, PANVK_STAT_QUERY_GS_PRIMITIVES,
                                     0) == PAN_SHADER_OOB_ADDRESS,
         "stat query: api_gs 0 must send GS primitives to the sink");
   CHECK(stat_query_address_for_test(four_bits, 5, -1) ==
            STAT_QUERY_TEST_BASE + sizeof(uint64_t) * 2,
         "stat query: clipping invocations must ignore api_gs");
   CHECK(stat_query_address_for_test(four_bits, 6, -1) ==
            STAT_QUERY_TEST_BASE + sizeof(uint64_t) * 3,
         "stat query: clipping primitives must ignore api_gs");
   CHECK(stat_query_address_for_test(four_bits, PANVK_STAT_QUERY_GS_INVOCATIONS,
                                     1) == STAT_QUERY_TEST_BASE,
         "stat query: api_gs 1 must keep the GS invocations address");
}

/* 片元调用计数。同一个片元着色器在"统计能力打开"与"不打开"时
 * 各编一遍：打开时有原子加，不打开时二进制与起点逐字节相同。统计地址在这里用
 * 驱动同一个算式降成常数，避免编出的码随 sysval 取值变。
 */
static void
fs_stats_compile_for_test(bool enable_stats, struct util_dynarray *binary)
{
   nir_shader *fs = spirv_to_nir_for_test(fs_stats_spv, FS_STATS_SPV_WORDS,
                                          MESA_SHADER_FRAGMENT);
   if (fs == NULL)
      return;

   nir_lower_io_vars_to_temporaries(fs, nir_shader_get_entrypoint(fs),
                                    nir_var_shader_out);
   pan_preprocess_nir(fs, BOARD_GPU_ID);

   nir_assign_io_var_locations(fs, nir_var_shader_in);
   nir_assign_io_var_locations(fs, nir_var_shader_out);
   nir_lower_io(fs, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);

   if (enable_stats)
      panvk_nir_lower_fs_stats(fs);

   pan_nir_lower_fs_outputs(fs, false);

   struct pan_compile_inputs inputs = {
      .gpu_id = BOARD_GPU_ID,
      .gpu_variant = 0,
   };
   struct pan_shader_info info;

   pan_postprocess_nir(fs, BOARD_GPU_ID);
   substitute_sysvals_for_test(fs);

   pan_shader_compile(fs, &inputs, binary, &info);

   ralloc_free(fs);
}

/* 数一片 NIR 里的 global_atomic 与取 sample_mask_in 的条数。 */
static void
count_fs_stats(nir_shader *s, unsigned *atomics, unsigned *sample_masks)
{
   *atomics = 0;
   *sample_masks = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            switch (nir_instr_as_intrinsic(instr)->intrinsic) {
            case nir_intrinsic_global_atomic:
               (*atomics)++;
               break;
            case nir_intrinsic_load_sample_mask_in:
               (*sample_masks)++;
               break;
            default:
               break;
            }
         }
      }
   }
}

/* 起点（ 结束时）不打开统计能力编出的二进制。不打开时本测试不加任何语句，
 * 所以这份字节必须一成不变。首轮运行打印的 128 字节原文。
 */
static const uint32_t fs_stats_baseline[] = {
   0x00000000u, 0x4000c000u, 0x00ead07cu, 0x087dbc02u, 0x000000d0u, 0x6891c000u,
   0x000000c0u, 0x0091c100u, 0x000000d0u, 0x0091c200u, 0x000000d0u, 0x4891c300u,
   0x323c00f0u, 0x787f4008u, 0x000000c0u, 0x0110f000u, 0x0000f1c0u, 0x002fc110u,
   0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
   0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
   0x00000000u, 0x00000000u,
};

static void
test_fs_stats(void)
{
   struct util_dynarray baseline = UTIL_DYNARRAY_INIT;
   struct util_dynarray with_stats = UTIL_DYNARRAY_INIT;

   fs_stats_compile_for_test(false, &baseline);
   fs_stats_compile_for_test(true, &with_stats);

   const unsigned baseline_size =
      util_dynarray_num_elements(&baseline, uint8_t);
   const unsigned stats_size = util_dynarray_num_elements(&with_stats, uint8_t);

   CHECK(baseline_size > 0, "fs stats: the capability-off binary is empty");
   CHECK(stats_size > 0, "fs stats: the capability-on binary is empty");

   printf("fs stats: capability off %u bytes, on %u bytes\n", baseline_size,
          stats_size);

   /* 打开时多了原子加，二进制必须变。 */
   CHECK(stats_size != baseline_size ||
            memcmp(util_dynarray_element(&baseline, uint8_t, 0),
                   util_dynarray_element(&with_stats, uint8_t, 0),
                   baseline_size) != 0,
         "fs stats: enabling the counters changed nothing in the binary");

   /* 不打开时与起点逐字节相同。 */
   CHECK(baseline_size == sizeof(fs_stats_baseline) &&
            memcmp(util_dynarray_element(&baseline, uint8_t, 0),
                   fs_stats_baseline, sizeof(fs_stats_baseline)) == 0,
         "fs stats: the capability-off binary is not byte-identical to the "
         "starting point");

   util_dynarray_fini(&baseline);
   util_dynarray_fini(&with_stats);

   /* NIR 侧再核一次：不打开时一条新指令都没有，打开时各有一条。 */
   nir_shader *off = spirv_to_nir_for_test(fs_stats_spv, FS_STATS_SPV_WORDS,
                                           MESA_SHADER_FRAGMENT);
   nir_shader *on = spirv_to_nir_for_test(fs_stats_spv, FS_STATS_SPV_WORDS,
                                          MESA_SHADER_FRAGMENT);

   if (off == NULL || on == NULL)
      return;

   panvk_nir_lower_fs_stats(on);

   unsigned off_atomics, off_masks, on_atomics, on_masks;

   count_fs_stats(off, &off_atomics, &off_masks);
   count_fs_stats(on, &on_atomics, &on_masks);

   CHECK(off_atomics == 0 && off_masks == 0,
         "fs stats: the capability-off shader got %u atomics and %u sample "
         "mask loads",
         off_atomics, off_masks);
   CHECK(on_atomics == 1 && on_masks == 1,
         "fs stats: the capability-on shader got %u atomics and %u sample "
         "mask loads, want one each",
         on_atomics, on_masks);

   ralloc_free(off);
   ralloc_free(on);
}

/* 计算调用统计的前提。vkgeom 的 stats_cs 主体为空，
 * 按 v10 编出 0 字节；驱动见到 0 字节不建 SPD（panvk_shader_upload），派发时按
 * "没有着色器"跳过（cmd_dispatch）。计算调用计数因此必须发在这一步之前，计数用的
 * 每组线程数来自 workgroup_size，空着色器照样有。开发板 stats-cs 与 stats-bits 用的
 * 就是这个着色器。
 */
static void
test_empty_compute_shader(void)
{
   nir_shader *cs =
      spirv_to_nir_for_test(stats_cs_spv, STATS_CS_SPV_WORDS, MESA_SHADER_COMPUTE);
   if (cs == NULL)
      return;

   CHECK(cs->info.workgroup_size[0] == 64 && cs->info.workgroup_size[1] == 1 &&
            cs->info.workgroup_size[2] == 1,
         "stats_cs: workgroup size %ux%ux%u, want 64x1x1",
         cs->info.workgroup_size[0], cs->info.workgroup_size[1],
         cs->info.workgroup_size[2]);

   pan_preprocess_nir(cs, BOARD_GPU_ID);
   pan_postprocess_nir(cs, BOARD_GPU_ID);

   struct pan_compile_inputs inputs = {
      .gpu_id = BOARD_GPU_ID,
      .gpu_variant = 0,
   };
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;

   pan_shader_compile(cs, &inputs, &binary, &info);

   const unsigned size = util_dynarray_num_elements(&binary, uint8_t);

   printf("empty compute shader: %u bytes\n", size);
   CHECK(size == 0,
         "stats_cs: an empty compute shader compiled to %u bytes; the driver "
         "only skips the dispatch for 0 bytes",
         size);

   util_dynarray_fini(&binary);
   ralloc_free(cs);
}

/* rast 与主 GS 的两个动态状态取遍真实取值再各编一遍：VkProvokingVertexModeEXT
 * 两个、流号 0～3。多流用例才真的用流号选输出，所以用它。 */
static void
test_poly_dynamic_values(void)
{
   static const uint32_t provoking_modes[] = {0, 1};

   for (unsigned p = 0; p < ARRAY_SIZE(provoking_modes); p++) {
      for (unsigned stream = 0; stream < 4; stream++) {
         nir_shader *gs = spirv_to_nir_for_test(
            gs_multistream_spv, GS_MULTISTREAM_SPV_WORDS,
            MESA_SHADER_GEOMETRY);
         if (gs == NULL)
            return;

         nir_shader_gather_xfb_info(gs);
         nir_lower_system_values(gs);
         pan_preprocess_nir(gs, BOARD_GPU_ID);
         pan_nir_lower_texture_early(gs, BOARD_GPU_ID);

         struct panvk_gs_nir segs;
         CHECK(panvk_nir_lower_gs(gs, &segs),
               "rast values: panvk_nir_lower_gs failed");

         if (segs.rast != NULL) {
            pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
            substitute_sysvals_for_test_with(segs.rast, provoking_modes[p],
                                             stream);
            check_leftover_intrinsics(segs.rast, false, "rast values");
            compile_v10(segs.rast, false, false, "rast values");
         }

         /* 主 GS 经 lower_gs_inputs 也按 provoking 模式取顶点，两种模式各编一遍 */
         substitute_sysvals_for_test_with(gs, provoking_modes[p], stream);
         check_leftover_intrinsics(gs, false, "main gs values");
         compile_v10(gs, false, true, "main gs values");

         ralloc_free(segs.count);
         ralloc_free(segs.rast);
         ralloc_free(segs.pre);
         ralloc_free(gs);
      }
   }
}

/* ro_to_rw_poly 与只读汇点：小段手写 NIR，不看 GLSL 能不能表达。 */
static void
test_ro_to_rw(void)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "poly ro_to_rw");
   nir_def *rw = nir_ro_to_rw_poly(&b, nir_load_ro_sink_address_poly(&b));

   nir_store_global(&b, nir_imm_int(&b, 7), rw, .write_mask = 0x1);
   b.shader->info.workgroup_size[0] = 1;
   b.shader->info.workgroup_size[1] = 1;
   b.shader->info.workgroup_size[2] = 1;

   panvk_nir_lower_poly_intrinsics(b.shader);

   /* 两条都该消失：ro_to_rw 原样返回地址，只读汇点取 PAN_SHADER_OOB_ADDRESS */
   check_leftover_intrinsics(b.shader, false, "ro_to_rw");
   compile_v10(b.shader, false, false, "ro_to_rw");

   ralloc_free(b.shader);
}

/* ============== 外壳与域着色器的离线编译用例 ============== */

/* 用例的着色器来自主仓库 mesa/tests/vkgeom 的细分组，.spv 逐字节相同的副本：
 *   tess_tesc.tesc、tess_tesc1/4/32.tesc   输出补丁 1、3、4、32 个控制点
 *   tess_tesc_patch.tesc                   逐顶点输出加一个补丁输出
 *   tess_tri/quad/iso.tese                 三角形、四边形、等值线域
 *   tess_patch.tese                        读补丁输入
 *   tess_iso_xfb.tese                      带流输出（要软件变体）
 * 间隔在 vkgeom 里是同一份 tess_quad.tese 按宏编成三个模块，这里用同一个模块改
 * NIR 里的执行模式，编译器看到的差别相同。编译命令写在各自的 .tesc/.tese 文件头。
 */

/* 细分参数缓冲的替身地址，与 substitute_sysvals_for_test 用的是同一个值。 */
#define TESS_PARAM_TEST_ADDR 0x40000000ull

/* 逐顶点输出：位置（gl_Position）与 location 0 的 v_col */
#define TCS_PER_VERTEX_OUT                                                     \
   (VARYING_BIT_POS | BITFIELD64_BIT(VARYING_SLOT_VAR0))

/* 与 panvk_preprocess_nir 同序。描述符降低要设备，离线不做；推常量与 I/O 的降低
 * 在 tess_lower_io 里，两步之间是驱动存取细分信息的位置。
 */
static nir_shader *
tess_prepare(const uint32_t *spv, unsigned words, mesa_shader_stage stage)
{
   nir_shader *nir = spirv_to_nir_for_test(spv, words, stage);
   if (nir == NULL)
      return NULL;

   nir_lower_io_vars_to_temporaries(nir, nir_shader_get_entrypoint(nir),
                                    nir_var_shader_out);
   nir_lower_system_values(nir);
   pan_preprocess_nir(nir, BOARD_GPU_ID);

   /* 驱动在 panvk_lower_nir 的末尾收集一次，outputs_written 与
    * patch_outputs_written 这时才算出来；描述符降低要设备，离线只做这一步。 */
   nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));

   return nir;
}

/* 与 panvk_lower_nir 的推常量一段、panvk_lower_nir_io 同序。 */
static void
tess_lower_io(nir_shader *nir)
{
   nir_lower_explicit_io(nir, nir_var_mem_push_const,
                         nir_address_format_32bit_offset);

   nir_lower_var_copies(nir);
   nir_assign_io_var_locations(nir, nir_var_shader_in);
   nir_assign_io_var_locations(nir, nir_var_shader_out);
   nir_lower_io(nir, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);
}

/* 读 shader 输入的 I/O intrinsic 还有几条。 */
static unsigned
count_input_io(nir_shader *s)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            switch (nir_instr_as_intrinsic(instr)->intrinsic) {
            case nir_intrinsic_load_input:
            case nir_intrinsic_load_per_vertex_input:
               n++;
               break;
            default:
               break;
            }
         }
      }
   }

   return n;
}

/* 写 shader 输出（或读 shader 输出）的 I/O intrinsic 还有几条。 */
static unsigned
count_output_io(nir_shader *s)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            switch (nir_instr_as_intrinsic(instr)->intrinsic) {
            case nir_intrinsic_store_output:
            case nir_intrinsic_store_per_vertex_output:
            case nir_intrinsic_load_output:
            case nir_intrinsic_load_per_vertex_output:
               n++;
               break;
            default:
               break;
            }
         }
      }
   }

   return n;
}

/* vkgeom 的 tess_tesc.tesc 从推常量取细分级别：pc.outer 是 vec4，pc.inner 也是
 * vec4（只用前两个分量），共 32 字节。这里按同一个布局代入。 */
struct tess_pc {
   float outer[4];
   float inner[2];
};

static bool
substitute_tess_pc_impl(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   const struct tess_pc *pc = data;

   if (intr->intrinsic != nir_intrinsic_load_push_constant ||
       nir_intrinsic_base(intr) != 0 || intr->def.bit_size != 32 ||
       !nir_src_is_const(intr->src[0]))
      return false;

   const unsigned offset = nir_src_as_uint(intr->src[0]);
   const unsigned n = intr->def.num_components;

   if (n > 4 || offset + 4 * n > 32)
      return false;

   b->cursor = nir_before_instr(&intr->instr);

   nir_def *vals[4];
   for (unsigned c = 0; c < n; c++) {
      const unsigned byte = offset + 4 * c;
      const float v =
         byte < 16 ? pc->outer[byte / 4] : pc->inner[(byte - 16) / 4];
      vals[c] = nir_imm_float(b, v);
   }

   nir_def *repl = n == 1 ? vals[0] : nir_vec(b, vals, n);
   nir_def_replace(&intr->def, repl);
   return true;
}

static void
substitute_tess_pc(nir_shader *s, const struct tess_pc *pc)
{
   nir_shader_intrinsics_pass(s, substitute_tess_pc_impl,
                              nir_metadata_control_flow, (void *)pc);
}

/* 还有几条取推常量的指令。驱动把它们收进 FAU（lower_load_push_consts）之后才
 * 交给后端；离线用例直接把用到的都代成常数，代不掉的在这里看得出来。
 */
static unsigned
count_push_const_loads(nir_shader *s)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_load_push_constant)
               continue;

            n++;
         }
      }
   }

   return n;
}

/* 降完的程序里有没有把某个 float 常量写进全局。细分级别的写在 poly 降完之后就是
 * 这种 store_global。 */
static bool
has_constant_global_store_float(nir_shader *s, float want)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_global)
               continue;

            nir_scalar v = nir_scalar_resolved(intr->src[0].ssa, 0);
            if (!nir_scalar_is_const(v))
               continue;

            const float got = nir_scalar_as_float(v);
            if (isnan(want) ? isnan(got) : got == want)
               return true;
         }
      }
   }

   return false;
}

static bool
has_constant_global_store_uint(nir_shader *s, uint32_t want)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_global)
               continue;

            nir_scalar v = nir_scalar_resolved(intr->src[0].ssa, 0);
            if (nir_scalar_is_const(v) && nir_scalar_as_uint(v) == want)
               return true;
         }
      }
   }

   return false;
}

/* 外壳着色器降成计算程序之后的收尾：改阶段、降内部指令、替身 sysval、编译。 */
static void
finish_tcs_and_compile(nir_shader *nir, const char *where)
{
   /* workgroup_size 要在清 info 之前取，它与 info.tess 在同一个联合体里 */
   const unsigned wg = MAX2(1u, (unsigned)nir->info.tess.tcs_vertices_out);

   panvk_nir_lower_poly_to_compute(nir, wg);
   panvk_nir_lower_poly_intrinsics(nir);

   CHECK(nir->info.stage == MESA_SHADER_COMPUTE,
         "%s: the TCS is not compiled as a compute program", where);
   CHECK(nir->info.workgroup_size[0] == wg && nir->info.workgroup_size[1] == 1 &&
            nir->info.workgroup_size[2] == 1,
         "%s: workgroup size %ux%ux%u, want %ux1x1", where,
         nir->info.workgroup_size[0], nir->info.workgroup_size[1],
         nir->info.workgroup_size[2], wg);

   substitute_sysvals_for_test(nir);
   check_leftover_intrinsics(nir, false, where);
   compile_v10(nir, false, false, where);
}

/* 一个外壳着色器用例：存信息、核对输出布局、序列化往返、降成计算程序、编译。
 * want_patch_outputs 是补丁常量占的槽数（patch_outputs_written 的最高位）。
 */
static void
run_tcs_case(const uint32_t *spv, unsigned words, const char *name,
             unsigned want_vertices_out, uint64_t want_per_vertex,
             unsigned want_patch_outputs)
{
   nir_shader *nir = tess_prepare(spv, words, MESA_SHADER_TESS_CTRL);
   if (nir == NULL)
      return;

   /* 外壳着色器不声明域、间隔与绕向（这三个由管线里的域着色器定），存下来是
    * 未指定；与域着色器的一份合并后取域着色器的值。
    */
   struct panvk_tess_info info;
   struct panvk_tess_layout layout;
   panvk_tess_info_fill(&info, &layout, nir);

   CHECK(info.mode == TESS_PRIMITIVE_UNSPECIFIED,
         "%s: the TCS declares domain %u", name, info.mode);
   CHECK(info.spacing == TESS_SPACING_UNSPECIFIED,
         "%s: the TCS declares spacing %u", name, info.spacing);
   CHECK(!info.ccw && !info.points,
         "%s: the TCS declares a winding or point mode", name);
   CHECK(layout.output_patch_size == want_vertices_out,
         "%s: output patch size %u, want %u", name, layout.output_patch_size,
         want_vertices_out);
   CHECK(layout.per_vertex_outputs == want_per_vertex,
         "%s: per-vertex outputs 0x%" PRIx64 ", want 0x%" PRIx64, name,
         layout.per_vertex_outputs, want_per_vertex);
   CHECK(layout.nr_patch_outputs == want_patch_outputs,
         "%s: patch constant slots %u, want %u", name, layout.nr_patch_outputs,
         want_patch_outputs);

   /* 步长与 poly_tcs_out_stride 的算式相同：补丁头部是细分级别 4+2 个字，加补丁
    * 常量的 4 字节槽，加逐顶点输出的 4 字节 × 输出个数 × 输出补丁顶点数，按
    * 4 字节字算完再乘 4。
    */
   const uint32_t want_stride =
      (6u + 4u * want_patch_outputs +
       4u * want_vertices_out * util_bitcount64(want_per_vertex)) * 4u;
   CHECK(layout.output_stride == want_stride,
         "%s: output stride %u, want %u", name, layout.output_stride,
         want_stride);

   /* 序列化往返：读回的值与存进去的逐字段相同（管道缓存命中后用读回的这一份）。 */
   struct blob blob;
   blob_init(&blob);
   panvk_tess_serialize(&blob, &info, &layout);

   struct blob_reader reader;
   blob_reader_init(&reader, blob.data, blob.size);

   struct panvk_tess_info back_info;
   struct panvk_tess_layout back_layout;
   panvk_tess_deserialize(&reader, &back_info, &back_layout);

   CHECK(!reader.overrun, "%s: the serialized tess info overran", name);
   CHECK(back_info.mode == info.mode && back_info.spacing == info.spacing &&
            back_info.points == info.points && back_info.ccw == info.ccw,
         "%s: the tess info did not survive serialization", name);
   CHECK(back_layout.output_patch_size == layout.output_patch_size &&
            back_layout.nr_patch_outputs == layout.nr_patch_outputs &&
            back_layout.per_vertex_outputs == layout.per_vertex_outputs &&
            back_layout.output_stride == layout.output_stride,
         "%s: the TCS output layout did not survive serialization", name);
   blob_finish(&blob);

   /* 驱动在存取信息之后才做 I/O 降低，信息与布局因此按降低前的 NIR 算 */
   tess_lower_io(nir);
   /* 推常量降成 load_push_constant 之后偏移还是表达式，先折成常数才代得掉 */
   nir_opt_constant_folding(nir);

   /* vkgeom 的外壳着色器从推常量取细分级别（运行时的值）。编译期不关心取哪几个
    * 数，这里代成固定的 4；级别取值的用例见 test_tess_levels。
    */
   const struct tess_pc pc = {
      .outer = {4.0f, 4.0f, 4.0f, 4.0f},
      .inner = {4.0f, 4.0f},
   };
   substitute_tess_pc(nir, &pc);
   nir_opt_constant_folding(nir);

   (void)poly_nir_lower_tcs(nir);

   CHECK(count_push_const_loads(nir) == 0,
         "%s: %u push constant loads are left after the substitution", name,
         count_push_const_loads(nir));

   CHECK(count_input_io(nir) == 0 && count_output_io(nir) == 0,
         "%s: %u input and %u output I/O intrinsics left after the poly "
         "lowering",
         name, count_input_io(nir), count_output_io(nir));

   finish_tcs_and_compile(nir, name);
   ralloc_free(nir);
}

/* 输出补丁 1、3、4、32 个控制点的四个真实外壳着色器；tess_tesc_patch 另写一个
 * 补丁输出（location 1，补丁常量因此占两个槽）。
 */
static void
test_tess_control_shader(void)
{
   run_tcs_case(tess_tesc_spv, TESS_TESC_SPV_WORDS, "tesc 3", 3,
                TCS_PER_VERTEX_OUT, 0);
   run_tcs_case(tess_tesc1_spv, TESS_TESC1_SPV_WORDS, "tesc 1", 1,
                TCS_PER_VERTEX_OUT, 0);
   run_tcs_case(tess_tesc4_spv, TESS_TESC4_SPV_WORDS, "tesc 4", 4,
                TCS_PER_VERTEX_OUT, 0);
   run_tcs_case(tess_tesc32_spv, TESS_TESC32_SPV_WORDS, "tesc 32", 32,
                TCS_PER_VERTEX_OUT, 0);
   run_tcs_case(tess_tesc_patch_spv, TESS_TESC_PATCH_SPV_WORDS, "tesc patch",
                3, TCS_PER_VERTEX_OUT, 2);
}

/* 细分级别的六个取值：0、0.5、1、64、65、NaN。级别是运行时的值（vkgeom 由推常量
 * 给，这六个数在它的 tess-level-0/半/1/64/clamp/nan 六项里各运行一次），编译期能核对
 * 的是"poly 降完之后写进外壳输出缓冲的就是这个值，没有被钳"。钳位与取整都在运行时
 * 的细分器里（src/poly/cl/tessellator.h），不在编译期。
 */
static void
test_tess_levels(void)
{
   static const float levels[] = {
      0.0f, 0.5f, 1.0f, 64.0f, 65.0f, NAN,
   };
   static const char *const names[] = {"0", "0.5", "1", "64", "65", "NaN"};

   for (unsigned i = 0; i < ARRAY_SIZE(levels); i++) {
      nir_shader *nir = tess_prepare(tess_tesc_spv, TESS_TESC_SPV_WORDS,
                                     MESA_SHADER_TESS_CTRL);
      if (nir == NULL)
         return;

      tess_lower_io(nir);
      nir_opt_constant_folding(nir);

      const struct tess_pc pc = {
         .outer = {levels[i], levels[i], levels[i], levels[i]},
         .inner = {levels[i], levels[i]},
      };

      substitute_tess_pc(nir, &pc);
      nir_opt_constant_folding(nir);

      (void)poly_nir_lower_tcs(nir);

      char where[64];
      snprintf(where, sizeof(where), "tcs level %s", names[i]);

      CHECK(count_push_const_loads(nir) == 0,
            "%s: %u push constant loads are left after the substitution", where,
            count_push_const_loads(nir));

      CHECK(has_constant_global_store_float(nir, levels[i]),
            "%s: the level is not written to the TCS output buffer as-is",
            where);

      finish_tcs_and_compile(nir, where);
      ralloc_free(nir);
   }
}

/* 补丁控制点是动态状态，编译期不知道：poly 把它降成读 poly_tess_params 的
 * input_patch_size（外壳）与 output_patch_size（域）。这里手写一段只把
 * gl_PatchVerticesIn 写成补丁常量的外壳程序，走同一条降低，核对取数的字段位置，
 * 再把参数缓冲里的那个字按 vkgeom 的真实取值 1、3、4、32 代入，核对值原样流进
 * 外壳输出缓冲的写。运行时这四个值由 poly_tess_params 的 input_patch_size 与
 * output_patch_size 提供。
 */
struct param_field_subst {
   uint64_t addr;
   uint32_t value;
   unsigned replaced;
};

static bool
substitute_param_field_impl(nir_builder *b, nir_intrinsic_instr *intr,
                            void *data)
{
   struct param_field_subst *sub = data;

   if ((intr->intrinsic != nir_intrinsic_load_global_constant &&
        intr->intrinsic != nir_intrinsic_load_global) ||
       intr->def.bit_size != 32 || intr->def.num_components != 1)
      return false;

   const nir_const_value *addr = nir_src_as_const_value(intr->src[0]);
   if (addr == NULL || addr->u64 != sub->addr)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def_replace(&intr->def, nir_imm_int(b, (int32_t)sub->value));
   sub->replaced++;
   return true;
}

static void
test_tess_patch_vertices_dynamic(void)
{
   static const unsigned values[] = {1, 3, 4, 32};

   for (unsigned i = 0; i < ARRAY_SIZE(values); i++) {
      nir_builder b = nir_builder_init_simple_shader(
         MESA_SHADER_TESS_CTRL, pan_get_nir_shader_compiler_options(GPU_ARCH),
         "tcs patch vertices");
      nir_shader *s = b.shader;

      s->info.tess.tcs_vertices_out = 1;
      s->info.patch_outputs_written = 1;

      /* 补丁常量 location 0：poly 把它写到补丁输出区 */
      nir_store_output(&b, nir_load_patch_vertices_in(&b),
                       nir_imm_int(&b, 0), .base = 0, .write_mask = 0x1,
                       .src_type = nir_type_uint32,
                       .io_semantics.location = VARYING_SLOT_PATCH0,
                       .io_semantics.num_slots = 1);

      (void)poly_nir_lower_tcs(s);

      nir_inline_sysval(s, nir_intrinsic_load_tess_param_buffer_poly,
                        TESS_PARAM_TEST_ADDR);
      nir_opt_constant_folding(s);

      char where[64];
      snprintf(where, sizeof(where), "tcs patch vertices %u", values[i]);

      /* 取数落在 input_patch_size 上 */
      struct param_field_subst sub = {
         .addr = TESS_PARAM_TEST_ADDR +
                 offsetof(struct poly_tess_params, input_patch_size),
         .value = values[i],
      };
      nir_shader_intrinsics_pass(s, substitute_param_field_impl,
                                 nir_metadata_control_flow, &sub);

      CHECK(sub.replaced == 1,
            "%s: %u reads of poly_tess_params::input_patch_size, want 1", where,
            sub.replaced);

      nir_opt_constant_folding(s);
      CHECK(has_constant_global_store_uint(s, values[i]),
            "%s: the value did not reach the TCS output buffer", where);

      substitute_sysvals_for_test(s);
      check_leftover_intrinsics(s, false, where);

      ralloc_free(s);
   }
}

/* 程序里有几条写某个输出的 I/O 指令。点模式的硬件变体写的点大小是一条这样的写。 */
static unsigned
count_output_stores(nir_shader *s, gl_varying_slot location)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_output &&
                intr->intrinsic != nir_intrinsic_store_per_vertex_output)
               continue;

            if (nir_intrinsic_io_semantics(intr).location == location)
               n++;
         }
      }
   }

   return n;
}

static bool
has_output_store(nir_shader *s, gl_varying_slot location)
{
   return count_output_stores(s, location) > 0;
}

/* 写输出的指令里有没有某个分量是常数 want（域着色器降完之后输出仍是 I/O 指令，
 * 补丁控制点数、补丁号这些运行时的值折叠之后就成了常量）。
 */
static bool
has_constant_output_component(nir_shader *s, float want)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_output &&
                intr->intrinsic != nir_intrinsic_store_per_vertex_output)
               continue;

            for (unsigned c = 0; c < intr->src[0].ssa->num_components; c++) {
               nir_scalar v = nir_scalar_resolved(intr->src[0].ssa, c);
               if (nir_scalar_is_const(v) && nir_scalar_as_float(v) == want)
                  return true;
            }
         }
      }
   }

   return false;
}

/* 一个域着色器用例：真实输入声明的执行模式、存下来的信息、硬件变体改 VERTEX 后
 * 编一遍；want_sw 时再按软件顶点着色器的编法编一遍（编译期不知道绘制时会不会接
 * 几何着色器，所以两种都核对）。点模式的模块在硬件变体里要补一条点大小写。
 */
static void
run_tes_case(const uint32_t *spv, unsigned words, const char *name,
             enum tess_primitive_mode want_mode,
             enum gl_tess_spacing want_spacing, bool want_points, bool want_sw)
{
   nir_shader *hw = tess_prepare(spv, words, MESA_SHADER_TESS_EVAL);
   if (hw == NULL)
      return;

   CHECK(hw->info.tess._primitive_mode == want_mode,
         "%s: declares domain %u, want %u", name,
         hw->info.tess._primitive_mode, want_mode);
   CHECK(hw->info.tess.spacing == want_spacing,
         "%s: declares spacing %u, want %u", name, hw->info.tess.spacing,
         want_spacing);
   CHECK(hw->info.tess.ccw && hw->info.tess.point_mode == want_points,
         "%s: declares winding %d and point mode %d, want ccw and %d", name,
         hw->info.tess.ccw, hw->info.tess.point_mode, want_points);

   struct panvk_tess_info info;
   struct panvk_tess_layout layout;
   panvk_tess_info_fill(&info, &layout, hw);
   CHECK(info.mode == want_mode && info.spacing == want_spacing && info.ccw &&
            info.points == want_points,
         "%s: the stored tess info does not match the shader", name);
   CHECK(layout.output_patch_size == 0 && layout.per_vertex_outputs == 0,
         "%s: a TES stored a TCS output layout", name);

   /* 驱动在存取信息之后才做 I/O 降低 */
   tess_lower_io(hw);

   /* 硬件变体：改成 VERTEX 阶段，作 IDVS 的顶点着色器 */
   (void)poly_nir_lower_tes(hw, true);
   pan_nir_move_point_size_after_outputs(hw);

   CHECK(hw->info.stage == MESA_SHADER_VERTEX && hw->info.vs.tes_poly,
         "%s: the hardware variant is not a hardware vertex shader", name);

   /* 点模式：poly 补一条 gl_PointSize = 1.0 的写，驱动在编译前把它的槽挪到已有
    * 输出之后（pan_nir_poly.h 的 pan_nir_move_point_size_after_outputs）。没有
    * 点模式的模块不写这一条。
    */
   CHECK(has_output_store(hw, VARYING_SLOT_PSIZ) == want_points,
         "%s: the hardware variant %s a point size write", name,
         want_points ? "does not have" : "has");

   panvk_nir_lower_poly_intrinsics(hw);

   CHECK(count_input_io(hw) == 0,
         "%s: %u inputs are still read through I/O after the TES lowering", name,
         count_input_io(hw));
   CHECK(count_output_io(hw) > 0,
         "%s: the hardware variant writes no vertex output", name);

   substitute_sysvals_for_test(hw);
   check_leftover_intrinsics(hw, false, name);
   compile_v10(hw, false, false, name);
   ralloc_free(hw);

   if (!want_sw)
      return;

   /* 软件变体：留在域阶段时把输出写改成写顶点输出缓冲，再改成 VERTEX 阶段，按
    * 软件顶点着色器编（非 IDVS，由 RUN_COMPUTE 派发）。
    */
   nir_shader *sw = tess_prepare(spv, words, MESA_SHADER_TESS_EVAL);
   tess_lower_io(sw);

   (void)poly_nir_lower_tes(sw, false);
   (void)poly_nir_lower_vs_before_gs(sw);
   sw->info.stage = MESA_SHADER_VERTEX;
   memset(&sw->info.vs, 0, sizeof(sw->info.vs));

   /* 与 panvk_compile_nir 同序：先后处理（含输出改写），再走软件顶点着色器的降低 */
   panvk_nir_postprocess(sw, BOARD_GPU_ID, true);
   lower_vs_sw_for_test(sw);

   CHECK(count_viewport_sysvals(sw) == 0,
         "%s: the software TES stores a viewport-transformed position", name);
   CHECK(count_output_io(sw) == 0,
         "%s: %u shader output writes are left in the software TES", name,
         count_output_io(sw));
   CHECK(sw->xfb_info == NULL,
         "%s: the software TES still carries transform feedback info", name);

   substitute_sysvals_for_test(sw);
   check_leftover_intrinsics(sw, false, name);
   compile_v10_postprocessed(sw, true, false, name);
   ralloc_free(sw);
}

/* 三个域的真实域着色器、读补丁输入的一份、带流输出的一份（要软件变体）。 */
static void
test_tess_eval_shader(void)
{
   run_tes_case(tess_tri_spv, TESS_TRI_SPV_WORDS, "tes tri",
                TESS_PRIMITIVE_TRIANGLES, TESS_SPACING_EQUAL, false, false);
   run_tes_case(tess_quad_spv, TESS_QUAD_SPV_WORDS, "tes quad",
                TESS_PRIMITIVE_QUADS, TESS_SPACING_EQUAL, false, false);
   run_tes_case(tess_iso_spv, TESS_ISO_SPV_WORDS, "tes iso",
                TESS_PRIMITIVE_ISOLINES, TESS_SPACING_EQUAL, false, false);
   run_tes_case(tess_patch_spv, TESS_PATCH_SPV_WORDS, "tes patch",
                TESS_PRIMITIVE_TRIANGLES, TESS_SPACING_EQUAL, false, false);
   run_tes_case(tess_iso_xfb_spv, TESS_ISO_XFB_SPV_WORDS, "tes iso xfb",
                TESS_PRIMITIVE_ISOLINES, TESS_SPACING_EQUAL, false, true);
}

/* ============== 细分之后的图元号：域段写、几何段与像素段读 ============== */

/* rast 段里读顶点参数缓冲的条数。几何段的输出由 rast 段重运行同一段程序取（主段只
 * 发索引，输出值被死代码消掉），应用读的 gl_PrimitiveIDIn 在 rast 段活着：前一段
 * 是域段时它是读顶点输出缓冲的补丁号（poly_load_per_vertex_input 每条要取一次
 * 顶点参数缓冲：取输出掩码算槽偏移、取地址），前一段不是域段时取调用号，没有这
 * 些读。 */
static unsigned
count_vertex_param_loads(nir_shader *s)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic == nir_intrinsic_load_vertex_param_buffer_poly)
               n++;
         }
      }
   }

   return n;
}

/* 域段软件变体（下一阶段是几何段）：入口末尾多一条写 VARYING_SLOT_PRIMITIVE_ID
 * 的输出，outputs_written 随之置位；按软件顶点着色器的整条路径编一遍，输出写进
 * 顶点输出缓冲。下一阶段不是几何段时不写（硬件变体直接画细分点，像素段要补丁号
 * 由驱动在编译入口补，见硬件变体那一支）。
 */
static void
test_tes_primid_sw(void)
{
   /* 下一阶段是几何段：写补丁号，整条软件路径编一遍 */
   nir_shader *sw = tess_prepare(tess_tri_spv, TESS_TRI_SPV_WORDS,
                                 MESA_SHADER_TESS_EVAL);
   if (sw == NULL)
      return;

   sw->info.next_stage = MESA_SHADER_GEOMETRY;
   tess_lower_io(sw);

   (void)poly_nir_lower_tes(sw, false);
   CHECK(count_output_stores(sw, VARYING_SLOT_PRIMITIVE_ID) == 1,
         "tes sw (next geometry): %u primitive id writes, want 1",
         count_output_stores(sw, VARYING_SLOT_PRIMITIVE_ID));
   CHECK(sw->info.outputs_written & VARYING_BIT_PRIMITIVE_ID,
         "tes sw (next geometry): outputs_written misses the primitive id bit");

   (void)poly_nir_lower_vs_before_gs(sw);
   sw->info.stage = MESA_SHADER_VERTEX;
   memset(&sw->info.vs, 0, sizeof(sw->info.vs));

   panvk_nir_postprocess(sw, BOARD_GPU_ID, true);
   lower_vs_sw_for_test(sw);

   substitute_sysvals_for_test(sw);
   check_leftover_intrinsics(sw, false, "tes sw primid");
   compile_v10_postprocessed(sw, true, false, "tes sw primid");
   ralloc_free(sw);

   /* 下一阶段不是几何段（缺省 NONE）：不写 */
   nir_shader *plain = tess_prepare(tess_tri_spv, TESS_TRI_SPV_WORDS,
                                    MESA_SHADER_TESS_EVAL);
   if (plain == NULL)
      return;

   tess_lower_io(plain);
   (void)poly_nir_lower_tes(plain, false);
   CHECK(count_output_stores(plain, VARYING_SLOT_PRIMITIVE_ID) == 0,
         "tes sw (no next stage): %u primitive id writes, want 0",
         count_output_stores(plain, VARYING_SLOT_PRIMITIVE_ID));
   ralloc_free(plain);
}

/* 后处理（pan_nir_lower_store_component 按 base + 偏移把同槽的写并成一条）之后：
 * 图元号恰好一条、单分量，位置仍是一条四分量的写，两条不同槽。补丁号的写与位置
 * 的写同槽时两条并成一条以 PRIMITIVE_ID 为语义的四分量写，后端在 PRIMITIVE_ID
 * 输出写"单分量、32 位"的断言上中止进程。 */
static void
check_primid_store_alone(nir_shader *s, const char *where)
{
   unsigned primid = 0, primid_comps = 0, primid_base = ~0u;
   unsigned pos = 0, pos_comps = 0, pos_base = ~0u;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_output)
               continue;

            const unsigned loc = nir_intrinsic_io_semantics(intr).location;
            if (loc == VARYING_SLOT_PRIMITIVE_ID) {
               primid++;
               primid_comps = intr->src[0].ssa->num_components;
               primid_base = nir_intrinsic_base(intr);
            } else if (loc == VARYING_SLOT_POS) {
               pos++;
               pos_comps = intr->src[0].ssa->num_components;
               pos_base = nir_intrinsic_base(intr);
            }
         }
      }
   }

   CHECK(primid == 1 && primid_comps == 1,
         "%s: %u primitive id writes with %u components after postprocess, "
         "want 1 with 1",
         where, primid, primid_comps);
   CHECK(pos == 1 && pos_comps == 4,
         "%s: %u position writes with %u components after postprocess, want 1 "
         "with 4",
         where, pos, pos_comps);
   CHECK(primid_base != pos_base,
         "%s: the primitive id and the position share driver location %u",
         where, pos_base);
}

/* 域段硬件变体：驱动在像素段读图元号时，在 I/O 降低之后补一条补丁号输出
 * （pan_nir_poly.h 的 pan_nir_add_primitive_id_output，驱动调同一个函数），poly
 * 改成 VERTEX 之后保留它，outputs_written 带着这一位——绘制时 tiler 的
 * primitive_index_override 按它置位。不补时硬件变体自己不写：不用细分的绘制编出
 * 的二进制因此不变。
 */
static void
test_tes_primid_hw(void)
{
   /* 像素段读图元号：驱动补的输出经过 poly 改写与内部指令降低后还在 */
   nir_shader *hw = tess_prepare(tess_tri_spv, TESS_TRI_SPV_WORDS,
                                 MESA_SHADER_TESS_EVAL);
   if (hw == NULL)
      return;

   tess_lower_io(hw);
   pan_nir_add_primitive_id_output(hw);

   (void)poly_nir_lower_tes(hw, true);
   pan_nir_move_point_size_after_outputs(hw);

   CHECK(hw->info.stage == MESA_SHADER_VERTEX && hw->info.vs.tes_poly,
         "tes hw primid: the hardware variant is not a hardware vertex shader");
   CHECK(count_output_stores(hw, VARYING_SLOT_PRIMITIVE_ID) == 1,
         "tes hw primid: %u primitive id writes, want 1",
         count_output_stores(hw, VARYING_SLOT_PRIMITIVE_ID));
   CHECK(hw->info.outputs_written & VARYING_BIT_PRIMITIVE_ID,
         "tes hw primid: outputs_written misses the primitive id bit");

   panvk_nir_lower_poly_intrinsics(hw);
   substitute_sysvals_for_test(hw);
   check_leftover_intrinsics(hw, false, "tes hw primid");
   pan_postprocess_nir(hw, BOARD_GPU_ID);
   check_primid_store_alone(hw, "tes hw primid");
   compile_v10_postprocessed(hw, false, false, "tes hw primid");
   ralloc_free(hw);

   /* 像素段不读图元号：驱动不补，硬件变体自己也不写 */
   nir_shader *plain = tess_prepare(tess_tri_spv, TESS_TRI_SPV_WORDS,
                                    MESA_SHADER_TESS_EVAL);
   if (plain == NULL)
      return;

   tess_lower_io(plain);
   (void)poly_nir_lower_tes(plain, true);
   pan_nir_move_point_size_after_outputs(plain);
   CHECK(count_output_stores(plain, VARYING_SLOT_PRIMITIVE_ID) == 0,
         "tes hw (fs does not read): %u primitive id writes, want 0",
         count_output_stores(plain, VARYING_SLOT_PRIMITIVE_ID));
   ralloc_free(plain);
}

/* 几何段：前一段是域段时读补丁号输入（gs_primid 只读 gl_PrimitiveIDIn；主段只发
 * 索引、输出值被死代码消掉，活着的读在 rast 段——它重运行同一段程序取输出值），
 * rast 段里要有顶点输出缓冲的读；前一段不是域段时图元号取调用号，两条链路的
 * rast 段读顶点参数缓冲的条数差出补丁号那几条。不接细分的几何段 prev_stage 是
 * NONE，poly 的这一趟不动它，主段与 rast 生成的 NIR 应与参照相同（逐字核对用
 * PANVK_TEST_DUMP_NIR 导出）。 */
static void
test_gs_primid(void)
{
   nir_shader *gs = spirv_to_nir_for_test(gs_primid_spv, GS_PRIMID_SPV_WORDS,
                                          MESA_SHADER_GEOMETRY);
   if (gs == NULL)
      return;

   nir_lower_system_values(gs);
   pan_preprocess_nir(gs, BOARD_GPU_ID);
   pan_nir_lower_texture_early(gs, BOARD_GPU_ID);

   gs->info.prev_stage = MESA_SHADER_TESS_EVAL;
   struct panvk_gs_nir segs_tes;
   const bool lowered_tes = panvk_nir_lower_gs(gs, &segs_tes);
   CHECK(lowered_tes, "gs after tes: panvk_nir_lower_gs failed");
   if (lowered_tes) {
      substitute_sysvals_for_test(segs_tes.main);
      check_leftover_intrinsics(segs_tes.main, false, "gs after tes main");
      compile_v10(segs_tes.main, false, true, "gs after tes main");
   }

   nir_shader *plain = spirv_to_nir_for_test(
      gs_primid_spv, GS_PRIMID_SPV_WORDS, MESA_SHADER_GEOMETRY);
   if (plain == NULL)
      return;

   nir_lower_system_values(plain);
   pan_preprocess_nir(plain, BOARD_GPU_ID);
   pan_nir_lower_texture_early(plain, BOARD_GPU_ID);

   struct panvk_gs_nir segs_plain;
   const bool lowered_plain = panvk_nir_lower_gs(plain, &segs_plain);
   CHECK(lowered_plain, "gs without tess: panvk_nir_lower_gs failed");
   if (lowered_plain) {
      substitute_sysvals_for_test(segs_plain.main);
      check_leftover_intrinsics(segs_plain.main, false,
                                "gs without tess main");
      compile_v10(segs_plain.main, false, true, "gs without tess main");
   }

   if (lowered_tes && lowered_plain) {
      /* 两条链路的 rast 段各数一遍：细分那一条多出的读就是补丁号。 */
      const unsigned loads_tes = count_vertex_param_loads(segs_tes.rast);
      const unsigned loads_plain = count_vertex_param_loads(segs_plain.rast);
      CHECK(loads_tes > loads_plain,
            "gs after tes: rast has %u vertex param loads, the plain chain has "
            "%u: the primitive id is not read from the vertex output buffer",
            loads_tes, loads_plain);
   }

   ralloc_free(segs_tes.count);
   ralloc_free(segs_tes.rast);
   ralloc_free(segs_tes.pre);
   ralloc_free(gs);
   ralloc_free(segs_plain.count);
   ralloc_free(segs_plain.rast);
   ralloc_free(segs_plain.pre);
   ralloc_free(plain);
}

/* ============== 裁剪与剔除距离：外壳与域着色器 ============== */

/* 还带着 compact 标记的距离变量有几条。裁剪与剔除距离在 SPIR-V 里是紧凑的标量
 * 数组，外壳的输入与输出、域着色器的输入还多一层逐调用或逐顶点的数组。poly 把阶段
 * 改成计算（外壳）或顶点（域着色器的硬件变体）之后，nir_is_arrayed_io 不再认这两个
 * 阶段，nir_validate 的 compact 检查（数组元素必须是标量）因此失败。降成 vec4 槽
 * 之后这些变量要么被换成不紧凑的 vec4 数组，要么被标成函数临时变量。
 */
static unsigned
count_compact_distance_vars(nir_shader *s)
{
   unsigned n = 0;

   nir_foreach_variable_with_modes(var, s,
                                   nir_var_shader_in | nir_var_shader_out) {
      if (var->data.compact &&
          (var->data.location == VARYING_SLOT_CLIP_DIST0 ||
           var->data.location == VARYING_SLOT_CULL_DIST0))
         n++;
   }

   return n;
}

/* 某个 varying 槽上有没有不紧凑的 vec4 数组变量（距离降成 vec4 槽之后的形状）。
 * 逐调用的数组多一层，取到元素再判。
 */
static bool
has_vec4_distance_var(nir_shader *s, gl_varying_slot location)
{
   nir_foreach_variable_with_modes(var, s,
                                   nir_var_shader_in | nir_var_shader_out) {
      if (var->data.location != location || var->data.compact ||
          !glsl_type_is_array(var->type))
         continue;

      const struct glsl_type *elem = glsl_get_array_element(var->type);
      if (glsl_type_is_array(elem))
         elem = glsl_get_array_element(elem);

      if (glsl_type_is_vector(elem) && glsl_get_length(elem) == 4)
         return true;
   }

   return false;
}

/* 与驱动同序走到 I/O 降低之前：先做 vk_nir 的两步（从仍分开的两个内建变量收集
 * 个数、再合并 clip 与 cull），再做 panvk_preprocess_nir 的第一步，最后做驱动在
 * compile_shader 里、panvk_lower_nir 之前做的距离降低。lower_cull_inside 为真时
 * 另给剔除距离补插值量（只有域着色器要，外壳的插值量没人读）。
 */
static nir_shader *
tess_prepare_distances(const uint32_t *spv, unsigned words,
                       mesa_shader_stage stage, bool lower_cull_inside)
{
   nir_shader *nir = spirv_to_nir_vk_for_test(spv, words, stage);
   if (nir == NULL)
      return NULL;

   nir_gather_clip_cull_distance_sizes_from_vars(nir);
   nir_merge_clip_cull_distance_vars(nir);

   nir_lower_io_vars_to_temporaries(nir, nir_shader_get_entrypoint(nir),
                                    nir_var_shader_out);
   nir_lower_system_values(nir);
   pan_preprocess_nir(nir, BOARD_GPU_ID);

   (void)panvk_nir_lower_clip_cull_distance_to_vec4s(nir);
   if (lower_cull_inside)
      (void)panvk_nir_lower_vs_cull_distances(nir);

   /* 与 panvk_lower_nir 的末尾同序：距离降低把紧凑数组标成 shader_temp，这里
    * 把它转成函数临时变量，后端才能降成 SSA 并删掉那条写旧变量的死语句。 */
   nir_lower_global_vars_to_local(nir);

   nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
   return nir;
}

/* 顶点阶段：写 gl_ClipDistance 的顶点着色器走软件变体（细分管线的下一阶段是外壳
 * 着色器，输入是软件顶点着色器写的控制点）。距离降低与硬件变体共用一份 NIR。
 */
static void
run_vs_clip_case(const uint32_t *spv, unsigned words, const char *name)
{
   nir_shader *vs = tess_prepare_distances(spv, words, MESA_SHADER_VERTEX, true);
   if (vs == NULL)
      return;

   CHECK(vs->info.clip_distance_array_size == 1,
         "%s: the vertex shader declares %u clip distances, want 1", name,
         vs->info.clip_distance_array_size);
   CHECK(count_compact_distance_vars(vs) == 0,
         "%s: %u compact distance variables are left in the vertex shader", name,
         count_compact_distance_vars(vs));
   CHECK(has_vec4_distance_var(vs, VARYING_SLOT_CLIP_DIST0),
         "%s: the vertex shader has no vec4 clip distance slot", name);

   nir_assign_io_var_locations(vs, nir_var_shader_out);
   nir_lower_io(vs, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);

   /* 驱动的 panvk_compile_nir 调的同一个函数 */
   panvk_nir_postprocess(vs, BOARD_GPU_ID, true);

   nir_shader_intrinsics_pass(vs, lower_vs_input_to_attribute,
                              nir_metadata_control_flow, NULL);
   lower_vs_sw_for_test(vs);

   substitute_sysvals_for_test(vs);
   check_leftover_intrinsics(vs, false, name);
   dump_nir(vs, name);
   compile_v10_postprocessed(vs, true, false, name);

   ralloc_free(vs);
}

/* 外壳着色器：输出是每调用一份的逐顶点输出，裁剪与剔除距离各占一组 vec4 槽，
 * 与顶点、几何阶段同一套布局。has_cull 为真时另声明剔除距离。
 */
static void
run_tcs_clip_case(const uint32_t *spv, unsigned words, const char *name,
                  bool has_cull)
{
   nir_shader *nir =
      tess_prepare_distances(spv, words, MESA_SHADER_TESS_CTRL, false);
   if (nir == NULL)
      return;

   CHECK(nir->info.clip_distance_array_size == 1,
         "%s: the control shader declares %u clip distances, want 1", name,
         nir->info.clip_distance_array_size);
   CHECK(nir->info.cull_distance_array_size == (has_cull ? 1u : 0u),
         "%s: the control shader declares %u cull distances, want %u", name,
         nir->info.cull_distance_array_size, has_cull ? 1u : 0u);

   CHECK(count_compact_distance_vars(nir) == 0,
         "%s: %u compact distance variables are left in the control shader",
         name, count_compact_distance_vars(nir));
   CHECK(has_vec4_distance_var(nir, VARYING_SLOT_CLIP_DIST0),
         "%s: the control shader has no vec4 clip distance slot", name);
   CHECK(has_vec4_distance_var(nir, VARYING_SLOT_CULL_DIST0) == has_cull,
         "%s: the control shader %s a vec4 cull distance slot", name,
         has_cull ? "has no" : "has");

   /* 逐顶点输出的位图要带上距离的槽：外壳输出缓冲按它算步长与地址，域着色器
    * 按它从外壳输出缓冲取 gl_in[].gl_ClipDistance。
    */
   struct panvk_tess_info info;
   struct panvk_tess_layout layout;
   panvk_tess_info_fill(&info, &layout, nir);

   CHECK(layout.per_vertex_outputs & VARYING_BIT_CLIP_DIST0,
         "%s: CLIP_DIST0 is not a per-vertex output", name);
   CHECK(!!(layout.per_vertex_outputs & VARYING_BIT_CULL_DIST0) == has_cull,
         "%s: CULL_DIST0 %s a per-vertex output", name,
         has_cull ? "is not" : "is");

   tess_lower_io(nir);
   (void)poly_nir_lower_tcs(nir);

   CHECK(count_input_io(nir) == 0 && count_output_io(nir) == 0,
         "%s: %u input and %u output I/O intrinsics left after the poly "
         "lowering",
         name, count_input_io(nir), count_output_io(nir));

   finish_tcs_and_compile(nir, name);
   ralloc_free(nir);
}

/* 域着色器：硬件变体与软件变体。硬件变体的输入从外壳输出缓冲取（逐调用数组），
 * 输出是硬件 varying；软件变体把输出写进顶点输出缓冲，给几何链读。剔除距离另写
 * 一份插值量，片元着色器按它判剔除。
 */
static void
run_tes_clip_case(const uint32_t *spv, unsigned words, const char *name,
                  bool has_cull)
{
   nir_shader *hw =
      tess_prepare_distances(spv, words, MESA_SHADER_TESS_EVAL, true);
   if (hw == NULL)
      return;

   CHECK(hw->info.clip_distance_array_size == 1,
         "%s: the evaluation shader declares %u clip distances, want 1", name,
         hw->info.clip_distance_array_size);
   CHECK(hw->info.cull_distance_array_size == (has_cull ? 1u : 0u),
         "%s: the evaluation shader declares %u cull distances, want %u", name,
         hw->info.cull_distance_array_size, has_cull ? 1u : 0u);

   CHECK(count_compact_distance_vars(hw) == 0,
         "%s: %u compact distance variables are left in the evaluation shader",
         name, count_compact_distance_vars(hw));
   CHECK(has_vec4_distance_var(hw, VARYING_SLOT_CLIP_DIST0),
         "%s: the evaluation shader has no vec4 clip distance slot", name);
   CHECK(has_vec4_distance_var(hw, VARYING_SLOT_CULL_DIST0) == has_cull,
         "%s: the evaluation shader %s a vec4 cull distance slot", name,
         has_cull ? "has no" : "has");

   tess_lower_io(hw);

   /* 剔除距离的原值照写，插值量另写进两个单独的槽（见 panvk_clip_cull.h） */
   CHECK(has_output_store(hw, VARYING_SLOT_CULL_DIST0) == has_cull,
         "%s: the evaluation shader %s the cull distance", name,
         has_cull ? "does not write" : "writes");
   CHECK(has_output_store(hw, PANVK_CULL_INSIDE_SLOT0) == has_cull,
         "%s: the evaluation shader %s the cull inside value", name,
         has_cull ? "does not write" : "writes");

   (void)poly_nir_lower_tes(hw, true);
   pan_nir_move_point_size_after_outputs(hw);

   CHECK(hw->info.stage == MESA_SHADER_VERTEX && hw->info.vs.tes_poly,
         "%s: the hardware variant is not a hardware vertex shader", name);
   CHECK(count_input_io(hw) == 0,
         "%s: %u inputs are still read through I/O after the TES lowering", name,
         count_input_io(hw));

   panvk_nir_lower_poly_intrinsics(hw);
   substitute_sysvals_for_test(hw);
   check_leftover_intrinsics(hw, false, name);
   compile_v10(hw, false, false, name);
   ralloc_free(hw);

   /* 软件变体：下一阶段有几何着色器时编（开发板 vert_tess_geom 那一组）。留在域阶段
    * 时把输出写改成写顶点输出缓冲，再改成 VERTEX 阶段按软件顶点着色器编。
    */
   nir_shader *sw =
      tess_prepare_distances(spv, words, MESA_SHADER_TESS_EVAL, true);
   tess_lower_io(sw);

   (void)poly_nir_lower_tes(sw, false);
   (void)poly_nir_lower_vs_before_gs(sw);
   sw->info.stage = MESA_SHADER_VERTEX;
   memset(&sw->info.vs, 0, sizeof(sw->info.vs));

   panvk_nir_postprocess(sw, BOARD_GPU_ID, true);
   lower_vs_sw_for_test(sw);

   CHECK(count_output_io(sw) == 0,
         "%s: %u shader output writes are left in the software evaluation "
         "shader",
         name, count_output_io(sw));

   substitute_sysvals_for_test(sw);
   check_leftover_intrinsics(sw, false, name);
   compile_v10_postprocessed(sw, true, false, name);
   ralloc_free(sw);
}

/* dEQP-VK.clipping.user_defined.clip_distance.vert_tess 的三个阶段：顶点、外壳、
 * 域着色器都在 gl_PerVertex 块里声明 gl_ClipDistance[1]，外壳逐调用复制、域按
 * 重心坐标插值。另有一组同时声明 gl_ClipDistance 与 gl_CullDistance 的外壳与域
 * 着色器，核对两条距离各占一组槽、剔除距离另写插值量。
 */
static void
test_tess_clip_cull_distance(void)
{
   run_vs_clip_case(clip_tess_vs_spv, CLIP_TESS_VS_SPV_WORDS, "clip vs");

   run_tcs_clip_case(clip_tess_tesc_spv, CLIP_TESS_TESC_SPV_WORDS, "clip tesc",
                     false);
   run_tes_clip_case(clip_tess_tese_spv, CLIP_TESS_TESE_SPV_WORDS, "clip tese",
                     false);

   run_tcs_clip_case(clip_cull_tess_tesc_spv, CLIP_CULL_TESS_TESC_SPV_WORDS,
                     "clip cull tesc", true);
   run_tes_clip_case(clip_cull_tess_tese_spv, CLIP_CULL_TESS_TESE_SPV_WORDS,
                     "clip cull tese", true);
}

/* 执行模式的全部取值：域三个（另有未指定）、间隔三种（另有未指定）、绕向两个、
 * 点模式开与关，共 64 种。用真实的三角形域模块改 NIR 里的执行模式。
 */
static void
test_tes_execution_modes(void)
{
   static const enum tess_primitive_mode modes[] = {
      TESS_PRIMITIVE_UNSPECIFIED,
      TESS_PRIMITIVE_TRIANGLES,
      TESS_PRIMITIVE_QUADS,
      TESS_PRIMITIVE_ISOLINES,
   };
   static const enum gl_tess_spacing spacings[] = {
      TESS_SPACING_UNSPECIFIED,
      TESS_SPACING_EQUAL,
      TESS_SPACING_FRACTIONAL_ODD,
      TESS_SPACING_FRACTIONAL_EVEN,
   };

   for (unsigned m = 0; m < ARRAY_SIZE(modes); m++) {
      for (unsigned s = 0; s < ARRAY_SIZE(spacings); s++) {
         for (unsigned w = 0; w < 2; w++) {
            for (unsigned p = 0; p < 2; p++) {
               nir_shader *nir = tess_prepare(tess_tri_spv, TESS_TRI_SPV_WORDS,
                                              MESA_SHADER_TESS_EVAL);
               if (nir == NULL)
                  return;

               nir->info.tess._primitive_mode = modes[m];
               nir->info.tess.spacing = spacings[s];
               nir->info.tess.ccw = w != 0;
               nir->info.tess.point_mode = p != 0;

               struct panvk_tess_info info;
               struct panvk_tess_layout layout;
               panvk_tess_info_fill(&info, &layout, nir);
               CHECK(info.mode == modes[m] && info.spacing == spacings[s] &&
                        info.ccw == (w != 0) && info.points == (p != 0),
                     "tes modes %u/%u/%u/%u: the stored info does not match", m,
                     s, w, p);

               tess_lower_io(nir);

               (void)poly_nir_lower_tes(nir, true);
               pan_nir_move_point_size_after_outputs(nir);
               panvk_nir_lower_poly_intrinsics(nir);
               substitute_sysvals_for_test(nir);

               char where[64];
               snprintf(where, sizeof(where), "tes modes %u/%u/%u/%u", m, s, w,
                        p);
               check_leftover_intrinsics(nir, false, where);
               compile_v10(nir, false, false, where);
               ralloc_free(nir);
            }
         }
      }
   }
}

/* 细分信息与输出布局的序列化往返。外壳着色器存的一份是零值（域、间隔、绕向与点
 * 模式全为未指定），run_tcs_case 往返的就是这一份；域着色器的非零四字段此前没经过
 * 序列化。这里按头文件的每个取值各走一遍，共 3 × 3 × 2 × 2 种。等值线、分数奇数
 * 间隔、点模式开、顺时针这一组的四个字节是 3、2、1、0，互不相同，字段次序写错也能
 * 发现。布局取真实外壳着色器的一份，与信息同一趟存。
 */
static void
test_tess_serialize(void)
{
   nir_shader *tcs = tess_prepare(tess_tesc32_spv, TESS_TESC32_SPV_WORDS,
                                  MESA_SHADER_TESS_CTRL);
   if (tcs == NULL)
      return;

   struct panvk_tess_info tcs_info;
   struct panvk_tess_layout layout;
   panvk_tess_info_fill(&tcs_info, &layout, tcs);
   ralloc_free(tcs);

   /* 外壳着色器不声明这四个字段，它的这一份只是取布局的副产物 */
   (void)tcs_info;

   static const enum tess_primitive_mode modes[] = {
      TESS_PRIMITIVE_TRIANGLES,
      TESS_PRIMITIVE_QUADS,
      TESS_PRIMITIVE_ISOLINES,
   };
   static const enum gl_tess_spacing spacings[] = {
      TESS_SPACING_EQUAL,
      TESS_SPACING_FRACTIONAL_ODD,
      TESS_SPACING_FRACTIONAL_EVEN,
   };

   for (unsigned m = 0; m < ARRAY_SIZE(modes); m++) {
      for (unsigned s = 0; s < ARRAY_SIZE(spacings); s++) {
         for (unsigned p = 0; p < 2; p++) {
            for (unsigned w = 0; w < 2; w++) {
               const struct panvk_tess_info info = {
                  .mode = modes[m],
                  .spacing = spacings[s],
                  .points = p != 0,
                  .ccw = w != 0,
               };

               struct blob blob;
               blob_init(&blob);
               panvk_tess_serialize(&blob, &info, &layout);

               struct blob_reader reader;
               blob_reader_init(&reader, blob.data, blob.size);

               struct panvk_tess_info back_info;
               struct panvk_tess_layout back_layout;
               panvk_tess_deserialize(&reader, &back_info, &back_layout);

               char where[64];
               snprintf(where, sizeof(where), "tess serialize %u/%u/%u/%u", m, s,
                        p, w);

               CHECK(!reader.overrun, "%s: the serialized blob overran", where);
               CHECK(back_info.mode == info.mode, "%s: mode %u, want %u", where,
                     back_info.mode, info.mode);
               CHECK(back_info.spacing == info.spacing,
                     "%s: spacing %u, want %u", where, back_info.spacing,
                     info.spacing);
               CHECK(back_info.points == info.points,
                     "%s: point mode %d, want %d", where, back_info.points,
                     info.points);
               CHECK(back_info.ccw == info.ccw, "%s: winding %d, want %d", where,
                     back_info.ccw, info.ccw);
               CHECK(back_layout.per_vertex_outputs ==
                           layout.per_vertex_outputs &&
                        back_layout.output_stride == layout.output_stride &&
                        back_layout.output_patch_size ==
                           layout.output_patch_size &&
                        back_layout.nr_patch_outputs == layout.nr_patch_outputs,
                     "%s: the TCS output layout did not survive serialization",
                     where);

               blob_finish(&blob);
            }
         }
      }
   }
}

/* 两个软件变体的判据：顶点着色器在下一阶段是外壳或几何、自己带流输出、多边形
 * 模式或写内存时编；域着色器在下一阶段是几何、自己带流输出、多边形模式
 * （多边形模式几何着色器沿细分接几何链运行，第一步是域着色器
 * 的软件变体）或写内存时编。逐项与组合都核对一遍。
 */
static void
test_tess_variants_needed(void)
{
   static const struct {
      VkShaderStageFlags next;
      bool xfb, fill, sidefx;
      bool want_vs, want_tes;
      const char *what;
   } cases[] = {
      {0, false, false, false, false, false, "nothing follows"},
      {VK_SHADER_STAGE_VERTEX_BIT, false, false, false, false, false,
       "vertex stage only"},
      {VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, false, false, false, true,
       false, "vertex to TCS"},
      {VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, false, false, false, false,
       false, "vertex to TES"},
      {VK_SHADER_STAGE_GEOMETRY_BIT, false, false, false, true, true,
       "followed by geometry"},
      {VK_SHADER_STAGE_FRAGMENT_BIT, false, false, false, false, false,
       "fragment stage only"},
      {0, true, false, false, true, true, "transform feedback"},
      {0, false, true, false, true, true, "fillModeNonSolid"},
      {0, false, false, true, true, true, "vertex stage side effects"},
      {VK_SHADER_STAGE_GEOMETRY_BIT, true, true, true, true, true,
       "geometry with transform feedback and side effects"},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      /* 不打开 geometryShader 时按前四项判；打开时邻接拓扑可能出现，一律要编
       * （见 panvk_passthrough_gs_test.c 的 test_vs_chain_criteria）。 */
      CHECK(panvk_vs_sw_variant_needed(cases[i].next, cases[i].xfb,
                                       cases[i].fill, cases[i].sidefx,
                                       false) == cases[i].want_vs,
            "vs sw variant (%s): next 0x%x", cases[i].what, cases[i].next);
      CHECK(panvk_vs_sw_variant_needed(cases[i].next, cases[i].xfb,
                                       cases[i].fill, cases[i].sidefx, true),
            "vs sw variant (%s) with geometryShader enabled: next 0x%x",
            cases[i].what, cases[i].next);
      CHECK(panvk_tes_sw_variant_needed(cases[i].next, cases[i].xfb,
                                        cases[i].fill,
                                        cases[i].sidefx) == cases[i].want_tes,
            "tes sw variant (%s): next 0x%x", cases[i].what, cases[i].next);
   }
}

/* 外壳与域着色器各存一份细分信息，合并取有值的那一份（零值表示未指定）。 */
static void
test_tess_info_merge(void)
{
   const struct panvk_tess_info tcs = {0};
   const struct panvk_tess_info tes = {
      .mode = TESS_PRIMITIVE_QUADS,
      .spacing = TESS_SPACING_FRACTIONAL_EVEN,
      .points = true,
      .ccw = true,
   };

   static const struct {
      struct panvk_tess_info a, b;
      const char *what;
   } cases[] = {
      {.a = {0}, .b = {0}, .what = "two empty"},
      {.a = {0}, .b = {.mode = TESS_PRIMITIVE_QUADS,
                       .spacing = TESS_SPACING_FRACTIONAL_EVEN,
                       .points = true, .ccw = true},
       .what = "TCS empty, TES set"},
      {.a = {.mode = TESS_PRIMITIVE_QUADS,
             .spacing = TESS_SPACING_FRACTIONAL_EVEN,
             .points = true, .ccw = true},
       .b = {0},
       .what = "TES set, TCS empty"},
      {.a = {.mode = TESS_PRIMITIVE_ISOLINES,
             .spacing = TESS_SPACING_EQUAL, .ccw = false},
       .b = {.mode = TESS_PRIMITIVE_ISOLINES,
             .spacing = TESS_SPACING_EQUAL, .ccw = false},
       .what = "both set to the same"},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const struct panvk_tess_info a = cases[i].a;
      const struct panvk_tess_info b = cases[i].b;
      const struct panvk_tess_info merged = panvk_tess_info_merge(a, b);

      /* 合并的结果与两份里"有值的那一份"逐字段相同 */
      const struct panvk_tess_info want = {
         .mode = a.mode != TESS_PRIMITIVE_UNSPECIFIED ? a.mode : b.mode,
         .spacing = a.spacing != TESS_SPACING_UNSPECIFIED ? a.spacing
                                                         : b.spacing,
         .points = a.points || b.points,
         .ccw = a.ccw || b.ccw,
      };

      CHECK(merged.mode == want.mode && merged.spacing == want.spacing &&
               merged.points == want.points && merged.ccw == want.ccw,
            "tess merge (%s): got %u/%u/%d/%d, want %u/%u/%d/%d",
            cases[i].what, merged.mode, merged.spacing, merged.points,
            merged.ccw, want.mode, want.spacing, want.points, want.ccw);

      /* 交换次序结果相同 */
      const struct panvk_tess_info swapped = panvk_tess_info_merge(b, a);
      CHECK(merged.mode == swapped.mode &&
               merged.spacing == swapped.spacing &&
               merged.points == swapped.points && merged.ccw == swapped.ccw,
            "tess merge (%s): swapping the two inputs changed the result",
            cases[i].what);
   }

   /* 域着色器的那一份（上面 tes）合并后原样保留 */
   const struct panvk_tess_info merged = panvk_tess_info_merge(tcs, tes);
   CHECK(merged.mode == tes.mode && merged.spacing == tes.spacing &&
            merged.points == tes.points && merged.ccw == tes.ccw,
         "tess merge: the TCS-only values did not come from the TES");
}

/* 降完之后 gl_TessCoord 的 z。nir_lower_tess_coord_z 把整条 load_tess_coord 换成
 * vec3(x, y, z)：前两个分量是同一个 vec2 的第 0、1 个分量（nir_channel 生成的两条
 * mov）。找不到这条 vec3 时返回 NULL。
 */
static nir_def *
find_tess_coord_z(nir_shader *s)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_alu)
               continue;

            nir_alu_instr *vec = nir_instr_as_alu(instr);
            if (vec->op != nir_op_vec3)
               continue;

            nir_alu_instr *x = nir_src_as_alu(vec->src[0].src);
            nir_alu_instr *y = nir_src_as_alu(vec->src[1].src);
            if (x == NULL || y == NULL || x->op != nir_op_mov ||
                y->op != nir_op_mov || x->src[0].src.ssa != y->src[0].src.ssa ||
                x->src[0].src.ssa->num_components != 2 ||
                x->src[0].swizzle[0] != 0 || y->src[0].swizzle[0] != 1)
               continue;

            return vec->src[2].src.ssa;
         }
      }
   }

   return NULL;
}

/* z 是 1 − y − x：外层 fsub 的减数是 x，被减数是 (1 − y) 这条 fsub。 */
static bool
tess_coord_z_is_one_minus_xy(nir_def *z)
{
   nir_alu_instr *sub = nir_def_as_alu_or_null(z);
   if (sub == NULL || sub->op != nir_op_fsub)
      return false;

   nir_alu_instr *one_minus_y = nir_src_as_alu(sub->src[0].src);
   if (one_minus_y == NULL || one_minus_y->op != nir_op_fsub)
      return false;

   nir_scalar one = nir_scalar_resolved(one_minus_y->src[0].src.ssa, 0);
   return nir_scalar_is_const(one) && nir_scalar_as_float(one) == 1.0f;
}

/* 执行模式只在外壳着色器里声明时，编译前把它并进域着色器的 NIR：域着色器的硬件
 * 变体因此补上点大小写，存下来的一份信息也是合并值。三种声明方式各走一遍。
 *
 * 输入是真实的两个模块：外壳着色器用 tess_tesc_spv（3 个控制点，本身不声明执行
 * 模式），域着色器用 tess_tri_spv（本身声明三角形域、等距间隔、逆时针）。声明的
 * 取值照开发板实测：dEQP-VK.tessellation.tesscoord 的
 * triangles_equal_spacing_execution_mode_in_tesc 等 9 条（三角形、四边形、等值线
 * 域各三种间隔），以及 dEQP-VK.tessellation.fractional_spacing 的 hlsl_odd 与
 * hlsl_even 两条。用例名带域与间隔，后缀 execution_mode_in_tesc 表示执行模式只
 * 写在外壳着色器里。本测用的取值是三角形域、等距间隔、逆时针与点模式，与
 * triangles_equal_spacing_execution_mode_in_tesc 一条相同。
 */
static void
test_tess_merge_nir_info(void)
{
   static const struct {
      bool in_tcs, in_tes;
      const char *what;
   } cases[] = {
      {.in_tcs = true, .in_tes = false, .what = "declared in the TCS only"},
      {.in_tcs = false, .in_tes = true, .what = "declared in the TES only"},
      {.in_tcs = true, .in_tes = true, .what = "declared in both"},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      nir_shader *tcs = tess_prepare(tess_tesc_spv, TESS_TESC_SPV_WORDS,
                                     MESA_SHADER_TESS_CTRL);
      nir_shader *tes = tess_prepare(tess_tri_spv, TESS_TRI_SPV_WORDS,
                                     MESA_SHADER_TESS_EVAL);
      if (tcs == NULL || tes == NULL)
         return;

      /* 先把两边都清成未指定（外壳着色器的一份本来就是零值，域着色器的模块声明了
       * 三角形域），再按用例设置。 */
      tcs->info.tess._primitive_mode = TESS_PRIMITIVE_UNSPECIFIED;
      tcs->info.tess.spacing = TESS_SPACING_UNSPECIFIED;
      tcs->info.tess.ccw = false;
      tcs->info.tess.point_mode = false;
      tes->info.tess._primitive_mode = TESS_PRIMITIVE_UNSPECIFIED;
      tes->info.tess.spacing = TESS_SPACING_UNSPECIFIED;
      tes->info.tess.ccw = false;
      tes->info.tess.point_mode = false;

      const bool declared = cases[i].in_tcs || cases[i].in_tes;

      if (cases[i].in_tcs) {
         tcs->info.tess._primitive_mode = TESS_PRIMITIVE_TRIANGLES;
         tcs->info.tess.spacing = TESS_SPACING_EQUAL;
         tcs->info.tess.ccw = true;
         tcs->info.tess.point_mode = true;
      }

      if (cases[i].in_tes) {
         tes->info.tess._primitive_mode = TESS_PRIMITIVE_TRIANGLES;
         tes->info.tess.spacing = TESS_SPACING_EQUAL;
         tes->info.tess.ccw = true;
         tes->info.tess.point_mode = true;
      }

      const unsigned tcs_vertices_out = tcs->info.tess.tcs_vertices_out;

      panvk_tess_merge_nir_info(tcs, tes);

      /* 合并后域着色器的一份是声明的取值；没有声明的用例保持未指定 */
      CHECK(tes->info.tess._primitive_mode ==
                   (declared ? TESS_PRIMITIVE_TRIANGLES
                             : TESS_PRIMITIVE_UNSPECIFIED) &&
               tes->info.tess.spacing == (declared ? TESS_SPACING_EQUAL
                                                   : TESS_SPACING_UNSPECIFIED) &&
               tes->info.tess.ccw == declared &&
               tes->info.tess.point_mode == declared,
            "tess merge nir (%s): the TES info is %u/%u/%d/%d", cases[i].what,
            tes->info.tess._primitive_mode, tes->info.tess.spacing,
            tes->info.tess.ccw, tes->info.tess.point_mode);

      /* tcs_vertices_out 是外壳着色器独有的，合并不动它 */
      CHECK(tes->info.tess.tcs_vertices_out == 0 &&
               tcs->info.tess.tcs_vertices_out == tcs_vertices_out,
            "tess merge nir (%s): the merge wrote tcs_vertices_out",
            cases[i].what);

      /* 存下来的一份信息与合并值一致 */
      struct panvk_tess_info info;
      struct panvk_tess_layout layout;
      panvk_tess_info_fill(&info, &layout, tes);
      CHECK(info.mode == tes->info.tess._primitive_mode &&
               info.spacing == tes->info.tess.spacing &&
               info.points == tes->info.tess.point_mode &&
               info.ccw == tes->info.tess.ccw,
            "tess merge nir (%s): the stored TES info does not match",
            cases[i].what);

      /* 硬件变体：点模式由合并值决定，poly 因此补一条点大小写，程序编得出来 */
      tess_lower_io(tes);
      (void)poly_nir_lower_tes(tes, true);
      pan_nir_move_point_size_after_outputs(tes);

      CHECK(has_output_store(tes, VARYING_SLOT_PSIZ) == declared,
            "tess merge nir (%s): the hardware variant %s a point size write",
            cases[i].what, declared ? "does not have" : "has");

      panvk_nir_lower_poly_intrinsics(tes);
      substitute_sysvals_for_test(tes);
      check_leftover_intrinsics(tes, false, cases[i].what);
      compile_v10(tes, false, false, cases[i].what);

      ralloc_free(tes);
      ralloc_free(tcs);
   }

   /* gl_TessCoord 的 z 也按合并后的域算：执行模式只在外壳着色器里声明时，三角形
    * 域 z = 1 − y − x，四边形域 z = 0（nir_lower_tess_coord_z）。 */
   static const struct {
      const uint32_t *spv;
      unsigned words;
      enum tess_primitive_mode mode;
      const char *what;
   } z_cases[] = {
      {.spv = tess_tri_spv, .words = TESS_TRI_SPV_WORDS,
       .mode = TESS_PRIMITIVE_TRIANGLES, .what = "triangles in the TCS only"},
      {.spv = tess_quad_spv, .words = TESS_QUAD_SPV_WORDS,
       .mode = TESS_PRIMITIVE_QUADS, .what = "quads in the TCS only"},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(z_cases); i++) {
      nir_shader *tcs = tess_prepare(tess_tesc_spv, TESS_TESC_SPV_WORDS,
                                     MESA_SHADER_TESS_CTRL);
      nir_shader *tes = tess_prepare(z_cases[i].spv, z_cases[i].words,
                                     MESA_SHADER_TESS_EVAL);
      if (tcs == NULL || tes == NULL)
         return;

      /* 执行模式只写在外壳着色器里：域着色器的一份清成未指定 */
      tcs->info.tess._primitive_mode = z_cases[i].mode;
      tes->info.tess._primitive_mode = TESS_PRIMITIVE_UNSPECIFIED;

      panvk_tess_merge_nir_info(tcs, tes);
      CHECK(tes->info.tess._primitive_mode == z_cases[i].mode,
            "tess merge nir (%s): the TES declares domain %u after the merge",
            z_cases[i].what, tes->info.tess._primitive_mode);

      tess_lower_io(tes);
      (void)poly_nir_lower_tes(tes, true);

      nir_def *z = find_tess_coord_z(tes);
      CHECK(z != NULL, "tess merge nir (%s): gl_TessCoord is not lowered",
            z_cases[i].what);

      if (z != NULL && z_cases[i].mode == TESS_PRIMITIVE_TRIANGLES) {
         CHECK(tess_coord_z_is_one_minus_xy(z),
               "tess merge nir (%s): z is not 1 - y - x", z_cases[i].what);
      } else if (z != NULL) {
         nir_scalar c = nir_scalar_resolved(z, 0);
         CHECK(nir_scalar_is_const(c) && nir_scalar_as_float(c) == 0.0f,
               "tess merge nir (%s): z is not the constant 0", z_cases[i].what);
      }

      ralloc_free(tes);
      ralloc_free(tcs);
   }
}

/* 把着色器里所有写 shader 输出的指令删掉，重新收集 outputs_written。 */
static void
drop_shader_outputs(nir_shader *s)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr_safe(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic == nir_intrinsic_store_output)
               nir_instr_remove(instr);
         }
      }
   }

   nir_shader_gather_info(s, nir_shader_get_entrypoint(s));
}

/* 在入口块的末尾按开发板实测的形态写存储缓冲（`tess-nir/c1.out` 里那份域着色器降完
 * 描述符后的形状）：先对计数原子加取得下标，再按"下标 × 16 + 16"写 gl_TessCoord。
 * 地址是驱动降完描述符后的固定值，与单测其它地方一样。 */
static void
add_board_store(nir_shader *s)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(s);
   nir_builder b = nir_builder_at(nir_after_impl(impl));

   nir_def *base = nir_imm_int64(&b, 0x50000000ull);
   nir_def *count = nir_global_atomic(&b, 32, base, nir_imm_int(&b, 1),
                                      .atomic_op = nir_atomic_op_iadd);
   nir_def *index = nir_u2u64(&b, count);
   nir_def *addr =
      nir_iadd(&b, base, nir_iadd_imm(&b, nir_imul_imm(&b, index, 16), 16));

   nir_store_global(&b, nir_load_tess_coord(&b), addr);
}

/* 点大小写这条指令的槽号与分量类型。 */
static bool
point_size_store_info(nir_shader *s, unsigned *base, nir_alu_type *type)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_output ||
                nir_intrinsic_io_semantics(intr).location != VARYING_SLOT_PSIZ)
               continue;

            *base = nir_intrinsic_base(intr);
            *type = nir_intrinsic_src_type(intr);
            return true;
         }
      }
   }

   return false;
}

/* 点模式、不写位置、一个顶点输出都没有的域着色器（任务单点名的形状：只用原子计数把
 * gl_TessCoord 写进存储缓冲）。硬件变体要补一条点大小写，软件变体把输出写进顶点输出
 * 缓冲，两份都编一遍。
 *
 * 这一份本身不触发内部几何着色器的位宽断言：软件变体一个输出都没有，直通几何着色器的
 * 键里不含点大小（键的输出位取软件变体的 outputs_written）；硬件变体编得出来。断言来自
 * 同一用例里另写 gl_PointSize 的那份域着色器，见 panvk_passthrough_gs_test 的
 * test_point_size。 */
static void
test_tes_point_mode_no_outputs(void)
{
   for (unsigned sw = 0; sw < 2; sw++) {
      nir_shader *nir =
         tess_prepare(tess_tri_spv, TESS_TRI_SPV_WORDS, MESA_SHADER_TESS_EVAL);
      if (nir == NULL)
         return;

      nir->info.tess.point_mode = true;
      tess_lower_io(nir);
      drop_shader_outputs(nir);
      add_board_store(nir);
      nir->info.writes_memory = true;

      CHECK(nir->info.outputs_written == 0,
            "tes point no outputs (%s): %" PRIx64 " outputs are still written",
            sw ? "sw" : "hw", nir->info.outputs_written);

      if (sw) {
         (void)poly_nir_lower_tes(nir, false);
         (void)poly_nir_lower_vs_before_gs(nir);
         nir->info.stage = MESA_SHADER_VERTEX;
         memset(&nir->info.vs, 0, sizeof(nir->info.vs));

         panvk_nir_postprocess(nir, BOARD_GPU_ID, true);
         lower_vs_sw_for_test(nir);
         substitute_sysvals_for_test(nir);
         compile_v10_postprocessed(nir, true, false, "tes point no outputs sw");
      } else {
         (void)poly_nir_lower_tes(nir, true);
         pan_nir_move_point_size_after_outputs(nir);

         CHECK(has_output_store(nir, VARYING_SLOT_PSIZ),
               "tes point no outputs (hw): no point size write");

         /* 没有别的输出时点大小占 0 号槽，分量类型是 32 位浮点：后端按 32 位夹取
          * 之后再收窄成 f16。 */
         unsigned base = ~0u;
         nir_alu_type type = nir_type_invalid;
         CHECK(point_size_store_info(nir, &base, &type),
               "tes point no outputs (hw): no point size store");
         CHECK(base == 0,
               "tes point no outputs (hw): the point size is at slot %u, want 0",
               base);
         CHECK(type == nir_type_float32,
               "tes point no outputs (hw): the point size store type is 0x%x",
               (unsigned)type);

         panvk_nir_lower_poly_intrinsics(nir);
         substitute_sysvals_for_test(nir);
         compile_v10(nir, false, false, "tes point no outputs hw");
      }

      ralloc_free(nir);
   }
}

/* 域、间隔与点模式的九份真实模块：等距且不点模式的三份已由 test_tess_eval_shader
 * 覆盖，这里补每个域的分数偶数、分数奇数与点模式（配等距间隔）。
 */
static void
test_tes_domain_spacings(void)
{
   static const struct {
      const uint32_t *spv;
      unsigned words;
      const char *name;
      enum tess_primitive_mode mode;
      enum gl_tess_spacing spacing;
      bool points;
   } cases[] = {
      {tess_modes_tri_even_spv, TESS_MODES_TRI_EVEN_SPV_WORDS, "tes tri even",
       TESS_PRIMITIVE_TRIANGLES, TESS_SPACING_FRACTIONAL_EVEN, false},
      {tess_modes_tri_odd_spv, TESS_MODES_TRI_ODD_SPV_WORDS, "tes tri odd",
       TESS_PRIMITIVE_TRIANGLES, TESS_SPACING_FRACTIONAL_ODD, false},
      {tess_modes_tri_point_spv, TESS_MODES_TRI_POINT_SPV_WORDS,
       "tes tri point", TESS_PRIMITIVE_TRIANGLES, TESS_SPACING_EQUAL, true},
      {tess_modes_quad_even_spv, TESS_MODES_QUAD_EVEN_SPV_WORDS, "tes quad even",
       TESS_PRIMITIVE_QUADS, TESS_SPACING_FRACTIONAL_EVEN, false},
      {tess_modes_quad_odd_spv, TESS_MODES_QUAD_ODD_SPV_WORDS, "tes quad odd",
       TESS_PRIMITIVE_QUADS, TESS_SPACING_FRACTIONAL_ODD, false},
      {tess_modes_quad_point_spv, TESS_MODES_QUAD_POINT_SPV_WORDS,
       "tes quad point", TESS_PRIMITIVE_QUADS, TESS_SPACING_EQUAL, true},
      {tess_modes_iso_even_spv, TESS_MODES_ISO_EVEN_SPV_WORDS, "tes iso even",
       TESS_PRIMITIVE_ISOLINES, TESS_SPACING_FRACTIONAL_EVEN, false},
      {tess_modes_iso_odd_spv, TESS_MODES_ISO_ODD_SPV_WORDS, "tes iso odd",
       TESS_PRIMITIVE_ISOLINES, TESS_SPACING_FRACTIONAL_ODD, false},
      {tess_modes_iso_point_spv, TESS_MODES_ISO_POINT_SPV_WORDS,
       "tes iso point", TESS_PRIMITIVE_ISOLINES, TESS_SPACING_EQUAL, true},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      run_tes_case(cases[i].spv, cases[i].words, cases[i].name, cases[i].mode,
                   cases[i].spacing, cases[i].points, false);
   }
}

/* 相邻调用与补丁常量用例的缓冲替身地址。前两个是参数缓冲里的缓冲指针值（控制点
 * 缓冲是 poly_tess_params::tcs_buffer，顶点输出缓冲是 poly_vertex_params::output_buffer），
 * 范围互不重叠，收集到的常数地址按范围分得开；后两个是参数缓冲自身的内联地址，
 * 与 substitute_sysvals_for_test 用的值相同。
 */
#define VERTEX_OUT_TEST_ADDR  0x60000000ull
#define TCS_OUT_TEST_ADDR     0x50000000ull
#define VERTEX_PARAM_TEST_ADDR 0x10000000ull
/* 几何链 count 段的计数缓冲与主段的输出索引缓冲（poly_geometry_params 里的两个
 * 指针值），范围与上面四个不重叠。 */
#define COUNT_BUF_TEST_ADDR   0x70000000ull
#define OUTPUT_INDEX_TEST_ADDR 0x80000000ull

/* 把参数缓冲里某个字段的取值换成常数。驱动的绘制路径在绘制时填这些字段，离线用例
 * 给固定值；代完之后地址算术与取值都能折叠成常数，可以直接核对落在哪个字节。
 */
struct param_imm {
   uint64_t addr;
   uint64_t value;
   unsigned bit_size;
   unsigned replaced;
};

static bool
substitute_param_imm_impl(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   struct param_imm *sub = data;

   if (intr->intrinsic != nir_intrinsic_load_global_constant &&
       intr->intrinsic != nir_intrinsic_load_global)
      return false;

   const nir_const_value *addr = nir_src_as_const_value(intr->src[0]);
   if (addr == NULL || addr->u64 != sub->addr)
      return false;

   b->cursor = nir_before_instr(&intr->instr);

   if (sub->bit_size == 64 && intr->def.bit_size == 32 &&
       intr->def.num_components == 2) {
      /* 64 位的字段在有的路径上被拆成两个 32 位分量（低字在前） */
      nir_def_replace(&intr->def,
                      nir_vec2(b, nir_imm_int(b, (int32_t)sub->value),
                               nir_imm_int(b, (int32_t)(sub->value >> 32))));
      sub->replaced++;
      return true;
   }

   if (intr->def.bit_size != sub->bit_size || intr->def.num_components != 1)
      return false;

   nir_def *imm = sub->bit_size == 64 ? nir_imm_int64(b, (int64_t)sub->value)
                                      : nir_imm_int(b, (int32_t)sub->value);
   nir_def_replace(&intr->def, imm);
   sub->replaced++;
   return true;
}

/* 代一个字段；返回代掉的条数（同一个字段被读两次时是 2）。 */
static unsigned
substitute_param_imm(nir_shader *s, uint64_t addr, uint64_t value,
                     unsigned bit_size)
{
   struct param_imm sub = {
      .addr = addr,
      .value = value,
      .bit_size = bit_size,
   };

   nir_shader_intrinsics_pass(s, substitute_param_imm_impl,
                              nir_metadata_control_flow, &sub);
   return sub.replaced;
}

/* 把一个参数缓冲里的字段取出的常数换成常数：s 是程序，base 是参数缓冲自身的内联
 * 地址（与 substitute_sysvals_for_test 用的值相同）。字段的地址由 offsetof 拼出来，
 * value 是驱动在绘制时填的取值。后缀 _FIELD 三个宏只认用例里叫 nir 的程序。
 */
#define SUBSTITUTE_PARAM_FIELD(s, base, type, field, value, bit_size)          \
   substitute_param_imm((s), (base) + offsetof(type, field), (value),          \
                        (bit_size))

#define SUBSTITUTE_TESS_FIELD(field, value, bit_size)                          \
   SUBSTITUTE_PARAM_FIELD(nir, TESS_PARAM_TEST_ADDR, struct poly_tess_params,    \
                          field, (value), (bit_size))

#define SUBSTITUTE_VP_FIELD(field, value, bit_size)                            \
   SUBSTITUTE_PARAM_FIELD(nir, VERTEX_PARAM_TEST_ADDR,                           \
                          struct poly_vertex_params, field, (value), (bit_size))

/* 几何参数缓冲自身的内联地址，与 substitute_sysvals_for_test 用的是同一个值。 */
#define GEO_PARAM_TEST_ADDR 0x20000000ull

#define SUBSTITUTE_GP_FIELD(field, value, bit_size)                            \
   SUBSTITUTE_PARAM_FIELD(nir, GEO_PARAM_TEST_ADDR,                              \
                          struct poly_geometry_params, field, (value),           \
                          (bit_size))

/* 把一条取线程号、工作组号或顶点号的系统值换成常数：poly 降出来的控制点访问用它们
 * 算行号，代成常数之后才能核对地址。
 */
struct sysval_imm {
   nir_intrinsic_op op;
   uint32_t value[3];
   unsigned replaced;
};

static bool
substitute_sysval_imm_impl(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   struct sysval_imm *sub = data;

   if (intr->intrinsic != sub->op)
      return false;

   b->cursor = nir_before_instr(&intr->instr);

   nir_def *vals[3];
   const unsigned n = intr->def.num_components;
   assert(n <= 3);
   for (unsigned i = 0; i < n; i++)
      vals[i] = nir_imm_int(b, (int32_t)sub->value[i]);

   nir_def_replace(&intr->def, n == 1 ? vals[0] : nir_vec(b, vals, n));
   sub->replaced++;
   return true;
}

static unsigned
substitute_sysval_imm(nir_shader *s, nir_intrinsic_op op, uint32_t x,
                      uint32_t y, uint32_t z)
{
   struct sysval_imm sub = {
      .op = op,
      .value = {x, y, z},
   };

   nir_shader_intrinsics_pass(s, substitute_sysval_imm_impl,
                              nir_metadata_control_flow, &sub);
   return sub.replaced;
}

/* poly 给"补丁常量与细分级别"的写传 undef 当顶点号：那几个分支按 location 丢掉，
 * 用不到顶点号。常数折叠要求每条源都是 load_const，undef 会让整条地址算术留在寄存
 * 器里折不动，地址就核不了。这里把 undef 代成 0：它只出现在被丢掉的分支里，代 0
 * 不改变取到的地址。
 */
static void
substitute_undef_with_zero(nir_shader *s)
{
   nir_foreach_function_impl(impl, s) {
      nir_builder b = nir_builder_create(impl);

      nir_foreach_block(block, impl) {
         nir_foreach_instr_safe(instr, block) {
            if (instr->type != nir_instr_type_undef)
               continue;

            nir_def *def = &nir_instr_as_undef(instr)->def;
            b.cursor = nir_before_instr(instr);
            nir_def_replace(def,
                            nir_imm_zero(&b, def->num_components, def->bit_size));
         }
      }
   }
}

/* 把常数算术折到不动点。一趟折叠会生成新的常量加法与选择（代进去的地址与取值
 * 先变成 load_const，再被折成一层 iadd、bcsel），要再折一趟才落到立即数上。
 */
static void
fold_constants_to_fixpoint(nir_shader *s)
{
   for (unsigned i = 0; i < 8; i++) {
      if (!nir_opt_constant_folding(s))
         break;
   }
}

/* 程序里还剩几条某条内部指令（屏障这类 poly 会去掉的用它）。 */
static unsigned
count_intrinsic(nir_shader *s, nir_intrinsic_op op)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            if (nir_instr_as_intrinsic(instr)->intrinsic == op)
               n++;
         }
      }
   }

   return n;
}

/* 程序里有几条工作组范围的屏障：执行范围与内存范围都是工作组，内存模式含按地址
 * 访问的全局内存（外壳输出缓冲按地址读写，向量化那一趟按这个模式在屏障处断开）。 */
static unsigned
count_workgroup_barriers(nir_shader *s)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_barrier)
               continue;

            if (nir_intrinsic_execution_scope(intr) == SCOPE_WORKGROUP &&
                nir_intrinsic_memory_scope(intr) == SCOPE_WORKGROUP &&
                (nir_intrinsic_memory_modes(intr) & nir_var_mem_global))
               n++;
         }
      }
   }

   return n;
}

/* 编出的 v10 程序里有几条 BARRIER 指令。Valhall 的指令是 64 位一条，主操作码在
 * 第 48～56 位，BARRIER 是 0x45（src/panfrost/compiler/bifrost/valhall/ISA.xml）。 */
static unsigned
count_v10_barrier_instrs(const struct util_dynarray *binary)
{
   const unsigned words = util_dynarray_num_elements(binary, uint64_t);
   const uint64_t *code = binary->data;
   unsigned n = 0;

   for (unsigned i = 0; i < words; i++) {
      if (((code[i] >> 48) & 0x1ff) == 0x45)
         n++;
   }

   return n;
}

/* 程序里全局读写指令的常数地址。代完参数缓冲字段与线程号之后，控制点缓冲与顶点
 * 输出缓冲上的访问地址都是常数；不是常数的留着不记（坐标缓冲那几条的地址里有堆
 * 分配的偏移，用例不判它们）。
 */
struct global_addrs {
   uint64_t load[32];
   unsigned nr_loads;
   uint64_t store[32];
   unsigned nr_stores;
};

static void
collect_global_addrs(nir_shader *s, struct global_addrs *out)
{
   memset(out, 0, sizeof(*out));

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            const bool is_store = intr->intrinsic == nir_intrinsic_store_global;
            const bool is_load =
               intr->intrinsic == nir_intrinsic_load_global ||
               intr->intrinsic == nir_intrinsic_load_global_constant;

            if (!is_load && !is_store)
               continue;

            const nir_src *addr = &intr->src[is_store ? 1 : 0];
            const nir_const_value *v = nir_src_as_const_value(*addr);
            if (v == NULL || addr->ssa->bit_size != 64)
               continue;

            if (is_load && out->nr_loads < ARRAY_SIZE(out->load))
               out->load[out->nr_loads++] = v->u64;
            else if (is_store && out->nr_stores < ARRAY_SIZE(out->store))
               out->store[out->nr_stores++] = v->u64;
         }
      }
   }
}

static bool
addrs_has(const uint64_t *addr, unsigned n, uint64_t want)
{
   for (unsigned i = 0; i < n; i++) {
      if (addr[i] == want)
         return true;
   }

   return false;
}

static bool
addrs_has_load(const struct global_addrs *a, uint64_t want)
{
   return addrs_has(a->load, a->nr_loads, want);
}

static bool
addrs_has_store(const struct global_addrs *a, uint64_t want)
{
   return addrs_has(a->store, a->nr_stores, want);
}

/* 两次收集的全局读写地址是否逐项相同。不同时把第一处不同的项写进 what 与
 * got/want：调用点据此写出是哪一类访问、两边各是什么地址。 */
static bool
same_global_addrs(const struct global_addrs *a, const struct global_addrs *b,
                  const char **what, uint64_t *got, uint64_t *want)
{
   if (a->nr_stores != b->nr_stores) {
      *what = "store count";
      *got = a->nr_stores;
      *want = b->nr_stores;
      return false;
   }

   if (a->nr_loads != b->nr_loads) {
      *what = "load count";
      *got = a->nr_loads;
      *want = b->nr_loads;
      return false;
   }

   for (unsigned i = 0; i < a->nr_stores; i++) {
      if (a->store[i] != b->store[i]) {
         *what = "store address";
         *got = a->store[i];
         *want = b->store[i];
         return false;
      }
   }

   for (unsigned i = 0; i < a->nr_loads; i++) {
      if (a->load[i] != b->load[i]) {
         *what = "load address";
         *got = a->load[i];
         *want = b->load[i];
         return false;
      }
   }

   return true;
}

/* 控制点缓冲里一个访问的地址。布局见 src/poly/geometry.h 的布局注释：每补丁以
 * 4 个外层加 2 个内层细分级别的字开头，接着是补丁常量，再接着按输出写得最靠后的
 * 那个位图排逐顶点输出，每个输出 4 个字；补丁之间按整段跨过去。
 */
static uint64_t
tcs_out_test_addr(unsigned patch, unsigned vtx, gl_varying_slot location,
                  unsigned nr_patch_out, unsigned patch_size, uint64_t mask)
{
   const uint32_t offs_el =
      poly_tcs_out_offs_el(vtx, location, nr_patch_out, mask);
   const uint32_t stride_el =
      poly_tcs_out_stride_el(nr_patch_out, patch_size, mask);

   return TCS_OUT_TEST_ADDR + ((uint64_t)patch * stride_el + offs_el) * 4;
}

/* 地址为 addr 的全局写里，第 channel 个分量是不是常数 want。 */
static bool
global_store_channel_is(nir_shader *s, uint64_t addr, unsigned channel,
                        float want)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_global)
               continue;

            const nir_const_value *v = nir_src_as_const_value(intr->src[1]);
            if (v == NULL || v->u64 != addr ||
                channel >= intr->src[0].ssa->num_components)
               continue;

            nir_scalar s = nir_scalar_resolved(intr->src[0].ssa, channel);
            if (nir_scalar_is_const(s) && nir_scalar_as_float(s) == want)
               return true;
         }
      }
   }

   return false;
}

/* 外壳着色器读写相邻调用的控制点。tess_tesc_neighbors.tesc 写 gl_out[gl_InvocationID]，
 * 读 gl_out[(id+1)%3]（相邻调用的输出）与 gl_in[(id+2)%3]（相邻调用的输入）。三种
 * 访问都降到控制点缓冲与顶点输出缓冲上的全局访问；这里把参数缓冲字段、调用号与
 * 工作组号代成常数，逐调用核对落到的行：写在自己那一行，读在相邻那一行。
 */
static void
test_tess_control_neighbors(void)
{
   const uint64_t mask = TCS_PER_VERTEX_OUT;

   for (unsigned inv = 0; inv < 3; inv++) {
      nir_shader *nir = tess_prepare(tess_tesc_neighbors_spv,
                                     TESS_TESC_NEIGHBORS_SPV_WORDS,
                                     MESA_SHADER_TESS_CTRL);
      if (nir == NULL)
         return;

      /* 读其它调用的输出要被记下来：驱动与链接要按它决定外壳的编法 */
      CHECK(nir->info.tess.tcs_cross_invocation_outputs_read != 0,
            "tesc neighbors: reading another invocation's output is not "
            "recorded in the shader info");

      struct panvk_tess_info info;
      struct panvk_tess_layout layout;
      panvk_tess_info_fill(&info, &layout, nir);
      CHECK(layout.output_patch_size == 3 && layout.nr_patch_outputs == 0,
            "tesc neighbors: patch size %u, patch outputs %u",
            layout.output_patch_size, layout.nr_patch_outputs);

      tess_lower_io(nir);
      nir_opt_constant_folding(nir);

      /* 六个级别互不相同：按值逐字核对时，写到别的字或交换分量都看得出来 */
      const struct tess_pc pc = {
         .outer = {1.0f, 2.0f, 3.0f, 4.0f},
         .inner = {5.0f, 6.0f},
      };
      substitute_tess_pc(nir, &pc);
      nir_opt_constant_folding(nir);

      (void)poly_nir_lower_tcs(nir);
      panvk_nir_lower_poly_intrinsics(nir);

      /* 调用之间的屏障留着，范围是工作组：读相邻调用的输出要等它写完 */
      CHECK(count_workgroup_barriers(nir) == 1 &&
               count_intrinsic(nir, nir_intrinsic_barrier) == 1,
            "tesc neighbors: %u barrier(s) after the TCS lowering, %u of them "
            "workgroup-scoped, want 1 and 1",
            count_intrinsic(nir, nir_intrinsic_barrier),
            count_workgroup_barriers(nir));

      nir_inline_sysval(nir, nir_intrinsic_load_tess_param_buffer_poly,
                        TESS_PARAM_TEST_ADDR);
      nir_inline_sysval(nir, nir_intrinsic_load_vertex_param_buffer_poly,
                        VERTEX_PARAM_TEST_ADDR);

      /* 参数缓冲的地址折进读字段的地址里，下面才认得出是哪个字段 */
      fold_constants_to_fixpoint(nir);

      /* poly_tess_params：外壳输出缓冲的地址、每实例补丁数与两个补丁大小。逐顶点
       * 输出的位图由着色器信息给成立即数，不从参数缓冲读。
       */
      CHECK(SUBSTITUTE_TESS_FIELD(tcs_buffer, TCS_OUT_TEST_ADDR, 64) > 0,
            "tesc neighbors: no read of poly_tess_params::tcs_buffer");
      SUBSTITUTE_TESS_FIELD(patches_per_instance, 1, 32);
      SUBSTITUTE_TESS_FIELD(nr_patches, 1, 32);
      SUBSTITUTE_TESS_FIELD(input_patch_size, 3, 32);
      SUBSTITUTE_TESS_FIELD(output_patch_size, 3, 32);

      /* poly_vertex_params：硬件顶点着色器写的顶点输出缓冲与输出位图 */
      CHECK(SUBSTITUTE_VP_FIELD(output_buffer, VERTEX_OUT_TEST_ADDR, 64) > 0,
            "tesc neighbors: no read of poly_vertex_params::output_buffer");
      CHECK(SUBSTITUTE_VP_FIELD(outputs, mask, 64) > 0,
            "tesc neighbors: no read of poly_vertex_params::outputs");

      /* 调用号是工作组内的线程号，补丁号是（每实例补丁数为 1 时的）工作组号 */
      CHECK(substitute_sysval_imm(nir, nir_intrinsic_load_local_invocation_id,
                                  inv, 0, 0) > 0,
            "tesc neighbors: no read of the local invocation id");
      substitute_sysval_imm(nir, nir_intrinsic_load_workgroup_id, 0, 0, 0);

      substitute_undef_with_zero(nir);
      fold_constants_to_fixpoint(nir);

      char where[64];
      snprintf(where, sizeof(where), "tesc neighbors inv %u", inv);

      /* 断言三件事的第一条：降完之后不留 *_poly 内部指令 */
      check_leftover_intrinsics(nir, false, where);

      struct global_addrs addrs;
      collect_global_addrs(nir, &addrs);

      const unsigned next = (inv + 1) % 3;
      const unsigned prev = (inv + 2) % 3;

      /* 写落在自己那一行 */
      CHECK(addrs_has_store(&addrs, tcs_out_test_addr(
                                       0, inv, VARYING_SLOT_POS, 0, 3, mask)),
            "%s: no write of gl_out[%u].gl_Position", where, inv);
      CHECK(addrs_has_store(&addrs, tcs_out_test_addr(
                                       0, inv, VARYING_SLOT_VAR0, 0, 3, mask)),
            "%s: no write of tc_col[%u]", where, inv);

      /* 读相邻调用的输出：落在下一个调用的那一行 */
      CHECK(addrs_has_load(&addrs, tcs_out_test_addr(
                                      0, next, VARYING_SLOT_POS, 0, 3, mask)),
            "%s: gl_out[%u].gl_Position is not read from row %u", where, next,
            next);
      CHECK(addrs_has_load(&addrs, tcs_out_test_addr(
                                      0, next, VARYING_SLOT_VAR0, 0, 3, mask)),
            "%s: tc_col[%u] is not read from row %u", where, next, next);

      /* 自己那一行没有被读：读的确实是相邻调用的输出 */
      CHECK(!addrs_has_load(&addrs, tcs_out_test_addr(
                                       0, inv, VARYING_SLOT_POS, 0, 3, mask)),
            "%s: gl_out[%u].gl_Position is read back from its own row", where,
            inv);
      CHECK(!addrs_has_load(&addrs, tcs_out_test_addr(
                                       0, inv, VARYING_SLOT_VAR0, 0, 3, mask)),
            "%s: tc_col[%u] is read back from its own row", where, inv);

      /* 读相邻调用的输入：落在上一个调用的那一行（顶点输出缓冲每个输出 16 字节） */
      CHECK(addrs_has_load(&addrs, VERTEX_OUT_TEST_ADDR +
                                       poly_tcs_in_offs_el(inv, VARYING_SLOT_POS,
                                                           mask) *
                                          16),
            "%s: gl_in[%u].gl_Position is not read", where, inv);
      CHECK(addrs_has_load(&addrs, VERTEX_OUT_TEST_ADDR +
                                       poly_tcs_in_offs_el(prev, VARYING_SLOT_POS,
                                                           mask) *
                                          16),
            "%s: gl_in[%u].gl_Position is not read from row %u", where, prev,
            prev);
      CHECK(addrs_has_load(&addrs, VERTEX_OUT_TEST_ADDR +
                                       poly_tcs_in_offs_el(prev, VARYING_SLOT_VAR0,
                                                           mask) *
                                          16),
            "%s: v_col[%u] is not read from row %u", where, prev, prev);

      /* 细分级别写在每补丁那一段的开头，与调用号无关；六份级别互不相同，逐字
       * 核对取值。
       */
      for (unsigned i = 0; i < 4; i++) {
         CHECK(global_store_channel_is(nir, TCS_OUT_TEST_ADDR + 4 * i, 0,
                                       pc.outer[i]),
               "%s: gl_TessLevelOuter[%u] is not %g at word %u", where, i,
               pc.outer[i], i);
      }
      CHECK(global_store_channel_is(nir, TCS_OUT_TEST_ADDR + 16, 0, pc.inner[0]),
            "%s: gl_TessLevelInner[0] is not %g at word 4", where, pc.inner[0]);
      CHECK(global_store_channel_is(nir, TCS_OUT_TEST_ADDR + 20, 0, pc.inner[1]),
            "%s: gl_TessLevelInner[1] is not %g at word 5", where, pc.inner[1]);

      ralloc_free(nir);
   }
}

/* 外壳着色器的 barrier()。输入是一致性测试
 * dEQP-VK.tessellation.shader_input_output.barrier() 的外壳着色器（输出补丁 32 个
 * 控制点、六条屏障；开发板实测：这条用例单独运行通过，在同一进程里排在一千多条
 * 细分用例之后运行时出过一次 Image comparison failed: difference = 7227.23）。
 * 六条屏障把各调用对补丁输出与逐顶点输出的读写分成七段，少一条，后一段的读就可能
 * 先于其它调用在前一段的写。Mali 的子组最多 16 个线程，32 个调用不在一个子组里，
 * 因此按驱动的次序降成计算程序后六条都要留着、范围是工作组，编出的程序里要有六条
 * BARRIER 指令。
 */
static void
test_tess_control_barrier(void)
{
   const char *where = "tesc barrier";
   nir_shader *nir = tess_prepare(tess_tesc_barrier_spv,
                                  TESS_TESC_BARRIER_SPV_WORDS,
                                  MESA_SHADER_TESS_CTRL);
   if (nir == NULL)
      return;

   CHECK(nir->info.tess.tcs_vertices_out == 32,
         "%s: output patch size %u, want 32", where,
         (unsigned)nir->info.tess.tcs_vertices_out);
   CHECK(nir->info.tess.tcs_vertices_out > pan_subgroup_size(GPU_ARCH),
         "%s: the patch (%u invocations) fits in one subgroup (%u threads)",
         where, (unsigned)nir->info.tess.tcs_vertices_out,
         pan_subgroup_size(GPU_ARCH));
   CHECK(count_intrinsic(nir, nir_intrinsic_barrier) == 6,
         "%s: %u barrier(s) in the input, want 6", where,
         count_intrinsic(nir, nir_intrinsic_barrier));

   /* 驱动的次序：I/O 降低、poly 的外壳降低、挡多出来的工作组、改计算程序、降
    * 内部指令 */
   tess_lower_io(nir);
   nir_opt_constant_folding(nir);
   (void)poly_nir_lower_tcs(nir);
   poly_nir_guard_tcs_patches(nir);

   CHECK(count_intrinsic(nir, nir_intrinsic_barrier) == 6 &&
            count_workgroup_barriers(nir) == 6,
         "%s: %u barrier(s) after the TCS lowering, %u of them "
         "workgroup-scoped, want 6 and 6",
         where, count_intrinsic(nir, nir_intrinsic_barrier),
         count_workgroup_barriers(nir));

   panvk_nir_lower_poly_to_compute(nir, 32);
   panvk_nir_lower_poly_intrinsics(nir);
   substitute_sysvals_for_test(nir);
   check_leftover_intrinsics(nir, false, where);

   struct pan_compile_inputs inputs = {
      .gpu_id = BOARD_GPU_ID,
      .gpu_variant = 0,
   };
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;

   pan_postprocess_nir(nir, BOARD_GPU_ID);
   substitute_sysvals_for_test(nir);
   pan_shader_compile(nir, &inputs, &binary, &info);

   CHECK(count_v10_barrier_instrs(&binary) == 6,
         "%s: %u BARRIER instruction(s) in the v10 binary, want 6", where,
         count_v10_barrier_instrs(&binary));
   /* 有屏障的计算程序不许硬件合并工作组；驱动派发外壳着色器时固定不合并，
    * 这里核对编译器给出的信息与之一致 */
   CHECK(info.contains_barrier && !info.cs.allow_merging_workgroups,
         "%s: contains_barrier %d, allow_merging_workgroups %d, want 1 and 0",
         where, info.contains_barrier, info.cs.allow_merging_workgroups);

   if (getenv("PANVK_TEST_DUMP_ASM") != NULL) {
      printf("=== asm %s ===\n", where);
      pan_disassemble(stdout, binary.data,
                      util_dynarray_num_elements(&binary, uint8_t),
                      BOARD_GPU_ID, false);
      printf("=== end asm %s ===\n", where);
      fflush(stdout);
   }

   util_dynarray_fini(&binary);
   ralloc_free(nir);
}

/* 三处还原点在逻辑实例数不超过派发网格上限时应当忽略工作组号的 z：同一个程序按
 * z=0 与 z=1 各降一遍、各把参数缓冲字段与系统值代成常数，比较全局读写的常数地址
 * 集合——地址里编着实例号、补丁号与写进缓冲的行号，两组逐项相同即三者都与 z 无关。
 * 实例数取 1 与 3，3 时另运行实例 1（第二个实例的行号也要出现）。
 */

/* 软件顶点着色器（panvk_nir_lower_vs_sw）：行号 = 实例号 × 每实例顶点数 + 顶点号。 */
static void
test_wg_z_ignored_sw_vs(void)
{
   /* 与 vkgeom 的三角形补丁同形：每实例 3 个顶点，顶点号取 1 */
   const uint32_t verts = 3;
   const uint32_t vertex = 1;
   /* sw_vs.vert 写 gl_Position 与 location 0、1 两个 varying；行里的列偏移按这组
    * 输出位算，降低之后应当不变 */
   const uint64_t want_outputs =
      VARYING_BIT_POS | BITFIELD64_BIT(VARYING_SLOT_VAR0) |
      BITFIELD64_BIT(VARYING_SLOT_VAR1);

   static const struct {
      const char *name;
      uint32_t instances;
      uint32_t instance;
   } cases[] = {
      {"sw vs, 1 instance", 1, 0},
      {"sw vs, 3 instances, instance 0", 3, 0},
      {"sw vs, 3 instances, instance 1", 3, 1},
   };

   for (unsigned c = 0; c < ARRAY_SIZE(cases); c++) {
      struct global_addrs ref[2];
      uint64_t mask = 0;

      for (unsigned z = 0; z <= 1; z++) {
         nir_shader *vs = sw_vs_lowered(sw_vs_spv, SW_VS_SPV_WORDS);
         if (vs == NULL)
            return;

         mask = vs->info.outputs_written;
         CHECK(mask == want_outputs,
               "%s: outputs 0x%" PRIx64 ", want 0x%" PRIx64, cases[c].name,
               mask, want_outputs);

         substitute_sysvals_for_test(vs);
         fold_constants_to_fixpoint(vs);

         CHECK(SUBSTITUTE_PARAM_FIELD(vs, VERTEX_PARAM_TEST_ADDR,
                                      struct poly_vertex_params, output_buffer,
                                      VERTEX_OUT_TEST_ADDR, 64) > 0,
               "%s: no read of poly_vertex_params::output_buffer",
               cases[c].name);
         SUBSTITUTE_PARAM_FIELD(vs, VERTEX_PARAM_TEST_ADDR,
                                struct poly_vertex_params, verts_per_instance,
                                verts, 32);
         SUBSTITUTE_PARAM_FIELD(vs, VERTEX_PARAM_TEST_ADDR,
                                struct poly_vertex_params, grid[0], verts, 32);
         SUBSTITUTE_PARAM_FIELD(vs, VERTEX_PARAM_TEST_ADDR,
                                struct poly_vertex_params, grid[1],
                                cases[c].instances, 32);
         SUBSTITUTE_PARAM_FIELD(vs, VERTEX_PARAM_TEST_ADDR,
                                struct poly_vertex_params, index_size_B, 0, 32);

         substitute_sysval_imm(vs, nir_intrinsic_load_raw_vertex_id_pan, vertex,
                               0, 0);
         substitute_sysval_imm(vs, nir_intrinsic_load_global_invocation_id,
                               vertex, cases[c].instance, z);
         substitute_sysval_imm(vs, nir_intrinsic_load_workgroup_id, 0,
                               cases[c].instance, z);
         substitute_undef_with_zero(vs);
         fold_constants_to_fixpoint(vs);
         dump_nir(vs, cases[c].name);

         collect_global_addrs(vs, &ref[z]);
         ralloc_free(vs);
      }

      const char *what = "";
      uint64_t got = 0, want = 0;
      CHECK(same_global_addrs(&ref[0], &ref[1], &what, &got, &want),
            "%s: wg.z changes the global %s (0x%" PRIx64 " with z=0, 0x%" PRIx64
            " with z=1)", cases[c].name, what, got, want);

      /* 写到的行号：实例号 × 每实例顶点数 + 顶点号 */
      const uint64_t row_addr =
         VERTEX_OUT_TEST_ADDR +
         (uint64_t)poly_tcs_in_offs_el(cases[c].instance * verts + vertex,
                                       VARYING_SLOT_POS, mask) * 16;
      CHECK(addrs_has_store(&ref[0], row_addr),
            "%s: no store of gl_Position at row %u", cases[c].name,
            cases[c].instance * verts + vertex);
   }
}

/* 地址为 addr 的全局写的第 0 个分量是不是整数常数 want。 */
static bool
global_store_uint_is(nir_shader *s, uint64_t addr, uint32_t want)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_global)
               continue;

            const nir_const_value *v = nir_src_as_const_value(intr->src[1]);
            if (v == NULL || v->u64 != addr)
               continue;

            nir_scalar value = nir_scalar_resolved(intr->src[0].ssa, 0);
            if (nir_scalar_is_const(value) &&
                (uint32_t)nir_scalar_as_uint(value) == want)
               return true;
         }
      }
   }

   return false;
}

/* 软件顶点着色器按实例分次派发（实例数超过派发网格一维的上限）：实例号 = 线程 y +
 * 这一次派发的实例基数，程序不读工作组号。
 *
 * 输入是 dEQP-VK.tessellation.misc_draw.tess_factor_barrier_bug 的那一笔：每实例
 * 4 个顶点（一个补丁的 4 个控制点）、524288 个实例（开发板实测；这一笔在开发板一个
 * 图元都没有画出）。着色器是 sw_vs.vert：与用例的顶点着色器一样把
 * gl_InstanceIndex 写进一个 flat 输出。
 *
 * 分次按驱动的纯函数（panvk_sw_vs_chunk）取：9 次，抽第 1、2 次与最后一次，各取
 * 这一次的第一个与最后一个线程 y。每个抽样把工作组号的 z 代两个值：0，以及 3。
 * 软件变体按 VERTEX 阶段编、由 RUN_COMPUTE 执行，工作组号的寄存器在这个阶段不是
 * 工作组号，开发板读到的不是 0；程序的结果不能随它变。核对三项：
 * - 写 gl_Position 的行号是（基数 + 线程 y）× 每实例顶点数 + 顶点号；
 * - 写进 flat 输出的值是 gl_VertexIndex + gl_InstanceIndex，其中实例号是
 *   基数 + 线程 y；
 * - 程序里没有 load_workgroup_id，按 v10 编出的程序不预载工作组号的三个寄存器
 *   （r57～r59），预载线程 y（r61）。
 */
static void
test_sw_vs_instance_chunks(void)
{
   const uint32_t verts = 4;
   const uint32_t instances = 524288;
   const uint32_t vertex = 3;
   const uint32_t chunks = panvk_sw_vs_chunk_count(instances);

   CHECK(chunks == 9, "sw vs chunks: %u instances give %u dispatches, want 9",
         instances, chunks);
   if (chunks != 9)
      return;

   static const uint32_t chunk_samples[] = {0, 1, 8};
   static const uint32_t wg_z_samples[] = {0, 3};

   for (unsigned c = 0; c < ARRAY_SIZE(chunk_samples); c++) {
      const struct panvk_sw_vs_chunk chunk =
         panvk_sw_vs_chunk(instances, chunk_samples[c]);
      const uint32_t y_samples[] = {0, chunk.count - 1};

      for (unsigned yi = 0; yi < ARRAY_SIZE(y_samples); yi++) {
         for (unsigned zi = 0; zi < ARRAY_SIZE(wg_z_samples); zi++) {
            const uint32_t y = y_samples[yi];
            const uint32_t wg_z = wg_z_samples[zi];
            const uint32_t instance = chunk.base + y;

            nir_shader *vs = sw_vs_lowered_with(sw_vs_spv, SW_VS_SPV_WORDS,
                                                chunk.base);
            if (vs == NULL)
               return;

            const uint64_t mask = vs->info.outputs_written;
            const unsigned wg_loads =
               count_intrinsic(vs, nir_intrinsic_load_workgroup_id);

            CHECK(wg_loads == 0,
                  "sw vs chunks: the program reads the workgroup id %u time(s); "
                  "a VERTEX-stage program run by RUN_COMPUTE has no workgroup "
                  "id register", wg_loads);

            substitute_sysvals_for_test(vs);
            fold_constants_to_fixpoint(vs);

            SUBSTITUTE_PARAM_FIELD(vs, VERTEX_PARAM_TEST_ADDR,
                                   struct poly_vertex_params, output_buffer,
                                   VERTEX_OUT_TEST_ADDR, 64);
            SUBSTITUTE_PARAM_FIELD(vs, VERTEX_PARAM_TEST_ADDR,
                                   struct poly_vertex_params, verts_per_instance,
                                   verts, 32);
            SUBSTITUTE_PARAM_FIELD(vs, VERTEX_PARAM_TEST_ADDR,
                                   struct poly_vertex_params, grid[0], verts, 32);
            SUBSTITUTE_PARAM_FIELD(vs, VERTEX_PARAM_TEST_ADDR,
                                   struct poly_vertex_params, grid[1], instances,
                                   32);
            SUBSTITUTE_PARAM_FIELD(vs, VERTEX_PARAM_TEST_ADDR,
                                   struct poly_vertex_params, index_size_B, 0,
                                   32);

            /* 硬件给这个程序的两个号：顶点号寄存器是线程 x，实例号寄存器是这
             * 一次派发里的线程 y。 */
            substitute_sysval_imm(vs, nir_intrinsic_load_raw_vertex_id_pan,
                                  vertex, 0, 0);
            substitute_sysval_imm(vs, nir_intrinsic_load_instance_id, y, 0, 0);
            substitute_sysval_imm(vs, nir_intrinsic_load_global_invocation_id,
                                  vertex, y, 0);
            substitute_sysval_imm(vs, nir_intrinsic_load_workgroup_id, vertex,
                                  y, wg_z);
            substitute_undef_with_zero(vs);
            fold_constants_to_fixpoint(vs);

            /* 不带索引的绘制：取索引缓冲的那一支是死分支。去掉它，顶点号才从
             * 选择里落成常数，写进 flat 输出的值才能核对。 */
            nir_opt_dead_cf(vs);
            nir_opt_remove_phis(vs);
            nir_opt_copy_prop(vs);
            fold_constants_to_fixpoint(vs);
            dump_nir(vs, "sw vs chunks");

            struct global_addrs addrs;
            collect_global_addrs(vs, &addrs);

            const uint32_t row = instance * verts + vertex;
            const uint64_t pos_addr =
               VERTEX_OUT_TEST_ADDR +
               (uint64_t)poly_tcs_in_offs_el(row, VARYING_SLOT_POS, mask) * 16;
            const uint64_t index_addr =
               VERTEX_OUT_TEST_ADDR +
               (uint64_t)poly_tcs_in_offs_el(row, VARYING_SLOT_VAR1, mask) * 16;

            CHECK(addrs_has_store(&addrs, pos_addr),
                  "sw vs chunks: dispatch %u (base %u), thread y %u, workgroup "
                  "z register %u: no store of gl_Position at row %u "
                  "(instance %u)", chunk_samples[c], chunk.base, y, wg_z, row,
                  instance);
            CHECK(global_store_uint_is(vs, index_addr, vertex + instance),
                  "sw vs chunks: dispatch %u (base %u), thread y %u, workgroup "
                  "z register %u: the flat output is not gl_VertexIndex %u + "
                  "gl_InstanceIndex %u", chunk_samples[c], chunk.base, y, wg_z,
                  vertex, instance);

            ralloc_free(vs);
         }
      }
   }

   /* 编出的程序预载哪些寄存器。 */
   nir_shader *vs = sw_vs_lowered(sw_vs_spv, SW_VS_SPV_WORDS);
   if (vs == NULL)
      return;

   struct pan_compile_inputs inputs = {
      .gpu_id = BOARD_GPU_ID,
      .gpu_variant = 0,
      .no_idvs = true,
   };
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;

   substitute_sysvals_for_test(vs);
   pan_shader_compile(vs, &inputs, &binary, &info);

   const uint64_t wg_regs =
      BITFIELD64_BIT(57) | BITFIELD64_BIT(58) | BITFIELD64_BIT(59);

   CHECK(util_dynarray_num_elements(&binary, uint8_t) > 0,
         "sw vs chunks: compiled to an empty binary");
   CHECK((info.preload & wg_regs) == 0,
         "sw vs chunks: the compiled program preloads workgroup id registers "
         "(preload 0x%" PRIx64 ", r57-r59 mask 0x%" PRIx64 ")", info.preload,
         info.preload & wg_regs);
   CHECK((info.preload & BITFIELD64_BIT(61)) != 0,
         "sw vs chunks: the compiled program does not preload r61 (thread y, "
         "preload 0x%" PRIx64 ")", info.preload);

   util_dynarray_fini(&binary);
   ralloc_free(vs);
}

/* 外壳着色器（poly_nir_lower_tcs 与 poly_nir_guard_tcs_patches）：补丁号 =
 * 实例号 × 每实例补丁数 + 工作组号的 x。 */
static void
test_wg_z_ignored_tcs(void)
{
   const uint64_t mask = TCS_PER_VERTEX_OUT;
   const uint32_t patches_per_instance = 2;
   const uint32_t inv = 1;

   static const struct {
      const char *name;
      uint32_t instances;
      uint32_t instance;
   } cases[] = {
      {"tcs, 1 instance", 1, 0},
      {"tcs, 3 instances, instance 0", 3, 0},
      {"tcs, 3 instances, instance 1", 3, 1},
   };

   for (unsigned c = 0; c < ARRAY_SIZE(cases); c++) {
      struct global_addrs ref[2];

      for (unsigned z = 0; z <= 1; z++) {
         nir_shader *nir = tess_prepare(tess_tesc_neighbors_spv,
                                        TESS_TESC_NEIGHBORS_SPV_WORDS,
                                        MESA_SHADER_TESS_CTRL);
         if (nir == NULL)
            return;

         tess_lower_io(nir);
         nir_opt_constant_folding(nir);
         (void)poly_nir_lower_tcs(nir);
         /* 驱动的次序：poly_nir_lower_tcs 之后、降 *_poly 内部指令之前 */
         poly_nir_guard_tcs_patches(nir);
         panvk_nir_lower_poly_intrinsics(nir);
         substitute_sysvals_for_test(nir);
         fold_constants_to_fixpoint(nir);

         CHECK(SUBSTITUTE_TESS_FIELD(tcs_buffer, TCS_OUT_TEST_ADDR, 64) > 0,
               "%s: no read of poly_tess_params::tcs_buffer", cases[c].name);
         SUBSTITUTE_TESS_FIELD(patches_per_instance, patches_per_instance, 32);
         SUBSTITUTE_TESS_FIELD(nr_patches, patches_per_instance * cases[c].instances,
                               32);
         SUBSTITUTE_TESS_FIELD(input_patch_size, 3, 32);
         SUBSTITUTE_TESS_FIELD(output_patch_size, 3, 32);
         CHECK(SUBSTITUTE_VP_FIELD(output_buffer, VERTEX_OUT_TEST_ADDR, 64) > 0,
               "%s: no read of poly_vertex_params::output_buffer",
               cases[c].name);
         SUBSTITUTE_VP_FIELD(outputs, mask, 64);

         substitute_sysval_imm(nir, nir_intrinsic_load_local_invocation_id, inv,
                               0, 0);
         substitute_sysval_imm(nir, nir_intrinsic_load_workgroup_id, 1,
                               cases[c].instance, z);
         substitute_undef_with_zero(nir);
         fold_constants_to_fixpoint(nir);

         collect_global_addrs(nir, &ref[z]);
         ralloc_free(nir);
      }

      const char *what = "";
      uint64_t got = 0, want = 0;
      CHECK(same_global_addrs(&ref[0], &ref[1], &what, &got, &want),
            "%s: wg.z changes the global %s (0x%" PRIx64 " with z=0, 0x%" PRIx64
            " with z=1)", cases[c].name, what, got, want);

      /* 写到所在补丁的那一段里：补丁号 = 实例号 × 每实例补丁数 + 工作组号的 x */
      const unsigned patch = cases[c].instance * patches_per_instance + 1;
      CHECK(addrs_has_store(&ref[0], tcs_out_test_addr(patch, inv,
                                                       VARYING_SLOT_POS, 0, 3,
                                                       mask)),
            "%s: no store of gl_out[%u].gl_Position in patch %u", cases[c].name,
            inv, patch);
   }
}

/* 几何链（poly_nir_lower_gs）：count 段的地址 = 实例号 × 每实例图元数 + 图元号，
 * 主段写输出索引缓冲同样按这个号。 */
static void
test_wg_z_ignored_gs(void)
{
   const uint32_t prims_per_instance = 1;

   static const struct {
      const char *name;
      uint32_t instances;
      uint32_t instance;
   } cases[] = {
      {"gs count/main, 1 instance", 1, 0},
      {"gs count/main, 3 instances, instance 0", 3, 0},
      {"gs count/main, 3 instances, instance 1", 3, 1},
   };

   for (unsigned c = 0; c < ARRAY_SIZE(cases); c++) {
      struct global_addrs count_ref[2], main_ref[2];
      unsigned count_stores = 0, main_loads = 0;

      for (unsigned z = 0; z <= 1; z++) {
         nir_shader *gs = spirv_to_nir_for_test(gs_xfb_dynamic_spv,
                                                GS_XFB_DYNAMIC_SPV_WORDS,
                                                MESA_SHADER_GEOMETRY);
         if (gs == NULL)
            return;

         nir_shader_gather_xfb_info(gs);
         nir_lower_system_values(gs);
         pan_preprocess_nir(gs, BOARD_GPU_ID);
         pan_nir_lower_texture_early(gs, BOARD_GPU_ID);

         struct panvk_gs_nir segs;
         if (!panvk_nir_lower_gs(gs, &segs)) {
            CHECK(false, "%s: panvk_nir_lower_gs failed", cases[c].name);
            ralloc_free(gs);
            return;
         }

         /* count 段：带流输出、前缀和，按实例号写 count 缓冲 */
         nir_shader *count = segs.count;
         if (count != NULL) {
            substitute_sysvals_for_test(count);
            fold_constants_to_fixpoint(count);
            CHECK(SUBSTITUTE_PARAM_FIELD(count, GEO_PARAM_TEST_ADDR,
                                         struct poly_geometry_params,
                                         count_buffer, COUNT_BUF_TEST_ADDR,
                                         64) > 0,
                  "%s: no read of poly_geometry_params::count_buffer",
                  cases[c].name);
            SUBSTITUTE_PARAM_FIELD(count, GEO_PARAM_TEST_ADDR,
                                   struct poly_geometry_params, grid[0],
                                   prims_per_instance, 32);
            SUBSTITUTE_PARAM_FIELD(count, GEO_PARAM_TEST_ADDR,
                                   struct poly_geometry_params, grid[1],
                                   cases[c].instances, 32);
            substitute_sysval_imm(count, nir_intrinsic_load_workgroup_id, 0,
                                  cases[c].instance, z);
            substitute_sysval_imm(count, nir_intrinsic_load_global_invocation_id,
                                  0, cases[c].instance, z);
            substitute_undef_with_zero(count);
            fold_constants_to_fixpoint(count);
            collect_global_addrs(count, &count_ref[z]);
            count_stores += count_ref[z].nr_stores;
         } else {
            memset(&count_ref[z], 0, sizeof(count_ref[z]));
         }

         /* 主段：动态形状，写输出索引缓冲 */
         substitute_sysvals_for_test(gs);
         fold_constants_to_fixpoint(gs);
         SUBSTITUTE_PARAM_FIELD(gs, GEO_PARAM_TEST_ADDR,
                                struct poly_geometry_params,
                                output_index_buffer, OUTPUT_INDEX_TEST_ADDR, 64);
         SUBSTITUTE_PARAM_FIELD(gs, GEO_PARAM_TEST_ADDR,
                                struct poly_geometry_params, grid[0],
                                prims_per_instance, 32);
         SUBSTITUTE_PARAM_FIELD(gs, GEO_PARAM_TEST_ADDR,
                                struct poly_geometry_params, grid[1],
                                cases[c].instances, 32);
         SUBSTITUTE_PARAM_FIELD(gs, GEO_PARAM_TEST_ADDR,
                                struct poly_geometry_params, primitives_log2, 0,
                                32);
         SUBSTITUTE_PARAM_FIELD(gs, VERTEX_PARAM_TEST_ADDR,
                                struct poly_vertex_params, output_buffer,
                                VERTEX_OUT_TEST_ADDR, 64);
         SUBSTITUTE_PARAM_FIELD(gs, VERTEX_PARAM_TEST_ADDR,
                                struct poly_vertex_params, outputs,
                                TCS_PER_VERTEX_OUT, 64);
         SUBSTITUTE_PARAM_FIELD(gs, VERTEX_PARAM_TEST_ADDR,
                                struct poly_vertex_params, grid[0], 3, 32);
         substitute_sysval_imm(gs, nir_intrinsic_load_workgroup_id, 0,
                               cases[c].instance, z);
         substitute_sysval_imm(gs, nir_intrinsic_load_global_invocation_id, 0,
                               cases[c].instance, z);
         substitute_undef_with_zero(gs);
         fold_constants_to_fixpoint(gs);
         collect_global_addrs(gs, &main_ref[z]);
         main_loads += main_ref[z].nr_loads;

         ralloc_free(segs.rast);
         ralloc_free(segs.pre);
         ralloc_free(segs.count);
         ralloc_free(gs);
      }

      CHECK(count_stores > 0, "%s: %u count stores, want the count segment to "
            "write the count buffer", cases[c].name, count_stores);
      CHECK(main_loads > 0, "%s: %u main reads, want the main segment to read "
            "the vertex output buffer", cases[c].name, main_loads);

      const char *what = "";
      uint64_t got = 0, want = 0;
      CHECK(same_global_addrs(&count_ref[0], &count_ref[1], &what, &got, &want),
            "%s: wg.z changes the count segment's global %s (0x%" PRIx64
            " with z=0, 0x%" PRIx64 " with z=1)", cases[c].name, what, got, want);
      CHECK(same_global_addrs(&main_ref[0], &main_ref[1], &what, &got, &want),
            "%s: wg.z changes the main segment's global %s (0x%" PRIx64
            " with z=0, 0x%" PRIx64 " with z=1)", cases[c].name, what, got, want);
   }
}

/* 实例数 65536 时派发网格折过（z 维是 2）：实例号是工作组号的 y 加 z × 65535，
 * 覆盖 0～65535 且不重复。拼法按 NIR 抽样核对（每个 (y, z) 代进去，count 段的地址
 * 必须落在实例号 × 每实例图元数那一段），整张网格的覆盖按同一个拼法在 C 里枚举
 * ——逐点过 NIR 是 131070 次折叠，用例运行不完。
 */
static void
test_wg_fold_restores_instances(void)
{
   const uint32_t instances = 65536;
   const uint32_t prims_per_instance = 1;

   struct {
      uint32_t y;
      uint32_t z;
      uint32_t want_instance;
   } samples[] = {
      {0, 0, 0},
      {1, 0, 1},
      {65534, 0, 65534},
      {0, 1, 65535},
   };

   uint64_t base = 0;
   unsigned count_words = 0;

   for (unsigned s = 0; s < ARRAY_SIZE(samples); s++) {
      nir_shader *gs = spirv_to_nir_for_test(gs_xfb_dynamic_spv,
                                             GS_XFB_DYNAMIC_SPV_WORDS,
                                             MESA_SHADER_GEOMETRY);
      if (gs == NULL)
         return;

      nir_shader_gather_xfb_info(gs);
      nir_lower_system_values(gs);
      pan_preprocess_nir(gs, BOARD_GPU_ID);
      pan_nir_lower_texture_early(gs, BOARD_GPU_ID);

      struct panvk_gs_nir segs;
      if (!panvk_nir_lower_gs(gs, &segs)) {
         CHECK(false, "fold 65536: panvk_nir_lower_gs failed");
         ralloc_free(gs);
         return;
      }

      CHECK(segs.count != NULL, "fold 65536: no count segment");
      if (segs.count == NULL) {
         ralloc_free(segs.rast);
         ralloc_free(segs.pre);
         ralloc_free(gs);
         return;
      }

      /* 前缀和让 count 段的地址随实例号走（不是固定写 0 号） */
      CHECK(segs.info.prefix_sum, "fold 65536: the count segment is not "
            "prefix summed, the address would not carry the instance id");

      substitute_sysvals_for_test(segs.count);
      fold_constants_to_fixpoint(segs.count);
      CHECK(SUBSTITUTE_PARAM_FIELD(segs.count, GEO_PARAM_TEST_ADDR,
                                   struct poly_geometry_params, count_buffer,
                                   COUNT_BUF_TEST_ADDR, 64) > 0,
            "fold 65536: no read of poly_geometry_params::count_buffer");
      SUBSTITUTE_PARAM_FIELD(segs.count, GEO_PARAM_TEST_ADDR,
                             struct poly_geometry_params, grid[0],
                             prims_per_instance, 32);
      SUBSTITUTE_PARAM_FIELD(segs.count, GEO_PARAM_TEST_ADDR,
                             struct poly_geometry_params, grid[1], instances,
                             32);
      substitute_sysval_imm(segs.count, nir_intrinsic_load_workgroup_id, 0,
                            samples[s].y, samples[s].z);
      substitute_sysval_imm(segs.count, nir_intrinsic_load_global_invocation_id,
                            0, samples[s].y, samples[s].z);
      substitute_undef_with_zero(segs.count);
      fold_constants_to_fixpoint(segs.count);

      struct global_addrs addrs;
      collect_global_addrs(segs.count, &addrs);

      CHECK(addrs.nr_stores == 1, "fold 65536: %u count stores, want 1",
            addrs.nr_stores);

      if (s == 0) {
         /* 实例 0 的地址作为基准；count_words 是每实例图元的字数 */
         base = addrs.store[0];
         count_words = segs.info.count_words;
      }

      const uint64_t want_addr =
         base + (uint64_t)samples[s].want_instance * prims_per_instance *
                   count_words * 4;
      CHECK(addrs.nr_stores == 1 && addrs.store[0] == want_addr,
            "fold 65536: (y %u, z %u) gives address 0x%" PRIx64
            ", want 0x%" PRIx64 " (instance %u)", samples[s].y, samples[s].z,
            addrs.store[0], want_addr, samples[s].want_instance);

      ralloc_free(segs.rast);
      ralloc_free(segs.pre);
      ralloc_free(segs.count);
      ralloc_free(gs);
   }

   /* 整张网格（65535 × 2）按同一个拼法枚举：实例号覆盖 0～65535、不重复 */
   CHECK(poly_wg_folded(instances), "fold 65536: the fold flag is off");
   uint8_t *seen = calloc(instances, 1);
   CHECK(seen != NULL, "fold 65536: out of memory");
   if (seen != NULL) {
      unsigned covered = 0;
      for (uint32_t z = 0; z < 2; z++) {
         for (uint32_t y = 0; y < POLY_WG_COUNT_MAX; y++) {
            const uint32_t instance = poly_wg_unfold_y(y, z, instances);

            /* 最后一层比实例数多出来的实例由着色器按实例号挡掉 */
            if (instance >= instances)
               continue;

            CHECK(!seen[instance], "fold 65536: instance %u appears twice",
                  instance);
            seen[instance] = 1;
            covered++;
         }
      }
      CHECK(covered == instances, "fold 65536: %u instances covered, want %u",
            covered, instances);
      free(seen);
   }
}

/* 外壳着色器的补丁常量。tess_tesc_patch_consts.tesc 把 gl_PatchVerticesIn（管线状态
 * 的补丁控制点数）与 gl_PrimitiveID（补丁号）写成补丁常量。补丁控制点数按真实用例
 * 的四个取值各代一遍：这个值是动态状态，poly 降成读 poly_tess_params 的字段。
 * 补丁号取工作组号；补丁在命令流里的位置是"每实例补丁数 × 实例号 + 工作组号"。
 */
static void
test_tess_control_patch_constants(void)
{
   static const unsigned sizes[] = {1, 3, 4, 32};
   /* tess_tesc_patch_consts.tesc 写死的六个级别：外层 1、2、3、4，内层 5、6 */
   static const float outer[] = {1.0f, 2.0f, 3.0f, 4.0f};
   static const float inner[] = {5.0f, 6.0f};
   const uint64_t mask = TCS_PER_VERTEX_OUT;

   for (unsigned i = 0; i < ARRAY_SIZE(sizes); i++) {
      nir_shader *nir = tess_prepare(tess_tesc_patch_consts_spv,
                                     TESS_TESC_PATCH_CONSTS_SPV_WORDS,
                                     MESA_SHADER_TESS_CTRL);
      if (nir == NULL)
         return;

      struct panvk_tess_info info;
      struct panvk_tess_layout layout;
      panvk_tess_info_fill(&info, &layout, nir);
      /* 补丁常量的 location 1：位图两位，逐顶点输出三个 */
      CHECK(layout.output_patch_size == 3 && layout.nr_patch_outputs == 2 &&
               layout.per_vertex_outputs == mask,
            "tesc patch consts: patch size %u, patch outputs %u, per-vertex "
            "outputs 0x%" PRIx64,
            layout.output_patch_size, layout.nr_patch_outputs,
            layout.per_vertex_outputs);

      tess_lower_io(nir);
      (void)poly_nir_lower_tcs(nir);
      panvk_nir_lower_poly_intrinsics(nir);

      nir_inline_sysval(nir, nir_intrinsic_load_tess_param_buffer_poly,
                        TESS_PARAM_TEST_ADDR);
      nir_inline_sysval(nir, nir_intrinsic_load_vertex_param_buffer_poly,
                        VERTEX_PARAM_TEST_ADDR);

      /* 参数缓冲的地址折进读字段的地址里，下面才认得出是哪个字段 */
      nir_opt_constant_folding(nir);

      CHECK(SUBSTITUTE_TESS_FIELD(tcs_buffer, TCS_OUT_TEST_ADDR, 64) > 0,
            "tesc patch consts: no read of poly_tess_params::tcs_buffer");
      CHECK(SUBSTITUTE_TESS_FIELD(input_patch_size, sizes[i], 32) > 0,
            "tesc patch consts %u: no read of "
            "poly_tess_params::input_patch_size",
            sizes[i]);
      SUBSTITUTE_TESS_FIELD(output_patch_size, 3, 32);
      SUBSTITUTE_TESS_FIELD(tcs_per_vertex_outputs, mask, 64);

      /* 每实例 4 个补丁，这个补丁是实例 1 的 2 号：补丁号 2，位置 1 × 4 + 2 = 6 */
      SUBSTITUTE_TESS_FIELD(patches_per_instance, 4, 32);
      /* 两个实例：补丁总数 4 × 2，没有折网格 */
      SUBSTITUTE_TESS_FIELD(nr_patches, 8, 32);
      substitute_sysval_imm(nir, nir_intrinsic_load_workgroup_id, 2, 1, 0);
      substitute_sysval_imm(nir, nir_intrinsic_load_local_invocation_id, 0, 0,
                            0);

      substitute_undef_with_zero(nir);
      fold_constants_to_fixpoint(nir);

      char where[64];
      snprintf(where, sizeof(where), "tesc patch consts %u", sizes[i]);

      /* 断言三件事的第一条：降完之后不留 *_poly 内部指令 */
      check_leftover_intrinsics(nir, false, where);

      struct global_addrs addrs;
      collect_global_addrs(nir, &addrs);

      const unsigned patch = 1 * 4 + 2;
      const uint64_t patch_out = tcs_out_test_addr(
         patch, 0, VARYING_SLOT_PATCH0 + 1, 2, 3, mask);

      /* 补丁常量：x 是补丁控制点数（动态状态），y 是补丁号（工作组号） */
      CHECK(global_store_channel_is(nir, patch_out, 0, (float)sizes[i]),
            "%s: gl_PatchVerticesIn is not written to the patch constants",
            where);
      CHECK(global_store_channel_is(nir, patch_out, 1, 2.0f),
            "%s: gl_PrimitiveID is not the workgroup id", where);

      /* 级别写在每补丁那一段的开头：外层 4 个字，紧接内层 2 个字。六个值互不
       * 相同，逐字核对，写到别的字或交换分量都看得出来。
       */
      const uint64_t outer_base = tcs_out_test_addr(
         patch, 0, VARYING_SLOT_TESS_LEVEL_OUTER, 2, 3, mask);
      const uint64_t inner_base = tcs_out_test_addr(
         patch, 0, VARYING_SLOT_TESS_LEVEL_INNER, 2, 3, mask);

      for (unsigned j = 0; j < 4; j++) {
         CHECK(global_store_channel_is(nir, outer_base + 4 * j, 0, outer[j]),
               "%s: gl_TessLevelOuter[%u] is not %g", where, j, outer[j]);
      }
      for (unsigned j = 0; j < 2; j++) {
         CHECK(global_store_channel_is(nir, inner_base + 4 * j, 0, inner[j]),
               "%s: gl_TessLevelInner[%u] is not %g", where, j, inner[j]);
      }

      ralloc_free(nir);
   }
}

/* 域着色器读补丁常量。tess_patch_consts.tese 读 gl_TessLevelOuter/Inner、补丁常量
 * 块、gl_PrimitiveID 与 gl_PatchVerticesIn。四条都从控制点缓冲或参数缓冲取：级别与
 * 补丁常量块在每补丁那一段里，补丁号由域点的顶点号算，控制点数读参数缓冲的字段。
 * 顶点号按细分器写的原始号代：高 13 位是补丁号、低 13 位是补丁内的顶点号
 * （POLY_TES_PATCH_ID_STRIDE）。
 */
static void
test_tess_eval_patch_constants(void)
{
   const uint64_t mask = TCS_PER_VERTEX_OUT;

   nir_shader *nir = tess_prepare(tess_patch_consts_spv,
                                  TESS_PATCH_CONSTS_SPV_WORDS,
                                  MESA_SHADER_TESS_EVAL);
   if (nir == NULL)
      return;

   CHECK(nir->info.tess._primitive_mode == TESS_PRIMITIVE_TRIANGLES &&
            nir->info.tess.spacing == TESS_SPACING_FRACTIONAL_EVEN &&
            nir->info.tess.ccw && !nir->info.tess.point_mode,
         "tes patch consts: domain %u, spacing %u, winding %d, point mode %d",
         nir->info.tess._primitive_mode, nir->info.tess.spacing,
         nir->info.tess.ccw, nir->info.tess.point_mode);

   tess_lower_io(nir);
   (void)poly_nir_lower_tes(nir, true);
   pan_nir_move_point_size_after_outputs(nir);
   panvk_nir_lower_poly_intrinsics(nir);

   nir_inline_sysval(nir, nir_intrinsic_load_tess_param_buffer_poly,
                     TESS_PARAM_TEST_ADDR);

   /* 参数缓冲的地址折进读字段的地址里，下面才认得出是哪个字段 */
   nir_opt_constant_folding(nir);

   /* 外壳着色器建的这一份：3 个控制点、2 个补丁常量槽、自己的逐顶点输出位图 */
   CHECK(SUBSTITUTE_TESS_FIELD(tcs_buffer, TCS_OUT_TEST_ADDR, 64) > 0,
         "tes patch consts: no read of poly_tess_params::tcs_buffer");
   CHECK(SUBSTITUTE_TESS_FIELD(output_patch_size, 3, 32) > 0,
         "tes patch consts: no read of poly_tess_params::output_patch_size");
   CHECK(SUBSTITUTE_TESS_FIELD(tcs_patch_constants, 2, 32) > 0,
         "tes patch consts: no read of poly_tess_params::tcs_patch_constants");
   CHECK(SUBSTITUTE_TESS_FIELD(tcs_per_vertex_outputs, mask, 64) > 0,
         "tes patch consts: no read of "
         "poly_tess_params::tcs_per_vertex_outputs");
   SUBSTITUTE_TESS_FIELD(patches_per_instance, 4, 32);

   /* 原始顶点号 8192 × 2 + 5：补丁号 2，补丁内的顶点号 5 */
   CHECK(substitute_sysval_imm(nir, nir_intrinsic_load_vertex_id,
                               POLY_TES_PATCH_ID_STRIDE * 2 + 5, 0, 0) > 0,
         "tes patch consts: no read of the vertex id");

   substitute_undef_with_zero(nir);
   fold_constants_to_fixpoint(nir);

   struct global_addrs addrs;
   collect_global_addrs(nir, &addrs);

   const unsigned patch = 2;

   /* 级别与补丁常量块都在补丁 2 的那一段里：外层级别在第 0 个字，内层在第 4 个
    * 字，补丁常量 location 1 在第 10 个字 */
   const uint64_t outer_base = tcs_out_test_addr(
      patch, 0, VARYING_SLOT_TESS_LEVEL_OUTER, 2, 3, mask);
   CHECK(addrs_has_load(&addrs, outer_base + 4) &&
            addrs_has_load(&addrs, outer_base + 12),
         "tes patch consts: gl_TessLevelOuter[1] and [3] are not read from the "
         "patch");
   CHECK(addrs_has_load(&addrs, tcs_out_test_addr(
                                    patch, 0, VARYING_SLOT_TESS_LEVEL_INNER, 2, 3,
                                    mask)),
         "tes patch consts: gl_TessLevelInner is not read from the patch");
   CHECK(addrs_has_load(&addrs, tcs_out_test_addr(
                                    patch, 0, VARYING_SLOT_PATCH0 + 1, 2, 3, mask)),
         "tes patch consts: the patch constant input is not read from the "
         "patch");

   /* 控制点数与控制点号折叠成常数落到输出：3 是参数缓冲里的补丁大小，2 是补丁号 */
   CHECK(has_constant_output_component(nir, 3.0f),
         "tes patch consts: gl_PatchVerticesIn did not reach an output");
   CHECK(has_constant_output_component(nir, 2.0f),
         "tes patch consts: gl_PrimitiveID did not reach an output");

   ralloc_free(nir);
}

/* ---- 阶段之间 16 位输入输出（panvk_io16.h） ---- */

/* 程序里 16 位的全局读写各有几条。poly 那一路的读写放宽之后，读写顶点输出缓冲、
 * 外壳输出缓冲的指令一条 16 位的都不该剩：16 位的向量读写按 2 字节一个分量排，
 * 与 poly 的 4 字节步长对不上。 */
static void
count_global_io16(nir_shader *s, unsigned *loads16, unsigned *stores16)
{
   *loads16 = 0;
   *stores16 = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            switch (intr->intrinsic) {
            case nir_intrinsic_load_global:
            case nir_intrinsic_load_global_constant:
               if (intr->def.bit_size == 16)
                  (*loads16)++;
               break;
            case nir_intrinsic_store_global:
               if (nir_src_bit_size(intr->src[0]) == 16)
                  (*stores16)++;
               break;
            default:
               break;
            }
         }
      }
   }
}

/* 写某个槽的第一条 store_output，没有时返回 NULL。 */
static nir_intrinsic_instr *
find_output_store(nir_shader *s, gl_varying_slot location)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic == nir_intrinsic_store_output &&
                nir_intrinsic_io_semantics(intr).location == location)
               return intr;
         }
      }
   }

   return NULL;
}

/* 与 tess_prepare 相同，只是 SPIR-V 先经 spirv_to_nir_vk_for_test。 */
static nir_shader *
io16_tess_prepare(const uint32_t *spv, unsigned words, mesa_shader_stage stage)
{
   nir_shader *nir = spirv_to_nir_vk_for_test(spv, words, stage);
   if (nir == NULL)
      return NULL;

   nir_lower_io_vars_to_temporaries(nir, nir_shader_get_entrypoint(nir),
                                    nir_var_shader_out);
   nir_lower_system_values(nir);
   pan_preprocess_nir(nir, BOARD_GPU_ID);
   nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));

   return nir;
}

/* 各阶段哪一侧经过 poly 的内存，以及 rast 段各槽的分量类型。 */
static void
test_io16_route(void)
{
   static const struct {
      mesa_shader_stage stage;
      bool sw;
      bool inputs;
      bool outputs;
   } want[] = {
      {MESA_SHADER_VERTEX, false, false, false},
      {MESA_SHADER_VERTEX, true, false, true},
      {MESA_SHADER_TESS_CTRL, false, true, true},
      {MESA_SHADER_TESS_EVAL, false, true, false},
      {MESA_SHADER_TESS_EVAL, true, true, true},
      {MESA_SHADER_GEOMETRY, false, true, true},
      {MESA_SHADER_FRAGMENT, false, false, false},
      {MESA_SHADER_COMPUTE, false, false, false},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(want); i++) {
      struct panvk_io16_route r =
         panvk_io16_route_get(want[i].stage, want[i].sw);
      CHECK(r.inputs == want[i].inputs && r.outputs == want[i].outputs,
            "io16 route of stage %d (sw %d): inputs %d outputs %d, want %d %d",
            want[i].stage, want[i].sw, r.inputs, r.outputs, want[i].inputs,
            want[i].outputs);
   }

   /* CTS 的几何用例把 16 位输出写在 location 2（VAR2）；浮点与整数各一个槽。 */
   const struct panvk_io16_slots io16 = {
      .slots = BITFIELD64_BIT(VARYING_SLOT_VAR2) |
               BITFIELD64_BIT(VARYING_SLOT_VAR3),
      .float_slots = BITFIELD64_BIT(VARYING_SLOT_VAR2),
   };

   CHECK(panvk_io16_rast_src_type(VARYING_SLOT_VAR2, io16) == nir_type_float16,
         "a 16-bit float slot must be written back as float16");
   CHECK(panvk_io16_rast_src_type(VARYING_SLOT_VAR3, io16) == nir_type_uint16,
         "a 16-bit integer slot must be written back as uint16");
   CHECK(panvk_io16_rast_src_type(VARYING_SLOT_VAR4, io16) == nir_type_float32,
         "a 32-bit slot must stay float32");
   CHECK(panvk_io16_rast_src_type(VARYING_SLOT_POS, io16) == nir_type_float32,
         "the position must stay float32");

   const struct panvk_io16_slots none = {0, 0};
   CHECK(panvk_io16_rast_src_type(VARYING_SLOT_LAYER, none) == nir_type_uint32 &&
            panvk_io16_rast_src_type(VARYING_SLOT_VIEWPORT, none) ==
               nir_type_uint32 &&
            panvk_io16_rast_src_type(VARYING_SLOT_PRIMITIVE_ID, none) ==
               nir_type_uint32,
         "layer, viewport and primitive ID must stay uint32");
}

/* CTS 几何用例的几何着色器：16 位输出（以及 16 位输入）。poly 拼输出向量时曾因
 * nir_builder 里断言中止，这里调用 panvk_nir_lower_gs 就是复现。 */
static void
run_io16_gs_case(const uint32_t *spv, unsigned words, const char *name,
                 nir_alu_type want_type, unsigned want_comps)
{
   nir_shader *gs = spirv_to_nir_vk_for_test(spv, words, MESA_SHADER_GEOMETRY);
   if (gs == NULL)
      return;

   nir_shader_gather_xfb_info(gs);
   nir_lower_system_values(gs);
   pan_preprocess_nir(gs, BOARD_GPU_ID);
   pan_nir_lower_texture_early(gs, BOARD_GPU_ID);

   struct panvk_gs_nir segs;
   bool lowered = panvk_nir_lower_gs(gs, &segs);

   CHECK(lowered && segs.rast != NULL && segs.pre != NULL,
         "%s: panvk_nir_lower_gs failed", name);
   if (!lowered || segs.rast == NULL || segs.pre == NULL) {
      ralloc_free(segs.count);
      ralloc_free(segs.rast);
      ralloc_free(segs.pre);
      ralloc_free(gs);
      return;
   }

   unsigned loads16, stores16;
   count_global_io16(gs, &loads16, &stores16);
   CHECK(loads16 == 0 && stores16 == 0,
         "%s: the main GS still has %u 16-bit global loads and %u 16-bit "
         "global stores",
         name, loads16, stores16);

   /* rast 写硬件 varying：原来 16 位的槽写回 16 位，片元着色器按 F16 读；位置照旧
    * 32 位。 */
   nir_intrinsic_instr *st = find_output_store(segs.rast, VARYING_SLOT_VAR2);
   CHECK(st != NULL && nir_src_bit_size(st->src[0]) == 16 &&
            nir_src_num_components(st->src[0]) == want_comps &&
            nir_intrinsic_src_type(st) == want_type,
         "%s: rast writes VAR2 as %u x %u bits, type 0x%x; want %u x 16 bits, "
         "type 0x%x",
         name, st ? nir_src_num_components(st->src[0]) : 0,
         st ? nir_src_bit_size(st->src[0]) : 0,
         st ? (unsigned)nir_intrinsic_src_type(st) : 0, want_comps,
         (unsigned)want_type);

   nir_intrinsic_instr *pos = find_output_store(segs.rast, VARYING_SLOT_POS);
   CHECK(pos != NULL && nir_src_bit_size(pos->src[0]) == 32 &&
            nir_intrinsic_src_type(pos) == nir_type_float32,
         "%s: rast must write the position as float32", name);

   const struct panvk_io16_slots want_io16 = {
      .slots = BITFIELD64_BIT(VARYING_SLOT_VAR2),
      .float_slots = want_type == nir_type_float16
                        ? BITFIELD64_BIT(VARYING_SLOT_VAR2)
                        : 0,
   };
   check_rast_outputs_io16(segs.rast, want_io16);

   const bool static_shape = segs.info.shape != POLY_GS_SHAPE_DYNAMIC_INDEXED;

   check_leftover_intrinsics(gs, true, name);
   substitute_sysvals_for_test(gs);
   check_leftover_intrinsics(gs, false, name);
   compile_v10(gs, false, static_shape, name);

   if (segs.count != NULL) {
      substitute_sysvals_for_test(segs.count);
      compile_v10(segs.count, false, false, "io16 gs count");
   }

   substitute_sysvals_for_test(segs.pre);
   compile_v10(segs.pre, false, false, "io16 pre-gs");

   pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
   substitute_sysvals_for_test(segs.rast);
   check_leftover_intrinsics(segs.rast, false, "io16 gs rast");
   compile_v10(segs.rast, false, false, "io16 gs rast");

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(gs);
}

/* CTS 顶点用例的顶点着色器：写 16 位浮点输出。软件变体写顶点输出缓冲，
 * poly_nir_lower_vs_before_gs 要求值是 32 位，否则中止；硬件变体的输出仍是 16 位。 */
static void
test_io16_vs(void)
{
   nir_shader *vs = spirv_to_nir_vk_for_test(io16_vs_f16_spv, IO16_VS_F16_SPV_WORDS,
                                          MESA_SHADER_VERTEX);
   if (vs == NULL)
      return;

   nir_lower_io_vars_to_temporaries(vs, nir_shader_get_entrypoint(vs),
                                    nir_var_shader_out);
   nir_lower_system_values(vs);
   pan_preprocess_nir(vs, BOARD_GPU_ID);
   nir_assign_io_var_locations(vs, nir_var_shader_out);
   nir_lower_io(vs, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);

   nir_shader *hw = nir_shader_clone(NULL, vs);

   /* 软件变体 */
   panvk_nir_postprocess(vs, BOARD_GPU_ID, true);

   unsigned loads16, stores16;
   count_global_io16(vs, &loads16, &stores16);
   CHECK(count_output_io(vs) == 0 && stores16 == 0,
         "io16 sw vs: %u output writes and %u 16-bit global stores are left",
         count_output_io(vs), stores16);

   nir_shader_intrinsics_pass(vs, lower_vs_input_to_attribute,
                              nir_metadata_control_flow, NULL);
   lower_vs_sw_for_test(vs);
   substitute_sysvals_for_test(vs);
   check_leftover_intrinsics(vs, false, "io16 sw vs");
   compile_v10_postprocessed(vs, true, false, "io16 sw vs");
   ralloc_free(vs);

   /* 硬件变体：16 位输出原样留给硬件 varying */
   panvk_nir_postprocess(hw, BOARD_GPU_ID, false);

   nir_intrinsic_instr *st = find_output_store(hw, VARYING_SLOT_VAR2);
   CHECK(st != NULL && nir_src_bit_size(st->src[0]) == 16,
         "io16 hw vs: VAR2 must still be written as 16 bits");

   nir_shader_intrinsics_pass(hw, lower_vs_input_to_attribute,
                              nir_metadata_control_flow, NULL);
   substitute_sysvals_for_test(hw);
   compile_v10_postprocessed(hw, false, false, "io16 hw vs");
   ralloc_free(hw);
}

/* CTS 外壳用例的外壳与域着色器：逐顶点读写 16 位整数。外壳着色器两侧都在 poly 的
 * 缓冲里；域着色器两个变体都从外壳输出缓冲读，软件变体还写顶点输出缓冲（此处
 * 断言中止），硬件变体的输出仍是 16 位。 */
static void
test_io16_tess(void)
{
   unsigned loads16, stores16;

   nir_shader *tcs = io16_tess_prepare(io16_tcs_i16_spv, IO16_TCS_I16_SPV_WORDS,
                                  MESA_SHADER_TESS_CTRL);
   if (tcs != NULL) {
      tess_lower_io(tcs);
      nir_opt_constant_folding(tcs);

      panvk_nir_widen_io16(tcs,
                           panvk_io16_route_get(MESA_SHADER_TESS_CTRL, false));
      (void)poly_nir_lower_tcs(tcs);

      count_global_io16(tcs, &loads16, &stores16);
      CHECK(loads16 == 0 && stores16 == 0,
            "io16 tcs: %u 16-bit global loads and %u 16-bit global stores "
            "are left",
            loads16, stores16);
      CHECK(count_input_io(tcs) == 0 && count_output_io(tcs) == 0,
            "io16 tcs: I/O intrinsics are left after the poly lowering");

      finish_tcs_and_compile(tcs, "io16 tcs");
      ralloc_free(tcs);
   }

   /* 域着色器的硬件变体 */
   nir_shader *hw = io16_tess_prepare(io16_tes_i16_spv, IO16_TES_I16_SPV_WORDS,
                                 MESA_SHADER_TESS_EVAL);
   if (hw != NULL) {
      tess_lower_io(hw);
      panvk_nir_widen_io16(hw,
                           panvk_io16_route_get(MESA_SHADER_TESS_EVAL, false));
      (void)poly_nir_lower_tes(hw, true);
      pan_nir_move_point_size_after_outputs(hw);

      count_global_io16(hw, &loads16, &stores16);
      CHECK(loads16 == 0,
            "io16 tes hw: %u 16-bit loads from the TCS output buffer", loads16);

      nir_intrinsic_instr *st = find_output_store(hw, VARYING_SLOT_VAR2);
      CHECK(st != NULL && nir_src_bit_size(st->src[0]) == 16,
            "io16 tes hw: VAR2 must still be written as 16 bits");

      panvk_nir_lower_poly_intrinsics(hw);
      substitute_sysvals_for_test(hw);
      check_leftover_intrinsics(hw, false, "io16 tes hw");
      compile_v10(hw, false, false, "io16 tes hw");
      ralloc_free(hw);
   }

   /* 域着色器的软件变体 */
   nir_shader *sw = io16_tess_prepare(io16_tes_i16_spv, IO16_TES_I16_SPV_WORDS,
                                 MESA_SHADER_TESS_EVAL);
   if (sw != NULL) {
      tess_lower_io(sw);
      panvk_nir_widen_io16(sw,
                           panvk_io16_route_get(MESA_SHADER_TESS_EVAL, true));
      (void)poly_nir_lower_tes(sw, false);
      (void)poly_nir_lower_vs_before_gs(sw);
      sw->info.stage = MESA_SHADER_VERTEX;
      memset(&sw->info.vs, 0, sizeof(sw->info.vs));

      count_global_io16(sw, &loads16, &stores16);
      CHECK(loads16 == 0 && stores16 == 0,
            "io16 tes sw: %u 16-bit global loads and %u 16-bit global stores "
            "are left",
            loads16, stores16);

      panvk_nir_postprocess(sw, BOARD_GPU_ID, true);
      lower_vs_sw_for_test(sw);
      substitute_sysvals_for_test(sw);
      check_leftover_intrinsics(sw, false, "io16 tes sw");
      compile_v10_postprocessed(sw, true, false, "io16 tes sw");
      ralloc_free(sw);
   }
}

/* 顶点着色器硬件变体的真实 SPIR-V → 与驱动同序的降低 → varying 输出表
 * （pan_nir_collect_varyings 按 PAN_MEDIUMP_VARY_32BIT 收）。返回的 nir_shader 由
 * 调用方 ralloc_free；SPIR-V 解析不了时返回 NULL，info 全零。
 * test_io16_slots 与 test_io16_fs_layout 共用，两处传入同一份真实输入。 */
static nir_shader *
io16_vs_varyings(const uint32_t *spv, unsigned words,
                 struct pan_shader_info *info)
{
   memset(info, 0, sizeof(*info));

   nir_shader *vs = spirv_to_nir_vk_for_test(spv, words, MESA_SHADER_VERTEX);
   if (vs == NULL)
      return NULL;

   nir_lower_io_vars_to_temporaries(vs, nir_shader_get_entrypoint(vs),
                                    nir_var_shader_out);
   nir_lower_system_values(vs);
   pan_preprocess_nir(vs, BOARD_GPU_ID);
   /* panvk_lower_nir 末尾的同一条重收集：outputs_written 从输出变量收出，
    * 要在 nir_lower_io 之前（变量还在时）做，与管线同序。 */
   nir_shader_gather_info(vs, nir_shader_get_entrypoint(vs));
   nir_assign_io_var_locations(vs, nir_var_shader_out);
   nir_lower_io(vs, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);

   pan_nir_collect_varyings(vs, info, PAN_MEDIUMP_VARY_32BIT);
   return vs;
}

/* 顶点着色器硬件变体的 varying 输出表 → 内部两种几何着色器的"16 位槽"掩码
 * （panvk_io16.h 的 panvk_io16_slots_from_varyings）。表的格式由
 * pan_nir_collect_varyings 按每条 store_output 的分量类型填，bifrost 一侧按
 * PAN_MEDIUMP_VARY_32BIT 收；这里的顶点着色器单独降低，不经链接编译时的 16 位
 * mediump 降低（test_mediump_vary16），所以格式的分量是 16 位就等于这个槽声明成
 * 16 位。
 * 传入真实 SPIR-V：CTS 16 位输入输出子组的三种形状（f16vec4 在 location 0、
 * i16vec2 在 location 1、f16 标量在 location 2），核对格式与掩码的两类。 */
static void
test_io16_slots(const uint32_t *spv, unsigned words, const char *name,
                gl_varying_slot slot, enum pipe_format want_format,
                struct panvk_io16_slots want)
{
   struct pan_shader_info info;
   nir_shader *vs = io16_vs_varyings(spv, words, &info);

   if (vs == NULL)
      return;

   /* 表里也排了位置这类内置输出，所以按 location 找这一项，不按下标当槽号。 */
   const struct pan_shader_varying *var = NULL;

   for (unsigned i = 0; i < info.varyings.output_count; i++) {
      if (info.varyings.output[i].location == slot)
         var = &info.varyings.output[i];
   }

   CHECK(var != NULL, "%s: slot %u is not in the %u varying outputs", name,
         slot, info.varyings.output_count);
   CHECK(var == NULL || var->format == want_format,
         "%s: slot %u format %u, want %u", name, slot,
         var != NULL ? (unsigned)var->format : 0u, (unsigned)want_format);

   const struct panvk_io16_slots io16 = panvk_io16_slots_from_varyings(
      info.varyings.output, info.varyings.output_count);

   CHECK(io16.slots == want.slots && io16.float_slots == want.float_slots,
         "%s: io16 slots 0x%" PRIx64 " float 0x%" PRIx64 ", want 0x%" PRIx64
         " float 0x%" PRIx64,
         name, io16.slots, io16.float_slots, want.slots, want.float_slots);

   ralloc_free(vs);
}

/* rast 段写 16 位槽的布局与片元着色器读这个槽的布局对不对得上：两边各自按自己的表
 * 决定每个分量占几个字节，中间没有别的换算，所以同一个槽的字节数必须相同。
 * - rast 段：panvk_io16_rast_src_type 给出的分量类型，四个分量。
 * - 片元着色器：自己的 varying 输入表（pan_nir_collect_varyings）的格式。
 * 片元着色器只按自己的声明编、驱动改不动它，这一条只能靠 rast 段对齐；内部两种几何
 * 着色器加 16 位槽之前 rast 段一律按 32 位写，这里是 16 字节对 8 字节。
 * 掩码取自 io16_vs_f16vec4_spv 的真实 varying 输出表，不是自设的取值。
 */
static void
test_io16_fs_layout(void)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_FRAGMENT, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "io16 fs layout");
   nir_shader *fs = b.shader;

   nir_variable *in = nir_variable_create(
      fs, nir_var_shader_in, glsl_vector_type(GLSL_TYPE_FLOAT16, 4), "in_f16");
   in->data.location = VARYING_SLOT_VAR0;
   in->data.interpolation = INTERP_MODE_SMOOTH;

   /* 这条读要留在 IR 里：varying 输入表由它的 load 产生，下面不运行删死代码的通道。
    * 读到的值本身不用，(void) 是取到的丢弃。 */
   (void)nir_load_var(&b, in);

   nir_variable *out =
      nir_variable_create(fs, nir_var_shader_out, glsl_vec4_type(), "out_c");
   out->data.location = FRAG_RESULT_DATA0;
   nir_store_var(&b, out, nir_imm_vec4(&b, 0.0f, 0.0f, 0.0f, 1.0f), 0xf);

   nir_assign_io_var_locations(fs, nir_var_shader_in);
   nir_assign_io_var_locations(fs, nir_var_shader_out);
   nir_lower_io(fs, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);

   struct pan_shader_info info = {0};

   pan_nir_collect_varyings(fs, &info, PAN_MEDIUMP_VARY_32BIT);

   const struct pan_shader_varying *var = NULL;

   for (unsigned i = 0; i < info.varyings.input_count; i++) {
      if (info.varyings.input[i].location == VARYING_SLOT_VAR0)
         var = &info.varyings.input[i];
   }

   CHECK(var != NULL && var->format == PIPE_FORMAT_R16G16B16A16_FLOAT,
         "io16 fs layout: the fragment shader reads slot %u as format %u, want "
         "%u",
         VARYING_SLOT_VAR0, var != NULL ? (unsigned)var->format : 0u,
         (unsigned)PIPE_FORMAT_R16G16B16A16_FLOAT);

   /* 掩码按绘制时同一条路算：顶点着色器硬件变体的 varying 输出表 →
    * panvk_io16_slots_from_varyings。表由 io16_vs_f16vec4_spv 决定，掩码的计算一漂移，
    * 下面 rast 段写的字节数就对不上，这条用例失败。 */
   struct pan_shader_info vs_info;
   nir_shader *vs =
      io16_vs_varyings(io16_vs_f16vec4_spv, IO16_VS_F16VEC4_SPV_WORDS, &vs_info);
   struct panvk_io16_slots io16 = {0, 0};

   if (vs != NULL)
      io16 = panvk_io16_slots_from_varyings(vs_info.varyings.output,
                                            vs_info.varyings.output_count);

   CHECK(panvk_io16_slot_is16(VARYING_SLOT_VAR0, io16),
         "io16 fs layout: slot %u is not in the 16-bit mask 0x%" PRIx64
         " of the %u varying outputs of the vertex shader",
         VARYING_SLOT_VAR0, io16.slots, vs_info.varyings.output_count);

   if (vs != NULL)
      ralloc_free(vs);

   const unsigned rast_bits = nir_alu_type_get_type_size(
      panvk_io16_rast_src_type(VARYING_SLOT_VAR0, io16));
   const unsigned rast_bytes = 4 * (rast_bits / 8);
   const unsigned fs_bytes =
      var != NULL ? util_format_get_blocksize(var->format) : 0;

   CHECK(rast_bytes == fs_bytes,
         "io16 fs layout: the rast writes %u bytes of slot %u, the fragment "
         "shader reads %u",
         rast_bytes, VARYING_SLOT_VAR0, fs_bytes);

   ralloc_free(fs);
}

/* ---- 顶点段与片元段链接编译时的 16 位 mediump varying ----------------------
 *
 * 两段按驱动的次序降低（pan_nir.h 的 pan_nir_mediump_vary16_*）：先从顶点段的输出
 * 变量取候选槽，片元段 I/O 降低后从候选里选出按 16 位读的槽，顶点段 I/O 降低后按
 * 同一组槽写。槽的设定：
 *   VAR0：两段都是 mediump vec4、平滑插值                    → 16 位
 *   VAR1：两段都是 mediump vec4，片元段拿它当纹理坐标        → 32 位
 *   VAR2：两段都是 mediump vec4，片元段平直插值              → 32 位
 *   VAR3：顶点段两个 mediump vec2（分量 0、2），片元段分量 0 是 mediump、分量 2 是
 *         highp                                              → 32 位
 *   VAR4：顶点段 highp vec4，片元段 mediump vec4             → 32 位（不是候选）
 *   VAR5：两段都是 mediump vec4，片元段 noperspective 插值   → 32 位（顶点段写出
 *         前乘以 w，16 位时会溢出，见 bifrost_compile.c 的 pan_vary16_gather_other）
 * 期望值由上表直接得出：候选 VAR0～VAR3 与 VAR5，片元段降低 VAR0。 */

static nir_variable *
vary16_var(nir_shader *s, nir_variable_mode mode, const struct glsl_type *type,
           unsigned slot, unsigned component, bool mediump,
           enum glsl_interp_mode interp, const char *name)
{
   nir_variable *var = nir_variable_create(s, mode, type, name);

   var->data.location = slot;
   var->data.location_frac = component;
   var->data.precision = mediump ? GLSL_PRECISION_MEDIUM : GLSL_PRECISION_HIGH;
   var->data.interpolation = interp;
   return var;
}

/* xfb 为真时按带流输出的顶点段建（只置 has_transform_feedback_varyings，候选
 * 函数只看这一项与 xfb_info）。返回 I/O 未降低的顶点段。 */
static nir_shader *
vary16_build_vs(bool xfb)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_VERTEX, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "vary16 vs");
   nir_shader *vs = b.shader;
   const struct glsl_type *vec4 = glsl_vec4_type();
   const struct glsl_type *vec2 = glsl_vector_type(GLSL_TYPE_FLOAT, 2);
   nir_def *v4 = nir_imm_vec4(&b, 0.25f, 0.5f, 0.75f, 1.0f);
   nir_def *v2 = nir_imm_vec2(&b, 0.125f, 0.375f);

   nir_store_var(&b,
                 vary16_var(vs, nir_var_shader_out, vec4, VARYING_SLOT_POS, 0,
                            false, INTERP_MODE_NONE, "pos"),
                 v4, 0xf);
   for (unsigned i = 0; i < 3; i++) {
      nir_store_var(&b,
                    vary16_var(vs, nir_var_shader_out, vec4,
                               VARYING_SLOT_VAR0 + i, 0, true, INTERP_MODE_NONE,
                               "m4"),
                    v4, 0xf);
   }
   nir_store_var(&b,
                 vary16_var(vs, nir_var_shader_out, vec2, VARYING_SLOT_VAR3, 0,
                            true, INTERP_MODE_NONE, "m2a"),
                 v2, 0x3);
   nir_store_var(&b,
                 vary16_var(vs, nir_var_shader_out, vec2, VARYING_SLOT_VAR3, 2,
                            true, INTERP_MODE_NONE, "m2b"),
                 v2, 0x3);
   nir_store_var(&b,
                 vary16_var(vs, nir_var_shader_out, vec4, VARYING_SLOT_VAR4, 0,
                            false, INTERP_MODE_NONE, "h4"),
                 v4, 0xf);
   nir_store_var(&b,
                 vary16_var(vs, nir_var_shader_out, vec4, VARYING_SLOT_VAR5, 0,
                            true, INTERP_MODE_NONE, "np4"),
                 v4, 0xf);

   vs->info.has_transform_feedback_varyings = xfb;
   return vs;
}

static nir_shader *
vary16_build_fs(void)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_FRAGMENT, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "vary16 fs");
   nir_shader *fs = b.shader;
   const struct glsl_type *vec4 = glsl_vec4_type();
   const struct glsl_type *vec2 = glsl_vector_type(GLSL_TYPE_FLOAT, 2);

   nir_def *c0 = nir_load_var(
      &b, vary16_var(fs, nir_var_shader_in, vec4, VARYING_SLOT_VAR0, 0, true,
                     INTERP_MODE_SMOOTH, "c0"));
   nir_def *uv = nir_load_var(
      &b, vary16_var(fs, nir_var_shader_in, vec4, VARYING_SLOT_VAR1, 0, true,
                     INTERP_MODE_SMOOTH, "uv"));
   nir_def *c2 = nir_load_var(
      &b, vary16_var(fs, nir_var_shader_in, vec4, VARYING_SLOT_VAR2, 0, true,
                     INTERP_MODE_FLAT, "c2"));
   nir_def *c3a = nir_load_var(
      &b, vary16_var(fs, nir_var_shader_in, vec2, VARYING_SLOT_VAR3, 0, true,
                     INTERP_MODE_SMOOTH, "c3a"));
   nir_def *c3b = nir_load_var(
      &b, vary16_var(fs, nir_var_shader_in, vec2, VARYING_SLOT_VAR3, 2, false,
                     INTERP_MODE_SMOOTH, "c3b"));
   nir_def *c4 = nir_load_var(
      &b, vary16_var(fs, nir_var_shader_in, vec4, VARYING_SLOT_VAR4, 0, true,
                     INTERP_MODE_SMOOTH, "c4"));
   nir_def *c5 = nir_load_var(
      &b, vary16_var(fs, nir_var_shader_in, vec4, VARYING_SLOT_VAR5, 0, true,
                     INTERP_MODE_NOPERSPECTIVE, "c5"));

   /* VAR1 的 x、y 直接当采样坐标（bi_fp32_varying_mask 认的形状）。 */
   nir_tex_instr *tex = nir_tex_instr_create(fs, 1);
   tex->op = nir_texop_tex;
   tex->sampler_dim = GLSL_SAMPLER_DIM_2D;
   tex->coord_components = 2;
   tex->dest_type = nir_type_float32;
   tex->src[0] = nir_tex_src_for_ssa(nir_tex_src_coord, nir_trim_vector(&b, uv, 2));
   nir_def_init(&tex->instr, &tex->def, 4, 32);
   nir_builder_instr_insert(&b, &tex->instr);

   nir_def *sum = nir_fadd(&b, nir_fadd(&b, c0, c2), nir_fadd(&b, c4, &tex->def));
   sum = nir_fadd(&b, sum, c5);
   sum = nir_fadd(&b, sum, nir_vec4(&b, nir_channel(&b, c3a, 0),
                                    nir_channel(&b, c3a, 1),
                                    nir_channel(&b, c3b, 0),
                                    nir_channel(&b, c3b, 1)));
   nir_store_var(&b,
                 vary16_var(fs, nir_var_shader_out, vec4, FRAG_RESULT_DATA0, 0,
                            false, INTERP_MODE_NONE, "out_c"),
                 sum, 0xf);
   return fs;
}

static void
vary16_lower_io(nir_shader *s)
{
   nir_assign_io_var_locations(s, nir_var_shader_in);
   nir_assign_io_var_locations(s, nir_var_shader_out);
   nir_lower_io(s, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);
}

/* 表里 location 为 slot 的一项的分量位宽；没有这一项时为 0。 */
static unsigned
vary16_bits(const struct pan_shader_varying *table, gl_varying_slot slot)
{
   for (unsigned i = 0; i < PAN_MAX_VARYINGS; i++) {
      if (table[i].format != PIPE_FORMAT_NONE && table[i].location == slot)
         return util_format_get_component_bits(table[i].format,
                                               UTIL_FORMAT_COLORSPACE_RGB, 0);
   }
   return 0;
}

/* 降成 16 位的读写不再带 medium_precision；没降的 mediump 读写保留它。 */
static bool
vary16_io_is_16_without_mediump(nir_shader *s, gl_varying_slot slot)
{
   bool found = false, ok = true;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            unsigned bits;

            if (intr->intrinsic == nir_intrinsic_store_output)
               bits = nir_src_bit_size(intr->src[0]);
            else if (intr->intrinsic == nir_intrinsic_load_interpolated_input ||
                     intr->intrinsic == nir_intrinsic_load_input)
               bits = intr->def.bit_size;
            else
               continue;
            if (nir_intrinsic_io_semantics(intr).location != slot)
               continue;
            found = true;
            ok &= bits == 16 && !nir_intrinsic_io_semantics(intr).medium_precision;
         }
      }
   }
   return found && ok;
}

static void
test_mediump_vary16(void)
{
   const uint64_t var = BITFIELD64_BIT(VARYING_SLOT_VAR0);
   const uint64_t want_candidates =
      BITFIELD64_RANGE(VARYING_SLOT_VAR0, 4) |
      BITFIELD64_BIT(VARYING_SLOT_VAR5); /* VAR0～VAR3 与 VAR5 */

   nir_shader *vs = vary16_build_vs(false);
   nir_shader *fs = vary16_build_fs();

   const uint64_t candidates = pan_nir_mediump_vary16_vs_candidates(vs);
   CHECK(candidates == want_candidates,
         "vary16: candidates 0x%" PRIx64 ", want 0x%" PRIx64, candidates,
         want_candidates);

   vary16_lower_io(fs);
   const uint64_t fs_mask = pan_nir_lower_mediump_vary16_fs(fs, candidates);
   CHECK(fs_mask == var,
         "vary16: the fragment stage lowers 0x%" PRIx64 ", want 0x%" PRIx64
         " (VAR0 only: VAR1 is a texture coordinate, VAR2 is flat, VAR3 has a "
         "highp read, VAR4 is not a candidate, VAR5 is noperspective)",
         fs_mask, var);
   nir_validate_shader(fs, "vary16: fragment stage after the lowering");
   CHECK(vary16_io_is_16_without_mediump(fs, VARYING_SLOT_VAR0),
         "vary16: the fragment reads of VAR0 are 16-bit without mediump");

   struct pan_shader_info fs_info = {0};
   pan_nir_collect_varyings(fs, &fs_info, PAN_MEDIUMP_VARY_32BIT);

   /* 顶点段按片元段表里的 16 位槽写（compile_shaders 的同一取法）。 */
   const uint64_t vs_mask = panvk_io16_slots_from_varyings(
                               fs_info.varyings.input, PAN_MAX_VARYINGS)
                               .slots &
                            candidates;
   CHECK(vs_mask == var,
         "vary16: the 16-bit slots of the fragment input table are 0x%" PRIx64
         ", want 0x%" PRIx64,
         vs_mask, var);

   vary16_lower_io(vs);
   CHECK(pan_nir_lower_mediump_vary16_vs(vs, vs_mask),
         "vary16: the vertex stage lowering reports progress");
   nir_validate_shader(vs, "vary16: vertex stage after the lowering");
   CHECK(vary16_io_is_16_without_mediump(vs, VARYING_SLOT_VAR0),
         "vary16: the vertex writes of VAR0 are 16-bit without mediump");

   struct pan_shader_info vs_info = {0};
   pan_nir_collect_varyings(vs, &vs_info, PAN_MEDIUMP_VARY_32BIT);

   /* 两段的每个一般槽位宽相同：VAR0 是 16 位，其余 32 位。 */
   for (unsigned s = VARYING_SLOT_VAR0; s <= VARYING_SLOT_VAR5; s++) {
      const unsigned want = s == VARYING_SLOT_VAR0 ? 16u : 32u;
      const unsigned vb = vary16_bits(vs_info.varyings.output, s);
      const unsigned fb = vary16_bits(fs_info.varyings.input, s);

      CHECK(vb == want && fb == want,
            "vary16: slot VAR%u vertex %u-bit fragment %u-bit, want %u-bit",
            s - VARYING_SLOT_VAR0, vb, fb, want);
   }

   /* 直通与多边形模式几何着色器按顶点段硬件变体的表取 16 位槽（绘制时的同一取
    * 法）：VAR0 在掩码里，rast 段按 16 位写的字节数等于片元段按表读的字节数。 */
   const struct panvk_io16_slots io16 =
      panvk_poly_buffer_io16_slots(vs_info.varyings.output);
   CHECK(io16.slots == var && io16.float_slots == var,
         "vary16: the internal geometry 16-bit mask is 0x%" PRIx64
         " float 0x%" PRIx64 ", want 0x%" PRIx64,
         io16.slots, io16.float_slots, var);
   const unsigned rast_bytes =
      4 * (nir_alu_type_get_type_size(
              panvk_io16_rast_src_type(VARYING_SLOT_VAR0, io16)) / 8);
   CHECK(rast_bytes == 8,
         "vary16: the rast writes %u bytes of VAR0, the fragment stage reads 8",
         rast_bytes);

   ralloc_free(vs);
   ralloc_free(fs);

   /* 带流输出的顶点段：没有候选，两段都保持 32 位。 */
   nir_shader *xfb_vs = vary16_build_vs(true);
   CHECK(pan_nir_mediump_vary16_vs_candidates(xfb_vs) == 0,
         "vary16: a vertex stage with transform feedback has no candidates");
   ralloc_free(xfb_vs);

   /* 没有候选时片元段不改：结果为 0，VAR0 的读仍带 mediump、仍是 32 位。 */
   nir_shader *fs0 = vary16_build_fs();
   vary16_lower_io(fs0);
   CHECK(pan_nir_lower_mediump_vary16_fs(fs0, 0) == 0 &&
            !vary16_io_is_16_without_mediump(fs0, VARYING_SLOT_VAR0),
         "vary16: without candidates the fragment stage is left unchanged");
   ralloc_free(fs0);
}

/* 开发板实测（vkgfx 的 io16poly 与 io16store，两架构读数相同）：诊断行
 * "16-bit slot mask 0x0 (float16 0x0) out of 1 varying outputs"，同时顶点变体的
 * NIR 里 VAR0 的 store_output 是 float16、编译后的 varying 程序是
 * STORE.i64.vary offset:16（四个 16 位分量，8 字节）。合起来那张表的形状是：
 * output_count 为 1（v9+ 只数一般 varying 的槽），下标 0 是位置
 * （R32G32B32A32_UINT，32 位），VAR0 的 R16G16B16A16_FLOAT 在下标 1，落在
 * output_count 之外。这里按开发板这张表原样传给 panvk_io16_slots_from_varyings，
 * count 与绘制时一致给整张表：VAR0 必须进掩码，位置不得进。按 [0, output_count)
 * 扫就是开发板的错法（掩码 0x0），这条用例在按 count 扫描时失败。 */
static void
test_io16_variant_table(void)
{
   struct pan_shader_info hw = {0};

   hw.varyings.output[0] = (struct pan_shader_varying){
      .location = VARYING_SLOT_POS,
      .format = PIPE_FORMAT_R32G32B32A32_UINT,
   };
   hw.varyings.output[1] = (struct pan_shader_varying){
      .location = VARYING_SLOT_VAR0,
      .format = PIPE_FORMAT_R16G16B16A16_FLOAT,
   };
   /* v10 的实值：诊断行的 "out of 1 varying outputs" */
   hw.varyings.output_count = 1;

   const struct panvk_io16_slots io16 = panvk_io16_slots_from_varyings(
      hw.varyings.output, PAN_MAX_VARYINGS);

   CHECK(panvk_io16_slot_is16(VARYING_SLOT_VAR0, io16) &&
            panvk_io16_slot_is_float(VARYING_SLOT_VAR0, io16),
         "io16 variant table: slot %u is not in the 16-bit mask 0x%" PRIx64
         " (float16 0x%" PRIx64 ") of the board's table shape",
         VARYING_SLOT_VAR0, io16.slots, io16.float_slots);
   CHECK(!panvk_io16_slot_is16(VARYING_SLOT_POS, io16),
         "io16 variant table: the position must not enter the 16-bit mask");

   /* 开发板的取法：按 [0, output_count) 扫，扫到的是位置那项，掩码 0x0——
    * 这一条记录的就是开发板实测的失败形态（诊断行 mask 0x0、count 1）。 */
   const struct panvk_io16_slots by_count = panvk_io16_slots_from_varyings(
      hw.varyings.output, hw.varyings.output_count);

   CHECK(by_count.slots == 0 && by_count.float_slots == 0,
         "io16 variant table: the count-scoped scan gives mask 0x%" PRIx64
         " (float16 0x%" PRIx64 "), want the board's empty mask",
         by_count.slots, by_count.float_slots);
}

/* 替身 push 常量：内部几何着色器朝向与剔除的读数在驱动里走推常量（编译进
 * FAU），harness 没有那一环，后端断言 push 常量的 base 必须是 0。替成 0：这些
 * 值只进剔除与朝向的分支，与 varying 写的位宽无关。 */
static bool
stub_push_const(nir_builder *b, nir_intrinsic_instr *intr, UNUSED void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_push_constant)
      return false;
   if (!nir_src_is_const(intr->src[0]))
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def_replace(&intr->def, nir_imm_zero(b, intr->def.num_components,
                                            intr->def.bit_size));
   return true;
}

static void
stub_push_consts_for_test(nir_shader *s)
{
   nir_shader_intrinsics_pass(s, stub_push_const, nir_metadata_control_flow,
                              NULL);
}

/* 顶点着色器硬件变体的编译，次序照 panvk_vX_shader.c 的顶点一支：I/O 降低之前
 * panvk_lower_nir 末尾的 nir_shader_gather_info（outputs_written 从输出变量收出，
 * 必须在变量还在时做），I/O 降低之后后处理（硬件变体做视口变换），输入降成取
 * 属性，替身 sysval（顶点号与实例号替成常量：硬件变体的这两个号由后端按索引
 * 缓冲取，harness 里不接索引缓冲），最后 pan_shader_compile。返回 NIR（调用方
 * 释放），info 带编译后的 varying 输出表。 */
static nir_shader *
io16_hw_variant_compile(const uint32_t *spv, unsigned words,
                        struct pan_shader_info *info)
{
   nir_shader *vs = io16_vs_varyings(spv, words, info);
   if (vs == NULL)
      return NULL;

   nir_shader *hw = nir_shader_clone(NULL, vs);
   ralloc_free(vs);

   panvk_nir_postprocess(hw, BOARD_GPU_ID, false);
   nir_shader_intrinsics_pass(hw, lower_vs_input_to_attribute,
                              nir_metadata_control_flow, NULL);
   nir_inline_sysval(hw, nir_intrinsic_load_vertex_id, 0);
   nir_inline_sysval(hw, nir_intrinsic_load_instance_id, 0);
   substitute_sysvals_for_test(hw);
   check_leftover_intrinsics(hw, false, "io16 hw variant");

   struct pan_compile_inputs inputs = {
      .gpu_id = BOARD_GPU_ID,
      .gpu_variant = 0,
   };
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;

   pan_shader_compile(hw, &inputs, &binary, info);
   util_dynarray_fini(&binary);

   return hw;
}

/* 绘制时的掩码整条链：真实顶点着色器变体按驱动次序编一遍，取编译后的 varying
 * 输出表（绘制时 panvk_poly_buffer_io16_slots 读的就是它），掩码交给两种内部几何着色器
 * 的键，走 panvk_nir_lower_gs，逐槽核对 rast 写该槽的位宽与编译后的 varying 表。
 * 用真实变体而不是手写表：手写表绕过了"绘制时掩码怎么算出来"这一环。
 *
 * 开发板实测（vkgfx 的 io16poly/io16store，两架构相同）：这张表 output_count 1、
 * 按 [0, output_count) 扫掩码得 0x0，内部几何着色器把 VAR0 按 32 位搬，读回
 * (255, 0, 0, 0)。掩码非空时 rast 段把 VAR0 写成四个 16 位分量（8 字节），读回
 * 应为 (255, 0, 128, 255)。 */
static void
test_io16_internal_gs_mask(void)
{
   struct pan_shader_info compiled;
   nir_shader *hw = io16_hw_variant_compile(io16_vs_f16vec4_spv,
                                            IO16_VS_F16VEC4_SPV_WORDS,
                                            &compiled);

   if (hw == NULL) {
      CHECK(false, "io16 gs mask: the vertex shader SPIR-V did not lower");
      return;
   }

   /* 开发板实值：诊断行的 "out of 1 varying outputs"；下标 0 是位置，
    * VAR0 的 16 位项在下标 1（开发板的 varying 程序 STORE.i64.vary offset:16）。
    * output_count 在 v9+ 只数一般 varying，不含下标 0 的位置项，所以下标 1 的
    * 表项在计数之外——这正是掩码按计数扫表时算成 0x0 的原因。 */
   CHECK(compiled.varyings.output_count == 1,
         "io16 gs mask: the compiled vertex variant counts %u general "
         "varying outputs, want 1",
         compiled.varyings.output_count);
   CHECK(compiled.varyings.output[0].location == VARYING_SLOT_POS,
         "io16 gs mask: table entry 0 is slot %u, want the position",
         (unsigned)compiled.varyings.output[0].location);
   CHECK(compiled.varyings.output[1].location == VARYING_SLOT_VAR0 &&
            compiled.varyings.output[1].format ==
               PIPE_FORMAT_R16G16B16A16_FLOAT,
         "io16 gs mask: table entry 1 is slot %u format %s, want slot %u as "
         "four 16-bit floats",
         (unsigned)compiled.varyings.output[1].location,
         util_format_name(compiled.varyings.output[1].format),
         VARYING_SLOT_VAR0);

   /* 与绘制时同一条调用：扫整张表，再去掉点大小（这个着色器不写点大小，去掉不起
    * 作用） */
   const struct panvk_io16_slots io16 =
      panvk_poly_buffer_io16_slots(compiled.varyings.output);

   CHECK(panvk_io16_slot_is16(VARYING_SLOT_VAR0, io16),
         "io16 gs mask: the compiled vertex variant table does not mark slot "
         "%u as 16-bit (mask 0x%" PRIx64 "); the internal geometry shaders "
         "then move it as 32 bits",
         VARYING_SLOT_VAR0, io16.slots);

   ralloc_free(hw);

   /* 对照组：输出全是 32 位的真实顶点着色器，掩码必须为空 */
   struct pan_shader_info ctrl_info;
   nir_shader *ctrl =
      io16_hw_variant_compile(sw_vs_spv, SW_VS_SPV_WORDS, &ctrl_info);

   if (ctrl != NULL) {
      const struct panvk_io16_slots ctrl_io16 = panvk_io16_slots_from_varyings(
         ctrl_info.varyings.output, PAN_MAX_VARYINGS);

      CHECK(ctrl_io16.slots == 0 && ctrl_io16.float_slots == 0,
            "io16 gs mask: the 32-bit vertex variant produced mask 0x%" PRIx64
            " (float16 0x%" PRIx64 "), want empty",
            ctrl_io16.slots, ctrl_io16.float_slots);

      ralloc_free(ctrl);
   }

   const uint64_t outputs = BITFIELD64_BIT(VARYING_SLOT_POS) |
                            BITFIELD64_BIT(VARYING_SLOT_VAR0);
   const uint16_t xfb_stride[MAX_XFB_BUFFERS] = {0};
   struct panvk_passthrough_gs_key pass_key;
   struct panvk_polygon_mode_gs_key poly_key;

   panvk_passthrough_gs_key_init(&pass_key, MESA_PRIM_TRIANGLES, outputs, io16,
                                 0, 0, NULL, xfb_stride);
   panvk_polygon_mode_gs_key_init(&poly_key, MESA_PRIM_TRIANGLES, outputs,
                                  io16, 0, 0, false);

   /* 开发板实测：开发板该次绘制掩码算成 0x0，两种键的哈希是 0xcf48e479（多边形
    * 模式）与 0xed9ecf4c（直通）。用同一组图元、输出位、距离个数按空掩码填键，
    * 哈希必须逐位对上：键字段有一处与开发板不同，哈希就不是这两个值。直通的键
    * 里 xfb_stride 由 8 位改成了 16 位（A4.1），没有流输出时键的字节数仍含这一
    * 项、多了 4 字节，哈希随之从开发板记录的 0x61b3be61 变成 0xed9ecf4c；多边形
    * 模式键在 xfb_stride 之前结束，字节数与哈希不变。正确的掩码是 {VAR0}，哈希随
    * 之不同——设备级缓存按新键生成新的着色器，rast 段才会收窄。 */
   const struct panvk_io16_slots board_mask = {0, 0};
   struct panvk_passthrough_gs_key pass_board;
   struct panvk_polygon_mode_gs_key poly_board;

   panvk_passthrough_gs_key_init(&pass_board, MESA_PRIM_TRIANGLES, outputs,
                                 board_mask, 0, 0, NULL, xfb_stride);
   panvk_polygon_mode_gs_key_init(&poly_board, MESA_PRIM_TRIANGLES, outputs,
                                  board_mask, 0, 0, false);

   CHECK(panvk_polygon_mode_gs_key_hash(&poly_board) == 0xcf48e479u,
         "io16 gs mask: polygon mode key hash 0x%08x with the board's empty "
         "mask, want 0xcf48e479",
         panvk_polygon_mode_gs_key_hash(&poly_board));
   CHECK(panvk_passthrough_gs_key_hash(&pass_board) == 0xed9ecf4cu,
         "io16 gs mask: passthrough key hash 0x%08x with the board's empty "
         "mask, want 0xed9ecf4c",
         panvk_passthrough_gs_key_hash(&pass_board));
   CHECK(panvk_polygon_mode_gs_key_hash(&poly_key) != 0xcf48e479u &&
            panvk_passthrough_gs_key_hash(&pass_key) != 0xed9ecf4cu,
         "io16 gs mask: the fixed mask must give different keys than the "
         "board's empty-mask ones");

   for (unsigned i = 0; i < 2; i++) {
      const bool polygon = i == 1;
      const char *name = polygon ? "io16 gs mask poly" : "io16 gs mask pass";

      nir_builder b = nir_builder_init_simple_shader(
         MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
         "%s", name);

      if (polygon) {
         static const struct panvk_polygon_mode_gs_layout layout = {
            .sysval_base = 0x1000,
            .cull_mode_offset = 0x10,
            .front_ccw_offset = 0x14,
            .viewport_addr_offset = 0x18,
            .viewport_count_offset = 0x20,
            .viewport_scale_offset = 0x28,
            .viewport_entry_stride = 32,
         };

         panvk_nir_polygon_mode_gs(&b, &poly_key, &layout);
      } else {
         panvk_nir_passthrough_gs(&b, &pass_key);
      }

      struct panvk_gs_nir segs;
      const bool lowered = panvk_nir_lower_gs(b.shader, &segs);

      CHECK(lowered && segs.rast != NULL, "%s: lowering failed", name);
      if (!lowered || segs.rast == NULL) {
         ralloc_free(segs.count);
         ralloc_free(segs.rast);
         ralloc_free(segs.pre);
         ralloc_free(b.shader);
         continue;
      }

      nir_intrinsic_instr *st = find_output_store(segs.rast, VARYING_SLOT_VAR0);

      CHECK(st != NULL && nir_src_bit_size(st->src[0]) == 16 &&
               nir_src_num_components(st->src[0]) == 4 &&
               nir_intrinsic_src_type(st) == nir_type_float16,
            "%s: the rast writes slot %u as %u x %u bits (type 0x%x), want 4 x "
            "16 bits float16: the 16-bit mask did not reach the rast output "
            "fixup",
            name, VARYING_SLOT_VAR0,
            st ? nir_src_num_components(st->src[0]) : 0,
            st ? nir_src_bit_size(st->src[0]) : 0,
            st ? (unsigned)nir_intrinsic_src_type(st) : 0);

      /* 编译后的 rast varying 表也必须是 16 位：驱动按它排 varying 槽。表的下标
       * 含位置，v9+ 的计数不含，按位置扫整张表找。 */
      /* 驱动编 rast 段的次序（panvk_vX_shader.c 的几何一支）：poly 新建的 rast 先
       * pan_preprocess_nir，panvk_compile_nir 再 panvk_nir_postprocess（内部含
       * pan_postprocess_nir 的常量除法降低，rast 里的 udiv/umod 在这里降掉），
       * 替身 sysval 与 push 常量（驱动在 panvk_compile_nir 里换成 FAU，harness
       * 没有那一环），pan_shader_compile。 */
      pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
      panvk_nir_postprocess(segs.rast, BOARD_GPU_ID, false);
      substitute_sysvals_for_test(segs.rast);
      stub_push_consts_for_test(segs.rast);

      struct pan_compile_inputs inputs = {
         .gpu_id = BOARD_GPU_ID,
         .gpu_variant = 0,
      };
      struct util_dynarray rast_binary = UTIL_DYNARRAY_INIT;
      struct pan_shader_info rast_info;

      pan_shader_compile(segs.rast, &inputs, &rast_binary, &rast_info);
      util_dynarray_fini(&rast_binary);

      const struct pan_shader_varying *var = NULL;

      for (unsigned v = 0; v < PAN_MAX_VARYINGS; v++) {
         if (rast_info.varyings.output[v].location == VARYING_SLOT_VAR0 &&
             rast_info.varyings.output[v].format != PIPE_FORMAT_NONE)
            var = &rast_info.varyings.output[v];
      }

      CHECK(var != NULL && util_format_get_blocksize(var->format) == 8,
            "%s: the compiled rast table records slot %u as %s, want four "
            "16-bit components (8 bytes)",
            name, VARYING_SLOT_VAR0,
            var != NULL ? util_format_name(var->format) : "nothing");

      ralloc_free(segs.count);
      ralloc_free(segs.rast);
      ralloc_free(segs.pre);
      ralloc_free(b.shader);
   }
}

/* 开发板 vkf2-rep/c5 与 c1 的顶点着色器：写 gl_Position、gl_PointSize 与一个一般
 * varying；sidefx 为真时再写一次存储缓冲（c1 的 imageStore 在驱动里同样记成写内存）。
 * 按驱动次序编成硬件变体，返回编译后的 varying 输出表。 */
static nir_shader *
point_size_vs_compile(bool sidefx, struct pan_shader_info *info)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_VERTEX, pan_get_nir_shader_compiler_options(GPU_ARCH),
      sidefx ? "psiz sidefx vs" : "psiz vs");
   nir_shader *vs = b.shader;

   nir_variable *pos = nir_variable_create(vs, nir_var_shader_out,
                                           glsl_vec4_type(), "gl_Position");
   pos->data.location = VARYING_SLOT_POS;

   nir_variable *psiz = nir_variable_create(vs, nir_var_shader_out,
                                            glsl_float_type(), "gl_PointSize");
   psiz->data.location = VARYING_SLOT_PSIZ;

   nir_variable *col = nir_variable_create(vs, nir_var_shader_out,
                                           glsl_vec4_type(), "out_color");
   col->data.location = VARYING_SLOT_VAR0;

   nir_store_var(&b, pos, nir_imm_vec4(&b, 0.0f, 0.0f, 0.0f, 1.0f), 0xf);
   nir_store_var(&b, psiz, nir_imm_float(&b, 1.0f), 0x1);
   nir_store_var(&b, col, nir_imm_vec4(&b, 1.0f, 0.0f, 0.0f, 1.0f), 0xf);

   if (sidefx) {
      b.cursor = nir_before_block(nir_start_block(nir_shader_get_entrypoint(vs)));
      nir_store_global(&b, nir_imm_int(&b, 1), nir_imm_int64(&b, 0x1000),
                       .write_mask = 0x1);
   }

   nir_lower_io_vars_to_temporaries(vs, nir_shader_get_entrypoint(vs),
                                    nir_var_shader_out);
   nir_lower_system_values(vs);
   pan_preprocess_nir(vs, BOARD_GPU_ID);
   nir_shader_gather_info(vs, nir_shader_get_entrypoint(vs));
   nir_assign_io_var_locations(vs, nir_var_shader_out);
   nir_lower_io(vs, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);

   memset(info, 0, sizeof(*info));

   nir_shader *hw = nir_shader_clone(NULL, vs);
   ralloc_free(vs);

   panvk_nir_postprocess(hw, BOARD_GPU_ID, false);
   substitute_sysvals_for_test(hw);

   struct pan_compile_inputs inputs = {
      .gpu_id = BOARD_GPU_ID,
      .gpu_variant = 0,
   };
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;

   pan_shader_compile(hw, &inputs, &binary, info);
   util_dynarray_fini(&binary);
   return hw;
}

/* 内部几何着色器的一个键：生成、拆段、核对 rast 把点大小按 32 位写，再按驱动的
 * 次序编 rast 段。掩码里含点大小时这一步会中止：rast 先把它收窄成 16 位，后端
 * nir_lower_point_size 用 32 位常量夹取，触发 nir_builder 的位宽断言。 */
static void
compile_point_size_rast(const struct panvk_passthrough_gs_key *pass_key,
                        const struct panvk_polygon_mode_gs_key *poly_key,
                        const char *name)
{
   static const struct panvk_polygon_mode_gs_layout layout = {
      .sysval_base = 0x1000,
      .cull_mode_offset = 0x10,
      .front_ccw_offset = 0x14,
      .viewport_addr_offset = 0x18,
      .viewport_count_offset = 0x20,
      .viewport_scale_offset = 0x28,
      .viewport_entry_stride = 32,
   };

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "%s", name);

   if (pass_key != NULL)
      panvk_nir_passthrough_gs(&b, pass_key);
   else
      panvk_nir_polygon_mode_gs(&b, poly_key, &layout);

   struct panvk_gs_nir segs;
   const bool lowered = panvk_nir_lower_gs(b.shader, &segs);

   CHECK(lowered && segs.rast != NULL, "%s: lowering failed", name);

   if (lowered && segs.rast != NULL) {
      nir_intrinsic_instr *st = find_output_store(segs.rast, VARYING_SLOT_PSIZ);

      CHECK(st != NULL && nir_src_bit_size(st->src[0]) == 32,
            "%s: the rast writes the point size as %u bits, want 32",
            name, st != NULL ? nir_src_bit_size(st->src[0]) : 0);

      pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
      panvk_nir_postprocess(segs.rast, BOARD_GPU_ID, false);
      substitute_sysvals_for_test(segs.rast);
      stub_push_consts_for_test(segs.rast);

      struct pan_compile_inputs inputs = {
         .gpu_id = BOARD_GPU_ID,
         .gpu_variant = 0,
      };
      struct util_dynarray rast_binary = UTIL_DYNARRAY_INIT;
      struct pan_shader_info rast_info;

      pan_shader_compile(segs.rast, &inputs, &rast_binary, &rast_info);
      util_dynarray_fini(&rast_binary);
   }

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(b.shader);
}

/* 写 gl_PointSize 的顶点着色器走三条模拟路径：没有几何着色器的邻接拓扑（开发板
 * vkf2-rep/c5）、写内存的顶点着色器（c1）、没有几何着色器的流输出。三条都绑内部
 * 直通几何着色器，都按顶点着色器硬件变体的 varying 输出表算 16 位槽掩码；多边形
 * 模式那条用同一个掩码。硬件变体的表把点大小记成 16 位（后端把点大小收窄成 f16），
 * 软件变体写进顶点输出缓冲的却是 32 位浮点，所以键里要去掉这一位
 * （panvk_poly_buffer_io16_slots）。不去掉时 rast 段先把点大小收窄成 16 位，后端
 * 随后的 nir_lower_point_size 用 32 位常量夹取，触发 nir_builder 的位宽断言（开发
 * 板实测：这些用例以 0xC0000409 中止）。
 *
 * 流输出那一条的顶点着色器与邻接那条相同：流输出声明只进直通几何着色器的键，不进
 * 掩码，所以这里只按带流输出的键编一遍。
 */
static void
test_point_size_mask(void)
{
   static const struct {
      const char *what;
      bool sidefx;
      bool xfb;
      enum mesa_prim prim;
   } cases[] = {
      {"psiz adjacency", false, false, MESA_PRIM_TRIANGLES_ADJACENCY},
      {"psiz sidefx", true, false, MESA_PRIM_TRIANGLES},
      {"psiz xfb", false, true, MESA_PRIM_TRIANGLES},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const char *what = cases[i].what;
      struct pan_shader_info info;
      nir_shader *hw = point_size_vs_compile(cases[i].sidefx, &info);

      /* 硬件变体的表把点大小记成 16 位；位置与一般 varying 记成 32 位。 */
      const struct pan_shader_varying *psiz_var = NULL;

      for (unsigned v = 0; v < PAN_MAX_VARYINGS; v++) {
         if (info.varyings.output[v].location == VARYING_SLOT_PSIZ &&
             info.varyings.output[v].format != PIPE_FORMAT_NONE)
            psiz_var = &info.varyings.output[v];
      }

      CHECK(psiz_var != NULL && psiz_var->format == PIPE_FORMAT_R16_FLOAT,
            "%s: the compiled vertex table records the point size as %s", what,
            psiz_var != NULL ? util_format_name(psiz_var->format) : "nothing");

      /* 绘制时的取法：扫整张表，再按 panvk_poly_buffer_io16_slots 去掉点大小。 */
      const struct panvk_io16_slots from_hw =
         panvk_io16_slots_from_varyings(info.varyings.output, PAN_MAX_VARYINGS);
      const struct panvk_io16_slots io16 =
         panvk_poly_buffer_io16_slots(info.varyings.output);

      CHECK(panvk_io16_slot_is16(VARYING_SLOT_PSIZ, from_hw),
            "%s: the varying table does not mark the point size as 16-bit "
            "(mask 0x%" PRIx64 ")", what, from_hw.slots);

      /* 回退之前的取法：按 [0, output_count) 扫表。这张表的 output_count 只数一般
       * varying（VAR0），位置与点大小都在计数之外，掩码为空——所以回退之前这三类
       * 用例不中止。扫描范围改成整张表之后点大小才进掩码。 */
      const struct panvk_io16_slots by_count = panvk_io16_slots_from_varyings(
         info.varyings.output, info.varyings.output_count);

      CHECK(by_count.slots == 0 && by_count.float_slots == 0,
            "%s: the count-scoped scan gives mask 0x%" PRIx64
            " (float16 0x%" PRIx64 "), want empty", what, by_count.slots,
            by_count.float_slots);
      CHECK(!panvk_io16_slot_is16(VARYING_SLOT_PSIZ, io16),
            "%s: the point size is still a 16-bit slot (mask 0x%" PRIx64 ")",
            what, io16.slots);
      CHECK(!panvk_io16_slot_is16(VARYING_SLOT_POS, io16) &&
               !panvk_io16_slot_is16(VARYING_SLOT_VAR0, io16),
            "%s: a 32-bit output entered the slot mask 0x%" PRIx64, what,
            io16.slots);

      const uint64_t outputs = BITFIELD64_BIT(VARYING_SLOT_POS) |
                               BITFIELD64_BIT(VARYING_SLOT_PSIZ) |
                               BITFIELD64_BIT(VARYING_SLOT_VAR0);
      /* 键与流输出信息都按"最多一个流输出项"留空间：MSVC 不支持边长数组。 */
      union {
         struct panvk_passthrough_gs_key key;
         uint8_t bytes[sizeof(struct panvk_passthrough_gs_key) +
                       sizeof(nir_xfb_output_info)];
      } pass_key_mem;
      union {
         nir_xfb_info info;
         uint8_t bytes[sizeof(nir_xfb_info) + sizeof(nir_xfb_output_info)];
      } xfb_mem = {0};
      uint16_t xfb_stride[MAX_XFB_BUFFERS] = {0};
      struct panvk_polygon_mode_gs_key poly_key;

      if (cases[i].xfb) {
         nir_xfb_info *xfb_info = &xfb_mem.info;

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

         for (unsigned s = 0; s < MAX_XFB_BUFFERS; s++)
            xfb_stride[s] = (uint16_t)(xfb_info->buffers[s].stride / 4);
      }

      panvk_passthrough_gs_key_init(
         &pass_key_mem.key, cases[i].prim, outputs, io16, 0, 0,
         cases[i].xfb ? &xfb_mem.info : NULL, xfb_stride);
      panvk_polygon_mode_gs_key_init(&poly_key, MESA_PRIM_TRIANGLES, outputs,
                                     io16, 0, 0, false);

      compile_point_size_rast(&pass_key_mem.key, NULL, what);
      compile_point_size_rast(NULL, &poly_key, what);

      ralloc_free(hw);
   }
}

/* An application GS that writes gl_PointSize while emitting a non-points
 * primitive must not keep PSIZ in rast.  Otherwise the backend emits a PSIZ
 * store for a rasterizer that uses the basic position FIFO, where the store
 * lands in the next vertex's position slot.  Points output still needs PSIZ,
 * and internal GSs use PSIZ as an ordinary passthrough output.  When XFB
 * captures PSIZ, the rast XFB store must still read the real PSIZ value.
 */
static nir_shader *
build_gs_rast_psiz(enum mesa_prim output_prim, bool internal, bool xfb_psiz)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_GEOMETRY, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "gs rast psiz");
   nir_shader *s = b.shader;

   /* Application shaders come from SPIR-V and are not marked internal. */
   s->info.internal = internal;
   s->info.gs.input_primitive = MESA_PRIM_TRIANGLES;
   s->info.gs.output_primitive = output_prim;
   s->info.gs.vertices_in = 3;
   s->info.gs.vertices_out = 3;
   s->info.gs.invocations = 1;
   s->info.gs.active_stream_mask = 1;

   nir_variable *pos = nir_create_variable_with_location(
      s, nir_var_shader_out, VARYING_SLOT_POS, glsl_vec4_type());
   nir_variable *psiz = nir_create_variable_with_location(
      s, nir_var_shader_out, VARYING_SLOT_PSIZ, glsl_float_type());
   nir_variable *col = nir_create_variable_with_location(
      s, nir_var_shader_out, VARYING_SLOT_VAR0, glsl_vec4_type());
   col->data.interpolation = INTERP_MODE_FLAT;

   nir_store_var(&b, pos, nir_imm_vec4(&b, 0.0f, 0.0f, 0.0f, 1.0f), 0xf);
   nir_store_var(&b, psiz, nir_imm_float(&b, 1.0f), 0x1);
   nir_store_var(&b, col, nir_imm_vec4(&b, 1.0f, 0.0f, 0.0f, 1.0f), 0xf);
   nir_emit_vertex(&b, 0);
   nir_end_primitive(&b, 0);

   if (xfb_psiz) {
      nir_xfb_info *xfb = ralloc_size(s, nir_xfb_info_size(2));
      memset(xfb, 0, nir_xfb_info_size(2));
      xfb->buffers_written = 1;
      xfb->streams_written = 1;
      xfb->buffers[0].stride = 20;
      xfb->buffers[0].varying_count = 2;
      xfb->buffer_to_stream[0] = 0;
      xfb->output_count = 2;
      xfb->outputs[0] = (nir_xfb_output_info){
         .buffer = 0,
         .offset = 0,
         .location = VARYING_SLOT_POS,
         .component_mask = 0xf,
      };
      xfb->outputs[1] = (nir_xfb_output_info){
         .buffer = 0,
         .offset = 16,
         .location = VARYING_SLOT_PSIZ,
         .component_mask = 0x1,
      };
      s->xfb_info = xfb;
      s->info.has_transform_feedback_varyings = true;
   }

   pan_preprocess_nir(s, BOARD_GPU_ID);
   return s;
}

struct psiz_def_probe {
   bool reads_selected;
   bool reads_undef;
   unsigned budget;
};

static bool
probe_psiz_src(nir_src *src, void *data);

static void
probe_psiz_def(nir_def *def, struct psiz_def_probe *probe)
{
   if (def == NULL || probe->budget == 0)
      return;
   probe->budget--;

   nir_instr *instr = nir_def_instr(def);
   if (instr->type == nir_instr_type_undef) {
      probe->reads_undef = true;
      return;
   }

   if (instr->type == nir_instr_type_intrinsic) {
      nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
      if (intr->intrinsic == nir_intrinsic_load_deref) {
         nir_deref_instr *deref = nir_src_as_deref(intr->src[0]);
         if (deref != NULL && deref->var != NULL &&
             deref->var->name != NULL &&
             strstr(deref->var->name, "PSIZ-selected") != NULL)
            probe->reads_selected = true;
      }
   }

   (void)nir_foreach_src(instr, probe_psiz_src, probe);
}

static bool
probe_psiz_src(nir_src *src, void *data)
{
   probe_psiz_def(src->ssa, data);
   return true;
}

/* Count the XFB store_globals whose value comes from the selected PSIZ
 * variable, and report whether any global store source reaches an undef. */
static unsigned
count_xfb_psiz_stores(nir_shader *s, bool *any_undef)
{
   unsigned n = 0;
   *any_undef = false;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic ||
                nir_instr_as_intrinsic(instr)->intrinsic !=
                   nir_intrinsic_store_global)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            struct psiz_def_probe probe = {.budget = 256};
            probe_psiz_def(intr->src[0].ssa, &probe);
            if (probe.reads_selected)
               n++;
            if (probe.reads_undef)
               *any_undef = true;
         }
      }
   }

   return n;
}

static void
test_gs_rast_point_size(void)
{
   static const struct {
      const char *name;
      enum mesa_prim prim;
      bool internal;
      bool xfb_psiz;
      bool want_psiz;
   } cases[] = {
      {"gs rast strip psiz", MESA_PRIM_TRIANGLE_STRIP, false, false, false},
      {"gs rast points psiz", MESA_PRIM_POINTS, false, false, true},
      {"gs rast strip xfb psiz", MESA_PRIM_TRIANGLE_STRIP, false, true, false},
      {"gs rast internal strip psiz", MESA_PRIM_TRIANGLE_STRIP, true, false,
       true},
      {"gs rast internal points psiz", MESA_PRIM_POINTS, true, false, true},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const char *name = cases[i].name;
      nir_shader *gs =
         build_gs_rast_psiz(cases[i].prim, cases[i].internal, cases[i].xfb_psiz);
      struct panvk_gs_nir segs;

      memset(&segs, 0, sizeof(segs));
      bool lowered = panvk_nir_lower_gs(gs, &segs);
      CHECK(lowered && segs.rast != NULL, "%s: panvk_nir_lower_gs failed",
            name);
      if (!lowered || segs.rast == NULL) {
         free_segs(&segs);
         ralloc_free(gs);
         continue;
      }

      const bool has_psiz =
         (segs.rast->info.outputs_written &
          BITFIELD64_BIT(VARYING_SLOT_PSIZ)) != 0;
      CHECK(has_psiz == cases[i].want_psiz,
            "%s: rast outputs_written 0x%" PRIx64 " %s PSIZ, want %s", name,
            segs.rast->info.outputs_written,
            has_psiz ? "has" : "lacks",
            cases[i].want_psiz ? "PSIZ" : "no PSIZ");
      CHECK((find_output_store(segs.rast, VARYING_SLOT_PSIZ) != NULL) ==
               cases[i].want_psiz,
            "%s: rast PSIZ store should be %s", name,
            cases[i].want_psiz ? "present" : "stripped");
      check_rast_outputs(segs.rast);

      if (cases[i].xfb_psiz) {
         bool any_undef = false;
         const unsigned n = count_xfb_psiz_stores(segs.rast, &any_undef);
         const unsigned want_n =
            (unsigned)mesa_vertices_per_prim(cases[i].prim);
         CHECK(n == want_n && !any_undef,
               "%s: %u XFB global stores read PSIZ-selected%s, want %u and no "
               "undef source",
               name, n, any_undef ? " (with undef)" : "", want_n);
      }

      free_segs(&segs);
      ralloc_free(gs);
   }

   printf("gs rast point size: ok\n");
   fflush(stdout);
}

static void
test_io16(void)
{
   test_io16_route();
   test_io16_vs();
   test_io16_fs_layout();
   test_mediump_vary16();

   /* 绘制时的掩码来路：开发板实表形状与真实变体编译后的表 → 两种内部几何着色器 */
   test_io16_variant_table();
   test_io16_internal_gs_mask();
   test_point_size_mask();

   run_io16_gs_case(io16_gs_f16_spv, IO16_GS_F16_SPV_WORDS, "io16 gs f16",
                    nir_type_float16, 4);
   run_io16_gs_case(io16_gs_i16vec4_spv, IO16_GS_I16VEC4_SPV_WORDS,
                    "io16 gs i16vec4", nir_type_uint16, 4);
   test_io16_tess();

   /* 16 位槽掩码：CTS 的三种向量与标量形状各算一遍。 */
   const struct panvk_io16_slots f16vec4 = {
      .slots = BITFIELD64_BIT(VARYING_SLOT_VAR0),
      .float_slots = BITFIELD64_BIT(VARYING_SLOT_VAR0),
   };

   test_io16_slots(io16_vs_f16vec4_spv, IO16_VS_F16VEC4_SPV_WORDS,
                   "io16 vs f16vec4", VARYING_SLOT_VAR0,
                   PIPE_FORMAT_R16G16B16A16_FLOAT, f16vec4);

   /* 16 位整数输出在顶点阶段的表里也记成浮点格式（pan_nir_collect_varyings.c 的
    * auto32 判断只分 32 位与 16 位），后端写 varying 时 16 位一律用 F16 格式，
    * 所以掩码的浮点与整数两类是同一组槽（见 panvk_io16.h）。 */
   const struct panvk_io16_slots i16vec2 = {
      .slots = BITFIELD64_BIT(VARYING_SLOT_VAR1),
      .float_slots = BITFIELD64_BIT(VARYING_SLOT_VAR1),
   };

   test_io16_slots(io16_vs_i16vec2_spv, IO16_VS_I16VEC2_SPV_WORDS,
                   "io16 vs i16vec2", VARYING_SLOT_VAR1,
                   PIPE_FORMAT_R16G16_FLOAT, i16vec2);

   const struct panvk_io16_slots f16 = {
      .slots = BITFIELD64_BIT(VARYING_SLOT_VAR2),
      .float_slots = BITFIELD64_BIT(VARYING_SLOT_VAR2),
   };

   test_io16_slots(io16_vs_f16_spv, IO16_VS_F16_SPV_WORDS, "io16 vs f16",
                   VARYING_SLOT_VAR2, PIPE_FORMAT_R16_FLOAT, f16);
}

/* 读 gl_ViewIndex 的最小程序：输出的第三个分量是 0.15 × gl_ViewIndex。算式与一致性
 * 测试 dEQP-VK.renderpasses.dynamic_rendering.*.random.* 的片元着色器相同
 * （fsColor.z = 0.15f * gl_ViewIndex）。片元阶段写颜色附件 0，其余阶段写一个一般
 * varying。 */
static nir_shader *
build_view_index_reader(mesa_shader_stage stage)
{
   nir_builder b = nir_builder_init_simple_shader(
      stage, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "panvk view index reader");
   nir_shader *nir = b.shader;

   nir_variable *out = nir_variable_create(nir, nir_var_shader_out,
                                           glsl_vec4_type(), "out_color");
   out->data.location =
      stage == MESA_SHADER_FRAGMENT ? (int)FRAG_RESULT_DATA0
                                    : (int)VARYING_SLOT_VAR0;

   nir_def *blue =
      nir_fmul_imm(&b, nir_i2f32(&b, nir_load_view_index(&b)), 0.15);
   nir_def *zero = nir_imm_float(&b, 0.0f);

   nir_store_var(&b, out, nir_vec4(&b, zero, zero, blue, nir_imm_float(&b, 1.0f)),
                 0xf);
   return nir;
}

/* 片元着色器按驱动的次序降到后处理之后，在驱动调 panvk_nir_lower_view_index 的位置
 * （后处理之后、sysval 降低之前）调它，再按 v10 编出二进制。返回降低后剩下的
 * load_view_index 条数。 */
static unsigned
view_index_fs_compile_for_test(uint32_t view_mask, bool *progress)
{
   nir_shader *fs = build_view_index_reader(MESA_SHADER_FRAGMENT);

   nir_lower_io_vars_to_temporaries(fs, nir_shader_get_entrypoint(fs),
                                    nir_var_shader_out);
   pan_preprocess_nir(fs, BOARD_GPU_ID);

   nir_assign_io_var_locations(fs, nir_var_shader_out);
   nir_lower_io(fs, nir_var_shader_out, glsl_type_size, 0);
   pan_nir_lower_fs_outputs(fs, false);
   pan_postprocess_nir(fs, BOARD_GPU_ID);

   *progress = panvk_nir_lower_view_index(fs, view_mask);

   const unsigned left = count_intrinsic(fs, nir_intrinsic_load_view_index);
   char where[64];

   snprintf(where, sizeof(where), "view index: fragment, view_mask 0x%x",
            view_mask);
   nir_validate_shader(fs, where);
   compile_v10_postprocessed(fs, false, false, where);

   ralloc_free(fs);
   return left;
}

/* 非多视图渲染里 gl_ViewIndex 是 0。
 *
 * 开发板实测：dEQP-VK.renderpasses.dynamic_rendering.*.random.seed*_geometry*_multiview
 * 100 条蓝色分量差 0.14902、0.301961、0.45098（0.15 的 1、2、3 倍）：非多视图的分层
 * 渲染里（viewMask 0，几何着色器写 gl_Layer）片元着色器的 gl_ViewIndex 读到了层号。
 * 同一批用例的多视图渲染 viewMask 是 0xb。这里按这两个取值各降一次：0 的该次
 * 一条 load_view_index 都不剩，0xb 的该次原样保留（后端在多视图渲染里取层号，
 * 层号等于视图号）。 */
static void
test_view_index_non_multiview(void)
{
   bool progress = false;
   unsigned left = view_index_fs_compile_for_test(0, &progress);

   CHECK(progress,
         "view index: view_mask 0 must rewrite the fragment shader");
   CHECK(left == 0,
         "view index: view_mask 0 left %u load_view_index in the fragment "
         "shader, want 0",
         left);

   left = view_index_fs_compile_for_test(0xb, &progress);

   CHECK(!progress,
         "view index: view_mask 0xb must not rewrite the fragment shader");
   CHECK(left == 1,
         "view index: view_mask 0xb left %u load_view_index in the fragment "
         "shader, want 1",
         left);

   /* 其余图形阶段同一条规则：没有管线能在这些阶段里把视图号留给后端按层号取 */
   static const mesa_shader_stage stages[] = {
      MESA_SHADER_VERTEX,
      MESA_SHADER_TESS_CTRL,
      MESA_SHADER_TESS_EVAL,
      MESA_SHADER_GEOMETRY,
   };

   for (unsigned i = 0; i < ARRAY_SIZE(stages); i++) {
      nir_shader *zero = build_view_index_reader(stages[i]);
      nir_shader *multi = build_view_index_reader(stages[i]);

      CHECK(panvk_nir_lower_view_index(zero, 0) &&
               count_intrinsic(zero, nir_intrinsic_load_view_index) == 0,
            "view index: view_mask 0 must remove load_view_index in stage %u",
            (unsigned)stages[i]);
      CHECK(!panvk_nir_lower_view_index(multi, 0xb) &&
               count_intrinsic(multi, nir_intrinsic_load_view_index) == 1,
            "view index: view_mask 0xb must keep load_view_index in stage %u",
            (unsigned)stages[i]);

      nir_validate_shader(zero, "view index: after lowering with view_mask 0");

      ralloc_free(zero);
      ralloc_free(multi);
   }
}

/* 用例 8～11：rast 按图元展开（poly_gs_debug 的 barycentric 与 per_vertex_slots）。

   * 展开后 rast 的绘制形状写进 poly_gs_info 的 rast_expand_vertices 与
   * rast_expand_prims：无索引、拓扑取 u_decomposed_prim(mode) 的列表、每实例
   * 至多 rast_expand_prims 个图元、每图元 rast_expand_vertices 个顶点。核对：
   *   8. 两项缺省时形状不变：不展开、rast 不读索引缓冲、不写新槽。
   *   9. 动态三角形带：每图元 3 个顶点；按 v % 3 选单位向量，奇数图元的角次序按
   *      i, i+2, i+1（三处索引由外层一个按奇偶的 bcsel 换）。
   *   10. 静态线带：每图元 2 个顶点，角 1 写 (0,1,0)，第 3 个角取角 1 的值
   *      （两处副本值来自同一个 def）。
   *   11. 点：每图元 1 个顶点，三份副本取同一个顶点（一般值处的 bcsel 两个臂相同）。
   */

static nir_shader *
poly_lower_with_debug(nir_shader *gs, const struct poly_gs_debug *debug,
                      struct poly_gs_info *info)
{
   nir_shader *count = NULL, *rast = NULL, *pre = NULL;

   nir_shader_gather_xfb_info(gs);
   nir_lower_system_values(gs);
   pan_preprocess_nir(gs, BOARD_GPU_ID);
   pan_nir_lower_texture_early(gs, BOARD_GPU_ID);
   panvk_nir_lower_gs_io(gs);

   if (!poly_nir_lower_gs(gs, &count, &rast, &pre, info, debug))
      return NULL;

   ralloc_free(count);
   ralloc_free(pre);
   return rast;
}

/* 一段程序里某个 ALU 操作的条数；match_const 为真时只数有一个常量操作数且等于
 * want 的那些。 */
static unsigned
count_alu_op(nir_shader *s, nir_op op, bool match_const, int want)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_alu)
               continue;

            nir_alu_instr *alu = nir_instr_as_alu(instr);
            if (alu->op != op)
               continue;

            if (match_const) {
               bool matched = false;

               for (unsigned i = 0; i < nir_op_infos[op].num_inputs; i++) {
                  const nir_src *src = &alu->src[i].src;

                  if (nir_src_is_const(*src) &&
                      nir_src_as_uint(*src) == (unsigned)want)
                     matched = true;
               }

               if (!matched)
                  continue;
            }

            n++;
         }
      }
   }

   return n;
}

/* 一段程序里写到某个 varying 槽的 store_output 条数。 */
static unsigned
count_store_output(nir_shader *s, unsigned slot)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_output)
               continue;

            if (nir_intrinsic_io_semantics(intr).location == slot)
               n++;
         }
      }
   }

   return n;
}

/* 两个操作数相同的 bcsel 条数：按顶点读的副本取同一个顶点时会出现这种写法。 */
static unsigned
count_bcsel_same_arms(nir_shader *s)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_alu)
               continue;

            nir_alu_instr *alu = nir_instr_as_alu(instr);
            if (alu->op != nir_op_bcsel)
               continue;

            if (alu->src[1].src.ssa == alu->src[2].src.ssa)
               n++;
         }
      }
   }

   return n;
}

/* rast 里 store_output 用到的最大槽号；没有写时返回 0。 */
static unsigned
max_store_slot(nir_shader *s)
{
   unsigned max = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_output)
               continue;

            const unsigned loc = nir_intrinsic_io_semantics(intr).location;
            max = MAX2(max, loc);
         }
      }
   }

   return max;
}

/* 槽表：重心坐标两个槽（透视 VAR31、线性 VAR30）与按顶点槽 VAR0 的两个副本，
 * 与 panvk_bary_assign_slots 从 VAR31 往下取的结果相同。 */
static void
bary_slots_for(struct poly_bary_slots *slots, bool barycentric,
               bool per_vertex_var0)
{
   for (unsigned i = 0; i < NUM_TOTAL_VARYING_SLOTS; i++) {
      slots->copy1[i] = -1;
      slots->copy2[i] = -1;
   }

   slots->bary_persp = barycentric ? VARYING_SLOT_VAR31 : -1;
   slots->bary_linear = barycentric ? VARYING_SLOT_VAR30 : -1;

   if (per_vertex_var0) {
      const int upper = barycentric ? VARYING_SLOT_VAR31 - 2 : VARYING_SLOT_VAR31;

      slots->copy1[VARYING_SLOT_VAR0] = upper;
      slots->copy2[VARYING_SLOT_VAR0] = upper - 1;
   }
}

/* 用例 8：两项缺省时形状不变，rast 不读索引缓冲、不写新槽。 */
static void
test_gs_expand_off(void)
{
   static const struct {
      const uint32_t *spv;
      unsigned words;
      const char *name;
      enum poly_gs_shape shape;
   } cases[] = {
      {gs_dynamic_spv, GS_DYNAMIC_SPV_WORDS, "expand off dynamics",
       POLY_GS_SHAPE_DYNAMIC_INDEXED},
      {gs_multistream_spv, GS_MULTISTREAM_SPV_WORDS, "expand off multistream",
       POLY_GS_SHAPE_STATIC_INDEXED},
      {gs_static_lines_spv, GS_STATIC_LINES_SPV_WORDS, "expand off lines",
       POLY_GS_SHAPE_STATIC_PER_INSTANCE},
      {gs_static_points_spv, GS_STATIC_POINTS_SPV_WORDS, "expand off points",
       POLY_GS_SHAPE_STATIC_PER_INSTANCE},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      nir_shader *gs = spirv_to_nir_for_test(cases[i].spv, cases[i].words,
                                            MESA_SHADER_GEOMETRY);
      if (gs == NULL)
         continue;

      const struct poly_gs_debug off = {0};
      struct poly_gs_info info;
      nir_shader *rast = poly_lower_with_debug(gs, &off, &info);

      CHECK(rast != NULL, "%s: poly_nir_lower_gs failed", cases[i].name);

      if (rast != NULL) {
         CHECK(info.shape == cases[i].shape, "%s: shape %u, want %u",
               cases[i].name, info.shape, cases[i].shape);
         CHECK(info.rast_expand_vertices == 0 && info.rast_expand_prims == 0,
               "%s: expansion %u vertices and %u primitives with the options "
               "off, want 0 and 0",
               cases[i].name, info.rast_expand_vertices,
               info.rast_expand_prims);
         CHECK(count_intrinsics(rast, nir_intrinsic_load_global) == 0,
               "%s: rast reads %u index words with the options off, want none",
               cases[i].name,
               count_intrinsics(rast, nir_intrinsic_load_global));
         CHECK(max_store_slot(rast) < VARYING_SLOT_VAR28,
               "%s: rast writes slot %u with the options off, want no slot above "
               "VAR27",
               cases[i].name, max_store_slot(rast));
      }

      ralloc_free(rast);
      ralloc_free(gs);
   }

   printf("expand off: ok\n");
   fflush(stdout);
}

/* 用例 9：动态三角形带按图元展开。 */
static void
test_gs_expand_strip(void)
{
   nir_shader *gs = spirv_to_nir_for_test(gs_dynamic_spv, GS_DYNAMIC_SPV_WORDS,
                                         MESA_SHADER_GEOMETRY);
   CHECK(gs != NULL, "expand strip: spirv_to_nir failed");
   if (gs == NULL)
      return;

   struct poly_bary_slots slots;
   bary_slots_for(&slots, true, false);

   struct poly_gs_debug debug = {
      .barycentric = true,
      .bary_slots = &slots,
   };

   struct poly_gs_info info;
   nir_shader *rast = poly_lower_with_debug(gs, &debug, &info);

   CHECK(rast != NULL, "expand strip: poly_nir_lower_gs failed");

   if (rast != NULL) {
      nir_validate_shader(rast, "expand strip: after lowering");

      CHECK(info.rast_expand_vertices == 3,
            "expand strip: %u vertices per primitive, want 3 (a triangle)",
            info.rast_expand_vertices);
      CHECK(info.rast_expand_prims > 0 &&
               info.rast_expand_prims + 2 == info.max_indices,
            "expand strip: %u primitives per instance with %u index entries, want "
            "max_indices - 2",
            info.rast_expand_prims, info.max_indices);

      /* 图元号与角号：按 3 除、模 3。 */
      CHECK(count_alu_op(rast, nir_op_udiv, true, 3) == 1 &&
               count_alu_op(rast, nir_op_umod, true, 3) == 1,
            "expand strip: %u div and %u mod by 3, want 1 of each (primitive and "
            "corner number)",
            count_alu_op(rast, nir_op_udiv, true, 3),
            count_alu_op(rast, nir_op_umod, true, 3));

      /* 三个角的索引值都在索引缓冲里取（另有一条读几何参数缓冲的地址）。 */
      CHECK(count_intrinsics(rast, nir_intrinsic_load_global) >= 3,
            "expand strip: rast reads %u index words, want at least 3 (one per "
            "corner)",
            count_intrinsics(rast, nir_intrinsic_load_global));

      /* 奇数图元的角次序按 i、i+2、i+1：两个索引值按奇偶互换，另有按角号的选取。 */
      CHECK(count_alu_op(rast, nir_op_bcsel, false, 0) >= 2,
            "expand strip: %u bcsel, want at least the parity pick and the corner "
            "pick",
            count_alu_op(rast, nir_op_bcsel, false, 0));

      /* 三个角的单位向量各一条 vec3 常数。 */
      CHECK(count_alu_op(rast, nir_op_vec3, false, 0) >= 3,
            "expand strip: %u vec3, want the three unit vectors",
            count_alu_op(rast, nir_op_vec3, false, 0));

      CHECK(count_store_output(rast, VARYING_SLOT_VAR31) == 1 &&
               count_store_output(rast, VARYING_SLOT_VAR30) == 1,
            "expand strip: the perspective and linear slots are written %u and %u "
            "times, want 1 each",
            count_store_output(rast, VARYING_SLOT_VAR31),
            count_store_output(rast, VARYING_SLOT_VAR30));

      dump_nir(rast, "expand strip rast");
      pan_nir_fixup_rast_outputs(rast, NULL);
      pan_preprocess_nir(rast, BOARD_GPU_ID);
      substitute_sysvals_for_test(rast);
      compile_v10(rast, false, false, "expand strip");
   }

   ralloc_free(rast);
   ralloc_free(gs);

   printf("expand strip: ok\n");
   fflush(stdout);
}

/* 用例 10：静态线带按图元展开，按顶点读的槽写两份副本。 */
static void
test_gs_expand_lines(void)
{
   nir_shader *gs = spirv_to_nir_for_test(gs_static_lines_spv,
                                         GS_STATIC_LINES_SPV_WORDS,
                                         MESA_SHADER_GEOMETRY);
   CHECK(gs != NULL, "expand lines: spirv_to_nir failed");
   if (gs == NULL)
      return;

   struct poly_bary_slots slots;
   bary_slots_for(&slots, true, true);

   struct poly_gs_debug debug = {
      .barycentric = true,
      .per_vertex_slots = BITFIELD64_BIT(VARYING_SLOT_VAR0),
      .bary_slots = &slots,
   };

   struct poly_gs_info info;
   nir_shader *rast = poly_lower_with_debug(gs, &debug, &info);

   CHECK(rast != NULL, "expand lines: poly_nir_lower_gs failed");

   if (rast != NULL) {
      CHECK(info.shape == POLY_GS_SHAPE_STATIC_PER_INSTANCE,
            "expand lines: shape %u, want the static list %u", info.shape,
            POLY_GS_SHAPE_STATIC_PER_INSTANCE);
      CHECK(info.rast_expand_vertices == 2,
            "expand lines: %u vertices per primitive, want 2 (a line)",
            info.rast_expand_vertices);
      CHECK(info.rast_expand_prims + 1 == info.max_indices,
            "expand lines: %u primitives per instance with %u index entries, want "
            "max_indices - 1",
            info.rast_expand_prims, info.max_indices);

      /* 静态条带不读索引缓冲。 */
      CHECK(count_intrinsics(rast, nir_intrinsic_load_global) == 0,
            "expand lines: rast reads %u index words, want none for a static strip",
            count_intrinsics(rast, nir_intrinsic_load_global));

      /* 三个角的单位向量是 (1,0,0)、(0,1,0)、(0,0,1)，线的第 2 个角是 (0,1,0)。 */
      CHECK(count_alu_op(rast, nir_op_vec3, false, 0) >= 3,
            "expand lines: %u vec3, want the three unit vectors",
            count_alu_op(rast, nir_op_vec3, false, 0));

      CHECK(count_store_output(rast, slots.bary_persp) == 1 &&
               count_store_output(rast, slots.bary_linear) == 1,
            "expand lines: the barycentric slots are written %u and %u times, want "
            "1 each",
            count_store_output(rast, slots.bary_persp),
            count_store_output(rast, slots.bary_linear));

      /* VAR0 的两份副本。 */
      CHECK(count_store_output(rast, (unsigned)slots.copy1[VARYING_SLOT_VAR0]) == 1 &&
               count_store_output(rast, (unsigned)slots.copy2[VARYING_SLOT_VAR0]) == 1,
            "expand lines: the copies of VAR0 are written %u and %u times, want 1 "
            "each",
            count_store_output(rast, (unsigned)slots.copy1[VARYING_SLOT_VAR0]),
            count_store_output(rast, (unsigned)slots.copy2[VARYING_SLOT_VAR0]));

      pan_nir_fixup_rast_outputs(rast, NULL);
      pan_preprocess_nir(rast, BOARD_GPU_ID);
      substitute_sysvals_for_test(rast);
      compile_v10(rast, false, false, "expand lines");
   }

   ralloc_free(rast);
   ralloc_free(gs);

   printf("expand lines: ok\n");
   fflush(stdout);
}

/* 用例 11：点按图元展开，三份副本取同一个顶点。 */
static void
test_gs_expand_points(void)
{
   nir_shader *gs = spirv_to_nir_for_test(gs_static_points_spv,
                                         GS_STATIC_POINTS_SPV_WORDS,
                                         MESA_SHADER_GEOMETRY);
   CHECK(gs != NULL, "expand points: spirv_to_nir failed");
   if (gs == NULL)
      return;

   struct poly_bary_slots slots;
   bary_slots_for(&slots, false, true);

   struct poly_gs_debug debug = {
      .per_vertex_slots = BITFIELD64_BIT(VARYING_SLOT_VAR0),
      .bary_slots = &slots,
   };

   struct poly_gs_info info;
   nir_shader *rast = poly_lower_with_debug(gs, &debug, &info);

   CHECK(rast != NULL, "expand points: poly_nir_lower_gs failed");

   if (rast != NULL) {
      CHECK(info.rast_expand_vertices == 1,
            "expand points: %u vertices per primitive, want 1 (a point)",
            info.rast_expand_vertices);
      CHECK(info.rast_expand_prims == info.max_indices,
            "expand points: %u primitives per instance with %u index entries, want "
            "one per entry",
            info.rast_expand_prims, info.max_indices);

      CHECK(count_store_output(rast, (unsigned)slots.copy1[VARYING_SLOT_VAR0]) == 1 &&
               count_store_output(rast, (unsigned)slots.copy2[VARYING_SLOT_VAR0]) == 1,
            "expand points: the copies of VAR0 are written %u and %u times, want 1 "
            "each",
            count_store_output(rast, (unsigned)slots.copy1[VARYING_SLOT_VAR0]),
            count_store_output(rast, (unsigned)slots.copy2[VARYING_SLOT_VAR0]));

      /* 三个角是同一个顶点：角值处的 bcsel 两个臂是同一个 def。 */
      CHECK(count_bcsel_same_arms(rast) >= 1,
            "expand points: %u bcsels pick the same vertex in both arms, want the "
            "corner pick of a point",
            count_bcsel_same_arms(rast));

      pan_nir_fixup_rast_outputs(rast, NULL);
      pan_preprocess_nir(rast, BOARD_GPU_ID);
      substitute_sysvals_for_test(rast);
      compile_v10(rast, false, false, "expand points");
   }

   ralloc_free(rast);
   ralloc_free(gs);

   /* 静态点、单条带形状（POLY_GS_SHAPE_STATIC_PER_PRIM）：每次调用 4 个点，
    * 展开成 4 个图元。 */
   gs = spirv_to_nir_for_test(gs_invocations_spv, GS_INVOCATIONS_SPV_WORDS,
                              MESA_SHADER_GEOMETRY);
   CHECK(gs != NULL, "expand static points: spirv_to_nir failed");
   if (gs == NULL)
      return;

   bary_slots_for(&slots, false, true);

   rast = poly_lower_with_debug(gs, &debug, &info);
   CHECK(rast != NULL, "expand static points: poly_nir_lower_gs failed");

   if (rast != NULL) {
      CHECK(info.shape == POLY_GS_SHAPE_STATIC_PER_PRIM,
            "expand static points: shape %u, want the static strip %u", info.shape,
            POLY_GS_SHAPE_STATIC_PER_PRIM);
      CHECK(info.rast_expand_vertices == 1 && info.rast_expand_prims == 4,
            "expand static points: %u vertices and %u primitives per instance, "
            "want 1 and 4",
            info.rast_expand_vertices, info.rast_expand_prims);
      CHECK(count_intrinsics(rast, nir_intrinsic_load_global) == 0,
            "expand static points: rast reads %u index words, want none for a "
            "static strip",
            count_intrinsics(rast, nir_intrinsic_load_global));
      CHECK(count_store_output(rast, (unsigned)slots.copy1[VARYING_SLOT_VAR0]) == 1 &&
               count_store_output(rast, (unsigned)slots.copy2[VARYING_SLOT_VAR0]) == 1,
            "expand static points: the copies of VAR0 are written %u and %u times, "
            "want 1 each",
            count_store_output(rast, (unsigned)slots.copy1[VARYING_SLOT_VAR0]),
            count_store_output(rast, (unsigned)slots.copy2[VARYING_SLOT_VAR0]));
   }

   ralloc_free(rast);
   ralloc_free(gs);

   printf("expand points: ok\n");
   fflush(stdout);
}

/* 用例 12：rast 按图元展开时流输出写的去重 —— 每个角是不是它那个输出顶点在
 * 条带/列表里的第一次出现。三角形带 6 个顶点（4 个图元）里每个顶点恰好被一个角
 * 标中一次，含顶点 4、5；无索引列表的每个角都写；线带与点同。 */
static void
test_rast_corner_first(void)
{
   /* 三角形带 L=6、4 个图元：顶点 0..5 各写一次。 */
   {
      unsigned writes = 0, seen[6] = {0};

      for (unsigned p = 0; p < 4; p++) {
         for (unsigned k = 0; k < 3; k++) {
            if (!poly_rast_corner_is_first(3, false, p, k))
               continue;

            seen[p + poly_rast_corner_offset(3, false, p, k)]++;
            writes++;
         }
      }

      CHECK(writes == 6,
            "corner first: a 6-vertex triangle strip marks %u corners, want 6 "
            "(one per vertex)",
            writes);

      for (unsigned v = 0; v < 6; v++)
         CHECK(seen[v] == 1,
               "corner first: vertex %u is marked %u times in a 6-vertex triangle "
               "strip, want 1",
               v, seen[v]);
   }

   /* 无索引列表：4 个三角图元、12 个顶点，全部角都写。 */
   {
      unsigned writes = 0, seen[12] = {0};

      for (unsigned p = 0; p < 4; p++) {
         for (unsigned k = 0; k < 3; k++) {
            CHECK(poly_rast_corner_is_first(3, true, p, k),
                  "corner first: list primitive %u corner %u is not marked", p, k);

            seen[p * 3 + poly_rast_corner_offset(3, true, p, k)]++;
            writes++;
         }
      }

      CHECK(writes == 12, "corner first: a 4-triangle list marks %u corners, want "
                          "12",
            writes);

      for (unsigned v = 0; v < 12; v++)
         CHECK(seen[v] == 1,
               "corner first: list vertex %u is marked %u times, want 1", v,
               seen[v]);
   }

   /* 线带 L=5、4 个图元：顶点 0..4 各一次；第 3 个角与第 2 个角同一个顶点，不写。 */
   {
      unsigned writes = 0, seen[5] = {0};

      for (unsigned p = 0; p < 4; p++) {
         for (unsigned k = 0; k < 3; k++) {
            if (!poly_rast_corner_is_first(2, false, p, k))
               continue;

            seen[p + poly_rast_corner_offset(2, false, p, k)]++;
            writes++;
         }
      }

      CHECK(writes == 5, "corner first: a 5-vertex line strip marks %u corners, "
                         "want 5",
            writes);

      for (unsigned v = 0; v < 5; v++)
         CHECK(seen[v] == 1,
               "corner first: line strip vertex %u is marked %u times, want 1", v,
               seen[v]);
   }

   /* 点：6 个图元、6 个顶点，每个图元只写第一个角。 */
   {
      unsigned writes = 0;

      for (unsigned p = 0; p < 6; p++) {
         for (unsigned k = 0; k < 3; k++)
            writes += poly_rast_corner_is_first(1, false, p, k);
      }

      CHECK(writes == 6, "corner first: 6 points mark %u corners, want 6", writes);
   }

   printf("expand corner first: ok\n");
   fflush(stdout);
}

/* 用例 13：展开与流输出同时打开：rast 仍写流输出，去重条件按"第一次出现"（首图元的
 * 角与之后新引入的角），不是"位置 ≤ 图元数减一"。 */
static void
test_gs_expand_xfb(void)
{
   nir_shader *gs = spirv_to_nir_for_test(gs_xfb_dynamic_spv,
                                         GS_XFB_DYNAMIC_SPV_WORDS,
                                         MESA_SHADER_GEOMETRY);
   CHECK(gs != NULL, "expand xfb: spirv_to_nir failed");
   if (gs == NULL)
      return;

   struct poly_bary_slots slots;
   bary_slots_for(&slots, true, false);

   struct poly_gs_debug debug = {
      .barycentric = true,
      .bary_slots = &slots,
   };

   struct poly_gs_info info;
   nir_shader *rast = poly_lower_with_debug(gs, &debug, &info);

   CHECK(rast != NULL, "expand xfb: poly_nir_lower_gs failed");

   if (rast != NULL) {
      CHECK(info.xfb, "expand xfb: the geometry shader has no transform feedback "
                      "info");
      CHECK(info.rast_expand_vertices == 3,
            "expand xfb: %u vertices per primitive, want 3", info.rast_expand_vertices);

      /* 流输出写还在（store_global），条带图元共用的顶点只由一个角写。 */
      CHECK(count_intrinsics(rast, nir_intrinsic_store_global) > 0,
            "expand xfb: rast has no transform feedback store_global");

      /* 去重条件是新写法：首图元（j == 0）与偏移 n-1 的角或在一起。 */
      CHECK(count_alu_op(rast, nir_op_ior, false, 0) >= 1,
            "expand xfb: no ior in the rast, want the first-appearance condition");
      CHECK(count_alu_op(rast, nir_op_ieq, true, 0) >= 1,
            "expand xfb: no == 0 compare in the rast, want the first-primitive test");

      nir_validate_shader(rast, "expand xfb: after lowering");

      pan_nir_fixup_rast_outputs(rast, NULL);
      pan_preprocess_nir(rast, BOARD_GPU_ID);
      substitute_sysvals_for_test(rast);
      compile_v10(rast, false, false, "expand xfb");
   }

   ralloc_free(rast);
   ralloc_free(gs);

   printf("expand xfb: ok\n");
   fflush(stdout);
}

int
main(void)
{
   /* SPIR-V 的降低要用 glsl 类型表，进程里用之前先引用一次（驱动在建设备时做） */
   glsl_type_singleton_init_or_ref();

   test_software_vs();
   fflush(stdout);
   test_sw_vs_position_board();
   fflush(stdout);
   test_sw_vs_instance_attribs();
   fflush(stdout);
   test_geometry_shader();
   fflush(stdout);
   test_gs_expand_off();
   test_gs_expand_strip();
   test_gs_expand_lines();
   test_gs_expand_points();
   test_rast_corner_first();
   test_gs_expand_xfb();

   test_stat_query_address();
   fflush(stdout);
   test_fs_stats();
   fflush(stdout);
   test_empty_compute_shader();
   fflush(stdout);
   test_poly_dynamic_values();
   fflush(stdout);
   test_ro_to_rw();
   fflush(stdout);
   test_tess_info_merge();
   fflush(stdout);
   test_tess_merge_nir_info();
   fflush(stdout);
   test_tess_variants_needed();
   fflush(stdout);
   test_tess_control_shader();
   fflush(stdout);
   test_tess_levels();
   fflush(stdout);
   test_tess_patch_vertices_dynamic();
   fflush(stdout);
   test_tess_eval_shader();
   fflush(stdout);
   test_tes_primid_sw();
   fflush(stdout);
   test_tes_primid_hw();
   fflush(stdout);
   test_gs_primid();
   fflush(stdout);
   test_tess_clip_cull_distance();
   fflush(stdout);
   test_tes_domain_spacings();
   fflush(stdout);
   test_tes_point_mode_no_outputs();
   fflush(stdout);
   test_tess_control_neighbors();

   test_tess_control_barrier();
   fflush(stdout);
   test_wg_z_ignored_sw_vs();
   fflush(stdout);
   test_sw_vs_instance_chunks();
   fflush(stdout);
   test_wg_z_ignored_tcs();
   fflush(stdout);
   test_wg_z_ignored_gs();
   fflush(stdout);
   test_wg_fold_restores_instances();
   fflush(stdout);
   test_tess_control_patch_constants();
   fflush(stdout);
   test_tess_eval_patch_constants();
   fflush(stdout);
   test_tes_execution_modes();
   fflush(stdout);
   test_tess_serialize();
   fflush(stdout);
   test_io16();
   test_gs_rast_point_size();
   fflush(stdout);
   test_view_index_non_multiview();
   fflush(stdout);

   glsl_type_singleton_decref();

   printf("RESULT %s (%d failure(s))\n", failures ? "fail" : "pass", failures);
   return failures ? 1 : 0;
}
