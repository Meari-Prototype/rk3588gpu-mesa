/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * PanFormatBridgeNone.c --
 *    d3d10umd_pan10_format_row 的无 panfrost 档实现（接口见 PanFormatBridge.h）。
 *    meson.build 在 with_gallium_panfrost and with_panthor_win 不成立时编本文件
 *    代替 PanFormatBridge.c：DLL 里没有 v10 表，一律返回 false。调用方据此按
 *    满配口径回答（D3D9PanSupport）或不走 pan10 仿真屏（SimPan10Supported）。
 * 文档：D11-FL-FMT
 */

#include "PanFormatBridge.h"

bool
d3d10umd_pan10_format_row(enum pipe_format f, struct d3d10umd_pan_format_row *out)
{
   (void)f;
   (void)out;
   return false;
}
