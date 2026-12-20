/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 采样器的入口与静态采样器编码（模块文档
 * rk3588gpu-win/docs/d3d12/textures/samplers/）。
 *
 * pfnCreateSampler 收动态采样器描述（D3D12DDIARG_CREATE_SAMPLER_0096），先由
 * d3d12_sampler_rules.h 换成采样器参数，再经设备的按架构函数表编成 32 字节硬
 * 件描述，与 24 字节全 0 的保留区一起经 d3d12_descriptor_write 写进采样器堆的
 * 记录。着色器可见的采样器堆由写入函数同步写 GPU 一侧的硬件描述符数组。表外
 * 的字段换成缺省值并写原因（对象、字段与原值，同一字段只写第一次），描述仍然
 * 写入。
 *
 * d3d12_static_sampler_encode 把根签名里 D3D12DDI_STATIC_SAMPLER_0100 的副本编
 * 成 32 字节硬件描述。根签名建静态采样器集合时逐个调用，结果写进第 3 套集合
 * 的内嵌 GPU 内存的第 i × 32 字节（d3d12_root_signature.c）。
 *
 * 文档：D12-TEX-SAMP
 */

#ifndef D3D12_SAMPLER_H
#define D3D12_SAMPLER_H

#include "d3d12_adapter.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_device;

/* pfnCreateSampler：把采样器写进 dest 所在的采样器堆。没有返回值；失败与拒绝
 * 各写一行原因。目的句柄为空或不在采样器堆里时不写记录。 */
void APIENTRY
d3d12_sampler_create(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_SAMPLER_0096 *desc,
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dest);

/* 由静态采样器描述编出 32 字节硬件描述，写进 out。表外字段按规则头换成缺省
 * 值，每个字段写一行原因（静态采样器的寄存器与空间、字段与原值），同一字段只
 * 写第一次，编码仍然进行。收下返回 true；desc 或 out 为空、设备没有按架构函数表
 * 时写一行原因并返回 false，out（非空时）写成 32 字节全零。 */
bool
d3d12_static_sampler_encode(const struct d3d12_device *dev,
                            const D3D12DDI_STATIC_SAMPLER_0100 *desc,
                            void *out);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_SAMPLER_H */
