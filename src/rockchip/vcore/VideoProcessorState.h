/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoProcessorState.h --
 *    D3D11 视频处理器的纯逻辑。
 *    枚举器的格式表与能力取值、四类滤镜的范围、输出与每路输入的状态结构与
 *    缺省值、颜色空间到 vl 颜色矩阵与范围的对照、源/目标/输出矩形与旋转、
 *    镜像的换算、alpha 填充模式的判定。入口（枚举器、处理器对象与状态、
 *    输入输出视图、绘制）从本头取全部判定与换算。
 *
 *    依赖：标准头。DDI 的枚举与结构按原值写出并注明出处，不引 WDK 的
 *    d3d10umddi.h；数字与字段次序由接线时对照该头核实。本头不引 panfrost
 *    与 vl 的头，单测只编这一个文件。
 *
 *    几处口径：
 *      - AYUV 的内存顺序是 V、U、Y、A；按 R8G8B8A8_UNORM 视图即
 *        V=R、U=G、Y=B、A=A。其他接口的排列不能套用。
 *      - R16G16B16A16_FLOAT 的标称范围不假定为全范围。它与其余格式一样按
 *        设置的颜色空间决定全范围还是 16～235；未设置时按颜色空间的缺省。
 *      - 输入 9 种、输出 6 种都在本头的表里。其中 RGB 成员不在视频早期的
 *        格式早退位内，入口不能借通用路径的格式表判断。
 */
// 文档：VID-D11V-VP

#ifndef D3D10UMD_VIDEO_PROCESSOR_STATE_H
#define D3D10UMD_VIDEO_PROCESSOR_STATE_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <math.h>

namespace d3d10umd_vidvp {

/* ------------------------------------------------------------------ */
/* 基本类型                                                            */
/* ------------------------------------------------------------------ */

/* 与 RECT 同布局，坐标是像素 [SDK: um/windef.h RECT]。 */
struct Rect {
   int32_t left;
   int32_t top;
   int32_t right;
   int32_t bottom;
};

/* 与 DXGI_RATIONAL 同布局 [SDK: shared/dxgicommon.h DXGI_RATIONAL]。 */
struct Rational {
   uint32_t numerator;
   uint32_t denominator;
};

/* RGBA 颜色；background_ycbcr 为真时 r、g、b 依次是 Y、Cb、Cr。 */
struct Color {
   float r;
   float g;
   float b;
   float a;
};

/* 视频视图派生对象当前引用的平面身份。单平面格式的第二项为 NULL；两个指针
 * 都相同才可以沿用缓存，避免多平面资源只换了一个平面时漏掉。 */
struct ViewResourceIdentity {
   const void *plane[2];
};

enum ViewDerivedRefresh {
   kViewDerivedError = -1,
   kViewDerivedUnchanged = 0,
   kViewDerivedRebuilt = 1,
};

/* 先在新身份上完整建出临时对象，成功后放旧对象并替换。build 失败时必须已经
 * 清理临时对象，旧缓存与身份保持不变；调用方本次不得再使用旧缓存。空身份不
 * 调 build/release。这个事务次序由纯逻辑单测覆盖，pipe 对象的建与放由调用方给。 */
template <typename T, typename Build, typename Release>
ViewDerivedRefresh
RefreshViewDerived(const ViewResourceIdentity &current,
                   ViewResourceIdentity *cached_identity, T *cached,
                   Build build, Release release)
{
   if (current.plane[0] == NULL)
      return kViewDerivedError;
   if (current.plane[0] == cached_identity->plane[0] &&
       current.plane[1] == cached_identity->plane[1])
      return kViewDerivedUnchanged;

   T next = {};
   if (!build(&next))
      return kViewDerivedError;
   release(cached);
   *cached = next;
   *cached_identity = current;
   return kViewDerivedRebuilt;
}

/* 一路输入或输出的最大数；能力结构按这个数报。 */
enum { kMaxStreams = 8 };

/* 调色板项数上限。 */
enum { kPaletteEntries = 256 };

/* ------------------------------------------------------------------ */
/* 格式表                                                              */
/* ------------------------------------------------------------------ */

/* DXGI_FORMAT 中视频处理器用到的值 [SDK: shared/dxgiformat.h]。 */
enum DxgiFormat {
   DxgiR16G16B16A16Float = 10,
   DxgiR10G10B10A2Unorm  = 24,
   DxgiR8G8B8A8Unorm     = 28,
   DxgiB8G8R8A8Unorm     = 87,
   DxgiB8G8R8X8Unorm     = 88,
   DxgiAyuv              = 100,
   DxgiNv12              = 103,
   DxgiP010              = 104,
   DxgiYuy2              = 107
};

/* D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT 的原值
 * [SDK: um/d3d10umddi.h D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT]。 */
enum FormatSupport {
   kFormatInput  = 0x1,
   kFormatOutput = 0x2
};

/* 未设置颜色空间时，格式自身对应的范围类别。
 *   RgbFull      RGB 定点格式，缺省全范围；
 *   YuvStudio    YCbCr 格式，缺省为标称 16～235；
 *   FromColorSpace 浮点格式，范围只由设置的颜色空间决定。 */
enum RangeClass {
   kRangeClassRgbFull = 0,
   kRangeClassYuvStudio = 1,
   kRangeClassFromColorSpace = 2
};

/* 一种视频处理器格式。
 *   byte_order 只在打包格式上有意义：AYUV 为 "VUYA"，YUY2 为 "YUYV"；
 *   定点与浮点 RGB 为 "RGBA"/"BGRA"/"BGRX"；平面格式为空串。 */
struct FormatInfo {
   uint32_t    dxgi;
   const char *name;
   uint32_t    support;
   bool        is_yuv;
   bool        packed;
   const char *byte_order;
   uint32_t    range_class;
};

/* 格式表的第 index 项（表的次序即能力回答的次序）；越界回空指针。D3D9 一侧的
 * 视频处理与 DXVA-HD 的格式表由这张表生成（D3D9VideoCaps.h）。 */
static inline const FormatInfo *FormatTableAt(size_t index)
{
   static const FormatInfo table[] = {
      { DxgiR16G16B16A16Float, "R16G16B16A16_FLOAT", kFormatInput | kFormatOutput,
        false, true, "RGBA", kRangeClassFromColorSpace },
      { DxgiR10G10B10A2Unorm, "R10G10B10A2_UNORM", kFormatInput | kFormatOutput,
        false, true, "RGBA", kRangeClassRgbFull },
      { DxgiR8G8B8A8Unorm, "R8G8B8A8_UNORM", kFormatInput | kFormatOutput,
        false, true, "RGBA", kRangeClassRgbFull },
      { DxgiB8G8R8A8Unorm, "B8G8R8A8_UNORM", kFormatInput | kFormatOutput,
        false, true, "BGRA", kRangeClassRgbFull },
      { DxgiB8G8R8X8Unorm, "B8G8R8X8_UNORM", kFormatInput | kFormatOutput,
        false, true, "BGRX", kRangeClassRgbFull },
      { DxgiAyuv, "AYUV", kFormatInput,
        true, true, "VUYA", kRangeClassYuvStudio },
      { DxgiNv12, "NV12", kFormatInput | kFormatOutput,
        true, false, "", kRangeClassYuvStudio },
      { DxgiP010, "P010", kFormatInput,
        true, false, "", kRangeClassYuvStudio },
      { DxgiYuy2, "YUY2", kFormatInput,
        true, true, "YUYV", kRangeClassYuvStudio }
   };
   return index < sizeof(table) / sizeof(table[0]) ? &table[index] : nullptr;
}

/* 查询格式；不在表里返回空指针。 */
static inline const FormatInfo *FindFormat(uint32_t dxgi)
{
   for (size_t i = 0; FormatTableAt(i) != nullptr; i++) {
      if (FormatTableAt(i)->dxgi == dxgi)
         return FormatTableAt(i);
   }
   return nullptr;
}

/* 格式支持位；未知格式返回 0。入口 CheckVideoProcessorFormat 直接回这个值。 */
static inline uint32_t FormatSupportBits(uint32_t dxgi)
{
   const FormatInfo *info = FindFormat(dxgi);
   return info ? info->support : 0;
}

/* 格式的缺省范围类别；未知格式按浮点处理，避免误当成全范围。 */
static inline uint32_t FormatRangeClass(uint32_t dxgi)
{
   const FormatInfo *info = FindFormat(dxgi);
   return info ? info->range_class : kRangeClassFromColorSpace;
}

/* 是否为 YCbCr 格式；未知格式返回假。 */
static inline bool FormatIsYuv(uint32_t dxgi)
{
   const FormatInfo *info = FindFormat(dxgi);
   return info ? info->is_yuv : false;
}

/* 取样后一个分量的位宽：定点格式的分量满幅是 2^bpc − 1，标称范围的起止
 * （16/256、235/256 等）按 2^bpc / (2^bpc − 1) 换到 [0, 1] 的取样值上。P010 的
 * 平面是 16 位（10 位数据放在高位），按 16 位算。取值与 vl 的 format_bpc 对同一
 * 平面格式的结果相同 [参考: src/gallium/auxiliary/vl/vl_csc.c:38-49]；浮点
 * 格式按 16 位（满幅系数约为 1）。未知格式按 8 位。 */
static inline uint32_t FormatBitsPerChannel(uint32_t dxgi)
{
   switch (dxgi) {
   case DxgiP010:
   case DxgiR16G16B16A16Float:
      return 16;
   case DxgiR10G10B10A2Unorm:
      return 10;
   default:
      return 8;
   }
}

/* 格式有没有 alpha 通道：R16G16B16A16_FLOAT、R10G10B10A2、R8G8B8A8、B8G8R8A8
 * 与 AYUV（内存 V、U、Y、A）有，取样后 alpha 都在 w；B8G8R8X8、NV12、P010 与
 * YUY2 没有。绘制层据此决定一路输入的每像素 alpha 能否参与混合。 */
static inline bool FormatHasAlpha(uint32_t dxgi)
{
   switch (dxgi) {
   case DxgiR16G16B16A16Float:
   case DxgiR10G10B10A2Unorm:
   case DxgiR8G8B8A8Unorm:
   case DxgiB8G8R8A8Unorm:
   case DxgiAyuv:
      return true;
   default:
      return false;
   }
}

/* ------------------------------------------------------------------ */
/* 枚举器能力                                                          */
/* ------------------------------------------------------------------ */

/* D3D11_1DDI_VIDEO_PROCESSOR_DEVICE_CAPS 的位
 * [SDK: um/d3d10umddi.h D3D11_1DDI_VIDEO_PROCESSOR_DEVICE_CAPS]。 */
enum DeviceCapsBits {
   kDeviceCapsLinearSpace       = 0x1,
   kDeviceCapsXvYcc             = 0x2,
   kDeviceCapsRgbRange          = 0x4,
   kDeviceCapsYcbcrMatrix       = 0x8,
   kDeviceCapsNominalRange      = 0x10
};

/* D3D11_1DDI_VIDEO_PROCESSOR_FEATURE_CAPS 的位
 * [SDK: um/d3d10umddi.h D3D11_1DDI_VIDEO_PROCESSOR_FEATURE_CAPS]。 */
enum FeatureCapsBits {
   kFeatureCapsAlphaFill    = 0x1,
   kFeatureCapsConstriction = 0x2,
   kFeatureCapsLumaKey      = 0x4,
   kFeatureCapsAlphaPalette = 0x8,
   kFeatureCapsLegacy       = 0x10,
   kFeatureCapsStereo       = 0x20,
   kFeatureCapsRotation     = 0x40,
   kFeatureCapsAlphaStream  = 0x80,
   kFeatureCapsPixelAspect  = 0x100,
   kFeatureCapsMirror       = 0x200,
   kFeatureCapsShaderUsage  = 0x400,
   kFeatureCapsHdr10        = 0x800
};

/* D3D11_1DDI_VIDEO_PROCESSOR_FILTER_CAPS 的位
 * [SDK: um/d3d10umddi.h D3D11_1DDI_VIDEO_PROCESSOR_FILTER_CAPS]。 */
enum FilterCapsBits {
   kFilterBrightness      = 0x1,
   kFilterContrast        = 0x2,
   kFilterHue             = 0x4,
   kFilterSaturation      = 0x8,
   kFilterNoiseReduction  = 0x10,
   kFilterEdgeEnhancement = 0x20,
   kFilterAnamorphic      = 0x40,
   kFilterStereoAdj       = 0x80
};

/* D3D11_1DDI_VIDEO_PROCESSOR_CONVERSION_CAPS 的位
 * [SDK: um/d3d10umddi.h D3D11_1DDI_VIDEO_PROCESSOR_CONVERSION_CAPS]。 */
enum ConversionCapsBits {
   kConversionBlend                = 0x1,
   kConversionBob                  = 0x2,
   kConversionAdaptive             = 0x4,
   kConversionMotionCompensation   = 0x8,
   kConversionInverseTelecine      = 0x10,
   kConversionFrameRateConversion  = 0x20
};

/* 与 D3D11_1DDI_VIDEO_PROCESSOR_CAPS 同字段、同次序
 * [SDK: um/d3d10umddi.h D3D11_1DDI_VIDEO_PROCESSOR_CAPS]。 */
struct Caps {
   uint32_t device_caps;
   uint32_t feature_caps;
   uint32_t filter_caps;
   uint32_t input_format_caps;
   uint32_t auto_stream_caps;
   uint32_t stereo_caps;
   uint32_t rate_conversion_caps_count;
   uint32_t max_input_streams;
   uint32_t max_stream_states;
};

/* 与 D3D11_1DDI_VIDEO_PROCESSOR_RATE_CONVERSION_CAPS 同字段、同次序
 * [SDK: um/d3d10umddi.h D3D11_1DDI_VIDEO_PROCESSOR_RATE_CONVERSION_CAPS]。 */
struct RateConversionCaps {
   uint32_t past_frames;
   uint32_t future_frames;
   uint32_t conversion_caps;
   uint32_t itelecine_caps;
   uint32_t custom_rate_count;
};

/* 本驱动报的能力：YCbCr 矩阵转换、RGB 范围转换、标称范围；alpha 填充、
 * 流 alpha、旋转、镜像；四个滤镜；一项 bob 去隔行，过去与将来帧数为 0，
 * 没有自定义速率；输入流 8 路。降噪、边缘增强、变形缩放、立体、亮度键、
 * 调色板、逆电视电影、帧率转换与 HDR 元数据都不报。 */
static inline Caps GetCaps()
{
   Caps caps;
   caps.device_caps =
      kDeviceCapsRgbRange | kDeviceCapsYcbcrMatrix | kDeviceCapsNominalRange;
   caps.feature_caps =
      kFeatureCapsAlphaFill | kFeatureCapsRotation |
      kFeatureCapsAlphaStream | kFeatureCapsMirror;
   caps.filter_caps =
      kFilterBrightness | kFilterContrast | kFilterHue | kFilterSaturation;
   caps.input_format_caps = 0;
   caps.auto_stream_caps = 0;
   caps.stereo_caps = 0;
   caps.rate_conversion_caps_count = 1;
   caps.max_input_streams = kMaxStreams;
   caps.max_stream_states = kMaxStreams;
   return caps;
}

/* 第 0 项速率转换：bob 去隔行，不带过去与将来帧，没有自定义速率。 */
static inline RateConversionCaps GetRateConversionCaps()
{
   RateConversionCaps caps;
   caps.past_frames = 0;
   caps.future_frames = 0;
   caps.conversion_caps = kConversionBob;
   caps.itelecine_caps = 0;
   caps.custom_rate_count = 0;
   return caps;
}

/* 速率转换项的两种做法：bob 只在 GPU 上按场取行；自适应是 IEP2 的硬件去隔行
 * （逐像素运动检测加运动补偿）。 */
enum RateConversionKind {
   kRateKindBob      = 0,
   kRateKindAdaptive = 1
};

/* 能力表。hw_deinterlace 为假（没有 IEP2）时与 GetCaps 逐字段相同，只一项速率转换；
 * 为真时多一项：第 0 项自适应、第 1 项 bob。应用多数按第 0 项建处理器，参考帧不够
 * 时自适应项退回 bob（DDI 原文规定），只给第 0 项、不给参考帧的应用得到的仍是起点的
 * bob；第 1 项给不要参考帧、不愿多一帧延迟的应用。 */
static inline Caps GetCapsFor(bool hw_deinterlace)
{
   Caps caps = GetCaps();
   if (hw_deinterlace)
      caps.rate_conversion_caps_count = 2;
   return caps;
}

/* 第 index 项速率转换能力。没有 IEP2 时只有第 0 项（起点的 bob 项）；有 IEP2 时
 * 第 0 项 = 过去 1 帧、将来 1 帧、bob | 自适应 | 运动补偿，第 1 项 = 起点的 bob 项
 * （过去与将来帧数都是 0）。越界回假，*out 清零。 */
static inline bool GetRateConversionCapsAt(uint32_t index, bool hw_deinterlace,
                                           RateConversionCaps *out)
{
   if (out == 0)
      return false;
   RateConversionCaps caps;
   memset(&caps, 0, sizeof(caps));
   const bool ok = hw_deinterlace ? (index == 0u || index == 1u) : index == 0u;
   if (!ok) {
      *out = caps;
      return false;
   }
   if (hw_deinterlace && index == 0u) {
      caps.past_frames = 1;
      caps.future_frames = 1;
      caps.conversion_caps =
         kConversionBob | kConversionAdaptive | kConversionMotionCompensation;
   } else {
      caps = GetRateConversionCaps();
   }
   *out = caps;
   return true;
}

/* 第 index 项速率转换的做法。只有"有 IEP2 且第 0 项"是自适应，其余都是 bob
 * （含越界的下标：调用方先按 GetRateConversionCapsAt 核过界，这里只给做法）。 */
static inline RateConversionKind RateConversionKindAt(uint32_t index,
                                                      bool hw_deinterlace)
{
   return (hw_deinterlace && index == 0u) ? kRateKindAdaptive : kRateKindBob;
}

/* ------------------------------------------------------------------ */
/* 滤镜                                                                */
/* ------------------------------------------------------------------ */

/* D3D11_1DDI_VIDEO_PROCESSOR_FILTER 的原值
 * [SDK: um/d3d10umddi.h D3D11_1DDI_VIDEO_PROCESSOR_FILTER]。 */
enum Filter {
   kFilterIndexBrightness = 0,
   kFilterIndexContrast   = 1,
   kFilterIndexHue        = 2,
   kFilterIndexSaturation = 3,
   kFilterIndexNoiseReduction = 4,
   kFilterIndexEdgeEnhancement = 5,
   kFilterIndexAnamorphic = 6,
   kFilterIndexStereoAdjustment = 7,
   kFilterIndexCount      = 8
};

/* minimum、maximum、def、multiplier 与
 * D3D11_1DDI_VIDEO_PROCESSOR_FILTER_RANGE 同字段、同次序。supported 是本
 * 驱动另加的字段，DDI 结构没有；入口据它回答该滤镜的范围是否有效
 * [SDK: um/d3d10umddi.h D3D11_1DDI_VIDEO_PROCESSOR_FILTER_RANGE]。 */
struct FilterRange {
   bool    supported;
   int32_t minimum;
   int32_t maximum;
   int32_t def;
   float   multiplier;
};

/* 四个可调滤镜的范围由驱动自定，乘数把整数值换成实际系数：
 *   亮度  -100～100，缺省 0，乘数 0.01；
 *   对比度   0～200，缺省 100，乘数 0.01；
 *   色调  -180～180，缺省 0，乘数 1（度）；
 *   饱和度   0～200，缺省 100，乘数 0.01。
 * 其余四个滤镜不报，范围全 0。 */
static inline FilterRange GetFilterRange(uint32_t filter)
{
   FilterRange r;
   r.supported = false;
   r.minimum = 0;
   r.maximum = 0;
   r.def = 0;
   r.multiplier = 0.0f;
   switch (filter) {
   case kFilterIndexBrightness:
      r.supported = true;
      r.minimum = -100;
      r.maximum = 100;
      r.def = 0;
      r.multiplier = 0.01f;
      break;
   case kFilterIndexContrast:
      r.supported = true;
      r.minimum = 0;
      r.maximum = 200;
      r.def = 100;
      r.multiplier = 0.01f;
      break;
   case kFilterIndexHue:
      r.supported = true;
      r.minimum = -180;
      r.maximum = 180;
      r.def = 0;
      r.multiplier = 1.0f;
      break;
   case kFilterIndexSaturation:
      r.supported = true;
      r.minimum = 0;
      r.maximum = 200;
      r.def = 100;
      r.multiplier = 0.01f;
      break;
   default:
      break;
   }
   return r;
}

/* 滤镜取值的核对结果。 */
enum FilterCheck {
   kFilterCheckOk = 0,
   kFilterCheckUnsupported = 1,
   kFilterCheckBelow = 2,
   kFilterCheckAbove = 3,
   kFilterCheckBadIndex = 4
};

/* 核对滤镜序号与取值；越界或未报的滤镜写原因，绘制时不起作用。 */
static inline uint32_t CheckFilterLevel(uint32_t filter, int32_t level)
{
   if (filter >= kFilterIndexCount)
      return kFilterCheckBadIndex;
   FilterRange r = GetFilterRange(filter);
   if (!r.supported)
      return kFilterCheckUnsupported;
   if (level < r.minimum)
      return kFilterCheckBelow;
   if (level > r.maximum)
      return kFilterCheckAbove;
   return kFilterCheckOk;
}

/* 滤镜整数取值换成实际系数。调用方先核对取值范围。 */
static inline float FilterMultiplier(uint32_t filter, int32_t level)
{
   return (float)level * GetFilterRange(filter).multiplier;
}

/* ------------------------------------------------------------------ */
/* 颜色空间                                                            */
/* ------------------------------------------------------------------ */

/* D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE 的位域布局
 * [SDK: um/d3d10umddi.h D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE]：
 * 依次是 Usage(1)、RGB_Range(1)、YCbCr_Matrix(1)、YCbCr_xvYCC(1)、
 * Nominal_Range(2)、Reserved(26)，低位在前。按一个 32 位字保存，
 * 接线时把 DDI 结构按字节拷进来，static_assert 核大小。 */
struct ColorSpace11 {
   uint32_t bits;
};

enum ColorSpace11Bits {
   kColorSpace11Usage       = 0x1u,
   kColorSpace11RgbRange    = 0x2u,
   kColorSpace11YcbcrMatrix = 0x4u,
   kColorSpace11XvYcc       = 0x8u,
   kColorSpace11NominalMask = 0x30u,
   kColorSpace11NominalShift = 4
};

/* 按字段拼一个 11.1 版颜色空间。 */
static inline ColorSpace11 MakeColorSpace11(uint32_t usage, uint32_t rgb_range,
                                             uint32_t ycbcr_matrix,
                                             uint32_t xvycc,
                                             uint32_t nominal_range)
{
   ColorSpace11 cs;
   cs.bits = (usage & 1u) | ((rgb_range & 1u) << 1) |
             ((ycbcr_matrix & 1u) << 2) | ((xvycc & 1u) << 3) |
             ((nominal_range & 3u) << kColorSpace11NominalShift);
   return cs;
}

/* 缺省状态：全 0。Usage 为播放，RGB 取全范围，YCbCr 矩阵取 BT.601，
 * 常规 YCbCr，标称范围未定（驱动按 16～235 处理）
 * [网页: https://learn.microsoft.com/en-us/windows/win32/api/d3d11/ns-d3d11-d3d11_video_processor_color_space]。 */
static inline ColorSpace11 DefaultColorSpace11()
{
   ColorSpace11 cs;
   cs.bits = 0;
   return cs;
}

/* D3DDDI_COLOR_SPACE_TYPE 的原值（2.0 的 DXGI 色彩空间）
 * [SDK: shared/d3dukmdt.h D3DDDI_COLOR_SPACE_TYPE]。 */
enum DxgiColorSpace {
   kDxgiColorSpaceRgbFullG22NoneP709        = 0,
   kDxgiColorSpaceRgbFullG10NoneP709        = 1,
   kDxgiColorSpaceRgbStudioG22NoneP709      = 2,
   kDxgiColorSpaceRgbStudioG22NoneP2020     = 3,
   kDxgiColorSpaceReserved                  = 4,
   kDxgiColorSpaceYcbcrFullG22NoneP709X601  = 5,
   kDxgiColorSpaceYcbcrStudioG22LeftP601    = 6,
   kDxgiColorSpaceYcbcrFullG22LeftP601      = 7,
   kDxgiColorSpaceYcbcrStudioG22LeftP709    = 8,
   kDxgiColorSpaceYcbcrFullG22LeftP709      = 9,
   kDxgiColorSpaceYcbcrStudioG22LeftP2020   = 10,
   kDxgiColorSpaceYcbcrFullG22LeftP2020     = 11,
   kDxgiColorSpaceRgbFullG2084NoneP2020     = 12,
   kDxgiColorSpaceYcbcrStudioG2084LeftP2020 = 13,
   kDxgiColorSpaceRgbStudioG2084NoneP2020   = 14,
   kDxgiColorSpaceYcbcrStudioG22TopLeftP2020 = 15,
   kDxgiColorSpaceYcbcrStudioG2084TopLeftP2020 = 16,
   kDxgiColorSpaceRgbFullG22NoneP2020       = 17,
   kDxgiColorSpaceYcbcrStudioGhlgTopLeftP2020 = 18,
   kDxgiColorSpaceYcbcrFullGhlgTopLeftP2020 = 19,
   kDxgiColorSpaceRgbStudioG24NoneP709      = 20,
   kDxgiColorSpaceRgbStudioG24NoneP2020     = 21,
   kDxgiColorSpaceYcbcrStudioG24LeftP709    = 22,
   kDxgiColorSpaceYcbcrStudioG24LeftP2020   = 23,
   kDxgiColorSpaceYcbcrStudioG24TopLeftP2020 = 24
};

/* 自定义色彩空间。不放进枚举：0xFFFFFFFF 在一部分编译器下会被当成负值，
 * 不能直接作 uint32_t 的 case 标签。 */
static const uint32_t kDxgiColorSpaceCustom = 0xFFFFFFFFu;

/* vl 的矩阵系数取值，与 pipe_video_vpp_matrix_coefficients 逐值相同
 * [参考: src/gallium/include/pipe/p_video_enums.h]。 */
enum VlMatrix {
   kVlMatrixRgb       = 0,
   kVlMatrixBt709     = 1,
   kVlMatrixBt470bg   = 5,
   kVlMatrixSmpte170m = 6,
   kVlMatrixBt2020Ncl = 9
};

/* vl 的颜色范围，与 pipe_video_vpp_color_range 逐值相同。 */
enum VlRange {
   kVlRangeNone    = 0,
   kVlRangeReduced = 1,
   kVlRangeFull    = 2
};

/* vl 的原色，与 pipe_video_vpp_color_primaries 逐值相同。 */
enum VlPrimaries {
   kVlPrimariesBt709     = 1,
   kVlPrimariesBt470bg   = 5,
   kVlPrimariesSmpte170m = 6,
   kVlPrimariesBt2020    = 9
};

/* vl 的传输特性，与 pipe_video_vpp_transfer_characteristic 逐值相同。
 * 换算时各档的曲线与 vl 的计算路径相同 [参考: src/gallium/auxiliary/vl/
 * vl_compositor_cs.c:259-353 的 cs_trc_to_linear、cs_trc_from_linear]：GAMMA22、
 * GAMMA28 是纯幂函数，LINEAR 不变，SMPTE2084 按 ST 2084 的 PQ 曲线、线性 1.0 对应
 * 203 cd/m²（SDR 白），BT709 一档按 BT.1886（2.4 次幂）。ARIB_STD_B67（HLG）的
 * 显示一侧要另加系统伽马，本驱动不换算这一档（TransferImplemented）。 */
enum VlTransfer {
   kVlTransferBt709     = 1,
   kVlTransferGamma22   = 4,
   kVlTransferGamma28   = 5,
   kVlTransferLinear    = 8,
   kVlTransferSmpte2084 = 16,
   kVlTransferAribB67   = 18
};

/* vl 的色度采样位置位，与 pipe_video_vpp_chroma_siting 逐值相同。 */
enum VlChromaSiting {
   kVlSitingNone             = 0x00,
   kVlSitingVerticalTop      = 0x01,
   kVlSitingVerticalCenter   = 0x02,
   kVlSitingHorizontalLeft   = 0x10,
   kVlSitingHorizontalCenter = 0x20
};

/* 颜色空间对照与格式转换核对的拒绝原因。kColorSpaceFormatMismatch 表示
 * 色彩空间的类型（YCbCr 或 RGB）与所在侧的格式不符。 */
enum ColorSpaceReason {
   kColorSpaceOk = 0,
   kColorSpaceBadFormat = 1,
   kColorSpaceBadNominal = 2,
   kColorSpaceReserved = 3,
   kColorSpaceCustom = 4,
   kColorSpaceUnknown = 5,
   kColorSpaceFormatMismatch = 6,
   kColorSpaceTransferUnsupported = 7
};

/* 交给 vl 的颜色矩阵与范围。matrix、range、primaries、transfer、siting
 * 直接按 vl 的枚举值填写，绘制层原样转给合成器。 */
struct VlColorSpace {
   bool     valid;
   uint32_t reason;
   bool     is_yuv;
   bool     tone;       /* primaries 与 transfer 由色彩空间给出（2.0 版）；11.1 版
                         * 没有这两个字段，为假，不参与原色与传输特性的换算 */
   uint32_t matrix;
   uint32_t range;
   uint32_t primaries;
   uint32_t transfer;
   uint32_t siting;
   bool     xvycc;
   bool     xvycc_ignored;
   bool     type_fallback; /* 2.0 版色彩空间的类型（YCbCr 或 RGB）与所在侧格式
                            * 不符，按 11.1 版缺省画（ResolveColorSpace 的回落）；
                            * 此时其余字段全是回落值，不是应用设的色彩空间 */
};

/* 11.1 版颜色空间对照到 vl。
 *   YCbCr：矩阵取 YCbCr_Matrix 位（0 = BT.601，1 = BT.709）；标称范围
 *   取 Nominal_Range（0 未定与 1 都按 16～235，2 按全范围）。
 *   RGB：范围取 RGB_Range 位（0 全范围，1 限范围），矩阵为 RGB。
 *   Nominal_Range 为 3 是保留值，不论格式都写原因拒绝，RGB 格式同样拒绝。
 *   xvYCC 位不以自身改变矩阵；能力里不报 xvYCC，按常规 YCbCr 处理并记下
 *   被忽略。11.1 版结构没有原色与传输特性字段，YUV 按矩阵对应的 BT.601
 *   或 BT.709 取，RGB 取 BT.709，传输特性取 GAMMA22，只作记录；tone 为假，
 *   绘制不按它们做原色与传输特性的换算（一侧是 11.1 版时只换算矩阵与范围）。 */
static inline VlColorSpace MapColorSpace11(ColorSpace11 cs, uint32_t format)
{
   VlColorSpace out;
   memset(&out, 0, sizeof(out));
   const FormatInfo *info = FindFormat(format);
   if (!info) {
      out.reason = kColorSpaceBadFormat;
      return out;
   }
   out.valid = true;
   out.is_yuv = info->is_yuv;
   out.xvycc = (cs.bits & kColorSpace11XvYcc) != 0;
   out.xvycc_ignored = out.xvycc;
   uint32_t nominal = (cs.bits & kColorSpace11NominalMask) >> kColorSpace11NominalShift;
   if (nominal == 3) {
      out.valid = false;
      out.reason = kColorSpaceBadNominal;
      return out;
   }
   if (info->is_yuv) {
      out.matrix = (cs.bits & kColorSpace11YcbcrMatrix) ? kVlMatrixBt709 : kVlMatrixSmpte170m;
      out.range = (nominal == 2) ? kVlRangeFull : kVlRangeReduced;
      out.primaries = (cs.bits & kColorSpace11YcbcrMatrix)
         ? kVlPrimariesBt709 : kVlPrimariesSmpte170m;
      out.siting = kVlSitingHorizontalLeft | kVlSitingVerticalCenter;
   } else {
      out.matrix = kVlMatrixRgb;
      out.range = (cs.bits & kColorSpace11RgbRange) ? kVlRangeReduced : kVlRangeFull;
      out.primaries = kVlPrimariesBt709;
      out.siting = kVlSitingNone;
   }
   out.transfer = kVlTransferGamma22;
   return out;
}

/* 2.0 的 DXGI 色彩空间对照到 vl。保留值 4、自定义与表外值写原因；
 * 其余按枚举名的含义逐项填写。枚举名里的 G22、G2084、GHLG 依次对应
 * GAMMA22、SMPTE2084、ARIB_STD_B67。G24 是 2.4 次幂，取 vl 的 BT709 一档：
 * vl 的换算按 BT.1886（2.4 次幂）处理这一档（见 VlTransfer 的说明）。
 * 采样位置：_NONE_ 是图像采样，水平与垂直都居中（MPEG1、JPG）；_LEFT_ 是
 * 水平左、垂直居中；_TOPLEFT_ 是水平左、垂直上
 * [网页: https://learn.microsoft.com/en-us/windows/win32/api/dxgicommon/ne-dxgicommon-dxgi_color_space_type]。 */
static inline VlColorSpace MapDxgiColorSpace(uint32_t dxgi)
{
   VlColorSpace out;
   memset(&out, 0, sizeof(out));
   out.reason = kColorSpaceOk;

   /* 先按是否 YCbCr、范围、矩阵、原色、传输特性列出。 */
   switch (dxgi) {
   case kDxgiColorSpaceRgbFullG22NoneP709:
      out.matrix = kVlMatrixRgb; out.range = kVlRangeFull;
      out.primaries = kVlPrimariesBt709; out.transfer = kVlTransferGamma22;
      break;
   case kDxgiColorSpaceRgbFullG10NoneP709:
      out.matrix = kVlMatrixRgb; out.range = kVlRangeFull;
      out.primaries = kVlPrimariesBt709; out.transfer = kVlTransferLinear;
      break;
   case kDxgiColorSpaceRgbStudioG22NoneP709:
      out.matrix = kVlMatrixRgb; out.range = kVlRangeReduced;
      out.primaries = kVlPrimariesBt709; out.transfer = kVlTransferGamma22;
      break;
   case kDxgiColorSpaceRgbStudioG22NoneP2020:
      out.matrix = kVlMatrixRgb; out.range = kVlRangeReduced;
      out.primaries = kVlPrimariesBt2020; out.transfer = kVlTransferGamma22;
      break;
   case kDxgiColorSpaceReserved:
      out.reason = kColorSpaceReserved;
      return out;
   case kDxgiColorSpaceYcbcrFullG22NoneP709X601:
      out.is_yuv = true; out.matrix = kVlMatrixSmpte170m; out.range = kVlRangeFull;
      out.primaries = kVlPrimariesBt709; out.transfer = kVlTransferGamma22;
      out.siting = kVlSitingHorizontalCenter | kVlSitingVerticalCenter;
      break;
   case kDxgiColorSpaceYcbcrStudioG22LeftP601:
      out.is_yuv = true; out.matrix = kVlMatrixSmpte170m; out.range = kVlRangeReduced;
      out.primaries = kVlPrimariesSmpte170m; out.transfer = kVlTransferGamma22;
      out.siting = kVlSitingHorizontalLeft | kVlSitingVerticalCenter;
      break;
   case kDxgiColorSpaceYcbcrFullG22LeftP601:
      out.is_yuv = true; out.matrix = kVlMatrixSmpte170m; out.range = kVlRangeFull;
      out.primaries = kVlPrimariesSmpte170m; out.transfer = kVlTransferGamma22;
      out.siting = kVlSitingHorizontalLeft | kVlSitingVerticalCenter;
      break;
   case kDxgiColorSpaceYcbcrStudioG22LeftP709:
      out.is_yuv = true; out.matrix = kVlMatrixBt709; out.range = kVlRangeReduced;
      out.primaries = kVlPrimariesBt709; out.transfer = kVlTransferGamma22;
      out.siting = kVlSitingHorizontalLeft | kVlSitingVerticalCenter;
      break;
   case kDxgiColorSpaceYcbcrFullG22LeftP709:
      out.is_yuv = true; out.matrix = kVlMatrixBt709; out.range = kVlRangeFull;
      out.primaries = kVlPrimariesBt709; out.transfer = kVlTransferGamma22;
      out.siting = kVlSitingHorizontalLeft | kVlSitingVerticalCenter;
      break;
   case kDxgiColorSpaceYcbcrStudioG22LeftP2020:
      out.is_yuv = true; out.matrix = kVlMatrixBt2020Ncl; out.range = kVlRangeReduced;
      out.primaries = kVlPrimariesBt2020; out.transfer = kVlTransferGamma22;
      out.siting = kVlSitingHorizontalLeft | kVlSitingVerticalCenter;
      break;
   case kDxgiColorSpaceYcbcrFullG22LeftP2020:
      out.is_yuv = true; out.matrix = kVlMatrixBt2020Ncl; out.range = kVlRangeFull;
      out.primaries = kVlPrimariesBt2020; out.transfer = kVlTransferGamma22;
      out.siting = kVlSitingHorizontalLeft | kVlSitingVerticalCenter;
      break;
   case kDxgiColorSpaceRgbFullG2084NoneP2020:
      out.matrix = kVlMatrixRgb; out.range = kVlRangeFull;
      out.primaries = kVlPrimariesBt2020; out.transfer = kVlTransferSmpte2084;
      break;
   case kDxgiColorSpaceYcbcrStudioG2084LeftP2020:
      out.is_yuv = true; out.matrix = kVlMatrixBt2020Ncl; out.range = kVlRangeReduced;
      out.primaries = kVlPrimariesBt2020; out.transfer = kVlTransferSmpte2084;
      out.siting = kVlSitingHorizontalLeft | kVlSitingVerticalCenter;
      break;
   case kDxgiColorSpaceRgbStudioG2084NoneP2020:
      out.matrix = kVlMatrixRgb; out.range = kVlRangeReduced;
      out.primaries = kVlPrimariesBt2020; out.transfer = kVlTransferSmpte2084;
      break;
   case kDxgiColorSpaceYcbcrStudioG22TopLeftP2020:
      out.is_yuv = true; out.matrix = kVlMatrixBt2020Ncl; out.range = kVlRangeReduced;
      out.primaries = kVlPrimariesBt2020; out.transfer = kVlTransferGamma22;
      out.siting = kVlSitingHorizontalLeft | kVlSitingVerticalTop;
      break;
   case kDxgiColorSpaceYcbcrStudioG2084TopLeftP2020:
      out.is_yuv = true; out.matrix = kVlMatrixBt2020Ncl; out.range = kVlRangeReduced;
      out.primaries = kVlPrimariesBt2020; out.transfer = kVlTransferSmpte2084;
      out.siting = kVlSitingHorizontalLeft | kVlSitingVerticalTop;
      break;
   case kDxgiColorSpaceRgbFullG22NoneP2020:
      out.matrix = kVlMatrixRgb; out.range = kVlRangeFull;
      out.primaries = kVlPrimariesBt2020; out.transfer = kVlTransferGamma22;
      break;
   case kDxgiColorSpaceYcbcrStudioGhlgTopLeftP2020:
      out.is_yuv = true; out.matrix = kVlMatrixBt2020Ncl; out.range = kVlRangeReduced;
      out.primaries = kVlPrimariesBt2020; out.transfer = kVlTransferAribB67;
      out.siting = kVlSitingHorizontalLeft | kVlSitingVerticalTop;
      break;
   case kDxgiColorSpaceYcbcrFullGhlgTopLeftP2020:
      out.is_yuv = true; out.matrix = kVlMatrixBt2020Ncl; out.range = kVlRangeFull;
      out.primaries = kVlPrimariesBt2020; out.transfer = kVlTransferAribB67;
      out.siting = kVlSitingHorizontalLeft | kVlSitingVerticalTop;
      break;
   case kDxgiColorSpaceRgbStudioG24NoneP709:
      out.matrix = kVlMatrixRgb; out.range = kVlRangeReduced;
      out.primaries = kVlPrimariesBt709; out.transfer = kVlTransferBt709;
      break;
   case kDxgiColorSpaceRgbStudioG24NoneP2020:
      out.matrix = kVlMatrixRgb; out.range = kVlRangeReduced;
      out.primaries = kVlPrimariesBt2020; out.transfer = kVlTransferBt709;
      break;
   case kDxgiColorSpaceYcbcrStudioG24LeftP709:
      out.is_yuv = true; out.matrix = kVlMatrixBt709; out.range = kVlRangeReduced;
      out.primaries = kVlPrimariesBt709; out.transfer = kVlTransferBt709;
      out.siting = kVlSitingHorizontalLeft | kVlSitingVerticalCenter;
      break;
   case kDxgiColorSpaceYcbcrStudioG24LeftP2020:
      out.is_yuv = true; out.matrix = kVlMatrixBt2020Ncl; out.range = kVlRangeReduced;
      out.primaries = kVlPrimariesBt2020; out.transfer = kVlTransferBt709;
      out.siting = kVlSitingHorizontalLeft | kVlSitingVerticalCenter;
      break;
   case kDxgiColorSpaceYcbcrStudioG24TopLeftP2020:
      out.is_yuv = true; out.matrix = kVlMatrixBt2020Ncl; out.range = kVlRangeReduced;
      out.primaries = kVlPrimariesBt2020; out.transfer = kVlTransferBt709;
      out.siting = kVlSitingHorizontalLeft | kVlSitingVerticalTop;
      break;
   case kDxgiColorSpaceCustom:
      out.reason = kColorSpaceCustom;
      return out;
   default:
      out.reason = kColorSpaceUnknown;
      return out;
   }
   out.valid = true;
   out.tone = true;
   return out;
}

/* 绘制能换算的传输特性：ARIB_STD_B67（HLG）以外的五档（曲线见 VlTransfer）。 */
static inline bool TransferImplemented(uint32_t transfer)
{
   switch (transfer) {
   case kVlTransferBt709:
   case kVlTransferGamma22:
   case kVlTransferGamma28:
   case kVlTransferLinear:
   case kVlTransferSmpte2084:
      return true;
   default:
      return false;
   }
}

/* 有效原色：画原色换算时 SMPTE170M 按 BT.709 取。BT.601 与 BT.709 原色的差别
 * 不到 1%，消费级内容不做两套原色之间的换算，矩阵系数照各自的取（BT.601 与
 * BT.709 的 YCbCr 矩阵不变）；有效原色相等时 vl 的原色矩阵就是单位阵，两条依据
 * 是电脑显卡的实测（对 BT.601 → BT.709 的 SDR 转换只换矩阵）与开发板的读数
 * （旧做法换原色后色块读数超差 31/64 块），写法见
 * rk3588gpu-win/docs/video/d3d11-video/video-processor/design.md 的"颜色管线"。 */
static inline uint32_t EffectivePrimaries(uint32_t primaries)
{
   return primaries == kVlPrimariesSmpte170m ? kVlPrimariesBt709 : primaries;
}

/* 两侧要不要做原色与传输特性的换算：两侧都由 2.0 版色彩空间给出（tone）且
 * 有效原色（EffectivePrimaries：SMPTE170M 按 BT.709 画）或传输特性不同。
 * BT.601 与 BT.709 之间只换矩阵系数，不做原色换算。 */
static inline bool ToneConversionNeeded(const VlColorSpace &in, const VlColorSpace &out)
{
   return in.tone && out.tone &&
          (EffectivePrimaries(in.primaries) != EffectivePrimaries(out.primaries) ||
           in.transfer != out.transfer);
}

/* 两侧颜色空间能不能画：要换算时两侧的传输特性都要是能换算的一档。原色的三种
 * （BT.709、SMPTE170M、BT.2020）都有原色矩阵 [参考: src/gallium/auxiliary/vl/
 * vl_csc.c:181-260 的 vl_csc_get_primaries_matrix]。回 kColorSpaceOk 或
 * kColorSpaceTransferUnsupported。 */
static inline uint32_t ToneConversionReason(const VlColorSpace &in, const VlColorSpace &out)
{
   if (!ToneConversionNeeded(in, out))
      return kColorSpaceOk;
   if (!TransferImplemented(in.transfer) || !TransferImplemented(out.transfer))
      return kColorSpaceTransferUnsupported;
   return kColorSpaceOk;
}

/* 2.0 的格式转换核对：两侧格式都要在表里且方向相符，两侧颜色空间都要
 * 能对照，颜色空间的类型（YCbCr 或 RGB）要与所在侧的格式一致——NV12 配
 * RGB 色彩空间、RGB 格式配 YCbCr 色彩空间都不算支持。矩阵、范围、原色与
 * 传输特性由绘制层的颜色管线换算（BuildColorPipeline）；传输特性要换算而有一侧
 * 是 HLG 时不支持。返回 ColorSpaceReason，kColorSpaceOk 表示支持；入口按返回的
 * 原因写日志。 */
static inline uint32_t CheckConversionReason(uint32_t input_format, uint32_t input_color_space,
                                             uint32_t output_format, uint32_t output_color_space)
{
   if (!(FormatSupportBits(input_format) & kFormatInput))
      return kColorSpaceBadFormat;
   if (!(FormatSupportBits(output_format) & kFormatOutput))
      return kColorSpaceBadFormat;
   VlColorSpace in = MapDxgiColorSpace(input_color_space);
   if (!in.valid)
      return in.reason;
   VlColorSpace out = MapDxgiColorSpace(output_color_space);
   if (!out.valid)
      return out.reason;
   if (in.is_yuv != FormatIsYuv(input_format))
      return kColorSpaceFormatMismatch;
   if (out.is_yuv != FormatIsYuv(output_format))
      return kColorSpaceFormatMismatch;
   return ToneConversionReason(in, out);
}

/* 是否支持；要用原因时调上面的函数。 */
static inline bool CheckConversion(uint32_t input_format, uint32_t input_color_space,
                                   uint32_t output_format, uint32_t output_color_space)
{
   return CheckConversionReason(input_format, input_color_space,
                                output_format, output_color_space) == kColorSpaceOk;
}

/* 一侧状态里记的是哪一版颜色空间：应用最后一次经哪一版接口设的。两版接口设的是
 * 同一项状态，后设的覆盖先设的 [推断：D3D 状态接口的通常语义，本机没有微软的
 * 原文]；都没设时按 11.1 版的缺省（全 0）。 */
enum ColorSpaceVersion {
   kColorSpaceVersion11 = 0,
   kColorSpaceVersion1 = 1
};

/* 一侧的颜色空间对照到 vl：按最后设置的版本取一版。2.0 版色彩空间的类型
 * （YCbCr 或 RGB）与所在侧的格式不符时不再拒绝，按 11.1 版全 0 的缺省画
 * （YCbCr 格式取 BT.601 限范围，RGB 格式取 BT.709 全范围）并置 type_fallback，
 * 绘制层对这一侧写一行说明：运行时不设颜色空间时给的就是 2.0 的 0
 * （RGB_FULL_G22_NONE_P709），应用没设而格式是 YUV 是常见情形，拒绝会让这类
 * 应用画不成（电脑显卡对这样的输入不拒绝）。11.1 版的对照按格式取类型，不会
 * 不符，一路不变。绘制层与入口只经这一个函数取颜色空间。 */
static inline VlColorSpace ResolveColorSpace(uint32_t color_space11, uint32_t color_space1,
                                             uint32_t version, uint32_t format)
{
   VlColorSpace cs;
   if (version == kColorSpaceVersion1) {
      cs = MapDxgiColorSpace(color_space1);
   } else {
      ColorSpace11 c;
      c.bits = color_space11;
      cs = MapColorSpace11(c, format);
   }
   if (cs.valid && cs.is_yuv != FormatIsYuv(format)) {
      ColorSpace11 zero;
      zero.bits = 0;
      cs = MapColorSpace11(zero, format);
      cs.type_fallback = true;
   }
   return cs;
}

/* ------------------------------------------------------------------ */
/* 状态结构与缺省值                                                    */
/* ------------------------------------------------------------------ */

/* D3D11_1DDI_VIDEO_FRAME_FORMAT 的原值
 * [SDK: um/d3d10umddi.h D3D11_1DDI_VIDEO_FRAME_FORMAT]。 */
enum FrameFormat {
   kFrameFormatProgressive = 0,
   kFrameFormatInterlacedTopFieldFirst = 1,
   kFrameFormatInterlacedBottomFieldFirst = 2
};

/* D3D11_1DDI_VIDEO_PROCESSOR_OUTPUT_RATE 的原值。 */
enum OutputRate {
   kOutputRateNormal = 0,
   kOutputRateHalf   = 1,
   kOutputRateCustom = 2
};

/* D3D11_1DDI_VIDEO_PROCESSOR_ROTATION 的原值。 */
enum Rotation {
   kRotationIdentity = 0,
   kRotation90       = 1,
   kRotation180      = 2,
   kRotation270      = 3
};

/* D3D11_1DDI_VIDEO_PROCESSOR_ALPHA_FILL_MODE 的原值。 */
enum AlphaFillMode {
   kAlphaFillOpaque       = 0,
   kAlphaFillBackground   = 1,
   kAlphaFillDestination  = 2,
   kAlphaFillSourceStream = 3
};

/* D3D11_1DDI_VIDEO_PROCESSOR_STEREO_FORMAT 的原值。立体不报能力，
 * 状态入口照收；这些值只用于参数核对与记录。 */
enum StereoFormat {
   kStereoFormatMono = 0,
   kStereoFormatHorizontal = 1,
   kStereoFormatVertical = 2,
   kStereoSeparate = 3,
   kStereoFormatMonoOffset = 4,
   kStereoFormatRowInterleaved = 5,
   kStereoFormatColumnInterleaved = 6,
   kStereoFormatCheckerboard = 7
};

/* D3D11_1DDI_VIDEO_PROCESSOR_STEREO_FLIP_MODE 的原值。 */
enum StereoFlipMode {
   kStereoFlipNone   = 0,
   kStereoFlipFrame0 = 1,
   kStereoFlipFrame1 = 2
};

/* 一个滤镜的状态：是否启用与整数取值。未启用时取值不起作用，
 * 缺省取该滤镜范围的缺省值。 */
struct FilterState {
   bool    enable;
   int32_t level;
};

/* 一路输入的状态。字段与 SetStream* 的入参一一对应。
 * 缺省值以运行时文档为准；文档没有写明的字段按入参的零值。 */
struct StreamState {
   uint32_t   frame_format;        /* 缺省 kFrameFormatProgressive */

   uint32_t   color_space;         /* 11.1 版，缺省全 0 */
   uint32_t   output_rate;         /* 缺省 kOutputRateNormal */
   bool       repeat_frame;        /* 缺省假 */
   Rational   custom_rate;         /* 缺省 0/0，只在 kOutputRateCustom 时有效 */

   bool       source_rect_enable;  /* 缺省假：读整幅输入 */
   Rect       source_rect;
   bool       dest_rect_enable;    /* 缺省假：不向输出写数据 */
   Rect       dest_rect;

   bool       alpha_enable;        /* 缺省假：不做平面 alpha 混合 */
   float      alpha;               /* 缺省 1.0；未启用时不参与计算 */

   uint32_t   palette_count;       /* 缺省 0 */
   uint32_t   palette[kPaletteEntries];

   bool       pixel_aspect_enable; /* 缺省假：方形像素 */
   Rational   source_aspect;       /* 缺省 1/1 */
   Rational   dest_aspect;         /* 缺省 1/1 */

   bool       luma_key_enable;     /* 缺省假 */
   float      luma_lower;          /* 缺省 0 */
   float      luma_upper;          /* 缺省 1 */

   bool       stereo_enable;       /* 缺省假 */
   uint32_t   stereo_format;       /* 缺省 kStereoFormatMono */
   bool       stereo_left_view_frame0;
   bool       stereo_base_view_frame0;
   uint32_t   stereo_flip_mode;    /* 缺省 0：不翻转 */
   int32_t    mono_offset;         /* 缺省 0 */

   bool       auto_processing;     /* 缺省真：允许驱动自动处理 */

   FilterState filters[kFilterIndexCount];

   bool       rotation_enable;     /* 缺省假 */
   uint32_t   rotation;            /* 缺省 kRotationIdentity */

   bool       mirror_enable;       /* 2.0，缺省假 */
   bool       mirror_horizontal;
   bool       mirror_vertical;

   uint32_t   color_space1;        /* 2.0 的 DXGI 色彩空间，缺省 0 */
   uint32_t   color_space_version; /* 最后设的是哪一版（ColorSpaceVersion），缺省 11.1 */
   bool       hdr_metadata_set;    /* 2.1 的 HDR 元数据已设置；不参与绘制 */
   bool       extension_set;       /* 扩展状态是否设置过；不参与绘制 */
};

/* 输出的状态。字段与 SetOutput* 的入参一一对应。
 * 背景色未设置时按黑色不透明处理；运行时文档没有写缺省颜色，
 * 这一条是本文档的取值。 */
struct OutputState {
   bool       target_rect_enable;  /* 缺省假：写整幅输出表面 */
   Rect       target_rect;

   bool       background_valid;    /* 缺省假：未设置，按黑色不透明 */
   bool       background_ycbcr;    /* 假时背景色按 RGBA 解释 */
   Color      background_color;    /* 缺省 {0, 0, 0, 1} */

   uint32_t   color_space;         /* 11.1 版，缺省全 0 */
   uint32_t   alpha_fill_mode;     /* 缺省 kAlphaFillOpaque */
   uint32_t   alpha_fill_stream;   /* 缺省 0 */

   bool       constriction_enable; /* 缺省假 */
   uint32_t   constriction_width;
   uint32_t   constriction_height;

   bool       stereo_enable;       /* 缺省假：输出单眼画面 */

   uint32_t   color_space1;        /* 2.0 的 DXGI 色彩空间，缺省 0 */
   uint32_t   color_space_version; /* 最后设的是哪一版（ColorSpaceVersion），缺省 11.1 */
   bool       shader_usage;        /* 2.0，缺省假 */
   bool       hdr_metadata_set;    /* 2.1，缺省假；不参与绘制 */
   bool       extension_set;       /* 扩展状态是否设置过；不参与绘制 */
};

/* 一个视频处理器对象的全部状态。 */
struct State {
   OutputState output;
   StreamState streams[kMaxStreams];
};

/* 一路输入的缺省值。 */
static inline void InitStreamState(StreamState *s)
{
   memset(s, 0, sizeof(*s));
   s->frame_format = kFrameFormatProgressive;
   s->output_rate = kOutputRateNormal;
   s->alpha = 1.0f;
   s->source_aspect.numerator = 1;
   s->source_aspect.denominator = 1;
   s->dest_aspect.numerator = 1;
   s->dest_aspect.denominator = 1;
   s->luma_upper = 1.0f;
   s->stereo_format = kStereoFormatMono;
   s->auto_processing = true;
   for (uint32_t i = 0; i < kFilterIndexCount; i++)
      s->filters[i].level = GetFilterRange(i).def;
   s->rotation = kRotationIdentity;
   s->color_space1 = kDxgiColorSpaceRgbFullG22NoneP709;
}

/* 输出的缺省值。 */
static inline void InitOutputState(OutputState *o)
{
   memset(o, 0, sizeof(*o));
   o->background_color.r = 0.0f;
   o->background_color.g = 0.0f;
   o->background_color.b = 0.0f;
   o->background_color.a = 1.0f;
   o->alpha_fill_mode = kAlphaFillOpaque;
   o->color_space1 = kDxgiColorSpaceRgbFullG22NoneP709;
}

/* 整个对象的缺省值：输出与 8 路输入都初始化。 */
static inline void InitState(State *st)
{
   InitOutputState(&st->output);
   for (uint32_t i = 0; i < kMaxStreams; i++)
      InitStreamState(&st->streams[i]);
}

/* ------------------------------------------------------------------ */
/* 矩形与旋转、镜像                                                    */
/* ------------------------------------------------------------------ */

static inline Rect MakeRect(int32_t left, int32_t top, int32_t right, int32_t bottom)
{
   Rect r;
   r.left = left;
   r.top = top;
   r.right = right;
   r.bottom = bottom;
   return r;
}

static inline Rect ZeroRect()
{
   return MakeRect(0, 0, 0, 0);
}

static inline bool RectEmpty(const Rect &r)
{
   return r.right <= r.left || r.bottom <= r.top;
}

static inline int64_t RectWidth(const Rect &r)
{
   return (int64_t)r.right - r.left;
}

static inline int64_t RectHeight(const Rect &r)
{
   return (int64_t)r.bottom - r.top;
}

static inline Rect IntersectRect(const Rect &a, const Rect &b)
{
   Rect r;
   r.left = a.left > b.left ? a.left : b.left;
   r.top = a.top > b.top ? a.top : b.top;
   r.right = a.right < b.right ? a.right : b.right;
   r.bottom = a.bottom < b.bottom ? a.bottom : b.bottom;
   if (RectEmpty(r))
      return ZeroRect();
   return r;
}

/* 矩形核对结果的状态。 */
enum RectStatus {
   kRectOk = 0,
   kRectEmpty = 1,
   kRectInverted = 2,
   kRectOutside = 3,
   kRectClipped = 4,
   kRectBadRotation = 5
};

struct RectResult {
   bool     valid;   /* 参数可接受；假表示写原因拒绝 */
   bool     draw;    /* 有可写的像素；假时不绘制 */
   uint32_t status;  /* 取 RectStatus */
   Rect     rect;    /* 换算或裁剪后的矩形 */
};

/* 源矩形。未启用时读整幅输入；启用时要求非空、四个边都在输入表面内，
 * 越界写原因拒绝。 */
static inline RectResult SourceRect(bool enable, const Rect &rect,
                                    uint32_t surface_width, uint32_t surface_height)
{
   RectResult out;
   out.valid = true;
   out.draw = true;
   out.status = kRectOk;
   Rect full = MakeRect(0, 0, (int32_t)surface_width, (int32_t)surface_height);
   if (!enable) {
      out.rect = full;
      return out;
   }
   if (rect.right < rect.left || rect.bottom < rect.top) {
      out.rect = ZeroRect();
      out.valid = false;
      out.draw = false;
      out.status = kRectInverted;
      return out;
   }
   if (RectEmpty(rect)) {
      out.rect = ZeroRect();
      out.valid = false;
      out.draw = false;
      out.status = kRectEmpty;
      return out;
   }
   if (rect.left < 0 || rect.top < 0 ||
       rect.right > (int32_t)surface_width || rect.bottom > (int32_t)surface_height) {
      out.rect = ZeroRect();
      out.valid = false;
      out.draw = false;
      out.status = kRectOutside;
      return out;
   }
   out.rect = rect;
   return out;
}

/* 目标矩形（一路输入写到输出表面的范围）。未启用时缺省是空矩形，
 * 不向输出写数据；启用时要求非空，超出输出表面的部分裁掉，整块在外时
 * 不绘制。裁剪后的矩形是缩放区域；与输出目标矩形是否相交只用来判断有没有
 * 可画的区域（见下面的 TargetRect），输出目标矩形本身由调用方当裁剪框。 */
static inline RectResult DestRect(bool enable, const Rect &rect,
                                  uint32_t output_width, uint32_t output_height)
{
   RectResult out;
   out.valid = true;
   out.draw = true;
   out.status = kRectOk;
   if (!enable) {
      out.rect = ZeroRect();
      out.draw = false;
      out.status = kRectEmpty;
      return out;
   }
   if (RectEmpty(rect)) {
      out.rect = ZeroRect();
      out.valid = false;
      out.draw = false;
      out.status = kRectEmpty;
      return out;
   }
   Rect surface = MakeRect(0, 0, (int32_t)output_width, (int32_t)output_height);
   Rect clipped = IntersectRect(rect, surface);
   if (RectEmpty(clipped)) {
      out.rect = ZeroRect();
      out.draw = false;
      out.status = kRectOutside;
      return out;
   }
   out.rect = clipped;
   if (clipped.left != rect.left || clipped.top != rect.top ||
       clipped.right != rect.right || clipped.bottom != rect.bottom)
      out.status = kRectClipped;
   return out;
}

/* 输出目标矩形（视频处理器在输出表面上绘制的位置）。未启用时写整幅
 * 输出表面；启用时要求非空，超出输出表面的部分裁掉，整块在外时不绘制。 */
static inline RectResult TargetRect(bool enable, const Rect &rect,
                                    uint32_t output_width, uint32_t output_height)
{
   RectResult out;
   out.valid = true;
   out.draw = true;
   out.status = kRectOk;
   Rect surface = MakeRect(0, 0, (int32_t)output_width, (int32_t)output_height);
   if (!enable) {
      out.rect = surface;
      return out;
   }
   if (RectEmpty(rect)) {
      out.rect = ZeroRect();
      out.valid = false;
      out.draw = false;
      out.status = kRectEmpty;
      return out;
   }
   Rect clipped = IntersectRect(rect, surface);
   if (RectEmpty(clipped)) {
      out.rect = ZeroRect();
      out.draw = false;
      out.status = kRectOutside;
      return out;
   }
   out.rect = clipped;
   if (clipped.left != rect.left || clipped.top != rect.top ||
       clipped.right != rect.right || clipped.bottom != rect.bottom)
      out.status = kRectClipped;
   return out;
}

/* 旋转与镜像组合后的方向。旋转按顺时针的 90 度步数；镜像在旋转之后
 * 施加，flip_horizontal、flip_vertical 是输出坐标下的翻转。四分之一转
 * 的两种角度把这一路输出的宽高对调（目标矩形的宽高），输出表面的尺寸
 * 不变。源矩形按旋转前的坐标给出，目标矩形按旋转后的坐标给出
 * [网页: https://learn.microsoft.com/en-us/windows/win32/api/d3d11/nf-d3d11-id3d11videocontext-videoprocessorsetstreamrotation]。 */
struct Orientation {
   bool     valid;
   uint32_t status;
   uint32_t rotation;
   bool     flip_horizontal;
   bool     flip_vertical;
   bool     swap_axes;
};

static inline Orientation ComputeOrientation(bool rotation_enable, uint32_t rotation,
                                              bool mirror_enable, bool flip_horizontal,
                                              bool flip_vertical)
{
   Orientation out;
   memset(&out, 0, sizeof(out));
   out.valid = true;
   out.status = kRectOk;
   if (rotation_enable && rotation > kRotation270) {
      out.valid = false;
      out.status = kRectBadRotation;
      return out;
   }
   out.rotation = rotation_enable ? rotation : kRotationIdentity;
   out.swap_axes = (out.rotation == kRotation90 || out.rotation == kRotation270);
   out.flip_horizontal = mirror_enable && flip_horizontal;
   out.flip_vertical = mirror_enable && flip_vertical;
   return out;
}

/* 设源矩形时的核对（VideoProcessorSetStreamSourceRect）：只拒空与反向。源矩形
 * 是相对输入表面的像素坐标，设值时还不知道之后交来的是哪一张表面；是否越过
 * 表面在绘制时按真实的输入视图核（PlanLayer → SourceRect）。按枚举器的内容
 * 描述核会拒掉大于内容描述而在表面内的矩形（例如 1088 行的解码表面）。回
 * RectStatus。 */
static inline uint32_t SourceRectSetVerdict(const Rect &rect)
{
   if (rect.right < rect.left || rect.bottom < rect.top)
      return kRectInverted;
   if (RectEmpty(rect))
      return kRectEmpty;
   return kRectOk;
}

/* ------------------------------------------------------------------ */
/* alpha 填充                                                          */
/* ------------------------------------------------------------------ */

/* 平面 alpha 的核对结果。 */
enum AlphaCheck {
   kAlphaInRange = 0,
   kAlphaBelow = 1,
   kAlphaAbove = 2,
   kAlphaNan = 3
};

/* 核对平面 alpha；有效范围是闭区间 [0, 1]。 */
static inline uint32_t CheckAlpha(float alpha)
{
   if (alpha != alpha)
      return kAlphaNan;
   if (alpha < 0.0f)
      return kAlphaBelow;
   if (alpha > 1.0f)
      return kAlphaAbove;
   return kAlphaInRange;
}

/* 裁到 [0, 1]；非数按 1.0。 */
static inline float ClampAlpha(float alpha)
{
   if (alpha != alpha)
      return 1.0f;
   if (alpha < 0.0f)
      return 0.0f;
   if (alpha > 1.0f)
      return 1.0f;
   return alpha;
}

/* alpha 填充的判定结果。
 *   write_alpha 为真时背景连同 alpha 一起写（alpha 一项）；为假时背景只写颜色，
 *   保留目标表面原有的 alpha（DESTINATION 与 SOURCE_STREAM）；
 *   use_pixel_alpha 为真表示输出 alpha 取自 stream_index 那一路输入
 *   （SOURCE_STREAM）。这一路本次画没画、格式有没有 alpha 只有绘制层知道，三种
 *   情况由绘制层（VideoCoreVp.cpp 的 VideoCoreVpBlt）按下面 ResolveAlphaFill 的
 *   说明分别处理。 */
struct AlphaPlan {
   bool     valid;
   uint32_t status;
   bool     write_alpha;
   bool     use_pixel_alpha;
   bool     clamped;
   uint32_t mode;
   uint32_t stream_index;
   float    alpha;
};

enum AlphaPlanStatus {
   kAlphaPlanOk = 0,
   kAlphaPlanBadMode = 1,
   kAlphaPlanBadStream = 2
};

/* 由输出状态与各路输入状态算出本次绘制的 alpha 来源：
 *   OPAQUE：输出 alpha 固定 1.0；
 *   BACKGROUND：取背景色的 alpha，未设置背景色时按 1.0；
 *   DESTINATION：不写 alpha，保留目标表面原值；
 *   SOURCE_STREAM：原文是"alpha 取自那一路输入，经缩放拷到这一路的目标矩形；
 *   这一路没有 alpha 数据时，输出目标矩形里的 alpha 置为不透明；这一路未启用或
 *   源矩形为空时，输出目标矩形里的 alpha 不改"
 *   [参考: ext-src/ms-learn-dxva-api/ne-d3d11-d3d11_video_processor_alpha_fill_mode.md:69-73]
 *   [参考: ext-src/ms-learn-dxva-api/ne-dxvahd-dxvahd_alpha_fill_mode.md:71-73]。
 *   绘制层照这三句分三种情况：这一路画了且格式带 alpha 时，背景只写颜色，叠完
 *   各层后把这一路按同一源矩形、目标矩形、旋转与镜像再画一遍、只写 alpha；这一路
 *   画了而格式不带 alpha 时，背景连同 alpha 1.0 写满输出目标矩形；这一路本次没有
 *   画（未启用、不在本次调用的流里、源矩形为空）时背景只写颜色。原文没有说第一种
 *   情况下这一路目标矩形之外的 alpha，本驱动不改它们 [推断]。这里只给流号，
 *   alpha 一项记 1.0（第二种情况写的值），write_alpha 记假（第一、三种情况）。
 * 填充流号按状态数组的固定 8 项判：D3D 只要求它小于 MaxStreamStates。 */
static inline AlphaPlan ResolveAlphaFill(const OutputState &output,
                                          const StreamState *streams)
{
   AlphaPlan plan;
   memset(&plan, 0, sizeof(plan));
   plan.valid = true;
   plan.status = kAlphaPlanOk;
   plan.mode = output.alpha_fill_mode;
   switch (output.alpha_fill_mode) {
   case kAlphaFillOpaque:
      plan.alpha = 1.0f;
      plan.write_alpha = true;
      break;
   case kAlphaFillBackground:
      plan.alpha = output.background_valid ? ClampAlpha(output.background_color.a) : 1.0f;
      if (output.background_valid && CheckAlpha(output.background_color.a) != kAlphaInRange)
         plan.clamped = true;
      plan.write_alpha = true;
      break;
   case kAlphaFillDestination:
      plan.write_alpha = false;
      plan.alpha = 0.0f;
      break;
   case kAlphaFillSourceStream:
      if (output.alpha_fill_stream >= (uint32_t)kMaxStreams) {
         plan.valid = false;
         plan.status = kAlphaPlanBadStream;
         break;
      }
      plan.stream_index = output.alpha_fill_stream;
      plan.alpha = 1.0f;
      plan.write_alpha = false;
      plan.use_pixel_alpha = true;
      break;
   default:
      plan.valid = false;
      plan.status = kAlphaPlanBadMode;
      break;
   }
   return plan;
}

/* 输出没有 alpha 通道（NV12）时，这次的 alpha 填充是不是"要了却没得到"。
 * 没有 alpha 通道的表面按不透明显示：要写的 alpha 是 1.0（OPAQUE，或
 * BACKGROUND 取到 1.0）时结果与要求相同，DESTINATION 本来就不写，这几种都不
 * 算。只有背景要写小于 1.0 的 alpha 才算没生效。SOURCE_STREAM 的 alpha 逐像素
 * 取自输入，在这里看不到，不算。 */
static inline bool AlphaFillNotApplied(const AlphaPlan &plan,
                                       bool output_has_alpha)
{
   if (output_has_alpha || !plan.valid || !plan.write_alpha)
      return false;
   return plan.alpha < 1.0f;
}

/* ------------------------------------------------------------------ */
/* 去隔行、图层几何、滤镜                                              */
/* ------------------------------------------------------------------ */

/* 去隔行方式。取值与 vl 的 vl_compositor_deinterlace 一致（0 不处理、
 * 2 顶场、3 底场），绘制层按同名常量转交；本头不引 vl 的头。 */
enum BltDeinterlace {
   kBltDeinterlaceNone       = 0,
   kBltDeinterlaceBobTop     = 2,
   kBltDeinterlaceBobBottom  = 3
};

enum DeinterlaceStatus {
   kDeinterlaceOk            = 0,
   kDeinterlaceBadFrameFormat = 1,
   kDeinterlaceBadOutputIndex = 2,
   kDeinterlaceExtraFrames   = 3
};

struct DeinterlacePlan {
   bool     valid;
   uint32_t status;
   uint32_t mode;        /* 取 BltDeinterlace */
   bool     interlaced;  /* 源按隔行处理：合成器要按场取样 */
};

/* 由帧格式与输出帧号选去隔行方式。
 *   逐行：不处理，OutputIndex 只接受 0（1 会取到不存在的第二场）；
 *   顶场优先：OutputIndex 0 取顶场，1 取底场；
 *   底场优先：OutputIndex 0 取底场，1 取顶场；
 *   两个都按 bob 处理：一个输入帧产生一个输出帧，只取一场。
 * 能力报的过去与将来帧数都是 0，运行时给了别的值说明调用方按多帧去隔行
 * 使用，本驱动不做，写原因拒绝。帧格式不在三个值之内同样拒绝。 */
static inline DeinterlacePlan ResolveDeinterlace(uint32_t frame_format,
                                                 uint32_t output_index,
                                                 uint32_t ref_frames)
{
   DeinterlacePlan plan;
   memset(&plan, 0, sizeof(plan));
   plan.valid = true;
   plan.status = kDeinterlaceOk;
   plan.mode = kBltDeinterlaceNone;
   if (ref_frames != 0) {
      plan.valid = false;
      plan.status = kDeinterlaceExtraFrames;
      return plan;
   }
   if (frame_format == kFrameFormatProgressive) {
      if (output_index != 0) {
         plan.valid = false;
         plan.status = kDeinterlaceBadOutputIndex;
      }
      return plan;
   }
   if (frame_format != kFrameFormatInterlacedTopFieldFirst &&
       frame_format != kFrameFormatInterlacedBottomFieldFirst) {
      plan.valid = false;
      plan.status = kDeinterlaceBadFrameFormat;
      return plan;
   }
   if (output_index > 1) {
      plan.valid = false;
      plan.status = kDeinterlaceBadOutputIndex;
      return plan;
   }
   plan.interlaced = true;
   const bool top_field_first = frame_format == kFrameFormatInterlacedTopFieldFirst;
   const bool want_top = top_field_first ? (output_index == 0) : (output_index == 1);
   plan.mode = want_top ? kBltDeinterlaceBobTop : kBltDeinterlaceBobBottom;
   return plan;
}

/* DeinterlaceStatus 的短名与说明，供拒绝行的 reason= 与括号里的原因（D3D11 与
 * DXVA2、DXVA-HD 两个 D3D9 入口共用）。不认识的取值回 "unknown"。纯函数。 */
static inline const char *DeinterlaceStatusName(uint32_t status)
{
   switch (status) {
   case kDeinterlaceOk:             return "ok";
   case kDeinterlaceBadFrameFormat: return "frame-format";
   case kDeinterlaceBadOutputIndex: return "output-index";
   case kDeinterlaceExtraFrames:    return "ref-frames";
   default:                         return "unknown";
   }
}

static inline const char *DeinterlaceStatusText(uint32_t status)
{
   switch (status) {
   case kDeinterlaceOk:
      return "no rejection";
   case kDeinterlaceBadFrameFormat:
      return "the frame format is not progressive, top field first or "
             "bottom field first";
   case kDeinterlaceBadOutputIndex:
      return "the output index names a field the frame does not have "
             "(0 for progressive, 0 or 1 for interlaced)";
   case kDeinterlaceExtraFrames:
      return "past or future reference frames are given, multi-frame "
             "deinterlacing is not reported";
   default:
      return "unknown status";
   }
}

/* 交给 ResolveDeinterlace 第三个参数的值：调用方给了过去或将来的参考帧时为 1，
 * 都没有时为 0。ResolveDeinterlace 只看它是否为 0；两个 32 位帧数直接相加时，
 * 和恰为 2^32 会回绕成 0（例如过去 1 帧、将来 0xFFFFFFFF 帧），多帧去隔行的请求
 * 就被当成没有参考帧收下。D3D11、D3D12 与 DXVA-HD 三个入口都用这个函数换算。
 * 纯函数。 */
static inline uint32_t DeinterlaceRefFrames(uint32_t past_frames,
                                            uint32_t future_frames)
{
   return (past_frames != 0u || future_frames != 0u) ? 1u : 0u;
}

/* 去隔行的四个能力位：混合、bob、自适应、运动补偿。D3D11 的
 * D3D11_1DDI_VIDEO_PROCESSOR_CONVERSION_CAPS 与 DXVA-HD 的 DXVAHDDDI_PROCESSOR_CAPS
 * 这四位同值 [SDK: um/d3d10umddi.h 与 um/d3dumddi.h 的同名枚举]。 */
static const uint32_t kConversionDeinterlaceMask =
   kConversionBlend | kConversionBob | kConversionAdaptive |
   kConversionMotionCompensation;

/* 一层按 ResolveDeinterlace 的计划取场画（隔行帧），而创建它的处理器在能力里
 * 没有报任何去隔行方式（DXVA-HD 的逐行处理器，ProcessorCaps 为 0）时为真。
 * 两个前端对隔行帧都按同一份计划以 bob 画（一个输入帧出一个输出帧），不因处理器
 * 的能力拒绝；为真时调用方写一行未按能力处理（NOT-APPLIED）。D3D11 唯一的一项
 * 速率转换报 bob，恒为假。纯函数。 */
static inline bool DeinterlaceBeyondCaps(const DeinterlacePlan &plan,
                                         uint32_t conversion_caps)
{
   return plan.valid && plan.interlaced &&
          (conversion_caps & kConversionDeinterlaceMask) == 0;
}

/* 退回 bob 的原因。refs-missing 与 DDI 原文一致（参考帧不够时用 bob）；
 * hw-unavailable 是 IEP2 节点不可用或 VideoVpHw 关；format 是输入不是 NV12；
 * size 是宽或高为 0 或超出 IEP2 的上界。none 表示没有退回。 */
enum DeinterlaceFallback {
   kFallbackNone = 0,
   kFallbackRefsMissing,
   kFallbackHwUnavailable,
   kFallbackFormat,
   kFallbackSize
};

/* 原因的短词（日志行用）。 */
static inline const char *
DeinterlaceFallbackText(DeinterlaceFallback f)
{
   switch (f) {
   case kFallbackRefsMissing:   return "refs-missing";
   case kFallbackHwUnavailable: return "hw-unavailable";
   case kFallbackFormat:        return "format";
   case kFallbackSize:          return "size";
   default:                     return "none";
   }
}

/* 一次去隔行判定的输入。kind 是调用方建处理器时用的速率转换项
 * （RateConversionKind）；frame_format 与 output_index 取 DDI 的同名字段；
 * past_frames 与 future_frames 是调用方给这一路的参考帧数；input_format 是输入的
 * DXGI 格式（DxgiFormat）；宽、高是这一路的像素尺寸；hw_available 是 IEP2 可用
 * 判定的结果（VideoCaps.h 的 Iep2Available）。 */
struct DeinterlaceHwRequest {
   uint32_t kind;
   uint32_t frame_format;
   uint32_t output_index;
   uint32_t past_frames;
   uint32_t future_frames;
   uint32_t input_format;
   uint32_t width;
   uint32_t height;
   bool     hw_available;
};

/* 一次去隔行判定的结果。base 是绘制层要的场选择（退回 bob 时按它取场；IEP2 时
 * interlaced 为假、mode 为不处理，因为 IEP2 的输出是逐行帧）。use_iep2 为真时先交
 * IEP2 作业、把这一路的输入换成它输出的那一帧。field_order 是场序寄存器的取值
 * （0 顶场优先、1 底场优先）；use_dst 取哪一个输出（0 顶场帧、1 底场帧）；
 * past_index 与 future_index 是按时间次序排的参考帧数组里要取的项；fallback 记
 * 退回 bob 的原因（DeinterlaceFallback），没有退回时为 kFallbackNone。 */
struct DeinterlaceHwPlan {
   DeinterlacePlan base;
   bool     use_iep2;
   uint32_t field_order;
   uint32_t use_dst;
   uint32_t past_index;
   uint32_t future_index;
   uint32_t fallback;
};

/* IEP2 的尺寸上界（与 rkiep2 库的 IEP2_MAX_WIDTH / IEP2_MAX_HEIGHT 同值；本头不
 * 包含那个库的头）。 */
enum { kDeintMaxWidth = 1920, kDeintMaxHeight = 1088 };

/* 由速率转换项、帧格式、输出帧号、参考帧、输入格式与尺寸选去隔行方式。判定次序
 * 固定：
 *   1. 按 bob 项建（kind 不是自适应）：参考帧数经 DeinterlaceRefFrames 换算后
 *      调用 ResolveDeinterlace，给了参考帧就按 kDeinterlaceExtraFrames 拒绝，结果与
 *      起点逐字段相同；
 *   2. 按自适应项建：帧格式不在三个值之内拒绝（BadFrameFormat）；输出帧号超过 1，
 *      或逐行而输出帧号非 0，拒绝（BadOutputIndex）；逐行不处理（给了参考帧也不
 *      拒绝：不用）；
 *   3. 隔行：过去或将来帧数为 0 → bob（refs-missing）；IEP2 不可用 → bob
 *      （hw-unavailable）；输入不是 NV12 → bob（format）；宽或高为 0 或超出上界 →
 *      bob（size）；其余交 IEP2；
 *   4. IEP2 时输出帧号 0、1 依次取顶场帧、底场帧（底场优先时对调，与 bob 的取场
 *      规则相同）；场序寄存器顶场优先写 0、底场优先写 1；过去帧取数组最后一项、
 *      将来帧取第一项（参考帧数组按时间次序排列）。
 * 退回 bob 时 base 等于 ResolveDeinterlace(frame_format, output_index, 0)：bob 的
 * 场选择不受参考帧数影响。 */
static inline DeinterlaceHwPlan ResolveDeinterlaceHw(const DeinterlaceHwRequest &r)
{
   DeinterlaceHwPlan plan;
   memset(&plan, 0, sizeof(plan));
   plan.fallback = kFallbackNone;

   if (r.kind != (uint32_t)kRateKindAdaptive) {
      plan.base = ResolveDeinterlace(
         r.frame_format, r.output_index,
         DeinterlaceRefFrames(r.past_frames, r.future_frames));
      return plan;
   }

   plan.base = ResolveDeinterlace(r.frame_format, r.output_index, 0);
   if (!plan.base.valid)
      return plan; /* 拒绝：帧格式或输出帧号 */
   if (r.frame_format == kFrameFormatProgressive)
      return plan; /* 逐行：不处理，给了参考帧也不拒绝 */

   if (r.past_frames == 0u || r.future_frames == 0u) {
      plan.fallback = kFallbackRefsMissing;
      return plan;
   }
   if (!r.hw_available) {
      plan.fallback = kFallbackHwUnavailable;
      return plan;
   }
   if (r.input_format != (uint32_t)DxgiNv12) {
      plan.fallback = kFallbackFormat;
      return plan;
   }
   if (r.width == 0u || r.height == 0u ||
       r.width > (uint32_t)kDeintMaxWidth || r.height > (uint32_t)kDeintMaxHeight) {
      plan.fallback = kFallbackSize;
      return plan;
   }

   const bool top_field_first = r.frame_format == kFrameFormatInterlacedTopFieldFirst;
   plan.use_iep2 = true;
   plan.field_order = top_field_first ? 0u : 1u;
   const bool want_top = top_field_first ? (r.output_index == 0u)
                                         : (r.output_index == 1u);
   plan.use_dst = want_top ? 0u : 1u;
   plan.past_index = r.past_frames - 1u;
   plan.future_index = 0u;
   plan.base.interlaced = false;
   plan.base.mode = kBltDeinterlaceNone;
   return plan;
}

/* 交换矩形的 x 或 y 两端；用于镜像：绘制层的四个顶点只按旋转摆放，翻转由
 * 源矩形的取样方向表达。 */
static inline Rect SwapRectEnds(const Rect &r, bool swap_u, bool swap_v)
{
   Rect out = r;
   if (swap_u) {
      out.left = r.right;
      out.right = r.left;
   }
   if (swap_v) {
      out.top = r.bottom;
      out.bottom = r.top;
   }
   return out;
}

/* 一路输入在输出上的完整几何。src 是施加镜像换端后的源矩形（输入表面
 * 坐标，旋转前），dst 是目标矩形（输出坐标，旋转后，已裁到输出表面内）。 */
struct LayerPlan {
   bool     valid;
   bool     draw;
   uint32_t status;
   Rect     src;
   Rect     dst;
   uint32_t rotation;
   bool     swap_axes;
   bool     flip_horizontal;
   bool     flip_vertical;
};

/* 由源矩形、目标矩形、旋转与镜像算出绘制用的几何。
 * 旋转按顺时针 90 度步数，90 与 270 交换这一路输出的宽高；目标矩形由应用
 * 按旋转后的坐标给出。镜像在输出坐标下定义，翻转轴按旋转换算：0 度与
 * 180 度时水平翻转交换源矩形的 x 两端、垂直翻转交换 y 两端；90 度与 270
 * 度时输出水平轴对应输入垂直轴，水平翻转交换 y 两端、垂直翻转交换 x 两端。
 * 任一矩形不可接受时 valid 为假，绘制层按原因拒绝。 */
static inline LayerPlan PlanLayer(bool src_enable, const Rect &src_rect,
                                  uint32_t input_width, uint32_t input_height,
                                  bool dst_enable, const Rect &dst_rect,
                                  uint32_t output_width, uint32_t output_height,
                                  bool rotation_enable, uint32_t rotation,
                                  bool mirror_enable, bool flip_horizontal,
                                  bool flip_vertical)
{
   LayerPlan plan;
   memset(&plan, 0, sizeof(plan));
   plan.valid = false;
   const RectResult src = SourceRect(src_enable, src_rect, input_width, input_height);
   if (!src.valid) {
      plan.status = src.status;
      return plan;
   }
   const RectResult dst = DestRect(dst_enable, dst_rect, output_width, output_height);
   if (!dst.valid) {
      plan.status = dst.status;
      return plan;
   }
   const Orientation o = ComputeOrientation(rotation_enable, rotation, mirror_enable,
                                            flip_horizontal, flip_vertical);
   if (!o.valid) {
      plan.status = o.status;
      return plan;
   }
   const bool swap_u = o.swap_axes ? o.flip_vertical : o.flip_horizontal;
   const bool swap_v = o.swap_axes ? o.flip_horizontal : o.flip_vertical;
   plan.valid = true;
   plan.draw = dst.draw;
   plan.status = kRectOk;
   plan.src = SwapRectEnds(src.rect, swap_u, swap_v);
   plan.dst = dst.rect;
   plan.rotation = o.rotation;
   plan.swap_axes = o.swap_axes;
   plan.flip_horizontal = o.flip_horizontal;
   plan.flip_vertical = o.flip_vertical;
   return plan;
}

/* 一层混合时的系数是每像素 alpha 乘平面 alpha（调色板 alpha 不报，按 1.0）：
 * Cd = Cs·(As·Ap) + Cd·(1 − As·Ap) [网页: https://learn.microsoft.com/en-us/
 * windows/win32/api/d3d11/nf-d3d11-id3d11videocontext-videoprocessorsetstreamalpha；
 * https://learn.microsoft.com/en-us/windows/win32/api/dxvahd/
 * ns-dxvahd-dxvahd_stream_state_alpha_data]。两页把 Enable 写作"是否做 alpha
 * 混合"、缺省不做，因此每像素 alpha 只在这一路启用了流 alpha、格式带 alpha 通道
 * 时参与；opaque 为真的一路（DXVA2 的主流，"主流的像素总是不透明" [网页:
 * https://learn.microsoft.com/en-us/windows/win32/medfound/dxva-video-processing]）
 * 不参与。 */
static inline bool StreamPixelAlpha(const StreamState &s, uint32_t dxgi, bool opaque)
{
   return s.alpha_enable && !opaque && FormatHasAlpha(dxgi);
}

/* 一层的平面 alpha：未启用按 1.0，越界裁到 [0, 1]。 */
static inline float StreamPlanarAlpha(const StreamState &s)
{
   return s.alpha_enable ? ClampAlpha(s.alpha) : 1.0f;
}

/* 颜色矩阵，与 vl_csc_matrix 同布局：三行四列，前三列是 3×3 的系数，
 * 第四列是偏移。绘制层算完直接写进合成器状态包的 csc_matrix。 */
struct ColorMatrix {
   float m[3][4];
};

static inline ColorMatrix IdentityColorMatrix()
{
   ColorMatrix out;
   memset(&out, 0, sizeof(out));
   for (int i = 0; i < 3; i++)
      out.m[i][i] = 1.0f;
   return out;
}

/* 四个可调滤镜的有效系数。any 表示至少一项启用（入口据此写日志）；
 * brightness、contrast、saturation 已换算成倍数，hue 以度为单位。 */
struct FilterParams {
   bool  any;
   float brightness;
   float contrast;
   float hue_degrees;
   float saturation;
};

/* 未启用或未报的滤镜取中性值：亮度 0、对比度 1、色调 0、饱和度 1。
 * 取值的范围裁到各滤镜报的范围；未报的四个滤镜不参与。 */
static inline FilterParams ResolveFilters(const FilterState *filters)
{
   FilterParams p;
   memset(&p, 0, sizeof(p));
   p.contrast = 1.0f;
   p.saturation = 1.0f;
   if (filters == nullptr)
      return p;
   for (uint32_t i = 0; i < kFilterIndexCount; i++) {
      if (filters[i].enable)
         p.any = true;
   }
   if (filters[kFilterIndexBrightness].enable) {
      FilterRange r = GetFilterRange(kFilterIndexBrightness);
      int32_t v = filters[kFilterIndexBrightness].level;
      if (v < r.minimum) v = r.minimum;
      if (v > r.maximum) v = r.maximum;
      p.brightness = FilterMultiplier(kFilterIndexBrightness, v);
   }
   if (filters[kFilterIndexContrast].enable) {
      FilterRange r = GetFilterRange(kFilterIndexContrast);
      int32_t v = filters[kFilterIndexContrast].level;
      if (v < r.minimum) v = r.minimum;
      if (v > r.maximum) v = r.maximum;
      p.contrast = FilterMultiplier(kFilterIndexContrast, v);
   }
   if (filters[kFilterIndexHue].enable) {
      FilterRange r = GetFilterRange(kFilterIndexHue);
      int32_t v = filters[kFilterIndexHue].level;
      if (v < r.minimum) v = r.minimum;
      if (v > r.maximum) v = r.maximum;
      p.hue_degrees = FilterMultiplier(kFilterIndexHue, v);
   }
   if (filters[kFilterIndexSaturation].enable) {
      FilterRange r = GetFilterRange(kFilterIndexSaturation);
      int32_t v = filters[kFilterIndexSaturation].level;
      if (v < r.minimum) v = r.minimum;
      if (v > r.maximum) v = r.maximum;
      p.saturation = FilterMultiplier(kFilterIndexSaturation, v);
   }
   return p;
}

/* 四项滤镜在 RGB 域上的 3×3 系数与偏移，按色调、饱和度、对比度、亮度的
 * 次序作用：
 *   色调：把 RGB 换成 BT.601 的亮度与两个色差（Cb、Cr），把色差对旋转
 *         角度，再换回 RGB；
 *   饱和度：以 BT.601 亮度为轴缩放颜色分量；
 *   对比度：以 0.5 为中心缩放，偏移 0.5 ×（1 − 对比度）；
 *   亮度：直接加到三个分量上。
 * 亮度权重取 BT.601（0.299、0.587、0.114），与矩阵系数无关：滤镜是驱动
 * 自定的幅度，取一套固定权重使同一取值在任何输入上都得到同样的画面变化。 */
static inline void FilterRgbMatrix(const FilterParams &p, float f3[3][3], float off[3])
{
   for (int i = 0; i < 3; i++) {
      for (int j = 0; j < 3; j++)
         f3[i][j] = (i == j) ? 1.0f : 0.0f;
      off[i] = 0.0f;
   }

   static const float luma[3] = { 0.299f, 0.587f, 0.114f };
   /* BT.601 亮度与色差的正反变换。 */
   static const float to_ycc[3][3] = {
      { 0.299f, 0.587f, 0.114f },
      { -0.168736f, -0.331264f, 0.5f },
      { 0.5f, -0.418688f, -0.081312f }
   };
   static const float to_rgb[3][3] = {
      { 1.0f, 0.0f, 1.402f },
      { 1.0f, -0.344136f, -0.714136f },
      { 1.0f, 1.772f, 0.0f }
   };

   if (p.hue_degrees != 0.0f) {
      const float rad = p.hue_degrees * 3.14159265358979f / 180.0f;
      float cs = cosf(rad);
      float sn = sinf(rad);
      float rot[3][3] = {
         { 1.0f, 0.0f, 0.0f },
         { 0.0f, cs, -sn },
         { 0.0f, sn, cs }
      };
      float m[3][3];
      for (int i = 0; i < 3; i++) {
         for (int j = 0; j < 3; j++) {
            float sum = 0.0f;
            for (int k = 0; k < 3; k++)
               sum += rot[i][k] * to_ycc[k][j];
            m[i][j] = sum;
         }
      }
      for (int i = 0; i < 3; i++) {
         for (int j = 0; j < 3; j++) {
            float sum = 0.0f;
            for (int k = 0; k < 3; k++)
               sum += to_rgb[i][k] * m[k][j];
            f3[i][j] = sum;
         }
      }
   }

   if (p.saturation != 1.0f) {
      float m[3][3];
      for (int i = 0; i < 3; i++) {
         for (int j = 0; j < 3; j++)
            m[i][j] = (i == j ? p.saturation : 0.0f) + (1.0f - p.saturation) * luma[j];
      }
      float out[3][3];
      for (int i = 0; i < 3; i++) {
         for (int j = 0; j < 3; j++) {
            float sum = 0.0f;
            for (int k = 0; k < 3; k++)
               sum += m[i][k] * f3[k][j];
            out[i][j] = sum;
         }
      }
      memcpy(f3, out, sizeof(out));
   }

   if (p.contrast != 1.0f) {
      for (int i = 0; i < 3; i++) {
         for (int j = 0; j < 3; j++)
            f3[i][j] *= p.contrast;
         off[i] += 0.5f * (1.0f - p.contrast);
      }
   }

   for (int i = 0; i < 3; i++)
      off[i] += p.brightness;
}

/* 两个颜色矩阵的复合：结果先经 before 再经 after，偏移一并合成。
 *   out = after ∘ before。 */
static inline ColorMatrix
ComposeColorMatrices(const ColorMatrix &after, const ColorMatrix &before)
{
   ColorMatrix out;
   for (int i = 0; i < 3; i++) {
      for (int j = 0; j < 3; j++) {
         float sum = 0.0f;
         for (int k = 0; k < 3; k++)
            sum += after.m[i][k] * before.m[k][j];
         out.m[i][j] = sum;
      }
      float bias = after.m[i][3];
      for (int k = 0; k < 3; k++)
         bias += after.m[i][k] * before.m[k][3];
      out.m[i][3] = bias;
   }
   return out;
}

/* 四项滤镜的矩阵形式：前三列是系数，第四列是偏移。 */
static inline ColorMatrix FilterColorMatrix(const FilterParams &p)
{
   float f3[3][3];
   float off[3];
   FilterRgbMatrix(p, f3, off);
   ColorMatrix out;
   for (int i = 0; i < 3; i++) {
      for (int j = 0; j < 3; j++)
         out.m[i][j] = f3[i][j];
      out.m[i][3] = off[i];
   }
   return out;
}

/* 当基础矩阵的输出是 RGB 时（YUV 转 RGB），滤镜作用在它的输出上，
 * 合成次序是滤镜 ∘ 基础矩阵。 */
static inline ColorMatrix ApplyFilters(const ColorMatrix &base, const FilterParams &p)
{
   if (!p.any)
      return base;
   return ComposeColorMatrices(FilterColorMatrix(p), base);
}

/* 用颜色矩阵变换一个颜色，结果去掉第四列以外的裁切。背景色与测试用。 */
static inline void TransformColor(const ColorMatrix &m, const Color &c, float out[3])
{
   const float in[4] = { c.r, c.g, c.b, 1.0f };
   for (int i = 0; i < 3; i++) {
      float sum = 0.0f;
      for (int j = 0; j < 4; j++)
         sum += m.m[i][j] * in[j];
      out[i] = sum;
   }
}

/* ---- 颜色管线 ----
 * 一路输入画到绘制目标（输出表面，或 NV12 输出的 RGB 中间表面）按三段换算：
 *   解码半：输入的 YCbCr（或 RGB）按输入一侧的矩阵与标称范围还原成全范围的
 *           非线性 RGB（DecodeToFullRgb）；滤镜作用在这一步之后；
 *   原色与传输特性：两侧都是 2.0 版色彩空间且原色或传输特性不同时，先按输入的
 *           传输特性解码到线性光，乘原色矩阵，再按目标的传输特性编码；
 *   编码半：全范围 RGB 按目标一侧的格式与范围编码（EncodeFromFullRgb）。
 * 不换算原色与传输特性时三段合成一个 3×4 矩阵。两半的公式与 vl 的颜色矩阵
 * 接口相同 [参考: src/gallium/auxiliary/vl/vl_csc.c:51-178]，只是每一半按自己
 * 那一侧是不是 YCbCr 选亮度或色度的范围：vl 的输出段按输入一侧选，RGB 画到限
 * 范围 RGB 时 G、B 两行取了色度的缩放与偏移，两侧都是 YCbCr 时色度也偏。 */

/* 矩阵系数的两个权重 Kr、Kb（与 vl_csc.c 的 cr、cb 相同）。 */
static inline void MatrixWeights(uint32_t matrix, float *kr, float *kb)
{
   switch (matrix) {
   case kVlMatrixBt470bg:
   case kVlMatrixSmpte170m:
      *kr = 0.299f;
      *kb = 0.114f;
      break;
   case kVlMatrixBt2020Ncl:
      *kr = 0.2627f;
      *kb = 0.0593f;
      break;
   case kVlMatrixBt709:
   default:
      *kr = 0.2126f;
      *kb = 0.0722f;
      break;
   }
}

/* 一个对角矩阵加偏移：out = scale × in + bias（逐分量）。 */
static inline ColorMatrix DiagonalColorMatrix(const float scale[3], const float bias[3])
{
   ColorMatrix m;
   memset(&m, 0, sizeof(m));
   for (int i = 0; i < 3; i++) {
      m.m[i][i] = scale[i];
      m.m[i][3] = bias[i];
   }
   return m;
}

/* 一侧的标称范围在取样值上的四个端点（vl_csc.c 的 r_min、r_max、c_mid、c_max）：
 * 8 位下即 16/255、235/255、128/255、240/255。 */
struct RangePoints {
   float r_min;
   float r_max;
   float c_mid;
   float c_max;
};

static inline RangePoints RangePointsOf(uint32_t bpc)
{
   const float full = (float)(1u << bpc);
   const float scale = full / (full - 1.0f);
   RangePoints p;
   p.r_min = 16.0f / 256.0f * scale;
   p.r_max = 235.0f / 256.0f * scale;
   p.c_mid = 128.0f / 256.0f * scale;
   p.c_max = 240.0f / 256.0f * scale;
   return p;
}

/* 解码半：一侧的取样值换成全范围、非线性的 RGB。
 *   YCbCr：先把亮度还原到 [0, 1]、色度还原到 [-0.5, 0.5]（限范围按 16～235 与
 *          16～240，全范围只移色度的中点），再乘 YCbCr 到 RGB 的矩阵；
 *   RGB：  限范围按 16～235 展开到 [0, 1]，全范围不变。
 * bpc 是这一侧格式的分量位宽（FormatBitsPerChannel）。 */
static inline ColorMatrix DecodeToFullRgb(const VlColorSpace &cs, uint32_t bpc)
{
   const RangePoints p = RangePointsOf(bpc);
   const bool reduced = cs.range == kVlRangeReduced;
   if (!cs.is_yuv) {
      if (!reduced)
         return IdentityColorMatrix();
      const float s = 1.0f / (p.r_max - p.r_min);
      const float sc[3] = { s, s, s };
      const float b[3] = { -p.r_min * s, -p.r_min * s, -p.r_min * s };
      return DiagonalColorMatrix(sc, b);
   }

   const float y_scale = reduced ? 1.0f / (p.r_max - p.r_min) : 1.0f;
   const float y_bias = reduced ? -p.r_min * y_scale : 0.0f;
   const float c_scale = reduced ? 0.5f / (p.c_max - p.c_mid) : 0.5f / (1.0f - p.c_mid);
   const float c_bias = -p.c_mid * c_scale;
   const float sc[3] = { y_scale, c_scale, c_scale };
   const float b[3] = { y_bias, c_bias, c_bias };
   const ColorMatrix range = DiagonalColorMatrix(sc, b);

   float kr, kb;
   MatrixWeights(cs.matrix, &kr, &kb);
   const float kg = 1.0f - kb - kr;
   ColorMatrix to_rgb;
   memset(&to_rgb, 0, sizeof(to_rgb));
   /* R = Y + 2(1-Kr)Cr；G = Y - (Kb/Kg)·2(1-Kb)Cb - (Kr/Kg)·2(1-Kr)Cr；
    * B = Y + 2(1-Kb)Cb。 */
   to_rgb.m[0][0] = 1.0f;
   to_rgb.m[0][2] = 2.0f - 2.0f * kr;
   to_rgb.m[1][0] = 1.0f;
   to_rgb.m[1][1] = (-kb / kg) * (2.0f - 2.0f * kb);
   to_rgb.m[1][2] = (-kr / kg) * (2.0f - 2.0f * kr);
   to_rgb.m[2][0] = 1.0f;
   to_rgb.m[2][1] = 2.0f - 2.0f * kb;
   return ComposeColorMatrices(to_rgb, range);
}

/* 编码半：全范围的 RGB 换成一侧的取样值（解码半的逆）。
 *   YCbCr：乘 RGB 到 YCbCr 的矩阵（亮度 [0, 1]、色度 [-0.5, 0.5]），再按范围
 *          压回 16～235 与 16～240（全范围只移色度的中点）；
 *   RGB：  限范围压回 16～235，全范围不变。 */
static inline ColorMatrix EncodeFromFullRgb(const VlColorSpace &cs, uint32_t bpc)
{
   const RangePoints p = RangePointsOf(bpc);
   const bool reduced = cs.range == kVlRangeReduced;
   if (!cs.is_yuv) {
      if (!reduced)
         return IdentityColorMatrix();
      const float s = p.r_max - p.r_min;
      const float sc[3] = { s, s, s };
      const float b[3] = { p.r_min, p.r_min, p.r_min };
      return DiagonalColorMatrix(sc, b);
   }

   float kr, kb;
   MatrixWeights(cs.matrix, &kr, &kb);
   const float kg = 1.0f - kb - kr;
   ColorMatrix to_yuv;
   memset(&to_yuv, 0, sizeof(to_yuv));
   to_yuv.m[0][0] = kr;
   to_yuv.m[0][1] = kg;
   to_yuv.m[0][2] = kb;
   to_yuv.m[1][0] = (0.5f / (kb - 1.0f)) * kr;
   to_yuv.m[1][1] = (0.5f / (kb - 1.0f)) * kg;
   to_yuv.m[1][2] = 0.5f;
   to_yuv.m[2][0] = 0.5f;
   to_yuv.m[2][1] = (0.5f / (kr - 1.0f)) * kg;
   to_yuv.m[2][2] = (0.5f / (kr - 1.0f)) * kb;

   const float y_scale = reduced ? p.r_max - p.r_min : 1.0f;
   const float c_scale = reduced ? (p.c_max - p.c_mid) / 0.5f : (1.0f - p.c_mid) / 0.5f;
   const float sc[3] = { y_scale, c_scale, c_scale };
   const float b[3] = { reduced ? p.r_min : 0.0f, p.c_mid, p.c_mid };
   return ComposeColorMatrices(DiagonalColorMatrix(sc, b), to_yuv);
}

/* 一路输入到绘制目标的颜色管线。convert 为假时 pre 是整条换算（含滤镜），
 * post 是单位阵；为真时片元着色器依次做 pre（解码半与滤镜）、按 in_transfer
 * 解码到线性光、乘原色矩阵（in_primaries 到 out_primaries，由绘制层按 vl 的
 * 原色表填）、按 out_transfer 编码、post（编码半）。 */
struct ColorPipeline {
   bool        convert;
   uint32_t    in_transfer;
   uint32_t    out_transfer;
   uint32_t    in_primaries;
   uint32_t    out_primaries;
   ColorMatrix pre;
   ColorMatrix post;
};

/* 由两侧的颜色空间、分量位宽与滤镜建颜色管线。目标一侧是绘制目标（RGB），调用
 * 方先核过 ToneConversionReason。 */
static inline ColorPipeline BuildColorPipeline(const VlColorSpace &in, uint32_t in_bpc,
                                               const VlColorSpace &target,
                                               uint32_t target_bpc,
                                               const FilterParams &filters)
{
   ColorPipeline cp;
   memset(&cp, 0, sizeof(cp));
   cp.convert = ToneConversionNeeded(in, target);
   cp.in_transfer = in.transfer;
   cp.out_transfer = target.transfer;
   /* 原色按有效原色取：SMPTE170M 与 BT.709 之间的原色矩阵是单位阵，只有
    * 传输特性不同或一侧是 BT.2020 时矩阵才不是单位阵。 */
   cp.in_primaries = EffectivePrimaries(in.primaries);
   cp.out_primaries = EffectivePrimaries(target.primaries);
   const ColorMatrix decode = ApplyFilters(DecodeToFullRgb(in, in_bpc), filters);
   const ColorMatrix encode = EncodeFromFullRgb(target, target_bpc);
   if (cp.convert) {
      cp.pre = decode;
      cp.post = encode;
   } else {
      cp.pre = ComposeColorMatrices(encode, decode);
      cp.post = IdentityColorMatrix();
   }
   return cp;
}

/* NV12 输出的绘制目标：与输出同原色、同传输特性的全范围 RGB（中间表面）。
 * 全部图层先合成到这一侧，再按输出的 YCbCr 矩阵与范围写两个平面。 */
static inline VlColorSpace RgbTargetOf(const VlColorSpace &out)
{
   VlColorSpace t = out;
   t.is_yuv = false;
   t.matrix = kVlMatrixRgb;
   t.range = kVlRangeFull;
   t.siting = kVlSitingNone;
   return t;
}

/* 背景色是 YCbCr 时按哪个 YCbCr 颜色空间换算：输出状态是 11.1 版时取它的
 * YCbCr_Matrix 与 Nominal_Range（按 NV12 对照）；是 2.0 版且是 YCbCr 色彩空间时
 * 取它；是 2.0 版的 RGB 色彩空间（没有 YCbCr 系数）或 11.1 版的保留值时按 11.1
 * 版缺省（BT.601、限范围），*defaulted 置真（调用方写一次未生效）。 */
static inline VlColorSpace BackgroundYcbcrSpace(uint32_t color_space11, uint32_t color_space1,
                                                uint32_t version, bool *defaulted)
{
   ColorSpace11 zero;
   zero.bits = 0;
   *defaulted = false;
   if (version == kColorSpaceVersion1) {
      const VlColorSpace cs = MapDxgiColorSpace(color_space1);
      if (cs.valid && cs.is_yuv)
         return cs;
      *defaulted = true;
      return MapColorSpace11(zero, DxgiNv12);
   }
   ColorSpace11 c;
   c.bits = color_space11;
   const VlColorSpace cs = MapColorSpace11(c, DxgiNv12);
   if (cs.valid)
      return cs;
   *defaulted = true;
   return MapColorSpace11(zero, DxgiNv12);
}

/* 背景色换成绘制目标上的颜色：YCbCr 背景（r、g、b 依次是 Y、Cb、Cr，0～1）按
 * BackgroundYcbcrSpace 解码成全范围 RGB；RGB 背景按全范围 RGB 取 [推断：
 * D3D11_VIDEO_COLOR_RGBA 与 DXVAHD_COLOR_RGBA 没有范围字段，按标称 0～1]；
 * 再按目标一侧编码。背景不做原色与传输特性的换算，alpha 原样。 */
static inline Color BackgroundTargetColor(const Color &bg, bool ycbcr,
                                          const VlColorSpace &bg_space,
                                          const VlColorSpace &target,
                                          uint32_t target_bpc)
{
   float rgb[3] = { bg.r, bg.g, bg.b };
   if (ycbcr)
      TransformColor(DecodeToFullRgb(bg_space, 8), bg, rgb);
   Color full;
   full.r = rgb[0];
   full.g = rgb[1];
   full.b = rgb[2];
   full.a = bg.a;
   float out[3];
   TransformColor(EncodeFromFullRgb(target, target_bpc), full, out);
   Color c;
   c.r = out[0];
   c.g = out[1];
   c.b = out[2];
   c.a = bg.a;
   return c;
}

/* 输出格式的平面数：NV12 两个（亮度、色度），其余一个。入口按输出视图
 * 报的平面数与这个值核对。 */
static inline uint32_t OutputPlaneCount(uint32_t dxgi)
{
   return dxgi == DxgiNv12 ? 2u : 1u;
}

/* 输入样本的打包方式，绘制层据此选取样器视图：
 *   planar  亮度与色度两个平面（NV12、P010）；
 *   packed  一个打包平面（YUY2 的 Y0UY1V、AYUV 的 VUYA）；
 *   rgb     一个平面，三个分量即 R、G、B；
 *   none    不在表里。 */
enum BltInputLayout {
   kBltInputNone = 0,
   kBltInputPlanar = 1,
   kBltInputPacked = 2,
   kBltInputRgb = 3
};

static inline uint32_t InputLayoutOf(uint32_t dxgi)
{
   const FormatInfo *info = FindFormat(dxgi);
   if (!info)
      return kBltInputNone;
   if (!info->is_yuv)
      return kBltInputRgb;
   return info->packed ? kBltInputPacked : kBltInputPlanar;
}

/* 分量在纹理里的通道序号，取 pipe 的 PIPE_SWIZZLE_X、_Y、_Z、_W 的值。
 * 绘制层按它建采样器视图，把一个分量铺满三个通道交给颜色矩阵。 */
enum BltChannel {
   kBltChannelX = 0,
   kBltChannelY = 1,
   kBltChannelZ = 2,
   kBltChannelW = 3
};

/* RGB 输入的三个分量 R、G、B 在采样结果里的通道序号。
 * 采样视图的 swizzle 选的是规范化后的 RGBA 分量（identity 即 R、G、B），
 * 字节顺序已由纹理格式决定：B8G8R8A8 与 B8G8R8X8 取样后 R 仍在 x。
 * 因此所有 RGB 格式都取 x、y、z；参数保留给调用处统一写法。 */
static inline void RgbChannelOrder(uint32_t dxgi, uint32_t channels[3])
{
   (void)dxgi;
   channels[0] = kBltChannelX;
   channels[1] = kBltChannelY;
   channels[2] = kBltChannelZ;
}

/* 一路 YUV 输入的三个分量取自哪个平面、哪个通道。
 *   NV12、P010：亮度在平面 0，色度平面 1 的 x 是 U、y 是 V；
 *   AYUV：一个平面，内存 V、U、Y、A，即 Y 在 z、U 在 y、V 在 x；
 *   YUY2：全宽取样别名（R8G8_R8B8_UNORM，一个纹素一个像素），panfrost 把它
 *         映射为 YUYV8，硬件按 4:2:2 还原色度，返回的分量次序由 YUV swizzle
 *         决定，不按内存字节序：开发板实测取样返回 x=Cr、y=Y、z=Cb（输入像素
 *         Y=102、Cb=97、Cr=88 时取样读 (88,102,97)，按 Y←88、U←102、V←97 经
 *         BT.601 限范围换算的画面读数与之逐值吻合），因此 Y 取 y、U 取 z、
 *         V 取 x；每个像素取自己的亮度（Y0 与 Y1 都参与），D3D11.3 规范的
 *         YUY2 视图表 [参考:
 *         ext-src/d3d11-functional-spec/D3D11_3_FunctionalSpec.htm:3459-3481]。
 * 其余格式三个分量都取平面 0 的 x。 */
struct YuvChannels {
   uint32_t plane[3];
   uint32_t channel[3];
};

static inline YuvChannels YuvChannelOrder(uint32_t dxgi)
{
   YuvChannels out;
   memset(&out, 0, sizeof(out));
   switch (dxgi) {
   case DxgiNv12:
   case DxgiP010:
      out.plane[0] = 0; out.channel[0] = kBltChannelX;
      out.plane[1] = 1; out.channel[1] = kBltChannelX;
      out.plane[2] = 1; out.channel[2] = kBltChannelY;
      break;
   case DxgiAyuv:
      out.plane[0] = 0; out.channel[0] = kBltChannelZ;
      out.plane[1] = 0; out.channel[1] = kBltChannelY;
      out.plane[2] = 0; out.channel[2] = kBltChannelX;
      break;
   case DxgiYuy2:
      out.plane[0] = 0; out.channel[0] = kBltChannelY;
      out.plane[1] = 0; out.channel[1] = kBltChannelZ;
      out.plane[2] = 0; out.channel[2] = kBltChannelX;
      break;
   default:
      out.channel[0] = kBltChannelX;
      out.channel[1] = kBltChannelX;
      out.channel[2] = kBltChannelX;
      break;
   }
   return out;
}

/* 一路输入三个分量的平面与通道：YUV 按 YuvChannelOrder，RGB 取平面 0 的
 * x、y、z。绘制层按它建三张分量视图（每张把一个通道铺满）。 */
static inline YuvChannels InputChannelsOf(uint32_t dxgi)
{
   YuvChannels ch = YuvChannelOrder(dxgi);
   if (InputLayoutOf(dxgi) == kBltInputRgb) {
      for (int i = 0; i < 3; i++)
         ch.plane[i] = 0;
      RgbChannelOrder(dxgi, ch.channel);
   }
   return ch;
}

/* 亮度坐标下的矩形换到 4:2:0 色度平面：半宽半高，边界向外取整。 */
static inline Rect ChromaRect(const Rect &r)
{
   Rect out;
   out.left = r.left / 2;
   out.top = r.top / 2;
   out.right = (r.right + 1) / 2;
   out.bottom = (r.bottom + 1) / 2;
   return out;
}

/* 画色度平面用的矩阵。片元着色器把矩阵的三行写进片段的前三个分量，
 * 色度平面的两个分量是 U、V，所以把 U、V 两行挪到前两行；第三行不写进
 * 平面，留 V 行。 */
static inline ColorMatrix ChromaPlaneMatrix(const ColorMatrix &in)
{
   ColorMatrix out;
   memcpy(out.m[0], in.m[1], sizeof(out.m[0]));
   memcpy(out.m[1], in.m[2], sizeof(out.m[1]));
   memcpy(out.m[2], in.m[2], sizeof(out.m[2]));
   return out;
}

/* 色度分量相对第一个平面的取样参数。
 *   rows_scale  色度所在平面的行数与第一个平面行数之比：NV12、P010 的色度
 *               平面是半高，取 0.5；其余格式的三个分量同在一个平面，取 1。
 *   du、dv      色度取样坐标相对亮度取样坐标的偏移，按纹理坐标（0～1）计。 */
struct ChromaSampling {
   float rows_scale;
   float du;
   float dv;
};

/* 由输入格式与色度采样位置算色度的取样参数。tex_width、tex_height 是被采样
 * 纹理第一个平面的宽高（与 NormalizeSourceRect 的分母相同）。
 *
 * 只有 4:2:0 的两平面格式（NV12、P010）要偏移。色度平面的第 j 个样本按
 * "居中"摆在亮度第 2j 与 2j+1 个样本之间，此时同一组纹理坐标在两个平面上
 * 指的是画面上同一点，偏移为 0。采样位置是"水平左"时它与亮度第 2j 个样本
 * 重合，比居中靠左半个亮度像素，即四分之一个色度纹素：取样坐标要向右补
 * 0.25 个色度纹素，按纹理坐标是 0.5 / tex_width。"垂直上"同理补
 * 0.5 / tex_height。
 *
 * YUY2 的全宽取样别名由纹理单元按 4:2:2 还原每个像素的色度；AYUV 与 RGB 每个
 * 像素各有三个分量。它们的三个分量用同一组坐标，偏移为 0。
 * 采样位置的两个方向各只认"左"与"上"两个位；未指定（0）与居中都不偏移。 */
static inline ChromaSampling ChromaSamplingOf(uint32_t dxgi, uint32_t siting,
                                              uint32_t tex_width,
                                              uint32_t tex_height)
{
   ChromaSampling out;
   out.rows_scale = 1.0f;
   out.du = 0.0f;
   out.dv = 0.0f;
   if (dxgi != DxgiNv12 && dxgi != DxgiP010)
      return out;
   out.rows_scale = 0.5f;
   if ((siting & kVlSitingHorizontalLeft) && tex_width != 0)
      out.du = 0.5f / (float)tex_width;
   if ((siting & kVlSitingVerticalTop) && tex_height != 0)
      out.dv = 0.5f / (float)tex_height;
   return out;
}

/* bob 取哪一场：顶场 0，底场 1。场号也是这一场第一行在帧里的行号。
 * 不按场取样的方式回 0。 */
static inline uint32_t BobField(uint32_t mode)
{
   return mode == kBltDeinterlaceBobBottom ? 1u : 0u;
}

/* 一个平面里某一场最后一行的场内序号：这一场的行是帧里的第
 * field、field + 2、field + 4……行，序号 k 的行号是 2k + field，要求
 * 2k + field ≤ content_rows − 1。content_rows 是这个平面里有内容的行数，
 * 不是纹理的行数：解码表面的纹理按 16 行对齐，对齐出来的行没有内容。
 * 这一场一行也没有时（只有 1 行内容的底场）回 0，取样落在仅有的那一行上。
 * 加 0.25 再取整：着色器里的行数是浮点数，偏置使取整不受最低位的误差影响。 */
static inline float BobLastIndex(float content_rows, float field)
{
   const float last = floorf((content_rows - 1.0f - field) * 0.5f + 0.25f);
   return last > 0.0f ? last : 0.0f;
}

/* bob 在一个平面上取的两行与它们的混合比例。row0、row1 是帧里的行号，
 * 都属于所选的那一场；weight 是 row1 的权重，row0 的权重是 1 − weight。 */
struct BobRows {
   uint32_t row0;
   uint32_t row1;
   float    weight;
};

/* 按场取行：输出像素落在帧的纵坐标 v（纹理坐标，0～1）时，在所选的一场里
 * 取上下相邻的两行做线性插值，不取另一场的行。
 *   plane_rows    这个平面的纹理行数（v 的分母）；
 *   content_rows  这个平面里有内容的行数；
 *   field         0 顶场、1 底场。
 * 做法：这一场序号 k 的行中心在帧行坐标 2k + field + 0.5 处，所以帧行坐标
 * p = v × plane_rows 在场里的连续位置是 q = (p − field − 0.5) / 2；取
 * k0 = floor(q) 与 k0 + 1 两行，权重是 q 的小数部分，两个序号都夹在
 * [0, BobLastIndex] 内。两场因此对齐在各自原来的行位置上，交替输出两场时
 * 画面不上下跳动。
 * 色度平面用同一个函数：隔行的 4:2:0 内容色度也按场排，色度第 c 行属于
 * 第 c & 1 场；plane_rows 与 content_rows 取色度平面的值。
 * 绘制层的片元着色器按同一组算式逐像素计算，本函数是它的参照。 */
static inline BobRows BobRowsAt(float v, float plane_rows, float content_rows,
                                uint32_t field)
{
   const float f = field ? 1.0f : 0.0f;
   const float q = (v * plane_rows - f - 0.5f) * 0.5f;
   const float last = BobLastIndex(content_rows, f);
   const float k = floorf(q);
   float k0 = k < last ? k : last;
   float k1 = k + 1.0f < last ? k + 1.0f : last;
   if (k0 < 0.0f)
      k0 = 0.0f;
   if (k1 < 0.0f)
      k1 = 0.0f;
   BobRows out;
   out.row0 = (uint32_t)k0 * 2u + (field ? 1u : 0u);
   out.row1 = (uint32_t)k1 * 2u + (field ? 1u : 0u);
   out.weight = q - k;
   return out;
}

/* 一路图层用的片元着色器，都由绘制层自建，读顶点着色器传下的取样坐标与常量
 * 缓冲里本层的参数：
 *   frame  逐行输入：Y 在取样坐标处取，U、V 在取样坐标加色度偏移处取，
 *          偏移为 0 时三个分量同一组坐标；
 *   bob    隔行输入：每个分量在所选一场里取上下两行插值。
 * 九种输入格式与两类输出都在这两个里选，只看输入是不是隔行。 */
enum LayerShader {
   kLayerShaderFrame = 0,
   kLayerShaderBob = 1
};

static inline uint32_t LayerShaderOf(bool interlaced)
{
   return interlaced ? kLayerShaderBob : kLayerShaderFrame;
}

/* NV12 输出最后一趟写色度平面时，从 RGB 中间表面取样的坐标偏移（纹理坐标）。
 * 色度平面第 j 个像素的中心按亮度坐标在 2j + 1 处（两列亮度中间），画色度平面
 * 的矩形按半宽铺开时，线性过滤在这里取到的是两列的平均，即"居中"的采样位置。
 * 输出颜色空间的采样位置是"水平左"时样本与亮度第 2j 列重合，坐标左移半个
 * 亮度像素：du = −0.5 / 中间表面宽；"垂直上"同理 dv = −0.5 / 中间表面高。
 * 采样位置的定义见 MapDxgiColorSpace 的说明。 */
static inline ChromaSampling OutputChromaSampling(uint32_t siting, uint32_t width,
                                                  uint32_t height)
{
   ChromaSampling out;
   out.rows_scale = 1.0f;
   out.du = 0.0f;
   out.dv = 0.0f;
   if ((siting & kVlSitingHorizontalLeft) && width != 0)
      out.du = -0.5f / (float)width;
   if ((siting & kVlSitingVerticalTop) && height != 0)
      out.dv = -0.5f / (float)height;
   return out;
}

/* 源矩形的取样坐标：四个边各除以被采样纹理的宽高，得到 [0, 1] 的纹理坐标。 */
struct SampleRect {
   bool  valid;   /* 纹理宽高都不为 0 */
   float left;
   float top;
   float right;
   float bottom;
};

/* 把源矩形（输入表面的像素坐标）换成取样坐标。分母取被采样纹理第一个平面这一
 * 级的宽高（YUY2 取全宽取样别名，一个纹素一个像素），不取输入视图的逻辑宽高：
 * 解码表面的纹理可以多于内容的行数（按对齐高度分配时），1080 行的内容放在
 * 1088 行的纹理里，按 1080 归一化会把取样范围拉到对齐出来的 8 行上。
 * 色度平面的宽高是第一个平面的一半，源矩形在两个平面上的纹理坐标相同，
 * 所以一组坐标给所有平面用。纹理宽或高为 0 时 valid 为假。 */
static inline SampleRect NormalizeSourceRect(const Rect &src,
                                             uint32_t texture_width,
                                             uint32_t texture_height)
{
   SampleRect out;
   memset(&out, 0, sizeof(out));
   if (texture_width == 0 || texture_height == 0)
      return out;
   out.valid = true;
   out.left = (float)src.left / (float)texture_width;
   out.right = (float)src.right / (float)texture_width;
   out.top = (float)src.top / (float)texture_height;
   out.bottom = (float)src.bottom / (float)texture_height;
   return out;
}

/* 输出背景色按目标格式取值的辅助：未设置背景色时为黑色不透明。 */
static inline Color ResolveBackgroundColor(const OutputState &output)
{
   if (output.background_valid)
      return output.background_color;
   Color c;
   c.r = 0.0f;
   c.g = 0.0f;
   c.b = 0.0f;
   c.a = 1.0f;
   return c;
}

} /* namespace d3d10umd_vidvp */

#endif /* D3D10UMD_VIDEO_PROCESSOR_STATE_H */
