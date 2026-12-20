/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 10 位视频平面格式的格式特性单测。
 *
 * 三种格式：VK_FORMAT_R10X6_UNORM_PACK16（两平面格式的平面 0）、
 * VK_FORMAT_R10X6G10X6_UNORM_2PACK16（平面 1）与两平面的
 * VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16。
 *
 * 驱动按 pan_format.c 的格式表报特性（panvk_physical_device.c 的
 * get_image_plane_format_features 与 get_image_format_features）。两个平面格式在
 * 格式表里映射到硬件的 R16_UNORM 与 RG16_UNORM，只绑 PAN_BIND_SAMPLER_VIEW：解码
 * 一侧的转换着色器按缓冲地址读写平面，写入时低 6 位由着色器清零，不需要存储图像
 * 与颜色附件；规范对 R10X6 也没有必需特性（chapters/formats.adoc 第 3566、3567 行
 * 各列为空）。两平面格式的两个平面排在同一分配里，不报 DISJOINT。
 *
 * 用例（离线设备，GPU 号取开发板实测的 Mali-G610）：
 *   1. 格式表：两个平面格式的硬件格式是 R16_UNORM、RG16_UNORM，只绑采样；两平面
 *      格式走 YUV 表（Y10_UV10_420）；每平面字节数 2 与 4。
 *   2. 两个平面格式的特性：采样、线性过滤、Min/Max 过滤、传输源与目标、blit 源与
 *      HOST 传输；不含存储图像、颜色附件、顶点缓冲与纹素缓冲。
 *   3. 两平面格式与 G16_B16R16_2PLANE_420_UNORM 逐位相同：两者都不报存储与颜色
 *      附件（驱动对所有 YCbCr 格式都清掉这些位），本格式另不报 G16 报的 DISJOINT。
 *   4. VK_FORMAT_UNDEFINED 没有特性。
 *   5. 建图像的查询：不带 DISJOINT 可建，带 DISJOINT 被拒（VUID 02260）。
 */
// 文档：VID-VKV-DEC、VID-VKV-ENC

#include "genxml/gen_macros.h"

#include <stdio.h>
#include <stdlib.h>

#include "compiler/glsl_types.h"
#include "panvk_entrypoints.h"
#include "panvk_offline.h"

#include "pan_format.h"
#include "vk_format.h"

static struct panvk_offline *offline;
static int failures;

#define CHECK(cond, ...)                                                      \
   do {                                                                       \
      if (!(cond)) {                                                          \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                          \
         printf(__VA_ARGS__);                                                 \
         printf("\n");                                                        \
         failures++;                                                          \
      }                                                                       \
   } while (0)

/* 平面格式报的特性：格式表的绑定位只有采样，过滤在 v10 起另有 Min/Max。 */
#define PLANE_FEATURES                                                         \
   (VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT |                                    \
    VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_FILTER_LINEAR_BIT |                      \
    VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_FILTER_MINMAX_BIT |                      \
    VK_FORMAT_FEATURE_2_TRANSFER_SRC_BIT |                                     \
    VK_FORMAT_FEATURE_2_TRANSFER_DST_BIT |                                     \
    VK_FORMAT_FEATURE_2_BLIT_SRC_BIT |                                         \
    VK_FORMAT_FEATURE_2_HOST_IMAGE_TRANSFER_BIT)

/* 平面格式不报的特性：存储图像与颜色附件（含只在渲染目标上给的 blit 目标）、
 * 顶点缓冲与纹素缓冲。 */
#define UNWANTED_FEATURES                                                      \
   (VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT |                                    \
    VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT |                      \
    VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT |                     \
    VK_FORMAT_FEATURE_2_STORAGE_IMAGE_ATOMIC_BIT |                             \
    VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT |                                 \
    VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BLEND_BIT |                           \
    VK_FORMAT_FEATURE_2_BLIT_DST_BIT |                                         \
    VK_FORMAT_FEATURE_2_VERTEX_BUFFER_BIT |                                    \
    VK_FORMAT_FEATURE_2_UNIFORM_TEXEL_BUFFER_BIT |                             \
    VK_FORMAT_FEATURE_2_STORAGE_TEXEL_BUFFER_BIT)

/* 两平面格式必须报的 YCbCr 特性：规范要求 8 位 420 两平面格式报的几位，本驱动对
 * 10 位格式同样报。 */
#define YCBCR_FEATURES                                                         \
   (VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT |                                    \
    VK_FORMAT_FEATURE_2_TRANSFER_SRC_BIT |                                     \
    VK_FORMAT_FEATURE_2_TRANSFER_DST_BIT |                                     \
    VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_YCBCR_CONVERSION_LINEAR_FILTER_BIT |     \
    VK_FORMAT_FEATURE_2_MIDPOINT_CHROMA_SAMPLES_BIT |                          \
    VK_FORMAT_FEATURE_2_COSITED_CHROMA_SAMPLES_BIT |                           \
    VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_YCBCR_CONVERSION_SEPARATE_RECONSTRUCTION_FILTER_BIT)

static VkPhysicalDevice
pdev_handle(void)
{
   return panvk_physical_device_to_handle(&offline->pdev);
}

static void
get_features(VkFormat format, VkFormatFeatureFlags2 *optimal,
             VkFormatFeatureFlags2 *linear)
{
   VkFormatProperties3 props3 = {
      .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3,
   };
   VkFormatProperties2 props = {
      .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2,
      .pNext = &props3,
   };

   panvk_GetPhysicalDeviceFormatProperties2(pdev_handle(), format, &props);
   *optimal = props3.optimalTilingFeatures;
   *linear = props3.linearTilingFeatures;

   /* 旧结构只有 32 位，一致性测试读的就是这一份 */
   CHECK(props.formatProperties.optimalTilingFeatures ==
            (VkFormatFeatureFlags)(props3.optimalTilingFeatures & 0xffffffffull),
         "format %d: VkFormatProperties and VkFormatProperties3 differ", format);
}

/*
 * 1. 格式表：平面格式的硬件格式与绑定、两平面格式的 YUV 路径与每平面字节数。
 * 平面 0 每像素 2 字节（硬件 R16_UNORM），平面 1 每像素 4 字节（RG16_UNORM）。
 */
static void
test_format_table(void)
{
   const struct pan_format *table = offline->pdev.formats.all;

   static const struct {
      const char *name;
      VkFormat vk;
      enum pipe_format pfmt;
      unsigned mali;
      unsigned block_bytes;
   } planes[] = {
      {"R10X6_UNORM_PACK16", VK_FORMAT_R10X6_UNORM_PACK16,
       PIPE_FORMAT_X6R10_UNORM, MALI_R16_UNORM, 2},
      {"R10X6G10X6_UNORM_2PACK16", VK_FORMAT_R10X6G10X6_UNORM_2PACK16,
       PIPE_FORMAT_X6R10X6G10_UNORM, MALI_RG16_UNORM, 4},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(planes); i++) {
      const enum pipe_format pfmt = planes[i].pfmt;
      const unsigned bind = table[pfmt].bind;

      CHECK(vk_format_to_pipe_format(planes[i].vk) == pfmt,
            "%s: maps to pipe format %d, want %d", planes[i].name,
            (int)vk_format_to_pipe_format(planes[i].vk), (int)pfmt);
      CHECK(table[pfmt].hw != 0, "%s: format table has no hardware format",
            planes[i].name);
      CHECK(MALI_EXTRACT_INDEX(table[pfmt].hw) == planes[i].mali,
            "%s: hardware format %u, want %u", planes[i].name,
            MALI_EXTRACT_INDEX(table[pfmt].hw), planes[i].mali);
      CHECK(bind == PAN_BIND_SAMPLER_VIEW,
            "%s: bind 0x%x, want PAN_BIND_SAMPLER_VIEW (0x%x) only",
            planes[i].name, bind, (unsigned)PAN_BIND_SAMPLER_VIEW);
      CHECK(util_format_get_blocksize(pfmt) == planes[i].block_bytes,
            "%s: block size %u, want %u", planes[i].name,
            util_format_get_blocksize(pfmt), planes[i].block_bytes);
   }

   const enum pipe_format two_plane = PIPE_FORMAT_X6G10_X6B10X6R10_420_UNORM;
   const unsigned bind = table[two_plane].bind;

   CHECK(vk_format_to_pipe_format(VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16) ==
            two_plane,
         "G10X6 2-plane: maps to pipe format %d, want %d",
         (int)vk_format_to_pipe_format(
            VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16),
         (int)two_plane);
   CHECK(table[two_plane].hw != 0, "G10X6 2-plane: format table has no hardware format");
   CHECK(MALI_EXTRACT_INDEX(table[two_plane].hw) == MALI_Y10_UV10_420,
         "G10X6 2-plane: hardware format %u, want Y10_UV10_420 (%u)",
         MALI_EXTRACT_INDEX(table[two_plane].hw),
         (unsigned)MALI_Y10_UV10_420);
   CHECK(bind == PAN_BIND_SAMPLER_VIEW,
         "G10X6 2-plane: bind 0x%x, want PAN_BIND_SAMPLER_VIEW (0x%x) only", bind,
         (unsigned)PAN_BIND_SAMPLER_VIEW);
   CHECK(pan_format_get_plane_blocksize(two_plane, 0) == 2,
         "G10X6 2-plane: plane 0 block size %u, want 2",
         pan_format_get_plane_blocksize(two_plane, 0));
   CHECK(pan_format_get_plane_blocksize(two_plane, 1) == 4,
         "G10X6 2-plane: plane 1 block size %u, want 4",
         pan_format_get_plane_blocksize(two_plane, 1));
}

/*
 * 2. 两个平面格式的线性与最优特性：只报采样、过滤与传输。
 */
static void
test_plane_features(void)
{
   static const VkFormat formats[] = {
      VK_FORMAT_R10X6_UNORM_PACK16,
      VK_FORMAT_R10X6G10X6_UNORM_2PACK16,
   };

   for (unsigned i = 0; i < ARRAY_SIZE(formats); i++) {
      VkFormatFeatureFlags2 optimal, linear;

      get_features(formats[i], &optimal, &linear);
      CHECK(optimal == PLANE_FEATURES,
            "format %d: optimal features 0x%llx, want 0x%llx", formats[i],
            (unsigned long long)optimal, (unsigned long long)PLANE_FEATURES);
      CHECK(linear == PLANE_FEATURES,
            "format %d: linear features 0x%llx, want 0x%llx", formats[i],
            (unsigned long long)linear, (unsigned long long)PLANE_FEATURES);
      CHECK(!(optimal & UNWANTED_FEATURES),
            "format %d: optimal features 0x%llx have unwanted bits 0x%llx",
            formats[i], (unsigned long long)optimal,
            (unsigned long long)(optimal & UNWANTED_FEATURES));
      CHECK(!(linear & UNWANTED_FEATURES),
            "format %d: linear features 0x%llx have unwanted bits 0x%llx",
            formats[i], (unsigned long long)linear,
            (unsigned long long)(linear & UNWANTED_FEATURES));
   }
}

/*
 * 3. 两平面格式与 G16_B16R16_2PLANE_420_UNORM 逐位对照：两者都由各平面特性的
 * 交集加 YCbCr 的几位得到，都不报存储与颜色附件；G16 报 DISJOINT（它的平面可以
 * 各自绑定），G10X6 不报（两个平面排在同一分配里）。
 */
static void
test_two_plane_features(void)
{
   VkFormatFeatureFlags2 ref_optimal, ref_linear, optimal, linear;

   get_features(VK_FORMAT_G16_B16R16_2PLANE_420_UNORM, &ref_optimal, &ref_linear);
   get_features(VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16, &optimal,
                &linear);

   CHECK((ref_optimal & YCBCR_FEATURES) == YCBCR_FEATURES,
         "G16 2-plane: optimal features 0x%llx lack YCbCr bits 0x%llx",
         (unsigned long long)ref_optimal,
         (unsigned long long)(YCBCR_FEATURES & ~ref_optimal));
   CHECK((optimal & YCBCR_FEATURES) == YCBCR_FEATURES,
         "G10X6 2-plane: optimal features 0x%llx lack YCbCr bits 0x%llx",
         (unsigned long long)optimal,
         (unsigned long long)(YCBCR_FEATURES & ~optimal));

   /* 参照格式也不报存储与颜色附件：驱动对所有 YCbCr 格式清掉这些位 */
   CHECK(!(ref_optimal & UNWANTED_FEATURES),
         "G16 2-plane: optimal features 0x%llx have unwanted bits 0x%llx",
         (unsigned long long)ref_optimal,
         (unsigned long long)(ref_optimal & UNWANTED_FEATURES));
   CHECK(!(optimal & UNWANTED_FEATURES),
         "G10X6 2-plane: optimal features 0x%llx have unwanted bits 0x%llx",
         (unsigned long long)optimal,
         (unsigned long long)(optimal & UNWANTED_FEATURES));

   CHECK(ref_optimal & VK_FORMAT_FEATURE_2_DISJOINT_BIT,
         "G16 2-plane: optimal features 0x%llx lack DISJOINT_BIT",
         (unsigned long long)ref_optimal);
   CHECK(!(optimal & VK_FORMAT_FEATURE_2_DISJOINT_BIT),
         "G10X6 2-plane: optimal features 0x%llx have DISJOINT_BIT",
         (unsigned long long)optimal);

   /* 逐位对照：除 DISJOINT 外与 G16 相同 */
   CHECK(optimal ==
            (ref_optimal & ~(VkFormatFeatureFlags2)VK_FORMAT_FEATURE_2_DISJOINT_BIT),
         "G10X6 2-plane: optimal features 0x%llx, want 0x%llx (G16 without DISJOINT)",
         (unsigned long long)optimal,
         (unsigned long long)(ref_optimal &
                              ~(VkFormatFeatureFlags2)VK_FORMAT_FEATURE_2_DISJOINT_BIT));
   CHECK(linear == optimal,
         "G10X6 2-plane: linear features 0x%llx differ from optimal 0x%llx",
         (unsigned long long)linear, (unsigned long long)optimal);
}

/*
 * 4. 未定格式没有特性。
 */
static void
test_undefined_format(void)
{
   VkFormatFeatureFlags2 optimal, linear;

   get_features(VK_FORMAT_UNDEFINED, &optimal, &linear);
   CHECK(optimal == 0, "UNDEFINED: optimal features 0x%llx, want 0",
         (unsigned long long)optimal);
   CHECK(linear == 0, "UNDEFINED: linear features 0x%llx, want 0",
         (unsigned long long)linear);
}

/*
 * 5. 建图像的查询：视频图像是线性的单分配图像，不带 DISJOINT 可建；带 DISJOINT
 * 时格式特性里没有 DISJOINT，查询必须拒绝（VUID-VkImageCreateInfo-
 * imageCreateFormatFeatures-02260）。
 */
static VkResult
query_image(VkFormat format, VkImageCreateFlags flags)
{
   const VkPhysicalDeviceImageFormatInfo2 info = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
      .format = format,
      .type = VK_IMAGE_TYPE_2D,
      .tiling = VK_IMAGE_TILING_LINEAR,
      .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
               VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
      .flags = flags,
   };
   VkImageFormatProperties2 props = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2,
   };

   return panvk_GetPhysicalDeviceImageFormatProperties2(pdev_handle(), &info,
                                                        &props);
}

static void
test_image_create_query(void)
{
   const VkFormat format = VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16;

   CHECK(query_image(format, 0) == VK_SUCCESS,
         "G10X6 2-plane: query without DISJOINT: VkResult %d, want VK_SUCCESS",
         query_image(format, 0));

   const VkResult disjoint = query_image(format, VK_IMAGE_CREATE_DISJOINT_BIT);
   CHECK(disjoint == VK_ERROR_FORMAT_NOT_SUPPORTED,
         "G10X6 2-plane: query with DISJOINT: VkResult %d, want "
         "VK_ERROR_FORMAT_NOT_SUPPORTED",
         disjoint);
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

   test_format_table();
   test_plane_features();
   test_two_plane_features();
   test_undefined_format();
   test_image_create_query();

   free(offline);
   glsl_type_singleton_decref();

   if (failures == 0)
      printf("panvk_video_format: all checks passed\n");
   else
      printf("panvk_video_format: %d failure(s)\n", failures);
   return failures ? 1 : 0;
}
