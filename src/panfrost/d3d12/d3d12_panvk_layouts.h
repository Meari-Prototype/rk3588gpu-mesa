/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 按设备取四套内部绑定布局（模块文档
 * rk3588gpu-win/docs/d3d12/binding/heap-tables/ 与
 * rk3588gpu-win/docs/d3d12/shaders/compile-hook/）。
 *
 * 布局由 d3d12_shader_panvk.c 在建设备的第五步登记，拆设备时收回。
 * 编译入口与外部描述符集都按设备对象取这份副本。找不到时返回假，不写 out。
 *
 * 文档：D12-BIND-HTAB
 */

#ifndef D3D12_PANVK_LAYOUTS_H
#define D3D12_PANVK_LAYOUTS_H

#include <stdbool.h>

struct d3d12_device;
struct panvk_d3d12_binding_layouts;

/* 找到时把四个布局句柄复制到 out，并返回真。dev 或 out 为空，或这台设备
 * 没有登记过布局时返回假，不写 out。调用方拿到副本之后不再持锁。 */
bool
d3d12_panvk_layouts_get(struct d3d12_device *dev,
                        struct panvk_d3d12_binding_layouts *out);

#endif /* D3D12_PANVK_LAYOUTS_H */
