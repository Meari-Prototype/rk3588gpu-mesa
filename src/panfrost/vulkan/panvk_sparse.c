/*
 * Copyright © 2025 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#include "panvk_device.h"
#include "panvk_sparse.h"

#ifdef PAN_WDDM
#include "panvk_buffer.h"
#include "panvk_device_memory.h"
#include "panvk_image.h"
#include "panvk_instance.h"
#include "panvk_physical_device.h"
#include "panvk_sparse_ops.h"

#include "lib/kmod/pan_wddm_kmod.h"

#include "util/bitscan.h"
#include "util/log.h"
#include "util/os_time.h"
#include "util/u_atomic.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

/* 拆稀疏上下文时等当前点的上限。建对象时的映射在返回前等到自己的完成点；
 * 绑定队列的工作只排队，但 Vulkan 要求销毁设备之前队列上的工作都已完成。正常
 * 情况下这一步立即返回；给上限是为了设备已移除、或应用没有等完队列时不在销毁
 * 路径上无限等待。 */
#define PANVK_SPARSE_CTX_WAIT_NS (10ull * 1000ull * 1000ull * 1000ull)

/* 重复映射的单位下限：把整个对象绑到同一块内存时按 64 KiB 的粒度重复
 * （D3D12 的保留资源块是 64 KiB 的整数倍）。 */
#define PANVK_SPARSE_MEM_BIND_REPEAT_ALIGN (64ull * 1024)

/* 稀疏路径上按原因去重的日志。原因只写第一次，之后只计数：绑定可能每秒上千次，
 * 每条都写会把日志占满。 */
enum panvk_sparse_log {
   PANVK_SPARSE_LOG_REFUSED,
   PANVK_SPARSE_LOG_RESERVE,
   PANVK_SPARSE_LOG_CREATE_LEFT_BUFFER,
   PANVK_SPARSE_LOG_CREATE_LEFT_IMAGE,
   PANVK_SPARSE_LOG_NO_CONTEXT,
   PANVK_SPARSE_LOG_QUEUE_NO_CONTEXT,
   PANVK_SPARSE_LOG_UPDATE,
   PANVK_SPARSE_LOG_CREATE_CTX_UNUSABLE,
   PANVK_SPARSE_LOG_QUEUED_FLAGS,
   PANVK_SPARSE_LOG_QUEUED_GPU_WAIT,
   PANVK_SPARSE_LOG_DESTROY_WAIT,
   PANVK_SPARSE_LOG_DESTROY_WAIT_CREATE,
   PANVK_SPARSE_LOG_BIND_REFUSED,
   PANVK_SPARSE_LOG_BIND_METADATA,
   PANVK_SPARSE_LOG_BIND_CHECK,
   PANVK_SPARSE_LOG_BIND_HOST_MEM,
   PANVK_SPARSE_LOG_BIND_BLACKHOLE,
   PANVK_SPARSE_LOG_BIND_UPDATE,
   PANVK_SPARSE_LOG_COUNT,
};

static uint32_t panvk_sparse_logs[PANVK_SPARSE_LOG_COUNT];

static bool
panvk_sparse_log_once(enum panvk_sparse_log reason)
{
   return p_atomic_inc_return(&panvk_sparse_logs[reason]) == 1;
}

/* 稀疏上下文建立失败的原因行按"哪个上下文 x 哪一步（建组、建栅栏）x 哪种 ret"
 * 去重，每种组合只写第一次：ret 的约定见 panvk_sparse_ops_ctx_fail。 */
enum panvk_sparse_ctx_step {
   PANVK_SPARSE_CTX_STEP_GROUP,
   PANVK_SPARSE_CTX_STEP_FENCE,
   PANVK_SPARSE_CTX_STEP_COUNT,
};

#define PANVK_SPARSE_CTX_RET_KINDS 5

/* 第一维：0 为绑定队列的设备稀疏上下文，1 为建对象用的上下文。 */
static uint32_t panvk_sparse_ctx_logs[2][PANVK_SPARSE_CTX_STEP_COUNT]
                                     [PANVK_SPARSE_CTX_RET_KINDS];

static bool
panvk_sparse_ctx_is_queue(const struct panvk_device *dev,
                          const struct panvk_sparse_ctx *ctx)
{
   return ctx == &dev->sparse_mem.ctx;
}

/* 原因行里的上下文名。 */
static const char *
panvk_sparse_ctx_name(const struct panvk_device *dev,
                      const struct panvk_sparse_ctx *ctx)
{
   return panvk_sparse_ctx_is_queue(dev, ctx) ? "bind queue" : "object creation";
}

static unsigned
panvk_sparse_ctx_ret_kind(int ret)
{
   switch (ret) {
   case -ENODEV:
      return 0;
   case -EACCES:
      return 1;
   case -ENOMEM:
      return 2;
   case -1:
      return 3;
   default:
      return 4;
   }
}

/*
 * 稀疏上下文的一步失败之后（已建的部分已拆掉）：按 panvk_sparse_ops_ctx_fail
 * 换成 VkResult，写原因行，*out_cache 告诉调用方要不要缓存。设备丢失经
 * vk_device_set_lost 标记逻辑设备。
 */
static VkResult
panvk_sparse_ctx_fail(struct panvk_device *dev,
                      const struct panvk_sparse_ctx *ctx,
                      enum panvk_sparse_ctx_step step, int ret, uint32_t group,
                      bool *out_cache)
{
   const bool queue = panvk_sparse_ctx_is_queue(dev, ctx);
   const char *name = panvk_sparse_ctx_name(dev, ctx);
   const bool removed = pan_kmod_dev_query_removed(dev->kmod.dev);
   const enum panvk_sparse_ctx_fail kind =
      panvk_sparse_ops_ctx_fail(ret, removed, out_cache);
   VkResult result;

   switch (kind) {
   case PANVK_SPARSE_CTX_FAIL_DEVICE_LOST:
      result = VK_ERROR_DEVICE_LOST;
      break;
   case PANVK_SPARSE_CTX_FAIL_OUT_OF_MEMORY:
      result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
      break;
   default:
      result = VK_ERROR_UNKNOWN;
      break;
   }

   if (p_atomic_inc_return(&panvk_sparse_ctx_logs[queue ? 0 : 1][step]
                                                 [panvk_sparse_ctx_ret_kind(ret)]) ==
       1) {
      const char *cache;

      if (queue)
         cache = *out_cache
                    ? "the result is cached and later vkQueueBindSparse calls "
                      "on this device fail with the same code"
                    : "the result is not cached, the next vkQueueBindSparse "
                      "builds the context again";
      else
         cache = *out_cache
                    ? "the result is cached and later sparse page table "
                      "updates without a sync point on this device fail with "
                      "the same code"
                    : "the result is not cached, the next sparse page table "
                      "update without a sync point builds the context again";

      if (step == PANVK_SPARSE_CTX_STEP_GROUP)
         mesa_loge("panvk: sparse page table updates need a context, "
                   "pan_wddm_kmod_group_create failed (object=%s context "
                   "field=ret value=%d queues=1 ringbuf=4096 "
                   "device_removed=%u); returning VkResult %d, %s; the "
                   "NTSTATUS is in the pan_wddm_kmod line before this one",
                   name, ret, (unsigned)removed, (int)result, cache);
      else
         mesa_loge("panvk: sparse page table updates need a context, "
                   "pan_wddm_fence_create failed (object=%s context "
                   "monitored fence field=ret value=%d group=0x%x initial=0 "
                   "device_removed=%u); the context is destroyed; returning "
                   "VkResult %d, %s; the NTSTATUS is in the pan_wddm_kmod "
                   "line before this one",
                   name, ret, group, (unsigned)removed, (int)result, cache);
   }

   if (kind == PANVK_SPARSE_CTX_FAIL_DEVICE_LOST)
      return vk_device_set_lost(&dev->vk, "sparse context: kernel device "
                                          "removed or ret=-ENODEV");

   return panvk_error(dev, result);
}

/*
 * 建一个稀疏上下文（ctx 是 dev->sparse_mem 的 ctx 或 create_ctx）：一条队列、
 * 4 KiB 的命令环，参数照 GPU 队列建组的那组值（优先级取中档，核掩码与核数取
 * 物理设备报出的）。这个上下文不提交命令，只作页表更新的 hContext 与 GPU 等待、
 * 信号的上下文用；它的监视栅栏初值 0，当前点从 0 起。
 *
 * 建失败时已建的部分按相反次序拆掉，返回码见 panvk_sparse_ctx_fail；
 * *out_cache 为假（内存不足）时调用方不记"已建"，下一次重建。调用方持 ctx 的锁。
 */
static VkResult
panvk_sparse_ctx_build(struct panvk_device *dev, struct panvk_sparse_ctx *ctx,
                       bool *out_cache)
{
   const struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(dev->vk.physical);
   struct pan_wddm_group_params params = {
      .group_priority = PAN_KMOD_GROUP_ALLOW_PRIORITY_MEDIUM,
      .queue_count = 1,
      .compute_mask = phys_dev->compute_core_mask,
      .fragment_mask = phys_dev->fragment_core_mask,
      .tiler_mask = 1,
      .max_compute_cores = util_bitcount64(phys_dev->compute_core_mask),
      .max_fragment_cores = util_bitcount64(phys_dev->fragment_core_mask),
      .max_tiler_cores = 1,
   };
   uint32_t group = 0;
   int ret;

   params.queues[0].priority = 1;
   params.queues[0].ringbuf_size = 4 * 1024;

   *out_cache = true;

   ret = pan_wddm_kmod_group_create(dev->kmod.dev, &params, &group);
   if (ret)
      return panvk_sparse_ctx_fail(dev, ctx, PANVK_SPARSE_CTX_STEP_GROUP, ret,
                                   0, out_cache);

   ret = pan_wddm_fence_create(dev->kmod.dev, 0, &ctx->fence);
   if (ret) {
      pan_wddm_kmod_group_destroy(dev->kmod.dev, group);
      return panvk_sparse_ctx_fail(dev, ctx, PANVK_SPARSE_CTX_STEP_FENCE, ret,
                                   group, out_cache);
   }

   ctx->group = group;
   ctx->point = 0;
   return VK_SUCCESS;
}

struct pan_kmod_va_range
panvk_sparse_segment_of_buffer(const struct panvk_buffer *buffer)
{
   /* 身份 BO 的长度就是向 VidMm 预留的整段长度（按 64 KiB 向上取整），比对象
    * 大小更接近真实的段；没有身份 BO 时没有可提交的段。 */
   return (struct pan_kmod_va_range){
      .start = buffer->vk.device_address,
      .size = buffer->sparse_bo ? buffer->sparse_bo->size : 0,
   };
}

struct pan_kmod_va_range
panvk_sparse_segment_of_image(const struct panvk_image *image)
{
   return (struct pan_kmod_va_range){
      .start = image->sparse.device_address,
      .size = image->sparse.bo ? image->sparse.bo->size : 0,
   };
}

VkResult
panvk_sparse_reserve(struct panvk_device *dev, uint64_t size, const char *what,
                     uint64_t *out_va, struct pan_kmod_bo **out_bo)
{
   struct pan_kmod_bo *bo;

   *out_va = 0;
   *out_bo = NULL;

   bo = pan_wddm_kmod_bo_alloc_gpu_va(dev->kmod.dev, size, out_va);
   if (!bo) {
      /* kmod 已写出哪一步失败（预留、分配）与它的参数；这里补对象种类，只写
       * 第一次。 */
      if (panvk_sparse_log_once(PANVK_SPARSE_LOG_RESERVE))
         mesa_loge("panvk: sparse %s reservation failed (object=%s field=size "
                   "value=%" PRIu64 "); the object is not created",
                   what, what, size);
      *out_va = 0;
      return panvk_kmod_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);
   }

   *out_bo = bo;
   return VK_SUCCESS;
}

VkResult
panvk_sparse_map_blackhole_segment(struct panvk_device *dev,
                                   struct pan_kmod_va_range segment)
{
   struct pan_kmod_bo *blackhole = panvk_get_blackhole(dev);
   struct panvk_sparse_seg segs[2];
   struct pan_kmod_va_update_op ops[2];
   uint32_t count;
   uint64_t done = 0;

   if (!blackhole)
      return panvk_kmod_error(dev, dev->sparse_mem.blackhole_error);

   panvk_sparse_ops_null(0, segment.size, blackhole->size, segs, &count);

   for (uint32_t i = 0; i < count; i++) {
      ops[i] = (struct pan_kmod_va_update_op){
         .type = PAN_KMOD_VA_UPDATE_MAP,
         .va = {
            .start = segment.start + segs[i].offset,
            .size = segs[i].size,
         },
         .map = {
            .bo = blackhole,
            .offset = segs[i].mem_offset,
            .alloc_size = segs[i].alloc_size,
         },
      };
   }

   return panvk_sparse_update(dev, segment, ops, count, NULL, 0, &done);
}

bool
panvk_sparse_phys_caller_orders_updates(const struct panvk_physical_device *pdev)
{
   /* 判据只用物理设备上已定的两项：kmod 设备是否由 D3D12 前端交入，以及它建在
    * 哪条传输上。建对象的参数里没有能合法携带"由谁排序"的字段，不靠对象区分。 */
   return pdev->kmod.preset &&
          pan_wddm_kmod_dev_xport_kind(pdev->kmod.dev) ==
             PAN_WDDM_KMOD_XPORT_D3D12;
}

bool
panvk_sparse_caller_orders_updates(const struct panvk_device *dev)
{
   return panvk_sparse_phys_caller_orders_updates(
      to_panvk_physical_device(dev->vk.physical));
}

static VkResult
panvk_sparse_map_at_create(struct panvk_device *dev, const char *what,
                           enum panvk_sparse_log left_log, bool residency,
                           struct pan_kmod_va_range segment)
{
   switch (panvk_sparse_ops_create_map(residency, PANVK_DEBUG(FORCE_BLACKHOLE),
                                       panvk_sparse_caller_orders_updates(dev))) {
   case PANVK_SPARSE_CREATE_MAP_NONE:
      return VK_SUCCESS;
   case PANVK_SPARSE_CREATE_MAP_CALLER:
      /* 这类设备在建立时没有能排页表更新的上下文。段保持 NO_ACCESS 预留，前提是
       * 调用方在 GPU 首次访问之前带自己队列的同步点绑定整段。 */
      if (panvk_sparse_log_once(left_log))
         mesa_logi("panvk: sparse %s segment [0x%" PRIx64 ", +0x%" PRIx64
                   "]: the creation-time blackhole mapping is left to the "
                   "caller, which binds the whole segment with its queue sync "
                   "point before GPU use (page table updates on this device "
                   "are ordered by the caller)",
                   what, segment.start, segment.size);
      return VK_SUCCESS;
   case PANVK_SPARSE_CREATE_MAP_BLACKHOLE:
   default:
      return panvk_sparse_map_blackhole_segment(dev, segment);
   }
}

VkResult
panvk_sparse_map_buffer_at_create(struct panvk_device *dev,
                                  const struct panvk_buffer *buffer)
{
   return panvk_sparse_map_at_create(
      dev, "buffer", PANVK_SPARSE_LOG_CREATE_LEFT_BUFFER,
      (buffer->vk.create_flags & VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT) != 0,
      panvk_sparse_segment_of_buffer(buffer));
}

VkResult
panvk_sparse_map_image_at_create(struct panvk_device *dev,
                                 const struct panvk_image *image)
{
   return panvk_sparse_map_at_create(
      dev, "image", PANVK_SPARSE_LOG_CREATE_LEFT_IMAGE,
      (image->vk.create_flags & VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT) != 0,
      panvk_sparse_segment_of_image(image));
}

/*
 * 持 ctx 的锁并取上下文、栅栏与当前点。create 为真时没建过就建（内存不足不记
 * "已建"：上下文已整个拆掉，下一次重建；其余结果——成功、设备丢失、未知——
 * 记下，此后直接用或直接返回）。create 为假且没建过时返回 VK_NOT_READY。
 * 建成后页表更新失败而标成不可用的（update_error），返回缓存的错误码。
 * 返回 VK_SUCCESS 以外的值时已放锁。调用方不得已持另一个稀疏上下文的锁。
 */
static VkResult
panvk_sparse_ctx_lock(struct panvk_device *dev, struct panvk_sparse_ctx *ctx,
                      bool create, struct panvk_sparse_sync_point *out)
{
   simple_mtx_lock(&ctx->lock);

   if (!ctx->built) {
      bool cache = true;
      VkResult built;

      if (!create) {
         simple_mtx_unlock(&ctx->lock);
         return VK_NOT_READY;
      }

      built = panvk_sparse_ctx_build(dev, ctx, &cache);
      if (built != VK_SUCCESS && !cache) {
         simple_mtx_unlock(&ctx->lock);
         return built;
      }

      ctx->built = true;
      ctx->error = built;
   }

   if (ctx->error != VK_SUCCESS || ctx->update_error != VK_SUCCESS) {
      const VkResult error =
         ctx->error != VK_SUCCESS ? ctx->error : ctx->update_error;

      simple_mtx_unlock(&ctx->lock);
      return error;
   }

   *out = (struct panvk_sparse_sync_point){
      .hcontext = ctx->group,
      .fence = ctx->fence,
      .value = ctx->point,
   };
   return VK_SUCCESS;
}

VkResult
panvk_sparse_ctx_acquire(struct panvk_device *dev, bool create,
                         struct panvk_sparse_sync_point *out)
{
   if (panvk_sparse_caller_orders_updates(dev)) {
      /* 与 panvk_sparse_update 的同一判据：这类设备的传输在命令队列区段外建
       * 不出上下文。D3D12 前端按 0 个队列建逻辑设备，不会走到绑定队列。 */
      if (panvk_sparse_log_once(PANVK_SPARSE_LOG_QUEUE_NO_CONTEXT))
         mesa_loge("panvk: sparse bind queue submit refused (object=device "
                   "field=sparse context value=none create=%u): page table "
                   "updates on this device are ordered by the caller; there "
                   "is no device sparse context for the bind queue",
                   (unsigned)create);
      return VK_ERROR_UNKNOWN;
   }

   return panvk_sparse_ctx_lock(dev, &dev->sparse_mem.ctx, create, out);
}

void
panvk_sparse_ctx_release(struct panvk_device *dev, uint64_t point)
{
   struct panvk_sparse_ctx *ctx = &dev->sparse_mem.ctx;

   if (point > ctx->point)
      ctx->point = point;
   simple_mtx_unlock(&ctx->lock);
}

VkResult
panvk_sparse_update(struct panvk_device *dev, struct pan_kmod_va_range segment,
                    const struct pan_kmod_va_update_op *ops, uint32_t count,
                    const struct panvk_sparse_sync_point *after, uint32_t flags,
                    uint64_t *out_done)
{
   struct panvk_sparse_ctx *create_ctx = &dev->sparse_mem.create_ctx;
   struct panvk_sparse_sync_point from_dev;
   const struct panvk_sparse_sync_point *sync = after;
   struct pan_kmod_va_update update;
   const bool queued = (flags & PANVK_SPARSE_BIND_QUEUED) != 0;
   bool used_create_ctx = false;
   uint64_t done = 0;
   int ret;

   if (!out_done || (count > 0 && !ops)) {
      if (panvk_sparse_log_once(PANVK_SPARSE_LOG_REFUSED))
         mesa_loge("panvk: sparse page table update refused (object=call "
                   "field=%s value=NULL ops=%u segment=[0x%" PRIx64
                   ", +0x%" PRIx64 "])",
                   !out_done ? "out_done" : "ops", count, segment.start,
                   segment.size);
      return VK_ERROR_UNKNOWN;
   }

   /* QUEUED 失败时 *out_done 为 0 表示一块都没有排出；至少一块已排出时才写
    * 完成点（kmod 中途回错与 GPU 等待发不出去两处）。两个 D3D12 入口按
    * "*out_done 不为 0 则推进队列的点"处理，一块都没排出时队列的点不必动。 */
   if (queued)
      *out_done = 0;

   /* QUEUED 的 GPU 等待发在同步点的上下文上，after 为空时用的建对象上下文
    * 没有调用方的上下文可接；与 DO_NOT_WAIT 对 Flags.DoNotWait 的取值相反。 */
   if (queued &&
       (!after || (flags & PANVK_SPARSE_BIND_DO_NOT_WAIT) != 0)) {
      if (panvk_sparse_log_once(PANVK_SPARSE_LOG_QUEUED_FLAGS))
         mesa_loge("panvk: sparse page table update refused (object=segment "
                   "[0x%" PRIx64 ", +0x%" PRIx64 "] field=%s value=%s "
                   "flags=0x%x ops=%u): %s",
                   segment.start, segment.size, !after ? "after" : "flags",
                   !after ? "NULL" : "QUEUED|DO_NOT_WAIT", flags, count,
                   !after ? "queued page table updates need the caller's "
                            "rendering context for the GPU wait"
                          : "QUEUED keeps Flags.DoNotWait=0, DO_NOT_WAIT "
                            "sets it to 1");
      return VK_ERROR_UNKNOWN;
   }

   if (count == 0) {
      /* 没有操作时完成点就是同步点的值；没有给同步点时取建对象用的上下文的
       * 当前点，没建过上下文时为 0（那时没有任何更新排过）。该上下文因页表
       * 更新失败已标成不可用时，当前点不可信，返回缓存的错误码。 */
      VkResult result = VK_SUCCESS;

      if (after) {
         *out_done = after->value;
      } else {
         simple_mtx_lock(&create_ctx->lock);
         result = create_ctx->update_error;
         *out_done = create_ctx->built && create_ctx->error == VK_SUCCESS &&
                           result == VK_SUCCESS
                        ? create_ctx->point
                        : 0;
         simple_mtx_unlock(&create_ctx->lock);
      }
      return result;
   }

   if (!sync && panvk_sparse_caller_orders_updates(dev)) {
      /* 这类设备没有自己的稀疏上下文（传输在命令队列区段外无法创建上下文），尝试
       * 只会得到传输层的拒绝。直接拒绝，原因指明调用方没有给同步点。 */
      if (panvk_sparse_log_once(PANVK_SPARSE_LOG_NO_CONTEXT))
         mesa_loge("panvk: sparse page table update refused (object=segment "
                   "[0x%" PRIx64 ", +0x%" PRIx64 "] field=after value=NULL "
                   "ops=%u): page table updates on this device are ordered "
                   "by the caller; there is no object creation sparse context",
                   segment.start, segment.size, count);
      return VK_ERROR_UNKNOWN;
   }

   if (!sync) {
      /* 没有调用方给的同步点时用建对象用的上下文：整批更新排在它的当前点之后，
       * 持锁到这批完成，下一个没给同步点的调用才按新的当前点排序。这个上下文上
       * 只有页表更新，没有绑定队列的 GPU 等待，所以这里的 CPU 等待只等分页
       * 上下文执行完这批更新，不会等到应用的信号量；持锁期间绑定队列用的是另
       * 一把锁，不受影响。 */
      const VkResult locked =
         panvk_sparse_ctx_lock(dev, create_ctx, true, &from_dev);

      if (locked != VK_SUCCESS)
         return locked;

      sync = &from_dev;
      used_create_ctx = true;
   }

   update = (struct pan_kmod_va_update){
      .ops = ops,
      .op_count = count,
      .segment = segment,
      .copy_source = { 0, 0 },
      .hcontext = sync->hcontext,
      .fence_handle = sync->fence.handle,
      .fence_value = sync->value,
      .fence_cpu_va = sync->fence.cpu_va,
      .no_cpu_wait = queued,
      .do_not_wait = (flags & PANVK_SPARSE_BIND_DO_NOT_WAIT) != 0,
   };

   ret = pan_kmod_vm_update_va(dev->kmod.vm, &update, &done);
   if (ret) {
      if (panvk_sparse_log_once(PANVK_SPARSE_LOG_UPDATE))
         mesa_loge("panvk: sparse page table update failed (object=segment "
                   "[0x%" PRIx64 ", +0x%" PRIx64 "] field=ops value=%u "
                   "context=0x%" PRIx64 " fence=0x%x value=%" PRIu64
                   " do_not_wait=%u queued=%u)",
                   segment.start, segment.size, count, sync->hcontext,
                   sync->fence.handle, sync->value,
                   !!(flags & PANVK_SPARSE_BIND_DO_NOT_WAIT), (unsigned)queued);
      if (used_create_ctx) {
         /* 建对象用的上下文只走 kmod 的缺省模式（块间与返回前都在 CPU 上等），
          * 这种模式返回 -1 时 kmod 不写完成点（pan_wddm_kmod.c 的
          * wddm_vm_update_va），所以不知道栅栏已被前面的块推到哪一点：例如
          * 已排出一块、最后的 CPU 等待失败时，栅栏会到当前点加一，当前点却没有
          * 变。若照旧用这个当前点，下一次更新以它为 FenceValue、CPU 等它加一，
          * 这个等待会被已有的信号满足，函数在映射完成前返回。因此把这个上下文
          * 标成不可用：缓存错误码，此后不给同步点的更新直接返回它，不再排
          * 更新。组与栅栏仍由上下文持有，panvk_sparse_ctx_cleanup 照拆。这类
          * 失败多为设备已移除，此时其余工作同样无法继续。 */
         const VkResult result =
            panvk_kmod_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);

         create_ctx->update_error = result;
         if (panvk_sparse_log_once(PANVK_SPARSE_LOG_CREATE_CTX_UNUSABLE))
            mesa_loge("panvk: sparse context marked unusable after a failed "
                      "page table update (object=%s context field=point "
                      "value=%" PRIu64 " ret=%d): the fence may be past this "
                      "point, later page table updates without a sync point "
                      "return VkResult %d and are not queued",
                      panvk_sparse_ctx_name(dev, create_ctx),
                      create_ctx->point, ret, (int)result);
         simple_mtx_unlock(&create_ctx->lock);
         return result;
      }

      /* 只排队的模式下 kmod 在中途回错时，前面的块已交给系统，分页上下文会把
       * 栅栏信号到 done（kmod 返回 -1 时仍交回已排出部分的完成点）。照样在同步点
       * 的上下文上 GPU 等 done，并交回 done：调用方要从 done 加一起信号，否则
       * 此后的信号值与已排出的块重复或倒序，GPU 等待会被提前满足。整个调用仍按
       * 失败返回。done 不大于同步点时一块都没排出，*out_done 保持 0。 */
      if (queued && done > sync->value) {
         const int wret = pan_wddm_fence_wait_from_gpu(dev->kmod.dev,
                                                       sync->hcontext, 1,
                                                       &sync->fence, &done);

         *out_done = done;
         if (wret != 0 &&
             panvk_sparse_log_once(PANVK_SPARSE_LOG_QUEUED_GPU_WAIT))
            mesa_loge("panvk: sparse page table update partly queued and the "
                      "GPU wait for the queued part could not be issued "
                      "(object=context 0x%" PRIx64 " field=fence 0x%x "
                      "value=%" PRIu64 " ret=%d segment=[0x%" PRIx64
                      ", +0x%" PRIx64 "] ops=%u)",
                      sync->hcontext, sync->fence.handle, done, wret,
                      segment.start, segment.size, count);
      }
      return panvk_kmod_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);
   }

   if (queued) {
      /* 页表更新已排出，CPU 没有等它完成。在同步点的上下文上 GPU 等栅栏到达
       * 完成点：此后进入这个上下文的工作都排在页表更新之后。 */
      const int wret = pan_wddm_fence_wait_from_gpu(dev->kmod.dev,
                                                    sync->hcontext, 1,
                                                    &sync->fence, &done);

      *out_done = done;
      if (wret != 0) {
         if (panvk_sparse_log_once(PANVK_SPARSE_LOG_QUEUED_GPU_WAIT))
            mesa_loge("panvk: sparse page table update is queued but the GPU "
                      "wait for its completion could not be issued "
                      "(object=context 0x%" PRIx64 " field=fence 0x%x "
                      "value=%" PRIu64 " ret=%d segment=[0x%" PRIx64
                      ", +0x%" PRIx64 "] ops=%u); later work on this context "
                      "is not ordered after the update",
                      sync->hcontext, sync->fence.handle, done, wret,
                      segment.start, segment.size, count);
         return panvk_kmod_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);
      }
      return VK_SUCCESS;
   }

   if (used_create_ctx) {
      /* 分页上下文把栅栏信号到了完成点；下一次没给同步点的更新从这里往后排。 */
      create_ctx->point = done;
      simple_mtx_unlock(&create_ctx->lock);
   }

   *out_done = done;
   return VK_SUCCESS;
}

/* 一次入口调用生成的页表更新操作。64 项以内用栈上的数组，超过时按倍增扩容：
 * 一次图像绑定可能有几百段（大区域按块切，每块一段）。 */
#define PANVK_SPARSE_SMALL_OPS 64

struct panvk_sparse_op_list {
   struct pan_kmod_va_update_op *ops;
   uint32_t count;
   uint32_t cap;
   struct pan_kmod_va_update_op small[PANVK_SPARSE_SMALL_OPS];
};

static void
panvk_sparse_op_list_init(struct panvk_sparse_op_list *list)
{
   list->ops = list->small;
   list->count = 0;
   list->cap = ARRAY_SIZE(list->small);
}

static void
panvk_sparse_op_list_fini(struct panvk_sparse_op_list *list)
{
   if (list->ops != list->small)
      free(list->ops);
}

static bool
panvk_sparse_op_list_push(struct panvk_sparse_op_list *list,
                          const struct pan_kmod_va_update_op *op)
{
   if (list->count == list->cap) {
      const uint32_t cap = list->cap * 2;
      struct pan_kmod_va_update_op *ops = malloc(sizeof(*ops) * cap);

      if (!ops)
         return false;

      memcpy(ops, list->ops, sizeof(*ops) * list->count);
      if (list->ops != list->small)
         free(list->ops);
      list->ops = ops;
      list->cap = cap;
   }

   list->ops[list->count++] = *op;
   return true;
}

/* 把一段换算结果加进操作表。bo 是内存对象的 BO 或黑洞；段的 mem_offset 是
 * 内存里的偏移（对黑洞是黑洞内的偏移）。 */
static bool
panvk_sparse_op_list_push_seg(struct panvk_sparse_op_list *list,
                              struct pan_kmod_bo *bo, uint64_t va_base,
                              const struct panvk_sparse_seg *seg)
{
   const struct pan_kmod_va_update_op op = {
      .type = PAN_KMOD_VA_UPDATE_MAP,
      .va = {
         .start = va_base + seg->offset,
         .size = seg->size,
      },
      .map = {
         .bo = bo,
         .offset = seg->mem_offset,
         .alloc_size = seg->alloc_size,
      },
   };

   return panvk_sparse_op_list_push(list, &op);
}

/* 入口收到的参数不合：写一行原因并返回 VK_ERROR_UNKNOWN。这是驱动内部调用
 * 方的错误，不是应用的 Vulkan 用法错误（应用一侧由 vkQueueBindSparse 的参数
 * 核对挡住）。 */
static VkResult
panvk_sparse_bind_refuse(const char *what, const char *field, uint64_t value,
                         const char *detail)
{
   if (panvk_sparse_log_once(PANVK_SPARSE_LOG_BIND_REFUSED))
      mesa_loge("panvk: sparse bind refused (object=%s field=%s value=%" PRIu64
                " detail=%s); nothing is submitted",
                what, field, value, detail);
   return VK_ERROR_UNKNOWN;
}

/* 换算出的段没有通过核对：整批不提交，交出对象、绑定下标、段下标与不通过的
 * 字段。 */
static VkResult
panvk_sparse_bind_check_refuse(const char *what,
                               struct pan_kmod_va_range segment, uint32_t bind,
                               uint32_t seg_index,
                               const struct panvk_sparse_seg *in,
                               const char *field, uint64_t value)
{
   if (panvk_sparse_log_once(PANVK_SPARSE_LOG_BIND_CHECK))
      mesa_loge("panvk: sparse bind segment refused (object=%s [0x%" PRIx64
                ", +0x%" PRIx64 "] field=%s value=0x%" PRIx64
                " bind=%u seg=%u offset=0x%" PRIx64 " size=0x%" PRIx64
                " alloc_size=0x%" PRIx64 " null=%u); the batch is not submitted",
                what, segment.start, segment.size, field, value, bind, seg_index,
                in->offset, in->size, in->alloc_size, (unsigned)in->null);
   return VK_ERROR_UNKNOWN;
}

/* 取黑洞 BO 与它的大小。第一次用到时才建，无法创建时按建它时记下的原因
 * 返回，不解引用空指针。 */
static VkResult
panvk_sparse_bind_blackhole(struct panvk_device *dev,
                            struct pan_kmod_bo **out, uint64_t *out_size)
{
   struct pan_kmod_bo *blackhole = panvk_get_blackhole(dev);

   if (!blackhole) {
      if (panvk_sparse_log_once(PANVK_SPARSE_LOG_BIND_BLACKHOLE))
         mesa_loge("panvk: sparse bind needs the blackhole BO but it does not "
                   "exist (object=blackhole field=size value=0); the batch is "
                   "not submitted");
      return panvk_kmod_error(dev, dev->sparse_mem.blackhole_error);
   }

   *out = blackhole;
   *out_size = blackhole->size;
   return VK_SUCCESS;
}

/* 核对一组段并加进操作表。第一个不通过时写原因并整批不提交；*seg_index 跨
 * 调用累加，交出的是这个绑定里的第几段。 */
static VkResult
panvk_sparse_add_segs(struct panvk_sparse_op_list *list,
                      struct pan_kmod_bo *bo, const char *what,
                      struct pan_kmod_va_range segment, uint32_t bind,
                      uint32_t *seg_index,
                      const struct panvk_sparse_seg *segs, uint32_t count)
{
   for (uint32_t i = 0; i < count; i++) {
      const char *field = NULL;
      uint64_t value = 0;

      if (!panvk_sparse_ops_check(&segs[i], segment.size, &field, &value))
         return panvk_sparse_bind_check_refuse(what, segment, bind, *seg_index,
                                               &segs[i], field, value);

      if (!panvk_sparse_op_list_push_seg(list, bo, segment.start, &segs[i])) {
         if (panvk_sparse_log_once(PANVK_SPARSE_LOG_BIND_HOST_MEM))
            mesa_loge("panvk: sparse bind needs host memory (object=%s [0x%"
                      PRIx64 ", +0x%" PRIx64 "] field=ops value=%u bind=%u); "
                      "the batch is not submitted",
                      what, segment.start, segment.size, list->count + 1, bind);
         return VK_ERROR_OUT_OF_HOST_MEMORY;
      }

      (*seg_index)++;
   }

   return VK_SUCCESS;
}

/* 取稀疏驻留图像第 0 平面某一级的 64K 布局。只支持二维、单平面（与上游的绑定
 * 队列相同）。块的像素宽高照上游 image_to_mem_bind 取 64K 布局一块的纹素块数乘以
 * 格式的压缩块宽高，与标准块形状相同；块网格按该级的像素宽高向上取整。调用方
 * 已核对修饰符是 64K（panvk_sparse_bind_after），处理表收下 64K 时块字节数是 1、
 * 2、4、8、16 之一，块宽高不为 0。 */
static struct panvk_sparse_img_layout
panvk_sparse_image_layout(const struct panvk_image *image, uint32_t level)
{
   const struct panvk_image_plane *plane = &image->planes[0];
   const struct pan_image_slice_layout *slayout =
      &plane->plane.layout.slices[level];
   const struct pan_image_block_size tile_el =
      pan_interleaved_64k_tile_size_el(vk_format_to_pipe_format(image->vk.format));
   const uint32_t tile_w =
      tile_el.width * vk_format_get_blockwidth(image->vk.format);
   const uint32_t tile_h =
      tile_el.height * vk_format_get_blockheight(image->vk.format);

   return (struct panvk_sparse_img_layout){
      .tile_w = tile_w,
      .tile_h = tile_h,
      .tiles_x = panvk_sparse_ops_div_round_up(
         u_minify(image->vk.extent.width, level), tile_w),
      .tiles_y = panvk_sparse_ops_div_round_up(
         u_minify(image->vk.extent.height, level), tile_h),
      .tiles_z = 1,
      .level_offset = slayout->offset_B,
      .row_stride = slayout->tiled_or_linear.row_stride_B,
      .surface_stride = slayout->tiled_or_linear.surface_stride_B,
      .array_stride = plane->plane.layout.array_stride_B,
   };
}

/* 一个图像区域绑定：按块切开，每块一段 64 KiB；内存为空时这一段再按黑洞拆分。
 * 切出的块可能有数百个，16 块以内用栈上的数组。 */
static VkResult
panvk_sparse_bind_image_region(struct panvk_device *dev,
                               struct panvk_sparse_op_list *list,
                               struct pan_kmod_bo **blackhole,
                               uint64_t *blackhole_size, const char *what,
                               struct pan_kmod_va_range segment,
                               const struct panvk_image *image, uint32_t bind,
                               uint32_t *seg_index,
                               const VkSparseImageMemoryBind *in)
{
   const struct panvk_sparse_img_layout layout =
      panvk_sparse_image_layout(image, in->subresource.mipLevel);
   const struct panvk_sparse_img_region region = {
      .layer = in->subresource.arrayLayer,
      .x = in->offset.x,
      .y = in->offset.y,
      .z = in->offset.z,
      .width = in->extent.width,
      .height = in->extent.height,
      .depth = in->extent.depth,
      .mem_offset = in->memoryOffset,
   };
   struct panvk_sparse_img_block small[16];
   struct panvk_sparse_img_block *blocks = small;
   uint32_t block_count = 0;
   VkResult result = VK_SUCCESS;

   if (!panvk_sparse_ops_region_blocks(&region, layout.tile_w, layout.tile_h,
                                       1, PANVK_SPARSE_OPS_TILE_BYTES, small,
                                       ARRAY_SIZE(small), &block_count)) {
      blocks = malloc(sizeof(*blocks) * block_count);
      if (!blocks) {
         if (panvk_sparse_log_once(PANVK_SPARSE_LOG_BIND_HOST_MEM))
            mesa_loge("panvk: sparse bind needs host memory (object=%s [0x%"
                      PRIx64 ", +0x%" PRIx64 "] field=blocks value=%u bind=%u); "
                      "the batch is not submitted",
                      what, segment.start, segment.size, block_count, bind);
         return VK_ERROR_OUT_OF_HOST_MEMORY;
      }

      const bool ok = panvk_sparse_ops_region_blocks(
         &region, layout.tile_w, layout.tile_h, 1, PANVK_SPARSE_OPS_TILE_BYTES,
         blocks, block_count, &block_count);
      if (!ok) {
         free(blocks);
         return VK_ERROR_UNKNOWN;
      }
   }

   VK_FROM_HANDLE(panvk_device_memory, mem, in->memory);

   for (uint32_t b = 0; b < block_count && result == VK_SUCCESS; b++) {
      struct panvk_sparse_seg seg;
      const char *field = NULL;
      uint64_t value = 0;

      if (!panvk_sparse_ops_image_block(&layout, &blocks[b], &seg, &field,
                                        &value)) {
         if (panvk_sparse_log_once(PANVK_SPARSE_LOG_BIND_CHECK))
            mesa_loge("panvk: sparse bind image block refused (object=%s [0x%"
                      PRIx64 ", +0x%" PRIx64 "] field=%s value=%" PRIu64
                      " bind=%u block=%u level=%u layer=%u tile=%ux%u "
                      "grid=%ux%u): the block is not on the level's 64 KiB "
                      "tile grid, the batch is not submitted",
                      what, segment.start, segment.size, field, value, bind, b,
                      in->subresource.mipLevel, blocks[b].layer, layout.tile_w,
                      layout.tile_h, layout.tiles_x, layout.tiles_y);
         result = VK_ERROR_UNKNOWN;
         break;
      }

      if (in->memory == VK_NULL_HANDLE) {
         if (!*blackhole) {
            result = panvk_sparse_bind_blackhole(dev, blackhole,
                                                 blackhole_size);
            if (result != VK_SUCCESS)
               break;
         }

         struct panvk_sparse_seg null_segs[2];
         uint32_t null_count;

         panvk_sparse_ops_null(seg.offset, seg.size, *blackhole_size,
                               null_segs, &null_count);
         result = panvk_sparse_add_segs(list, *blackhole, what, segment, bind,
                                        seg_index, null_segs, null_count);
      } else {
         result = panvk_sparse_add_segs(list, mem->bo, what, segment, bind,
                                        seg_index, &seg, 1);
      }
   }

   if (blocks != small)
      free(blocks);

   return result;
}

VkResult
panvk_sparse_bind_after(struct panvk_device *dev,
                        const struct panvk_sparse_bind_batch *batch,
                        const struct panvk_sparse_sync_point *after,
                        uint32_t flags, uint64_t *out_done)
{
   struct panvk_sparse_op_list list;
   struct pan_kmod_va_range segment;
   struct pan_kmod_bo *blackhole = NULL;
   uint64_t blackhole_size = 0;
   uint32_t update_bind = 0;
   const char *what;
   VkResult result;

   if (!out_done)
      return panvk_sparse_bind_refuse("call", "out_done", 0, "NULL");

   if (!batch)
      return panvk_sparse_bind_refuse("call", "batch", 0, "NULL");

   /* buffer 与 image 恰好一个非空：一次调用只带一个对象的段。 */
   if ((batch->buffer == NULL) == (batch->image == NULL))
      return panvk_sparse_bind_refuse("call", "batch", 0,
                                      "buffer and image must differ");

   if (!batch->opaque && batch->opaque_count > 0)
      return panvk_sparse_bind_refuse("call", "opaque", batch->opaque_count,
                                      "pBinds is NULL");

   if (!batch->image_binds && batch->image_bind_count > 0)
      return panvk_sparse_bind_refuse("call", "image_binds",
                                      batch->image_bind_count,
                                      "pBinds is NULL");

   if (batch->buffer) {
      if (!(batch->buffer->vk.create_flags &
            VK_BUFFER_CREATE_SPARSE_BINDING_BIT))
         return panvk_sparse_bind_refuse("buffer", "create_flags",
                                         batch->buffer->vk.create_flags,
                                         "buffer is not sparse");

      /* 缓冲只有不透明区间，没有按块绑定的区域。 */
      if (batch->image_bind_count > 0)
         return panvk_sparse_bind_refuse("buffer", "image_bind_count",
                                         batch->image_bind_count,
                                         "buffers have no image regions");

      segment = panvk_sparse_segment_of_buffer(batch->buffer);
      what = "buffer";
   } else {
      if (!(batch->image->vk.create_flags & VK_IMAGE_CREATE_SPARSE_BINDING_BIT))
         return panvk_sparse_bind_refuse("image", "create_flags",
                                         batch->image->vk.create_flags,
                                         "image is not sparse");

      /* 图像区域只对驻留图像成立；不透明区间（mip 尾）对两者都成立。 */
      if (batch->image_bind_count > 0 &&
          !(batch->image->vk.create_flags &
            VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT))
         return panvk_sparse_bind_refuse("image", "image_bind_count",
                                         batch->image_bind_count,
                                         "image is not sparse residency");

      if (batch->image->vk.image_type != VK_IMAGE_TYPE_2D)
         return panvk_sparse_bind_refuse("image", "image_type",
                                         batch->image->vk.image_type,
                                         "only 2D images are supported");

      /* 按块换算只对 64K 布局成立（每块一段 64 KiB）。建图时已拒绝其它修饰符
       * 的稀疏驻留图像，这里不按断言结束，写原因并拒绝。 */
      if (batch->image_bind_count > 0 &&
          batch->image->vk.drm_format_mod != DRM_FORMAT_MOD_ARM_INTERLEAVED_64K)
         return panvk_sparse_bind_refuse(
            "image", "modifier", batch->image->vk.drm_format_mod,
            "only the 64 KiB interleaved layout is bound per sparse block");

      segment = panvk_sparse_segment_of_image(batch->image);
      what = "image";
   }

   if (segment.size == 0)
      return panvk_sparse_bind_refuse(what, "segment_size", 0,
                                      "the object has no reservation");

   /* 元数据方面不报，带这一位的绑定一律拒绝。 */
   for (uint32_t i = 0; i < batch->opaque_count; i++) {
      if (batch->opaque[i].flags & VK_SPARSE_MEMORY_BIND_METADATA_BIT) {
         if (panvk_sparse_log_once(PANVK_SPARSE_LOG_BIND_METADATA))
            mesa_loge("panvk: sparse bind refused (object=%s field=flags "
                      "value=0x%x bind=%u resourceOffset=0x%" PRIx64
                      " size=0x%" PRIx64 "); the driver reports no metadata "
                      "aspect, nothing is submitted",
                      what, batch->opaque[i].flags, i,
                      batch->opaque[i].resourceOffset, batch->opaque[i].size);
         return VK_ERROR_UNKNOWN;
      }
   }

   /* 图像区域只处理二维、单层的范围：区域起点与尺寸在块遍历前先核对，避免
    * 读到该级之外的布局。元数据方面不报，带这一位的区域绑定同样拒绝。 */
   for (uint32_t i = 0; i < batch->image_bind_count; i++) {
      const VkSparseImageMemoryBind *in = &batch->image_binds[i];

      if (in->flags & VK_SPARSE_MEMORY_BIND_METADATA_BIT) {
         if (panvk_sparse_log_once(PANVK_SPARSE_LOG_BIND_METADATA))
            mesa_loge("panvk: sparse bind refused (object=image field=flags "
                      "value=0x%x bind=%u offset=(%d,%d,%d) extent=%ux%ux%u); "
                      "the driver reports no metadata aspect, nothing is "
                      "submitted",
                      in->flags, i, in->offset.x, in->offset.y, in->offset.z,
                      in->extent.width, in->extent.height, in->extent.depth);
         return VK_ERROR_UNKNOWN;
      }

      if (in->subresource.mipLevel >= batch->image->vk.mip_levels)
         return panvk_sparse_bind_refuse("image", "mip_level",
                                         in->subresource.mipLevel,
                                         "mip level out of range");

      if (in->subresource.arrayLayer >= batch->image->vk.array_layers)
         return panvk_sparse_bind_refuse("image", "array_layer",
                                         in->subresource.arrayLayer,
                                         "array layer out of range");

      if (in->offset.z != 0 || in->extent.depth != 1)
         return panvk_sparse_bind_refuse("image", "depth",
                                         in->extent.depth,
                                         "only single-slice regions");
   }

   panvk_sparse_op_list_init(&list);
   result = VK_SUCCESS;

   for (uint32_t i = 0; i < batch->opaque_count && result == VK_SUCCESS; i++) {
      const VkSparseMemoryBind *in = &batch->opaque[i];
      uint32_t seg_index = 0;

      update_bind = i;

      if (in->memory == VK_NULL_HANDLE) {
         struct panvk_sparse_seg segs[2];
         uint32_t count;

         if (!blackhole) {
            result = panvk_sparse_bind_blackhole(dev, &blackhole,
                                                 &blackhole_size);
            if (result != VK_SUCCESS)
               break;
         }

         panvk_sparse_ops_null(in->resourceOffset, in->size, blackhole_size,
                              segs, &count);
         result = panvk_sparse_add_segs(&list, blackhole, what, segment, i,
                                        &seg_index, segs, count);
      } else {
         VK_FROM_HANDLE(panvk_device_memory, mem, in->memory);
         const struct panvk_sparse_seg seg = {
            .offset = in->resourceOffset,
            .size = in->size,
            .mem_offset = in->memoryOffset,
            .alloc_size = 0,
            .null = false,
         };

         result = panvk_sparse_add_segs(&list, mem->bo, what, segment, i,
                                        &seg_index, &seg, 1);
      }
   }

   for (uint32_t i = 0; i < batch->image_bind_count && result == VK_SUCCESS;
        i++) {
      uint32_t seg_index = 0;

      update_bind = batch->opaque_count + i;

      result = panvk_sparse_bind_image_region(dev, &list, &blackhole,
                                              &blackhole_size, what, segment,
                                              batch->image, i, &seg_index,
                                              &batch->image_binds[i]);
   }

   if (result == VK_SUCCESS) {
      result = panvk_sparse_update(dev, segment, list.ops, list.count, after,
                                   flags, out_done);

      /* kmod 已写页表更新的原因；这里补一行入口侧的上下文：哪个对象、哪条
       * 绑定（不透明绑定在前、图像区域在后）与操作数。已完成的块不回滚，调用
       * 方按失败处理整个对象。 */
      if (result != VK_SUCCESS &&
          panvk_sparse_log_once(PANVK_SPARSE_LOG_BIND_UPDATE))
         mesa_loge("panvk: sparse bind page table update failed (object=%s "
                   "[0x%" PRIx64 ", +0x%" PRIx64 "] field=ops value=%u "
                   "bind=%u bind_count=%u); kmod writes the failing operation, "
                   "the batch is not rolled back",
                   what, segment.start, segment.size, list.count, update_bind,
                   batch->opaque_count + batch->image_bind_count);
   }

   panvk_sparse_op_list_fini(&list);

   return result;
}

VkResult
panvk_sparse_bind_repeat_after(struct panvk_device *dev,
                               struct panvk_buffer *buffer,
                               struct panvk_image *image,
                               VkDeviceMemory memory, uint64_t memory_offset,
                               uint64_t range,
                               const struct panvk_sparse_sync_point *after,
                               uint32_t flags, uint64_t *out_done)
{
   struct pan_kmod_va_range segment;
   struct pan_kmod_va_update_op op;
   const char *what;

   if (!out_done)
      return panvk_sparse_bind_refuse("call", "out_done", 0, "NULL");

   if ((buffer == NULL) == (image == NULL))
      return panvk_sparse_bind_refuse("call", "object", 0,
                                      "buffer and image must differ");

   if (buffer) {
      segment = panvk_sparse_segment_of_buffer(buffer);
      what = "buffer";
   } else {
      segment = panvk_sparse_segment_of_image(image);
      what = "image";
   }

   if (segment.size == 0)
      return panvk_sparse_bind_refuse(what, "segment_size", 0,
                                      "the object has no reservation");

   if (range == 0 || range % PANVK_SPARSE_MEM_BIND_REPEAT_ALIGN != 0)
      return panvk_sparse_bind_refuse(what, "range", range,
                                      "range must be a nonzero multiple of 64 KiB");

   if (segment.size % range != 0)
      return panvk_sparse_bind_refuse(what, "segment_size", segment.size,
                                      "range must divide the segment");

   VK_FROM_HANDLE(panvk_device_memory, mem, memory);
   if (!mem)
      return panvk_sparse_bind_refuse(what, "memory", 0,
                                      "VK_NULL_HANDLE is not repeatable");

   if (memory_offset > mem->vk.size || range > mem->vk.size - memory_offset)
      return panvk_sparse_bind_refuse(what, "memory_offset", memory_offset,
                                      "range does not fit in the memory object");

   op = (struct pan_kmod_va_update_op){
      .type = PAN_KMOD_VA_UPDATE_MAP,
      .va = {
         .start = segment.start,
         .size = segment.size,
      },
      .map = {
         .bo = mem->bo,
         .offset = memory_offset,
         .alloc_size = range,
      },
   };

   return panvk_sparse_update(dev, segment, &op, 1, after, flags, out_done);
}

/*
 * 拆一个稀疏上下文：建过时先 CPU 等它的当前点（上限 PANVK_SPARSE_CTX_WAIT_NS），
 * 再拆栅栏、拆上下文。没建过或建立失败过时什么也不做。因页表更新失败标成不可用
 * 的（update_error）仍持有组与栅栏，仍然拆。只持 ctx 自己的锁。
 */
static void
panvk_sparse_ctx_cleanup(struct panvk_device *dev, struct panvk_sparse_ctx *ctx)
{
   struct pan_wddm_fence fence;
   uint32_t group;
   uint64_t point;
   int ret;

   simple_mtx_lock(&ctx->lock);

   if (!ctx->built || ctx->error != VK_SUCCESS) {
      simple_mtx_unlock(&ctx->lock);
      return;
   }

   fence = ctx->fence;
   group = ctx->group;
   point = ctx->point;

   if (point > 0) {
      ret = pan_wddm_fence_wait_from_cpu(
         dev->kmod.dev, 1, &fence, &point, false,
         os_time_get_absolute_timeout(PANVK_SPARSE_CTX_WAIT_NS));
      if (ret && panvk_sparse_log_once(panvk_sparse_ctx_is_queue(dev, ctx)
                                          ? PANVK_SPARSE_LOG_DESTROY_WAIT
                                          : PANVK_SPARSE_LOG_DESTROY_WAIT_CREATE))
         mesa_loge("panvk: sparse context did not reach its last point before "
                   "teardown (object=%s context monitored fence "
                   "field=FenceValue value=%" PRIu64 " ret=%d); the fence and "
                   "the context are destroyed anyway",
                   panvk_sparse_ctx_name(dev, ctx), point, ret);
   }

   pan_wddm_fence_destroy(dev->kmod.dev, &fence);
   pan_wddm_kmod_group_destroy(dev->kmod.dev, group);

   ctx->built = false;
   ctx->update_error = VK_SUCCESS;
   simple_mtx_unlock(&ctx->lock);
}

void
panvk_sparse_device_cleanup(struct panvk_device *dev)
{
   /* 拆两个上下文都在放黑洞与拆 VM 之前：页表更新排在它们上面，拆掉之后不能
    * 再用，而放黑洞之后也不再有能排更新的对象。两者互不等待，先后次序无关；
    * 先拆绑定队列的，再拆建对象用的。 */
   panvk_sparse_ctx_cleanup(dev, &dev->sparse_mem.ctx);
   panvk_sparse_ctx_cleanup(dev, &dev->sparse_mem.create_ctx);
}
#endif /* PAN_WDDM */

static uint64_t
panvk_choose_blackhole_size(const struct pan_kmod_vm *vm, uint64_t max_size)
{
   uint64_t blackhole_size = 0;
   u_foreach_bit64(pgsize_bit, vm->pgsize_bitmap) {
      uint64_t pgsize = (uint64_t)1 << pgsize_bit;
      if (blackhole_size > 0 && pgsize > max_size)
         break;
      blackhole_size = pgsize;
   }

   return blackhole_size;
}

static void
panvk_blackhole_init(const void *_dev)
{
   struct panvk_device *dev = *(void *const *)_dev;

   uint64_t blackhole_size = panvk_choose_blackhole_size(dev->kmod.vm, 0x200000);

   dev->sparse_mem.blackhole =
      panvk_kmod_bo_alloc(dev, dev->kmod.vm, blackhole_size,
                          PAN_KMOD_BO_FLAG_NO_MMAP, "sparse blackhole BO",
                          &dev->sparse_mem.blackhole_error);
}

struct pan_kmod_bo *
panvk_get_blackhole(struct panvk_device *dev)
{
   util_call_once_data(&dev->sparse_mem.blackhole_once, panvk_blackhole_init, &dev);
   return dev->sparse_mem.blackhole;
}

/* rk3588gpu-win：binder 走通用 pan_kmod_vm_op 批 +
 * pan_kmod_vm_bind IMMEDIATE——Linux（panthor 后端）与 Windows（wddm 后端）
 * 同一条路；此前直发 DRM_IOCTL_PANTHOR_VM_BIND 只在 panthor 上成立，
 * drm_fd/vm_id 字段随之去掉。VA 全部是 UMD 堆 panvk_as_alloc 的显式值
 *  */
struct panvk_vm_binder {
   struct pan_kmod_vm *vm;

   struct pan_kmod_vm_op *ops;
   size_t op_count;
   size_t op_cap;
};

static int
panvk_vm_binder_flush(struct panvk_vm_binder *b)
{
   if (b->op_count == 0)
      return 0;

   int ret = pan_kmod_vm_bind(b->vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE,
                              b->ops, b->op_count);
   b->op_count = 0;
   return ret;
}

static int
panvk_vm_binder_bind(struct panvk_vm_binder *b, const struct pan_kmod_vm_op *op)
{
   if (b->op_count == b->op_cap) {
      int ret = panvk_vm_binder_flush(b);
      if (ret)
         return ret;
   }
   assert(b->op_count < b->op_cap);
   b->ops[b->op_count++] = *op;
   return 0;
}

VkResult
panvk_map_to_blackhole(struct panvk_device *device, uint64_t address, uint64_t size)
{
   struct pan_kmod_bo *blackhole = panvk_get_blackhole(device);

   /* 黑洞 BO 在第一次用到时才建，无法创建时（主机内存不足、显存不足、内核
    * 设备已移除）是空指针：按建它时记下的原因返回，不解引用 */
   if (!blackhole)
      return panvk_kmod_error(device, device->sparse_mem.blackhole_error);

   uint64_t blackhole_size = blackhole->size;

   struct pan_kmod_vm_op ops[16] = {};
   struct panvk_vm_binder binder = {
      .vm = device->kmod.vm,

      .ops = ops,
      .op_cap = ARRAY_SIZE(ops),
   };

   uint64_t off = 0;
   while (off < size) {
      uint64_t va = address + off;
      uint64_t bo_offset = va & (blackhole_size - 1);
      uint64_t range = MIN2(blackhole_size - bo_offset, size - off);
      struct pan_kmod_vm_op op = {
         .type = PAN_KMOD_VM_OP_TYPE_MAP,
         .va = {
            .start = va,
            .size = range,
         },
         .map = {
            .bo = blackhole,
            .bo_offset = bo_offset,
         },
      };
      int ret = panvk_vm_binder_bind(&binder, &op);
      if (ret)
         goto err_unmap;

      off += range;
   }
   assert(off == size);

   int ret = panvk_vm_binder_flush(&binder);
   if (ret)
      goto err_unmap;

   return VK_SUCCESS;

err_unmap:
   {
      struct pan_kmod_vm_op unmap = {
         .type = PAN_KMOD_VM_OP_TYPE_UNMAP,
         .va = {
            .start = address,
            .size = size,
         },
      };
      ASSERTED int ret = pan_kmod_vm_bind(
         device->kmod.vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &unmap, 1);
      assert(!ret);
   }

   return panvk_kmod_error(device, VK_ERROR_OUT_OF_DEVICE_MEMORY);
}
