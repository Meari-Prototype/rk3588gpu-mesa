/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 上下文的"还没到点的服务器等待"表：fence_server_sync 把 GPU 等待排进上下文之后，
 * 系统的调度器只扣住这个上下文后面的提交；CPU 路径的命令（clear_buffer 的 CPU 填充、
 * 读映射、写映射）不经过排着的等待，会不等对方写入就执行。因此上下文把还没到点的
 * (同步对象句柄, 点) 记进这张表，映射入口（pan_resource.c 的 panfrost_ptr_map）在
 * CPU 上把它们等完再交映射。
 *
 * 只有 OpenCL 会入表：fence_server_sync 由 rusticl 调用，D3D 前端不调用，D3D 上下文
 * 的表恒空。映射入口对空表只有一次 count 判断。表只在上下文自己的线程上读写
 * （rusticl 每条命令队列一个上下文，fence_server_sync 与命令执行里的映射都在该队列
 * 的线程上），不加锁。
 *
 * 容量固定。满了由调用方先读各项当前值、移出已到点的项；仍满时在 CPU 上等任意一项
 * 到点（有时限），等完再移出一轮。放弃时只放弃本次一项，不清表（见
 * pan_server_wait_full_action）。项数与点数由调用方的日志写出。
 *
 * 组要停下时（panfrost_context_fail_group 销毁组之前）表里的项还有第二用处：对方进程
 * 不再信号时排进组里的 GPU 等待永不满足，组里被它扣住的作业永远不完成。因此收尾先按
 * pan_server_wait_invalidate 把没到点的项由 CPU 推到点，再清表放引用。
 *
 * 本头只依赖标准头，主机单测 pan_server_wait_test 直接包含；句柄是同步对象的本地
 * 句柄（hSyncObject），refs 是与 entries 平行的调用方引用数组（这里是快照指针），
 * 由本头的判定函数随项一起压缩或清空，放掉的引用逐项交给 release 回调。
 */
// 文档：CMP-FEAT-EXTM

#ifndef PAN_SERVER_WAIT_H
#define PAN_SERVER_WAIT_H

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

/* 表的容量。一个上下文同时没到点的跨进程等待到不了这个数（每个 clEnqueueWaitSemaphoresKHR
 * 一两项）；满了走调用方的"先移出已到点的项、再等一轮"路径，不丢没到点的项。 */
#define PAN_SERVER_WAIT_CAPACITY 8u

/* 表的一项：handle = 同步对象的本地句柄（hSyncObject，0 不是有效项，调用方不记），
 * point = 要等到的点 */
struct pan_server_wait_entry {
   uint32_t handle;
   uint64_t point;
};

/* 每个上下文一张，全零即为空表 */
struct pan_server_wait_table {
   struct pan_server_wait_entry entries[PAN_SERVER_WAIT_CAPACITY];
   uint32_t count;
};

enum pan_server_wait_add {
   PAN_SERVER_WAIT_ADDED,    /* 新加一项，在 count-1 槽：调用方为它持一个引用并填 refs */
   PAN_SERVER_WAIT_UPDATED,  /* 同一句柄已有一项：点取两者较大的，不加引用 */
   PAN_SERVER_WAIT_FULL,     /* 表满：没有记下，调用方不加引用 */
};

/* 记一项。同一句柄（同一栅栏）只留最大的点：同一个信号量的两次等待都记时，
 * 等到较大的点就覆盖了较小的点 */
static inline enum pan_server_wait_add
pan_server_wait_add(struct pan_server_wait_table *t, uint32_t handle,
                    uint64_t point)
{
   for (uint32_t i = 0; i < t->count; i++) {
      if (t->entries[i].handle == handle) {
         if (point > t->entries[i].point)
            t->entries[i].point = point;
         return PAN_SERVER_WAIT_UPDATED;
      }
   }

   if (t->count >= PAN_SERVER_WAIT_CAPACITY)
      return PAN_SERVER_WAIT_FULL;

   t->entries[t->count].handle = handle;
   t->entries[t->count].point = point;
   t->count++;
   return PAN_SERVER_WAIT_ADDED;
}

/* 表满时 panfrost_server_wait_record 的下一步。调用方在每次判定之前已经读过各项当前
 * 值、调过 pan_server_wait_prune，所以 still_full 是移出之后的项数是否仍等于容量，
 * saturated 是这一轮是否读到 TDR 饱和值，waited 是本次是否已经等过一轮，wait_ret 是
 * 那一轮 CPU 等待的返回值（没等过时传 0）。
 *
 *   - 读到饱和值、或等待回了 -ENODEV：设备已丢，等不到也不会等到，放弃本次一项
 *     （表里留下的项由映射入口读同一个饱和值，按 -ENODEV 失败返回）；
 *   - 不满：记下本次一项；
 *   - 仍满、还没等过：在 CPU 上等任意一项到点（调用方传 wait_any 真），等完再读
 *     一轮、再移出已到点的项；
 *   - 等过、仍满：放弃本次一项。原因为等待超时或等待回了别的错误，写日志时带上
 *     返回值。
 *
 * 放弃时不清表：清掉还没到点的项之后，映射入口不再等它们，CPU 会读到 GPU 还没写完
 * 的数据，而且没有记录。也不用无限等待：排了一个永不满足的等待的上下文
 * （-destroyhang 那一类）会把命令线程挂住，调用方的时限是 PAN_SYNC_FALLBACK_WAIT_NS。 */
enum pan_server_wait_full_action {
   PAN_SERVER_WAIT_FULL_ADD,          /* 有空位：记下本次一项 */
   PAN_SERVER_WAIT_FULL_WAIT,         /* 仍满、没等过：在 CPU 上等任意一项到点 */
   PAN_SERVER_WAIT_FULL_DROP_TIMEOUT, /* 等过、仍满：放弃本次一项（超时或等待出错） */
   PAN_SERVER_WAIT_FULL_DROP_LOST,    /* 饱和值或 -ENODEV：放弃本次一项（设备丢失） */
};

static inline enum pan_server_wait_full_action
pan_server_wait_full_action(bool still_full, bool saturated, int wait_ret,
                            bool waited)
{
   if (saturated || wait_ret == -ENODEV)
      return PAN_SERVER_WAIT_FULL_DROP_LOST;

   if (!still_full)
      return PAN_SERVER_WAIT_FULL_ADD;

   if (waited)
      return PAN_SERVER_WAIT_FULL_DROP_TIMEOUT;

   return PAN_SERVER_WAIT_FULL_WAIT;
}

/* 把已到点的项移出表并逐项交给 release：current[i] 是第 i 项句柄的栅栏当前值。
 * refs 与 entries 平行，随表一起压缩；放掉的引用是 refs 里的原值，refs[i] 由
 * release 置 NULL（调用方按自己的引用方式放）。返回放掉的项数。
 *
 * 当前值为 UINT64_MAX（TDR 饱和值，设备已丢，等待永远等不到 GPU 写它）的项按
 * 已到点去掉，并把 *saturated 置真：映射入口对它不再 CPU 等（CPU 等待原语读到
 * 饱和值返回 -ENODEV），按设备丢失失败返回。saturated 可为 NULL。 */
static inline uint32_t
pan_server_wait_prune(struct pan_server_wait_table *t, const uint64_t *current,
                      bool *saturated, void **refs,
                      void (*release)(void *data, void *ref), void *data)
{
   uint32_t kept = 0, dropped = 0;

   for (uint32_t i = 0; i < t->count; i++) {
      if (current[i] >= t->entries[i].point) {
         if (saturated != NULL && current[i] == UINT64_MAX)
            *saturated = true;
         if (refs != NULL)
            release(data, refs[i]);
         dropped++;
      } else {
         if (refs != NULL)
            refs[kept] = refs[i];
         t->entries[kept] = t->entries[i];
         kept++;
      }
   }
   t->count = kept;
   return dropped;
}

/* 清空整表并逐项放掉引用（CPU 等待全部到点之后、上下文清理排着的组不再执行之后）。
 * 返回放掉的项数 */
static inline uint32_t
pan_server_wait_reset(struct pan_server_wait_table *t, void **refs,
                      void (*release)(void *data, void *ref), void *data)
{
   const uint32_t n = t->count;

   for (uint32_t i = 0; i < n; i++) {
      if (refs != NULL)
         release(data, refs[i]);
   }
   t->count = 0;
   return n;
}

/* 组要停下之前让排着的等待失效（pan_context.c 的 panfrost_context_fail_group 在销毁组
 * 之前调用）。fence_server_sync 排进组里的 GPU 等待在对方进程不再信号时永不满足：组里
 * 被它扣住的作业不会执行完，销毁组等的那段作业也永远不完成。因此收尾先把还没到点的项
 * 由 CPU 推到点（push 逐项收到同步对象句柄与点，调用方用
 * pan_wddm_fence_signal_from_cpu 推），排进组里的等待因此满足，这条路上不再留下永不
 * 满足的等待；已经到点的项不推（push 不会为它调用）。
 *
 * 推完清表并逐项交引用（refs 与表平行，交给 release）：组已经要停下，映射入口不用再
 * 等这些点。current[i] 是第 i 项句柄的栅栏当前值（调用方在调用之前读）。返回推过的
 * 项数。push 为 NULL 时只清表（调用方没有可推的对象）。 */
static inline uint32_t
pan_server_wait_invalidate(struct pan_server_wait_table *t,
                           const uint64_t *current, void **refs,
                           void (*push)(void *data, void *ref, uint32_t handle,
                                        uint64_t point),
                           void (*release)(void *data, void *ref), void *data)
{
   uint32_t pushed = 0;

   for (uint32_t i = 0; i < t->count; i++) {
      if (current[i] >= t->entries[i].point)
         continue;
      if (push != NULL)
         push(data, refs != NULL ? refs[i] : NULL, t->entries[i].handle,
              t->entries[i].point);
      pushed++;
   }
   pan_server_wait_reset(t, refs, release, data);
   return pushed;
}

/* 映射要不要等：应用声明不同步（PIPE_MAP_UNSYNCHRONIZED）不等，按它给的来；
 * 表空没有要等的；其余要等。调用方在判之前先 prune 一轮，留下的项都还没到点 */
static inline bool
pan_server_wait_map_must_wait(const struct pan_server_wait_table *t,
                              bool unsynchronized)
{
   return !unsynchronized && t->count != 0;
}

/* DONTBLOCK 的映射会不会阻塞：表里还有没到点的项就会等，调用方按
 * panfrost_map_would_block 的同一语义返回 NULL */
static inline bool
pan_server_wait_map_would_block(const struct pan_server_wait_table *t)
{
   return t->count != 0;
}

#endif /* PAN_SERVER_WAIT_H */
