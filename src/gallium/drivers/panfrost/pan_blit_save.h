/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * u_blitter 内部绘制之前要保存的着色器阶段（纯逻辑，驱动与主机单测共用一份）。
 *
 * u_blitter 的清除与拷贝自己绘制一个矩形：绘制之前把几何、外壳、域三个阶段解绑
 *（u_blitter.c 的 blitter_set_common_draw_rect_state），绘制之后按调用方保存的值恢复
 * 绑定（util_blitter_restore_vertex_states）。哪几个阶段要解绑与恢复由屏幕的能力决定：
 * 几何阶段看 shader_caps[MESA_SHADER_GEOMETRY].max_instructions，外壳与域两个阶段看
 * shader_caps[MESA_SHADER_TESS_CTRL].max_instructions，非 0 即视为屏幕有这个阶段。
 * 屏幕有这个阶段而调用方没有保存时，u_blitter 在恢复之前断言失败
 *（blitter_check_saved_vertex_states）；断言关闭时，会把未保存的占位值作为着色器绑定。
 *
 * panfrost 在 v10 且几何着色器开关打开时报告外壳与域两个阶段（pan_screen.c 的
 * panfrost_init_shader_caps）。此后每个进程第一次内部绘制都要求保存这两个阶段，
 * 包括功能等级 10_1、从不绑定外壳与域的进程：保存的值是 NULL，恢复的也是 NULL。
 *
 * 四个阶段总是全部保存，不按屏幕能力分支：保存仅是记下指针，屏幕不报告某个阶段时
 * u_blitter 不读取也不恢复它。按能力分支就要与 u_blitter 的判据逐项保持一致，多出
 * 一处可能写错的地方。
 *
 * 仅依赖 u_blitter.h 的结构与内联保存函数，主机单测直接包含，无需创建屏幕。
 */
// 文档：D11-TESS-PAN

#ifndef PAN_BLIT_SAVE_H
#define PAN_BLIT_SAVE_H

#include "util/u_blitter.h"

/* 记下当前绑着的顶点、外壳、域与几何四个阶段的着色器（未编译的 CSO，可以为 NULL）。
 * 调用方在每一次 util_blitter_* 绘制之前调用。 */
static inline void
pan_blitter_save_shader_stages(struct blitter_context *blitter, void *vs,
                               void *tcs, void *tes, void *gs)
{
   util_blitter_save_vertex_shader(blitter, vs);
   util_blitter_save_tessctrl_shader(blitter, tcs);
   util_blitter_save_tesseval_shader(blitter, tes);
   util_blitter_save_geometry_shader(blitter, gs);
}

#endif /* PAN_BLIT_SAVE_H */
