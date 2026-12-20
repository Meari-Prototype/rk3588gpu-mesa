/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * H.264 私有表的单测：CABAC 表与 vcodec_h264_priv_init、SPS/PPS 格、缩放表、
 * 初始参考表与 RPS 段。
 *
 * 期望值取 MPP 的原表：928 个字逐字导入，CRC32 按小端字节序覆盖整张表的
 * 3712 字节；CRC32 的多项式为 0xEDB88320。8x8 变换的上下文另按 H.264 的 m、n
 * 逐项核对（test_table_8x8）。其余段应为 0。私有表的总大小取
 * vcodec_layout.h 的四段大小，按 4 KiB 对齐后为 28672 字节。
 * 文档：VID-REG-H264
 */

#include <stdio.h>
#include <string.h>

#include "vcodec_h264.h"
#include "vdpu381_regs.h"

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

/* CRC32（多项式 0xEDB88320），与探针向量的算法相同。 */
static uint32_t
crc32 (const unsigned char *Data, size_t Len)
{
   uint32_t Crc = 0xFFFFFFFFu;
   size_t   i;
   int      j;

   for (i = 0; i < Len; i++) {
      Crc ^= Data[i];
      for (j = 0; j < 8; j++)
         Crc = (Crc >> 1) ^ (0xEDB88320u & (0u - (Crc & 1u)));
   }
   return ~Crc;
}

/* 调一次并检查成功，返回私有表的缓冲。 */
static void
init_ok (uint32_t *Table, uint32_t Size, const char *Name)
{
   VCODEC_H264_ERROR E;

   memset(&E, 0, sizeof(E));
   CHECK(vcodec_h264_priv_init(Table, Size, &E) == VCODEC_H264_OK,
         "%s: rejected with %s (field %s, value %u)", Name,
         vcodec_h264_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(E.Code == VCODEC_H264_OK, "%s: out code %u", Name, E.Code);
   CHECK(E.Field == NULL, "%s: out field '%s'", Name,
         E.Field != NULL ? E.Field : "(null)");
}

static void
test_table (void)
{
   static uint32_t table[VCODEC_H264_PRIV_SIZE / sizeof(uint32_t)];
   uint32_t        i;

   CHECK(VCODEC_H264_CABAC_WORDS == 928u, "cabac words %u",
         VCODEC_H264_CABAC_WORDS);
   CHECK(VCODEC_H264_PRIV_SIZE == 28672u, "priv size %u",
         VCODEC_H264_PRIV_SIZE);

   /* 先填非 0，确认 init 整块重新写过：CABAC 段是表，其余为 0。 */
   memset(table, 0xA5, sizeof(table));
   CHECK(table[sizeof(table) / sizeof(table[0]) - 1] == 0xA5A5A5A5u,
         "prefill");

   init_ok(table, sizeof(table), "full size");

   /* 原表的四个样点与整表 CRC。 */
   CHECK(table[0] == 0x3602F114u, "word 0 0x%08X", table[0]);
   CHECK(table[3] == 0x68E97FE4u, "word 3 0x%08X", table[3]);
   CHECK(table[925] == 0x430E241Du, "word 925 0x%08X", table[925]);
   CHECK(table[927] == 0x00000000u, "word 927 0x%08X", table[927]);
   CHECK(crc32((const unsigned char *)table,
               VCODEC_H264_CABAC_WORDS * sizeof(uint32_t)) == 0xAE3C2390u,
         "cabac crc32 0x%08X",
         crc32((const unsigned char *)table,
               VCODEC_H264_CABAC_WORDS * sizeof(uint32_t)));

   /* CABAC 段之后（含段尾 128 字节与对齐余量）全为 0。 */
   for (i = VCODEC_H264_CABAC_WORDS;
        i < sizeof(table) / sizeof(table[0]); i++) {
      CHECK(table[i] == 0u, "word %u 0x%08X", i, table[i]);
   }
}

/*
 * 8x8 变换用到的上下文：transform_size_8x8_flag（ctxIdx 399～401）与 8x8 块的残差（402～459）。
 * 表的排法是四张表各 464 个上下文、每个上下文两个有符号字节 (m, n)：第 0～2 张对应
 * cabac_init_idc 0～2，第 3 张给 I 片。期望值是 H.264 Table 9-24～9-33 的 m、n，取自主线
 * rkvdec-cabac.c 的 CABAC_ENTRY（ext-src/linux-mainline-video/drivers/media/platform/rockchip/
 * rkvdec/rkvdec-cabac.c，按 idc0、idc1、idc2、I 的次序）。整张表另与主线逐项比过，
 * 459 个上下文、四张表全部相同。
 */
static void
test_table_8x8 (void)
{
   static uint32_t table[VCODEC_H264_PRIV_SIZE / sizeof(uint32_t)];
   static const struct {
      uint32_t Ctx;
      int8_t   Mn[4][2];
   } k_ctx[] = {
      { 399u, { { 12, 40 }, { 25, 32 }, { 21, 33 }, { 31, 21 } } },
      { 400u, { { 11, 51 }, { 21, 49 }, { 19, 50 }, { 31, 31 } } },
      { 401u, { { 14, 59 }, { 21, 54 }, { 17, 61 }, { 25, 50 } } },
      { 402u, { { -4, 79 }, { -5, 85 }, { -3, 78 }, { -17, 120 } } },
      { 417u, { { 9, -2 }, { 17, -10 }, { 9, -2 }, { 23, -13 } } },
      { 426u, { { -6, 66 }, { -5, 71 }, { -9, 71 }, { -3, 75 } } },
      { 435u, { { -8, 76 }, { -7, 82 }, { -10, 79 }, { -9, 92 } } },
      { 436u, { { -5, 85 }, { -3, 81 }, { -3, 78 }, { -14, 106 } } },
      { 451u, { { 21, -13 }, { 17, -10 }, { 9, -2 }, { 21, -10 } } },
      { 459u, { { 42, 62 }, { 47, 57 }, { 20, 64 }, { 14, 67 } } },
   };
   const int8_t *Bytes = (const int8_t *)table;
   uint32_t      i;
   uint32_t      t;

   init_ok(table, sizeof(table), "8x8 contexts");
   for (i = 0u; i < sizeof(k_ctx) / sizeof(k_ctx[0]); i++) {
      for (t = 0u; t < 4u; t++) {
         uint32_t Off = t * 928u + k_ctx[i].Ctx * 2u;

         CHECK(Bytes[Off] == k_ctx[i].Mn[t][0] && Bytes[Off + 1u] == k_ctx[i].Mn[t][1],
               "cabac table %u ctx %u: (m, n) = (%d, %d), expected (%d, %d)", t, k_ctx[i].Ctx,
               Bytes[Off], Bytes[Off + 1u], k_ctx[i].Mn[t][0], k_ctx[i].Mn[t][1]);
      }
   }
}

static void
check_reject (const char *Name, void *Cpu, uint32_t Size, uint32_t Code,
              const char *Field, uint32_t Value)
{
   VCODEC_H264_ERROR E;
   uint32_t          Got;

   memset(&E, 0, sizeof(E));
   Got = vcodec_h264_priv_init(Cpu, Size, &E);
   CHECK(Got == Code, "%s: code %u (%s), expected %u (%s)", Name, Got,
         vcodec_h264_reason_name(Got), Code, vcodec_h264_reason_name(Code));
   CHECK(E.Code == Code, "%s: out code %u", Name, E.Code);
   CHECK(E.Field != NULL && Field != NULL && strcmp(E.Field, Field) == 0,
         "%s: field '%s', expected '%s'", Name,
         E.Field != NULL ? E.Field : "(null)",
         Field != NULL ? Field : "(null)");
   CHECK(E.Value == Value, "%s: value %u, expected %u", Name, E.Value, Value);
}

static void
test_reject (void)
{
   static uint32_t table[VCODEC_H264_PRIV_SIZE / sizeof(uint32_t)];

   check_reject("null buffer", NULL, VCODEC_H264_PRIV_SIZE,
                VCODEC_H264_REJ_PRIV_NULL, "priv.cpu", 0u);
   check_reject("size 0", table, 0u, VCODEC_H264_REJ_PRIV_SIZE,
                "priv.size", 0u);
   check_reject("size 4096", table, 4096u, VCODEC_H264_REJ_PRIV_SIZE,
                "priv.size", 4096u);
   check_reject("size 28671", table, VCODEC_H264_PRIV_SIZE - 1u,
                VCODEC_H264_REJ_PRIV_SIZE, "priv.size",
                VCODEC_H264_PRIV_SIZE - 1u);
}

static void
test_names (void)
{
   CHECK(strcmp(vcodec_h264_reason_name(VCODEC_H264_OK), "OK") == 0,
         "OK name");
   CHECK(strcmp(vcodec_h264_reason_name(VCODEC_H264_REJ_PRIV_SIZE),
                "PRIV_SIZE") == 0, "PRIV_SIZE name");
   CHECK(strcmp(vcodec_h264_reason_name(VCODEC_H264_REJ_PRIV_NULL),
                "PRIV_NULL") == 0, "PRIV_NULL name");
   CHECK(strcmp(vcodec_h264_reason_name(VCODEC_H264_REJ_TOTAL), "?") == 0,
         "unknown name");
}

/*
 * SPS/PPS 格的用例。
 *
 * 期望的 48 字节按 h264/reference.md 的位表手算：SPS 的前 9 个字节有内容
 * （起头 13 位全 1、色度 1、宽 11 个宏块、高 9 个宏块、帧编码、直接 8×8、
 * MVC 关），其余为 0；PPS 起头 13 位全 1，缩放表地址 0x20000000 的第 29 位
 * 落在第 42 字节，长期参考位图的第 1 位落在第 43 字节。
 */
static const uint8_t cell_base[VCODEC_H264_SPSPPS_CELL_SIZE] = {
   0xFF, 0x3F, 0x00, 0x04, 0xC0, 0x02, 0x24, 0x40, 0x07, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0xFF, 0x1F, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00,
};

static const uint8_t cell_longterm[VCODEC_H264_SPSPPS_CELL_SIZE] = {
   0xFF, 0x3F, 0x00, 0x04, 0xC0, 0x02, 0x24, 0x40, 0x07, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0xFF, 0x1F, 0x00, 0x00, 0x00, 0x00, 0x80, 0x06,
   0x00, 0x00, 0x20, 0x02, 0x00, 0x00, 0x00, 0x00,
};

/* 176×144 的 Baseline 关键帧：帧编码、CAVLC、I 片、参考表全空、Reserved16Bits 3。 */
static void
base_pic (DXVA_PicParams_H264 *Pic)
{
   uint32_t i;

   memset(Pic, 0, sizeof(*Pic));
   Pic->wFrameWidthInMbsMinus1 = 10u;
   Pic->wFrameHeightInMbsMinus1 = 8u;
   Pic->num_ref_frames = 1u;
   Pic->chroma_format_idc = 1u;
   Pic->RefPicFlag = 1u;
   Pic->IntraPicFlag = 1u;
   Pic->MbaffFrameFlag = 0u;
   Pic->frame_mbs_only_flag = 1u;
   Pic->direct_8x8_inference_flag = 1u;
   Pic->bit_depth_luma_minus8 = 0u;
   Pic->bit_depth_chroma_minus8 = 0u;
   Pic->Reserved16Bits = 3u;
   Pic->ContinuationFlag = 1u;
   for (i = 0u; i < 16u; i++)
      Pic->RefFrameList[i].bPicEntry = 0xFFu;
}

static void
expect_cell (const char *Name, const uint8_t *Cell, const uint8_t *Exp)
{
   uint32_t i;

   for (i = 0u; i < VCODEC_H264_SPSPPS_CELL_SIZE; i++) {
      CHECK(Cell[i] == Exp[i], "%s: byte %u 0x%02X, expected 0x%02X",
            Name, i, Cell[i], Exp[i]);
   }
}

/* 从格里按位序（字节内从低位数起）取 Width 位，Pos 是起始位号。SPS 的宽在第 38
 * 位起 12 位，高在第 50 位起 12 位，frame_mbs_only_flag 在第 62 位，
 * MbaffFrameFlag 在第 63 位。 */
static uint32_t
cell_bits (const uint8_t *Cell, uint32_t Pos, uint32_t Width)
{
   uint32_t Value = 0u;
   uint32_t i;

   for (i = 0u; i < Width; i++) {
      uint32_t Bit = Pos + i;

      Value |= (uint32_t)((Cell[Bit / 8u] >> (Bit % 8u)) & 1u) << i;
   }
   return Value;
}

/* 调一次并检查成功：整段先填 0xA5，段尾 128 字节与 256 格都按新内容重写。 */
static void
spspps_ok (const char *Name, const DXVA_PicParams_H264 *Pic, uint8_t *Table,
           uint32_t ScalingListGpu, uint32_t ScalingEnable)
{
   VCODEC_H264_ERROR E;
   uint32_t          i;

   memset(Table, 0xA5, VCODEC_LAYOUT_SPSPPS_SIZE);
   memset(&E, 0xA5, sizeof(E));
   CHECK(vcodec_h264_spspps_write(Pic, Table, VCODEC_LAYOUT_SPSPPS_SIZE,
                                  ScalingListGpu, ScalingEnable,
                                  &E) == VCODEC_H264_OK,
         "%s: rejected with %s (field %s, value %u)", Name,
         vcodec_h264_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(E.Code == VCODEC_H264_OK, "%s: out code %u", Name, E.Code);
   CHECK(E.Field == NULL, "%s: out field '%s'", Name,
         E.Field != NULL ? E.Field : "(null)");
   CHECK(E.Value == 0u, "%s: out value %u", Name, E.Value);

   for (i = 1u; i < VCODEC_H264_SPSPPS_CELLS; i++) {
      CHECK(memcmp(Table, Table + i * VCODEC_H264_SPSPPS_CELL_SIZE,
                   VCODEC_H264_SPSPPS_CELL_SIZE) == 0,
            "%s: cell %u differs from cell 0", Name, i);
   }
   for (i = VCODEC_H264_SPSPPS_CELLS * VCODEC_H264_SPSPPS_CELL_SIZE;
        i < VCODEC_LAYOUT_SPSPPS_SIZE; i++) {
      CHECK(Table[i] == 0u, "%s: tail byte %u 0x%02X", Name, i, Table[i]);
   }
}

static void
spspps_reject (const char *Name, const DXVA_PicParams_H264 *Pic, uint8_t *Table,
               uint32_t Size, uint32_t Code, const char *Field, uint32_t Value)
{
   VCODEC_H264_ERROR E;
   uint32_t          Got;

   memset(&E, 0, sizeof(E));
   Got = vcodec_h264_spspps_write(Pic, Table, Size, 0x20000000u, 0u, &E);
   CHECK(Got == Code, "%s: code %u (%s), expected %u (%s)", Name, Got,
         vcodec_h264_reason_name(Got), Code, vcodec_h264_reason_name(Code));
   CHECK(E.Code == Code, "%s: out code %u", Name, E.Code);
   CHECK(E.Field != NULL && Field != NULL && strcmp(E.Field, Field) == 0,
         "%s: field '%s', expected '%s'", Name,
         E.Field != NULL ? E.Field : "(null)",
         Field != NULL ? Field : "(null)");
   CHECK(E.Value == Value, "%s: value %u, expected %u", Name, E.Value, Value);
}

static void
test_spspps (void)
{
   static uint8_t     table[VCODEC_LAYOUT_SPSPPS_SIZE];
   DXVA_PicParams_H264 pic, alt;
   uint32_t            i;

   base_pic(&pic);

   /* 基线：CAVLC、无缩放表。 */
   spspps_ok("baseline", &pic, table, 0x20000000u, 0u);
   expect_cell("baseline", table, cell_base);

   /* Reserved16Bits 在 DXVA 里有 3 与 0 两种填法，都不进格，输出不变。 */
   alt = pic;
   alt.Reserved16Bits = 0u;
   spspps_ok("reserved 0", &alt, table, 0x20000000u, 0u);
   expect_cell("reserved 0", table, cell_base);

   /* 长期参考位图与缩放表使能：参考 1 是长期、参考 2 是短期，地址 0x20000006。 */
   alt = pic;
   alt.RefFrameList[1].bPicEntry = 0x81u;
   alt.RefFrameList[2].bPicEntry = 0x02u;
   spspps_ok("long-term", &alt, table, 0x20000006u, 1u);
   expect_cell("long-term", table, cell_longterm);

   /* 空项（bPicEntry 为 0xFF）即使 AssociatedFlag 为 1 也不置位。 */
   alt = pic;
   alt.RefFrameList[3].bPicEntry = 0xFFu;
   spspps_ok("empty ref", &alt, table, 0x20000000u, 0u);
   expect_cell("empty ref", table, cell_base);

   /*
    * SPS 的高度是 PicHeightInMapUnits（MPP h264d_fill.c 把
    * pic_height_in_map_units_minus1 填进这一字段，主线 rkvdec-vdpu381-h264.c 写
    * pic_height_in_map_units_minus1 + 1）。帧编码时等于帧的宏块行数：基线 9 行写 9。
    * 场编码与 MBAFF 时 DXVA 给帧高（d3d12 的 DXVA 填法按 2 − frame_mbs_only_flag
    * 换算），176×160 的帧 10 行写 5。
    */
   CHECK(cell_bits(table, 50u, 12u) == 9u, "progressive: sps height %u",
         cell_bits(table, 50u, 12u));

   alt = pic;
   alt.wFrameHeightInMbsMinus1 = 9u;
   alt.frame_mbs_only_flag = 0u;
   spspps_ok("paff field height", &alt, table, 0x20000000u, 0u);
   CHECK(cell_bits(table, 50u, 12u) == 5u, "paff field: sps height %u",
         cell_bits(table, 50u, 12u));
   CHECK(cell_bits(table, 38u, 12u) == 11u, "paff field: sps width %u",
         cell_bits(table, 38u, 12u));
   CHECK(cell_bits(table, 62u, 1u) == 0u, "paff field: frame_mbs_only_flag %u",
         cell_bits(table, 62u, 1u));

   alt.MbaffFrameFlag = 1u;
   spspps_ok("mbaff height", &alt, table, 0x20000000u, 0u);
   CHECK(cell_bits(table, 50u, 12u) == 5u, "mbaff: sps height %u",
         cell_bits(table, 50u, 12u));
   CHECK(cell_bits(table, 63u, 1u) == 1u, "mbaff: MbaffFrameFlag %u",
         cell_bits(table, 63u, 1u));

   /* 1080i：68 行写 34。 */
   alt = pic;
   alt.wFrameWidthInMbsMinus1 = 119u;
   alt.wFrameHeightInMbsMinus1 = 67u;
   alt.frame_mbs_only_flag = 0u;
   spspps_ok("1080i height", &alt, table, 0x20000000u, 0u);
   CHECK(cell_bits(table, 50u, 12u) == 34u, "1080i: sps height %u",
         cell_bits(table, 50u, 12u));

   /* 场编码时帧的宏块行数为奇数（176×144 的 9 行）不成立，拒绝并写出取值。 */
   alt = pic;
   alt.frame_mbs_only_flag = 0u;
   spspps_reject("field odd rows", &alt, table, VCODEC_LAYOUT_SPSPPS_SIZE,
                 VCODEC_H264_REJ_FIELD_HEIGHT, "wFrameHeightInMbsMinus1", 8u);

   /* 单色（4:0:0）与 4:2:2、4:4:4：前两个收、后两个拒。色度占 SPS 的第 13 位起
    * 2 位，与 MPP 的写法同一位置。 */
   alt = pic;
   alt.chroma_format_idc = 0u;
   spspps_ok("mono", &alt, table, 0x20000000u, 0u);
   CHECK(cell_bits(table, 13u, 2u) == 0u, "mono: chroma_format_idc %u",
         cell_bits(table, 13u, 2u));
   for (i = 2u; i < 4u; i++) {
      alt = pic;
      alt.chroma_format_idc = (USHORT)i;
      spspps_reject("chroma", &alt, table, VCODEC_LAYOUT_SPSPPS_SIZE,
                    VCODEC_H264_REJ_CHROMA, "chroma_format_idc", i);
   }

   /* 10 位：两个位深各 3 位（第 15 位与第 18 位起），原样写 2。 */
   alt = pic;
   alt.bit_depth_luma_minus8 = 2u;
   alt.bit_depth_chroma_minus8 = 2u;
   spspps_ok("10 bit", &alt, table, 0x20000000u, 0u);
   CHECK(cell_bits(table, 15u, 3u) == 2u, "10 bit: bit_depth_luma_minus8 %u",
         cell_bits(table, 15u, 3u));
   CHECK(cell_bits(table, 18u, 3u) == 2u, "10 bit: bit_depth_chroma_minus8 %u",
         cell_bits(table, 18u, 3u));

   /* 位深不是 8 或 10（minus8 为 1、3～7）、两个位深不同、单色而位深不是 8。 */
   for (i = 1u; i <= 7u; i++) {
      if (i == 2u)
         continue;
      alt = pic;
      alt.bit_depth_luma_minus8 = (USHORT)i;
      alt.bit_depth_chroma_minus8 = (USHORT)i;
      spspps_reject("luma depth", &alt, table, VCODEC_LAYOUT_SPSPPS_SIZE,
                    VCODEC_H264_REJ_LUMA_DEPTH, "bit_depth_luma_minus8", i);
   }

   alt = pic;
   alt.bit_depth_chroma_minus8 = 2u;
   spspps_reject("chroma depth", &alt, table, VCODEC_LAYOUT_SPSPPS_SIZE,
                 VCODEC_H264_REJ_CHROMA_DEPTH, "bit_depth_chroma_minus8", 2u);

   alt = pic;
   alt.chroma_format_idc = 0u;
   alt.bit_depth_luma_minus8 = 2u;
   alt.bit_depth_chroma_minus8 = 2u;
   spspps_reject("mono 10 bit", &alt, table, VCODEC_LAYOUT_SPSPPS_SIZE,
                 VCODEC_H264_REJ_LUMA_DEPTH, "bit_depth_luma_minus8", 2u);

   for (i = 1u; i <= 7u; i++) {
      alt = pic;
      alt.num_slice_groups_minus1 = (UCHAR)i;
      spspps_reject("slice groups", &alt, table, VCODEC_LAYOUT_SPSPPS_SIZE,
                    VCODEC_H264_REJ_SLICE_GROUPS, "num_slice_groups_minus1", i);
   }

   alt = pic;
   alt.ContinuationFlag = 0u;
   spspps_reject("continuation", &alt, table, VCODEC_LAYOUT_SPSPPS_SIZE,
                 VCODEC_H264_REJ_CONTINUATION, "ContinuationFlag", 0u);

   spspps_reject("pic null", NULL, table, VCODEC_LAYOUT_SPSPPS_SIZE,
                 VCODEC_H264_REJ_PIC_NULL, "pic", 0u);
   spspps_reject("cpu null", &pic, NULL, VCODEC_LAYOUT_SPSPPS_SIZE,
                 VCODEC_H264_REJ_PRIV_NULL, "spspps.cpu", 0u);
   spspps_reject("segment 12288", &pic, table,
                 VCODEC_H264_SPSPPS_CELLS * VCODEC_H264_SPSPPS_CELL_SIZE,
                 VCODEC_H264_REJ_PRIV_SIZE, "spspps.size",
                 VCODEC_H264_SPSPPS_CELLS * VCODEC_H264_SPSPPS_CELL_SIZE);
   spspps_reject("segment 0", &pic, table, 0u,
                 VCODEC_H264_REJ_PRIV_SIZE, "spspps.size", 0u);
}

/*
 * 缩放表的用例。
 *
 * DXVA 的两组表按之字形次序给出，硬件按光栅次序读。用例把源表第 j 个元素写成
 * 与下标有关的值，再按扫描次序逐元素核对：光栅位置 zigzag[j] 应当是源表的第 j
 * 个值。这样能查出任何两个位置被写反，而不是只比整张表的 CRC。
 */
static const uint8_t test_zigzag_4x4[VCODEC_H264_SCL_4X4_SIZE] = {
   0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15,
};

static const uint8_t test_zigzag_8x8[VCODEC_H264_SCL_8X8_SIZE] = {
   0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5,
   12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
   35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
   58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
};

/* 缩放表有内容的字节数：六张 4×4 加两张 8×8，其后 128 字节保留。 */
#define TEST_SCL_4X4_USED \
   (VCODEC_H264_SCL_4X4_COUNT * VCODEC_H264_SCL_4X4_SIZE)
#define TEST_SCL_USED \
   (TEST_SCL_4X4_USED + \
    VCODEC_H264_SCL_8X8_COUNT * VCODEC_H264_SCL_8X8_SIZE)

static void
scaling_ok (const char *Name, const DXVA_Qmatrix_H264 *Qm, uint8_t *Table,
            uint32_t Enable)
{
   VCODEC_H264_ERROR E;
   uint32_t          Got = 0xA5A5A5A5u;
   uint32_t          i;

   memset(Table, 0xA5, VCODEC_LAYOUT_SCALING_SIZE);
   memset(&E, 0xA5, sizeof(E));
   CHECK(vcodec_h264_scaling_write(Qm, Table, VCODEC_LAYOUT_SCALING_SIZE,
                                   &Got, &E) == VCODEC_H264_OK,
         "%s: rejected with %s (field %s, value %u)", Name,
         vcodec_h264_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(E.Code == VCODEC_H264_OK, "%s: out code %u", Name, E.Code);
   CHECK(E.Field == NULL, "%s: out field '%s'", Name,
         E.Field != NULL ? E.Field : "(null)");
   CHECK(E.Value == 0u, "%s: out value %u", Name, E.Value);
   CHECK(Got == Enable, "%s: enable %u, expected %u", Name, Got, Enable);

   for (i = TEST_SCL_USED; i < VCODEC_LAYOUT_SCALING_SIZE; i++) {
      CHECK(Table[i] == 0u, "%s: tail byte %u 0x%02X", Name, i, Table[i]);
   }
}

static void
scaling_reject (const char *Name, const DXVA_Qmatrix_H264 *Qm, uint8_t *Table,
                uint32_t Size, uint32_t Code, const char *Field,
                uint32_t Value)
{
   VCODEC_H264_ERROR E;
   uint32_t          Got;
   uint32_t          Enable = 0xA5A5A5A5u;

   memset(&E, 0, sizeof(E));
   Got = vcodec_h264_scaling_write(Qm, Table, Size, &Enable, &E);
   CHECK(Got == Code, "%s: code %u (%s), expected %u (%s)", Name, Got,
         vcodec_h264_reason_name(Got), Code, vcodec_h264_reason_name(Code));
   CHECK(E.Code == Code, "%s: out code %u", Name, E.Code);
   CHECK(E.Field != NULL && Field != NULL && strcmp(E.Field, Field) == 0,
         "%s: field '%s', expected '%s'", Name,
         E.Field != NULL ? E.Field : "(null)",
         Field != NULL ? Field : "(null)");
   CHECK(E.Value == Value, "%s: value %u, expected %u", Name, E.Value, Value);
   CHECK(Enable == 0xA5A5A5A5u, "%s: enable changed on error", Name);
}

static void
test_scaling (void)
{
   static uint8_t     table[VCODEC_LAYOUT_SCALING_SIZE];
   DXVA_Qmatrix_H264 qm;
   uint32_t            i, j;

   /* 平坦 16：DXVA 结构为空与八张表全 16 两种输入，使能位都是 0。 */
   scaling_ok("null matrix", NULL, table, 0u);
   for (i = 0u; i < TEST_SCL_USED; i++)
      CHECK(table[i] == 16u, "null matrix: byte %u 0x%02X", i, table[i]);

   memset(&qm, 16, sizeof(qm));
   scaling_ok("all 16", &qm, table, 0u);
   for (i = 0u; i < TEST_SCL_USED; i++)
      CHECK(table[i] == 16u, "all 16: byte %u 0x%02X", i, table[i]);

   /* 之字形换光栅次序：源表第 j 个元素的值按下标给出，逐元素核对位置。 */
   for (i = 0u; i < VCODEC_H264_SCL_4X4_COUNT; i++) {
      for (j = 0u; j < VCODEC_H264_SCL_4X4_SIZE; j++)
         qm.bScalingLists4x4[i][j] =
            (UCHAR)(i * VCODEC_H264_SCL_4X4_SIZE + j + 1u);
   }
   for (i = 0u; i < VCODEC_H264_SCL_8X8_COUNT; i++) {
      for (j = 0u; j < VCODEC_H264_SCL_8X8_SIZE; j++)
         qm.bScalingLists8x8[i][j] =
            (UCHAR)(i * VCODEC_H264_SCL_8X8_SIZE + j + 1u);
   }
   scaling_ok("zigzag", &qm, table, 1u);
   for (i = 0u; i < VCODEC_H264_SCL_4X4_COUNT; i++) {
      for (j = 0u; j < VCODEC_H264_SCL_4X4_SIZE; j++) {
         uint32_t Dst = i * VCODEC_H264_SCL_4X4_SIZE + test_zigzag_4x4[j];

         CHECK(table[Dst] == qm.bScalingLists4x4[i][j],
               "zigzag 4x4 list %u scan %u: byte %u 0x%02X, expected 0x%02X",
               i, j, Dst, table[Dst], qm.bScalingLists4x4[i][j]);
      }
   }
   for (i = 0u; i < VCODEC_H264_SCL_8X8_COUNT; i++) {
      for (j = 0u; j < VCODEC_H264_SCL_8X8_SIZE; j++) {
         uint32_t Dst = TEST_SCL_4X4_USED + i * VCODEC_H264_SCL_8X8_SIZE +
                        test_zigzag_8x8[j];

         CHECK(table[Dst] == qm.bScalingLists8x8[i][j],
               "zigzag 8x8 list %u scan %u: byte %u 0x%02X, expected 0x%02X",
               i, j, Dst, table[Dst], qm.bScalingLists8x8[i][j]);
      }
   }

   /* 取值的两端：一个 1、一个 255，其余全 16，使能位都应置 1。 */
   memset(&qm, 16, sizeof(qm));
   qm.bScalingLists4x4[0][0] = 1u;
   scaling_ok("one 1", &qm, table, 1u);
   for (i = 0u; i < TEST_SCL_USED; i++)
      CHECK(table[i] == (i == 0u ? 1u : 16u),
            "one 1: byte %u 0x%02X", i, table[i]);

   memset(&qm, 16, sizeof(qm));
   qm.bScalingLists8x8[1][63] = 255u;
   scaling_ok("one 255", &qm, table, 1u);
   for (i = 0u; i < TEST_SCL_USED; i++)
      CHECK(table[i] == (i == TEST_SCL_USED - 1u ? 255u : 16u),
            "one 255: byte %u 0x%02X", i, table[i]);

   /* 拒绝：段指针为空、段小于 352 字节；空 DXVA 结构是合法输入。 */
   scaling_reject("cpu null", &qm, NULL, VCODEC_LAYOUT_SCALING_SIZE,
                  VCODEC_H264_REJ_PRIV_NULL, "scaling.cpu", 0u);
   scaling_reject("cpu null, null matrix", NULL, NULL,
                  VCODEC_LAYOUT_SCALING_SIZE, VCODEC_H264_REJ_PRIV_NULL,
                  "scaling.cpu", 0u);
   scaling_reject("size 0", &qm, table, 0u, VCODEC_H264_REJ_PRIV_SIZE,
                  "scaling.size", 0u);
   scaling_reject("size 351", &qm, table, VCODEC_LAYOUT_SCALING_SIZE - 1u,
                  VCODEC_H264_REJ_PRIV_SIZE, "scaling.size",
                  VCODEC_LAYOUT_SCALING_SIZE - 1u);
}

/*
 * 初始参考表与 RPS 段的用例。
 *
 * 帧图 P 的次序取 H.264 8.2.4.2.1 的例子（PicNum 303、302、300，长期参考的
 * LongTermPicNum 为 0 与 3）；帧图的 B、场图的交替与 RPS 打包按 8.2.4.2.3～
 * 8.2.4.2.5 与 MPP 的填法手算。结构用探针的 176×144 尺寸与 16 位的 frame_num、
 * POC 取值；场图另测奇偶交替与一侧先取完。
 */

static void
rps_pic (DXVA_PicParams_H264 *Pic, uint32_t FrameNum, uint32_t Log2Minus4)
{
   base_pic(Pic);
   Pic->log2_max_frame_num_minus4 = (UCHAR)Log2Minus4;
   Pic->frame_num = (USHORT)FrameNum;
}

static void
set_short_ref (DXVA_PicParams_H264 *Pic, uint32_t Index, uint32_t FrameNum,
               int32_t PocTop, int32_t PocBottom)
{
   Pic->RefFrameList[Index].bPicEntry = (UCHAR)Index;
   Pic->FrameNumList[Index] = (USHORT)FrameNum;
   Pic->FieldOrderCntList[Index][0] = PocTop;
   Pic->FieldOrderCntList[Index][1] = PocBottom;
   Pic->UsedForReferenceFlags |= 3u << (2u * Index);
}

static void
set_long_ref (DXVA_PicParams_H264 *Pic, uint32_t Index,
              uint32_t LongTermFrameIdx, int32_t PocTop, int32_t PocBottom)
{
   Pic->RefFrameList[Index].bPicEntry = (UCHAR)(Index | 0x80u);
   Pic->FrameNumList[Index] = (USHORT)LongTermFrameIdx;
   Pic->FieldOrderCntList[Index][0] = PocTop;
   Pic->FieldOrderCntList[Index][1] = PocBottom;
   Pic->UsedForReferenceFlags |= 3u << (2u * Index);
}

static void
rps_lists_ok (const char *Name, const DXVA_PicParams_H264 *Pic,
              VCODEC_H264_RPS_LISTS *Lists)
{
   VCODEC_H264_ERROR E;

   memset(&E, 0xA5, sizeof(E));
   CHECK(vcodec_h264_rps_lists(Pic, Lists, &E) == VCODEC_H264_OK,
         "%s: rejected with %s (field %s, value %u)", Name,
         vcodec_h264_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(E.Code == VCODEC_H264_OK, "%s: out code %u", Name, E.Code);
   CHECK(E.Field == NULL, "%s: out field '%s'", Name,
         E.Field != NULL ? E.Field : "(null)");
   CHECK(E.Value == 0u, "%s: out value %u", Name, E.Value);
}

static void
expect_refs (const char *Name, const VCODEC_H264_REF *Got, uint32_t GotCount,
             const VCODEC_H264_REF *Exp, uint32_t ExpCount)
{
   uint32_t i;

   CHECK(GotCount == ExpCount, "%s: count %u, expected %u", Name, GotCount,
         ExpCount);
   for (i = 0u; i < ExpCount; i++) {
      CHECK(Got[i].Index == Exp[i].Index && Got[i].Bottom == Exp[i].Bottom,
            "%s: item %u is (index %u, bottom %u), expected (%u, %u)", Name, i,
            Got[i].Index, Got[i].Bottom, Exp[i].Index, Exp[i].Bottom);
   }
   for (i = ExpCount; i < VCODEC_H264_REF_LIST_SIZE; i++) {
      CHECK(Got[i].Index == VCODEC_H264_REF_INVALID,
            "%s: item %u is valid after count", Name, i);
   }
}

static void
test_rps_frame_p (void)
{
   /* 8.2.4.2.1 的例子：短期 303、302、300，长期 0、3。 */
   static const VCODEC_H264_REF spec[] = {
      { 2u, 0u }, { 1u, 0u }, { 0u, 0u }, { 3u, 0u }, { 4u, 0u },
   };
   /* frame_num 回绕：MaxFrameNum 16，当前 1，参考 15、14、0、1。 */
   static const VCODEC_H264_REF wrap[] = {
      { 3u, 0u }, { 2u, 0u }, { 0u, 0u }, { 1u, 0u },
   };
   DXVA_PicParams_H264 pic;
   VCODEC_H264_RPS_LISTS lists;

   rps_pic(&pic, 303u, 5u);
   set_short_ref(&pic, 0u, 300u, 300, 300);
   set_short_ref(&pic, 1u, 302u, 302, 302);
   set_short_ref(&pic, 2u, 303u, 303, 303);
   set_long_ref(&pic, 3u, 0u, 0, 0);
   set_long_ref(&pic, 4u, 3u, 3, 3);
   rps_lists_ok("frame P spec", &pic, &lists);
   expect_refs("frame P spec", lists.P, lists.CountP, spec, 5u);

   rps_pic(&pic, 1u, 0u);
   set_short_ref(&pic, 0u, 15u, 15, 15);
   set_short_ref(&pic, 1u, 14u, 14, 14);
   set_short_ref(&pic, 2u, 0u, 0, 0);
   set_short_ref(&pic, 3u, 1u, 1, 1);
   rps_lists_ok("frame P wrap", &pic, &lists);
   expect_refs("frame P wrap", lists.P, lists.CountP, wrap, 4u);
}

static void
test_rps_frame_b (void)
{
   static const VCODEC_H264_REF l0[] = {
      { 1u, 0u }, { 0u, 0u }, { 2u, 0u }, { 3u, 0u }, { 4u, 0u },
   };
   static const VCODEC_H264_REF l1[] = {
      { 2u, 0u }, { 3u, 0u }, { 1u, 0u }, { 0u, 0u }, { 4u, 0u },
   };
   static const VCODEC_H264_REF neg0[] = {
      { 1u, 0u }, { 0u, 0u }, { 2u, 0u }, { 3u, 0u },
   };
   static const VCODEC_H264_REF neg1[] = {
      { 2u, 0u }, { 3u, 0u }, { 1u, 0u }, { 0u, 0u },
   };
   static const VCODEC_H264_REF swap0[] = { { 0u, 0u }, { 1u, 0u } };
   static const VCODEC_H264_REF swap1[] = { { 1u, 0u }, { 0u, 0u } };
   static const VCODEC_H264_REF one0[] = { { 0u, 0u } };
   static const VCODEC_H264_REF one1[] = { { 0u, 0u } };
   DXVA_PicParams_H264 pic;
   VCODEC_H264_RPS_LISTS lists;

   rps_pic(&pic, 10u, 4u);
   pic.CurrFieldOrderCnt[0] = 10;
   pic.CurrFieldOrderCnt[1] = 10;
   set_short_ref(&pic, 0u, 4u, 4, 4);
   set_short_ref(&pic, 1u, 6u, 8, 8);
   set_short_ref(&pic, 2u, 8u, 12, 12);
   set_short_ref(&pic, 3u, 9u, 14, 14);
   set_long_ref(&pic, 4u, 1u, 2, 2);
   rps_lists_ok("frame B", &pic, &lists);
   expect_refs("frame B list 0", lists.B0, lists.CountB0, l0, 5u);
   expect_refs("frame B list 1", lists.B1, lists.CountB1, l1, 5u);

   /* POC 为负。 */
   rps_pic(&pic, 10u, 4u);
   pic.CurrFieldOrderCnt[0] = 0;
   pic.CurrFieldOrderCnt[1] = 0;
   set_short_ref(&pic, 0u, 4u, -2, -2);
   set_short_ref(&pic, 1u, 6u, -1, -1);
   set_short_ref(&pic, 2u, 8u, 2, 2);
   set_short_ref(&pic, 3u, 9u, 3, 3);
   rps_lists_ok("frame B negative", &pic, &lists);
   expect_refs("frame B negative list 0", lists.B0, lists.CountB0, neg0, 4u);
   expect_refs("frame B negative list 1", lists.B1, lists.CountB1, neg1, 4u);

   /* L1 与 L0 相同：交换 L1 的前两项。 */
   rps_pic(&pic, 10u, 4u);
   pic.CurrFieldOrderCnt[0] = 10;
   pic.CurrFieldOrderCnt[1] = 10;
   set_short_ref(&pic, 0u, 4u, 12, 12);
   set_short_ref(&pic, 1u, 6u, 14, 14);
   rps_lists_ok("frame B swap", &pic, &lists);
   expect_refs("frame B swap list 0", lists.B0, lists.CountB0, swap0, 2u);
   expect_refs("frame B swap list 1", lists.B1, lists.CountB1, swap1, 2u);

   /* 只有一项时不交换。 */
   rps_pic(&pic, 10u, 4u);
   pic.CurrFieldOrderCnt[0] = 10;
   pic.CurrFieldOrderCnt[1] = 10;
   set_short_ref(&pic, 0u, 4u, 12, 12);
   rps_lists_ok("frame B one", &pic, &lists);
   expect_refs("frame B one list 0", lists.B0, lists.CountB0, one0, 1u);
   expect_refs("frame B one list 1", lists.B1, lists.CountB1, one1, 1u);
}

static void
test_rps_field_p (void)
{
   /* 两帧两场都是参考、一帧只有顶场；当前是顶场。 */
   static const VCODEC_H264_REF top[] = {
      { 0u, 0u }, { 0u, 1u }, { 1u, 0u }, { 1u, 1u }, { 2u, 0u },
   };
   /* 一帧两场、两帧只有底场；当前是底场。 */
   static const VCODEC_H264_REF bottom[] = {
      { 0u, 1u }, { 0u, 0u }, { 1u, 1u }, { 2u, 1u },
   };
   /* 顶场一侧先取完后，剩下的顶场按帧表次序接上。 */
   static const VCODEC_H264_REF rest[] = {
      { 0u, 0u }, { 0u, 1u }, { 1u, 0u }, { 1u, 1u }, { 2u, 0u }, { 3u, 0u },
   };
   DXVA_PicParams_H264 pic;
   VCODEC_H264_RPS_LISTS lists;

   rps_pic(&pic, 6u, 1u);
   pic.field_pic_flag = 1u;
   pic.CurrPic.AssociatedFlag = 0u;
   pic.CurrFieldOrderCnt[0] = 10;
   pic.CurrFieldOrderCnt[1] = 11;
   set_short_ref(&pic, 0u, 5u, 4, 5);
   set_short_ref(&pic, 1u, 4u, 6, 7);
   set_short_ref(&pic, 2u, 3u, 8, 9);
   pic.UsedForReferenceFlags = 0x03u | 0x0Cu | 0x10u;
   rps_lists_ok("field P top", &pic, &lists);
   expect_refs("field P top", lists.P, lists.CountP, top, 5u);

   rps_pic(&pic, 6u, 1u);
   pic.field_pic_flag = 1u;
   pic.CurrPic.AssociatedFlag = 1u;
   pic.CurrFieldOrderCnt[0] = 10;
   pic.CurrFieldOrderCnt[1] = 11;
   set_short_ref(&pic, 0u, 5u, 4, 5);
   set_short_ref(&pic, 1u, 4u, 6, 7);
   set_short_ref(&pic, 2u, 3u, 8, 9);
   pic.UsedForReferenceFlags = 0x03u | 0x08u | 0x20u;
   rps_lists_ok("field P bottom", &pic, &lists);
   expect_refs("field P bottom", lists.P, lists.CountP, bottom, 4u);

   rps_pic(&pic, 6u, 1u);
   pic.field_pic_flag = 1u;
   pic.CurrPic.AssociatedFlag = 0u;
   pic.CurrFieldOrderCnt[0] = 10;
   pic.CurrFieldOrderCnt[1] = 11;
   set_short_ref(&pic, 0u, 5u, 4, 5);
   set_short_ref(&pic, 1u, 4u, 6, 7);
   set_short_ref(&pic, 2u, 3u, 8, 9);
   set_short_ref(&pic, 3u, 2u, 10, 11);
   pic.UsedForReferenceFlags = 0x03u | 0x0Cu | 0x10u | 0x40u;
   rps_lists_ok("field P rest", &pic, &lists);
   expect_refs("field P rest", lists.P, lists.CountP, rest, 6u);
}

static void
test_rps_field_b (void)
{
   /* 短期参考都在当前之后：L0 与 L1 相同，取场后交换 L1 的前两项。 */
   static const VCODEC_H264_REF swap0[] = {
      { 0u, 0u }, { 0u, 1u }, { 1u, 0u }, { 1u, 1u },
   };
   static const VCODEC_H264_REF swap1[] = {
      { 0u, 1u }, { 0u, 0u }, { 1u, 0u }, { 1u, 1u },
   };
   /* 一个参考在当前之前、一个之后：L0 与 L1 不同，另加一个长期参考。 */
   static const VCODEC_H264_REF diff0[] = {
      { 0u, 0u }, { 0u, 1u }, { 1u, 0u }, { 1u, 1u }, { 2u, 0u }, { 2u, 1u },
   };
   static const VCODEC_H264_REF diff1[] = {
      { 1u, 0u }, { 1u, 1u }, { 0u, 0u }, { 0u, 1u }, { 2u, 0u }, { 2u, 1u },
   };
   DXVA_PicParams_H264 pic;
   VCODEC_H264_RPS_LISTS lists;

   rps_pic(&pic, 10u, 1u);
   pic.field_pic_flag = 1u;
   pic.CurrPic.AssociatedFlag = 0u;
   pic.CurrFieldOrderCnt[0] = 10;
   pic.CurrFieldOrderCnt[1] = 11;
   set_short_ref(&pic, 0u, 8u, 12, 13);
   set_short_ref(&pic, 1u, 6u, 14, 15);
   rps_lists_ok("field B swap", &pic, &lists);
   expect_refs("field B swap list 0", lists.B0, lists.CountB0, swap0, 4u);
   expect_refs("field B swap list 1", lists.B1, lists.CountB1, swap1, 4u);

   rps_pic(&pic, 10u, 1u);
   pic.field_pic_flag = 1u;
   pic.CurrPic.AssociatedFlag = 0u;
   pic.CurrFieldOrderCnt[0] = 13;
   pic.CurrFieldOrderCnt[1] = 14;
   set_short_ref(&pic, 0u, 8u, 12, 13);
   set_short_ref(&pic, 1u, 6u, 14, 15);
   set_long_ref(&pic, 2u, 1u, 2, 3);
   rps_lists_ok("field B diff", &pic, &lists);
   expect_refs("field B diff list 0", lists.B0, lists.CountB0, diff0, 6u);
   expect_refs("field B diff list 1", lists.B1, lists.CountB1, diff1, 6u);
}

/* non-existing 帧：按 8.2.5.2 生成，两场都标为短期参考。 */
static void
set_non_existing (DXVA_PicParams_H264 *Pic, uint32_t Index, uint32_t FrameNum,
                  int32_t PocTop, int32_t PocBottom)
{
   set_short_ref(Pic, Index, FrameNum, PocTop, PocBottom);
   Pic->NonExistingFrameFlags = (USHORT)(Pic->NonExistingFrameFlags | (1u << Index));
}

/*
 * frame_num 跳号（gaps_in_frame_num_value_allowed_flag 为 1）。期望表按 H.264
 * 8.2.4.2.1～8.2.4.2.5 手推，MaxFrameNum 取 16：
 *
 * 帧 P：IDR frame_num 0（下标 0）、P frame_num 1（下标 1），跳过 2、3，按 8.2.5.2
 * 生成 non-existing 帧 frame_num 2（下标 2）与 3（下标 3），当前 frame_num 4。
 * 8.2.4.2.1 收全部短期参考帧（non-existing 帧也是短期参考），PicNum 降序：
 * 3、2、1、0。另有一项两位 UsedForReferenceFlags 都为 0 的下标 4，不参考，不进表。
 *
 * 帧 P 回绕：IDR frame_num 13（下标 0），跳过 14、15（non-existing 下标 1、2），
 * P frame_num 0（下标 3），当前 frame_num 1。FrameNumWrap 依次是 13 − 16 = −3、
 * −2、−1、0，PicNum 降序为 3、2、1、0；RPS 的折算值按 16 位写 0xFFFD、0xFFFE、
 * 0xFFFF、0。
 *
 * 场 P：同帧 P 的四帧，各帧两场都是参考，当前是顶场。8.2.4.2.2 的
 * refFrameList0ShortTerm 按 FrameNumWrap 降序为 3、2、1、0（含 non-existing 帧），
 * 8.2.4.2.5 从顶场起交替取场：3 顶、3 底、2 顶、2 底、1 顶、1 底、0 顶、0 底。
 * 两位都为 0 的下标 4 不进表。
 *
 * 帧 B、pic_order_cnt_type 为 0：IDR POC 0（下标 0）、P POC 8（下标 1），
 * non-existing 帧下标 2、3（type 0 时没有推出的 POC，DXVA 给 0），当前 POC 4。
 * 8.2.4.2.3 不收 non-existing 帧：L0 = 0、1，L1 = 1、0，两表不同，不交换。同一
 * 输入的 P 表仍收 non-existing 帧：3、2、1、0。
 *
 * 帧 B、pic_order_cnt_type 为 1：POC 由 frame_num 推出，frame_num 0～3 的 POC 为
 * 0、2、4、6（下标 2、3 是 non-existing 帧），当前是非参考 B，POC 7。8.2.4.2.3
 * 收 non-existing 帧，全部 POC 小于 7：L0 降序 3、2、1、0；L1 没有大于当前的项，
 * 也是 3、2、1、0，与 L0 相同且多于一项，交换前两项为 2、3、1、0。
 *
 * 场 B、pic_order_cnt_type 为 0：同帧 B type 0 的四帧，当前顶场 POC 5（底场 6）。
 * 8.2.4.2.4 不收 non-existing 帧：refFrameList0ShortTerm 为 0（帧 POC 0 ≤ 5）、
 * 1（8），refFrameList1ShortTerm 为 1、0；取场后 L0 = 0 顶、0 底、1 顶、1 底，
 * L1 = 1 顶、1 底、0 顶、0 底，两表不同，不交换。同一输入的 P 场表按
 * FrameNumWrap 降序 3、2、1、0 取场，含 non-existing 帧。
 */
static void
test_rps_gaps (void)
{
   static const VCODEC_H264_REF frame_p[] = {
      { 3u, 0u }, { 2u, 0u }, { 1u, 0u }, { 0u, 0u },
   };
   static const VCODEC_H264_REF field_p[] = {
      { 3u, 0u }, { 3u, 1u }, { 2u, 0u }, { 2u, 1u },
      { 1u, 0u }, { 1u, 1u }, { 0u, 0u }, { 0u, 1u },
   };
   static const VCODEC_H264_REF b0_type0[] = { { 0u, 0u }, { 1u, 0u } };
   static const VCODEC_H264_REF b1_type0[] = { { 1u, 0u }, { 0u, 0u } };
   static const VCODEC_H264_REF b0_type1[] = {
      { 3u, 0u }, { 2u, 0u }, { 1u, 0u }, { 0u, 0u },
   };
   static const VCODEC_H264_REF b1_type1[] = {
      { 2u, 0u }, { 3u, 0u }, { 1u, 0u }, { 0u, 0u },
   };
   static const VCODEC_H264_REF field_b0[] = {
      { 0u, 0u }, { 0u, 1u }, { 1u, 0u }, { 1u, 1u },
   };
   static const VCODEC_H264_REF field_b1[] = {
      { 1u, 0u }, { 1u, 1u }, { 0u, 0u }, { 0u, 1u },
   };
   static const uint16_t wrap_words[4] = { 0xFFFDu, 0xFFFEu, 0xFFFFu, 0u };
   static uint8_t        table[VCODEC_LAYOUT_RPS_SIZE];
   DXVA_PicParams_H264   pic;
   VCODEC_H264_RPS_LISTS lists;
   VCODEC_H264_ERROR     E;
   uint32_t              i;

   /* 帧 P。 */
   rps_pic(&pic, 4u, 0u);
   set_short_ref(&pic, 0u, 0u, 0, 0);
   set_short_ref(&pic, 1u, 1u, 2, 2);
   set_non_existing(&pic, 2u, 2u, 0, 0);
   set_non_existing(&pic, 3u, 3u, 0, 0);
   pic.RefFrameList[4].bPicEntry = 0x04u;   /* 两位都为 0：不参考 */
   pic.FrameNumList[4] = 5u;
   rps_lists_ok("gaps frame P", &pic, &lists);
   expect_refs("gaps frame P", lists.P, lists.CountP, frame_p, 4u);

   /* RPS 的折算值：non-existing 帧写真实的 FrameNumWrap 2、3。 */
   memset(&E, 0, sizeof(E));
   CHECK(vcodec_h264_rps_write(&pic, table, sizeof(table), &E) == VCODEC_H264_OK,
         "gaps frame P: rps write rejected");
   for (i = 0u; i < 4u; i++) {
      uint32_t Word = (uint32_t)table[2u * i] | ((uint32_t)table[2u * i + 1u] << 8);

      CHECK(Word == i, "gaps frame P: rps frame_num_wrap[%u] = %u, expected %u", i,
            Word, i);
   }

   /* 帧 P 回绕。 */
   rps_pic(&pic, 1u, 0u);
   set_short_ref(&pic, 0u, 13u, 0, 0);
   set_non_existing(&pic, 1u, 14u, 0, 0);
   set_non_existing(&pic, 2u, 15u, 0, 0);
   set_short_ref(&pic, 3u, 0u, 2, 2);
   rps_lists_ok("gaps frame P wrap", &pic, &lists);
   expect_refs("gaps frame P wrap", lists.P, lists.CountP, frame_p, 4u);
   CHECK(vcodec_h264_rps_write(&pic, table, sizeof(table), &E) == VCODEC_H264_OK,
         "gaps frame P wrap: rps write rejected");
   for (i = 0u; i < 4u; i++) {
      uint32_t Word = (uint32_t)table[2u * i] | ((uint32_t)table[2u * i + 1u] << 8);

      CHECK(Word == wrap_words[i],
            "gaps frame P wrap: rps frame_num_wrap[%u] = 0x%04X, expected 0x%04X", i,
            Word, wrap_words[i]);
   }

   /* 场 P。 */
   rps_pic(&pic, 4u, 0u);
   pic.field_pic_flag = 1u;
   pic.frame_mbs_only_flag = 0u;
   pic.CurrPic.AssociatedFlag = 0u;
   pic.CurrFieldOrderCnt[0] = 8;
   pic.CurrFieldOrderCnt[1] = 9;
   set_short_ref(&pic, 0u, 0u, 0, 1);
   set_short_ref(&pic, 1u, 1u, 2, 3);
   set_non_existing(&pic, 2u, 2u, 0, 0);
   set_non_existing(&pic, 3u, 3u, 0, 0);
   pic.RefFrameList[4].bPicEntry = 0x04u;   /* 两位都为 0：不参考 */
   pic.FrameNumList[4] = 5u;
   rps_lists_ok("gaps field P", &pic, &lists);
   expect_refs("gaps field P", lists.P, lists.CountP, field_p, 8u);

   /* 帧 B，pic_order_cnt_type 0。 */
   rps_pic(&pic, 4u, 0u);
   pic.pic_order_cnt_type = 0u;
   pic.CurrFieldOrderCnt[0] = 4;
   pic.CurrFieldOrderCnt[1] = 4;
   set_short_ref(&pic, 0u, 0u, 0, 0);
   set_short_ref(&pic, 1u, 1u, 8, 8);
   set_non_existing(&pic, 2u, 2u, 0, 0);
   set_non_existing(&pic, 3u, 3u, 0, 0);
   rps_lists_ok("gaps frame B type 0", &pic, &lists);
   expect_refs("gaps frame B type 0 list 0", lists.B0, lists.CountB0, b0_type0, 2u);
   expect_refs("gaps frame B type 0 list 1", lists.B1, lists.CountB1, b1_type0, 2u);
   expect_refs("gaps frame B type 0 list P", lists.P, lists.CountP, frame_p, 4u);

   /* 帧 B，pic_order_cnt_type 1。 */
   rps_pic(&pic, 4u, 0u);
   pic.pic_order_cnt_type = 1u;
   pic.CurrFieldOrderCnt[0] = 7;
   pic.CurrFieldOrderCnt[1] = 7;
   set_short_ref(&pic, 0u, 0u, 0, 0);
   set_short_ref(&pic, 1u, 1u, 2, 2);
   set_non_existing(&pic, 2u, 2u, 4, 4);
   set_non_existing(&pic, 3u, 3u, 6, 6);
   rps_lists_ok("gaps frame B type 1", &pic, &lists);
   expect_refs("gaps frame B type 1 list 0", lists.B0, lists.CountB0, b0_type1, 4u);
   expect_refs("gaps frame B type 1 list 1", lists.B1, lists.CountB1, b1_type1, 4u);

   /* 场 B，pic_order_cnt_type 0。 */
   rps_pic(&pic, 4u, 0u);
   pic.pic_order_cnt_type = 0u;
   pic.field_pic_flag = 1u;
   pic.frame_mbs_only_flag = 0u;
   pic.CurrPic.AssociatedFlag = 0u;
   pic.CurrFieldOrderCnt[0] = 5;
   pic.CurrFieldOrderCnt[1] = 6;
   set_short_ref(&pic, 0u, 0u, 0, 1);
   set_short_ref(&pic, 1u, 1u, 8, 9);
   set_non_existing(&pic, 2u, 2u, 0, 0);
   set_non_existing(&pic, 3u, 3u, 0, 0);
   rps_lists_ok("gaps field B type 0", &pic, &lists);
   expect_refs("gaps field B type 0 list 0", lists.B0, lists.CountB0, field_b0, 4u);
   expect_refs("gaps field B type 0 list 1", lists.B1, lists.CountB1, field_b1, 4u);
   expect_refs("gaps field B type 0 list P", lists.P, lists.CountP, field_p, 8u);
}

/*
 * 两位 UsedForReferenceFlags 都为 0 的有效项按不参考处理（MPP h264d_fill.c 只按
 * is_used 逐位置位，没有"两位都为 0 时按两场都参考"的规则）：帧图与场图的三张表
 * 都不收它，参数段的参考信息两个使用位也是 0。
 */
static void
test_rps_unused_entry (void)
{
   static const VCODEC_H264_REF one[] = { { 0u, 0u } };
   static const VCODEC_H264_REF one_field[] = { { 0u, 0u }, { 0u, 1u } };
   DXVA_PicParams_H264   pic;
   VCODEC_H264_RPS_LISTS lists;

   rps_pic(&pic, 5u, 0u);
   pic.CurrFieldOrderCnt[0] = 10;
   pic.CurrFieldOrderCnt[1] = 10;
   set_short_ref(&pic, 0u, 4u, 8, 8);
   pic.RefFrameList[1].bPicEntry = 0x01u;
   pic.FrameNumList[1] = 3u;
   pic.FieldOrderCntList[1][0] = 6;
   pic.FieldOrderCntList[1][1] = 6;
   rps_lists_ok("unused entry frame", &pic, &lists);
   expect_refs("unused entry frame P", lists.P, lists.CountP, one, 1u);
   expect_refs("unused entry frame B0", lists.B0, lists.CountB0, one, 1u);
   expect_refs("unused entry frame B1", lists.B1, lists.CountB1, one, 1u);

   pic.field_pic_flag = 1u;
   pic.frame_mbs_only_flag = 0u;
   rps_lists_ok("unused entry field", &pic, &lists);
   expect_refs("unused entry field P", lists.P, lists.CountP, one_field, 2u);
   expect_refs("unused entry field B0", lists.B0, lists.CountB0, one_field, 2u);
}

/*
 * RPS 打包的期望值：16 个 frame_num 折算值为 4、2、0（空项）、0xFFF7（下标 3 的
 * non-existing 帧 frame_num 7 大于当前 5，FrameNumWrap = 7 − 16 = −9），其余 12 项
 * 为 0，然后是 16 位 0 与 16 位层号位图。P 表收 non-existing 帧：短期按 PicNum
 * 降序为下标 0（4）、3（−9），再接长期的下标 1，三个 7 位项 0x10、0x13、0x11
 * 拼成字节 0x90、0x49、0x04。pic_order_cnt_type 为 0，B 表不收 non-existing 帧：
 * B0 为下标 0、1；B1 与 B0 相同、交换前两项，前两个 7 位项是 0x11、0x10。整份
 * 打包 120 字节，补齐到 128 字节。
 */
static const uint8_t rps_packed[128] = {
   0x04, 0x00, 0x02, 0x00, 0x00, 0x00, 0xF7, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x90, 0x49, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x90, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x11, 0x08, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

static void
test_rps_pack (void)
{
   static uint8_t     table[VCODEC_LAYOUT_RPS_SIZE];
   DXVA_PicParams_H264 pic;
   VCODEC_H264_RPS_LISTS lists;
   VCODEC_H264_ERROR  E;
   uint32_t           i;
   uint32_t           Got;

   rps_pic(&pic, 5u, 0u);
   pic.CurrFieldOrderCnt[0] = 10;
   pic.CurrFieldOrderCnt[1] = 10;
   set_short_ref(&pic, 0u, 4u, 8, 8);
   set_long_ref(&pic, 1u, 2u, 6, 6);
   /* 空项：FrameNumList 有值，但打包写 0，不进参考表。non-existing 帧：折算值
    * 写真实的 FrameNumWrap，进 P 表，不进 B 表（pic_order_cnt_type 为 0）。 */
   pic.RefFrameList[2].bPicEntry = 0xFFu;
   pic.FrameNumList[2] = 9u;
   pic.RefFrameList[3].bPicEntry = 0x03u;
   pic.FrameNumList[3] = 7u;
   pic.UsedForReferenceFlags |= 3u << (2u * 3u);
   pic.NonExistingFrameFlags = (USHORT)(1u << 3u);

   rps_lists_ok("rps pack", &pic, &lists);

   memset(table, 0xA5, sizeof(table));
   memset(&E, 0xA5, sizeof(E));
   Got = vcodec_h264_rps_write(&pic, table, sizeof(table), &E);
   CHECK(Got == VCODEC_H264_OK, "rps write: code %u (%s), field %s, value %u",
         Got, vcodec_h264_reason_name(Got),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(E.Code == VCODEC_H264_OK, "rps write: out code %u", E.Code);
   CHECK(E.Field == NULL, "rps write: out field '%s'",
         E.Field != NULL ? E.Field : "(null)");
   CHECK(E.Value == 0u, "rps write: out value %u", E.Value);

   for (i = 0u; i < 128u; i++) {
      CHECK(table[i] == rps_packed[i],
            "rps packed byte %u 0x%02X, expected 0x%02X", i, table[i],
            rps_packed[i]);
   }
   for (i = 128u; i < VCODEC_LAYOUT_RPS_SIZE; i++) {
      CHECK(table[i] == 0u, "rps tail byte %u 0x%02X", i, table[i]);
   }

   /* IDR 一类：参考表全空，打包全 0。 */
   rps_pic(&pic, 0u, 0u);
   rps_lists_ok("rps empty", &pic, &lists);
   CHECK(lists.CountP == 0u && lists.CountB0 == 0u && lists.CountB1 == 0u,
         "rps empty: counts %u %u %u", lists.CountP, lists.CountB0,
         lists.CountB1);
   memset(table, 0xA5, sizeof(table));
   CHECK(vcodec_h264_rps_write(&pic, table, sizeof(table), &E) ==
         VCODEC_H264_OK, "rps empty write rejected");
   for (i = 0u; i < VCODEC_LAYOUT_RPS_SIZE; i++) {
      CHECK(table[i] == 0u, "rps empty byte %u 0x%02X", i, table[i]);
   }
}

static void
test_rps_reject (void)
{
   static uint8_t     table[VCODEC_LAYOUT_RPS_SIZE];
   DXVA_PicParams_H264 pic;
   VCODEC_H264_ERROR  E;
   VCODEC_H264_RPS_LISTS lists;

   rps_pic(&pic, 0u, 0u);

   memset(&E, 0, sizeof(E));
   CHECK(vcodec_h264_rps_lists(NULL, &lists, &E) ==
         VCODEC_H264_REJ_PIC_NULL, "rps lists: pic null code %u", E.Code);
   CHECK(E.Field != NULL && strcmp(E.Field, "pic") == 0,
         "rps lists: pic null field '%s'",
         E.Field != NULL ? E.Field : "(null)");
   CHECK(E.Value == 0u, "rps lists: pic null value %u", E.Value);

   CHECK(vcodec_h264_rps_lists(&pic, NULL, &E) ==
         VCODEC_H264_REJ_PRIV_NULL, "rps lists: out null code %u", E.Code);
   CHECK(E.Field != NULL && strcmp(E.Field, "rps.lists") == 0,
         "rps lists: out null field '%s'",
         E.Field != NULL ? E.Field : "(null)");
   CHECK(E.Value == 0u, "rps lists: out null value %u", E.Value);

   CHECK(vcodec_h264_rps_write(NULL, table, sizeof(table), &E) ==
         VCODEC_H264_REJ_PIC_NULL, "rps write: pic null code %u", E.Code);
   CHECK(vcodec_h264_rps_write(&pic, NULL, sizeof(table), &E) ==
         VCODEC_H264_REJ_PRIV_NULL, "rps write: cpu null code %u", E.Code);
   CHECK(E.Field != NULL && strcmp(E.Field, "rps.cpu") == 0,
         "rps write: cpu null field '%s'",
         E.Field != NULL ? E.Field : "(null)");

   CHECK(vcodec_h264_rps_write(&pic, table, 0u, &E) ==
         VCODEC_H264_REJ_PRIV_SIZE, "rps write: size 0 code %u", E.Code);
   CHECK(E.Field != NULL && strcmp(E.Field, "rps.size") == 0,
         "rps write: size 0 field '%s'",
         E.Field != NULL ? E.Field : "(null)");
   CHECK(E.Value == 0u, "rps write: size 0 value %u", E.Value);

   CHECK(vcodec_h264_rps_write(&pic, table, VCODEC_LAYOUT_RPS_SIZE - 1u,
                               &E) == VCODEC_H264_REJ_PRIV_SIZE,
         "rps write: size 383 code %u", E.Code);
   CHECK(E.Value == VCODEC_LAYOUT_RPS_SIZE - 1u,
         "rps write: size 383 value %u", E.Value);
}

/*
 * 图像级寄存器与入口的用例。
 *
 * 期望值按 h264/reference.md 第 8 节的表手算：176×144 的 IDR 关键帧，行距 192，
 * 码流 16 字节，私有表 0x00200000、行缓冲 0x00300000、当前表面 0x10400000 与
 * colmv 0x10410000，预留区取开发板实测的 [0x200000, 0x10200000)。写表共 164 条，
 * 地址条目 51 条。表面的 FieldCoded 与 ColmvValid 都为 0，参考表全空。
 */
typedef struct EXPECT_ENTRY {
   uint16_t     Reg;
   uint16_t     Flags;
   uint32_t     Value;
} EXPECT_ENTRY;

#define ENV(reg, value) { (reg), 0u, (value) }
#define EVA(reg, value) { (reg), RKG_VID_REG_F_IOVA, (value) }

static const EXPECT_ENTRY build_idr_expected[] = {
   /* 公共段：reg008～032，内核自管的 0x028 与 0x02C 不出现。 */
   ENV(0x020, 0u), ENV(0x024, 1u), ENV(0x030, 0x182u),
   ENV(0x034, 0x01048201u), ENV(0x038, 0u), ENV(0x03C, 0u),
   ENV(0x040, 16u), ENV(0x044, 0x3FFFu), ENV(0x048, 12u),
   ENV(0x04C, 12u), ENV(0x050, 1728u), ENV(0x054, 6u),
   ENV(0x058, 0u), ENV(0x05C, 0u), ENV(0x060, 0u), ENV(0x064, 0u),
   ENV(0x068, 0x800FFFEFu), ENV(0x06C, 0u), ENV(0x070, 0u),
   ENV(0x074, 0u), ENV(0x078, 0u), ENV(0x07C, 0u),
   ENV(0x080, 0xEFFFFFu),

   /* 参数段：当前 POC 为 0，三十一个场 POC 与参考信息为 0。 */
   ENV(0x100, 0u), ENV(0x104, 0u), ENV(0x108, 0u),
   ENV(0x10C, 0u), ENV(0x110, 0u), ENV(0x114, 0u), ENV(0x118, 0u),
   ENV(0x11C, 0u), ENV(0x120, 0u), ENV(0x124, 0u), ENV(0x128, 0u),
   ENV(0x12C, 0u), ENV(0x130, 0u), ENV(0x134, 0u), ENV(0x138, 0u),
   ENV(0x13C, 0u), ENV(0x140, 0u), ENV(0x144, 0u), ENV(0x148, 0u),
   ENV(0x14C, 0u), ENV(0x150, 0u), ENV(0x154, 0u), ENV(0x158, 0u),
   ENV(0x15C, 0u), ENV(0x160, 0u), ENV(0x164, 0u), ENV(0x168, 0u),
   ENV(0x16C, 0u), ENV(0x170, 0u), ENV(0x174, 0u), ENV(0x178, 0u),
   ENV(0x17C, 0u), ENV(0x180, 0u), ENV(0x184, 0u), ENV(0x188, 0u),
   ENV(0x18C, 0u), ENV(0x190, 0u), ENV(0x194, 0u), ENV(0x198, 0u),
   ENV(0x19C, 0u), ENV(0x1A0, 0u), ENV(0x1A4, 0u), ENV(0x1A8, 0u),
   ENV(0x1AC, 0u), ENV(0x1B0, 0u), ENV(0x1B4, 0u), ENV(0x1B8, 0u),
   ENV(0x1BC, 0u), ENV(0x1C0, 0u),

   /* 地址段：码流、输出、colmv、十类行缓冲、私有表三段与参考槽。 */
   EVA(0x200, 0x10400000u), EVA(0x204, 0x10400000u),
   EVA(0x208, 0x10700000u), EVA(0x20C, 0x10710000u),
   EVA(0x210, 0x10700000u),
   EVA(0x214, 0x10601080u), EVA(0x218, 0x10601500u),
   EVA(0x21C, 0x10602940u), EVA(0x220, 0x106015C0u),
   EVA(0x224, 0x10601800u), EVA(0x228, 0x10602A00u),
   EVA(0x22C, 0x10600000u), EVA(0x230, 0x10601C80u),
   EVA(0x234, 0x10602100u), EVA(0x238, 0x10602C40u),
   ENV(0x23C, 0u), ENV(0x240, 0u), ENV(0x244, 0u), ENV(0x248, 0u),
   ENV(0x24C, 0u), ENV(0x250, 0u), ENV(0x254, 0u), ENV(0x258, 0u),
   ENV(0x25C, 0u), ENV(0x260, 0u), ENV(0x264, 0u), ENV(0x268, 0u),
   ENV(0x26C, 0u), ENV(0x270, 0u), ENV(0x274, 0u), ENV(0x278, 0u),
   ENV(0x27C, 0u), ENV(0x280, 0u),
   EVA(0x284, 0x10501000u), ENV(0x288, 0u), EVA(0x28C, 0x10505000u),
   EVA(0x290, 0x10700000u), EVA(0x294, 0x10700000u),
   EVA(0x298, 0x10700000u), EVA(0x29C, 0x10700000u),
   EVA(0x2A0, 0x10700000u), EVA(0x2A4, 0x10700000u),
   EVA(0x2A8, 0x10700000u), EVA(0x2AC, 0x10700000u),
   EVA(0x2B0, 0x10700000u), EVA(0x2B4, 0x10700000u),
   EVA(0x2B8, 0x10700000u), EVA(0x2BC, 0x10700000u),
   EVA(0x2C0, 0x10700000u), EVA(0x2C4, 0x10700000u),
   EVA(0x2C8, 0x10700000u), EVA(0x2CC, 0x10700000u),
   EVA(0x2D0, 0x10506000u),
   EVA(0x2D4, 0x10710000u), EVA(0x2D8, 0x10710000u),
   EVA(0x2DC, 0x10710000u), EVA(0x2E0, 0x10710000u),
   EVA(0x2E4, 0x10710000u), EVA(0x2E8, 0x10710000u),
   EVA(0x2EC, 0x10710000u), EVA(0x2F0, 0x10710000u),
   EVA(0x2F4, 0x10710000u), EVA(0x2F8, 0x10710000u),
   EVA(0x2FC, 0x10710000u), EVA(0x300, 0x10710000u),
   EVA(0x304, 0x10710000u), EVA(0x308, 0x10710000u),
   EVA(0x30C, 0x10710000u), EVA(0x310, 0x10710000u),
   EVA(0x314, 0x10500000u),

   /* POC 高位：没有有效参考，八个槽都填当前帧，写 3；当前图是帧，写 0。 */
   ENV(0x320, 0x33333333u), ENV(0x324, 0x33333333u),
   ENV(0x328, 0x33333333u), ENV(0x32C, 0x33333333u), ENV(0x330, 0u),

   /* 统计段：性能计数与 QoS，内核自管的 0x41C 与 0x424～0x430 不出现。 */
   ENV(0x400, 0x0Bu), ENV(0x404, 1u), ENV(0x408, 0u), ENV(0x40C, 0u),
   ENV(0x410, 0u), ENV(0x414, 0u), ENV(0x418, 0u), ENV(0x420, 0u),
   ENV(0x434, 0u), ENV(0x438, 0x311300FFu), ENV(0x43C, 0u),
   ENV(0x440, 0u), ENV(0x444, 0u), ENV(0x448, 0u), ENV(0x44C, 0u),
   ENV(0x450, 0u), ENV(0x454, 0u),
};

#undef ENV
#undef EVA

typedef struct BUILD_FIXTURE {
   DXVA_PicParams_H264     Pic;
   DXVA_Slice_H264_Short   Slices[1];
   uint8_t                 Stream[16];
   VCODEC_H264_SURFACE     Surfaces[VCODEC_H264_SURFACE_COUNT];
   uint8_t                 Priv[VCODEC_H264_PRIV_SIZE];
   VCODEC_H264_BUILD_IN    In;
} BUILD_FIXTURE;

/* 176×144 的 IDR 关键帧：地址都取预留区之外，表面 0 是当前帧。 */
static void
build_fixture (BUILD_FIXTURE *F, uint32_t Idr)
{
   VCODEC_H264_ERROR E;

   memset(F, 0, sizeof(*F));
   base_pic(&F->Pic);
   F->Pic.CurrPic.Index7Bits = 0u;
   F->Pic.CurrPic.AssociatedFlag = 0u;

   memset(F->Stream, 0, sizeof(F->Stream));
   F->Stream[0] = 0u;
   F->Stream[1] = 0u;
   F->Stream[2] = 0u;
   F->Stream[3] = 1u;
   F->Stream[4] = Idr != 0u ? 0x65u : 0x61u;

   F->Slices[0].BSNALunitDataLocation = 0u;
   F->Slices[0].SliceBytesInBuffer = 16u;
   F->Slices[0].wBadSliceChopping = 0u;

   F->Surfaces[0].LumaGpu = 0x10700000u;
   F->Surfaces[0].ColmvGpu = 0x10710000u;

   memset(&E, 0, sizeof(E));
   CHECK(vcodec_h264_priv_init(F->Priv, sizeof(F->Priv), &E) ==
         VCODEC_H264_OK, "fixture: priv init rejected (%s)",
         vcodec_h264_reason_name(E.Code));

   F->In.Pic = &F->Pic;
   F->In.Qm = NULL;
   F->In.Slices = F->Slices;
   F->In.SliceCount = 1u;
   F->In.StreamGpu = 0x10400000u;
   F->In.StreamCpu = F->Stream;
   F->In.StreamLength = 16u;
   F->In.Surfaces = F->Surfaces;
   F->In.OutputStride = 192u;    /* 176 按 64 对齐 */
   F->In.OutputHeight = 144u;
   F->In.PrivGpu = 0x10500000u;
   F->In.PrivCpu = F->Priv;
   F->In.RcbGpu = 0x10600000u;
   F->In.ResvStart = 0x200000u;
   F->In.ResvSize = 0x10000000u; /* [0x200000, 0x10200000) */
}

/* 场编码与 MBAFF 的用例：帧的宏块行数须为偶数（H.264 式 7-18），把 176×144
 * 的 9 行改为 176×160 的 10 行，输出表面的对齐高度随之取 160。 */
static void
fixture_even_rows (BUILD_FIXTURE *F)
{
   F->Pic.wFrameHeightInMbsMinus1 = 9u;
   F->In.OutputHeight = 160u;
}

static const RKG_VID_REG_ENTRY *
find_entry (const RKG_VID_SUB_PRIV *Table, uint16_t Reg)
{
   uint32_t i;

   for (i = 0u; i < Table->Count; i++) {
      if (Table->Entry[i].Reg == Reg)
         return &Table->Entry[i];
   }
   return NULL;
}

/* 把期望表里的一条改成另一组值。p 帧的期望表从 IDR 的表复制后改这几条。 */
static void
set_expected (EXPECT_ENTRY *Exp, uint32_t Count, uint16_t Reg, uint16_t Flags,
              uint32_t Value)
{
   uint32_t i;

   for (i = 0u; i < Count; i++) {
      if (Exp[i].Reg == Reg) {
         Exp[i].Flags = Flags;
         Exp[i].Value = Value;
         return;
      }
   }
   CHECK(0, "expected entry 0x%03X not found", Reg);
}

static void
build_ok (const char *Name, const VCODEC_H264_BUILD_IN *In,
          RKG_VID_SUB_PRIV *Table)
{
   VCODEC_H264_ERROR E;

   memset(&E, 0xA5, sizeof(E));
   memset(Table, 0xA5, sizeof(*Table));
   CHECK(vcodec_h264_build(In, Table, NULL, &E) == VCODEC_H264_OK,
         "%s: rejected with %s (field %s, value %u)", Name,
         vcodec_h264_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(E.Code == VCODEC_H264_OK, "%s: out code %u", Name, E.Code);
   CHECK(E.Field == NULL, "%s: out field '%s'", Name,
         E.Field != NULL ? E.Field : "(null)");
   CHECK(E.Value == 0u, "%s: out value %u", Name, E.Value);
   CHECK(E.Reg == 0u && E.SubCode == 0u, "%s: out reg 0x%X subcode %u", Name,
         E.Reg, E.SubCode);
}

static void
build_reject (const char *Name, const VCODEC_H264_BUILD_IN *In,
              uint32_t Code, const char *Field, uint32_t Value)
{
   static RKG_VID_SUB_PRIV table;
   VCODEC_H264_ERROR         E;
   uint32_t                  Got;

   memset(&E, 0, sizeof(E));
   Got = vcodec_h264_build(In, &table, NULL, &E);
   CHECK(Got == Code, "%s: code %u (%s), expected %u (%s)", Name, Got,
         vcodec_h264_reason_name(Got), Code, vcodec_h264_reason_name(Code));
   CHECK(E.Code == Code, "%s: out code %u", Name, E.Code);
   CHECK(E.Field != NULL && Field != NULL && strcmp(E.Field, Field) == 0,
         "%s: field '%s', expected '%s'", Name,
         E.Field != NULL ? E.Field : "(null)",
         Field != NULL ? Field : "(null)");
   CHECK(E.Value == Value, "%s: value %u, expected %u", Name, E.Value, Value);
}

static void
test_build_idr (void)
{
   static BUILD_FIXTURE   F;
   static RKG_VID_SUB_PRIV table;
   const RKG_VID_REG_ENTRY *E;
   VCODEC_LAYOUT           Layout;
   VCODEC_LAYOUT_ERROR     LErr;
   uint32_t                i;
   uint32_t                AddrCount = 0u;

   CHECK(sizeof(build_idr_expected) / sizeof(build_idr_expected[0]) == 164u,
         "expected table size %u",
         (uint32_t)(sizeof(build_idr_expected) /
                    sizeof(build_idr_expected[0])));

   build_fixture(&F, 1u);
   build_ok("idr", &F.In, &table);

   CHECK(table.Magic == RKG_VID_SUB_PRIV_MAGIC, "magic 0x%08X", table.Magic);
   CHECK(table.Version == RKG_VID_SUB_PRIV_VERSION, "version %u",
         table.Version);
   CHECK(table.Unit == RKG_VID_SUB_UNIT_VDPU381, "unit %u", table.Unit);
   CHECK(table.Format == RKG_VID_SUB_FMT_H264, "format %u", table.Format);
   CHECK(table.Flags == 0u, "flags %u", table.Flags);
   CHECK(table.Count == 164u, "count %u", table.Count);

   for (i = 0u; i < table.Count; i++) {
      CHECK(table.Entry[i].Reg == build_idr_expected[i].Reg,
            "entry %u reg 0x%03X, expected 0x%03X", i, table.Entry[i].Reg,
            build_idr_expected[i].Reg);
      CHECK(table.Entry[i].Flags == build_idr_expected[i].Flags,
            "entry %u reg 0x%03X flags 0x%04X, expected 0x%04X", i,
            table.Entry[i].Reg, table.Entry[i].Flags,
            build_idr_expected[i].Flags);
      CHECK(table.Entry[i].Value == build_idr_expected[i].Value,
            "entry %u reg 0x%03X value 0x%08X, expected 0x%08X", i,
            table.Entry[i].Reg, table.Entry[i].Value,
            build_idr_expected[i].Value);
      if ((table.Entry[i].Flags & RKG_VID_REG_F_IOVA) != 0u)
         AddrCount++;
      if (i != 0u)
         CHECK(table.Entry[i].Reg > table.Entry[i - 1u].Reg,
               "entry %u reg 0x%03X not ascending", i, table.Entry[i].Reg);
   }
   CHECK(AddrCount == 51u, "address entries %u, expected 51", AddrCount);

   CHECK(vcodec_layout(176u, 144u, 192u, 1u, 16u, &Layout, &LErr) ==
         VCODEC_LAYOUT_OK, "layout rejected");
   CHECK(Layout.Priv.SpsPpsOffset == 4096u, "spspps offset %u",
         Layout.Priv.SpsPpsOffset);
   CHECK(Layout.Priv.RpsOffset == 20480u, "rps offset %u",
         Layout.Priv.RpsOffset);
   CHECK(Layout.Priv.ScalingOffset == 24576u, "scaling offset %u",
         Layout.Priv.ScalingOffset);

   /* 五段都能找到：公共 23、参数 49、地址 70、POC 高位 5、统计 17。 */
   {
      uint32_t Common = 0u, Param = 0u, Addr = 0u, Poc = 0u, Stat = 0u;

      for (i = 0u; i < table.Count; i++) {
         uint32_t Reg = table.Entry[i].Reg;

         if (Reg >= VDPU381_SEG_COMMON_BASE && Reg <= VDPU381_SEG_COMMON_END)
            Common++;
         else if (Reg >= VDPU381_SEG_PARAM_BASE && Reg <= VDPU381_SEG_PARAM_END)
            Param++;
         else if (Reg >= VDPU381_SEG_ADDR_BASE && Reg <= VDPU381_SEG_ADDR_END)
            Addr++;
         else if (Reg >= VDPU381_SEG_POC_HIGH_BASE &&
                  Reg <= VDPU381_SEG_POC_HIGH_END)
            Poc++;
         else if (Reg >= VDPU381_SEG_STAT_BASE && Reg <= VDPU381_SEG_STAT_END)
            Stat++;
      }
      CHECK(Common == 23u, "common %u", Common);
      CHECK(Param == 49u, "param %u", Param);
      CHECK(Addr == 70u, "addr %u", Addr);
      CHECK(Poc == 5u, "poc high %u", Poc);
      CHECK(Stat == 17u, "stat %u", Stat);
   }

   /* 内核自管的偏移不出现。 */
   CHECK(find_entry(&table, 0x028u) == NULL, "reg028 present");
   CHECK(find_entry(&table, 0x02Cu) == NULL, "reg02C present");
   CHECK(find_entry(&table, 0x380u) == NULL, "reg380 present");
   CHECK(find_entry(&table, 0x41Cu) == NULL, "reg41C present");
   CHECK(find_entry(&table, 0x424u) == NULL, "reg424 present");
   CHECK(find_entry(&table, 0x428u) == NULL, "reg428 present");
   CHECK(find_entry(&table, 0x42Cu) == NULL, "reg42C present");
   CHECK(find_entry(&table, 0x430u) == NULL, "reg430 present");

   /* 三字节起始码的有效 IDR：与四字节起始码的判定相同。 */
   build_fixture(&F, 1u);
   F.Stream[0] = 0u;
   F.Stream[1] = 0u;
   F.Stream[2] = 1u;
   F.Stream[3] = 0x65u;
   build_ok("idr 3-byte start code", &F.In, &table);
   E = find_entry(&table, 0x034u);
   CHECK(E != NULL && E->Value == 0x01048201u,
         "idr 3-byte start code reg013 0x%08X",
         E != NULL ? E->Value : 0u);
}

static void
test_build_p_refs (void)
{
   static BUILD_FIXTURE   F;
   static RKG_VID_SUB_PRIV table;
   const RKG_VID_REG_ENTRY *E;
   uint32_t                i;

   build_fixture(&F, 0u);
   F.Pic.IntraPicFlag = 0u;
   F.Pic.CurrPic.Index7Bits = 2u;
   F.Pic.RefFrameList[0].bPicEntry = 0x00u;
   F.Pic.RefFrameList[1].bPicEntry = 0x01u;
   F.Pic.UsedForReferenceFlags = (1u << 0u) | (1u << 3u);

   F.Surfaces[0].LumaGpu = 0x10500000u;
   F.Surfaces[0].ColmvGpu = 0x10510000u;
   F.Surfaces[0].ColmvValid = 1u;
   F.Surfaces[1].LumaGpu = 0x10600000u;
   F.Surfaces[1].ColmvGpu = 0x10610000u;
   F.Surfaces[1].FieldCoded = 1u;
   F.Surfaces[1].ColmvValid = 1u;
   F.Surfaces[2].LumaGpu = 0x10700000u;
   F.Surfaces[2].ColmvGpu = 0x10710000u;

   build_ok("p refs", &F.In, &table);

   CHECK(table.Count == 164u, "p refs count %u", table.Count);

   /* 从 IDR 的期望表复制，再按这一帧的输入改：不是 IDR、参考信息、参考地址
    * 与 POC 高位。其余各条与 IDR 相同，逐条核对手算值。 */
   {
      static EXPECT_ENTRY expected[sizeof(build_idr_expected) /
                                   sizeof(build_idr_expected[0])];
      uint32_t            Count = (uint32_t)(sizeof(expected) /
                                             sizeof(expected[0]));
      uint32_t            i;

      memcpy(expected, build_idr_expected, sizeof(expected));
      set_expected(expected, Count, 0x034u, 0u, 0x00048201u);
      set_expected(expected, Count, 0x18Cu, 0u, 0x00000D0Au);
      for (i = 1u; i < 4u; i++)
         set_expected(expected, Count, (uint16_t)(0x18Cu + 4u * i), 0u, 0u);
      set_expected(expected, Count, 0x290u, RKG_VID_REG_F_IOVA,
                   0x10500000u);
      for (i = 1u; i < 16u; i++)
         set_expected(expected, Count, (uint16_t)(0x290u + 4u * i),
                      RKG_VID_REG_F_IOVA, 0x10600000u);
      set_expected(expected, Count, 0x2D4u, RKG_VID_REG_F_IOVA,
                   0x10510000u);
      for (i = 1u; i < 16u; i++)
         set_expected(expected, Count, (uint16_t)(0x2D4u + 4u * i),
                      RKG_VID_REG_F_IOVA, 0x10610000u);
      for (i = 0u; i < 4u; i++)
         set_expected(expected, Count, (uint16_t)(0x320u + 4u * i), 0u, 0u);

      for (i = 0u; i < table.Count; i++) {
         CHECK(table.Entry[i].Reg == expected[i].Reg,
               "p entry %u reg 0x%03X, expected 0x%03X", i,
               table.Entry[i].Reg, expected[i].Reg);
         CHECK(table.Entry[i].Flags == expected[i].Flags,
               "p entry %u reg 0x%03X flags 0x%04X, expected 0x%04X", i,
               table.Entry[i].Reg, table.Entry[i].Flags,
               expected[i].Flags);
         CHECK(table.Entry[i].Value == expected[i].Value,
               "p entry %u reg 0x%03X value 0x%08X, expected 0x%08X", i,
               table.Entry[i].Reg, table.Entry[i].Value,
               expected[i].Value);
      }
   }

   E = find_entry(&table, 0x208u);
   CHECK(E != NULL && E->Value == 0x10700000u,
         "current luma 0x%08X", E != NULL ? E->Value : 0u);
   E = find_entry(&table, 0x20Cu);
   CHECK(E != NULL && E->Value == 0x10710000u,
         "current colmv 0x%08X", E != NULL ? E->Value : 0u);

   /* 参考信息：槽 0 的顶场使用、colmv 有效；槽 1 是场编码、底场使用、colmv
    * 有效；槽 2 起是空槽，8 位全 0（不描述最近的有效参考）。 */
   E = find_entry(&table, 0x18Cu);
   CHECK(E != NULL && E->Value == 0x00000D0Au, "ref info reg99 0x%08X",
         E != NULL ? E->Value : 0u);
   for (i = 1u; i < 4u; i++) {
      E = find_entry(&table, (uint16_t)(0x18Cu + 4u * i));
      CHECK(E != NULL && E->Value == 0u,
            "ref info reg%u 0x%08X", 99u + i, E != NULL ? E->Value : 0u);
   }

   /* 参考帧地址：槽 0 用表面 0，槽 1 起用表面 1（空槽填最近的有效参考）；colmv
    * 同理。 */
   E = find_entry(&table, 0x290u);
   CHECK(E != NULL && E->Value == 0x10500000u, "ref0 luma 0x%08X",
         E != NULL ? E->Value : 0u);
   for (i = 1u; i < 16u; i++) {
      E = find_entry(&table, (uint16_t)(0x290u + 4u * i));
      CHECK(E != NULL && E->Value == 0x10600000u, "ref%u luma 0x%08X", i,
            E != NULL ? E->Value : 0u);
   }
   E = find_entry(&table, 0x2D4u);
   CHECK(E != NULL && E->Value == 0x10510000u, "ref0 colmv 0x%08X",
         E != NULL ? E->Value : 0u);
   for (i = 1u; i < 16u; i++) {
      E = find_entry(&table, (uint16_t)(0x2D4u + 4u * i));
      CHECK(E != NULL && E->Value == 0x10610000u, "ref%u colmv 0x%08X", i,
            E != NULL ? E->Value : 0u);
   }

   /* 没有槽位被替换成当前帧，POC 高位全 0；不是 IDR。 */
   for (i = 0u; i < 4u; i++) {
      E = find_entry(&table, (uint16_t)(0x320u + 4u * i));
      CHECK(E != NULL && E->Value == 0u, "poc high %u 0x%08X", i,
            E != NULL ? E->Value : 0u);
   }
   E = find_entry(&table, 0x034u);
   CHECK(E != NULL && E->Value == 0x00048201u, "reg013 0x%08X",
         E != NULL ? E->Value : 0u);
}

static void
test_build_field (void)
{
   static BUILD_FIXTURE   F;
   static RKG_VID_SUB_PRIV table;
   const RKG_VID_REG_ENTRY *E;
   uint32_t                i;

   /* 顶场：一个按场编码、只标顶场使用的参考，colmv 有效。 */
   build_fixture(&F, 1u);
   F.Pic.field_pic_flag = 1u;
   F.Pic.CurrPic.AssociatedFlag = 0u;
   F.Pic.CurrFieldOrderCnt[0] = 10;
   F.Pic.CurrFieldOrderCnt[1] = 11;
   F.Pic.RefFrameList[0].bPicEntry = 1u;
   F.Pic.FrameNumList[0] = 1u;
   F.Pic.FieldOrderCntList[0][0] = 8;
   F.Pic.FieldOrderCntList[0][1] = 9;
   F.Pic.UsedForReferenceFlags = 1u;   /* 只顶场 */
   F.Surfaces[1].LumaGpu = 0x10800000u;
   F.Surfaces[1].ColmvGpu = 0x10810000u;
   F.Surfaces[1].FieldCoded = 1u;
   F.Surfaces[1].ColmvValid = 1u;

   build_ok("field top", &F.In, &table);

   E = find_entry(&table, 0x104u);
   CHECK(E != NULL && E->Value == 10u, "top poc %u",
         E != NULL ? E->Value : 0u);
   E = find_entry(&table, 0x108u);
   CHECK(E != NULL && E->Value == 11u, "bottom poc %u",
         E != NULL ? E->Value : 0u);

   /* 三十二个参考位按场排：顶场位 0、底场位 1，四个寄存器都是 0x10101010。 */
   for (i = 0u; i < 4u; i++) {
      E = find_entry(&table, (uint16_t)(0x320u + 4u * i));
      CHECK(E != NULL && E->Value == 0x10101010u, "field poc high %u 0x%08X",
            i, E != NULL ? E->Value : 0u);
   }
   E = find_entry(&table, 0x330u);
   CHECK(E != NULL && E->Value == 0u, "top field current poc high %u",
         E != NULL ? E->Value : 0u);

   /* 参考信息：按场编码、顶场使用、colmv 有效，空槽全 0。 */
   E = find_entry(&table, 0x18Cu);
   CHECK(E != NULL && E->Value == 0x0000000Bu, "field ref info 0x%08X",
         E != NULL ? E->Value : 0u);
   E = find_entry(&table, 0x290u);
   CHECK(E != NULL && E->Value == 0x10800000u, "field ref0 0x%08X",
         E != NULL ? E->Value : 0u);
   E = find_entry(&table, 0x2D4u);
   CHECK(E != NULL && E->Value == 0x10810000u, "field ref0 colmv 0x%08X",
         E != NULL ? E->Value : 0u);

   /* 底场：POC 高位的参考位仍是 0x10101010，当前图的位是 1。 */
   F.Pic.CurrPic.AssociatedFlag = 1u;
   build_ok("field bottom", &F.In, &table);

   for (i = 0u; i < 4u; i++) {
      E = find_entry(&table, (uint16_t)(0x320u + 4u * i));
      CHECK(E != NULL && E->Value == 0x10101010u,
            "field bottom poc high %u 0x%08X", i,
            E != NULL ? E->Value : 0u);
   }
   E = find_entry(&table, 0x330u);
   CHECK(E != NULL && E->Value == 1u, "bottom field current poc high %u",
         E != NULL ? E->Value : 0u);
}

static void
test_build_mbaff (void)
{
   static BUILD_FIXTURE   F;
   static RKG_VID_SUB_PRIV table;
   const RKG_VID_REG_ENTRY *E;
   uint32_t                i;

   /* MBAFF：帧图（field_pic_flag 为 0）、frame_mbs_only_flag 为 0。帧的宏块行数
    * 须为偶数，用 176×160。 */
   build_fixture(&F, 1u);
   fixture_even_rows(&F);
   F.Pic.frame_mbs_only_flag = 0u;
   F.Pic.MbaffFrameFlag = 1u;

   build_ok("mbaff", &F.In, &table);

   /* SPS 格（私有表偏移 4096）的高度是 map unit 数 5，不是帧的 10 行。 */
   CHECK(cell_bits(F.Priv + 4096u, 50u, 12u) == 5u, "mbaff sps height %u",
         cell_bits(F.Priv + 4096u, 50u, 12u));

   /* colmv 压缩关闭：reg012 的 bit1 为 0，其余两位仍为 1。 */
   E = find_entry(&table, 0x030u);
   CHECK(E != NULL && E->Value == 0x00000180u, "mbaff reg012 0x%08X",
         E != NULL ? E->Value : 0u);

   /* MBAFF 是帧图：参考表全空时槽位都填当前帧，当前图的位写 0。 */
   for (i = 0u; i < 4u; i++) {
      E = find_entry(&table, (uint16_t)(0x320u + 4u * i));
      CHECK(E != NULL && E->Value == 0x33333333u, "mbaff poc high %u 0x%08X",
            i, E != NULL ? E->Value : 0u);
   }
   E = find_entry(&table, 0x330u);
   CHECK(E != NULL && E->Value == 0u, "mbaff current poc high %u",
         E != NULL ? E->Value : 0u);
}

/*
 * field_pic_flag 与 MbaffFrameFlag 的四种组合。实现只按 field_pic_flag 分派
 * POC 高位的排法；MbaffFrameFlag 只写进 SPS/PPS 格的 mbaff 位，不改变 POC
 * 高位。field_pic_flag 为 1 且 MbaffFrameFlag 为 1 在标准里不出现，本模块
 * 接受该组合，按场图处理。四种组合都用参考表全空的 IDR、当前图是顶场。
 */
static void
test_build_field_mbaff (void)
{
   static BUILD_FIXTURE   F;
   static RKG_VID_SUB_PRIV table;
   const RKG_VID_REG_ENTRY *E;
   static const struct {
      uint32_t    Field;
      uint32_t    Mbaff;
      uint32_t    FrameMbsOnly;
      uint32_t    PocHigh;
      uint32_t    Current;
      const char *Name;
   } Cases[] = {
      { 0u, 0u, 1u, 0x33333333u, 0u, "frame" },
      { 0u, 1u, 0u, 0x33333333u, 0u, "frame mbaff" },
      { 1u, 0u, 0u, 0x10101010u, 0u, "field" },
      { 1u, 1u, 0u, 0x10101010u, 0u, "field mbaff" },
   };
   uint32_t c, i;

   for (c = 0u; c < sizeof(Cases) / sizeof(Cases[0]); c++) {
      /* 场图与 MBAFF 都要求 frame_mbs_only_flag 为 0，帧的宏块行数为偶数。 */
      build_fixture(&F, 1u);
      fixture_even_rows(&F);
      F.Pic.field_pic_flag = Cases[c].Field;
      F.Pic.MbaffFrameFlag = Cases[c].Mbaff;
      F.Pic.frame_mbs_only_flag = Cases[c].FrameMbsOnly;
      F.Pic.CurrPic.AssociatedFlag = 0u;

      build_ok(Cases[c].Name, &F.In, &table);

      for (i = 0u; i < 4u; i++) {
         E = find_entry(&table, (uint16_t)(0x320u + 4u * i));
         CHECK(E != NULL && E->Value == Cases[c].PocHigh,
               "%s poc high %u 0x%08X", Cases[c].Name, i,
               E != NULL ? E->Value : 0u);
      }
      E = find_entry(&table, 0x330u);
      CHECK(E != NULL && E->Value == Cases[c].Current,
            "%s current poc high %u", Cases[c].Name,
            E != NULL ? E->Value : 0u);
   }
}

static void
test_build_timeout (void)
{
   static BUILD_FIXTURE   F;
   static RKG_VID_SUB_PRIV table;
   const RKG_VID_REG_ENTRY *E;

   /* 1080P 以下：1280×720。 */
   build_fixture(&F, 1u);
   F.Pic.wFrameWidthInMbsMinus1 = 79u;
   F.Pic.wFrameHeightInMbsMinus1 = 44u;
   F.In.OutputStride = 1280u;
   F.In.OutputHeight = 720u;
   build_ok("timeout 720p", &F.In, &table);
   E = find_entry(&table, 0x080u);
   CHECK(E != NULL && E->Value == 0xEFFFFFu, "720p timeout 0x%08X",
         E != NULL ? E->Value : 0u);

   /* 1080p：SPS 高 1088（宏块对齐），1920×1088 恰等于 1080P 档的上界，按主线
    * 的"小于"落到 4K 档。 */
   build_fixture(&F, 1u);
   F.Pic.wFrameWidthInMbsMinus1 = 119u;
   F.Pic.wFrameHeightInMbsMinus1 = 67u;
   F.In.OutputStride = 1920u;
   F.In.OutputHeight = 1088u;
   build_ok("timeout 1080p", &F.In, &table);
   E = find_entry(&table, 0x080u);
   CHECK(E != NULL && E->Value == 0x2CFFFFFu, "1080p timeout 0x%08X",
         E != NULL ? E->Value : 0u);

   /* 1920×1072：比 1080P 档的上界少一个宏块行，留在 1080P 档。 */
   build_fixture(&F, 1u);
   F.Pic.wFrameWidthInMbsMinus1 = 119u;
   F.Pic.wFrameHeightInMbsMinus1 = 66u;
   F.In.OutputStride = 1920u;
   F.In.OutputHeight = 1072u;
   build_ok("timeout 1920x1072", &F.In, &table);
   E = find_entry(&table, 0x080u);
   CHECK(E != NULL && E->Value == 0xEFFFFFu, "1920x1072 timeout 0x%08X",
         E != NULL ? E->Value : 0u);

   /* 1904×1088：宽按 64 对齐为 1920，与主线的解码格式尺寸相同，按 1920×1088
    * 判，落在 4K 档；只按宏块对齐时是 1904×1088，会落在 1080P 档。 */
   build_fixture(&F, 1u);
   F.Pic.wFrameWidthInMbsMinus1 = 118u;
   F.Pic.wFrameHeightInMbsMinus1 = 67u;
   F.In.OutputStride = 1920u;
   F.In.OutputHeight = 1088u;
   build_ok("timeout 1904x1088", &F.In, &table);
   E = find_entry(&table, 0x080u);
   CHECK(E != NULL && E->Value == 0x2CFFFFFu, "1904x1088 timeout 0x%08X",
         E != NULL ? E->Value : 0u);

   /* 4K 以下：2560×1440。 */
   build_fixture(&F, 1u);
   F.Pic.wFrameWidthInMbsMinus1 = 159u;
   F.Pic.wFrameHeightInMbsMinus1 = 89u;
   F.In.OutputStride = 2560u;
   F.In.OutputHeight = 1440u;
   build_ok("timeout 1440p", &F.In, &table);
   E = find_entry(&table, 0x080u);
   CHECK(E != NULL && E->Value == 0x2CFFFFFu, "1440p timeout 0x%08X",
         E != NULL ? E->Value : 0u);

   /* 故障用例覆盖成 1。 */
   build_fixture(&F, 1u);
   F.In.TimeoutThreshold = 1u;
   build_ok("timeout override", &F.In, &table);
   E = find_entry(&table, 0x080u);
   CHECK(E != NULL && E->Value == 1u, "override timeout 0x%08X",
         E != NULL ? E->Value : 0u);
}

static void
test_build_private (void)
{
   static BUILD_FIXTURE   F;
   static RKG_VID_SUB_PRIV table;
   static uint8_t         direct[VCODEC_H264_PRIV_SIZE];
   static uint8_t         cabac[VCODEC_LAYOUT_CABAC_SIZE];
   VCODEC_LAYOUT           Layout;
   VCODEC_LAYOUT_ERROR     LErr;
   VCODEC_H264_ERROR       E;
   uint32_t                Enable = 0u;
   uint32_t                i;

   build_fixture(&F, 1u);
   memcpy(cabac, F.Priv, sizeof(cabac));

   memset(direct, 0, sizeof(direct));
   memset(&E, 0, sizeof(E));
   CHECK(vcodec_layout(176u, 144u, 192u, 1u, 16u, &Layout, &LErr) ==
         VCODEC_LAYOUT_OK, "layout rejected");
   CHECK(vcodec_h264_scaling_write(NULL, direct + Layout.Priv.ScalingOffset,
                                   Layout.Priv.ScalingSize, &Enable, &E) ==
         VCODEC_H264_OK, "direct scaling rejected");
   CHECK(vcodec_h264_spspps_write(&F.Pic, direct + Layout.Priv.SpsPpsOffset,
                                  Layout.Priv.SpsPpsSize,
                                  F.In.PrivGpu + Layout.Priv.ScalingOffset,
                                  Enable, &E) == VCODEC_H264_OK,
         "direct spspps rejected");
   CHECK(vcodec_h264_rps_write(&F.Pic, direct + Layout.Priv.RpsOffset,
                               Layout.Priv.RpsSize, &E) == VCODEC_H264_OK,
         "direct rps rejected");

   build_ok("private", &F.In, &table);

   for (i = 0u; i < VCODEC_LAYOUT_CABAC_SIZE; i++) {
      CHECK(F.Priv[i] == cabac[i], "cabac byte %u 0x%02X, expected 0x%02X",
            i, F.Priv[i], cabac[i]);
   }
   for (i = 0u; i < VCODEC_LAYOUT_SPSPPS_SIZE; i++) {
      CHECK(F.Priv[Layout.Priv.SpsPpsOffset + i] ==
            direct[Layout.Priv.SpsPpsOffset + i],
            "spspps byte %u 0x%02X, expected 0x%02X", i,
            F.Priv[Layout.Priv.SpsPpsOffset + i],
            direct[Layout.Priv.SpsPpsOffset + i]);
   }
   for (i = 0u; i < VCODEC_LAYOUT_RPS_SIZE; i++) {
      CHECK(F.Priv[Layout.Priv.RpsOffset + i] ==
            direct[Layout.Priv.RpsOffset + i],
            "rps byte %u 0x%02X, expected 0x%02X", i,
            F.Priv[Layout.Priv.RpsOffset + i],
            direct[Layout.Priv.RpsOffset + i]);
   }
   for (i = 0u; i < VCODEC_LAYOUT_SCALING_SIZE; i++) {
      CHECK(F.Priv[Layout.Priv.ScalingOffset + i] ==
            direct[Layout.Priv.ScalingOffset + i],
            "scaling byte %u 0x%02X, expected 0x%02X", i,
            F.Priv[Layout.Priv.ScalingOffset + i],
            direct[Layout.Priv.ScalingOffset + i]);
   }
}

static void
test_build_reject (void)
{
   static BUILD_FIXTURE   F;
   static RKG_VID_SUB_PRIV wt;
   const RKG_VID_REG_ENTRY *E;
   uint32_t                i;
   VCODEC_H264_BUILD_IN    In;

   build_fixture(&F, 1u);

   build_reject("input null", NULL, VCODEC_H264_REJ_INPUT_NULL, "in", 0u);

   In = F.In;
   In.Pic = NULL;
   build_reject("pic null", &In, VCODEC_H264_REJ_PIC_NULL, "pic", 0u);

   In = F.In;
   In.PrivCpu = NULL;
   build_reject("priv cpu null", &In, VCODEC_H264_REJ_PRIV_NULL, "priv.cpu",
                0u);

   In = F.In;
   In.Surfaces = NULL;
   build_reject("surfaces null", &In, VCODEC_H264_REJ_SURFACE_NULL, "surfaces",
                0u);

   In = F.In;
   In.Slices = NULL;
   build_reject("slices null", &In, VCODEC_H264_REJ_SLICE_NULL, "slices", 0u);

   In = F.In;
   In.SliceCount = 0u;
   build_reject("slice count 0", &In, VCODEC_H264_REJ_SLICE_NULL, "slices",
                0u);

   In = F.In;
   In.StreamCpu = NULL;
   build_reject("stream null", &In, VCODEC_H264_REJ_STREAM_NULL, "stream.cpu",
                0u);

   In = F.In;
   In.OutputStride = 200u;
   build_reject("stride 200", &In, VCODEC_H264_REJ_STRIDE, "output.stride",
                200u);

   In = F.In;
   In.OutputHeight = 100u;
   build_reject("height 100", &In, VCODEC_H264_REJ_HEIGHT, "output.height",
                100u);

   /* 输出表面偏小：行距 176 是 16 的倍数，但小于 align(176, 64) = 192；
    * 对齐高度 128 是 16 的倍数，但小于编码高度 144。 */
   In = F.In;
   In.OutputStride = 176u;
   build_reject("stride 176", &In, VCODEC_H264_REJ_STRIDE, "output.stride",
                176u);

   In = F.In;
   In.OutputHeight = 128u;
   build_reject("height 128", &In, VCODEC_H264_REJ_HEIGHT, "output.height",
                128u);

   /* 行距 16 × 0x10000：reg018 的 16 位字段装不下 0x10000，输出表面的核对
    * 拒绝。行距与对齐高度为 0 时按"偏小"拒绝，原因码相同。 */
   In = F.In;
   In.OutputStride = 16u * 0x10000u;
   build_reject("stride 16x0x10000", &In, VCODEC_H264_REJ_STRIDE,
                "output.stride", 16u * 0x10000u);

   In = F.In;
   In.OutputStride = 0u;
   build_reject("stride 0", &In, VCODEC_H264_REJ_STRIDE, "output.stride", 0u);

   In = F.In;
   In.OutputHeight = 0u;
   build_reject("height 0", &In, VCODEC_H264_REJ_HEIGHT, "output.height", 0u);

   for (i = 1u; i <= 3u; i++) {
      In = F.In;
      F.Slices[0].wBadSliceChopping = (USHORT)i;
      build_reject("slice chopping", &In, VCODEC_H264_REJ_SLICE_CHOP,
                   "wBadSliceChopping", i);
   }
   F.Slices[0].wBadSliceChopping = 0u;

   In = F.In;
   F.Slices[0].BSNALunitDataLocation = 16u;
   build_reject("slice outside", &In, VCODEC_H264_REJ_STREAM_RANGE,
                "slice[0].BSNALunitDataLocation", 16u);

   In = F.In;
   F.Slices[0].BSNALunitDataLocation = 13u;
   F.Stream[13] = 0u;
   F.Stream[14] = 0u;
   F.Stream[15] = 1u;
   build_reject("nal header outside", &In, VCODEC_H264_REJ_STREAM_RANGE,
                "slice[0].BSNALunitDataLocation", 13u);

   build_fixture(&F, 1u);
   In = F.In;
   F.Pic.wFrameWidthInMbsMinus1 = 0u;
   build_reject("width 16", &In, VCODEC_H264_REJ_LAYOUT, "width", 16u);

   build_fixture(&F, 1u);
   In = F.In;
   F.Pic.chroma_format_idc = 2u;
   build_reject("chroma 2", &In, VCODEC_H264_REJ_CHROMA, "chroma_format_idc",
                2u);

   /* 单色（4:0:0）：寄存器与 4:2:0 相同（硬件只写亮度，色度平面不动），写表通过，
    * reg018～020 取同一条行距。SPS 格的色度字段见 test_spspps 的 mono 一项。 */
   build_fixture(&F, 1u);
   In = F.In;
   F.Pic.chroma_format_idc = 0u;
   build_ok("mono", &In, &wt);
   E = find_entry(&wt, VDPU381_REG_Y_HOR_STRIDE);
   CHECK(E != NULL && E->Value == F.In.OutputStride / 16u,
         "mono: reg018 %u, expected %u", E != NULL ? E->Value : 0u,
         F.In.OutputStride / 16u);

   /* 10 位（4:2:0）：亮度一行是紧凑 10 位的 ceil(176 × 10 / 8) = 220 字节，行距须
    * 不小于 align(220, 64) = 256，仍是 16 的倍数。 */
   build_fixture(&F, 1u);
   In = F.In;
   F.Pic.bit_depth_luma_minus8 = 2u;
   F.Pic.bit_depth_chroma_minus8 = 2u;
   In.OutputStride = 256u;
   build_ok("10 bit", &In, &wt);
   E = find_entry(&wt, VDPU381_REG_Y_HOR_STRIDE);
   CHECK(E != NULL && E->Value == 16u, "10 bit: reg018 %u, expected 16",
         E != NULL ? E->Value : 0u);

   /* 10 位码流配 8 位表面（行距 192 = 编码宽的对齐值）：小于紧凑 10 位的一行，
    * 拒绝，免得单元按 220 字节写行时越过表面。 */
   build_fixture(&F, 1u);
   In = F.In;
   F.Pic.bit_depth_luma_minus8 = 2u;
   F.Pic.bit_depth_chroma_minus8 = 2u;
   build_reject("10 bit on 8 bit surface", &In, VCODEC_H264_REJ_STRIDE,
                "output.stride", 192u);

   build_fixture(&F, 1u);
   In = F.In;
   F.Pic.ContinuationFlag = 0u;
   build_reject("continuation", &In, VCODEC_H264_REJ_CONTINUATION,
                "ContinuationFlag", 0u);

   /* 场编码而帧的宏块行数为奇数（9 行）。 */
   build_fixture(&F, 1u);
   In = F.In;
   F.Pic.frame_mbs_only_flag = 0u;
   build_reject("field odd rows", &In, VCODEC_H264_REJ_FIELD_HEIGHT,
                "wFrameHeightInMbsMinus1", 8u);

   /* 本地核对：当前表面落在开发板实测的预留区之内，出表前被拒。 */
   build_fixture(&F, 1u);
   In = F.In;
   F.Surfaces[0].LumaGpu = 0x00800000u;
   build_reject("local check", &In, VCODEC_H264_REJ_WTAB, "entry.value",
                0x00800000u);
   {
      static RKG_VID_SUB_PRIV table;
      VCODEC_H264_ERROR       E;

      /* 出参带核对层的偏移与原因码：第一条落在预留区的是 reg130（输出表面）。 */
      memset(&E, 0, sizeof(E));
      (void)vcodec_h264_build(&In, &table, NULL, &E);
      CHECK(E.Reg == VDPU381_REG_DECOUT_BASE, "local check: reg 0x%X", E.Reg);
      CHECK(E.SubCode == VCODEC_WTAB_REJ_IOVA_RESV, "local check: subcode %u",
            E.SubCode);
   }
}

/*
 * 码流里片表之外的片。两帧拼在一起的 32 字节缓冲：IDR 片在 0（四字节起始码，NAL
 * 头 0x65），P 片在 16（NAL 头 0x41），片里没有 00 00 01。片表只给其中一帧时，另一帧
 * 的起始码在覆盖范围之外，入口拒绝，Value 是那个 00 00 01 的偏移（四字节起始码的
 * 第二个字节）。按 MPP 的做法只放这一帧的片（每片 00 00 01 开头、首尾相接、末尾补
 * 零）与片前的参数集、AUD 都通过。
 */
static void
test_build_stream_extra (void)
{
   static BUILD_FIXTURE    F;
   static RKG_VID_SUB_PRIV table;
   static const uint8_t    two_pictures[32] = {
      0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0x21,
      0xA0, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x80,
      0x00, 0x00, 0x00, 0x01, 0x41, 0x9A, 0x02, 0x04,
      0x08, 0x10, 0x20, 0x40, 0x7F, 0x3E, 0x1D, 0x80,
   };
   /* AUD（类型 9）、SPS（7）、PPS（8）之后是本帧唯一的片，末尾补零到 32 字节。 */
   static const uint8_t    params_first[32] = {
      0x00, 0x00, 0x00, 0x01, 0x09, 0xF0,
      0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0x00, 0x1E,
      0x00, 0x00, 0x00, 0x01, 0x68, 0xCE, 0x3C, 0x80,
      0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0x21, 0x80,
      0x00, 0x00,
   };
   /* 同一帧的两个片按 MPP 的做法首尾相接：00 00 01 开头，末尾补零到 16 字节的倍数。 */
   static const uint8_t    packed_two[32] = {
      0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0x21, 0x80,
      0x00, 0x00, 0x01, 0x65, 0xB8, 0x41, 0x0A, 0x80,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   };
   DXVA_Slice_H264_Short   Slices[2];
   VCODEC_H264_BUILD_IN    In;
   const RKG_VID_REG_ENTRY *E;

   build_fixture(&F, 1u);
   memset(Slices, 0, sizeof(Slices));

   /* 片表给第二帧（P）：第一帧的起始码在覆盖范围之前。 */
   In = F.In;
   In.StreamCpu = two_pictures;
   In.StreamLength = sizeof(two_pictures);
   In.Slices = Slices;
   In.SliceCount = 1u;
   Slices[0].BSNALunitDataLocation = 16u;
   Slices[0].SliceBytesInBuffer = 16u;
   build_reject("extra slice before", &In, VCODEC_H264_REJ_STREAM_EXTRA,
                "stream.extra_slice", 1u);

   /* 片表给第一帧（IDR）：第二帧的起始码在覆盖范围之后。 */
   Slices[0].BSNALunitDataLocation = 0u;
   Slices[0].SliceBytesInBuffer = 16u;
   build_reject("extra slice after", &In, VCODEC_H264_REJ_STREAM_EXTRA,
                "stream.extra_slice", 17u);

   /* SliceBytesInBuffer 为 0：覆盖范围按起始码与 NAL 头算，第二帧仍被查出。 */
   Slices[0].SliceBytesInBuffer = 0u;
   build_reject("extra slice after, slice bytes 0", &In,
                VCODEC_H264_REJ_STREAM_EXTRA, "stream.extra_slice", 17u);

   /* 片表两帧都给：覆盖整个缓冲，不拒绝（第二帧的片虽然不属于本帧，入口只查覆盖
    * 范围之外）。 */
   In.SliceCount = 2u;
   Slices[0].SliceBytesInBuffer = 16u;
   Slices[1].BSNALunitDataLocation = 16u;
   Slices[1].SliceBytesInBuffer = 16u;
   build_ok("both pictures listed", &In, &table);

   /* 片前的 AUD、SPS、PPS 不是片，通过；IDR 位取自片的 NAL 头。 */
   In.StreamCpu = params_first;
   In.StreamLength = sizeof(params_first);
   In.SliceCount = 1u;
   Slices[0].BSNALunitDataLocation = 22u;
   Slices[0].SliceBytesInBuffer = 8u;
   build_ok("parameter sets before the slice", &In, &table);
   E = find_entry(&table, 0x034u);
   CHECK(E != NULL && E->Value == 0x01048201u,
         "parameter sets before the slice: reg013 0x%08X",
         E != NULL ? E->Value : 0u);

   /* MPP 排法的两个片：通过，reg016 是码流长度按 16 对齐。 */
   In.StreamCpu = packed_two;
   In.StreamLength = 16u;
   In.SliceCount = 2u;
   Slices[0].BSNALunitDataLocation = 0u;
   Slices[0].SliceBytesInBuffer = 8u;
   Slices[1].BSNALunitDataLocation = 8u;
   Slices[1].SliceBytesInBuffer = 8u;
   build_ok("two slices packed", &In, &table);
   E = find_entry(&table, 0x040u);
   CHECK(E != NULL && E->Value == 16u, "two slices packed: reg016 %u",
         E != NULL ? E->Value : 0u);
}

/* 写表里 Reg 一条的值；没有这一条时记一次失败并返回 0xFFFFFFFF。 */
static uint32_t
entry_value (const char *Name, const RKG_VID_SUB_PRIV *Table, uint16_t Reg)
{
   const RKG_VID_REG_ENTRY *E = find_entry(Table, Reg);

   CHECK(E != NULL, "%s: reg 0x%03X missing", Name, Reg);
   return E != NULL ? E->Value : 0xFFFFFFFFu;
}

/*
 * 错误参考与 reg021。期望按 MPP hal_h264d_vdpu34x.c 的参考循环手算：在有效参考里
 * 取 FrameNumList 小于当前 frame_num、且大于已选值（从 0 起）的一项作 reg132；
 * 选中且 weighted_pred_flag 为 0 时 error_intra_mode 清 0，reg021 为 0x4（去块位），
 * 否则为 0x6。本库不取 non-existing 帧（没有解码内容）。
 *
 * P 帧：当前 frame_num 5、表面 3。参考槽 0 是表面 0（frame_num 2），槽 1 是表面 1
 * （3），槽 2 是表面 2（7，大于当前，回绕前的旧帧），槽 3 是表面 4（4，标为
 * non-existing）。小于 5 的最大者是槽 3 的 4，但它是 non-existing 帧，于是选槽 1
 * 的表面 1。去掉 non-existing 标志后选表面 4。
 */
static void
test_build_error_ref (void)
{
   static BUILD_FIXTURE    F;
   static RKG_VID_SUB_PRIV table;
   static const uint32_t   Surface[4] = { 0u, 1u, 2u, 4u };
   static const uint32_t   FrameNum[4] = { 2u, 3u, 7u, 4u };
   uint32_t                i;

   build_fixture(&F, 0u);
   F.Pic.IntraPicFlag = 0u;
   F.Pic.frame_num = 5u;
   F.Pic.CurrPic.Index7Bits = 3u;
   for (i = 0u; i < 5u; i++) {
      F.Surfaces[i].LumaGpu = 0x10800000u + i * 0x100000u;
      F.Surfaces[i].ColmvGpu = 0x10810000u + i * 0x100000u;
      F.Surfaces[i].ColmvValid = 1u;
   }
   for (i = 0u; i < 4u; i++) {
      F.Pic.RefFrameList[i].bPicEntry = (UCHAR)Surface[i];
      F.Pic.FrameNumList[i] = (USHORT)FrameNum[i];
      F.Pic.UsedForReferenceFlags |= 3u << (2u * i);
   }
   F.Pic.NonExistingFrameFlags = (USHORT)(1u << 3u);

   build_ok("error ref p", &F.In, &table);
   CHECK(entry_value("error ref p", &table, 0x210u) == F.Surfaces[1].LumaGpu,
         "error ref p: reg132 0x%08X, expected surface 1 0x%08X",
         entry_value("error ref p", &table, 0x210u), F.Surfaces[1].LumaGpu);
   CHECK(entry_value("error ref p", &table, 0x054u) == 0x4u,
         "error ref p: reg021 0x%X, expected 0x4",
         entry_value("error ref p", &table, 0x054u));

   /* 加权预测：错误参考不变，error_intra_mode 保持 1。 */
   F.Pic.weighted_pred_flag = 1u;
   build_ok("error ref weighted", &F.In, &table);
   CHECK(entry_value("error ref weighted", &table, 0x210u) ==
            F.Surfaces[1].LumaGpu,
         "error ref weighted: reg132 0x%08X",
         entry_value("error ref weighted", &table, 0x210u));
   CHECK(entry_value("error ref weighted", &table, 0x054u) == 0x6u,
         "error ref weighted: reg021 0x%X, expected 0x6",
         entry_value("error ref weighted", &table, 0x054u));

   /* 每帧重新判定：同一入口再给不加权的输入，reg021 回到 0x4。 */
   F.Pic.weighted_pred_flag = 0u;
   F.Pic.NonExistingFrameFlags = 0u;
   build_ok("error ref no gaps", &F.In, &table);
   CHECK(entry_value("error ref no gaps", &table, 0x210u) ==
            F.Surfaces[4].LumaGpu,
         "error ref no gaps: reg132 0x%08X, expected surface 4 0x%08X",
         entry_value("error ref no gaps", &table, 0x210u), F.Surfaces[4].LumaGpu);
   CHECK(entry_value("error ref no gaps", &table, 0x054u) == 0x4u,
         "error ref no gaps: reg021 0x%X",
         entry_value("error ref no gaps", &table, 0x054u));

   /* 只有 frame_num 0 的参考（IDR 之后的第一个 P）：MPP 的起始值 0 不小于它，
    * 不选，错误参考是当前帧，reg021 为 0x6。 */
   build_fixture(&F, 0u);
   F.Pic.IntraPicFlag = 0u;
   F.Pic.frame_num = 1u;
   F.Pic.CurrPic.Index7Bits = 1u;
   F.Pic.RefFrameList[0].bPicEntry = 0u;
   F.Pic.FrameNumList[0] = 0u;
   F.Pic.UsedForReferenceFlags = 3u;
   F.Surfaces[1].LumaGpu = 0x10900000u;
   F.Surfaces[1].ColmvGpu = 0x10910000u;
   build_ok("error ref first p", &F.In, &table);
   CHECK(entry_value("error ref first p", &table, 0x210u) == 0x10900000u,
         "error ref first p: reg132 0x%08X, expected the current 0x10900000",
         entry_value("error ref first p", &table, 0x210u));
   CHECK(entry_value("error ref first p", &table, 0x054u) == 0x6u,
         "error ref first p: reg021 0x%X",
         entry_value("error ref first p", &table, 0x054u));
   /* 没有选中而给了灰色表面：reg132 是灰色表面的地址，错误参考不是当前帧，
    * error_intra_mode 为 0（reg021 只剩去块位）。类别出参报 gray。 */
   {
      VCODEC_H264_SURFACE  Gray;
      VCODEC_H264_BUILD_OUT O;
      VCODEC_H264_ERROR    E;

      memset(&Gray, 0, sizeof(Gray));
      Gray.LumaGpu = 0x60000000u;
      Gray.ColmvGpu = 0x61000000u;
      Gray.ColmvValid = 1u;
      F.In.GrayErrorSurface = &Gray;

      build_ok("error ref gray", &F.In, &table);
      CHECK(entry_value("error ref gray", &table, 0x210u) == 0x60000000u,
            "error ref gray: reg132 0x%08X, expected the gray 0x60000000",
            entry_value("error ref gray", &table, 0x210u));
      CHECK(entry_value("error ref gray", &table, 0x054u) == 0x4u,
            "error ref gray: reg021 0x%X",
            entry_value("error ref gray", &table, 0x054u));

      memset(&O, 0, sizeof(O));
      memset(&E, 0, sizeof(E));
      CHECK(vcodec_h264_build(&F.In, &table, &O, &E) == VCODEC_H264_OK,
            "error ref gray out: rejected with %s",
            vcodec_h264_reason_name(E.Code));
      CHECK(O.ErrorGray == 1u && O.ErrorIsCurrent == 0u,
            "error ref gray out: gray %u current %u", O.ErrorGray,
            O.ErrorIsCurrent);

      /* 选中有效参考时给了灰色表面：仍取选中的参考，不看灰色表面。 */
      F.Pic.frame_num = 2u;
      F.Pic.RefFrameList[0].bPicEntry = 0u;
      F.Pic.FrameNumList[0] = 1u;
      build_ok("error ref gray nearest", &F.In, &table);
      CHECK(entry_value("error ref gray nearest", &table, 0x210u) ==
               F.Surfaces[0].LumaGpu,
            "error ref gray nearest: reg132 0x%08X, expected surface 0 0x%08X",
            entry_value("error ref gray nearest", &table, 0x210u),
            F.Surfaces[0].LumaGpu);
      memset(&O, 0, sizeof(O));
      memset(&E, 0, sizeof(E));
      CHECK(vcodec_h264_build(&F.In, &table, &O, &E) == VCODEC_H264_OK,
            "error ref gray nearest out: rejected with %s",
            vcodec_h264_reason_name(E.Code));
      CHECK(O.ErrorGray == 0u && O.ErrorIsCurrent == 0u,
            "error ref gray nearest out: gray %u current %u", O.ErrorGray,
            O.ErrorIsCurrent);
   }
}

/*
 * 表面地址为 0。当前帧的亮度、colmv，有效参考的亮度，ColmvValid 为 1 的参考的
 * colmv 为 0 时各返回 REJ_ADDR，字段 "surfaces[].luma" 或 "surfaces[].colmv"，
 * 取值为该表面的 Index7Bits。ColmvValid 为 0 的参考 colmv 为 0 时不拒绝（硬件
 * 按参考信息里的 colmv 有效位决定是否读它）。
 */
static void
test_build_addr_zero (void)
{
   static BUILD_FIXTURE    F;
   static RKG_VID_SUB_PRIV table;
   VCODEC_H264_BUILD_IN    In;

   build_fixture(&F, 1u);
   In = F.In;
   F.Surfaces[0].LumaGpu = 0u;
   build_reject("current luma 0", &In, VCODEC_H264_REJ_ADDR, "surfaces[].luma",
                0u);

   build_fixture(&F, 1u);
   In = F.In;
   F.Surfaces[0].ColmvGpu = 0u;
   build_reject("current colmv 0", &In, VCODEC_H264_REJ_ADDR,
                "surfaces[].colmv", 0u);

   build_fixture(&F, 0u);
   F.Pic.CurrPic.Index7Bits = 0u;
   F.Pic.RefFrameList[0].bPicEntry = 5u;
   F.Pic.UsedForReferenceFlags = 3u;
   F.Surfaces[5].LumaGpu = 0u;
   F.Surfaces[5].ColmvGpu = 0x10910000u;
   F.Surfaces[5].ColmvValid = 1u;
   In = F.In;
   build_reject("ref luma 0", &In, VCODEC_H264_REJ_ADDR, "surfaces[].luma", 5u);

   F.Surfaces[5].LumaGpu = 0x10900000u;
   F.Surfaces[5].ColmvGpu = 0u;
   build_reject("ref colmv 0", &In, VCODEC_H264_REJ_ADDR, "surfaces[].colmv",
                5u);

   F.Surfaces[5].ColmvValid = 0u;
   build_ok("ref colmv 0, colmv invalid", &In, &table);
}

/*
 * 码流的填充段：reg016 按 16 字节对齐，硬件读 [StreamLength, align16) 的字节。
 * StreamCapacity 非 0 时库核对容量与填充段全 0；为 0 时不读填充段。码流 13 字节，
 * 对齐后 16 字节，填充段是偏移 13～15。
 */
static void
test_build_stream_pad (void)
{
   static BUILD_FIXTURE    F;
   static RKG_VID_SUB_PRIV table;
   VCODEC_H264_BUILD_IN    In;

   build_fixture(&F, 1u);
   In = F.In;
   In.StreamLength = 13u;
   In.StreamCapacity = 16u;
   build_ok("pad zero", &In, &table);
   CHECK(entry_value("pad zero", &table, 0x040u) == 16u,
         "pad zero: reg016 %u", entry_value("pad zero", &table, 0x040u));

   F.Stream[14] = 0xAAu;
   build_reject("pad nonzero", &In, VCODEC_H264_REJ_STREAM_PAD, "stream.pad",
                14u);

   /* 上一帧残留的起始码与 NAL 头也按非 0 字节拒绝，取值是第一个非 0 字节。 */
   F.Stream[13] = 0u;
   F.Stream[14] = 0u;
   F.Stream[15] = 1u;
   build_reject("pad start code", &In, VCODEC_H264_REJ_STREAM_PAD,
                "stream.pad", 15u);

   F.Stream[15] = 0u;
   In.StreamCapacity = 15u;
   build_reject("capacity 15", &In, VCODEC_H264_REJ_STREAM_CAP,
                "stream.capacity", 15u);

   /* StreamCapacity 为 0：库不读填充段，非 0 的填充字节不拒绝。 */
   F.Stream[14] = 0xAAu;
   In.StreamCapacity = 0u;
   build_ok("capacity 0", &In, &table);
}

static void
test_build_names (void)
{
   CHECK(strcmp(vcodec_h264_reason_name(VCODEC_H264_REJ_STREAM_NULL),
                "STREAM_NULL") == 0, "STREAM_NULL name");
   CHECK(strcmp(vcodec_h264_reason_name(VCODEC_H264_REJ_SLICE_CHOP),
                "SLICE_CHOP") == 0, "SLICE_CHOP name");
   CHECK(strcmp(vcodec_h264_reason_name(VCODEC_H264_REJ_LAYOUT),
                "LAYOUT") == 0, "LAYOUT name");
   CHECK(strcmp(vcodec_h264_reason_name(VCODEC_H264_REJ_WTAB),
                "WTAB") == 0, "WTAB name");
   CHECK(strcmp(vcodec_h264_reason_name(VCODEC_H264_REJ_INPUT_NULL),
                "INPUT_NULL") == 0, "INPUT_NULL name");
   CHECK(strcmp(vcodec_h264_reason_name(VCODEC_H264_REJ_STREAM_EXTRA),
                "STREAM_EXTRA") == 0, "STREAM_EXTRA name");
   CHECK(strcmp(vcodec_h264_reason_name(VCODEC_H264_REJ_FIELD_HEIGHT),
                "FIELD_HEIGHT") == 0, "FIELD_HEIGHT name");
   CHECK(strcmp(vcodec_h264_reason_name(VCODEC_H264_REJ_ADDR), "ADDR") == 0,
         "ADDR name");
   CHECK(strcmp(vcodec_h264_reason_name(VCODEC_H264_REJ_STREAM_CAP),
                "STREAM_CAP") == 0, "STREAM_CAP name");
   CHECK(strcmp(vcodec_h264_reason_name(VCODEC_H264_REJ_STREAM_PAD),
                "STREAM_PAD") == 0, "STREAM_PAD name");
   CHECK(strcmp(vcodec_h264_reason_name(VCODEC_H264_REJ_TOTAL), "?") == 0,
         "unknown name");
}

int
main (void)
{
   test_table();
   test_table_8x8();
   test_reject();
   test_names();
   test_spspps();
   test_scaling();
   test_rps_frame_p();
   test_rps_frame_b();
   test_rps_field_p();
   test_rps_field_b();
   test_rps_pack();
   test_rps_gaps();
   test_rps_unused_entry();
   test_rps_reject();
   test_build_idr();
   test_build_p_refs();
   test_build_field();
   test_build_mbaff();
   test_build_field_mbaff();
   test_build_timeout();
   test_build_private();
   test_build_reject();
   test_build_stream_extra();
   test_build_error_ref();
   test_build_addr_zero();
   test_build_stream_pad();
   test_build_names();

   if (failures) {
      printf("vcodec_h264: %d failure(s)\n", failures);
      return 1;
   }
   printf("vcodec_h264: all passed\n");
   return 0;
}
