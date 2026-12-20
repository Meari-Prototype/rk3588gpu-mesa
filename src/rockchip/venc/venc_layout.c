/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-H264、VID-ENC-HEVC、VID-ENC-JPEG

/*
 * H.264 编码的缓冲布局换算。
 *
 * 算式与 MPP 的 hal_h264e_vepu580.c 的 setup_hal_bufs、setup_vepu580_prep 一致：
 * 对齐宽按 64、对齐高按 16 向上取整后再加 16 行给 FBC 硬件用；FBC 头按
 * "对齐宽 × 对齐高 / 64" 计并按 8 KiB 向上对齐，体是 "对齐宽 × 对齐高 × 3 / 2"；
 * 缩略帧按 "对齐宽 / 64 × FBC 高 / 64 × 256"（C 的从左到右求值，FBC 高是对齐高加
 * 16 行）计并按 8 KiB 向上对齐。输入是 NV12
 * 的一块平面，亮度行距由调用方给，色度行距与亮度行距相同，色度起点在"行距 × 对齐高"。
 *
 * 输入行距的要求来自基础段的两个寄存器：亮度行距写 0x334 的 17 位，色度行距写
 * 0x338 的 16 位，两者取同一个值，因此上限由 16 位的那个决定，即 0xFFFF 字节。
 * 硬件按 16 像素一块取数，行距不是 16 的倍数时各块对不齐，所以要求是 16 的倍数。
 *
 * 本层不分配内存、不写日志、没有全局可写状态，结果只取决于入参。
 */

#include <string.h>

#include "venc_h264.h"

/* 配置检查的短名，下标是 VENC_H264_CFG_REJ_*。 */
static const char *const config_reason[] = {
   "OK",
   "WIDTH_MIN",
   "WIDTH_MAX",
   "HEIGHT_MIN",
   "HEIGHT_MAX",
   "WIDTH_ODD",
   "HEIGHT_ODD",
   "PROFILE",
};

/* 布局自己的三项，从 VENC_H264_LAYOUT_REJ_STRIDE_MIN 起。 */
static const char *const layout_reason[] = {
   "STRIDE_MIN",
   "STRIDE_ALIGN",
   "STRIDE_MAX",
};

static uint64_t
align_up (uint64_t Value, uint64_t Align)
{
   return (Value + Align - 1u) / Align * Align;
}

static uint32_t
reject (VENC_H264_LAYOUT_ERROR *Err, uint32_t Code, const char *Field,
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
venc_h264_config_reason_name (uint32_t Code)
{
   if (Code < VENC_H264_CFG_REJ_TOTAL)
      return config_reason[Code];
   return NULL;
}

const char *
venc_h264_layout_reason_name (uint32_t Code)
{
   if (Code < VENC_H264_CFG_REJ_TOTAL)
      return config_reason[Code];
   if (Code < VENC_H264_LAYOUT_REJ_TOTAL)
      return layout_reason[Code - VENC_H264_LAYOUT_REJ_STRIDE_MIN];
   return "?";
}

uint32_t
venc_h264_check_config (uint32_t Width, uint32_t Height, uint32_t Profile,
                        const char **Field, uint32_t *Value)
{
   uint32_t Code = VENC_H264_CFG_OK;

   *Field = NULL;
   *Value = 0u;

   if (Width < VENC_H264_MIN_DIM)
      Code = VENC_H264_CFG_REJ_WIDTH_MIN;
   else if (Width > VENC_H264_MAX_WIDTH)
      Code = VENC_H264_CFG_REJ_WIDTH_MAX;
   else if (Height < VENC_H264_MIN_DIM)
      Code = VENC_H264_CFG_REJ_HEIGHT_MIN;
   else if (Height > VENC_H264_MAX_HEIGHT)
      Code = VENC_H264_CFG_REJ_HEIGHT_MAX;
   /* 色度是 4:2:0，宽、高为偶数时色度平面才是整数行、整数字节，裁剪偏移（2 像素
    * 一个单位）才是整数。 */
   else if ((Width & 1u) != 0u)
      Code = VENC_H264_CFG_REJ_WIDTH_ODD;
   else if ((Height & 1u) != 0u)
      Code = VENC_H264_CFG_REJ_HEIGHT_ODD;
   else if (Profile != VENC_H264_PROFILE_BASELINE &&
            Profile != VENC_H264_PROFILE_MAIN &&
            Profile != VENC_H264_PROFILE_HIGH)
      Code = VENC_H264_CFG_REJ_PROFILE;

   switch (Code) {
   case VENC_H264_CFG_OK:
      break;
   case VENC_H264_CFG_REJ_WIDTH_MIN:
   case VENC_H264_CFG_REJ_WIDTH_MAX:
   case VENC_H264_CFG_REJ_WIDTH_ODD:
      *Field = "width";
      *Value = Width;
      break;
   case VENC_H264_CFG_REJ_HEIGHT_MIN:
   case VENC_H264_CFG_REJ_HEIGHT_MAX:
   case VENC_H264_CFG_REJ_HEIGHT_ODD:
      *Field = "height";
      *Value = Height;
      break;
   default:
      *Field = "profile";
      *Value = Profile;
      break;
   }
   return Code;
}

uint32_t
venc_h264_layout (uint32_t Width, uint32_t Height, uint32_t Profile,
                  uint32_t StrideY, VENC_H264_LAYOUT *Out,
                  VENC_H264_LAYOUT_ERROR *Err)
{
   uint64_t AlignW, AlignH, FbcH;
   const char *Field;
   uint32_t Value;
   uint32_t Code;

   if (Out != NULL)
      memset(Out, 0, sizeof(*Out));

   if (Err != NULL) {
      Err->Code = VENC_H264_LAYOUT_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }

   Code = venc_h264_check_config(Width, Height, Profile, &Field, &Value);
   if (Code != VENC_H264_CFG_OK)
      return reject(Err, Code, Field, Value);

   if (StrideY < Width)
      return reject(Err, VENC_H264_LAYOUT_REJ_STRIDE_MIN, "stride", StrideY);
   if (StrideY % VENC_H264_STRIDE_ALIGN != 0u)
      return reject(Err, VENC_H264_LAYOUT_REJ_STRIDE_ALIGN, "stride", StrideY);
   if (StrideY > VENC_H264_STRIDE_MAX)
      return reject(Err, VENC_H264_LAYOUT_REJ_STRIDE_MAX, "stride", StrideY);

   if (Out == NULL)
      return VENC_H264_LAYOUT_OK;

   AlignW = align_up(Width, VENC_H264_FBC_W_ALIGN);
   AlignH = align_up(Height, VENC_H264_DIM_ALIGN);
   FbcH = AlignH + VENC_H264_FBC_H_EXTRA;

   Out->Width = Width;
   Out->Height = Height;
   Out->Profile = Profile;
   Out->AlignW = (uint32_t)AlignW;
   Out->AlignH = (uint32_t)AlignH;
   Out->FbcH = (uint32_t)FbcH;
   Out->StrideY = StrideY;
   /* NV12 的色度行距与亮度行距相同，色度平面在半宽的列上取，行的字节数不变。 */
   Out->StrideC = StrideY;

   /* NV12 的一块平面：色度接在"对齐高"行亮度之后，色度自身也是对齐高的一半行。 */
   Out->ChromaStart = (uint64_t)StrideY * AlignH;
   Out->InputSize = Out->ChromaStart * 3u / 2u;

   /* 一份重建帧：FBC 头按 64 字节一块计，体连同 FBC 多出的 16 行。 */
   Out->FbcHdrSize = align_up(AlignW * FbcH / 64u, VENC_H264_FBC_HDR_ALIGN);
   Out->FbcBdySize = AlignW * FbcH * 3u / 2u;
   Out->RecnSize = Out->FbcHdrSize + Out->FbcBdySize;

   /* 缩略帧：从左到右求值，先乘高度再除 64，高度不截成 64 的整数倍——与 MPP
    * setup_hal_bufs 的 aligned_w / 64 * aligned_h / 64 * 256 相同。按两个方向各自
    * 整除算会少算不足 64 行的那一截（1080p 少 8 KiB）。 */
   Out->ThumbSize = align_up(AlignW / VENC_H264_FBC_W_ALIGN * FbcH /
                             VENC_H264_FBC_W_ALIGN * 256u,
                             VENC_H264_THUMB_ALIGN);

   /* 码流缓冲：按图像大小估一份，另留固定余量给参数集与码率波动。 */
   Out->StreamMin = (uint64_t)Width * Height * 3u / 2u +
                    VENC_H264_STREAM_RESERVE;

   return VENC_H264_LAYOUT_OK;
}
