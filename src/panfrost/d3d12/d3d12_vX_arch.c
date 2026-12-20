/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 按 GPU 架构编译的模板（模块文档 rk3588gpu-win/docs/d3d12/backend/static-link/）。
 *
 * 本文件按 -DPAN_ARCH=10、12、13 各编一份（meson.build 的 d3d12_umd_arch_libs），
 * d3d12_per_arch() 把下面的名字展开成 d3d12_v10_arch_name、
 * d3d12_v10_arch_funcs 等三套互不冲突的符号。支持哪个架构由 PAN_ARCH 决定，
 * 其余取值在预编译期报错；后缀与架构名的对应写在 d3d12_arch.h。
 *
 * 表里的项供建设备时选表与日志使用；缓冲描述符的四项定义在
 * d3d12_vX_views.c，采样器一项在 d3d12_vX_sampler.c。架构无关的调用方经
 * d3d12_arch_get() 取表，不直接引用带架构后缀的名字。
 *
 * 文档：D12-PVK-LINK
 */

#include "d3d12_arch.h"

static const char *
d3d12_per_arch(arch_name)(void)
{
   return D3D12_ARCH_VERSION;
}

const struct d3d12_arch_funcs d3d12_per_arch(arch_funcs) = {
   .arch = PAN_ARCH,
   .name = d3d12_per_arch(arch_name),
   .pack_buffer = d3d12_per_arch(pack_buffer),
   .pack_null = d3d12_per_arch(pack_null),
   .pack_texel_buffer = d3d12_per_arch(pack_texel_buffer),
   .texel_buffer_format_supported = d3d12_per_arch(texel_buffer_format_supported),
   .pack_sampler = d3d12_per_arch(pack_sampler),
};
