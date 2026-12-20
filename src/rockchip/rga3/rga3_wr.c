/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-D11V-RGA

/*
 * 写出段的 7 个寄存器与输出矩形的核对。
 *
 * 做法与依据（rk3588gpu-win/docs/external/rk3588-video/rga3.md 的"写出"与"约束"两节）：
 *   - 写出段没有偏移寄存器。输出矩形不在表面原点时只能平移三个基址：亮度基址
 *     加"行 × 行距 + 列 × 每像素字节数"，NV12 的色度基址按色度平面的行折半
 *     （4:2:0 的两个亮度行共用一个色度行）、列按一个色度样本一个字节加。
 *   - 行距的单位是字（4 字节），即字节行距右移 2 位。平面行距按每像素一行折成
 *     像素数再按 16 像素对齐，同样右移 2 位；NV12 的每像素字节数是 1，两项因此
 *     相等，RGB 一侧这一项不起作用，照厂商的算式写。
 *   - 三个不用的字段照厂商的取值：FBCE 稀疏位恒 1、10 位紧凑位恒 1、
 *     OUTSTANDING_MAX 为 0xF。它们在光栅写模式下不起作用或作用未知，照厂商写
 *     可避免引入没有在开发板上运行过的组合。
 *   - 输出矩形的起点按每像素字节数折算成字节偏移，须 16 字节对齐：三个基址
 *     寄存器的低 4 位保留，不能表示不对齐的地址。
 */

#include <stddef.h>

#include "rga3.h"
#include "rga3_priv.h"
#include "rga3_regs.h"

/* 上对齐到 2 的幂。 */
static uint32_t
rga3_align_up (uint32_t value, uint32_t align)
{
   return (value + align - 1u) & ~(align - 1u);
}

void
rga3_wr_regs (const struct rga3_job *job, uint32_t *values)
{
   struct rga3_format_info info;
   const struct rga3_surface *out;
   const struct rga3_rect *rect;
   uint32_t i;
   uint32_t stride;
   uint32_t pl_stride;

   if (values == NULL)
      return;
   for (i = 0u; i < RGA3_WR_REG_COUNT; i++)
      values[i] = 0u;
   if (job == NULL)
      return;
   /* 格式不在表内或写侧不收时没有可写的取值；调用方已核对过输出表面。 */
   if (rga3_format_get(job->out.format, &info) == 0u || info.wr_supported == 0u)
      return;

   out = &job->out;
   rect = &job->out_rect;

   values[0] =
      RGA3_FIELD(RGA3_WR_MODE_RASTER, RGA3_WR_MODE_SHIFT, RGA3_WR_MODE_WIDTH) |
      RGA3_FIELD(1u, RGA3_WR_FBCE_SPARSE_SHIFT, RGA3_WR_FBCE_SPARSE_WIDTH) |
      RGA3_FIELD(info.wr_pic, RGA3_WR_PIC_FORMAT_SHIFT,
                 RGA3_WR_PIC_FORMAT_WIDTH) |
      RGA3_FIELD(info.wr_layout, RGA3_WR_LAYOUT_SHIFT, RGA3_WR_LAYOUT_WIDTH) |
      RGA3_FIELD(1u, RGA3_WR_COMPACT10_SHIFT, RGA3_WR_COMPACT10_WIDTH) |
      RGA3_FIELD(info.wr_swap, RGA3_WR_PIX_SWAP_SHIFT, RGA3_WR_PIX_SWAP_WIDTH) |
      RGA3_FIELD(RGA3_WR_OUTSTANDING_MAX_VALUE, RGA3_WR_OUTSTANDING_MAX_SHIFT,
                 RGA3_WR_OUTSTANDING_MAX_WIDTH) |
      RGA3_FIELD(info.wr_yc, RGA3_WR_YC_SWAP_SHIFT, RGA3_WR_YC_SWAP_WIDTH);

   stride = out->pitch >> 2;
   values[1] = 0u;                              /* FBCE 控制：不作 FBCE 写 */
   values[2] = RGA3_FIELD(stride, RGA3_WR_STRIDE_SHIFT, RGA3_WR_STRIDE_WIDTH);
   pl_stride = rga3_align_up(out->pitch / info.bpp, 16u) >> 2;
   values[3] = RGA3_FIELD(pl_stride, RGA3_WR_PL_STRIDE_SHIFT,
                          RGA3_WR_PL_STRIDE_WIDTH);

   values[4] = out->y_addr + rect->y * out->pitch + rect->x * info.bpp;
   values[5] = (info.planes == 2u) ?
      out->c_addr + (rect->y / 2u) * out->pitch + rect->x :
      0u;
   values[6] = 0u;                              /* V 平面基址：半平面只有一个色度面 */
}

uint32_t
rga3_out_rect_check (const struct rga3_job *job, struct rga3_reject *why)
{
   struct rga3_format_info info;
   const struct rga3_rect *rect;

   if (job == NULL)
      return rga3_reject_set(why, RGA3_REJ_LAYERS, "job.layer_count", 0u);
   if (rga3_format_get(job->out.format, &info) == 0u || info.wr_supported == 0u)
      return rga3_reject_set(why, RGA3_REJ_FORMAT, "out.format",
                             job->out.format);

   rect = &job->out_rect;
   if (rect->w == 0u)
      return rga3_reject_set(why, RGA3_REJ_RECT, "out.rect", rect->w);
   if (rect->h == 0u)
      return rga3_reject_set(why, RGA3_REJ_RECT, "out.rect", rect->h);
   if (job->out.width < rect->x || rect->w > job->out.width - rect->x)
      return rga3_reject_set(why, RGA3_REJ_RECT, "out.rect",
                             rect->x + rect->w);
   if (job->out.height < rect->y || rect->h > job->out.height - rect->y)
      return rga3_reject_set(why, RGA3_REJ_RECT, "out.rect",
                             rect->y + rect->h);

   if (rect->w < RGA3_OUT_MIN_W || rect->w > RGA3_OUT_MAX_W)
      return rga3_reject_set(why, RGA3_REJ_SIZE, "out.rect", rect->w);
   if (rect->h < RGA3_OUT_MIN_H || rect->h > RGA3_OUT_MAX_H)
      return rga3_reject_set(why, RGA3_REJ_SIZE, "out.rect", rect->h);

   /* 输出是 4:2:0 时，色度平面按两个亮度像素一个样本存放，矩形的起点与宽高
    * 都要是偶数。 */
   if (info.chroma == RGA3_CHROMA_420 &&
       ((rect->x | rect->y | rect->w | rect->h) & 1u) != 0u) {
      /* 取值给第一个奇数，与裁剪框、目标矩形的奇偶拒绝一致。 */
      uint32_t value = ((rect->x & 1u) != 0u) ? rect->x :
                       ((rect->y & 1u) != 0u) ? rect->y :
                       ((rect->w & 1u) != 0u) ? rect->w : rect->h;

      return rga3_reject_set(why, RGA3_REJ_PARITY, "out.rect", value);
   }

   /* 起点的字节偏移 = 列 × 每像素字节数；基址的低 4 位不可用。 */
   if (((rect->x * info.bpp) & 15u) != 0u)
      return rga3_reject_set(why, RGA3_REJ_ALIGN, "out.rect.x", rect->x);

   return rga3_reject_set(why, RGA3_OK, NULL, 0u);
}
