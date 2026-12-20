/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 重心坐标与按顶点读的输入的槽分配（panvk_bary_assign_slots）与片元段降低
 * （panvk_bary_declare_inputs、panvk_nir_lower_fs_bary）的主机单测。
 *
 * 降低的用例用 NIR builder 造片元着色器：BaryCoordKHR / BaryCoordNoPerspKHR 在
 * nir_lower_system_values 里降成 load_barycentric_coord_*（插值方式平滑 / 线性），
 * PerVertexKHR 的输入在 nir_lower_io 里降成 load_input_vertex（顶点号为 src[0]）。
 * 调用次序照驱动：声明输入（nir_assign_io_var_locations 之前）、分配位置、nir_lower_io、
 * 本遍的降低，最后核对落到 varying 读的形态：重心坐标槽是插值读、按顶点槽是平直读
 * （load_input）。
 */
// 文档：VK-CMD-GFX

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "compiler/glsl_types.h"
#include "compiler/nir/nir_builder.h"
#include "panfrost/compiler/pan_compiler.h"

#include "panvk_nir_lower_fs_bary.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

static int failures;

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

static unsigned
count_op(nir_shader *s, nir_intrinsic_op op)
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

static nir_variable *
find_input(nir_shader *s, unsigned loc)
{
   nir_foreach_variable_with_modes(var, s, nir_var_shader_in) {
      if (var->data.location == (int)loc)
         return var;
   }

   return NULL;
}

/* 某个 intrinsic 条数为 0 的核对，与读它的段名一起写进日志。 */
static void
check_no_op(nir_shader *s, nir_intrinsic_op op, const char *what)
{
   const unsigned n = count_op(s, op);

   CHECK(n == 0, "%s: %u %s left, want none", what, n,
         nir_intrinsic_infos[op].name);
}

/* 取第一个插值读的位置与插值方式。找到时返回真。 */
static bool
find_interpolated(nir_shader *s, unsigned location, nir_intrinsic_op *bary_op,
                  unsigned *interp_mode)
{
   bool found = false;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_load_interpolated_input)
               continue;

            if (nir_intrinsic_io_semantics(intr).location != location)
               continue;

            nir_intrinsic_instr *bary = nir_src_as_intrinsic(intr->src[0]);
            if (bary == NULL)
               continue;

            *bary_op = bary->intrinsic;
            *interp_mode = nir_intrinsic_interp_mode(bary);
            found = true;
         }
      }
   }

   return found;
}

/* 一份片元着色器：按驱动的次序分配驱动位置并降 I/O。 */
static void
assign_io(nir_shader *fs)
{
   nir_assign_io_var_locations(fs, nir_var_shader_in);
}

static void
lower_io(nir_shader *fs)
{
   nir_lower_io(fs, nir_var_shader_in, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);
   nir_shader_gather_info(fs, nir_shader_get_entrypoint(fs));
}

/* 用例 1～3：槽分配。 */
static void
test_assign(void)
{
   struct poly_bary_slots slots;
   unsigned missing = 0;

   /* 1：前一阶段写 VAR0..VAR3、片元段读 VAR0..VAR3，要重心坐标与 VAR1 的副本。 */
   const uint64_t first4 = BITFIELD64_RANGE(VARYING_SLOT_VAR0, 4);
   const uint64_t slot1 = BITFIELD64_BIT(VARYING_SLOT_VAR1);

   CHECK(panvk_bary_assign_slots(first4, first4, slot1, true, &slots, &missing),
         "assign 1: failed with %u missing", missing);
   CHECK(slots.bary_persp == VARYING_SLOT_VAR31,
         "assign 1: perspective slot %d, want %d", slots.bary_persp,
         VARYING_SLOT_VAR31);
   CHECK(slots.bary_linear == VARYING_SLOT_VAR30,
         "assign 1: linear slot %d, want %d (the linear copy comes first)",
         slots.bary_linear, VARYING_SLOT_VAR30);
   CHECK(slots.copy1[VARYING_SLOT_VAR1] == VARYING_SLOT_VAR29 &&
            slots.copy2[VARYING_SLOT_VAR1] == VARYING_SLOT_VAR28,
         "assign 1: VAR1 copies %d and %d, want %d and %d",
         slots.copy1[VARYING_SLOT_VAR1], slots.copy2[VARYING_SLOT_VAR1],
         VARYING_SLOT_VAR29, VARYING_SLOT_VAR28);

   /* 2：前一阶段写满 VAR0..VAR31，一个槽也分配不出。 */
   const uint64_t all_vars = BITFIELD64_RANGE(VARYING_SLOT_VAR0, 32);

   missing = 0;
   CHECK(!panvk_bary_assign_slots(all_vars, all_vars, slot1, true, &slots,
                                  &missing),
         "assign 2: succeeded without a free slot");
   CHECK(missing == 4, "assign 2: missing %u slots, want 4 (two barycentric and "
                       "two copies of VAR1)",
         missing);

   /* 3：两项都为缺省：不分配，返回成功，表里全是 -1。 */
   memset(&slots, 0, sizeof(slots));
   missing = 0;

   CHECK(panvk_bary_assign_slots(0, 0, 0, false, &slots, &missing),
         "assign 3: failed with %u missing", missing);
   CHECK(slots.bary_persp == -1 && slots.bary_linear == -1,
         "assign 3: barycentric slots %d and %d, want -1 and -1",
         slots.bary_persp, slots.bary_linear);
   CHECK(slots.copy1[0] == -1 && slots.copy2[0] == -1,
         "assign 3: copies of slot 0 are %d and %d, want -1 and -1",
         slots.copy1[0], slots.copy2[0]);

   printf("assign: ok\n");
   fflush(stdout);
}

/* 用例 4：读 BaryCoordKHR 的像素中心值。 */
static void
test_lower_persp(void)
{
   struct poly_bary_slots slots;
   unsigned missing = 0;

   CHECK(panvk_bary_assign_slots(0, 0, 0, true, &slots, &missing),
         "persp: assign failed with %u missing", missing);

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_FRAGMENT, pan_get_nir_shader_compiler_options(PAN_ARCH),
      "bary persp");

   nir_def *coord = nir_load_barycentric_coord_pixel(
      &b, 32, .interp_mode = INTERP_MODE_SMOOTH);
   nir_store_output(&b, coord, nir_imm_int(&b, 0),
                    .io_semantics.location = VARYING_SLOT_COL0,
                    .write_mask = 0x7);

   nir_shader *fs = b.shader;

   CHECK(count_op(fs, nir_intrinsic_load_barycentric_coord_pixel) == 1,
         "persp: %u coordinate loads before lowering, want 1",
         count_op(fs, nir_intrinsic_load_barycentric_coord_pixel));

   panvk_bary_declare_inputs(fs, &slots);
   assign_io(fs);

   CHECK(find_input(fs, slots.bary_persp) != NULL,
         "persp: no input at the perspective slot %d", slots.bary_persp);

   lower_io(fs);

   CHECK(panvk_nir_lower_fs_bary(fs, &slots),
         "persp: the lowering did not run");

   check_no_op(fs, nir_intrinsic_load_barycentric_coord_pixel, "persp");
   check_no_op(fs, nir_intrinsic_load_barycentric_coord_centroid, "persp");
   check_no_op(fs, nir_intrinsic_load_barycentric_coord_sample, "persp");
   check_no_op(fs, nir_intrinsic_load_barycentric_coord_at_sample, "persp");
   check_no_op(fs, nir_intrinsic_load_barycentric_coord_at_offset, "persp");

   nir_validate_shader(fs, "bary lowering: after nir_lower_io");

   nir_intrinsic_op bary_op = nir_intrinsic_load_barycentric_pixel;
   unsigned mode = INTERP_MODE_NONE;

   CHECK(find_interpolated(fs, slots.bary_persp, &bary_op, &mode),
         "persp: no interpolated read at the perspective slot %d",
         slots.bary_persp);
   CHECK(bary_op == nir_intrinsic_load_barycentric_pixel &&
            mode == INTERP_MODE_SMOOTH,
         "persp: read %s with interpolation mode %u, want a smooth pixel-center "
         "read",
         nir_intrinsic_infos[bary_op].name, mode);

   ralloc_free(fs);
   printf("lower persp: ok\n");
   fflush(stdout);
}

/* 用例 5：读 BaryCoordNoPerspKHR 的质心、按采样与按偏移值。 */
static void
test_lower_linear(void)
{
   struct poly_bary_slots slots;
   unsigned missing = 0;
   static const unsigned cases = 3;

   CHECK(panvk_bary_assign_slots(0, 0, 0, true, &slots, &missing),
         "linear: assign failed with %u missing", missing);

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_FRAGMENT, pan_get_nir_shader_compiler_options(PAN_ARCH),
      "bary linear");

   nir_def *centroid = nir_load_barycentric_coord_centroid(
      &b, 32, .interp_mode = INTERP_MODE_NOPERSPECTIVE);

   nir_def *sample = nir_load_barycentric_coord_sample(
      &b, 32, .interp_mode = INTERP_MODE_NOPERSPECTIVE);

   nir_def *offset =
      nir_vec2(&b, nir_imm_float(&b, 0.25f), nir_imm_float(&b, -0.25f));
   nir_def *at_offset = nir_load_barycentric_coord_at_offset(
      &b, 32, offset, .interp_mode = INTERP_MODE_NOPERSPECTIVE);

   nir_store_output(&b, nir_fadd(&b, nir_fadd(&b, centroid, sample), at_offset),
                    nir_imm_int(&b, 0),
                    .io_semantics.location = VARYING_SLOT_COL0,
                    .write_mask = 0x7);

   nir_shader *fs = b.shader;

   CHECK(count_op(fs, nir_intrinsic_load_barycentric_coord_centroid) == 1 &&
            count_op(fs, nir_intrinsic_load_barycentric_coord_sample) == 1 &&
            count_op(fs, nir_intrinsic_load_barycentric_coord_at_offset) == 1,
         "linear: coordinate loads before lowering are %u/%u/%u, want 1 of each",
         count_op(fs, nir_intrinsic_load_barycentric_coord_centroid),
         count_op(fs, nir_intrinsic_load_barycentric_coord_sample),
         count_op(fs, nir_intrinsic_load_barycentric_coord_at_offset));

   panvk_bary_declare_inputs(fs, &slots);
   assign_io(fs);

   CHECK(find_input(fs, slots.bary_linear) != NULL, "linear: no input at slot %d",
         slots.bary_linear);

   lower_io(fs);

   CHECK(panvk_nir_lower_fs_bary(fs, &slots),
         "linear: the lowering did not run");

   check_no_op(fs, nir_intrinsic_load_barycentric_coord_pixel, "linear");
   check_no_op(fs, nir_intrinsic_load_barycentric_coord_centroid, "linear");
   check_no_op(fs, nir_intrinsic_load_barycentric_coord_sample, "linear");
   check_no_op(fs, nir_intrinsic_load_barycentric_coord_at_offset, "linear");

   nir_validate_shader(fs, "bary lowering: after nir_lower_io");

   /* 三处读都落在线性槽，插值方式都是 noperspective，位置各是质心、按采样、
    * 按偏移；按偏移的操作数原样传下（0.25、-0.25）。 */
   unsigned found = 0, offset_operands = 0;

   nir_foreach_function_impl(impl, fs) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_load_interpolated_input)
               continue;

            if (nir_intrinsic_io_semantics(intr).location != slots.bary_linear)
               continue;

            nir_intrinsic_instr *bary = nir_src_as_intrinsic(intr->src[0]);
            if (bary == NULL ||
                nir_intrinsic_interp_mode(bary) != INTERP_MODE_NOPERSPECTIVE)
               continue;

            if (bary->intrinsic == nir_intrinsic_load_barycentric_at_offset) {
               nir_def *src = bary->src[0].ssa;
               nir_scalar s0 = nir_scalar_resolved(src, 0);
               nir_scalar s1 = nir_scalar_resolved(src, 1);

               if (nir_scalar_is_const(s0) && nir_scalar_is_const(s1) &&
                   nir_scalar_as_float(s0) == 0.25f &&
                   nir_scalar_as_float(s1) == -0.25f)
                  offset_operands++;
            }

            found++;
         }
      }
   }

   CHECK(found == cases, "linear: %u linear reads at the linear slot, want %u",
         found, cases);
   CHECK(offset_operands == 1,
         "linear: %u offset reads keep (0.25, -0.25), want 1", offset_operands);


   ralloc_free(fs);
   printf("lower linear: ok\n");
   fflush(stdout);
}

/* 用例 6：按顶点读的输入（常量 0、常量 2、变量顶点号）。 */
static void
test_lower_per_vertex(void)
{
   struct poly_bary_slots slots;
   unsigned missing = 0;
   const uint64_t slot1 = BITFIELD64_BIT(VARYING_SLOT_VAR1);

   CHECK(panvk_bary_assign_slots(slot1, slot1, slot1, false, &slots, &missing),
         "per-vertex: assign failed with %u missing", missing);
   CHECK(slots.copy1[VARYING_SLOT_VAR1] >= 0 &&
            slots.copy2[VARYING_SLOT_VAR1] >= 0,
         "per-vertex: VAR1 copies are %d and %d, want both assigned",
         slots.copy1[VARYING_SLOT_VAR1], slots.copy2[VARYING_SLOT_VAR1]);

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_FRAGMENT, pan_get_nir_shader_compiler_options(PAN_ARCH),
      "per vertex");

   /* 应用在 VAR1 上的按顶点读的输入变量（Vulkan 的 PerVertexKHR 输入就是这样留在
    * 片元着色器里的）。 */
   nir_variable *var = nir_variable_create(
      b.shader, nir_var_shader_in, glsl_vector_type(GLSL_TYPE_FLOAT, 4),
      "g_color");
   var->data.location = VARYING_SLOT_VAR1;
   var->data.interpolation = INTERP_MODE_SMOOTH;
   b.shader->info.inputs_read |= slot1;

   nir_def *v0 = nir_load_input_vertex(
      &b, 4, 32, nir_imm_int(&b, 0), nir_imm_int(&b, 0),
      .base = 0, .component = 0, .dest_type = nir_type_float32,
      .io_semantics.location = VARYING_SLOT_VAR1);

   nir_def *v2 = nir_load_input_vertex(
      &b, 4, 32, nir_imm_int(&b, 2), nir_imm_int(&b, 0),
      .base = 0, .component = 0, .dest_type = nir_type_float32,
      .io_semantics.location = VARYING_SLOT_VAR1);

   nir_def *sample_id = nir_u2u32(&b, nir_load_sample_id(&b));
   nir_def *vk = nir_load_input_vertex(
      &b, 4, 32, sample_id, nir_imm_int(&b, 0),
      .base = 0, .component = 0, .dest_type = nir_type_float32,
      .io_semantics.location = VARYING_SLOT_VAR1);

   nir_store_output(&b, nir_fadd(&b, nir_fadd(&b, v0, v2), vk),
                    nir_imm_int(&b, 0),
                    .io_semantics.location = VARYING_SLOT_COL0,
                    .write_mask = 0xf);

   nir_shader *fs = b.shader;

   CHECK(count_op(fs, nir_intrinsic_load_input_vertex) == 3,
         "per-vertex: %u vertex loads before lowering, want 3",
         count_op(fs, nir_intrinsic_load_input_vertex));

   panvk_bary_declare_inputs(fs, &slots);
   assign_io(fs);
   lower_io(fs);

   CHECK(panvk_nir_lower_fs_bary(fs, &slots),
         "per-vertex: the lowering did not run");

   check_no_op(fs, nir_intrinsic_load_input_vertex, "per-vertex");

   /* 三个槽（L、L'、L''）都读到了；变量顶点号的那一次按值选（两条 bcsel）。 */
   CHECK(find_input(fs, VARYING_SLOT_VAR1) != NULL &&
            find_input(fs, slots.copy1[VARYING_SLOT_VAR1]) != NULL &&
            find_input(fs, slots.copy2[VARYING_SLOT_VAR1]) != NULL,
         "per-vertex: inputs at VAR1, %d and %d are missing",
         slots.copy1[VARYING_SLOT_VAR1], slots.copy2[VARYING_SLOT_VAR1]);

   unsigned bcsel = 0;

   nir_foreach_function_impl(impl, fs) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_alu)
               continue;

            nir_alu_instr *alu = nir_instr_as_alu(instr);
            if (alu->op == nir_op_bcsel)
               bcsel++;
         }
      }
   }

   CHECK(bcsel == 2, "per-vertex: %u bcsel for the variable vertex number, want 2",
         bcsel);

   nir_validate_shader(fs, "per-vertex: after the lowering");

   /* 应用的 VAR1 输入变量保留应用的插值方式：本遍不改它（槽按平直读由本遍生成的
    * load_input 决定）。 */
   nir_variable *lc = find_input(fs, VARYING_SLOT_VAR1);
   CHECK(lc != NULL && lc->data.interpolation == INTERP_MODE_SMOOTH,
         "per-vertex: VAR1 interpolation mode %d, want the declared smooth one",
         lc ? (int)lc->data.interpolation : -1);

   /* 三个槽都是平直读（load_input），没有插值读。 */
   for (unsigned i = 0; i < 3; i++) {
      const unsigned loc = i == 0 ? VARYING_SLOT_VAR1
                                  : (i == 1 ? slots.copy1[VARYING_SLOT_VAR1]
                                            : slots.copy2[VARYING_SLOT_VAR1]);

      unsigned loads = 0, interpolated = 0;

      nir_foreach_function_impl(impl, fs) {
         nir_foreach_block(block, impl) {
            nir_foreach_instr(instr, block) {
               if (instr->type != nir_instr_type_intrinsic)
                  continue;

               nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
               if (intr->intrinsic != nir_intrinsic_load_input &&
                   intr->intrinsic != nir_intrinsic_load_interpolated_input)
                  continue;

               if (nir_intrinsic_io_semantics(intr).location != loc)
                  continue;

               if (intr->intrinsic == nir_intrinsic_load_input)
                  loads++;
               else
                  interpolated++;
            }
         }
      }

      CHECK(loads > 0 && interpolated == 0,
            "per-vertex: slot %u has %u flat loads and %u interpolated loads, "
            "want only flat", loc, loads, interpolated);
   }

   ralloc_free(fs);
   printf("lower per vertex: ok\n");
   fflush(stdout);
}

/* 用例 7：按顶点读的槽在 nir_lower_io 之前只有带 data.per_vertex 的输入变量，
 * load_input_vertex 还不存在。查询、槽分配与声明要按变量认出来；声明建出两个副本、
 * 应用的槽保留应用的插值方式（nir_lower_io 才对非平直的 data.per_vertex 输入生成
 * load_input_vertex）；整条链（声明、位置分配、nir_lower_io、降低）之后读到的是
 * 平直值。 */
static void
test_declare_per_vertex_var(void)
{
   struct poly_bary_slots slots;
   unsigned missing = 0;
   const uint64_t slot1 = BITFIELD64_BIT(VARYING_SLOT_VAR1);
   const struct glsl_type *elem = glsl_vector_type(GLSL_TYPE_FLOAT, 4);
   const struct glsl_type *array = glsl_array_type(elem, 3, 0);

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_FRAGMENT, pan_get_nir_shader_compiler_options(PAN_ARCH),
      "per vertex var");

   /* Vulkan 的 PerVertexKHR 输入：三个元素的数组，按顶点号取元素。nir_lower_io
    * 见到 data.per_vertex 的非平直输入才生成 load_input_vertex。 */
   nir_variable *var = nir_variable_create(b.shader, nir_var_shader_in, array,
                                           "g_color[3]");
   var->data.location = VARYING_SLOT_VAR1;
   var->data.per_vertex = true;
   var->data.interpolation = INTERP_MODE_EXPLICIT;
   b.shader->info.inputs_read |= slot1;

   nir_deref_instr *deref = nir_build_deref_array(
      &b, nir_build_deref_var(&b, var), nir_imm_int(&b, 0));
   nir_def *value = nir_load_deref(&b, deref);

   nir_store_output(&b, value, nir_imm_int(&b, 0),
                    .io_semantics.location = VARYING_SLOT_COL0,
                    .write_mask = 0xf);

   nir_shader *fs = b.shader;

   CHECK(count_op(fs, nir_intrinsic_load_input_vertex) == 0,
         "declare: %u load_input_vertex before nir_lower_io, want none",
         count_op(fs, nir_intrinsic_load_input_vertex));

   CHECK(panvk_nir_fs_per_vertex_slots(fs) == slot1,
         "declare: per-vertex slots 0x%llx, want 0x%llx (from the data.per_vertex "
         "input variable)",
         (unsigned long long)panvk_nir_fs_per_vertex_slots(fs),
         (unsigned long long)slot1);
   CHECK(!panvk_nir_fs_reads_bary(fs),
         "declare: the shader reads no barycentric coordinates");

   CHECK(panvk_bary_assign_slots(0, slot1, slot1, false, &slots, &missing),
         "declare: assign failed with %u missing", missing);
   CHECK(slots.copy1[VARYING_SLOT_VAR1] >= 0 &&
            slots.copy2[VARYING_SLOT_VAR1] >= 0,
         "declare: VAR1 copies are %d and %d, want both assigned",
         slots.copy1[VARYING_SLOT_VAR1], slots.copy2[VARYING_SLOT_VAR1]);

   panvk_bary_declare_inputs(fs, &slots);

   CHECK(find_input(fs, slots.copy1[VARYING_SLOT_VAR1]) != NULL &&
            find_input(fs, slots.copy2[VARYING_SLOT_VAR1]) != NULL,
         "declare: the copies at %d and %d were not declared",
         slots.copy1[VARYING_SLOT_VAR1], slots.copy2[VARYING_SLOT_VAR1]);

   nir_variable *lc = find_input(fs, VARYING_SLOT_VAR1);
   CHECK(lc != NULL && lc->data.per_vertex &&
            lc->data.interpolation == INTERP_MODE_EXPLICIT,
         "declare: VAR1 keeps per-vertex %d and interpolation mode %d, want the "
         "declared explicit mode (not forced flat)",
         lc != NULL ? (int)lc->data.per_vertex : -1,
         lc != NULL ? (int)lc->data.interpolation : -1);

   /* 整条链：位置分配、nir_lower_io 生成按顶点读（非平直的输入生成
    * load_input_vertex），本遍换成平直读。 */
   assign_io(fs);
   lower_io(fs);

   CHECK(count_op(fs, nir_intrinsic_load_input_vertex) == 1,
         "declare: %u load_input_vertex after nir_lower_io, want 1",
         count_op(fs, nir_intrinsic_load_input_vertex));

   /* nir_lower_io 之后的状态本身要合法：片元阶段的 strict 读只能是
    * load_input_vertex（load_per_vertex_input 会被 nir_validate 拒绝）。 */
   nir_validate_shader(fs, "declare: after nir_lower_io");

   CHECK(panvk_nir_lower_fs_bary(fs, &slots),
         "declare: the lowering did not run");

   check_no_op(fs, nir_intrinsic_load_input_vertex, "declare");
   check_no_op(fs, nir_intrinsic_load_per_vertex_input, "declare");

   unsigned loads = 0, interpolated = 0;

   nir_foreach_function_impl(impl, fs) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_load_input &&
                intr->intrinsic != nir_intrinsic_load_interpolated_input)
               continue;

            if (nir_intrinsic_io_semantics(intr).location != VARYING_SLOT_VAR1)
               continue;

            if (intr->intrinsic == nir_intrinsic_load_input)
               loads++;
            else
               interpolated++;
         }
      }
   }

   CHECK(loads > 0 && interpolated == 0,
         "declare: VAR1 has %u flat loads and %u interpolated loads, want only "
         "flat",
         loads, interpolated);

   nir_validate_shader(fs, "declare: after the lowering");

   ralloc_free(fs);
   printf("declare per vertex var: ok\n");
   fflush(stdout);
}

/* 用例 8：不读两类输入时本遍不改动。 */
static void
test_lower_idle(void)
{
   struct poly_bary_slots slots;
   unsigned missing = 0;

   CHECK(panvk_bary_assign_slots(0, 0, 0, true, &slots, &missing),
         "idle: assign failed with %u missing", missing);

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_FRAGMENT, pan_get_nir_shader_compiler_options(PAN_ARCH),
      "bary idle");

   nir_def *coord = nir_load_frag_coord(&b);
   nir_store_output(&b, nir_fadd(&b, nir_channel(&b, coord, 0),
                                 nir_imm_float(&b, 1.0f)),
                    nir_imm_int(&b, 0),
                    .io_semantics.location = VARYING_SLOT_COL0,
                    .write_mask = 0x1);

   nir_shader *fs = b.shader;

   CHECK(!panvk_nir_lower_fs_bary(fs, &slots),
         "idle: the lowering ran on a shader that reads neither kind of input");

   /* 没有新建输入变量，也没有改 named shader 的输入集合。 */
   CHECK(find_input(fs, slots.bary_persp) == NULL &&
            find_input(fs, slots.bary_linear) == NULL,
         "idle: the lowering added an input variable");

   ralloc_free(fs);
   printf("lower idle: ok\n");
   fflush(stdout);
}

int
main(void)
{
   glsl_type_singleton_init_or_ref();

   test_assign();
   test_lower_persp();
   test_lower_linear();
   test_lower_per_vertex();
   test_declare_per_vertex_var();
   test_lower_idle();

   glsl_type_singleton_decref();

   printf("RESULT %s (%d failure(s))\n", failures ? "fail" : "pass", failures);
   return failures ? 1 : 0;
}
