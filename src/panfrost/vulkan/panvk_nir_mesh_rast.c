/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 网格着色器光栅段的 NIR 生成：驱动用 nir_builder 生成一段硬件顶点着色器。
 *
 * 应用网格着色器的每个工作组把输出写进 poly heap 上的一个输出槽（布局见
 * panvk_mesh_layout.h）。一个网格批的各组在顶点数数组里记下本组压缩后的顶点数，命令
 * 流随后对它派发前缀和，数组就地变成包含本组的累计值。光栅段的顶点数取本批压缩后
 * 的顶点数之和，因此顶点号 v 要先还原出组、图元与角，再从槽里取值写 varying：
 *
 *   - 在 [0, mesh_groups) 的顶点数数组上二分查找累计值大于 v 的第一组 g，本地号 =
 *     v − 前一组（第 0 组为 0）的累计值，图元 p = 本地号 ÷ k、角 c = 本地号 mod k。
 *     k 是每图元顶点数，编译期常数；判定与 panvk_mesh_find_first_greater 相同。
 *   - 槽地址 = heap 起点 + 槽区起点 + g × 槽大小。槽区起点、顶点数数组起点与本批
 *     组数从 heap 起点的网格控制块读（panvk_mesh_plan.h）；槽大小是编译期常数。
 *   - 图元 p 有效当且仅当 p 小于 min(槽里的图元数, P)、槽里的顶点数非 0 且剔除位
 *     为 0。无效时位置写到裁剪体之外 (2,2,2,1)、点大小写 1.0，其余槽仍然写：三个角
 *     都在 x > w 一侧，点、线、三角都不产生片元，与深度裁剪开关无关。
 *   - 顶点下标取 min(索引[c], 最大顶点数 − 1)。规范里越界的索引是未定义行为，钳到
 *     槽内避免读到别的组。
 *
 * 被剔除的图元不压掉：剔除位是逐图元的，压掉要再加一次按图元的前缀和；剔除的图元
 * 在光栅段只多几个顶点。
 *
 * 每图元的输出作为平面 varying 写到图元的每个角，三个角的值相同，与 provoking
 * vertex 的选择无关。
 *
 * 多视图渲染（view_mask 不为 0）里每个输出按视图掩码的每一位各写一份
 * store_per_view_output，与普通顶点着色器经 nir_lower_multiview 之后相同：分块器按
 * PRIMITIVE_FLAGS 的视图掩码逐位取位置 FIFO 里这一视图的那一份，只写一份时其余视图
 * 读到的是没有写过的项。命令流逐视图重放整次绘制，控制块的 view_index 是这一遍的
 * 视图号；位置只在视图号相等的那一份取槽里的值，其余写到裁剪体之外。生成后不运行驱动的预处理：调用方编译前运行 pan_preprocess_nir。
 *
 * 合成的 NIR 不依赖 PAN_ARCH，也不碰 Vulkan 对象；sysval 取自调用方给的回调。
 */
// 文档：VK-GTS-MESH

#include "panvk_nir_mesh_rast.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>

/* mesa 的 nir_builder.h 有一处缩进告警，与本文件无关；这里只关掉这一条 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop
#include "poly/geometry.h"

#include "panvk_mesh_plan.h"

/* 生成过程中要反复用的几个值：本组槽的起点、顶点号还原的结果、槽头里的两个数量与
 * 图元的有效性。 */
struct rast_state {
   const struct panvk_mesh_layout *layout;

   /* heap 本体起点：poly_heap 描述符单元的 base 字段。 */
   nir_def *heap;

   /* 控制块里与本段有关的三项：槽区起点、顶点数数组起点、本批组数。 */
   nir_def *slots_off;
   nir_def *vcount_off;
   nir_def *mesh_groups;

   /* 本组槽的起点（heap 起点 + 槽区起点 + 组号 × 槽大小）。 */
   nir_def *slot;

   /* 顶点号还原出的组、图元与角。 */
   nir_def *group;
   nir_def *prim;
   nir_def *corner;

   /* 槽头里的顶点数与图元数。 */
   nir_def *num_vertices;
   nir_def *num_primitives;

   /* 这一条顶点号对应的图元有没有效。 */
   nir_def *valid;

   /* 索引钳制后的顶点下标。 */
   nir_def *vertex;
};

/* 一条输出槽在程序里的次序与来源。光栅段按槽号升序写 varying，序号就是 base：
 * base 是 varying 表的下标，按 location 紧凑编号（pan_nir_fixup_rast_outputs 的
 * 取法相同）。 */
struct rast_slot {
   uint8_t location;
   bool primitive;
   uint8_t index;
};

/* 控制块里的一个 32 位字段：heap 起点 + 字段偏移。控制块在 heap 本体的起点，字段的
 * 次序与偏移由 panvk_mesh_plan.h 的 struct panvk_mesh_ctrl 唯一定义。 */
static nir_def *
ctrl_u32(nir_builder *b, nir_def *heap, size_t field_off)
{
   return nir_load_global(b, 1, 32, nir_iadd_imm(b, heap, field_off),
                          .align_mul = 4);
}

/* 本组槽内一个字节偏移的地址：heap 起点 + 槽区起点 + 组号 × 槽大小 [+ 下标 × 步长]
 * + 偏移。
 *
 * 组号是一批里的一维组号，不超过 65535；槽大小不超过约 36.9 KB，槽区起点不超过
 * heap 的大小，三者之和小于 2^32，所以这里的中间值按 32 位算，最后扩成 64 位地址。 */
static nir_def *
slot_address(nir_builder *b, const struct rast_state *st, nir_def *index,
             uint32_t index_stride_B, uint32_t off_B)
{
   nir_def *byte_off = nir_imul_imm(b, st->group, st->layout->slot_B);

   byte_off = nir_iadd(b, byte_off, st->slots_off);

   if (index != NULL)
      byte_off = nir_iadd(b, byte_off, nir_imul_imm(b, index, index_stride_B));

   byte_off = nir_iadd_imm(b, byte_off, off_B);

   return nir_iadd(b, st->heap, nir_u2u64(b, byte_off));
}

/* 顶点数数组第 index 项：一个 32 位字，数组从控制块的 vcount_off 起。 */
static nir_def *
vcount_address(nir_builder *b, const struct rast_state *st, nir_def *index)
{
   nir_def *byte_off =
      nir_iadd(b, st->vcount_off, nir_imul_imm(b, index, 4));

   return nir_iadd(b, st->heap, nir_u2u64(b, byte_off));
}

/* 顶点号 v 所在组的二分查找：在本批各组的累计顶点数（包含本组的累计值）上找累计值
 * 大于 v 的第一组，返回组号。
 *
 * 判定与 panvk_mesh_find_first_greater 相同：中项的累计值大于 v 时把上界移到中项，
 * 否则把下界移到中项之后。上下界放进循环头部的 phi，循环写成 nir_loop；一批不超过
 * 65535 组，最多 16 轮。
 *
 * 上界取 mesh_groups - 1。控制块写入 0 时（没有网格组，光栅段不会被派发）上下界都在
 * 0，循环直接结束，不会读到顶点数数组之外。 */
static nir_def *
find_group(nir_builder *b, struct rast_state *st, nir_def *v)
{
   nir_def *hi_init =
      nir_iadd_imm(b, nir_umax_imm(b, st->mesh_groups, 1), -1);
   nir_def *lo_init = nir_imm_int(b, 0);

   /* 上下界放进循环头部的 phi。初值与回边的来源在循环建好之后按循环在控制流里
    * 的位置补上。 */
   nir_phi_instr *lo_phi = nir_phi_instr_create(b->shader);
   nir_def_init(&lo_phi->instr, &lo_phi->def, 1, 32);

   nir_phi_instr *hi_phi = nir_phi_instr_create(b->shader);
   nir_def_init(&hi_phi->instr, &hi_phi->def, 1, 32);

   nir_def *next_lo = NULL;
   nir_def *next_hi = NULL;

   nir_loop *loop = nir_push_loop(b);
   {
      nir_def *lo = &lo_phi->def;
      nir_def *hi = &hi_phi->def;

      /* 上下界重合时就是要找的组。 */
      nir_break_if(b, nir_uge(b, lo, hi));

      nir_def *mid = nir_ushr_imm(b, nir_iadd(b, lo, hi), 1);
      nir_def *count = nir_load_global(b, 1, 32, vcount_address(b, st, mid),
                                       .align_mul = 4);
      nir_def *greater = nir_ult(b, v, count);

      next_lo = nir_bcsel(b, greater, lo, nir_iadd_imm(b, mid, 1));
      next_hi = nir_bcsel(b, greater, mid, hi);
   }

   nir_pop_loop(b, loop);

   /* 两个 phi 放在循环体的第一块：初值从前一块进，回边的来源是循环体的最后一块。
    * 插完把游标放回循环之后，本地号与槽地址都不在循环里。 */
   nir_block *header = nir_loop_first_block(loop);
   nir_block *back_edge = nir_loop_last_block(loop);
   nir_block *preheader = nir_cf_node_as_block(nir_cf_node_prev(&loop->cf_node));

   nir_phi_instr_add_src(lo_phi, preheader, lo_init);
   nir_phi_instr_add_src(hi_phi, preheader, hi_init);
   nir_phi_instr_add_src(lo_phi, back_edge, next_lo);
   nir_phi_instr_add_src(hi_phi, back_edge, next_hi);

   nir_cursor after_loop = b->cursor;

   b->cursor = nir_before_block(header);
   nir_builder_instr_insert(b, &lo_phi->instr);
   b->cursor = nir_after_instr(&lo_phi->instr);
   nir_builder_instr_insert(b, &hi_phi->instr);

   b->cursor = after_loop;

   return &lo_phi->def;
}

/* 把两侧的输出槽按槽号升序合并。同一侧的槽已经按槽号升序（panvk_mesh_layout.h 的
 * 掩码遍历），并且同一个 location 只可能出现在一侧。 */
static unsigned
collect_slots(const struct panvk_mesh_layout *layout, struct rast_slot *slots)
{
   unsigned n = 0;
   unsigned vi = 0, pi = 0;

   while (vi < layout->vtx_slot_count || pi < layout->prim_slot_count) {
      if (pi == layout->prim_slot_count ||
          (vi < layout->vtx_slot_count &&
           layout->vtx_slots[vi] < layout->prim_slots[pi])) {
         slots[n++] = (struct rast_slot){
            .location = layout->vtx_slots[vi],
            .primitive = false,
            .index = (uint8_t)vi,
         };
         vi++;
      } else {
         slots[n++] = (struct rast_slot){
            .location = layout->prim_slots[pi],
            .primitive = true,
            .index = (uint8_t)pi,
         };
         pi++;
      }
   }

   return n;
}

/* 只写第 0 个分量的槽：图元号、层号、视口号、视口索引与点大小。前四个在硬件上是
 * 单独取的标量；点大小只取一个值（pan_nir_passthrough_vertex 的标量集合相同）。 */
static bool
scalar_output_location(unsigned location)
{
   return location == VARYING_SLOT_PRIMITIVE_ID ||
          location == VARYING_SLOT_LAYER ||
          location == VARYING_SLOT_VIEWPORT ||
          location == VARYING_SLOT_VIEW_INDEX ||
          location == VARYING_SLOT_PSIZ;
}

/* store_output 的 src_type 只能取 varying 表认得的四种（pan_nir_collect_varyings 的
 * varying_format）：32 位浮点、32 位无符号、16 位浮点、16 位无符号。布局记下的有符号
 * 整数按无符号写，位模式不变。 */
static nir_alu_type
rast_output_type(nir_alu_type type, bool is_16bit)
{
   if (nir_alu_type_get_base_type(type) == nir_type_float)
      return is_16bit ? nir_type_float16 : nir_type_float32;

   return is_16bit ? nir_type_uint16 : nir_type_uint32;
}

/* 16 位的槽按 32 位读、取低 16 位还原成原值的位模式：主段写内存时做了零扩展，浮点
 * 16 位同样只扩位模式。 */
static nir_def *
narrow_16bit(nir_builder *b, nir_def *vec4)
{
   nir_def *comp[4];

   for (unsigned i = 0; i < 4; i++)
      comp[i] = nir_u2u16(b, nir_channel(b, vec4, i));

   return nir_vec4(b, comp[0], comp[1], comp[2], comp[3]);
}

/* 写一条 varying。写什么分量由调用方决定；base 与 num_slots 是 varying 表要的两项。
 * view 为负时写不分视图的 store_output；否则写视图 view 的 store_per_view_output
 * （多视图渲染，见 panvk_nir_build_mesh_rast 的说明）。view 是绝对视图号：panfrost
 * 的编译选项不设 compact_view_index，后端按"视图号 × 步长"定这一份在 FIFO 里的
 * 位置（bifrost_compile.c 的 bi_emit_store_vary）。 */
static void
store_varying(nir_builder *b, unsigned location, unsigned base, nir_def *value,
              nir_alu_type type, unsigned write_mask, int view)
{
   const nir_io_semantics sem = {
      .location = location,
      .num_slots = 1,
   };

   if (view < 0) {
      nir_store_output(b, value, nir_imm_int(b, 0), .io_semantics = sem,
                       .base = base, .src_type = type, .write_mask = write_mask);
   } else {
      nir_store_per_view_output(b, value, nir_imm_int(b, view),
                                nir_imm_int(b, 0), .io_semantics = sem,
                                .base = base, .src_type = type,
                                .write_mask = write_mask);
   }
}

/* 没有位置槽时补的 NaN 位置：硬件顶点阶段的位置 FIFO 没有合法写时 tiler 报
 * DATA_INVALID_FAULT（pan_nir_passthrough_gs 的注释记录了这一点），而 NaN 位置被
 * 光栅化器丢弃，一个图元都不产生。 */
static void
store_nan_position(nir_builder *b, int view)
{
   store_varying(b, VARYING_SLOT_POS, 0,
                 nir_imm_vec4(b, NAN, NAN, NAN, NAN), nir_type_float32, 0xf,
                 view);
}

nir_shader *
panvk_nir_build_mesh_rast(const struct panvk_mesh_layout *layout,
                          const struct nir_shader_compiler_options *options,
                          const struct panvk_mesh_sysval_loader *loader,
                          uint32_t view_mask, const char *name)
{
   assert(layout->slot_B != 0);
   assert(layout->prim_verts >= 1 && layout->prim_verts <= 3);
   assert(loader != NULL && loader->load != NULL);

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_VERTEX, options, "%s", name);
   nir_shader *s = b.shader;

   struct rast_state st = {
      .layout = layout,
   };

   /* 输出集合是每顶点槽 | 每图元槽（不含索引与剔除位两个槽）。 */
   uint64_t outputs = 0;

   for (unsigned i = 0; i < layout->vtx_slot_count; i++)
      outputs |= BITFIELD64_BIT(layout->vtx_slots[i]);

   for (unsigned i = 0; i < layout->prim_slot_count; i++)
      outputs |= BITFIELD64_BIT(layout->prim_slots[i]);

   const bool has_position = (outputs & VARYING_BIT_POS) != 0;

   if (!has_position)
      outputs |= VARYING_BIT_POS;

   s->info.outputs_written = outputs;

   /* 多视图渲染：每个输出按视图各写一份，与普通顶点着色器经 nir_lower_multiview
    * （allowed_per_view_outputs 取全部）之后的形状相同。 */
   if (view_mask != 0) {
      s->info.view_mask = view_mask;
      s->info.per_view_outputs = outputs;
   }

   /* heap 描述符单元的 base 字段保存 heap 本体的起点，命令流在执行时补写。 */
   nir_def *cell =
      loader->load(&b, PANVK_MESH_SYSVAL_HEAP_CELL, 64, loader->data);

   st.heap = nir_load_global(
      &b, 1, 64, nir_iadd_imm(&b, cell, offsetof(struct poly_heap, base)),
      .align_mul = 8);

   /* 槽区与顶点数数组的起点随有无任务段与 payload 大小变化，本批组数也随之变化，
    * 都由命令流在每一批之前写进控制块。 */
   st.slots_off =
      ctrl_u32(&b, st.heap, offsetof(struct panvk_mesh_ctrl, slots_off));
   st.vcount_off =
      ctrl_u32(&b, st.heap, offsetof(struct panvk_mesh_ctrl, vcount_off));
   st.mesh_groups =
      ctrl_u32(&b, st.heap, offsetof(struct panvk_mesh_ctrl, mesh_groups));

   /* 顶点号还原成组、图元与角：先查组，再由本地号拆图元与角。除数取常数而不经
    * nir_udiv_imm、nir_umod_imm：后两个会把 2 的幂的除数折成移位与掩码，单测要能
    * 直接看到 k 的取值。算术相同。 */
   const uint32_t prim_verts = layout->prim_verts;
   nir_def *vertex_id = nir_load_vertex_id(&b);

   st.group = find_group(&b, &st, vertex_id);

   /* 前一组（第 g - 1 组）的累计值。g 为 0 时读第 0 组再把值丢掉，省一条分支。 */
   nir_def *prev_index =
      nir_iadd_imm(&b, nir_umax_imm(&b, st.group, 1), -1);
   nir_def *prev_count =
      nir_load_global(&b, 1, 32, vcount_address(&b, &st, prev_index),
                      .align_mul = 4);
   nir_def *local = nir_isub(
      &b, vertex_id,
      nir_bcsel(&b, nir_ieq_imm(&b, st.group, 0), nir_imm_int(&b, 0),
                prev_count));

   st.prim = nir_udiv(&b, local, nir_imm_int(&b, prim_verts));
   st.corner = prim_verts == 1
                  ? nir_imm_int(&b, 0)
                  : nir_umod(&b, local, nir_imm_int(&b, prim_verts));

   const uint32_t prim_stride_B = layout->prim_stride_B;

   st.slot = slot_address(&b, &st, NULL, 0, 0);

   /* 槽头：第 0 字顶点数、第 1 字图元数；一个字 4 字节。 */
   st.num_vertices = nir_load_global(&b, 1, 32, st.slot, .align_mul = 4);
   st.num_primitives = nir_load_global(
      &b, 1, 32, nir_iadd_imm(&b, st.slot, 4), .align_mul = 4);

   /* 图元有效 = p < min(图元数, P) 且顶点数非 0 且剔除位为 0。 */
   nir_def *primitive_limit = nir_umin(
      &b, st.num_primitives, nir_imm_int(&b, layout->max_primitives));
   nir_def *cull_addr = nir_iadd(
      &b, st.slot,
      nir_u2u64(&b,
                nir_iadd_imm(&b, nir_imul_imm(&b, st.prim, prim_stride_B),
                             panvk_mesh_prim_cull_offset(layout, 0))));
   nir_def *culled = nir_load_global(&b, 1, 32, cull_addr, .align_mul = 4);

   st.valid = nir_iand(
      &b,
      nir_ult(&b, st.prim, primitive_limit),
      nir_iand(&b, nir_ine(&b, st.num_vertices, nir_imm_int(&b, 0)),
               nir_ieq(&b, culled, nir_imm_int(&b, 0))));

   /* 本角的顶点下标：索引槽里第 corner 个字，越界钳到最后一个顶点。 */
   nir_def *index_addr = nir_iadd(
      &b, st.slot,
      nir_u2u64(
         &b,
         nir_iadd(
            &b,
            nir_iadd_imm(&b, nir_imul_imm(&b, st.prim, prim_stride_B),
                         panvk_mesh_prim_index_offset(layout, 0)),
            nir_imul_imm(&b, st.corner, 4))));
   nir_def *index = nir_load_global(&b, 1, 32, index_addr, .align_mul = 4);

   st.vertex = nir_umin(&b, index, nir_imm_int(&b, layout->max_vertices - 1));

   struct rast_slot slots[2 * PANVK_MESH_MAX_SLOTS];
   const unsigned slot_count = collect_slots(layout, slots);

   /* 补 NaN 位置占 base 0，其余槽的 base 后移一位。 */
   const unsigned base_shift = has_position ? 0 : 1;

   /* 多视图渲染：命令流按视图掩码的每一位重放整次绘制（网格段可以按视图号输出不同的
    * 图元），每一遍在控制块的 view_index 写这一遍的视图号；分块器每一遍都按整个掩码
    * 取每个视图的那一份位置。所以位置只在视图号等于这一遍时取槽里的值，其余视图写到
    * 裁剪体之外，同一个图元不会在别的视图里再画一次。 */
   nir_def *pass_view = NULL;

   if (view_mask != 0)
      pass_view =
         ctrl_u32(&b, st.heap, offsetof(struct panvk_mesh_ctrl, view_index));

   if (!has_position) {
      if (view_mask == 0) {
         store_nan_position(&b, -1);
      } else {
         u_foreach_bit(view, view_mask)
            store_nan_position(&b, (int)view);
      }
   }

   for (unsigned i = 0; i < slot_count; i++) {
      const struct rast_slot slot = slots[i];
      const bool primitive = slot.primitive;
      const unsigned sidx = slot.index;

      /* 每顶点槽从钳制后的顶点读、每图元槽从图元 p 读。 */
      nir_def *index_src = primitive ? st.prim : st.vertex;
      const uint32_t stride = primitive ? prim_stride_B : layout->vtx_stride_B;
      const uint32_t off = primitive
                              ? panvk_mesh_prim_offset(layout, 0, sidx)
                              : panvk_mesh_vtx_offset(layout, 0, sidx);
      nir_def *addr = slot_address(&b, &st, index_src, stride, off);
      nir_def *raw = nir_load_global(&b, 4, 32, addr, .align_mul = 4);

      const nir_alu_type layout_type = primitive
                                          ? layout->prim_types[sidx]
                                          : layout->vtx_types[sidx];
      const uint32_t io16_mask = primitive ? layout->prim_io16_mask
                                           : layout->vtx_io16_mask;
      const bool is_16bit = (io16_mask & (1u << sidx)) != 0;

      const unsigned location = slot.location;
      nir_def *value;
      nir_alu_type type;
      unsigned write_mask;

      if (location == VARYING_SLOT_POS) {
         /* 无效时三个角都放到 x > w 之外，任何拓扑都不产生片元。 */
         value = nir_bcsel(&b, st.valid, raw,
                           nir_imm_vec4(&b, 2.0f, 2.0f, 2.0f, 1.0f));
         type = nir_type_float32;
         write_mask = 0xf;
      } else if (location == VARYING_SLOT_PSIZ) {
         value = nir_bcsel(&b, st.valid, nir_channel(&b, raw, 0),
                           nir_imm_float(&b, 1.0f));
         type = nir_type_float32;
         write_mask = 0x1;
      } else if (scalar_output_location(location)) {
         value = nir_channel(&b, raw, 0);
         type = nir_type_uint32;
         write_mask = 0x1;
      } else if (is_16bit) {
         value = narrow_16bit(&b, raw);
         type = rast_output_type(layout_type, true);
         write_mask = 0xf;
      } else {
         value = raw;
         type = rast_output_type(layout_type, false);
         write_mask = 0xf;
      }

      if (view_mask == 0) {
         store_varying(&b, location, i + base_shift, value, type, write_mask,
                       -1);
         continue;
      }

      u_foreach_bit(view, view_mask) {
         nir_def *view_value = value;

         if (location == VARYING_SLOT_POS) {
            nir_def *keep =
               nir_iand(&b, st.valid, nir_ieq_imm(&b, pass_view, view));

            view_value = nir_bcsel(&b, keep, raw,
                                   nir_imm_vec4(&b, 2.0f, 2.0f, 2.0f, 1.0f));
         }

         store_varying(&b, location, i + base_shift, view_value, type,
                       write_mask, (int)view);
      }
   }

   nir_validate_shader(s, "after building the mesh raster segment");

   return s;
}
