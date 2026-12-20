/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-CMD-GFX

#pragma once

#include <stdbool.h>

/* rk3588gpu-win：重心坐标与按顶点读的输入的绘制选路。
 *
 * 片元段读 BaryCoordKHR、BaryCoordNoPerspKHR 或带 PerVertexKHR 的输入时，这一笔
 * 绘制要经 rast 段：rast 段按输出图元展开，三个角各写单位向量与按顶点读的值的
 * 副本（选项见 poly_gs_debug 的 barycentric、per_vertex_slots）。没有应用的几何
 * 着色器时绑内部直通几何着色器；有细分时它接在细分链之后；有应用几何着色器时
 * 用它的 rast，变体在编制时已带这两项。
 *
 * 本文件不依赖 PAN_ARCH，只判标志；绘制一侧（csf/panvk_vX_cmd_gs.c 的
 * cmd_gs_bind_passthrough）与离线单测共用。
 */
enum panvk_bary_source {
   /* 片元段不读这两类输入：绘制与没有这项能力时相同。 */
   PANVK_BARY_NONE,

   /* 绑内部直通几何着色器，源阶段是顶点着色器。 */
   PANVK_BARY_PASSTHROUGH,

   /* 用应用几何着色器的 rast，绘制时不换绑。 */
   PANVK_BARY_APP_GS,

   /* 细分链之后绑内部直通几何着色器，源阶段是域着色器。 */
   PANVK_BARY_TES,

   /* 多边形模式不是 FILL：规范说重心坐标未定义，这次绘制照多边形模式原有的走
    * 法，本实现不另处理。 */
   PANVK_BARY_POLYGON_MODE,
};

/* 片元段读重心坐标或按顶点输入（fs_reads）时，按管线状态与绑定的着色器选路：
 * 有应用几何着色器时用它的 rast；有细分时绑域着色器的直通几何着色器；其余绑
 * 顶点着色器的直通几何着色器。多边形模式不是 FILL 时返回 PANVK_BARY_POLYGON_MODE，
 * 调用方不换绑。 */
static inline enum panvk_bary_source
panvk_bary_route(bool fs_reads, bool has_app_gs, bool has_tess,
                 bool polygon_mode_non_fill)
{
   if (!fs_reads)
      return PANVK_BARY_NONE;

   if (polygon_mode_non_fill)
      return PANVK_BARY_POLYGON_MODE;

   if (has_app_gs)
      return PANVK_BARY_APP_GS;

   return has_tess ? PANVK_BARY_TES : PANVK_BARY_PASSTHROUGH;
}
