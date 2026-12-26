/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：VK-DEV-W32X
 */

/* VK_KHR_win32_keyed_mutex 的两个队列入口（W3-9 第二期，从 panvk_vX_gpu_queue.c 搬来）：
 * 只由 meson 在 Windows 档编入，不写平台条件。 */

#include "panvk_device.h"
#include "panvk_keyed_mutex.h"
#include "panvk_macros.h"
#include "panvk_queue.h"

/*
 * VK_KHR_win32_keyed_mutex 的入口。只在 Windows 档定义：其余档没有 D3DKMT 的
 * 键控互斥原语，vk_common_QueueSubmit2 照旧接管入口。
 *
 * 队列上的提交可能来自 GPU 队列（有 WDDM 组号，keyed mutex 的 GPU 等与信号
 * 排在它的上下文上）或绑定队列（没有组号，带 keyed mutex 结构的提交拒绝）。
 * 用 driver_submit 区分两者，不按对象类型判：两个队列都是 VkQueue。
 */
/* 键控互斥的提交上下文：GPU 队列交组号与内部时间线（跨队列释放时，释放队列
 * 等取得队列在取得那次提交之后信号的点）；绑定队列三项都是空 */
static struct panvk_keyed_mutex_ctx
panvk_per_arch(keyed_mutex_ctx)(struct vk_queue *queue)
{
   struct panvk_device *device = to_panvk_device(queue->base.device);
   struct panvk_keyed_mutex_ctx ctx = {
      .kmod_dev = device->kmod.dev,
      .queue = queue,
   };

   if (queue->driver_submit == panvk_per_arch(gpu_queue_submit)) {
      struct panvk_gpu_queue *gpu_queue =
         panvk_gpu_queue_from_handle((VkQueue)queue);

      ctx.hcontext = gpu_queue->group_handle;
      ctx.queue_sync = gpu_queue->internal_sync;
      ctx.queue_point = &gpu_queue->internal_point;
   }
   return ctx;
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_per_arch(QueueSubmit2)(VkQueue _queue, uint32_t submitCount,
                             const VkSubmitInfo2 *pSubmits, VkFence _fence)
{
   VK_FROM_HANDLE(vk_queue, queue, _queue);
   const struct panvk_keyed_mutex_ctx ctx =
      panvk_per_arch(keyed_mutex_ctx)(queue);

   return panvk_keyed_mutex_submit2(&ctx, submitCount, pSubmits, _fence,
                                    &panvk_keyed_mutex_kmod_ops);
}

/*
 * v1 入口。VK_KHR_win32_keyed_mutex 的结构可以挂在 VkSubmitInfo 与
 * VkSubmitInfo2 上；上游 vk_common_QueueSubmit 转 VkSubmitInfo2 时只复制
 * VkPerformanceQuerySubmitInfoKHR，不复制键控互斥结构，因此 v1 提交的键控
 * 互斥到不了 QueueSubmit2，必须在入口这一层转一次。
 *
 * 转换（字段口径照 vk_common_QueueSubmit）与键控互斥结构的复制在
 * panvk_keyed_mutex_submit_v1 里，本函数只取队列的提交上下文。
 */
VKAPI_ATTR VkResult VKAPI_CALL
panvk_per_arch(QueueSubmit)(VkQueue _queue, uint32_t submitCount,
                            const VkSubmitInfo *pSubmits, VkFence _fence)
{
   VK_FROM_HANDLE(vk_queue, queue, _queue);
   const struct panvk_keyed_mutex_ctx ctx =
      panvk_per_arch(keyed_mutex_ctx)(queue);

   return panvk_keyed_mutex_submit_v1(&ctx, submitCount, pSubmits, _fence,
                                      &panvk_keyed_mutex_kmod_ops);
}
