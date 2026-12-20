/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * WSI 交换链的格式表、显示器选取与 HDR 元数据换算的主机单测。
 *
 * 被测函数都声明在 wsi_common_win32_color.h，是 static inline 的纯函数：
 * 不读全局状态、不建设备、不要窗口。这里逐项传入：
 *
 *   格式表五行：VkFormat、VkColorSpaceKHR、DXGI 格式与色彩空间的数值，以及
 *   三个条件位（硬件呈现路线、实例色彩空间扩展、显示器 HDR）。
 *   过滤：三样条件位的八种组合，以及输出缓冲容量 0、1、3、5 时的写入边界。
 *   元数据：BT.2020 与 D65 白点、P3 与 D65 白点、全 0、非数与负值、极小的
 *   最小亮度五组（按 BT.2020 与 PQ 的换算算出）。
 *   选输出：开发板实测的显示布置（第一块 1920×1080 在原点，第二块 3840×2160
 *   在 x=1920；取值按显示布局算出），另有完全在外、最小化的大负坐标与
 *   跨两块屏的窗口。
 *   显示器的 HDR 判定：ColorSpace 0、12，以及 1、RESERVED 与 CUSTOM。
 *   SDR 原因行的去重：开发板实测的扩展布置（Linkr 在原点、Pixio 桌面
 *   1920×1080 在 x=1920，BitsPerColor 8），同一组只写一次、表满后按溢出计数。
 *
 * 元数据的输入按 VkHdrMetadataEXT 原样给：色度用 CIE 的归一化坐标，亮度与
 * 光强用尼特（MaxMasteringLuminance 是整数尼特，MinMasteringLuminance 的规范
 * 单位是万分之一尼特，由换算乘 10000）。
 */
// 文档：VK-WSI-HDR

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* VK_USE_PLATFORM_WIN32_KHR 由 meson 的 c_args 传进来（与驱动同一口径） */
#include <vulkan/vulkan_core.h>

#include "vulkan/wsi/wsi_common_win32_color.h"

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

/* ---- 格式表 ---- */

struct table_case {
   const char *name;
   VkFormat vk_format;
   VkColorSpaceKHR vk_colorspace;
   uint32_t dxgi_format;
   uint32_t dxgi_colorspace;
   bool needs_hw;
   bool needs_colorspace_ext;
   bool needs_hdr;
};

static const struct table_case table_cases[] = {
   { "B8G8R8A8_SRGB", VK_FORMAT_B8G8R8A8_SRGB,
     VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, 87, 0, false, false, false },
   { "B8G8R8A8_UNORM", VK_FORMAT_B8G8R8A8_UNORM,
     VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, 87, 0, false, false, false },
   { "A2B10G10R10_UNORM_PACK32 sRGB", VK_FORMAT_A2B10G10R10_UNORM_PACK32,
     VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, 24, 0, true, false, false },
   { "A2B10G10R10_UNORM_PACK32 HDR10", VK_FORMAT_A2B10G10R10_UNORM_PACK32,
     VK_COLOR_SPACE_HDR10_ST2084_EXT, 24, 12, true, true, true },
   { "R16G16B16A16_SFLOAT scRGB", VK_FORMAT_R16G16B16A16_SFLOAT,
     VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT, 10, 1, true, true, true },
};

static void
check_table(void)
{
   uint32_t count = 0;
   const struct wsi_win32_color_entry *rows = wsi_win32_color_table(&count);

   CHECK(count == WSI_WIN32_COLOR_ROWS, "table count %u, expected %u", count,
         (unsigned)WSI_WIN32_COLOR_ROWS);

   for (uint32_t i = 0; i < sizeof(table_cases) / sizeof(table_cases[0]); i++) {
      const struct table_case *c = &table_cases[i];
      const struct wsi_win32_color_entry *e = &rows[i];

      CHECK(e->vk_format == c->vk_format, "%s row %u: VkFormat %d", c->name,
            i, (int)e->vk_format);
      CHECK(e->vk_colorspace == c->vk_colorspace,
            "%s row %u: VkColorSpaceKHR %d", c->name, i,
            (int)e->vk_colorspace);
      CHECK(e->dxgi_format == c->dxgi_format,
            "%s row %u: DXGI format %u, expected %u", c->name, i,
            e->dxgi_format, c->dxgi_format);
      CHECK(e->dxgi_colorspace == c->dxgi_colorspace,
            "%s row %u: DXGI color space %u, expected %u", c->name, i,
            e->dxgi_colorspace, c->dxgi_colorspace);
      CHECK(e->needs_hw == c->needs_hw, "%s row %u: needs_hw", c->name, i);
      CHECK(e->needs_colorspace_ext == c->needs_colorspace_ext,
            "%s row %u: needs_colorspace_ext", c->name, i);
      CHECK(e->needs_hdr == c->needs_hdr, "%s row %u: needs_hdr", c->name, i);

      /* 每行都能按自己的 VkFormat 与色彩空间找到自己 */
      CHECK(wsi_win32_color_find(c->vk_format, c->vk_colorspace) == (int32_t)i,
            "%s: find returned %d, expected %u", c->name,
            (int)wsi_win32_color_find(c->vk_format, c->vk_colorspace), i);
   }

   /* 表里没有的组合 */
   CHECK(wsi_win32_color_find(VK_FORMAT_B8G8R8A8_UNORM,
                              VK_COLOR_SPACE_HDR10_ST2084_EXT) == -1,
         "find 8-bit 44 with HDR10 should be absent");
   CHECK(wsi_win32_color_find(VK_FORMAT_A2B10G10R10_UNORM_PACK32,
                              VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT) == -1,
         "find 10-bit 64 with scRGB should be absent");
   CHECK(wsi_win32_color_find(VK_FORMAT_R16G16B16A16_SFLOAT,
                              VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) == -1,
         "find FP16 with sRGB should be absent");
   CHECK(wsi_win32_color_find(VK_FORMAT_UNDEFINED, (VkColorSpaceKHR)0) == -1,
         "find UNDEFINED with color space 0 should be absent");
}

static void
check_row_rules(void)
{
   /* 软件路线只支持两行 8 位格式 */
   CHECK(wsi_win32_color_sw_ok(0), "sw_ok row 0");
   CHECK(wsi_win32_color_sw_ok(1), "sw_ok row 1");
   CHECK(!wsi_win32_color_sw_ok(2), "sw_ok row 2");
   CHECK(!wsi_win32_color_sw_ok(3), "sw_ok row 3");
   CHECK(!wsi_win32_color_sw_ok(4), "sw_ok row 4");
   CHECK(!wsi_win32_color_sw_ok(-1), "sw_ok row -1");

   /* 两个 HDR 行要调 SetColorSpace1 */
   CHECK(!wsi_win32_color_needs_set(0), "needs_set row 0");
   CHECK(!wsi_win32_color_needs_set(1), "needs_set row 1");
   CHECK(!wsi_win32_color_needs_set(2), "needs_set row 2");
   CHECK(wsi_win32_color_needs_set(3), "needs_set row 3");
   CHECK(wsi_win32_color_needs_set(4), "needs_set row 4");

   /* 只有 HDR10 行转交 HDR 元数据 */
   CHECK(!wsi_win32_color_metadata_ok(0), "metadata_ok row 0");
   CHECK(!wsi_win32_color_metadata_ok(1), "metadata_ok row 1");
   CHECK(!wsi_win32_color_metadata_ok(2), "metadata_ok row 2");
   CHECK(wsi_win32_color_metadata_ok(3), "metadata_ok row 3");
   CHECK(!wsi_win32_color_metadata_ok(4), "metadata_ok row 4");
}

/* ---- 过滤 ---- */

struct filter_case {
   const char *name;
   bool hw_route;
   bool has_colorspace_ext;
   bool hdr_on;
   uint32_t count;
   int32_t rows[WSI_WIN32_COLOR_ROWS];
};

static const struct filter_case filter_cases[] = {
   /* 没有硬件路线：只有两行 8 位 SDR */
   { "sw: no ext, no hdr", false, false, false, 2, { 0, 1, -1, -1, -1 } },
   { "sw: ext, no hdr", false, true, false, 2, { 0, 1, -1, -1, -1 } },
   { "sw: no ext, hdr", false, false, true, 2, { 0, 1, -1, -1, -1 } },
   { "sw: ext and hdr", false, true, true, 2, { 0, 1, -1, -1, -1 } },
   /* 硬件路线但缺扩展或缺 HDR：加上 10 位 SDR */
   { "hw: no ext, no hdr", true, false, false, 3, { 0, 1, 2, -1, -1 } },
   { "hw: ext, no hdr", true, true, false, 3, { 0, 1, 2, -1, -1 } },
   { "hw: no ext, hdr", true, false, true, 3, { 0, 1, 2, -1, -1 } },
   /* 三样齐备：再加两个 HDR 行 */
   { "hw: ext and hdr", true, true, true, 5, { 0, 1, 2, 3, 4 } },
};

static void
check_filter(void)
{
   int32_t out[WSI_WIN32_COLOR_ROWS];

   for (uint32_t i = 0; i < sizeof(filter_cases) / sizeof(filter_cases[0]);
        i++) {
      const struct filter_case *c = &filter_cases[i];
      uint32_t count;

      for (uint32_t j = 0; j < WSI_WIN32_COLOR_ROWS; j++)
         out[j] = -7;

      count = wsi_win32_color_filter(c->hw_route, c->has_colorspace_ext,
                                     c->hdr_on, out, WSI_WIN32_COLOR_ROWS);

      CHECK(count == c->count, "%s: count %u, expected %u", c->name, count,
            c->count);

      for (uint32_t j = 0; j < c->count; j++)
         CHECK(out[j] == c->rows[j], "%s: row %u is %d, expected %d", c->name,
               j, (int)out[j], (int)c->rows[j]);

      /* 容量不足时返回真实个数，不越界写 */
      int32_t small[WSI_WIN32_COLOR_ROWS];
      for (uint32_t cap = 0; cap <= WSI_WIN32_COLOR_ROWS; cap++) {
         for (uint32_t j = 0; j < WSI_WIN32_COLOR_ROWS; j++)
            small[j] = -7;

         count = wsi_win32_color_filter(c->hw_route, c->has_colorspace_ext,
                                        c->hdr_on, small, cap);

         CHECK(count == c->count, "%s cap %u: count %u, expected %u", c->name,
               cap, count, c->count);

         for (uint32_t j = 0; j < WSI_WIN32_COLOR_ROWS; j++) {
            const int32_t expected = j < cap && j < c->count ? c->rows[j] : -7;
            CHECK(small[j] == expected,
                  "%s cap %u: out[%u] is %d, expected %d", c->name, cap, j,
                  (int)small[j], (int)expected);
         }
      }

      /* 只要个数时 out 可以为空指针 */
      count = wsi_win32_color_filter(c->hw_route, c->has_colorspace_ext,
                                     c->hdr_on, NULL, 0);
      CHECK(count == c->count, "%s: NULL out count %u, expected %u", c->name,
            count, c->count);
   }
}

/* ---- HDR 元数据 ---- */

struct metadata_case {
   const char *name;
   /* 红、绿、蓝、白点的 x 与 y，按 VkXYColorEXT 的次序 */
   float chroma[8];
   float max_luminance;
   float min_luminance;
   float max_content_light_level;
   float max_frame_average_light_level;
   /* 期望：色度按 x、y 成对，单位五万分之一 */
   uint16_t chroma_code[8];
   uint32_t max_mastering_luminance;
   uint32_t min_mastering_luminance;
   uint16_t max_content_light_level_code;
   uint16_t max_frame_average_light_level_code;
};

/* 按位型取 float。非数与无穷用位型构造，不用 math.h 的宏：那些宏在 MSVC 上由
 * 溢出的常量乘法展开，会带出常量算术溢出的警告。0x7fc00000 是静默 NaN，
 * 0x7f800000 是正无穷。 */
static float
float_from_bits(uint32_t bits)
{
   float f;

   memcpy(&f, &bits, sizeof(f));
   return f;
}

static void
check_metadata(void)
{
   const struct metadata_case metadata_cases[] = {
      /* BT.2020 原色与 D65 白点 */
      { "BT2020_D65_600",
        { 0.708f, 0.292f, 0.170f, 0.797f, 0.131f, 0.046f, 0.3127f, 0.3290f },
        600.0f, 0.0f, 600.0f, 400.0f,
        { 35400, 14600, 8500, 39850, 6550, 2300, 15635, 16450 },
        600, 0, 600, 400 },
      /* P3 原色与 D65 白点，最小亮度 0.001 尼特 */
      { "P3_D65_1000",
        { 0.680f, 0.320f, 0.265f, 0.690f, 0.150f, 0.060f, 0.3127f, 0.3290f },
        1000.0f, 0.001f, 2000.0f, 500.0f,
        { 34000, 16000, 13250, 34500, 7500, 3000, 15635, 16450 },
        1000, 10, 2000, 500 },
      /* 未知的元数据：规范允许全部为 0 */
      { "all_zero",
        { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f },
        0.0f, 0.0f, 0.0f, 0.0f,
        { 0, 0, 0, 0, 0, 0, 0, 0 },
        0, 0, 0, 0 },
      /* 非数与负值按 0，超过上限的按上限，正无穷落到上限 */
      { "nan_negative",
        { float_from_bits(0x7fc00000u), -0.5f, 1.5f, 0.5f, 0.0f, 0.0f, 0.0f,
          0.0f },
        -1.0f, float_from_bits(0x7fc00000u), 70000.0f,
        float_from_bits(0x7f800000u),
        { 0, 0, 50000, 25000, 0, 0, 0, 0 },
        0, 0, 65535, 65535 },
      /* 最小亮度 0.0001 尼特（万分之一尼特单位下刚好是 1），其余取小值 */
      { "min_lum_0p0001",
        { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f },
        0.4f, 0.0001f, 0.5f, 65535.4f,
        { 0, 0, 0, 0, 0, 0, 0, 0 },
        0, 1, 1, 65535 },
   };

   for (uint32_t i = 0;
        i < sizeof(metadata_cases) / sizeof(metadata_cases[0]); i++) {
      const struct metadata_case *c = &metadata_cases[i];
      VkHdrMetadataEXT md = {
         .sType = VK_STRUCTURE_TYPE_HDR_METADATA_EXT,
      };
      struct wsi_win32_hdr10_metadata hdr10;

      md.displayPrimaryRed.x = c->chroma[0];
      md.displayPrimaryRed.y = c->chroma[1];
      md.displayPrimaryGreen.x = c->chroma[2];
      md.displayPrimaryGreen.y = c->chroma[3];
      md.displayPrimaryBlue.x = c->chroma[4];
      md.displayPrimaryBlue.y = c->chroma[5];
      md.whitePoint.x = c->chroma[6];
      md.whitePoint.y = c->chroma[7];
      md.maxLuminance = c->max_luminance;
      md.minLuminance = c->min_luminance;
      md.maxContentLightLevel = c->max_content_light_level;
      md.maxFrameAverageLightLevel = c->max_frame_average_light_level;

      hdr10 = wsi_win32_hdr10_metadata(&md);

      CHECK(hdr10.red_primary[0] == c->chroma_code[0],
            "%s: red x %u, expected %u", c->name, hdr10.red_primary[0],
            c->chroma_code[0]);
      CHECK(hdr10.red_primary[1] == c->chroma_code[1],
            "%s: red y %u, expected %u", c->name, hdr10.red_primary[1],
            c->chroma_code[1]);
      CHECK(hdr10.green_primary[0] == c->chroma_code[2],
            "%s: green x %u, expected %u", c->name, hdr10.green_primary[0],
            c->chroma_code[2]);
      CHECK(hdr10.green_primary[1] == c->chroma_code[3],
            "%s: green y %u, expected %u", c->name, hdr10.green_primary[1],
            c->chroma_code[3]);
      CHECK(hdr10.blue_primary[0] == c->chroma_code[4],
            "%s: blue x %u, expected %u", c->name, hdr10.blue_primary[0],
            c->chroma_code[4]);
      CHECK(hdr10.blue_primary[1] == c->chroma_code[5],
            "%s: blue y %u, expected %u", c->name, hdr10.blue_primary[1],
            c->chroma_code[5]);
      CHECK(hdr10.white_point[0] == c->chroma_code[6],
            "%s: white x %u, expected %u", c->name, hdr10.white_point[0],
            c->chroma_code[6]);
      CHECK(hdr10.white_point[1] == c->chroma_code[7],
            "%s: white y %u, expected %u", c->name, hdr10.white_point[1],
            c->chroma_code[7]);
      CHECK(hdr10.max_mastering_luminance == c->max_mastering_luminance,
            "%s: max mastering %u, expected %u", c->name,
            hdr10.max_mastering_luminance, c->max_mastering_luminance);
      CHECK(hdr10.min_mastering_luminance == c->min_mastering_luminance,
            "%s: min mastering %u, expected %u", c->name,
            hdr10.min_mastering_luminance, c->min_mastering_luminance);
      CHECK(hdr10.max_content_light_level ==
               c->max_content_light_level_code,
            "%s: max CLL %u, expected %u", c->name,
            hdr10.max_content_light_level,
            c->max_content_light_level_code);
      CHECK(hdr10.max_frame_average_light_level ==
               c->max_frame_average_light_level_code,
            "%s: max FALL %u, expected %u", c->name,
            hdr10.max_frame_average_light_level,
            c->max_frame_average_light_level_code);
   }
}

/* ---- 选输出 ---- */

struct output_case {
   const char *name;
   struct wsi_win32_rect window;
   int32_t expected;
};

static const struct output_case output_cases[] = {
   /* 第一块屏上的小窗口 */
   { "primary", { 100, 100, 356, 356 }, 0 },
   /* 第二块屏上的小窗口 */
   { "second", { 2000, 10, 2256, 266 }, 1 },
   /* 跨两块屏、第二块上的面积更大 */
   { "straddle_more_second", { 1800, 0, 2056, 256 }, 1 },
   /* 两块屏上的面积相同：取靠前的一块 */
   { "tie", { 1792, 0, 2048, 256 }, 0 },
   /* 全部在屏幕之外 */
   { "outside", { -3000, -3000, -2744, -2744 }, -1 },
   /* 最小化时的窗口矩形（很大的负坐标） */
   { "minimized", { -32000, -32000, -31840, -31972 }, -1 },
   /* 部分在负坐标，与第一块屏仍有交叠 */
   { "negative", { -100, -100, 156, 156 }, 0 },
};

static void
check_pick_output(void)
{
   /* 开发板实测的显示布置：第一块 1920×1080 在原点，第二块 3840×2160 在 x=1920 */
   static const struct wsi_win32_rect outputs[] = {
      { 0, 0, 1920, 1080 },
      { 1920, 0, 5760, 2160 },
   };

   for (uint32_t i = 0;
        i < sizeof(output_cases) / sizeof(output_cases[0]); i++) {
      const struct output_case *c = &output_cases[i];
      const int32_t best = wsi_win32_color_pick_output(
         c->window, outputs, sizeof(outputs) / sizeof(outputs[0]));

      CHECK(best == c->expected, "%s: output %d, expected %d", c->name,
            (int)best, (int)c->expected);
   }

   /* 没有输出时选不到 */
   const struct wsi_win32_rect window = { 0, 0, 1920, 1080 };
   CHECK(wsi_win32_color_pick_output(window, outputs, 0) == -1,
         "no outputs should select -1");
}

/* ---- 显示器的 HDR 判定 ---- */

static void
check_output_is_hdr(void)
{
   /* DXGI_COLOR_SPACE_TYPE：0 是 RGB_FULL_G22_NONE_P709（SDR），12 是
    * RGB_FULL_G2084_NONE_P2020（HDR）；1 是 RGB_FULL_G10_NONE_P709，只用于交换
    * 链；11 是 RESERVED，0xffffffff 是 CUSTOM，两者都不是显示器会报的值 */
   CHECK(!wsi_win32_color_output_is_hdr(0), "ColorSpace 0 is SDR");
   CHECK(wsi_win32_color_output_is_hdr(12), "ColorSpace 12 is HDR");
   CHECK(!wsi_win32_color_output_is_hdr(1), "ColorSpace 1 is not HDR");
   CHECK(!wsi_win32_color_output_is_hdr(11), "ColorSpace 11 is not HDR");
   CHECK(!wsi_win32_color_output_is_hdr(0xffffffffu),
         "ColorSpace CUSTOM is not HDR");
}

/* ---- SDR 原因行的去重 ---- */

/* 把 ASCII 的显示器名转成 DeviceName 的 UTF-16 单元，0 之后填 fill，用来证明
 * 比较只看第一个 0 之前的内容 */
static void
output_name(uint16_t *out, const char *ascii, uint16_t fill)
{
   uint32_t i = 0;

   for (; ascii[i] != '\0' && i + 1 < WSI_WIN32_OUTPUT_NAME_LEN; i++)
      out[i] = (uint16_t)(unsigned char)ascii[i];
   out[i++] = 0;
   for (; i < WSI_WIN32_OUTPUT_NAME_LEN; i++)
      out[i] = fill;
}

static bool
note(struct wsi_win32_output_notes *notes, const char *name,
     uint32_t colorspace, uint32_t bits_per_color, uint16_t fill)
{
   uint16_t raw[WSI_WIN32_OUTPUT_NAME_LEN];
   struct wsi_win32_output_key key;

   output_name(raw, name, fill);
   key = wsi_win32_output_key_make(raw, colorspace, bits_per_color);
   return wsi_win32_output_note_should_log(notes, &key);
}

static void
check_sdr_notes(void)
{
   /* 开发板实测的扩展布置：Linkr 是 \\.\DISPLAY9，1920×1080 在原点（主显示器）；
    * Pixio 是 \\.\DISPLAY10，桌面 1920×1080 在 x=1920（目标模式 3840×2160，
    * 源模式 1920×1080）。高级色彩状态的实测读数是 bitsPerColorChannel=8。 */
   static const struct wsi_win32_rect board[] = {
      { 0, 0, 1920, 1080 },
      { 1920, 0, 3840, 1080 },
   };
   /* 主显示器上的缺省位置；放到 Pixio 工作区左上角加 64 的窗口 */
   const struct wsi_win32_rect on_linkr = { 26, 26, 298, 321 };
   const struct wsi_win32_rect on_pixio = { 1984, 64, 2256, 359 };
   struct wsi_win32_output_notes notes;

   memset(&notes, 0, sizeof(notes));

   CHECK(wsi_win32_color_pick_output(on_linkr, board, 2) == 0,
         "board: window at the default position picks Linkr");
   CHECK(wsi_win32_color_pick_output(on_pixio, board, 2) == 1,
         "board: window placed on Pixio picks Pixio");
   CHECK(wsi_win32_rect_intersection(&on_pixio, &board[1]) == 272 * 295,
         "board: overlap on Pixio %lld",
         (long long)wsi_win32_rect_intersection(&on_pixio, &board[1]));

   /* 同一组只写第一次；名字、ColorSpace、BitsPerColor 任一不同就是新的一组 */
   CHECK(note(&notes, "\\\\.\\DISPLAY9", 0, 8, 0), "Linkr SDR first time");
   CHECK(!note(&notes, "\\\\.\\DISPLAY9", 0, 8, 0), "Linkr SDR again");
   CHECK(!note(&notes, "\\\\.\\DISPLAY9", 0, 8, 0x41),
         "bytes after the terminating 0 do not make a new group");
   CHECK(note(&notes, "\\\\.\\DISPLAY10", 0, 8, 0), "Pixio SDR first time");
   CHECK(note(&notes, "\\\\.\\DISPLAY10", 0, 10, 0),
         "Pixio with another BitsPerColor");
   CHECK(note(&notes, "\\\\.\\DISPLAY10", 1, 8, 0),
         "Pixio with another ColorSpace");
   CHECK(!note(&notes, "\\\\.\\DISPLAY10", 0, 8, 0), "Pixio SDR again");
   CHECK(notes.used == 4 && notes.overflow == 0, "used %u overflow %u",
         notes.used, notes.overflow);

   /* 表满之后：新的一组第 1、10 次与 100 的倍数次写 */
   for (uint32_t bpc = 100; notes.used < WSI_WIN32_OUTPUT_NOTE_SLOTS; bpc++)
      CHECK(note(&notes, "\\\\.\\DISPLAY10", 0, bpc, 0), "fill slot %u",
            notes.used);
   for (uint32_t n = 1; n <= 200; n++) {
      const bool expected = n == 1 || n == 10 || n == 100 || n == 200;
      CHECK(note(&notes, "\\\\.\\DISPLAY11", 0, n, 0) == expected,
            "overflow %u should log %d", n, (int)expected);
   }
   /* 已记下的组仍不写 */
   CHECK(!note(&notes, "\\\\.\\DISPLAY9", 0, 8, 0), "Linkr SDR after overflow");

   /* 名字为空指针与 31 个单元以上的名字 */
   struct wsi_win32_output_key empty = wsi_win32_output_key_make(NULL, 0, 8);
   CHECK(empty.name[0] == 0 && empty.name[WSI_WIN32_OUTPUT_NAME_LEN - 1] == 0,
         "NULL name is empty");
   uint16_t full[WSI_WIN32_OUTPUT_NAME_LEN];
   for (uint32_t i = 0; i < WSI_WIN32_OUTPUT_NAME_LEN; i++)
      full[i] = 'A';
   struct wsi_win32_output_key longest =
      wsi_win32_output_key_make(full, 0, 8);
   CHECK(longest.name[WSI_WIN32_OUTPUT_NAME_LEN - 2] == 'A' &&
            longest.name[WSI_WIN32_OUTPUT_NAME_LEN - 1] == 0,
         "unterminated name is cut to 31 units");
}

int
main(void)
{
   check_table();
   check_row_rules();
   check_filter();
   check_metadata();
   check_pick_output();
   check_output_is_hdr();
   check_sdr_notes();

   if (failures == 0) {
      printf("wsi_win32_color: all checks passed\n");
      return 0;
   }

   printf("wsi_win32_color: %d checks failed\n", failures);
   return 1;
}
