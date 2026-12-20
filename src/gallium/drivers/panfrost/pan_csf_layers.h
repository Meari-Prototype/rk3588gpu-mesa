/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 分层渲染的两段命令流循环，pan_csf.c 与主机单测 pan_csf_layers_test.c 共用：
 *   - pan_csf_run_idvs_per_td：一次绘制按 tiler 描述符逐个发 RUN_IDVS；
 *   - pan_csf_finish_fragment_per_td：片元作业末尾按 tiler 描述符逐个交还已完成的
 *     堆块链。
 *
 * tiler 描述符每 8 层一个，个数由 pan_viewport_array.h 的 pan_layer_td_count 算出，
 * 在内存里连续排，每个 pan_size(TILER_CONTEXT) 字节。只有一个描述符时两段都只发
 * 一次，命令流与不分层时逐条相同。
 *
 * 包含本文件之前要定义 PAN_ARCH（10 起，cs_builder.h 的要求）。
 */
// 文档：D11-OPT-VPRT

#ifndef PAN_CSF_LAYERS_H
#define PAN_CSF_LAYERS_H

#include "genxml/cs_builder.h"

/* 两段循环的计数寄存器。
 *
 * 不能落在 RUN_IDVS 的 staging 寄存器里：RUN_IDVS 发出时从 staging 寄存器取着色器
 * 程序描述符、资源表、tiler 描述符等地址（v10 是 r0～r60，v12 起到 r65，见 genxml
 * 的 IDVS SR）。其中 r16～r17 是位置着色器的程序描述符地址（VERTEX_POS_SPD）：计数
 * 写进 r17 时，这个地址的高 32 位变成描述符个数，GPU 取程序描述符时读到未映射的
 * 地址，MMU 报读访问的转换错误，整个上下文按致命错误处理。
 *
 * 也不能与跨这两段存活的寄存器重叠：间接绘制循环的参数地址 r64～r65、计数 r66 与
 * 绘制号 r67（pan_csf.c 的 csf_launch_draw_indirect_args 与 csf_emit_draw_id_register），
 * tiler OOM 上下文 r76～r77（pan_csf.c 的 TILER_OOM_CTX_REG），片元作业末尾借用的
 * r86～r91（pan_csf_finish_fragment_per_td）。 */
#define PAN_CSF_LAYER_LOOP_REG 68

#if PAN_ARCH >= 12
static_assert(PAN_CSF_LAYER_LOOP_REG > MALI_IDVS_SR_OQ + 1,
              "layer loop counter must not alias an IDVS staging register");
#else
static_assert(PAN_CSF_LAYER_LOOP_REG > MALI_IDVS_SR_PRIMITIVE_SIZE + 1,
              "layer loop counter must not alias an IDVS staging register");
#endif

static inline void
pan_csf_emit_run_idvs(struct cs_builder *b, uint32_t flags_override,
                      struct cs_index drawid)
{
#if PAN_ARCH >= 12
   cs_run_idvs2(b, flags_override, true, drawid, MALI_IDVS_SHADING_MODE_EARLY);
#else
   cs_run_idvs(b, flags_override, true, cs_shader_res_sel(0, 0, 1, 0),
               cs_shader_res_sel(2, 2, 2, 0), drawid);
#endif
}

/* 一次绘制按 tiler 描述符逐个发 RUN_IDVS。调用前 staging 寄存器已按本次绘制填好，
 * TILER_CTX 指向第一个描述符。第 i 次发之前 TILER_CTX 指向第 i 个描述符；发完拨回
 * 第一个，间接绘制的循环体下一次迭代还要用。只有一个描述符时只发一次。 */
static inline void
pan_csf_run_idvs_per_td(struct cs_builder *b, unsigned td_count,
                        uint32_t flags_override, struct cs_index drawid)
{
   if (td_count <= 1) {
      pan_csf_emit_run_idvs(b, flags_override, drawid);
      return;
   }

   struct cs_index counter = cs_reg32(b, PAN_CSF_LAYER_LOOP_REG);
   struct cs_index tiler_ctx = cs_sr_reg64(b, IDVS, TILER_CTX);

   cs_move32_to(b, counter, td_count);
   cs_while(b, MALI_CS_CONDITION_GREATER, counter) {
      pan_csf_emit_run_idvs(b, flags_override, drawid);
      cs_add32(b, counter, counter, -1);
      cs_add64(b, tiler_ctx, tiler_ctx, pan_size(TILER_CONTEXT));
   }

   cs_add64(b, tiler_ctx, tiler_ctx,
            -(int)(td_count * pan_size(TILER_CONTEXT)));
}

/* 片元作业末尾交还已完成的堆块链：每个 tiler 描述符第 40 字节起是这一份的
 * completed_top 与 completed_bottom。tiler_desc 是第一个描述符的 GPU 地址。只有一个
 * 描述符时交还一次并同时记片元完成；多个时逐个交还，最后记一次片元完成（同 PanVK
 * 的 td_count > 1 分支）。借用 r86～r91：片元作业之后本批没有绘制。 */
static inline void
pan_csf_finish_fragment_per_td(struct cs_builder *b, unsigned td_count,
                               uint64_t tiler_desc)
{
   struct cs_index completed = cs_reg_tuple(b, 86, 4);
   struct cs_index completed_top = cs_reg64(b, 86);
   struct cs_index completed_bottom = cs_reg64(b, 88);
   struct cs_index desc = cs_reg64(b, 90);

   cs_move64_to(b, desc, tiler_desc);

   if (td_count <= 1) {
      cs_load_to(b, completed, desc, BITFIELD_MASK(4), 40);
      cs_wait_slot(b, 0);
      cs_finish_fragment(b, true, completed_top, completed_bottom, cs_now());
      return;
   }

   struct cs_index counter = cs_reg32(b, PAN_CSF_LAYER_LOOP_REG);

   cs_move32_to(b, counter, td_count);
   cs_while(b, MALI_CS_CONDITION_GREATER, counter) {
      cs_load_to(b, completed, desc, BITFIELD_MASK(4), 40);
      cs_wait_slot(b, 0);
      cs_finish_fragment(b, false, completed_top, completed_bottom, cs_now());
      cs_add64(b, desc, desc, pan_size(TILER_CONTEXT));
      cs_add32(b, counter, counter, -1);
   }
   cs_frag_end(b, cs_now());
}


/* 按 OOM 次数选 FIRST / MIDDLE 表。计数在调用前已读入 counter；first_offset 与
 * middle_offset 是两张表在 OOM 上下文里的字节偏移。第一次调用取 FIRST，此后取
 * MIDDLE。 */
static inline void
pan_csf_oom_select_fbd_table(struct cs_builder *b, struct cs_index ctx,
                             struct cs_index counter, struct cs_index table,
                             uint32_t first_offset, uint32_t middle_offset)
{
   cs_if(b, MALI_CS_CONDITION_GREATER, counter) {
      cs_load64_to(b, table, ctx, middle_offset);
   }
   cs_else(b) {
      cs_load64_to(b, table, ctx, first_offset);
   }
}

/* 批尾片元作业选帧缓冲描述符：先装普通描述符，OOM 次数非 0 时改用 LAST。
 * last_fbd 是本次片元任务要用的那一份（分层批按层给出）。 */
static inline void
pan_csf_select_fragment_fbd(struct cs_builder *b, uint64_t normal_fbd,
                            struct cs_index oom_ctx, struct cs_index counter,
                            uint64_t last_fbd)
{
   struct cs_index fbd = cs_sr_reg64(b, FRAGMENT, FBD_POINTER);

   cs_move64_to(b, fbd, normal_fbd);
   cs_load32_to(b, counter, oom_ctx, 0);
   cs_wait_slot(b, 0);
   cs_if(b, MALI_CS_CONDITION_GREATER, counter) {
      cs_move64_to(b, fbd, last_fbd);
   }
}

/* OOM 异常处理程序第一段循环：逐层从表里取带标记的描述符指针装进 FBD_POINTER，
 * 发 RUN_FRAGMENT 并等片元完成。counter 与 table 寄存器作入参。只有一个描述符时
 * 两段都只发一次，命令流与不分层时逐条等价。 */
static inline void
pan_csf_oom_run_fragment_per_layer(struct cs_builder *b,
                                   struct cs_index counter,
                                   struct cs_index table)
{
   cs_while(b, MALI_CS_CONDITION_GREATER, counter) {
      cs_load64_to(b, cs_sr_reg64(b, FRAGMENT, FBD_POINTER), table, 0);
      cs_wait_slot(b, 0);
      cs_select_endpoint_sb(b, 3);
      cs_run_fragment(b, false, MALI_TILE_RENDER_ORDER_Z_ORDER);
      cs_wait_slot(b, 3);
      cs_add64(b, table, table, sizeof(uint64_t));
      cs_add32(b, counter, counter, -1);
   }
}

/* OOM 异常处理程序第二段循环：逐个 tiler 描述符交还已完成的堆块链（从偏移 40 读出
 * completed_top 与 completed_bottom，不记片元完成），再清第 0、40、48 字节，
 * 地址加 pan_size(TILER_CONTEXT)。counter、desc、completed_chunks 与 zero 寄存器作入参。 */
static inline void
pan_csf_oom_finish_fragment_per_td(struct cs_builder *b,
                                   struct cs_index counter,
                                   struct cs_index desc,
                                   struct cs_index completed_chunks,
                                   struct cs_index zero)
{
   assert(completed_chunks.size == 4);
   struct cs_index completed_top = cs_reg64(b, completed_chunks.reg);
   struct cs_index completed_bottom = cs_reg64(b, completed_chunks.reg + 2);

   cs_while(b, MALI_CS_CONDITION_GREATER, counter) {
      cs_load_to(b, completed_chunks, desc, BITFIELD_MASK(4), 10 * 4);
      cs_wait_slot(b, 0);
      cs_finish_fragment(b, false, completed_top, completed_bottom, cs_now());
      cs_store64(b, zero, desc, 0);
      cs_store64(b, zero, desc, 10 * 4);
      cs_store64(b, zero, desc, 12 * 4);
      cs_add64(b, desc, desc, pan_size(TILER_CONTEXT));
      cs_add32(b, counter, counter, -1);
   }
}

#endif /* PAN_CSF_LAYERS_H */
