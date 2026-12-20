/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 压缩头（vcodec_vp9_hdr.c）的主机单测。
 *
 * 码流侧带一个最小的布尔编码器：分裂与归一化和解码器同式，把期望的判别
 * 序列精确编回码流（差分更新下界的定点字节数组，最后向上取整成整字节），
 * 再用被测的解码器逐项解回核对。差分映射的期望值不靠被测代码：按
 * inv_map_table 手算的锚值（旧概率、原始差分、映射结果）写死在用例里，
 * 映射前的原始值与映射后的概率两路都核。
 *
 * 用例分组：
 *   - 解码器原语：手算的固定字节（首字节 0x60 解出标记 0 与字面量 3）、
 *     空指针与零长度拒绝、越界标志。
 *   - 带符号字面量：量值在前、符号位在后，正负两路。
 *   - 差分更新与运动矢量概率更新：标志、原始值、映射结果逐项核对。
 *   - 随机序列编解往返：位、字面量、带符号、差分、mv 各类混合。
 *   - 压缩头前半：tx_mode 三种取值与无损路径、变换概率只随逐块选择、系
 *     数四档更新标志的次序与第 0 频带 3 上下文的边界、skip、基准缺省、
 *     拒绝路径（标记位非 0、越过压缩头末尾、空指针、零长度、插值滤波
 *     保留值）。
 *   - 压缩头后半（帧间）：帧间每一类各至少一例（帧间模式、插值滤波可切
 *     换与固定档 0～3、帧内/帧间、参考方式、单参考、复合参考、y 模式、
 *     分割、运动矢量含高精度位），复合参考允许（纯复合与选择）与不允许
 *     两路，高精度运动矢量一例；帧内帧各项停在基准（skip 之后带非零尾
 *     字节仍通过）；前半后半拼成一条完整帧间压缩头端到端用例。
 * 文档：VID-REG-VP9
 */

#include <stdio.h>
#include <string.h>

#include "vcodec_vp9.h"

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

/*
 * 最小布尔编码器：精确构造。Big 是累计下界的定点字节数组（高位在前），
 * 码流分数 = Big / 2^(8 × ENC_BIG_BYTES)；bit 为 1 时把分裂值加到分数的
 * 位位置 8 + Shifts 上，区间长度与归一化移位和被测解码器同式。取流时截
 * 到 Shifts 之下的整字节再向上加一，保证码流分数不小于下界（判别相等时
 * 解码器读 1，与期望一致）。
 */
#define ENC_BIG_BYTES 16384u

typedef struct {
   uint32_t Range;                /* 区间长度（128～255，初值 255） */
   uint32_t Shifts;               /* 已累计的归一化移位 */
   uint8_t  Big[ENC_BIG_BYTES];   /* 累计下界，高位在前 */
} ENC;

static ENC HdrEnc;               /* 单线程测试共用一份 */

static uint32_t
enc_norm (uint32_t Range)
{
   uint32_t Shift = 0u;

   while (Range != 0u && Range < 128u) {
      Range <<= 1u;
      Shift++;
   }
   return Shift;
}

static void
enc_init (ENC *E)
{
   E->Range = 255u;
   E->Shifts = 0u;
   memset(E->Big, 0, sizeof(E->Big));
}

static void
enc_add (ENC *E, uint32_t Value, uint32_t Shift)
{
   uint32_t ByteIdx = ENC_BIG_BYTES - 1u - Shift / 8u;
   uint32_t Carry = Value << (Shift % 8u);

   while (Carry != 0u) {
      uint32_t Sum;

      if (ByteIdx >= ENC_BIG_BYTES) {
         CHECK(0, "enc: lower bound out of the buffer");
         return;
      }
      Sum = E->Big[ByteIdx] + (Carry & 0xFFu);
      E->Big[ByteIdx] = (uint8_t)(Sum & 0xFFu);
      Carry = (Carry >> 8u) + (Sum >> 8u);
      ByteIdx--;
   }
}

static void
enc_write (ENC *E, uint32_t Bit, uint32_t Prob)
{
   uint32_t Split = (E->Range * Prob + (256u - Prob)) >> 8;
   uint32_t Shift;

   if (Bit != 0u) {
      enc_add(E, Split, ENC_BIG_BYTES * 8u - (8u + E->Shifts));
      E->Range -= Split;
   } else {
      E->Range = Split;
   }
   Shift = enc_norm(E->Range);
   E->Range <<= Shift;
   E->Shifts += Shift;
}

static void
enc_bit (ENC *E, uint32_t Bit)
{
   enc_write(E, Bit, 128u);
}

static void
enc_literal (ENC *E, uint32_t Value, uint32_t Bits)
{
   uint32_t b;

   for (b = Bits; b > 0u; b--)
      enc_bit(E, (Value >> (b - 1u)) & 1u);
}

static void
enc_signed (ENC *E, int32_t Value, uint32_t Bits)
{
   uint32_t Mag = (Value < 0) ? (uint32_t)(-Value) : (uint32_t)Value;

   enc_literal(E, Mag, Bits);
   enc_bit(E, (Value < 0) ? 1u : 0u);
}

/* term-subexp 的编码：三个前缀位分四段，末段按 7 位均匀分布拆两段。 */
static void
enc_term (ENC *E, uint32_t v)
{
   if (v < 16u) {
      enc_bit(E, 0u);
      enc_literal(E, v, 4u);
   } else if (v < 32u) {
      enc_bit(E, 1u);
      enc_bit(E, 0u);
      enc_literal(E, v - 16u, 4u);
   } else if (v < 64u) {
      enc_bit(E, 1u);
      enc_bit(E, 1u);
      enc_bit(E, 0u);
      enc_literal(E, v - 32u, 5u);
   } else {
      uint32_t u = v - 64u;

      enc_bit(E, 1u);
      enc_bit(E, 1u);
      enc_bit(E, 1u);
      if (u < 65u) {
         enc_literal(E, u, 7u);
      } else {
         enc_literal(E, 65u + ((u - 65u) >> 1), 7u);
         enc_bit(E, (u - 65u) & 1u);
      }
   }
}

static void
enc_diff_update (ENC *E, uint32_t Updated, uint32_t Raw)
{
   enc_write(E, Updated, VCODEC_VP9_DIFF_UPDATE_PROB);
   if (Updated != 0u)
      enc_term(E, Raw);
}

static void
enc_mv_update (ENC *E, uint32_t Updated, uint32_t Bits)
{
   enc_write(E, Updated, VCODEC_VP9_MV_UPDATE_PROB);
   if (Updated != 0u)
      enc_literal(E, Bits, 7u);
}

static uint32_t
enc_finish (const ENC *E, uint8_t *Out)
{
   uint32_t Count = E->Shifts / 8u + 3u;
   uint32_t i = Count;

   CHECK(Count <= ENC_BIG_BYTES, "enc: stream %u bytes too long", Count);
   memcpy(Out, E->Big, Count);
   while (i > 0u) {
      i--;
      Out[i] = (uint8_t)(Out[i] + 1u);
      if (Out[i] != 0u)
         break;
   }
   return Count;
}

/*
 * 解码器原语。
 */

/* 手算锚：首字节 0x60 = 0110...，窗口顶 0x60 < 0x80 读出标记 0；之后区
 * 间 128 分裂 64，窗口 0x60 ≥ 0x40 读 1、区间 127，平移后 0x40 ≥ 0x40
 * 再读 1：字面量(2) = 3。第三字节来自编码器取整，不参与判别。 */
static void
test_reader_anchors (void)
{
   static const uint8_t Stream[3] = { 0x60u, 0x00u, 0x01u };
   static const uint8_t BadMarker[3] = { 0x80u, 0x00u, 0x00u };
   VCODEC_VP9_HDR_READER R;
   VCODEC_LAYOUT_ERROR E;
   uint32_t Got;

   memset(&E, 0, sizeof(E));
   CHECK(vcodec_vp9_hdr_reader_init(&R, Stream, sizeof(Stream), &E) ==
            VCODEC_VP9_HDR_OK, "init: %u (%s)", E.Code,
         vcodec_vp9_hdr_reason_name(E.Code));
   CHECK(vcodec_vp9_hdr_reader_error(&R) == 0u, "fresh reader in error");
   CHECK(vcodec_vp9_hdr_read_bit(&R) == 0u, "marker bit");
   CHECK(vcodec_vp9_hdr_read_literal(&R, 2) == 3u, "literal(2)");
   CHECK(vcodec_vp9_hdr_reader_error(&R) == 0u, "in range after reads");

   /* 概率 200 的位：窗口剩 0x20 起，分裂 (128×200 + 56)>>8 = 100，窗口
    * 小于分裂读 0；这类位在随机往返里大量核对。 */
   Got = vcodec_vp9_hdr_read(&R, 200u);
   CHECK(Got == 0u, "read(200) = %u", Got);

   /* 标记位 1 的流：0x80 顶位为 1，判别相等读 1。 */
   memset(&E, 0, sizeof(E));
   CHECK(vcodec_vp9_hdr_reader_init(&R, BadMarker, sizeof(BadMarker), &E) ==
            VCODEC_VP9_HDR_OK, "init bad: %u", E.Code);
   CHECK(vcodec_vp9_hdr_read_bit(&R) == 1u, "bad marker bit");

   /* 越界：把流截到 1 字节，连续读 64 位后标志置位。 */
   memset(&E, 0, sizeof(E));
   CHECK(vcodec_vp9_hdr_reader_init(&R, Stream, 1u, &E) == VCODEC_VP9_HDR_OK,
         "init short: %u", E.Code);
   CHECK(vcodec_vp9_hdr_reader_error(&R) == 0u, "short reader starts fine");
   (void)vcodec_vp9_hdr_read_literal(&R, 64u);
   CHECK(vcodec_vp9_hdr_reader_error(&R) != 0u, "past end not flagged");

   /* 拒绝：空指针与零长度，出参带字段名与取值；Err 可省。 */
   memset(&E, 0, sizeof(E));
   CHECK(vcodec_vp9_hdr_reader_init(&R, NULL, 3u, &E) ==
            VCODEC_VP9_HDR_REJ_POINTER, "null data: %u", E.Code);
   CHECK(E.Code == VCODEC_VP9_HDR_REJ_POINTER && E.Field != NULL &&
            strcmp(E.Field, "data") == 0 && E.Value == 0u,
         "null data: field %s value %u", E.Field != NULL ? E.Field : "(null)",
         E.Value);
   memset(&E, 0, sizeof(E));
   CHECK(vcodec_vp9_hdr_reader_init(&R, Stream, 0u, &E) ==
            VCODEC_VP9_HDR_REJ_SIZE, "zero size: %u", E.Code);
   CHECK(E.Code == VCODEC_VP9_HDR_REJ_SIZE && E.Field != NULL &&
            strcmp(E.Field, "size") == 0 && E.Value == 0u,
         "zero size: field %s value %u", E.Field != NULL ? E.Field : "(null)",
         E.Value);
   CHECK(vcodec_vp9_hdr_reader_init(&R, NULL, 3u, NULL) ==
            VCODEC_VP9_HDR_REJ_POINTER, "err omitted");
}

/* 带符号字面量：量值在前、符号位在后。 */
static void
test_signed (void)
{
   static const int32_t Values[] = { 0, 1, 7, 255, 4095, -1, -7, -255 };
   uint8_t Buf[64];
   unsigned i;

   for (i = 0; i < sizeof(Values) / sizeof(Values[0]); i++) {
      VCODEC_VP9_HDR_READER R;
      int32_t Got;
      uint32_t Size;

      enc_init(&HdrEnc);
      enc_signed(&HdrEnc, Values[i], 12u);
      Size = enc_finish(&HdrEnc, Buf);
      CHECK(vcodec_vp9_hdr_reader_init(&R, Buf, Size, NULL) ==
               VCODEC_VP9_HDR_OK, "signed %d: init", Values[i]);
      Got = vcodec_vp9_hdr_read_signed(&R, 12u);
      CHECK(Got == Values[i], "signed 12 bits: %d, expected %d", Got,
            Values[i]);
      CHECK(vcodec_vp9_hdr_reader_error(&R) == 0u, "signed %d: in range",
            Values[i]);
   }
}

/*
 * 差分更新：锚值按 inv_map_table 手算（查表后围绕旧概率重排），覆盖映射
 * 的两个分支（旧概率 128 上下）与 term-subexp 的四段。
 */
struct diff_anchor {
   uint32_t Old;
   uint32_t Raw;
   uint32_t Mapped;
};

static const struct diff_anchor diff_anchors[] = {
   { 128u,   0u, 124u },   /* 查表 7，重排 127 − 4 */
   { 128u,  20u, 127u },   /* 查表 1 */
   { 128u,  64u, 103u },   /* 查表 49 */
   { 128u, 128u, 187u },   /* 均匀分布段 */
   { 200u,  20u, 201u },   /* 旧概率大于 128，往大处靠 */
   { 240u,  10u, 118u },
   { 129u, 254u,   2u },   /* 末段最大值 254 */
   { 255u,   0u, 248u },
   {   1u,   0u,   8u },
   {  16u,   3u,  47u },
   {  16u,   5u,  73u },
   {  16u,  16u, 216u },   /* 第二段（+16） */
   {  64u,  33u,  56u },   /* 第三段（+32） */
   {  77u,  21u,  78u },
};

static void
test_diff_update_anchors (void)
{
   uint8_t Buf[32];
   unsigned i;

   for (i = 0; i < sizeof(diff_anchors) / sizeof(diff_anchors[0]); i++) {
      const struct diff_anchor *A = &diff_anchors[i];
      VCODEC_VP9_HDR_READER R;
      uint32_t Raw = 99u;
      uint32_t Updated = 99u;
      uint32_t Got;
      uint32_t Size;

      enc_init(&HdrEnc);
      enc_diff_update(&HdrEnc, 1u, A->Raw);
      Size = enc_finish(&HdrEnc, Buf);
      CHECK(vcodec_vp9_hdr_reader_init(&R, Buf, Size, NULL) ==
               VCODEC_VP9_HDR_OK, "old %u raw %u: init", A->Old, A->Raw);
      Got = vcodec_vp9_hdr_diff_update(&R, A->Old, &Raw, &Updated);
      CHECK(Updated == 1u, "old %u raw %u: updated %u", A->Old, A->Raw,
            Updated);
      CHECK(Raw == A->Raw, "old %u: raw %u, expected %u", A->Old, Raw,
            A->Raw);
      CHECK(Got == A->Mapped, "old %u raw %u: mapped %u, expected %u",
            A->Old, A->Raw, Got, A->Mapped);
      CHECK(vcodec_vp9_hdr_reader_error(&R) == 0u, "old %u: in range",
            A->Old);
   }

   /* 不更新：返回旧概率，原始值 0，标志 0。 */
   {
      VCODEC_VP9_HDR_READER R;
      uint32_t Raw = 99u;
      uint32_t Updated = 99u;
      uint32_t Got;
      uint32_t Size;

      enc_init(&HdrEnc);
      enc_diff_update(&HdrEnc, 0u, 0u);
      Size = enc_finish(&HdrEnc, Buf);
      CHECK(vcodec_vp9_hdr_reader_init(&R, Buf, Size, NULL) ==
               VCODEC_VP9_HDR_OK, "no update: init");
      Got = vcodec_vp9_hdr_diff_update(&R, 173u, &Raw, &Updated);
      CHECK(Updated == 0u, "no update: updated %u", Updated);
      CHECK(Raw == 0u, "no update: raw %u", Raw);
      CHECK(Got == 173u, "no update: prob %u", Got);
   }
}

/* 运动矢量概率更新：不走映射，存 (7 位 << 1) | 1 的绝对概率。 */
static void
test_mv_update (void)
{
   static const struct {
      uint32_t Bits;
      uint32_t Want;
   } Cases[] = {
      {   0u,   1u },
      { 100u, 201u },
      { 127u, 255u },
   };
   uint8_t Buf[32];
   unsigned i;

   for (i = 0; i < sizeof(Cases) / sizeof(Cases[0]); i++) {
      VCODEC_VP9_HDR_READER R;
      uint32_t Updated = 99u;
      uint32_t Got;
      uint32_t Size;

      enc_init(&HdrEnc);
      enc_mv_update(&HdrEnc, 1u, Cases[i].Bits);
      Size = enc_finish(&HdrEnc, Buf);
      CHECK(vcodec_vp9_hdr_reader_init(&R, Buf, Size, NULL) ==
               VCODEC_VP9_HDR_OK, "mv bits %u: init", Cases[i].Bits);
      Got = vcodec_vp9_hdr_mv_update(&R, 77u, &Updated);
      CHECK(Updated == 1u, "mv bits %u: updated %u", Cases[i].Bits, Updated);
      CHECK(Got == Cases[i].Want, "mv bits %u: value %u, expected %u",
            Cases[i].Bits, Got, Cases[i].Want);
      CHECK(vcodec_vp9_hdr_reader_error(&R) == 0u, "mv bits %u: in range",
            Cases[i].Bits);
   }

   /* 不更新：返回旧值。 */
   {
      VCODEC_VP9_HDR_READER R;
      uint32_t Updated = 99u;
      uint32_t Size;

      enc_init(&HdrEnc);
      enc_mv_update(&HdrEnc, 0u, 0u);
      Size = enc_finish(&HdrEnc, Buf);
      CHECK(vcodec_vp9_hdr_reader_init(&R, Buf, Size, NULL) ==
               VCODEC_VP9_HDR_OK, "mv no update: init");
      CHECK(vcodec_vp9_hdr_mv_update(&R, 173u, &Updated) == 173u,
            "mv no update: value");
      CHECK(Updated == 0u, "mv no update: updated %u", Updated);
   }
}

/*
 * 随机序列编解往返。种子固定，序列可复现；符号五类混合，覆盖 1～255 的
 * 概率、1～24 位的字面量与差分、mv 两类更新。
 */

static uint32_t
rnd_next (void)
{
   /* xorshift32，种子任意非零 */
   static uint32_t State = 0x3A7D5C21u;

   State ^= State << 13;
   State ^= State >> 17;
   State ^= State << 5;
   return State;
}

static uint32_t
rnd_below (uint32_t Bound)
{
   return rnd_next() % Bound;
}

static void
test_roundtrip_random (void)
{
   static uint8_t Buf[2048];
   unsigned trial;

   for (trial = 0; trial < 200u; trial++) {
      /* 先生成整段符号再编码，编码与解码各走一遍同一张表。 */
      struct {
         uint32_t Kind;      /* 0 位、1 字面量、2 带符号、3 差分、4 mv */
         uint32_t A;
         uint32_t B;
      } Syms[250];
      uint32_t Count = 1u + rnd_below(250u);
      VCODEC_VP9_HDR_READER R;
      uint32_t Size;
      uint32_t n;

      for (n = 0u; n < Count; n++) {
         uint32_t Kind = rnd_below(5u);

         Syms[n].Kind = Kind;
         if (Kind == 0u) {
            Syms[n].A = rnd_below(2u);
            Syms[n].B = 1u + rnd_below(255u);
         } else if (Kind == 1u) {
            uint32_t Bits = 1u + rnd_below(24u);

            Syms[n].A = Bits;
            Syms[n].B = rnd_below(2u) + 2u * rnd_below(1u << (Bits - 1u));
            if (Syms[n].B >= (1u << Bits))
               Syms[n].B = (1u << Bits) - 1u;
         } else if (Kind == 2u) {
            uint32_t Bits = 1u + rnd_below(16u);

            Syms[n].A = Bits;
            Syms[n].B = rnd_below(2u) + 2u * rnd_below(1u << (Bits - 1u));
            if (Syms[n].B >= (1u << Bits))
               Syms[n].B = (1u << Bits) - 1u;
         } else if (Kind == 3u) {
            uint32_t Updated = rnd_below(2u);

            Syms[n].A = Updated;
            Syms[n].B = Updated ? rnd_below(255u) : 0u;
         } else {
            uint32_t Updated = rnd_below(2u);

            Syms[n].A = Updated;
            Syms[n].B = Updated ? rnd_below(128u) : 0u;
         }
      }

      enc_init(&HdrEnc);
      enc_bit(&HdrEnc, 0u);   /* 标记位 */
      for (n = 0u; n < Count; n++) {
         if (Syms[n].Kind == 0u)
            enc_write(&HdrEnc, Syms[n].A, Syms[n].B);
         else if (Syms[n].Kind == 1u)
            enc_literal(&HdrEnc, Syms[n].B, Syms[n].A);
         else if (Syms[n].Kind == 2u)
            enc_signed(&HdrEnc, (int32_t)Syms[n].B, Syms[n].A);
         else if (Syms[n].Kind == 3u)
            enc_diff_update(&HdrEnc, Syms[n].A, Syms[n].B);
         else
            enc_mv_update(&HdrEnc, Syms[n].A, Syms[n].B);
      }
      Size = enc_finish(&HdrEnc, Buf);

      CHECK(vcodec_vp9_hdr_reader_init(&R, Buf, Size, NULL) ==
               VCODEC_VP9_HDR_OK, "trial %u: init", trial);
      CHECK(vcodec_vp9_hdr_read_bit(&R) == 0u, "trial %u: marker", trial);
      for (n = 0u; n < Count; n++) {
         if (Syms[n].Kind == 0u) {
            uint32_t Got = vcodec_vp9_hdr_read(&R, Syms[n].B);

            CHECK(Got == Syms[n].A, "trial %u sym %u: bit %u, expected %u",
                  trial, n, Got, Syms[n].A);
         } else if (Syms[n].Kind == 1u) {
            uint32_t Got = vcodec_vp9_hdr_read_literal(&R, Syms[n].A);

            CHECK(Got == Syms[n].B, "trial %u sym %u: literal %u, "
                  "expected %u", trial, n, Got, Syms[n].B);
         } else if (Syms[n].Kind == 2u) {
            int32_t Got = vcodec_vp9_hdr_read_signed(&R, Syms[n].A);

            CHECK(Got == (int32_t)Syms[n].B, "trial %u sym %u: signed %d, "
                  "expected %d", trial, n, Got, (int32_t)Syms[n].B);
         } else if (Syms[n].Kind == 3u) {
            uint32_t Raw = 99u;
            uint32_t Updated = 99u;

            (void)vcodec_vp9_hdr_diff_update(&R, 128u, &Raw, &Updated);
            CHECK(Updated == Syms[n].A && Raw == Syms[n].B,
                  "trial %u sym %u: diff %u/%u, expected %u/%u", trial, n,
                  Updated, Raw, Syms[n].A, Syms[n].B);
         } else {
            uint32_t Updated = 99u;
            uint32_t Got = vcodec_vp9_hdr_mv_update(&R, 128u, &Updated);

            CHECK(Updated == Syms[n].A, "trial %u sym %u: mv flag %u",
                  trial, n, Updated);
            if (Updated != 0u)
               CHECK(Got == ((Syms[n].B << 1) | 1u),
                     "trial %u sym %u: mv %u", trial, n, Got);
         }
      }
      CHECK(vcodec_vp9_hdr_reader_error(&R) == 0u, "trial %u: in range",
            trial);
   }
}

/*
 * 压缩头前半。
 */

/* 基准（缺省表）里要用的几个旧概率，与 vcodec_vp9_test.c 抽查的字节相
 * 同，可互为对照。 */
#define BASE_TX8_0      100u
#define BASE_TX8_1       66u
#define BASE_TX16_0_0    20u
#define BASE_TX16_1_0    15u
#define BASE_TX32_0_0     3u
#define BASE_TX32_1_0     5u
#define BASE_SKIP_0     192u
#define BASE_SKIP_1     128u
#define BASE_SKIP_2      64u
#define BASE_COEF_4X4_Y_INTRA_0   195u
#define BASE_COEF_4X4_Y_INTRA_1    84u
#define BASE_COEF_4X4_UV_INTRA_0  214u
#define BASE_COEF_4X4_Y_INTER_0   191u
#define BASE_COEF_8X8_Y_INTRA_0   125u
#define BASE_INTER_MODE_0_0        2u
#define BASE_INTER_MODE_0_1      173u
#define BASE_INTERP_0_0          235u
#define BASE_INTERP_0_1          162u
#define BASE_INTRA_INTER_0         9u
#define BASE_INTRA_INTER_1       102u
#define BASE_COMP_INTER_0       239u
#define BASE_COMP_REF_0           50u
#define BASE_SINGLE_REF_0_0      33u
#define BASE_SINGLE_REF_0_1      16u
#define BASE_YMODE_0_0            65u
#define BASE_PARTITION_0_0       199u
#define BASE_MV_JOINT_0           32u

static void
check_base_default (void)
{
   VCODEC_VP9_HDR_BASE B;
   uint32_t Tx;

   vcodec_vp9_hdr_base_default(&B);
   CHECK(B.Tx8x8[0][0] == BASE_TX8_0 && B.Tx8x8[1][0] == BASE_TX8_1,
         "base tx8x8 %u %u", B.Tx8x8[0][0], B.Tx8x8[1][0]);
   CHECK(B.Tx16x16[0][0] == BASE_TX16_0_0 && B.Tx16x16[1][0] == BASE_TX16_1_0,
         "base tx16x16 %u %u", B.Tx16x16[0][0], B.Tx16x16[1][0]);
   CHECK(B.Tx32x32[0][0] == BASE_TX32_0_0 && B.Tx32x32[1][0] == BASE_TX32_1_0,
         "base tx32x32 %u %u", B.Tx32x32[0][0], B.Tx32x32[1][0]);
   CHECK(B.Skip[0] == BASE_SKIP_0 && B.Skip[1] == BASE_SKIP_1 &&
            B.Skip[2] == BASE_SKIP_2, "base skip %u %u %u", B.Skip[0],
         B.Skip[1], B.Skip[2]);
   CHECK(B.Coef[0][0][0][0][0][0] == BASE_COEF_4X4_Y_INTRA_0 &&
            B.Coef[0][0][0][0][1][0] == BASE_COEF_4X4_Y_INTRA_1,
         "base coef 4x4 %u %u", B.Coef[0][0][0][0][0][0],
         B.Coef[0][0][0][0][1][0]);
   CHECK(B.Coef[0][1][0][0][0][0] == BASE_COEF_4X4_UV_INTRA_0,
         "base coef 4x4 uv %u", B.Coef[0][1][0][0][0][0]);
   CHECK(B.Coef[0][0][1][0][0][0] == BASE_COEF_4X4_Y_INTER_0,
         "base coef 4x4 inter %u", B.Coef[0][0][1][0][0][0]);
   CHECK(B.Coef[1][0][0][0][0][0] == BASE_COEF_8X8_Y_INTRA_0,
         "base coef 8x8 %u", B.Coef[1][0][0][0][0][0]);
   /* 帧间各组与运动矢量：与 vcodec_vp9_probs.c 的导入表互为对照。 */
   CHECK(B.InterMode[0][0] == BASE_INTER_MODE_0_0 &&
            B.InterMode[0][1] == BASE_INTER_MODE_0_1 &&
            B.InterMode[6][2] == 30u, "base inter mode %u %u %u",
         B.InterMode[0][0], B.InterMode[0][1], B.InterMode[6][2]);
   CHECK(B.InterpFilter[0][0] == BASE_INTERP_0_0 &&
            B.InterpFilter[0][1] == BASE_INTERP_0_1, "base interp %u %u",
         B.InterpFilter[0][0], B.InterpFilter[0][1]);
   CHECK(B.IntraInter[0] == BASE_INTRA_INTER_0 &&
            B.IntraInter[1] == BASE_INTRA_INTER_1, "base intra inter %u %u",
         B.IntraInter[0], B.IntraInter[1]);
   CHECK(B.CompInter[0] == BASE_COMP_INTER_0 && B.CompInter[4] == 41u,
         "base comp inter %u %u", B.CompInter[0], B.CompInter[4]);
   CHECK(B.CompRef[0] == BASE_COMP_REF_0 && B.CompRef[4] == 226u,
         "base comp ref %u %u", B.CompRef[0], B.CompRef[4]);
   CHECK(B.SingleRef[0][0] == BASE_SINGLE_REF_0_0 &&
            B.SingleRef[0][1] == BASE_SINGLE_REF_0_1 &&
            B.SingleRef[4][1] == 247u, "base single ref %u %u %u",
         B.SingleRef[0][0], B.SingleRef[0][1], B.SingleRef[4][1]);
   CHECK(B.YMode[0][0] == BASE_YMODE_0_0 && B.YMode[3][8] == 29u,
         "base y mode %u %u", B.YMode[0][0], B.YMode[3][8]);
   CHECK(B.Partition[0][0] == BASE_PARTITION_0_0 && B.Partition[15][2] == 6u,
         "base partition %u %u", B.Partition[0][0], B.Partition[15][2]);
   CHECK(B.Mv.Joint[0] == BASE_MV_JOINT_0 && B.Mv.Joint[2] == 96u &&
            B.Mv.Comp[0].Sign == 128u && B.Mv.Comp[0].Classes[0] == 224u &&
            B.Mv.Comp[0].Class0 == 216u && B.Mv.Comp[0].Bits[9] == 240u &&
            B.Mv.Comp[0].Class0Fp[1][2] == 64u && B.Mv.Comp[1].Fp[0] == 64u &&
            B.Mv.Comp[0].Class0Hp == 160u && B.Mv.Comp[1].Hp == 128u,
         "base mv %u %u %u %u", B.Mv.Joint[0], B.Mv.Comp[0].Sign,
         B.Mv.Comp[0].Class0, B.Mv.Comp[1].Hp);
   /* 缺省系数表第 0 频带第 3～5 个上下文是补的 0。 */
   for (Tx = 0u; Tx < 4u; Tx++) {
      uint32_t Ctx;

      for (Ctx = 3u; Ctx < 6u; Ctx++) {
         CHECK(B.Coef[Tx][0][0][0][Ctx][0] == 0u,
               "base coef band0 ctx%u not zero", Ctx);
      }
   }
}

/* 一档系数的编码与核对：项的次序与解析相同（平面、参考、频带、上下文、
 * 节点，第 0 频带 3 个上下文）。项 n 的取值是固定花样：每 5 项更新一
 * 次，原始值取锚值表循环。 */
static const uint8_t pattern_raws[5] = { 3u, 20u, 16u, 0u, 64u };

static uint32_t
coef_item_count (void)
{
   return 2u * 2u * (3u * 3u + 5u * 6u * 3u);   /* 平面 × 参考 × 各频带项 */
}

static uint32_t
coef_pattern_updated (uint32_t n)
{
   return (n % 5u) != 4u;
}

static uint32_t
coef_pattern_raw (uint32_t n)
{
   return pattern_raws[n % 5u];
}

static void
enc_coef_size (ENC *E, uint32_t Updated)
{
   uint32_t n;
   uint32_t Total = coef_item_count();

   enc_bit(E, Updated);
   if (Updated == 0u)
      return;
   for (n = 0u; n < Total; n++) {
      if (coef_pattern_updated(n))
         enc_diff_update(E, 1u, coef_pattern_raw(n));
      else
         enc_diff_update(E, 0u, 0u);
   }
}

/* 解码侧同式：核对一档系数的全部项。更新项核标志与原始值（映射结果除
 * 锚位外按 1～255 范围核，锚位在调用方单独核），未更新项核概率回基准。 */
static void
check_coef_size (const VCODEC_VP9_HDR *Out, const VCODEC_VP9_HDR_BASE *B,
                 uint32_t Size, uint32_t Updated, const char *Name)
{
   uint32_t n = 0u;
   uint32_t Plane;
   uint32_t Ref;
   uint32_t Band;
   uint32_t Ctx;
   uint32_t CtxCount;
   uint32_t Node;

   CHECK(Out->CoefUpdate[Size] == Updated, "%s: coef update flag %u", Name,
         Out->CoefUpdate[Size]);
   if (Updated == 0u)
      return;
   for (Plane = 0u; Plane < 2u; Plane++) {
      for (Ref = 0u; Ref < 2u; Ref++) {
         for (Band = 0u; Band < 6u; Band++) {
            CtxCount = (Band == 0u) ? 3u : 6u;
            for (Ctx = 0u; Ctx < CtxCount; Ctx++) {
               for (Node = 0u; Node < 3u; Node++) {
                  const VCODEC_VP9_HDR_PROB *Item =
                     &Out->Coef[Size][Plane][Ref][Band][Ctx][Node];
                  uint32_t Old = B->Coef[Size][Plane][Ref][Band][Ctx][Node];

                  if (coef_pattern_updated(n)) {
                     uint32_t Raw = coef_pattern_raw(n);

                     CHECK(Item->Update == 1u,
                           "%s: item %u not updated", Name, n);
                     CHECK(Item->Raw == Raw,
                           "%s: item %u raw %u, expected %u", Name, n,
                           Item->Raw, Raw);
                     CHECK(Item->Prob >= 1u && Item->Prob <= 255u,
                           "%s: item %u prob %u", Name, n, Item->Prob);
                  } else {
                     CHECK(Item->Update == 0u,
                           "%s: item %u updated unexpectedly", Name, n);
                     CHECK(Item->Raw == 0u, "%s: item %u raw %u", Name, n,
                           Item->Raw);
                     CHECK(Item->Prob == Old,
                           "%s: item %u prob %u, expected base %u", Name, n,
                           Item->Prob, Old);
                  }
                  n++;
               }
            }
         }
      }
   }
   CHECK(n == coef_item_count(), "%s: item count %u", Name, n);
}

/* tx_mode 为逐块选择的一整份流：变换概率部分更新、系数四档全更新、
 * skip 三项两更新一不动。 */
static void
test_parse_tx_select (void)
{
   static uint8_t Buf[2048];
   static VCODEC_VP9_HDR Out;
   static VCODEC_VP9_HDR_BASE Base;
   VCODEC_LAYOUT_ERROR E;
   VCODEC_VP9_HDR_INPUT In;
   uint32_t Size;

   vcodec_vp9_hdr_base_default(&Base);
   enc_init(&HdrEnc);
   enc_bit(&HdrEnc, 0u);                    /* 标记位 */
   enc_literal(&HdrEnc, 3u, 2u);            /* ALLOW_32X32 档 */
   enc_bit(&HdrEnc, 1u);                    /* 逐块选择 */
   /* 变换概率：8×8 两项、16×16 四项、32×32 六项，次序照解析。 */
   enc_diff_update(&HdrEnc, 1u, 20u);       /* tx8x8[0][0]：旧 100 */
   enc_diff_update(&HdrEnc, 0u, 0u);        /* tx8x8[1][0] 不更新（旧 66） */
   enc_diff_update(&HdrEnc, 1u, 16u);       /* tx16x16[0][0]：旧 20 */
   enc_diff_update(&HdrEnc, 0u, 0u);        /* [0][1] 不更新 */
   enc_diff_update(&HdrEnc, 1u, 5u);        /* tx16x16[1][0]：旧 15 */
   enc_diff_update(&HdrEnc, 0u, 0u);
   enc_diff_update(&HdrEnc, 1u, 64u);       /* tx32x32[0][0]：旧 3 */
   enc_diff_update(&HdrEnc, 0u, 0u);
   enc_diff_update(&HdrEnc, 0u, 0u);
   enc_diff_update(&HdrEnc, 1u, 128u);      /* tx32x32[1][0]：旧 5 */
   enc_diff_update(&HdrEnc, 0u, 0u);
   enc_diff_update(&HdrEnc, 0u, 0u);
   /* 系数四档全更新。 */
   enc_coef_size(&HdrEnc, 1u);
   enc_coef_size(&HdrEnc, 1u);
   enc_coef_size(&HdrEnc, 1u);
   enc_coef_size(&HdrEnc, 1u);
   /* skip：两项更新一项不动。 */
   enc_diff_update(&HdrEnc, 1u, 20u);       /* skip[0]：旧 192 */
   enc_diff_update(&HdrEnc, 0u, 0u);
   enc_diff_update(&HdrEnc, 1u, 0u);        /* skip[2]：旧 64 */
   Size = enc_finish(&HdrEnc, Buf);

   memset(&In, 0, sizeof(In));
   In.Data = Buf;
   In.Size = Size;
   In.Lossless = 0u;
   In.IntraOnly = 1u;
   memset(&E, 0, sizeof(E));
   CHECK(vcodec_vp9_hdr_parse(&In, &Base, &Out, &E) == VCODEC_VP9_HDR_OK,
         "tx select: %u (%s) field %s value %u", E.Code,
         vcodec_vp9_hdr_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);

   CHECK(Out.TxMode == VCODEC_VP9_TX_MODE_SELECT, "tx mode %u", Out.TxMode);
   CHECK(Out.TxProbsRead == 1u, "tx probs read %u", Out.TxProbsRead);

   /* 变换概率：锚位精确核（标志、原始值、映射结果），未更新项回基准。 */
   CHECK(Out.Tx8x8[0][0].Update == 1u && Out.Tx8x8[0][0].Raw == 20u &&
            Out.Tx8x8[0][0].Prob == 99u,
         "tx8x8[0][0]: %u/%u/%u", Out.Tx8x8[0][0].Update,
         Out.Tx8x8[0][0].Raw, Out.Tx8x8[0][0].Prob);
   CHECK(Out.Tx8x8[1][0].Update == 0u && Out.Tx8x8[1][0].Prob == BASE_TX8_1,
         "tx8x8[1][0]: %u/%u/%u", Out.Tx8x8[1][0].Update,
         Out.Tx8x8[1][0].Raw, Out.Tx8x8[1][0].Prob);
   CHECK(Out.Tx16x16[0][0].Update == 1u && Out.Tx16x16[0][0].Raw == 16u &&
            Out.Tx16x16[0][0].Prob == 216u,
         "tx16x16[0][0]: %u/%u/%u", Out.Tx16x16[0][0].Update,
         Out.Tx16x16[0][0].Raw, Out.Tx16x16[0][0].Prob);
   CHECK(Out.Tx16x16[1][0].Update == 1u && Out.Tx16x16[1][0].Raw == 5u &&
            Out.Tx16x16[1][0].Prob == 73u,
         "tx16x16[1][0]: %u/%u/%u", Out.Tx16x16[1][0].Update,
         Out.Tx16x16[1][0].Raw, Out.Tx16x16[1][0].Prob);
   CHECK(Out.Tx32x32[0][0].Update == 1u && Out.Tx32x32[0][0].Raw == 64u &&
            Out.Tx32x32[0][0].Prob == 50u,
         "tx32x32[0][0]: %u/%u/%u", Out.Tx32x32[0][0].Update,
         Out.Tx32x32[0][0].Raw, Out.Tx32x32[0][0].Prob);
   CHECK(Out.Tx32x32[1][0].Update == 1u && Out.Tx32x32[1][0].Raw == 128u &&
            Out.Tx32x32[1][0].Prob == 119u,
         "tx32x32[1][0]: %u/%u/%u", Out.Tx32x32[1][0].Update,
         Out.Tx32x32[1][0].Raw, Out.Tx32x32[1][0].Prob);

   /* 系数四档：逐项核标志与原始值。 */
   CHECK(Out.CoefUpdate[0] == 1u && Out.CoefUpdate[1] == 1u &&
            Out.CoefUpdate[2] == 1u && Out.CoefUpdate[3] == 1u,
         "coef flags %u %u %u %u", Out.CoefUpdate[0], Out.CoefUpdate[1],
         Out.CoefUpdate[2], Out.CoefUpdate[3]);
   check_coef_size(&Out, &Base, 0u, 1u, "coef 4x4");
   check_coef_size(&Out, &Base, 1u, 1u, "coef 8x8");
   check_coef_size(&Out, &Base, 2u, 1u, "coef 16x16");
   check_coef_size(&Out, &Base, 3u, 1u, "coef 32x32");

   /* 锚位映射结果精确核：第 0 项（旧 195、原始 3）、第 1 项（旧 29、原
    * 始 20）、上下文 1 首项（项 3，旧 84、原始 0）、帧间参考首项（项 99，
    * 旧 191、不更新）、色度平面首项（项 198，旧 214、原始 0）、8×8 首项
    * （旧 125、原始 3）。 */
   CHECK(Out.Coef[0][0][0][0][0][0].Update == 1u &&
            Out.Coef[0][0][0][0][0][0].Raw == 3u &&
            Out.Coef[0][0][0][0][0][0].Prob == 172u,
         "coef 4x4 item0: %u/%u/%u", Out.Coef[0][0][0][0][0][0].Update,
         Out.Coef[0][0][0][0][0][0].Raw, Out.Coef[0][0][0][0][0][0].Prob);
   CHECK(Out.Coef[0][0][0][0][0][1].Raw == 20u &&
            Out.Coef[0][0][0][0][0][1].Prob == 28u,
         "coef 4x4 item1: %u/%u", Out.Coef[0][0][0][0][0][1].Raw,
         Out.Coef[0][0][0][0][0][1].Prob);
   CHECK(Out.Coef[0][0][0][0][1][0].Raw == 0u &&
            Out.Coef[0][0][0][0][1][0].Prob == 80u,
         "coef 4x4 ctx1 item: %u/%u", Out.Coef[0][0][0][0][1][0].Raw,
         Out.Coef[0][0][0][0][1][0].Prob);
   CHECK(Out.Coef[0][0][1][0][0][0].Raw == 0u &&
            Out.Coef[0][0][1][0][0][0].Prob == 191u,
         "coef 4x4 inter: %u/%u", Out.Coef[0][0][1][0][0][0].Raw,
         Out.Coef[0][0][1][0][0][0].Prob);
   CHECK(Out.Coef[0][1][0][0][0][0].Raw == 0u &&
            Out.Coef[0][1][0][0][0][0].Prob == 218u,
         "coef 4x4 uv: %u/%u", Out.Coef[0][1][0][0][0][0].Raw,
         Out.Coef[0][1][0][0][0][0].Prob);
   CHECK(Out.Coef[1][0][0][0][0][0].Raw == 3u &&
            Out.Coef[1][0][0][0][0][0].Prob == 148u,
         "coef 8x8 item0: %u/%u", Out.Coef[1][0][0][0][0][0].Raw,
         Out.Coef[1][0][0][0][0][0].Prob);
   /* 第 0 频带的第 3～5 个上下文码流不读，停在基准值 0。 */
   CHECK(Out.Coef[0][0][0][0][3][0].Update == 0u &&
            Out.Coef[0][0][0][0][3][0].Prob == 0u,
         "coef band0 ctx3: %u/%u", Out.Coef[0][0][0][0][3][0].Update,
         Out.Coef[0][0][0][0][3][0].Prob);

   /* skip：锚位精确核（旧 64、原始 0 映射回 60）。 */
   CHECK(Out.Skip[0].Update == 1u && Out.Skip[0].Raw == 20u &&
            Out.Skip[0].Prob == 193u,
         "skip[0]: %u/%u/%u", Out.Skip[0].Update, Out.Skip[0].Raw,
         Out.Skip[0].Prob);
   CHECK(Out.Skip[1].Update == 0u && Out.Skip[1].Prob == BASE_SKIP_1,
         "skip[1]: %u/%u", Out.Skip[1].Update, Out.Skip[1].Prob);
   CHECK(Out.Skip[2].Update == 1u && Out.Skip[2].Raw == 0u &&
            Out.Skip[2].Prob == 60u,
         "skip[2]: %u/%u/%u", Out.Skip[2].Update, Out.Skip[2].Raw,
         Out.Skip[2].Prob);
}

/* tx_mode 固定 16×16：不读变换概率；系数只到 16×16 档，中间档不更新。 */
static void
test_parse_tx16 (void)
{
   static uint8_t Buf[2048];
   static VCODEC_VP9_HDR Out;
   static VCODEC_VP9_HDR_BASE Base;
   VCODEC_VP9_HDR_INPUT In;

   vcodec_vp9_hdr_base_default(&Base);
   enc_init(&HdrEnc);
   enc_bit(&HdrEnc, 0u);
   enc_literal(&HdrEnc, 2u, 2u);            /* ALLOW_16X16，无后续位 */
   enc_coef_size(&HdrEnc, 1u);              /* 4×4 更新 */
   enc_coef_size(&HdrEnc, 0u);              /* 8×8 不更新 */
   enc_coef_size(&HdrEnc, 1u);              /* 16×16 更新 */
   enc_diff_update(&HdrEnc, 0u, 0u);        /* skip 三项全不更新 */
   enc_diff_update(&HdrEnc, 0u, 0u);
   enc_diff_update(&HdrEnc, 0u, 0u);

   memset(&In, 0, sizeof(In));
   In.Data = Buf;
   In.Size = enc_finish(&HdrEnc, Buf);
   In.Lossless = 0u;
   In.IntraOnly = 1u;
   CHECK(vcodec_vp9_hdr_parse(&In, &Base, &Out, NULL) == VCODEC_VP9_HDR_OK,
         "tx16 parse");

   CHECK(Out.TxMode == VCODEC_VP9_TX_ALLOW_16X16, "tx mode %u", Out.TxMode);
   CHECK(Out.TxProbsRead == 0u, "tx probs read %u", Out.TxProbsRead);
   CHECK(Out.Tx8x8[0][0].Update == 0u && Out.Tx8x8[0][0].Prob == BASE_TX8_0,
         "tx8x8 untouched");
   /* 帧内帧没有帧间各项：参考方式固定单参考，帧间各组停在基准。 */
   CHECK(Out.ReferenceMode == VCODEC_VP9_REF_SINGLE, "ref mode %u",
         Out.ReferenceMode);
   CHECK(Out.InterpProbsRead == 0u, "interp probs read %u",
         Out.InterpProbsRead);
   CHECK(Out.InterMode[0][0].Prob == BASE_INTER_MODE_0_0 &&
            Out.InterMode[0][0].Update == 0u, "inter mode untouched");
   CHECK(Out.YMode[0][0].Prob == BASE_YMODE_0_0 && Out.YMode[0][0].Update == 0u,
         "y mode untouched");
   CHECK(Out.Partition[0][0].Prob == BASE_PARTITION_0_0 &&
            Out.Partition[0][0].Update == 0u, "partition untouched");
   CHECK(Out.Mv.Joint[0].Prob == BASE_MV_JOINT_0 && Out.Mv.Joint[0].Update == 0u,
         "mv joint untouched");
   CHECK(Out.Mv.Comp[0].Hp.Prob == 128u && Out.Mv.Comp[1].Hp.Prob == 128u,
         "mv hp untouched");
   CHECK(Out.CoefUpdate[0] == 1u && Out.CoefUpdate[1] == 0u &&
            Out.CoefUpdate[2] == 1u && Out.CoefUpdate[3] == 0u,
         "coef flags %u %u %u %u", Out.CoefUpdate[0], Out.CoefUpdate[1],
         Out.CoefUpdate[2], Out.CoefUpdate[3]);
   check_coef_size(&Out, &Base, 0u, 1u, "coef 4x4");
   check_coef_size(&Out, &Base, 1u, 0u, "coef 8x8");
   check_coef_size(&Out, &Base, 2u, 1u, "coef 16x16");
   check_coef_size(&Out, &Base, 3u, 0u, "coef 32x32");
   CHECK(Out.Skip[0].Prob == BASE_SKIP_0 && Out.Skip[2].Prob == BASE_SKIP_2,
         "skip untouched");
}

/* 无损帧：tx_mode 不读、固定 ONLY_4X4，系数只读 4×4 一档。 */
static void
test_parse_lossless (void)
{
   static uint8_t Buf[2048];
   static VCODEC_VP9_HDR Out;
   static VCODEC_VP9_HDR_BASE Base;
   VCODEC_VP9_HDR_INPUT In;
   uint32_t n;

   vcodec_vp9_hdr_base_default(&Base);
   enc_init(&HdrEnc);
   enc_bit(&HdrEnc, 0u);
   /* 无 tx_mode：系数 4×4 一档，第 0 项更新（旧 195、原始 3），其余不动；
      skip 第一项更新（旧 192、原始 20）。 */
   enc_bit(&HdrEnc, 1u);
   enc_diff_update(&HdrEnc, 1u, 3u);
   for (n = 1u; n < coef_item_count(); n++)
      enc_diff_update(&HdrEnc, 0u, 0u);
   enc_diff_update(&HdrEnc, 1u, 20u);
   enc_diff_update(&HdrEnc, 0u, 0u);
   enc_diff_update(&HdrEnc, 0u, 0u);

   memset(&In, 0, sizeof(In));
   In.Data = Buf;
   In.Size = enc_finish(&HdrEnc, Buf);
   In.Lossless = 1u;
   In.IntraOnly = 1u;
   CHECK(vcodec_vp9_hdr_parse(&In, &Base, &Out, NULL) == VCODEC_VP9_HDR_OK,
         "lossless parse");

   CHECK(Out.TxMode == VCODEC_VP9_TX_ONLY_4X4, "tx mode %u", Out.TxMode);
   CHECK(Out.TxProbsRead == 0u, "tx probs read %u", Out.TxProbsRead);
   CHECK(Out.CoefUpdate[0] == 1u && Out.CoefUpdate[1] == 0u &&
            Out.CoefUpdate[2] == 0u && Out.CoefUpdate[3] == 0u,
         "coef flags %u %u %u %u", Out.CoefUpdate[0], Out.CoefUpdate[1],
         Out.CoefUpdate[2], Out.CoefUpdate[3]);
   CHECK(Out.Coef[0][0][0][0][0][0].Raw == 3u &&
            Out.Coef[0][0][0][0][0][0].Prob == 172u,
         "lossless coef item0: %u/%u", Out.Coef[0][0][0][0][0][0].Raw,
         Out.Coef[0][0][0][0][0][0].Prob);
   /* 其余各项不带差分：标志 0、概率回基准。这一份不走花样核对（上面
    * check_coef_size 假定全档按花样更新），逐项直接核。 */
   {
      uint32_t Plane;
      uint32_t Ref;
      uint32_t Band;
      uint32_t Ctx;
      uint32_t CtxCount;
      uint32_t Node;
      uint32_t n = 0u;

      CHECK(Out.CoefUpdate[0] == 1u, "lossless coef flag %u",
            Out.CoefUpdate[0]);
      for (Plane = 0u; Plane < 2u; Plane++) {
         for (Ref = 0u; Ref < 2u; Ref++) {
            for (Band = 0u; Band < 6u; Band++) {
               CtxCount = (Band == 0u) ? 3u : 6u;
               for (Ctx = 0u; Ctx < CtxCount; Ctx++) {
                  for (Node = 0u; Node < 3u; Node++) {
                     const VCODEC_VP9_HDR_PROB *Item =
                        &Out.Coef[0][Plane][Ref][Band][Ctx][Node];
                     uint32_t Old =
                        Base.Coef[0][Plane][Ref][Band][Ctx][Node];

                     if (n != 0u) {
                        CHECK(Item->Update == 0u,
                              "lossless: item %u updated", n);
                        CHECK(Item->Raw == 0u, "lossless: item %u raw %u",
                              n, Item->Raw);
                        CHECK(Item->Prob == Old,
                              "lossless: item %u prob %u, expected %u", n,
                              Item->Prob, Old);
                     }
                     n++;
                  }
               }
            }
         }
      }
      CHECK(n == coef_item_count(), "lossless: item count %u", n);
   }
   check_coef_size(&Out, &Base, 1u, 0u, "coef 8x8");
   CHECK(Out.Skip[0].Prob == 193u, "lossless skip %u", Out.Skip[0].Prob);
   CHECK(Out.Skip[1].Prob == BASE_SKIP_1 && Out.Skip[2].Prob == BASE_SKIP_2,
         "lossless skip 1/2");
}

/* 基准可省：省时按缺省表，未更新项的概率与导入的缺省表相同。 */
static void
test_parse_base_null (void)
{
   static uint8_t Buf[2048];
   static VCODEC_VP9_HDR Out;
   VCODEC_VP9_HDR_INPUT In;

   enc_init(&HdrEnc);
   enc_bit(&HdrEnc, 0u);
   enc_literal(&HdrEnc, 1u, 2u);            /* ALLOW_8X8 */
   enc_coef_size(&HdrEnc, 0u);              /* 两档都不更新 */
   enc_coef_size(&HdrEnc, 0u);
   enc_diff_update(&HdrEnc, 0u, 0u);
   enc_diff_update(&HdrEnc, 0u, 0u);
   enc_diff_update(&HdrEnc, 0u, 0u);

   memset(&In, 0, sizeof(In));
   In.Data = Buf;
   In.Size = enc_finish(&HdrEnc, Buf);
   In.Lossless = 0u;
   In.IntraOnly = 1u;
   CHECK(vcodec_vp9_hdr_parse(&In, NULL, &Out, NULL) == VCODEC_VP9_HDR_OK,
         "base null parse");
   CHECK(Out.TxMode == VCODEC_VP9_TX_ALLOW_8X8, "tx mode %u", Out.TxMode);
   CHECK(Out.Skip[0].Prob == vcodec_vp9_skip_probs[0] &&
            Out.Skip[1].Prob == vcodec_vp9_skip_probs[1] &&
            Out.Skip[2].Prob == vcodec_vp9_skip_probs[2],
         "skip vs default table");
   CHECK(Out.Tx8x8[0][0].Prob == vcodec_vp9_tx_probs_8x8[0],
         "tx8x8 vs default table");
   CHECK(Out.Coef[0][0][0][0][0][0].Prob ==
               vcodec_vp9_coef_probs_4x4[0][0][0][0][0],
         "coef vs default table");
}

/* 拒绝路径：空入参、零长度、标记位非 0、越过压缩头末尾；Out 与 Err 可省。 */
static void
test_parse_rejects (void)
{
   static uint8_t Buf[64];
   static VCODEC_VP9_HDR Out;
   static VCODEC_VP9_HDR_BASE Base;
   VCODEC_LAYOUT_ERROR E;
   VCODEC_VP9_HDR_INPUT In;
   uint32_t Size;

   vcodec_vp9_hdr_base_default(&Base);

   /* 空入参与零长度。 */
   memset(&E, 0, sizeof(E));
   CHECK(vcodec_vp9_hdr_parse(NULL, &Base, &Out, &E) ==
            VCODEC_VP9_HDR_REJ_POINTER, "null input: %u", E.Code);
   CHECK(E.Code == VCODEC_VP9_HDR_REJ_POINTER && E.Field != NULL &&
            strcmp(E.Field, "input") == 0, "null input: field %s",
         E.Field != NULL ? E.Field : "(null)");

   memset(&In, 0, sizeof(In));
   In.Data = NULL;
   In.Size = 16u;
   memset(&E, 0, sizeof(E));
   CHECK(vcodec_vp9_hdr_parse(&In, &Base, &Out, &E) ==
            VCODEC_VP9_HDR_REJ_POINTER, "null data: %u", E.Code);
   CHECK(E.Field != NULL && strcmp(E.Field, "data") == 0,
         "null data: field %s", E.Field != NULL ? E.Field : "(null)");

   memset(&In, 0, sizeof(In));
   In.Data = Buf;
   In.Size = 0u;
   memset(&E, 0, sizeof(E));
   CHECK(vcodec_vp9_hdr_parse(&In, &Base, &Out, &E) ==
            VCODEC_VP9_HDR_REJ_SIZE, "zero size: %u", E.Code);
   CHECK(E.Field != NULL && strcmp(E.Field, "size") == 0 && E.Value == 0u,
         "zero size: field %s value %u", E.Field != NULL ? E.Field : "(null)",
         E.Value);

   /* 标记位非 0：首字节 0x80。 */
   memset(Buf, 0, sizeof(Buf));
   Buf[0] = 0x80u;
   memset(&In, 0, sizeof(In));
   In.Data = Buf;
   In.Size = 8u;
   memset(&E, 0, sizeof(E));
   CHECK(vcodec_vp9_hdr_parse(&In, &Base, &Out, &E) ==
            VCODEC_VP9_HDR_REJ_MARKER, "marker: %u (%s)", E.Code,
         vcodec_vp9_hdr_reason_name(E.Code));
   CHECK(E.Field != NULL && strcmp(E.Field, "marker") == 0 && E.Value == 1u,
         "marker: field %s value %u", E.Field != NULL ? E.Field : "(null)",
         E.Value);

   /* 插值滤波的保留值（DXVA 3 位字段的 5～7）：入参核对按原因拒绝，出参
    * 带字段名与取值。 */
   memset(&In, 0, sizeof(In));
   In.Data = Buf;
   In.Size = 16u;
   In.InterpFilter = 5u;
   memset(&E, 0, sizeof(E));
   CHECK(vcodec_vp9_hdr_parse(&In, &Base, &Out, &E) ==
            VCODEC_VP9_HDR_REJ_FILTER, "interp reserved: %u (%s)", E.Code,
         vcodec_vp9_hdr_reason_name(E.Code));
   CHECK(E.Field != NULL && strcmp(E.Field, "interp_filter") == 0 &&
            E.Value == 5u,
         "interp reserved: field %s value %u",
         E.Field != NULL ? E.Field : "(null)", E.Value);

   /* 越过压缩头末尾：一份完整流截短到 3 字节，各项读穿后越界。 */
   enc_init(&HdrEnc);
   enc_bit(&HdrEnc, 0u);
   enc_literal(&HdrEnc, 3u, 2u);
   enc_bit(&HdrEnc, 1u);
   enc_coef_size(&HdrEnc, 1u);
   enc_coef_size(&HdrEnc, 1u);
   enc_coef_size(&HdrEnc, 1u);
   enc_coef_size(&HdrEnc, 1u);
   enc_diff_update(&HdrEnc, 1u, 20u);
   enc_diff_update(&HdrEnc, 1u, 20u);
   enc_diff_update(&HdrEnc, 1u, 20u);
   Size = enc_finish(&HdrEnc, Buf);
   CHECK(Size > 4u, "stream %u bytes", Size);
   memset(&In, 0, sizeof(In));
   In.Data = Buf;
   In.Size = 3u;
   In.IntraOnly = 1u;
   memset(&E, 0, sizeof(E));
   CHECK(vcodec_vp9_hdr_parse(&In, &Base, &Out, &E) ==
            VCODEC_VP9_HDR_REJ_RANGE, "range: %u (%s)", E.Code,
         vcodec_vp9_hdr_reason_name(E.Code));
   CHECK(E.Field != NULL && strcmp(E.Field, "size") == 0 && E.Value == 3u,
         "range: field %s value %u", E.Field != NULL ? E.Field : "(null)",
         E.Value);

   /* 同一份完整流核对通过；Out 与 Err 都可省。 */
   memset(&In, 0, sizeof(In));
   In.Data = Buf;
   In.Size = Size;
   In.IntraOnly = 1u;
   CHECK(vcodec_vp9_hdr_parse(&In, &Base, &Out, NULL) == VCODEC_VP9_HDR_OK,
         "full stream with err omitted");
   CHECK(vcodec_vp9_hdr_parse(&In, &Base, NULL, NULL) == VCODEC_VP9_HDR_OK,
         "out omitted");

   /* 原因码短名。 */
   CHECK(strcmp(vcodec_vp9_hdr_reason_name(VCODEC_VP9_HDR_OK), "OK") == 0,
         "OK name");
   CHECK(strcmp(vcodec_vp9_hdr_reason_name(VCODEC_VP9_HDR_REJ_POINTER),
                "POINTER") == 0, "POINTER name");
   CHECK(strcmp(vcodec_vp9_hdr_reason_name(VCODEC_VP9_HDR_REJ_SIZE),
                "SIZE") == 0, "SIZE name");
   CHECK(strcmp(vcodec_vp9_hdr_reason_name(VCODEC_VP9_HDR_REJ_MARKER),
                "MARKER") == 0, "MARKER name");
   CHECK(strcmp(vcodec_vp9_hdr_reason_name(VCODEC_VP9_HDR_REJ_RANGE),
                "RANGE") == 0, "RANGE name");
   CHECK(strcmp(vcodec_vp9_hdr_reason_name(VCODEC_VP9_HDR_REJ_FILTER),
                "FILTER") == 0, "FILTER name");
   CHECK(vcodec_vp9_hdr_reason_name(VCODEC_VP9_HDR_REJ_TOTAL)[0] == '?',
         "unknown name");
}

/*
 * 压缩头后半（帧间各项）。
 *
 * 模式各组（帧间模式、插值滤波、帧内/帧间、单参考、复合参考、y 模式、
 * 分割）共用一个更新花样：项 n % 3 == 0 的更新，原始值取五值循环，锚值
 * 手算写死；未命中锚值的更新项按 1～255 范围核，未更新项核回基准。运动
 * 矢量不走映射，逐项手写更新并核对绝对值。
 */

static const uint8_t inter_raws_cycle[5] = { 0u, 20u, 16u, 3u, 64u };

static uint32_t
inter_pat_updated (uint32_t n)
{
   return (n % 3u) == 0u;
}

static uint32_t
inter_pat_raw (uint32_t n)
{
   return inter_raws_cycle[n % 5u];
}

/* 一组模式概率（Rows × Cols，行主序）按花样编码。 */
static void
enc_pattern_group (ENC *E, uint32_t Rows, uint32_t Cols)
{
   uint32_t n = 0u;
   uint32_t I, J;

   for (I = 0u; I < Rows; I++) {
      for (J = 0u; J < Cols; J++, n++) {
         if (inter_pat_updated(n))
            enc_diff_update(E, 1u, inter_pat_raw(n));
         else
            enc_diff_update(E, 0u, 0u);
      }
   }
}

/* 解码侧同式核对一组模式概率：更新项命中锚值的精确核映射结果，其余按
 * 范围核；未更新项核回基准。Base 按行主序展平。 */
static void
check_pattern_group (const VCODEC_VP9_HDR_PROB *Items, const uint8_t *Base,
                     uint32_t Rows, uint32_t Cols, const char *Name,
                     const struct diff_anchor *Anchors, uint32_t AnchorCount)
{
   uint32_t n = 0u;
   uint32_t I, J, a;

   for (I = 0u; I < Rows; I++) {
      for (J = 0u; J < Cols; J++, n++) {
         const VCODEC_VP9_HDR_PROB *Item = &Items[I * Cols + J];
         uint32_t Old = Base[I * Cols + J];
         uint32_t Found = 0u;

         if (inter_pat_updated(n)) {
            uint32_t Raw = inter_pat_raw(n);

            CHECK(Item->Update == 1u, "%s item %u: update %u", Name, n,
                  Item->Update);
            CHECK(Item->Raw == Raw, "%s item %u: raw %u, expected %u", Name,
                  n, Item->Raw, Raw);
            for (a = 0u; a < AnchorCount; a++) {
               if (Anchors[a].Old == Old && Anchors[a].Raw == Raw) {
                  Found = 1u;
                  CHECK(Item->Prob == Anchors[a].Mapped,
                        "%s item %u: prob %u, expected %u", Name, n,
                        Item->Prob, Anchors[a].Mapped);
               }
            }
            if (Found == 0u) {
               CHECK(Item->Prob >= 1u && Item->Prob <= 255u,
                     "%s item %u: prob %u", Name, n, Item->Prob);
            }
         } else {
            CHECK(Item->Update == 0u, "%s item %u: updated (%u)", Name, n,
                  Item->Update);
            CHECK(Item->Raw == 0u, "%s item %u: raw %u", Name, n, Item->Raw);
            CHECK(Item->Prob == Old,
                  "%s item %u: prob %u, expected base %u", Name, n,
                  Item->Prob, Old);
         }
      }
   }
}

/* 核一项运动矢量概率：Updated 为 1 时 Prob 是 (Bits << 1) | 1，否则回基
 * 准；Raw 恒 0（运动矢量不存映射前差分）。 */
static void
check_mv_item (const VCODEC_VP9_HDR_PROB *Item, uint32_t Old,
               uint32_t Updated, uint32_t Bits, const char *Name)
{
   CHECK(Item->Update == Updated, "%s: update %u", Name, Item->Update);
   CHECK(Item->Raw == 0u, "%s: raw %u", Name, Item->Raw);
   if (Updated != 0u)
      CHECK(Item->Prob == ((Bits << 1) | 1u), "%s: prob %u, expected %u",
            Name, Item->Prob, (Bits << 1) | 1u);
   else
      CHECK(Item->Prob == Old, "%s: prob %u, expected base %u", Name,
            Item->Prob, Old);
}

/* 核整份运动矢量概率全在基准（帧内帧或全不更新的码流）。 */
static void
check_mv_all_base (const VCODEC_VP9_HDR *Out, const VCODEC_VP9_HDR_BASE *B)
{
   uint32_t k, i, j;

   for (k = 0u; k < 3u; k++)
      check_mv_item(&Out->Mv.Joint[k], B->Mv.Joint[k], 0u, 0u, "mv joint");
   for (i = 0u; i < 2u; i++) {
      const VCODEC_VP9_MV_COMPONENT *O = &B->Mv.Comp[i];
      const VCODEC_VP9_HDR_MV_COMPONENT *C = &Out->Mv.Comp[i];

      check_mv_item(&C->Sign, O->Sign, 0u, 0u, "mv sign");
      for (j = 0u; j < 10u; j++)
         check_mv_item(&C->Classes[j], O->Classes[j], 0u, 0u, "mv class");
      check_mv_item(&C->Class0, O->Class0, 0u, 0u, "mv class0");
      for (j = 0u; j < 10u; j++)
         check_mv_item(&C->Bits[j], O->Bits[j], 0u, 0u, "mv bits");
      for (j = 0u; j < 2u; j++) {
         for (k = 0u; k < 3u; k++)
            check_mv_item(&C->Class0Fp[j][k], O->Class0Fp[j][k], 0u, 0u,
                          "mv class0 fp");
      }
      for (k = 0u; k < 3u; k++)
         check_mv_item(&C->Fp[k], O->Fp[k], 0u, 0u, "mv fp");
      check_mv_item(&C->Class0Hp, O->Class0Hp, 0u, 0u, "mv class0 hp");
      check_mv_item(&C->Hp, O->Hp, 0u, 0u, "mv hp");
   }
}

/* 运动矢量全部不更新的编码：项数与解析的读法一致（联合 3、两分量各
 * 22、两分量小数位各 9，Hp 为 1 时再加高精度 4）。 */
static void
enc_mv_all_zero (uint32_t Hp)
{
   uint32_t i, j, k;

   for (i = 0u; i < 3u; i++)
      enc_mv_update(&HdrEnc, 0u, 0u);
   for (i = 0u; i < 2u; i++) {
      enc_mv_update(&HdrEnc, 0u, 0u);
      for (j = 0u; j < 10u; j++)
         enc_mv_update(&HdrEnc, 0u, 0u);
      enc_mv_update(&HdrEnc, 0u, 0u);
      for (j = 0u; j < 10u; j++)
         enc_mv_update(&HdrEnc, 0u, 0u);
   }
   for (i = 0u; i < 2u; i++) {
      for (j = 0u; j < 2u; j++) {
         for (k = 0u; k < 3u; k++)
            enc_mv_update(&HdrEnc, 0u, 0u);
      }
      for (k = 0u; k < 3u; k++)
         enc_mv_update(&HdrEnc, 0u, 0u);
   }
   if (Hp != 0u) {
      for (i = 0u; i < 2u; i++) {
         enc_mv_update(&HdrEnc, 0u, 0u);
         enc_mv_update(&HdrEnc, 0u, 0u);
      }
   }
}

/* 运动矢量的编码：挑开的更新项为联合第 0 项、垂直分量符号、垂直分量高
 * 位逐位第 0 位、水平分量类别树第 5 项与类别 0、垂直分量类别 0 小数位
 * [0][0]、水平分量小数位第 0 位；Hp 为 1 时再有垂直分量类别 0 高精度位
 * 与水平分量高精度位，其余全部不更新。 */
static void
enc_mv_items (uint32_t Hp)
{
   uint32_t i, j, k;

   enc_mv_update(&HdrEnc, 1u, 100u);        /* joint[0] */
   enc_mv_update(&HdrEnc, 0u, 0u);          /* joint[1] */
   enc_mv_update(&HdrEnc, 0u, 0u);          /* joint[2] */
   for (i = 0u; i < 2u; i++) {
      enc_mv_update(&HdrEnc, i == 0u ? 1u : 0u, i == 0u ? 64u : 0u);
      for (j = 0u; j < 10u; j++) {
         enc_mv_update(&HdrEnc, (i == 1u && j == 5u) ? 1u : 0u,
                       (i == 1u && j == 5u) ? 20u : 0u);
      }
      enc_mv_update(&HdrEnc, i == 1u ? 1u : 0u, i == 1u ? 10u : 0u);
      for (j = 0u; j < 10u; j++) {
         enc_mv_update(&HdrEnc, (i == 0u && j == 0u) ? 1u : 0u,
                       (i == 0u && j == 0u) ? 127u : 0u);
      }
   }
   for (i = 0u; i < 2u; i++) {
      for (j = 0u; j < 2u; j++) {
         for (k = 0u; k < 3u; k++) {
            enc_mv_update(&HdrEnc,
                          (i == 0u && j == 0u && k == 0u) ? 1u : 0u,
                          (i == 0u && j == 0u && k == 0u) ? 1u : 0u);
         }
      }
      for (k = 0u; k < 3u; k++) {
         enc_mv_update(&HdrEnc, (i == 1u && k == 0u) ? 1u : 0u,
                       (i == 1u && k == 0u) ? 0u : 0u);
      }
   }
   if (Hp != 0u) {
      for (i = 0u; i < 2u; i++) {
         enc_mv_update(&HdrEnc, i == 0u ? 1u : 0u, i == 0u ? 32u : 0u);
         enc_mv_update(&HdrEnc, i == 1u ? 1u : 0u, i == 1u ? 8u : 0u);
      }
   }
}

/* 与 enc_mv_items 成对的核对。 */
static void
check_mv_items (const VCODEC_VP9_HDR *Out, const VCODEC_VP9_HDR_BASE *B,
                uint32_t Hp)
{
   uint32_t i, j, k;

   check_mv_item(&Out->Mv.Joint[0], B->Mv.Joint[0], 1u, 100u, "mv joint0");
   check_mv_item(&Out->Mv.Joint[1], B->Mv.Joint[1], 0u, 0u, "mv joint1");
   check_mv_item(&Out->Mv.Joint[2], B->Mv.Joint[2], 0u, 0u, "mv joint2");
   for (i = 0u; i < 2u; i++) {
      check_mv_item(&Out->Mv.Comp[i].Sign, B->Mv.Comp[i].Sign,
                    i == 0u ? 1u : 0u, 64u, "mv sign");
      for (j = 0u; j < 10u; j++) {
         check_mv_item(&Out->Mv.Comp[i].Classes[j], B->Mv.Comp[i].Classes[j],
                       (i == 1u && j == 5u) ? 1u : 0u, 20u, "mv class");
      }
      check_mv_item(&Out->Mv.Comp[i].Class0, B->Mv.Comp[i].Class0,
                    i == 1u ? 1u : 0u, 10u, "mv class0");
      for (j = 0u; j < 10u; j++) {
         check_mv_item(&Out->Mv.Comp[i].Bits[j], B->Mv.Comp[i].Bits[j],
                       (i == 0u && j == 0u) ? 1u : 0u, 127u, "mv bits");
      }
      for (j = 0u; j < 2u; j++) {
         for (k = 0u; k < 3u; k++) {
            check_mv_item(&Out->Mv.Comp[i].Class0Fp[j][k],
                          B->Mv.Comp[i].Class0Fp[j][k],
                          (i == 0u && j == 0u && k == 0u) ? 1u : 0u, 1u,
                          "mv class0 fp");
         }
      }
      for (k = 0u; k < 3u; k++) {
         check_mv_item(&Out->Mv.Comp[i].Fp[k], B->Mv.Comp[i].Fp[k],
                       (i == 1u && k == 0u) ? 1u : 0u, 0u, "mv fp");
      }
   }
   if (Hp != 0u) {
      check_mv_item(&Out->Mv.Comp[0].Class0Hp, B->Mv.Comp[0].Class0Hp, 1u,
                    32u, "mv class0 hp");
      check_mv_item(&Out->Mv.Comp[1].Class0Hp, B->Mv.Comp[1].Class0Hp, 0u, 0u,
                    "mv class0 hp comp1");
      check_mv_item(&Out->Mv.Comp[0].Hp, B->Mv.Comp[0].Hp, 0u, 0u, "mv hp0");
      check_mv_item(&Out->Mv.Comp[1].Hp, B->Mv.Comp[1].Hp, 1u, 8u, "mv hp1");
   } else {
      check_mv_item(&Out->Mv.Comp[0].Class0Hp, B->Mv.Comp[0].Class0Hp, 0u, 0u,
                    "mv class0 hp off");
      check_mv_item(&Out->Mv.Comp[1].Class0Hp, B->Mv.Comp[1].Class0Hp, 0u, 0u,
                    "mv class0 hp off");
      check_mv_item(&Out->Mv.Comp[0].Hp, B->Mv.Comp[0].Hp, 0u, 0u, "mv hp off");
      check_mv_item(&Out->Mv.Comp[1].Hp, B->Mv.Comp[1].Hp, 0u, 0u, "mv hp off");
   }
}

/*
 * 各组的映射锚值（旧概率、原始差分、映射结果），按 inv_map_table 围绕基
 * 准概率手算写死；花样的更新项在锚值之外按 1～255 范围核。旧概率取自
 * vcodec_vp9_probs.c 的导入表。
 */
static const struct diff_anchor anchors_inter_mode[] = {
   {  2u,  0u,   8u },   /* [0][0] */
   {  7u,  3u,  47u },   /* [1][0] */
   {  7u, 20u,   6u },   /* [2][0] */
   {  7u, 64u,  50u },   /* [3][0] */
   {  8u, 16u, 216u },   /* [4][0] */
   { 17u,  0u,  13u },   /* [5][0] */
   { 25u,  3u,  48u },   /* [6][0] */
};

static const struct diff_anchor anchors_interp[] = {
   { 235u,  0u, 239u },  /* [0][0] */
   { 255u,  3u, 209u },  /* [1][1] */
   { 149u, 20u, 150u },  /* [3][0] */
};

static const struct diff_anchor anchors_intra_inter[] = {
   {   9u,  0u,   5u },  /* [0] */
   { 225u,  3u, 202u },  /* [3] */
};

static const struct diff_anchor anchors_comp_inter[] = {
   { 239u,  0u, 243u },  /* [0] */
   {  96u,  3u, 119u },  /* [3] */
};

static const struct diff_anchor anchors_single_ref[] = {
   {  33u,  0u,  29u },  /* [0][0] */
   {  74u,  3u,  97u },  /* [1][1] */
   { 172u, 20u, 173u },  /* [3][0] */
   { 247u, 64u, 206u },  /* [4][1] */
};

static const struct diff_anchor anchors_comp_ref[] = {
   {  50u,  0u,  46u },  /* [0] */
   { 221u,  3u, 198u },  /* [3] */
};

static const struct diff_anchor anchors_ymode[] = {
   {  65u,  0u,  61u },  /* [0][0] */
   { 144u,  3u, 121u },  /* [0][3] */
   { 165u, 16u,  40u },  /* [1][3] */
   {  96u,  3u, 119u },  /* [3][6] */
};

static const struct diff_anchor anchors_partition[] = {
   { 199u,  0u, 203u },  /* [0][0] */
   { 147u,  3u, 124u },  /* [1][0] */
   { 222u, 20u, 223u },  /* [12][0] */
   {  10u,  0u,   6u },  /* [15][0] */
};

/* 帧内帧的码流在 skip 概率之后带非零尾字节：帧间各项整段不读，解析仍通
 * 过，各组停在缺省基准；滤波给可切换、符号偏置给不同值也带不进结果。 */
static void
test_parse_intra_tail (void)
{
   static uint8_t Buf[2048];
   static VCODEC_VP9_HDR Out;
   static VCODEC_VP9_HDR_BASE Base;
   VCODEC_LAYOUT_ERROR E;
   VCODEC_VP9_HDR_INPUT In;
   uint32_t Size;

   vcodec_vp9_hdr_base_default(&Base);
   enc_init(&HdrEnc);
   enc_bit(&HdrEnc, 0u);
   enc_literal(&HdrEnc, 1u, 2u);            /* ALLOW_8X8 */
   enc_coef_size(&HdrEnc, 0u);
   enc_coef_size(&HdrEnc, 0u);
   enc_diff_update(&HdrEnc, 0u, 0u);
   enc_diff_update(&HdrEnc, 0u, 0u);
   enc_diff_update(&HdrEnc, 0u, 0u);
   Size = enc_finish(&HdrEnc, Buf);
   /* skip 之后补 4 个非零字节：帧内帧解析停在 skip，之后的字节不读也不
    * 当越界。 */
   Buf[Size] = 0xA5u;
   Buf[Size + 1u] = 0x5Au;
   Buf[Size + 2u] = 0xFFu;
   Buf[Size + 3u] = 0x01u;
   Size += 4u;

   memset(&In, 0, sizeof(In));
   In.Data = Buf;
   In.Size = Size;
   In.Lossless = 0u;
   In.IntraOnly = 1u;
   In.InterpFilter = VCODEC_VP9_INTERP_SWITCHABLE;
   In.AllowHighPrecisionMv = 1u;
   In.RefSignBias[0] = 0u;                  /* GOLDEN 与 LAST 不同 */
   In.RefSignBias[1] = 1u;
   In.RefSignBias[2] = 0u;
   memset(&E, 0, sizeof(E));
   CHECK(vcodec_vp9_hdr_parse(&In, &Base, &Out, &E) == VCODEC_VP9_HDR_OK,
         "intra tail: %u (%s) field %s value %u", E.Code,
         vcodec_vp9_hdr_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);

   CHECK(Out.TxMode == VCODEC_VP9_TX_ALLOW_8X8, "intra tail: tx mode %u",
         Out.TxMode);
   CHECK(Out.ReferenceMode == VCODEC_VP9_REF_SINGLE,
         "intra tail: ref mode %u", Out.ReferenceMode);
   CHECK(Out.InterpProbsRead == 0u, "intra tail: interp probs read %u",
         Out.InterpProbsRead);
   /* 帧间各项整份停在缺省基准：各组抽首项核对，运动矢量全份核对。 */
   CHECK(Out.InterMode[0][0].Update == 0u &&
            Out.InterMode[0][0].Prob == BASE_INTER_MODE_0_0,
         "intra tail: inter mode untouched");
   CHECK(Out.InterpFilter[0][0].Update == 0u &&
            Out.InterpFilter[0][0].Prob == BASE_INTERP_0_0,
         "intra tail: interp untouched");
   CHECK(Out.IntraInter[0].Update == 0u &&
            Out.IntraInter[0].Prob == BASE_INTRA_INTER_0,
         "intra tail: intra inter untouched");
   CHECK(Out.CompInter[0].Update == 0u &&
            Out.CompInter[0].Prob == BASE_COMP_INTER_0,
         "intra tail: comp inter untouched");
   CHECK(Out.SingleRef[0][0].Update == 0u &&
            Out.SingleRef[0][0].Prob == BASE_SINGLE_REF_0_0,
         "intra tail: single ref untouched");
   CHECK(Out.CompRef[0].Update == 0u && Out.CompRef[0].Prob == BASE_COMP_REF_0,
         "intra tail: comp ref untouched");
   CHECK(Out.YMode[0][0].Update == 0u &&
            Out.YMode[0][0].Prob == BASE_YMODE_0_0,
         "intra tail: y mode untouched");
   CHECK(Out.Partition[0][0].Update == 0u &&
            Out.Partition[0][0].Prob == BASE_PARTITION_0_0,
         "intra tail: partition untouched");
   check_mv_all_base(&Out, &Base);
}

/* 纯复合参考的帧间帧：三个符号偏置 GOLDEN 与 LAST 不同，允许复合；码流
 * 读 1、0 取纯复合（只读单参考与复合参考概率）；滤波可切换带插值概率；
 * 高精度运动矢量开。帧间每一类各至少一例。 */
static void
test_parse_inter_compound (void)
{
   static uint8_t Buf[4096];
   static VCODEC_VP9_HDR Out;
   static VCODEC_VP9_HDR_BASE Base;
   VCODEC_LAYOUT_ERROR E;
   VCODEC_VP9_HDR_INPUT In;
   uint32_t Size;

   vcodec_vp9_hdr_base_default(&Base);
   enc_init(&HdrEnc);
   enc_bit(&HdrEnc, 0u);                    /* 标记位 */
   enc_literal(&HdrEnc, 2u, 2u);            /* tx_mode = ALLOW_16X16 */
   enc_coef_size(&HdrEnc, 0u);              /* 系数三档全不更新 */
   enc_coef_size(&HdrEnc, 0u);
   enc_coef_size(&HdrEnc, 0u);
   enc_diff_update(&HdrEnc, 0u, 0u);        /* skip 三项不更新 */
   enc_diff_update(&HdrEnc, 0u, 0u);
   enc_diff_update(&HdrEnc, 0u, 0u);
   /* 帧间：帧间模式、插值滤波（可切换）、帧内/帧间。 */
   enc_pattern_group(&HdrEnc, 7u, 3u);
   enc_pattern_group(&HdrEnc, 4u, 2u);
   enc_pattern_group(&HdrEnc, 4u, 1u);
   /* 参考方式：允许，读 1、0 → 纯复合；不读复合运动概率与单参考概率。 */
   enc_bit(&HdrEnc, 1u);
   enc_bit(&HdrEnc, 0u);
   enc_pattern_group(&HdrEnc, 5u, 1u);      /* 复合参考 5 */
   enc_pattern_group(&HdrEnc, 4u, 9u);      /* y 模式 */
   enc_pattern_group(&HdrEnc, 16u, 3u);     /* 分割 */
   enc_mv_items(1u);                        /* 运动矢量含高精度位 */
   Size = enc_finish(&HdrEnc, Buf);

   memset(&In, 0, sizeof(In));
   In.Data = Buf;
   In.Size = Size;
   In.Lossless = 0u;
   In.IntraOnly = 0u;
   In.InterpFilter = VCODEC_VP9_INTERP_SWITCHABLE;
   In.AllowHighPrecisionMv = 1u;
   In.RefSignBias[0] = 0u;                  /* LAST */
   In.RefSignBias[1] = 1u;                  /* GOLDEN，与 LAST 不同 */
   In.RefSignBias[2] = 0u;                  /* ALTREF */
   memset(&E, 0, sizeof(E));
   CHECK(vcodec_vp9_hdr_parse(&In, &Base, &Out, &E) == VCODEC_VP9_HDR_OK,
         "inter compound: %u (%s) field %s value %u", E.Code,
         vcodec_vp9_hdr_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);

   /* 前半：tx_mode 固定 16×16，变换概率与系数、skip 都不更新。 */
   CHECK(Out.TxMode == VCODEC_VP9_TX_ALLOW_16X16, "tx mode %u", Out.TxMode);
   CHECK(Out.TxProbsRead == 0u, "tx probs read %u", Out.TxProbsRead);
   CHECK(Out.CoefUpdate[0] == 0u && Out.CoefUpdate[1] == 0u &&
            Out.CoefUpdate[2] == 0u && Out.CoefUpdate[3] == 0u,
         "coef flags %u %u %u %u", Out.CoefUpdate[0], Out.CoefUpdate[1],
         Out.CoefUpdate[2], Out.CoefUpdate[3]);
   CHECK(Out.Skip[0].Prob == BASE_SKIP_0, "skip base");

   /* 后半：参考方式与两组参考概率的取舍。 */
   CHECK(Out.ReferenceMode == VCODEC_VP9_REF_COMPOUND, "ref mode %u",
         Out.ReferenceMode);
   CHECK(Out.InterpProbsRead == 1u, "interp probs read %u",
         Out.InterpProbsRead);
   CHECK(Out.CompInter[0].Update == 0u &&
            Out.CompInter[0].Prob == BASE_COMP_INTER_0,
         "comp inter not read");

   check_pattern_group(&Out.InterMode[0][0], &Base.InterMode[0][0], 7u, 3u,
                       "inter mode", anchors_inter_mode,
                       sizeof(anchors_inter_mode) / sizeof(anchors_inter_mode[0]));
   check_pattern_group(&Out.InterpFilter[0][0], &Base.InterpFilter[0][0],
                       4u, 2u, "interp", anchors_interp,
                       sizeof(anchors_interp) / sizeof(anchors_interp[0]));
   check_pattern_group(&Out.IntraInter[0], Base.IntraInter, 4u, 1u,
                       "intra inter", anchors_intra_inter,
                       sizeof(anchors_intra_inter) /
                       sizeof(anchors_intra_inter[0]));
   /* 纯复合不读单参考概率：整组停在基准。 */
   CHECK(Out.SingleRef[0][0].Update == 0u &&
            Out.SingleRef[0][0].Prob == BASE_SINGLE_REF_0_0,
         "single ref not read");
   CHECK(Out.SingleRef[4][1].Update == 0u && Out.SingleRef[4][1].Prob == 247u,
         "single ref 4-1 not read");
   check_pattern_group(&Out.CompRef[0], Base.CompRef, 5u, 1u, "comp ref",
                       anchors_comp_ref,
                       sizeof(anchors_comp_ref) / sizeof(anchors_comp_ref[0]));
   check_pattern_group(&Out.YMode[0][0], &Base.YMode[0][0], 4u, 9u, "y mode",
                       anchors_ymode, sizeof(anchors_ymode) /
                       sizeof(anchors_ymode[0]));
   check_pattern_group(&Out.Partition[0][0], &Base.Partition[0][0], 16u, 3u,
                       "partition", anchors_partition,
                       sizeof(anchors_partition) /
                       sizeof(anchors_partition[0]));
   check_mv_items(&Out, &Base, 1u);
}

/* 选择方式的帧间帧：复合允许（读 1、1）、滤波固定 8tap（没有插值概率）、
 * 高精度关；复合运动、单参考、复合参考三组概率都在流里。 */
static void
test_parse_inter_select (void)
{
   static uint8_t Buf[4096];
   static VCODEC_VP9_HDR Out;
   static VCODEC_VP9_HDR_BASE Base;
   VCODEC_VP9_HDR_INPUT In;
   uint32_t Size;

   vcodec_vp9_hdr_base_default(&Base);
   enc_init(&HdrEnc);
   enc_bit(&HdrEnc, 0u);
   enc_literal(&HdrEnc, 2u, 2u);
   enc_coef_size(&HdrEnc, 0u);
   enc_coef_size(&HdrEnc, 0u);
   enc_coef_size(&HdrEnc, 0u);
   enc_diff_update(&HdrEnc, 0u, 0u);
   enc_diff_update(&HdrEnc, 0u, 0u);
   enc_diff_update(&HdrEnc, 0u, 0u);
   enc_pattern_group(&HdrEnc, 7u, 3u);      /* 帧间模式 */
   /* 滤波固定 8tap：此处没有插值概率的项。 */
   enc_pattern_group(&HdrEnc, 4u, 1u);      /* 帧内/帧间 */
   enc_bit(&HdrEnc, 1u);                    /* 参考方式：非单参考 */
   enc_bit(&HdrEnc, 1u);                    /* 选择 */
   enc_pattern_group(&HdrEnc, 5u, 1u);      /* 复合运动 5 */
   enc_pattern_group(&HdrEnc, 5u, 2u);      /* 单参考 5×2 */
   enc_pattern_group(&HdrEnc, 5u, 1u);      /* 复合参考 5 */
   enc_pattern_group(&HdrEnc, 4u, 9u);      /* y 模式 */
   enc_pattern_group(&HdrEnc, 16u, 3u);     /* 分割 */
   enc_mv_items(0u);                        /* 运动矢量无高精度位 */
   Size = enc_finish(&HdrEnc, Buf);

   memset(&In, 0, sizeof(In));
   In.Data = Buf;
   In.Size = Size;
   In.Lossless = 0u;
   In.IntraOnly = 0u;
   In.InterpFilter = 0u;                    /* 8tap */
   In.AllowHighPrecisionMv = 0u;
   In.RefSignBias[0] = 1u;                  /* LAST、ALTREF 为 1 */
   In.RefSignBias[1] = 0u;                  /* GOLDEN 为 0，允许复合 */
   In.RefSignBias[2] = 1u;
   CHECK(vcodec_vp9_hdr_parse(&In, &Base, &Out, NULL) == VCODEC_VP9_HDR_OK,
         "inter select parse");

   CHECK(Out.ReferenceMode == VCODEC_VP9_REF_SELECT, "ref mode %u",
         Out.ReferenceMode);
   CHECK(Out.InterpProbsRead == 0u, "interp probs read %u",
         Out.InterpProbsRead);
   /* 插值概率不读：整组停在基准。 */
   CHECK(Out.InterpFilter[0][0].Prob == BASE_INTERP_0_0 &&
            Out.InterpFilter[3][1].Prob == 144u &&
            Out.InterpFilter[3][1].Update == 0u, "interp untouched");

   check_pattern_group(&Out.InterMode[0][0], &Base.InterMode[0][0], 7u, 3u,
                       "inter mode sel", anchors_inter_mode,
                       sizeof(anchors_inter_mode) /
                       sizeof(anchors_inter_mode[0]));
   check_pattern_group(&Out.IntraInter[0], Base.IntraInter, 4u, 1u,
                       "intra inter sel", anchors_intra_inter,
                       sizeof(anchors_intra_inter) /
                       sizeof(anchors_intra_inter[0]));
   check_pattern_group(&Out.CompInter[0], Base.CompInter, 5u, 1u,
                       "comp inter", anchors_comp_inter,
                       sizeof(anchors_comp_inter) /
                       sizeof(anchors_comp_inter[0]));
   check_pattern_group(&Out.SingleRef[0][0], &Base.SingleRef[0][0], 5u, 2u,
                       "single ref sel", anchors_single_ref,
                       sizeof(anchors_single_ref) /
                       sizeof(anchors_single_ref[0]));
   check_pattern_group(&Out.CompRef[0], Base.CompRef, 5u, 1u, "comp ref sel",
                       anchors_comp_ref,
                       sizeof(anchors_comp_ref) / sizeof(anchors_comp_ref[0]));
   check_pattern_group(&Out.YMode[0][0], &Base.YMode[0][0], 4u, 9u,
                       "y mode sel", anchors_ymode,
                       sizeof(anchors_ymode) / sizeof(anchors_ymode[0]));
   check_pattern_group(&Out.Partition[0][0], &Base.Partition[0][0], 16u, 3u,
                       "partition sel", anchors_partition,
                       sizeof(anchors_partition) /
                       sizeof(anchors_partition[0]));
   check_mv_items(&Out, &Base, 0u);
}

/* 单参考的两条路：三个符号偏置全相同（不允许复合，参考方式一位不读）与
 * 允许但码流读 0；两种都固定单参考，只读单参考概率、不读复合参考。 */
static void
test_parse_inter_single (void)
{
   static const struct {
      uint32_t Bias[3];
      uint32_t ReadModeBit;   /* 参考方式的码流位数 */
      uint32_t ModeBit;
   } Cases[] = {
      { { 0u, 0u, 0u }, 0u, 0u },   /* 偏置全同：不允许，不读 */
      { { 1u, 0u, 0u }, 1u, 0u },   /* GOLDEN 与 LAST 不同：读 0 */
   };
   static uint8_t Buf[4096];
   static VCODEC_VP9_HDR Out;
   static VCODEC_VP9_HDR_BASE Base;
   VCODEC_VP9_HDR_INPUT In;
   unsigned c;

   vcodec_vp9_hdr_base_default(&Base);
   for (c = 0; c < sizeof(Cases) / sizeof(Cases[0]); c++) {
      uint32_t Size;

      enc_init(&HdrEnc);
      enc_bit(&HdrEnc, 0u);
      enc_literal(&HdrEnc, 0u, 2u);         /* tx_mode = ONLY_4X4，一档系数 */
      enc_coef_size(&HdrEnc, 0u);
      enc_diff_update(&HdrEnc, 0u, 0u);
      enc_diff_update(&HdrEnc, 0u, 0u);
      enc_diff_update(&HdrEnc, 0u, 0u);
      enc_pattern_group(&HdrEnc, 7u, 3u);   /* 帧间模式 */
      enc_pattern_group(&HdrEnc, 4u, 1u);   /* 帧内/帧间 */
      if (Cases[c].ReadModeBit != 0u)
         enc_bit(&HdrEnc, Cases[c].ModeBit);
      enc_pattern_group(&HdrEnc, 5u, 2u);   /* 单参考 5×2（两种路都读） */
      enc_pattern_group(&HdrEnc, 4u, 9u);   /* y 模式 */
      enc_pattern_group(&HdrEnc, 16u, 3u);  /* 分割 */
      enc_mv_all_zero(1u);                  /* 运动矢量全不更新（高精度开着） */
      Size = enc_finish(&HdrEnc, Buf);

      memset(&In, 0, sizeof(In));
      In.Data = Buf;
      In.Size = Size;
      In.Lossless = 0u;
      In.IntraOnly = 0u;
      In.InterpFilter = 1u;                 /* 固定 8tap sharp：无插值概率 */
      In.AllowHighPrecisionMv = 1u;
      In.RefSignBias[0] = Cases[c].Bias[0];
      In.RefSignBias[1] = Cases[c].Bias[1];
      In.RefSignBias[2] = Cases[c].Bias[2];
      CHECK(vcodec_vp9_hdr_parse(&In, &Base, &Out, NULL) ==
               VCODEC_VP9_HDR_OK, "inter single case %u parse", c);

      CHECK(Out.ReferenceMode == VCODEC_VP9_REF_SINGLE,
            "case %u: ref mode %u", c, Out.ReferenceMode);
      /* 复合运动与复合参考概率不在流里：整组停在基准。 */
      CHECK(Out.CompInter[0].Update == 0u &&
               Out.CompInter[0].Prob == BASE_COMP_INTER_0,
            "case %u: comp inter untouched", c);
      CHECK(Out.CompRef[0].Update == 0u && Out.CompRef[0].Prob == BASE_COMP_REF_0,
            "case %u: comp ref untouched", c);
      CHECK(Out.CompRef[4].Prob == 226u, "case %u: comp ref 4", c);
      /* 高精度开着但概率全不更新：整份停在基准。 */
      check_mv_all_base(&Out, &Base);

      check_pattern_group(&Out.InterMode[0][0], &Base.InterMode[0][0], 7u, 3u,
                          "inter mode single", anchors_inter_mode,
                          sizeof(anchors_inter_mode) /
                          sizeof(anchors_inter_mode[0]));
      check_pattern_group(&Out.SingleRef[0][0], &Base.SingleRef[0][0], 5u, 2u,
                          "single ref single", anchors_single_ref,
                          sizeof(anchors_single_ref) /
                          sizeof(anchors_single_ref[0]));
      check_pattern_group(&Out.YMode[0][0], &Base.YMode[0][0], 4u, 9u,
                          "y mode single", anchors_ymode,
                          sizeof(anchors_ymode) / sizeof(anchors_ymode[0]));
      check_pattern_group(&Out.Partition[0][0], &Base.Partition[0][0], 16u, 3u,
                          "partition single", anchors_partition,
                          sizeof(anchors_partition) /
                          sizeof(anchors_partition[0]));
   }
}

/* 固定插值滤波的其余两档（2、3）：与 0、1 一样没有插值概率的项，各项正
 * 常读完、插值概率整组停在基准。 */
static void
test_parse_interp_fixed (void)
{
   static const uint32_t Filters[2] = { 2u, 3u };
   static uint8_t Buf[4096];
   static VCODEC_VP9_HDR Out;
   static VCODEC_VP9_HDR_BASE Base;
   VCODEC_LAYOUT_ERROR E;
   VCODEC_VP9_HDR_INPUT In;
   unsigned c;

   vcodec_vp9_hdr_base_default(&Base);
   for (c = 0; c < sizeof(Filters) / sizeof(Filters[0]); c++) {
      uint32_t Size;

      enc_init(&HdrEnc);
      enc_bit(&HdrEnc, 0u);
      enc_literal(&HdrEnc, 0u, 2u);         /* tx_mode = ONLY_4X4，一档系数 */
      enc_coef_size(&HdrEnc, 0u);
      enc_diff_update(&HdrEnc, 0u, 0u);
      enc_diff_update(&HdrEnc, 0u, 0u);
      enc_diff_update(&HdrEnc, 0u, 0u);
      enc_pattern_group(&HdrEnc, 7u, 3u);   /* 帧间模式 */
      enc_pattern_group(&HdrEnc, 4u, 1u);   /* 帧内/帧间 */
      /* 三个符号偏置全相同：参考方式一位不读，只读单参考概率。 */
      enc_pattern_group(&HdrEnc, 5u, 2u);   /* 单参考 5×2 */
      enc_pattern_group(&HdrEnc, 4u, 9u);   /* y 模式 */
      enc_pattern_group(&HdrEnc, 16u, 3u);  /* 分割 */
      enc_mv_all_zero(1u);                  /* 运动矢量全不更新（高精度开） */
      Size = enc_finish(&HdrEnc, Buf);

      memset(&In, 0, sizeof(In));
      In.Data = Buf;
      In.Size = Size;
      In.Lossless = 0u;
      In.IntraOnly = 0u;
      In.InterpFilter = Filters[c];
      In.AllowHighPrecisionMv = 1u;
      In.RefSignBias[0] = 0u;
      In.RefSignBias[1] = 0u;
      In.RefSignBias[2] = 0u;
      memset(&E, 0, sizeof(E));
      CHECK(vcodec_vp9_hdr_parse(&In, &Base, &Out, &E) == VCODEC_VP9_HDR_OK,
            "interp fixed %u: %u (%s) field %s value %u", Filters[c], E.Code,
            vcodec_vp9_hdr_reason_name(E.Code),
            E.Field != NULL ? E.Field : "(null)", E.Value);

      /* 固定档没有插值概率：整组停在基准，参考方式固定单参考。 */
      CHECK(Out.InterpProbsRead == 0u, "interp fixed %u: probs read %u",
            Filters[c], Out.InterpProbsRead);
      CHECK(Out.ReferenceMode == VCODEC_VP9_REF_SINGLE,
            "interp fixed %u: ref mode %u", Filters[c], Out.ReferenceMode);
      CHECK(Out.InterpFilter[0][0].Update == 0u &&
               Out.InterpFilter[0][0].Prob == BASE_INTERP_0_0 &&
               Out.InterpFilter[3][1].Update == 0u &&
               Out.InterpFilter[3][1].Prob == 144u,
            "interp fixed %u: probs untouched", Filters[c]);

      check_pattern_group(&Out.InterMode[0][0], &Base.InterMode[0][0], 7u, 3u,
                          "inter mode fixed", anchors_inter_mode,
                          sizeof(anchors_inter_mode) /
                          sizeof(anchors_inter_mode[0]));
      check_pattern_group(&Out.SingleRef[0][0], &Base.SingleRef[0][0], 5u, 2u,
                          "single ref fixed", anchors_single_ref,
                          sizeof(anchors_single_ref) /
                          sizeof(anchors_single_ref[0]));
      check_pattern_group(&Out.YMode[0][0], &Base.YMode[0][0], 4u, 9u,
                          "y mode fixed", anchors_ymode,
                          sizeof(anchors_ymode) / sizeof(anchors_ymode[0]));
      check_pattern_group(&Out.Partition[0][0], &Base.Partition[0][0], 16u, 3u,
                          "partition fixed", anchors_partition,
                          sizeof(anchors_partition) /
                          sizeof(anchors_partition[0]));
      check_mv_all_base(&Out, &Base);
   }
}

/* 端到端：前半（逐块选择的变换概率、系数四档两档更新、skip 更新）与后
 * 半（帧间每一类，选择方式带三组参考概率，高精度运动矢量）编成一条完整
 * 的帧间压缩头，自编自解。 */
static void
test_parse_inter_e2e (void)
{
   static uint8_t Buf[8192];
   static VCODEC_VP9_HDR Out;
   static VCODEC_VP9_HDR_BASE Base;
   VCODEC_LAYOUT_ERROR E;
   VCODEC_VP9_HDR_INPUT In;
   uint32_t Size;

   vcodec_vp9_hdr_base_default(&Base);
   enc_init(&HdrEnc);
   enc_bit(&HdrEnc, 0u);                    /* 标记位 */
   enc_literal(&HdrEnc, 3u, 2u);            /* ALLOW_32X32 */
   enc_bit(&HdrEnc, 1u);                    /* 逐块选择：带变换概率 */
   enc_diff_update(&HdrEnc, 1u, 20u);       /* tx8x8[0][0]，旧 100 */
   enc_diff_update(&HdrEnc, 0u, 0u);
   enc_diff_update(&HdrEnc, 0u, 0u);
   enc_diff_update(&HdrEnc, 0u, 0u);
   enc_diff_update(&HdrEnc, 0u, 0u);
   enc_diff_update(&HdrEnc, 0u, 0u);
   enc_diff_update(&HdrEnc, 0u, 0u);
   enc_diff_update(&HdrEnc, 0u, 0u);
   enc_diff_update(&HdrEnc, 0u, 0u);
   enc_diff_update(&HdrEnc, 0u, 0u);
   enc_diff_update(&HdrEnc, 0u, 0u);
   enc_diff_update(&HdrEnc, 0u, 0u);
   enc_coef_size(&HdrEnc, 1u);              /* 4×4 更新 */
   enc_coef_size(&HdrEnc, 0u);              /* 8×8 不更新 */
   enc_coef_size(&HdrEnc, 1u);              /* 16×16 更新 */
   enc_coef_size(&HdrEnc, 0u);              /* 32×32 不更新 */
   enc_diff_update(&HdrEnc, 1u, 20u);       /* skip[0]，旧 192 */
   enc_diff_update(&HdrEnc, 0u, 0u);
   enc_diff_update(&HdrEnc, 0u, 0u);
   /* 后半：帧间每一类，滤波可切换，选择方式，高精度开。 */
   enc_pattern_group(&HdrEnc, 7u, 3u);
   enc_pattern_group(&HdrEnc, 4u, 2u);
   enc_pattern_group(&HdrEnc, 4u, 1u);
   enc_bit(&HdrEnc, 1u);
   enc_bit(&HdrEnc, 1u);
   enc_pattern_group(&HdrEnc, 5u, 1u);
   enc_pattern_group(&HdrEnc, 5u, 2u);
   enc_pattern_group(&HdrEnc, 5u, 1u);
   enc_pattern_group(&HdrEnc, 4u, 9u);
   enc_pattern_group(&HdrEnc, 16u, 3u);
   enc_mv_items(1u);
   Size = enc_finish(&HdrEnc, Buf);

   memset(&In, 0, sizeof(In));
   In.Data = Buf;
   In.Size = Size;
   In.Lossless = 0u;
   In.IntraOnly = 0u;
   In.InterpFilter = VCODEC_VP9_INTERP_SWITCHABLE;
   In.AllowHighPrecisionMv = 1u;
   In.RefSignBias[0] = 1u;
   In.RefSignBias[1] = 1u;
   In.RefSignBias[2] = 0u;                  /* ALTREF 与 LAST 不同 */
   memset(&E, 0, sizeof(E));
   CHECK(vcodec_vp9_hdr_parse(&In, &Base, &Out, &E) == VCODEC_VP9_HDR_OK,
         "inter e2e: %u (%s) field %s value %u", E.Code,
         vcodec_vp9_hdr_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);

   /* 前半的锚位（与 test_parse_tx_select 同源）。 */
   CHECK(Out.TxMode == VCODEC_VP9_TX_MODE_SELECT, "tx mode %u", Out.TxMode);
   CHECK(Out.TxProbsRead == 1u, "tx probs read %u", Out.TxProbsRead);
   CHECK(Out.Tx8x8[0][0].Update == 1u && Out.Tx8x8[0][0].Raw == 20u &&
            Out.Tx8x8[0][0].Prob == 99u, "tx8x8[0][0]: %u/%u/%u",
         Out.Tx8x8[0][0].Update, Out.Tx8x8[0][0].Raw, Out.Tx8x8[0][0].Prob);
   CHECK(Out.CoefUpdate[0] == 1u && Out.CoefUpdate[1] == 0u &&
            Out.CoefUpdate[2] == 1u && Out.CoefUpdate[3] == 0u,
         "coef flags %u %u %u %u", Out.CoefUpdate[0], Out.CoefUpdate[1],
         Out.CoefUpdate[2], Out.CoefUpdate[3]);
   CHECK(Out.Coef[0][0][0][0][0][0].Raw == 3u &&
            Out.Coef[0][0][0][0][0][0].Prob == 172u,
         "coef 4x4 item0: %u/%u", Out.Coef[0][0][0][0][0][0].Raw,
         Out.Coef[0][0][0][0][0][0].Prob);
   CHECK(Out.Skip[0].Raw == 20u && Out.Skip[0].Prob == 193u, "skip0: %u/%u",
         Out.Skip[0].Raw, Out.Skip[0].Prob);

   /* 后半：参考方式与全部各组。 */
   CHECK(Out.ReferenceMode == VCODEC_VP9_REF_SELECT, "ref mode %u",
         Out.ReferenceMode);
   CHECK(Out.InterpProbsRead == 1u, "interp probs read %u",
         Out.InterpProbsRead);
   check_pattern_group(&Out.InterMode[0][0], &Base.InterMode[0][0], 7u, 3u,
                       "inter mode e2e", anchors_inter_mode,
                       sizeof(anchors_inter_mode) /
                       sizeof(anchors_inter_mode[0]));
   check_pattern_group(&Out.InterpFilter[0][0], &Base.InterpFilter[0][0],
                       4u, 2u, "interp e2e", anchors_interp,
                       sizeof(anchors_interp) / sizeof(anchors_interp[0]));
   check_pattern_group(&Out.IntraInter[0], Base.IntraInter, 4u, 1u,
                       "intra inter e2e", anchors_intra_inter,
                       sizeof(anchors_intra_inter) /
                       sizeof(anchors_intra_inter[0]));
   check_pattern_group(&Out.CompInter[0], Base.CompInter, 5u, 1u,
                       "comp inter e2e", anchors_comp_inter,
                       sizeof(anchors_comp_inter) /
                       sizeof(anchors_comp_inter[0]));
   check_pattern_group(&Out.SingleRef[0][0], &Base.SingleRef[0][0], 5u, 2u,
                       "single ref e2e", anchors_single_ref,
                       sizeof(anchors_single_ref) /
                       sizeof(anchors_single_ref[0]));
   check_pattern_group(&Out.CompRef[0], Base.CompRef, 5u, 1u,
                       "comp ref e2e", anchors_comp_ref,
                       sizeof(anchors_comp_ref) / sizeof(anchors_comp_ref[0]));
   check_pattern_group(&Out.YMode[0][0], &Base.YMode[0][0], 4u, 9u,
                       "y mode e2e", anchors_ymode,
                       sizeof(anchors_ymode) / sizeof(anchors_ymode[0]));
   check_pattern_group(&Out.Partition[0][0], &Base.Partition[0][0], 16u, 3u,
                       "partition e2e", anchors_partition,
                       sizeof(anchors_partition) /
                       sizeof(anchors_partition[0]));
   check_mv_items(&Out, &Base, 1u);
}

int
main (void)
{
   test_reader_anchors();
   test_signed();
   test_diff_update_anchors();
   test_mv_update();
   test_roundtrip_random();
   check_base_default();
   test_parse_tx_select();
   test_parse_tx16();
   test_parse_lossless();
   test_parse_base_null();
   test_parse_rejects();
   test_parse_inter_compound();
   test_parse_inter_select();
   test_parse_inter_single();
   test_parse_interp_fixed();
   test_parse_intra_tail();
   test_parse_inter_e2e();

   if (failures) {
      printf("vcodec_vp9_hdr: %d failure(s)\n", failures);
      return 1;
   }
   printf("vcodec_vp9_hdr: all passed\n");
   return 0;
}
