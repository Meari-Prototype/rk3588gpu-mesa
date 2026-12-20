/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：VK-CMD-RAYQ、D12-ADV-RT
 */

/* PanVK 的不透明度微图（VK_EXT_opacity_micromap）对象与命令。
 *
 * 格式见 bvh/pan_omm.h（64 字节头 + 逐项描述 + 按"细分级 × 格式"分组的数据区）。
 * 本文件实现：
 *   - 对象：vkCreateMicromapEXT / vkDestroyMicromapEXT。微贴图建在应用给的 VkBuffer
 *     的一段上，对象只记 buffer、offset、size 与 type，设备地址按这三项求。
 *   - 预建大小：vkGetMicromapBuildSizesEXT 按使用直方图算（含草稿区的 26 个组
 *     计数器），纯计算在 panvk_micromap.h。
 *   - 构建与拷贝：保存与恢复计算状态之后调用 panvk_micromap.c 的按地址入口
 *     （vkCmdBuildMicromapsEXT、克隆/压缩、序列化/反序列化），D3D12 前端直接调
 *     同一组入口。设计与不共享的查询写入见下。
 *   - 属性查询：vkCmdWriteMicromapsPropertiesEXT 从头部搬压缩后大小或序列化大小到
 *     查询池，写法照加速结构的四种属性查询（csf/panvk_vX_cmd_query.c）。字段偏移
 *     取 panvk_micromap.h 的 panvk_omm_query_field_offset。
 *   - 兼容性：vkGetDeviceMicromapCompatibilityEXT 核对序列化头的两段 UUID。
 *
 * 主机端命令（vkBuildMicromapsEXT、vkCopyMicromapEXT 等）不实现：特性
 * micromapHostCommands 报假，入口不注册（设计"不做与去向"表）。捕获重放同样不报，
 * vkCreateMicromapEXT 不收非零的 deviceAddress。
 *
 * 对象与命令按架构编译；光追只在 v10 及以上打开（panvk_has_ray_tracing），因此
 * 查询池的写入一段只在 PAN_ARCH >= 10 编。
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "util/log.h"
#include "util/macros.h"
#include "util/u_atomic.h"

#include "vk_alloc.h"
#include "vk_common_entrypoints.h"
#include "vk_object.h"

#include "radix_sort/common/vk/barrier.h"

#include "panvk_macros.h"
#include "panvk_buffer.h"
#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_physical_device.h"
#include "panvk_query_pool.h"

/* 本文件用不到 csf/panvk_cmd_buffer.h 里那两个 static 辅助函数，头文件因此在每个
 * 计算架构建一次 -Wunused-function；警告落在头文件上，在本文件包含处关掉。 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "panvk_cmd_buffer.h"
#include "panvk_cmd_meta.h"
#pragma clang diagnostic pop

#include "bvh/pan_omm.h"
#include "panvk_micromap.h"

#if PAN_ARCH >= 10
#include "cs_builder.h"
#endif

#if PAN_ARCH >= 10

/* 对象。buffer、offset 与 size 来自 VkMicromapCreateInfoEXT；type 取
 * VK_MICROMAP_TYPE_OPACITY_MICROMAP_EXT（只支持这一种）。 */
struct panvk_micromap {
   struct vk_object_base base;
   struct vk_buffer *buffer;
   uint64_t offset;
   uint64_t size;
   VkMicromapTypeEXT type;
};

VK_DEFINE_NONDISP_HANDLE_CASTS(panvk_micromap, base, VkMicromapEXT,
                               VK_OBJECT_TYPE_MICROMAP_EXT)

#define PANVK_MICROMAP_ADDR(micromap) \
   vk_buffer_address((micromap)->buffer, (micromap)->offset)

uint64_t
panvk_per_arch(micromap_get_va)(VkMicromapEXT _micromap)
{
   if (_micromap == VK_NULL_HANDLE)
      return 0;

   VK_FROM_HANDLE(panvk_micromap, micromap, _micromap);
   return PANVK_MICROMAP_ADDR(micromap);
}

/* ---- 格式（与 Vulkan 枚举对得上） ---------------------------------------- */

static_assert(PAN_OMM_FORMAT_2_STATE == VK_OPACITY_MICROMAP_FORMAT_2_STATE_EXT,
              "omm two state format id");
static_assert(PAN_OMM_FORMAT_4_STATE == VK_OPACITY_MICROMAP_FORMAT_4_STATE_EXT,
              "omm four state format id");
static_assert(PAN_OMM_FORMAT_VERSION == 1u, "omm compat version");

/* ---- 直方图 -------------------------------------------------------------- */

/* 按 VkMicromapBuildInfoEXT 的使用计数算 26 个组的项数与总项数。多个同组的使用行
 * 相加；越界的细分级或未知格式忽略（合法应用不会给）。 */
static uint32_t
panvk_omm_histogram(const VkMicromapBuildInfoEXT *build_info,
                    uint32_t counts[PAN_OMM_GROUP_COUNT])
{
   uint32_t total = 0;

   memset(counts, 0, sizeof(uint32_t) * PAN_OMM_GROUP_COUNT);

   for (uint32_t i = 0; i < build_info->usageCountsCount; i++) {
      const VkMicromapUsageEXT *usage =
         build_info->pUsageCounts != NULL ? &build_info->pUsageCounts[i]
                                          : build_info->ppUsageCounts[i];
      const uint32_t group =
         pan_omm_group_index(usage->subdivisionLevel, usage->format);

      if (group >= PAN_OMM_GROUP_COUNT)
         continue;

      counts[group] += usage->count;
      total += usage->count;
   }

   return total;
}

/* ---- 入口：对象 ---------------------------------------------------------- */

VKAPI_ATTR VkResult VKAPI_CALL
panvk_per_arch(CreateMicromapEXT)(VkDevice _device,
                                  const VkMicromapCreateInfoEXT *pCreateInfo,
                                  const VkAllocationCallbacks *pAllocator,
                                  VkMicromapEXT *pMicromap)
{
   VK_FROM_HANDLE(panvk_device, device, _device);
   VK_FROM_HANDLE(vk_buffer, buffer, pCreateInfo->buffer);
   struct panvk_micromap *micromap;

   micromap = vk_object_alloc(&device->vk, pAllocator, sizeof(*micromap),
                              VK_OBJECT_TYPE_MICROMAP_EXT);
   if (micromap == NULL)
      return vk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);

   micromap->buffer = buffer;
   micromap->offset = pCreateInfo->offset;
   micromap->size = pCreateInfo->size;
   micromap->type = pCreateInfo->type;

   /* 不报捕获重放：应用给非零地址属于违反 valid usage，按地址对不上拒绝。 */
   if (pCreateInfo->deviceAddress != 0 &&
       PANVK_MICROMAP_ADDR(micromap) != pCreateInfo->deviceAddress) {
      vk_object_free(&device->vk, pAllocator, micromap);
      return vk_error(device, VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS);
   }

   *pMicromap = panvk_micromap_to_handle(micromap);
   return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(DestroyMicromapEXT)(VkDevice _device, VkMicromapEXT micromap,
                                   const VkAllocationCallbacks *pAllocator)
{
   VK_FROM_HANDLE(panvk_device, device, _device);
   VK_FROM_HANDLE(panvk_micromap, m, micromap);

   if (m != NULL)
      vk_object_free(&device->vk, pAllocator, m);
}

/* ---- 入口：预建大小与构建 ------------------------------------------------ */

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(GetMicromapBuildSizesEXT)(
   VkDevice _device, VkAccelerationStructureBuildTypeKHR buildType,
   const VkMicromapBuildInfoEXT *pBuildInfo,
   VkMicromapBuildSizesInfoEXT *pSizeInfo)
{
   uint32_t counts[PAN_OMM_GROUP_COUNT];
   const uint32_t triangle_count = panvk_omm_histogram(pBuildInfo, counts);

   (void)_device;
   (void)buildType;

   pSizeInfo->micromapSize = panvk_omm_get_micromap_size(triangle_count, counts);
   pSizeInfo->buildScratchSize = panvk_omm_get_build_scratch_size();
   /* 本驱动不把微贴图拷进加速结构，底层结构只引用微贴图数组的地址（T84），因此
    * 构建之后不能销毁微贴图。 */
   pSizeInfo->discardable = VK_FALSE;
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdBuildMicromapsEXT)(
   VkCommandBuffer commandBuffer, uint32_t infoCount,
   const VkMicromapBuildInfoEXT *pInfos)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   struct panvk_device *device = to_panvk_device(cmdbuf->vk.base.device);

   if (infoCount == 0)
      return;

   struct panvk_cmd_meta_compute_save_ctx save = {0};
   struct panvk_cmd_meta_cond_render_save cond_save = {0};

   panvk_per_arch(cmd_meta_compute_save)(cmdbuf, &save, &cond_save);

   for (uint32_t i = 0; i < infoCount; i++) {
      const VkMicromapBuildInfoEXT *build_info = &pInfos[i];
      VK_FROM_HANDLE(panvk_micromap, micromap, build_info->dstMicromap);
      uint32_t counts[PAN_OMM_GROUP_COUNT];

      if (micromap == NULL ||
          build_info->type != VK_MICROMAP_TYPE_OPACITY_MICROMAP_EXT)
         continue;

      const uint32_t triangle_count = panvk_omm_histogram(build_info, counts);

      panvk_omm_record_build(
         device, commandBuffer, PANVK_MICROMAP_ADDR(micromap),
         build_info->triangleArray.deviceAddress,
         (uint32_t)build_info->triangleArrayStride,
         build_info->data.deviceAddress, build_info->scratchData.deviceAddress,
         triangle_count, counts);
   }

   panvk_per_arch(cmd_meta_compute_restore)(cmdbuf, &save, &cond_save);
}

/* ---- 入口：拷贝 ---------------------------------------------------------- */

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdCopyMicromapEXT)(VkCommandBuffer commandBuffer,
                                   const VkCopyMicromapInfoEXT *pInfo)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   struct panvk_device *device = to_panvk_device(cmdbuf->vk.base.device);
   VK_FROM_HANDLE(panvk_micromap, src, pInfo->src);
   VK_FROM_HANDLE(panvk_micromap, dst, pInfo->dst);
   struct panvk_cmd_meta_compute_save_ctx save = {0};
   struct panvk_cmd_meta_cond_render_save cond_save = {0};

   if (src == NULL || dst == NULL)
      return;

   panvk_per_arch(cmd_meta_compute_save)(cmdbuf, &save, &cond_save);

   /* 克隆与压缩搬同样的字节：压缩不缩短，目标大小与压缩后大小相同。 */
   panvk_omm_record_copy(device, commandBuffer, PANVK_MICROMAP_ADDR(src),
                         PANVK_MICROMAP_ADDR(dst), src->size);

   panvk_per_arch(cmd_meta_compute_restore)(cmdbuf, &save, &cond_save);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdCopyMicromapToMemoryEXT)(
   VkCommandBuffer commandBuffer, const VkCopyMicromapToMemoryInfoEXT *pInfo)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   struct panvk_device *device = to_panvk_device(cmdbuf->vk.base.device);
   VK_FROM_HANDLE(panvk_micromap, src, pInfo->src);
   struct panvk_cmd_meta_compute_save_ctx save = {0};
   struct panvk_cmd_meta_cond_render_save cond_save = {0};

   if (src == NULL)
      return;

   panvk_per_arch(cmd_meta_compute_save)(cmdbuf, &save, &cond_save);

   panvk_omm_record_serialize(device, commandBuffer, PANVK_MICROMAP_ADDR(src),
                              pInfo->dst.deviceAddress, src->size);

   panvk_per_arch(cmd_meta_compute_restore)(cmdbuf, &save, &cond_save);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdCopyMemoryToMicromapEXT)(
   VkCommandBuffer commandBuffer, const VkCopyMemoryToMicromapInfoEXT *pInfo)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   struct panvk_device *device = to_panvk_device(cmdbuf->vk.base.device);
   VK_FROM_HANDLE(panvk_micromap, dst, pInfo->dst);
   struct panvk_cmd_meta_compute_save_ctx save = {0};
   struct panvk_cmd_meta_cond_render_save cond_save = {0};

   if (dst == NULL)
      return;

   panvk_per_arch(cmd_meta_compute_save)(cmdbuf, &save, &cond_save);

   panvk_omm_record_deserialize(device, commandBuffer, pInfo->src.deviceAddress,
                                PANVK_MICROMAP_ADDR(dst), dst->size);

   panvk_per_arch(cmd_meta_compute_restore)(cmdbuf, &save, &cond_save);
}

/* ---- 入口：属性查询 ------------------------------------------------------ */

/* 两种属性查询从头部搬 8 字节进查询池的报告，报告写完刷缓存、再逐条置可用标志。
 * 写法照 csf/panvk_vX_cmd_query.c 的 CmdWriteAccelerationStructuresPropertiesKHR：
 * 本驱动没有命令处理器搬字的报文，搬字在计算子队列的命令流上用 load/store。 */
VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdWriteMicromapsPropertiesEXT)(
   VkCommandBuffer commandBuffer, uint32_t micromapCount,
   const VkMicromapEXT *pMicromaps, VkQueryType queryType, VkQueryPool queryPool,
   uint32_t firstQuery)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmd, commandBuffer);
   VK_FROM_HANDLE(panvk_query_pool, pool, queryPool);

   if (micromapCount == 0)
      return;

   const uint64_t field_offset = panvk_omm_query_field_offset(queryType);

   assert(field_offset != UINT64_MAX);

   /* 构建与拷贝都是计算作业，等它们写完再搬字。 */
   vk_barrier_compute_w_to_compute_r(commandBuffer);
   panvk_per_arch(cmd_flush_pending_sync)(cmd, PANVK_SUBQUEUE_COMPUTE);

   struct cs_builder *b = panvk_get_cs_builder(cmd, PANVK_SUBQUEUE_COMPUTE);

   struct cs_index src = cs_scratch_reg64(b, 0);
   struct cs_index report = cs_scratch_reg64(b, 2);
   struct cs_index value = cs_scratch_reg64(b, 4);
   struct cs_index syncobj = cs_scratch_reg64(b, 6);
   struct cs_index flush_val = cs_scratch_reg32(b, 8);

   for (uint32_t i = 0; i < micromapCount; i++) {
      VK_FROM_HANDLE(panvk_micromap, micromap, pMicromaps[i]);

      cs_move64_to(b, src, PANVK_MICROMAP_ADDR(micromap) + field_offset);
      cs_move64_to(b, report, panvk_query_report_dev_addr(pool, firstQuery + i));
      cs_load64_to(b, value, src, 0);
      cs_store64(b, value, report, 0);
   }

   cs_flush_stores(b);

   cs_move32_to(b, flush_val, 0);
   cs_flush_caches(b, MALI_CS_FLUSH_MODE_CLEAN, MALI_CS_FLUSH_MODE_CLEAN,
                   MALI_CS_OTHER_FLUSH_MODE_NONE, flush_val,
                   cs_defer(SB_IMM_MASK, SB_ID(DEFERRED_FLUSH)));
   cs_move32_to(b, flush_val, 1);

   for (uint32_t i = 0; i < micromapCount; i++) {
      cs_move64_to(b, syncobj,
                   panvk_query_available_dev_addr(pool, firstQuery + i));
      cs_sync32_set(b, true, MALI_CS_SYNC_SCOPE_CSG, flush_val, syncobj,
                    cs_defer(SB_MASK(DEFERRED_FLUSH), SB_ID(DEFERRED_SYNC)));
   }
}

/* ---- 入口：兼容性 -------------------------------------------------------- */

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(GetDeviceMicromapCompatibilityEXT)(
   VkDevice _device, const VkMicromapVersionInfoEXT *pVersionInfo,
   VkAccelerationStructureCompatibilityKHR *pCompatibility)
{
   VK_FROM_HANDLE(panvk_device, device, _device);
   const uint32_t compat_uuid[4] = {
      0x50414e4du,
      PAN_OMM_FORMAT_VERSION | (PAN_ARCH << 16),
      0,
      0,
   };

   const bool compatible =
      memcmp(pVersionInfo->pVersionData,
             device->vk.physical->properties.driverUUID, VK_UUID_SIZE) == 0 &&
      memcmp(pVersionInfo->pVersionData + VK_UUID_SIZE, compat_uuid,
             VK_UUID_SIZE) == 0;

   *pCompatibility = compatible
                        ? VK_ACCELERATION_STRUCTURE_COMPATIBILITY_COMPATIBLE_KHR
                        : VK_ACCELERATION_STRUCTURE_COMPATIBILITY_INCOMPATIBLE_KHR;
}

#else /* PAN_ARCH < 10 */

/* 光追只在 v10 及以上报（panvk_has_ray_tracing），低于这一档的设备不会走到这些
 * 入口；符号仍要存在，按不支持回答。 */

VKAPI_ATTR VkResult VKAPI_CALL
panvk_per_arch(CreateMicromapEXT)(VkDevice _device,
                                  const VkMicromapCreateInfoEXT *pCreateInfo,
                                  const VkAllocationCallbacks *pAllocator,
                                  VkMicromapEXT *pMicromap)
{
   VK_FROM_HANDLE(panvk_device, device, _device);

   return vk_error(device, VK_ERROR_FEATURE_NOT_PRESENT);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(DestroyMicromapEXT)(VkDevice _device, VkMicromapEXT micromap,
                                   const VkAllocationCallbacks *pAllocator)
{
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(GetMicromapBuildSizesEXT)(
   VkDevice _device, VkAccelerationStructureBuildTypeKHR buildType,
   const VkMicromapBuildInfoEXT *pBuildInfo,
   VkMicromapBuildSizesInfoEXT *pSizeInfo)
{
   memset(pSizeInfo, 0, sizeof(*pSizeInfo));
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdBuildMicromapsEXT)(
   VkCommandBuffer commandBuffer, uint32_t infoCount,
   const VkMicromapBuildInfoEXT *pInfos)
{
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdCopyMicromapEXT)(VkCommandBuffer commandBuffer,
                                   const VkCopyMicromapInfoEXT *pInfo)
{
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdCopyMicromapToMemoryEXT)(
   VkCommandBuffer commandBuffer, const VkCopyMicromapToMemoryInfoEXT *pInfo)
{
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdCopyMemoryToMicromapEXT)(
   VkCommandBuffer commandBuffer, const VkCopyMemoryToMicromapInfoEXT *pInfo)
{
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdWriteMicromapsPropertiesEXT)(
   VkCommandBuffer commandBuffer, uint32_t micromapCount,
   const VkMicromapEXT *pMicromaps, VkQueryType queryType, VkQueryPool queryPool,
   uint32_t firstQuery)
{
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(GetDeviceMicromapCompatibilityEXT)(
   VkDevice _device, const VkMicromapVersionInfoEXT *pVersionInfo,
   VkAccelerationStructureCompatibilityKHR *pCompatibility)
{
   *pCompatibility = VK_ACCELERATION_STRUCTURE_COMPATIBILITY_INCOMPATIBLE_KHR;
}

#endif /* PAN_ARCH >= 10 */
