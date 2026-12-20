/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 多视口：着色器里按视口号取记录时的下标规则。
 *
 * 驱动有三处按视口号取数：顶点阶段的视口变换与片元阶段的逐视口裁剪框（编译器的
 * pan_nir_lower_viewport_index.c），多边形模式几何着色器的视口缩放
 * （panvk_polygon_mode_gs.c）。规则只在编译器的 pan_nir_viewport_array_index 一处，
 * 三处都调它，越界的视口号因此在各阶段落到同一个视口。
 */
// 文档：VK-RAST-VPORT

#ifndef PANVK_VIEWPORT_ARRAY_NIR_H
#define PANVK_VIEWPORT_ARRAY_NIR_H

/* mesa 的 nir_builder.h 有一处缩进告警，与本文件无关；这里只关掉这一条 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop
#include "panfrost/compiler/pan_nir.h"

/* 视口号 index 与活动视口个数 count 都是 32 位。返回取记录用的下标：index 按无符号
 * 数小于 count 时是 index，否则是 0。与 panvk_viewport_array.h 的
 * panvk_viewport_array_index 是同一条规则；Vulkan 规范把不小于 viewportCount 的
 * 视口号留给实现，这里取 0 号视口。count 为 0 时下标恒为 0。 */
static inline nir_def *
panvk_nir_viewport_array_index(nir_builder *b, nir_def *index, nir_def *count)
{
   return pan_nir_viewport_array_index(b, index, count);
}

#endif /* PANVK_VIEWPORT_ARRAY_NIR_H */
