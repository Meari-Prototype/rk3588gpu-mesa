/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 缓冲视图（模块文档 rk3588gpu-win/docs/d3d12/binding/buffer-views/）。
 *
 * 三个设备核心表项：pfnCreateConstantBufferView、pfnCreateShaderResourceView
 * （_0002）、pfnCreateUnorderedAccessView（_0002）。入口没有返回值，不调用
 * pfnSetErrorCb。参数不合法时写入原因，并把目的记录写成空描述符；目的句柄
 * 不属于 CBV/SRV/UAV 堆时只写原因，不改记录。
 *
 * 类型化缓冲按元素字节数把基址对齐到 64 字节后调用 pack_texel_buffer。
 * 辅助 8～15 字节写元素偏移与元素个数。UAV 计数器地址写辅助 16～23 字节。
 * 格式不能作为 texel 缓冲，或计数器偏移不合法时，整条写入空描述符并写出原因。
 *
 * 写入经 d3d12_descriptor_write。硬件描述符由设备上的函数表编出。分量映射
 * 不是缺省值时每台设备写一行后忽略：缓冲描述符没有分量映射。
 *
 * 每条描述符另写 16 字节的视图参数（格式、类别与标志、元素字节数、首元素、
 * 元素个数），经 d3d12_descriptor_view_write。空视图写成六项全 0。
 *
 * 文档：D12-BIND-BVIEW
 */

#ifndef D3D12_BUFFER_VIEW_H
#define D3D12_BUFFER_VIEW_H

#include "d3d12_adapter.h"

#ifdef __cplusplus
extern "C" {
#endif

void APIENTRY
d3d12_constant_buffer_view_create(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDI_CONSTANT_BUFFER_VIEW_DESC *desc,
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dest);

void APIENTRY
d3d12_shader_resource_view_create(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 *desc,
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dest);

void APIENTRY
d3d12_unordered_access_view_create(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 *desc,
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dest);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_BUFFER_VIEW_H */
