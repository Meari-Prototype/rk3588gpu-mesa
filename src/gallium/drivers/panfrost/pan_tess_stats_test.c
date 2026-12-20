/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 管线统计 GPU 计数的单测（meson test，仅 x64 host）：计数缓冲的布局、输入装配统计
 * 内核按路径写哪几格（pan_ia_stats_addrs）、查询结果按开始与结束两份快照逐字段相减
 *（pan_pipeline_stats_convert，32 位按无符号回绕）。三者都是 pan_tess_stats.h 的
 * 静态函数，驱动与单测共用一份。本机没有能执行这些内核的设备，内核往计数缓冲里加数
 * 的效果由 apply_ia_stats 按 poly 的 poly_increment_counters 的写法在主机内存上做：
 * 顶点数 × 实例数加到 ia_vertices、vs_invocations 两个地址，图元数 × 实例数加到
 * ia_primitives、prims_a、prims_b 三个地址，地址为 0 的跳过
 * [参考: src/poly/geometry.h 的 poly_increment_counters 与 poly_increment_ia]。
 *
 * 真实输入取开发板实测的细分器输出绘制参数与探针读数（rk3588gpu-win/docs/d3d11/tessellation/
 * tessellator/testing.md 的"真实输入"一表）：三角域级别 4 是 72 个索引、19 个
 * 域点，四边形域级别 4 是 96 个索引、25 个域点，四边形域级别 5.4 那一笔（点拓扑
 * 的绘制）是 216、49 个域点，三角域级别 5.4 是 162（CPU 参照，域点数不核），等值
 * 线域级别 4 是 32 个索引（16 条线段）、20 个域点，四边形域级别 4 的点输出是 25 条
 * 记录。索引数换成 C 的图元数按细分输出的图元算：三角形除 3、线段除 2、点不除——
 * 前缀和内核按 poly_tess_params 的 points_mode / isolines 选同一个除数。
 * 文档：D11-TESS-DS
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pan_tess_stats.h"

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

/* 计数缓冲在 GPU 上的基址（任取一个 16 字节对齐的值）。apply_ia_stats 按地址减基址
 * 找到主机上的那一格 */
#define STATS_BASE UINT64_C(0x0000800012340000)

/* PIPE_STAT_QUERY_* 里 pre-GS 用到的四个取值（src/gallium/include/pipe/p_defines.h
 * 的 enum pipe_statistics_query_index，按声明次序 IA_VERTICES = 0 起数） */
#define STAT_GS_INVOCATIONS 3
#define STAT_GS_PRIMITIVES  4
#define STAT_C_INVOCATIONS  5
#define STAT_C_PRIMITIVES   6

static void
add_at(struct panfrost_gs_stats *s, uint64_t addr, uint32_t n)
{
   if (!addr)
      return;

   const uint64_t off = addr - STATS_BASE;

   CHECK(off < sizeof(*s) && off % 4 == 0);
   if (off >= sizeof(*s) || off % 4 != 0)
      return;

   uint32_t *word = (uint32_t *)((uint8_t *)s + off);
   *word += n;
}

/* 内核对一笔绘制的效果：vertices、prims 都已乘过实例数 */
static void
apply_ia_stats(struct panfrost_gs_stats *s, const struct pan_ia_stats_addrs *a,
               uint32_t vertices, uint32_t prims)
{
   add_at(s, a->ia_vertices, vertices);
   add_at(s, a->vs_invocations, vertices);
   add_at(s, a->ia_primitives, prims);
   add_at(s, a->prims_a, prims);
   add_at(s, a->prims_b, prims);
}

static struct panfrost_gs_stats
empty_stats(void)
{
   struct panfrost_gs_stats s;

   memset(&s, 0, sizeof(s));
   return s;
}

static struct pan_pipeline_stats_result
convert(const struct panfrost_gs_stats *start,
        const struct panfrost_gs_stats *end)
{
   struct pan_pipeline_stats_result r;

   memset(&r, 0xCD, sizeof(r));
   pan_pipeline_stats_convert(start, end, &r);
   return r;
}

/* 前四格的位置由 pre-GS 的 sysval 换算定死：4 × (PIPE_STAT_QUERY_* & 3) 字节。其余
 * 各格排在这四格之后，输入装配统计内核写的格不与它们重叠 */
static void
test_layout(void)
{
   CHECK(offsetof(struct panfrost_gs_stats, gs_primitives) ==
         4 * (STAT_GS_PRIMITIVES & 3));
   CHECK(offsetof(struct panfrost_gs_stats, c_invocations) ==
         4 * (STAT_C_INVOCATIONS & 3));
   CHECK(offsetof(struct panfrost_gs_stats, c_primitives) ==
         4 * (STAT_C_PRIMITIVES & 3));
   CHECK(offsetof(struct panfrost_gs_stats, gs_invocations) ==
         4 * (STAT_GS_INVOCATIONS & 3));

   CHECK(offsetof(struct panfrost_gs_stats, ds_invocations) >= 16);
   CHECK(offsetof(struct panfrost_gs_stats, ia_vertices) >= 16);
   CHECK(offsetof(struct panfrost_gs_stats, ia_primitives) >= 16);
   CHECK(offsetof(struct panfrost_gs_stats, vs_invocations) >= 16);
   CHECK(offsetof(struct panfrost_gs_stats, hs_invocations) >= 16);

   /* 查询快照按 32 位字拷贝（csf_emit_copy_words） */
   CHECK(sizeof(struct panfrost_gs_stats) % 4 == 0);
   CHECK(sizeof(struct panfrost_gs_stats) == 9 * 4);
}

/* 三种路径各写哪几格 */
static void
test_addrs(void)
{
   const uint64_t b = STATS_BASE;
   const uint64_t ia_v = b + offsetof(struct panfrost_gs_stats, ia_vertices);
   const uint64_t ia_p = b + offsetof(struct panfrost_gs_stats, ia_primitives);
   const uint64_t vs = b + offsetof(struct panfrost_gs_stats, vs_invocations);
   const uint64_t c_p = b + offsetof(struct panfrost_gs_stats, c_primitives);
   const uint64_t c_i = b + offsetof(struct panfrost_gs_stats, c_invocations);
   const uint64_t hs = b + offsetof(struct panfrost_gs_stats, hs_invocations);

   /* 三种路径的前三格相同 */
   const enum pan_ia_stats_path paths[] = {
      PAN_IA_STATS_DIRECT,
      PAN_IA_STATS_GS_CHAIN,
      PAN_IA_STATS_PATCHES,
   };

   for (unsigned i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
      const struct pan_ia_stats_addrs a = pan_ia_stats_addrs(b, paths[i]);

      CHECK(a.ia_vertices == ia_v);
      CHECK(a.vs_invocations == vs);
      CHECK(a.ia_primitives == ia_p);
   }

   /* 顶点着色器的输出直接进光栅化器：两格 C 由内核写 */
   struct pan_ia_stats_addrs a = pan_ia_stats_addrs(b, PAN_IA_STATS_DIRECT);
   CHECK(a.prims_a == c_p);
   CHECK(a.prims_b == c_i);

   /* 经几何链：两格 C 归 pre-GS，内核不写 */
   a = pan_ia_stats_addrs(b, PAN_IA_STATS_GS_CHAIN);
   CHECK(a.prims_a == 0);
   CHECK(a.prims_b == 0);

   /* 补丁：两格 C 归细分链，补丁数进 HSInvocations */
   a = pan_ia_stats_addrs(b, PAN_IA_STATS_PATCHES);
   CHECK(a.prims_a == hs);
   CHECK(a.prims_b == 0);

   /* 枚举之外的取值：只写前三格，不写 C 也不写外壳调用数 */
   a = pan_ia_stats_addrs(b, (enum pan_ia_stats_path)7);
   CHECK(a.ia_vertices == ia_v);
   CHECK(a.prims_a == 0);
   CHECK(a.prims_b == 0);
}

/* 一笔不带几何着色器的三角形列表：6 个顶点 × 2 个实例，4 个三角形。十个字段里只有
 * IA、VS 与两格 C 有数 */
static void
test_direct_draw(void)
{
   const struct panfrost_gs_stats start = empty_stats();
   struct panfrost_gs_stats end = start;
   const struct pan_ia_stats_addrs a =
      pan_ia_stats_addrs(STATS_BASE, PAN_IA_STATS_DIRECT);

   apply_ia_stats(&end, &a, 6 * 2, 2 * 2);

   const struct pan_pipeline_stats_result r = convert(&start, &end);
   CHECK(r.ia_vertices == 12);
   CHECK(r.vs_invocations == 12);
   CHECK(r.ia_primitives == 4);
   CHECK(r.c_invocations == 4);
   CHECK(r.c_primitives == 4);
   CHECK(r.gs_invocations == 0);
   CHECK(r.gs_primitives == 0);
   CHECK(r.hs_invocations == 0);
   CHECK(r.ds_invocations == 0);
}

/* 一笔经几何链的点列表：3 个点、几何着色器每个点输出 1 个三角形。C 只由 pre-GS 记
 *（输出的 3 个三角形），输入装配的 3 个点不进 C */
static void
test_gs_chain_draw(void)
{
   const struct panfrost_gs_stats start = empty_stats();
   struct panfrost_gs_stats end = start;
   const struct pan_ia_stats_addrs a =
      pan_ia_stats_addrs(STATS_BASE, PAN_IA_STATS_GS_CHAIN);

   apply_ia_stats(&end, &a, 3, 3);
   /* pre-GS 写的四格 */
   end.gs_invocations += 3;
   end.gs_primitives += 3;
   end.c_invocations += 3;
   end.c_primitives += 3;

   const struct pan_pipeline_stats_result r = convert(&start, &end);
   CHECK(r.ia_vertices == 3);
   CHECK(r.vs_invocations == 3);
   CHECK(r.ia_primitives == 3);
   CHECK(r.gs_invocations == 3);
   CHECK(r.gs_primitives == 3);
   CHECK(r.c_invocations == 3);
   CHECK(r.c_primitives == 3);
}

/* 补丁绘制：IA 图元与外壳调用数是补丁总数，DS 与 C 由细分器与细分前缀和写。期望值
 * 按 D3D 的字段语义给：HS 是补丁总数、DS 是细分器写出的域点数、C 的两格是细分输出的
 * 图元数 */
static void
test_patch_draws(void)
{
   const struct pan_ia_stats_addrs a =
      pan_ia_stats_addrs(STATS_BASE, PAN_IA_STATS_PATCHES);
   const struct panfrost_gs_stats start = empty_stats();
   struct panfrost_gs_stats end;
   struct pan_pipeline_stats_result r;

   /* 四边形域级别 4 的 1 个补丁（4 个控制点）：96 个索引是 32 个三角形、25 个域点 */
   end = start;
   apply_ia_stats(&end, &a, 4, 1);
   end.c_invocations += 32;
   end.c_primitives += 32;
   end.ds_invocations += 25;
   r = convert(&start, &end);
   CHECK(r.ia_vertices == 4 && r.vs_invocations == 4);
   CHECK(r.ia_primitives == 1 && r.hs_invocations == 1);
   CHECK(r.ds_invocations == 25);
   CHECK(r.c_invocations == 32 && r.c_primitives == 32);

   /* 三角域级别 4 的 2 个补丁（3 个控制点 × 2 个实例）：144 个索引是 48 个三角形、
    * 每个补丁 19 个域点 */
   end = start;
   apply_ia_stats(&end, &a, 3 * 2, 1 * 2);
   end.c_invocations += 48;
   end.c_primitives += 48;
   end.ds_invocations += 2 * 19;
   r = convert(&start, &end);
   CHECK(r.ia_vertices == 6 && r.vs_invocations == 6);
   CHECK(r.ia_primitives == 2 && r.hs_invocations == 2);
   CHECK(r.ds_invocations == 38);
   CHECK(r.c_invocations == 48 && r.c_primitives == 48);

   /* 等值线域级别 4 的 1 个补丁：32 个索引是 16 条线段、20 个域点 */
   end = start;
   apply_ia_stats(&end, &a, 4, 1);
   end.c_invocations += 16;
   end.c_primitives += 16;
   end.ds_invocations += 20;
   r = convert(&start, &end);
   CHECK(r.hs_invocations == 1 && r.ds_invocations == 20);
   CHECK(r.c_invocations == 16 && r.c_primitives == 16);

   /* 四边形域级别 4 的点输出：25 个索引是 25 个点（点不除），25 个域点 */
   end = start;
   apply_ia_stats(&end, &a, 4, 1);
   end.c_invocations += 25;
   end.c_primitives += 25;
   end.ds_invocations += 25;
   r = convert(&start, &end);
   CHECK(r.hs_invocations == 1 && r.ds_invocations == 25);
   CHECK(r.c_invocations == 25 && r.c_primitives == 25);

   /* 四边形域级别 5.4 的点拓扑那一笔：216 个索引是 72 个三角形（引擎侧的 points_mode
    * 为 0，索引数与三角形拓扑相同）、49 个域点 */
   end = start;
   apply_ia_stats(&end, &a, 4, 1);
   end.c_invocations += 72;
   end.c_primitives += 72;
   end.ds_invocations += 49;
   r = convert(&start, &end);
   CHECK(r.hs_invocations == 1 && r.ds_invocations == 49);
   CHECK(r.c_invocations == 72 && r.c_primitives == 72);

   /* 三角域级别 5.4 的一笔（Vulkan 侧记的 CPU 参照）：162 个索引是 54 个三角形；这个
    * 级别的三角域点数没有参照，域点数不加 */
   end = start;
   apply_ia_stats(&end, &a, 3, 1);
   end.c_invocations += 54;
   end.c_primitives += 54;
   r = convert(&start, &end);
   CHECK(r.hs_invocations == 1 && r.ds_invocations == 0);
   CHECK(r.c_invocations == 54 && r.c_primitives == 54);

   /* 没有绘制：全 0（空查询） */
   r = convert(&start, &start);
   CHECK(r.ia_vertices == 0 && r.ia_primitives == 0 && r.vs_invocations == 0);
   CHECK(r.hs_invocations == 0 && r.ds_invocations == 0);
   CHECK(r.c_invocations == 0 && r.c_primitives == 0);
}

/* 查询跨过多笔绘制、几种路径混在一起：差值只算这一段，两格 C 各路只加一遍 */
static void
test_query_window(void)
{
   struct panfrost_gs_stats start = empty_stats();
   const struct pan_ia_stats_addrs direct =
      pan_ia_stats_addrs(STATS_BASE, PAN_IA_STATS_DIRECT);
   const struct pan_ia_stats_addrs patches =
      pan_ia_stats_addrs(STATS_BASE, PAN_IA_STATS_PATCHES);
   const struct pan_ia_stats_addrs gs =
      pan_ia_stats_addrs(STATS_BASE, PAN_IA_STATS_GS_CHAIN);

   /* 查询之前已经画过：四边形域级别 4 的 4 个补丁 */
   apply_ia_stats(&start, &patches, 16, 4);
   start.c_invocations += 128;
   start.c_primitives += 128;
   start.ds_invocations += 100;

   /* 查询之内：一笔三角形列表（3 个顶点、1 个三角形）、三角域级别 4 的 2 个补丁、
    * 一笔经几何链的点列表（3 个点，几何着色器输出 3 个三角形） */
   struct panfrost_gs_stats end = start;
   apply_ia_stats(&end, &direct, 3, 1);
   apply_ia_stats(&end, &patches, 6, 2);
   end.c_invocations += 48;
   end.c_primitives += 48;
   end.ds_invocations += 38;
   apply_ia_stats(&end, &gs, 3, 3);
   end.gs_invocations += 3;
   end.gs_primitives += 3;
   end.c_invocations += 3;
   end.c_primitives += 3;

   const struct pan_pipeline_stats_result r = convert(&start, &end);
   CHECK(r.ia_vertices == 3 + 6 + 3);
   CHECK(r.vs_invocations == 3 + 6 + 3);
   CHECK(r.ia_primitives == 1 + 2 + 3);
   CHECK(r.hs_invocations == 2);
   CHECK(r.ds_invocations == 38);
   CHECK(r.gs_invocations == 3);
   CHECK(r.gs_primitives == 3);
   CHECK(r.c_invocations == 1 + 48 + 3);
   CHECK(r.c_primitives == 1 + 48 + 3);
}

/* 32 位计数只增不清，两次查询之间会回绕：每个字段的差都按无符号回绕算 */
static void
test_wraparound(void)
{
   struct panfrost_gs_stats start = empty_stats();
   struct panfrost_gs_stats end = empty_stats();

   start.ds_invocations = 0xFFFFFFF0u;
   end.ds_invocations = 0x10;
   start.c_invocations = 0xFFFFFFFEu;
   end.c_invocations = 0x02;
   start.c_primitives = 0xFFFFFFFDu;
   end.c_primitives = 0x03;
   start.ia_vertices = 0xFFFFFFFFu;
   end.ia_vertices = 0x00;
   start.vs_invocations = 0x80000000u;
   end.vs_invocations = 0x7FFFFFFFu;
   start.hs_invocations = 0xFFFFFFFCu;
   end.hs_invocations = 0x01;

   const struct pan_pipeline_stats_result r = convert(&start, &end);

   /* 0x10 - 0xFFFFFFF0 = 32、0x02 - 0xFFFFFFFE = 4、0x03 - 0xFFFFFFFD = 6、
    * 0 - 0xFFFFFFFF = 1、0x7FFFFFFF - 0x80000000 = 0xFFFFFFFF、
    * 0x01 - 0xFFFFFFFC = 5 */
   CHECK(r.ds_invocations == 32);
   CHECK(r.c_invocations == 4);
   CHECK(r.c_primitives == 6);
   CHECK(r.ia_vertices == 1);
   CHECK(r.vs_invocations == UINT64_C(0xFFFFFFFF));
   CHECK(r.hs_invocations == 5);
   CHECK(r.ia_primitives == 0);
}

int
main(void)
{
   test_layout();
   test_addrs();
   test_direct_draw();
   test_gs_chain_draw();
   test_patch_draws();
   test_query_window();
   test_wraparound();

   if (g_failures) {
      fprintf(stderr, "pan_tess_stats_test: %d check(s) failed\n", g_failures);
      return 1;
   }

   printf("pan_tess_stats_test: all checks passed\n");
   return 0;
}
