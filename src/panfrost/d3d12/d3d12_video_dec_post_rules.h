/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 解码之后的后处理的纯逻辑头（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 两件事：
 *   - 解码直方图：能力的三个取值（分量位、分箱数、计数位深）与一个分量在原生
 *     输出里的几何（平面号、每行样本数、行数、样本的字节数与步长、平面内起点、
 *     分箱前的右移位数）；
 *   - 解码时转换：输入与输出的格式，两侧颜色空间对的结论，以及输出尺寸与缩放
 *     范围的核对。
 *
 * 输入一侧的颜色空间由调用方经 d3d12_video_process_pair_check 判定（能力回答、
 * 建处理器与每帧录制共用那一份），结论作参数传入；输入与输出的格式都只收解码
 * 原生输出的 NV12、P010，由本头判定。本头不包含 DDI 头、不调用 C 外壳，只有
 * 静态内联函数；C 与 C++ 都能包含（单测按 C 包含）。
 *
 * 枚举与常量与 WDK 头 d3d12umddi.h 同值（DXGI 的两个格式取 dxgi.h），
 * d3d12_video_caps.c 用 _Static_assert 逐项核对。
 *
 * 文档：VID-D12V
 */

#ifndef D3D12_VIDEO_DEC_POST_RULES_H
#define D3D12_VIDEO_DEC_POST_RULES_H

#include <stdint.h>

/* 原因短词：能力回答与录制拒绝行的 field=<短词>。两侧颜色空间与格式对的原因由
 * 共用的格式对判定给出（input-format、output-format、stereo、color-space、size），
 * 本头只定义自己判定的这几项。 */
#define D3D12_VIDEO_DEC_POST_WHY_PROFILE "profile"
#define D3D12_VIDEO_DEC_POST_WHY_FORMAT "format"
#define D3D12_VIDEO_DEC_POST_WHY_SIZE "size"
#define D3D12_VIDEO_DEC_POST_WHY_DECODE_FORMAT "decode-format"
#define D3D12_VIDEO_DEC_POST_WHY_OUTPUT_FORMAT "output-format"
#define D3D12_VIDEO_DEC_POST_WHY_OUTPUT_SIZE "output-size"
#define D3D12_VIDEO_DEC_POST_WHY_UPSCALE "upscale"

/* 直方图的两个格式：DXGI_FORMAT_NV12 与 DXGI_FORMAT_P010 的取值。本驱动的解码
 * 输出只有这两种（8 位与 10 位各一）。 */
#define D3D12_VIDEO_DEC_POST_FORMAT_NV12 103u
#define D3D12_VIDEO_DEC_POST_FORMAT_P010 104u

/* 直方图的取值：分箱数 256、计数位深 32、一个分量的缓冲 256 × 4 字节，缓冲的
 * 起点按 256 字节对齐（WDK 头的 D3D12_VIDEO_DECODE_MIN_HISTOGRAM_OFFSET_ALIGNMENT）。
 * 分箱数不小于 64 且是 2 的幂，256 对 8 位样本是逐值一箱、对 10 位样本是每 4 个
 * 码值一箱。 */
#define D3D12_VIDEO_DEC_HIST_BINS 256u
#define D3D12_VIDEO_DEC_HIST_BITS 32u
#define D3D12_VIDEO_DEC_HIST_BYTES 1024u
#define D3D12_VIDEO_DEC_HIST_OFFSET_ALIGN 256u

/* P010 的样本是 10 位码值左移 6 位的 16 位值，分箱前右移 8 位即取码值的高 8 位
 * （v10 >> 2）；NV12 的样本已是 8 位，不移。 */
#define D3D12_VIDEO_DEC_HIST_SHIFT_P010 8u

/* 分量的编号：与 D3D12DDI_VIDEO_DECODE_HISTOGRAM_COMPONENT_0041 同值。几何函数
 * 的 component 取它。 */
enum d3d12_video_dec_hist_component {
   D3D12_VIDEO_DEC_HIST_COMPONENT_Y = 0,
   D3D12_VIDEO_DEC_HIST_COMPONENT_U = 1,
   D3D12_VIDEO_DEC_HIST_COMPONENT_V = 2,
   D3D12_VIDEO_DEC_HIST_COMPONENT_A = 3,
};

/* 分量的位：与 D3D12DDI_VIDEO_DECODE_HISTOGRAM_COMPONENT_FLAG_0041 同值，能力
 * 回答的 Components 用它。NV12 与 P010 都报 Y、U、V 三位，不报 A。 */
#define D3D12_VIDEO_DEC_HIST_FLAG_Y 0x1u
#define D3D12_VIDEO_DEC_HIST_FLAG_U 0x2u
#define D3D12_VIDEO_DEC_HIST_FLAG_V 0x4u
#define D3D12_VIDEO_DEC_HIST_FLAG_A 0x8u
#define D3D12_VIDEO_DEC_HIST_FLAG_YUV \
   (D3D12_VIDEO_DEC_HIST_FLAG_Y | D3D12_VIDEO_DEC_HIST_FLAG_U | \
    D3D12_VIDEO_DEC_HIST_FLAG_V)

/* 转换能力的两个取值：与
 * D3D12DDI_VIDEO_DECODE_CONVERSION_SUPPORT_FLAG_0020_SUPPORTED、
 * D3D12DDI_VIDEO_SCALE_SUPPORT_FLAG_0022_EVEN_DIMENSIONS_ONLY 同值。缩放只报
 * 缩小：最小 2×2、最大是解码尺寸，宽高须为偶数（NV12 与 P010 的色度按 2×2
 * 取样）。 */
#define D3D12_VIDEO_DEC_CONV_SUPPORTED 0x1u
#define D3D12_VIDEO_DEC_CONV_SCALE_EVEN_ONLY 0x2u
#define D3D12_VIDEO_DEC_CONV_MIN_SIZE 2u

/* DECODE_SUPPORT 的配置位：与
 * D3D12DDI_VIDEO_DECODE_CONFIGURATION_FLAG_0020_POST_PROCESSING_SUPPORTED 同值。
 * 报出这一位表示解码之后可以按转换参数做后处理，应用才会给出转换参数与直方图
 * 缓冲。 */
#define D3D12_VIDEO_DEC_CONFIG_POST_PROCESSING 0x2u

/* 一个分量在解码原生输出里的几何。plane 0 是亮度，1 是两个色度样本交织的平面。
 * samples_per_row × rows 个样本从 plane_offset 起、按 sample_stride 的字节距离
 * 排列（步长大于 sample_bytes 表示同一平面里交织着另一个分量）。 */
struct d3d12_video_dec_hist_geometry {
   uint32_t plane;
   uint32_t samples_per_row;
   uint32_t rows;
   uint32_t sample_bytes;
   uint32_t sample_stride;
   uint32_t plane_offset;
   uint32_t shift;
};

/* 一种解码格式的直方图能力。NV12 与 P010 回分量位 0x7、分箱 256、计数位深 32；
 * 其余格式返回 0、0、0。三个出参始终写出，返回 1 表示这种格式报直方图。 */
static inline int
d3d12_video_dec_hist_caps(uint32_t format, uint32_t *components,
                          uint32_t *bins, uint32_t *bits)
{
   uint32_t c = 0u, n = 0u, b = 0u;

   if (format == D3D12_VIDEO_DEC_POST_FORMAT_NV12 ||
       format == D3D12_VIDEO_DEC_POST_FORMAT_P010) {
      c = D3D12_VIDEO_DEC_HIST_FLAG_YUV;
      n = D3D12_VIDEO_DEC_HIST_BINS;
      b = D3D12_VIDEO_DEC_HIST_BITS;
   }
   if (components != NULL)
      *components = c;
   if (bins != NULL)
      *bins = n;
   if (bits != NULL)
      *bits = b;
   return c != 0u;
}

/* 一个分量的几何。可见区是 width × height 个亮度样本与 (width / 2) ×
 * (height / 2) 个色度样本，不计对齐出来的行与列。分量不在格式里（NV12 与 P010
 * 都没有 A）、格式不是这两种、宽高有 0 或该分量的样本数为 0 时返回 0，出参全 0。
 * 返回 1 表示 g 已写好。 */
static inline int
d3d12_video_dec_hist_geometry(uint32_t format, uint32_t component,
                              uint32_t width, uint32_t height,
                              struct d3d12_video_dec_hist_geometry *g)
{
   struct d3d12_video_dec_hist_geometry geo;
   uint32_t sample_bytes, shift;

   if (g == NULL)
      return 0;
   g->plane = 0u;
   g->samples_per_row = 0u;
   g->rows = 0u;
   g->sample_bytes = 0u;
   g->sample_stride = 0u;
   g->plane_offset = 0u;
   g->shift = 0u;

   if (width == 0u || height == 0u)
      return 0;
   if (format == D3D12_VIDEO_DEC_POST_FORMAT_NV12) {
      sample_bytes = 1u;
      shift = 0u;
   } else if (format == D3D12_VIDEO_DEC_POST_FORMAT_P010) {
      sample_bytes = 2u;
      shift = D3D12_VIDEO_DEC_HIST_SHIFT_P010;
   } else {
      return 0;
   }
   if (component > D3D12_VIDEO_DEC_HIST_COMPONENT_V)
      return 0;

   geo.plane = 0u;
   geo.plane_offset = 0u;
   geo.sample_bytes = sample_bytes;
   geo.shift = shift;
   if (component == D3D12_VIDEO_DEC_HIST_COMPONENT_Y) {
      geo.samples_per_row = width;
      geo.rows = height;
      geo.sample_stride = sample_bytes;
   } else {
      /* 色度平面：两个分量交织，相邻的同分量样本相隔两个样本。V 的起点比 U
       * 多一个样本（交织的次序是 U、V）。 */
      geo.plane = 1u;
      geo.samples_per_row = width / 2u;
      geo.rows = height / 2u;
      geo.sample_stride = 2u * sample_bytes;
      geo.plane_offset =
         component == D3D12_VIDEO_DEC_HIST_COMPONENT_V ? sample_bytes : 0u;
   }
   if (geo.samples_per_row == 0u || geo.rows == 0u)
      return 0;

   *g = geo;
   return 1;
}

/* 解码原生输出的格式：NV12 或 P010。解码单元的输出只有这两种，转换的输入与
 * 输出都只收它们（8 位与 10 位各一）。返回 1 表示可以。 */
static inline int
d3d12_video_dec_conv_format_ok(uint32_t format)
{
   return format == D3D12_VIDEO_DEC_POST_FORMAT_NV12 ||
          format == D3D12_VIDEO_DEC_POST_FORMAT_P010;
}

/* 转换的核对：输入的格式、输出的格式、两侧颜色空间与格式对的结论、输出尺寸与
 * 缩放范围。pair_why 是调用方经 d3d12_video_process_pair_check 对同一对输入输出
 * 判定的结论（通过时为 NULL），本头在颜色空间一步按它拒绝，原因短词沿用那一处
 * 的短词（例如 "color-space"）。次序固定，第一处不合即停：
 *   1. 输入的格式是 NV12 或 P010（decode-format；YUY2 一类的打包格式不在
 *      解码原生输出之列）；
 *   2. 输出的格式是 NV12 或 P010（output-format）；
 *   3. 两侧颜色空间与格式对通过（pair_why 为 NULL）；
 *   4. 输出宽高非 0 且为偶数（output-size）；
 *   5. 输出宽高不大于解码宽高（upscale：本驱动只报缩小）。
 * 通过返回 1、*why 置 NULL；拒绝返回 0、*why 置短词。why 不得为空。 */
static inline int
d3d12_video_dec_conv_check(uint32_t decode_format, uint32_t out_format,
                           const char *pair_why, uint32_t decode_width,
                           uint32_t decode_height, uint32_t out_width,
                           uint32_t out_height, const char **why)
{
   *why = NULL;
   if (!d3d12_video_dec_conv_format_ok(decode_format)) {
      *why = D3D12_VIDEO_DEC_POST_WHY_DECODE_FORMAT;
      return 0;
   }
   if (!d3d12_video_dec_conv_format_ok(out_format)) {
      *why = D3D12_VIDEO_DEC_POST_WHY_OUTPUT_FORMAT;
      return 0;
   }
   if (pair_why != NULL) {
      *why = pair_why;
      return 0;
   }
   if (out_width == 0u || out_height == 0u || (out_width & 1u) != 0u ||
       (out_height & 1u) != 0u) {
      *why = D3D12_VIDEO_DEC_POST_WHY_OUTPUT_SIZE;
      return 0;
   }
   if (out_width > decode_width || out_height > decode_height) {
      *why = D3D12_VIDEO_DEC_POST_WHY_UPSCALE;
      return 0;
   }
   return 1;
}

#endif /* D3D12_VIDEO_DEC_POST_RULES_H */
