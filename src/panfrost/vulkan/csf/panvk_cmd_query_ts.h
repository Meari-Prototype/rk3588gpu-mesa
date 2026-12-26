/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-CMD-QUERY

/*
 * 时间戳查询写到哪些子队列的换算（纯函数，主机单测直接调用，
 * tests/panvk_query_ts_mask_test.c）。
 *
 * 原来的换算在 panvk_vX_cmd_query.c 里：TOP_OF_PIPE 与 BOTTOM_OF_PIPE 固定写
 * "一条图形子队列 + 计算子队列"两条，不管图形子队列这次有没有命令。只有计算派发的
 * 命令缓冲（llama.cpp、ncnn 这类推理）每次写时间戳都把一条时间戳命令塞进空的图形
 * 构建器，于是提交时平白多出两条流：group_submit_hwq 按流放提交包，两条空流各拆
 * 一次提交，每帧多两次提交与两次信号。
 *
 * 现在把"图形子队列这一次有没有有效流"作为输入：没有时特殊阶段只写计算子队列。
 * 判据在 panvk_vX_cmd_query.c 的 panvk_cmd_timestamp_gfx_streams：读现有命令流与
 * 段表，加上命令缓冲状态里"录过真正的图形工作"（state.has_gfx_work）与"实际写过
 * 时间戳的子队列"（state.ts_written_sq_mask）两个标记。时间戳语义不变：写进计算流
 * 的那条命令位置与原来相同，同一次写仍是同一 stage 的有效读数；图形阶段落到它
 * 自己的子队列，与原来逐位相同。
 *
 * 本文件里的判据都是纯函数（只看入参的布尔与掩码），主机单测直接调用它们并驱动
 * 真实的 cs_builder 走一遍"清零 → 写时间戳 → 收尾"，核对哪条子队列出了流、
 * 存落在哪几个报告槽上（tests/panvk_query_ts_mask_test.c）。
 */

#ifndef PANVK_CMD_QUERY_TS_H
#define PANVK_CMD_QUERY_TS_H

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>

#include "panvk_cmd_buffer.h"
#include "panvk_cmd_ts.h"

/* 一个 stage 对应哪些子队列的掩码（bit = enum panvk_subqueue_id）。
 *
 * stage 必须恰好一位。gfx_streams 为 false 表示这一次写之前两条图形子队列都没有
 * 有效流（构建器空、没有图形段、不在渲染通道里）：TOP_OF_PIPE 与 BOTTOM_OF_PIPE
 * 只写计算子队列。计算子队列同时是查询信息子队列（PANVK_QUERY_TS_INFO_SUBQUEUE），
 * 报告槽位与信息字都还写在它上面，copy 侧按信息字里的掩码取读数。 */
static inline uint32_t
panvk_stage_to_timestamp_subqueue_mask(VkPipelineStageFlags2 stage,
                                       bool gfx_streams)
{
   assert(util_bitcount64(stage) == 1);

   /* 特殊阶段：原来是"两条图形子队列之一 + 计算"，图形子队列没有有效流时只留计算 */
   if (stage == VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT) {
      return BITFIELD_BIT(PANVK_SUBQUEUE_COMPUTE) |
             (gfx_streams ? BITFIELD_BIT(PANVK_SUBQUEUE_VERTEX_TILER) : 0);
   }

   if (stage == VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT) {
      return BITFIELD_BIT(PANVK_SUBQUEUE_COMPUTE) |
             (gfx_streams ? BITFIELD_BIT(PANVK_SUBQUEUE_FRAGMENT) : 0);
   }

   /* 主机侧的时间戳落到计算子队列，不干扰绘制（原注释：map host to something） */
   if (stage == VK_PIPELINE_STAGE_2_HOST_BIT)
      return BITFIELD_BIT(PANVK_SUBQUEUE_COMPUTE);

   uint32_t result = vk_stages_to_subqueue_mask(stage, SYNC_SCOPE_FIRST);

   /* 其余阶段至少要落到一条子队列 */
   assert(util_bitcount(result) > 0);

   return result;
}

/* 这一次写之前，两条图形子队列有没有有效流。判据由录制期现成的三份信息加一个
 * 显式标记给出：
 *
 *   has_gfx_work     本命令缓冲录过真正的图形工作（绘制、渲染通道、blit/clear/
 *                    图形 copy，或执行过含图形工作的次级命令缓冲）；
 *   in_render_ctx    正在渲染通道里，或继承了渲染上下文；
 *   has_gfx_segment  段表里有落在图形子队列的段；
 *   nonempty_sq_mask 两条图形子队列里已经录过命令的那些位。
 *
 * 纯计算命令缓冲四条都不成立：查询清零只落计算子队列，TRANSFER→COMPUTE 之类
 * 屏障的源侧等待也只留在录过命令的子队列上（csf/panvk_vX_cmd_buffer.c 的
 * add_execution_dependency），所以这里为假，特殊阶段只写计算子队列。
 */
static inline bool
panvk_timestamp_query_gfx_streams(bool has_gfx_work, bool in_render_ctx,
                                  bool has_gfx_segment, uint32_t nonempty_sq_mask)
{
   if (has_gfx_work || in_render_ctx || has_gfx_segment)
      return true;

   return (nonempty_sq_mask & (BITFIELD_BIT(PANVK_SUBQUEUE_VERTEX_TILER) |
                              BITFIELD_BIT(PANVK_SUBQUEUE_FRAGMENT))) != 0;
}

/* 时间戳查询清零要清哪些子队列的报告槽。两条图形子队列没有有效流时只在信息
 * 子队列（计算）上清：一条流清完整条查询的全部 PANVK_SUBQUEUE_COUNT+1 个槽
 * （含 ts_info）。有图形工作时每条子队列清自己那一个槽，信息子队列顺带清 ts_info
 * （与改动前逐位相同）。 */
static inline uint32_t
panvk_timestamp_reset_subqueue_mask(bool gfx_streams)
{
   return gfx_streams ? BITFIELD_MASK(PANVK_SUBQUEUE_COUNT)
                      : BITFIELD_BIT(PANVK_QUERY_TS_INFO_SUBQUEUE);
}

/* 报告槽在计算流上清完之后，哪些图形子队列在写时间戳之前要先等这道清零落地。
 * 两条子队列同在一个提交的不同包里跑，图形流的存可能被计算流的清零盖掉；同一条
 * 流上的次序由命令流保证，不需要这道等待。 */
static inline uint32_t
panvk_timestamp_reset_fence_subqueue_mask(void)
{
   return BITFIELD_MASK(PANVK_SUBQUEUE_COUNT) &
          ~BITFIELD_BIT(PANVK_QUERY_TS_INFO_SUBQUEUE);
}

/* 每个报告槽（struct panvk_query_report）8 字节，见 panvk_query_pool.h 的
 * static_assert。 */
#define PANVK_QUERY_TS_REPORT_SLOT_BYTES 8u

/* 时间戳查询清零在一条子队列上覆盖的报告槽：从 offset 字节起、words 个 32 位字。
 *   gfx_streams：每条子队列清自己那一个槽（8 字节）；信息子队列顺带清 ts_info
 *                （计算报告 + ts_info，16 字节，与改动前同一处同一宽度）。
 *   纯计算（两条图形子队列都没有有效流）：只有信息子队列一条流，从记录起点清完整
 *                条查询的 PANVK_SUBQUEUE_COUNT+1 个槽（含 ts_info），一次存写完。 */
static inline uint32_t
panvk_timestamp_reset_offset(bool gfx_streams, uint32_t sq)
{
   return gfx_streams ? sq * PANVK_QUERY_TS_REPORT_SLOT_BYTES : 0;
}

static inline uint32_t
panvk_timestamp_reset_words(bool gfx_streams, uint32_t sq)
{
   if (gfx_streams)
      return sq == PANVK_QUERY_TS_INFO_SUBQUEUE ? 4 : 2;

   return (PANVK_SUBQUEUE_COUNT + 1) * 2;
}

/* 收尾（finish_queries）要等哪些子队列：只有本命令缓冲（含它执行的次级命令缓冲）
 * 确实在非信息子队列上写过时间戳的那些。返回 0 表示不必发射屏障：没写过的子队列
 * 上没有本命令缓冲的存，等它的进度号只会凭空造出一条空流。 */
static inline uint32_t
panvk_query_ts_finish_wait_subqueue_mask(uint32_t ts_written_sq_mask)
{
   return ts_written_sq_mask & ~BITFIELD_BIT(PANVK_QUERY_TS_INFO_SUBQUEUE);
}

/* 下面三个判据的 force 是命令缓冲的三流模式（state.force_all_streams，D3D12 的
 * Blt 呈现置它）：为真时三者都回到"每个命令缓冲固定三条流"的取值——收尾照发、
 * 源侧全留、不推迟。为假时与加这个参数之前逐位相同。 */

/* finish_cs 要不要为这条子队列发收尾指令。构建器空、段表里也没有切到它上面的段
 * 时整条不出流：收尾自己的等待、错误检查与刷缓存会把一条什么也不做的流送进提交。
 * cs_end 之后 cs_is_empty 仍为真表示这条流从来没录过命令。三流模式下照发。 */
static inline bool
panvk_cs_stream_needs_end(bool builder_is_empty, bool has_segment, bool force)
{
   return force || !builder_is_empty || has_segment;
}

/* 屏障源侧等待要留哪些子队列。narrow 为真（整条命令缓冲没有图形工作）时只留本
 * 命令缓冲确实录过命令的子队列；为假时全留（与改动前逐位相同，跨命令缓冲的图像
 * 与渲染通道 TRANSFER 同步照原样发）。三流模式下全留。 */
static inline uint32_t
panvk_barrier_src_subqueue_gate(bool narrow, uint32_t live_sq_mask, bool force)
{
   return narrow && !force ? live_sq_mask : BITFIELD_MASK(PANVK_SUBQUEUE_COUNT);
}

/* 屏障的目标子队列能不能把等待/刷缓存推迟到它第一次录真实工作之前：构造器还空、
 * 没有落在它上面的段、并且不是次级命令缓冲（次级由主命令缓冲 cs_call，执行边界上
 * 不跨命令缓冲搬 pending）。推迟时这条流保持 0 指令。三流模式下不推迟：命令缓冲
 * 之后还有不属于它的工作（内核写的 Blt）接在 VT 流后面消费这些等待。 */
static inline bool
panvk_barrier_dst_can_defer(bool builder_is_empty, bool has_segment,
                            bool is_secondary, bool force)
{
   return !force && !is_secondary && builder_is_empty && !has_segment;
}

/* 段表里有没有落在这一子队列上的段。段占据独立流，即使根块为空也不算空流。 */
static inline bool
panvk_cmdbuf_subqueue_has_segment(const struct panvk_cmd_buffer *cmdbuf,
                                  uint32_t subqueue)
{
   const unsigned nsegs = panvk_cmdbuf_segment_stream_count(cmdbuf);
   const struct panvk_cs_segment *segs = cmdbuf->segments.data;

   for (unsigned s = 0; s < nsegs; s++) {
      if (segs[s].subqueue == subqueue)
         return true;
   }

   return false;
}

/* 时间戳结果复制之前，这一子队列在本命令缓冲上有没有需要等的源工作：
 * 根块非空、段表里有它的段，或还挂着未冲刷的屏障等待/缓存刷新/进度同步。
 * 次级命令缓冲里空着的 VT/FRAG 不会被 emit_barrier 推迟
 * （panvk_barrier_dst_can_defer 对次级返回 false），复制若无条件把它们设为
 * 等待源，emit_barrier 会给空流写 cs_wait_slots 与 sync64_add，把两条空流凭空
 * 变成非空流。只有真在上面有工作或待处理同步的 VT/FRAG 才需要等；空且无段、
 * 无待处理同步的子队列不写任何指令。跨命令缓冲写进报告槽的时间戳由提交边界与
 * finish_queries 链保证可见。 */
static inline bool
panvk_timestamp_copy_source_active(struct panvk_cmd_buffer *cmdbuf,
                                   uint32_t subqueue)
{
   struct panvk_cs_state *cs_state = &cmdbuf->state.cs[subqueue];

   if (!cs_is_empty(&cs_state->builder))
      return true;

   if (panvk_cmdbuf_subqueue_has_segment(cmdbuf, subqueue))
      return true;

   if (cs_state->pending_wait_subqueue_mask ||
       !panvk_cache_flush_is_nop(&cs_state->pending_cache_flush))
      return true;

   for (uint32_t j = 0; j < PANVK_SUBQUEUE_COUNT; j++) {
      if (cs_state->pending_progress_sync[j])
         return true;
   }

   return false;
}

/* 暂存等待的掩码合并。自己等自己没有意义（那条流上没有先前的本命令缓冲工作），
 * 去掉目标自己的那一位。 */
static inline uint32_t
panvk_pending_wait_merge(uint32_t pending_mask, uint32_t wait_mask,
                         uint32_t dst_subqueue)
{
   return pending_mask |
          (wait_mask & ~BITFIELD_BIT(dst_subqueue) &
           BITFIELD_MASK(PANVK_SUBQUEUE_COUNT));
}

/* 两份缓存刷新要求的合并：L2/LSC/其它只读 L1 的模式位按位或（enum 值本身就是
 * 位组合：NONE=0、CLEAN、INVALIDATE、CLEAN_AND_INVALIDATE）。 */
static inline struct panvk_cache_flush_info
panvk_cache_flush_merge(struct panvk_cache_flush_info a,
                        struct panvk_cache_flush_info b)
{
   return (struct panvk_cache_flush_info){
      .l2 = (enum mali_cs_flush_mode)(a.l2 | b.l2),
      .lsc = (enum mali_cs_flush_mode)(a.lsc | b.lsc),
      .others = (enum mali_cs_other_flush_mode)(a.others | b.others),
   };
}

/* 管线统计查询池只有 COMPUTE_SHADER_INVOCATIONS_BIT 时整条查询都在计算子队列上
 * 闭环（清零、派发时计数、置可用、复制），不动空 VT/FRAG 流。 */
static inline bool
panvk_stats_query_is_compute_only(VkQueryPipelineStatisticFlags flags)
{
   return flags == VK_QUERY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS_BIT;
}

/* flush_sync_points 要不要往这条子队列写进度号增量：空且没有段的流不进提交，写了
 * 会把一条什么也不做的流凭空造出来。增量留在 pending_progress_sync 里等这条流下次
 * 启用时补，命令缓冲结束时仍空则随状态作废。 */
static inline bool
panvk_sync_point_stream_needs_flush(bool builder_is_empty, bool has_segment)
{
   return !builder_is_empty || has_segment;
}

/* rk3588gpu-win：队列级的进度号基准账本。硬件每个子队列的进度号寄存器是本地基准，
 * 只在该硬件子队列真正执行流时被流里的 ADD_IMM64 推进。纯计算命令缓冲不提交空
 * VT/FRAG 流，它们的寄存器因此落后于 syncobjs 的实际序号。
 *
 * deficit[i][j] = 队列上源 j 的 sync64_add 实际累计条数，减去已经写进硬件子队列 i
 * 进度号寄存器的条数。每条子队列 i 在下次要出流之前，若这一行非零，就把它写成一条
 * 只含 ADD_IMM64 的 prelude 流排在所有流前面（cfg 容量足够），执行完这条流 i 的
 * 进度号基准追上 syncobjs；之后本命令缓冲的流再按原样更新。 */
static inline void
panvk_queue_progress_init(struct panvk_queue_progress *p)
{
   memset(p, 0, sizeof(*p));
}

/* 取子队列 i 这次出流前要补的增量并清空对应欠账；全 0 时返回 false（不出 prelude）。 */
static inline bool
panvk_queue_progress_take_prelude(struct panvk_queue_progress *p,
                                  uint32_t subqueue, uint64_t delta[3])
{
   bool any = false;

   for (uint32_t j = 0; j < PANVK_SUBQUEUE_COUNT; j++) {
      delta[j] = p->deficit[subqueue][j];
      any |= delta[j] != 0;
      p->deficit[subqueue][j] = 0;
   }

   return any;
}

/* 一个命令缓冲提交后记账：sync_adds_total[j] 是本命令缓冲（含执行过的次级）
 * 让 syncsobj[j] 实际增加的条数，progress_emitted[i][j] 是已经由子队列 i 的流
 * 写进它进度号寄存器的条数。差出来的就是 i 欠下的增量。 */
static inline void
panvk_queue_progress_account(
   struct panvk_queue_progress *p,
   const uint64_t sync_adds_total[PANVK_SUBQUEUE_COUNT],
   const uint64_t progress_emitted[PANVK_SUBQUEUE_COUNT][PANVK_SUBQUEUE_COUNT])
{
   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      for (uint32_t j = 0; j < PANVK_SUBQUEUE_COUNT; j++) {
         assert(progress_emitted[i][j] <= sync_adds_total[j] ||
                p->deficit[i][j] >= progress_emitted[i][j] - sync_adds_total[j]);
         p->deficit[i][j] += sync_adds_total[j] - progress_emitted[i][j];
      }
   }
}

/* 把欠下的增量写成进度号寄存器的 ADD_IMM64（寄存器在 PANVK_CS_REG_PROGRESS_SEQNO
 * 区间，CSR，不需要先装暂存寄存器）。cs_add64 的立即数只有 32 位有符号，大增量
 * 按 INT32_MAX 分块。 */
#define PANVK_PRELUDE_SLOT_BYTES 1024u

static inline void
panvk_emit_progress_prelude(struct cs_builder *b, const uint64_t delta[3])
{
   for (uint32_t j = 0; j < PANVK_SUBQUEUE_COUNT; j++) {
      uint64_t left = delta[j];

      while (left) {
         const int32_t chunk =
            (int32_t)MIN2(left, (uint64_t)INT32_MAX);
         struct cs_index reg =
            cs_reg64(b, PANVK_CS_REG_PROGRESS_SEQNO_START + j * 2);

         cs_add64(b, reg, reg, chunk);
         left -= (uint64_t)chunk;
      }
   }
}

/* 等待条件（硬件 GREATER）：syncobj 严格大于目标点才放行。目标点 = 该硬件子队列
 * 进度号寄存器当前的缓存值 + 相对同步增量。单测用这个函数核对配对。 */
static inline bool
panvk_progress_wait_passed(uint64_t syncobj, uint64_t progress_base,
                           int32_t relative_adds)
{
   return syncobj > progress_base + (uint64_t)(int64_t)relative_adds;
}

/* 事件命令的公共发射片段（真实路径与单测共用）：对指定子队列的 event sync32 槽
 * 发清零或置一，以及等待若干源子队列的 event 槽。 */
static inline void
panvk_emit_event_reset(struct cs_builder *b, uint64_t syncobjs_addr,
                       uint32_t subqueue, uint32_t sb_mask)
{
   struct cs_index sync_addr = cs_scratch_reg64(b, 0);
   struct cs_index seqno = cs_scratch_reg32(b, 2);
   struct cs_index cmp_scratch = cs_scratch_reg32(b, 3);

   cs_move64_to(b, sync_addr,
                syncobjs_addr + subqueue * sizeof(struct panvk_cs_sync32));
   cs_load32_to(b, seqno, sync_addr, offsetof(struct panvk_cs_sync32, seqno));

   cs_match(b, seqno, cmp_scratch) {
      cs_case(b, 0) {
      }

      cs_default(b) {
         cs_move32_to(b, seqno, 0);
         cs_sync32_set(b, false, MALI_CS_SYNC_SCOPE_CSG, seqno, sync_addr,
                       cs_defer(sb_mask | SB_MASK(DEFERRED_FLUSH),
                                SB_ID(DEFERRED_SYNC)));
      }
   }
}

static inline void
panvk_emit_event_set(struct cs_builder *b, uint64_t syncobjs_addr,
                     uint32_t subqueue, uint32_t sb_mask,
                     struct panvk_cache_flush_info cache_flush)
{
   struct cs_index sync_addr = cs_scratch_reg64(b, 0);
   struct cs_index seqno = cs_scratch_reg32(b, 2);
   struct cs_index cmp_scratch = cs_scratch_reg32(b, 3);

   cs_move64_to(b, sync_addr,
                syncobjs_addr + subqueue * sizeof(struct panvk_cs_sync32));
   cs_load32_to(b, seqno, sync_addr, offsetof(struct panvk_cs_sync32, seqno));

   cs_match(b, seqno, cmp_scratch) {
      cs_case(b, 0) {
         if (!panvk_cache_flush_is_nop(&cache_flush)) {
            /* r88（seqno）在这一支里为 0，直接当刷缓存编号用。 */
            cs_flush_caches(b, cache_flush.l2, cache_flush.lsc,
                            cache_flush.others, seqno,
                            cs_defer(sb_mask, SB_ID(DEFERRED_FLUSH)));
         }

         cs_move32_to(b, seqno, 1);
         cs_sync32_set(b, false, MALI_CS_SYNC_SCOPE_CSG, seqno, sync_addr,
                       cs_defer(sb_mask | SB_MASK(DEFERRED_FLUSH),
                                SB_ID(DEFERRED_SYNC)));
      }
   }
}

static inline void
panvk_emit_event_wait(struct cs_builder *b, uint64_t syncobjs_addr,
                      uint32_t wait_subqueue_mask)
{
   u_foreach_bit(j, wait_subqueue_mask) {
      struct cs_index sync_addr = cs_scratch_reg64(b, 0);
      struct cs_index seqno = cs_scratch_reg32(b, 2);

      cs_move64_to(b, sync_addr,
                   syncobjs_addr + j * sizeof(struct panvk_cs_sync32));
      cs_move32_to(b, seqno, 0);
      cs_sync32_wait(b, false, MALI_CS_CONDITION_GREATER, seqno, sync_addr);
   }
}

/* 时间戳结果复制第 1 步（执行期按 ts_info 决定，不再依赖录制期掩码）：在 COMPUTE
 * 流上把所有报告槽（VT/FRAG/COMPUTE/ts_info，共 32 字节）从 query report 搬到
 * 中间缓冲。调用方已在复制点前插入 VT/FRAG -> COMPUTE 屏障（VT/FRAG 休眼时不建
 * 流），因此纯计算复制仍然只在 COMPUTE 上出指令，VT/FRAG 流保持为空。 */
static inline void
panvk_timestamp_copy_emit_all_slots(struct panvk_cmd_buffer *cmd,
                                    uint32_t query_stride, uint32_t query_count,
                                    uint64_t report_addr,
                                    uint64_t intermediate_addr)
{
   panvk_per_arch(cmd_flush_pending_sync)(cmd, PANVK_SUBQUEUE_COMPUTE);
   struct cs_builder *b = panvk_get_cs_builder(cmd, PANVK_SUBQUEUE_COMPUTE);
   struct cs_index src = cs_scratch_reg64(b, 0);
   struct cs_index dst = cs_scratch_reg64(b, 2);
   struct cs_index tmp = cs_scratch_reg64(b, 4);
   struct cs_index count = cs_scratch_reg32(b, 8);

   cs_wait_slot(b, SB_ID(LS));
   cs_move64_to(b, src, report_addr);
   cs_move64_to(b, dst, intermediate_addr);
   cs_move32_to(b, count, query_count);
   cs_while(b, MALI_CS_CONDITION_GREATER, count) {
      for (uint32_t off = 0;
           off < (PANVK_SUBQUEUE_COUNT + 1) * sizeof(uint64_t); off += 8) {
         cs_load64_to(b, tmp, src, off);
         cs_store64(b, tmp, dst, off);
      }
      cs_add64(b, src, src, query_stride);
      cs_add64(b, dst, dst, query_stride);
      cs_add32(b, count, count, -1);
   }
   cs_flush_stores(b);
   cs_wait_slot(b, SB_ID(LS));
}

/* 主机单测（tests/panvk_query_copy_test.c）用的入口，定义在 csf/panvk_vX_cmd_query.c：
 * 驱动 panvk_copy_timestamp_query_results 用的那段四个报告槽的拷贝。 */
struct panvk_query_pool;
void panvk_per_arch(cmd_copy_timestamp_report_slots_for_test)(
   struct panvk_cmd_buffer *cmd, struct panvk_query_pool *pool,
   uint32_t first_query, uint32_t query_count, uint64_t intermediate_addr);

#endif /* PANVK_CMD_QUERY_TS_H */
