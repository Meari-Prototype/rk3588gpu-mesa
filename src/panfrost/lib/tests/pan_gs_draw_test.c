/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * pan_gs_draw_test.c --
 *    几何着色器直接绘制的光栅化段数量与 32 位判定（pan_gs_draw.h）的 PC 单测。gallium
 *    驱动（pan_gs.c 的 panfrost_gs_plan_init）与 PanVK（panvk_cmd_gs_params.h）都调
 *    这一份。
 *      1. 四种形状的 rast 索引数与实例数（pan_gs_rast_vertices64 / instances64）；
 *      2. 动态索引形状的索引值上界（pan_gs_index_value_end64），含四条流时
 *         index_value_stride = pot(vertices_out) × 4 的例子；其余形状与空绘制为 0；
 *      3. pan_gs_rast_indices_fit 的边界：索引值上界恰为 0xFFFFFFFF 放得下（最大索引
 *         0xFFFFFFFE 不是重启值）、0x100000000 放不下、索引数 0x100000000 先报索引数；
 *      4. gallium 原来的 index_span 判定会放过、新判定拒绝的多流例子（这是 pan_gs.c
 *         改用共用判定时有意的行为变化：原式漏了流号乘数）。
 *
 *    构建：lib/meson.build 的 pan_gs_draw；只 #include pan_gs_draw.h（带进
 *    poly/geometry.h 与 util/u_math.h），不链 panfrost 的库。
 * 文档：D3D-GSSO-GS、VK-GTS-GEOM
 */

#include "pan_gs_draw.h"

#include <inttypes.h>
#include <stdio.h>

static int g_failures;
static unsigned g_checks;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      g_checks++;                                                              \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);                 \
         fprintf(stderr, __VA_ARGS__);                                         \
         fprintf(stderr, "\n");                                                \
         g_failures++;                                                         \
      }                                                                        \
   } while (0)

static void
test_rast_counts(void)
{
   /* max_indices 6、每实例图元 5、实例 7 */
   static const struct {
      enum poly_gs_shape shape;
      uint64_t vertices, instances;
   } cases[] = {
      {POLY_GS_SHAPE_DYNAMIC_INDEXED, 6 * 5 * 7, 1},
      {POLY_GS_SHAPE_STATIC_INDEXED, 6, 5 * 7},
      {POLY_GS_SHAPE_STATIC_PER_PRIM, 6, 5 * 7},
      {POLY_GS_SHAPE_STATIC_PER_INSTANCE, 6 * 5, 7},
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const uint64_t v = pan_gs_rast_vertices64(cases[i].shape, 6, 5, 7);
      const uint64_t n = pan_gs_rast_instances64(cases[i].shape, 6, 5, 7);

      CHECK(v == cases[i].vertices && n == cases[i].instances,
            "shape %d: rast %" PRIu64 " x %" PRIu64 ", want %" PRIu64 " x %" PRIu64,
            (int)cases[i].shape, v, n, cases[i].vertices, cases[i].instances);
   }

   /* 64 位不回绕：2^20 × 2^16 × 2^10 = 2^46 */
   CHECK(pan_gs_rast_vertices64(POLY_GS_SHAPE_DYNAMIC_INDEXED, 1u << 20, 1u << 16,
                                1u << 10) == (1ull << 46),
         "dynamic 2^46");
   CHECK(pan_gs_rast_instances64(POLY_GS_SHAPE_STATIC_PER_PRIM, 1, 0xFFFFFFFFu,
                                 0xFFFFFFFFu) == 0xFFFFFFFFull * 0xFFFFFFFFull,
         "static per prim instances 64-bit");
}

static void
test_index_value_end(void)
{
   /* 四条流、vertices_out 3：stride = pot(3) × 4 = 16；每实例图元 5（pot 8）、实例 3：
    * ((3 - 1) × 8 + 5) × 16 = 336 */
   CHECK(pan_gs_index_value_end64(POLY_GS_SHAPE_DYNAMIC_INDEXED, 4 * 4, 5, 3) == 336,
         "four streams end %" PRIu64,
         pan_gs_index_value_end64(POLY_GS_SHAPE_DYNAMIC_INDEXED, 4 * 4, 5, 3));
   /* 一条流同一绘制：stride 4 → 84 */
   CHECK(pan_gs_index_value_end64(POLY_GS_SHAPE_DYNAMIC_INDEXED, 4, 5, 3) == 84,
         "one stream end");
   /* 每实例图元数是 2 的幂时不放大 */
   CHECK(pan_gs_index_value_end64(POLY_GS_SHAPE_DYNAMIC_INDEXED, 2, 8, 4) ==
            (3 * 8 + 8) * 2,
         "pot prims end");
   /* 其余形状、空绘制为 0 */
   CHECK(pan_gs_index_value_end64(POLY_GS_SHAPE_STATIC_INDEXED, 16, 5, 3) == 0,
         "static indexed end");
   CHECK(pan_gs_index_value_end64(POLY_GS_SHAPE_STATIC_PER_PRIM, 16, 5, 3) == 0,
         "static per prim end");
   CHECK(pan_gs_index_value_end64(POLY_GS_SHAPE_STATIC_PER_INSTANCE, 16, 5, 3) == 0,
         "static per instance end");
   CHECK(pan_gs_index_value_end64(POLY_GS_SHAPE_DYNAMIC_INDEXED, 16, 0, 3) == 0,
         "no prims end");
   CHECK(pan_gs_index_value_end64(POLY_GS_SHAPE_DYNAMIC_INDEXED, 16, 5, 0) == 0,
         "no instances end");
}

static void
test_indices_fit(void)
{
   uint64_t fail = 0xDEADull;
   enum pan_gs_index_fit r;

   /* 索引值上界恰为 0xFFFFFFFF：stride 3、每实例图元 5（pot 8）、
    * 实例 178956971：((178956971 - 1) × 8 + 5) × 3 = 0xFFFFFFFF；索引数 894784855 */
   r = pan_gs_rast_indices_fit(POLY_GS_SHAPE_DYNAMIC_INDEXED, 1, 3, 5, 178956971u,
                               &fail);
   CHECK(pan_gs_index_value_end64(POLY_GS_SHAPE_DYNAMIC_INDEXED, 3, 5, 178956971u) ==
            0xFFFFFFFFull,
         "end exactly 0xFFFFFFFF");
   CHECK(r == PAN_GS_INDEX_FIT_OK && fail == 0xDEADull,
         "end 0xFFFFFFFF: fit %d fail %" PRIu64 ", want ok (untouched)", (int)r, fail);

   /* 索引值上界 0x100000000：stride 2、每实例图元 1、实例 2^31；索引数 2^31 */
   r = pan_gs_rast_indices_fit(POLY_GS_SHAPE_DYNAMIC_INDEXED, 1, 2, 1, 1u << 31,
                               &fail);
   CHECK(r == PAN_GS_INDEX_FIT_INDEX_VALUE && fail == 0x100000000ull,
         "end 2^32: fit %d fail %" PRIu64 ", want index value 4294967296", (int)r,
         fail);

   /* 索引数 0x100000000 先报索引数（索引值上界同样放不下）：max_indices 2 */
   r = pan_gs_rast_indices_fit(POLY_GS_SHAPE_DYNAMIC_INDEXED, 2, 2, 1, 1u << 31,
                               &fail);
   CHECK(r == PAN_GS_INDEX_FIT_RAST_VERTICES && fail == 0x100000000ull,
         "count 2^32: fit %d fail %" PRIu64 ", want rast vertices 4294967296",
         (int)r, fail);

   /* 索引数恰为 0xFFFFFFFF 放得下（静态形状不判索引值） */
   fail = 0xDEADull;
   r = pan_gs_rast_indices_fit(POLY_GS_SHAPE_STATIC_PER_INSTANCE, 0xFFFFFFFFu, 64, 1,
                               1000, &fail);
   CHECK(r == PAN_GS_INDEX_FIT_OK && fail == 0xDEADull, "static count 0xFFFFFFFF");
   r = pan_gs_rast_indices_fit(POLY_GS_SHAPE_STATIC_PER_INSTANCE, 0x80000000u, 64, 2,
                               1, &fail);
   CHECK(r == PAN_GS_INDEX_FIT_RAST_VERTICES && fail == 0x100000000ull,
         "static per instance count 2^32");
}

/* gallium 原来的判定（pan_gs.c 的 panfrost_gs_plan_init，改前）：
 *    index_span = pot(每实例图元数) × pot(vertices_out × invocations) × pot(实例数)，
 *    index_span > 2^32 时拒。
 * 它漏了流号乘数（poly_gs_info::index_value_stride 里的 stream_multiplier）。 */
static uint64_t
old_gallium_index_span(uint32_t prims, uint32_t vout_x_invocations,
                       uint32_t instances)
{
   return ((uint64_t)1 << util_logbase2_ceil(prims)) *
          util_next_power_of_two(MAX2(vout_x_invocations, 1)) *
          util_next_power_of_two(instances);
}

static void
test_multistream_change(void)
{
   /* 点输出、vertices_out 4、invocations 1、四条流：index_value_stride = 4 × 4 = 16，
    * max_indices 4；每实例图元 2^18、实例 2^10。索引数 4 × 2^28 = 2^30 放得下。
    * 原式 index_span = 2^18 × 4 × 2^10 = 2^30，不大于 2^32，放过；真实的索引值上界
    * ((2^10 - 1) × 2^18 + 2^18) × 16 = 2^32 > 0xFFFFFFFF：32 位索引回绕。新判定拒。 */
   const uint32_t prims = 1u << 18, instances = 1u << 10;
   uint64_t fail = 0;

   CHECK(old_gallium_index_span(prims, 4, instances) <= (1ull << 32),
         "old formula passes: span %" PRIu64, old_gallium_index_span(prims, 4, instances));

   const enum pan_gs_index_fit r = pan_gs_rast_indices_fit(
      POLY_GS_SHAPE_DYNAMIC_INDEXED, 4, 16, prims, instances, &fail);

   CHECK(r == PAN_GS_INDEX_FIT_INDEX_VALUE && fail == (1ull << 32),
         "multistream: fit %d fail %" PRIu64 ", want index value 4294967296", (int)r,
         fail);

   /* 同一绘制只有一条流：stride 4，上界 2^30，新判定也放过 */
   CHECK(pan_gs_rast_indices_fit(POLY_GS_SHAPE_DYNAMIC_INDEXED, 4, 4, prims,
                                 instances, &fail) == PAN_GS_INDEX_FIT_OK,
         "single stream fits");
}

int
main(void)
{
   test_rast_counts();
   test_index_value_end();
   test_indices_fit();
   test_multistream_change();

   if (g_failures) {
      fprintf(stderr, "pan_gs_draw: %d of %u checks FAILED\n", g_failures, g_checks);
      return 1;
   }
   printf("pan_gs_draw: %u checks passed\n", g_checks);
   return 0;
}
