/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoRga3Route_test.cpp -- VideoRga3Route.h 的主机单测。
 *
 * 分组：
 *   1. 颜色空间换成库的 enum rga3_cs：11.1 版全 0（YCbCr、BT.601、有限）、
 *      BT.709 全幅、2.0 版四个（YCBCR_STUDIO_G22_LEFT_P709、
 *      YCBCR_FULL_G22_NONE_P709_X601、RGB_STUDIO_G22_NONE_P709、
 *      RGB_FULL_G22_NONE_P709），以及 BT.2020 有限、11.1 版 RGB 有限；
 *      换不成的：2.0 版的保留值 4 与自定义值、表外值、11.1 版的保留标称范围 3、
 *      表外的矩阵（BT.470BG）与未定的范围。
 *   2. 四项滤镜：亮度、对比度、色调、饱和度各一例，缺省值与未启用不计，不报
 *      的滤镜不计。
 *   3. 传输特性与原色：两侧都是 2.0 版且不同才要 GPU 换算；BT.601 与 BT.709
 *      的原色视为相同。
 *   4. alpha 填充：四种模式的判定结果换成模式、流号与"背景 alpha 为 1"。
 *
 * 输入取 VideoProcessorState.h 的同一组对照函数（MapColorSpace11、
 * MapDxgiColorSpace、MakeColorSpace11、InitStreamState、InitOutputState、
 * ResolveAlphaFill）；2.0 版的保留值与自定义值按 shared/d3dukmdt.h 的枚举各
 * 一处。
 *
 * 构建：src/rockchip/vcore/meson.build 的 d3d10umd_video_rga3_route（只 x64
 * host）。
 * 文档：VID-D11V-RGA
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "VideoProcessorState.h"
#include "VideoRga3Route.h"

using namespace d3d10umd_vidvp;

static int g_pass;
static int g_fail;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (cond) {                                                              \
         g_pass++;                                                             \
      } else {                                                                 \
         printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                \
         g_fail++;                                                             \
      }                                                                        \
   } while (0)

/* ---- 1. 颜色空间 ---- */

/* 换不成的色彩空间经分流判定时是 cs：用一份最小的中立描述直接看原因。 */
static uint32_t
route_out_cs(uint32_t dxgi_color_space)
{
   struct vcore_rga3_route_in in;
   struct vcore_rga3_route_out out;

   memset(&in, 0, sizeof(in));
   in.allowed = 1u;
   in.node = 1u;
   in.layer_count = 1u;
   in.layer[0].dxgi_format = 103u; /* NV12 */
   in.layer[0].surf.valid = 1u;
   in.layer[0].surf.linear = 1u;
   in.layer[0].surf.y_addr = 0x10000000u;
   in.layer[0].surf.c_addr = 0x101FE000u;
   in.layer[0].surf.pitch = 1920u;
   in.layer[0].surf.width = 1920u;
   in.layer[0].surf.height = 1080u;
   in.layer[0].src[2] = 1920;
   in.layer[0].src[3] = 1080;
   in.layer[0].dst[2] = 1280;
   in.layer[0].dst[3] = 720;
   in.layer[0].progressive = 1u;
   in.layer[0].cs = RGA3_CS_709_LIMITED;
   in.layer[0].plane_alpha = 1.0f;
   in.out_dxgi_format = 87u; /* BGRA */
   in.out_has_alpha = 1u;
   in.out_cs = VcoreRga3CsOf(MapDxgiColorSpace(dxgi_color_space));
   in.out_surf.valid = 1u;
   in.out_surf.linear = 1u;
   in.out_surf.y_addr = 0x20000000u;
   in.out_surf.pitch = 5120u;
   in.out_surf.width = 1280u;
   in.out_surf.height = 720u;
   in.target[0] = 0;
   in.target[1] = 0;
   in.target[2] = 1280;
   in.target[3] = 720;
   in.alpha_fill = VCORE_RGA3_ROUTE_ALPHA_OPAQUE;
   in.background_alpha_one = 1u;

   memset(&out, 0, sizeof(out));
   vcore_rga3_route(&in, &out);
   return out.reason;
}

static void
test_color_space(void)
{
   /* DXGI_FORMAT 的原值 [SDK: shared/dxgiformat.h]。 */
   const uint32_t nv12 = 103u;
   const uint32_t bgra = 87u;

   /* 11.1 版全 0：YCbCr 取 BT.601、有限范围。 */
   ColorSpace11 zero = DefaultColorSpace11();
   CHECK(VcoreRga3CsOf(MapColorSpace11(zero, nv12)) == RGA3_CS_601_LIMITED);
   /* 同一份 11.1 版全 0 用在 RGB 格式上：全范围。 */
   CHECK(VcoreRga3CsOf(MapColorSpace11(zero, bgra)) == RGA3_CS_RGB_FULL);

   /* BT.709 全幅：YCbCr_Matrix = 1、标称范围 2。 */
   ColorSpace11 bt709_full = MakeColorSpace11(0u, 0u, 1u, 0u, 2u);
   CHECK(VcoreRga3CsOf(MapColorSpace11(bt709_full, nv12)) ==
         RGA3_CS_709_FULL);

   /* BT.709 有限：矩阵 1、标称范围 1。 */
   ColorSpace11 bt709_limited = MakeColorSpace11(0u, 0u, 1u, 0u, 1u);
   CHECK(VcoreRga3CsOf(MapColorSpace11(bt709_limited, nv12)) ==
         RGA3_CS_709_LIMITED);

   /* 11.1 版 RGB 有限范围：RGB_Range = 1。 */
   ColorSpace11 rgb_limited = MakeColorSpace11(0u, 1u, 0u, 0u, 0u);
   CHECK(VcoreRga3CsOf(MapColorSpace11(rgb_limited, bgra)) ==
         RGA3_CS_RGB_LIMITED);

   /* 11.1 版的保留标称范围 3：颜色空间无效，换不成。 */
   ColorSpace11 nominal_reserved = MakeColorSpace11(0u, 0u, 0u, 0u, 3u);
   CHECK(VcoreRga3CsOf(MapColorSpace11(nominal_reserved, nv12)) ==
         VCORE_RGA3_CS_NONE);

   /* 2.0 版的四个取值。 */
   CHECK(VcoreRga3CsOf(MapDxgiColorSpace(kDxgiColorSpaceYcbcrStudioG22LeftP709)) ==
         RGA3_CS_709_LIMITED);
   CHECK(VcoreRga3CsOf(MapDxgiColorSpace(kDxgiColorSpaceYcbcrFullG22NoneP709X601)) ==
         RGA3_CS_601_FULL);
   CHECK(VcoreRga3CsOf(MapDxgiColorSpace(kDxgiColorSpaceRgbStudioG22NoneP709)) ==
         RGA3_CS_RGB_LIMITED);
   CHECK(VcoreRga3CsOf(MapDxgiColorSpace(kDxgiColorSpaceRgbFullG22NoneP709)) ==
         RGA3_CS_RGB_FULL);
   CHECK(VcoreRga3CsOf(MapDxgiColorSpace(kDxgiColorSpaceYcbcrStudioG22LeftP2020)) ==
         RGA3_CS_2020_LIMITED);
   CHECK(VcoreRga3CsOf(MapDxgiColorSpace(kDxgiColorSpaceYcbcrFullG22LeftP601)) ==
         RGA3_CS_601_FULL);

   /* 2.0 版的保留值 4 与自定义值：颜色空间无效，换不成。 */
   CHECK(VcoreRga3CsOf(MapDxgiColorSpace(kDxgiColorSpaceReserved)) ==
         VCORE_RGA3_CS_NONE);
   CHECK(VcoreRga3CsOf(MapDxgiColorSpace(kDxgiColorSpaceCustom)) ==
         VCORE_RGA3_CS_NONE);
   CHECK(VcoreRga3CsOf(MapDxgiColorSpace(99u)) == VCORE_RGA3_CS_NONE);

   /* 保留值与自定义值换不成，经分流判定是 cs。 */
   CHECK(route_out_cs(kDxgiColorSpaceReserved) == VCORE_RGA3_ROUTE_CS);
   CHECK(route_out_cs(kDxgiColorSpaceCustom) == VCORE_RGA3_ROUTE_CS);

   /* 表外的矩阵与未定的范围：手工构造一份对照结果。 */
   VlColorSpace manual;
   memset(&manual, 0, sizeof(manual));
   manual.valid = true;
   manual.matrix = kVlMatrixBt470bg;
   manual.range = kVlRangeReduced;
   CHECK(VcoreRga3CsOf(manual) == VCORE_RGA3_CS_NONE);
   manual.matrix = kVlMatrixBt709;
   manual.range = kVlRangeNone;
   CHECK(VcoreRga3CsOf(manual) == VCORE_RGA3_CS_NONE);
   manual.matrix = kVlMatrixRgb;
   manual.range = kVlRangeNone;
   CHECK(VcoreRga3CsOf(manual) == VCORE_RGA3_CS_NONE);
   manual.valid = false;
   manual.matrix = kVlMatrixRgb;
   manual.range = kVlRangeFull;
   CHECK(VcoreRga3CsOf(manual) == VCORE_RGA3_CS_NONE);
}

/* ---- 2. 滤镜 ---- */

static void
test_filters(void)
{
   StreamState s;

   InitStreamState(&s);
   CHECK(VcoreRga3FilterFlags(s) == 0u);

   /* 亮度启用、取值不是缺省 0。 */
   s.filters[kFilterIndexBrightness].enable = true;
   s.filters[kFilterIndexBrightness].level = 10;
   CHECK(VcoreRga3FilterFlags(s) == VCORE_RGA3_ROUTE_FILTER_BRIGHTNESS);

   /* 对比度启用但取缺省 100：不算。 */
   s.filters[kFilterIndexContrast].enable = true;
   s.filters[kFilterIndexContrast].level = 100;
   CHECK(VcoreRga3FilterFlags(s) == VCORE_RGA3_ROUTE_FILTER_BRIGHTNESS);

   /* 对比度取值不是缺省：算。 */
   s.filters[kFilterIndexContrast].level = 120;
   CHECK(VcoreRga3FilterFlags(s) ==
         (VCORE_RGA3_ROUTE_FILTER_BRIGHTNESS | VCORE_RGA3_ROUTE_FILTER_CONTRAST));

   /* 色调与饱和度。 */
   s.filters[kFilterIndexHue].enable = true;
   s.filters[kFilterIndexHue].level = 30;
   s.filters[kFilterIndexSaturation].enable = true;
   s.filters[kFilterIndexSaturation].level = 150;
   CHECK(VcoreRga3FilterFlags(s) ==
         (VCORE_RGA3_ROUTE_FILTER_BRIGHTNESS | VCORE_RGA3_ROUTE_FILTER_CONTRAST |
          VCORE_RGA3_ROUTE_FILTER_HUE | VCORE_RGA3_ROUTE_FILTER_SATURATION));

   /* 未启用的滤镜带非缺省取值：不算。 */
   StreamState off;
   InitStreamState(&off);
   off.filters[kFilterIndexBrightness].level = 10;
   CHECK(VcoreRga3FilterFlags(off) == 0u);

   /* 不报的四项滤镜启用且带取值：不算。 */
   StreamState unsupported;
   InitStreamState(&unsupported);
   unsupported.filters[kFilterIndexNoiseReduction].enable = true;
   unsupported.filters[kFilterIndexNoiseReduction].level = 5;
   CHECK(VcoreRga3FilterFlags(unsupported) == 0u);
}

/* ---- 3. 传输特性与原色 ---- */

static void
test_tone(void)
{
   VlColorSpace in = MapDxgiColorSpace(kDxgiColorSpaceYcbcrStudioG22LeftP709);
   VlColorSpace out = MapDxgiColorSpace(kDxgiColorSpaceRgbFullG10NoneP709);

   CHECK(VcoreRga3TransferDiffers(in, out) == 1u);
   CHECK(VcoreRga3PrimariesDiffer(in, out) == 0u);

   out = MapDxgiColorSpace(kDxgiColorSpaceYcbcrStudioG22LeftP709);
   CHECK(VcoreRga3TransferDiffers(in, out) == 0u);
   CHECK(VcoreRga3PrimariesDiffer(in, out) == 0u);

   /* BT.601（SMPTE170M）与 BT.709 的原色视为相同。 */
   VlColorSpace p601 = MapDxgiColorSpace(kDxgiColorSpaceYcbcrStudioG22LeftP601);
   VlColorSpace p709 = MapDxgiColorSpace(kDxgiColorSpaceYcbcrStudioG22LeftP709);
   CHECK(VcoreRga3PrimariesDiffer(p601, p709) == 0u);

   /* BT.2020 与 BT.709 的原色不同。 */
   VlColorSpace p2020 = MapDxgiColorSpace(kDxgiColorSpaceYcbcrStudioG22LeftP2020);
   CHECK(VcoreRga3PrimariesDiffer(p2020, p709) == 1u);

   /* 一侧是 11.1 版（tone 为假）：不做原色与传输特性的换算。 */
   VlColorSpace legacy = MapColorSpace11(DefaultColorSpace11(), 103u);
   CHECK(VcoreRga3TransferDiffers(legacy, out) == 0u);
   CHECK(VcoreRga3PrimariesDiffer(legacy, p2020) == 0u);
}

/* ---- 4. alpha 填充 ---- */

static void
test_alpha(void)
{
   StreamState streams[kMaxStreams];
   OutputState output;
   AlphaPlan plan;
   uint32_t fill, stream, bg_one;

   InitOutputState(&output);
   for (uint32_t i = 0; i < kMaxStreams; i++)
      InitStreamState(&streams[i]);

   /* 缺省 OPAQUE。 */
   plan = ResolveAlphaFill(output, streams);
   VcoreRga3AlphaOf(plan, &fill, &stream, &bg_one);
   CHECK(fill == VCORE_RGA3_ROUTE_ALPHA_OPAQUE);
   CHECK(stream == 0u);
   CHECK(bg_one == 1u);

   /* BACKGROUND 取背景 alpha 0.5：不是不透明。 */
   output.alpha_fill_mode = kAlphaFillBackground;
   output.background_valid = true;
   output.background_color.a = 0.5f;
   plan = ResolveAlphaFill(output, streams);
   VcoreRga3AlphaOf(plan, &fill, &stream, &bg_one);
   CHECK(fill == VCORE_RGA3_ROUTE_ALPHA_BACKGROUND);
   CHECK(bg_one == 0u);

   /* BACKGROUND 取背景 alpha 1：可以不透明。 */
   output.background_color.a = 1.0f;
   plan = ResolveAlphaFill(output, streams);
   VcoreRga3AlphaOf(plan, &fill, &stream, &bg_one);
   CHECK(fill == VCORE_RGA3_ROUTE_ALPHA_BACKGROUND);
   CHECK(bg_one == 1u);

   /* DESTINATION：不写 alpha。 */
   output.alpha_fill_mode = kAlphaFillDestination;
   plan = ResolveAlphaFill(output, streams);
   VcoreRga3AlphaOf(plan, &fill, &stream, &bg_one);
   CHECK(fill == VCORE_RGA3_ROUTE_ALPHA_DESTINATION);
   CHECK(bg_one == 1u);

   /* SOURCE_STREAM：流号原样带出。 */
   output.alpha_fill_mode = kAlphaFillSourceStream;
   output.alpha_fill_stream = 1;
   plan = ResolveAlphaFill(output, streams);
   VcoreRga3AlphaOf(plan, &fill, &stream, &bg_one);
   CHECK(fill == VCORE_RGA3_ROUTE_ALPHA_SOURCE_STREAM);
   CHECK(stream == 1u);
   CHECK(bg_one == 1u);
}

int
main(void)
{
   test_color_space();
   test_filters();
   test_tone();
   test_alpha();

   if (g_fail) {
      printf("VideoRga3Route: %d check(s) failed\n", g_fail);
      return 1;
   }
   printf("VideoRga3Route: all passed\n");
   return 0;
}
