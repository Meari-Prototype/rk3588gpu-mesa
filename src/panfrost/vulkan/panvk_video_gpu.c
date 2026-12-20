/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-DEC

/*
 * panvk_video_gpu.c --
 *     Vulkan 视频解码队列的工作线程在 Mali 一侧：内部 GPU 队列、一张复用的内部
 *     命令缓冲与常驻 CPU 映射的内部块。
 *
 *     结构、不变式与理由写在 panvk_video_gpu.h。本文件实现五件：
 *
 *       1. 建与拆内部 GPU 队列：按架构调 panvk_per_arch(create_gpu_queue)（节点 0、
 *          媒介优先级），建成后从 device->vk.queues 摘下（应用线程的
 *          vkDeviceWaitIdle 因此不会向它提交空批），拆之前挂回（vk_queue_finish
 *          要求它在链表上）。两步都在本文件的一把静态锁内。
 *
 *       2. 内部命令缓冲：一个命令池、一张命令缓冲复用，同一时刻至多一张打开。关闭
 *          之前录一条全局屏障（源 ALL_COMMANDS|MEMORY_WRITE，目的
 *          ALL_COMMANDS|HOST|MEMORY_READ|MEMORY_WRITE|HOST_READ）：PanVK 在提交末尾
 *          按"写对主机可见"清 Mali 的 L2，写入因此在工作线程 CPU 等到完成之后对
 *          CPU 与视频单元可任务中途返回、没有交出时，下一次取用先结束再复位。
 *
 *       3. 完成：内部时间线信号量，工作线程 CPU 等上限 10 秒；超时或等待失败按
 *          设备丢失处理并记"在途"，此后不再取用，拆除时不拆命令池。
 *
 *       4. 码流拷贝：源是应用的 VkBuffer（任意偏移），目的偏移 0，长度 =
 *          srcBufferRange；超过目的块大小时不录、写原因、回失败。
 *
 *       5. 内部块：VkDeviceMemory（HOST_VISIBLE|HOST_COHERENT、非缓存优先）加一条
 *          覆盖整块的 VkBuffer（TRANSFER_DST），CPU 映射常驻，32 位地址经
 *          panvk_video_memory_map32。
 *
 *     内核入口经设备分派表的 Vulkan 入口、kmod 的只读判定与 32 位映射/解映射调用；
 *     本文件不直接调 CSF 内部函数与视频一层的写表提交。
 */

/* 本文件要看 panvk_video.h 与 panvk_video_queue.h 的实现段（视频对象、队列结构），
 * 在包含任何头之前打开实现段的开关。 */
#define PANVK_VIDEO_DEVICE_IMPL 1

/* panvk_video_queue.h 的实现段带进 kmod 的视频头，它们经 windows.h/d3dkmthk.h 引入
 * 两个宏必须先于任何可能引入它的头（照 csf/panvk_vX_gpu_queue.c 与
 * panvk_video_queue.c 的文件头）。本文件是 Windows 档的 .c，可以包含它们。 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN 1
#endif
#ifndef NOMINMAX
#define NOMINMAX 1
#endif

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "vk_alloc.h"
#include "vk_log.h"
#include "vk_queue.h"

#include "util/list.h"
#include "util/log.h"
#include "util/macros.h"
#include "util/simple_mtx.h"
#include "util/u_atomic.h"

#include "c11/threads.h"

#include "pan_props.h"

#include "panvk_device.h"
#include "panvk_device_memory.h"
#include "panvk_macros.h"
#include "panvk_physical_device.h"
#include "panvk_video.h"
#include "panvk_video_gpu.h"
#include "panvk_video_queue.h"

#include "kmod/pan_wddm_kmod.h"

/* create_gpu_queue 与 destroy_gpu_queue 按架构各编一份，本文件只编一次，因此在这里
 * 声明用到的各架构原型，再经 panvk_arch_dispatch 调用（写法与 panvk_d3d12_queue.c
 * 相同）。 */
#define PANVK_VIDEO_GPU_PER_ARCH(_ver)                                        \
   VkResult panvk_v##_ver##_create_gpu_queue(                                 \
      struct panvk_device *dev, const VkDeviceQueueCreateInfo *create_info,  \
      uint32_t queue_idx, struct vk_queue **out_queue);                      \
   void panvk_v##_ver##_destroy_gpu_queue(struct vk_queue *vk_queue)

PANVK_VIDEO_GPU_PER_ARCH(6);
PANVK_VIDEO_GPU_PER_ARCH(7);
PANVK_VIDEO_GPU_PER_ARCH(10);
PANVK_VIDEO_GPU_PER_ARCH(12);
PANVK_VIDEO_GPU_PER_ARCH(13);

/* 建拆内部队列的锁：create_gpu_queue 经 vk_queue_init 把队列挂进 device->vk.queues，
 * destroy_gpu_queue 经 vk_queue_finish 摘下，两处都不加锁（运行时只在 vkCreateDevice
 * 与 vkDestroyDevice 里建拆队列）。本文件的内部队列在任何线程上按需建拆，因此两步
 * 都在这把锁内。运行时的设备队列链表本身没有锁，摘与挂的改动与 vkDeviceWaitIdle 的
 * 遍历仍有同一个窗口，这一点与 D3D12 内部队列相同（panvk_d3d12_queue.c 的文件头）。 */
static simple_mtx_t panvk_video_gpu_list_lock = SIMPLE_MTX_INITIALIZER;

/* 每条视频队列的内部 GPU 队列：按 queue 查找（不在 panvk_video_queue 的结构上加
 * 字段）。链表与锁同上面一把。 */
static struct list_head panvk_video_gpu_list = {
   &panvk_video_gpu_list,
   &panvk_video_gpu_list,
};

/* 每类拒绝与失败的原因。每类在进程内第一次出现时写全文，此后只计数：应用反复
 * 触发同一种不合格时日志不被重复行占满。 */
enum panvk_video_gpu_reason {
   PANVK_VIDEO_GPU_REASON_NOT_WORKER = 0,
   PANVK_VIDEO_GPU_REASON_DEVICE_LOST,
   PANVK_VIDEO_GPU_REASON_QUEUE_CREATE,
   PANVK_VIDEO_GPU_REASON_TIMELINE_CREATE,
   PANVK_VIDEO_GPU_REASON_POOL_CREATE,
   PANVK_VIDEO_GPU_REASON_CMDBUF_ALLOC,
   PANVK_VIDEO_GPU_REASON_TAKE_IN_FLIGHT,
   PANVK_VIDEO_GPU_REASON_OPEN_AT_TAKE,
   PANVK_VIDEO_GPU_REASON_NOT_RECORDING_COPY,
   PANVK_VIDEO_GPU_REASON_NOT_RECORDING_END,
   PANVK_VIDEO_GPU_REASON_END_OPEN,
   PANVK_VIDEO_GPU_REASON_RESET,
   PANVK_VIDEO_GPU_REASON_BEGIN,
   PANVK_VIDEO_GPU_REASON_END,
   PANVK_VIDEO_GPU_REASON_SUBMIT,
   PANVK_VIDEO_GPU_REASON_WAIT,
   PANVK_VIDEO_GPU_REASON_COPY_WHOLE_SIZE,
   PANVK_VIDEO_GPU_REASON_COPY_RANGE,
   PANVK_VIDEO_GPU_REASON_COPY_INPUT,
   PANVK_VIDEO_GPU_REASON_BLOCK_TYPE,
   PANVK_VIDEO_GPU_REASON_BLOCK_PARAMS,
   PANVK_VIDEO_GPU_REASON_BLOCK_BUFFER,
   PANVK_VIDEO_GPU_REASON_BLOCK_MEMORY,
   PANVK_VIDEO_GPU_REASON_BLOCK_BIND,
   PANVK_VIDEO_GPU_REASON_BLOCK_MAP,
   PANVK_VIDEO_GPU_REASON_BLOCK_VA,
   PANVK_VIDEO_GPU_REASON_KEEP_POOL,
   PANVK_VIDEO_GPU_REASON_KEEP_BLOCK_NO_DEVICE,
   PANVK_VIDEO_GPU_REASON_KEEP_BLOCK,
   PANVK_VIDEO_GPU_REASON_COUNT,
};

static uint32_t panvk_video_gpu_reason_counts[PANVK_VIDEO_GPU_REASON_COUNT];

static bool
panvk_video_gpu_first_reason(enum panvk_video_gpu_reason reason)
{
   return p_atomic_inc_return(&panvk_video_gpu_reason_counts[reason]) == 1;
}

/* kmod 设备是否已被标成移除：只读标志，不进内核、不发 Escape，可在任意线程调用。 */
static bool
panvk_video_gpu_device_removed(struct panvk_device *device)
{
   return device->kmod.dev == NULL || pan_wddm_kmod_dev_is_removed(device->kmod.dev);
}

/* ------------------------------------------------------------------ */
/* 内部命令缓冲的状态机（纯逻辑）                                       */
/* ------------------------------------------------------------------ */

int
panvk_video_gpu_cmdbuf_take(struct panvk_video_gpu *gpu, bool *out_open)
{
   if (out_open != NULL)
      *out_open = false;

   if (gpu == NULL || gpu->cmd.state == PANVK_VIDEO_GPU_CMDBUF_IN_FLIGHT)
      return -1;

   if (out_open != NULL)
      *out_open = gpu->cmd.state == PANVK_VIDEO_GPU_CMDBUF_RECORDING;

   gpu->cmd.state = PANVK_VIDEO_GPU_CMDBUF_RECORDING;

   return 0;
}

void
panvk_video_gpu_cmdbuf_handover(struct panvk_video_gpu *gpu)
{
   if (gpu != NULL && gpu->cmd.state == PANVK_VIDEO_GPU_CMDBUF_RECORDING)
      gpu->cmd.state = PANVK_VIDEO_GPU_CMDBUF_UNUSED;
}

void
panvk_video_gpu_cmdbuf_in_flight(struct panvk_video_gpu *gpu)
{
   if (gpu != NULL && gpu->cmd.state != PANVK_VIDEO_GPU_CMDBUF_IN_FLIGHT)
      gpu->cmd.state = PANVK_VIDEO_GPU_CMDBUF_IN_FLIGHT;
}

bool
panvk_video_gpu_cmdbuf_is_in_flight(const struct panvk_video_gpu *gpu)
{
   return gpu != NULL && gpu->cmd.state == PANVK_VIDEO_GPU_CMDBUF_IN_FLIGHT;
}

/* ------------------------------------------------------------------ */
/* 码流拷贝的范围判定（纯逻辑）                                         */
/* ------------------------------------------------------------------ */

bool
panvk_video_gpu_copy_range_valid(uint64_t src_range, uint64_t block_size,
                                 const char **out_why)
{
   if (out_why != NULL)
      *out_why = NULL;

   /* VkBufferCopy2 的 size 不能是 VK_WHOLE_SIZE（VUID-VkBufferCopy2-size-01988）。 */
   if (src_range == VK_WHOLE_SIZE) {
      if (out_why != NULL)
         *out_why = "whole-size";
      return false;
   }

   /* 公共层的作业槽码流块是这一帧的整个码流缓冲，超出的部分装不下。 */
   if (src_range > block_size) {
      if (out_why != NULL)
         *out_why = "block-size";
      return false;
   }

   return true;
}

/* ------------------------------------------------------------------ */
/* 内部块的 32 位地址与内存类型                                         */
/* ------------------------------------------------------------------ */

/* 满足 memoryTypeBits、HOST_VISIBLE 且 HOST_COHERENT 的类型里取第一个非 HOST_CACHED
 * 的（CPU 映射不缓存，CPU 与视频单元之间不需要缓存维护）。上游 PanVK 的类型表
 * 总有这样一个类型；本平台的类型表里它是唯一的主机可见类型。没有非缓存的一类时
 * 退回第一个 HOST_CACHED 的同类，只在类型表缺少不缓存的主机一致类型时用到。没有
 * 时回 -1。 */
static int
panvk_video_gpu_block_memory_type(struct panvk_device *device,
                                  uint32_t memory_type_bits)
{
   struct panvk_physical_device *physical_device =
      to_panvk_physical_device(device->vk.physical);
   int fallback = -1;

   for (uint32_t i = 0; i < physical_device->memory.type_count; i++) {
      if ((memory_type_bits & (1u << i)) == 0)
         continue;

      const VkMemoryPropertyFlags flags =
         physical_device->memory.types[i].propertyFlags;

      if ((flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) == 0 ||
          (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) == 0)
         continue;

      if ((flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) == 0)
         return (int)i;

      if (fallback < 0)
         fallback = (int)i;
   }

   return fallback;
}

/* ------------------------------------------------------------------ */
/* 内部块                                                              */
/* ------------------------------------------------------------------ */

int
panvk_video_gpu_block_create(struct panvk_device *device, uint64_t bytes,
                             struct panvk_video_gpu_block **out_block,
                             uint32_t *out_alloc, uint64_t *out_size,
                             uint64_t *out_va)
{
   struct panvk_video_gpu_block *block;
   VkMemoryRequirements requirements;
   VkResult result;
   int memory_type;

   if (out_block != NULL)
      *out_block = NULL;
   if (out_alloc != NULL)
      *out_alloc = 0;
   if (out_size != NULL)
      *out_size = 0;
   if (out_va != NULL)
      *out_va = 0;

   if (device == NULL || out_block == NULL || out_alloc == NULL ||
       out_size == NULL || out_va == NULL || bytes == 0) {
      if (panvk_video_gpu_first_reason(PANVK_VIDEO_GPU_REASON_BLOCK_PARAMS))
         mesa_loge("panvk: video: cannot create an internal block: device is %s, "
                   "out_block is %s, out_alloc is %s, out_size is %s, out_va is "
                   "%s, %" PRIu64 " bytes",
                   device == NULL ? "NULL" : "valid",
                   out_block == NULL ? "NULL" : "valid",
                   out_alloc == NULL ? "NULL" : "valid",
                   out_size == NULL ? "NULL" : "valid",
                   out_va == NULL ? "NULL" : "valid", bytes);
      return -1;
   }

   block = vk_zalloc(&device->vk.alloc, sizeof(*block), 8,
                     VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);
   if (block == NULL)
      return -1;

   const VkDevice vk_device = panvk_device_to_handle(device);
   const VkBufferCreateInfo buffer_info = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = bytes,
      .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };

   result = device->vk.dispatch_table.CreateBuffer(vk_device, &buffer_info,
                                                   NULL, &block->buffer);
   if (result != VK_SUCCESS) {
      if (panvk_video_gpu_first_reason(PANVK_VIDEO_GPU_REASON_BLOCK_BUFFER))
         mesa_loge("panvk: video: cannot create an internal block of %" PRIu64
                   " bytes (device %p): VkBuffer create failed (VkResult %d)",
                   bytes, (const void *)device, (int)result);
      goto err_free_block;
   }

   memset(&requirements, 0, sizeof(requirements));
   device->vk.dispatch_table.GetBufferMemoryRequirements(vk_device, block->buffer,
                                                         &requirements);

   memory_type = panvk_video_gpu_block_memory_type(device,
                                                   requirements.memoryTypeBits);
   if (memory_type < 0) {
      if (panvk_video_gpu_first_reason(PANVK_VIDEO_GPU_REASON_BLOCK_TYPE))
         mesa_loge("panvk: video: cannot create an internal block: no memory type "
                   "is HOST_VISIBLE and HOST_COHERENT for memory type bits 0x%08x "
                   "(%" PRIu64 " bytes, device %p)",
                   requirements.memoryTypeBits, bytes, (const void *)device);
      goto err_destroy_buffer;
   }

   const VkMemoryAllocateInfo alloc_info = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = requirements.size,
      .memoryTypeIndex = (uint32_t)memory_type,
   };

   result = device->vk.dispatch_table.AllocateMemory(vk_device, &alloc_info,
                                                     NULL, &block->memory);
   if (result != VK_SUCCESS) {
      if (panvk_video_gpu_first_reason(PANVK_VIDEO_GPU_REASON_BLOCK_MEMORY))
         mesa_loge("panvk: video: cannot create an internal block: allocating %"
                   PRIu64 " bytes from memory type %d failed (VkResult %d, device "
                   "%p)",
                   requirements.size, memory_type, (int)result,
                   (const void *)device);
      goto err_destroy_buffer;
   }

   const VkBindBufferMemoryInfo bind_info = {
      .sType = VK_STRUCTURE_TYPE_BIND_BUFFER_MEMORY_INFO,
      .buffer = block->buffer,
      .memory = block->memory,
      .memoryOffset = 0,
   };

   result = device->vk.dispatch_table.BindBufferMemory2(vk_device, 1,
                                                        &bind_info);
   if (result != VK_SUCCESS) {
      if (panvk_video_gpu_first_reason(PANVK_VIDEO_GPU_REASON_BLOCK_BIND))
         mesa_loge("panvk: video: cannot create an internal block: binding the "
                   "buffer to memory %" PRIu64 " failed (VkResult %d, %" PRIu64
                   " bytes, device %p)",
                   (uint64_t)block->memory, (int)result, requirements.size,
                   (const void *)device);
      goto err_free_memory;
   }

   result = device->vk.dispatch_table.MapMemory(vk_device, block->memory, 0,
                                                VK_WHOLE_SIZE, 0, &block->cpu);
   if (result != VK_SUCCESS || block->cpu == NULL) {
      if (panvk_video_gpu_first_reason(PANVK_VIDEO_GPU_REASON_BLOCK_MAP))
         mesa_loge("panvk: video: cannot create an internal block: mapping %"
                   PRIu64 " bytes of memory %" PRIu64 " failed (VkResult %d, "
                   "device %p)",
                   requirements.size, (uint64_t)block->memory, (int)result,
                   (const void *)device);
      block->cpu = NULL;
      goto err_free_memory;
   }
   block->mapped = true;

   /* 32 位视频地址：整个 BO 在一次映射里由 VidMm 在 4 GiB 以下自选起点。 */
   block->va = panvk_video_memory_map32(
      device, panvk_device_memory_from_handle(block->memory), 0);
   if (block->va == 0) {
      if (panvk_video_gpu_first_reason(PANVK_VIDEO_GPU_REASON_BLOCK_VA))
         mesa_loge("panvk: video: cannot create an internal block: memory %" PRIu64
                   " (%" PRIu64 " bytes) got no 32-bit video address (device %p)",
                   (uint64_t)block->memory, requirements.size,
                   (const void *)device);
      goto err_unmap;
   }

   block->size = requirements.size;

   {
      const struct panvk_device_memory *mem =
         panvk_device_memory_from_handle(block->memory);

      block->alloc = mem->bo != NULL ? mem->bo->handle : 0;
   }

   *out_block = block;
   *out_alloc = block->alloc;
   *out_size = block->size;
   *out_va = block->va;

   return 0;

err_unmap:
   device->vk.dispatch_table.UnmapMemory(vk_device, block->memory);
   block->cpu = NULL;
   block->mapped = false;
err_free_memory:
   device->vk.dispatch_table.FreeMemory(vk_device, block->memory, NULL);
   block->memory = VK_NULL_HANDLE;
err_destroy_buffer:
   device->vk.dispatch_table.DestroyBuffer(vk_device, block->buffer, NULL);
   block->buffer = VK_NULL_HANDLE;
err_free_block:
   vk_free(&device->vk.alloc, block);
   return -1;
}

void
panvk_video_gpu_block_destroy(struct panvk_device *device,
                              struct panvk_video_gpu_block **io_block,
                              bool keep_va)
{
   struct panvk_video_gpu_block *block;

   if (io_block == NULL || *io_block == NULL)
      return;

   block = *io_block;
   *io_block = NULL;

   if (device == NULL) {
      /* 内存对象都在视频对象之前释放（应用先释放内存再拆设备），正常路径不会走到
       * 这里。走到时没有设备可分派，整块留着并写一行原因。 */
      if (panvk_video_gpu_first_reason(
             PANVK_VIDEO_GPU_REASON_KEEP_BLOCK_NO_DEVICE))
         mesa_loge("panvk: video: internal block %p (%" PRIu64
                   " bytes, 32-bit address 0x%" PRIx64
                   ") is kept: the device is NULL",
                   (const void *)block, block->size, block->va);
      return;
   }

   if (keep_va) {
      /* 32 位地址可能还有在途作业在访问（设备已丢失时无法确认作业结束）。整块
       * 留着：解映射会把这段地址分给别的映射。代价是这段地址不再复用。 */
      if (panvk_video_gpu_first_reason(PANVK_VIDEO_GPU_REASON_KEEP_BLOCK))
         mesa_loge("panvk: video: internal block %p (%" PRIu64
                   " bytes, 32-bit address 0x%" PRIx64
                   ") is kept: the last job on it was not confirmed complete",
                   (const void *)block, block->size, block->va);
      return;
   }

   const VkDevice vk_device = panvk_device_to_handle(device);

   if (block->mapped) {
      device->vk.dispatch_table.UnmapMemory(vk_device, block->memory);
      block->mapped = false;
   }

   if (block->buffer != VK_NULL_HANDLE)
      device->vk.dispatch_table.DestroyBuffer(vk_device, block->buffer, NULL);

   /* 放内存对象：panvk_FreeMemory 在释放 BO 之前解开 32 位映射。 */
   if (block->memory != VK_NULL_HANDLE)
      device->vk.dispatch_table.FreeMemory(vk_device, block->memory, NULL);

   vk_free(&device->vk.alloc, block);
}

void *
panvk_video_gpu_block_cpu(const struct panvk_video_gpu_block *block)
{
   return block != NULL ? block->cpu : NULL;
}

uint64_t
panvk_video_gpu_block_size(const struct panvk_video_gpu_block *block)
{
   return block != NULL ? block->size : 0;
}

/* ------------------------------------------------------------------ */
/* 内部 GPU 队列                                                        */
/* ------------------------------------------------------------------ */

/* 内部队列的完成时间线：一条时间线信号量，初值 0。 */
static VkResult
panvk_video_gpu_timeline_create(struct panvk_device *device,
                                VkSemaphore *out_semaphore)
{
   const VkSemaphoreTypeCreateInfo type_info = {
      .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
      .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
      .initialValue = 0,
   };
   const VkSemaphoreCreateInfo semaphore_info = {
      .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
      .pNext = &type_info,
   };

   return device->vk.dispatch_table.CreateSemaphore(
      panvk_device_to_handle(device), &semaphore_info, NULL, out_semaphore);
}

/* 建一条内部 GPU 队列（节点 0、媒介优先级）：按架构建出，成功后立刻从设备队列链表
 * 摘下。失败回 NULL 并写一行原因；队列对象由运行时自己收尾。 */
static struct vk_queue *
panvk_video_gpu_queue_create(struct panvk_device *device, unsigned arch,
                             uint32_t *out_queue_create_result)
{
   /* 媒介优先级照 D3D12 内部队列：视频作业不与 3D 争高优先级。pQueuePriorities 只
    * 用于 Vulkan 的队列优先级，取值不参与调度。 */
   static const float queue_priority = 1.0f;
   const VkDeviceQueueGlobalPriorityCreateInfoKHR priority_info = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_KHR,
      .globalPriority = VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR,
   };
   const VkDeviceQueueCreateInfo queue_info = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .pNext = &priority_info,
      .queueFamilyIndex = PANVK_QUEUE_FAMILY_GPU,
      .queueCount = 1,
      .pQueuePriorities = &queue_priority,
   };
   struct vk_queue *vk_queue = NULL;
   VkResult result = VK_SUCCESS;

   panvk_arch_dispatch_ret(arch, create_gpu_queue, result, device, &queue_info,
                           0, &vk_queue);
   *out_queue_create_result = (uint32_t)result;

   if (result != VK_SUCCESS || vk_queue == NULL)
      return NULL;

   /* 从运行时的设备队列链表摘下：应用线程的 vkDeviceWaitIdle 遍历这张表，碰到时会
    * 向它提交一个空批，与本队列工作线程的提交并发。摘下线之后只有工作线程用它。 */
   list_delinit(&vk_queue->link);

   return vk_queue;
}

/* 建内部队列中途失败时按相反次序收回已经建好的部分。调用方持有
 * panvk_video_gpu_list_lock（建队列的整段都在锁内），这里不再取它。 */
static void
panvk_video_gpu_create_fail(struct panvk_device *device,
                            struct panvk_video_gpu *gpu)
{
   const VkDevice vk_device = panvk_device_to_handle(device);

   if (gpu->cmd.pool_created) {
      device->vk.dispatch_table.DestroyCommandPool(vk_device, gpu->cmd.pool,
                                                   NULL);
      gpu->cmd.pool_created = false;
   }

   if (gpu->vk_queue != NULL) {
      /* vk_queue_finish 要求队列在设备队列链表上：先挂回，再按架构拆。 */
      list_addtail(&gpu->vk_queue->link, &device->vk.queues);
      panvk_arch_dispatch(gpu->arch, destroy_gpu_queue, gpu->vk_queue);
      gpu->vk_queue = NULL;
   }

   if (gpu->timeline.created) {
      device->vk.dispatch_table.DestroySemaphore(vk_device,
                                                 gpu->timeline.semaphore, NULL);
      gpu->timeline.created = false;
   }

   vk_free(&device->vk.alloc, gpu);
}

struct panvk_video_gpu *
panvk_video_gpu_get(struct panvk_video_queue *queue)
{
   if (queue == NULL)
      return NULL;

   /* 工作线程一侧的入口只许在工作线程上、一段任务里调：别的线程调用会让工作线程
    * 与提交线程同时用一个内部队列。 */
   if (!queue->worker.thread_created ||
       !thrd_equal(thrd_current(), queue->worker.thread)) {
      if (panvk_video_gpu_first_reason(PANVK_VIDEO_GPU_REASON_NOT_WORKER))
         mesa_loge("panvk: video queue %p: cannot get the internal GPU queue: this "
                   "entry runs on the worker thread only", (const void *)queue);
      return NULL;
   }

   struct panvk_device *device = queue->video->device;

   if (vk_device_is_lost_no_report(&device->vk) ||
       panvk_video_gpu_device_removed(device)) {
      if (panvk_video_gpu_first_reason(PANVK_VIDEO_GPU_REASON_DEVICE_LOST))
         mesa_loge("panvk: video queue %p: cannot get the internal GPU queue: the "
                   "device is lost (kmod device %p)",
                   (const void *)queue, (const void *)device->kmod.dev);
      return NULL;
   }

   simple_mtx_lock(&panvk_video_gpu_list_lock);

   list_for_each_entry(struct panvk_video_gpu, found, &panvk_video_gpu_list,
                       link) {
      if (found->queue == queue) {
         simple_mtx_unlock(&panvk_video_gpu_list_lock);
         return found;
      }
   }

   struct panvk_video_gpu *gpu =
      vk_zalloc(&device->vk.alloc, sizeof(*gpu), 8,
                VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);

   if (gpu == NULL) {
      simple_mtx_unlock(&panvk_video_gpu_list_lock);
      return NULL;
   }

   gpu->device = device;
   gpu->queue = queue;
   gpu->arch = pan_arch(device->kmod.dev->props.gpu_id);
   list_inithead(&gpu->link);

   uint32_t queue_create_result = 0;

   gpu->vk_queue =
      panvk_video_gpu_queue_create(device, gpu->arch, &queue_create_result);
   if (gpu->vk_queue == NULL) {
      if (panvk_video_gpu_first_reason(PANVK_VIDEO_GPU_REASON_QUEUE_CREATE))
         mesa_loge("panvk: video queue %p: creating the internal GPU queue (arch "
                   "v%u, node 0, MEDIUM priority) failed (VkResult %d), no object "
                   "was kept",
                   (const void *)queue, gpu->arch, (int)queue_create_result);
      vk_free(&device->vk.alloc, gpu);
      simple_mtx_unlock(&panvk_video_gpu_list_lock);
      return NULL;
   }

   VkResult result =
      panvk_video_gpu_timeline_create(device, &gpu->timeline.semaphore);

   if (result != VK_SUCCESS) {
      if (panvk_video_gpu_first_reason(PANVK_VIDEO_GPU_REASON_TIMELINE_CREATE))
         mesa_loge("panvk: video queue %p: creating the internal completion "
                   "timeline failed (VkResult %d), tearing down the internal GPU "
                   "queue %p",
                   (const void *)queue, (int)result,
                   (const void *)gpu->vk_queue);
      panvk_video_gpu_create_fail(device, gpu);
      simple_mtx_unlock(&panvk_video_gpu_list_lock);
      return NULL;
   }

   gpu->timeline.created = true;

   const VkCommandPoolCreateInfo pool_info = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
      .queueFamilyIndex = PANVK_QUEUE_FAMILY_GPU,
   };

   result = device->vk.dispatch_table.CreateCommandPool(
      panvk_device_to_handle(device), &pool_info, NULL, &gpu->cmd.pool);

   if (result != VK_SUCCESS) {
      if (panvk_video_gpu_first_reason(PANVK_VIDEO_GPU_REASON_POOL_CREATE))
         mesa_loge("panvk: video queue %p: creating the internal command pool "
                   "(family %u) failed (VkResult %d), tearing down the internal "
                   "GPU queue %p and its timeline",
                   (const void *)queue, (uint32_t)PANVK_QUEUE_FAMILY_GPU,
                   (int)result, (const void *)gpu->vk_queue);
      panvk_video_gpu_create_fail(device, gpu);
      simple_mtx_unlock(&panvk_video_gpu_list_lock);
      return NULL;
   }

   gpu->cmd.pool_created = true;

   const VkCommandBufferAllocateInfo alloc_info = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = gpu->cmd.pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };

   result = device->vk.dispatch_table.AllocateCommandBuffers(
      panvk_device_to_handle(device), &alloc_info, &gpu->cmd.cmdbuf);

   if (result != VK_SUCCESS) {
      if (panvk_video_gpu_first_reason(PANVK_VIDEO_GPU_REASON_CMDBUF_ALLOC))
         mesa_loge("panvk: video queue %p: allocating the internal command buffer "
                   "failed (VkResult %d), tearing down the internal GPU queue %p, "
                   "its timeline and command pool",
                   (const void *)queue, (int)result,
                   (const void *)gpu->vk_queue);
      panvk_video_gpu_create_fail(device, gpu);
      simple_mtx_unlock(&panvk_video_gpu_list_lock);
      return NULL;
   }

   gpu->cmd.state = PANVK_VIDEO_GPU_CMDBUF_UNUSED;

   list_addtail(&gpu->link, &panvk_video_gpu_list);

   simple_mtx_unlock(&panvk_video_gpu_list_lock);

   return gpu;
}

void
panvk_video_gpu_destroy(struct panvk_video_queue *queue)
{
   if (queue == NULL)
      return;

   struct panvk_video_gpu *gpu = NULL;

   simple_mtx_lock(&panvk_video_gpu_list_lock);

   list_for_each_entry(struct panvk_video_gpu, iter, &panvk_video_gpu_list,
                       link) {
      if (iter->queue == queue) {
         gpu = iter;
         list_del(&gpu->link);
         break;
      }
   }

   simple_mtx_unlock(&panvk_video_gpu_list_lock);

   if (gpu == NULL)
      return;

   struct panvk_device *device = gpu->device;
   const VkDevice vk_device = panvk_device_to_handle(device);

   /* 命令池：等完成超时过的一律留着（GPU 可能仍在访问它）。除此之外拆掉命令池
    * （它连同命令缓冲一起收回）。 */
   if (gpu->cmd.pool_created) {
      if (panvk_video_gpu_cmdbuf_is_in_flight(gpu)) {
         if (panvk_video_gpu_first_reason(PANVK_VIDEO_GPU_REASON_KEEP_POOL))
            mesa_loge("panvk: video queue %p: the internal command pool %" PRIu64
                      " is kept: the last internal job (completion point %" PRIu64
                      ") was not confirmed complete",
                      (const void *)queue, (uint64_t)gpu->cmd.pool,
                      gpu->timeline.point);
      } else {
         device->vk.dispatch_table.DestroyCommandPool(vk_device, gpu->cmd.pool,
                                                      NULL);
      }
      gpu->cmd.pool_created = false;
   }

   if (gpu->vk_queue != NULL) {
      simple_mtx_lock(&panvk_video_gpu_list_lock);
      list_addtail(&gpu->vk_queue->link, &device->vk.queues);
      panvk_arch_dispatch(gpu->arch, destroy_gpu_queue, gpu->vk_queue);
      simple_mtx_unlock(&panvk_video_gpu_list_lock);
      gpu->vk_queue = NULL;
   }

   if (gpu->timeline.created) {
      device->vk.dispatch_table.DestroySemaphore(vk_device,
                                                 gpu->timeline.semaphore, NULL);
      gpu->timeline.created = false;
   }

   vk_free(&device->vk.alloc, gpu);
}

/* ------------------------------------------------------------------ */
/* 录制、提交与等待                                                     */
/* ------------------------------------------------------------------ */

VkResult
panvk_video_gpu_begin(struct panvk_video_gpu *gpu, VkCommandBuffer *out_cmdbuf)
{
   if (out_cmdbuf != NULL)
      *out_cmdbuf = VK_NULL_HANDLE;

   if (gpu == NULL || out_cmdbuf == NULL)
      return VK_ERROR_INITIALIZATION_FAILED;

   struct panvk_device *device = gpu->device;

   if (vk_device_is_lost_no_report(&device->vk)) {
      if (panvk_video_gpu_first_reason(PANVK_VIDEO_GPU_REASON_DEVICE_LOST))
         mesa_loge("panvk: video queue %p: cannot begin recording the internal "
                   "command buffer: the device is lost",
                   (const void *)gpu->queue);
      return VK_ERROR_DEVICE_LOST;
   }

   bool open = false;

   if (panvk_video_gpu_cmdbuf_take(gpu, &open) != 0) {
      /* 上一次等完成超时或失败：GPU 可能仍在访问这张命令缓冲，不再取用。 */
      if (panvk_video_gpu_first_reason(PANVK_VIDEO_GPU_REASON_TAKE_IN_FLIGHT))
         mesa_loge("panvk: video queue %p: cannot begin recording the internal "
                   "command buffer %" PRIu64
                   ": the last submission (completion point %" PRIu64
                   ") was not confirmed complete",
                   (const void *)gpu->queue, (uint64_t)gpu->cmd.cmdbuf,
                   gpu->timeline.point);
      return VK_ERROR_DEVICE_LOST;
   }

   VkResult result;

   /* 上一次取用没有交出（任务中途返回）：替它结束录制，再复位。记录的内容作废。 */
   if (open) {
      if (panvk_video_gpu_first_reason(PANVK_VIDEO_GPU_REASON_OPEN_AT_TAKE))
         mesa_loge("panvk: video queue %p: the internal command buffer %" PRIu64
                   " was still recording when the task returned; ending it and "
                   "discarding its content",
                   (const void *)gpu->queue, (uint64_t)gpu->cmd.cmdbuf);

      result = device->vk.dispatch_table.EndCommandBuffer(gpu->cmd.cmdbuf);
      if (result != VK_SUCCESS) {
         if (panvk_video_gpu_first_reason(PANVK_VIDEO_GPU_REASON_END_OPEN))
            mesa_loge("panvk: video queue %p: ending the still-recording internal "
                      "command buffer %" PRIu64 " failed (VkResult %d)",
                      (const void *)gpu->queue, (uint64_t)gpu->cmd.cmdbuf,
                      (int)result);
         /* 已结束或本来可以复位；继续走复位与重新开始，失败在下面那一步报。 */
      }
   }

   result = device->vk.dispatch_table.ResetCommandBuffer(gpu->cmd.cmdbuf, 0);
   if (result != VK_SUCCESS) {
      if (panvk_video_gpu_first_reason(PANVK_VIDEO_GPU_REASON_RESET))
         mesa_loge("panvk: video queue %p: resetting the internal command buffer %"
                   PRIu64 " failed (VkResult %d)",
                   (const void *)gpu->queue, (uint64_t)gpu->cmd.cmdbuf,
                   (int)result);
      /* 复位失败时命令缓冲停在已结束或录制中的状态，不再当作打开 */
      panvk_video_gpu_cmdbuf_handover(gpu);
      return result;
   }

   const VkCommandBufferBeginInfo begin_info = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   };

   result = device->vk.dispatch_table.BeginCommandBuffer(gpu->cmd.cmdbuf,
                                                        &begin_info);
   if (result != VK_SUCCESS) {
      if (panvk_video_gpu_first_reason(PANVK_VIDEO_GPU_REASON_BEGIN))
         mesa_loge("panvk: video queue %p: beginning the internal command buffer %"
                   PRIu64 " failed (VkResult %d)",
                   (const void *)gpu->queue, (uint64_t)gpu->cmd.cmdbuf,
                   (int)result);
      /* 命令缓冲没有开始录制：交回，下一次取用先结束（幂等）再复位。 */
      panvk_video_gpu_cmdbuf_handover(gpu);
      return result;
   }

   *out_cmdbuf = gpu->cmd.cmdbuf;

   return VK_SUCCESS;
}

VkResult
panvk_video_gpu_record_bitstream_copy(struct panvk_video_gpu *gpu,
                                      VkBuffer src_buffer, uint64_t src_offset,
                                      uint64_t src_range,
                                      struct panvk_video_gpu_block *dst)
{
   if (gpu == NULL || src_buffer == VK_NULL_HANDLE || dst == NULL ||
       dst->buffer == VK_NULL_HANDLE) {
      if (panvk_video_gpu_first_reason(PANVK_VIDEO_GPU_REASON_COPY_INPUT))
         mesa_loge("panvk: video queue %p: cannot record the bitstream copy: the "
                   "internal GPU queue is %s, source buffer is 0x%" PRIx64
                   ", destination block is %s (buffer 0x%" PRIx64 ")",
                   gpu != NULL ? (const void *)gpu->queue : NULL,
                   gpu == NULL ? "NULL" : "valid", (uint64_t)src_buffer,
                   dst == NULL ? "NULL" : "valid",
                   dst != NULL ? (uint64_t)dst->buffer : 0);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (src_range == 0)
      return VK_SUCCESS;

   const char *why = NULL;

   if (!panvk_video_gpu_copy_range_valid(src_range, dst->size, &why)) {
      if (why != NULL && strcmp(why, "whole-size") == 0) {
         if (panvk_video_gpu_first_reason(PANVK_VIDEO_GPU_REASON_COPY_WHOLE_SIZE))
            mesa_loge("panvk: video queue %p: cannot record the bitstream copy: "
                      "source buffer 0x%" PRIx64 " range is VK_WHOLE_SIZE, the "
                      "size must be explicit (destination block %" PRIu64
                      " bytes)",
                      (const void *)gpu->queue, (uint64_t)src_buffer, dst->size);
      } else {
         if (panvk_video_gpu_first_reason(PANVK_VIDEO_GPU_REASON_COPY_RANGE))
            mesa_loge("panvk: video queue %p: the %" PRIu64
                      " bytes at offset %" PRIu64 " of source buffer 0x%" PRIx64
                      " exceed the destination block of %" PRIu64
                      " bytes; not copied",
                      (const void *)gpu->queue, src_range, src_offset,
                      (uint64_t)src_buffer, dst->size);
      }
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (gpu->cmd.state != PANVK_VIDEO_GPU_CMDBUF_RECORDING) {
      if (panvk_video_gpu_first_reason(
             PANVK_VIDEO_GPU_REASON_NOT_RECORDING_COPY))
         mesa_loge("panvk: video queue %p: cannot record the bitstream copy of %"
                   PRIu64 " bytes: the internal command buffer is not recording",
                   (const void *)gpu->queue, src_range);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   const VkBufferCopy2 copy = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_COPY_2,
      .srcOffset = src_offset,
      .dstOffset = 0,
      .size = src_range,
   };
   const VkCopyBufferInfo2 copy_info = {
      .sType = VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2,
      .srcBuffer = src_buffer,
      .dstBuffer = dst->buffer,
      .regionCount = 1,
      .pRegions = &copy,
   };

   gpu->device->vk.dispatch_table.CmdCopyBuffer2(gpu->cmd.cmdbuf, &copy_info);

   return VK_SUCCESS;
}

VkResult
panvk_video_gpu_end_and_wait(struct panvk_video_gpu *gpu)
{
   if (gpu == NULL)
      return VK_ERROR_INITIALIZATION_FAILED;

   struct panvk_device *device = gpu->device;
   const VkDevice vk_device = panvk_device_to_handle(device);

   if (gpu->cmd.state != PANVK_VIDEO_GPU_CMDBUF_RECORDING) {
      if (panvk_video_gpu_first_reason(
             PANVK_VIDEO_GPU_REASON_NOT_RECORDING_END))
         mesa_loge("panvk: video queue %p: cannot end the internal command buffer: "
                   "it is not recording",
                   (const void *)gpu->queue);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 关闭之前的全局屏障：源 ALL_COMMANDS|MEMORY_WRITE，目的 ALL_COMMANDS|HOST 与
    * MEMORY_READ|MEMORY_WRITE|HOST_READ（与 D3D12 的视频命令列表同一组掩码）。目的
    * 含主机读，PanVK 在提交末尾清 Mali 的 L2，写入在 CPU 等到完成之后对 CPU 与视频
    * 单元可 */
   const VkMemoryBarrier2 barrier = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
      .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
      .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
      .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT |
                      VK_PIPELINE_STAGE_2_HOST_BIT,
      .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT |
                       VK_ACCESS_2_MEMORY_WRITE_BIT |
                       VK_ACCESS_2_HOST_READ_BIT,
   };
   const VkDependencyInfo dependency_info = {
      .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
      .memoryBarrierCount = 1,
      .pMemoryBarriers = &barrier,
   };

   device->vk.dispatch_table.CmdPipelineBarrier2(gpu->cmd.cmdbuf,
                                                 &dependency_info);

   VkResult result =
      device->vk.dispatch_table.EndCommandBuffer(gpu->cmd.cmdbuf);

   if (result != VK_SUCCESS) {
      if (panvk_video_gpu_first_reason(PANVK_VIDEO_GPU_REASON_END))
         mesa_loge("panvk: video queue %p: ending the internal command buffer %"
                   PRIu64 " failed (VkResult %d), the submission is not made",
                   (const void *)gpu->queue, (uint64_t)gpu->cmd.cmdbuf,
                   (int)result);
      panvk_video_gpu_cmdbuf_handover(gpu);
      return result;
   }

   /* 内部时间线的下一个点。只有工作线程取它。 */
   const uint64_t point = gpu->timeline.point + 1;

   const VkSemaphoreSubmitInfo signal_info = {
      .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
      .semaphore = gpu->timeline.semaphore,
      .value = point,
      .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
   };
   const VkCommandBufferSubmitInfo cmdbuf_info = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
      .commandBuffer = gpu->cmd.cmdbuf,
   };
   const VkSubmitInfo2 submit_info = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
      .commandBufferInfoCount = 1,
      .pCommandBufferInfos = &cmdbuf_info,
      .signalSemaphoreInfoCount = 1,
      .pSignalSemaphoreInfos = &signal_info,
   };

   result = device->vk.dispatch_table.QueueSubmit2(
      vk_queue_to_handle(gpu->vk_queue), 1, &submit_info, VK_NULL_HANDLE);

   if (result != VK_SUCCESS) {
      if (panvk_video_gpu_first_reason(PANVK_VIDEO_GPU_REASON_SUBMIT))
         mesa_loge("panvk: video queue %p: submitting the internal command buffer %"
                   PRIu64 " (completion point %" PRIu64
                   ") failed (VkResult %d); the command buffer is not submitted and "
                   "stays reusable",
                   (const void *)gpu->queue, (uint64_t)gpu->cmd.cmdbuf, point,
                   (int)result);
      panvk_video_gpu_cmdbuf_handover(gpu);

      if (result != VK_ERROR_OUT_OF_HOST_MEMORY &&
          result != VK_ERROR_OUT_OF_DEVICE_MEMORY)
         vk_device_set_lost(&device->vk,
                            "video queue %p: submitting to the internal GPU queue "
                            "failed (%d)",
                            (const void *)gpu->queue, (int)result);

      return result;
   }

   gpu->timeline.point = point;

   const VkSemaphoreWaitInfo wait_info = {
      .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
      .semaphoreCount = 1,
      .pSemaphores = &gpu->timeline.semaphore,
      .pValues = &point,
   };

   result = device->vk.dispatch_table.WaitSemaphores(
      vk_device, &wait_info, PANVK_VIDEO_GPU_WAIT_TIMEOUT_NS);

   if (result != VK_SUCCESS) {
      /* 超时或等待失败：不能确认内部作业已结束，可能仍在 GPU 上。记"在途"，此后
       * 不再取用这张命令缓冲，拆除时也不拆命令池。 */
      if (panvk_video_gpu_first_reason(PANVK_VIDEO_GPU_REASON_WAIT))
         mesa_loge("panvk: video queue %p: waiting for the internal completion "
                   "point %" PRIu64 " failed (VkResult %d, limit %" PRIu64
                   " ns); the internal command buffer %" PRIu64
                   " stays in flight",
                   (const void *)gpu->queue, point, (int)result,
                   (uint64_t)PANVK_VIDEO_GPU_WAIT_TIMEOUT_NS,
                   (uint64_t)gpu->cmd.cmdbuf);

      panvk_video_gpu_cmdbuf_in_flight(gpu);
      vk_device_set_lost(&device->vk,
                         "video queue %p: the internal completion point %" PRIu64
                         " was not reached (%d)",
                         (const void *)gpu->queue, point, (int)result);

      return VK_ERROR_DEVICE_LOST;
   }

   panvk_video_gpu_cmdbuf_handover(gpu);

   return VK_SUCCESS;
}
