/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * src/poly 细分器（src/poly/cl/tessellator.h，PanVK 的细分器内核调用的同一
 * 份代码）在主机上的单测：补丁剔除、域点统计与细分之后的图元数。
 *
 * 流程照 PanVK 的细分链（csf/panvk_vX_cmd_gs.c 的细分一段）：先按计数模式
 * （POLY_TESS_MODE_COUNT）求每个补丁的索引数，在主机上做包含式前缀和、分出索引缓冲，
 * 再按带计数模式（POLY_TESS_MODE_WITH_COUNTS）细分。域点统计是细分器在分配域点时
 * 累加的 statistic（管线统计的 DSInvocations 取这一项）；图元数按 libpan 的
 * panlib_tess_prefix_sum 的算式由索引总数求出（三角与四边形除以 3，等值线除以 2），
 * 是管线统计 CInvocations 与 CPrimitives 在没有几何段时的值。
 *
 * 输入：
 *   - 剔除：开发板实测的 gts_tess_cull 五个三角补丁（d3d12probe -gts），第一条边的
 *     因子 0、-1、NaN（位型 0x7fc00000）、4、4，第五个补丁的内因子 NaN，其余因子 4。
 *   - 等值线：gts_tess_spacing 十份外壳的线密度、线细节与划分。
 *   - 统计：gts_tess_stats 的两个四边形补丁，整数划分、各因子 4。
 * 期望值按 D3D11.3 功能规范推出：任一边因子 <= 0 或 NaN 时剔除补丁（11.7.11.2）；内因子
 * NaN 按下界钳制、不剔除（11.7.11.3）；整数划分的段数是取整之后的因子，分数奇与分数偶
 * 取不小于因子的下一个奇数与偶数（11.7.10）；等值线的线密度按整数并钳到 [1, 64]
 * （11.7.11.2 末段），每条线 段数 + 1 个点、段数 条线段；三角与四边形域按同心环
 * 三角化（11.7.2、11.7.6）：各因子 4 时三角域 19 个点、24 个三角形，四边形域 25 个点、
 * 32 个三角形。
 *
 * 细分器是 OpenCL C；本测试先把它用到的几个 OpenCL 内建函数换成主机实现（浮点的
 * clamp、min、max 按 OpenCL 的 fmin/fmax 语义：一个操作数是 NaN 时取另一个），再经
 * tests/poly_host/ 下的替身头包含它。替身头里复制的枚举值、补丁号步长与三个结构体的
 * 字段偏移，在运行时与真头逐项比较（panvk_tessellator_host_layout.c 单独包含真头）。
 * 只测纯计算，不建设备。
 */
// 文档：VK-GTS-TESS

#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 先包含：细分器里的 #include "util/u_math.h" 因而不再展开 */
#include "util/u_math.h"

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

/* ---- OpenCL C 的主机替身 ---------------------------------------------------- */

#define global
#define private
#define constant

typedef unsigned int uint;
typedef unsigned char uchar;
typedef uint atomic_uint;

static inline int64_t
host_imin(int64_t a, int64_t b)
{
   return a < b ? a : b;
}

static inline int64_t
host_imax(int64_t a, int64_t b)
{
   return a > b ? a : b;
}

#undef min
#undef max
/* 浮点按 OpenCL 的 fmin/fmax：外壳输出的 NaN 因子在内因子钳制之前会进 max */
#define min(a, b) _Generic((a) + (b), float: fminf, double: fmin, default: host_imin)((a), (b))
#define max(a, b) _Generic((a) + (b), float: fmaxf, double: fmax, default: host_imax)((a), (b))
/* 细分器只对浮点因子用 clamp：NaN 钳到下界 */
#define clamp(x, lo, hi) fminf(fmaxf((x), (lo)), (hi))
#define mad(a, b, c)     ((a) * (b) + (c))
#define clz(x)           ((uint)__builtin_clz(x))
#define sub_sat(a, b)    ((a) > (b) ? (a) - (b) : 0u)

static inline uint
atomic_fetch_add(volatile atomic_uint *p, uint v)
{
   uint old = *p;

   *p = old + v;
   return old;
}

/* 细分器只在 DefineTriangle 里用 vstore3，写一个三角形的三个索引：
 * vstore3(ctx->index_bias + (uint3)(index0, index1, index2), 0, 目标)。三个分量的
 * 向量字面量是 OpenCL C 的语法，C 里会被当作逗号表达式。这里不展开第一个参数，
 * 按展开处（DefineTriangle 内）的同名变量写出同一组值。 */
#define vstore3(v_, off_, dst_)                                                \
   host_store_triangle((dst_) + 3 * (off_), ctx->index_bias, index0, index1,   \
                       index2)

static inline void
host_store_triangle(uint *dst, uint bias, int i0, int i1, int i2)
{
   dst[0] = bias + (uint)i0;
   dst[1] = bias + (uint)i1;
   dst[2] = bias + (uint)i2;
}

#include "panvk_tessellator_host_layout.h"

#define __OPENCL_VERSION__ 300
#include "poly/cl/tessellator.h"
#undef __OPENCL_VERSION__

/* ---- 运行一次细分 ------------------------------------------------------------ */

enum host_domain {
   HOST_TRI,
   HOST_QUAD,
   HOST_ISOLINE,
};

#define HOST_MAX_PATCHES 8
#define HOST_HEAP_BYTES  (1u << 20)

/* 每个补丁在外壳输出缓冲里的因子：外因子在 0～3，内因子在 4～5（细分器的读法） */
#define HOST_TCS_STRIDE_EL 8

struct host_run {
   uint32_t counts[HOST_MAX_PATCHES];  /* 计数模式写的每补丁索引数 */
   uint32_t total_indices;
   uint32_t statistic;                 /* 域点统计（DSInvocations） */
   uint32_t prims;                     /* 细分之后的图元数（裁剪两项） */
   bool drawn[HOST_MAX_PATCHES];       /* 细分器给这个补丁分配了域点 */
   struct poly_tess_point *coords;     /* 第一个补丁的域点 */
};

static uint8_t host_heap_mem[HOST_HEAP_BYTES];

static void
host_tessellate_ex(enum host_domain domain, enum poly_tess_partitioning part,
                   const float (*factors)[6], unsigned nr_patches,
                   bool points_mode, struct host_run *out)
{
   static float tcs[HOST_MAX_PATCHES * HOST_TCS_STRIDE_EL];
   static uint32_t counts[HOST_MAX_PATCHES];
   static uint32_t coord_allocs[HOST_MAX_PATCHES];
   struct poly_heap heap = {
      .base = host_heap_mem,
      .bottom = 0,
      .size = HOST_HEAP_BYTES,
   };
   uint32_t statistic = 0;

   memset(out, 0, sizeof(*out));
   memset(tcs, 0, sizeof(tcs));
   memset(counts, 0, sizeof(counts));
   memset(coord_allocs, 0, sizeof(coord_allocs));
   for (unsigned p = 0; p < nr_patches; p++)
      memcpy(&tcs[p * HOST_TCS_STRIDE_EL], factors[p], sizeof(factors[p]));

   struct poly_tess_params params = {
      .heap = &heap,
      .patch_coord_buffer = (struct poly_tess_point *)host_heap_mem,
      .coord_allocs = coord_allocs,
      .tcs_buffer = tcs,
      .counts = counts,
      .statistic = &statistic,
      .patches_per_instance = nr_patches,
      .tcs_stride_el = HOST_TCS_STRIDE_EL,
      .nr_patches = nr_patches,
      .partitioning = part,
      .points_mode = points_mode ? 1 : 0,
      .isolines = domain == HOST_ISOLINE,
      /* G5a 的补丁形态：32 个输入控制点、外壳输出 2 个控制点。等值线细分本身只读
       * 级别，这两个字段在这里按面板形态填上，确认点模式下不改变输出。 */
      .input_patch_size = points_mode ? 32 : 0,
      .output_patch_size = points_mode ? 2 : 0,
   };

   for (int pass = 0; pass < 2; pass++) {
      const enum poly_tess_mode mode =
         pass == 0 ? POLY_TESS_MODE_COUNT : POLY_TESS_MODE_WITH_COUNTS;

      if (pass == 1) {
         /* 包含式前缀和与索引缓冲（panlib_tess_prefix_sum 的主机版） */
         for (unsigned p = 0; p < nr_patches; p++)
            out->counts[p] = counts[p];
         for (unsigned p = 1; p < nr_patches; p++)
            counts[p] += counts[p - 1];
         out->total_indices = nr_patches ? counts[nr_patches - 1] : 0;
         params.index_buffer = (uint32_t *)(host_heap_mem +
            poly_heap_alloc_offs(&heap, out->total_indices * 4u));
         for (unsigned p = 0; p < nr_patches; p++)
            coord_allocs[p] = UINT32_MAX;
      }

      for (unsigned p = 0; p < nr_patches; p++) {
         if (domain == HOST_TRI)
            poly_tess_tri_process(&params, p, mode);
         else if (domain == HOST_QUAD)
            poly_tess_quad_process(&params, p, mode);
         else
            poly_tess_isoline_process(&params, p, mode);
      }
   }

   out->statistic = statistic;
   out->prims = domain == HOST_ISOLINE ? out->total_indices / 2
                                       : out->total_indices / 3;

   for (unsigned p = 0; p < nr_patches; p++)
      out->drawn[p] = coord_allocs[p] != UINT32_MAX;
   out->coords = coord_allocs[0] == UINT32_MAX
                    ? NULL
                    : (struct poly_tess_point *)host_heap_mem + coord_allocs[0];
}

static void
host_tessellate(enum host_domain domain, enum poly_tess_partitioning part,
                const float (*factors)[6], unsigned nr_patches,
                struct host_run *out)
{
   host_tessellate_ex(domain, part, factors, nr_patches, false, out);
}

static float
host_nan(void)
{
   const uint32_t bits = 0x7fc00000u; /* 开发板语料里 gts_tess_cull_vs 写的静默 NaN */
   float f;

   memcpy(&f, &bits, sizeof(f));
   return f;
}

/* ---- 剔除 -------------------------------------------------------------------- */

static void
test_cull(void)
{
   const float nan = host_nan();
   /* 三角域：外因子 U==0、V==0、W==0 在 0～2，内因子在 4 */
   const float cull[5][6] = {
      { 0.0f, 4.0f, 4.0f, 0.0f, 4.0f, 0.0f },
      { -1.0f, 4.0f, 4.0f, 0.0f, 4.0f, 0.0f },
      { nan, 4.0f, 4.0f, 0.0f, 4.0f, 0.0f },
      { 4.0f, 4.0f, 4.0f, 0.0f, 4.0f, 0.0f },
      { 4.0f, 4.0f, 4.0f, 0.0f, nan, 0.0f },
   };
   const float inside1[1][6] = {
      { 4.0f, 4.0f, 4.0f, 0.0f, 1.0f, 0.0f },
   };
   struct host_run all, one, ref;

   host_tessellate(HOST_TRI, POLY_TESS_PARTITIONING_INTEGER, cull, 5, &all);

   for (unsigned p = 0; p < 3; p++) {
      CHECK(all.counts[p] == 0, "cull patch %u: %u indices, want 0 (edge <= 0 or NaN)", p, all.counts[p]);
      CHECK(!all.drawn[p], "cull patch %u: domain points allocated, want none", p);
   }
   CHECK(all.counts[3] == 72, "cull patch 3: %u indices, want 72 (24 triangles)", all.counts[3]);
   /* 内因子 NaN 按下界 1 钳制、不剔除（规范 11.7.11.3），内区收成一个中心点：三条外边
    * 各 4 段与中心点缝成 12 个三角形。NaN 钳到下界依赖本文件替身 clamp 的 fmaxf 语义
    * （与 OpenCL 的 fmax 相同）；GPU 上的行为由开发板实测核对（-gts 的 gts_tess_cull）。 */
   CHECK(all.counts[4] == 36, "cull patch 4: %u indices, want 36 (inside NaN clamped to 1: 12 triangles)",
         all.counts[4]);

   /* 单补丁逐个运行：每补丁的域点统计 */
   host_tessellate(HOST_TRI, POLY_TESS_PARTITIONING_INTEGER, &cull[3], 1, &one);
   CHECK(one.statistic == 19, "cull patch 3: %u domain points, want 19", one.statistic);
   CHECK(one.prims == 24, "cull patch 3: %u triangles, want 24", one.prims);

   /* 内因子 NaN 按下界（整数划分为 1）钳制：结果与内因子 1 逐项相同 */
   host_tessellate(HOST_TRI, POLY_TESS_PARTITIONING_INTEGER, &cull[4], 1, &one);
   host_tessellate(HOST_TRI, POLY_TESS_PARTITIONING_INTEGER, inside1, 1, &ref);
   CHECK(one.counts[0] == ref.counts[0] && one.statistic == ref.statistic,
         "cull patch 4: inside NaN gives %u indices / %u points, inside 1 gives %u / %u",
         one.counts[0], one.statistic, ref.counts[0], ref.statistic);
   CHECK(one.statistic == 13, "cull patch 4: %u domain points, want 13", one.statistic);
   /* 规范 20.4.7：DSInvocations 落在 [13, 36]（不同域点数到每个三角形的每个顶点各一次） */
   CHECK(one.statistic >= 13 && one.statistic <= one.counts[0], "cull patch 4: DSInvocations %u outside [13, %u]",
         one.statistic, one.counts[0]);

   /* 五个一起：统计只计画出的两个补丁，图元数是两个之和 */
   CHECK(all.statistic == 19 + ref.statistic, "cull draw: %u domain points, want %u", all.statistic,
         19 + ref.statistic);
   CHECK(all.prims == 24 + ref.counts[0] / 3, "cull draw: %u triangles, want %u", all.prims,
         24 + ref.counts[0] / 3);

   /* 另两种域的剔除同一规则：四边形域与等值线任一边因子为 NaN 或 0 */
   const float quad_nan[1][6] = { { 4.0f, nan, 4.0f, 4.0f, 4.0f, 4.0f } };
   const float iso_zero[1][6] = { { 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f } };
   const float iso_nan[1][6] = { { nan, 3.0f, 0.0f, 0.0f, 0.0f, 0.0f } };

   host_tessellate(HOST_QUAD, POLY_TESS_PARTITIONING_INTEGER, quad_nan, 1, &one);
   CHECK(one.counts[0] == 0 && one.statistic == 0, "quad edge NaN: %u indices / %u points, want 0",
         one.counts[0], one.statistic);
   host_tessellate(HOST_ISOLINE, POLY_TESS_PARTITIONING_INTEGER, iso_zero, 1, &one);
   CHECK(one.counts[0] == 0 && one.statistic == 0, "isoline detail 0: %u indices / %u points, want 0",
         one.counts[0], one.statistic);
   host_tessellate(HOST_ISOLINE, POLY_TESS_PARTITIONING_INTEGER, iso_nan, 1, &one);
   CHECK(one.counts[0] == 0 && one.statistic == 0, "isoline density NaN: %u indices / %u points, want 0",
         one.counts[0], one.statistic);
}

/* ---- 等值线：gts_tess_spacing 的十份外壳 ------------------------------------- */

static void
test_isolines(void)
{
   static const struct {
      const char *name;
      enum poly_tess_partitioning part;
      float density, detail;
      unsigned lines, segs;
      bool exact_u; /* 整数划分：u 是 i/段数 的 16 位定点 */
   } cases[10] = {
      { "i3", POLY_TESS_PARTITIONING_INTEGER, 1.0f, 3.0f, 1, 3, true },
      { "i25", POLY_TESS_PARTITIONING_INTEGER, 1.0f, 2.5f, 1, 3, true },
      /* 2 的幂：外壳翻译成 Vulkan 时按整数划分（dxil-spirv 以 SpacingEqual 发出），
       * 规范同样规定硬件按整数执行 */
      { "p2", POLY_TESS_PARTITIONING_INTEGER, 1.0f, 3.0f, 1, 3, true },
      { "fo35", POLY_TESS_PARTITIONING_FRACTIONAL_ODD, 1.0f, 3.5f, 1, 5, false },
      { "fe45", POLY_TESS_PARTITIONING_FRACTIONAL_EVEN, 1.0f, 4.5f, 1, 6, false },
      { "i100", POLY_TESS_PARTITIONING_INTEGER, 1.0f, 100.0f, 1, 64, true },
      { "fe1", POLY_TESS_PARTITIONING_FRACTIONAL_EVEN, 1.0f, 1.0f, 1, 2, false },
      { "fo64", POLY_TESS_PARTITIONING_FRACTIONAL_ODD, 1.0f, 64.0f, 1, 63, false },
      { "d4", POLY_TESS_PARTITIONING_INTEGER, 4.0f, 1.0f, 4, 1, true },
      { "d70", POLY_TESS_PARTITIONING_INTEGER, 70.0f, 1.0f, 64, 1, true },
   };

   for (unsigned k = 0; k < 10; k++) {
      /* 等值线：factors[0] 是线密度、factors[1] 是线细节 */
      const float f[1][6] = { { cases[k].density, cases[k].detail, 0.0f, 0.0f, 0.0f, 0.0f } };
      const unsigned want_pts = cases[k].lines * (cases[k].segs + 1);
      const unsigned want_prims = cases[k].lines * cases[k].segs;
      struct host_run r;

      host_tessellate(HOST_ISOLINE, cases[k].part, f, 1, &r);
      CHECK(r.statistic == want_pts, "isoline %s: %u domain points, want %u", cases[k].name, r.statistic,
            want_pts);
      CHECK(r.total_indices == 2 * want_prims, "isoline %s: %u indices, want %u", cases[k].name,
            r.total_indices, 2 * want_prims);
      CHECK(r.prims == want_prims, "isoline %s: %u segments, want %u", cases[k].name, r.prims, want_prims);
      if (r.coords == NULL || r.statistic != want_pts)
         continue;

      /* 第一条线（v = 0）的 u：段数 + 1 个不同值，0 与 1 两端都在 */
      unsigned distinct = 0;
      uint32_t seen[65];
      bool exact = true;

      for (unsigned i = 0; i < cases[k].segs + 1; i++) {
         const struct poly_tess_point pt = r.coords[i];
         bool dup = false;

         CHECK(pt.v == 0, "isoline %s: first line point %u has v=0x%08x", cases[k].name, i, pt.v);
         for (unsigned j = 0; j < distinct; j++)
            dup |= seen[j] == pt.u;
         if (!dup)
            seen[distinct++] = pt.u;
         if (cases[k].exact_u) {
            const uint32_t want = (uint32_t)((double)i * 65536.0 / cases[k].segs + 0.5);
            exact &= pt.u == want;
         }
      }
      CHECK(distinct == cases[k].segs + 1, "isoline %s: %u distinct u, want %u", cases[k].name, distinct,
            cases[k].segs + 1);
      CHECK(exact, "isoline %s: u is not i/%u in 16-bit fixed point", cases[k].name, cases[k].segs);
   }
}

/* ---- 统计：gts_tess_stats 的两个四边形补丁 ----------------------------------- */

/* G5a：KHR-GL46.tessellation_shader.single.max_patch_vertices 的细分形态——
 * 32 顶点输入补丁、外壳输出 2 顶点、等值线、point_mode、六个级别都是 1.0。
 * 等值线在 1.0 时一条线两个域点，点模式下写两个索引且两个点都分到坐标；
 * 循环步数只由钳到 [1,64] 的级别决定，不随 32 顶点补丁变大。 */
static void
test_isolines_point_mode_patch32(void)
{
   const float f[1][6] = {
      { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f },
   };
   struct host_run r;

   host_tessellate_ex(HOST_ISOLINE, POLY_TESS_PARTITIONING_INTEGER, f, 1, true,
                      &r);
   CHECK(r.counts[0] == 2, "isoline point mode patch32: %u indices, want 2",
         r.counts[0]);
   CHECK(r.total_indices == 2,
         "isoline point mode patch32: %u total indices, want 2",
         r.total_indices);
   CHECK(r.statistic == 2,
         "isoline point mode patch32: %u domain points, want 2", r.statistic);
   CHECK(r.drawn[0] && r.coords != NULL,
         "isoline point mode patch32: no domain points allocated");
   if (r.coords != NULL) {
      CHECK(r.coords[0].u == 0 && r.coords[0].v == 0,
            "isoline point mode patch32: point 0 is (0x%08x, 0x%08x), want (0, 0)",
            r.coords[0].u, r.coords[0].v);
      CHECK(r.coords[1].u == 0x10000u && r.coords[1].v == 0,
            "isoline point mode patch32: point 1 is (0x%08x, 0x%08x), want "
            "(0x10000, 0)",
            r.coords[1].u, r.coords[1].v);
   }
}

static void
test_stats(void)
{
   const float quad4[2][6] = {
      { 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f },
      { 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f },
   };
   struct host_run r;

   host_tessellate(HOST_QUAD, POLY_TESS_PARTITIONING_INTEGER, quad4, 2, &r);
   CHECK(r.counts[0] == 96 && r.counts[1] == 96, "quad 4: %u and %u indices, want 96 each", r.counts[0],
         r.counts[1]);
   CHECK(r.statistic == 50, "quad 4 x2: %u domain points (DSInvocations), want 50", r.statistic);
   CHECK(r.prims == 64, "quad 4 x2: %u triangles (CInvocations), want 64", r.prims);
   /* 规范 20.4.7：DSInvocations 不少于不同域点数、不多于每个三角形的每个顶点各一次 */
   CHECK(r.statistic >= 50 && r.statistic <= r.total_indices, "quad 4 x2: DSInvocations %u outside [50, %u]",
         r.statistic, r.total_indices);
}

/* ---- A4.5：堆用尽不再 printf + abort --------------------------------------- */

/* 堆只留 64 字节，一个细分级 8 的三角形补丁的域点放不下：置溢出位、返回 0，
 * 输出绘制参数清零（后面的段看到 0 个索引与实例，这次绘制丢弃），进程继续。 */
static void
test_heap_overflow(void)
{
   static const float f[1][6] = { { 8.0f, 8.0f, 8.0f, 8.0f, 8.0f, 8.0f } };
   static float tcs[HOST_TCS_STRIDE_EL];
   static uint32_t indices[1024];
   static uint32_t counts[1];
   static uint32_t coord_allocs[1];
   uint32_t out_draws[5] = { 96, 1, 0, 0, 0 };
   struct poly_heap heap = {
      .base = host_heap_mem,
      .bottom = 0,
      .size = 64,
   };
   struct poly_tess_params params = {
      .heap = &heap,
      .patch_coord_buffer = (struct poly_tess_point *)host_heap_mem,
      .coord_allocs = coord_allocs,
      .out_draws = out_draws,
      .tcs_buffer = tcs,
      .counts = counts,
      .index_buffer = indices,
      .patches_per_instance = 1,
      .tcs_stride_el = HOST_TCS_STRIDE_EL,
      .nr_patches = 1,
      .partitioning = POLY_TESS_PARTITIONING_INTEGER,
   };

   memset(tcs, 0, sizeof(tcs));
   memcpy(tcs, f[0], sizeof(f[0]));
   memset(indices, 0, sizeof(indices));
   counts[0] = 0;
   coord_allocs[0] = UINT32_MAX;

   /* 先跑计数模式（不分配域点），再跑 WITH_COUNTS（分配域点失败）。 */
   poly_tess_tri_process(&params, 0, POLY_TESS_MODE_COUNT);
   CHECK(counts[0] > 0, "heap overflow: the count pass reports 0 indices");

   poly_tess_tri_process(&params, 0, POLY_TESS_MODE_WITH_COUNTS);

   CHECK(poly_heap_overflowed(&heap),
         "heap overflow: the overflow bit is not set");
   CHECK(coord_allocs[0] == 0, "heap overflow: coord_allocs[0] %u, want 0",
         coord_allocs[0]);
   for (unsigned i = 0; i < 5; i++) {
      CHECK(out_draws[i] == 0,
            "heap overflow: out_draws[%u] %u, want 0 (the draw is dropped)", i,
            out_draws[i]);
   }
}

/* ---- 替身头与真头的布局 ------------------------------------------------------ */

static void
test_layout(void)
{
   struct host_poly_layout real, shim;
   unsigned i = 0;

   host_poly_real_layout(&real);
   shim.partitioning_fractional_odd = POLY_TESS_PARTITIONING_FRACTIONAL_ODD;
   shim.partitioning_fractional_even = POLY_TESS_PARTITIONING_FRACTIONAL_EVEN;
   shim.partitioning_integer = POLY_TESS_PARTITIONING_INTEGER;
   shim.mode_count = POLY_TESS_MODE_COUNT;
   shim.mode_with_counts = POLY_TESS_MODE_WITH_COUNTS;
   shim.patch_id_stride = POLY_TES_PATCH_ID_STRIDE;
   shim.point_size = sizeof(struct poly_tess_point);
   shim.point_u = offsetof(struct poly_tess_point, u);
   shim.point_v = offsetof(struct poly_tess_point, v);
   shim.heap_base = offsetof(struct poly_heap, base);
   shim.heap_bottom = offsetof(struct poly_heap, bottom);
   shim.heap_size = offsetof(struct poly_heap, size);
#define HOST_POLY_SHIM_OFFSET(name)                                            \
   shim.params_offset[i++] = offsetof(struct poly_tess_params, name);
   HOST_POLY_TESS_PARAMS_FIELDS(HOST_POLY_SHIM_OFFSET)
#undef HOST_POLY_SHIM_OFFSET

   CHECK(real.partitioning_fractional_odd == shim.partitioning_fractional_odd &&
            real.partitioning_fractional_even == shim.partitioning_fractional_even &&
            real.partitioning_integer == shim.partitioning_integer,
         "poly_tess_partitioning differs: real %u/%u/%u shim %u/%u/%u", real.partitioning_fractional_odd,
         real.partitioning_fractional_even, real.partitioning_integer, shim.partitioning_fractional_odd,
         shim.partitioning_fractional_even, shim.partitioning_integer);
   CHECK(real.mode_count == shim.mode_count && real.mode_with_counts == shim.mode_with_counts,
         "poly_tess_mode differs");
   CHECK(real.patch_id_stride == shim.patch_id_stride, "POLY_TES_PATCH_ID_STRIDE real %u shim %u",
         real.patch_id_stride, shim.patch_id_stride);
   CHECK(real.point_size == shim.point_size && real.point_u == shim.point_u && real.point_v == shim.point_v,
         "poly_tess_point layout differs");
   CHECK(real.heap_base == shim.heap_base && real.heap_bottom == shim.heap_bottom &&
            real.heap_size == shim.heap_size,
         "poly_heap layout differs");
   for (unsigned f = 0; f < HOST_POLY_TESS_PARAMS_FIELD_COUNT; f++)
      CHECK(real.params_offset[f] == shim.params_offset[f], "poly_tess_params field %u: real offset %u shim %u", f,
            real.params_offset[f], shim.params_offset[f]);
}

int
main(void)
{
   test_layout();
   test_cull();
   test_isolines();
   test_isolines_point_mode_patch32();
   test_stats();
   test_heap_overflow();

   if (failures) {
      printf("panvk_tessellator_host: %d check(s) failed\n", failures);
      return 1;
   }
   printf("panvk_tessellator_host: all checks passed\n");
   return 0;
}
