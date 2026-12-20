/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 编码输入、编码 DPB 图像与码流缓冲的布局单测（panvk_video_image.c 的编码两支与
 * panvk_image.c 的编码 DPB 分支）。
 *
 * 输入取真实值：
 *   - 一份重建帧的期望值取参考脚本 vkv_enc_ref.py 第 1 节的 20 行（H.264 与 H.265、
 *     64x64 到 4096x2304 的十种尺寸）：四块的偏移、四块的字节数与合计逐项核对；
 *   - 编码图像的宽高另取编码库真实输入的尺寸 176x144（venc_h264_vectors_data.h 的
 *     k_venc_dump_width/height，vencprobe -dump 在开发板编码的尺寸）；
 *   - profile 链按 FFmpeg 的 vulkan_encode.c 与 Vulkan 一致性测试的写法组织：
 *     VkVideoProfileInfoKHR 上挂 VkVideoEncodeH264ProfileInfoKHR 或
 *     VkVideoEncodeH265ProfileInfoKHR，外面套 VkVideoProfileListInfoKHR；
 *   - DPB 图像的用途、tiling 与标志取视频图像格式查询（panvk_video_physical.c 的
 *     panvk_video_format_entry）对 ENCODE_DPB 回报的那一组，也就是 FFmpeg 的
 *     ff_vk_video_dpb_init 用的那一组：用途只有 VIDEO_ENCODE_DPB、tiling OPTIMAL、
 *     标志 MUTABLE_FORMAT|EXTENDED_USAGE；
 *   - 普通图像的基线（不带视频用途的 NV12 320x240）用来核对没有视频位时布局与
 *     起点相同。
 *
 * 用例：
 *   1. 脚本第 1 节的 20 行：四块偏移、四块字节数与合计。
 *   2. 编码格式与尺寸不受理：未知编码格式、宽高越界与奇数宽各一遍。
 *   3. DPB 图像（176x144 与 1920x1080）：摘要的编码格式与层距、64 KiB 内存要求、
 *      绑定内存、子资源布局回 0；层数 1 与 2。
 *   3b. 1920x1080、16 层的分层 DPB：总大小是 16 × 层距，映射进 32 位视频窗口后第
 *      15 层的块不越过窗口末端与编码核的地址上限。
 *   4. codedExtent 小于图像尺寸：1280x720 落在 1920x1080 的层里，四块偏移与
 *      1280x720 一行相同、合计不大于层距。
 *   5. 编码输入的布局与解码图像逐项相同（同一个格式与尺寸的两张图像）。
 *   6. 建图像拒绝：两个编码 profile、SAMPLED|ENCODE_DPB、mip 2、采样 4、宽 65、
 *      NONE 的编码操作、缺 profile 列表，返回码与原因各一次（两轮走计数分支）。
 *   7. 没有视频用途的图像：布局与起点相同（自然排法与 4096 对齐）。
 *   8. FFmpeg 给输入帧建 VIDEO_ENCODE_SRC 视图：图像带这一位时成功；不带时回
 *      VK_ERROR_VALIDATION_FAILED，进程不结束（两轮）。
 *   9. FFmpeg 解码帧池在格式特性报编码输入之后建的图像（解码 profile 列表，用途
 *      加 VIDEO_ENCODE_SRC，标志加 VIDEO_PROFILE_INDEPENDENT，NV12 1920x1080）：
 *      能建成，布局与内存要求与只有解码用途的图像逐项相同。
 */
// 文档：VID-VKV-DEC、VID-VKV-ENC

#include "genxml/gen_macros.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/glsl_types.h"

#include "panvk_device_memory.h"
#include "panvk_entrypoints.h"
#include "panvk_offline.h"

#include "vk_device_memory.h"

#include "drm-uapi/drm_fourcc.h"

#include "util/macros.h"

#include "kmod/pan_wddm_kmod_video.h"

#include "panvk_image.h"
#include "panvk_video_enc_rules.h"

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

#define VK_FMT_NV12   VK_FORMAT_G8_B8R8_2PLANE_420_UNORM
#define VK_FMT_P010   VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16

 /* 解码写出的画面的用途：DPB 与输出重合（解码工作流的布局），加 FFmpeg 对
 * COINCIDE-only 驱动要的取样与拷贝。 */
#define DECODE_USAGE                                                           \
   (VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR |                                  \
    VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR |                                  \
    VK_IMAGE_USAGE_TRANSFER_SRC_BIT |                                          \
    VK_IMAGE_USAGE_SAMPLED_BIT |                                               \
    VK_IMAGE_USAGE_TRANSFER_DST_BIT)

/* 编码输入的用途：视频图像格式查询对 ENCODE_SRC 回报的一组（取样与两个拷贝位），
 * FFmpeg 的帧上下文按这一组建图像。 */
#define ENCODE_SRC_USAGE                                                       \
   (VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR |                                  \
    VK_IMAGE_USAGE_SAMPLED_BIT |                                               \
    VK_IMAGE_USAGE_TRANSFER_SRC_BIT |                                          \
    VK_IMAGE_USAGE_TRANSFER_DST_BIT)

/* 视频图像格式查询回报的建图像标志。 */
#define DECODE_CREATE_FLAGS                                                    \
   (VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT |                                       \
    VK_IMAGE_CREATE_EXTENDED_USAGE_BIT |                                       \
    VK_IMAGE_CREATE_VIDEO_PROFILE_INDEPENDENT_BIT_KHR)

/* DPB 图像的建图像标志：查询对 ENCODE_DPB 回报的两位，不带
 * VIDEO_PROFILE_INDEPENDENT（规范禁止它与 ENCODE_DPB 同用）。 */
#define DPB_CREATE_FLAGS                                                       \
   (VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT |                                       \
    VK_IMAGE_CREATE_EXTENDED_USAGE_BIT)

/* profile 链的存放处：pNext 上的结构要稳定地址。两个编码 profile 用于"恰有一个"
 * 的拒绝用例。 */
struct profile_chain {
   VkVideoProfileListInfoKHR list;
   VkVideoProfileInfoKHR info[2];
   VkVideoEncodeH264ProfileInfoKHR h264;
   VkVideoEncodeH265ProfileInfoKHR h265;
};

/* 一个编码 profile 的链：H.264 或 H.265，4:2:0、8 位（本硬件只收这一种）。 */
static void
fill_encode_profile_chain(struct profile_chain *chain,
                          enum panvk_video_enc_codec codec)
{
   memset(chain, 0, sizeof(*chain));

   chain->h264.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_PROFILE_INFO_KHR;
   chain->h264.stdProfileIdc = STD_VIDEO_H264_PROFILE_IDC_HIGH;

   chain->h265.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_PROFILE_INFO_KHR;
   chain->h265.stdProfileIdc = STD_VIDEO_H265_PROFILE_IDC_MAIN;

   chain->info[0].sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
   chain->info[0].videoCodecOperation =
      codec == PANVK_VIDEO_ENC_CODEC_H265
         ? VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR
         : VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR;
   chain->info[0].chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
   chain->info[0].lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
   chain->info[0].chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
   chain->info[0].pNext =
      codec == PANVK_VIDEO_ENC_CODEC_H265 ? (const void *)&chain->h265
                                          : (const void *)&chain->h264;

   chain->list.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR;
   chain->list.profileCount = 1;
   chain->list.pProfiles = &chain->info[0];
}

/* 解码图像的 profile 链：H.264 High、progressive、4:2:0、8 位（与解码图像单测的
 * 同一份）。 */
static void
fill_decode_profile_chain(struct profile_chain *chain)
{
   static VkVideoDecodeUsageInfoKHR usage;
   static VkVideoDecodeH264ProfileInfoKHR h264;

   memset(chain, 0, sizeof(*chain));

   h264.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PROFILE_INFO_KHR;
   h264.stdProfileIdc = STD_VIDEO_H264_PROFILE_IDC_HIGH;
   h264.pictureLayout = VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR;

   usage.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_USAGE_INFO_KHR;
   usage.pNext = &h264;
   usage.videoUsageHints = VK_VIDEO_DECODE_USAGE_DEFAULT_KHR;

   chain->info[0].sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
   chain->info[0].pNext = &usage;
   chain->info[0].videoCodecOperation =
      VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR;
   chain->info[0].chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
   chain->info[0].lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
   chain->info[0].chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;

   chain->list.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR;
   chain->list.profileCount = 1;
   chain->list.pProfiles = &chain->info[0];
}

static VkDevice
dev_handle(void)
{
   return panvk_device_to_handle(&offline->dev);
}

/* 一张编码 DPB 图像的建图像参数：查询回报的那一组（二维、单 mip、单采样、
 * OPTIMAL、用途只有 DPB、两个标志）。chain 为 NULL 时 pNext 为空（没有视频用途的
 * 基线用它）。 */
static VkImageCreateInfo
dpb_image_ci(VkFormat format, uint32_t width, uint32_t height, uint32_t layers,
             const struct profile_chain *chain)
{
   return (VkImageCreateInfo){
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .pNext = chain != NULL ? (const void *)&chain->list : NULL,
      .flags = DPB_CREATE_FLAGS,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = format,
      .extent = {width, height, 1},
      .mipLevels = 1,
      .arrayLayers = layers,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
}

static VkImage
create_image(const VkImageCreateInfo *ci, VkResult *result)
{
   VkImage image = VK_NULL_HANDLE;
   *result = panvk_CreateImage(dev_handle(), ci, NULL, &image);
   return image;
}

static VkMemoryRequirements
memory_requirements(VkImage image)
{
   VkImageMemoryRequirementsInfo2 info = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2,
      .image = image,
   };
   VkMemoryRequirements2 reqs = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2,
   };

   panvk_GetImageMemoryRequirements2(dev_handle(), &info, &reqs);
   return reqs.memoryRequirements;
}

/* 取一个子资源布局（层 0 或 1）。 */
static VkSubresourceLayout
subresource_layout(VkImage image, VkImageAspectFlagBits aspect,
                   uint32_t array_layer)
{
   VkImageSubresource2 subres = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_SUBRESOURCE_2,
      .imageSubresource = {
         .aspectMask = aspect,
         .mipLevel = 0,
         .arrayLayer = array_layer,
      },
   };
   VkSubresourceLayout2 layout2 = {
      .sType = VK_STRUCTURE_TYPE_SUBRESOURCE_LAYOUT_2,
   };

   panvk_GetImageSubresourceLayout2(dev_handle(), image, &subres, &layout2);
   return layout2.subresourceLayout;
}

/*
 * 1. 脚本第 1 节的 20 行：四块偏移、四块字节数与合计。表里的每一列取参考脚本的
 * 输出（vkv_enc_ref.out.txt 第 1 节），codec 的取值与 enum panvk_video_enc_codec
 * 相同。
 */
static void
test_recon_rows(void)
{
   static const struct {
      enum panvk_video_enc_codec codec;
      uint32_t width, height;
      uint64_t fbc_header_B;
      uint64_t fbc_body_B;
      uint64_t thumbnail_offset_B;
      uint64_t thumbnail_B;
      uint64_t colocated_mv_offset_B;
      uint64_t colocated_mv_B;
      uint64_t total_B;
   } rows[] = {
      {PANVK_VIDEO_ENC_CODEC_H264, 64, 64, 8192, 7680, 16384, 8192, 24576, 0,
       24576},
      {PANVK_VIDEO_ENC_CODEC_H264, 176, 144, 8192, 46080, 57344, 8192, 65536, 0,
       65536},
      {PANVK_VIDEO_ENC_CODEC_H264, 352, 288, 8192, 175104, 184320, 8192, 192512,
       0, 192512},
      {PANVK_VIDEO_ENC_CODEC_H264, 640, 480, 8192, 476160, 487424, 24576,
       512000, 0, 512000},
      {PANVK_VIDEO_ENC_CODEC_H264, 1280, 720, 16384, 1413120, 1429504, 65536,
       1495040, 0, 1495040},
      {PANVK_VIDEO_ENC_CODEC_H264, 1366, 768, 24576, 1655808, 1683456, 73728,
       1757184, 0, 1757184},
      {PANVK_VIDEO_ENC_CODEC_H264, 1920, 1080, 40960, 3179520, 3223552, 139264,
       3362816, 0, 3362816},
      {PANVK_VIDEO_ENC_CODEC_H264, 2560, 1440, 65536, 5591040, 5656576, 237568,
       5894144, 0, 5894144},
      {PANVK_VIDEO_ENC_CODEC_H264, 3840, 2160, 131072, 12533760, 12664832,
       524288, 13189120, 0, 13189120},
      {PANVK_VIDEO_ENC_CODEC_H264, 4096, 2304, 155648, 14254080, 14409728,
       598016, 15007744, 0, 15007744},
      {PANVK_VIDEO_ENC_CODEC_H265, 64, 64, 8192, 12288, 20480, 512, 24576, 256,
       28672},
      {PANVK_VIDEO_ENC_CODEC_H265, 176, 144, 8192, 73728, 81920, 3072, 86016,
       1280, 90112},
      {PANVK_VIDEO_ENC_CODEC_H265, 352, 288, 8192, 221184, 229376, 9216, 241664,
       3584, 245760},
      {PANVK_VIDEO_ENC_CODEC_H265, 640, 480, 8192, 552960, 561152, 23040, 585728,
       8704, 598016},
      {PANVK_VIDEO_ENC_CODEC_H265, 1280, 720, 24576, 1597440, 1622016, 66560,
       1691648, 25088, 1720320},
      {PANVK_VIDEO_ENC_CODEC_H265, 1366, 768, 24576, 1757184, 1781760, 73216,
       1855488, 27648, 1884160},
      {PANVK_VIDEO_ENC_CODEC_H265, 1920, 1080, 40960, 3317760, 3358720, 138240,
       3497984, 51968, 3551232},
      {PANVK_VIDEO_ENC_CODEC_H265, 2560, 1440, 65536, 5898240, 5963776, 245760,
       6209536, 92160, 6303744},
      {PANVK_VIDEO_ENC_CODEC_H265, 3840, 2160, 139264, 12902400, 13041664,
       537600, 13582336, 201728, 13787136},
      {PANVK_VIDEO_ENC_CODEC_H265, 4096, 2304, 155648, 14548992, 14704640,
       606208, 15310848, 227328, 15540224},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(rows); i++) {
      struct panvk_video_enc_recon_layout recon;
      VkResult result = panvk_video_enc_recon_layout(
         (uint32_t)rows[i].codec, rows[i].width, rows[i].height, &recon);

      CHECK(result == VK_SUCCESS, "%s %ux%u: recon_layout returned 0x%x",
            rows[i].codec == PANVK_VIDEO_ENC_CODEC_H265 ? "h265" : "h264",
            rows[i].width, rows[i].height, (unsigned)result);
      if (result != VK_SUCCESS)
         continue;

      CHECK(recon.fbc_header_offset_B == 0,
            "%s %ux%u: FBC header offset %llu, want 0",
            rows[i].codec == PANVK_VIDEO_ENC_CODEC_H265 ? "h265" : "h264",
            rows[i].width, rows[i].height,
            (unsigned long long)recon.fbc_header_offset_B);
      CHECK(recon.fbc_header_B == rows[i].fbc_header_B,
            "%s %ux%u: FBC header %llu, want %llu",
            rows[i].codec == PANVK_VIDEO_ENC_CODEC_H265 ? "h265" : "h264",
            rows[i].width, rows[i].height,
            (unsigned long long)recon.fbc_header_B,
            (unsigned long long)rows[i].fbc_header_B);
      CHECK(recon.fbc_body_offset_B == rows[i].fbc_header_B,
            "%s %ux%u: FBC body offset %llu, want %llu (the header size)",
            rows[i].codec == PANVK_VIDEO_ENC_CODEC_H265 ? "h265" : "h264",
            rows[i].width, rows[i].height,
            (unsigned long long)recon.fbc_body_offset_B,
            (unsigned long long)rows[i].fbc_header_B);
      CHECK(recon.fbc_body_B == rows[i].fbc_body_B,
            "%s %ux%u: FBC body %llu, want %llu",
            rows[i].codec == PANVK_VIDEO_ENC_CODEC_H265 ? "h265" : "h264",
            rows[i].width, rows[i].height,
            (unsigned long long)recon.fbc_body_B,
            (unsigned long long)rows[i].fbc_body_B);
      CHECK(recon.thumbnail_offset_B == rows[i].thumbnail_offset_B,
            "%s %ux%u: thumbnail offset %llu, want %llu",
            rows[i].codec == PANVK_VIDEO_ENC_CODEC_H265 ? "h265" : "h264",
            rows[i].width, rows[i].height,
            (unsigned long long)recon.thumbnail_offset_B,
            (unsigned long long)rows[i].thumbnail_offset_B);
      CHECK(recon.thumbnail_B == rows[i].thumbnail_B,
            "%s %ux%u: thumbnail %llu, want %llu",
            rows[i].codec == PANVK_VIDEO_ENC_CODEC_H265 ? "h265" : "h264",
            rows[i].width, rows[i].height,
            (unsigned long long)recon.thumbnail_B,
            (unsigned long long)rows[i].thumbnail_B);
      CHECK(recon.colocated_mv_offset_B == rows[i].colocated_mv_offset_B,
            "%s %ux%u: colocated MV offset %llu, want %llu",
            rows[i].codec == PANVK_VIDEO_ENC_CODEC_H265 ? "h265" : "h264",
            rows[i].width, rows[i].height,
            (unsigned long long)recon.colocated_mv_offset_B,
            (unsigned long long)rows[i].colocated_mv_offset_B);
      CHECK(recon.colocated_mv_B == rows[i].colocated_mv_B,
            "%s %ux%u: colocated MV %llu, want %llu",
            rows[i].codec == PANVK_VIDEO_ENC_CODEC_H265 ? "h265" : "h264",
            rows[i].width, rows[i].height,
            (unsigned long long)recon.colocated_mv_B,
            (unsigned long long)rows[i].colocated_mv_B);
      CHECK(recon.total_B == rows[i].total_B,
            "%s %ux%u: total %llu, want %llu",
            rows[i].codec == PANVK_VIDEO_ENC_CODEC_H265 ? "h265" : "h264",
            rows[i].width, rows[i].height,
            (unsigned long long)recon.total_B,
            (unsigned long long)rows[i].total_B);

      /* 四块不重叠、按次序排：头、体、缩略帧、同位运动矢量；合计是最后一块的末尾
       * 按 4 KiB 取整（同位运动矢量块之后可以留补齐）。 */
      CHECK(recon.fbc_header_B <= recon.fbc_body_offset_B &&
               recon.fbc_body_offset_B + recon.fbc_body_B <=
                  recon.thumbnail_offset_B &&
               recon.thumbnail_offset_B + recon.thumbnail_B <=
                  recon.colocated_mv_offset_B &&
               recon.colocated_mv_offset_B + recon.colocated_mv_B <=
                  recon.total_B &&
               recon.total_B % 4096 == 0,
            "%s %ux%u: the four blocks are not laid out in order",
            rows[i].codec == PANVK_VIDEO_ENC_CODEC_H265 ? "h265" : "h264",
            rows[i].width, rows[i].height);
   }
}

/*
 * 2. 编码格式与尺寸不受理：未知的编码格式（PANVK_VIDEO_ENC_CODEC_COUNT 即"没有"）、
 * 宽高的上下界与奇数宽各一遍。不受理时不写 *out。
 */
static void
test_recon_refuse(void)
{
   static const struct {
      uint32_t codec, width, height;
   } bad[] = {
      /* 未知的编码格式：两位就绪位之外的值没有布局可算。 */
      {PANVK_VIDEO_ENC_CODEC_COUNT, 1920, 1080},
      /* 编码库的配置界 64～4096 × 64～2304、宽高为偶数。 */
      {PANVK_VIDEO_ENC_CODEC_H264, 63, 1080},
      {PANVK_VIDEO_ENC_CODEC_H264, 4098, 1080},
      {PANVK_VIDEO_ENC_CODEC_H265, 1920, 63},
      {PANVK_VIDEO_ENC_CODEC_H265, 1920, 2305},
      /* 二维、4:2:0 的宽高为偶数；65 不是。 */
      {PANVK_VIDEO_ENC_CODEC_H264, 65, 1080},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(bad); i++) {
      struct panvk_video_enc_recon_layout recon;

      /* 先填一份非 0 的值，核对不受理时整份清零。 */
      memset(&recon, 0xff, sizeof(recon));

      VkResult result =
         panvk_video_enc_recon_layout(bad[i].codec, bad[i].width, bad[i].height,
                                      &recon);

      CHECK(result == VK_ERROR_FORMAT_NOT_SUPPORTED,
            "codec %u %ux%u: recon_layout returned 0x%x, want "
            "VK_ERROR_FORMAT_NOT_SUPPORTED",
            bad[i].codec, bad[i].width, bad[i].height, (unsigned)result);
      CHECK(recon.fbc_header_B == 0 && recon.fbc_body_B == 0 &&
               recon.thumbnail_B == 0 && recon.colocated_mv_B == 0 &&
               recon.total_B == 0,
            "codec %u %ux%u: refused layout is not all zero", bad[i].codec,
            bad[i].width, bad[i].height);
   }
}

/*
 * 3. DPB 图像：摘要、内存要求、绑定内存与子资源布局。尺寸取 176x144（编码库真实
 * 输入的尺寸）与 1920x1080；层数取 1 与 2（探针 vkvenc 的分层 DPB 用 2 层）。
 */
static void
test_dpb_image(void)
{
   static const struct {
      enum panvk_video_enc_codec codec;
      VkFormat format;
      uint32_t width, height, layers;
      uint64_t layer_stride_B;
      uint64_t total_size_B;
   } cases[] = {
      /* 176x144 的合计 65536 与 90112，按 64 KiB 取整分别是 65536 与 131072。 */
      {PANVK_VIDEO_ENC_CODEC_H264, VK_FMT_NV12, 176, 144, 1, 65536, 65536},
      {PANVK_VIDEO_ENC_CODEC_H264, VK_FMT_NV12, 176, 144, 2, 65536, 131072},
      {PANVK_VIDEO_ENC_CODEC_H265, VK_FMT_NV12, 176, 144, 1, 131072, 131072},
      {PANVK_VIDEO_ENC_CODEC_H265, VK_FMT_NV12, 176, 144, 2, 131072, 262144},
      /* 1920x1080 的合计 3362816 与 3551232，按 64 KiB 取整是 3407872 与 3604480。 */
      {PANVK_VIDEO_ENC_CODEC_H264, VK_FMT_NV12, 1920, 1080, 2, 3407872,
       6815744},
      {PANVK_VIDEO_ENC_CODEC_H265, VK_FMT_NV12, 1920, 1080, 2, 3604480,
       7208960},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const char *name =
         cases[i].codec == PANVK_VIDEO_ENC_CODEC_H265 ? "h265" : "h264";
      struct profile_chain chain;
      struct panvk_image *img;
      VkImageCreateInfo ci;
      VkResult result;
      VkImage image;
      struct panvk_video_enc_image_layout summary;

      fill_encode_profile_chain(&chain, cases[i].codec);
      ci = dpb_image_ci(cases[i].format, cases[i].width, cases[i].height,
                        cases[i].layers, &chain);
      image = create_image(&ci, &result);

      CHECK(result == VK_SUCCESS, "%s %ux%u x%u DPB: create returned 0x%x", name,
            cases[i].width, cases[i].height, cases[i].layers, (unsigned)result);
      if (result != VK_SUCCESS)
         continue;

      img = panvk_image_from_handle(image);

      /* 视频单元只按线性排、摘要只有编码的那一张。 */
      CHECK(img->vk.drm_format_mod == DRM_FORMAT_MOD_LINEAR,
            "%s %ux%u x%u DPB: modifier 0x%llx, want linear 0x0", name,
            cases[i].width, cases[i].height, cases[i].layers,
            (unsigned long long)img->vk.drm_format_mod);
      CHECK(!img->video.valid,
            "%s %ux%u x%u DPB: the decode layout summary is valid", name,
            cases[i].width, cases[i].height, cases[i].layers);
      CHECK(img->video_enc.valid,
            "%s %ux%u x%u DPB: the encode layout summary is not valid", name,
            cases[i].width, cases[i].height, cases[i].layers);
      CHECK(img->video_enc.codec == (uint32_t)cases[i].codec,
            "%s %ux%u x%u DPB: summary codec %u, want %u", name, cases[i].width,
            cases[i].height, cases[i].layers, img->video_enc.codec,
            (unsigned)cases[i].codec);
      CHECK(img->video_enc.layer_stride_B == cases[i].layer_stride_B,
            "%s %ux%u x%u DPB: layer stride %llu, want %llu", name,
            cases[i].width, cases[i].height, cases[i].layers,
            (unsigned long long)img->video_enc.layer_stride_B,
            (unsigned long long)cases[i].layer_stride_B);
      CHECK(img->video_enc.total_size_B == cases[i].total_size_B,
            "%s %ux%u x%u DPB: total size %llu, want %llu", name,
            cases[i].width, cases[i].height, cases[i].layers,
            (unsigned long long)img->video_enc.total_size_B,
            (unsigned long long)cases[i].total_size_B);

      /* 读取摘要的入口与摘要逐项相同。 */
      CHECK(panvk_video_enc_image_layout_get(img, &summary),
            "%s %ux%u x%u DPB: layout_get returned false", name,
            cases[i].width, cases[i].height, cases[i].layers);
      CHECK(summary.codec == img->video_enc.codec &&
               summary.layer_stride_B == img->video_enc.layer_stride_B &&
               summary.total_size_B == img->video_enc.total_size_B,
            "%s %ux%u x%u DPB: layout_get does not match the summary", name,
            cases[i].width, cases[i].height, cases[i].layers);

      /* 内存要求：64 KiB 对齐，大小不小于摘要的总大小，并且是 64 KiB 的整数倍。 */
      {
         VkMemoryRequirements reqs = memory_requirements(image);

         CHECK(reqs.alignment == PANVK_VIDEO_IMAGE_ALIGNMENT,
               "%s %ux%u x%u DPB: memory alignment %llu, want %llu", name,
               cases[i].width, cases[i].height, cases[i].layers,
               (unsigned long long)reqs.alignment,
               (unsigned long long)PANVK_VIDEO_IMAGE_ALIGNMENT);
         CHECK(reqs.size >= cases[i].total_size_B &&
                  reqs.size % PANVK_VIDEO_IMAGE_ALIGNMENT == 0,
               "%s %ux%u x%u DPB: memory size %llu, want at least %llu and a "
               "multiple of %llu",
               name, cases[i].width, cases[i].height, cases[i].layers,
               (unsigned long long)reqs.size,
               (unsigned long long)cases[i].total_size_B,
               (unsigned long long)PANVK_VIDEO_IMAGE_ALIGNMENT);

         /* 绑定内存：内存对象由运行时的 vk_device_memory_create 建出（与驱动的
          * vkAllocateMemory 同一个入口），绑定的路径不碰 BO（绑定只记下地址与偏移）。
          * 内存对象与图像在进程结束时释放；单测只在离线设备上运行，不占真实内存。 */
         if (i == 0) {
            VkMemoryAllocateInfo ai = {
               .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
               .allocationSize = reqs.size,
               .memoryTypeIndex = 0,
            };
            struct panvk_device_memory *mem = vk_device_memory_create(
               &offline->dev.vk, &ai, NULL, sizeof(*mem));
            VkBindImageMemoryInfo bind = {
               .sType = VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_INFO,
               .image = image,
               .memoryOffset = 0,
            };

            CHECK(mem != NULL, "DPB image: vk_device_memory_create returned NULL");
            if (mem != NULL) {
               bind.memory = panvk_device_memory_to_handle(mem);
               result = panvk_BindImageMemory2(dev_handle(), 1, &bind);
               CHECK(result == VK_SUCCESS,
                     "DPB image: BindImageMemory2 returned 0x%x",
                     (unsigned)result);
               CHECK(img->planes[0].mem == mem && img->planes[0].mem_offset == 0,
                     "DPB image: plane 0 is not bound to the memory object");
               CHECK(img->planes[1].mem == mem && img->planes[1].mem_offset == 0,
                     "DPB image: plane 1 is not bound to the memory object");
            }
         }
      }

      /* 子资源布局：编码 DPB 图像的每层是一份重建帧，没有可按平面报的布局，入口
       * 回全 0（同一原因只写第一行）。 */
      {
         static const VkImageAspectFlagBits aspects[] = {
            VK_IMAGE_ASPECT_PLANE_0_BIT,
            VK_IMAGE_ASPECT_PLANE_1_BIT,
            VK_IMAGE_ASPECT_COLOR_BIT,
         };

         for (unsigned a = 0; a < ARRAY_SIZE(aspects); a++) {
            for (uint32_t layer = 0; layer < cases[i].layers; layer++) {
               VkSubresourceLayout layout =
                  subresource_layout(image, aspects[a], layer);

               CHECK(layout.offset == 0 && layout.size == 0 &&
                        layout.rowPitch == 0 && layout.arrayPitch == 0 &&
                        layout.depthPitch == 0,
                     "%s %ux%u x%u DPB: subresource layout of aspect 0x%x "
                     "layer %u is not zero (offset %llu size %llu pitch %llu)",
                     name, cases[i].width, cases[i].height, cases[i].layers,
                     (unsigned)aspects[a], layer,
                     (unsigned long long)layout.offset,
                     (unsigned long long)layout.size,
                     (unsigned long long)layout.rowPitch);
            }
         }
      }

      panvk_DestroyImage(dev_handle(), image, NULL);
   }
}

/*
 * 3b. 1920x1080、16 层的分层 DPB（maxDpbSlots 16，FFmpeg 按槽数建层）：总大小是
 * 16 × 层距，整张图像映射进 32 位视频窗口后第 15 层的四块都在编码核的地址上限
 * 0xFFE00000 以内。窗口按开发板实测取 [0x10200000, 0xFFE00000)；3D 一侧退回
 * [1 GiB, 4 GiB) 预留的进程只剩 [0x10200000, 0x40000000)。映射起点取两个窗口里
 * 最低与最高（按页向下取整）两处，第 15 层的块末端都不越过窗口末端。
 */
static void
test_dpb_16_layers(void)
{
   static const struct {
      enum panvk_video_enc_codec codec;
      uint64_t layer_stride_B;
   } cases[] = {
      {PANVK_VIDEO_ENC_CODEC_H264, 3407872},
      {PANVK_VIDEO_ENC_CODEC_H265, 3604480},
   };
   static const struct {
      uint64_t lo, hi;
      const char *what;
   } windows[] = {
      {0x10200000ull, PAN_WDDM_VIDEO_ADDR_MAX, "full window"},
      {0x10200000ull, 0x40000000ull, "fallback window"},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const char *name =
         cases[i].codec == PANVK_VIDEO_ENC_CODEC_H265 ? "h265" : "h264";
      struct panvk_video_enc_recon_layout recon;
      struct profile_chain chain;
      struct panvk_image *img;
      VkImageCreateInfo ci;
      VkResult result;
      VkImage image;

      fill_encode_profile_chain(&chain, cases[i].codec);
      ci = dpb_image_ci(VK_FMT_NV12, 1920, 1080, PANVK_VIDEO_ENC_MAX_DPB_SLOTS,
                        &chain);
      image = create_image(&ci, &result);
      CHECK(result == VK_SUCCESS, "%s 1920x1080 x16 DPB: create returned 0x%x",
            name, (unsigned)result);
      if (result != VK_SUCCESS)
         continue;
      img = panvk_image_from_handle(image);

      CHECK(img->video_enc.layer_stride_B == cases[i].layer_stride_B,
            "%s 1920x1080 x16 DPB: layer stride %llu, want %llu", name,
            (unsigned long long)img->video_enc.layer_stride_B,
            (unsigned long long)cases[i].layer_stride_B);
      CHECK(img->video_enc.total_size_B ==
               cases[i].layer_stride_B * PANVK_VIDEO_ENC_MAX_DPB_SLOTS,
            "%s 1920x1080 x16 DPB: total size %llu, want 16 x %llu = %llu",
            name, (unsigned long long)img->video_enc.total_size_B,
            (unsigned long long)cases[i].layer_stride_B,
            (unsigned long long)(cases[i].layer_stride_B *
                                 PANVK_VIDEO_ENC_MAX_DPB_SLOTS));

      result = panvk_video_enc_recon_layout(cases[i].codec, 1920, 1080, &recon);
      CHECK(result == VK_SUCCESS, "%s 1920x1080: recon_layout returned 0x%x",
            name, (unsigned)result);
      if (result == VK_SUCCESS) {
         const uint64_t total = img->video_enc.total_size_B;
         const uint64_t layer15 =
            (uint64_t)(PANVK_VIDEO_ENC_MAX_DPB_SLOTS - 1u) *
            img->video_enc.layer_stride_B;

         for (unsigned w = 0; w < ARRAY_SIZE(windows); w++) {
            const uint64_t bases[2] = {
               windows[w].lo,
               (windows[w].hi - total) & ~(PAN_WDDM_VIDEO_PAGE_SIZE - 1u),
            };

            CHECK(total <= windows[w].hi - windows[w].lo,
                  "%s 1920x1080 x16 DPB: %llu bytes do not fit the %s",
                  name, (unsigned long long)total, windows[w].what);
            for (unsigned b = 0; b < 2; b++) {
               const uint64_t end = bases[b] + layer15 + recon.total_B;

               CHECK(bases[b] >= windows[w].lo && end <= windows[w].hi &&
                        end <= PAN_WDDM_VIDEO_ADDR_MAX,
                     "%s 1920x1080 x16 DPB in the %s at 0x%llx: layer 15 "
                     "ends at 0x%llx, past 0x%llx",
                     name, windows[w].what, (unsigned long long)bases[b],
                     (unsigned long long)end,
                     (unsigned long long)windows[w].hi);
            }
         }
      }

      panvk_DestroyImage(dev_handle(), image, NULL);
   }
}

/*
 * 4. codedExtent 小于图像尺寸：1280x720 落在 1920x1080 的层里。块的偏移按
 * codedExtent 算（与 1280x720 一行相同），合计不大于层距（脚本第 1 节的单调性保证
 * 了宽、高各自增大时合计不减）。
 */
static void
test_coded_extent(void)
{
   struct profile_chain chain;
   struct panvk_video_enc_image_layout summary;
   struct panvk_video_enc_recon_layout recon;
   VkImageCreateInfo ci;
   VkResult result;
   VkImage image;

   fill_encode_profile_chain(&chain, PANVK_VIDEO_ENC_CODEC_H264);
   ci = dpb_image_ci(VK_FMT_NV12, 1920, 1080, 2, &chain);
   image = create_image(&ci, &result);
   CHECK(result == VK_SUCCESS, "1920x1080 DPB: create returned 0x%x",
         (unsigned)result);
   if (result != VK_SUCCESS)
      return;

   CHECK(panvk_video_enc_image_layout_get(panvk_image_from_handle(image),
                                          &summary),
         "1920x1080 DPB: layout_get returned false");

   result = panvk_video_enc_recon_layout(summary.codec, 1280, 720, &recon);
   CHECK(result == VK_SUCCESS, "1280x720 coded extent: recon_layout returned 0x%x",
         (unsigned)result);
   if (result == VK_SUCCESS) {
      /* 与脚本第 1 节 h264 1280x720 一行逐项相同。 */
      CHECK(recon.fbc_header_B == 16384, "1280x720: FBC header %llu, want 16384",
            (unsigned long long)recon.fbc_header_B);
      CHECK(recon.fbc_body_offset_B == 16384,
            "1280x720: FBC body offset %llu, want 16384",
            (unsigned long long)recon.fbc_body_offset_B);
      CHECK(recon.fbc_body_B == 1413120, "1280x720: FBC body %llu, want 1413120",
            (unsigned long long)recon.fbc_body_B);
      CHECK(recon.thumbnail_offset_B == 1429504,
            "1280x720: thumbnail offset %llu, want 1429504",
            (unsigned long long)recon.thumbnail_offset_B);
      CHECK(recon.thumbnail_B == 65536, "1280x720: thumbnail %llu, want 65536",
            (unsigned long long)recon.thumbnail_B);
      CHECK(recon.colocated_mv_offset_B == 1495040,
            "1280x720: colocated MV offset %llu, want 1495040",
            (unsigned long long)recon.colocated_mv_offset_B);
      CHECK(recon.colocated_mv_B == 0,
            "1280x720: colocated MV %llu, want 0",
            (unsigned long long)recon.colocated_mv_B);
      CHECK(recon.total_B == 1495040, "1280x720: total %llu, want 1495040",
            (unsigned long long)recon.total_B);

      /* 这一帧的合计要装得进 1920x1080 那一层的层距。 */
      CHECK(recon.total_B <= summary.layer_stride_B,
            "1280x720: total %llu does not fit in the 1920x1080 layer stride %llu",
            (unsigned long long)recon.total_B,
            (unsigned long long)summary.layer_stride_B);
   }

   panvk_DestroyImage(dev_handle(), image, NULL);
}

/*
 * 5. 编码输入的布局与解码图像逐项相同：同一个格式、尺寸与层数的两张图像，编码
 * 输入（VIDEO_ENCODE_SRC）走的是解码图像同一支（本文件的解码布局）。
 */
static void
test_encode_src(void)
{
   struct profile_chain dec_chain, enc_chain;
   struct panvk_image *dec, *enc;
   VkImageCreateInfo ci;
   VkResult result;
   VkImage dec_image, enc_image;

   fill_decode_profile_chain(&dec_chain);
   fill_encode_profile_chain(&enc_chain, PANVK_VIDEO_ENC_CODEC_H264);

   ci = dpb_image_ci(VK_FMT_NV12, 1920, 1080, 2, &dec_chain);
   ci.pNext = &dec_chain.list;
   ci.flags = DECODE_CREATE_FLAGS;
   ci.usage = DECODE_USAGE;
   dec_image = create_image(&ci, &result);
   CHECK(result == VK_SUCCESS, "decode image: create returned 0x%x",
         (unsigned)result);
   if (result != VK_SUCCESS)
      return;

   ci.pNext = &enc_chain.list;
   ci.flags = DPB_CREATE_FLAGS;
   ci.usage = ENCODE_SRC_USAGE;
   enc_image = create_image(&ci, &result);
   CHECK(result == VK_SUCCESS, "encode input image: create returned 0x%x",
         (unsigned)result);
   if (result != VK_SUCCESS) {
      panvk_DestroyImage(dev_handle(), dec_image, NULL);
      return;
   }

   dec = panvk_image_from_handle(dec_image);
   enc = panvk_image_from_handle(enc_image);

   /* 编码输入是视频用途，但填的是公共层那一张摘要；编码那一张为空。 */
   CHECK(enc->video.valid, "encode input image: the decode-side summary is invalid");
   CHECK(!enc->video_enc.valid,
         "encode input image: the encode DPB summary is valid");

   CHECK(enc->video.plane_count == dec->video.plane_count,
         "encode input image: plane count %u, decode image %u",
         enc->video.plane_count, dec->video.plane_count);
   CHECK(enc->video.aligned_height_px == dec->video.aligned_height_px,
         "encode input image: aligned height %u, decode image %u",
         enc->video.aligned_height_px, dec->video.aligned_height_px);
   CHECK(enc->video.row_pitch_B == dec->video.row_pitch_B,
         "encode input image: row pitch %llu, decode image %llu",
         (unsigned long long)enc->video.row_pitch_B,
         (unsigned long long)dec->video.row_pitch_B);
   CHECK(enc->video.slice_size_B == dec->video.slice_size_B,
         "encode input image: slice size %llu, decode image %llu",
         (unsigned long long)enc->video.slice_size_B,
         (unsigned long long)dec->video.slice_size_B);
   CHECK(enc->video.array_stride_B == dec->video.array_stride_B,
         "encode input image: array stride %llu, decode image %llu",
         (unsigned long long)enc->video.array_stride_B,
         (unsigned long long)dec->video.array_stride_B);
   CHECK(enc->video.total_size_B == dec->video.total_size_B,
         "encode input image: total size %llu, decode image %llu",
         (unsigned long long)enc->video.total_size_B,
         (unsigned long long)dec->video.total_size_B);

   for (uint8_t plane = 0; plane < enc->video.plane_count; plane++) {
      CHECK(enc->video.plane_offset_B[plane] == dec->video.plane_offset_B[plane],
            "encode input image: plane %u offset %llu, decode image %llu", plane,
            (unsigned long long)enc->video.plane_offset_B[plane],
            (unsigned long long)dec->video.plane_offset_B[plane]);
      CHECK(enc->planes[plane].plane.layout.slices[0].tiled_or_linear
                  .row_stride_B ==
               dec->planes[plane].plane.layout.slices[0].tiled_or_linear
                  .row_stride_B,
            "encode input image: plane %u row stride differs from the decode "
            "image", plane);
   }

   {
      VkMemoryRequirements enc_reqs = memory_requirements(enc_image);
      VkMemoryRequirements dec_reqs = memory_requirements(dec_image);

      CHECK(enc_reqs.alignment == dec_reqs.alignment &&
               enc_reqs.size == dec_reqs.size,
            "encode input image: memory requirements %llu/%llu differ from the "
            "decode image %llu/%llu",
            (unsigned long long)enc_reqs.size,
            (unsigned long long)enc_reqs.alignment,
            (unsigned long long)dec_reqs.size,
            (unsigned long long)dec_reqs.alignment);
   }

   panvk_DestroyImage(dev_handle(), enc_image, NULL);
   panvk_DestroyImage(dev_handle(), dec_image, NULL);
}

/*
 * 6. 建图像拒绝：每条建一次、直接核对一次（两轮，第二轮走计数分支）。返回码是
 * VK_ERROR_FORMAT_NOT_SUPPORTED，与解码的一支同一分法。
 */
static void
test_refuse(void)
{
   struct profile_chain chain;
   struct panvk_video_enc_image_layout layout;

   /* 六项各一条拒绝理由。 */
   for (unsigned round = 0; round < 2; round++) {
      struct profile_chain two;
      VkImageCreateInfo ci;
      VkResult result;
      VkImage image;

      /* 两个编码 profile：层距只能按一种编码格式算。 */
      fill_encode_profile_chain(&two, PANVK_VIDEO_ENC_CODEC_H264);
      fill_encode_profile_chain(&chain, PANVK_VIDEO_ENC_CODEC_H265);
      two.info[1] = chain.info[0];
      two.list.profileCount = 2;
      ci = dpb_image_ci(VK_FMT_NV12, 1920, 1080, 2, &two);
      result = panvk_video_enc_image_check_create(&ci, &layout);
      CHECK(result == VK_ERROR_FORMAT_NOT_SUPPORTED,
            "two encode profiles (round %u): check_create returned 0x%x, want "
            "VK_ERROR_FORMAT_NOT_SUPPORTED",
            round, (unsigned)result);
      CHECK(!layout.valid, "two encode profiles (round %u): layout is valid",
            round);
      image = create_image(&ci, &result);
      CHECK(result == VK_ERROR_FORMAT_NOT_SUPPORTED,
            "two encode profiles (round %u): CreateImage returned 0x%x", round,
            (unsigned)result);
      if (result == VK_SUCCESS)
         panvk_DestroyImage(dev_handle(), image, NULL);

      /* 用途只有编码 DPB 一位：取样与 DPB 同用没有一种图像同时满足。 */
      fill_encode_profile_chain(&chain, PANVK_VIDEO_ENC_CODEC_H264);
      ci = dpb_image_ci(VK_FMT_NV12, 1920, 1080, 2, &chain);
      ci.usage = VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR |
                 VK_IMAGE_USAGE_SAMPLED_BIT;
      result = panvk_video_enc_image_check_create(&ci, &layout);
      CHECK(result == VK_ERROR_FORMAT_NOT_SUPPORTED,
            "SAMPLED|ENCODE_DPB (round %u): check_create returned 0x%x", round,
            (unsigned)result);
      image = create_image(&ci, &result);
      CHECK(result == VK_ERROR_FORMAT_NOT_SUPPORTED,
            "SAMPLED|ENCODE_DPB (round %u): CreateImage returned 0x%x", round,
            (unsigned)result);
      if (result == VK_SUCCESS)
         panvk_DestroyImage(dev_handle(), image, NULL);

      /* 1 级 mip。 */
      ci = dpb_image_ci(VK_FMT_NV12, 1920, 1080, 2, &chain);
      ci.mipLevels = 2;
      result = panvk_video_enc_image_check_create(&ci, &layout);
      CHECK(result == VK_ERROR_FORMAT_NOT_SUPPORTED,
            "mip 2 (round %u): check_create returned 0x%x", round,
            (unsigned)result);
      image = create_image(&ci, &result);
      CHECK(result == VK_ERROR_FORMAT_NOT_SUPPORTED,
            "mip 2 (round %u): CreateImage returned 0x%x", round,
            (unsigned)result);
      if (result == VK_SUCCESS)
         panvk_DestroyImage(dev_handle(), image, NULL);

      /* 1 采样。 */
      ci = dpb_image_ci(VK_FMT_NV12, 1920, 1080, 2, &chain);
      ci.samples = VK_SAMPLE_COUNT_4_BIT;
      result = panvk_video_enc_image_check_create(&ci, &layout);
      CHECK(result == VK_ERROR_FORMAT_NOT_SUPPORTED,
            "samples 4 (round %u): check_create returned 0x%x", round,
            (unsigned)result);
      image = create_image(&ci, &result);
      CHECK(result == VK_ERROR_FORMAT_NOT_SUPPORTED,
            "samples 4 (round %u): CreateImage returned 0x%x", round,
            (unsigned)result);
      if (result == VK_SUCCESS)
         panvk_DestroyImage(dev_handle(), image, NULL);

      /* 宽高为偶数：65 不是。 */
      ci = dpb_image_ci(VK_FMT_NV12, 65, 64, 2, &chain);
      result = panvk_video_enc_image_check_create(&ci, &layout);
      CHECK(result == VK_ERROR_FORMAT_NOT_SUPPORTED,
            "width 65 (round %u): check_create returned 0x%x", round,
            (unsigned)result);
      image = create_image(&ci, &result);
      CHECK(result == VK_ERROR_FORMAT_NOT_SUPPORTED,
            "width 65 (round %u): CreateImage returned 0x%x", round,
            (unsigned)result);
      if (result == VK_SUCCESS)
         panvk_DestroyImage(dev_handle(), image, NULL);

      /* profile 的编码操作是"没有"（VK_VIDEO_CODEC_OPERATION_NONE_KHR）。 */
      ci = dpb_image_ci(VK_FMT_NV12, 1920, 1080, 2, &chain);
      chain.info[0].videoCodecOperation = VK_VIDEO_CODEC_OPERATION_NONE_KHR;
      result = panvk_video_enc_image_check_create(&ci, &layout);
      CHECK(result == VK_ERROR_FORMAT_NOT_SUPPORTED,
            "codec operation NONE (round %u): check_create returned 0x%x", round,
            (unsigned)result);
      image = create_image(&ci, &result);
      CHECK(result == VK_ERROR_FORMAT_NOT_SUPPORTED,
            "codec operation NONE (round %u): CreateImage returned 0x%x", round,
            (unsigned)result);
      if (result == VK_SUCCESS)
         panvk_DestroyImage(dev_handle(), image, NULL);

      /* 缺 profile 列表：DPB 图像的层距要按一种编码格式算，列表不能省。 */
      ci = dpb_image_ci(VK_FMT_NV12, 1920, 1080, 2, &chain);
      ci.pNext = NULL;
      result = panvk_video_enc_image_check_create(&ci, &layout);
      CHECK(result == VK_ERROR_FORMAT_NOT_SUPPORTED,
            "no profile list (round %u): check_create returned 0x%x", round,
            (unsigned)result);
      image = create_image(&ci, &result);
      CHECK(result == VK_ERROR_FORMAT_NOT_SUPPORTED,
            "no profile list (round %u): CreateImage returned 0x%x", round,
            (unsigned)result);
      if (result == VK_SUCCESS)
         panvk_DestroyImage(dev_handle(), image, NULL);
   }
}

/*
 * 7. 没有视频用途的图像：两张摘要都为空，布局是 PanVK 的自然排法，内存要求仍是
 * 4096 对齐（与起点相同）。
 */
static void
test_plain_image(void)
{
   struct panvk_image *img;
   VkImageCreateInfo ci;
   VkResult result;
   VkImage image;

   ci = dpb_image_ci(VK_FMT_NV12, 320, 240, 1, NULL);
   ci.pNext = NULL;
   ci.flags = 0;
   ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
              VK_IMAGE_USAGE_TRANSFER_DST_BIT;

   image = create_image(&ci, &result);
   CHECK(result == VK_SUCCESS, "plain NV12 320x240: create returned 0x%x",
         (unsigned)result);
   if (result != VK_SUCCESS)
      return;

   img = panvk_image_from_handle(image);

   CHECK(!img->video.valid && !img->video_enc.valid,
         "plain NV12: a video layout summary is valid");
   CHECK(img->vk.drm_format_mod == DRM_FORMAT_MOD_LINEAR,
         "plain NV12: modifier 0x%llx, want linear (the choice before this "
         "workflow)",
         (unsigned long long)img->vk.drm_format_mod);

   /* 与解码图像单测的同一份期望值：R8 行距 320，平面 1 从 77824 起。 */
   CHECK(img->planes[0].plane.layout.slices[0].tiled_or_linear.row_stride_B == 320,
         "plain NV12: plane 0 row pitch %u, want 320 (natural layout)",
         img->planes[0].plane.layout.slices[0].tiled_or_linear.row_stride_B);
   CHECK(img->planes[1].plane.layout.slices[0].offset_B == 77824,
         "plain NV12: plane 1 offset %llu, want 77824 (natural layout)",
         (unsigned long long)img->planes[1].plane.layout.slices[0].offset_B);

   {
      VkMemoryRequirements reqs = memory_requirements(image);

      CHECK(reqs.alignment == 4096, "plain NV12: alignment %llu, want 4096",
            (unsigned long long)reqs.alignment);
      CHECK(reqs.size == 118784, "plain NV12: size %llu, want 118784",
            (unsigned long long)reqs.size);
   }

   panvk_DestroyImage(dev_handle(), image, NULL);
}

/*
 * 8. FFmpeg 编码器给输入帧建视图的调用序列（libavutil/hwcontext_vulkan.c 的
 * vulkan_frames_init 定帧池图像的用途与标志，libavcodec/vulkan_encode.c 的
 * vulkan_encode_init 经 vulkan_video.c 的 ff_vk_create_view 建视图）：
 *   - 帧池图像：NV12 1920x1080（开发板实测的 FFmpeg 输入尺寸）、OPTIMAL、单层，
 *     标志 MUTABLE_FORMAT|ALIAS|EXTENDED_USAGE，格式特性带编码输入时另加
 *     VIDEO_PROFILE_INDEPENDENT，用途 TRANSFER_SRC|TRANSFER_DST|SAMPLED|STORAGE，
 *     格式特性带编码输入时另加 VIDEO_ENCODE_SRC；不挂 profile 列表；
 *   - 视图：二维、格式 NV12、COLOR、层 0、1 层 1 级，VkImageViewUsageCreateInfo
 *     的用途只有 VIDEO_ENCODE_SRC。
 * 图像带 VIDEO_ENCODE_SRC 时建视图成功；图像不带这一位（格式特性不报编码输入时
 * FFmpeg 建出的那种图像，开发板的 0xC0000409 即由此而来）时建视图回
 * VK_ERROR_VALIDATION_FAILED、写一行原因，进程不结束；两轮，第二轮走计数分支。
 * 另核纯函数：不带 VkImageViewUsageCreateInfo 与驱动内部视图都不算超出。
 */
static void
test_ffmpeg_input_view(void)
{
   const VkImageUsageFlags pool_usage =
      VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
      VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
   const VkImageCreateFlags pool_flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT |
                                         VK_IMAGE_CREATE_ALIAS_BIT |
                                         VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
   VkImageCreateInfo ci = dpb_image_ci(VK_FMT_NV12, 1920, 1080, 1, NULL);
   VkImageViewUsageCreateInfo view_usage = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO,
      .usage = VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR,
   };
   VkImageViewCreateInfo vci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .pNext = &view_usage,
      .viewType = VK_IMAGE_VIEW_TYPE_2D,
      .format = VK_FMT_NV12,
      .components = {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                     VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY},
      .subresourceRange = {
         .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
         .baseMipLevel = 0,
         .levelCount = 1,
         .baseArrayLayer = 0,
         .layerCount = 1,
      },
   };
   VkImageView view = VK_NULL_HANDLE;
   VkImage image;
   VkResult result;

   /* 格式特性报编码输入之后 FFmpeg 建出的图像：视图成功。 */
   ci.flags = pool_flags | VK_IMAGE_CREATE_VIDEO_PROFILE_INDEPENDENT_BIT_KHR;
   ci.usage = pool_usage | VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR;
   image = create_image(&ci, &result);
   CHECK(result == VK_SUCCESS,
         "FFmpeg pool image with ENCODE_SRC: create returned 0x%x",
         (unsigned)result);
   if (result == VK_SUCCESS) {
      vci.image = image;
      CHECK(panvk_image_view_usage_excess(
               &panvk_image_from_handle(image)->vk, &vci) == 0,
            "ENCODE_SRC view on an ENCODE_SRC image reports excess usage");
      result = panvk_per_arch(CreateImageView)(dev_handle(), &vci, NULL, &view);
      CHECK(result == VK_SUCCESS && view != VK_NULL_HANDLE,
            "ENCODE_SRC view on an ENCODE_SRC image returned 0x%x",
            (unsigned)result);
      if (view != VK_NULL_HANDLE)
         panvk_per_arch(DestroyImageView)(dev_handle(), view, NULL);
      panvk_DestroyImage(dev_handle(), image, NULL);
   }

   /* 格式特性不报编码输入时 FFmpeg 建出的图像：视图拒绝，不结束进程。 */
   ci.flags = pool_flags;
   ci.usage = pool_usage;
   image = create_image(&ci, &result);
   CHECK(result == VK_SUCCESS,
         "FFmpeg pool image without ENCODE_SRC: create returned 0x%x",
         (unsigned)result);
   if (result != VK_SUCCESS)
      return;

   vci.image = image;
   CHECK(panvk_image_view_usage_excess(&panvk_image_from_handle(image)->vk,
                                       &vci) ==
            VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR,
         "ENCODE_SRC view on a plain image: excess usage is 0x%x",
         (unsigned)panvk_image_view_usage_excess(
            &panvk_image_from_handle(image)->vk, &vci));
   for (unsigned round = 0; round < 2; round++) {
      view = VK_NULL_HANDLE;
      result = panvk_per_arch(CreateImageView)(dev_handle(), &vci, NULL, &view);
      CHECK(result == VK_ERROR_VALIDATION_FAILED && view == VK_NULL_HANDLE,
            "round %u: ENCODE_SRC view on a plain image returned 0x%x", round,
            (unsigned)result);
   }

   /* 不带 VkImageViewUsageCreateInfo：视图用途取图像用途，不算超出。 */
   vci.pNext = NULL;
   CHECK(panvk_image_view_usage_excess(&panvk_image_from_handle(image)->vk,
                                       &vci) == 0,
         "a view without VkImageViewUsageCreateInfo reports excess usage");

   /* 驱动内部视图：公共层不核，这里同样不核。 */
   vci.pNext = &view_usage;
   vci.flags = VK_IMAGE_VIEW_CREATE_DRIVER_INTERNAL_BIT_MESA;
   CHECK(panvk_image_view_usage_excess(&panvk_image_from_handle(image)->vk,
                                       &vci) == 0,
         "a driver-internal view reports excess usage");

   panvk_DestroyImage(dev_handle(), image, NULL);
}

/*
 * 9. FFmpeg 解码帧池在格式特性报编码输入之后建的图像（libavcodec/vulkan_decode.c
 * 的 ff_vk_frame_params 定用途，libavutil/hwcontext_vulkan.c 的 vulkan_frames_init
 * 补用途与标志）：
 *   - 用途 TRANSFER_SRC|STORAGE|SAMPLED|DECODE_DST|DECODE_DPB（解码与 DPB 重合），
 *     驱动带编码队列与 videoMaintenance1 时另加 VIDEO_ENCODE_SRC；帧池再补
 *     TRANSFER_DST；
 *   - 标志 MUTABLE_FORMAT|ALIAS|EXTENDED_USAGE；profile 列表里只有解码操作
 *     （videoCodecOperation 都在 0xFFFF 之内）且用途带 ENCODE_SRC 时另加
 *     VIDEO_PROFILE_INDEPENDENT；
 *   - pNext 挂解码 profile 列表；NV12 1920x1080（开发板实测的 FFmpeg 尺寸）、
 *     OPTIMAL、单层。
 * 规范允许这一组合：VIDEO_PROFILE_INDEPENDENT 只禁止"有 DECODE_DPB 而无
 * DECODE_DST"与 ENCODE_DPB（resources.adoc 的 VUID-VkImageCreateInfo-flags-08329、
 * -08331），ENCODE_SRC 带 VIDEO_PROFILE_INDEPENDENT 时不需要编码 profile（-usage-04816）。
 * 期望：能建成；视频布局摘要、各平面行距与偏移、内存要求与只有解码用途的同一张
 * 图像（同样参数去掉 ENCODE_SRC 与 VIDEO_PROFILE_INDEPENDENT）逐项相同。编码输入
 * 与解码图像同一布局（用例 5），所以这张图像作编码输入时与编码 profile 兼容。
 */
static void
test_ffmpeg_decode_pool_encode_src(void)
{
   const VkImageUsageFlags dec_usage =
      VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
      VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
      VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR |
      VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR;
   const VkImageCreateFlags pool_flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT |
                                         VK_IMAGE_CREATE_ALIAS_BIT |
                                         VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
   struct profile_chain chain;
   struct panvk_image *dec, *both;
   VkImageCreateInfo ci;
   VkImage dec_image, both_image;
   VkResult result;

   fill_decode_profile_chain(&chain);
   ci = dpb_image_ci(VK_FMT_NV12, 1920, 1080, 1, &chain);

   /* 只有解码用途：格式特性不报编码输入时 FFmpeg 建出的那种。 */
   ci.flags = pool_flags;
   ci.usage = dec_usage;
   dec_image = create_image(&ci, &result);
   CHECK(result == VK_SUCCESS, "FFmpeg decode pool image: create returned 0x%x",
         (unsigned)result);
   if (result != VK_SUCCESS)
      return;

   /* 解码加编码输入，带 VIDEO_PROFILE_INDEPENDENT。 */
   ci.flags = pool_flags | VK_IMAGE_CREATE_VIDEO_PROFILE_INDEPENDENT_BIT_KHR;
   ci.usage = dec_usage | VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR;
   both_image = create_image(&ci, &result);
   CHECK(result == VK_SUCCESS,
         "FFmpeg decode pool image with ENCODE_SRC and PROFILE_INDEPENDENT: "
         "create returned 0x%x",
         (unsigned)result);
   if (result != VK_SUCCESS) {
      panvk_DestroyImage(dev_handle(), dec_image, NULL);
      return;
   }

   dec = panvk_image_from_handle(dec_image);
   both = panvk_image_from_handle(both_image);

   CHECK(dec->video.valid && both->video.valid,
         "decode pool images: video summary valid %d / %d, want both valid",
         dec->video.valid, both->video.valid);
   CHECK(!both->video_enc.valid,
         "decode pool image with ENCODE_SRC: the encode DPB summary is valid");
   CHECK(both->vk.drm_format_mod == dec->vk.drm_format_mod,
         "decode pool image with ENCODE_SRC: modifier 0x%llx, decode only 0x%llx",
         (unsigned long long)both->vk.drm_format_mod,
         (unsigned long long)dec->vk.drm_format_mod);
   CHECK(both->video.plane_count == dec->video.plane_count,
         "decode pool image with ENCODE_SRC: plane count %u, decode only %u",
         both->video.plane_count, dec->video.plane_count);
   CHECK(both->video.aligned_height_px == dec->video.aligned_height_px,
         "decode pool image with ENCODE_SRC: aligned height %u, decode only %u",
         both->video.aligned_height_px, dec->video.aligned_height_px);
   CHECK(both->video.row_pitch_B == dec->video.row_pitch_B,
         "decode pool image with ENCODE_SRC: row pitch %llu, decode only %llu",
         (unsigned long long)both->video.row_pitch_B,
         (unsigned long long)dec->video.row_pitch_B);
   CHECK(both->video.slice_size_B == dec->video.slice_size_B,
         "decode pool image with ENCODE_SRC: slice size %llu, decode only %llu",
         (unsigned long long)both->video.slice_size_B,
         (unsigned long long)dec->video.slice_size_B);
   CHECK(both->video.array_stride_B == dec->video.array_stride_B,
         "decode pool image with ENCODE_SRC: array stride %llu, decode only %llu",
         (unsigned long long)both->video.array_stride_B,
         (unsigned long long)dec->video.array_stride_B);
   CHECK(both->video.total_size_B == dec->video.total_size_B,
         "decode pool image with ENCODE_SRC: total size %llu, decode only %llu",
         (unsigned long long)both->video.total_size_B,
         (unsigned long long)dec->video.total_size_B);

   for (uint8_t plane = 0; plane < both->video.plane_count; plane++) {
      CHECK(both->video.plane_offset_B[plane] ==
               dec->video.plane_offset_B[plane],
            "decode pool image with ENCODE_SRC: plane %u offset %llu, decode "
            "only %llu",
            plane, (unsigned long long)both->video.plane_offset_B[plane],
            (unsigned long long)dec->video.plane_offset_B[plane]);
      CHECK(both->planes[plane].plane.layout.slices[0].tiled_or_linear
                  .row_stride_B ==
               dec->planes[plane].plane.layout.slices[0].tiled_or_linear
                  .row_stride_B,
            "decode pool image with ENCODE_SRC: plane %u row stride differs "
            "from the decode-only image",
            plane);
   }

   {
      VkMemoryRequirements both_reqs = memory_requirements(both_image);
      VkMemoryRequirements dec_reqs = memory_requirements(dec_image);

      CHECK(both_reqs.alignment == dec_reqs.alignment &&
               both_reqs.size == dec_reqs.size,
            "decode pool image with ENCODE_SRC: memory requirements %llu/%llu "
            "differ from the decode-only image %llu/%llu",
            (unsigned long long)both_reqs.size,
            (unsigned long long)both_reqs.alignment,
            (unsigned long long)dec_reqs.size,
            (unsigned long long)dec_reqs.alignment);
   }

   panvk_DestroyImage(dev_handle(), both_image, NULL);
   panvk_DestroyImage(dev_handle(), dec_image, NULL);
}

int
main(void)
{
   char err[256] = "";

   glsl_type_singleton_init_or_ref();

   offline = malloc(sizeof(*offline));
   if (offline == NULL ||
       !panvk_per_arch(offline_init)(offline, PANVK_OFFLINE_BOARD_GPU_ID,
                                     PANVK_OFFLINE_BOARD_GPU_VARIANT,
                                     PANVK_OFFLINE_BOARD_SHADER_PRESENT, err,
                                     sizeof(err))) {
      fprintf(stderr, "offline_init failed: %s\n", err);
      free(offline);
      glsl_type_singleton_decref();
      return 1;
   }

   test_recon_rows();
   test_recon_refuse();
   test_dpb_image();
   test_dpb_16_layers();
   test_coded_extent();
   test_encode_src();
   test_refuse();
   test_plain_image();
   test_ffmpeg_input_view();
   test_ffmpeg_decode_pool_encode_src();

   free(offline);
   glsl_type_singleton_decref();

   if (failures == 0)
      printf("panvk_video_enc_image: all checks passed\n");
   else
      printf("panvk_video_enc_image: %d failure(s)\n", failures);
   return failures ? 1 : 0;
}
