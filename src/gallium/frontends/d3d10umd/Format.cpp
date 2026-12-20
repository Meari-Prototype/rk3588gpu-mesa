/**************************************************************************
 *
 * Copyright 2012-2021 VMware, Inc.
 * All Rights Reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sub license, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT. IN NO EVENT SHALL
 * THE COPYRIGHT HOLDERS, AUTHORS AND/OR ITS SUPPLIERS BE LIABLE FOR ANY CLAIM,
 * DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE
 * USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * The above copyright notice and this permission notice (including the
 * next paragraph) shall be included in all copies or substantial portions
 * of the Software.
 *
 **************************************************************************/

/*
 * Format.h --
 *    Functions for format manipulation.
 */


#include <stdint.h>

#include "Format.h"
#include "FormatCaps.h"
#include "State.h"
#include "UmdPolicy.h"

#include "Debug.h"


/* XXX: for a time llvmpipe didn't support SRGB */
#define HAVE_SRGB 1

/* rk3588gpu-win D11-FL-FMT：FormatCaps.h 的六个格式号按 dxgiformat.h 的原值写（PC 单测
 * 不包含 WDK 头）。这里与 SDK 同判，头里的号变了会当场编不过。 */
static_assert((unsigned)d3d10umd_fmt::DXGI_FMT_BC6H_TYPELESS ==
                 (unsigned)DXGI_FORMAT_BC6H_TYPELESS,
              "FormatCaps BC6H_TYPELESS id must match DXGI_FORMAT");
static_assert((unsigned)d3d10umd_fmt::DXGI_FMT_BC6H_UF16 ==
                 (unsigned)DXGI_FORMAT_BC6H_UF16,
              "FormatCaps BC6H_UF16 id must match DXGI_FORMAT");
static_assert((unsigned)d3d10umd_fmt::DXGI_FMT_BC6H_SF16 ==
                 (unsigned)DXGI_FORMAT_BC6H_SF16,
              "FormatCaps BC6H_SF16 id must match DXGI_FORMAT");
static_assert((unsigned)d3d10umd_fmt::DXGI_FMT_BC7_TYPELESS ==
                 (unsigned)DXGI_FORMAT_BC7_TYPELESS,
              "FormatCaps BC7_TYPELESS id must match DXGI_FORMAT");
static_assert((unsigned)d3d10umd_fmt::DXGI_FMT_BC7_UNORM ==
                 (unsigned)DXGI_FORMAT_BC7_UNORM,
              "FormatCaps BC7_UNORM id must match DXGI_FORMAT");
static_assert((unsigned)d3d10umd_fmt::DXGI_FMT_BC7_UNORM_SRGB ==
                 (unsigned)DXGI_FORMAT_BC7_UNORM_SRGB,
              "FormatCaps BC7_UNORM_SRGB id must match DXGI_FORMAT");
static_assert((unsigned)d3d10umd_fmt::DXGI_FMT_B4G4R4A4_UNORM ==
                 (unsigned)DXGI_FORMAT_B4G4R4A4_UNORM,
              "FormatCaps B4G4R4A4_UNORM id must match DXGI_FORMAT");


enum pipe_format
FormatTranslate(DXGI_FORMAT Format, BOOL depth)
{
   switch (Format) {

   case DXGI_FORMAT_UNKNOWN:
      return PIPE_FORMAT_NONE;

   case DXGI_FORMAT_R32G32B32A32_FLOAT:
      return PIPE_FORMAT_R32G32B32A32_FLOAT;
   case DXGI_FORMAT_R32G32B32A32_UINT:
      return PIPE_FORMAT_R32G32B32A32_UINT;
   case DXGI_FORMAT_R32G32B32A32_SINT:
      return PIPE_FORMAT_R32G32B32A32_SINT;
   case DXGI_FORMAT_R32G32B32_FLOAT:
      return PIPE_FORMAT_R32G32B32_FLOAT;
   case DXGI_FORMAT_R32G32B32_UINT:
      return PIPE_FORMAT_R32G32B32_UINT;
   case DXGI_FORMAT_R32G32B32_SINT:
      return PIPE_FORMAT_R32G32B32_SINT;
   case DXGI_FORMAT_R16G16B16A16_UNORM:
      return PIPE_FORMAT_R16G16B16A16_UNORM;
   case DXGI_FORMAT_R16G16B16A16_UINT:
      return PIPE_FORMAT_R16G16B16A16_UINT;
   case DXGI_FORMAT_R16G16B16A16_SNORM:
      return PIPE_FORMAT_R16G16B16A16_SNORM;
   case DXGI_FORMAT_R16G16B16A16_SINT:
      return PIPE_FORMAT_R16G16B16A16_SINT;
   case DXGI_FORMAT_R32G32_FLOAT:
      return PIPE_FORMAT_R32G32_FLOAT;
   case DXGI_FORMAT_R32G32_UINT:
      return PIPE_FORMAT_R32G32_UINT;
   case DXGI_FORMAT_R32G32_SINT:
      return PIPE_FORMAT_R32G32_SINT;
   case DXGI_FORMAT_R8G8B8A8_UNORM:
      return PIPE_FORMAT_R8G8B8A8_UNORM;
   case DXGI_FORMAT_R8G8B8A8_UINT:
      return PIPE_FORMAT_R8G8B8A8_UINT;
   case DXGI_FORMAT_R8G8B8A8_SNORM:
      return PIPE_FORMAT_R8G8B8A8_SNORM;
   case DXGI_FORMAT_R8G8B8A8_SINT:
      return PIPE_FORMAT_R8G8B8A8_SINT;
   case DXGI_FORMAT_R16G16_UNORM:
      return PIPE_FORMAT_R16G16_UNORM;
   case DXGI_FORMAT_R16G16_UINT:
      return PIPE_FORMAT_R16G16_UINT;
   case DXGI_FORMAT_R16G16_SNORM:
      return PIPE_FORMAT_R16G16_SNORM;
   case DXGI_FORMAT_R16G16_SINT:
      return PIPE_FORMAT_R16G16_SINT;
   case DXGI_FORMAT_D32_FLOAT:
      return PIPE_FORMAT_Z32_FLOAT;
   case DXGI_FORMAT_R32_FLOAT:
      return PIPE_FORMAT_R32_FLOAT;
   case DXGI_FORMAT_R32_UINT:
      return PIPE_FORMAT_R32_UINT;
   case DXGI_FORMAT_R32_SINT:
      return PIPE_FORMAT_R32_SINT;
   case DXGI_FORMAT_D24_UNORM_S8_UINT:
      return PIPE_FORMAT_Z24_UNORM_S8_UINT;
   case DXGI_FORMAT_R8G8_UNORM:
      return PIPE_FORMAT_R8G8_UNORM;
   case DXGI_FORMAT_R8G8_UINT:
      return PIPE_FORMAT_R8G8_UINT;
   case DXGI_FORMAT_R8G8_SNORM:
      return PIPE_FORMAT_R8G8_SNORM;
   case DXGI_FORMAT_R8G8_SINT:
      return PIPE_FORMAT_R8G8_SINT;
   case DXGI_FORMAT_D16_UNORM:
      return PIPE_FORMAT_Z16_UNORM;
   case DXGI_FORMAT_R16_UNORM:
      return PIPE_FORMAT_R16_UNORM;
   case DXGI_FORMAT_R16_UINT:
      return PIPE_FORMAT_R16_UINT;
   case DXGI_FORMAT_R16_SNORM:
      return PIPE_FORMAT_R16_SNORM;
   case DXGI_FORMAT_R16_SINT:
      return PIPE_FORMAT_R16_SINT;
   case DXGI_FORMAT_R8_UNORM:
      return PIPE_FORMAT_R8_UNORM;
   case DXGI_FORMAT_R8_UINT:
      return PIPE_FORMAT_R8_UINT;
   case DXGI_FORMAT_R8_SNORM:
      return PIPE_FORMAT_R8_SNORM;
   case DXGI_FORMAT_R8_SINT:
      return PIPE_FORMAT_R8_SINT;
   case DXGI_FORMAT_A8_UNORM:
      return PIPE_FORMAT_A8_UNORM;
   case DXGI_FORMAT_BC1_UNORM:
      return PIPE_FORMAT_DXT1_RGBA;
   case DXGI_FORMAT_BC1_UNORM_SRGB:
#if HAVE_SRGB
      return PIPE_FORMAT_DXT1_SRGBA;
#else
      return PIPE_FORMAT_DXT1_RGBA;
#endif
   case DXGI_FORMAT_BC2_UNORM:
      return PIPE_FORMAT_DXT3_RGBA;
   case DXGI_FORMAT_BC2_UNORM_SRGB:
#if HAVE_SRGB
      return PIPE_FORMAT_DXT3_SRGBA;
#else
      return PIPE_FORMAT_DXT3_RGBA;
#endif
   case DXGI_FORMAT_BC3_UNORM:
      return PIPE_FORMAT_DXT5_RGBA;
   case DXGI_FORMAT_BC3_UNORM_SRGB:
#if HAVE_SRGB
      return PIPE_FORMAT_DXT5_SRGBA;
#else
      return PIPE_FORMAT_DXT5_RGBA;
#endif
   case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
#if HAVE_SRGB
      return PIPE_FORMAT_R8G8B8A8_SRGB;
#else
      return PIPE_FORMAT_R8G8B8A8_UNORM;
#endif

   /* Gallium has no typeless formats.  We simply use an equivalent
    * typed format.
     */
   case DXGI_FORMAT_R8G8B8A8_TYPELESS:
      return PIPE_FORMAT_R8G8B8A8_UNORM;
   case DXGI_FORMAT_BC1_TYPELESS:
      return PIPE_FORMAT_DXT1_RGBA;
   case DXGI_FORMAT_BC2_TYPELESS:
      return PIPE_FORMAT_DXT3_RGBA;
   case DXGI_FORMAT_BC3_TYPELESS:
      return PIPE_FORMAT_DXT5_RGBA;
   case DXGI_FORMAT_R8_TYPELESS:
      return PIPE_FORMAT_R8_UNORM;
   /* 32 位通道的三族映到 *_UNORM 时，panfrost 没有 32 位
    * UNORM（无法创建资源，CheckFormatSupport 返回 0），而同族的 FLOAT / UINT / SINT 都能
    * 当 RT、4/8/16x MSAA。D3D11 运行时建 10.1 设备时逐族核"有类型格式每一档 MSAA 都与
    * 同族 TYPELESS 相等"，于是在 R32G32B32A32_FLOAT 的 4x 上判驱动内部错误（开发板
    * 为 0x887a0020）。因此映到同宽度的 UINT：位宽一致，各有类型视图仍然解释；
    * 这三族的 TYPELESS 资源在 panfrost 上也能建立。 */
   case DXGI_FORMAT_R32G32B32A32_TYPELESS:
      return PIPE_FORMAT_R32G32B32A32_UINT;
   case DXGI_FORMAT_R32G32B32_TYPELESS:
      return PIPE_FORMAT_R32G32B32_UINT;
   case DXGI_FORMAT_R16G16B16A16_TYPELESS:
      return PIPE_FORMAT_R16G16B16A16_UNORM;
   case DXGI_FORMAT_R32G32_TYPELESS:
      return PIPE_FORMAT_R32G32_UINT;   /* 同上 */
   case DXGI_FORMAT_R8G8_TYPELESS:
      return PIPE_FORMAT_R8G8_UNORM;
   case DXGI_FORMAT_R16_TYPELESS:
      return depth ? PIPE_FORMAT_Z16_UNORM : PIPE_FORMAT_R16_UNORM;
   case DXGI_FORMAT_R16G16_TYPELESS:
      return PIPE_FORMAT_R16G16_UNORM;
   case DXGI_FORMAT_R32_TYPELESS:
      return depth ? PIPE_FORMAT_Z32_FLOAT : PIPE_FORMAT_R32_FLOAT;
   case DXGI_FORMAT_R24G8_TYPELESS:
      return PIPE_FORMAT_Z24_UNORM_S8_UINT;
   case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
      return PIPE_FORMAT_Z24X8_UNORM;
   case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
      return PIPE_FORMAT_Z24_UNORM_S8_UINT;

   case DXGI_FORMAT_R8G8_B8G8_UNORM:
      return PIPE_FORMAT_R8G8_B8G8_UNORM;
   case DXGI_FORMAT_G8R8_G8B8_UNORM:
      return PIPE_FORMAT_G8R8_G8B8_UNORM;

   /* 四种视频格式（NV12、P010、YUY2、AYUV）没有单一的 pipe 格式：落到 default
    * 返回 PIPE_FORMAT_NONE。它们的建、打开、拷贝、映射与格式能力都先判视频格式、
    * 走 VideoResource.cpp 与 VideoFormat.h，平面的 pipe 格式取 VideoFormat.h；
    * 不经视频分流的入口按未映射格式拒，不会把 NV12 当成宽 × 高的 R8 纹理建。 */

   case DXGI_FORMAT_R16G16B16A16_FLOAT:
      return PIPE_FORMAT_R16G16B16A16_FLOAT;
   case DXGI_FORMAT_R16G16_FLOAT:
      return PIPE_FORMAT_R16G16_FLOAT;
   case DXGI_FORMAT_R16_FLOAT:
      return PIPE_FORMAT_R16_FLOAT;
   case DXGI_FORMAT_R9G9B9E5_SHAREDEXP:
      return PIPE_FORMAT_R9G9B9E5_FLOAT;
   case DXGI_FORMAT_R1_UNORM:
      return PIPE_FORMAT_R1_UNORM;

   case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
   case DXGI_FORMAT_R32G8X24_TYPELESS:
   case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
   case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
      return PIPE_FORMAT_Z32_FLOAT_S8X24_UINT;

   case DXGI_FORMAT_R10G10B10A2_TYPELESS:
   case DXGI_FORMAT_R10G10B10A2_UNORM:
       return PIPE_FORMAT_R10G10B10A2_UNORM;
   case DXGI_FORMAT_R10G10B10A2_UINT:
      return PIPE_FORMAT_R10G10B10A2_UINT;
   case DXGI_FORMAT_R11G11B10_FLOAT:
      return PIPE_FORMAT_R11G11B10_FLOAT;

   case DXGI_FORMAT_BC4_TYPELESS:
   case DXGI_FORMAT_BC4_UNORM:
      return PIPE_FORMAT_RGTC1_UNORM;
   case DXGI_FORMAT_BC4_SNORM:
      return PIPE_FORMAT_RGTC1_SNORM;

   case DXGI_FORMAT_BC5_TYPELESS:
   case DXGI_FORMAT_BC5_UNORM:
      return PIPE_FORMAT_RGTC2_UNORM;
   case DXGI_FORMAT_BC5_SNORM:
      return PIPE_FORMAT_RGTC2_SNORM;

   /* rk3588gpu-win D11-FL-FMT：BC6H 与 BC7 两族（六个格式，含 TYPELESS）映到
    * PIPE_FORMAT_BPTC_*。映射只在 FormatCaps.h 的 BptcPipeFormat 一处判，PC 单测
    * 逐个输入六个 DXGI 值（d3d10umd_format_caps）。能不能用不在这里答：能力问答
    * 与建资源仍走屏的 is_format_supported，panfrost 的格式表有这两个族
    * （src/panfrost/lib/pan_format.c 的格式表），开发板纹理特性寄存器的三位为 1
    * （开发板实测）。
    * 接法照 ref/virtio-win-mesa/src/gallium/frontends/d3d10umd/Format.cpp:244-256
    * （移植 12 行，同 MIT 许可头）。 */
   case DXGI_FORMAT_BC6H_TYPELESS:
   case DXGI_FORMAT_BC6H_UF16:
   case DXGI_FORMAT_BC6H_SF16:
   case DXGI_FORMAT_BC7_TYPELESS:
   case DXGI_FORMAT_BC7_UNORM:
   case DXGI_FORMAT_BC7_UNORM_SRGB:
      return d3d10umd_fmt::BptcPipeFormat((unsigned)Format);

   case DXGI_FORMAT_B5G6R5_UNORM:
      return PIPE_FORMAT_B5G6R5_UNORM;
   case DXGI_FORMAT_B5G5R5A1_UNORM:
      return PIPE_FORMAT_B5G5R5A1_UNORM;

   /* rk3588gpu-win D11-FL-FMT（11_1 的 16 位格式）：B4G4R4A4 映到
    * PIPE_FORMAT_B4G4R4A4_UNORM。映射只在 FormatCaps.h 的 B4G4R4A4PipeFormat
    * 一处判，PC 单测逐个输入边界值（d3d10umd_format_caps）。报不报给应用不在这里
    * 答：Device.cpp 按设备的 3D 管线等级决定回答哪一格（10_x 设备返回 0），能报的
    * 位仍从屏的 is_format_supported 拿。 */
   case DXGI_FORMAT_B4G4R4A4_UNORM:
      return d3d10umd_fmt::B4G4R4A4PipeFormat((unsigned)Format);

   case DXGI_FORMAT_B8G8R8A8_UNORM:
      return PIPE_FORMAT_B8G8R8A8_UNORM;
   case DXGI_FORMAT_B8G8R8X8_UNORM:
      return PIPE_FORMAT_B8G8R8X8_UNORM;
   case DXGI_FORMAT_B8G8R8A8_TYPELESS:
      return PIPE_FORMAT_B8G8R8A8_UNORM;
   case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
#if HAVE_SRGB
      return PIPE_FORMAT_B8G8R8A8_SRGB;
#else
      return PIPE_FORMAT_B8G8R8A8_UNORM;
#endif
   case DXGI_FORMAT_B8G8R8X8_TYPELESS:
      return PIPE_FORMAT_B8G8R8X8_UNORM;
   case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
#if HAVE_SRGB
      return PIPE_FORMAT_B8G8R8X8_SRGB;
#else
      return PIPE_FORMAT_B8G8R8X8_UNORM;
#endif

   case DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM:
      return PIPE_FORMAT_R10G10B10A2_UNORM;

   default:
      break;
   }

   /* 名字表里没有的格式写格式号，日志能看出是哪个 DXGI 格式；名字未知写
    * unknown（文本由 UmdPolicy.h 的纯函数给，PC 单测核对）。 */
   {
      char text[96];

      d3d10umd_policy::UnsupportedDxgiFormatText(text, sizeof text, (unsigned)Format,
                                                 FormatToName(Format));
      DebugPrintf("%s: %s\n", __func__, text);
   }
   return PIPE_FORMAT_NONE;
}



/* UmdPolicy.h 的 DxgiFormatName 与 SDK 头 shared/dxgiformat.h 的枚举取值编译期核对。 */
#define D3D10UMD_CHECK_DXGI_FMT(val, sym) \
   static_assert((unsigned)(sym) == (val), #sym " value must match dxgiformat.h");
D3D10UMD_DXGI_FORMAT_LIST(D3D10UMD_CHECK_DXGI_FMT)
#undef D3D10UMD_CHECK_DXGI_FMT

const char *
FormatToName(DXGI_FORMAT Format)
{
   return d3d10umd_policy::DxgiFormatName((unsigned)Format);
}
