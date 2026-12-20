/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 非多视图渲染里的 gl_ViewIndex。
 *
 * Vulkan 规范：渲染没有打开多视图（viewMask 为 0）时，着色器读到的 ViewIndex 是 0。
 * 后端对剩下的 load_view_index 按架构取数：v9 起读片元的层号寄存器（与
 * load_layer_id 同一条指令），v9 之前由驱动换成层号 sysval。这两种取法只在多视图
 * 渲染里成立：那里每个视图画进编号相同的层。非多视图的分层渲染里层号由 gl_Layer
 * 决定，与视图无关，照取就把层号当成了视图号。所以驱动在交给后端之前把非多视图
 * 渲染里的 load_view_index 换成常数 0，各架构、各图形阶段同一份。
 *
 * 函数放在头文件里：离线单测直接包含它，不链接按架构编的驱动文件。
 */
// 文档：VK-RAST-LVOUT

#ifndef PANVK_VIEW_INDEX_H
#define PANVK_VIEW_INDEX_H

#include <stdbool.h>
#include <stdint.h>

/* mesa 的 nir_builder.h 有一处缩进告警，与本文件无关；这里只关掉这一条 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop

static inline bool
panvk_lower_view_index_to_zero(nir_builder *b, nir_intrinsic_instr *intr,
                               UNUSED void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_view_index)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def_replace(&intr->def, nir_imm_zero(b, intr->def.num_components,
                                            intr->def.bit_size));
   return true;
}

/* view_mask 是编译这个着色器时渲染的 viewMask；没有管线状态的编译（驱动内部的
 * 着色器）传 0。view_mask 为 0 时把全部 load_view_index 换成 0，返回是否改了
 * 程序；不为 0 时一条指令都不改，返回 false。 */
static inline bool
panvk_nir_lower_view_index(nir_shader *nir, uint32_t view_mask)
{
   if (view_mask != 0)
      return false;

   return nir_shader_intrinsics_pass(nir, panvk_lower_view_index_to_zero,
                                     nir_metadata_control_flow, NULL);
}

/* 多视图渲染里的几何链：每个视图发一遍。
 *
 * 没有几何链的多视图绘制由硬件顶点着色器一次画完：nir_lower_multiview 把函数体
 * 包进按视图的循环，每个视图写一份位置，tiler 按 PRIMITIVE_FLAGS 的 view_mask
 * 逐位取一份、放进编号相同的层。绑了几何着色器（应用的或内部的）时，硬件顶点阶段
 * 是 rast 段，它只写一份位置，顶点（或域）着色器的软件变体在计算上执行。这种绘制
 * 拆成每个视图一遍：整条派发链与 rast 段各发一次，这一遍的 view_mask 只留这个
 * 视图的一位，软件变体从 sysval 读这一遍的视图号。于是软件变体的每条指令（包括
 * 写内存）按视图、按顶点各执行一次，rast 段与单视图渲染里的是同一份程序。
 *
 * 下面几个函数只看掩码与布尔值，驱动与离线单测共用。
 */

/* 这次绘制要逐个发的视图。返回 0 表示不拆：照渲染通道的 view_mask 发一次。 */
static inline uint32_t
panvk_gs_view_passes(bool gs_bound, uint32_t render_view_mask)
{
   return gs_bound ? render_view_mask : 0;
}

/* 一遍绘制写进 PRIMITIVE_FLAGS 的 view_mask。pass_view_mask 是这一遍的视图位，
 * 0 表示没有拆。 */
static inline uint32_t
panvk_view_pass_tiler_mask(uint32_t render_view_mask, uint32_t pass_view_mask)
{
   return pass_view_mask ? pass_view_mask : render_view_mask;
}

/* 一遍绘制里软件变体读到的视图号。没有拆时是 0：软件变体只在几何链里执行，多视图
 * 渲染里的几何链都拆，剩下的是非多视图渲染，视图号按规范是 0。 */
static inline uint32_t
panvk_view_pass_index(uint32_t pass_view_mask)
{
   return pass_view_mask ? (uint32_t)(ffs((int)pass_view_mask) - 1) : 0;
}

/* 编译时：这个顶点着色器变体做不做 nir_lower_multiview。软件变体不做，它按视图
 * 各派发一次；硬件变体在多视图渲染里做。 */
static inline bool
panvk_vs_variant_loops_views(uint32_t view_mask, bool sw_variant)
{
   return view_mask != 0 && !sw_variant;
}

struct panvk_sw_view_index_ctx {
   unsigned sysval_base;
   unsigned view_index_offset;
};

static inline bool
panvk_lower_sw_view_index(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   const struct panvk_sw_view_index_ctx *ctx = data;

   if (intr->intrinsic != nir_intrinsic_load_view_index)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def_replace(&intr->def,
                   nir_load_push_constant(b, 1, intr->def.bit_size,
                                          nir_imm_int(b, ctx->view_index_offset),
                                          .base = ctx->sysval_base));
   return true;
}

/* 多视图渲染里软件变体的 gl_ViewIndex：换成读 sysval 里这一遍的视图号（推常量
 * 基址 sysval_base、偏移 view_index_offset 处的一个 32 位字）。后端对
 * load_view_index 取的是片元的层号寄存器，计算上执行的软件变体没有这个值。 */
static inline bool
panvk_nir_lower_sw_view_index(nir_shader *nir, unsigned sysval_base,
                              unsigned view_index_offset)
{
   struct panvk_sw_view_index_ctx ctx = {
      .sysval_base = sysval_base,
      .view_index_offset = view_index_offset,
   };

   return nir_shader_intrinsics_pass(nir, panvk_lower_sw_view_index,
                                     nir_metadata_control_flow, &ctx);
}

#endif /* PANVK_VIEW_INDEX_H */
