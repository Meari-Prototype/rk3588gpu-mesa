/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-COM

/*
 * 解码缓冲布局的换算。尺寸的算法与 MPP 的 vdpu34x_com.c、hal_h264d_vdpu34x.c
 * 一致：行缓冲按 MPP 的系数先把每个维度按 64 对齐，再把每类大小按 64 字节对齐、
 * 依次排进一块；colmv 按 MPP 的段数与段大小算，最后按 128 字节对齐。私有表的
 * 四段取自 MPP 的 VDPU34X_* 常量，按 4 KiB 对齐。
 *
 * 帧编码（FrameMbsOnly 为 1）与场或 MBAFF（为 0）的区别只在 colmv：场与 MBAFF
 * 关掉 colmv 压缩，按场高（帧高的一半）的块布局计算后再乘 2，与 MPP 的
 * vdpu34x_h264d_setup_colmv_buf 相同。行缓冲两者用同一块：MPP 的基础系数
 * （vdpu34x_get_rcb_buf_size）已按两行的需要取大，其按格式细化的系数
 * （h264d_refine_rcb_size）在 MBAFF 时对 DBLK_ROW 与 STRMD_ROW 的取值仍小于
 * 基础系数计算出的段大小。
 *
 * 本层不分配内存、不写日志、没有全局可写状态，结果只取决于入参。输出表面、
 * colmv 与行缓冲的算式在 vcodec_layout_surface、vcodec_layout_colmv_size、
 * vcodec_layout_colmv_compressed、vcodec_layout_rcb 四个公共函数里，H.264、
 * VP9 与 HEVC 的布局共用。
 */

#include <string.h>

#include "vcodec_layout.h"

/* 行缓冲每类的系数与作用的维度：0 = 宽，1 = 高。次序是 MPP 排偏移时的次序。 */
static const struct {
   uint32_t     Reg;
   uint32_t     Coeff;
   uint32_t     Axis;
} layout_rcb[] = {
   { 139u, 22u, 0u },   /* DBLK_ROW */
   { 133u,  6u, 0u },   /* INTRA_ROW */
   { 134u,  1u, 0u },   /* TRANSD_ROW */
   { 136u,  3u, 0u },   /* STRMD_ROW */
   { 137u,  6u, 0u },   /* INTER_ROW */
   { 140u,  6u, 0u },   /* SAO_ROW */
   { 141u, 11u, 0u },   /* FBC_ROW */
   { 135u,  1u, 1u },   /* TRANSD_COL */
   { 138u,  3u, 1u },   /* INTER_COL */
   { 142u, 67u, 1u },   /* FILT_COL */
};

static const char *const layout_reason[] = {
   "OK",
   "SIZE_MIN",
   "SIZE_MAX",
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

uint64_t
vcodec_layout_stream_size (uint32_t Length)
{
   return align_up((uint64_t)Length, VCODEC_LAYOUT_STREAM_ALIGN);
}

const char *
vcodec_layout_reason_name (uint32_t Code)
{
   if (Code < VCODEC_LAYOUT_REJ_TOTAL)
      return layout_reason[Code];
   return "?";
}

uint64_t
vcodec_layout_colmv_compressed (uint32_t Width, uint32_t Height,
                                uint32_t SegWidth, uint32_t SegHeight)
{
   uint64_t SegCntW = ((uint64_t)Width + SegWidth - 1u) / SegWidth;
   uint64_t SegCntH = ((uint64_t)Height + SegHeight - 1u) / SegHeight;
   uint64_t SegHead = align_up(SegCntW, 16u) * SegCntH;
   uint64_t SegPayload = SegCntW * SegCntH * 64u * 16u;

   return align_up(SegHead + SegPayload, 128u);
}

uint64_t
vcodec_layout_colmv_size (uint32_t Width, uint32_t Height, uint32_t SegHeight,
                          uint32_t Frame)
{
   uint32_t WidthAligned, HeightAligned;

   WidthAligned = (uint32_t)align_up((uint64_t)Width, 64u);

   if (Frame != 0u) {
      HeightAligned = (uint32_t)align_up((uint64_t)Height, 64u);
      return vcodec_layout_colmv_compressed(WidthAligned, HeightAligned, 64u,
                                            SegHeight);
   }

   /*
    * 场或 MBAFF：MPP 按 pic_height_in_map_units 的高度（场高，帧高的一半）按 64
    * 对齐、按块布局计算，再乘 2。Height 是帧高，场高取帧的宏块行数折半向上取整
    * 再乘 16；帧的宏块行数为偶数时就是 PicHeightInMapUnits × 16。
    */
   {
      uint64_t FrameMbRows = ((uint64_t)Height + 15u) / 16u;
      uint64_t FieldHeight = (FrameMbRows + 1u) / 2u * 16u;
      uint64_t BlockW = WidthAligned / 4u;
      uint64_t BlockH;

      HeightAligned = (uint32_t)align_up(FieldHeight, 64u);
      BlockH = HeightAligned / 4u;
      return align_up(BlockW * BlockH * 16u, 128u) * 2u;
   }
}

uint64_t
vcodec_layout_rcb (uint32_t Width, uint32_t Height,
                   VCODEC_LAYOUT_RCB_ENTRY *Out)
{
   uint32_t WidthAligned, HeightAligned;
   uint32_t Offset;
   uint32_t i;

   WidthAligned = (uint32_t)align_up((uint64_t)Width, 64u);
   HeightAligned = (uint32_t)align_up((uint64_t)Height, 64u);

   Offset = 0u;
   for (i = 0u; i < VCODEC_RCB_COUNT; i++) {
      uint64_t Dim = (layout_rcb[i].Axis != 0u) ? HeightAligned : WidthAligned;
      uint32_t Size =
         (uint32_t)align_up(Dim * layout_rcb[i].Coeff, 64u);

      if (Out != NULL) {
         Out[i].Reg = layout_rcb[i].Reg;
         Out[i].Offset = Offset;
         Out[i].Size = Size;
      }
      Offset += Size;
   }
   return Offset;
}

/* 行距的 16 字节对齐与寄存器上界：两个布局入口都要满足。 */
static uint32_t
surface_bounds (uint32_t Stride, VCODEC_LAYOUT_ERROR *Err)
{
   if (Stride % VCODEC_LAYOUT_STRIDE_ALIGN != 0u ||
       Stride / VCODEC_LAYOUT_STRIDE_ALIGN > VCODEC_LAYOUT_STRIDE_UNITS_MAX)
      return reject(Err, VCODEC_LAYOUT_REJ_STRIDE, "stride", Stride);
   return VCODEC_LAYOUT_OK;
}

static uint32_t
surface_ysize_bound (uint32_t Stride, uint32_t HeightAligned,
                     VCODEC_LAYOUT_ERROR *Err)
{
   if ((uint64_t)Stride * HeightAligned / 16u >=
       (uint64_t)VCODEC_LAYOUT_YSIZE_UNITS_LIMIT)
      return reject(Err, VCODEC_LAYOUT_REJ_HEIGHT_ALIGN, "aligned_height",
                    HeightAligned);
   return VCODEC_LAYOUT_OK;
}

/* 按行距与对齐高度填表面：色度紧接亮度，4:2:0 的色度行数是亮度的一半。 */
static void
surface_fill (uint32_t Stride, uint32_t HeightAligned,
              VCODEC_LAYOUT_SURFACE *Out)
{
   Out->Stride = Stride;
   Out->StrideUnits = Stride / VCODEC_LAYOUT_STRIDE_ALIGN;
   Out->Height = HeightAligned;
   Out->YSize = (uint64_t)Stride * HeightAligned;
   Out->YSizeUnits = (uint32_t)(Out->YSize / 16u);
   Out->ChromaOffset = Out->YSize;
   Out->ChromaSize = (uint64_t)Stride * (HeightAligned / 2u);
   Out->Size = Out->YSize + Out->ChromaSize;
}

uint32_t
vcodec_layout_surface (uint32_t ByteWidth, uint32_t Height, uint32_t Stride,
                       uint32_t HeightAligned, uint32_t HeightAlign,
                       VCODEC_LAYOUT_SURFACE *Out, VCODEC_LAYOUT_ERROR *Err)
{
   uint32_t Ret;

   if (Out != NULL)
      memset(Out, 0, sizeof(*Out));
   if (Err != NULL) {
      Err->Code = VCODEC_LAYOUT_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }

   Ret = surface_bounds(Stride, Err);
   if (Ret != VCODEC_LAYOUT_OK)
      return Ret;
   if ((uint64_t)Stride < align_up((uint64_t)ByteWidth, 64u))
      return reject(Err, VCODEC_LAYOUT_REJ_STRIDE_SMALL, "stride", Stride);

   if (HeightAlign == 0u || HeightAligned % HeightAlign != 0u)
      return reject(Err, VCODEC_LAYOUT_REJ_HEIGHT_ALIGN, "aligned_height",
                    HeightAligned);
   if ((uint64_t)HeightAligned < align_up((uint64_t)Height, HeightAlign))
      return reject(Err, VCODEC_LAYOUT_REJ_HEIGHT_SMALL, "aligned_height",
                    HeightAligned);
   Ret = surface_ysize_bound(Stride, HeightAligned, Err);
   if (Ret != VCODEC_LAYOUT_OK)
      return Ret;

   if (Out != NULL)
      surface_fill(Stride, HeightAligned, Out);
   return VCODEC_LAYOUT_OK;
}

uint32_t
vcodec_layout (uint32_t Width, uint32_t Height, uint32_t Stride,
               uint32_t FrameMbsOnly, uint32_t StreamLength,
               VCODEC_LAYOUT *Out, VCODEC_LAYOUT_ERROR *Err)
{
   uint64_t MacroblockW, MacroblockH;
   uint32_t HeightAligned, Ret;

   if (Out != NULL)
      memset(Out, 0, sizeof(*Out));

   if (Err != NULL) {
      Err->Code = VCODEC_LAYOUT_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }

   if (Width < VCODEC_LAYOUT_MIN_DIM)
      return reject(Err, VCODEC_LAYOUT_REJ_SIZE_MIN, "width", Width);
   if (Height < VCODEC_LAYOUT_MIN_DIM)
      return reject(Err, VCODEC_LAYOUT_REJ_SIZE_MIN, "height", Height);

   /* SPS 格里宽、高是 12 位的宏块数。 */
   MacroblockW = ((uint64_t)Width + 15u) / 16u;
   MacroblockH = ((uint64_t)Height + 15u) / 16u;
   if (MacroblockW > VCODEC_LAYOUT_MAX_MBS)
      return reject(Err, VCODEC_LAYOUT_REJ_SIZE_MAX, "width", Width);
   if (MacroblockH > VCODEC_LAYOUT_MAX_MBS)
      return reject(Err, VCODEC_LAYOUT_REJ_SIZE_MAX, "height", Height);

   /* 编码高度按 16 行对齐后的表面。行距的"不小于"由 vcodec_h264_build 核对
    * （见头文件）。 */
   HeightAligned = (uint32_t)align_up((uint64_t)Height, VCODEC_LAYOUT_DIM_ALIGN);
   Ret = surface_bounds(Stride, Err);
   if (Ret != VCODEC_LAYOUT_OK)
      return Ret;
   Ret = surface_ysize_bound(Stride, HeightAligned, Err);
   if (Ret != VCODEC_LAYOUT_OK)
      return Ret;

   if (Out == NULL)
      return VCODEC_LAYOUT_OK;

   surface_fill(Stride, HeightAligned, &Out->Surface);

   /* 每帧 colmv：帧编码时按压缩布局（段高 16），场或 MBAFF 时按场高的块布局再
    * 乘 2。 */
   Out->ColmvSize = vcodec_layout_colmv_size(Width, Height, 16u, FrameMbsOnly);

   /* 行缓冲：十类按公共算式排进一块。 */
   Out->RcbSize = vcodec_layout_rcb(Width, Height, Out->Rcb);

   /* 私有表：CABAC、错误信息（0 字节）、SPS/PPS、RPS、缩放表。 */
   Out->Priv.CabacOffset = 0u;
   Out->Priv.CabacSize = VCODEC_LAYOUT_CABAC_SIZE;
   Out->Priv.ErrorOffset =
      (uint32_t)align_up(Out->Priv.CabacSize, VCODEC_LAYOUT_PRIV_ALIGN);
   Out->Priv.ErrorSize = 0u;
   Out->Priv.SpsPpsOffset = Out->Priv.ErrorOffset;
   Out->Priv.SpsPpsSize = VCODEC_LAYOUT_SPSPPS_SIZE;
   Out->Priv.RpsOffset = Out->Priv.SpsPpsOffset +
      (uint32_t)align_up(Out->Priv.SpsPpsSize, VCODEC_LAYOUT_PRIV_ALIGN);
   Out->Priv.RpsSize = VCODEC_LAYOUT_RPS_SIZE;
   Out->Priv.ScalingOffset = Out->Priv.RpsOffset +
      (uint32_t)align_up(Out->Priv.RpsSize, VCODEC_LAYOUT_PRIV_ALIGN);
   Out->Priv.ScalingSize = VCODEC_LAYOUT_SCALING_SIZE;
   Out->Priv.Size = Out->Priv.ScalingOffset +
      (uint32_t)align_up(Out->Priv.ScalingSize, VCODEC_LAYOUT_PRIV_ALIGN);

   Out->StreamSize = vcodec_layout_stream_size(StreamLength);

   return VCODEC_LAYOUT_OK;
}
