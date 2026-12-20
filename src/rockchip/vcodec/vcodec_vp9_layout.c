/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-VP9

/*
 * VP9 解码缓冲布局的换算。行缓冲与 colmv 用 vcodec_layout.c 拆出的公共算式
 * （宽高按 64 对齐；colmv 按超块 64 的段布局），输出表面的行距与对齐高度由
 * 调用方给，由公共的 vcodec_layout_surface 核对与换算（对齐步长 64）：行距
 * 须是 16 的倍数且不小于 align(字节宽, 64)，对齐高度须是 64 的倍数且不小于
 * align(高, 64)，两者都不超出 reg018～020 的字段；色度紧接亮度。上下文块、每帧
 * 块与段图块的大小是定长算式，段图随尺寸变。码流长度按 16 字节对齐再加
 * 0x80：硬件从帧的第 0 字节自己解析非压缩头，寄存器里写的是补齐后的长度。
 *
 * 本层不分配内存、不写日志、没有全局可写状态，结果只取决于入参。
 */

#include <string.h>

#include "vcodec_vp9.h"

static const char *const vp9_layout_reason[] = {
   "OK",
   "SIZE_MIN",
   "SIZE_MAX",
   "BIT_DEPTH",
   "STRIDE",
   "STRIDE_SMALL",
   "HEIGHT_ALIGN",
   "HEIGHT_SMALL",
};

static uint64_t
align_up (uint64_t Value, uint64_t Align)
{
   return (Value + Align - 1u) / Align * Align;
}

/* 公共表面核对的原因码换成本层的原因码，字段名与取值不变。 */
static uint32_t
surface_code (uint32_t Code)
{
   switch (Code) {
   case VCODEC_LAYOUT_REJ_STRIDE:       return VCODEC_VP9_LAYOUT_REJ_STRIDE;
   case VCODEC_LAYOUT_REJ_STRIDE_SMALL: return VCODEC_VP9_LAYOUT_REJ_STRIDE_SMALL;
   case VCODEC_LAYOUT_REJ_HEIGHT_ALIGN: return VCODEC_VP9_LAYOUT_REJ_HEIGHT_ALIGN;
   default:                             return VCODEC_VP9_LAYOUT_REJ_HEIGHT_SMALL;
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
vcodec_vp9_layout_reason_name (uint32_t Code)
{
   if (Code < VCODEC_VP9_LAYOUT_REJ_TOTAL)
      return vp9_layout_reason[Code];
   return "?";
}

uint32_t
vcodec_vp9_layout (uint32_t Width, uint32_t Height, uint32_t BitDepth,
                   uint32_t Stride, uint32_t HeightAligned,
                   uint32_t StreamLength, VCODEC_VP9_LAYOUT *Out,
                   VCODEC_LAYOUT_ERROR *Err)
{
   VCODEC_LAYOUT_SURFACE Surface;
   uint64_t ByteWidth, SuperblockW, SuperblockH;
   uint32_t Ret;

   if (Out != NULL)
      memset(Out, 0, sizeof(*Out));

   if (Err != NULL) {
      Err->Code = VCODEC_VP9_LAYOUT_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }

   if (Width < VCODEC_VP9_MIN_DIM)
      return reject(Err, VCODEC_VP9_LAYOUT_REJ_SIZE_MIN, "width", Width);
   if (Width > VCODEC_VP9_MAX_WIDTH)
      return reject(Err, VCODEC_VP9_LAYOUT_REJ_SIZE_MAX, "width", Width);
   if (Height < VCODEC_VP9_MIN_DIM)
      return reject(Err, VCODEC_VP9_LAYOUT_REJ_SIZE_MIN, "height", Height);
   if (Height > VCODEC_VP9_MAX_HEIGHT)
      return reject(Err, VCODEC_VP9_LAYOUT_REJ_SIZE_MAX, "height", Height);

   if (BitDepth != VCODEC_VP9_BIT_DEPTH_8 && BitDepth != VCODEC_VP9_BIT_DEPTH_10)
      return reject(Err, VCODEC_VP9_LAYOUT_REJ_BIT_DEPTH, "bit_depth", BitDepth);

   /* 亮度一行字节宽：8 位是宽，10 位按 ceil(宽 × 10 / 8)。 */
   if (BitDepth == VCODEC_VP9_BIT_DEPTH_10)
      ByteWidth = ((uint64_t)Width * 10u + 7u) / 8u;
   else
      ByteWidth = Width;

   Ret = vcodec_layout_surface((uint32_t)ByteWidth, Height, Stride,
                               HeightAligned, 64u, &Surface, Err);
   if (Ret != VCODEC_LAYOUT_OK)
      return reject(Err, surface_code(Ret), Err != NULL ? Err->Field : NULL,
                    Err != NULL ? Err->Value : 0u);

   if (Out == NULL)
      return VCODEC_VP9_LAYOUT_OK;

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

   /* 每帧 colmv：按超块 64 的压缩段布局，公共算式。 */
   Out->ColmvSize = vcodec_layout_colmv_size(Width, Height, 64u, 1u);

   Out->CtxSize = VCODEC_VP9_CTX_SIZE;
   Out->PerFrameSize = VCODEC_VP9_PERFRAME_SIZE;

   /* 段图：每个 64×64 超块 32 字节（8×8 块，每块 4 位），按 4 KiB 取整。 */
   SuperblockW = align_up((uint64_t)Width, 64u) / 64u;
   SuperblockH = align_up((uint64_t)Height, 64u) / 64u;
   Out->SegMapBlockSize =
      (uint32_t)align_up(SuperblockW * SuperblockH * 32u, 4096u);
   Out->SegMapSize = Out->SegMapBlockSize * VCODEC_VP9_SEGMAP_COUNT;

   Out->RcbSize = vcodec_layout_rcb(Width, Height, Out->Rcb);

   Out->StreamSize = vcodec_layout_stream_size(StreamLength) + 0x80u;

   return VCODEC_VP9_LAYOUT_OK;
}
