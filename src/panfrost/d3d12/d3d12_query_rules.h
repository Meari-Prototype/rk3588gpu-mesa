/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-QRY-OCC
 */

/*
 * 查询的对应表、结果大小与管线统计位的规则（header-only 纯函数，模块文档
 * rk3588gpu-win/docs/d3d12/queries-indirect/occlusion/、pipeline-stats/ 与
 * query-resolve/）。
 *
 * 两张表：
 *   - 查询堆类型能收哪些查询类型（d3d12_query_type_matches_heap）。遮挡堆同时
 *     给遮挡与二值遮挡两种查询用；时间戳堆与复制队列时间戳堆同收时间戳；其余
 *     堆只收与它同名的那一种。流输出统计堆收四种流；视频解码统计堆收一种。
 *     头文件里没有的堆类型与查询类型取值一律对不上。
 *   - 每种查询类型的一项结果占多少字节（d3d12_query_result_size）。遮挡、二值
 *     遮挡与时间戳各 8 字节；管线统计是 11 个 UINT64；管线统计 1 在它之后多
 *     三项（放大与网格着色器）；视频解码统计 32 字节；流输出统计 16 字节
 *     （D3D12DDI_QUERY_DATA_SO_STATISTICS 的两个 UINT64）。
 *
 * 管线统计的 11 个位（D3D12_QUERY_STAT_*）：Vulkan 的
 * VkQueryPipelineStatisticFlagBits 从低位到高位逐项计数，
 * vkCmdCopyQueryPoolResults 按位从低到高把计数写进结果；D3D12 的
 * D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS 的 11 个字段与它一一对应
 * [SDK: um/d3d12.h][参考:
 * ext-src/vulkan-docs/chapters/queries.adoc:2088-2166]。下面按 8 × 位号核对每个
 * 字段的偏移与两个结构的大小；前 11 个位常量的数值与 Vulkan 的相等由
 * d3d12_cmd_panvk.c 的编译期断言核对（前端不引 Vulkan 头），位 11、12 与网格图元
 * 的查询类型由 d3d12_query_rules_test 核对。
 *
 * 管线统计 1 多的三项：放大与网格调用数两位紧接前 11 位（位 11、12，Vulkan 的
 * VK_QUERY_PIPELINE_STATISTIC_TASK_SHADER_INVOCATIONS_BIT_EXT 与
 * ..._MESH_SHADER_INVOCATIONS_BIT_EXT），复制时按位序落在结果的第 11、12 个
 * UINT64 上，恰好是 D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS1 的
 * ASInvocations 与 MSInvocations。网格图元一项在 Vulkan 里不是管线统计的一位，
 * 而是独立的查询类型 VK_QUERY_TYPE_MESH_PRIMITIVES_GENERATED_EXT：统计池的两位
 * 之外另建一个这种类型的池，解析时单独复制到第 13 个 UINT64（偏移 104）。
 *
 * 本头不写日志、不改状态：拒绝行由调用方写。
 */

#ifndef D3D12_QUERY_RULES_H
#define D3D12_QUERY_RULES_H

#include "d3d12_adapter.h"

#include <stddef.h>
#include <stdint.h>

/* 管线统计的 11 个位，位号与 D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS 的字段
 * 次序、Vulkan 的统计位一一对应。 */
#define D3D12_QUERY_STAT_INPUT_ASSEMBLY_VERTICES (1u << 0)
#define D3D12_QUERY_STAT_INPUT_ASSEMBLY_PRIMITIVES (1u << 1)
#define D3D12_QUERY_STAT_VERTEX_SHADER_INVOCATIONS (1u << 2)
#define D3D12_QUERY_STAT_GEOMETRY_SHADER_INVOCATIONS (1u << 3)
#define D3D12_QUERY_STAT_GEOMETRY_SHADER_PRIMITIVES (1u << 4)
#define D3D12_QUERY_STAT_CLIPPING_INVOCATIONS (1u << 5)
#define D3D12_QUERY_STAT_CLIPPING_PRIMITIVES (1u << 6)
#define D3D12_QUERY_STAT_FRAGMENT_SHADER_INVOCATIONS (1u << 7)
#define D3D12_QUERY_STAT_TESSELLATION_CONTROL_SHADER_PATCHES (1u << 8)
#define D3D12_QUERY_STAT_TESSELLATION_EVALUATION_SHADER_INVOCATIONS (1u << 9)
#define D3D12_QUERY_STAT_COMPUTE_SHADER_INVOCATIONS (1u << 10)
/* 管线统计 1 多的两位（VK_EXT_mesh_shader 的任务与网格调用数）。位号与 Vulkan 的
 * 位序相同：复制时紧接计算调用之后写进结果的第 11、12 个 UINT64。 */
#define D3D12_QUERY_STAT_AS_INVOCATIONS (1u << 11)
#define D3D12_QUERY_STAT_MS_INVOCATIONS (1u << 12)

/* 统计池建的池要计的全部分项：前 11 位全开（vkd3d-proton 对
 * D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS 同样全开
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/resource.c:10815-10831]）。 */
#define D3D12_QUERY_STAT_ALL 0x000007ffu

/* 管线统计 1 的统计池要计的全部 13 位：前 11 位加任务、网格调用数两位。内部设备
 * 启用了 meshShaderQueries 时用它建池；没有启用时（网格图元池也无法创建来）退回
 * 11 位，三项按 0 解析。 */
#define D3D12_QUERY_STAT_ALL_MESH_SHADER 0x00001fffu

/* 网格图元生成查询的池类型（后端表 query_pool_create 的 kind）：取值是 Vulkan 的
 * VK_QUERY_TYPE_MESH_PRIMITIVES_GENERATED_EXT（1000328000）。前四类池的常量在
 * d3d12_device.h 的 D3D12_QUERY_KIND_*；这一类只有管线统计 1 的堆建，放在这里与
 * 它的两个统计位相邻。取值与 Vulkan 的相等由 d3d12_query_rules_test 核对。 */
#define D3D12_QUERY_KIND_MESH_PRIMITIVES_GENERATED 1000328000u

/* 管线统计 1 加的三项在结果里的字节偏移：任务与网格调用数就是 8 × 位号（统计池
 * 的一次复制按位序写到这里），网格图元由网格图元池的一次复制单独写到 8 × 13。 */
#define D3D12_QUERY_STAT_AS_INVOCATIONS_OFFSET 88u
#define D3D12_QUERY_STAT_MS_INVOCATIONS_OFFSET 96u
#define D3D12_QUERY_STAT_MSPRIMITIVES_OFFSET 104u


/* 两个统计结构的字段偏移与大小。字段偏移等于 8 × 位号，复制结果时第 n 个
 * UINT64 就是第 n 位的计数。 */
_Static_assert(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS, IAVertices) ==
                  8 * 0, "pipeline statistics field order matches the Vulkan bits");
_Static_assert(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS, IAPrimitives) ==
                  8 * 1, "pipeline statistics field order matches the Vulkan bits");
_Static_assert(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS,
                        VSInvocations) == 8 * 2,
               "pipeline statistics field order matches the Vulkan bits");
_Static_assert(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS,
                        GSInvocations) == 8 * 3,
               "pipeline statistics field order matches the Vulkan bits");
_Static_assert(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS,
                        GSPrimitives) == 8 * 4,
               "pipeline statistics field order matches the Vulkan bits");
_Static_assert(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS,
                        CInvocations) == 8 * 5,
               "pipeline statistics field order matches the Vulkan bits");
_Static_assert(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS,
                        CPrimitives) == 8 * 6,
               "pipeline statistics field order matches the Vulkan bits");
_Static_assert(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS,
                        PSInvocations) == 8 * 7,
               "pipeline statistics field order matches the Vulkan bits");
_Static_assert(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS,
                        HSInvocations) == 8 * 8,
               "pipeline statistics field order matches the Vulkan bits");
_Static_assert(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS,
                        DSInvocations) == 8 * 9,
               "pipeline statistics field order matches the Vulkan bits");
_Static_assert(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS,
                        CSInvocations) == 8 * 10,
               "pipeline statistics field order matches the Vulkan bits");
_Static_assert(sizeof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS) == 88,
               "pipeline statistics results are 11 UINT64");
_Static_assert(sizeof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS1) == 112,
               "pipeline statistics 1 results add three UINT64");
_Static_assert(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS1,
                        ASInvocations) == D3D12_QUERY_STAT_AS_INVOCATIONS_OFFSET,
               "amplification shader invocations sit at 8 x bit 11");
_Static_assert(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS1,
                        MSInvocations) == D3D12_QUERY_STAT_MS_INVOCATIONS_OFFSET,
               "mesh shader invocations sit at 8 x bit 12");
_Static_assert(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS1,
                        MSPrimitives) == D3D12_QUERY_STAT_MSPRIMITIVES_OFFSET,
               "mesh primitives follow the pipeline statistics fields");
_Static_assert(sizeof(D3D12DDI_QUERY_DATA_VIDEO_DECODE_STATISTICS_0022) == 32,
               "video decode statistics results are 32 bytes");
_Static_assert(sizeof(D3D12DDI_QUERY_DATA_SO_STATISTICS) == 16,
               "stream output statistics results are two UINT64");
_Static_assert(D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM3 -
                     D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM0 == 3,
               "the four stream output query types are contiguous");
_Static_assert(D3D12_QUERY_STAT_ALL == (1u << 11) - 1,
               "all pipeline statistics bits are the first 11 bits");
_Static_assert(D3D12_QUERY_STAT_ALL_MESH_SHADER == (1u << 13) - 1,
               "the mesh shader statistics add bits 11 and 12");
_Static_assert(D3D12_QUERY_STAT_ALL_MESH_SHADER ==
                  (D3D12_QUERY_STAT_ALL | D3D12_QUERY_STAT_AS_INVOCATIONS |
                   D3D12_QUERY_STAT_MS_INVOCATIONS),
               "the 13 bits are the 11 core bits plus the two mesh bits");

/* 查询堆类型能不能收这种查询类型。能收则返回 1，不能收则返回 0；不在枚举里的取值
 * 一律返回 0。 */
static inline int
d3d12_query_type_matches_heap(D3D12DDI_QUERY_HEAP_TYPE heap_type,
                              D3D12DDI_QUERY_TYPE query_type)
{
   switch (heap_type) {
   case D3D12DDI_QUERY_HEAP_TYPE_OCCLUSION:
      return query_type == D3D12DDI_QUERY_TYPE_OCCLUSION ||
             query_type == D3D12DDI_QUERY_TYPE_BINARY_OCCLUSION;
   case D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP:
   case D3D12DDI_QUERY_HEAP_TYPE_0032_COPY_QUEUE_TIMESTAMP:
      return query_type == D3D12DDI_QUERY_TYPE_TIMESTAMP;
   case D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS:
      return query_type == D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS;
   case D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1:
      return query_type == D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS1;
   case D3D12DDI_QUERY_HEAP_TYPE_SO_STATISTICS:
      return query_type >= D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM0 &&
             query_type <= D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM3;
   case D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS:
      return query_type == D3D12DDI_QUERY_TYPE_0020_VIDEO_DECODE_STATISTICS;
   default:
      return 0;
   }
}

/* 这种查询类型的一项结果占多少字节。本包实现的六种：遮挡与二值遮挡 8、时间戳
 * 8、管线统计 88、管线统计 1 112、视频解码统计 32、流输出统计 16。表外取值返回 0
 * （调用方据此拒绝解析）。 */
static inline uint64_t
d3d12_query_result_size(D3D12DDI_QUERY_TYPE query_type)
{
   switch (query_type) {
   case D3D12DDI_QUERY_TYPE_OCCLUSION:
   case D3D12DDI_QUERY_TYPE_BINARY_OCCLUSION:
   case D3D12DDI_QUERY_TYPE_TIMESTAMP:
      return 8;
   case D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS:
      return sizeof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS);
   case D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS1:
      return sizeof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS1);
   case D3D12DDI_QUERY_TYPE_0020_VIDEO_DECODE_STATISTICS:
      return sizeof(D3D12DDI_QUERY_DATA_VIDEO_DECODE_STATISTICS_0022);
   case D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM0:
   case D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM1:
   case D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM2:
   case D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM3:
      return sizeof(D3D12DDI_QUERY_DATA_SO_STATISTICS);
   default:
      return 0;
   }
}

#endif /* D3D12_QUERY_RULES_H */
