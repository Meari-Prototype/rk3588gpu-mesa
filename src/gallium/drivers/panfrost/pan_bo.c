/*
 * Copyright 2019 Collabora, Ltd.
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xf86drm.h>

#include "pan_bo.h"
#include "pan_device.h"
#include "pan_util.h"
#include "wrap.h"

#ifdef _WIN32
/* 按 NT 句柄打开共享分配的入口与核对过的表面描述 */
#include "lib/kmod/pan_wddm_xport.h"
#include "lib/kmod/pan_wddm_kmod.h"   /* 设备已移除的标志 */
/* 访问记录里的提交栅栏持有者与 CPU 等待原语 */
#include "pan_fence.h"
/* 映射报忙与读回等待的诊断读数（panfrost_bo_sync_pending_note） */
#include "pan_resource_map_fail.h"
#endif

#include "util/os_misc.h"
#include "util/os_mman.h"
#include "util/os_time.h"
#include "util/simple_mtx.h"
#include "util/u_call_once.h"

#include "util/u_inlines.h"
#include "util/u_math.h"
#include "util/perf/cpu_trace.h"

/* This file implements a userspace BO cache. Allocating and freeing
 * GPU-visible buffers is very expensive, and even the extra kernel roundtrips
 * adds more work than we would like at this point. So caching BOs in userspace
 * solves both of these problems and does not require kernel updates.
 *
 * Cached BOs are sorted into a bucket based on rounding their size down to the
 * nearest power-of-two. Each bucket contains a linked list of free panfrost_bo
 * objects. Putting a BO into the cache is accomplished by adding it to the
 * corresponding bucket. Getting a BO from the cache consists of finding the
 * appropriate bucket and sorting. A cache eviction is a kernel-level free of a
 * BO and removing it from the bucket. We special case evicting all BOs from
 * the cache, since that's what helpful in practice and avoids extra logic
 * around the linked list.
 */

/* BO 缓存的计数与日志。
 *
 * 只看计数、写日志，不改分配与释放顺序。逐次行只写前 PANFROST_BO_CACHE_LOG_FIRST
 * 条；累计计数行在两个时机写，行内括号注明来源：
 *   - "new BO milestone"：每新建 1000 块 BO 写一行（最多前 10 行）；
 *   - "device destroy"：设备销毁时（pan_device.c 的 panfrost_close_device）。
 * 累计值与上一行完全相同时不再写。这样缺省日志不会被稳态的缓存往返产生的重复行占满，在开发板上
 * 又能拿到整段窗口的数量。
 *
 * 进程退出与本库卸载时不写：那时在 DLL_PROCESS_DETACH 里，mesa_logi 经
 * util/log.c 的 fprintf 与 fflush 取 CRT 的流锁，被终止的线程若正持有这把锁，
 * 这一行写不出来，卸载回调也到此为止。OpenCL 前端（rusticl）在进程退出时不销毁
 * 设备，整个进程的总数取最后一次 "new BO milestone" 行或设备销毁行。
 * 正常往返用 info（缺省可见），等待超时这类失败用 error。
 */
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

static struct panfrost_bo_cache_stats bo_cache_stats;

/* 每种逐次事件写几条日志。稳态一秒上百批，全写会淹掉别的行。 */
#define PANFROST_BO_CACHE_LOG_FIRST 8

/* 每新建这么多块 BO 写一行当时的计数，最多写前这么多行 */
#define PANFROST_BO_CACHE_LOG_EVERY 1000
#define PANFROST_BO_CACHE_LOG_LINES 10

/* 有界等待的上限读 PAN_BO_CACHE_WAIT_MS（缺省与解析见 pan_bo.h，只在 Windows
 * 上读）。 */

/* 上一行累计计数行写出时的计数，用来跳过与它完全相同的一行。比较与更新由
 * bo_cache_stats_log_busy 互斥：拿不到比较权的一方不等，照写。 */
static struct panfrost_bo_cache_stats bo_cache_stats_logged;
static uint32_t bo_cache_stats_log_busy;

void
panfrost_bo_cache_log_stats(const char *reason)
{
   /* 计数器由别的线程原子地累加，这里整体拷一份再写，一行内各项取自同一份 */
   struct panfrost_bo_cache_stats s;

   memcpy(&s, &bo_cache_stats, sizeof(s));

   /* 拿不到比较权（另一线程正在比较）时照写，最坏多出一行重复的计数 */
   if (p_atomic_cmpxchg(&bo_cache_stats_log_busy, 0, 1) == 0) {
      bool same = memcmp(&s, &bo_cache_stats_logged, sizeof(s)) == 0;

      if (!same)
         bo_cache_stats_logged = s;
      p_atomic_set(&bo_cache_stats_log_busy, 0);
      if (same)
         return;
   }

   mesa_logi("panfrost: BO cache stats (%s): put=%" PRIu64 " fetch_hit=%" PRIu64
             " miss_bucket_empty=%" PRIu64 " miss_busy=%" PRIu64
             " miss_flags=%" PRIu64 " miss_other=%" PRIu64
             " evict_stale=%" PRIu64 " evict_stale_busy=%" PRIu64
             " evict_all=%" PRIu64 " evict_all_busy=%" PRIu64
             " new_bo=%" PRIu64 " new_4k=%" PRIu64 " new_32k=%" PRIu64
             " new_64k=%" PRIu64 " new_0x22000=%" PRIu64
             " new_other=%" PRIu64 " batch_submits=%" PRIu64
             " wait=%" PRIu64 " wait_hit=%" PRIu64 " wait_timeout=%" PRIu64 " wait_skipped_unsubmitted=%" PRIu64
             " bounded_at_limit=%" PRIu64 " bounded_over_limit=%" PRIu64
             " put_skip_large=%" PRIu64 " sync_full_waits=%" PRIu64
             " sync_dropped=%" PRIu64 " gpu_va_sync_full=%" PRIu64
             " gpu_va_sync_dropped=%" PRIu64 " tile_idle_wait_failed=%" PRIu64
             " push_const_unmapped=%" PRIu64 " push_const_map_failed=%" PRIu64
             " push_const_same_batch=%" PRIu64
             " push_const_wait_failed=%" PRIu64,
             reason ? reason : "?", s.put, s.fetch_hit,
             s.miss_bucket_empty, s.miss_busy,
             s.miss_flags, s.miss_other,
             s.evict_stale, s.evict_stale_busy,
             s.evict_all, s.evict_all_busy,
             s.new_bo, s.new_bo_4k,
             s.new_bo_32k, s.new_bo_64k,
             s.new_bo_0x22000, s.new_bo_other,
             s.batch_submit, s.wait,
             s.wait_hit, s.wait_timeout, s.wait_skipped_unsubmitted,
             s.bounded_at_limit, s.bounded_over_limit,
             s.put_skip_large, s.sync_full_waits, s.sync_dropped,
             s.events[PANFROST_BO_STAT_GPU_VA_SYNC_FULL],
             s.events[PANFROST_BO_STAT_GPU_VA_SYNC_DROPPED],
             s.events[PANFROST_BO_STAT_TILE_IDLE_WAIT_FAILED],
             s.events[PANFROST_BO_STAT_PUSH_CONST_UNMAPPED],
             s.events[PANFROST_BO_STAT_PUSH_CONST_MAP_FAILED],
             s.events[PANFROST_BO_STAT_PUSH_CONST_SAME_BATCH],
             s.events[PANFROST_BO_STAT_PUSH_CONST_WAIT_FAILED]);
}

uint64_t
panfrost_bo_stats_note(enum panfrost_bo_stat_event event)
{
   assert(event < PANFROST_BO_STAT_EVENT_COUNT);
   return p_atomic_inc_return(&bo_cache_stats.events[event]);
}

void
panfrost_bo_cache_note_batch_submit(void)
{
   p_atomic_inc(&bo_cache_stats.batch_submit);
}

/* 按开发板窗口出现过的四档大小分开计数，其余合一档 */
static void
panfrost_bo_cache_note_new_bo(size_t size)
{
   switch (size) {
   case 0x1000:
      p_atomic_inc(&bo_cache_stats.new_bo_4k);
      break;
   case 0x8000:
      p_atomic_inc(&bo_cache_stats.new_bo_32k);
      break;
   case 0x10000:
      p_atomic_inc(&bo_cache_stats.new_bo_64k);
      break;
   case 0x22000:
      p_atomic_inc(&bo_cache_stats.new_bo_0x22000);
      break;
   default:
      p_atomic_inc(&bo_cache_stats.new_bo_other);
      break;
   }

   uint64_t n = p_atomic_inc_return(&bo_cache_stats.new_bo);

   if (n % PANFROST_BO_CACHE_LOG_EVERY == 0 &&
       n / PANFROST_BO_CACHE_LOG_EVERY <= PANFROST_BO_CACHE_LOG_LINES)
      panfrost_bo_cache_log_stats("new BO milestone");
}

/* 读出有界阻塞等待的上限（纳秒）。解析与缺省值见 pan_bo.h 的
 * panfrost_bo_cache_parse_wait_ms（缺省 50 ms）；取值不是数字时写一次原因。
 * 只有 Windows 调用点。 */
static inline int64_t
panfrost_bo_cache_wait_timeout_ns(void)
{
   const char *env = os_get_option(PANFROST_BO_CACHE_WAIT_MS_ENV);
   bool bad = false;
   const int64_t ms = panfrost_bo_cache_parse_wait_ms(env, &bad);

   if (bad) {
      static unsigned logged;

      if (logged++ == 0)
         mesa_loge("panfrost: %s=\"%s\" is not a number of milliseconds, "
                   "using the default %d ms",
                   PANFROST_BO_CACHE_WAIT_MS_ENV, env,
                   PANFROST_BO_CACHE_WAIT_MS_DEFAULT);
   }

   return ms * 1000000ll;
}

#ifdef _WIN32
/* 读出有上限的复用的一个开关（pan_bo.h 的"有上限的复用"）：name 是
 * PAN_BO_CACHE_BOUNDED_MAX（块数）或 PAN_BO_CACHE_BOUNDED_WAIT_MS（毫秒），def 是
 * 缺省值。取值不是非负整数时用缺省值，两个开关合计写一次原因。每次要用时读一次，
 * 设了之后下一次取块就生效。 */
static int64_t
panfrost_bo_cache_bounded_option(const char *name, int64_t def)
{
   const char *env = os_get_option(name);
   bool bad = false;
   const int64_t value = panfrost_bo_cache_parse_count(env, def, &bad);

   if (bad) {
      static unsigned logged;

      if (logged++ == 0)
         mesa_loge("panfrost: %s=\"%s\" is not a non-negative integer, using "
                   "the default %" PRId64, name, env, def);
   }

   return value;
}

/* 读出缓存的大小上限（字节），0 = 不设上限。取值不是大小时用缺省值并写一次
 * 原因。每次放入读一次环境变量，设了之后下一次放入就生效。 */
static uint64_t
panfrost_bo_cache_max_bytes(void)
{
   const char *env = os_get_option(PANFROST_BO_CACHE_MAX_BYTES_ENV);
   bool bad = false;
   uint64_t max_bytes = panfrost_bo_cache_parse_max_bytes(env, &bad);

   if (bad) {
      static unsigned logged;

      if (logged++ == 0)
         mesa_loge("panfrost: %s=\"%s\" is not a size, using the default "
                   "%" PRIu64 "-byte BO cache limit",
                   PANFROST_BO_CACHE_MAX_BYTES_ENV, env,
                   (uint64_t)PANFROST_BO_CACHE_MAX_BYTES_DEFAULT);
   }

   return max_bytes;
}
#endif

static uint32_t
to_kmod_bo_flags(uint32_t flags)
{
   uint32_t kmod_bo_flags = 0;

   if (flags & PAN_BO_EXECUTE)
      kmod_bo_flags |= PAN_KMOD_BO_FLAG_EXECUTABLE;
   if (flags & PAN_BO_GROWABLE)
      kmod_bo_flags |= PAN_KMOD_BO_FLAG_ALLOC_ON_FAULT;
   if (flags & PAN_BO_INVISIBLE)
      kmod_bo_flags |= PAN_KMOD_BO_FLAG_NO_MMAP;

   return kmod_bo_flags;
}

static struct panfrost_bo *
panfrost_bo_alloc(struct panfrost_device *dev, size_t size, uint32_t flags,
                  const char *label)
{
   struct pan_kmod_vm *exclusive_vm =
      !(flags & PAN_BO_SHAREABLE) ? dev->kmod.vm : NULL;
   struct pan_kmod_bo *kmod_bo;
   struct panfrost_bo *bo;

   kmod_bo = pan_kmod_bo_alloc(dev->kmod.dev, exclusive_vm, size,
                               to_kmod_bo_flags(flags));

   if (kmod_bo == NULL)
      goto err_alloc;

   bo = pan_lookup_bo(dev, kmod_bo->handle);
   assert(!memcmp(bo, &((struct panfrost_bo){0}), sizeof(*bo)));
   bo->kmod_bo = kmod_bo;
   /* 访问记录的锁显式初始化，要在 BO 能被别的线程查到之前：下一行起它占着槽号。
    * 不靠稀疏数组的零初始化碰巧等于未上锁（futex 版本 0 是未上锁，非 futex 版本
    * 靠 util_call_once 惰性初始化，两者都是巧合），也不在释放路径上销毁（memset
    * 会把销毁写的值盖掉） */
   simple_mtx_init(&bo->sync_lock, mtx_plain);
#ifdef _WIN32
   /* compact batch->bos index, see pan_device.h bo_slots */
   bo->slot = util_idalloc_mt_alloc(&dev->bo_slots);
   *(struct panfrost_bo **)util_sparse_array_get(&dev->bo_slot_map,
                                                 bo->slot) = bo;
#endif

   struct pan_kmod_vm_op vm_op = {
      .type = PAN_KMOD_VM_OP_TYPE_MAP,
      .va =
         {
            .start = PAN_KMOD_VM_MAP_AUTO_VA,
            .size = bo->kmod_bo->size,
         },
      .map =
         {
            .bo = bo->kmod_bo,
            .bo_offset = 0,
         },
   };

   int ret =
      pan_kmod_vm_bind(dev->kmod.vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &vm_op, 1);

   if (ret)
      goto err_bind;

   bo->ptr.gpu = vm_op.va.start;
   bo->flags = flags;
   bo->dev = dev;

   /* 只数成功建出来的 BO，按开发板四档大小分开 */
   panfrost_bo_cache_note_new_bo(bo->kmod_bo->size);

   return bo;

err_bind:
   pan_kmod_bo_put(kmod_bo);
#ifdef _WIN32
   util_idalloc_mt_free(&dev->bo_slots, bo->slot);
#endif
   /* BO will be freed with the sparse array, but zero to indicate free */
   memset(bo, 0, sizeof(*bo));
err_alloc:
   return NULL;
}

#ifdef _WIN32
/* 只有 GPU 地址的 BO：平铺资源的身份分配，与大块平的资源一样建立、登记，
 * 但不做 vm_bind——GPU 地址来自 kmod 在建立时做的预留，映射由块到地址段
 * 的路径另做（见 rk3588gpu-win/docs/d3d11/optional/tile-gpuva/）。 */


struct panfrost_bo *
panfrost_bo_create_gpu_va(struct panfrost_device *dev, size_t size,
                          uint32_t flags, const char *label, uint64_t *out_va)
{
   struct pan_kmod_bo *kmod_bo;
   struct panfrost_bo *bo;
   uint64_t va = 0;

   if (!out_va) {
      mesa_loge("panfrost: GPU-address-only BO refused (out_va=NULL, size=%zu)",
                size);
      return NULL;
   }
   *out_va = 0;

   if (!size) {
      mesa_loge("panfrost: GPU-address-only BO refused (size=0)");
      return NULL;
   }

   /* 平铺资源不导出、不可执行；CPU 映射由块到地址段另行处理 */
   if (flags & (PAN_BO_EXECUTE | PAN_BO_SHAREABLE)) {
      mesa_loge("panfrost: GPU-address-only BO refused (flags=0x%x), executable "
                "or shareable is not supported", flags);
      return NULL;
   }

   kmod_bo = pan_wddm_kmod_bo_alloc_gpu_va(dev->kmod.dev, size, &va);
   if (!kmod_bo)
      return NULL;   /* kmod 那一行已写原因 */

   bo = pan_lookup_bo(dev, kmod_bo->handle);
   assert(!memcmp(bo, &((struct panfrost_bo){0}), sizeof(*bo)));
   bo->kmod_bo = kmod_bo;
   /* 与 panfrost_bo_alloc 同一处、同一理由：先把访问记录的锁初始化好，下面两行
    * 之后这块 BO 就在槽表里了 */
   simple_mtx_init(&bo->sync_lock, mtx_plain);
   bo->slot = util_idalloc_mt_alloc(&dev->bo_slots);
   *(struct panfrost_bo **)util_sparse_array_get(&dev->bo_slot_map, bo->slot) =
      bo;
   bo->flags = flags | PAN_BO_INVISIBLE | PAN_BO_GPU_VA_ONLY;
   bo->dev = dev;
   bo->ptr.gpu = va;
   bo->ptr.cpu = NULL;
   p_atomic_set(&bo->refcnt, 1);
   /* 从这里起各上下文的提交都记进设备的 gpu_va_sync（pan_device.h） */
   p_atomic_inc(&dev->gpu_va_live);

   panfrost_bo_cache_note_new_bo(kmod_bo->size);

   if (label)
      panfrost_bo_set_label(bo, label);

   *out_va = va;
   return bo;
}
#endif

#ifdef _WIN32
/* 放掉访问记录持有的栅栏引用。只在 BO 不再被任何人引用、也不在缓存里时调用
 * （释放路径），这时没有并发的读写者，不取 sync_lock。 */
static void
panfrost_bo_sync_release_all(struct panfrost_bo *bo)
{
   for (uint32_t i = 0; i < bo->sync.count; i++)
      panfrost_fence_holder_unref(
         (struct panfrost_fence_holder *)bo->sync.entries[i].owner);
   bo->sync.count = 0;
}

/* pan_bo_sync.h 驱动循环一层的回调：锁是这块 BO 的 sync_lock，栅栏持有者是
 * panfrost_fence_holder，等待原语是 pan_wddm_fence_wait_from_cpu。 */
static void
panfrost_bo_sync_lock(void *bo)
{
   simple_mtx_lock(&((struct panfrost_bo *)bo)->sync_lock);
}

static void
panfrost_bo_sync_unlock(void *bo)
{
   simple_mtx_unlock(&((struct panfrost_bo *)bo)->sync_lock);
}

static uint64_t
panfrost_bo_sync_read(const void *owner)
{
   const struct panfrost_fence_holder *holder = owner;

   return pan_wddm_fence_read(&holder->fence);
}

static void
panfrost_bo_sync_ref(const void *owner)
{
   panfrost_fence_holder_ref((struct panfrost_fence_holder *)owner);
}

static void
panfrost_bo_sync_unref(const void *owner)
{
   panfrost_fence_holder_unref((struct panfrost_fence_holder *)owner);
}

static int
panfrost_bo_sync_wait(void *pbo, uint32_t n, const void *const *owners,
                      const uint64_t *points, bool wait_any, uint64_t deadline)
{
   struct panfrost_bo *bo = pbo;
   struct pan_wddm_fence fences[PAN_BO_SYNC_SLOTS];

   assert(n <= PAN_BO_SYNC_SLOTS);
   for (uint32_t i = 0; i < n; i++)
      fences[i] = ((const struct panfrost_fence_holder *)owners[i])->fence;

   return pan_wddm_fence_wait_from_cpu(bo->dev->kmod.dev, n, fences, points,
                                       wait_any, deadline);
}

static bool
panfrost_bo_sync_deadline_passed(uint64_t deadline)
{
   return deadline != OS_TIMEOUT_INFINITE &&
          deadline <= (uint64_t)os_time_get_nano();
}

static void
panfrost_bo_sync_sleep_us(unsigned us)
{
   os_time_sleep(us);
}

static void
panfrost_bo_sync_note_full(void *pbo, uint32_t in_flight, uint64_t point)
{
   struct panfrost_bo *bo = pbo;
   const uint64_t nth = p_atomic_inc_return(&bo_cache_stats.sync_full_waits);

   if (nth <= PANFROST_BO_CACHE_LOG_FIRST)
      mesa_logi("panfrost: BO access record full (bo=%p alloc=0x%zx "
                "size=%zu, %u contexts in flight, slots=%u); waiting for one "
                "of them before recording point %" PRIu64 " (wait %" PRIu64
                ")", (void *)bo, panfrost_bo_handle(bo),
                panfrost_bo_size(bo), in_flight, PAN_BO_SYNC_SLOTS, point, nth);
}

static void
panfrost_bo_sync_note_dropped(void *pbo, uint64_t point, bool write, int ret)
{
   struct panfrost_bo *bo = pbo;
   const uint64_t dropped = p_atomic_inc_return(&bo_cache_stats.sync_dropped);

   if (dropped <= PANFROST_BO_CACHE_LOG_FIRST)
      mesa_loge("panfrost: BO access not recorded (bo=%p alloc=0x%zx, "
                "point %" PRIu64 " write=%u): waiting for a slot returned "
                "%d, device_removed=%u (dropped %" PRIu64 ")",
                (void *)bo, panfrost_bo_handle(bo), point, (unsigned)write, ret,
                (unsigned)pan_wddm_kmod_dev_is_removed(bo->dev->kmod.dev),
                dropped);
}

static const struct pan_bo_sync_ops panfrost_bo_sync_ops = {
   .lock = panfrost_bo_sync_lock,
   .unlock = panfrost_bo_sync_unlock,
   .read = panfrost_bo_sync_read,
   .ref = panfrost_bo_sync_ref,
   .unref = panfrost_bo_sync_unref,
   .wait = panfrost_bo_sync_wait,
   .deadline_passed = panfrost_bo_sync_deadline_passed,
   .sleep_us = panfrost_bo_sync_sleep_us,
   .note_full = panfrost_bo_sync_note_full,
   .note_dropped = panfrost_bo_sync_note_dropped,
};
#endif

static void
panfrost_bo_free(struct panfrost_bo *bo)
{
   MESA_TRACE_FUNC();

   struct pan_kmod_bo *kmod_bo = bo->kmod_bo;
   struct pan_kmod_vm *vm = bo->dev->kmod.vm;
   uint64_t gpu_va = bo->ptr.gpu;
   const bool gpu_va_only = bo->flags & PAN_BO_GPU_VA_ONLY;
#ifdef _WIN32
   struct panfrost_device *slot_dev = bo->dev;
   uint32_t slot = bo->slot;
   panfrost_bo_sync_release_all(bo);
#endif

   /* BO will be freed with the sparse array, but zero to indicate free */
   memset(bo, 0, sizeof(*bo));
#ifdef _WIN32
   util_idalloc_mt_free(&slot_dev->bo_slots, slot);
#endif

   /* 只有 GPU 地址的 BO 没有本层的 UNMAP 可做：段里漏下的映射随 kmod 在
    * 释放时按预留起点整段 Free（wddm_bo_free），这里只放分配 */
   if (gpu_va_only) {
#ifdef _WIN32
      p_atomic_dec(&slot_dev->gpu_va_live);
#endif
      pan_kmod_bo_put(kmod_bo);
      return;
   }

   struct pan_kmod_vm_op vm_op = {
      .type = PAN_KMOD_VM_OP_TYPE_UNMAP,
      .va =
         {
            .start = gpu_va,
            .size = kmod_bo->size,
         },
   };

   ASSERTED int ret = pan_kmod_vm_bind(
      vm, PAN_KMOD_VM_OP_MODE_DEFER_TO_NEXT_IDLE_POINT, &vm_op, 1);
   assert(!ret);

   pan_kmod_bo_put(kmod_bo);
}

#ifdef _WIN32
/* 阻塞等待的绝对截止时刻。gallium 的超时是相对纳秒（INT64_MAX = 不限），等待原语
 * 要绝对纳秒、不限写 OS_TIMEOUT_INFINITE（pan_wddm_fence.h）。 */
static uint64_t
panfrost_bo_wait_deadline(int64_t timeout_ns)
{
   const int64_t now = os_time_get_nano();

   if (timeout_ns >= INT64_MAX - now)
      return OS_TIMEOUT_INFINITE;
   return (uint64_t)(now + MAX2(timeout_ns, 0));
}

/* 等访问记录里尚未到点的各项。做法见 pan_bo_sync.h：每个上下文的提交栅栏到点
 * 即该上下文此前的提交全部完成，逐项等到就是这块 BO 上记过的 GPU 访问全部完成。
 * 循环与判定在 pan_bo_sync_wait_records（主机单测驱动同一份）。超时 0 只读值，
 * 不进内核。 */
static bool
panfrost_bo_wait_records(struct panfrost_bo *bo, int64_t timeout_ns,
                         bool wait_readers)
{
   const bool nonblocking = timeout_ns == 0;

   return pan_bo_sync_wait_records(
      &bo->sync, &panfrost_bo_sync_ops, bo, nonblocking,
      nonblocking ? 0 : panfrost_bo_wait_deadline(timeout_ns), wait_readers);
}

void
panfrost_bo_note_access(struct panfrost_bo *bo,
                        struct panfrost_fence_holder *holder, uint64_t point,
                        bool write)
{
   /* 点 0 = 本上下文没有成功提交过，没有可记的工作。记录已满时的等待、设备丢失时
    * 不记与两条日志都在 pan_bo_sync_note 与上面的回调里。 */
   (void)pan_bo_sync_note(&bo->sync, &panfrost_bo_sync_ops, bo, holder, point,
                          write, NULL);
}

void
panfrost_bo_sync_pending_note(struct panfrost_bo *bo,
                              const struct panfrost_fence_holder *self,
                              bool wait_readers, struct pan_map_wait_note *n)
{
   uint64_t points[PAN_BO_SYNC_SLOTS];
   uint64_t current[PAN_BO_SYNC_SLOTS];
   bool is_self[PAN_BO_SYNC_SLOTS];
   uint32_t count;

   /* 锁内只读各项的点与栅栏值（同 pan_bo_sync_wait_records 的锁内一段），不加
    * 引用、不等 */
   panfrost_bo_sync_lock(bo);
   count = bo->sync.count;
   for (uint32_t i = 0; i < count; i++) {
      const struct pan_bo_sync_entry *e = &bo->sync.entries[i];

      points[i] = pan_bo_sync_entry_point(e, wait_readers);
      current[i] = panfrost_bo_sync_read(e->owner);
      is_self[i] = e->owner == (const void *)self;
   }
   panfrost_bo_sync_unlock(bo);

   pan_map_wait_note_records(n, count, points, current, is_self);
}

static struct pan_bo_sync_wait_item *
panfrost_bo_wait_set_items(void *set, uint32_t *count)
{
   struct util_dynarray *items = set;

   *count = util_dynarray_num_elements(items, struct pan_bo_sync_wait_item);
   return util_dynarray_begin(items);
}

static struct pan_bo_sync_wait_item *
panfrost_bo_wait_set_grow(void *set)
{
   return util_dynarray_grow((struct util_dynarray *)set,
                             struct pan_bo_sync_wait_item, 1);
}

static const struct pan_bo_sync_wait_set_ops panfrost_bo_wait_set_ops = {
   .items = panfrost_bo_wait_set_items,
   .grow = panfrost_bo_wait_set_grow,
};

bool
panfrost_bo_collect_gpu_waits(struct panfrost_bo *bo,
                              struct panfrost_fence_holder *self, bool write,
                              struct util_dynarray *items)
{
   return pan_bo_sync_collect_gpu_waits(&bo->sync, &panfrost_bo_sync_ops, bo,
                                        self, write, &panfrost_bo_wait_set_ops,
                                        items);
}

void
panfrost_bo_wait_set_release(struct util_dynarray *items)
{
   util_dynarray_foreach(items, struct pan_bo_sync_wait_item, item)
      panfrost_fence_holder_unref((struct panfrost_fence_holder *)item->owner);
   util_dynarray_clear(items);
}

/* 只有 GPU 地址的资源的访问记录（panfrost_device 的 gpu_va_sync）：与 BO 的记录
 * 同一层（pan_bo_sync.h），锁是设备的 gpu_va_sync_lock，回调的 bo 参数是设备。 */
static void
panfrost_gpu_va_sync_lock(void *pdev)
{
   simple_mtx_lock(&((struct panfrost_device *)pdev)->gpu_va_sync_lock);
}

static void
panfrost_gpu_va_sync_unlock(void *pdev)
{
   simple_mtx_unlock(&((struct panfrost_device *)pdev)->gpu_va_sync_lock);
}

static int
panfrost_gpu_va_sync_wait(void *pdev, uint32_t n, const void *const *owners,
                          const uint64_t *points, bool wait_any,
                          uint64_t deadline)
{
   struct panfrost_device *dev = pdev;
   struct pan_wddm_fence fences[PAN_BO_SYNC_SLOTS];

   assert(n <= PAN_BO_SYNC_SLOTS);
   for (uint32_t i = 0; i < n; i++)
      fences[i] = ((const struct panfrost_fence_holder *)owners[i])->fence;

   return pan_wddm_fence_wait_from_cpu(dev->kmod.dev, n, fences, points,
                                       wait_any, deadline);
}

static void
panfrost_gpu_va_sync_note_full(void *pdev, uint32_t in_flight, uint64_t point)
{
   (void)pdev;
   if (panfrost_bo_stats_note(PANFROST_BO_STAT_GPU_VA_SYNC_FULL) == 1)
      mesa_logi("panfrost: tiled-resource access record full (%u contexts in "
                "flight, slots=%u); waiting for one of them before recording "
                "point %" PRIu64 "; later occurrences are counted in the BO "
                "cache stats line (gpu_va_sync_full)",
                in_flight, PAN_BO_SYNC_SLOTS, point);
}

static void
panfrost_gpu_va_sync_note_dropped(void *pdev, uint64_t point, bool write,
                                  int ret)
{
   struct panfrost_device *dev = pdev;

   (void)write;
   if (panfrost_bo_stats_note(PANFROST_BO_STAT_GPU_VA_SYNC_DROPPED) == 1)
      mesa_loge("panfrost: tiled-resource access not recorded (point %" PRIu64
                "): waiting for a slot returned %d, device_removed=%u; later "
                "occurrences are counted in the BO cache stats line "
                "(gpu_va_sync_dropped)",
                point, ret,
                (unsigned)pan_wddm_kmod_dev_is_removed(dev->kmod.dev));
}

static const struct pan_bo_sync_ops panfrost_gpu_va_sync_ops = {
   .lock = panfrost_gpu_va_sync_lock,
   .unlock = panfrost_gpu_va_sync_unlock,
   .read = panfrost_bo_sync_read,
   .ref = panfrost_bo_sync_ref,
   .unref = panfrost_bo_sync_unref,
   .wait = panfrost_gpu_va_sync_wait,
   .deadline_passed = panfrost_bo_sync_deadline_passed,
   .sleep_us = panfrost_bo_sync_sleep_us,
   .note_full = panfrost_gpu_va_sync_note_full,
   .note_dropped = panfrost_gpu_va_sync_note_dropped,
};

void
panfrost_device_note_gpu_va_access(struct panfrost_device *dev,
                                   struct panfrost_fence_holder *holder,
                                   uint64_t point)
{
   /* 没有只有 GPU 地址的资源时，批次不可能用到它们，不记 */
   if (!p_atomic_read(&dev->gpu_va_live))
      return;

   (void)pan_bo_sync_note(&dev->gpu_va_sync, &panfrost_gpu_va_sync_ops, dev,
                          holder, point, true, NULL);
}

bool
panfrost_device_wait_gpu_va_idle(struct panfrost_device *dev)
{
   return pan_bo_sync_wait_records(&dev->gpu_va_sync, &panfrost_gpu_va_sync_ops,
                                   dev, false, OS_TIMEOUT_INFINITE, true);
}

void
panfrost_device_gpu_va_sync_fini(struct panfrost_device *dev)
{
   for (uint32_t i = 0; i < dev->gpu_va_sync.count; i++)
      panfrost_fence_holder_unref(
         (struct panfrost_fence_holder *)dev->gpu_va_sync.entries[i].owner);
   dev->gpu_va_sync.count = 0;
}
#endif

/* Returns true if the BO is ready, false otherwise.
 * access_type is encoding the type of access one wants to ensure is done.
 * Waiting is always done for writers, but if wait_readers is set then readers
 * are also waited for.
 */
bool
panfrost_bo_wait(struct panfrost_bo *bo, int64_t timeout_ns, bool wait_readers)
{
   MESA_TRACE_FUNC();

#ifdef _WIN32
   /* 按访问记录逐个上下文等（pan_bo_sync.h）。不看 panfrost_bo::gpu_access：
    * 同进程所有上下文共用同一个 BO 对象，那个缓存位被任一上下文的一次等待清 0
    * 就会放过别的上下文还没完成的访问。共享（导入、导出）的 BO 只记本进程的
    * 访问；别的进程的访问由前端的共享同步负责。 */
   if (!panfrost_bo_wait_records(bo, timeout_ns, wait_readers))
      return false;

   bo->gpu_access = 0;
   return true;
#else
   /* If the BO has been exported or imported we can't rely on the cached
    * state, we need to call the WAIT_BO ioctl.
    */
   if (!(bo->flags & PAN_BO_SHARED)) {
      /* If ->gpu_access is 0, the BO is idle, no need to wait. */
      if (!bo->gpu_access)
         return true;

      /* If the caller only wants to wait for writers and no
       * writes are pending, we don't have to wait.
       */
      if (!wait_readers && !(bo->gpu_access & PAN_BO_ACCESS_WRITE))
         return true;
   }

   if (pan_kmod_bo_wait(bo->kmod_bo, timeout_ns, !wait_readers)) {
      /* Set gpu_access to 0 so that the next call to bo_wait()
       * doesn't have to call the WAIT_BO ioctl.
       */
      bo->gpu_access = 0;
      return true;
   }

   return false;
#endif
}

/* Helper to calculate the bucket index of a BO */

static unsigned
pan_bucket_index(unsigned size)
{
   /* Round down to POT to compute a bucket index */

   unsigned bucket_index = util_logbase2(size);

   /* Clamp the bucket index; all huge allocations will be
    * sorted into the largest bucket */

   bucket_index = CLAMP(bucket_index, MIN_BO_CACHE_BUCKET, MAX_BO_CACHE_BUCKET);

   /* Reindex from 0 */
   return (bucket_index - MIN_BO_CACHE_BUCKET);
}

static struct list_head *
pan_bucket(struct panfrost_device *dev, unsigned size)
{
   return &dev->bo_cache.buckets[pan_bucket_index(size)];
}

static void
panfrost_bo_cache_note_fetch_miss(size_t size, uint32_t flags,
                                  enum panfrost_bo_cache_miss_reason reason)
{
   uint64_t n;
   const char *name;

   switch (reason) {
   case PANFROST_BO_CACHE_MISS_BUCKET_EMPTY:
      n = p_atomic_inc_return(&bo_cache_stats.miss_bucket_empty);
      name = "bucket empty";
      break;
   case PANFROST_BO_CACHE_MISS_BUSY:
      n = p_atomic_inc_return(&bo_cache_stats.miss_busy);
      name = "busy";
      break;
   case PANFROST_BO_CACHE_MISS_FLAGS:
      n = p_atomic_inc_return(&bo_cache_stats.miss_flags);
      name = "flags";
      break;
   default:
      n = p_atomic_inc_return(&bo_cache_stats.miss_other);
      name = "other";
      break;
   }

   if (n <= PANFROST_BO_CACHE_LOG_FIRST)
      mesa_logi("panfrost: BO cache fetch miss, size=%zu flags=0x%x reason=%s "
                "(miss %" PRIu64 ")", size, flags, name, n);
}

/* panfrost_bo_cache_fetch_core 的回调：cb 是 panfrost_device */
static void
panfrost_bo_cache_fetch_lock(void *cb)
{
   simple_mtx_lock(&((struct panfrost_device *)cb)->bo_cache.lock);
}

static void
panfrost_bo_cache_fetch_unlock(void *cb)
{
   simple_mtx_unlock(&((struct panfrost_device *)cb)->bo_cache.lock);
}

static bool
panfrost_bo_cache_fetch_wait(void *cb, struct panfrost_bo *bo,
                             int64_t timeout_ns)
{
   (void)cb;
   return panfrost_bo_wait(bo, timeout_ns, true);
}

static bool
panfrost_bo_cache_fetch_reclaim(void *cb, struct panfrost_bo *bo)
{
   (void)cb;
   return pan_kmod_bo_make_unevictable(bo->kmod_bo);
}

static void
panfrost_bo_cache_fetch_free(void *cb, struct panfrost_bo *bo)
{
   (void)cb;
   panfrost_bo_free(bo);
}

static const struct panfrost_bo_cache_fetch_ops panfrost_bo_cache_fetch_ops = {
   .lock = panfrost_bo_cache_fetch_lock,
   .unlock = panfrost_bo_cache_fetch_unlock,
   .wait = panfrost_bo_cache_fetch_wait,
   .reclaim = panfrost_bo_cache_fetch_reclaim,
   .free = panfrost_bo_cache_fetch_free,
};

#ifdef _WIN32
/* 有界等待前在锁内读出的候选块诊断值，供等待超时行写读数用。point 是这块 BO
 * 访问记录里最大的读写点（等待要等的就是它），fence_now 与 submitted 是该
 * 记录项所属时间线的监视栅栏当前值与已提交给内核的最大点。 */
struct panfrost_bo_cache_wait_info {
   uint64_t point;
   uint64_t fence_now;
   uint64_t submitted;
};

/* 有界等待前在 bo_cache.lock 内找候选块并读诊断值：与取出循环同一桶、同一次
 * 序与判定（pan_bo.h 的 panfrost_bo_cache_entry_action），扫到第一块"大小、
 * 标志都合适但忙"的块就停下，锁内读它访问记录里最大的读写点、该记录项的
 * 监视栅栏当前值（pan_wddm_fence_read）与该时间线已提交给内核的最大点
 * （pan_wddm_fence_submitted_max）。扫到空闲块说明这一趟用不着等，返回 false；
 * 桶空或全不合适同样返回 false，调用方照旧等待，行为与不读时相同。判忙只读
 * 栅栏值，不进内核，锁内可调。 */
static bool
panfrost_bo_cache_probe_busy(struct panfrost_device *dev, size_t size,
                             uint32_t flags,
                             struct panfrost_bo_cache_wait_info *out)
{
   struct list_head *bucket = pan_bucket(dev, size);
   bool found = false;

   memset(out, 0, sizeof(*out));

   simple_mtx_lock(&dev->bo_cache.lock);
   list_for_each_entry_safe(struct panfrost_bo, entry, bucket, bucket_link) {
      /* 判定次序与取出循环相同：先大小、再标志、最后判忙 */
      if (panfrost_bo_size(entry) < size)
         continue;
      if (entry->flags != flags)
         continue;
      if (panfrost_bo_wait(entry, 0, true))
         break;   /* 空闲：取出循环会取走它，不必等 */

      /* 忙块：锁内读访问记录（sync_lock 是最内层的锁，锁内只读栅栏值）。
       * 判忙已保证至少一项没到点，这里防御性处理没有记录的情形。 */
      simple_mtx_lock(&entry->sync_lock);
      const struct panfrost_fence_holder *pick = NULL;
      uint64_t max_point = 0;

      for (uint32_t i = 0; i < entry->sync.count; i++) {
         const struct pan_bo_sync_entry *e = &entry->sync.entries[i];

         if (e->read_point > max_point) {
            max_point = e->read_point;
            pick = (const struct panfrost_fence_holder *)e->owner;
         }
      }

      if (pick) {
         out->point = max_point;
         out->fence_now = pan_wddm_fence_read(&pick->fence);
         out->submitted = pan_wddm_fence_submitted_max(&pick->fence);
         found = true;
      }
      simple_mtx_unlock(&entry->sync_lock);
      break;
   }
   simple_mtx_unlock(&dev->bo_cache.lock);

   return found;
}
#endif

/* Tries to fetch a BO of sufficient size with the appropriate flags from the
 * BO cache. If it succeeds, it returns that BO and removes the BO from the
 * cache. If it fails, it returns NULL signaling the caller to allocate a new
 * BO.
 *
 * timeout_ns：0 = 只查一次（非阻塞），其余 = 在"大小、标志都合适但 GPU 还在用"
 * 的那一块上最多等这么久。超时或设备丢失都返回 NULL，绝不把仍被 GPU 使用的块交
 * 出去。miss_out 给出没取中的原因，调用方据此决定要不要再阻塞等一次。
 * wait_info（Windows）：调用方等待前经 panfrost_bo_cache_probe_busy 读出的候选
 * 块诊断值；等待超时行把它追加在行尾。NULL = 不追加。
 *
 * busy_out：桶里大小、标志都合适而仍忙的块数（普通块扫到第一块忙的就停，至多
 * 为 1；带 PAN_BO_BOUNDED_REUSE 的请求是总数）。NULL = 不要。
 *
 * 循环在 pan_bo.h 的 panfrost_bo_cache_fetch_core（锁内只判定与摘出，忙的那一块
 * 放锁之后再等，主机单测驱动同一份）；这里接上锁、判忙、收回与释放，并写统计与
 * 日志。
 */
static struct panfrost_bo *
panfrost_bo_cache_fetch(struct panfrost_device *dev, size_t size,
                        uint32_t flags, const char *label, int64_t timeout_ns,
                        const struct panfrost_bo_cache_wait_info *wait_info,
                        enum panfrost_bo_cache_miss_reason *miss_out,
                        unsigned *busy_out)
{
   struct panfrost_bo_cache_fetch_result r;

   panfrost_bo_cache_fetch_core(pan_bucket(dev, size), &dev->bo_cache.lru,
                                size, flags, timeout_ns,
                                &panfrost_bo_cache_fetch_ops, dev, &r);

   if (busy_out)
      *busy_out = r.scan.busy;

   if (r.wait_hit)
      p_atomic_inc(&bo_cache_stats.wait_hit);

   struct panfrost_bo *bo = r.bo;

   if (bo) {
      uint64_t n = p_atomic_inc_return(&bo_cache_stats.fetch_hit);

      if (n <= PANFROST_BO_CACHE_LOG_FIRST)
         mesa_logi("panfrost: BO cache fetch hit, size=%zu flags=0x%x "
                   "(hit %" PRIu64 ")", panfrost_bo_size(bo), flags, n);
   } else {
      enum panfrost_bo_cache_miss_reason reason =
         panfrost_bo_cache_miss_from_scan(&r.scan);

      panfrost_bo_cache_note_fetch_miss(size, flags, reason);

      /* 阻塞那趟等到超时也没等到：分配新 BO，并写清是哪种等待失败。读数取自
       * 调用方等待前在锁内读出的候选块（等待与读数之间缓存可能变化，读数只作
       * 诊断）。 */
      if (r.waited_and_failed) {
         uint64_t n = p_atomic_inc_return(&bo_cache_stats.wait_timeout);

         if (n <= PANFROST_BO_CACHE_LOG_FIRST) {
            if (wait_info)
               mesa_loge("panfrost: BO cache wait timed out, size=%zu "
                         "flags=0x%x timeout_ms=%" PRId64 ", allocating a new "
                         "BO (timeout %" PRIu64 "), point=%" PRIu64
                         " fence_now=%" PRIu64 " submitted=%" PRIu64,
                         size, flags, timeout_ns / 1000000, n,
                         wait_info->point, wait_info->fence_now,
                         wait_info->submitted);
            else
               mesa_loge("panfrost: BO cache wait timed out, size=%zu flags=0x%x "
                         "timeout_ms=%" PRId64 ", allocating a new BO "
                         "(timeout %" PRIu64 ")",
                         size, flags, timeout_ns / 1000000, n);
         }
      }

      if (miss_out)
         *miss_out = reason;
   }

   return bo;
}

static void
panfrost_bo_cache_evict_stale_bos(struct panfrost_device *dev)
{
   /* os_time_get_nano() 即 C11 的 timespec_get(TIME_MONOTONIC)：Linux 上与
    * clock_gettime(CLOCK_MONOTONIC) 同源，秒数（以及下面 2 秒的余量）不变。
    * Windows 没有 clock_gettime。
    */
   int64_t now_sec = os_time_get_nano() / NSEC_PER_SEC;
   list_for_each_entry_safe(struct panfrost_bo, entry, &dev->bo_cache.lru,
                            lru_link) {
      /* 过期判定见 pan_bo.h 的 panfrost_bo_cache_evict_action：最近 2 秒用过的
       * 留下（上游的 1 秒 + 2 秒整秒余量）；过期但 GPU 还在用的也留下——把还在
       * 飞的分区释放掉，GPU 会读到已释放的分配。年轻的条目先判年龄、不碰 fence，
       * Linux 上就不会为每次放入多一次 WAIT_BO。
       */
      if (!panfrost_bo_cache_is_stale(now_sec, entry->last_used))
         break;

      enum panfrost_bo_cache_evict_action action =
         panfrost_bo_cache_evict_action(now_sec, entry->last_used,
                                        panfrost_bo_wait(entry, 0, true));

      if (action == PANFROST_BO_CACHE_KEEP_BUSY) {
         uint64_t n = p_atomic_inc_return(&bo_cache_stats.evict_stale_busy);

         if (n <= PANFROST_BO_CACHE_LOG_FIRST)
            mesa_logi("panfrost: BO cache keeps a busy stale BO, size=%zu "
                      "age=%" PRId64 "s (kept %" PRIu64 ")",
                      panfrost_bo_size(entry), now_sec - entry->last_used, n);
         continue;
      }

      list_del(&entry->bucket_link);
      list_del(&entry->lru_link);

      {
         uint64_t n = p_atomic_inc_return(&bo_cache_stats.evict_stale);

         if (n <= PANFROST_BO_CACHE_LOG_FIRST)
            mesa_logi("panfrost: BO cache evict stale, size=%zu age=%" PRId64
                      "s (stale %" PRIu64 ")",
                      panfrost_bo_size(entry), now_sec - entry->last_used, n);
      }

      panfrost_bo_free(entry);
   }
}

/* 尝试把 BO 放进缓存。返回缓存没有收下的 BO 由调用方怎样处理
 *（pan_bo.h 的 panfrost_bo_release_action）。
 * 调用方持 bo_map_lock；这里不做阻塞等待。 */

static enum panfrost_bo_release_action
panfrost_bo_cache_put(struct panfrost_bo *bo)
{
   struct panfrost_device *dev = bo->dev;

   if (bo->flags & PAN_BO_SHARED || dev->debug & PAN_DBG_NO_CACHE)
      return PANFROST_BO_RELEASE_FREE;

   /* 只有 GPU 地址的 BO 不能从缓存复用：它的地址段只属它自己，缓存取出
    * 会让两块资源共用一段地址 */
   if (bo->flags & PAN_BO_GPU_VA_ONLY)
      return PANFROST_BO_RELEASE_FREE;

#ifdef _WIN32
   /* 超过上限的块不进缓存：进了缓存就会被让出，被 VidMm 丢弃后再收回复用时，
    * 重新驻留的失败没有返回值可查（见 pan_bo.h 的
    * panfrost_bo_cache_put_action）。调用方随即销毁它；销毁不带"假定未使用"
    * 标志，VidMm 等已排队的命令执行完再销毁，与共享 BO 的销毁同一条路。 */
   {
      const uint64_t max_bytes = panfrost_bo_cache_max_bytes();

      if (panfrost_bo_cache_put_action(panfrost_bo_size(bo), max_bytes) ==
          PANFROST_BO_CACHE_PUT_FREE_LARGE) {
         uint64_t n = p_atomic_inc_return(&bo_cache_stats.put_skip_large);

         if (n <= PANFROST_BO_CACHE_LOG_FIRST)
            mesa_logi("panfrost: BO cache put skipped, size=%zu flags=0x%x "
                      "alloc=0x%zx exceeds %s=%" PRIu64 "; destroyed instead "
                      "of cached and offered (large %" PRIu64 ")",
                      panfrost_bo_size(bo), bo->flags, panfrost_bo_handle(bo),
                      PANFROST_BO_CACHE_MAX_BYTES_ENV, max_bytes, n);

         /* 缓存里忙的块不销毁；这里不经缓存，所以调用方先等 GPU 用完再销毁
          * （在 bo_map_lock 之外等）。设备丢失时等待返回假，照样销毁。 */
         return PANFROST_BO_RELEASE_WAIT_THEN_FREE;
      }
   }
#endif

   /* Must be first */
   simple_mtx_lock(&dev->bo_cache.lock);

   struct list_head *bucket = pan_bucket(dev, MAX2(panfrost_bo_size(bo), 4096));

   /* 先清掉这一层的 CPU 指针，再让出。WDDM 后端的
    * bo_make_evictable 在调内核之前就丢整 BO 的 Lock2 映射，让出成功与失败都
    * 一样，所以先前拿到的 ptr.cpu 一律失效，留着就是悬空
    * 指针。上面 panfrost_bo_unreference 的 munmap 在 WDDM 上只是清指针、不解
    * 映射（pan_kmod.h 的 pan_kmod_bo_munmap），解映射由让出或 bo_free 做；别的后端上
    * ptr.cpu 在这里本来就是 NULL，清一下不改变行为。
    */
   bo->ptr.cpu = NULL;

   pan_kmod_bo_make_evictable(bo->kmod_bo);

   /* Add us to the bucket */
   list_addtail(&bo->bucket_link, bucket);

   /* Add us to the LRU list and update the last_used field. */
   list_addtail(&bo->lru_link, &dev->bo_cache.lru);
   bo->last_used = os_time_get_nano() / NSEC_PER_SEC;

   /* Let's do some cleanup in the BO cache while we hold the
    * lock.
    */
   panfrost_bo_cache_evict_stale_bos(dev);

   /* Update the label to help debug BO cache memory usage issues */
   panfrost_bo_set_label(bo, "Unused (BO cache)");

   {
      uint64_t n = p_atomic_inc_return(&bo_cache_stats.put);

      if (n <= PANFROST_BO_CACHE_LOG_FIRST)
         mesa_logi("panfrost: BO cache put, size=%zu flags=0x%x "
                   "(put %" PRIu64 ")", panfrost_bo_size(bo), bo->flags, n);
   }

   /* Must be last */
   simple_mtx_unlock(&dev->bo_cache.lock);
   return PANFROST_BO_RELEASE_CACHED;
}

/* Evicts all BOs from the cache. Called during context
 * destroy or during low-memory situations (to free up
 * memory that may be unused by us just sitting in our
 * cache, but still reserved from the perspective of the
 * OS) */

/* 全部淘汰分两种。设备销毁时 GPU 已经不在，忙的也能释放
 * （device_teardown = true）；分配失败这条路径上 GPU 还在用，只放空闲的
 * （device_teardown = false），忙的留下——把还未完成的分配释放掉会让 GPU 读到
 * 已销毁的块。 */
static void
panfrost_bo_cache_evict_all_impl(struct panfrost_device *dev,
                                 bool device_teardown)
{
   simple_mtx_lock(&dev->bo_cache.lock);
   for (unsigned i = 0; i < ARRAY_SIZE(dev->bo_cache.buckets); ++i) {
      struct list_head *bucket = &dev->bo_cache.buckets[i];

      list_for_each_entry_safe(struct panfrost_bo, entry, bucket, bucket_link) {
         /* 设备销毁时 GPU 已经不在，不必再查 fence；分配失败路径要查 */
         if (!panfrost_bo_cache_all_evict_can_free(
                device_teardown ? true : panfrost_bo_wait(entry, 0, true),
                device_teardown)) {
            uint64_t n = p_atomic_inc_return(&bo_cache_stats.evict_all_busy);

            if (n <= PANFROST_BO_CACHE_LOG_FIRST)
               mesa_logi("panfrost: BO cache keeps a busy BO during evict all, "
                         "size=%zu (kept %" PRIu64 ")",
                         panfrost_bo_size(entry), n);
            continue;
         }

         list_del(&entry->bucket_link);
         list_del(&entry->lru_link);

         {
            uint64_t n = p_atomic_inc_return(&bo_cache_stats.evict_all);

            if (n <= PANFROST_BO_CACHE_LOG_FIRST)
               mesa_logi("panfrost: BO cache evict all, size=%zu teardown=%s "
                         "(all %" PRIu64 ")",
                         panfrost_bo_size(entry),
                         device_teardown ? "yes" : "no", n);
         }

         panfrost_bo_free(entry);
      }
   }
   simple_mtx_unlock(&dev->bo_cache.lock);
}

void
panfrost_bo_cache_evict_all(struct panfrost_device *dev)
{
   panfrost_bo_cache_evict_all_impl(dev, true);
}

int
panfrost_bo_mmap(struct panfrost_bo *bo)
{
   MESA_TRACE_FUNC();
   const uint64_t timing_map = pan_batch_timing_begin();

   if (bo->ptr.cpu)
      return 0;

   /* 只有 GPU 地址的 BO 不建 CPU 映射：内容在平铺池的分配里，这块 BO 只是
    * 身份与地址段。照样写 reason，便于平铺资源的复制路径改用暂存与 blit。 */
   if (bo->flags & PAN_BO_GPU_VA_ONLY) {
      static unsigned no_cpu_map_logs;

      if (no_cpu_map_logs < 8) {
         no_cpu_map_logs++;
         mesa_loge("panfrost: refused to CPU-map the GPU-address-only BO "
                   "gpu=0x%" PRIx64 " size=%zu flags=0x%x; it carries no CPU "
                   "mapping", (uint64_t)bo->ptr.gpu, panfrost_bo_size(bo),
                   bo->flags);
      }
      return -1;
   }

#ifdef _WIN32
   /* 导入的分配 CPU 映射不了（导入模板带 PIPE_RESOURCE_FLAG_UNMAPPABLE，见
    * panfrost_bo_import_wddm）：Lock2 必然失败，不去试。资源的映射经暂存资源
    * （pan_resource.c 的 panfrost_ptr_map）。 */
   if (pan_bo_is_unmappable_import(bo)) {
      static unsigned unmappable_logs;

      if (unmappable_logs < 8) {
         unmappable_logs++;
         mesa_loge("panfrost: refused to CPU-map the imported BO alloc=0x%zx "
                   "size=%zu: the allocation is not CPU-visible "
                   "(PIPE_RESOURCE_FLAG_UNMAPPABLE)", panfrost_bo_handle(bo),
                   panfrost_bo_size(bo));
      }
      return -1;
   }
#endif

   bo->ptr.cpu = pan_kmod_bo_mmap(bo->kmod_bo, 0, panfrost_bo_size(bo),
                                  PROT_READ | PROT_WRITE, MAP_SHARED, NULL);
   if (bo->ptr.cpu == MAP_FAILED) {
      bo->ptr.cpu = NULL;
      return -1;
   }

   /* 分类计时：CPU 映射（WDDM 后端是 Lock2）的时间，只统计建批期间 */
   if (timing_map && bo->dev->timing.in_batch)
      pan_batch_timing_add(&bo->dev->timing.bo_map_ns, timing_map);

   return 0;
}

static void
panfrost_bo_munmap(struct panfrost_bo *bo)
{
   MESA_TRACE_FUNC();

   if (!bo->ptr.cpu)
      return;

#ifdef _WIN32
   /* rk3588gpu-win：os_munmap 在 Windows 无实现；WDDM 的映射是 Lock2 整 BO 缓存映射，
    * 随 bo_free 的 Unlock2 回收，pan_kmod_bo_munmap 对它是 no-op 返回 0（PanVK 同路） */
   if (pan_kmod_bo_munmap(bo->kmod_bo, (void *)(uintptr_t)bo->ptr.cpu,
                          panfrost_bo_size(bo))) {
#else
   if (os_munmap((void *)(uintptr_t)bo->ptr.cpu, panfrost_bo_size(bo))) {
#endif
      mesa_loge("munmap failed: %s", strerror(errno));
      abort();
   }

   bo->ptr.cpu = NULL;
}

struct panfrost_bo *
panfrost_bo_create(struct panfrost_device *dev, size_t size, uint32_t flags,
                   const char *label)
{
   assert(label);
   MESA_TRACE_SCOPE("%s size=%zu label=\"%s\"", __func__, size, label);

   struct panfrost_bo *bo;

   if (dev->debug & PAN_DBG_DUMP) {
      /* Make sure to CPU-map all BOs except growable ones, so that
         we can dump them when PAN_MESA_DEBUG=dump. */
      if (!(flags & PAN_BO_GROWABLE)) {
         flags &= ~PAN_BO_INVISIBLE;
      }
      flags &= ~PAN_BO_DELAY_MMAP;
   }
   /* Kernel will fail (confusingly) with EPERM otherwise */
   assert(size > 0);

   /* To maximize BO cache usage, don't allocate tiny BOs */
   size = ALIGN_POT(size, 4096);

   /* GROWABLE BOs cannot be mmapped */
   if (flags & PAN_BO_GROWABLE)
      assert(flags & PAN_BO_INVISIBLE);

   /* Ideally, we get a BO that's ready in the cache, or allocate a fresh
    * BO. If allocation fails, we can try waiting for something in the
    * cache. But if there's no nothing suitable, we should flush the cache
    * to make space for the new allocation.
    *
    * 只在分配失败后才等缓存（dontwait=false 那趟放在 panfrost_bo_alloc 之后）
    * 是不够的：WDDM 上分配几乎总成功，刚提交的批池 BO 还在 GPU 上用着、缓存
    * 取不中，就会每批新建。因此非阻塞取不中的原因是
    * "仍有大小/标志合适的块但忙"时，先做一次有界阻塞等待，再新建。桶里没有、
    * 标志不符、大小不符都不等：等也等不出合适的块。
    *
    * 有界等待只在 Windows 上做（Linux 分配失败才走下面的无限等待，行为不变）。
    * 等待上限见 PAN_BO_CACHE_WAIT_MS，缺省 50 ms，0 = 不等；点还没提交给内核的
    * 忙块不等（见下面的判定）。超时或设备丢失都返回 NULL，落到新建。
    */
   enum panfrost_bo_cache_miss_reason miss = PANFROST_BO_CACHE_MISS_NONE;
   const uint64_t timing_bo = pan_batch_timing_begin();
   const uint64_t timing_fetch = timing_bo;

   unsigned busy_blocks = 0;

   bo = panfrost_bo_cache_fetch(dev, size, flags, label, 0, NULL, &miss,
                                &busy_blocks);
   bool from_cache = bo != NULL;
#ifdef _WIN32
   /* 设备已移除时忙的块再也空不出来，不等。
    * 等待前先在锁内读候选块的完成点与该时间线已提交给内核的最大点：点没提交
    * （pan_bo.h 的 panfrost_bo_cache_point_submitted）时它的信号包还没排进
    * 内核，下次提交刷新之前栅栏不会到它，等到上限也只是白等，直接新建（上游
    * 在"取不中就新建"上同样不等）；读数也交给超时行写诊断。扫不到候选块时
    * （两次调用之间缓存变了）照旧等待，行为与不读时相同。
    *
    * 带 PAN_BO_BOUNDED_REUSE 的块另看忙块数：达到上限时等待上限换成
    * PAN_BO_CACHE_BOUNDED_WAIT_MS，等最早放入的那一块空闲再复用；没等到才新建，
    * 并写原因（pan_bo.h 的"有上限的复用"与 panfrost_bo_cache_plan_busy）。 */
   if (!bo && !pan_wddm_kmod_dev_is_removed(dev->kmod.dev) &&
       panfrost_bo_cache_miss_can_wait(miss)) {
      const bool bounded = (flags & PAN_BO_BOUNDED_REUSE) != 0;
      const uint64_t max_blocks =
         bounded ? (uint64_t)panfrost_bo_cache_bounded_option(
                      PANFROST_BO_CACHE_BOUNDED_MAX_ENV,
                      PANFROST_BO_CACHE_BOUNDED_MAX_DEFAULT)
                 : 0;
      const int64_t bounded_wait_ns =
         bounded ? panfrost_bo_cache_bounded_option(
                      PANFROST_BO_CACHE_BOUNDED_WAIT_MS_ENV,
                      PANFROST_BO_CACHE_BOUNDED_WAIT_MS_DEFAULT) * 1000000ll
                 : 0;
      struct panfrost_bo_cache_wait_info info;
      const bool have_info =
         panfrost_bo_cache_probe_busy(dev, size, flags, &info);
      const struct panfrost_bo_cache_busy_plan plan =
         panfrost_bo_cache_plan_busy(flags, busy_blocks, max_blocks,
                                     panfrost_bo_cache_wait_timeout_ns(),
                                     bounded_wait_ns, info.point,
                                     info.submitted);
      const char *over_reason = "waiting is disabled";

      if (plan.at_limit)
         p_atomic_inc(&bo_cache_stats.bounded_at_limit);

      switch (plan.action) {
      case PANFROST_BO_CACHE_BUSY_NEW_NO_WAIT:
         break;
      case PANFROST_BO_CACHE_BUSY_NEW_UNSUBMITTED: {
         uint64_t n =
            p_atomic_inc_return(&bo_cache_stats.wait_skipped_unsubmitted);

         if (n <= PANFROST_BO_CACHE_LOG_FIRST)
            mesa_logi("panfrost: BO cache skips waiting for a busy BO "
                      "whose point is not submitted, size=%zu flags=0x%x "
                      "point=%" PRIu64 " fence_now=%" PRIu64
                      " submitted=%" PRIu64 " (skip %" PRIu64 ")",
                      size, flags, info.point, info.fence_now,
                      info.submitted, n);
         over_reason = "the point of the oldest busy block is not submitted";
         break;
      }
      case PANFROST_BO_CACHE_BUSY_WAIT: {
         uint64_t n = p_atomic_inc_return(&bo_cache_stats.wait);

         if (n <= PANFROST_BO_CACHE_LOG_FIRST)
            mesa_logi("panfrost: BO cache waits for a busy BO, size=%zu "
                      "flags=0x%x timeout_ms=%" PRId64 " (wait %" PRIu64
                      ")%s", size, flags, plan.timeout_ns / 1000000, n,
                      plan.at_limit ? "; bounded reuse is at its limit" : "");
         bo = panfrost_bo_cache_fetch(dev, size, flags, label,
                                      plan.timeout_ns,
                                      have_info ? &info : NULL, &miss, NULL);
         from_cache = bo != NULL;
         over_reason = "the wait timed out or the device is lost";
         break;
      }
      }

      /* 达到上限而没取到块：下面新建的一块超过上限。申请不因上限而失败。 */
      if (plan.at_limit && !bo) {
         uint64_t n = p_atomic_inc_return(&bo_cache_stats.bounded_over_limit);

         if (n <= PANFROST_BO_CACHE_LOG_FIRST)
            mesa_loge("panfrost: BO cache bounded reuse goes over its limit: "
                      "label=\"%s\" size=%zu flags=0x%x, %u busy blocks in the "
                      "cache, limit %s=%" PRIu64 ", %s=%" PRId64 ": %s; "
                      "allocating a new block (over limit %" PRIu64 "), "
                      "point=%" PRIu64 " fence_now=%" PRIu64
                      " submitted=%" PRIu64,
                      label, size, flags, busy_blocks,
                      PANFROST_BO_CACHE_BOUNDED_MAX_ENV, max_blocks,
                      PANFROST_BO_CACHE_BOUNDED_WAIT_MS_ENV,
                      bounded_wait_ns / 1000000, over_reason, n, info.point,
                      info.fence_now, info.submitted);
      }
   }
#endif
   if (!bo)
      bo = panfrost_bo_alloc(dev, size, flags, label);
#ifdef _WIN32
   /* 分配回了移除（或此前已移除）就到此为止。下面那次无限
    * 等待在停设备后等不到点：开发板实测，探针的 0 号线程停在这里 */
   if (!bo && pan_wddm_kmod_dev_is_removed(dev->kmod.dev))
      return NULL;
#endif
#ifdef _WIN32
   /* 分配失败后的回退取用有界超时（等待在 bo_cache.lock 之外）：分配失败多半
    * 是显存不足或设备正在移除，阻塞到不限时会让建批停住。沿用阻塞等待的上限
    * （PAN_BO_CACHE_WAIT_MS，缺省 50 ms）。 */
   int64_t fallback_timeout_ns = panfrost_bo_cache_wait_timeout_ns();
#else
   int64_t fallback_timeout_ns = INT64_MAX;
#endif
   if (!bo)
      bo = panfrost_bo_cache_fetch(dev, size, flags, label, fallback_timeout_ns,
                                   NULL, &miss, NULL);
   from_cache = bo != NULL;
   /* 取缓存的这一段到这里为止（含查栅栏与有界等待），分配与映射另计 */
   const uint64_t timing_fetch_end =
      timing_fetch ? (uint64_t)os_time_get_nano() : 0;
   if (!bo) {
      /* 分配失败这条路径上 GPU 还在用，只释放空闲的块 */
      panfrost_bo_cache_evict_all_impl(dev, false);
      bo = panfrost_bo_alloc(dev, size, flags, label);
   }

   if (!bo) {
#ifdef _WIN32
      /* 缓存取不出、新建也失败：写出申请的对象与大小、本设备当时持有的分配与
       * 缓存的累计计数。第 1、10 次与 100 的倍数次写。 */
      static uint32_t create_fails;
      const uint32_t n = p_atomic_inc_return(&create_fails);

      if (n == 1 || n == 10 || n % 100 == 0) {
         struct pan_wddm_kmod_mem_usage usage;

         pan_wddm_kmod_dev_mem_usage(dev->kmod.dev, &usage);
         mesa_loge("panfrost: BO create failed (object=BO label=\"%s\" size=%zu "
                   "flags=0x%x; live allocations made by this device: %u, %"
                   PRIu64 " bytes; device_lost=%u) (%u times)",
                   label, size, flags, usage.bo_count, usage.bo_bytes,
                   (unsigned)pan_wddm_kmod_dev_is_removed(dev->kmod.dev), n);
         panfrost_bo_cache_log_stats("BO create failed");
      }
#endif
      return NULL;
   }

   /* Only mmap now if we know we need to. For CPU-invisible buffers, we
    * never map since we don't care about their contents; they're purely
    * for GPU-internal use. But we do trace them anyway. */

   if (!(flags & (PAN_BO_INVISIBLE | PAN_BO_DELAY_MMAP))) {
      if (panfrost_bo_mmap(bo)) {
         panfrost_bo_free(bo);
         return NULL;
      }
   }

   p_atomic_set(&bo->refcnt, 1);

   if (dev->debug & (PAN_DBG_TRACE | PAN_DBG_SYNC)) {
      if (flags & PAN_BO_INVISIBLE)
         pandecode_inject_mmap(dev->decode_ctx, bo->ptr.gpu, NULL,
                               panfrost_bo_size(bo), NULL);
      else if (!(flags & PAN_BO_DELAY_MMAP))
         pandecode_inject_mmap(dev->decode_ctx, bo->ptr.gpu, bo->ptr.cpu,
                               panfrost_bo_size(bo), NULL);
   }

   panfrost_bo_set_label(bo, label);

   /* 分类计时：只统计建批期间的缓冲对象（批池、不可见池、命令流块池），
    * 资源与着色器的分配不计入批次。命中与新建分开数，新建的字节数另记。 */
   if (timing_bo && dev->timing.in_batch) {
      dev->timing.bo_wait_ns += timing_fetch_end - timing_fetch;
      pan_batch_timing_add(&dev->timing.bo_ns, timing_bo);
      dev->timing.bo_bytes += panfrost_bo_size(bo);

      if (from_cache)
         dev->timing.bo_hit++;
      else
         dev->timing.bo_new++;
   }

   return bo;
}

void
panfrost_bo_reference(struct panfrost_bo *bo)
{
   if (bo) {
      ASSERTED int count = p_atomic_inc_return(&bo->refcnt);
      assert(count != 1);
   }
}

void
panfrost_bo_unreference(struct panfrost_bo *bo)
{
   if (!bo)
      return;

   /* Don't return to cache if there are still references */
   assert(p_atomic_read(&bo->refcnt) > 0);
   if (p_atomic_dec_return(&bo->refcnt))
      return;

   struct panfrost_device *dev = bo->dev;
   enum panfrost_bo_release_action action = PANFROST_BO_RELEASE_CACHED;

   simple_mtx_lock(&dev->bo_map_lock);

   /* Someone might have imported this BO while we were waiting for the
    * lock, let's make sure it's still not referenced before freeing it.
    */
   if (p_atomic_read(&bo->refcnt) == 0) {
      /* 只有 GPU 地址的 BO 不进缓存、不让出：放分配与预留段（预留的段不跨
       * 资源）。它没有访问记录可等，GPU 空闲的等待由前端在销毁资源之前完成
       * （panfrost_wddm_tile_wait_idle）。 */
      if (bo->flags & PAN_BO_GPU_VA_ONLY) {
         action = PANFROST_BO_RELEASE_FREE;
      } else {
         /* When the reference count goes to zero, we need to cleanup */
         panfrost_bo_munmap(bo);

         if (dev->debug & (PAN_DBG_TRACE | PAN_DBG_SYNC))
            pandecode_inject_free(dev->decode_ctx, bo->ptr.gpu,
                                  panfrost_bo_size(bo));

         /* Rather than freeing the BO now, we'll cache the BO for later
          * allocations if we're allowed to.
          */
         action = panfrost_bo_cache_put(bo);
      }

      if (action == PANFROST_BO_RELEASE_FREE)
         panfrost_bo_free(bo);
   }
   simple_mtx_unlock(&dev->bo_map_lock);

   /* 超过缓存上限的大块：等 GPU 用完再释放，等待不占 bo_map_lock。这块 BO 不
    * 共享，引用已归零，没有别的线程能再找到它。 */
   if (action == PANFROST_BO_RELEASE_WAIT_THEN_FREE) {
      panfrost_bo_wait(bo, INT64_MAX, true);
      panfrost_bo_free(bo);
   }
}

/* 把刚导入、gallium 层还没有登记过的 kmod BO 接到 bo 上：分配槽号、按 AUTO_VA
 * 映射进 VM、置 PAN_BO_SHARED。fd 导入与 WDDM 分配句柄导入共用这一份。调用方
 * 持有 bo_map_lock，并把 kmod_bo 的一次引用交进来。
 *
 * 映射失败时返回 false：bo 清零（表示空槽）、槽号归还、kmod_bo 的引用放掉，
 * 调用方按导入失败返回空指针。映射会失败的情形有 GPU 地址耗尽与内核设备已移除
 * （整卡复位之后这个设备上的映射全部失败）；后一种情形下进程仍在运行并继续
 * 导入资源，不能在这里断言。每次失败的原因限次写出：第 1、10 次与 100 的倍数次。
 */
static bool
panfrost_bo_attach_imported(struct panfrost_device *dev, struct panfrost_bo *bo,
                            struct pan_kmod_bo *kmod_bo)
{
   bo->dev = dev;
   bo->kmod_bo = kmod_bo; /* Take ownership of kmod_bo reference */
   /* 新导入的 BO 在下面占槽号之前先初始化访问记录的锁（理由见
    * panfrost_bo_alloc）。命中已存在的 BO 不走这里：那块 BO 可能正被别的线程持着
    * 锁，重设锁会把持有者的状态清掉 */
   simple_mtx_init(&bo->sync_lock, mtx_plain);
#ifdef _WIN32
   bo->slot = util_idalloc_mt_alloc(&dev->bo_slots);
   *(struct panfrost_bo **)util_sparse_array_get(&dev->bo_slot_map,
                                                 bo->slot) = bo;
#endif

   struct pan_kmod_vm_op vm_op = {
      .type = PAN_KMOD_VM_OP_TYPE_MAP,
      .va =
         {
            .start = PAN_KMOD_VM_MAP_AUTO_VA,
            .size = bo->kmod_bo->size,
         },
      .map =
         {
            .bo = bo->kmod_bo,
            .bo_offset = 0,
         },
   };

   int ret =
      pan_kmod_vm_bind(dev->kmod.vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &vm_op, 1);
   if (ret) {
      static uint32_t fail_count;
      const uint32_t n = p_atomic_inc_return(&fail_count);

      if (n == 1 || n == 10 || (n % 100) == 0)
         mesa_loge("panfrost: BO import failed, the imported BO cannot be "
                   "mapped into the GPU VM (object=imported BO handle=0x%x "
                   "size=%" PRIu64 " vm_bind ret=%d device_removed=%d) "
                   "(%u times)",
                   kmod_bo->handle, (uint64_t)kmod_bo->size, ret,
                   pan_kmod_dev_query_removed(dev->kmod.dev) ? 1 : 0, n);

#ifdef _WIN32
      util_idalloc_mt_free(&dev->bo_slots, bo->slot);
      /* 导入整体失败：自有导入的分配交还调用方，由前端显式收回（d3d10umd 的
       * 建资源失败路径都这样做）。不交还的话，下面的 put 会按归属再销毁一次。
       * 重复导入命中（分配在别处仍在用）时 kmod 不改，put 只减引用。 */
      pan_kmod_bo_disown_wddm(kmod_bo);
#endif
      /* BO will be freed with the sparse array, but zero to indicate free */
      memset(bo, 0, sizeof(*bo));
      pan_kmod_bo_put(kmod_bo);
      return false;
   }

   bo->ptr.gpu = vm_op.va.start;
   bo->flags = PAN_BO_SHARED;
   p_atomic_set(&bo->refcnt, 1);

   /* mmap imported BOs when PAN_MESA_DEBUG=dump */
   if ((dev->debug & PAN_DBG_DUMP) && panfrost_bo_mmap(bo))
      mesa_loge("failed to mmap");

   return true;
}

/* 把 kmod 刚导入的 BO 挂到 gallium 层：按句柄查表，命中就放掉这次多拿的 kmod
 * 引用，未命中就分配槽号、按 AUTO_VA 映射、置 PAN_BO_SHARED。fd 导入与两种
 * WDDM 导入共用这一份。调用方持有 bo_map_lock，并把 kmod_bo 的一次引用交进来。
 * kmod 层按句柄去重，pan_lookup_bo 与它同键。 */
static struct panfrost_bo *
panfrost_bo_track_kmod_bo(struct panfrost_device *dev,
                          struct pan_kmod_bo *kmod_bo)
{
   struct panfrost_bo *bo = pan_lookup_bo(dev, pan_kmod_bo_handle(kmod_bo));

   if (!bo->dev) {
      /* 映射失败时返回空指针，调用方按导入失败处理 */
      if (!panfrost_bo_attach_imported(dev, bo, kmod_bo))
         return NULL;
   } else {
      /* pan_kmod_bo_import already incremented kmod_bo->refcnt,
       * but we already have a reference in bo->kmod_bo,
       * so release this extra kmod_bo reference.
       */
      pan_kmod_bo_put(kmod_bo);

      /* bo->refcnt == 0 can happen if the BO
       * was being released but the import acquired the
       * lock before panfrost_bo_unreference(). In that case, refcnt
       * is 0 and we can't use panfrost_bo_reference() directly, we
       * have to re-initialize the refcnt().
       * Note that panfrost_bo_unreference() checks
       * refcnt value just after acquiring the lock to
       * make sure the object is not freed if the import
       * acquired it in the meantime.
       */
      if (p_atomic_read(&bo->refcnt) == 0)
         p_atomic_set(&bo->refcnt, 1);
      else
         panfrost_bo_reference(bo);
   }

   return bo;
}

struct panfrost_bo *
panfrost_bo_import(struct panfrost_device *dev, int fd)
{
   struct panfrost_bo *bo;
   struct pan_kmod_bo *kmod_bo;

   simple_mtx_lock(&dev->bo_map_lock);
   /* Import via pan_kmod_bo_import - it handles drmPrimeFDToHandle internally */
   kmod_bo = pan_kmod_bo_import(dev->kmod.dev, fd, 0);
   if (!kmod_bo) {
      simple_mtx_unlock(&dev->bo_map_lock);
      return NULL;
   }

   bo = panfrost_bo_track_kmod_bo(dev, kmod_bo);
   simple_mtx_unlock(&dev->bo_map_lock);

   return bo;
}

int
panfrost_bo_export(struct panfrost_bo *bo)
{
   int ret = pan_kmod_bo_export(bo->kmod_bo);
   if (ret >= 0)
      bo->flags |= PAN_BO_SHARED;

   return ret;
}

#ifdef _WIN32
/* 导入的分配 CPU 映射不了时给 kmod BO 置 NO_MMAP。这是分配本身的属性：按句柄
 * 去重命中的既有 BO（先前的导入没有带这个属性）同样置上。 */
static void
panfrost_bo_mark_no_mmap(struct pan_kmod_bo *kmod_bo, bool no_mmap)
{
   if (no_mmap)
      kmod_bo->flags |= PAN_KMOD_BO_FLAG_NO_MMAP;
}

/* WDDM 分配句柄导入：kmod 层走 pan_kmod_bo_import_wddm（D3DKMT 分配句柄 + size +
 * 归属，按句柄去重），其余与 fd 导入共用 panfrost_bo_track_kmod_bo。
 * h_allocation 在 kmod 侧就是 pan_kmod_bo 的 handle。scanout_only 是分配的属主
 * 属性（只能放在扫描段），与 no_mmap 一起经 kmod BO 的标志带进驻留管理；kmod
 * 的"自有导入改为借来"注册点读的是同一个标志。 */
struct panfrost_bo *
panfrost_bo_import_wddm(struct panfrost_device *dev, uint32_t h_allocation,
                        uint64_t size, bool owned, void *h_rt_resource,
                        bool no_mmap, bool scanout_only)
{
   struct panfrost_bo *bo;
   struct pan_kmod_bo *kmod_bo;
   const uint32_t bo_flags =
      (no_mmap ? PAN_KMOD_BO_FLAG_NO_MMAP : 0) |
      (scanout_only ? PAN_KMOD_BO_FLAG_SCANOUT_ONLY : 0);

   simple_mtx_lock(&dev->bo_map_lock);
   kmod_bo = pan_kmod_bo_import_wddm(dev->kmod.dev, h_allocation, size, owned,
                                     h_rt_resource, bo_flags);
   if (!kmod_bo) {
      simple_mtx_unlock(&dev->bo_map_lock);
      return NULL;
   }

   panfrost_bo_mark_no_mmap(kmod_bo, no_mmap);
   bo = panfrost_bo_track_kmod_bo(dev, kmod_bo);
   simple_mtx_unlock(&dev->bo_map_lock);

   return bo;
}

/* 按 NT 句柄导入共享分配，建缓冲、线性二维纹理（D3D11 建的共享纹理）或按句柄
 * 给出的布局导入的图像（GL 互操作导出的分配）用。
 *
 * kmod 侧走 pan_wddm_kmod_bo_import_shared 的 VK 导入档：Query → Open → 核对两级
 * 私有数据（资源级私有数据 56 字节全 0 时只核分配级，头部有效时核行距、单采样与
 * 线性）→ 按分配句柄导入。回来的 BO 不拥有底层分配：最后一次放只关本进程这次
 * 打开得到的资源句柄（带键控互斥的资源另有关键字句柄），对方的分配归建侧。
 *
 * expected_size 传 0：以私有数据里的分配大小为准；装不装得下由调用方按对象大小
 * 判（pan_resource_ext_mem_win32_check_size / check_gl_size）。
 *
 * out 回填打开结果：head_valid 为假表示分配没有表面描述（GL 互操作导出的分配就是
 * 这样），此时 surf 只有 size 有效，布局由调用方按句柄与模板另算；为真时 surf 是
 * 核对过的表面描述（宽、高、行距、DXGI 格式、分配字节数），布局以它为准。 */
struct panfrost_bo *
panfrost_bo_import_shared_nt(struct panfrost_device *dev, void *nt_handle,
                             struct pan_wddm_shared_import *out, bool no_mmap)
{
   struct panfrost_bo *bo;
   struct pan_kmod_bo *kmod_bo;
   const struct pan_wddm_shared_src src = {
      .type = PAN_WDDM_SHARED_SRC_NT_HANDLE,
      .nt_handle = nt_handle,
   };

   simple_mtx_lock(&dev->bo_map_lock);
   kmod_bo = pan_wddm_kmod_bo_import_shared(dev->kmod.dev, &src, 0,
                                            WDDM_SHARED_PRIV_VK_IMPORT, out);
   if (!kmod_bo) {
      simple_mtx_unlock(&dev->bo_map_lock);
      return NULL;
   }

   panfrost_bo_mark_no_mmap(kmod_bo, no_mmap);
   bo = panfrost_bo_track_kmod_bo(dev, kmod_bo);
   simple_mtx_unlock(&dev->bo_map_lock);

   return bo;
}
#endif

struct panfrost_bo *
panfrost_bo_from_kmod_bo(struct panfrost_device *dev,
                         struct pan_kmod_bo *kmod_bo)
{
   if (!kmod_bo)
      return NULL;

   struct panfrost_bo *bo = pan_lookup_bo(dev, pan_kmod_bo_handle(kmod_bo));
   assert(bo->kmod_bo == kmod_bo);

   return bo;
}

const char *
panfrost_bo_replace_label(struct panfrost_bo *bo, const char *label,
                          bool set_kernel_label)
{
   const char *old_label = bo->label;

   bo->label = label;

   if (set_kernel_label)
      pan_kmod_set_bo_label(bo->dev->kmod.dev, bo->kmod_bo, label);

   return old_label;
}
