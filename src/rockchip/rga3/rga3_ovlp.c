/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-D11V-RGA

/*
 * 色彩转换的判定、叠加段的 8 个寄存器与 alpha 的核对。
 *
 * 做法与依据（rk3588gpu-win/docs/external/rk3588-video/rga3.md）：
 *   - 色彩转换只在窗口读侧发生，写侧没有色彩转换的寄存器。窗口与输出的域不同时
 *     按窗口一侧的色彩空间取 Y2R 或 R2Y 的模式；同域时要求两侧的色彩空间相同，
 *     硬件没有同一域内的转换。
 *   - 模式字段只有两位：0 BT.601 有限、1 BT.709 有限、2 BT.601 全幅、
 *     3 BT.2020 有限。BT.709 全幅与 BT.2020 全幅没有对应的模式。RGB 一侧硬件
 *     只有全幅，需要有限范围时只能拒绝。
 *   - 叠加段单层时输出 alpha 有两种设法：底层的全局 alpha 取 255（输出不透明），
 *     或底层的逐像素、不饱和透传（输出取输入的逐像素 alpha）。两层时按源覆盖
 *     混合：顶层不预乘、因子 1，底层因子取 1 减对方的 alpha，混合方式按顶层有无
 *     逐像素 alpha 与全局 alpha 取。
 *   - 叠加的域位取输出格式：输出为 YUV 时是 YUV 域。
 */

#include <stddef.h>

#include "rga3.h"
#include "rga3_priv.h"
#include "rga3_regs.h"

/* 色彩空间到硬件的模式字段。有模式的回 1 并写出模式，没有的回 0。
 * RGB 一侧与 BT.709、BT.2020 的全幅都没有模式。 */
static uint32_t
rga3_cs_mode (uint32_t cs, uint32_t *mode)
{
   switch (cs) {
   case RGA3_CS_601_LIMITED:
      *mode = RGA3_CSC_601_LIMITED;
      return 1u;
   case RGA3_CS_601_FULL:
      *mode = RGA3_CSC_601_FULL;
      return 1u;
   case RGA3_CS_709_LIMITED:
      *mode = RGA3_CSC_709_LIMITED;
      return 1u;
   case RGA3_CS_2020_LIMITED:
      *mode = RGA3_CSC_2020_LIMITED;
      return 1u;
   default:
      return 0u;
   }
}

uint32_t
rga3_csc_bits (uint32_t win_format, uint32_t win_cs, uint32_t out_format,
               uint32_t out_cs, uint32_t *y2r, uint32_t *r2y, uint32_t *mode)
{
   struct rga3_format_info win_info, out_info;
   uint32_t hw_mode = 0u;

   if (y2r != NULL)
      *y2r = 0u;
   if (r2y != NULL)
      *r2y = 0u;
   if (mode != NULL)
      *mode = 0u;

   if (rga3_format_get(win_format, &win_info) == 0u ||
       rga3_format_get(out_format, &out_info) == 0u)
      return RGA3_REJ_FORMAT;

   if (win_info.yuv != 0u && out_info.yuv == 0u) {
      /* YUV 转 RGB：输出须是全幅 RGB，窗口一侧的色彩空间须有模式。 */
      if (out_cs != RGA3_CS_RGB_FULL)
         return RGA3_REJ_RGB_RANGE;
      if (rga3_cs_mode(win_cs, &hw_mode) == 0u)
         return RGA3_REJ_CSC_MODE;
      if (y2r != NULL)
         *y2r = 1u;
      if (mode != NULL)
         *mode = hw_mode;
      return RGA3_OK;
   }

   if (win_info.yuv == 0u && out_info.yuv != 0u) {
      /* RGB 转 YUV：窗口一侧须是全幅 RGB，输出的色彩空间须有模式。 */
      if (win_cs != RGA3_CS_RGB_FULL)
         return RGA3_REJ_RGB_RANGE;
      if (rga3_cs_mode(out_cs, &hw_mode) == 0u)
         return RGA3_REJ_CSC_MODE;
      if (r2y != NULL)
         *r2y = 1u;
      if (mode != NULL)
         *mode = hw_mode;
      return RGA3_OK;
   }

   /* 同一个域：不做转换，两侧的色彩空间只能相同，否则这一层的颜色会错。 */
   if (win_cs != out_cs)
      return RGA3_REJ_CSC_SAME_DOMAIN;
   return RGA3_OK;
}

uint32_t
rga3_layer_csc_check (const struct rga3_job *job, uint32_t index,
                      struct rga3_reject *why)
{
   static const char *const cs_field[2] = { "layer0.cs", "layer1.cs" };
   uint32_t y2r, r2y, mode;
   uint32_t result;

   if (job == NULL || index > 1u)
      return rga3_reject_set(why, RGA3_REJ_LAYERS, "job.layer_count", 0u);

   result = rga3_csc_bits(job->layer[index].src.format, job->layer[index].cs,
                          job->out.format, job->out_cs, &y2r, &r2y, &mode);
   if (result != RGA3_OK)
      return rga3_reject_set(why, result, cs_field[index],
                             job->layer[index].cs);
   return rga3_reject_set(why, RGA3_OK, NULL, 0u);
}

/* alpha 控制寄存器的值：混合方式、alpha 计算方式、因子。两个寄存器共用同一组
 * 位置，只是颜色控制多出预乘位与全局 alpha。alpha_mode 恒取逐像素 alpha。 */
static uint32_t
rga3_alpha_ctrl (uint32_t blend, uint32_t cal, uint32_t factor)
{
   return RGA3_FIELD(blend, RGA3_ALPHA_BLEND_MODE_SHIFT,
                     RGA3_ALPHA_BLEND_MODE_WIDTH) |
          RGA3_FIELD(cal, RGA3_ALPHA_CAL_MODE_SHIFT, RGA3_ALPHA_CAL_MODE_WIDTH) |
          RGA3_FIELD(factor, RGA3_ALPHA_FACTOR_MODE_SHIFT,
                     RGA3_ALPHA_FACTOR_MODE_WIDTH);
}

/* 颜色控制寄存器的值：预乘位、与 alpha 控制相同的一组位置、全局 alpha。 */
static uint32_t
rga3_color_ctrl (uint32_t color_mode, uint32_t blend, uint32_t cal,
                 uint32_t factor, uint32_t global_alpha)
{
   return RGA3_FIELD(color_mode, RGA3_OVLP_COLOR_MODE_SHIFT,
                     RGA3_OVLP_COLOR_MODE_WIDTH) |
          rga3_alpha_ctrl(blend, cal, factor) |
          RGA3_FIELD(global_alpha, RGA3_OVLP_GLOBAL_ALPHA_SHIFT,
                     RGA3_OVLP_GLOBAL_ALPHA_WIDTH);
}

void
rga3_ovlp_regs (const struct rga3_job *job, uint32_t *values)
{
   struct rga3_format_info out_info, top_info;
   const struct rga3_layer *top;
   uint32_t ctrl = 0u, off = 0u;
   uint32_t top_ctrl = 0u, bot_ctrl = 0u, top_alpha = 0u, bot_alpha = 0u;
   uint32_t blend, i;

   if (values == NULL)
      return;
   for (i = 0u; i < RGA3_OVLP_REG_COUNT; i++)
      values[i] = 0u;
   if (job == NULL)
      return;
   if (rga3_format_get(job->out.format, &out_info) == 0u)
      return;

   if (out_info.yuv != 0u)
      ctrl = RGA3_FIELD(1u, RGA3_OVLP_YUV_DOMAIN_SHIFT,
                        RGA3_OVLP_YUV_DOMAIN_WIDTH);

   if (job->layer_count < 2u) {
      if (job->out_alpha == RGA3_ALPHA_SOURCE) {
         /* 输出取第 0 层的逐像素 alpha：底层逐像素、不饱和，全局 alpha 0。
          * 顶层不参与，两个寄存器的其余字段为 0。 */
         bot_alpha = rga3_alpha_ctrl(RGA3_BLEND_MODE_PIXEL,
                                     RGA3_ALPHA_CAL_NO_SATURATE,
                                     RGA3_FACTOR_MODE_ZERO);
      } else {
         /* 输出 alpha 恒为 255：底层的全局 alpha 取 255，顶层不参与。 */
         bot_ctrl = rga3_color_ctrl(RGA3_COLOR_MODE_PREMULTIPLIED,
                                    RGA3_BLEND_MODE_GLOBAL,
                                    RGA3_ALPHA_CAL_SATURATE,
                                    RGA3_FACTOR_MODE_ZERO, 255u);
      }
   } else {
      top = &job->layer[1];
      if (rga3_format_get(top->src.format, &top_info) == 0u)
         return;

      /* 顶层的逐像素 alpha 只在请求了它、且格式带 alpha 时参与；混合方式按有无
       * 逐像素 alpha 与全局 alpha 是否为 255 取三者之一。 */
      if (top->pixel_alpha == 0u || top_info.has_alpha == 0u)
         blend = RGA3_BLEND_MODE_GLOBAL;
      else if (top->global_alpha == 255u)
         blend = RGA3_BLEND_MODE_PIXEL;
      else
         blend = RGA3_BLEND_MODE_PIXEL_TIMES_GLOBAL;

      top_ctrl = rga3_color_ctrl(RGA3_COLOR_MODE_STRAIGHT, blend,
                                 RGA3_ALPHA_CAL_SATURATE,
                                 RGA3_FACTOR_MODE_ONE, top->global_alpha);
      top_alpha = rga3_alpha_ctrl(blend, RGA3_ALPHA_CAL_SATURATE,
                                  RGA3_FACTOR_MODE_ONE);

      /* 底层是整体的输出，因子取 1 减对方的 alpha，源覆盖的结果是
       * Cd = Cs·α + Cd·(1 − α)。 */
      bot_ctrl = rga3_color_ctrl(RGA3_COLOR_MODE_STRAIGHT,
                                 RGA3_BLEND_MODE_GLOBAL,
                                 RGA3_ALPHA_CAL_SATURATE,
                                 RGA3_FACTOR_MODE_ONE_MINUS_OTHER, 255u);
      bot_alpha = rga3_alpha_ctrl(RGA3_BLEND_MODE_GLOBAL,
                                  RGA3_ALPHA_CAL_SATURATE,
                                  RGA3_FACTOR_MODE_ONE_MINUS_OTHER);

      ctrl |= RGA3_FIELD(1u, RGA3_OVLP_TOP_ALPHA_EN_SHIFT,
                         RGA3_OVLP_TOP_ALPHA_EN_WIDTH);
      off = RGA3_FIELD(top->dst.x, RGA3_OVLP_OFF_X_SHIFT,
                       RGA3_OVLP_OFF_X_WIDTH) |
            RGA3_FIELD(top->dst.y, RGA3_OVLP_OFF_Y_SHIFT,
                       RGA3_OVLP_OFF_Y_WIDTH);
   }

   values[0] = ctrl;
   values[1] = off;
   values[2] = 0u;                              /* 色键：不使用 */
   values[3] = 0u;
   values[4] = top_ctrl;
   values[5] = bot_ctrl;
   values[6] = top_alpha;
   values[7] = bot_alpha;
}

uint32_t
rga3_out_alpha_check (const struct rga3_job *job, struct rga3_reject *why)
{
   struct rga3_format_info in_info, out_info;

   if (job == NULL)
      return rga3_reject_set(why, RGA3_REJ_LAYERS, "job.layer_count", 0u);
   if (job->out_alpha != RGA3_ALPHA_OPAQUE &&
       job->out_alpha != RGA3_ALPHA_SOURCE)
      return rga3_reject_set(why, RGA3_REJ_ALPHA, "job.out_alpha",
                             job->out_alpha);
   if (job->out_alpha == RGA3_ALPHA_OPAQUE)
      return rga3_reject_set(why, RGA3_OK, NULL, 0u);

   /* 输出取输入的逐像素 alpha：只有一层时才有这份 alpha，且这一层的输入格式与
    * 输出格式都要带 alpha。第二层的 alpha 参与混合，不传到输出。 */
   if (job->layer_count != 1u ||
       rga3_format_get(job->layer[0].src.format, &in_info) == 0u ||
       in_info.has_alpha == 0u ||
       rga3_format_get(job->out.format, &out_info) == 0u ||
       out_info.has_alpha == 0u)
      return rga3_reject_set(why, RGA3_REJ_ALPHA, "job.out_alpha",
                             job->out_alpha);
   return rga3_reject_set(why, RGA3_OK, NULL, 0u);
}

uint32_t
rga3_layer_alpha_check (const struct rga3_job *job, uint32_t index,
                        struct rga3_reject *why)
{
   static const char *const alpha_field[2] = { "layer0.alpha", "layer1.alpha" };

   if (job == NULL || index > 1u)
      return rga3_reject_set(why, RGA3_REJ_LAYERS, "job.layer_count", 0u);

   /* 第 0 层是底层的整幅输出，不参与混合：不取逐像素 alpha，全局 alpha 只能是
    * 不透明的 255。 */
   if (index == 0u) {
      if (job->layer[0].pixel_alpha != 0u)
         return rga3_reject_set(why, RGA3_REJ_ALPHA, alpha_field[0],
                                job->layer[0].pixel_alpha);
      if (job->layer[0].global_alpha != 255u)
         return rga3_reject_set(why, RGA3_REJ_ALPHA, alpha_field[0],
                                job->layer[0].global_alpha);
      return rga3_reject_set(why, RGA3_OK, NULL, 0u);
   }

   /* 第 1 层的全局 alpha 写进 8 位字段，超出的取值无处安放。 */
   if (job->layer[1].global_alpha > 255u)
      return rga3_reject_set(why, RGA3_REJ_ALPHA, alpha_field[1],
                             job->layer[1].global_alpha);
   return rga3_reject_set(why, RGA3_OK, NULL, 0u);
}
