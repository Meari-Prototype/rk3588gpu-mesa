/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 加速结构顶点缓冲格式特性位（VK_FORMAT_FEATURE_2_ACCELERATION_STRUCTURE_
 * VERTEX_BUFFER_BIT_KHR）的主机单测。
 *
 * 经离线设备（PAN_ARCH=10）调用驱动的 panvk_GetPhysicalDeviceFormatProperties2：
 *   1. 格式表核对：公共运行时 vk_acceleration_struct_vtx_format_supported()
 *      报真的 15 种格式在 PanVK v10 格式表里均有有效硬件格式（hw != 0），
 *      format_is_supported() 不会提前返回 0；常规格式范围内恰有这 15 种。
 *   2. 开关打开（RK_VK_RT 未设，KHR_acceleration_structure 报出）：15 种格式在
 *      VkFormatProperties 与 VkFormatProperties3 的 bufferFeatures 中均报
 *      ACCELERATION_STRUCTURE_VERTEX_BUFFER_BIT_KHR；VK_FORMAT_R32G32B32_UINT、
 *      VK_FORMAT_R8G8B8A8_SRGB 与 VK_FORMAT_UNDEFINED 均不报这一位。
 *   3. 开关关闭（KHR_acceleration_structure 为假，或以 --rk-vk-rt-off 设
 *      RK_VK_RT=0 初始化离线设备）：上述全部格式均不报这一位，原有缓冲特性不变。
 */
// 文档：D12-ADV-RT

#include "genxml/gen_macros.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/glsl_types.h"
#include "panvk_entrypoints.h"
#include "panvk_offline.h"

#include "pan_format.h"
#include "vk_acceleration_structure.h"
#include "vk_format.h"

#define AS_VTX_BIT VK_FORMAT_FEATURE_2_ACCELERATION_STRUCTURE_VERTEX_BUFFER_BIT_KHR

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

struct fmt_case {
   const char *name;
   VkFormat format;
};

/* 公共运行时 vk_acceleration_struct_vtx_format_supported() 与 load_vertices()
 * 支持的全部 15 种加速结构三角形顶点格式。 */
static const struct fmt_case supported_as_formats[] = {
   {"R32G32_SFLOAT", VK_FORMAT_R32G32_SFLOAT},
   {"R32G32B32_SFLOAT", VK_FORMAT_R32G32B32_SFLOAT},
   {"R32G32B32A32_SFLOAT", VK_FORMAT_R32G32B32A32_SFLOAT},
   {"R16G16_SFLOAT", VK_FORMAT_R16G16_SFLOAT},
   {"R16G16B16_SFLOAT", VK_FORMAT_R16G16B16_SFLOAT},
   {"R16G16B16A16_SFLOAT", VK_FORMAT_R16G16B16A16_SFLOAT},
   {"R16G16_SNORM", VK_FORMAT_R16G16_SNORM},
   {"R16G16_UNORM", VK_FORMAT_R16G16_UNORM},
   {"R16G16B16A16_SNORM", VK_FORMAT_R16G16B16A16_SNORM},
   {"R16G16B16A16_UNORM", VK_FORMAT_R16G16B16A16_UNORM},
   {"R8G8_SNORM", VK_FORMAT_R8G8_SNORM},
   {"R8G8_UNORM", VK_FORMAT_R8G8_UNORM},
   {"R8G8B8A8_SNORM", VK_FORMAT_R8G8B8A8_SNORM},
   {"R8G8B8A8_UNORM", VK_FORMAT_R8G8B8A8_UNORM},
   {"A2B10G10R10_UNORM_PACK32", VK_FORMAT_A2B10G10R10_UNORM_PACK32},
};

static const struct fmt_case unsupported_as_formats[] = {
   {"R32G32B32_UINT", VK_FORMAT_R32G32B32_UINT},
   {"R8G8B8A8_SRGB", VK_FORMAT_R8G8B8A8_SRGB},
   {"UNDEFINED", VK_FORMAT_UNDEFINED},
};

static VkPhysicalDevice
pdev_handle(void)
{
   return panvk_physical_device_to_handle(&offline->pdev);
}

static void
set_rk_vk_rt_env(const char *val)
{
#ifdef _WIN32
   _putenv_s("RK_VK_RT", val ? val : "");
#else
   if (val)
      setenv("RK_VK_RT", val, 1);
   else
      unsetenv("RK_VK_RT");
#endif
}

static void
query_buffer_features(VkFormat format, VkFormatFeatureFlags *buf1,
                      VkFormatFeatureFlags2 *buf3)
{
   VkFormatProperties3 props3 = {
      .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3,
   };
   VkFormatProperties2 props2 = {
      .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2,
      .pNext = &props3,
   };

   panvk_GetPhysicalDeviceFormatProperties2(pdev_handle(), format, &props2);
   *buf1 = props2.formatProperties.bufferFeatures;
   *buf3 = props3.bufferFeatures;

   CHECK(*buf1 == (VkFormatFeatureFlags)(*buf3 & 0xffffffffull),
         "format %d: VkFormatProperties.bufferFeatures (0x%x) != low32 of "
         "VkFormatProperties3.bufferFeatures (0x%llx)",
         (int)format, (unsigned)*buf1, (unsigned long long)*buf3);
}

static void
test_format_table_and_helper(void)
{
   STATIC_ASSERT(ARRAY_SIZE(supported_as_formats) == 15);
   STATIC_ASSERT(
      (VkFormatFeatureFlags2)
         VK_FORMAT_FEATURE_ACCELERATION_STRUCTURE_VERTEX_BUFFER_BIT_KHR ==
      AS_VTX_BIT);

   const struct pan_format *table = offline->pdev.formats.all;

   for (unsigned i = 0; i < ARRAY_SIZE(supported_as_formats); i++) {
      const struct fmt_case *c = &supported_as_formats[i];
      const enum pipe_format pfmt = vk_format_to_pipe_format(c->format);

      CHECK(vk_acceleration_struct_vtx_format_supported(c->format),
            "%s: vk_acceleration_struct_vtx_format_supported() returned false",
            c->name);
      CHECK(pfmt != PIPE_FORMAT_NONE,
            "%s: vk_format_to_pipe_format() returned PIPE_FORMAT_NONE",
            c->name);
      CHECK(table[pfmt].hw != 0,
            "%s: pan_format_table(10)[%d].hw == 0 (format_is_supported false)",
            c->name, (int)pfmt);
   }

   for (unsigned i = 0; i < ARRAY_SIZE(unsupported_as_formats); i++) {
      const struct fmt_case *c = &unsupported_as_formats[i];

      CHECK(!vk_acceleration_struct_vtx_format_supported(c->format),
            "%s: vk_acceleration_struct_vtx_format_supported() returned true",
            c->name);
   }

   unsigned helper_count = 0;
   for (unsigned f = 0; f <= (unsigned)VK_FORMAT_ASTC_12x12_SRGB_BLOCK; f++) {
      if (vk_acceleration_struct_vtx_format_supported((VkFormat)f))
         helper_count++;
   }
   CHECK(helper_count == ARRAY_SIZE(supported_as_formats),
         "vk_acceleration_struct_vtx_format_supported() matched %u formats in "
         "core range, want %zu",
         helper_count, ARRAY_SIZE(supported_as_formats));
}

static void
test_rt_enabled(void)
{
   CHECK(offline->pdev.vk.supported_extensions.KHR_acceleration_structure,
         "KHR_acceleration_structure is false when RK_VK_RT is enabled");

   for (unsigned i = 0; i < ARRAY_SIZE(supported_as_formats); i++) {
      const struct fmt_case *c = &supported_as_formats[i];
      VkFormatFeatureFlags buf1 = 0;
      VkFormatFeatureFlags2 buf3 = 0;

      query_buffer_features(c->format, &buf1, &buf3);
      CHECK((buf1 & VK_FORMAT_FEATURE_ACCELERATION_STRUCTURE_VERTEX_BUFFER_BIT_KHR) != 0,
            "%s (RT on): VkFormatProperties.bufferFeatures 0x%x lacks "
            "ACCELERATION_STRUCTURE_VERTEX_BUFFER_BIT_KHR",
            c->name, (unsigned)buf1);
      CHECK((buf3 & AS_VTX_BIT) != 0,
            "%s (RT on): VkFormatProperties3.bufferFeatures 0x%llx lacks "
            "ACCELERATION_STRUCTURE_VERTEX_BUFFER_BIT_KHR",
            c->name, (unsigned long long)buf3);
   }

   for (unsigned i = 0; i < ARRAY_SIZE(unsupported_as_formats); i++) {
      const struct fmt_case *c = &unsupported_as_formats[i];
      VkFormatFeatureFlags buf1 = 0;
      VkFormatFeatureFlags2 buf3 = 0;

      query_buffer_features(c->format, &buf1, &buf3);
      CHECK((buf1 & VK_FORMAT_FEATURE_ACCELERATION_STRUCTURE_VERTEX_BUFFER_BIT_KHR) == 0,
            "%s (RT on): VkFormatProperties.bufferFeatures 0x%x unexpectedly "
            "has ACCELERATION_STRUCTURE_VERTEX_BUFFER_BIT_KHR",
            c->name, (unsigned)buf1);
      CHECK((buf3 & AS_VTX_BIT) == 0,
            "%s (RT on): VkFormatProperties3.bufferFeatures 0x%llx unexpectedly "
            "has ACCELERATION_STRUCTURE_VERTEX_BUFFER_BIT_KHR",
            c->name, (unsigned long long)buf3);
   }

   /* 核对原有缓冲特性位未受影响。 */
   VkFormatFeatureFlags buf1 = 0;
   VkFormatFeatureFlags2 buf3 = 0;
   query_buffer_features(VK_FORMAT_R32G32B32_UINT, &buf1, &buf3);
   CHECK((buf3 & VK_FORMAT_FEATURE_2_VERTEX_BUFFER_BIT) != 0,
         "R32G32B32_UINT lost VERTEX_BUFFER_BIT (0x%llx)",
         (unsigned long long)buf3);

   query_buffer_features(VK_FORMAT_R8G8B8A8_SRGB, &buf1, &buf3);
   CHECK((buf3 & VK_FORMAT_FEATURE_2_VERTEX_BUFFER_BIT) == 0,
         "R8G8B8A8_SRGB unexpectedly has VERTEX_BUFFER_BIT (0x%llx)",
         (unsigned long long)buf3);

   query_buffer_features(VK_FORMAT_UNDEFINED, &buf1, &buf3);
   CHECK(buf1 == 0 && buf3 == 0,
         "UNDEFINED expected 0 buffer features, got 0x%x / 0x%llx",
         (unsigned)buf1, (unsigned long long)buf3);
}

static void
test_rt_disabled_queries(const char *tag)
{
   CHECK(!offline->pdev.vk.supported_extensions.KHR_acceleration_structure,
         "%s: KHR_acceleration_structure is still true", tag);

   for (unsigned i = 0; i < ARRAY_SIZE(supported_as_formats); i++) {
      const struct fmt_case *c = &supported_as_formats[i];
      VkFormatFeatureFlags buf1 = 0;
      VkFormatFeatureFlags2 buf3 = 0;

      query_buffer_features(c->format, &buf1, &buf3);
      CHECK((buf1 & VK_FORMAT_FEATURE_ACCELERATION_STRUCTURE_VERTEX_BUFFER_BIT_KHR) == 0,
            "%s (%s): VkFormatProperties.bufferFeatures 0x%x unexpectedly has "
            "ACCELERATION_STRUCTURE_VERTEX_BUFFER_BIT_KHR",
            c->name, tag, (unsigned)buf1);
      CHECK((buf3 & AS_VTX_BIT) == 0,
            "%s (%s): VkFormatProperties3.bufferFeatures 0x%llx unexpectedly "
            "has ACCELERATION_STRUCTURE_VERTEX_BUFFER_BIT_KHR",
            c->name, tag, (unsigned long long)buf3);
   }

   for (unsigned i = 0; i < ARRAY_SIZE(unsupported_as_formats); i++) {
      const struct fmt_case *c = &unsupported_as_formats[i];
      VkFormatFeatureFlags buf1 = 0;
      VkFormatFeatureFlags2 buf3 = 0;

      query_buffer_features(c->format, &buf1, &buf3);
      CHECK((buf1 & VK_FORMAT_FEATURE_ACCELERATION_STRUCTURE_VERTEX_BUFFER_BIT_KHR) == 0,
            "%s (%s): VkFormatProperties.bufferFeatures 0x%x unexpectedly has "
            "ACCELERATION_STRUCTURE_VERTEX_BUFFER_BIT_KHR",
            c->name, tag, (unsigned)buf1);
      CHECK((buf3 & AS_VTX_BIT) == 0,
            "%s (%s): VkFormatProperties3.bufferFeatures 0x%llx unexpectedly "
            "has ACCELERATION_STRUCTURE_VERTEX_BUFFER_BIT_KHR",
            c->name, tag, (unsigned long long)buf3);
   }

   VkFormatFeatureFlags buf1 = 0;
   VkFormatFeatureFlags2 buf3 = 0;
   query_buffer_features(VK_FORMAT_R32G32B32_SFLOAT, &buf1, &buf3);
   CHECK((buf3 & VK_FORMAT_FEATURE_2_VERTEX_BUFFER_BIT) != 0,
         "R32G32B32_SFLOAT (%s) lost VERTEX_BUFFER_BIT (0x%llx)",
         tag, (unsigned long long)buf3);
}

int
main(int argc, char **argv)
{
   const bool rk_vk_rt_off =
      argc > 1 && strcmp(argv[1], "--rk-vk-rt-off") == 0;
   char err[256] = "";

   set_rk_vk_rt_env(rk_vk_rt_off ? "0" : NULL);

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

   test_format_table_and_helper();

   if (rk_vk_rt_off) {
      test_rt_disabled_queries("RK_VK_RT=0");
   } else {
      test_rt_enabled();
      offline->pdev.vk.supported_extensions.KHR_acceleration_structure = false;
      test_rt_disabled_queries("ext off");
   }

   free(offline);
   glsl_type_singleton_decref();

   if (failures) {
      printf("panvk_as_vtx_format_test: %d checks failed\n", failures);
      return 1;
   }

   printf("panvk_as_vtx_format_test: PASS (0 checks failed)\n");
   return 0;
}
