/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-JPEG

/*
 * rkjpegd 的码流解析：SOS 段读取、从 SOI 逐段走到 SOS 读 SOF、码流尾（找 EOI
 * 或补 EOI）；寄存器 1～17；每帧一次的核对、写表缓冲与发出入口。
 *
 * 码流解析的三个函数只看字节，不判 DXVA 字段；是否拒绝由入口决定。寄存器函数
 * 假定输入已核对过。入口先把只读核对做完，再补 EOI、写表缓冲并发出 17 条写表。
 * 本层不分配内存、不写日志、没有全局可写状态，结果只取决于入参。段的语法按
 * T.81 B.1.1（标记与填充字节）、B.2.2（帧头）与 B.2.3（扫描头）。
 */

#include <stdint.h>
#include <string.h>

#include "rkjpegd_regs.h"
#include "vcodec_jpeg.h"
#include "vcodec_wtab.h"

/* 读大端 16 位。 */
static uint32_t
jpeg_be16 (const uint8_t *P)
{
   return ((uint32_t)P[0] << 8) | P[1];
}

static uint32_t
jpeg_fail (VCODEC_JPEG_ERROR *Err, uint32_t Code, const char *Field, uint32_t Value)
{
   if (Err != NULL) {
      Err->Code = Code;
      Err->Field = Field;
      Err->Value = Value;
      Err->Reg = 0;
      Err->SubCode = 0;
   }
   return Code;
}

/* DXVA 的 scanOffset[0] 指向 SOS 标记本身（含 FF DA）。段长 Ls 不含标记两字节，
 * 按 T.81 B.2.3 等于 6 + 2 × Ns；先判 Ls 不小于 6 且整段在缓冲内，再读 Ns，
 * 保证读 Ns 与各分量时不越出 Length。Ns 超过 4 时 Ls 仍可能自洽，Cs、TdTa 只存
 * 前 4 组，分量数是否支持由入口判。 */
uint32_t
vcodec_jpeg_sos_parse (const uint8_t *Buf, uint32_t Length, uint32_t Off,
                       VCODEC_JPEG_SOS *Sos, VCODEC_JPEG_ERROR *Err)
{
   if ((uint64_t)Off + 4u > Length)
      return jpeg_fail(Err, VCODEC_JPEG_REJ_SCAN, "pp.scan_offset", Off);

   const uint8_t *P = Buf + Off;
   if (P[0] != 0xFFu || P[1] != 0xDAu)
      return jpeg_fail(Err, VCODEC_JPEG_REJ_SCAN, "sos.marker", jpeg_be16(P));

   uint32_t Ls = jpeg_be16(P + 2);
   if (Ls < 6u || (uint64_t)Off + 2u + Ls > Length || Ls != 6u + 2u * P[4])
      return jpeg_fail(Err, VCODEC_JPEG_REJ_SCAN, "sos.length", Ls);

   uint32_t Ns = P[4];
   Sos->Ls = Ls;
   Sos->Ns = (uint8_t)Ns;
   for (uint32_t j = 0; j < 4u; j++) {
      Sos->Cs[j] = j < Ns ? P[5 + 2 * j] : 0u;
      Sos->TdTa[j] = j < Ns ? P[6 + 2 * j] : 0u;
   }
   const uint8_t *Q = P + 5 + 2 * Ns;
   Sos->Ss = Q[0];
   Sos->Se = Q[1];
   Sos->AhAl = Q[2];
   Sos->EntropyOffset = Off + 2u + Ls;
   return VCODEC_JPEG_OK;
}

/* 按段长逐段走，不在字节里搜 FF C0：Exif 等 APP 段里可能嵌着缩略图，它的 SOF
 * 先于真正的 SOF 出现。T.81 B.1.1.2 允许标记前有任意个填充字节 FF，遇到 FF FF
 * 跳一字节。SOF 是 C0～CF 中除 C4（DHT）、C8（JPG 保留）、CC（DAC）以外的标记
 * （T.81 表 B.1），记下最后一个。读到的每个字节都在 [0, ScanOffset) 内：调用方
 * 已在 ScanOffset 处读出 SOS，缓冲至少有 ScanOffset + 4 字节，开头两字节可读。
 * 段长小于 2、段越过 ScanOffset、SOF 的段长不等于 8 + 3 × Nf（T.81 表 B.2）时，
 * 码流结构对不上，按"没有可核的 SOF"回 0。 */
uint32_t
vcodec_jpeg_sof_walk (const uint8_t *Buf, uint32_t ScanOffset, VCODEC_JPEG_SOF *Sof)
{
   if (Buf[0] != 0xFFu || Buf[1] != 0xD8u)
      return 0;

   uint32_t P = 2;
   uint32_t Found = 0;
   while ((uint64_t)P + 4u <= ScanOffset) {
      if (Buf[P] != 0xFFu)
         return 0;
      uint32_t M = Buf[P + 1];
      if (M == 0xFFu) {
         P += 1;
         continue;
      }

      uint32_t L = jpeg_be16(Buf + P + 2);
      if (L < 2u || (uint64_t)P + 2u + L > ScanOffset)
         return 0;

      if (M >= 0xC0u && M <= 0xCFu && M != 0xC4u && M != 0xC8u && M != 0xCCu) {
         if (L < 8u)
            return 0;
         uint32_t Nf = Buf[P + 9];
         if (L != 8u + 3u * Nf)
            return 0;
         Sof->Marker = (uint8_t)M;
         Sof->Precision = Buf[P + 4];
         Sof->Nf = (uint8_t)Nf;
         for (uint32_t i = 0; i < 4u; i++) {
            const uint8_t *C = Buf + P + 10 + 3 * i;
            Sof->C[i] = i < Nf ? C[0] : 0u;
            Sof->H[i] = i < Nf ? (uint8_t)(C[1] >> 4) : 0u;
            Sof->V[i] = i < Nf ? (uint8_t)(C[1] & 15u) : 0u;
         }
         Found = 1;
      }
      P += 2u + L;
   }

   if (P != ScanOffset)
      return 0;
   return Found;
}

/* 熵编码段里的 FF 后面只会跟 00（填充）或 D0～D7（RST），因此从末尾往前找到的
 * 第一个 FF D9 就是 EOI，其后的字节不计入数据末尾。找不到时在 AppendAt 处补
 * FF D9：硬件从 Entropy & ~15 起按 16 字节读到 DataEnd 向上取整，补进去的两字节
 * 与读到的余量都要落在 Capacity 以内，余量清 0。AppendAt 由调用方给，不大于
 * Length。 */
uint32_t
vcodec_jpeg_tail (uint8_t *Buf, uint32_t Length, uint32_t Capacity, uint32_t Entropy,
                  uint32_t AppendAt, uint32_t *DataEnd, uint32_t *Appended,
                  VCODEC_JPEG_ERROR *Err)
{
   if (Length >= 2u && Length - 2u >= Entropy) {
      uint32_t P = Length - 2u;
      for (;;) {
         if (Buf[P] == 0xFFu && Buf[P + 1] == 0xD9u) {
            *DataEnd = P + 2u;
            *Appended = 0;
            return VCODEC_JPEG_OK;
         }
         if (P == Entropy)
            break;
         P--;
      }
   }

   if (AppendAt < Entropy)
      return jpeg_fail(Err, VCODEC_JPEG_REJ_STREAM_TAIL, "stream.tail", AppendAt);

   uint64_t End = (uint64_t)AppendAt + 2u;
   uint64_t Hw = Entropy & ~15u;
   uint64_t Aligned = Hw + ((End - Hw + 15u) & ~(uint64_t)15u);
   if (Aligned > Capacity)
      return jpeg_fail(Err, VCODEC_JPEG_REJ_STREAM_TAIL, "stream.capacity", (uint32_t)Aligned);

   Buf[AppendAt] = 0xFFu;
   Buf[AppendAt + 1u] = 0xD9u;
   for (uint64_t i = End; i < Aligned; i++)
      Buf[i] = 0;
   *DataEnd = (uint32_t)End;
   *Appended = 1;
   return VCODEC_JPEG_OK;
}

/* 宽或高除以 16 的余数在 1～8 时，最后一个 MCU 行（列）只有半个 MCU 有像素，要置
 * 补齐位。 */
static uint32_t
jpeg_half_mcu (uint32_t Dim)
{
   uint32_t R = Dim & 15u;
   return R != 0u && R <= 8u;
}

/* 寄存器的取值照 MPP hal_jpegd_rkv.c 的 setup_output_fmt 与 jpegd_gen_regs，不同
 * 之处如下，理由在模块文档 design.md：
 * - 寄存器 1 不置启动位 DEC_E，启动由内核最后一笔写。
 * - QTABLES_SEL 三分量一律写 3：表缓冲总按分量写三块。HTABLES_SEL 三分量时按
 *   Cr 与 Cb 的 Td/Ta 是否相同写 2 或 3，表缓冲的第三组总按 Cr 自己的表写。
 * - 行距与色度偏移取调用方输出纹理的布局（OutputPitch、OutputChromaOffset），
 *   不按宽高自算；YUY2 只有一个平面，色度行距与色度偏移写 0。
 * - Y_HOR_VIRSTRIDE_H 恒写 0：入口已拒绝行距除以 16 超过 0xFFFF 的输入。
 * - 只出光栅 NV12 与 YUY2：Gray 与 4:2:0 不转换，4:2:2 转 NV12 或 YUYV，4:4:4 转
 *   NV12。
 * 码流从熵编码段起点向下取 16 字节对齐处读，STRM_START_BYTE 是起点在第一个
 * 16 字节内的偏移，STREAM_LEN 是到数据末尾向上取整的 16 字节块数减 1。 */
void
vcodec_jpeg_regs (const VCODEC_JPEG_BUILD_IN *In, const VCODEC_JPEG_SOS *Sos,
                  uint32_t DataEnd, uint32_t Regs[17])
{
   const DXVA_PicParams_MJPEG *Pp = In->Pp;
   uint32_t Gray = Pp->numComponents == 1u;
   uint32_t Yuy2 = In->OutputFormat == VCODEC_JPEG_OUT_YUY2;

   uint32_t Mode;
   if (Gray)
      Mode = RKJPEGD_JPEG_MODE_400;
   else if (In->Sampling == VCODEC_JPEG_SAMP_420)
      Mode = RKJPEGD_JPEG_MODE_420;
   else if (In->Sampling == VCODEC_JPEG_SAMP_422)
      Mode = RKJPEGD_JPEG_MODE_422;
   else
      Mode = RKJPEGD_JPEG_MODE_444;

   uint32_t OutFmt;
   if (Mode == RKJPEGD_JPEG_MODE_400 || Mode == RKJPEGD_JPEG_MODE_420)
      OutFmt = RKJPEGD_YUV_OUT_NO_TRANS;
   else if (Yuy2)
      OutFmt = RKJPEGD_YUV_OUT_YUYV;
   else
      OutFmt = RKJPEGD_YUV_OUT_NV12;

   /* 4:2:2 只判高，4:4:4 与 4:0:0 宽高都判；4:2:0 不转换与转 NV12 时硬件按整 MCU
    * 行写，强制 FILL_DOWN_E。 */
   uint32_t FillBottom = (Mode == RKJPEGD_JPEG_MODE_422 || Mode == RKJPEGD_JPEG_MODE_444 ||
                          Mode == RKJPEGD_JPEG_MODE_400) && jpeg_half_mcu(Pp->height);
   uint32_t FillRight = (Mode == RKJPEGD_JPEG_MODE_444 || Mode == RKJPEGD_JPEG_MODE_400) &&
                        jpeg_half_mcu(Pp->width);
   uint32_t FillDown = ((Mode == RKJPEGD_JPEG_MODE_420 && OutFmt == RKJPEGD_YUV_OUT_NO_TRANS) ||
                        OutFmt == RKJPEGD_YUV_OUT_NV12) ? 1u : FillBottom;

   uint32_t QSel = Gray ? 1u : 3u;
   uint32_t HSel = Gray ? 1u : (Sos->TdTa[2] == Sos->TdTa[1] ? 2u : 3u);

   uint32_t YStride = In->OutputPitch / 16u;
   uint32_t UvStride = (Gray || Yuy2) ? 0u : YStride;

   /* 三个表长都以 16 字节为单位、减 1：每块量化表 128 字节即 8 个单位，每组 min
    * code 96 字节即 6 个，每组值 192 字节即 12 个。MPP 在 HTABLES_SEL 为 2 时按
    * (分量数 − 1) × 6 − 1 算 min code 长度，单分量与三分量下与 HTABLES_SEL × 6 − 1
    * 同值。 */
   uint32_t MinLen = HSel * 6u - 1u;

   uint32_t Hw = Sos->EntropyOffset & ~15u;
   uint32_t Blocks = ((DataEnd - Hw + 15u) & ~15u) - 1u;

   memset(Regs, 0, 17u * sizeof(Regs[0]));

   Regs[0] = RKJPEGD_FIELD(RKJPEGD_R1_DEC_TIMEOUT_E, 1u) |
             RKJPEGD_FIELD(RKJPEGD_R1_BUF_EMPTY_E, 1u);

   Regs[1] = RKJPEGD_FIELD(RKJPEGD_R2_FILL_DOWN_E, FillDown) |
             RKJPEGD_FIELD(RKJPEGD_R2_FILL_RIGHT_E, FillRight) |
             RKJPEGD_FIELD(RKJPEGD_R2_YUV_OUT_FORMAT, OutFmt);

   Regs[2] = RKJPEGD_FIELD(RKJPEGD_R3_PIC_WIDTH_M1, Pp->width - 1u) |
             RKJPEGD_FIELD(RKJPEGD_R3_PIC_HEIGHT_M1, Pp->height - 1u);

   Regs[3] = RKJPEGD_FIELD(RKJPEGD_R4_JPEG_MODE, Mode) |
             RKJPEGD_FIELD(RKJPEGD_R4_QTABLES_SEL, QSel) |
             RKJPEGD_FIELD(RKJPEGD_R4_HTABLES_SEL, HSel);
   if (Pp->restartInterval != 0u)
      Regs[3] |= RKJPEGD_FIELD(RKJPEGD_R4_DRI_E, 1u) |
                 RKJPEGD_FIELD(RKJPEGD_R4_DRI_MCU_NUM_M1, Pp->restartInterval - 1u);

   Regs[4] = RKJPEGD_FIELD(RKJPEGD_R5_Y_HOR_VIRSTRIDE, YStride) |
             RKJPEGD_FIELD(RKJPEGD_R5_UV_HOR_VIRSTRIDE, UvStride);

   /* 字段以 16 字节为单位，从 bit4 起；入口保证色度偏移 16 字节对齐，故寄存器值即字节数。 */
   Regs[5] = RKJPEGD_FIELD(RKJPEGD_R6_Y_VIRSTRIDE, Yuy2 ? 0u : In->OutputChromaOffset >> 4);

   Regs[6] = RKJPEGD_FIELD(RKJPEGD_R7_QTBL_LEN, QSel * 8u - 1u) |
             RKJPEGD_FIELD(RKJPEGD_R7_HTBL_MINCODE_LEN, MinLen) |
             RKJPEGD_FIELD(RKJPEGD_R7_HTBL_VALUE_LEN, HSel * 12u - 1u) |
             RKJPEGD_FIELD(RKJPEGD_R7_Y_HOR_VIRSTRIDE_H, 0u);

   Regs[7] = RKJPEGD_FIELD(RKJPEGD_R8_STRM_START_BYTE, Sos->EntropyOffset & 15u) |
             RKJPEGD_FIELD(RKJPEGD_R8_STREAM_LEN, Blocks >> 4);

   Regs[RKJPEGD_REG_QTBL_BASE / 4u - 1u] = In->TableGpu;
   Regs[RKJPEGD_REG_HTBL_MINCODE_BASE / 4u - 1u] = In->TableGpu + 384u;
   Regs[RKJPEGD_REG_HTBL_VALUE_BASE / 4u - 1u] = In->TableGpu + 704u;
   Regs[RKJPEGD_REG_STRM_BASE / 4u - 1u] = In->StreamGpu + Hw;
   Regs[RKJPEGD_REG_DEC_OUT_BASE / 4u - 1u] = In->OutputGpu;

   Regs[13] = RKJPEGD_FIELD(RKJPEGD_R14_ERROR_PRC_MODE, 1u) |
              RKJPEGD_FIELD(RKJPEGD_R14_STRM_FFFF_ERR_MODE, 2u) |
              RKJPEGD_FIELD(RKJPEGD_R14_STRM_OTHER_MARK_MODE, 2u);

   Regs[15] = RKJPEGD_FIELD(RKJPEGD_R16_DEC_CLKGATE_E, 1u) |
              RKJPEGD_FIELD(RKJPEGD_R16_DEC_STRM_GATE_E, 1u) |
              RKJPEGD_FIELD(RKJPEGD_R16_DEC_HUFFMAN_GATE_E, 1u) |
              RKJPEGD_FIELD(RKJPEGD_R16_DEC_IZQ_GATE_E, 1u) |
              RKJPEGD_FIELD(RKJPEGD_R16_DEC_IDCT_GATE_E, 1u) |
              RKJPEGD_FIELD(RKJPEGD_R16_BUSIFD_GATE_E, 1u) |
              RKJPEGD_FIELD(RKJPEGD_R16_POST_PRS_GATE_E, 1u) |
              RKJPEGD_FIELD(RKJPEGD_R16_DEC_SRAM_GATE_E, 1u);
}

/* 核对一张由 DXVA 给出的霍夫曼表。空表不能解码；码字个数超过硬件值区容量时，
 * 固定长度的表缓冲也装不下。Id 用 bit4 区分 AC（1）与 DC（0），低 4 位是表号。 */
static uint32_t
jpeg_check_huffman (const uint8_t Bits[16], uint32_t MaxCount, uint32_t Id,
                    const char *CountField, VCODEC_JPEG_ERROR *Err)
{
   uint32_t Count = 0;

   for (uint32_t i = 0; i < 16u; i++)
      Count += Bits[i];
   if (Count == 0u)
      return jpeg_fail(Err, VCODEC_JPEG_REJ_HUFFMAN, "huffman.empty", Id);
   if (Count > MaxCount)
      return jpeg_fail(Err, VCODEC_JPEG_REJ_HUFFMAN, CountField, Count);
   return VCODEC_JPEG_OK;
}

/* 写表层已经给出字段与取值，这里补上 JPEG 原因码、寄存器偏移与下层原因码。 */
static uint32_t
jpeg_wtab_fail (VCODEC_JPEG_ERROR *Err, const VCODEC_WTAB_ERROR *WErr, uint32_t Reg)
{
   if (Err != NULL) {
      Err->Code = VCODEC_JPEG_REJ_WTAB;
      Err->Field = WErr->Field;
      Err->Value = WErr->Value;
      Err->Reg = Reg;
      Err->SubCode = WErr->Code;
   }
   return VCODEC_JPEG_REJ_WTAB;
}

/* 全部只读核对完成后才处理码流尾：除写表核对可能在补 EOI 后失败外，任何拒绝都
 * 不改调用方的码流。表缓冲与寄存器函数假定输入已核对，因此这里按字段依赖次序判定，
 * 不在下层重复拒绝。 */
uint32_t
vcodec_jpeg_build (const VCODEC_JPEG_BUILD_IN *In, RKG_VID_SUB_PRIV *Priv,
                   VCODEC_JPEG_BUILD_OUT *Out, VCODEC_JPEG_ERROR *Err)
{
   VCODEC_JPEG_SOS Sos;
   VCODEC_JPEG_SOF Sof;
   VCODEC_WTAB_ERROR WErr;
   uint32_t Regs[17];
   uint32_t DataEnd, Appended, AppendAt;
   uint32_t Ret;

   if (Err != NULL)
      memset(Err, 0, sizeof(*Err));
   if (Out != NULL)
      memset(Out, 0, sizeof(*Out));

   if (In == NULL)
      return jpeg_fail(Err, VCODEC_JPEG_REJ_POINTER, "in", 0u);
   if (In->Pp == NULL)
      return jpeg_fail(Err, VCODEC_JPEG_REJ_POINTER, "pp", 0u);
   if (In->StreamCpu == NULL)
      return jpeg_fail(Err, VCODEC_JPEG_REJ_POINTER, "stream.cpu", 0u);
   if (In->TableCpu == NULL)
      return jpeg_fail(Err, VCODEC_JPEG_REJ_POINTER, "table.cpu", 0u);
   if (Priv == NULL)
      return jpeg_fail(Err, VCODEC_JPEG_REJ_POINTER, "priv", 0u);

   const DXVA_PicParams_MJPEG *Pp = In->Pp;

   if (Pp->numComponents != 1u && Pp->numComponents != 3u)
      return jpeg_fail(Err, VCODEC_JPEG_REJ_COMPONENTS, "pp.num_components", Pp->numComponents);
   if (Pp->bitDepth != 8u)
      return jpeg_fail(Err, VCODEC_JPEG_REJ_BIT_DEPTH, "pp.bit_depth", Pp->bitDepth);
   if (Pp->width < VCODEC_JPEG_MIN_DIM || Pp->width > VCODEC_JPEG_MAX_DIM)
      return jpeg_fail(Err, VCODEC_JPEG_REJ_SIZE, "pp.width", Pp->width);
   if (Pp->height < VCODEC_JPEG_MIN_DIM || Pp->height > VCODEC_JPEG_MAX_DIM)
      return jpeg_fail(Err, VCODEC_JPEG_REJ_SIZE, "pp.height", Pp->height);
   if (In->Sampling > VCODEC_JPEG_SAMP_444)
      return jpeg_fail(Err, VCODEC_JPEG_REJ_SAMPLING, "sampling", In->Sampling);

   uint32_t Yuy2 = In->OutputFormat == VCODEC_JPEG_OUT_YUY2;
   if ((In->OutputFormat != VCODEC_JPEG_OUT_NV12 && !Yuy2) ||
       (Yuy2 && (Pp->numComponents != 3u || In->Sampling != VCODEC_JPEG_SAMP_422)))
      return jpeg_fail(Err, VCODEC_JPEG_REJ_OUTPUT, "output_format", In->OutputFormat);
   if ((In->OutputGpu & 63u) != 0u)
      return jpeg_fail(Err, VCODEC_JPEG_REJ_OUTPUT, "output_gpu", In->OutputGpu);

   uint32_t MinPitch = ((Pp->width + 15u) & ~15u) * (Yuy2 ? 2u : 1u);
   if ((In->OutputPitch & 15u) != 0u || In->OutputPitch < MinPitch ||
       In->OutputPitch / 16u > 0xFFFFu)
      return jpeg_fail(Err, VCODEC_JPEG_REJ_OUTPUT, "output_pitch", In->OutputPitch);

   uint64_t MinChroma = (uint64_t)In->OutputPitch * ((Pp->height + 15u) & ~15u);
   if ((!Yuy2 && ((In->OutputChromaOffset & 15u) != 0u || In->OutputChromaOffset < MinChroma)) ||
       (Yuy2 && In->OutputChromaOffset != 0u))
      return jpeg_fail(Err, VCODEC_JPEG_REJ_OUTPUT, "output_chroma_offset",
                       In->OutputChromaOffset);

   for (uint32_t i = 1; i < 4u; i++)
      if (Pp->scanSize[i] != 0u)
         return jpeg_fail(Err, VCODEC_JPEG_REJ_MULTI_SCAN, "pp.scan_size", i);

   if ((In->StreamGpu & 15u) != 0u)
      return jpeg_fail(Err, VCODEC_JPEG_REJ_ALIGN, "stream_gpu", In->StreamGpu);
   if ((In->TableGpu & 63u) != 0u)
      return jpeg_fail(Err, VCODEC_JPEG_REJ_ALIGN, "table_gpu", In->TableGpu);

   Ret = vcodec_jpeg_sos_parse(In->StreamCpu, In->StreamLength, Pp->scanOffset[0], &Sos, Err);
   if (Ret != VCODEC_JPEG_OK)
      return Ret;

   if (Sos.Ns != Pp->numComponents)
      return jpeg_fail(Err, VCODEC_JPEG_REJ_SOS_PARAM, "sos.ns", Sos.Ns);
   if (Sos.Ss != 0u)
      return jpeg_fail(Err, VCODEC_JPEG_REJ_SOS_PARAM, "sos.ss", Sos.Ss);
   if (Sos.Se != 63u)
      return jpeg_fail(Err, VCODEC_JPEG_REJ_SOS_PARAM, "sos.se", Sos.Se);
   if (Sos.AhAl != 0u)
      return jpeg_fail(Err, VCODEC_JPEG_REJ_SOS_PARAM, "sos.ahal", Sos.AhAl);
   for (uint32_t j = 0; j < Pp->numComponents; j++) {
      if (Sos.Cs[j] != Pp->componentIdentifier[j])
         return jpeg_fail(Err, VCODEC_JPEG_REJ_SOS_PARAM, "sos.component_id", Sos.Cs[j]);
      if ((Sos.TdTa[j] >> 4) > 1u || (Sos.TdTa[j] & 15u) > 1u)
         return jpeg_fail(Err, VCODEC_JPEG_REJ_SOS_PARAM, "sos.table", Sos.TdTa[j]);
   }

   /* DXVA 的码流不必从 SOI 起；只有逐段走读得到 SOF 时才核对，读不到不猜采样。 */
   if (vcodec_jpeg_sof_walk(In->StreamCpu, Pp->scanOffset[0], &Sof)) {
      if (Sof.Marker != 0xC0u)
         return jpeg_fail(Err, VCODEC_JPEG_REJ_SOF, "sof.marker", Sof.Marker);
      if (Sof.Precision != 8u)
         return jpeg_fail(Err, VCODEC_JPEG_REJ_SOF, "sof.precision", Sof.Precision);
      if (Sof.Nf != Pp->numComponents)
         return jpeg_fail(Err, VCODEC_JPEG_REJ_SOF, "sof.components", Sof.Nf);
      if (Pp->numComponents == 3u) {
         uint32_t H0 = In->Sampling == VCODEC_JPEG_SAMP_444 ? 1u : 2u;
         uint32_t V0 = In->Sampling == VCODEC_JPEG_SAMP_420 ? 2u : 1u;

         if (Sof.H[1] != 1u || Sof.V[1] != 1u || Sof.H[2] != 1u || Sof.V[2] != 1u ||
             Sof.H[0] != H0 || Sof.V[0] != V0) {
            uint32_t Value = ((uint32_t)Sof.H[0] << 12) | ((uint32_t)Sof.V[0] << 8) |
                             ((uint32_t)Sof.H[1] << 4) | Sof.V[1];
            return jpeg_fail(Err, VCODEC_JPEG_REJ_SOF, "sof.sampling", Value);
         }
      }
   }

   for (uint32_t j = 0; j < Pp->numComponents; j++) {
      uint32_t Sel = Pp->quantizationTableSelector[j];

      if (Sel > 3u || (In->Qm == NULL && Sel > 1u))
         return jpeg_fail(Err, VCODEC_JPEG_REJ_QTABLE, "pp.qtable_selector", Sel);
      if (In->Qm != NULL) {
         uint32_t NonZero = 0;

         for (uint32_t i = 0; i < 64u; i++)
            NonZero |= In->Qm->quantvals[Sel][i];
         if (NonZero == 0u)
            return jpeg_fail(Err, VCODEC_JPEG_REJ_QTABLE, "qmatrix.empty", Sel);
      }
   }

   if (In->Huff != NULL) {
      for (uint32_t j = 0; j < Pp->numComponents; j++) {
         uint32_t Td = Sos.TdTa[j] >> 4;
         uint32_t Ta = Sos.TdTa[j] & 15u;

         Ret = jpeg_check_huffman(In->Huff->bits_dc[Td], 12u, Td, "huffman.dc_count", Err);
         if (Ret != VCODEC_JPEG_OK)
            return Ret;
         Ret = jpeg_check_huffman(In->Huff->bits_ac[Ta], 162u, 0x10u | Ta,
                                  "huffman.ac_count", Err);
         if (Ret != VCODEC_JPEG_OK)
            return Ret;
      }
   }

   if (Pp->scanSize[0] != 0u) {
      uint64_t ScanEnd = (uint64_t)Pp->scanOffset[0] + Pp->scanSize[0];
      AppendAt = ScanEnd < In->StreamLength ? (uint32_t)ScanEnd : In->StreamLength;
   } else {
      AppendAt = In->StreamLength;
   }
   Ret = vcodec_jpeg_tail(In->StreamCpu, In->StreamLength, In->StreamCapacity,
                          Sos.EntropyOffset, AppendAt, &DataEnd, &Appended, Err);
   if (Ret != VCODEC_JPEG_OK)
      return Ret;

   vcodec_jpeg_tbl_write(Pp, In->Qm, In->Huff, &Sos, In->TableCpu);
   vcodec_jpeg_regs(In, &Sos, DataEnd, Regs);

   vcodec_wtab_init(Priv, VCODEC_WTAB_FMT_JPEG);
   for (uint32_t i = 0; i < 17u; i++) {
      uint32_t Reg = 4u * (i + 1u);
      uint32_t Value = Regs[i];
      uint32_t WRet;

      if (Value != 0u && vcodec_wtab_is_addr(VCODEC_WTAB_FMT_JPEG, (uint16_t)Reg) == 1u)
         WRet = vcodec_wtab_add_addr(Priv, (uint16_t)Reg, Value, &WErr);
      else
         WRet = vcodec_wtab_add(Priv, (uint16_t)Reg, Value, &WErr);
      if (WRet != VCODEC_WTAB_OK)
         return jpeg_wtab_fail(Err, &WErr, Reg);
   }

   Ret = vcodec_wtab_finish(Priv, In->ResvStart, In->ResvSize, &WErr);
   if (Ret != VCODEC_WTAB_OK)
      return jpeg_wtab_fail(Err, &WErr, WErr.Reg);

   if (Out != NULL) {
      Out->Gray = Pp->numComponents == 1u;
      Out->EntropyOffset = Sos.EntropyOffset;
      Out->EoiAppended = Appended;
   }
   return VCODEC_JPEG_OK;
}
