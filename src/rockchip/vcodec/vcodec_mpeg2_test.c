/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * MPEG-1/2 量化表、寄存器映像、入口与公共 Z 字形表的主机单测。
 *
 * 量化表的期望值取自参考实现 vlleg_ref.py 的输出
 * vlleg_ref.out.txt 第 2 节（CRC32 一列）：Q0 是缺省表的初值抄出，Q1～Q4 按
 * DXVA bNewQmatrix 规则串成一条链（Q1 之后只比较、Q2 改帧间、Q3 交 NULL、
 * Q4 四张全换），Q5 核只取低 8 位；Q1 的两张矩阵取 tcela-6.bits 第一个序列
 * 头载入的真码流矩阵（码流次序就是 Z 字形次序，帧内那张恰好等于缺省帧内矩
 * 阵），Q4 另用四张各不相同的表核重排的方向。
 *
 * 映像的期望值取自同脚本的输出第 3 节与开发板实测厂商 MPP hal_m2vd_vdpu2 的输出：
 * A～E 六个用例与 matrixbench 716x236 第 0、1 幅的四组输入各核全部 109 项，其中
 * 17 个非 0 项逐项给出，其余 92 项必须为 0；dec_mode 另核五组。DXVA 结构的大小
 * 核 SDK 头文件的打包（#pragma pack(1)）。
 *
 * 入口的三个端到端用例用 A 与 D 的输入：发出的写表逐条与同脚本第 3 节的映像
 * 相同，量化表核 CRC32，状态只在成功时更新；其余用例核每条拒绝的原因码、字
 * 段名与取值，并核拒绝之后状态不变。
 * 文档：VID-REG-LEGCY
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vcodec_mpeg2.h"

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

/* CRC-32（IEEE 802.3，与 zlib 的 crc32 同一算法）：参考实现用 zlib.crc32 算期
 * 望，单测要用同一算法才能比。 */
static uint32_t
crc32_buf (const uint8_t *Buf, uint32_t Len)
{
   uint32_t Crc = 0xFFFFFFFFu;

   for (uint32_t i = 0; i < Len; i++) {
      Crc ^= Buf[i];
      for (uint32_t b = 0; b < 8u; b++)
         Crc = (Crc >> 1) ^ ((Crc & 1u) ? 0xEDB88320u : 0u);
   }
   return Crc ^ 0xFFFFFFFFu;
}

/* tcela-6.bits 第一个序列头的两张矩阵（码流次序 = Z 字形次序），脚本生成，不手改。 */
static const uint16_t tcela6_intra_zz[64] = { 8, 16, 16, 19, 16, 19, 22, 22, 22, 22, 22, 22, 26, 24, 26, 27, 27, 27, 26, 26, 26, 26, 27, 27, 27, 29, 29, 29, 34, 34, 34, 29, 29, 29, 27, 27, 29, 29, 32, 32, 34, 34, 37, 38, 37, 35, 35, 34, 35, 38, 38, 40, 40, 40, 48, 48, 46, 46, 56, 56, 58, 69, 69, 83 };
static const uint16_t tcela6_inter_zz[64] = { 16, 17, 17, 19, 18, 19, 20, 20, 20, 20, 22, 21, 22, 21, 22, 23, 23, 24, 23, 24, 23, 25, 25, 26, 25, 26, 24, 25, 26, 26, 27, 27, 28, 27, 27, 26, 28, 29, 29, 30, 29, 29, 28, 31, 31, 32, 31, 32, 30, 33, 34, 33, 34, 33, 36, 35, 36, 35, 38, 39, 38, 41, 40, 43 };

/* Q1 用例的输入：bNewQmatrix = {1,1,0,0}，亮度两张交 tcela-6 的矩阵。 */
static void
fill_qm_tcela6 (DXVA_QmatrixData *Qm)
{
   memset(Qm, 0, sizeof(*Qm));
   Qm->bNewQmatrix[0] = 1;
   Qm->bNewQmatrix[1] = 1;
   memcpy(Qm->Qmatrix[0], tcela6_intra_zz, sizeof(tcela6_intra_zz));
   memcpy(Qm->Qmatrix[1], tcela6_inter_zz, sizeof(tcela6_inter_zz));
}

/* Q4 用例的输入：四张全换，第 k 张第 i 项 = k*10 + i%5 + 1。 */
static void
fill_qm_pattern (DXVA_QmatrixData *Qm)
{
   memset(Qm, 0, sizeof(*Qm));
   for (uint32_t k = 0; k < 4u; k++) {
      Qm->bNewQmatrix[k] = 1;
      for (uint32_t i = 0; i < 64u; i++)
         Qm->Qmatrix[k][i] = (WORD)(k * 10u + i % 5u + 1u);
   }
}

/* SDK 头文件的结构大小：DXVA 1.0 的 MPEG-2 三个结构都在 #pragma pack(1) 区内，
 * 大小是 516、44、22 字节；打包一变，量化矩阵的下标与片表字段都会错位。 */
static void
case_dxr_sizes (void)
{
   CHECK(sizeof(DXVA_QmatrixData) == 516u,
         "sizeof DXVA_QmatrixData %u, expected 516", (unsigned)sizeof(DXVA_QmatrixData));
   CHECK(sizeof(DXVA_PictureParameters) == 44u,
         "sizeof DXVA_PictureParameters %u, expected 44", (unsigned)sizeof(DXVA_PictureParameters));
   CHECK(sizeof(DXVA_SliceInfo) == 22u,
         "sizeof DXVA_SliceInfo %u, expected 22", (unsigned)sizeof(DXVA_SliceInfo));
}

/* Q0：初值直接是缺省表（帧内两张缺省帧内矩阵、帧间两张全 16），写出 256 字节
 * 不分支于 HaveQm。 */
static void
case_q0 (void)
{
   VCODEC_MPEG2_STATE State;
   uint8_t Out[VCODEC_MPEG2_QTABLE_SIZE];

   vcodec_mpeg2_state_init(&State);
   CHECK(State.HaveQm == 0, "HaveQm after init %u, expected 0", (unsigned)State.HaveQm);
   CHECK(State.Qm[0][0] == 8 && State.Qm[1][0] == 16 && State.Qm[2][0] == 8 && State.Qm[3][0] == 16,
         "init first item of the four tables %u %u %u %u, expected 8 16 8 16",
         (unsigned)State.Qm[0][0], (unsigned)State.Qm[1][0],
         (unsigned)State.Qm[2][0], (unsigned)State.Qm[3][0]);

   vcodec_mpeg2_qm_write(&State, Out);
   CHECK(crc32_buf(Out, sizeof(Out)) == 0xE58BD766u,
         "Q0 crc32 0x%08X, expected 0xE58BD766", crc32_buf(Out, sizeof(Out)));
   CHECK(Out[0] == 8, "Q0 [0] %u, expected 8", (unsigned)Out[0]);
   CHECK(Out[63] == 83, "Q0 [63] %u, expected 83", (unsigned)Out[63]);
   CHECK(Out[64] == 16, "Q0 [64] %u, expected 16", (unsigned)Out[64]);
   CHECK(Out[128] == 8, "Q0 [128] %u, expected 8", (unsigned)Out[128]);
   CHECK(Out[192] == 16, "Q0 [192] %u, expected 16", (unsigned)Out[192]);
}

/* Q1～Q4 串成一条链：收 tcela-6 两张、再改帧间、再交 NULL、再四张全换。 */
static void
case_q1_to_q4 (void)
{
   VCODEC_MPEG2_STATE State;
   uint8_t Out[VCODEC_MPEG2_QTABLE_SIZE];
   uint8_t Prev[VCODEC_MPEG2_QTABLE_SIZE];
   DXVA_QmatrixData Qm;

   vcodec_mpeg2_state_init(&State);

   /* Q1：亮度两张换 tcela-6，色度两张随亮度（标志 0、亮度标志 1）。 */
   fill_qm_tcela6(&Qm);
   vcodec_mpeg2_qm_update(&State, &Qm);
   CHECK(State.HaveQm == 1, "Q1 HaveQm %u, expected 1", (unsigned)State.HaveQm);
   vcodec_mpeg2_qm_write(&State, Out);
   CHECK(crc32_buf(Out, sizeof(Out)) == 0x52E5916Cu,
         "Q1 crc32 0x%08X, expected 0x52E5916C", crc32_buf(Out, sizeof(Out)));
   CHECK(memcmp(Out + 128, Out, 128u) == 0, "Q1 chroma tables differ from luma tables");
   CHECK(Out[64] == 16 && Out[65] == 17 && Out[66] == 19 && Out[67] == 20 &&
         Out[68] == 22 && Out[69] == 23 && Out[70] == 25 && Out[71] == 26,
         "Q1 inter raster [64..71] %u %u %u %u %u %u %u %u, expected 16 17 19 20 22 23 25 26",
         (unsigned)Out[64], (unsigned)Out[65], (unsigned)Out[66], (unsigned)Out[67],
         (unsigned)Out[68], (unsigned)Out[69], (unsigned)Out[70], (unsigned)Out[71]);
   memcpy(Prev, Out, sizeof(Out));

   /* Q2：帧间亮度换全 20，帧内两张保持，帧间色度随亮度取全 20。 */
   memset(&Qm, 0, sizeof(Qm));
   Qm.bNewQmatrix[1] = 1;
   memset(Qm.Qmatrix[1], 20, sizeof(Qm.Qmatrix[1]));
   vcodec_mpeg2_qm_update(&State, &Qm);
   vcodec_mpeg2_qm_write(&State, Out);
   CHECK(State.HaveQm == 1, "Q2 HaveQm %u, expected 1", (unsigned)State.HaveQm);
   CHECK(crc32_buf(Out, sizeof(Out)) == 0x8F71766Du,
         "Q2 crc32 0x%08X, expected 0x8F71766D", crc32_buf(Out, sizeof(Out)));
   CHECK(memcmp(Out, Prev, 64u) == 0, "Q2 intra luma changed");
   CHECK(memcmp(Out + 128, Prev + 128, 64u) == 0, "Q2 intra chroma changed");
   for (uint32_t i = 64; i < 128u; i++)
      CHECK(Out[i] == 20, "Q2 inter luma [%u] %u, expected 20", (unsigned)i, (unsigned)Out[i]);
   for (uint32_t i = 192; i < 256u; i++)
      CHECK(Out[i] == 20, "Q2 inter chroma [%u] %u, expected 20", (unsigned)i, (unsigned)Out[i]);
   memcpy(Prev, Out, sizeof(Out));

   /* Q3：交 NULL（本帧没交）时状态不变。 */
   vcodec_mpeg2_qm_update(&State, NULL);
   vcodec_mpeg2_qm_write(&State, Out);
   CHECK(State.HaveQm == 1, "Q3 HaveQm %u, expected 1", (unsigned)State.HaveQm);
   CHECK(memcmp(Out, Prev, sizeof(Out)) == 0, "Q3 state changed on NULL qmatrix");

   /* Q4：四张全换，核重排的方向（光栅 2 来自 Z 字形第 5 项）。 */
   fill_qm_pattern(&Qm);
   vcodec_mpeg2_qm_update(&State, &Qm);
   vcodec_mpeg2_qm_write(&State, Out);
   CHECK(State.HaveQm == 1, "Q4 HaveQm %u, expected 1", (unsigned)State.HaveQm);
   CHECK(crc32_buf(Out, sizeof(Out)) == 0x1ECA6051u,
         "Q4 crc32 0x%08X, expected 0x1ECA6051", crc32_buf(Out, sizeof(Out)));
   CHECK(Out[0] == 1 && Out[1] == 2 && Out[2] == 1 && Out[3] == 2,
         "Q4 [0..3] %u %u %u %u, expected 1 2 1 2",
         (unsigned)Out[0], (unsigned)Out[1], (unsigned)Out[2], (unsigned)Out[3]);
   CHECK(Out[64] == 11, "Q4 [64] %u, expected 11", (unsigned)Out[64]);
   CHECK(Out[128] == 21, "Q4 [128] %u, expected 21", (unsigned)Out[128]);
   CHECK(Out[192] == 31, "Q4 [192] %u, expected 31", (unsigned)Out[192]);
}

/* Q5：Qmatrix 是 WORD，只取低 8 位。 */
static void
case_q5 (void)
{
   VCODEC_MPEG2_STATE State;
   uint8_t Out[VCODEC_MPEG2_QTABLE_SIZE];
   DXVA_QmatrixData Qm;

   vcodec_mpeg2_state_init(&State);
   memset(&Qm, 0, sizeof(Qm));
   Qm.bNewQmatrix[0] = 1;
   Qm.bNewQmatrix[1] = 1;
   memset(Qm.Qmatrix[0], 0xFF, sizeof(Qm.Qmatrix[0]));
   memset(Qm.Qmatrix[1], 0x10, sizeof(Qm.Qmatrix[1]));
   for (uint32_t i = 0; i < 64u; i++) {
      Qm.Qmatrix[0][i] = 0x1FF;
      Qm.Qmatrix[1][i] = 0x110;
   }
   vcodec_mpeg2_qm_update(&State, &Qm);
   vcodec_mpeg2_qm_write(&State, Out);
   CHECK(Out[0] == 0xFF, "Q5 [0] 0x%02X, expected 0xFF", (unsigned)Out[0]);
   CHECK(Out[64] == 0x10, "Q5 [64] 0x%02X, expected 0x10", (unsigned)Out[64]);
}

/* 原因码的短名，0～12 逐个核，13（REJ_TOTAL）与更大的码回 "?"。 */
static void
case_reason_name (void)
{
   static const char *const names[VCODEC_MPEG2_REJ_TOTAL] = {
      "OK", "POINTER", "MODE", "CHROMA", "STRUCTURE", "SIZE",
      "SLICE_COUNT", "SLICE_RANGE", "SLICE_CHOP", "START_BIT",
      "ALIGN", "SURFACE", "WTAB",
   };

   for (uint32_t i = 0; i < VCODEC_MPEG2_REJ_TOTAL; i++)
      CHECK(strcmp(vcodec_mpeg2_reason_name(i), names[i]) == 0,
            "reason name %u is %s, expected %s", (unsigned)i,
            vcodec_mpeg2_reason_name(i), names[i]);
   CHECK(strcmp(vcodec_mpeg2_reason_name(VCODEC_MPEG2_REJ_TOTAL), "?") == 0,
         "reason name %u is %s, expected ?",
         (unsigned)VCODEC_MPEG2_REJ_TOTAL, vcodec_mpeg2_reason_name(VCODEC_MPEG2_REJ_TOTAL));
}

/* 公共 Z 字形表：前 8 项、末项与 0～63 的排列。 */
static void
case_zigzag (void)
{
   static const uint8_t Head[8] = { 0, 1, 8, 16, 9, 2, 3, 10 };
   uint8_t Seen[64];

   for (uint32_t i = 0; i < 8u; i++)
      CHECK(vcodec_vdpu121_zigzag[i] == Head[i],
            "zigzag [%u] %u, expected %u", (unsigned)i,
            (unsigned)vcodec_vdpu121_zigzag[i], (unsigned)Head[i]);
   CHECK(vcodec_vdpu121_zigzag[63] == 63, "zigzag [63] %u, expected 63",
         (unsigned)vcodec_vdpu121_zigzag[63]);

   memset(Seen, 0, sizeof(Seen));
   for (uint32_t i = 0; i < 64u; i++) {
      CHECK(vcodec_vdpu121_zigzag[i] < 64u, "zigzag [%u] out of range: %u",
            (unsigned)i, (unsigned)vcodec_vdpu121_zigzag[i]);
      CHECK(Seen[vcodec_vdpu121_zigzag[i]] == 0, "zigzag [%u] repeats %u",
            (unsigned)i, (unsigned)vcodec_vdpu121_zigzag[i]);
      Seen[vcodec_vdpu121_zigzag[i]] = 1;
   }
}

/* 映像用例共用的表面表：DXVA 表面号 0、1、2、5、6、7 有原生缓冲，其余为 0
 * （脚本 vlleg_ref.out.txt 第 3 节标题行的表面地址）。 */
static VCODEC_VDPU121_SURFACE img_surfaces[VCODEC_VDPU121_MAX_SURFACES];

static void
init_img_surfaces (void)
{
   memset(img_surfaces, 0, sizeof(img_surfaces));
   img_surfaces[0].Luma = 0x25000000u;
   img_surfaces[1].Luma = 0x21000000u;
   img_surfaces[2].Luma = 0x20000000u;
   img_surfaces[5].Luma = 0x22000000u;
   img_surfaces[6].Luma = 0x23000000u;
   img_surfaces[7].Luma = 0x24000000u;
}

/* 映像用例的 DXVA_PictureParameters：结构清 0 后填映像用到的字段；bChromaFormat
 * 给 1（4:2:0，MPEG-2 的真实取值），其余未提到的字段保持 0——0 是 PCE 里
 * "未使用"一类的合法取值（DXVA 说明页：PCE 对非 MPEG-2 码流不用且为 0）。 */
static void
fill_pp (DXVA_PictureParameters *Pp, uint32_t W1, uint32_t H1, uint32_t Struct,
         uint32_t Second, uint32_t Intra, uint32_t Bpred, uint32_t MvPrec,
         uint32_t Cur, uint32_t FwdIdx, uint32_t BwdIdx, uint32_t Pce,
         uint32_t Fcodes)
{
   memset(Pp, 0, sizeof(*Pp));
   Pp->wDecodedPictureIndex = (WORD)Cur;
   Pp->wForwardRefPictureIndex = (WORD)FwdIdx;
   Pp->wBackwardRefPictureIndex = (WORD)BwdIdx;
   Pp->wPicWidthInMBminus1 = (WORD)W1;
   Pp->wPicHeightInMBminus1 = (WORD)H1;
   Pp->bPicStructure = (BYTE)Struct;
   Pp->bSecondField = (BYTE)Second;
   Pp->bPicIntra = (BYTE)Intra;
   Pp->bPicBackwardPrediction = (BYTE)Bpred;
   Pp->bMVprecisionAndChromaRelation = (BYTE)MvPrec;
   Pp->bChromaFormat = 1;
   Pp->wBitstreamFcodes = (WORD)Fcodes;
   Pp->wBitstreamPCEelements = (WORD)Pce;
}

/* 片表的一项：只有位置（字节）与位长进入映像，其余字段硬件不用。 */
static void
fill_slice (DXVA_SliceInfo *Si, uint32_t Loc, uint32_t Bits)
{
   memset(Si, 0, sizeof(*Si));
   Si->dwSliceDataLocation = Loc;
   Si->dwSliceBitsInBuffer = Bits;
}

/* 映像用例的入口输入：码流与量化表地址、表面表按脚本第 3 节的标题行。 */
static void
fill_in (VCODEC_MPEG2_BUILD_IN *In, const DXVA_PictureParameters *Pp,
         const DXVA_SliceInfo *Slices, uint32_t SliceCount, uint32_t Mode)
{
   memset(In, 0, sizeof(*In));
   In->Pp = Pp;
   In->Slices = Slices;
   In->SliceCount = SliceCount;
   In->Mode = Mode;
   In->StreamGpu = 0x10000000u;
   In->Surfaces = img_surfaces;
   In->QtableGpu = 0x30000040u;
}

/* 核一幅映像的全部 109 项：Exp 是寄存器号与值的成对表（脚本第 3 节的非 0
 * 项，每用例 17 项），逐项相同；其余项必须为 0——映像先填噪声再算，img_init
 * 的整块清 0 漏一处就会在这里爆出来。 */
static void
check_img (const char *Name, const VCODEC_MPEG2_BUILD_IN *In,
           const VCODEC_VDPU121_LAYOUT *L, uint32_t DecMode,
           const uint32_t *Exp, uint32_t ExpCount)
{
   VCODEC_VDPU121_IMG Img;
   uint8_t Seen[VDPU121_REG_COUNT];

   memset(&Img, 0xAA, sizeof(Img));
   vcodec_mpeg2_img(In, DecMode, L, &Img);

   memset(Seen, 0, sizeof(Seen));
   for (uint32_t k = 0; k + 1u < ExpCount; k += 2u) {
      uint32_t Reg = Exp[k];
      uint32_t Val = Exp[k + 1u];
      CHECK(Reg >= VDPU121_REG_FIRST && Reg <= VDPU121_REG_LAST,
            "%s expected register %u out of range", Name, (unsigned)Reg);
      CHECK(Img.R[VCODEC_VDPU121_IMG_INDEX(Reg)] == Val,
            "%s R%u 0x%08X, expected 0x%08X", Name, (unsigned)Reg,
            (unsigned)Img.R[VCODEC_VDPU121_IMG_INDEX(Reg)], (unsigned)Val);
      Seen[VCODEC_VDPU121_IMG_INDEX(Reg)] = 1;
   }
   for (uint32_t i = 0; i < VDPU121_REG_COUNT; i++) {
      if (!Seen[i])
         CHECK(Img.R[i] == 0, "%s R%u 0x%08X, expected 0", Name,
               (unsigned)(i + VDPU121_REG_FIRST), (unsigned)Img.R[i]);
   }
}

/* dec_mode 的五组：MPEG2 与 MPEG1 直接判（Pp 只在 BOTH 时读，给 NULL 也不得
 * 解引用）；BOTH 按 PCE 的 picture_structure（bit13:12）判，0 是 MPEG-1。 */
static void
case_dec_mode (void)
{
   DXVA_PictureParameters Pp;

   memset(&Pp, 0, sizeof(Pp));
   CHECK(vcodec_mpeg2_dec_mode(VCODEC_MPEG2_MODE_MPEG2, NULL) == VDPU121_DEC_MODE_MPEG2,
         "dec_mode MPEG2 %u, expected 5",
         (unsigned)vcodec_mpeg2_dec_mode(VCODEC_MPEG2_MODE_MPEG2, NULL));
   CHECK(vcodec_mpeg2_dec_mode(VCODEC_MPEG2_MODE_MPEG1, NULL) == VDPU121_DEC_MODE_MPEG1,
         "dec_mode MPEG1 %u, expected 6",
         (unsigned)vcodec_mpeg2_dec_mode(VCODEC_MPEG2_MODE_MPEG1, NULL));
   CHECK(vcodec_mpeg2_dec_mode(VCODEC_MPEG2_MODE_BOTH, &Pp) == VDPU121_DEC_MODE_MPEG1,
         "dec_mode BOTH PCE 0 %u, expected 6",
         (unsigned)vcodec_mpeg2_dec_mode(VCODEC_MPEG2_MODE_BOTH, &Pp));
   Pp.wBitstreamPCEelements = 0x3000u;
   CHECK(vcodec_mpeg2_dec_mode(VCODEC_MPEG2_MODE_BOTH, &Pp) == VDPU121_DEC_MODE_MPEG2,
         "dec_mode BOTH PCE 0x3000 %u, expected 5",
         (unsigned)vcodec_mpeg2_dec_mode(VCODEC_MPEG2_MODE_BOTH, &Pp));
   Pp.wBitstreamPCEelements = 0x1000u;
   CHECK(vcodec_mpeg2_dec_mode(VCODEC_MPEG2_MODE_BOTH, &Pp) == VDPU121_DEC_MODE_MPEG2,
         "dec_mode BOTH PCE 0x1000 %u, expected 5",
         (unsigned)vcodec_mpeg2_dec_mode(VCODEC_MPEG2_MODE_BOTH, &Pp));
}

/* A：MPEG-2 P 帧图 720x480，三片，片位置不在缓冲起点（第一片在字节 13，8 字
 * 节对齐基准为 8）。 */
static void
case_img_a (void)
{
   static const uint32_t Exp[] = {
      50, 0x00000100u, 51, 0x02000C21u, 52, 0x00100000u, 53, 0x00000005u,
      54, 0x0000003Fu, 56, 0x00100000u, 57, 0x00024030u, 61, 0x30000040u,
      63, 0x20000000u, 64, 0x10000008u, 120, 0x1680F020u, 122, 0xA1000007u,
      131, 0x21000000u, 134, 0x20000000u, 135, 0x20000000u, 136, 0x000117FEu,
      148, 0x21000000u,
   };
   DXVA_PictureParameters Pp;
   DXVA_SliceInfo Si[3];
   VCODEC_MPEG2_BUILD_IN In;
   VCODEC_VDPU121_LAYOUT L;

   fill_pp(&Pp, 44, 29, 3, 0, 0, 0, 0, 2, 1, 0xFFFF, 0x7D90, 0x22FF);
   fill_slice(&Si[0], 13, 8000);
   fill_slice(&Si[1], 1013, 7200);
   fill_slice(&Si[2], 1913, 9600);
   fill_in(&In, &Pp, Si, 3, VCODEC_MPEG2_MODE_MPEG2);
   CHECK(vcodec_vdpu121_layout(45u * 16u, 30u * 16u, &L) == VCODEC_VDPU121_OK,
         "A layout rejected");
   check_img("A", &In, &L, VDPU121_DEC_MODE_MPEG2, Exp,
             (uint32_t)(sizeof(Exp) / sizeof(Exp[0])));
}

/* B：MPEG-2 P 底场、第二场（bPicStructure 2、bSecondField 1）：输出加一行、
 * 131 取当前帧 148 取前向；宏块高按整帧计（帧高 2 x 15 x 16）。 */
static void
case_img_b (void)
{
   static const uint32_t Exp[] = {
      50, 0x00000100u, 51, 0x020001F4u, 52, 0x00100000u, 53, 0x00000005u,
      54, 0x0000003Fu, 56, 0x00100000u, 57, 0x00034030u, 61, 0x30000040u,
      63, 0x200002D0u, 64, 0x10000000u, 120, 0x1680F060u, 122, 0x00000008u,
      131, 0x20000000u, 134, 0x20000000u, 135, 0x20000000u, 136, 0x00099FFEu,
      148, 0x21000000u,
   };
   DXVA_PictureParameters Pp;
   DXVA_SliceInfo Si;
   VCODEC_MPEG2_BUILD_IN In;
   VCODEC_VDPU121_LAYOUT L;

   fill_pp(&Pp, 44, 14, 2, 1, 0, 0, 0, 2, 1, 0xFFFF, 0xA840, 0x33FF);
   fill_slice(&Si, 0, 4000);
   fill_in(&In, &Pp, &Si, 1, VCODEC_MPEG2_MODE_MPEG2);
   CHECK(vcodec_vdpu121_layout(45u * 16u, 15u * 2u * 16u, &L) == VCODEC_VDPU121_OK,
         "B layout rejected");
   check_img("B", &In, &L, VDPU121_DEC_MODE_MPEG2, Exp,
             (uint32_t)(sizeof(Exp) / sizeof(Exp[0])));
}

/* B2：MPEG-2 P 顶场、第二场（bPicStructure 1）：131 取前向 148 取当前帧，输
 * 出不加行。 */
static void
case_img_b2 (void)
{
   static const uint32_t Exp[] = {
      50, 0x00000100u, 51, 0x020001F4u, 52, 0x00100000u, 53, 0x00000005u,
      54, 0x0000003Fu, 56, 0x00100000u, 57, 0x00036030u, 61, 0x30000040u,
      63, 0x20000000u, 64, 0x10000000u, 120, 0x1680F000u, 122, 0x00000004u,
      131, 0x21000000u, 134, 0x20000000u, 135, 0x20000000u, 136, 0x00019FFEu,
      148, 0x20000000u,
   };
   DXVA_PictureParameters Pp;
   DXVA_SliceInfo Si;
   VCODEC_MPEG2_BUILD_IN In;
   VCODEC_VDPU121_LAYOUT L;

   fill_pp(&Pp, 44, 14, 1, 1, 0, 0, 0, 2, 1, 0xFFFF, 0x5000, 0x33FF);
   fill_slice(&Si, 0, 4000);
   fill_in(&In, &Pp, &Si, 1, VCODEC_MPEG2_MODE_MPEG2);
   CHECK(vcodec_vdpu121_layout(45u * 16u, 15u * 2u * 16u, &L) == VCODEC_VDPU121_OK,
         "B2 layout rejected");
   check_img("B2", &In, &L, VDPU121_DEC_MODE_MPEG2, Exp,
             (uint32_t)(sizeof(Exp) / sizeof(Exp[0])));
}

/* B3：场图的 top_field_first（寄存器 120 bit5）按场对的次序写，不取 PCE 的
 * bit11。ISO/IEC 13818-2 第 6.3.10 节把场图的这一位钉成 0，四幅场图的码流值
 * 因此全 0；硬件要的是"这对场哪一场先"——VDPU121 没有色度地址寄存器，底场的
 * 色度起始行由硬件按这一位自己算（见 vcodec_mpeg2.c 里的映像注释与 MPP 的
 * m2vd_parser.c 第 795-807 行）。四组按"第一场是顶场就写 1、是底场就写 0，第二
 * 场与第一场同值"核；帧图的这一位就是场序，仍取码流原值。 */
static void
case_img_field_order (void)
{
   static const struct {
      uint32_t Struct;
      uint32_t Second;
      uint32_t Tff;
   } Field[4] = {
      { 1u, 0u, 1u },   /* 顶场先：第一场是顶场 */
      { 2u, 1u, 1u },   /* 顶场先：第二场是底场 */
      { 2u, 0u, 0u },   /* 底场先：第一场是底场 */
      { 1u, 1u, 0u },   /* 底场先：第二场是顶场 */
   };
   static const uint32_t FramePce[2] = { 0u, 1u };   /* 帧图的 PCE bit11 */
   VCODEC_VDPU121_IMG Img;
   DXVA_PictureParameters Pp;
   DXVA_SliceInfo Si;
   VCODEC_MPEG2_BUILD_IN In;
   VCODEC_VDPU121_LAYOUT L;

   CHECK(vcodec_vdpu121_layout(45u * 16u, 30u * 16u, &L) == VCODEC_VDPU121_OK,
         "B3 layout rejected");
   fill_slice(&Si, 0, 4000);

   for (uint32_t i = 0; i < 4u; i++) {
      uint32_t Pce = (Field[i].Struct << 12);   /* 场图的 bit11 为 0 */

      fill_pp(&Pp, 44, 29, Field[i].Struct, Field[i].Second, 1, 0, 0, 0,
              0xFFFF, 0xFFFF, Pce, 0x7777);
      fill_in(&In, &Pp, &Si, 1, VCODEC_MPEG2_MODE_MPEG2);
      memset(&Img, 0xAA, sizeof(Img));
      vcodec_mpeg2_img(&In, VDPU121_DEC_MODE_MPEG2, &L, &Img);
      CHECK(Img.R[VCODEC_VDPU121_IMG_INDEX(120)] ==
               (0x1680F000u | (Field[i].Tff << 5)),
            "B3 field %u structure %u second %u: R120 0x%08X, expected 0x%08X",
            (unsigned)i, (unsigned)Field[i].Struct, (unsigned)Field[i].Second,
            (unsigned)Img.R[VCODEC_VDPU121_IMG_INDEX(120)],
            (unsigned)(0x1680F000u | (Field[i].Tff << 5)));
   }

   for (uint32_t i = 0; i < 2u; i++) {
      uint32_t Pce = (3u << 12) | (FramePce[i] << 11) | (1u << 10);

      fill_pp(&Pp, 44, 29, 3u, 0u, 1, 0, 0, 0, 0xFFFF, 0xFFFF, Pce, 0x7777);
      fill_in(&In, &Pp, &Si, 1, VCODEC_MPEG2_MODE_MPEG2);
      memset(&Img, 0xAA, sizeof(Img));
      vcodec_mpeg2_img(&In, VDPU121_DEC_MODE_MPEG2, &L, &Img);
      CHECK(Img.R[VCODEC_VDPU121_IMG_INDEX(120)] ==
               (0x1680F000u | (FramePce[i] << 5)),
            "B3 frame picture PCE bit11 %u: R120 0x%08X, expected 0x%08X",
            (unsigned)FramePce[i],
            (unsigned)Img.R[VCODEC_VDPU121_IMG_INDEX(120)],
            (unsigned)(0x1680F000u | (FramePce[i] << 5)));
   }
}

/* B4：顶场先的场对，第二场 P 图的前向参考就是同一帧的第一场（DXVA 的 wForwardRefPictureIndex
 * 等于 wDecodedPictureIndex，开发板读数里就是 "forward 0x0000" 那一幅）。这一幅是 ct3-1 的
 * 寄存器来源：整组 109 项逐项给出，重点三处——寄存器 63 加一行（底场的亮度），四个参考都是
 * 当前帧的基址（不加行：参考场的行由硬件按场结构自己取），寄存器 120 的场序位与第一场同值。
 * 第二段把前向换到另一块表面，核 131 取当前、148 取前向这一对的分工（与 MPP 的 hal_m2vd_vdpu2.c
 * 第 259-270 行、主线 rockchip_vpu2_hw_mpeg2_dec.c 第 124-144 行同一张表）。 */
static void
case_img_second_field_ref (void)
{
   static const uint32_t Exp[] = {
      50, 0x00000100u, 51, 0x020003E8u, 52, 0x00100000u, 53, 0x00000005u,
      54, 0x0000003Fu, 56, 0x00100000u, 57, 0x00034030u, 61, 0x30000040u,
      63, 0x25000140u, 64, 0x10000000u, 120, 0x0A008020u,
      131, 0x25000000u, 134, 0x25000000u, 135, 0x25000000u, 136, 0x0003BBBEu,
      148, 0x25000000u,
   };
   DXVA_PictureParameters Pp;
   DXVA_SliceInfo Si;
   VCODEC_MPEG2_BUILD_IN In;
   VCODEC_VDPU121_LAYOUT L;
   VCODEC_VDPU121_IMG Img;

   fill_slice(&Si, 0, 8000);
   CHECK(vcodec_vdpu121_layout(20u * 16u, 8u * 2u * 16u, &L) == VCODEC_VDPU121_OK,
         "B4 layout rejected");
   CHECK(L.Pitch == 320u && L.MbHeight == 16u,
         "B4 layout pitch %u mb height %u, expected 320 and 16", (unsigned)L.Pitch,
         (unsigned)L.MbHeight);

   /* 第一场是顶场、第二场是底场：PCE 的 picture_structure 2、场图的 top_field_first 为 0。 */
   fill_pp(&Pp, 19, 7, 2, 1, 0, 0, 0, 0, 0, 0xFFFF, 0x2000, 0x7777);
   fill_in(&In, &Pp, &Si, 1, VCODEC_MPEG2_MODE_MPEG2);
   check_img("B4", &In, &L, VDPU121_DEC_MODE_MPEG2, Exp,
             (uint32_t)(sizeof(Exp) / sizeof(Exp[0])));

   /* 前向参考换到表面 1：131 是当前帧（同一帧的第一场），148 是前向参考，后向两个仍是当前帧。 */
   fill_pp(&Pp, 19, 7, 2, 1, 0, 0, 0, 0, 1, 0xFFFF, 0x2000, 0x7777);
   fill_in(&In, &Pp, &Si, 1, VCODEC_MPEG2_MODE_MPEG2);
   memset(&Img, 0xAA, sizeof(Img));
   vcodec_mpeg2_img(&In, VDPU121_DEC_MODE_MPEG2, &L, &Img);
   CHECK(Img.R[VCODEC_VDPU121_IMG_INDEX(131)] == 0x25000000u,
         "B4 forward on surface 1: R131 0x%08X, expected 0x25000000 (the current frame)",
         (unsigned)Img.R[VCODEC_VDPU121_IMG_INDEX(131)]);
   CHECK(Img.R[VCODEC_VDPU121_IMG_INDEX(148)] == 0x21000000u,
         "B4 forward on surface 1: R148 0x%08X, expected 0x21000000 (the forward reference)",
         (unsigned)Img.R[VCODEC_VDPU121_IMG_INDEX(148)]);
   CHECK(Img.R[VCODEC_VDPU121_IMG_INDEX(134)] == 0x25000000u &&
            Img.R[VCODEC_VDPU121_IMG_INDEX(135)] == 0x25000000u,
         "B4 forward on surface 1: R134/R135 0x%08X/0x%08X, expected the current frame",
         (unsigned)Img.R[VCODEC_VDPU121_IMG_INDEX(134)],
         (unsigned)Img.R[VCODEC_VDPU121_IMG_INDEX(135)]);

   /* 同一对的第一场（顶场 I 图）：63 不加行、57 的 topfield 位为 1（I 图 inter 位为 0）、四个参考都是
    * 当前帧，120 的场序位与第二场同值——顶场先的场对两支都写 1。 */
   fill_pp(&Pp, 19, 7, 1, 0, 1, 0, 0, 0, 0xFFFF, 0xFFFF, 0x1000, 0x7777);
   fill_in(&In, &Pp, &Si, 1, VCODEC_MPEG2_MODE_MPEG2);
   memset(&Img, 0xAA, sizeof(Img));
   vcodec_mpeg2_img(&In, VDPU121_DEC_MODE_MPEG2, &L, &Img);
   CHECK(Img.R[VCODEC_VDPU121_IMG_INDEX(57)] == 0x00032030u,
         "B4 first field: R57 0x%08X, expected 0x00032030 (top field, interlace, field mode, I picture)",
         (unsigned)Img.R[VCODEC_VDPU121_IMG_INDEX(57)]);
   CHECK(Img.R[VCODEC_VDPU121_IMG_INDEX(63)] == 0x25000000u,
         "B4 first field: R63 0x%08X, expected 0x25000000 (no line offset on the top field)",
         (unsigned)Img.R[VCODEC_VDPU121_IMG_INDEX(63)]);
   CHECK(Img.R[VCODEC_VDPU121_IMG_INDEX(120)] == 0x0A008020u,
         "B4 first field: R120 0x%08X, expected 0x0A008020 (the same field order as the second field)",
         (unsigned)Img.R[VCODEC_VDPU121_IMG_INDEX(120)]);
}

/* C：MPEG-2 B 帧图 1920x1088：前向取表面 5、后向取表面 6，f_code 四个半字节
 * 全 1，pic_b_e 与 pic_inter_e 同时为 1。 */
static void
case_img_c (void)
{
   static const uint32_t Exp[] = {
      50, 0x00000100u, 51, 0x02002715u, 52, 0x00100000u, 53, 0x00000005u,
      54, 0x0000003Fu, 56, 0x00100000u, 57, 0x0000C030u, 61, 0x30000040u,
      63, 0x24000000u, 64, 0x10000010u, 120, 0x3C022000u, 122, 0xA1000001u,
      131, 0x22000000u, 134, 0x23000000u, 135, 0x23000000u, 136, 0x0000888Eu,
      148, 0x22000000u,
   };
   DXVA_PictureParameters Pp;
   DXVA_SliceInfo Si;
   VCODEC_MPEG2_BUILD_IN In;
   VCODEC_VDPU121_LAYOUT L;

   fill_pp(&Pp, 119, 67, 3, 0, 0, 1, 0, 7, 5, 6, 0x3508, 0x1111);
   fill_slice(&Si, 21, 80000);
   fill_in(&In, &Pp, &Si, 1, VCODEC_MPEG2_MODE_MPEG2);
   CHECK(vcodec_vdpu121_layout(120u * 16u, 68u * 16u, &L) == VCODEC_VDPU121_OK,
         "C layout rejected");
   check_img("C", &In, &L, VDPU121_DEC_MODE_MPEG2, Exp,
             (uint32_t)(sizeof(Exp) / sizeof(Exp[0])));
}

/* D：MPEG-1 I 图 352x240：PCE 为 0，按 MPEG-1 的缺省写（frame_pred_frame_dct
 * 为 1，起始位来自片位置 4）；四个参考都是当前帧（缺失的参考 0xFFFF 不取表）。 */
static void
case_img_d (void)
{
   static const uint32_t Exp[] = {
      50, 0x00000100u, 51, 0x020007D4u, 52, 0x00100000u, 53, 0x00000006u,
      54, 0x0000003Fu, 56, 0x00100000u, 57, 0x00000030u, 61, 0x30000040u,
      63, 0x25000000u, 64, 0x10000000u, 120, 0x0B007800u, 122, 0x80000001u,
      131, 0x25000000u, 134, 0x25000000u, 135, 0x25000000u, 136, 0x0007FFFEu,
      148, 0x25000000u,
   };
   DXVA_PictureParameters Pp;
   DXVA_SliceInfo Si;
   VCODEC_MPEG2_BUILD_IN In;
   VCODEC_VDPU121_LAYOUT L;

   fill_pp(&Pp, 21, 14, 3, 0, 1, 0, 0, 0, 0xFFFF, 0xFFFF, 0, 0xFFFF);
   fill_slice(&Si, 4, 16000);
   fill_in(&In, &Pp, &Si, 1, VCODEC_MPEG2_MODE_MPEG1);
   CHECK(vcodec_vdpu121_layout(22u * 16u, 15u * 16u, &L) == VCODEC_VDPU121_OK,
         "D layout rejected");
   check_img("D", &In, &L, VDPU121_DEC_MODE_MPEG1, Exp,
             (uint32_t)(sizeof(Exp) / sizeof(Exp[0])));
}

/* E：MPEG-1 P 全像素 352x240（bMVprecisionAndChromaRelation 2）：mv_accuracy
 * 两方向为 0，f_code 前向取 bit15:12、后向取 bit7:4；码流长度跨两片。 */
static void
case_img_e (void)
{
   static const uint32_t Exp[] = {
      50, 0x00000100u, 51, 0x02000640u, 52, 0x00100000u, 53, 0x00000006u,
      54, 0x0000003Fu, 56, 0x00100000u, 57, 0x00004030u, 61, 0x30000040u,
      63, 0x25000000u, 64, 0x10000000u, 120, 0x0B007800u, 122, 0x00000001u,
      131, 0x21000000u, 134, 0x25000000u, 135, 0x25000000u, 136, 0x00019FF8u,
      148, 0x21000000u,
   };
   DXVA_PictureParameters Pp;
   DXVA_SliceInfo Si[2];
   VCODEC_MPEG2_BUILD_IN In;
   VCODEC_VDPU121_LAYOUT L;

   fill_pp(&Pp, 21, 14, 3, 0, 0, 0, 2, 0, 1, 0xFFFF, 0, 0x33FF);
   fill_slice(&Si[0], 0, 12000);
   fill_slice(&Si[1], 1500, 800);
   fill_in(&In, &Pp, Si, 2, VCODEC_MPEG2_MODE_MPEG1);
   CHECK(vcodec_vdpu121_layout(22u * 16u, 15u * 16u, &L) == VCODEC_VDPU121_OK,
         "E layout rejected");
   check_img("E", &In, &L, VDPU121_DEC_MODE_MPEG1, Exp,
             (uint32_t)(sizeof(Exp) / sizeof(Exp[0])));
}

/* F 与 F2：MPEG-2 逐行帧图 716x236（matrixbench 第 0 幅 I 图与第 1 幅 P 图，
 * 非 16 倍数尺寸，宏块 45x15，PCE 0x3418）。同时核 DXVA 片起点 0 与厂商 MPP
 * 包内片起点（第 0 幅偏移 17、第 1 幅偏移 18）两种输入：后者除内核最后并入的
 * R57 bit0 启动位外，全部 109 个寄存器的非地址字段与开发板实测厂商 MPP
 * hal_m2vd_vdpu2 的输出逐项相同（R51 为 0x0200428F / 0x02006DBA，R120 为
 * 0x16807800，R122 为 0x20000001 / 0x40000001，R136 为 0x0007FFFE /
 * 0x00019FFE）。 */
static void
case_img_matrixbench (void)
{
   static const uint32_t ExpF0Dxva[] = {
      50, 0x00000100u, 51, 0x0200428Eu, 52, 0x00100000u, 53, 0x00000005u,
      54, 0x0000003Fu, 56, 0x00100000u, 57, 0x00000030u, 61, 0x30000040u,
      63, 0x25000000u, 64, 0x10000000u, 120, 0x16807800u, 122, 0x00000001u,
      131, 0x25000000u, 134, 0x25000000u, 135, 0x25000000u, 136, 0x0007FFFEu,
      148, 0x25000000u,
   };
   static const uint32_t ExpF0Mpp[] = {
      50, 0x00000100u, 51, 0x0200428Fu, 52, 0x00100000u, 53, 0x00000005u,
      54, 0x0000003Fu, 56, 0x00100000u, 57, 0x00000030u, 61, 0x30000040u,
      63, 0x25000000u, 64, 0x10000010u, 120, 0x16807800u, 122, 0x20000001u,
      131, 0x25000000u, 134, 0x25000000u, 135, 0x25000000u, 136, 0x0007FFFEu,
      148, 0x25000000u,
   };
   static const uint32_t ExpF1Dxva[] = {
      50, 0x00000100u, 51, 0x02006DB8u, 52, 0x00100000u, 53, 0x00000005u,
      54, 0x0000003Fu, 56, 0x00100000u, 57, 0x00004030u, 61, 0x30000040u,
      63, 0x21000000u, 64, 0x10000000u, 120, 0x16807800u, 122, 0x00000001u,
      131, 0x25000000u, 134, 0x21000000u, 135, 0x21000000u, 136, 0x00019FFEu,
      148, 0x25000000u,
   };
   static const uint32_t ExpF1Mpp[] = {
      50, 0x00000100u, 51, 0x02006DBAu, 52, 0x00100000u, 53, 0x00000005u,
      54, 0x0000003Fu, 56, 0x00100000u, 57, 0x00004030u, 61, 0x30000040u,
      63, 0x21000000u, 64, 0x10000010u, 120, 0x16807800u, 122, 0x40000001u,
      131, 0x25000000u, 134, 0x21000000u, 135, 0x21000000u, 136, 0x00019FFEu,
      148, 0x25000000u,
   };
   DXVA_PictureParameters Pp;
   DXVA_SliceInfo Si;
   VCODEC_MPEG2_BUILD_IN In;
   VCODEC_VDPU121_LAYOUT L;

   CHECK(vcodec_vdpu121_layout(716u, 236u, &L) == VCODEC_VDPU121_OK,
         "F 716x236 layout rejected");
   CHECK(L.MbWidth == 45u && L.MbHeight == 15u && L.Pitch == 720u &&
         L.ChromaOffset == 172800u,
         "F 716x236 layout %ux%u pitch %u chroma %u",
         (unsigned)L.MbWidth, (unsigned)L.MbHeight,
         (unsigned)L.Pitch, (unsigned)L.ChromaOffset);

   fill_pp(&Pp, 44, 14, 3, 0, 1, 0, 0, 0, 0xFFFF, 0xFFFF, 0x3418, 0xFFFF);
   fill_slice(&Si, 0, 17038u * 8u);
   fill_in(&In, &Pp, &Si, 1, VCODEC_MPEG2_MODE_MPEG2);
   check_img("F0-dxva", &In, &L, VDPU121_DEC_MODE_MPEG2, ExpF0Dxva,
             (uint32_t)(sizeof(ExpF0Dxva) / sizeof(ExpF0Dxva[0])));

   fill_slice(&Si, 17u, 17038u * 8u);
   check_img("F0-mpp", &In, &L, VDPU121_DEC_MODE_MPEG2, ExpF0Mpp,
             (uint32_t)(sizeof(ExpF0Mpp) / sizeof(ExpF0Mpp[0])));

   fill_pp(&Pp, 44, 14, 3, 0, 0, 0, 0, 1, 0, 0xFFFF, 0x3418, 0x33FF);
   fill_slice(&Si, 0, 28088u * 8u);
   fill_in(&In, &Pp, &Si, 1, VCODEC_MPEG2_MODE_MPEG2);
   check_img("F1-dxva", &In, &L, VDPU121_DEC_MODE_MPEG2, ExpF1Dxva,
             (uint32_t)(sizeof(ExpF1Dxva) / sizeof(ExpF1Dxva[0])));

   fill_slice(&Si, 18u, 28088u * 8u);
   check_img("F1-mpp", &In, &L, VDPU121_DEC_MODE_MPEG2, ExpF1Mpp,
             (uint32_t)(sizeof(ExpF1Mpp) / sizeof(ExpF1Mpp[0])));
}

/* 在排好序的写表里按偏移找一条；找不到回 NULL。 */
static const RKG_VID_REG_ENTRY *
entry_by_reg (const RKG_VID_SUB_PRIV *P, uint32_t Reg)
{
   for (uint32_t i = 0; i < P->Count; i++) {
      if ((uint32_t)P->Entry[i].Reg == Reg)
         return &P->Entry[i];
   }
   return NULL;
}

/*
 * 核入口发出的写表与期望的映像逐条相同。Exp 是寄存器号与值的成对表（其余
 * 寄存器为 0），取自参考实现第 3 节。单元 4 的 MPEG 系地址表有 8 个偏移，
 * 之一（62）在本仓库的 MPEG-1/2 映像里恒为 0，因此非 0 且标地址的条目恰为
 * 7 条。107 条覆盖寄存器 50～158 除 55、58 的全部。
 */
static void
check_build_table (const char *Name, const RKG_VID_SUB_PRIV *P,
                   const uint32_t *Exp, uint32_t ExpCount)
{
   static const uint32_t addr_regs[8] = {
      61u, 62u, 63u, 64u, 131u, 134u, 135u, 148u,
   };
   uint32_t Val[VDPU121_REG_COUNT];
   uint32_t Reg, N = 0u;

   memset(Val, 0, sizeof(Val));
   for (uint32_t k = 0; k + 1u < ExpCount; k += 2u)
      Val[VCODEC_VDPU121_IMG_INDEX(Exp[k])] = Exp[k + 1u];

   CHECK(P->Magic == RKG_VID_SUB_PRIV_MAGIC, "%s magic 0x%X", Name, P->Magic);
   CHECK(P->Version == RKG_VID_SUB_PRIV_VERSION, "%s version %u", Name,
         (unsigned)P->Version);
   CHECK(P->Unit == VCODEC_WTAB_UNIT_VDPU121, "%s unit %u, expected 4", Name,
         (unsigned)P->Unit);
   CHECK(P->Flags == 0u, "%s header flags 0x%X", Name, P->Flags);
   CHECK(P->Count == 107u, "%s count %u, expected 107", Name, (unsigned)P->Count);

   for (Reg = VDPU121_REG_FIRST; Reg <= VDPU121_REG_LAST; Reg++) {
      if (Reg == 55u || Reg == 58u)
         continue;
      CHECK(entry_by_reg(P, Reg * 4u) != NULL,
            "%s missing register %u", Name, (unsigned)Reg);
   }

   for (uint32_t i = 0; i < P->Count; i++) {
      uint32_t Off = (uint32_t)P->Entry[i].Reg;
      uint32_t Val2;

      CHECK((Off & 3u) == 0u, "%s offset 0x%X not aligned", Name, Off);
      Reg = Off / 4u;
      CHECK(Reg >= VDPU121_REG_FIRST && Reg <= VDPU121_REG_LAST,
            "%s entry %u offset 0x%X out of range", Name, (unsigned)i, Off);
      CHECK(Reg != 55u && Reg != 58u, "%s writes the kernel-owned register %u",
            Name, (unsigned)Reg);
      if (i != 0u)
         CHECK((uint32_t)P->Entry[i - 1u].Reg < Off,
               "%s entry %u offset 0x%X not ascending", Name, (unsigned)i, Off);

      Val2 = Val[VCODEC_VDPU121_IMG_INDEX(Reg)];
      CHECK(P->Entry[i].Value == Val2, "%s reg %u value 0x%08X, expected 0x%08X",
            Name, (unsigned)Reg, (unsigned)P->Entry[i].Value, (unsigned)Val2);

      uint32_t IsAddr = 0u;
      for (uint32_t k = 0; k < 8u; k++) {
         if (addr_regs[k] == Reg && Val2 != 0u)
            IsAddr = 1u;
      }
      CHECK((uint32_t)P->Entry[i].Flags == (IsAddr ? RKG_VID_REG_F_IOVA : 0u),
            "%s reg %u flags 0x%X, expected 0x%X", Name, (unsigned)Reg,
            (unsigned)P->Entry[i].Flags, (unsigned)(IsAddr ? RKG_VID_REG_F_IOVA : 0u));
      N += IsAddr;
   }
   CHECK(N == 7u, "%s %u flagged addresses, expected 7", Name, (unsigned)N);
}

/*
 * 拒绝用例的基准输入：MPEG-2 的 I 图 720×480、一片（位置 13、8000 位）、码流
 * 4096 字节、表面表与映像用例相同、量化矩阵交 tcela-6 的两张。各用例只改引
 * 起拒绝的那一项。
 */
static void
fill_reject_base (DXVA_PictureParameters *Pp, DXVA_SliceInfo *Si,
                  VCODEC_MPEG2_BUILD_IN *In, uint8_t *Qtable,
                  DXVA_QmatrixData *Qm)
{
   init_img_surfaces();
   fill_pp(Pp, 44, 29, 3, 0, 1, 0, 0, 0, 0xFFFF, 0xFFFF, 0x7D90, 0x22FF);
   fill_slice(Si, 13, 8000);
   fill_qm_tcela6(Qm);
   memset(Qtable, 0xAA, VCODEC_MPEG2_QTABLE_SIZE);
   fill_in(In, Pp, Si, 1, VCODEC_MPEG2_MODE_MPEG2);
   In->StreamLength = 4096u;
   In->Qm = Qm;
   In->QtableCpu = Qtable;
}

/* 核一次拒绝：原因码、字段名与取值三项，另核 Reg 与 SubCode 为 0（不是写表
 * 拒绝）、State 与调用前逐字节相同。 */
static void
check_reject (const char *Name, const VCODEC_MPEG2_BUILD_IN *In,
              const VCODEC_MPEG2_STATE *State, uint32_t Code,
              const char *Field, uint32_t Value)
{
   VCODEC_MPEG2_STATE Copy = *State;
   VCODEC_MPEG2_ERROR Err;
   RKG_VID_SUB_PRIV    P;
   uint32_t            Ret;

   memset(&Err, 0, sizeof(Err));
   memset(&P, 0, sizeof(P));
   Ret = vcodec_mpeg2_build(In, &Copy, &P, &Err);
   CHECK(Ret == Code, "%s returned %s, expected %s", Name,
         vcodec_mpeg2_reason_name(Ret), vcodec_mpeg2_reason_name(Code));
   CHECK(Err.Code == Code, "%s err code %s, expected %s", Name,
         vcodec_mpeg2_reason_name(Err.Code), vcodec_mpeg2_reason_name(Code));
   CHECK(Err.Field != NULL && strcmp(Err.Field, Field) == 0,
         "%s field %s, expected %s", Name,
         Err.Field != NULL ? Err.Field : "(null)", Field);
   CHECK(Err.Value == Value, "%s value %u, expected %u", Name,
         (unsigned)Err.Value, (unsigned)Value);
   CHECK(Err.Reg == 0u && Err.SubCode == 0u,
         "%s reg 0x%X subcode %u, expected 0 and 0", Name,
         (unsigned)Err.Reg, (unsigned)Err.SubCode);
   CHECK(memcmp(&Copy, State, sizeof(Copy)) == 0, "%s changed the state", Name);
}

/* 端到端 A：用例 A 的输入、量化矩阵交 Q1 的两张、初始状态。 */
static void
case_build_a (void)
{
   static const uint32_t Exp[] = {
      50, 0x00000100u, 51, 0x02000C21u, 52, 0x00100000u, 53, 0x00000005u,
      54, 0x0000003Fu, 56, 0x00100000u, 57, 0x00024030u, 61, 0x30000040u,
      63, 0x20000000u, 64, 0x10000008u, 120, 0x1680F020u, 122, 0xA1000007u,
      131, 0x21000000u, 134, 0x20000000u, 135, 0x20000000u, 136, 0x000117FEu,
      148, 0x21000000u,
   };
   DXVA_PictureParameters Pp;
   DXVA_SliceInfo Si[3];
   VCODEC_MPEG2_BUILD_IN In;
   VCODEC_MPEG2_STATE State;
   VCODEC_MPEG2_ERROR Err;
   DXVA_QmatrixData Qm;
   RKG_VID_SUB_PRIV P;
   uint8_t Qtable[VCODEC_MPEG2_QTABLE_SIZE];
   uint32_t Ret;

   vcodec_mpeg2_state_init(&State);
   init_img_surfaces();
   fill_pp(&Pp, 44, 29, 3, 0, 0, 0, 0, 2, 1, 0xFFFF, 0x7D90, 0x22FF);
   fill_slice(&Si[0], 13, 8000);
   fill_slice(&Si[1], 1013, 7200);
   fill_slice(&Si[2], 1913, 9600);
   fill_in(&In, &Pp, Si, 3, VCODEC_MPEG2_MODE_MPEG2);
   In.StreamLength = 4096u;
   fill_qm_tcela6(&Qm);
   In.Qm = &Qm;
   In.QtableCpu = Qtable;
   memset(Qtable, 0xAA, sizeof(Qtable));
   memset(&P, 0xAA, sizeof(P));

   Ret = vcodec_mpeg2_build(&In, &State, &P, &Err);
   CHECK(Ret == VCODEC_MPEG2_OK, "A build returned %s",
         vcodec_mpeg2_reason_name(Ret));
   CHECK(Err.Code == VCODEC_MPEG2_OK && Err.Field == NULL && Err.Value == 0u,
         "A err code %s field %s value %u", vcodec_mpeg2_reason_name(Err.Code),
         Err.Field != NULL ? Err.Field : "(null)", (unsigned)Err.Value);
   CHECK(P.Format == VCODEC_WTAB_FMT_MPEG2, "A format 0x%X, expected 0x205",
         (unsigned)P.Format);
   check_build_table("A", &P, Exp, (uint32_t)(sizeof(Exp) / sizeof(Exp[0])));

   CHECK(crc32_buf(Qtable, sizeof(Qtable)) == 0x52E5916Cu,
         "A qtable crc32 0x%08X, expected 0x52E5916C",
         crc32_buf(Qtable, sizeof(Qtable)));
   CHECK(State.HaveQm == 1u, "A HaveQm %u, expected 1", (unsigned)State.HaveQm);
   CHECK(memcmp(Qtable, State.Qm, sizeof(Qtable)) == 0,
         "A state does not equal the table written");
}

/* 端到端 D：MPEG-1 I 图、本帧没交量化矩阵（沿用初值），格式号 0x206。 */
static void
case_build_d (void)
{
   static const uint32_t Exp[] = {
      50, 0x00000100u, 51, 0x020007D4u, 52, 0x00100000u, 53, 0x00000006u,
      54, 0x0000003Fu, 56, 0x00100000u, 57, 0x00000030u, 61, 0x30000040u,
      63, 0x25000000u, 64, 0x10000000u, 120, 0x0B007800u, 122, 0x80000001u,
      131, 0x25000000u, 134, 0x25000000u, 135, 0x25000000u, 136, 0x0007FFFEu,
      148, 0x25000000u,
   };
   DXVA_PictureParameters Pp;
   DXVA_SliceInfo Si;
   VCODEC_MPEG2_BUILD_IN In;
   VCODEC_MPEG2_STATE State;
   VCODEC_MPEG2_ERROR Err;
   RKG_VID_SUB_PRIV P;
   uint8_t Qtable[VCODEC_MPEG2_QTABLE_SIZE];
   uint32_t Ret;

   vcodec_mpeg2_state_init(&State);
   init_img_surfaces();
   fill_pp(&Pp, 21, 14, 3, 0, 1, 0, 0, 0, 0xFFFF, 0xFFFF, 0, 0xFFFF);
   fill_slice(&Si, 4, 16000);
   fill_in(&In, &Pp, &Si, 1, VCODEC_MPEG2_MODE_MPEG1);
   In.StreamLength = 4096u;
   In.QtableCpu = Qtable;
   memset(Qtable, 0xAA, sizeof(Qtable));
   memset(&P, 0xAA, sizeof(P));

   Ret = vcodec_mpeg2_build(&In, &State, &P, &Err);
   CHECK(Ret == VCODEC_MPEG2_OK, "D build returned %s",
         vcodec_mpeg2_reason_name(Ret));
   CHECK(P.Format == VCODEC_WTAB_FMT_MPEG1, "D format 0x%X, expected 0x206",
         (unsigned)P.Format);
   check_build_table("D", &P, Exp, (uint32_t)(sizeof(Exp) / sizeof(Exp[0])));
   CHECK(crc32_buf(Qtable, sizeof(Qtable)) == 0xE58BD766u,
         "D qtable crc32 0x%08X, expected 0xE58BD766",
         crc32_buf(Qtable, sizeof(Qtable)));
   CHECK(State.HaveQm == 0u, "D HaveQm %u, expected 0", (unsigned)State.HaveQm);
}

/* 同 A 但 Mode 为 BOTH、PCE 不变（picture_structure 不是 0）：格式号仍是
 * MPEG-2，写表与 A 相同。 */
static void
case_build_both (void)
{
   DXVA_PictureParameters Pp;
   DXVA_SliceInfo Si[3];
   VCODEC_MPEG2_BUILD_IN In;
   VCODEC_MPEG2_STATE State;
   VCODEC_MPEG2_ERROR Err;
   DXVA_QmatrixData Qm;
   RKG_VID_SUB_PRIV P;
   uint8_t Qtable[VCODEC_MPEG2_QTABLE_SIZE];
   uint32_t Ret;

   vcodec_mpeg2_state_init(&State);
   init_img_surfaces();
   fill_pp(&Pp, 44, 29, 3, 0, 0, 0, 0, 2, 1, 0xFFFF, 0x7D90, 0x22FF);
   fill_slice(&Si[0], 13, 8000);
   fill_slice(&Si[1], 1013, 7200);
   fill_slice(&Si[2], 1913, 9600);
   fill_in(&In, &Pp, Si, 3, VCODEC_MPEG2_MODE_BOTH);
   In.StreamLength = 4096u;
   fill_qm_tcela6(&Qm);
   In.Qm = &Qm;
   In.QtableCpu = Qtable;

   Ret = vcodec_mpeg2_build(&In, &State, &P, &Err);
   CHECK(Ret == VCODEC_MPEG2_OK, "BOTH build returned %s",
         vcodec_mpeg2_reason_name(Ret));
   CHECK(P.Format == VCODEC_WTAB_FMT_MPEG2, "BOTH format 0x%X, expected 0x205",
         (unsigned)P.Format);
   CHECK(crc32_buf(Qtable, sizeof(Qtable)) == 0x52E5916Cu,
         "BOTH qtable crc32 0x%08X, expected 0x52E5916C",
         crc32_buf(Qtable, sizeof(Qtable)));
}

/* 指针、模式、色度、图像结构与尺寸的拒绝。 */
static void
case_reject_head (void)
{
   VCODEC_MPEG2_STATE State;
   VCODEC_MPEG2_ERROR Err;
   DXVA_PictureParameters Pp;
   DXVA_SliceInfo Si;
   VCODEC_MPEG2_BUILD_IN In;
   uint8_t Qtable[VCODEC_MPEG2_QTABLE_SIZE];
   DXVA_QmatrixData Qm;
   RKG_VID_SUB_PRIV P;
   uint32_t Ret;

   vcodec_mpeg2_state_init(&State);
   fill_reject_base(&Pp, &Si, &In, Qtable, &Qm);

   check_reject("pointer in", NULL, &State, VCODEC_MPEG2_REJ_POINTER, "in", 0u);

   In.Pp = NULL;
   check_reject("pointer pp", &In, &State, VCODEC_MPEG2_REJ_POINTER, "pp", 0u);
   In.Pp = &Pp;

   In.Slices = NULL;
   check_reject("pointer slices", &In, &State, VCODEC_MPEG2_REJ_POINTER,
                "slices", 0u);
   In.Slices = &Si;

   In.Surfaces = NULL;
   check_reject("pointer surfaces", &In, &State, VCODEC_MPEG2_REJ_POINTER,
                "surfaces", 0u);
   In.Surfaces = img_surfaces;

   In.QtableCpu = NULL;
   check_reject("pointer qtable", &In, &State, VCODEC_MPEG2_REJ_POINTER,
                "qtable_cpu", 0u);
   In.QtableCpu = Qtable;

   /* 状态为空与写表为空：这两个参数不能交给 check_reject（它要读写状态），
    * 各写一段。 */
   memset(&Err, 0, sizeof(Err));
   Ret = vcodec_mpeg2_build(&In, NULL, &P, &Err);
   CHECK(Ret == VCODEC_MPEG2_REJ_POINTER, "pointer state returned %s",
         vcodec_mpeg2_reason_name(Ret));
   CHECK(Err.Field != NULL && strcmp(Err.Field, "state") == 0 &&
         Err.Value == 0u, "pointer state field %s",
         Err.Field != NULL ? Err.Field : "(null)");
   Ret = vcodec_mpeg2_build(&In, &State, NULL, &Err);
   CHECK(Ret == VCODEC_MPEG2_REJ_POINTER, "pointer priv returned %s",
         vcodec_mpeg2_reason_name(Ret));
   CHECK(Err.Field != NULL && strcmp(Err.Field, "priv") == 0 &&
         Err.Value == 0u, "pointer priv field %s",
         Err.Field != NULL ? Err.Field : "(null)");
   CHECK(State.HaveQm == 0u, "pointer rejects changed the state");

   /* 模式：三个常量之外。 */
   In.Mode = 3u;
   check_reject("mode 3", &In, &State, VCODEC_MPEG2_REJ_MODE, "mode", 3u);
   In.Mode = VCODEC_MPEG2_MODE_MPEG2;

   /* 色度：2（4:2:2）与 0（DXVA 的"未指定"）。 */
   Pp.bChromaFormat = 2u;
   check_reject("chroma 2", &In, &State, VCODEC_MPEG2_REJ_CHROMA,
                "pp.chroma_format", 2u);
   Pp.bChromaFormat = 0u;
   check_reject("chroma 0", &In, &State, VCODEC_MPEG2_REJ_CHROMA,
                "pp.chroma_format", 0u);
   Pp.bChromaFormat = 1u;

   /* 图像结构：0（DXVA 的"未指定"）、4（保留值），以及 MPEG-1 的场图。 */
   Pp.bPicStructure = 0u;
   check_reject("structure 0", &In, &State, VCODEC_MPEG2_REJ_STRUCTURE,
                "pp.pic_structure", 0u);
   Pp.bPicStructure = 4u;
   check_reject("structure 4", &In, &State, VCODEC_MPEG2_REJ_STRUCTURE,
                "pp.pic_structure", 4u);
   Pp.bPicStructure = 1u;
   In.Mode = VCODEC_MPEG2_MODE_MPEG1;
   check_reject("mpeg1 field", &In, &State, VCODEC_MPEG2_REJ_STRUCTURE,
                "pp.pic_structure", 1u);
   In.Mode = VCODEC_MPEG2_MODE_MPEG2;
   Pp.bPicStructure = 3u;

   /* 尺寸：宽 1936 越上限；帧高 48 是下限、通过；帧高 32 越下限；场图的
    * 帧高 1120 越上限（(34 + 1) × 16 × 2）。 */
   Pp.wPicWidthInMBminus1 = 120u;
   check_reject("size width", &In, &State, VCODEC_MPEG2_REJ_SIZE,
                "pic.width", 1936u);
   Pp.wPicWidthInMBminus1 = 44u;
   Pp.wPicHeightInMBminus1 = 2u;
   memset(&Err, 0, sizeof(Err));
   Ret = vcodec_mpeg2_build(&In, &State, &P, &Err);
   CHECK(Ret == VCODEC_MPEG2_OK, "height 48 returned %s, expected OK",
         vcodec_mpeg2_reason_name(Ret));
   Pp.wPicHeightInMBminus1 = 1u;
   check_reject("size height 32", &In, &State, VCODEC_MPEG2_REJ_SIZE,
                "pic.height", 32u);
   Pp.wPicHeightInMBminus1 = 34u;
   Pp.bPicStructure = 1u;
   check_reject("size field height", &In, &State, VCODEC_MPEG2_REJ_SIZE,
                "pic.height", 1120u);
}

/* 片表的拒绝：片数 0、片被切开、起始位不是 0、位长不是整字节、片末越过码
 * 流、片位置递减。 */
static void
case_reject_slices (void)
{
   VCODEC_MPEG2_STATE State;
   DXVA_PictureParameters Pp;
   DXVA_SliceInfo Si;
   DXVA_SliceInfo Si2[2];
   VCODEC_MPEG2_BUILD_IN In;
   uint8_t Qtable[VCODEC_MPEG2_QTABLE_SIZE];
   DXVA_QmatrixData Qm;

   vcodec_mpeg2_state_init(&State);
   fill_reject_base(&Pp, &Si, &In, Qtable, &Qm);

   In.SliceCount = 0u;
   check_reject("slice count 0", &In, &State, VCODEC_MPEG2_REJ_SLICE_COUNT,
                "slice_count", 0u);
   In.SliceCount = 1u;

   Si.wBadSliceChopping = 1u;
   check_reject("slice chopped", &In, &State, VCODEC_MPEG2_REJ_SLICE_CHOP,
                "slice.bad_slice_chopping", 1u);
   Si.wBadSliceChopping = 0u;

   Si.bStartCodeBitOffset = 3u;
   check_reject("slice start bit", &In, &State, VCODEC_MPEG2_REJ_START_BIT,
                "slice.start_code_bit_offset", 3u);
   Si.bStartCodeBitOffset = 0u;

   Si.dwSliceBitsInBuffer = 8001u;
   check_reject("slice bits 8001", &In, &State, VCODEC_MPEG2_REJ_SLICE_RANGE,
                "slice.bits_in_buffer", 8001u);
   Si.dwSliceBitsInBuffer = 8000u;

   In.StreamLength = 1000u;
   check_reject("slice past stream", &In, &State, VCODEC_MPEG2_REJ_SLICE_RANGE,
                "slice.data_location", 13u);
   In.StreamLength = 4096u;

   fill_slice(&Si2[0], 1000, 800);
   fill_slice(&Si2[1], 13, 800);
   In.Slices = Si2;
   In.SliceCount = 2u;
   check_reject("slice backwards", &In, &State, VCODEC_MPEG2_REJ_SLICE_RANGE,
                "slice.data_location", 13u);
   In.Slices = &Si;
   In.SliceCount = 1u;
}

/* 对齐的拒绝：码流地址不是 8 字节对齐、量化表地址不是 64 字节对齐。 */
static void
case_reject_align (void)
{
   VCODEC_MPEG2_STATE State;
   DXVA_PictureParameters Pp;
   DXVA_SliceInfo Si;
   VCODEC_MPEG2_BUILD_IN In;
   uint8_t Qtable[VCODEC_MPEG2_QTABLE_SIZE];
   DXVA_QmatrixData Qm;

   vcodec_mpeg2_state_init(&State);
   fill_reject_base(&Pp, &Si, &In, Qtable, &Qm);

   In.StreamGpu = 0x10000004u;
   check_reject("align stream", &In, &State, VCODEC_MPEG2_REJ_ALIGN,
                "stream_gpu", 0x10000004u);
   In.StreamGpu = 0x10000000u;

   In.QtableGpu = 0x30000020u;
   check_reject("align qtable", &In, &State, VCODEC_MPEG2_REJ_ALIGN,
                "qtable_gpu", 0x30000020u);
}

/* 表面的拒绝：P 图前向号 0xFFFF（"没有这个参考"）、前向表面没有原生缓冲、
 * 当前表面号 128。 */
static void
case_reject_surface (void)
{
   static VCODEC_VDPU121_SURFACE holes[VCODEC_VDPU121_MAX_SURFACES];
   VCODEC_MPEG2_STATE State;
   DXVA_PictureParameters Pp;
   DXVA_SliceInfo Si;
   VCODEC_MPEG2_BUILD_IN In;
   uint8_t Qtable[VCODEC_MPEG2_QTABLE_SIZE];
   DXVA_QmatrixData Qm;

   vcodec_mpeg2_state_init(&State);
   fill_reject_base(&Pp, &Si, &In, Qtable, &Qm);

   /* P 图：当前表面 0 有缓冲，前向号是 DXVA 的 0xFFFF。 */
   Pp.bPicIntra = 0u;
   Pp.wForwardRefPictureIndex = 0xFFFFu;
   check_reject("surface fwd 0xffff", &In, &State, VCODEC_MPEG2_REJ_SURFACE,
                "pp.forward_ref_index", 65535u);

   /* 前向表面号 1 在表内，但这一号没有原生缓冲。 */
   memcpy(holes, img_surfaces, sizeof(holes));
   holes[1].Luma = 0u;
   In.Surfaces = holes;
   Pp.wForwardRefPictureIndex = 1u;
   check_reject("surface fwd luma 0", &In, &State, VCODEC_MPEG2_REJ_SURFACE,
                "pp.forward_ref_index", 1u);
   In.Surfaces = img_surfaces;

   /* 当前表面号 128 越出表面表；I 图不看两个参考号。 */
   Pp.bPicIntra = 1u;
   Pp.wForwardRefPictureIndex = 0xFFFFu;
   Pp.wDecodedPictureIndex = 128u;
   check_reject("surface current 128", &In, &State, VCODEC_MPEG2_REJ_SURFACE,
                "pp.decoded_picture_index", 128u);
}

/* 发出失败：预留区只覆盖码流（[0x10000000, 0x10001000)），码流地址
 * 0x10000008 落在里面，写表核对在 0x100 那条按 IOVA_RESV 拒绝。量化表在发
 * 出之前已写进 QtableCpu（发出失败时辅助块不提交），状态不写回。 */
static void
case_reject_wtab (void)
{
   VCODEC_MPEG2_STATE State;
   VCODEC_MPEG2_STATE Before;
   VCODEC_MPEG2_ERROR Err;
   DXVA_PictureParameters Pp;
   DXVA_SliceInfo Si;
   VCODEC_MPEG2_BUILD_IN In;
   uint8_t Qtable[VCODEC_MPEG2_QTABLE_SIZE];
   DXVA_QmatrixData Qm;
   RKG_VID_SUB_PRIV P;
   uint32_t Ret;

   vcodec_mpeg2_state_init(&State);
   fill_reject_base(&Pp, &Si, &In, Qtable, &Qm);
   In.ResvStart = 0x10000000u;
   In.ResvSize = 0x1000u;
   memset(Qtable, 0xAA, sizeof(Qtable));
   memset(&P, 0, sizeof(P));
   Before = State;

   Ret = vcodec_mpeg2_build(&In, &State, &P, &Err);
   CHECK(Ret == VCODEC_MPEG2_REJ_WTAB, "WTAB build returned %s",
         vcodec_mpeg2_reason_name(Ret));
   CHECK(Err.Code == VCODEC_MPEG2_REJ_WTAB, "WTAB err code %s",
         vcodec_mpeg2_reason_name(Err.Code));
   CHECK(Err.SubCode == VCODEC_WTAB_REJ_IOVA_RESV, "WTAB subcode %s",
         vcodec_wtab_reason_name(Err.SubCode));
   CHECK(Err.Reg == 0x100u, "WTAB reg 0x%X, expected 0x100", (unsigned)Err.Reg);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "entry.value") == 0,
         "WTAB field %s, expected entry.value",
         Err.Field != NULL ? Err.Field : "(null)");
   CHECK(Err.Value == 0x10000008u, "WTAB value 0x%X, expected 0x10000008",
         (unsigned)Err.Value);
   CHECK(memcmp(&State, &Before, sizeof(Before)) == 0, "WTAB changed the state");
   CHECK(State.HaveQm == 0u, "WTAB changed the state");
}

int
main(void)
{
   case_dxr_sizes();
   case_q0();
   case_q1_to_q4();
   case_q5();
   case_reason_name();
   case_zigzag();
   init_img_surfaces();
   case_dec_mode();
   case_img_a();
   case_img_b();
   case_img_b2();
   case_img_field_order();
   case_img_second_field_ref();
   case_img_c();
   case_img_d();
   case_img_e();
   case_img_matrixbench();
   case_build_a();
   case_build_d();
   case_build_both();
   case_reject_head();
   case_reject_slices();
   case_reject_align();
   case_reject_surface();
   case_reject_wtab();

   if (failures) {
      printf("vcodec_mpeg2: %d failure(s)\n", failures);
      return 1;
   }
   printf("vcodec_mpeg2: all passed\n");
   return 0;
}
