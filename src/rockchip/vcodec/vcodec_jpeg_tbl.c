/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-JPEG

/*
 * rkjpegd 的表：Z 字形表、T.81 附录 K 的缺省量化表与霍夫曼表、量化表转光栅、
 * 霍夫曼派生表、1,280 字节表缓冲，以及原因码短名。
 *
 * 本层不分配内存、不写日志、没有全局可写状态，结果只取决于入参。Z 字形表在本
 * 文件另存一份，不引用 VDPU121 的公共段：两个单元不共用任何寄存器写法。
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "vcodec_jpeg.h"

/* DXVA 三个 MJPEG 结构的大小与霍夫曼表里 DC 一半的位置是库读这些缓冲的前提：
 * 霍夫曼表结构 AC 在前、DC 在后，bits_dc 在偏移 1088。 */
_Static_assert(sizeof(DXVA_PicParams_MJPEG) == 64u, "DXVA_PicParams_MJPEG must be 64 bytes");
_Static_assert(sizeof(DXVA_QMatrix_MJPEG) == 512u, "DXVA_QMatrix_MJPEG must be 512 bytes");
_Static_assert(sizeof(DXVA_HuffmanTable_MJPEG) == 2176u, "DXVA_HuffmanTable_MJPEG must be 2176 bytes");
_Static_assert(offsetof(DXVA_HuffmanTable_MJPEG, bits_dc) == 1088u, "bits_dc must follow the AC half");

/* Z 字形次序第 i 个系数在 8×8 块里的光栅位置（T.81 图 A.6）。 */
static const uint8_t jpeg_zigzag[64] = {
    0,  1,  8, 16,  9,  2,  3, 10, 17, 24, 32, 25, 18, 11,  4,  5,
   12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13,  6,  7, 14, 21, 28,
   35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
   58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
};

/* T.81 表 K.1（亮度）与表 K.2（色度）的量化表。表本身按 8×8 的行列给出，
 * 即光栅次序，写表缓冲时不再换算。 */
static const uint16_t jpeg_k1_luma_q[64] = {
   16, 11, 10, 16,  24,  40,  51,  61,
   12, 12, 14, 19,  26,  58,  60,  55,
   14, 13, 16, 24,  40,  57,  69,  56,
   14, 17, 22, 29,  51,  87,  80,  62,
   18, 22, 37, 56,  68, 109, 103,  77,
   24, 35, 55, 64,  81, 104, 113,  92,
   49, 64, 78, 87, 103, 121, 120, 101,
   72, 92, 95, 98, 112, 100, 103,  99,
};

static const uint16_t jpeg_k2_chroma_q[64] = {
   17, 18, 24, 47, 99, 99, 99, 99,
   18, 21, 26, 66, 99, 99, 99, 99,
   24, 26, 56, 99, 99, 99, 99, 99,
   47, 66, 99, 99, 99, 99, 99, 99,
   99, 99, 99, 99, 99, 99, 99, 99,
   99, 99, 99, 99, 99, 99, 99, 99,
   99, 99, 99, 99, 99, 99, 99, 99,
   99, 99, 99, 99, 99, 99, 99, 99,
};

/* T.81 表 K.3（亮度 DC）与表 K.4（色度 DC）：BITS 是码长 1～16 的码字个数，
 * HUFFVAL 按码字次序给出类别 0～11。 */
static const uint8_t jpeg_k3_dc_luma_bits[16] = {
   0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0,
};

static const uint8_t jpeg_k4_dc_chroma_bits[16] = {
   0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0,
};

static const uint8_t jpeg_k34_dc_vals[12] = {
   0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11,
};

/* T.81 表 K.5（亮度 AC）：BITS 与 162 个 HUFFVAL（行程/尺寸字节）。 */
static const uint8_t jpeg_k5_ac_luma_bits[16] = {
   0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7D,
};

static const uint8_t jpeg_k5_ac_luma_vals[162] = {
   0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07,
   0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xA1, 0x08, 0x23, 0x42, 0xB1, 0xC1, 0x15, 0x52, 0xD1, 0xF0,
   0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0A, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x25, 0x26, 0x27, 0x28,
   0x29, 0x2A, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49,
   0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
   0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
   0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7,
   0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5,
   0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE1, 0xE2,
   0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8,
   0xF9, 0xFA,
};

/* T.81 表 K.6（色度 AC）：BITS 与 162 个 HUFFVAL。 */
static const uint8_t jpeg_k6_ac_chroma_bits[16] = {
   0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77,
};

static const uint8_t jpeg_k6_ac_chroma_vals[162] = {
   0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71,
   0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xA1, 0xB1, 0xC1, 0x09, 0x23, 0x33, 0x52, 0xF0,
   0x15, 0x62, 0x72, 0xD1, 0x0A, 0x16, 0x24, 0x34, 0xE1, 0x25, 0xF1, 0x17, 0x18, 0x19, 0x1A, 0x26,
   0x27, 0x28, 0x29, 0x2A, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48,
   0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68,
   0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
   0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5,
   0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3,
   0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA,
   0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8,
   0xF9, 0xFA,
};

/* 缺省表按表号排列：量化表号 0、1 取 K.1、K.2；霍夫曼 DC 表号 0、1 取 K.3、K.4，
 * AC 表号 0、1 取 K.5、K.6。写表缓冲的函数在 Qm 或 Huff 为 NULL 时查这三张。 */
static const uint16_t *const jpeg_default_q[2] = {
   jpeg_k1_luma_q, jpeg_k2_chroma_q,
};

/* 一张缺省霍夫曼表：BITS、HUFFVAL 与 HUFFVAL 的个数。 */
typedef struct JPEG_DEFAULT_HUFF {
   const uint8_t *Bits;
   const uint8_t *Vals;
   uint32_t       Count;
} JPEG_DEFAULT_HUFF;

static const JPEG_DEFAULT_HUFF jpeg_default_dc[2] = {
   { jpeg_k3_dc_luma_bits, jpeg_k34_dc_vals, 12u },
   { jpeg_k4_dc_chroma_bits, jpeg_k34_dc_vals, 12u },
};

static const JPEG_DEFAULT_HUFF jpeg_default_ac[2] = {
   { jpeg_k5_ac_luma_bits, jpeg_k5_ac_luma_vals, 162u },
   { jpeg_k6_ac_chroma_bits, jpeg_k6_ac_chroma_vals, 162u },
};

static const char *const jpeg_reason[VCODEC_JPEG_REJ_TOTAL] = {
   "OK",
   "POINTER",
   "COMPONENTS",
   "BIT_DEPTH",
   "SIZE",
   "SAMPLING",
   "OUTPUT",
   "MULTI_SCAN",
   "ALIGN",
   "SCAN",
   "SOS_PARAM",
   "SOF",
   "QTABLE",
   "HUFFMAN",
   "STREAM_TAIL",
   "WTAB",
};

/* 原因码在短名表内时返回表里的串，未知码返回 "?"。 */
const char *
vcodec_jpeg_reason_name (uint32_t Code)
{
   if (Code < VCODEC_JPEG_REJ_TOTAL)
      return jpeg_reason[Code];
   return "?";
}

/* 硬件按光栅次序读量化表，DXVA 按 DQT 原样的 Z 字形次序给，逐项按 Z 字形表放回
 * 光栅位置。 */
void
vcodec_jpeg_qtbl_raster (const uint16_t Zz[64], uint16_t Raster[64])
{
   for (uint32_t i = 0; i < 64u; i++)
      Raster[jpeg_zigzag[i]] = Zz[i];
}

/* 派生算法与 MPP hal_jpegd_vpu7xx_com.c 的 jpegd_vpu7xx_write_htbl 相同：码字
 * 按 T.81 图 C.2 的规则从 0 起逐码长递增，本码长的第一个码字记进 MinCode，
 * 累计个数记进 Acc，换下一码长时左移一位。MPP 对"本码长没有码字"另取
 * max(code, MinCode[j-1] << 1)，按上式归纳 code 总不小于后者，结果相同，这里
 * 不写这一支。码长 1 的第一个码字总是 0，硬件不读 MinCode[0]，把这一格改写为
 * 码长 16 的最后一个码字（码长 16 没有码字时取它的第一个码字）。码字按 16 位
 * 运算，Acc 取低 8 位：合法的表 AC 至多 162 个码字，DC 至多 12 个。 */
void
vcodec_jpeg_huff_derive (const uint8_t Bits[16], uint16_t MinCode[16], uint8_t Acc[16])
{
   uint16_t Code = 0;
   uint32_t Addr = 0;

   for (uint32_t j = 0; j < 16u; j++) {
      MinCode[j] = Code;
      Code = (uint16_t)(Code + Bits[j]);
      Addr += Bits[j];
      Acc[j] = (uint8_t)Addr;
      Code = (uint16_t)(Code << 1);
   }

   if (Bits[15] != 0u)
      MinCode[0] = (uint16_t)(MinCode[15] + Bits[15] - 1u);
   else
      MinCode[0] = MinCode[15];
}

/* 表缓冲三个区的偏移与每个分量一组的字节数：量化区每组 64 个 uint16_t，min code
 * 区每组 DC、AC 各 16 个 uint16_t 的 MinCode 与 16 字节的 Acc，值区每组 DC 的
 * HUFFVAL 在前 16 字节内、AC 的 HUFFVAL 从第 16 字节起。布局与 MPP
 * hal_jpegd_vpu7xx_com.h 的 RKD_* 常量相同：min code 区 288 字节按 64 对齐占 320，
 * 值区因此从 704 起。 */
#define JPEG_TBL_Q_OFF        0u
#define JPEG_TBL_Q_GROUP      128u
#define JPEG_TBL_MIN_OFF      384u
#define JPEG_TBL_MIN_GROUP    96u
#define JPEG_TBL_VAL_OFF      704u
#define JPEG_TBL_VAL_GROUP    192u
#define JPEG_TBL_VAL_AC       16u

/* 每张霍夫曼表交给硬件的 HUFFVAL 个数：基线 DC 至多 12 个类别，AC 至多 162 个
 * 行程/尺寸字节（T.81 表 K.3～K.6 正是这两个上限）。 */
#define JPEG_DC_VALS 12u
#define JPEG_AC_VALS 162u

/* 硬件按小端读 16 位表项。 */
static void
jpeg_put16 (uint8_t *P, uint16_t V)
{
   P[0] = (uint8_t)V;
   P[1] = (uint8_t)(V >> 8);
}

/* 一张霍夫曼表写进 min code 区的半组（MinCode 16 项、Acc 16 字节）与值区。 */
static void
jpeg_put_huff (uint8_t *Min, uint8_t *Val, const uint8_t Bits[16], const uint8_t *Vals,
               uint32_t Count)
{
   uint16_t MinCode[16];
   uint8_t Acc[16];

   vcodec_jpeg_huff_derive(Bits, MinCode, Acc);
   for (uint32_t i = 0; i < 16u; i++)
      jpeg_put16(Min + 2u * i, MinCode[i]);
   memcpy(Min + 32u, Acc, 16u);
   memcpy(Val, Vals, Count);
}

/* 量化表与霍夫曼表都按帧的分量次序各写一组，不按表号：分量 j 的量化表是选择子
 * quantizationTableSelector[j] 指的那张，霍夫曼表是 SOS 里第 j 个分量的 Td、Ta。
 * 三分量时第三组按 Cr 自己的 Td/Ta 写，不复用 Cb 的表，寄存器 4 的 HTABLES_SEL
 * 据此写 2 或 3。DXVA 的霍夫曼表按 HUFFVAL 的上限原样复制（12 与 162 个），
 * 表里码字数以外的项由 BITS 决定不被读。未用的分量组与各区的空隙保持 0。 */
void
vcodec_jpeg_tbl_write (const DXVA_PicParams_MJPEG *Pp, const DXVA_QMatrix_MJPEG *Qm,
                       const DXVA_HuffmanTable_MJPEG *Huff, const VCODEC_JPEG_SOS *Sos,
                       uint8_t Out[1280])
{
   memset(Out, 0, VCODEC_JPEG_TABLE_SIZE);

   for (uint32_t j = 0; j < Pp->numComponents; j++) {
      uint32_t Sel = Pp->quantizationTableSelector[j];
      uint16_t Raster[64];

      if (Qm != NULL)
         vcodec_jpeg_qtbl_raster(Qm->quantvals[Sel], Raster);
      else
         memcpy(Raster, jpeg_default_q[Sel], sizeof(Raster));
      for (uint32_t i = 0; i < 64u; i++)
         jpeg_put16(Out + JPEG_TBL_Q_OFF + JPEG_TBL_Q_GROUP * j + 2u * i, Raster[i]);

      uint32_t Td = Sos->TdTa[j] >> 4;
      uint32_t Ta = Sos->TdTa[j] & 15u;
      uint8_t *Min = Out + JPEG_TBL_MIN_OFF + JPEG_TBL_MIN_GROUP * j;
      uint8_t *Val = Out + JPEG_TBL_VAL_OFF + JPEG_TBL_VAL_GROUP * j;

      if (Huff != NULL) {
         jpeg_put_huff(Min, Val, Huff->bits_dc[Td], Huff->table_dc[Td], JPEG_DC_VALS);
         jpeg_put_huff(Min + 48u, Val + JPEG_TBL_VAL_AC, Huff->bits_ac[Ta], Huff->table_ac[Ta],
                       JPEG_AC_VALS);
      } else {
         jpeg_put_huff(Min, Val, jpeg_default_dc[Td].Bits, jpeg_default_dc[Td].Vals,
                       jpeg_default_dc[Td].Count);
         jpeg_put_huff(Min + 48u, Val + JPEG_TBL_VAL_AC, jpeg_default_ac[Ta].Bits,
                       jpeg_default_ac[Ta].Vals, jpeg_default_ac[Ta].Count);
      }
   }
}
