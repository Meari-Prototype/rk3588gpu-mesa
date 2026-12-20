/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 重心坐标与按顶点读的 varying 输入的槽分配与片元段降低。Mali 的硬件没有重心坐标
 * 特殊 varying（Valhall 第 10 代只有 point、frag_w、frag_z 三个，见
 * panfrost/compiler/kraid/isa-v9-v14.xml），因此几何链的 rast 段按输出图元展开，
 * 每个角把单位向量写进 varying 槽，片元段按插值方式读这个槽，即得 Vulkan 定义的
 * BaryCoordKHR 与 BaryCoordNoPerspKHR；按顶点读的输入另写两份副本、片元段按平直
 * 插值读。
 *
 * 与后端一致的几处约定：
 * - Valhall 取 varying 只能按 flat 或透视插值，线性插值由后端按槽的 noperspective
 *   位在顶点段乘 W、片元段除 W 实现（panfrost/compiler/pan_nir_lower_noperspective.c
 *   的文件头），所以重心坐标分透视、线性两个槽。
 * - varying 的驱动位置（也就是描述符里的序号）由 nir_assign_io_var_locations 按
 *   槽号顺序分配，按变量的份数计数；rast 段写的槽由 pan_nir_fixup_rast_outputs
 *   按槽号顺序编号。两段要数到同一个序号，片元段的新槽必须以输入变量的形式在
 *   nir_assign_io_var_locations 之前加进去，读的时候取该变量的驱动位置。因此分
 *   两步：先 panvk_bary_declare_inputs，再在位置分配之后 panvk_nir_lower_fs_bary。
 */
// 文档：VK-CMD-GFX

#include "panvk_nir_lower_fs_bary.h"

#include <assert.h>

#include "compiler/nir/nir_builder.h"
#include "util/bitscan.h"
#include "util/macros.h"

/* 片元段读的重心坐标与按顶点读的输入，用于分配槽。 */
static bool
is_bary_coord(nir_intrinsic_op op)
{
   switch (op) {
   case nir_intrinsic_load_barycentric_coord_pixel:
   case nir_intrinsic_load_barycentric_coord_centroid:
   case nir_intrinsic_load_barycentric_coord_sample:
   case nir_intrinsic_load_barycentric_coord_at_sample:
   case nir_intrinsic_load_barycentric_coord_at_offset:
      return true;

   default:
      return false;
   }
}

/* 按顶点读的输入的两种写法：nir_lower_io 对非平直的 data.per_vertex 输入发
 * load_input_vertex，对平直的（本遍的声明会把按顶点槽收成平直）发
 * load_per_vertex_input。两者的 src[0] 都是顶点号、src[1] 都是偏移，处理相同。 */
static bool
is_per_vertex_load(nir_intrinsic_op op)
{
   return op == nir_intrinsic_load_input_vertex ||
          op == nir_intrinsic_load_per_vertex_input;
}

static uint64_t
fs_scan(const struct nir_shader *fs, bool *reads_bary)
{
   uint64_t slots = 0;
   nir_shader *s = (nir_shader *)fs;

   /* 按顶点读的槽有两种来路：nir_lower_io 之前是带 data.per_vertex 的输入变量
    * （nir_lower_io.c 的 op = nir_intrinsic_load_input_vertex 就按这个标志选），
    * 之后才是 load_input_vertex 指令。两处都认：片元段的两个入口分列在
    * nir_lower_io 前后（见 panvk_nir_lower_fs_bary.h 的调用次序）。 */
   nir_foreach_variable_with_modes(var, s, nir_var_shader_in) {
      if (var->data.per_vertex && var->data.location >= 0)
         slots |= BITFIELD64_BIT(var->data.location);
   }

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (is_bary_coord(intr->intrinsic)) {
               *reads_bary = true;
            } else if (is_per_vertex_load(intr->intrinsic)) {
               slots |= BITFIELD64_BIT(nir_intrinsic_io_semantics(intr).location);
            }
         }
      }
   }

   return slots;
}

uint64_t
panvk_nir_fs_per_vertex_slots(const struct nir_shader *fs)
{
   bool reads_bary = false;

   return fs_scan(fs, &reads_bary);
}

bool
panvk_nir_fs_reads_bary(const struct nir_shader *fs)
{
   bool reads_bary = false;

   (void)fs_scan(fs, &reads_bary);
   return reads_bary;
}

/* 从槽号 upper 往下找下一个既没被前一阶段写、也没被片元段读、本遍还没用过的槽。
 * 找不到时返回 -1。 */
static int
next_free_slot(const unsigned *used, int upper, uint64_t prev_outputs,
               uint64_t fs_inputs)
{
   for (int loc = upper; loc >= (int)VARYING_SLOT_VAR0; loc--) {
      if (used[loc])
         continue;

      if (prev_outputs & BITFIELD64_BIT(loc))
         continue;

      if (fs_inputs & BITFIELD64_BIT(loc))
         continue;

      return loc;
   }

   return -1;
}

bool
panvk_bary_assign_slots(uint64_t prev_outputs, uint64_t fs_inputs,
                        uint64_t per_vertex_slots, bool barycentric,
                        struct poly_bary_slots *out, unsigned *missing)
{
   unsigned used[NUM_TOTAL_VARYING_SLOTS] = {0};

   for (unsigned i = 0; i < NUM_TOTAL_VARYING_SLOTS; i++) {
      out->copy1[i] = -1;
      out->copy2[i] = -1;
   }

   out->bary_persp = -1;
   out->bary_linear = -1;

   if (!barycentric && per_vertex_slots == 0)
      return true;

   /* 还缺几个槽：重心坐标两个，每个按顶点读的槽两个副本。 */
   const unsigned need =
      (barycentric ? 2 : 0) + 2 * util_bitcount64(per_vertex_slots);

   unsigned avail = 0;

   for (unsigned loc = VARYING_SLOT_VAR0; loc <= VARYING_SLOT_VAR31; loc++) {
      if (!(prev_outputs & BITFIELD64_BIT(loc)) &&
          !(fs_inputs & BITFIELD64_BIT(loc)))
         avail++;
   }

   if (avail < need) {
      if (missing != NULL)
         *missing = need - avail;

      return false;
   }

   int upper = (int)VARYING_SLOT_VAR31;

   if (barycentric) {
      out->bary_persp = next_free_slot(used, upper, prev_outputs, fs_inputs);
      assert(out->bary_persp >= 0);
      used[out->bary_persp] = 1;
      upper = out->bary_persp - 1;

      out->bary_linear = next_free_slot(used, upper, prev_outputs, fs_inputs);
      assert(out->bary_linear >= 0);
      used[out->bary_linear] = 1;
      upper = out->bary_linear - 1;
   }

   u_foreach_bit64(slot, per_vertex_slots) {
      out->copy1[slot] = next_free_slot(used, upper, prev_outputs, fs_inputs);
      assert(out->copy1[slot] >= 0);
      used[out->copy1[slot]] = 1;
      upper = out->copy1[slot] - 1;

      out->copy2[slot] = next_free_slot(used, upper, prev_outputs, fs_inputs);
      assert(out->copy2[slot] >= 0);
      used[out->copy2[slot]] = 1;
      upper = out->copy2[slot] - 1;
   }

   return true;
}

/* 片元着色器的输入变量：同一个槽已有变量时按原样用，插值方式改成给定的那一种
 * （PerVertexKHR 的输入没有插值语义，按平直读；重心坐标的槽与副本槽是本遍新建
 * 的）。 */
static nir_variable *
input_var(nir_shader *fs, unsigned slot, const glsl_type *type,
          enum glsl_interp_mode mode)
{
   nir_variable *var = NULL;

   nir_foreach_variable_with_modes(iter, fs, nir_var_shader_in) {
      if (iter->data.location == (int)slot) {
         var = iter;
         break;
      }
   }

   if (var == NULL) {
      var = nir_variable_create(fs, nir_var_shader_in, type, "bary.panvk");
      var->data.location = slot;
   }

   var->data.interpolation = mode;
   fs->info.inputs_read |= BITFIELD64_BIT(slot);

   return var;
}

static nir_variable *
find_input(nir_shader *fs, int slot)
{
   if (slot < 0)
      return NULL;

   nir_foreach_variable_with_modes(var, fs, nir_var_shader_in) {
      if (var->data.location == slot)
         return var;
   }

   return NULL;
}

void
panvk_bary_declare_inputs(nir_shader *fs, const struct poly_bary_slots *slots)
{
   assert(fs->info.stage == MESA_SHADER_FRAGMENT);

   bool reads_bary = false;
   uint64_t per_vertex = fs_scan(fs, &reads_bary);

   if (reads_bary && slots->bary_persp >= 0)
      input_var(fs, slots->bary_persp, glsl_vector_type(GLSL_TYPE_FLOAT, 3),
                INTERP_MODE_SMOOTH);

   if (reads_bary && slots->bary_linear >= 0)
      input_var(fs, slots->bary_linear, glsl_vector_type(GLSL_TYPE_FLOAT, 3),
                INTERP_MODE_NOPERSPECTIVE);

   u_foreach_bit64(slot, per_vertex) {
      /* 应用的按顶点槽保留原有的插值方式：nir_lower_io 对非平直的 data.per_vertex
       * 输入才生成 load_input_vertex（平直的会生成 load_per_vertex_input，而
       * nir_validate 只允许片元阶段的 strict 读是 load_input_vertex）。槽按平直读
       * 是由本遍生成的 load_input 决定的（描述符按读的形态取整数格式）。 */
      if (slots->copy1[slot] >= 0)
         input_var(fs, slots->copy1[slot],
                   glsl_vector_type(GLSL_TYPE_UINT, 4), INTERP_MODE_FLAT);

      if (slots->copy2[slot] >= 0)
         input_var(fs, slots->copy2[slot],
                   glsl_vector_type(GLSL_TYPE_UINT, 4), INTERP_MODE_FLAT);
   }
}

struct lower_state {
   const struct poly_bary_slots *slots;
   nir_variable *persp;
   nir_variable *linear;
};

/* 读一个按顶点读的槽：驱动位置取自变量的 driver_location，按平直插值取（load_input
 * 没有重心坐标源）。值按 32 位无符号数取，位不变；调用方按需要类型与位宽处理。 */
static nir_def *
load_flat_slot(nir_builder *b, nir_variable *var, unsigned slot,
               unsigned comps)
{
   return nir_load_input(b, comps, 32, nir_imm_int(b, 0),
                         .base = var->data.driver_location, .component = 0,
                         .dest_type = nir_type_uint32,
                         .io_semantics.location = slot,
                         .io_semantics.num_slots = 1);
}

static bool
lower_intrinsic(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   struct lower_state *st = data;

   if (is_bary_coord(intr->intrinsic)) {
      const enum glsl_interp_mode mode = nir_intrinsic_interp_mode(intr);
      nir_variable *var =
         mode == INTERP_MODE_NOPERSPECTIVE ? st->linear : st->persp;

      /* 没分到槽：留在原地，由调用方报缺项。 */
      if (var == NULL)
         return false;

      b->cursor = nir_before_instr(&intr->instr);

      /* 插值位置照原 intrinsic：像素中心、质心、按采样、按偏移。 */
      nir_def *bary;

      switch (intr->intrinsic) {
      case nir_intrinsic_load_barycentric_coord_pixel:
         bary = nir_load_barycentric_pixel(b, 32, .interp_mode = mode);
         break;
      case nir_intrinsic_load_barycentric_coord_centroid:
         bary = nir_load_barycentric_centroid(b, 32, .interp_mode = mode);
         break;
      case nir_intrinsic_load_barycentric_coord_sample:
         bary = nir_load_barycentric_sample(b, 32, .interp_mode = mode);
         break;
      case nir_intrinsic_load_barycentric_coord_at_sample:
         bary = nir_load_barycentric_at_sample(b, 32, intr->src[0].ssa,
                                               .interp_mode = mode);
         break;
      default:
         assert(intr->intrinsic ==
                nir_intrinsic_load_barycentric_coord_at_offset);
         bary = nir_load_barycentric_at_offset(b, 32, intr->src[0].ssa,
                                               .interp_mode = mode);
         break;
      }

      nir_def *value = nir_load_interpolated_input(
         b, 3, 32, bary, nir_imm_int(b, 0), .base = var->data.driver_location,
         .component = 0, .dest_type = nir_type_float32,
         .io_semantics.location = var->data.location,
         .io_semantics.num_slots = 1);

      /* nir_def_replace 自己删掉这条指令。 */
      nir_def_replace(&intr->def, value);
      return true;
   }

   if (!is_per_vertex_load(intr->intrinsic))
      return false;

   const unsigned slot = nir_intrinsic_io_semantics(intr).location;
   const unsigned comps = intr->def.num_components;
   const unsigned bit_size = intr->def.bit_size;
   const nir_alu_type dest = nir_intrinsic_dest_type(intr);
   const bool is_float = nir_alu_type_get_base_type(dest) == nir_type_float;

   /* 槽 L 本身是第 1 个角的值；L'、L'' 是另外两个角。 */
   nir_variable *vars[3] = {
      find_input(b->shader, (int)slot),
      find_input(b->shader, st->slots->copy1[slot]),
      find_input(b->shader, st->slots->copy2[slot]),
   };

   const int slots[3] = {(int)slot, st->slots->copy1[slot],
                         st->slots->copy2[slot]};

   if (vars[0] == NULL)
      return false;

   b->cursor = nir_before_instr(&intr->instr);

   nir_def *value;

   /* 顶点号是 src[0]（nir_lower_io 把数组下标放这里），偏移是 src[1]。 */
   if (nir_src_is_const(intr->src[0])) {
      const unsigned index = nir_src_as_uint(intr->src[0]);
      const unsigned pick = index < 3 && vars[index] != NULL ? index : 0;

      value = load_flat_slot(b, vars[pick], slots[pick], comps);
   } else {
      /* 顶点号是变量：三个槽都读出来按值选。 */
      nir_def *candidates[3];

      for (unsigned i = 0; i < 3; i++) {
         const unsigned pick = vars[i] != NULL ? i : 0;

         candidates[i] = load_flat_slot(b, vars[pick], slots[pick], comps);
      }

      nir_def *index = intr->src[0].ssa;

      value = nir_bcsel(b, nir_ieq_imm(b, index, 2), candidates[2],
                        nir_bcsel(b, nir_ieq_imm(b, index, 1), candidates[1],
                                  candidates[0]));
   }

   /* 16 位的属性按数值收窄：rast 段按 32 位搬的是放宽后的值。 */
   if (value->bit_size != bit_size)
      value = is_float ? nir_f2f16(b, value) : nir_u2u16(b, value);

   nir_def_replace(&intr->def, value);
   return true;
}

bool
panvk_nir_lower_fs_bary(nir_shader *fs, const struct poly_bary_slots *slots)
{
   assert(fs->info.stage == MESA_SHADER_FRAGMENT);

   bool reads_bary = false;
   uint64_t per_vertex = fs_scan(fs, &reads_bary);

   if (!reads_bary && per_vertex == 0)
      return false;

   struct lower_state st = {
      .slots = slots,
      .persp = find_input(fs, slots->bary_persp),
      .linear = find_input(fs, slots->bary_linear),
   };

   if (reads_bary && slots->bary_persp >= 0 && st.persp == NULL)
      return false;

   if (reads_bary && slots->bary_linear >= 0 && st.linear == NULL)
      return false;

   return nir_shader_intrinsics_pass(fs, lower_intrinsic,
                                     nir_metadata_control_flow, &st);
}
