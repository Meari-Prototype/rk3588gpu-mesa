/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 压缩格式的存储图像特性单测。
 *
 * PanVK 按 pan_format.c 格式表里的 PAN_BIND_STORAGE_IMAGE 位报
 * VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT（panvk_physical_device.c 的
 * get_image_plane_format_features）。压缩格式（FMTC 宏）的绑定位只有
 * PAN_BIND_SAMPLER_VIEW，与上游 mesa 26.1.0 起的格式表相同，因此压缩格式只报采样
 * 一类特性，不报存储图像特性。
 *
 * 带 VK_IMAGE_CREATE_EXTENDED_USAGE_BIT 时，规范允许图像的用途只要被某个可建视图的
 * 格式支持即可；驱动的图像格式查询在这时不按格式特性过滤用途，压缩格式的图像仍能
 * 带 VK_IMAGE_USAGE_STORAGE_BIT 建立，经非压缩视图写入。
 *
 * 用例（离线设备，GPU 参数与纹理特性寄存器取开发板实测值）：
 *   1. 格式表：ASTC 10x10 sRGB、BC1 RGB UNORM、ETC2 RGB8 三个格式只有
 *      PAN_BIND_SAMPLER_VIEW，没有 PAN_BIND_STORAGE_IMAGE。
 *   2. vkGetPhysicalDeviceFormatProperties2：三个格式的 optimalTilingFeatures 与
 *      linearTilingFeatures 含 SAMPLED_IMAGE_BIT（格式受支持），不含
 *      STORAGE_IMAGE_BIT、STORAGE_READ_WITHOUT_FORMAT_BIT、
 *      STORAGE_WRITE_WITHOUT_FORMAT_BIT；一致性测试 texel_view_compatible 用的非压缩
 *      视图格式 R32G32B32A32_UINT 与 R32G32_UINT 含 STORAGE_IMAGE_BIT。
 *   3. vkGetPhysicalDeviceImageFormatProperties2：一致性测试
 *      texel_view_compatible.graphic.basic.*.texture_write 建压缩图像的参数（开发板
 *      实测复运行的用例 1d_image.texture_write.astc_10x10_srgb_block.r32g32b32a32_uint）：
 *      用途 TRANSFER_SRC | TRANSFER_DST | SAMPLED | STORAGE，标志 MUTABLE_FORMAT |
 *      BLOCK_TEXEL_VIEW_COMPATIBLE | EXTENDED_USAGE，返回 VK_SUCCESS；去掉
 *      EXTENDED_USAGE 后返回 VK_ERROR_FORMAT_NOT_SUPPORTED。
 */
// 文档：VK-DEV-MEM

#include "genxml/gen_macros.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/glsl_types.h"
#include "panvk_entrypoints.h"
#include "panvk_offline.h"

#include "pan_format.h"
#include "vk_format.h"

/* 开发板实测的纹理特性寄存器（GPU 上电日志 "texture c1ffff9e"）：第 1 位 ETC2 RGB8、
 * 第 7 位 BC1 UNORM、第 20 位 ASTC 3D LDR、第 22 位 ASTC 2D LDR 都为 1 */
#define BOARD_TEXTURE_FEATURES 0xc1ffff9eu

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

#define STORAGE_BITS                                                           \
   (VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT |                                    \
    VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT |                      \
    VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT)

struct compressed_case {
   const char *name;
   VkFormat format;
};

/* 一种 ASTC、一种 BC、一种 ETC2。ASTC 取开发板复运行的那一条用例的格式。 */
static const struct compressed_case compressed_cases[] = {
   {"ASTC_10x10_SRGB", VK_FORMAT_ASTC_10x10_SRGB_BLOCK},
   {"BC1_RGB_UNORM", VK_FORMAT_BC1_RGB_UNORM_BLOCK},
   {"ETC2_R8G8B8_UNORM", VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK},
};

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

static void
test_format_table(void)
{
   const struct pan_format *table = offline->pdev.formats.all;

   for (unsigned i = 0; i < ARRAY_SIZE(compressed_cases); i++) {
      const struct compressed_case *c = &compressed_cases[i];
      const enum pipe_format pfmt = vk_format_to_pipe_format(c->format);
      const unsigned bind = table[pfmt].bind;

      CHECK(table[pfmt].hw != 0, "%s: format table has no hardware format",
            c->name);
      CHECK(bind == PAN_BIND_SAMPLER_VIEW,
            "%s: bind 0x%x, want PAN_BIND_SAMPLER_VIEW (0x%x) only", c->name,
            bind, (unsigned)PAN_BIND_SAMPLER_VIEW);
      CHECK(!(bind & PAN_BIND_STORAGE_IMAGE),
            "%s: format table has PAN_BIND_STORAGE_IMAGE", c->name);
      CHECK(BOARD_TEXTURE_FEATURES & BITFIELD_BIT(table[pfmt].texfeat_bit),
            "%s: texture feature bit %u is 0 in the board value 0x%08x",
            c->name, table[pfmt].texfeat_bit, BOARD_TEXTURE_FEATURES);
   }
}

static void
test_format_features(void)
{
   for (unsigned i = 0; i < ARRAY_SIZE(compressed_cases); i++) {
      const struct compressed_case *c = &compressed_cases[i];
      VkFormatFeatureFlags2 optimal, linear;

      get_features(c->format, &optimal, &linear);
      CHECK(optimal & VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT,
            "%s: optimal features 0x%llx lack SAMPLED_IMAGE_BIT", c->name,
            (unsigned long long)optimal);
      CHECK(!(optimal & STORAGE_BITS),
            "%s: optimal features 0x%llx have storage bits 0x%llx", c->name,
            (unsigned long long)optimal,
            (unsigned long long)(optimal & STORAGE_BITS));
      CHECK(!(linear & STORAGE_BITS),
            "%s: linear features 0x%llx have storage bits 0x%llx", c->name,
            (unsigned long long)linear,
            (unsigned long long)(linear & STORAGE_BITS));
   }

   /* 对照：texel_view_compatible 的非压缩视图格式（128 位块与 64 位块各一种）报
    * 存储图像特性，用例写压缩图像时经这类视图写 */
   static const VkFormat view_formats[] = {
      VK_FORMAT_R32G32B32A32_UINT,
      VK_FORMAT_R32G32_UINT,
   };
   for (unsigned i = 0; i < ARRAY_SIZE(view_formats); i++) {
      VkFormatFeatureFlags2 optimal, linear;

      get_features(view_formats[i], &optimal, &linear);
      CHECK(optimal & VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT,
            "view format %d: optimal features 0x%llx lack STORAGE_IMAGE_BIT",
            view_formats[i], (unsigned long long)optimal);
   }
}

static void
test_r64_storage(void)
{
   VkFormatFeatureFlags2 optimal, linear;

   /* R64 在 Mali 上没有原生格式，格式表把它别名成两路 32 位整数：存储图像
    * 可用、能做 64 位原子；没有采样位，主机回读走传输位。 */
   get_features(VK_FORMAT_R64_UINT, &optimal, &linear);
   CHECK(optimal & VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT,
         "R64_UINT: optimal features 0x%llx lack STORAGE_IMAGE_BIT",
         (unsigned long long)optimal);
   CHECK(optimal & VK_FORMAT_FEATURE_2_STORAGE_IMAGE_ATOMIC_BIT,
         "R64_UINT: optimal features 0x%llx lack STORAGE_IMAGE_ATOMIC_BIT",
         (unsigned long long)optimal);
   CHECK((optimal & (VK_FORMAT_FEATURE_2_TRANSFER_SRC_BIT |
                     VK_FORMAT_FEATURE_2_TRANSFER_DST_BIT)) ==
            (VK_FORMAT_FEATURE_2_TRANSFER_SRC_BIT |
             VK_FORMAT_FEATURE_2_TRANSFER_DST_BIT),
         "R64_UINT: optimal features 0x%llx lack both transfer bits",
         (unsigned long long)optimal);
   CHECK(!(optimal & (VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT |
                      VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT)),
         "R64_UINT: optimal features 0x%llx have formatless storage bits",
         (unsigned long long)optimal);

   /* 两种 tiling 报同一组存储位，都没有采样位与彩色附件位。 */
   CHECK(linear & VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT,
         "R64_UINT: linear features 0x%llx lack STORAGE_IMAGE_BIT",
         (unsigned long long)linear);
   CHECK(linear & VK_FORMAT_FEATURE_2_STORAGE_IMAGE_ATOMIC_BIT,
         "R64_UINT: linear features 0x%llx lack STORAGE_IMAGE_ATOMIC_BIT",
         (unsigned long long)linear);
   CHECK(!(optimal & (VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT |
                      VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT)),
         "R64_UINT: optimal features 0x%llx have sampled or colour bits",
         (unsigned long long)optimal);
   CHECK(!(linear & (VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT |
                     VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT)),
         "R64_UINT: linear features 0x%llx have sampled or colour bits",
         (unsigned long long)linear);

   /* R64_SINT 与 R64_UINT 是同一条别名（有符号性由原子操作码表达）：两种 tiling
    * 都报存储图像与原子位、都没有采样位与彩色位。 */
   get_features(VK_FORMAT_R64_SINT, &optimal, &linear);
   CHECK(optimal & VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT,
         "R64_SINT: optimal features 0x%llx lack STORAGE_IMAGE_BIT",
         (unsigned long long)optimal);
   CHECK(optimal & VK_FORMAT_FEATURE_2_STORAGE_IMAGE_ATOMIC_BIT,
         "R64_SINT: optimal features 0x%llx lack STORAGE_IMAGE_ATOMIC_BIT",
         (unsigned long long)optimal);
   CHECK(linear & VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT,
         "R64_SINT: linear features 0x%llx lack STORAGE_IMAGE_BIT",
         (unsigned long long)linear);
   CHECK(linear & VK_FORMAT_FEATURE_2_STORAGE_IMAGE_ATOMIC_BIT,
         "R64_SINT: linear features 0x%llx lack STORAGE_IMAGE_ATOMIC_BIT",
         (unsigned long long)linear);
   CHECK(!(optimal & (VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT |
                      VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT)),
         "R64_SINT: optimal features 0x%llx have sampled or colour bits",
         (unsigned long long)optimal);
   CHECK(!(linear & (VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT |
                     VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT)),
         "R64_SINT: linear features 0x%llx have sampled or colour bits",
         (unsigned long long)linear);

   /* R32 的回答不变：单分量仍可做原子，两路 32 位整数不能。 */
   get_features(VK_FORMAT_R32_UINT, &optimal, &linear);
   CHECK((optimal & STORAGE_BITS) == STORAGE_BITS,
         "R32_UINT: optimal features 0x%llx lack storage bits",
         (unsigned long long)optimal);
   CHECK(optimal & VK_FORMAT_FEATURE_2_STORAGE_IMAGE_ATOMIC_BIT,
         "R32_UINT: optimal features 0x%llx lack STORAGE_IMAGE_ATOMIC_BIT",
         (unsigned long long)optimal);
   get_features(VK_FORMAT_R32G32_UINT, &optimal, &linear);
   CHECK(!(optimal & VK_FORMAT_FEATURE_2_STORAGE_IMAGE_ATOMIC_BIT),
         "R32G32_UINT: optimal features 0x%llx have STORAGE_IMAGE_ATOMIC_BIT",
         (unsigned long long)optimal);
}

static void
test_device_caps(void)
{
   const struct vk_physical_device *vk_pdev = &offline->pdev.vk;
   const struct vk_features *features = &vk_pdev->supported_features;
   const struct spirv_capabilities caps =
      vk_physical_device_get_spirv_capabilities(vk_pdev);

   /* 扩展、特性与 SPIR-V 能力三处同一口径：64 位图像原子在第 9 代起可用，
    * 稀疏图像的 64 位原子不支持。 */
#if PAN_ARCH >= 9
   CHECK(vk_pdev->supported_extensions.EXT_shader_image_atomic_int64,
         "VK_EXT_shader_image_atomic_int64 is not in the extension table");
   CHECK(features->shaderImageInt64Atomics,
         "shaderImageInt64Atomics is false");
   CHECK(caps.Int64ImageEXT, "Int64ImageEXT is false");
#else
   /* 本目标链 idep_panvk_offline_v10（PAN_ARCH=10），这一分支只在为更早的架构
    * 编这份测试时才会编到；本测试没有为那些架构新建构建目录，回答按同一处代码
    * 核对：PanVK 的按架构文件在 9 以下不报该扩展与特性。 */
   CHECK(!vk_pdev->supported_extensions.EXT_shader_image_atomic_int64,
         "VK_EXT_shader_image_atomic_int64 is in the extension table");
   CHECK(!features->shaderImageInt64Atomics,
         "shaderImageInt64Atomics is true");
   CHECK(!caps.Int64ImageEXT, "Int64ImageEXT is true");
#endif
   CHECK(!features->sparseImageInt64Atomics,
         "sparseImageInt64Atomics is true");
}

static VkResult
query_image(VkFormat format, VkImageType type, VkImageCreateFlags flags)
{
   const VkPhysicalDeviceImageFormatInfo2 info = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
      .format = format,
      .type = type,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
               VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
               VK_IMAGE_USAGE_STORAGE_BIT,
      .flags = flags,
   };
   VkImageFormatProperties2 props = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2,
   };

   return panvk_GetPhysicalDeviceImageFormatProperties2(pdev_handle(), &info,
                                                        &props);
}

static void
test_extended_usage(void)
{
   const VkImageCreateFlags texture_write_flags =
      VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT |
      VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT |
      VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;

   for (unsigned i = 0; i < ARRAY_SIZE(compressed_cases); i++) {
      const struct compressed_case *c = &compressed_cases[i];
      /* 开发板实测复运行的是一维图像；二维取用例组里的另一种形状 */
      static const VkImageType types[] = {VK_IMAGE_TYPE_1D, VK_IMAGE_TYPE_2D};

      for (unsigned t = 0; t < ARRAY_SIZE(types); t++) {
         VkResult r = query_image(c->format, types[t], texture_write_flags);
         CHECK(r == VK_SUCCESS,
               "%s type %d: storage usage with EXTENDED_USAGE: VkResult %d, "
               "want VK_SUCCESS",
               c->name, types[t], r);

         r = query_image(c->format, types[t],
                         texture_write_flags &
                            ~VK_IMAGE_CREATE_EXTENDED_USAGE_BIT);
         CHECK(r == VK_ERROR_FORMAT_NOT_SUPPORTED,
               "%s type %d: storage usage without EXTENDED_USAGE: VkResult %d, "
               "want VK_ERROR_FORMAT_NOT_SUPPORTED",
               c->name, types[t], r);
      }
   }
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

   /* 离线设备不读纹理特性寄存器，压缩格式是否受支持由这一项决定 */
   offline->kmod_dev.props.texture_features[0] = BOARD_TEXTURE_FEATURES;

   test_format_table();
   test_format_features();
   test_r64_storage();
   test_device_caps();
   test_extended_usage();

   free(offline);
   glsl_type_singleton_decref();

   if (failures == 0)
      printf("panvk_format_storage: all checks passed\n");
   else
      printf("panvk_format_storage: %d failure(s)\n", failures);
   return failures ? 1 : 0;
}
