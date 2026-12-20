/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * vkCreateQueryPool 的统计位与查询类型判断单测。
 *
 * 驱动拒绝两类管线统计请求：pipelineStatistics 为 0，或者含驱动不支持的统计位
 * （未启用的扩展的位，目前只剩簇剔除着色器那一位）。两类请求都违反 valid usage。
 * Vulkan 规范"VkResult Return Codes"一节允许任何返回 VkResult 的命令在查出违反
 * valid usage 时返回 VK_ERROR_VALIDATION_FAILED，vk.xml 中 vkCreateQueryPool 的
 * errorcodes 也列有该值，驱动因此返回 VK_ERROR_VALIDATION_FAILED。本测经离线设备
 * 调用驱动的 CreateQueryPool（不另写一份判断），输入：
 *   1. pipelineStatistics = 0；
 *   2. 驱动不支持的每一位单独请求（簇剔除着色器，取值见 vulkan_core.h）；
 *   3. 支持的全部位加上一个不支持的位。
 * 每项核对返回 VK_ERROR_VALIDATION_FAILED，且不交出池子句柄。拒绝路径在分配显存
 * 之前返回，离线设备没有设备内存也能走到。
 *
 * 任务与网格调用数两位（VK_EXT_mesh_shader）由驱动支持，网格图元生成查询
 * （VK_QUERY_TYPE_MESH_PRIMITIVES_GENERATED_EXT）也在建池子的判断里。建这两个池子要
 * 分设备内存，离线设备没有，所以这两项核对建池子用的同一个判断函数
 * （panvk_pipeline_stats_reports 与 panvk_generated_prims_reports）与结果的字节数，
 * 不调 CreateQueryPool。输入取 SDK 头文件里 VkQueryPipelineStatisticFlagBits 与
 * VkQueryType 的取值，报告个数与结果大小按驱动自己的函数算，不手工推演。
 */
// 文档：VK-GTS-STATS

#include "genxml/gen_macros.h"

#include <stdio.h>
#include <stdlib.h>

#include "compiler/glsl_types.h"
#include "panvk_entrypoints.h"
#include "panvk_offline.h"
#include "panvk_query_pool.h"

static int failures;

static void
check_rejected(struct panvk_offline *o, VkQueryPipelineStatisticFlags stats,
               const char *what)
{
   const VkQueryPoolCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
      .queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS,
      .queryCount = 1,
      .pipelineStatistics = stats,
   };
   VkQueryPool pool = VK_NULL_HANDLE;

   VkResult r = panvk_per_arch(CreateQueryPool)(
      panvk_device_to_handle(&o->dev), &info, NULL, &pool);

   if (r != VK_ERROR_VALIDATION_FAILED || pool != VK_NULL_HANDLE) {
      fprintf(stderr,
              "FAIL: %s (pipelineStatistics 0x%x): result %d, pool %s\n",
              what, (unsigned)stats, (int)r,
              pool != VK_NULL_HANDLE ? "returned" : "not returned");
      failures++;
   }
}

/* 一条管线统计结果里的报告个数：按启用的位数算，不合法时为 0。建池子用同一个函数。 */
static void
check_stats_reports(VkQueryPipelineStatisticFlags stats, uint32_t want,
                    const char *what)
{
   const uint32_t reports = panvk_pipeline_stats_reports(stats);

   if (reports != want) {
      fprintf(stderr, "FAIL: %s (pipelineStatistics 0x%x): reports %u, want %u\n",
              what, (unsigned)stats, (unsigned)reports, (unsigned)want);
      failures++;
   }
}

/* 一条查询的结果字节数：报告个数 × 8；带可用性时可用位紧接全部结果值之后，另加
 * 8 字节。池子的形状照 CreateQueryPool 建出来的那一份填。 */
static void
check_result_bytes(VkQueryType type, uint32_t reports, uint32_t want_bytes,
                   const char *what)
{
   struct panvk_query_pool pool = {
      .vk.query_type = type,
      .reports_per_query = reports,
   };
   const uint32_t bytes = panvk_query_result_bytes(&pool);
   const uint32_t with_avail =
      bytes + (uint32_t)sizeof(struct panvk_query_report);

   if (bytes != want_bytes || with_avail != want_bytes + 8) {
      fprintf(stderr,
              "FAIL: %s (type %d, reports %u): %u bytes, %u with "
              "availability, want %u and %u\n",
              what, (int)type, (unsigned)reports, (unsigned)bytes,
              (unsigned)with_avail, (unsigned)want_bytes,
              (unsigned)(want_bytes + 8));
      failures++;
   }
}

int
main(void)
{
   char err[256] = "";
   struct panvk_offline *o;

   glsl_type_singleton_init_or_ref();

   o = malloc(sizeof(*o));
   if (o == NULL ||
       !panvk_per_arch(offline_init)(o, PANVK_OFFLINE_BOARD_GPU_ID,
                                     PANVK_OFFLINE_BOARD_GPU_VARIANT,
                                     PANVK_OFFLINE_BOARD_SHADER_PRESENT, err,
                                     sizeof(err))) {
      fprintf(stderr, "offline_init failed: %s\n", err);
      free(o);
      glsl_type_singleton_decref();
      return 1;
   }

   check_rejected(o, 0, "no statistics bit");
   check_rejected(
      o, VK_QUERY_PIPELINE_STATISTIC_CLUSTER_CULLING_SHADER_INVOCATIONS_BIT_HUAWEI,
      "cluster culling shader invocations");
   check_rejected(
      o,
      PANVK_PIPELINE_STATS_SUPPORTED_BITS |
         VK_QUERY_PIPELINE_STATISTIC_CLUSTER_CULLING_SHADER_INVOCATIONS_BIT_HUAWEI,
      "all supported bits plus one unsupported bit");

   /* 任务与网格调用数两位：单独与合在一起都接受，报告个数按启用的位数算。 */
   check_stats_reports(VK_QUERY_PIPELINE_STATISTIC_TASK_SHADER_INVOCATIONS_BIT_EXT,
                       1, "task shader invocations");
   check_stats_reports(VK_QUERY_PIPELINE_STATISTIC_MESH_SHADER_INVOCATIONS_BIT_EXT,
                       1, "mesh shader invocations");
   check_stats_reports(
      VK_QUERY_PIPELINE_STATISTIC_TASK_SHADER_INVOCATIONS_BIT_EXT |
         VK_QUERY_PIPELINE_STATISTIC_MESH_SHADER_INVOCATIONS_BIT_EXT,
      2, "task and mesh shader invocations");
   check_stats_reports(
      VK_QUERY_PIPELINE_STATISTIC_TASK_SHADER_INVOCATIONS_BIT_EXT |
         VK_QUERY_PIPELINE_STATISTIC_MESH_SHADER_INVOCATIONS_BIT_EXT |
         VK_QUERY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS_BIT,
      3, "compute, task and mesh shader invocations");
   check_stats_reports(PANVK_PIPELINE_STATS_SUPPORTED_BITS, 13,
                       "all supported bits");

   /* 两位都在计算调用之后，槽号接着计算调用的那一位数：结果里低号位在前。 */
   check_result_bytes(VK_QUERY_TYPE_PIPELINE_STATISTICS, 13, 13 * 8,
                      "pipeline statistics with all supported bits");
   check_result_bytes(
      VK_QUERY_TYPE_PIPELINE_STATISTICS,
      panvk_pipeline_stats_reports(
         VK_QUERY_PIPELINE_STATISTIC_TASK_SHADER_INVOCATIONS_BIT_EXT |
         VK_QUERY_PIPELINE_STATISTIC_MESH_SHADER_INVOCATIONS_BIT_EXT),
      2 * 8, "pipeline statistics with the task and mesh bits");

   /* 网格图元生成查询：一条结果一个报告。 */
   if (panvk_generated_prims_reports(VK_QUERY_TYPE_MESH_PRIMITIVES_GENERATED_EXT) !=
       1) {
      fprintf(stderr,
              "FAIL: mesh primitives generated: reports %u, want 1\n",
              (unsigned)panvk_generated_prims_reports(
                 VK_QUERY_TYPE_MESH_PRIMITIVES_GENERATED_EXT));
      failures++;
   }

   check_result_bytes(VK_QUERY_TYPE_MESH_PRIMITIVES_GENERATED_EXT, 1, 8,
                      "mesh primitives generated");

   free(o);
   glsl_type_singleton_decref();

   if (failures == 0)
      printf("panvk_query_pool_create: all checks passed\n");
   return failures ? 1 : 0;
}
