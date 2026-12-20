/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 驱动交给 spirv_to_nir 的选项里与管线健壮性无关的部分。驱动
 * （panvk_get_spirv_options）与离线单测共用这一份，单测因此按驱动的取值解析。
 *
 * 解析失败时不停在断点上：带断言的构建里（NDEBUG 未定义，开发板上的驱动是
 * 这种构建），spirv_to_nir 的 _vtn_fail 在返回 NULL 之前先调用 os_break，
 * Windows 上是
 * __debugbreak，没有调试器时进程以 STATUS_BREAKPOINT（0x80000003）终止。
 * SPIR-V 是应用交来的数据，内容不合法时驱动应当让创建管线或着色器对象的调用
 * 返回错误（vk_pipeline_shader_stage_to_nir 返回 VK_ERROR_UNKNOWN），不终止
 * 应用的进程。nir_spirv.h 为这个用途提供 skip_os_break_in_debug_build。
 *
 * 开发板实测的输入：一致性测试的着色器缓存文件被并行的几个 deqp-vk 进程写坏
 * 之后，读回的 SPIR-V 从第 4080 或 8176 字节起是另一条缓存记录的内容，解析以
 * "SPIR-V id 1087651569 is out-of-bounds"（4076 字节处的指令）与
 * "SPIR-V id 1634684016 is out-of-bounds"（8172 字节处的指令）失败，进程随即
 * 终止。
 */
// 文档：VK-CMD-GFX

#ifndef PANVK_SPIRV_OPTIONS_H
#define PANVK_SPIRV_OPTIONS_H

#include "compiler/nir/nir.h"
#include "compiler/spirv/nir_spirv.h"

/* 返回的选项不含 ubo_addr_format 与 ssbo_addr_format：这两项随管线的健壮性
 * 状态变，由调用方填。 */
static inline struct spirv_to_nir_options
panvk_spirv_options_base(void)
{
   return (struct spirv_to_nir_options){
      .phys_ssbo_addr_format = nir_address_format_64bit_global,
      .shared_addr_format = nir_address_format_32bit_offset,
      .skip_os_break_in_debug_build = true,
   };
}

#endif /* PANVK_SPIRV_OPTIONS_H */
