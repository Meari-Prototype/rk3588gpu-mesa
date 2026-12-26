/* SPDX-License-Identifier: MIT */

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
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 * OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT.
 * IN NO EVENT SHALL THE COPYRIGHT OWNER(S) AND/OR ITS SUPPLIERS BE
 * LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION
 * OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION
 * WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * The above copyright notice and this permission notice (including the
 * next paragraph) shall be included in all copies or substantial portions
 * of the Software.
 *
 **************************************************************************/

/*
 * ShaderIfaceCb.h --
 *   接口的隐藏常量缓冲槽 14 的装填。与设备、pipe 无关的纯函数：输入类实例数、
 * 选择下标与 D3D11DDIARG_POINTERDATA，输出 2N 个 vec4 与拒绝原因。DDI 入口
 * （Shader.cpp 的 *SetShaderWithIfaces）与着色器单测共用这一份装填，布局的
 * 任一字段错位都会在单测里露出来。布局见
 * rk3588gpu-win/docs/d3d11/sm5/interfaces/design.md。
 * 文档：D11-SM5-IFACE
 */

#ifndef SHADER_IFACE_CB_H
#define SHADER_IFACE_CB_H

#include <stdint.h>

#include "DriverIncludes.h"   /* D3D11DDIARG_POINTERDATA */

#ifdef __cplusplus
extern "C" {
#endif

/* 命中的异常位。装填总是完成（截断后继续），位用来给调用方决定记不记日志。 */
#define SHADER_IFACE_CB_INSTANCES_CLAMPED (1u << 0)  /* 类实例数超过 N，只写前 N 个 */
#define SHADER_IFACE_CB_OFFSET_UNALIGNED  (1u << 1)  /* uCBOffset 不是 16 的倍数 */
#define SHADER_IFACE_CB_CBID_OUT_OF_RANGE (1u << 2)  /* uCBID 落在应用槽 0..13 之外 */

/* reason 缓冲的建议长度。三条原因按字段上界拼起来约 330 字节（各条的对象、
 * 字段与取值都写满），取 512 留出余量，第三条不会被挤掉。 */
#define SHADER_IFACE_CB_REASON_MAX 512

/* 按槽 14 的布局装填 2N 个 vec4：
 *   words[i]                  = 实例 i 的选择下标（字节偏移 4i）
 *   words[4 * (N + i) + 0..3] = uCBID、uCBOffset >> 4、uBaseTex、uBaseSamp
 * 没给到的实例留 0。words 至少要有 8N 个 uint32（2N 个 vec4）。
 *
 * p_ifaces 与 p_pointer_data 在类实例数大于 0 时是运行时给的数组；p_pointer_data
 * 为空时只写选择下标（防御）。返回命中的异常位（SHADER_IFACE_CB_*），reason 写
 * 英文原因：每条含对象、字段与取值，多条用 "; " 分隔；没有异常时写空串。
 * instances 为 0 时直接返回 0、reason 为空、words 不写。 */
unsigned
ShaderIfaceCbPack(unsigned instances, unsigned num_class_instances,
                  const unsigned *p_ifaces,
                  const D3D11DDIARG_POINTERDATA *p_pointer_data,
                  uint32_t *words, char *reason, unsigned reason_size);

#ifdef __cplusplus
}
#endif

#endif /* SHADER_IFACE_CB_H */
