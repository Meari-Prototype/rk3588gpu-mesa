/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 描述符拷贝（模块文档 rk3588gpu-win/docs/d3d12/binding/descriptor-copy/）。
 *
 * 两个设备核心表项：pfnCopyDescriptors 与 pfnCopyDescriptorsSimple，原型都是
 * _0003。入口没有返回值。参数不合法或区间放不进所属堆时写入原因，跳过当前
 * 区间对的其余部分，继续下一对。不调用 pfnSetErrorCb。
 *
 * 复制的是源记录的 0～55 字节，经 d3d12_descriptor_write 写到目的；每条描述符
 * 另有 16 字节的视图参数，经 d3d12_descriptor_view_write 一并写到目的。56～63
 * 字节是所属堆的地址，不复制。着色器可见的目的堆由写入函数同步写 GPU 内存。
 * 源在着色器可见堆时仍读 CPU 侧记录：GPU 一侧是写合并内存，读它得不到刚写
 * 入的字节。
 *
 * 两个入口不加锁。同一条描述符的并发复制由应用避免。不同描述符的复制互不
 * 影响。
 *
 * 文档：D12-BIND-DCOPY
 */

#ifndef D3D12_DESCRIPTOR_COPY_H
#define D3D12_DESCRIPTOR_COPY_H

#include "d3d12_adapter.h"

#ifdef __cplusplus
extern "C" {
#endif

void APIENTRY
d3d12_descriptor_copy(
   D3D12DDI_HDEVICE hDevice,
   UINT NumDestDescriptorRanges,
   const D3D12DDI_CPU_DESCRIPTOR_HANDLE *pDestDescriptorRangeStarts,
   const UINT *pDestDescriptorRangeSizes,
   UINT NumSrcDescriptorRanges,
   const D3D12DDI_CPU_DESCRIPTOR_HANDLE *pSrcDescriptorRangeStarts,
   const UINT *pSrcDescriptorRangeSizes,
   D3D12DDI_DESCRIPTOR_HEAP_TYPE DescriptorHeapsType);

void APIENTRY
d3d12_descriptor_copy_simple(
   D3D12DDI_HDEVICE hDevice, UINT NumDescriptors,
   D3D12DDI_CPU_DESCRIPTOR_HANDLE DestDescriptorRangeStart,
   D3D12DDI_CPU_DESCRIPTOR_HANDLE SrcDescriptorRangeStart,
   D3D12DDI_DESCRIPTOR_HEAP_TYPE DescriptorHeapsType);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_DESCRIPTOR_COPY_H */
