/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-AV1

/*
 * AV1 解码缓冲布局的换算（VDPU981）。
 *
 * 内部参考表面是 4×4 分块格式：亮度 = align(align(宽, 16) × 位深, 128) / 8 ×
 * align(高, 16) 字节（宽高按 16 对齐，取主线与 MPP 两式中较大的一式，见
 * vcodec_av1.h），色度紧接亮度且是亮度的一半，mv 区从 align(亮度加色度, 64) 开始。mv 区取 MPP 的较大算式：
 * 每个方向的超块数多算一个，每个超块 384 字节（24 × 128 / 8），两个方向各
 * 一份并按 16 字节对齐，另加 512 字节；整块按 4 KiB 对齐。
 *
 * 后处理器输出线性 NV12 或 P010：亮度一行的字节宽是宽（NV12）或宽 × 2
 * （P010）；行距由调用方给，核对 16 的倍数与字节宽的下界；色度起点 = 行距 ×
 * 对齐高度，色度是高的一半。这一部分由 vcodec_av1_pp_layout 单独给出：
 * vcodec_av1_layout 用它，入口也按每帧后处理器写出的宽（放大后的宽）调用它。
 *
 * 解码器级块按 tile 列数装五类行缓冲，另装全局运动、tile 信息、颗粒、MC
 * 同步与全 0 段图区（与 mv 区一样大）；每作业块装 CDF 输入表与输出表。各段按 4 KiB 对齐。码流长度按 16 字节
 * 向上对齐，补齐的字节由调用方清 0。
 *
 * 本层不分配内存、不写日志、没有全局可写状态，结果只取决于入参。
 */

#include <string.h>

#include "vcodec_av1.h"

static const char *const av1_layout_reason[] = {
   "OK",
   "SIZE_MIN",
   "SIZE_MAX",
   "BIT_DEPTH",
   "TILE_COLS",
   "PP_FORMAT",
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
vcodec_av1_layout_reason_name (uint32_t Code)
{
   if (Code < VCODEC_AV1_LAYOUT_REJ_TOTAL)
      return av1_layout_reason[Code];
   return "?";
}

/* 把一段放进块内：起点按 Align 向上对齐，返回下一段的起点。 */
static uint64_t
put_block (VCODEC_AV1_BLOCK *Block, uint64_t Offset, uint64_t Size,
           uint64_t Align)
{
   Block->Offset = align_up(Offset, Align);
   Block->Size = Size;
   return Block->Offset + Size;
}

uint32_t
vcodec_av1_pp_layout (uint32_t Width, uint32_t Height, uint32_t OutputFormat,
                      uint32_t OutputStride, uint32_t OutputHeightAligned,
                      VCODEC_AV1_PP_OUT *Out, VCODEC_LAYOUT_ERROR *Err)
{
   uint64_t ByteWidth;

   if (Out != NULL)
      memset(Out, 0, sizeof(*Out));

   if (Err != NULL) {
      Err->Code = VCODEC_AV1_LAYOUT_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }

   if (OutputFormat != VCODEC_AV1_PP_FORMAT_NV12 &&
       OutputFormat != VCODEC_AV1_PP_FORMAT_P010)
      return reject(Err, VCODEC_AV1_LAYOUT_REJ_PP_FORMAT, "pp_format",
                    OutputFormat);

   /* 亮度一行的字节宽：NV12 是一个 8 位样本，P010 是两个 16 位样本的容器。 */
   if (OutputFormat == VCODEC_AV1_PP_FORMAT_P010)
      ByteWidth = (uint64_t)Width * 2u;
   else
      ByteWidth = Width;

   if (OutputStride % VCODEC_AV1_PP_STRIDE_ALIGN != 0u)
      return reject(Err, VCODEC_AV1_LAYOUT_REJ_STRIDE, "stride", OutputStride);
   if ((uint64_t)OutputStride < ByteWidth)
      return reject(Err, VCODEC_AV1_LAYOUT_REJ_STRIDE_SMALL, "stride",
                    OutputStride);

   if (OutputHeightAligned % VCODEC_AV1_PP_HEIGHT_ALIGN != 0u)
      return reject(Err, VCODEC_AV1_LAYOUT_REJ_HEIGHT_ALIGN,
                    "aligned_height", OutputHeightAligned);
   if ((uint64_t)OutputHeightAligned <
       align_up((uint64_t)Height, VCODEC_AV1_PP_HEIGHT_ALIGN))
      return reject(Err, VCODEC_AV1_LAYOUT_REJ_HEIGHT_SMALL,
                    "aligned_height", OutputHeightAligned);

   if (Out == NULL)
      return VCODEC_AV1_LAYOUT_OK;

   /* 亮度、色度紧接，色度起点按对齐高度算。 */
   Out->Format = OutputFormat;
   Out->ByteWidth = (uint32_t)ByteWidth;
   Out->Stride = OutputStride;
   Out->HeightAligned = OutputHeightAligned;
   Out->YSize = (uint64_t)OutputStride * OutputHeightAligned;
   Out->ChromaOffset = Out->YSize;
   Out->ChromaSize = (uint64_t)OutputStride * (OutputHeightAligned / 2u);
   Out->Size = Out->YSize + Out->ChromaSize;
   return VCODEC_AV1_LAYOUT_OK;
}

uint32_t
vcodec_av1_layout (uint32_t Width, uint32_t Height, uint32_t BitDepth,
                   uint32_t TileCols, uint32_t OutputFormat,
                   uint32_t OutputStride, uint32_t OutputHeightAligned,
                   uint32_t StreamLength, VCODEC_AV1_LAYOUT *Out,
                   VCODEC_LAYOUT_ERROR *Err)
{
   VCODEC_AV1_PP_OUT Pp;
   uint32_t Code;
   uint64_t LumaSize;
   uint64_t Height64, HeightSb, Stripe;
   uint64_t MvOffset;
   uint64_t SbCols, SbRows;
   uint64_t Offset;

   if (Out != NULL)
      memset(Out, 0, sizeof(*Out));

   if (Err != NULL) {
      Err->Code = VCODEC_AV1_LAYOUT_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }

   if (Width < VCODEC_AV1_MIN_DIM)
      return reject(Err, VCODEC_AV1_LAYOUT_REJ_SIZE_MIN, "width", Width);
   if (Width > VCODEC_AV1_MAX_WIDTH)
      return reject(Err, VCODEC_AV1_LAYOUT_REJ_SIZE_MAX, "width", Width);
   if (Height < VCODEC_AV1_MIN_DIM)
      return reject(Err, VCODEC_AV1_LAYOUT_REJ_SIZE_MIN, "height", Height);
   if (Height > VCODEC_AV1_MAX_HEIGHT)
      return reject(Err, VCODEC_AV1_LAYOUT_REJ_SIZE_MAX, "height", Height);

   if (BitDepth != VCODEC_AV1_BIT_DEPTH_8 &&
       BitDepth != VCODEC_AV1_BIT_DEPTH_10)
      return reject(Err, VCODEC_AV1_LAYOUT_REJ_BIT_DEPTH, "bit_depth",
                    BitDepth);

   if (TileCols < 1u || TileCols > VCODEC_AV1_MAX_TILE_COLS)
      return reject(Err, VCODEC_AV1_LAYOUT_REJ_TILE_COLS, "tile_cols",
                    TileCols);

   /* 后处理器输出按同一份核对（vcodec_av1_pp_layout）。 */
   Code = vcodec_av1_pp_layout(Width, Height, OutputFormat, OutputStride,
                               OutputHeightAligned, &Pp, Err);
   if (Code != VCODEC_AV1_LAYOUT_OK)
      return Code;

   if (Out == NULL)
      return VCODEC_AV1_LAYOUT_OK;

   Out->Width = Width;
   Out->Height = Height;
   Out->BitDepth = BitDepth;
   Out->TileCols = TileCols;

   /* 内部参考表面：亮度、色度、mv 区。宽高先按 16 对齐，一行的位数再按 128
      对齐（10 位时 MPP 的一式大于主线的一式）。 */
   LumaSize = align_up(align_up(Width, VCODEC_AV1_REF_DIM_ALIGN) * BitDepth,
                       VCODEC_AV1_REF_ROW_BITS_ALIGN) / 8u *
              align_up(Height, VCODEC_AV1_REF_DIM_ALIGN);
   Out->Ref.Width = Width;
   Out->Ref.Height = Height;
   Out->Ref.BitDepth = BitDepth;
   Out->Ref.LumaSize = LumaSize;
   Out->Ref.ChromaOffset = LumaSize;
   Out->Ref.ChromaSize = LumaSize / 2u;
   MvOffset = align_up(LumaSize + Out->Ref.ChromaSize,
                       VCODEC_AV1_REF_MV_OFFSET_ALIGN);
   SbCols = ((uint64_t)Width + 63u) / 64u + 1u;
   SbRows = ((uint64_t)Height + 63u) / 64u + 1u;
   Out->Ref.MvOffset = MvOffset;
   Out->Ref.MvSize = align_up(SbCols * SbRows * VCODEC_AV1_REF_MV_BLOCK_SIZE,
                              VCODEC_AV1_REF_MV_ALIGN) * 2u +
                     VCODEC_AV1_REF_MV_GUARD;
   Out->Ref.Size = align_up(MvOffset + Out->Ref.MvSize, VCODEC_AV1_REF_ALIGN);

   Out->Pp = Pp;

   /* 解码器级块：五类行缓冲按 tile 列数放大，其余各段定长。 */
   Height64 = align_up((uint64_t)Height, 64u);
   HeightSb = Height64 / 64u;
   Stripe = (Height64 + 8u + 63u) / 64u;

   Offset = put_block(&Out->Dec.DbData, 0u,
                      align_up(Height64 * 12u * BitDepth / 8u,
                               VCODEC_AV1_ROW_ALIGN) * TileCols,
                      VCODEC_AV1_DEC_ALIGN);
   Offset = put_block(&Out->Dec.DbCtrl, Offset,
                      align_up(Height64 * 8u, VCODEC_AV1_ROW_ALIGN) *
                      TileCols,
                      VCODEC_AV1_DEC_ALIGN);
   Offset = put_block(&Out->Dec.Cdef, Offset,
                      align_up(HeightSb * 44u * BitDepth * 16u / 8u,
                               VCODEC_AV1_ROW_ALIGN) * TileCols,
                      VCODEC_AV1_DEC_ALIGN);
   Offset = put_block(&Out->Dec.Sr, Offset,
                      align_up(HeightSb * (3040u + 1280u),
                               VCODEC_AV1_ROW_ALIGN) * TileCols,
                      VCODEC_AV1_DEC_ALIGN);
   Offset = put_block(&Out->Dec.Lr, Offset,
                      align_up(Stripe * 1536u * BitDepth / 8u,
                               VCODEC_AV1_ROW_ALIGN) * TileCols,
                      VCODEC_AV1_DEC_ALIGN);
   Offset = put_block(&Out->Dec.GlobalModel, Offset,
                      VCODEC_AV1_GLOBAL_MODEL_SIZE, VCODEC_AV1_DEC_ALIGN);
   Offset = put_block(&Out->Dec.TileInfo, Offset,
                      VCODEC_AV1_TILE_INFO_SIZE, VCODEC_AV1_DEC_ALIGN);
   Offset = put_block(&Out->Dec.FilmGrain, Offset,
                      VCODEC_AV1_FILM_GRAIN_SIZE, VCODEC_AV1_DEC_ALIGN);
   Offset = put_block(&Out->Dec.McSync, Offset,
                      VCODEC_AV1_MC_SYNC_SIZE, VCODEC_AV1_DEC_ALIGN);
   /* 全 0 段图区：与本布局的 mv 区一样大，供 primary ref 的 MI 网格与本帧不同时
    * 作段图读地址（规范 6.8.2 的 load_previous_segment_ids 取全 0 段号）。
    */
   Offset = put_block(&Out->Dec.SegMapZero, Offset, Out->Ref.MvSize,
                      VCODEC_AV1_DEC_ALIGN);
   Out->Dec.Size = align_up(Offset, VCODEC_AV1_DEC_ALIGN);

   /* 每作业块：CDF 输入表与输出表。 */
   Offset = put_block(&Out->Job.CdfIn, 0u, VCODEC_AV1_CDF_TABLE_SIZE,
                      VCODEC_AV1_JOB_ALIGN);
   Offset = put_block(&Out->Job.CdfOut, Offset, VCODEC_AV1_CDF_TABLE_SIZE,
                      VCODEC_AV1_JOB_ALIGN);
   Out->Job.Size = align_up(Offset, VCODEC_AV1_JOB_ALIGN);

   Out->StreamLength = StreamLength;
   Out->StreamSize = vcodec_av1_stream_size(StreamLength);

   return VCODEC_AV1_LAYOUT_OK;
}
