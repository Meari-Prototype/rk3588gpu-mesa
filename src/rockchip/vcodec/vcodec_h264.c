/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-H264

/*
 * H.264 的图像级寄存器与入口。
 *
 * 一帧的寄存器分五段写：公共、参数、地址、POC 高位与统计。本模块把标准 DXVA
 * 的图像参数与表面表换成这五段的每个可写偏移，同时把 SPS/PPS 格、RPS 与缩放表
 * 写进这一帧的私有表。内核自管的偏移（0x028、0x02C、0x380、0x41C 与
 * 0x424～0x430）不写：内核在启动时自己写这些寄存器。
 *
 * 无效的参考槽按 MPP 的填法处理：填最近一个有效参考的地址；前面还没有有效参考
 * 时填当前帧的地址，不填 0。参考帧与 colmv 各十六个地址，参考信息每格 8 位。
 *
 * 帧图的 POC 高位：槽位被替换成当前帧时写 3，其余写 0。场图的三十二个参考位
 * 按场排：第 i 个参考的顶场位写 0、底场位写 1；当前图的位写
 * CurrPic.AssociatedFlag（0 顶场、1 底场）。
 *
 * 第一个片的 NAL 头低 5 位为 5 表示 IDR，写 reg013 的 cur_pic_is_idr。码流缓冲
 * 里只能有这一帧的片（单元从缓冲起点自己找片），库查片表覆盖范围之外有没有片的
 * 起始码，有则拒绝。调用方给出 StreamCapacity 时，库还核对按 16 字节对齐的填充段
 * 全为 0。库不解析其余语法。
 *
 * 错误参考（reg132）与 reg021 的 error_intra_mode 按 MPP 的选法每帧判定（见
 * pick_error_ref）。没有选中时，调用方在输入的 GrayErrorSurface 里给了亮度地址
 * 非 0 的灰色表面就当错误参考。当前帧与每个有效参考的表面地址为 0 时拒绝。
 *
 * 公共段的固定部分、行缓冲地址、统计段与超时分档用 vcodec_regs.c 的公共函数
 * （与 HEVC、VP9 同一份）。超时阈值按整帧像素数取主线的四档，像素数照主线的
 * 解码格式尺寸，编码宽按 64、编码高按 16 向上对齐；故障用例用输入里的
 * TimeoutThreshold 覆盖。输出表面按 OutputStride、OutputHeight
 * 经 vcodec_layout_surface 核对，reg018～020 取它的结果。出表前调
 * vcodec_wtab_finish 按内核的规则核对一遍。
 */

#include <string.h>

#include "vcodec_h264.h"
#include "vdpu381_regs.h"
#include "vcodec_wtab.h"

/* reg021 的两个固定位，与 MPP 的 init_common_regs 相同：帧间错误按缺省方式处理
 * （inter_error_prc_mode 0），出错宏块做去块（error_deb_en 1）。error_intra_mode
 * 每帧按错误参考判定，见 pick_error_ref。 */
#define ERROR_INTER_PRC        0u
#define ERROR_DEB_EN           1u

#define REF_INFO_SLOTS         VDPU381_REF_INFO_SLOTS_PER_REG
#define POC_HIGH_REFS          VDPU381_POC_HIGH_REFS_PER_REG

static uint32_t
reject (VCODEC_H264_ERROR *Err, uint32_t Code, const char *Field,
        uint32_t Value)
{
   if (Err != NULL) {
      Err->Code  = Code;
      Err->Field = Field;
      Err->Value = Value;
   }
   return Code;
}

/* 写表追加或核对失败：原因码归到 WTAB，出参带核对层的字段名、取值、寄存器
 * 偏移与核对层原因码。 */
uint32_t
vcodec_h264_reject_wtab (VCODEC_H264_ERROR *Err,
                       const struct VCODEC_WTAB_ERROR *W)
{
   if (Err != NULL) {
      Err->Code    = VCODEC_H264_REJ_WTAB;
      Err->Field   = W->Field;
      Err->Value   = W->Value;
      Err->Reg     = W->Reg;
      Err->SubCode = W->Code;
   }
   return VCODEC_H264_REJ_WTAB;
}

/*
 * 地址段的第 Index 个参考槽的 DPB 下标。槽为空时用最近一个有效参考；还没有
 * 有效参考时用当前帧。Near 是最近一个有效参考的下标，-1 表示还没有。
 * 参考信息位（reg099～102）不用这个填法，空槽写 0。
 */
static uint32_t
ref_index (const DXVA_PicParams_H264 *Pic, uint32_t Index, int32_t Near)
{
   if (Pic->RefFrameList[Index].bPicEntry != 0xFFu)
      return Pic->RefFrameList[Index].Index7Bits;
   if (Near >= 0)
      return (uint32_t)Near;
   return Pic->CurrPic.Index7Bits;
}

/*
 * 错误参考：出错的宏块由硬件从 reg132 指向的表面隐藏。选法照 MPP
 * hal_h264d_vdpu34x.c 的参考循环：在十六个参考槽里取 FrameNumList 小于当前
 * frame_num、且大于已选值的一项，已选值从 0 起，因此 FrameNumList 为 0 的参考与
 * 空槽（FrameNumList 为 0）都不会被选中；长期参考同样按 FrameNumList（即
 * LongTermFrameIdx）比较。MPP 另要求该帧本身没有解码错误（errinfo）；本库没有
 * 逐帧的错误信息，以"有效参考且不是 non-existing 帧"代替：non-existing 帧是
 * 8.2.5.2 推出的、没有解码内容的帧，不能用来隐藏 [推断]。
 *
 * 选中且 weighted_pred_flag 为 0 时 reg021 的 error_intra_mode 为 0（出错宏块从
 * 错误参考拷贝）；选中而 weighted_pred_flag 为 1 时仍为 1。没有选中时错误参考是
 * 当前帧，error_intra_mode 为 1；这时调用方在 Gray 里给了亮度地址非 0 的灰色
 * 表面就当错误参考，error_intra_mode 清 0（见 vcodec_h264_build）。每帧重新
 * 判定：MPP 只在初始化时把 error_intra_mode 置 1，清 0 之后不再恢复，是 MPP 的
 * 跨帧残留，本库不沿用。
 * 输出 *Index 是错误参考的表面下标，*Intra 是 error_intra_mode，*Picked 为 1
 * 表示选中了有效参考（为 0 时 *Index 是当前帧的下标）。
 */
static void
pick_error_ref (const DXVA_PicParams_H264 *Pic, uint32_t *Index,
                uint32_t *Intra, uint32_t *Picked)
{
   uint32_t MinFrameNum = 0u;
   uint32_t i;

   *Index = Pic->CurrPic.Index7Bits;
   *Intra = 1u;
   *Picked = 0u;

   for (i = 0u; i < VDPU381_REF_COUNT; i++) {
      uint32_t FrameNum = Pic->FrameNumList[i];

      if (Pic->RefFrameList[i].bPicEntry == 0xFFu ||
          ((Pic->NonExistingFrameFlags >> i) & 1u) != 0u)
         continue;
      if (FrameNum < Pic->frame_num && FrameNum > MinFrameNum) {
         MinFrameNum = FrameNum;
         *Index = Pic->RefFrameList[i].Index7Bits;
         if (Pic->weighted_pred_flag == 0u)
            *Intra = 0u;
         *Picked = 1u;
      }
   }
}

/* reg021：两个固定位加本帧判定的 error_intra_mode。 */
static uint32_t
error_ctrl_value (uint32_t Intra)
{
   return vdpu381_field_pack(ERROR_INTER_PRC,
                             VDPU381_REG021_INTER_ERROR_PRC_MODE_SHIFT,
                             VDPU381_REG021_INTER_ERROR_PRC_MODE_WIDTH) |
          vdpu381_field_pack(Intra, VDPU381_REG021_ERROR_INTRA_MODE_SHIFT,
                             VDPU381_REG021_ERROR_INTRA_MODE_WIDTH) |
          vdpu381_field_pack(ERROR_DEB_EN, VDPU381_REG021_ERROR_DEB_EN_SHIFT,
                             VDPU381_REG021_ERROR_DEB_EN_WIDTH);
}

/*
 * 硬件读写的表面地址都不能为 0：内核与写表核对层都放行地址 0，地址为 0 时硬件
 * 会去读写 IOVA 0。当前帧的亮度与 colmv（reg130、reg131）
 * 必须非 0；每个有效参考的亮度必须非 0，ColmvValid 为 1 的参考的 colmv 也必须
 * 非 0。不满足时返回 REJ_ADDR，Field 为 "surfaces[].luma" 或 "surfaces[].colmv"，
 * Value 是该表面的下标（Index7Bits）。
 */
static uint32_t
check_surface_addresses (const VCODEC_H264_BUILD_IN *In, VCODEC_H264_ERROR *Err)
{
   const DXVA_PicParams_H264 *Pic = In->Pic;
   const VCODEC_H264_SURFACE *Surfaces = In->Surfaces;
   uint32_t                   Curr = Pic->CurrPic.Index7Bits;
   uint32_t                   i;

   if (Surfaces[Curr].LumaGpu == 0u)
      return reject(Err, VCODEC_H264_REJ_ADDR, "surfaces[].luma", Curr);
   if (Surfaces[Curr].ColmvGpu == 0u)
      return reject(Err, VCODEC_H264_REJ_ADDR, "surfaces[].colmv", Curr);

   for (i = 0u; i < VDPU381_REF_COUNT; i++) {
      uint32_t R;

      if (Pic->RefFrameList[i].bPicEntry == 0xFFu)
         continue;
      R = Pic->RefFrameList[i].Index7Bits;
      if (Surfaces[R].LumaGpu == 0u)
         return reject(Err, VCODEC_H264_REJ_ADDR, "surfaces[].luma", R);
      if (Surfaces[R].ColmvValid != 0u && Surfaces[R].ColmvGpu == 0u)
         return reject(Err, VCODEC_H264_REJ_ADDR, "surfaces[].colmv", R);
   }
   return VCODEC_H264_OK;
}

/*
 * 码流的填充段。reg016 写 StreamLength 按 16 字节向上对齐的长度，硬件会读
 * [StreamLength, align16(StreamLength)) 这至多 15 个字节；MPP 在对齐的同时把这一
 * 段清 0（h264d_fill.c 的 DataSize = MPP_ALIGN(strm_offset, 16) 与 memset）。
 * 本库的 StreamCpu 是只读指针，改为核对：StreamCapacity 非 0 时，对齐后的长度
 * 不能超过它（REJ_STREAM_CAP，Field "stream.capacity"，Value 是容量），填充段
 * 必须全为 0（REJ_STREAM_PAD，Field "stream.pad"，Value 是第一个非 0 字节相对
 * 码流起点的偏移）。StreamCapacity 为 0 时库不知道 StreamLength 之后有几个字节
 * 可读，不读填充段，由调用方保证它为 0。
 */
static uint32_t
check_stream_pad (const VCODEC_H264_BUILD_IN *In, VCODEC_H264_ERROR *Err)
{
   uint64_t Padded = vcodec_layout_stream_size(In->StreamLength);
   uint32_t Pos;

   if (In->StreamCapacity == 0u)
      return VCODEC_H264_OK;
   if (Padded > In->StreamCapacity)
      return reject(Err, VCODEC_H264_REJ_STREAM_CAP, "stream.capacity",
                    In->StreamCapacity);
   for (Pos = In->StreamLength; Pos < (uint32_t)Padded; Pos++) {
      if (In->StreamCpu[Pos] != 0u)
         return reject(Err, VCODEC_H264_REJ_STREAM_PAD, "stream.pad", Pos);
   }
   return VCODEC_H264_OK;
}

/* 编码宽高（宏块数乘 16）。 */
static uint32_t
coded_width (const DXVA_PicParams_H264 *Pic)
{
   return ((uint32_t)Pic->wFrameWidthInMbsMinus1 + 1u) * 16u;
}

static uint32_t
coded_height (const DXVA_PicParams_H264 *Pic)
{
   return ((uint32_t)Pic->wFrameHeightInMbsMinus1 + 1u) * 16u;
}

/* 向上对齐到 Align 的倍数。编码宽高不超过 65536，结果不超出 32 位。 */
static uint32_t
align_dim (uint32_t Value, uint32_t Align)
{
   return (Value + Align - 1u) / Align * Align;
}

/*
 * 第一个片的 NAL 头。起始码可以是三字节或四字节；给出的位置不在码流内或读不到
 * NAL 头时返回原因码。输出 *Idr 为 1 表示 NAL 类型是 5。
 */
static uint32_t
first_slice_idr (const VCODEC_H264_BUILD_IN *In, uint32_t *Idr,
                 VCODEC_H264_ERROR *Err)
{
   uint32_t       Off = In->Slices[0].BSNALunitDataLocation;
   uint32_t       Pos = Off;
   const uint8_t *Buf = In->StreamCpu;
   uint32_t       Len = In->StreamLength;

   if (Off >= Len)
      return reject(Err, VCODEC_H264_REJ_STREAM_RANGE,
                    "slice[0].BSNALunitDataLocation", Off);

   if (Pos + 3u <= Len && Buf[Pos] == 0u && Buf[Pos + 1u] == 0u &&
       Buf[Pos + 2u] == 1u)
      Pos += 3u;
   else if (Pos + 4u <= Len && Buf[Pos] == 0u && Buf[Pos + 1u] == 0u &&
            Buf[Pos + 2u] == 0u && Buf[Pos + 3u] == 1u)
      Pos += 4u;

   if (Pos >= Len)
      return reject(Err, VCODEC_H264_REJ_STREAM_RANGE,
                    "slice[0].BSNALunitDataLocation", Off);

   *Idr = ((Buf[Pos] & 0x1Fu) == 5u) ? 1u : 0u;
   return VCODEC_H264_OK;
}

/* Pos 处是三字节起始码 00 00 01，其后的 NAL 类型是 1（非 IDR 片）或 5（IDR 片）。
 * 调用方保证 Pos + 4 不超过码流长度。 */
static int
slice_start_at (const uint8_t *Buf, uint32_t Pos)
{
   uint32_t Type;

   if (Buf[Pos] != 0u || Buf[Pos + 1u] != 0u || Buf[Pos + 2u] != 1u)
      return 0;
   Type = Buf[Pos + 3u] & 0x1Fu;
   return (Type == 1u || Type == 5u) ? 1 : 0;
}

/*
 * 码流缓冲里不能有片表之外的片。解码单元从码流起点按起始码自己逐个解析 NAL，
 * 不读片表的位置：把一段含有多帧的码流整段提交时，单元解出的是缓冲里的第一帧，
 * 而不是片表描述的这一帧。这里查片表覆盖范围之前与之后两段，出现片的起始码时
 * 拒绝，Value 是那个起始码（00 00 01）的偏移。
 *
 * 覆盖范围从最小的片起点到最大的片终点；片终点是位置加 SliceBytesInBuffer，
 * 至少算到起始码与 NAL 头之后（四字节起始码共 5 字节），超出码流时截到码流末尾。
 * 片之间的空隙不查。参数集、AUD、SEI 与末尾的填充零不是片，不拒绝。片的 NAL 内部
 * 不会出现 00 00 01（防竞争字节），SliceBytesInBuffer 偏小也不会误判。
 */
static uint32_t
check_extra_slices (const VCODEC_H264_BUILD_IN *In, VCODEC_H264_ERROR *Err)
{
   const uint8_t *Buf = In->StreamCpu;
   uint32_t       Len = In->StreamLength;
   uint32_t       First = Len;
   uint32_t       Last = 0u;
   uint32_t       i, Pos;

   for (i = 0u; i < In->SliceCount; i++) {
      uint64_t Loc = In->Slices[i].BSNALunitDataLocation;
      uint64_t Bytes = In->Slices[i].SliceBytesInBuffer;
      uint64_t End = Loc + (Bytes > 5u ? Bytes : 5u);

      if (Loc < First)
         First = (uint32_t)Loc;
      if (End > Len)
         End = Len;
      if (End > Last)
         Last = (uint32_t)End;
   }

   for (Pos = 0u; Pos + 4u <= First; Pos++) {
      if (slice_start_at(Buf, Pos))
         return reject(Err, VCODEC_H264_REJ_STREAM_EXTRA, "stream.extra_slice",
                       Pos);
   }
   for (Pos = Last; Pos + 4u <= Len; Pos++) {
      if (slice_start_at(Buf, Pos))
         return reject(Err, VCODEC_H264_REJ_STREAM_EXTRA, "stream.extra_slice",
                       Pos);
   }
   return VCODEC_H264_OK;
}

/* 公共段（寄存器 8～32）。Surface 是按 OutputStride、OutputHeight 核对过的
 * 输出表面；ErrorIntra 是 pick_error_ref 判定的 error_intra_mode。 */
static uint32_t
write_common (RKG_VID_SUB_PRIV *Table, const VCODEC_H264_BUILD_IN *In,
              const VCODEC_LAYOUT *Layout,
              const VCODEC_LAYOUT_SURFACE *Surface, uint32_t Idr,
              uint32_t ErrorIntra, VCODEC_WTAB_ERROR *W)
{
   const DXVA_PicParams_H264 *Pic = In->Pic;
   VDPU381_COMMON C;

   memset(&C, 0, sizeof(C));
   C.DecMode = VCODEC_WTAB_FMT_H264;
   C.Reg012 = vdpu381_field_pack(Pic->frame_mbs_only_flag != 0u ? 1u : 0u,
                                 VDPU381_REG012_COLMV_COMPRESS_EN_SHIFT,
                                 VDPU381_REG012_COLMV_COMPRESS_EN_WIDTH) |
              vdpu381_field_pack(1u,
                                 VDPU381_REG012_WAIT_RESET_EN_SHIFT,
                                 VDPU381_REG012_WAIT_RESET_EN_WIDTH) |
              vdpu381_field_pack(1u,
                                 VDPU381_REG012_SCANLIST_ADDR_VALID_EN_SHIFT,
                                 VDPU381_REG012_SCANLIST_ADDR_VALID_EN_WIDTH);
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
   C.SliceNum = 0x3FFFu;
   C.StrideUnits = Surface->StrideUnits;
   C.YSizeUnits = Surface->YSizeUnits;
   C.WriteErrorCtrl = 1u;
   C.ErrorCtrl = error_ctrl_value(ErrorIntra);
   C.Reg028 = 0u;
   /* 超时分档的像素数照主线取解码格式的尺寸：编码宽按 64、编码高按 16 向上
    * 对齐（主线 VDPU381 H.264 编码格式的步长）。1904×1088 因此按 1920×1088
    * 判，落在 4K 档。 */
   C.Timeout = vdpu381_timeout_threshold(In->TimeoutThreshold,
                                         align_dim(coded_width(Pic), 64u),
                                         align_dim(coded_height(Pic), 16u));

   return vdpu381_write_common(Table, &C, W);
}

/* 参数段（寄存器 64～112）：当前与参考的 POC、每参考 8 位的参考信息。 */
static uint32_t
write_param (RKG_VID_SUB_PRIV *Table, const VCODEC_H264_BUILD_IN *In,
             VCODEC_WTAB_ERROR *W)
{
   const DXVA_PicParams_H264 *Pic = In->Pic;
   const VCODEC_H264_SURFACE *Surfaces = In->Surfaces;
   uint32_t Info[VDPU381_REF_COUNT / REF_INFO_SLOTS];
   int32_t  Near = -1;
   uint32_t i, Ret;

   memset(Info, 0, sizeof(Info));

#define PARAM_ADD(reg, value)                                                  \
   do {                                                                        \
      Ret = vdpu381_add_value(Table, (reg), (value), W);                       \
      if (Ret != VCODEC_WTAB_OK)                                               \
         return Ret;                                                           \
   } while (0)

   PARAM_ADD(VDPU381_REG_H26X_SET, 0u);
   PARAM_ADD(VDPU381_REG_CUR_TOP_POC,
             (uint32_t)Pic->CurrFieldOrderCnt[0]);
   PARAM_ADD(VDPU381_REG_CUR_BOT_POC,
             (uint32_t)Pic->CurrFieldOrderCnt[1]);

   for (i = 0u; i < VDPU381_REF_COUNT; i++) {
      PARAM_ADD(VDPU381_REG_REF_POC + 4u * (2u * i),
                (uint32_t)Pic->FieldOrderCntList[i][0]);
      PARAM_ADD(VDPU381_REG_REF_POC + 4u * (2u * i + 1u),
                (uint32_t)Pic->FieldOrderCntList[i][1]);
   }

   for (i = 0u; i < VDPU381_REF_COUNT; i++) {
      uint32_t R, Value;

      /*
       * 参考信息位只描述有效参考。无效或空的参考槽这 8 位全写 0；
       * 地址段（reg164～179 与 reg181～196）才用最近一个有效参考。
       */
      if (Pic->RefFrameList[i].bPicEntry == 0xFFu)
         continue;

      R = ref_index(Pic, i, Near);
      Near = (int32_t)R;

      Value = (Surfaces[R].FieldCoded != 0u ? 1u : 0u) |
              (((Pic->UsedForReferenceFlags >> (2u * i)) & 1u) << 1u) |
              (((Pic->UsedForReferenceFlags >> (2u * i + 1u)) & 1u) << 2u) |
              ((Surfaces[R].ColmvValid != 0u ? 1u : 0u) << 3u);
      Info[i / REF_INFO_SLOTS] |=
         Value << VDPU381_REF_INFO_SLOT_SHIFT(i);
   }

   for (i = 0u; i < VDPU381_REF_COUNT / REF_INFO_SLOTS; i++)
      PARAM_ADD(VDPU381_REG_REF_INFO + 4u * i, Info[i]);

   /* reg103～111 在 H.264 不用，reg112 是错误参考的场信息；这十个寄存器本库
    * 都写 0（reg112 清掉上一作业留下的场信息）。 */
   for (i = 0u; i < 10u; i++)
      PARAM_ADD(VDPU381_REG_REF_INFO + 4u * (VDPU381_REF_COUNT /
                                            REF_INFO_SLOTS) + 4u * i, 0u);

#undef PARAM_ADD

   return VCODEC_WTAB_OK;
}

/* 地址段（寄存器 128～197）。ErrorLuma 是错误参考的亮度地址（reg132）：选中
 * 有效参考时取它的表面，没有选中时取当前帧或调用方给的灰色表面。 */
static uint32_t
write_addr (RKG_VID_SUB_PRIV *Table, const VCODEC_H264_BUILD_IN *In,
            const VCODEC_LAYOUT *Layout, uint32_t ErrorLuma,
            VCODEC_WTAB_ERROR *W)
{
   const DXVA_PicParams_H264 *Pic = In->Pic;
   const VCODEC_H264_SURFACE *Surfaces = In->Surfaces;
   uint32_t Curr = Pic->CurrPic.Index7Bits;
   int32_t  Near = -1;
   uint32_t i, Ret;

#define ADDR_ADD(reg, iova)                                                    \
   do {                                                                        \
      Ret = vdpu381_add_addr(Table, (reg), (iova), W);                         \
      if (Ret != VCODEC_WTAB_OK)                                               \
         return Ret;                                                           \
   } while (0)

#define VALUE_ADD(reg, value)                                                  \
   do {                                                                        \
      Ret = vdpu381_add_value(Table, (reg), (value), W);                       \
      if (Ret != VCODEC_WTAB_OK)                                               \
         return Ret;                                                           \
   } while (0)

   ADDR_ADD(VDPU381_REG_RLC_BASE, In->StreamGpu);
   ADDR_ADD(VDPU381_REG_RLCWRITE_BASE, In->StreamGpu);
   ADDR_ADD(VDPU381_REG_DECOUT_BASE, Surfaces[Curr].LumaGpu);
   ADDR_ADD(VDPU381_REG_COLMV_CUR_BASE, Surfaces[Curr].ColmvGpu);
   ADDR_ADD(VDPU381_REG_ERROR_REF_BASE, ErrorLuma);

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

   for (i = 0u; i < VDPU381_REF_COUNT; i++) {
      uint32_t R = ref_index(Pic, i, Near);

      if (Pic->RefFrameList[i].bPicEntry != 0xFFu)
         Near = (int32_t)R;
      ADDR_ADD(VDPU381_REG_REF_BASE + 4u * i, Surfaces[R].LumaGpu);
   }

   ADDR_ADD(VDPU381_REG_SCANLIST_BASE,
            In->PrivGpu + Layout->Priv.ScalingOffset);

   Near = -1;
   for (i = 0u; i < VDPU381_REF_COUNT; i++) {
      uint32_t R = ref_index(Pic, i, Near);

      if (Pic->RefFrameList[i].bPicEntry != 0xFFu)
         Near = (int32_t)R;
      ADDR_ADD(VDPU381_REG_REF_COLMV_BASE + 4u * i, Surfaces[R].ColmvGpu);
   }

   ADDR_ADD(VDPU381_REG_CABAC_TABLE_BASE,
            In->PrivGpu + Layout->Priv.CabacOffset);

#undef ADDR_ADD
#undef VALUE_ADD

   return VCODEC_WTAB_OK;
}

/* POC 高位段（寄存器 200～204）。 */
static uint32_t
write_poc_high (RKG_VID_SUB_PRIV *Table, const VCODEC_H264_BUILD_IN *In,
                VCODEC_WTAB_ERROR *W)
{
   const DXVA_PicParams_H264 *Pic = In->Pic;
   uint32_t High[VDPU381_REF_COUNT * 2u / POC_HIGH_REFS];
   uint32_t Curr, i, Ret;
   int32_t  Near = -1;

   memset(High, 0, sizeof(High));
   Curr = Pic->CurrPic.Index7Bits;

   if (Pic->field_pic_flag != 0u) {
      /*
       * 场图：三十二个参考位按场排，2i 是第 i 个参考的顶场、2i+1 是底场。
       * MPP 在顶场位写 0、底场位写 1；顶场位本来清 0，只写底场位。当前图的位
       * 是顶底场标志（0 顶场、1 底场）。
       */
      for (i = 0u; i < VDPU381_REF_COUNT; i++) {
         High[(2u * i + 1u) / POC_HIGH_REFS] |=
            1u << VDPU381_POC_HIGH_REF_SHIFT(2u * i + 1u);
      }
      Curr = (Pic->CurrPic.AssociatedFlag != 0u) ? 1u : 0u;
   } else {
      for (i = 0u; i < VDPU381_REF_COUNT; i++) {
         uint32_t R = ref_index(Pic, i, Near);
         uint32_t Value = (R == Pic->CurrPic.Index7Bits) ? 3u : 0u;

         if (Pic->RefFrameList[i].bPicEntry != 0xFFu)
            Near = (int32_t)R;
         High[(2u * i) / POC_HIGH_REFS] |=
            Value << VDPU381_POC_HIGH_REF_SHIFT(2u * i);
         High[(2u * i + 1u) / POC_HIGH_REFS] |=
            Value << VDPU381_POC_HIGH_REF_SHIFT(2u * i + 1u);
      }
      Curr = 0u;
   }

#define POC_ADD(reg, value)                                                    \
   do {                                                                        \
      Ret = vdpu381_add_value(Table, (reg), (value), W);                       \
      if (Ret != VCODEC_WTAB_OK)                                               \
         return Ret;                                                           \
   } while (0)

   for (i = 0u; i < VDPU381_REF_COUNT * 2u / POC_HIGH_REFS; i++)
      POC_ADD(VDPU381_REG_REF_POC_HIGH + 4u * i, High[i]);
   POC_ADD(VDPU381_REG_CUR_POC_HIGH,
           vdpu381_field_pack(Curr, VDPU381_REG204_CUR_POC_HIGH_SHIFT,
                              VDPU381_REG204_CUR_POC_HIGH_WIDTH));

#undef POC_ADD

   return VCODEC_WTAB_OK;
}

uint32_t
vcodec_h264_build (const VCODEC_H264_BUILD_IN *In, RKG_VID_SUB_PRIV *Priv,
                   VCODEC_H264_BUILD_OUT *Out, VCODEC_H264_ERROR *Err)
{
   VCODEC_LAYOUT         Layout;
   VCODEC_LAYOUT_SURFACE Surface;
   VCODEC_LAYOUT_ERROR   LErr;
   VCODEC_WTAB_ERROR     WErr;
   uint32_t            ScalingEnable = 0u;
   uint32_t            Idr = 0u;
   uint32_t            ErrorRef, ErrorIntra, ErrorPicked;
   uint32_t            ErrorLuma;
   uint32_t            Ret;
   uint32_t            i;

   if (Err != NULL) {
      Err->Code  = VCODEC_H264_OK;
      Err->Field = NULL;
      Err->Value = 0;
      Err->Reg   = 0u;
      Err->SubCode = 0u;
   }
   if (Out != NULL) {
      Out->ErrorIsCurrent = 0u;
      Out->ErrorGray = 0u;
   }

   if (In == NULL)
      return reject(Err, VCODEC_H264_REJ_INPUT_NULL, "in", 0u);
   if (In->Pic == NULL)
      return reject(Err, VCODEC_H264_REJ_PIC_NULL, "pic", 0u);
   if (Priv == NULL)
      return reject(Err, VCODEC_H264_REJ_PRIV_NULL, "priv", 0u);
   if (In->PrivCpu == NULL)
      return reject(Err, VCODEC_H264_REJ_PRIV_NULL, "priv.cpu", 0u);
   if (In->Surfaces == NULL)
      return reject(Err, VCODEC_H264_REJ_SURFACE_NULL, "surfaces", 0u);
   if (In->Slices == NULL || In->SliceCount == 0u)
      return reject(Err, VCODEC_H264_REJ_SLICE_NULL, "slices",
                    In->Slices == NULL ? 0u : In->SliceCount);
   if (In->StreamCpu == NULL)
      return reject(Err, VCODEC_H264_REJ_STREAM_NULL, "stream.cpu", 0u);
   for (i = 0u; i < In->SliceCount; i++) {
      if (In->Slices[i].wBadSliceChopping != 0u)
         return reject(Err, VCODEC_H264_REJ_SLICE_CHOP, "wBadSliceChopping",
                       In->Slices[i].wBadSliceChopping);
   }

   Ret = check_surface_addresses(In, Err);
   if (Ret != VCODEC_H264_OK)
      return Ret;
   Ret = check_stream_pad(In, Err);
   if (Ret != VCODEC_H264_OK)
      return Ret;

   /*
    * 实际输出表面只在这里核对一次：行距是 16 的倍数且不小于 align(亮度一行字节数,
    * 64)，对齐高度是 16 的倍数且不小于编码高度，两者都在 reg018～020 的字段之内
    * （行距或对齐高度为 0 时按"偏小"拒绝）。硬件按 SPS 的尺寸写满整帧，表面
    * 偏小时写到表面之外。亮度一行的字节数：8 位等于编码宽；10 位按 RK 紧凑 10 位
    * 排（4 个样本占 5 字节，与 MPP 的 MPP_FMT_YUV420SP_10BIT 同一口径：
    * mpp_buf_slot.c 的 hor_stride × 8 / 10 是像素数），即 ceil(编码宽 × 10 / 8)。
    * 这一项同时拦住 10 位码流配 8 位表面：那样的行距只有编码宽，小于紧凑 10 位的
    * 一行，按 REJ_STRIDE 拒绝。单色的表面只写亮度，色度平面不看。先于
    * vcodec_layout 核对，vcodec_layout 对同一行距的核对因此总能通过。
    */
   const uint32_t byte_width =
      In->Pic->bit_depth_luma_minus8 == 2u
         ? (coded_width(In->Pic) * 10u + 7u) / 8u
         : coded_width(In->Pic);
   Ret = vcodec_layout_surface(byte_width, coded_height(In->Pic),
                               In->OutputStride, In->OutputHeight,
                               VCODEC_LAYOUT_DIM_ALIGN, &Surface, &LErr);
   if (Ret == VCODEC_LAYOUT_REJ_STRIDE || Ret == VCODEC_LAYOUT_REJ_STRIDE_SMALL)
      return reject(Err, VCODEC_H264_REJ_STRIDE, "output.stride",
                    In->OutputStride);
   if (Ret != VCODEC_LAYOUT_OK)
      return reject(Err, VCODEC_H264_REJ_HEIGHT, "output.height",
                    In->OutputHeight);

   Ret = vcodec_layout(coded_width(In->Pic), coded_height(In->Pic),
                       In->OutputStride, In->Pic->frame_mbs_only_flag,
                       In->StreamLength, &Layout, &LErr);
   if (Ret != VCODEC_LAYOUT_OK)
      return reject(Err, VCODEC_H264_REJ_LAYOUT, LErr.Field, LErr.Value);

   Ret = first_slice_idr(In, &Idr, Err);
   if (Ret != VCODEC_H264_OK)
      return Ret;
   Ret = check_extra_slices(In, Err);
   if (Ret != VCODEC_H264_OK)
      return Ret;

   Ret = vcodec_h264_scaling_write(In->Qm,
                                   In->PrivCpu + Layout.Priv.ScalingOffset,
                                   Layout.Priv.ScalingSize, &ScalingEnable, Err);
   if (Ret != VCODEC_H264_OK)
      return Ret;
   Ret = vcodec_h264_spspps_write(In->Pic,
                                  In->PrivCpu + Layout.Priv.SpsPpsOffset,
                                  Layout.Priv.SpsPpsSize,
                                  In->PrivGpu + Layout.Priv.ScalingOffset,
                                  ScalingEnable, Err);
   if (Ret != VCODEC_H264_OK)
      return Ret;
   Ret = vcodec_h264_rps_write(In->Pic,
                               In->PrivCpu + Layout.Priv.RpsOffset,
                               Layout.Priv.RpsSize, Err);
   if (Ret != VCODEC_H264_OK)
      return Ret;

   pick_error_ref(In->Pic, &ErrorRef, &ErrorIntra, &ErrorPicked);

   /*
    * 错误参考的地址与类别：没有选中时，调用方给了亮度地址非 0 的灰色表面就当
    * 错误参考（error_intra_mode 清 0，错误参考不是当前帧）；没有给时是当前帧。
    * 选中有效参考时不看灰色表面。
    */
   if (!ErrorPicked && In->GrayErrorSurface != NULL &&
       In->GrayErrorSurface->LumaGpu != 0u) {
      ErrorLuma = In->GrayErrorSurface->LumaGpu;
      ErrorIntra = 0u;
      if (Out != NULL)
         Out->ErrorGray = 1u;
   } else {
      ErrorLuma = In->Surfaces[ErrorRef].LumaGpu;
      if (!ErrorPicked && Out != NULL)
         Out->ErrorIsCurrent = 1u;
   }

   vcodec_wtab_init(Priv, RKG_VID_SUB_FMT_H264);

   memset(&WErr, 0, sizeof(WErr));
   Ret = write_common(Priv, In, &Layout, &Surface, Idr, ErrorIntra, &WErr);
   if (Ret == VCODEC_WTAB_OK)
      Ret = write_param(Priv, In, &WErr);
   if (Ret == VCODEC_WTAB_OK)
      Ret = write_addr(Priv, In, &Layout, ErrorLuma, &WErr);
   if (Ret == VCODEC_WTAB_OK)
      Ret = write_poc_high(Priv, In, &WErr);
   if (Ret == VCODEC_WTAB_OK)
      Ret = vdpu381_write_stat(Priv, &WErr);
   if (Ret == VCODEC_WTAB_OK)
      Ret = vcodec_wtab_finish(Priv, In->ResvStart, In->ResvSize, &WErr);
   if (Ret != VCODEC_WTAB_OK)
      return vcodec_h264_reject_wtab(Err, &WErr);

   return VCODEC_H264_OK;
}
