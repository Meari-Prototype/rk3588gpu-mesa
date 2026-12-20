/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-HEVC

/*
 * HEVC 编码的配置检查与缓冲布局。
 *
 * 尺寸的上下限是 64～4096 × 64～2304，宽、高都是偶数。宽的上限取 4096：厂商驱动
 * 在 RK3588 上编宽度超过 4096 的 HEVC 时要开两列以上的 tile（MPP h265e_ps.c 的
 * h265e_set_pps），本库不做 tile。高的上限与宽、高的下限与 H.264 一侧相同，两种
 * 编码用同一个编码核与同一套看门狗分档，同一块 NV12 输入面两种编码都能用。
 *
 * 布局的算式：编码宽、高各按 8 向上对齐，8 是最小 CU，也是基础段 0x310 填图像尺寸
 * 的取整单位。重建帧、缩略帧与同位运动矢量三种每帧缓冲的大小照 MPP
 * hal_h265e_vepu580.c 的 vepu580_h265_setup_hal_bufs：以 64×64 的 CTU 计块数，高
 * 方向多算一行 CTU；FBC 头按 8 KiB 向上对齐，同位运动矢量按 256 字节向上对齐，缩略
 * 帧不对齐。NV12 输入的色度起点（行距 × 按 16 对齐的高）与行距的三条要求（不小于
 * 宽、16 的倍数、不超过 0x338 的 16 位）与 H.264 一侧相同。运动搜索信息（只在调优
 * 开去模糊时用）、环路滤波缓冲（只在开 tile 时用）与外部行缓冲（只在宽超过 4096
 * 时用）在本库的范围里都不用，不算大小。
 *
 * 本层不分配内存、不写日志、没有全局可写状态，结果只取决于入参。
 */

#include <string.h>

#include "venc_h265.h"

/* 配置检查的短名，下标是 VENC_H265_CFG_REJ_*。 */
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

/* 布局自己的三项，从 VENC_H265_LAYOUT_REJ_STRIDE_MIN 起。 */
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
reject (VENC_H265_LAYOUT_ERROR *Err, uint32_t Code, const char *Field,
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
venc_h265_config_reason_name (uint32_t Code)
{
   if (Code < VENC_H265_CFG_REJ_TOTAL)
      return config_reason[Code];
   return NULL;
}

const char *
venc_h265_layout_reason_name (uint32_t Code)
{
   if (Code < VENC_H265_CFG_REJ_TOTAL)
      return config_reason[Code];
   if (Code < VENC_H265_LAYOUT_REJ_TOTAL)
      return layout_reason[Code - VENC_H265_LAYOUT_REJ_STRIDE_MIN];
   return "?";
}

uint32_t
venc_h265_check_config (uint32_t Width, uint32_t Height, uint32_t Profile,
                        const char **Field, uint32_t *Value)
{
   uint32_t Code = VENC_H265_CFG_OK;

   *Field = NULL;
   *Value = 0u;

   if (Width < VENC_H265_MIN_DIM)
      Code = VENC_H265_CFG_REJ_WIDTH_MIN;
   else if (Width > VENC_H265_MAX_WIDTH)
      Code = VENC_H265_CFG_REJ_WIDTH_MAX;
   else if (Height < VENC_H265_MIN_DIM)
      Code = VENC_H265_CFG_REJ_HEIGHT_MIN;
   else if (Height > VENC_H265_MAX_HEIGHT)
      Code = VENC_H265_CFG_REJ_HEIGHT_MAX;
   /* 色度是 4:2:0（规范 Table 6-1 的 SubWidthC、SubHeightC 都是 2），宽、高为偶数
    * 时色度平面才是整数行、整数字节，裁剪窗的偏移（7.4.3.2.1，2 像素一个单位）才
    * 表达得出。 */
   else if ((Width & 1u) != 0u)
      Code = VENC_H265_CFG_REJ_WIDTH_ODD;
   else if ((Height & 1u) != 0u)
      Code = VENC_H265_CFG_REJ_HEIGHT_ODD;
   /* 本库只编 8 位 4:2:0，Main 10 及其它 profile 都拒绝（A.3.2）。 */
   else if (Profile != VENC_H265_PROFILE_MAIN)
      Code = VENC_H265_CFG_REJ_PROFILE;

   switch (Code) {
   case VENC_H265_CFG_OK:
      break;
   case VENC_H265_CFG_REJ_WIDTH_MIN:
   case VENC_H265_CFG_REJ_WIDTH_MAX:
   case VENC_H265_CFG_REJ_WIDTH_ODD:
      *Field = "width";
      *Value = Width;
      break;
   case VENC_H265_CFG_REJ_HEIGHT_MIN:
   case VENC_H265_CFG_REJ_HEIGHT_MAX:
   case VENC_H265_CFG_REJ_HEIGHT_ODD:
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
venc_h265_layout (uint32_t Width, uint32_t Height, uint32_t Profile,
                  uint32_t StrideY, VENC_H265_LAYOUT *Out,
                  VENC_H265_LAYOUT_ERROR *Err)
{
   uint64_t AlignW, AlignH, CodedW, CodedH, CtbW, CtbH, FbcH, Blocks;
   const char *Field;
   uint32_t Value;
   uint32_t Code;

   if (Out != NULL)
      memset(Out, 0, sizeof(*Out));

   if (Err != NULL) {
      Err->Code = VENC_H265_LAYOUT_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }

   Code = venc_h265_check_config(Width, Height, Profile, &Field, &Value);
   if (Code != VENC_H265_CFG_OK)
      return reject(Err, Code, Field, Value);

   if (StrideY < Width)
      return reject(Err, VENC_H265_LAYOUT_REJ_STRIDE_MIN, "stride", StrideY);
   if (StrideY % VENC_H265_STRIDE_ALIGN != 0u)
      return reject(Err, VENC_H265_LAYOUT_REJ_STRIDE_ALIGN, "stride", StrideY);
   if (StrideY > VENC_H265_STRIDE_MAX)
      return reject(Err, VENC_H265_LAYOUT_REJ_STRIDE_MAX, "stride", StrideY);

   if (Out == NULL)
      return VENC_H265_LAYOUT_OK;

   AlignW = align_up(Width, VENC_H265_CTB_SIZE);
   AlignH = align_up(Height, VENC_H265_INPUT_H_ALIGN);
   CodedW = align_up(Width, VENC_H265_MIN_CB_SIZE);
   CodedH = align_up(Height, VENC_H265_MIN_CB_SIZE);
   CtbW = AlignW / VENC_H265_CTB_SIZE;
   CtbH = align_up(Height, VENC_H265_CTB_SIZE) / VENC_H265_CTB_SIZE;
   FbcH = (CtbH + 1u) * VENC_H265_CTB_SIZE;
   /* 三种每帧缓冲的块数，即 MPP vepu580_h265_setup_hal_bufs 的
    * mb_wd64 * mb_h64（高方向多一行 CTU）。 */
   Blocks = CtbW * (CtbH + 1u);

   Out->Width = Width;
   Out->Height = Height;
   Out->Profile = Profile;
   Out->AlignW = (uint32_t)AlignW;
   Out->AlignH = (uint32_t)AlignH;
   Out->CodedW = (uint32_t)CodedW;
   Out->CodedH = (uint32_t)CodedH;
   Out->CtbW = (uint32_t)CtbW;
   Out->CtbH = (uint32_t)CtbH;
   Out->FbcH = (uint32_t)FbcH;
   /* 亮度行距写 0x334；NV12 的色度行距与亮度行距相同，写 0x338。 */
   Out->StrideY = StrideY;
   Out->StrideC = StrideY;

   /* 色度起点是 0x284、0x288 相对 0x280 的偏移；MPP vepu580_h265_set_patch_info
    * 对 NV12 取行距 × 垂直行距，本库的垂直行距取按 16 对齐的高。 */
   Out->ChromaStart = (uint64_t)StrideY * AlignH;
   /* NV12 输入面：亮度之后接半数行的色度。 */
   Out->InputSize = Out->ChromaStart * 3u / 2u;

   /* FBC 头，写 0x28C、读参考 0x294：每块 64 字节，照 MPP
    * vepu580_h265_setup_hal_bufs 的 fbc_header_len 按 8 KiB 对齐。 */
   Out->FbcHdrSize = align_up(Blocks * 64u, VENC_H265_FBC_HDR_ALIGN);
   /* FBC 体，写 0x290、读参考 0x298，地址是头的地址加 FbcHdrSize（MPP
    * vepu580_h265_set_hw_address）；大小照 vepu580_h265_setup_hal_bufs。 */
   Out->FbcBdySize = Blocks * 4096u * 3u / 2u;
   /* 一份重建帧是头与体连在一起的一块。 */
   Out->RecnSize = Out->FbcHdrSize + Out->FbcBdySize;
   /* 缩略帧，写 0x2A4、读 0x2A8：照 MPP vepu580_h265_setup_hal_bufs，不对齐。 */
   Out->ThumbSize = Blocks * 256u;
   /* 同位运动矢量，写 0x29C、读 0x2A0：照 MPP vepu580_h265_setup_hal_bufs 的
    * mb_wd64 * mb_h64 * 16 * 6 按 256 字节对齐。硬件只在 0x374 的 colmv_stor、
    * colmv_load 置位时访问，本库不开时间域运动矢量预测，仍照 MPP 分配并给地址。 */
   Out->CmvSize = align_up(Blocks * 96u, VENC_H265_CMV_ALIGN);
   /* 码流缓冲（0x2B0 起的四笔）：按图像大小估一份，另留固定余量给参数集与码率
    * 波动，与 H.264 一侧相同。 */
   Out->StreamMin = (uint64_t)Width * Height * 3u / 2u +
                    VENC_H265_STREAM_RESERVE;

   return VENC_H265_LAYOUT_OK;
}
