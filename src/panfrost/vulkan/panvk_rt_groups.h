/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-ADV-RT、VK-CMD-RAYQ
 */

#ifndef PANVK_RT_GROUPS_H
#define PANVK_RT_GROUPS_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <vulkan/vulkan.h>

/* 光线追踪着色器组的表项与三个纯函数。
 *
 * 组类型到三个下标（一般、最近命中、任意命中、相交）的取法照 lavapipe
 * （mesa:src/gallium/frontends/lavapipe/lvp_ray_tracing_pipeline.c 第 18～63 行）。
 * lavapipe 把一般与最近命中放在同一个 recursive_index 里，本驱动分成两个字段：
 * 一般组只有一般着色器，命中组只有最近命中，两者不会同时出现，分开写是为了后面
 * 单体路径与循环调度路径按名字取，不必知道"这个字段此刻存的是哪一种"。
 *
 * 句柄是设备级计数器分配的 32 位号，从 1 起，0 留给零组（表项全 0 的记录）。写在
 * 32 字节句柄的前 4 字节、小端，其余 28 字节为 0，与 lavapipe 的
 * struct lvp_ray_tracing_group_handle 相同（lvp_private.h 第 498～500 行）；
 * 规范要求 shaderGroupHandleSize 恰为 32（VKS raytracing.adoc 第 790～812 行）。
 */

/* 规范要求的组句柄大小，也是 GetRayTracingShaderGroupHandlesKHR 每组的步长 */
#define PANVK_RT_GROUP_HANDLE_SIZE 32

struct panvk_rt_group {
   /* 设备级计数器分配的组号，写进 32 字节句柄的前 4 字节 */
   uint32_t handle;

   /* 组里各着色器的下标（VkRayTracingPipelineCreateInfoKHR::pStages 的下标），
    * VK_SHADER_UNUSED_KHR 表示这一项未用 */
   uint32_t general;
   uint32_t closest_hit;
   uint32_t any_hit;
   uint32_t intersection;
};

/* 按组类型取三个下标，写进 out。三个入参是 VkRayTracingShaderGroupCreateInfoKHR 的
 * generalShader、closestHitShader、anyHitShader、intersectionShader。
 *
 * 三角形组忽略相交着色器（规范规定它的 intersectionShader 必须是
 * VK_SHADER_UNUSED_KHR）；程序化组只有在相交着色器存在时才收任意命中，与 lavapipe
 * 第 32～59 行相同。类型不是三种之一时返回假，out 置成全部未用。
 */
static inline bool
panvk_rt_group_from_info(VkRayTracingShaderGroupTypeKHR type, uint32_t general,
                         uint32_t closest_hit, uint32_t any_hit,
                         uint32_t intersection, struct panvk_rt_group *out)
{
   *out = (struct panvk_rt_group){
      .handle = 0,
      .general = VK_SHADER_UNUSED_KHR,
      .closest_hit = VK_SHADER_UNUSED_KHR,
      .any_hit = VK_SHADER_UNUSED_KHR,
      .intersection = VK_SHADER_UNUSED_KHR,
   };

   switch (type) {
   case VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR:
      if (general != VK_SHADER_UNUSED_KHR)
         out->general = general;
      break;
   case VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR:
      if (closest_hit != VK_SHADER_UNUSED_KHR)
         out->closest_hit = closest_hit;
      if (any_hit != VK_SHADER_UNUSED_KHR)
         out->any_hit = any_hit;
      break;
   case VK_RAY_TRACING_SHADER_GROUP_TYPE_PROCEDURAL_HIT_GROUP_KHR:
      if (closest_hit != VK_SHADER_UNUSED_KHR)
         out->closest_hit = closest_hit;
      if (intersection != VK_SHADER_UNUSED_KHR) {
         out->intersection = intersection;
         if (any_hit != VK_SHADER_UNUSED_KHR)
            out->any_hit = any_hit;
      }
      break;
   default:
      return false;
   }

   return true;
}

/* 把一个组号写成 32 字节句柄：前 4 字节小端，其余为 0。逐字节写，不依赖主机的
 * 字节序。 */
static inline void
panvk_rt_write_handle(uint32_t handle,
                      uint8_t out[PANVK_RT_GROUP_HANDLE_SIZE])
{
   for (unsigned i = 0; i < 4; i++)
      out[i] = (uint8_t)(handle >> (8 * i));

   memset(out + 4, 0, PANVK_RT_GROUP_HANDLE_SIZE - 4);
}

/* 一个阶段下标加上基址；VK_SHADER_UNUSED_KHR 表示这项未用，不参与加法。 */
static inline uint32_t
panvk_rt_index_add_base(uint32_t index, uint32_t stage_base)
{
   return index == VK_SHADER_UNUSED_KHR ? VK_SHADER_UNUSED_KHR
                                        : index + stage_base;
}

/* 把库里一个组换算成最终管线的组表项：四个着色器下标各加 stage_base（该库的阶段
 * 在最终管线的阶段表里的起点），VK_SHADER_UNUSED_KHR 保持不变，句柄沿用（库里的
 * 组与链接它的管线用同一个句柄，规范规定从库取出的句柄在链接它的管线里逐位相同）。
 *
 * 照 lavapipe（mesa:src/gallium/frontends/lavapipe/lvp_ray_tracing_pipeline.c 第
 * 64～94 行）。与它不同的一处：lavapipe 把一般组与命中组放在同一个
 * recursive_index 里，本驱动的组表分成 general 与 closest_hit 两项（见文件头），
 * 因此换算四个下标而不是三个。 */
static inline void
panvk_rt_group_rebase(const struct panvk_rt_group *src, uint32_t stage_base,
                      struct panvk_rt_group *dst)
{
   dst->handle = src->handle;
   dst->general = panvk_rt_index_add_base(src->general, stage_base);
   dst->closest_hit = panvk_rt_index_add_base(src->closest_hit, stage_base);
   dst->any_hit = panvk_rt_index_add_base(src->any_hit, stage_base);
   dst->intersection = panvk_rt_index_add_base(src->intersection, stage_base);
}

#endif
