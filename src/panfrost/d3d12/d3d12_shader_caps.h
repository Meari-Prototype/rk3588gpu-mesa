/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 内部设备的着色器能力（模块文档 rk3588gpu-win/docs/d3d12/sm6/sm-caps/ 与
 * rk3588gpu-win/docs/d3d12/backend/device-mode/）：判定着色器模型、回答 1004 的着色器能力位与
 * 挑选翻译选项都读这一份。
 *
 * 取值由后端表的 shader_caps 一项交出（d3d12_device.h）：PanVK 一侧读内部逻辑
 * 设备的启用特性表与物理设备的属性（panvk_d3d12.h 的
 * panvk_d3d12_internal_shader_caps），启用的名单只写在
 * src/panfrost/vulkan/panvk_d3d12_device.c 一处。单测的假后端给出缺省值
 * （tests/d3d12_fake_backend.c）。
 *
 * 本头不引 Vulkan 头：字段名照 Vulkan 的特性与属性名写；子组阶段与子组操作取
 * d3d12_sm_rules.h 的位常量（取值与 Vulkan 的位相同；与 panvk_d3d12.h 的
 * PANVK_D3D12_* 逐位相等由 d3d12_device_panvk.c 的编译期断言核对，PANVK_D3D12_*
 * 与 Vulkan 的位相等由 panvk_d3d12_device.c 的编译期断言核对）；denorm_behavior_independence 取 VkShaderFloatControlsIndependence 的
 * 数值原值（0 只 32 位、1 全部、2 互不影响）。
 *
 * 建设备时这一份换成判定函数的输入（d3d12_shader_caps_sm_inputs）、判一次，结果
 * 与这一份一起存进设备对象（d3d12_device 的 shader_model、shader_model_capped_by
 * 与 shader_caps 三项）。
 *
 * 文档：D12-SM6-CAPS
 */

#ifndef D3D12_SHADER_CAPS_H
#define D3D12_SHADER_CAPS_H

#include <stdbool.h>
#include <stdint.h>

#include "d3d12_sm_rules.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 内部逻辑设备启用的着色器特性与相关属性。前十七项是着色器特性的启用值（名字同
 * 启用名单：shaderInt64、shaderInt16、shaderFloat16、shaderInt8、
 * storageBuffer16BitAccess、uniformAndStorageBuffer16BitAccess、
 * storageBuffer8BitAccess、uniformAndStorageBuffer8BitAccess、
 * shaderBufferInt64Atomics、shaderSharedInt64Atomics、scalarBlockLayout、
 * uniformBufferStandardLayout、shaderSubgroupExtendedTypes、subgroupSizeControl、
 * computeFullSubgroups、shaderIntegerDotProduct、shaderDemoteToHelperInvocation）。
 *
 * 其后的计算导数、图像 64 位原子、最大重汇合、四元组控制、可写多重采样存储图像、
 * 着色器绘制参数、maintenance8、maintenance9 与重心坐标（fragment_shader_barycentric）
 * 同样取启用值（图像 64 位原子在第 9
 * 代起由 PanVK 报告，随 VK_EXT_shader_image_atomic_int64 启用；1004 的
 * AtomicInt64OnTypedResource 在它为真且最高档不低于 6.6 时报真，描述符仍按
 * R32G32_UINT 写，见 d3d12_caps.c 的 caps_shader）。启用值为假时，翻译出的类型化
 * 资源 64 位原子在能力检查处被拒绝。重心坐标一项随
 * VK_KHR_fragment_shader_barycentric 启用，翻译入口按它打开
 * DXIL_SPV_OPTION_BARYCENTRIC_KHR。long_vector 取启用的
 * longVector（内部逻辑设备随 VK_EXT_shader_long_vector 启用）；
 * max_vector_components 在它启用时取物理设备的 maxVectorComponents（PanVK 报
 * 1024），未启用时为 4（SPIR-V 不打开长向量时向量最多 4 个分量）。
 * 两项采样数掩码取物理设备的
 * 属性，保留 VkSampleCountFlags 的数值原值：可写的
 * 多重采样存储图像只在存储图像与彩色图像的采样数覆盖相同时成立。
 *
 * 末七项取物理设备的属性：两项子组大小、必需子组大小是否含计算阶段
 * （requiredSubgroupSizeStages）、子组阶段与子组操作的位、
 * denormBehaviorIndependence 与两项 FP32 的反规格化属性。
 *
 * 各项都按"启用了才是真"取：Vulkan 里没启用的特性不得按用法使用，即使硬件支持。 */
struct d3d12_shader_caps {
   bool shader_int64;
   bool shader_int16;
   bool shader_float16;
   bool shader_int8;
   bool storage_buffer_16bit_access;
   bool uniform_and_storage_buffer_16bit_access;
   bool storage_buffer_8bit_access;
   bool uniform_and_storage_buffer_8bit_access;
   bool shader_buffer_int64_atomics;
   bool shader_shared_int64_atomics;
   bool scalar_block_layout;
   bool uniform_buffer_standard_layout;
   bool shader_subgroup_extended_types;
   bool subgroup_size_control;
   bool compute_full_subgroups;
   bool shader_integer_dot_product;
   bool shader_demote_to_helper_invocation;
   bool compute_derivative_group_linear;
   bool compute_derivative_group_quads;
   bool shader_image_int64_atomics;
   bool shader_maximal_reconvergence;
   bool shader_quad_control;
   bool shader_storage_image_multisample;
   bool shader_draw_parameters;
   bool maintenance8;
   bool maintenance9;
   bool fragment_shader_barycentric;
   bool long_vector;
   uint32_t max_vector_components;
   uint32_t storage_image_sample_counts;
   uint32_t sampled_image_color_sample_counts;
   uint32_t min_subgroup_size;
   uint32_t max_subgroup_size;
   bool required_subgroup_size_in_compute;
   uint32_t subgroup_supported_stages;
   uint32_t subgroup_supported_operations;
   uint32_t denorm_behavior_independence;
   bool shader_denorm_preserve_float32;
   bool shader_denorm_flush_to_zero_float32;
};

/* 能力结构换成着色器模型判定的输入：逐字段对应，名字不同的三项是
 * storage_buffer_16bit_access（判定的 storage_buffer_16bit）、
 * shader_buffer_int64_atomics（buffer_int64_atomics）、
 * required_subgroup_size_in_compute（required_subgroup_size_compute）；6.9 的四项
 * 按同名字段填（shader_int64、maintenance9、long_vector、max_vector_components）。
 * 建设备时调一次；单测也用它核对假后端的缺省值与按架构号的表值相同。纯函数：只读
 * caps，不写日志。 */
static inline void
d3d12_shader_caps_sm_inputs(const struct d3d12_shader_caps *caps,
                            struct d3d12_sm_inputs *out)
{
   *out = (struct d3d12_sm_inputs){
      .min_subgroup_size = caps->min_subgroup_size,
      .max_subgroup_size = caps->max_subgroup_size,
      .subgroup_ops = caps->subgroup_supported_operations,
      .subgroup_stages = caps->subgroup_supported_stages,
      .scalar_block_layout = caps->scalar_block_layout,
      .uniform_buffer_standard_layout = caps->uniform_buffer_standard_layout,
      .shader_int16 = caps->shader_int16,
      .shader_float16 = caps->shader_float16,
      .shader_int8 = caps->shader_int8,
      .storage_buffer_16bit = caps->storage_buffer_16bit_access,
      .denorm_preserve_f32 = caps->shader_denorm_preserve_float32,
      .denorm_ftz_f32 = caps->shader_denorm_flush_to_zero_float32,
      .compute_derivative_linear = caps->compute_derivative_group_linear,
      .buffer_int64_atomics = caps->shader_buffer_int64_atomics,
      .shared_int64_atomics = caps->shader_shared_int64_atomics,
      .image_int64_atomics = caps->shader_image_int64_atomics,
      .required_subgroup_size_compute =
         caps->required_subgroup_size_in_compute,
      .maximal_reconvergence = caps->shader_maximal_reconvergence,
      .quad_control = caps->shader_quad_control,
      .compute_derivative_quads = caps->compute_derivative_group_quads,
      .storage_image_multisample = caps->shader_storage_image_multisample,
      .shader_draw_parameters = caps->shader_draw_parameters,
      .integer_dot_product = caps->shader_integer_dot_product,
      .shader_int64 = caps->shader_int64,
      .maintenance9 = caps->maintenance9,
      .long_vector = caps->long_vector,
      .max_vector_components = caps->max_vector_components,
   };
}

#ifdef __cplusplus
}
#endif

#endif /* D3D12_SHADER_CAPS_H */
