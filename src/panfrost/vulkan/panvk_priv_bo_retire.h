/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-CMD-COMP

/*
 * 私有 BO 的延迟释放表：BO 的引用计数归零时，先记下"此刻各相关 GPU 队列已提交
 * 的最大提交点"，等这些点全部完成之后才真正解除映射并销毁。实现在
 * panvk_priv_bo_retire.c，接线在 panvk_priv_bo.c。
 *
 * 为什么需要：WDDM 后端没有"BO 被提交引用"的登记面。D3DKMT 的提交结构只有
 * WrittenPrimaries（写到的可显示分配），没有通用的 allocation list
 * [参考：pan_wddm_abi_sync.h 的 D3DKMT_SUBMITCOMMAND/TOHWQUEUE 字段]；KMD 也不给
 * 提交加分配引用。于是 DestroyAllocation2 的 Flags 0（"等已排队命令"）对渲染命令
 * 是空等，VM UNMAP（D3DKMTMapGpuVirtualAddress 的 NoAccess 回填）又是立即的。
 * BO 的 CPU 引用在 GPU 还在读它的 VA 时归零，页表就已经没有这一页了。
 *
 * 提交点从哪来：不是 panvk 队列的 internal_sync/internal_point（那是 init CS 与
 * force_sync 专用，正常提交不推进它）。点与完成判据由上层（D3D12 前端：每队列
 * 提交时原子发布的 last_point + 该队列完成时间线的直读值，键用设备级稳定队列槽
 * 不随后端队列释放悬空，不进内核）经 panvk_device 的 gpu_points 提供者注册
 * （panvk_priv_bo_set_points_provider）。
 * 没有注册提供者（Vulkan 原生队列没有每队列完成时间线）时没有可等点，BO 照旧
 * 当场销毁。
 *
 * 判据取"释放时刻各相关队列已提交的最大点"，不取"这个 BO 最后一次被提交引用
 * 时的点"：后者要求提交路径为每块 BO 记账，而提交路径与队列文件正被别的任务
 * 修改；取全局已提交点更保守（把之后的所有提交也等完），代价只是延迟更长。
 *
 * 三层：
 *   - 纯判定（本头 static inline）：一条点的完成回调判定、超龄判定；
 *   - 管理器（struct panvk_retire）：链表、回收、统计，完成判读与真正销毁都经调用
 *     方给的回调（单测换假实现）；
 *   - 接线（panvk_priv_bo.c）：归零时取快照加入，建 BO/释放时顺手回收。
 *
 * 锁：一把锁保护链表、计数与统计。完成判读（D3D12 的 done 直读完成时间线的
 * monitored fence 页，是纯用户态读，不进内核、不取 d3d12 锁）在锁内做；真正销毁
 * （会发 VM UNMAP / D3DKMT 调用）在锁外做：先在锁内摘链，出锁后逐个回收。
 *
 * 条目由调用方持有（panvk 侧是 struct panvk_priv_bo 的字段），本模块只挂链，不
 * 分配内存，也不管对象本身的生命周期。
 */

#ifndef PANVK_PRIV_BO_RETIRE_H
#define PANVK_PRIV_BO_RETIRE_H

#include <stdbool.h>
#include <stdint.h>

#include "util/list.h"
#include "util/simple_mtx.h"

/* 一个条目最多记几条队列的提交点。D3D12 前端同设备的常用队列上限是 32（命令
 * 队列 + 视频队列，后者不进快照，非视频更少），这里取 64 留余量；快照函数按这个
 * 上限填满，再超出时截断前 PANVK_RETIRE_MAX_POINTS 条（调用方不应让多于这个数的
 * 非视频队列同时存在；超出属超出前提，handback.md 的"没做完"已写明）。 */
#define PANVK_RETIRE_MAX_POINTS 64u

/* 一张 BO 在表里最多躺这么久（毫秒）：到点判定失败（队列已丢失、完成值不再前进）
 * 或时间线被复位时防止永久泄漏。到期的条目按"设备可能已停"强制回收。 */
#define PANVK_RETIRE_MAX_AGE_MS 60000u

/* 一条"要等的提交点"。key 是提供者的不透明键（D3D12 是设备级稳定队列槽地址，
 * 不随后端队列销毁失效；单测是假键），point 是该队列已提交的最大点。key 为 NULL
 * 或 point 为 0 表示这条不用等。 */
struct panvk_retire_point {
   const void *key;
   uint64_t point;
};

/* 一条提交点是否已完成：由注册了提供者的一方给（D3D12 前端）。返回 true 表示
 * GPU 已完成到该点。NULL 表示没有判据可用（按已完成处理）。 */
typedef bool (*panvk_retire_point_done_fn)(void *ctx, const void *key,
                                           uint64_t point);

/* 一个延迟释放条目。零初始化后交给 panvk_retire_add；回收时经 ops->reclaim
 * 交还调用方的对象。 */
struct panvk_retire_entry {
   struct list_head node; /* 在表里时链在这里；不在表里时不保证内容 */
   void *obj;             /* 调用方的对象（panvk 侧是 struct panvk_priv_bo） */
   unsigned n_points;
   struct panvk_retire_point points[PANVK_RETIRE_MAX_POINTS];
   uint64_t added_ms;  /* 加入的时刻（毫秒），用于最大留存时间 */
   unsigned reason;    /* 回收原因（enum panvk_retire_reason），写关键日志用 */
};

/* 管理器的回调。ctx 由调用方给。
 *
 * done 判一条提交点是否完成（见 panvk_retire_point_done_fn）；可能在锁内被调用，
 * 必须是无阻塞的查询。
 * reclaim 在锁外被调用，负责真正解除映射并销毁对象。 */
struct panvk_retire_ops {
   void *ctx;
   panvk_retire_point_done_fn done;
   void (*reclaim)(void *ctx, struct panvk_retire_entry *e);
};

/* 回收原因（写进 entry->reason，关键日志据此写 bo-free 的 reason） */
enum panvk_retire_reason {
   PANVK_RETIRE_REASON_IMMEDIATE = 0, /* 归零时点已全部完成，当场销毁 */
   PANVK_RETIRE_REASON_LATER = 1,     /* 挂表后等到点完成才回收 */
   PANVK_RETIRE_REASON_AGED = 2,      /* 超过最大留存时间强制回收 */
   PANVK_RETIRE_REASON_DEVICE = 3,    /* 设备销毁/队列拆除时强制回收 */
};

struct panvk_retire_stats {
   uint64_t added;              /* 加入次数（含立即回收的） */
   uint64_t reclaimed_immediate; /* 加入时点已到，当场回收 */
   uint64_t reclaimed_later;    /* 留在表里、到点之后回收 */
   uint64_t aged;               /* 超过 PANVK_RETIRE_MAX_AGE_MS 强制回收 */
   uint64_t reclaimed_device;   /* 设备销毁/队列拆除时做强制的回收（drain/fini） */
   uint64_t freed_on_fini;      /* 表销毁时剩下的条目 */
};

struct panvk_retire {
   simple_mtx_t lock;
   struct list_head entries; /* 挂着的条目，按加入顺序 */
   unsigned count;
   struct panvk_retire_stats stats;
};

/* ---- 纯判定 ---- */

/* 距加入已过的毫秒数。加入时刻晚于 now_ms（时钟倒退）按 0 算，不按无符号减法
 * 回绕成极大值。 */
static inline uint64_t
panvk_retire_age_ms(uint64_t now_ms, uint64_t added_ms)
{
   return now_ms > added_ms ? now_ms - added_ms : 0;
}

/* 条目是否已经放了太久、该强制回收：超过 PANVK_RETIRE_MAX_AGE_MS。 */
static inline bool
panvk_retire_entry_aged(const struct panvk_retire_entry *e, uint64_t now_ms)
{
   return panvk_retire_age_ms(now_ms, e->added_ms) >= PANVK_RETIRE_MAX_AGE_MS;
}

/* 一个条目的全部点是否都已完成（逐条调 done 回调；没有判据按已完成）。 */
static inline bool
panvk_retire_entry_done(const struct panvk_retire_entry *e,
                        panvk_retire_point_done_fn done, void *ctx)
{
   if (done == NULL)
      return true;
   for (unsigned i = 0; i < e->n_points; i++) {
      if (!done(ctx, e->points[i].key, e->points[i].point))
         return false;
   }
   return true;
}

/* ---- 管理器 ---- */

/* 清零并初始化锁与链表。零初始化的管理器锁不可用，必须先调本函数。 */
void
panvk_retire_init(struct panvk_retire *r);

/* 销毁锁。调用前表里应当没有条目（设备销毁时剩余条目已由
 * panvk_retire_reclaim_all 回收）。 */
void
panvk_retire_fini(struct panvk_retire *r, const struct panvk_retire_ops *ops);

/* 加入一个条目。points 里有效（key 非 NULL、point 非 0）的项复制进条目，超过
 * PANVK_RETIRE_MAX_POINTS 时只取前面留下的；一个有效项都没有、或所有点当前都已
 * 完成时，当场经 ops->reclaim 回收并返回 false；否则挂表并返回 true。
 * 返回 true 时对象归本表所有，调用方不得再碰它。 */
bool
panvk_retire_add(struct panvk_retire *r, struct panvk_retire_entry *e, void *obj,
                 const struct panvk_retire_point *points, unsigned n_points,
                 const struct panvk_retire_ops *ops, uint64_t now_ms);

/* 回收所有已完成（或已超龄）的条目。返回本次回收的条目数。
 * done 在锁内调用（无阻塞查询），reclaim 在锁外。 */
unsigned
panvk_retire_reclaim(struct panvk_retire *r, const struct panvk_retire_ops *ops,
                     uint64_t now_ms);

/* 不看提交点，把表里的条目全部回收（设备销毁/队列拆除前用）。锁保留，可继续
 * 回收后续加入的条目。统计记入 reclaimed_device。 */
unsigned
panvk_retire_reclaim_all(struct panvk_retire *r,
                         const struct panvk_retire_ops *ops);

/* 表里还有多少条目（只读，给日志与判据用）。 */
static inline unsigned
panvk_retire_count(struct panvk_retire *r)
{
   return r->count;
}

#endif
