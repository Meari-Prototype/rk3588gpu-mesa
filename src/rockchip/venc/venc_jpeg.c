/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-JPEG

/*
 * VEPU121 JPEG 编码的配置核对、分段计划、每段的寄存器映像与结果判定：按判定
 * 次序核对一次编码的配置，通过时填出编码方向的宏块数、分段（至多四段，每段
 * 一个核）、DRI、实际用的量化表、头长与每段的输出缓冲建议；再按计划与传入的
 * 地址写出每段 184 个寄存器的映像，发成单元 6、格式号 0x402 的写表并按内核共享
 * 头的同一份规则核对，再按内核读回的结果环一项判定该段是否成功、给出字节数。
 *
 * 输入格式的每像素字节数与行距对齐照 MPP hal/vpu/common/vepu_common.c 的
 * get_vepu_pixel_stride（YUV420SP 按 8 字节、YUV420P 按 16、YUYV/UYVY 按
 * 8 像素 × 2 字节、32 位 RGB 按 8 像素 × 4 字节）；I420 的色度行距（亮度的一
 * 半）与平面偏移照同文件的 get_vepu_offset_cfg。小图条件、每段行数与分段缓冲
 * 大小照 MPP hal/vpu/jpege/hal_jpege_vepu2_v2.c 的 hal_jpege_vepu2_get_task；
 * 寄存器映像照同文件的 hal_jpege_vepu2_gen_regs 与 multi_core_start。行距不满
 * 足时拒绝而不是照 MPP 向上对齐后继续编：向上对齐出的行距与缓冲的实际行距不
 * 同，编出的图错位。
 *
 * 约束照 venc_wtab.h 的头注释：纯 C，只包含标准头、本目录的头与 driver/ 的
 * 共享头；不分配内存、不写日志、没有全局可写状态。
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "vepu121_regs.h"
#include "venc_jpeg.h"

/*
 * 六种输入的每像素字节数与行距的字节对齐（下标是 VENC_JPEG_IN_* 的取值）。
 * 每像素字节数用于 0x0F4 的行长（Stride / Bpp）与行距下限（Stride ≥
 * Width × Bpp）；行距对齐是硬件宏块读入的要求（8 个像素一行）。
 */
static const uint8_t fmt_bpp[VENC_JPEG_IN_RGBA + 1u] = { 1u, 1u, 2u, 2u, 4u, 4u };
static const uint8_t fmt_stride_align[VENC_JPEG_IN_RGBA + 1u] = {
   8u, 16u, 16u, 16u, 32u, 32u,
};

/*
 * 六种输入的硬件格式号，进 0x128[7:4]（下标是 VENC_JPEG_IN_* 的取值）。取值
 * 照 MPP hal/vpu/common/vepu_common.h 的 VEPU_FMT_*：I420 0、NV12 1、YUY2 2、
 * UYVY 3，四字节的 RGB 同为 RGB888 的 7。
 */
static const uint8_t fmt_hw_code[VENC_JPEG_IN_RGBA + 1u] = { 1u, 0u, 2u, 3u, 7u, 7u };

/*
 * 填出参的原因码、字段名与取值（Err 可省）。三类拒绝（计划、映像、结果）共
 * 用一个出参结构，填法相同。
 */
static void
err_set (VENC_JPEG_ERROR *Err, uint32_t Code, const char *Field, uint32_t Value,
         uint32_t Reg, uint32_t SubCode)
{
   if (Err != NULL) {
      Err->Code = Code;
      Err->Field = Field;
      Err->Value = Value;
      Err->Reg = Reg;
      Err->SubCode = SubCode;
   }
}

/*
 * 拒绝：计划整个清 0（调用方不会把半旧的计划交给后续步骤）、填出参的原因
 * 码、字段名与取值，返回原因码。Plan 在入参核对（码 1）时可能为 NULL。
 */
static uint32_t
plan_reject (VENC_JPEG_PLAN *Plan, VENC_JPEG_ERROR *Err, uint32_t Code,
             const char *Field, uint32_t Value, uint32_t Reg, uint32_t SubCode)
{
   if (Plan != NULL)
      memset(Plan, 0, sizeof(*Plan));
   err_set(Err, Code, Field, Value, Reg, SubCode);
   return Code;
}

uint32_t
venc_jpeg_plan (const VENC_JPEG_CFG *Cfg, VENC_JPEG_PLAN *Plan,
                VENC_JPEG_ERROR *Err)
{
   uint32_t We, He;        /* 编码方向的宽高 */
   uint32_t Bpp, Align;
   uint32_t MbW, MbH;
   uint32_t RowsPad;       /* 输入方向按 16 行对齐的行数 */
   uint32_t Rows[4];
   uint32_t Parts, Dri;
   uint32_t Per, Left;
   uint32_t First;
   uint32_t i;

   /* 入参为空：计划仍给得出参（Plan 非空时清 0），只是没有配置可核。 */
   if (Cfg == NULL)
      return plan_reject(Plan, Err, VENC_JPEG_REJ_INPUT, "cfg", 0u, 0u, 0u);
   if (Plan == NULL)
      return plan_reject(NULL, Err, VENC_JPEG_REJ_INPUT, "plan", 0u, 0u, 0u);

   /* 1. 先判旋转：编码方向的宽高取决于它。 */
   if (Cfg->Rotation != 0u && Cfg->Rotation != 90u && Cfg->Rotation != 270u)
      return plan_reject(Plan, Err, VENC_JPEG_REJ_ROTATION, "rotation",
                         Cfg->Rotation, 0u, 0u);

   /* 编码方向：旋转 90°/270° 时宽高互换，照 MPP mpp_enc_impl.c 的
    * proc_prep_cfg 与 hal_jpege_hdr.c 的 write_jpeg_SOFO_header。 */
   if (Cfg->Rotation == 90u || Cfg->Rotation == 270u) {
      We = Cfg->Height;
      He = Cfg->Width;
   } else {
      We = Cfg->Width;
      He = Cfg->Height;
   }

   /* 2. 编码宽与编码高（先宽后高）：字段名按编码尺寸来自哪个配置字段。 */
   if (We < VENC_JPEG_MIN_WIDTH || We > VENC_JPEG_MAX_DIM)
      return plan_reject(Plan, Err, VENC_JPEG_REJ_WIDTH,
                         (Cfg->Rotation != 0u) ? "height" : "width", We,
                         0u, 0u);
   if (He < VENC_JPEG_MIN_HEIGHT || He > VENC_JPEG_MAX_DIM)
      return plan_reject(Plan, Err, VENC_JPEG_REJ_HEIGHT,
                         (Cfg->Rotation != 0u) ? "width" : "height", He,
                         0u, 0u);

   /* 3. 输入格式。 */
   if (Cfg->Input > VENC_JPEG_IN_RGBA)
      return plan_reject(Plan, Err, VENC_JPEG_REJ_FORMAT, "input",
                         Cfg->Input, 0u, 0u);

   Bpp = fmt_bpp[Cfg->Input];
   Align = fmt_stride_align[Cfg->Input];

   /* 4. 行距三项：下限（盖住可见宽）、对齐、行长上限（0x0F4 的行长字段 14
    * 位，VEPU121_INPUT_INFO_ROW_LEN_MASK）。 */
   if (Cfg->Stride < Cfg->Width * Bpp)
      return plan_reject(Plan, Err, VENC_JPEG_REJ_STRIDE, "stride",
                         Cfg->Stride, 0u, 1u);
   if (Cfg->Stride % Align != 0u)
      return plan_reject(Plan, Err, VENC_JPEG_REJ_STRIDE, "stride",
                         Cfg->Stride, 0u, 2u);
   if (Cfg->Stride / Bpp > VEPU121_INPUT_INFO_ROW_LEN_MASK)
      return plan_reject(Plan, Err, VENC_JPEG_REJ_STRIDE, "stride",
                         Cfg->Stride, 0u, 3u);

   /* 5. 平面偏移：先判 1 号平面的三项再判 2 号平面的三项。下限按输入方向的
    * align16(Height) 行算：硬件按 16 行的宏块读输入，底部填充行是否真的不读
    * 没有原文，本库要求分配盖住整个宏块行；行数按亮度行距、色度行距折算。 */
   if (Cfg->Input != VENC_JPEG_IN_NV12 && Cfg->Input != VENC_JPEG_IN_I420) {
      /* YUY2、UYVY、BGRA、RGBA 是单平面格式：两个偏移都必须为 0。 */
      if (Cfg->Plane1Offset != 0u)
         return plan_reject(Plan, Err, VENC_JPEG_REJ_PLANE, "plane1_offset",
                            Cfg->Plane1Offset, 0u, 1u);
      if (Cfg->Plane2Offset != 0u)
         return plan_reject(Plan, Err, VENC_JPEG_REJ_PLANE, "plane2_offset",
                            Cfg->Plane2Offset, 0u, 1u);
   } else {
      RowsPad = (Cfg->Height + 15u) & ~15u;
      if (Cfg->Plane1Offset % 8u != 0u)
         return plan_reject(Plan, Err, VENC_JPEG_REJ_PLANE, "plane1_offset",
                            Cfg->Plane1Offset, 0u, 2u);
      if (Cfg->Plane1Offset < Cfg->Stride * RowsPad)
         return plan_reject(Plan, Err, VENC_JPEG_REJ_PLANE, "plane1_offset",
                            Cfg->Plane1Offset, 0u, 3u);
      if (Cfg->Input == VENC_JPEG_IN_I420) {
         /* Cb、Cr 各占 align16(Height) / 2 行，色度行距是 Stride / 2。 */
         if (Cfg->Plane2Offset % 8u != 0u)
            return plan_reject(Plan, Err, VENC_JPEG_REJ_PLANE,
                               "plane2_offset", Cfg->Plane2Offset, 0u, 2u);
         if (Cfg->Plane2Offset <
             Cfg->Plane1Offset + (Cfg->Stride / 2u) * (RowsPad / 2u))
            return plan_reject(Plan, Err, VENC_JPEG_REJ_PLANE,
                               "plane2_offset", Cfg->Plane2Offset, 0u, 3u);
      } else {
         /* NV12 只有一个色度平面（CbCr），2 号平面用不到。 */
         if (Cfg->Plane2Offset != 0u)
            return plan_reject(Plan, Err, VENC_JPEG_REJ_PLANE,
                               "plane2_offset", Cfg->Plane2Offset, 0u, 1u);
      }
   }

   /* 6. 质量：大于 100 拒绝；质量 0 用调用方的表，量化项的取值域是 1～255，
    * 表里有 0 会编出非法码流。 */
   if (Cfg->Quality > 100u)
      return plan_reject(Plan, Err, VENC_JPEG_REJ_QUALITY, "quality",
                         Cfg->Quality, 0u, 0u);
   if (Cfg->Quality == 0u) {
      for (i = 0; i < 64u; i++) {
         if (Cfg->QtabY[i] == 0u)
            return plan_reject(Plan, Err, VENC_JPEG_REJ_QUALITY, "qtab_y",
                               0u, i, 0u);
      }
      for (i = 0; i < 64u; i++) {
         if (Cfg->QtabC[i] == 0u)
            return plan_reject(Plan, Err, VENC_JPEG_REJ_QUALITY, "qtab_c",
                               0u, i, 0u);
      }
   }

   /* 7. 分段数。 */
   if (Cfg->MaxParts == 0u || Cfg->MaxParts > VENC_JPEG_MAX_PARTS)
      return plan_reject(Plan, Err, VENC_JPEG_REJ_PARTS, "max_parts",
                         Cfg->MaxParts, 0u, 0u);

   /* 8. 标志位：VENC_JPEG_F_NO_APP0 以外的位都拒绝。 */
   if ((Cfg->Flags & (uint32_t)~(uint32_t)VENC_JPEG_F_NO_APP0) != 0u)
      return plan_reject(Plan, Err, VENC_JPEG_REJ_FLAGS, "flags",
                         Cfg->Flags, 0u, 0u);

   /* 核对全部通过，填计划。宏块数按编码方向。 */
   MbW = (We + 15u) / 16u;
   MbH = (He + 15u) / 16u;

   /*
    * 分段判定：N < 2、旋转（MPP multi_core_start 的旋转分支需沿输入水平列切分，
    * 且 270° 偏移式在末段较短时下溢，因此旋转时整张图采用单段作业）、小图
    * （MPP hal_jpege_vepu2_get_task 的条件：We × He ≤ 1280 × 720 且（He ≤ 720
    * 或 We ≤ 720））任一成立，或 DRI 的 16 位 Ri 放不下每段 MbW × ceil(MbH / N)
    * 个宏块（T.81 B.2.4.4）时，整张图一段、不写 DRI。否则每段 per =
    * ceil(MbH / N) 行、末段取余数，行数为 0 的段不算。N = 4 时每段行数与 MPP 的
    * ALIGN(mb_h, 4) / 4 相同。
    */
   if (Cfg->MaxParts < 2u || Cfg->Rotation != 0u ||
       (We * He <= 1280u * 720u && (He <= 720u || We <= 720u))) {
      Parts = 1u;
      Rows[0] = MbH;
      Dri = 0u;
   } else {
      Per = (MbH + Cfg->MaxParts - 1u) / Cfg->MaxParts;
      if (MbW * Per > 0xFFFFu) {
         Parts = 1u;
         Rows[0] = MbH;
         Dri = 0u;
      } else {
         Parts = 0u;
         Left = MbH;
         for (i = 0; i < Cfg->MaxParts; i++) {
            uint32_t r = (Per < Left) ? Per : Left;

            if (r != 0u) {
               Rows[Parts] = r;
               Parts++;
            }
            Left -= r;
         }
         Dri = MbW * Rows[0];
      }
   }

   memset(Plan, 0, sizeof(*Plan));
   Plan->MbW = MbW;
   Plan->MbH = MbH;
   Plan->Parts = Parts;
   Plan->Dri = Dri;
   First = 0u;
   for (i = 0; i < Parts; i++) {
      Plan->Rows[i] = Rows[i];
      Plan->FirstRow[i] = First;
      First += Rows[i];
      /* 每段输出缓冲的建议大小：按每像素 2 字节、4096 对齐（主线
       * rockchip_vpu_hw.c 的 JPEG 编码格式 max_depth = 2）；MPP 给每段
       * width × height / 2 字节，是同一尺寸的 1/4，原始公式未核实 [推断]。 */
      Plan->PartCap[i] = ((MbW * 16u * Rows[i] * 16u * 2u) + 4095u) & ~4095u;
   }

   /* 实际用的量化表：质量 1～100 从 K.1、K.2 换算，质量 0 就是调用方的两张
    * 表（表里没有 0 已核过）。 */
   if (Cfg->Quality == 0u) {
      memcpy(Plan->QtabY, Cfg->QtabY, sizeof(Plan->QtabY));
      memcpy(Plan->QtabC, Cfg->QtabC, sizeof(Plan->QtabC));
   } else {
      venc_jpeg_qtable(venc_jpeg_k1, Cfg->Quality, Plan->QtabY);
      venc_jpeg_qtable(venc_jpeg_k2, Cfg->Quality, Plan->QtabC);
   }

   Plan->HdrSize = venc_jpeg_header_size(Cfg->Flags, Plan->Dri);

   return VENC_JPEG_OK;
}

const char *
venc_jpeg_reason_name (uint32_t Code)
{
   switch (Code) {
   case VENC_JPEG_OK:           return "OK";
   case VENC_JPEG_REJ_INPUT:    return "INPUT";
   case VENC_JPEG_REJ_ROTATION: return "ROTATION";
   case VENC_JPEG_REJ_WIDTH:    return "WIDTH";
   case VENC_JPEG_REJ_HEIGHT:   return "HEIGHT";
   case VENC_JPEG_REJ_FORMAT:   return "FORMAT";
   case VENC_JPEG_REJ_STRIDE:   return "STRIDE";
   case VENC_JPEG_REJ_PLANE:    return "PLANE";
   case VENC_JPEG_REJ_QUALITY:  return "QUALITY";
   case VENC_JPEG_REJ_PARTS:    return "PARTS";
   case VENC_JPEG_REJ_FLAGS:    return "FLAGS";
   case VENC_JPEG_REJ_PART:     return "PART";
   case VENC_JPEG_REJ_ADDRESS:  return "ADDRESS";
   case VENC_JPEG_REJ_OUT_CAP:  return "OUT_CAP";
   default:                     return "?";
   }
}

/* ===================== 寄存器映像 ===================== */

/*
 * 映像的拒绝：映像整个清 0（调用方不会把半旧的映像交给内核）、填出参的原因
 * 码、字段名与取值，返回原因码。Img 在入参核对（码 1）时可能为 NULL。
 */
static uint32_t
img_reject (VENC_JPEG_IMG *Img, VENC_JPEG_ERROR *Err, uint32_t Code,
            const char *Field, uint32_t Value, uint32_t Reg, uint32_t SubCode)
{
   if (Img != NULL)
      memset(Img, 0, sizeof(*Img));
   err_set(Err, Code, Field, Value, Reg, SubCode);
   return Code;
}

uint32_t
venc_jpeg_img (const VENC_JPEG_CFG *Cfg, const VENC_JPEG_PLAN *Plan,
               uint32_t Part, uint32_t InGpu, uint32_t OutGpu, uint32_t OutCap,
               VENC_JPEG_IMG *Img, VENC_JPEG_ERROR *Err)
{
   uint64_t Off[3];        /* 平面 0、1、2 的平面偏移加本段偏移 */
   uint64_t Max;
   uint32_t HwMbW, HwMbH;  /* 写进 0x19C 的硬件输入方向宏块宽与高 */
   uint32_t XFill, YFill;
   uint32_t Last;
   uint32_t Rot;
   uint32_t Bpp;

   /* 入参为空：映像仍给得出参（Img 非空时清 0），只是没有参数可核。 */
   if (Cfg == NULL)
      return img_reject(Img, Err, VENC_JPEG_REJ_INPUT, "cfg", 0u, 0u, 0u);
   if (Plan == NULL)
      return img_reject(Img, Err, VENC_JPEG_REJ_INPUT, "plan", 0u, 0u, 0u);
   if (Img == NULL)
      return img_reject(NULL, Err, VENC_JPEG_REJ_INPUT, "img", 0u, 0u, 0u);

   /* 1. 段号。 */
   if (Part >= Plan->Parts)
      return img_reject(Img, Err, VENC_JPEG_REJ_PART, "part", Part, 0u, 0u);

   /* 2. 地址。平面偏移与本段偏移在 64 位里相加：判定通过之前，中间值本身
    * 就可能超出 32 位；判定通过之后再截回 32 位写进映像。 */
   Off[0] = (uint64_t)Plan->FirstRow[Part] * 16u * Cfg->Stride;
   Off[1] = 0u;
   Off[2] = 0u;
   if (Cfg->Input == VENC_JPEG_IN_NV12)
      Off[1] = (uint64_t)Cfg->Plane1Offset +
               (uint64_t)Plan->FirstRow[Part] * 8u * Cfg->Stride;
   else if (Cfg->Input == VENC_JPEG_IN_I420) {
      Off[1] = (uint64_t)Cfg->Plane1Offset +
               ((uint64_t)Plan->FirstRow[Part] * 8u * Cfg->Stride) / 2u;
      Off[2] = (uint64_t)Cfg->Plane2Offset +
               ((uint64_t)Plan->FirstRow[Part] * 8u * Cfg->Stride) / 2u;
   }
   Max = Off[0];
   if (Off[1] > Max)
      Max = Off[1];
   if (Off[2] > Max)
      Max = Off[2];

   if (InGpu == 0u)
      return img_reject(Img, Err, VENC_JPEG_REJ_ADDRESS, "in_gpu", 0u, 0u, 0u);
   if ((InGpu & 7u) != 0u)
      return img_reject(Img, Err, VENC_JPEG_REJ_ADDRESS, "in_gpu", InGpu,
                        0u, 0u);
   if ((uint64_t)InGpu + Max > 0xFFFFFFFFu)
      return img_reject(Img, Err, VENC_JPEG_REJ_ADDRESS, "in_gpu", InGpu,
                        0u, 0u);
   if (OutGpu == 0u)
      return img_reject(Img, Err, VENC_JPEG_REJ_ADDRESS, "out_gpu", 0u, 0u, 0u);
   if ((OutGpu & 7u) != 0u)
      return img_reject(Img, Err, VENC_JPEG_REJ_ADDRESS, "out_gpu", OutGpu,
                        0u, 0u);

   /* 3. 容量。 */
   if (OutCap < 8u)
      return img_reject(Img, Err, VENC_JPEG_REJ_OUT_CAP, "out_cap", OutCap,
                        0u, 0u);

   /* 核对全部通过，写映像：先整个清 0，未用到的寄存器都是 0，不依赖上一作
    * 业留下的值。 */
   memset(Img, 0, sizeof(*Img));

   /* 量化表：亮度 0x000 起 16 个字、色度 0x040 起 16 个字。 */
   venc_jpeg_qtab_regs(Plan->QtabY, &Img->R[VEPU121_QTAB_LUMA(0) / 4u]);
   venc_jpeg_qtab_regs(Plan->QtabC, &Img->R[VEPU121_QTAB_CHROMA(0) / 4u]);

   /* 输入平面地址：亮度加整段行数的偏移，色度加平面偏移与半行数的偏移；用
    * 不到的平面保持清 0（照主线 rockchip_vpu2_jpeg_enc_set_buffers 只写用到
    * 的平面）。 */
   Img->R[VEPU121_IN_PLANE0 / 4u] = (uint32_t)((uint64_t)InGpu + Off[0]);
   if (Cfg->Input == VENC_JPEG_IN_NV12 || Cfg->Input == VENC_JPEG_IN_I420)
      Img->R[VEPU121_IN_PLANE1 / 4u] = (uint32_t)((uint64_t)InGpu + Off[1]);
   if (Cfg->Input == VENC_JPEG_IN_I420)
      Img->R[VEPU121_IN_PLANE2 / 4u] = (uint32_t)((uint64_t)InGpu + Off[2]);

   /* 输出余量与 AXI 配置。 */
   Img->R[VEPU121_STRM_BUF_LIMIT / 4u] = OutCap;
   Img->R[VEPU121_AXI_CTRL / 4u] = 16u << VEPU121_AXI_CTRL_BURST_SHIFT;

   /* 裁剪填充：硬件按旋转前的输入方向读取图像并在内部旋转输出（MPP 的
    * syntax->width/height 为编码方向尺寸，hal_jpege_vepu2_gen_regs 在旋转时先交
    * 换回输入方向再算填充），因此 x_fill 与 y_fill 始终按输入方向的 Width、
    * Height 计算；列数以 4 像素为单位、行数按像素；y_fill 仅在末段写（分段时
    * 底部填充行属于末段，照 MPP multi_core_start 不旋转的一支），起始位偏移恒
    * 为 0。 */
   XFill = (((Cfg->Width + 15u) & ~15u) - Cfg->Width) / 4u;
   YFill = ((Cfg->Height + 15u) & ~15u) - Cfg->Height;
   Last = (Part == Plan->Parts - 1u) ? 1u : 0u;
   Img->R[VEPU121_OVER_FILL / 4u] =
      (XFill << VEPU121_OVER_FILL_FILL_RIGHT_SHIFT) | (Last != 0u ? YFill : 0u);

   /* 行长（像素）、输入格式与旋转。旋转字段取 VENC_JPEG_ROT_FIELD_* 的常
    * 量，不在此处写死取值。 */
   Bpp = fmt_bpp[Cfg->Input];
   Img->R[VEPU121_INPUT_INFO / 4u] = Cfg->Stride / Bpp;
   Rot = (Cfg->Rotation == 90u) ? VENC_JPEG_ROT_FIELD_90 :
         (Cfg->Rotation == 270u) ? VENC_JPEG_ROT_FIELD_270 : 0u;
   Img->R[VEPU121_IN_CTRL / 4u] =
      ((uint32_t)fmt_hw_code[Cfg->Input] << VEPU121_IN_CTRL_FMT_SHIFT) |
      (Rot << VEPU121_IN_CTRL_ROT_SHIFT);

   /* 输出码流地址：本段熵编码段的起点。 */
   Img->R[VEPU121_OUT_STRM / 4u] = OutGpu;

   /* RGB 到 YCbCr 的转换系数：BT.601 全范围（JFIF 规定 YCbCr 按它解释），六
    * 种输入都写（MPP gen_regs 的 BT.601 一支）。 */
   Img->R[VEPU121_RGB_COEF_AB / 4u] = 19589u | (38443u << 16);
   Img->R[VEPU121_RGB_COEF_CE / 4u] = 7504u | (37008u << 16);
   Img->R[VEPU121_RGB_COEF_F / 4u] = 46740u;

   /*
    * RGB 分量的位掩码，取自 MPP hal/vpu/common/vepu_common.c 的 vepu_rgb_cfg
    * （非 LE 表）的 MPP_FMT_BGRA8888 与 MPP_FMT_RGBA8888 两行。容易看错的
    * 地方：同文件的 vepu_rgb_le_cfg 表里 MPP_FMT_BGRA8888LE 的注释同样写
    * "ff: bgra"，掩码却是 r 15、g 23、b 31——两张表是一致的：LE 表按"小端
    * 32 位字"命名，MPP_FMT_ARGB8888LE（字 0xAARRGGBB，内存字节依次 B、G、
    * R、A）的掩码正是 r 23、g 15、b 7，与非 LE 表的 BGRA8888 同一内存次
    * 序、同一掩码（BGRA8888LE 一行按掩码对应内存字节 A、R、G、B）。RGBA
    * 同理：非 LE 表的 RGBA8888 与 LE 表的 ABGR8888LE 都是 r 7、g 15、b 23。
    * 硬件读法（推断，探针上板核对）：32 位 RGB 只开 swap32 时一个像素按小
    * 端 32 位字读，B、G、R、A 依次落在位 7:0、15:8、23:16、31:24，与
    * r 23、g 15、b 7 一致。
    */
   if (Cfg->Input == VENC_JPEG_IN_BGRA)
      Img->R[VEPU121_RGB_MASK / 4u] =
         (7u << VEPU121_RGB_MASK_B_SHIFT) |
         (15u << VEPU121_RGB_MASK_G_SHIFT) |
         (23u << VEPU121_RGB_MASK_R_SHIFT);
   else if (Cfg->Input == VENC_JPEG_IN_RGBA)
      Img->R[VEPU121_RGB_MASK / 4u] =
         (23u << VEPU121_RGB_MASK_B_SHIFT) |
         (15u << VEPU121_RGB_MASK_G_SHIFT) |
         (7u << VEPU121_RGB_MASK_R_SHIFT);

   /* 编码控制：硬件 0x19C 的宏块宽高按旋转前的输入方向填写（旋转时计划保证不分
    * 段，整张图一段，取输入方向的宏块宽 ceil(Width / 16) 与宏块高
    * ceil(Height / 16)；不旋转时取本段行数 Plan->Rows[Part] 与 Plan->MbW）；
    * 帧内、JPEG；bit0 启动位写 0，由内核写。 */
   HwMbW = (Cfg->Rotation != 0u) ? ((Cfg->Width + 15u) / 16u) : Plan->MbW;
   HwMbH = (Cfg->Rotation != 0u) ? ((Cfg->Height + 15u) / 16u) : Plan->Rows[Part];
   Img->R[VEPU121_ENC_CTRL / 4u] =
      (HwMbH << VEPU121_ENC_CTRL_MB_H_SHIFT) |
      (HwMbW << VEPU121_ENC_CTRL_MB_W_SHIFT) |
      VEPU121_ENC_CTRL_PIC_TYPE_INTRA | VEPU121_ENC_CTRL_ENC_FMT_JPEG;

   /* 字节交换：输出三位恒写 7；输入的交换照 MPP vepu_common.c 的
    * swap_8_in、swap_16_in、swap_32_in——YUV 三位全开，32 位 RGB 只开 32
    * 位。 */
   Img->R[VEPU121_DATA_ENDIAN / 4u] =
      7u << VEPU121_DATA_ENDIAN_OUT_SWAP_SHIFT;
   if (Cfg->Input <= VENC_JPEG_IN_UYVY)
      Img->R[VEPU121_DATA_ENDIAN / 4u] |= VEPU121_DATA_ENDIAN_IN_SWAP8 |
                                          VEPU121_DATA_ENDIAN_IN_SWAP16 |
                                          VEPU121_DATA_ENDIAN_IN_SWAP32;
   else
      Img->R[VEPU121_DATA_ENDIAN / 4u] |= VEPU121_DATA_ENDIAN_IN_SWAP32;

   /* 分段：非末段以重启标记收尾（0xFFD0 起按段号排），末段不写 bit24；段内
    * 重启的宏块行数恒 0。 */
   Img->R[VEPU121_JPEG_RST / 4u] =
      (0xFFD0u + Part) | (Last != 0u ? 0u : VEPU121_JPEG_RST_SLICE_END_RST);

   /* 中断：时钟门控与超时中断使能照 MPP gen_regs；片完成中断使能只在非末段
    * 写，与 0x1AC bit24 一致——作业校验要求两位同时开或同时关，片完成中断只
    * 出现在以 RST 收尾的作业里。 */
   Img->R[VEPU121_INT / 4u] =
      VEPU121_INT_CLK_GATING | VEPU121_INT_TIMEOUT_EN |
      (Last != 0u ? 0u : VEPU121_INT_SLICE_READY_EN);

   return VENC_JPEG_OK;
}

/* ===================== 写表 ===================== */

/*
 * 映像里的地址寄存器：输入三个平面与输出码流。只有这四个偏移在值非 0 时带地址
 * 标志，其余（含用不到的平面写 0）按普通值发。
 */
static uint32_t
emit_is_address (uint32_t Reg)
{
   switch (Reg) {
   case VEPU121_IN_PLANE0:
   case VEPU121_IN_PLANE1:
   case VEPU121_IN_PLANE2:
   case VEPU121_OUT_STRM:
      return 1u;
   default:
      return 0u;
   }
}

uint32_t
venc_jpeg_emit (const VENC_JPEG_IMG *Img, VENC_WTAB_PRIV *Priv,
                uint64_t ResvStart, uint64_t ResvSize,
                VENC_WTAB_ERROR *WErr)
{
   uint32_t N;
   uint32_t Reg;
   uint32_t Value;
   uint32_t Ret;

   /* 空指针按 magic 拒绝，只为不让函数解引用空指针；Priv 为空时由 venc_wtab_add
    * 按同一原因码与字段名 "priv" 报出。 */
   if (Img == NULL) {
      if (WErr != NULL) {
         WErr->Code = VENC_WTAB_REJ_MAGIC;
         WErr->Entry = VENC_WTAB_NO_ENTRY;
         WErr->Entry2 = VENC_WTAB_NO_ENTRY;
         WErr->Reg = 0u;
         WErr->Value = 0u;
         WErr->Kind = 0u;
         WErr->Field = "img";
      }
      return VENC_WTAB_REJ_MAGIC;
   }

   venc_wtab_init_unit(Priv, VENC_WTAB_UNIT_VEPU121, VENC_WTAB_FMT_JPEGE);

   /* 按偏移升序发 184 条，值为 0 的也发：一次作业写全 184 个寄存器，不依赖上一
    * 作业留下的值。 */
   for (N = 0u; N < VEPU121_REG_COUNT; N++) {
      Reg = VEPU121_REG(N);
      Value = Img->R[N];
      if (emit_is_address(Reg) != 0u && Value != 0u)
         Ret = venc_wtab_add_addr(Priv, (uint16_t)Reg, Value, WErr);
      else
         Ret = venc_wtab_add(Priv, (uint16_t)Reg, Value, WErr);
      if (Ret != VENC_WTAB_OK)
         return Ret;
   }

   /* 条目已按偏移升序，排序不动；核对按单元 6 的规则做，结论与内核相同。 */
   return venc_wtab_finish_unit(Priv, VENC_WTAB_UNIT_VEPU121, ResvStart, ResvSize,
                                WErr);
}

/* ===================== 码流尾 ===================== */

uint32_t
venc_jpeg_trailer (uint8_t *Out, uint32_t Cap)
{
   /* 缺省末段的 EOI 由硬件写，库不出尾；常量为 0 时由本函数写出 FF D9，调用
    * 方接在拼好的码流之后。 */
   if (VENC_JPEG_HW_WRITES_EOI != 0u)
      return 0u;
   if (Out == NULL || Cap < 2u)
      return 0u;
   Out[0] = 0xFFu;
   Out[1] = 0xD9u;
   return 2u;
}

/* ===================== 结果判定 ===================== */

/*
 * 结果判定的拒绝：填出参的原因码、字段名与取值，返回原因码（没有出参结构要
 * 清：结果环的一项是内核给的只读数据）。
 */
static uint32_t
res_reject (VENC_JPEG_ERROR *Err, uint32_t Code, const char *Field,
            uint32_t Value, uint32_t Reg, uint32_t SubCode)
{
   err_set(Err, Code, Field, Value, Reg, SubCode);
   return Code;
}

uint32_t
venc_jpeg_result (const rkgpu_video_enc_result *R, uint32_t Last,
                  uint32_t OutCap, uint32_t *Bytes, VENC_JPEG_ERROR *Err)
{
   uint32_t Done;

   /* 不通过时 *Bytes 写 0：先清，通过时再赋字节数。 */
   if (Bytes != NULL)
      *Bytes = 0u;

   /* 1. 出参结构本身：指针、版本与长度。 */
   if (R == NULL)
      return res_reject(Err, VENC_JPEG_RES_INPUT, "result", 0u, 0u, 0u);
   if (Bytes == NULL)
      return res_reject(Err, VENC_JPEG_RES_INPUT, "bytes", 0u, 0u, 0u);
   if (R->Size != sizeof(rkgpu_video_enc_result))
      return res_reject(Err, VENC_JPEG_RES_INPUT, "result.size", R->Size,
                        0u, 0u);
   if (R->Version != RKGPU_VIDEO_ENC_RESULT_VERSION)
      return res_reject(Err, VENC_JPEG_RES_INPUT, "result.version", R->Version,
                        0u, 0u);

   /* 2. 没有读到：结果环一项的九个读数都不作数。 */
   if (R->ReadOk == 0u)
      return res_reject(Err, VENC_JPEG_RES_READ, "result.read_ok", 0u, 0u, 0u);

   /* 3. 内核的判定不是完成（含"还没有判定"与表外取值）。 */
   if (R->Verdict != RKGPU_VID_ENC_RD_DONE)
      return res_reject(Err, VENC_JPEG_RES_VERDICT, "result.verdict",
                        R->Verdict, 0u, 0u);

   /* 4. 错误位：总线错、缓冲满与超时三位任一置位，作业即失败；这一项先于完
    * 成位，缓冲满时作业不会置完成位，只看完成位会把它当没跑完。 */
   if ((R->Status & VEPU121_INT_ERR_MASK) != 0u)
      return res_reject(Err, VENC_JPEG_RES_STATUS, "result.status", R->Status,
                        0u, R->Status & VEPU121_INT_ERR_MASK);

   /* 5. 完成位：末段与非末段视为完成的位可能不同，掩码由 Last 选；缺省两位
    * 都收，上板核实后由常量收窄。 */
   Done = (Last != 0u) ? VENC_JPEG_DONE_LAST : VENC_JPEG_DONE_PART;
   if ((R->Status & Done) == 0u)
      return res_reject(Err, VENC_JPEG_RES_NOT_DONE, "result.status",
                        R->Status, 0u, Done);

   /* 6、7. 字节数：0 与超过容量都拒绝，容量是余量、恰好写满不算溢出。 */
   if (R->BsBytes == 0u)
      return res_reject(Err, VENC_JPEG_RES_LENGTH_ZERO, "result.bs_bytes",
                        0u, 0u, 0u);
   if (R->BsBytes > OutCap)
      return res_reject(Err, VENC_JPEG_RES_LENGTH_MAX, "result.bs_bytes",
                        R->BsBytes, OutCap, 0u);

   *Bytes = R->BsBytes;
   return VENC_JPEG_RES_OK;
}

const char *
venc_jpeg_result_reason_name (uint32_t Code)
{
   switch (Code) {
   case VENC_JPEG_RES_OK:          return "OK";
   case VENC_JPEG_RES_INPUT:       return "INPUT";
   case VENC_JPEG_RES_READ:        return "READ";
   case VENC_JPEG_RES_VERDICT:     return "VERDICT";
   case VENC_JPEG_RES_STATUS:      return "STATUS";
   case VENC_JPEG_RES_NOT_DONE:    return "NOT_DONE";
   case VENC_JPEG_RES_LENGTH_ZERO: return "LENGTH_ZERO";
   case VENC_JPEG_RES_LENGTH_MAX:  return "LENGTH_MAX";
   default:                        return "?";
   }
}
