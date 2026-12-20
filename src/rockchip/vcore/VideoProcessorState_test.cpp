/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoProcessorState_test.cpp --
 *    D3D11 视频处理器纯逻辑的逐值单测。
 *    覆盖格式表、枚举器能力、滤镜范围、状态缺省值、11.1 版颜色空间与
 *    2.0 的 DXGI 色彩空间到 vl 颜色矩阵与范围的对照、源/目标/输出矩形、
 *    旋转与镜像的组合、alpha 填充模式与平面 alpha，以及 IEP2 的两项速率转换、
 *    去隔行判定与退回 bob 的原因。
 *    只包含本目录的头与标准头，不链驱动或 vl。
 * 文档：VID-D11V-VP
 */
#include <stdio.h>
#include <string.h>
#include <limits>
#include <math.h>

#include "VideoProcessorState.h"

using namespace d3d10umd_vidvp;

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(expr) do { \
   if (expr) { g_pass++; } else { \
      g_fail++; \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
   } \
} while (0)

/* ------------------------------------------------------------------ */
/* 格式表 */
/* ------------------------------------------------------------------ */

static void test_format_table()
{
   /* 9 种输入格式都在表里，名称与亚采样属性逐项核对。 */
   struct Expected {
      uint32_t    dxgi;
      const char *name;
      uint32_t    support;
      bool        is_yuv;
      bool        packed;
      const char *byte_order;
      uint32_t    range_class;
   };
   static const Expected expected[] = {
      { DxgiNv12, "NV12", kFormatInput | kFormatOutput,
        true, false, "", kRangeClassYuvStudio },
      { DxgiP010, "P010", kFormatInput,
        true, false, "", kRangeClassYuvStudio },
      { DxgiYuy2, "YUY2", kFormatInput,
        true, true, "YUYV", kRangeClassYuvStudio },
      { DxgiAyuv, "AYUV", kFormatInput,
        true, true, "VUYA", kRangeClassYuvStudio },
      { DxgiB8G8R8A8Unorm, "B8G8R8A8_UNORM", kFormatInput | kFormatOutput,
        false, true, "BGRA", kRangeClassRgbFull },
      { DxgiB8G8R8X8Unorm, "B8G8R8X8_UNORM", kFormatInput | kFormatOutput,
        false, true, "BGRX", kRangeClassRgbFull },
      { DxgiR8G8B8A8Unorm, "R8G8B8A8_UNORM", kFormatInput | kFormatOutput,
        false, true, "RGBA", kRangeClassRgbFull },
      { DxgiR10G10B10A2Unorm, "R10G10B10A2_UNORM", kFormatInput | kFormatOutput,
        false, true, "RGBA", kRangeClassRgbFull },
      { DxgiR16G16B16A16Float, "R16G16B16A16_FLOAT", kFormatInput | kFormatOutput,
        false, true, "RGBA", kRangeClassFromColorSpace },
   };
   for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
      const FormatInfo *info = FindFormat(expected[i].dxgi);
      CHECK(info != nullptr);
      if (!info)
         continue;
      CHECK(info->dxgi == expected[i].dxgi);
      CHECK(strcmp(info->name, expected[i].name) == 0);
      CHECK(info->support == expected[i].support);
      CHECK(info->is_yuv == expected[i].is_yuv);
      CHECK(info->packed == expected[i].packed);
      CHECK(strcmp(info->byte_order, expected[i].byte_order) == 0);
      CHECK(info->range_class == expected[i].range_class);
      CHECK(FormatSupportBits(expected[i].dxgi) == expected[i].support);
      CHECK(FormatIsYuv(expected[i].dxgi) == expected[i].is_yuv);
      CHECK(FormatRangeClass(expected[i].dxgi) == expected[i].range_class);
   }

   /* 输出 6 种：NV12 与五种 RGB。 */
   CHECK(FormatSupportBits(DxgiNv12) & kFormatOutput);
   CHECK(FormatSupportBits(DxgiB8G8R8A8Unorm) & kFormatOutput);
   CHECK(FormatSupportBits(DxgiB8G8R8X8Unorm) & kFormatOutput);
   CHECK(FormatSupportBits(DxgiR8G8B8A8Unorm) & kFormatOutput);
   CHECK(FormatSupportBits(DxgiR10G10B10A2Unorm) & kFormatOutput);
   CHECK(FormatSupportBits(DxgiR16G16B16A16Float) & kFormatOutput);
   /* P010、YUY2、AYUV 只作输入。 */
   CHECK(!(FormatSupportBits(DxgiP010) & kFormatOutput));
   CHECK(!(FormatSupportBits(DxgiYuy2) & kFormatOutput));
   CHECK(!(FormatSupportBits(DxgiAyuv) & kFormatOutput));

   /* AYUV 的内存顺序按 DXGI 是 V、U、Y、A；按 R8G8B8A8_UNORM 视图读即
    * V 在 R、U 在 G、Y 在 B、A 在 A。 */
   const FormatInfo *ayuv = FindFormat(DxgiAyuv);
   CHECK(ayuv != nullptr);
   if (ayuv) {
      CHECK(ayuv->byte_order[0] == 'V');
      CHECK(ayuv->byte_order[1] == 'U');
      CHECK(ayuv->byte_order[2] == 'Y');
      CHECK(ayuv->byte_order[3] == 'A');
   }

   /* 按字节取值：一个 AYUV 像素从低地址到高地址是 V、U、Y、A。目标架构
    * 都是小端，字的低字节在低地址，视图像素依次读 V、U、Y、A。 */
   const uint32_t pixel = 0xAA443221u; /* A=0xAA、Y=0x44、U=0x32、V=0x21 */
   const uint8_t *bytes = (const uint8_t *)&pixel;
   CHECK(bytes[0] == 0x21u); /* V，进 R8 */
   CHECK(bytes[1] == 0x32u); /* U，进 G8 */
   CHECK(bytes[2] == 0x44u); /* Y，进 B8 */
   CHECK(bytes[3] == 0xAAu); /* A，进 A8 */

   /* 浮点格式的缺省范围不由格式固定成全范围。 */
   CHECK(FormatRangeClass(DxgiR16G16B16A16Float) == kRangeClassFromColorSpace);
   CHECK(FormatRangeClass(DxgiR16G16B16A16Float) != kRangeClassRgbFull);

   /* 表外格式。 */
   CHECK(FindFormat(0) == nullptr);
   CHECK(FindFormat(28 + 1) == nullptr);
   CHECK(FormatSupportBits(0) == 0);
   CHECK(FormatIsYuv(0) == false);
   CHECK(FormatRangeClass(0) == kRangeClassFromColorSpace);
}

/* ------------------------------------------------------------------ */
/* 能力 */
/* ------------------------------------------------------------------ */

static void test_caps()
{
   Caps caps = GetCaps();
   /* YCbCr 矩阵转换、RGB 范围转换、标称范围；不报线性空间与 xvYCC。 */
   CHECK(caps.device_caps ==
         (kDeviceCapsRgbRange | kDeviceCapsYcbcrMatrix | kDeviceCapsNominalRange));
   CHECK(caps.device_caps == 0x1C);
   CHECK((caps.device_caps & kDeviceCapsLinearSpace) == 0);
   CHECK((caps.device_caps & kDeviceCapsXvYcc) == 0);
   /* alpha 填充、旋转、流 alpha、镜像。 */
   CHECK(caps.feature_caps ==
         (kFeatureCapsAlphaFill | kFeatureCapsRotation |
          kFeatureCapsAlphaStream | kFeatureCapsMirror));
   CHECK(caps.feature_caps == 0x2C1);
   CHECK((caps.feature_caps & kFeatureCapsConstriction) == 0);
   CHECK((caps.feature_caps & kFeatureCapsLumaKey) == 0);
   CHECK((caps.feature_caps & kFeatureCapsAlphaPalette) == 0);
   CHECK((caps.feature_caps & kFeatureCapsStereo) == 0);
   CHECK((caps.feature_caps & kFeatureCapsPixelAspect) == 0);
   CHECK((caps.feature_caps & kFeatureCapsShaderUsage) == 0);
   CHECK((caps.feature_caps & kFeatureCapsHdr10) == 0);
   /* 四个滤镜。 */
   CHECK(caps.filter_caps ==
         (kFilterBrightness | kFilterContrast | kFilterHue | kFilterSaturation));
   CHECK(caps.filter_caps == 0xF);
   CHECK(caps.input_format_caps == 0);
   CHECK(caps.auto_stream_caps == 0);
   CHECK(caps.stereo_caps == 0);
   CHECK(caps.rate_conversion_caps_count == 1);
   CHECK(caps.max_input_streams == 8);
   CHECK(caps.max_stream_states == 8);

   RateConversionCaps rate = GetRateConversionCaps();
   CHECK(rate.past_frames == 0);
   CHECK(rate.future_frames == 0);
   CHECK(rate.conversion_caps == kConversionBob);
   CHECK(rate.conversion_caps == 0x2);
   CHECK(rate.itelecine_caps == 0);
   CHECK(rate.custom_rate_count == 0);
}

/* ------------------------------------------------------------------ */
/* 滤镜范围 */
/* ------------------------------------------------------------------ */

static void test_filter_ranges()
{
   FilterRange brightness = GetFilterRange(kFilterIndexBrightness);
   CHECK(brightness.supported);
   CHECK(brightness.minimum == -100);
   CHECK(brightness.maximum == 100);
   CHECK(brightness.def == 0);
   CHECK(brightness.multiplier == 0.01f);

   FilterRange contrast = GetFilterRange(kFilterIndexContrast);
   CHECK(contrast.supported);
   CHECK(contrast.minimum == 0);
   CHECK(contrast.maximum == 200);
   CHECK(contrast.def == 100);
   CHECK(contrast.multiplier == 0.01f);

   FilterRange hue = GetFilterRange(kFilterIndexHue);
   CHECK(hue.supported);
   CHECK(hue.minimum == -180);
   CHECK(hue.maximum == 180);
   CHECK(hue.def == 0);
   CHECK(hue.multiplier == 1.0f);

   FilterRange saturation = GetFilterRange(kFilterIndexSaturation);
   CHECK(saturation.supported);
   CHECK(saturation.minimum == 0);
   CHECK(saturation.maximum == 200);
   CHECK(saturation.def == 100);
   CHECK(saturation.multiplier == 0.01f);

   /* 未报的四个滤镜。 */
   for (uint32_t f = kFilterIndexNoiseReduction; f <= kFilterIndexStereoAdjustment; f++) {
      FilterRange r = GetFilterRange(f);
      CHECK(!r.supported);
      CHECK(r.minimum == 0);
      CHECK(r.maximum == 0);
      CHECK(r.def == 0);
      CHECK(r.multiplier == 0.0f);
   }

   /* 两端、缺省与越界值。 */
   CHECK(CheckFilterLevel(kFilterIndexBrightness, -100) == kFilterCheckOk);
   CHECK(CheckFilterLevel(kFilterIndexBrightness, 100) == kFilterCheckOk);
   CHECK(CheckFilterLevel(kFilterIndexBrightness, 0) == kFilterCheckOk);
   CHECK(CheckFilterLevel(kFilterIndexBrightness, -101) == kFilterCheckBelow);
   CHECK(CheckFilterLevel(kFilterIndexBrightness, 101) == kFilterCheckAbove);

   CHECK(CheckFilterLevel(kFilterIndexContrast, 0) == kFilterCheckOk);
   CHECK(CheckFilterLevel(kFilterIndexContrast, 200) == kFilterCheckOk);
   CHECK(CheckFilterLevel(kFilterIndexContrast, 100) == kFilterCheckOk);
   CHECK(CheckFilterLevel(kFilterIndexContrast, -1) == kFilterCheckBelow);
   CHECK(CheckFilterLevel(kFilterIndexContrast, 201) == kFilterCheckAbove);

   CHECK(CheckFilterLevel(kFilterIndexHue, -180) == kFilterCheckOk);
   CHECK(CheckFilterLevel(kFilterIndexHue, 180) == kFilterCheckOk);
   CHECK(CheckFilterLevel(kFilterIndexHue, 0) == kFilterCheckOk);
   CHECK(CheckFilterLevel(kFilterIndexHue, -181) == kFilterCheckBelow);
   CHECK(CheckFilterLevel(kFilterIndexHue, 181) == kFilterCheckAbove);

   CHECK(CheckFilterLevel(kFilterIndexSaturation, 0) == kFilterCheckOk);
   CHECK(CheckFilterLevel(kFilterIndexSaturation, 200) == kFilterCheckOk);
   CHECK(CheckFilterLevel(kFilterIndexSaturation, 100) == kFilterCheckOk);
   CHECK(CheckFilterLevel(kFilterIndexSaturation, -1) == kFilterCheckBelow);
   CHECK(CheckFilterLevel(kFilterIndexSaturation, 201) == kFilterCheckAbove);

   CHECK(CheckFilterLevel(kFilterIndexNoiseReduction, 0) == kFilterCheckUnsupported);
   CHECK(CheckFilterLevel(kFilterIndexCount, 0) == kFilterCheckBadIndex);
   CHECK(CheckFilterLevel(8 + 1, 0) == kFilterCheckBadIndex);

   CHECK(fabsf(FilterMultiplier(kFilterIndexBrightness, 50) - 0.5f) < 1e-6f);
   CHECK(fabsf(FilterMultiplier(kFilterIndexContrast, 100) - 1.0f) < 1e-6f);
   CHECK(fabsf(FilterMultiplier(kFilterIndexHue, -180) - (-180.0f)) < 1e-6f);
   CHECK(fabsf(FilterMultiplier(kFilterIndexSaturation, 200) - 2.0f) < 1e-6f);
}

/* ------------------------------------------------------------------ */
/* 11.1 版颜色空间 */
/* ------------------------------------------------------------------ */

static void test_color_space11()
{
   /* 全 0 是实际传入的缺省结构。 */
   ColorSpace11 zero;
   memset(&zero, 0, sizeof(zero));
   CHECK(zero.bits == 0);
   CHECK(DefaultColorSpace11().bits == 0);
   CHECK((zero.bits & kColorSpace11Usage) == 0);
   CHECK((zero.bits & kColorSpace11RgbRange) == 0);
   CHECK((zero.bits & kColorSpace11YcbcrMatrix) == 0);
   CHECK((zero.bits & kColorSpace11XvYcc) == 0);
   CHECK(((zero.bits & kColorSpace11NominalMask) >> kColorSpace11NominalShift) == 0);

   /* 位布局。 */
   CHECK(MakeColorSpace11(1, 0, 0, 0, 0).bits == 0x1);
   CHECK(MakeColorSpace11(0, 1, 0, 0, 0).bits == 0x2);
   CHECK(MakeColorSpace11(0, 0, 1, 0, 0).bits == 0x4);
   CHECK(MakeColorSpace11(0, 0, 0, 1, 0).bits == 0x8);
   CHECK(MakeColorSpace11(0, 0, 0, 0, 1).bits == 0x10);
   CHECK(MakeColorSpace11(0, 0, 0, 0, 2).bits == 0x20);
   CHECK(MakeColorSpace11(0, 0, 0, 0, 3).bits == 0x30);
   CHECK(MakeColorSpace11(1, 1, 1, 1, 3).bits == 0x3F);

   /* 全 0 的 YCbCr：BT.601 矩阵，标称范围未定按 16～235。 */
   VlColorSpace yuv = MapColorSpace11(zero, DxgiNv12);
   CHECK(yuv.valid);
   CHECK(yuv.reason == kColorSpaceOk);
   CHECK(yuv.is_yuv);
   CHECK(yuv.matrix == kVlMatrixSmpte170m);
   CHECK(yuv.range == kVlRangeReduced);
   CHECK(yuv.primaries == kVlPrimariesSmpte170m);
   CHECK(yuv.transfer == kVlTransferGamma22);
   CHECK(yuv.siting == (kVlSitingHorizontalLeft | kVlSitingVerticalCenter));
   CHECK(!yuv.xvycc);

   /* 全 0 的 RGB：全范围、BT.709 原色。 */
   VlColorSpace rgb = MapColorSpace11(zero, DxgiB8G8R8A8Unorm);
   CHECK(rgb.valid);
   CHECK(!rgb.is_yuv);
   CHECK(rgb.matrix == kVlMatrixRgb);
   CHECK(rgb.range == kVlRangeFull);
   CHECK(rgb.primaries == kVlPrimariesBt709);
   CHECK(rgb.transfer == kVlTransferGamma22);
   CHECK(rgb.siting == kVlSitingNone);

   /* YCbCr 矩阵位 1 取 BT.709。 */
   VlColorSpace bt709 = MapColorSpace11(MakeColorSpace11(0, 0, 1, 0, 0), DxgiNv12);
   CHECK(bt709.valid);
   CHECK(bt709.matrix == kVlMatrixBt709);
   CHECK(bt709.primaries == kVlPrimariesBt709);
   CHECK(bt709.range == kVlRangeReduced);

   /* 标称范围 1 是 16～235，2 是全范围。 */
   VlColorSpace reduced = MapColorSpace11(MakeColorSpace11(0, 0, 0, 0, 1), DxgiNv12);
   CHECK(reduced.valid);
   CHECK(reduced.range == kVlRangeReduced);
   VlColorSpace full = MapColorSpace11(MakeColorSpace11(0, 0, 0, 0, 2), DxgiNv12);
   CHECK(full.valid);
   CHECK(full.range == kVlRangeFull);

   /* 保留值 3 写原因，RGB 格式同样拒绝。 */
   VlColorSpace bad = MapColorSpace11(MakeColorSpace11(0, 0, 0, 0, 3), DxgiNv12);
   CHECK(!bad.valid);
   CHECK(bad.reason == kColorSpaceBadNominal);
   VlColorSpace bad_rgb =
      MapColorSpace11(MakeColorSpace11(0, 0, 0, 0, 3), DxgiR8G8B8A8Unorm);
   CHECK(!bad_rgb.valid);
   CHECK(bad_rgb.reason == kColorSpaceBadNominal);

   /* RGB_Range 只作用于 RGB，不改变 YCbCr 的范围。 */
   VlColorSpace yuv_rgb_bit =
      MapColorSpace11(MakeColorSpace11(0, 1, 0, 0, 2), DxgiNv12);
   CHECK(yuv_rgb_bit.valid);
   CHECK(yuv_rgb_bit.range == kVlRangeFull);
   VlColorSpace rgb_limited =
      MapColorSpace11(MakeColorSpace11(0, 1, 0, 0, 0), DxgiR8G8B8A8Unorm);
   CHECK(rgb_limited.valid);
   CHECK(rgb_limited.range == kVlRangeReduced);

   /* xvYCC 位记下并按常规 YCbCr 处理。 */
   VlColorSpace xvycc = MapColorSpace11(MakeColorSpace11(0, 0, 1, 1, 1), DxgiNv12);
   CHECK(xvycc.valid);
   CHECK(xvycc.xvycc);
   CHECK(xvycc.xvycc_ignored);
   CHECK(xvycc.matrix == kVlMatrixBt709);
   CHECK(xvycc.range == kVlRangeReduced);

   /* 浮点格式不固定全范围：RGB_Range 位仍改变范围。 */
   VlColorSpace fp_full =
      MapColorSpace11(MakeColorSpace11(0, 0, 0, 0, 0), DxgiR16G16B16A16Float);
   CHECK(fp_full.valid);
   CHECK(fp_full.range == kVlRangeFull);
   VlColorSpace fp_limited =
      MapColorSpace11(MakeColorSpace11(0, 1, 0, 0, 0), DxgiR16G16B16A16Float);
   CHECK(fp_limited.valid);
   CHECK(fp_limited.range == kVlRangeReduced);

   /* 表外格式写原因。 */
   VlColorSpace unknown = MapColorSpace11(zero, 0);
   CHECK(!unknown.valid);
   CHECK(unknown.reason == kColorSpaceBadFormat);

   /* 11.1 版的颜色空间不带原色与传输特性：tone 为假，只换算矩阵与范围。 */
   CHECK(!yuv.tone && !rgb.tone);

   /* 一侧的颜色空间经 ResolveColorSpace 取：按最后设置的版本取一版，类型与所在
    * 侧的格式要相符。11.1 版的 Nominal_Range 3 不可用。 */
   CHECK(ResolveColorSpace(0, 0, kColorSpaceVersion11, DxgiNv12).valid);
   CHECK(ResolveColorSpace(0, 0, kColorSpaceVersion11, DxgiB8G8R8A8Unorm).valid);
   CHECK(!ResolveColorSpace(MakeColorSpace11(0, 0, 0, 0, 3).bits, 0,
                            kColorSpaceVersion11, DxgiNv12).valid);
   CHECK(!ResolveColorSpace(MakeColorSpace11(0, 0, 0, 0, 3).bits, 0,
                            kColorSpaceVersion11, DxgiR8G8B8A8Unorm).valid);
}

/* ------------------------------------------------------------------ */
/* 2.0 的 DXGI 色彩空间 */
/* ------------------------------------------------------------------ */

static void test_dxgi_color_space()
{
   /* 真实输入：0、1、2、8、9、12、13、14 与自定义。 */
   VlColorSpace cs0 = MapDxgiColorSpace(kDxgiColorSpaceRgbFullG22NoneP709);
   CHECK(cs0.valid);
   CHECK(!cs0.is_yuv);
   CHECK(cs0.matrix == kVlMatrixRgb);
   CHECK(cs0.range == kVlRangeFull);
   CHECK(cs0.primaries == kVlPrimariesBt709);
   CHECK(cs0.transfer == kVlTransferGamma22);

   VlColorSpace cs1 = MapDxgiColorSpace(kDxgiColorSpaceRgbFullG10NoneP709);
   CHECK(cs1.valid);
   CHECK(cs1.range == kVlRangeFull);
   CHECK(cs1.primaries == kVlPrimariesBt709);
   CHECK(cs1.transfer == kVlTransferLinear);

   VlColorSpace cs2 = MapDxgiColorSpace(kDxgiColorSpaceRgbStudioG22NoneP709);
   CHECK(cs2.valid);
   CHECK(cs2.range == kVlRangeReduced);
   CHECK(cs2.primaries == kVlPrimariesBt709);
   CHECK(cs2.transfer == kVlTransferGamma22);

   /* 值 5 的 siting 是 NONE：图像采样，水平与垂直都居中。名称里的 NONE
    * 指没有色度偏移，不是“不采样”。 */
   CHECK(kDxgiColorSpaceYcbcrFullG22NoneP709X601 == 5);
   VlColorSpace cs5 = MapDxgiColorSpace(kDxgiColorSpaceYcbcrFullG22NoneP709X601);
   CHECK(cs5.valid);
   CHECK(cs5.is_yuv);
   CHECK(cs5.matrix == kVlMatrixSmpte170m);
   CHECK(cs5.range == kVlRangeFull);
   CHECK(cs5.primaries == kVlPrimariesBt709);
   CHECK(cs5.siting == (kVlSitingHorizontalCenter | kVlSitingVerticalCenter));
   CHECK(cs5.siting == 0x22);

   VlColorSpace cs8 = MapDxgiColorSpace(kDxgiColorSpaceYcbcrStudioG22LeftP709);
   CHECK(cs8.valid);
   CHECK(cs8.is_yuv);
   CHECK(cs8.matrix == kVlMatrixBt709);
   CHECK(cs8.range == kVlRangeReduced);
   CHECK(cs8.primaries == kVlPrimariesBt709);
   CHECK(cs8.siting == (kVlSitingHorizontalLeft | kVlSitingVerticalCenter));

   VlColorSpace cs9 = MapDxgiColorSpace(kDxgiColorSpaceYcbcrFullG22LeftP709);
   CHECK(cs9.valid);
   CHECK(cs9.is_yuv);
   CHECK(cs9.matrix == kVlMatrixBt709);
   CHECK(cs9.range == kVlRangeFull);

   VlColorSpace cs12 = MapDxgiColorSpace(kDxgiColorSpaceRgbFullG2084NoneP2020);
   CHECK(cs12.valid);
   CHECK(!cs12.is_yuv);
   CHECK(cs12.matrix == kVlMatrixRgb);
   CHECK(cs12.range == kVlRangeFull);
   CHECK(cs12.primaries == kVlPrimariesBt2020);
   CHECK(cs12.transfer == kVlTransferSmpte2084);

   VlColorSpace cs13 = MapDxgiColorSpace(kDxgiColorSpaceYcbcrStudioG2084LeftP2020);
   CHECK(cs13.valid);
   CHECK(cs13.is_yuv);
   CHECK(cs13.matrix == kVlMatrixBt2020Ncl);
   CHECK(cs13.range == kVlRangeReduced);
   CHECK(cs13.primaries == kVlPrimariesBt2020);
   CHECK(cs13.transfer == kVlTransferSmpte2084);

   VlColorSpace cs14 = MapDxgiColorSpace(kDxgiColorSpaceRgbStudioG2084NoneP2020);
   CHECK(cs14.valid);
   CHECK(!cs14.is_yuv);
   CHECK(cs14.matrix == kVlMatrixRgb);
   CHECK(cs14.range == kVlRangeReduced);
   CHECK(cs14.primaries == kVlPrimariesBt2020);
   CHECK(cs14.transfer == kVlTransferSmpte2084);

   VlColorSpace custom = MapDxgiColorSpace(0xFFFFFFFFu);
   CHECK(!custom.valid);
   CHECK(custom.reason == kColorSpaceCustom);

   /* 保留值与表外值。 */
   VlColorSpace reserved = MapDxgiColorSpace(kDxgiColorSpaceReserved);
   CHECK(!reserved.valid);
   CHECK(reserved.reason == kColorSpaceReserved);
   VlColorSpace unknown = MapDxgiColorSpace(25);
   CHECK(!unknown.valid);
   CHECK(unknown.reason == kColorSpaceUnknown);

   /* 其余取值抽查：601、2020、HLG 与顶左采样。 */
   VlColorSpace cs6 = MapDxgiColorSpace(kDxgiColorSpaceYcbcrStudioG22LeftP601);
   CHECK(cs6.valid);
   CHECK(cs6.matrix == kVlMatrixSmpte170m);
   /* 原色与矩阵取同一个 vl 值：vl 的原色矩阵没有 BT470BG。 */
   CHECK(cs6.primaries == kVlPrimariesSmpte170m);
   CHECK(cs6.range == kVlRangeReduced);
   CHECK(cs6.siting == (kVlSitingHorizontalLeft | kVlSitingVerticalCenter));

   VlColorSpace cs7 = MapDxgiColorSpace(kDxgiColorSpaceYcbcrFullG22LeftP601);
   CHECK(cs7.valid);
   CHECK(cs7.primaries == kVlPrimariesSmpte170m);
   CHECK(cs7.range == kVlRangeFull);

   VlColorSpace cs10 = MapDxgiColorSpace(kDxgiColorSpaceYcbcrStudioG22LeftP2020);
   CHECK(cs10.valid);
   CHECK(cs10.matrix == kVlMatrixBt2020Ncl);
   CHECK(cs10.primaries == kVlPrimariesBt2020);

   VlColorSpace cs15 = MapDxgiColorSpace(kDxgiColorSpaceYcbcrStudioG22TopLeftP2020);
   CHECK(cs15.valid);
   CHECK((cs15.siting & kVlSitingVerticalTop) != 0);
   CHECK((cs15.siting & kVlSitingVerticalCenter) == 0);

   VlColorSpace cs18 = MapDxgiColorSpace(kDxgiColorSpaceYcbcrStudioGhlgTopLeftP2020);
   CHECK(cs18.valid);
   CHECK(cs18.transfer == kVlTransferAribB67);
   CHECK(cs18.range == kVlRangeReduced);

   VlColorSpace cs20 = MapDxgiColorSpace(kDxgiColorSpaceRgbStudioG24NoneP709);
   CHECK(cs20.valid);
   CHECK(cs20.range == kVlRangeReduced);
   /* G24 是 2.4 次幂：取 vl 的 BT709 一档（vl 按 BT.1886 处理，2.4 次幂），
    * 不再按 GAMMA28 近似。 */
   CHECK(cs20.transfer == kVlTransferBt709);
   CHECK(cs20.tone && cs0.tone && cs13.tone);

   /* 2.0 的格式转换核对。 */
   CHECK(CheckConversion(DxgiNv12, kDxgiColorSpaceYcbcrStudioG22LeftP709,
                         DxgiB8G8R8A8Unorm, kDxgiColorSpaceRgbFullG22NoneP709));
   CHECK(CheckConversion(DxgiP010, kDxgiColorSpaceYcbcrStudioG22LeftP709,
                         DxgiR10G10B10A2Unorm, kDxgiColorSpaceRgbFullG2084NoneP2020));
   CHECK(CheckConversion(DxgiAyuv, kDxgiColorSpaceYcbcrFullG22LeftP709,
                         DxgiR8G8B8A8Unorm, kDxgiColorSpaceRgbFullG22NoneP709));
   CHECK(!CheckConversion(DxgiAyuv, kDxgiColorSpaceYcbcrFullG22LeftP709,
                          DxgiAyuv, kDxgiColorSpaceYcbcrFullG22LeftP709));
   CHECK(!CheckConversion(DxgiNv12, kDxgiColorSpaceCustom,
                          DxgiB8G8R8A8Unorm, kDxgiColorSpaceRgbFullG22NoneP709));

   /* 颜色空间的类型要与所在侧的格式相符：NV12 配 RGB 色彩空间、RGB 格式
    * 配 YCbCr 色彩空间都不算支持，原因是 kColorSpaceFormatMismatch。 */
   CHECK(!CheckConversion(DxgiNv12, kDxgiColorSpaceRgbFullG22NoneP709,
                          DxgiB8G8R8A8Unorm, kDxgiColorSpaceRgbFullG22NoneP709));
   CHECK(CheckConversionReason(DxgiNv12, kDxgiColorSpaceRgbFullG22NoneP709,
                               DxgiB8G8R8A8Unorm, kDxgiColorSpaceRgbFullG22NoneP709) ==
         kColorSpaceFormatMismatch);
   CHECK(CheckConversionReason(DxgiNv12, kDxgiColorSpaceYcbcrStudioG22LeftP709,
                               DxgiB8G8R8A8Unorm, kDxgiColorSpaceYcbcrStudioG22LeftP709) ==
         kColorSpaceFormatMismatch);
   /* 方向不符的原因不是类型不符。 */
   CHECK(CheckConversionReason(DxgiAyuv, kDxgiColorSpaceYcbcrFullG22LeftP709,
                               DxgiAyuv, kDxgiColorSpaceYcbcrFullG22LeftP709) ==
         kColorSpaceBadFormat);
   CHECK(CheckConversionReason(DxgiNv12, kDxgiColorSpaceYcbcrStudioG22LeftP709,
                               DxgiB8G8R8A8Unorm,
                               kDxgiColorSpaceRgbFullG22NoneP709) == kColorSpaceOk);

   /* 原色与传输特性：HDR10（PQ、BT.2020）画到 SDR（G22、BT.709）两项都换算，
    * 支持；HLG 要换算传输特性时不支持，两侧同为 HLG、同原色时不换算，支持。 */
   CHECK(CheckConversionReason(DxgiP010, kDxgiColorSpaceYcbcrStudioG2084LeftP2020,
                               DxgiB8G8R8A8Unorm,
                               kDxgiColorSpaceRgbFullG22NoneP709) == kColorSpaceOk);
   CHECK(CheckConversionReason(DxgiP010, kDxgiColorSpaceYcbcrStudioGhlgTopLeftP2020,
                               DxgiB8G8R8A8Unorm,
                               kDxgiColorSpaceRgbFullG22NoneP709) ==
         kColorSpaceTransferUnsupported);
   CHECK(CheckConversionReason(DxgiNv12, kDxgiColorSpaceYcbcrStudioGhlgTopLeftP2020,
                               DxgiNv12,
                               kDxgiColorSpaceYcbcrStudioGhlgTopLeftP2020) ==
         kColorSpaceOk);
   CHECK(ToneConversionNeeded(MapDxgiColorSpace(kDxgiColorSpaceYcbcrStudioG2084LeftP2020),
                              MapDxgiColorSpace(kDxgiColorSpaceRgbFullG22NoneP709)));
   CHECK(!ToneConversionNeeded(MapDxgiColorSpace(kDxgiColorSpaceYcbcrStudioG22LeftP709),
                               MapDxgiColorSpace(kDxgiColorSpaceRgbFullG22NoneP709)));
   /* 一侧是 11.1 版时不换算原色与传输特性。 */
   ColorSpace11 z11;
   z11.bits = 0;
   CHECK(!ToneConversionNeeded(MapColorSpace11(z11, DxgiNv12),
                               MapDxgiColorSpace(kDxgiColorSpaceRgbFullG2084NoneP2020)));

   /* 有效原色：BT.601 与 BT.709 之间不做原色换算（传输特性同为 G22 时不换算，
    * 改前输入 6 要换算）；P709 同样不换算（不变）；BT.2020 的原色仍换算。 */
   CHECK(!ToneConversionNeeded(cs6, cs0));
   CHECK(!ToneConversionNeeded(cs8, cs0));
   CHECK(ToneConversionNeeded(cs10, cs0));
   /* 输入 6、输出 12（G2084 P2020）：传输特性不同要换算；原色矩阵按有效原色
    * BT.709 → BT.2020 取（改前是 SMPTE170M → BT.2020）。 */
   CHECK(ToneConversionNeeded(cs6, cs12));
   const FilterParams none612 = ResolveFilters(NULL);
   const ColorPipeline p612 = BuildColorPipeline(cs6, 8, cs12, 8, none612);
   CHECK(p612.convert);
   CHECK(p612.in_primaries == kVlPrimariesBt709 &&
         p612.out_primaries == kVlPrimariesBt2020);
}

/* ------------------------------------------------------------------ */
/* 状态缺省值 */
/* ------------------------------------------------------------------ */

static void test_state_defaults()
{
   State st;
   InitState(&st);

   const OutputState &o = st.output;
   CHECK(o.target_rect_enable == false);
   CHECK(RectEmpty(o.target_rect));
   CHECK(o.background_valid == false);
   CHECK(o.background_ycbcr == false);
   CHECK(o.background_color.r == 0.0f);
   CHECK(o.background_color.g == 0.0f);
   CHECK(o.background_color.b == 0.0f);
   CHECK(o.background_color.a == 1.0f);
   CHECK(o.color_space == 0);
   CHECK(o.alpha_fill_mode == kAlphaFillOpaque);   /* 实际收到 0 */
   CHECK(o.alpha_fill_mode == 0);
   CHECK(o.alpha_fill_stream == 0);
   CHECK(o.constriction_enable == false);
   CHECK(o.constriction_width == 0);
   CHECK(o.constriction_height == 0);
   CHECK(o.stereo_enable == false);
   CHECK(o.color_space1 == kDxgiColorSpaceRgbFullG22NoneP709);
   CHECK(o.shader_usage == false);
   CHECK(o.hdr_metadata_set == false);
   CHECK(o.extension_set == false);

   Color bg = ResolveBackgroundColor(o);
   CHECK(bg.r == 0.0f && bg.g == 0.0f && bg.b == 0.0f && bg.a == 1.0f);

   for (uint32_t i = 0; i < kMaxStreams; i++) {
      const StreamState &s = st.streams[i];
      CHECK(s.frame_format == kFrameFormatProgressive);
      CHECK(s.frame_format == 0);
      CHECK(s.color_space == 0);
      CHECK(s.output_rate == kOutputRateNormal);
      CHECK(s.repeat_frame == false);
      CHECK(s.custom_rate.numerator == 0);
      CHECK(s.custom_rate.denominator == 0);
      CHECK(s.source_rect_enable == false);
      CHECK(RectEmpty(s.source_rect));
      CHECK(s.dest_rect_enable == false);
      CHECK(RectEmpty(s.dest_rect));
      CHECK(s.alpha_enable == false);
      CHECK(s.alpha == 1.0f);
      CHECK(s.palette_count == 0);
      CHECK(s.pixel_aspect_enable == false);
      CHECK(s.source_aspect.numerator == 1);
      CHECK(s.source_aspect.denominator == 1);
      CHECK(s.dest_aspect.numerator == 1);
      CHECK(s.dest_aspect.denominator == 1);
      CHECK(s.luma_key_enable == false);
      CHECK(s.luma_lower == 0.0f);
      CHECK(s.luma_upper == 1.0f);
      CHECK(s.stereo_enable == false);
      CHECK(s.stereo_format == kStereoFormatMono);
      CHECK(s.stereo_format == 0);
      CHECK(s.stereo_left_view_frame0 == false);
      CHECK(s.stereo_base_view_frame0 == false);
      CHECK(s.stereo_flip_mode == 0);
      CHECK(s.mono_offset == 0);
      CHECK(s.auto_processing == true);
      CHECK(s.filters[kFilterIndexBrightness].enable == false);
      CHECK(s.filters[kFilterIndexBrightness].level == 0);
      CHECK(s.filters[kFilterIndexContrast].enable == false);
      CHECK(s.filters[kFilterIndexContrast].level == 100);
      CHECK(s.filters[kFilterIndexHue].enable == false);
      CHECK(s.filters[kFilterIndexHue].level == 0);
      CHECK(s.filters[kFilterIndexSaturation].enable == false);
      CHECK(s.filters[kFilterIndexSaturation].level == 100);
      CHECK(s.filters[kFilterIndexNoiseReduction].level == 0);
      CHECK(s.rotation_enable == false);
      CHECK(s.rotation == kRotationIdentity);
      CHECK(s.rotation == 0);
      CHECK(s.mirror_enable == false);
      CHECK(s.mirror_horizontal == false);
      CHECK(s.mirror_vertical == false);
      CHECK(s.color_space1 == kDxgiColorSpaceRgbFullG22NoneP709);
      CHECK(s.hdr_metadata_set == false);
   }

   /* 单独初始化一路不改变其他路。 */
   StreamState one;
   InitStreamState(&one);
   CHECK(one.frame_format == kFrameFormatProgressive);
   CHECK(one.alpha == 1.0f);
}

/* ------------------------------------------------------------------ */
/* 源矩形 */
/* ------------------------------------------------------------------ */

static void test_source_rect()
{
   RectResult r = SourceRect(false, ZeroRect(), 1920, 1080);
   CHECK(r.valid);
   CHECK(r.draw);
   CHECK(r.status == kRectOk);
   CHECK(r.rect.left == 0 && r.rect.top == 0);
   CHECK(r.rect.right == 1920 && r.rect.bottom == 1080);

   /* 空矩形。 */
   r = SourceRect(true, MakeRect(100, 100, 100, 100), 1920, 1080);
   CHECK(!r.valid);
   CHECK(!r.draw);
   CHECK(r.status == kRectEmpty);

   /* 反向矩形。 */
   r = SourceRect(true, MakeRect(100, 100, 50, 50), 1920, 1080);
   CHECK(!r.valid);
   CHECK(r.status == kRectInverted);

   /* 越界：宽、高、负坐标。 */
   r = SourceRect(true, MakeRect(0, 0, 1921, 1080), 1920, 1080);
   CHECK(!r.valid);
   CHECK(r.status == kRectOutside);
   r = SourceRect(true, MakeRect(0, 0, 1920, 1081), 1920, 1080);
   CHECK(!r.valid);
   CHECK(r.status == kRectOutside);
   r = SourceRect(true, MakeRect(-1, 0, 100, 100), 1920, 1080);
   CHECK(!r.valid);
   CHECK(r.status == kRectOutside);

   /* 正常。 */
   r = SourceRect(true, MakeRect(16, 16, 176, 144), 1920, 1080);
   CHECK(r.valid);
   CHECK(r.draw);
   CHECK(r.status == kRectOk);
   CHECK(r.rect.left == 16 && r.rect.top == 16);
   CHECK(r.rect.right == 176 && r.rect.bottom == 144);
}

/* ------------------------------------------------------------------ */
/* 目标矩形与输出目标矩形 */
/* ------------------------------------------------------------------ */

static void test_dest_and_target_rect()
{
   /* 未启用时是空矩形，不写输出。 */
   RectResult d = DestRect(false, ZeroRect(), 1920, 1080);
   CHECK(d.valid);
   CHECK(!d.draw);
   CHECK(d.status == kRectEmpty);
   CHECK(RectEmpty(d.rect));

   /* 启用但为空。 */
   d = DestRect(true, MakeRect(10, 10, 10, 20), 1920, 1080);
   CHECK(!d.valid);
   CHECK(d.status == kRectEmpty);

   /* 一部分在输出之外：裁到表面内。 */
   d = DestRect(true, MakeRect(-10, -10, 40, 40), 1920, 1080);
   CHECK(d.valid);
   CHECK(d.draw);
   CHECK(d.status == kRectClipped);
   CHECK(d.rect.left == 0 && d.rect.top == 0);
   CHECK(d.rect.right == 40 && d.rect.bottom == 40);

   /* 整块在外：不绘制。 */
   d = DestRect(true, MakeRect(2000, 0, 2100, 10), 1920, 1080);
   CHECK(d.valid);
   CHECK(!d.draw);
   CHECK(d.status == kRectOutside);

   /* 完全在表面内。 */
   d = DestRect(true, MakeRect(0, 0, 1920, 1080), 1920, 1080);
   CHECK(d.valid);
   CHECK(d.draw);
   CHECK(d.status == kRectOk);

   /* 输出目标矩形：未启用写整幅输出。 */
   RectResult t = TargetRect(false, ZeroRect(), 1920, 1080);
   CHECK(t.valid);
   CHECK(t.draw);
   CHECK(t.status == kRectOk);
   CHECK(t.rect.left == 0 && t.rect.top == 0);
   CHECK(t.rect.right == 1920 && t.rect.bottom == 1080);

   /* 一部分在输出之外。 */
   t = TargetRect(true, MakeRect(1800, 0, 2000, 100), 1920, 1080);
   CHECK(t.valid);
   CHECK(t.draw);
   CHECK(t.status == kRectClipped);
   CHECK(t.rect.left == 1800 && t.rect.right == 1920);
   CHECK(t.rect.top == 0 && t.rect.bottom == 100);

   /* 为空与整块在外。 */
   t = TargetRect(true, MakeRect(10, 10, 10, 10), 1920, 1080);
   CHECK(!t.valid);
   CHECK(t.status == kRectEmpty);
   t = TargetRect(true, MakeRect(2000, 0, 2100, 100), 1920, 1080);
   CHECK(t.valid);
   CHECK(!t.draw);
   CHECK(t.status == kRectOutside);
}

/* ------------------------------------------------------------------ */
/* 旋转与镜像 */
/* ------------------------------------------------------------------ */

static void test_orientation()
{
   /* 旋转四种与镜像四种，共 16 种组合。 */
   for (uint32_t rot = kRotationIdentity; rot <= kRotation270; rot++) {
      for (uint32_t mirrors = 0; mirrors < 4; mirrors++) {
         bool flip_h = (mirrors & 1) != 0;
         bool flip_v = (mirrors & 2) != 0;
         Orientation o = ComputeOrientation(true, rot, true, flip_h, flip_v);
         CHECK(o.valid);
         CHECK(o.status == kRectOk);
         CHECK(o.rotation == rot);
         CHECK(o.flip_horizontal == flip_h);
         CHECK(o.flip_vertical == flip_v);
         bool swap = (rot == kRotation90 || rot == kRotation270);
         CHECK(o.swap_axes == swap);
      }
   }

   /* 实际收到的旋转是 IDENTITY(0)。 */
   Orientation id = ComputeOrientation(true, 0, false, false, false);
   CHECK(id.valid);
   CHECK(id.rotation == kRotationIdentity);
   CHECK(!id.swap_axes);
   CHECK(!id.flip_horizontal);
   CHECK(!id.flip_vertical);

   /* 未启用旋转时即使值越界也按 0 处理；启用后越界写原因。 */
   Orientation off = ComputeOrientation(false, 7, false, false, false);
   CHECK(off.valid);
   CHECK(off.rotation == kRotationIdentity);
   Orientation bad = ComputeOrientation(true, 4, false, false, false);
   CHECK(!bad.valid);
   CHECK(bad.status == kRectBadRotation);

   /* 镜像未启用时翻转位不起作用。 */
   Orientation no_mirror = ComputeOrientation(true, kRotation90, false, true, true);
   CHECK(no_mirror.valid);
   CHECK(!no_mirror.flip_horizontal);
   CHECK(!no_mirror.flip_vertical);
   CHECK(no_mirror.swap_axes);

   /* 源矩形到取样坐标：绘制用的那一份（PlanLayer 的镜像换端 +
    * NormalizeSourceRect）。旋转为 0 时不换轴。 */
   struct UvCase { Rect src; bool fh; bool fv; float u0, v0, u1, v1; };
   static const UvCase identity_cases[] = {
      { { 0, 0, 1920, 1080 }, false, false, 0.0f, 0.0f, 1.0f, 1.0f },
      { { 480, 270, 1440, 810 }, false, false, 0.25f, 0.25f, 0.75f, 0.75f },
      { { 480, 270, 1440, 810 }, true, false, 0.75f, 0.25f, 0.25f, 0.75f },
      { { 480, 270, 1440, 810 }, false, true, 0.25f, 0.75f, 0.75f, 0.25f },
      { { 480, 270, 1440, 810 }, true, true, 0.75f, 0.75f, 0.25f, 0.25f },
   };
   for (size_t i = 0; i < sizeof(identity_cases) / sizeof(identity_cases[0]); i++) {
      const UvCase &k = identity_cases[i];
      const LayerPlan q = PlanLayer(true, k.src, 1920, 1080, true,
                                    MakeRect(0, 0, 1920, 1080), 1920, 1080, true,
                                    kRotationIdentity, true, k.fh, k.fv);
      CHECK(q.valid);
      const SampleRect r = NormalizeSourceRect(q.src, 1920, 1080);
      CHECK(r.left == k.u0 && r.top == k.v0 && r.right == k.u1 && r.bottom == k.v1);
   }

   /* 旋转四种 × 镜像四种共 16 种组合，逐值核对 u、v。镜像在输出坐标下
    * 定义：90 度与 270 度时输出水平轴对应输入垂直轴，所以水平翻转交换
    * v、垂直翻转交换 u；0 度与 180 度不换轴。源矩形 (240, 270)-(1680, 810)
    * 在 1920×1080 上，基准 u0 = 0.125、u1 = 0.875、v0 = 0.25、v1 = 0.75。 */
   static const struct {
      uint32_t rotation;
      bool     flip_horizontal;
      bool     flip_vertical;
      float    u0;
      float    v0;
      float    u1;
      float    v1;
   } uv_expected[] = {
      { kRotationIdentity, false, false, 0.125f, 0.25f, 0.875f, 0.75f },
      { kRotationIdentity, true,  false, 0.875f, 0.25f, 0.125f, 0.75f },
      { kRotationIdentity, false, true,  0.125f, 0.75f, 0.875f, 0.25f },
      { kRotationIdentity, true,  true,  0.875f, 0.75f, 0.125f, 0.25f },
      { kRotation90,       false, false, 0.125f, 0.25f, 0.875f, 0.75f },
      { kRotation90,       true,  false, 0.125f, 0.75f, 0.875f, 0.25f },
      { kRotation90,       false, true,  0.875f, 0.25f, 0.125f, 0.75f },
      { kRotation90,       true,  true,  0.875f, 0.75f, 0.125f, 0.25f },
      { kRotation180,      false, false, 0.125f, 0.25f, 0.875f, 0.75f },
      { kRotation180,      true,  false, 0.875f, 0.25f, 0.125f, 0.75f },
      { kRotation180,      false, true,  0.125f, 0.75f, 0.875f, 0.25f },
      { kRotation180,      true,  true,  0.875f, 0.75f, 0.125f, 0.25f },
      { kRotation270,      false, false, 0.125f, 0.25f, 0.875f, 0.75f },
      { kRotation270,      true,  false, 0.125f, 0.75f, 0.875f, 0.25f },
      { kRotation270,      false, true,  0.875f, 0.25f, 0.125f, 0.75f },
      { kRotation270,      true,  true,  0.875f, 0.75f, 0.125f, 0.25f },
   };
   for (size_t i = 0; i < sizeof(uv_expected) / sizeof(uv_expected[0]); i++) {
      const LayerPlan q = PlanLayer(true, MakeRect(240, 270, 1680, 810), 1920, 1080,
                                    true, MakeRect(0, 0, 1920, 1080), 1920, 1080,
                                    true, uv_expected[i].rotation, true,
                                    uv_expected[i].flip_horizontal,
                                    uv_expected[i].flip_vertical);
      CHECK(q.valid);
      const SampleRect r = NormalizeSourceRect(q.src, 1920, 1080);
      CHECK(r.left == uv_expected[i].u0);
      CHECK(r.top == uv_expected[i].v0);
      CHECK(r.right == uv_expected[i].u1);
      CHECK(r.bottom == uv_expected[i].v1);
      /* 1088 行的解码表面（内容 1080 行）：纵向按纹理的 1088 行归一化。 */
      const SampleRect d = NormalizeSourceRect(q.src, 1920, 1088);
      CHECK(fabsf(d.top - (float)q.src.top / 1088.0f) < 1e-6f);
      CHECK(fabsf(d.bottom - (float)q.src.bottom / 1088.0f) < 1e-6f);
      CHECK(d.left == r.left && d.right == r.right);
   }
}

/* ------------------------------------------------------------------ */
/* alpha                                                               */
/* ------------------------------------------------------------------ */

static void test_alpha()
{
   const float nan = std::numeric_limits<float>::quiet_NaN();
   CHECK(CheckAlpha(0.0f) == kAlphaInRange);
   CHECK(CheckAlpha(0.5f) == kAlphaInRange);
   CHECK(CheckAlpha(1.0f) == kAlphaInRange);
   CHECK(CheckAlpha(1.5f) == kAlphaAbove);
   CHECK(CheckAlpha(-0.1f) == kAlphaBelow);
   CHECK(CheckAlpha(nan) == kAlphaNan);

   CHECK(ClampAlpha(0.0f) == 0.0f);
   CHECK(ClampAlpha(0.5f) == 0.5f);
   CHECK(ClampAlpha(1.0f) == 1.0f);
   CHECK(ClampAlpha(1.5f) == 1.0f);
   CHECK(ClampAlpha(-0.1f) == 0.0f);
   CHECK(ClampAlpha(nan) == 1.0f);

   State st;
   InitState(&st);

   /* 实际收到的 alpha 填充是 OPAQUE(0)。 */
   AlphaPlan plan = ResolveAlphaFill(st.output, st.streams);
   CHECK(plan.valid);
   CHECK(plan.mode == kAlphaFillOpaque);
   CHECK(plan.alpha == 1.0f);
   CHECK(plan.write_alpha);
   CHECK(!plan.use_pixel_alpha);

   /* BACKGROUND：未设置背景色按 1.0，设置后取背景色的 alpha。 */
   st.output.alpha_fill_mode = kAlphaFillBackground;
   plan = ResolveAlphaFill(st.output, st.streams);
   CHECK(plan.valid);
   CHECK(plan.alpha == 1.0f);
   st.output.background_valid = true;
   st.output.background_color.a = 0.25f;
   plan = ResolveAlphaFill(st.output, st.streams);
   CHECK(plan.valid);
   CHECK(plan.alpha == 0.25f);
   CHECK(!plan.clamped);
   st.output.background_color.a = 1.5f;
   plan = ResolveAlphaFill(st.output, st.streams);
   CHECK(plan.valid);
   CHECK(plan.alpha == 1.0f);
   CHECK(plan.clamped);

   /* DESTINATION：不写 alpha。 */
   st.output.alpha_fill_mode = kAlphaFillDestination;
   plan = ResolveAlphaFill(st.output, st.streams);
   CHECK(plan.valid);
   CHECK(!plan.write_alpha);

   /* SOURCE_STREAM：只给流号，输出 alpha 由绘制层取那一路的像素 alpha；背景
    * 不写 alpha，alpha 一项记 1.0（那一路不带 alpha 时写满的值）。平面 alpha
    * 不参与：启用与否、取值多少（含越界的 1.5）结果都相同。 */
   st.output.alpha_fill_mode = kAlphaFillSourceStream;
   st.output.alpha_fill_stream = 0;
   const float planar[] = { 0.0f, 0.5f, 1.0f, 1.5f };
   for (unsigned i = 0; i < 4; i++) {
      for (unsigned enable = 0; enable < 2; enable++) {
         st.streams[0].alpha_enable = enable != 0;
         st.streams[0].alpha = planar[i];
         plan = ResolveAlphaFill(st.output, st.streams);
         CHECK(plan.valid);
         CHECK(plan.mode == kAlphaFillSourceStream);
         CHECK(plan.stream_index == 0);
         CHECK(plan.alpha == 1.0f);
         CHECK(!plan.write_alpha);
         CHECK(plan.use_pixel_alpha);
         CHECK(!plan.clamped);
      }
   }
   st.streams[0].alpha_enable = false;

   /* 填充流不在本次调用的流数组内（本次只有流 0）时仍合法：流号原样交给绘制
    * 层，那一路本次没有画，目标的 alpha 不改。 */
   st.output.alpha_fill_stream = 1;
   plan = ResolveAlphaFill(st.output, st.streams);
   CHECK(plan.valid);
   CHECK(!plan.write_alpha);
   CHECK(plan.use_pixel_alpha);
   CHECK(plan.stream_index == 1);

   /* 流号 7 是状态数组的最后一项（MaxStreamStates = 8）。 */
   st.output.alpha_fill_stream = kMaxStreams - 1;
   plan = ResolveAlphaFill(st.output, st.streams);
   CHECK(plan.valid);
   CHECK(plan.stream_index == (uint32_t)kMaxStreams - 1);

   /* NV12 输出：SOURCE_STREAM 不计"要了却没得到"（逐像素的 alpha 在这里看
    * 不到）。 */
   CHECK(!AlphaFillNotApplied(plan, false));

   /* 流号越界（不小于 MaxStreamStates）。 */
   st.output.alpha_fill_stream = kMaxStreams;
   plan = ResolveAlphaFill(st.output, st.streams);
   CHECK(!plan.valid);
   CHECK(plan.status == kAlphaPlanBadStream);

   /* 填充模式越界。 */
   st.output.alpha_fill_mode = 4;
   plan = ResolveAlphaFill(st.output, st.streams);
   CHECK(!plan.valid);
   CHECK(plan.status == kAlphaPlanBadMode);
}

/* ------------------------------------------------------------------ */
/* 去隔行、图层几何、滤镜 */
/* ------------------------------------------------------------------ */

static bool Near(float a, float b)
{
   return fabsf(a - b) < 1e-4f;
}

static void test_deinterlace()
{
   /* 逐行：只接受 OutputIndex 0。 */
   DeinterlacePlan p = ResolveDeinterlace(kFrameFormatProgressive, 0, 0);
   CHECK(p.valid);
   CHECK(p.status == kDeinterlaceOk);
   CHECK(!p.interlaced);
   CHECK(p.mode == kBltDeinterlaceNone);
   p = ResolveDeinterlace(kFrameFormatProgressive, 1, 0);
   CHECK(!p.valid);
   CHECK(p.status == kDeinterlaceBadOutputIndex);

   /* 顶场优先：OutputIndex 0 取顶场，1 取底场。 */
   p = ResolveDeinterlace(kFrameFormatInterlacedTopFieldFirst, 0, 0);
   CHECK(p.valid);
   CHECK(p.interlaced);
   CHECK(p.mode == kBltDeinterlaceBobTop);
   p = ResolveDeinterlace(kFrameFormatInterlacedTopFieldFirst, 1, 0);
   CHECK(p.valid);
   CHECK(p.mode == kBltDeinterlaceBobBottom);

   /* 底场优先：OutputIndex 0 取底场，1 取顶场。 */
   p = ResolveDeinterlace(kFrameFormatInterlacedBottomFieldFirst, 0, 0);
   CHECK(p.valid);
   CHECK(p.mode == kBltDeinterlaceBobBottom);
   p = ResolveDeinterlace(kFrameFormatInterlacedBottomFieldFirst, 1, 0);
   CHECK(p.valid);
   CHECK(p.mode == kBltDeinterlaceBobTop);

   /* 帧号越界与帧格式越界。 */
   p = ResolveDeinterlace(kFrameFormatInterlacedTopFieldFirst, 2, 0);
   CHECK(!p.valid);
   CHECK(p.status == kDeinterlaceBadOutputIndex);
   p = ResolveDeinterlace(3, 0, 0);
   CHECK(!p.valid);
   CHECK(p.status == kDeinterlaceBadFrameFormat);

   /* 能力报的过去与将来帧数都是 0：给了别的值按原因拒绝。 */
   p = ResolveDeinterlace(kFrameFormatProgressive, 0, 1);
   CHECK(!p.valid);
   CHECK(p.status == kDeinterlaceExtraFrames);
   p = ResolveDeinterlace(kFrameFormatInterlacedBottomFieldFirst, 1, 2);
   CHECK(!p.valid);
   CHECK(p.status == kDeinterlaceExtraFrames);
}

static void test_plan_layer()
{
   /* 未启用镜像时源矩形不变；未启用目标矩形时不画。 */
   LayerPlan p = PlanLayer(false, ZeroRect(), 1920, 1080,
                           true, MakeRect(0, 0, 1920, 1080),
                           1920, 1080, false, 0, false, false, false);
   CHECK(p.valid);
   CHECK(p.draw);
   CHECK(p.src.left == 0 && p.src.top == 0);
   CHECK(p.src.right == 1920 && p.src.bottom == 1080);
   CHECK(p.dst.left == 0 && p.dst.right == 1920);

   p = PlanLayer(false, ZeroRect(), 1920, 1080,
                 false, ZeroRect(), 1920, 1080,
                 false, 0, false, false, false);
   CHECK(p.valid);
   CHECK(!p.draw);

   /* 源矩形与目标矩形各自核对：空、反向、越界都按原因拒绝。 */
   p = PlanLayer(true, MakeRect(0, 0, 0, 100), 100, 100,
                 true, MakeRect(0, 0, 100, 100), 100, 100,
                 false, 0, false, false, false);
   CHECK(!p.valid);
   CHECK(p.status == kRectEmpty);
   p = PlanLayer(true, MakeRect(0, 0, 100, 100), 100, 100,
                 true, MakeRect(50, 0, 20, 100), 100, 100,
                 false, 0, false, false, false);
   CHECK(!p.valid);
   CHECK(p.status == kRectEmpty);
   p = PlanLayer(true, MakeRect(0, 0, 101, 100), 100, 100,
                 true, MakeRect(0, 0, 100, 100), 100, 100,
                 false, 0, false, false, false);
   CHECK(!p.valid);
   CHECK(p.status == kRectOutside);

   /* 旋转越界按原因拒绝。 */
   p = PlanLayer(false, ZeroRect(), 100, 100,
                 true, MakeRect(0, 0, 100, 100), 100, 100,
                 true, 4, false, false, false);
   CHECK(!p.valid);
   CHECK(p.status == kRectBadRotation);

   /* 输入比枚举器内容描述的输入尺寸小时正常画。D3D11 对输入视图资源尺寸与
    * 枚举器的 InputWidth/InputHeight 没有规定关系：内容描述只描述送进枚举器
    * 的那一路内容，源矩形按输入表面的像素坐标给、未设置时读整幅输入表面；
    * 多路输入各自的尺寸由每路的源矩形与输入表面决定。开发板实测（探针
    * vp_rga_two_layer）：第 1 路的输入视图资源 64x64、枚举器内容描述 256x256。
    * 未设源矩形时整幅 64x64 读入放大到目标矩形 (32,32)-(160,160)。 */
   p = PlanLayer(false, ZeroRect(), 64, 64,
                 true, MakeRect(32, 32, 160, 160), 256, 256,
                 false, 0, false, false, false);
   CHECK(p.valid);
   CHECK(p.draw);
   CHECK(p.src.left == 0 && p.src.top == 0);
   CHECK(p.src.right == 64 && p.src.bottom == 64);
   CHECK(p.dst.left == 32 && p.dst.top == 32);
   CHECK(p.dst.right == 160 && p.dst.bottom == 160);

   /* 同一尺寸下源矩形按 64x64 输入表面裁剪：表面内的矩形照用，越过表面的
    * 按原因拒绝（kRectOutside），不按枚举器的内容描述核对。 */
   p = PlanLayer(true, MakeRect(16, 16, 48, 48), 64, 64,
                 true, MakeRect(32, 32, 160, 160), 256, 256,
                 false, 0, false, false, false);
   CHECK(p.valid);
   CHECK(p.draw);
   CHECK(p.src.left == 16 && p.src.top == 16);
   CHECK(p.src.right == 48 && p.src.bottom == 48);
   p = PlanLayer(true, MakeRect(0, 0, 65, 64), 64, 64,
                 true, MakeRect(32, 32, 160, 160), 256, 256,
                 false, 0, false, false, false);
   CHECK(!p.valid);
   CHECK(p.status == kRectOutside);

   /* 目标矩形超出输出表面时裁掉。 */
   p = PlanLayer(false, ZeroRect(), 100, 100,
                 true, MakeRect(-10, -10, 60, 60), 100, 100,
                 false, 0, false, false, false);
   CHECK(p.valid);
   CHECK(p.draw);
   CHECK(p.dst.left == 0 && p.dst.top == 0);
   CHECK(p.dst.right == 60 && p.dst.bottom == 60);

   /* 镜像换端：源矩形 (240, 270)-(1680, 810)，四个方向逐值核对。
    * 0 度与 180 度水平翻转换 x、垂直翻转换 y；90 度与 270 度换轴，
    * 水平翻转换 y、垂直翻转换 x。 */
   static const struct {
      bool  flip_horizontal;
      bool  flip_vertical;
      int32_t left;
      int32_t top;
      int32_t right;
      int32_t bottom;
   } cases[] = {
      { false, false, 240, 270, 1680, 810 },
      { true,  false, 1680, 270, 240, 810 },
      { false, true,  240, 810, 1680, 270 },
      { true,  true,  1680, 810, 240, 270 },
   };
   for (uint32_t rot = kRotationIdentity; rot <= kRotation270; rot++) {
      for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
         LayerPlan q = PlanLayer(true, MakeRect(240, 270, 1680, 810), 1920, 1080,
                                 true, MakeRect(0, 0, 1920, 1080), 1920, 1080,
                                 true, rot, true, cases[i].flip_horizontal,
                                 cases[i].flip_vertical);
         CHECK(q.valid);
         CHECK(q.rotation == rot);
         const bool swap_axes = (rot == kRotation90 || rot == kRotation270);
         /* 换轴时取另一组期望值。 */
         const bool swap_u = swap_axes ? cases[i].flip_vertical : cases[i].flip_horizontal;
         const bool swap_v = swap_axes ? cases[i].flip_horizontal : cases[i].flip_vertical;
         CHECK(q.src.left == (swap_u ? 1680 : 240));
         CHECK(q.src.right == (swap_u ? 240 : 1680));
         CHECK(q.src.top == (swap_v ? 810 : 270));
         CHECK(q.src.bottom == (swap_v ? 270 : 810));
      }
   }

   /* 镜像未启用时翻转位不起作用。 */
   p = PlanLayer(true, MakeRect(240, 270, 1680, 810), 1920, 1080,
                 true, MakeRect(0, 0, 1920, 1080), 1920, 1080,
                 false, 0, false, true, true);
   CHECK(p.valid);
   CHECK(p.src.left == 240 && p.src.right == 1680);
   CHECK(p.src.top == 270 && p.src.bottom == 810);

   /* 平面 alpha：未启用按 1.0，越界裁到 [0, 1]。 */
   StreamState ss;
   InitStreamState(&ss);
   CHECK(StreamPlanarAlpha(ss) == 1.0f);
   ss.alpha_enable = true;
   ss.alpha = 0.25f;
   CHECK(StreamPlanarAlpha(ss) == 0.25f);
   ss.alpha = 1.5f;
   CHECK(StreamPlanarAlpha(ss) == 1.0f);
   ss.alpha = -1.0f;
   CHECK(StreamPlanarAlpha(ss) == 0.0f);
   ss.alpha = std::numeric_limits<float>::quiet_NaN();
   CHECK(StreamPlanarAlpha(ss) == 1.0f);

   /* 像素 alpha：格式带 alpha 通道（四种带 A 的 RGB 与 AYUV）、这一路启用了流
    * alpha、不是按不透明画的一路时参与混合。B8G8R8X8 与三种没有 alpha 的 YUV
    * 不参与；Enable 为假（缺省）时不混合，带 alpha 的格式也按不透明画。 */
   CHECK(FormatHasAlpha(DxgiB8G8R8A8Unorm) && FormatHasAlpha(DxgiR8G8B8A8Unorm));
   CHECK(FormatHasAlpha(DxgiR10G10B10A2Unorm) && FormatHasAlpha(DxgiR16G16B16A16Float));
   CHECK(FormatHasAlpha(DxgiAyuv));
   CHECK(!FormatHasAlpha(DxgiB8G8R8X8Unorm) && !FormatHasAlpha(DxgiNv12));
   CHECK(!FormatHasAlpha(DxgiP010) && !FormatHasAlpha(DxgiYuy2) && !FormatHasAlpha(0));
   InitStreamState(&ss);
   CHECK(!StreamPixelAlpha(ss, DxgiB8G8R8A8Unorm, false));
   ss.alpha_enable = true;
   ss.alpha = 1.0f;
   CHECK(StreamPixelAlpha(ss, DxgiB8G8R8A8Unorm, false));
   CHECK(StreamPixelAlpha(ss, DxgiAyuv, false));
   CHECK(!StreamPixelAlpha(ss, DxgiAyuv, true));
   CHECK(!StreamPixelAlpha(ss, DxgiB8G8R8X8Unorm, false));
   CHECK(!StreamPixelAlpha(ss, DxgiNv12, false));
}

static void test_filters()
{
   /* 缺省：没有滤镜启用，四项都是中性值。 */
   StreamState ss;
   InitStreamState(&ss);
   FilterParams p = ResolveFilters(ss.filters);
   CHECK(!p.any);
   CHECK(p.brightness == 0.0f);
   CHECK(p.contrast == 1.0f);
   CHECK(p.hue_degrees == 0.0f);
   CHECK(p.saturation == 1.0f);

   /* 单个滤镜：整数取值乘各自的范围乘数。 */
   ss.filters[kFilterIndexBrightness].enable = true;
   ss.filters[kFilterIndexBrightness].level = 25;
   p = ResolveFilters(ss.filters);
   CHECK(p.any);
   CHECK(Near(p.brightness, 0.25f));
   ss.filters[kFilterIndexBrightness].enable = false;

   ss.filters[kFilterIndexContrast].enable = true;
   ss.filters[kFilterIndexContrast].level = 150;
   p = ResolveFilters(ss.filters);
   CHECK(Near(p.contrast, 1.5f));
   ss.filters[kFilterIndexContrast].enable = false;

   ss.filters[kFilterIndexHue].enable = true;
   ss.filters[kFilterIndexHue].level = -90;
   p = ResolveFilters(ss.filters);
   CHECK(Near(p.hue_degrees, -90.0f));
   ss.filters[kFilterIndexHue].enable = false;

   ss.filters[kFilterIndexSaturation].enable = true;
   ss.filters[kFilterIndexSaturation].level = 0;
   p = ResolveFilters(ss.filters);
   CHECK(Near(p.saturation, 0.0f));
   ss.filters[kFilterIndexSaturation].enable = false;

   /* 取值越界时按范围两端裁。 */
   ss.filters[kFilterIndexBrightness].enable = true;
   ss.filters[kFilterIndexBrightness].level = 1000;
   p = ResolveFilters(ss.filters);
   CHECK(Near(p.brightness, 1.0f));
   ss.filters[kFilterIndexBrightness].level = -1000;
   p = ResolveFilters(ss.filters);
   CHECK(Near(p.brightness, -1.0f));
   ss.filters[kFilterIndexBrightness].enable = false;

   /* 未报的四个滤镜记录启用但不参与：只有 any 变真。 */
   ss.filters[kFilterIndexNoiseReduction].enable = true;
   ss.filters[kFilterIndexNoiseReduction].level = 50;
   p = ResolveFilters(ss.filters);
   CHECK(p.any);
   CHECK(p.brightness == 0.0f);
   CHECK(p.contrast == 1.0f);
   CHECK(p.hue_degrees == 0.0f);
   CHECK(p.saturation == 1.0f);

   /* 滤镜矩阵逐值：缺省为中性，矩阵与偏移都不变。 */
   FilterParams neutral;
   memset(&neutral, 0, sizeof neutral);
   neutral.contrast = 1.0f;
   neutral.saturation = 1.0f;
   const ColorMatrix identity = IdentityColorMatrix();
   ColorMatrix m = ApplyFilters(identity, neutral);
   for (int i = 0; i < 3; i++) {
      for (int j = 0; j < 4; j++)
         CHECK(Near(m.m[i][j], identity.m[i][j]));
   }

   /* 亮度 0.5：白色变成 1.5，黑色变成 0.5。 */
   FilterParams bright;
   memset(&bright, 0, sizeof bright);
   bright.any = true;
   bright.contrast = 1.0f;
   bright.saturation = 1.0f;
   bright.brightness = 0.5f;
   m = ApplyFilters(identity, bright);
   Color white = { 1.0f, 1.0f, 1.0f, 1.0f };
   Color black = { 0.0f, 0.0f, 0.0f, 1.0f };
   float rgb[3];
   TransformColor(m, white, rgb);
   CHECK(Near(rgb[0], 1.5f) && Near(rgb[1], 1.5f) && Near(rgb[2], 1.5f));
   TransformColor(m, black, rgb);
   CHECK(Near(rgb[0], 0.5f) && Near(rgb[1], 0.5f) && Near(rgb[2], 0.5f));

   /* 对比度 2：以 0.5 为中心放大两倍，白变 1.5、0.25 变 0.0。 */
   FilterParams contrast;
   memset(&contrast, 0, sizeof contrast);
   contrast.any = true;
   contrast.contrast = 2.0f;
   contrast.saturation = 1.0f;
   m = ApplyFilters(identity, contrast);
   TransformColor(m, white, rgb);
   CHECK(Near(rgb[0], 1.5f));
   Color quarter = { 0.25f, 0.25f, 0.25f, 1.0f };
   TransformColor(m, quarter, rgb);
   CHECK(Near(rgb[0], 0.0f));

   /* 饱和度 0：三个分量变成同一个 BT.601 亮度。纯红 (1,0,0) 变 0.299。 */
   FilterParams gray;
   memset(&gray, 0, sizeof gray);
   gray.any = true;
   gray.contrast = 1.0f;
   gray.saturation = 0.0f;
   m = ApplyFilters(identity, gray);
   Color red = { 1.0f, 0.0f, 0.0f, 1.0f };
   TransformColor(m, red, rgb);
   CHECK(Near(rgb[0], 0.299f) && Near(rgb[1], 0.299f) && Near(rgb[2], 0.299f));

   /* 色调 180 度：两个色差取反，纯红变 (0.299-0.701, 0.598, 0.598)。 */
   FilterParams hue180;
   memset(&hue180, 0, sizeof hue180);
   hue180.any = true;
   hue180.contrast = 1.0f;
   hue180.saturation = 1.0f;
   hue180.hue_degrees = 180.0f;
   m = ApplyFilters(identity, hue180);
   TransformColor(m, red, rgb);
   CHECK(Near(rgb[0], -0.402f));
   CHECK(Near(rgb[1], 0.598f));
   CHECK(Near(rgb[2], 0.598f));

   /* 色调 90 度：Cb' = -Cr、Cr' = Cb。纯红变 (0.0625, 0.5915, -0.5870)。 */
   FilterParams hue90;
   memset(&hue90, 0, sizeof hue90);
   hue90.any = true;
   hue90.contrast = 1.0f;
   hue90.saturation = 1.0f;
   hue90.hue_degrees = 90.0f;
   m = ApplyFilters(identity, hue90);
   TransformColor(m, red, rgb);
   CHECK(Near(rgb[0], 0.0625f));
   CHECK(Near(rgb[1], 0.5915f));
   CHECK(Near(rgb[2], -0.5870f));

   /* 滤镜作用在基础矩阵之后：基础矩阵把 (1,0,0) 换成 0.5，再亮度 +0.25。 */
   ColorMatrix base = IdentityColorMatrix();
   base.m[0][0] = 0.5f;
   base.m[1][1] = 0.5f;
   base.m[2][2] = 0.5f;
   FilterParams faint;
   memset(&faint, 0, sizeof faint);
   faint.any = true;
   faint.contrast = 1.0f;
   faint.saturation = 1.0f;
   faint.brightness = 0.25f;
   m = ApplyFilters(base, faint);
   TransformColor(m, white, rgb);
   CHECK(Near(rgb[0], 0.75f) && Near(rgb[1], 0.75f) && Near(rgb[2], 0.75f));

   /* RGB 转 YUV 的次序是先滤镜后颜色空间：基础矩阵 ∘ 滤镜。
    * 基础矩阵把每个分量缩到 0.5，滤镜亮度 +0.25：白色先得 1.25 再缩成
    * 0.625；反序（滤镜 ∘ 基础矩阵）会得到 0.75。 */
   m = ComposeColorMatrices(base, FilterColorMatrix(faint));
   TransformColor(m, white, rgb);
   CHECK(Near(rgb[0], 0.625f) && Near(rgb[1], 0.625f) && Near(rgb[2], 0.625f));
}

static void test_background_ycbcr()
{
   /* YCbCr 背景按 BackgroundYcbcrSpace 解码、按目标编码。限范围 BT.601 下
    * Y=128/255、Cb=Cr=128/255 是中性灰 (128−16)/219 = 112/219；Y=16/255 是黑 0，
    * Y=235/255 是白 1。 */
   ColorSpace11 z;
   z.bits = 0;
   const VlColorSpace rgb_full = MapColorSpace11(z, DxgiB8G8R8A8Unorm);
   bool defaulted = true;
   const VlColorSpace bg601 =
      BackgroundYcbcrSpace(0, kDxgiColorSpaceRgbFullG22NoneP709, kColorSpaceVersion11,
                           &defaulted);
   CHECK(!defaulted && bg601.is_yuv && bg601.matrix == kVlMatrixSmpte170m &&
         bg601.range == kVlRangeReduced);
   Color ycbcr;
   ycbcr.a = 1.0f;
   ycbcr.r = 128.0f / 255.0f;
   ycbcr.g = 128.0f / 255.0f;
   ycbcr.b = 128.0f / 255.0f;
   Color c = BackgroundTargetColor(ycbcr, true, bg601, rgb_full, 8);
   CHECK(Near(c.r, 112.0f / 219.0f));
   CHECK(Near(c.g, 112.0f / 219.0f));
   CHECK(Near(c.b, 112.0f / 219.0f));
   CHECK(c.a == 1.0f);

   ycbcr.r = 16.0f / 255.0f;
   c = BackgroundTargetColor(ycbcr, true, bg601, rgb_full, 8);
   CHECK(Near(c.r, 0.0f) && Near(c.g, 0.0f) && Near(c.b, 0.0f));

   ycbcr.r = 235.0f / 255.0f;
   c = BackgroundTargetColor(ycbcr, true, bg601, rgb_full, 8);
   CHECK(Near(c.r, 1.0f) && Near(c.g, 1.0f) && Near(c.b, 1.0f));

   /* 全范围输入不展开：Y=128/255 仍是 128/255。 */
   ycbcr.r = 128.0f / 255.0f;
   const VlColorSpace bg601_full =
      BackgroundYcbcrSpace(MakeColorSpace11(0, 0, 0, 0, 2).bits, 0,
                           kColorSpaceVersion11, &defaulted);
   c = BackgroundTargetColor(ycbcr, true, bg601_full, rgb_full, 8);
   CHECK(Near(c.r, 128.0f / 255.0f));
   CHECK(Near(c.g, 128.0f / 255.0f));
   CHECK(Near(c.b, 128.0f / 255.0f));

   /* 输出是 2.0 版的 RGB 色彩空间：没有 YCbCr 系数，按缺省 BT.601 限范围并
    * 置 defaulted。 */
   const VlColorSpace d = BackgroundYcbcrSpace(0, kDxgiColorSpaceRgbFullG22NoneP709,
                                               kColorSpaceVersion1, &defaulted);
   CHECK(defaulted && d.matrix == kVlMatrixSmpte170m && d.range == kVlRangeReduced);

   /* RGB 背景画到限范围 RGB 输出：按全范围取、按 16～235 编码，黑是
    * (16, 16, 16)/255，三个分量同一缩放（不按色度的 16～240）。 */
   const VlColorSpace rgb_studio = MapDxgiColorSpace(kDxgiColorSpaceRgbStudioG22NoneP709);
   Color black;
   black.r = black.g = black.b = 0.0f;
   black.a = 1.0f;
   c = BackgroundTargetColor(black, false, bg601, rgb_studio, 8);
   CHECK(Near(c.r, 16.0f / 255.0f) && Near(c.g, 16.0f / 255.0f) &&
         Near(c.b, 16.0f / 255.0f));
}

/* 颜色管线的两半：解码半与编码半互逆；RGB 画到限范围 RGB 时 G、B 两行与 R 行
 * 同一缩放（vl 的输出段在这里按色度换算，黑成 (16,128,128)）；两侧都是 YCbCr
 * 时不再是单位阵特例，色度按色度范围还原再编码，结果仍是原值。 */
static void test_color_pipeline()
{
   ColorSpace11 z;
   z.bits = 0;
   const VlColorSpace nv12 = MapColorSpace11(z, DxgiNv12);
   const VlColorSpace bgra = MapColorSpace11(z, DxgiB8G8R8A8Unorm);
   const VlColorSpace studio = MapDxgiColorSpace(kDxgiColorSpaceRgbStudioG22NoneP709);
   const FilterParams none = ResolveFilters(NULL);

   /* RGB → 限范围 RGB：全范围黑白画成 16/255 与 235/255，三通道相同。 */
   const ColorPipeline rr = BuildColorPipeline(bgra, 8, studio, 8, none);
   CHECK(!rr.convert);
   const Color white = { 1.0f, 1.0f, 1.0f, 1.0f };
   const Color black = { 0.0f, 0.0f, 0.0f, 1.0f };
   float out[3];
   TransformColor(rr.pre, black, out);
   CHECK(Near(out[0], 16.0f / 255.0f) && Near(out[1], 16.0f / 255.0f) &&
         Near(out[2], 16.0f / 255.0f));
   TransformColor(rr.pre, white, out);
   CHECK(Near(out[0], 235.0f / 255.0f) && Near(out[1], 235.0f / 255.0f) &&
         Near(out[2], 235.0f / 255.0f));

   /* NV12（BT.601 限范围）→ BGRA：视频黑 (16,128,128) 画成 0，视频白画成 1。 */
   const ColorPipeline yr = BuildColorPipeline(nv12, 8, bgra, 8, none);
   const Color vblack = { 16.0f / 255.0f, 128.0f / 255.0f, 128.0f / 255.0f, 1.0f };
   const Color vwhite = { 235.0f / 255.0f, 128.0f / 255.0f, 128.0f / 255.0f, 1.0f };
   TransformColor(yr.pre, vblack, out);
   CHECK(Near(out[0], 0.0f) && Near(out[1], 0.0f) && Near(out[2], 0.0f));
   TransformColor(yr.pre, vwhite, out);
   CHECK(Near(out[0], 1.0f) && Near(out[1], 1.0f) && Near(out[2], 1.0f));

   /* 解码半与编码半互逆：NV12 → 全范围 RGB → NV12 回到原值（含有色度的样本）。 */
   const Color sample = { 81.0f / 255.0f, 90.0f / 255.0f, 240.0f / 255.0f, 1.0f };
   const ColorMatrix round =
      ComposeColorMatrices(EncodeFromFullRgb(nv12, 8), DecodeToFullRgb(nv12, 8));
   TransformColor(round, sample, out);
   CHECK(Near(out[0], sample.r) && Near(out[1], sample.g) && Near(out[2], sample.b));

   /* NV12 输出的绘制目标是同原色、同传输特性的全范围 RGB。 */
   const VlColorSpace t = RgbTargetOf(nv12);
   CHECK(!t.is_yuv && t.range == kVlRangeFull && t.matrix == kVlMatrixRgb);

   /* P010 的分量位宽按 16 位：限范围黑 64<<6 / 65535 = 0.0625 解码成 0。 */
   CHECK(FormatBitsPerChannel(DxgiP010) == 16);
   CHECK(FormatBitsPerChannel(DxgiR10G10B10A2Unorm) == 10);
   CHECK(FormatBitsPerChannel(DxgiNv12) == 8);
   const VlColorSpace p010 = MapColorSpace11(z, DxgiP010);
   const ColorPipeline pr = BuildColorPipeline(p010, 16, bgra, 8, none);
   const Color pblack = { 4096.0f / 65535.0f, 32768.0f / 65535.0f, 32768.0f / 65535.0f,
                          1.0f };
   TransformColor(pr.pre, pblack, out);
   CHECK(Near(out[0], 0.0f) && Near(out[1], 0.0f) && Near(out[2], 0.0f));

   /* 2.0：HDR10 输入画到 SDR 输出要换算，pre 是解码半，post 是编码半。 */
   const VlColorSpace hdr = MapDxgiColorSpace(kDxgiColorSpaceYcbcrStudioG2084LeftP2020);
   const VlColorSpace sdr = MapDxgiColorSpace(kDxgiColorSpaceRgbFullG22NoneP709);
   const ColorPipeline hp = BuildColorPipeline(hdr, 16, sdr, 8, none);
   CHECK(hp.convert);
   CHECK(hp.in_transfer == kVlTransferSmpte2084 && hp.out_transfer == kVlTransferGamma22);
   CHECK(hp.in_primaries == kVlPrimariesBt2020 && hp.out_primaries == kVlPrimariesBt709);

   /* 输出 NV12 的色度一趟：采样位置"水平左"时坐标左移半个亮度像素。 */
   const ChromaSampling oc = OutputChromaSampling(nv12.siting, 64, 32);
   CHECK(oc.du == -0.5f / 64.0f && oc.dv == 0.0f);
   const VlColorSpace topleft = MapDxgiColorSpace(kDxgiColorSpaceYcbcrStudioG22TopLeftP2020);
   const ChromaSampling oc2 = OutputChromaSampling(topleft.siting, 64, 32);
   CHECK(oc2.du == -0.5f / 64.0f && oc2.dv == -0.5f / 32.0f);
}

/* 两版颜色空间按最后设置的版本取一版：先设 11.1 再设 2.0 取 2.0；再设 11.1 的
 * 全 0 取 11.1（BT.601 限范围）；显式设 2.0 的 0（RGB 全范围）同样生效。 */
static void test_color_space_version()
{
   StreamState s;
   InitStreamState(&s);
   CHECK(s.color_space_version == kColorSpaceVersion11);
   s.color_space = kColorSpace11YcbcrMatrix;   /* 11.1：BT.709 */
   s.color_space_version = kColorSpaceVersion11;
   s.color_space1 = kDxgiColorSpaceYcbcrStudioG22LeftP2020;
   s.color_space_version = kColorSpaceVersion1;
   VlColorSpace cs = ResolveColorSpace(s.color_space, s.color_space1,
                                       s.color_space_version, DxgiNv12);
   CHECK(cs.valid && cs.matrix == kVlMatrixBt2020Ncl);
   s.color_space = 0;
   s.color_space_version = kColorSpaceVersion11;
   cs = ResolveColorSpace(s.color_space, s.color_space1, s.color_space_version,
                          DxgiNv12);
   CHECK(cs.valid && cs.matrix == kVlMatrixSmpte170m && cs.range == kVlRangeReduced);

   OutputState o;
   InitOutputState(&o);
   o.color_space = kColorSpace11RgbRange;      /* 11.1：限范围 RGB */
   o.color_space1 = kDxgiColorSpaceRgbFullG22NoneP709;
   o.color_space_version = kColorSpaceVersion1;
   cs = ResolveColorSpace(o.color_space, o.color_space1, o.color_space_version,
                          DxgiB8G8R8A8Unorm);
   CHECK(cs.valid && cs.range == kVlRangeFull);
   /* 类型与格式不符：NV12 配 RGB 色彩空间，按 11.1 版缺省画（BT.601 限范围），
    * type_fallback 为真，不再拒绝（改前 valid 为假、reason 为
    * kColorSpaceFormatMismatch）。 */
   cs = ResolveColorSpace(0, kDxgiColorSpaceRgbFullG22NoneP709, kColorSpaceVersion1,
                          DxgiNv12);
   CHECK(cs.valid && cs.type_fallback && cs.is_yuv);
   CHECK(cs.matrix == kVlMatrixSmpte170m && cs.range == kVlRangeReduced);
}

/* 2.0 版色彩空间的类型与所在侧格式不符时按 11.1 版全 0 的缺省画，不拒绝。输入
 * 取开发板实测：探针 vp_loop 不设任何颜色空间，驱动收到的流色彩空间是 2.0 版
 * 的 0（RGB_FULL_G22_NONE_P709）配 NV12（103）输入，改前按类型不符拒绝
 * （reason=6），应用收 E_INVALIDARG 画不成。 */
static void test_color_space_type_fallback()
{
   /* 开发板实测的 vp_loop 输入：2.0 的 0 配 NV12。回落为真，矩阵 BT.601、
    * 限范围，valid 保持为真，tone 为假（11.1 缺省不参与原色换算）。 */
   VlColorSpace cs = ResolveColorSpace(0, 0, kColorSpaceVersion1, DxgiNv12);
   CHECK(cs.valid && cs.type_fallback && cs.is_yuv);
   CHECK(cs.matrix == kVlMatrixSmpte170m && cs.range == kVlRangeReduced);
   CHECK(!cs.tone);

   /* 同一次开发板实测的输出一侧：2.0 的 0 配 87（RGB 格式），类型相符，
    * 不回落。 */
   cs = ResolveColorSpace(0, 0, kColorSpaceVersion1, DxgiB8G8R8A8Unorm);
   CHECK(cs.valid && !cs.type_fallback && !cs.is_yuv);
   CHECK(cs.matrix == kVlMatrixRgb && cs.range == kVlRangeFull && cs.tone);

   /* 反方向：RGB 格式 87 配 YCbCr 色彩空间（值 6），回落为真，取 11.1 缺省的
    * 全范围 BT.709。 */
   cs = ResolveColorSpace(0, kDxgiColorSpaceYcbcrStudioG22LeftP601,
                          kColorSpaceVersion1, DxgiB8G8R8A8Unorm);
   CHECK(cs.valid && cs.type_fallback && !cs.is_yuv);
   CHECK(cs.matrix == kVlMatrixRgb && cs.range == kVlRangeFull);
   CHECK(cs.primaries == kVlPrimariesBt709);

   /* 对照（不回落）：类型相符的 2.0 色彩空间按原值对照。 */
   cs = ResolveColorSpace(0, kDxgiColorSpaceYcbcrStudioG22LeftP601,
                          kColorSpaceVersion1, DxgiNv12);
   CHECK(cs.valid && !cs.type_fallback && cs.is_yuv);
   CHECK(cs.matrix == kVlMatrixSmpte170m && cs.range == kVlRangeReduced);
   CHECK(cs.primaries == kVlPrimariesSmpte170m);

   /* 对照不了的仍无效：保留值、自定义值与表外值没有可画的缺省，不回落。 */
   cs = ResolveColorSpace(0, kDxgiColorSpaceReserved, kColorSpaceVersion1, DxgiNv12);
   CHECK(!cs.valid && cs.reason == kColorSpaceReserved);
   cs = ResolveColorSpace(0, 0xFFFFFFFFu, kColorSpaceVersion1, DxgiNv12);
   CHECK(!cs.valid && cs.reason == kColorSpaceCustom);
   cs = ResolveColorSpace(0, 25, kColorSpaceVersion1, DxgiNv12);
   CHECK(!cs.valid && cs.reason == kColorSpaceUnknown);

   /* 11.1 版一路不变：全 0 在 NV12 上是 BT.601 限范围、在 87 上是全范围 RGB，
    * 都不回落。 */
   cs = ResolveColorSpace(0, 0, kColorSpaceVersion11, DxgiNv12);
   CHECK(cs.valid && !cs.type_fallback && cs.matrix == kVlMatrixSmpte170m &&
         cs.range == kVlRangeReduced);
   cs = ResolveColorSpace(0, 0, kColorSpaceVersion11, DxgiB8G8R8A8Unorm);
   CHECK(cs.valid && !cs.type_fallback && cs.matrix == kVlMatrixRgb &&
         cs.range == kVlRangeFull);
}

/* 设源矩形时只拒空与反向：大于枚举器内容描述而在表面内的矩形（1088 行的解码
 * 表面取到 1088）不再在设值时拒绝。 */
static void test_source_rect_set()
{
   CHECK(SourceRectSetVerdict(MakeRect(0, 0, 1920, 1088)) == kRectOk);
   CHECK(SourceRectSetVerdict(MakeRect(0, 0, 4096, 4096)) == kRectOk);
   CHECK(SourceRectSetVerdict(MakeRect(10, 10, 10, 20)) == kRectEmpty);
   CHECK(SourceRectSetVerdict(MakeRect(10, 10, 5, 20)) == kRectInverted);
}

static void test_channel_order()
{
   uint32_t ch[3];
   /* 采样视图交出规范化分量，字节顺序由格式决定，所有 RGB 格式都是 x、y、z。 */
   RgbChannelOrder(DxgiB8G8R8A8Unorm, ch);
   CHECK(ch[0] == kBltChannelX && ch[1] == kBltChannelY && ch[2] == kBltChannelZ);
   RgbChannelOrder(DxgiB8G8R8X8Unorm, ch);
   CHECK(ch[0] == kBltChannelX && ch[1] == kBltChannelY && ch[2] == kBltChannelZ);
   RgbChannelOrder(DxgiR8G8B8A8Unorm, ch);
   CHECK(ch[0] == kBltChannelX && ch[1] == kBltChannelY && ch[2] == kBltChannelZ);
   RgbChannelOrder(DxgiR10G10B10A2Unorm, ch);
   CHECK(ch[0] == kBltChannelX && ch[1] == kBltChannelY && ch[2] == kBltChannelZ);
   RgbChannelOrder(DxgiR16G16B16A16Float, ch);
   CHECK(ch[0] == kBltChannelX && ch[1] == kBltChannelY && ch[2] == kBltChannelZ);

   /* 平面 YUV 与打包格式的三分量来源。 */
   YuvChannels yc = YuvChannelOrder(DxgiNv12);
   CHECK(yc.plane[0] == 0 && yc.channel[0] == kBltChannelX);
   CHECK(yc.plane[1] == 1 && yc.channel[1] == kBltChannelX);
   CHECK(yc.plane[2] == 1 && yc.channel[2] == kBltChannelY);
   yc = YuvChannelOrder(DxgiP010);
   CHECK(yc.plane[0] == 0 && yc.channel[0] == kBltChannelX);
   CHECK(yc.plane[1] == 1 && yc.channel[1] == kBltChannelX);
   CHECK(yc.plane[2] == 1 && yc.channel[2] == kBltChannelY);
   /* AYUV 内存 V、U、Y、A：Y 在 z、U 在 y、V 在 x。 */
   yc = YuvChannelOrder(DxgiAyuv);
   CHECK(yc.plane[0] == 0 && yc.plane[1] == 0 && yc.plane[2] == 0);
   CHECK(yc.channel[0] == kBltChannelZ);
   CHECK(yc.channel[1] == kBltChannelY);
   CHECK(yc.channel[2] == kBltChannelX);
   /* YUY2 取全宽取样别名（R8G8_R8B8）：硬件按 4:2:2 还原色度后返回
    * x=Cr、y=Y、z=Cb（开发板实测，见 YuvChannelOrder 的注释），
    * Y 取 y、U 取 z、V 取 x。 */
   yc = YuvChannelOrder(DxgiYuy2);
   CHECK(yc.plane[0] == 0 && yc.plane[1] == 0 && yc.plane[2] == 0);
   CHECK(yc.channel[0] == kBltChannelY);
   CHECK(yc.channel[1] == kBltChannelZ);
   CHECK(yc.channel[2] == kBltChannelX);
   /* 开发板实测：输入像素 Y=102、Cb=97、Cr=88 的取样结果是 (x,y,z)=
    * (88,102,97)，经通道表取出 (Y,U,V)=(102,97,88)。 */
   yc = YuvChannelOrder(DxgiYuy2);
   const uint32_t sample[3] = { 88, 102, 97 };
   CHECK(sample[yc.channel[0]] == 102);
   CHECK(sample[yc.channel[1]] == 97);
   CHECK(sample[yc.channel[2]] == 88);
   /* RGB 输入三个分量取平面 0 的 x、y、z。 */
   const YuvChannels rc = InputChannelsOf(DxgiB8G8R8A8Unorm);
   CHECK(rc.plane[0] == 0 && rc.plane[1] == 0 && rc.plane[2] == 0);
   CHECK(rc.channel[0] == kBltChannelX && rc.channel[2] == kBltChannelZ);

   /* 输入布局与输出平面数。 */
   CHECK(InputLayoutOf(DxgiNv12) == kBltInputPlanar);
   CHECK(InputLayoutOf(DxgiP010) == kBltInputPlanar);
   CHECK(InputLayoutOf(DxgiYuy2) == kBltInputPacked);
   CHECK(InputLayoutOf(DxgiAyuv) == kBltInputPacked);
   CHECK(InputLayoutOf(DxgiB8G8R8A8Unorm) == kBltInputRgb);
   CHECK(InputLayoutOf(DxgiR16G16B16A16Float) == kBltInputRgb);
   CHECK(InputLayoutOf(9999) == kBltInputNone);
   CHECK(OutputPlaneCount(DxgiNv12) == 2);
   CHECK(OutputPlaneCount(DxgiB8G8R8A8Unorm) == 1);
   CHECK(OutputPlaneCount(DxgiR16G16B16A16Float) == 1);
}

/* 绘制层的四个换算：矩阵系数取哪一侧、色度平面的矩形与矩阵、bob 的取样行
 * 偏移。 */
static void test_draw_helpers(void)
{
   ColorSpace11 zero;
   zero.bits = 0;
   ColorSpace11 bt709;
   bt709.bits = kColorSpace11YcbcrMatrix;

   /* 探针 vdecprobe 的 RGB 转 NV12 一项的取值：输入 B8G8R8A8（格式 87）、
    * 输出 NV12（格式 103），两侧的颜色空间字都是 0（各字段为"未定"）。
    * RGB 一侧的系数是"RGB"，矩阵系数要取输出一侧的 BT.601。 */
   VlColorSpace rgb = MapColorSpace11(zero, DxgiB8G8R8A8Unorm);
   VlColorSpace yuv601 = MapColorSpace11(zero, DxgiNv12);
   VlColorSpace yuv709 = MapColorSpace11(bt709, DxgiNv12);
   CHECK(rgb.valid && !rgb.is_yuv && rgb.matrix == kVlMatrixRgb);
   CHECK(yuv601.valid && yuv601.is_yuv && yuv601.matrix == kVlMatrixSmpte170m);
   CHECK(yuv709.valid && yuv709.matrix == kVlMatrixBt709);
   /* 每一半按自己那一侧取系数：RGB 转 NV12 的编码半取输出一侧的 BT.601 或
    * BT.709，亮度行是 Kr、Kg、Kb 乘限范围的缩放。 */
   const ColorMatrix e601 = EncodeFromFullRgb(yuv601, 8);
   const ColorMatrix e709 = EncodeFromFullRgb(yuv709, 8);
   const float ys = 219.0f / 255.0f;
   CHECK(Near(e601.m[0][0], 0.299f * ys) && Near(e601.m[0][2], 0.114f * ys));
   CHECK(Near(e709.m[0][0], 0.2126f * ys) && Near(e709.m[0][2], 0.0722f * ys));
   CHECK(Near(e601.m[0][3], 16.0f / 255.0f));

   /* 色度平面的矩形。探针的输出是 64×64 整幅；解码内容是 1920×1080。 */
   Rect r = { 0, 0, 64, 64 };
   Rect c = ChromaRect(r);
   CHECK(c.left == 0 && c.top == 0 && c.right == 32 && c.bottom == 32);
   r = { 0, 0, 1920, 1080 };
   c = ChromaRect(r);
   CHECK(c.left == 0 && c.top == 0 && c.right == 960 && c.bottom == 540);
   /* 奇数边界向外取整：左上向下取整，右下向上取整。 */
   r = { 3, 5, 61, 33 };
   c = ChromaRect(r);
   CHECK(c.left == 1 && c.top == 2 && c.right == 31 && c.bottom == 17);
   /* 一个像素宽的矩形在色度平面上仍有一个像素。 */
   r = { 2, 2, 3, 3 };
   c = ChromaRect(r);
   CHECK(c.left == 1 && c.top == 1 && c.right == 2 && c.bottom == 2);
   r = { 0, 0, 0, 0 };
   c = ChromaRect(r);
   CHECK(c.left == 0 && c.top == 0 && c.right == 0 && c.bottom == 0);

   /* 色度平面的矩阵：U、V 两行挪到前两行，各行的四个元素原样。 */
   ColorMatrix m;
   for (int i = 0; i < 3; i++)
      for (int j = 0; j < 4; j++)
         m.m[i][j] = (float)(i * 10 + j);
   ColorMatrix cm = ChromaPlaneMatrix(m);
   for (int j = 0; j < 4; j++) {
      CHECK(cm.m[0][j] == (float)(10 + j));
      CHECK(cm.m[1][j] == (float)(20 + j));
      CHECK(cm.m[2][j] == (float)(20 + j));
   }
   /* 单位阵（YUV 输入画到 NV12 输出）：片段的前两个分量取 U、V。 */
   cm = ChromaPlaneMatrix(IdentityColorMatrix());
   CHECK(cm.m[0][0] == 0.0f && cm.m[0][1] == 1.0f && cm.m[0][2] == 0.0f);
   CHECK(cm.m[1][0] == 0.0f && cm.m[1][1] == 0.0f && cm.m[1][2] == 1.0f);
   CHECK(cm.m[0][3] == 0.0f && cm.m[1][3] == 0.0f);

   /* 源矩形的取样坐标。解码表面：1920×1080 的内容放在 1920×1088 的纹理里
    * （带 BIND_DECODER 的纹理按 16 行对齐），整幅源的下边落在 1080/1088，
    * 不是 1.0。 */
   Rect full;
   full.left = 0; full.top = 0; full.right = 1920; full.bottom = 1080;
   SampleRect sr = NormalizeSourceRect(full, 1920, 1088);
   CHECK(sr.valid);
   CHECK(sr.left == 0.0f && sr.top == 0.0f && sr.right == 1.0f);
   CHECK(sr.bottom == 1080.0f / 1088.0f);
   CHECK(sr.bottom < 1.0f);
   /* 不对齐的纹理（非解码表面、RGB 输入）：整幅源就是 [0, 1]。 */
   sr = NormalizeSourceRect(full, 1920, 1080);
   CHECK(sr.valid && sr.right == 1.0f && sr.bottom == 1.0f);
   /* 探针 vdecprobe 的 64×64 输入与它的源矩形一项（16,16)-(48,48)。 */
   Rect part;
   part.left = 16; part.top = 16; part.right = 48; part.bottom = 48;
   sr = NormalizeSourceRect(part, 64, 64);
   CHECK(sr.valid && sr.left == 0.25f && sr.top == 0.25f);
   CHECK(sr.right == 0.75f && sr.bottom == 0.75f);

   /* 开发板实测两层合成（枚举器 256×256，第 0 路 256×256 NV12 整幅，第 1 路
    * 64×64 B8G8R8A8 显式给源矩形 (0,0)-(64,64) 并放大 2 倍到目标矩形
    * (32,32)-(160,160) 或 (36,36)-(164,164)）：第 1 路的归一化取样坐标以该路
    * 纹理自身的 64×64 为分母得 [0,1]×[0,1]，不用枚举器的 256×256；输出块中心
    * 在第 1 路目标矩形内相对起点偏移 +8.5 像素处对应的纹素坐标为 3.75，落在
    * 第 1 路 (0,0) 号 8×8 色块内部，与 CPU 参照的源坐标 (4,4) 同属一块。 */
   const LayerPlan l0 = PlanLayer(true, MakeRect(0, 0, 256, 256), 256, 256,
                                  true, MakeRect(0, 0, 256, 256), 256, 256,
                                  false, kRotationIdentity, false, false, false);
   const SampleRect sr0 = NormalizeSourceRect(l0.src, 256, 256);
   CHECK(l0.valid && l0.draw && sr0.valid);
   CHECK(sr0.left == 0.0f && sr0.top == 0.0f && sr0.right == 1.0f && sr0.bottom == 1.0f);

   const LayerPlan l1 = PlanLayer(true, MakeRect(0, 0, 64, 64), 64, 64,
                                  true, MakeRect(36, 36, 164, 164), 256, 256,
                                  false, kRotationIdentity, false, false, false);
   const SampleRect sr1 = NormalizeSourceRect(l1.src, 64, 64);
   CHECK(l1.valid && l1.draw && sr1.valid);
   CHECK(sr1.left == 0.0f && sr1.top == 0.0f && sr1.right == 1.0f && sr1.bottom == 1.0f);
   const float u1 = sr1.left + (sr1.right - sr1.left) * ((44.5f - (float)l1.dst.left) /
                                                         (float)(l1.dst.right - l1.dst.left));
   const float fx1 = u1 * 64.0f - 0.5f;
   CHECK(fx1 == 3.75f);
   CHECK((uint32_t)fx1 / 8u == 4u / 8u);
   /* 镜像把源矩形的两端对调，取样坐标随之对调。 */
   Rect flipped;
   flipped.left = 1920; flipped.top = 1080; flipped.right = 0; flipped.bottom = 0;
   sr = NormalizeSourceRect(flipped, 1920, 1088);
   CHECK(sr.valid && sr.left == 1.0f && sr.right == 0.0f);
   CHECK(sr.top == 1080.0f / 1088.0f && sr.bottom == 0.0f);
   /* 纹理宽或高为 0：不可用，四个坐标为 0。 */
   sr = NormalizeSourceRect(full, 0, 1088);
   CHECK(!sr.valid && sr.right == 0.0f && sr.bottom == 0.0f);
   sr = NormalizeSourceRect(full, 1920, 0);
   CHECK(!sr.valid);
}

/* 一个平面在输出第 y 行（共 out_rows 行，整幅源画满）处按场取到的两行。
 * 整幅源的下边是 content_rows / plane_rows，与绘制层的取样坐标相同。 */
static BobRows bob_rows_for_output(uint32_t y, uint32_t out_rows,
                                   uint32_t plane_rows, uint32_t content_rows,
                                   uint32_t field)
{
   const float v = ((float)y + 0.5f) / (float)out_rows *
                   ((float)content_rows / (float)plane_rows);
   return BobRowsAt(v, (float)plane_rows, (float)content_rows, field);
}

/* 输出的每一行取到的两行都属于所选的一场，都在有内容的行里，权重在
 * [0, 1) 内。 */
static void check_bob_plane(uint32_t out_rows, uint32_t plane_rows,
                            uint32_t content_rows)
{
   for (uint32_t field = 0; field < 2; field++) {
      for (uint32_t y = 0; y < out_rows; y++) {
         const BobRows r =
            bob_rows_for_output(y, out_rows, plane_rows, content_rows, field);
         CHECK((r.row0 & 1u) == field && (r.row1 & 1u) == field);
         CHECK(r.row0 < content_rows && r.row1 < content_rows);
         CHECK(r.row1 == r.row0 || r.row1 == r.row0 + 2u);
         CHECK(r.weight >= 0.0f && r.weight < 1.0f);
      }
   }
}

static void test_bob_rows()
{
   /* 场号：顶场 0，底场 1；不按场取样与枚举外的值按 0。 */
   CHECK(BobField(kBltDeinterlaceBobTop) == 0u);
   CHECK(BobField(kBltDeinterlaceBobBottom) == 1u);
   CHECK(BobField(kBltDeinterlaceNone) == 0u);
   CHECK(BobField(1) == 0u);

   /* 一场最后一行的序号。64 行：顶场到第 62 行，底场到第 63 行，序号都是
    * 31。1080 行内容：顶场 1078、底场 1079，序号 539；它的色度 540 行：顶场
    * 538、底场 539，序号 269。 */
   CHECK(BobLastIndex(64.0f, 0.0f) == 31.0f);
   CHECK(BobLastIndex(64.0f, 1.0f) == 31.0f);
   CHECK(BobLastIndex(1080.0f, 0.0f) == 539.0f);
   CHECK(BobLastIndex(1080.0f, 1.0f) == 539.0f);
   CHECK(BobLastIndex(540.0f, 0.0f) == 269.0f);
   CHECK(BobLastIndex(540.0f, 1.0f) == 269.0f);
   /* 行数是奇数：5 行的顶场是 0、2、4，底场是 1、3。 */
   CHECK(BobLastIndex(5.0f, 0.0f) == 2.0f);
   CHECK(BobLastIndex(5.0f, 1.0f) == 1.0f);
   /* 只有 1 行：底场一行也没有，回 0。0 行同样回 0。 */
   CHECK(BobLastIndex(1.0f, 0.0f) == 0.0f);
   CHECK(BobLastIndex(1.0f, 1.0f) == 0.0f);
   CHECK(BobLastIndex(0.0f, 0.0f) == 0.0f);
   /* 行数经插值传给着色器时差一个最低位，取整不变。 */
   CHECK(BobLastIndex(nextafterf(1080.0f, 0.0f), 1.0f) == 539.0f);
   CHECK(BobLastIndex(nextafterf(1080.0f, 2000.0f), 0.0f) == 539.0f);
   CHECK(BobLastIndex(nextafterf(540.0f, 0.0f), 1.0f) == 269.0f);

   /* 探针 vdecprobe 的 vp_deint_bob：64×64 的 NV12 一比一画到 64×64。图样
    * 8 行一条带，带 b 的偶数行（顶场）是第 2b 号颜色，奇数行（底场）是第
    * 2b+1 号颜色；色度第 c 行属于第 c & 1 场，对应的带是 c / 4。探针取每条
    * 带的第 4 行（带中心）。这一行取到的亮度行与色度行都要在同一条带、
    * 同一场里，输出才是那一场的纯色。 */
   for (uint32_t field = 0; field < 2; field++) {
      for (uint32_t y = 4; y < 64; y += 8) {
         const uint32_t band = y / 8u;
         const BobRows luma = bob_rows_for_output(y, 64, 64, 64, field);
         CHECK((luma.row0 & 1u) == field && (luma.row1 & 1u) == field);
         CHECK(luma.row0 / 8u == band && luma.row1 / 8u == band);
         const BobRows chroma = bob_rows_for_output(y, 64, 32, 32, field);
         CHECK((chroma.row0 & 1u) == field && (chroma.row1 & 1u) == field);
         CHECK(chroma.row0 / 4u == band && chroma.row1 / 4u == band);
      }
   }
   /* 同一例的逐值：第 4 行的中心是帧行坐标 4.5。顶场的第 4 行中心正在此处，
    * 只取这一行；底场取上下的第 3、5 行各一半。 */
   BobRows r = bob_rows_for_output(4, 64, 64, 64, 0);
   CHECK(r.row0 == 4u && r.weight == 0.0f);
   r = bob_rows_for_output(4, 64, 64, 64, 1);
   CHECK(r.row0 == 3u && r.row1 == 5u && r.weight == 0.5f);
   /* 色度平面的同一点是行坐标 2.25：顶场取第 0、2 行，底场取第 1、3 行。 */
   r = bob_rows_for_output(4, 64, 32, 32, 0);
   CHECK(r.row0 == 0u && r.row1 == 2u && fabsf(r.weight - 0.875f) < 1e-5f);
   r = bob_rows_for_output(4, 64, 32, 32, 1);
   CHECK(r.row0 == 1u && r.row1 == 3u && fabsf(r.weight - 0.375f) < 1e-5f);
   /* 画面的上边：底场的第一行是第 1 行，它上面没有同场的行，两行都取它。
    * 顶场在第 0 行的上半行同样只取第 0 行。 */
   r = bob_rows_for_output(0, 64, 64, 64, 1);
   CHECK(r.row0 == 1u && r.row1 == 1u);
   r = BobRowsAt(0.0f, 64.0f, 64.0f, 0);
   CHECK(r.row0 == 0u && r.row1 == 0u);
   /* 画面的下边：顶场的最后一行是第 62 行，最后一行输出两行都取它。 */
   r = bob_rows_for_output(63, 64, 64, 64, 0);
   CHECK(r.row0 == 62u && r.row1 == 62u);
   r = bob_rows_for_output(63, 64, 64, 64, 1);
   CHECK(r.row0 == 63u && r.row1 == 63u);

   /* 逐行扫一遍：一比一、放大 2 倍、缩小到一半，亮度与色度两个平面。 */
   check_bob_plane(64, 64, 64);
   check_bob_plane(64, 32, 32);
   check_bob_plane(128, 64, 64);
   check_bob_plane(128, 32, 32);
   check_bob_plane(32, 64, 64);

   /* 解码表面：1920×1080 的内容放在 1088 行的纹理里，色度平面 544 行里有
    * 540 行内容。对齐出来的行（1080～1087、540～543）一行也不取。 */
   check_bob_plane(1080, 1088, 1080);
   check_bob_plane(1080, 544, 540);
   check_bob_plane(2160, 1088, 1080);
   check_bob_plane(2160, 544, 540);
   /* 最后一行输出：顶场停在第 1078 行，底场停在第 1079 行；色度是 538、539。 */
   r = bob_rows_for_output(1079, 1080, 1088, 1080, 0);
   CHECK(r.row0 == 1078u && r.row1 == 1078u);
   r = bob_rows_for_output(1079, 1080, 1088, 1080, 1);
   CHECK(r.row0 == 1079u && r.row1 == 1079u);
   r = bob_rows_for_output(1079, 1080, 544, 540, 0);
   CHECK(r.row0 == 538u && r.row1 == 538u);
   r = bob_rows_for_output(1079, 1080, 544, 540, 1);
   CHECK(r.row0 == 539u && r.row1 == 539u);
   /* 不对齐的纹理（1080 行的 RGB 或 YUY2 输入）：纹理行数等于内容行数。 */
   check_bob_plane(1080, 1080, 1080);
   r = bob_rows_for_output(540, 1080, 1080, 1080, 0);
   CHECK(r.row0 == 540u && r.weight == 0.0f);
   r = bob_rows_for_output(540, 1080, 1080, 1080, 1);
   CHECK(r.row0 == 539u && r.row1 == 541u && r.weight == 0.5f);

   /* 色度的取样参数。NV12、P010 的色度平面是半高；11.1 版颜色空间与 2.0 的
    * _LEFT_ 一类是水平左、垂直居中，色度向右补四分之一个色度纹素，按纹理
    * 坐标是 0.5 / 宽。 */
   const uint32_t left_center = kVlSitingHorizontalLeft | kVlSitingVerticalCenter;
   ChromaSampling cs = ChromaSamplingOf(DxgiNv12, left_center, 1920, 1088);
   CHECK(cs.rows_scale == 0.5f && cs.du == 0.5f / 1920.0f && cs.dv == 0.0f);
   cs = ChromaSamplingOf(DxgiP010, left_center, 64, 64);
   CHECK(cs.rows_scale == 0.5f && cs.du == 0.5f / 64.0f && cs.dv == 0.0f);
   /* 探针的 64×64 输入里亮度第 4 列的中心是 4.5 / 64；加上偏移后在 32 宽的
    * 色度平面上是 2.5，正是色度第 2 个样本的中心（它与亮度第 4 列重合）。 */
   CHECK(fabsf((4.5f / 64.0f + cs.du) * 32.0f - 2.5f) < 1e-5f);
   /* _TOPLEFT_：两个方向都补。 */
   cs = ChromaSamplingOf(DxgiNv12, kVlSitingHorizontalLeft | kVlSitingVerticalTop,
                         1920, 1088);
   CHECK(cs.du == 0.5f / 1920.0f && cs.dv == 0.5f / 1088.0f);
   /* 图像采样（两个方向都居中）与未指定（0）：不偏移，仍是半高。 */
   cs = ChromaSamplingOf(DxgiNv12,
                         kVlSitingHorizontalCenter | kVlSitingVerticalCenter,
                         1920, 1088);
   CHECK(cs.rows_scale == 0.5f && cs.du == 0.0f && cs.dv == 0.0f);
   cs = ChromaSamplingOf(DxgiNv12, kVlSitingNone, 1920, 1088);
   CHECK(cs.rows_scale == 0.5f && cs.du == 0.0f && cs.dv == 0.0f);
   /* 三个分量同在一个平面的格式：不偏移，行数之比为 1。 */
   static const uint32_t one_plane[] = {
      DxgiYuy2, DxgiAyuv, DxgiB8G8R8A8Unorm, DxgiB8G8R8X8Unorm,
      DxgiR8G8B8A8Unorm, DxgiR10G10B10A2Unorm, DxgiR16G16B16A16Float
   };
   for (size_t i = 0; i < sizeof(one_plane) / sizeof(one_plane[0]); i++) {
      cs = ChromaSamplingOf(one_plane[i], left_center, 1920, 1080);
      CHECK(cs.rows_scale == 1.0f && cs.du == 0.0f && cs.dv == 0.0f);
   }
   /* 纹理宽高为 0：不偏移（入口在此之前已按原因拒绝）。 */
   cs = ChromaSamplingOf(DxgiNv12, kVlSitingHorizontalLeft | kVlSitingVerticalTop,
                         0, 0);
   CHECK(cs.du == 0.0f && cs.dv == 0.0f);
}

/* ------------------------------------------------------------------ */
/* 四种组合：YUY2、AYUV、RGB 输入画到 RGB 输出，RGB 输入画到 NV12 输出 */
/* ------------------------------------------------------------------ */

/* 一种组合的输入。取值是开发板实测的调用：探针建 64x64 的输入与输出，
 * 逐行，每一路显式设目标矩形 0,0,64,64，不设源矩形、旋转与镜像；YCbCr 一侧
 * 的 11.1 版颜色空间是 0x10（BT.601、Nominal_Range 1），RGB 一侧是 0。
 * plane_width 是第一个平面的纹素数，由格式的平面构成得出（YUY2 的平面宽
 * 是输入宽的一半），开发板日志里没有这个读数。 */
struct Combo {
   const char *name;
   uint32_t    in_format;
   uint32_t    out_format;
   uint32_t    plane_width;
   uint32_t    in_color_space;
   uint32_t    out_color_space;
};

static const Combo kCombos[] = {
   { "vp_yuy2_in",  DxgiYuy2,          DxgiB8G8R8A8Unorm, 64, 0x10, 0x00 },
   { "vp_ayuv_in",  DxgiAyuv,          DxgiB8G8R8A8Unorm, 64, 0x10, 0x00 },
   { "vp_rgb_in",   DxgiB8G8R8A8Unorm, DxgiB8G8R8A8Unorm, 64, 0x00, 0x00 },
   { "vp_nv12_out", DxgiB8G8R8A8Unorm, DxgiNv12,          64, 0x00, 0x10 },
};

/* 采样视图交出的分量在内存里的字节序号。AYUV 的平面是 R8G8B8A8，分量 x、y、
 * z、w 依次是第 0～3 字节；B8G8R8A8 的规范化分量 R、G、B、A 是第 2、1、0、3
 * 字节；YUY2 的全宽取样别名（R8G8_R8B8，panfrost 按 YUYV8 做 4:2:2 还原）在
 * 一对像素的偶数像素上开发板实测返回 x=Cr、y=Y、z=Cb：x 是第 3 字节（V）、
 * y 是第 0 字节（Y0）、z 是第 1 字节（U）。 */
static uint32_t texel_byte(uint32_t in_format, uint32_t channel)
{
   if (in_format == DxgiB8G8R8A8Unorm) {
      static const uint32_t bgra[4] = { 2, 1, 0, 3 };
      return bgra[channel];
   }
   if (in_format == DxgiYuy2) {
      static const uint32_t yuyv[3] = { 3, 0, 1 };
      return yuyv[channel];
   }
   return channel;
}

/* 按探针排初始数据的字节顺序写一个纹素，再按绘制层选的通道取回三个分量。
 * c0、c1、c2 是这一格式的三个分量（Y、U、V 或 R、G、B）。 */
static void check_combo_channels(const Combo &c)
{
   const uint8_t c0 = 0x51, c1 = 0x5a, c2 = 0xf0, other = 0x33;
   uint8_t texel[4] = { other, other, other, other };
   switch (c.in_format) {
   case DxgiYuy2:   /* Y0、U、Y1、V */
      texel[0] = c0; texel[1] = c1; texel[2] = 0x52; texel[3] = c2;
      break;
   case DxgiAyuv:   /* V、U、Y、A */
      texel[0] = c2; texel[1] = c1; texel[2] = c0; texel[3] = 255;
      break;
   default:         /* B、G、R、A */
      texel[0] = c2; texel[1] = c1; texel[2] = c0; texel[3] = 255;
      break;
   }

   YuvChannels ch = YuvChannelOrder(c.in_format);
   if (InputLayoutOf(c.in_format) == kBltInputRgb)
      RgbChannelOrder(c.in_format, ch.channel);
   /* 三个分量都取自平面 0：这三种输入只有一个平面。 */
   CHECK(ch.plane[0] == 0 && ch.plane[1] == 0 && ch.plane[2] == 0);
   CHECK(texel[texel_byte(c.in_format, ch.channel[0])] == c0);
   CHECK(texel[texel_byte(c.in_format, ch.channel[1])] == c1);
   CHECK(texel[texel_byte(c.in_format, ch.channel[2])] == c2);
}

static void test_four_combinations()
{
   const uint32_t W = 64, H = 64;
   const Rect none = ZeroRect();
   const Rect whole = MakeRect(0, 0, (int32_t)W, (int32_t)H);

   for (unsigned n = 0; n < sizeof kCombos / sizeof kCombos[0]; n++) {
      const Combo &c = kCombos[n];
      const bool out_yuv = c.out_format == DxgiNv12;

      /* 入口的格式判定：四种组合的输入与输出都在表里，布局是打包或 RGB，
       * 输入一个平面。 */
      CHECK(InputLayoutOf(c.in_format) != kBltInputNone);
      CHECK(InputLayoutOf(c.in_format) != kBltInputPlanar);
      CHECK((FormatSupportBits(c.in_format) & kFormatInput) != 0);
      CHECK((FormatSupportBits(c.out_format) & kFormatOutput) != 0);
      CHECK(OutputPlaneCount(c.out_format) == (out_yuv ? 2u : 1u));

      /* 颜色空间的类型与所在侧的格式相符，不被拒绝。探针只经 11.1 版接口设
       * 颜色空间（最后设的版本是 11.1）。 */
      const VlColorSpace in_map = ResolveColorSpace(c.in_color_space, 0,
                                                    kColorSpaceVersion11,
                                                    c.in_format);
      const VlColorSpace out_map = ResolveColorSpace(c.out_color_space, 0,
                                                     kColorSpaceVersion11,
                                                     c.out_format);
      CHECK(in_map.valid && in_map.is_yuv == FormatIsYuv(c.in_format));
      CHECK(out_map.valid && out_map.is_yuv == FormatIsYuv(c.out_format));
      /* YUV 一侧的矩阵系数是 BT.601（颜色空间字的 YCbCr_Matrix 位为 0）。 */
      if (FormatIsYuv(c.in_format))
         CHECK(in_map.matrix == kVlMatrixSmpte170m);
      if (out_yuv)
         CHECK(out_map.matrix == kVlMatrixSmpte170m);
      if (FormatIsYuv(c.in_format))
         CHECK(in_map.range == kVlRangeReduced);
      else
         CHECK(in_map.range == kVlRangeFull);

      /* 几何：整幅源画满整幅输出，要画。 */
      const LayerPlan geom = PlanLayer(false, none, W, H, true, whole, W, H,
                                       false, kRotationIdentity, false, false,
                                       false);
      CHECK(geom.valid && geom.draw);
      CHECK(geom.src.left == 0 && geom.src.right == (int32_t)W);
      CHECK(geom.dst.right == (int32_t)W && geom.dst.bottom == (int32_t)H);

      /* 取样坐标：分母是被采样纹理第一个平面的宽高（YUY2 的全宽取样别名一个
       * 纹素一个像素），整幅源正好是 0～1。 */
      CHECK(c.plane_width == W);
      const SampleRect sr = NormalizeSourceRect(geom.src, c.plane_width, H);
      CHECK(sr.valid);
      CHECK(sr.left == 0.0f && sr.top == 0.0f);
      CHECK(sr.right == 1.0f && sr.bottom == 1.0f);

      /* 每个 8x8 图样块的中心像素取样落在这个块自己的纹素上：线性过滤用到
       * 的两个纹素（中心左右各一）都在块内。 */
      for (uint32_t block = 0; block < W / 8; block++) {
         const float x = (float)(block * 8 + 4) + 0.5f;
         const float u = sr.left + (sr.right - sr.left) * x / (float)W;
         const float t = u * (float)c.plane_width - 0.5f;
         const uint32_t first_px = (uint32_t)floorf(t);
         const uint32_t last_px = (uint32_t)floorf(t) + 1;
         CHECK(first_px / 8 == block);
         CHECK(last_px / 8 == block);
      }

      /* 三个分量取自纹素的哪几个字节。 */
      check_combo_channels(c);

      /* 着色器：逐行输入用逐行的图层着色器，色度不偏移。 */
      const DeinterlacePlan deint =
         ResolveDeinterlace(kFrameFormatProgressive, 0, 0);
      CHECK(deint.valid && !deint.interlaced);
      CHECK(LayerShaderOf(deint.interlaced) == kLayerShaderFrame);
      const ChromaSampling chroma =
         ChromaSamplingOf(c.in_format, in_map.siting, c.plane_width, H);
      CHECK(chroma.du == 0.0f && chroma.dv == 0.0f);
      CHECK(chroma.rows_scale == 1.0f);

      /* alpha 填充：应用没有设过，缺省 OPAQUE（开发板实测 value=0
       * stream=0）。NV12 输出上不算"未生效"。 */
      State st;
      InitState(&st);
      const AlphaPlan plan = ResolveAlphaFill(st.output, st.streams);
      CHECK(plan.valid && plan.write_alpha && plan.alpha == 1.0f);
      CHECK(!AlphaFillNotApplied(plan, !out_yuv));
   }

   /* 取样纹理没有尺寸时 NormalizeSourceRect 无效，逐层准备按原因拒绝。 */
   CHECK(!NormalizeSourceRect(whole, 0, 0).valid);

   /* 着色器只有两个，只看是不是隔行。 */
   CHECK(LayerShaderOf(false) == kLayerShaderFrame);
   CHECK(LayerShaderOf(true) == kLayerShaderBob);
   /* NV12、P010 逐行输入带色度偏移时仍是逐行的着色器，偏移不为 0。 */
   ColorSpace11 yuv_cs;
   yuv_cs.bits = 0x10;
   const VlColorSpace nv12_map = MapColorSpace11(yuv_cs, DxgiNv12);
   const ChromaSampling nv12_chroma =
      ChromaSamplingOf(DxgiNv12, nv12_map.siting, 64, 64);
   CHECK(nv12_chroma.du == 0.5f / 64.0f && nv12_chroma.dv == 0.0f);

   /* NV12 输出的两趟：色度平面的矩形是半宽半高，矩阵的 U、V 两行挪到前
    * 两行。 */
   const Rect chroma_rect = ChromaRect(whole);
   CHECK(chroma_rect.left == 0 && chroma_rect.top == 0);
   CHECK(chroma_rect.right == 32 && chroma_rect.bottom == 32);
   ColorMatrix m;
   for (int i = 0; i < 3; i++)
      for (int j = 0; j < 4; j++)
         m.m[i][j] = (float)(i * 10 + j);
   const ColorMatrix cm = ChromaPlaneMatrix(m);
   for (int j = 0; j < 4; j++) {
      CHECK(cm.m[0][j] == m.m[1][j]);
      CHECK(cm.m[1][j] == m.m[2][j]);
   }

   /* alpha 填充在没有 alpha 通道的输出上：只有要写小于 1.0 的 alpha 才算
    * 未生效。四种模式各一组，另加有 alpha 通道的输出与无效的计划。 */
   State st;
   InitState(&st);
   AlphaPlan plan = ResolveAlphaFill(st.output, st.streams);
   CHECK(!AlphaFillNotApplied(plan, false));            /* OPAQUE */
   st.output.alpha_fill_mode = kAlphaFillBackground;
   plan = ResolveAlphaFill(st.output, st.streams);
   CHECK(!AlphaFillNotApplied(plan, false));            /* 背景色未设置，1.0 */
   st.output.background_valid = true;
   st.output.background_color.a = 0.5f;
   plan = ResolveAlphaFill(st.output, st.streams);
   CHECK(AlphaFillNotApplied(plan, false));             /* 背景 alpha 0.5 */
   CHECK(!AlphaFillNotApplied(plan, true));             /* 输出有 alpha 通道 */
   st.output.background_color.a = 1.0f;
   plan = ResolveAlphaFill(st.output, st.streams);
   CHECK(!AlphaFillNotApplied(plan, false));
   st.output.alpha_fill_mode = kAlphaFillDestination;
   plan = ResolveAlphaFill(st.output, st.streams);
   CHECK(!AlphaFillNotApplied(plan, false));            /* 不写 alpha */
   st.output.alpha_fill_mode = kAlphaFillSourceStream;
   st.output.alpha_fill_stream = 0;
   plan = ResolveAlphaFill(st.output, st.streams);
   CHECK(!AlphaFillNotApplied(plan, false));            /* 流未启用平面 alpha */
   st.streams[0].alpha_enable = true;
   st.streams[0].alpha = 0.25f;
   plan = ResolveAlphaFill(st.output, st.streams);
   CHECK(!AlphaFillNotApplied(plan, false));            /* 平面 alpha 不参与 */
   st.output.alpha_fill_stream = (uint32_t)kMaxStreams;
   plan = ResolveAlphaFill(st.output, st.streams);
   CHECK(!plan.valid && !AlphaFillNotApplied(plan, false));
}

/* 视频视图的派生对象只在平面身份变化时重建。临时对象建成功后才能放旧的；
 * 空身份与创建失败都不能把旧对象换出去。 */
static void test_view_derived_refresh()
{
   struct Derived {
      int serial;
   };
   int a, b, c;
   ViewResourceIdentity identity = {{ &a, &b }};
   ViewResourceIdentity current = identity;
   Derived cached = { 7 };
   int builds = 0;
   int releases = 0;
   int released_serial = -1;
   auto build = [&](Derived *next) {
      ++builds;
      next->serial = 40 + builds;
      return true;
   };
   auto release = [&](Derived *old) {
      ++releases;
      released_serial = old->serial;
   };

   CHECK(RefreshViewDerived(current, &identity, &cached, build, release) ==
         kViewDerivedUnchanged);
   CHECK(builds == 0 && releases == 0 && cached.serial == 7);

   /* 第二个平面变化也必须重建；旧对象只在新建成功后释放一次。 */
   current.plane[1] = &c;
   CHECK(RefreshViewDerived(current, &identity, &cached, build, release) ==
         kViewDerivedRebuilt);
   CHECK(builds == 1 && releases == 1 && released_serial == 7);
   CHECK(cached.serial == 41);
   CHECK(identity.plane[0] == &a && identity.plane[1] == &c);

   const ViewResourceIdentity detached = {};
   CHECK(RefreshViewDerived(detached, &identity, &cached, build, release) ==
         kViewDerivedError);
   CHECK(builds == 1 && releases == 1 && cached.serial == 41);

   current.plane[0] = &b;
   auto fail_build = [&](Derived *next) {
      (void)next;
      ++builds;
      return false;
   };
   CHECK(RefreshViewDerived(current, &identity, &cached, fail_build, release) ==
         kViewDerivedError);
   CHECK(builds == 2 && releases == 1 && cached.serial == 41);
   CHECK(identity.plane[0] == &a && identity.plane[1] == &c);
}

/* ------------------------------------------------------------------ */
/* IEP2：能力两项与去隔行判定 */
/* ------------------------------------------------------------------ */

static bool
CapsEqual(const Caps &a, const Caps &b)
{
   return a.device_caps == b.device_caps && a.feature_caps == b.feature_caps &&
          a.filter_caps == b.filter_caps &&
          a.input_format_caps == b.input_format_caps &&
          a.auto_stream_caps == b.auto_stream_caps && a.stereo_caps == b.stereo_caps &&
          a.rate_conversion_caps_count == b.rate_conversion_caps_count &&
          a.max_input_streams == b.max_input_streams &&
          a.max_stream_states == b.max_stream_states;
}

static bool
RateCapsEqual(const RateConversionCaps &a, const RateConversionCaps &b)
{
   return a.past_frames == b.past_frames && a.future_frames == b.future_frames &&
          a.conversion_caps == b.conversion_caps &&
          a.itelecine_caps == b.itelecine_caps &&
          a.custom_rate_count == b.custom_rate_count;
}

static bool
PlanEqual(const DeinterlacePlan &a, const DeinterlacePlan &b)
{
   return a.valid == b.valid && a.status == b.status && a.mode == b.mode &&
          a.interlaced == b.interlaced;
}

static DeinterlaceHwRequest
HwRequest(uint32_t kind, uint32_t frame_format, uint32_t output_index,
          uint32_t past_frames, uint32_t future_frames, uint32_t input_format,
          uint32_t width, uint32_t height, bool hw_available)
{
   DeinterlaceHwRequest r;
   memset(&r, 0, sizeof(r));
   r.kind = kind;
   r.frame_format = frame_format;
   r.output_index = output_index;
   r.past_frames = past_frames;
   r.future_frames = future_frames;
   r.input_format = input_format;
   r.width = width;
   r.height = height;
   r.hw_available = hw_available;
   return r;
}

/* 能力：没有 IEP2 时与起点逐字段相同，有 IEP2 时多一项。速率转换第 0 项是自适应
 * （过去 1、将来 1、bob | 自适应 | 运动补偿 = 0xE），第 1 项是起点的 bob 项。 */
static void
test_caps_for_rate_at()
{
   const Caps base = GetCaps();
   const Caps nohw = GetCapsFor(false);
   const Caps hw = GetCapsFor(true);

   CHECK(CapsEqual(nohw, base));
   CHECK(hw.device_caps == base.device_caps);
   CHECK(hw.feature_caps == base.feature_caps);
   CHECK(hw.filter_caps == base.filter_caps);
   CHECK(hw.input_format_caps == base.input_format_caps);
   CHECK(hw.auto_stream_caps == base.auto_stream_caps);
   CHECK(hw.stereo_caps == base.stereo_caps);
   CHECK(hw.rate_conversion_caps_count == 2);
   CHECK(base.rate_conversion_caps_count == 1);
   CHECK(hw.max_input_streams == base.max_input_streams);
   CHECK(hw.max_stream_states == base.max_stream_states);

   RateConversionCaps r;
   const RateConversionCaps bob = GetRateConversionCaps();
   CHECK(GetRateConversionCapsAt(0, false, &r));
   CHECK(RateCapsEqual(r, bob));
   CHECK(!GetRateConversionCapsAt(1, false, &r));
   CHECK(r.past_frames == 0 && r.future_frames == 0 && r.conversion_caps == 0);
   CHECK(GetRateConversionCapsAt(0, true, &r));
   CHECK(r.past_frames == 1);
   CHECK(r.future_frames == 1);
   CHECK(r.conversion_caps ==
         (kConversionBob | kConversionAdaptive | kConversionMotionCompensation));
   CHECK(r.conversion_caps == 0xE);
   CHECK(r.itelecine_caps == 0 && r.custom_rate_count == 0);
   CHECK(GetRateConversionCapsAt(1, true, &r));
   CHECK(RateCapsEqual(r, bob));
   CHECK(!GetRateConversionCapsAt(2, true, &r));
   CHECK(r.past_frames == 0 && r.future_frames == 0 && r.conversion_caps == 0);
   CHECK(!GetRateConversionCapsAt(0, true, 0));

   CHECK(RateConversionKindAt(0, true) == kRateKindAdaptive);
   CHECK(RateConversionKindAt(1, true) == kRateKindBob);
   CHECK(RateConversionKindAt(0, false) == kRateKindBob);
   CHECK(RateConversionKindAt(1, false) == kRateKindBob);
}

/* 去隔行判定：bob 项建的处理器与起点逐字段相同；自适应项的拒绝、逐行不处理、
 * 六种退回 bob 的原因、IEP2 的取场与场序、尺寸上界。 */
static void
test_deinterlace_hw()
{
   CHECK(strcmp(DeinterlaceFallbackText(kFallbackNone), "none") == 0);
   CHECK(strcmp(DeinterlaceFallbackText(kFallbackRefsMissing), "refs-missing") == 0);
   CHECK(strcmp(DeinterlaceFallbackText(kFallbackHwUnavailable), "hw-unavailable") == 0);
   CHECK(strcmp(DeinterlaceFallbackText(kFallbackFormat), "format") == 0);
   CHECK(strcmp(DeinterlaceFallbackText(kFallbackSize), "size") == 0);

   /* bob 项建：十二组（三种帧格式 × 输出帧号 0、1 × 参考帧 0、2），base 与起点
    * ResolveDeinterlace 逐字段相同（给了参考帧就拒绝），use_iep2 总为假。 */
   {
      const uint32_t formats[3] = { kFrameFormatProgressive,
                                    kFrameFormatInterlacedTopFieldFirst,
                                    kFrameFormatInterlacedBottomFieldFirst };
      for (int f = 0; f < 3; ++f) {
         for (uint32_t oi = 0; oi <= 1; ++oi) {
            for (uint32_t refs = 0; refs <= 2; refs += 2) {
               const DeinterlaceHwRequest r =
                  HwRequest((uint32_t)kRateKindBob, formats[f], oi, refs, 0,
                            (uint32_t)DxgiNv12, 1920, 1080, true);
               const DeinterlaceHwPlan p = ResolveDeinterlaceHw(r);

               CHECK(PlanEqual(p.base, ResolveDeinterlace(formats[f], oi, refs)));
               CHECK(!p.use_iep2);
               CHECK(p.fallback == kFallbackNone);
               CHECK(p.field_order == 0 && p.use_dst == 0 && p.past_index == 0 &&
                     p.future_index == 0);
            }
         }
      }
   }

   /* 自适应逐行：不处理、不拒绝（给了参考帧也不拒绝）。 */
   {
      const DeinterlaceHwRequest r =
         HwRequest((uint32_t)kRateKindAdaptive, kFrameFormatProgressive, 0, 1, 1,
                   (uint32_t)DxgiNv12, 1920, 1080, true);
      const DeinterlaceHwPlan p = ResolveDeinterlaceHw(r);

      CHECK(p.base.valid && p.base.status == kDeinterlaceOk);
      CHECK(!p.base.interlaced && p.base.mode == kBltDeinterlaceNone);
      CHECK(!p.use_iep2 && p.fallback == kFallbackNone);
   }

   /* 自适应拒绝：帧格式 3、输出帧号 2、逐行而输出帧号 1。 */
   {
      const DeinterlaceHwRequest r1 =
         HwRequest((uint32_t)kRateKindAdaptive, 3, 0, 1, 1,
                   (uint32_t)DxgiNv12, 1920, 1080, true);
      const DeinterlaceHwPlan p1 = ResolveDeinterlaceHw(r1);

      CHECK(!p1.base.valid && p1.base.status == kDeinterlaceBadFrameFormat);
      CHECK(!p1.use_iep2 && p1.fallback == kFallbackNone);
      const DeinterlaceHwRequest r2 =
         HwRequest((uint32_t)kRateKindAdaptive, kFrameFormatInterlacedTopFieldFirst,
                   2, 1, 1, (uint32_t)DxgiNv12, 1920, 1080, true);
      const DeinterlaceHwPlan p2 = ResolveDeinterlaceHw(r2);

      CHECK(!p2.base.valid && p2.base.status == kDeinterlaceBadOutputIndex);
      const DeinterlaceHwRequest r3 =
         HwRequest((uint32_t)kRateKindAdaptive, kFrameFormatProgressive, 1, 0, 0,
                   (uint32_t)DxgiNv12, 1920, 1080, true);
      const DeinterlaceHwPlan p3 = ResolveDeinterlaceHw(r3);

      CHECK(!p3.base.valid && p3.base.status == kDeinterlaceBadOutputIndex);
   }

   /* 自适应退回 bob：顶场优先、输出帧号 0，六种原因各一例。base 等于起点在参考帧
    * 为 0 时的结果（场选择不受参考帧数影响），取顶场。 */
   {
      static const struct {
         uint32_t past;
         uint32_t future;
         bool     hw;
         uint32_t format;
         uint32_t width;
         uint32_t height;
         uint32_t want;
      } cases[] = {
         { 0, 1, true, 103, 1920, 1080, kFallbackRefsMissing },
         { 1, 0, true, 103, 1920, 1080, kFallbackRefsMissing },
         { 1, 1, false, 103, 1920, 1080, kFallbackHwUnavailable },
         { 1, 1, true, 104, 1920, 1080, kFallbackFormat },
         { 1, 1, true, 103, 1921, 1080, kFallbackSize },
         { 1, 1, true, 103, 1920, 1089, kFallbackSize },
      };

      for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
         const DeinterlaceHwRequest r =
            HwRequest((uint32_t)kRateKindAdaptive,
                      kFrameFormatInterlacedTopFieldFirst, 0, cases[i].past,
                      cases[i].future, cases[i].format, cases[i].width,
                      cases[i].height, cases[i].hw);
         const DeinterlaceHwPlan p = ResolveDeinterlaceHw(r);

         CHECK(!p.use_iep2);
         CHECK(p.fallback == cases[i].want);
         CHECK(PlanEqual(p.base,
                         ResolveDeinterlace(kFrameFormatInterlacedTopFieldFirst, 0, 0)));
         CHECK(p.base.mode == kBltDeinterlaceBobTop);
      }
   }

   /* IEP2：顶场优先 0、1 取顶场帧、底场帧；底场优先对调；场序寄存器顶场优先写 0、
    * 底场优先写 1；过去帧取数组最后一项、将来帧取第一项。 */
   {
      static const struct {
         uint32_t format;
         uint32_t output_index;
         uint32_t field_order;
         uint32_t use_dst;
      } cases[] = {
         { kFrameFormatInterlacedTopFieldFirst, 0, 0, 0 },
         { kFrameFormatInterlacedTopFieldFirst, 1, 0, 1 },
         { kFrameFormatInterlacedBottomFieldFirst, 0, 1, 1 },
         { kFrameFormatInterlacedBottomFieldFirst, 1, 1, 0 },
      };

      for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
         const DeinterlaceHwRequest r =
            HwRequest((uint32_t)kRateKindAdaptive, cases[i].format,
                      cases[i].output_index, 2, 3, (uint32_t)DxgiNv12, 1920, 1080,
                      true);
         const DeinterlaceHwPlan p = ResolveDeinterlaceHw(r);

         CHECK(p.use_iep2);
         CHECK(p.fallback == kFallbackNone);
         CHECK(p.field_order == cases[i].field_order);
         CHECK(p.use_dst == cases[i].use_dst);
         CHECK(p.past_index == 1);
         CHECK(p.future_index == 0);
         CHECK(p.base.valid && p.base.status == kDeinterlaceOk);
         CHECK(!p.base.interlaced && p.base.mode == kBltDeinterlaceNone);
      }
   }

   /* 尺寸上界：NV12 1920 × 1088 仍交 IEP2。 */
   {
      const DeinterlaceHwRequest r =
         HwRequest((uint32_t)kRateKindAdaptive,
                   kFrameFormatInterlacedTopFieldFirst, 0, 1, 1,
                   (uint32_t)DxgiNv12, 1920, 1088, true);
      const DeinterlaceHwPlan p = ResolveDeinterlaceHw(r);

      CHECK(p.use_iep2 && p.fallback == kFallbackNone);
      CHECK(p.use_dst == 0 && p.field_order == 0);
   }
}

int main(void)
{
   test_four_combinations();
   test_format_table();
   test_caps();
   test_filter_ranges();
   test_color_space11();
   test_dxgi_color_space();
   test_state_defaults();
   test_source_rect();
   test_dest_and_target_rect();
   test_orientation();
   test_alpha();
   test_deinterlace();
   test_plan_layer();
   test_filters();
   test_background_ycbcr();
   test_color_pipeline();
   test_color_space_version();
   test_color_space_type_fallback();
   test_source_rect_set();
   test_channel_order();
   test_draw_helpers();
   test_bob_rows();
   test_view_derived_refresh();
   test_caps_for_rate_at();
   test_deinterlace_hw();

   printf("VideoProcessorState: pass=%d fail=%d\n", g_pass, g_fail);
   return g_fail ? 1 : 0;
}
