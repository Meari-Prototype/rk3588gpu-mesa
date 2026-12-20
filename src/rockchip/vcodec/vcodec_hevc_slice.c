/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-HEVC

/*
 * HEVC 的片头解析。
 *
 * 每帧只解析第一个片段的片头：从起始码与 NAL 头之后的第一个字节起，读
 * first_slice_segment_in_pic_flag、slice_pic_parameter_set_id、slice_type、
 * POC 与短期参考集，直到长期参考的末项（delta_poc_msb_cycle_lt）为止；依赖
 * 片段与其余片段只核对 NAL 类型。语法次序按 H.265 7.3.6.1 与 7.3.7。
 *
 * 位读出与防竞争字节的去除在 vcodec_rbsp.h。
 *
 * 短期参考集的位数按 DXVA 的 wNumBitsForShortTermRPSInSlice 核对：这个数从
 * short_term_ref_pic_set_sps_flag 之后起算，到集合体（显式时）或集合下标
 * （用 SPS 时）结束为止。用 SPS 下标时主机也可以填 0（MPP 的填法），同样接受。
 * 显式且做帧间预测时，循环项数是 DXVA 的
 * ucNumDeltaPocsOfRefRpsIdx（NumDeltaPocs[RefRpsIdx]），读
 * ucNumDeltaPocsOfRefRpsIdx + 1 组 used_by_curr_pic_flag 与 use_delta_flag。
 *
 * 解析器只填到长期参考一节，不读其后的 slice_temporal_mvp_enabled_flag、
 * 参考表修改与 CABAC 数据；也不分配内存、不写日志。
 */

#include <string.h>

#include <windows.h>
#include <dxva.h>

#include "vcodec_hevc.h"
#include "vcodec_rbsp.h"

/* IDR 的两个 NAL 类型没有 POC 与参考集两节。 */
#define VCODEC_HEVC_NAL_IDR_W_RADL 19u
#define VCODEC_HEVC_NAL_IDR_N_LP   20u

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

/* 不小于 Value 的 2 的幂的指数；Value 不大于 1 时为 0。 */
static uint32_t
ceil_log2 (uint32_t Value)
{
   uint32_t Bits = 0u;
   uint32_t Top = 1u;

   while (Top < Value) {
      Top <<= 1;
      Bits++;
   }
   return Bits;
}

/*
 * 起始码与 NAL 头。成功时 Type 是 nal_unit_type，Payload 是 RBSP 起点相对
 * 片段首字节的偏移；失败返回 0。起始码接受 00 00 01 与 00 00 00 01。
 */
static uint32_t
slice_start (const uint8_t *Data, uint32_t Length, uint32_t *Type,
             uint32_t *Payload)
{
   uint32_t Zeroes = 0u;

   while (Zeroes < Length && Data[Zeroes] == 0x00u)
      Zeroes++;
   if (Zeroes < 2u || Zeroes > 3u || Zeroes >= Length ||
       Data[Zeroes] != 0x01u)
      return 0u;
   if (Zeroes + 3u > Length)
      return 0u;
   *Type = ((uint32_t)Data[Zeroes + 1u] >> 1) & 0x3Fu;
   *Payload = Zeroes + 3u;
   return 1u;
}

/*
 * 显式给出的短期集合（stRpsIdx = num_short_term_ref_pic_sets）。预测与非预测
 * 两支按 H.265 7.3.7 读；delta POC 的减一值限制在 32,767，避免累积时溢出。
 */
static uint32_t
parse_short_term_rps (VCODEC_RBSP *R, const DXVA_PicParams_HEVC *Pic,
                      VCODEC_HEVC_SLICE_SHORT_TERM_RPS *St,
                      VCODEC_HEVC_ERROR *Err)
{
   uint32_t NumSets = Pic->num_short_term_ref_pic_sets;
   uint32_t Value;
   uint32_t Count;
   uint32_t i;

   if (NumSets != 0u) {
      St->InterRefPicSetPredictionFlag = vcodec_rbsp_bit(R);
      if (R->Error != 0u)
         return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "rbsp", 0u);
   }

   if (St->InterRefPicSetPredictionFlag != 0u) {
      if (!vcodec_rbsp_ue(R, &Value))
         return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "rbsp", 0u);
      St->DeltaIdxMinus1 = Value;
      if (St->DeltaIdxMinus1 >= NumSets)
         return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "delta_idx_minus1",
                       Value);

      St->DeltaRps = vcodec_rbsp_bit(R) ? -1 : 1;
      if (!vcodec_rbsp_ue(R, &Value))
         return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "rbsp", 0u);
      if (Value > 32767u)
         return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX,
                       "abs_delta_rps_minus1", Value);
      St->DeltaRps *= (int32_t)(Value + 1u);

      Count = Pic->ucNumDeltaPocsOfRefRpsIdx;
      if (Count > VCODEC_HEVC_ST_RPS_MAX_PICS)
         return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX,
                       "ucNumDeltaPocsOfRefRpsIdx", Count);
      St->NumDeltaPocsOfRefRpsIdx = Count;
      for (i = 0u; i <= Count; i++) {
         St->UsedByCurrPicFlag[i] = vcodec_rbsp_bit(R);
         if (St->UsedByCurrPicFlag[i] == 0u)
            St->UseDeltaFlag[i] = vcodec_rbsp_bit(R);
      }
   } else {
      if (!vcodec_rbsp_ue(R, &Value))
         return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "rbsp", 0u);
      St->NumNegativePics = Value;
      if (!vcodec_rbsp_ue(R, &Value))
         return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "rbsp", 0u);
      St->NumPositivePics = Value;

      if (St->NumNegativePics > VCODEC_HEVC_ST_RPS_MAX_PICS)
         return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "num_negative_pics",
                       St->NumNegativePics);
      if (St->NumPositivePics > VCODEC_HEVC_ST_RPS_MAX_PICS)
         return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "num_positive_pics",
                       St->NumPositivePics);
      if (St->NumNegativePics + St->NumPositivePics >
          VCODEC_HEVC_ST_RPS_MAX_PICS)
         return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX,
                       "num_negative_pics + num_positive_pics",
                       St->NumNegativePics + St->NumPositivePics);

      for (i = 0u; i < St->NumNegativePics; i++) {
         if (!vcodec_rbsp_ue(R, &Value))
            return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "rbsp", 0u);
         if (Value > 32767u)
            return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX,
                          "delta_poc_s0_minus1", Value);
         St->DeltaPocS0Minus1[i] = Value;
         St->UsedByCurrPicS0Flag[i] = vcodec_rbsp_bit(R);
      }
      for (i = 0u; i < St->NumPositivePics; i++) {
         if (!vcodec_rbsp_ue(R, &Value))
            return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "rbsp", 0u);
         if (Value > 32767u)
            return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX,
                          "delta_poc_s1_minus1", Value);
         St->DeltaPocS1Minus1[i] = Value;
         St->UsedByCurrPicS1Flag[i] = vcodec_rbsp_bit(R);
      }
   }

   if (R->Error != 0u)
      return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "rbsp", 0u);
   return VCODEC_HEVC_OK;
}

/*
 * 片头的长期参考一节。PocBits 是 slice_pic_order_cnt_lsb 的位数，poc_lsb_lt
 * 用同样的位数。前 NumLongTermSps 项经 lt_idx_sps 引用 SPS 的列表，其余各项
 * 带 poc_lsb_lt 与 used_by_curr_pic_lt_flag。
 */
static uint32_t
parse_long_term_rps (VCODEC_RBSP *R, const DXVA_PicParams_HEVC *Pic,
                     uint32_t PocBits, VCODEC_HEVC_SLICE_LONG_TERM_RPS *Lt,
                     VCODEC_HEVC_ERROR *Err)
{
   uint32_t NumSps = Pic->num_long_term_ref_pics_sps;
   uint32_t Value;
   uint32_t LtIdxBits = ceil_log2(NumSps);
   uint32_t i;

   if (NumSps > 0u) {
      if (!vcodec_rbsp_ue(R, &Value))
         return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "rbsp", 0u);
      Lt->NumLongTermSps = Value;
   }
   if (!vcodec_rbsp_ue(R, &Value))
      return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "rbsp", 0u);
   Lt->NumLongTermPics = Value;

   if (Lt->NumLongTermSps > NumSps)
      return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "num_long_term_sps",
                    Lt->NumLongTermSps);
   if (Lt->NumLongTermPics > VCODEC_HEVC_LT_RPS_MAX_PICS)
      return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "num_long_term_pics",
                    Lt->NumLongTermPics);
   Lt->Count = Lt->NumLongTermSps + Lt->NumLongTermPics;
   if (Lt->Count > VCODEC_HEVC_LT_RPS_MAX_PICS)
      return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "num_long_term_pics",
                    Lt->NumLongTermPics);

   for (i = 0u; i < Lt->Count; i++) {
      if (i < Lt->NumLongTermSps) {
         Lt->LtIdxSps[i] = (NumSps > 1u) ? vcodec_rbsp_bits(R, LtIdxBits) : 0u;
         if (Lt->LtIdxSps[i] >= NumSps)
            return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "lt_idx_sps",
                          Lt->LtIdxSps[i]);
      } else {
         Lt->PocLsbLt[i] = vcodec_rbsp_bits(R, PocBits);
         Lt->UsedByCurrPicLtFlag[i] = vcodec_rbsp_bit(R);
      }
      Lt->DeltaPocMsbPresentFlag[i] = vcodec_rbsp_bit(R);
      if (Lt->DeltaPocMsbPresentFlag[i] != 0u) {
         if (!vcodec_rbsp_ue(R, &Value))
            return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "rbsp", 0u);
         Lt->DeltaPocMsbCycleLt[i] = Value;
      }
      if (R->Error != 0u)
         return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "rbsp", 0u);
   }

   return VCODEC_HEVC_OK;
}

uint32_t
vcodec_hevc_slice_parse (const DXVA_PicParams_HEVC *Pic,
                         const DXVA_Slice_HEVC_Short *Slices,
                         uint32_t SliceCount,
                         const uint8_t *Stream, uint32_t StreamSize,
                         VCODEC_HEVC_SLICE *Out, VCODEC_HEVC_ERROR *Err)
{
   VCODEC_RBSP R;
   uint32_t  i;
   uint32_t  j;
   uint32_t  Payload = 0u;
   uint32_t  Type = 0u;
   uint32_t  Location;
   uint32_t  Length;
   uint32_t  Value;
   uint32_t  PocBits;
   uint32_t  BitStart;
   uint32_t  NumSets;

   if (Pic == NULL)
      return reject(Err, VCODEC_HEVC_REJ_SLICE_NULL, "pic", 0u);
   if (Slices == NULL)
      return reject(Err, VCODEC_HEVC_REJ_SLICE_NULL, "slices", 0u);
   if (Stream == NULL)
      return reject(Err, VCODEC_HEVC_REJ_SLICE_NULL, "stream", 0u);
   if (Out == NULL)
      return reject(Err, VCODEC_HEVC_REJ_SLICE_NULL, "out", 0u);
   if (SliceCount == 0u)
      return reject(Err, VCODEC_HEVC_REJ_SLICE_COUNT, "slice_count", 0u);

   if (Pic->log2_max_pic_order_cnt_lsb_minus4 > 12u)
      return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX,
                    "log2_max_pic_order_cnt_lsb_minus4",
                    Pic->log2_max_pic_order_cnt_lsb_minus4);

   memset(Out, 0, sizeof(*Out));
   Out->SliceCount = SliceCount;

   /*
    * 先核对每个片段的范围与 NAL 类型。第一个片段解析片头；其余片段（含依赖
    * 片段）只看 NAL 类型。
    */
   for (i = 0u; i < SliceCount; i++) {
      Location = Slices[i].BSNALunitDataLocation;
      Length = Slices[i].SliceBytesInBuffer;

      if (Location > StreamSize)
         return reject(Err, VCODEC_HEVC_REJ_SLICE_COUNT,
                       "BSNALunitDataLocation", Location);
      if (Length > StreamSize - Location)
         return reject(Err, VCODEC_HEVC_REJ_SLICE_COUNT,
                       "SliceBytesInBuffer", Length);

      if (!slice_start(Stream + Location, Length, &Type, &Payload))
         return reject(Err, VCODEC_HEVC_REJ_SLICE_START, "start_code", 0u);
      if (Type > 9u && !(Type >= 16u && Type <= 21u))
         return reject(Err, VCODEC_HEVC_REJ_SLICE_NAL, "nal_unit_type", Type);

      if (i == 0u) {
         Out->NalUnitType = Type;

         vcodec_rbsp_init(&R, Stream + Location + Payload,
                          Length - Payload);

         Out->FirstSliceSegmentInPicFlag = vcodec_rbsp_bit(&R);
         if (R.Error != 0u)
            return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "rbsp", 0u);
         if (Out->FirstSliceSegmentInPicFlag != 1u)
            return reject(Err, VCODEC_HEVC_REJ_SLICE_FIRST,
                          "first_slice_segment_in_pic_flag",
                          Out->FirstSliceSegmentInPicFlag);

         /* IRAP 的 no_output_of_prior_pics_flag，不用于参考集，只读掉。 */
         if (Type >= 16u && Type <= 23u) {
            vcodec_rbsp_bit(&R);
            if (R.Error != 0u)
               return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "rbsp", 0u);
         }

         if (!vcodec_rbsp_ue(&R, &Value))
            return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "rbsp", 0u);
         Out->PpsId = Value;
         if (Out->PpsId > 63u)
            return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX,
                          "slice_pic_parameter_set_id", Out->PpsId);

         for (j = 0u; j < (uint32_t)Pic->num_extra_slice_header_bits; j++) {
            vcodec_rbsp_bit(&R);
            if (R.Error != 0u)
               return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "rbsp", 0u);
         }

         if (!vcodec_rbsp_ue(&R, &Value))
            return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "rbsp", 0u);
         Out->SliceType = Value;
         if (Out->SliceType > 2u)
            return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "slice_type",
                          Out->SliceType);

         if (Pic->output_flag_present_flag != 0u) {
            Out->PicOutputFlag = vcodec_rbsp_bit(&R);
            if (R.Error != 0u)
               return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "rbsp", 0u);
         }
         if (Pic->separate_colour_plane_flag != 0u) {
            Out->ColourPlaneId = vcodec_rbsp_bits(&R, 2u);
            if (R.Error != 0u)
               return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "rbsp", 0u);
         }

         PocBits = (uint32_t)Pic->log2_max_pic_order_cnt_lsb_minus4 + 4u;
         Out->ShortTermRpsBitsDxva = Pic->wNumBitsForShortTermRPSInSlice;

         if (Type != VCODEC_HEVC_NAL_IDR_W_RADL &&
             Type != VCODEC_HEVC_NAL_IDR_N_LP) {
            Out->PicOrderCntLsb = vcodec_rbsp_bits(&R, PocBits);
            if (R.Error != 0u)
               return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "rbsp", 0u);

            Out->ShortTermRefPicSetSpsFlag = vcodec_rbsp_bit(&R);
            if (R.Error != 0u)
               return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "rbsp", 0u);

            BitStart = R.Bits;

            if (Out->ShortTermRefPicSetSpsFlag != 0u) {
               NumSets = Pic->num_short_term_ref_pic_sets;
               if (NumSets == 0u)
                  return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX,
                                "num_short_term_ref_pic_sets", 0u);
               if (NumSets > 1u) {
                  Out->ShortTermRefPicSetIdx =
                     vcodec_rbsp_bits(&R, ceil_log2(NumSets));
                  if (R.Error != 0u)
                     return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "rbsp",
                                   0u);
                  if (Out->ShortTermRefPicSetIdx >= NumSets)
                     return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX,
                                   "short_term_ref_pic_set_idx",
                                   Out->ShortTermRefPicSetIdx);
               }
            } else {
               Out->StRps.Present = 1u;
               Value = parse_short_term_rps(&R, Pic, &Out->StRps, Err);
               if (Value != VCODEC_HEVC_OK)
                  return Value;
            }

            /*
             * 这个字段只用于核对：硬件自己解析片头。显式集合时它是集合体的
             * 位数，须与本解析器读掉的相等，不等说明两边的解析不一致。SPS
             * 下标时主机有两种填法：MPP 的解析器只在 sps_flag 为 0 时填写
             * （SPS 下标时为 0），也有主机填下标的位数；两种都接受。
             * [参考: ext-src/rockchip-mpp/mpp/codec/dec/h265/h265d_syntax.c:99-102]
             * [参考: ext-src/rockchip-mpp/mpp/hal/rkdec/h265d/hal_h265d_com.c:484-497]
             */
            Out->ShortTermRpsBits = R.Bits - BitStart;
            if (Out->ShortTermRpsBits !=
                   (uint32_t)Pic->wNumBitsForShortTermRPSInSlice &&
                !(Out->ShortTermRefPicSetSpsFlag != 0u &&
                  Pic->wNumBitsForShortTermRPSInSlice == 0u))
               return reject(Err, VCODEC_HEVC_REJ_SLICE_BITS,
                             "wNumBitsForShortTermRPSInSlice",
                             Pic->wNumBitsForShortTermRPSInSlice);

            if (Pic->long_term_ref_pics_present_flag != 0u) {
               Value = parse_long_term_rps(&R, Pic, PocBits, &Out->LtRps, Err);
               if (Value != VCODEC_HEVC_OK)
                  return Value;
            }
         }
      }
   }

   if (Err != NULL) {
      Err->Code  = VCODEC_HEVC_OK;
      Err->Field = NULL;
      Err->Value = 0;
   }
   return VCODEC_HEVC_OK;
}
