/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 解码直方图与解码时转换的纯逻辑用例（模块文档
 * rk3588gpu-win/docs/video/d3d12-video/）：只 include d3d12_video_dec_post_rules.h，
 * 不建设备、不调 DDI 入口，逐项核对能力取值、一个分量的几何，以及转换的格式、
 * 颜色空间、尺寸与缩放核对（输入与输出的格式都只收 NV12、P010）。
 *
 * 真实输入：解码一侧的尺寸与格式取探针 -vdec 实际交的取值（H.264 段 320×240
 * NV12，HEVC Main10 段 320×256 P010）；P010 的样本是 10 位码值左移 6 位的 16 位
 * 值。几何的期望按格式的子采样与位深推出：16×8 合成帧、1920×1080 的组数，
 * P010 取右移 8 位。格式与尺寸的
 * 拒绝取值按设计（非平面格式、A 分量、宽高为 0；输入一侧另有 MJPEG、JPEG 的
 * 4:2:2 行收的 YUY2）。
 * 文档：VID-D12V
 */

#include "d3d12_video_dec_post_rules.h"

#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* DXGI 的格式取值（与 dxgi.h 同值；用例只做数值比较）。 */
enum {
   FMT_NV12 = 103,
   FMT_P010 = 104,
   FMT_R8G8B8A8_UNORM = 28,
   FMT_YUY2 = 107,
};

/* 一格几何的期望；不符时打出实际的取值。 */
static void
expect_geo(unsigned line, uint32_t format, uint32_t component, uint32_t width,
           uint32_t height, uint32_t plane, uint32_t samples_per_row,
           uint32_t rows, uint32_t sample_bytes, uint32_t sample_stride,
           uint32_t plane_offset, uint32_t shift)
{
   struct d3d12_video_dec_hist_geometry g;

   if (d3d12_video_dec_hist_geometry(format, component, width, height, &g) !=
       1) {
      fprintf(stderr, "FAIL %u: geometry fmt=%u component=%u %ux%u rejected\n",
              line, format, component, width, height);
      fails++;
      return;
   }
   if (g.plane != plane || g.samples_per_row != samples_per_row ||
       g.rows != rows || g.sample_bytes != sample_bytes ||
       g.sample_stride != sample_stride || g.plane_offset != plane_offset ||
       g.shift != shift) {
      fprintf(stderr,
              "FAIL %u: fmt=%u component=%u %ux%u got plane=%u row=%u rows=%u "
              "bytes=%u stride=%u offset=%u shift=%u\n",
              line, format, component, width, height, g.plane,
              g.samples_per_row, g.rows, g.sample_bytes, g.sample_stride,
              g.plane_offset, g.shift);
      fails++;
   }
}

#define EXPECT_GEO(fmt, comp, w, h, plane, row, rows, bytes, stride, off, sh) \
   expect_geo(__LINE__, (fmt), (comp), (w), (h), (plane), (row), (rows),      \
              (bytes), (stride), (off), (sh))

/* ---- 1. 能力取值 ------------------------------------------------------------ */

static void
case_hist_caps(void)
{
   uint32_t c = 99u, n = 99u, b = 99u;

   CHECK(d3d12_video_dec_hist_caps(FMT_NV12, &c, &n, &b) == 1);
   CHECK(c == D3D12_VIDEO_DEC_HIST_FLAG_YUV);
   CHECK(n == D3D12_VIDEO_DEC_HIST_BINS && b == D3D12_VIDEO_DEC_HIST_BITS);

   CHECK(d3d12_video_dec_hist_caps(FMT_P010, &c, &n, &b) == 1);
   CHECK(c == D3D12_VIDEO_DEC_HIST_FLAG_YUV);
   CHECK(n == 256u && b == 32u);

   /* 其余格式答不支持，三个出参都是 0。 */
   CHECK(d3d12_video_dec_hist_caps(FMT_R8G8B8A8_UNORM, &c, &n, &b) == 0);
   CHECK(c == 0u && n == 0u && b == 0u);
   CHECK(d3d12_video_dec_hist_caps(0u, &c, &n, &b) == 0);
   CHECK(c == 0u && n == 0u && b == 0u);

   /* 一个分量的缓冲是 256 个 32 位计数，起点按 256 字节对齐。 */
   CHECK(D3D12_VIDEO_DEC_HIST_BYTES == 4u * 256u);
   CHECK(D3D12_VIDEO_DEC_HIST_OFFSET_ALIGN == 256u);
}

/* ---- 2. 亮度分量的几何 ------------------------------------------------------ */

static void
case_geometry_luma(void)
{
   /* 探针 -vdec 的 H.264 段：320×240 NV12。 */
   EXPECT_GEO(FMT_NV12, D3D12_VIDEO_DEC_HIST_COMPONENT_Y, 320, 240, 0, 320,
              240, 1, 1, 0, 0);

   /* 探针 -vdec 的 HEVC Main10 段：编码尺寸 320×256 P010，存 v10 << 6。 */
   EXPECT_GEO(FMT_P010, D3D12_VIDEO_DEC_HIST_COMPONENT_Y, 320, 256, 0, 320,
              256, 2, 2, 0, 8);

   /* 1920×1080 的亮度（组数按宽高与子采样推出）。 */
   EXPECT_GEO(FMT_NV12, D3D12_VIDEO_DEC_HIST_COMPONENT_Y, 1920, 1080, 0,
              1920, 1080, 1, 1, 0, 0);
   EXPECT_GEO(FMT_P010, D3D12_VIDEO_DEC_HIST_COMPONENT_Y, 1920, 1080, 0,
              1920, 1080, 2, 2, 0, 8);
}

/* ---- 3. 色度分量的几何 ------------------------------------------------------ */

static void
case_geometry_chroma(void)
{
   /* 16×8 P010 合成帧：色度每行 8 个样本、4 行，U 与 V 交织，
    * V 的起点比 U 多一个样本。 */
   EXPECT_GEO(FMT_P010, D3D12_VIDEO_DEC_HIST_COMPONENT_U, 16, 8, 1, 8, 4, 2,
              4, 0, 8);
   EXPECT_GEO(FMT_P010, D3D12_VIDEO_DEC_HIST_COMPONENT_V, 16, 8, 1, 8, 4, 2,
              4, 2, 8);

   /* 1920×1080 的色度：960×540 个样本（组数按宽高与子采样推出）。 */
   EXPECT_GEO(FMT_NV12, D3D12_VIDEO_DEC_HIST_COMPONENT_U, 1920, 1080, 1, 960,
              540, 1, 2, 0, 0);
   EXPECT_GEO(FMT_NV12, D3D12_VIDEO_DEC_HIST_COMPONENT_V, 1920, 1080, 1, 960,
              540, 1, 2, 1, 0);
   EXPECT_GEO(FMT_P010, D3D12_VIDEO_DEC_HIST_COMPONENT_U, 1920, 1080, 1, 960,
              540, 2, 4, 0, 8);
   EXPECT_GEO(FMT_P010, D3D12_VIDEO_DEC_HIST_COMPONENT_V, 1920, 1080, 1, 960,
              540, 2, 4, 2, 8);

   /* 探针 -vdec 的 H.264 段与 HEVC Main10 段。 */
   EXPECT_GEO(FMT_NV12, D3D12_VIDEO_DEC_HIST_COMPONENT_U, 320, 240, 1, 160,
              120, 1, 2, 0, 0);
   EXPECT_GEO(FMT_NV12, D3D12_VIDEO_DEC_HIST_COMPONENT_V, 320, 240, 1, 160,
              120, 1, 2, 1, 0);
   EXPECT_GEO(FMT_P010, D3D12_VIDEO_DEC_HIST_COMPONENT_U, 320, 256, 1, 160,
              128, 2, 4, 0, 8);
   EXPECT_GEO(FMT_P010, D3D12_VIDEO_DEC_HIST_COMPONENT_V, 320, 256, 1, 160,
              128, 2, 4, 2, 8);
}

/* ---- 4. 几何的拒绝 ---------------------------------------------------------- */

static void
case_geometry_reject(void)
{
   struct d3d12_video_dec_hist_geometry g;

   /* NV12 与 P010 都没有 A（分量号 3，4 是枚举表外的取值），格式不是这两种，
    * 宽高为 0，色度样本数为 0：都回 0，出参全 0。 */
   g.plane = 99u;
   g.samples_per_row = 99u;
   CHECK(d3d12_video_dec_hist_geometry(FMT_NV12,
                                       D3D12_VIDEO_DEC_HIST_COMPONENT_A, 320,
                                       240, &g) == 0);
   CHECK(g.plane == 0u && g.samples_per_row == 0u && g.rows == 0u &&
         g.sample_bytes == 0u && g.sample_stride == 0u &&
         g.plane_offset == 0u && g.shift == 0u);

   g.plane = 99u;
   CHECK(d3d12_video_dec_hist_geometry(FMT_P010, 4u, 320, 240, &g) == 0);
   CHECK(g.plane == 0u && g.samples_per_row == 0u);

   g.plane = 99u;
   CHECK(d3d12_video_dec_hist_geometry(FMT_R8G8B8A8_UNORM,
                                       D3D12_VIDEO_DEC_HIST_COMPONENT_Y, 320,
                                       240, &g) == 0);
   CHECK(g.plane == 0u && g.samples_per_row == 0u);

   g.plane = 99u;
   CHECK(d3d12_video_dec_hist_geometry(FMT_NV12,
                                       D3D12_VIDEO_DEC_HIST_COMPONENT_Y, 0,
                                       240, &g) == 0);
   CHECK(g.plane == 0u && g.samples_per_row == 0u);

   /* 宽或高为 1 时色度平面没有完整的一对样本：样本数为 0，回 0。 */
   g.plane = 99u;
   CHECK(d3d12_video_dec_hist_geometry(FMT_NV12,
                                       D3D12_VIDEO_DEC_HIST_COMPONENT_U, 1,
                                       8, &g) == 0);
   CHECK(g.plane == 0u && g.samples_per_row == 0u);
}

/* ---- 5. 转换的输出格式 ------------------------------------------------------ */

static void
case_conv_format(void)
{
   CHECK(d3d12_video_dec_conv_format_ok(FMT_NV12) == 1);
   CHECK(d3d12_video_dec_conv_format_ok(FMT_P010) == 1);
   CHECK(d3d12_video_dec_conv_format_ok(FMT_R8G8B8A8_UNORM) == 0);
   CHECK(d3d12_video_dec_conv_format_ok(FMT_YUY2) == 0);
   CHECK(d3d12_video_dec_conv_format_ok(0u) == 0);
}

/* ---- 6. 转换的输出核对 ------------------------------------------------------ */

static void
case_conv_check(void)
{
   const char *why = "not-called";

   /* 通过的组合：1920×1080 解码缩到 960×540，两侧颜色空间与格式对通过。 */
   CHECK(d3d12_video_dec_conv_check(FMT_NV12, FMT_NV12, NULL, 1920, 1080,
                                    960, 540, &why) == 1);
   CHECK(why == NULL);

   /* 输出宽 961（奇数）与输出宽为 0：output-size。 */
   why = NULL;
   CHECK(d3d12_video_dec_conv_check(FMT_NV12, FMT_NV12, NULL, 1920, 1080,
                                    961, 540, &why) == 0);
   CHECK(why != NULL && strcmp(why, D3D12_VIDEO_DEC_POST_WHY_OUTPUT_SIZE) == 0);
   why = NULL;
   CHECK(d3d12_video_dec_conv_check(FMT_P010, FMT_P010, NULL, 1920, 1080,
                                    0, 540, &why) == 0);
   CHECK(why != NULL && strcmp(why, D3D12_VIDEO_DEC_POST_WHY_OUTPUT_SIZE) == 0);

   /* 3840×2160 对 1920×1080 的解码是放大：upscale（本驱动只报缩小）。 */
   why = NULL;
   CHECK(d3d12_video_dec_conv_check(FMT_NV12, FMT_NV12, NULL, 1920, 1080,
                                    3840, 2160, &why) == 0);
   CHECK(why != NULL && strcmp(why, D3D12_VIDEO_DEC_POST_WHY_UPSCALE) == 0);
   why = NULL;
   CHECK(d3d12_video_dec_conv_check(FMT_NV12, FMT_NV12, NULL, 1920, 1080,
                                    1920, 1082, &why) == 0);
   CHECK(why != NULL && strcmp(why, D3D12_VIDEO_DEC_POST_WHY_UPSCALE) == 0);

   /* 输出 R8G8B8A8（28）：output-format。 */
   why = NULL;
   CHECK(d3d12_video_dec_conv_check(FMT_NV12, FMT_R8G8B8A8_UNORM, NULL, 1920,
                                    1080, 960, 540, &why) == 0);
   CHECK(why != NULL &&
         strcmp(why, D3D12_VIDEO_DEC_POST_WHY_OUTPUT_FORMAT) == 0);

   /* 两侧颜色空间与格式对不通过（共用判定的结论，例如 color-space）：按它拒绝，
    * 短词原样带出。次序上输入与输出的格式先判，输入不合时取 decode-format。 */
   why = NULL;
   CHECK(d3d12_video_dec_conv_check(FMT_NV12, FMT_NV12, "color-space", 1920,
                                    1080, 960, 540, &why) == 0);
   CHECK(why != NULL && strcmp(why, "color-space") == 0);
   why = NULL;
   CHECK(d3d12_video_dec_conv_check(FMT_NV12, FMT_R8G8B8A8_UNORM,
                                    "color-space", 1920, 1080, 960, 540,
                                    &why) == 0);
   CHECK(why != NULL &&
         strcmp(why, D3D12_VIDEO_DEC_POST_WHY_OUTPUT_FORMAT) == 0);

   /* 输出与解码同尺寸通过（不缩放也算一种输出尺寸）。 */
   why = NULL;
   CHECK(d3d12_video_dec_conv_check(FMT_P010, FMT_P010, NULL, 320, 256, 320, 256,
                                    &why) == 1);
   CHECK(why == NULL);

   /* 输入的格式先于输出格式与颜色空间判：YUY2（107）是 MJPEG、JPEG 的 4:2:2
    * 行的输出格式之一，但不是解码原生输出，回 decode-format。 */
   why = NULL;
   CHECK(d3d12_video_dec_conv_check(FMT_YUY2, FMT_NV12, NULL, 1920, 1080, 960,
                                    540, &why) == 0);
   CHECK(why != NULL &&
         strcmp(why, D3D12_VIDEO_DEC_POST_WHY_DECODE_FORMAT) == 0);
   why = NULL;
   CHECK(d3d12_video_dec_conv_check(FMT_YUY2, FMT_R8G8B8A8_UNORM, "color-space",
                                    1920, 1080, 960, 540, &why) == 0);
   CHECK(why != NULL &&
         strcmp(why, D3D12_VIDEO_DEC_POST_WHY_DECODE_FORMAT) == 0);
   why = NULL;
   CHECK(d3d12_video_dec_conv_check(FMT_R8G8B8A8_UNORM, FMT_NV12, NULL, 1920,
                                    1080, 960, 540, &why) == 0);
   CHECK(why != NULL &&
         strcmp(why, D3D12_VIDEO_DEC_POST_WHY_DECODE_FORMAT) == 0);
}

int
main(void)
{
   case_hist_caps();
   case_geometry_luma();
   case_geometry_chroma();
   case_geometry_reject();
   case_conv_format();
   case_conv_check();

   printf("d3d12_video_dec_post_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
