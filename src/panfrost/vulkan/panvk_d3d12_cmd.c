/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-CMD-HOOK
 *
 * D3D12 命令在 PanVK 一侧的表示：命令池的建拆与复位、命令缓冲的取用与结束，
 * 录进命令缓冲的全局屏障、缓冲拷贝、更新与填充（第一组九项），以及查询池的建拆、
 * 主机复位、初始化、写时间戳、查询的开始与结束、结果复制、直接派发与间接派发
 * （第二组），以及供队列一节在提交最前面初始化查询池的一项。绑定
 * 计算着色器要用 struct panvk_shader 的布局，在 panvk_d3d12_cmd_shader.c（按
 * PAN_ARCH 编的那份静态库）。
 *
 * D3D12 的命令分配器对应本节的一个 VkCommandPool：池带
 * VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT，单个命令缓冲由此可以复位，
 * 同一个句柄在池复位之后可以再次取用；拷贝、更新与填充经 PanVK 的 vk_meta 计算
 * 路径录进命令缓冲，屏障是一条 VkMemoryBarrier2。命令缓冲的提交归队列一节
 * （panvk_d3d12_queue.c），本文件不提交。
 *
 * 池、命令缓冲与查询池的句柄按不透明指针传，调用方不读它们的字段。阶段与访问
 * 掩码是 64 位值，取值等于 VkPipelineStageFlagBits2 与 VkAccessFlagBits2 的
 * 对应位，按原样交给 Vulkan；D3D12 一侧的常量（d3d12_cmd_rules.h）与本节的
 * 相等由 d3d12_cmd_panvk.c 的编译期断言核对。
 *
 * 声明、调用规则与所有权在 panvk_d3d12.h（模块文档
 * rk3588gpu-win/docs/d3d12/backend/internal-api/ 与 rk3588gpu-win/docs/d3d12/commands/cmdbuf-hook/）。
 * 本文件只被 D3D12 驱动编译（src/panfrost/d3d12/meson.build 的一份静态库），
 * Vulkan 驱动那一档的编译单元与产物不因本文件改变。
 */

#include <inttypes.h>

#include "util/u_atomic.h"
#include "util/u_math.h"

#include "vk_alloc.h"
#include "vk_log.h"

#include "panvk_d3d12.h"

#include "panvk_device.h"
#include "panvk_macros.h"

#ifdef PAN_WDDM

/* 每项是一个只写第一次的原因，之后只计数：同一原因重复出现时日志不被同样的
 * 行占满。计数走原子加：录制中的命令列表可能从多个线程调到这里。 */
enum panvk_d3d12_cmd_log_reason {
   PANVK_D3D12_CMD_LOG_POOL_CREATE_PARAMS = 0,
   PANVK_D3D12_CMD_LOG_POOL_RESET_PARAMS,
   PANVK_D3D12_CMD_LOG_POOL_RESET_FAIL,
   PANVK_D3D12_CMD_LOG_ACQUIRE_PARAMS,
   PANVK_D3D12_CMD_LOG_END_PARAMS,
   PANVK_D3D12_CMD_LOG_END_FAIL,
   PANVK_D3D12_CMD_LOG_BARRIER_PARAMS,
   PANVK_D3D12_CMD_LOG_COPY_PARAMS,
   PANVK_D3D12_CMD_LOG_UPDATE_PARAMS,
   PANVK_D3D12_CMD_LOG_FILL_PARAMS,
   PANVK_D3D12_CMD_LOG_QUERY_POOL_CREATE_PARAMS,
   PANVK_D3D12_CMD_LOG_QUERY_POOL_CREATE_FAIL,
   PANVK_D3D12_CMD_LOG_QUERY_POOL_TYPE,
   PANVK_D3D12_CMD_LOG_QUERY_POOL_STATISTICS,
   PANVK_D3D12_CMD_LOG_QUERY_POOL_NO_STATS_FEATURE,
   PANVK_D3D12_CMD_LOG_QUERY_POOL_XFB_FEATURE,
   /* 网格图元查询与任务、网格调用数的统计位要内部逻辑设备启用
    * meshShaderQueries；没有启用时建池被拒（Vulkan 的 VUID 要求，见下面两个分支）。 */
   PANVK_D3D12_CMD_LOG_QUERY_POOL_NO_MESH_QUERY_FEATURE,
   PANVK_D3D12_CMD_LOG_QUERY_POOL_RESET_PARAMS,
   PANVK_D3D12_CMD_LOG_INIT_POOL_PARAMS,
   PANVK_D3D12_CMD_LOG_INIT_POOL_XFB,
   PANVK_D3D12_CMD_LOG_WRITE_TS_PARAMS,
   PANVK_D3D12_CMD_LOG_BEGIN_QUERY_PARAMS,
   PANVK_D3D12_CMD_LOG_END_QUERY_PARAMS,
   PANVK_D3D12_CMD_LOG_QUERY_STREAM,
   PANVK_D3D12_CMD_LOG_COPY_RESULTS_PARAMS,
   PANVK_D3D12_CMD_LOG_COPY_RESULTS_STRIDE,
   PANVK_D3D12_CMD_LOG_DISPATCH_PARAMS,
   PANVK_D3D12_CMD_LOG_DISPATCH_INDIRECT_PARAMS,
   PANVK_D3D12_CMD_LOG_COUNT,
};

static uint32_t panvk_d3d12_cmd_log_counts[PANVK_D3D12_CMD_LOG_COUNT];

static uint32_t
panvk_d3d12_cmd_log_once(enum panvk_d3d12_cmd_log_reason reason)
{
   return p_atomic_inc_return(&panvk_d3d12_cmd_log_counts[reason]) == 1;
}

/* 一个 D3D12 命令分配器在 PanVK 一侧的全部对象。字段只在建拆与取用时由本模块
 * 读写；D3D12 前端把它当不透明指针。命令缓冲不复结构，句柄就是 VkCommandBuffer
 * 本身，取用之后由调用方保存与复用。 */
struct panvk_d3d12_cmd_pool {
   struct panvk_device *device;
   VkCommandPool pool;
};

/* 变换反馈的流数：Vulkan 的 maxTransformFeedbackStreams 不小于 4，D3D12 的流数也是
 * 4，流输出统计查询的流号取 0～3。 */
#define PANVK_D3D12_QUERY_STREAM_COUNT 4u

/* 一个 D3D12 查询堆在 PanVK 一侧的对象：记下逻辑设备，销毁无需调用方再交一次
 * 设备；记下建池时交给 Vulkan 的查询类型、查询个数与统计位，初始化整池与复制
 * 结果按类型分支。D3D12 的查询堆按 Vulkan 的查询类型分五路：TIMESTAMP 与
 * COPY_QUEUE_TIMESTAMP 用 VK_QUERY_TYPE_TIMESTAMP，OCCLUSION（同时给
 * OCCLUSION 与 BINARY_OCCLUSION 两种查询用）用 VK_QUERY_TYPE_OCCLUSION，
 * 两类管线统计堆用 VK_QUERY_TYPE_PIPELINE_STATISTICS，流输出统计堆用
 * VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT，管线统计 1 的网格图元池用
 * VK_QUERY_TYPE_MESH_PRIMITIVES_GENERATED_EXT。
 *
 * 类型不向 PanVK 的池对象回读：本文件所在的静态库编译时不带 PAN_ARCH，
 * panvk_query_pool.h 无法包含。这里的值与 CreateQueryPool 收到的是同一份。 */
struct panvk_d3d12_cmd_query_pool {
   struct panvk_device *device;
   VkQueryPool pool;
   uint32_t count;
   VkQueryType query_type;
   VkQueryPipelineStatisticFlags statistics;
};

/* 池里一项结果的字节数：时间戳与遮挡、网格图元生成一项一个 64 位值；流输出统计
 * 一项两个 64 位值（写进缓冲的图元数与需要的图元数，与
 * D3D12DDI_QUERY_DATA_SO_STATISTICS 的两个 UINT64 同一次序）；管线统计一项是启用的
 * 统计位个数乘以 8（11 位全开时 88 字节，管线统计 1 的 13 位时 104 字节，前 11 个
 * 字段与 D3D12_QUERY_DATA_PIPELINE_STATISTICS 等大）。 */
static uint64_t
panvk_d3d12_cmd_query_item_size(
   const struct panvk_d3d12_cmd_query_pool *query_pool)
{
   switch (query_pool->query_type) {
   case VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT:
      return 2u * 8u;
   case VK_QUERY_TYPE_PIPELINE_STATISTICS:
      return (uint64_t)util_bitcount(query_pool->statistics) * 8u;
   default:
      return 8u;
   }
}

VkResult
panvk_d3d12_internal_cmd_pool_create(struct panvk_device *device,
                                     void **out_pool)
{
   const VkCommandPoolCreateInfo pool_info = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      /* 复用句柄与复位都要把单个命令缓冲退回初始状态，这一位是前置条件。 */
      .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
      .queueFamilyIndex = PANVK_QUEUE_FAMILY_GPU,
   };
   struct panvk_d3d12_cmd_pool *cmd_pool;
   VkCommandPool vk_pool = VK_NULL_HANDLE;
   VkResult result;

   if (out_pool != NULL)
      *out_pool = NULL;

   if (device == NULL || out_pool == NULL) {
      if (panvk_d3d12_cmd_log_once(PANVK_D3D12_CMD_LOG_POOL_CREATE_PARAMS))
         mesa_loge("panvk_d3d12: command pool create rejected: logical device "
                   "is %s, out_pool is %s",
                   device == NULL ? "NULL" : "valid",
                   out_pool == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   result = device->vk.dispatch_table.CreateCommandPool(
      panvk_device_to_handle(device), &pool_info, NULL, &vk_pool);
   if (result != VK_SUCCESS) {
      mesa_loge("panvk_d3d12: command pool create failed (VkResult %d), no "
                "object was built",
                (int)result);
      return result;
   }

   cmd_pool = vk_zalloc(&device->vk.alloc, sizeof(*cmd_pool), 8,
                        VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);
   if (cmd_pool == NULL) {
      mesa_loge("panvk_d3d12: command pool create: no host memory for the pool "
                "object, destroying the VkCommandPool");
      device->vk.dispatch_table.DestroyCommandPool(
         panvk_device_to_handle(device), vk_pool, NULL);
      return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);
   }

   cmd_pool->device = device;
   cmd_pool->pool = vk_pool;

   *out_pool = cmd_pool;
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_pool_reset(struct panvk_device *device, void *pool)
{
   struct panvk_d3d12_cmd_pool *cmd_pool = pool;
   VkResult result;

   if (device == NULL || cmd_pool == NULL) {
      if (panvk_d3d12_cmd_log_once(PANVK_D3D12_CMD_LOG_POOL_RESET_PARAMS))
         mesa_loge("panvk_d3d12: command pool reset rejected: logical device "
                   "is %s, command pool is %s",
                   device == NULL ? "NULL" : "valid",
                   cmd_pool == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 复用检查（ISS-VK-CMD-GFX-T560 的一次性探针，只计数、不改行为）：复位之前比较
    * 池里每个提交过的命令缓冲最后一次提交是否已在 GPU 上执行完，见
    * panvk_d3d12_queue.c 的"复用检查"一节。 */
   panvk_d3d12_internal_queue_reuse_check(device, cmd_pool->pool);

   /* flags 0：池里的命令缓冲与资源一并退回初始状态，CS 流块由 PanVK 池的
    * cs_bo_pool 复用。 */
   result = device->vk.dispatch_table.ResetCommandPool(
      panvk_device_to_handle(device), cmd_pool->pool, 0);
   if (result != VK_SUCCESS) {
      if (panvk_d3d12_cmd_log_once(PANVK_D3D12_CMD_LOG_POOL_RESET_FAIL))
         mesa_loge("panvk_d3d12: command pool %p: reset failed (VkResult %d)",
                   pool, (int)result);
      return result;
   }
   return VK_SUCCESS;
}

void
panvk_d3d12_internal_cmd_pool_destroy(struct panvk_device *device, void *pool)
{
   struct panvk_d3d12_cmd_pool *cmd_pool = pool;

   if (cmd_pool == NULL)
      return;

   /* 设备取池里记下的那一个：拆池不依赖调用方再交一次设备。销毁池连带收回
    * 池里的全部命令缓冲。 */
   device = cmd_pool->device;
   /* 复用检查的记录随池删掉，不比较（句柄之后可能被新池复用）。 */
   panvk_d3d12_internal_queue_reuse_forget(cmd_pool->pool);
   device->vk.dispatch_table.DestroyCommandPool(
      panvk_device_to_handle(device), cmd_pool->pool, NULL);
   vk_free(&device->vk.alloc, cmd_pool);
}

VkResult
panvk_d3d12_internal_cmdbuf_acquire(struct panvk_device *device, void *pool,
                                    void *reuse, void **out_cmdbuf)
{
   struct panvk_d3d12_cmd_pool *cmd_pool = pool;
   const VkCommandBufferBeginInfo begin_info = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      /* 标志为 0：不设 ONE_TIME_SUBMIT（已关闭的列表可以多次执行），不设
       * SIMULTANEOUS_USE（D3D12 不允许同一张列表并发执行）。 */
      .flags = 0,
   };
   VkCommandBuffer cmdbuf = VK_NULL_HANDLE;
   VkResult result;

   if (out_cmdbuf != NULL)
      *out_cmdbuf = NULL;

   if (device == NULL || cmd_pool == NULL || out_cmdbuf == NULL) {
      if (panvk_d3d12_cmd_log_once(PANVK_D3D12_CMD_LOG_ACQUIRE_PARAMS))
         mesa_loge("panvk_d3d12: command buffer acquire rejected: logical "
                   "device is %s, command pool is %s, out_cmdbuf is %s",
                   device == NULL ? "NULL" : "valid",
                   cmd_pool == NULL ? "NULL" : "valid",
                   out_cmdbuf == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (reuse != NULL) {
      /* 复用句柄：先退回初始状态再开始录制。句柄须是本池交出的、已经结束录制
       * 或者池已复位的；这一记账归调用方。 */
      cmdbuf = (VkCommandBuffer)reuse;
      result = device->vk.dispatch_table.ResetCommandBuffer(cmdbuf, 0);
      if (result != VK_SUCCESS) {
         mesa_loge("panvk_d3d12: command buffer acquire: reusing handle %p "
                   "failed (VkResult %d)",
                   reuse, (int)result);
         return result;
      }
   } else {
      const VkCommandBufferAllocateInfo alloc_info = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
         .commandPool = cmd_pool->pool,
         .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
         .commandBufferCount = 1,
      };

      result = device->vk.dispatch_table.AllocateCommandBuffers(
         panvk_device_to_handle(device), &alloc_info, &cmdbuf);
      if (result != VK_SUCCESS) {
         mesa_loge("panvk_d3d12: command pool %p: allocating a command buffer "
                   "failed (VkResult %d)",
                   pool, (int)result);
         return result;
      }
   }

   result = device->vk.dispatch_table.BeginCommandBuffer(cmdbuf, &begin_info);
   if (result != VK_SUCCESS) {
      mesa_loge("panvk_d3d12: command buffer %p: begin failed (VkResult %d)",
                (void *)cmdbuf, (int)result);
      if (reuse == NULL) {
         /* 新取的命令缓冲交回池里，不留半初始状态的对象。 */
         device->vk.dispatch_table.FreeCommandBuffers(
            panvk_device_to_handle(device), cmd_pool->pool, 1, &cmdbuf);
      }
      return result;
   }

   *out_cmdbuf = cmdbuf;
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmdbuf_end(struct panvk_device *device, void *cmdbuf)
{
   VkResult result;

   if (device == NULL || cmdbuf == NULL) {
      if (panvk_d3d12_cmd_log_once(PANVK_D3D12_CMD_LOG_END_PARAMS))
         mesa_loge("panvk_d3d12: command buffer end rejected: logical device "
                   "is %s, command buffer is %s",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   result = device->vk.dispatch_table.EndCommandBuffer(
      (VkCommandBuffer)cmdbuf);
   if (result != VK_SUCCESS) {
      if (panvk_d3d12_cmd_log_once(PANVK_D3D12_CMD_LOG_END_FAIL))
         mesa_loge("panvk_d3d12: command buffer %p: end failed (VkResult %d)",
                   cmdbuf, (int)result);
      return result;
   }
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_barrier(struct panvk_device *device, void *cmdbuf,
                                 uint64_t src_stages, uint64_t src_access,
                                 uint64_t dst_stages, uint64_t dst_access)
{
   const VkMemoryBarrier2 barrier = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
      .srcStageMask = src_stages,
      .srcAccessMask = src_access,
      .dstStageMask = dst_stages,
      .dstAccessMask = dst_access,
   };
   const VkDependencyInfo dep_info = {
      .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
      .memoryBarrierCount = 1,
      .pMemoryBarriers = &barrier,
   };

   if (device == NULL || cmdbuf == NULL) {
      if (panvk_d3d12_cmd_log_once(PANVK_D3D12_CMD_LOG_BARRIER_PARAMS))
         mesa_loge("panvk_d3d12: command barrier rejected: logical device is "
                   "%s, command buffer is %s, src stages 0x%" PRIx64
                   ", dst stages 0x%" PRIx64,
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid", src_stages, dst_stages);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 一条全局内存屏障：掩码与 Vulkan 的位逐位相同，按原样交。 */
   device->vk.dispatch_table.CmdPipelineBarrier2((VkCommandBuffer)cmdbuf,
                                                 &dep_info);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_copy_buffer(struct panvk_device *device, void *cmdbuf,
                                     VkBuffer dst_buffer, uint64_t dst_offset,
                                     VkBuffer src_buffer, uint64_t src_offset,
                                     uint64_t size)
{
   const VkBufferCopy2 region = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_COPY_2,
      .srcOffset = src_offset,
      .dstOffset = dst_offset,
      .size = size,
   };
   const VkCopyBufferInfo2 copy_info = {
      .sType = VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2,
      .srcBuffer = src_buffer,
      .dstBuffer = dst_buffer,
      .regionCount = 1,
      .pRegions = &region,
   };

   if (device == NULL || cmdbuf == NULL || dst_buffer == VK_NULL_HANDLE ||
       src_buffer == VK_NULL_HANDLE || size == 0) {
      if (panvk_d3d12_cmd_log_once(PANVK_D3D12_CMD_LOG_COPY_PARAMS))
         mesa_loge("panvk_d3d12: command buffer copy rejected: logical device "
                   "is %s, command buffer is %s, dst buffer is %s, src buffer "
                   "is %s, dst offset 0x%" PRIx64 ", src offset 0x%" PRIx64
                   ", size 0x%" PRIx64 "; the call needs non-null objects and a "
                   "non-zero size",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid",
                   dst_buffer == VK_NULL_HANDLE ? "NULL" : "valid",
                   src_buffer == VK_NULL_HANDLE ? "NULL" : "valid",
                   dst_offset, src_offset, size);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   device->vk.dispatch_table.CmdCopyBuffer2((VkCommandBuffer)cmdbuf,
                                           &copy_info);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_update_buffer(struct panvk_device *device,
                                       void *cmdbuf, VkBuffer buffer,
                                       uint64_t offset, uint64_t size,
                                       const void *data)
{
   if (device == NULL || cmdbuf == NULL || buffer == VK_NULL_HANDLE ||
       data == NULL || size == 0 || size > 65536 || (offset & 3) != 0 ||
       (size & 3) != 0) {
      if (panvk_d3d12_cmd_log_once(PANVK_D3D12_CMD_LOG_UPDATE_PARAMS))
         mesa_loge("panvk_d3d12: command buffer update rejected: logical "
                   "device is %s, command buffer is %s, buffer is %s, data is "
                   "%s, offset 0x%" PRIx64 ", size 0x%" PRIx64 "; the call "
                   "needs non-null objects, a non-zero size of at most 65536 "
                   "and 4-byte alignment",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid",
                   buffer == VK_NULL_HANDLE ? "NULL" : "valid",
                   data == NULL ? "NULL" : "valid", offset, size);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   device->vk.dispatch_table.CmdUpdateBuffer((VkCommandBuffer)cmdbuf, buffer,
                                             offset, size, data);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_fill_buffer(struct panvk_device *device, void *cmdbuf,
                                     VkBuffer buffer, uint64_t offset,
                                     uint64_t size, uint32_t value)
{
   if (device == NULL || cmdbuf == NULL || buffer == VK_NULL_HANDLE ||
       size == 0 || (offset & 3) != 0 || (size & 3) != 0) {
      if (panvk_d3d12_cmd_log_once(PANVK_D3D12_CMD_LOG_FILL_PARAMS))
         mesa_loge("panvk_d3d12: command buffer fill rejected: logical device "
                   "is %s, command buffer is %s, buffer is %s, offset 0x%"
                   PRIx64 ", size 0x%" PRIx64 ", value 0x%" PRIx32 "; the call "
                   "needs non-null objects, a non-zero 4-byte aligned size and "
                   "a 4-byte aligned offset",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid",
                   buffer == VK_NULL_HANDLE ? "NULL" : "valid", offset, size,
                   value);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   device->vk.dispatch_table.CmdFillBuffer((VkCommandBuffer)cmdbuf, buffer,
                                           offset, size, value);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_query_pool_create(struct panvk_device *device,
                                       VkQueryType query_type, uint32_t count,
                                       VkQueryPipelineStatisticFlags statistics,
                                       void **out_pool)
{
   /* 池的查询类型按 D3D12 的堆类型给：时间戳两类堆用 TIMESTAMP，遮挡堆用
    * OCCLUSION，两类管线统计堆用 PIPELINE_STATISTICS，统计位是这条 D3D12 查询
    * 要计的分项；管线统计 1 的堆另建一个 MESH_PRIMITIVES_GENERATED_EXT 的池（网格
    * 图元在 Vulkan 里不是管线统计的一位）。后两种池要任务与网格特性
    * （任务与网格调用数的统计位要 meshShaderQueries，网格图元查询同样要它）。
    * flags 0。建池时不复位（这里没有可提交的队列）：第一次被提交引用时，队列一节
    * 在那一批最前面调 panvk_d3d12_internal_cmd_init_query_pool 整池初始化；之后
    * 单个查询的复位由写时间戳、开始查询与主机复位三个入口录。 */
   const VkQueryPoolCreateInfo pool_info = {
      .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
      .queryType = query_type,
      .queryCount = count,
      .pipelineStatistics = statistics,
   };
   struct panvk_d3d12_cmd_query_pool *query_pool;
   VkQueryPool vk_pool = VK_NULL_HANDLE;
   VkResult result;

   if (out_pool != NULL)
      *out_pool = NULL;

   if (device == NULL || out_pool == NULL || count == 0) {
      if (panvk_d3d12_cmd_log_once(
             PANVK_D3D12_CMD_LOG_QUERY_POOL_CREATE_PARAMS))
         mesa_loge("panvk_d3d12: query pool create rejected: logical device "
                   "is %s, out_pool is %s, query type %d, count %u, "
                   "statistics 0x%x",
                   device == NULL ? "NULL" : "valid",
                   out_pool == NULL ? "NULL" : "valid", (int)query_type, count,
                   (unsigned)statistics);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 统计位只给统计池用，其余类型必须为 0：Vulkan 对非统计池要求它为 0
    * （VUID-VkQueryPoolCreateInfo-queryType-00791）。 */
   switch (query_type) {
   case VK_QUERY_TYPE_TIMESTAMP:
   case VK_QUERY_TYPE_OCCLUSION:
      if (statistics != 0) {
         if (panvk_d3d12_cmd_log_once(
                PANVK_D3D12_CMD_LOG_QUERY_POOL_STATISTICS))
            mesa_loge("panvk_d3d12: query pool create rejected: query type %d "
                      "takes no pipeline statistics, statistics 0x%x given; "
                      "no pool was built",
                      (int)query_type, (unsigned)statistics);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
      break;
   case VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT:
      if (statistics != 0) {
         if (panvk_d3d12_cmd_log_once(
                PANVK_D3D12_CMD_LOG_QUERY_POOL_STATISTICS))
            mesa_loge("panvk_d3d12: query pool create rejected: query type %d "
                      "takes no pipeline statistics, statistics 0x%x given; "
                      "no pool was built",
                      (int)query_type, (unsigned)statistics);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
      /* 流输出统计要两项能力：绑定的变换反馈特性与查询属性（Vulkan 的
       * VUID-vkCmdBeginQuery-queryType-02328）。前者由启用表给出，后者由物理
       * 设备的报告给出；二者缺一时池建了也用不了。 */
      if (!device->vk.enabled_features.transformFeedback ||
          !device->vk.physical->properties.transformFeedbackQueries) {
         if (panvk_d3d12_cmd_log_once(
                PANVK_D3D12_CMD_LOG_QUERY_POOL_XFB_FEATURE))
            mesa_loge("panvk_d3d12: query pool create rejected: stream output "
                      "statistics need transformFeedback and "
                      "transformFeedbackQueries (logical device %p, "
                      "transformFeedback %u, transformFeedbackQueries %u); no "
                      "pool was built",
                      (void *)device,
                      (unsigned)device->vk.enabled_features.transformFeedback,
                      (unsigned)device->vk.physical->properties
                         .transformFeedbackQueries);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
      break;
   case VK_QUERY_TYPE_PIPELINE_STATISTICS:
      if (statistics == 0) {
         if (panvk_d3d12_cmd_log_once(
                PANVK_D3D12_CMD_LOG_QUERY_POOL_STATISTICS))
            mesa_loge("panvk_d3d12: query pool create rejected: query type "
                      "pipeline statistics needs at least one statistic bit, "
                      "statistics 0x%x given; no pool was built",
                      (unsigned)statistics);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
      /* PanVK 没有这个特性时不建统计池：片元调用计数那条降低与统计计数的写都按
       * 它编进着色器，没有启用时统计计数没有地方写。 */
      if (!device->vk.enabled_features.pipelineStatisticsQuery) {
         if (panvk_d3d12_cmd_log_once(
                PANVK_D3D12_CMD_LOG_QUERY_POOL_NO_STATS_FEATURE))
            mesa_loge("panvk_d3d12: query pool create rejected: the internal "
                      "logical device does not enable pipelineStatisticsQuery "
                      "(logical device %p, count %u, statistics 0x%x); no pool "
                      "was built",
                      (void *)device, count, (unsigned)statistics);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
      /* 任务与网格调用数的两位是 VK_EXT_mesh_shader 的统计位，要内部逻辑设备启用
       * meshShaderQueries（VUID-VkQueryPoolCreateInfo-meshShaderQueries-07069
       * [参考: ext-src/vulkan-docs/chapters/queries.adoc:154-160]）：没有启用时
       * 建出的池子写不了这两项，按不合法请求拒掉。 */
      if ((statistics & (VK_QUERY_PIPELINE_STATISTIC_TASK_SHADER_INVOCATIONS_BIT_EXT |
                         VK_QUERY_PIPELINE_STATISTIC_MESH_SHADER_INVOCATIONS_BIT_EXT)) !=
             0 &&
          !device->vk.enabled_features.meshShaderQueries) {
         if (panvk_d3d12_cmd_log_once(
                PANVK_D3D12_CMD_LOG_QUERY_POOL_NO_MESH_QUERY_FEATURE))
            mesa_loge("panvk_d3d12: query pool create rejected: statistics 0x%x "
                      "asks for the task and mesh shader invocation counters, "
                      "but the internal logical device does not enable "
                      "meshShaderQueries (logical device %p, count %u); no pool "
                      "was built",
                      (unsigned)statistics, (void *)device, count);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
      break;
   case VK_QUERY_TYPE_MESH_PRIMITIVES_GENERATED_EXT:
      if (statistics != 0) {
         if (panvk_d3d12_cmd_log_once(
                PANVK_D3D12_CMD_LOG_QUERY_POOL_STATISTICS))
            mesa_loge("panvk_d3d12: query pool create rejected: query type %d "
                      "takes no pipeline statistics, statistics 0x%x given; "
                      "no pool was built",
                      (int)query_type, (unsigned)statistics);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
      /* 网格图元生成查询同样要 meshShaderQueries
       * （VUID-VkQueryPoolCreateInfo-meshShaderQueries-07068
       * [参考: ext-src/vulkan-docs/chapters/queries.adoc:150-153]）：没有启用时
       * 按不合法请求拒掉，前端据此把网格图元一项按 0 解析。 */
      if (!device->vk.enabled_features.meshShaderQueries) {
         if (panvk_d3d12_cmd_log_once(
                PANVK_D3D12_CMD_LOG_QUERY_POOL_NO_MESH_QUERY_FEATURE))
            mesa_loge("panvk_d3d12: query pool create rejected: query type "
                      "mesh primitives generated needs meshShaderQueries, the "
                      "internal logical device does not enable it (logical "
                      "device %p, count %u); no pool was built",
                      (void *)device, count);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
      break;
   default:
      if (panvk_d3d12_cmd_log_once(PANVK_D3D12_CMD_LOG_QUERY_POOL_TYPE))
         mesa_loge("panvk_d3d12: query pool create rejected: query type %d is "
                   "not one of timestamp, occlusion, pipeline statistics, "
                   "transform feedback and mesh primitives generated (count %u, "
                   "statistics 0x%x); no pool was built",
                   (int)query_type, count, (unsigned)statistics);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   result = device->vk.dispatch_table.CreateQueryPool(
      panvk_device_to_handle(device), &pool_info, NULL, &vk_pool);
   if (result != VK_SUCCESS) {
      if (panvk_d3d12_cmd_log_once(PANVK_D3D12_CMD_LOG_QUERY_POOL_CREATE_FAIL))
         mesa_loge("panvk_d3d12: query pool create failed (VkResult %d, "
                   "query type %d, count %u), no object was built",
                   (int)result, (int)query_type, count);
      return result;
   }

   query_pool = vk_zalloc(&device->vk.alloc, sizeof(*query_pool), 8,
                          VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);
   if (query_pool == NULL) {
      mesa_loge("panvk_d3d12: query pool create: no host memory for the pool "
                "object, destroying the VkQueryPool (query type %d, count %u)",
                (int)query_type, count);
      device->vk.dispatch_table.DestroyQueryPool(
         panvk_device_to_handle(device), vk_pool, NULL);
      return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);
   }

   query_pool->device = device;
   query_pool->pool = vk_pool;
   query_pool->count = count;
   query_pool->query_type = query_type;
   query_pool->statistics = statistics;

   *out_pool = query_pool;
   return VK_SUCCESS;
}

void
panvk_d3d12_internal_query_pool_destroy(struct panvk_device *device,
                                        void *pool)
{
   struct panvk_d3d12_cmd_query_pool *query_pool = pool;

   if (query_pool == NULL)
      return;

   /* 设备取池里记下的那一个，拆池不依赖调用方再交一次设备。 */
   device = query_pool->device;
   device->vk.dispatch_table.DestroyQueryPool(
      panvk_device_to_handle(device), query_pool->pool, NULL);
   vk_free(&device->vk.alloc, query_pool);
}

VkResult
panvk_d3d12_internal_query_pool_reset(struct panvk_device *device, void *pool,
                                      uint32_t first, uint32_t count)
{
   struct panvk_d3d12_cmd_query_pool *query_pool = pool;

   if (device == NULL || query_pool == NULL) {
      if (panvk_d3d12_cmd_log_once(
             PANVK_D3D12_CMD_LOG_QUERY_POOL_RESET_PARAMS))
         mesa_loge("panvk_d3d12: query pool reset rejected: logical device is "
                   "%s, query pool is %s, first %u, count %u",
                   device == NULL ? "NULL" : "valid",
                   query_pool == NULL ? "NULL" : "valid", first, count);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 主机上的复位：Vulkan 的 vkResetQueryPool 要求设备启用 hostQueryReset
    * （VUID-vkResetQueryPool-None-02665），内部逻辑设备按物理设备的报告启用它。
    * 这几个下标上不能还有执行中或等待解析的查询，那一条由调用方按堆的记账保证。 */
   device->vk.dispatch_table.ResetQueryPool(panvk_device_to_handle(device),
                                            query_pool->pool, first, count);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_init_query_pool(struct panvk_device *device,
                                         void *cmdbuf, void *pool)
{
   struct panvk_d3d12_cmd_query_pool *query_pool = pool;

   if (device == NULL || cmdbuf == NULL || query_pool == NULL) {
      if (panvk_d3d12_cmd_log_once(PANVK_D3D12_CMD_LOG_INIT_POOL_PARAMS))
         mesa_loge("panvk_d3d12: query pool init rejected: logical device is "
                   "%s, command buffer is %s, query pool is %s",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid",
                   query_pool == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 照 vkd3d-proton 的 d3d12_command_queue_init_query_heap
    * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:25117-25146]：整池复位后
    * 按池的类型逐下标写一次。时间戳池逐下标写一次时间戳，遮挡、统计与网格图元
    * 生成池逐下标空开空关一次（控制位 0）。复位对之后引用同一查询的命令定义执行
    * 依赖（[参考: ext-src/vulkan-docs/chapters/queries.adoc:608-620]），本批随后
    * 的 EndQuery 再复位、再写同一下标按提交次序排在这里之后。时间戳的阶段取
    * TOP_OF_PIPE 而不是参考的 NONE：PanVK 的 CmdWriteTimestamp2 断言阶段恰好
    * 一位（csf/panvk_vX_cmd_query.c 的 vk_stage_to_timestamp_subqueue_mask）。
    *
    * 流输出统计池不进这里：它的两个报告由绘制路径按流号累加，开始时清零，没有可
    * 空开空关的计数器；池由主机复位（panvk_d3d12_internal_query_pool_reset），
    * 背后的缓冲也不经首次提交初始化。 */
   if (query_pool->query_type == VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT) {
      if (panvk_d3d12_cmd_log_once(PANVK_D3D12_CMD_LOG_INIT_POOL_XFB))
         mesa_loge("panvk_d3d12: query pool init rejected: command buffer %p, "
                   "stream output statistics pool %p (count %u) is reset on the "
                   "host and takes no first-submission initialization",
                   cmdbuf, pool, query_pool->count);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   device->vk.dispatch_table.CmdResetQueryPool((VkCommandBuffer)cmdbuf,
                                               query_pool->pool, 0,
                                               query_pool->count);
   for (uint32_t i = 0; i < query_pool->count; i++) {
      switch (query_pool->query_type) {
      case VK_QUERY_TYPE_TIMESTAMP:
         device->vk.dispatch_table.CmdWriteTimestamp2(
            (VkCommandBuffer)cmdbuf, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
            query_pool->pool, i);
         break;
      case VK_QUERY_TYPE_OCCLUSION:
      case VK_QUERY_TYPE_PIPELINE_STATISTICS:
      /* 网格图元生成查询与遮挡、统计一样，空开空关一次之后从未开始过的下标读到
       * 的是可用的 0（前端把管线统计 1 的网格图元池也放进初始化名单）。 */
      case VK_QUERY_TYPE_MESH_PRIMITIVES_GENERATED_EXT:
         device->vk.dispatch_table.CmdBeginQuery((VkCommandBuffer)cmdbuf,
                                                query_pool->pool, i, 0);
         device->vk.dispatch_table.CmdEndQuery((VkCommandBuffer)cmdbuf,
                                              query_pool->pool, i);
         break;
      default:
         /* 建池入口只收上面四种类型，走到这里说明池不是本入口建的。 */
         UNREACHABLE("unsupported query pool type");
      }
   }
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_write_timestamp(struct panvk_device *device,
                                         void *cmdbuf, void *pool,
                                         uint32_t index)
{
   struct panvk_d3d12_cmd_query_pool *query_pool = pool;

   if (device == NULL || cmdbuf == NULL || query_pool == NULL) {
      if (panvk_d3d12_cmd_log_once(PANVK_D3D12_CMD_LOG_WRITE_TS_PARAMS))
         mesa_loge("panvk_d3d12: write timestamp rejected: logical device is "
                   "%s, command buffer is %s, query pool is %s, index %u",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid",
                   query_pool == NULL ? "NULL" : "valid", index);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 先复位这一个查询再写：D3D12 的时间戳没有单独的 Begin/Reset，写之前把
    * 这一个查询退回可用状态。阶段取 ALL_COMMANDS：之前已录的命令全部完成
    * 之后盖时间戳，照 vkd3d-proton 对 D3D12 EndQuery 的做法。 */
   device->vk.dispatch_table.CmdResetQueryPool((VkCommandBuffer)cmdbuf,
                                               query_pool->pool, index, 1);
   device->vk.dispatch_table.CmdWriteTimestamp2(
      (VkCommandBuffer)cmdbuf, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
      query_pool->pool, index);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_begin_query(struct panvk_device *device, void *cmdbuf,
                                     void *pool, uint32_t index, bool precise,
                                     bool reset, uint32_t stream)
{
   struct panvk_d3d12_cmd_query_pool *query_pool = pool;
   const bool xfb =
      query_pool != NULL &&
      query_pool->query_type == VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT;
   VkQueryControlFlags flags = 0;

   if (device == NULL || cmdbuf == NULL || query_pool == NULL) {
      if (panvk_d3d12_cmd_log_once(PANVK_D3D12_CMD_LOG_BEGIN_QUERY_PARAMS))
         mesa_loge("panvk_d3d12: begin query rejected: logical device is %s, "
                   "command buffer is %s, query pool is %s, index %u, precise "
                   "%d, reset %d, stream %u",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid",
                   query_pool == NULL ? "NULL" : "valid", index, (int)precise,
                   (int)reset, stream);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 流号只有流输出统计用：它按流分开累加，取 0～3（Vulkan 的
    * maxTransformFeedbackStreams，D3D12 的流数也是 4）；其余池按规范必须是 0
    * （VUID-vkCmdBeginQueryIndexedEXT-queryType-06692）。 */
   if (xfb ? stream >= PANVK_D3D12_QUERY_STREAM_COUNT : stream != 0) {
      if (panvk_d3d12_cmd_log_once(PANVK_D3D12_CMD_LOG_QUERY_STREAM))
         mesa_loge("panvk_d3d12: begin query rejected: query type %d took "
                   "stream %u (index %u, command buffer %p); stream output "
                   "statistics take 0 to %u, the other types only 0",
                   (int)query_pool->query_type, stream, index, (void *)cmdbuf,
                   (unsigned)(PANVK_D3D12_QUERY_STREAM_COUNT - 1));
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* reset 为真时先复位这一个查询再开始：管线统计在渲染通道外开始，命令缓冲里
    * 的复位可以落在通道外，照 cmd_write_timestamp 的"先复位这一个再写"；遮挡的
    * 一段可能在渲染通道内开始，那时命令缓冲里的复位不合法，调用方传假，靠命令池
    * 在主机上复位自己的查询池（d3d12_cmd_pool.c）。 */
   if (reset) {
      device->vk.dispatch_table.CmdResetQueryPool((VkCommandBuffer)cmdbuf,
                                                  query_pool->pool, index, 1);
   }

   /* 精确位只对遮挡查询有意义；PanVK 按它把遮挡计数换成逐个样本计数
    * （MALI_OCCLUSION_MODE_COUNTER，csf/panvk_vX_cmd_query.c 的
    * panvk_cmd_begin_occlusion_query），并要求设备启用 occlusionQueryPrecise。 */
   if (precise)
      flags |= VK_QUERY_CONTROL_PRECISE_BIT;

   if (xfb) {
      /* 流输出统计带流号开始：PanVK 按 index 记下该流的报告地址，绘制时累加。 */
      device->vk.dispatch_table.CmdBeginQueryIndexedEXT(
         (VkCommandBuffer)cmdbuf, query_pool->pool, index, flags, stream);
   } else {
      device->vk.dispatch_table.CmdBeginQuery((VkCommandBuffer)cmdbuf,
                                             query_pool->pool, index, flags);
   }
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_end_query(struct panvk_device *device, void *cmdbuf,
                                   void *pool, uint32_t index, uint32_t stream)
{
   struct panvk_d3d12_cmd_query_pool *query_pool = pool;
   const bool xfb =
      query_pool != NULL &&
      query_pool->query_type == VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT;

   if (device == NULL || cmdbuf == NULL || query_pool == NULL) {
      if (panvk_d3d12_cmd_log_once(PANVK_D3D12_CMD_LOG_END_QUERY_PARAMS))
         mesa_loge("panvk_d3d12: end query rejected: logical device is %s, "
                   "command buffer is %s, query pool is %s, index %u, stream %u",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid",
                   query_pool == NULL ? "NULL" : "valid", index, stream);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (xfb ? stream >= PANVK_D3D12_QUERY_STREAM_COUNT : stream != 0) {
      if (panvk_d3d12_cmd_log_once(PANVK_D3D12_CMD_LOG_QUERY_STREAM))
         mesa_loge("panvk_d3d12: end query rejected: query type %d took "
                   "stream %u (index %u, command buffer %p); stream output "
                   "statistics take 0 to %u, the other types only 0",
                   (int)query_pool->query_type, stream, index, (void *)cmdbuf,
                   (unsigned)(PANVK_D3D12_QUERY_STREAM_COUNT - 1));
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (xfb) {
      device->vk.dispatch_table.CmdEndQueryIndexedEXT(
         (VkCommandBuffer)cmdbuf, query_pool->pool, index, stream);
   } else {
      device->vk.dispatch_table.CmdEndQuery((VkCommandBuffer)cmdbuf,
                                           query_pool->pool, index);
   }
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_copy_query_results(struct panvk_device *device,
                                            void *cmdbuf, void *pool,
                                            uint32_t first, uint32_t count,
                                            VkBuffer buffer, uint64_t offset,
                                            uint64_t stride)
{
   struct panvk_d3d12_cmd_query_pool *query_pool = pool;

   if (device == NULL || cmdbuf == NULL || query_pool == NULL ||
       buffer == VK_NULL_HANDLE || count == 0 || (offset & 7) != 0) {
      if (panvk_d3d12_cmd_log_once(PANVK_D3D12_CMD_LOG_COPY_RESULTS_PARAMS))
         mesa_loge("panvk_d3d12: copy query results rejected: logical device "
                   "is %s, command buffer is %s, query pool is %s, buffer is "
                   "%s, first %u, count %u, offset 0x%" PRIx64 ", stride 0x%" PRIx64
                   "; the call needs non-null objects, a non-zero count and "
                   "an 8-byte aligned offset",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid",
                   query_pool == NULL ? "NULL" : "valid",
                   buffer == VK_NULL_HANDLE ? "NULL" : "valid", first, count,
                   offset, stride);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 一项结果的字节数按池的类型算：时间戳与遮挡一项 8 字节；管线统计一项是启用的
    * 统计位个数乘以 8（11 位全开时 88 字节）。步长按 8 字节对齐、不小于这个数：
    * 管线统计 1 的堆用 112 的步长复制，每项只写前 88 字节，多出来的空位不动。 */
   const uint64_t item_size = panvk_d3d12_cmd_query_item_size(query_pool);

   if ((stride & 7) != 0 || stride < item_size) {
      if (panvk_d3d12_cmd_log_once(PANVK_D3D12_CMD_LOG_COPY_RESULTS_STRIDE))
         mesa_loge("panvk_d3d12: copy query results rejected: query type %d, "
                   "first %u, count %u, stride 0x%" PRIx64 " (needs a multiple "
                   "of 8 and at least 0x%" PRIx64 " = one result of this pool)",
                   (int)query_pool->query_type, first, count, stride, item_size);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 每条结果 64 位、等待：D3D12 的解析按调用方给的步长取整段结果，最末一项只
    * 写自己那 8 字节起的一段。带等待复制要求每个下标都已初始化
    * （VUID-vkCmdCopyQueryPoolResults-None-09402）：调用方把堆记进列表，池在第一次
    * 被提交时由队列一节整池初始化，从未写过的下标读到的是初始化时写下的值。
    */
   device->vk.dispatch_table.CmdCopyQueryPoolResults(
      (VkCommandBuffer)cmdbuf, query_pool->pool, first, count, buffer, offset,
      stride, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_dispatch(struct panvk_device *device, void *cmdbuf,
                                  uint32_t x, uint32_t y, uint32_t z)
{
   if (device == NULL || cmdbuf == NULL || x == 0 || y == 0 || z == 0) {
      if (panvk_d3d12_cmd_log_once(PANVK_D3D12_CMD_LOG_DISPATCH_PARAMS))
         mesa_loge("panvk_d3d12: dispatch rejected: logical device is %s, "
                   "command buffer is %s, group counts %ux%ux%u; the call "
                   "needs non-null objects and non-zero group counts",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid", x, y, z);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   device->vk.dispatch_table.CmdDispatch((VkCommandBuffer)cmdbuf, x, y, z);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_dispatch_indirect(struct panvk_device *device,
                                           void *cmdbuf, VkBuffer buffer,
                                           uint64_t offset)
{
   if (device == NULL || cmdbuf == NULL || buffer == VK_NULL_HANDLE ||
       (offset & 3) != 0) {
      if (panvk_d3d12_cmd_log_once(
             PANVK_D3D12_CMD_LOG_DISPATCH_INDIRECT_PARAMS))
         mesa_loge("panvk_d3d12: indirect dispatch rejected: logical device "
                   "is %s, command buffer is %s, buffer is %s, offset 0x%"
                   PRIx64 "; the call needs non-null objects and a 4-byte "
                   "aligned offset",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid",
                   buffer == VK_NULL_HANDLE ? "NULL" : "valid", offset);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   device->vk.dispatch_table.CmdDispatchIndirect((VkCommandBuffer)cmdbuf,
                                                 buffer, offset);
   return VK_SUCCESS;
}

#endif /* PAN_WDDM */
