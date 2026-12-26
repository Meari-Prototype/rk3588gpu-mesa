/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9 前端的平台头（本文件是新写的，不是导入）。
 *
 * 参考实现（ref/virtio-win-mesa）把平台相关的部分放在两层：
 * 一层是虚拟 GPU 层（日志、调试开关、带标签 flush、Venus 查询、资源所有权
 * 标记），另一层是 GDI 内核接口层（从 HDC 建设备、内核回调包装、Present
 * 信息）。本项目没有这两层。D3D10 前端已经换成自己的路径（Debug.h 日志、
 * panfrost 建屏、D3DKMT.cpp 内核垫片）；D3D9 前端的平台相关部分如下：
 *   日志接 Debug.h；调试开关接 util 的 debug_get_bool_option；带
 *     标签 flush 接 pipe->flush（gallium 的 flush 没有标签位，标签只在
 *     详细日志留痕）。
 *   Venus 的多重采样与各向异性查询换 gallium 屏幕能力（panfrost
 *     v10 的能力数据，D3D9Caps.h），Venus 一段与 HDC 建设备入口（只被它
 *     用）已删。
 *   建设备、驻留与函数指针一族的垫片删掉，建设备换本项目建屏幕
 *     与上下文的路径（d3d10_create_device_screen，运行时回调收进
 *     D3D9Device）。
 *   资源路径的分配私有数据换本项目的两级结构（RKG_SURF_PRIV /
 *     RKG_ALLOC_PRIV2，D3D9Alloc.h）；交换私有数据、winsys 句柄型兼容名、
 *     CPU 读回资源标志与资源所有权垫片、建设备的资源路径字段整段删除。
 *   Present 信息结构与 flush_frontbuffer 呈现路径删掉，交帧换
 *     运行时 pfnPresentCb（D3D9Present.h 的判定，D3D9Resource.cpp 的出口）。
 *     参考实现两层的名字与转发垫片全部退出 D3D9 前端，调用点直
 *     接用 Debug.h、util/u_debug.h 与 pipe_context::flush；本文件只剩
 *     所需的头文件包含。
 * 文档：D9-LOAD
 */

#ifndef D3D9_PLATFORM_H
#define D3D9_PLATFORM_H

#include "Debug.h"
#include "util/u_debug.h"

#include "pipe/p_context.h"
#include "pipe/p_defines.h"
#include "pipe/p_screen.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>

#include <windows.h>
/* d3d10umddi.h 连带 d3dumddi.h、d3dkmthk.h、dxgiddi.h。 */
#include <d3d10umddi.h>

#include "frontend/winsys_handle.h"

#endif /* D3D9_PLATFORM_H */
