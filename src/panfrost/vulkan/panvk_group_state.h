/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * GPU 队列状态查询结果的判定。
 *
 * 运行时的 vk_device_check_status（src/vulkan/runtime/vk_device.h）要求驱动的
 * check_status 只返回 VK_SUCCESS 或 VK_ERROR_DEVICE_LOST；返回
 * VK_ERROR_DEVICE_LOST 之前必须已把设备标成丢失（vk_queue_set_lost 或
 * vk_device_set_lost），否则调试构建在断言处中止。没有第三种返回值：状态查询
 * 本身失败时，驱动只能在"判丢"与"按未丢失返回"之间二选一。
 *
 * Windows 的查询入口是 pan_wddm_kmod_group_get_state_nt（一次 Escape）。它的返回值
 * 与判定如下，驱动与主机单测共用这一个函数（单测见
 * tests/panvk_group_state_test.c）：
 *   - 0，状态里没有 TIMEDOUT 与 FATAL_FAULT：未丢失。INNOCENT 只与 TIMEDOUT 同时
 *     出现（drm-uapi/panthor_drm.h），不单独判断。
 *   - 0，状态里有 TIMEDOUT 或 FATAL_FAULT：组已被内核驱动停掉，判丢。
 *   - -ENODEV：设备已移除或处于错误态（STATUS_DEVICE_REMOVED、
 *     STATUS_GRAPHICS_GPU_EXCEPTION_ON_DEVICE），判丢。
 *   - -ENOMEM：内核驱动的内存或内核对象地址空间暂时不足，查询没有执行，组的
 *     状态未知。不判丢：判丢不可撤销，应用只能重建设备，而内存不足会恢复。
 *     按未丢失返回，下一次检查重新查询；组若确已被停掉，查询恢复后即判丢。
 *     命令流错误另由 csf/panvk_vX_gpu_queue.c 的 gpu_queue_check_status 在查询
 *     之前读子队列上下文的 last_error 判断，不依赖这次查询。
 *   - 其余失败（-EACCES、-1 等）：内核驱动拒绝了这次查询，例如找不到这个组。
 *     这类拒绝重试也不会成功，组已不可用，判丢。Linux 的上游实现对查询失败一律
 *     判丢，这里除 -ENOMEM 外与它相同。
 */
// 文档：VK-CMD-LOST

#ifndef PANVK_GROUP_STATE_H
#define PANVK_GROUP_STATE_H

#include <errno.h>
#include <stdint.h>

#include "drm-uapi/panthor_drm.h"
#include "util/log.h"
#include "util/u_atomic.h"

enum panvk_group_state_verdict {
   /* 组正常 */
   PANVK_GROUP_STATE_OK,
   /* 组或设备已丢失：调 vk_queue_set_lost */
   PANVK_GROUP_STATE_LOST,
   /* 查询暂时失败，状态未知：按未丢失返回，写原因日志 */
   PANVK_GROUP_STATE_UNKNOWN,
};

/* ret 为 pan_wddm_kmod_group_get_state_nt 的返回值，state 为它写出的
 * DRM_PANTHOR_GROUP_STATE_* 位（ret 非 0 时不读）。 */
static inline enum panvk_group_state_verdict
panvk_group_state_judge(int ret, uint32_t state)
{
   if (ret == 0) {
      return (state & (DRM_PANTHOR_GROUP_STATE_TIMEDOUT |
                       DRM_PANTHOR_GROUP_STATE_FATAL_FAULT))
                ? PANVK_GROUP_STATE_LOST
                : PANVK_GROUP_STATE_OK;
   }

   if (ret == -ENOMEM)
      return PANVK_GROUP_STATE_UNKNOWN;

   return PANVK_GROUP_STATE_LOST;
}

/* 记一次判定为 PANVK_GROUP_STATE_UNKNOWN 的查询。内存不足持续时，每次检查队列
 * 状态（vkGetFenceStatus、vkGetSemaphoreCounterValue、vkGetQueryPoolResults
 * 等）都会重新查询并失败，所以原因只在第一次写出，此后只计数；kmod 后端的
 * pan_wddm_kmod_group_get_state_nt 对 -ENOMEM 不写日志，这一行是唯一的记录。
 * count 为队列上的累计次数，可在多个线程上同时递增；queue 与 hcontext 只用于
 * 日志；nt 为 kmod 后端交回的 NTSTATUS。返回递增后的次数。 */
static inline uint32_t
panvk_group_state_note_unknown(uint32_t *count, const void *queue,
                               uint32_t hcontext, int ret, uint32_t nt)
{
   const uint32_t n = p_atomic_inc_return(count);

   if (n == 1) {
      mesa_logw("panvk: queue %p (hContext=0x%x): group state query failed "
                "with err=%d, nt=0x%08x (kernel driver out of memory or of "
                "kernel object address space); the group state is unknown, "
                "the queue is not marked lost and the query is retried on the "
                "next status check; later failures of this kind are only "
                "counted",
                queue, hcontext, ret, nt);
   }
   return n;
}

#endif
