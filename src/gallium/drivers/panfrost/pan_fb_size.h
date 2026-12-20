/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 帧缓冲的尺寸下限，以及视口与剪刀截到帧缓冲后的绘制范围。
 *
 * 帧缓冲的宽高来自 pipe_framebuffer_state。没有绑渲染目标与深度模板视图（只写流
 * 输出、只写可读写资源）时，前端 d3d10umd 在各功能等级都交非零的宽高（该等级的最大
 * 渲染目标尺寸）、1 层、采样数取强制采样数（OutputMerger.cpp 的 SetRenderTargets）；
 * gallium 的 pipe_framebuffer_state 对无附件帧缓冲也是这样约定的（宽高、层数与
 * samples 描述无附件时的光栅化范围）。驱动对无附件的批不做特殊处理：光栅化仍然
 * 进行，遮挡查询仍然计数 [参考:
 * D3D11.3 功能规范
 * "these values should be tabulated as normal even if there are no render targets
 * bound"]。
 *
 * 规则只有一条：绘制范围是视口与剪刀截到批的帧缓冲后的范围，范围为空的绘制不产生
 * 像素。批次建立时按 pan_fb_batch_size() 计算一次尺寸，记在 panfrost_batch::fb_size，
 * 下游都读这一个尺寸：
 *
 *   - 帧缓冲描述符的 width / height、frame_bounding_box 与 draw_extent
 *     （panfrost_batch_to_fb_info）与分块器描述符的 fb_width / fb_height
 *     （csf_emit_tiler_desc、panfrost_emit_tiler_desc）取它，两个字段的下限都是 1，
 *     上界取尺寸减 1（按 0 算会得到 0xffffffff）。别的前端交来宽或高为 0 的帧缓冲时
 *     尺寸取 1，只为满足这个下限；绘制范围仍按同一条规则截；
 *   - 绘制范围取 pan_fb_clip_range() 的返回值；
 *   - 片元作业前的绘制范围取 pan_fb_job_range() 的返回值，上界截到批的尺寸。
 *
 * 批的 key 保留前端给的原值，批的复用按 key 比较（util_framebuffer_state_equal），
 * 这里不改它。
 *
 * 本头只依赖 util/macros.h（仅宏）与 stdbool.h，用于主机单测直接包含，不需要创建
 * 屏幕。
 */
// 文档：D3D-GSSO-SO、D11-TESS-CHAIN

#ifndef PAN_FB_SIZE_H
#define PAN_FB_SIZE_H

#include <stdbool.h>

#include "util/macros.h"

/* 批次的帧缓冲尺寸，宽高都至少是 1（描述符字段的下限）。 */
struct pan_fb_batch_size {
   unsigned width;
   unsigned height;
};

/* 绘制范围 [minx, maxx) × [miny, maxy)，与硬件的剪刀、分块器一样上界不含。 */
struct pan_fb_range {
   unsigned minx;
   unsigned miny;
   unsigned maxx;
   unsigned maxy;
};

/* 批次建立帧缓冲状态时计算一次。宽或高为 0 时取 1。 */
static inline struct pan_fb_batch_size
pan_fb_batch_size(unsigned width, unsigned height)
{
   return (struct pan_fb_batch_size){
      .width = MAX2(width, 1u),
      .height = MAX2(height, 1u),
   };
}

/* 视口的浮点坐标截到 0 与帧缓冲宽高之间。视口与帧缓冲无交时得到 0。 */
static inline unsigned
pan_fb_clamp_viewport(float pos, unsigned dim)
{
   if (!(pos > 0.0f))
      return 0;
   return (unsigned)pos < dim ? (unsigned)pos : dim;
}

/* 两个范围取并（panfrost_batch_union_scissor；批建立时的初值是
 * {~0, ~0, 0, 0}）。 */
static inline struct pan_fb_range
pan_fb_union_range(struct pan_fb_range a, struct pan_fb_range b)
{
   return (struct pan_fb_range){
      .minx = MIN2(a.minx, b.minx),
      .miny = MIN2(a.miny, b.miny),
      .maxx = MAX2(a.maxx, b.maxx),
      .maxy = MAX2(a.maxy, b.maxy),
   };
}

/* 视口矩形（translate ± |scale|）与剪刀截到批的帧缓冲后的绘制范围。scissor 为
 * NULL 表示不做剪刀测试，四个值与 pipe_scissor_state 同义（上界不含）。
 *
 * 视口或剪刀与帧缓冲无交（上界为 0）时收成 [1, 1)：范围为空，整次绘制不产生片元。
 * 有没有附件不影响这一条：没有设视口（translate 与 scale 全 0）的无附件绘制同样
 * 得到空范围。 */
static inline struct pan_fb_range
pan_fb_clip_range(struct pan_fb_batch_size fb, float vp_minx, float vp_miny,
                  float vp_maxx, float vp_maxy,
                  const struct pan_fb_range *scissor)
{
   struct pan_fb_range range = {
      .minx = pan_fb_clamp_viewport(vp_minx, fb.width),
      .miny = pan_fb_clamp_viewport(vp_miny, fb.height),
      .maxx = pan_fb_clamp_viewport(vp_maxx, fb.width),
      .maxy = pan_fb_clamp_viewport(vp_maxy, fb.height),
   };

   if (scissor) {
      range.minx = MAX2(range.minx, scissor->minx);
      range.miny = MAX2(range.miny, scissor->miny);
      range.maxx = MIN2(range.maxx, scissor->maxx);
      range.maxy = MIN2(range.maxy, scissor->maxy);
   }

   if (!range.maxx || !range.maxy)
      return (struct pan_fb_range){.minx = 1, .miny = 1, .maxx = 1, .maxy = 1};

   return range;
}

/* 绘制范围换成硬件剪刀框：硬件剪刀框的上界是包含的，取上界减 1。
 *
 * 范围为空时不能直接减 1：pan_fb_clip_range 对视口未设或被剪空的批返回 [1, 1)，
 * 减 1 得到下界 1、上界 0 的反向框。反向框送进 RUN_IDVS 时，写在位置段里的流输出
 * 一条也没有写出：开发板上没设过视口、走剪空分支的流输出绘制全是零记录，同一程序
 * 设过视口之后的同类绘制都有记录。所以空范围收成下界那一格（上界取下界），与 PanVK
 * 打包剪刀框时"不让上界小于下界"的写法一致。这一格不代表有像素可画：剪空的批只
 * 派发写流输出的 IDVS，它的面剔除与像素着色器由 pan_csf.c 的 csf_emit_draw_state
 * 按 pan_tess_cull_idvs_cull_all 处理。 */
static inline struct pan_fb_range
pan_fb_scissor_box(struct pan_fb_range range)
{
   range.maxx = range.maxx > range.minx ? range.maxx - 1 : range.minx;
   range.maxy = range.maxy > range.miny ? range.maxy - 1 : range.miny;
   return range;
}

/* 片元作业前的绘制范围：把批累计的范围截到批的帧缓冲尺寸（上界不含）。分块坐标
 * 可能超出帧缓冲，不截会触发 TILE_RANGE_FAULT；上界大于下界由调用方断言。 */
static inline struct pan_fb_range
pan_fb_job_range(struct pan_fb_batch_size fb, struct pan_fb_range draw)
{
   draw.maxx = MIN2(draw.maxx, fb.width);
   draw.maxy = MIN2(draw.maxy, fb.height);
   return draw;
}

/* 范围为空：片元作业没有可画的东西。 */
static inline bool
pan_fb_range_empty(struct pan_fb_range range)
{
   return range.minx >= range.maxx || range.miny >= range.maxy;
}

/* 帧缓冲没有附件、或者这一笔整个被剪掉时，rast 段与片元的处置：绘制范围为空的这一笔
 * 判为不产生像素。
 *
 * 输入是这一笔在帧缓冲上的绘制范围宽高，取批累计的范围截到批的尺寸后的宽高
 * （pan_fb_job_range）。被视口或剪刀剪空、前端没有设视口（translate 与 scale 全 0）、
 * 批还没有绘制范围时都是 0。
 *
 * 输入取绘制范围宽高，不取帧缓冲宽高。决定有没有像素的是视口与剪刀截出来的绘制范围：
 * 16384×16384 的无附件帧缓冲里，视口落在里面时画得到像素（像素着色器写的可读写资源
 * 靠这些像素落盘），没有设视口时一个像素也画不到，两种形态的帧缓冲宽高相同。
 *
 * 附件数与"这一笔是否只写流输出"都不进这个判据。范围为空时像素没有可写的地方，有附件的
 * 批同样画不出像素；而几何链这一路上普通几何着色器的绘制必经 pan_gs.c 的
 * panfrost_gs_draw_supported，那里要求像素着色器已经编好（ctx->prog 的 MESA_SHADER_FRAGMENT
 * 非空），按"只写流输出"分岔会把开发板上"绑着像素着色器、范围为空"的这一笔判成仍然光栅化，
 * 把空范围留在批上，提交前的范围断言照旧失败。
 *
 * 两种结论：
 *
 *   - PAN_FB_RASTER：画得到像素，绘制范围按视口与剪刀，调用方不收范围；
 *   - PAN_FB_NO_PIXELS：绘制范围为空，本笔不产生像素。rast 段与片元作业仍要发出去（流输出
 *     的记录在 rast 的顶点段里写，分块的收尾与分块堆空闲块的回收在片元作业里），调用方
 *     （pan_cmdstream.c 的 panfrost_batch_empty_fb_rast_range）把绘制范围收成
 *     [0, 1)；硬件剪刀框取 pan_fb_scissor_box 收成的那一格，这一笔的面剔除与像素
 *     着色器见该函数的说明。
 *
 * D3D11 的流输出与光栅化无关，不绑渲染目标、像素着色器为空的绘制仍然写流输出记录、
 * 画面不变（参照设备 WARP 上同形的补丁绘制与几何着色器绘制都出记录）。
 */
enum pan_fb_raster_action {
   /* 画得到像素：仍然光栅化，绘制范围按视口与剪刀 */
   PAN_FB_RASTER,

   /* 绘制范围为空：本笔不产生像素，调用方把范围收成 [0, 1) */
   PAN_FB_NO_PIXELS,
};

static inline enum pan_fb_raster_action
pan_fb_raster_decide(unsigned drawn_width, unsigned drawn_height)
{
   return (drawn_width && drawn_height) ? PAN_FB_RASTER : PAN_FB_NO_PIXELS;
}

#endif /* PAN_FB_SIZE_H */
