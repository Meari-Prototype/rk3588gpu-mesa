/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * pipe_fence 快照所用同步对象的生存期判定。pan_fence.c 的 panfrost_fence_reference、
 * panfrost_create_fence_win32 与上下文的保留表（panfrost_fence_keep_for_context、
 * panfrost_fence_keep_drop）调这一份，x64 主机单测 pan_fence_life_test 逐组断言。
 *
 * 快照的同步对象有三种归属：
 *   - 普通提交快照：同步对象是上下文的提交栅栏，由句柄持有者（pan_fence.h 的
 *     panfrost_fence_holder）的引用计数管理，快照引用归零时只放持有者的引用。
 *   - 信号量（semaphore_create 建的可共享栅栏）与按 NT 句柄导入的栅栏：句柄只属于这一份
 *     快照，快照引用归零时关掉本地句柄（D3DKMTDestroySynchronizationObject）。
 *     导入的句柄只是本进程的一次打开，关掉它不影响对方仍持有的同步对象。
 *   - 没有句柄（建或打开失败之前）：什么都不做。
 *
 * 上下文的保留表：GPU 等待与 GPU 信号排进上下文之后，系统在执行它们时仍要用这个同步
 * 对象。快照在应用一侧可能在执行之前就放掉最后一个引用（rusticl 的命令执行完
 * fence_server_sync 或 fence_server_signal 就放掉信号量），所以排进 GPU 的上下文另持
 * 一个快照引用，记上"本上下文栅栏到哪一点之后可以放"。图形内核在同步对象被关掉时
 * 如何处理仍排着的等待与信号，SDK 头与文档都没有写明 [推断]，因此按保守做法等到点。
 * 点取排进 GPU 时的上下文点加一：等待与信号排在上下文已交出的作业之后、下一次提交
 * 之前，上下文栅栏到达下一次提交的点时，它们一定已经执行完。
 * 这一结论的前提是上下文栅栏只由本上下文组队列上的 GPU 信号推进。平铺资源的页表更新
 * （pan_context.c 的 panfrost_wddm_tile_update_va，上下文点改为分页队列推到的完成点）
 * 是例外：分页队列推进上下文栅栏时不经过组队列，不保证组队列上排着的等待与信号已执行。
 * 持有自己句柄的快照（信号量与按 NT 句柄导入的栅栏）只由 rusticl 建，rusticl 不使用
 * 平铺资源的映射，因此这一例外不会发生在保留表的项上。
 *
 * 与 Windows 头无关：x64 主机单测在 linux 口径的编译选项下也能编。
 */
// 文档：D3D-GAL-FLUSH

#ifndef PAN_FENCE_LIFE_H
#define PAN_FENCE_LIFE_H

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

/* 快照最后一个引用放掉时对同步对象做的事 */
enum pan_fence_last_ref {
   PAN_FENCE_LAST_REF_NOTHING,       /* 没有句柄，或句柄不归这份快照 */
   PAN_FENCE_LAST_REF_UNREF_HOLDER,  /* 普通提交快照：放句柄持有者的一个引用 */
   PAN_FENCE_LAST_REF_DESTROY,       /* 信号量与导入的栅栏：关本地句柄 */
};

/* has_holder：快照持有句柄持有者的引用；owns_sync：句柄只属于这份快照；handle：
 * 同步对象的本地句柄（0 = 没有）。两者不会同时为真；万一同时为真，按持有者处理，
 * 因为持有者的句柄还被上下文与别的快照使用 */
static inline enum pan_fence_last_ref
pan_fence_last_ref_action(bool has_holder, bool owns_sync, uint32_t handle)
{
   if (has_holder)
      return PAN_FENCE_LAST_REF_UNREF_HOLDER;
   if (owns_sync && handle != 0)
      return PAN_FENCE_LAST_REF_DESTROY;
   return PAN_FENCE_LAST_REF_NOTHING;
}

/* 保留表的一项：fence 是快照（不透明指针），point 是上下文栅栏到达后可以放的点 */
struct pan_fence_keep_entry {
   void *fence;
   uint64_t point;
};

/* 每个上下文一张，只在上下文自己的线程上读写（fence_server_sync、fence_server_signal
 * 与上下文销毁都在那里调用），不加锁。全零即为空表 */
struct pan_fence_keep {
   struct pan_fence_keep_entry *entries;
   uint32_t count;
   uint32_t capacity;
};

enum pan_fence_keep_add_result {
   PAN_FENCE_KEEP_ADDED,    /* 新加一项：调用方要为这一项加一个快照引用 */
   PAN_FENCE_KEEP_UPDATED,  /* 表里已有这个快照：点改为两者较大的一个，不加引用 */
   PAN_FENCE_KEEP_NOMEM,    /* 表扩容失败：没有记下，调用方不加引用 */
};

/* 记一项：fence 在上下文栅栏到达 point 之后才可以放 */
static inline enum pan_fence_keep_add_result
pan_fence_keep_add(struct pan_fence_keep *keep, void *fence, uint64_t point)
{
   for (uint32_t i = 0; i < keep->count; i++) {
      if (keep->entries[i].fence == fence) {
         if (point > keep->entries[i].point)
            keep->entries[i].point = point;
         return PAN_FENCE_KEEP_UPDATED;
      }
   }

   if (keep->count == keep->capacity) {
      const uint32_t cap = keep->capacity ? keep->capacity * 2 : 8;
      struct pan_fence_keep_entry *e =
         (struct pan_fence_keep_entry *)realloc(keep->entries, cap * sizeof(*e));

      if (e == NULL)
         return PAN_FENCE_KEEP_NOMEM;
      keep->entries = e;
      keep->capacity = cap;
   }

   keep->entries[keep->count].fence = fence;
   keep->entries[keep->count].point = point;
   keep->count++;
   return PAN_FENCE_KEEP_ADDED;
}

/* 把可以放的项移出表并逐项交给 release：all 为真时全部（上下文销毁时，组已经销毁，
 * 排在它上面的等待与信号不再执行），否则只放 point <= current 的项。current 是上下文
 * 栅栏的当前值；读到 TDR 饱和值时所有项都满足（设备已丢，排着的操作不再执行）。
 * 返回放掉的项数 */
static inline uint32_t
pan_fence_keep_drop(struct pan_fence_keep *keep, uint64_t current, bool all,
                    void (*release)(void *data, void *fence), void *data)
{
   uint32_t kept = 0, dropped = 0;

   for (uint32_t i = 0; i < keep->count; i++) {
      if (all || keep->entries[i].point <= current) {
         release(data, keep->entries[i].fence);
         dropped++;
      } else {
         keep->entries[kept++] = keep->entries[i];
      }
   }
   keep->count = kept;

   if (keep->count == 0) {
      free(keep->entries);
      keep->entries = NULL;
      keep->capacity = 0;
   }
   return dropped;
}

#endif /* PAN_FENCE_LIFE_H */
