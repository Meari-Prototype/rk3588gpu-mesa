/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-H264、VID-ENC-HEVC、VID-ENC-JPEG

/*
 * VEPU580 编码写表的构建与本地核对。
 *
 * 可写区段表、地址表与核对规则都取自内核的共享头 driver/video_wtab.h：可写区段按
 * 格式各一张（H.264 是 RkgVidValidVepu580Writable，29 段、1341 个偏移；HEVC 是
 * RkgVidValidVepu580H265Writable，31 段、1419 个偏移），地址表是
 * RkgVidValidVepu580Address（基础段 24 个与 OSD 8 个，共 32 个，两种格式共用），
 * 核对是 RkgVidValidSubmit（单元 3，收格式号 0x100 与 0x101）。内核的提交入口用的
 * 是同一份，所以本地核对与内核的结论相同。本文件只把共享头的结果换成本库的出参：
 * 原因码与种类码两边同号（下方的编译期断言锁住），另按原因码补上字段名。
 *
 * 单元 3 的范围一步不会拒绝（偏移是 16 位），段外的偏移一律按"不在可写区段里"拒绝。
 * OSD 地址不用时按普通值 0 写，不带标志；地址表里的条目没标地址而值非 0 时，同样判
 * 两条地址范围。
 *
 * 两个单元的最后一步都是整表齐备：本单元（单元 3 按格式号）必需的可写寄存器每条都
 * 得在，缺一条按原因码 3 拒绝、字段名 entry.full_table、Reg 是首个缺的偏移。编码单
 * 元按每帧整表写入（控制段与基础段一份、调优段一份，合起来是 1341 条或 1419 条，
 * JPEG 是 184 条），所以产品路径的写表本来就是整表；只写一部分条目的写表会让单元
 * 按上一个作业留下的寄存器执行。
 *
 * 单元 6（VEPU121，JPEG 编码）与单元 3 走同一个 RkgVidValidSubmit，差别全在共享头
 * 的单元描述里：范围是 0x000～0x2DC 的 184 个偏移且全部可写（越界按 RANGE 拒绝，
 * 单元 3 没有这一步），只收格式号 0x402，条目上限 384，地址表 10 个（本库写到的只
 * 有输入三个平面与输出一处），逐条判定之后另核 0x19C、0x1A4、0x1AC、0x1B4 四个控
 * 制寄存器（不通过按 FORMAT 拒绝，字段名取共享头给出的那一个）。两个单元共用
 * VENC_WTAB_PRIV 与 venc_wtab_add 一组；_unit 一组按调用者给的单元号选表。
 */

#include <string.h>

#include "venc_wtab.h"
#include "video_wtab.h"

/* 本库对外的常量与共享头逐项同号：调用方与单测只认本库的名字，取值由这里锁住。 */
RKGPU_W_STATIC_ASSERT(VENC_WTAB_OK == RKG_VID_VALID_OK, "ok code matches video_wtab.h");
RKGPU_W_STATIC_ASSERT(VENC_WTAB_NO_ENTRY == RKG_VID_VALID_NO_ENTRY, "no-entry index matches video_wtab.h");
RKGPU_W_STATIC_ASSERT(VENC_WTAB_REJ_MAGIC == RKG_VID_REJ_MAGIC && VENC_WTAB_REJ_VERSION == RKG_VID_REJ_VERSION &&
                      VENC_WTAB_REJ_UNIT == RKG_VID_REJ_UNIT && VENC_WTAB_REJ_FORMAT == RKG_VID_REJ_FORMAT &&
                      VENC_WTAB_REJ_COUNT == RKG_VID_REJ_COUNT && VENC_WTAB_REJ_ALIGN == RKG_VID_REJ_ALIGN &&
                      VENC_WTAB_REJ_KERNEL == RKG_VID_REJ_KERNEL && VENC_WTAB_REJ_DUP == RKG_VID_REJ_DUP &&
                      VENC_WTAB_REJ_FLAGS == RKG_VID_REJ_FLAGS && VENC_WTAB_REJ_IOVA_HI == RKG_VID_REJ_IOVA_HI &&
                      VENC_WTAB_REJ_IOVA_RESV == RKG_VID_REJ_IOVA_RESV &&
                      VENC_WTAB_REJ_IOVA_MAP == RKG_VID_REJ_IOVA_MAP &&
                      VENC_WTAB_REJ_TOTAL == RKG_VID_REJ_TOTAL, "reason codes match video_wtab.h");
/* 单元 6 的范围一步用同一个 6 号：单元 3 不产生它，两个单元共用一个原因码数组。 */
RKGPU_W_STATIC_ASSERT(VENC_WTAB_REJ_RANGE == RKG_VID_REJ_RANGE, "the range code matches video_wtab.h");
RKGPU_W_STATIC_ASSERT(VENC_WTAB_KIND_NOT_WRITABLE == RKG_VID_KNOWN_NOT_WRITABLE &&
                      VENC_WTAB_KIND_NOT_ADDRESS == RKG_VID_KNOWN_NOT_ADDRESS, "kind codes match video_wtab.h");
RKGPU_W_STATIC_ASSERT(VENC_WTAB_IOVA_LIMIT == RKG_VID_VALID_IOVA_LIMIT, "address limit matches video_wtab.h");
/* HEVC 一张 1419 个偏移装得进 2048 条的条目上限：全覆盖时条目数是 16 位的 Count 装得下的值。 */
RKGPU_W_STATIC_ASSERT(RKG_VID_VALID_VEPU580_H265_WRITABLE_COUNT <= VENC_WTAB_MAX_ENTRIES,
                      "the HEVC writable table fits the 2048-entry limit");

/*
 * 按格式号选可写区段表：0x101 选 HEVC 一张，其余选 H.264 一张，与内核可写回调
 * （共享头的 RkgVidValidWrVepu580）同一选法。经 venc_wtab_check 进来的格式号在第 1 步
 * 已收窄到 0x100 与 0x101；查表的函数直接收调用方的格式号，对其它取值也按 H.264
 * 处理，与内核行为一致。
 */
static const RKG_VID_VALID_SEG *
writable_table (uint16_t Format, uint32_t *SegCount)
{
   if (Format == VENC_WTAB_FMT_H265E) {
      *SegCount = RKG_VID_VALID_VEPU580_H265_WRITABLE_SEGS;
      return RkgVidValidVepu580H265Writable;
   }
   *SegCount = RKG_VID_VALID_VEPU580_WRITABLE_SEGS;
   return RkgVidValidVepu580Writable;
}

/* 出错结果的初值：原因不在某一条条目上，字段名留空，调用方按原因码填写。 */
static void
error_init (VENC_WTAB_ERROR *Err)
{
   Err->Code = VENC_WTAB_OK;
   Err->Entry = VENC_WTAB_NO_ENTRY;
   Err->Entry2 = VENC_WTAB_NO_ENTRY;
   Err->Reg = 0u;
   Err->Value = 0u;
   Err->Kind = 0u;
   Err->Field = NULL;
}

void
venc_wtab_init (VENC_WTAB_PRIV *Priv, uint16_t Format)
{
   venc_wtab_init_unit(Priv, VENC_WTAB_UNIT_VEPU580, Format);
}

void
venc_wtab_init_unit (VENC_WTAB_PRIV *Priv, uint16_t Unit, uint16_t Format)
{
   if (Priv == NULL)
      return;

   memset(Priv, 0, sizeof(*Priv));
   Priv->Magic = RKG_VID_SUB_PRIV_MAGIC;
   Priv->Version = RKG_VID_SUB_PRIV_VERSION;
   Priv->Unit = Unit;
   Priv->Format = Format;
   Priv->Count = 0u;
   Priv->Flags = 0u;
}

/* 追加一条条目。表满时返回 COUNT，Err 给出字段名与条目数。 */
static uint32_t
add_entry (VENC_WTAB_PRIV *Priv, uint16_t Reg, uint16_t Flags,
           uint32_t Value, VENC_WTAB_ERROR *Err)
{
   VENC_WTAB_ERROR  R;
   RKG_VID_REG_ENTRY *E;

   error_init(&R);

   if (Priv == NULL) {
      R.Code = VENC_WTAB_REJ_MAGIC;
      R.Field = "priv";
      goto Done;
   }
   if (Priv->Count >= VENC_WTAB_MAX_ENTRIES) {
      R.Code = VENC_WTAB_REJ_COUNT;
      R.Value = Priv->Count;
      R.Field = "header.count";
      goto Done;
   }

   E = &Priv->Entry[Priv->Count];
   E->Reg = Reg;
   E->Flags = Flags;
   E->Value = Value;
   Priv->Count++;

Done:
   if (Err != NULL)
      *Err = R;
   return R.Code;
}

uint32_t
venc_wtab_add (VENC_WTAB_PRIV *Priv, uint16_t Reg, uint32_t Value,
               VENC_WTAB_ERROR *Err)
{
   return add_entry(Priv, Reg, 0u, Value, Err);
}

uint32_t
venc_wtab_add_addr (VENC_WTAB_PRIV *Priv, uint16_t Reg, uint32_t Iova,
                    VENC_WTAB_ERROR *Err)
{
   return add_entry(Priv, Reg, RKG_VID_REG_F_IOVA, Iova, Err);
}

void
venc_wtab_sort (VENC_WTAB_PRIV *Priv)
{
   uint32_t Count;
   uint32_t I;
   uint32_t J;

   if (Priv == NULL)
      return;

   Count = Priv->Count;
   if (Count > VENC_WTAB_MAX_ENTRIES)
      Count = VENC_WTAB_MAX_ENTRIES;

   /* 条目数不多（一帧约 1341 条），插入排序足够；相等的 Reg 不交换，重复条目
    * 的先后与追加时一致。 */
   for (I = 1u; I < Count; I++) {
      RKG_VID_REG_ENTRY Tmp = Priv->Entry[I];

      J = I;
      while (J > 0u && Priv->Entry[J - 1u].Reg > Tmp.Reg) {
         Priv->Entry[J] = Priv->Entry[J - 1u];
         J--;
      }
      Priv->Entry[J] = Tmp;
   }
}

/* 原因落在哪个字段：按原因码取。标志位一项看原因在头上还是在条目上。 */
static const char *
field_of (uint32_t Code, uint32_t Entry)
{
   switch (Code) {
   case VENC_WTAB_REJ_MAGIC:     return "header.magic";
   case VENC_WTAB_REJ_VERSION:   return "header.version";
   case VENC_WTAB_REJ_UNIT:      return "header.unit";
   case VENC_WTAB_REJ_FORMAT:    return "header.format";
   case VENC_WTAB_REJ_COUNT:     return "header.count";
   case VENC_WTAB_REJ_FLAGS:
      return (Entry == VENC_WTAB_NO_ENTRY) ? "header.flags" : "entry.flags";
   case VENC_WTAB_REJ_IOVA_HI:
   case VENC_WTAB_REJ_IOVA_RESV:
   case VENC_WTAB_REJ_IOVA_MAP:  return "entry.value";
   default:                      return "entry.reg";
   }
}

uint32_t
venc_wtab_check (const VENC_WTAB_PRIV *Priv, uint64_t ResvStart,
                 uint64_t ResvSize, VENC_WTAB_ERROR *Err)
{
   return venc_wtab_check_unit(Priv, VENC_WTAB_UNIT_VEPU580, ResvStart,
                               ResvSize, Err);
}

uint32_t
venc_wtab_check_unit (const VENC_WTAB_PRIV *Priv, uint32_t Unit,
                      uint64_t ResvStart, uint64_t ResvSize,
                      VENC_WTAB_ERROR *Err)
{
   VENC_WTAB_ERROR   R;
   RKG_VID_VALID_RES V;

   error_init(&R);

   /* 空指针按 magic 不合格处理，只为不让函数解引用空指针。 */
   if (Priv == NULL) {
      R.Code = VENC_WTAB_REJ_MAGIC;
      R.Field = "priv";
      goto Done;
   }

   /* 共享头按解码写表的头取头字段：两种写表的 16 字节头逐字段相同（venc_wtab.h 的
    * 偏移断言），条目数组另行传入，上限是本库的 2048 条（单元 6 由共享头收到
    * 384）。范围、格式、可写表、地址表与整表核对都按 Unit 选。 */
   if (RkgVidValidSubmit((const RKG_VID_SUB_PRIV *)(const void *)Priv, &Priv->Entry[0],
                         VENC_WTAB_MAX_ENTRIES, Unit, ResvStart, ResvSize,
                         &V) == RKG_VID_VALID_OK)
      goto Done;

   R.Code = V.Code;
   R.Entry = V.Entry;
   R.Entry2 = V.Entry2;
   R.Reg = V.Reg;
   R.Value = V.Value;
   R.Kind = V.Kind;
   /* 按单元的整表核对（单元 6 的四个控制寄存器）与整表齐备自己填字段名；其余原因
    * 按原因码取，格式号一项因此分两种：原因在头上时是 header.format，来自整表核对
    * 与整表齐备时是共享头给出的 entry.enc_format、entry.full_table 一类。 */
   R.Field = (V.Field != NULL) ? V.Field : field_of(V.Code, V.Entry);

Done:
   if (Err != NULL)
      *Err = R;
   return R.Code;
}

uint32_t
venc_wtab_finish (VENC_WTAB_PRIV *Priv, uint64_t ResvStart,
                  uint64_t ResvSize, VENC_WTAB_ERROR *Err)
{
   return venc_wtab_finish_unit(Priv, VENC_WTAB_UNIT_VEPU580, ResvStart,
                                ResvSize, Err);
}

uint32_t
venc_wtab_finish_unit (VENC_WTAB_PRIV *Priv, uint32_t Unit,
                       uint64_t ResvStart, uint64_t ResvSize,
                       VENC_WTAB_ERROR *Err)
{
   venc_wtab_sort(Priv);
   return venc_wtab_check_unit(Priv, Unit, ResvStart, ResvSize, Err);
}


uint32_t
venc_wtab_complete (const VENC_WTAB_PRIV *Priv, uint32_t *Missing)
{
   const RKG_VID_VALID_SEG *Table;
   uint32_t SegCount = 0u;
   uint32_t Next = 0u;
   uint32_t S;
   uint32_t Reg;

   if (Priv == NULL)
      return 0u;

   /* 条目已升序且都可写：按区段顺序逐个偏移对下去，对不上的第一个就是缺的。
    * 段表按头里的格式号选（H.264 与 HEVC 各一张）。 */
   Table = writable_table(Priv->Format, &SegCount);
   for (S = 0u; S < SegCount; S++) {
      for (Reg = Table[S].First; Reg <= Table[S].Last; Reg += 4u) {
         if (Next < Priv->Count && Priv->Entry[Next].Reg == Reg) {
            Next++;
            continue;
         }
         if (Missing != NULL)
            *Missing = Reg;
         return 0u;
      }
   }
   return 1u;
}

uint32_t
venc_wtab_segment_count (void)
{
   return RKG_VID_VALID_VEPU580_WRITABLE_SEGS;
}

uint32_t
venc_wtab_segment (uint32_t Index, uint16_t *First, uint16_t *Last)
{
   if (Index >= RKG_VID_VALID_VEPU580_WRITABLE_SEGS)
      return 0u;

   if (First != NULL)
      *First = RkgVidValidVepu580Writable[Index].First;
   if (Last != NULL)
      *Last = RkgVidValidVepu580Writable[Index].Last;
   return 1u;
}

uint32_t
venc_wtab_writable (uint32_t Reg)
{
   return RkgVidValidSegHas(RkgVidValidVepu580Writable,
                            RKG_VID_VALID_VEPU580_WRITABLE_SEGS, Reg);
}

uint32_t
venc_wtab_writable_count (void)
{
   return RkgVidValidSegCount(RkgVidValidVepu580Writable,
                              RKG_VID_VALID_VEPU580_WRITABLE_SEGS);
}

/* 按格式号的一组：0x101 选 HEVC 一张，其余选 H.264 一张（writable_table）。 */
uint32_t
venc_wtab_segment_count_fmt (uint16_t Format)
{
   uint32_t SegCount = 0u;

   (void)writable_table(Format, &SegCount);
   return SegCount;
}

uint32_t
venc_wtab_segment_fmt (uint16_t Format, uint32_t Index,
                       uint16_t *First, uint16_t *Last)
{
   const RKG_VID_VALID_SEG *Table;
   uint32_t SegCount = 0u;

   Table = writable_table(Format, &SegCount);
   if (Index >= SegCount)
      return 0u;

   if (First != NULL)
      *First = Table[Index].First;
   if (Last != NULL)
      *Last = Table[Index].Last;
   return 1u;
}

uint32_t
venc_wtab_writable_fmt (uint16_t Format, uint32_t Reg)
{
   const RKG_VID_VALID_SEG *Table;
   uint32_t SegCount = 0u;

   Table = writable_table(Format, &SegCount);
   return RkgVidValidSegHas(Table, SegCount, Reg);
}

uint32_t
venc_wtab_writable_count_fmt (uint16_t Format)
{
   const RKG_VID_VALID_SEG *Table;
   uint32_t SegCount = 0u;

   Table = writable_table(Format, &SegCount);
   return RkgVidValidSegCount(Table, SegCount);
}

uint32_t
venc_wtab_address_count (void)
{
   return RKG_VID_VALID_VEPU580_ADDRESS_COUNT;
}

uint32_t
venc_wtab_address (uint32_t Index)
{
   uint32_t S;
   uint32_t N;

   /* 地址表在共享头里是段表：逐段数过去，第 Index 个偏移落在哪一段就从该段取。 */
   for (S = 0u; S < RKG_VID_VALID_VEPU580_ADDR_SEGS; S++) {
      N = ((uint32_t)RkgVidValidVepu580Address[S].Last -
           (uint32_t)RkgVidValidVepu580Address[S].First) / 4u + 1u;
      if (Index < N)
         return (uint32_t)RkgVidValidVepu580Address[S].First + Index * 4u;
      Index -= N;
   }
   return 0u;
}

uint32_t
venc_wtab_is_address (uint32_t Reg)
{
   /* 共享头的地址表是段表，段内不对齐的偏移也落在段里；本函数只认表里的 4 字节偏移。
    * 核对时不对齐的条目在第 3 步就被拒绝，走不到地址表。 */
   if ((Reg & 3u) != 0u)
      return 0u;
   return RkgVidValidAddrVepu580(VENC_WTAB_FMT_H264E, Reg);
}


const char *
venc_wtab_reason_name (uint32_t Code)
{
   switch (Code) {
   case VENC_WTAB_REJ_MAGIC:     return "MAGIC";
   case VENC_WTAB_REJ_VERSION:   return "VERSION";
   case VENC_WTAB_REJ_UNIT:      return "UNIT";
   case VENC_WTAB_REJ_FORMAT:    return "FORMAT";
   case VENC_WTAB_REJ_COUNT:     return "COUNT";
   case VENC_WTAB_REJ_ALIGN:     return "ALIGN";
   case VENC_WTAB_REJ_RANGE:     return "RANGE";
   case VENC_WTAB_REJ_KERNEL:    return "KERNEL";
   case VENC_WTAB_REJ_DUP:       return "DUP";
   case VENC_WTAB_REJ_FLAGS:     return "FLAGS";
   case VENC_WTAB_REJ_IOVA_HI:   return "IOVA_HI";
   case VENC_WTAB_REJ_IOVA_RESV: return "IOVA_RESV";
   case VENC_WTAB_REJ_IOVA_MAP:  return "IOVA_MAP";
   default:                      return "?";
   }
}

const char *
venc_wtab_kind_name (uint32_t Kind)
{
   switch (Kind) {
   case VENC_WTAB_KIND_NOT_WRITABLE: return "not-writable";
   case VENC_WTAB_KIND_NOT_ADDRESS:  return "not-address";
   default:                          return "?";
   }
}
