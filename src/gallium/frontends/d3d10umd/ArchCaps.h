/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * ArchCaps.h --
 *    D3D9 与 D3D10/11 两套 DDI 都要回答的几项硬件与驱动事实，收在一处：
 *    D3D9 的 GetCaps（D3D9Caps.h 的 WordCapsFill，类型 45、46、51）与
 *    D3D11 的 GetCaps（UmdPolicy.h 的 D3D11CapsAnswer，类型 132、134、137）
 *    从这里取值，两边不再各写一份常量。
 *
 *    不依赖 WDK 头：两套 DDI 的枚举名不同、取值相同，取值写死在这里，
 *    D3D9Adapter.cpp 与 Adapter.cpp 分别用 static_assert 对各自的 SDK 枚举。
 * 文档：D9-LOAD-CAPS
 */

#ifndef D3D10UMD_ARCH_CAPS_H
#define D3D10UMD_ARCH_CAPS_H

namespace d3d10umd_arch {

/* 分块渲染：Mali-G610 先把一个渲染通道的绘制按屏幕分块分箱，再逐块在片上
 * tile buffer 里完成光栅化与混合，符合 DDI 对 TileBasedDeferredRenderer 的
 * 定义"batches rendering commands and performs multipass rendering into tiles
 * or bins"。运行时与应用据此避免多余的渲染目标切换与回读。 */
static const unsigned TILE_BASED_DEFERRED_RENDERER = 1u;

/* 着色器最低精度：16 位。Mali-G610 的算术单元有 FP16。上报最低精度只是允许
 * 运行时交来带低精度修饰的着色器，驱动按更高精度计算仍符合规范。取值
 * D3DDDICAPS_SHADER_MIN_PRECISION_16_BIT（D3D9）与
 * D3D11_DDI_SHADER_MIN_PRECISION_16_BIT（D3D11）都是 2
 * [SDK: um/d3dumddi.h 的 D3DDDICAPS_SHADER_MIN_PRECISION、
 * um/d3d10umddi.h 的 D3D11_DDI_SHADER_MIN_PRECISION]。D3D9 一侧的顶点与像素
 * 两项、D3D11 一侧的像素与其余阶段两项都报这个值。 */
static const unsigned SHADER_MIN_PRECISION = 2u;

/* 标记能力：NONE（0）。两套 DDI 的 SetMarker 与 SetMarkerMode 入口都不写
 * 时间戳标记：D3D9 一侧的 SetMarker 记一次原因后返回 E_NOTIMPL，SetMarkerMode
 * 按 MarkerModeVerdictOf 受理（D3D9State.cpp）；D3D11 一侧记一次原因后不做事
 * （DeviceFuncsWddm.cpp，入口没有返回值）。取值 D3DDDIMT_NONE（D3D9）与
 * D3DWDDM1_3DDI_MARKER_TYPE_NONE（D3D11）都是 0
 * [SDK: um/d3dumddi.h 的 D3DDDI_MARKERTYPE、um/d3d10umddi.h 的
 * D3DWDDM1_3DDI_MARKER_TYPE]。入口实现了时间戳标记之后改为 PROFILE（1）。 */
static const unsigned MARKER_TYPE = 0u;

/* D3D9 的 pfnSetMarkerMode 收到的模式能否照办。能力 51 报 NONE，运行时仍可能
 * 调 SetMarkerMode(D3DDDIMT_NONE, 0) 表示"不要标记"：本驱动本来就不写标记，
 * 照办即可，返回 S_OK [SDK: pfnSetMarkerMode]。要
 * PROFILE（1）或别的类型、或 Flags 带 D3DDDI_SETMARKERMODE_CUSTOMDRIVEREVENTS
 * （0x1，要求在命令缓冲里加驱动自定的事件）时做不到，返回 E_NOTIMPL 并写原因。
 * 纯函数。 */
enum MarkerModeVerdict {
   MARKER_MODE_OK = 0,     /* 类型与本驱动报的相同、Flags 为 0 */
   MARKER_MODE_TYPE,       /* 类型不是 NONE：本驱动不写时间戳标记 */
   MARKER_MODE_FLAGS,      /* 类型是 NONE 但 Flags 不为 0 */
};

static inline MarkerModeVerdict
MarkerModeVerdictOf(unsigned type, unsigned flags)
{
   if (type != MARKER_TYPE)
      return MARKER_MODE_TYPE;
   if (flags != 0u)
      return MARKER_MODE_FLAGS;
   return MARKER_MODE_OK;
}

} /* namespace d3d10umd_arch */

#endif /* D3D10UMD_ARCH_CAPS_H */
