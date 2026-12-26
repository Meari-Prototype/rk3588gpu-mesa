/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-H264

/*
 * H.264 的参考帧管理（声明与说明见 venc_h264.h 的"参考帧管理"一节）：参考标记与
 * L0 修改的规范化、L0 参考与描述符表的一致核对、一次编码器会话里长期参考的状态。
 *
 * 与 API 无关：入参是中立结构，前端各自把 API 的结构换过来（目前只有 D3D12 前端，
 * 换算在 src/panfrost/d3d12/d3d12_video_enc_map.c）。函数不分配、不写日志、没有
 * 全局可写状态。
 */

#include <string.h>

#include "venc_h264.h"

/* 填一个拒绝并返回原因码；Err 可省。 */
static uint32_t
reject (VENC_H264_REFS_ERROR *Err, uint32_t Code, const char *Field, uint32_t Value)
{
   if (Err != NULL) {
      Err->Code = Code;
      Err->Field = Field;
      Err->Value = Value;
   }
   return Code;
}

/* 进入时把出参清成通过，避免调用方读到上一次的内容。 */
static void
error_clear (VENC_H264_REFS_ERROR *Err)
{
   if (Err != NULL) {
      Err->Code = VENC_H264_REFS_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }
}

/* H.264 8.2.4.1：帧编码短期参考的 PicNum（FrameNumWrap）。 */
static int32_t
h264_short_term_pic_num (uint32_t Fdon, uint32_t CurrFrameNum,
                         uint32_t MaxFrameNum)
{
   uint32_t Fn = Fdon % MaxFrameNum;

   return (Fn > CurrFrameNum) ? ((int32_t)Fn - (int32_t)MaxFrameNum) :
                                (int32_t)Fn;
}

/* 规则见 venc_h264.h 的 venc_h264_refmark_normalize。 */
uint32_t
venc_h264_refmark_normalize (const VENC_H264_REFS_IN *Pic, uint32_t FrameType,
                             uint32_t IsIntra, VENC_H264_REFMARK *Rm,
                             VENC_H264_REFS_ERROR *Err)
{
   uint32_t I;

   error_clear(Err);
   if (Pic == NULL || Rm == NULL)
      return reject(Err, VENC_H264_REFS_REJ_INPUT, "pic", 0u);
   memset(Rm, 0, sizeof(*Rm));

   if (Pic->List1RefPicModificationsCount != 0u)
      return reject(Err, VENC_H264_REFS_REJ_MARKING,
                    "List1RefPicModificationsCount",
                    Pic->List1RefPicModificationsCount);

   if (Pic->AdaptiveRefPicMarkingModeFlag > 1u)
      return reject(Err, VENC_H264_REFS_REJ_MARKING,
                    "adaptive_ref_pic_marking_mode_flag",
                    Pic->AdaptiveRefPicMarkingModeFlag);

   /* 1. 参考列表 0 修改。 */
   if (IsIntra) {
      if (Pic->List0RefPicModificationsCount != 0u)
         return reject(Err, VENC_H264_REFS_REJ_MARKING,
                       "List0RefPicModificationsCount",
                       Pic->List0RefPicModificationsCount);
   } else if (Pic->List0RefPicModificationsCount != 0u) {
      uint32_t ModCount = 0u;

      if (Pic->L0Mods == NULL)
         return reject(Err, VENC_H264_REFS_REJ_INPUT, "pList0RefPicModifications",
                       Pic->List0RefPicModificationsCount);
      for (I = 0u; I < Pic->List0RefPicModificationsCount; I++) {
         uint32_t Idc = Pic->L0Mods[I].ModificationOfPicNumsIdc;
         uint32_t Num;

         if (Idc == 3u)
            break;
         if (Idc > 2u)
            return reject(Err, VENC_H264_REFS_REJ_MARKING,
                          "modification_of_pic_nums_idc", Idc);
         if (ModCount >= VENC_H264_MAX_L0_MODS)
            return reject(Err, VENC_H264_REFS_REJ_MARKING,
                          "List0RefPicModificationsCount",
                          Pic->List0RefPicModificationsCount);
         if (Idc == 2u) {
            Num = Pic->L0Mods[I].LongTermPicNum;
            if (Num > 0xFFFFu)
               return reject(Err, VENC_H264_REFS_REJ_MARKING, "long_term_pic_num",
                             Num);
         } else {
            Num = Pic->L0Mods[I].AbsDiffPicNumMinus1;
            if (Num > 0xFFFFu)
               return reject(Err, VENC_H264_REFS_REJ_MARKING,
                             "abs_diff_pic_num_minus1", Num);
         }
         Rm->L0Mod.Flag = 1u;
         Rm->L0Mod.Idc = Idc;
         Rm->L0Mod.Num = Num;
         ModCount++;
      }
   }

   /* 2. 参考标记（dec_ref_pic_marking）。 */
   if (FrameType == VENC_FRAME_IDR) {
      if (Pic->AdaptiveRefPicMarkingModeFlag == 0u) {
         if (Pic->RefPicMarkingOperationsCommandsCount != 0u)
            return reject(Err, VENC_H264_REFS_REJ_MARKING,
                          "RefPicMarkingOperationsCommandsCount",
                          Pic->RefPicMarkingOperationsCommandsCount);
         return VENC_H264_REFS_OK;
      }
      if (Pic->RefPicMarkingOperationsCommandsCount != 0u) {
         if (Pic->Mmco == NULL)
            return reject(Err, VENC_H264_REFS_REJ_INPUT,
                          "pRefPicMarkingOperationsCommands",
                          Pic->RefPicMarkingOperationsCommandsCount);
         for (I = 0u; I < Pic->RefPicMarkingOperationsCommandsCount; I++) {
            uint32_t Op = Pic->Mmco[I].MemoryManagementControlOperation;

            if (Op > 6u)
               return reject(Err, VENC_H264_REFS_REJ_MARKING,
                             "memory_management_control_operation", Op);
            if (Op == 0u)
               break;
         }
      }
      Rm->LongTermReferenceFlag = 1u;
      return VENC_H264_REFS_OK;
   }

   /* 非参考帧：nal_ref_idc=0，片头没有 dec_ref_pic_marking()，一律忽略。 */
   if (Pic->UsedAsReference == 0u)
      return VENC_H264_REFS_OK;

   if (Pic->AdaptiveRefPicMarkingModeFlag == 0u) {
      if (Pic->RefPicMarkingOperationsCommandsCount != 0u)
         return reject(Err, VENC_H264_REFS_REJ_MARKING,
                       "RefPicMarkingOperationsCommandsCount",
                       Pic->RefPicMarkingOperationsCommandsCount);
      return VENC_H264_REFS_OK;
   }

   if (Pic->RefPicMarkingOperationsCommandsCount != 0u && Pic->Mmco == NULL)
      return reject(Err, VENC_H264_REFS_REJ_INPUT,
                    "pRefPicMarkingOperationsCommands",
                    Pic->RefPicMarkingOperationsCommandsCount);

   Rm->Adaptive = 1u;
   for (I = 0u; I < Pic->RefPicMarkingOperationsCommandsCount; I++) {
      uint32_t Op = Pic->Mmco[I].MemoryManagementControlOperation;
      uint32_t Param = 0u;
      uint32_t LtIdx = 0u;

      if (Op == 0u)
         break;
      if (Op > 6u)
         return reject(Err, VENC_H264_REFS_REJ_MARKING,
                       "memory_management_control_operation", Op);
      if (Rm->MmcoCount >= VENC_H264_MAX_MMCO)
         return reject(Err, VENC_H264_REFS_REJ_MARKING,
                       "RefPicMarkingOperationsCommandsCount",
                       Pic->RefPicMarkingOperationsCommandsCount);
      switch (Op) {
      case 1u:
         Param = Pic->Mmco[I].DifferenceOfPicNumsMinus1;
         if (Param > 0xFFFFu)
            return reject(Err, VENC_H264_REFS_REJ_MARKING,
                          "difference_of_pic_nums_minus1", Param);
         break;
      case 2u:
         Param = Pic->Mmco[I].LongTermPicNum;
         if (Param > 0xFFFFu)
            return reject(Err, VENC_H264_REFS_REJ_MARKING, "long_term_pic_num",
                          Param);
         break;
      case 3u:
         Param = Pic->Mmco[I].DifferenceOfPicNumsMinus1;
         LtIdx = Pic->Mmco[I].LongTermFrameIdx;
         if (Param > 0xFFFFu)
            return reject(Err, VENC_H264_REFS_REJ_MARKING,
                          "difference_of_pic_nums_minus1", Param);
         if (LtIdx > 0xFu)
            return reject(Err, VENC_H264_REFS_REJ_MARKING, "long_term_frame_idx",
                          LtIdx);
         break;
      case 4u:
         Param = Pic->Mmco[I].MaxLongTermFrameIdxPlus1;
         if (Param > 0xFFFFu)
            return reject(Err, VENC_H264_REFS_REJ_MARKING,
                          "max_long_term_frame_idx_plus1", Param);
         break;
      case 5u:
         break;
      case 6u:
         Param = Pic->Mmco[I].LongTermFrameIdx;
         if (Param > 0xFFFFu)
            return reject(Err, VENC_H264_REFS_REJ_MARKING, "long_term_frame_idx",
                          Param);
         break;
      default:
         return reject(Err, VENC_H264_REFS_REJ_MARKING,
                       "memory_management_control_operation", Op);
      }
      Rm->Mmco[Rm->MmcoCount].Op = Op;
      Rm->Mmco[Rm->MmcoCount].Param = Param;
      Rm->Mmco[Rm->MmcoCount].LtIdx = LtIdx;
      Rm->MmcoCount++;
   }

   return VENC_H264_REFS_OK;
}

/* 规则见 venc_h264.h 的 venc_h264_ref_consistency_check（只对 P 帧调用）。 */
uint32_t
venc_h264_ref_consistency_check (const VENC_H264_REFS_IN *Pic,
                                 const VENC_H264_REFMARK *Rm, uint32_t CurrFrameNum,
                                 uint32_t MaxFrameNum, VENC_H264_REFS_ERROR *Err)
{
   const VENC_H264_REF_DESC *Ref;
   uint32_t L0;
   uint32_t J;

   error_clear(Err);
   if (Pic == NULL || Rm == NULL)
      return reject(Err, VENC_H264_REFS_REJ_INPUT, "pic", 0u);
   L0 = Pic->List0ReferenceFrame;

   if (Pic->Descs == NULL)
      return VENC_H264_REFS_OK;
   if (MaxFrameNum == 0u)
      return reject(Err, VENC_H264_REFS_REJ_INPUT, "MaxFrameNum", 0u);
   if (L0 >= Pic->ReferenceFramesReconPictureDescriptorsCount)
      return reject(Err, VENC_H264_REFS_REJ_REF, "List0ReferenceFrame", L0);

   Ref = &Pic->Descs[L0];
   if (Rm->L0Mod.Flag != 0u) {
      if (Rm->L0Mod.Idc == 2u) {
         if (Ref->IsLongTermReference == 0)
            return reject(Err, VENC_H264_REFS_REJ_REF, "IsLongTermReference", 0u);
         if (Ref->LongTermPictureIdx != Rm->L0Mod.Num)
            return reject(Err, VENC_H264_REFS_REJ_REF, "long_term_pic_num",
                          Rm->L0Mod.Num);
         return VENC_H264_REFS_OK;
      }
      if (Ref->IsLongTermReference != 0)
         return reject(Err, VENC_H264_REFS_REJ_REF, "IsLongTermReference",
                       (uint32_t)Ref->IsLongTermReference);
      if (Rm->L0Mod.Num >= MaxFrameNum)
         return reject(Err, VENC_H264_REFS_REJ_MARKING, "abs_diff_pic_num_minus1",
                       Rm->L0Mod.Num);
      {
         uint32_t WantFn =
            (Rm->L0Mod.Idc == 0u) ?
               ((CurrFrameNum + MaxFrameNum - (Rm->L0Mod.Num + 1u)) % MaxFrameNum) :
               ((CurrFrameNum + Rm->L0Mod.Num + 1u) % MaxFrameNum);

         if ((Ref->FrameDecodingOrderNumber % MaxFrameNum) != WantFn)
            return reject(Err, VENC_H264_REFS_REJ_REF, "abs_diff_pic_num_minus1",
                          Rm->L0Mod.Num);
      }
      return VENC_H264_REFS_OK;
   }

   /* 无修改：按 H.264 8.2.4.2.1 默认排序核对 L0[0] 是否在最前。 */
   for (J = 0u; J < Pic->ReferenceFramesReconPictureDescriptorsCount; J++) {
      const VENC_H264_REF_DESC *Other = &Pic->Descs[J];

      if (J == L0)
         continue;
      /* 上游 HMFT 把当前帧的重建槽位也放进描述符表（与当前帧同 FDON 与 POC），
       * 它在解码本帧时还不在 DPB 里，不参与默认排序。 */
      if (Other->FrameDecodingOrderNumber == Pic->FrameDecodingOrderNumber &&
          Other->PictureOrderCountNumber == Pic->PictureOrderCountNumber)
         continue;
      if (Ref->IsLongTermReference != 0) {
         if (Other->IsLongTermReference == 0 ||
             Other->LongTermPictureIdx < Ref->LongTermPictureIdx)
            return reject(Err, VENC_H264_REFS_REJ_REF, "List0ReferenceFrame", L0);
      } else if (Other->IsLongTermReference == 0) {
         int32_t RefPn = h264_short_term_pic_num(Ref->FrameDecodingOrderNumber,
                                                 CurrFrameNum, MaxFrameNum);
         int32_t OtherPn = h264_short_term_pic_num(
            Other->FrameDecodingOrderNumber, CurrFrameNum, MaxFrameNum);

         if (OtherPn > RefPn)
            return reject(Err, VENC_H264_REFS_REJ_REF, "List0ReferenceFrame", L0);
      }
   }

   return VENC_H264_REFS_OK;
}

/* ---- H.264 长期参考的会话状态 ---- */

/* 能记进 Established 位的长期帧索引上限（16 位掩码）。 */
#define H264_LTR_MAX_INDEX 15u

void
venc_h264_ltr_reset (VENC_H264_LTR *Ltr)
{
   if (Ltr == NULL)
      return;
   memset(Ltr, 0, sizeof(*Ltr));
}

/* 这一帧看到的那一份状态：这一帧就是上一次记过的那一帧（命令列表 Reset 之后重录）
 * 时取 Prev 那一份，重录算出来的状态与第一次相同。 */
static void
h264_ltr_effective (const VENC_H264_LTR *Ltr,
                    const VENC_H264_REF_PIC *Frame, uint32_t *Max,
                    uint32_t *Established, uint32_t *Frames)
{
   const int Replay = Ltr->HasLast != 0u && Frame != NULL &&
                      Ltr->LastFrameNum == Frame->FrameNum &&
                      Ltr->LastPoc == Frame->Poc;

   *Max = Replay ? Ltr->PrevMaxLongTermFrameIdxPlus1 : Ltr->MaxLongTermFrameIdxPlus1;
   *Established = Replay ? Ltr->PrevEstablished : Ltr->Established;
   *Frames = Replay ? Ltr->PrevFrames : Ltr->Frames;
}

/* 一条 MMCO 对（Max, Established）的作用。Check 非 0 时只核对不改（核对用一份副本），
 * 为 0 时改这一份副本。参数越界、或引用了本会话没建立的长期帧索引时按 SESSION 拒绝。 */
static uint32_t
h264_ltr_mmco (uint32_t *Max, uint32_t *Established, int Check,
               const VENC_H264_REF_PIC *Frame, VENC_H264_REFS_ERROR *Err)
{
   const VENC_H264_REFMARK *Rm = &Frame->RefMark;
   uint32_t I;

   for (I = 0u; I < Rm->MmcoCount && I < VENC_H264_MAX_MMCO; I++) {
      const VENC_H264_MMCO *Op = &Rm->Mmco[I];

      if (Op->Op == 2u) {
         /* 把一个长期参考标为不作参考：解码端手上得有这个索引的图。 */
         if (Op->Param > H264_LTR_MAX_INDEX)
            return reject(Err, VENC_H264_REFS_REJ_SESSION, "long_term_pic_num",
                          Op->Param);
         if (Check && (*Established & (1u << Op->Param)) == 0u)
            return reject(Err, VENC_H264_REFS_REJ_SESSION, "long_term_pic_num",
                          Op->Param);
         *Established &= ~(1u << Op->Param);
      } else if (Op->Op == 3u) {
         /* 把一个短期参考转成长期参考：索引不能超过 MaxLongTermFrameIdx。 */
         if (Op->LtIdx > H264_LTR_MAX_INDEX || (Check && Op->LtIdx >= *Max))
            return reject(Err, VENC_H264_REFS_REJ_SESSION, "long_term_frame_idx",
                          Op->LtIdx);
         *Established |= 1u << Op->LtIdx;
      } else if (Op->Op == 4u) {
         /* 重设 MaxLongTermFrameIdx，并把更大的索引标为不作参考。 */
         if (Op->Param > H264_LTR_MAX_INDEX + 1u)
            return reject(Err, VENC_H264_REFS_REJ_SESSION,
                          "max_long_term_frame_idx_plus1", Op->Param);
         *Established &= Op->Param >= H264_LTR_MAX_INDEX + 1u ?
                         0xFFFFu : ((1u << Op->Param) - 1u);
         *Max = Op->Param;
      } else if (Op->Op == 5u) {
         /* 全部标为不作参考，MaxLongTermFrameIdx 复位。 */
         *Established = 0u;
         *Max = 0u;
      } else if (Op->Op == 6u) {
         /* 把本帧记为某个长期帧索引：索引不能超过 MaxLongTermFrameIdx。 */
         if (Op->Param > H264_LTR_MAX_INDEX || (Check && Op->Param >= *Max))
            return reject(Err, VENC_H264_REFS_REJ_SESSION, "long_term_frame_idx",
                          Op->Param);
         *Established |= 1u << Op->Param;
      }
      /* op 1 只动短期参考，长期帧索引不变。 */
   }

   return VENC_H264_REFS_OK;
}

uint32_t
venc_h264_ltr_check (const VENC_H264_LTR *Ltr,
                     const VENC_H264_REF_PIC *Frame,
                     VENC_H264_REFS_ERROR *Err)
{
   uint32_t Max, Established, Frames;

   error_clear(Err);
   if (Ltr == NULL || Frame == NULL)
      return reject(Err, VENC_H264_REFS_REJ_INPUT, "ltr", 0u);

   h264_ltr_effective(Ltr, Frame, &Max, &Established, &Frames);

   /* 一次编码器会话的第一帧必须是 IDR：应用换分辨率重建编码器时解码端已经把旧的
    * DPB 丢掉，第一帧若不是 IDR，这一帧（以及它之后直到下一个 IDR 的帧）在解码端
    * 没有能参考的图。 */
   if (Frames == 0u && Frame->FrameType == VENC_H264_FRAME_P)
      return reject(Err, VENC_H264_REFS_REJ_SESSION, "FrameType", Frame->FrameType);

   /* L0 修改指向长期帧索引（modification_of_pic_nums_idc = 2）时，这一帧参考的图
    * 必须在本会话里建立过。 */
   if (Frame->RefMark.L0Mod.Flag != 0u && Frame->RefMark.L0Mod.Idc == 2u &&
       (Frame->RefMark.L0Mod.Num > H264_LTR_MAX_INDEX ||
        (Established & (1u << Frame->RefMark.L0Mod.Num)) == 0u))
      return reject(Err, VENC_H264_REFS_REJ_SESSION, "long_term_pic_num",
                    Frame->RefMark.L0Mod.Num);

   if (Frame->NonRef != 0u || Frame->RefMark.Adaptive == 0u)
      return VENC_H264_REFS_OK;

   return h264_ltr_mmco(&Max, &Established, 1, Frame, Err);
}

void
venc_h264_ltr_next (VENC_H264_LTR *Ltr,
                    const VENC_H264_REF_PIC *Frame)
{
   uint32_t Max, Established, Frames;

   if (Ltr == NULL || Frame == NULL)
      return;

   h264_ltr_effective(Ltr, Frame, &Max, &Established, &Frames);
   Ltr->PrevMaxLongTermFrameIdxPlus1 = Max;
   Ltr->PrevEstablished = Established;
   Ltr->PrevFrames = Frames;
   Ltr->LastFrameNum = Frame->FrameNum;
   Ltr->LastPoc = Frame->Poc;
   Ltr->HasLast = 1u;
   Frames++;

   if (Frame->FrameType == VENC_H264_FRAME_IDR) {
      /* 8.2.5.1：IDR 的 long_term_reference_flag 置 1 时本帧记为长期帧索引 0、
       * MaxLongTermFrameIdx = 0；置 0 时没有长期帧索引。片头这两项由
       * venc_h264_refmark_normalize 归一化，与解码端读到的一致。 */
      if (Frame->RefMark.LongTermReferenceFlag != 0u) {
         Max = 1u;
         Established = 1u;
      } else {
         Max = 0u;
         Established = 0u;
      }
   } else if (Frame->NonRef == 0u && Frame->RefMark.Adaptive != 0u) {
      h264_ltr_mmco(&Max, &Established, 0, Frame, NULL);
   }

   Ltr->MaxLongTermFrameIdxPlus1 = Max;
   Ltr->Established = Established;
   Ltr->Frames = Frames;
}
