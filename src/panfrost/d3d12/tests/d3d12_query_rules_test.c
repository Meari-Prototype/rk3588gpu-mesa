/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 * 文档：D12-QRY-OCC
 */

/*
 * 查询规则头的单测（meson test，套件 d3d12，名称 D12-QRY-RSLV (rules)；框架约定
 * 见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 只 include d3d12_query_rules.h 逐值输入，用例与用例表逐行对应：
 *   - 对应表：7 种查询堆类型 × 12 种查询类型（0～8、10 与表外未定义值 9、11）逐个
 *     核对，遮挡堆收遮挡与二值遮挡、复制队列时间戳堆收时间戳、流输出统计堆收四种
 *     流、其余堆只收同名的那一种；表外堆类型与查询类型一律不可收。
 *   - 结果大小：遮挡、二值遮挡与时间戳 8，管线统计 88，管线统计 1 112，视频解码
 *     统计 32，流输出统计 16（两个 UINT64），表外取值 0。
 *   - 统计位：11 个位常量的位号、全开掩码的取值，管线统计 1 多的两位（任务与网格
 *     调用数）的位号与 13 位的全开掩码，网格图元生成查询的池类型取值，以及两个
 *     结果结构的字段偏移与大小（与 Vulkan 统计位的对应另由 d3d12_cmd_panvk.c 的
 *     编译期断言核对）。
 */

#include "d3d12_adapter.h"
#include "d3d12_query_rules.h"

#include <stddef.h>
#include <stdio.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 7 种查询堆类型（头文件里定义的全部取值，跳过 6）。 */
static const D3D12DDI_QUERY_HEAP_TYPE heap_types[] = {
   D3D12DDI_QUERY_HEAP_TYPE_OCCLUSION,
   D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP,
   D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS,
   D3D12DDI_QUERY_HEAP_TYPE_SO_STATISTICS,
   D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS,
   D3D12DDI_QUERY_HEAP_TYPE_0032_COPY_QUEUE_TIMESTAMP,
   D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1,
};

/* 12 种查询类型：0～8、10 是头文件里定义的值，9 与 11 是表外未定义值。 */
static const D3D12DDI_QUERY_TYPE query_types[] = {
   D3D12DDI_QUERY_TYPE_OCCLUSION,
   D3D12DDI_QUERY_TYPE_BINARY_OCCLUSION,
   D3D12DDI_QUERY_TYPE_TIMESTAMP,
   D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS,
   D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM0,
   D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM1,
   D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM2,
   D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM3,
   D3D12DDI_QUERY_TYPE_0020_VIDEO_DECODE_STATISTICS,
   D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS1,
   (D3D12DDI_QUERY_TYPE)9,
   (D3D12DDI_QUERY_TYPE)11,
};

/* 每种堆类型能收的查询类型的下标（query_types 的下标）。 */
static const int expected_accept[D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1 +
                                 1][sizeof(query_types) / sizeof(query_types[0])] = {
   /* OCCLUSION：遮挡 0 与二值遮挡 1。 */
   [D3D12DDI_QUERY_HEAP_TYPE_OCCLUSION] = { 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
   /* TIMESTAMP：时间戳 2。 */
   [D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP] = { 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
   /* PIPELINE_STATISTICS：管线统计 3。 */
   [D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS] =
      { 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0 },
   /* SO_STATISTICS：四种流 4～7。 */
   [D3D12DDI_QUERY_HEAP_TYPE_SO_STATISTICS] =
      { 0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 0, 0 },
   /* VIDEO_DECODE_STATISTICS：视频解码统计 8。 */
   [D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS] =
      { 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0 },
   /* COPY_QUEUE_TIMESTAMP：时间戳 2。 */
   [D3D12DDI_QUERY_HEAP_TYPE_0032_COPY_QUEUE_TIMESTAMP] =
      { 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
   /* PIPELINE_STATISTICS1：管线统计 1（10）。 */
   [D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1] =
      { 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0 },
};

/* 表外堆类型不能收任何查询类型。 */
static void
test_unknown_heaps(void)
{
   static const unsigned unknown[] = { 6, 8, 9, 0x80000000u, 0xFFFFFFFFu };
   unsigned i, j;

   for (i = 0; i < sizeof(unknown) / sizeof(unknown[0]); i++) {
      for (j = 0; j < sizeof(query_types) / sizeof(query_types[0]); j++) {
         CHECK(d3d12_query_type_matches_heap(
                  (D3D12DDI_QUERY_HEAP_TYPE)unknown[i], query_types[j]) == 0);
      }
   }
}

/* 对应表：7 × 12 逐个核对。 */
static void
test_matches(void)
{
   unsigned i, j;

   for (i = 0; i < sizeof(heap_types) / sizeof(heap_types[0]); i++) {
      for (j = 0; j < sizeof(query_types) / sizeof(query_types[0]); j++) {
         CHECK(d3d12_query_type_matches_heap(heap_types[i], query_types[j]) ==
               expected_accept[heap_types[i]][j]);
      }
   }

   /* 视频解码统计堆只配解码统计查询：配 TIMESTAMP 与几种统计查询都回假。 */
   CHECK(d3d12_query_type_matches_heap(
            D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS,
            D3D12DDI_QUERY_TYPE_0020_VIDEO_DECODE_STATISTICS) == 1);
   CHECK(d3d12_query_type_matches_heap(
            D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS,
            D3D12DDI_QUERY_TYPE_TIMESTAMP) == 0);
   CHECK(d3d12_query_type_matches_heap(
            D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS,
            D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS) == 0);
}

/* 结果大小：逐类型核对，另加表外的 9、11 与 0xFFFFFFFF。视频解码统计一项 32
 * 字节（D3D12DDI_QUERY_DATA_VIDEO_DECODE_STATISTICS_0022 的四个字段），流输出
 * 统计一项 16 字节（D3D12DDI_QUERY_DATA_SO_STATISTICS 的两个 UINT64）。 */
static void
test_result_size(void)
{
   CHECK(d3d12_query_result_size(D3D12DDI_QUERY_TYPE_OCCLUSION) == 8);
   CHECK(d3d12_query_result_size(D3D12DDI_QUERY_TYPE_BINARY_OCCLUSION) == 8);
   CHECK(d3d12_query_result_size(D3D12DDI_QUERY_TYPE_TIMESTAMP) == 8);
   CHECK(d3d12_query_result_size(D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS) == 88);
   CHECK(d3d12_query_result_size(D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM0) == 16);
   CHECK(d3d12_query_result_size(D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM1) == 16);
   CHECK(d3d12_query_result_size(D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM2) == 16);
   CHECK(d3d12_query_result_size(D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM3) == 16);
   CHECK(d3d12_query_result_size(
            D3D12DDI_QUERY_TYPE_0020_VIDEO_DECODE_STATISTICS) == 32);
   CHECK(d3d12_query_result_size(D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS1) == 112);
   CHECK(d3d12_query_result_size((D3D12DDI_QUERY_TYPE)9) == 0);
   CHECK(d3d12_query_result_size((D3D12DDI_QUERY_TYPE)11) == 0);
   CHECK(d3d12_query_result_size((D3D12DDI_QUERY_TYPE)0xFFFFFFFFu) == 0);
}

/* 统计位的位号、全开掩码与两个结构的字段次序、大小。 */
static void
test_statistics_bits(void)
{
   CHECK(D3D12_QUERY_STAT_INPUT_ASSEMBLY_VERTICES == (1u << 0));
   CHECK(D3D12_QUERY_STAT_INPUT_ASSEMBLY_PRIMITIVES == (1u << 1));
   CHECK(D3D12_QUERY_STAT_VERTEX_SHADER_INVOCATIONS == (1u << 2));
   CHECK(D3D12_QUERY_STAT_GEOMETRY_SHADER_INVOCATIONS == (1u << 3));
   CHECK(D3D12_QUERY_STAT_GEOMETRY_SHADER_PRIMITIVES == (1u << 4));
   CHECK(D3D12_QUERY_STAT_CLIPPING_INVOCATIONS == (1u << 5));
   CHECK(D3D12_QUERY_STAT_CLIPPING_PRIMITIVES == (1u << 6));
   CHECK(D3D12_QUERY_STAT_FRAGMENT_SHADER_INVOCATIONS == (1u << 7));
   CHECK(D3D12_QUERY_STAT_TESSELLATION_CONTROL_SHADER_PATCHES == (1u << 8));
   CHECK(D3D12_QUERY_STAT_TESSELLATION_EVALUATION_SHADER_INVOCATIONS ==
         (1u << 9));
   CHECK(D3D12_QUERY_STAT_COMPUTE_SHADER_INVOCATIONS == (1u << 10));
   CHECK(D3D12_QUERY_STAT_AS_INVOCATIONS == (1u << 11));
   CHECK(D3D12_QUERY_STAT_MS_INVOCATIONS == (1u << 12));
   CHECK(D3D12_QUERY_STAT_ALL == 0x7ffu);
   CHECK(D3D12_QUERY_STAT_ALL_MESH_SHADER == 0x1fffu);

   /* 网格图元生成查询的池类型取 Vulkan 的
    * VK_QUERY_TYPE_MESH_PRIMITIVES_GENERATED_EXT（include/vulkan/vulkan_core.h
    * 的同名标识符，1000328000）：前端把这个值原样交给后端表的 query_pool_create。 */
   CHECK(D3D12_QUERY_KIND_MESH_PRIMITIVES_GENERATED == 1000328000u);

   CHECK(sizeof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS) == 88);
   CHECK(sizeof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS1) == 112);
   CHECK(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS, IAVertices) == 0);
   CHECK(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS, IAPrimitives) == 8);
   CHECK(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS, VSInvocations) == 16);
   CHECK(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS, GSInvocations) == 24);
   CHECK(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS, GSPrimitives) == 32);
   CHECK(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS, CInvocations) == 40);
   CHECK(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS, CPrimitives) == 48);
   CHECK(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS, PSInvocations) == 56);
   CHECK(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS, HSInvocations) == 64);
   CHECK(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS, DSInvocations) == 72);
   CHECK(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS, CSInvocations) == 80);
   CHECK(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS1, ASInvocations) == 88);
   CHECK(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS1, MSInvocations) == 96);
   CHECK(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS1, MSPrimitives) == 104);
   /* 解析用的三个偏移常量与结构的字段偏移一致（解析按它们从两个池复制）。 */
   CHECK(D3D12_QUERY_STAT_AS_INVOCATIONS_OFFSET == 88u);
   CHECK(D3D12_QUERY_STAT_MS_INVOCATIONS_OFFSET == 96u);
   CHECK(D3D12_QUERY_STAT_MSPRIMITIVES_OFFSET == 104u);
   CHECK(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS1, ASInvocations) ==
         D3D12_QUERY_STAT_AS_INVOCATIONS_OFFSET);
   CHECK(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS1, MSInvocations) ==
         D3D12_QUERY_STAT_MS_INVOCATIONS_OFFSET);
   CHECK(offsetof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS1, MSPrimitives) ==
         D3D12_QUERY_STAT_MSPRIMITIVES_OFFSET);
}

int
main(void)
{
   test_matches();
   test_unknown_heaps();
   test_result_size();
   test_statistics_bits();

   printf("d3d12_query_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
