/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 复制查询结果（vkCmdCopyQueryPoolResults 的命令流路径）的主机单测。
 *
 * 核对 panvk_query_copy.h 的三项纯计算：
 * - 一条结果的布局：字宽、可用位的偏移与宽度、要不要读与写可用位、结果值是否只在
 *   可用时写。四个结果标志位的 16 种组合（含全 0）各算一遍，按规范独立核对。
 * - 按布局写出的目标缓冲：用与命令流相同的步骤在主机内存里写一遍，与按规范直接
 *   写出的缓冲逐字节比较；目标缓冲先填 0xff，没写到的字节必须保持 0xff。
 * - 一批搬几条：写目标缓冲的偏移不超过 STORE_MULTIPLE 的 16 位有符号偏移。
 *
 * 一致性测试的形状取自 vulkan-cts-1.4.4.2 的 vktQueryPoolStatisticsTests.cpp：
 * reset_before_copy 一支先复位再复制，标志位为 64 位加可用位，每条 16 字节，目标
 * 偏移 0 或 16，步长 16 或 0，期望可用位整个 64 位字为 0；multiple_queries 一支
 * 每条 3 个计数器加可用位（32 字节），部分结果的用例复制 2 条、第 2 条从未开始。
 * 这里不建设备、不发命令。
 */
// 文档：VK-GTS-STATS、VID-VKV-ENC

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vulkan/vulkan.h>

#include "util/macros.h"

#include "genxml/cs_builder.h"

#include "csf/panvk_cmd_buffer.h"
#include "csf/panvk_cmd_query_ts.h"
#include "panvk_query_copy.h"
#include "panvk_query_pool.h"

#include "panvk_cs_eval.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 复制路径的暂存寄存器个数，与 panvk_copy_query_results 的 scratch_regs 相同。 */
#define COPY_SCRATCH_REGS 11

#define MAX_RESULTS 11
#define DST_SIZE    1024

static void
put_word(uint8_t *dst, bool is64, uint64_t value)
{
   if (is64) {
      memcpy(dst, &value, sizeof(value));
   } else {
      uint32_t v32 = (uint32_t)value;
      memcpy(dst, &v32, sizeof(v32));
   }
}

/* 按布局写目标缓冲，步骤与命令流相同：先读可用位，按 values_if_available 决定写
 * 不写结果值，可用位按字宽写，64 位时高 32 位为 0。 */
static void
copy_by_layout(const struct panvk_query_copy_layout *l, uint32_t result_count,
               const uint64_t *reports, const uint32_t *avail,
               uint32_t query_count, uint8_t *dst, uint64_t stride)
{
   const bool is64 = l->word_regs == 2;

   for (uint32_t q = 0; q < query_count; q++) {
      uint8_t *d = dst + q * stride;
      const uint32_t a = l->load_avail ? avail[q] : 0;

      if (l->zero_if_unavailable) {
         for (uint32_t j = 0; j < result_count; j++)
            put_word(d + j * l->word_regs * 4, is64,
                     a != 0 ? reports[q * result_count + j] : 0);
      } else if (!l->values_if_available || a != 0) {
         for (uint32_t j = 0; j < result_count; j++)
            put_word(d + j * l->word_regs * 4, is64,
                     reports[q * result_count + j]);
      }

      if (l->store_avail)
         put_word(d + l->avail_offset, is64, a);
   }
}

/* 按规范直接写目标缓冲。avail[q] 非 0 表示可用；带等待位时调用方只给可用的
 * 查询（驱动先等到可用）。 */
static void
copy_by_spec(VkQueryResultFlags flags, uint32_t result_count,
             const uint64_t *reports, const uint32_t *avail,
             uint32_t query_count, uint8_t *dst, uint64_t stride)
{
   const bool is64 = flags & VK_QUERY_RESULT_64_BIT;
   const uint32_t word = is64 ? 8 : 4;

   for (uint32_t q = 0; q < query_count; q++) {
      uint8_t *d = dst + q * stride;
      const bool available = avail[q] != 0;

      if (available || (flags & VK_QUERY_RESULT_PARTIAL_BIT) ||
          (flags & VK_QUERY_RESULT_WAIT_BIT)) {
         for (uint32_t j = 0; j < result_count; j++)
            put_word(d + j * word, is64, reports[q * result_count + j]);
      }

      if (flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT)
         put_word(d + result_count * word, is64, available ? 1 : 0);
   }
}

static void
test_layout_all_flags(void)
{
   static const uint32_t result_counts[] = {1, 2, 3, 5, 11};

   for (uint32_t flags = 0; flags < 16; flags++) {
      for (unsigned c = 0; c < sizeof(result_counts) / sizeof(result_counts[0]);
           c++) {
         const uint32_t n = result_counts[c];
         const struct panvk_query_copy_layout l =
            panvk_query_copy_layout_get(flags, n, false);
         const bool is64 = flags & VK_QUERY_RESULT_64_BIT;
         const bool wait = flags & VK_QUERY_RESULT_WAIT_BIT;
         const bool with_avail = flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;
         const bool partial = flags & VK_QUERY_RESULT_PARTIAL_BIT;
         const uint32_t word_regs = is64 ? 2 : 1;

         CHECK(l.word_regs == word_regs, "flags 0x%x n %u word_regs %u", flags,
               n, l.word_regs);
         CHECK(l.value_regs == n * word_regs, "flags 0x%x n %u value_regs %u",
               flags, n, l.value_regs);
         CHECK(l.avail_offset == n * (is64 ? 8u : 4u),
               "flags 0x%x n %u avail_offset %u", flags, n, l.avail_offset);
         CHECK(l.store_avail == with_avail, "flags 0x%x n %u store_avail %d",
               flags, n, l.store_avail);
         CHECK(l.values_if_available == (!wait && !partial),
               "flags 0x%x n %u values_if_available %d", flags, n,
               l.values_if_available);
         CHECK(l.load_avail == (with_avail || (!wait && !partial)),
               "flags 0x%x n %u load_avail %d", flags, n, l.load_avail);
         CHECK(l.regs_per_query ==
                  (n + (l.load_avail ? 1u : 0u)) * word_regs,
               "flags 0x%x n %u regs_per_query %u", flags, n, l.regs_per_query);
      }
   }
}

/* 16 种标志位 × 结果个数 × 可用与否，按布局写与按规范写逐字节相同。 */
static void
test_copy_matches_spec(void)
{
   static const uint32_t result_counts[] = {1, 3, 11};
   static const uint32_t avail_sets[][2] = {{0, 0}, {1, 1}, {1, 0}, {0, 1}};

   for (uint32_t flags = 0; flags < 16; flags++) {
      for (unsigned c = 0; c < 3; c++) {
         for (unsigned s = 0; s < 4; s++) {
            const uint32_t n = result_counts[c];
            const uint32_t stride = 128;
            uint64_t reports[2 * MAX_RESULTS];
            uint32_t avail[2] = {avail_sets[s][0], avail_sets[s][1]};
            uint8_t got[DST_SIZE], want[DST_SIZE];

            /* 带等待位时驱动先等到可用，不会遇到不可用的查询。 */
            if ((flags & VK_QUERY_RESULT_WAIT_BIT) && (!avail[0] || !avail[1]))
               continue;

            for (uint32_t i = 0; i < 2 * n; i++)
               reports[i] = 0x100000000ull * (i + 1) + 7 * (i + 1);

            const struct panvk_query_copy_layout l =
               panvk_query_copy_layout_get(flags, n, false);

            memset(got, 0xff, sizeof(got));
            memset(want, 0xff, sizeof(want));
            copy_by_layout(&l, n, reports, avail, 2, got, stride);
            copy_by_spec(flags, n, reports, avail, 2, want, stride);

            CHECK(memcmp(got, want, sizeof(got)) == 0,
                  "flags 0x%x n %u avail %u,%u: buffer differs from spec",
                  flags, n, avail[0], avail[1]);
         }
      }
   }
}

static bool
all_bytes(const uint8_t *p, size_t size, uint8_t value)
{
   for (size_t i = 0; i < size; i++) {
      if (p[i] != value)
         return false;
   }
   return true;
}

/* reset_before_copy：复位后不带等待位复制一条，可用位为 0。CTS 的标志位是
 * VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT，每条 16 字节
 * （值、可用位各 8 字节），目标缓冲先填 0xff；带目标偏移的用例偏移为 16，
 * 步长为 0 的用例步长为 0。期望：可用位整个 64 位字为 0；结果值不写；偏移
 * 之前的 16 字节保持 0xff。 */
static void
test_reset_before_copy_shape(void)
{
   const VkQueryResultFlags flags =
      VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;
   const uint64_t strides[] = {16, 0};
   const uint32_t dst_offsets[] = {0, 16};

   for (unsigned s = 0; s < 2; s++) {
      for (unsigned o = 0; o < 2; o++) {
         const struct panvk_query_copy_layout l =
            panvk_query_copy_layout_get(flags, 1, false);
         const uint64_t reports[1] = {0};
         const uint32_t avail[1] = {0};
         uint8_t dst[64];
         uint64_t avail_word;

         memset(dst, 0xff, sizeof(dst));
         copy_by_layout(&l, 1, reports, avail, 1, dst + dst_offsets[o],
                        strides[s]);

         memcpy(&avail_word, dst + dst_offsets[o] + 8, sizeof(avail_word));
         CHECK(avail_word == 0,
               "reset_before_copy stride %" PRIu64 " offset %u: availability "
               "0x%016" PRIx64,
               strides[s], dst_offsets[o], avail_word);
         CHECK(all_bytes(dst, dst_offsets[o], 0xff),
               "reset_before_copy offset %u: bytes before dstOffset changed",
               dst_offsets[o]);
         CHECK(all_bytes(dst + dst_offsets[o], 8, 0xff),
               "reset_before_copy offset %u: value written for unavailable "
               "query",
               dst_offsets[o]);
      }
   }
}

/* multiple_queries 的三条失败用例。每条结果 3 个计数器加可用位，共 32 字节，目标
 * 缓冲先填 0xff，CTS 把每条最后一个 64 位字当可用位读。
 * - input_assembly_vertex_fragment_cmdcopy_dstoffset_stride_zero：64 位加可用位，
 *   1 条，步长 0，目标偏移 32。
 * - input_assembly_vertex_fragment_partial_cmdcopy 与
 *   input_assembly_vertex_partial_cmdcopy_dstoffset：64 位、可用位加部分结果，
 *   2 条，步长 32，第 2 条复位后从未开始（不可用，报告为 0）。
 * 计数器的取值用 CTS 期望范围里的数（输入装配顶点 16、图元 5、片元调用 2016）。
 */
static void
test_multiple_queries_shapes(void)
{
   const uint64_t reports[6] = {16, 5, 2016, 0, 0, 0};

   /* 不带等待位、不可用：可用位整个字为 0，结果值不写。 */
   {
      const VkQueryResultFlags flags =
         VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;
      const struct panvk_query_copy_layout l =
         panvk_query_copy_layout_get(flags, 3, false);
      const uint32_t avail[1] = {0};
      uint8_t dst[64];
      uint64_t avail_word;

      memset(dst, 0xff, sizeof(dst));
      copy_by_layout(&l, 3, reports, avail, 1, dst + 32, 0);
      memcpy(&avail_word, dst + 32 + 24, sizeof(avail_word));

      CHECK(avail_word == 0, "stride_zero: availability 0x%016" PRIx64,
            avail_word);
      CHECK(all_bytes(dst, 32 + 24, 0xff),
            "stride_zero: bytes before availability changed");
   }

   /* 同一形状、已可用：三个计数器照写，可用位为 1。 */
   {
      const VkQueryResultFlags flags =
         VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;
      const struct panvk_query_copy_layout l =
         panvk_query_copy_layout_get(flags, 3, false);
      const uint32_t avail[1] = {1};
      uint64_t dst[4];

      memset(dst, 0xff, sizeof(dst));
      copy_by_layout(&l, 3, reports, avail, 1, (uint8_t *)dst, 0);
      CHECK(dst[0] == 16 && dst[1] == 5 && dst[2] == 2016 && dst[3] == 1,
            "stride_zero available: %" PRIu64 " %" PRIu64 " %" PRIu64
            " %" PRIu64,
            dst[0], dst[1], dst[2], dst[3]);
   }

   /* 部分结果，2 条：第 2 条写报告里的 0 与可用位 0，整个 64 位字为 0。 */
   {
      const VkQueryResultFlags flags = VK_QUERY_RESULT_64_BIT |
                                       VK_QUERY_RESULT_WITH_AVAILABILITY_BIT |
                                       VK_QUERY_RESULT_PARTIAL_BIT;
      const struct panvk_query_copy_layout l =
         panvk_query_copy_layout_get(flags, 3, false);
      const uint32_t avail[2] = {1, 0};
      uint64_t dst[12];

      memset(dst, 0xff, sizeof(dst));
      /* 带目标偏移的用例偏移为一条结果（32 字节）。 */
      copy_by_layout(&l, 3, reports, avail, 2, (uint8_t *)&dst[4], 32);

      CHECK(all_bytes((const uint8_t *)dst, 32, 0xff),
            "partial dstoffset: bytes before dstOffset changed");
      CHECK(dst[4] == 16 && dst[5] == 5 && dst[6] == 2016 && dst[7] == 1,
            "partial query 0: %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64,
            dst[4], dst[5], dst[6], dst[7]);
      CHECK(dst[8] == 0 && dst[9] == 0 && dst[10] == 0 && dst[11] == 0,
            "partial query 1: %" PRIx64 " %" PRIx64 " %" PRIx64 " %" PRIx64,
            dst[8], dst[9], dst[10], dst[11]);
   }
}

/* 一批搬几条：每种标志位、结果个数与步长，最后一条的偏移不超过 32767，且再多
 * 一条就会超出（或已到暂存寄存器的上限）。步长 4096、32 位、带等待位不带可用位
 * 时每条 1 个寄存器：按 (1 << 15) / stride + 1 算是 9 条，第 9 条的偏移 32768
 * 超出 16 位有符号数，这里必须是 8 条。 */
static void
test_queries_per_batch(void)
{
   static const uint64_t strides[] = {0,    4,    8,    16,    24,    32,
                                      48,   88,   96,   4096,  8192,  10000,
                                      16384, 32767, 32768, 65536, 1u << 20};

   for (uint32_t flags = 0; flags < 16; flags++) {
      for (uint32_t n = 1; n <= MAX_RESULTS; n++) {
         const struct panvk_query_copy_layout l =
            panvk_query_copy_layout_get(flags, n, false);
         const uint32_t reg_limit = COPY_SCRATCH_REGS / l.regs_per_query;
         const uint32_t extra =
            (l.values_if_available && l.store_avail) ? l.avail_offset : 0;

         for (unsigned s = 0; s < sizeof(strides) / sizeof(strides[0]); s++) {
            const uint64_t stride = strides[s];
            const uint32_t count =
               panvk_query_copy_queries_per_batch(&l, COPY_SCRATCH_REGS, stride);

            CHECK(count <= reg_limit,
                  "flags 0x%x n %u stride %" PRIu64 ": %u over reg limit %u",
                  flags, n, stride, count, reg_limit);

            if (reg_limit == 0) {
               CHECK(count == 0, "flags 0x%x n %u: %u, expected 0", flags, n,
                     count);
               continue;
            }

            CHECK(count >= 1, "flags 0x%x n %u stride %" PRIu64 ": count 0",
                  flags, n, stride);
            CHECK((count - 1) * stride + extra <=
                     PANVK_QUERY_COPY_MAX_STORE_OFFSET,
                  "flags 0x%x n %u stride %" PRIu64 ": %u queries reach "
                  "offset %" PRIu64,
                  flags, n, stride, count, (count - 1) * stride + extra);
            CHECK(count == reg_limit ||
                     count * stride + extra > PANVK_QUERY_COPY_MAX_STORE_OFFSET,
                  "flags 0x%x n %u stride %" PRIu64 ": %u queries, one more "
                  "would still fit",
                  flags, n, stride, count);
         }
      }
   }

   const struct panvk_query_copy_layout wait32 =
      panvk_query_copy_layout_get(VK_QUERY_RESULT_WAIT_BIT, 1, false);
   CHECK(wait32.regs_per_query == 1, "wait32 regs_per_query %u",
         wait32.regs_per_query);
   CHECK(panvk_query_copy_queries_per_batch(&wait32, COPY_SCRATCH_REGS, 4096) ==
            8,
         "stride 4096: %u queries",
         panvk_query_copy_queries_per_batch(&wait32, COPY_SCRATCH_REGS, 4096));
}

/* 结果状态另存一条报告时的布局（编码反馈查询带
 * WITH_STATUS），以及结果个数为 0 的布局。
 *
 * 状态槽与可用位同槽：结果值 count 个，状态接在后面。带 WITH_STATUS 时规范要求
 * 查询已可用（08752），因此不读可用位、结果值与状态一律写。结果个数为 0 时没有值
 * （value_regs 与 avail_offset 都是 0），槽 0 就是状态或可用位。
 * WITH_STATUS 与 WITH_AVAILABILITY 同用（09443 不许）时按可用位处理，与主机读取的
 * 次序一致。结果个数 0、又没有可用位与状态可写时 regs_per_query 为 0，一批也搬
 * 不了。 */
static void
test_status_word_and_zero_values(void)
{
   static const uint32_t counts[] = {0, 1, 2, 3};

   for (unsigned c = 0; c < ARRAY_SIZE(counts); c++) {
      for (unsigned bits64 = 0; bits64 < 2; bits64++) {
         const uint32_t n = counts[c];
         const uint32_t word = bits64 ? 8u : 4u;
         const VkQueryResultFlags flags =
            VK_QUERY_RESULT_WITH_STATUS_BIT_KHR |
            (bits64 ? VK_QUERY_RESULT_64_BIT : 0);
         const struct panvk_query_copy_layout l =
            panvk_query_copy_layout_get(flags, n, true);

         CHECK(l.store_status, "n %u 64-bit %u: store_status is false", n,
               bits64);
         CHECK(!l.store_avail, "n %u 64-bit %u: store_avail is true", n, bits64);
         CHECK(!l.load_avail, "n %u 64-bit %u: load_avail is true", n, bits64);
         CHECK(!l.values_if_available,
               "n %u 64-bit %u: values_if_available is true", n, bits64);
         CHECK(l.value_regs == n * (bits64 ? 2u : 1u),
               "n %u 64-bit %u: value_regs %u", n, bits64, l.value_regs);
         CHECK(l.avail_offset == n * word,
               "n %u 64-bit %u: status offset %u, want %u", n, bits64,
               l.avail_offset, n * word);
         CHECK(l.regs_per_query == (n + 1) * (bits64 ? 2u : 1u),
               "n %u 64-bit %u: regs_per_query %u", n, bits64,
               l.regs_per_query);
      }
   }

   /* 结果个数 0、只带可用位：槽 0 是可用位。 */
   {
      const struct panvk_query_copy_layout l = panvk_query_copy_layout_get(
         VK_QUERY_RESULT_WITH_AVAILABILITY_BIT, 0, false);

      CHECK(l.value_regs == 0 && l.avail_offset == 0,
            "n 0 avail: value_regs %u, offset %u", l.value_regs,
            l.avail_offset);
      CHECK(l.load_avail && l.store_avail && l.values_if_available,
            "n 0 avail: load %d store %d values_if_available %d", l.load_avail,
            l.store_avail, l.values_if_available);
      CHECK(l.regs_per_query == 1, "n 0 avail: regs_per_query %u",
            l.regs_per_query);
   }

   /* 结果个数 0、不带任何标志：结果值（没有）按可用位决定写不写，可用位不写。 */
   {
      const struct panvk_query_copy_layout l =
         panvk_query_copy_layout_get(0, 0, false);

      CHECK(l.regs_per_query == 1 && l.load_avail && !l.store_avail,
            "n 0 flags 0: regs %u load %d store %d", l.regs_per_query,
            l.load_avail, l.store_avail);
   }

   /* 结果个数 0、只有等待位或部分结果位：一个寄存器也不用，一批搬 0 条（不能除以
    * 0）。 */
   {
      const struct panvk_query_copy_layout wait =
         panvk_query_copy_layout_get(VK_QUERY_RESULT_WAIT_BIT, 0, false);
      const struct panvk_query_copy_layout partial =
         panvk_query_copy_layout_get(VK_QUERY_RESULT_PARTIAL_BIT, 0, false);

      CHECK(wait.regs_per_query == 0 && partial.regs_per_query == 0,
            "n 0 wait/partial: regs %u %u", wait.regs_per_query,
            partial.regs_per_query);
      CHECK(panvk_query_copy_queries_per_batch(&wait, COPY_SCRATCH_REGS, 4) == 0,
            "n 0 wait: the batch is not empty");
      CHECK(panvk_query_copy_queries_per_batch(&partial, COPY_SCRATCH_REGS, 0) ==
               0,
            "n 0 partial: the batch is not empty");
   }

   /* 09443 不许同用：同用时按可用位处理，状态槽让给可用位。 */
   {
      const struct panvk_query_copy_layout l = panvk_query_copy_layout_get(
         VK_QUERY_RESULT_WITH_STATUS_BIT_KHR |
            VK_QUERY_RESULT_WITH_AVAILABILITY_BIT, 2, true);

      CHECK(!l.store_status && l.store_avail,
            "status+availability: store_status %d, store_avail %d",
            l.store_status, l.store_avail);
      CHECK(l.avail_offset == 8, "status+availability: offset %u",
            l.avail_offset);
   }
}

/* rk3588gpu-win：结果状态查询（RESULT_STATUS_ONLY_KHR）带 WITH_STATUS 时的
 * 拷贝语义，与 GetQueryPoolResults 对齐：状态字就是唯一的结果值，可用时写报告
 * 里的状态、不可用时写 NOT_READY（0），不保留目标缓冲原值；其后字节一个不动。 */
static void
test_result_status_only_status_word(void)
{
   for (unsigned bits64 = 0; bits64 < 2; bits64++) {
      const VkQueryResultFlags base = bits64 ? VK_QUERY_RESULT_64_BIT : 0;
      const VkQueryResultFlags with_status =
         VK_QUERY_RESULT_WITH_STATUS_BIT_KHR | base;
      const uint32_t word = bits64 ? 8u : 4u;
      const struct panvk_query_copy_layout l =
         panvk_query_copy_layout_get_ex(with_status, 1, false, true);
      uint64_t reports[1];
      uint32_t avail[1];
      uint8_t dst[32];

      CHECK(!l.store_status, "result-status 64-bit %u: store_status is true",
            bits64);
      CHECK(!l.store_avail,
            "result-status 64-bit %u: store_avail is true", bits64);
      CHECK(l.load_avail, "result-status 64-bit %u: load_avail is false",
            bits64);
      CHECK(l.values_if_available,
            "result-status 64-bit %u: values_if_available is false", bits64);
      CHECK(l.zero_if_unavailable,
            "result-status 64-bit %u: zero_if_unavailable is false", bits64);
      CHECK(l.value_regs == (bits64 ? 2u : 1u),
            "result-status 64-bit %u: value_regs %u", bits64, l.value_regs);
      CHECK(l.avail_offset == word,
            "result-status 64-bit %u: offset %u, want %u", bits64,
            l.avail_offset, word);
      CHECK(l.regs_per_query == (bits64 ? 4u : 2u),
            "result-status 64-bit %u: regs_per_query %u", bits64,
            l.regs_per_query);

      /* 未就绪（报告里留旧 ERROR 的 -1）：写 NOT_READY（0），不是 -1 也不是放
       * 任目标缓冲原值 0xff。 */
      reports[0] = UINT64_MAX;
      avail[0] = 0;
      memset(dst, 0xff, sizeof(dst));
      copy_by_layout(&l, 1, reports, avail, 1, dst, 16);
      {
         uint64_t got64 = 0;
         uint32_t got32 = 0;

         if (bits64) {
            memcpy(&got64, dst, sizeof(got64));
            CHECK(got64 == 0,
                  "result-status 64-bit unavailable: word 0x%" PRIx64
                  ", want NOT_READY (0)", got64);
         } else {
            memcpy(&got32, dst, sizeof(got32));
            CHECK(got32 == 0,
                  "result-status 32-bit unavailable: word 0x%x, want "
                  "NOT_READY (0)", got32);
         }
      }
      CHECK(all_bytes(dst + word, sizeof(dst) - word, 0xff),
            "result-status 64-bit %u unavailable: bytes after the status "
            "changed", bits64);

      /* 已就绪：照写报告里的状态（ERROR 为 -1 的符号扩展形式）。 */
      reports[0] = UINT64_MAX;
      avail[0] = 1;
      memset(dst, 0xff, sizeof(dst));
      copy_by_layout(&l, 1, reports, avail, 1, dst, 16);
      if (bits64) {
         uint64_t got64 = 0;

         memcpy(&got64, dst, sizeof(got64));
         CHECK(got64 == UINT64_MAX,
               "result-status 64-bit available: word 0x%" PRIx64
               ", want -1", got64);
      } else {
         uint32_t got32 = 0;

         memcpy(&got32, dst, sizeof(got32));
         CHECK(got32 == 0xffffffffu,
               "result-status 32-bit available: word 0x%x, want 0xffffffff",
               got32);
      }
      CHECK(all_bytes(dst + word, sizeof(dst) - word, 0xff),
            "result-status 64-bit %u available: bytes after the status "
            "changed", bits64);

      /* 带 PARTIAL 的未就绪查询同样写 0（与 GetQueryPoolResults 一致）。 */
      {
         const struct panvk_query_copy_layout lp =
            panvk_query_copy_layout_get_ex(
               with_status | VK_QUERY_RESULT_PARTIAL_BIT, 1, false, true);

         CHECK(lp.zero_if_unavailable && lp.values_if_available &&
                  lp.load_avail,
               "result-status 64-bit %u PARTIAL: zero %d values %d load %d",
               bits64, lp.zero_if_unavailable, lp.values_if_available,
               lp.load_avail);
         reports[0] = 0x123456789abcdefull;
         avail[0] = 0;
         memset(dst, 0xff, sizeof(dst));
         copy_by_layout(&lp, 1, reports, avail, 1, dst, 16);
         {
            uint64_t got64 = 0;
            uint32_t got32 = 0;

            if (bits64) {
               memcpy(&got64, dst, sizeof(got64));
               CHECK(got64 == 0,
                     "result-status PARTIAL unavailable 64-bit: word 0x%" PRIx64,
                     got64);
            } else {
               memcpy(&got32, dst, sizeof(got32));
               CHECK(got32 == 0,
                     "result-status PARTIAL unavailable 32-bit: word 0x%x",
                     got32);
            }
         }
      }

      /* 不带 WITH_STATUS（应用违反使用要求）保持旧语义：未就绪不写。 */
      {
         const struct panvk_query_copy_layout ln =
            panvk_query_copy_layout_get_ex(base, 1, false, true);

         CHECK(!ln.zero_if_unavailable,
               "result-status 64-bit %u without WITH_STATUS: zero flag set",
               bits64);
         reports[0] = 7u;
         avail[0] = 0;
         memset(dst, 0xff, sizeof(dst));
         copy_by_layout(&ln, 1, reports, avail, 1, dst, 16);
         CHECK(all_bytes(dst, sizeof(dst), 0xff),
               "result-status 64-bit %u without WITH_STATUS: unavailable query "
               "touched the destination", bits64);
      }

      /* WITH_STATUS 与 WITH_AVAILABILITY 同用（09443 非法）：状态仍写 0 号槽，
       * 可用位写 1 号槽。 */
      {
         const struct panvk_query_copy_layout lb =
            panvk_query_copy_layout_get_ex(
               with_status | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT, 1, false,
               true);

         CHECK(lb.zero_if_unavailable && lb.store_avail && !lb.store_status &&
                  lb.load_avail && lb.values_if_available,
               "result-status 64-bit %u both flags: layout mismatch", bits64);
         reports[0] = 3u;
         avail[0] = 0;
         memset(dst, 0xff, sizeof(dst));
         copy_by_layout(&lb, 1, reports, avail, 1, dst, 16);
         CHECK(all_bytes(dst, 2 * word, 0x00) &&
                  all_bytes(dst + 2 * word, sizeof(dst) - 2 * word, 0xff),
               "result-status both flags unavailable 64-bit %u: status must be "
               "0 and availability 0", bits64);
      }
   }

   /* 非结果状态查询的布局不受影响（编码反馈带 WITH_STATUS：store_status）。 */
   {
      const struct panvk_query_copy_layout l =
         panvk_query_copy_layout_get(VK_QUERY_RESULT_WITH_STATUS_BIT_KHR, 1,
                                     true);

      CHECK(!l.zero_if_unavailable &&
               !l.values_if_available && !l.load_avail && l.store_status,
            "status-only flag leaked into the regular layout: zero %d values %d "
            "load %d status %d", l.zero_if_unavailable, l.values_if_available,
            l.load_avail, l.store_status);
   }
}

/* 时间戳结果复制读哪些报告槽（与 panvk_query_pool.cl 的结果合成口径相同）：
 * 中间缓冲只搬读过/写过的子队列槽，合成按 ts_info 的 sq_mask 取最小/最大。
 * 纯计算只读 COMPUTE 槽（sq_mask 只有计算位），VT/FRAG 槽留在中间缓冲里的垃圾
 * 不能影响结果；图形帧 VT|COMP/FRAG|COMP 的两个槽都参与，结果无回归。 */
static uint64_t
timestamp_result(const uint64_t *slots, uint32_t sq_mask, bool max_op)
{
   uint64_t result = max_op ? 0 : UINT64_MAX;

   for (uint32_t i = 0; i < 3; i++) {
      if (!(sq_mask & (1u << i)) || slots[i] == 0)
         continue;
      if (max_op)
         result = slots[i] > result ? slots[i] : result;
      else
         result = slots[i] < result ? slots[i] : result;
   }

   if (!max_op && result == UINT64_MAX)
      result = 0;

   return result;
}

static void
test_timestamp_copy_reads_only_written_slots(void)
{
   const uint32_t vt_bit = 1u << 0;
   const uint32_t frag_bit = 1u << 1;
   const uint32_t comp_bit = 1u << 2;

   /* 纯计算：只搬 COMPUTE 槽。VT/FRAG 报告槽没被搬进中间缓冲，留任意垃圾。 */
   uint64_t pure_slots[3] = {0xdeadbeefdeadbeefull, 0x1122334455667788ull,
                             0x1000ull};
   uint64_t pure_min_slots[3] = {pure_slots[0], pure_slots[1], pure_slots[2]};

   CHECK(timestamp_result(pure_min_slots, comp_bit, false) == 0x1000ull,
         "timestamp copy/compute-only: result 0x%llx must come from the COMPUTE "
         "slot only",
         (unsigned long long)timestamp_result(pure_min_slots, comp_bit, false));
   CHECK(timestamp_result(pure_min_slots, comp_bit, true) == 0x1000ull,
         "timestamp copy/compute-only: max op must also ignore VT/FRAG garbage");

   /* 图形帧 TOP：VT|COMP，最小值取两槽较小者（FRAG 不在掩码内）。 */
   uint64_t top_slots[3] = {0x3000ull, 0x1ull, 0x2000ull};
   CHECK(timestamp_result(top_slots, vt_bit | comp_bit, false) == 0x2000ull,
         "timestamp copy/graphics TOP VT|COMP: min 0x%llx, want 0x2000",
         (unsigned long long)timestamp_result(top_slots, vt_bit | comp_bit,
                                              false));
   /* 图形帧 BOTTOM：FRAG|COMP，最大值取两槽较大者（VT 不在掩码内）。 */
   uint64_t bottom_slots[3] = {0x9999ull, 0x5000ull, 0x4000ull};
   CHECK(timestamp_result(bottom_slots, frag_bit | comp_bit, true) == 0x5000ull,
         "timestamp copy/graphics BOTTOM FRAG|COMP: max 0x%llx, want 0x5000",
         (unsigned long long)timestamp_result(bottom_slots,
                                              frag_bit | comp_bit, true));

   /* 未写的槽为 0（纯计算清零/图形槽）时结果按 0 处理，与旧行为一致。 */
   uint64_t zero_slots[3] = {0, 0, 0x1000ull};
   CHECK(timestamp_result(zero_slots, comp_bit, false) == 0x1000ull &&
            timestamp_result(zero_slots, comp_bit, true) == 0x1000ull,
         "timestamp copy: zero/empty slots must not override the written slot");
}

/* Drive the real production slot emitter used by
 * panvk_copy_timestamp_query_results: a pure compute cmdbuf copies all four
 * report slots (VT/FRAG/COMPUTE/ts_info) on COMPUTE while leaving VT/FRAG
 * streams empty; the intermediate buffer bytes past the 32-byte report stay
 * untouched and the runtime ts_info mask selects the result. */
void panvk_per_arch(cmd_copy_timestamp_report_slots_for_test)(
   struct panvk_cmd_buffer *cmd, struct panvk_query_pool *pool,
   uint32_t first_query, uint32_t query_count, uint64_t intermediate_addr);

#define COPY_CODE_WORDS 2048
#define COPY_REPORT_ADDR 0x4000u
#define COPY_INTER_ADDR 0x5000u
#define COPY_QUERY_STRIDE 64u
#define COPY_REPORT_BYTES (COPY_QUERY_STRIDE * 2u)

struct copy_fake {
   struct panvk_cmd_buffer *c;
   struct u_trace_context utctx;
   uint64_t code[PANVK_SUBQUEUE_COUNT][COPY_CODE_WORDS];
   struct panvk_priv_bo report_bo;
   struct panvk_query_pool pool;
};

static struct copy_fake *
copy_fake_create_level(VkCommandBufferLevel level, bool gfx_nonempty,
                       uint32_t query_count)
{
   struct copy_fake *f = calloc(1, sizeof(*f));

   f->c = calloc(1, sizeof(*f->c));
   f->c->vk.level = level;
   f->c->vk.base.type = VK_OBJECT_TYPE_COMMAND_BUFFER;
   f->c->state.has_gfx_work = gfx_nonempty;

   const struct cs_builder_conf conf = {
      .nr_registers = 96,
      .nr_kernel_registers = 4,
      .ls_sb_slot = SB_ID(LS),
   };
   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      const struct cs_buffer buffer = {
         .cpu = f->code[i],
         .gpu = 0x100000 + i * 0x10000,
         .capacity = COPY_CODE_WORDS,
      };
      cs_builder_init(&f->c->state.cs[i].builder, &conf, buffer);
      u_trace_init(&f->c->utrace.uts[i], &f->utctx);
   }

   if (gfx_nonempty) {
      struct cs_builder *vb =
         &f->c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder;
      struct cs_builder *fb = &f->c->state.cs[PANVK_SUBQUEUE_FRAGMENT].builder;
      cs_move64_to(vb, cs_scratch_reg64(vb, 0), 0x1111111111111111ull);
      cs_move64_to(fb, cs_scratch_reg64(fb, 0), 0x2222222222222222ull);
   }

   f->report_bo.addr.dev = COPY_REPORT_ADDR;
   f->pool.vk.query_type = VK_QUERY_TYPE_TIMESTAMP;
   f->pool.vk.query_count = query_count;
   f->pool.mem.bo = (uintptr_t)&f->report_bo;
   f->pool.query_stride = COPY_QUERY_STRIDE;
   f->pool.reports_per_query = PANVK_SUBQUEUE_COUNT + 1;

   return f;
}

static struct copy_fake *
copy_fake_create(bool gfx_nonempty, uint32_t query_count)
{
   return copy_fake_create_level(VK_COMMAND_BUFFER_LEVEL_PRIMARY, gfx_nonempty,
                                 query_count);
}

static void
copy_fake_destroy(struct copy_fake *f)
{
   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      u_trace_fini(&f->c->utrace.uts[i]);
      cs_builder_fini(&f->c->state.cs[i].builder);
   }
   free(f->c);
   free(f);
}

static unsigned
copy_builder_opcode_count(struct cs_builder *b, uint32_t want_opcode)
{
   if (!cs_is_valid(b))
      return 0;

   const uint32_t words =
      (b->cur_chunk.buffer.cpu == b->root_chunk.buffer.cpu)
         ? b->cur_chunk.pos
         : b->root_chunk.size;
   const uint64_t *code =
      (b->cur_chunk.buffer.cpu == b->root_chunk.buffer.cpu)
         ? b->cur_chunk.buffer.cpu
         : b->root_chunk.buffer.cpu;
   unsigned count = 0;

   for (uint32_t ip = 0; ip < words; ip++) {
      pan_cast_and_unpack(&code[ip], CS_BASE, base);
      if (base.opcode == want_opcode)
         count++;
   }

   return count;
}

static bool
copy_builder_has_opcode(struct cs_builder *b, uint32_t want_opcode)
{
   return copy_builder_opcode_count(b, want_opcode) != 0;
}

static unsigned
copy_builder_first_opcode_ip(struct cs_builder *b, uint32_t want_opcode)
{
   if (!cs_is_valid(b))
      return UINT32_MAX;

   const uint32_t words =
      (b->cur_chunk.buffer.cpu == b->root_chunk.buffer.cpu)
         ? b->cur_chunk.pos
         : b->root_chunk.size;
   const uint64_t *code =
      (b->cur_chunk.buffer.cpu == b->root_chunk.buffer.cpu)
         ? b->cur_chunk.buffer.cpu
         : b->root_chunk.buffer.cpu;

   for (uint32_t ip = 0; ip < words; ip++) {
      pan_cast_and_unpack(&code[ip], CS_BASE, base);
      if (base.opcode == want_opcode)
         return ip;
   }
   return UINT32_MAX;
}

/* 纯计算复制（primary 或 secondary）：VT/FRAG 必须保持空、不产生任何
 * sync64 指令或进度号增量；复制指令只在 COMPUTE 流上。 */
static void
check_pure_compute_copy_no_gfx(struct copy_fake *f, const char *what)
{
   struct cs_builder *cb =
      &f->c->state.cs[PANVK_SUBQUEUE_COMPUTE].builder;

   for (uint32_t sq = PANVK_SUBQUEUE_VERTEX_TILER;
        sq <= PANVK_SUBQUEUE_FRAGMENT; sq++) {
      struct cs_builder *b = &f->c->state.cs[sq].builder;
      const char *name =
         sq == PANVK_SUBQUEUE_VERTEX_TILER ? "VT" : "FRAG";

      CHECK(cs_is_empty(b), "%s: %s builder must stay empty", what, name);
      CHECK(f->c->state.sync_adds_total[sq] == 0,
            "%s: %s must not emit a sync64_add (got %" PRIu64 ")", what, name,
            f->c->state.sync_adds_total[sq]);
      CHECK(f->c->state.cs[sq].relative_sync_point == 0,
            "%s: %s relative sync point must stay 0 (got %d)", what, name,
            f->c->state.cs[sq].relative_sync_point);
      CHECK(!copy_builder_has_opcode(b, MALI_CS_OPCODE_SYNC_ADD64) &&
               !copy_builder_has_opcode(b, MALI_CS_OPCODE_SYNC_WAIT64),
            "%s: %s must not carry any sync64 instruction", what, name);
   }

   CHECK(!cs_is_empty(cb), "%s: COMPUTE must carry the copy", what);
   CHECK(copy_builder_opcode_count(cb, MALI_CS_OPCODE_SYNC_WAIT64) == 0,
         "%s: COMPUTE must not wait on an empty VT/FRAG stream", what);
   CHECK(copy_builder_opcode_count(cb, MALI_CS_OPCODE_SYNC_ADD64) == 0,
         "%s: COMPUTE must not emit a sync64_add", what);
   CHECK(copy_builder_opcode_count(cb, MALI_CS_OPCODE_STORE_MULTIPLE) > 0,
         "%s: COMPUTE must carry the report-slot stores", what);
}

static bool
copy_eval_compute_stream(struct copy_fake *f, uint8_t *report,
                         uint8_t *inter, uint32_t report_bytes,
                         uint32_t inter_bytes)
{
   struct cs_builder *b = &f->c->state.cs[PANVK_SUBQUEUE_COMPUTE].builder;
   cs_end(b);

   struct panvk_cs_eval eval;
   panvk_cs_eval_init(&eval);
   CHECK(panvk_cs_eval_add_mem(&eval, COPY_REPORT_ADDR, report, report_bytes),
         "register timestamp report memory");
   CHECK(panvk_cs_eval_add_mem(&eval, COPY_INTER_ADDR, inter, inter_bytes),
         "register timestamp intermediate memory");
   if (!panvk_cs_eval_run(&eval, f->code[PANVK_SUBQUEUE_COMPUTE],
                          b->root_chunk.size)) {
      CHECK(false, "production timestamp copy stream failed: %s",
            eval.error ? eval.error : "unknown");
      return false;
   }
   return true;
}

static uint64_t
copy_result_from_intermediate(const uint8_t *inter)
{
   uint64_t slots[PANVK_SUBQUEUE_COUNT];
   uint64_t info;

   memcpy(slots, inter, sizeof(slots));
   memcpy(&info, inter + PANVK_SUBQUEUE_COUNT * sizeof(uint64_t),
          sizeof(info));

   const uint32_t mask = panvk_timestamp_info_get_sq_mask(info);
   const enum panvk_query_ts_op op = panvk_timestamp_info_get_op(info);

   return timestamp_result(slots, mask, op == PANVK_QUERY_TS_OP_MAX);
}

static void
test_timestamp_slot_emitter_real(void)
{
   struct copy_fake *f = copy_fake_create(false, 1);
   struct cs_builder *b = &f->c->state.cs[PANVK_SUBQUEUE_COMPUTE].builder;
   uint8_t report[COPY_REPORT_BYTES], inter[COPY_REPORT_BYTES];

   for (unsigned i = 0; i < sizeof(report); i++)
      report[i] = (uint8_t)(0x30 + i);
   memset(inter, 0xa5, sizeof(inter));

   panvk_timestamp_copy_emit_all_slots(f->c, COPY_QUERY_STRIDE, 1,
                                       COPY_REPORT_ADDR, COPY_INTER_ADDR);

   CHECK(cs_is_empty(&f->c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder),
         "all-slot emitter must not create a VT stream for pure compute");
   CHECK(cs_is_empty(&f->c->state.cs[PANVK_SUBQUEUE_FRAGMENT].builder),
         "all-slot emitter must not create a FRAG stream for pure compute");
   CHECK(!cs_is_empty(b), "all-slot emitter must emit the COMPUTE stream");
   check_pure_compute_copy_no_gfx(f, "primary all-slot emitter");

   if (copy_eval_compute_stream(f, report, inter, sizeof(report),
                                sizeof(inter))) {
      CHECK(memcmp(inter, report, 32) == 0,
            "all-slot emitter must copy all four report slots in one stream");
      for (unsigned i = 32; i < sizeof(inter); i++) {
         CHECK(inter[i] == 0xa5,
               "all-slot emitter touched byte %u past the report slots", i);
      }
   }

   copy_fake_destroy(f);
}

static void
fill_copy_report_pure_compute(uint8_t *report)
{
   const uint64_t slots[PANVK_SUBQUEUE_COUNT] = {0x1111, 0x2222, 0x3333};
   const uint64_t info = panvk_timestamp_info_encode(
      PANVK_QUERY_TS_OP_MIN, BITFIELD_BIT(PANVK_SUBQUEUE_COMPUTE));

   memset(report, 0, COPY_REPORT_BYTES);
   memcpy(report, slots, sizeof(slots));
   memcpy(report + PANVK_SUBQUEUE_COUNT * sizeof(uint64_t), &info, sizeof(info));
}

/* Secondary command buffer pure-compute timestamp CopyQueryPoolResults: the
 * production step-1 helper and the all-slot emitter must leave VT/FRAG streams
 * completely empty (no sync64_add/wait, no stream at all), because empty
 * VT/FRAG cannot be deferred in a secondary (panvk_barrier_dst_can_defer).
 * The four-slot copy lands on COMPUTE only. The primary all-slot emitter gets
 * the same check. */
static void
test_timestamp_copy_secondary_pure_compute_real(void)
{
   uint8_t report[COPY_REPORT_BYTES], inter[COPY_REPORT_BYTES];

   fill_copy_report_pure_compute(report);

   /* Production step 1 (panvk_copy_timestamp_report_slots) in a secondary. */
   struct copy_fake *f = copy_fake_create_level(
      VK_COMMAND_BUFFER_LEVEL_SECONDARY, false, 1);
   panvk_per_arch(cmd_copy_timestamp_report_slots_for_test)(
      f->c, &f->pool, 0, 1, COPY_INTER_ADDR);
   check_pure_compute_copy_no_gfx(f, "secondary pure-compute copy");

   memset(inter, 0xa5, sizeof(inter));
   if (copy_eval_compute_stream(f, report, inter, sizeof(report),
                                sizeof(inter))) {
      CHECK(memcmp(inter, report, 32) == 0,
            "secondary pure-compute copy must copy all four report slots");
      for (unsigned i = 32; i < sizeof(inter); i++) {
         CHECK(inter[i] == 0xa5,
               "secondary pure-compute copy touched byte %u past the report "
               "slots",
               i);
      }
      CHECK(copy_result_from_intermediate(inter) == 0x3333,
            "secondary pure-compute copy result must be 0x3333 (got 0x%" PRIx64
            ")",
            copy_result_from_intermediate(inter));
   }
   copy_fake_destroy(f);

   /* All-slot emitter directly on a secondary command buffer. */
   f = copy_fake_create_level(VK_COMMAND_BUFFER_LEVEL_SECONDARY, false, 1);
   memset(inter, 0xa5, sizeof(inter));
   panvk_timestamp_copy_emit_all_slots(f->c, COPY_QUERY_STRIDE, 1,
                                       COPY_REPORT_ADDR, COPY_INTER_ADDR);
   check_pure_compute_copy_no_gfx(f, "secondary all-slot emitter");

   if (copy_eval_compute_stream(f, report, inter, sizeof(report),
                                sizeof(inter))) {
      CHECK(memcmp(inter, report, 32) == 0,
            "secondary all-slot emitter must copy all four report slots");
      for (unsigned i = 32; i < sizeof(inter); i++) {
         CHECK(inter[i] == 0xa5,
               "secondary all-slot emitter touched byte %u past the report "
               "slots",
               i);
      }
   }
   copy_fake_destroy(f);

   /* Same emitter on a primary command buffer. */
   f = copy_fake_create_level(VK_COMMAND_BUFFER_LEVEL_PRIMARY, false, 1);
   memset(inter, 0xa5, sizeof(inter));
   panvk_timestamp_copy_emit_all_slots(f->c, COPY_QUERY_STRIDE, 1,
                                       COPY_REPORT_ADDR, COPY_INTER_ADDR);
   check_pure_compute_copy_no_gfx(f, "primary all-slot emitter");

   if (copy_eval_compute_stream(f, report, inter, sizeof(report),
                                sizeof(inter))) {
      CHECK(memcmp(inter, report, 32) == 0,
            "primary all-slot emitter must copy all four report slots");
   }
   copy_fake_destroy(f);
}

/* Secondary command buffer with real VT/FRAG work at the copy point: the copy
 * barrier still waits only for the active graphics source subqueues and that
 * source emits one sync64_add; COMPUTE waits on each active source and still
 * carries the copy stores. Empty FRAG never gets a stream. A stream with only
 * pending sync state also counts as an active source. */
static void
test_timestamp_copy_secondary_gfx_barrier_real(void)
{
   struct cs_builder *vb, *fb, *cb;

   /* Only VT has recorded work; FRAG stays empty. */
   struct copy_fake *f = copy_fake_create_level(
      VK_COMMAND_BUFFER_LEVEL_SECONDARY, false, 1);
   vb = &f->c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder;
   fb = &f->c->state.cs[PANVK_SUBQUEUE_FRAGMENT].builder;
   cb = &f->c->state.cs[PANVK_SUBQUEUE_COMPUTE].builder;
   cs_move64_to(vb, cs_scratch_reg64(vb, 0), 0x1111111111111111ull);

   panvk_per_arch(cmd_copy_timestamp_report_slots_for_test)(
      f->c, &f->pool, 0, 1, COPY_INTER_ADDR);

   CHECK(f->c->state.sync_adds_total[PANVK_SUBQUEUE_VERTEX_TILER] == 1,
         "secondary VT-only copy: VT must emit one sync64_add (got %" PRIu64
         ")",
         f->c->state.sync_adds_total[PANVK_SUBQUEUE_VERTEX_TILER]);
   CHECK(f->c->state.sync_adds_total[PANVK_SUBQUEUE_FRAGMENT] == 0,
         "secondary VT-only copy: empty FRAG must not emit sync64_add (got %" PRIu64
         ")",
         f->c->state.sync_adds_total[PANVK_SUBQUEUE_FRAGMENT]);
   CHECK(f->c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].relative_sync_point == 1,
         "secondary VT-only copy: VT relative sync point must be 1");
   CHECK(f->c->state.cs[PANVK_SUBQUEUE_FRAGMENT].relative_sync_point == 0,
         "secondary VT-only copy: FRAG relative sync point must stay 0");
   CHECK(!cs_is_empty(vb), "secondary VT-only copy: VT must stay nonempty");
   CHECK(cs_is_empty(fb),
         "secondary VT-only copy: empty FRAG stream must stay empty");
   CHECK(copy_builder_opcode_count(fb, MALI_CS_OPCODE_SYNC_ADD64) == 0 &&
            copy_builder_opcode_count(fb, MALI_CS_OPCODE_SYNC_WAIT64) == 0,
         "secondary VT-only copy: empty FRAG must have no sync64 instruction");
   CHECK(copy_builder_opcode_count(vb, MALI_CS_OPCODE_SYNC_ADD64) == 1,
         "secondary VT-only copy: VT must contain one SYNC64_ADD");
   CHECK(copy_builder_opcode_count(vb, MALI_CS_OPCODE_STORE_MULTIPLE) == 0,
         "secondary VT-only copy: copy stores must not land on VT");
   CHECK(!cs_is_empty(cb),
         "secondary VT-only copy: COMPUTE must carry the copy");
   CHECK(copy_builder_opcode_count(cb, MALI_CS_OPCODE_SYNC_WAIT64) == 1,
         "secondary VT-only copy: COMPUTE must wait on VT exactly once");
   CHECK(copy_builder_opcode_count(cb, MALI_CS_OPCODE_SYNC_ADD64) == 0,
         "secondary VT-only copy: COMPUTE must not emit a sync64_add");
   CHECK(f->c->state.sync_adds_total[PANVK_SUBQUEUE_COMPUTE] == 0,
         "secondary VT-only copy: COMPUTE sync_adds_total must stay 0");
   CHECK(copy_builder_opcode_count(cb, MALI_CS_OPCODE_STORE_MULTIPLE) > 0,
         "secondary VT-only copy: COMPUTE must carry the report-slot stores");
   copy_fake_destroy(f);

   /* Both VT and FRAG have recorded work. */
   f = copy_fake_create_level(VK_COMMAND_BUFFER_LEVEL_SECONDARY, true, 1);
   vb = &f->c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder;
   fb = &f->c->state.cs[PANVK_SUBQUEUE_FRAGMENT].builder;
   cb = &f->c->state.cs[PANVK_SUBQUEUE_COMPUTE].builder;

   panvk_per_arch(cmd_copy_timestamp_report_slots_for_test)(
      f->c, &f->pool, 0, 1, COPY_INTER_ADDR);

   CHECK(f->c->state.sync_adds_total[PANVK_SUBQUEUE_VERTEX_TILER] == 1 &&
            f->c->state.sync_adds_total[PANVK_SUBQUEUE_FRAGMENT] == 1,
         "secondary GFX copy: VT and FRAG must each emit one sync64_add");
   CHECK(f->c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].relative_sync_point == 1 &&
            f->c->state.cs[PANVK_SUBQUEUE_FRAGMENT].relative_sync_point == 1,
         "secondary GFX copy: VT and FRAG relative sync points must both be 1");
   CHECK(f->c->state.sync_adds_total[PANVK_SUBQUEUE_COMPUTE] == 0,
         "secondary GFX copy: COMPUTE must not emit a sync64_add");
   CHECK(copy_builder_opcode_count(vb, MALI_CS_OPCODE_SYNC_ADD64) == 1 &&
            copy_builder_opcode_count(fb, MALI_CS_OPCODE_SYNC_ADD64) == 1,
         "secondary GFX copy: VT and FRAG must contain one SYNC64_ADD each");
   CHECK(copy_builder_opcode_count(vb, MALI_CS_OPCODE_STORE_MULTIPLE) == 0 &&
            copy_builder_opcode_count(fb, MALI_CS_OPCODE_STORE_MULTIPLE) == 0,
         "secondary GFX copy: copy stores must not land on VT/FRAG");
   CHECK(copy_builder_opcode_count(cb, MALI_CS_OPCODE_SYNC_WAIT64) == 2,
         "secondary GFX copy: COMPUTE must wait on VT and FRAG");
   CHECK(copy_builder_opcode_count(cb, MALI_CS_OPCODE_STORE_MULTIPLE) > 0,
         "secondary GFX copy: COMPUTE must carry the report-slot stores");
   copy_fake_destroy(f);

   /* Only pending sync state on VT (empty builder, no segment): still an
    * active source that gets the wait barrier; FRAG stays empty. */
   f = copy_fake_create_level(VK_COMMAND_BUFFER_LEVEL_SECONDARY, false, 1);
   vb = &f->c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder;
   fb = &f->c->state.cs[PANVK_SUBQUEUE_FRAGMENT].builder;
   cb = &f->c->state.cs[PANVK_SUBQUEUE_COMPUTE].builder;
   f->c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].pending_wait_subqueue_mask =
      BITFIELD_BIT(PANVK_SUBQUEUE_COMPUTE);

   panvk_per_arch(cmd_copy_timestamp_report_slots_for_test)(
      f->c, &f->pool, 0, 1, COPY_INTER_ADDR);

   CHECK(f->c->state.sync_adds_total[PANVK_SUBQUEUE_VERTEX_TILER] == 1,
         "secondary pending-only VT copy: VT must emit one sync64_add");
   CHECK(f->c->state.sync_adds_total[PANVK_SUBQUEUE_FRAGMENT] == 0 &&
            cs_is_empty(fb),
         "secondary pending-only VT copy: FRAG must stay empty");
   CHECK(!cs_is_empty(cb) &&
            copy_builder_opcode_count(cb, MALI_CS_OPCODE_SYNC_WAIT64) == 1,
         "secondary pending-only VT copy: COMPUTE must wait on VT");
   copy_fake_destroy(f);
}

/* Real production step 1 (panvk_copy_timestamp_report_slots) across recording
 * order, parallel/reused cmdbufs, Reset-then-Write, and a graphics cmdbuf with
 * the VT/FRAG -> COMPUTE barrier. */
static void
test_timestamp_copy_production_real(void)
{
   uint8_t report[COPY_REPORT_BYTES], inter[COPY_REPORT_BYTES];
   uint64_t slots[PANVK_SUBQUEUE_COUNT];

   /* 1) Out-of-order recording / cross-cmdbuf copy. The copy command buffer is
    * pure compute (VT/FRAG builders empty). It is recorded while the report
    * memory would have looked compute-only, then another cmdbuf's graphics
    * timestamps land in VT/FRAG before the copy executes. Because step 1
    * copies all four slots and uses the runtime ts_info mask, the VT/FRAG
    * values must survive even though the copying cmdbuf has no graphics
    * streams. */
   struct copy_fake *f = copy_fake_create(false, 1);
   panvk_per_arch(cmd_copy_timestamp_report_slots_for_test)(
      f->c, &f->pool, 0, 1, COPY_INTER_ADDR);
   CHECK(cs_is_empty(&f->c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder),
         "production copy: pure compute VT stream must stay empty");
   CHECK(cs_is_empty(&f->c->state.cs[PANVK_SUBQUEUE_FRAGMENT].builder),
         "production copy: pure compute FRAG stream must stay empty");
   check_pure_compute_copy_no_gfx(f, "primary pure-compute copy");

   memset(report, 0, sizeof(report));
   slots[PANVK_SUBQUEUE_VERTEX_TILER] = 0x1111;
   slots[PANVK_SUBQUEUE_FRAGMENT] = 0x2222;
   slots[PANVK_SUBQUEUE_COMPUTE] = 0x3333;
   memcpy(report, slots, sizeof(slots));
   const uint64_t info_gfx = panvk_timestamp_info_encode(
      PANVK_QUERY_TS_OP_MIN,
      BITFIELD_BIT(PANVK_SUBQUEUE_VERTEX_TILER) |
         BITFIELD_BIT(PANVK_SUBQUEUE_COMPUTE));
   memcpy(report + PANVK_SUBQUEUE_COUNT * sizeof(uint64_t), &info_gfx,
          sizeof(info_gfx));

   memset(inter, 0xa5, sizeof(inter));
   if (copy_eval_compute_stream(f, report, inter, sizeof(report),
                                sizeof(inter))) {
      CHECK(memcmp(inter, report, 32) == 0,
            "cross-cmdbuf copy must carry all four runtime slots");
      CHECK(copy_result_from_intermediate(inter) == 0x1111,
            "runtime ts_info VT|COMPUTE min must pick 0x1111 (got 0x%" PRIx64
            ")",
            copy_result_from_intermediate(inter));
   }
   copy_fake_destroy(f);

   /* 2) Parallel/reused command buffers with different query contents: two
    * independently recorded pure-compute copies (query_count 2) each read the
    * report memory at execution and produce independent outputs. */
   struct copy_fake *p1 = copy_fake_create(false, 2);
   struct copy_fake *p2 = copy_fake_create(false, 2);
   panvk_per_arch(cmd_copy_timestamp_report_slots_for_test)(
      p1->c, &p1->pool, 0, 2, COPY_INTER_ADDR);
   panvk_per_arch(cmd_copy_timestamp_report_slots_for_test)(
      p2->c, &p2->pool, 0, 2, COPY_INTER_ADDR);

   uint8_t report2[COPY_REPORT_BYTES], inter1[COPY_REPORT_BYTES],
      inter2[COPY_REPORT_BYTES];
   memset(report, 0, sizeof(report));
   memset(report2, 0, sizeof(report2));
   uint64_t s0[3] = {0x101, 0x202, 0x303};
   uint64_t s1[3] = {0x404, 0x505, 0x606};
   memcpy(report, s0, sizeof(s0));
   memcpy(report + COPY_QUERY_STRIDE, s1, sizeof(s1));
   const uint64_t info_min = panvk_timestamp_info_encode(
      PANVK_QUERY_TS_OP_MIN,
      BITFIELD_BIT(PANVK_SUBQUEUE_FRAGMENT) |
         BITFIELD_BIT(PANVK_SUBQUEUE_COMPUTE));
   memcpy(report + 24, &info_min, sizeof(info_min));
   memcpy(report + COPY_QUERY_STRIDE + 24, &info_min, sizeof(info_min));

   memcpy(report2, report, sizeof(report2));
   uint64_t r0[3] = {0x700, 0x800, 0x900};
   uint64_t r1[3] = {0xa00, 0xb00, 0xc00};
   memcpy(report2, r0, sizeof(r0));
   memcpy(report2 + COPY_QUERY_STRIDE, r1, sizeof(r1));

   memset(inter1, 0xa5, sizeof(inter1));
   memset(inter2, 0xa5, sizeof(inter2));
   if (copy_eval_compute_stream(p1, report, inter1, sizeof(report),
                                sizeof(inter1))) {
      CHECK(memcmp(inter1, report, 32) == 0 &&
               memcmp(inter1 + COPY_QUERY_STRIDE,
                      report + COPY_QUERY_STRIDE, 32) == 0,
            "reused copy cmdbuf 1 must reproduce its current report slots");
      CHECK(copy_result_from_intermediate(inter1) == 0x202,
            "query 0 FRAG|COMPUTE min must be 0x202");
      CHECK(copy_result_from_intermediate(inter1 + COPY_QUERY_STRIDE) == 0x505,
            "query 1 FRAG|COMPUTE min must be 0x505");
   }
   if (copy_eval_compute_stream(p2, report2, inter2, sizeof(report2),
                                sizeof(inter2))) {
      CHECK(memcmp(inter2, report2, 32) == 0 &&
               memcmp(inter2 + COPY_QUERY_STRIDE,
                      report2 + COPY_QUERY_STRIDE, 32) == 0,
            "parallel copy cmdbuf 2 must reproduce its own report slots");
      CHECK(copy_result_from_intermediate(inter2) == 0x800,
            "parallel query 0 min must be 0x800");
   }
   copy_fake_destroy(p1);
   copy_fake_destroy(p2);

   /* 3) Reset then WriteTimestamp: the report memory has zeros in the slots
    * reset by the reset cmdbuf and a fresh COMPUTE timestamp/info. Copying all
    * slots must still yield the fresh timestamp under the runtime mask. */
   struct copy_fake *rf = copy_fake_create(false, 1);
   panvk_per_arch(cmd_copy_timestamp_report_slots_for_test)(
      rf->c, &rf->pool, 0, 1, COPY_INTER_ADDR);
   check_pure_compute_copy_no_gfx(rf, "reset-then-write copy");
   memset(report, 0, sizeof(report));
   uint64_t fresh = 0x9000;
   memcpy(report + PANVK_SUBQUEUE_COMPUTE * sizeof(uint64_t), &fresh,
          sizeof(fresh));
   const uint64_t info_comp = panvk_timestamp_info_encode(
      PANVK_QUERY_TS_OP_MIN, BITFIELD_BIT(PANVK_SUBQUEUE_COMPUTE));
   memcpy(report + PANVK_SUBQUEUE_COUNT * sizeof(uint64_t), &info_comp,
          sizeof(info_comp));
   memset(inter, 0xa5, sizeof(inter));
   if (copy_eval_compute_stream(rf, report, inter, sizeof(report),
                                sizeof(inter))) {
      CHECK(memcmp(inter, report, 32) == 0,
            "Reset-then-Write copy must reproduce the fresh report slots");
      CHECK(copy_result_from_intermediate(inter) == fresh,
            "reset-then-write result must be the fresh timestamp (got 0x%" PRIx64
            ")",
            copy_result_from_intermediate(inter));
   }
   copy_fake_destroy(rf);

   /* 4) Graphics regression + barrier: when VT/FRAG have already recorded work,
    * the copy point waits for their streams through the real barrier (each
    * VT/FRAG emits one logical sync64_add; COMPUTE waits) and still copies all
    * four slots on COMPUTE without building extra copy streams on VT/FRAG. */
   struct copy_fake *gf = copy_fake_create(true, 1);
   panvk_per_arch(cmd_copy_timestamp_report_slots_for_test)(
      gf->c, &gf->pool, 0, 1, COPY_INTER_ADDR);
   CHECK(gf->c->state.sync_adds_total[PANVK_SUBQUEUE_VERTEX_TILER] == 1,
         "graphics copy barrier must count one VT sync64_add (got %" PRIu64 ")",
         gf->c->state.sync_adds_total[PANVK_SUBQUEUE_VERTEX_TILER]);
   CHECK(gf->c->state.sync_adds_total[PANVK_SUBQUEUE_FRAGMENT] == 1,
         "graphics copy barrier must count one FRAG sync64_add (got %" PRIu64 ")",
         gf->c->state.sync_adds_total[PANVK_SUBQUEUE_FRAGMENT]);
   CHECK(gf->c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].relative_sync_point == 1 &&
            gf->c->state.cs[PANVK_SUBQUEUE_FRAGMENT].relative_sync_point == 1,
         "graphics copy barrier relative sync points must both be 1");
   CHECK(gf->c->state.sync_adds_total[PANVK_SUBQUEUE_COMPUTE] == 0,
         "graphics copy barrier must not add to COMPUTE progress");
   CHECK(!cs_is_empty(&gf->c->state.cs[PANVK_SUBQUEUE_COMPUTE].builder),
         "graphics copy must still emit the copy on COMPUTE");
   CHECK(copy_builder_opcode_count(
            &gf->c->state.cs[PANVK_SUBQUEUE_COMPUTE].builder,
            MALI_CS_OPCODE_SYNC_WAIT64) == 2,
         "graphics copy barrier: COMPUTE must wait on VT and FRAG");
   for (uint32_t sq = PANVK_SUBQUEUE_VERTEX_TILER;
        sq <= PANVK_SUBQUEUE_FRAGMENT; sq++) {
      CHECK(copy_builder_opcode_count(&gf->c->state.cs[sq].builder,
                                      MALI_CS_OPCODE_STORE_MULTIPLE) == 0,
            "graphics copy must not emit report-slot stores on VT/FRAG (sq %u)",
            sq);
   }
   copy_fake_destroy(gf);
}

VKAPI_ATTR void VKAPI_CALL panvk_per_arch(CmdExecuteCommands)(
   VkCommandBuffer commandBuffer, uint32_t commandBufferCount,
   const VkCommandBuffer *pCommandBuffers);

/* Major 1: 主命令缓冲已有 VT/FRAG 时间戳工作，再执行一个纯计算时间戳复制的
 * 次级命令缓冲时，CmdExecuteCommands 必须在调用次级 COMPUTE 流前补跨流依赖；
 * 主命令缓冲 VT/FRAG 为空时不能凭空给它们建流/发 sync64_add。 */
static void
test_timestamp_copy_execute_commands_dependency(void)
{
   /* Primary already has VT/FRAG work; secondary contains a pure-compute copy. */
   struct copy_fake *p = copy_fake_create_level(VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                                true, 1);
   struct copy_fake *s = copy_fake_create_level(
      VK_COMMAND_BUFFER_LEVEL_SECONDARY, false, 1);
   panvk_per_arch(cmd_copy_timestamp_report_slots_for_test)(
      s->c, &s->pool, 0, 1, COPY_INTER_ADDR);
   CHECK(s->c->state.contains_ts_report_copy,
         "secondary timestamp copy must mark contains_ts_report_copy");
   CHECK(cs_is_empty(&s->c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder) &&
            cs_is_empty(&s->c->state.cs[PANVK_SUBQUEUE_FRAGMENT].builder),
         "secondary pure-compute copy must not create VT/FRAG streams");
   cs_end(&s->c->state.cs[PANVK_SUBQUEUE_COMPUTE].builder);

   VkCommandBuffer sec_h = panvk_cmd_buffer_to_handle(s->c);
   panvk_per_arch(CmdExecuteCommands)(panvk_cmd_buffer_to_handle(p->c), 1,
                                      &sec_h);

   CHECK(p->c->state.contains_ts_report_copy,
         "primary must inherit contains_ts_report_copy from executed secondary");
   CHECK(p->c->state.sync_adds_total[PANVK_SUBQUEUE_VERTEX_TILER] == 1 &&
            p->c->state.sync_adds_total[PANVK_SUBQUEUE_FRAGMENT] == 1,
         "CmdExecuteCommands must insert VT/FRAG->COMPUTE dependency before a "
         "secondary timestamp copy (VT %" PRIu64 " FRAG %" PRIu64 ")",
         p->c->state.sync_adds_total[PANVK_SUBQUEUE_VERTEX_TILER],
         p->c->state.sync_adds_total[PANVK_SUBQUEUE_FRAGMENT]);
   CHECK(copy_builder_opcode_count(
            &p->c->state.cs[PANVK_SUBQUEUE_COMPUTE].builder,
            MALI_CS_OPCODE_SYNC_WAIT64) >= 2,
         "primary COMPUTE must wait on active VT and FRAG before calling the "
         "secondary copy stream");
   copy_fake_destroy(p);
   copy_fake_destroy(s);

   /* Negative: primary VT/FRAG are empty; executing the same secondary must
    * leave VT/FRAG completely untouched. */
   p = copy_fake_create_level(VK_COMMAND_BUFFER_LEVEL_PRIMARY, false, 1);
   s = copy_fake_create_level(VK_COMMAND_BUFFER_LEVEL_SECONDARY, false, 1);
   panvk_per_arch(cmd_copy_timestamp_report_slots_for_test)(
      s->c, &s->pool, 0, 1, COPY_INTER_ADDR);
   cs_end(&s->c->state.cs[PANVK_SUBQUEUE_COMPUTE].builder);
   sec_h = panvk_cmd_buffer_to_handle(s->c);
   panvk_per_arch(CmdExecuteCommands)(panvk_cmd_buffer_to_handle(p->c), 1,
                                      &sec_h);
   CHECK(p->c->state.sync_adds_total[PANVK_SUBQUEUE_VERTEX_TILER] == 0 &&
            p->c->state.sync_adds_total[PANVK_SUBQUEUE_FRAGMENT] == 0,
         "empty primary must not emit VT/FRAG progress adds for a secondary "
         "timestamp copy");
   CHECK(cs_is_empty(&p->c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder) &&
            cs_is_empty(&p->c->state.cs[PANVK_SUBQUEUE_FRAGMENT].builder),
         "empty primary must not create VT/FRAG streams for a secondary "
         "timestamp copy");
   CHECK(!cs_is_empty(&p->c->state.cs[PANVK_SUBQUEUE_COMPUTE].builder),
         "empty primary must still record the secondary COMPUTE call");
   copy_fake_destroy(p);
   copy_fake_destroy(s);

   /* Secondary that itself has a VT stream (which internally may wait on its
    * own COMPUTE progress) plus a timestamp copy: the dependency for the
    * primary's *prior* VT/FRAG work must be emitted before the primary appends
    * the current secondary's VT call. Otherwise the current secondary's VT
    * stream gets counted as a preexisting primary source and the primary waits
    * on its own call cycle. Checked by instruction order in the primary VT
    * stream: SYNC_ADD64 (for prior primary source) before CALL(secondary VT). */
   p = copy_fake_create_level(VK_COMMAND_BUFFER_LEVEL_PRIMARY, true, 1);
   s = copy_fake_create_level(VK_COMMAND_BUFFER_LEVEL_SECONDARY, false, 1);
   struct cs_builder *sec_vb =
      &s->c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder;
   cs_move64_to(sec_vb, cs_scratch_reg64(sec_vb, 0), 0x4444444444444444ull);
   panvk_per_arch(cmd_copy_timestamp_report_slots_for_test)(
      s->c, &s->pool, 0, 1, COPY_INTER_ADDR);
   cs_end(sec_vb);
   cs_end(&s->c->state.cs[PANVK_SUBQUEUE_COMPUTE].builder);
   sec_h = panvk_cmd_buffer_to_handle(s->c);
   panvk_per_arch(CmdExecuteCommands)(panvk_cmd_buffer_to_handle(p->c), 1,
                                      &sec_h);
   struct cs_builder *prim_vb =
      &p->c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder;
   const unsigned prim_vt_add_ip = copy_builder_first_opcode_ip(
      prim_vb, MALI_CS_OPCODE_SYNC_ADD64);
   const unsigned prim_vt_call_ip =
      copy_builder_first_opcode_ip(prim_vb, MALI_CS_OPCODE_CALL);
   CHECK(prim_vt_add_ip != UINT32_MAX && prim_vt_call_ip != UINT32_MAX &&
            prim_vt_add_ip < prim_vt_call_ip,
         "primary VT dependency add (%u) must precede CALL to secondary VT "
         "(%u); otherwise current secondary VT is treated as prior source",
         prim_vt_add_ip, prim_vt_call_ip);
   copy_fake_destroy(p);
   copy_fake_destroy(s);

   /* Two secondaries: A writes the VT timestamp stream, B is pure compute
    * CopyQueryPoolResults. B's dependency must count A's VT work already in the
    * primary as a real source. */
   p = copy_fake_create_level(VK_COMMAND_BUFFER_LEVEL_PRIMARY, false, 1);
   struct copy_fake *a = copy_fake_create_level(
      VK_COMMAND_BUFFER_LEVEL_SECONDARY, false, 1);
   struct cs_builder *avb =
      &a->c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder;
   cs_move64_to(avb, cs_scratch_reg64(avb, 0), 0x5555555555555555ull);
   cs_end(avb);
   VkCommandBuffer a_h = panvk_cmd_buffer_to_handle(a->c);
   panvk_per_arch(CmdExecuteCommands)(panvk_cmd_buffer_to_handle(p->c), 1,
                                      &a_h);

   s = copy_fake_create_level(VK_COMMAND_BUFFER_LEVEL_SECONDARY, false, 1);
   panvk_per_arch(cmd_copy_timestamp_report_slots_for_test)(
      s->c, &s->pool, 0, 1, COPY_INTER_ADDR);
   cs_end(&s->c->state.cs[PANVK_SUBQUEUE_COMPUTE].builder);
   sec_h = panvk_cmd_buffer_to_handle(s->c);
   panvk_per_arch(CmdExecuteCommands)(panvk_cmd_buffer_to_handle(p->c), 1,
                                      &sec_h);
   CHECK(p->c->state.sync_adds_total[PANVK_SUBQUEUE_VERTEX_TILER] == 1,
         "A(VT timestamp) -> B(compute copy): primary VT must participate as "
         "source (got %" PRIu64 ")",
         p->c->state.sync_adds_total[PANVK_SUBQUEUE_VERTEX_TILER]);
   CHECK(copy_builder_opcode_count(
            &p->c->state.cs[PANVK_SUBQUEUE_COMPUTE].builder,
            MALI_CS_OPCODE_SYNC_WAIT64) >= 1,
         "A(VT timestamp) -> B(compute copy): primary COMPUTE must wait for "
         "the prior secondary VT stream");
   copy_fake_destroy(p);
   copy_fake_destroy(a);
   copy_fake_destroy(s);
}

int
main(void)
{
   test_layout_all_flags();
   test_copy_matches_spec();
   test_reset_before_copy_shape();
   test_multiple_queries_shapes();
   test_status_word_and_zero_values();
   test_result_status_only_status_word();
   test_queries_per_batch();
   test_timestamp_copy_reads_only_written_slots();
   test_timestamp_slot_emitter_real();
   test_timestamp_copy_secondary_pure_compute_real();
   test_timestamp_copy_secondary_gfx_barrier_real();
   test_timestamp_copy_production_real();
   test_timestamp_copy_execute_commands_dependency();

   if (failures) {
      printf("panvk_query_copy_test: %d failure(s)\n", failures);
      return 1;
   }

   printf("panvk_query_copy_test: all passed\n");
   return 0;
}
