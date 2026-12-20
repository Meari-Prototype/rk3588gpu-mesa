/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-H264

/*
 * H.264 的初始参考表与 RPS 段。
 *
 * 硬件不做参考表的排序，也不从码流里读出初始表：本模块按 H.264 8.2.4.2 的规则
 * 从 DXVA 的 RefFrameList、FrameNumList、FieldOrderCntList、UsedForReferenceFlags
 * 与 NonExistingFrameFlags 推出 P、B0、B1 三张初始参考表，再打包成 RPS 段。三张
 * 表都按完整的 32 项写，不按 num_ref_idx_active 截断：参考表的修改命令与有效个数
 * 由硬件从片头读，表里只放排序后的参考。
 *
 * 帧图：P 的短期参考按 PicNum 降序（PicNum 是 FrameNumWrap，即 FrameNum 大于当前
 * frame_num 时减去 MaxFrameNum），长期参考按 LongTermPicNum 升序。B 的 L0 先放
 * POC 不大于当前的短期参考（降序），再放 POC 大于当前的（升序），最后放长期参考；
 * L1 先放 POC 大于当前的（升序），再放不大于当前的（降序），最后放长期参考；L1 与
 * L0 逐项相同且项数大于 1 时交换 L1 的前两项。帧的 POC 取两场 POC 的较小值，只有
 * 一场是参考时取那一场。
 *
 * 场图：先排帧表（P 按 FrameNumWrap 降序，B 按帧的 POC 照上面的规则，长期参考按
 * LongTermFrameIdx 升序），再按 8.2.4.2.5 交替取场：从与当前场同奇偶的场开始，
 * 同奇偶与异奇偶交替；某一帧缺这个奇偶的场时跳过它，取帧表里下一个有这个奇偶的
 * 场；一侧取完后，另一侧剩下的场按帧表次序接上。长期参考另有自己的帧表，同样按
 * 这个规则取场，排在短期参考之后。B 场图的 L1 与 L0 相同且项数大于 1 时，交换
 * L1 的前两项（交换在取场之后进行，与 MPP 相同）。
 *
 * 三张表按 7 位一项打包：低 4 位是 DPB 下标，bit4 是有效位，bit5 是底场标志，
 * bit6 是层号（DXVA 没有 MVC 层号，写 0）。RPS 段另外打包 16 个 frame_num 折算值、
 * 16 位 0 与 16 位层号位图，整段按 128 位对齐。段的布局见 vcodec_layout.h。
 *
 * DXVA 的 RefFrameList 每项只有一个 AssociatedFlag，它标记整个参考帧是长期还是
 * 短期；标准 DXVA 结构表达不出一场长期、一场短期的参考帧，本模块把该帧的两个场
 * 都按同一个标记处理。场是否参与参考只由 UsedForReferenceFlags 的两位给出，与
 * MPP 的填法（h264d_fill.c 按 is_used 逐位置位）一致：两位都为 0 的项不参考，
 * 不进任何一张表。
 *
 * NonExistingFrameFlags 标出的是 frame_num 跳号时按 8.2.5.2 生成的 non-existing
 * 帧，它们标为"用作短期参考"。P 的帧表与场表（8.2.4.2.1、8.2.4.2.2）仍然收入
 * 这些帧，按它们的 FrameNumWrap 排序；B 的两张表（8.2.4.2.3、8.2.4.2.4）只在
 * pic_order_cnt_type 为 0 时不收入（这时它们没有推出的 POC），其余 POC 类型仍然
 * 按 POC 排序。RPS 段里 non-existing 帧的 frame_num 折算值与普通短期参考同一算式，
 * 写真实的 FrameNumWrap：写 0 会与 frame_num 为 0 的参考同号，硬件按 picNum 执行
 * 片头的修改命令时会选错。MPP 把 NonExistingFrameFlags 恒填 0，实际运行时这些帧
 * 走的也是普通短期参考的算式。
 */

#include <string.h>

#include <windows.h>
#include <dxva.h>

#include "vcodec_h264.h"
#include "vcodec_bits.h"

/* 帧表的候选最多 16 帧；场表最多 16 帧各两个场。 */
#define RPS_MAX_FRAMES 16u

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

static uint32_t
entry_present (const DXVA_PicParams_H264 *Pic, uint32_t Index)
{
   return Pic->RefFrameList[Index].bPicEntry != 0xFFu ? 1u : 0u;
}

static uint32_t
entry_long_term (const DXVA_PicParams_H264 *Pic, uint32_t Index)
{
   return Pic->RefFrameList[Index].AssociatedFlag != 0u ? 1u : 0u;
}

static uint32_t
entry_non_existing (const DXVA_PicParams_H264 *Pic, uint32_t Index)
{
   return (Pic->NonExistingFrameFlags >> Index) & 1u;
}

/* B 的两张表是否收入第 Index 项：pic_order_cnt_type 为 0 时不收 non-existing 帧
 * （8.2.4.2.3、8.2.4.2.4），其余 POC 类型都收。 */
static uint32_t
entry_in_b_lists (const DXVA_PicParams_H264 *Pic, uint32_t Index)
{
   if (Pic->pic_order_cnt_type == 0u && entry_non_existing(Pic, Index) != 0u)
      return 0u;
   return 1u;
}

/* 这一帧的哪些场参与参考：bit0 顶场、bit1 底场，取 UsedForReferenceFlags 的
 * 两位原值。 */
static uint32_t
entry_fields (const DXVA_PicParams_H264 *Pic, uint32_t Index)
{
   return (Pic->UsedForReferenceFlags >> (2u * Index)) & 3u;
}

/* 帧的 POC：两场都是参考时取较小值，只有一场时取那一场。 */
static int32_t
entry_frame_poc (const DXVA_PicParams_H264 *Pic, uint32_t Index)
{
   uint32_t Fields = entry_fields(Pic, Index);

   if (Fields == 1u)
      return Pic->FieldOrderCntList[Index][0];
   if (Fields == 2u)
      return Pic->FieldOrderCntList[Index][1];
   return Pic->FieldOrderCntList[Index][0] < Pic->FieldOrderCntList[Index][1]
             ? Pic->FieldOrderCntList[Index][0]
             : Pic->FieldOrderCntList[Index][1];
}

static int32_t
current_frame_poc (const DXVA_PicParams_H264 *Pic)
{
   return Pic->CurrFieldOrderCnt[0] < Pic->CurrFieldOrderCnt[1]
             ? Pic->CurrFieldOrderCnt[0]
             : Pic->CurrFieldOrderCnt[1];
}

/*
 * 第 Index 项写进 RPS 的 frame_num 折算值：空项写 0；长期参考写 LongTermFrameIdx
 * （DXVA 放在 FrameNumList）；短期参考（含 non-existing 帧）写 FrameNumWrap，即
 * FrameNum 大于当前 frame_num 时减去 MaxFrameNum（8.2.4.1）。
 */
static uint32_t
entry_frame_num_wrap (const DXVA_PicParams_H264 *Pic, uint32_t Index)
{
   uint32_t MaxFrameNum = 1u << (Pic->log2_max_frame_num_minus4 + 4u);

   if (entry_present(Pic, Index) == 0u)
      return 0u;
   if (entry_long_term(Pic, Index) != 0u)
      return Pic->FrameNumList[Index];
   if (Pic->FrameNumList[Index] > Pic->frame_num)
      return (uint32_t)Pic->FrameNumList[Index] - MaxFrameNum;
   return Pic->FrameNumList[Index];
}

/*
 * 按 Keys 对帧下标排序。Descending 非 0 时从大到小。插入排序在键相等时不移动，
 * 因此相等的项保持帧表里的原次序，结果与调用方的 DPB 次序一致。
 */
static void
sort_frames (uint32_t *Frames, uint32_t Count, const int32_t *Keys,
             uint32_t Descending)
{
   uint32_t i;

   for (i = 1u; i < Count; i++) {
      uint32_t Frame = Frames[i];
      int32_t  Key = Keys[Frame];
      uint32_t j = i;

      while (j > 0u) {
         int32_t Prev = Keys[Frames[j - 1u]];

         if (Descending != 0u ? Prev >= Key : Prev <= Key)
            break;
         Frames[j] = Frames[j - 1u];
         j--;
      }
      Frames[j] = Frame;
   }
}

static void
clear_list (VCODEC_H264_REF *List)
{
   uint32_t i;

   for (i = 0u; i < VCODEC_H264_REF_LIST_SIZE; i++) {
      List[i].Index = VCODEC_H264_REF_INVALID;
      List[i].Bottom = 0u;
   }
}

static void
append_frames (VCODEC_H264_REF *List, uint32_t *Count, const uint32_t *Frames,
              uint32_t FrameCount)
{
   uint32_t i;

   for (i = 0u; i < FrameCount && *Count < VCODEC_H264_REF_LIST_SIZE; i++) {
      List[*Count].Index = (uint8_t)Frames[i];
      List[*Count].Bottom = 0u;
      (*Count)++;
   }
}

static void
swap_first_two (VCODEC_H264_REF *L1, uint32_t Count1,
                const VCODEC_H264_REF *L0, uint32_t Count0);

/* 帧图 P：两场都是参考的帧（含 non-existing 帧），短期参考按 PicNum 降序，长期
 * 参考按 LongTermPicNum 升序（8.2.4.2.1）。 */
static void
build_frame_p (const DXVA_PicParams_H264 *Pic, VCODEC_H264_REF *List,
               uint32_t *Count)
{
   uint32_t Short[RPS_MAX_FRAMES], Long[RPS_MAX_FRAMES];
   uint32_t ShortCount = 0u, LongCount = 0u;
   int32_t  Keys[16];
   uint32_t i;

   for (i = 0u; i < 16u; i++) {
      if (entry_present(Pic, i) == 0u)
         continue;
      if (entry_fields(Pic, i) != 3u)
         continue;
      if (entry_long_term(Pic, i) != 0u)
         Long[LongCount++] = i;
      else
         Short[ShortCount++] = i;
   }

   for (i = 0u; i < ShortCount; i++)
      Keys[Short[i]] = (int32_t)entry_frame_num_wrap(Pic, Short[i]);
   sort_frames(Short, ShortCount, Keys, 1u);

   for (i = 0u; i < LongCount; i++)
      Keys[Long[i]] = (int32_t)Pic->FrameNumList[Long[i]];
   sort_frames(Long, LongCount, Keys, 0u);

   clear_list(List);
   *Count = 0u;
   append_frames(List, Count, Short, ShortCount);
   append_frames(List, Count, Long, LongCount);
}

/*
 * 帧图 B：L0 先放 POC 不大于当前的短期参考（降序），再放大于当前的（升序）；
 * L1 先放大于当前的（升序），再放不大于当前的（降序）；两者最后接长期参考。
 * POC 等于当前时归入前一组，与 MPP 相同。pic_order_cnt_type 为 0 时不收
 * non-existing 帧（8.2.4.2.3）。
 */
static void
build_frame_b (const DXVA_PicParams_H264 *Pic, VCODEC_H264_RPS_LISTS *Out)
{
   uint32_t Less[RPS_MAX_FRAMES], Greater[RPS_MAX_FRAMES];
   uint32_t Long[RPS_MAX_FRAMES];
   uint32_t LessCount = 0u, GreaterCount = 0u, LongCount = 0u, Count;
   int32_t  CurrPoc = current_frame_poc(Pic);
   int32_t  Keys[16];
   uint32_t i;

   for (i = 0u; i < 16u; i++) {
      if (entry_present(Pic, i) == 0u || entry_in_b_lists(Pic, i) == 0u)
         continue;
      if (entry_fields(Pic, i) != 3u)
         continue;
      if (entry_long_term(Pic, i) != 0u)
         Long[LongCount++] = i;
      else if (entry_frame_poc(Pic, i) <= CurrPoc)
         Less[LessCount++] = i;
      else
         Greater[GreaterCount++] = i;
   }

   for (i = 0u; i < LessCount; i++)
      Keys[Less[i]] = entry_frame_poc(Pic, Less[i]);
   sort_frames(Less, LessCount, Keys, 1u);

   for (i = 0u; i < GreaterCount; i++)
      Keys[Greater[i]] = entry_frame_poc(Pic, Greater[i]);
   sort_frames(Greater, GreaterCount, Keys, 0u);

   for (i = 0u; i < LongCount; i++)
      Keys[Long[i]] = (int32_t)Pic->FrameNumList[Long[i]];
   sort_frames(Long, LongCount, Keys, 0u);

   clear_list(Out->B0);
   Count = 0u;
   append_frames(Out->B0, &Count, Less, LessCount);
   append_frames(Out->B0, &Count, Greater, GreaterCount);
   append_frames(Out->B0, &Count, Long, LongCount);
   Out->CountB0 = Count;

   clear_list(Out->B1);
   Count = 0u;
   append_frames(Out->B1, &Count, Greater, GreaterCount);
   append_frames(Out->B1, &Count, Less, LessCount);
   append_frames(Out->B1, &Count, Long, LongCount);
   Out->CountB1 = Count;

   swap_first_two(Out->B1, Out->CountB1, Out->B0, Out->CountB0);
}

/*
 * 从有序帧表取场：Parity 是当前场的奇偶（0 顶场、1 底场），Fields 按下标给出
 * 每一帧哪些场是参考。返回取到的场数，最多 32。
 */
static uint32_t
build_field_part (const uint32_t *Frames, uint32_t FrameCount,
                  const uint32_t *Fields, uint32_t Parity,
                  VCODEC_H264_REF *List)
{
   uint32_t Cursor[2] = { 0u, 0u };
   uint32_t Count = 0u;

   while (Count < VCODEC_H264_REF_LIST_SIZE) {
      uint32_t i;
      uint32_t p = Parity;

      for (i = Cursor[p]; i < FrameCount; i++) {
         if ((Fields[Frames[i]] & (1u << p)) != 0u)
            break;
      }

      if (i < FrameCount) {
         List[Count].Index = (uint8_t)Frames[i];
         List[Count].Bottom = (uint8_t)p;
         Count++;
         Cursor[p] = i + 1u;
         Parity = 1u - Parity;
         continue;
      }

      /* 这一奇偶的场取完：另一奇偶剩下的场按帧表次序接上。 */
      p = 1u - Parity;
      for (i = Cursor[p]; i < FrameCount; i++) {
         if ((Fields[Frames[i]] & (1u << p)) != 0u) {
            List[Count].Index = (uint8_t)Frames[i];
            List[Count].Bottom = (uint8_t)p;
            Count++;
         }
      }
      break;
   }

   return Count;
}

/* L1 与 L0 逐项相同且项数大于 1 时，交换 L1 的前两项。 */
static void
swap_first_two (VCODEC_H264_REF *L1, uint32_t Count1,
                const VCODEC_H264_REF *L0, uint32_t Count0)
{
   VCODEC_H264_REF Temp;
   uint32_t        i;

   if (Count1 <= 1u || Count1 != Count0)
      return;
   for (i = 0u; i < Count1; i++) {
      if (L1[i].Index != L0[i].Index || L1[i].Bottom != L0[i].Bottom)
         return;
   }

   Temp = L1[0];
   L1[0] = L1[1];
   L1[1] = Temp;
}

/*
 * 场图：先排帧表，再按 8.2.4.2.5 交替取场。P 的帧表（8.2.4.2.2）收入有一场以上
 * 是参考的全部帧，含 non-existing 帧；B 的帧表（8.2.4.2.4）在 pic_order_cnt_type
 * 为 0 时不收 non-existing 帧，长期帧表也按同一规则分成 P 与 B 两份。
 */
static void
build_field_lists (const DXVA_PicParams_H264 *Pic, VCODEC_H264_RPS_LISTS *Out)
{
   uint32_t Fields[16];
   uint32_t ShortP[RPS_MAX_FRAMES], Short0[RPS_MAX_FRAMES],
            Short1[RPS_MAX_FRAMES];
   uint32_t LongP[RPS_MAX_FRAMES], LongB[RPS_MAX_FRAMES];
   uint32_t Less[RPS_MAX_FRAMES], Greater[RPS_MAX_FRAMES];
   uint32_t ShortPCount = 0u, Short0Count = 0u, Short1Count = 0u;
   uint32_t LessCount = 0u, GreaterCount = 0u;
   uint32_t LongPCount = 0u, LongBCount = 0u;
   uint32_t Parity = Pic->CurrPic.AssociatedFlag ? 1u : 0u;
   int32_t  CurrPoc = Pic->CurrFieldOrderCnt[Parity];
   int32_t  Keys[16];
   uint32_t Count;
   uint32_t i;

   memset(Fields, 0, sizeof(Fields));
   for (i = 0u; i < 16u; i++) {
      uint32_t InB;

      if (entry_present(Pic, i) == 0u)
         continue;
      Fields[i] = entry_fields(Pic, i);
      if (Fields[i] == 0u)
         continue;
      InB = entry_in_b_lists(Pic, i);
      if (entry_long_term(Pic, i) != 0u) {
         LongP[LongPCount++] = i;
         if (InB != 0u)
            LongB[LongBCount++] = i;
         continue;
      }
      ShortP[ShortPCount++] = i;
      if (InB == 0u)
         continue;
      if (entry_frame_poc(Pic, i) <= CurrPoc)
         Less[LessCount++] = i;
      else
         Greater[GreaterCount++] = i;
   }

   for (i = 0u; i < ShortPCount; i++)
      Keys[ShortP[i]] = (int32_t)entry_frame_num_wrap(Pic, ShortP[i]);
   sort_frames(ShortP, ShortPCount, Keys, 1u);

   for (i = 0u; i < LessCount; i++)
      Keys[Less[i]] = entry_frame_poc(Pic, Less[i]);
   sort_frames(Less, LessCount, Keys, 1u);

   for (i = 0u; i < GreaterCount; i++)
      Keys[Greater[i]] = entry_frame_poc(Pic, Greater[i]);
   sort_frames(Greater, GreaterCount, Keys, 0u);

   for (i = 0u; i < LongPCount; i++)
      Keys[LongP[i]] = (int32_t)Pic->FrameNumList[LongP[i]];
   sort_frames(LongP, LongPCount, Keys, 0u);
   sort_frames(LongB, LongBCount, Keys, 0u);

   /* P：短期帧表按 FrameNumWrap 降序，长期帧表按 LongTermFrameIdx 升序。 */
   clear_list(Out->P);
   Out->CountP = 0u;
   Count = build_field_part(ShortP, ShortPCount, Fields, Parity, Out->P);
   Count += build_field_part(LongP, LongPCount, Fields, Parity, Out->P + Count);
   Out->CountP = Count;

   /* B0：不大于当前 POC 的帧（降序）接大于的（升序）。 */
   for (i = 0u; i < LessCount; i++)
      Short0[i] = Less[i];
   for (i = 0u; i < GreaterCount; i++)
      Short0[LessCount + i] = Greater[i];
   Short0Count = LessCount + GreaterCount;

   /* B1：大于当前 POC 的帧（升序）接不大于的（降序）。 */
   for (i = 0u; i < GreaterCount; i++)
      Short1[i] = Greater[i];
   for (i = 0u; i < LessCount; i++)
      Short1[GreaterCount + i] = Less[i];
   Short1Count = GreaterCount + LessCount;

   clear_list(Out->B0);
   Out->CountB0 = 0u;
   Count = build_field_part(Short0, Short0Count, Fields, Parity, Out->B0);
   Count += build_field_part(LongB, LongBCount, Fields, Parity, Out->B0 + Count);
   Out->CountB0 = Count;

   clear_list(Out->B1);
   Out->CountB1 = 0u;
   Count = build_field_part(Short1, Short1Count, Fields, Parity, Out->B1);
   Count += build_field_part(LongB, LongBCount, Fields, Parity, Out->B1 + Count);
   Out->CountB1 = Count;

   swap_first_two(Out->B1, Out->CountB1, Out->B0, Out->CountB0);
}

uint32_t
vcodec_h264_rps_lists (const DXVA_PicParams_H264 *Pic,
                       VCODEC_H264_RPS_LISTS *Out, VCODEC_H264_ERROR *Err)
{
   if (Err != NULL) {
      Err->Code  = VCODEC_H264_OK;
      Err->Field = NULL;
      Err->Value = 0;
   }

   if (Pic == NULL)
      return reject(Err, VCODEC_H264_REJ_PIC_NULL, "pic", 0u);
   if (Out == NULL)
      return reject(Err, VCODEC_H264_REJ_PRIV_NULL, "rps.lists", 0u);

   memset(Out, 0, sizeof(*Out));
   clear_list(Out->P);
   clear_list(Out->B0);
   clear_list(Out->B1);

   if (Pic->field_pic_flag != 0u)
      build_field_lists(Pic, Out);
   else {
      build_frame_p(Pic, Out->P, &Out->CountP);
      build_frame_b(Pic, Out);
   }

   return VCODEC_H264_OK;
}

/* 一张表的 32 项按 7 位打包；不足的项写全 0（有效位为 0）。 */
static void
pack_list (VCODEC_BITS *Bits, const VCODEC_H264_REF *List, uint32_t Count)
{
   uint32_t i;

   for (i = 0u; i < VCODEC_H264_REF_LIST_SIZE; i++) {
      if (i < Count && List[i].Index < 16u) {
         vcodec_bits_put(Bits, (uint32_t)List[i].Index | 0x10u, 5u);
         vcodec_bits_put(Bits, List[i].Bottom != 0u ? 1u : 0u, 1u);
         vcodec_bits_put(Bits, 0u, 1u);
      } else {
         vcodec_bits_put(Bits, 0u, 5u);
         vcodec_bits_put(Bits, 0u, 1u);
         vcodec_bits_put(Bits, 0u, 1u);
      }
   }
}

uint32_t
vcodec_h264_rps_write (const DXVA_PicParams_H264 *Pic, uint8_t *Cpu,
                       uint32_t Size, VCODEC_H264_ERROR *Err)
{
   VCODEC_H264_RPS_LISTS Lists;
   VCODEC_BITS            Bits;
   uint32_t               Ret;
   uint32_t               i;

   if (Err != NULL) {
      Err->Code  = VCODEC_H264_OK;
      Err->Field = NULL;
      Err->Value = 0;
   }

   if (Pic == NULL)
      return reject(Err, VCODEC_H264_REJ_PIC_NULL, "pic", 0u);
   if (Cpu == NULL)
      return reject(Err, VCODEC_H264_REJ_PRIV_NULL, "rps.cpu", 0u);
   if (Size < VCODEC_LAYOUT_RPS_SIZE)
      return reject(Err, VCODEC_H264_REJ_PRIV_SIZE, "rps.size", Size);

   Ret = vcodec_h264_rps_lists(Pic, &Lists, Err);
   if (Ret != VCODEC_H264_OK)
      return Ret;

   memset(Cpu, 0, VCODEC_LAYOUT_RPS_SIZE);
   vcodec_bits_init(&Bits, Cpu, VCODEC_LAYOUT_RPS_SIZE);

   for (i = 0u; i < 16u; i++)
      vcodec_bits_put(&Bits, entry_frame_num_wrap(Pic, i), 16u);
   vcodec_bits_put(&Bits, 0u, 16u);  /* 固定 0 */
   vcodec_bits_put(&Bits, 0u, 16u);  /* 层号位图：DXVA 没有 MVC 层号 */

   pack_list(&Bits, Lists.P, Lists.CountP);
   pack_list(&Bits, Lists.B0, Lists.CountB0);
   pack_list(&Bits, Lists.B1, Lists.CountB1);

   /* 三张表之后补齐到 128 位，整份打包 128 字节。 */
   vcodec_bits_align(&Bits, 128u);

   return VCODEC_H264_OK;
}
