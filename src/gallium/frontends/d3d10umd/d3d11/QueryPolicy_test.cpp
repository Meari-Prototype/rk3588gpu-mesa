/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * QueryPolicy_test.cpp --
 *    d3d10umd 查询类型翻译的 PC 单测（QueryPolicy.h）：D3D10DDI_QUERY →
 *    gallium 查询类型与流号（create_query 的 index）。
 *    六组判据：
 *      1. 固定段 0～7 与 11_0 的管线统计（8）逐值：翻译出的 gallium 类型
 *         逐个相等、流号恒 0；其中非流号的溢出谓词（7）翻成"任一流"的
 *         SO_OVERFLOW_ANY_PREDICATE（DDI 语义就是任一流溢出；10.x 只有
 *         流 0，行为不变）。
 *      2. 按流统计段（9～12）逐值：类型 SO_STATISTICS，流号 0～3 与枚举
 *         值一一对应。
 *      3. 按流溢出谓词段（13～16）逐值：类型 SO_OVERFLOW_PREDICATE，流号
 *         0～3 与枚举值一一对应。
 *      4. "流 4"的位置：枚举段没有流 4 的取值——统计段基址 + 4（= 13）是
 *         溢出谓词段的流 0，不得翻成统计段的流 4；谓词段基址 + 4（= 17）
 *         已在枚举空间之外，拒绝。全部可翻译取值的流号恒小于 4。
 *      5. 不认识的类型拒绝：段后空档（17、18、0xFFF）、计数器区（0x1000、
 *         0x1001）、枚举外的坏值（0x7fffffff、0xffffffff）都回 false。
 *      6. 结果结构的字节数（ResultBytes）逐类型：BOOL 4、UINT64 8、时间戳
 *         不连续与流输出统计 16、管线统计 64；不认识的取值回 0。
 *    输入的依据：D3D10DDI_QUERY 的取值是 SDK 头 d3d10umddi.h 的
 *    枚举（固定段 0～7、11_0 段 8～16、计数器从 0x1000 起）；流号上限 4 与
 *    gallium 的 PIPE_MAX_VERTEX_STREAMS、panfrost 计数缓冲的数组长度一致。
 *    开发板从未收到过查询入口调用（历次上板包的用户态日志无 query 行，口径
 *    同 D3D9Query_test.cpp），按 SDK 头逐值输入；11.0 的按流取值要应用在
 *    功能等级 11_0 下建查询运行时才发，开发板实收值待探针（
 *    so_stat_stream）回填。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build 的 d3d10umd_query；只
 *    #include 前端目录里的 QueryPolicy.h，不链别的库。
 * 文档：D3D-PIPE-QRY
 */

#include "QueryPolicy.h"

#include <stdio.h>

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
         g_failures++;                                                         \
      }                                                                        \
   } while (0)

using namespace d3d10umd_query;

/* 翻译一个取值，核类型与流号都相等。 */
static void
Expect(unsigned query, unsigned want_type, unsigned want_stream,
       const char *what)
{
   Translated t = {};
   const bool ok = Translate(query, &t);
   if (!ok) {
      fprintf(stderr, "FAIL: %s (query %u) not translated\n", what, query);
      g_failures++;
      return;
   }
   if (t.pipe_type != want_type || t.stream != want_stream) {
      fprintf(stderr,
              "FAIL: %s (query %u): got type %u stream %u, want type %u "
              "stream %u\n",
              what, query, t.pipe_type, t.stream, want_type, want_stream);
      g_failures++;
   }
}

/* 翻译一个取值，核它被拒绝（出参不动是约定的另一半）。 */
static void
ExpectReject(unsigned query, const char *what)
{
   Translated t = {};
   t.pipe_type = 0xDEADu;
   t.stream = 0xBEEFu;
   if (Translate(query, &t)) {
      fprintf(stderr, "FAIL: %s (query %u) accepted as type %u stream %u\n",
              what, query, t.pipe_type, t.stream);
      g_failures++;
   }
}

int
main(void)
{
   /* 1. 固定段逐值。非流号的溢出谓词是"任一流溢出"（ANY 谓词）。 */
   Expect(QUERY_EVENT, PIPE_QUERY_GPU_FINISHED, 0, "EVENT");
   Expect(QUERY_OCCLUSION, PIPE_QUERY_OCCLUSION_COUNTER, 0, "OCCLUSION");
   Expect(QUERY_TIMESTAMP, PIPE_QUERY_TIMESTAMP, 0, "TIMESTAMP");
   Expect(QUERY_TIMESTAMPDISJOINT, PIPE_QUERY_TIMESTAMP_DISJOINT, 0,
          "TIMESTAMPDISJOINT");
   Expect(QUERY_PIPELINESTATS, PIPE_QUERY_PIPELINE_STATISTICS, 0,
          "PIPELINESTATS (10.x)");
   Expect(QUERY_PIPELINESTATS_11, PIPE_QUERY_PIPELINE_STATISTICS, 0,
          "PIPELINESTATS (11.0)");
   Expect(QUERY_OCCLUSIONPREDICATE, PIPE_QUERY_OCCLUSION_PREDICATE, 0,
          "OCCLUSIONPREDICATE");
   Expect(QUERY_STREAMOUTPUTSTATS, PIPE_QUERY_SO_STATISTICS, 0,
          "STREAMOUTPUTSTATS (aggregate type, read back as stream 0)");
   Expect(QUERY_STREAMOVERFLOWPREDICATE, PIPE_QUERY_SO_OVERFLOW_ANY_PREDICATE,
          0, "STREAMOVERFLOWPREDICATE (any stream)");

   /* 2. 按流统计段：流号 0～3 逐值。 */
   for (unsigned s = 0; s < MAX_STREAMS; s++) {
      Expect(QUERY_STREAMOUTPUTSTATS_STREAM0 + s, PIPE_QUERY_SO_STATISTICS, s,
             "STREAMOUTPUTSTATS_STREAM");
   }

   /* 3. 按流溢出谓词段：流号 0～3 逐值。 */
   for (unsigned s = 0; s < MAX_STREAMS; s++) {
      Expect(QUERY_STREAMOVERFLOWPREDICATE_STREAM0 + s,
             PIPE_QUERY_SO_OVERFLOW_PREDICATE, s,
             "STREAMOVERFLOWPREDICATE_STREAM");
   }

   /* 4. "流 4"的位置：统计段基址 + 4 = 13，是谓词段的流 0，不得翻成
    * 统计段的流 4；谓词段基址 + 4 = 17 在枚举空间之外，拒绝。 */
   Expect(QUERY_STREAMOUTPUTSTATS_STREAM0 + 4, PIPE_QUERY_SO_OVERFLOW_PREDICATE,
          0, "stats segment base + 4 is the other segment's stream 0");
   ExpectReject(QUERY_STREAMOVERFLOWPREDICATE_STREAM0 + 4,
                "overflow segment base + 4 is beyond the enum segment");

   /* 全部可翻译取值的流号都小于 4（不存在"流 4"的翻译结果）。 */
   for (unsigned q = 0; q <= QUERY_STREAMOVERFLOWPREDICATE_STREAM0 + 3; q++) {
      Translated t = {};
      if (Translate(q, &t))
         CHECK(t.stream < MAX_STREAMS);
   }

   /* 5. 不认识的类型：段后空档、计数器区、枚举外坏值。 */
   static const unsigned bad[] = {
      17u, 18u, 0xFFFu, QUERY_COUNTER_BASE, QUERY_COUNTER_BASE + 1u,
      0x7FFFFFFFu, 0xFFFFFFFFu,
   };
   for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
      ExpectReject(bad[i], "unknown query type");
   }

   /* 6. 取结果时各类型结果结构的字节数（QueryGetData 据此核 DataSize）：事件、
    * 遮挡谓词与溢出谓词（含按流 0～3）为 BOOL 4；遮挡与时间戳为 UINT64 8；
    * 时间戳不连续 16；10.x 与 11.0 的管线统计都按前 64 字节（11.0 多出的三项另
    * 按 DataSize 是否够 88 写）；流输出统计（含按流 0～3）16。不认识的取值回 0。 */
   {
      struct SizeCase {
         unsigned query;
         unsigned bytes;
      };
      static const SizeCase sizes[] = {
         {QUERY_EVENT, 4u},
         {QUERY_OCCLUSION, 8u},
         {QUERY_TIMESTAMP, 8u},
         {QUERY_TIMESTAMPDISJOINT, 16u},
         {QUERY_PIPELINESTATS, 64u},
         {QUERY_OCCLUSIONPREDICATE, 4u},
         {QUERY_STREAMOUTPUTSTATS, 16u},
         {QUERY_STREAMOVERFLOWPREDICATE, 4u},
         {QUERY_PIPELINESTATS_11, 64u},
      };
      for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
         if (ResultBytes(sizes[i].query) != sizes[i].bytes) {
            fprintf(stderr, "FAIL result bytes of query %u: got %u, want %u\n",
                    sizes[i].query, ResultBytes(sizes[i].query),
                    sizes[i].bytes);
            g_failures++;
         }
      }
      for (unsigned s = 0; s < MAX_STREAMS; s++) {
         CHECK(ResultBytes(QUERY_STREAMOUTPUTSTATS_STREAM0 + s) == 16u);
         CHECK(ResultBytes(QUERY_STREAMOVERFLOWPREDICATE_STREAM0 + s) == 4u);
      }
      for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
         CHECK(ResultBytes(bad[i]) == 0u);
   }

   if (g_failures) {
      fprintf(stderr, "%d failure(s)\n", g_failures);
      return 1;
   }
   printf("ok\n");
   return 0;
}
