/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-HEVC

/*
 * HEVC 解码缓冲布局的换算。行缓冲与 colmv 用 vcodec_layout.c 的公共算式
 * （vcodec_layout_rcb、vcodec_layout_colmv_compressed），输出表面的行距与
 * 对齐高度由调用方给，由公共的 vcodec_layout_surface 核对与换算（对齐步长
 * 8）：行距须是 16 的倍数且不小于 align(字节宽, 64)，对齐高度须是 8 的倍数
 * 且不小于 align(高, 8)，两者都不超出 reg018～020 的字段；色度紧接亮度。
 *
 * 10 位的亮度一行是 ceil(宽 × 10 / 8) 字节：RK 的输出是紧凑 10 位，像素之间
 * 没有空隙。colmv 的段宽随 CTB 变（CTB 64 为 256、32 为 512、16 为 1024），
 * 段高等于 CTB，按 MPP 的 vdpu34x_get_colmv_size 的压缩布局算。私有表的四段
 * 大小是定长算式，偏移按 4 KiB 对齐。码流长度按 16 字节对齐再加 64：硬件从
 * 码流缓冲起点自己解析，寄存器里写的是补齐后的长度。
 *
 * 本层不分配内存、不写日志、没有全局可写状态，结果只取决于入参。
 */

#include <string.h>

#include "vcodec_hevc.h"

static const char *const hevc_layout_reason[] = {
   "OK",
   "SIZE_MIN",
   "SIZE_MAX",
   "BIT_DEPTH",
   "CTB",
   "STRIDE",
   "STRIDE_SMALL",
   "HEIGHT_ALIGN",
   "HEIGHT_SMALL",
};

/* 公共表面核对的原因码换成本层的原因码，字段名与取值不变。 */
static uint32_t
surface_code (uint32_t Code)
{
   switch (Code) {
   case VCODEC_LAYOUT_REJ_STRIDE:       return VCODEC_HEVC_LAYOUT_REJ_STRIDE;
   case VCODEC_LAYOUT_REJ_STRIDE_SMALL: return VCODEC_HEVC_LAYOUT_REJ_STRIDE_SMALL;
   case VCODEC_LAYOUT_REJ_HEIGHT_ALIGN: return VCODEC_HEVC_LAYOUT_REJ_HEIGHT_ALIGN;
   default:                             return VCODEC_HEVC_LAYOUT_REJ_HEIGHT_SMALL;
   }
}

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
vcodec_hevc_layout_reason_name (uint32_t Code)
{
   if (Code < VCODEC_HEVC_LAYOUT_REJ_TOTAL)
      return hevc_layout_reason[Code];
   return "?";
}

uint32_t
vcodec_hevc_layout (uint32_t Width, uint32_t Height, uint32_t BitDepth,
                    uint32_t CtbSize, uint32_t Stride, uint32_t HeightAligned,
                    uint32_t StreamLength, VCODEC_HEVC_LAYOUT *Out,
                    VCODEC_LAYOUT_ERROR *Err)
{
   VCODEC_LAYOUT_SURFACE Surface;
   uint64_t ByteWidth;
   uint32_t SegWidth, Ret;

   if (Out != NULL)
      memset(Out, 0, sizeof(*Out));

   if (Err != NULL) {
      Err->Code = VCODEC_HEVC_LAYOUT_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }

   if (Width < VCODEC_HEVC_MIN_DIM)
      return reject(Err, VCODEC_HEVC_LAYOUT_REJ_SIZE_MIN, "width", Width);
   if (Width > VCODEC_HEVC_MAX_WIDTH)
      return reject(Err, VCODEC_HEVC_LAYOUT_REJ_SIZE_MAX, "width", Width);
   if (Height < VCODEC_HEVC_MIN_DIM)
      return reject(Err, VCODEC_HEVC_LAYOUT_REJ_SIZE_MIN, "height", Height);
   if (Height > VCODEC_HEVC_MAX_HEIGHT)
      return reject(Err, VCODEC_HEVC_LAYOUT_REJ_SIZE_MAX, "height", Height);

   if (BitDepth != VCODEC_HEVC_BIT_DEPTH_8 &&
       BitDepth != VCODEC_HEVC_BIT_DEPTH_10)
      return reject(Err, VCODEC_HEVC_LAYOUT_REJ_BIT_DEPTH, "bit_depth",
                    BitDepth);

   if (CtbSize != VCODEC_HEVC_CTB_16 && CtbSize != VCODEC_HEVC_CTB_32 &&
       CtbSize != VCODEC_HEVC_CTB_64)
      return reject(Err, VCODEC_HEVC_LAYOUT_REJ_CTB, "ctb_size", CtbSize);

   /* 亮度一行字节宽：8 位是宽，10 位按 ceil(宽 × 10 / 8)。 */
   if (BitDepth == VCODEC_HEVC_BIT_DEPTH_10)
      ByteWidth = ((uint64_t)Width * 10u + 7u) / 8u;
   else
      ByteWidth = Width;

   Ret = vcodec_layout_surface((uint32_t)ByteWidth, Height, Stride,
                               HeightAligned, 8u, &Surface, Err);
   if (Ret != VCODEC_LAYOUT_OK)
      return reject(Err, surface_code(Ret), Err != NULL ? Err->Field : NULL,
                    Err != NULL ? Err->Value : 0u);

   if (Out == NULL)
      return VCODEC_HEVC_LAYOUT_OK;

   /* 输出表面：取公共换算的结果。 */
   Out->ByteWidth = (uint32_t)ByteWidth;
   Out->Stride = Surface.Stride;
   Out->StrideUnits = Surface.StrideUnits;
   Out->HeightAligned = Surface.Height;
   Out->YSize = Surface.YSize;
   Out->YSizeUnits = Surface.YSizeUnits;
   Out->ChromaOffset = Surface.ChromaOffset;
   Out->ChromaSize = Surface.ChromaSize;
   Out->SurfaceSize = Surface.Size;

   /* 每帧 colmv：段宽 = 16384 / CTB，段高 = CTB，公共压缩布局。 */
   SegWidth = (64u * 16u * 16u) / CtbSize;
   Out->ColmvSize =
      vcodec_layout_colmv_compressed(Width, Height, SegWidth, CtbSize);

   /* 行缓冲：十类按公共算式排进一块，与 H.264 同一次序。 */
   Out->RcbSize = vcodec_layout_rcb(Width, Height, Out->Rcb);

   /* 私有表：CABAC、SPS/PPS、参考集表、缩放表，各段按 4 KiB 对齐。 */
   Out->Priv.CabacOffset = VCODEC_HEVC_PRIV_CABAC_OFFSET;
   Out->Priv.CabacSize = VCODEC_HEVC_PRIV_CABAC_SIZE;
   Out->Priv.SpsPpsOffset = VCODEC_HEVC_PRIV_SPSPPS_OFFSET;
   Out->Priv.SpsPpsSize = VCODEC_HEVC_PRIV_SPSPPS_SIZE;
   Out->Priv.RpsOffset = VCODEC_HEVC_PRIV_RPS_OFFSET;
   Out->Priv.RpsSize = VCODEC_HEVC_PRIV_RPS_SIZE;
   Out->Priv.ScalingOffset = VCODEC_HEVC_PRIV_SCALING_OFFSET;
   Out->Priv.ScalingSize = VCODEC_HEVC_PRIV_SCALING_SIZE;
   Out->Priv.Size = VCODEC_HEVC_PRIV_SIZE;

   Out->StreamSize = vcodec_layout_stream_size(StreamLength) + 64u;

   return VCODEC_HEVC_LAYOUT_OK;
}
