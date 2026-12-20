/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 深度偏移按图元开关（pan_depth_bias.h）的 x64 主机单测。
 *
 * 判定与 pan_cmdstream.c 的 panfrost_emit_depth_stencil、panfrost_update_active_prim
 * 共用一份。光栅状态按两个前端实际填写的字段构造：
 * - D3D10/11（Rasterizer.cpp）：DepthBias 或 SlopeScaledDepthBias 非 0 时置 offset_tri 与
 *   offset_line，FillMode 两面同值；
 * - D3D9（D3D9Draw.cpp）：只置 offset_tri，FillMode 两面同值；线框与点填充的三角形照原样
 *   交给驱动，由多边形模式几何着色器展开（偏移在着色器里加）。
 * 偏移值取开发板实测：Unigine Tropics 画阴影图的光栅状态 DepthBias 125、
 * SlopeScaledDepthBias 2.437707、FillMode SOLID。
 * 文档：D3D-PIPE-STATE
 */

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "pan_depth_bias.h"

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

/* 按 D3D10/11 前端的写法构造：bias、slope 任一非 0 时置 offset_tri 与 offset_line */
static struct pipe_rasterizer_state
d3d11_rast(int bias, float slope, unsigned fill)
{
   struct pipe_rasterizer_state s;
   memset(&s, 0, sizeof(s));
   s.fill_front = fill;
   s.fill_back = fill;
   s.offset_units = (float)bias;
   s.offset_scale = slope;
   if (bias != 0 || slope != 0.0f) {
      s.offset_tri = 1;
      s.offset_line = 1;
   }
   return s;
}

/* 按 D3D9 前端的写法构造：只置 offset_tri */
static struct pipe_rasterizer_state
d3d9_rast(float bias, unsigned fill)
{
   struct pipe_rasterizer_state s;
   memset(&s, 0, sizeof(s));
   s.fill_front = fill;
   s.fill_back = fill;
   s.offset_units = bias;
   s.offset_tri = bias != 0.0f;
   return s;
}

static void
test_d3d11_solid(void)
{
   /* 开发板实测：Tropics 阴影图。三角形加偏移，真正的线、点图元不加 */
   const struct pipe_rasterizer_state s =
      d3d11_rast(125, 2.437707f, PIPE_POLYGON_MODE_FILL);

   CHECK(pan_depth_bias_enable(&s, MESA_PRIM_TRIANGLES));
   CHECK(!pan_depth_bias_enable(&s, MESA_PRIM_LINES));
   CHECK(!pan_depth_bias_enable(&s, MESA_PRIM_POINTS));

   /* 只给斜率偏移也算打开（规范：两项都为 0 才不偏移） */
   const struct pipe_rasterizer_state slope_only =
      d3d11_rast(0, -2.0f, PIPE_POLYGON_MODE_FILL);
   CHECK(pan_depth_bias_enable(&slope_only, MESA_PRIM_TRIANGLES));
   CHECK(!pan_depth_bias_enable(&slope_only, MESA_PRIM_LINES));
}

static void
test_no_bias(void)
{
   /* 两项都为 0：三类图元都不偏移，线框模式也一样 */
   const struct pipe_rasterizer_state solid =
      d3d11_rast(0, 0.0f, PIPE_POLYGON_MODE_FILL);
   const struct pipe_rasterizer_state wire =
      d3d11_rast(0, 0.0f, PIPE_POLYGON_MODE_LINE);

   CHECK(!pan_depth_bias_enable(&solid, MESA_PRIM_TRIANGLES));
   CHECK(!pan_depth_bias_enable(&solid, MESA_PRIM_LINES));
   CHECK(!pan_depth_bias_enable(&solid, MESA_PRIM_POINTS));
   CHECK(!pan_depth_bias_enable(&wire, MESA_PRIM_TRIANGLES));
   CHECK(!pan_depth_bias_enable(&wire, MESA_PRIM_LINES));
}

static void
test_d3d11_wireframe(void)
{
   /* FillMode WIREFRAME：前端交来三角形与 LINE 填充，驱动经多边形模式几何着色器
    * 展开成线、偏移加在几何着色器里，硬件看到的是线：不开（功能规范 15.10 节，线框
    * 的偏移只加一次）。三角形状态下（几何着色器模拟关着、没有展开）照 offset_tri。
    * 同一状态下画的真正线图元与点图元不加（功能规范 15.10 节） */
   const struct pipe_rasterizer_state s =
      d3d11_rast(1000, 0.0f, PIPE_POLYGON_MODE_LINE);

   CHECK(pan_depth_bias_enable(&s, MESA_PRIM_TRIANGLES));
   CHECK(!pan_depth_bias_enable(&s, MESA_PRIM_LINES));
   CHECK(!pan_depth_bias_enable(&s, MESA_PRIM_POINTS));
}

static void
test_d3d9_fill_modes(void)
{
   /* D3D9 线框：三角形照原样交给驱动，展开的线偏移在几何着色器里加，硬件不开；
    * 同一状态下的真正线图元不加；几何着色器模拟关着时按实心画的三角形照 offset_tri */
   const struct pipe_rasterizer_state wire =
      d3d9_rast(-1000.0f, PIPE_POLYGON_MODE_LINE);
   CHECK(!pan_depth_bias_enable(&wire, MESA_PRIM_LINES));
   CHECK(pan_depth_bias_enable(&wire, MESA_PRIM_TRIANGLES));
   CHECK(!pan_depth_bias_enable(&wire, MESA_PRIM_POINTS));

   /* D3D9 点填充：展开的点偏移在几何着色器里加，硬件不开 */
   const struct pipe_rasterizer_state point =
      d3d9_rast(-1000.0f, PIPE_POLYGON_MODE_POINT);
   CHECK(!pan_depth_bias_enable(&point, MESA_PRIM_POINTS));
   CHECK(!pan_depth_bias_enable(&point, MESA_PRIM_LINES));
   CHECK(pan_depth_bias_enable(&point, MESA_PRIM_TRIANGLES));

   /* D3D9 实心填充下画的线与点不偏移 */
   const struct pipe_rasterizer_state solid =
      d3d9_rast(-1000.0f, PIPE_POLYGON_MODE_FILL);
   CHECK(!pan_depth_bias_enable(&solid, MESA_PRIM_LINES));
   CHECK(!pan_depth_bias_enable(&solid, MESA_PRIM_POINTS));
   CHECK(pan_depth_bias_enable(&solid, MESA_PRIM_TRIANGLES));
}

static void
test_front_back_differ(void)
{
   /* gallium 允许两面填充模式不同：线与点仍不加，三角形照 offset_tri */
   struct pipe_rasterizer_state s =
      d3d11_rast(1000, 0.0f, PIPE_POLYGON_MODE_FILL);
   s.fill_back = PIPE_POLYGON_MODE_LINE;
   CHECK(!pan_depth_bias_enable(&s, MESA_PRIM_LINES));
   CHECK(!pan_depth_bias_enable(&s, MESA_PRIM_POINTS));
   CHECK(pan_depth_bias_enable(&s, MESA_PRIM_TRIANGLES));
}

static void
test_reduced_prim(void)
{
   /* 调用方传 u_reduced_prim 之后的值：条带、邻接与几何着色器、曲面细分的输出图元都归到
    * 三类之一。补丁与其它取值落到缺省分支，按三角形处理 */
   const struct pipe_rasterizer_state s =
      d3d11_rast(1000, 0.0f, PIPE_POLYGON_MODE_FILL);

   CHECK(!pan_depth_bias_enable(&s, u_reduced_prim(MESA_PRIM_LINE_STRIP)));
   CHECK(!pan_depth_bias_enable(&s, u_reduced_prim(MESA_PRIM_LINES_ADJACENCY)));
   CHECK(!pan_depth_bias_enable(&s, u_reduced_prim(MESA_PRIM_LINE_STRIP_ADJACENCY)));
   CHECK(!pan_depth_bias_enable(&s, u_reduced_prim(MESA_PRIM_POINTS)));
   CHECK(pan_depth_bias_enable(&s, u_reduced_prim(MESA_PRIM_TRIANGLE_STRIP)));
   CHECK(pan_depth_bias_enable(&s, u_reduced_prim(MESA_PRIM_TRIANGLES_ADJACENCY)));
   CHECK(pan_depth_bias_enable(&s, MESA_PRIM_PATCHES));
}

int
main(void)
{
   test_d3d11_solid();
   test_no_bias();
   test_d3d11_wireframe();
   test_d3d9_fill_modes();
   test_front_back_differ();
   test_reduced_prim();

   if (g_failures) {
      fprintf(stderr, "%d failure(s)\n", g_failures);
      return 1;
   }

   printf("pan_depth_bias: all checks passed\n");
   return 0;
}
