/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-ADV-RT、VK-CMD-RAYQ
 */

#ifndef PANVK_RT_PIPELINE_H
#define PANVK_RT_PIPELINE_H

#include <stdbool.h>
#include <stdint.h>

#include <vulkan/vulkan.h>

#include "compiler/shader_enums.h"
#include "vk_pipeline.h"

#include "panvk_rt_groups.h"

struct nir_shader;
struct panvk_shader;
struct vk_pipeline_layout;

/* 载荷与命中属性在暂存区里的基址变量名。
 *
 * 阶段着色器里对载荷（nir_var_shader_call_data）与命中属性
 * （nir_var_ray_hit_attrib）的访问，换成一个 32 位偏移变量加偏移（设计第 2 条）。
 * 这两个变量是阶段 NIR 里的 nir_var_shader_temp 变量，内联进调用方时按名字找出来
 * 换成调用方持有的偏移变量（设计第 3 条的循环调度路径与单体路径）。名字固定，
 * 不随阶段变。
 */
#define PANVK_RT_PAYLOAD_BASE_VAR "rt_payload_base"
#define PANVK_RT_HIT_ATTRIB_BASE_VAR "rt_hit_attrib_base"

/* 规范给 maxRayHitAttributeSize 的下限，也是本驱动的物理设备上报的值（背景知识
 * 第 6 条，与 lavapipe、RADV 相同）。命中属性块超过这个大小属应用的错误，建管线
 * 时拒绝。
 */
#define PANVK_RT_MAX_HIT_ATTRIB_SIZE 32

/* 一个阶段存下的 NIR 与量出的两个大小。
 *
 * 建阶段时只把每个阶段的 NIR 与大小存起来；整管线的编译（单体路径与循环调度路径的
 * 内联、切分，见 panvk_vX_rt_pipeline.c）读这里的 NIR。NIR 里的载荷与命中属性已经换成
 * PANVK_RT_PAYLOAD_BASE_VAR、PANVK_RT_HIT_ATTRIB_BASE_VAR 两个变量加偏移。
 */
struct panvk_rt_stage {
   /* SPIR-V 转出的 NIR，分配者与释放者都是管线对象 */
   struct nir_shader *nir;

   /* nir 的共享计数，与 nir 同寿，归零时释放 nir 与这个计数。自己的阶段为 1；库的
    * 阶段被最终管线收进阶段表时加一，两份管线读同一份 NIR（编译时先克隆，不就地
    * 改动），库先销毁不影响最终管线。nir 为 NULL 时这一项也是 NULL。 */
   int *nir_refs;

   /* 这个阶段在 VkRayTracingPipelineCreateInfoKHR::pStages 里的种类 */
   mesa_shader_stage stage;

   /* 显式布局后函数局部变量占的字节数（nir->scratch_size），只记下来诊断用：组栈
    * 大小查询不读它（取切分时量出的阶段栈大小），整管线编译也不读它 */
   uint32_t scratch_size;

   /* 命中属性块的大小，阶段没有命中属性变量时为 0 */
   uint32_t hit_attrib_size;
};

/* 段号表的两张子表：阶段表按 pipeline->stages 的下标，组句柄表按组句柄查目标阶段的
 * 开头段号。定义在 panvk_nir_rt_calls.h（它们装着每段的 NIR 与状态变量，需要那一
 * 边的一套结构），这里只用到指针。 */
struct panvk_rt_stage_segments;
struct panvk_rt_segment_entry;

/* 循环调度路径的段号表。段号的分配、栈的约定与各段的 NIR 见 panvk_nir_rt_calls.h。
 *
 * 表由 panvk_nir_rt_calls_split 填，内存从管线对象的 segment_ctx 分配；单体路径与
 * 库管线没有段表，stage_count 为 0。
 */
struct panvk_rt_segments {
   /* 阶段表，按 pipeline->stages 的下标 */
   uint32_t stage_count;
   struct panvk_rt_stage_segments *stages;

   /* 组句柄表 */
   uint32_t entry_count;
   struct panvk_rt_segment_entry *entries;

   /* 下一个可用段号，即表里最高段号加一。调度循环按它开段的分派表 */
   uint32_t next_segment;
};

/* 光线追踪管线对象。
 *
 * 第一个成员必须是 vk_pipeline：公共运行时的 vk_common_DestroyPipeline 把它当
 * vk_pipeline 取 ops->destroy，vk_common_GetRayTracingShaderGroupHandlesKHR 也按
 * vk_pipeline 取绑定点。本驱动自己实现建管线与取句柄两个入口（见
 * panvk_vX_rt_pipeline.c），不用公共运行时的 struct vk_rt_pipeline：那一个把每个
 * 阶段编成单独的 vk_shader、靠 write_rt_shader_group 写硬件记录，是 ANV 的硬件调度
 * 做法，Mali 没有着色器之间的调用（设计第 1 条）。
 *
 * 库管线（建管线时带 VK_PIPELINE_CREATE_2_LIBRARY_BIT_KHR）只建对象、各阶段的 NIR
 * 与组表，不编译；最终管线把各库的阶段接在自己阶段之后、组接在自己组之后，再按
 * 整条管线编译（panvk_vX_rt_pipeline.c 的 panvk_rt_pipeline_create）。
 */
struct panvk_rt_pipeline {
   struct vk_pipeline base;

   /* 建管线时给的布局，管线活着期间不能释放。库管线可以为 NULL（库不编译，链接时
    * 用最终管线自己的布局，规范只要求最终管线与库的布局相容） */
   struct vk_pipeline_layout *layout;

   /* 是否库管线：与 base.flags 里的 LIBRARY 位同值，读处不必再取 flags */
   bool is_library;

   /* 建管线时给的 maxPipelineRayRecursionDepth。链接时各库的这个值必须与最终管线
    * 相等（chapters/pipelines.adoc 第 6972～6975 行），据此核对 */
   uint32_t max_ray_recursion_depth;

   /* 启动下标是否按 4×4 小块排布：建管线时记下旋钮 RK_VK_RT_SWIZZLE 的取值
    * （panvk_rt_tuning_get，进程内只读一次，与编着色器时读的是同一份）。派发按它算
    * 组数（panvk_rt_launch_groups），间接派发按它选换算着色器。 */
   bool launch_swizzle;

   /* 最近命中或未命中阶段含 trace_ray（递归光追管线），配合
    * max_ray_recursion_depth 决定深递归直接派发是否强制按工作组拆分。 */
   bool is_recursive;

   /* 组表，按 VkRayTracingPipelineCreateInfoKHR::pGroups 的顺序；从库收进来的组按
    * pLibraryInfo->pLibraries 的次序接在后面，下标已换算。这个数是总数 */
   uint32_t group_count;
   struct panvk_rt_group *groups;

   /* 阶段表，按 VkRayTracingPipelineCreateInfoKHR::pStages 的顺序；从库收进来的
    * 阶段按 pLibraryInfo->pLibraries 的次序接在后面。组表里的四个下标指向这里，
    * 这个数是总数 */
   uint32_t stage_count;
   struct panvk_rt_stage *stages;

   /* 整条管线编出的一个计算着色器，光线生成、命中与可调用阶段都内联在里面，一次
    * 派发跑完全部光线。只有非库管线有，库管线为 NULL。绑定光追管线时它被交给命令
    * 缓冲的光追绑定点（panvk_vX_rt_pipeline.c 的 cmd_bind），为 NULL 时
    * vkCmdTraceRaysKHR 写一行原因并不派发（csf/panvk_vX_cmd_trace_rays.c）。 */
   struct panvk_shader *shader;

   /* 循环调度路径的段号表：段号、各段的 NIR 与组句柄到段号的表。单体路径与库管线
    * 没有段表。编译这条管线时（panvk_nir_rt_calls_split）填，写栈大小与之后查段号
    * 的人读它。 */
   struct panvk_rt_segments segments;

   /* 段表的内存：各段的 NIR 与两张子表都从它分配，destroy 时整个释放。没有段表时
    * 为 NULL。 */
   void *segment_ctx;

   /* 循环调度路径编进着色器的栈容量（字节，panvk_rt_stack.h 的
    * panvk_rt_stack_capacity）。派发时用的栈大小超过它时写一次警告。单体路径与库
    * 管线为 0。 */
   uint32_t stack_capacity;
};

VK_DEFINE_NONDISP_HANDLE_CASTS(panvk_rt_pipeline, base.base, VkPipeline,
                               VK_OBJECT_TYPE_PIPELINE)

#endif
