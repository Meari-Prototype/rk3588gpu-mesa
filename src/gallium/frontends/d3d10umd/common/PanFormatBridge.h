/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * PanFormatBridge.h --
 *    panfrost v10（Mali-G610）格式表的一行，换成前端自己的中性结构。
 *    C 与 C++ 都能包含；只依赖 stdint.h、stdbool.h 与 util/format/u_formats.h
 *    （enum pipe_format），不带 panfrost 的头进前端。
 *
 *    实现有两份，由 meson.build 按同一条件二选一（不靠链接器兜底）：
 *      - PanFormatBridge.c：with_gallium_panfrost and with_panthor_win 档。
 *        C 编译、直接包含 pan_format.h，按真结构读 pan_pipe_format_v10 与
 *        pan_blendable_formats_v10，布局由编译器保证；D3D10UMD_PAN_BIND_* 与
 *        PAN_BIND_* 的数值由该文件的 static_assert 锁住。
 *      - PanFormatBridgeNone.c：其余档（只有 softpipe），恒返回 false。
 *    同一条件下前端定义 D3D10UMD_HAVE_PANFROST（meson.build）。
 *
 *    调用方：D3D9Adapter.cpp 的 D3D9PanSupport、Device.cpp 的
 *    SimPan10Supported；单测 PanFormatBridge_test.c 逐格式把本函数的输出与
 *    按真结构读出的值对照。
 * 文档：D11-FL-FMT
 */

#ifndef D3D10UMD_PAN_FORMAT_BRIDGE_H
#define D3D10UMD_PAN_FORMAT_BRIDGE_H

#include <stdbool.h>
#include <stdint.h>

#include "util/format/u_formats.h"

#ifdef __cplusplus
extern "C" {
#endif

/* panfrost 的格式绑定位（pan_format.h 的 PAN_BIND_*），数值相同。 */
#define D3D10UMD_PAN_BIND_DEPTH_STENCIL (1u << 0) /* PAN_BIND_DEPTH_STENCIL */
#define D3D10UMD_PAN_BIND_RENDER_TARGET (1u << 1) /* PAN_BIND_RENDER_TARGET */
#define D3D10UMD_PAN_BIND_SAMPLER_VIEW  (1u << 2) /* PAN_BIND_SAMPLER_VIEW */
#define D3D10UMD_PAN_BIND_VERTEX_BUFFER (1u << 3) /* PAN_BIND_VERTEX_BUFFER */
#define D3D10UMD_PAN_BIND_STORAGE_IMAGE (1u << 4) /* PAN_BIND_STORAGE_IMAGE */
#define D3D10UMD_PAN_BIND_TEXEL_BUFFER  (1u << 5) /* PAN_BIND_TEXEL_BUFFER */

/* v10 表里一个格式的一行。 */
struct d3d10umd_pan_format_row {
   uint32_t hw;             /* pan_pipe_format_v10[f].hw 原值（21 位） */
   uint32_t texfeat_bit;    /* pan_pipe_format_v10[f].texfeat_bit（5 位） */
   uint32_t bind;           /* pan_pipe_format_v10[f].bind：D3D10UMD_PAN_BIND_* */
   uint32_t blend_internal; /* pan_blendable_formats_v10[f].internal，0 = 不可固定功能混色 */
};

/* 取格式 f 在 v10 表里的一行。f 是 PIPE_FORMAT_NONE、越界（>= PIPE_FORMAT_COUNT），
 * 或本档没有 panfrost（PanFormatBridgeNone.c）时返回 false，*out 不写；其余返回
 * true，表里没有这一行的格式各字段为 0。 */
bool
d3d10umd_pan10_format_row(enum pipe_format f, struct d3d10umd_pan_format_row *out);

#ifdef __cplusplus
}
#endif

#endif /* D3D10UMD_PAN_FORMAT_BRIDGE_H */
