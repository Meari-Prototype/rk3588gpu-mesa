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
 *
 * 多边形模式的三个算式（pan_nir_pm_*）原在 PanVK 的 panvk_polygon_mode_gs.c，gallium 的
 * pan_polygon_mode_gs.c 照抄过一份；收到这里两边共用，指令的生成次序照 PanVK 原样。
 */
// 文档：UMC-CC-COMP、D11-TESS-TGSO、D3D-GSSO-ADJ、VK-GTS-GEOM

#include "pan_nir_poly.h"

#include <float.h>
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

/* 屏幕上有向面积的符号：小于 0 是屏幕上的逆时针（帧缓冲坐标 y 向下），大于 0 是
 * 顺时针。
 *
 * 不除 w，直接用裁剪坐标算：顶点可以在近平面后面（w 为 0 或负），除了会出
 * NaN。屏幕坐标 = 缩放 × 裁剪坐标 / w + 偏移，代数展开后
 *   sign(屏幕有向面积) = sign(D) · sign(w1)·sign(w2) · sign(sx·sy)
 * 其中 D = (x1·w0 − x0·w1)·(y2·w0 − y0·w2) − (y1·w0 − y0·w1)·(x2·w0 − x0·w2)。
 * w0 只以 w0² 出现、恒为正，不进符号。三个 w 都为正（整个在眼前）时这条
 * 与硬件按变换后坐标算的朝向一致；w 有正有负的三角形（跨近平面）按未裁剪
 * 投影的绕向算，与剔除用的是同一个值，至少自洽。
 */
nir_def *
pan_nir_pm_screen_area_sign(struct nir_builder *b, nir_def *const pos[3],
                            nir_def *scale_x, nir_def *scale_y)
{
   nir_def *x[3], *y[3], *w[3];

   for (unsigned i = 0; i < 3; i++) {
      x[i] = nir_channel(b, pos[i], 0);
      y[i] = nir_channel(b, pos[i], 1);
      w[i] = nir_channel(b, pos[i], 3);
   }

   nir_def *dx01 = nir_fsub(b, nir_fmul(b, x[1], w[0]), nir_fmul(b, x[0], w[1]));
   nir_def *dy02 = nir_fsub(b, nir_fmul(b, y[2], w[0]), nir_fmul(b, y[0], w[2]));
   nir_def *dy01 = nir_fsub(b, nir_fmul(b, y[1], w[0]), nir_fmul(b, y[0], w[1]));
   nir_def *dx02 = nir_fsub(b, nir_fmul(b, x[2], w[0]), nir_fmul(b, x[0], w[2]));

   nir_def *d = nir_fsub(b, nir_fmul(b, dx01, dy02), nir_fmul(b, dy01, dx02));

   nir_def *w_sign = nir_fmul(b, nir_fsign(b, w[1]), nir_fsign(b, w[2]));

   nir_def *vp_sign =
      nir_fmul(b, nir_fsign(b, scale_x), nir_fsign(b, scale_y));

   return nir_fmul(b, d, nir_fmul(b, w_sign, vp_sign));
}

/* 有限值原样返回，无穷与 NaN 换成 0。顶点在 w = 0 上或三角形退化时，斜率与窗口
 * 深度算出来不是有限值，这类图元的斜率项与指数按 0 处理。 */
static nir_def *
finite_or_zero(struct nir_builder *b, nir_def *v)
{
   return nir_bcsel(b, nir_flt(b, nir_fabs(b, v), nir_imm_float(b, FLT_MAX)), v,
                    nir_imm_float(b, 0.0f));
}

/* 原三角形的深度偏移，单位是窗口深度：
 *
 *    o = m × slope + r × constant，clamp 大于 0 时不超过它、小于 0 时不低于它
 *
 * m 取窗口深度对窗口 x、y 的偏导数绝对值的较大者（D3D 功能规范 15.10 节与 Vulkan
 * 规范都允许的近似）。顶点的窗口坐标是"缩放 × 裁剪坐标 / w + 偏移"，偏移不进
 * 偏导数；偏导数由两条边解 2×2 线性方程组得到。点与线图元自己没有斜率，这里按原
 * 三角形算，同一图元的每个输出顶点加同一个 o，线上各点的深度因此仍落在偏移后的
 * 三角形平面上。
 *
 * r 是深度附件的最小可分辨差：定点深度时调用方已把它乘进 constant；浮点深度时
 * （float_r 不为 0）r = 2^(e - 23)，e 是三个顶点里最大窗口深度的指数，直接由
 * 位形构造（指数域减 23，最小取 1，即最小的规格化数）。float_r 与 clamp 用 bcsel
 * 在运行期选：gallium 传常量时折叠成按键的编译期分支。 */
nir_def *
pan_nir_pm_depth_bias(struct nir_builder *b, nir_def *const pos[3],
                      const struct pan_nir_pm_depth_bias_params *p)
{
   nir_def *x[3], *y[3], *z[3];

   for (unsigned i = 0; i < 3; i++) {
      nir_def *inv_w = nir_frcp(b, nir_channel(b, pos[i], 3));

      x[i] = nir_fmul(b, nir_fmul(b, nir_channel(b, pos[i], 0), inv_w),
                      p->scale_x);
      y[i] = nir_fmul(b, nir_fmul(b, nir_channel(b, pos[i], 1), inv_w),
                      p->scale_y);
      z[i] = nir_fmul(b, nir_fmul(b, nir_channel(b, pos[i], 2), inv_w),
                      p->scale_z);
   }

   nir_def *x1 = nir_fsub(b, x[1], x[0]), *x2 = nir_fsub(b, x[2], x[0]);
   nir_def *y1 = nir_fsub(b, y[1], y[0]), *y2 = nir_fsub(b, y[2], y[0]);
   nir_def *z1 = nir_fsub(b, z[1], z[0]), *z2 = nir_fsub(b, z[2], z[0]);

   nir_def *det = nir_fsub(b, nir_fmul(b, x1, y2), nir_fmul(b, y1, x2));
   nir_def *dzdx = nir_fdiv(
      b, nir_fsub(b, nir_fmul(b, z1, y2), nir_fmul(b, z2, y1)), det);
   nir_def *dzdy = nir_fdiv(
      b, nir_fsub(b, nir_fmul(b, z2, x1), nir_fmul(b, z1, x2)), det);

   nir_def *m =
      finite_or_zero(b, nir_fmax(b, nir_fabs(b, dzdx), nir_fabs(b, dzdy)));

   nir_def *z_max = nir_imm_float(b, 0.0f);

   for (unsigned i = 0; i < 3; i++) {
      z_max = nir_fmax(
         b, z_max,
         finite_or_zero(b, nir_fabs(b, nir_fadd(b, z[i], p->offset_z))));
   }

   nir_def *exponent = nir_ushr_imm(b, z_max, 23);
   nir_def *r = nir_ishl_imm(
      b, nir_imax(b, nir_iadd_imm(b, exponent, -23), nir_imm_int(b, 1)), 23);

   nir_def *constant_term = nir_bcsel(b, nir_ine_imm(b, p->float_r, 0),
                                      nir_fmul(b, p->constant, r), p->constant);

   nir_def *o = nir_fadd(b, nir_fmul(b, m, p->slope), constant_term);
   nir_def *fzero = nir_imm_float(b, 0.0f);

   return nir_bcsel(b, nir_flt(b, fzero, p->clamp), nir_fmin(b, o, p->clamp),
                    nir_bcsel(b, nir_flt(b, p->clamp, fzero),
                              nir_fmax(b, o, p->clamp), o));
}

/* 一个输入顶点的位置加上深度偏移 o 之后的裁剪坐标。
 *
 * 硬件对位置做透视除法与视口变换：窗口深度 = 缩放 z × (z / w) + 偏移 z，所以
 * 窗口深度加 o 等于裁剪坐标的 z 加 (o / 缩放 z) × w。这是裁剪坐标上的线性变换，
 * 不除 w：顶点在眼后（w 不大于 0）时同样成立，跨近平面的线裁剪后各点的偏移仍是 o。
 *
 * 规范里深度偏移在裁剪之后，偏移不会让片元被近、远平面裁掉；这里偏移加在裁剪
 * 之前的坐标上，所以原来在裁剪体深度范围内的顶点（w 大于 0 且
 * ndc_min × w ≤ z ≤ w），偏移后仍夹在这个范围内。
 *
 * 缩放 z 为 0（视口的 minDepth 等于 maxDepth，窗口深度与 z 无关，偏移无法经裁剪
 * 坐标表达）时按原样搬 z。keep_z_when_o_is_zero 为真时 o 为 0 也按原样搬 z（PanVK：
 * 没开深度偏移时 o 是运行期的 0，位形要与输入完全相同）；为假时只看缩放 z（gallium：
 * 键里没开深度偏移时不调用本函数，o 为 0 仍按式子算，只在 ±0、NaN、无穷上可能与原样
 * 搬出不同位形）。 */
nir_def *
pan_nir_pm_biased_position(struct nir_builder *b, nir_def *pos, nir_def *o,
                           nir_def *scale_z, nir_def *ndc_min,
                           bool keep_z_when_o_is_zero)
{
   nir_def *z = nir_channel(b, pos, 2);
   nir_def *w = nir_channel(b, pos, 3);
   nir_def *fzero = nir_imm_float(b, 0.0f);

   nir_def *moved =
      nir_fadd(b, z, nir_fmul(b, nir_fdiv(b, o, scale_z), w));

   nir_def *z_low = nir_fmul(b, ndc_min, w);
   nir_def *inside = nir_iand(
      b, nir_flt(b, fzero, w),
      nir_iand(b, nir_fge(b, z, z_low), nir_fge(b, w, z)));

   moved = nir_bcsel(b, inside, nir_fmin(b, nir_fmax(b, moved, z_low), w),
                     moved);

   nir_def *apply = keep_z_when_o_is_zero
                       ? nir_iand(b, nir_fneu(b, scale_z, fzero),
                                  nir_fneu(b, o, fzero))
                       : nir_fneu(b, scale_z, fzero);

   return nir_vec4(b, nir_channel(b, pos, 0), nir_channel(b, pos, 1),
                   nir_bcsel(b, apply, moved, z), w);
}
