/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 按到达光栅化的图元决定本次绘制是否打开硬件深度偏移。
 *
 * 规则：硬件深度偏移只作用于三角形，不作用于线与点图元。依据：
 * - D3D11.3 功能规范第 15.10 节："Depth Bias is not applied to any point or line
 *   primitives, except for lines drawn in wireframe mode"；第 15.13 节：按线框画的三角形
 *   仍按三角形算一次偏移，加到画成线的各条边上。
 * - gallium 的 offset_point、offset_line、offset_tri 按多边形的填充模式区分，分别对应按点、
 *   按线与实心填充的多边形（docs/gallium/cso/rasterizer.rst），不管线与点图元。
 * - Vulkan 规范的 Depth Bias 一节同样只对多边形的片元偏移。
 *
 * 填充模式为 LINE 或 POINT 的三角形由驱动的多边形模式几何着色器（pan_polygon_mode_gs.c）
 * 展开成边或顶点，原三角形的偏移由那份程序按三角形算好、加在输出顶点的深度上
 *（offset_tri 决定是否加），硬件不再加第二次。前端不再自己把三角形展开成线或点，所以
 * 到达光栅化的线与点要么是展开出来的（偏移已在着色器里），要么是真正的线、点图元
 *（不加），两种都不开硬件偏移。几何着色器模拟关着时填充模式为 LINE 或 POINT 的三角形
 * 按实心画，仍是三角形，照 offset_tri。
 *
 * Valhall 的深度模板描述符只有一个 depth_bias_enable，不区分图元，因此由驱动在每次绘制时
 * 按图元给出这一位。图元取几何着色器与曲面细分之后真正光栅化的那一种（调用方传
 * u_reduced_prim 之后的点、线、三角形三类）。
 *
 * 本头只依赖 gallium 的状态结构与 mesa 的图元枚举，供主机单测直接包含。
 */
// 文档：D3D-PIPE-STATE

#ifndef PAN_DEPTH_BIAS_H
#define PAN_DEPTH_BIAS_H

#include <stdbool.h>

#include "compiler/shader_enums.h"
#include "pipe/p_defines.h"
#include "pipe/p_state.h"

/* 光栅化状态 rast 下画 rast_prim（MESA_PRIM_POINTS、MESA_PRIM_LINES 或
 * MESA_PRIM_TRIANGLES）时是否打开硬件深度偏移：只有三角形照 offset_tri，线与点一律
 * 不开。其它取值按三角形处理，与 u_reduced_prim 的缺省分支一致。 */
static inline bool
pan_depth_bias_enable(const struct pipe_rasterizer_state *rast,
                      enum mesa_prim rast_prim)
{
   switch (rast_prim) {
   case MESA_PRIM_POINTS:
   case MESA_PRIM_LINES:
      return false;
   default:
      return rast->offset_tri;
   }
}

#endif /* PAN_DEPTH_BIAS_H */
