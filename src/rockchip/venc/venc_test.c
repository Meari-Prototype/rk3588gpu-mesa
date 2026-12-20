/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * venc_wtab 的单测：头与常量的核对、构造与排序、八步校验的每个原因码、可写
 * 区段表与地址表的不变量；寄存器字段的移位与掩码；NV12 输入与缓冲布局的换算，
 * 逐尺寸核算式、逐条核拒绝的入参；从 MPP 导入的数值表（缩放与量化、λ、AQ）的
 * 条数与落点；空写表与整表齐备（单元 3 两种格式各缺一条）；单元 6（JPEG 编码）
 * 的范围一步、四个控制寄存器的整表核对与两个单元的单元号不通用。全部在进程内
 * 运行，不访问硬件。
 * 文档：VID-ENC-H264
 */

#include <stdio.h>
#include <string.h>

#include "vepu580_regs.h"
#include "venc_h264.h"
#include "venc_jpeg.h"
#include "venc_wtab.h"

static int failures;

#define CHECK(cond) do {                                              \
   if (!(cond)) {                                                     \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
      failures++;                                                     \
   }                                                                  \
} while (0)

static uint32_t
expect_ok (const VENC_WTAB_PRIV *Priv)
{
   VENC_WTAB_ERROR Err;

   memset(&Err, 0xAA, sizeof(Err));
   uint32_t Ret = venc_wtab_check(Priv, 0ull, 0ull, &Err);
   CHECK(Ret == VENC_WTAB_OK);
   CHECK(Err.Code == VENC_WTAB_OK);
   CHECK(Err.Field == NULL);
   CHECK(Err.Entry == VENC_WTAB_NO_ENTRY);
   CHECK(Err.Entry2 == VENC_WTAB_NO_ENTRY);
   return Ret;
}

static uint32_t
expect_reject (VENC_WTAB_ERROR *Err, const VENC_WTAB_PRIV *Priv,
               uint64_t ResvStart, uint64_t ResvSize, uint32_t Code)
{
   uint32_t Ret;

   memset(Err, 0xAA, sizeof(*Err));
   Ret = venc_wtab_check(Priv, ResvStart, ResvSize, Err);
   if (Ret != Code) {
      printf("FAIL %s:%d: expect %s got %s\n", __FILE__, __LINE__,
             venc_wtab_reason_name(Code), venc_wtab_reason_name(Ret));
      failures++;
   }
   CHECK(Err->Code == Ret);
   return Ret;
}

/*
 * 把某个格式的可写区段整个写进 Priv：按偏移升序、每个偏移一条，地址条目带地址
 * 标志、其余按普通值。取值：地址条目取 AddrBase 加偏移（在预留区之外、上限之
 * 下），其余取偏移本身。返回写入的条数。
 *
 * 内核的整表齐备一步要求写表含本格式全部必需的可写寄存器，只写几条的表一律按
 * 原因码 3 拒绝；凡是要断言"某一条能通过"的用例，输入都得是整表。
 */
static uint32_t
full_writable (VENC_WTAB_PRIV *Priv, uint16_t Format, uint32_t AddrBase)
{
   uint32_t Count = 0u;
   uint32_t Reg;

   venc_wtab_init(Priv, Format);
   for (Reg = 0u; Reg <= 0xFFFCu; Reg += 4u) {
      uint32_t Ret;

      if (venc_wtab_writable_fmt(Format, Reg) == 0u)
         continue;
      if (venc_wtab_is_address(Reg) != 0u)
         Ret = venc_wtab_add_addr(Priv, (uint16_t)Reg, AddrBase + Reg, NULL);
      else
         Ret = venc_wtab_add(Priv, (uint16_t)Reg, Reg, NULL);
      CHECK(Ret == VENC_WTAB_OK);
      Count++;
   }
   return Count;
}

/* 改整表里某个偏移的值与标志（整表里一定有这一条）。 */
static void
set_entry (VENC_WTAB_PRIV *Priv, uint16_t Reg, uint32_t Value, uint16_t Flags)
{
   uint32_t I;

   for (I = 0u; I < Priv->Count; I++) {
      if (Priv->Entry[I].Reg == Reg) {
         Priv->Entry[I].Value = Value;
         Priv->Entry[I].Flags = Flags;
         return;
      }
   }
   printf("FAIL %s: 0x%04X missing\n", __FILE__, Reg);
   failures++;
}

/* 单元 3 的可写区段应覆盖 1341 个偏移。 */
static void
test_tables (void)
{
   uint32_t I;
   uint16_t First = 0u;
   uint16_t Last = 0u;
   uint32_t PrevLast = 0u;

   CHECK(venc_wtab_segment_count() == 29u);
   CHECK(venc_wtab_writable_count() == 1341u);
   CHECK(venc_wtab_address_count() == 32u);

   for (I = 0u; I < venc_wtab_segment_count(); I++) {
      CHECK(venc_wtab_segment(I, &First, &Last) == 1u);
      CHECK(First <= Last);
      CHECK((First & 3u) == 0u);
      CHECK((Last & 3u) == 0u);
      if (I != 0u)
         CHECK(First > PrevLast);
      PrevLast = Last;
   }
   /* 越界不写 First / Last。 */
   First = 0xBEEFu;
   Last = 0xBEEFu;
   CHECK(venc_wtab_segment(venc_wtab_segment_count(), &First, &Last) == 0u);
   CHECK(First == 0xBEEFu);
   CHECK(Last == 0xBEEFu);

   /* 看门狗在可写区段里；八个内核自管的偏移不在。 */
   CHECK(venc_wtab_writable(0x038u) == 1u);
   CHECK(venc_wtab_writable(0x000u) == 0u);
   CHECK(venc_wtab_writable(0x010u) == 0u);
   CHECK(venc_wtab_writable(0x014u) == 0u);
   CHECK(venc_wtab_writable(0x020u) == 0u);
   CHECK(venc_wtab_writable(0x024u) == 0u);
   CHECK(venc_wtab_writable(0x028u) == 0u);
   CHECK(venc_wtab_writable(0x02Cu) == 0u);
   CHECK(venc_wtab_writable(0x304u) == 0u);
   CHECK(venc_wtab_writable(0x3480u) == 0u);

   /* 地址表升序、都在可写区段里。 */
   CHECK(venc_wtab_address(0u) == 0x280u);
   CHECK(venc_wtab_address(23u) == 0x2DCu);
   CHECK(venc_wtab_address(24u) == 0x3050u);
   CHECK(venc_wtab_address(31u) == 0x306Cu);
   CHECK(venc_wtab_address(32u) == 0u);
   for (I = 0u; I < venc_wtab_address_count(); I++) {
      uint32_t Reg = venc_wtab_address(I);

      CHECK((Reg & 3u) == 0u);
      CHECK(venc_wtab_writable(Reg) == 1u);
      CHECK(venc_wtab_is_address(Reg) == 1u);
      if (I != 0u)
         CHECK(Reg > venc_wtab_address(I - 1u));
   }
   CHECK(venc_wtab_is_address(0x280u) == 1u);
   CHECK(venc_wtab_is_address(0x282u) == 0u);
   CHECK(venc_wtab_is_address(0x300u) == 0u);
}

static void
test_init (void)
{
   VENC_WTAB_PRIV Priv;
   VENC_WTAB_ERROR Err;

   memset(&Priv, 0xAA, sizeof(Priv));
   venc_wtab_init(&Priv, VENC_WTAB_FMT_H264E);
   CHECK(Priv.Magic == RKG_VID_SUB_PRIV_MAGIC);
   CHECK(Priv.Version == RKG_VID_SUB_PRIV_VERSION);
   CHECK(Priv.Unit == VENC_WTAB_UNIT_VEPU580);
   CHECK(Priv.Format == VENC_WTAB_FMT_H264E);
   CHECK(Priv.Count == 0u);
   CHECK(Priv.Flags == 0u);
   /* init 把整个结构清 0。 */
   CHECK(Priv.Entry[0].Reg == 0u);
   CHECK(Priv.Entry[VENC_WTAB_MAX_ENTRIES - 1u].Value == 0u);

   /* 刚 init 的头齐备但 0 条：第 2 步按条目数拒绝（空写表），原因码 4、字段
    * header.count、取值 0。 */
   expect_reject(&Err, &Priv, 0ull, 0ull, VENC_WTAB_REJ_COUNT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "header.count") == 0);
   CHECK(Err.Value == 0u);
   CHECK(Err.Entry == VENC_WTAB_NO_ENTRY);

   /* 空指针不得崩溃，按 MAGIC 拒绝。 */
   CHECK(venc_wtab_check(NULL, 0ull, 0ull, NULL) == VENC_WTAB_REJ_MAGIC);
   venc_wtab_init(NULL, VENC_WTAB_FMT_H264E);
}

/* 追加、排序：升序、相等保持先后。 */
static void
test_sort (void)
{
   VENC_WTAB_PRIV Priv;
   VENC_WTAB_ERROR Err;

   venc_wtab_init(&Priv, VENC_WTAB_FMT_H264E);
   CHECK(venc_wtab_add(&Priv, 0x300u, 1u, &Err) == VENC_WTAB_OK);
   CHECK(venc_wtab_add(&Priv, 0x038u, 2u, &Err) == VENC_WTAB_OK);
   CHECK(venc_wtab_add_addr(&Priv, 0x280u, 0x1000u, &Err) == VENC_WTAB_OK);
   CHECK(venc_wtab_add(&Priv, 0x1000u, 3u, &Err) == VENC_WTAB_OK);
   CHECK(venc_wtab_add(&Priv, 0x300u, 4u, &Err) == VENC_WTAB_OK);
   CHECK(Priv.Count == 5u);

   CHECK(Priv.Entry[2].Flags == RKG_VID_REG_F_IOVA);
   CHECK(Priv.Entry[0].Flags == 0u);

   venc_wtab_sort(&Priv);
   CHECK(Priv.Entry[0].Reg == 0x038u);
   CHECK(Priv.Entry[1].Reg == 0x280u);
   CHECK(Priv.Entry[1].Flags == RKG_VID_REG_F_IOVA);
   CHECK(Priv.Entry[2].Reg == 0x300u);
   CHECK(Priv.Entry[3].Reg == 0x300u);
   CHECK(Priv.Entry[2].Value == 1u);
   CHECK(Priv.Entry[3].Value == 4u);
   CHECK(Priv.Entry[4].Value == 3u);
   CHECK(Priv.Entry[4].Reg == 0x1000u);
   CHECK(Priv.Count == 5u);

   /* 追加不排序；finish 先排再核，重复会被查出来。 */
   CHECK(venc_wtab_finish(&Priv, 0ull, 0ull, &Err) == VENC_WTAB_REJ_DUP);
   CHECK(Err.Entry == 2u);
   CHECK(Err.Entry2 == 3u);
   CHECK(Priv.Entry[2].Reg == 0x300u);
   CHECK(Priv.Entry[3].Reg == 0x300u);
}

/* 整张可写表都写进去能通过；地址条目带标志。 */
static void
test_full_table (void)
{
   VENC_WTAB_PRIV Priv;
   VENC_WTAB_ERROR Err;
   uint32_t I;

   /* 扫遍 16 位的全部 4 字节偏移：区段之外一个都不可写。 */
   CHECK(full_writable(&Priv, VENC_WTAB_FMT_H264E, 0x2000u) == 1341u);
   CHECK(Priv.Count == 1341u);

   /* 追加时已按升序，核对与 finish 都通过。 */
   CHECK(venc_wtab_check(&Priv, 0ull, 0ull, &Err) == VENC_WTAB_OK);
   CHECK(venc_wtab_finish(&Priv, 0ull, 0ull, &Err) == VENC_WTAB_OK);
   for (I = 1u; I < Priv.Count; I++)
      CHECK(Priv.Entry[I - 1u].Reg < Priv.Entry[I].Reg);
   CHECK(Priv.Entry[0].Reg == 0x030u);
   CHECK(Priv.Entry[Priv.Count - 1u].Reg == 0x347Cu);
   CHECK(venc_wtab_complete(&Priv, NULL) == 1u);

   /* 少写一条（段中的 0x1074、段首的 0x030、末项 0x347C）：整表齐备按原因码 3
    * 拒绝并报缺的那一个偏移，字段名 entry.full_table、条目下标 -1、取值全 1；
    * 全覆盖核对报同一个偏移。 */
   {
      static const uint16_t Drop[] = { 0x1074u, 0x030u, 0x347Cu };
      VENC_WTAB_PRIV Short;
      uint32_t D;

      for (D = 0u; D < sizeof(Drop) / sizeof(Drop[0]); D++) {
         uint32_t Missing = 0u;
         uint32_t K = 0u;

         venc_wtab_init(&Short, VENC_WTAB_FMT_H264E);
         for (I = 0u; I < Priv.Count; I++) {
            if (Priv.Entry[I].Reg != Drop[D])
               Short.Entry[K++] = Priv.Entry[I];
         }
         Short.Count = (uint16_t)K;
         CHECK(K == 1340u);
         memset(&Err, 0xAA, sizeof(Err));
         CHECK(venc_wtab_finish(&Short, 0ull, 0ull, &Err) ==
               VENC_WTAB_REJ_FORMAT);
         CHECK(Err.Field != NULL && strcmp(Err.Field, "entry.full_table") == 0);
         CHECK(Err.Reg == Drop[D]);
         CHECK(Err.Entry == VENC_WTAB_NO_ENTRY);
         CHECK(Err.Value == 0xFFFFFFFFu);
         CHECK(venc_wtab_complete(&Short, &Missing) == 0u);
         CHECK(Missing == Drop[D]);
      }
   }
   CHECK(venc_wtab_complete(NULL, NULL) == 0u);
}

/*
 * HEVC（格式号 0x101）的可写表与核对：31 段 1419 个偏移。与 H.264 一张的差别只在
 * 参数段：HEVC 把 H.264 的 8×8 帧内代价阈值 0x1710～0x1718 与 ATR 段 0x1734～0x175C
 * 写成保留（少 10 个偏移），另有两个具名段 0x1B00～0x1B84 与 0x1C00～0x1CD4（帧内
 * 预分析的分类表与 Sobel 代价，多 88 个偏移）。地址表两种格式共用，核对走的是内核
 * 共享头同一份 RkgVidValidSubmit。
 */
static void
test_hevc_wtab (void)
{
   VENC_WTAB_PRIV Priv;
   VENC_WTAB_ERROR Err;
   uint32_t I;

   /* 按格式号的查表：H.264 一张 29 段 1341 个、HEVC 一张 31 段 1419 个；不带格式号
    * 的一组仍指 H.264 的表，取值不变。 */
   CHECK(venc_wtab_writable_count_fmt(VENC_WTAB_FMT_H264E) == 1341u);
   CHECK(venc_wtab_writable_count_fmt(VENC_WTAB_FMT_H265E) == 1419u);
   CHECK(venc_wtab_writable_count() == 1341u);
   CHECK(venc_wtab_segment_count_fmt(VENC_WTAB_FMT_H264E) == 29u);
   CHECK(venc_wtab_segment_count_fmt(VENC_WTAB_FMT_H265E) == 31u);
   CHECK(venc_wtab_segment_count() == 29u);

   /* 参数段的三处不同，四种组合逐个核。 */
   CHECK(venc_wtab_writable_fmt(VENC_WTAB_FMT_H265E, 0x1B00u) == 1u);
   CHECK(venc_wtab_writable_fmt(VENC_WTAB_FMT_H265E, 0x1710u) == 0u);
   CHECK(venc_wtab_writable_fmt(VENC_WTAB_FMT_H264E, 0x1B00u) == 0u);
   CHECK(venc_wtab_writable_fmt(VENC_WTAB_FMT_H264E, 0x1710u) == 1u);

   /* HEVC 两个具名段的四端与中间的保留字；H.264 段里仍有具名的 0x171C、0x1730、
    * 0x1760。 */
   CHECK(venc_wtab_writable_fmt(VENC_WTAB_FMT_H265E, 0x1B84u) == 1u);
   CHECK(venc_wtab_writable_fmt(VENC_WTAB_FMT_H265E, 0x1B88u) == 0u);
   CHECK(venc_wtab_writable_fmt(VENC_WTAB_FMT_H265E, 0x1BFCu) == 0u);
   CHECK(venc_wtab_writable_fmt(VENC_WTAB_FMT_H265E, 0x1C00u) == 1u);
   CHECK(venc_wtab_writable_fmt(VENC_WTAB_FMT_H265E, 0x1CD4u) == 1u);
   CHECK(venc_wtab_writable_fmt(VENC_WTAB_FMT_H265E, 0x1740u) == 0u);
   CHECK(venc_wtab_writable_fmt(VENC_WTAB_FMT_H265E, 0x171Cu) == 1u);
   CHECK(venc_wtab_writable_fmt(VENC_WTAB_FMT_H265E, 0x1730u) == 1u);
   CHECK(venc_wtab_writable_fmt(VENC_WTAB_FMT_H265E, 0x1760u) == 1u);
   /* 内核自管与段外的偏移两种格式都不可写。 */
   CHECK(venc_wtab_writable_fmt(VENC_WTAB_FMT_H265E, 0x304u) == 0u);
   CHECK(venc_wtab_writable_fmt(VENC_WTAB_FMT_H265E, 0x4000u) == 0u);

   /* 段表的四端与越界：HEVC 第 24 段是 0x1B00～0x1B84，越界不写 First / Last。 */
   {
      uint16_t First = 0u;
      uint16_t Last = 0u;

      CHECK(venc_wtab_segment_fmt(VENC_WTAB_FMT_H265E, 23u, &First, &Last) == 1u);
      CHECK(First == 0x1B00u);
      CHECK(Last == 0x1B84u);
      CHECK(venc_wtab_segment_fmt(VENC_WTAB_FMT_H265E, 30u, &First, &Last) == 1u);
      CHECK(First == 0x3080u);
      CHECK(Last == 0x347Cu);
      First = 0xBEEFu;
      Last = 0xBEEFu;
      CHECK(venc_wtab_segment_fmt(VENC_WTAB_FMT_H265E, 31u, &First, &Last) == 0u);
      CHECK(First == 0xBEEFu);
      CHECK(Last == 0xBEEFu);
   }

   /* 全 HEVC 表写进去：追加时已按升序，核对、finish 与全覆盖都通过，全覆盖按
    * Priv 头里的格式号选 HEVC 一张。 */
   CHECK(full_writable(&Priv, VENC_WTAB_FMT_H265E, 0x2000u) == 1419u);
   CHECK(Priv.Format == VENC_WTAB_FMT_H265E);
   CHECK(Priv.Count == 1419u);
   CHECK(venc_wtab_check(&Priv, 0ull, 0ull, &Err) == VENC_WTAB_OK);
   CHECK(venc_wtab_finish(&Priv, 0ull, 0ull, &Err) == VENC_WTAB_OK);
   CHECK(venc_wtab_complete(&Priv, NULL) == 1u);
   CHECK(Priv.Entry[0].Reg == 0x030u);
   CHECK(Priv.Entry[Priv.Count - 1u].Reg == 0x347Cu);

   /* 同一份去掉 HEVC 末段的 0x1CD4：整表齐备按原因码 3 拒绝并报缺的这一条，全覆盖
    * 核对报同一个偏移。 */
   {
      VENC_WTAB_PRIV Short;
      uint32_t Missing = 0u;
      uint32_t K = 0u;

      venc_wtab_init(&Short, VENC_WTAB_FMT_H265E);
      for (I = 0u; I < Priv.Count; I++) {
         if (Priv.Entry[I].Reg != 0x1CD4u)
            Short.Entry[K++] = Priv.Entry[I];
      }
      Short.Count = (uint16_t)K;
      CHECK(K == 1418u);
      memset(&Err, 0xAA, sizeof(Err));
      CHECK(venc_wtab_finish(&Short, 0ull, 0ull, &Err) == VENC_WTAB_REJ_FORMAT);
      CHECK(Err.Field != NULL && strcmp(Err.Field, "entry.full_table") == 0);
      CHECK(Err.Reg == 0x1CD4u);
      CHECK(Err.Entry == VENC_WTAB_NO_ENTRY);
      CHECK(Err.Value == 0xFFFFFFFFu);
      CHECK(venc_wtab_complete(&Short, &Missing) == 0u);
      CHECK(Missing == 0x1CD4u);
   }

   /* H.264 段里的 ATR 阈值 0x1740 在 HEVC 是保留字：按 KERNEL / not-writable 拒。 */
   venc_wtab_init(&Priv, VENC_WTAB_FMT_H265E);
   CHECK(venc_wtab_add(&Priv, 0x038u, 0u, &Err) == VENC_WTAB_OK);
   CHECK(venc_wtab_add(&Priv, 0x1740u, 0u, &Err) == VENC_WTAB_OK);
   expect_reject(&Err, &Priv, 0ull, 0ull, VENC_WTAB_REJ_KERNEL);
   CHECK(Err.Entry == 1u);
   CHECK(Err.Reg == 0x1740u);
   CHECK(Err.Kind == VENC_WTAB_KIND_NOT_WRITABLE);
   CHECK(Err.Kind == 6u);

   /* HEVC 的写表里含内核自管的 0x304：同样 not-writable。 */
   venc_wtab_init(&Priv, VENC_WTAB_FMT_H265E);
   CHECK(venc_wtab_add(&Priv, 0x304u, 0u, &Err) == VENC_WTAB_OK);
   expect_reject(&Err, &Priv, 0ull, 0ull, VENC_WTAB_REJ_KERNEL);
   CHECK(Err.Reg == 0x304u);
   CHECK(Err.Kind == VENC_WTAB_KIND_NOT_WRITABLE);

   /* 格式号 0x102：头一步就拒，字段 header.format、值 0x102。 */
   venc_wtab_init(&Priv, 0x102u);
   CHECK(Priv.Format == 0x102u);
   expect_reject(&Err, &Priv, 0ull, 0ull, VENC_WTAB_REJ_FORMAT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "header.format") == 0);
   CHECK(Err.Value == 0x102u);

   /* 地址表两种格式相同：HEVC 的地址条目同样判预留区与上限。整表里 OSD 的第 8
    * 个地址取预留区之外的 0x8000，两条地址范围都过。 */
   venc_wtab_init(&Priv, VENC_WTAB_FMT_H265E);
   CHECK(venc_wtab_add_addr(&Priv, 0x280u, 0x7000u, &Err) == VENC_WTAB_OK);
   expect_reject(&Err, &Priv, 0x7000ull, 0x2000ull, VENC_WTAB_REJ_IOVA_RESV);
   CHECK(Err.Reg == 0x280u);
   CHECK(Err.Value == 0x7000u);

   CHECK(full_writable(&Priv, VENC_WTAB_FMT_H265E, 0x2000u) == 1419u);
   set_entry(&Priv, 0x306Cu, 0x8000u, RKG_VID_REG_F_IOVA);
   expect_ok(&Priv);
}

static void
test_header_rejects (void)
{
   VENC_WTAB_PRIV Priv;
   VENC_WTAB_ERROR Err;

   venc_wtab_init(&Priv, VENC_WTAB_FMT_H264E);
   CHECK(venc_wtab_add(&Priv, 0x038u, 0u, &Err) == VENC_WTAB_OK);
   CHECK(venc_wtab_add(&Priv, 0x282u, 0u, &Err) == VENC_WTAB_OK);
   CHECK(venc_wtab_add(&Priv, 0x010u, 0u, &Err) == VENC_WTAB_OK);

   Priv.Magic = 0u;
   expect_reject(&Err, &Priv, 0ull, 0ull, VENC_WTAB_REJ_MAGIC);

   venc_wtab_init(&Priv, VENC_WTAB_FMT_H264E);
   Priv.Version = 2u;
   expect_reject(&Err, &Priv, 0ull, 0ull, VENC_WTAB_REJ_VERSION);

   venc_wtab_init(&Priv, VENC_WTAB_FMT_H264E);
   Priv.Unit = 1u;
   expect_reject(&Err, &Priv, 0ull, 0ull, VENC_WTAB_REJ_UNIT);

   venc_wtab_init(&Priv, 1u);
   expect_reject(&Err, &Priv, 0ull, 0ull, VENC_WTAB_REJ_FORMAT);

   venc_wtab_init(&Priv, VENC_WTAB_FMT_H264E);
   Priv.Flags = 1u;
   expect_reject(&Err, &Priv, 0ull, 0ull, VENC_WTAB_REJ_FLAGS);

   venc_wtab_init(&Priv, VENC_WTAB_FMT_H264E);
   Priv.Count = VENC_WTAB_MAX_ENTRIES + 1u;
   expect_reject(&Err, &Priv, 0ull, 0ull, VENC_WTAB_REJ_COUNT);
   CHECK(Err.Value == VENC_WTAB_MAX_ENTRIES + 1u);
}

/*
 * 头五个字段都通过时，先对全部条目判对齐，再判可写区段；单元 3 没有范围一步，与内核
 * RkgVidVencValidSubmit 相同：段外的偏移（含状态段 0x4000 与调色板之后的 0x3480）与
 * 内核自管的八个偏移都按 KERNEL / not-writable 拒绝。
 */
static void
test_entry_rejects (void)
{
   VENC_WTAB_PRIV Priv;
   VENC_WTAB_ERROR Err;

   venc_wtab_init(&Priv, VENC_WTAB_FMT_H264E);
   CHECK(venc_wtab_add(&Priv, 0x282u, 0u, &Err) == VENC_WTAB_OK);
   CHECK(venc_wtab_add(&Priv, 0x010u, 0u, &Err) == VENC_WTAB_OK);
   expect_reject(&Err, &Priv, 0ull, 0ull, VENC_WTAB_REJ_ALIGN);
   CHECK(Err.Entry == 0u);
   CHECK(Err.Reg == 0x282u);

   /* 第 0 条在段外、第 1 条不对齐：先报第 1 条的 ALIGN。 */
   venc_wtab_init(&Priv, VENC_WTAB_FMT_H264E);
   CHECK(venc_wtab_add(&Priv, 0x4000u, 0u, &Err) == VENC_WTAB_OK);
   CHECK(venc_wtab_add(&Priv, 0x282u, 0u, &Err) == VENC_WTAB_OK);
   expect_reject(&Err, &Priv, 0ull, 0ull, VENC_WTAB_REJ_ALIGN);
   CHECK(Err.Entry == 1u);
   CHECK(Err.Reg == 0x282u);

   /* 段外的偏移：调色板之后的 0x3480、状态段的 0x4000 与 0x5000、16 位的上限。 */
   {
      static const uint16_t Outside[] = { 0x3480u, 0x4000u, 0x5000u, 0xFFFCu };
      uint32_t I;

      for (I = 0u; I < sizeof(Outside) / sizeof(Outside[0]); I++) {
         venc_wtab_init(&Priv, VENC_WTAB_FMT_H264E);
         CHECK(venc_wtab_add(&Priv, 0x038u, 0u, &Err) == VENC_WTAB_OK);
         CHECK(venc_wtab_add(&Priv, Outside[I], 0u, &Err) == VENC_WTAB_OK);
         expect_reject(&Err, &Priv, 0ull, 0ull, VENC_WTAB_REJ_KERNEL);
         CHECK(Err.Code == 7u);
         CHECK(Err.Entry == 1u);
         CHECK(Err.Reg == Outside[I]);
         CHECK(Err.Kind == VENC_WTAB_KIND_NOT_WRITABLE);
      }
   }

   /* 内核自管的八个偏移：种类一律是 not-writable（6），与内核相同。 */
   {
      static const uint16_t Known[] = {
         0x000u, 0x010u, 0x014u, 0x020u, 0x024u, 0x028u, 0x02Cu, 0x304u,
      };
      uint32_t I;

      for (I = 0u; I < sizeof(Known) / sizeof(Known[0]); I++) {
         venc_wtab_init(&Priv, VENC_WTAB_FMT_H264E);
         CHECK(venc_wtab_add(&Priv, Known[I], 0u, &Err) == VENC_WTAB_OK);
         expect_reject(&Err, &Priv, 0ull, 0ull, VENC_WTAB_REJ_KERNEL);
         CHECK(Err.Entry == 0u);
         CHECK(Err.Reg == Known[I]);
         CHECK(Err.Kind == VENC_WTAB_KIND_NOT_WRITABLE);
         CHECK(Err.Kind == 6u);
      }
   }

   /* 区段之间的保留偏移：not-writable。 */
   venc_wtab_init(&Priv, VENC_WTAB_FMT_H264E);
   CHECK(venc_wtab_add(&Priv, 0x0060u, 0u, &Err) == VENC_WTAB_OK);
   expect_reject(&Err, &Priv, 0ull, 0ull, VENC_WTAB_REJ_KERNEL);
   CHECK(Err.Kind == VENC_WTAB_KIND_NOT_WRITABLE);
   CHECK(strcmp(venc_wtab_kind_name(Err.Kind), "not-writable") == 0);

   venc_wtab_init(&Priv, VENC_WTAB_FMT_H264E);
   CHECK(venc_wtab_add(&Priv, 0x0340u, 0u, &Err) == VENC_WTAB_OK);
   expect_reject(&Err, &Priv, 0ull, 0ull, VENC_WTAB_REJ_KERNEL);
   CHECK(Err.Kind == VENC_WTAB_KIND_NOT_WRITABLE);

   /* 条目的保留标志位。 */
   venc_wtab_init(&Priv, VENC_WTAB_FMT_H264E);
   CHECK(venc_wtab_add(&Priv, 0x038u, 0u, &Err) == VENC_WTAB_OK);
   Priv.Entry[0].Flags = 0x0002u;
   expect_reject(&Err, &Priv, 0ull, 0ull, VENC_WTAB_REJ_FLAGS);
   CHECK(Err.Entry == 0u);
   CHECK(Err.Value == 0x0002u);
   CHECK(strcmp(Err.Field, "entry.flags") == 0);
}

static void
test_address_rejects (void)
{
   VENC_WTAB_PRIV Priv;
   VENC_WTAB_ERROR Err;

   /* 标了地址但不在地址表里。 */
   venc_wtab_init(&Priv, VENC_WTAB_FMT_H264E);
   CHECK(venc_wtab_add_addr(&Priv, 0x300u, 0x1000u, &Err) == VENC_WTAB_OK);
   expect_reject(&Err, &Priv, 0ull, 0ull, VENC_WTAB_REJ_KERNEL);
   CHECK(Err.Entry == 0u);
   CHECK(Err.Kind == VENC_WTAB_KIND_NOT_ADDRESS);
   CHECK(strcmp(venc_wtab_kind_name(Err.Kind), "not-address") == 0);

   /* 地址上限与预留区。 */
   venc_wtab_init(&Priv, VENC_WTAB_FMT_H264E);
   CHECK(venc_wtab_add_addr(&Priv, 0x280u, VENC_WTAB_IOVA_LIMIT, &Err) ==
         VENC_WTAB_OK);
   expect_reject(&Err, &Priv, 0ull, 0ull, VENC_WTAB_REJ_IOVA_HI);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "entry.value") == 0);

   venc_wtab_init(&Priv, VENC_WTAB_FMT_H264E);
   CHECK(venc_wtab_add_addr(&Priv, 0x2DCu, 0x8000u, &Err) == VENC_WTAB_OK);
   expect_reject(&Err, &Priv, 0x7000ull, 0x2000ull, VENC_WTAB_REJ_IOVA_RESV);
   CHECK(Err.Value == 0x8000u);

   /* 预留区的两端：起点在内、终点不在。整表里 0x2DC 取预留区的终点 0x9000，不在
    * 预留区里，能通过。 */
   venc_wtab_init(&Priv, VENC_WTAB_FMT_H264E);
   CHECK(venc_wtab_add_addr(&Priv, 0x2DCu, 0x7000u, &Err) == VENC_WTAB_OK);
   expect_reject(&Err, &Priv, 0x7000ull, 0x2000ull, VENC_WTAB_REJ_IOVA_RESV);

   CHECK(full_writable(&Priv, VENC_WTAB_FMT_H264E, 0x2000u) == 1341u);
   set_entry(&Priv, 0x2DCu, 0x9000u, RKG_VID_REG_F_IOVA);
   expect_ok(&Priv);

   /* 值为 0 的地址条目能通过；不传 Err 也不崩。 */
   CHECK(full_writable(&Priv, VENC_WTAB_FMT_H264E, 0x2000u) == 1341u);
   set_entry(&Priv, 0x280u, 0u, 0u);
   CHECK(venc_wtab_check(&Priv, 0ull, 0ull, NULL) == VENC_WTAB_OK);
   CHECK(venc_wtab_add(NULL, 0x038u, 0u, NULL) == VENC_WTAB_REJ_MAGIC);
   CHECK(venc_wtab_add_addr(NULL, 0x280u, 0u, NULL) == VENC_WTAB_REJ_MAGIC);
}

/* 地址表里的寄存器没标地址、值非 0 时，同样判两条地址范围（内核共享头
 * video_wtab.h 第 7 步）；值为 0 表示这一路缓冲不用，能通过；地址表外的寄存器
 * 没标地址时，值不参与判定。 */
static void
test_address_unflagged (void)
{
   VENC_WTAB_PRIV Priv;
   VENC_WTAB_ERROR Err;

   venc_wtab_init(&Priv, VENC_WTAB_FMT_H264E);
   CHECK(venc_wtab_add(&Priv, 0x280u, VENC_WTAB_IOVA_LIMIT, &Err) ==
         VENC_WTAB_OK);
   expect_reject(&Err, &Priv, 0ull, 0ull, VENC_WTAB_REJ_IOVA_HI);
   CHECK(Err.Entry == 0u);
   CHECK(Err.Reg == 0x280u);
   CHECK(Err.Value == VENC_WTAB_IOVA_LIMIT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "entry.value") == 0);

   venc_wtab_init(&Priv, VENC_WTAB_FMT_H264E);
   CHECK(venc_wtab_add(&Priv, 0x306Cu, 0x7000u, &Err) == VENC_WTAB_OK);
   expect_reject(&Err, &Priv, 0x7000ull, 0x2000ull, VENC_WTAB_REJ_IOVA_RESV);
   CHECK(Err.Reg == 0x306Cu);
   CHECK(Err.Value == 0x7000u);

   /* 整表里 0x3050（OSD 的第一个地址）写 0、没标地址：这一路缓冲不用，能通过；
    * 0x300 不是地址寄存器，值不参与判定。 */
   CHECK(full_writable(&Priv, VENC_WTAB_FMT_H264E, 0x2000u) == 1341u);
   set_entry(&Priv, 0x3050u, 0u, 0u);
   set_entry(&Priv, 0x300u, 0xFFFFFFFFu, 0u);
   expect_ok(&Priv);

   /* 不对齐的偏移不在地址表里（地址表是段表，查询只认 4 字节偏移）。 */
   CHECK(venc_wtab_is_address(0x3052u) == 0u);
   CHECK(venc_wtab_is_address(0x2DEu) == 0u);
}

/* 表满：Count 已是 2048 时再追加返回 COUNT，已有条目不丢。 */
static void
test_full (void)
{
   VENC_WTAB_PRIV Priv;
   VENC_WTAB_ERROR Err;

   venc_wtab_init(&Priv, VENC_WTAB_FMT_H264E);
   Priv.Count = VENC_WTAB_MAX_ENTRIES;

   CHECK(venc_wtab_add(&Priv, 0x347Cu, 0u, &Err) == VENC_WTAB_REJ_COUNT);
   CHECK(Priv.Count == VENC_WTAB_MAX_ENTRIES);
   CHECK(Err.Value == VENC_WTAB_MAX_ENTRIES);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "header.count") == 0);

   CHECK(venc_wtab_add_addr(&Priv, 0x280u, 0u, NULL) == VENC_WTAB_REJ_COUNT);

   /* Count 越过上限时核对整条失败，不截断。 */
   Priv.Count = VENC_WTAB_MAX_ENTRIES + 1u;
   CHECK(venc_wtab_check(&Priv, 0ull, 0ull, &Err) == VENC_WTAB_REJ_COUNT);
}

static void
test_names (void)
{
   CHECK(strcmp(venc_wtab_reason_name(VENC_WTAB_REJ_MAGIC), "MAGIC") == 0);
   CHECK(strcmp(venc_wtab_reason_name(VENC_WTAB_REJ_IOVA_RESV), "IOVA_RESV") == 0);
   CHECK(strcmp(venc_wtab_reason_name(VENC_WTAB_REJ_KERNEL), "KERNEL") == 0);
   CHECK(strcmp(venc_wtab_reason_name(VENC_WTAB_REJ_RANGE), "RANGE") == 0);
   CHECK(strcmp(venc_wtab_reason_name(VENC_WTAB_REJ_TOTAL), "?") == 0);
   CHECK(strcmp(venc_wtab_kind_name(VENC_WTAB_KIND_NOT_WRITABLE), "not-writable") == 0);
   CHECK(strcmp(venc_wtab_kind_name(VENC_WTAB_KIND_NOT_ADDRESS), "not-address") == 0);
   CHECK(strcmp(venc_wtab_kind_name(0u), "?") == 0);
   CHECK(strcmp(venc_wtab_kind_name(8u), "?") == 0);
}

/*
 * 核一个寄存器字段：移位与掩码与期望相同，且这一段的边界值都能原样取回。
 * 掩码必须是连续的一段，最左边的位不越过 32 位。
 */
static void
check_field (const char *Name, uint32_t Shift, uint32_t Mask,
             uint32_t WantShift, uint32_t WantMask)
{
   if (Shift != WantShift || Mask != WantMask) {
      printf("FAIL %s: shift %u mask 0x%08X, want shift %u mask 0x%08X\n",
             Name, Shift, Mask, WantShift, WantMask);
      failures++;
      return;
   }

   CHECK(Shift < 32u);
   CHECK(Mask != 0u);
   CHECK((Mask & (Mask + 1u)) == 0u);
   CHECK(Mask <= (0xFFFFFFFFu >> Shift));

   /* 全 1 的寄存器取出的正是掩码；全 0 取出 0。 */
   CHECK(venc_reg_field_get(0xFFFFFFFFu, Shift, Mask) == Mask);
   CHECK(venc_reg_field_get(0u, Shift, Mask) == 0u);
   /* 写满得掩码左移到字段位置；写 0 只清掉这一段，其余位不动。 */
   CHECK(venc_reg_field_set(0u, Shift, Mask, 0xFFFFFFFFu) == (Mask << Shift));
   CHECK(venc_reg_field_set(0xFFFFFFFFu, Shift, Mask, 0u) == ~(Mask << Shift));
   /* 值超出一个位宽时按掩码截断：掩码加一落回 0。 */
   CHECK(venc_reg_field_set(0u, Shift, Mask, Mask + 1u) == 0u);
   /* 掩码本身是这一段能放进去的最大值。 */
   CHECK(venc_reg_field_set(0u, Shift, Mask, Mask) == (Mask << Shift));
   CHECK(venc_reg_field_get(venc_reg_field_set(0u, Shift, Mask, 1u),
                            Shift, Mask) == 1u);
}

/* 控制段：产品号、启动、中断、总线、看门狗、功能使能与核号各抽几个。 */
static void
test_regs_control (void)
{
   uint32_t Reg;

   CHECK(VENC_580_REG_ID == 0x0000u);
   CHECK(VENC_580_REG_IRQ_STATE == 0x002Cu);
   CHECK(VENC_580_REG_CORE == 0x005Cu);

   check_field("id.sub_ver", VENC_580_ID_SUB_VER_SHIFT,
               VENC_580_ID_SUB_VER_MASK, 0u, 0x000000FFu);
   check_field("id.cap", VENC_580_ID_CAP_SHIFT, VENC_580_ID_CAP_MASK,
               8u, 0x00000001u);
   check_field("id.fbc_cap", VENC_580_ID_FBC_CAP_SHIFT,
               VENC_580_ID_FBC_CAP_MASK, 21u, 0x00000003u);
   check_field("id.ip_id", VENC_580_ID_IP_ID_SHIFT, VENC_580_ID_IP_ID_MASK,
               24u, 0x000000FFu);

   check_field("start.cmd", VENC_580_START_CMD_SHIFT,
               VENC_580_START_CMD_MASK, 8u, 0x00000003u);
   check_field("clear.safe", VENC_580_CLEAR_SAFE_SHIFT,
               VENC_580_CLEAR_SAFE_MASK, 0u, 0x00000001u);

   /* 中断四表同布局：完成在第 0 位，看门狗在第 8 位，链表错在第 9 位。 */
   check_field("irq.done", VENC_580_IRQ_DONE_SHIFT, VENC_580_IRQ_DONE_MASK,
               0u, 0x00000001u);
   check_field("irq.stream_ovfl", VENC_580_IRQ_STREAM_OVFL_SHIFT,
               VENC_580_IRQ_STREAM_OVFL_MASK, 4u, 0x00000001u);
   check_field("irq.watchdog", VENC_580_IRQ_WATCHDOG_SHIFT,
               VENC_580_IRQ_WATCHDOG_MASK, 8u, 0x00000001u);
   check_field("irq.link_err", VENC_580_IRQ_LINK_ERR_SHIFT,
               VENC_580_IRQ_LINK_ERR_MASK, 9u, 0x00000001u);

   check_field("bus_map.edin_src", VENC_580_BUS_MAP_EDIN_SRC_SHIFT,
               VENC_580_BUS_MAP_EDIN_SRC_MASK, 4u, 0x0000000Fu);
   check_field("bus_map.afbc_bsize", VENC_580_BUS_MAP_AFBC_BSIZE_SHIFT,
               VENC_580_BUS_MAP_AFBC_BSIZE_MASK, 27u, 0x00000001u);
   check_field("bus_map.edin_rec_nfbc", VENC_580_BUS_MAP_EDIN_REC_NFBC_SHIFT,
               VENC_580_BUS_MAP_EDIN_REC_NFBC_MASK, 29u, 0x00000007u);

   check_field("watchdog.limit", VENC_580_WATCHDOG_LIMIT_SHIFT,
               VENC_580_WATCHDOG_LIMIT_MASK, 0u, 0x00FFFFFFu);
   check_field("watchdog.keep_load", VENC_580_WATCHDOG_KEEP_LOAD_SHIFT,
               VENC_580_WATCHDOG_KEEP_LOAD_MASK, 24u, 0x000000FFu);

   check_field("func.cke", VENC_580_FUNC_CKE_SHIFT, VENC_580_FUNC_CKE_MASK,
               0u, 0x00000001u);
   check_field("func.sram_ckg", VENC_580_FUNC_SRAM_CKG_SHIFT,
               VENC_580_FUNC_SRAM_CKG_MASK, 3u, 0x00000001u);
   check_field("core.index", VENC_580_CORE_INDEX_SHIFT,
               VENC_580_CORE_INDEX_MASK, 0u, 0x00000003u);

   /* 看门狗：50 ms 按每毫秒 2320 个单位是 116000，落在低 24 位里。 */
   Reg = venc_reg_field_set(0u, VENC_580_WATCHDOG_LIMIT_SHIFT,
                            VENC_580_WATCHDOG_LIMIT_MASK, 116000u);
   CHECK(Reg == 116000u);
   CHECK(venc_reg_field_get(Reg, VENC_580_WATCHDOG_LIMIT_SHIFT,
                            VENC_580_WATCHDOG_LIMIT_MASK) == 116000u);
   /* 低 24 位满了再加一位会被截断，不串到保留阈值的八位里。 */
   Reg = venc_reg_field_set(Reg, VENC_580_WATCHDOG_LIMIT_SHIFT,
                            VENC_580_WATCHDOG_LIMIT_MASK, 0x01000000u);
   CHECK(Reg == 0u);

   /* 中断状态全 1 时十路都算报出：读的每一位都在 0x3FF 之内。 */
   CHECK(venc_reg_field_get(0xFFFFFFFFu, VENC_580_IRQ_LINK_ERR_SHIFT,
                            VENC_580_IRQ_LINK_ERR_MASK) == 1u);
   CHECK((0x3FFu >> VENC_580_IRQ_LINK_ERR_SHIFT) == 1u);
}

/* 基础段：地址、尺寸与填充、输入格式、行距、码率开关、片切分、运动搜索与语法。 */
static void
test_regs_base (void)
{
   uint32_t Reg;
   uint32_t I;

   /* 二十四个地址寄存器：从 0x280 每 4 字节一个，到 0x2DC 为止，与地址表的前
    * 24 条逐项相同。 */
   CHECK(VENC_580_REG_ADDR_SRC_LUMA == 0x0280u);
   CHECK(VENC_580_REG_ADDR_SRC_CHROMA == 0x0284u);
   CHECK(VENC_580_REG_ADDR_REC_WRITE_HDR == 0x028Cu);
   CHECK(VENC_580_REG_ADDR_STREAM_TOP == 0x02B0u);
   CHECK(VENC_580_REG_ADDR_STREAM_START == 0x02BCu);
   CHECK(VENC_580_REG_ADDR_EBUF_BOTTOM == 0x02DCu);
   CHECK((VENC_580_REG_ADDR_EBUF_BOTTOM - VENC_580_REG_ADDR_SRC_LUMA) / 4u + 1u
         == 24u);
   CHECK(VENC_580_ADDR_SHIFT == 0u);
   CHECK(VENC_580_ADDR_MASK == 0xFFFFFFFFu);
   for (I = 0u; I < 24u; I++)
      CHECK(venc_wtab_address(I) == VENC_580_REG_ADDR_SRC_LUMA + I * 4u);

   check_field("syn.qp", VENC_580_SYN_QP_SHIFT, VENC_580_SYN_QP_MASK,
               8u, 0x0000003Fu);
   check_field("syn.scp", VENC_580_SYN_SCP_SHIFT, VENC_580_SYN_SCP_MASK,
               4u, 0x00000001u);
   check_field("syn.no_rec_fbc", VENC_580_SYN_NO_REC_FBC_SHIFT,
               VENC_580_SYN_NO_REC_FBC_MASK, 31u, 0x00000001u);

   check_field("size.wd8_m1", VENC_580_SIZE_WD8_M1_SHIFT,
               VENC_580_SIZE_WD8_M1_MASK, 0u, 0x000007FFu);
   check_field("size.hd8_m1", VENC_580_SIZE_HD8_M1_SHIFT,
               VENC_580_SIZE_HD8_M1_MASK, 16u, 0x000007FFu);
   check_field("fill.width", VENC_580_FILL_WIDTH_SHIFT,
               VENC_580_FILL_WIDTH_MASK, 0u, 0x0000003Fu);
   check_field("fill.height", VENC_580_FILL_HEIGHT_SHIFT,
               VENC_580_FILL_HEIGHT_MASK, 16u, 0x0000003Fu);

   check_field("src_fmt.cfmt", VENC_580_SRC_FMT_CFMT_SHIFT,
               VENC_580_SRC_FMT_CFMT_MASK, 2u, 0x0000000Fu);
   check_field("src_fmt.range", VENC_580_SRC_FMT_RANGE_SHIFT,
               VENC_580_SRC_FMT_RANGE_MASK, 6u, 0x00000001u);
   check_field("src_fmt.out", VENC_580_SRC_FMT_OUT_SHIFT,
               VENC_580_SRC_FMT_OUT_MASK, 7u, 0x00000001u);

   check_field("stride_y.stride", VENC_580_STRIDE_Y_STRIDE_SHIFT,
               VENC_580_STRIDE_Y_STRIDE_MASK, 0u, 0x0001FFFFu);
   check_field("stride_c.stride", VENC_580_STRIDE_C_STRIDE_SHIFT,
               VENC_580_STRIDE_C_STRIDE_MASK, 0u, 0x0000FFFFu);

   check_field("rate_ctl.en", VENC_580_RATE_CTL_EN_SHIFT,
               VENC_580_RATE_CTL_EN_MASK, 0u, 0x00000001u);
   check_field("rate.block_num", VENC_580_RATE_BLOCK_NUM_SHIFT,
               VENC_580_RATE_BLOCK_NUM_MASK, 12u, 0x000FFFFFu);
   check_field("rc_qp.max", VENC_580_RC_QP_MAX_SHIFT,
               VENC_580_RC_QP_MAX_MASK, 20u, 0x0000003Fu);

   check_field("slice_split.en", VENC_580_SLICE_SPLIT_EN_SHIFT,
               VENC_580_SLICE_SPLIT_EN_MASK, 0u, 0x00000001u);
   check_field("slice_split.flush", VENC_580_SLICE_SPLIT_FLUSH_SHIFT,
               VENC_580_SLICE_SPLIT_FLUSH_MASK, 15u, 0x00000001u);
   check_field("slice_split.max_m1", VENC_580_SLICE_SPLIT_MAX_M1_SHIFT,
               VENC_580_SLICE_SPLIT_MAX_M1_MASK, 16u, 0x00007FFFu);

   check_field("me_range.cme_h", VENC_580_ME_RANGE_CME_H_SHIFT,
               VENC_580_ME_RANGE_CME_H_MASK, 0u, 0x0000000Fu);
   check_field("me_range.rme_v", VENC_580_ME_RANGE_RME_V_SHIFT,
               VENC_580_ME_RANGE_RME_V_MASK, 11u, 0x00000007u);
   check_field("me_range.frame_delta", VENC_580_ME_RANGE_FRAME_DELTA_SHIFT,
               VENC_580_ME_RANGE_FRAME_DELTA_MASK, 16u, 0x0000FFFFu);

   check_field("me_cfg.pmv_h", VENC_580_ME_CFG_PMV_H_SHIFT,
               VENC_580_ME_CFG_PMV_H_MASK, 0u, 0x000000FFu);
   check_field("me_cfg.mv_limit", VENC_580_ME_CFG_MV_LIMIT_SHIFT,
               VENC_580_ME_CFG_MV_LIMIT_MASK, 16u, 0x00000003u);
   check_field("me_cfg.lvl4_override", VENC_580_ME_CFG_LVL4_OVERRIDE_SHIFT,
               VENC_580_ME_CFG_LVL4_OVERRIDE_MASK, 31u, 0x00000001u);

   check_field("nal.type", VENC_580_NAL_TYPE_SHIFT, VENC_580_NAL_TYPE_MASK,
               2u, 0x0000001Fu);
   check_field("sps.poc_lsb_minus4", VENC_580_SPS_POC_LSB_MINUS4_SHIFT,
               VENC_580_SPS_POC_LSB_MINUS4_MASK, 5u, 0x0000000Fu);
   check_field("pps.init_qp", VENC_580_PPS_INIT_QP_SHIFT,
               VENC_580_PPS_INIT_QP_MASK, 7u, 0x0000003Fu);
   check_field("pps.deblock_present", VENC_580_PPS_DEBLOCK_PRESENT_SHIFT,
               VENC_580_PPS_DEBLOCK_PRESENT_MASK, 24u, 0x00000001u);

   check_field("slice.type", VENC_580_SLICE_TYPE_SHIFT,
               VENC_580_SLICE_TYPE_MASK, 0u, 0x00000003u);
   check_field("slice.cabac_init_idc", VENC_580_SLICE_CABAC_INIT_IDC_SHIFT,
               VENC_580_SLICE_CABAC_INIT_IDC_MASK, 12u, 0x00000003u);
   check_field("slice.frame_num", VENC_580_SLICE_FRAME_NUM_SHIFT,
               VENC_580_SLICE_FRAME_NUM_MASK, 16u, 0x0000FFFFu);

   check_field("slice_id.idr_pic", VENC_580_SLICE_ID_IDR_PIC_SHIFT,
               VENC_580_SLICE_ID_IDR_PIC_MASK, 0u, 0x0000FFFFu);
   check_field("slice_id.poc_lsb", VENC_580_SLICE_ID_POC_LSB_SHIFT,
               VENC_580_SLICE_ID_POC_LSB_MASK, 16u, 0x0000FFFFu);

   /* 去块的两个偏移按厂商的顺序取位：beta 在 [6:3]，alpha 在 [10:7]；参考列表 0 修改
    * 占 [1:0]、[2]、[31:16]（TRM VEPU580_SYNT_SLI2_H264）。 */
   check_field("slice_ref.rodr_pic_idx", VENC_580_SLICE_REF_RODR_PIC_IDX_SHIFT,
               VENC_580_SLICE_REF_RODR_PIC_IDX_MASK, 0u, 0x00000003u);
   check_field("slice_ref.list0_rodr", VENC_580_SLICE_REF_LIST0_RODR_SHIFT,
               VENC_580_SLICE_REF_LIST0_RODR_MASK, 2u, 0x00000001u);
   check_field("slice_ref.beta_offset", VENC_580_SLICE_REF_BETA_OFFSET_SHIFT,
               VENC_580_SLICE_REF_BETA_OFFSET_MASK, 3u, 0x0000000Fu);
   check_field("slice_ref.alpha_offset", VENC_580_SLICE_REF_ALPHA_OFFSET_SHIFT,
               VENC_580_SLICE_REF_ALPHA_OFFSET_MASK, 7u, 0x0000000Fu);
   check_field("slice_ref.deblock_idc", VENC_580_SLICE_REF_DEBLOCK_IDC_SHIFT,
               VENC_580_SLICE_REF_DEBLOCK_IDC_MASK, 11u, 0x00000003u);
   check_field("slice_ref.rodr_pic_num", VENC_580_SLICE_REF_RODR_PIC_NUM_SHIFT,
               VENC_580_SLICE_REF_RODR_PIC_NUM_MASK, 16u, 0x0000FFFFu);

   check_field("mark0.no_output", VENC_580_MARK0_NO_OUTPUT_SHIFT,
               VENC_580_MARK0_NO_OUTPUT_MASK, 0u, 0x00000001u);
   check_field("mark0.long_term", VENC_580_MARK0_LONG_TERM_SHIFT,
               VENC_580_MARK0_LONG_TERM_MASK, 1u, 0x00000001u);
   check_field("mark0.adaptive", VENC_580_MARK0_ADAPTIVE_SHIFT,
               VENC_580_MARK0_ADAPTIVE_MASK, 2u, 0x00000001u);
   check_field("mark0.mmco4_pre", VENC_580_MARK0_MMCO4_PRE_SHIFT,
               VENC_580_MARK0_MMCO4_PRE_MASK, 3u, 0x00000001u);
   check_field("mark0.op0", VENC_580_MARK0_OP0_SHIFT,
               VENC_580_MARK0_OP0_MASK, 4u, 0x00000007u);
   check_field("mark0.arg0", VENC_580_MARK0_ARG0_SHIFT,
               VENC_580_MARK0_ARG0_MASK, 7u, 0x0000FFFFu);
   check_field("mark0.op1", VENC_580_MARK0_OP1_SHIFT,
               VENC_580_MARK0_OP1_MASK, 23u, 0x00000007u);
   check_field("mark0.op2", VENC_580_MARK0_OP2_SHIFT,
               VENC_580_MARK0_OP2_MASK, 26u, 0x00000007u);
   check_field("mark1.arg1", VENC_580_MARK1_ARG1_SHIFT,
               VENC_580_MARK1_ARG1_MASK, 0u, 0x0000FFFFu);
   check_field("mark1.arg2", VENC_580_MARK1_ARG2_SHIFT,
               VENC_580_MARK1_ARG2_MASK, 16u, 0x0000FFFFu);
   check_field("mark2.long_idx0", VENC_580_MARK2_LONG_IDX0_SHIFT,
               VENC_580_MARK2_LONG_IDX0_MASK, 0u, 0x0000000Fu);
   check_field("mark2.long_idx1", VENC_580_MARK2_LONG_IDX1_SHIFT,
               VENC_580_MARK2_LONG_IDX1_MASK, 4u, 0x0000000Fu);
   check_field("mark2.long_idx2", VENC_580_MARK2_LONG_IDX2_SHIFT,
               VENC_580_MARK2_LONG_IDX2_MASK, 8u, 0x0000000Fu);

   check_field("slice_cfg.mv_limit", VENC_580_SLICE_CFG_MV_LIMIT_SHIFT,
               VENC_580_SLICE_CFG_MV_LIMIT_MASK, 0u, 0x00003FFFu);
   check_field("slice_cfg.crs_en", VENC_580_SLICE_CFG_CRS_EN_SHIFT,
               VENC_580_SLICE_CFG_CRS_EN_MASK, 31u, 0x00000001u);

   /* 176×144：宽高都已是 16 的倍数，宽除以 8 减 1 是 21、高是 17。 */
   Reg = venc_reg_field_set(0u, VENC_580_SIZE_WD8_M1_SHIFT,
                            VENC_580_SIZE_WD8_M1_MASK, 176u / 8u - 1u);
   Reg = venc_reg_field_set(Reg, VENC_580_SIZE_HD8_M1_SHIFT,
                            VENC_580_SIZE_HD8_M1_MASK, 144u / 8u - 1u);
   CHECK(Reg == 0x00110015u);
   CHECK(venc_reg_field_get(Reg, VENC_580_SIZE_WD8_M1_SHIFT,
                            VENC_580_SIZE_WD8_M1_MASK) == 21u);
   CHECK(venc_reg_field_get(Reg, VENC_580_SIZE_HD8_M1_SHIFT,
                            VENC_580_SIZE_HD8_M1_MASK) == 17u);

   /* 4096×2304 是尺寸上限：宽高除以 8 减 1 都还装得进 11 位。 */
   CHECK((4096u / 8u - 1u) <= VENC_580_SIZE_WD8_M1_MASK);
   CHECK((2304u / 8u - 1u) <= VENC_580_SIZE_HD8_M1_MASK);

   /* QP 26 与起始码：写在 0x0300 的 13:8 与 bit4。 */
   Reg = venc_reg_field_set(0u, VENC_580_SYN_QP_SHIFT,
                            VENC_580_SYN_QP_MASK, 26u);
   Reg = venc_reg_field_set(Reg, VENC_580_SYN_SCP_SHIFT,
                            VENC_580_SYN_SCP_MASK, 1u);
   CHECK(Reg == 0x00001A10u);
   /* QP 的六位能放到 63；超出一个位宽的 64 被截断成 0。 */
   CHECK(venc_reg_field_set(0u, VENC_580_SYN_QP_SHIFT,
                            VENC_580_SYN_QP_MASK, 63u) == 0x00003F00u);
   CHECK(venc_reg_field_set(0u, VENC_580_SYN_QP_SHIFT,
                            VENC_580_SYN_QP_MASK, 64u) == 0u);
   CHECK(venc_reg_field_get(0x00003F00u, VENC_580_SYN_QP_SHIFT,
                            VENC_580_SYN_QP_MASK) == 63u);

   /* NV12 的格式号 6 与输出格式 1。 */
   Reg = venc_reg_field_set(0u, VENC_580_SRC_FMT_CFMT_SHIFT,
                            VENC_580_SRC_FMT_CFMT_MASK, 6u);
   Reg = venc_reg_field_set(Reg, VENC_580_SRC_FMT_OUT_SHIFT,
                            VENC_580_SRC_FMT_OUT_MASK, 1u);
   CHECK(Reg == 0x00000098u);
}

/* 状态段：八个寄存器的字段与几组读数。 */
static void
test_regs_status (void)
{
   uint32_t Reg;

   CHECK(VENC_580_REG_ST_LEN == 0x4000u);
   CHECK(VENC_580_REG_ST_STREAM == 0x402Cu);
   CHECK(VENC_580_REG_ST_SLICES == 0x4034u);

   check_field("st_len.bytes", VENC_580_ST_LEN_BYTES_SHIFT,
               VENC_580_ST_LEN_BYTES_MASK, 0u, 0xFFFFFFFFu);
   check_field("st_len_sse.len_high", VENC_580_ST_LEN_SSE_LEN_HIGH_SHIFT,
               VENC_580_ST_LEN_SSE_LEN_HIGH_MASK, 0u, 0x000000FFu);
   check_field("st_len_sse.sse_low", VENC_580_ST_LEN_SSE_SSE_LOW_SHIFT,
               VENC_580_ST_LEN_SSE_SSE_LOW_MASK, 16u, 0x0000FFFFu);
   check_field("st_sse.high", VENC_580_ST_SSE_HIGH_SHIFT,
               VENC_580_ST_SSE_HIGH_MASK, 0u, 0xFFFFFFFFu);
   check_field("st_qp.sum", VENC_580_ST_QP_SUM_SHIFT,
               VENC_580_ST_QP_SUM_MASK, 0u, 0xFFFFFFFFu);
   check_field("st_state.encoding", VENC_580_ST_STATE_ENCODING_SHIFT,
               VENC_580_ST_STATE_ENCODING_MASK, 0u, 0x00000003u);
   check_field("st_stream.overflow", VENC_580_ST_STREAM_OVERFLOW_SHIFT,
               VENC_580_ST_STREAM_OVERFLOW_MASK, 0u, 0x00000001u);
   check_field("st_stream.address", VENC_580_ST_STREAM_ADDRESS_SHIFT,
               VENC_580_ST_STREAM_ADDRESS_MASK, 3u, 0x0FFFFFFFu);
   check_field("st_bus.read_err", VENC_580_ST_BUS_READ_ERR_SHIFT,
               VENC_580_ST_BUS_READ_ERR_MASK, 24u, 0x0000007Fu);
   check_field("st_slices.count", VENC_580_ST_SLICES_COUNT_SHIFT,
               VENC_580_ST_SLICES_COUNT_MASK, 0u, 0x0000003Fu);

   /* 本帧 20,000 字节；码流写指针落在预留区起点 0x200000，字段是 30:3 的 28 位。 */
   Reg = 20000u;
   CHECK(venc_reg_field_get(Reg, VENC_580_ST_LEN_BYTES_SHIFT,
                            VENC_580_ST_LEN_BYTES_MASK) == 20000u);
   Reg = venc_reg_field_set(0u, VENC_580_ST_STREAM_ADDRESS_SHIFT,
                            VENC_580_ST_STREAM_ADDRESS_MASK, 0x00200000u);
   CHECK(Reg == 0x01000000u);
   CHECK(venc_reg_field_get(Reg, VENC_580_ST_STREAM_OVERFLOW_SHIFT,
                            VENC_580_ST_STREAM_OVERFLOW_MASK) == 0u);
   CHECK(venc_reg_field_get(Reg, VENC_580_ST_STREAM_ADDRESS_SHIFT,
                            VENC_580_ST_STREAM_ADDRESS_MASK) == 0x00200000u);

   /* 溢出位与地址同时有效：置 bit0 之后地址不变。 */
   Reg |= 1u;
   CHECK(venc_reg_field_get(Reg, VENC_580_ST_STREAM_OVERFLOW_SHIFT,
                            VENC_580_ST_STREAM_OVERFLOW_MASK) == 1u);
   CHECK(venc_reg_field_get(Reg, VENC_580_ST_STREAM_ADDRESS_SHIFT,
                            VENC_580_ST_STREAM_ADDRESS_MASK) == 0x00200000u);

   /* 28 位的两端：第 28 位放不进去，最大值 0x0FFFFFFF 写成 0x7FFFFFF8。 */
   CHECK(venc_reg_field_set(0u, VENC_580_ST_STREAM_ADDRESS_SHIFT,
                            VENC_580_ST_STREAM_ADDRESS_MASK,
                            0x10000000u) == 0u);
   CHECK(venc_reg_field_set(0u, VENC_580_ST_STREAM_ADDRESS_SHIFT,
                            VENC_580_ST_STREAM_ADDRESS_MASK,
                            0x0FFFFFFFu) == 0x7FFFFFF8u);

   /* 全 1 的状态读数：编码状态 3、片数 63、读错计数 127、长度 0xFFFFFFFF。 */
   CHECK(venc_reg_field_get(0xFFFFFFFFu, VENC_580_ST_STATE_ENCODING_SHIFT,
                            VENC_580_ST_STATE_ENCODING_MASK) == 3u);
   CHECK(venc_reg_field_get(0xFFFFFFFFu, VENC_580_ST_SLICES_COUNT_SHIFT,
                            VENC_580_ST_SLICES_COUNT_MASK) == 63u);
   CHECK(venc_reg_field_get(0xFFFFFFFFu, VENC_580_ST_BUS_READ_ERR_SHIFT,
                            VENC_580_ST_BUS_READ_ERR_MASK) == 127u);
   CHECK(venc_reg_field_get(0xFFFFFFFFu, VENC_580_ST_LEN_BYTES_SHIFT,
                            VENC_580_ST_LEN_BYTES_MASK) == 0xFFFFFFFFu);
}

/*
 * 后半五段：先核每段的寄存器偏移表（都在可写区段里、升序、4 字节对齐），再抽
 * 几个字段核移位与掩码，最后核 0 与 0xFFFFFFFF 两个边界，以及厂商表里的真实
 * 取值。偏移表就是写表要写的偏移。
 */

/* 码率段：QP 调整、偏差阈值、ROI 的 QP、活动度、AQ、模式判决的阈值、KLUT。 */
static const uint16_t venc_rate_regs[] = {
    0x1000, 0x1004, 0x1008, 0x100C, 0x1010, 0x1014, 0x1018, 0x101C, 0x1020,
    0x1024, 0x1028, 0x1030, 0x1034, 0x1038, 0x103C, 0x1040, 0x1044, 0x1048,
    0x104C, 0x1050, 0x1054, 0x1058, 0x105C, 0x1060, 0x1070, 0x1074, 0x1080,
    0x1084, 0x1088, 0x108C, 0x1090, 0x1094, 0x1098, 0x109C, 0x10A0, 0x10A4,
    0x10A8, 0x10AC, 0x10B0, 0x10B4, 0x10B8, 0x10BC, 0x10C0, 0x10C4, 0x10C8,
    0x10CC, 0x10D0, 0x10D4, 0x10D8, 0x10DC, 0x10E0,
};

/* 参数段：帧内代价、量化偏置、自适应变换、运动搜索的 SQI、逐 QP 的两张表。 */
static const uint16_t venc_param_regs[] = {
    0x1700, 0x1704, 0x1708, 0x170C, 0x1710, 0x1714, 0x1718, 0x171C, 0x1720,
    0x1724, 0x1728, 0x1730, 0x1740, 0x1744, 0x1748, 0x174C, 0x1750, 0x1754,
    0x1758, 0x1760, 0x1764, 0x1768, 0x176C, 0x1770, 0x1774, 0x1778, 0x177C,
    0x1800, 0x1900,
};

/* RDO 段：四种块大小、三种预测方式与 atf 各档的阈值与权重。 */
static const uint16_t venc_rdo_regs[] = {
    0x2000, 0x2004, 0x2008, 0x200C, 0x2010, 0x2014, 0x2018, 0x201C, 0x2020,
    0x2024, 0x2028, 0x202C, 0x2030, 0x2034, 0x2038, 0x203C, 0x2040, 0x2044,
    0x2048, 0x204C, 0x2050, 0x2054, 0x2058, 0x205C, 0x2060, 0x2064, 0x2068,
    0x206C, 0x2070, 0x2074, 0x2078, 0x207C, 0x2080, 0x2084, 0x2088, 0x208C,
    0x2090, 0x2094, 0x2098, 0x209C, 0x20A0, 0x20A4, 0x20A8, 0x20AC, 0x20B0,
    0x20B4, 0x20B8, 0x20BC, 0x20C0, 0x20C4, 0x20C8, 0x20CC, 0x20D0, 0x20D4,
    0x20D8, 0x20DC, 0x20E0, 0x20E4, 0x20E8, 0x20EC, 0x20F0, 0x20F4, 0x20F8,
    0x20FC, 0x2100, 0x2104, 0x2108, 0x210C, 0x2110, 0x2114, 0x2118, 0x211C,
    0x2120, 0x2124, 0x2128, 0x212C, 0x2130, 0x2134, 0x2138, 0x213C, 0x2140,
    0x2144, 0x2148, 0x214C, 0x2150, 0x2154, 0x2158, 0x215C, 0x2160, 0x2164,
    0x2168, 0x216C, 0x2170, 0x2174, 0x2178, 0x217C, 0x2180, 0x2184, 0x2188,
    0x218C, 0x2190, 0x2194, 0x2198, 0x219C, 0x21A0, 0x21A4, 0x21A8, 0x21AC,
    0x21B0, 0x21B4, 0x21B8, 0x21BC, 0x21C0, 0x21C4, 0x21C8, 0x21CC, 0x21D0,
    0x21D4, 0x21D8, 0x21DC, 0x21E0, 0x21E4,
};

/* 缩放段：六个缩放列表与量化表的起点（各覆盖一段），末尾七项各一个寄存器。 */
static const uint16_t venc_scl_regs[] = {
    0x2200, 0x2280, 0x2300, 0x2380, 0x2400, 0x2480, 0x2500, 0x2C80, 0x2C84,
    0x2C88, 0x2C8C, 0x2C90, 0x2C94, 0x2C98,
};

/* OSD 段：反色、区域的位置与地址；调色板从 0x3080 起另算。 */
static const uint16_t venc_osd_regs[] = {
    0x3000, 0x3004, 0x3008, 0x3010, 0x3014, 0x3018, 0x301C, 0x3020, 0x3024,
    0x3028, 0x302C, 0x3030, 0x3034, 0x3038, 0x303C, 0x3040, 0x3044, 0x3048,
    0x304C, 0x3050, 0x3054, 0x3058, 0x305C, 0x3060, 0x3064, 0x3068, 0x306C,
    0x3080,
};

static void
check_register_list (const uint16_t *Regs, uint32_t Count, uint32_t First,
                     uint32_t Last)
{
   uint32_t I;

   for (I = 0u; I < Count; I++) {
      CHECK(Regs[I] >= First);
      CHECK(Regs[I] <= Last);
      CHECK((Regs[I] & 3u) == 0u);
      CHECK(venc_wtab_writable(Regs[I]) == 1u);
      if (I != 0u)
         CHECK(Regs[I] > Regs[I - 1u]);
   }
}

static void
test_regs_rate (void)
{
   const uint32_t Count = sizeof(venc_rate_regs) / sizeof(venc_rate_regs[0]);
   uint32_t Reg;

   CHECK(VENC_580_REG_RC_ADJ0 == 0x1000u);
   CHECK(VENC_580_REG_RC_AQ_THD0 == 0x1044u);
   CHECK(VENC_580_REG_RC_AQ_STEP3 == 0x1060u);
   CHECK(VENC_580_REG_RC_KLUT_W34 == 0x10E0u);
   CHECK(Count == 51u);
   check_register_list(venc_rate_regs, Count, 0x1000u, 0x10E0u);

   check_field("rc_adj.qp0", VENC_580_RC_ADJ_QP0_SHIFT,
               VENC_580_RC_ADJ_QP0_MASK, 0u, 0x0000001Fu);
   check_field("rc_adj.qp4", VENC_580_RC_ADJ_QP4_SHIFT,
               VENC_580_RC_ADJ_QP4_MASK, 20u, 0x0000001Fu);
   check_field("rc_adj.qp8", VENC_580_RC_ADJ_QP8_SHIFT,
               VENC_580_RC_ADJ_QP8_MASK, 15u, 0x0000001Fu);
   check_field("rc_roi.min0", VENC_580_RC_ROI_MIN0_SHIFT,
               VENC_580_RC_ROI_MIN0_MASK, 0u, 0x0000003Fu);
   check_field("rc_roi.max7", VENC_580_RC_ROI_MAX7_SHIFT,
               VENC_580_RC_ROI_MAX7_MASK, 0u, 0x0000003Fu);
   check_field("rc_roi.qpmap_mode", VENC_580_RC_ROI_QPMAP_MODE_SHIFT,
               VENC_580_RC_ROI_QPMAP_MODE_MASK, 30u, 0x00000003u);
   check_field("rc_klut.w0", VENC_580_RC_KLUT_W0_SHIFT,
               VENC_580_RC_KLUT_W0_MASK, 0u, 0x0003FFFFu);
   check_field("rc_klut.w1_low", VENC_580_RC_KLUT_W1_LOW_SHIFT,
               VENC_580_RC_KLUT_W1_LOW_MASK, 23u, 0x000001FFu);
   check_field("rc_klut.w1_high", VENC_580_RC_KLUT_W1_HIGH_SHIFT,
               VENC_580_RC_KLUT_W1_HIGH_MASK, 0u, 0x000001FFu);
   check_field("rc_klut.w2", VENC_580_RC_KLUT_W2_SHIFT,
               VENC_580_RC_KLUT_W2_MASK, 14u, 0x0003FFFFu);
   check_field("rc_klut.w34_high", VENC_580_RC_KLUT_W34_HIGH_SHIFT,
               VENC_580_RC_KLUT_W34_HIGH_MASK, 0u, 0x000001FFu);

   /* QP 调整 -2 的五位补码是 0x1E；33 装不进五个位，按掩码截断成 1。 */
   Reg = venc_reg_field_set(0u, VENC_580_RC_ADJ_QP0_SHIFT,
                            VENC_580_RC_ADJ_QP0_MASK, 0x1Eu);
   CHECK(Reg == 0x0000001Eu);
   CHECK(venc_reg_field_set(0u, VENC_580_RC_ADJ_QP0_SHIFT,
                            VENC_580_RC_ADJ_QP0_MASK, 33u) == 1u);
   /* 全 0 与全 1 的读数。 */
   CHECK(venc_reg_field_get(0u, VENC_580_RC_KLUT_W1_LOW_SHIFT,
                            VENC_580_RC_KLUT_W1_LOW_MASK) == 0u);
   CHECK(venc_reg_field_get(0xFFFFFFFFu, VENC_580_RC_ROI_MAX0_SHIFT,
                            VENC_580_RC_ROI_MAX0_MASK) == 63u);
   CHECK(venc_reg_field_get(0xFFFFFFFFu, VENC_580_RC_ROI_QPMAP_MODE_SHIFT,
                            VENC_580_RC_ROI_QPMAP_MODE_MASK) == 3u);
   CHECK(venc_reg_field_get(0xFFFFFFFFu, VENC_580_RC_KLUT_W0_SHIFT,
                            VENC_580_RC_KLUT_W0_MASK) == 0x0003FFFFu);
   /* 一个 18 位的权重拆成低九位与高九位：两处合起来就是整权重。 */
   Reg = venc_reg_field_set(0u, VENC_580_RC_KLUT_W1_HIGH_SHIFT,
                            VENC_580_RC_KLUT_W1_HIGH_MASK, 0x1FFu);
   CHECK(Reg == 0x000001FFu);
   CHECK((((Reg & 0x1FFu) << 9) | 0x1FFu) == 0x0003FFFFu);
}

static void
test_regs_param (void)
{
   const uint32_t Count = sizeof(venc_param_regs) / sizeof(venc_param_regs[0]);

   CHECK(VENC_580_REG_PARAM_INTRA4_COST_THD0 == 0x1700u);
   CHECK(VENC_580_REG_PARAM_QUANT_BIAS == 0x1730u);
   CHECK(VENC_580_REG_PARAM_MEI_CFG == 0x1760u);
   CHECK(VENC_580_REG_PARAM_IPRD_WGT == 0x1800u);
   CHECK(VENC_580_REG_PARAM_RDO_LAMBDA == 0x1900u);
   CHECK(Count == 29u);
   check_register_list(venc_param_regs, Count, 0x1700u, 0x19CCu);

   /* 逐 QP 的两张表各五十二个字，从起点每 4 字节一个，末项就是区段的终点。 */
   CHECK(VENC_580_REG_PARAM_IPRD_WGT + 51u * 4u == 0x18CCu);
   CHECK(VENC_580_REG_PARAM_RDO_LAMBDA + 51u * 4u == 0x19CCu);
   CHECK(venc_wtab_writable(0x18CCu) == 1u);
   CHECK(venc_wtab_writable(0x19CCu) == 1u);

   check_field("param.intra4_thd0", VENC_580_PARAM_INTRA4_COST_THD0_SHIFT,
               VENC_580_PARAM_INTRA4_COST_THD0_MASK, 0u, 0x00000FFFu);
   check_field("param.intra4_thd1", VENC_580_PARAM_INTRA4_COST_THD1_SHIFT,
               VENC_580_PARAM_INTRA4_COST_THD1_MASK, 16u, 0x00000FFFu);
   check_field("param.chroma_wgt3", VENC_580_PARAM_CHROMA_COST_WGT3_SHIFT,
               VENC_580_PARAM_CHROMA_COST_WGT3_MASK, 24u, 0x000000FFu);
   check_field("param.quant_bias_p", VENC_580_PARAM_QUANT_BIAS_P_SHIFT,
               VENC_580_PARAM_QUANT_BIAS_P_MASK, 10u, 0x000003FFu);
   check_field("param.atr_thd_qp", VENC_580_PARAM_ATR_THD_QP_SHIFT,
               VENC_580_PARAM_ATR_THD_QP_MASK, 16u, 0x0000003Fu);
   check_field("param.mei_pmv_num", VENC_580_PARAM_MEI_PMV_NUM_SHIFT,
               VENC_580_PARAM_MEI_PMV_NUM_MASK, 8u, 0x00000003u);
   check_field("param.mei_mvd_thd2", VENC_580_PARAM_MEI_MVD_THD2_SHIFT,
               VENC_580_PARAM_MEI_MVD_THD2_MASK, 20u, 0x000001FFu);
   check_field("param.rime_mvd_thd1", VENC_580_PARAM_RIME_MVD_THD1_SHIFT,
               VENC_580_PARAM_RIME_MVD_THD1_MASK, 24u, 0x0000000Fu);
   check_field("param.move_lambda", VENC_580_PARAM_ME_MOVE_LAMBDA_SHIFT,
               VENC_580_PARAM_ME_MOVE_LAMBDA_MASK, 16u, 0x0000000Fu);

   /* 厂商的 λ 表里 QP 0 的那一项是 0x0E：整寄存器宽，原样取出。 */
   CHECK(venc_reg_field_get(0x0000000Eu, VENC_580_PARAM_RDO_LAMBDA_SHIFT,
                            VENC_580_PARAM_RDO_LAMBDA_MASK) == 0x0Eu);
   /* 全 1 与全 0 的读数。 */
   CHECK(venc_reg_field_get(0xFFFFFFFFu, VENC_580_PARAM_RDO_LAMBDA_SHIFT,
                            VENC_580_PARAM_RDO_LAMBDA_MASK) == 0xFFFFFFFFu);
   CHECK(venc_reg_field_get(0xFFFFFFFFu, VENC_580_PARAM_INTRA4_COST_THD1_SHIFT,
                            VENC_580_PARAM_INTRA4_COST_THD1_MASK) == 0xFFFu);
   CHECK(venc_reg_field_get(0u, VENC_580_PARAM_MEI_MVD_THD2_SHIFT,
                            VENC_580_PARAM_MEI_MVD_THD2_MASK) == 0u);
   /* 阈值是十二位：0x1000 装不进，写进去是 0。 */
   CHECK(venc_reg_field_set(0u, VENC_580_PARAM_ATR_THD0_SHIFT,
                            VENC_580_PARAM_ATR_THD0_MASK, 0x1000u) == 0u);
}

static void
test_regs_rdo (void)
{
   const uint32_t Count = sizeof(venc_rdo_regs) / sizeof(venc_rdo_regs[0]);
   uint32_t Reg;

   CHECK(VENC_580_REG_RDO_ATF_PSKIP == 0x2000u);
   CHECK(VENC_580_REG_RDO_BLK64_INTER_CIME_THD0 == 0x2004u);
   CHECK(VENC_580_REG_RDO_SPLIT_BLK32_THD2 == 0x21C8u);
   CHECK(VENC_580_REG_RDO_PRE_INTRA16_WGT == 0x21E4u);
   CHECK(Count == 122u);
   check_register_list(venc_rdo_regs, Count, 0x2000u, 0x21E4u);

   check_field("rdo.atf_pskip", VENC_580_RDO_ATF_PSKIP_SHIFT,
               VENC_580_RDO_ATF_PSKIP_MASK, 0u, 0x00000001u);
   check_field("rdo.blk64_cime_thd1", VENC_580_RDO_BLK64_INTER_CIME_THD1_SHIFT,
               VENC_580_RDO_BLK64_INTER_CIME_THD1_MASK, 16u, 0x00000FFFu);
   check_field("rdo.blk64_skip_cime_thd3",
               VENC_580_RDO_BLK64_SKIP_CIME_THD3_SHIFT,
               VENC_580_RDO_BLK64_SKIP_CIME_THD3_MASK, 16u, 0x00000FFFu);
   check_field("rdo.blk64_skip_wgt03", VENC_580_RDO_BLK64_SKIP_WGT03_SHIFT,
               VENC_580_RDO_BLK64_SKIP_WGT03_MASK, 24u, 0x000000FFu);
   check_field("rdo.split_blk64_thd5_m1", VENC_580_RDO_SPLIT_BLK64_THD5_M1_SHIFT,
               VENC_580_RDO_SPLIT_BLK64_THD5_M1_MASK, 24u, 0x0000000Fu);
   check_field("rdo.split_blk32_thd3", VENC_580_RDO_SPLIT_BLK32_THD3_SHIFT,
               VENC_580_RDO_SPLIT_BLK32_THD3_MASK, 16u, 0x00000003u);
   check_field("rdo.split_blk32_thd6_m1", VENC_580_RDO_SPLIT_BLK32_THD6_M1_SHIFT,
               VENC_580_RDO_SPLIT_BLK32_THD6_M1_MASK, 28u, 0x00000003u);
   check_field("rdo.pre_intra32_mode_th", VENC_580_RDO_PRE_INTRA32_MODE_TH_SHIFT,
               VENC_580_RDO_PRE_INTRA32_MODE_TH_MASK, 29u, 0x00000007u);
   check_field("rdo.pre_intra16_wgt01", VENC_580_RDO_PRE_INTRA16_WGT01_SHIFT,
               VENC_580_RDO_PRE_INTRA16_WGT01_MASK, 16u, 0x000000FFu);

   /* 厂商在 0x21D8 的 29 位起放三位模式阈值：全 1 读数是 7，置 8 被截断成 0。 */
   CHECK(venc_reg_field_get(0xFFFFFFFFu, VENC_580_RDO_PRE_INTRA32_MODE_TH_SHIFT,
                            VENC_580_RDO_PRE_INTRA32_MODE_TH_MASK) == 7u);
   CHECK(venc_reg_field_set(0u, VENC_580_RDO_PRE_INTRA32_MODE_TH_SHIFT,
                            VENC_580_RDO_PRE_INTRA32_MODE_TH_MASK, 8u) == 0u);
   /* 0x21C0 的后四档各四位：全 1 的读数是 15；0x21C8 的同名项各两位，是 3。 */
   CHECK(venc_reg_field_get(0xFFFFFFFFu, VENC_580_RDO_SPLIT_BLK64_THD3_SHIFT,
                            VENC_580_RDO_SPLIT_BLK64_THD3_MASK) == 15u);
   CHECK(venc_reg_field_get(0xFFFFFFFFu, VENC_580_RDO_SPLIT_BLK32_THD4_SHIFT,
                            VENC_580_RDO_SPLIT_BLK32_THD4_MASK) == 3u);
   /* 0 的读数：两位的档位全 0 时取出 0，邻近的保留位不参与。 */
   CHECK(venc_reg_field_get(0u, VENC_580_RDO_SPLIT_BLK32_THD5_M1_SHIFT,
                            VENC_580_RDO_SPLIT_BLK32_THD5_M1_MASK) == 0u);
   /* 0x2004 的两个阈值：低 12 位一个、16 位起一个，中间四位不访问。 */
   Reg = venc_reg_field_set(0u, VENC_580_RDO_BLK64_INTER_CIME_THD0_SHIFT,
                            VENC_580_RDO_BLK64_INTER_CIME_THD0_MASK, 0x123u);
   Reg = venc_reg_field_set(Reg, VENC_580_RDO_BLK64_INTER_CIME_THD1_SHIFT,
                            VENC_580_RDO_BLK64_INTER_CIME_THD1_MASK, 0x456u);
   CHECK(Reg == 0x04560123u);
}

static void
test_regs_scale (void)
{
   const uint32_t Count = sizeof(venc_scl_regs) / sizeof(venc_scl_regs[0]);
   uint32_t I;

   CHECK(VENC_580_REG_SCL_INTRA8_Y == 0x2200u);
   CHECK(VENC_580_REG_SCL_QI == 0x2500u);
   CHECK(VENC_580_REG_SCL_CLK_SEL == 0x2C98u);
   CHECK(Count == 14u);
   check_register_list(venc_scl_regs, Count, 0x2200u, 0x2C98u);

   /* 六个缩放列表：起点相隔 0x80，每 32 个寄存器放 64 个系数，到 0x24FC 为止；
    * 量化表从 0x2500 起 480 个字，到 0x2C7C；末尾七个寄存器连到 0x2C98。 */
   for (I = 0u; I < 6u; I++) {
      CHECK(venc_scl_regs[I] == 0x2200u + I * 0x80u);
      CHECK(venc_wtab_writable(venc_scl_regs[I] + 31u * 4u) == 1u);
      CHECK((venc_scl_regs[I] + 31u * 4u) <= 0x24FCu);
   }
   CHECK(venc_scl_regs[5] + 0x80u == VENC_580_REG_SCL_QI);
   CHECK(VENC_580_REG_SCL_QI + 479u * 4u == 0x2C7Cu);
   CHECK(venc_wtab_writable(0x2C7Cu) == 1u);

   check_field("scl.coef_low", VENC_580_SCL_COEF_LOW_SHIFT,
               VENC_580_SCL_COEF_LOW_MASK, 0u, 0x0000FFFFu);
   check_field("scl.coef_high", VENC_580_SCL_COEF_HIGH_SHIFT,
               VENC_580_SCL_COEF_HIGH_MASK, 16u, 0x0000FFFFu);
   check_field("scl.qi", VENC_580_SCL_QI_SHIFT, VENC_580_SCL_QI_MASK,
               0u, 0xFFFFFFFFu);
   check_field("scl.dc", VENC_580_SCL_DC_SHIFT, VENC_580_SCL_DC_MASK,
               0u, 0xFFFFFFFFu);
   check_field("scl.clk_sel", VENC_580_SCL_CLK_SEL_SHIFT,
               VENC_580_SCL_CLK_SEL_MASK, 0u, 0xFFFFFFFFu);

   /* 厂商的平坦缩放表首字是两个十六位系数：低半 13107、高半 12222。 */
   CHECK(venc_reg_field_get(0x2FBE3333u, VENC_580_SCL_COEF_LOW_SHIFT,
                            VENC_580_SCL_COEF_LOW_MASK) == 13107u);
   CHECK(venc_reg_field_get(0x2FBE3333u, VENC_580_SCL_COEF_HIGH_SHIFT,
                            VENC_580_SCL_COEF_HIGH_MASK) == 12222u);
   /* 全 1 与全 0 的读数；两个系数互不影响。 */
   CHECK(venc_reg_field_get(0xFFFFFFFFu, VENC_580_SCL_COEF_LOW_SHIFT,
                            VENC_580_SCL_COEF_LOW_MASK) == 0xFFFFu);
   CHECK(venc_reg_field_get(0u, VENC_580_SCL_QI_SHIFT,
                            VENC_580_SCL_QI_MASK) == 0u);
   CHECK(venc_reg_field_set(0u, VENC_580_SCL_COEF_HIGH_SHIFT,
                            VENC_580_SCL_COEF_HIGH_MASK, 13107u) == 0x33330000u);
}

static void
test_regs_osd (void)
{
   const uint32_t Count = sizeof(venc_osd_regs) / sizeof(venc_osd_regs[0]);
   uint32_t I;

   CHECK(VENC_580_REG_OSD_INV_CFG == 0x3000u);
   CHECK(VENC_580_REG_OSD_CFG == 0x3008u);
   CHECK(VENC_580_REG_ADDR_OSD0 == 0x3050u);
   CHECK(Count == 28u);
   CHECK(venc_osd_regs[27] == VENC_580_REG_OSD_PALETTE);
   /* 区域的位置与地址到 0x306C 为止；调色板是覆盖 0x3080～0x347C 的一张表，端点
    * 在下面单独核。 */
   check_register_list(venc_osd_regs, Count - 1u, 0x3000u, 0x306Cu);
   CHECK(venc_wtab_writable(VENC_580_REG_OSD_PALETTE) == 1u);

   /* 八个区域：左上在 0x3010 + 8 × 区域号，右下在它后面一个寄存器；调色板从
    * 0x3080 起 256 项，末项 0x347C。 */
   for (I = 0u; I < 8u; I++) {
      CHECK(venc_osd_regs[3u + I * 2u] == 0x3010u + I * 8u);
      CHECK(venc_osd_regs[4u + I * 2u] == 0x3014u + I * 8u);
      CHECK(venc_osd_regs[19u + I] == 0x3050u + I * 4u);
   }
   CHECK(VENC_580_REG_OSD_PALETTE + 255u * 4u == 0x347Cu);
   CHECK(venc_wtab_writable(0x347Cu) == 1u);

   check_field("osd.inv_luma_en", VENC_580_OSD_INV_LUMA_EN_SHIFT,
               VENC_580_OSD_INV_LUMA_EN_MASK, 0u, 0x000000FFu);
   check_field("osd.inv_thd7", VENC_580_OSD_INV_THD7_SHIFT,
               VENC_580_OSD_INV_THD7_MASK, 28u, 0x0000000Fu);
   check_field("osd.region_en", VENC_580_OSD_REGION_EN_SHIFT,
               VENC_580_OSD_REGION_EN_MASK, 0u, 0x000000FFu);
   check_field("osd.palette_type", VENC_580_OSD_PALETTE_TYPE_SHIFT,
               VENC_580_OSD_PALETTE_TYPE_MASK, 17u, 0x00000001u);
   check_field("osd.left_x", VENC_580_OSD_LEFT_X_SHIFT,
               VENC_580_OSD_LEFT_X_MASK, 0u, 0x000003FFu);
   check_field("osd.right_y", VENC_580_OSD_RIGHT_Y_SHIFT,
               VENC_580_OSD_RIGHT_Y_MASK, 16u, 0x000003FFu);
   check_field("osd.palette_alpha", VENC_580_OSD_PALETTE_ALPHA_SHIFT,
               VENC_580_OSD_PALETTE_ALPHA_MASK, 24u, 0x000000FFu);

   /* 全 1 的读数：区域的使能是 0xFF、反色阈值是 15、坐标是 1023。 */
   CHECK(venc_reg_field_get(0xFFFFFFFFu, VENC_580_OSD_REGION_EN_SHIFT,
                            VENC_580_OSD_REGION_EN_MASK) == 0xFFu);
   CHECK(venc_reg_field_get(0xFFFFFFFFu, VENC_580_OSD_INV_THD7_SHIFT,
                            VENC_580_OSD_INV_THD7_MASK) == 15u);
   CHECK(venc_reg_field_get(0xFFFFFFFFu, VENC_580_OSD_LEFT_X_SHIFT,
                            VENC_580_OSD_LEFT_X_MASK) == 1023u);
   /* 全 0 的读数；调色板一项的四段互不影响：只写亮度时其余三段是 0。 */
   CHECK(venc_reg_field_get(0u, VENC_580_OSD_PALETTE_Y_SHIFT,
                            VENC_580_OSD_PALETTE_Y_MASK) == 0u);
   CHECK(venc_reg_field_set(0u, VENC_580_OSD_PALETTE_Y_SHIFT,
                            VENC_580_OSD_PALETTE_Y_MASK, 0x80u) == 0x00800000u);
   /* 地址是整寄存器宽，与地址表里的偏移一致。 */
   CHECK(venc_wtab_is_address(0x3050u) == 1u);
   CHECK(venc_wtab_is_address(0x306Cu) == 1u);
}

/* 布局的入参检查通过时取一份布局，出参一并核对。 */
static VENC_H264_LAYOUT
expect_layout_ok (uint32_t W, uint32_t H, uint32_t Profile, uint32_t Stride)
{
   VENC_H264_LAYOUT Layout;
   VENC_H264_LAYOUT_ERROR Err;

   memset(&Layout, 0xAA, sizeof(Layout));
   memset(&Err, 0xAA, sizeof(Err));
   CHECK(venc_h264_layout(W, H, Profile, Stride, &Layout, &Err) ==
         VENC_H264_LAYOUT_OK);
   CHECK(Err.Code == VENC_H264_LAYOUT_OK);
   CHECK(Err.Field == NULL);
   CHECK(Err.Value == 0u);
   return Layout;
}

/* 布局的拒绝：原因码、字段名与取值都对上，出参的布局保持全 0。 */
static void
expect_layout_reject (uint32_t W, uint32_t H, uint32_t Profile, uint32_t Stride,
                      uint32_t Code, const char *Field, uint32_t Value)
{
   VENC_H264_LAYOUT Layout;
   VENC_H264_LAYOUT_ERROR Err;
   uint32_t Ret;

   memset(&Layout, 0xAA, sizeof(Layout));
   memset(&Err, 0xAA, sizeof(Err));
   Ret = venc_h264_layout(W, H, Profile, Stride, &Layout, &Err);
   if (Ret != Code) {
      printf("FAIL %s:%d: expect %s got %s\n", __FILE__, __LINE__,
             venc_h264_layout_reason_name(Code),
             venc_h264_layout_reason_name(Ret));
      failures++;
   }
   CHECK(Err.Code == Ret);
   CHECK(Err.Field != NULL);
   if ((Err.Field != NULL) && (Field != NULL))
      CHECK(strcmp(Err.Field, Field) == 0);
   CHECK(Err.Value == Value);
   CHECK(Layout.AlignW == 0u);
   CHECK(Layout.StreamMin == 0u);
}

/* 布局的尺寸：边界与常用尺寸逐值核算式。行距取不小于宽的最小 16 的倍数。 */
static void
test_layout_sizes (void)
{
   VENC_H264_LAYOUT L;

   /* 64×64：对齐宽高都是 64，重建帧 80 行。 */
   L = expect_layout_ok(64u, 64u, VENC_H264_PROFILE_BASELINE, 64u);
   CHECK(L.Width == 64u);
   CHECK(L.Height == 64u);
   CHECK(L.Profile == VENC_H264_PROFILE_BASELINE);
   CHECK(L.AlignW == 64u);
   CHECK(L.AlignH == 64u);
   CHECK(L.FbcH == 80u);
   CHECK(L.StrideY == 64u);
   CHECK(L.StrideC == 64u);
   CHECK(L.ChromaStart == 4096u);      /* 64 × 64 */
   CHECK(L.InputSize == 6144u);        /* 4096 × 3 / 2 */
   CHECK(L.FbcHdrSize == 8192u);       /* align(64 × 80 / 64 = 80, 8 KiB) */
   CHECK(L.FbcBdySize == 7680u);       /* 64 × 80 × 3 / 2 */
   CHECK(L.RecnSize == 15872u);
   CHECK(L.ThumbSize == 8192u);        /* align(1 × 80 / 64 × 256 = 256, 8 KiB) */
   CHECK(L.StreamMin == 71680u);       /* 64 × 64 × 3 / 2 + 64 KiB */

   /* 66×66：宽按 64 取到 128，高按 16 取到 80，重建帧 96 行。 */
   L = expect_layout_ok(66u, 66u, VENC_H264_PROFILE_MAIN, 80u);
   CHECK(L.AlignW == 128u);
   CHECK(L.AlignH == 80u);
   CHECK(L.FbcH == 96u);
   CHECK(L.StrideC == 80u);
   CHECK(L.ChromaStart == 6400u);      /* 80 × 80 */
   CHECK(L.InputSize == 9600u);
   CHECK(L.FbcHdrSize == 8192u);       /* align(128 × 96 / 64 = 192, 8 KiB) */
   CHECK(L.FbcBdySize == 18432u);      /* 128 × 96 × 3 / 2 */
   CHECK(L.RecnSize == 26624u);
   CHECK(L.ThumbSize == 8192u);        /* align(2 × 96 / 64 × 256 = 768, 8 KiB) */
   CHECK(L.StreamMin == 72070u);       /* 66 × 66 × 3 / 2 + 64 KiB */

   /* 176×144：宽按 64 取到 192。 */
   L = expect_layout_ok(176u, 144u, VENC_H264_PROFILE_MAIN, 176u);
   CHECK(L.AlignW == 192u);
   CHECK(L.AlignH == 144u);
   CHECK(L.FbcH == 160u);
   CHECK(L.StrideC == 176u);
   CHECK(L.ChromaStart == 25344u);
   CHECK(L.InputSize == 38016u);
   CHECK(L.FbcHdrSize == 8192u);       /* align(192 × 160 / 64 = 480, 8 KiB) */
   CHECK(L.FbcBdySize == 46080u);
   CHECK(L.RecnSize == 54272u);
   CHECK(L.ThumbSize == 8192u);        /* align(3 × 160 / 64 × 256 = 1792, 8 KiB) */
   CHECK(L.StreamMin == 103552u);      /* 38016 + 65536 */

   /* 352×288：宽按 64 取到 384。 */
   L = expect_layout_ok(352u, 288u, VENC_H264_PROFILE_MAIN, 352u);
   CHECK(L.AlignW == 384u);
   CHECK(L.AlignH == 288u);
   CHECK(L.FbcH == 304u);
   CHECK(L.StrideC == 352u);
   CHECK(L.ChromaStart == 101376u);
   CHECK(L.InputSize == 152064u);
   CHECK(L.FbcHdrSize == 8192u);       /* align(384 × 304 / 64 = 1824, 8 KiB) */
   CHECK(L.FbcBdySize == 175104u);
   CHECK(L.RecnSize == 183296u);
   CHECK(L.ThumbSize == 8192u);        /* align(6 × 304 / 64 × 256 = 7168, 8 KiB) */
   CHECK(L.StreamMin == 217600u);

   /* 1280×720：FBC 头 14,720 字节按 8 KiB 取到 16,384。 */
   L = expect_layout_ok(1280u, 720u, VENC_H264_PROFILE_HIGH, 1280u);
   CHECK(L.AlignW == 1280u);
   CHECK(L.AlignH == 720u);
   CHECK(L.FbcH == 736u);
   CHECK(L.StrideC == 1280u);
   CHECK(L.ChromaStart == 921600u);
   CHECK(L.InputSize == 1382400u);
   CHECK(L.FbcHdrSize == 16384u);
   CHECK(L.FbcBdySize == 1413120u);
   CHECK(L.RecnSize == 1429504u);
   CHECK(L.ThumbSize == 65536u);       /* align(20 × 736 / 64 × 256 = 58880, 8 KiB) */
   CHECK(L.StreamMin == 1447936u);

   /* 1920×1080：高按 16 取到 1088，重建帧 1104 行。 */
   L = expect_layout_ok(1920u, 1080u, VENC_H264_PROFILE_HIGH, 1920u);
   CHECK(L.AlignW == 1920u);
   CHECK(L.AlignH == 1088u);
   CHECK(L.FbcH == 1104u);
   CHECK(L.StrideC == 1920u);
   CHECK(L.ChromaStart == 2088960u);   /* 1920 × 1088 */
   CHECK(L.InputSize == 3133440u);
   CHECK(L.FbcHdrSize == 40960u);      /* align(33,120, 8 KiB) */
   CHECK(L.FbcBdySize == 3179520u);
   CHECK(L.RecnSize == 3220480u);
   CHECK(L.ThumbSize == 139264u);      /* align(30 × 1104 / 64 × 256 = 132352, 8 KiB) */
   CHECK(L.StreamMin == 3175936u);

   /* 4096×2304：上限一处。FBC 头 148,480 字节按 8 KiB 取到 155,648。 */
   L = expect_layout_ok(4096u, 2304u, VENC_H264_PROFILE_HIGH, 4096u);
   CHECK(L.AlignW == 4096u);
   CHECK(L.AlignH == 2304u);
   CHECK(L.FbcH == 2320u);
   CHECK(L.StrideC == 4096u);
   CHECK(L.ChromaStart == 9437184u);
   CHECK(L.InputSize == 14155776u);
   CHECK(L.FbcHdrSize == 155648u);
   CHECK(L.FbcBdySize == 14254080u);
   CHECK(L.RecnSize == 14409728u);
   CHECK(L.ThumbSize == 598016u);      /* align(64 × 2320 / 64 × 256 = 593920, 8 KiB) */
   CHECK(L.StreamMin == 14221312u);

   /* 行距大于宽：色度起点按调用方给的行距算。 */
   L = expect_layout_ok(1920u, 1080u, VENC_H264_PROFILE_MAIN, 2048u);
   CHECK(L.StrideY == 2048u);
   CHECK(L.StrideC == 2048u);
   CHECK(L.ChromaStart == 2228224u);   /* 2048 × 1088 */
   CHECK(L.InputSize == 3342336u);

   /* 行距的上限：0x338 的 16 位装得下 65,520，下一个 16 的倍数就超了。布局的上限
    * 就是这个字段的掩码，核两次：常量相等，取到的值装得进去。 */
   L = expect_layout_ok(64u, 64u, VENC_H264_PROFILE_MAIN, 65520u);
   CHECK(L.StrideY == 65520u);
   CHECK(L.StrideC == 65520u);
   CHECK(VENC_H264_STRIDE_MAX == VENC_580_STRIDE_C_STRIDE_MASK);
   CHECK((L.StrideC & ~VENC_580_STRIDE_C_STRIDE_MASK) == 0u);

   /* 三种 profile 都收，原样回写出参。 */
   L = expect_layout_ok(176u, 144u, VENC_H264_PROFILE_BASELINE, 176u);
   CHECK(L.Profile == 66u);
   L = expect_layout_ok(176u, 144u, VENC_H264_PROFILE_MAIN, 176u);
   CHECK(L.Profile == 77u);
   L = expect_layout_ok(176u, 144u, VENC_H264_PROFILE_HIGH, 176u);
   CHECK(L.Profile == 100u);
}

/* 布局的拒绝：尺寸、奇偶、profile 与行距逐条。 */
static void
test_layout_rejects (void)
{
   const uint32_t W = 176u;
   const uint32_t H = 144u;
   const uint32_t P = VENC_H264_PROFILE_MAIN;
   const uint32_t S = 176u;

   /* 尺寸的上下限各超出与正好差一档。62 是偶数但小于 64。 */
   expect_layout_reject(0u, H, P, S, VENC_H264_CFG_REJ_WIDTH_MIN,
                        "width", 0u);
   expect_layout_reject(62u, H, P, 64u, VENC_H264_CFG_REJ_WIDTH_MIN,
                        "width", 62u);
   expect_layout_reject(63u, H, P, 64u, VENC_H264_CFG_REJ_WIDTH_MIN,
                        "width", 63u);
   expect_layout_reject(4097u, H, P, 4112u, VENC_H264_CFG_REJ_WIDTH_MAX,
                        "width", 4097u);
   expect_layout_reject(4112u, H, P, 4112u, VENC_H264_CFG_REJ_WIDTH_MAX,
                        "width", 4112u);
   expect_layout_reject(W, 0u, P, S, VENC_H264_CFG_REJ_HEIGHT_MIN,
                        "height", 0u);
   expect_layout_reject(W, 63u, P, S, VENC_H264_CFG_REJ_HEIGHT_MIN,
                        "height", 63u);
   expect_layout_reject(W, 2305u, P, S, VENC_H264_CFG_REJ_HEIGHT_MAX,
                        "height", 2305u);
   expect_layout_reject(W, 2320u, P, S, VENC_H264_CFG_REJ_HEIGHT_MAX,
                        "height", 2320u);

   /* 宽或高是奇数。 */
   expect_layout_reject(65u, H, P, 80u, VENC_H264_CFG_REJ_WIDTH_ODD,
                        "width", 65u);
   expect_layout_reject(4095u, H, P, 4096u, VENC_H264_CFG_REJ_WIDTH_ODD,
                        "width", 4095u);
   expect_layout_reject(1921u, 1081u, P, 1936u, VENC_H264_CFG_REJ_WIDTH_ODD,
                        "width", 1921u);
   expect_layout_reject(W, 65u, P, S, VENC_H264_CFG_REJ_HEIGHT_ODD,
                        "height", 65u);
   expect_layout_reject(W, 2303u, P, S, VENC_H264_CFG_REJ_HEIGHT_ODD,
                        "height", 2303u);

   /* profile 不在 66、77、100。 */
   expect_layout_reject(W, H, 0u, S, VENC_H264_CFG_REJ_PROFILE,
                        "profile", 0u);
   expect_layout_reject(W, H, 65u, S, VENC_H264_CFG_REJ_PROFILE,
                        "profile", 65u);
   expect_layout_reject(W, H, 78u, S, VENC_H264_CFG_REJ_PROFILE,
                        "profile", 78u);
   expect_layout_reject(W, H, 101u, S, VENC_H264_CFG_REJ_PROFILE,
                        "profile", 101u);

   /* 行距小于宽、不是 16 的倍数、装不进 0x338 的 16 位。 */
   expect_layout_reject(W, H, P, 0u, VENC_H264_LAYOUT_REJ_STRIDE_MIN,
                        "stride", 0u);
   expect_layout_reject(W, H, P, 160u, VENC_H264_LAYOUT_REJ_STRIDE_MIN,
                        "stride", 160u);
   expect_layout_reject(W, H, P, 175u, VENC_H264_LAYOUT_REJ_STRIDE_MIN,
                        "stride", 175u);
   expect_layout_reject(W, H, P, 177u, VENC_H264_LAYOUT_REJ_STRIDE_ALIGN,
                        "stride", 177u);
   expect_layout_reject(W, H, P, 184u, VENC_H264_LAYOUT_REJ_STRIDE_ALIGN,
                        "stride", 184u);
   expect_layout_reject(W, H, P, 65536u, VENC_H264_LAYOUT_REJ_STRIDE_MAX,
                        "stride", 65536u);
   expect_layout_reject(W, H, P, 262144u, VENC_H264_LAYOUT_REJ_STRIDE_MAX,
                        "stride", 262144u);

   /* 只查入参：布局可省，原因码与出参无关。 */
   CHECK(venc_h264_layout(W, H, P, S, NULL, NULL) == VENC_H264_LAYOUT_OK);
   CHECK(venc_h264_layout(W, H, P, 160u, NULL, NULL) ==
         VENC_H264_LAYOUT_REJ_STRIDE_MIN);
   CHECK(venc_h264_layout(W, H, P, 65536u, NULL, NULL) ==
         VENC_H264_LAYOUT_REJ_STRIDE_MAX);

   /* 原因码的短名。 */
   CHECK(strcmp(venc_h264_layout_reason_name(VENC_H264_LAYOUT_OK), "OK") == 0);
   CHECK(strcmp(venc_h264_layout_reason_name(VENC_H264_CFG_REJ_WIDTH_MAX),
                "WIDTH_MAX") == 0);
   CHECK(strcmp(venc_h264_layout_reason_name(VENC_H264_LAYOUT_REJ_STRIDE_ALIGN),
                "STRIDE_ALIGN") == 0);
   CHECK(strcmp(venc_h264_layout_reason_name(VENC_H264_LAYOUT_REJ_TOTAL),
                "?") == 0);
   CHECK(strcmp(venc_h264_layout_reason_name(99u), "?") == 0);
}

/*
 * 缩放与量化表按 H.264 规范逐值核对（[参考: T-REC-H.264-202606 第 8.5.9 节 8-317、
 * 8-318 与第 8.5.13.2 节 8-358～8-381]）。
 *
 * 前 384 个 16 位项（字 0～191）是 8×8 变换的正向量化系数，第 m 组（QP%6 = m）的
 * 第 i 行第 j 列：
 *     round(2^36 / (v(m, k) × n(i) × n(j)))
 * 其中 v 是 8-318 的 normAdjust8x8 矩阵，k 按 8-317 由 (i, j) 定位类；n(r) 是 8×8 反
 * 变换第 r 个基向量的平方和：按 8-358～8-381 的一维反变换，对第 r 项为 8、其余为 0
 * 的输入算出 8 个输出，取平方和（512、578、320、578、512、578、320、578）。2^36 是
 * 归一化常数，使 m = 0 的直流项为 2^18 / 20 [推断：与 JM 参考编码器 quant_coef8 的
 * 口径相同，384 项逐值相等即为旁证]。
 *
 * 其后 768 项（字 192～575）是 MPP 表里寄存器 0x2500 起的一段（MPP 寄存器头叫
 * q_iq_16_32）。H.264 的 4×4 量化系数（8-315 的 normAdjust4x4 对应的 13107、5243、
 * 8066 一类）在整张表里只有与 8×8 直流项同值的 13107 一族出现，这一段不是 4×4 的
 * 量化表。逐值核对出的结构是：第 6～11 组是第 0～5 组各项的低 8 位，第 12～17 组是
 * 高 8 位，其中第 14、15 组（QP%6 = 2、3）另置 bit 8。bit 8 的含义没有资料 [无参考]，
 * 这里只把结构核死：表来源变了或导入错位时这组断言失败。
 */
static void
test_flat_scl_spec (void)
{
   /* 8-318 的 normAdjust8x8 矩阵：行是 m，列是位类 0～5 */
   static const uint32_t v8[6][6] = {
      { 20u, 18u, 32u, 19u, 25u, 24u },
      { 22u, 19u, 35u, 21u, 28u, 26u },
      { 26u, 23u, 42u, 24u, 33u, 31u },
      { 28u, 25u, 45u, 26u, 35u, 33u },
      { 32u, 28u, 51u, 30u, 40u, 38u },
      { 36u, 32u, 58u, 34u, 46u, 43u },
   };
   /* 8-315 的 normAdjust4x4 对应的正向系数（m = 0～5 的 a、b、c 三类，按 4×4 反变换
    * 的基向量平方和 4 与 2.5 同一算法得出）：除 a 类之外都不在表里 */
   static const uint16_t mf4[6][2] = {
      { 5243u, 8066u }, { 4660u, 7490u }, { 4194u, 6554u },
      { 3647u, 5825u }, { 3355u, 5243u }, { 2893u, 4559u },
   };
   uint64_t n[8];
   uint32_t M, I, J, K;

   /* n(r)：8-358～8-381 的一维反变换作用在第 r 项为 8 的输入上 */
   for (K = 0u; K < 8u; K++) {
      int32_t d[8] = { 0 }, e[8], f[8], g[8];

      d[K] = 8;
      e[0] = d[0] + d[4];
      e[1] = -d[3] + d[5] - d[7] - (d[7] >> 1);
      e[2] = d[0] - d[4];
      e[3] = d[1] + d[7] - d[3] - (d[3] >> 1);
      e[4] = (d[2] >> 1) - d[6];
      e[5] = -d[1] + d[7] + d[5] + (d[5] >> 1);
      e[6] = d[2] + (d[6] >> 1);
      e[7] = d[3] + d[5] + d[1] + (d[1] >> 1);
      f[0] = e[0] + e[6];
      f[1] = e[1] + (e[7] >> 2);
      f[2] = e[2] + e[4];
      f[3] = e[3] + (e[5] >> 2);
      f[4] = e[2] - e[4];
      f[5] = (e[3] >> 2) - e[5];
      f[6] = e[0] - e[6];
      f[7] = e[7] - (e[1] >> 2);
      g[0] = f[0] + f[7];
      g[1] = f[2] + f[5];
      g[2] = f[4] + f[3];
      g[3] = f[6] + f[1];
      g[4] = f[6] - f[1];
      g[5] = f[4] - f[3];
      g[6] = f[2] - f[5];
      g[7] = f[0] - f[7];

      n[K] = 0u;
      for (I = 0u; I < 8u; I++)
         n[K] += (uint64_t)((int64_t)g[I] * g[I]);
   }
   CHECK(n[0] == 512u && n[1] == 578u && n[2] == 320u && n[3] == 578u &&
         n[4] == 512u && n[5] == 578u && n[6] == 320u && n[7] == 578u);

   /* 前 384 项：逐值等于由规范算出的正向系数 */
   for (M = 0u; M < 6u; M++) {
      for (I = 0u; I < 8u; I++) {
         for (J = 0u; J < 8u; J++) {
            uint32_t Class;
            uint64_t Den;
            uint32_t Want;

            /* 8-317 的位类 */
            if ((I % 4u) == 0u && (J % 4u) == 0u)
               Class = 0u;
            else if ((I % 2u) == 1u && (J % 2u) == 1u)
               Class = 1u;
            else if ((I % 4u) == 2u && (J % 4u) == 2u)
               Class = 2u;
            else if (((I % 4u) == 0u && (J % 2u) == 1u) ||
                     ((I % 2u) == 1u && (J % 4u) == 0u))
               Class = 3u;
            else if (((I % 4u) == 0u && (J % 4u) == 2u) ||
                     ((I % 4u) == 2u && (J % 4u) == 0u))
               Class = 4u;
            else
               Class = 5u;

            Den = (uint64_t)v8[M][Class] * n[I] * n[J];
            Want = (uint32_t)(((1ull << 37) + Den) / (2ull * Den));
            if (venc_h264_flat_scl_cell(M * 64u + I * 8u + J) != Want) {
               printf("FAIL flat_scl m=%u (%u,%u): table %u, spec %u\n", M, I,
                      J, venc_h264_flat_scl_cell(M * 64u + I * 8u + J), Want);
               failures++;
            }
         }
      }
   }

   /* 其后 768 项：第 6～11 组是前六组的低 8 位，第 12～17 组是高 8 位，第 14、15 组
    * 另置 bit 8 */
   for (M = 0u; M < 6u; M++) {
      for (K = 0u; K < 64u; K++) {
         uint16_t V = venc_h264_flat_scl_cell(M * 64u + K);
         uint16_t Hi = (uint16_t)((V >> 8) | ((M == 2u || M == 3u) ? 0x100u : 0u));

         CHECK(venc_h264_flat_scl_cell(384u + M * 64u + K) == (V & 0xFFu));
         CHECK(venc_h264_flat_scl_cell(768u + M * 64u + K) == Hi);
      }
   }

   /* 4×4 的 b、c 两类系数不在表里 */
   for (M = 0u; M < 6u; M++) {
      for (K = 0u; K < 2u; K++) {
         uint32_t Hit = 0u;

         for (I = 0u; I < VENC_H264_FLAT_SCL_CELLS; I++)
            if (venc_h264_flat_scl_cell(I) == mf4[M][K])
               Hit++;
         CHECK(Hit == 0u);
      }
   }
}

/*
 * 数值表：缩放与量化表的 QP%6 首项与末项、8×8 变换的六个位类，λ 表与 AQ 三张
 * 表的条数与若干项，数组与 venc_h264.h 的常量一致。数据取自 MPP，这里核的是导入
 * 的落点与只读接口；缩放与量化表按规范的逐值核对在 test_flat_scl_spec。
 */
static void
test_numeric_tables (void)
{
   /* 前六组的首项：QP%6 = 0～5 的 v0。 */
   static const uint16_t qp_first[6] = {
      13107u, 11916u, 10082u, 9362u, 8192u, 7282u,
   };
   /* 第 1～5 组的末项：每组 64 项的最后一项。 */
   static const uint16_t qp_last[5] = {
      10826u, 8943u, 8228u, 7346u, 6428u,
   };
   /* 8×8 变换正向归一化的六个位类，按值从小到大。 */
   static const uint16_t weight_class[6] = {
      11428u, 12222u, 13107u, 15481u, 16777u, 20972u,
   };
   /* 第一组里每个位类出现的次数：8×8 的对称位置。 */
   static const uint32_t class_count[6] = { 16u, 16u, 4u, 16u, 8u, 4u };
   /* 第一组的首行与第二列：逐项与 8×8 的位置相同。 */
   static const uint16_t group0_row0[8] = {
      13107u, 12222u, 16777u, 12222u, 13107u, 12222u, 16777u, 12222u,
   };
   static const uint16_t group0_col1[8] = {
      12222u, 11428u, 15481u, 11428u, 12222u, 11428u, 15481u, 11428u,
   };

   const uint32_t *Words = venc_h264_flat_scl_words();
   const uint32_t *Lambda = venc_h264_lambda_qp();
   const int32_t *Thresh = venc_h264_aq_threshold();
   const int32_t *StepP = venc_h264_aq_step(0u);
   const int32_t *StepI = venc_h264_aq_step(1u);
   const uint32_t *KlutI = venc_h264_klut_weight(1u);
   const uint32_t *KlutP = venc_h264_klut_weight(0u);
   uint32_t G, I, Hit;

   CHECK(Words != NULL);
   CHECK(Lambda != NULL);
   CHECK(Thresh != NULL);
   CHECK(StepP != NULL);
   CHECK(StepI != NULL);
   CHECK(StepP != StepI);

   /* 缩放与量化：576 个 32 位字，按 16 位看是 1152 项；头两个字的两个半字。 */
   CHECK(VENC_H264_FLAT_SCL_WORDS == 576u);
   CHECK(VENC_H264_FLAT_SCL_CELLS == 1152u);
   CHECK(Words[0] == 0x2FBE3333u);
   CHECK(Words[1] == 0x2FBE4189u);
   CHECK(venc_h264_flat_scl_cell(0u) == 13107u);
   CHECK(venc_h264_flat_scl_cell(1u) == 12222u);
   CHECK(venc_h264_flat_scl_cell(2u) == 16777u);
   CHECK(venc_h264_flat_scl_cell(3u) == 12222u);

   /* QP%6 = 0～5 的首项，每组 64 项。 */
   for (G = 0u; G < 6u; G++)
      CHECK(venc_h264_flat_scl_cell(G * 64u) == qp_first[G]);

   /* 第 1～5 组的末项；第 0 组的末项在下面单独核对。 */
   for (G = 1u; G < 6u; G++)
      CHECK(venc_h264_flat_scl_cell(G * 64u + 63u) == qp_last[G - 1u]);

   /* 第一组的 8×8 位置：六个位类各出现应有的次数，行列与逐项相同。 */
   for (I = 0u; I < 6u; I++) {
      Hit = 0u;
      for (G = 0u; G < 64u; G++)
         if (venc_h264_flat_scl_cell(G) == weight_class[I])
            Hit++;
      CHECK(Hit == class_count[I]);
   }
   for (I = 0u; I < 8u; I++) {
      CHECK(venc_h264_flat_scl_cell(I) == group0_row0[I]);
      CHECK(venc_h264_flat_scl_cell(I * 8u + 1u) == group0_col1[I]);
   }
   CHECK(venc_h264_flat_scl_cell(63u) == 11428u);

   /* 越界的项返回 0，不读表外的字节。 */
   CHECK(venc_h264_flat_scl_cell(VENC_H264_FLAT_SCL_CELLS) == 0u);
   CHECK(venc_h264_flat_scl_cell(0xFFFFFFFFu) == 0u);

   /* λ：58 项，单调增，第 QP + 6 项是 QP 的 λ；抽首、中、末与两个档。 */
   CHECK(VENC_H264_LAMBDA_COUNT == 58u);
   CHECK(Lambda[0] == 3u);
   CHECK(Lambda[1] == 5u);
   CHECK(Lambda[10] == 36u);
   CHECK(Lambda[29] == 2925u);
   CHECK(Lambda[45] == 117964u);
   CHECK(Lambda[57] == 1887436u);
   for (I = 1u; I < VENC_H264_LAMBDA_COUNT; I++)
      CHECK(Lambda[I] > Lambda[I - 1u]);

   /* AQ 的阈值：16 项，不小且不减。 */
   CHECK(VENC_H264_AQ_COUNT == 16u);
   CHECK(Thresh[0] == 0);
   CHECK(Thresh[4] == 3);
   CHECK(Thresh[11] == 15);
   CHECK(Thresh[15] == 35);
   for (I = 1u; I < VENC_H264_AQ_COUNT; I++)
      CHECK(Thresh[I] >= Thresh[I - 1u]);

   /* AQ 的步长：P 片与 I 片的前八档相同（-8 起每档加一），接着从 0 增到 8；
    * P 的第 15 档是 7、I 是 6，末档都是 8。 */
   for (I = 0u; I < 8u; I++) {
      CHECK(StepP[I] == (int32_t)I - 8);
      CHECK(StepI[I] == (int32_t)I - 8);
   }
   CHECK(StepP[8] == 0 && StepI[8] == 0);
   CHECK(StepP[14] == 7 && StepI[14] == 6);
   CHECK(StepP[15] == 8 && StepI[15] == 8);

   /* 色度 KLUT 的权重：表 30 个字、一帧取 24 个；两段的起点差四个字。 */
   CHECK(VENC_H264_KLUT_TABLE_WORDS == 30u);
   CHECK(VENC_H264_KLUT_WORDS == 24u);
   CHECK(KlutI != NULL && KlutP != NULL);
   CHECK(KlutP == KlutI + VENC_H264_KLUT_P_START - VENC_H264_KLUT_I_START);
   CHECK(KlutI[0] == 0x0A000010u);
   CHECK(KlutP[0] == 0x28000040u);
   CHECK(KlutI[VENC_H264_KLUT_WORDS - 1u] == 0x32CBC050u);
   CHECK(KlutP[VENC_H264_KLUT_WORDS - 1u] == 0xCC000142u);

   /* 两个窗口的前三个权重：I 片 16、20、25，P 片 64、80、101。 */
   for (I = 0u; I < 2u; I++) {
      const uint32_t *W = (I == 0u) ? KlutI : KlutP;
      uint32_t W0 = venc_reg_field_get(W[0], VENC_580_RC_KLUT_W0_SHIFT,
                                       VENC_580_RC_KLUT_W0_MASK);
      uint32_t W1 = venc_reg_field_get(W[0], VENC_580_RC_KLUT_W1_LOW_SHIFT,
                                       VENC_580_RC_KLUT_W1_LOW_MASK);
      uint32_t W2 = venc_reg_field_get(W[1], VENC_580_RC_KLUT_W2_SHIFT,
                                       VENC_580_RC_KLUT_W2_MASK);

      W1 |= venc_reg_field_get(W[1], VENC_580_RC_KLUT_W1_HIGH_SHIFT,
                               VENC_580_RC_KLUT_W1_HIGH_MASK) << 9u;
      CHECK(W0 == ((I == 0u) ? 16u : 64u));
      CHECK(W1 == ((I == 0u) ? 20u : 80u));
      CHECK(W2 == ((I == 0u) ? 25u : 101u));
   }
}

/* ===================== 单元 6（JPEG 编码） ===================== */

/*
 * 以 1080p NV12 Q90 不分段的映像发一份通过的单元 6 写表作基准：条目数 184、
 * 单元号 6、格式号 0x402，偏移 0x000～0x2DC 各一条（映像的取值见 venc_jpeg 的
 * 单测）。
 */
static void
jpeg_base_table (VENC_WTAB_PRIV *Priv)
{
   VENC_JPEG_CFG cfg;
   VENC_JPEG_PLAN plan;
   VENC_JPEG_IMG img;
   VENC_WTAB_ERROR err;

   memset(&cfg, 0, sizeof(cfg));
   cfg.Width = 1920u;
   cfg.Height = 1080u;
   cfg.Input = VENC_JPEG_IN_NV12;
   cfg.Stride = 2048u;
   cfg.Plane1Offset = 2048u * 1088u;
   cfg.Quality = 90u;
   cfg.MaxParts = 1u;
   CHECK(venc_jpeg_plan(&cfg, &plan, NULL) == VENC_JPEG_OK);
   CHECK(venc_jpeg_img(&cfg, &plan, 0u, 0x10000000u, 0x20000270u, 0x003FFD90u,
                       &img, NULL) == VENC_JPEG_OK);
   memset(&err, 0, sizeof(err));
   CHECK(venc_jpeg_emit(&img, Priv, 0x40000000ull, 0x01000000ull, &err) ==
         VENC_WTAB_OK);
   CHECK(err.Code == VENC_WTAB_OK);
   CHECK(Priv->Count == 184u);
   CHECK(Priv->Unit == VENC_WTAB_UNIT_VEPU121);
   CHECK(Priv->Format == VENC_WTAB_FMT_JPEGE);
}

/*
 * 按单元核一份写表，并核出参的原因码、字段名、条目下标、寄存器与取值五项。
 */
static void
expect_unit (const VENC_WTAB_PRIV *Priv, uint32_t Unit, uint32_t Code,
             const char *Field, uint32_t Entry, uint32_t Reg, uint32_t Value)
{
   VENC_WTAB_ERROR err;
   uint32_t Ret;

   memset(&err, 0xAA, sizeof(err));
   Ret = venc_wtab_check_unit(Priv, Unit, 0x40000000ull, 0x01000000ull, &err);
   if (Ret != Code) {
      printf("FAIL %s:%d: expect %s got %s\n", __FILE__, __LINE__,
             venc_wtab_reason_name(Code), venc_wtab_reason_name(Ret));
      failures++;
   }
   CHECK(err.Code == Ret);
   CHECK(err.Entry == Entry);
   CHECK(err.Reg == Reg);
   CHECK(err.Value == Value);
   CHECK(err.Field != NULL && Field != NULL && strcmp(err.Field, Field) == 0);
}

/*
 * 单元 6 的核对：以基准写表逐条改一处，每行只违反一条。单元 3 的写法与判定一条
 * 不改（上面的用例覆盖）；两个单元的单元号不通用，整表核对不通过按格式号拒绝、
 * 字段名取共享头给出的那一个，越界按范围一步拒绝（单元 3 没有这一步）。
 */
static void
test_unit6 (void)
{
   VENC_WTAB_PRIV Base;
   VENC_WTAB_PRIV Priv;
   VENC_WTAB_PRIV H264;
   VENC_WTAB_ERROR Err;
   uint32_t I;

   jpeg_base_table(&Base);

   /* 头的格式号不是 0x402。 */
   Priv = Base;
   Priv.Format = 0x400u;
   expect_unit(&Priv, VENC_WTAB_UNIT_VEPU121, VENC_WTAB_REJ_FORMAT,
               "header.format", VENC_WTAB_NO_ENTRY, 0u, 0x400u);

   /* 以单元 3 核单元 6 的写表：头里的单元号不是 3。 */
   expect_unit(&Base, VENC_WTAB_UNIT_VEPU580, VENC_WTAB_REJ_UNIT,
               "header.unit", VENC_WTAB_NO_ENTRY, 0u,
               VENC_WTAB_UNIT_VEPU121);

   /* 以单元 6 核单元 3 的空表：头里的单元号不是 6。 */
   venc_wtab_init(&H264, VENC_WTAB_FMT_H264E);
   expect_unit(&H264, VENC_WTAB_UNIT_VEPU121, VENC_WTAB_REJ_UNIT,
               "header.unit", VENC_WTAB_NO_ENTRY, 0u,
               VENC_WTAB_UNIT_VEPU580);

   /* 条目数越过单元 6 的上限 384：第 2 步先判条目数，不看条目。 */
   Priv = Base;
   Priv.Count = 385u;
   expect_unit(&Priv, VENC_WTAB_UNIT_VEPU121, VENC_WTAB_REJ_COUNT,
               "header.count", VENC_WTAB_NO_ENTRY, 0u, 385u);

   /* 最后一条的偏移越过 0x2DC：单元 6 的范围一步。 */
   Priv = Base;
   Priv.Entry[Priv.Count - 1u].Reg = 0x2E0u;
   expect_unit(&Priv, VENC_WTAB_UNIT_VEPU121, VENC_WTAB_REJ_RANGE,
               "entry.reg", Priv.Count - 1u, 0x2E0u, 0u);

   /* 0x19C 的 [5:4] 不是 JPEG 的格式码 2。 */
   Priv = Base;
   Priv.Entry[0x19Cu / 4u].Value = 0x04407850u;
   expect_unit(&Priv, VENC_WTAB_UNIT_VEPU121, VENC_WTAB_REJ_FORMAT,
               "entry.enc_format", 0x19Cu / 4u, 0x19Cu, 0x04407850u);

   /* 0x19C 的宏块宽为 0。 */
   Priv = Base;
   Priv.Entry[0x19Cu / 4u].Value = 0x04400060u;
   expect_unit(&Priv, VENC_WTAB_UNIT_VEPU121, VENC_WTAB_REJ_FORMAT,
               "entry.mb_size", 0x19Cu / 4u, 0x19Cu, 0x04400060u);

   /* 删去 0x19C 一条：整表核对报缺这一条，取值 0xFFFFFFFF。 */
   Priv = Base;
   for (I = 0x19Cu / 4u; I + 1u < Priv.Count; I++)
      Priv.Entry[I] = Priv.Entry[I + 1u];
   Priv.Count--;
   expect_unit(&Priv, VENC_WTAB_UNIT_VEPU121, VENC_WTAB_REJ_FORMAT,
               "entry.enc_format", VENC_WTAB_NO_ENTRY, 0x19Cu, 0xFFFFFFFFu);

   /* 0x1A4 的数据交换测试位不是 0。 */
   Priv = Base;
   Priv.Entry[0x1A4u / 4u].Value = 0xFC000001u;
   expect_unit(&Priv, VENC_WTAB_UNIT_VEPU121, VENC_WTAB_REJ_FORMAT,
               "entry.data_endian.test", 0x1A4u / 4u, 0x1A4u, 0xFC000001u);

   /* 0x1B4 没有超时中断使能（bit10）。 */
   Priv = Base;
   Priv.Entry[0x1B4u / 4u].Value = 0x00001000u;
   expect_unit(&Priv, VENC_WTAB_UNIT_VEPU121, VENC_WTAB_REJ_FORMAT,
               "entry.int_ctrl", 0x1B4u / 4u, 0x1B4u, 0x00001000u);

   /* 0x1B4 有清除位（bit9）。 */
   Priv = Base;
   Priv.Entry[0x1B4u / 4u].Value = 0x00001600u;
   expect_unit(&Priv, VENC_WTAB_UNIT_VEPU121, VENC_WTAB_REJ_FORMAT,
               "entry.int_ctrl", 0x1B4u / 4u, 0x1B4u, 0x00001600u);

   /* 0x1B4 有关中断位（bit8）。 */
   Priv = Base;
   Priv.Entry[0x1B4u / 4u].Value = 0x00001500u;
   expect_unit(&Priv, VENC_WTAB_UNIT_VEPU121, VENC_WTAB_REJ_FORMAT,
               "entry.int_ctrl", 0x1B4u / 4u, 0x1B4u, 0x00001500u);

   /* 0x1AC 的段内重启宏块行数（位 23～16）不是 0。 */
   Priv = Base;
   Priv.Entry[0x1ACu / 4u].Value = 0x0001FFD0u;
   expect_unit(&Priv, VENC_WTAB_UNIT_VEPU121, VENC_WTAB_REJ_FORMAT,
               "entry.rst_ctrl", 0x1ACu / 4u, 0x1ACu, 0x0001FFD0u);

   /* 0x1AC 写了段末 RST，0x1B4 却没开片完成中断使能。 */
   Priv = Base;
   Priv.Entry[0x1ACu / 4u].Value = 0x0100FFD0u;
   expect_unit(&Priv, VENC_WTAB_UNIT_VEPU121, VENC_WTAB_REJ_FORMAT,
               "entry.rst_ctrl", 0x1ACu / 4u, 0x1ACu, 0x0100FFD0u);

   /* 0x1B4 开了片完成中断使能，0x1AC 却没写段末 RST。 */
   Priv = Base;
   Priv.Entry[0x1B4u / 4u].Value = 0x00011400u;
   expect_unit(&Priv, VENC_WTAB_UNIT_VEPU121, VENC_WTAB_REJ_FORMAT,
               "entry.rst_ctrl", 0x1ACu / 4u, 0x1ACu, 0x0000FFD0u);

   /* 0x0D4 不是地址寄存器，标了地址标志：种类是 not-address。 */
   Priv = Base;
   Priv.Entry[0x0D4u / 4u].Flags = RKG_VID_REG_F_IOVA;
   expect_unit(&Priv, VENC_WTAB_UNIT_VEPU121, VENC_WTAB_REJ_KERNEL,
               "entry.reg", 0x0D4u / 4u, 0x0D4u, 0x003FFD90u);
   memset(&Err, 0xAA, sizeof(Err));
   CHECK(venc_wtab_check_unit(&Priv, VENC_WTAB_UNIT_VEPU121, 0x40000000ull,
                              0x01000000ull, &Err) == VENC_WTAB_REJ_KERNEL);
   CHECK(Err.Kind == VENC_WTAB_KIND_NOT_ADDRESS);

   /* 同一份基准写表按单元 6 核：通过。 */
   memset(&Err, 0xAA, sizeof(Err));
   CHECK(venc_wtab_check_unit(&Base, VENC_WTAB_UNIT_VEPU121, 0x40000000ull,
                              0x01000000ull, &Err) == VENC_WTAB_OK);
   CHECK(Err.Code == VENC_WTAB_OK);
   CHECK(Err.Field == NULL);

   /* 范围一步的短名。 */
   CHECK(strcmp(venc_wtab_reason_name(VENC_WTAB_REJ_RANGE), "RANGE") == 0);
}

int
main (void)
{
   test_tables();
   test_init();
   test_sort();
   test_full_table();
   test_hevc_wtab();
   test_header_rejects();
   test_entry_rejects();
   test_address_rejects();
   test_address_unflagged();
   test_full();
   test_names();
   test_regs_control();
   test_regs_base();
   test_regs_status();
   test_regs_rate();
   test_regs_param();
   test_regs_rdo();
   test_regs_scale();
   test_regs_osd();
   test_layout_sizes();
   test_layout_rejects();
   test_numeric_tables();
   test_flat_scl_spec();
   test_unit6();

   if (failures != 0) {
      printf("venc_wtab: %d failure(s)\n", failures);
      return 1;
   }
   printf("venc_wtab: all passed\n");
   return 0;
}
