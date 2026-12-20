/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 构建后信息拷贝计划的主机单测（panvk_d3d12_rt_postbuild.h）。
 *
 * 用例取自开发板上 d3d12probe -rtas 的第一次构建：底层结构的目标在设备地址
 * 0x1fff80000，所在的堆缓冲 65536 字节、加速结构在堆里的偏移 0；内联构建后信息
 * 两项，压缩后大小写到目的缓冲的偏移 0，当前大小写到偏移 8。
 *
 * 核对三件事：
 *   - 四种类型各自的段数、每段的源偏移、目的偏移与字节数（工具可视化拷头部偏移
 *     104 的解码大小 8 字节，工具据此为解码结果分配缓冲）；
 *   - 源偏移是"加速结构在堆里的偏移 + 头部字段偏移"，落在堆缓冲之内；把设备
 *     地址当作源偏移的取法（0x1fff80000 + 字段偏移）不落在堆缓冲之内，
 *     vk_buffer_range 的断言 offset <= buffer->size 对它不成立；
 *   - 越界核对的边界：恰好贴着缓冲末尾通过，多一个字节不通过，偏移加字节数
 *     回绕时不通过。
 * 只测纯计算，不建设备。
 */
// 文档：D12-ADV-RT

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "panvk_d3d12_rt_postbuild.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                          \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                          \
         printf(__VA_ARGS__);                                                 \
         printf("\n");                                                        \
         failures++;                                                          \
      }                                                                       \
   } while (0)

/* 开发板上第一次构建的取值。 */
#define BOARD_AS_ADDRESS UINT64_C(0x1fff80000)
#define BOARD_HEAP_SIZE  UINT64_C(65536)

struct plan_case {
   unsigned info_type;
   uint64_t src_as_offset;
   uint64_t dst_offset;
   uint32_t region_count;
   struct panvk_d3d12_rt_postbuild_region regions[2];
   uint64_t fill_offset;
   uint64_t fill_size;
   uint64_t dst_size;
};

static const struct plan_case plan_cases[] = {
   /* 压缩后大小：头部偏移 32 的 8 字节。 */
   {PANVK_D3D12_RT_POSTBUILD_INFO_COMPACTED_SIZE, 0, 0, 1,
    {{32, 0, 8}}, 0, 0, 8},
   /* 当前大小：头部偏移 100 的 d3d12_current_size 4 字节拷到目的地低 4 字节，高 4
    * 字节填 0；目的地接在上一项之后。不读偏移 64 的 size（Vulkan 当前大小查询读
    * 它，带 ALLOW_COMPACTION 时是压缩后大小，不是 DXR 要求的预建大小）。 */
   {PANVK_D3D12_RT_POSTBUILD_INFO_CURRENT_SIZE, 0, 8, 1,
    {{100, 8, 4}}, 12, 4, 8},
   /* 工具可视化：头部偏移 104 的 tools_decoded_size 8 字节，不解码结构本体。 */
   {PANVK_D3D12_RT_POSTBUILD_INFO_TOOLS_VISUALIZATION, 0, 16, 1,
    {{104, 16, 8}}, 0, 0, 8},
   /* 序列化：头部偏移 40 与 88 各 8 字节，目的地连续 16 字节。 */
   {PANVK_D3D12_RT_POSTBUILD_INFO_SERIALIZATION, 0, 24, 2,
    {{40, 24, 8}, {88, 32, 8}}, 0, 0, 16},
   /* 加速结构不在堆的起点：源偏移带上它在堆里的偏移。 */
   {PANVK_D3D12_RT_POSTBUILD_INFO_COMPACTED_SIZE, 0x4000, 0x100, 1,
    {{0x4020, 0x100, 8}}, 0, 0, 8},
   {PANVK_D3D12_RT_POSTBUILD_INFO_CURRENT_SIZE, 0x4000, 0x100, 1,
    {{0x4064, 0x100, 4}}, 0x104, 4, 8},
   {PANVK_D3D12_RT_POSTBUILD_INFO_SERIALIZATION, 0x4000, 0x100, 2,
    {{0x4028, 0x100, 8}, {0x4058, 0x108, 8}}, 0, 0, 16},
};

static void
test_plans(void)
{
   for (unsigned i = 0; i < sizeof(plan_cases) / sizeof(plan_cases[0]); i++) {
      const struct plan_case *c = &plan_cases[i];
      struct panvk_d3d12_rt_postbuild_plan plan;

      CHECK(panvk_d3d12_rt_postbuild_plan(c->info_type, c->src_as_offset,
                                          c->dst_offset, &plan),
            "case %u: type %u is one of the four types", i, c->info_type);
      CHECK(plan.region_count == c->region_count,
            "case %u: region count %u, expected %u", i, plan.region_count,
            c->region_count);
      CHECK(plan.dst_offset == c->dst_offset && plan.dst_size == c->dst_size,
            "case %u: destination 0x%" PRIx64 "+%" PRIu64 ", expected 0x%"
            PRIx64 "+%" PRIu64, i, plan.dst_offset, plan.dst_size,
            c->dst_offset, c->dst_size);
      CHECK(plan.fill_offset == c->fill_offset && plan.fill_size == c->fill_size,
            "case %u: zero fill 0x%" PRIx64 "+%" PRIu64 ", expected 0x%" PRIx64
            "+%" PRIu64, i, plan.fill_offset, plan.fill_size, c->fill_offset,
            c->fill_size);
      for (uint32_t r = 0; r < c->region_count && r < plan.region_count; r++) {
         CHECK(plan.regions[r].src_offset == c->regions[r].src_offset &&
               plan.regions[r].dst_offset == c->regions[r].dst_offset &&
               plan.regions[r].size == c->regions[r].size,
               "case %u region %u: src 0x%" PRIx64 " dst 0x%" PRIx64 " size %"
               PRIu64 ", expected src 0x%" PRIx64 " dst 0x%" PRIx64 " size %"
               PRIu64, i, r, plan.regions[r].src_offset,
               plan.regions[r].dst_offset, plan.regions[r].size,
               c->regions[r].src_offset, c->regions[r].dst_offset,
               c->regions[r].size);
      }
   }
}

static void
test_unknown_type(void)
{
   struct panvk_d3d12_rt_postbuild_plan plan;

   CHECK(!panvk_d3d12_rt_postbuild_plan(4, 0, 0, &plan),
         "type 4 is outside the four types");
   CHECK(plan.region_count == 0 && plan.dst_size == 0 && plan.fill_size == 0,
         "a refused plan is cleared");
}

/* 开发板的取值：按堆内偏移的计划落在堆缓冲之内；把设备地址当作源偏移的取法
 * 不落在堆缓冲之内。 */
static void
test_board_values(void)
{
   static const unsigned types[] = {
      PANVK_D3D12_RT_POSTBUILD_INFO_COMPACTED_SIZE,
      PANVK_D3D12_RT_POSTBUILD_INFO_CURRENT_SIZE,
      PANVK_D3D12_RT_POSTBUILD_INFO_SERIALIZATION,
   };

   for (unsigned i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
      struct panvk_d3d12_rt_postbuild_plan plan;
      struct panvk_d3d12_rt_postbuild_plan by_address;

      CHECK(panvk_d3d12_rt_postbuild_plan(types[i], 0, 0, &plan),
            "type %u plans", types[i]);
      CHECK(panvk_d3d12_rt_postbuild_plan_fits(&plan, BOARD_HEAP_SIZE,
                                               BOARD_HEAP_SIZE),
            "type %u: the plan by heap offset stays inside the 65536-byte heap",
            types[i]);
      for (uint32_t r = 0; r < plan.region_count; r++) {
         CHECK(plan.regions[r].src_offset <= BOARD_HEAP_SIZE,
               "type %u region %u: src offset 0x%" PRIx64 " satisfies "
               "offset <= buffer->size", types[i], r,
               plan.regions[r].src_offset);
      }

      /* 设备地址当作偏移：0x1fff80000 加字段偏移，远在 65536 字节之外。 */
      CHECK(panvk_d3d12_rt_postbuild_plan(types[i], BOARD_AS_ADDRESS, 0,
                                          &by_address),
            "type %u plans", types[i]);
      CHECK(by_address.regions[0].src_offset > BOARD_HEAP_SIZE,
            "type %u: the device address used as an offset (0x%" PRIx64 ") is "
            "beyond the heap size", types[i],
            by_address.regions[0].src_offset);
      CHECK(!panvk_d3d12_rt_postbuild_plan_fits(&by_address, BOARD_HEAP_SIZE,
                                                BOARD_HEAP_SIZE),
            "type %u: the device address used as an offset is refused",
            types[i]);
   }
}

static void
test_fit_edges(void)
{
   struct panvk_d3d12_rt_postbuild_plan plan;

   /* 序列化读到头部偏移 88 + 8 = 96：加速结构贴着源缓冲末尾留 96 字节通过，
    * 留 95 字节不通过。 */
   CHECK(panvk_d3d12_rt_postbuild_plan(
            PANVK_D3D12_RT_POSTBUILD_INFO_SERIALIZATION, 1024 - 96, 0, &plan),
         "serialization plans");
   CHECK(panvk_d3d12_rt_postbuild_plan_fits(&plan, 1024, 16),
         "96 bytes of header left in the source buffer fit");
   CHECK(!panvk_d3d12_rt_postbuild_plan_fits(&plan, 1023, 16),
         "95 bytes of header left in the source buffer do not fit");
   CHECK(!panvk_d3d12_rt_postbuild_plan_fits(&plan, 1024, 15),
         "a 15-byte destination does not take the 16 bytes");

   /* 目的地贴着目的缓冲末尾。 */
   CHECK(panvk_d3d12_rt_postbuild_plan(
            PANVK_D3D12_RT_POSTBUILD_INFO_CURRENT_SIZE, 0, 4088, &plan),
         "current size plans");
   CHECK(panvk_d3d12_rt_postbuild_plan_fits(&plan, 4096, 4096),
         "the last 8 bytes of the destination buffer fit");
   CHECK(!panvk_d3d12_rt_postbuild_plan_fits(&plan, 4096, 4095),
         "one byte short does not fit");

   /* 工具可视化读头部偏移 104 的 8 字节：源缓冲要留到 112 字节，目的地 8 字节。 */
   CHECK(panvk_d3d12_rt_postbuild_plan(
            PANVK_D3D12_RT_POSTBUILD_INFO_TOOLS_VISUALIZATION, 1024 - 112, 0,
            &plan),
         "tools visualization plans");
   CHECK(panvk_d3d12_rt_postbuild_plan_fits(&plan, 1024, 8),
         "112 bytes of header left in the source buffer fit");
   CHECK(!panvk_d3d12_rt_postbuild_plan_fits(&plan, 1023, 8),
         "111 bytes of header left in the source buffer do not fit");
   CHECK(!panvk_d3d12_rt_postbuild_plan_fits(&plan, 1024, 7),
         "a 7-byte destination does not take the 8 bytes");

   /* 偏移加字节数回绕。 */
   CHECK(!panvk_d3d12_rt_range_fits(UINT64_MAX - 3, 8, UINT64_MAX),
         "an offset plus size that wraps does not fit");
   CHECK(panvk_d3d12_rt_range_fits(0, 0, 0), "an empty range fits");
   CHECK(!panvk_d3d12_rt_range_fits(1, 0, 0),
         "an offset beyond the buffer does not fit");
}

int
main(void)
{
   test_plans();
   test_unknown_type();
   test_board_values();
   test_fit_edges();

   if (failures) {
      printf("panvk_d3d12_rt_postbuild_test: %d failure(s)\n", failures);
      return 1;
   }
   printf("panvk_d3d12_rt_postbuild_test: OK\n");
   return 0;
}
