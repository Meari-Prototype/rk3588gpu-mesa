/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-H264

/*
 * H.264 的片头核对。
 *
 * RK3588 的 VDPU381 上 CABAC 的出错检测使能（reg024、reg025）写 0：MPP 只在这一颗
 * SoC 上关闭它（hal_h264d_vdpu34x.c 的 init_common_regs），主线 rkvdec 同样不写。
 * 片头越界、片头无法解析、整片缺失一类的错误因此只能由驱动在提交之前从片表与片头
 * 判出。本模块只报告，不改变这一帧怎样提交。
 *
 * 每片核对：位置与字节数在码流之内、起始码、NAL 头、片头开头的 first_mb_in_slice、
 * slice_type 与 pic_parameter_set_id 三个 ue(v)（H.264 7.3.3、7.4.3，防竞争字节先
 * 去掉）。片之间核对 first_mb_in_slice：第一片从 0 起，其后逐片递增。本库只收不带
 * ASO 的格式（DXVA_ModeH264_VLD_NoFGT；带 FMO/ASO 的是另一个 GUID
 * DXVA_ModeH264_VLD_WithFMOASO_NoFGT），规范对不允许 ASO 的图像规定后一片的
 * first_mb_in_slice 不小于前一片；主编码图像要覆盖全部宏块，因此第一片从 0 起，
 * 没有冗余片时后一片严格大于前一片 [推断]。带冗余片（redundant_pic_cnt_present_flag
 * 为 1）时冗余片的 first_mb_in_slice 可以从头再来，不核对次序。
 *
 * 判不出来的：片数据中间的损坏与截断（要做完整的熵解码才能发现）、缺失中间或末尾
 * 的整片（片头不给出片的宏块数）。
 */

#include <string.h>

#include "vcodec_h264.h"
#include "vcodec_rbsp.h"

static void
slice_error (VCODEC_H264_SLICE_CHECK *Out, uint32_t Bit, uint32_t Index,
             const char *Field, uint32_t Value)
{
   if (Out->Errors == 0u) {
      Out->Index = Index;
      Out->Field = Field;
      Out->Value = Value;
   }
   Out->Errors |= Bit;
   Out->BadSlices++;
}

/* [Pos, End) 里下一个三字节起始码之后的位置；没有时返回 End。 */
static uint32_t
next_nal (const uint8_t *Stream, uint32_t Pos, uint32_t End)
{
   for (; Pos + 3u < End; Pos++) {
      if (Stream[Pos] == 0u && Stream[Pos + 1u] == 0u && Stream[Pos + 2u] == 1u)
         return Pos + 3u;
   }
   return End;
}

/* 图像的宏块数：场图是帧的一半。 */
static uint32_t
pic_size_in_mbs (const DXVA_PicParams_H264 *Pic)
{
   uint32_t Mbs = ((uint32_t)Pic->wFrameWidthInMbsMinus1 + 1u) *
                  ((uint32_t)Pic->wFrameHeightInMbsMinus1 + 1u);

   return Pic->field_pic_flag != 0u ? Mbs / 2u : Mbs;
}

uint32_t
vcodec_h264_check_slices (const DXVA_PicParams_H264 *Pic,
                          const DXVA_Slice_H264_Short *Slices,
                          uint32_t SliceCount, const uint8_t *Stream,
                          uint32_t StreamLength, VCODEC_H264_SLICE_CHECK *Out)
{
   VCODEC_H264_SLICE_CHECK Local;
   uint32_t                Mbs, MbUnit, i;
   uint32_t                Prev = 0u;
   uint32_t                HavePrev = 0u;

   if (Out == NULL)
      Out = &Local;
   memset(Out, 0, sizeof(*Out));
   if (Pic == NULL || Slices == NULL || Stream == NULL)
      return 0u;

   Mbs = pic_size_in_mbs(Pic);
   /* MBAFF 的 first_mb_in_slice 按宏块对计；场图里没有 MBAFF。 */
   MbUnit = (Pic->MbaffFrameFlag != 0u && Pic->field_pic_flag == 0u) ? 2u : 1u;

   for (i = 0u; i < SliceCount; i++) {
      uint32_t    Loc = Slices[i].BSNALunitDataLocation;
      uint64_t    End64 = (uint64_t)Loc + Slices[i].SliceBytesInBuffer;
      uint32_t    End, Pos, Head, Type, FirstMb, SliceType, PpsId;
      VCODEC_RBSP R;

      if (Loc >= StreamLength) {
         slice_error(Out, VCODEC_H264_SLICE_ERR_RANGE, i,
                     "BSNALunitDataLocation", Loc);
         continue;
      }
      if (End64 > StreamLength) {
         /* 片表说这一片还有数据而码流里没有：记一次，片头仍然核对。 */
         slice_error(Out, VCODEC_H264_SLICE_ERR_CUT, i, "SliceBytesInBuffer",
                     Slices[i].SliceBytesInBuffer);
         End = StreamLength;
      } else {
         End = (uint32_t)End64;
      }

      Pos = Loc;
      while (Pos < End && Stream[Pos] == 0u)
         Pos++;
      if (Pos - Loc < 2u || Pos + 1u >= End || Stream[Pos] != 1u) {
         slice_error(Out, VCODEC_H264_SLICE_ERR_START, i, "start_code", Loc);
         continue;
      }
      Pos++;

      /* 有的应用把片之前的参数集、AUD 与 SEI 计进这一片的范围：解码单元自己按起始码
       * 找片，仍然解得出；跳到范围内第一个片的 NAL 再核对。 */
      Head = Stream[Pos];
      Type = Head & 0x1Fu;
      if (Type >= 6u && Type <= 9u) {
         while (Pos < End && Type != 1u && Type != 5u) {
            Pos = next_nal(Stream, Pos, End);
            Head = Pos < End ? Stream[Pos] : 0u;
            Type = Head & 0x1Fu;
         }
      }
      if ((Head & 0x80u) != 0u || (Type != 1u && Type != 5u)) {
         slice_error(Out, VCODEC_H264_SLICE_ERR_NAL, i, "nal_header", Head);
         continue;
      }

      vcodec_rbsp_init(&R, Stream + Pos + 1u, End - (Pos + 1u));
      if (!vcodec_rbsp_ue(&R, &FirstMb) || !vcodec_rbsp_ue(&R, &SliceType) ||
          !vcodec_rbsp_ue(&R, &PpsId) || R.Error != 0u) {
         slice_error(Out, VCODEC_H264_SLICE_ERR_HEADER, i, "slice_header",
                     R.Bits);
         continue;
      }
      if ((uint64_t)FirstMb * MbUnit >= Mbs) {
         slice_error(Out, VCODEC_H264_SLICE_ERR_FIRST_MB, i,
                     "first_mb_in_slice", FirstMb);
         continue;
      }
      /* SP、SI 片只属于 Extended 档；IDR 图像只能是 I 片。 */
      if (SliceType > 9u || SliceType % 5u >= 3u ||
          (Type == 5u && SliceType % 5u != 2u)) {
         slice_error(Out, VCODEC_H264_SLICE_ERR_TYPE, i, "slice_type",
                     SliceType);
         continue;
      }
      if (PpsId > 255u) {
         slice_error(Out, VCODEC_H264_SLICE_ERR_HEADER, i,
                     "pic_parameter_set_id", PpsId);
         continue;
      }

      if (i == 0u && FirstMb != 0u) {
         Out->MissingMbs = FirstMb * MbUnit;
         slice_error(Out, VCODEC_H264_SLICE_ERR_MISSING, i,
                     "first_mb_in_slice", FirstMb);
      } else if (HavePrev != 0u && FirstMb <= Prev &&
                 Pic->redundant_pic_cnt_present_flag == 0u) {
         slice_error(Out, VCODEC_H264_SLICE_ERR_ORDER, i, "first_mb_in_slice",
                     FirstMb);
      }
      Prev = FirstMb;
      HavePrev = 1u;
   }
   return Out->Errors;
}
