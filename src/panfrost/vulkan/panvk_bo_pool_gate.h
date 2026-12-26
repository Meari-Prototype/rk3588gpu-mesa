/*
 * Copyright (c) 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-CMD-COMP

#ifndef PANVK_BO_POOL_GATE_H
#define PANVK_BO_POOL_GATE_H

#include <stdbool.h>
#include <stdint.h>

#include "panvk_priv_bo_retire.h"

/*
 * 带栅栏判定的 BO 缓存（纯判定；主机单测直接包含，接线在 panvk_mempool.c）。
 *
 * 缓存块归还到 bo_pool 时记下那一刻各 GPU 队列已提交的栅栏点（快照）。再借出
 * 之前必须确认这些点全部完成：GPU 还在用旧内容时绝不能把同一块再交给新提交，
 * 否则页错误会变成"旧提交读到新内容"的静默错画。未完成的块留在缓存里、跳过；
 * 找不到已到点且够大的块就新建。
 *
 * PAN_WDDM 之外没有这套队列快照，快照视为空（0 条点），判定恒为已到点，保持
 * 原来的立即复用行为。
 */

/* 一个缓存块是否满足这次请求：大小够，并且 GPU 起点与大小都按 align 对齐
 * （align 取 GPU 页大小时，新建的块本来页对齐，复用的更大块也须满足）。 */
static inline bool
panvk_bo_pool_block_fits(uint64_t avail_size, uint64_t avail_addr,
                         uint64_t need_size, uint64_t align)
{
   if (avail_size < need_size)
      return false;

   if (align == 0)
      return true;

   return (avail_addr & (align - 1)) == 0 && (avail_size % align) == 0;
}

/* 缓存条目的所有快照点是否已完成：逐条调完成判据 done(ctx, key, point)（D3D12
 * 前端注册的提供者）。done 为 NULL 表示没有判据可用（按已完成）。 */
static inline bool
panvk_bo_pool_points_done(const struct panvk_retire_point *points,
                          unsigned n_points, panvk_retire_point_done_fn done,
                          void *ctx)
{
   if (done == NULL)
      return true;
   for (unsigned i = 0; i < n_points; i++) {
      if (!done(ctx, points[i].key, points[i].point))
         return false;
   }
   return true;
}

/* 一组候选缓存块（含大小、GPU 地址、此刻是否已到点）：挑出最小的、满足本次
 * 请求且已到点的下标；没有返回 -1。未到点的块跳过、仍留在缓存里。 */
struct panvk_bo_pool_candidate {
   uint64_t size;
   uint64_t addr;
   bool ready;
};

static inline int
panvk_bo_pool_pick(const struct panvk_bo_pool_candidate *cands, unsigned n,
                   uint64_t need_size, uint64_t align)
{
   int best = -1;
   uint64_t best_size = 0;

   for (unsigned i = 0; i < n; i++) {
      if (!cands[i].ready)
         continue;
      if (!panvk_bo_pool_block_fits(cands[i].size, cands[i].addr, need_size,
                                    align))
         continue;
      if (best < 0 || cands[i].size < best_size) {
         best = (int)i;
         best_size = cands[i].size;
      }
   }

   return best;
}

#endif
