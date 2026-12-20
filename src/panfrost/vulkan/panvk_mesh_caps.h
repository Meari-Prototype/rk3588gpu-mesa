/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-GTS-MESH

#ifndef PANVK_MESH_CAPS_H
#define PANVK_MESH_CAPS_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "vulkan/vulkan_core.h"

/* rk3588gpu-win：网格着色器模拟（VK_EXT_mesh_shader）的能力的开关与属性。
 *
 * 网格着色器编成两段：主段在计算着色器上执行，把每个工作组的输出写进 GPU 队列的
 * poly heap；光栅段是驱动生成的硬件顶点着色器，按顶点号从同一块内存取值并写
 * varying（槽布局见 panvk_mesh_layout.h）。有任务段时，任务主段同样编成计算着色器，
 * payload 放在 heap 的任务记录里（见 panvk_nir_lower_task.h）。
 *
 * 缺省报出：meshShader、taskShader、multiviewMeshShader 与 meshShaderQueries 随开关
 * 一起报出；片元着色率与网格合用（primitiveFragmentShadingRateMeshShader）不报，
 * 四个 prefers* 也报假。开关打开的条件是 v10、几何着色器模拟打开、RK_VK_MESH 不是
 * "0"（不设视为打开）：网格的两段复用几何链的计算派发与每队列 heap，只有 v10 有这
 * 两样。RK_VK_MESH=0 时与没有网格支持相同。
 *
 * 属性的取值是 Vulkan 对各属性的最低要求 [参考:
 * ext-src/vulkan-docs/chapters/limits.adoc:7192-7214]，也在本驱动实际能存的量之内：
 *   - 网格段：一个工作组最多 256 个顶点、256 个图元，每顶点 8 个 vec4 时按粒度 32
 *     正好是 32768 字节的输出内存。
 *   - 任务段：主段是普通计算作业，工作组最多 128 个调用（8 个子组），派生的组数与
 *     网格段同一上限（每维 65535、合计 2^22）；payload 放 heap，16384 字节是降低时
 *     的拒绝上限（PANVK_TASK_MAX_PAYLOAD_B）。
 *
 * 判定与取值都是纯计算，驱动只负责读环境变量与抄进运行时的属性表，离线单测按
 * 组合逐个核对。
 */

/* 开关的判定。arch 是设备架构，gs_enabled 是几何着色器模拟的开关结论，env_value
 * 是 RK_VK_MESH 的取值（未设时是 NULL）。三者同时成立才打开：只有 v10 有几何链的
 * 计算派发与 heap；取值只认 "0"（关闭），其余取值与未设一样打开。 */
static inline bool
panvk_mesh_shader_enabled(uint32_t arch, bool gs_enabled, const char *env_value)
{
   const bool off = env_value != NULL && strcmp(env_value, "0") == 0;

   return arch == 10 && gs_enabled && !off;
}

/* 按本驱动的取值填 VkPhysicalDeviceMeshShaderPropertiesEXT 的全部字段。
 *
 * max_framebuffer_layers 是设备的 maxFramebufferLayers，maxMeshOutputLayers 取它：
 * 每图元输出层号由光栅段写成 varying，能画到多少层与普通绘制的帧缓冲上限相同。
 * max_multiview_view_count 是设备的 maxMultiviewViewCount，maxMeshMultiviewViewCount
 * 取它：多视图的每次网格绘制逐视图重放（视图号从控制块读），一次能画的视图数与
 * 普通绘制相同。
 *
 * 任务段的属性取 Vulkan 的最低要求：任务主段是普通计算作业，派生的组数上限与网格
 * 段相同，payload 放 heap 因此不受共享内存限制，共享内存与网格段共用硬件的 32768
 * 字节。四个 prefers* 报假：两段都是普通计算作业，没有偏好。 */
static inline void
panvk_mesh_fill_properties(VkPhysicalDeviceMeshShaderPropertiesEXT *props,
                           uint32_t max_framebuffer_layers,
                           uint32_t max_multiview_view_count)
{
   *props = (VkPhysicalDeviceMeshShaderPropertiesEXT){
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_PROPERTIES_EXT,

      /* 任务段：一次绘制的组数上限 2^22，每维 65535，与网格段同一规则；组内最多
       * 128 个调用，正好是 Mali 的 8 个子组。payload 放 heap，上限与降低时的拒绝
       * 上限相同。共享内存是按计算作业分配的硬件 32768 字节；载荷不在共享内存里，
       * 两项合计与共享内存相同。 */
      .maxTaskWorkGroupTotalCount = 4194304,
      .maxTaskWorkGroupCount = {65535, 65535, 65535},
      .maxTaskWorkGroupInvocations = 128,
      .maxTaskWorkGroupSize = {128, 128, 128},
      .maxTaskPayloadSize = 16384,
      .maxTaskSharedMemorySize = 32768,
      .maxTaskPayloadAndSharedMemorySize = 32768,

      /* 网格段：一次绘制的组数上限 2^22，每维 65535；组内最多 128 个调用，正好是
       * Mali 的 8 个子组，主段是普通计算作业，这一项受 maxComputeWorkGroupInvocations
       * 限制。每维也报 128：一个组的调用总数不超过 128，单维不可能超过它。 */
      .maxMeshWorkGroupTotalCount = 4194304,
      .maxMeshWorkGroupCount = {65535, 65535, 65535},
      .maxMeshWorkGroupInvocations = 128,
      .maxMeshWorkGroupSize = {128, 128, 128},

      /* 共享内存：硬件 32768 字节（maxComputeSharedMemorySize），报 28672，留 4 KiB 给
       * 主段自己用的变量（输出数量的两个共享变量 8 字节）。载荷为零。 */
      .maxMeshSharedMemorySize = 28672,
      .maxMeshPayloadAndSharedMemorySize = 28672,

      /* 输出内存：一个工作组最多 256 个顶点 × 8 个 vec4，粒度 32 时正好 32768 字节，
       * 与应用按 spec 的算式算出的量相同。载荷为零，两项按最低要求分别报 32768 与
       * 48128。 */
      .maxMeshOutputMemorySize = 32768,
      .maxMeshPayloadAndOutputMemorySize = 48128,

      /* 32 个 vec4，与 maxVertexOutputComponents 相同。顶点与图元的上限与
       * panvk_mesh_layout.h 的 PANVK_MESH_MAX_OUTPUT_VERTICES、
       * PANVK_MESH_MAX_OUTPUT_PRIMITIVES 相同。 */
      .maxMeshOutputComponents = 128,
      .maxMeshOutputVertices = 256,
      .maxMeshOutputPrimitives = 256,
      .maxMeshOutputLayers = max_framebuffer_layers,
      .maxMeshMultiviewViewCount = max_multiview_view_count,

      /* 输出按 32 个一组分配：D3D 的网格输出也按 32 对齐，32 是规范允许的上限。 */
      .meshOutputPerVertexGranularity = 32,
      .meshOutputPerPrimitiveGranularity = 32,

      .maxPreferredTaskWorkGroupInvocations = 128,
      .maxPreferredMeshWorkGroupInvocations = 128,
      .prefersLocalInvocationVertexOutput = false,
      .prefersLocalInvocationPrimitiveOutput = false,
      .prefersCompactVertexOutput = false,
      .prefersCompactPrimitiveOutput = false,
   };
}

#endif /* PANVK_MESH_CAPS_H */
