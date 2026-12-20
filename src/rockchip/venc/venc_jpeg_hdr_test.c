/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * JPEG 编码数值表、质量换算与 JFIF 头的单测：核对表的结构（BITS 之和、排列、
 * DC 的值域、基准表的首末项）与四个 DHT 段的字节，质量换量化表的取值与量化表
 * 寄存器字，五种头的长度、CRC32 与关键偏移。DHT 段按 T.81 B.2.4.1 的语法拼出
 * （FF C4、长度、Tc/Th、BITS、HUFFVAL），CRC32 是独立于导入脚本的核对：四个
 * 段的期望值取自参考实现对 MPP、T.81 与 libjpeg 三方相同表的统计；量化表与头
 * 的期望值取自参考实现按 IJG 公式与主线 hantro_jpeg.c 头模板的计算。全部在进
 * 程内运行，不访问硬件。
 * 文档：VID-ENC-JPEG
 */

#include <stdio.h>
#include <string.h>

#include "venc_jpeg.h"

static int failures;

#define CHECK(cond) do {                                              \
   if (!(cond)) {                                                     \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
      failures++;                                                     \
   }                                                                  \
} while (0)

/* ===================== CRC32 ===================== */

/* 反射式 CRC32：多项式 0xEDB88320，初值 0xFFFFFFFF，末了取反，与 zlib 的
 * crc32 相同。 */
static uint32_t
crc32_of (const uint8_t *Data, size_t N)
{
   uint32_t Crc = 0xFFFFFFFFu;
   size_t i;

   for (i = 0; i < N; i++) {
      int j;

      Crc ^= Data[i];
      for (j = 0; j < 8; j++)
         Crc = (Crc >> 1) ^ (0xEDB88320u & (0u - (Crc & 1u)));
   }
   return Crc ^ 0xFFFFFFFFu;
}

/* ===================== DHT 段 ===================== */

/* 按 FF C4、两字节长度、一字节 Tc/Th、16 字节 BITS、HUFFVAL 拼一个 DHT 段。
 * 长度域的值 = 2 + 1 + 16 + 值的个数（含长度域自身、不含 FF C4 标记）；段总
 * 长 = 值加 2，返回值是段总长。 */
static uint32_t
dht_segment (uint8_t *Out, uint8_t TcTh, const uint8_t *Bits,
             const uint8_t *Vals, uint32_t NVals)
{
   uint32_t len = 2u + 1u + 16u + NVals;
   uint32_t i;

   Out[0] = 0xFFu;
   Out[1] = 0xC4u;
   Out[2] = (uint8_t)(len >> 8);
   Out[3] = (uint8_t)(len & 0xFFu);
   Out[4] = TcTh;
   for (i = 0; i < 16u; i++)
      Out[5u + i] = Bits[i];
   for (i = 0; i < NVals; i++)
      Out[21u + i] = Vals[i];
   return len + 2u;
}

/* ===================== 表的结构 ===================== */

static uint32_t
sum_bits (const uint8_t *Bits)
{
   uint32_t Sum = 0u;
   uint32_t i;

   for (i = 0; i < 16u; i++)
      Sum += Bits[i];
   return Sum;
}

static void
test_table_structure (void)
{
   static const uint8_t zigzag_first[16] = {
      0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5,
   };
   static const uint8_t reorder_first[16] = {
      0, 8, 16, 24, 1, 9, 17, 25, 32, 40, 48, 56, 33, 41, 49, 57,
   };
   int seen[64];
   uint32_t i;

   /* 四张 BITS 之和。 */
   CHECK(12u == sum_bits(venc_jpeg_dc_l_bits));
   CHECK(162u == sum_bits(venc_jpeg_ac_l_bits));
   CHECK(12u == sum_bits(venc_jpeg_dc_c_bits));
   CHECK(162u == sum_bits(venc_jpeg_ac_c_bits));

   /* 两张 DC 的 HUFFVAL 都是 0～11。 */
   for (i = 0; i < 12u; i++) {
      CHECK(venc_jpeg_dc_l_vals[i] == i);
      CHECK(venc_jpeg_dc_c_vals[i] == i);
   }

   /* Z 字形表：前 16 项、整张是 0～63 的排列。 */
   for (i = 0; i < 16u; i++)
      CHECK(venc_jpeg_zigzag[i] == zigzag_first[i]);
   memset(seen, 0, sizeof(seen));
   for (i = 0; i < 64u; i++) {
      CHECK(venc_jpeg_zigzag[i] < 64u);
      CHECK(!seen[venc_jpeg_zigzag[i]]);
      seen[venc_jpeg_zigzag[i]] = 1;
   }
   for (i = 0; i < 64u; i++)
      CHECK(seen[i]);

   /* 硬件重排表：前 16 项、整张是 0～63 的排列。 */
   for (i = 0; i < 16u; i++)
      CHECK(venc_jpeg_hw_reorder[i] == reorder_first[i]);
   memset(seen, 0, sizeof(seen));
   for (i = 0; i < 64u; i++) {
      CHECK(venc_jpeg_hw_reorder[i] < 64u);
      CHECK(!seen[venc_jpeg_hw_reorder[i]]);
      seen[venc_jpeg_hw_reorder[i]] = 1;
   }
   for (i = 0; i < 64u; i++)
      CHECK(seen[i]);

   /* 两张基准量化表的首末项。 */
   CHECK(venc_jpeg_k1[0] == 16u);
   CHECK(venc_jpeg_k1[63] == 99u);
   CHECK(venc_jpeg_k2[0] == 17u);
   CHECK(venc_jpeg_k2[63] == 99u);
}

/* ===================== 四个 DHT 段 ===================== */

typedef struct DHT_CASE {
   uint8_t         TcTh;
   const uint8_t  *Bits;
   const uint8_t  *Vals;
   uint32_t        NVals;
   uint32_t        Len;
   uint32_t        Crc;
} DHT_CASE;

static void
test_dht_segments (void)
{
   static const DHT_CASE cases[] = {
      { 0x00u, venc_jpeg_dc_l_bits, venc_jpeg_dc_l_vals, 12u,
        33u, 0x853FF19Fu },
      { 0x10u, venc_jpeg_ac_l_bits, venc_jpeg_ac_l_vals, 162u,
        183u, 0x39DA9BECu },
      { 0x01u, venc_jpeg_dc_c_bits, venc_jpeg_dc_c_vals, 12u,
        33u, 0x2904BE5Eu },
      { 0x11u, venc_jpeg_ac_c_bits, venc_jpeg_ac_c_vals, 162u,
        183u, 0x94A7EE07u },
   };
   uint8_t buf[2 + 1 + 16 + 162];
   size_t i;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const DHT_CASE *c = &cases[i];
      uint32_t len;

      memset(buf, 0, sizeof(buf));
      len = dht_segment(buf, c->TcTh, c->Bits, c->Vals, c->NVals);
      CHECK(len == c->Len);
      CHECK(buf[0] == 0xFFu && buf[1] == 0xC4u);
      CHECK(buf[2] == (uint8_t)((c->Len - 2u) >> 8));
      CHECK(buf[3] == (uint8_t)((c->Len - 2u) & 0xFFu));
      CHECK(buf[4] == c->TcTh);
      CHECK(crc32_of(buf, len) == c->Crc);
   }
}

/* ===================== 质量换量化表 ===================== */

/* 核一张表的 64 项全为同一个值。 */
static void
expect_table_const (const uint8_t *Tab, uint8_t V)
{
   uint32_t i;

   for (i = 0; i < 64u; i++)
      CHECK(Tab[i] == V);
}

static void
test_qtable (void)
{
   /* 前八项的期望取自参考实现对 IJG 公式的计算（脚本第 2 节）。 */
   static const uint8_t q25_y[8] = { 32, 22, 20, 32, 48, 80, 102, 122 };
   static const uint8_t q25_c[8] = { 34, 36, 48, 94, 198, 198, 198, 198 };
   static const uint8_t q75_y[8] = { 8, 6, 5, 8, 12, 20, 26, 31 };
   static const uint8_t q75_c[8] = { 9, 9, 12, 24, 50, 50, 50, 50 };
   static const uint8_t q90_y[8] = { 3, 2, 2, 3, 5, 8, 10, 12 };
   static const uint8_t q90_c[8] = { 3, 4, 5, 9, 20, 20, 20, 20 };

   /* 四个寄存器字（亮度 0x000、0x03C，色度 0x040、0x07C）随质量的取值。 */
   static const struct QREG_CASE {
      uint32_t    Quality;
      uint32_t    Ry0;
      uint32_t    Ry15;
      uint32_t    Rc0;
      uint32_t    Rc15;
   } qreg_cases[] = {
      { 1u,   0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu },
      { 25u,  0x20181C1Cu, 0x9AB8CAC6u, 0x2224305Eu, 0xC6C6C6C6u },
      { 50u,  0x100C0E0Eu, 0x4D5C6563u, 0x1112182Fu, 0x63636363u },
      { 75u,  0x08060707u, 0x272E3332u, 0x09090C18u, 0x32323232u },
      { 90u,  0x03020303u, 0x0F121414u, 0x03040509u, 0x14141414u },
      { 100u, 0x01010101u, 0x01010101u, 0x01010101u, 0x01010101u },
   };
   uint8_t Y[64], C[64], RefY[64], RefC[64];
   uint32_t Ry[16], Rc[16];
   size_t i;

   /* Q1 全 255（存进 RefY、RefC 备越界用例比对）、Q100 全 1。 */
   venc_jpeg_qtable(venc_jpeg_k1, 1u, RefY);
   venc_jpeg_qtable(venc_jpeg_k2, 1u, RefC);
   expect_table_const(RefY, 255u);
   expect_table_const(RefC, 255u);
   venc_jpeg_qtable(venc_jpeg_k1, 100u, Y);
   venc_jpeg_qtable(venc_jpeg_k2, 100u, C);
   expect_table_const(Y, 1u);
   expect_table_const(C, 1u);

   /* 质量越界按边界值：0 按 1、101 按 100。 */
   venc_jpeg_qtable(venc_jpeg_k1, 0u, Y);
   venc_jpeg_qtable(venc_jpeg_k2, 0u, C);
   CHECK(memcmp(Y, RefY, 64) == 0);
   CHECK(memcmp(C, RefC, 64) == 0);
   venc_jpeg_qtable(venc_jpeg_k1, 101u, Y);
   venc_jpeg_qtable(venc_jpeg_k2, 101u, C);
   expect_table_const(Y, 1u);
   expect_table_const(C, 1u);

   /* Q50 即两张基准表本身。 */
   venc_jpeg_qtable(venc_jpeg_k1, 50u, Y);
   venc_jpeg_qtable(venc_jpeg_k2, 50u, C);
   CHECK(memcmp(Y, venc_jpeg_k1, 64) == 0);
   CHECK(memcmp(C, venc_jpeg_k2, 64) == 0);

   /* Q25、Q75、Q90 的前 8 项。 */
   venc_jpeg_qtable(venc_jpeg_k1, 25u, Y);
   venc_jpeg_qtable(venc_jpeg_k2, 25u, C);
   CHECK(memcmp(Y, q25_y, 8) == 0);
   CHECK(memcmp(C, q25_c, 8) == 0);
   venc_jpeg_qtable(venc_jpeg_k1, 75u, Y);
   venc_jpeg_qtable(venc_jpeg_k2, 75u, C);
   CHECK(memcmp(Y, q75_y, 8) == 0);
   CHECK(memcmp(C, q75_c, 8) == 0);
   venc_jpeg_qtable(venc_jpeg_k1, 90u, Y);
   venc_jpeg_qtable(venc_jpeg_k2, 90u, C);
   CHECK(memcmp(Y, q90_y, 8) == 0);
   CHECK(memcmp(C, q90_c, 8) == 0);

   /* 量化表的寄存器字：0x000、0x03C（亮度）与 0x040、0x07C（色度）。 */
   for (i = 0; i < sizeof(qreg_cases) / sizeof(qreg_cases[0]); i++) {
      venc_jpeg_qtable(venc_jpeg_k1, qreg_cases[i].Quality, Y);
      venc_jpeg_qtable(venc_jpeg_k2, qreg_cases[i].Quality, C);
      venc_jpeg_qtab_regs(Y, Ry);
      venc_jpeg_qtab_regs(C, Rc);
      CHECK(Ry[0] == qreg_cases[i].Ry0);
      CHECK(Ry[15] == qreg_cases[i].Ry15);
      CHECK(Rc[0] == qreg_cases[i].Rc0);
      CHECK(Rc[15] == qreg_cases[i].Rc15);
   }
}

/* ===================== JFIF 头 ===================== */

typedef struct HDR_CASE {
   const char   *Name;
   uint32_t      Width;
   uint32_t      Height;
   uint32_t      Rotation;
   uint32_t      Flags;
   uint32_t      Quality;
   uint32_t      Dri;
   uint32_t      Len;      /* 头长（含 COM 补齐） */
   uint32_t      Crc;      /* 整个头的 CRC32 */
   uint32_t      SofOff;   /* SOF0 段的偏移 */
   const uint8_t Sof[9];   /* FF C0 00 11 08 + 高 2 字节 + 宽 2 字节 */
   uint32_t      DriOff;   /* DRI 段的偏移；Dri 为 0 时不用 */
   const uint8_t DriBytes[6];   /* FF DD 00 04 + Ri 2 字节 */
   uint32_t      ComOff;   /* COM 段的偏移 */
   uint32_t      ComLen;   /* COM 段的总字节数 */
} HDR_CASE;

static const HDR_CASE hdr_cases[] = {
   { "1920x1080 Q90 APP0", 1920u, 1080u, 0u, 0u, 90u, 0u,
     624u, 0x449F6981u, 154u,
     { 0xFFu, 0xC0u, 0x00u, 0x11u, 0x08u, 0x04u, 0x38u, 0x07u, 0x80u },
     0u, { 0u, 0u, 0u, 0u, 0u, 0u }, 605u, 5u },
   { "1920x1080 Q90 APP0 DRI2040", 1920u, 1080u, 0u, 0u, 90u, 2040u,
     632u, 0x433A5F1Au, 154u,
     { 0xFFu, 0xC0u, 0x00u, 0x11u, 0x08u, 0x04u, 0x38u, 0x07u, 0x80u },
     173u, { 0xFFu, 0xDDu, 0x00u, 0x04u, 0x07u, 0xF8u }, 611u, 7u },
   { "96x32 Q50 NO_APP0", 96u, 32u, 0u, VENC_JPEG_F_NO_APP0, 50u, 0u,
     608u, 0xC574F2AFu, 136u,
     { 0xFFu, 0xC0u, 0x00u, 0x11u, 0x08u, 0x00u, 0x20u, 0x00u, 0x60u },
     0u, { 0u, 0u, 0u, 0u, 0u, 0u }, 587u, 7u },
   { "8176x8176 Q75 NO_APP0 DRI65408", 8176u, 8176u, 0u, VENC_JPEG_F_NO_APP0,
     75u, 65408u, 616u, 0x0EB5DE1Fu, 136u,
     { 0xFFu, 0xC0u, 0x00u, 0x11u, 0x08u, 0x1Fu, 0xF0u, 0x1Fu, 0xF0u },
     155u, { 0xFFu, 0xDDu, 0x00u, 0x04u, 0xFFu, 0x80u }, 593u, 9u },
   { "640x480 rot90 Q90 APP0", 640u, 480u, 90u, 0u, 90u, 0u,
     624u, 0x189561FEu, 154u,
     { 0xFFu, 0xC0u, 0x00u, 0x11u, 0x08u, 0x02u, 0x80u, 0x01u, 0xE0u },
     0u, { 0u, 0u, 0u, 0u, 0u, 0u }, 605u, 5u },
};

/* 按用例填配置与计划：量化表取 venc_jpeg_qtable 的输出，Dri 照用例，HdrSize
 * 取 venc_jpeg_header_size。其余字段头不读，填 0。 */
static void
fill_hdr_plan (const HDR_CASE *c, VENC_JPEG_CFG *Cfg, VENC_JPEG_PLAN *Plan)
{
   memset(Cfg, 0, sizeof(*Cfg));
   memset(Plan, 0, sizeof(*Plan));
   Cfg->Width = c->Width;
   Cfg->Height = c->Height;
   Cfg->Input = VENC_JPEG_IN_NV12;
   Cfg->Rotation = c->Rotation;
   Cfg->Quality = c->Quality;
   Cfg->MaxParts = 1u;
   Cfg->Flags = c->Flags;
   venc_jpeg_qtable(venc_jpeg_k1, c->Quality, Plan->QtabY);
   venc_jpeg_qtable(venc_jpeg_k2, c->Quality, Plan->QtabC);
   Plan->Dri = c->Dri;
   Plan->HdrSize = venc_jpeg_header_size(c->Flags, c->Dri);
}

/* 核头里偏移 Off 起的一段 DHT 与用例拼出的段逐字节相同。 */
static void
check_dht_at (const uint8_t *Hdr, uint32_t Off, uint8_t TcTh,
              const uint8_t *Bits, const uint8_t *Vals, uint32_t NVals)
{
   uint8_t seg[2 + 1 + 16 + 162];
   uint32_t len;

   len = dht_segment(seg, TcTh, Bits, Vals, NVals);
   CHECK(memcmp(Hdr + Off, seg, len) == 0);
}

static void
test_header (void)
{
   /* SOS 段：三个分量（Y 用 DC/AC 表 0，Cb、Cr 用表 1）、Ss 0、Se 63、Ah/Al 0。 */
   static const uint8_t sos[14] = {
      0xFFu, 0xDAu, 0x00u, 0x0Cu, 0x03u, 0x01u, 0x00u, 0x02u, 0x11u,
      0x03u, 0x11u, 0x00u, 0x3Fu, 0x00u,
   };
   uint8_t buf[1024];
   VENC_JPEG_CFG cfg;
   VENC_JPEG_PLAN plan;
   uint32_t i, k;

   /* 四种头长：有 APP0 无 DRI、有 APP0 有 DRI、无 APP0 无 DRI、无 APP0 有
    * DRI。 */
   CHECK(venc_jpeg_header_size(0u, 0u) == 624u);
   CHECK(venc_jpeg_header_size(0u, 1u) == 632u);
   CHECK(venc_jpeg_header_size(VENC_JPEG_F_NO_APP0, 0u) == 608u);
   CHECK(venc_jpeg_header_size(VENC_JPEG_F_NO_APP0, 1u) == 616u);

   for (i = 0; i < sizeof(hdr_cases) / sizeof(hdr_cases[0]); i++) {
      const HDR_CASE *c = &hdr_cases[i];
      uint32_t ret;
      uint32_t off;

      fill_hdr_plan(c, &cfg, &plan);
      memset(buf, 0, sizeof(buf));
      ret = venc_jpeg_header(&cfg, &plan, buf, (uint32_t)sizeof(buf));
      CHECK(ret == c->Len);
      CHECK(ret % 8u == 0u);
      CHECK(crc32_of(buf, ret) == c->Crc);

      /* SOF0 的关键偏移：高在前、宽在后，都按编码方向。 */
      CHECK(memcmp(buf + c->SofOff, c->Sof, 9) == 0);

      /* DRI 段只在使用分段时出现。 */
      if (c->Dri != 0u)
         CHECK(memcmp(buf + c->DriOff, c->DriBytes, 6) == 0);

      /* COM 段：FF FE、长度域（总长 - 2）、数据字节全 0。 */
      CHECK(buf[c->ComOff] == 0xFFu && buf[c->ComOff + 1u] == 0xFEu);
      CHECK(buf[c->ComOff + 2u] == (uint8_t)((c->ComLen - 2u) >> 8));
      CHECK(buf[c->ComOff + 3u] == (uint8_t)((c->ComLen - 2u) & 0xFFu));
      for (k = 0; k < c->ComLen - 4u; k++)
         CHECK(buf[c->ComOff + 4u + k] == 0u);

      /* 末 14 字节是 SOS。 */
      CHECK(memcmp(buf + c->Len - 14u, sos, 14) == 0);

      /* 四个 DHT 段与本文件上面用例拼出的段逐字节相同；DHT 之前恰是 SOI、
       * APP0（按标志）、DQT、SOF0 与 DRI（按 Dri）。 */
      off = 2u + ((c->Flags & VENC_JPEG_F_NO_APP0) ? 0u : 18u) + 134u + 19u +
            (c->Dri != 0u ? 6u : 0u);
      check_dht_at(buf, off, 0x00u, venc_jpeg_dc_l_bits, venc_jpeg_dc_l_vals,
                   12u);
      off += 33u;
      check_dht_at(buf, off, 0x10u, venc_jpeg_ac_l_bits, venc_jpeg_ac_l_vals,
                   162u);
      off += 183u;
      check_dht_at(buf, off, 0x01u, venc_jpeg_dc_c_bits, venc_jpeg_dc_c_vals,
                   12u);
      off += 33u;
      check_dht_at(buf, off, 0x11u, venc_jpeg_ac_c_bits, venc_jpeg_ac_c_vals,
                   162u);
      off += 183u;
      CHECK(off == c->ComOff);

      /* 第一种头的 DQT：20 起 FF DB 00 84 00，其后 64 项逐项是亮表按 Z 字形次
       * 序，89 处是 01，再后 64 项是色表。 */
      if (i == 0u) {
         CHECK(buf[20] == 0xFFu && buf[21] == 0xDBu && buf[22] == 0x00u &&
               buf[23] == 0x84u && buf[24] == 0x00u);
         for (k = 0; k < 64u; k++)
            CHECK(buf[25u + k] == plan.QtabY[venc_jpeg_zigzag[k]]);
         CHECK(buf[89] == 0x01u);
         for (k = 0; k < 64u; k++)
            CHECK(buf[90u + k] == plan.QtabC[venc_jpeg_zigzag[k]]);
      }
   }

   /* Cap 装不下时返回 0，缓冲一字节都不变。 */
   fill_hdr_plan(&hdr_cases[0], &cfg, &plan);
   memset(buf, 0xA5u, sizeof(buf));
   CHECK(venc_jpeg_header(&cfg, &plan, buf, plan.HdrSize - 1u) == 0u);
   for (i = 0; i < (uint32_t)sizeof(buf); i++)
      CHECK(buf[i] == 0xA5u);

   /* 计划的头长与标志、Dri 算出的不一致时返回 0。 */
   plan.HdrSize += 8u;
   CHECK(venc_jpeg_header(&cfg, &plan, buf, (uint32_t)sizeof(buf)) == 0u);
   plan.HdrSize -= 8u;
   cfg.Flags = VENC_JPEG_F_NO_APP0;   /* 头长变为 608，与计划里的 624 不符 */
   CHECK(venc_jpeg_header(&cfg, &plan, buf, (uint32_t)sizeof(buf)) == 0u);
}

int
main (void)
{
   test_table_structure();
   test_dht_segments();
   test_qtable();
   test_header();

   if (failures != 0) {
      printf("venc_jpeg_hdr: %d failure(s)\n", failures);
      return 1;
   }
   printf("venc_jpeg_hdr: all passed\n");
   return 0;
}
