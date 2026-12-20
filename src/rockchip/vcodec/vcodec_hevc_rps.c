/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-HEVC

/*
 * HEVC 的参考集表。
 *
 * VDPU381 走硬件参考集模式：SPS 级的集合由库写进私有表的第三段，硬件按片头
 * 的 short_term_ref_pic_set_idx 与 lt_idx_sps 查表；片头显式给出的集合由硬件
 * 自己解析。本模块按 H.265 7.4.8 把本帧的集合写进去：
 *
 *   - 片头用 SPS 下标时，表里 st[下标] 写成从 DXVA 的 RefPicList 还原的集合。
 *   - 片头显式且不做帧间预测时，st 段为 0，硬件自己解析集合体。
 *   - 片头显式且做帧间预测时，被引用的集合 st[RefRpsIdx] 不在 DXVA 里；本模块
 *     反推一组 delta POC，使硬件按 7.4.8 由它、delta_rps 与两组标志推出的集合
 *     中"用于本帧"的各项（RefPicSetStCurrBefore、After）与还原本帧得到的相同。
 *     反推按槽位与目标项的对应关系构造，再用同一套 7.4.8 的算式核对；无解时
 *     拒绝。
 *   - 长期参考经 lt_idx_sps 引用时，表里 lt[k] 写所配长期参考的 POC 低位与
 *     "用于本帧"；显式给出的长期项（poc_lsb_lt）由硬件解析，不写表。
 *   - IDR 帧没有参考集（8.3.2），整张表为 0。
 *
 * 不用于本帧的参考（RefPicSetStFoll、RefPicSetLtFoll）按 H.265 8.3.2 允许在
 * DPB 里不存在（"no reference picture"，见该节的 NOTE 4），DXVA 的 RefPicList
 * 也只列 DPB 里实际存在的图。按 8.3.4，参考图列表只由 RefPicSetStCurrBefore、
 * RefPicSetStCurrAfter 与 RefPicSetLtCurr 构造，Foll 各项不参与本帧的解码，
 * 因此本模块只要求 Curr 各项与 DXVA 一致，Foll 项缺失时仍然写表。
 *
 * 表布局：先 32 个长期项，每项 4 字节（16 位 POC 低位、1 位"用于本帧"、15 位
 * 0）；再 64 个短期集合，每个 48 字节（4 位负数个数、4 位正数个数、15 组
 * "16 位 delta POC + 1 位用于本帧"，按 64 位对齐后再补 64 位 0）。delta POC
 * 是 16 位补码。表里放展开后的值；SPS 里的帧间预测已先展开。一个短期集合按
 * 7.4.8 最多 15 项（两数之和不超过 sps_max_dec_pic_buffering_minus1，后者不超过
 * 15），与表的 15 组相同。
 *
 * 本模块不分配内存、不写日志；出错时不改动 Cpu，出参给字段名与取值。
 */

#include <string.h>

#include <windows.h>
#include <dxva.h>

#include "vcodec_bits.h"
#include "vcodec_hevc.h"

/* 一帧最多 15 个参考槽，一个短期集合按规范最多 15 项，表里每个集合 15 组。
 * RPS_MAX_PICS 与 RPS_MAX_DELTAS 是解析与反推用的缓冲上限，与片头解析的
 * VCODEC_HEVC_ST_RPS_MAX_PICS、VCODEC_HEVC_ST_RPS_MAX_DELTAS 相同。 */
#define RPS_REF_SLOTS       15u
#define RPS_MAX_PICS        16u
#define RPS_MAX_DELTAS      17u
#define RPS_LT_ENTRIES      32u
#define RPS_ST_SETS         64u
#define RPS_ST_DELTAS       15u
#define RPS_DELTA_MIN       (-32768)
#define RPS_DELTA_MAX       32767
#define RPS_NAL_IDR_W_RADL  19u
#define RPS_NAL_IDR_N_LP    20u

/* 出参里的两个"没有写"的标记。 */
#define RPS_NO_INDEX        VCODEC_HEVC_RPS_NO_INDEX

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

/* 参考项有效：bPicEntry 不是 0xFF（空）或 0x7F（无效）。 */
static uint32_t
entry_valid (const DXVA_PicEntry_HEVC *Entry)
{
   return Entry->bPicEntry != 0xFFu && Entry->bPicEntry != 0x7Fu ? 1u : 0u;
}

/* 按 Key 排升序或降序；相等时不移动，保持原次序。 */
static void
sort_entries (uint32_t *Slots, uint32_t Count, const int32_t *Keys,
              uint32_t Descending)
{
   uint32_t i;

   for (i = 1u; i < Count; i++) {
      uint32_t Slot = Slots[i];
      int32_t  Key = Keys[Slot];
      uint32_t j = i;

      while (j > 0u) {
         int32_t Prev = Keys[Slots[j - 1u]];

         if (Descending != 0u ? Prev >= Key : Prev <= Key)
            break;
         Slots[j] = Slots[j - 1u];
         j--;
      }
      Slots[j] = Slot;
   }
}

/*
 * 这一项是否属于本帧的 RefPicSetStCurrBefore 或 After。两组的成员都是
 * RefPicList 的下标，0xFF 表示空。
 */
static uint32_t
entry_used_now (const DXVA_PicParams_HEVC *Pic, uint32_t Slot)
{
   uint32_t i;

   for (i = 0u; i < 8u; i++) {
      if (Pic->RefPicSetStCurrBefore[i] == Slot)
         return 1u;
      if (Pic->RefPicSetStCurrAfter[i] == Slot)
         return 1u;
   }
   return 0u;
}

uint32_t
vcodec_hevc_rps_current (const DXVA_PicParams_HEVC *Pic,
                         VCODEC_HEVC_RPS_SET *Out, VCODEC_HEVC_ERROR *Err)
{
   int32_t  Keys[RPS_REF_SLOTS];
   uint32_t Neg[RPS_MAX_PICS];
   uint32_t Pos[RPS_MAX_PICS];
   uint32_t NegCount = 0u;
   uint32_t PosCount = 0u;
   uint32_t i;

   if (Err != NULL) {
      Err->Code  = VCODEC_HEVC_OK;
      Err->Field = NULL;
      Err->Value = 0;
   }

   if (Pic == NULL)
      return reject(Err, VCODEC_HEVC_REJ_PIC_NULL, "pic", 0u);
   if (Out == NULL)
      return reject(Err, VCODEC_HEVC_REJ_PRIV_NULL, "rps.out", 0u);

   memset(Out, 0, sizeof(*Out));

   for (i = 0u; i < RPS_REF_SLOTS; i++) {
      int32_t Delta;

      if (entry_valid(&Pic->RefPicList[i]) == 0u)
         continue;
      if (Pic->RefPicList[i].AssociatedFlag != 0u)
         continue;

      Delta = Pic->PicOrderCntValList[i] - Pic->CurrPicOrderCntVal;
      if (Delta == 0)
         return reject(Err, VCODEC_HEVC_REJ_RPS, "PicOrderCntValList", i);
      if (Delta < RPS_DELTA_MIN || Delta > RPS_DELTA_MAX)
         return reject(Err, VCODEC_HEVC_REJ_RPS, "PicOrderCntValList", i);

      Keys[i] = Delta;
      if (Delta < 0)
         Neg[NegCount++] = i;
      else
         Pos[PosCount++] = i;
   }

   sort_entries(Neg, NegCount, Keys, 1u);
   sort_entries(Pos, PosCount, Keys, 0u);

   Out->NumNegativePics = NegCount;
   Out->NumPositivePics = PosCount;
   for (i = 0u; i < NegCount; i++) {
      if (i > 0u && Keys[Neg[i]] == Keys[Neg[i - 1u]])
         return reject(Err, VCODEC_HEVC_REJ_RPS, "PicOrderCntValList", Neg[i]);
      Out->DeltaPocS0[i] = Keys[Neg[i]];
      Out->UsedByCurrPicS0[i] = entry_used_now(Pic, Neg[i]);
   }
   for (i = 0u; i < PosCount; i++) {
      if (i > 0u && Keys[Pos[i]] == Keys[Pos[i - 1u]])
         return reject(Err, VCODEC_HEVC_REJ_RPS, "PicOrderCntValList", Pos[i]);
      Out->DeltaPocS1[i] = Keys[Pos[i]];
      Out->UsedByCurrPicS1[i] = entry_used_now(Pic, Pos[i]);
   }

   return VCODEC_HEVC_OK;
}

/*
 * 按规范 7.4.8 由源集合与两组标志推出一组集合。V 按槽次序排：0～n−1 是
 * 负数槽（降序），n～n+p−1 是正数槽（升序）。Include 是"这个槽参与"（
 * used_by_curr_pic_flag 为 1 或 use_delta_flag 为 1），UsedByCurr 是槽的
 * used_by_curr_pic_flag。输出的"用于本帧"取源槽的这一位。
 */
static void
predict_set (const int32_t *V, uint32_t NumNeg, const uint32_t *Include,
             const uint32_t *UsedByCurr,
             const VCODEC_HEVC_SLICE_SHORT_TERM_RPS *St,
             VCODEC_HEVC_RPS_SET *Out)
{
   uint32_t Total = St->NumDeltaPocsOfRefRpsIdx;
   uint32_t NumPos = Total - NumNeg;
   int32_t  DeltaRps = St->DeltaRps;
   int32_t  Delta;
   uint32_t j;

   memset(Out, 0, sizeof(*Out));

   /* 负数项：先正数槽（降序），再 delta_rps，最后负数槽（升序）。 */
   for (j = NumPos; j > 0u; j--) {
      uint32_t Slot = NumNeg + j - 1u;

      Delta = V[Slot] + DeltaRps;
      if (Delta < 0 && Include[Slot] != 0u && Out->NumNegativePics < 16u) {
         Out->DeltaPocS0[Out->NumNegativePics] = Delta;
         Out->UsedByCurrPicS0[Out->NumNegativePics] = UsedByCurr[Slot];
         Out->NumNegativePics++;
      }
   }
   if (DeltaRps < 0 && Include[Total] != 0u &&
       Out->NumNegativePics < 16u) {
      Out->DeltaPocS0[Out->NumNegativePics] = DeltaRps;
      Out->UsedByCurrPicS0[Out->NumNegativePics] = UsedByCurr[Total];
      Out->NumNegativePics++;
   }
   for (j = 0u; j < NumNeg; j++) {
      Delta = V[j] + DeltaRps;
      if (Delta < 0 && Include[j] != 0u && Out->NumNegativePics < 16u) {
         Out->DeltaPocS0[Out->NumNegativePics] = Delta;
         Out->UsedByCurrPicS0[Out->NumNegativePics] = UsedByCurr[j];
         Out->NumNegativePics++;
      }
   }

   /* 正数项：先负数槽（降序），再 delta_rps，最后正数槽（升序）。 */
   for (j = NumNeg; j > 0u; j--) {
      uint32_t Slot = j - 1u;

      Delta = V[Slot] + DeltaRps;
      if (Delta > 0 && Include[Slot] != 0u && Out->NumPositivePics < 16u) {
         Out->DeltaPocS1[Out->NumPositivePics] = Delta;
         Out->UsedByCurrPicS1[Out->NumPositivePics] = UsedByCurr[Slot];
         Out->NumPositivePics++;
      }
   }
   if (DeltaRps > 0 && Include[Total] != 0u &&
       Out->NumPositivePics < 16u) {
      Out->DeltaPocS1[Out->NumPositivePics] = DeltaRps;
      Out->UsedByCurrPicS1[Out->NumPositivePics] = UsedByCurr[Total];
      Out->NumPositivePics++;
   }
   for (j = 0u; j < NumPos; j++) {
      uint32_t Slot = NumNeg + j;

      Delta = V[Slot] + DeltaRps;
      if (Delta > 0 && Include[Slot] != 0u && Out->NumPositivePics < 16u) {
         Out->DeltaPocS1[Out->NumPositivePics] = Delta;
         Out->UsedByCurrPicS1[Out->NumPositivePics] = UsedByCurr[Slot];
         Out->NumPositivePics++;
      }
   }
}

/*
 * 取集合中"用于本帧"的子序列：S0、S1 各自保持原次序，只留 UsedByCurrPic 为 1
 * 的项。按 8.3.2，这两段就是 RefPicSetStCurrBefore 与 RefPicSetStCurrAfter 的
 * POC 次序。
 */
static void
curr_subset (const VCODEC_HEVC_RPS_SET *In, VCODEC_HEVC_RPS_SET *Out)
{
   uint32_t i;

   memset(Out, 0, sizeof(*Out));
   for (i = 0u; i < In->NumNegativePics; i++) {
      if (In->UsedByCurrPicS0[i] == 0u)
         continue;
      Out->DeltaPocS0[Out->NumNegativePics] = In->DeltaPocS0[i];
      Out->UsedByCurrPicS0[Out->NumNegativePics] = 1u;
      Out->NumNegativePics++;
   }
   for (i = 0u; i < In->NumPositivePics; i++) {
      if (In->UsedByCurrPicS1[i] == 0u)
         continue;
      Out->DeltaPocS1[Out->NumPositivePics] = In->DeltaPocS1[i];
      Out->UsedByCurrPicS1[Out->NumPositivePics] = 1u;
      Out->NumPositivePics++;
   }
}

/* 两个集合逐项相同（项数与两组的 delta、"用于本帧"）。 */
static uint32_t
set_equal (const VCODEC_HEVC_RPS_SET *A, const VCODEC_HEVC_RPS_SET *B)
{
   uint32_t i;

   if (A->NumNegativePics != B->NumNegativePics ||
       A->NumPositivePics != B->NumPositivePics)
      return 0u;
   for (i = 0u; i < A->NumNegativePics; i++) {
      if (A->DeltaPocS0[i] != B->DeltaPocS0[i] ||
          (A->UsedByCurrPicS0[i] != 0u) != (B->UsedByCurrPicS0[i] != 0u))
         return 0u;
   }
   for (i = 0u; i < A->NumPositivePics; i++) {
      if (A->DeltaPocS1[i] != B->DeltaPocS1[i] ||
          (A->UsedByCurrPicS1[i] != 0u) != (B->UsedByCurrPicS1[i] != 0u))
         return 0u;
   }
   return 1u;
}

/*
 * 填一段没有定值的槽。Ascending 为 1 时这一段的取值升序且为正（正数槽），
 * 为 0 时降序且为负（负数槽）。有定值的槽是用于本帧的槽，取值由目标项决定；
 * 没有定值的槽不参与或只推出 Foll 项，取值可以任取，只要整段单调且符号正确。
 */
static uint32_t
fill_run (int32_t *V, const uint32_t *Fixed, uint32_t Start, uint32_t End,
          uint32_t Ascending)
{
   int32_t Step = Ascending != 0u ? 1 : -1;
   uint32_t Pos = Start;

   while (Pos < End) {
      uint32_t RunStart;
      uint32_t RunEnd;
      uint32_t Count;
      uint32_t i;

      if (Fixed[Pos] != 0u) {
         Pos++;
         continue;
      }

      RunStart = Pos;
      while (Pos < End && Fixed[Pos] == 0u)
         Pos++;
      RunEnd = Pos - 1u;
      Count = RunEnd - RunStart + 1u;

      if (RunStart > Start && Pos < End) {
         /* 两端都有定值：中间要有足够的整数。 */
         int32_t Hi = V[RunStart - 1u];
         int32_t Lo = V[Pos];

         if (Ascending != 0u ? Lo - Hi <= (int32_t)Count
                             : Hi - Lo <= (int32_t)Count)
            return 0u;
         for (i = 0u; i < Count; i++)
            V[RunStart + i] = Hi + Step * (int32_t)(i + 1u);
      } else if (RunStart > Start) {
         /* 末尾一段：接着前一个定值往小的方向（负数槽）或大的方向排。 */
         int32_t Prev = V[RunStart - 1u];

         for (i = 0u; i < Count; i++)
            V[RunStart + i] = Prev + Step * (int32_t)(i + 1u);
      } else if (Pos < End) {
         /* 开头一段：从前一个定值往反方向排，但要保持符号。 */
         int32_t Next = V[Pos];

         for (i = 0u; i < Count; i++)
            V[RunEnd - i] = Next - Step * (int32_t)(i + 1u);
         if (Ascending != 0u ? V[RunStart] <= 0 : V[RunStart] >= 0)
            return 0u;
      } else {
         /* 整段都没有定值。 */
         for (i = 0u; i < Count; i++)
            V[RunStart + i] = Ascending != 0u ? (int32_t)(i + 1u)
                                              : -(int32_t)(i + 1u);
      }
   }

   for (Pos = Start; Pos < End; Pos++) {
      if (V[Pos] < RPS_DELTA_MIN || V[Pos] > RPS_DELTA_MAX)
         return 0u;
      if (Ascending != 0u ? V[Pos] <= 0 : V[Pos] >= 0)
         return 0u;
      if (Pos > Start &&
          (Ascending != 0u ? V[Pos] <= V[Pos - 1u] : V[Pos] >= V[Pos - 1u]))
         return 0u;
   }
   return 1u;
}

/*
 * 反推一组源槽的取值。NumNeg 是源集合的负数项数；T 是目标：还原本帧得到的
 * 集合中"用于本帧"的子序列（各项的 UsedByCurrPic 都为 1）。Used 是各槽的
 * used_by_curr_pic_flag，下标 0～NumDeltaPocsOfRefRpsIdx（含，末项是 delta_rps
 * 本身）。成功返回 1，并把取值写进 V。
 *
 * 7.4.8 的输出次序是固定的：负数项先来自正数槽（降序槽）、再是 delta_rps、
 * 最后是负数槽；正数项先来自负数槽（降序槽）、再是 delta_rps、最后是正数槽。
 * "用于本帧"取源槽的 used_by_curr_pic_flag，因此 T 的每一项都来自一个 Used 为
 * 1 的槽，次序与上面的输出次序相同；对应关系由 delta_rps 的符号与目标项相对
 * delta_rps 的位置确定，槽的取值只能是"目标项 − delta_rps"。Used 为 1 的槽
 * 也可以不产出（取值为 delta_rps 的相反数，推出的 delta 为 0，即当前帧本身），
 * 至多一个。反推时先按这个对应关系填 Used 为 1 的槽，再给其余的槽（不参与，或
 * use_delta_flag 为 1、推出 Foll 项）任取单调值，最后由调用方用 predict_set
 * 核对。Foll 项的取值不影响解码，见文件头注释。
 */
static uint32_t
solve_split (const VCODEC_HEVC_RPS_SET *T,
             const VCODEC_HEVC_SLICE_SHORT_TERM_RPS *St, uint32_t NumNeg,
             const uint32_t *Used, int32_t *V)
{
   uint32_t Total = St->NumDeltaPocsOfRefRpsIdx;
   int32_t  DeltaRps = St->DeltaRps;
   uint32_t Fixed[RPS_MAX_DELTAS];
   uint32_t Lead = 0u;
   uint32_t Special;
   uint32_t TailStart;
   uint32_t Tail;
   uint32_t j;
   uint32_t k;

   memset(V, 0, sizeof(int32_t) * RPS_MAX_DELTAS);
   memset(Fixed, 0, sizeof(Fixed));

   if (DeltaRps < 0) {
      /* 目标负数项里大于 delta_rps 的来自正数槽，等于 delta_rps 的来自
       * 特殊项，小于 delta_rps 的来自负数槽。 */
      while (Lead < T->NumNegativePics && T->DeltaPocS0[Lead] > DeltaRps)
         Lead++;
      Special = (Lead < T->NumNegativePics &&
                 T->DeltaPocS0[Lead] == DeltaRps) ? 1u : 0u;
      if (Special != (Used[Total] != 0u ? 1u : 0u))
         return 0u;
      TailStart = Lead + Special;
      Tail = T->NumNegativePics - TailStart;

      /* 负数槽中用于本帧的项按槽升序对应目标尾段（仍为降序）。 */
      k = 0u;
      for (j = 0u; j < NumNeg; j++) {
         if (Used[j] == 0u)
            continue;
         if (k >= Tail)
            return 0u;
         V[j] = T->DeltaPocS0[TailStart + k] - DeltaRps;
         if (V[j] >= 0)
            return 0u;
         Fixed[j] = 1u;
         k++;
      }
      if (k != Tail)
         return 0u;

      /* 正数槽：前 Lead 个用于本帧的项按槽升序对应目标前段的倒序，其后可以有
       * 一个不产出的槽（取值 delta_rps 的相反数），再是目标正数项。 */
      {
         uint32_t Inc = 0u;
         uint32_t Hide = RPS_NO_INDEX;
         uint32_t Rank = 0u;

         for (j = NumNeg; j < Total; j++) {
            if (Used[j] != 0u)
               Inc++;
         }
         if (Inc == Lead + T->NumPositivePics) {
            /* 没有不产出的槽。 */
         } else if (Inc == Lead + T->NumPositivePics + 1u) {
            uint32_t r = 0u;

            for (j = NumNeg; j < Total; j++) {
               if (Used[j] == 0u)
                  continue;
               if (r == Lead) {
                  Hide = j;
                  break;
               }
               r++;
            }
            if (Hide == RPS_NO_INDEX)
               return 0u;
         } else {
            return 0u;
         }

         for (j = NumNeg; j < Total; j++) {
            uint32_t Index;

            if (Used[j] == 0u)
               continue;
            if (Rank < Lead) {
               V[j] = T->DeltaPocS0[Lead - 1u - Rank] - DeltaRps;
               if (V[j] <= 0)
                  return 0u;
            } else if (j == Hide) {
               V[j] = -DeltaRps;
            } else {
               Index = Rank - Lead - (Hide != RPS_NO_INDEX ? 1u : 0u);
               if (Index >= T->NumPositivePics)
                  return 0u;
               V[j] = T->DeltaPocS1[Index] - DeltaRps;
               if (V[j] <= 0)
                  return 0u;
            }
            Fixed[j] = 1u;
            Rank++;
         }
      }
   } else {
      /* delta_rps 为正：目标正数项里小于 delta_rps 的来自负数槽，等于
       * delta_rps 的来自特殊项，大于 delta_rps 的来自正数槽。 */
      while (Lead < T->NumPositivePics && T->DeltaPocS1[Lead] < DeltaRps)
         Lead++;
      Special = (Lead < T->NumPositivePics &&
                 T->DeltaPocS1[Lead] == DeltaRps) ? 1u : 0u;
      if (Special != (Used[Total] != 0u ? 1u : 0u))
         return 0u;
      TailStart = Lead + Special;
      Tail = T->NumPositivePics - TailStart;

      /* 负数槽：前 Lead 个用于本帧的项按槽升序对应目标前段的倒序，其后可以有
       * 一个不产出的槽（取值 delta_rps 的相反数），再对目标负数项。 */
      {
         uint32_t Inc = 0u;
         uint32_t Hide = RPS_NO_INDEX;
         uint32_t Rank = 0u;
         uint32_t Index;

         for (j = 0u; j < NumNeg; j++) {
            if (Used[j] != 0u)
               Inc++;
         }
         if (Inc == Lead + T->NumNegativePics) {
            /* 没有不产出的槽。 */
         } else if (Inc == Lead + T->NumNegativePics + 1u) {
            uint32_t r = 0u;

            for (j = 0u; j < NumNeg; j++) {
               if (Used[j] == 0u)
                  continue;
               if (r == Lead) {
                  Hide = j;
                  break;
               }
               r++;
            }
            if (Hide == RPS_NO_INDEX)
               return 0u;
         } else {
            return 0u;
         }

         for (j = 0u; j < NumNeg; j++) {
            if (Used[j] == 0u)
               continue;
            if (Rank < Lead) {
               V[j] = T->DeltaPocS1[Lead - 1u - Rank] - DeltaRps;
               if (V[j] >= 0)
                  return 0u;
            } else if (j == Hide) {
               V[j] = -DeltaRps;
            } else {
               Index = Rank - Lead - (Hide != RPS_NO_INDEX ? 1u : 0u);
               if (Index >= T->NumNegativePics)
                  return 0u;
               V[j] = T->DeltaPocS0[Index] - DeltaRps;
               if (V[j] >= 0)
                  return 0u;
            }
            Fixed[j] = 1u;
            Rank++;
         }
      }

      /* 正数槽中用于本帧的项按槽升序对应目标正数尾段。 */
      k = 0u;
      for (j = NumNeg; j < Total; j++) {
         if (Used[j] == 0u)
            continue;
         if (k >= Tail)
            return 0u;
         V[j] = T->DeltaPocS1[TailStart + k] - DeltaRps;
         if (V[j] <= 0)
            return 0u;
         Fixed[j] = 1u;
         k++;
      }
      if (k != Tail)
         return 0u;
   }

   if (fill_run(V, Fixed, 0u, NumNeg, 0u) == 0u)
      return 0u;
   if (fill_run(V, Fixed, NumNeg, Total, 1u) == 0u)
      return 0u;
   return 1u;
}

/*
 * 反推被预测的集合 st[RefRpsIdx]。目标是 Target（还原本帧得到的集合）中"用于
 * 本帧"的子序列；Foll 项不参与对应，DPB 里缺失的 Foll 参考不影响反推。枚举
 * 负数槽的个数，每个个数都按上面确定的对应关系构造一组取值，再用 7.4.8 的算式
 * 推出整组集合，比较两边"用于本帧"的子序列；有一组相同即采用。
 */
static uint32_t
solve_predicted (const VCODEC_HEVC_RPS_SET *Target,
                 const VCODEC_HEVC_SLICE_SHORT_TERM_RPS *St,
                 VCODEC_HEVC_RPS_SET *Out)
{
   uint32_t Include[RPS_MAX_DELTAS];
   uint32_t Used[RPS_MAX_DELTAS];
   uint32_t Total = St->NumDeltaPocsOfRefRpsIdx;
   VCODEC_HEVC_RPS_SET Want;
   VCODEC_HEVC_RPS_SET Trial;
   VCODEC_HEVC_RPS_SET Got;
   int32_t  V[RPS_MAX_DELTAS];
   uint32_t NumNeg;
   uint32_t j;

   if (Total > RPS_ST_DELTAS)
      return 0u;
   if (St->DeltaRps == 0)
      return 0u;

   curr_subset(Target, &Want);
   for (j = 0u; j <= Total; j++) {
      Include[j] = (St->UsedByCurrPicFlag[j] != 0u ||
                    St->UseDeltaFlag[j] != 0u) ? 1u : 0u;
      Used[j] = St->UsedByCurrPicFlag[j] != 0u ? 1u : 0u;
   }

   for (NumNeg = 0u; NumNeg <= Total; NumNeg++) {
      if (solve_split(&Want, St, NumNeg, Used, V) == 0u)
         continue;

      predict_set(V, NumNeg, Include, Used, St, &Trial);
      curr_subset(&Trial, &Got);
      if (set_equal(&Got, &Want) == 0u)
         continue;

      memset(Out, 0, sizeof(*Out));
      Out->NumNegativePics = NumNeg;
      Out->NumPositivePics = Total - NumNeg;
      for (j = 0u; j < NumNeg; j++)
         Out->DeltaPocS0[j] = V[j];
      for (j = 0u; j < Total - NumNeg; j++)
         Out->DeltaPocS1[j] = V[NumNeg + j];
      return 1u;
   }
   return 0u;
}

/* RefPicList[Slot] 是否就是片头长期项所指的图：带 MSB 时按完整 POC 比，
 * 否则按 POC 低位比（H.265 8.3.2 由 PocLtCurr 定 RefPicSetLtCurr 的两种写法）。 */
static uint32_t
long_term_match (const DXVA_PicParams_HEVC *Pic, uint32_t Slot,
                 uint32_t MsbPresent, int64_t FullPoc, uint32_t Lsb,
                 uint32_t Mask)
{
   if (MsbPresent != 0u)
      return (int64_t)Pic->PicOrderCntValList[Slot] == FullPoc ? 1u : 0u;
   return ((uint32_t)Pic->PicOrderCntValList[Slot] & Mask) == Lsb ? 1u : 0u;
}

/*
 * 长期参考的一节。只写经 lt_idx_sps 引用的项：lt[k] 的 POC 低位与"用于本帧"
 * 按所配的长期参考；显式项由硬件自己解析，不写表。
 *
 * 配对：长期参考取 RefPicList 里 AssociatedFlag 为 1 的有效项；用于本帧的
 * 长期参考按 RefPicSetLtCurr 的次序排（规范 8.3.2 按片头的长期项次序给出）。
 * 片头的显式长期项带 poc_lsb_lt 与 used_by_curr_pic_lt_flag，用于本帧的是已知
 * 的锚点；经 lt_idx_sps 引用的项在 DXVA 里没有 used_by_curr_pic_lt_sps_flag，
 * 按 RefPicSetLtCurr 的次序与锚点之间的空隙确定用量：锚点要求的项按次序配给
 * 排在它前面的 lt_idx_sps 项，末尾剩余的按次序配给其后各项。配不上的拒绝。
 *
 * 锚点在 RefPicSetLtCurr 里的位置按 8.3.2 的 pocLt 找：
 * delta_poc_msb_present_flag 为 1 时 pocLt = PicOrderCntVal −
 * DeltaPocMsbCycleLt × MaxPicOrderCntLsb − (PicOrderCntVal & (MaxPicOrderCntLsb
 * − 1)) + PocLsbLt，与完整 POC 比较；为 0 时与 POC 低位比较。DeltaPocMsbCycleLt
 * 按 7.4.7.1 式 (7-52)：第 0 项与第 num_long_term_sps 项取本项的
 * delta_poc_msb_cycle_lt，其余各项再加上前一项的 DeltaPocMsbCycleLt。
 * 规范要求同低位的长期参考多于一个时带 MSB，因此按完整 POC 比较才能分开两者。
 *
 * 不用于本帧的项属于 RefPicSetLtFoll，8.3.2 允许它在 DPB 里不存在：显式的
 * 不用项不核对；不用的 lt_idx_sps 项写一个不在 RefPicSetLtCurr 的长期参考的
 * POC 低位，没有这样的长期参考时写 0，"用于本帧"都写 0。
 */
static uint32_t
long_term_write (const DXVA_PicParams_HEVC *Pic, const VCODEC_HEVC_SLICE *Slice,
                 uint16_t *Lsb, uint8_t *Used, VCODEC_HEVC_RPS *Info,
                 VCODEC_HEVC_ERROR *Err)
{
   const VCODEC_HEVC_SLICE_LONG_TERM_RPS *Lt = &Slice->LtRps;
   uint32_t PocBits = (uint32_t)Pic->log2_max_pic_order_cnt_lsb_minus4 + 4u;
   uint32_t Mask = (1u << PocBits) - 1u;
   int64_t  CurrPoc = Pic->CurrPicOrderCntVal;
   int64_t  CurrLsb = (int64_t)((uint32_t)Pic->CurrPicOrderCntVal & Mask);
   uint64_t Cycle = 0u;
   uint32_t RefPoc[RPS_REF_SLOTS];
   uint32_t RefSlot[RPS_REF_SLOTS];
   uint32_t RefCount = 0u;
   uint32_t CurrSlot[8];
   uint32_t CurrCount = 0u;
   uint32_t PairSlot[RPS_LT_ENTRIES];
   uint32_t SpsUsed[RPS_LT_ENTRIES];
   uint32_t Pending[RPS_LT_ENTRIES];
   uint8_t  Recorded[RPS_LT_ENTRIES];
   uint32_t PendingCount = 0u;
   uint32_t ExplicitUsed = 0u;
   uint32_t Cursor = 0u;
   uint32_t i;
   uint32_t j;

   if (Lt->Count == 0u || Lt->NumLongTermSps == 0u)
      return VCODEC_HEVC_OK;

   memset(PairSlot, 0, sizeof(PairSlot));
   memset(SpsUsed, 0, sizeof(SpsUsed));
   memset(Recorded, 0, sizeof(Recorded));

   for (i = 0u; i < RPS_REF_SLOTS; i++) {
      if (entry_valid(&Pic->RefPicList[i]) == 0u)
         continue;
      if (Pic->RefPicList[i].AssociatedFlag == 0u)
         continue;
      RefSlot[RefCount] = i;
      RefPoc[RefCount] = (uint32_t)Pic->PicOrderCntValList[i];
      RefCount++;
   }

   for (j = 0u; j < 8u; j++) {
      uint32_t Slot = Pic->RefPicSetLtCurr[j];
      uint32_t m;

      if (Slot == 0xFFu)
         continue;
      if (Slot >= RPS_REF_SLOTS ||
          entry_valid(&Pic->RefPicList[Slot]) == 0u ||
          Pic->RefPicList[Slot].AssociatedFlag == 0u)
         return reject(Err, VCODEC_HEVC_REJ_RPS_LT, "RefPicSetLtCurr", Slot);
      for (m = 0u; m < CurrCount; m++) {
         if (CurrSlot[m] == Slot)
            return reject(Err, VCODEC_HEVC_REJ_RPS_LT, "RefPicSetLtCurr", Slot);
      }
      CurrSlot[CurrCount++] = Slot;
   }

   for (i = Lt->NumLongTermSps; i < Lt->Count; i++) {
      if (Lt->UsedByCurrPicLtFlag[i] != 0u)
         ExplicitUsed++;
   }
   if (ExplicitUsed > CurrCount)
      return reject(Err, VCODEC_HEVC_REJ_RPS_LT, "RefPicSetLtCurr", CurrCount);
   if (CurrCount - ExplicitUsed > Lt->NumLongTermSps)
      return reject(Err, VCODEC_HEVC_REJ_RPS_LT, "num_long_term_sps",
                    Lt->NumLongTermSps);

   /*
    * 按片头的次序走一遍：用于本帧的显式项是锚点，它要求的 LtCurr 项与排在它
    * 前面的 lt_idx_sps 项按次序配对；不用的显式项不配对。结尾剩下的 LtCurr
    * 项配给其后剩下的 lt_idx_sps 项。DeltaPocMsbCycleLt 每项都按 (7-52) 累加，
    * 包括 lt_idx_sps 项，显式项的累加从第 num_long_term_sps 项重新起算。
    */
   for (i = 0u; i < Lt->Count; i++) {
      uint32_t Lsb;
      int64_t  FullPoc;
      uint32_t Match;
      uint32_t Take;

      if (i == 0u || i == Lt->NumLongTermSps)
         Cycle = Lt->DeltaPocMsbCycleLt[i];
      else
         Cycle += Lt->DeltaPocMsbCycleLt[i];

      if (i < Lt->NumLongTermSps) {
         if (PendingCount >= RPS_LT_ENTRIES)
            return reject(Err, VCODEC_HEVC_REJ_RPS_LT, "num_long_term_sps",
                          Lt->NumLongTermSps);
         Pending[PendingCount++] = i;
         continue;
      }
      if (Lt->UsedByCurrPicLtFlag[i] == 0u)
         continue;

      /* Cycle 不超过 32 × 2^32，乘 MaxPicOrderCntLsb（不超过 2^16）后仍在
       * int64 之内。 */
      Lsb = Lt->PocLsbLt[i] & Mask;
      FullPoc = CurrPoc - (int64_t)Cycle * ((int64_t)Mask + 1) - CurrLsb +
                (int64_t)Lsb;
      Match = Cursor;
      while (Match < CurrCount &&
             long_term_match(Pic, CurrSlot[Match],
                             Lt->DeltaPocMsbPresentFlag[i], FullPoc, Lsb,
                             Mask) == 0u)
         Match++;
      if (Match >= CurrCount)
         return reject(Err, VCODEC_HEVC_REJ_RPS_LT, "poc_lsb_lt", Lsb);
      Take = Match - Cursor;
      if (Take > PendingCount)
         return reject(Err, VCODEC_HEVC_REJ_RPS_LT, "RefPicSetLtCurr", Lsb);
      for (j = 0u; j < Take; j++) {
         SpsUsed[Pending[j]] = 1u;
         PairSlot[Pending[j]] = CurrSlot[Cursor + j];
      }
      for (j = Take; j < PendingCount; j++)
         SpsUsed[Pending[j]] = 0u;
      PendingCount = 0u;
      Cursor = Match + 1u;
   }

   if (CurrCount - Cursor > PendingCount)
      return reject(Err, VCODEC_HEVC_REJ_RPS_LT, "RefPicSetLtCurr", CurrCount);
   for (j = 0u; j < CurrCount - Cursor; j++) {
      SpsUsed[Pending[j]] = 1u;
      PairSlot[Pending[j]] = CurrSlot[Cursor + j];
   }
   for (j = CurrCount - Cursor; j < PendingCount; j++)
      SpsUsed[Pending[j]] = 0u;

   /* 每个 lt_idx_sps 项按配对结果写 lt[k]；同一 k 出现两次时必须一致。 */
   for (i = 0u; i < Lt->NumLongTermSps; i++) {
      uint32_t Slot;
      uint32_t Low;
      uint32_t UsedNow;
      uint32_t k = Lt->LtIdxSps[i];

      if (k >= (uint32_t)Pic->num_long_term_ref_pics_sps || k >= 32u)
         return reject(Err, VCODEC_HEVC_REJ_RPS_LT, "lt_idx_sps", k);

      if (SpsUsed[i] != 0u) {
         Slot = PairSlot[i];
         Low = (uint32_t)Pic->PicOrderCntValList[Slot] & Mask;
         UsedNow = 1u;
      } else {
         /* 不用于本帧（RefPicSetLtFoll），DPB 里可以没有；Found 停在
          * RPS_REF_SLOTS 时 POC 低位写 0。 */
         uint32_t Found = RPS_REF_SLOTS;

         for (j = 0u; j < RefCount; j++) {
            uint32_t Candidate = RefSlot[j];
            uint32_t InCurr = 0u;
            uint32_t m;

            for (m = 0u; m < CurrCount; m++) {
               if (CurrSlot[m] == Candidate)
                  InCurr = 1u;
            }
            if (InCurr == 0u) {
               Found = j;
               break;
            }
         }
         Low = Found != RPS_REF_SLOTS ? RefPoc[Found] & Mask : 0u;
         UsedNow = 0u;
      }

      if (Recorded[k] != 0u) {
         if (Lsb[k] != (uint16_t)Low || Used[k] != (uint8_t)UsedNow)
            return reject(Err, VCODEC_HEVC_REJ_RPS_LT, "lt_idx_sps", k);
         continue;
      }
      Lsb[k] = (uint16_t)Low;
      Used[k] = (uint8_t)UsedNow;
      Recorded[k] = 1u;
      Info->LtIndex[Info->LtWritten++] = k;
   }

   return VCODEC_HEVC_OK;
}

/* 把一项短期集合按 48 字节的布局写进位流。 */
static void
pack_set (VCODEC_BITS *Bits, const VCODEC_HEVC_RPS_SET *Set)
{
   uint32_t j;

   vcodec_bits_put(Bits, Set->NumNegativePics, 4u);
   vcodec_bits_put(Bits, Set->NumPositivePics, 4u);
   for (j = 0u; j < RPS_ST_DELTAS; j++) {
      if (j < Set->NumNegativePics) {
         vcodec_bits_put(Bits, (uint32_t)(uint16_t)Set->DeltaPocS0[j], 16u);
         vcodec_bits_put(Bits, Set->UsedByCurrPicS0[j] != 0u ? 1u : 0u, 1u);
      } else if (j < Set->NumNegativePics + Set->NumPositivePics) {
         uint32_t k = j - Set->NumNegativePics;

         vcodec_bits_put(Bits, (uint32_t)(uint16_t)Set->DeltaPocS1[k], 16u);
         vcodec_bits_put(Bits, Set->UsedByCurrPicS1[k] != 0u ? 1u : 0u, 1u);
      } else {
         vcodec_bits_put(Bits, 0u, 16u);
         vcodec_bits_put(Bits, 0u, 1u);
      }
   }
   vcodec_bits_align(Bits, 64u);
   vcodec_bits_put(Bits, 0u, 32u);
   vcodec_bits_put(Bits, 0u, 32u);
}

uint32_t
vcodec_hevc_rps_write (const DXVA_PicParams_HEVC *Pic,
                       const VCODEC_HEVC_SLICE *Slice,
                       uint8_t *Cpu, uint32_t Size,
                       VCODEC_HEVC_RPS *Out, VCODEC_HEVC_ERROR *Err)
{
   VCODEC_HEVC_RPS      Info;
   VCODEC_HEVC_RPS     *Rps;
   VCODEC_HEVC_RPS_SET  Set;
   VCODEC_HEVC_RPS_SET  WriteSet;
   VCODEC_BITS          Bits;
   uint16_t             Lsb[RPS_LT_ENTRIES];
   uint8_t              Used[RPS_LT_ENTRIES];
   uint32_t             StIndex = RPS_NO_INDEX;
   uint32_t             Ret;
   uint32_t             i;

   if (Err != NULL) {
      Err->Code  = VCODEC_HEVC_OK;
      Err->Field = NULL;
      Err->Value = 0;
   }

   if (Pic == NULL)
      return reject(Err, VCODEC_HEVC_REJ_PIC_NULL, "pic", 0u);
   if (Slice == NULL)
      return reject(Err, VCODEC_HEVC_REJ_SLICE_NULL, "slice", 0u);
   if (Cpu == NULL)
      return reject(Err, VCODEC_HEVC_REJ_PRIV_NULL, "rps.cpu", 0u);
   if (Size < VCODEC_HEVC_PRIV_RPS_SIZE)
      return reject(Err, VCODEC_HEVC_REJ_PRIV_SIZE, "rps.size", Size);
   /* 长期项按 POC 位数取低位；规范的上限是 12（7.4.3.2）。 */
   if (Pic->log2_max_pic_order_cnt_lsb_minus4 > 12u)
      return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX,
                    "log2_max_pic_order_cnt_lsb_minus4",
                    Pic->log2_max_pic_order_cnt_lsb_minus4);

   Rps = Out != NULL ? Out : &Info;
   memset(Rps, 0, sizeof(*Rps));
   memset(&WriteSet, 0, sizeof(WriteSet));
   memset(Lsb, 0, sizeof(Lsb));
   memset(Used, 0, sizeof(Used));
   Rps->StWritten = RPS_NO_INDEX;
   Rps->RefRpsIdx = RPS_NO_INDEX;

   /* IDR 的参考集全空（8.3.2），表全 0；不还原 RefPicList，主机留在列表里的
    * 项不影响这一帧。 */
   if (Slice->NalUnitType != RPS_NAL_IDR_W_RADL &&
       Slice->NalUnitType != RPS_NAL_IDR_N_LP) {
      Ret = vcodec_hevc_rps_current(Pic, &Set, Err);
      if (Ret != VCODEC_HEVC_OK)
         return Ret;
      Rps->Set = Set;

      if (Slice->ShortTermRefPicSetSpsFlag != 0u) {
         uint32_t Index = Slice->ShortTermRefPicSetIdx;

         if (Index >= RPS_ST_SETS)
            return reject(Err, VCODEC_HEVC_REJ_RPS, "short_term_ref_pic_set_idx",
                          Index);
         StIndex = Index;
         Rps->StWritten = Index;
         WriteSet = Set;
      } else if (Slice->StRps.Present != 0u &&
                 Slice->StRps.InterRefPicSetPredictionFlag != 0u) {
         uint32_t NumSets = Pic->num_short_term_ref_pic_sets;
         uint32_t RefRpsIdx;

         if (Slice->StRps.DeltaIdxMinus1 >= NumSets)
            return reject(Err, VCODEC_HEVC_REJ_SLICE_SYNTAX, "delta_idx_minus1",
                          Slice->StRps.DeltaIdxMinus1);
         RefRpsIdx = NumSets - (Slice->StRps.DeltaIdxMinus1 + 1u);
         Rps->RefRpsIdx = RefRpsIdx;
         if (RefRpsIdx >= RPS_ST_SETS)
            return reject(Err, VCODEC_HEVC_REJ_RPS, "delta_idx_minus1",
                          Slice->StRps.DeltaIdxMinus1);
         if (Slice->StRps.NumDeltaPocsOfRefRpsIdx > RPS_ST_DELTAS)
            return reject(Err, VCODEC_HEVC_REJ_RPS,
                          "ucNumDeltaPocsOfRefRpsIdx",
                          Slice->StRps.NumDeltaPocsOfRefRpsIdx);

         if (solve_predicted(&Set, &Slice->StRps, &WriteSet) == 0u)
            return reject(Err, VCODEC_HEVC_REJ_RPS, "st_ref_pic_set",
                          RefRpsIdx);
         StIndex = RefRpsIdx;
         Rps->StWritten = RefRpsIdx;
      }

      Ret = long_term_write(Pic, Slice, Lsb, Used, Rps, Err);
      if (Ret != VCODEC_HEVC_OK)
         return Ret;
   }

   memset(Cpu, 0, VCODEC_HEVC_PRIV_RPS_SIZE);
   vcodec_bits_init(&Bits, Cpu, VCODEC_HEVC_PRIV_RPS_SIZE);

   for (i = 0u; i < RPS_LT_ENTRIES; i++) {
      vcodec_bits_put(&Bits, Lsb[i], 16u);
      vcodec_bits_put(&Bits, Used[i] != 0u ? 1u : 0u, 1u);
      vcodec_bits_put(&Bits, 0u, 15u);
   }

   for (i = 0u; i < RPS_ST_SETS; i++) {
      if (i == StIndex)
         pack_set(&Bits, &WriteSet);
      else {
         VCODEC_HEVC_RPS_SET Empty;

         memset(&Empty, 0, sizeof(Empty));
         pack_set(&Bits, &Empty);
      }
   }

   if (Err != NULL) {
      Err->Code  = VCODEC_HEVC_OK;
      Err->Field = NULL;
      Err->Value = 0;
   }
   return VCODEC_HEVC_OK;
}
