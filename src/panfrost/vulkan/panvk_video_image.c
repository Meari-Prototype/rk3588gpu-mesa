/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-DEC、VID-VKV-ENC

/*
 * panvk_video_image.c --
 *     视频图像的布局与核对：解码用途的图像（VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR
 *     或 VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR）按公共层的布局排，建图像时算一次、
 *     经 panvk_image.c 的显式布局约束落位，建成后逐平面核对。
 *
 *     布局只有一处公式：公共层 src/rockchip/vcore/VideoFormatLayout.h 的
 *     vfmtComputeD3d12Layout（经 vfmtFillLayout，与 D3D11 的解码布局同一份）。行距
 *     按 256 字节、对齐高度按 64 行、每层亮度后接色度、层按 4096 字节取整。本文件
 *     不另算行距、平面偏移与层距，只把公共层的取值换成 PanVK 的显式布局约束，并在
 *     建成后核对两侧一致。理由：视频单元只认这一种排法，两侧不一致时它会写到别处；
 *     这是驱动内部的不一致，拦在建图像处（与 D3D12 的"建成后核对"同一理由）。
 *
 *     Vulkan 的两种视频格式与公共层的两种格式一一对应：G8_B8R8 2-plane 4:2:0 对应
 *     NV12（平面 R8、R8G8），G10X6 3PACK16 2-plane 4:2:0 对应 P010（平面 R16、
 *     R16G16）。10 位格式在 PanVK 的平面 pipe 格式是 X6R10 与 X6R10X6G10，每像素
 *     字节数与公共层的 2、4 相同，行距因此逐字节一致。
 *
 *     只收二维、1 级 mip、1 采样、4:2:0 的两种格式、宽高为偶数。前三条是规范对
 *     需要 sampler YCbCr 转换的格式的要求（VUID-VkImageCreateInfo-format-06410、
 *     -06411、-06412）；偶数宽高来自公共层 vfmtCheckSize（4:2:0 的宽高须为偶数）：
 *     本硬件只接这一种，公共层的行距按宽度整除 2 算，不收奇数宽高。不合的组合在
 *     建图像入口拒绝并写一行原因（对象、字段与取值），同一原因只写第一次，此后
 *     只计数。
 *
 *     视频缓冲不需要本文件处理：码流由内部 GPU 队列拷进公共层的作业槽，两个最小
 *     对齐都报 1，普通 VkBuffer 即可。
 *
 *     编码 DPB 图像每层是一份重建帧，不按 NV12 的两个平面排（本实现定下的设计第 6
 *     条）：一层里依次是 FBC 头、FBC 体、缩略帧与 H.265 的同位运动矢量，三个大小
 *     由编码库的 venc_h264_layout 与 venc_h265_layout 算，块偏移的算法与 D3D12 的
 *     d3d12_video_enc_recon_layout 相同（体的偏移是头的大小，缩略帧与同位运动矢量
 *     按 4 KiB 取整）。层距是一份重建帧的合计按 64 KiB 取整，图像大小是层距乘层数。
 *     这种图像的用途只有 VIDEO_ENCODE_DPB 一位，profile 列表恰有一个编码 profile。
 *     编码输入（VIDEO_ENCODE_SRC）与解码图像同一布局，用的就是上面的
 *     panvk_video_image_fill_layout。
 */

#include "genxml/gen_macros.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "rockchip/vcore/VideoFormat.h"
#include "rockchip/vcore/VideoFormatLayout.h"

#include "util/log.h"
#include "util/macros.h"
#include "util/u_atomic.h"

#include "vk_util.h"

#include "panvk_image.h"
#include "panvk_video_enc_rules.h"

/*
 * 1. 公共层的格式与布局
 */

/* VkFormat 到公共层格式。只有两种：本硬件的解码输出是 NV12 与 P010 的等价物（设计
 * 第 6 条），两平面格式的平面构成与公共层的每平面描述逐项相同。 */
static const struct VfmtInfo *
panvk_video_image_vfmt_info(VkFormat format)
{
   switch (format) {
   case VK_FORMAT_G8_B8R8_2PLANE_420_UNORM:
      return vfmtGetInfo(DXGIF_NV12);
   case VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16:
      return vfmtGetInfo(DXGIF_P010);
   default:
      return NULL;
   }
}

VkResult
panvk_video_image_fill_layout(VkFormat format, uint32_t width, uint32_t height,
                              uint32_t layers,
                              struct panvk_video_image_layout *out)
{
   const struct VfmtInfo *info = panvk_video_image_vfmt_info(format);
   struct VfmtLayout vfmt;

   memset(out, 0, sizeof(*out));
   if (info == NULL || width == 0 || height == 0 || layers == 0 ||
       info->num_planes > ARRAY_SIZE(out->plane_offset_B))
      return VK_ERROR_FORMAT_NOT_SUPPORTED;

   vfmtComputeD3d12Layout(info, width, height, layers, &vfmt);

   out->valid = true;
   out->plane_count = (uint8_t)info->num_planes;
   out->aligned_height_px = vfmt.aligned_height;
   out->row_pitch_B = vfmt.row_pitch;
   out->slice_size_B = vfmt.slice_size;
   out->array_stride_B = vfmt.array_stride;
   out->total_size_B = vfmt.total_size;
   for (uint8_t plane = 0; plane < out->plane_count; plane++)
      out->plane_offset_B[plane] = vfmt.plane_offset[plane];

   return VK_SUCCESS;
}

/*
 * 1b. 编码 DPB 的重建帧布局
 */

/* 一层里四块的对齐：4 KiB，与 D3D12 的 D3D12_VIDEO_ENC_RECON_ALIGN 同一取值（公共层
 * 把解码的层也按 4096 取整）。 */
#define PANVK_VIDEO_ENC_RECON_ALIGN (UINT64_C(4) * 1024)

static uint64_t
panvk_video_enc_align_up(uint64_t value, uint64_t align)
{
   return (value + align - 1u) / align * align;
}

VkResult
panvk_video_enc_recon_layout(uint32_t codec, uint32_t width, uint32_t height,
                             struct panvk_video_enc_recon_layout *out)
{
   struct panvk_video_enc_recon_layout layout;
   uint32_t stride;
   uint32_t code;

   /* 不受理时不写 *out（全 0）。 */
   memset(out, 0, sizeof(*out));
   memset(&layout, 0, sizeof(layout));

   switch ((enum panvk_video_enc_codec)codec) {
   case PANVK_VIDEO_ENC_CODEC_H264: {
      struct VENC_H264_LAYOUT h264;

      /* 行距不小于宽、按 16 取整（编码库的行距规则，写 0x334、0x338 的那一项）。 */
      stride = (width + VENC_H264_STRIDE_ALIGN - 1u) / VENC_H264_STRIDE_ALIGN *
               VENC_H264_STRIDE_ALIGN;
      /* 三块的大小与 profile 无关（venc_h264_layout 只用 profile 做受理检查，三个
       * profile 的尺寸算法相同），取 High。 */
      code = venc_h264_layout(width, height, VENC_H264_PROFILE_HIGH, stride, &h264,
                              NULL);
      if (code != VENC_H264_LAYOUT_OK)
         return VK_ERROR_FORMAT_NOT_SUPPORTED;

      layout.fbc_header_B = h264.FbcHdrSize;
      layout.fbc_body_B = h264.FbcBdySize;
      layout.thumbnail_B = h264.ThumbSize;
      /* H.264 没有同位运动矢量块。 */
      layout.colocated_mv_B = 0;
      break;
   }
   case PANVK_VIDEO_ENC_CODEC_H265: {
      struct VENC_H265_LAYOUT h265;

      stride = (width + VENC_H265_STRIDE_ALIGN - 1u) / VENC_H265_STRIDE_ALIGN *
               VENC_H265_STRIDE_ALIGN;
      code = venc_h265_layout(width, height, VENC_H265_PROFILE_MAIN, stride, &h265,
                              NULL);
      if (code != VENC_H265_LAYOUT_OK)
         return VK_ERROR_FORMAT_NOT_SUPPORTED;

      layout.fbc_header_B = h265.FbcHdrSize;
      layout.fbc_body_B = h265.FbcBdySize;
      layout.thumbnail_B = h265.ThumbSize;
      layout.colocated_mv_B = h265.CmvSize;
      break;
   }
   default:
      return VK_ERROR_FORMAT_NOT_SUPPORTED;
   }

   /* 体的偏移就是头的大小：编码库按"头的地址加 FbcHdrSize"算体的地址，两者之间不
    * 留空隙。缩略帧与同位运动矢量的起点按 4 KiB 取整，合计末尾按同一对齐补齐。 */
   layout.fbc_header_offset_B = 0;
   layout.fbc_body_offset_B = layout.fbc_header_B;
   layout.thumbnail_offset_B = panvk_video_enc_align_up(
      layout.fbc_body_offset_B + layout.fbc_body_B, PANVK_VIDEO_ENC_RECON_ALIGN);
   layout.colocated_mv_offset_B = panvk_video_enc_align_up(
      layout.thumbnail_offset_B + layout.thumbnail_B, PANVK_VIDEO_ENC_RECON_ALIGN);
   layout.total_B = panvk_video_enc_align_up(
      layout.colocated_mv_offset_B + layout.colocated_mv_B,
      PANVK_VIDEO_ENC_RECON_ALIGN);

   *out = layout;
   return VK_SUCCESS;
}

/*
 * 2. 建图像入口的核对
 */

/* 拒绝原因的分类：同一类只写第一次全文，之后只计数。 */
enum panvk_video_image_reason {
   PANVK_VIDEO_IMAGE_REASON_FORMAT = 0,
   PANVK_VIDEO_IMAGE_REASON_TILING,
   PANVK_VIDEO_IMAGE_REASON_TYPE,
   PANVK_VIDEO_IMAGE_REASON_MIP_LEVELS,
   PANVK_VIDEO_IMAGE_REASON_SAMPLES,
   PANVK_VIDEO_IMAGE_REASON_DISJOINT,
   PANVK_VIDEO_IMAGE_REASON_ODD_WIDTH,
   PANVK_VIDEO_IMAGE_REASON_ODD_HEIGHT,
   PANVK_VIDEO_IMAGE_REASON_COUNT,
};

static const char *
panvk_video_image_reason_text(enum panvk_video_image_reason reason)
{
   switch (reason) {
   case PANVK_VIDEO_IMAGE_REASON_FORMAT:
      return "format";
   case PANVK_VIDEO_IMAGE_REASON_TILING:
      return "tiling";
   case PANVK_VIDEO_IMAGE_REASON_TYPE:
      return "image-type";
   case PANVK_VIDEO_IMAGE_REASON_MIP_LEVELS:
      return "mip-levels";
   case PANVK_VIDEO_IMAGE_REASON_SAMPLES:
      return "samples";
   case PANVK_VIDEO_IMAGE_REASON_DISJOINT:
      return "disjoint";
   case PANVK_VIDEO_IMAGE_REASON_ODD_WIDTH:
      return "odd-width";
   case PANVK_VIDEO_IMAGE_REASON_ODD_HEIGHT:
      return "odd-height";
   default:
      return "unknown";
   }
}

/* 写一行拒绝原因并回 VK_ERROR_FORMAT_NOT_SUPPORTED：这一组格式、用途与形状的组合
 * 本设备不报（视频格式查询只报二维、单 mip、单采样），应用照查询结果建图像时不会
 * 走到这里。返回码按 VK 1.4 的 vkCreateImage 条款（格式、tiling 与用途的组合不受
 * 支持）。 */
static VkResult
panvk_video_image_refuse(const VkImageCreateInfo *pCreateInfo,
                         enum panvk_video_image_reason reason,
                         const char *field, uint64_t value)
{
   static uint32_t counts[PANVK_VIDEO_IMAGE_REASON_COUNT];
   const unsigned n = p_atomic_inc_return(&counts[reason]);

   if (n == 1) {
      mesa_logw("panvk: video image create refused (object=image create info "
                "0x%p, format=%d, type=%d, tiling=%d, extent=%ux%ux%u, "
                "layers=%u, mipLevels=%u, samples=0x%x, flags=0x%x, field=%s, "
                "value=%llu, reason=%s); later refusals with this reason are "
                "counted",
                (const void *)pCreateInfo, (int)pCreateInfo->format,
                (int)pCreateInfo->imageType, (int)pCreateInfo->tiling,
                pCreateInfo->extent.width, pCreateInfo->extent.height,
                pCreateInfo->extent.depth, pCreateInfo->arrayLayers,
                pCreateInfo->mipLevels, (unsigned)pCreateInfo->samples,
                (unsigned)pCreateInfo->flags, field, (unsigned long long)value,
                panvk_video_image_reason_text(reason));
   }

   return VK_ERROR_FORMAT_NOT_SUPPORTED;
}

VkResult
panvk_video_image_check_create(const VkImageCreateInfo *pCreateInfo,
                               struct panvk_video_image_layout *layout)
{
   memset(layout, 0, sizeof(*layout));

   /* 不是视频用途：本函数不参与，后面的布局路径逐项不变。编码输入
    * （VIDEO_ENCODE_SRC）不走另外一支：它与解码图像同一布局（本实现定下的设计第 1
    * 条），下面的核对与填布局对它逐项适用。编码 DPB 的图像不经过本函数，它的布局与
    * 核对在 2b 一支。 */
   if (!panvk_image_is_video_usage(pCreateInfo->usage))
      return VK_SUCCESS;

   const struct VfmtInfo *info =
      panvk_video_image_vfmt_info(pCreateInfo->format);

   if (info == NULL) {
      return panvk_video_image_refuse(pCreateInfo,
                                      PANVK_VIDEO_IMAGE_REASON_FORMAT,
                                      "format", (uint64_t)pCreateInfo->format);
   }

   /* 线性与最优两种 tiling 都按同一份布局排。显式修饰符的
    * 创建参数带来的是应用自己的平面偏移与层距，与本驱动这份布局不是一回事，拒绝：
    * 按它落位会让视频单元读到别处，忽略它则应用拿到的偏移与查询的不一致。 */
   if (pCreateInfo->tiling != VK_IMAGE_TILING_LINEAR &&
       pCreateInfo->tiling != VK_IMAGE_TILING_OPTIMAL) {
      return panvk_video_image_refuse(pCreateInfo,
                                      PANVK_VIDEO_IMAGE_REASON_TILING, "tiling",
                                      (uint64_t)pCreateInfo->tiling);
   }

   if (pCreateInfo->imageType != VK_IMAGE_TYPE_2D) {
      return panvk_video_image_refuse(pCreateInfo,
                                      PANVK_VIDEO_IMAGE_REASON_TYPE,
                                      "imageType",
                                      (uint64_t)pCreateInfo->imageType);
   }

   if (pCreateInfo->mipLevels != 1) {
      return panvk_video_image_refuse(pCreateInfo,
                                      PANVK_VIDEO_IMAGE_REASON_MIP_LEVELS,
                                      "mipLevels",
                                      (uint64_t)pCreateInfo->mipLevels);
   }

   if (pCreateInfo->samples != VK_SAMPLE_COUNT_1_BIT) {
      return panvk_video_image_refuse(pCreateInfo,
                                      PANVK_VIDEO_IMAGE_REASON_SAMPLES,
                                      "samples",
                                      (uint64_t)pCreateInfo->samples);
   }

   /* 两个平面必须在同一分配里按固定偏移排，DISJOINT 让每个平面各自绑定内存。
    * 视频格式查询也不报这一位。 */
   if (pCreateInfo->flags & VK_IMAGE_CREATE_DISJOINT_BIT) {
      return panvk_video_image_refuse(pCreateInfo,
                                      PANVK_VIDEO_IMAGE_REASON_DISJOINT,
                                      "flags", (uint64_t)pCreateInfo->flags);
   }

   switch (vfmtCheckSize(info, pCreateInfo->extent.width,
                         pCreateInfo->extent.height)) {
   case VFMT_SIZE_ODD_WIDTH:
      return panvk_video_image_refuse(pCreateInfo,
                                      PANVK_VIDEO_IMAGE_REASON_ODD_WIDTH,
                                      "extent.width",
                                      (uint64_t)pCreateInfo->extent.width);
   case VFMT_SIZE_ODD_HEIGHT:
      return panvk_video_image_refuse(pCreateInfo,
                                      PANVK_VIDEO_IMAGE_REASON_ODD_HEIGHT,
                                      "extent.height",
                                      (uint64_t)pCreateInfo->extent.height);
   case VFMT_SIZE_OK:
   default:
      break;
   }

   return panvk_video_image_fill_layout(
      pCreateInfo->format, pCreateInfo->extent.width, pCreateInfo->extent.height,
      pCreateInfo->arrayLayers, layout);
}

/*
 * 2b. 编码 DPB 图像的建图像核对
 */

/* 拒绝原因的分类：同一类只写第一次全文，之后只计数（与解码的一支同一做法）。 */
enum panvk_video_enc_image_reason {
   PANVK_VIDEO_ENC_IMAGE_REASON_USAGE = 0,
   PANVK_VIDEO_ENC_IMAGE_REASON_FORMAT,
   PANVK_VIDEO_ENC_IMAGE_REASON_TILING,
   PANVK_VIDEO_ENC_IMAGE_REASON_TYPE,
   PANVK_VIDEO_ENC_IMAGE_REASON_MIP_LEVELS,
   PANVK_VIDEO_ENC_IMAGE_REASON_SAMPLES,
   PANVK_VIDEO_ENC_IMAGE_REASON_DISJOINT,
   PANVK_VIDEO_ENC_IMAGE_REASON_PROFILE,
   PANVK_VIDEO_ENC_IMAGE_REASON_EXTENT,
   PANVK_VIDEO_ENC_IMAGE_REASON_COUNT,
};

static const char *
panvk_video_enc_image_reason_text(enum panvk_video_enc_image_reason reason)
{
   switch (reason) {
   case PANVK_VIDEO_ENC_IMAGE_REASON_USAGE:
      return "usage";
   case PANVK_VIDEO_ENC_IMAGE_REASON_FORMAT:
      return "format";
   case PANVK_VIDEO_ENC_IMAGE_REASON_TILING:
      return "tiling";
   case PANVK_VIDEO_ENC_IMAGE_REASON_TYPE:
      return "image-type";
   case PANVK_VIDEO_ENC_IMAGE_REASON_MIP_LEVELS:
      return "mip-levels";
   case PANVK_VIDEO_ENC_IMAGE_REASON_SAMPLES:
      return "samples";
   case PANVK_VIDEO_ENC_IMAGE_REASON_DISJOINT:
      return "disjoint";
   case PANVK_VIDEO_ENC_IMAGE_REASON_PROFILE:
      return "profile";
   case PANVK_VIDEO_ENC_IMAGE_REASON_EXTENT:
      return "extent";
   default:
      return "unknown";
   }
}

/* 写一行拒绝原因并回 VK_ERROR_FORMAT_NOT_SUPPORTED：这一组用途、格式与形状的组合本
 * 设备不报（视频图像格式查询只报这一种用途与两种格式，应用照查询结果建图像时不会走
 * 到这里）。返回码按 vkCreateImage 一节：不受支持的格式与用途组合回
 * VK_ERROR_FORMAT_NOT_SUPPORTED（该错误码的定义见规范"Error Codes"一节：请求的格式
 * 在本设备上不受支持）。 */
static VkResult
panvk_video_enc_image_refuse(const VkImageCreateInfo *pCreateInfo,
                             enum panvk_video_enc_image_reason reason,
                             const char *field, uint64_t value)
{
   static uint32_t counts[PANVK_VIDEO_ENC_IMAGE_REASON_COUNT];
   const unsigned n = p_atomic_inc_return(&counts[reason]);

   if (n == 1) {
      mesa_logw("panvk: encode DPB image create refused (object=image create "
                "info 0x%p, format=%d, type=%d, tiling=%d, extent=%ux%ux%u, "
                "layers=%u, mipLevels=%u, samples=0x%x, usage=0x%x, flags=0x%x, "
                "field=%s, value=%llu, reason=%s); later refusals with this "
                "reason are counted",
                (const void *)pCreateInfo, (int)pCreateInfo->format,
                (int)pCreateInfo->imageType, (int)pCreateInfo->tiling,
                pCreateInfo->extent.width, pCreateInfo->extent.height,
                pCreateInfo->extent.depth, pCreateInfo->arrayLayers,
                pCreateInfo->mipLevels, (unsigned)pCreateInfo->samples,
                (unsigned)pCreateInfo->usage, (unsigned)pCreateInfo->flags, field,
                (unsigned long long)value,
                panvk_video_enc_image_reason_text(reason));
   }

   return VK_ERROR_FORMAT_NOT_SUPPORTED;
}

VkResult
panvk_video_enc_image_check_create(const VkImageCreateInfo *pCreateInfo,
                                   struct panvk_video_enc_image_layout *layout)
{
   const VkVideoProfileListInfoKHR *list;
   const VkVideoProfileInfoKHR *profile;
   struct panvk_video_enc_recon_layout recon;
   enum panvk_video_enc_codec codec;
   const char *field = NULL;
   uint32_t value = 0;
   uint32_t code;
   VkResult result;

   memset(layout, 0, sizeof(*layout));

   /* 用途只有编码 DPB 这一位：每层是一份重建帧，编码输入、解码的两位与取样、拷贝
    * 各有自己的排法，合在一起没有一种图像同时满足。 */
   if (pCreateInfo->usage != VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR) {
      return panvk_video_enc_image_refuse(
         pCreateInfo, PANVK_VIDEO_ENC_IMAGE_REASON_USAGE, "usage",
         (uint64_t)pCreateInfo->usage);
   }

   /* 两种 4:2:0 视频格式：编码输入与解码输出同一格式，视频图像格式查询也只报这
    * 两种。 */
   if (panvk_video_image_vfmt_info(pCreateInfo->format) == NULL) {
      return panvk_video_enc_image_refuse(
         pCreateInfo, PANVK_VIDEO_ENC_IMAGE_REASON_FORMAT, "format",
         (uint64_t)pCreateInfo->format);
   }

   /* 线性与最优两种 tiling 都按同一份布局排；显式修饰符的创建参数给的是应用自己的
    * 平面偏移与层距，与重建帧的块布局不是一回事，拒绝（与解码的一支同一理由）。 */
   if (pCreateInfo->tiling != VK_IMAGE_TILING_LINEAR &&
       pCreateInfo->tiling != VK_IMAGE_TILING_OPTIMAL) {
      return panvk_video_enc_image_refuse(
         pCreateInfo, PANVK_VIDEO_ENC_IMAGE_REASON_TILING, "tiling",
         (uint64_t)pCreateInfo->tiling);
   }

   if (pCreateInfo->imageType != VK_IMAGE_TYPE_2D) {
      return panvk_video_enc_image_refuse(
         pCreateInfo, PANVK_VIDEO_ENC_IMAGE_REASON_TYPE, "imageType",
         (uint64_t)pCreateInfo->imageType);
   }

   if (pCreateInfo->mipLevels != 1) {
      return panvk_video_enc_image_refuse(
         pCreateInfo, PANVK_VIDEO_ENC_IMAGE_REASON_MIP_LEVELS, "mipLevels",
         (uint64_t)pCreateInfo->mipLevels);
   }

   if (pCreateInfo->samples != VK_SAMPLE_COUNT_1_BIT) {
      return panvk_video_enc_image_refuse(
         pCreateInfo, PANVK_VIDEO_ENC_IMAGE_REASON_SAMPLES, "samples",
         (uint64_t)pCreateInfo->samples);
   }

   /* 各层排在同一分配里按层距依次排，DISJOINT 让每层各自绑定内存。视频图像格式查询
    * 也不报这一位。 */
   if (pCreateInfo->flags & VK_IMAGE_CREATE_DISJOINT_BIT) {
      return panvk_video_enc_image_refuse(
         pCreateInfo, PANVK_VIDEO_ENC_IMAGE_REASON_DISJOINT, "flags",
         (uint64_t)pCreateInfo->flags);
   }

   /* profile 列表恰有一个编码 profile：层距要按一种编码格式算出来，两种格式的块
    * 大小不同，没有一种层距同时装得下。规范禁止带
    * VIDEO_PROFILE_INDEPENDENT 的图像同时有这一用途（resources.adoc 的
    * VUID-VkImageCreateInfo-flags-08331），所以这里的列表不能省。 */
   list = vk_find_struct_const(pCreateInfo->pNext, VIDEO_PROFILE_LIST_INFO_KHR);
   if (list == NULL || list->pProfiles == NULL || list->profileCount != 1) {
      return panvk_video_enc_image_refuse(
         pCreateInfo, PANVK_VIDEO_ENC_IMAGE_REASON_PROFILE, "profileCount",
         (uint64_t)(list != NULL ? list->profileCount : 0u));
   }

   profile = &list->pProfiles[0];
   switch (profile->videoCodecOperation) {
   case VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR:
      codec = PANVK_VIDEO_ENC_CODEC_H264;
      break;
   case VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR:
      codec = PANVK_VIDEO_ENC_CODEC_H265;
      break;
   default:
      /* 解码的 profile、AV1 编码与 NONE：本模块只做 H.264 与 H.265 编码。 */
      return panvk_video_enc_image_refuse(
         pCreateInfo, PANVK_VIDEO_ENC_IMAGE_REASON_PROFILE,
         "videoCodecOperation", (uint64_t)profile->videoCodecOperation);
   }

   /* 宽高：编码库的配置界内（64～4096 × 64～2304）的偶数（色度是 4:2:0，宽高为偶数
    * 时色度平面才是整数行）。库按字段给原因，这里把它的字段与取值写进拒绝行。 */
   code = codec == PANVK_VIDEO_ENC_CODEC_H264
             ? venc_h264_check_config(pCreateInfo->extent.width,
                                      pCreateInfo->extent.height,
                                      VENC_H264_PROFILE_HIGH, &field, &value)
             : venc_h265_check_config(pCreateInfo->extent.width,
                                      pCreateInfo->extent.height,
                                      VENC_H265_PROFILE_MAIN, &field, &value);

   /* 两个格式的受理码都是 0（VENC_H264_CFG_OK 与 VENC_H265_CFG_OK）。 */
   if (code != 0u) {
      return panvk_video_enc_image_refuse(pCreateInfo,
                                          PANVK_VIDEO_ENC_IMAGE_REASON_EXTENT,
                                          field != NULL ? field : "extent",
                                          (uint64_t)value);
   }

   if (pCreateInfo->arrayLayers == 0) {
      return panvk_video_enc_image_refuse(
         pCreateInfo, PANVK_VIDEO_ENC_IMAGE_REASON_EXTENT, "arrayLayers",
         (uint64_t)pCreateInfo->arrayLayers);
   }

   /* 上面已按库的配置界核过宽高，布局不会在这里失败；万一失败仍写一行原因。 */
   result = panvk_video_enc_recon_layout(codec, pCreateInfo->extent.width,
                                         pCreateInfo->extent.height, &recon);
   if (result != VK_SUCCESS) {
      return panvk_video_enc_image_refuse(
         pCreateInfo, PANVK_VIDEO_ENC_IMAGE_REASON_EXTENT, "extent",
         ((uint64_t)pCreateInfo->extent.width << 32) |
            (uint64_t)pCreateInfo->extent.height);
   }

   /* 层距是一份重建帧的合计按 64 KiB 取整（与解码图像的内存对齐同一取值），图像
    * 大小是层距乘层数。 */
   layout->valid = true;
   layout->codec = (uint32_t)codec;
   layout->layer_stride_B =
      panvk_video_enc_align_up(recon.total_B, PANVK_VIDEO_IMAGE_ALIGNMENT);
   layout->total_size_B = layout->layer_stride_B * pCreateInfo->arrayLayers;

   return VK_SUCCESS;
}

bool
panvk_video_enc_image_layout_get(const struct panvk_image *image,
                                 struct panvk_video_enc_image_layout *out)
{
   *out = image->video_enc;
   return out->valid;
}

/*
 * 3. 建成后核对
 */

/* 两侧布局不一致时写一行（对象、平面、字段与两边的值）并回
 * VK_ERROR_INITIALIZATION_FAILED：不一致是驱动内部的问题，不是应用参数的错，每次
 * 都写（它与应用的用法无关，不会因重复调用而重复行占满，每张图像最多一次）。 */
static VkResult
panvk_video_image_layout_mismatch(const struct panvk_image *image, uint8_t plane,
                                  const char *field, uint64_t panvk_value,
                                  uint64_t video_value)
{
   mesa_logw("panvk: video image layout mismatch (object=image 0x%p, format=%d, "
             "extent=%ux%u, layers=%u, plane=%u, field=%s, panvk=%llu, "
             "video=%llu); the image is destroyed",
             (const void *)image, (int)image->vk.format, image->vk.extent.width,
             image->vk.extent.height, image->vk.array_layers, plane, field,
             (unsigned long long)panvk_value,
             (unsigned long long)video_value);

   return VK_ERROR_INITIALIZATION_FAILED;
}

VkResult
panvk_video_image_check_layout(const struct panvk_image *image)
{
   if (!image->video.valid)
      return VK_SUCCESS;

   if (image->plane_count != image->video.plane_count) {
      return panvk_video_image_layout_mismatch(image, 0, "plane-count",
                                               image->plane_count,
                                               image->video.plane_count);
   }

   for (uint8_t plane = 0; plane < image->video.plane_count; plane++) {
      const struct pan_image_layout *layout =
         &image->planes[plane].plane.layout;
      const struct pan_image_slice_layout *slice = &layout->slices[0];
      const uint64_t want_offset_B = image->video.plane_offset_B[plane];
      const uint64_t want_pitch_B = image->video.row_pitch_B;
      const uint64_t want_stride_B = image->video.array_stride_B;

      if (slice->offset_B != want_offset_B) {
         return panvk_video_image_layout_mismatch(image, plane, "offset_B",
                                                  slice->offset_B,
                                                  want_offset_B);
      }

      if (slice->tiled_or_linear.row_stride_B != want_pitch_B) {
         return panvk_video_image_layout_mismatch(
            image, plane, "row_pitch_B",
            slice->tiled_or_linear.row_stride_B, want_pitch_B);
      }

      /* 单层时公共层写 0（没有层距），PanVK 按自然层距排，不核。 */
      if (want_stride_B != 0 && layout->array_stride_B != want_stride_B) {
         return panvk_video_image_layout_mismatch(image, plane,
                                                  "array_stride_B",
                                                  layout->array_stride_B,
                                                  want_stride_B);
      }
   }

   return VK_SUCCESS;
}
