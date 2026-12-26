/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * gl_ViewIndex 与几何扩展（expand）及 xfb 的离线编译单测用例。
 */
// 文档：VK-RAST-FILL

#include "panvk_nir_lower_poly_test.h"

#include "poly_shaders/gs_dynamic_spv.h"
#include "poly_shaders/gs_invocations_spv.h"
#include "poly_shaders/gs_multistream_spv.h"
#include "poly_shaders/gs_static_lines_spv.h"
#include "poly_shaders/gs_static_points_spv.h"
#include "poly_shaders/gs_xfb_dynamic_spv.h"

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
void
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
void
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
void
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
void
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
void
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
void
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
void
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

