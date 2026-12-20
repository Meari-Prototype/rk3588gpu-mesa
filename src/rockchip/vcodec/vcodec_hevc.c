/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-HEVC

/*
 * HEVC 的图像级寄存器与入口。
 *
 * 一帧的寄存器分五段写：公共、参数、地址、POC 高位与统计。本模块把标准 DXVA
 * 的图像参数、片表与表面表换成这五段的每个可写偏移，同时把 SPS/PPS 格、参考集
 * 表与缩放表写进这一帧的私有表；CABAC 表由 vcodec_hevc_priv_init 预先写好。
 * 内核自管的偏移（0x028、0x02C、0x380、0x41C 与 0x424～0x430）不写。
 *
 * 参考与 POC 的偏移由 vcodec_hevc_refs_write 写：reg021 在公共段、reg065、
 * reg067～082、reg099 与 reg103 在参数段、reg132、reg164～179 与 reg181～196
 * 在地址段、reg200～204 是整段 POC 高位。入口不重复写这些偏移，写表的其余偏移
 * 由本模块按段补满，因此五个段的每个可写偏移都出现一次。
 *
 * 缩放表只在 scaling_list_enabled_flag 为 1 时写：这时 reg180 写缩放表段的地
 * 址，reg012 的 scanlist_addr_valid_en 置 1；关闭时不写 reg180、该位为 0。
 *
 * 码流缓冲只放这一帧的片段：每片段以三字节或四字节起始码开头，按片表次序首尾
 * 相接，覆盖整个长度，片外没有别的字节。入口把长度到 align(长度, 16) + 64 之间
 * 的字节清 0，reg016 写补齐后的长度，reg128 与 reg129 写缓冲起点。硬件从缓冲
 * 起点自己解析参数集与片头，不读片表的位置。
 *
 * 公共段的固定部分、行缓冲地址、统计段与超时分档用 vcodec_regs.c 的公共函数
 * （与 H.264、VP9 同一份）。硬件超时阈值按主线的四档按像素数取，像素数照
 * 主线的解码格式尺寸，宽按 64、高按 16 向上对齐（不按 CTB 对齐）；输入里的 TimeoutThreshold 非 0 时原样写入，故障
 * 用例写 1。出表前调 vcodec_wtab_finish 按内核的规则核对一遍。
 */

#include <string.h>

#include "vcodec_hevc.h"
#include "vdpu381_hevc_regs.h"
#include "vcodec_wtab.h"

/* 空参考槽的 bPicEntry：0xFF 是"未指定"，0x7F 的 Index7Bits 是"无效"。 */
#define REF_ENTRY_UNSPEC    0xFFu
#define REF_ENTRY_INVALID   0x7Fu

static uint64_t
align_up (uint64_t Value, uint64_t Align)
{
   return (Value + Align - 1u) / Align * Align;
}

static uint32_t
reject (VCODEC_HEVC_ERROR *Err, uint32_t Code, const char *Field,
        uint32_t Value)
{
   if (Err != NULL) {
      Err->Code  = Code;
      Err->Field = Field;
      Err->Value = Value;
   }
   return Code;
}

uint32_t
vcodec_hevc_reject_wtab (VCODEC_HEVC_ERROR *Err,
                         const struct VCODEC_WTAB_ERROR *W)
{
   if (Err != NULL) {
      Err->Code    = VCODEC_HEVC_REJ_WTAB;
      Err->Field   = W->Field;
      Err->Value   = W->Value;
      Err->Reg     = W->Reg;
      Err->SubCode = W->Code;
   }
   return VCODEC_HEVC_REJ_WTAB;
}

/*
 * 图像的像素尺寸、位深与 CTB 边长。宽、高是 PicWidthInMinCbsY 与
 * PicHeightInMinCbsY 乘最小编码块（1 << (log2_min_luma_coding_block_size_minus3
 * + 3)）；CTB 边长再加 log2_diff_max_min_luma_coding_block_size。几何值超出
 * 32 位或 CTB 超过 64 时给 0 或上限值，由布局层按尺寸界与 CTB 拒绝。
 */
static void
picture_geometry (const DXVA_PicParams_HEVC *Pic, uint32_t *Width,
                  uint32_t *Height, uint32_t *CtbSize, uint32_t *BitDepth)
{
   uint32_t MinLog2 = (uint32_t)Pic->log2_min_luma_coding_block_size_minus3 + 3u;
   uint32_t CtbLog2 = MinLog2 +
                      (uint32_t)Pic->log2_diff_max_min_luma_coding_block_size;
   uint64_t MinCb = (uint64_t)1u << MinLog2;
   uint64_t W = (uint64_t)Pic->PicWidthInMinCbsY * MinCb;
   uint64_t H = (uint64_t)Pic->PicHeightInMinCbsY * MinCb;

   *Width  = W > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)W;
   *Height = H > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)H;
   *CtbSize = CtbLog2 >= 32u ? 0u : (1u << CtbLog2);
   *BitDepth = 8u + (uint32_t)Pic->bit_depth_luma_minus8;
}

/* 码流缓冲里只能有这一帧的片段，且首尾相接覆盖整个长度。片越出码流由片头
 * 解析层报，这里查间隙、重叠与片外的字节。 */
static uint32_t
check_slice_coverage (const VCODEC_HEVC_BUILD_IN *In, VCODEC_HEVC_ERROR *Err)
{
   uint64_t End = 0u;
   uint32_t i;

   for (i = 0u; i < In->SliceCount; i++) {
      uint64_t Loc = In->Slices[i].BSNALunitDataLocation;
      uint64_t Len = In->Slices[i].SliceBytesInBuffer;

      if (Loc > In->StreamLength)
         return reject(Err, VCODEC_HEVC_REJ_SLICE_COUNT,
                       "BSNALunitDataLocation", (uint32_t)Loc);
      if (Len > In->StreamLength - Loc)
         return reject(Err, VCODEC_HEVC_REJ_SLICE_COUNT,
                       "SliceBytesInBuffer", (uint32_t)Len);

      if (i == 0u) {
         if (Loc != 0u)
            return reject(Err, VCODEC_HEVC_REJ_STREAM_EXTRA, "stream.extra",
                          (uint32_t)Loc);
      } else if (Loc != End) {
         return reject(Err, VCODEC_HEVC_REJ_SLICE_ORDER, "slice.location",
                       (uint32_t)Loc);
      }
      End = Loc + Len;
   }

   if (End != In->StreamLength)
      return reject(Err, VCODEC_HEVC_REJ_STREAM_EXTRA, "stream.extra",
                    (uint32_t)End);

   return VCODEC_HEVC_OK;
}

/*
 * 当前表面的布局与写进 reg018～020 的输出布局一致：表面已分配，行距等于
 * OutputStride，对齐高度等于 OutputHeight，位深等于码流的位深。参考表面再由
 * 参考层与当前表面比较，布局不同的参考按缺失处理。CurrPic 的号已在入口核对。
 */
static uint32_t
check_current_surface (const VCODEC_HEVC_BUILD_IN *In, uint32_t BitDepth,
                       VCODEC_HEVC_ERROR *Err)
{
   uint32_t Curr = In->Pic->CurrPic.Index7Bits;
   const VCODEC_HEVC_SURFACE *S = &In->Surfaces[Curr];

   if (S->LumaGpu == 0u || S->ColmvGpu == 0u)
      return reject(Err, VCODEC_HEVC_REJ_CUR_PIC, "CurrPic.Index7Bits", Curr);
   if (S->Stride != In->OutputStride)
      return reject(Err, VCODEC_HEVC_REJ_CUR_PIC, "CurrPic.Stride", S->Stride);
   if (S->HeightAligned != In->OutputHeight)
      return reject(Err, VCODEC_HEVC_REJ_CUR_PIC, "CurrPic.HeightAligned",
                    S->HeightAligned);
   if (S->BitDepth != BitDepth)
      return reject(Err, VCODEC_HEVC_REJ_CUR_PIC, "CurrPic.BitDepth",
                    S->BitDepth);
   return VCODEC_HEVC_OK;
}

/* 硬件超时阈值：像素数照主线取解码格式的尺寸，宽按 64、高按 16 向上对齐
 * （主线 VDPU381 HEVC 编码格式的步长），不按 CTB 对齐：1920×1040、CTB 64 的
 * 帧按 1920×1040 计（1080P 档），不按 1920×1088 计。布局层已核对宽高不超过
 * 8192×4352，对齐后不超出 32 位。 */
static uint32_t
timeout_threshold (const VCODEC_HEVC_BUILD_IN *In, uint32_t Width,
                   uint32_t Height)
{
   return vdpu381_timeout_threshold(In->TimeoutThreshold,
                                    (uint32_t)align_up(Width, 64u),
                                    (uint32_t)align_up(Height, 16u));
}

/* 公共段（寄存器 8～32）。reg021 由参考层写，这里不写。 */
static uint32_t
write_common (RKG_VID_SUB_PRIV *Table, const VCODEC_HEVC_BUILD_IN *In,
              const VCODEC_HEVC_LAYOUT *Layout, uint32_t Idr,
              uint32_t ScalingEnable, uint32_t Timeout,
              VCODEC_WTAB_ERROR *W)
{
   const DXVA_PicParams_HEVC *Pic = In->Pic;
   VDPU381_COMMON C;

   memset(&C, 0, sizeof(C));
   C.DecMode = VDPU381_HEVC_DEC_MODE;
   C.Reg012 = vdpu381_field_pack(Pic->tiles_enabled_flag != 0u ? 0u : 1u,
                                 VDPU381_REG012_WR_DDR_ALIGN_EN_SHIFT,
                                 VDPU381_REG012_WR_DDR_ALIGN_EN_WIDTH) |
              vdpu381_field_pack(1u, VDPU381_REG012_COLMV_COMPRESS_EN_SHIFT,
                                 VDPU381_REG012_COLMV_COMPRESS_EN_WIDTH) |
              vdpu381_field_pack(1u, VDPU381_REG012_WAIT_RESET_EN_SHIFT,
                                 VDPU381_REG012_WAIT_RESET_EN_WIDTH) |
              vdpu381_field_pack(ScalingEnable,
                                 VDPU381_REG012_HEVC_SCANLIST_ADDR_VALID_EN_SHIFT,
                                 VDPU381_REG012_HEVC_SCANLIST_ADDR_VALID_EN_WIDTH);
   C.Reg013 = vdpu381_field_pack(1u, VDPU381_REG013_TIMEOUT_MODE_SHIFT,
                                 VDPU381_REG013_TIMEOUT_MODE_WIDTH) |
              vdpu381_field_pack(1u,
                                 VDPU381_REG013_H26X_STREAMD_ERROR_MODE_SHIFT,
                                 VDPU381_REG013_H26X_STREAMD_ERROR_MODE_WIDTH) |
              vdpu381_field_pack(1u, VDPU381_REG013_COLMV_ERROR_MODE_SHIFT,
                                 VDPU381_REG013_COLMV_ERROR_MODE_WIDTH) |
              vdpu381_field_pack(1u, VDPU381_REG013_H26X_ERROR_MODE_SHIFT,
                                 VDPU381_REG013_H26X_ERROR_MODE_WIDTH) |
              vdpu381_field_pack(Idr, VDPU381_REG013_CUR_PIC_IS_IDR_SHIFT,
                                 VDPU381_REG013_CUR_PIC_IS_IDR_WIDTH);
   C.StreamSize = (uint32_t)Layout->StreamSize;
   C.SliceNum = In->SliceCount;
   C.StrideUnits = Layout->StrideUnits;
   C.YSizeUnits = Layout->YSizeUnits;
   C.WriteErrorCtrl = 0u;
   C.Reg028 = 0u;
   C.Timeout = Timeout;

   return vdpu381_write_common(Table, &C, W);
}

/* 参数段（寄存器 64～112）里参考层不写的偏移。reg064 的五个位都写 0：整帧、
 * 硬件参考集、整包与非末包，首片标志由硬件从片头解析。 */
static uint32_t
write_param (RKG_VID_SUB_PRIV *Table, VCODEC_WTAB_ERROR *W)
{
   uint32_t Ret, i;

#define PARAM_ADD(reg, value)                                                   \
   do {                                                                        \
      Ret = vdpu381_add_value(Table, (reg), (value), W);                       \
      if (Ret != VCODEC_WTAB_OK)                                               \
         return Ret;                                                           \
   } while (0)

   PARAM_ADD(VDPU381_REG_H26X_SET, 0u);
   PARAM_ADD(VDPU381_REG_CUR_BOT_POC, 0u);

   for (i = 0u; i < VDPU381_HEVC_RSVD_83_COUNT; i++)
      PARAM_ADD(VDPU381_REG_HEVC_RSVD_83 + 4u * i, 0u);

   for (i = 0u; i < VDPU381_HEVC_RSVD_100_COUNT; i++)
      PARAM_ADD(VDPU381_REG_HEVC_RSVD_100 + 4u * i, 0u);

   PARAM_ADD(VDPU381_REG_HEVC_LAYER, 0u);

   for (i = 0u; i < VDPU381_HEVC_RSVD_105_COUNT; i++)
      PARAM_ADD(VDPU381_REG_HEVC_RSVD_105 + 4u * i, 0u);

   PARAM_ADD(VDPU381_REG_ERROR_REF_INFO, 0u);

#undef PARAM_ADD

   return VCODEC_WTAB_OK;
}

/* 地址段（寄存器 128～197）里参考层不写的偏移。 */
static uint32_t
write_addr (RKG_VID_SUB_PRIV *Table, const VCODEC_HEVC_BUILD_IN *In,
            const VCODEC_HEVC_LAYOUT *Layout, uint32_t ScalingEnable,
            VCODEC_WTAB_ERROR *W)
{
   const DXVA_PicParams_HEVC *Pic = In->Pic;
   uint32_t Curr = Pic->CurrPic.Index7Bits;
   uint32_t Ret, i;

#define ADDR_ADD(reg, iova)                                                     \
   do {                                                                        \
      Ret = vdpu381_add_addr(Table, (reg), (iova), W);                         \
      if (Ret != VCODEC_WTAB_OK)                                               \
         return Ret;                                                           \
   } while (0)

#define VALUE_ADD(reg, value)                                                   \
   do {                                                                        \
      Ret = vdpu381_add_value(Table, (reg), (value), W);                       \
      if (Ret != VCODEC_WTAB_OK)                                               \
         return Ret;                                                           \
   } while (0)

   ADDR_ADD(VDPU381_REG_RLC_BASE, In->StreamGpu);
   ADDR_ADD(VDPU381_REG_RLCWRITE_BASE, In->StreamGpu);
   ADDR_ADD(VDPU381_REG_DECOUT_BASE, In->Surfaces[Curr].LumaGpu);
   ADDR_ADD(VDPU381_REG_COLMV_CUR_BASE, In->Surfaces[Curr].ColmvGpu);

   Ret = vdpu381_write_rcb(Table, In->RcbGpu, Layout->Rcb, W);
   if (Ret != VCODEC_WTAB_OK)
      return Ret;

   /* reg143～159 保留，reg160 与 reg162 只供 VP9，写普通值 0。 */
   for (i = 0u; i < 17u; i++)
      VALUE_ADD(VDPU381_REG_ADDR_RSVD_143 + 4u * i, 0u);
   VALUE_ADD(VDPU381_REG_DELTA_PROB_BASE, 0u);

   ADDR_ADD(VDPU381_REG_PPS_HEAD_BASE,
            In->PrivGpu + Layout->Priv.SpsPpsOffset);
   VALUE_ADD(VDPU381_REG_LAST_PROB_BASE, 0u);
   ADDR_ADD(VDPU381_REG_RPS_BASE, In->PrivGpu + Layout->Priv.RpsOffset);

   /* 缩放表只在打开时写地址；关闭时不写 reg180，硬件不读这一段。 */
   if (ScalingEnable != 0u)
      ADDR_ADD(VDPU381_REG_HEVC_SCANLIST,
               In->PrivGpu + Layout->Priv.ScalingOffset);

   ADDR_ADD(VDPU381_REG_CABAC_TABLE_BASE,
            In->PrivGpu + Layout->Priv.CabacOffset);

#undef ADDR_ADD
#undef VALUE_ADD

   return VCODEC_WTAB_OK;
}

const char *
vcodec_hevc_reason_name (uint32_t Code)
{
   switch (Code) {
   case VCODEC_HEVC_OK:                     return "OK";
   case VCODEC_HEVC_REJ_PRIV_NULL:          return "PRIV_NULL";
   case VCODEC_HEVC_REJ_PRIV_SIZE:          return "PRIV_SIZE";
   case VCODEC_HEVC_REJ_PIC_NULL:           return "PIC_NULL";
   case VCODEC_HEVC_REJ_PPS_ID:             return "PPS_ID";
   case VCODEC_HEVC_REJ_TILE:               return "TILE";
   case VCODEC_HEVC_REJ_SCALING:            return "SCALING";
   case VCODEC_HEVC_REJ_SLICE_NULL:         return "SLICE_NULL";
   case VCODEC_HEVC_REJ_SLICE_COUNT:        return "SLICE_COUNT";
   case VCODEC_HEVC_REJ_SLICE_START:        return "SLICE_START";
   case VCODEC_HEVC_REJ_SLICE_NAL:          return "SLICE_NAL";
   case VCODEC_HEVC_REJ_SLICE_FIRST:        return "SLICE_FIRST";
   case VCODEC_HEVC_REJ_SLICE_BITS:         return "SLICE_BITS";
   case VCODEC_HEVC_REJ_SLICE_SYNTAX:       return "SLICE_SYNTAX";
   case VCODEC_HEVC_REJ_RPS:                return "RPS";
   case VCODEC_HEVC_REJ_RPS_LT:             return "RPS_LT";
   case VCODEC_HEVC_REJ_TABLE_NULL:         return "TABLE_NULL";
   case VCODEC_HEVC_REJ_SURFACE_NULL:       return "SURFACE_NULL";
   case VCODEC_HEVC_REJ_CUR_PIC:            return "CUR_PIC";
   case VCODEC_HEVC_REJ_WTAB:               return "WTAB";
   case VCODEC_HEVC_REJ_INPUT_NULL:         return "INPUT_NULL";
   case VCODEC_HEVC_REJ_STREAM_NULL:        return "STREAM_NULL";
   case VCODEC_HEVC_REJ_STREAM_CAP:         return "STREAM_CAP";
   case VCODEC_HEVC_REJ_CHROMA:             return "CHROMA";
   case VCODEC_HEVC_REJ_BIT_DEPTH:          return "BIT_DEPTH";
   case VCODEC_HEVC_REJ_LAYOUT:             return "LAYOUT";
   case VCODEC_HEVC_REJ_SLICE_CHOP:         return "SLICE_CHOP";
   case VCODEC_HEVC_REJ_SLICE_ORDER:        return "SLICE_ORDER";
   case VCODEC_HEVC_REJ_STREAM_EXTRA:       return "STREAM_EXTRA";
   default:                                 return "?";
   }
}

uint32_t
vcodec_hevc_build (const VCODEC_HEVC_BUILD_IN *In, RKG_VID_SUB_PRIV *Priv,
                   VCODEC_HEVC_BUILD_OUT *Out, VCODEC_HEVC_ERROR *Err)
{
   VCODEC_HEVC_LAYOUT       Layout;
   VCODEC_LAYOUT_ERROR      LErr;
   VCODEC_WTAB_ERROR        WErr;
   VCODEC_HEVC_SLICE        Slice;
   VCODEC_HEVC_RPS          Rps;
   VCODEC_HEVC_REFS         Refs;
   uint32_t                 Width, Height, CtbSize, BitDepth;
   uint32_t                 ScalingEnable = 0u;
   uint32_t                 Idr = 0u;
   uint32_t                 Timeout;
   uint32_t                 Ret;
   uint32_t                 i;

   if (Err != NULL) {
      Err->Code  = VCODEC_HEVC_OK;
      Err->Field = NULL;
      Err->Value = 0u;
      Err->Reg   = 0u;
      Err->SubCode = 0u;
   }
   if (Out != NULL)
      memset(Out, 0, sizeof(*Out));

   if (In == NULL)
      return reject(Err, VCODEC_HEVC_REJ_INPUT_NULL, "in", 0u);
   if (In->Pic == NULL)
      return reject(Err, VCODEC_HEVC_REJ_PIC_NULL, "pic", 0u);
   if (Priv == NULL)
      return reject(Err, VCODEC_HEVC_REJ_TABLE_NULL, "table", 0u);
   if (In->PrivCpu == NULL)
      return reject(Err, VCODEC_HEVC_REJ_PRIV_NULL, "priv.cpu", 0u);
   if (In->Surfaces == NULL)
      return reject(Err, VCODEC_HEVC_REJ_SURFACE_NULL, "surfaces", 0u);
   if (In->Slices == NULL || In->SliceCount == 0u)
      return reject(Err, VCODEC_HEVC_REJ_SLICE_NULL, "slices",
                    In->Slices == NULL ? 0u : In->SliceCount);
   if (In->StreamCpu == NULL)
      return reject(Err, VCODEC_HEVC_REJ_STREAM_NULL, "stream.cpu", 0u);

   /* 只收 4:2:0，两个位深同为 8 位或同为 10 位。 */
   if (In->Pic->chroma_format_idc != 1u)
      return reject(Err, VCODEC_HEVC_REJ_CHROMA, "chroma_format_idc",
                    In->Pic->chroma_format_idc);
   if (In->Pic->separate_colour_plane_flag != 0u)
      return reject(Err, VCODEC_HEVC_REJ_CHROMA, "separate_colour_plane_flag",
                    In->Pic->separate_colour_plane_flag);
   if (In->Pic->bit_depth_luma_minus8 != In->Pic->bit_depth_chroma_minus8)
      return reject(Err, VCODEC_HEVC_REJ_BIT_DEPTH, "bit_depth_chroma_minus8",
                    In->Pic->bit_depth_chroma_minus8);
   if (In->Pic->bit_depth_luma_minus8 != 0u &&
       In->Pic->bit_depth_luma_minus8 != 2u)
      return reject(Err, VCODEC_HEVC_REJ_BIT_DEPTH, "bit_depth_luma_minus8",
                    In->Pic->bit_depth_luma_minus8);

   if (In->Pic->CurrPic.bPicEntry == REF_ENTRY_UNSPEC)
      return reject(Err, VCODEC_HEVC_REJ_CUR_PIC, "CurrPic",
                    In->Pic->CurrPic.bPicEntry);
   if (In->Pic->CurrPic.Index7Bits == REF_ENTRY_INVALID)
      return reject(Err, VCODEC_HEVC_REJ_CUR_PIC, "CurrPic.Index7Bits",
                    In->Pic->CurrPic.Index7Bits);

   for (i = 0u; i < In->SliceCount; i++) {
      if (In->Slices[i].wBadSliceChopping != 0u)
         return reject(Err, VCODEC_HEVC_REJ_SLICE_CHOP, "wBadSliceChopping",
                       In->Slices[i].wBadSliceChopping);
   }

   picture_geometry(In->Pic, &Width, &Height, &CtbSize, &BitDepth);

   Ret = vcodec_hevc_layout(Width, Height, BitDepth, CtbSize,
                            In->OutputStride, In->OutputHeight,
                            In->StreamLength, &Layout, &LErr);
   if (Ret != VCODEC_HEVC_LAYOUT_OK)
      return reject(Err, VCODEC_HEVC_REJ_LAYOUT, LErr.Field, LErr.Value);

   Ret = check_current_surface(In, BitDepth, Err);
   if (Ret != VCODEC_HEVC_OK)
      return Ret;

   /* 补齐后的长度不能超过缓冲容量，补齐的字节清 0。 */
   if (Layout.StreamSize > In->StreamCapacity)
      return reject(Err, VCODEC_HEVC_REJ_STREAM_CAP, "stream.capacity",
                    In->StreamCapacity);
   memset(In->StreamCpu + In->StreamLength, 0,
          (size_t)(Layout.StreamSize - In->StreamLength));

   Ret = check_slice_coverage(In, Err);
   if (Ret != VCODEC_HEVC_OK)
      return Ret;

   Ret = vcodec_hevc_slice_parse(In->Pic, In->Slices, In->SliceCount,
                                In->StreamCpu, In->StreamLength, &Slice, Err);
   if (Ret != VCODEC_HEVC_OK)
      return Ret;

   Idr = In->Pic->IdrPicFlag != 0u ? 1u : 0u;

   Ret = vcodec_hevc_spspps_write(In->Pic, Slice.PpsId,
                                  In->PrivCpu + Layout.Priv.SpsPpsOffset,
                                  Layout.Priv.SpsPpsSize, Err);
   if (Ret != VCODEC_HEVC_OK)
      return Ret;
   Ret = vcodec_hevc_scaling_write(In->Pic, In->Qm,
                                   In->PrivCpu + Layout.Priv.ScalingOffset,
                                   Layout.Priv.ScalingSize, &ScalingEnable, Err);
   if (Ret != VCODEC_HEVC_OK)
      return Ret;
   Ret = vcodec_hevc_rps_write(In->Pic, &Slice,
                               In->PrivCpu + Layout.Priv.RpsOffset,
                               Layout.Priv.RpsSize, &Rps, Err);
   if (Ret != VCODEC_HEVC_OK)
      return Ret;

   vcodec_wtab_init(Priv, VCODEC_WTAB_FMT_HEVC);

   Ret = vcodec_hevc_refs_write(In->Pic, In->Surfaces, In->GrayErrorSurface,
                                Priv, &Refs, Err);
   if (Ret != VCODEC_HEVC_OK)
      return Ret;

   Timeout = timeout_threshold(In, Width, Height);

   memset(&WErr, 0, sizeof(WErr));
   Ret = write_common(Priv, In, &Layout, Idr, ScalingEnable, Timeout, &WErr);
   if (Ret == VCODEC_WTAB_OK)
      Ret = write_param(Priv, &WErr);
   if (Ret == VCODEC_WTAB_OK)
      Ret = write_addr(Priv, In, &Layout, ScalingEnable, &WErr);
   if (Ret == VCODEC_WTAB_OK)
      Ret = vdpu381_write_stat(Priv, &WErr);
   if (Ret == VCODEC_WTAB_OK)
      Ret = vcodec_wtab_finish(Priv, In->ResvStart, In->ResvSize, &WErr);
   if (Ret != VCODEC_WTAB_OK)
      return vcodec_hevc_reject_wtab(Err, &WErr);

   if (Out != NULL) {
      Out->PpsId       = Slice.PpsId;
      Out->StWritten   = Rps.StWritten;
      Out->LtWritten   = Rps.LtWritten;
      for (i = 0u; i < Rps.LtWritten; i++)
         Out->LtIndex[i] = Rps.LtIndex[i];
      Out->RefRpsIdx   = Rps.RefRpsIdx;
      Out->MissingRefs = Refs.MissingRefs;
      Out->SliceCount  = In->SliceCount;
      Out->ErrorIsCurrent = Refs.ErrorIsCurrent;
      Out->ErrorGray   = Refs.ErrorGray;
   }

   return VCODEC_HEVC_OK;
}
