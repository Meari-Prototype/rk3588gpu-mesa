/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-D11V-RGA

/*
 * 一个窗口的寄存器换算与一层请求的核对。
 *
 * 窗口 0 与窗口 1 用同一个函数：两者的字段相同，偏移相差 0x40。12 个寄存器依次
 * 是读控制、亮度基址、色度基址、V 平面基址、行距、块偏移、源尺寸、读入起点、
 * 读入尺寸、目标尺寸、缩放系数、色度行距。
 *
 * 做法与依据（rk3588gpu-win/docs/external/rk3588-video/rga3.md）：
 *   - 旋转位是顺时针 90 度，两个镜像位在旋转之后按输出的水平、垂直方向施加，
 *     与 D3D 视频处理器的语义相同。180 度等于两个镜像位都置 1，270 度等于旋转位
 *     与两个镜像位都置 1。
 *   - 缩放系数是 16 位小数，低半字水平、高半字垂直；源长与目标长相等时系数为 0
 *     并置直通位。旋转 90 度或 270 度时水平轴对源的高、垂直轴对源的宽。
 *   - 基址是整幅表面（所选一层）的起点，裁剪由读入起点与读入尺寸给出，不平移
 *     基址。源尺寸照厂商驱动的写法：裁剪起点加裁剪宽高，各自按 16 像素对齐。
 *   - 行距的单位是字（4 字节），即字节行距右移 2 位；色度行距与它相同。
 */
#include <stddef.h>

#include "rga3.h"
#include "rga3_priv.h"
#include "rga3_regs.h"

/* 四个数里有没有奇数。4:2:0 的矩形要求全是偶数，4:2:2 的起点与宽要求是偶数。 */
#define RGA3_ANY_ODD4(A, B, C, D) ((((A) | (B) | (C) | (D)) & 1u) != 0u)

/* 上对齐到 2 的幂。 */
static uint32_t
rga3_align_up (uint32_t value, uint32_t align)
{
   return (value + align - 1u) & ~(align - 1u);
}

/* 四个数里第一个奇数。调用方先用 RGA3_ANY_ODD4 确认存在奇数。 */
static uint32_t
rga3_first_odd4 (uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
   if ((a & 1u) != 0u)
      return a;
   if ((b & 1u) != 0u)
      return b;
   if ((c & 1u) != 0u)
      return c;
   return d;
}

void
rga3_orient_bits (uint32_t rotation, uint32_t hflip, uint32_t vflip,
                  uint32_t *rot, uint32_t *xmirror, uint32_t *ymirror)
{
   /* 旋转位只区分 0 度与 90 度；180 度与 270 度靠两个镜像位表达。 */
   uint32_t both = (rotation >= 2u) ? 1u : 0u;

   if (rot != NULL)
      *rot = rotation & 1u;
   if (xmirror != NULL)
      *xmirror = (hflip ^ both) & 1u;
   if (ymirror != NULL)
      *ymirror = (vflip ^ both) & 1u;
}

uint32_t
rga3_scale_axis (uint32_t src_len, uint32_t dst_len, uint32_t *bypass,
                 uint32_t *up)
{
   uint32_t fac;

   if (bypass != NULL)
      *bypass = 0u;
   if (up != NULL)
      *up = 0u;
   /* 长度 0 没有对应的系数；调用方核对过的长度至少为 2。 */
   if (src_len == 0u || dst_len == 0u)
      return 0u;

   if (src_len == dst_len) {
      if (bypass != NULL)
         *bypass = 1u;
      return 0u;
   }

   if (src_len < dst_len) {
      /* 放大：源减 1 比目标减 1。整除时再减 1，否则凑整会让结果比目标多出
       * 不到一个像素；手册写的放大公式与缩小公式相同，得不到能放大的系数。 */
      uint32_t num = 65536u * (src_len - 1u);
      uint32_t den = dst_len - 1u;

      fac = num / den;
      if (fac != 0u && num % den == 0u)
         fac--;
      if (up != NULL)
         *up = 1u;
      return fac;
   }

   /* 缩小：目标减 1 比源减 1，加 1 保证地板除法不把最后一列丢掉。 */
   fac = 65536u * (dst_len - 1u) / (src_len - 1u) + 1u;
   return fac;
}

uint32_t
rga3_scale_ratio_ok (uint32_t src_len, uint32_t dst_len)
{
   /* 除以 8 向下取整后仍大于对方，即超过 8 倍。两个方向各核一次。 */
   if ((src_len >> 3) > dst_len)
      return 0u;
   if ((dst_len >> 3) > src_len)
      return 0u;
   return 1u;
}

void
rga3_window_regs (const struct rga3_layer *layer, uint32_t y2r, uint32_t r2y,
                  uint32_t csc_mode, uint32_t *values)
{
   struct rga3_format_info info;
   uint32_t rot, xmirror, ymirror;
   uint32_t bypass_h, up_h, bypass_v, up_v;
   uint32_t fac_h, fac_v;
   uint32_t src_w, src_h;
   uint32_t stride;
   uint32_t i;

   if (values == NULL)
      return;
   for (i = 0u; i < RGA3_WIN_REG_COUNT; i++)
      values[i] = 0u;
   if (layer == NULL)
      return;
   if (rga3_format_get(layer->src.format, &info) == 0u)
      return;

   rga3_orient_bits(layer->rotation, layer->hflip, layer->vflip, &rot, &xmirror,
                    &ymirror);

   /* 旋转 90 度或 270 度之后源图转置，水平轴对源的高。 */
   if (rot != 0u) {
      src_w = layer->crop.h;
      src_h = layer->crop.w;
   } else {
      src_w = layer->crop.w;
      src_h = layer->crop.h;
   }
   fac_h = rga3_scale_axis(src_w, layer->dst.w, &bypass_h, &up_h);
   fac_v = rga3_scale_axis(src_h, layer->dst.h, &bypass_v, &up_v);

   /* 读控制：使能、光栅读、格式四项、10 位紧凑位恒 1、朝向三位、四个缩放
    * 模式位、色彩转换的三项。读性能优化与读对齐关闭两位保持 0，即都使能。 */
   values[0] =
      RGA3_FIELD(1u, RGA3_WIN_RD_EN_SHIFT, RGA3_WIN_RD_EN_WIDTH) |
      RGA3_FIELD(RGA3_RD_MODE_RASTER, RGA3_WIN_RD_MODE_SHIFT,
                 RGA3_WIN_RD_MODE_WIDTH) |
      RGA3_FIELD(info.rd_pic, RGA3_WIN_PIC_FORMAT_SHIFT,
                 RGA3_WIN_PIC_FORMAT_WIDTH) |
      RGA3_FIELD(info.rd_layout, RGA3_WIN_LAYOUT_SHIFT, RGA3_WIN_LAYOUT_WIDTH) |
      RGA3_FIELD(1u, RGA3_WIN_COMPACT10_SHIFT, RGA3_WIN_COMPACT10_WIDTH) |
      RGA3_FIELD(info.rd_swap, RGA3_WIN_PIX_SWAP_SHIFT,
                 RGA3_WIN_PIX_SWAP_WIDTH) |
      RGA3_FIELD(info.rd_yc, RGA3_WIN_YC_SWAP_SHIFT, RGA3_WIN_YC_SWAP_WIDTH) |
      RGA3_FIELD(rot, RGA3_WIN_ROT_SHIFT, RGA3_WIN_ROT_WIDTH) |
      RGA3_FIELD(xmirror, RGA3_WIN_XMIRROR_SHIFT, RGA3_WIN_XMIRROR_WIDTH) |
      RGA3_FIELD(ymirror, RGA3_WIN_YMIRROR_SHIFT, RGA3_WIN_YMIRROR_WIDTH) |
      RGA3_FIELD(bypass_h, RGA3_WIN_BYPASS_H_SHIFT, RGA3_WIN_BYPASS_H_WIDTH) |
      RGA3_FIELD(up_h, RGA3_WIN_UP_H_SHIFT, RGA3_WIN_UP_H_WIDTH) |
      RGA3_FIELD(bypass_v, RGA3_WIN_BYPASS_V_SHIFT, RGA3_WIN_BYPASS_V_WIDTH) |
      RGA3_FIELD(up_v, RGA3_WIN_UP_V_SHIFT, RGA3_WIN_UP_V_WIDTH) |
      RGA3_FIELD(y2r, RGA3_WIN_Y2R_SHIFT, RGA3_WIN_Y2R_WIDTH) |
      RGA3_FIELD(r2y, RGA3_WIN_R2Y_SHIFT, RGA3_WIN_R2Y_WIDTH) |
      /* Y2R 与 R2Y 共用一个模式字段，都不使能时模式位写 0。 */
      RGA3_FIELD((y2r != 0u || r2y != 0u) ? csc_mode : 0u,
                 RGA3_WIN_CSC_MODE_SHIFT, RGA3_WIN_CSC_MODE_WIDTH);

   values[1] = RGA3_FIELD(layer->src.y_addr >> RGA3_WIN_BASE_ADDR_SHIFT,
                          RGA3_WIN_BASE_ADDR_SHIFT, RGA3_WIN_BASE_ADDR_WIDTH);
   values[2] = (info.planes == 2u) ?
      RGA3_FIELD(layer->src.c_addr >> RGA3_WIN_BASE_ADDR_SHIFT,
                 RGA3_WIN_BASE_ADDR_SHIFT, RGA3_WIN_BASE_ADDR_WIDTH) :
      0u;
   values[3] = 0u;                              /* V 平面基址：半平面只有一个色度面 */
   stride = layer->src.pitch >> 2;
   values[4] = RGA3_FIELD(stride, RGA3_WIN_STRIDE_SHIFT, RGA3_WIN_STRIDE_WIDTH);
   values[5] = 0u;                              /* 块偏移只在 FBCD 读模式下用 */
   values[6] =
      RGA3_FIELD(rga3_align_up(layer->crop.x + layer->crop.w, 16u),
                 RGA3_WIN_SIZE_W_SHIFT, RGA3_WIN_SIZE_W_WIDTH) |
      RGA3_FIELD(rga3_align_up(layer->crop.y + layer->crop.h, 16u),
                 RGA3_WIN_SIZE_H_SHIFT, RGA3_WIN_SIZE_H_WIDTH);
   values[7] = RGA3_FIELD(layer->crop.x, RGA3_WIN_OFF_X_SHIFT,
                          RGA3_WIN_OFF_X_WIDTH) |
               RGA3_FIELD(layer->crop.y, RGA3_WIN_OFF_Y_SHIFT,
                          RGA3_WIN_OFF_Y_WIDTH);
   values[8] = RGA3_FIELD(layer->crop.w, RGA3_WIN_SIZE_W_SHIFT,
                          RGA3_WIN_SIZE_W_WIDTH) |
               RGA3_FIELD(layer->crop.h, RGA3_WIN_SIZE_H_SHIFT,
                          RGA3_WIN_SIZE_H_WIDTH);
   values[9] = RGA3_FIELD(layer->dst.w, RGA3_WIN_SIZE_W_SHIFT,
                          RGA3_WIN_SIZE_W_WIDTH) |
               RGA3_FIELD(layer->dst.h, RGA3_WIN_SIZE_H_SHIFT,
                          RGA3_WIN_SIZE_H_WIDTH);
   values[10] = RGA3_FIELD(fac_h, RGA3_WIN_SCL_FAC_H_SHIFT,
                           RGA3_WIN_SCL_FAC_H_WIDTH) |
                RGA3_FIELD(fac_v, RGA3_WIN_SCL_FAC_V_SHIFT,
                           RGA3_WIN_SCL_FAC_V_WIDTH);
   values[11] = RGA3_FIELD(stride, RGA3_WIN_STRIDE_SHIFT,
                           RGA3_WIN_STRIDE_WIDTH);
}

uint32_t
rga3_layer_check (const struct rga3_job *job, uint32_t index,
                  struct rga3_reject *why)
{
   static const char *const format_field[2] = { "layer0.format",
                                                "layer1.format" };
   static const char *const crop_field[2] = { "layer0.crop", "layer1.crop" };
   static const char *const dst_field[2] = { "layer0.dst", "layer1.dst" };
   static const char *const rot_field[2] = { "layer0.rotation", "layer1.rotation" };

   const struct rga3_layer *layer;
   const struct rga3_rect *rect;
   struct rga3_format_info in_info;
   struct rga3_format_info out_info;
   uint32_t side = RGA3_SIDE_LAYER0;
   uint32_t src_w, src_h;
   uint32_t result;

   if (job == NULL || index > 1u)
      return rga3_reject_set(why, RGA3_REJ_LAYERS, "job.layer_count", 0u);
   if (index == 1u)
      side = RGA3_SIDE_LAYER1;
   layer = &job->layer[index];

   /* 输出格式决定目标矩形要不要按 4:2:0 核奇偶；它由输出表面的核对先核。 */
   if (rga3_format_get(job->out.format, &out_info) == 0u)
      return rga3_reject_set(why, RGA3_REJ_FORMAT, "out.format",
                             job->out.format);

   result = rga3_surface_check(&layer->src, side, 0u, why);
   if (result != RGA3_OK)
      return result;

   /* 裁剪框：空或越出这一层的源表面。 */
   rect = &layer->crop;
   if (rect->w == 0u)
      return rga3_reject_set(why, RGA3_REJ_RECT, crop_field[index], rect->w);
   if (rect->h == 0u)
      return rga3_reject_set(why, RGA3_REJ_RECT, crop_field[index], rect->h);
   if (layer->src.width < rect->x || rect->w > layer->src.width - rect->x)
      return rga3_reject_set(why, RGA3_REJ_RECT, crop_field[index],
                             rect->x + rect->w);
   if (layer->src.height < rect->y || rect->h > layer->src.height - rect->y)
      return rga3_reject_set(why, RGA3_REJ_RECT, crop_field[index],
                             rect->y + rect->h);

   /* 裁剪框的尺寸与"起点加尺寸"都在输入范围内。 */
   if (rect->w < RGA3_IN_MIN_W || rect->w > RGA3_IN_MAX_W)
      return rga3_reject_set(why, RGA3_REJ_SIZE, crop_field[index], rect->w);
   if (rect->h < RGA3_IN_MIN_H || rect->h > RGA3_IN_MAX_H)
      return rga3_reject_set(why, RGA3_REJ_SIZE, crop_field[index], rect->h);
   if (rect->x > RGA3_IN_MAX_W || rect->w > RGA3_IN_MAX_W - rect->x)
      return rga3_reject_set(why, RGA3_REJ_SIZE, crop_field[index],
                             rect->x + rect->w);
   if (rect->y > RGA3_IN_MAX_H || rect->h > RGA3_IN_MAX_H - rect->y)
      return rga3_reject_set(why, RGA3_REJ_SIZE, crop_field[index],
                             rect->y + rect->h);

   /* 4:2:0 的起点与宽高都要是偶数；4:2:2 的起点与宽是偶数，高不受限。 */
   if (rga3_format_get(layer->src.format, &in_info) == 0u)
      return rga3_reject_set(why, RGA3_REJ_FORMAT, format_field[index],
                             layer->src.format);
   if (in_info.chroma == RGA3_CHROMA_420 &&
       RGA3_ANY_ODD4(rect->x, rect->y, rect->w, rect->h))
      return rga3_reject_set(why, RGA3_REJ_PARITY, crop_field[index],
                             rga3_first_odd4(rect->x, rect->y, rect->w,
                                             rect->h));
   if (in_info.chroma == RGA3_CHROMA_422 && RGA3_ANY_ODD4(rect->x, rect->w, 0u, 0u))
      return rga3_reject_set(why, RGA3_REJ_PARITY, crop_field[index],
                             rga3_first_odd4(rect->x, rect->w, 0u, 0u));
   /* 4:2:2 只能镜像，不能旋转；180 度由两个镜像位表达，不受此限。 */
   if (in_info.chroma == RGA3_CHROMA_422 && (layer->rotation & 1u) != 0u)
      return rga3_reject_set(why, RGA3_REJ_ROTATION, rot_field[index],
                             layer->rotation);

   /* 目标矩形：第 0 层就是输出矩形，第 1 层要落在它里面。 */
   rect = &layer->dst;
   if (index == 0u) {
      if (rect->x != 0u)
         return rga3_reject_set(why, RGA3_REJ_RECT, dst_field[0], rect->x);
      if (rect->y != 0u)
         return rga3_reject_set(why, RGA3_REJ_RECT, dst_field[0], rect->y);
      if (rect->w != job->out_rect.w)
         return rga3_reject_set(why, RGA3_REJ_RECT, dst_field[0], rect->w);
      if (rect->h != job->out_rect.h)
         return rga3_reject_set(why, RGA3_REJ_RECT, dst_field[0], rect->h);
   } else {
      if (job->out_rect.w < rect->x || rect->w > job->out_rect.w - rect->x)
         return rga3_reject_set(why, RGA3_REJ_RECT, dst_field[1],
                                rect->x + rect->w);
      if (job->out_rect.h < rect->y || rect->h > job->out_rect.h - rect->y)
         return rga3_reject_set(why, RGA3_REJ_RECT, dst_field[1],
                                rect->y + rect->h);
      if (rect->w == 0u)
         return rga3_reject_set(why, RGA3_REJ_RECT, dst_field[1], rect->w);
      if (rect->h == 0u)
         return rga3_reject_set(why, RGA3_REJ_RECT, dst_field[1], rect->h);
   }

   /* 目标尺寸的上下限与输入相同。 */
   if (rect->w < RGA3_IN_MIN_W || rect->w > RGA3_IN_MAX_W)
      return rga3_reject_set(why, RGA3_REJ_SIZE, dst_field[index], rect->w);
   if (rect->h < RGA3_IN_MIN_H || rect->h > RGA3_IN_MAX_H)
      return rga3_reject_set(why, RGA3_REJ_SIZE, dst_field[index], rect->h);

   /* 输出是 4:2:0 时目标矩形的起点与宽高都要是偶数。 */
   if (out_info.chroma == RGA3_CHROMA_420 &&
       RGA3_ANY_ODD4(rect->x, rect->y, rect->w, rect->h))
      return rga3_reject_set(why, RGA3_REJ_PARITY, dst_field[index],
                             rga3_first_odd4(rect->x, rect->y, rect->w,
                                             rect->h));

   /* 倍数：源按旋转之后的长度与目标比，先横后竖。 */
   if ((layer->rotation & 1u) != 0u) {
      src_w = layer->crop.h;
      src_h = layer->crop.w;
   } else {
      src_w = layer->crop.w;
      src_h = layer->crop.h;
   }
   if (rga3_scale_ratio_ok(src_w, rect->w) == 0u)
      return rga3_reject_set(why, RGA3_REJ_SCALE, dst_field[index], rect->w);
   if (rga3_scale_ratio_ok(src_h, rect->h) == 0u)
      return rga3_reject_set(why, RGA3_REJ_SCALE, dst_field[index], rect->h);

   return rga3_reject_set(why, RGA3_OK, NULL, 0u);
}
