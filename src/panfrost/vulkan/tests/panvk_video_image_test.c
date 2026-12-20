/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频图像的布局与核对单测（panvk_video_image.c 与 panvk_image.c 的视频分支）。
 *
 * 输入取真实值：
 *   - 布局的期望值取参考脚本 vkv_dec_ref.out.txt 第 1 节的 16 行（参考脚本第 1 节
 *     与 D3D12 的期望布局表九行互核一致），覆盖 NV12 与 P010 等价的两种格式、
 *     64x64 到 7680x4320、1、9、17 三种层数（9 与 17 是脚本第 5 节的 DPB 槽数）；
 *   - 建图像的用途与标志按 FFmpeg 的 vulkan_decode.c 的做法组织（只报
 *     DPB_AND_OUTPUT_COINCIDE 的驱动用
 *     VIDEO_DECODE_DPB | VIDEO_DECODE_DST | TRANSFER_SRC | SAMPLED），另加视频格式
 *     查询报出的 MUTABLE_FORMAT、EXTENDED_USAGE、VIDEO_PROFILE_INDEPENDENT 三位；
 *   - profile 链按 Vulkan 的一致性测试与 FFmpeg 的写法组织：H.264 High、progressive、
 *     4:2:0、8 位（VkVideoProfileInfoKHR 链上挂 VkVideoDecodeUsageInfoKHR 与
 *     VkVideoDecodeH264ProfileInfoKHR）；
 *   - 图像的建立、内存要求与子资源布局都走驱动自身的入口（离线设备，GPU 号取开发板
 *     实测的 Mali-G610），不另抄一份布局算式；
 *   - 普通图像的基线（不带视频用途的 NV12 320x240）用来核对视频分支不参与时布局与
 *     起点相同。
 *
 * 用例：
 *   1. 公共层布局的 16 行：行距、对齐高度、平面 1 偏移、层大小、层距与总大小。
 *   2. 建图像核对的受理与拒绝：DISJOINT、mip 2、采样 4、三维、奇数宽高、不是两种
 *      视频格式、显式修饰符 tiling 各一项，返回码与原因各一次；不是视频用途时不
 *      参与。
 *   3. 8 位单层视频图像：修饰符线性、两平面的偏移与行距、布局摘要、内存要求
 *      （64 KiB 对齐、大小取大者）、按平面取子资源布局。
 *   4. 8 位 17 层：层距与第 1 层起点。
 *   5. 10 位 1920x1080：两个平面按 R16、R16G16 排，布局与 64 KiB 取整。
 *   6. 普通 NV12 图像：不带视频用途时不参与（布局是 PanVK 的自然排法，内存要求
 *      仍是 4096 对齐）。
 */
// 文档：VID-VKV-DEC、VID-VKV-ENC

#include "genxml/gen_macros.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/glsl_types.h"
#include "panvk_entrypoints.h"
#include "panvk_offline.h"

#include "drm-uapi/drm_fourcc.h"

#include "util/macros.h"

#include "panvk_image.h"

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
#define VIDEO_USAGE                                                            \
   (VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR |                                  \
    VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR |                                  \
    VK_IMAGE_USAGE_TRANSFER_SRC_BIT |                                          \
    VK_IMAGE_USAGE_SAMPLED_BIT |                                               \
    VK_IMAGE_USAGE_TRANSFER_DST_BIT)

/* 视频格式查询报出的建图像标志（panvk_video_physical.c）。 */
#define VIDEO_CREATE_FLAGS                                                     \
   (VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT |                                       \
    VK_IMAGE_CREATE_EXTENDED_USAGE_BIT |                                       \
    VK_IMAGE_CREATE_VIDEO_PROFILE_INDEPENDENT_BIT_KHR)

/* profile 链的存放处：pNext 上的结构要稳定地址。 */
struct profile_chain {
   VkVideoProfileListInfoKHR list;
   VkVideoProfileInfoKHR info;
   VkVideoDecodeUsageInfoKHR usage;
   VkVideoDecodeH264ProfileInfoKHR h264;
};

static void
fill_profile_chain(struct profile_chain *chain)
{
   memset(chain, 0, sizeof(*chain));

   /* H.264 High、progressive、4:2:0、8 位：开发板实测能解的 profile（脚本第 3、4
    * 节的取值即出自 High 与 progressive）。 */
   chain->h264.sType =
      VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PROFILE_INFO_KHR;
   chain->h264.stdProfileIdc = STD_VIDEO_H264_PROFILE_IDC_HIGH;
   chain->h264.pictureLayout =
      VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR;

   chain->usage.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_USAGE_INFO_KHR;
   chain->usage.pNext = &chain->h264;
   chain->usage.videoUsageHints = VK_VIDEO_DECODE_USAGE_DEFAULT_KHR;

   chain->info.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
   chain->info.pNext = &chain->usage;
   chain->info.videoCodecOperation =
      VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR;
   chain->info.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
   chain->info.lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
   chain->info.chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;

   chain->list.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR;
   chain->list.profileCount = 1;
   chain->list.pProfiles = &chain->info;
}

static VkDevice
dev_handle(void)
{
   return panvk_device_to_handle(&offline->dev);
}

/* 一张视频图像的建图像参数：二维、单 mip、单采样、当前 tiling 与标志。 */
static VkImageCreateInfo
video_image_ci(VkFormat format, uint32_t width, uint32_t height,
               uint32_t layers, const struct profile_chain *chain)
{
   return (VkImageCreateInfo){
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .pNext = &chain->list,
      .flags = VIDEO_CREATE_FLAGS,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = format,
      .extent = {width, height, 1},
      .mipLevels = 1,
      .arrayLayers = layers,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VIDEO_USAGE,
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

/*
 * 1. 公共层布局的 16 行（参考脚本第 1 节）。
 */
static void
test_layout_rows(void)
{
   static const struct {
      const char *name;
      VkFormat format;
      uint32_t width, height, layers;
      uint64_t row_pitch_B;
      uint32_t aligned_height_px;
      uint64_t plane1_offset_B;
      uint64_t slice_size_B;
      uint64_t array_stride_B;
      uint64_t total_size_B;
   } rows[] = {
      {"NV12 64x64 layers=1", VK_FMT_NV12, 64, 64, 1, 256, 64, 16384,
       24576, 0, 24576},
      {"NV12 320x240 layers=1", VK_FMT_NV12, 320, 240, 1, 512, 256, 131072,
       196608, 0, 196608},
      {"NV12 320x240 layers=17", VK_FMT_NV12, 320, 240, 17, 512, 256, 131072,
       196608, 196608, 3342336},
      {"NV12 352x288 layers=9", VK_FMT_NV12, 352, 288, 9, 512, 320, 163840,
       245760, 245760, 2211840},
      {"NV12 1920x1080 layers=1", VK_FMT_NV12, 1920, 1080, 1, 2048, 1088,
       2228224, 3342336, 0, 3342336},
      {"NV12 1920x1088 layers=17", VK_FMT_NV12, 1920, 1088, 17, 2048, 1088,
       2228224, 3342336, 3342336, 56819712},
      {"NV12 4096x2304 layers=9", VK_FMT_NV12, 4096, 2304, 9, 4096, 2304,
       9437184, 14155776, 14155776, 127401984},
      {"NV12 7680x4320 layers=1", VK_FMT_NV12, 7680, 4320, 1, 7680, 4352,
       33423360, 50135040, 0, 50135040},
      {"P010 64x64 layers=1", VK_FMT_P010, 64, 64, 1, 256, 64, 16384,
       24576, 0, 24576},
      {"P010 320x240 layers=1", VK_FMT_P010, 320, 240, 1, 768, 256, 196608,
       294912, 0, 294912},
      {"P010 320x240 layers=17", VK_FMT_P010, 320, 240, 17, 768, 256, 196608,
       294912, 294912, 5013504},
      {"P010 352x288 layers=9", VK_FMT_P010, 352, 288, 9, 768, 320, 245760,
       368640, 368640, 3317760},
      {"P010 1920x1080 layers=1", VK_FMT_P010, 1920, 1080, 1, 3840, 1088,
       4177920, 6266880, 0, 6266880},
      {"P010 1920x1088 layers=17", VK_FMT_P010, 1920, 1088, 17, 3840, 1088,
       4177920, 6266880, 6266880, 106536960},
      {"P010 4096x2304 layers=9", VK_FMT_P010, 4096, 2304, 9, 8192, 2304,
       18874368, 28311552, 28311552, 254803968},
      {"P010 7680x4320 layers=1", VK_FMT_P010, 7680, 4320, 1, 15360, 4352,
       66846720, 100270080, 0, 100270080},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(rows); i++) {
      struct panvk_video_image_layout layout;

      VkResult result = panvk_video_image_fill_layout(
         rows[i].format, rows[i].width, rows[i].height, rows[i].layers, &layout);

      CHECK(result == VK_SUCCESS, "%s: fill_layout returned 0x%x", rows[i].name,
            (unsigned)result);
      if (result != VK_SUCCESS)
         continue;

      CHECK(layout.valid, "%s: layout not marked valid", rows[i].name);
      CHECK(layout.plane_count == 2, "%s: plane count %u, want 2", rows[i].name,
            layout.plane_count);
      CHECK(layout.row_pitch_B == rows[i].row_pitch_B,
            "%s: row pitch %llu, want %llu", rows[i].name,
            (unsigned long long)layout.row_pitch_B,
            (unsigned long long)rows[i].row_pitch_B);
      CHECK(layout.aligned_height_px == rows[i].aligned_height_px,
            "%s: aligned height %u, want %u", rows[i].name,
            layout.aligned_height_px, rows[i].aligned_height_px);
      CHECK(layout.plane_offset_B[0] == 0, "%s: plane 0 offset %llu, want 0",
            rows[i].name, (unsigned long long)layout.plane_offset_B[0]);
      CHECK(layout.plane_offset_B[1] == rows[i].plane1_offset_B,
            "%s: plane 1 offset %llu, want %llu", rows[i].name,
            (unsigned long long)layout.plane_offset_B[1],
            (unsigned long long)rows[i].plane1_offset_B);
      CHECK(layout.slice_size_B == rows[i].slice_size_B,
            "%s: slice size %llu, want %llu", rows[i].name,
            (unsigned long long)layout.slice_size_B,
            (unsigned long long)rows[i].slice_size_B);
      CHECK(layout.array_stride_B == rows[i].array_stride_B,
            "%s: array stride %llu, want %llu", rows[i].name,
            (unsigned long long)layout.array_stride_B,
            (unsigned long long)rows[i].array_stride_B);
      CHECK(layout.total_size_B == rows[i].total_size_B,
            "%s: total size %llu, want %llu", rows[i].name,
            (unsigned long long)layout.total_size_B,
            (unsigned long long)rows[i].total_size_B);

      /* 单层时没有层距，层大小即总大小；多层时层距即层大小。 */
      CHECK(rows[i].array_stride_B != 0 ||
               layout.slice_size_B == layout.total_size_B,
            "%s: single layer slice %llu differs from total %llu", rows[i].name,
            (unsigned long long)layout.slice_size_B,
            (unsigned long long)layout.total_size_B);
      CHECK(rows[i].array_stride_B == 0 ||
               layout.array_stride_B == layout.slice_size_B,
            "%s: multi-layer stride %llu differs from slice %llu", rows[i].name,
            (unsigned long long)layout.array_stride_B,
            (unsigned long long)layout.slice_size_B);
   }

   /* 层数大于 1 却没有层距是公共层的口径错误，这里是单测自身的守卫。 */
   CHECK(rows[2].array_stride_B == rows[2].slice_size_B,
         "row 320x240 layers=17 has no layer pitch");
}

/*
 * 2. 建图像入口的核对：受理与拒绝各一项，返回码与原因（每类只写第一次）。
 */
static void
test_check_create(void)
{
   struct profile_chain chain;
   struct panvk_video_image_layout layout;

   fill_profile_chain(&chain);

   /* 受理：两种格式各一张。 */
   {
      VkImageCreateInfo ci = video_image_ci(VK_FMT_NV12, 320, 240, 1, &chain);
      VkResult result = panvk_video_image_check_create(&ci, &layout);

      CHECK(result == VK_SUCCESS, "NV12 320x240: check_create returned 0x%x",
            (unsigned)result);
      CHECK(layout.valid, "NV12 320x240: layout not marked valid");
      CHECK(layout.total_size_B == 196608,
            "NV12 320x240: total size %llu, want 196608",
            (unsigned long long)layout.total_size_B);

      ci.format = VK_FMT_P010;
      result = panvk_video_image_check_create(&ci, &layout);
      CHECK(result == VK_SUCCESS, "P010 320x240: check_create returned 0x%x",
            (unsigned)result);
      CHECK(layout.total_size_B == 294912,
            "P010 320x240: total size %llu, want 294912",
            (unsigned long long)layout.total_size_B);
   }

   /* 不是解码写出的画面：不参与，摘要为空、返回成功。只带 VIDEO_DECODE_SRC 的
    * 图像也在这一列（本模块没有把它当源图读的命令）。 */
   {
      static const VkImageUsageFlags usages[] = {
         VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
         VK_IMAGE_USAGE_VIDEO_DECODE_SRC_BIT_KHR,
      };

      for (unsigned i = 0; i < ARRAY_SIZE(usages); i++) {
         VkImageCreateInfo ci = video_image_ci(VK_FMT_NV12, 320, 240, 1, &chain);
         VkResult result;

         ci.usage = usages[i];
         result = panvk_video_image_check_create(&ci, &layout);
         CHECK(result == VK_SUCCESS,
               "usage 0x%x: check_create returned 0x%x, want VK_SUCCESS",
               (unsigned)usages[i], (unsigned)result);
         CHECK(!layout.valid, "usage 0x%x: layout marked valid",
               (unsigned)usages[i]);
         CHECK(layout.plane_count == 0 && layout.row_pitch_B == 0 &&
                  layout.total_size_B == 0,
               "usage 0x%x: layout is not empty (planes %u, pitch %llu, total "
               "%llu)",
               (unsigned)usages[i], layout.plane_count,
               (unsigned long long)layout.row_pitch_B,
               (unsigned long long)layout.total_size_B);
      }
   }

   /* 拒绝：每条建一次、直接核对一次（第二遍走计数分支，不再写原因）。 */
   {
      static const struct {
         const char *name;
         VkFormat format;
         VkImageCreateFlags flags;
         VkImageType type;
         VkImageTiling tiling;
         uint32_t width, height, mip_levels, samples;
      } bad[] = {
          /* 两个平面必须排在同一分配里。 */
         {"disjoint", VK_FMT_NV12, VK_IMAGE_CREATE_DISJOINT_BIT, VK_IMAGE_TYPE_2D,
          VK_IMAGE_TILING_OPTIMAL, 320, 240, 1, 1},
         /* 单层 mip、单采样：规范对需要 sampler YCbCr 转换的格式的要求。 */
         {"mip 2", VK_FMT_NV12, 0, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, 320,
          240, 2, 1},
         {"samples 4", VK_FMT_NV12, 0, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
          320, 240, 1, 4},
         /* 只收二维。 */
         {"3D", VK_FMT_NV12, 0, VK_IMAGE_TYPE_3D, VK_IMAGE_TILING_OPTIMAL, 320,
          240, 1, 1},
         /* 4:2:0 的宽高须为偶数（公共层 vfmtCheckSize）。 */
         {"odd width", VK_FMT_NV12, 0, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
          321, 240, 1, 1},
         {"odd height", VK_FMT_NV12, 0, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
          320, 241, 1, 1},
         /* 只有两种两平面视频格式（G16 的等价物不是本硬件的解码输出）。 */
         {"G16 format", VK_FORMAT_G16_B16R16_2PLANE_420_UNORM, 0,
          VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, 320, 240, 1, 1},
         /* 显式修饰符的创建参数给的是应用自己的平面布局。 */
         {"modifier tiling", VK_FMT_NV12, 0, VK_IMAGE_TYPE_2D,
          VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT, 320, 240, 1, 1},
      };

      for (unsigned round = 0; round < 2; round++) {
         for (unsigned i = 0; i < ARRAY_SIZE(bad); i++) {
            VkImageCreateInfo ci = video_image_ci(VK_FMT_NV12, bad[i].width,
                                                 bad[i].height, 1, &chain);
            VkResult result;
            VkImage image;

            ci.format = bad[i].format;
            ci.flags = bad[i].flags | VIDEO_CREATE_FLAGS;
            ci.imageType = bad[i].type;
            ci.tiling = bad[i].tiling;
            ci.mipLevels = bad[i].mip_levels;
            ci.samples = (VkSampleCountFlagBits)bad[i].samples;

            result = panvk_video_image_check_create(&ci, &layout);
            CHECK(result == VK_ERROR_FORMAT_NOT_SUPPORTED,
                  "%s (round %u): check_create returned 0x%x, want "
                  "VK_ERROR_FORMAT_NOT_SUPPORTED",
                  bad[i].name, round, (unsigned)result);
            CHECK(!layout.valid, "%s (round %u): refused layout marked valid",
                  bad[i].name, round);

            image = create_image(&ci, &result);
            CHECK(result == VK_ERROR_FORMAT_NOT_SUPPORTED,
                  "%s (round %u): panvk_CreateImage returned 0x%x, want "
                  "VK_ERROR_FORMAT_NOT_SUPPORTED",
                  bad[i].name, round, (unsigned)result);
            if (result == VK_SUCCESS)
               panvk_DestroyImage(dev_handle(), image, NULL);
         }
      }
   }
}

/* 取一个子资源布局（层 0）。 */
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

/* 取内存要求。 */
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

/*
 * 3. 8 位单层视频图像：修饰符、两平面的布局、内存要求与子资源布局。
 */
static void
test_video_image_8bit(void)
{
   struct profile_chain chain;
   VkImageCreateInfo ci;
   VkResult result;
   VkImage image;
   struct panvk_image *img;

   fill_profile_chain(&chain);
   ci = video_image_ci(VK_FMT_NV12, 320, 240, 1, &chain);
   image = create_image(&ci, &result);

   CHECK(result == VK_SUCCESS, "NV12 320x240 video image: create returned 0x%x",
         (unsigned)result);
   if (result != VK_SUCCESS)
      return;

   img = panvk_image_from_handle(image);

    /* 视频图像只按线性排，与 tiling 报 OPTIMAL 无关。 */
   CHECK(img->vk.drm_format_mod == DRM_FORMAT_MOD_LINEAR,
         "NV12 video image: modifier 0x%llx, want linear 0x0",
         (unsigned long long)img->vk.drm_format_mod);
   CHECK(img->plane_count == 2, "NV12 video image: plane count %u, want 2",
         img->plane_count);

   /* 布局摘要与 PanVK 落下的布局（脚本第 1 节 320x240 layers=1 一行）。 */
   CHECK(img->video.valid, "NV12 video image: layout summary not marked valid");
   CHECK(img->video.plane_count == 2, "NV12 video image: summary plane count %u",
         img->video.plane_count);
   CHECK(img->video.aligned_height_px == 256,
         "NV12 video image: aligned height %u, want 256",
         img->video.aligned_height_px);
   CHECK(img->video.row_pitch_B == 512, "NV12 video image: row pitch %llu, want 512",
         (unsigned long long)img->video.row_pitch_B);
   CHECK(img->video.plane_offset_B[0] == 0,
         "NV12 video image: plane 0 offset %llu, want 0",
         (unsigned long long)img->video.plane_offset_B[0]);
   CHECK(img->video.plane_offset_B[1] == 131072,
         "NV12 video image: plane 1 offset %llu, want 131072",
         (unsigned long long)img->video.plane_offset_B[1]);
   CHECK(img->video.slice_size_B == 196608,
         "NV12 video image: slice size %llu, want 196608",
         (unsigned long long)img->video.slice_size_B);
   CHECK(img->video.array_stride_B == 0,
         "NV12 video image: array stride %llu, want 0",
         (unsigned long long)img->video.array_stride_B);
   CHECK(img->video.total_size_B == 196608,
         "NV12 video image: total size %llu, want 196608",
         (unsigned long long)img->video.total_size_B);

   for (uint8_t plane = 0; plane < 2; plane++) {
      const struct pan_image_layout *layout = &img->planes[plane].plane.layout;

      CHECK(layout->slices[0].offset_B == img->video.plane_offset_B[plane],
            "NV12 video image: plane %u offset %llu, want %llu", plane,
            (unsigned long long)layout->slices[0].offset_B,
            (unsigned long long)img->video.plane_offset_B[plane]);
      CHECK(layout->slices[0].tiled_or_linear.row_stride_B == 512,
            "NV12 video image: plane %u row pitch %u, want 512", plane,
            layout->slices[0].tiled_or_linear.row_stride_B);
   }

   /* 内存要求：64 KiB 对齐，大小取公共层布局与 PanVK 算出的较大者并向上取整 */
   {
      VkMemoryRequirements reqs = memory_requirements(image);

      CHECK(reqs.alignment == PANVK_VIDEO_IMAGE_ALIGNMENT,
            "NV12 video image: alignment %llu, want %llu",
            (unsigned long long)reqs.alignment,
            (unsigned long long)PANVK_VIDEO_IMAGE_ALIGNMENT);
      CHECK(reqs.size == 196608, "NV12 video image: size %llu, want 196608",
            (unsigned long long)reqs.size);
   }

   /* 按平面取子资源布局：OPTIMAL 图像的应用不会查，但实现照平面回答（设计第
    * 5 条）。 */
   {
      VkSubresourceLayout plane0 = subresource_layout(image, VK_IMAGE_ASPECT_PLANE_0_BIT, 0);
      VkSubresourceLayout plane1 = subresource_layout(image, VK_IMAGE_ASPECT_PLANE_1_BIT, 0);

      CHECK(plane0.offset == 0 && plane0.rowPitch == 512,
            "NV12 video image: plane 0 layout offset %llu pitch %llu, want 0/512",
            (unsigned long long)plane0.offset,
            (unsigned long long)plane0.rowPitch);
      CHECK(plane0.depthPitch == 512ull * 240 && plane0.size == 512ull * 240,
            "NV12 video image: plane 0 depth pitch %llu size %llu, want %llu",
            (unsigned long long)plane0.depthPitch,
            (unsigned long long)plane0.size, (unsigned long long)512ull * 240);
      CHECK(plane0.arrayPitch == 512ull * 240,
            "NV12 video image: plane 0 array pitch %llu, want %llu",
            (unsigned long long)plane0.arrayPitch,
            (unsigned long long)512ull * 240);
      CHECK(plane1.offset == 131072 && plane1.rowPitch == 512,
            "NV12 video image: plane 1 layout offset %llu pitch %llu, want "
            "131072/512",
            (unsigned long long)plane1.offset,
            (unsigned long long)plane1.rowPitch);
   }

   panvk_DestroyImage(dev_handle(), image, NULL);

   /* 352x288 一层：布局总大小 245760 不是 64 KiB 的整数倍，要求的大小按对齐向上
    * 取整到 262144。 */
   ci = video_image_ci(VK_FMT_NV12, 352, 288, 1, &chain);
   image = create_image(&ci, &result);
   CHECK(result == VK_SUCCESS, "NV12 352x288 video image: create returned 0x%x",
         (unsigned)result);
   if (result == VK_SUCCESS) {
      VkMemoryRequirements reqs = memory_requirements(image);

      CHECK(reqs.alignment == PANVK_VIDEO_IMAGE_ALIGNMENT,
            "NV12 352x288: alignment %llu, want %llu",
            (unsigned long long)reqs.alignment,
            (unsigned long long)PANVK_VIDEO_IMAGE_ALIGNMENT);
      CHECK(reqs.size == 262144, "NV12 352x288: size %llu, want 262144",
            (unsigned long long)reqs.size);
      panvk_DestroyImage(dev_handle(), image, NULL);
   }
}

/*
 * 4. 8 位 17 层：层距与第 1 层的起点（脚本第 1 节 320x240 layers=17 一行，层数取
 * 脚本第 5 节 H.264 的 DPB 槽数）。
 */
static void
test_video_image_layers(void)
{
   struct profile_chain chain;
   VkImageCreateInfo ci;
   VkResult result;
   VkImage image;
   struct panvk_image *img;

   fill_profile_chain(&chain);
   ci = video_image_ci(VK_FMT_NV12, 320, 240, 17, &chain);
   image = create_image(&ci, &result);

   CHECK(result == VK_SUCCESS, "NV12 320x240x17 video image: create returned 0x%x",
         (unsigned)result);
   if (result != VK_SUCCESS)
      return;

   img = panvk_image_from_handle(image);

   CHECK(img->video.array_stride_B == 196608,
         "NV12 x17: array stride %llu, want 196608",
         (unsigned long long)img->video.array_stride_B);
   CHECK(img->video.total_size_B == 3342336,
         "NV12 x17: total size %llu, want 3342336",
         (unsigned long long)img->video.total_size_B);

   for (uint8_t plane = 0; plane < 2; plane++) {
      CHECK(img->planes[plane].plane.layout.array_stride_B == 196608,
            "NV12 x17: plane %u array stride %llu, want 196608", plane,
            (unsigned long long)img->planes[plane].plane.layout.array_stride_B);
   }

   {
      VkMemoryRequirements reqs = memory_requirements(image);

      CHECK(reqs.alignment == PANVK_VIDEO_IMAGE_ALIGNMENT,
            "NV12 x17: alignment %llu, want %llu",
            (unsigned long long)reqs.alignment,
            (unsigned long long)PANVK_VIDEO_IMAGE_ALIGNMENT);
      CHECK(reqs.size == 3342336, "NV12 x17: size %llu, want 3342336",
            (unsigned long long)reqs.size);
   }

   /* 第 1 层：平面 1 的起点 = 平面 1 偏移 + 层距。 */
   {
      VkSubresourceLayout plane1 =
         subresource_layout(image, VK_IMAGE_ASPECT_PLANE_1_BIT, 1);

      CHECK(plane1.offset == 131072 + 196608,
            "NV12 x17: plane 1 layer 1 offset %llu, want %llu",
            (unsigned long long)plane1.offset,
            (unsigned long long)(131072 + 196608));
   }

   panvk_DestroyImage(dev_handle(), image, NULL);
}

/*
 * 5. 10 位 1920x1080：两个平面按 R16、R16G16 排。
 */
static void
test_video_image_10bit(void)
{
   struct profile_chain chain;
   VkImageCreateInfo ci;
   VkResult result;
   VkImage image;
   struct panvk_image *img;

   fill_profile_chain(&chain);
   ci = video_image_ci(VK_FMT_P010, 1920, 1080, 1, &chain);
   image = create_image(&ci, &result);

   CHECK(result == VK_SUCCESS, "P010 1920x1080 video image: create returned 0x%x",
         (unsigned)result);
   if (result != VK_SUCCESS)
      return;

   img = panvk_image_from_handle(image);

   CHECK(img->vk.drm_format_mod == DRM_FORMAT_MOD_LINEAR,
         "P010 video image: modifier 0x%llx, want linear 0x0",
         (unsigned long long)img->vk.drm_format_mod);
   CHECK(img->video.row_pitch_B == 3840, "P010 video image: row pitch %llu, want 3840",
         (unsigned long long)img->video.row_pitch_B);
   CHECK(img->video.plane_offset_B[1] == 4177920,
         "P010 video image: plane 1 offset %llu, want 4177920",
         (unsigned long long)img->video.plane_offset_B[1]);
   CHECK(img->video.total_size_B == 6266880,
         "P010 video image: total size %llu, want 6266880",
         (unsigned long long)img->video.total_size_B);

   for (uint8_t plane = 0; plane < 2; plane++) {
      CHECK(img->planes[plane].plane.layout.slices[0].tiled_or_linear
                  .row_stride_B == 3840,
            "P010 video image: plane %u row pitch %u, want 3840", plane,
            img->planes[plane].plane.layout.slices[0].tiled_or_linear
               .row_stride_B);
   }

   {
      VkMemoryRequirements reqs = memory_requirements(image);

      CHECK(reqs.alignment == PANVK_VIDEO_IMAGE_ALIGNMENT,
            "P010 video image: alignment %llu, want %llu",
            (unsigned long long)reqs.alignment,
            (unsigned long long)PANVK_VIDEO_IMAGE_ALIGNMENT);
      /* 6266880 不是 64 KiB 的整数倍，向上取整到 96 × 64 KiB。 */
      CHECK(reqs.size == 6291456, "P010 video image: size %llu, want 6291456",
            (unsigned long long)reqs.size);
   }

   panvk_DestroyImage(dev_handle(), image, NULL);
}

/*
 * 6. 普通 NV12 图像：不带视频用途时布局函数不参与，布局是 PanVK 的自然排法
 * （行距按 64 字节取整，平面 1 的起点取平面 0 按 4096 取整后的大小），内存要求仍是
 * 4096 对齐。与起点相同。
 */
static void
test_plain_image(void)
{
   struct profile_chain chain;
   VkImageCreateInfo ci;
   VkResult result;
   VkImage image;
   struct panvk_image *img;

   fill_profile_chain(&chain);
   ci = video_image_ci(VK_FMT_NV12, 320, 240, 1, &chain);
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

   CHECK(!img->video.valid, "plain NV12: layout summary marked valid");
   CHECK(img->vk.drm_format_mod == DRM_FORMAT_MOD_LINEAR,
         "plain NV12: modifier 0x%llx, want linear (the choice before this "
         "workflow)",
         (unsigned long long)img->vk.drm_format_mod);

   /* PanVK 的自然线性布局：R8 行距 320（按 64 取整），平面 1 从 77824 起。 */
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

   test_layout_rows();
   test_check_create();
   test_video_image_8bit();
   test_video_image_layers();
   test_video_image_10bit();
   test_plain_image();

   free(offline);
   glsl_type_singleton_decref();

   if (failures == 0)
      printf("panvk_video_image: all checks passed\n");
   else
      printf("panvk_video_image: %d failure(s)\n", failures);
   return failures ? 1 : 0;
}
