/*
 * Copyright © 2021 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#include <assert.h>
#include <errno.h>
#include <inttypes.h>

#include "vk_alloc.h"
#include "vk_log.h"

#include "panvk_device.h"
#include "panvk_priv_bo.h"
#include "panvk_tls_layout.h"

#ifdef PAN_WDDM
#include "kmod/pan_wddm_keylog.h" /* 关键级独立通道的 BO 申请/释放行 */
#include "vk_semaphore.h" /* vk_semaphore_from_handle / vk_semaphore_sync */
#endif

#include "kmod/pan_kmod.h"
#include "pan_props.h"

#include "genxml/decode.h"

#include "util/log.h"
#include "util/os_time.h"
#include "util/vma.h"

/* 给一类失败计数。返回 true 表示这是本设备上这一类的第一次，要写原因行 */
static bool
panvk_alloc_failure_is_first(struct panvk_device *dev,
                             enum panvk_alloc_fail_kind kind)
{
   assert(kind < PANVK_ALLOC_FAIL_KIND_COUNT);

   return p_atomic_inc_return(&dev->alloc_diag.count[kind]) == 1;
}

static struct panvk_va_stats
panvk_va_stats_now(struct panvk_device *dev)
{
   struct panvk_va_stats va;

   /* rk3588gpu-win：首窗与独立数据堆（as.data_heap）的统计在同一次取锁里填齐
    * （panvk_as_stats 先清零，新增字段以后漏填时也不会把栈上随机值带进诊断行），
    * 诊断行要最大空洞；panvk_format_device_alloc_failure 依数据堆字段追加 data VA
    * heap 一段 */
   panvk_as_stats(dev, true, &va);
   return va;
}

uint64_t
panvk_va_largest_free(struct panvk_device *dev)
{
   uint64_t largest_free;

   if (!dev->as.size)
      return 0;

   simple_mtx_lock(&dev->as.lock);
   largest_free = util_vma_heap_get_max_free_continuous_size(&dev->as.heap);
   simple_mtx_unlock(&dev->as.lock);
   return largest_free;
}

/* 调用方在写完原因行之后用 panvk_error 取错误码，池分配的主机分配失败与设备
 * 移除是经 errno 带过去的；写日志的 C 运行库函数可能改 errno，写完恢复原值。 */
static void
panvk_log_alloc_failure_line(const char *line)
{
   const int saved_errno = errno;

   mesa_loge("%s", line);
   errno = saved_errno;
}

void
panvk_report_alloc_failure(struct panvk_device *dev,
                           enum panvk_alloc_fail_kind kind, const char *what,
                           uint64_t size, uint64_t align, int ret)
{
   if (!panvk_alloc_failure_is_first(dev, kind))
      return;

   const struct panvk_va_stats va = panvk_va_stats_now(dev);
   char line[512];

   panvk_format_alloc_failure(line, sizeof(line), kind, what, size, align, ret,
                              &va);
   panvk_log_alloc_failure_line(line);
}

struct pan_kmod_bo *
panvk_kmod_bo_alloc(struct panvk_device *dev, struct pan_kmod_vm *exclusive_vm,
                    uint64_t size, uint32_t flags, const char *what,
                    VkResult *error)
{
   struct pan_kmod_alloc_failure why;
   struct pan_kmod_bo *bo =
      pan_kmod_bo_alloc_why(dev->kmod.dev, exclusive_vm, size, flags, &why);

   if (bo)
      return bo;

   if (panvk_alloc_failure_is_first(dev, panvk_bo_alloc_fail_kind(&why))) {
      const struct panvk_va_stats va = panvk_va_stats_now(dev);
      char line[512];

      panvk_format_bo_alloc_failure(line, sizeof(line), what, size, &why, &va);
      panvk_log_alloc_failure_line(line);
   }

   /* 后端给了原因时，错误码只取自原因。PanVK 的分配器在主机分配失败时留下的
    * errno（-ENOMEM）在这里清掉：留着的话，调用方不经 panvk_error 返回时，
    * 线程里下一次不相干的 panvk_error 会被它改成 VK_ERROR_OUT_OF_HOST_MEMORY；
    * 更早留下的 errno 也不能把这一次内核拒绝改成主机内存不足。后端没有给原因
    * 时（DRM 后端）保持原样，仍由 panvk_error 按 errno 判断。 */
   if (why.reason != PAN_KMOD_ALLOC_FAIL_UNKNOWN)
      errno = 0;

   *error = panvk_bo_alloc_fail_result(&why);
   return NULL;
}

void
panvk_report_alloc_totals(struct panvk_device *dev)
{
   uint32_t total = 0;

   for (unsigned i = 0; i < PANVK_ALLOC_FAIL_KIND_COUNT; i++)
      total += p_atomic_read(&dev->alloc_diag.count[i]);

   /* 汇总行只给两种情况：出过失败（要知道一共失败几次），或峰值过半
    * （没失败也要知道余量）。as.size 为 0 说明堆没建好，不写 */
   if (!dev->as.size || (!total && dev->as.peak < dev->as.size / 2))
      return;

   const char *fmt =
      "panvk: GPU VA peak 0x%" PRIx64 " of 0x%" PRIx64
      "; allocation failures va_heap %u, bo_alloc %u, vm_bind %u, cpu_map %u, "
      "bo_alloc_host %u";

   if (total) {
      mesa_logw(fmt, dev->as.peak, dev->as.size,
                dev->alloc_diag.count[PANVK_ALLOC_FAIL_VA_HEAP],
                dev->alloc_diag.count[PANVK_ALLOC_FAIL_BO_ALLOC],
                dev->alloc_diag.count[PANVK_ALLOC_FAIL_VM_BIND],
                dev->alloc_diag.count[PANVK_ALLOC_FAIL_CPU_MAP],
                dev->alloc_diag.count[PANVK_ALLOC_FAIL_BO_ALLOC_HOST]);
   } else {
      mesa_logi(fmt, dev->as.peak, dev->as.size, 0u, 0u, 0u, 0u, 0u);
   }
}

VkResult
panvk_priv_bo_create(struct panvk_device *dev, uint64_t size, uint32_t flags,
                     VkSystemAllocationScope scope, struct panvk_priv_bo **out)
{
   return panvk_priv_bo_create_labeled(dev, size, flags, scope,
                                       "driver-internal BO", out);
}

VkResult
panvk_priv_bo_create_labeled(struct panvk_device *dev, uint64_t size,
                             uint32_t flags, VkSystemAllocationScope scope,
                             const char *label, struct panvk_priv_bo **out)
{
   VkResult result;
   int ret;
   struct panvk_priv_bo *priv_bo =
      vk_zalloc(&dev->vk.alloc, sizeof(*priv_bo), 8, scope);

   /* rk3588gpu-win：不在建 BO 里顺手 flush 延迟释放表——这里的调用方有持着池锁
    * 的（panvk_pool_alloc_mem），flush 的 reclaim 会做 VM UNMAP/DestroyAllocation2
    * （进内核），不能在池锁内做。回收时机由池分配入口在池锁外调
    * panvk_priv_bo_retire_flush，释放路径在 panvk_priv_bo_unref 里照旧做。 */
   if (!priv_bo)
      return panvk_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);

   struct pan_kmod_bo *bo =
      panvk_kmod_bo_alloc(dev, dev->kmod.vm, size, flags, label, &result);
   if (!bo) {
      result = panvk_kmod_error(dev, result);
      goto err_free_priv_bo;
   }

   priv_bo->bo = bo;
   priv_bo->dev = dev;
   priv_bo->label = label;

   if (!(flags & PAN_KMOD_BO_FLAG_NO_MMAP)) {
      priv_bo->addr.host = pan_kmod_bo_mmap(
         bo, 0, pan_kmod_bo_size(bo), PROT_READ | PROT_WRITE, MAP_SHARED, NULL);
      if (priv_bo->addr.host == MAP_FAILED) {
         panvk_report_alloc_failure(dev, PANVK_ALLOC_FAIL_CPU_MAP, label,
                                    pan_kmod_bo_size(bo), 0, 0);
         result = panvk_kmod_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);
         goto err_put_bo;
      }
   }

   struct pan_kmod_vm_op op = {
      .type = PAN_KMOD_VM_OP_TYPE_MAP,
      .va = {
         .start = PAN_KMOD_VM_MAP_AUTO_VA,
         .size = pan_kmod_bo_size(bo),
      },
      .map = {
         .bo = priv_bo->bo,
         .bo_offset = 0,
      },
   };

   if (!(dev->kmod.vm->flags & PAN_KMOD_VM_FLAG_AUTO_VA)) {
      uint64_t va_align =
         pan_choose_gpu_va_alignment(dev->kmod.vm, op.va.size);

      op.va.start = panvk_as_alloc(dev, op.va.size, va_align);
      if (!op.va.start) {
         /* 这一步失败时内核驱动一侧没有异常（建分配已成功），不写这一行
          * 就只剩 vkEndCommandBuffer 之类的返回值，看不出原因 */
         panvk_report_alloc_failure(dev, PANVK_ALLOC_FAIL_VA_HEAP, label,
                                    op.va.size, va_align, 0);
         result = panvk_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);
         goto err_munmap_bo;
      }
   }

   ret = pan_kmod_vm_bind(dev->kmod.vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op, 1);
   if (ret) {
      panvk_report_alloc_failure(dev, PANVK_ALLOC_FAIL_VM_BIND, label,
                                 op.va.size, 0, ret);
      result = panvk_kmod_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);
      goto err_return_va;
   }

   priv_bo->addr.dev = op.va.start;

   /* rk3588gpu-win：RK_VK_TLS_DIAG_ALL=1 时把这一次 GPU VA 分配逐条写出（不采样）。
   * 页错误地址落在两段块之间的洞里时，只有这张「谁拿了哪一段」的账能说明洞的上下界
   * 是谁；块诊断（panvk: TLS diag／WLS diag）只覆盖 TLS 与 WLS 两类。地址从堆顶往下
   * 取（util_vma_heap_init 固定的 alloc_high），所以最后几行就是最低、最新的那几段。
   * 与释放行的 alloc／free 配对，能看出洞是不是某一次释放留下的 */
   if (panvk_tls_env()->diag_all) {
      const struct panvk_va_stats va = panvk_va_stats_now(dev);

      mesa_logi("panvk: VA diag: alloc %s [0x%" PRIx64 ", 0x%" PRIx64
                ") 0x%" PRIx64 " bytes; GPU VA used 0x%" PRIx64 " of 0x%"
                PRIx64 " [0x%" PRIx64 ", 0x%" PRIx64 "), largest free 0x%"
                PRIx64,
                label ? label : "unnamed", op.va.start,
                op.va.start + pan_kmod_bo_size(priv_bo->bo),
                pan_kmod_bo_size(priv_bo->bo), va.used, va.size, va.start,
                va.start + va.size, va.largest_free);
   }

   if (dev->debug.decode_ctx) {
      pandecode_inject_mmap(dev->debug.decode_ctx, priv_bo->addr.dev,
                            priv_bo->addr.host, pan_kmod_bo_size(priv_bo->bo),
                            NULL);
   }

   p_atomic_set(&priv_bo->refcnt, 1);

#ifdef PAN_WDDM
   /* rk3588gpu-win（UMC-KMOD.T564）：关键级独立通道记申请（尺寸、GPU VA、label、
    * flags），不受主日志 64 MiB 详细上限影响。 */
   {
      struct pan_wddm_keylog_bo_alloc_info info = {
         .dev = dev,
         .size = pan_kmod_bo_size(priv_bo->bo),
         .va = priv_bo->addr.dev,
         .handle = priv_bo->bo->handle,
         .flags = flags,
         .label = label,
      };

      pan_wddm_keylog_bo_alloc(&info);
   }
#endif

   *out = priv_bo;
   return VK_SUCCESS;

err_return_va:
   if (!(dev->kmod.vm->flags & PAN_KMOD_VM_FLAG_AUTO_VA)) {
      panvk_as_free(dev, op.va.start, op.va.size);
   }

err_munmap_bo:
   if (priv_bo->addr.host) {
      ret = pan_kmod_bo_munmap(bo, priv_bo->addr.host, pan_kmod_bo_size(bo));
      assert(!ret);
   }

err_put_bo:
   pan_kmod_bo_put(bo);

err_free_priv_bo:
   vk_free(&dev->vk.alloc, priv_bo);
   return result;
}

void
panvk_priv_bo_flush(struct panvk_priv_bo *priv_bo, size_t offset, size_t size)
{
   assert(priv_bo->addr.host != NULL);
   pan_kmod_queue_bo_map_sync(priv_bo->bo, offset, priv_bo->addr.host + offset,
                              size, PAN_KMOD_BO_SYNC_CPU_CACHE_FLUSH);
}

void
panvk_priv_bo_invalidate(struct panvk_priv_bo *priv_bo, size_t offset,
                         size_t size)
{
   assert(priv_bo->addr.host != NULL);
   pan_kmod_queue_bo_map_sync(priv_bo->bo, offset, priv_bo->addr.host + offset,
                              size,
                              PAN_KMOD_BO_SYNC_CPU_CACHE_FLUSH_AND_INVALIDATE);
}

#ifdef PAN_WDDM
static uint64_t panvk_priv_bo_now_ms(void);
#endif

static void
panvk_priv_bo_destroy(struct panvk_priv_bo *priv_bo,
                      const struct panvk_retire_entry *retire)
{
   struct panvk_device *dev = priv_bo->dev;

#ifdef PAN_WDDM
   /* rk3588gpu-win（UMC-KMOD.T564）：关键级独立通道记释放：尺寸、VA、label、
    * 释放原因（当场销毁/延迟表到点回收/超龄/设备销毁）与释放前等待的栅栏点值。
    * retires 为空表示没经过延迟释放表（当场销毁，当时无未完成点或未取快照）。 */
   {
      uint64_t points[PANVK_RETIRE_MAX_POINTS];
      unsigned n_points = 0;
      uint64_t waited_ms = 0;
      uint64_t now_ms = panvk_priv_bo_now_ms();
      unsigned reason = PAN_WDDM_KEYLOG_BO_FREE_IMMEDIATE;

      if (retire != NULL) {
         n_points = retire->n_points;
         if (n_points > PANVK_RETIRE_MAX_POINTS)
            n_points = PANVK_RETIRE_MAX_POINTS;
         for (unsigned i = 0; i < n_points; i++)
            points[i] = retire->points[i].point;
         waited_ms = now_ms > retire->added_ms ? now_ms - retire->added_ms : 0;
         switch (retire->reason) {
         case PANVK_RETIRE_REASON_LATER:
            reason = PAN_WDDM_KEYLOG_BO_FREE_RETIRED;
            break;
         case PANVK_RETIRE_REASON_AGED:
            reason = PAN_WDDM_KEYLOG_BO_FREE_AGED;
            break;
         case PANVK_RETIRE_REASON_DEVICE:
            reason = PAN_WDDM_KEYLOG_BO_FREE_DEVICE;
            break;
         case PANVK_RETIRE_REASON_IMMEDIATE:
         default:
            reason = PAN_WDDM_KEYLOG_BO_FREE_IMMEDIATE;
            break;
         }
         if (reason == PAN_WDDM_KEYLOG_BO_FREE_IMMEDIATE) {
            /* 当场销毁：快照点当时都已到点，列出来没有等待意义（字段口径：
            * immediate 的 wait_fence 恒 none、points 恒 0） */
            n_points = 0;
            waited_ms = 0;
         }
      }

      struct pan_wddm_keylog_bo_free_info info = {
         .dev = dev,
         .size = pan_kmod_bo_size(priv_bo->bo),
         .va = priv_bo->addr.dev,
         .handle = priv_bo->bo->handle,
         .flags = priv_bo->bo->flags,
         .label = priv_bo->label,
         .reason = reason,
         .n_points = n_points,
         .points = n_points != 0 ? points : NULL,
         .waited_ms = waited_ms,
      };

      pan_wddm_keylog_bo_free(&info);
   }
#else
   (void)retire;
#endif

   if (dev->debug.decode_ctx) {
      pandecode_inject_free(dev->debug.decode_ctx, priv_bo->addr.dev,
                            pan_kmod_bo_size(priv_bo->bo));
   }

   struct pan_kmod_vm_op op = {
      .type = PAN_KMOD_VM_OP_TYPE_UNMAP,
      .va = {
         .start = priv_bo->addr.dev,
         .size = pan_kmod_bo_size(priv_bo->bo),
      },
   };
   ASSERTED int ret =
      pan_kmod_vm_bind(dev->kmod.vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op, 1);
   assert(!ret);

   if (!(dev->kmod.vm->flags & PAN_KMOD_VM_FLAG_AUTO_VA)) {
      /* 与分配行配对：洞是释放留下的，还是一次都没映射过，这两行合起来判 */
      if (panvk_tls_env()->diag_all) {
         mesa_logi("panvk: VA diag: free [0x%" PRIx64 ", 0x%" PRIx64
                   ") 0x%" PRIx64 " bytes",
                   op.va.start, op.va.start + op.va.size, op.va.size);
      }

      panvk_as_free(dev, op.va.start, op.va.size);
   }

   if (priv_bo->addr.host) {
      ret = pan_kmod_bo_munmap(priv_bo->bo, priv_bo->addr.host,
                               pan_kmod_bo_size(priv_bo->bo));
      assert(!ret);
   }

   pan_kmod_bo_put(priv_bo->bo);
   vk_free(&dev->vk.alloc, priv_bo);
}

#ifdef PAN_WDDM
/* 延迟释放表的接线（语义见 panvk_priv_bo_retire.h）。 */

static uint64_t
panvk_priv_bo_now_ms(void)
{
   return (uint64_t)os_time_get_nano() / 1000000u;
}

/* 判一条提交点是否完成（rk3588gpu-win）：key 是 D3D12 前端给的不透明键（设备级
 * 稳定提交点槽的地址，不随后端队列销毁失效），经 gpu_points.done 直读该队列完成
 * 时间线的 monitored fence 值（CPU 直读页、不进内核、不发 check_status/等待）；
 * 队列拆掉后键仍有效、按已完成。读失败或设备移除按已完成。没有注册提供者时按
 * 已完成。 */
bool
panvk_priv_bo_point_done(struct panvk_device *dev, const void *key, uint64_t point)
{
#ifdef PAN_WDDM
   if (dev == NULL || key == NULL || point == 0)
      return true;
   if (dev->gpu_points.done == NULL)
      return true;
   return dev->gpu_points.done(dev->gpu_points.ctx, key, point);
#else
   (void)dev;
   (void)key;
   (void)point;
   return true;
#endif
}

/* 直读一个完成时间线句柄（VkSemaphore）的当前值是否已到点：vk_wddm_sync 的
 * get_value 是 CPU 直读 monitored fence 页，不进内核、不发 check_status。供
 * D3D12 前端的 done 回调使用（d3d12 层不能 include vk_semaphore.h，经这里的
 * 导出转一次）；读失败或设备移除按已完成。 */
bool
panvk_priv_bo_semaphore_done(struct panvk_device *dev, const void *sem_handle,
                             uint64_t point)
{
#ifdef PAN_WDDM
   struct vk_semaphore *sem;
   struct vk_sync *sync;
   uint64_t value = 0;

   if (dev == NULL || sem_handle == NULL || point == 0)
      return true;
   sem = vk_semaphore_from_handle((VkSemaphore)(uintptr_t)sem_handle);
   sync = sem != NULL ? vk_semaphore_get_active_sync(sem) : NULL;
   if (sync == NULL)
      return true;
   if (vk_sync_get_value(&dev->vk, sync, &value) != VK_SUCCESS)
      return true;
   return value >= point;
#else
   (void)dev;
   (void)sem_handle;
   (void)point;
   return true;
#endif
}

/* 判一条提交点是否完成：交给 panvk_priv_bo_point_done（直读，无内核）。 */
static bool
panvk_priv_bo_retire_point_done(void *ctx, const void *key, uint64_t point)
{
   return panvk_priv_bo_point_done((struct panvk_device *)ctx, key, point);
}

static void
panvk_priv_bo_retire_reclaim(void *ctx, struct panvk_retire_entry *e)
{
   (void)ctx;
   panvk_priv_bo_destroy(e->obj, e);
}

static struct panvk_retire_ops
panvk_priv_bo_retire_ops_for(struct panvk_device *dev)
{
   struct panvk_retire_ops ops = {
      .ctx = dev,
      .done = panvk_priv_bo_retire_point_done,
      .reclaim = panvk_priv_bo_retire_reclaim,
   };

   return ops;
}
#endif

void
panvk_priv_bo_unref(struct panvk_priv_bo *priv_bo)
{
   if (!priv_bo || p_atomic_dec_return(&priv_bo->refcnt))
      return;

#ifdef PAN_WDDM
   /* rk3588gpu-win：归零不等于 GPU 用完。WDDM 没有"提交引用分配"的登记面
    * （DestroyAllocation2 的 Flags 0 对渲染命令是空等），而撤销 VA 映射是对预留
    * 窗口立即改页表。这里先取"此刻各 GPU 队列已提交的最大栅栏点"，还有没到点的
    * 就挂进设备的延迟释放表，等点完成后才真正撤销映射并销毁（语义见
    * panvk_priv_bo_retire.h）；点都已经到了才当场销毁。 */
   {
      struct panvk_device *dev = priv_bo->dev;
      struct panvk_retire_point points[PANVK_RETIRE_MAX_POINTS];
      struct panvk_retire_ops ops = panvk_priv_bo_retire_ops_for(dev);
      unsigned n = 0;

      /* 释放也是热路径（每秒几十次）：顺手回收别的已到点条目，表里的块不会
       * 只等下一次建 BO 才走。当前这一块还没进表，不会被这里回收。 */
      panvk_priv_bo_retire_flush(dev);

      if (dev->gpu_points.points != NULL)
         n = dev->gpu_points.points(dev->gpu_points.ctx, points,
                                    PANVK_RETIRE_MAX_POINTS);

      /* 返回 true：已挂表，到点后由回收路径销毁；返回 false：点都已到（或一个
       * 有效点都没有），panvk_retire_add 已当场经 ops->reclaim 调过
       * panvk_priv_bo_destroy。两种情况 priv_bo 都已不归这里，不能再销毁一次
       * （再销毁会二次撤销映射、二次 vk_free）。 */
      panvk_retire_add(&dev->retire, &priv_bo->retire, priv_bo, points, n, &ops,
                       panvk_priv_bo_now_ms());
      return;
   }
#else
   panvk_priv_bo_destroy(priv_bo, NULL);
#endif
}

/* rk3588gpu-win：建 BO 前顺手回收已到点的延迟释放条目（这是热路径，也是唯一
 * 保证表不会无限增长的周期点；每秒有几十次建 BO，比开定时器便宜）。 */
void
panvk_priv_bo_retire_flush(struct panvk_device *dev)
{
#ifdef PAN_WDDM
   struct panvk_retire_ops ops = panvk_priv_bo_retire_ops_for(dev);

   panvk_retire_reclaim(&dev->retire, &ops, panvk_priv_bo_now_ms());
#else
   (void)dev;
#endif
}

/* 设备即将拆除（或建设备失败的收尾）时调用：此后 unref 的 BO 不再进表（当场
 * 销毁），表里剩下的条目也不再看栅栏点，全部当场销毁。单条命令队列的拆除不清表
 * （D3D12 的稳定队列键在队列拆掉后按已完成，表/缓存里的旧键不会悬空）。锁保留，
 * 设备级 BO 在之后的拆除里照样能回收。 */
void
panvk_priv_bo_retire_drain(struct panvk_device *dev)
{
#ifdef PAN_WDDM
   struct panvk_retire_ops ops = panvk_priv_bo_retire_ops_for(dev);

   /* 队列/设备即将拆除：提供者的判据不再可用（d3d12 队列链表正在拆） */
   dev->gpu_points.points = NULL;
   dev->gpu_points.done = NULL;
   dev->gpu_points.ctx = NULL;
   panvk_retire_reclaim_all(&dev->retire, &ops);
#else
   (void)dev;
#endif
}

/* 设备销毁的最后一步（所有 BO 都已 unref、VM 拆除之前）：销毁表的锁。 */
void
panvk_priv_bo_retire_fini(struct panvk_device *dev)
{
#ifdef PAN_WDDM
   struct panvk_retire_ops ops = panvk_priv_bo_retire_ops_for(dev);
   struct panvk_retire_stats *st = &dev->retire.stats;

   /* 汇总一行：整局有多少 BO 因为"引用它的已提交工作还没完成"而进过表、多少是
    * 当场销毁的。定因与调参（阈值、队列数）都看这一行。 */
   mesa_logi("panvk: private BO retire: added %" PRIu64 ", reclaimed immediately %"
             PRIu64 ", later %" PRIu64 ", aged %" PRIu64 ", device %" PRIu64
             ", left at device destroy %" PRIu64, st->added,
             st->reclaimed_immediate, st->reclaimed_later, st->aged,
             st->reclaimed_device, st->freed_on_fini);

   /* rk3588gpu-win（UMC-KMOD.T564）：同一份汇总也写进关键级独立通道（mesa_logi
    * 不进 d3d12umd-*.log，游戏进程里没有落盘处）；随后把这台的各类 totals 与
    * 当前秒桶写进关键通道（环形缓冲只在设备移除或显式收尾时倾出）。零事件
    * （added==0）不写关键通道，避免没发生任何延迟释放的设备也建关键日志文件。 */
   if (st->added != 0) {
      struct pan_wddm_keylog_retire_info info = {
         .dev = dev,
         .added = st->added,
         .reclaimed_immediate = st->reclaimed_immediate,
         .reclaimed_later = st->reclaimed_later,
         .aged = st->aged,
         .reclaimed_device = st->reclaimed_device,
         .freed_on_fini = st->freed_on_fini,
         .left = panvk_retire_count(&dev->retire),
      };

      pan_wddm_keylog_retire_summary(&info);
      pan_wddm_keylog_summary("panvk-device", 0);
   }

   panvk_retire_fini(&dev->retire, &ops);
#else
   (void)dev;
#endif
}

/* rk3588gpu-win：注册提交点提供者（语义见 panvk_device.h 的 gpu_points 字段）。
 * 由 D3D12 前端在设备建好后调一次：每队列的提交点是提交时原子发布的 last_point，
 * 键是 D3D12 侧的稳定队列槽（不随后端队列销毁失效），完成判据直读该队列完成
 * 时间线（panvk_priv_bo_semaphore_done，不进内核）。Vulkan 原生队列没有每队列
 * 完成时间线，不注册。 */
void
panvk_priv_bo_set_points_provider(
   struct panvk_device *dev, void *ctx,
   unsigned (*points)(void *ctx, void *out, unsigned max),
   bool (*done)(void *ctx, const void *key, uint64_t point))
{
#ifdef PAN_WDDM
   dev->gpu_points.ctx = ctx;
   dev->gpu_points.points = points;
   dev->gpu_points.done = done;
#else
   (void)dev;
   (void)ctx;
   (void)points;
   (void)done;
#endif
}
