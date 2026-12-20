/*
 * Copyright (C) 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：CMP-AI-PERF

#ifndef PANVK_OFFLINE_H
#define PANVK_OFFLINE_H

#ifndef PAN_ARCH
#error "panvk_offline.h is a per-gen header"
#endif

#include "panvk_device.h"
#include "panvk_instance.h"
#include "panvk_physical_device.h"

#include "kmod/pan_kmod.h"
#include "vk_pipeline.h"
#include "vk_shader.h"

/*
 * 离线设备：没有 GPU、没有内核驱动时，给 PanVK 的着色器编译路径用的一组设备对象。
 * 电脑上的工具与单测用它调驱动自己的函数（预处理、描述符降低、编译），不另写一份
 * 降低步骤。
 *
 * 只有着色器编译读得到的部分是有效的：GPU 参数（gpu_id、gpu_variant、
 * shader_present）、物理设备支持的特性与属性（由驱动的同一对函数填）、逻辑设备
 * 已启用的特性（清零，由调用者按应用的做法打开）。没有设备内存、队列与内核设备，
 * 不能上传着色器，也不能建管线。
 */
struct panvk_offline {
   struct panvk_instance instance;
   struct pan_kmod_dev kmod_dev;
   struct panvk_physical_device pdev;
   struct panvk_device dev;
};

/* 开发板的取值（开发板实测）：Mali-G610，着色器核 0、2、16、18 */
#define PANVK_OFFLINE_BOARD_GPU_ID         0xa8670005u
#define PANVK_OFFLINE_BOARD_GPU_VARIANT    0u
#define PANVK_OFFLINE_BOARD_SHADER_PRESENT 0x50005ull

/*
 * 填好离线设备。gpu_id 的架构与 PAN_ARCH 不符、或型号表里查不到时返回 false，
 * 原因写进 err。调用之前要先 glsl_type_singleton_init_or_ref()。
 */
bool panvk_per_arch(offline_init)(struct panvk_offline *o, uint32_t gpu_id,
                                  uint32_t gpu_variant,
                                  uint64_t shader_present, char *err,
                                  size_t err_size);

/*
 * 把一个阶段的 SPIR-V 变成驱动的编译函数收到的那份 NIR，步骤与运行时建管线时
 * 相同（vk_pipeline.c 的 vk_pipeline_precompile_shader 与
 * vk_pipeline_compile_compute_stage）：
 *   1. 按管线与阶段的 pNext 填健壮性状态；
 *   2. vk_pipeline_shader_stage_to_nir（折入 specialization 常量、定子组大小）；
 *   3. 驱动的预处理（vk_device_shader_ops::preprocess_nir）；
 *   4. NIR 序列化后再读回：运行时把预处理过的 NIR 存进管线缓存对象，编译时取出
 *      的是读回的一份，SSA 编号因此重排过。
 * 每一步都调运行时或驱动的函数。after_spirv 不为 NULL 时在第 2 步之后调用，
 * 供调用者读刚转出来的 NIR（例如取描述符绑定）。
 * 返回的 NIR 归调用者（ralloc_free）。
 */
VkResult panvk_per_arch(offline_stage_to_nir)(
   struct panvk_offline *o, const VkPipelineShaderStageCreateInfo *stage_info,
   const void *pipeline_pNext, struct vk_pipeline_robustness_state *rs,
   void (*after_spirv)(const nir_shader *nir, void *data), void *data,
   nir_shader **nir_out);

#endif
