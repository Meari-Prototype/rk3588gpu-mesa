/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-WSI-HDR

#ifndef WSI_COMMON_WIN32_COLOR_H
#define WSI_COMMON_WIN32_COLOR_H

#include <stdbool.h>
#include <stdint.h>

#include <vulkan/vulkan_core.h>

/* Win32 交换链的格式、色彩空间、HDR 元数据与显示器的纯判定。
 *
 * 这里的函数只读入参与静态表，不读全局状态、不建设备、不要窗口，C 与 C++ 都
 * 可以包含。调用点不另加条件；主机单测直接传入表里的取值与开发板的显示布置。
 *
 * 格式表五行，次序固定。前两行是 SDR 的 8 位格式，任何时候都报；第三行是
 * 10 位的 SDR 格式，只在硬件呈现路线（共享纹理加 DXGI 合成交换链）上可用；
 * 第四、五行是 HDR：10 位的 HDR10（ST2084、BT.2020 容器）与 FP16 的 scRGB
 * 线性。两者都要求硬件呈现路线、实例启用 VK_EXT_swapchain_colorspace，并且
 * 窗口所在的显示器打开 HDR。A2R10G10B10 没有对应的 DXGI 格式，不报。
 *
 * DXGI 的数值以整数写进表：本头不引 Windows 头，驱动里由 .cpp 用
 * static_assert 与 SDK 常量比对。VkFormat、VkColorSpaceKHR 用 vulkan_core.h
 * 的名字。DXGI_FORMAT 的 B8G8R8A8_UNORM 为 87、R10G10B10A2_UNORM 为 24、
 * R16G16B16A16_FLOAT 为 10；DXGI_COLOR_SPACE_TYPE 的
 * RGB_FULL_G22_NONE_P709 为 0、RGB_FULL_G10_NONE_P709 为 1、
 * RGB_FULL_G2084_NONE_P2020 为 12。
 */

#define WSI_WIN32_COLOR_ROWS 5

struct wsi_win32_color_entry {
   VkFormat vk_format;
   VkColorSpaceKHR vk_colorspace;
   /* DXGI_FORMAT 与 DXGI_COLOR_SPACE_TYPE 的数值；合成交换链与共享纹理都按它建 */
   uint32_t dxgi_format;
   uint32_t dxgi_colorspace;
   /* 只在硬件呈现路线上可用 */
   bool needs_hw;
   /* 要求实例启用 VK_EXT_swapchain_colorspace */
   bool needs_colorspace_ext;
   /* 要求窗口所在的显示器打开 HDR */
   bool needs_hdr;
};

/* 返回表首项与行数。行数写进 *count；*count 为 NULL 时只返回首项。 */
static inline const struct wsi_win32_color_entry *
wsi_win32_color_table(uint32_t *count)
{
   static const struct wsi_win32_color_entry entries[WSI_WIN32_COLOR_ROWS] = {
      /* SDR 8 位，sRGB 非线性 */
      { VK_FORMAT_B8G8R8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, 87, 0,
        false, false, false },
      { VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, 87, 0,
        false, false, false },
      /* SDR 10 位：只认核心色彩空间，不要求实例扩展 */
      { VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
        24, 0, true, false, false },
      /* HDR10：10 位、ST2084，DXGI 色彩空间 2084/P2020 */
      { VK_FORMAT_A2B10G10R10_UNORM_PACK32,
        VK_COLOR_SPACE_HDR10_ST2084_EXT, 24, 12, true, true, true },
      /* scRGB：FP16 线性，DXGI 色彩空间 G10/P709（缺省的浮点色彩空间） */
      { VK_FORMAT_R16G16B16A16_SFLOAT,
        VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT, 10, 1, true, true, true },
   };

   if (count != NULL)
      *count = WSI_WIN32_COLOR_ROWS;

   return entries;
}

/* 按表的次序输出满足条件的行号，返回满足条件的真实个数。
 *
 * 条件是三样：硬件呈现路线、实例启用色彩空间扩展、窗口所在显示器打开 HDR。
 * 前两行没有条件，任何组合都出现。cap 是 out 能容纳的项数：不够时不越界写，
 * 但返回值仍是真实个数，调用方按它决定表里一共该有多少行。out 为 NULL 时只
 * 计数（cap 忽略）。 */
static inline uint32_t
wsi_win32_color_filter(bool hw_route, bool has_colorspace_ext, bool hdr_on,
                       int32_t *out, uint32_t cap)
{
   const struct wsi_win32_color_entry *entries = wsi_win32_color_table(NULL);
   uint32_t count = 0;

   for (uint32_t i = 0; i < WSI_WIN32_COLOR_ROWS; i++) {
      if (entries[i].needs_hw && !hw_route)
         continue;
      if (entries[i].needs_colorspace_ext && !has_colorspace_ext)
         continue;
      if (entries[i].needs_hdr && !hdr_on)
         continue;

      if (out != NULL && count < cap)
         out[count] = (int32_t)i;
      count++;
   }

   return count;
}

/* 按 VkFormat 与 VkColorSpaceKHR 找行号；表里没有这一对时为 -1。 */
static inline int32_t
wsi_win32_color_find(VkFormat vk_format, VkColorSpaceKHR vk_colorspace)
{
   const struct wsi_win32_color_entry *entries = wsi_win32_color_table(NULL);

   for (uint32_t i = 0; i < WSI_WIN32_COLOR_ROWS; i++) {
      if (entries[i].vk_format == vk_format &&
          entries[i].vk_colorspace == vk_colorspace)
         return (int32_t)i;
   }

   return -1;
}

/* 软件呈现路线能不能用这一行：只有两行 8 位格式可以。
 * 软件路线按 32 位 8 位通道的 DIB 逐行拷贝，10 位与 FP16 的内容会变成错误的
 * 颜色，所以这两类格式在硬件路线失败时不退回软件路线。 */
static inline bool
wsi_win32_color_sw_ok(int32_t row)
{
   return row == 0 || row == 1;
}

/* 建链时要不要调 IDXGISwapChain3::SetColorSpace1：两个 HDR 行要。
 * 8 位与 10 位 SDR 的缺省色彩空间就是 sRGB 非线性，不用调。 */
static inline bool
wsi_win32_color_needs_set(int32_t row)
{
   return row == 3 || row == 4;
}

/* 要不要把 VkHdrMetadataEXT 交给 DXGI：只有 10 位的 HDR10 行。
 * DXGI 的 HDR10 元数据类型只对 ST2084 有意义；scRGB 与 SDR 的行存下元数据但并不
 * 转交，避免给合成器送去与这一行色彩空间不符的值。 */
static inline bool
wsi_win32_color_metadata_ok(int32_t row)
{
   return row == 3;
}

/* 窗口矩形与显示器矩形。left/top/right/bottom 与 GetWindowRect 的 RECT、
 * DXGI_OUTPUT_DESC.DesktopCoordinates 同一口径：右下边不含在矩形内。 */
struct wsi_win32_rect {
   int32_t left;
   int32_t top;
   int32_t right;
   int32_t bottom;
};

/* 两个矩形的交叠面积；不相交为 0。宽高先按 64 位求差再乘，避免大坐标相乘溢出。 */
static inline int64_t
wsi_win32_rect_intersection(const struct wsi_win32_rect *a,
                            const struct wsi_win32_rect *b)
{
   const int64_t width =
      (int64_t)(a->right < b->right ? a->right : b->right) -
      (int64_t)(a->left > b->left ? a->left : b->left);
   const int64_t height =
      (int64_t)(a->bottom < b->bottom ? a->bottom : b->bottom) -
      (int64_t)(a->top > b->top ? a->top : b->top);

   if (width <= 0 || height <= 0)
      return 0;

   return width * height;
}

/* 选窗口所在的显示器：交叠面积最大的一个，面积相等时取靠前的一个，都没有
 * 交叠时为 -1。窗口矩形传 GetWindowRect 的值（最小化时是很大的负坐标），显示
 * 器矩形传 DXGI_OUTPUT_DESC.DesktopCoordinates。输出来自枚举，次序由调用方给。 */
static inline int32_t
wsi_win32_color_pick_output(struct wsi_win32_rect window,
                            const struct wsi_win32_rect *outputs,
                            uint32_t count)
{
   int32_t best = -1;
   int64_t best_area = 0;

   for (uint32_t i = 0; i < count; i++) {
      const int64_t area = wsi_win32_rect_intersection(&window, &outputs[i]);

      if (area > 0 && (best < 0 || area > best_area)) {
         best = (int32_t)i;
         best_area = area;
      }
   }

   return best;
}

/* 显示器的 DXGI 色彩空间是否表示 HDR 打开。
 *
 * DXGI_OUTPUT_DESC1.ColorSpace 为 RGB_FULL_G2084_NONE_P2020（12）表示显示器在高级
 * 色彩状态下工作，为 RGB_FULL_G22_NONE_P709（0）表示只有 SDR。
 * RGB_FULL_G10_NONE_P709（1）只是交换链的中间色彩空间，显示器不会报它；与其余
 * 取值一样按 SDR 处理。 */
static inline bool
wsi_win32_color_output_is_hdr(uint32_t dxgi_colorspace)
{
   return dxgi_colorspace == 12;
}

/* 判为 SDR 时写的原因行按“显示器名、ColorSpace、BitsPerColor”这一组取值去重：
 * 同一组只写第一次，窗口移动或改尺寸只改变交叠面积，不再重复写。
 *
 * 显示器名是 DXGI_OUTPUT_DESC1.DeviceName（32 个 UTF-16 单元，以 0 结尾），按
 * uint16_t 存，本头因此不必引 Windows 头。记录表满了之后，新的一组按溢出计数，
 * 第 1、10 次与 100 的倍数次写，与其余原因行的计数方式相同。 */
#define WSI_WIN32_OUTPUT_NAME_LEN 32
#define WSI_WIN32_OUTPUT_NOTE_SLOTS 8

struct wsi_win32_output_key {
   uint16_t name[WSI_WIN32_OUTPUT_NAME_LEN];
   uint32_t colorspace;
   uint32_t bits_per_color;
};

struct wsi_win32_output_notes {
   uint32_t used;
   uint32_t overflow;
   struct wsi_win32_output_key keys[WSI_WIN32_OUTPUT_NOTE_SLOTS];
};

/* 由显示器名与两个读数组成一组取值。名字到第一个 0 为止，最多取 31 个单元，
 * 其余填 0，比较时不受源缓冲区里 0 之后内容的影响。 */
static inline struct wsi_win32_output_key
wsi_win32_output_key_make(const uint16_t *name, uint32_t colorspace,
                          uint32_t bits_per_color)
{
   struct wsi_win32_output_key key;
   uint32_t i = 0;

   for (; i + 1 < WSI_WIN32_OUTPUT_NAME_LEN && name != NULL && name[i] != 0; i++)
      key.name[i] = name[i];
   for (; i < WSI_WIN32_OUTPUT_NAME_LEN; i++)
      key.name[i] = 0;
   key.colorspace = colorspace;
   key.bits_per_color = bits_per_color;

   return key;
}

static inline bool
wsi_win32_output_key_equal(const struct wsi_win32_output_key *a,
                           const struct wsi_win32_output_key *b)
{
   if (a->colorspace != b->colorspace || a->bits_per_color != b->bits_per_color)
      return false;

   for (uint32_t i = 0; i < WSI_WIN32_OUTPUT_NAME_LEN; i++) {
      if (a->name[i] != b->name[i])
         return false;
   }

   return true;
}

/* 这一组取值要不要写一行。记录过的组返回假；新的一组在表未满时记下并返回真；
 * 表满时按溢出计数决定。调用方负责加锁（WSI 里在 color_mutex 内调用）。 */
static inline bool
wsi_win32_output_note_should_log(struct wsi_win32_output_notes *notes,
                                 const struct wsi_win32_output_key *key)
{
   for (uint32_t i = 0; i < notes->used; i++) {
      if (wsi_win32_output_key_equal(&notes->keys[i], key))
         return false;
   }

   if (notes->used < WSI_WIN32_OUTPUT_NOTE_SLOTS) {
      notes->keys[notes->used++] = *key;
      return true;
   }

   const uint32_t n = ++notes->overflow;
   return n == 1 || n == 10 || (n % 100) == 0;
}

/* VkHdrMetadataEXT 换算成 DXGI_HDR_METADATA_HDR10，字段与取值单位照 SDK：
 *
 *   RedPrimary、GreenPrimary、BluePrimary、WhitePoint 各两项（x、y），单位是
 *   五万分之一（色度乘以 50000 后四舍五入，CIE 的色度不超过 1，上限 50000）；
 *   MaxMasteringLuminance 是整数尼特；MinMasteringLuminance 是万分之一尼特
 *   （乘以 10000 后四舍五入）；MaxContentLightLevel、MaxFrameAverageLightLevel
 *   是整数尼特，上限 65535。
 *
 * 非数与负值按 0（未知的元数据在规范里可以填 0）；超过上限的按上限，正无穷
 * 因此落到上限。输入是 float，先转 double 再乘，避免色度在乘法里损失精度。 */
struct wsi_win32_hdr10_metadata {
   uint16_t red_primary[2];
   uint16_t green_primary[2];
   uint16_t blue_primary[2];
   uint16_t white_point[2];
   uint32_t max_mastering_luminance;
   uint32_t min_mastering_luminance;
   uint16_t max_content_light_level;
   uint16_t max_frame_average_light_level;
};

/* 色度分量 → 五万分之一单位。非数与负值按 0，上限 50000。 */
static inline uint16_t
wsi_win32_color_xy_code(float v)
{
   double d;

   if (!(v > 0.0f))
      return 0;

   d = (double)v * 50000.0;
   if (d >= 50000.0)
      return 50000;

   /* d 非负，截断即四舍五入到整数 */
   return (uint16_t)(d + 0.5);
}

/* 标量 → 按 scale 放大的整数。非数与负值按 0，达到 cap 的按 cap。 */
static inline uint32_t
wsi_win32_color_scaled_code(float v, double scale, uint32_t cap)
{
   double d;

   if (!(v > 0.0f))
      return 0;

   d = (double)v * scale;
   if (d >= (double)cap)
      return cap;

   /* d 非负，截断即四舍五入到整数 */
   return (uint32_t)(d + 0.5);
}

static inline struct wsi_win32_hdr10_metadata
wsi_win32_hdr10_metadata(const VkHdrMetadataEXT *metadata)
{
   struct wsi_win32_hdr10_metadata out;

   out.red_primary[0] = wsi_win32_color_xy_code(metadata->displayPrimaryRed.x);
   out.red_primary[1] = wsi_win32_color_xy_code(metadata->displayPrimaryRed.y);
   out.green_primary[0] =
      wsi_win32_color_xy_code(metadata->displayPrimaryGreen.x);
   out.green_primary[1] =
      wsi_win32_color_xy_code(metadata->displayPrimaryGreen.y);
   out.blue_primary[0] =
      wsi_win32_color_xy_code(metadata->displayPrimaryBlue.x);
   out.blue_primary[1] =
      wsi_win32_color_xy_code(metadata->displayPrimaryBlue.y);
   out.white_point[0] = wsi_win32_color_xy_code(metadata->whitePoint.x);
   out.white_point[1] = wsi_win32_color_xy_code(metadata->whitePoint.y);
   out.max_mastering_luminance =
      wsi_win32_color_scaled_code(metadata->maxLuminance, 1.0, 0xffffffffu);
   out.min_mastering_luminance =
      wsi_win32_color_scaled_code(metadata->minLuminance, 10000.0, 0xffffffffu);
   out.max_content_light_level = (uint16_t)
      wsi_win32_color_scaled_code(metadata->maxContentLightLevel, 1.0, 0xffffu);
   out.max_frame_average_light_level = (uint16_t)
      wsi_win32_color_scaled_code(metadata->maxFrameAverageLightLevel, 1.0,
                                  0xffffu);

   return out;
}

#endif /* WSI_COMMON_WIN32_COLOR_H */
