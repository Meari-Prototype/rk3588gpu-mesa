/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 流输出统计、溢出谓词与 DrawAuto 顶点数的换算单测（meson test，仅 x64 host）。
 *
 * 换算在 pan_so_stats.h 的静态函数里，驱动与单测共用一份：查询结果由开始 / 结束
 * 两份 GPU 快照按流相减（32 位按无符号回绕算），DrawAuto 的顶点数由目标已写到的字节
 * 位置与 0 号顶点缓冲的步长除出来；命令流里的逐位除法（pan_so_drawauto_vertices_cs）
 * 与 CPU 的算式逐值核对。
 *
 * 真实输入取探针实测的读数（rk3588gpu-win/docs/d3d11/validation/probe-tess-gs/ 的 design.md 与
 * 实测记录，均为本机 WARP 上读出）：
 *  - so_stat_stream：四个流的几何着色器各发 4 个点，流 2 的缓冲只容 2 条。实测
 *    流 0 / 1 / 3 的 written 与 needed 都是 4、不溢出，流 2 是 written 2、
 *    needed 4、溢出；
 *  - tess_so：四边形域、因子 4 的两个补丁写满 100 条记录的缓冲，按输出拓扑的三角形
 *    粒度截断成 99 条记录，统计按图元计，实测 w/n = 33/64；
 *  - DrawAuto：截断缓冲里的 99 条记录（每条 16 字节）当顶点缓冲重画，实测画出 99 条。
 * 文档：D11-TESS-TGSO
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pan_so_stats.h"
#include "pan_oq_owner.h"

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

/* 空白快照：还没有任何绘制。下面各用例从这里出发，只改自己那一项。 */
static struct pan_so_stats
empty_stats(void)
{
   struct pan_so_stats s;

   memset(&s, 0, sizeof(s));
   return s;
}

/* 按流核一次换算的三个字段。 */
static void
expect_stream(const struct pan_so_stats *start, const struct pan_so_stats *end,
              uint64_t written, uint64_t needed, bool overflow)
{
   const struct pan_so_stats_result r = pan_so_stats_convert(start, end);

   CHECK(r.written == written);
   CHECK(r.needed == needed);
   CHECK(r.overflow == overflow);
}

/* so_stat_stream 的实测读数：四条流各发 4 个点，流 2 只容 2 条。 */
static void
test_per_stream(void)
{
   const struct pan_so_stats start = empty_stats();
   struct pan_so_stats end = empty_stats();

   /* 流 0、1、3：写出 4、需要 4、没截断 */
   end.gpu_written = 4;
   end.gpu_needed = 4;
   expect_stream(&start, &end, 4, 4, false);

   /* 流 2：缓冲只容 2 条，写出 2、需要 4，截断过一次 */
   struct pan_so_stats trunc = empty_stats();
   trunc.gpu_written = 2;
   trunc.gpu_needed = 4;
   trunc.gpu_overflow = 1;
   trunc.gpu_any_overflow = 1;
   expect_stream(&start, &trunc, 2, 4, true);
}

/* 顶点着色器的流输出也经几何链（内部直通几何着色器），由同一个 pre-GS 计数：一个
 * 只做流输出的顶点着色器对象画 6 个点、缓冲容得下，0 号流读到 6 / 6，与几何着色器
 * 写的同一套计数。 */
static void
test_vs_source(void)
{
   const struct pan_so_stats start = empty_stats();
   struct pan_so_stats end = empty_stats();

   end.gpu_written = 6;
   end.gpu_needed = 6;
   expect_stream(&start, &end, 6, 6, false);
}

/* tess_so 的实测：两个四边形补丁写满缓冲，截断成 33 个三角形，需要 64 个 */
static void
test_tess_truncated(void)
{
   const struct pan_so_stats start = empty_stats();
   struct pan_so_stats end = empty_stats();

   end.gpu_written = 33;
   end.gpu_needed = 64;
   end.gpu_overflow = 1;
   end.gpu_any_overflow = 1;

   expect_stream(&start, &end, 33, 64, true);

   /* 后面一笔没截断、整份写出：查询只算这一段，两个计数的差都不带截断 */
   const struct pan_so_stats mid = end;
   end.gpu_written += 64;
   end.gpu_needed += 64;
   expect_stream(&mid, &end, 64, 64, false);
}

/* 两次查询之间没人画：全 0、不溢出 */
static void
test_empty_window(void)
{
   struct pan_so_stats start = empty_stats();

   start.gpu_written = 40;
   start.gpu_needed = 40;
   start.gpu_overflow = 2;
   start.gpu_any_overflow = 3;

   expect_stream(&start, &start, 0, 0, false);
   CHECK(!pan_so_stats_any_overflow(&start, &start));
}

/* 32 位的计数只增不清，跨查询迟早绕回去：差值按无符号回绕算 */
static void
test_wraparound(void)
{
   struct pan_so_stats start = empty_stats();
   struct pan_so_stats end = empty_stats();

   start.gpu_written = 0xFFFFFFF0u;
   end.gpu_written = 0x10;
   start.gpu_needed = 0xFFFFFFF0u;
   end.gpu_needed = 0x10;
   /* 0x10 - 0xFFFFFFF0 = 32 */
   expect_stream(&start, &end, 32, 32, false);
}

/* 需要量从不动、写出量为 0 时也算溢出（这一笔的图元一个都没写出去） */
static void
test_not_written(void)
{
   const struct pan_so_stats start = empty_stats();
   struct pan_so_stats end = empty_stats();

   end.gpu_needed = 4;
   expect_stream(&start, &end, 0, 4, true);
}

/* 任一流的溢出谓词：跨流的截断次数之差 */
static void
test_any_overflow(void)
{
   struct pan_so_stats start = empty_stats();
   struct pan_so_stats end = empty_stats();

   /* 什么都没画 */
   CHECK(!pan_so_stats_any_overflow(&start, &end));

   /* 写满没截断：不溢出 */
   end.gpu_written = 4;
   end.gpu_needed = 4;
   CHECK(!pan_so_stats_any_overflow(&start, &end));

   /* 某一条流截断过：靠跨流的截断次数认出来 */
   end.gpu_any_overflow = 1;
   CHECK(pan_so_stats_any_overflow(&start, &end));

   /* 那次截断发生在查询开始之前：这一段没溢出 */
   start.gpu_any_overflow = 1;
   CHECK(!pan_so_stats_any_overflow(&start, &end));

   /* 32 位回绕 */
   start.gpu_any_overflow = 0xFFFFFFFEu;
   end.gpu_any_overflow = 0x02;
   CHECK(pan_so_stats_any_overflow(&start, &end));
}

/* DrawAuto 的顶点数。tess_so 的实测：截断缓冲里 99 条记录、每条 16 字节，
 * 0 号顶点缓冲的偏移是 0、步长 16，画出 99 个顶点。 */
static void
test_drawauto(void)
{
   /* 99 条记录 × 16 字节 = 1584 字节 */
   CHECK(pan_so_drawauto_vertices(1584, 1600, 0, 16) == 99);
   /* 目标末尾正好写满 */
   CHECK(pan_so_drawauto_vertices(1600, 1600, 0, 16) == 100);
   /* 0 号顶点缓冲的偏移是 16：少一个顶点 */
   CHECK(pan_so_drawauto_vertices(1584, 1600, 16, 16) == 98);
   /* 已写到的位置越过目标末尾：按末尾算（两份偏移交替时读到过期值时不会画多） */
   CHECK(pan_so_drawauto_vertices(4096, 1600, 0, 16) == 100);
   /* 不足一个顶点 */
   CHECK(pan_so_drawauto_vertices(8, 1600, 0, 16) == 0);
   /* 一个字节也没写 */
   CHECK(pan_so_drawauto_vertices(0, 1600, 0, 16) == 0);
   /* 偏移不小于已写到的位置 */
   CHECK(pan_so_drawauto_vertices(1600, 1600, 1600, 16) == 0);
   /* 0 号槽没有绑顶点缓冲（步长 0） */
   CHECK(pan_so_drawauto_vertices(1584, 1600, 0, 0) == 0);
   /* 余数丢掉，只画整顶点 */
   CHECK(pan_so_drawauto_vertices(1599, 1600, 0, 16) == 99);
   /* 大步长（一条记录 108 字节的顶点结构） */
   CHECK(pan_so_drawauto_vertices(108 * 7, 4096, 0, 108) == 7);
   /* D3D11 的步长上限 2048 字节（D3D11_SO_BUFFER_MAX_STRIDE_IN_BYTES）：几何链接受
    * 这一档的声明，记录按 2048 字节一条排。3 条整记录加半条：画 3 个顶点 */
   CHECK(pan_so_drawauto_vertices(2048 * 3 + 1024, 2048 * 4, 0, 2048) == 3);
   /* 步长 1024 与 1020 字节：8 位 dword 的旧上限（1020）两侧 */
   CHECK(pan_so_drawauto_vertices(1024 * 5, 1024 * 8, 0, 1024) == 5);
   CHECK(pan_so_drawauto_vertices(1020 * 5, 1024 * 8, 0, 1020) == 5);
   /* 已写到的位置接近 32 位最大值：0xFFFFFFF0 / 4 = 0x3FFFFFFC，不截断 */
   CHECK(pan_so_drawauto_vertices(UINT64_C(0xFFFFFFF0), UINT64_C(0xFFFFFFF0), 0,
                                 4) == 0x3FFFFFFCu);
}

/* 命令流的逐位除法与 CPU 的算式逐值相同（目标末尾不超过 2^31 − 1 的范围内）。输入
 * 取上面的实测与边界：tess_so 的 99 条 16 字节记录、2048 字节上限的步长、目标偏移
 * 非 0、偏移越过目标末尾、步长 0 与 1，以及接近 2^31 的目标末尾。 */
static void
test_drawauto_cs(void)
{
   static const struct {
      uint32_t offs, buffer_offset, buffer_size, vb_offset, stride;
   } cases[] = {
      {1584, 0, 1600, 0, 16},          /* tess_so 实测：99 个顶点 */
      {1600, 0, 1600, 0, 16},
      {1584, 0, 1600, 16, 16},
      {4096, 0, 1600, 0, 16},          /* 偏移越过目标末尾 */
      {8, 0, 1600, 0, 16},
      {0, 0, 1600, 0, 16},
      {1584, 0, 1600, 0, 0},           /* 步长 0 */
      {1599, 0, 1600, 0, 16},
      {108 * 7, 0, 4096, 0, 108},
      {2048 * 3 + 1024, 0, 2048 * 4, 0, 2048},
      {1020 * 5, 0, 1024 * 8, 0, 1020},
      {1584, 256, 1600, 256, 16},      /* 目标偏移与顶点缓冲偏移都是 256 */
      {1584, 256, 1600, 0, 16},
      {100, 0, 0x7FFFFF00u, 0, 1},     /* 步长 1：商的每一位都要试 */
      {0x7FFFFF00u, 0, 0x7FFFFF00u, 0, 1},
      {0x7FFFFF00u, 0, 0x7FFFFF00u, 12, 3},
      {0x40000000u, 0x10000000u, 0x60000000u, 0, 2048},
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const uint64_t filled =
         (uint64_t)cases[i].buffer_offset + cases[i].offs;
      const uint64_t end =
         (uint64_t)cases[i].buffer_offset + cases[i].buffer_size;

      CHECK(pan_so_drawauto_vertices_cs(cases[i].offs, cases[i].buffer_offset,
                                        cases[i].buffer_size,
                                        cases[i].vb_offset, cases[i].stride) ==
            pan_so_drawauto_vertices(filled, end, cases[i].vb_offset,
                                     cases[i].stride));
   }

   /* 起始位：stride << k 不超过 2^31 − 1 */
   CHECK(pan_so_drawauto_top_bit(1) == 30);
   CHECK(pan_so_drawauto_top_bit(16) == 26);
   CHECK(pan_so_drawauto_top_bit(2048) == 19);
}

/* 遮挡计数通道的归属（pan_oq_owner.h）：两个查询同时活动时按段计数，后开始
 * 的接管，先开始的在对方结束时拿回通道。 */
static void
test_oq_owner(void)
{
   struct pan_oq_owner o;

   /* 单独一个查询：开始即占有，结束即没有占有者 */
   memset(&o, 0, sizeof o);
   CHECK(!pan_oq_owner_active(&o));
   pan_oq_begin(&o, false);
   CHECK(pan_oq_owner_active(&o) && !pan_oq_owner_is_stats(&o));
   CHECK(pan_oq_owner_active(&o) && !pan_oq_owner_is_stats(&o));
   pan_oq_end(&o, false);
   CHECK(!pan_oq_owner_active(&o));

   memset(&o, 0, sizeof o);
   pan_oq_begin(&o, true);
   CHECK(pan_oq_owner_active(&o) && pan_oq_owner_is_stats(&o));
   pan_oq_end(&o, true);
   CHECK(!pan_oq_owner_active(&o));

   /* 遮挡先开始、统计后开始：统计接管；统计结束，通道还给遮挡（先开始的不停
    * 计数），遮挡结束才没有占有者。 */
   memset(&o, 0, sizeof o);
   pan_oq_begin(&o, false);
   pan_oq_begin(&o, true);
   CHECK(pan_oq_owner_active(&o) && pan_oq_owner_is_stats(&o));
   pan_oq_end(&o, true);
   CHECK(o.occlusion && !o.stats && !pan_oq_owner_is_stats(&o));
   pan_oq_end(&o, false);
   CHECK(!pan_oq_owner_active(&o));

   /* 统计先开始、遮挡后开始：遮挡接管；遮挡结束还给统计。 */
   memset(&o, 0, sizeof o);
   pan_oq_begin(&o, true);
   pan_oq_begin(&o, false);
   CHECK(pan_oq_owner_active(&o) && !pan_oq_owner_is_stats(&o));
   pan_oq_end(&o, false);
   CHECK(!o.occlusion && o.stats && pan_oq_owner_is_stats(&o));
   pan_oq_end(&o, true);
   CHECK(!pan_oq_owner_active(&o));

   /* 结束的不是通道的占有者：归属不变（统计仍记）。 */
   memset(&o, 0, sizeof o);
   pan_oq_begin(&o, false);
   pan_oq_begin(&o, true);
   pan_oq_end(&o, false);
   CHECK(!o.occlusion && o.stats && pan_oq_owner_is_stats(&o));
   pan_oq_end(&o, true);
   CHECK(!pan_oq_owner_active(&o));

   printf("pan_oq_owner: begin takes the channel, the earlier query gets it"
          " back when the later ends\n");
}

int
main(void)
{
   test_per_stream();
   test_vs_source();
   test_tess_truncated();
   test_empty_window();
   test_wraparound();
   test_not_written();
   test_any_overflow();
   test_drawauto();
   test_drawauto_cs();
   test_oq_owner();

   if (g_failures) {
      fprintf(stderr, "pan_so_stats_test: %d check(s) failed\n", g_failures);
      return 1;
   }

   printf("pan_so_stats_test: all checks passed\n");
   return 0;
}
