/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-DEC、VID-VKV-ENC

/*
 * panvk_video_layer.c --
 *     Vulkan 设备分派表最前面的视频入口层。
 *
 *     设备建了视频队列时（pQueueCreateInfos 里有解码族或编码族），本层把设备分派表
 *     里视频命令缓冲可能调到的入口换成 panvk_video_*：命令缓冲的 ops 指向视频的一份
 *     时按视频命令缓冲记录（panvk_video_cmd.c 与 panvk_video_enc_cmd.c），否则原样
 *     转到下一层。3D 命令缓冲的行为与起点相同（只多一次转发），没有视频族的设备不
 *     装层，因此普通程序没有额外开销。
 *
 *     应用给的是族号，族号与种类分开：族号先经
 *     panvk_queue_family_kind 换成种类再判，解码不报而编码报时族 1 是编码族，只按
 *     族号比较会把编码队列当解码队列。
 *
 *     下一层的表在装层时存一份，按设备查。原因：分派表里的入口按架构不同（JM 与
 *     CSF 各有录制实现），本文件是所有架构共用的一份 TU，取不到某个架构的表。
 *     查表用一把简单的互斥量：装层与拆层只在 vkCreateDevice / vkDestroyDevice 上
 *     发生，转发则可能来自多个录制线程。
 *
 *     只装 PanVK 已有实现、且视频命令缓冲可能调到的入口。1.0 版的
 *     vkCmdPipelineBarrier / vkCmdSetEvent / vkCmdResetEvent / vkCmdWaitEvents /
 *     vkCmdWriteTimestamp 经运行时的公共实现转到 2 版，因此只装 2 版；查询的
 *     vkCmdBeginQuery / vkCmdEndQuery 经运行时的公共实现转到 Indexed 版，两对都装
 *     （25 个允许命令里两种写法都在）。标签类入口走运行时（只动 vk_command_buffer
 *     的 labels），本层不装。时间戳在视频命令缓冲上写一行、不记录（族的时间戳位数
 *     是 0）。四条视频命令直接是 panvk_ 前缀的入口。
 *
 *     vkCmdExecuteCommands 不在视频队列族的允许命令之列，但规范没有禁止录制它，
 *     CTS 的 video.synchronization2.*.basic.event.multi_secondary_command_buffer_
 *     device_only 就在视频队列上录两个二级（一个 set、一个 wait），再由主的执行。
 *     本层因此把它也装进来：主是视频命令缓冲时按记录展开（panvk_video_cmd.c 的
 *     panvk_video_cmd_execute_commands），不是时原样转到下一层。不装的话它落到
 *     3D 的一侧，那里按 panvk_cmd_buffer 读视频命令缓冲，读到的字段其实是记录链表
 *     与码率期望值，当场崩。
 */

#include <stdbool.h>
#include <stdint.h>

#include "util/macros.h"
#include "util/simple_mtx.h"

#include "vk_alloc.h"
#include "vk_command_buffer.h"
#include "vk_device.h"
#include "vk_log.h"

#include "panvk_device.h"
#include "panvk_entrypoints.h"

#include "panvk_video_cmd.h"

#define PANVK_VIDEO_LAYER_MAX_DEVICES 32

/* 装了层的设备与它装层之前的表 */
static struct {
   simple_mtx_t lock;
   uint32_t count;
   struct {
      struct vk_device *device;
      struct vk_device_dispatch_table *next;
   } entries[PANVK_VIDEO_LAYER_MAX_DEVICES];
} layer = {
   .lock = SIMPLE_MTX_INITIALIZER,
};

/* 下一层的表。装过层的设备都在表里；任何走到入口层的命令缓冲都来自这类设备，
 * 因此查不到是内部错误（release 档按"不转发"处理，不崩）。 */
static const struct vk_device_dispatch_table *
panvk_video_layer_next(struct vk_device *device)
{
   const struct vk_device_dispatch_table *next = NULL;

   simple_mtx_lock(&layer.lock);
   for (uint32_t i = 0; i < layer.count; i++) {
      if (layer.entries[i].device == device) {
         next = layer.entries[i].next;
         break;
      }
   }
   simple_mtx_unlock(&layer.lock);

   return next;
}

VkResult
panvk_video_layer_install(struct vk_device *device,
                          const VkDeviceCreateInfo *pCreateInfo)
{
   const struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(device->physical);
   bool has_video_queue = false;

   /* 族号先换成种类再判：解码与编码两个视频族都要装层（设备没有族表时族号即
    * 种类，主机单测照族号给）。 */
   for (uint32_t i = 0; i < pCreateInfo->queueCreateInfoCount; i++) {
      const enum panvk_queue_family kind = panvk_queue_family_kind(
         phys_dev, pCreateInfo->pQueueCreateInfos[i].queueFamilyIndex);

      if (kind == PANVK_QUEUE_FAMILY_VIDEO_DECODE ||
          kind == PANVK_QUEUE_FAMILY_VIDEO_ENCODE)
         has_video_queue = true;
   }

   /* 没有视频族的设备不装层：分派表与起点逐项相同 */
   if (!has_video_queue)
      return VK_SUCCESS;

   struct vk_device_dispatch_table *next = vk_alloc(
      &device->alloc, sizeof(*next), 8, VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);

   if (next == NULL)
      return vk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);

   *next = device->dispatch_table;

   simple_mtx_lock(&layer.lock);
   if (layer.count == PANVK_VIDEO_LAYER_MAX_DEVICES) {
      simple_mtx_unlock(&layer.lock);
      vk_free(&device->alloc, next);
      return vk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);
   }
   layer.entries[layer.count].device = device;
   layer.entries[layer.count].next = next;
   layer.count++;
   simple_mtx_unlock(&layer.lock);

   device->dispatch_table.BeginCommandBuffer =
      panvk_video_BeginCommandBuffer;
   device->dispatch_table.EndCommandBuffer =
      panvk_video_EndCommandBuffer;
   device->dispatch_table.CmdPipelineBarrier2 =
      panvk_video_CmdPipelineBarrier2;
   device->dispatch_table.CmdSetEvent2 = panvk_video_CmdSetEvent2;
   device->dispatch_table.CmdResetEvent2 = panvk_video_CmdResetEvent2;
   device->dispatch_table.CmdWaitEvents2 = panvk_video_CmdWaitEvents2;
   device->dispatch_table.CmdExecuteCommands = panvk_video_CmdExecuteCommands;
   device->dispatch_table.CmdResetQueryPool = panvk_video_CmdResetQueryPool;
   device->dispatch_table.CmdBeginQuery = panvk_video_CmdBeginQuery;
   device->dispatch_table.CmdEndQuery = panvk_video_CmdEndQuery;
   device->dispatch_table.CmdBeginQueryIndexedEXT =
      panvk_video_CmdBeginQueryIndexedEXT;
   device->dispatch_table.CmdEndQueryIndexedEXT =
      panvk_video_CmdEndQueryIndexedEXT;
   device->dispatch_table.CmdWriteTimestamp2 = panvk_video_CmdWriteTimestamp2;
   device->dispatch_table.CmdBeginVideoCodingKHR =
      panvk_video_CmdBeginVideoCodingKHR;
   device->dispatch_table.CmdControlVideoCodingKHR =
      panvk_video_CmdControlVideoCodingKHR;
   device->dispatch_table.CmdEndVideoCodingKHR =
      panvk_video_CmdEndVideoCodingKHR;
   device->dispatch_table.CmdDecodeVideoKHR = panvk_video_CmdDecodeVideoKHR;
   device->dispatch_table.CmdEncodeVideoKHR = panvk_video_CmdEncodeVideoKHR;

   return VK_SUCCESS;
}

void
panvk_video_layer_uninstall(struct vk_device *device)
{
   simple_mtx_lock(&layer.lock);

   uint32_t i;
   for (i = 0; i < layer.count; i++) {
      if (layer.entries[i].device == device)
         break;
   }

   if (i == layer.count) {
      simple_mtx_unlock(&layer.lock);
      return;
   }

   struct vk_device_dispatch_table *next = layer.entries[i].next;

   layer.entries[i] = layer.entries[layer.count - 1];
   layer.count--;

   simple_mtx_unlock(&layer.lock);

   /* 恢复被换掉的入口，再放掉存下的表 */
   device->dispatch_table.BeginCommandBuffer = next->BeginCommandBuffer;
   device->dispatch_table.EndCommandBuffer = next->EndCommandBuffer;
   device->dispatch_table.CmdPipelineBarrier2 = next->CmdPipelineBarrier2;
   device->dispatch_table.CmdSetEvent2 = next->CmdSetEvent2;
   device->dispatch_table.CmdResetEvent2 = next->CmdResetEvent2;
   device->dispatch_table.CmdWaitEvents2 = next->CmdWaitEvents2;
   device->dispatch_table.CmdExecuteCommands = next->CmdExecuteCommands;
   device->dispatch_table.CmdResetQueryPool = next->CmdResetQueryPool;
   device->dispatch_table.CmdBeginQuery = next->CmdBeginQuery;
   device->dispatch_table.CmdEndQuery = next->CmdEndQuery;
   device->dispatch_table.CmdBeginQueryIndexedEXT =
      next->CmdBeginQueryIndexedEXT;
   device->dispatch_table.CmdEndQueryIndexedEXT = next->CmdEndQueryIndexedEXT;
   device->dispatch_table.CmdWriteTimestamp2 = next->CmdWriteTimestamp2;
   device->dispatch_table.CmdBeginVideoCodingKHR =
      next->CmdBeginVideoCodingKHR;
   device->dispatch_table.CmdControlVideoCodingKHR =
      next->CmdControlVideoCodingKHR;
   device->dispatch_table.CmdEndVideoCodingKHR = next->CmdEndVideoCodingKHR;
   device->dispatch_table.CmdDecodeVideoKHR = next->CmdDecodeVideoKHR;
   device->dispatch_table.CmdEncodeVideoKHR = next->CmdEncodeVideoKHR;

   vk_free(&device->alloc, next);
}

/* ------------------------------------------------------------------ */
/* 入口：视频命令缓冲走 panvk_video_cmd_*，其余转到下一层              */
/* ------------------------------------------------------------------ */

VKAPI_ATTR VkResult VKAPI_CALL
panvk_video_BeginCommandBuffer(
   VkCommandBuffer commandBuffer, const VkCommandBufferBeginInfo *pBeginInfo)
{
   if (panvk_video_cmd_is_video(commandBuffer))
      return panvk_video_cmd_begin(
         panvk_video_cmd_buffer_from_handle(commandBuffer), pBeginInfo);

   const struct vk_device_dispatch_table *next =
      panvk_video_layer_next(vk_command_buffer_from_handle(commandBuffer)
                                ->base.device);

   if (next != NULL)
      return next->BeginCommandBuffer(commandBuffer, pBeginInfo);

   return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_video_EndCommandBuffer(VkCommandBuffer commandBuffer)
{
   if (panvk_video_cmd_is_video(commandBuffer))
      return panvk_video_cmd_end(
         panvk_video_cmd_buffer_from_handle(commandBuffer));

   const struct vk_device_dispatch_table *next =
      panvk_video_layer_next(vk_command_buffer_from_handle(commandBuffer)
                                ->base.device);

   if (next != NULL)
      return next->EndCommandBuffer(commandBuffer);

   return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL
panvk_video_CmdPipelineBarrier2(VkCommandBuffer commandBuffer,
                                const VkDependencyInfo *pDependencyInfo)
{
   if (panvk_video_cmd_is_video(commandBuffer)) {
      panvk_video_cmd_barrier(
         panvk_video_cmd_buffer_from_handle(commandBuffer), pDependencyInfo);
      return;
   }

   const struct vk_device_dispatch_table *next =
      panvk_video_layer_next(vk_command_buffer_from_handle(commandBuffer)
                                ->base.device);

   if (next != NULL)
      next->CmdPipelineBarrier2(commandBuffer, pDependencyInfo);
}

VKAPI_ATTR void VKAPI_CALL
panvk_video_CmdSetEvent2(VkCommandBuffer commandBuffer, VkEvent event,
                         const VkDependencyInfo *pDependencyInfo)
{
   if (panvk_video_cmd_is_video(commandBuffer)) {
      panvk_video_cmd_set_event(
         panvk_video_cmd_buffer_from_handle(commandBuffer), event,
         pDependencyInfo);
      return;
   }

   const struct vk_device_dispatch_table *next =
      panvk_video_layer_next(vk_command_buffer_from_handle(commandBuffer)
                                ->base.device);

   if (next != NULL)
      next->CmdSetEvent2(commandBuffer, event, pDependencyInfo);
}

VKAPI_ATTR void VKAPI_CALL
panvk_video_CmdResetEvent2(VkCommandBuffer commandBuffer, VkEvent event,
                           VkPipelineStageFlags2 stageMask)
{
   if (panvk_video_cmd_is_video(commandBuffer)) {
      panvk_video_cmd_reset_event(
         panvk_video_cmd_buffer_from_handle(commandBuffer), event, stageMask);
      return;
   }

   const struct vk_device_dispatch_table *next =
      panvk_video_layer_next(vk_command_buffer_from_handle(commandBuffer)
                                ->base.device);

   if (next != NULL)
      next->CmdResetEvent2(commandBuffer, event, stageMask);
}

VKAPI_ATTR void VKAPI_CALL
panvk_video_CmdWaitEvents2(VkCommandBuffer commandBuffer, uint32_t eventCount,
                           const VkEvent *pEvents,
                           const VkDependencyInfo *pDependencyInfos)
{
   if (panvk_video_cmd_is_video(commandBuffer)) {
      panvk_video_cmd_wait_events(
         panvk_video_cmd_buffer_from_handle(commandBuffer), eventCount, pEvents,
         pDependencyInfos);
      return;
   }

   const struct vk_device_dispatch_table *next =
      panvk_video_layer_next(vk_command_buffer_from_handle(commandBuffer)
                                ->base.device);

   if (next != NULL)
      next->CmdWaitEvents2(commandBuffer, eventCount, pEvents,
                           pDependencyInfos);
}

/* 二级命令缓冲在视频队列上：主的一侧按记录展开（panvk_video_cmd_execute_commands）。
 * 不装这一项时入口落到 3D 的一侧，那里把视频命令缓冲当成 3D 的命令缓冲读（两者的
 * 结构只共有首成员 vk_command_buffer），照 CTS 的调用序列会当场崩。 */
VKAPI_ATTR void VKAPI_CALL
panvk_video_CmdExecuteCommands(VkCommandBuffer commandBuffer,
                               uint32_t commandBufferCount,
                               const VkCommandBuffer *pCommandBuffers)
{
   if (panvk_video_cmd_is_video(commandBuffer)) {
      panvk_video_cmd_execute_commands(
         panvk_video_cmd_buffer_from_handle(commandBuffer), commandBufferCount,
         pCommandBuffers);
      return;
   }

   const struct vk_device_dispatch_table *next =
      panvk_video_layer_next(vk_command_buffer_from_handle(commandBuffer)
                                ->base.device);

   if (next != NULL)
      next->CmdExecuteCommands(commandBuffer, commandBufferCount,
                               pCommandBuffers);
}

VKAPI_ATTR void VKAPI_CALL
panvk_video_CmdResetQueryPool(VkCommandBuffer commandBuffer,
                              VkQueryPool queryPool, uint32_t firstQuery,
                              uint32_t queryCount)
{
   if (panvk_video_cmd_is_video(commandBuffer)) {
      panvk_video_cmd_reset_query(
         panvk_video_cmd_buffer_from_handle(commandBuffer), queryPool,
         firstQuery, queryCount);
      return;
   }

   const struct vk_device_dispatch_table *next =
      panvk_video_layer_next(vk_command_buffer_from_handle(commandBuffer)
                                ->base.device);

   if (next != NULL)
      next->CmdResetQueryPool(commandBuffer, queryPool, firstQuery, queryCount);
}

VKAPI_ATTR void VKAPI_CALL
panvk_video_CmdBeginQuery(VkCommandBuffer commandBuffer, VkQueryPool queryPool,
                          uint32_t query, VkQueryControlFlags flags)
{
   /* 1.0 版：与运行时的公共实现同一口径，等价于 index 0 的 Indexed 版 */
   if (panvk_video_cmd_is_video(commandBuffer)) {
      panvk_video_cmd_begin_query(
         panvk_video_cmd_buffer_from_handle(commandBuffer), queryPool, query,
         flags, 0);
      return;
   }

   const struct vk_device_dispatch_table *next =
      panvk_video_layer_next(vk_command_buffer_from_handle(commandBuffer)
                                ->base.device);

   if (next != NULL)
      next->CmdBeginQuery(commandBuffer, queryPool, query, flags);
}

VKAPI_ATTR void VKAPI_CALL
panvk_video_CmdEndQuery(VkCommandBuffer commandBuffer, VkQueryPool queryPool,
                        uint32_t query)
{
   if (panvk_video_cmd_is_video(commandBuffer)) {
      panvk_video_cmd_end_query(
         panvk_video_cmd_buffer_from_handle(commandBuffer), queryPool, query, 0);
      return;
   }

   const struct vk_device_dispatch_table *next =
      panvk_video_layer_next(vk_command_buffer_from_handle(commandBuffer)
                                ->base.device);

   if (next != NULL)
      next->CmdEndQuery(commandBuffer, queryPool, query);
}

VKAPI_ATTR void VKAPI_CALL
panvk_video_CmdBeginQueryIndexedEXT(VkCommandBuffer commandBuffer,
                                   VkQueryPool queryPool, uint32_t query,
                                   VkQueryControlFlags flags, uint32_t index)
{
   if (panvk_video_cmd_is_video(commandBuffer)) {
      panvk_video_cmd_begin_query(
         panvk_video_cmd_buffer_from_handle(commandBuffer), queryPool, query,
         flags, index);
      return;
   }

   const struct vk_device_dispatch_table *next =
      panvk_video_layer_next(vk_command_buffer_from_handle(commandBuffer)
                                ->base.device);

   if (next != NULL)
      next->CmdBeginQueryIndexedEXT(commandBuffer, queryPool, query, flags,
                                    index);
}

VKAPI_ATTR void VKAPI_CALL
panvk_video_CmdEndQueryIndexedEXT(VkCommandBuffer commandBuffer,
                                  VkQueryPool queryPool, uint32_t query,
                                  uint32_t index)
{
   if (panvk_video_cmd_is_video(commandBuffer)) {
      panvk_video_cmd_end_query(
         panvk_video_cmd_buffer_from_handle(commandBuffer), queryPool, query,
         index);
      return;
   }

   const struct vk_device_dispatch_table *next =
      panvk_video_layer_next(vk_command_buffer_from_handle(commandBuffer)
                                ->base.device);

   if (next != NULL)
      next->CmdEndQueryIndexedEXT(commandBuffer, queryPool, query, index);
}

VKAPI_ATTR void VKAPI_CALL
panvk_video_CmdWriteTimestamp2(VkCommandBuffer commandBuffer,
                               VkPipelineStageFlags2 stage,
                               VkQueryPool queryPool, uint32_t query)
{
   if (panvk_video_cmd_is_video(commandBuffer)) {
      panvk_video_cmd_write_timestamp(
         panvk_video_cmd_buffer_from_handle(commandBuffer), stage, queryPool,
         query);
      return;
   }

   const struct vk_device_dispatch_table *next =
      panvk_video_layer_next(vk_command_buffer_from_handle(commandBuffer)
                                ->base.device);

   if (next != NULL)
      next->CmdWriteTimestamp2(commandBuffer, stage, queryPool, query);
}

/* 五条视频命令（CmdBeginVideoCodingKHR、CmdControlVideoCodingKHR、
 * CmdEndVideoCodingKHR、CmdDecodeVideoKHR、CmdEncodeVideoKHR）的入口在
 * panvk_video_cmd.c 与 panvk_video_enc_cmd.c 里，上面的装层把它们直接装进分派表：
 * 它们只对视频命令缓冲有意义（规范要求命令缓冲来自视频族的池），不是视频的一份时
 * 入口只写一行、不记录。 */
