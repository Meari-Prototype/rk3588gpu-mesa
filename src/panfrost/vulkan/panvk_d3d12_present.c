/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-PRES-DXGI
 *
 * D3D12 的 Blt 在 PanVK 一侧的录制（panvk_d3d12.h 的"呈现"一节）：把调用方
 * 换算好的 VkImageBlit2 区域经分发表录 CmdBlitImage2。D3D12 的 Blt 把一张
 * 图像的矩形画进另一张图像的矩形，尺寸与格式都可以不同，过滤方式取点采样或
 * 线性；尺寸或格式不同的 Blt 交到这一条入口，同尺寸同格式的按纹理拷贝录
 * （模块文档 rk3588gpu-win/docs/d3d12/draw/texture-copy/）。
 *
 * 本文件守录制前拦得住的几条，作为交给 CmdBlitImage2 之前的最后一道防线：对象
 * 与区域数组非空、两端布局是 VK_IMAGE_LAYOUT_GENERAL、每个区域两端的子资源
 * aspect 只有一位且层数非 0（与纹理拷贝共用 panvk_d3d12_subresource_layers_ok）、
 * 子资源的 mip 级与数组层落在图像之内、两端的矩形非空（终点的 x 与 y 大于起点）、
 * z 取 0 与 1 且两个角点落在该 mip 级的尺寸之内（VUID-VkBlitImageInfo2-srcOffset-
 * 00243～00248 与 dstOffset 的同组）、过滤方式只收点采样与线性。尺寸取自
 * vk_image。前端另须核对本文件不核的几条：源与目的是同一图像时区域不重叠、整数
 * 或深度格式只用点采样且两端格式有 BLIT 特性、Rotate 不是 IDENTITY 时拒绝。
 *
 * 其余照收调用方换算好的区域：不合并、不拆分、不插屏障、不建对象。两端布局
 * 一律 VK_IMAGE_LAYOUT_GENERAL，与纹理拷贝三项同一约定（D3D12 的 Blt 不带
 * 布局，资源状态由屏障表达）。
 *
 * 声明、调用规则与所有权在 panvk_d3d12.h（模块文档
 * rk3588gpu-win/docs/d3d12/backend/internal-api/）。本文件只被 D3D12 驱动编译
 * （src/panfrost/d3d12/meson.build 的一份静态库），Vulkan 驱动那一档的编译
 * 单元与产物不因本文件改变。
 */

#include <inttypes.h>
#include <string.h>

#include "util/u_atomic.h"

#include "vk_command_buffer.h"
#include "vk_image.h"
#include "vk_log.h"

#include "panvk_d3d12.h"

#include "panvk_device.h"
#include "panvk_macros.h"

#ifdef PAN_WDDM

/* 每项是一个只写第一次的原因，之后只计数：同一原因重复出现时日志不被同样的
 * 行占满。计数走原子加：录制中的命令列表可能从多个线程调到这里。 */
enum panvk_d3d12_present_log_reason {
   PANVK_D3D12_PRESENT_LOG_BLIT_PARAMS = 0,
   PANVK_D3D12_PRESENT_LOG_BLIT_HANDLES,
   PANVK_D3D12_PRESENT_LOG_BLIT_LAYOUT,
   PANVK_D3D12_PRESENT_LOG_BLIT_REGIONS,
   PANVK_D3D12_PRESENT_LOG_BLIT_SUBRESOURCE,
   PANVK_D3D12_PRESENT_LOG_BLIT_RANGE,
   PANVK_D3D12_PRESENT_LOG_BLIT_RECT,
   PANVK_D3D12_PRESENT_LOG_BLIT_FILTER,
   PANVK_D3D12_PRESENT_LOG_COUNT,
};

static uint32_t panvk_d3d12_present_log_counts[PANVK_D3D12_PRESENT_LOG_COUNT];

static uint32_t
panvk_d3d12_present_log_once(enum panvk_d3d12_present_log_reason reason)
{
   return p_atomic_inc_return(&panvk_d3d12_present_log_counts[reason]) == 1;
}

/* 两端布局只有一种：D3D12 的 Blt 不带布局，PanVK 也不按布局做转换，布局只供
 * 运行时的有效性核对（panvk_d3d12.h"呈现"一节的调用规则）。 */
#define PANVK_D3D12_BLIT_IMAGE_LAYOUT VK_IMAGE_LAYOUT_GENERAL

/* 一处不合法的区域与它的类别。子资源与两端的矩形各算一类：原因分别只写第一
 * 次，取值不同时也各写一次。 */
enum panvk_d3d12_present_blit_bad {
   PANVK_D3D12_PRESENT_BLIT_OK = 0,
   PANVK_D3D12_PRESENT_BLIT_SUBRESOURCE,
   PANVK_D3D12_PRESENT_BLIT_SRC_RANGE,
   PANVK_D3D12_PRESENT_BLIT_DST_RANGE,
   PANVK_D3D12_PRESENT_BLIT_SRC_RECT,
   PANVK_D3D12_PRESENT_BLIT_DST_RECT,
};

/* 子资源的 mip 级与数组层落在图像之内（VkBlitImageInfo2 的 srcSubresource 与
 * dstSubresource 两组 mipLevel、baseArrayLayer 与 layerCount 的有效用法）。 */
static bool
panvk_d3d12_present_range_ok(const struct vk_image *image,
                             const VkImageSubresourceLayers *sub)
{
   return sub->mipLevel < image->mip_levels &&
          sub->baseArrayLayer < image->array_layers &&
          sub->layerCount <= image->array_layers - sub->baseArrayLayer;
}

/* 一个矩形合法：终点的 x 与 y 都大于起点（矩形的宽与高非 0），两个角点都落在
 * 该 mip 级的尺寸之内，z 取 0 与 1（D3D12 的 Blt 是二维的，一次只画一层）。 */
static bool
panvk_d3d12_present_rect_ok(const VkOffset3D rect[2], VkExtent3D extent)
{
   return rect[0].x >= 0 && rect[0].y >= 0 && rect[1].x > rect[0].x &&
          rect[1].y > rect[0].y && (uint32_t)rect[1].x <= extent.width &&
          (uint32_t)rect[1].y <= extent.height && rect[0].z == 0 &&
          rect[1].z == 1;
}

/* 找第一处不合法的区域：两端的子资源按共用核对、再按图像的 mip 级与层数核，
 * 两端的矩形按上一条核。返回区域下标，全部合法时回 count；类别经 out_bad
 * 交回。 */
static uint32_t
panvk_d3d12_present_bad_region(const struct vk_image *src_image,
                               const struct vk_image *dst_image, uint32_t count,
                               const VkImageBlit2 *regions,
                               enum panvk_d3d12_present_blit_bad *out_bad)
{
   for (uint32_t i = 0; i < count; i++) {
      const VkImageSubresourceLayers *src = &regions[i].srcSubresource;
      const VkImageSubresourceLayers *dst = &regions[i].dstSubresource;

      if (!panvk_d3d12_subresource_layers_ok(src) ||
          !panvk_d3d12_subresource_layers_ok(dst)) {
         *out_bad = PANVK_D3D12_PRESENT_BLIT_SUBRESOURCE;
         return i;
      }

      if (!panvk_d3d12_present_range_ok(src_image, src)) {
         *out_bad = PANVK_D3D12_PRESENT_BLIT_SRC_RANGE;
         return i;
      }

      if (!panvk_d3d12_present_range_ok(dst_image, dst)) {
         *out_bad = PANVK_D3D12_PRESENT_BLIT_DST_RANGE;
         return i;
      }

      if (!panvk_d3d12_present_rect_ok(
             regions[i].srcOffsets,
             vk_image_mip_level_extent(src_image, src->mipLevel))) {
         *out_bad = PANVK_D3D12_PRESENT_BLIT_SRC_RECT;
         return i;
      }

      if (!panvk_d3d12_present_rect_ok(
             regions[i].dstOffsets,
             vk_image_mip_level_extent(dst_image, dst->mipLevel))) {
         *out_bad = PANVK_D3D12_PRESENT_BLIT_DST_RECT;
         return i;
      }
   }

   *out_bad = PANVK_D3D12_PRESENT_BLIT_OK;
   return count;
}

VkResult
panvk_d3d12_internal_cmd_blit_image(struct panvk_device *device, void *cmdbuf,
                                    const VkBlitImageInfo2 *info)
{
   if (device == NULL || cmdbuf == NULL || info == NULL) {
      if (panvk_d3d12_present_log_once(PANVK_D3D12_PRESENT_LOG_BLIT_PARAMS))
         mesa_loge("panvk_d3d12: blit rejected: logical device is %s, command "
                   "buffer is %s, blit info is %s",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid",
                   info == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (info->srcImage == VK_NULL_HANDLE || info->dstImage == VK_NULL_HANDLE) {
      if (panvk_d3d12_present_log_once(PANVK_D3D12_PRESENT_LOG_BLIT_HANDLES))
         mesa_loge("panvk_d3d12: blit rejected: source image is 0x%" PRIx64
                   ", destination image is 0x%" PRIx64,
                   (uint64_t)info->srcImage, (uint64_t)info->dstImage);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (info->srcImageLayout != PANVK_D3D12_BLIT_IMAGE_LAYOUT ||
       info->dstImageLayout != PANVK_D3D12_BLIT_IMAGE_LAYOUT) {
      if (panvk_d3d12_present_log_once(PANVK_D3D12_PRESENT_LOG_BLIT_LAYOUT))
         mesa_loge("panvk_d3d12: blit rejected: source image layout is %d, "
                   "destination image layout is %d, both layouts have to be "
                   "%d (VK_IMAGE_LAYOUT_GENERAL)",
                   (int)info->srcImageLayout, (int)info->dstImageLayout,
                   (int)PANVK_D3D12_BLIT_IMAGE_LAYOUT);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (info->regionCount == 0 || info->pRegions == NULL) {
      if (panvk_d3d12_present_log_once(PANVK_D3D12_PRESENT_LOG_BLIT_REGIONS))
         mesa_loge("panvk_d3d12: blit rejected: %u region(s), region array is "
                   "%s; the call needs at least one region",
                   info->regionCount,
                   info->pRegions == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   {
      VK_FROM_HANDLE(vk_image, src_image, info->srcImage);
      VK_FROM_HANDLE(vk_image, dst_image, info->dstImage);
      enum panvk_d3d12_present_blit_bad bad = PANVK_D3D12_PRESENT_BLIT_OK;
      uint32_t at = panvk_d3d12_present_bad_region(
         src_image, dst_image, info->regionCount, info->pRegions, &bad);

      if (at < info->regionCount) {
         if (bad == PANVK_D3D12_PRESENT_BLIT_SRC_RANGE ||
             bad == PANVK_D3D12_PRESENT_BLIT_DST_RANGE) {
            bool is_src = bad == PANVK_D3D12_PRESENT_BLIT_SRC_RANGE;
            const struct vk_image *image = is_src ? src_image : dst_image;
            const VkImageSubresourceLayers *sub =
               is_src ? &info->pRegions[at].srcSubresource
                      : &info->pRegions[at].dstSubresource;

            if (panvk_d3d12_present_log_once(
                   PANVK_D3D12_PRESENT_LOG_BLIT_RANGE))
               mesa_loge("panvk_d3d12: blit rejected: region %u has %s mip "
                         "level %u and layers %u to %u; the image has %u mip "
                         "level(s) and %u layer(s)",
                         at, is_src ? "source" : "destination", sub->mipLevel,
                         sub->baseArrayLayer,
                         sub->baseArrayLayer + sub->layerCount - 1,
                         image->mip_levels, image->array_layers);
         } else if (bad == PANVK_D3D12_PRESENT_BLIT_SUBRESOURCE) {
            if (panvk_d3d12_present_log_once(
                   PANVK_D3D12_PRESENT_LOG_BLIT_SUBRESOURCE))
               mesa_loge("panvk_d3d12: blit rejected: region %u has source "
                         "aspect mask 0x%x with layer count %u and destination "
                         "aspect mask 0x%x with layer count %u; every "
                         "subresource needs exactly one aspect bit and a "
                         "non-zero layer count",
                         at, info->pRegions[at].srcSubresource.aspectMask,
                         info->pRegions[at].srcSubresource.layerCount,
                         info->pRegions[at].dstSubresource.aspectMask,
                         info->pRegions[at].dstSubresource.layerCount);
         } else {
            const VkImageBlit2 *region = &info->pRegions[at];
            bool is_src = bad == PANVK_D3D12_PRESENT_BLIT_SRC_RECT;
            const VkOffset3D *rect =
               is_src ? region->srcOffsets : region->dstOffsets;
            VkExtent3D extent = vk_image_mip_level_extent(
               is_src ? src_image : dst_image,
               is_src ? region->srcSubresource.mipLevel
                      : region->dstSubresource.mipLevel);

            if (panvk_d3d12_present_log_once(
                   PANVK_D3D12_PRESENT_LOG_BLIT_RECT))
               mesa_loge("panvk_d3d12: blit rejected: region %u has %s rect "
                         "(%d, %d, %d) to (%d, %d, %d) on a %ux%u mip level; "
                         "the rect needs the second corner beyond the first in "
                         "x and y, both corners inside the mip level and z "
                         "from 0 to 1",
                         at, is_src ? "source" : "destination", rect[0].x,
                         rect[0].y, rect[0].z, rect[1].x, rect[1].y, rect[1].z,
                         extent.width, extent.height);
         }
         return VK_ERROR_INITIALIZATION_FAILED;
      }
   }

   if (info->filter != VK_FILTER_NEAREST && info->filter != VK_FILTER_LINEAR) {
      if (panvk_d3d12_present_log_once(PANVK_D3D12_PRESENT_LOG_BLIT_FILTER))
         mesa_loge("panvk_d3d12: blit rejected: filter %d; the filter has to be "
                   "VK_FILTER_NEAREST (0) or VK_FILTER_LINEAR (1)",
                   (int)info->filter);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   device->vk.dispatch_table.CmdBlitImage2((VkCommandBuffer)cmdbuf, info);
   return VK_SUCCESS;
}

#endif /* PAN_WDDM */
