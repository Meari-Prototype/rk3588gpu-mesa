/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：D12-INTG-TOOL

/*
 * GPU 地址的两本账：主地址堆与预留池。
 *
 * 逻辑设备的地址分配器平时只有一本账（主地址堆，panvk_as_alloc 自选地址）。D3D12
 * 运行时回放抓帧的堆与缓冲时，要求驱动把对象建在抓帧进程里得到的地址上，并在建设备
 * 时交下一批"预留范围"：这些范围内的地址只给按给定地址取址的调用方。为此把每条预留
 * 范围整段从主地址堆挪出、放进第二本账（预留池），并按起点记进本文件的预留范围表。
 *
 * 取址与释放都按地址判定用哪本账，因此取址方不必记"地址取自哪本账"：
 *   - 整段落在某一条预留范围里：从预留池取，释放回预留池；
 *   - 整段不与任何预留范围相交：从主地址堆取，释放回主地址堆；
 *   - 其余（跨过预留范围的边界）：取址失败，本模块不会分出这样的地址。
 *
 * 表只在建设备时写（运行时在同一次建设备调用里逐条交下预留范围，设备此时还没有交给
 * 运行时），之后只读；堆操作由调用方在 as.lock 下进行。本文件只做判定与堆操作，
 * 不分配内存：表的容量由调用方先扩好再调 panvk_va_replay_reserve，主机单测因此可以
 * 直接用栈上的表。
 */

#ifndef PANVK_VA_REPLAY_H
#define PANVK_VA_REPLAY_H

#include <stdbool.h>
#include <stdint.h>

#include "util/vma.h"

/* 一条预留范围 [start, end)。单独命名而不写成表里的匿名结构：表由调用方建（设备里
 * 一份、主机单测栈上一份），匿名结构在不同编译单元里是不同类型，指针赋值通不过编译。 */
struct panvk_va_replay_range {
   uint64_t start, end;
};

/* 预留范围表：按起点升序排列的 [start, end) 区间，区间之间互不重叠（前端先取整、
 * 裁剪与合并，相交的范围在 PanVK 一侧自然预留失败）。 */
struct panvk_va_replay_table {
   struct panvk_va_replay_range *ranges;
   uint32_t count;
   uint32_t capacity;
};

/* 一段地址落在哪本账里。 */
enum panvk_va_replay_class {
   /* 整段不与任何预留范围相交：主地址堆 */
   PANVK_VA_REPLAY_CLASS_MAIN = 0,
   /* 整段落在某一条预留范围里：预留池 */
   PANVK_VA_REPLAY_CLASS_POOL,
   /* 跨过预留范围的边界（或终点回绕）：两本账都不该分出这一段 */
   PANVK_VA_REPLAY_CLASS_SPLIT,
};

/* 把 [start, end) 登记进表，按起点有序插入。表满时返回假，表不变；容量由调用方
 * 先扩好（见本文件头的说明）。返回真表示登记了。 */
static inline bool
panvk_va_replay_register(struct panvk_va_replay_table *table, uint64_t start,
                         uint64_t end)
{
   uint32_t i;

   if (table->count >= table->capacity)
      return false;

   /* 条数是运行时给的预留范围数，通常个位数：从尾向前挪一格即可 */
   for (i = table->count; i > 0 && table->ranges[i - 1].start > start; i--)
      table->ranges[i] = table->ranges[i - 1];

   table->ranges[i].start = start;
   table->ranges[i].end = end;
   table->count++;
   return true;
}

/* 判定 [addr, addr + size) 落在哪本账里。空表直接回主地址堆。
 *
 * 表按起点升序且互不重叠，因此一段地址至多与两条范围相交：二分找出最后一条起点不高于
 * addr 的范围，它装得下整段就是预留池；它只装下一部分，或它后面那条范围的起点落在
 * 本段之内，都算跨界；两者都不是就整段在空隙里，回主地址堆。
 *
 * size 由调用方保证非 0（util_vma_heap 对大小 0 是断言）；终点回绕的段按跨界处理，
 * 取址方随后会拒绝它。 */
static inline enum panvk_va_replay_class
panvk_va_replay_classify(const struct panvk_va_replay_table *table, uint64_t addr,
                         uint64_t size)
{
   const uint64_t end = addr + size;
   uint32_t lo = 0, hi = table->count;

   if (table->count == 0)
      return PANVK_VA_REPLAY_CLASS_MAIN;

   if (end < addr)
      return PANVK_VA_REPLAY_CLASS_SPLIT;

   /* lo 最终是第一条起点高于 addr 的范围，lo - 1 是最后一条起点不高于 addr 的范围 */
   while (lo < hi) {
      const uint32_t mid = lo + (hi - lo) / 2;

      if (table->ranges[mid].start <= addr)
         lo = mid + 1;
      else
         hi = mid;
   }

   if (lo > 0 && table->ranges[lo - 1].end > addr) {
      return end <= table->ranges[lo - 1].end ? PANVK_VA_REPLAY_CLASS_POOL
                                              : PANVK_VA_REPLAY_CLASS_SPLIT;
   }

   if (lo < table->count && table->ranges[lo].start < end)
      return PANVK_VA_REPLAY_CLASS_SPLIT;

   return PANVK_VA_REPLAY_CLASS_MAIN;
}

/* 预留 [start, end)：从主地址堆占住这一段，再挪进预留池并登记进表。
 *
 * 主地址堆里不空闲（已被分配，或与先前的预留范围相交——那一段已经挪进预留池）时返回
 * 假，两个堆与表都不变。start 为 0、长度 0 或终点回绕时同样返回假：util_vma_heap 对
 * 这些取值是断言，调用方先判。表满时返回假且不占地址（容量由调用方先扩好）。
 *
 * 返回真表示预留成功：这一段从此只经预留池分配。 */
static inline bool
panvk_va_replay_reserve(struct util_vma_heap *main_heap,
                        struct util_vma_heap *pool_heap,
                        struct panvk_va_replay_table *table, uint64_t start,
                        uint64_t end)
{
   if (start == 0 || end <= start)
      return false;

   if (table->count >= table->capacity)
      return false;

   if (!util_vma_heap_alloc_addr(main_heap, start, end - start))
      return false;

   util_vma_heap_free(pool_heap, start, end - start);
   panvk_va_replay_register(table, start, end);
   return true;
}

/* 按给定地址取址：按 classify 的判定从对应的堆里取 addr 起的 size 字节。
 * 跨界时直接失败，不从别的账退让（与 ANV 的 anv_vma_alloc 相同：给定地址取不到就
 * 失败，不另找地址）。地址为 0、大小 0 或终点回绕时返回假：util_vma_heap_alloc_addr
 * 对这些取值是断言。 */
static inline bool
panvk_va_replay_alloc_at(struct util_vma_heap *main_heap,
                         struct util_vma_heap *pool_heap,
                         const struct panvk_va_replay_table *table, uint64_t addr,
                         uint64_t size)
{
   if (addr == 0 || size == 0 || addr + size < addr)
      return false;

   switch (panvk_va_replay_classify(table, addr, size)) {
   case PANVK_VA_REPLAY_CLASS_POOL:
      return util_vma_heap_alloc_addr(pool_heap, addr, size);
   case PANVK_VA_REPLAY_CLASS_MAIN:
      return util_vma_heap_alloc_addr(main_heap, addr, size);
   case PANVK_VA_REPLAY_CLASS_SPLIT:
      break;
   }

   return false;
}

/* 释放 [addr, addr + size)：按 classify 的判定退回取址时的那本账，返回判定结果。
 *
 * 跨界说明调用方给的起点或大小与取址时不同（本模块不会分出这样的段）：退回主地址堆，
 * 由调用方写一行原因，本模块不静默丢弃这一段。 */
static inline enum panvk_va_replay_class
panvk_va_replay_free(struct util_vma_heap *main_heap,
                     struct util_vma_heap *pool_heap,
                     const struct panvk_va_replay_table *table, uint64_t addr,
                     uint64_t size)
{
   const enum panvk_va_replay_class ledger =
      panvk_va_replay_classify(table, addr, size);

   if (ledger == PANVK_VA_REPLAY_CLASS_POOL)
      util_vma_heap_free(pool_heap, addr, size);
   else
      util_vma_heap_free(main_heap, addr, size);

   return ledger;
}

#endif /* PANVK_VA_REPLAY_H */
