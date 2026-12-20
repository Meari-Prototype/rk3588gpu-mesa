/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 写表构建与本地核对（vcodec_wtab.c）的主机单测。
 *
 * 核对三件事：
 *   - 头的初始化与条目追加：magic、版本、单元、格式、条目数、标志，普通值与
 *     地址值的 bit0。
 *   - 排序：按 Reg 升序输出，值与标志跟着走。
 *   - 核对：用 rk3588gpu-win/docs/video/engine/validation/reference.md 第 4 节的输入逐个核对
 *     原因码、条目下标与出参的字段名、取值；边界地址与开发板实测的产品号也
 *     在表里。格式号 0（HEVC）、1（H.264）与 2（VP9）收，3、4 与 0xFFFF 按
 *     原因码 3 拒绝，出参给出该号。
 *   - 单元 2（VDPU981）按另一套规则核对：可写表 218 条逐条输入，表外的高半
 *     寄存器与未具名偏移、越界与不对齐的偏移、单元与格式号不符的表逐个核对
 *     原因码。
 *   - 单元 1 的可写表是白名单：每段的首末放行、段前段后拒绝；地址表按格式取，
 *     地址表里没标地址而值非 0 的条目同样判地址范围（规则取自内核共享头
 *     driver/video_wtab.h）。
 *   - 整表齐备（共享头第 8 步）：单元 1、2 的写表缺必需的可写寄存器时按
 *     FORMAT 拒绝、字段 entry.full_table。要求"通过"的用例都以整表为底，只改
 *     要测的那几条；要求"拒绝"的用例在更早的一步就被拒，仍用短表。
 *   - 单元 4（VDPU121）与单元 5（rkjpegd）的格式号到单元映射、共享头地址表的
 *     判定、单元 5 的手写整表；单元 4 的 0x0D4 整表核对在 vcodec_vdpu121_test.c
 *     的映像发出组里。
 * 文档：VID-REG-COM
 */

#include <stdio.h>
#include <string.h>

#include "vcodec_wtab.h"

/* 大部分用例不关心表满时的出参，统一传 NULL。 */
#define ADD(Priv, Reg, Value)         vcodec_wtab_add((Priv), (Reg), (Value), NULL)
#define ADD_ADDR(Priv, Reg, Iova)     vcodec_wtab_add_addr((Priv), (Reg), (Iova), NULL)

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

#define RESV_START  0x200000ull
#define RESV_SIZE   0x10000000ull      /* [0x200000, 0x10200000) */

/* 一张空表：头合法，条目数 0。 */
static RKG_VID_SUB_PRIV
empty_table (void)
{
   RKG_VID_SUB_PRIV P;

   vcodec_wtab_init(&P, RKG_VID_SUB_FMT_H264);
   return P;
}

/* 单元 2（VDPU981）的空表：格式号 17。 */
static RKG_VID_SUB_PRIV
av1_table (void)
{
   RKG_VID_SUB_PRIV P;

   vcodec_wtab_init(&P, VCODEC_WTAB_FMT_AV1);
   return P;
}

/* 第 4 节的“合法写表”：三条，无预留区时通过。 */
static RKG_VID_SUB_PRIV
valid_three (void)
{
   RKG_VID_SUB_PRIV P = empty_table();

   CHECK(ADD(&P, 0x020u, 0x00000100u) == VCODEC_WTAB_OK,
         "add 0x020 failed");
   CHECK(ADD_ADDR(&P, 0x200u, 0x004BF000u) == VCODEC_WTAB_OK,
         "add 0x200 failed");
   CHECK(ADD(&P, 0x400u, 0u) == VCODEC_WTAB_OK,
         "add 0x400 failed");
   return P;
}

/* 单元 1（VDPU381）可写表的 7 段，与内核共享头的 RkgVidValidVdpu381Writable
 * 逐段相同（偏移取自厂商的作业寄存器表）。共享头第 8 步（整表齐备）要求写表
 * 含这 7 段的全部偏移，只有 0x318、0x31C（reg198、199）可缺：MPP 的寄存器组里
 * 没有它们，用户态库从不写。0x2D0（reg180）只在 0x030 的 bit8 为 1 时必需。 */
static const struct {
   uint16_t First;
   uint16_t Last;
} unit1_segs[] = {
   { 0x020u, 0x024u }, { 0x030u, 0x080u }, { 0x100u, 0x1C0u },
   { 0x200u, 0x330u }, { 0x400u, 0x418u }, { 0x420u, 0x420u },
   { 0x434u, 0x454u },
};

/* 单元 1 的整表：7 段里除 0x318、0x31C 之外的每个偏移各一条，值 0、不标地址，
 * 共 164 条（含 0x2D0）。值全 0 时 0x030 的 bit8 为 0，整表齐备不要求 0x2D0，
 * 多写这一条照样通过。"通过"的用例以它为底，用 set_entry 改要测的那几条：
 * 少于整表的写表在第 8 步被拒，与要测的规则无关。 */
static RKG_VID_SUB_PRIV
full_table (uint16_t Format)
{
   RKG_VID_SUB_PRIV P;
   uint32_t         S, Off;

   vcodec_wtab_init(&P, Format);
   for (S = 0u; S < sizeof(unit1_segs) / sizeof(unit1_segs[0]); S++) {
      for (Off = unit1_segs[S].First; Off <= unit1_segs[S].Last; Off += 4u) {
         if (Off == 0x318u || Off == 0x31Cu)
            continue;
         CHECK(ADD(&P, (uint16_t)Off, 0u) == VCODEC_WTAB_OK,
               "full table: add 0x%x failed", Off);
      }
   }
   CHECK(P.Count == 164u, "full table count %u", P.Count);
   return P;
}

/* 单元 2（VDPU981）的整表：库给出的可写表 218 条（第 8 步的必需集合就是这张
 * 表），值 0、不标地址。 */
static RKG_VID_SUB_PRIV
full_av1_table (void)
{
   RKG_VID_SUB_PRIV P;
   const uint16_t  *Regs = NULL;
   uint32_t         I, N;

   vcodec_wtab_init(&P, VCODEC_WTAB_FMT_AV1);
   N = vcodec_wtab_vdpu981_writable(&Regs);
   for (I = 0u; Regs != NULL && I < N; I++)
      CHECK(ADD(&P, Regs[I], 0u) == VCODEC_WTAB_OK,
            "full AV1 table: add 0x%x failed", Regs[I]);
   CHECK(P.Count == 218u, "full AV1 table count %u", P.Count);
   return P;
}

/* 改写表里 Reg 那一条的值与标志（Flags 取 0 或 RKG_VID_REG_F_IOVA）；表里没有
 * 这一条时记一次失败。 */
static void
set_entry (RKG_VID_SUB_PRIV *P, uint16_t Reg, uint32_t Value, uint16_t Flags)
{
   uint32_t I;

   for (I = 0u; I < P->Count; I++) {
      if (P->Entry[I].Reg == Reg) {
         P->Entry[I].Value = Value;
         P->Entry[I].Flags = Flags;
         return;
      }
   }
   CHECK(0, "set_entry: 0x%x is not in the table", Reg);
}

/* 从写表里去掉 Reg 那一条，其后的条目前移；表里没有这一条时记一次失败。 */
static void
drop_entry (RKG_VID_SUB_PRIV *P, uint16_t Reg)
{
   uint32_t I;

   for (I = 0u; I < P->Count; I++) {
      if (P->Entry[I].Reg == Reg) {
         memmove(&P->Entry[I], &P->Entry[I + 1u],
                 (P->Count - I - 1u) * sizeof(P->Entry[0]));
         P->Count--;
         memset(&P->Entry[P->Count], 0, sizeof(P->Entry[0]));
         return;
      }
   }
   CHECK(0, "drop_entry: 0x%x is not in the table", Reg);
}

/* 第 4 节"合法写表"的三条取值写进 H.264 的整表。 */
static RKG_VID_SUB_PRIV
valid_full (void)
{
   RKG_VID_SUB_PRIV P = full_table(RKG_VID_SUB_FMT_H264);

   set_entry(&P, 0x020u, 0x00000100u, 0u);
   set_entry(&P, 0x200u, 0x004BF000u, RKG_VID_REG_F_IOVA);
   set_entry(&P, 0x400u, 0u, 0u);
   return P;
}

/* 核对一张表，要求通过。 */
static void
expect_ok (const char *Name, RKG_VID_SUB_PRIV *P, uint64_t Start,
           uint64_t Size)
{
   VCODEC_WTAB_ERROR E;

   CHECK(vcodec_wtab_finish(P, Start, Size, &E) == VCODEC_WTAB_OK,
         "%s: expected pass, got %s", Name, vcodec_wtab_reason_name(E.Code));
   CHECK(E.Code == VCODEC_WTAB_OK, "%s: out code %s", Name,
         vcodec_wtab_reason_name(E.Code));
}

/* 核对一张表，要求命中指定的原因与出参。 */
static void
expect_reject (const char *Name, RKG_VID_SUB_PRIV *P, uint64_t Start,
               uint64_t Size, uint32_t Code, uint32_t Entry, uint32_t Reg,
               uint32_t Value, uint32_t Kind, const char *Field)
{
   VCODEC_WTAB_ERROR E;
   uint32_t          Got;

   Got = vcodec_wtab_finish(P, Start, Size, &E);
   CHECK(Got == Code, "%s: code %u (%s), expected %u (%s)", Name, Got,
         vcodec_wtab_reason_name(Got), Code, vcodec_wtab_reason_name(Code));
   CHECK(E.Code == Code, "%s: out code %u, expected %u", Name, E.Code, Code);
   CHECK(E.Entry == Entry, "%s: entry %u, expected %u", Name, E.Entry, Entry);
   CHECK(E.Reg == Reg, "%s: reg 0x%x, expected 0x%x", Name, E.Reg, Reg);
   CHECK(E.Value == Value, "%s: value 0x%x, expected 0x%x", Name, E.Value,
         Value);
   CHECK(E.Kind == Kind, "%s: kind %u, expected %u", Name, E.Kind, Kind);
   CHECK(E.Field != NULL && Field != NULL && strcmp(E.Field, Field) == 0,
         "%s: field '%s', expected '%s'", Name,
         E.Field != NULL ? E.Field : "(null)", Field != NULL ? Field : "(null)");

   /* 重复条目的第二个下标只在 DUP 时有意义；其它原因应停在 NO_ENTRY。 */
   if (Code != VCODEC_WTAB_REJ_DUP)
      CHECK(E.Entry2 == VCODEC_WTAB_NO_ENTRY, "%s: entry2 %u, expected 0x%x",
            Name, E.Entry2, VCODEC_WTAB_NO_ENTRY);
}

static void
test_init_and_add (void)
{
   RKG_VID_SUB_PRIV P = empty_table();

   CHECK(sizeof(RKG_VID_SUB_PRIV) == RKG_VID_SUB_PRIV_SIZE,
         "table size %u, expected %u", (unsigned)sizeof(RKG_VID_SUB_PRIV),
         (unsigned)RKG_VID_SUB_PRIV_SIZE);
   CHECK(P.Magic == RKG_VID_SUB_PRIV_MAGIC, "magic 0x%x", P.Magic);
   CHECK(P.Version == RKG_VID_SUB_PRIV_VERSION, "version %u", P.Version);
   CHECK(P.Unit == RKG_VID_SUB_UNIT_VDPU381, "unit %u", P.Unit);
   CHECK(P.Format == RKG_VID_SUB_FMT_H264, "format %u", P.Format);
   CHECK(P.Count == 0u, "count %u", P.Count);
   CHECK(P.Flags == 0u, "flags 0x%x", P.Flags);
   CHECK(P.Entry[0].Reg == 0u && P.Entry[0].Flags == 0u &&
         P.Entry[0].Value == 0u, "unused entries are not cleared");

   CHECK(ADD(&P, 0x020u, 0x11223344u) == VCODEC_WTAB_OK,
         "add normal failed");
   CHECK(P.Count == 1u, "count %u after normal add", P.Count);
   CHECK(P.Entry[0].Reg == 0x020u, "reg 0x%x", P.Entry[0].Reg);
   CHECK(P.Entry[0].Flags == 0u, "normal entry flags 0x%x",
         P.Entry[0].Flags);
   CHECK(P.Entry[0].Value == 0x11223344u, "value 0x%x", P.Entry[0].Value);

   CHECK(ADD_ADDR(&P, 0x200u, 0x004BF000u) == VCODEC_WTAB_OK,
         "add address failed");
   CHECK(P.Count == 2u, "count %u after address add", P.Count);
   CHECK(P.Entry[1].Reg == 0x200u, "reg 0x%x", P.Entry[1].Reg);
   CHECK(P.Entry[1].Flags == RKG_VID_REG_F_IOVA, "address flags 0x%x",
         P.Entry[1].Flags);
   CHECK(P.Entry[1].Value == 0x004BF000u, "value 0x%x", P.Entry[1].Value);

   /* 值为 0 的地址条目：0x164（reg89）可写，但不在 H.264 的地址表
    * （厂商 trans_tbl_h264d）里，标了地址就按 not-address 拒绝；地址表里的
    * 0x200 写 0 能通过（第 3 行）。 */
   {
      RKG_VID_SUB_PRIV Z = empty_table();

      CHECK(ADD_ADDR(&Z, 0x164u, 0u) == VCODEC_WTAB_OK,
            "add zero address failed");
      expect_reject("zero address", &Z, RESV_START, RESV_SIZE,
                    VCODEC_WTAB_REJ_KERNEL, 0u, 0x164u, 0u,
                    VCODEC_WTAB_KIND_NOT_ADDRESS, "entry.reg");

      Z = full_table(RKG_VID_SUB_FMT_H264);
      set_entry(&Z, 0x200u, 0u, RKG_VID_REG_F_IOVA);
      expect_ok("zero address in the address table", &Z, RESV_START,
                RESV_SIZE);
   }
}

static void
test_add_full (void)
{
   RKG_VID_SUB_PRIV P = empty_table();
   uint32_t         I;

   for (I = 0u; I < RKG_VID_SUB_MAX_ENTRIES; I++)
      CHECK(ADD(&P, (uint16_t)(0x200u + I * 4u), I) ==
            VCODEC_WTAB_OK, "add entry %u failed", I);
   CHECK(P.Count == RKG_VID_SUB_MAX_ENTRIES, "count %u", P.Count);

   {
      VCODEC_WTAB_ERROR E;

      CHECK(vcodec_wtab_add(&P, 0x020u, 0u, &E) == VCODEC_WTAB_REJ_COUNT,
            "overflow add did not return COUNT");
      CHECK(E.Field != NULL && strcmp(E.Field, "header.count") == 0,
            "overflow field '%s'", E.Field != NULL ? E.Field : "(null)");
      CHECK(E.Value == RKG_VID_SUB_MAX_ENTRIES, "overflow value %u",
            E.Value);
   }
   CHECK(P.Count == RKG_VID_SUB_MAX_ENTRIES, "count grew past the limit: %u",
         P.Count);
}

static void
test_sort (void)
{
   RKG_VID_SUB_PRIV P = empty_table();

   CHECK(ADD(&P, 0x040u, 0x44444444u) == VCODEC_WTAB_OK, "add");
   CHECK(ADD_ADDR(&P, 0x010u, 0x00100000u) == VCODEC_WTAB_OK,
         "add");
   CHECK(ADD(&P, 0x030u, 0x33333333u) == VCODEC_WTAB_OK, "add");
   CHECK(ADD_ADDR(&P, 0x020u, 0x00180000u) == VCODEC_WTAB_OK,
         "add");

   vcodec_wtab_sort(&P);

   CHECK(P.Entry[0].Reg == 0x010u && P.Entry[0].Value == 0x00100000u &&
         P.Entry[0].Flags == RKG_VID_REG_F_IOVA,
         "entry 0 is 0x%x/0x%x/0x%x", P.Entry[0].Reg, P.Entry[0].Value,
         P.Entry[0].Flags);
   CHECK(P.Entry[1].Reg == 0x020u && P.Entry[1].Value == 0x00180000u &&
         P.Entry[1].Flags == RKG_VID_REG_F_IOVA,
         "entry 1 is 0x%x/0x%x/0x%x", P.Entry[1].Reg, P.Entry[1].Value,
         P.Entry[1].Flags);
   CHECK(P.Entry[2].Reg == 0x030u && P.Entry[2].Value == 0x33333333u &&
         P.Entry[2].Flags == 0u,
         "entry 2 is 0x%x/0x%x/0x%x", P.Entry[2].Reg, P.Entry[2].Value,
         P.Entry[2].Flags);
   CHECK(P.Entry[3].Reg == 0x040u && P.Entry[3].Value == 0x44444444u &&
         P.Entry[3].Flags == 0u,
         "entry 3 is 0x%x/0x%x/0x%x", P.Entry[3].Reg, P.Entry[3].Value,
         P.Entry[3].Flags);

   /* 排好之后条目按升序。核对按排好的次序报第一条：0x010（reg4）不在单元 1 的
    * 可写表里，按 not-writable 拒绝。 */
   expect_reject("sorted", &P, RESV_START, RESV_SIZE, VCODEC_WTAB_REJ_KERNEL,
                 0u, 0x010u, 0x00100000u, VCODEC_WTAB_KIND_NOT_WRITABLE,
                 "entry.reg");
   for (uint32_t I = 1u; I < P.Count; I++)
      CHECK(P.Entry[I - 1u].Reg < P.Entry[I].Reg, "entry %u not ascending",
            I);
}

static void
test_pass_cases (void)
{
   RKG_VID_SUB_PRIV P;

   P = valid_full();
   expect_ok("legal table without reservation", &P, 0u, 0u);

   /* 空写表在第 2 步按条目数 0 拒绝：命令缓冲非 0 而写表为空时，单元会按上一个
    * 作业留下的寄存器执行。 */
   P = empty_table();
   expect_reject("empty table with reservation", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_COUNT, VCODEC_WTAB_NO_ENTRY, 0u, 0u, 0u,
                 "header.count");

   P = full_table(RKG_VID_SUB_FMT_H264);
   set_entry(&P, 0x200u, 0x10200000u, RKG_VID_REG_F_IOVA);
   expect_ok("address just above the reservation", &P, RESV_START, RESV_SIZE);

   P = full_table(RKG_VID_SUB_FMT_H264);
   set_entry(&P, 0x200u, 0xFFDFF000u, RKG_VID_REG_F_IOVA);
   expect_ok("highest page below the limit", &P, RESV_START, RESV_SIZE);

   P = full_table(RKG_VID_SUB_FMT_H264);
   set_entry(&P, 0x200u, 0x001FFFFFu, RKG_VID_REG_F_IOVA);
   expect_ok("address below the reservation", &P, RESV_START, RESV_SIZE);

   /* 开发板实测的命令缓冲地址在预留区之下，判通过。 */
   P = full_table(RKG_VID_SUB_FMT_H264);
   set_entry(&P, 0x200u, 0x10000u, RKG_VID_REG_F_IOVA);
   expect_ok("board command buffer below the reservation", &P, RESV_START,
             RESV_SIZE);

   P = full_table(RKG_VID_SUB_FMT_H264);
   set_entry(&P, 0x200u, 0x800000u, RKG_VID_REG_F_IOVA);
   expect_ok("address without a reservation", &P, 0u, 0u);
}

/* 第 8 步整表齐备：单元 1 的写表要含 7 段里除 0x318、0x31C 之外的全部偏移，
 * 0x2D0 只在 0x030 的 bit8 为 1 时必需；单元 2 要含可写表的 218 条。缺的时候按
 * FORMAT 拒绝，Field 是 "entry.full_table"，Reg 是按偏移升序第一个缺的偏移。
 * 三份真实写表的 0x030 是开发板实测：H.264 0x182（bit8 为 1）、HEVC 0x083 与
 * VP9 0x082（bit8 为 0），HEVC 的写表没有 0x2D0，共 163 条。 */
static void
test_full_table (void)
{
   RKG_VID_SUB_PRIV P;

   P = full_table(RKG_VID_SUB_FMT_H264);
   drop_entry(&P, 0x020u);
   expect_reject("full table without the first offset", &P, RESV_START,
                 RESV_SIZE, VCODEC_WTAB_REJ_FORMAT, VCODEC_WTAB_NO_ENTRY,
                 0x020u, 0xFFFFFFFFu, 0u, "entry.full_table");

   P = full_table(RKG_VID_SUB_FMT_H264);
   drop_entry(&P, 0x454u);
   expect_reject("full table without the last offset", &P, RESV_START,
                 RESV_SIZE, VCODEC_WTAB_REJ_FORMAT, VCODEC_WTAB_NO_ENTRY,
                 0x454u, 0xFFFFFFFFu, 0u, "entry.full_table");

   /* 开发板实测：HEVC 的 0x030 为 0x083，写表没有 0x2D0，163 条通过。 */
   P = full_table(VCODEC_WTAB_FMT_HEVC);
   set_entry(&P, 0x030u, 0x083u, 0u);
   drop_entry(&P, 0x2D0u);
   CHECK(P.Count == 163u, "board HEVC table count %u", P.Count);
   expect_ok("board HEVC table without 0x2d0", &P, RESV_START, RESV_SIZE);

   /* 开发板实测：H.264 的 0x030 为 0x182（bit8 为 1），0x2D0 必需。 */
   P = full_table(RKG_VID_SUB_FMT_H264);
   set_entry(&P, 0x030u, 0x182u, 0u);
   expect_ok("board H.264 table with 0x2d0", &P, RESV_START, RESV_SIZE);
   drop_entry(&P, 0x2D0u);
   expect_reject("H.264 table with scanlist and without 0x2d0", &P,
                 RESV_START, RESV_SIZE, VCODEC_WTAB_REJ_FORMAT,
                 VCODEC_WTAB_NO_ENTRY, 0x2D0u, 0xFFFFFFFFu, 0u,
                 "entry.full_table");

   /* 开发板实测：VP9 的 0x030 为 0x082（bit8 为 0），写表有 0x2D0，照样通过。 */
   P = full_table(VCODEC_WTAB_FMT_VP9);
   set_entry(&P, 0x030u, 0x082u, 0u);
   expect_ok("board VP9 table with 0x2d0", &P, RESV_START, RESV_SIZE);

   P = full_av1_table();
   drop_entry(&P, 0x008u);
   expect_reject("unit 2 full table without the first offset", &P,
                 RESV_START, RESV_SIZE, VCODEC_WTAB_REJ_FORMAT,
                 VCODEC_WTAB_NO_ENTRY, 0x008u, 0xFFFFFFFFu, 0u,
                 "entry.full_table");
}

/* 格式号：0（HEVC）、1（H.264）与 2（VP9）都通过；3、4 与 0xFFFF 按原因码 3
 * 拒绝，出参的 Value 是被拒的号。 */
static void
test_formats (void)
{
   static const struct {
      uint16_t    Value;
      const char *Name;
   } bad[] = {
      { 3u,      "format 3" },
      { 4u,      "format 4" },
      { 0xFFFFu, "format 0xffff" },
   };
   RKG_VID_SUB_PRIV P;
   uint32_t         I;

   CHECK(VCODEC_WTAB_FMT_H264 == RKG_VID_SUB_FMT_H264,
         "h264 format 0x%x vs kernel 0x%x", VCODEC_WTAB_FMT_H264,
         RKG_VID_SUB_FMT_H264);
   CHECK(VCODEC_WTAB_FMT_HEVC == 0u, "hevc format 0x%x",
         VCODEC_WTAB_FMT_HEVC);

   P = valid_full();
   P.Format = VCODEC_WTAB_FMT_HEVC;
   expect_ok("format hevc", &P, 0u, 0u);

   P = valid_full();
   P.Format = VCODEC_WTAB_FMT_VP9;
   expect_ok("format vp9", &P, 0u, 0u);

   P = valid_full();
   expect_ok("format h264", &P, 0u, 0u);

   for (I = 0u; I < sizeof(bad) / sizeof(bad[0]); I++) {
      P = valid_three();
      P.Format = bad[I].Value;
      expect_reject(bad[I].Name, &P, 0u, 0u,
                    VCODEC_WTAB_REJ_FORMAT, VCODEC_WTAB_NO_ENTRY, 0u,
                    bad[I].Value, 0u, "header.format");
   }
}

static void
test_header_rejects (void)
{
   RKG_VID_SUB_PRIV P;
   VCODEC_WTAB_ERROR E;

   P = valid_three();
   P.Magic = 'SKGR';
   expect_reject("MAGIC", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_MAGIC, VCODEC_WTAB_NO_ENTRY, 0u, 'SKGR', 0u,
                 "header.magic");

   P = valid_three();
   P.Version = 2u;
   expect_reject("VERSION", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_VERSION, VCODEC_WTAB_NO_ENTRY, 0u, 2u, 0u,
                 "header.version");

   P = valid_three();
   P.Unit = 0u;
   expect_reject("UNIT", &P, RESV_START, RESV_SIZE, VCODEC_WTAB_REJ_UNIT,
                 VCODEC_WTAB_NO_ENTRY, 0u, 0u, 0u, "header.unit");

   P = valid_three();
   P.Format = 3u;
   expect_reject("FORMAT", &P, RESV_START, RESV_SIZE, VCODEC_WTAB_REJ_FORMAT,
                 VCODEC_WTAB_NO_ENTRY, 0u, 3u, 0u, "header.format");

   P = valid_three();
   P.Count = (uint16_t)(RKG_VID_SUB_MAX_ENTRIES + 1u);
   expect_reject("COUNT", &P, RESV_START, RESV_SIZE, VCODEC_WTAB_REJ_COUNT,
                 VCODEC_WTAB_NO_ENTRY, 0u, RKG_VID_SUB_MAX_ENTRIES + 1u, 0u,
                 "header.count");

   P = valid_three();
   P.Flags = 1u;
   expect_reject("FLAGS (header)", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_FLAGS, VCODEC_WTAB_NO_ENTRY, 0u, 1u, 0u,
                 "header.flags");

   /* 头的标志位先于条目数判定。 */
   P = valid_three();
   P.Count = (uint16_t)(RKG_VID_SUB_MAX_ENTRIES + 1u);
   P.Flags = 2u;
   expect_reject("FLAGS before COUNT", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_FLAGS, VCODEC_WTAB_NO_ENTRY, 0u, 2u, 0u,
                 "header.flags");

   /* 空指针按 magic 不合格处理。 */
   memset(&E, 0, sizeof(E));
   CHECK(vcodec_wtab_check(NULL, RESV_START, RESV_SIZE, &E) ==
         VCODEC_WTAB_REJ_MAGIC, "NULL pointer not rejected");
   CHECK(E.Field != NULL && E.Field[0] == 'p', "NULL pointer field '%s'",
         E.Field != NULL ? E.Field : "(null)");
}

static void
test_entry_rejects (void)
{
   RKG_VID_SUB_PRIV P;

   /* ALIGN：0x022。 */
   P = empty_table();
   CHECK(ADD(&P, 0x022u, 0x1234u) == VCODEC_WTAB_OK, "add");
   expect_reject("ALIGN", &P, RESV_START, RESV_SIZE, VCODEC_WTAB_REJ_ALIGN,
                 0u, 0x022u, 0x1234u, 0u, "entry.reg");

   /* RANGE：0x45C。 */
   P = empty_table();
   CHECK(ADD(&P, 0x45Cu, 0x5678u) == VCODEC_WTAB_OK, "add");
   expect_reject("RANGE", &P, RESV_START, RESV_SIZE, VCODEC_WTAB_REJ_RANGE,
                 0u, 0x45Cu, 0x5678u, 0u, "entry.reg");

   /* KERNEL：0x028、0x380、0x000；产品号的取值是开发板实测。 */
   P = empty_table();
   CHECK(ADD(&P, 0x028u, 1u) == VCODEC_WTAB_OK, "add");
   expect_reject("KERNEL start", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_KERNEL, 0u, 0x028u, 1u,
                 VCODEC_WTAB_KIND_START, "entry.reg");

   P = empty_table();
   CHECK(ADD(&P, 0x380u, 0u) == VCODEC_WTAB_OK, "add");
   expect_reject("KERNEL interrupt", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_KERNEL, 0u, 0x380u, 0u,
                 VCODEC_WTAB_KIND_INTERRUPT, "entry.reg");

   P = empty_table();
   CHECK(ADD(&P, 0x000u, 0x53813F05u) == VCODEC_WTAB_OK, "add");
   expect_reject("KERNEL product-id", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_KERNEL, 0u, 0x000u, 0x53813F05u,
                 VCODEC_WTAB_KIND_PRODUCT_ID, "entry.reg");

   P = empty_table();
   CHECK(ADD(&P, 0x41Cu, 0u) == VCODEC_WTAB_OK, "add");
   expect_reject("KERNEL work-count", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_KERNEL, 0u, 0x41Cu, 0u,
                 VCODEC_WTAB_KIND_WORK_COUNT, "entry.reg");

   P = empty_table();
   CHECK(ADD(&P, 0x424u, 0u) == VCODEC_WTAB_OK, "add");
   expect_reject("KERNEL perf-select", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_KERNEL, 0u, 0x424u, 0u,
                 VCODEC_WTAB_KIND_PERF_SELECT, "entry.reg");

   P = empty_table();
   CHECK(ADD(&P, 0x430u, 0u) == VCODEC_WTAB_OK, "add");
   expect_reject("KERNEL perf-select last", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_KERNEL, 0u, 0x430u, 0u,
                 VCODEC_WTAB_KIND_PERF_SELECT, "entry.reg");

   /* DUP：两条 0x020，Entry 是首次的下标、Entry2 是重复的下标。 */
   P = empty_table();
   CHECK(ADD(&P, 0x020u, 1u) == VCODEC_WTAB_OK, "add");
   CHECK(ADD(&P, 0x020u, 2u) == VCODEC_WTAB_OK, "add");
   CHECK(vcodec_wtab_finish(&P, RESV_START, RESV_SIZE, NULL) ==
         VCODEC_WTAB_REJ_DUP, "duplicate not rejected");
   {
      VCODEC_WTAB_ERROR E;

      vcodec_wtab_check(&P, RESV_START, RESV_SIZE, &E);
      CHECK(E.Entry == 0u && E.Entry2 == 1u && E.Reg == 0x020u &&
            E.Value == 2u, "DUP out %u/%u/0x%x/0x%x", E.Entry, E.Entry2,
            E.Reg, E.Value);
   }

   /* 条目的保留标志位。 */
   P = empty_table();
   CHECK(ADD(&P, 0x020u, 0u) == VCODEC_WTAB_OK, "add");
   P.Entry[0].Flags = 0x0002u;
   expect_reject("FLAGS (entry)", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_FLAGS, 0u, 0x020u, 0x0002u, 0u,
                 "entry.flags");

   /* 地址范围：不小于 0xFFE00000，或落在预留区。 */
   P = empty_table();
   CHECK(ADD_ADDR(&P, 0x200u, 0xFFE00000u) == VCODEC_WTAB_OK,
         "add");
   expect_reject("IOVA_HI", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_IOVA_HI, 0u, 0x200u, 0xFFE00000u, 0u,
                 "entry.value");

   P = empty_table();
   CHECK(ADD_ADDR(&P, 0x200u, 0x800000u) == VCODEC_WTAB_OK, "add");
   expect_reject("IOVA_RESV", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_IOVA_RESV, 0u, 0x200u, 0x800000u, 0u,
                 "entry.value");

   /* 开发板实测：预留区的首地址与末尾页都判 IOVA_RESV。 */
   P = empty_table();
   CHECK(ADD_ADDR(&P, 0x200u, 0x200000u) == VCODEC_WTAB_OK, "add");
   expect_reject("IOVA_RESV at reservation start", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_IOVA_RESV, 0u, 0x200u, 0x200000u, 0u,
                 "entry.value");

   P = empty_table();
   CHECK(ADD_ADDR(&P, 0x200u, 0x101FF000u) == VCODEC_WTAB_OK, "add");
   expect_reject("IOVA_RESV at reservation end", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_IOVA_RESV, 0u, 0x200u, 0x101FF000u, 0u,
                 "entry.value");

   P = valid_three();
   expect_reject("address inside the reservation", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_IOVA_RESV, 1u, 0x200u, 0x004BF000u, 0u,
                 "entry.value");
}

static void
test_rule_order (void)
{
   RKG_VID_SUB_PRIV P;

   /* 对齐先于白名单：0x022 与 0x028 同时出现时返回 ALIGN。 */
   P = empty_table();
   CHECK(ADD(&P, 0x022u, 0u) == VCODEC_WTAB_OK, "add");
   CHECK(ADD(&P, 0x028u, 0u) == VCODEC_WTAB_OK, "add");
   CHECK(vcodec_wtab_finish(&P, RESV_START, RESV_SIZE, NULL) ==
         VCODEC_WTAB_REJ_ALIGN, "alignment did not win over kernel-owned");

   /* 白名单先于条目标志：0x028 带保留标志位仍返回 KERNEL。 */
   P = empty_table();
   CHECK(ADD(&P, 0x028u, 0u) == VCODEC_WTAB_OK, "add");
   P.Entry[0].Flags = 0x0002u;
   CHECK(vcodec_wtab_finish(&P, RESV_START, RESV_SIZE, NULL) ==
         VCODEC_WTAB_REJ_KERNEL, "kernel-owned did not win over flags");

   /* 重复先于条目标志：两条 0x020，其中一条带保留标志位返回 DUP。 */
   P = empty_table();
   CHECK(ADD(&P, 0x020u, 0u) == VCODEC_WTAB_OK, "add");
   CHECK(ADD(&P, 0x020u, 0u) == VCODEC_WTAB_OK, "add");
   P.Entry[1].Flags = 0x0002u;
   CHECK(vcodec_wtab_finish(&P, RESV_START, RESV_SIZE, NULL) ==
         VCODEC_WTAB_REJ_DUP, "duplicate did not win over flags");
}

/* 单元 2（VDPU981）的可写表与地址表：两张表按原样逐条输入。表的来源是 MPP 的
 * 寄存器结构（hal_av1d_vdpu_reg.h）中具名、号不大于 394 的偏移，去掉 swreg0、
 * swreg1 与 64 位地址的高半。 */
static void
test_unit2_tables (void)
{
   static const uint16_t writable[] = {
      0x008, 0x00C, 0x010, 0x014, 0x018, 0x01C, 0x020, 0x024, 0x028, 0x02C, 0x030, 0x034,
      0x038, 0x03C, 0x040, 0x044, 0x048, 0x04C, 0x050, 0x054, 0x058, 0x05C, 0x060, 0x064,
      0x068, 0x06C, 0x070, 0x074, 0x078, 0x07C, 0x080, 0x084, 0x088, 0x08C, 0x090, 0x094,
      0x098, 0x09C, 0x0A0, 0x0A4, 0x0A8, 0x0AC, 0x0B0, 0x0B4, 0x0B8, 0x0BC, 0x0C0, 0x0C4,
      0x0C8, 0x0CC, 0x0D0, 0x0D4, 0x0D8, 0x0DC, 0x0E0, 0x0E4, 0x0E8, 0x0EC, 0x0F0, 0x0F4,
      0x0F8, 0x0FC, 0x104, 0x10C, 0x114, 0x11C, 0x124, 0x12C, 0x134, 0x13C, 0x144, 0x14C,
      0x154, 0x15C, 0x164, 0x16C, 0x174, 0x17C, 0x184, 0x18C, 0x194, 0x19C, 0x1A4, 0x1AC,
      0x1B4, 0x1BC, 0x1C4, 0x1CC, 0x1D4, 0x214, 0x21C, 0x224, 0x22C, 0x234, 0x23C, 0x244,
      0x24C, 0x29C, 0x2A4, 0x2AC, 0x2B4, 0x2BC, 0x2C4, 0x2CC, 0x2DC, 0x2E0, 0x2E4, 0x2E8,
      0x2EC, 0x2F0, 0x2F8, 0x300, 0x308, 0x310, 0x318, 0x320, 0x328, 0x330, 0x380, 0x388,
      0x390, 0x398, 0x3A0, 0x3A8, 0x3B0, 0x3B8, 0x404, 0x408, 0x40C, 0x410, 0x414, 0x418,
      0x41C, 0x420, 0x424, 0x428, 0x4A8, 0x4AC, 0x4B0, 0x4B4, 0x4B8, 0x4BC, 0x4C0, 0x4C4,
      0x4C8, 0x4CC, 0x4D0, 0x4D4, 0x4D8, 0x4DC, 0x4E0, 0x4E4, 0x4E8, 0x4EC, 0x4F4, 0x4F8,
      0x4FC, 0x500, 0x504, 0x508, 0x50C, 0x510, 0x518, 0x520, 0x524, 0x528, 0x52C, 0x530,
      0x538, 0x53C, 0x540, 0x544, 0x54C, 0x554, 0x558, 0x55C, 0x560, 0x564, 0x568, 0x570,
      0x578, 0x57C, 0x580, 0x584, 0x588, 0x590, 0x594, 0x598, 0x59C, 0x5A0, 0x5A4, 0x5A8,
      0x5AC, 0x5B4, 0x5BC, 0x5C0, 0x5C4, 0x5C8, 0x5CC, 0x5D4, 0x5D8, 0x5DC, 0x5E0, 0x5E4,
      0x5E8, 0x5EC, 0x5F0, 0x5F8, 0x600, 0x604, 0x608, 0x60C, 0x610, 0x618, 0x61C, 0x620,
      0x624, 0x628,
   };
   static const uint16_t addresses[] = {
      0x104, 0x10C, 0x114, 0x11C, 0x124, 0x12C, 0x134, 0x13C, 0x144, 0x14C, 0x154, 0x15C,
      0x164, 0x16C, 0x174, 0x17C, 0x184, 0x18C, 0x194, 0x19C, 0x1A4, 0x1AC, 0x1B4, 0x1BC,
      0x1C4, 0x1CC, 0x1D4, 0x214, 0x21C, 0x224, 0x22C, 0x234, 0x23C, 0x244, 0x24C, 0x29C,
      0x2A4, 0x2AC, 0x2B4, 0x2BC, 0x2C4, 0x2CC, 0x2DC, 0x518, 0x520,
   };
   RKG_VID_SUB_PRIV P;
   const uint16_t  *Lib = NULL;
   uint32_t         I, LibCount;

   /* 对外给出的可写表与上面按 MPP 寄存器结构列出的 218 条逐项相同、按偏移升序；
    * 出参可省。 */
   LibCount = vcodec_wtab_vdpu981_writable(&Lib);
   CHECK(LibCount == sizeof(writable) / sizeof(writable[0]),
         "library writable count %u", LibCount);
   CHECK(Lib != NULL, "library writable table is NULL");
   for (I = 0u; Lib != NULL && I < LibCount &&
               I < sizeof(writable) / sizeof(writable[0]); I++) {
      CHECK(Lib[I] == writable[I], "library writable[%u] 0x%x, expected 0x%x",
            I, Lib[I], writable[I]);
      if (I != 0u)
         CHECK(Lib[I] > Lib[I - 1u], "library writable[%u] 0x%x not ascending",
               I, Lib[I]);
   }
   CHECK(vcodec_wtab_vdpu981_writable(NULL) == LibCount,
         "library writable count without the table pointer");

   /* 格式号 17 把单元号取成 2。 */
   P = av1_table();
   CHECK(P.Unit == VCODEC_WTAB_UNIT_VDPU981, "unit %u", P.Unit);
   CHECK(P.Format == VCODEC_WTAB_FMT_AV1, "format %u", P.Format);

   for (I = 0u; I < sizeof(writable) / sizeof(writable[0]); I++)
      CHECK(ADD(&P, writable[I], 0u) == VCODEC_WTAB_OK,
            "writable 0x%x failed", writable[I]);
   expect_ok("unit 2 writable table", &P, RESV_START, RESV_SIZE);
   CHECK(P.Count == 218u, "writable count %u", P.Count);

   /* 地址表：整表里的这 45 条带地址标志，值取预留区之上的一个页。 */
   P = full_av1_table();
   for (I = 0u; I < sizeof(addresses) / sizeof(addresses[0]); I++)
      set_entry(&P, addresses[I], 0x10200000u, RKG_VID_REG_F_IOVA);
   expect_ok("unit 2 address table", &P, RESV_START, RESV_SIZE);
   CHECK(P.Count == 218u, "address table count %u", P.Count);
}

/* 单元 2 的拒绝：单元与格式号、对齐与范围、可写表之外的偏移、地址表之外的
 * 地址条目，以及沿用单元 1 的重复、标志位与地址范围规则。 */
static void
test_unit2_rejects (void)
{
   RKG_VID_SUB_PRIV P;

   /* 单元号不是 1 或 2。 */
   P = av1_table();
   P.Unit = 3u;
   expect_reject("unit 3", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_UNIT, VCODEC_WTAB_NO_ENTRY, 0u, 3u, 0u,
                 "header.unit");

   /* 单元 2 只收格式号 17：SDK 的其它号与越界值都按 3 拒绝。 */
   {
      static const uint16_t bad[] = { 0u, 1u, 2u, 3u, 0xFFFFu };
      uint32_t I;

      for (I = 0u; I < sizeof(bad) / sizeof(bad[0]); I++) {
         P = av1_table();
         P.Format = bad[I];
         expect_reject("unit 2 format", &P, RESV_START, RESV_SIZE,
                       VCODEC_WTAB_REJ_FORMAT, VCODEC_WTAB_NO_ENTRY, 0u,
                       bad[I], 0u, "header.format");
      }
   }

   /* 单元 1 收到格式号 17 时仍按 3 拒绝。 */
   P = empty_table();
   P.Format = VCODEC_WTAB_FMT_AV1;
   expect_reject("unit 1 format 17", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_FORMAT, VCODEC_WTAB_NO_ENTRY, 0u,
                 VCODEC_WTAB_FMT_AV1, 0u, "header.format");

   /* 范围：0x000、0x004 在 0x008 之下；0x62C 在 0x628 之上。 */
   P = av1_table();
   CHECK(ADD(&P, 0x000u, 0u) == VCODEC_WTAB_OK, "add");
   expect_reject("unit 2 swreg0", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_RANGE, 0u, 0x000u, 0u, 0u, "entry.reg");

   P = av1_table();
   CHECK(ADD(&P, 0x004u, 0u) == VCODEC_WTAB_OK, "add");
   expect_reject("unit 2 swreg1", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_RANGE, 0u, 0x004u, 0u, 0u, "entry.reg");

   P = av1_table();
   CHECK(ADD(&P, 0x62Cu, 0u) == VCODEC_WTAB_OK, "add");
   expect_reject("unit 2 above the last register", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_RANGE, 0u, 0x62Cu, 0u, 0u, "entry.reg");

   /* 对齐先于范围：0x002。 */
   P = av1_table();
   CHECK(ADD(&P, 0x002u, 0u) == VCODEC_WTAB_OK, "add");
   expect_reject("unit 2 unaligned", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_ALIGN, 0u, 0x002u, 0u, 0u, "entry.reg");

   /* 64 位地址的高半寄存器 0x100（寄存器 64）与未具名的偏移 0x1D8（寄存器
    * 118）都不在可写表里。 */
   P = av1_table();
   CHECK(ADD(&P, 0x100u, 0u) == VCODEC_WTAB_OK, "add");
   expect_reject("unit 2 address high half", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_KERNEL, 0u, 0x100u, 0u,
                 VCODEC_WTAB_KIND_NOT_WRITABLE, "entry.reg");

   P = av1_table();
   CHECK(ADD(&P, 0x1D8u, 0u) == VCODEC_WTAB_OK, "add");
   expect_reject("unit 2 unnamed offset", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_KERNEL, 0u, 0x1D8u, 0u,
                 VCODEC_WTAB_KIND_NOT_WRITABLE, "entry.reg");

   /* 可写但它不是地址寄存器（图像参数 0x010）：带地址标志按 NOT_ADDRESS
    * 拒绝。 */
   P = av1_table();
   CHECK(ADD_ADDR(&P, 0x010u, 0x004BF000u) == VCODEC_WTAB_OK, "add");
   expect_reject("unit 2 address on a value register", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_KERNEL, 0u, 0x010u, 0x004BF000u,
                 VCODEC_WTAB_KIND_NOT_ADDRESS, "entry.reg");

   /* 地址的范围规则沿用单元 1：0xFFE00000 与预留区内的页。 */
   P = av1_table();
   CHECK(ADD_ADDR(&P, 0x104u, 0xFFE00000u) == VCODEC_WTAB_OK, "add");
   expect_reject("unit 2 address at the limit", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_IOVA_HI, 0u, 0x104u, 0xFFE00000u, 0u,
                 "entry.value");

   P = av1_table();
   CHECK(ADD_ADDR(&P, 0x104u, 0x200000u) == VCODEC_WTAB_OK, "add");
   expect_reject("unit 2 address in the reservation", &P, RESV_START,
                 RESV_SIZE, VCODEC_WTAB_REJ_IOVA_RESV, 0u, 0x104u, 0x200000u,
                 0u, "entry.value");

   /* 重复与条目标志位：两条 0x008 返回 DUP；0x008 带保留标志位返回 FLAGS。 */
   P = av1_table();
   CHECK(ADD(&P, 0x008u, 0u) == VCODEC_WTAB_OK, "add");
   CHECK(ADD(&P, 0x008u, 0u) == VCODEC_WTAB_OK, "add");
   expect_reject("unit 2 duplicate", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_DUP, 0u, 0x008u, 0u, 0u, "entry.reg");

   P = av1_table();
   CHECK(ADD(&P, 0x008u, 0u) == VCODEC_WTAB_OK, "add");
   P.Entry[0].Flags = 0x0002u;
   expect_reject("unit 2 reserved flag", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_FLAGS, 0u, 0x008u, 0x0002u, 0u,
                 "entry.flags");
}

/* 单元 1 的可写表是白名单（内核共享头 video_wtab.h 的 7 段）：每段的首末偏移
 * 放行，段前一个与段后一个偏移拒绝；落在内核自管寄存器上的按种类命名，其余报
 * not-writable。 */
static void
test_unit1_whitelist (void)
{
   static const struct {
      uint16_t Reg;
      uint32_t Code;
      uint32_t Kind;
   } cases[] = {
      { 0x01Cu, VCODEC_WTAB_REJ_KERNEL, VCODEC_WTAB_KIND_NOT_WRITABLE },
      { 0x020u, VCODEC_WTAB_OK,         0u },
      { 0x024u, VCODEC_WTAB_OK,         0u },
      { 0x028u, VCODEC_WTAB_REJ_KERNEL, VCODEC_WTAB_KIND_START },
      { 0x02Cu, VCODEC_WTAB_REJ_KERNEL, VCODEC_WTAB_KIND_SOFT_RESET },
      { 0x030u, VCODEC_WTAB_OK,         0u },
      { 0x080u, VCODEC_WTAB_OK,         0u },
      { 0x084u, VCODEC_WTAB_REJ_KERNEL, VCODEC_WTAB_KIND_NOT_WRITABLE },
      { 0x0FCu, VCODEC_WTAB_REJ_KERNEL, VCODEC_WTAB_KIND_NOT_WRITABLE },
      { 0x100u, VCODEC_WTAB_OK,         0u },
      { 0x1C0u, VCODEC_WTAB_OK,         0u },
      { 0x1C4u, VCODEC_WTAB_REJ_KERNEL, VCODEC_WTAB_KIND_NOT_WRITABLE },
      { 0x1FCu, VCODEC_WTAB_REJ_KERNEL, VCODEC_WTAB_KIND_NOT_WRITABLE },
      { 0x200u, VCODEC_WTAB_OK,         0u },
      { 0x330u, VCODEC_WTAB_OK,         0u },
      { 0x334u, VCODEC_WTAB_REJ_KERNEL, VCODEC_WTAB_KIND_NOT_WRITABLE },
      { 0x3FCu, VCODEC_WTAB_REJ_KERNEL, VCODEC_WTAB_KIND_NOT_WRITABLE },
      { 0x400u, VCODEC_WTAB_OK,         0u },
      { 0x418u, VCODEC_WTAB_OK,         0u },
      { 0x41Cu, VCODEC_WTAB_REJ_KERNEL, VCODEC_WTAB_KIND_WORK_COUNT },
      { 0x420u, VCODEC_WTAB_OK,         0u },
      { 0x424u, VCODEC_WTAB_REJ_KERNEL, VCODEC_WTAB_KIND_PERF_SELECT },
      { 0x430u, VCODEC_WTAB_REJ_KERNEL, VCODEC_WTAB_KIND_PERF_SELECT },
      { 0x434u, VCODEC_WTAB_OK,         0u },
      { 0x454u, VCODEC_WTAB_OK,         0u },
      { 0x458u, VCODEC_WTAB_REJ_KERNEL, VCODEC_WTAB_KIND_NOT_WRITABLE },
   };
   RKG_VID_SUB_PRIV P;
   char             Name[64];
   uint32_t         I;

   /* 放行的偏移在整表里取值 5（整表本来就含这些偏移）；拒绝的偏移单独成表，
    * 在第 3 步的逐条判定就被拒，到不了第 8 步。 */
   for (I = 0u; I < sizeof(cases) / sizeof(cases[0]); I++) {
      snprintf(Name, sizeof(Name), "unit 1 whitelist 0x%03x", cases[I].Reg);
      if (cases[I].Code == VCODEC_WTAB_OK) {
         P = full_table(RKG_VID_SUB_FMT_H264);
         set_entry(&P, cases[I].Reg, 0x5u, 0u);
         expect_ok(Name, &P, RESV_START, RESV_SIZE);
      } else {
         P = empty_table();
         CHECK(ADD(&P, cases[I].Reg, 0x5u) == VCODEC_WTAB_OK, "add");
         expect_reject(Name, &P, RESV_START, RESV_SIZE, cases[I].Code, 0u,
                       cases[I].Reg, 0x5u, cases[I].Kind, "entry.reg");
      }
   }
}

/* 地址表按格式取（内核共享头 video_wtab.h）：0x280（reg160）在 VP9 的地址表
 * 里、不在 H.264 与 HEVC 的地址表里，0x284（reg161）反之；单元 2 的地址表含
 * 厂商 trans_tbl_av1_vcd 的 tile 缓冲与后处理输出，标了地址能通过。地址表里的
 * 寄存器没标地址、值非 0 时同样判两条地址范围。 */
static void
test_address_tables (void)
{
   static const uint16_t av1_more[] = {
      0x2F8, 0x300, 0x308, 0x310, 0x318, 0x320, 0x328, 0x330, 0x380, 0x388,
      0x390, 0x398, 0x3A0, 0x3A8, 0x3B0, 0x3B8, 0x54C, 0x554, 0x570, 0x578,
   };
   RKG_VID_SUB_PRIV P;
   uint32_t         I;

   P = empty_table();
   CHECK(ADD_ADDR(&P, 0x280u, 0x10200000u) == VCODEC_WTAB_OK, "add");
   expect_reject("h264 address 0x280", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_KERNEL, 0u, 0x280u, 0x10200000u,
                 VCODEC_WTAB_KIND_NOT_ADDRESS, "entry.reg");

   P = empty_table();
   P.Format = VCODEC_WTAB_FMT_HEVC;
   CHECK(ADD_ADDR(&P, 0x280u, 0x10200000u) == VCODEC_WTAB_OK, "add");
   expect_reject("hevc address 0x280", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_KERNEL, 0u, 0x280u, 0x10200000u,
                 VCODEC_WTAB_KIND_NOT_ADDRESS, "entry.reg");

   P = full_table(VCODEC_WTAB_FMT_VP9);
   set_entry(&P, 0x280u, 0x10200000u, RKG_VID_REG_F_IOVA);
   expect_ok("vp9 address 0x280", &P, RESV_START, RESV_SIZE);

   P = empty_table();
   P.Format = VCODEC_WTAB_FMT_VP9;
   CHECK(ADD_ADDR(&P, 0x284u, 0x10200000u) == VCODEC_WTAB_OK, "add");
   expect_reject("vp9 address 0x284", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_KERNEL, 0u, 0x284u, 0x10200000u,
                 VCODEC_WTAB_KIND_NOT_ADDRESS, "entry.reg");

   P = full_table(RKG_VID_SUB_FMT_H264);
   set_entry(&P, 0x284u, 0x10200000u, RKG_VID_REG_F_IOVA);
   expect_ok("h264 address 0x284", &P, RESV_START, RESV_SIZE);

   P = full_av1_table();
   for (I = 0u; I < sizeof(av1_more) / sizeof(av1_more[0]); I++)
      set_entry(&P, av1_more[I], 0x10200000u, RKG_VID_REG_F_IOVA);
   expect_ok("unit 2 tile and post-processor addresses", &P, RESV_START,
             RESV_SIZE);

   P = av1_table();
   CHECK(ADD_ADDR(&P, 0x2F0u, 0x10200000u) == VCODEC_WTAB_OK, "add");
   expect_reject("unit 2 address 0x2f0", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_KERNEL, 0u, 0x2F0u, 0x10200000u,
                 VCODEC_WTAB_KIND_NOT_ADDRESS, "entry.reg");

   /* 没标地址：地址表里的 0x200 值非 0 按地址判，0 能通过；地址表外的 0x020
    * 值不参与判定。 */
   P = empty_table();
   CHECK(ADD(&P, 0x200u, 0xFFE00000u) == VCODEC_WTAB_OK, "add");
   expect_reject("unflagged address at the limit", &P, RESV_START, RESV_SIZE,
                 VCODEC_WTAB_REJ_IOVA_HI, 0u, 0x200u, 0xFFE00000u, 0u,
                 "entry.value");

   P = empty_table();
   CHECK(ADD(&P, 0x200u, 0x200000u) == VCODEC_WTAB_OK, "add");
   expect_reject("unflagged address in the reservation", &P, RESV_START,
                 RESV_SIZE, VCODEC_WTAB_REJ_IOVA_RESV, 0u, 0x200u, 0x200000u,
                 0u, "entry.value");

   P = av1_table();
   CHECK(ADD(&P, 0x104u, 0xFFE00000u) == VCODEC_WTAB_OK, "add");
   expect_reject("unit 2 unflagged address at the limit", &P, RESV_START,
                 RESV_SIZE, VCODEC_WTAB_REJ_IOVA_HI, 0u, 0x104u, 0xFFE00000u,
                 0u, "entry.value");

   P = full_table(RKG_VID_SUB_FMT_H264);
   set_entry(&P, 0x200u, 0u, 0u);
   set_entry(&P, 0x020u, 0xFFFFFFFFu, 0u);
   expect_ok("unflagged zero address and a value register", &P, RESV_START,
             RESV_SIZE);
}

/* 单元 4（VDPU121）与单元 5（rkjpegd）：格式号到单元的映射、按共享头地址表的
 * 地址判定，以及单元 5 手写的一张写表。单元 4 的整表核对（写表里 0x0D4 的低 4
 * 位等于格式号低 4 位）在 vcodec_vdpu121_test.c 的映像发出组里，那里才有完整的
 * 映像。 */
static void
test_unit4_and_5 (void)
{
   static const struct {
      uint16_t Format;
      uint32_t Unit;
   } map[] = {
      { VCODEC_WTAB_FMT_MPEG2, VCODEC_WTAB_UNIT_VDPU121 },
      { VCODEC_WTAB_FMT_MPEG4, VCODEC_WTAB_UNIT_VDPU121 },
      { VCODEC_WTAB_FMT_H263,  VCODEC_WTAB_UNIT_VDPU121 },
      { VCODEC_WTAB_FMT_MPEG1, VCODEC_WTAB_UNIT_VDPU121 },
      { VCODEC_WTAB_FMT_VP8,   VCODEC_WTAB_UNIT_VDPU121 },
      { VCODEC_WTAB_FMT_JPEG,  VCODEC_WTAB_UNIT_RKJPEGD },
      { VCODEC_WTAB_FMT_AV1,   VCODEC_WTAB_UNIT_VDPU981 },
      { 0u,                    VCODEC_WTAB_UNIT_VDPU381 },
      { 0x123u,                VCODEC_WTAB_UNIT_VDPU381 },
   };
   static const struct {
      uint16_t Format;
      uint16_t Reg;
      uint32_t IsAddr;
   } addr[] = {
      { VCODEC_WTAB_FMT_MPEG2, 0x0F8u, 1u },   /* MPEG-4 直接模式运动矢量 62 */
      { VCODEC_WTAB_FMT_VP8,   0x0F8u, 0u },   /* VP8 不用寄存器 62 */
      { VCODEC_WTAB_FMT_VP8,   0x220u, 1u },   /* 黄金帧 136 */
      { VCODEC_WTAB_FMT_MPEG2, 0x220u, 0u },   /* MPEG 系不用寄存器 136 */
      { VCODEC_WTAB_FMT_JPEG,  0x024u, 1u },   /* 量化表 9 */
      { VCODEC_WTAB_FMT_JPEG,  0x038u, 0u },   /* 地址表的 0x024～0x034 之外 */
      { VCODEC_WTAB_FMT_MPEG2, 0x0D4u, 0u },   /* dec_mode 不是地址 */
   };
   RKG_VID_SUB_PRIV P;
   uint32_t         I;

   /* 常量与内核头同号。 */
   CHECK(VCODEC_WTAB_UNIT_VDPU121 == RKG_VID_SUB_UNIT_VDPU121 &&
         VCODEC_WTAB_UNIT_RKJPEGD == RKG_VID_SUB_UNIT_RKJPEGD,
         "units 4 and 5: 0x%x/0x%x vs 0x%x/0x%x", VCODEC_WTAB_UNIT_VDPU121,
         VCODEC_WTAB_UNIT_RKJPEGD, RKG_VID_SUB_UNIT_VDPU121,
         RKG_VID_SUB_UNIT_RKJPEGD);
   CHECK(VCODEC_WTAB_FMT_MPEG4 == RKG_VID_SUB_FMT_MPEG4 &&
         VCODEC_WTAB_FMT_H263 == RKG_VID_SUB_FMT_H263 &&
         VCODEC_WTAB_FMT_MPEG2 == RKG_VID_SUB_FMT_MPEG2 &&
         VCODEC_WTAB_FMT_MPEG1 == RKG_VID_SUB_FMT_MPEG1 &&
         VCODEC_WTAB_FMT_VP8 == RKG_VID_SUB_FMT_VP8 &&
         VCODEC_WTAB_FMT_JPEG == RKG_VID_SUB_FMT_JPEG,
         "legacy format numbers differ from the kernel header");

   /* 格式号决定单元号；表外的格式号按单元 1。 */
   for (I = 0u; I < sizeof(map) / sizeof(map[0]); I++) {
      vcodec_wtab_init(&P, map[I].Format);
      CHECK(P.Unit == map[I].Unit, "format 0x%x: unit %u, expected %u",
            map[I].Format, P.Unit, map[I].Unit);
      CHECK(P.Format == map[I].Format, "format 0x%x: header format 0x%x",
            map[I].Format, P.Format);
   }

   /* 地址判定取共享头的地址表：单元 4 按格式选 MPEG 系与 VP8 两张，单元 5 一张。 */
   for (I = 0u; I < sizeof(addr) / sizeof(addr[0]); I++) {
      CHECK(vcodec_wtab_is_addr(addr[I].Format, addr[I].Reg) == addr[I].IsAddr,
            "is_addr(0x%x, 0x%x) = %u, expected %u", addr[I].Format,
            addr[I].Reg, vcodec_wtab_is_addr(addr[I].Format, addr[I].Reg),
            addr[I].IsAddr);
   }

   /* 单元 5 手写写表：17 条 0x004～0x044，0x024 标地址，值在预留区之外。 */
   vcodec_wtab_init(&P, VCODEC_WTAB_FMT_JPEG);
   for (I = 0u; I < 17u; I++) {
      uint16_t Reg = (uint16_t)(0x004u + I * 4u);

      if (Reg == 0x024u)
         CHECK(ADD_ADDR(&P, Reg, 0x30000000u) == VCODEC_WTAB_OK,
               "unit 5 add address 0x%x failed", Reg);
      else
         CHECK(ADD(&P, Reg, I) == VCODEC_WTAB_OK,
               "unit 5 add 0x%x failed", Reg);
   }
   expect_ok("unit 5 table", &P, RESV_START, RESV_SIZE);
   CHECK(P.Count == 17u, "unit 5 count %u", P.Count);
   CHECK(P.Entry[0].Reg == 0x004u && P.Entry[16].Reg == 0x044u,
         "unit 5 range 0x%x..0x%x", P.Entry[0].Reg, P.Entry[16].Reg);
}

static void
test_names (void)
{
   CHECK(vcodec_wtab_reason_name(VCODEC_WTAB_REJ_MAGIC)[0] == 'M' &&
         vcodec_wtab_reason_name(VCODEC_WTAB_REJ_MAGIC)[1] == 'A',
         "MAGIC name");
   CHECK(vcodec_wtab_reason_name(VCODEC_WTAB_REJ_IOVA_RESV)[0] == 'I',
         "IOVA_RESV name");
   CHECK(vcodec_wtab_reason_name(VCODEC_WTAB_OK)[0] == '?',
         "OK is not a reason");
   CHECK(vcodec_wtab_kind_name(VCODEC_WTAB_KIND_SOFT_RESET)[0] == 's' &&
         vcodec_wtab_kind_name(VCODEC_WTAB_KIND_SOFT_RESET)[1] == 'o',
         "soft-reset name");
   CHECK(vcodec_wtab_kind_name(VCODEC_WTAB_KIND_PERF_SELECT)[0] == 'p',
         "perf-select name");
   CHECK(vcodec_wtab_kind_name(VCODEC_WTAB_KIND_NOT_WRITABLE)[0] == 'n' &&
         vcodec_wtab_kind_name(VCODEC_WTAB_KIND_NOT_WRITABLE)[1] == 'o' &&
         vcodec_wtab_kind_name(VCODEC_WTAB_KIND_NOT_WRITABLE)[3] == '-',
         "not-writable name");
   CHECK(vcodec_wtab_kind_name(VCODEC_WTAB_KIND_NOT_ADDRESS)[0] == 'n' &&
         vcodec_wtab_kind_name(VCODEC_WTAB_KIND_NOT_ADDRESS)[4] == 'a',
         "not-address name");
   CHECK(vcodec_wtab_kind_name(VCODEC_WTAB_KIND_COUNT)[0] == '?',
         "unknown kind name");
}

int
main (void)
{
   test_init_and_add();
   test_add_full();
   test_sort();
   test_pass_cases();
   test_full_table();
   test_formats();
   test_header_rejects();
   test_entry_rejects();
   test_rule_order();
   test_unit2_tables();
   test_unit2_rejects();
   test_unit1_whitelist();
   test_address_tables();
   test_unit4_and_5();
   test_names();

   if (failures) {
      printf("vcodec_wtab: %d failure(s)\n", failures);
      return 1;
   }
   printf("vcodec_wtab: all passed\n");
   return 0;
}

