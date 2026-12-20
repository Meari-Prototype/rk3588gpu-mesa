/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-D11V-RGA

/*
 * 一次请求的总核对与写表。
 *
 * 核对次序（rk3588gpu-win/docs/video/d3d11-video/rga-iep/design.md 的"核对次序"一节）：
 *   层数 → 输出表面 → 输出矩形 → 输出 alpha →
 *   每一层：表面 → 裁剪框 → 裁剪尺寸 → 奇偶 → 朝向 → 目标矩形 → 目标尺寸 →
 *           目标矩形的奇偶 → 倍数 → 色彩转换 → 这一层的 alpha
 * 第一个不符即返回。输出矩形包含越界、尺寸、输出为 4:2:0 时的奇偶与起点的对齐；
 * 一层的前九步在 rga3_win.c，色彩转换在 rga3_ovlp.c，表面在 rga3_format.c。
 *
 * 写表的取值来源：每层 12 个窗口寄存器（窗口 0 与窗口 1）、叠加段 8 个、写出段
 * 7 个；未定义的 9 个偏移（0x104～0x10C、0x13C、0x144～0x14C、0x17C、0x1BC）
 * 写 0，单层时窗口 1 的 12 个也写 0。48 个值凑齐之后交 rga3_table_write 写表并做
 * 本地整表核对。
 *
 * 任何一步不通过都不留下半张表：出参表的头与条目全部清零，调用方看到条目数 0 就
 * 知道这张表不可用。这比留下部分条目安全：提交路径上的调用方只看返回值，而表的
 * 生命周期可能长于一次调用。
 */

#include <stddef.h>
#include <string.h>

#include "rga3.h"
#include "rga3_priv.h"
#include "rga3_regs.h"

/* 命令段的偏移换成 48 个值里的下标。 */
#define RGA3_CMD_INDEX(Reg) \
   (((Reg) - RGA3_CMD_REG_FIRST) / RGA3_CMD_REG_STRIDE)

/* 一个窗口的 12 个寄存器相对窗口基址的偏移，顺序与 rga3_window_regs 的出参一致。
 * 读控制之后是 0x104～0x10C 三个未定义的偏移，所以从 0x10 起。 */
static const uint8_t rga3_win_reg_offsets[RGA3_WIN_REG_COUNT] = {
   0x00u, 0x10u, 0x14u, 0x18u, 0x1Cu, 0x20u, 0x24u, 0x28u, 0x2Cu, 0x30u,
   0x34u, 0x38u,
};

/* 一层请求的色彩转换三项。核对通过之后调用，因此不会失败；出参先归零。 */
static void
rga3_layer_csc_bits (const struct rga3_job *job, uint32_t index, uint32_t *y2r,
                     uint32_t *r2y, uint32_t *mode)
{
   *y2r = 0u;
   *r2y = 0u;
   *mode = 0u;
   (void) rga3_csc_bits(job->layer[index].src.format, job->layer[index].cs,
                        job->out.format, job->out_cs, y2r, r2y, mode);
}

uint32_t
rga3_check (const struct rga3_job *job, struct rga3_reject *why)
{
   uint32_t result;
   uint32_t i;

   if (job == NULL || job->layer_count < 1u || job->layer_count > 2u)
      return rga3_reject_set(why, RGA3_REJ_LAYERS, "job.layer_count",
                             job != NULL ? job->layer_count : 0u);

   /* 输出一侧：表面、矩形、alpha。矩形的核对要用输出格式的每像素字节数与
    * 色度采样，所以排在表面之后。 */
   result = rga3_surface_check(&job->out, RGA3_SIDE_OUT, 1u, why);
   if (result != RGA3_OK)
      return result;
   result = rga3_out_rect_check(job, why);
   if (result != RGA3_OK)
      return result;
   result = rga3_out_alpha_check(job, why);
   if (result != RGA3_OK)
      return result;

   for (i = 0u; i < job->layer_count; i++) {
      result = rga3_layer_check(job, i, why);
      if (result != RGA3_OK)
         return result;
      result = rga3_layer_csc_check(job, i, why);
      if (result != RGA3_OK)
         return result;
      /* 第 0 层在这里核它的全局 alpha 与逐像素 alpha；第 1 层核全局 alpha 的
       * 8 位范围。 */
      result = rga3_layer_alpha_check(job, i, why);
      if (result != RGA3_OK)
         return result;
   }

   return rga3_reject_set(why, RGA3_OK, NULL, 0u);
}

uint32_t
rga3_build (const struct rga3_job *job, RKG_VID_SUB_PRIV *table,
            struct rga3_reject *why)
{
   uint32_t values[RGA3_CMD_REG_COUNT];
   uint32_t win[RGA3_WIN_REG_COUNT];
   uint32_t ovlp[RGA3_OVLP_REG_COUNT];
   uint32_t wr[RGA3_WR_REG_COUNT];
   uint32_t base;
   uint32_t y2r, r2y, mode;
   uint32_t result;
   uint32_t i;
   uint32_t k;

   if (table != NULL)
      memset(table, 0, sizeof(*table));
   if (job == NULL)
      return rga3_reject_set(why, RGA3_REJ_LAYERS, "job.layer_count", 0u);
   if (table == NULL)
      return rga3_reject_set(why, RGA3_REJ_TABLE, "table", 0u);

   result = rga3_check(job, why);
   if (result != RGA3_OK)
      return result;

   for (i = 0u; i < RGA3_CMD_REG_COUNT; i++)
      values[i] = 0u;

   /* 每层一个窗口，窗口 1 的偏移比窗口 0 大 0x40。 */
   for (i = 0u; i < job->layer_count; i++) {
      rga3_layer_csc_bits(job, i, &y2r, &r2y, &mode);
      rga3_window_regs(&job->layer[i], y2r, r2y, mode, win);
      base = (i == 0u) ? RGA3_R_WIN0_RD_CTRL : RGA3_R_WIN1_RD_CTRL;
      for (k = 0u; k < RGA3_WIN_REG_COUNT; k++)
         values[RGA3_CMD_INDEX(base + rga3_win_reg_offsets[k])] = win[k];
   }

   rga3_ovlp_regs(job, ovlp);
   base = RGA3_CMD_INDEX(RGA3_R_OVLP_CTRL);
   for (k = 0u; k < RGA3_OVLP_REG_COUNT; k++)
      values[base + k] = ovlp[k];

   rga3_wr_regs(job, wr);
   base = RGA3_CMD_INDEX(RGA3_R_WR_CTRL);
   for (k = 0u; k < RGA3_WR_REG_COUNT; k++)
      values[base + k] = wr[k];

   result = rga3_table_write(values, table, why);
   if (result != RGA3_OK)
      memset(table, 0, sizeof(*table));
   return result;
}
