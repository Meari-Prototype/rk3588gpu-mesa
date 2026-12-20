/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9 填充模式下送光栅化的图元。只收 SDK 数值，不依赖 Windows/gallium。
 *
 * D3DRS_FILLMODE 只作用于三角形：点列表与线图元照原样画 [SDK: d3d9types.h 的
 * D3DFILLMODE]。前端不改写三角形绘制：三角形连同两面相同的填充模式交给驱动
 *（D3D9StateConvert.h 的 FillModeToPipe 写 fill_front 与 fill_back），panfrost 由多边形
 * 模式几何着色器把它们展开成边或顶点（照 PanVK 的 panvk_polygon_mode_gs.c），软件屏
 * 由 draw 模块的 unfilled 阶段展开。剔除在展开之前做，深度偏移按原三角形算一次。
 *
 * 前端只需要知道一件事：坐标环绕几何着色器（D3D9WrapGs.h）看到的图元。它绑在驱动的
 * 展开之前，看到的是三角形；点填充时每个三角形只剩三个顶点，点上没有插值，不需要
 * 坐标环绕，按点处理。
 * 文档：D9-DEV-STATE
 */
#ifndef D3D10UMD_D3D9_UNFILLED_H
#define D3D10UMD_D3D9_UNFILLED_H

namespace d3d10umd_d9unfilled {

/* D3DPRIMITIVETYPE [SDK: shared/d3d9types.h] */
static const unsigned PRIM_POINTLIST = 1;
static const unsigned PRIM_LINELIST = 2;
static const unsigned PRIM_LINESTRIP = 3;
static const unsigned PRIM_TRIANGLELIST = 4;
static const unsigned PRIM_TRIANGLESTRIP = 5;
static const unsigned PRIM_TRIANGLEFAN = 6;

/* D3DFILLMODE [SDK: shared/d3d9types.h] */
static const unsigned FILL_POINT = 1;
static const unsigned FILL_WIREFRAME = 2;
static const unsigned FILL_SOLID = 3;

/* 坐标环绕几何着色器看到的图元有几个顶点：1 点、2 线、3 三角形（与 D3D9Wrap.h 的
 * WRAP_PRIM_POINT、WRAP_PRIM_LINE、WRAP_PRIM_TRIANGLE 同值）；不是已知拓扑时为 0。
 * 三角形在线框下仍是 3：坐标环绕按三角形的三个顶点算，驱动随后把几何着色器输出的
 * 三角形展开成边，边上的纹理坐标与实心画这个三角形时相同 [推断：D3D9 文档按图元的
 * 顶点定义坐标环绕，没有单独写线框]。 */
inline unsigned
WrapPrimVertices(unsigned primitive_type, unsigned fill_mode)
{
   switch (primitive_type) {
   case PRIM_POINTLIST:
      return 1;
   case PRIM_LINELIST:
   case PRIM_LINESTRIP:
      return 2;
   case PRIM_TRIANGLELIST:
   case PRIM_TRIANGLESTRIP:
   case PRIM_TRIANGLEFAN:
      return fill_mode == FILL_POINT ? 1 : 3;
   default:
      return 0;
   }
}

} /* namespace d3d10umd_d9unfilled */

#endif
