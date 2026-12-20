/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 清除入口（pan_resource.c 的 panfrost_clear_render_target 与
 * panfrost_clear_depth_stencil）怎样把视图的层范围分段交给 u_blitter。
 *
 * u_blitter 只在能分层绘制时一次清多层：屏幕同时报 vs_instanceid 与
 * vs_layer_viewport，它才用实例号选层；否则一次只清第一层
 * [参考: src/gallium/auxiliary/util/u_blitter.c 的 has_layered
 * 的 num_layers]。panfrost 只在几何着色器模拟打开时报 vs_layer_viewport，所以：
 *   - 能分层绘制：每段最多 PAN_MAX_LAYERS 层（一个批能绑的层数）；
 *   - 不能分层绘制：每段一层，逐层清。
 * 一段只有一层时与不分层的清除逐条相同。
 *
 * 纯函数，只依赖 pan_viewport_array.h 的层范围类型。驱动与主机单测
 * pan_csf_layers_test.c 调用同一份。
 */
// 文档：D3D-GAL-PANF

#ifndef PAN_CLEAR_LAYERS_H
#define PAN_CLEAR_LAYERS_H

#include <stdbool.h>

#include "pan_viewport_array.h"

/* 每段的层数上限 */
static inline unsigned
pan_clear_layers_per_chunk(bool has_layered)
{
   return has_layered ? PAN_MAX_LAYERS : 1;
}

/* 段数 */
static inline unsigned
pan_clear_chunk_count(unsigned first_layer, unsigned last_layer,
                      bool has_layered)
{
   const unsigned per = pan_clear_layers_per_chunk(has_layered);

   return DIV_ROUND_UP(pan_layer_range_count(first_layer, last_layer), per);
}

/* 第 chunk 段的起止层，chunk 小于 pan_clear_chunk_count */
static inline struct pan_layer_range
pan_clear_chunk(unsigned first_layer, unsigned last_layer, unsigned chunk,
                bool has_layered)
{
   const unsigned per = pan_clear_layers_per_chunk(has_layered);
   const unsigned first = first_layer + chunk * per;

   /* 只有一段时原样交出视图的起止层（含没绑层范围时 last 小于 first 的占位） */
   if (pan_clear_chunk_count(first_layer, last_layer, has_layered) == 1)
      return (struct pan_layer_range){first_layer, last_layer};

   return (struct pan_layer_range){
      .first_layer = first,
      .last_layer = MIN2(last_layer, first + per - 1),
   };
}

#endif /* PAN_CLEAR_LAYERS_H */
