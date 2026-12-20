/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-AV1

/*
 * AV1 的后处理器输出段（VDPU981）。
 *
 * 原生参考表面是 4×4 分块格式（8 位 NV12_4L4、10 位 NV15_4L4），线性 NV12 与
 * P010 只能由后处理器输出。本段把布局给出的格式、行距与对齐高度写进后处理器的
 * 寄存器，并算出亮度与色度平面的 GPU 地址。
 *
 * 几处取值的来由：
 *   - 输出格式：寄存器 322 的 bit18～22，P010 写 1、NV12 写 3；寄存器 260 的
 *     P010 位写 0，格式只由这一个字段选。
 *   - 输入格式：寄存器 322 的 bit27～31 写 0，表示 4×4 分块的输入。
 *   - 输入宽高：写图像宽高的一半，向上取整；输出宽高写输入的两倍，即图像宽高
 *     向上取偶。后处理器只输出输入宽高两倍的像素：奇数的宽或高按向下取整写
 *     时，最后一列或最后一行亮度与色度都不输出（开发板实测：Argon test1115
 *     的 142×67 输出等于参照把第 66 行亮度与第 33 行色度留成填充值，其余逐
 *     字节相同）。主线写的是按 16 对齐的输出格式宽高，一半总是整除；MPP 写
 *     图像宽高的一半，奇数时同样少一行。多出的一列或一行落在行距与对齐高度
 *     之内（布局要求行距是 16 字节的倍数、对齐高度是 8 的倍数且不小于图像
 *     尺寸）。寄存器 331 的高半是宽、低半是高。
 *   - 行距：亮度与色度写同一个值（布局的 Stride），寄存器 329 的高半是亮度、
 *     低半是色度，单位是字节。
 *   - 色度起点：行距 × 对齐高度，不用可见高度；调用方按对齐高度分配表面。
 *   - 重复次数：后处理器 0 的横向与纵向各写 1，后处理器 1 的两个次数写 0
 *     （主线只用一个后处理器）。
 *
 * 本层不分配内存、不写日志、没有全局可写状态，结果只取决于入参。
 */

#include <stddef.h>
#include <string.h>

#include "vcodec_av1.h"

static const char *const av1_pp_reason[] = {
   "OK",
   "POINTER",
   "ADDR",
   "FORMAT",
};

static uint32_t
reject (VCODEC_LAYOUT_ERROR *Err, uint32_t Code, const char *Field,
        uint32_t Value)
{
   if (Err != NULL) {
      Err->Code = Code;
      Err->Field = Field;
      Err->Value = Value;
   }
   return Code;
}

const char *
vcodec_av1_pp_reason_name (uint32_t Code)
{
   if (Code < VCODEC_AV1_PP_REJ_TOTAL)
      return av1_pp_reason[Code];
   return "?";
}

uint32_t
vcodec_av1_pp_params (const DXVA_PicParams_AV1 *Pp,
                      const VCODEC_AV1_PP_OUT *PpLayout, uint64_t OutputAddr,
                      VCODEC_AV1_REG_SET *Set, VCODEC_AV1_PP *Out,
                      VCODEC_LAYOUT_ERROR *Err)
{
   uint32_t Width, Height, Format, Stride, InWidth, InHeight;

   if (Err != NULL) {
      Err->Code = VCODEC_AV1_PP_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }
   if (Out != NULL)
      memset(Out, 0, sizeof(*Out));

   if (Pp == NULL)
      return reject(Err, VCODEC_AV1_PP_REJ_POINTER, "pp", 0u);
   if (PpLayout == NULL)
      return reject(Err, VCODEC_AV1_PP_REJ_POINTER, "pp_layout", 0u);
   if (Set == NULL)
      return reject(Err, VCODEC_AV1_PP_REJ_POINTER, "set", 0u);

   Format = PpLayout->Format;
   if (Format != VCODEC_AV1_PP_FORMAT_NV12 &&
       Format != VCODEC_AV1_PP_FORMAT_P010)
      return reject(Err, VCODEC_AV1_PP_REJ_FORMAT, "pp_format", Format);

   /* 地址为 0 时硬件会把画面写到物理地址 0，按原因拒绝。 */
   if (OutputAddr == 0u)
      return reject(Err, VCODEC_AV1_PP_REJ_ADDR, "output_addr", 0u);

   Width = Pp->width;
   Height = Pp->height;
   Stride = PpLayout->Stride;

   /* 后处理器总开关与各变换：本库不做缩放、裁剪、混合与抖动，全部写 0；P010
    * 由寄存器 322 的格式字段选，这一位写 0（与主线相同）。 */
   vcodec_av1_reg_field(Set, VDPU981_REG_PP_CTRL, VDPU981_PP_ENABLE_SHIFT,
                        VDPU981_PP_ENABLE_WIDTH, 0u);
   vcodec_av1_reg_field(Set, VDPU981_REG_PP_CTRL, VDPU981_PP_DOWN_LEVEL_SHIFT,
                        VDPU981_PP_DOWN_LEVEL_WIDTH, 0u);
   vcodec_av1_reg_field(Set, VDPU981_REG_PP_CTRL, VDPU981_PP_UP_LEVEL_SHIFT,
                        VDPU981_PP_UP_LEVEL_WIDTH, 0u);
   vcodec_av1_reg_field(Set, VDPU981_REG_PP_CTRL, VDPU981_PP_CROP_SHIFT,
                        VDPU981_PP_CROP_WIDTH, 0u);
   vcodec_av1_reg_field(Set, VDPU981_REG_PP_CTRL,
                        VDPU981_PP_FORMAT_CUSTOM1_SHIFT,
                        VDPU981_PP_FORMAT_CUSTOM1_WIDTH, 0u);
   vcodec_av1_reg_field(Set, VDPU981_REG_PP_CTRL, VDPU981_PP_FORMAT_P010_SHIFT,
                        VDPU981_PP_FORMAT_P010_WIDTH, 0u);
   vcodec_av1_reg_field(Set, VDPU981_REG_PP_CTRL, VDPU981_PP_ABLEND_CROP_SHIFT,
                        VDPU981_PP_ABLEND_CROP_WIDTH, 0u);
   vcodec_av1_reg_field(Set, VDPU981_REG_PP_CTRL, VDPU981_PP_DITHER_SHIFT,
                        VDPU981_PP_DITHER_WIDTH, 0u);
   vcodec_av1_reg_field(Set, VDPU981_REG_PP_CTRL, VDPU981_PP_BLEND_SHIFT,
                        VDPU981_PP_BLEND_WIDTH, 0u);

   /* 输出开关；场序、输出方式、块大小与 RGB 输出保持 0。 */
   vcodec_av1_reg_field(Set, VDPU981_REG_PP_OUT, VDPU981_PP_OUT_ENABLE_SHIFT,
                        VDPU981_PP_OUT_ENABLE_WIDTH, 1u);

   /* 输出格式与输入格式（4×4 分块）。 */
   vcodec_av1_reg_field(Set, VDPU981_REG_PP_FORMAT,
                        VDPU981_PP_OUT_FORMAT_SHIFT,
                        VDPU981_PP_OUT_FORMAT_WIDTH, Format);
   vcodec_av1_reg_field(Set, VDPU981_REG_PP_FORMAT, VDPU981_PP_IN_FORMAT_SHIFT,
                        VDPU981_PP_IN_FORMAT_WIDTH, 0u);

   /* 亮度与色度的行距是同一个值。 */
   vcodec_av1_reg_field(Set, VDPU981_REG_PP_STRIDE, VDPU981_PP_Y_STRIDE_SHIFT,
                        VDPU981_PP_Y_STRIDE_WIDTH, Stride);
   vcodec_av1_reg_field(Set, VDPU981_REG_PP_STRIDE, VDPU981_PP_C_STRIDE_SHIFT,
                        VDPU981_PP_C_STRIDE_WIDTH, Stride);

   /* 输入宽高是图像宽高的一半、向上取整（色度的样本数）；输出宽高是它的两倍，
    * 奇数的宽或高多写一列或一行，落在行距与对齐高度之内。 */
   InWidth = (Width + 1u) / 2u;
   InHeight = (Height + 1u) / 2u;
   vcodec_av1_reg_field(Set, VDPU981_REG_PP_IN_DIM, VDPU981_PP_IN_WIDTH_SHIFT,
                        VDPU981_PP_IN_WIDTH_WIDTH, InWidth);
   vcodec_av1_reg_field(Set, VDPU981_REG_PP_IN_DIM, VDPU981_PP_IN_HEIGHT_SHIFT,
                        VDPU981_PP_IN_HEIGHT_WIDTH, InHeight);
   vcodec_av1_reg_field(Set, VDPU981_REG_PP_OUT_DIM,
                        VDPU981_PP_OUT_WIDTH_SHIFT,
                        VDPU981_PP_OUT_WIDTH_WIDTH, InWidth * 2u);
   vcodec_av1_reg_field(Set, VDPU981_REG_PP_OUT_DIM,
                        VDPU981_PP_OUT_HEIGHT_SHIFT,
                        VDPU981_PP_OUT_HEIGHT_WIDTH, InHeight * 2u);

   /* 后处理器 0 的横向与纵向重复次数各写 1；后处理器 1 不用。 */
   vcodec_av1_reg_field(Set, VDPU981_REG_PP_DUP, VDPU981_PP0_DUP_HOR_SHIFT,
                        VDPU981_PP0_DUP_HOR_WIDTH, 1u);
   vcodec_av1_reg_field(Set, VDPU981_REG_PP_DUP, VDPU981_PP0_DUP_VER_SHIFT,
                        VDPU981_PP0_DUP_VER_WIDTH, 1u);
   vcodec_av1_reg_field(Set, VDPU981_REG_PP_DUP, VDPU981_PP1_DUP_HOR_SHIFT,
                        VDPU981_PP1_DUP_HOR_WIDTH, 0u);
   vcodec_av1_reg_field(Set, VDPU981_REG_PP_DUP, VDPU981_PP1_DUP_VER_SHIFT,
                        VDPU981_PP1_DUP_VER_WIDTH, 0u);

   if (Out != NULL) {
      Out->LumaAddr = OutputAddr;
      /* 色度起点 = 行距 × 对齐高度，直接算，不依赖调用方填的 ChromaOffset。 */
      Out->ChromaAddr = OutputAddr +
                        (uint64_t)PpLayout->Stride * PpLayout->HeightAligned;
   }

   return VCODEC_AV1_PP_OK;
}
