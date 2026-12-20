/*
 * Copyright © 2021 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#include <assert.h>
#include <errno.h>

#include "vk_alloc.h"
#include "vk_log.h"

#include "panvk_device.h"
#include "panvk_priv_bo.h"
#include "panvk_tls_layout.h"

#include "kmod/pan_kmod.h"
#include "pan_props.h"

#include "genxml/decode.h"

#include "util/log.h"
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
   /* 清零起手：新增字段以后漏填时也不会把栈上随机值带进诊断行 */
   struct panvk_va_stats va = {0};

   simple_mtx_lock(&dev->as.lock);
   va.start = dev->as.start;
   va.size = dev->as.size;
   va.used = dev->as.size - dev->as.heap.free_size;
   va.largest_free = util_vma_heap_get_max_free_continuous_size(&dev->as.heap);
   /* rk3588gpu-win：独立数据堆（as.data_heap）的四个统计字段都在这里填，
    * 与 as.heap（同窗内部堆）分开；panvk_format_device_alloc_failure 依此
    * 追加 data VA heap 一段，不能留未初始化值 */
   panvk_va_stats_fill_data(&va, &dev->as.data, &dev->as.data_heap);
   simple_mtx_unlock(&dev->as.lock);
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

static void
panvk_priv_bo_destroy(struct panvk_priv_bo *priv_bo)
{
   struct panvk_device *dev = priv_bo->dev;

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

void
panvk_priv_bo_unref(struct panvk_priv_bo *priv_bo)
{
   if (!priv_bo || p_atomic_dec_return(&priv_bo->refcnt))
      return;

   panvk_priv_bo_destroy(priv_bo);
}
