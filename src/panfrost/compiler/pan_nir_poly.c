/*
 * Copyright © 2024 Valve Corporation
 * Copyright © 2024 Alyssa Rosenzweig
 * Copyright © 2022 Collabora Ltd.
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * poly 改写之后的通用 NIR 步骤与内部直通几何着色器，接口与用法见 pan_nir_poly.h。
 *
 * 直通几何着色器的生成移植自 Asahi 的 src/asahi/vulkan/hk_nir_passthrough_gs.c
 * （MIT）。与原文的差别：输入写成描述结构，不读调用方的着色器对象；16 位槽按原位宽
 * 搬；源阶段不写位置时补 NaN 位置（见 pan_nir_passthrough_gs 的注释）。
 */
// 文档：UMC-CC-COMP、D11-TESS-TGSO、D3D-GSSO-ADJ、VK-GTS-GEOM

#include "pan_nir_poly.h"

#include <math.h>
#include <string.h>

#include "compiler/nir/nir_builder.h"
#include "poly/geometry.h"
#include "util/bitscan.h"

void
pan_nir_lower_poly_to_compute(nir_shader *s, unsigned wg_size)
{
   s->info.stage = MESA_SHADER_COMPUTE;
   s->info.next_stage = MESA_SHADER_NONE;
   memset(&s->info.cs, 0, sizeof(s->info.cs));
   s->info.workgroup_size[0] = wg_size;
   s->info.workgroup_size[1] = 1;
   s->info.workgroup_size[2] = 1;
   s->info.workgroup_size_variable = false;
   s->info.inputs_read = 0;
   s->info.outputs_written = 0;
   s->info.outputs_read = 0;
   s->info.has_transform_feedback_varyings = false;
   s->xfb_info = NULL;
}

void
pan_nir_guard_poly_threads(nir_shader *s, bool vertex)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(s);
   nir_cf_list body;

   nir_cf_extract(&body, nir_before_impl(impl), nir_after_impl(impl));

   nir_builder b = nir_builder_at(nir_before_impl(impl));
   nir_def *x, *y, *params;
   unsigned grid_offs;

   if (vertex) {
      x = nir_load_raw_vertex_id_pan(&b);
      y = nir_load_instance_id(&b);
      params = nir_load_vertex_param_buffer_poly(&b);
      grid_offs = offsetof(struct poly_vertex_params, grid);
   } else {
      nir_def *id = nir_load_global_invocation_id(&b, 32);
      x = nir_channel(&b, id, 0);
      y = nir_channel(&b, id, 1);
      params = nir_load_geometry_param_buffer_poly(&b);
      grid_offs = offsetof(struct poly_geometry_params, grid);
   }

   nir_def *grid = nir_load_global_constant(
      &b, 2, 32, nir_iadd_imm(&b, params, grid_offs), .align_mul = 4);
   nir_def *inside = nir_iand(&b, nir_ult(&b, x, nir_channel(&b, grid, 0)),
                              nir_ult(&b, y, nir_channel(&b, grid, 1)));

   nir_push_if(&b, inside);
   b.cursor = nir_cf_reinsert(&body, b.cursor);
   nir_pop_if(&b, NULL);

   nir_progress(true, impl, nir_metadata_none);
}

static bool
io16_slot_is16(unsigned slot, const struct pan_nir_io16_slots *io16)
{
   return io16 && slot < 64 && (io16->slots & BITFIELD64_BIT(slot));
}

static bool
io16_slot_is_float(unsigned slot, const struct pan_nir_io16_slots *io16)
{
   return io16 && slot < 64 && (io16->float_slots & BITFIELD64_BIT(slot));
}

nir_alu_type
pan_nir_rast_output_type(unsigned slot, const struct pan_nir_io16_slots *io16)
{
   if (slot == VARYING_SLOT_LAYER || slot == VARYING_SLOT_VIEWPORT ||
       slot == VARYING_SLOT_PRIMITIVE_ID)
      return nir_type_uint32;

   if (io16_slot_is16(slot, io16)) {
      return io16_slot_is_float(slot, io16) ? nir_type_float16
                                            : nir_type_uint16;
   }

   return nir_type_float32;
}

struct fixup_rast_state {
   uint64_t mask;
   const struct pan_nir_io16_slots *io16;
};

static bool
collect_rast_output(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   uint64_t *mask = data;

   if (intr->intrinsic != nir_intrinsic_store_output)
      return false;

   *mask |= BITFIELD64_BIT(nir_intrinsic_io_semantics(intr).location);
   return false;
}

static bool
fixup_rast_output(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   const struct fixup_rast_state *state = data;

   if (intr->intrinsic != nir_intrinsic_store_output)
      return false;

   nir_io_semantics sem = nir_intrinsic_io_semantics(intr);
   nir_alu_type type = pan_nir_rast_output_type(sem.location, state->io16);
   bool scalar_int = type == nir_type_uint32;

   sem.num_slots = 1;
   nir_intrinsic_set_io_semantics(intr, sem);
   nir_intrinsic_set_base(
      intr, util_bitcount64(state->mask & BITFIELD64_MASK(sem.location)));
   nir_intrinsic_set_src_type(intr, type);

   b->cursor = nir_before_instr(&intr->instr);

   /* 原来写 16 位的槽：poly 按 32 位搬，低 16 位是原值，收窄回 16 位写 */
   if (nir_alu_type_get_type_size(type) == 16 &&
       nir_src_bit_size(intr->src[0]) != 16)
      nir_src_rewrite(&intr->src[0], nir_u2u16(b, intr->src[0].ssa));

   /* bifrost 对 LAYER、PRIMITIVE_ID 只收单分量 */
   if (scalar_int && nir_src_num_components(intr->src[0]) > 1) {
      nir_src_rewrite(&intr->src[0], nir_channel(b, intr->src[0].ssa, 0));
      intr->num_components = 1;
      nir_intrinsic_set_write_mask(intr, 0x1);
      nir_intrinsic_set_component(intr, 0);
   }

   return true;
}

void
pan_nir_fixup_rast_outputs(nir_shader *rast,
                           const struct pan_nir_io16_slots *io16)
{
   struct fixup_rast_state state = {.mask = 0, .io16 = io16};

   nir_shader_intrinsics_pass(rast, collect_rast_output, nir_metadata_all,
                              &state.mask);
   nir_shader_intrinsics_pass(rast, fixup_rast_output,
                              nir_metadata_control_flow, &state);
   rast->info.outputs_written = state.mask;
}

/* 写法照 bifrost_nir_lower_vs_atomics：位置段（以及 arch >= 12 的 IDVS_ALL）执行，
 * varying 段的 load_shader_output_pan 被常量 0 折掉。bifrost_nir_lower_vs_atomics
 * 只处理 global_atomic，图像原子、SSBO 原子与计数器原子不在它管的范围，两段都会
 * 各执行一遍，所以判据按 nir_intrinsic_writes_external_memory，不按 intrinsic 枚举。
 * 结果被用到的写不包：克隆进 if 再删掉原指令会让 def 的 uses 悬空。 */
static bool
guard_rast_write(nir_builder *b, nir_intrinsic_instr *intr, UNUSED void *data)
{
   if (!nir_intrinsic_writes_external_memory(intr))
      return false;

   if (intr->def.num_components > 0 && !list_is_empty(&intr->def.uses))
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def *stage = nir_load_shader_output_pan(b);
   nir_push_if(b, nir_i2b(b, nir_iand_imm(b, stage, 1)));
   nir_instr *copy = nir_instr_clone(b->shader, &intr->instr);
   nir_builder_instr_insert(b, copy);
   nir_pop_if(b, NULL);
   nir_instr_remove(&intr->instr);
   return true;
}

void
pan_nir_guard_rast_writes(nir_shader *s)
{
   nir_shader_intrinsics_pass(s, guard_rast_write, nir_metadata_control_flow,
                              NULL);
}

unsigned
pan_nir_next_output_base(nir_shader *s, bool skip_point_size)
{
   unsigned end = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_output)
               continue;

            const nir_io_semantics sem = nir_intrinsic_io_semantics(intr);
            if (skip_point_size && sem.location == VARYING_SLOT_PSIZ)
               continue;

            const nir_src *offset = nir_get_io_offset_src(intr);
            const int off = offset != NULL && nir_src_is_const(*offset)
                               ? (int)nir_src_as_uint(*offset)
                               : -1;

            end = MAX2(end, pan_nir_output_slot_end(nir_intrinsic_base(intr),
                                                    sem.num_slots, off));
         }
      }
   }

   return end;
}

void
pan_nir_move_point_size_after_outputs(nir_shader *s)
{
   const unsigned base = pan_nir_next_output_base(s, true);

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_output ||
                nir_intrinsic_io_semantics(intr).location != VARYING_SLOT_PSIZ)
               continue;

            nir_io_semantics sem = nir_intrinsic_io_semantics(intr);
            sem.num_slots = 1;
            nir_intrinsic_set_io_semantics(intr, sem);

            /* nir_lower_default_point_size 插入的写没有源类型；后处理按源类型
             * 把点大小转成 16 位，缺这一项时 nir_lower_point_size 按 invalid
             * 换算。 */
            if (nir_intrinsic_src_type(intr) == nir_type_invalid)
               nir_intrinsic_set_src_type(intr, nir_type_float32);

            nir_intrinsic_set_base(intr, base);
         }
      }
   }
}

void
pan_nir_add_primitive_id_output(nir_shader *s)
{
   const unsigned base = pan_nir_next_output_base(s, false);
   nir_builder b = nir_builder_at(nir_after_impl(nir_shader_get_entrypoint(s)));

   nir_store_output(&b, nir_load_primitive_id(&b), nir_imm_int(&b, 0),
                    .base = base, .write_mask = 0x1,
                    .src_type = nir_type_uint32,
                    .io_semantics.location = VARYING_SLOT_PRIMITIVE_ID,
                    .io_semantics.num_slots = 1);
   s->info.outputs_written |= VARYING_BIT_PRIMITIVE_ID;
}

/* 把输入顶点 vertex 的各个输出（inputs 位）原样搬到当前输出顶点的同名输出：LAYER、
 * VIEW_INDEX、VIEWPORT、点大小是单分量，裁剪与剔除距离按合在一起的数组搬，io16 里的
 * 槽按 16 位搬，其余按 32 位无符号搬（位不变）。pos 非 NULL 时位置不读输入，改写
 * pos（32 位浮点）。直通几何着色器与 gallium 的多边形模式几何着色器共用。 */
void
pan_nir_passthrough_vertex(nir_builder *b, uint64_t inputs,
                           const struct pan_nir_io16_slots *io16,
                           uint8_t clip_distance_array_size,
                           uint8_t cull_distance_array_size, nir_def *vertex,
                           nir_def *pos)
{
   nir_def *zero = nir_imm_int(b, 0);
   nir_def *one = nir_imm_int(b, 1);

   u_foreach_bit64(loc, inputs) {
      unsigned adjusted_loc = loc;
      nir_def *offset = zero;
      unsigned num_slots = 1;
      const bool replace_pos = pos && loc == VARYING_SLOT_POS;

      /* 16 位槽按 16 位读、按 16 位写：位宽只有两个阶段对齐时片元着色器才读到
       * 同一个值。其余槽按 32 位搬。 */
      const bool is16 = io16_slot_is16(loc, io16);

      bool scalar = loc == VARYING_SLOT_LAYER ||
                    loc == VARYING_SLOT_VIEW_INDEX ||
                    loc == VARYING_SLOT_VIEWPORT || loc == VARYING_SLOT_PSIZ;
      unsigned comps = scalar ? 1 : 4;

      /* 裁剪与剔除距离按合在一起的数组搬：第二组占第 0 组后面的槽 */
      if (loc == VARYING_SLOT_CLIP_DIST1 || loc == VARYING_SLOT_CULL_DIST1) {
         adjusted_loc--;
         offset = one;
      }

      if (adjusted_loc == VARYING_SLOT_CLIP_DIST0 ||
          adjusted_loc == VARYING_SLOT_CULL_DIST0) {
         num_slots = cull_distance_array_size + clip_distance_array_size;

         if (loc > adjusted_loc)
            comps = num_slots - 4;
         else
            comps = MIN2(num_slots, 4);
      }

      nir_io_semantics sem = {
         .location = adjusted_loc,
         .num_slots = num_slots,
      };

      /* 16 位槽按原来的浮点或整数写，rast 段据此收窄回 16 位；替换的位置按 32 位
       * 浮点写；其余槽按 32 位无符号写，位不变 */
      const nir_alu_type src_type =
         replace_pos ? nir_type_float32
         : !is16     ? nir_type_uint32
                     : (io16_slot_is_float(loc, io16) ? nir_type_float16
                                                      : nir_type_uint16);

      nir_def *val = replace_pos
                        ? pos
                        : nir_load_per_vertex_input(b, comps, is16 ? 16 : 32,
                                                    vertex, offset,
                                                    .io_semantics = sem);

      for (unsigned c = 0; c < comps; ++c) {
         nir_store_output(b, nir_channel(b, val, c), offset,
                          .io_semantics = sem, .src_type = src_type,
                          .component = c);
      }
   }
}

void
pan_nir_passthrough_gs(nir_builder *b,
                       const struct pan_nir_passthrough_gs_desc *desc)
{
   nir_shader *s = b->shader;

   assert(desc->prim == u_decomposed_prim(desc->prim));

   /* 补丁只来自没有细分的补丁列表直送流输出（D3D11.3 功能规范 11.8.1.2）每个
    * 控制点在流输出里是一个顶点，因此按点输出，一个补丁的控制点依次发出。有细分
    * 时补丁由细分段消耗，直通几何着色器的输入是细分输出图元。 */
   const bool patches = desc->prim == MESA_PRIM_PATCHES;

   assert(!patches ||
          (desc->patch_vertices >= 1 && desc->patch_vertices <= 32));

   enum mesa_prim out;

   if (desc->prim == MESA_PRIM_POINTS || patches)
      out = MESA_PRIM_POINTS;
   else if (u_reduced_prim(desc->prim) == MESA_PRIM_LINES)
      out = MESA_PRIM_LINE_STRIP;
   else
      out = MESA_PRIM_TRIANGLE_STRIP;

   /* 源阶段的输出全部原样搬，包括驱动自己加的槽（例如 PanVK 放剔除距离插值量的
    * BOUNDING_BOX0/1）hk 剔掉这两个槽，是因为 hk 在直通着色器之后的硬件顶点段上
    * 才生成插值量；本驱动在源阶段编译时就写好了，rast 段只负责搬运。 */
   const uint64_t inputs = desc->outputs;
   uint64_t outputs = inputs;

   /* 源阶段不写位置时直通几何着色器没有位置可搬：rast 段读未写的位置画出未定义的
    * 图元，只执行副作用时位置 FIFO 没有合法写，tiler 报 DATA_INVALID_FAULT（PanVK 在
    * 开发板实测到）。给每个输出顶点补一个 NaN 位置。NaN 位置被光栅化器丢弃，
    * 一个图元都不产生。 */
   const bool has_position = inputs & BITFIELD64_BIT(VARYING_SLOT_POS);

   if (!has_position)
      outputs |= BITFIELD64_BIT(VARYING_SLOT_POS);

   s->info.outputs_written = outputs;
   s->info.inputs_read = inputs;
   s->info.clip_distance_array_size = desc->clip_distance_array_size;
   s->info.cull_distance_array_size = desc->cull_distance_array_size;
   s->info.stage = MESA_SHADER_GEOMETRY;
   s->info.gs.input_primitive = desc->prim;
   s->info.gs.output_primitive = out;
   s->info.gs.vertices_in =
      patches ? desc->patch_vertices : mesa_vertices_per_prim(desc->prim);
   s->info.gs.vertices_out =
      patches ? desc->patch_vertices : mesa_vertices_per_prim(out);
   s->info.gs.invocations = 1;
   s->info.gs.active_stream_mask = 1;

   if (desc->xfb_info && desc->xfb_info->output_count) {
      size_t size = nir_xfb_info_size(desc->xfb_info->output_count);

      s->xfb_info = ralloc_memdup(s, desc->xfb_info, size);
      s->info.has_transform_feedback_varyings = true;

      if (desc->xfb_stride) {
         /* 键与本模块的字段是 16 位 dword 步长，shader_info 的同一项是上游的 8 位：
          * 逐项写，放不下的步长夹到 255。真正的字节步长在 xfb_info 里，地址按它算。 */
         for (unsigned i = 0; i < MAX_XFB_BUFFERS; i++)
            s->info.xfb_stride[i] = (uint8_t)MIN2(desc->xfb_stride[i], 255u);
      }
   }

   /* 邻接图元只有中间的顶点属于真正的图元：线的第 1、2 个顶点，三角形的第 0、2、4
    * 个。其余顶点是邻接信息，不输出。 */
   unsigned start_vert = desc->prim == MESA_PRIM_LINES_ADJACENCY ? 1 : 0;
   unsigned step = desc->prim == MESA_PRIM_TRIANGLES_ADJACENCY ? 2 : 1;

   nir_def *zero = nir_imm_int(b, 0);

   for (unsigned i = 0; i < s->info.gs.vertices_out; ++i) {
      nir_def *vertex = nir_imm_int(b, start_vert + (i * step));

      /* 逐个输出把输入原样搬到同名输出。位置不在 inputs 里时不搬，由下面补的 NaN
       * 位置代替。 */
      pan_nir_passthrough_vertex(b, inputs, desc->io16,
                                 desc->clip_distance_array_size,
                                 desc->cull_distance_array_size, vertex, NULL);

      /* 四个分量都写，位置 FIFO 的其余分量不留未写值 */
      if (!has_position) {
         nir_store_output(b, nir_imm_vec4(b, NAN, NAN, NAN, NAN), zero,
                          .io_semantics.location = VARYING_SLOT_POS);
      }

      nir_emit_vertex(b, 0);
   }
}
