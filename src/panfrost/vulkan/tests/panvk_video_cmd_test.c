/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频命令缓冲与入口层的主机单测（panvk_video_cmd.c、panvk_video_layer.c）。
 *
 * 设备用离线设备（panvk_offline.h）；命令池、命令缓冲的分配、复位与释放全部走驱动
 * 的原样路径（panvk_CreateCommandPool、vk_common_AllocateCommandBuffers 等），运行时的
 * 命令缓冲状态断言开着（构建是 debugoptimized、b_ndebug=if-release）。
 *
 * 用例：
 *   1. 池按族选 ops：视频族的池带视频的一份，GPU 族的池保持设备的一份。
 *   2. 状态：录制、结束、复位、再录制、池复位、池销毁；次级命令缓冲分配仍然成功。
 *   3. 11 种记录的次序与载荷（BEGIN_CODING、CONTROL、END_CODING、DECODE、BARRIER、
 *      SET_EVENT、RESET_EVENT、WAIT_EVENTS、RESET_QUERY、BEGIN_QUERY、END_QUERY）。
 *   4. 录制返回之后改应用给的数组（槽、事件），记录不变。
 *   5. 3D 命令缓冲经入口层转到下一层：下一层换成计数的假表，逐个入口核对调用次数与
 *      参数；视频命令缓冲的记录不经过下一层。
 *   6. 没有视频族的设备不装层：分派表保持原样。
 *   7. 时间戳只写一行、不记录。
 *   8. 不合格的两类原因（编码范围之外与缺解码转换）各第一次写日志，两个计数位分开。
 *   9. vkCmdExecuteCommands：视频队列上的二级把记录按次序接到主的链表上（CTS 的
 *      event.multi_secondary_command_buffer_device_only 同一序列），次级不变、可再
 *      执行，3D 的主仍转到下一层。
 */
// 文档：VID-VKV-DEC、VID-VKV-ENC

#include "genxml/gen_macros.h"

#include <io.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/list.h"
#include "util/macros.h"

#include "panvk_cmd_pool.h"
#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_offline.h"
#include "panvk_video_cmd.h"

#include "vk_alloc.h"
#include "vk_command_buffer.h"
#include "vk_command_pool.h"
#include "vk_common_entrypoints.h"
#include "vk_device.h"
#include "vk_object.h"
#include "vk_util.h"

static struct panvk_offline *offline;
static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* ------------------------------------------------------------------ */
/* 下一层的假表                                                        */
/* ------------------------------------------------------------------ */

static struct {
   uint32_t begin_cmd_buffer;
   uint32_t end_cmd_buffer;
   uint32_t pipeline_barrier2;
   uint32_t set_event2;
   uint32_t reset_event2;
   uint32_t wait_events2;
   uint32_t reset_query_pool;
   uint32_t begin_query;
   uint32_t end_query;
   uint32_t begin_query_indexed;
   uint32_t end_query_indexed;
   uint32_t write_timestamp2;
   uint32_t execute_commands;

   VkCommandBuffer last_command_buffer;
   VkEvent last_event;
   VkQueryPool last_query_pool;
   uint32_t last_query;
   uint32_t last_index;
   uint32_t last_event_count;
   uint32_t last_execute_count;
   const VkDependencyInfo *last_dependency;
} next_stats;

static void
next_stats_reset(void)
{
   memset(&next_stats, 0, sizeof(next_stats));
}

static VkResult VKAPI_CALL
fake_next_BeginCommandBuffer(VkCommandBuffer commandBuffer,
                             const VkCommandBufferBeginInfo *pBeginInfo)
{
   (void)pBeginInfo;
   next_stats.begin_cmd_buffer++;
   next_stats.last_command_buffer = commandBuffer;
   return VK_SUCCESS;
}

static VkResult VKAPI_CALL
fake_next_EndCommandBuffer(VkCommandBuffer commandBuffer)
{
   next_stats.end_cmd_buffer++;
   next_stats.last_command_buffer = commandBuffer;
   return VK_SUCCESS;
}

static void VKAPI_CALL
fake_next_CmdPipelineBarrier2(VkCommandBuffer commandBuffer,
                              const VkDependencyInfo *pDependencyInfo)
{
   next_stats.pipeline_barrier2++;
   next_stats.last_command_buffer = commandBuffer;
   next_stats.last_dependency = pDependencyInfo;
}

static void VKAPI_CALL
fake_next_CmdSetEvent2(VkCommandBuffer commandBuffer, VkEvent event,
                       const VkDependencyInfo *pDependencyInfo)
{
   next_stats.set_event2++;
   next_stats.last_command_buffer = commandBuffer;
   next_stats.last_event = event;
   next_stats.last_dependency = pDependencyInfo;
}

static void VKAPI_CALL
fake_next_CmdResetEvent2(VkCommandBuffer commandBuffer, VkEvent event,
                         VkPipelineStageFlags2 stageMask)
{
   (void)stageMask;
   next_stats.reset_event2++;
   next_stats.last_command_buffer = commandBuffer;
   next_stats.last_event = event;
}

static void VKAPI_CALL
fake_next_CmdWaitEvents2(VkCommandBuffer commandBuffer, uint32_t eventCount,
                         const VkEvent *pEvents,
                         const VkDependencyInfo *pDependencyInfos)
{
   (void)pEvents;
   (void)pDependencyInfos;
   next_stats.wait_events2++;
   next_stats.last_command_buffer = commandBuffer;
   next_stats.last_event_count = eventCount;
}

static void VKAPI_CALL
fake_next_CmdResetQueryPool(VkCommandBuffer commandBuffer, VkQueryPool queryPool,
                           uint32_t firstQuery, uint32_t queryCount)
{
   (void)firstQuery;
   (void)queryCount;
   next_stats.reset_query_pool++;
   next_stats.last_command_buffer = commandBuffer;
   next_stats.last_query_pool = queryPool;
}

static void VKAPI_CALL
fake_next_CmdBeginQuery(VkCommandBuffer commandBuffer, VkQueryPool queryPool,
                        uint32_t query, VkQueryControlFlags flags)
{
   (void)flags;
   next_stats.begin_query++;
   next_stats.last_command_buffer = commandBuffer;
   next_stats.last_query_pool = queryPool;
   next_stats.last_query = query;
}

static void VKAPI_CALL
fake_next_CmdEndQuery(VkCommandBuffer commandBuffer, VkQueryPool queryPool,
                      uint32_t query)
{
   next_stats.end_query++;
   next_stats.last_command_buffer = commandBuffer;
   next_stats.last_query_pool = queryPool;
   next_stats.last_query = query;
}

static void VKAPI_CALL
fake_next_CmdBeginQueryIndexedEXT(VkCommandBuffer commandBuffer,
                                  VkQueryPool queryPool, uint32_t query,
                                  VkQueryControlFlags flags, uint32_t index)
{
   (void)flags;
   next_stats.begin_query_indexed++;
   next_stats.last_command_buffer = commandBuffer;
   next_stats.last_query_pool = queryPool;
   next_stats.last_query = query;
   next_stats.last_index = index;
}

static void VKAPI_CALL
fake_next_CmdEndQueryIndexedEXT(VkCommandBuffer commandBuffer,
                                VkQueryPool queryPool, uint32_t query,
                                uint32_t index)
{
   next_stats.end_query_indexed++;
   next_stats.last_command_buffer = commandBuffer;
   next_stats.last_query_pool = queryPool;
   next_stats.last_query = query;
   next_stats.last_index = index;
}

static void VKAPI_CALL
fake_next_CmdWriteTimestamp2(VkCommandBuffer commandBuffer,
                             VkPipelineStageFlags2 stage,
                             VkQueryPool queryPool, uint32_t query)
{
   (void)stage;
   next_stats.write_timestamp2++;
   next_stats.last_command_buffer = commandBuffer;
   next_stats.last_query_pool = queryPool;
   next_stats.last_query = query;
}

static void VKAPI_CALL
fake_next_CmdExecuteCommands(VkCommandBuffer commandBuffer,
                             uint32_t commandBufferCount,
                             const VkCommandBuffer *pCommandBuffers)
{
   (void)pCommandBuffers;
   next_stats.execute_commands++;
   next_stats.last_command_buffer = commandBuffer;
   next_stats.last_execute_count = commandBufferCount;
}

/* 3D 命令缓冲的 ops：单测只按"不是视频的一份"判断，并需要一个非空的 reset（运行时
 * 据此决定复用池里的命令缓冲）。真实的 3D ops 是 panvk_per_arch(cmd_buffer_ops)。 */
static void
fake_3d_reset(struct vk_command_buffer *command_buffer,
              VkCommandBufferResetFlags flags)
{
   (void)command_buffer;
   (void)flags;
}

static const struct vk_command_buffer_ops fake_3d_ops = {
   .reset = fake_3d_reset,
};

/* ------------------------------------------------------------------ */
/* 环境                                                                */
/* ------------------------------------------------------------------ */

static VkDevice
device_handle(void)
{
   return panvk_device_to_handle(&offline->dev);
}

static void
env_init(bool install_layer)
{
   char err[256];

   if (!panvk_per_arch(offline_init)(offline, PANVK_OFFLINE_BOARD_GPU_ID,
                                     PANVK_OFFLINE_BOARD_GPU_VARIANT,
                                     PANVK_OFFLINE_BOARD_SHADER_PRESENT, err,
                                     sizeof(err))) {
      printf("FAIL: offline_init: %s\n", err);
      failures++;
      return;
   }

   /* vk_device_init 时驱动会填的三项 */
   offline->dev.vk.command_buffer_ops = &fake_3d_ops;
   offline->dev.vk.dispatch_table.AllocateCommandBuffers =
      vk_common_AllocateCommandBuffers;
   offline->dev.vk.dispatch_table.FreeCommandBuffers =
      vk_common_FreeCommandBuffers;
   offline->dev.vk.dispatch_table.ResetCommandBuffer =
      vk_common_ResetCommandBuffer;
   offline->dev.vk.dispatch_table.ResetCommandPool =
      vk_common_ResetCommandPool;
   offline->dev.vk.dispatch_table.TrimCommandPool =
      vk_common_TrimCommandPool;
   offline->dev.vk.dispatch_table.CreateCommandPool = panvk_CreateCommandPool;
   offline->dev.vk.dispatch_table.DestroyCommandPool = panvk_DestroyCommandPool;

   /* 入口层会换掉的入口先装一层计数的假实现 */
   offline->dev.vk.dispatch_table.BeginCommandBuffer =
      fake_next_BeginCommandBuffer;
   offline->dev.vk.dispatch_table.EndCommandBuffer = fake_next_EndCommandBuffer;
   offline->dev.vk.dispatch_table.CmdPipelineBarrier2 =
      fake_next_CmdPipelineBarrier2;
   offline->dev.vk.dispatch_table.CmdSetEvent2 = fake_next_CmdSetEvent2;
   offline->dev.vk.dispatch_table.CmdResetEvent2 = fake_next_CmdResetEvent2;
   offline->dev.vk.dispatch_table.CmdWaitEvents2 = fake_next_CmdWaitEvents2;
   offline->dev.vk.dispatch_table.CmdResetQueryPool =
      fake_next_CmdResetQueryPool;
   offline->dev.vk.dispatch_table.CmdBeginQuery = fake_next_CmdBeginQuery;
   offline->dev.vk.dispatch_table.CmdEndQuery = fake_next_CmdEndQuery;
   offline->dev.vk.dispatch_table.CmdBeginQueryIndexedEXT =
      fake_next_CmdBeginQueryIndexedEXT;
   offline->dev.vk.dispatch_table.CmdEndQueryIndexedEXT =
      fake_next_CmdEndQueryIndexedEXT;
   offline->dev.vk.dispatch_table.CmdWriteTimestamp2 = fake_next_CmdWriteTimestamp2;
   offline->dev.vk.dispatch_table.CmdExecuteCommands =
      fake_next_CmdExecuteCommands;

   if (install_layer) {
      const float priority = 1.0f;
      const VkDeviceQueueCreateInfo queue_info = {
         .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
         .queueFamilyIndex = PANVK_QUEUE_FAMILY_VIDEO_DECODE,
         .queueCount = 1,
         .pQueuePriorities = &priority,
      };
      const VkDeviceCreateInfo create_info = {
         .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
         .queueCreateInfoCount = 1,
         .pQueueCreateInfos = &queue_info,
      };

      VkResult result =
         panvk_video_layer_install(&offline->dev.vk, &create_info);
      CHECK(result == VK_SUCCESS, "layer install returns %d", (int)result);
   }

   next_stats_reset();
}

static void
env_fini(void)
{
   panvk_video_layer_uninstall(&offline->dev.vk);
}

/* 建一个命令池。family 取 PANVK_QUEUE_FAMILY_*。 */
static struct panvk_cmd_pool *
pool_create(uint32_t family)
{
   const VkCommandPoolCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = family,
   };

   VkCommandPool handle = VK_NULL_HANDLE;
   VkResult result =
      panvk_CreateCommandPool(device_handle(), &info, NULL, &handle);

   CHECK(result == VK_SUCCESS, "create pool (family %u) returns %d", family,
         (int)result);

   return panvk_cmd_pool_from_handle(handle);
}

static VkCommandBuffer
command_buffer_allocate(struct panvk_cmd_pool *pool, VkCommandBufferLevel level)
{
   const VkCommandBufferAllocateInfo info = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = panvk_cmd_pool_to_handle(pool),
      .level = level,
      .commandBufferCount = 1,
   };

   VkCommandBuffer handle = VK_NULL_HANDLE;
   VkResult result = vk_common_AllocateCommandBuffers(device_handle(), &info,
                                                      &handle);

   CHECK(result == VK_SUCCESS, "allocate command buffer returns %d",
         (int)result);

   return handle;
}

static void
command_buffer_begin(VkCommandBuffer handle)
{
   const VkCommandBufferBeginInfo info = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   };

   VkResult result =
      offline->dev.vk.dispatch_table.BeginCommandBuffer(handle, &info);
   CHECK(result == VK_SUCCESS, "begin returns %d", (int)result);
}

static void
command_buffer_end(VkCommandBuffer handle)
{
   VkResult result =
      offline->dev.vk.dispatch_table.EndCommandBuffer(handle);
   CHECK(result == VK_SUCCESS, "end returns %d", (int)result);
}

static struct panvk_video_cmd_buffer *
video_cmd(VkCommandBuffer handle)
{
   CHECK(panvk_video_cmd_is_video(handle), "command buffer %p is not a video "
         "command buffer", (const void *)handle);
   return panvk_video_cmd_buffer_from_handle(handle);
}

/* 假的 3D 命令缓冲：只给入口层按 ops 判断用，记录一个 base 与 NULL ops。 */
static struct vk_command_buffer fake_3d;

static struct vk_command_buffer *
fake_3d_command_buffer(void)
{
   memset(&fake_3d, 0, sizeof(fake_3d));
   vk_object_base_init(&offline->dev.vk, &fake_3d.base,
                       VK_OBJECT_TYPE_COMMAND_BUFFER);
   fake_3d.ops = &fake_3d_ops;
   return &fake_3d;
}

/* ------------------------------------------------------------------ */
/* 用例 1：池按族选 ops                                                */
/* ------------------------------------------------------------------ */

static void
test_pool_ops(void)
{
   env_init(false);

   struct panvk_cmd_pool *video_pool =
      pool_create(PANVK_QUEUE_FAMILY_VIDEO_DECODE);
   CHECK(video_pool->vk.command_buffer_ops == &panvk_video_cmd_buffer_ops,
         "the video pool takes the device's command buffer ops, want the video "
         "ops");

   struct panvk_cmd_pool *gpu_pool = pool_create(PANVK_QUEUE_FAMILY_GPU);
   CHECK(gpu_pool->vk.command_buffer_ops == &fake_3d_ops,
         "the GPU pool takes the video command buffer ops, want the device's "
         "ops");

   panvk_DestroyCommandPool(device_handle(),
                            panvk_cmd_pool_to_handle(gpu_pool), NULL);
   panvk_DestroyCommandPool(device_handle(),
                            panvk_cmd_pool_to_handle(video_pool), NULL);

   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 2：录制、结束、复位、再录制、池复位、池销毁                    */
/* ------------------------------------------------------------------ */

static void
test_states(void)
{
   env_init(true);

   struct panvk_cmd_pool *pool =
      pool_create(PANVK_QUEUE_FAMILY_VIDEO_DECODE);
   struct panvk_video_cmd_buffer *cmd;

   VkCommandBuffer handle = command_buffer_allocate(pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
   cmd = video_cmd(handle);

   CHECK(cmd->vk.state == MESA_VK_COMMAND_BUFFER_STATE_INITIAL,
         "a fresh command buffer is state %d, want INITIAL", (int)cmd->vk.state);
   CHECK(cmd->records.count == 0, "a fresh command buffer has %u records",
         cmd->records.count);

   command_buffer_begin(handle);
   CHECK(cmd->vk.state == MESA_VK_COMMAND_BUFFER_STATE_RECORDING,
         "begin leaves state %d, want RECORDING", (int)cmd->vk.state);

   const VkDependencyInfo dep = {
      .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
   };
   offline->dev.vk.dispatch_table.CmdPipelineBarrier2(handle, &dep);
   CHECK(cmd->records.count == 1, "one recorded command is %u records",
         cmd->records.count);

   command_buffer_end(handle);
   CHECK(cmd->vk.state == MESA_VK_COMMAND_BUFFER_STATE_EXECUTABLE,
         "end leaves state %d, want EXECUTABLE", (int)cmd->vk.state);

   /* 再录制：运行时的 vk_command_buffer_begin 经 ops->reset 清掉记录 */
   command_buffer_begin(handle);
   CHECK(cmd->vk.state == MESA_VK_COMMAND_BUFFER_STATE_RECORDING,
         "re-begin leaves state %d, want RECORDING", (int)cmd->vk.state);
   CHECK(cmd->records.count == 0, "re-begin keeps %u records, want 0",
         cmd->records.count);

   offline->dev.vk.dispatch_table.CmdSetEvent2(handle, (VkEvent)(uintptr_t)0x77,
                                               &dep);
   command_buffer_end(handle);
   CHECK(cmd->records.count == 1, "the second recording has %u records",
         cmd->records.count);

   /* 复位（运行时入口经 ops->reset） */
   VkResult result = offline->dev.vk.dispatch_table.ResetCommandBuffer(handle, 0);
   CHECK(result == VK_SUCCESS, "reset returns %d", (int)result);
   CHECK(cmd->vk.state == MESA_VK_COMMAND_BUFFER_STATE_INITIAL,
         "reset leaves state %d, want INITIAL", (int)cmd->vk.state);
   CHECK(cmd->records.count == 0, "reset keeps %u records, want 0",
         cmd->records.count);

   /* 池复位：应用在命令缓冲可执行的态上复位整个池 */
   command_buffer_begin(handle);
   offline->dev.vk.dispatch_table.CmdPipelineBarrier2(handle, &dep);
   command_buffer_end(handle);
   result = panvk_ResetCommandPool(device_handle(),
                                   panvk_cmd_pool_to_handle(pool), 0);
   CHECK(result == VK_SUCCESS, "pool reset returns %d", (int)result);
   CHECK(cmd->vk.state == MESA_VK_COMMAND_BUFFER_STATE_INITIAL,
         "pool reset leaves state %d, want INITIAL", (int)cmd->vk.state);
   CHECK(cmd->records.count == 0, "pool reset keeps %u records, want 0",
         cmd->records.count);

   /* 次级命令缓冲仍然分配（执行入口不存在） */
   VkCommandBuffer secondary =
      command_buffer_allocate(pool, VK_COMMAND_BUFFER_LEVEL_SECONDARY);
   CHECK(video_cmd(secondary)->vk.level == VK_COMMAND_BUFFER_LEVEL_SECONDARY,
         "secondary command buffer level is %d",
         (int)video_cmd(secondary)->vk.level);

   /* 释放（复用池）与池销毁 */
   vk_common_FreeCommandBuffers(device_handle(),
                                panvk_cmd_pool_to_handle(pool), 1, &secondary);
   CHECK(!list_is_empty(&pool->vk.free_command_buffers[VK_COMMAND_BUFFER_LEVEL_SECONDARY]),
         "the freed secondary command buffer is not in the free list");

   /* 再分配一次：从空闲链表取回同一个对象（复用路径） */
   VkCommandBuffer again =
      command_buffer_allocate(pool, VK_COMMAND_BUFFER_LEVEL_SECONDARY);
   CHECK(again == secondary, "the second allocation does not reuse the object");

   offline->dev.vk.dispatch_table.TrimCommandPool(device_handle(),
                                                  panvk_cmd_pool_to_handle(pool),
                                                  0);
   CHECK(list_is_empty(&pool->vk.free_command_buffers[VK_COMMAND_BUFFER_LEVEL_SECONDARY]),
         "trim does not empty the free list");

   panvk_DestroyCommandPool(device_handle(),
                            panvk_cmd_pool_to_handle(pool), NULL);

   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 3、4：记录的次序、载荷，以及数组在录制之后被改写               */
/* ------------------------------------------------------------------ */

static void
test_records(void)
{
   env_init(true);

   struct panvk_cmd_pool *pool =
      pool_create(PANVK_QUEUE_FAMILY_VIDEO_DECODE);
   VkCommandBuffer handle =
      command_buffer_allocate(pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
   struct panvk_video_cmd_buffer *cmd = video_cmd(handle);

   const VkVideoSessionKHR session =
      (VkVideoSessionKHR)(uintptr_t)0x1000;
   const VkVideoSessionParametersKHR parameters =
      (VkVideoSessionParametersKHR)(uintptr_t)0x2000;
   const VkQueryPool query_pool = (VkQueryPool)(uintptr_t)0x3000;

   /* 两个槽：0 号带图像绑定，7 号不带 */
   VkVideoPictureResourceInfoKHR picture = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR,
      .codedOffset = { 0, 0 },
      .codedExtent = { 320, 240 },
      .baseArrayLayer = 1,
      .imageViewBinding = (VkImageView)(uintptr_t)0x4000,
   };
   VkVideoReferenceSlotInfoKHR slots[2] = {
      {
         .sType = VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR,
         .slotIndex = 0,
         .pPictureResource = &picture,
      },
      {
         .sType = VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR,
         .slotIndex = 7,
         .pPictureResource = NULL,
      },
   };

   const VkVideoInlineQueryInfoKHR begin_query_info = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_INLINE_QUERY_INFO_KHR,
      .queryPool = query_pool,
      .firstQuery = 3,
      .queryCount = 1,
   };
   const VkVideoBeginCodingInfoKHR begin_info = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_BEGIN_CODING_INFO_KHR,
      .pNext = &begin_query_info,
      .videoSession = session,
      .videoSessionParameters = parameters,
      .referenceSlotCount = 2,
      .pReferenceSlots = slots,
   };

   const VkVideoCodingControlInfoKHR control_info = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_CODING_CONTROL_INFO_KHR,
      .flags = VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR,
   };
   const VkVideoCodingControlInfoKHR control_bad_info = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_CODING_CONTROL_INFO_KHR,
      .flags = VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR |
               VK_VIDEO_CODING_CONTROL_ENCODE_RATE_CONTROL_BIT_KHR,
   };

   VkMemoryBarrier2 memory_barriers[2] = {
      { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 },
      { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 },
   };
   const VkDependencyInfo dep = {
      .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
      .dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT,
      .memoryBarrierCount = 2,
      .pMemoryBarriers = memory_barriers,
   };

   const VkEvent set_event = (VkEvent)(uintptr_t)0x5000;
   const VkEvent reset_event = (VkEvent)(uintptr_t)0x5001;
   VkEvent wait_events[2] = {
      (VkEvent)(uintptr_t)0x5002,
      (VkEvent)(uintptr_t)0x5003,
   };

   /* Begin 与序列 */
   command_buffer_begin(handle);

   offline->dev.vk.dispatch_table.CmdBeginVideoCodingKHR(handle, &begin_info);
   offline->dev.vk.dispatch_table.CmdControlVideoCodingKHR(handle, &control_info);
   offline->dev.vk.dispatch_table.CmdControlVideoCodingKHR(handle,
                                                           &control_bad_info);
   offline->dev.vk.dispatch_table.CmdPipelineBarrier2(handle, &dep);
   offline->dev.vk.dispatch_table.CmdSetEvent2(handle, set_event, &dep);
   offline->dev.vk.dispatch_table.CmdResetEvent2(handle, reset_event,
                                                 VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
   offline->dev.vk.dispatch_table.CmdWaitEvents2(handle, 2, wait_events, NULL);
   offline->dev.vk.dispatch_table.CmdResetQueryPool(handle, query_pool, 1, 4);
   offline->dev.vk.dispatch_table.CmdBeginQuery(handle, query_pool, 5, 0);
   offline->dev.vk.dispatch_table.CmdEndQuery(handle, query_pool, 5);
   offline->dev.vk.dispatch_table.CmdBeginQueryIndexedEXT(handle, query_pool, 6,
                                                          0, 3);
   offline->dev.vk.dispatch_table.CmdEndQueryIndexedEXT(handle, query_pool, 6,
                                                        5);

   VkVideoReferenceSlotInfoKHR decode_refs[2] = {
      {
         .sType = VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR,
         .slotIndex = 2,
         .pPictureResource = &picture,
      },
      {
         .sType = VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR,
         .slotIndex = 3,
         .pPictureResource = NULL,
      },
   };
   const VkVideoInlineQueryInfoKHR decode_query_info = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_INLINE_QUERY_INFO_KHR,
      .queryPool = query_pool,
      .firstQuery = 9,
      .queryCount = 1,
   };
   const VkVideoReferenceSlotInfoKHR setup_slot = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR,
      .slotIndex = 4,
      .pPictureResource = &picture,
   };
   const VkVideoPictureResourceInfoKHR dst_picture = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR,
      .codedOffset = { 0, 0 },
      .codedExtent = { 320, 240 },
      .baseArrayLayer = 2,
      .imageViewBinding = (VkImageView)(uintptr_t)0x4001,
   };
   const VkVideoDecodeInfoKHR decode_info = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_INFO_KHR,
      .pNext = &decode_query_info,
      .srcBuffer = (VkBuffer)(uintptr_t)0x6000,
      .srcBufferOffset = 128,
      .srcBufferRange = 4096,
      .dstPictureResource = dst_picture,
      .pSetupReferenceSlot = &setup_slot,
      .referenceSlotCount = 2,
      .pReferenceSlots = decode_refs,
   };

   offline->dev.vk.dispatch_table.CmdDecodeVideoKHR(handle, &decode_info);

   const VkVideoEndCodingInfoKHR end_info = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_END_CODING_INFO_KHR,
   };
   offline->dev.vk.dispatch_table.CmdEndVideoCodingKHR(handle, &end_info);

   command_buffer_end(handle);

    /* 录制返回之后改写应用给的数组：记录不变 */
   slots[0].slotIndex = 99;
   slots[0].pPictureResource = NULL;
   wait_events[0] = (VkEvent)(uintptr_t)0x9999;
   decode_refs[0].slotIndex = 99;
   picture.codedExtent.width = 4096;
   picture.imageViewBinding = (VkImageView)(uintptr_t)0x9998;

   /* 记录次序 */
   enum panvk_video_cmd_kind expected[14] = {
      PANVK_VIDEO_CMD_BEGIN_CODING,
      PANVK_VIDEO_CMD_CONTROL,
      PANVK_VIDEO_CMD_CONTROL,
      PANVK_VIDEO_CMD_BARRIER,
      PANVK_VIDEO_CMD_SET_EVENT,
      PANVK_VIDEO_CMD_RESET_EVENT,
      PANVK_VIDEO_CMD_WAIT_EVENTS,
      PANVK_VIDEO_CMD_RESET_QUERY,
      PANVK_VIDEO_CMD_BEGIN_QUERY,
      PANVK_VIDEO_CMD_END_QUERY,
      PANVK_VIDEO_CMD_BEGIN_QUERY,
      PANVK_VIDEO_CMD_END_QUERY,
      PANVK_VIDEO_CMD_DECODE,
      PANVK_VIDEO_CMD_END_CODING,
   };

   CHECK(cmd->records.count == ARRAY_SIZE(expected),
         "record count is %u, want %u", cmd->records.count,
         (uint32_t)ARRAY_SIZE(expected));

   uint32_t index = 0;
   struct panvk_video_cmd_record *record;
   for (record = cmd->records.head; record != NULL; record = record->next) {
      if (index < ARRAY_SIZE(expected))
         CHECK(record->kind == expected[index],
               "record %u is kind %u, want %u", index, record->kind,
               (uint32_t)expected[index]);
      index++;
   }

   /* 载荷（逐种类） */
   record = cmd->records.head;
   if (record != NULL) {
      struct panvk_video_cmd_begin_coding *begin =
         panvk_video_cmd_record_payload(record);

      CHECK(begin->session == session, "BEGIN_CODING session");
      CHECK(begin->parameters == parameters, "BEGIN_CODING parameters");
      CHECK(begin->query.present && begin->query.pool == query_pool &&
               begin->query.first == 3 && begin->query.count == 1,
            "BEGIN_CODING inline query");
      CHECK(begin->slot_count == 2, "BEGIN_CODING slot count %u",
            begin->slot_count);
      CHECK(begin->slots[0].slot_index == 0 &&
               begin->slots[0].has_picture &&
               begin->slots[0].picture.coded_extent.width == 320 &&
               begin->slots[0].picture.image_view == (VkImageView)(uintptr_t)0x4000,
            "BEGIN_CODING slot 0 is unchanged");
      CHECK(begin->slots[1].slot_index == 7 && !begin->slots[1].has_picture,
            "BEGIN_CODING slot 1 (no picture)");
   }

   record = record != NULL ? record->next : NULL;
   if (record != NULL) {
      struct panvk_video_cmd_control *control =
         panvk_video_cmd_record_payload(record);
      CHECK(control->flags == VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR,
            "CONTROL flags 0x%08x", (unsigned)control->flags);
   }

   record = record != NULL ? record->next : NULL;
   if (record != NULL) {
      struct panvk_video_cmd_control *control =
         panvk_video_cmd_record_payload(record);
      CHECK(control->flags == (VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR |
                               VK_VIDEO_CODING_CONTROL_ENCODE_RATE_CONTROL_BIT_KHR),
            "CONTROL with extra bits keeps flags 0x%08x",
            (unsigned)control->flags);
   }

   record = record != NULL ? record->next : NULL;
   if (record != NULL) {
      struct panvk_video_cmd_barrier *barrier =
         panvk_video_cmd_record_payload(record);
      CHECK(barrier->dependency_flags == VK_DEPENDENCY_BY_REGION_BIT,
            "BARRIER dependency flags");
      CHECK(barrier->memory_count == 2 && barrier->buffer_count == 0 &&
               barrier->image_count == 0,
            "BARRIER counts %u/%u/%u", barrier->memory_count,
            barrier->buffer_count, barrier->image_count);
   }

   record = record != NULL ? record->next : NULL;
   if (record != NULL) {
      struct panvk_video_cmd_set_event *set_event_record =
         panvk_video_cmd_record_payload(record);
      CHECK(set_event_record->event == set_event, "SET_EVENT event");
   }

   record = record != NULL ? record->next : NULL;
   if (record != NULL) {
      struct panvk_video_cmd_reset_event *reset_event_record =
         panvk_video_cmd_record_payload(record);
      CHECK(reset_event_record->event == reset_event, "RESET_EVENT event");
      CHECK(reset_event_record->stage_mask ==
               VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            "RESET_EVENT stage mask");
   }

   record = record != NULL ? record->next : NULL;
   if (record != NULL) {
      struct panvk_video_cmd_wait_events *wait =
         panvk_video_cmd_record_payload(record);
      CHECK(wait->event_count == 2, "WAIT_EVENTS count %u", wait->event_count);
      CHECK(wait->events[0] == (VkEvent)(uintptr_t)0x5002 &&
               wait->events[1] == (VkEvent)(uintptr_t)0x5003,
            "WAIT_EVENTS array is unchanged after the app array is rewritten");
   }

   record = record != NULL ? record->next : NULL;
   if (record != NULL) {
      struct panvk_video_cmd_reset_query *reset_query =
         panvk_video_cmd_record_payload(record);
      CHECK(reset_query->pool == query_pool && reset_query->first_query == 1 &&
               reset_query->query_count == 4,
            "RESET_QUERY payload %u/%u", reset_query->first_query,
            reset_query->query_count);
   }

   record = record != NULL ? record->next : NULL;
   if (record != NULL) {
      struct panvk_video_cmd_begin_query *begin_query =
         panvk_video_cmd_record_payload(record);
      CHECK(begin_query->pool == query_pool && begin_query->query == 5 &&
               begin_query->index == 0,
            "BEGIN_QUERY payload %u/%u", begin_query->query,
            begin_query->index);
   }

   record = record != NULL ? record->next : NULL;
   if (record != NULL) {
      struct panvk_video_cmd_end_query *end_query =
         panvk_video_cmd_record_payload(record);
      CHECK(end_query->pool == query_pool && end_query->query == 5 &&
               end_query->index == 0,
            "END_QUERY payload %u/%u", end_query->query, end_query->index);
   }

   record = record != NULL ? record->next : NULL;
   if (record != NULL) {
      struct panvk_video_cmd_begin_query *begin_query =
         panvk_video_cmd_record_payload(record);
      CHECK(begin_query->pool == query_pool && begin_query->query == 6 &&
               begin_query->index == 3,
            "BEGIN_QUERY indexed payload %u/%u", begin_query->query,
            begin_query->index);
   }

   record = record != NULL ? record->next : NULL;
   if (record != NULL) {
      struct panvk_video_cmd_end_query *end_query =
         panvk_video_cmd_record_payload(record);
      CHECK(end_query->pool == query_pool && end_query->query == 6 &&
               end_query->index == 5,
            "END_QUERY indexed payload %u/%u", end_query->query,
            end_query->index);
   }

   record = record != NULL ? record->next : NULL;
   if (record != NULL) {
      struct panvk_video_cmd_decode *decode =
         panvk_video_cmd_record_payload(record);

      CHECK(decode->flags == 0, "DECODE flags %u", (unsigned)decode->flags);
      CHECK(decode->src_buffer == (VkBuffer)(uintptr_t)0x6000 &&
               decode->src_offset == 128 && decode->src_range == 4096,
            "DECODE bitstream buffer/range");
      CHECK(decode->dst.base_array_layer == 2 &&
               decode->dst.image_view == (VkImageView)(uintptr_t)0x4001 &&
               decode->dst.coded_extent.width == 320,
            "DECODE output binding is unchanged after the app struct is rewritten");
      CHECK(decode->has_setup && decode->setup.slot_index == 4,
            "DECODE setup slot");
      CHECK(decode->ref_count == 2 &&
               decode->refs[0].slot_index == 2 &&
               decode->refs[0].has_picture &&
               decode->refs[1].slot_index == 3 &&
               !decode->refs[1].has_picture,
            "DECODE reference slots are unchanged after the app array is "
            "rewritten (0:%d 1:%d)",
            decode->refs[0].slot_index, decode->refs[1].slot_index);
      CHECK(decode->query.present && decode->query.pool == query_pool &&
               decode->query.first == 9 && decode->query.count == 1,
            "DECODE inline query");
      /* 本测试没有按格式的换算：记录标为不合格 */
      CHECK(decode->unqualified, "DECODE with no translate is not unqualified");
      CHECK(decode->translated.data == NULL && decode->translated.size == 0,
            "DECODE with no translate carries a translated block");
      CHECK(strstr(decode->why, "translate") != NULL,
            "DECODE unqualified reason is \"%s\"", decode->why);
      CHECK(cmd->diag.unqualified == 1, "unqualified count is %u",
            cmd->diag.unqualified);
   }

   record = record != NULL ? record->next : NULL;
   if (record != NULL) {
      struct panvk_video_cmd_end_coding *end =
         panvk_video_cmd_record_payload(record);
      CHECK(end->flags == 0, "END_CODING flags %u", (unsigned)end->flags);
   }

   /* 视频命令缓冲的记录没有经过下一层 */
   CHECK(next_stats.pipeline_barrier2 == 0 && next_stats.set_event2 == 0 &&
            next_stats.wait_events2 == 0,
         "the video command buffer forwarded to the next layer (%u/%u/%u)",
         next_stats.pipeline_barrier2, next_stats.set_event2,
         next_stats.wait_events2);

   panvk_DestroyCommandPool(device_handle(),
                            panvk_cmd_pool_to_handle(pool), NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 5：3D 命令缓冲经入口层转到下一层                               */
/* ------------------------------------------------------------------ */

static void
test_forwarding(void)
{
   env_init(true);

   struct vk_command_buffer *fake = fake_3d_command_buffer();
   VkCommandBuffer handle = (VkCommandBuffer)fake;
   const VkDependencyInfo dep = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
   VkEvent events[2] = { (VkEvent)(uintptr_t)0x80, (VkEvent)(uintptr_t)0x81 };

   const VkCommandBufferBeginInfo begin_info = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   };

   VkResult result = offline->dev.vk.dispatch_table.BeginCommandBuffer(handle,
                                                                        &begin_info);
   CHECK(result == VK_SUCCESS && next_stats.begin_cmd_buffer == 1,
         "3D begin forwarded %u times (result %d)",
         next_stats.begin_cmd_buffer, (int)result);

   result = offline->dev.vk.dispatch_table.EndCommandBuffer(handle);
   CHECK(result == VK_SUCCESS && next_stats.end_cmd_buffer == 1,
         "3D end forwarded %u times (result %d)", next_stats.end_cmd_buffer,
         (int)result);

   offline->dev.vk.dispatch_table.CmdPipelineBarrier2(handle, &dep);
   CHECK(next_stats.pipeline_barrier2 == 1 &&
            next_stats.last_dependency == &dep,
         "3D barrier forwarded %u times", next_stats.pipeline_barrier2);

   offline->dev.vk.dispatch_table.CmdSetEvent2(handle, (VkEvent)(uintptr_t)0x82,
                                               &dep);
   CHECK(next_stats.set_event2 == 1 &&
            next_stats.last_event == (VkEvent)(uintptr_t)0x82,
         "3D set event forwarded %u times", next_stats.set_event2);

   offline->dev.vk.dispatch_table.CmdResetEvent2(handle,
                                                 (VkEvent)(uintptr_t)0x83, 0);
   CHECK(next_stats.reset_event2 == 1 &&
            next_stats.last_event == (VkEvent)(uintptr_t)0x83,
         "3D reset event forwarded %u times", next_stats.reset_event2);

   offline->dev.vk.dispatch_table.CmdWaitEvents2(handle, 2, events, NULL);
   CHECK(next_stats.wait_events2 == 1 && next_stats.last_event_count == 2,
         "3D wait events forwarded %u times", next_stats.wait_events2);

   offline->dev.vk.dispatch_table.CmdResetQueryPool(handle,
                                                    (VkQueryPool)(uintptr_t)0x84,
                                                    0, 2);
   CHECK(next_stats.reset_query_pool == 1 &&
            next_stats.last_query_pool == (VkQueryPool)(uintptr_t)0x84,
         "3D reset query pool forwarded %u times",
         next_stats.reset_query_pool);

   offline->dev.vk.dispatch_table.CmdBeginQuery(handle,
                                                (VkQueryPool)(uintptr_t)0x85, 1, 0);
   CHECK(next_stats.begin_query == 1 && next_stats.last_query == 1,
         "3D begin query forwarded %u times", next_stats.begin_query);

   offline->dev.vk.dispatch_table.CmdEndQuery(handle,
                                              (VkQueryPool)(uintptr_t)0x85, 1);
   CHECK(next_stats.end_query == 1 && next_stats.last_query == 1,
         "3D end query forwarded %u times", next_stats.end_query);

   offline->dev.vk.dispatch_table.CmdBeginQueryIndexedEXT(
      handle, (VkQueryPool)(uintptr_t)0x86, 2, 0, 4);
   CHECK(next_stats.begin_query_indexed == 1 && next_stats.last_index == 4,
         "3D begin query indexed forwarded %u times",
         next_stats.begin_query_indexed);

   offline->dev.vk.dispatch_table.CmdEndQueryIndexedEXT(
      handle, (VkQueryPool)(uintptr_t)0x86, 2, 4);
   CHECK(next_stats.end_query_indexed == 1 && next_stats.last_index == 4,
         "3D end query indexed forwarded %u times",
         next_stats.end_query_indexed);

   offline->dev.vk.dispatch_table.CmdWriteTimestamp2(
      handle, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
      (VkQueryPool)(uintptr_t)0x87, 3);
   CHECK(next_stats.write_timestamp2 == 1 && next_stats.last_query == 3,
         "3D write timestamp forwarded %u times",
         next_stats.write_timestamp2);

   /* 四条视频命令的入口只对视频命缓冲有意义：3D 缓冲上不转发、不记录 */
   const VkVideoBeginCodingInfoKHR begin_info_video = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_BEGIN_CODING_INFO_KHR,
   };
   const VkVideoCodingControlInfoKHR control_info = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_CODING_CONTROL_INFO_KHR,
   };
   const VkVideoEndCodingInfoKHR end_info_video = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_END_CODING_INFO_KHR,
   };
   const VkVideoDecodeInfoKHR decode_info = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_INFO_KHR,
   };

   offline->dev.vk.dispatch_table.CmdBeginVideoCodingKHR(handle,
                                                         &begin_info_video);
   offline->dev.vk.dispatch_table.CmdControlVideoCodingKHR(handle,
                                                           &control_info);
   offline->dev.vk.dispatch_table.CmdEndVideoCodingKHR(handle, &end_info_video);
   offline->dev.vk.dispatch_table.CmdDecodeVideoKHR(handle, &decode_info);

   /* 装层之后分派表里的名称确实是我们的入口 */
   CHECK(offline->dev.vk.dispatch_table.CmdDecodeVideoKHR ==
            panvk_video_CmdDecodeVideoKHR,
         "the device table does not point at panvk_video_CmdDecodeVideoKHR");

   env_fini();
   /* 拆层恢复原值 */
   CHECK(offline->dev.vk.dispatch_table.CmdPipelineBarrier2 ==
            fake_next_CmdPipelineBarrier2,
         "uninstall does not restore CmdPipelineBarrier2");
}

/* ------------------------------------------------------------------ */
/* 用例 6：没有视频族时不装层                                          */
/* ------------------------------------------------------------------ */

static void
test_no_video_queue(void)
{
   env_init(false);

   const float priority = 1.0f;
   const VkDeviceQueueCreateInfo queue_info = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = PANVK_QUEUE_FAMILY_GPU,
      .queueCount = 1,
      .pQueuePriorities = &priority,
   };
   const VkDeviceCreateInfo create_info = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &queue_info,
   };

   VkResult result = panvk_video_layer_install(&offline->dev.vk, &create_info);
   CHECK(result == VK_SUCCESS, "install without a video queue returns %d",
         (int)result);
   CHECK(offline->dev.vk.dispatch_table.CmdPipelineBarrier2 ==
            fake_next_CmdPipelineBarrier2,
         "install without a video queue changed the dispatch table");
   CHECK(offline->dev.vk.dispatch_table.CmdDecodeVideoKHR == NULL,
         "install without a video queue fills CmdDecodeVideoKHR");

   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 7：时间戳只写一行、不记录                                      */
/* ------------------------------------------------------------------ */

static FILE *cap_file;
static int cap_saved_fd = -1;
static char cap_buf[8192];

static void
cap_begin(void)
{
   fflush(stderr);
   cap_saved_fd = _dup(_fileno(stderr));
   cap_file = tmpfile();
   if (cap_file == NULL || cap_saved_fd < 0) {
      printf("log capture setup failed\n");
      exit(1);
   }
   _dup2(_fileno(cap_file), _fileno(stderr));
}

static const char *
cap_end(void)
{
   fflush(stderr);
   _dup2(cap_saved_fd, _fileno(stderr));
   _close(cap_saved_fd);
   cap_saved_fd = -1;

   fseek(cap_file, 0, SEEK_SET);
   const size_t n = fread(cap_buf, 1, sizeof(cap_buf) - 1, cap_file);
   cap_buf[n] = 0;
   fclose(cap_file);
   cap_file = NULL;

   return cap_buf;
}

static unsigned
count_of(const char *hay, const char *needle)
{
   unsigned count = 0;

   while ((hay = strstr(hay, needle)) != NULL) {
      count++;
      hay += strlen(needle);
   }

   return count;
}

static void
test_timestamp(void)
{
   env_init(true);

   struct panvk_cmd_pool *pool =
      pool_create(PANVK_QUEUE_FAMILY_VIDEO_DECODE);
   VkCommandBuffer handle =
      command_buffer_allocate(pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
   struct panvk_video_cmd_buffer *cmd = video_cmd(handle);

   command_buffer_begin(handle);

   cap_begin();
   offline->dev.vk.dispatch_table.CmdWriteTimestamp2(
      handle, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
      (VkQueryPool)(uintptr_t)0x9000, 4);
   const char *log = cap_end();

   CHECK(count_of(log, "timestampValidBits") == 1,
         "the timestamp line appears %u times, want 1",
         count_of(log, "timestampValidBits"));
   CHECK(count_of(log, "writes nothing") == 1,
         "the timestamp message appears %u times", count_of(log, "writes nothing"));
   CHECK(cmd->records.count == 0,
         "the timestamp record count is %u, want 0", cmd->records.count);
   CHECK(next_stats.write_timestamp2 == 0,
         "the video timestamp forwarded to the next layer");

   command_buffer_end(handle);
   panvk_DestroyCommandPool(device_handle(),
                            panvk_cmd_pool_to_handle(pool), NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 8：不合格的两类原因各写第一次日志                              */
/* ------------------------------------------------------------------ */

static void
test_unqualified_reasons(void)
{
   env_init(true);

   struct panvk_cmd_pool *pool =
      pool_create(PANVK_QUEUE_FAMILY_VIDEO_DECODE);
   VkCommandBuffer handle =
      command_buffer_allocate(pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
   struct panvk_video_cmd_buffer *cmd = video_cmd(handle);

   const VkVideoPictureResourceInfoKHR dst_picture = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR,
      .codedExtent = { 320, 240 },
   };
   const VkVideoDecodeInfoKHR decode_info = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_INFO_KHR,
      .srcBuffer = (VkBuffer)(uintptr_t)0x6000,
      .srcBufferRange = 4096,
      .dstPictureResource = dst_picture,
   };

   command_buffer_begin(handle);

   /* 1. 编码范围之外：这一类的第一次写全文 */
   cap_begin();
   offline->dev.vk.dispatch_table.CmdDecodeVideoKHR(handle, &decode_info);
   const char *log = cap_end();
   CHECK(count_of(log, "outside a video coding scope") == 1,
         "the no-coding-scope line appears %u times, want 1",
         count_of(log, "outside a video coding scope"));

   /* 2. 同一原因第二次：不再写 */
   cap_begin();
   offline->dev.vk.dispatch_table.CmdDecodeVideoKHR(handle, &decode_info);
   log = cap_end();
   CHECK(count_of(log, "outside a video coding scope") == 0,
         "the no-coding-scope line appears again (%u times, want 0)",
         count_of(log, "outside a video coding scope"));

   /* 3. 进入编码范围后再解一帧：另一类的第一次仍要写全文。修之前它与第 1 步共用
    * 一个计数位，这一行会被抑制。 */
   const VkVideoBeginCodingInfoKHR begin_info = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_BEGIN_CODING_INFO_KHR,
      .videoSession = (VkVideoSessionKHR)(uintptr_t)0x1000,
   };
   offline->dev.vk.dispatch_table.CmdBeginVideoCodingKHR(handle, &begin_info);

   cap_begin();
   offline->dev.vk.dispatch_table.CmdDecodeVideoKHR(handle, &decode_info);
   log = cap_end();
   CHECK(count_of(log, "no decoder translate") == 1,
         "the no-translate line appears %u times, want 1 (the no-coding-scope "
         "reason shares its counter)", count_of(log, "no decoder translate"));

   /* 两个计数位各自记了一次，记录的 why 与原因相符 */
   CHECK(cmd->diag.count[PANVK_VIDEO_CMD_REASON_NO_CODING_SCOPE] == 2,
         "the no-coding-scope counter is %u, want 2",
         cmd->diag.count[PANVK_VIDEO_CMD_REASON_NO_CODING_SCOPE]);
   CHECK(cmd->diag.count[PANVK_VIDEO_CMD_REASON_NO_TRANSLATE] == 1,
         "the no-translate counter is %u, want 1",
         cmd->diag.count[PANVK_VIDEO_CMD_REASON_NO_TRANSLATE]);
   CHECK(cmd->diag.unqualified == 3, "the unqualified count is %u, want 3",
         cmd->diag.unqualified);

   struct panvk_video_cmd_record *record = cmd->records.head;
   CHECK(record != NULL &&
            ((struct panvk_video_cmd_decode *)
                panvk_video_cmd_record_payload(record))->unqualified &&
            strstr(((struct panvk_video_cmd_decode *)
                       panvk_video_cmd_record_payload(record))->why,
                   "outside a video coding scope") != NULL,
         "the first decode record is not the no-coding-scope one");
   record = record != NULL ? record->next : NULL; /* 第二次无编码范围 */
   record = record != NULL ? record->next : NULL; /* BEGIN_CODING */
   record = record != NULL ? record->next : NULL; /* 编码范围里的那一次解码 */
   if (record != NULL) {
      struct panvk_video_cmd_decode *decode =
         panvk_video_cmd_record_payload(record);
      CHECK(decode->unqualified &&
               strstr(decode->why, "no decoder translate") != NULL,
            "the in-scope decode reason is \"%s\"", decode->why);
   }

   const VkVideoEndCodingInfoKHR end_info = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_END_CODING_INFO_KHR,
   };
   offline->dev.vk.dispatch_table.CmdEndVideoCodingKHR(handle, &end_info);
   command_buffer_end(handle);

   panvk_DestroyCommandPool(device_handle(),
                            panvk_cmd_pool_to_handle(pool), NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 9：视频队列上的二级命令缓冲                                    */
/* ------------------------------------------------------------------ */

/* CTS 的 video.synchronization2.<codec>.basic.event.
 * multi_secondary_command_buffer_device_only 在**视频队列**上录两个二级（一个
 * vkCmdSetEvent2、一个 vkCmdWaitEvents2），再由一个主的 vkCmdExecuteCommands 执行，
 * 提交到视频队列。用例的注释写着二级不适用于视频队列，但这一条没有被排除（同一个
 * group 里另外三条都按 !videoCodecOperationFlags 排除了）。
 *
 * 入口层原先没装 vkCmdExecuteCommands：它落到 3D 的一侧，那里把视频命令缓冲按
 * panvk_cmd_buffer 读，读到的字段其实是记录链表与码率期望值，照这个调用序列在板上
 * 当场崩。本用例按同一次序走一遍：主的记录里应当出现二级的两条（先 set 后 wait），
 * 二级本身不变、可以再执行一次；3D 的主仍然转到下一层。 */
static void
test_execute_commands(void)
{
   env_init(true);

   struct panvk_cmd_pool *pool =
      pool_create(PANVK_QUEUE_FAMILY_VIDEO_DECODE);
   VkCommandBuffer primary =
      command_buffer_allocate(pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
   VkCommandBuffer sec_set =
      command_buffer_allocate(pool, VK_COMMAND_BUFFER_LEVEL_SECONDARY);
   VkCommandBuffer sec_wait =
      command_buffer_allocate(pool, VK_COMMAND_BUFFER_LEVEL_SECONDARY);

   const VkEvent event = (VkEvent)(uintptr_t)0x5150;
   const VkDependencyInfo dep = {
      .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
   };

   command_buffer_begin(sec_set);
   offline->dev.vk.dispatch_table.CmdSetEvent2(sec_set, event, &dep);
   command_buffer_end(sec_set);

   command_buffer_begin(sec_wait);
   offline->dev.vk.dispatch_table.CmdWaitEvents2(sec_wait, 1u, &event, &dep);
   command_buffer_end(sec_wait);

   CHECK(video_cmd(sec_set)->records.count == 1,
         "the set secondary records %u commands, want 1",
         video_cmd(sec_set)->records.count);
   CHECK(video_cmd(sec_wait)->records.count == 1,
         "the wait secondary records %u commands, want 1",
         video_cmd(sec_wait)->records.count);

   const VkCommandBuffer secondaries[2] = {sec_set, sec_wait};

   command_buffer_begin(primary);
   offline->dev.vk.dispatch_table.CmdExecuteCommands(primary, 2u, secondaries);
   command_buffer_end(primary);

   /* 主的执行不经过下一层（3D 的一侧） */
   CHECK(next_stats.execute_commands == 0,
         "the video primary forwards vkCmdExecuteCommands to the next table "
         "(%u calls), want none", next_stats.execute_commands);

   struct panvk_video_cmd_buffer *cmd = video_cmd(primary);
   CHECK(cmd->records.count == 2,
         "the primary holds %u records after vkCmdExecuteCommands, want 2",
         cmd->records.count);

   const struct panvk_video_cmd_record *record = cmd->records.head;
   CHECK(record != NULL && record->kind == PANVK_VIDEO_CMD_SET_EVENT,
         "the first expanded record is kind %u, want SET_EVENT",
         record != NULL ? record->kind : UINT32_MAX);
   if (record != NULL && record->kind == PANVK_VIDEO_CMD_SET_EVENT) {
      const struct panvk_video_cmd_set_event *set =
         panvk_video_cmd_record_payload(record);
      CHECK(set->event == event, "the expanded SET_EVENT carries event %p",
            (const void *)set->event);
   }

   record = record != NULL ? record->next : NULL;
   CHECK(record != NULL && record->kind == PANVK_VIDEO_CMD_WAIT_EVENTS,
         "the second expanded record is kind %u, want WAIT_EVENTS",
         record != NULL ? record->kind : UINT32_MAX);
   if (record != NULL && record->kind == PANVK_VIDEO_CMD_WAIT_EVENTS) {
      const struct panvk_video_cmd_wait_events *wait =
         panvk_video_cmd_record_payload(record);
      CHECK(wait->event_count == 1 && wait->events[0] == event,
            "the expanded WAIT_EVENTS carries %u event(s), first %p",
            wait->event_count, (const void *)wait->events[0]);
   }
   CHECK(record != NULL && record->next == NULL,
         "the primary holds a record past the two expanded ones");

   /* 次级自己不变：再执行一次仍然接到末尾（规范允许同一个次级被执行多次）。主的
    * 再录制按运行时的规则清掉上一次的记录，因此这一次只有二级的一条。 */
   command_buffer_begin(primary);
   offline->dev.vk.dispatch_table.CmdExecuteCommands(primary, 1u, &sec_wait);
   command_buffer_end(primary);
   CHECK(cmd->records.count == 1,
         "the second execution leaves %u records, want 1", cmd->records.count);
   CHECK(video_cmd(sec_wait)->records.count == 1,
         "the executed secondary keeps %u records, want 1",
         video_cmd(sec_wait)->records.count);

   /* 不是次级的一条（这里拿主的当次级）被跳过，只记一次原因 */
   command_buffer_begin(primary);
   offline->dev.vk.dispatch_table.CmdExecuteCommands(primary, 1u, &primary);
   command_buffer_end(primary);
   CHECK(cmd->records.count == 0, "the skipped command buffer adds %u records",
         cmd->records.count);
   CHECK(cmd->diag.count[PANVK_VIDEO_CMD_REASON_EXECUTE_BUFFER] == 1,
         "the skip reason counts %u, want 1",
         cmd->diag.count[PANVK_VIDEO_CMD_REASON_EXECUTE_BUFFER]);

   /* 3D 的主：原样转到下一层 */
   struct vk_command_buffer *fake = fake_3d_command_buffer();
   offline->dev.vk.dispatch_table.CmdExecuteCommands((VkCommandBuffer)fake, 2u,
                                                     secondaries);
   CHECK(next_stats.execute_commands == 1,
         "a 3D primary forwards vkCmdExecuteCommands %u time(s), want 1",
         next_stats.execute_commands);
   CHECK(next_stats.last_execute_count == 2,
         "the forwarded call carries %u command buffers, want 2",
         next_stats.last_execute_count);
   vk_object_base_finish(&fake->base);

   panvk_DestroyCommandPool(device_handle(),
                            panvk_cmd_pool_to_handle(pool), NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* main                                                                */
/* ------------------------------------------------------------------ */

int
main(void)
{
   offline = calloc(1, sizeof(*offline));

   if (offline == NULL) {
      printf("FAIL: cannot allocate the offline device\n");
      return 1;
   }

   glsl_type_singleton_init_or_ref();

   test_pool_ops();
   test_states();
   test_records();
   test_forwarding();
   test_no_video_queue();
   test_timestamp();
   test_unqualified_reasons();
   test_execute_commands();

   free(offline);
   glsl_type_singleton_decref();

   if (failures == 0)
      printf("panvk_video_cmd: all checks passed\n");
   else
      printf("panvk_video_cmd: %d check(s) failed\n", failures);

   return failures ? 1 : 0;
}
