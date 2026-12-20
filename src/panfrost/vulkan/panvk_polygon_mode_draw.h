/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-RAST-FILL

/* 线框与点填充的绘制转储（环境变量 PANVK_DEBUG 含 polygon_mode_draw 时才有）。
 *
 * 用途：位置记录证明两次绘制交给硬件的位置逐位相同时，剩下的差别只能在这次
 * 绘制的硬件状态里。驱动填的参数可以离线核；这份转储取的是命令流在 GPU 上执行
 * 到那条 RUN_IDVS 时寄存器里实际的值，以及寄存器指向的 tiler 描述符。
 *
 * 做法：光栅化段那次 RUN_IDVS 发出之后，命令流把 IDVS 的 0～60 号寄存器存进
 * 转储缓冲的第 0～60 个字，再从 TILER_CTX 寄存器指向的地址读 tiler 描述符的
 * 前 16 个字，存进第 64～79 个字。RUN_IDVS 在发出时读寄存器，紧接着存下的就是
 * 它用的值。命令缓冲重置或销毁时 CPU 读回，按字段写进日志。命令流没有执行到
 * 那里时缓冲保持全 0，日志写 "not captured"。
 *
 * 着色器、分配与命令流的其余部分不变；只多一块命令缓冲内存与十来条存取指令。 */

#ifndef PANVK_POLYGON_MODE_DRAW_H
#define PANVK_POLYGON_MODE_DRAW_H

#include <stdint.h>

#define PANVK_POLYGON_MODE_DRAW_SR_COUNT     61u
#define PANVK_POLYGON_MODE_DRAW_TILER_OFFSET 64u
#define PANVK_POLYGON_MODE_DRAW_TILER_WORDS  16u
#define PANVK_POLYGON_MODE_DRAW_WORDS                                          \
   (PANVK_POLYGON_MODE_DRAW_TILER_OFFSET + PANVK_POLYGON_MODE_DRAW_TILER_WORDS)

/* 一次绘制的转储与 CPU 一侧记下的几项。 */
struct panvk_polygon_mode_draw_dump {
   /* 进程内第几次记录的绘制，与位置记录的序号相同。 */
   unsigned serial;

   /* 转储缓冲，PANVK_POLYGON_MODE_DRAW_WORDS 个字。 */
   const uint32_t *words;

   /* RUN_IDVS 指令里的 PRIMITIVE_FLAGS 覆盖位（不在寄存器里，由 CPU 记下）。 */
   uint32_t flags_override;

   /* 驱动交给光栅化段的视口变换 sysval。视口变换在着色器里做（位置记录写的是
    * 变换之前的裁剪坐标），硬件收到的窗口坐标由这两组值算出。 */
   float viewport_scale[3];
   float viewport_offset[3];

   /* 对照变体的名称（panvk_polygon_mode_variant_name）。 */
   const char *variant;
};

#ifdef PAN_ARCH
#include "compiler/shader_enums.h"
#include "genxml/gen_macros.h"
#include "util/macros.h"

#include "panvk_macros.h"

/* rk3588gpu-win：有几何着色器时硬件画的是 rast 段输出的图元，TILER_FLAGS 的
 * draw_mode 按 GS 的输出拓扑取，与应用的输入拓扑无关。poly 的静态拓扑优化会把
 * 带拆成列表，所以除两种带之外还有列表；线框的线段列表也走 MESA_PRIM_LINES 一支。
 * 放在这里供绘制路径（csf/panvk_vX_cmd_draw.c）与离线单测共用。
 */
static inline enum mali_draw_mode
panvk_gs_rast_draw_mode(enum mesa_prim mode)
{
   switch (mode) {
   case MESA_PRIM_POINTS:
      return MALI_DRAW_MODE_POINTS;
   case MESA_PRIM_LINES:
      return MALI_DRAW_MODE_LINES;
   case MESA_PRIM_LINE_STRIP:
      return MALI_DRAW_MODE_LINE_STRIP;
   case MESA_PRIM_TRIANGLES:
      return MALI_DRAW_MODE_TRIANGLES;
   case MESA_PRIM_TRIANGLE_STRIP:
      return MALI_DRAW_MODE_TRIANGLE_STRIP;
   default:
      UNREACHABLE("Invalid geometry shader output primitive");
   }
}

/* 把一次绘制的转储逐行交给 emit（不含换行）。每行以
 * "panvk: polygon mode draw #<序号>: " 开头。PAN_ARCH 为 10 时按字段解码，
 * 其余架构只写原始字。 */
void panvk_per_arch(polygon_mode_draw_format)(
   const struct panvk_polygon_mode_draw_dump *dump,
   void (*emit)(void *ctx, const char *line), void *ctx);
#endif

#endif
