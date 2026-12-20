/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 绘制准备里"硬件顶点阶段的推常量要不要重打包"的判定。
 *
 * cmd_prepare_draw_sysvals（panvk_vX_cmd_draw.c）先把这次绘制改过的图形 sysval
 * 记进脏位图，再与硬件顶点阶段读的 sysval 位图相与：有交集时置 VS_PUSH_UNIFORMS
 * 脏，推常量重打包。
 *
 * 硬件顶点阶段不一定是应用的顶点着色器：
 * - 绑了网格着色器时，硬件顶点阶段是网格的光栅段（PANVK_MS_VARIANT_RAST）。网格
 *   管线没有顶点着色器，命令缓冲状态里的顶点着色器指针是空指针，不能按顶点着色器
 *   取位图。光栅段的推常量另由 prepare_ms 每批重打包并置脏，这里取光栅段的位图
 *   只为让判定与实际运行的那一段一致。
 * - 其余绘制按顶点着色器的硬件变体取。几何着色器与细分的推常量由各自的准备函数
 *   每绘制重打包并置脏，不依赖这里的结果。
 *
 * 取不到位图（没有任何硬件顶点阶段的着色器）时按"要重打包"处理：多打包一次只多写
 * 一块推常量，少打包会让着色器读到上一次绘制的 sysval。
 *
 * 纯函数，驱动与离线单测共用（单测见 tests/panvk_draw_vertex_sysvals_test.c）。
 *
 * 文档：VK-GTS-MESH
 */

#ifndef PANVK_DRAW_VERTEX_SYSVALS_H
#define PANVK_DRAW_VERTEX_SYSVALS_H

#include <stdbool.h>
#include <stddef.h>

#include "util/bitset.h"

/* 硬件顶点阶段读的 sysval 位图。mesh_rast：绑了网格着色器时光栅段的位图，没有
 * 绑定时为 NULL。vs_hw：应用顶点着色器硬件变体的位图，没有绑定时为 NULL。网格、
 * 顶点两者都给出时取网格的：网格管线不运行顶点着色器。 */
static inline const BITSET_WORD *
panvk_draw_vertex_used_sysvals(const BITSET_WORD *mesh_rast,
                               const BITSET_WORD *vs_hw)
{
   return mesh_rast != NULL ? mesh_rast : vs_hw;
}

/* 硬件顶点阶段的推常量要不要重打包。used 是上面取出的位图，dirty 是这次绘制改过
 * 的 sysval，两者都是 words 个字。 */
static inline bool
panvk_draw_vertex_push_dirty(const BITSET_WORD *used, const BITSET_WORD *dirty,
                             unsigned words)
{
   if (used == NULL)
      return true;

   for (unsigned i = 0; i < words; i++) {
      if (used[i] & dirty[i])
         return true;
   }

   return false;
}

#endif
