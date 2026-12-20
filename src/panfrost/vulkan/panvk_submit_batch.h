/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-DEV-SYNC-SUBM

/*
 * rk3588gpu-win：把一次提交的流切成提交包。
 *
 * 系统按提交包推进节点的进展，也按包计超时：一个包完成时它的 GPU 工作都已结束。
 * 因此长派发在命令缓冲里被切成多段（`panvk_per_arch(cmd_split_cut)`），每段必须
 * 单独成为一个包，否则段里的长工作仍与前后段同在一个包里，超时不会推迟。
 *
 * 一段之内不再分包，每包至多 `max_streams` 条流。没有段、各命令缓冲结束时的
 * 累计之和也不超过目标段长时，按流的次序每 `max_streams` 条一包。累计之和超过目标
 * 段长时在命令缓冲之间分包（panvk_submit_cut_before_cmdbuf）。
 *
 * 本文件只依赖标准头，主机单测直接包含它。
 */

#ifndef PANVK_SUBMIT_BATCH_H
#define PANVK_SUBMIT_BATCH_H

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>

/* 一次 D3DKMTSubmitCommand 至多带几条流，等于 pan_wddm_kmod.h 的
 * PAN_WDDM_MAX_GROUP_QUEUES。本文件不按 PAN_WDDM 构建区分，所以在写一份；提交
 * 路径用 STATIC_ASSERT 核对两者相等 */
#define PANVK_SUBMIT_MAX_STREAMS 8u

/*
 * 从第 first 条流开始的一包有几条流。
 *
 * cut_after[i] 为真表示第 i 条流之后必须分包：它是某一段的最后一条流，或者是一个
 * 带段的命令缓冲的最后一条流。包在遇到标记或满 max_streams 条时结束，所以返回值
 * 落在 [1, max_streams] 内，且不越过 stream_count。标记之前的流（例如请求资源的
 * 那条流）与它后面的一段同包：那几条流只做初始化，不占 GPU 时间。
 */
static inline uint32_t
panvk_submit_packet_streams(const bool *cut_after, uint32_t stream_count,
                            uint32_t first, uint32_t max_streams)
{
   assert(first < stream_count);
   assert(max_streams > 0);

   uint32_t end = first + max_streams;

   if (end > stream_count)
      end = stream_count;

   for (uint32_t i = first; i < end; i++) {
      if (cut_after && cut_after[i])
         return i - first + 1;
   }

   return end - first;
}

/*
 * 同一次提交里相邻的命令缓冲：要不要在下一个命令缓冲的第一条流之前分包。
 *
 * 长派发的切段只在一个命令缓冲之内累计段长（命令缓冲状态里的 split_carry_ns），
 * 没有切过段的命令缓冲在提交时没有分包标记。几个这样的命令缓冲各自累计接近目标
 * 段长时，若照"每 8 条一包"装进同一个提交包，这个包的 GPU 时间是它们之和，切段
 * 要防的系统超时又会出现。因此提交时把各命令缓冲结束时的累计相加：
 *
 *   running_ns        本批里已放的命令缓冲结束时的累计之和（上一次分包之后）。
 *   next_carry_ns     下一个命令缓冲结束时的累计。没有计算派发的命令缓冲、拆分
 *                     开关关闭时为 0；最后一个派发没有实测值时等于目标段长（本段
 *                     按记满算），见 panvk_dispatch_split.h 的 panvk_split_make_plan。
 *   next_has_segments 下一个命令缓冲带段。它的第一段不知道有多长（切段时累计已
 *                     接近目标），本批已有累计时一律先分包。
 *   target_ns         目标段长。
 *
 * 本批没有累计（running_ns 为 0）时不分包：图形命令缓冲与请求资源的流不占计算
 * 的段长，与后面的工作同包。和超过目标时分包，恰好等于目标时不分（与切段的判断
 * 相同）。
 */
static inline bool
panvk_submit_cut_before_cmdbuf(uint64_t running_ns, uint64_t next_carry_ns,
                               bool next_has_segments, uint64_t target_ns)
{
   if (running_ns == 0)
      return false;

   if (next_has_segments)
      return true;

   /* 两项都不超过目标段长的若干倍，饱和加只为防御异常值 */
   const uint64_t sum = running_ns + next_carry_ns < running_ns
                           ? UINT64_MAX
                           : running_ns + next_carry_ns;

   return sum > target_ns;
}

/*
 * 放下一个命令缓冲之后本批的累计。cut_before 是 panvk_submit_cut_before_cmdbuf 的
 * 结果；带段的命令缓冲最后一条流之后总要分包，所以之后的累计从 0 起。
 */
static inline uint64_t
panvk_submit_running_after_cmdbuf(uint64_t running_ns, bool cut_before,
                                  uint64_t carry_ns, bool has_segments)
{
   if (has_segments)
      return 0;

   const uint64_t base = cut_before ? 0 : running_ns;

   return base + carry_ns < base ? UINT64_MAX : base + carry_ns;
}

#endif /* PANVK_SUBMIT_BATCH_H */
