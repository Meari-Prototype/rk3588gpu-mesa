/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * PanFormatBridge.c --
 *    d3d10umd_pan10_format_row 的 panfrost 档实现（接口见 PanFormatBridge.h）。
 *    C 编译、直接包含 pan_format.h，按真结构读两张 v10 表：上游改了
 *    struct pan_format / struct pan_blendable_format 的布局时这里跟着重编，
 *    前端不再自己抄一份布局。pan_format.h 里 pan_blendable_formats_v* 的声明
 *    不在 extern "C" 里，C++ 前端不能直接包含它，所以经这一层 C 桥。
 *
 *    meson.build 只在 with_gallium_panfrost and with_panthor_win 时编本文件
 *    （其余档编 PanFormatBridgeNone.c）；单测按 PAN_ARCH=10 把 ../pan_format.c
 *    与本文件一起编进测试程序（src/gallium/frontends/d3d10umd/hosttest/meson.build）。
 * 文档：D11-FL-FMT
 */

#include <assert.h>

#include "pan_format.h"

#include "PanFormatBridge.h"

/* 中性绑定位与 panfrost 的数值逐个相等，bind 因此原样拷贝。 */
static_assert(D3D10UMD_PAN_BIND_DEPTH_STENCIL == PAN_BIND_DEPTH_STENCIL,
              "PAN_BIND_DEPTH_STENCIL drift");
static_assert(D3D10UMD_PAN_BIND_RENDER_TARGET == PAN_BIND_RENDER_TARGET,
              "PAN_BIND_RENDER_TARGET drift");
static_assert(D3D10UMD_PAN_BIND_SAMPLER_VIEW == PAN_BIND_SAMPLER_VIEW,
              "PAN_BIND_SAMPLER_VIEW drift");
static_assert(D3D10UMD_PAN_BIND_VERTEX_BUFFER == PAN_BIND_VERTEX_BUFFER,
              "PAN_BIND_VERTEX_BUFFER drift");
static_assert(D3D10UMD_PAN_BIND_STORAGE_IMAGE == PAN_BIND_STORAGE_IMAGE,
              "PAN_BIND_STORAGE_IMAGE drift");
static_assert(D3D10UMD_PAN_BIND_TEXEL_BUFFER == PAN_BIND_TEXEL_BUFFER,
              "PAN_BIND_TEXEL_BUFFER drift");

bool
d3d10umd_pan10_format_row(enum pipe_format f, struct d3d10umd_pan_format_row *out)
{
   if (f == PIPE_FORMAT_NONE || (unsigned)f >= PIPE_FORMAT_COUNT)
      return false;

   const struct pan_format *fmt = &pan_pipe_format_v10[f];
   out->hw = fmt->hw;
   out->texfeat_bit = fmt->texfeat_bit;
   out->bind = fmt->bind;
   out->blend_internal = pan_blendable_formats_v10[f].internal;
   return true;
}
