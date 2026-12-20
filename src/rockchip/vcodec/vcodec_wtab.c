/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-COM

/*
 * 写表的构建与本地核对。核对不在本库另写一份：规则、判定顺序、可写表与地址表
 * 都取自内核的共享头 driver/video_wtab.h（RkgVidValidSubmit），内核的提交入口
 * 用的是同一份，所以本地核对与内核的结论相同。本文件只把共享头的结果换成本库
 * 的出参：原因码与种类码两边同号（下方的编译期断言锁住），另按原因码补上字段名。
 */

#include <string.h>

#include "vcodec_wtab.h"
#include "video_wtab.h"

/* 本库对外的常量与共享头逐项同号：调用方与单测只认本库的名字，取值由这里锁住。 */
RKGPU_W_STATIC_ASSERT(VCODEC_WTAB_OK == RKG_VID_VALID_OK, "ok code matches video_wtab.h");
RKGPU_W_STATIC_ASSERT(VCODEC_WTAB_NO_ENTRY == RKG_VID_VALID_NO_ENTRY, "no-entry index matches video_wtab.h");
RKGPU_W_STATIC_ASSERT(VCODEC_WTAB_UNIT_VDPU981 == RKG_VID_SUB_UNIT_VDPU981, "unit 2 matches the kernel header");
RKGPU_W_STATIC_ASSERT(VCODEC_WTAB_UNIT_VDPU121 == RKG_VID_SUB_UNIT_VDPU121, "unit 4 matches the kernel header");
RKGPU_W_STATIC_ASSERT(VCODEC_WTAB_UNIT_RKJPEGD == RKG_VID_SUB_UNIT_RKJPEGD, "unit 5 matches the kernel header");
RKGPU_W_STATIC_ASSERT(VCODEC_WTAB_FMT_HEVC == RKG_VID_SUB_FMT_HEVC, "HEVC format matches the kernel header");
RKGPU_W_STATIC_ASSERT(VCODEC_WTAB_FMT_VP9 == RKG_VID_SUB_FMT_VP9, "VP9 format matches the kernel header");
RKGPU_W_STATIC_ASSERT(VCODEC_WTAB_FMT_AV1 == RKG_VID_SUB_FMT_AV1, "AV1 format matches the kernel header");
RKGPU_W_STATIC_ASSERT(VCODEC_WTAB_FMT_MPEG4 == RKG_VID_SUB_FMT_MPEG4, "MPEG-4 format matches the kernel header");
RKGPU_W_STATIC_ASSERT(VCODEC_WTAB_FMT_H263 == RKG_VID_SUB_FMT_H263, "H.263 format matches the kernel header");
RKGPU_W_STATIC_ASSERT(VCODEC_WTAB_FMT_MPEG2 == RKG_VID_SUB_FMT_MPEG2, "MPEG-2 format matches the kernel header");
RKGPU_W_STATIC_ASSERT(VCODEC_WTAB_FMT_MPEG1 == RKG_VID_SUB_FMT_MPEG1, "MPEG-1 format matches the kernel header");
RKGPU_W_STATIC_ASSERT(VCODEC_WTAB_FMT_VP8 == RKG_VID_SUB_FMT_VP8, "VP8 format matches the kernel header");
RKGPU_W_STATIC_ASSERT(VCODEC_WTAB_FMT_JPEG == RKG_VID_SUB_FMT_JPEG, "JPEG format matches the kernel header");
RKGPU_W_STATIC_ASSERT(VCODEC_WTAB_REJ_MAGIC == RKG_VID_REJ_MAGIC && VCODEC_WTAB_REJ_VERSION == RKG_VID_REJ_VERSION &&
                      VCODEC_WTAB_REJ_UNIT == RKG_VID_REJ_UNIT && VCODEC_WTAB_REJ_FORMAT == RKG_VID_REJ_FORMAT &&
                      VCODEC_WTAB_REJ_COUNT == RKG_VID_REJ_COUNT && VCODEC_WTAB_REJ_ALIGN == RKG_VID_REJ_ALIGN &&
                      VCODEC_WTAB_REJ_RANGE == RKG_VID_REJ_RANGE && VCODEC_WTAB_REJ_KERNEL == RKG_VID_REJ_KERNEL &&
                      VCODEC_WTAB_REJ_DUP == RKG_VID_REJ_DUP && VCODEC_WTAB_REJ_FLAGS == RKG_VID_REJ_FLAGS &&
                      VCODEC_WTAB_REJ_IOVA_HI == RKG_VID_REJ_IOVA_HI &&
                      VCODEC_WTAB_REJ_IOVA_RESV == RKG_VID_REJ_IOVA_RESV &&
                      VCODEC_WTAB_REJ_IOVA_MAP == RKG_VID_REJ_IOVA_MAP &&
                      VCODEC_WTAB_REJ_TOTAL == RKG_VID_REJ_TOTAL, "reason codes match video_wtab.h");
RKGPU_W_STATIC_ASSERT(VCODEC_WTAB_KIND_PRODUCT_ID == RKG_VID_KNOWN_PRODUCT_ID &&
                      VCODEC_WTAB_KIND_START == RKG_VID_KNOWN_START &&
                      VCODEC_WTAB_KIND_SOFT_RESET == RKG_VID_KNOWN_SOFT_RESET &&
                      VCODEC_WTAB_KIND_INTERRUPT == RKG_VID_KNOWN_INTERRUPT &&
                      VCODEC_WTAB_KIND_WORK_COUNT == RKG_VID_KNOWN_WORK_COUNT &&
                      VCODEC_WTAB_KIND_PERF_SELECT == RKG_VID_KNOWN_PERF_SELECT &&
                      VCODEC_WTAB_KIND_NOT_WRITABLE == RKG_VID_KNOWN_NOT_WRITABLE &&
                      VCODEC_WTAB_KIND_NOT_ADDRESS == RKG_VID_KNOWN_NOT_ADDRESS &&
                      VCODEC_WTAB_KIND_COUNT == RKG_VID_KNOWN_COUNT, "kind codes match video_wtab.h");
RKGPU_W_STATIC_ASSERT(VCODEC_WTAB_IOVA_LIMIT == RKG_VID_VALID_IOVA_LIMIT, "address limit matches video_wtab.h");

/* 格式号 → 单元号：与内核共享头的各单元收的格式一致。表外的格式号按单元 1，
 * 共享头随后因格式号不符报 FORMAT，与 vcodec_wtab_check 把未知单元号取成 1
 * 是同一套做法。 */
static uint32_t
unit_of (uint16_t Format)
{
   switch (Format) {
   case VCODEC_WTAB_FMT_MPEG4:
   case VCODEC_WTAB_FMT_H263:
   case VCODEC_WTAB_FMT_MPEG2:
   case VCODEC_WTAB_FMT_MPEG1:
   case VCODEC_WTAB_FMT_VP8:
      return VCODEC_WTAB_UNIT_VDPU121;
   case VCODEC_WTAB_FMT_JPEG:
      return VCODEC_WTAB_UNIT_RKJPEGD;
   case VCODEC_WTAB_FMT_AV1:
      return VCODEC_WTAB_UNIT_VDPU981;
   default:
      return VCODEC_WTAB_UNIT_VDPU381;
   }
}

/* 出错结果的初值：原因不在某一条条目上，字段名留空，调用方按原因码填写。 */
static void
error_init (VCODEC_WTAB_ERROR *Err)
{
   Err->Code = VCODEC_WTAB_OK;
   Err->Entry = VCODEC_WTAB_NO_ENTRY;
   Err->Entry2 = VCODEC_WTAB_NO_ENTRY;
   Err->Reg = 0u;
   Err->Value = 0u;
   Err->Kind = 0u;
   Err->Field = NULL;
}

void
vcodec_wtab_init (RKG_VID_SUB_PRIV *Priv, uint16_t Format)
{
   if (Priv == NULL)
      return;

   memset(Priv, 0, sizeof(*Priv));
   Priv->Magic = RKG_VID_SUB_PRIV_MAGIC;
   Priv->Version = RKG_VID_SUB_PRIV_VERSION;
   Priv->Unit = unit_of(Format);
   Priv->Format = Format;
   Priv->Count = 0u;
   Priv->Flags = 0u;
}

uint32_t
vcodec_wtab_is_addr (uint16_t Format, uint16_t Reg)
{
   const RKG_VID_VALID_UNIT *U = RkgVidValidUnitOf(unit_of(Format));

   /* 共享头没有这个单元时没有地址表，按"不是地址寄存器"处理。 */
   return (U != NULL && U->Address != NULL) ? U->Address(Format, Reg) : 0u;
}

/* 追加一条条目。表满时返回 COUNT，Err 给出字段名与条目数。 */
static uint32_t
add_entry (RKG_VID_SUB_PRIV *Priv, uint16_t Reg, uint16_t Flags,
           uint32_t Value, VCODEC_WTAB_ERROR *Err)
{
   VCODEC_WTAB_ERROR  R;
   RKG_VID_REG_ENTRY *E;

   error_init(&R);

   if (Priv == NULL) {
      R.Code = VCODEC_WTAB_REJ_MAGIC;
      R.Field = "priv";
      goto Done;
   }
   if (Priv->Count >= RKG_VID_SUB_MAX_ENTRIES) {
      R.Code = VCODEC_WTAB_REJ_COUNT;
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
vcodec_wtab_add (RKG_VID_SUB_PRIV *Priv, uint16_t Reg, uint32_t Value,
                 VCODEC_WTAB_ERROR *Err)
{
   return add_entry(Priv, Reg, 0u, Value, Err);
}

uint32_t
vcodec_wtab_add_addr (RKG_VID_SUB_PRIV *Priv, uint16_t Reg, uint32_t Iova,
                      VCODEC_WTAB_ERROR *Err)
{
   return add_entry(Priv, Reg, RKG_VID_REG_F_IOVA, Iova, Err);
}

void
vcodec_wtab_sort (RKG_VID_SUB_PRIV *Priv)
{
   uint32_t Count;
   uint32_t I;
   uint32_t J;

   if (Priv == NULL)
      return;

   Count = Priv->Count;
   if (Count > RKG_VID_SUB_MAX_ENTRIES)
      Count = RKG_VID_SUB_MAX_ENTRIES;

   /* 条目数不多（一帧约 165 条），插入排序足够；相等的 Reg 不交换，重复条目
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

/*
 * 原因落在哪个字段：共享头填了字段名时用它（单元 4 的 0x0D4 格式一致核对是
 * "entry.dec_mode"，第 8 步整表齐备是 "entry.full_table"），没填时按原因码取。
 * 标志位一项看原因在头上还是在条目上。FORMAT 落在条目的寄存器上而共享头没填
 * 字段名时按 0x0D4 一项处理，其余是头上格式号与单元不符。
 */
static const char *
field_of (uint32_t Code, uint32_t Entry, uint32_t Reg)
{
   switch (Code) {
   case VCODEC_WTAB_REJ_MAGIC:     return "header.magic";
   case VCODEC_WTAB_REJ_VERSION:   return "header.version";
   case VCODEC_WTAB_REJ_UNIT:      return "header.unit";
   case VCODEC_WTAB_REJ_FORMAT:
      return (Reg != 0u) ? "entry.dec_mode" : "header.format";
   case VCODEC_WTAB_REJ_COUNT:     return "header.count";
   case VCODEC_WTAB_REJ_FLAGS:
      return (Entry == VCODEC_WTAB_NO_ENTRY) ? "header.flags" : "entry.flags";
   case VCODEC_WTAB_REJ_IOVA_HI:
   case VCODEC_WTAB_REJ_IOVA_RESV:
   case VCODEC_WTAB_REJ_IOVA_MAP:  return "entry.value";
   default:                        return "entry.reg";
   }
}

uint32_t
vcodec_wtab_check (const RKG_VID_SUB_PRIV *Priv, uint64_t ResvStart,
                   uint64_t ResvSize, VCODEC_WTAB_ERROR *Err)
{
   VCODEC_WTAB_ERROR R;
   RKG_VID_VALID_RES V;
   uint32_t          Unit;

   error_init(&R);

   /* 空指针按 magic 不合格处理，只为不让函数解引用空指针。 */
   if (Priv == NULL) {
      R.Code = VCODEC_WTAB_REJ_MAGIC;
      R.Field = "priv";
      goto Done;
   }

   /* 本库只出四个解码单元的写表，核对就按头里的单元选规则。头里写别的单元号
    * （含编码的单元 3 与单元 6）时取单元 1 作期望单元，共享头因单元号不等而报
    * UNIT。 */
   Unit = Priv->Unit;
   if (Unit != VCODEC_WTAB_UNIT_VDPU381 && Unit != VCODEC_WTAB_UNIT_VDPU981 &&
       Unit != VCODEC_WTAB_UNIT_VDPU121 && Unit != VCODEC_WTAB_UNIT_RKJPEGD)
      Unit = VCODEC_WTAB_UNIT_VDPU381;
   if (RkgVidValidSubmit(Priv, &Priv->Entry[0], RKG_VID_SUB_MAX_ENTRIES, Unit,
                         ResvStart, ResvSize, &V) == RKG_VID_VALID_OK)
      goto Done;

   R.Code = V.Code;
   R.Entry = V.Entry;
   R.Entry2 = V.Entry2;
   R.Reg = V.Reg;
   R.Value = V.Value;
   R.Kind = V.Kind;
   R.Field = (V.Field != NULL) ? V.Field : field_of(V.Code, V.Entry, V.Reg);

Done:
   if (Err != NULL)
      *Err = R;
   return R.Code;
}

uint32_t
vcodec_wtab_vdpu981_writable (const uint16_t **Regs)
{
   if (Regs != NULL)
      *Regs = RkgVidValidVdpu981Writable;
   return RKG_VID_VALID_VDPU981_WRITABLE_COUNT;
}

uint32_t
vcodec_wtab_finish (RKG_VID_SUB_PRIV *Priv, uint64_t ResvStart,
                    uint64_t ResvSize, VCODEC_WTAB_ERROR *Err)
{
   vcodec_wtab_sort(Priv);
   return vcodec_wtab_check(Priv, ResvStart, ResvSize, Err);
}

const char *
vcodec_wtab_reason_name (uint32_t Code)
{
   switch (Code) {
   case VCODEC_WTAB_REJ_MAGIC:     return "MAGIC";
   case VCODEC_WTAB_REJ_VERSION:   return "VERSION";
   case VCODEC_WTAB_REJ_UNIT:      return "UNIT";
   case VCODEC_WTAB_REJ_FORMAT:    return "FORMAT";
   case VCODEC_WTAB_REJ_COUNT:     return "COUNT";
   case VCODEC_WTAB_REJ_ALIGN:     return "ALIGN";
   case VCODEC_WTAB_REJ_RANGE:     return "RANGE";
   case VCODEC_WTAB_REJ_KERNEL:    return "KERNEL";
   case VCODEC_WTAB_REJ_DUP:       return "DUP";
   case VCODEC_WTAB_REJ_FLAGS:     return "FLAGS";
   case VCODEC_WTAB_REJ_IOVA_HI:   return "IOVA_HI";
   case VCODEC_WTAB_REJ_IOVA_RESV: return "IOVA_RESV";
   case VCODEC_WTAB_REJ_IOVA_MAP:  return "IOVA_MAP";
   default:                        return "?";
   }
}

const char *
vcodec_wtab_kind_name (uint32_t Kind)
{
   return RkgVidValidKnownName(Kind);
}
