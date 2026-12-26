/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：VK-DEV-SYNC、VK-CMD-COMP、VK-DEV-ENUM、D12-INTG-ETW、VK-CMD-LOST、VK-CMD-GFX
 */

/* panvk_vX_gpu_queue.c 的 WDDM 分支调用的、搬到 panvk_vX_gpu_queue_wddm.c 的入口
 * 与 WDDM 版组优先级类型。两边都按架构编，导出名经 panvk_per_arch 带架构后缀，
 * 调用点照旧写原名，由本头的别名宏改写；只被这两个文件包含，
 * panvk_vX_gpu_queue.c 在它的 PAN_WDDM include 块里包含。
 *
 * create_group、get_group_priority、destroy_group 名字较普通：本头必须是两个 .c 里
 * 最后一条 include，别名宏才不会改写到别的头里的同名标识符。 */

#ifndef PANVK_GPU_QUEUE_WDDM_H
#define PANVK_GPU_QUEUE_WDDM_H

#ifndef PAN_ARCH
#error "panvk_gpu_queue_wddm.h is per-arch"
#endif

#include <stdint.h>

#include "vulkan/vulkan_core.h"

#include "lib/kmod/pan_kmod.h"

#include "panvk_macros.h"
#include "panvk_queue.h"

struct panvk_device;
struct panvk_gpu_queue;
struct pan_wddm_tiler_heap_params;
struct panvk_physical_device;
struct panvk_tiler_heap;
struct vk_queue_submit;
struct vk_sync;
struct pan_wddm_queue_stream;

/* rk3588gpu-win：组优先级类型按平台分——Win 收 PAN_KMOD_GROUP_ALLOW_PRIORITY_*
 * 单值位（pan_kmod.h；pan_wddm_kmod.h：LOW/MEDIUM →
 * RKG_CTX_PRIO_* 同值，HIGH/RT 原值透传、KMD 回 ACCESS_DENIED → 降级重试） */
typedef enum pan_kmod_group_allow_priority_flags panvk_group_priority;

/* 提交前在 GPU 侧等分页点（init_subqueue 与 panvk_queue_submit_ioctl 的 WDDM
 * 分支调用）。 */
int panvk_per_arch(gpu_queue_wddm_wait_paging)(const struct panvk_device *dev,
                                               uint32_t group_handle);

/* WDDM 版调度组创建（create_gpu_queue 调用；DRM 版留在 panvk_vX_gpu_queue.c 的 #ifndef PAN_WDDM 块）。 */
VkResult panvk_per_arch(gpu_queue_wddm_create_group)(
   struct panvk_gpu_queue *queue, panvk_group_priority group_priority);

/* 建 tiler 堆失败的日志（init_tiler 的 WDDM 分支调用）。 */
void panvk_per_arch(gpu_queue_wddm_log_tiler_heap_failure)(
   const struct pan_wddm_tiler_heap_params *thp, int ret, VkResult result);

#define panvk_gpu_queue_wait_paging panvk_per_arch(gpu_queue_wddm_wait_paging)
#define create_group panvk_per_arch(gpu_queue_wddm_create_group)
#define log_tiler_heap_failure panvk_per_arch(gpu_queue_wddm_log_tiler_heap_failure)
/* T3：组优先级与拆组的 WDDM 版整函数搬到 panvk_vX_gpu_queue_wddm.c（别名用原名）。 */
panvk_group_priority panvk_per_arch(gpu_queue_wddm_get_group_priority)(
   const VkDeviceQueueCreateInfo *create_info);
void panvk_per_arch(gpu_queue_wddm_destroy_group)(struct panvk_gpu_queue *queue);

/* W3-9 第二期：panvk_vX_gpu_queue.c 函数体内的 PAN_WDDM 分支收成的 11 个钩子。 */
VkResult panvk_per_arch(gpu_queue_wddm_init_subqueue_submit)(
   struct panvk_device *dev, struct panvk_gpu_queue *queue,
   enum panvk_subqueue_id subqueue, uint64_t init_stream_addr,
   uint32_t init_stream_size);
void panvk_per_arch(gpu_queue_wddm_frag_diag_flags)(struct panvk_device *dev,
                                                    bool *plist_snap,
                                                    bool *start_delay);
VkResult panvk_per_arch(gpu_queue_wddm_tiler_heap_create)(
   struct panvk_device *dev, const struct panvk_physical_device *phys_dev,
   struct panvk_tiler_heap *tiler_heap, uint64_t *first_chunk_gpu_va);
void panvk_per_arch(gpu_queue_wddm_tiler_heap_destroy)(
   struct panvk_device *dev, struct panvk_tiler_heap *tiler_heap);
void panvk_per_arch(gpu_queue_wddm_init_waits)(
   const struct vk_queue_submit *vk_submit, struct vk_sync **wait_syncs,
   uint64_t *wait_values, uint32_t *wait_count);
VkResult panvk_per_arch(gpu_queue_wddm_submit_waits)(
   struct panvk_gpu_queue *queue, uint32_t wait_count,
   struct vk_sync **wait_syncs, uint64_t *wait_values);
VkResult panvk_per_arch(gpu_queue_wddm_submit_streams)(
   const struct panvk_device *dev, struct panvk_gpu_queue *queue,
   uint32_t qsubmit_count, bool *cut_after,
   struct pan_wddm_queue_stream *streams);
void panvk_per_arch(gpu_queue_wddm_process_signals)(
   struct panvk_device *dev, struct panvk_gpu_queue *queue,
   const struct vk_queue_submit *vk_submit, bool force_sync,
   uint32_t utrace_queue_mask);
VkResult panvk_per_arch(gpu_queue_wddm_signal_prelude)(
   struct panvk_gpu_queue *queue, uint64_t prelude_fence_point);
void panvk_per_arch(gpu_queue_wddm_log_group_state_unknown)(
   struct panvk_gpu_queue *queue);
VkResult panvk_per_arch(gpu_queue_wddm_check_group_state)(
   struct panvk_device *dev, struct panvk_gpu_queue *queue);

#define get_group_priority panvk_per_arch(gpu_queue_wddm_get_group_priority)
#define destroy_group panvk_per_arch(gpu_queue_wddm_destroy_group)
#define wddm_init_subqueue_submit panvk_per_arch(gpu_queue_wddm_init_subqueue_submit)
#define wddm_frag_diag_flags panvk_per_arch(gpu_queue_wddm_frag_diag_flags)
#define wddm_tiler_heap_create panvk_per_arch(gpu_queue_wddm_tiler_heap_create)
#define wddm_tiler_heap_destroy panvk_per_arch(gpu_queue_wddm_tiler_heap_destroy)
#define wddm_init_waits panvk_per_arch(gpu_queue_wddm_init_waits)
#define wddm_submit_waits panvk_per_arch(gpu_queue_wddm_submit_waits)
#define wddm_submit_streams panvk_per_arch(gpu_queue_wddm_submit_streams)
#define wddm_process_signals panvk_per_arch(gpu_queue_wddm_process_signals)
#define wddm_signal_prelude panvk_per_arch(gpu_queue_wddm_signal_prelude)
#define wddm_log_group_state_unknown panvk_per_arch(gpu_queue_wddm_log_group_state_unknown)
#define wddm_check_group_state panvk_per_arch(gpu_queue_wddm_check_group_state)

#endif /* PANVK_GPU_QUEUE_WDDM_H */
