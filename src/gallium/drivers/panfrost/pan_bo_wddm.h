/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * pan_bo.c 与只在 with_panthor_win 档编的 pan_bo_wddm.c 之间的声明；两边都无条件包含它
 * （它只有声明，不写平台条件），所以 BO 缓存计数的结构也放在这里。原型分三组：搬到
 * pan_bo_wddm.c、pan_bo.c 的钩子跨文件调的五个函数，pan_bo.c 去掉 static 的两个自有函数，
 * 以及 pan_bo.c 末尾给 pan_bo_wddm.c 用的上游 static 垫片。
 */
// 文档：D3D-GAL-PANF、D3D-RES-SHR、D11-OPT-TGVA

#ifndef PAN_BO_WDDM_H
#define PAN_BO_WDDM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* 计数结构的 events[PANFROST_BO_STAT_EVENT_COUNT]（enum panfrost_bo_stat_event） */
#include "pan_bo.h"

struct list_head;
struct pan_kmod_bo;
struct panfrost_bo;
struct panfrost_device;

/* BO 缓存的计数（说明见 pan_bo.c 的 bo_cache_stats）。pan_bo.c 与 pan_bo_wddm.c 都累加 */
struct panfrost_bo_cache_stats {
   uint64_t put;
   uint64_t fetch_hit;
   uint64_t miss_bucket_empty;
   uint64_t miss_busy;
   uint64_t miss_flags;
   uint64_t miss_other;
   uint64_t evict_stale;
   uint64_t evict_stale_busy;
   uint64_t evict_all;
   uint64_t evict_all_busy;
   uint64_t new_bo;
   uint64_t new_bo_4k;
   uint64_t new_bo_32k;
   uint64_t new_bo_64k;
   uint64_t new_bo_0x22000;
   uint64_t new_bo_other;
   uint64_t batch_submit;
   uint64_t wait;
   uint64_t wait_hit;
   uint64_t wait_timeout;
   /* 候选块的完成点没提交给内核、连一次等待都没做的次数 */
   uint64_t wait_skipped_unsubmitted;
   /* 有上限的复用（PAN_BO_BOUNDED_REUSE）：取块时忙块数达到上限的次数；其中没等到
    * 空闲块、超过上限新建的次数 */
   uint64_t bounded_at_limit;
   uint64_t bounded_over_limit;
   /* 超过缓存上限、没进缓存直接销毁的块数 */
   uint64_t put_skip_large;
   /* 访问记录：放新的一项时记录已满、先在 CPU 上等任一项完成的次数；等不到
    * （设备丢失）而没记下的次数 */
   uint64_t sync_full_waits;
   uint64_t sync_dropped;
   /* 驱动别处只写第一次原因的事件（pan_bo.h 的 panfrost_bo_stat_event） */
   uint64_t events[PANFROST_BO_STAT_EVENT_COUNT];
};

extern struct panfrost_bo_cache_stats bo_cache_stats;

/* 每种逐次事件写几条日志。稳态一秒上百批，全写会淹掉别的行。 */
#define PANFROST_BO_CACHE_LOG_FIRST 8

/* 有界等待前在锁内读出的候选块诊断值，供等待超时行写读数用。point 是这块 BO
 * 访问记录里最大的读写点（等待要等的就是它），fence_now 与 submitted 是该
 * 记录项所属时间线的监视栅栏当前值与已提交给内核的最大点。 */
struct panfrost_bo_cache_wait_info {
   uint64_t point;
   uint64_t fence_now;
   uint64_t submitted;
};

/* 有上限的复用的一个开关（PAN_BO_CACHE_BOUNDED_MAX / PAN_BO_CACHE_BOUNDED_WAIT_MS）（pan_bo_wddm.c） */
int64_t
panfrost_bo_cache_bounded_option(const char *name, int64_t def);

/* 缓存的大小上限（字节），0 = 不设上限（pan_bo_wddm.c） */
uint64_t
panfrost_bo_cache_max_bytes(void);

/* 放掉访问记录持有的栅栏引用（释放路径）（pan_bo_wddm.c） */
void
panfrost_bo_sync_release_all(struct panfrost_bo *bo);

/* 按访问记录等 BO 空闲（pan_bo_wddm.c） */
bool
panfrost_bo_wait_records(struct panfrost_bo *bo, int64_t timeout_ns,
                         bool wait_readers);

/* 有界等待前在 bo_cache.lock 内找候选块并读诊断值（pan_bo_wddm.c） */
bool
panfrost_bo_cache_probe_busy(struct panfrost_device *dev, size_t size,
                             uint32_t flags,
                             struct panfrost_bo_cache_wait_info *out);

/* 新建一块 BO 时按大小计数（pan_bo.c） */
void
panfrost_bo_cache_note_new_bo(size_t size);

/* 把 kmod 刚导入的 BO 挂到 gallium 层（pan_bo.c） */
struct panfrost_bo *
panfrost_bo_track_kmod_bo(struct panfrost_device *dev,
                          struct pan_kmod_bo *kmod_bo);

/* pan_bo.c 的上游 static pan_bucket 的垫片（上游函数不去 static、不改名） */
struct list_head *pan_bucket_shim(struct panfrost_device *dev, unsigned size);

#endif /* PAN_BO_WDDM_H */
