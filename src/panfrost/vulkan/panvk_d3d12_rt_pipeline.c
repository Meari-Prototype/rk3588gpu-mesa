/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-ADV-RT
 *
 * 后端表"光追管线"一节的 PanVK 一侧（声明、调用规则与中立结构在 panvk_d3d12.h，
 * 后端表的一节在 d3d12_rt_backend.h，单测的假后端在 d3d12/tests/d3d12_fake_backend.c）。
 * D3D12 前端按状态对象的子对象求出阶段、命中组与库，把每个导出经翻译库单独译成一段
 * SPIR-V 交下来；本文件建一条 PanVK 的光追管线（集合建为管线库），再取组句柄与组
 * 栈大小、销毁，并在命令缓冲上录四项光追命令：绑光追管线、设栈大小、TraceRays 与
 * 间接光追派发（vkCmdTraceRaysIndirect2KHR，pfnExecuteIndirect 的光追一支）。
 * 四项都只经设备分发表调 Vulkan 的对应入口，绑定点是
 * VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR；四套集合与推常量由"绑定"一节的
 * panvk_d3d12_bind.c 按六个光追阶段之或交进来。
 *
 * 建立的次序照 vkd3d-proton（ext-src/vkd3d-proton/libs/vkd3d/raytracing_pipeline.c
 * 第 2691～2810 行）：建管线布局（四套描述符集布局加一条推常量范围）→ 每段 SPIR-V
 * 转成 NIR → 填阶段与组（组的四个下标就是阶段数组的下标）→ 经设备分发表调
 * CreateRayTracingPipelinesKHR → 收回布局 → NIR 释放。布局在建立时由 PanVK 的管线
 * 对象自己持一份引用（panvk_vX_rt_pipeline.c 的 panvk_rt_pipeline_create 调
 * vk_pipeline_layout_ref，销毁管线时放回），因此建完即可收回，调用方看不到它。推常量
 * 范围的阶段是六个光追阶段之或：D3D12 的根参数对六个阶段都可见。
 *
 * 三处与 vkd3d-proton 不同：
 *
 * - 阶段不经 VkShaderModule：NIR 直接经 VkPipelineShaderStageNirCreateInfoMESA 交给
 *   PanVK。PanVK 的光追管线取阶段 NIR 时认得这一项（vk_pipeline.c 的
 *   get_builtin_nir 与 panvk_vX_shader.c 的 panvk_per_arch(rt_stage_to_nir)），并在
 *   取到之后自己调 preprocess_nir，因此这里用不预处理的
 *   panvk_d3d12_shader_spirv_to_nir_raw，同一段 NIR 不处理两次。
 * - 不分管线变体：本驱动所有根签名都落到同一套四套集合加推常量，资源到绑定的映射在
 *   翻译时按各导出关联的根签名定，一条管线即可容纳关联了不同全局根签名的导出。
 *   vkd3d-proton 分变体是因为它的 Vulkan 管线布局随根签名变化。
 * - 栈大小不在建立时算：缺省值与逐导出的栈大小由前端取（逐组的栈大小经本节），派发
 *   时由命令一节设一次。管线一律带
 *   VK_DYNAMIC_STATE_RAY_TRACING_PIPELINE_STACK_SIZE_KHR，栈大小因此不编进管线。
 *
 * 标识就是组句柄：D3D12 的着色器标识 32 字节，与 PanVK 的
 * PANVK_RT_GROUP_HANDLE_SIZE 相同（下面有编译期断言），由
 * GetRayTracingShaderGroupHandlesKHR 逐组取出（vkd3d-proton 第 1611～1730 行同样
 * 逐组取，组句柄在组建立时分配，库管线也能取）。对库取句柄要求设备启用
 * pipelineLibraryGroupHandles，内部逻辑设备随管线库一起启用它
 * （panvk_d3d12_device.c 的 library_group_handles_ext）。
 *
 * 本文件只被 D3D12 驱动调用，同时登记在 libpanvk 的源文件表里供内部接口单测链接。
 * Vulkan 驱动那一档没有调用方，行为不因本文件改变。
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "util/log.h"
#include "util/macros.h"
#include "util/ralloc.h"
#include "util/u_atomic.h"

#include "vk_alloc.h"
#include "vk_device.h"
#include "vk_internal_exts.h"
#include "vk_physical_device.h"
#include "vk_pipeline.h"

#include "panvk_d3d12.h"

#include "panvk_device.h"

#include "panvk_rt_groups.h"

#ifdef PAN_WDDM

/* 组句柄的字节数与 PanVK 的组句柄大小相等，也与 D3D12 的着色器标识相等：三者是同一
 * 批 32 字节。 */
static_assert(PANVK_D3D12_RT_GROUP_HANDLE_BYTES == PANVK_RT_GROUP_HANDLE_SIZE,
              "the D3D12 shader identifier is the PanVK shader group handle");

/* 每组是一个只写第一次的原因，之后只计数：建立、取句柄、取栈大小与命令三项可能从
 * 多个线程调到，计数走原子加（写法照 panvk_d3d12_rt.c）。 */
enum panvk_d3d12_rt_pipeline_log_reason {
   PANVK_D3D12_RT_PIPELINE_LOG_NO_EXT = 0,
   PANVK_D3D12_RT_PIPELINE_LOG_CREATE_PARAMS,
   PANVK_D3D12_RT_PIPELINE_LOG_CREATE_ARGS,
   PANVK_D3D12_RT_PIPELINE_LOG_STAGE,
   PANVK_D3D12_RT_PIPELINE_LOG_GROUP,
   PANVK_D3D12_RT_PIPELINE_LOG_SET_LAYOUT,
   PANVK_D3D12_RT_PIPELINE_LOG_HANDLE_SIZE_PROP,
   PANVK_D3D12_RT_PIPELINE_LOG_STAGE_NIR,
   PANVK_D3D12_RT_PIPELINE_LOG_ALLOC,
   PANVK_D3D12_RT_PIPELINE_LOG_LAYOUT,
   PANVK_D3D12_RT_PIPELINE_LOG_DISPATCH,
   PANVK_D3D12_RT_PIPELINE_LOG_CREATE_FAIL,
   PANVK_D3D12_RT_PIPELINE_LOG_HANDLE_PARAMS,
   PANVK_D3D12_RT_PIPELINE_LOG_HANDLE_DATA_SIZE,
   PANVK_D3D12_RT_PIPELINE_LOG_HANDLE_FAIL,
   PANVK_D3D12_RT_PIPELINE_LOG_STACK_PARAMS,
   PANVK_D3D12_RT_PIPELINE_LOG_BIND_ARGS,
   PANVK_D3D12_RT_PIPELINE_LOG_STACK_SET_ARGS,
   PANVK_D3D12_RT_PIPELINE_LOG_STACK_SET_DISPATCH,
   PANVK_D3D12_RT_PIPELINE_LOG_TRACE_ARGS,
   PANVK_D3D12_RT_PIPELINE_LOG_TRACE_DISPATCH,
   PANVK_D3D12_RT_PIPELINE_LOG_EMPTY_PIPELINE,
   PANVK_D3D12_RT_PIPELINE_LOG_CREATE_FLAGS,
   PANVK_D3D12_RT_PIPELINE_LOG_INDIRECT_ARGS,
   PANVK_D3D12_RT_PIPELINE_LOG_INDIRECT_ADDRESS,
   PANVK_D3D12_RT_PIPELINE_LOG_INDIRECT_FEATURE,
   PANVK_D3D12_RT_PIPELINE_LOG_INDIRECT_DISPATCH,
   PANVK_D3D12_RT_PIPELINE_LOG_COUNT,
};

static uint32_t panvk_d3d12_rt_pipeline_log_counts
   [PANVK_D3D12_RT_PIPELINE_LOG_COUNT];

static uint32_t
panvk_d3d12_rt_pipeline_log_once(enum panvk_d3d12_rt_pipeline_log_reason reason)
{
   return p_atomic_inc_return(&panvk_d3d12_rt_pipeline_log_counts[reason]) == 1;
}

/* 内部逻辑设备是否启用了光追管线与管线库两个扩展：四个入口都经设备分发表调 PanVK 的
 * 对应入口，扩展没有启用时那些成员是空（panvk_d3d12.h 的光追管线一节写明）。物理
 * 设备没有报告（开关 RK_VK_RT 关、或架构低于 10）时建设备的入口不启用它们。 */
static bool
panvk_d3d12_rt_pipeline_ext_enabled(
   struct panvk_device *device, enum panvk_d3d12_rt_pipeline_log_reason reason)
{
   if (device->vk.enabled_extensions.KHR_ray_tracing_pipeline &&
       device->vk.enabled_extensions.KHR_pipeline_library)
      return true;

   if (panvk_d3d12_rt_pipeline_log_once(reason))
      mesa_loge("panvk_d3d12: the ray tracing pipeline entry is not available: "
                "the internal logical device %p has "
                "VK_KHR_ray_tracing_pipeline %s and VK_KHR_pipeline_library %s "
                "(the physical device does not report them, or the test switch "
                "RK_VK_RT is off)",
                (void *)device,
                device->vk.enabled_extensions.KHR_ray_tracing_pipeline
                   ? "enabled"
                   : "not enabled",
                device->vk.enabled_extensions.KHR_pipeline_library
                   ? "enabled"
                   : "not enabled");
   return false;
}

/* 阶段位是不是六个光追阶段之一。 */
static bool
panvk_d3d12_rt_stage_ok(unsigned stage)
{
   switch (stage) {
   case VK_SHADER_STAGE_RAYGEN_BIT_KHR:
   case VK_SHADER_STAGE_ANY_HIT_BIT_KHR:
   case VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR:
   case VK_SHADER_STAGE_MISS_BIT_KHR:
   case VK_SHADER_STAGE_INTERSECTION_BIT_KHR:
   case VK_SHADER_STAGE_CALLABLE_BIT_KHR:
      return true;
   default:
      return false;
   }
}

/* 组里的一个下标是否可用：没有该阶段时写 PANVK_D3D12_RT_SHADER_UNUSED，否则小于阶段
 * 个数。 */
static bool
panvk_d3d12_rt_group_index_ok(uint32_t index, uint32_t stage_count)
{
   return index == PANVK_D3D12_RT_SHADER_UNUSED || index < stage_count;
}

VkResult
panvk_d3d12_internal_rt_pipeline_create(
   struct panvk_device *device,
   const struct panvk_d3d12_rt_pipeline_desc *desc, VkPipeline *out_pipeline)
{
   VkPipelineShaderStageCreateInfo *stage_infos = NULL;
   VkPipelineShaderStageNirCreateInfoMESA *nir_infos = NULL;
   struct nir_shader **nirs = NULL;
   VkRayTracingShaderGroupCreateInfoKHR *groups = NULL;
   VkPipelineLayout layout = VK_NULL_HANDLE;
   VkPipeline pipeline = VK_NULL_HANDLE;
   VkResult result = VK_ERROR_INITIALIZATION_FAILED;

   if (out_pipeline != NULL)
      *out_pipeline = VK_NULL_HANDLE;

   if (device == NULL || desc == NULL || out_pipeline == NULL) {
      if (panvk_d3d12_rt_pipeline_log_once(
             PANVK_D3D12_RT_PIPELINE_LOG_CREATE_PARAMS))
         mesa_loge("panvk_d3d12: the ray tracing pipeline create is not "
                   "answered: device is %s, desc is %s, out_pipeline is %s "
                   "(all three are required)",
                   device == NULL ? "NULL" : "valid",
                   desc == NULL ? "NULL" : "valid",
                   out_pipeline == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (!panvk_d3d12_rt_pipeline_ext_enabled(
          device, PANVK_D3D12_RT_PIPELINE_LOG_NO_EXT))
      return VK_ERROR_INITIALIZATION_FAILED;

   /* 阶段数可以为 0：库里可以只有组，最终管线也可以只链接库。组数同样可以为 0，两种
    * 情形分开判：链接了库（library_count 大于 0）时仍然建——Vulkan 允许只带
    * VkPipelineLibraryCreateInfoKHR 建管线（vkd3d-proton 的 raytracing_pipeline.c 第
    * 2613～2620 行把阶段数与组数都清 0、只链接一条库）；没有链接任何库时是空管线（既
    * 无自己的组也无库），拒绝。 */
   if ((desc->stage_count > 0 && desc->stages == NULL) ||
       (desc->group_count > 0 && desc->groups == NULL) ||
       (desc->library_count > 0 && desc->libraries == NULL)) {
      if (panvk_d3d12_rt_pipeline_log_once(
             PANVK_D3D12_RT_PIPELINE_LOG_CREATE_ARGS))
         mesa_loge("panvk_d3d12: the ray tracing pipeline create is refused: "
                   "stage count %u with stages %s, group count %u with groups "
                   "%s, library count %u with libraries %s, is_library %s",
                   desc->stage_count,
                   desc->stages == NULL ? "NULL" : "given", desc->group_count,
                   desc->groups == NULL ? "NULL" : "given", desc->library_count,
                   desc->libraries == NULL ? "NULL" : "given",
                   desc->is_library ? "true" : "false");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (!desc->is_library && desc->group_count == 0 && desc->library_count == 0) {
      if (panvk_d3d12_rt_pipeline_log_once(
             PANVK_D3D12_RT_PIPELINE_LOG_EMPTY_PIPELINE))
         mesa_loge("panvk_d3d12: the ray tracing pipeline create is refused: "
                   "group count 0 and library count 0 on a final pipeline; "
                   "group count 0 is built when libraries are linked (library "
                   "count above 0), and is refused only when nothing is linked "
                   "(an empty pipeline)");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   for (uint32_t i = 0; i < desc->stage_count; i++) {
      const struct panvk_d3d12_rt_stage *stage = &desc->stages[i];

      if (!panvk_d3d12_rt_stage_ok(stage->stage) || stage->spirv == NULL ||
          stage->spirv_size == 0 || stage->entry_point == NULL) {
         if (panvk_d3d12_rt_pipeline_log_once(
                PANVK_D3D12_RT_PIPELINE_LOG_STAGE))
            mesa_loge("panvk_d3d12: the ray tracing pipeline create is "
                      "refused: stage %u has stage bit 0x%x, spirv %s (size "
                      "%zu), entry point %s; the stage bit must be one of the "
                      "six ray tracing stages (0x%x) and the stream, its size "
                      "and the entry point are required",
                      i, stage->stage, stage->spirv == NULL ? "NULL" : "given",
                      stage->spirv_size,
                      stage->entry_point == NULL ? "NULL" : stage->entry_point,
                      (unsigned)PANVK_D3D12_RT_STAGE_FLAGS);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
   }

   for (uint32_t i = 0; i < desc->group_count; i++) {
      const struct panvk_d3d12_rt_group *group = &desc->groups[i];

      if (group->type >
          (unsigned)VK_RAY_TRACING_SHADER_GROUP_TYPE_PROCEDURAL_HIT_GROUP_KHR) {
         if (panvk_d3d12_rt_pipeline_log_once(
                PANVK_D3D12_RT_PIPELINE_LOG_GROUP))
            mesa_loge("panvk_d3d12: the ray tracing pipeline create is "
                      "refused: group %u has type %u; expected GENERAL(%d), "
                      "TRIANGLES_HIT_GROUP(%d) or PROCEDURAL_HIT_GROUP(%d)",
                      i, group->type,
                      (int)VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR,
                      (int)VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR,
                      (int)VK_RAY_TRACING_SHADER_GROUP_TYPE_PROCEDURAL_HIT_GROUP_KHR);
         return VK_ERROR_INITIALIZATION_FAILED;
      }

      if (!panvk_d3d12_rt_group_index_ok(group->general, desc->stage_count) ||
          !panvk_d3d12_rt_group_index_ok(group->closest_hit, desc->stage_count) ||
          !panvk_d3d12_rt_group_index_ok(group->any_hit, desc->stage_count) ||
          !panvk_d3d12_rt_group_index_ok(group->intersection,
                                         desc->stage_count)) {
         if (panvk_d3d12_rt_pipeline_log_once(
                PANVK_D3D12_RT_PIPELINE_LOG_GROUP))
            mesa_loge("panvk_d3d12: the ray tracing pipeline create is "
                      "refused: group %u (type %u) has stage indices general "
                      "%u, closest hit %u, any hit %u, intersection %u; each "
                      "must be below the stage count %u or 0x%x",
                      i, group->type, group->general, group->closest_hit,
                      group->any_hit, group->intersection, desc->stage_count,
                      PANVK_D3D12_RT_SHADER_UNUSED);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
   }

   for (unsigned i = 0; i < PANVK_D3D12_BINDING_LAYOUT_COUNT; i++) {
      if (desc->set_layouts[i] == VK_NULL_HANDLE) {
         if (panvk_d3d12_rt_pipeline_log_once(
                PANVK_D3D12_RT_PIPELINE_LOG_SET_LAYOUT))
            mesa_loge("panvk_d3d12: the ray tracing pipeline create is "
                      "refused: descriptor set layout %u of %u is "
                      "VK_NULL_HANDLE; all four layouts are required (set 0 to "
                      "2 are the heaps, set 3 is the static sampler set of the "
                      "state object)",
                      i, (unsigned)PANVK_D3D12_BINDING_LAYOUT_COUNT);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
   }

   /* D3D12 管线配置的两个跳过图元标志与不透明度微图一项换成 Vulkan 的三位置，本函数
    * 只收这三位：其余位没有含义，收下会让管线按猜出来的语义少做遍历。不透明度微图
    * 那一位只透传：软件遍历常开微贴图分类，不按它编出两份。 */
   if ((desc->create_flags & ~PANVK_D3D12_RT_PIPELINE_CREATE_BITS) != 0) {
      if (panvk_d3d12_rt_pipeline_log_once(
             PANVK_D3D12_RT_PIPELINE_LOG_CREATE_FLAGS))
         mesa_loge("panvk_d3d12: the ray tracing pipeline create is refused: "
                   "create_flags 0x%x has bits outside 0x%x "
                   "(SKIP_TRIANGLES 0x%x, SKIP_AABBS 0x%x and "
                   "OPACITY_MICROMAP 0x%x)",
                   desc->create_flags,
                   (unsigned)PANVK_D3D12_RT_PIPELINE_CREATE_BITS,
                   (unsigned)PANVK_D3D12_RT_PIPELINE_CREATE_SKIP_TRIANGLES,
                   (unsigned)PANVK_D3D12_RT_PIPELINE_CREATE_SKIP_AABBS,
                   (unsigned)PANVK_D3D12_RT_PIPELINE_CREATE_OPACITY_MICROMAP);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 三张表一次分配：阶段（含各自的 NIR 包装）、NIR 指针与组。个数为 0 的不分配。 */
   const uint32_t stage_count = desc->stage_count;
   const uint32_t group_count = desc->group_count;
   const size_t stage_bytes =
      stage_count * (sizeof(*stage_infos) + sizeof(*nir_infos) + sizeof(*nirs));
   const size_t alloc_size =
      stage_bytes + group_count * sizeof(*groups);
   void *block = NULL;

   if (alloc_size > 0) {
      block = vk_alloc(&device->vk.alloc, alloc_size, 8,
                       VK_SYSTEM_ALLOCATION_SCOPE_COMMAND);
      if (block == NULL) {
         if (panvk_d3d12_rt_pipeline_log_once(
                PANVK_D3D12_RT_PIPELINE_LOG_ALLOC))
            mesa_loge("panvk_d3d12: the ray tracing pipeline create is "
                      "refused: %zu byte(s) for %u stage(s) and %u group(s) "
                      "could not be allocated",
                      alloc_size, stage_count, group_count);
         return VK_ERROR_OUT_OF_HOST_MEMORY;
      }

      stage_infos = (VkPipelineShaderStageCreateInfo *)block;
      nir_infos = (VkPipelineShaderStageNirCreateInfoMESA *)((char *)block +
                                                             stage_count *
                                                                sizeof(*stage_infos));
      nirs = (struct nir_shader **)((char *)block + stage_count *
                                                       (sizeof(*stage_infos) +
                                                        sizeof(*nir_infos)));
      groups = (VkRayTracingShaderGroupCreateInfoKHR *)((char *)block +
                                                        stage_bytes);
      memset(block, 0, alloc_size);
   }

   /* 每段 SPIR-V 转成 NIR，再包进 VkPipelineShaderStageNirCreateInfoMESA：入口名用
    * 码流里的那个（PanVK 取 NIR 时按它与 NIR 的入口函数名核对），模块句柄为空。 */
   for (uint32_t i = 0; i < stage_count; i++) {
      const struct panvk_d3d12_rt_stage *stage = &desc->stages[i];

      result = panvk_d3d12_shader_spirv_to_nir_raw(
         device, (VkShaderStageFlagBits)stage->stage, stage->spirv,
         stage->spirv_size, stage->entry_point, NULL, &nirs[i]);
      if (result != VK_SUCCESS) {
         if (panvk_d3d12_rt_pipeline_log_once(
                PANVK_D3D12_RT_PIPELINE_LOG_STAGE_NIR))
            mesa_loge("panvk_d3d12: the ray tracing pipeline create failed: "
                      "stage %u (stage bit 0x%x, entry point %s) did not "
                      "convert to NIR (VkResult %d)",
                      i, stage->stage, stage->entry_point, (int)result);
         goto out;
      }

      nir_infos[i] = (VkPipelineShaderStageNirCreateInfoMESA){
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_NIR_CREATE_INFO_MESA,
         .pNext = NULL,
         .nir = nirs[i],
      };
      stage_infos[i] = (VkPipelineShaderStageCreateInfo){
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .pNext = &nir_infos[i],
         .stage = (VkShaderStageFlagBits)stage->stage,
         .pName = stage->entry_point,
         .pSpecializationInfo = NULL,
      };
   }

   for (uint32_t i = 0; i < group_count; i++) {
      const struct panvk_d3d12_rt_group *group = &desc->groups[i];

      groups[i] = (VkRayTracingShaderGroupCreateInfoKHR){
         .sType = VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR,
         .type = (VkRayTracingShaderGroupTypeKHR)group->type,
         .generalShader = group->general,
         .closestHitShader = group->closest_hit,
         .anyHitShader = group->any_hit,
         .intersectionShader = group->intersection,
      };
   }

   /* 管线布局：四套布局加一条推常量范围（字节数为 0 时没有这条范围）。 */
   const VkPushConstantRange push_range = {
      .stageFlags = PANVK_D3D12_RT_STAGE_FLAGS,
      .offset = 0,
      .size = desc->push_constant_size,
   };
   const VkPipelineLayoutCreateInfo layout_info = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = PANVK_D3D12_BINDING_LAYOUT_COUNT,
      .pSetLayouts = desc->set_layouts,
      .pushConstantRangeCount = desc->push_constant_size > 0 ? 1u : 0u,
      .pPushConstantRanges = desc->push_constant_size > 0 ? &push_range : NULL,
   };

   if (device->vk.dispatch_table.CreatePipelineLayout == NULL) {
      if (panvk_d3d12_rt_pipeline_log_once(
             PANVK_D3D12_RT_PIPELINE_LOG_DISPATCH))
         mesa_loge("panvk_d3d12: the ray tracing pipeline create is refused: "
                   "CreatePipelineLayout on device %p is NULL",
                   (void *)device);
      result = VK_ERROR_INITIALIZATION_FAILED;
      goto out;
   }

   result = device->vk.dispatch_table.CreatePipelineLayout(
      panvk_device_to_handle(device), &layout_info, NULL, &layout);
   if (result != VK_SUCCESS) {
      if (panvk_d3d12_rt_pipeline_log_once(
             PANVK_D3D12_RT_PIPELINE_LOG_LAYOUT))
         mesa_loge("panvk_d3d12: the ray tracing pipeline create failed: the "
                   "pipeline layout for descriptor set layouts 0 to %u and %u "
                   "push constant byte(s) is not created (VkResult %d)",
                   (unsigned)PANVK_D3D12_BINDING_LAYOUT_COUNT - 1,
                   desc->push_constant_size, (int)result);
      layout = VK_NULL_HANDLE;
      goto out;
   }

   /* 创建信息的 pNext 链：库、库接口（两个上限有一个非 0 时）、越界口径。动态状态
    * 让管线带动态栈大小，栈大小在派发之前由命令一节设一次。 */
   VkPipelineLibraryCreateInfoKHR library_info = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR,
      .pNext = NULL,
      .libraryCount = desc->library_count,
      .pLibraries = desc->libraries,
   };
   VkRayTracingPipelineInterfaceCreateInfoKHR interface_info = {
      .sType = VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_INTERFACE_CREATE_INFO_KHR,
      .pNext = NULL,
      .maxPipelineRayPayloadSize = desc->max_payload_size,
      .maxPipelineRayHitAttributeSize = desc->max_hit_attribute_size,
   };
   const struct vk_pipeline_robustness_state *robustness =
      panvk_d3d12_shader_robustness();
   VkPipelineRobustnessCreateInfoEXT robustness_info = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO_EXT,
      .pNext = NULL,
      .storageBuffers = robustness->storage_buffers,
      .uniformBuffers = robustness->uniform_buffers,
      .vertexInputs = robustness->vertex_inputs,
      .images = robustness->images,
   };
   const VkDynamicState dynamic_state =
      VK_DYNAMIC_STATE_RAY_TRACING_PIPELINE_STACK_SIZE_KHR;
   const VkPipelineDynamicStateCreateInfo dynamic_info = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
      .pNext = NULL,
      .dynamicStateCount = 1,
      .pDynamicStates = &dynamic_state,
   };
   const bool has_interface =
      desc->max_payload_size > 0 || desc->max_hit_attribute_size > 0;
   const void *next = NULL;

   if (desc->library_count > 0) {
      library_info.pNext = next;
      next = &library_info;
   }

   if (has_interface) {
      interface_info.pNext = next;
      next = &interface_info;
   }

   robustness_info.pNext = next;
   next = &robustness_info;

   const VkRayTracingPipelineCreateInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR,
      .pNext = next,
      .flags = (desc->is_library ? VK_PIPELINE_CREATE_LIBRARY_BIT_KHR : 0) |
               desc->create_flags,
      .stageCount = stage_count,
      .pStages = stage_infos,
      .groupCount = group_count,
      .pGroups = groups,
      .maxPipelineRayRecursionDepth = desc->max_recursion_depth,
      .pLibraryInfo = desc->library_count > 0 ? &library_info : NULL,
      .pLibraryInterface = has_interface ? &interface_info : NULL,
      .pDynamicState = &dynamic_info,
      .layout = layout,
      .basePipelineHandle = VK_NULL_HANDLE,
      .basePipelineIndex = -1,
   };

   if (device->vk.dispatch_table.CreateRayTracingPipelinesKHR == NULL) {
      if (panvk_d3d12_rt_pipeline_log_once(
             PANVK_D3D12_RT_PIPELINE_LOG_DISPATCH))
         mesa_loge("panvk_d3d12: the ray tracing pipeline create is refused: "
                   "CreateRayTracingPipelinesKHR on device %p is NULL "
                   "(VK_KHR_ray_tracing_pipeline is not enabled)",
                   (void *)device);
      result = VK_ERROR_INITIALIZATION_FAILED;
      goto out;
   }

   result = device->vk.dispatch_table.CreateRayTracingPipelinesKHR(
      panvk_device_to_handle(device), VK_NULL_HANDLE, VK_NULL_HANDLE, 1, &info,
      NULL, &pipeline);
   if (result != VK_SUCCESS) {
      if (panvk_d3d12_rt_pipeline_log_once(
             PANVK_D3D12_RT_PIPELINE_LOG_CREATE_FAIL))
         mesa_loge("panvk_d3d12: the ray tracing pipeline create failed: %u "
                   "stage(s), %u group(s), %u library(ies), recursion depth "
                   "%u, library %s (VkResult %d)",
                   stage_count, group_count, desc->library_count,
                   desc->max_recursion_depth, desc->is_library ? "yes" : "no",
                   (int)result);
      pipeline = VK_NULL_HANDLE;
      goto out;
   }

   *out_pipeline = pipeline;

out:
   /* 布局与 NIR 都随这次调用结束：PanVK 的管线对象在建立时持一份布局引用，阶段 NIR
    * 由它克隆之后自己持有。 */
   if (layout != VK_NULL_HANDLE)
      device->vk.dispatch_table.DestroyPipelineLayout(
         panvk_device_to_handle(device), layout, NULL);

   for (uint32_t i = 0; i < stage_count; i++) {
      if (nirs != NULL && nirs[i] != NULL)
         ralloc_free(nirs[i]);
   }

   if (block != NULL)
      vk_free(&device->vk.alloc, block);

   return result;
}

VkResult
panvk_d3d12_internal_rt_pipeline_group_handles(
   struct panvk_device *device, VkPipeline pipeline, uint32_t first_group,
   uint32_t group_count, size_t data_size, void *data)
{
   if (device == NULL || pipeline == VK_NULL_HANDLE || group_count == 0 ||
       data == NULL) {
      if (panvk_d3d12_rt_pipeline_log_once(
             PANVK_D3D12_RT_PIPELINE_LOG_HANDLE_PARAMS))
         mesa_loge("panvk_d3d12: the shader group handle query is refused: "
                   "device is %s, pipeline is %s, group count %u, data is %s",
                   device == NULL ? "NULL" : "valid",
                   pipeline == VK_NULL_HANDLE ? "VK_NULL_HANDLE" : "valid",
                   group_count, data == NULL ? "NULL" : "given");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (!panvk_d3d12_rt_pipeline_ext_enabled(
          device, PANVK_D3D12_RT_PIPELINE_LOG_NO_EXT))
      return VK_ERROR_INITIALIZATION_FAILED;

   /* D3D12 的着色器标识是 32 字节，物理设备报告的组句柄大小必须与它相等，否则取出的
    * 句柄写不满标识、着色器表按 32 字节步长读会错位。 */
   if (device->vk.physical->properties.shaderGroupHandleSize !=
       PANVK_D3D12_RT_GROUP_HANDLE_BYTES) {
      if (panvk_d3d12_rt_pipeline_log_once(
             PANVK_D3D12_RT_PIPELINE_LOG_HANDLE_SIZE_PROP))
         mesa_loge("panvk_d3d12: the shader group handle query is refused: the "
                   "physical device reports shaderGroupHandleSize %u, not the "
                   "%u bytes of a D3D12 shader identifier",
                   device->vk.physical->properties.shaderGroupHandleSize,
                   (unsigned)PANVK_D3D12_RT_GROUP_HANDLE_BYTES);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   const size_t needed =
      (size_t)group_count * PANVK_D3D12_RT_GROUP_HANDLE_BYTES;

   if (data_size < needed) {
      if (panvk_d3d12_rt_pipeline_log_once(
             PANVK_D3D12_RT_PIPELINE_LOG_HANDLE_DATA_SIZE))
         mesa_loge("panvk_d3d12: the shader group handle query is refused: "
                   "group count %u needs %zu byte(s), data size is %zu",
                   group_count, needed, data_size);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (device->vk.dispatch_table.GetRayTracingShaderGroupHandlesKHR == NULL) {
      if (panvk_d3d12_rt_pipeline_log_once(
             PANVK_D3D12_RT_PIPELINE_LOG_DISPATCH))
         mesa_loge("panvk_d3d12: the shader group handle query is refused: "
                   "GetRayTracingShaderGroupHandlesKHR on device %p is NULL",
                   (void *)device);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   VkResult result =
      device->vk.dispatch_table.GetRayTracingShaderGroupHandlesKHR(
         panvk_device_to_handle(device), pipeline, first_group, group_count,
         needed, data);

   if (result != VK_SUCCESS &&
       panvk_d3d12_rt_pipeline_log_once(
          PANVK_D3D12_RT_PIPELINE_LOG_HANDLE_FAIL))
      mesa_loge("panvk_d3d12: the shader group handle query failed: first "
                "group %u of %u group(s), %zu byte(s) (VkResult %d)",
                first_group, group_count, needed, (int)result);

   return result;
}

VkDeviceSize
panvk_d3d12_internal_rt_pipeline_group_stack_size(
   struct panvk_device *device, VkPipeline pipeline, uint32_t group,
   VkShaderGroupShaderKHR group_shader)
{
   if (device == NULL || pipeline == VK_NULL_HANDLE) {
      if (panvk_d3d12_rt_pipeline_log_once(
             PANVK_D3D12_RT_PIPELINE_LOG_STACK_PARAMS))
         mesa_loge("panvk_d3d12: the shader group stack size query is answered "
                   "0: device is %s, pipeline is %s",
                   device == NULL ? "NULL" : "valid",
                   pipeline == VK_NULL_HANDLE ? "VK_NULL_HANDLE" : "valid");
      return 0;
   }

   if (!panvk_d3d12_rt_pipeline_ext_enabled(
          device, PANVK_D3D12_RT_PIPELINE_LOG_NO_EXT))
      return 0;

   if (group_shader > VK_SHADER_GROUP_SHADER_INTERSECTION_KHR) {
      if (panvk_d3d12_rt_pipeline_log_once(
             PANVK_D3D12_RT_PIPELINE_LOG_STACK_PARAMS))
         mesa_loge("panvk_d3d12: the shader group stack size query is answered "
                   "0: group %u asks for shader kind %d; expected GENERAL(%d), "
                   "ANY_HIT(%d), CLOSEST_HIT(%d) or INTERSECTION(%d)",
                   group, (int)group_shader,
                   (int)VK_SHADER_GROUP_SHADER_GENERAL_KHR,
                   (int)VK_SHADER_GROUP_SHADER_ANY_HIT_KHR,
                   (int)VK_SHADER_GROUP_SHADER_CLOSEST_HIT_KHR,
                   (int)VK_SHADER_GROUP_SHADER_INTERSECTION_KHR);
      return 0;
   }

   if (device->vk.dispatch_table.GetRayTracingShaderGroupStackSizeKHR == NULL) {
      if (panvk_d3d12_rt_pipeline_log_once(
             PANVK_D3D12_RT_PIPELINE_LOG_DISPATCH))
         mesa_loge("panvk_d3d12: the shader group stack size query is answered "
                   "0: GetRayTracingShaderGroupStackSizeKHR on device %p is "
                   "NULL",
                   (void *)device);
      return 0;
   }

   return device->vk.dispatch_table.GetRayTracingShaderGroupStackSizeKHR(
      panvk_device_to_handle(device), pipeline, group, group_shader);
}

void
panvk_d3d12_internal_rt_pipeline_destroy(struct panvk_device *device,
                                         VkPipeline pipeline)
{
   if (device == NULL || pipeline == VK_NULL_HANDLE)
      return;

   device->vk.dispatch_table.DestroyPipeline(panvk_device_to_handle(device),
                                             pipeline, NULL);
}

/* 一块着色器表按字段换成 Vulkan 的区（三个字段一一对应）。 */
static VkStridedDeviceAddressRegionKHR
panvk_d3d12_rt_region(const struct panvk_d3d12_rt_region *region)
{
   return (VkStridedDeviceAddressRegionKHR){
      .deviceAddress = region->address,
      .size = region->size,
      .stride = region->stride,
   };
}

/* 命令三项：绑光追管线、设栈大小、录一次 TraceRays。三项都只记录进命令缓冲，不改
 * 本节建出的对象，也不做 D3D12 的规范核对（表起点与步长、三维之积的上限、有没有设
 * 光追管线都由前端判，见 panvk_d3d12.h 的光追管线一节）。 */

VkResult
panvk_d3d12_internal_cmd_bind_rt_pipeline(struct panvk_device *device,
                                          VkCommandBuffer cmdbuf,
                                          VkPipeline pipeline)
{
   if (device == NULL || cmdbuf == VK_NULL_HANDLE ||
       pipeline == VK_NULL_HANDLE) {
      if (panvk_d3d12_rt_pipeline_log_once(
             PANVK_D3D12_RT_PIPELINE_LOG_BIND_ARGS))
         mesa_loge("panvk_d3d12: the ray tracing pipeline bind is refused: "
                   "device is %s, command buffer is %s, pipeline is %s (all "
                   "three are required)",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == VK_NULL_HANDLE ? "VK_NULL_HANDLE" : "valid",
                   pipeline == VK_NULL_HANDLE ? "VK_NULL_HANDLE" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (!panvk_d3d12_rt_pipeline_ext_enabled(
          device, PANVK_D3D12_RT_PIPELINE_LOG_NO_EXT))
      return VK_ERROR_INITIALIZATION_FAILED;

   /* CmdBindPipeline 是核心入口，分发表里恒有；绑定点取光追绑定点，PanVK 的绑管线
    * 回调（panvk_vX_rt_pipeline.c 的 panvk_rt_pipeline_cmd_bind）据此把编出的调度
    * 着色器交给命令缓冲的光追一组。 */
   device->vk.dispatch_table.CmdBindPipeline(
      cmdbuf, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, pipeline);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_set_rt_stack_size(struct panvk_device *device,
                                           VkCommandBuffer cmdbuf,
                                           uint32_t stack_size)
{
   if (device == NULL || cmdbuf == VK_NULL_HANDLE) {
      if (panvk_d3d12_rt_pipeline_log_once(
             PANVK_D3D12_RT_PIPELINE_LOG_STACK_SET_ARGS))
         mesa_loge("panvk_d3d12: the ray tracing pipeline stack size set is "
                   "refused: device is %s, command buffer is %s (both are "
                   "required), stack size %u byte(s)",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == VK_NULL_HANDLE ? "VK_NULL_HANDLE" : "valid",
                   stack_size);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (!panvk_d3d12_rt_pipeline_ext_enabled(
          device, PANVK_D3D12_RT_PIPELINE_LOG_NO_EXT))
      return VK_ERROR_INITIALIZATION_FAILED;

   if (device->vk.dispatch_table.CmdSetRayTracingPipelineStackSizeKHR == NULL) {
      if (panvk_d3d12_rt_pipeline_log_once(
             PANVK_D3D12_RT_PIPELINE_LOG_STACK_SET_DISPATCH))
         mesa_loge("panvk_d3d12: the ray tracing pipeline stack size set is "
                   "refused: CmdSetRayTracingPipelineStackSizeKHR on device %p "
                   "is NULL (VK_KHR_ray_tracing_pipeline is not enabled), "
                   "stack size %u byte(s)",
                   (void *)device, stack_size);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   device->vk.dispatch_table.CmdSetRayTracingPipelineStackSizeKHR(cmdbuf,
                                                                  stack_size);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_trace_rays(
   struct panvk_device *device, VkCommandBuffer cmdbuf,
   const struct panvk_d3d12_rt_trace_rays *desc)
{
   if (device == NULL || cmdbuf == VK_NULL_HANDLE || desc == NULL) {
      if (panvk_d3d12_rt_pipeline_log_once(
             PANVK_D3D12_RT_PIPELINE_LOG_TRACE_ARGS))
         mesa_loge("panvk_d3d12: the ray tracing dispatch is refused: device "
                   "is %s, command buffer is %s, desc is %s (all three are "
                   "required)",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == VK_NULL_HANDLE ? "VK_NULL_HANDLE" : "valid",
                   desc == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (!panvk_d3d12_rt_pipeline_ext_enabled(
          device, PANVK_D3D12_RT_PIPELINE_LOG_NO_EXT))
      return VK_ERROR_INITIALIZATION_FAILED;

   if (device->vk.dispatch_table.CmdTraceRaysKHR == NULL) {
      if (panvk_d3d12_rt_pipeline_log_once(
             PANVK_D3D12_RT_PIPELINE_LOG_TRACE_DISPATCH))
         mesa_loge("panvk_d3d12: the ray tracing dispatch is refused: "
                   "CmdTraceRaysKHR on device %p is NULL "
                   "(VK_KHR_ray_tracing_pipeline is not enabled), "
                   "%u x %u x %u thread(s)",
                   (void *)device, desc->width, desc->height, desc->depth);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 光线生成区一块表里只有一条记录，步长取它的大小（与 vkd3d-proton 的 command.c
    * 中 DispatchRays 一项相同）；其余三块的步长原样交下去。 */
   const VkStridedDeviceAddressRegionKHR raygen = {
      .deviceAddress = desc->raygen.address,
      .size = desc->raygen.size,
      .stride = desc->raygen.size,
   };
   const VkStridedDeviceAddressRegionKHR miss =
      panvk_d3d12_rt_region(&desc->miss);
   const VkStridedDeviceAddressRegionKHR hit =
      panvk_d3d12_rt_region(&desc->hit);
   const VkStridedDeviceAddressRegionKHR callable =
      panvk_d3d12_rt_region(&desc->callable);

   device->vk.dispatch_table.CmdTraceRaysKHR(cmdbuf, &raygen, &miss, &hit,
                                             &callable, desc->width,
                                             desc->height, desc->depth);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_trace_rays_indirect2(struct panvk_device *device,
                                             VkCommandBuffer cmdbuf,
                                             VkBuffer buffer, uint64_t offset)
{
   VkBufferDeviceAddressInfo address_info = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
      .buffer = buffer,
   };
   VkDeviceAddress address;

   if (device == NULL || cmdbuf == VK_NULL_HANDLE || buffer == VK_NULL_HANDLE) {
      if (panvk_d3d12_rt_pipeline_log_once(
             PANVK_D3D12_RT_PIPELINE_LOG_INDIRECT_ARGS))
         mesa_loge("panvk_d3d12: the indirect ray tracing dispatch is "
                   "refused: device is %s, command buffer is %s, buffer is %s "
                   "(all three are required), offset 0x%" PRIx64,
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == VK_NULL_HANDLE ? "VK_NULL_HANDLE" : "valid",
                   buffer == VK_NULL_HANDLE ? "VK_NULL_HANDLE" : "valid",
                   offset);

      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (!panvk_d3d12_rt_pipeline_ext_enabled(
          device, PANVK_D3D12_RT_PIPELINE_LOG_NO_EXT))
      return VK_ERROR_INITIALIZATION_FAILED;

   /* 间接派发一项要 VK_KHR_ray_tracing_maintenance1 的
    * rayTracingPipelineTraceRaysIndirect2 特性：内部逻辑设备只在物理设备报告它时
    * 启用（建设备的入口串上 VkPhysicalDeviceRayTracingMaintenance1FeaturesKHR）。
    * 没有启用时写一行原因、不录。 */
   if (!device->vk.enabled_features.rayTracingPipelineTraceRaysIndirect2) {
      if (panvk_d3d12_rt_pipeline_log_once(
             PANVK_D3D12_RT_PIPELINE_LOG_INDIRECT_FEATURE))
         mesa_loge("panvk_d3d12: the indirect ray tracing dispatch is refused: "
                   "rayTracingPipelineTraceRaysIndirect2 is not enabled on "
                   "device %p (VK_KHR_ray_tracing_maintenance1 is %s), buffer "
                   "%p, offset 0x%" PRIx64,
                   (void *)device,
                   device->vk.enabled_extensions.KHR_ray_tracing_maintenance1
                      ? "enabled" : "not enabled",
                   (void *)(uintptr_t)buffer, offset);

      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (device->vk.dispatch_table.CmdTraceRaysIndirect2KHR == NULL) {
      if (panvk_d3d12_rt_pipeline_log_once(
             PANVK_D3D12_RT_PIPELINE_LOG_INDIRECT_DISPATCH))
         mesa_loge("panvk_d3d12: the indirect ray tracing dispatch is refused: "
                   "CmdTraceRaysIndirect2KHR on device %p is NULL "
                   "(VK_KHR_ray_tracing_maintenance1 is not enabled), buffer %p, "
                   "offset 0x%" PRIx64,
                   (void *)device, (void *)(uintptr_t)buffer, offset);

      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 规范要求这个地址按 4 字节对齐（chapters/commonvalidity/
    * trace_rays_indirect_common.adoc 的 VUID-vkCmdTraceRaysIndirect2KHR-
    * indirectDeviceAddress-03634），D3D12 前端已按同一要求核过参数缓冲的偏移与
    * 步长；这里再判一次，不合格时写一行原因、不录。 */
   if ((offset & 3) != 0) {
      if (panvk_d3d12_rt_pipeline_log_once(
             PANVK_D3D12_RT_PIPELINE_LOG_INDIRECT_ADDRESS))
         mesa_loge("panvk_d3d12: the indirect ray tracing dispatch is refused: "
                   "offset 0x%" PRIx64 " in buffer %p is not 4-byte aligned",
                   offset, (void *)(uintptr_t)buffer);

      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 缓冲的设备地址加偏移就是那一份 VkTraceRaysIndirectCommand2KHR 的地址：D3D12 的
    * 缓冲在建立时都带 VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT，地址由内存一节在
    * 给定的 GPU 虚拟地址上分配，因此与 D3D12 一侧的虚拟地址相同。取不到时写一行
    * 原因、不录。 */
   address = device->vk.dispatch_table.GetBufferDeviceAddress(
      panvk_device_to_handle(device), &address_info);
   if (address == 0) {
      if (panvk_d3d12_rt_pipeline_log_once(
             PANVK_D3D12_RT_PIPELINE_LOG_INDIRECT_ADDRESS))
         mesa_loge("panvk_d3d12: the indirect ray tracing dispatch is refused: "
                   "GetBufferDeviceAddress answered 0 for buffer %p, offset "
                   "0x%" PRIx64,
                   (void *)(uintptr_t)buffer, offset);

      return VK_ERROR_INITIALIZATION_FAILED;
   }

   device->vk.dispatch_table.CmdTraceRaysIndirect2KHR(cmdbuf, address + offset);
   return VK_SUCCESS;
}

#endif /* PAN_WDDM */
