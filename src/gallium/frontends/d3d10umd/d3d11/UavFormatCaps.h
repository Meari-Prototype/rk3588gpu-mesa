/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * UavFormatCaps.h --
 *    rk3588gpu-win D11-UAV-FMT：可读写资源的格式能力位（UAV_WRITES / UAV_READS）。
 *    纯逻辑：不依赖 WDK / D3D 头、不读全局状态。PC 单测直接 #include
 *    （src/gallium/frontends/d3d10umd/hosttest/meson.build 的 d3d10umd_uav_format_caps）。
 *
 *    三件事：
 *      1. 11_0 硬件格式表的"有类型 UAV 写"集合。来源是 Microsoft Learn 的
 *         "Format support for Direct3D Feature Level 11.0 hardware" 表，取
 *         UAV Typed Store 一列为 Hardware support required 的有类型格式。
 *         这里只收光栅格式；同一张表里视频格式的该列也写 required（它们是
 *         解码输出目标），但 D3D11 不允许给视频格式建 UAV，运行时不问。
 *      2. 有类型读的格式。11_0 表里只有三种 R32（FLOAT / UINT / SINT）的
 *         UAV Typed Load 列是 required；设备报出附加格式的能力位之后，另有
 *         15 个成组格式必须可读，其余可选格式按本驱动能当存储图像的范围报。
 *         规则见 [网页: https://learn.microsoft.com/en-us/windows/win32/
 *         direct3d11/typed-unordered-access-view-loads]。
 *      3. 前端按 Mali 的图像格式规则判"能不能当存储图像"。panfrost 的
 *         is_format_supported 不映射 PIPE_BIND_SHADER_IMAGE（pan_screen.c 的
 *         pipe_to_pan_bind_flags 只映射深度模板、渲染目标、顶点缓冲、采样），
 *         所以问屏只能得到"有硬件格式号"这一半答案；另半步在前端按格式表判：
 *         格式行要带 PAN_BIND_STORAGE_IMAGE。不改 panfrost。
 *
 *    位值见 [SDK: um/d3d10umddi.h 的 D3D11_1DDI_FORMAT_SUPPORT_UAV_WRITES 与
 *    D3DWDDM2_0DDI_FORMAT_SUPPORT_UAV_READS]。单测不含 WDK 头，按原值输入。
 * 文档：D11-UAV-FMT
 */

#ifndef D3D10UMD_UAV_FORMAT_CAPS_H
#define D3D10UMD_UAV_FORMAT_CAPS_H

#include "util/format/u_format.h"

namespace d3d10umd_uavfmt {

/* d3d10umddi.h 的两位（WDDM 1.3 / 2.0 起）。Device.cpp 用 static_assert 与
 * 头文件同判。 */
enum DdiUavFormatSupport {
   DDI_UAV_WRITES = 0x00000200,   /* D3D11_1DDI_FORMAT_SUPPORT_UAV_WRITES */
   DDI_UAV_READS = 0x00020000,    /* D3DWDDM2_0DDI_FORMAT_SUPPORT_UAV_READS */
};

/* 本文件用到的 DXGI 格式号 [SDK: shared/dxgiformat.h]。单测与 Device.cpp 不
 * 依赖 dxgiformat.h 的枚举名，只按值判；Format.cpp 的用例名与这里的注释一一
 * 对应。 */
enum DxgiUavFormat {
   DXGI_FMT_UNKNOWN = 0,
   DXGI_FMT_R32G32B32A32_FLOAT = 2,
   DXGI_FMT_R32G32B32A32_UINT = 3,
   DXGI_FMT_R32G32B32A32_SINT = 4,
   DXGI_FMT_R16G16B16A16_FLOAT = 10,
   DXGI_FMT_R16G16B16A16_UNORM = 11,
   DXGI_FMT_R16G16B16A16_UINT = 12,
   DXGI_FMT_R16G16B16A16_SNORM = 13,
   DXGI_FMT_R16G16B16A16_SINT = 14,
   DXGI_FMT_R32G32_FLOAT = 16,
   DXGI_FMT_R32G32_UINT = 17,
   DXGI_FMT_R32G32_SINT = 18,
   DXGI_FMT_R10G10B10A2_UNORM = 24,
   DXGI_FMT_R10G10B10A2_UINT = 25,
   DXGI_FMT_R11G11B10_FLOAT = 26,
   DXGI_FMT_R8G8B8A8_UNORM = 28,
   DXGI_FMT_R8G8B8A8_UINT = 30,
   DXGI_FMT_R8G8B8A8_SNORM = 31,
   DXGI_FMT_R8G8B8A8_SINT = 32,
   DXGI_FMT_R16G16_FLOAT = 34,
   DXGI_FMT_R16G16_UNORM = 35,
   DXGI_FMT_R16G16_UINT = 36,
   DXGI_FMT_R16G16_SNORM = 37,
   DXGI_FMT_R16G16_SINT = 38,
   DXGI_FMT_R32_FLOAT = 41,
   DXGI_FMT_R32_UINT = 42,
   DXGI_FMT_R32_SINT = 43,
   DXGI_FMT_R8G8_UNORM = 49,
   DXGI_FMT_R8G8_UINT = 50,
   DXGI_FMT_R8G8_SNORM = 51,
   DXGI_FMT_R8G8_SINT = 52,
   DXGI_FMT_R16_FLOAT = 54,
   DXGI_FMT_R16_UNORM = 56,
   DXGI_FMT_R16_UINT = 57,
   DXGI_FMT_R16_SNORM = 58,
   DXGI_FMT_R16_SINT = 59,
   DXGI_FMT_R8_UNORM = 61,
   DXGI_FMT_R8_UINT = 62,
   DXGI_FMT_R8_SNORM = 63,
   DXGI_FMT_R8_SINT = 64,
   DXGI_FMT_A8_UNORM = 65,
   DXGI_FMT_FORCE_UINT = 0xffffffffu,
};

/* 11_0 硬件格式表里有类型 UAV 写的格式（UAV Typed Store = required）。
 * 40 个有类型光栅格式；视频格式不在列。TYPELESS 母格式不在列（运行时不会给
 * TYPELESS 建 UAV，视图的格式必须是有类型格式）。 */
inline bool
TypedUavStoreFormat(unsigned dxgi_format)
{
   switch (dxgi_format) {
   case DXGI_FMT_R32G32B32A32_FLOAT:
   case DXGI_FMT_R32G32B32A32_UINT:
   case DXGI_FMT_R32G32B32A32_SINT:
   case DXGI_FMT_R16G16B16A16_FLOAT:
   case DXGI_FMT_R16G16B16A16_UNORM:
   case DXGI_FMT_R16G16B16A16_UINT:
   case DXGI_FMT_R16G16B16A16_SNORM:
   case DXGI_FMT_R16G16B16A16_SINT:
   case DXGI_FMT_R32G32_FLOAT:
   case DXGI_FMT_R32G32_UINT:
   case DXGI_FMT_R32G32_SINT:
   case DXGI_FMT_R10G10B10A2_UNORM:
   case DXGI_FMT_R10G10B10A2_UINT:
   case DXGI_FMT_R11G11B10_FLOAT:
   case DXGI_FMT_R8G8B8A8_UNORM:
   case DXGI_FMT_R8G8B8A8_UINT:
   case DXGI_FMT_R8G8B8A8_SNORM:
   case DXGI_FMT_R8G8B8A8_SINT:
   case DXGI_FMT_R16G16_FLOAT:
   case DXGI_FMT_R16G16_UNORM:
   case DXGI_FMT_R16G16_UINT:
   case DXGI_FMT_R16G16_SNORM:
   case DXGI_FMT_R16G16_SINT:
   case DXGI_FMT_R32_FLOAT:
   case DXGI_FMT_R32_UINT:
   case DXGI_FMT_R32_SINT:
   case DXGI_FMT_R8G8_UNORM:
   case DXGI_FMT_R8G8_UINT:
   case DXGI_FMT_R8G8_SNORM:
   case DXGI_FMT_R8G8_SINT:
   case DXGI_FMT_R16_FLOAT:
   case DXGI_FMT_R16_UNORM:
   case DXGI_FMT_R16_UINT:
   case DXGI_FMT_R16_SNORM:
   case DXGI_FMT_R16_SINT:
   case DXGI_FMT_R8_UNORM:
   case DXGI_FMT_R8_UINT:
   case DXGI_FMT_R8_SNORM:
   case DXGI_FMT_R8_SINT:
   case DXGI_FMT_A8_UNORM:
      return true;
   default:
      return false;
   }
}

/* 有类型 UAV 读（UAV Typed Load）的格式。
 *
 * 11_0 表里 required 的只有三种 R32（FLOAT / UINT / SINT）。设备报出
 * TYPED_UAV_LOAD_ADDITIONAL_FORMATS 之后，下面 15 个成组格式必须可读
 * [网页: https://learn.microsoft.com/en-us/windows/win32/direct3d11/
 * typed-unordered-access-view-loads]：
 *   R32G32B32A32 的 FLOAT / UINT / SINT，R16G16B16A16 的 FLOAT / UINT / SINT，
 *   R8G8B8A8 的 UNORM / UINT / SINT，R16 的 FLOAT / UINT / SINT，
 *   R8 的 UNORM / UINT / SINT。
 * 其余可选格式按本驱动能当存储图像的范围报：11_0 的 40 个有类型 UAV 写格式里
 * 除 A8_UNORM 之外的 39 个在 v10 格式表里带 PAN_BIND_STORAGE_IMAGE，读的结果由
 * 图像描述符转换，因此都可读。A8_UNORM 不在 v10 的存储图像行里，写与读都不报
 * （MaliImageFormatRule 也把它排除）。
 *
 * 读的格式与写的格式在这里是两个集合：写集合是 11_0 表的 40 个，读集合是其中
 * 39 个。A8_UNORM 只出现在写集合里，但 MaliImageFormatRule 判它不能当存储图像，
 * 所以实际一位都不报。 */
inline bool
TypedUavLoadFormat(unsigned dxgi_format)
{
   switch (dxgi_format) {
   /* 15 个成组格式（附加格式能力位报出后必须可读）。 */
   case DXGI_FMT_R32G32B32A32_FLOAT:
   case DXGI_FMT_R32G32B32A32_UINT:
   case DXGI_FMT_R32G32B32A32_SINT:
   case DXGI_FMT_R16G16B16A16_FLOAT:
   case DXGI_FMT_R16G16B16A16_UINT:
   case DXGI_FMT_R16G16B16A16_SINT:
   case DXGI_FMT_R8G8B8A8_UNORM:
   case DXGI_FMT_R8G8B8A8_UINT:
   case DXGI_FMT_R8G8B8A8_SINT:
   case DXGI_FMT_R16_FLOAT:
   case DXGI_FMT_R16_UINT:
   case DXGI_FMT_R16_SINT:
   case DXGI_FMT_R8_UNORM:
   case DXGI_FMT_R8_UINT:
   case DXGI_FMT_R8_SINT:
   /* 其余可选格式：v10 格式表带存储图像位的 24 个。 */
   case DXGI_FMT_R16G16B16A16_UNORM:
   case DXGI_FMT_R16G16B16A16_SNORM:
   case DXGI_FMT_R32G32_FLOAT:
   case DXGI_FMT_R32G32_UINT:
   case DXGI_FMT_R32G32_SINT:
   case DXGI_FMT_R10G10B10A2_UNORM:
   case DXGI_FMT_R10G10B10A2_UINT:
   case DXGI_FMT_R11G11B10_FLOAT:
   case DXGI_FMT_R8G8B8A8_SNORM:
   case DXGI_FMT_R16G16_FLOAT:
   case DXGI_FMT_R16G16_UNORM:
   case DXGI_FMT_R16G16_UINT:
   case DXGI_FMT_R16G16_SNORM:
   case DXGI_FMT_R16G16_SINT:
   case DXGI_FMT_R32_FLOAT:
   case DXGI_FMT_R32_UINT:
   case DXGI_FMT_R32_SINT:
   case DXGI_FMT_R8G8_UNORM:
   case DXGI_FMT_R8G8_UINT:
   case DXGI_FMT_R8G8_SNORM:
   case DXGI_FMT_R8G8_SINT:
   case DXGI_FMT_R16_UNORM:
   case DXGI_FMT_R16_SNORM:
   case DXGI_FMT_R8_SNORM:
      return true;
   default:
      return false;
   }
}

/* 报不报 UAV 位看运行时光选的 3D 管线等级 [SDK: um/d3d10umddi.h 的 D3D11DDI_3DPIPELINELEVEL]：
 * 11_0 = 2、11_1 = 3、12_0 = 7、12_1 = 8 报；10_0 / 10_1（0、1）与 9_1～9_3
 * （4、5、6）不报。9_x 的值比 11_0 大，不能按数值大小判。 */
inline bool
PipelineLevelHasUav(unsigned pipeline_level)
{
   switch (pipeline_level) {
   case 2:   /* D3D11DDI_3DPIPELINELEVEL_11_0 */
   case 3:   /* D3D11_1DDI_3DPIPELINELEVEL_11_1 */
   case 7:   /* D3DWDDM2_0DDI_3DPIPELINELEVEL_12_0 */
   case 8:   /* D3DWDDM2_0DDI_3DPIPELINELEVEL_12_1 */
      return true;
   default:
      return false;
   }
}

/* 前端按 Mali 的图像格式规则判 pipe 格式能不能当存储图像。规则取自
 * src/panfrost/lib/pan_format.c 的格式表（不修改 panfrost）：
 *   - 不是 0（翻不出格式）；
 *   - 不是压缩格式：Mali 不能把 BC 族当存储图像写（FMTC 宏虽置了
 *     PAN_BIND_STORAGE_IMAGE，那是与 rusticl 记录过的旧表遗留，按不能写判）；
 *   - 不是深度 / 模板格式；
 *   - 不是 Mali v10 格式表里没有存储图像位的那一族：A8_UNORM、
 *     R10G10B10A2_SINT / B10G10R10A2_SINT，以及四个 4:4:4:4 打包格式。它们的
 *     格式行在 v10 表里是 VTR___（没有 PAN_BIND_STORAGE_IMAGE）
 *     [参考: src/panfrost/lib/pan_format.c:328-329、:462-465、:572]。11_0 的
 *     有类型 UAV 写集合里只有 A8_UNORM 落到这条上。
 * 剩下的格式在 v10 表里都带 PAN_BIND_STORAGE_IMAGE（VTR_IB / VT__IB）。单测用
 * pan_pipe_format_v10 的真行逐格式核这条规则与表一致。 */
inline bool
MaliImageFormatRule(enum pipe_format format)
{
   if (format == PIPE_FORMAT_NONE) {
      return false;
   }
   if (util_format_is_compressed(format)) {
      return false;
   }
   if (util_format_is_depth_or_stencil(format)) {
      return false;
   }
   switch (format) {
   case PIPE_FORMAT_A8_UNORM:
   case PIPE_FORMAT_R10G10B10A2_SINT:
   case PIPE_FORMAT_B10G10R10A2_SINT:
   case PIPE_FORMAT_R4G4B4A4_UNORM:
   case PIPE_FORMAT_B4G4R4A4_UNORM:
   case PIPE_FORMAT_A4R4G4B4_UNORM:
   case PIPE_FORMAT_A4B4G4R4_UNORM:
      return false;
   default:
      return true;
   }
}

/* 一个格式该报的 UAV 位。pipeline_level 是 Device::pipeline_level；
 * mali_storage_image 是"屏有硬件格式号 && MaliImageFormatRule(格式)"，
 * 由调用方问屏后传进来（纯逻辑不含屏）。 */
inline unsigned
UavFormatSupportBits(unsigned dxgi_format, unsigned pipeline_level, bool mali_storage_image)
{
   if (!PipelineLevelHasUav(pipeline_level) || !mali_storage_image) {
      return 0;
   }

   unsigned bits = 0;
   if (TypedUavStoreFormat(dxgi_format)) {
      bits |= DDI_UAV_WRITES;
   }
   if (TypedUavLoadFormat(dxgi_format)) {
      bits |= DDI_UAV_READS;
   }
   return bits;
}

} /* namespace d3d10umd_uavfmt */

#endif /* D3D10UMD_UAV_FORMAT_CAPS_H */
