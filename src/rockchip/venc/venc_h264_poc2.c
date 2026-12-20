/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-H264

/*
 * H.264 片头的改写：把硬件按 POC 类型 0 写出的片 NAL 改成 POC 类型 2 的片 NAL。
 *
 * 硬件只按 POC 类型 0 写片头（0x3B4 没有 POC 类型字段），片头里有 pic_order_cnt_lsb。
 * 宿主写 SPS 时若给 pic_order_cnt_type 2，这个字段不该出现，解码端按宿主的 SPS 解析
 * 片头会错位。本层因此读回硬件写出的片头、原样写出一份不含 pic_order_cnt_lsb 的片头，
 * 再把片数据按去掉的位数移动到新的位置。
 *
 * 读与写都在去转义之后的 RBSP 上做（7.4.1）：读的时候跳过防竞争字节 0x03，写的时候
 * 用 venc_bits.h 的写入器整段重新转义，所以片头与片数据的接缝处出现或消失 00 00 0x
 * 时也正确。改写后的 NAL 可能比原来长，因此不在原地改写。
 *
 * 写法照 MPP 的 h264e_slice_read、h264e_slice_write 与 h264e_slice_move
 * （hal_h264e_stream_amend.c 的 h264e_vepu_stream_amend_proc 调用这三者）：CABAC 时
 * 片数据本来从字节边界起，整字节复制；CAVLC 时片数据紧接片头的末位，整体移动之后
 * 补零到字节边界。本层不做厂商驱动的长期参考与多参考的前缀 NAL、也不做 frame_num 的位宽
 * 换算：本库不编这两项，frame_num 的位宽由 0x3B4 与宿主的 SPS 一起给。
 *
 * 库不分配、不写日志、没有全局可写状态。
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "venc_bits.h"
#include "venc_h264.h"

/* 四字节起始码、NAL 头各占的长度，与 venc_bits.h 的写法一致。 */
#define POC2_START_CODE_LEN  VENC_BITS_START_CODE_LEN
#define POC2_NAL_HEADER_LEN  1u

/* nal_unit_type 的两种片：非 IDR 的片（1）与 IDR 的片（5）。 */
#define POC2_NAL_TYPE_P      VENC_H264_NAL_TYPE_P
#define POC2_NAL_TYPE_IDR    VENC_H264_NAL_TYPE_IDR

/* 片类型的取值（Table 7-6）：P 片 0、I 片 2；硬件只写这两个。 */
#define POC2_SLICE_TYPE_P    0u
#define POC2_SLICE_TYPE_I    2u

/* 熵编码按 CABAC 时 cabac_init_idc 的上限（7.4.3 的表：0～2）。 */
#define POC2_CABAC_INIT_MAX  2u

/* disable_deblocking_filter_idc 的上限（7.4.3 的表：0～2）。 */
#define POC2_DEBLOCK_IDC_MAX 2u

/* 一个 ue(v)、se(v) 的码号最长 32 位：前导零到 31 个。 */
#define POC2_CODE_NUM_MAX_ZEROS 31u

/* 通用语法解析的参考列表修改与 MMCO 槽数上限（远大于 VEPU580 的 1 与 3，保证
 * 硬件写出超限条数时也能完整解析并在比对或字段判定阶段报出实际条数）。 */
#define POC2_MAX_L0_MODS 16u
#define POC2_MAX_MMCO    16u

/*
 * 读片头的读取器：数据是按 Annex B 转义之后的字节，读的时候跳过防竞争字节。
 *
 * Data、Len 由调用方给；Pos 是下一个未取的字节；Acc 与 AccBits 是当前字节里还没用掉
 * 的位，低位对齐；ZeroRun 是最近取出的连续零字节数，用来认出插入的 0x03；BitPos 是
 * 已读出的 RBSP 位数（不含跳过的 0x03）；Failed 非 0 表示读到了末尾，此后不再读。
 */
typedef struct VENC_POC2_READER {
   const uint8_t *Data;
   uint32_t       Len;
   uint32_t       Pos;
   uint32_t       Acc;
   uint32_t       AccBits;
   uint32_t       ZeroRun;
   uint32_t       BitPos;
   uint32_t       Failed;
} VENC_POC2_READER;

/* 读回的一份片头。se(v) 存码号，写回时按码号写，不经过符号。 */
typedef struct VENC_POC2_HEADER {
   uint32_t         FirstMb;
   uint32_t         SliceType;
   uint32_t         PpsId;
   uint32_t         FrameNum;
   uint32_t         IdrPicId;
   uint32_t         L0ModFlag;
   uint32_t         L0ModCount;
   VENC_H264_L0_MOD L0Mod[POC2_MAX_L0_MODS];
   uint32_t         NoOutputOfPriorPics;
   uint32_t         LongTermReference;
   uint32_t         Adaptive;
   uint32_t         MmcoCount;
   VENC_H264_MMCO   Mmco[POC2_MAX_MMCO];
   uint32_t         CabacInitIdc;
   uint32_t         QpDelta;
   uint32_t         DeblockIdc;
   uint32_t         AlphaOffset;
   uint32_t         BetaOffset;
} VENC_POC2_HEADER;

static const char *const poc2_reason[VENC_H264_POC2_REJ_TOTAL -
                                     VENC_H264_POC2_REJ_INPUT] = {
   "INPUT",
   "POC_TYPE",
   "START_CODE",
   "NAL",
   "TRUNCATED",
   "FIELD",
   "BUFFER",
   "REFMARK",
};

const char *
venc_h264_poc2_reason_name (uint32_t Code)
{
   if (Code >= VENC_H264_POC2_REJ_INPUT && Code < VENC_H264_POC2_REJ_TOTAL)
      return poc2_reason[Code - VENC_H264_POC2_REJ_INPUT];
   return "?";
}

static uint32_t
reject_expected (VENC_H264_POC2_ERROR *Err, uint32_t Code, const char *Field,
                 uint32_t Expected, uint32_t Value)
{
   if (Err != NULL) {
      Err->Code = Code;
      Err->Field = Field;
      Err->Value = Value;
      Err->Expected = Expected;
   }
   return Code;
}

static uint32_t
reject (VENC_H264_POC2_ERROR *Err, uint32_t Code, const char *Field,
        uint32_t Value)
{
   return reject_expected(Err, Code, Field, 0u, Value);
}

/* 从头开始读：Pos 指向 NAL 头之后的第一个字节（片头的起点）。 */
static void
reader_init (VENC_POC2_READER *R, const uint8_t *Data, uint32_t Len,
             uint32_t Pos)
{
   R->Data = Data;
   R->Len = Len;
   R->Pos = Pos;
   R->Acc = 0u;
   R->AccBits = 0u;
   R->ZeroRun = 0u;
   R->BitPos = 0u;
   R->Failed = 0u;
}

/*
 * 取一个 RBSP 字节：跳过紧跟在两个零字节之后的 0x03（插入的防竞争字节）。读到末尾
 * 时返回 0，不改 Failed：由调用方按正在读的字段报 TRUNCATED。
 */
static int
reader_byte (VENC_POC2_READER *R, uint32_t *Byte)
{
   while (R->Pos < R->Len) {
      uint32_t Value = R->Data[R->Pos++];

      if (R->ZeroRun >= 2u && Value == 0x03u) {
         R->ZeroRun = 0u;
         continue;
      }
      R->ZeroRun = (Value == 0u) ? R->ZeroRun + 1u : 0u;
      *Byte = Value;
      return 1;
   }
   return 0;
}

/* 读 Count 位定长值，高位在前。读到末尾时置 Failed 并返回 0。 */
static int
reader_bits (VENC_POC2_READER *R, uint32_t Count, uint32_t *Value)
{
   uint32_t Out = 0u;
   uint32_t I;

   for (I = 0u; I < Count; I++) {
      if (R->AccBits == 0u) {
         uint32_t Byte;

         if (!reader_byte(R, &Byte)) {
            R->Failed = 1u;
            return 0;
         }
         R->Acc = Byte;
         R->AccBits = VENC_BITS_BYTE_BITS;
      }
      Out = (Out << 1) | ((R->Acc >> (R->AccBits - 1u)) & 1u);
      R->AccBits--;
      R->BitPos++;
   }
   *Value = Out;
   return 1;
}

/*
 * 读 ue(v) 或 se(v) 的码号。前导零到 31 个；再多的码号写不回去，按读不完处理。
 * se(v) 的码号与取值的换算由调用方按需做，本层只要求"能原样写回"。
 */
static int
reader_code_num (VENC_POC2_READER *R, uint32_t *CodeNum)
{
   uint32_t Zeros = 0u;
   uint32_t Bit;
   uint32_t Rest;

   for (;;) {
      if (!reader_bits(R, 1u, &Bit))
         return 0;
      if (Bit != 0u)
         break;
      Zeros++;
      if (Zeros > POC2_CODE_NUM_MAX_ZEROS) {
         R->Failed = 1u;
         return 0;
      }
   }

   if (Zeros == 0u) {
      *CodeNum = 0u;
      return 1;
   }
   if (!reader_bits(R, Zeros, &Rest))
      return 0;
   *CodeNum = ((1u << Zeros) - 1u) + Rest;
   return 1;
}

/* 丢掉当前字节里剩下的位，对齐到字节边界（CABAC 的 cabac_alignment_one_bit）。 */
static void
reader_align (VENC_POC2_READER *R)
{
   R->BitPos += R->AccBits;
   R->AccBits = 0u;
   R->Acc = 0u;
}

/*
 * 把一个码号写成 ue(v) 或 se(v)：码号加一的位数减一为前导零，再接码号加一。
 * 与 venc_bits.h 的 put_ue、put_se 同一种码，但不设 0xFFFFFFFD 的上限：本层写回的
 * 码号来自读到的同一个码，读侧最长的码号是 0xFFFFFFFE，加一装得进 32 位。
 */
static void
put_code_num (VENC_BITS *Bits, uint32_t CodeNum)
{
   uint32_t Value = CodeNum + 1u;
   uint32_t Len = 0u;
   uint32_t T;

   for (T = Value; T > 1u; T >>= 1)
      Len++;
   venc_bits_put_bits(Bits, 0u, Len);
   venc_bits_put_bits(Bits, Value, Len + 1u);
}

/*
 * 去转义之后的 RBSP 字节数：NAL 头之后、跳过插入的防竞争字节。
 */
static uint32_t
rbsp_bytes (const uint8_t *Src, uint32_t SrcLen)
{
   uint32_t ZeroRun = 0u;
   uint32_t Count = 0u;
   uint32_t I;

   for (I = POC2_START_CODE_LEN + POC2_NAL_HEADER_LEN; I < SrcLen; I++) {
      uint32_t Value = Src[I];

      if (ZeroRun >= 2u && Value == 0x03u) {
         ZeroRun = 0u;
         continue;
      }
      ZeroRun = (Value == 0u) ? ZeroRun + 1u : 0u;
      Count++;
   }
   return Count;
}

/*
 * 片头读到末尾：出参 Value 写已读的 RBSP 位数（reference.md 8.2：TRUNCATED 的 Value
 * 是"已读的位数"，与 venc_h264_slice_poc2 里另三处一样取 Reader.BitPos）。
 */
static uint32_t
header_truncated (const VENC_POC2_READER *R, uint32_t *Value)
{
   *Value = R->BitPos;
   return VENC_H264_POC2_REJ_TRUNCATED;
}

/*
 * 读片头（7.3.3，只含本库用到的字段），把要写回的字段填进 Hdr。
 *
 * Field、Value 是出参：被拒时给出出错的字段名与取值（片头读不完时是已读的位数）。
 * 返回 OK、REJ_FIELD 或 REJ_TRUNCATED。pic_order_cnt_lsb 读出来就丢掉：改写后的
 * 片头里没有它。
 */
static uint32_t
parse_header (const VENC_H264_PS *Ps, VENC_POC2_READER *R,
              VENC_POC2_HEADER *Hdr, uint32_t NalType, uint32_t NalRefIdc,
              const char **Field, uint32_t *Value)
{
   uint32_t PocLsb;
   uint32_t Flag;
   uint32_t FrameBits = Ps->Log2MaxFrameNumMinus4 + 4u;
   uint32_t PocBits = Ps->Log2MaxPocLsbMinus4 + 4u;
   int Idr = (NalType == POC2_NAL_TYPE_IDR);

   *Field = "first_mb_in_slice";
   if (!reader_code_num(R, &Hdr->FirstMb))
      return header_truncated(R, Value);
   if (Hdr->FirstMb != 0u) {
      *Value = Hdr->FirstMb;
      return VENC_H264_POC2_REJ_FIELD;
   }

   *Field = "slice_type";
   if (!reader_code_num(R, &Hdr->SliceType))
      return header_truncated(R, Value);
   if (Hdr->SliceType != POC2_SLICE_TYPE_P &&
       Hdr->SliceType != POC2_SLICE_TYPE_I) {
      *Value = Hdr->SliceType;
      return VENC_H264_POC2_REJ_FIELD;
   }

   *Field = "pic_parameter_set_id";
   if (!reader_code_num(R, &Hdr->PpsId))
      return header_truncated(R, Value);

   *Field = "frame_num";
   if (!reader_bits(R, FrameBits, &Hdr->FrameNum))
      return header_truncated(R, Value);

   if (Idr) {
      *Field = "idr_pic_id";
      if (!reader_code_num(R, &Hdr->IdrPicId))
         return header_truncated(R, Value);
   }

   /* 硬件按 POC 类型 0 写的这一个字段就是改写要去掉的。 */
   *Field = "pic_order_cnt_lsb";
   if (!reader_bits(R, PocBits, &PocLsb))
      return header_truncated(R, Value);

   if (Hdr->SliceType == POC2_SLICE_TYPE_P) {
      /* 硬件写 0：本库只编一个参考。 */
      *Field = "num_ref_idx_active_override_flag";
      if (!reader_bits(R, 1u, &Flag))
         return header_truncated(R, Value);
      if (Flag != 0u) {
         *Value = Flag;
         return VENC_H264_POC2_REJ_FIELD;
      }

      /* ref_pic_list_modification()（ITU-T H.264 7.3.3.1）：按通用语法读到 idc=3。 */
      *Field = "ref_pic_list_modification_flag_l0";
      if (!reader_bits(R, 1u, &Hdr->L0ModFlag))
         return header_truncated(R, Value);
      if (Hdr->L0ModFlag != 0u) {
         for (;;) {
            uint32_t Idc;
            uint32_t Num;

            *Field = "modification_of_pic_nums_idc";
            if (!reader_code_num(R, &Idc))
               return header_truncated(R, Value);
            if (Idc == 3u)
               break;
            if (Idc > 2u) {
               *Value = Idc;
               return VENC_H264_POC2_REJ_FIELD;
            }
            *Field = (Idc == 2u) ? "long_term_pic_num" :
                                   "abs_diff_pic_num_minus1";
            if (!reader_code_num(R, &Num))
               return header_truncated(R, Value);
            if (Hdr->L0ModCount >= POC2_MAX_L0_MODS) {
               *Field = "ref_pic_list_modification_l0.count";
               *Value = Hdr->L0ModCount + 1u;
               return VENC_H264_POC2_REJ_FIELD;
            }
            Hdr->L0Mod[Hdr->L0ModCount].Flag = 1u;
            Hdr->L0Mod[Hdr->L0ModCount].Idc = Idc;
            Hdr->L0Mod[Hdr->L0ModCount].Num = Num;
            Hdr->L0ModCount++;
         }
      }
   }

   if (NalRefIdc != 0u) {
      if (Idr) {
         *Field = "no_output_of_prior_pics_flag";
         if (!reader_bits(R, 1u, &Hdr->NoOutputOfPriorPics))
            return header_truncated(R, Value);
         *Field = "long_term_reference_flag";
         if (!reader_bits(R, 1u, &Hdr->LongTermReference))
            return header_truncated(R, Value);
      } else {
         /* dec_ref_pic_marking()（ITU-T H.264 7.3.3.3）：按通用语法读到 MMCO 0。 */
         *Field = "adaptive_ref_pic_marking_mode_flag";
         if (!reader_bits(R, 1u, &Hdr->Adaptive))
            return header_truncated(R, Value);
         if (Hdr->Adaptive != 0u) {
            for (;;) {
               uint32_t Op;
               uint32_t Param = 0u;
               uint32_t LtIdx = 0u;

               *Field = "memory_management_control_operation";
               if (!reader_code_num(R, &Op))
                  return header_truncated(R, Value);
               if (Op == 0u)
                  break;
               if (Op > 6u) {
                  *Value = Op;
                  return VENC_H264_POC2_REJ_FIELD;
               }
               if (Op == 1u || Op == 3u) {
                  *Field = "difference_of_pic_nums_minus1";
                  if (!reader_code_num(R, &Param))
                     return header_truncated(R, Value);
               }
               if (Op == 2u) {
                  *Field = "long_term_pic_num";
                  if (!reader_code_num(R, &Param))
                     return header_truncated(R, Value);
               }
               if (Op == 3u || Op == 6u) {
                  *Field = "long_term_frame_idx";
                  if (!reader_code_num(R, (Op == 3u) ? &LtIdx : &Param))
                     return header_truncated(R, Value);
               }
               if (Op == 4u) {
                  *Field = "max_long_term_frame_idx_plus1";
                  if (!reader_code_num(R, &Param))
                     return header_truncated(R, Value);
               }
               if (Hdr->MmcoCount >= POC2_MAX_MMCO) {
                  *Field = "mmco.count";
                  *Value = Hdr->MmcoCount + 1u;
                  return VENC_H264_POC2_REJ_FIELD;
               }
               Hdr->Mmco[Hdr->MmcoCount].Op = Op;
               Hdr->Mmco[Hdr->MmcoCount].Param = Param;
               Hdr->Mmco[Hdr->MmcoCount].LtIdx = LtIdx;
               Hdr->MmcoCount++;
            }
         }
      }
   }

   if (Ps->EntropyMode != 0u && Hdr->SliceType != POC2_SLICE_TYPE_I) {
      *Field = "cabac_init_idc";
      if (!reader_code_num(R, &Hdr->CabacInitIdc))
         return header_truncated(R, Value);
      if (Hdr->CabacInitIdc > POC2_CABAC_INIT_MAX) {
         *Value = Hdr->CabacInitIdc;
         return VENC_H264_POC2_REJ_FIELD;
      }
   }

   *Field = "slice_qp_delta";
   if (!reader_code_num(R, &Hdr->QpDelta))
      return header_truncated(R, Value);

   if (Ps->DeblockPresent != 0u) {
      *Field = "disable_deblocking_filter_idc";
      if (!reader_code_num(R, &Hdr->DeblockIdc))
         return header_truncated(R, Value);
      if (Hdr->DeblockIdc > POC2_DEBLOCK_IDC_MAX) {
         *Value = Hdr->DeblockIdc;
         return VENC_H264_POC2_REJ_FIELD;
      }
      if (Hdr->DeblockIdc != 1u) {
         *Field = "slice_alpha_c0_offset_div2";
         if (!reader_code_num(R, &Hdr->AlphaOffset))
            return header_truncated(R, Value);
         *Field = "slice_beta_offset_div2";
         if (!reader_code_num(R, &Hdr->BetaOffset))
            return header_truncated(R, Value);
      }
   }

   return VENC_H264_POC2_OK;
}

/* 写回片头：读到的字段原样写，只有 pic_order_cnt_lsb 不写。 */
static void
write_header (VENC_BITS *Bits, const VENC_H264_PS *Ps,
              const VENC_POC2_HEADER *Hdr, uint32_t NalType, uint32_t NalRefIdc)
{
   int Idr = (NalType == POC2_NAL_TYPE_IDR);

   venc_bits_start_nal(Bits);
   venc_bits_put_bits(Bits, 0u, 1u);                    /* forbidden_zero_bit */
   venc_bits_put_bits(Bits, NalRefIdc, 2u);             /* nal_ref_idc */
   venc_bits_put_bits(Bits, NalType, 5u);               /* nal_unit_type */

   put_code_num(Bits, Hdr->FirstMb);
   put_code_num(Bits, Hdr->SliceType);
   put_code_num(Bits, Hdr->PpsId);
   venc_bits_put_bits(Bits, Hdr->FrameNum, Ps->Log2MaxFrameNumMinus4 + 4u);
   if (Idr)
      put_code_num(Bits, Hdr->IdrPicId);

   /* 这里本来是 pic_order_cnt_lsb：POC 类型 2 的片头没有它。 */

   if (Hdr->SliceType == POC2_SLICE_TYPE_P) {
      uint32_t I;

      venc_bits_put_bits(Bits, 0u, 1u);                /* num_ref_idx_active_override_flag */
      venc_bits_put_bits(Bits, Hdr->L0ModFlag, 1u);    /* ref_pic_list_modification_flag_l0 */
      if (Hdr->L0ModFlag != 0u) {
         for (I = 0u; I < Hdr->L0ModCount; I++) {
            put_code_num(Bits, Hdr->L0Mod[I].Idc);
            put_code_num(Bits, Hdr->L0Mod[I].Num);
         }
         put_code_num(Bits, 3u);                       /* modification_of_pic_nums_idc = 3 (end) */
      }
   }

   if (NalRefIdc != 0u) {
      if (Idr) {
         venc_bits_put_bits(Bits, Hdr->NoOutputOfPriorPics, 1u);
         venc_bits_put_bits(Bits, Hdr->LongTermReference, 1u);
      } else {
         uint32_t I;

         venc_bits_put_bits(Bits, Hdr->Adaptive, 1u);  /* adaptive_ref_pic_marking_mode_flag */
         if (Hdr->Adaptive != 0u) {
            for (I = 0u; I < Hdr->MmcoCount; I++) {
               uint32_t Op = Hdr->Mmco[I].Op;

               put_code_num(Bits, Op);
               if (Op == 1u || Op == 2u || Op == 4u || Op == 6u) {
                  put_code_num(Bits, Hdr->Mmco[I].Param);
               } else if (Op == 3u) {
                  put_code_num(Bits, Hdr->Mmco[I].Param);
                  put_code_num(Bits, Hdr->Mmco[I].LtIdx);
               }
            }
            put_code_num(Bits, 0u);                    /* memory_management_control_operation = 0 (end) */
         }
      }
   }

   if (Ps->EntropyMode != 0u && Hdr->SliceType != POC2_SLICE_TYPE_I)
      put_code_num(Bits, Hdr->CabacInitIdc);

   put_code_num(Bits, Hdr->QpDelta);

   if (Ps->DeblockPresent != 0u) {
      put_code_num(Bits, Hdr->DeblockIdc);
      if (Hdr->DeblockIdc != 1u) {
         put_code_num(Bits, Hdr->AlphaOffset);
         put_code_num(Bits, Hdr->BetaOffset);
      }
   }
}

/*
 * 把片数据从读侧复制到写侧：从当前位到 StopBit（含 rbsp_stop_one_bit）逐位写，两侧都
 * 在字节边界上时整字节复制。读出末尾时返回 0。
 */
static int
copy_bits (VENC_BITS *Bits, VENC_POC2_READER *R, uint32_t StopBit)
{
   while (R->BitPos <= StopBit) {
      uint32_t Value;

      if (StopBit - R->BitPos >= VENC_BITS_BYTE_BITS - 1u &&
          R->AccBits == 0u && Bits->AccBits == 0u) {
         if (!reader_bits(R, VENC_BITS_BYTE_BITS, &Value))
            return 0;
         venc_bits_put_bits(Bits, Value, VENC_BITS_BYTE_BITS);
      } else {
         if (!reader_bits(R, 1u, &Value))
            return 0;
         venc_bits_put_bits(Bits, Value, 1u);
      }
   }
   return 1;
}

/*
 * 逐项比对硬件写出的参考列表修改、IDR 标记与 MMCO 是否与请求（Want）一致。
 * 不一致时返回 VENC_H264_POC2_REJ_REFMARK，并给出字段名、期望值与实际值。
 */
static uint32_t
compare_refmark (const VENC_H264_REFMARK *Want, const VENC_POC2_HEADER *Hdr,
                 uint32_t NalType, uint32_t NalRefIdc, const char **Field,
                 uint32_t *Expected, uint32_t *Actual)
{
   static const char *const mmco_op_field[VENC_H264_MAX_MMCO] = {
      "mmco[0].op", "mmco[1].op", "mmco[2].op",
   };
   static const char *const mmco_param_field[VENC_H264_MAX_MMCO] = {
      "mmco[0].param", "mmco[1].param", "mmco[2].param",
   };
   static const char *const mmco_ltidx_field[VENC_H264_MAX_MMCO] = {
      "mmco[0].long_term_frame_idx", "mmco[1].long_term_frame_idx",
      "mmco[2].long_term_frame_idx",
   };
   uint32_t I;

   if (Hdr->SliceType == POC2_SLICE_TYPE_P) {
      if (Hdr->L0ModFlag != Want->L0Mod.Flag) {
         *Field = "ref_pic_list_modification_flag_l0";
         *Expected = Want->L0Mod.Flag;
         *Actual = Hdr->L0ModFlag;
         return VENC_H264_POC2_REJ_REFMARK;
      }
      if (Want->L0Mod.Flag != 0u) {
         if (Hdr->L0ModCount != 1u) {
            *Field = "ref_pic_list_modification_l0.count";
            *Expected = 1u;
            *Actual = Hdr->L0ModCount;
            return VENC_H264_POC2_REJ_REFMARK;
         }
         if (Hdr->L0Mod[0].Idc != Want->L0Mod.Idc) {
            *Field = "modification_of_pic_nums_idc";
            *Expected = Want->L0Mod.Idc;
            *Actual = Hdr->L0Mod[0].Idc;
            return VENC_H264_POC2_REJ_REFMARK;
         }
         if (Hdr->L0Mod[0].Num != Want->L0Mod.Num) {
            *Field = (Want->L0Mod.Idc == 2u) ? "long_term_pic_num" :
                                               "abs_diff_pic_num_minus1";
            *Expected = Want->L0Mod.Num;
            *Actual = Hdr->L0Mod[0].Num;
            return VENC_H264_POC2_REJ_REFMARK;
         }
      }
   }

   if (NalRefIdc != 0u) {
      if (NalType == POC2_NAL_TYPE_IDR) {
         if (Hdr->NoOutputOfPriorPics != Want->NoOutputOfPriorPics) {
            *Field = "no_output_of_prior_pics_flag";
            *Expected = Want->NoOutputOfPriorPics;
            *Actual = Hdr->NoOutputOfPriorPics;
            return VENC_H264_POC2_REJ_REFMARK;
         }
         if (Hdr->LongTermReference != Want->LongTermReferenceFlag) {
            *Field = "long_term_reference_flag";
            *Expected = Want->LongTermReferenceFlag;
            *Actual = Hdr->LongTermReference;
            return VENC_H264_POC2_REJ_REFMARK;
         }
      } else {
         if (Hdr->Adaptive != Want->Adaptive) {
            *Field = "adaptive_ref_pic_marking_mode_flag";
            *Expected = Want->Adaptive;
            *Actual = Hdr->Adaptive;
            return VENC_H264_POC2_REJ_REFMARK;
         }
         if (Want->Adaptive != 0u) {
            if (Hdr->MmcoCount != Want->MmcoCount) {
               *Field = "mmco.count";
               *Expected = Want->MmcoCount;
               *Actual = Hdr->MmcoCount;
               return VENC_H264_POC2_REJ_REFMARK;
            }
            for (I = 0u; I < Want->MmcoCount && I < VENC_H264_MAX_MMCO; I++) {
               uint32_t Op = Want->Mmco[I].Op;

               if (Hdr->Mmco[I].Op != Op) {
                  *Field = mmco_op_field[I];
                  *Expected = Op;
                  *Actual = Hdr->Mmco[I].Op;
                  return VENC_H264_POC2_REJ_REFMARK;
               }
               if (Op != 5u && Hdr->Mmco[I].Param != Want->Mmco[I].Param) {
                  *Field = mmco_param_field[I];
                  *Expected = Want->Mmco[I].Param;
                  *Actual = Hdr->Mmco[I].Param;
                  return VENC_H264_POC2_REJ_REFMARK;
               }
               if (Op == 3u && Hdr->Mmco[I].LtIdx != Want->Mmco[I].LtIdx) {
                  *Field = mmco_ltidx_field[I];
                  *Expected = Want->Mmco[I].LtIdx;
                  *Actual = Hdr->Mmco[I].LtIdx;
                  return VENC_H264_POC2_REJ_REFMARK;
               }
            }
         }
      }
   }

   return VENC_H264_POC2_OK;
}

uint32_t
venc_h264_slice_poc2 (const VENC_H264_PS *Ps, const uint8_t *Src, uint32_t SrcLen,
                      uint8_t *Dst, uint32_t DstCap, uint32_t *DstLen,
                      const VENC_H264_REFMARK *Want,
                      VENC_H264_POC2_ERROR *Err)
{
   VENC_POC2_READER Reader;
   VENC_POC2_HEADER Hdr;
   VENC_BITS Bits;
   const char *Field = "ps";
   uint32_t Value = 0u;
   uint32_t Expected = 0u;
   uint32_t Code;
   uint32_t NalType;
   uint32_t NalRefIdc;
   uint32_t RbspBits;
   uint32_t StopBit;
   uint32_t Tail;
   uint32_t ZeroBits = 0u;
   uint32_t I;

   if (DstLen != NULL)
      *DstLen = 0u;
   if (Err != NULL) {
      Err->Code = VENC_H264_POC2_OK;
      Err->Field = NULL;
      Err->Value = 0u;
      Err->Expected = 0u;
   }

   if (Ps == NULL)
      return reject(Err, VENC_H264_POC2_REJ_INPUT, "ps", 0u);
   if (Src == NULL)
      return reject(Err, VENC_H264_POC2_REJ_INPUT, "src", 0u);
   if (Dst == NULL)
      return reject(Err, VENC_H264_POC2_REJ_INPUT, "dst", 0u);
   if (DstLen == NULL)
      return reject(Err, VENC_H264_POC2_REJ_INPUT, "dst_len", 0u);

   /* 改写可能变长，不在原地做：两段有重叠时报出重叠的字节数。 */
   {
      uint64_t SrcEnd = (uint64_t)Src + (uint64_t)SrcLen;
      uint64_t DstEnd = (uint64_t)Dst + (uint64_t)DstCap;
      uint64_t Low = ((uint64_t)Src > (uint64_t)Dst) ? (uint64_t)Src :
                                                       (uint64_t)Dst;
      uint64_t High = (SrcEnd < DstEnd) ? SrcEnd : DstEnd;

      if (High > Low)
         return reject(Err, VENC_H264_POC2_REJ_INPUT, "src",
                       (uint32_t)(High - Low));
   }

   if (Ps->PocType != 2u)
      return reject(Err, VENC_H264_POC2_REJ_POC_TYPE, "ps.poc_type",
                    Ps->PocType);

   /* 起始码：四字节，且之后不能再有起始码（一帧一片）。 */
   if (SrcLen < POC2_START_CODE_LEN ||
       Src[0] != 0x00u || Src[1] != 0x00u ||
       Src[2] != 0x00u || Src[3] != 0x01u)
      return reject(Err, VENC_H264_POC2_REJ_START_CODE, "start_code", 0u);
   for (I = POC2_START_CODE_LEN; I + 2u < SrcLen; I++) {
      if (Src[I] == 0x00u && Src[I + 1u] == 0x00u && Src[I + 2u] == 0x01u)
         return reject(Err, VENC_H264_POC2_REJ_START_CODE, "start_code", I);
   }

   /*
    * NAL 头：只有一个片 NAL 的两种类型收。原因码的次序是起始码、NAL、片头读不完，
    * 所以头字节只要在（SrcLen 5 以上）就先判 NAL；连头字节都没有（SrcLen 4）才报
    * 片头读不完，Value 取 SrcLen。
    */
   if (SrcLen < POC2_START_CODE_LEN + POC2_NAL_HEADER_LEN)
      return reject(Err, VENC_H264_POC2_REJ_TRUNCATED, "nal_unit_type",
                    SrcLen);
   Tail = Src[POC2_START_CODE_LEN];
   NalRefIdc = (Tail >> 5) & 0x03u;
   NalType = Tail & 0x1Fu;
   if ((Tail >> 7) != 0u)
      return reject(Err, VENC_H264_POC2_REJ_NAL, "forbidden_zero_bit", Tail);
   if (NalType != POC2_NAL_TYPE_P && NalType != POC2_NAL_TYPE_IDR)
      return reject(Err, VENC_H264_POC2_REJ_NAL, "nal_unit_type", NalType);
   if (NalType == POC2_NAL_TYPE_IDR && NalRefIdc == 0u)
      return reject(Err, VENC_H264_POC2_REJ_NAL, "nal_ref_idc", NalRefIdc);

   /*
    * rbsp_stop_one_bit 的位置：RBSP 的末字节里最后一个为 1 的位，它之后只有补齐的
    * 零位（7.3.2.10）。末字节为 0 时没有停止位（7.4.1：NAL 的末字节不为 0），说明
    * Src 不是一整片。
    */
   Tail = Src[SrcLen - 1u];
   while (Tail != 0u && (Tail & 1u) == 0u) {
      Tail >>= 1;
      ZeroBits++;
   }
   if (Tail == 0u)
      return reject(Err, VENC_H264_POC2_REJ_TRUNCATED, "rbsp_stop_one_bit", 0u);
   RbspBits = rbsp_bytes(Src, SrcLen) * VENC_BITS_BYTE_BITS;
   StopBit = RbspBits - 1u - ZeroBits;

   memset(&Hdr, 0, sizeof(Hdr));
   reader_init(&Reader, Src, SrcLen, POC2_START_CODE_LEN + POC2_NAL_HEADER_LEN);
   Code = parse_header(Ps, &Reader, &Hdr, NalType, NalRefIdc, &Field, &Value);
   if (Code != VENC_H264_POC2_OK)
      return reject(Err, Code, Field, Value);

   /* 片头读完时至少还剩 rbsp_stop_one_bit：否则片头读到了补齐的零位里。 */
   if (Reader.BitPos > StopBit)
      return reject(Err, VENC_H264_POC2_REJ_TRUNCATED, Field,
                    Reader.BitPos);

   /* 逐帧与请求比对参考列表修改与参考标记，不一致时拒绝并写出字段与期望/实际。 */
   if (Want != NULL) {
      Code = compare_refmark(Want, &Hdr, NalType, NalRefIdc, &Field, &Expected,
                             &Value);
      if (Code != VENC_H264_POC2_OK)
         return reject_expected(Err, Code, Field, Expected, Value);
   }

   venc_bits_init(&Bits, Dst, DstCap);
   write_header(&Bits, Ps, &Hdr, NalType, NalRefIdc);

   if (Ps->EntropyMode != 0u) {
      /* CABAC：源里片头之后是 cabac_alignment_one_bit，片数据从字节边界起（7.3.4）。
       * 改写后的片头短了，补齐的位数不同，所以补自己的 1 位、再从源的下一个字节起
       * 整字节复制：末尾的 rbsp_trailing_bits 也整字节复制。 */
      reader_align(&Reader);
      if (Reader.BitPos >= RbspBits)
         return reject(Err, VENC_H264_POC2_REJ_TRUNCATED, Field,
                       Reader.BitPos);
      while (Bits.AccBits != 0u)
         venc_bits_put_bits(&Bits, 1u, 1u);
      while (Reader.BitPos < RbspBits) {
         uint32_t Byte;

         if (!reader_bits(&Reader, VENC_BITS_BYTE_BITS, &Byte))
            return reject(Err, VENC_H264_POC2_REJ_TRUNCATED, Field,
                          Reader.BitPos);
         venc_bits_put_bits(&Bits, Byte, VENC_BITS_BYTE_BITS);
      }
   } else {
      /* CAVLC：片数据紧接片头的末位，整体移动之后补零到字节边界。 */
      if (!copy_bits(&Bits, &Reader, StopBit))
         return reject(Err, VENC_H264_POC2_REJ_TRUNCATED, Field,
                       Reader.BitPos);
      if (Bits.AccBits != 0u)
         venc_bits_put_bits(&Bits, 0u, VENC_BITS_BYTE_BITS - Bits.AccBits);
   }

   /* 写入器在容量不足时只置 Failed 并继续计数，Len 因此是所需的字节数。 */
   if (Bits.Failed != 0u)
      return reject(Err, VENC_H264_POC2_REJ_BUFFER, "dst_cap",
                    (uint32_t)venc_bits_len(&Bits));

   *DstLen = (uint32_t)venc_bits_len(&Bits);
   return VENC_H264_POC2_OK;
}
