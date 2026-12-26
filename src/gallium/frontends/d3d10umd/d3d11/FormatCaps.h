/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * FormatCaps.h --
 *    rk3588gpu-win D11-FL-FMT：BC6H 与 BC7 的格式映射，与 pan10 仿真屏的格式位判定；
 *    rk3588gpu-win D11-FL-FMT（16 位格式）：B4G4R4A4 的映射，与 B5G6R5、B5G5R5A1、
 *    B4G4R4A4 三种格式按功能等级不报的格式位。
 *    纯逻辑：不依赖 WDK / D3D 头、不读全局状态。PC 单测直接 #include
 *    （src/gallium/frontends/d3d10umd/hosttest/meson.build 的 d3d10umd_format_caps；那里把
 *    ../pan_format.c 按 PAN_ARCH=10 与桥文件 PanFormatBridge.c 编进测试，经
 *    d3d10umd_pan10_format_row 取 v10 格式表的真行）。
 *
 *    三件事：
 *      1. DXGI 的六个 BC6H/BC7 格式到 PIPE_FORMAT_BPTC_* 的映射。Format.cpp 的
 *         FormatTranslate 调它，六个格式只在这一处判。
 *      2. RK_D3D10_FAKE_SCREEN=pan10 假屏的一行判定。Device.cpp 的
 *         SimPan10Supported 把真表的一行、图块大小与压缩标志传进来；单测用同
 *         一个函数，传入 panfrost 真表与两块纹理特性位，各问一遍格式位。
 *      3. 16 位格式 B4G4R4A4（115）的映射，与三种 16 位格式在各功能等级上不报的
 *         格式位。Format.cpp 的 FormatTranslate 与 Device.cpp 的
 *         CheckFormatSupportCaps、CheckMultisampleQualityLevelsAnswer 调它。
 *      4. 渲染目标与采样视图两问的结果到 CheckFormatSupport 的格式位（纯整数格式
 *         不报混合与过滤采样）。Device.cpp 的 CheckFormatSupportCaps 调它。
 * 文档：D11-FL-FMT
 */

#ifndef D3D10UMD_FORMAT_CAPS_H
#define D3D10UMD_FORMAT_CAPS_H

#include <stdint.h>

#include "util/format/u_format.h"

#include "PanFormatBridge.h"

namespace d3d10umd_fmt {

/* DXGI 的六个 BC6H/BC7 格式号 [SDK: shared/dxgiformat.h 的 DXGI_FORMAT_BC6H_TYPELESS 等六个]。单测不包含
 * WDK 头，按原值输入。 */
enum DxgiBptcFormat {
   DXGI_FMT_BC6H_TYPELESS = 94,
   DXGI_FMT_BC6H_UF16 = 95,
   DXGI_FMT_BC6H_SF16 = 96,
   DXGI_FMT_BC7_TYPELESS = 97,
   DXGI_FMT_BC7_UNORM = 98,
   DXGI_FMT_BC7_UNORM_SRGB = 99,
};

/* 六个格式的映射。TYPELESS 映到同宽度的有类型格式：gallium 没有无类型格式，
 * BC1～BC3 的 TYPELESS 同口径（见 Format.cpp）。TYPELESS 的 BC6H 按 UF16 映，
 * 接法照 ref/virtio-win-mesa/src/gallium/frontends/d3d10umd/Format.cpp:244-256。
 * 不是这六个格式时返回 PIPE_FORMAT_NONE。 */
inline enum pipe_format
BptcPipeFormat(unsigned dxgi_format)
{
   switch (dxgi_format) {
   case DXGI_FMT_BC6H_TYPELESS:
   case DXGI_FMT_BC6H_UF16:
      return PIPE_FORMAT_BPTC_RGB_UFLOAT;
   case DXGI_FMT_BC6H_SF16:
      return PIPE_FORMAT_BPTC_RGB_FLOAT;
   case DXGI_FMT_BC7_TYPELESS:
   case DXGI_FMT_BC7_UNORM:
      return PIPE_FORMAT_BPTC_RGBA_UNORM;
   case DXGI_FMT_BC7_UNORM_SRGB:
      return PIPE_FORMAT_BPTC_SRGBA;
   default:
      return PIPE_FORMAT_NONE;
   }
}

/* 三种 16 位打包格式 [SDK: shared/dxgiformat.h 的 DXGI_FORMAT_B5G6R5_UNORM、DXGI_FORMAT_B5G5R5A1_UNORM、DXGI_FORMAT_B4G4R4A4_UNORM]。单测不包含 WDK 头，
 * 按原值输入。 */
enum DxgiBpp16Format {
   DXGI_FMT_B5G6R5_UNORM = 85,
   DXGI_FMT_B5G5R5A1_UNORM = 86,
   DXGI_FMT_B4G4R4A4_UNORM = 115,
};

/* B4G4R4A4 的映射。panfrost 的 v10 格式表有这一行（可采样、可当渲染目标、不能
 * 当存储图像）[参考: src/panfrost/lib/pan_format.c:463]，因此映到同布局的 pipe
 * 格式，能不能用仍由屏的 is_format_supported 回答。不是这个格式时回
 * PIPE_FORMAT_NONE。 */
inline enum pipe_format
B4G4R4A4PipeFormat(unsigned dxgi_format)
{
   if (dxgi_format == DXGI_FMT_B4G4R4A4_UNORM) {
      return PIPE_FORMAT_B4G4R4A4_UNORM;
   }
   return PIPE_FORMAT_NONE;
}

/* CheckFormatSupport 的格式位 [SDK: um/d3d10umddi.h 的 D3D10_DDI_FORMAT_SUPPORT_*]。单测不包含 WDK 头，
 * 按原值写；Device.cpp 用 static_assert 与 SDK 对齐。 */
enum DdiFormatSupportBit {
   DDI_FMT_SHADER_SAMPLE = 0x1u,
   DDI_FMT_RENDERTARGET = 0x2u,
   DDI_FMT_BLENDABLE = 0x4u,
   DDI_FMT_MULTISAMPLE_RENDERTARGET = 0x8u,
   DDI_FMT_MULTISAMPLE_LOAD = 0x10u,
   DDI_FMT_VERTEX_BUFFER = 0x100u,
   DDI_FMT_UAV_WRITES = 0x200u,
   DDI_FMT_BUFFER = 0x400u,
   DDI_FMT_SHADER_GATHER = 0x4000u,
   DDI_FMT_UAV_READS = 0x20000u,
};

/* 渲染目标与采样视图两问的结果到格式位。
 *   - RENDERTARGET：能当渲染目标；
 *   - BLENDABLE：能当渲染目标且不是纯整数格式。D3D 的整数渲染目标不做混合
 *     [SDK: um/d3d10umddi.h 的 D3D10_DDI_FORMAT_SUPPORT_BLENDABLE]；panfrost 能渲染的非整数格式混合经固定功能或
 *     blend shader 回退都能做；
 *   - SHADER_SAMPLE：能建采样视图且不是纯整数格式。这一位是"能用任意过滤采样"
 *     [SDK: um/d3d10umddi.h 的 D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE]，整数格式只能 ld 与点取；
 *   - SHADER_GATHER（只在 d3d11 为真，即 11.x 接口的设备上报）：能建采样视图即报，
 *     不看是不是整数。gather4 不过滤，只取四个纹素的一个分量；D3D11 起 gather4 可
 *     以取多分量格式的任一分量 [参考: ext-src/d3d11-functional-spec/
 *     D3D11_3_FunctionalSpec.htm 第 22.4.2 节与 D3D11 的指令变化表]，整数格式同样可取。
 * pure_integer 取 util_format_is_pure_integer。 */
inline unsigned
RenderSampleBits(bool render_target, bool sampler_view, bool pure_integer, bool d3d11)
{
   unsigned caps = 0;

   if (render_target) {
      caps |= DDI_FMT_RENDERTARGET;
      if (!pure_integer)
         caps |= DDI_FMT_BLENDABLE;
   }
   if (sampler_view && !pure_integer)
      caps |= DDI_FMT_SHADER_SAMPLE;
   if (d3d11 && sampler_view)
      caps |= DDI_FMT_SHADER_GATHER;
   return caps;
}

/* B5G6R5、B5G5R5A1、B4G4R4A4 三种 16 位格式在某个功能等级上不报的格式位。
 * 依据是 Windows 8 对这三种格式的要求表 [参考: ext-src/windows-driver-docs/
 * windows-driver-docs-pr/display/directx-feature-improvements-in-windows-8.md 的
 * "Pixel formats (5551, 565, 4444)"]：表里标 No 的能力不报，Required 与 Optional
 * 的能力照屏的真实能力报（Optional 的也报，报了的位都真能用）。
 *   - 9_x：有类型缓冲、顶点缓冲、ld（含 ld2dms，即 MULTISAMPLE_LOAD）、gather4、
 *     UAV 不报；4444 与 5551 的渲染目标、混合不报，于是多重采样渲染目标也不报；
 *     565 的渲染目标与混合必需，4x 多重采样可选；
 *   - 10_0、10_1：gather4 与 UAV 不报，其余照报（渲染目标与混合对 4444、5551 可选）；
 *   - 11_0 起：都照报。
 * DDI 的 3D 管线等级是 10_0 = 0、10_1 = 1、11_0 = 2、11_1 = 3、9_1～9_3 = 4～6、
 * 12_0 = 7、12_1 = 8 [SDK: um/d3d10umddi.h 的 D3D11DDI_3DPIPELINELEVEL]；9_x 的值比 11_0 大，不能按
 * 数值大小判。枚举外的等级一位都不报。不是这三种格式时返回 0（不去掉任何位）。 */
inline unsigned
Bpp16ExcludedBits(unsigned dxgi_format, unsigned pipeline_level)
{
   if (dxgi_format != DXGI_FMT_B5G6R5_UNORM && dxgi_format != DXGI_FMT_B5G5R5A1_UNORM &&
       dxgi_format != DXGI_FMT_B4G4R4A4_UNORM) {
      return 0u;
   }
   switch (pipeline_level) {
   case 4:   /* D3D11_1DDI_3DPIPELINELEVEL_9_1 */
   case 5:   /* D3D11_1DDI_3DPIPELINELEVEL_9_2 */
   case 6: { /* D3D11_1DDI_3DPIPELINELEVEL_9_3 */
      unsigned no = DDI_FMT_BUFFER | DDI_FMT_VERTEX_BUFFER | DDI_FMT_MULTISAMPLE_LOAD |
                    DDI_FMT_SHADER_GATHER | DDI_FMT_UAV_WRITES | DDI_FMT_UAV_READS;
      if (dxgi_format != DXGI_FMT_B5G6R5_UNORM)
         no |= DDI_FMT_RENDERTARGET | DDI_FMT_BLENDABLE | DDI_FMT_MULTISAMPLE_RENDERTARGET;
      return no;
   }
   case 0:   /* D3D10DDI_3DPIPELINELEVEL_10_0 */
   case 1:   /* D3D10DDI_3DPIPELINELEVEL_10_1 */
      return DDI_FMT_SHADER_GATHER | DDI_FMT_UAV_WRITES | DDI_FMT_UAV_READS;
   case 2:   /* D3D11DDI_3DPIPELINELEVEL_11_0 */
   case 3:   /* D3D11_1DDI_3DPIPELINELEVEL_11_1 */
   case 7:   /* D3DWDDM2_0DDI_3DPIPELINELEVEL_12_0 */
   case 8:   /* D3DWDDM2_0DDI_3DPIPELINELEVEL_12_1 */
      return 0u;
   default:
      return ~0u;
   }
}

/* CheckMultisampleQualityLevels 对这三种格式回不回采样档：多重采样渲染目标那一位
 * 不在 Bpp16ExcludedBits 里时才回。 */
inline bool
Bpp16MultisampleAnswered(unsigned dxgi_format, unsigned pipeline_level)
{
   return (Bpp16ExcludedBits(dxgi_format, pipeline_level) &
           DDI_FMT_MULTISAMPLE_RENDERTARGET) == 0u;
}

/* panfrost 格式表一行里判定要用的三个字段：调用方从 d3d10umd_pan10_format_row
 * （PanFormatBridge.h）的出参逐字段拷进来，是中性结构，不是 struct pan_format 的
 * 内存镜像（hw 是 21 位的原值、texfeat_bit 5 位、bind 6 位）。 */
struct PanFormatRow {
   unsigned hw;
   unsigned texfeat_bit;
   unsigned bind;
};

/* 格式表的绑定位，取 PanFormatBridge.h 的 D3D10UMD_PAN_BIND_*。数值与
 * pan_format.h 的 PAN_BIND_* 相同，由桥文件 PanFormatBridge.c 的 static_assert 锁住。 */
enum PanBind {
   PAN_BIND_DEPTH_STENCIL = D3D10UMD_PAN_BIND_DEPTH_STENCIL,
   PAN_BIND_RENDER_TARGET = D3D10UMD_PAN_BIND_RENDER_TARGET,
   PAN_BIND_SAMPLER_VIEW = D3D10UMD_PAN_BIND_SAMPLER_VIEW,
   PAN_BIND_VERTEX_BUFFER = D3D10UMD_PAN_BIND_VERTEX_BUFFER,
   PAN_BIND_STORAGE_IMAGE = D3D10UMD_PAN_BIND_STORAGE_IMAGE,
   PAN_BIND_TEXEL_BUFFER = D3D10UMD_PAN_BIND_TEXEL_BUFFER,
};

/* 开发板 Mali-G610 的纹理特性寄存器原值：BC6H UF16、BC6H SF16、BC7 UNORM 三位
 * （14、15、16）为 1（开发板实测）。单测把它当 panfrost 真表的已知位。 */
inline unsigned
Pan10BoardTexFeat(void)
{
   return 0xc1ffff9eu;
}

/* 假屏在电脑上能确认的纹理特性位：只认开发板这三位。其余压缩格式的位与 GPU 的
 * 选件有关，电脑上不知道，仍按不支持答（与 D3D-RES-FMT 的 design.md 同口径）。
 * 位号见 [SDK: src/panfrost/genxml/v10.xml]。 */
inline unsigned
Pan10KnownTexFeatMask(void)
{
   return (1u << 14) | (1u << 15) | (1u << 16);
}

/* 一行格式表在某个采样数、某个绑定下能不能用。规则与 panfrost 的
 * panfrost_is_format_supported（src/gallium/drivers/panfrost/pan_screen.c:165-223）
 * 同：
 *   - 采样数必须是 2 的幂且不超过该图块大小的上限，v10 不收 2 采样；
 *   - 压缩格式要看纹理特性位，位没置的答不支持；
 *   - hw 的格式索引非 0，且格式表给了这个绑定。
 * tib_bytes 是色图块里这个格式每像素占的字节数（可混合的 UNORM / sRGB 恒为 4，
 * 其余按块大小取 2 的幂）。depth_is_s8 用来复现 panfrost 对 S8_UINT 的特别处理：
 * 它在开发板实际存成 X8S8_UINT，不能绑成深度模板。 */
inline bool
PanFormatRowSupported(const PanFormatRow &row, unsigned tib_bytes, bool compressed,
                      unsigned texfeat_mask, unsigned samples, unsigned want_bind,
                      bool depth_is_s8)
{
   if (tib_bytes == 0) {
      return false;
   }

   unsigned max_msaa = 32768u / (8u * tib_bytes * 16u);
   if (max_msaa > 16u) {
      max_msaa = 16u;
   }
   unsigned count = samples ? samples : 1u;
   if (samples != 0 && (samples & (samples - 1u)) != 0) {
      return false;
   }
   if (count > max_msaa || samples == 2) {
      return false;
   }

   if (compressed) {
      if (row.texfeat_bit >= 32 || (texfeat_mask & (1u << row.texfeat_bit)) == 0) {
         return false;
      }
   }

   unsigned have = row.bind;
   if (depth_is_s8 && (want_bind & PAN_BIND_DEPTH_STENCIL) != 0) {
      have &= ~(unsigned)PAN_BIND_DEPTH_STENCIL;
   }
   return ((row.hw >> 12) & 0xffu) != 0 && (want_bind & ~have) == 0;
}

} /* namespace d3d10umd_fmt */

#endif /* D3D10UMD_FORMAT_CAPS_H */
