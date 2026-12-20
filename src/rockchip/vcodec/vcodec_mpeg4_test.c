/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * MPEG-4 Part 2（含 H.263 短头）量化表、B-VOP 时间比值与寄存器映像的主机单测。
 *
 * 期望值取自参考实现
 * 第 7 节（CRC32 一列）：Q0 是 quant_type = 0 时不读矩阵直接写缺省表（帧内
 * 第 0 项强制 8 与缺省表首项同值），Q1 是 quant_type = 1 的规律输入——帧内
 * Z 字形第 i 项 = i + 1、帧间 = 100 + i，核 Z 字形到光栅的重排方向（光栅第
 * 4、5 项来自 Z 字形第 14、15 项，光栅第 8、9 项来自 Z 字形第 2、4 项）；本
 * 机没有自定义量化表的 MPEG-4 码流，文档写明上板验证不到。比值用例覆盖典型
 * 真实取值 (TRB, TRD) = (1, 2)（本机样本 packed_bframes.avi 的 B-VOP 走这种
 * 节拍）与脚本列出的七组，含 27 位字段的两个边界：TRD 30000 时 TRB 取 1 与
 * 29999（入口的 QUANT、TRB 判定把可取值压在这个范围附近）。映像的 M1～M4 是
 * MPEG-4 的 I、P、B 与隔行 P 四支，H1、H2 是 H.263 短头的 P 与 I，各自核全
 * 部 109 项——先填噪声验证 img_init 整块清 0，非 0 项逐项与脚本相同。DXVA
 * 结构的大小核 SDK 头文件的打包（#pragma pack(1)）。
 * 文档：VID-REG-LEGCY
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vcodec_mpeg4.h"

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

/* SDK 头文件的结构大小：DXVA_PicParams_MPEG4_PART2 在 #pragma pack(1) 区内，
 * 大小是 62 字节；打包一变，位域字段与表面号的偏移都会错位。 */
static void
case_dxr_size (void)
{
   CHECK(sizeof(DXVA_PicParams_MPEG4_PART2) == 62u,
         "sizeof DXVA_PicParams_MPEG4_PART2 %u, expected 62",
         (unsigned)sizeof(DXVA_PicParams_MPEG4_PART2));
}

/* Q0：quant_type = 0 时矩阵缓冲整个不用（传 NULL），写出的是缺省帧内、帧间
 * 两张表；帧内第 0 项强制 8。 */
static void
case_q0 (void)
{
   DXVA_PicParams_MPEG4_PART2 Pp;
   uint8_t Out[VCODEC_MPEG4_QTABLE_SIZE];

   memset(&Pp, 0, sizeof(Pp));
   memset(Out, 0, sizeof(Out));
   vcodec_mpeg4_qtable(&Pp, NULL, Out);
   CHECK(crc32_buf(Out, sizeof(Out)) == 0x36B2D527u,
         "Q0 crc32 0x%08X, expected 0x36B2D527", crc32_buf(Out, sizeof(Out)));
   CHECK(Out[0] == 8 && Out[1] == 17 && Out[2] == 18 && Out[3] == 19 &&
         Out[4] == 21 && Out[5] == 23 && Out[6] == 25 && Out[7] == 27,
         "Q0 intra [0..7] %u %u %u %u %u %u %u %u, expected 8 17 18 19 21 23 25 27",
         (unsigned)Out[0], (unsigned)Out[1], (unsigned)Out[2], (unsigned)Out[3],
         (unsigned)Out[4], (unsigned)Out[5], (unsigned)Out[6], (unsigned)Out[7]);
   CHECK(Out[64] == 16 && Out[65] == 17 && Out[66] == 18 && Out[67] == 19 &&
         Out[68] == 20 && Out[69] == 21 && Out[70] == 22 && Out[71] == 23,
         "Q0 inter [64..71] %u %u %u %u %u %u %u %u, expected 16..23",
         (unsigned)Out[64], (unsigned)Out[65], (unsigned)Out[66], (unsigned)Out[67],
         (unsigned)Out[68], (unsigned)Out[69], (unsigned)Out[70], (unsigned)Out[71]);
}

/* Q1：quant_type = 1，帧内 Z 字形第 i 项 = i + 1、帧间 = 100 + i；整表 CRC32
 * 加重排方向的抽样（前 10 项把两种情形的都盖住）。 */
static void
case_q1 (void)
{
   DXVA_PicParams_MPEG4_PART2 Pp;
   DXVA_QmatrixData Qm;
   uint8_t Out[VCODEC_MPEG4_QTABLE_SIZE];

   memset(&Pp, 0, sizeof(Pp));
   Pp.quant_type = 1;
   memset(&Qm, 0, sizeof(Qm));
   for (uint32_t i = 0; i < 64u; i++) {
      Qm.Qmatrix[0][i] = (WORD)(i + 1u);
      Qm.Qmatrix[1][i] = (WORD)(100u + i);
   }
   memset(Out, 0, sizeof(Out));
   vcodec_mpeg4_qtable(&Pp, &Qm, Out);
   CHECK(crc32_buf(Out, sizeof(Out)) == 0xA964A06Cu,
         "Q1 crc32 0x%08X, expected 0xA964A06C", crc32_buf(Out, sizeof(Out)));
   CHECK(Out[0] == 8 && Out[1] == 2 && Out[2] == 6 && Out[3] == 7 &&
         Out[4] == 15 && Out[5] == 16 && Out[6] == 28 && Out[7] == 29 &&
         Out[8] == 3 && Out[9] == 5,
         "Q1 intra [0..9] %u %u %u %u %u %u %u %u %u %u, expected 8 2 6 7 15 16 28 29 3 5",
         (unsigned)Out[0], (unsigned)Out[1], (unsigned)Out[2], (unsigned)Out[3],
         (unsigned)Out[4], (unsigned)Out[5], (unsigned)Out[6], (unsigned)Out[7],
         (unsigned)Out[8], (unsigned)Out[9]);
   CHECK(Out[64] == 100 && Out[65] == 101 && Out[66] == 105 && Out[67] == 106 &&
         Out[68] == 114 && Out[69] == 115 && Out[70] == 127 && Out[71] == 128 &&
         Out[72] == 102 && Out[73] == 104,
         "Q1 inter [64..73] %u %u %u %u %u %u %u %u %u %u, expected 100 101 105 106 114 115 127 128 102 104",
         (unsigned)Out[64], (unsigned)Out[65], (unsigned)Out[66], (unsigned)Out[67],
         (unsigned)Out[68], (unsigned)Out[69], (unsigned)Out[70], (unsigned)Out[71],
         (unsigned)Out[72], (unsigned)Out[73]);
}

/* B-VOP 的三个比值：八组 (TRB, TRD)，每组核 D0、Dm1、D1 三个出参；末两组是
 * 27 位字段的边界（TRD 30000 的最小与最大合法 TRB）。 */
static void
case_ratios (void)
{
   static const struct {
      uint32_t Trb, Trd, D0, Dm1, D1;
   } Cases[] = {
      { 1u, 2u, 0x4000000u, 0x2AAAAABu, 0x4CCCCCDu },
      { 1u, 3u, 0x2AAAAABu, 0x199999Au, 0x36DB6DCu },
      { 2u, 3u, 0x5555556u, 0x4CCCCCDu, 0x5B6DB6Eu },
      { 1u, 4u, 0x2000000u, 0x124924Au, 0x2AAAAABu },
      { 3u, 4u, 0x6000000u, 0x5B6DB6Eu, 0x638E38Fu },
      { 5u, 7u, 0x5B6DB6Eu, 0x589D89Eu, 0x5DDDDDEu },
      { 1u, 30000u, 0x000117Au, 0x00008BDu, 0x0001A37u },
      { 29999u, 30000u, 0x7FFEE87u, 0x7FFEE87u, 0x7FFEE87u },
   };

   uint32_t D0, Dm1, D1;

   for (uint32_t i = 0; i < (uint32_t)(sizeof(Cases) / sizeof(Cases[0])); i++) {
      D0 = 0; Dm1 = 0; D1 = 0;
      vcodec_mpeg4_trb_ratios(Cases[i].Trb, Cases[i].Trd, &D0, &Dm1, &D1);
      CHECK(D0 == Cases[i].D0,
            "ratios case %u (TRB %u TRD %u) D0 0x%08X, expected 0x%08X", (unsigned)i,
            (unsigned)Cases[i].Trb, (unsigned)Cases[i].Trd, (unsigned)D0, (unsigned)Cases[i].D0);
      CHECK(Dm1 == Cases[i].Dm1,
            "ratios case %u (TRB %u TRD %u) Dm1 0x%08X, expected 0x%08X", (unsigned)i,
            (unsigned)Cases[i].Trb, (unsigned)Cases[i].Trd, (unsigned)Dm1, (unsigned)Cases[i].Dm1);
      CHECK(D1 == Cases[i].D1,
            "ratios case %u (TRB %u TRD %u) D1 0x%08X, expected 0x%08X", (unsigned)i,
            (unsigned)Cases[i].Trb, (unsigned)Cases[i].Trd, (unsigned)D1, (unsigned)Cases[i].D1);
   }

   /* 调用方保证 0 < TRB < TRD；前提之外（TRD 0、TRB 0、TRB 不小于 TRD）由入
    * 口拒绝，函数本身对出参写 0，不得除零。 */
   D0 = 1u; Dm1 = 1u; D1 = 1u;
   vcodec_mpeg4_trb_ratios(0u, 2u, &D0, &Dm1, &D1);
   CHECK(D0 == 0 && Dm1 == 0 && D1 == 0,
         "ratios TRB 0 gave %u %u %u, expected 0 0 0", (unsigned)D0, (unsigned)Dm1, (unsigned)D1);
   D0 = 1u; Dm1 = 1u; D1 = 1u;
   vcodec_mpeg4_trb_ratios(1u, 0u, &D0, &Dm1, &D1);
   CHECK(D0 == 0 && Dm1 == 0 && D1 == 0,
         "ratios TRD 0 gave %u %u %u, expected 0 0 0", (unsigned)D0, (unsigned)Dm1, (unsigned)D1);
   D0 = 1u; Dm1 = 1u; D1 = 1u;
   vcodec_mpeg4_trb_ratios(2u, 2u, &D0, &Dm1, &D1);
   CHECK(D0 == 0 && Dm1 == 0 && D1 == 0,
         "ratios TRB = TRD gave %u %u %u, expected 0 0 0", (unsigned)D0, (unsigned)Dm1, (unsigned)D1);
}

/* 原因码的短名，0～14 逐个核，15（REJ_TOTAL）与更大的码回 "?"。 */
static void
case_reason_name (void)
{
   static const char *const names[VCODEC_MPEG4_REJ_TOTAL] = {
      "OK", "POINTER", "SIZE", "VOP_TYPE", "TOOL", "QUANT", "NOT_CODED",
      "QMATRIX", "SLICE_COUNT", "SLICE_RANGE", "SLICE_CHOP", "TRB",
      "ALIGN", "SURFACE", "WTAB",
   };

   for (uint32_t i = 0; i < VCODEC_MPEG4_REJ_TOTAL; i++)
      CHECK(strcmp(vcodec_mpeg4_reason_name(i), names[i]) == 0,
            "reason name %u is %s, expected %s", (unsigned)i,
            vcodec_mpeg4_reason_name(i), names[i]);
   CHECK(strcmp(vcodec_mpeg4_reason_name(VCODEC_MPEG4_REJ_TOTAL), "?") == 0,
         "reason name %u is %s, expected ?",
         (unsigned)VCODEC_MPEG4_REJ_TOTAL, vcodec_mpeg4_reason_name(VCODEC_MPEG4_REJ_TOTAL));
}

/* 核整份映像的全部 109 项：Want 是期望的非 0 项（寄存器号、值）成对排列，
 * 表外的寄存器必须为 0——映像先填噪声，img_init 整块清 0 后未写的寄存器保
 * 持 0，公共段漏清一处就会在这里报出。 */
static void
check_img_full (const VCODEC_VDPU121_IMG *Img,
                const uint32_t Want[][2], uint32_t Count)
{
   uint32_t N, I, Got, Expected;

   for (N = VDPU121_REG_FIRST; N < VDPU121_REG_FIRST + VDPU121_REG_COUNT; N++) {
      Got = Img->R[VCODEC_VDPU121_IMG_INDEX(N)];
      Expected = 0u;
      for (I = 0u; I < Count; I++) {
         if (Want[I][0] == N)
            Expected = Want[I][1];
      }
      CHECK(Got == Expected, "R%u 0x%08X, expected 0x%08X",
            (unsigned)N, (unsigned)Got, (unsigned)Expected);
   }
}

/* M/H 系列的公共输入（脚本第 7 节的规则）：码流 0x10000000、量化表 0x30000040、
 * 直接模式 0x31000000，表面 0→0x20000000（VopType 0）、1→0x21000000（1）、
 * 2→0x22000000（0）、3→0x23000000（1）；一片、bStartCodeBitOffset 0，Loc 是
 * 片数据在码流缓冲里的字节偏移、MbBitOffset 是宏块数据的片内位偏移，布局按
 * Pp 的宽高算。映像先填噪声再算，109 项逐项与脚本相同。 */
static void
case_m_img (const DXVA_PicParams_MPEG4_PART2 *Pp, uint32_t Loc, uint32_t MbBitOffset,
            uint32_t StreamLength, const uint32_t Want[][2], uint32_t Count,
            const char *Name)
{
   DXVA_SliceInfo Slice;
   VCODEC_VDPU121_SURFACE Surf[VCODEC_VDPU121_MAX_SURFACES];
   VCODEC_VDPU121_LAYOUT L;
   VCODEC_VDPU121_IMG Img;
   VCODEC_MPEG4_BUILD_IN In;

   memset(&Slice, 0, sizeof(Slice));
   Slice.dwSliceDataLocation = Loc;
   Slice.wMBbitOffset = (WORD)MbBitOffset;
   memset(Surf, 0, sizeof(Surf));
   Surf[0].Luma = 0x20000000u;
   Surf[1].Luma = 0x21000000u;
   Surf[1].VopType = 1u;
   Surf[2].Luma = 0x22000000u;
   Surf[3].Luma = 0x23000000u;
   Surf[3].VopType = 1u;
   memset(&In, 0, sizeof(In));
   In.Pp = Pp;
   In.Slices = &Slice;
   In.SliceCount = 1u;
   In.StreamGpu = 0x10000000u;
   In.StreamLength = StreamLength;
   In.Surfaces = Surf;
   In.QtableGpu = 0x30000040u;
   In.DirectMvGpu = 0x31000000u;
   CHECK(vcodec_vdpu121_layout(Pp->vop_width, Pp->vop_height, &L) == VCODEC_VDPU121_OK,
         "%s layout rejected", Name);
   memset(&Img, 0xA5u, sizeof(Img));
   vcodec_mpeg4_img(&In, &L, &Img);
   check_img_full(&Img, Want, Count);
}

/* M1（I-VOP 320x240）：四个参考寄存器都写当前表面，61、62 在 I-VOP 也写；
 * 前向与后向号是 0xFFFF（DXVA 的"没有这个参考"），I-VOP 不取表。 */
static void
case_img_m1 (void)
{
   DXVA_PicParams_MPEG4_PART2 Pp;
   static const uint32_t Want[][2] = {
      { 50, 0x00000100 }, { 51, 0x08001000 }, { 52, 0x00020000 },
      { 53, 0x00000001 }, { 54, 0x0000003F }, { 56, 0x00100000 },
      { 57, 0x00000030 }, { 59, 0xFFC03FE8 }, { 61, 0x30000040 },
      { 62, 0x31000000 }, { 63, 0x20000000 }, { 64, 0x10000000 },
      { 120, 0x0A007800 }, { 122, 0xCA010005 }, { 131, 0x20000000 },
      { 134, 0x20000000 }, { 135, 0x20000000 }, { 136, 0x00008800 },
      { 148, 0x20000000 }, { 153, 0x05000000 },
   };

   memset(&Pp, 0, sizeof(Pp));
   Pp.vop_coding_type = 0u;                    /* I-VOP */
   Pp.vop_width = 320u;
   Pp.vop_height = 240u;
   Pp.vop_quant = 4u;
   Pp.vop_time_increment_resolution = 5u;
   Pp.wDecodedPictureIndex = 0u;
   Pp.wForwardRefPictureIndex = 0xFFFFu;
   Pp.wBackwardRefPictureIndex = 0xFFFFu;
   Pp.intra_dc_vlc_thr = 1u;
   case_m_img(&Pp, 0u, 50u, 4096u, Want,
              (uint32_t)(sizeof(Want) / sizeof(Want[0])), "M1");
}

/* M2（P-VOP 320x240，前向表面记的是 I）：131、148 取前向、134、135 写当前；
 * prev_pic_type 按前向表面的 VopType == 1 判，前向是 I 得 0；rounding 取
 * vop_rounding_type，write_mvs_e 置位（P-VOP 硬件写直接模式缓冲）。 */
static void
case_img_m2 (void)
{
   DXVA_PicParams_MPEG4_PART2 Pp;
   static const uint32_t Want[][2] = {
      { 50, 0x00000100 }, { 51, 0x0C0007F8 }, { 52, 0x00020000 },
      { 53, 0x00000001 }, { 54, 0x0000003F }, { 56, 0x00100000 },
      { 57, 0x00004430 }, { 59, 0xFFC03FE8 }, { 61, 0x30000040 },
      { 62, 0x31000000 }, { 63, 0x21000000 }, { 64, 0x10000008 },
      { 120, 0x0A007800 }, { 122, 0x16000005 }, { 131, 0x20000000 },
      { 134, 0x21000000 }, { 135, 0x21000000 }, { 136, 0x00011002 },
      { 148, 0x20000000 }, { 153, 0x05000000 },
   };

   memset(&Pp, 0, sizeof(Pp));
   Pp.vop_coding_type = 1u;                    /* P-VOP */
   Pp.vop_width = 320u;
   Pp.vop_height = 240u;
   Pp.vop_quant = 6u;
   Pp.vop_time_increment_resolution = 5u;
   Pp.wDecodedPictureIndex = 1u;
   Pp.wForwardRefPictureIndex = 0u;
   Pp.wBackwardRefPictureIndex = 0xFFFFu;
   Pp.vop_rounding_type = 1u;
   Pp.vop_fcode_forward = 2u;
   case_m_img(&Pp, 3u, 45u, 2048u, Want,
              (uint32_t)(sizeof(Want) / sizeof(Want[0])), "M2");
}

/* M3（B-VOP 544x352，后向表面记的是 P，TRB 1 TRD 2）：pic_b_e 与后向参考取
 * 号 1 的表面，prev_pic_type 按后向表面的 VopType 判得 1；rounding 归 0；
 * quant_type、四分之一样本与交替扫描标志置位；137～139 三个比值全写。 */
static void
case_img_m3 (void)
{
   DXVA_PicParams_MPEG4_PART2 Pp;
   static const uint32_t Want[][2] = {
      { 50, 0x00000100 }, { 51, 0x10002320 }, { 52, 0x00020000 },
      { 53, 0x00000001 }, { 54, 0x0000003F }, { 56, 0x00100000 },
      { 57, 0x0000C030 }, { 59, 0xFFC03FE8 }, { 61, 0x30000040 },
      { 62, 0x31000000 }, { 63, 0x22000000 }, { 64, 0x10000008 },
      { 120, 0x1100B000 }, { 122, 0x1F007530 }, { 131, 0x20000000 },
      { 134, 0x21000000 }, { 135, 0x21000000 }, { 136, 0x00088915 },
      { 137, 0x04000000 }, { 138, 0x02AAAAAB }, { 139, 0x04CCCCCD },
      { 148, 0x20000000 }, { 153, 0x05000000 },
   };

   memset(&Pp, 0, sizeof(Pp));
   Pp.vop_coding_type = 2u;                    /* B-VOP */
   Pp.vop_width = 544u;
   Pp.vop_height = 352u;
   Pp.vop_quant = 8u;
   Pp.vop_time_increment_resolution = 30000u;
   Pp.wDecodedPictureIndex = 2u;
   Pp.wForwardRefPictureIndex = 0u;
   Pp.wBackwardRefPictureIndex = 1u;
   Pp.vop_rounding_type = 1u;
   Pp.vop_fcode_forward = 1u;
   Pp.vop_fcode_backward = 2u;
   Pp.quant_type = 1u;
   Pp.quarter_sample = 1u;
   Pp.alternate_vertical_scan_flag = 1u;
   Pp.TRB[0] = 1u;
   Pp.TRD[0] = 2u;
   case_m_img(&Pp, 0u, 71u, 9000u, Want,
              (uint32_t)(sizeof(Want) / sizeof(Want[0])), "M3");
}

/* M4（隔行 P-VOP 720x576，顶场先）：pic_interlace_e 置位、topfieldfirst 写
 * 1；起始位 33、长度从 8 字节基准算（loc 8 的位 97 落在 64 位窗口内）。 */
static void
case_img_m4 (void)
{
   DXVA_PicParams_MPEG4_PART2 Pp;
   static const uint32_t Want[][2] = {
      { 50, 0x00000100 }, { 51, 0x3E001768 }, { 52, 0x00020000 },
      { 53, 0x00000001 }, { 54, 0x0000003F }, { 56, 0x00100000 },
      { 57, 0x00024430 }, { 59, 0xFFC03FE8 }, { 61, 0x30000040 },
      { 62, 0x31000000 }, { 63, 0x23000000 }, { 64, 0x10000008 },
      { 120, 0x16812020 }, { 122, 0x86000019 }, { 131, 0x21000000 },
      { 134, 0x23000000 }, { 135, 0x23000000 }, { 136, 0x00019801 },
      { 148, 0x21000000 }, { 153, 0x05000000 },
   };

   memset(&Pp, 0, sizeof(Pp));
   Pp.vop_coding_type = 1u;                    /* P-VOP */
   Pp.vop_width = 720u;
   Pp.vop_height = 576u;
   Pp.vop_quant = 31u;
   Pp.vop_time_increment_resolution = 25u;
   Pp.wDecodedPictureIndex = 3u;
   Pp.wForwardRefPictureIndex = 1u;
   Pp.wBackwardRefPictureIndex = 0xFFFFu;
   Pp.interlaced = 1u;
   Pp.top_field_first = 1u;
   Pp.vop_fcode_forward = 3u;
   case_m_img(&Pp, 8u, 33u, 6000u, Want,
              (uint32_t)(sizeof(Want) / sizeof(Want[0])), "M4");
}

/* H1（H.263 短头 P 176x144，前向表面记的是 P）：61、62 保持 0，120 写宽高
 * 对 16 的余数（176、144 都是 16 的倍数，余数 0），122 只有同步标记与起始位，
 * f_code 前向两个半字节写 1，prev_pic_type 按前向表面的 VopType 判得 1。 */
static void
case_img_h1 (void)
{
   DXVA_PicParams_MPEG4_PART2 Pp;
   static const uint32_t Want[][2] = {
      { 50, 0x00000100 }, { 51, 0x140005DC }, { 52, 0x00020000 },
      { 53, 0x00000002 }, { 54, 0x0000003F }, { 56, 0x00100000 },
      { 57, 0x00004030 }, { 59, 0xFFC03FE8 }, { 63, 0x20000000 },
      { 64, 0x10000000 }, { 120, 0x05804800 }, { 122, 0xA2000000 },
      { 131, 0x21000000 }, { 134, 0x20000000 }, { 135, 0x20000000 },
      { 136, 0x00008801 }, { 148, 0x21000000 }, { 153, 0x05000000 },
   };

   memset(&Pp, 0, sizeof(Pp));
   Pp.short_video_header = 1u;
   Pp.vop_coding_type = 1u;                    /* P-VOP */
   Pp.vop_width = 176u;
   Pp.vop_height = 144u;
   Pp.vop_quant = 10u;
   Pp.wDecodedPictureIndex = 0u;
   Pp.wForwardRefPictureIndex = 1u;
   Pp.wBackwardRefPictureIndex = 0xFFFFu;
   case_m_img(&Pp, 0u, 40u, 1500u, Want,
              (uint32_t)(sizeof(Want) / sizeof(Want[0])), "H1");
}

/* H2（H.263 短头 I 128x96）：pic_inter_e 清 0，四个参考寄存器都写当前表面，
 * prev_pic_type 写 0。 */
static void
case_img_h2 (void)
{
   DXVA_PicParams_MPEG4_PART2 Pp;
   static const uint32_t Want[][2] = {
      { 50, 0x00000100 }, { 51, 0x02000320 }, { 52, 0x00020000 },
      { 53, 0x00000002 }, { 54, 0x0000003F }, { 56, 0x00100000 },
      { 57, 0x00000030 }, { 59, 0xFFC03FE8 }, { 63, 0x22000000 },
      { 64, 0x10000000 }, { 120, 0x04003000 }, { 122, 0x96000000 },
      { 131, 0x22000000 }, { 134, 0x22000000 }, { 135, 0x22000000 },
      { 136, 0x00008800 }, { 148, 0x22000000 }, { 153, 0x05000000 },
   };

   memset(&Pp, 0, sizeof(Pp));
   Pp.short_video_header = 1u;
   Pp.vop_coding_type = 0u;                    /* I-VOP */
   Pp.vop_width = 128u;
   Pp.vop_height = 96u;
   Pp.vop_quant = 1u;
   Pp.wDecodedPictureIndex = 2u;
   Pp.wForwardRefPictureIndex = 0xFFFFu;
   Pp.wBackwardRefPictureIndex = 0xFFFFu;
   case_m_img(&Pp, 0u, 37u, 800u, Want,
              (uint32_t)(sizeof(Want) / sizeof(Want[0])), "H2");
}

/* 端到端用例共用的表面表：与映像用例同一组（表面 0 是 I、1 与 3 记为 P，
 * 2 记为 B）。入口读表面号对应的 Luma 与 VopType。 */
static VCODEC_VDPU121_SURFACE build_surfaces[VCODEC_VDPU121_MAX_SURFACES];

static void
init_build_surfaces (void)
{
   memset(build_surfaces, 0, sizeof(build_surfaces));
   build_surfaces[0].Luma = 0x20000000u;
   build_surfaces[1].Luma = 0x21000000u;
   build_surfaces[1].VopType = 1u;
   build_surfaces[2].Luma = 0x22000000u;
   build_surfaces[3].Luma = 0x23000000u;
   build_surfaces[3].VopType = 1u;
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
 * 核入口发出的写表与映像用例逐条相同。Exp 是寄存器号与值的成对表（其余
 * 寄存器为 0），取自映像用例的期望。单元 4 的 MPEG 系地址表有 8 个偏移
 * （61、62、63、64、131、134、135、148），只有值非 0 的条目标地址；MPEG-4 三
 * 种 VOP 八条全非 0，H.263 的 61、62 为 0 只剩六条。
 */
static void
check_build_table (const char *Name, const RKG_VID_SUB_PRIV *P,
                   const uint32_t *Exp, uint32_t ExpCount, uint32_t AddrCount)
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
   CHECK(N == AddrCount, "%s %u flagged addresses, expected %u", Name,
         (unsigned)N, (unsigned)AddrCount);
}

/* 端到端 M3：用例 M3 的输入（B-VOP、quant_type 1），量化矩阵取 Q1 的
 * 规律输入（帧内 Z 字形第 i 项 = i + 1、帧间 = 100 + i）。 */
static void
case_build_m3 (void)
{
   static const uint32_t Exp[] = {
      50, 0x00000100u, 51, 0x10002320u, 52, 0x00020000u, 53, 0x00000001u,
      54, 0x0000003Fu, 56, 0x00100000u, 57, 0x0000C030u, 59, 0xFFC03FE8u,
      61, 0x30000040u, 62, 0x31000000u, 63, 0x22000000u, 64, 0x10000008u,
      120, 0x1100B000u, 122, 0x1F007530u, 131, 0x20000000u, 134, 0x21000000u,
      135, 0x21000000u, 136, 0x00088915u, 137, 0x04000000u, 138, 0x02AAAAABu,
      139, 0x04CCCCCDu, 148, 0x20000000u, 153, 0x05000000u,
   };
   DXVA_PicParams_MPEG4_PART2 Pp;
   DXVA_QmatrixData Qm;
   DXVA_SliceInfo Slice;
   VCODEC_MPEG4_BUILD_IN In;
   VCODEC_MPEG4_BUILD_OUT Out;
   VCODEC_MPEG4_ERROR Err;
   RKG_VID_SUB_PRIV P;
   uint8_t Qtable[VCODEC_MPEG4_QTABLE_SIZE];
   uint32_t Ret;

   init_build_surfaces();
   memset(&Pp, 0, sizeof(Pp));
   Pp.vop_coded = 1u;
   Pp.vop_coding_type = 2u;                    /* B-VOP */
   Pp.vop_width = 544u;
   Pp.vop_height = 352u;
   Pp.vop_quant = 8u;
   Pp.vop_time_increment_resolution = 30000u;
   Pp.wDecodedPictureIndex = 2u;
   Pp.wForwardRefPictureIndex = 0u;
   Pp.wBackwardRefPictureIndex = 1u;
   Pp.vop_rounding_type = 1u;
   Pp.vop_fcode_forward = 1u;
   Pp.vop_fcode_backward = 2u;
   Pp.quant_type = 1u;
   Pp.quarter_sample = 1u;
   Pp.alternate_vertical_scan_flag = 1u;
   Pp.TRB[0] = 1u;
   Pp.TRD[0] = 2u;
   memset(&Slice, 0, sizeof(Slice));
   Slice.dwSliceDataLocation = 0u;
   Slice.wMBbitOffset = 71u;
   memset(&Qm, 0, sizeof(Qm));
   Qm.bNewQmatrix[0] = 1u;
   Qm.bNewQmatrix[1] = 1u;
   for (uint32_t i = 0; i < 64u; i++) {
      Qm.Qmatrix[0][i] = (WORD)(i + 1u);
      Qm.Qmatrix[1][i] = (WORD)(100u + i);
   }
   memset(&In, 0, sizeof(In));
   In.Pp = &Pp;
   In.Qm = &Qm;
   In.Slices = &Slice;
   In.SliceCount = 1u;
   In.StreamGpu = 0x10000000u;
   In.StreamLength = 9000u;
   In.Surfaces = build_surfaces;
   In.QtableGpu = 0x30000040u;
   In.QtableCpu = Qtable;
   In.DirectMvGpu = 0x31000000u;
   memset(Qtable, 0xAA, sizeof(Qtable));
   memset(&P, 0, sizeof(P));
   memset(&Out, 0xAA, sizeof(Out));

   Ret = vcodec_mpeg4_build(&In, &P, &Out, &Err);
   CHECK(Ret == VCODEC_MPEG4_OK, "M3 build returned %s",
         vcodec_mpeg4_reason_name(Ret));
   CHECK(Err.Code == VCODEC_MPEG4_OK && Err.Field == NULL && Err.Value == 0u,
         "M3 err code %s field %s value %u", vcodec_mpeg4_reason_name(Err.Code),
         Err.Field != NULL ? Err.Field : "(null)", (unsigned)Err.Value);
   CHECK(P.Format == VCODEC_WTAB_FMT_MPEG4, "M3 format 0x%X, expected 0x201",
         (unsigned)P.Format);
   CHECK(Out.Format == VCODEC_WTAB_FMT_MPEG4 && Out.VopType == 2u,
         "M3 out format 0x%X vop %u, expected 0x201 and 2",
         (unsigned)Out.Format, (unsigned)Out.VopType);
   check_build_table("M3", &P, Exp,
                     (uint32_t)(sizeof(Exp) / sizeof(Exp[0])), 8u);
   CHECK(crc32_buf(Qtable, sizeof(Qtable)) == 0xA964A06Cu,
         "M3 qtable crc32 0x%08X, expected 0xA964A06C",
         crc32_buf(Qtable, sizeof(Qtable)));
}

/* 端到端 H1：用例 H1 的输入（H.263 短头 P），量化表缓冲交 NULL，量化表与
 * 直接模式地址给非 0 值证明短头不用它们（寄存器 61、62 保持 0）。 */
static void
case_build_h1 (void)
{
   static const uint32_t Exp[] = {
      50, 0x00000100u, 51, 0x140005DCu, 52, 0x00020000u, 53, 0x00000002u,
      54, 0x0000003Fu, 56, 0x00100000u, 57, 0x00004030u, 59, 0xFFC03FE8u,
      63, 0x20000000u, 64, 0x10000000u, 120, 0x05804800u, 122, 0xA2000000u,
      131, 0x21000000u, 134, 0x20000000u, 135, 0x20000000u, 136, 0x00008801u,
      148, 0x21000000u, 153, 0x05000000u,
   };
   DXVA_PicParams_MPEG4_PART2 Pp;
   DXVA_SliceInfo Slice;
   VCODEC_MPEG4_BUILD_IN In;
   VCODEC_MPEG4_BUILD_OUT Out;
   VCODEC_MPEG4_ERROR Err;
   RKG_VID_SUB_PRIV P;
   uint32_t Ret;

   init_build_surfaces();
   memset(&Pp, 0, sizeof(Pp));
   Pp.vop_coded = 1u;
   Pp.short_video_header = 1u;
   Pp.vop_coding_type = 1u;                    /* P-VOP */
   Pp.vop_width = 176u;
   Pp.vop_height = 144u;
   Pp.vop_quant = 10u;
   Pp.wDecodedPictureIndex = 0u;
   Pp.wForwardRefPictureIndex = 1u;
   Pp.wBackwardRefPictureIndex = 0xFFFFu;
   memset(&Slice, 0, sizeof(Slice));
   Slice.wMBbitOffset = 40u;
   memset(&In, 0, sizeof(In));
   In.Pp = &Pp;
   In.Slices = &Slice;
   In.SliceCount = 1u;
   In.StreamGpu = 0x10000000u;
   In.StreamLength = 1500u;
   In.Surfaces = build_surfaces;
   In.QtableGpu = 0x30000040u;                 /* 短头不用 */
   In.DirectMvGpu = 0x31000000u;               /* 短头不用 */
   memset(&P, 0, sizeof(P));
   memset(&Out, 0xAA, sizeof(Out));

   Ret = vcodec_mpeg4_build(&In, &P, &Out, &Err);
   CHECK(Ret == VCODEC_MPEG4_OK, "H1 build returned %s",
         vcodec_mpeg4_reason_name(Ret));
   CHECK(P.Format == VCODEC_WTAB_FMT_H263, "H1 format 0x%X, expected 0x202",
         (unsigned)P.Format);
   CHECK(Out.Format == VCODEC_WTAB_FMT_H263 && Out.VopType == 1u,
         "H1 out format 0x%X vop %u, expected 0x202 and 1",
         (unsigned)Out.Format, (unsigned)Out.VopType);
   check_build_table("H1", &P, Exp,
                     (uint32_t)(sizeof(Exp) / sizeof(Exp[0])), 6u);
}

/* 端到端 M1：用例 M1 的输入（I-VOP，quant_type 0、Qm NULL，前向与后向号
 * 都是 0xFFFF），量化表写缺省表。 */
static void
case_build_m1 (void)
{
   static const uint32_t Exp[] = {
      50, 0x00000100u, 51, 0x08001000u, 52, 0x00020000u, 53, 0x00000001u,
      54, 0x0000003Fu, 56, 0x00100000u, 57, 0x00000030u, 59, 0xFFC03FE8u,
      61, 0x30000040u, 62, 0x31000000u, 63, 0x20000000u, 64, 0x10000000u,
      120, 0x0A007800u, 122, 0xCA010005u, 131, 0x20000000u, 134, 0x20000000u,
      135, 0x20000000u, 136, 0x00008800u, 148, 0x20000000u, 153, 0x05000000u,
   };
   DXVA_PicParams_MPEG4_PART2 Pp;
   DXVA_SliceInfo Slice;
   VCODEC_MPEG4_BUILD_IN In;
   VCODEC_MPEG4_BUILD_OUT Out;
   VCODEC_MPEG4_ERROR Err;
   RKG_VID_SUB_PRIV P;
   uint8_t Qtable[VCODEC_MPEG4_QTABLE_SIZE];
   uint32_t Ret;

   init_build_surfaces();
   memset(&Pp, 0, sizeof(Pp));
   Pp.vop_coded = 1u;
   Pp.vop_coding_type = 0u;                    /* I-VOP */
   Pp.vop_width = 320u;
   Pp.vop_height = 240u;
   Pp.vop_quant = 4u;
   Pp.vop_time_increment_resolution = 5u;
   Pp.wDecodedPictureIndex = 0u;
   Pp.wForwardRefPictureIndex = 0xFFFFu;
   Pp.wBackwardRefPictureIndex = 0xFFFFu;
   Pp.intra_dc_vlc_thr = 1u;
   memset(&Slice, 0, sizeof(Slice));
   Slice.wMBbitOffset = 50u;
   memset(&In, 0, sizeof(In));
   In.Pp = &Pp;
   In.Slices = &Slice;
   In.SliceCount = 1u;
   In.StreamGpu = 0x10000000u;
   In.StreamLength = 4096u;
   In.Surfaces = build_surfaces;
   In.QtableGpu = 0x30000040u;
   In.QtableCpu = Qtable;
   In.DirectMvGpu = 0x31000000u;
   memset(Qtable, 0xAA, sizeof(Qtable));
   memset(&P, 0, sizeof(P));
   memset(&Out, 0xAA, sizeof(Out));

   Ret = vcodec_mpeg4_build(&In, &P, &Out, &Err);
   CHECK(Ret == VCODEC_MPEG4_OK, "M1 build returned %s",
         vcodec_mpeg4_reason_name(Ret));
   CHECK(P.Format == VCODEC_WTAB_FMT_MPEG4, "M1 format 0x%X, expected 0x201",
         (unsigned)P.Format);
   CHECK(Out.Format == VCODEC_WTAB_FMT_MPEG4 && Out.VopType == 0u,
         "M1 out format 0x%X vop %u, expected 0x201 and 0",
         (unsigned)Out.Format, (unsigned)Out.VopType);
   check_build_table("M1", &P, Exp,
                     (uint32_t)(sizeof(Exp) / sizeof(Exp[0])), 8u);
   CHECK(crc32_buf(Qtable, sizeof(Qtable)) == 0x36B2D527u,
         "M1 qtable crc32 0x%08X, expected 0x36B2D527",
         crc32_buf(Qtable, sizeof(Qtable)));
}

/* 拒绝用例的基准输入：MPEG-4 的 P-VOP 320x240、一片（位置 0、宏块位偏移 50、
 * 8000 位）、码流 4096 字节、表面表与端到端用例相同、量化矩阵两张都交。各用
 * 例只改引起拒绝的那一项。 */
static void
fill_reject_base (DXVA_PicParams_MPEG4_PART2 *Pp, DXVA_SliceInfo *Si,
                  VCODEC_MPEG4_BUILD_IN *In, uint8_t *Qtable,
                  DXVA_QmatrixData *Qm)
{
   init_build_surfaces();
   memset(Pp, 0, sizeof(*Pp));
   Pp->vop_coding_type = 1u;                   /* P-VOP */
   Pp->vop_coded = 1u;
   Pp->vop_width = 320u;
   Pp->vop_height = 240u;
   Pp->vop_quant = 4u;
   Pp->wDecodedPictureIndex = 0u;
   Pp->wForwardRefPictureIndex = 0u;
   Pp->wBackwardRefPictureIndex = 0xFFFFu;
   Pp->TRB[0] = 1u;
   Pp->TRD[0] = 2u;
   memset(Qm, 0, sizeof(*Qm));
   Qm->bNewQmatrix[0] = 1u;
   Qm->bNewQmatrix[1] = 1u;
   memset(Si, 0, sizeof(*Si));
   Si->dwSliceDataLocation = 0u;
   Si->wMBbitOffset = 50u;
   Si->dwSliceBitsInBuffer = 8000u;
   memset(Qtable, 0xAA, VCODEC_MPEG4_QTABLE_SIZE);
   memset(In, 0, sizeof(*In));
   In->Pp = Pp;
   In->Slices = Si;
   In->SliceCount = 1u;
   In->StreamGpu = 0x10000000u;
   In->StreamLength = 4096u;
   In->Surfaces = build_surfaces;
   In->QtableGpu = 0x30000040u;
   In->QtableCpu = Qtable;
   In->DirectMvGpu = 0x31000000u;
   In->Qm = Qm;
}

/* 核一次拒绝：原因码、字段名与取值三项，另核 Reg 与 SubCode 为 0（不是写表
 * 拒绝）、出参没有被填。 */
static void
check_reject (const char *Name, const VCODEC_MPEG4_BUILD_IN *In, uint32_t Code,
              const char *Field, uint32_t Value)
{
   VCODEC_MPEG4_BUILD_OUT Out;
   VCODEC_MPEG4_ERROR      Err;
   RKG_VID_SUB_PRIV        P;
   uint32_t                Ret;

   memset(&Err, 0, sizeof(Err));
   memset(&P, 0, sizeof(P));
   memset(&Out, 0xA5, sizeof(Out));
   Ret = vcodec_mpeg4_build(In, &P, &Out, &Err);
   CHECK(Ret == Code, "%s returned %s, expected %s", Name,
         vcodec_mpeg4_reason_name(Ret), vcodec_mpeg4_reason_name(Code));
   CHECK(Err.Code == Code, "%s err code %s, expected %s", Name,
         vcodec_mpeg4_reason_name(Err.Code), vcodec_mpeg4_reason_name(Code));
   CHECK(Err.Field != NULL && strcmp(Err.Field, Field) == 0,
         "%s field %s, expected %s", Name,
         Err.Field != NULL ? Err.Field : "(null)", Field);
   CHECK(Err.Value == Value, "%s value %u, expected %u", Name,
         (unsigned)Err.Value, (unsigned)Value);
   CHECK(Err.Reg == 0u && Err.SubCode == 0u,
         "%s reg 0x%X subcode %u, expected 0 and 0", Name,
         (unsigned)Err.Reg, (unsigned)Err.SubCode);
   CHECK(Out.Format == 0xA5A5u && Out.VopType == 0xA5u,
         "%s filled the output on a reject", Name);
}

/* 指针、N-VOP、VOP 类型、工具位、量化与尺寸的拒绝。 */
static void
case_reject_head (void)
{
   DXVA_PicParams_MPEG4_PART2 Pp;
   DXVA_SliceInfo Si;
   VCODEC_MPEG4_BUILD_IN In;
   VCODEC_MPEG4_ERROR Err;
   uint8_t Qtable[VCODEC_MPEG4_QTABLE_SIZE];
   DXVA_QmatrixData Qm;
   uint32_t Ret;

   fill_reject_base(&Pp, &Si, &In, Qtable, &Qm);

   check_reject("pointer in", NULL, VCODEC_MPEG4_REJ_POINTER, "in", 0u);

   In.Pp = NULL;
   check_reject("pointer pp", &In, VCODEC_MPEG4_REJ_POINTER, "pp", 0u);
   In.Pp = &Pp;

   In.Slices = NULL;
   check_reject("pointer slices", &In, VCODEC_MPEG4_REJ_POINTER,
                "slices", 0u);
   In.Slices = &Si;

   In.Surfaces = NULL;
   check_reject("pointer surfaces", &In, VCODEC_MPEG4_REJ_POINTER,
                "surfaces", 0u);
   In.Surfaces = build_surfaces;

   /* 写表为空：不能交给 check_reject（它要传出参），写一段。 */
   memset(&Err, 0, sizeof(Err));
   Ret = vcodec_mpeg4_build(&In, NULL, NULL, &Err);
   CHECK(Ret == VCODEC_MPEG4_REJ_POINTER, "pointer priv returned %s",
         vcodec_mpeg4_reason_name(Ret));
   CHECK(Err.Field != NULL && strcmp(Err.Field, "priv") == 0 &&
         Err.Value == 0u, "pointer priv field %s",
         Err.Field != NULL ? Err.Field : "(null)");

   In.QtableCpu = NULL;
   check_reject("pointer qtable", &In, VCODEC_MPEG4_REJ_POINTER,
                "qtable_cpu", 0u);
   In.QtableCpu = Qtable;

   /* N-VOP */
   Pp.vop_coded = 0u;
   check_reject("vop_coded 0", &In, VCODEC_MPEG4_REJ_NOT_CODED,
                "pp.vop_coded", 0u);
   Pp.vop_coded = 1u;

   /* VOP 类型：MPEG-4 的 S-VOP 与短头的 B */
   Pp.vop_coding_type = 3u;
   check_reject("vop type 3", &In, VCODEC_MPEG4_REJ_VOP_TYPE,
                "pp.vop_coding_type", 3u);
   Pp.vop_coding_type = 1u;
   Pp.short_video_header = 1u;
   Pp.vop_coding_type = 2u;
   check_reject("h263 vop type 2", &In, VCODEC_MPEG4_REJ_VOP_TYPE,
                "pp.vop_coding_type", 2u);
   Pp.short_video_header = 0u;
   Pp.vop_coding_type = 1u;

   /* 工具位：四个字段各一次 */
   Pp.sprite_enable = 1u;
   check_reject("sprite", &In, VCODEC_MPEG4_REJ_TOOL,
                "pp.sprite_enable", 1u);
   Pp.sprite_enable = 0u;
   Pp.data_partitioned = 1u;
   check_reject("data partitioned", &In, VCODEC_MPEG4_REJ_TOOL,
                "pp.data_partitioned", 1u);
   Pp.data_partitioned = 0u;
   Pp.reversible_vlc = 1u;
   check_reject("reversible vlc", &In, VCODEC_MPEG4_REJ_TOOL,
                "pp.reversible_vlc", 1u);
   Pp.reversible_vlc = 0u;
   Pp.reduced_resolution_vop_enable = 1u;
   check_reject("reduced resolution", &In, VCODEC_MPEG4_REJ_TOOL,
                "pp.reduced_resolution_vop_enable", 1u);
   Pp.reduced_resolution_vop_enable = 0u;

   /* 量化：0 与 32 都在 1～31 之外 */
   Pp.vop_quant = 0u;
   check_reject("quant 0", &In, VCODEC_MPEG4_REJ_QUANT,
                "pp.vop_quant", 0u);
   Pp.vop_quant = 32u;
   check_reject("quant 32", &In, VCODEC_MPEG4_REJ_QUANT,
                "pp.vop_quant", 32u);
   Pp.vop_quant = 4u;

   /* 尺寸：宽 1936 越上限；高 32 越下限 */
   Pp.vop_width = 1936u;
   check_reject("size width", &In, VCODEC_MPEG4_REJ_SIZE,
                "pic.width", 1936u);
   Pp.vop_width = 320u;
   Pp.vop_height = 32u;
   check_reject("size height", &In, VCODEC_MPEG4_REJ_SIZE,
                "pic.height", 32u);
   Pp.vop_height = 240u;

   /* 量化矩阵：quant_type 1 时矩阵没交、两张标志有一个为 0 都拒绝 */
   Pp.quant_type = 1u;
   In.Qm = NULL;
   check_reject("qmatrix null", &In, VCODEC_MPEG4_REJ_QMATRIX, "qm", 0u);
   In.Qm = &Qm;
   Qm.bNewQmatrix[1] = 0u;
   check_reject("qmatrix flag 1", &In, VCODEC_MPEG4_REJ_QMATRIX,
                "qm.bNewQmatrix[1]", 0u);
   Qm.bNewQmatrix[1] = 1u;
   Qm.bNewQmatrix[0] = 0u;
   check_reject("qmatrix flag 0", &In, VCODEC_MPEG4_REJ_QMATRIX,
                "qm.bNewQmatrix[0]", 0u);
   Qm.bNewQmatrix[0] = 1u;
}

/* 片表的拒绝：片数 0、片被切开、起始位越界、宏块数据起点越过码流、片末越过
 * 码流。 */
static void
case_reject_slices (void)
{
   DXVA_PicParams_MPEG4_PART2 Pp;
   DXVA_SliceInfo Si;
   VCODEC_MPEG4_BUILD_IN In;
   uint8_t Qtable[VCODEC_MPEG4_QTABLE_SIZE];
   DXVA_QmatrixData Qm;

   fill_reject_base(&Pp, &Si, &In, Qtable, &Qm);

   In.SliceCount = 0u;
   check_reject("slice count 0", &In, VCODEC_MPEG4_REJ_SLICE_COUNT,
                "slice_count", 0u);
   In.SliceCount = 1u;

   Si.wBadSliceChopping = 1u;
   check_reject("slice chopped", &In, VCODEC_MPEG4_REJ_SLICE_CHOP,
                "slice.bad_slice_chopping", 1u);
   Si.wBadSliceChopping = 0u;

   Si.bStartCodeBitOffset = 8u;
   check_reject("slice start bit", &In, VCODEC_MPEG4_REJ_SLICE_RANGE,
                "slice.start_code_bit_offset", 8u);
   Si.bStartCodeBitOffset = 0u;

   /* B / 8 = StreamLength：位置 0、起始位 0、宏块位偏移 32768 */
   Si.wMBbitOffset = 32768u;
   check_reject("slice mb past stream", &In, VCODEC_MPEG4_REJ_SLICE_RANGE,
                "slice.mb_bit_offset", 32768u);
   Si.wMBbitOffset = 50u;

   /* 片末：位置 13、8000 位（1000 字节）越过 1000 字节的码流 */
   Si.dwSliceDataLocation = 13u;
   In.StreamLength = 1000u;
   check_reject("slice past stream", &In, VCODEC_MPEG4_REJ_SLICE_RANGE,
                "slice.data_location", 13u);
}

/* B-VOP 时间比值的拒绝：TRD 0、TRB 0、TRB 不小于 TRD。 */
static void
case_reject_trb (void)
{
   DXVA_PicParams_MPEG4_PART2 Pp;
   DXVA_SliceInfo Si;
   VCODEC_MPEG4_BUILD_IN In;
   uint8_t Qtable[VCODEC_MPEG4_QTABLE_SIZE];
   DXVA_QmatrixData Qm;

   fill_reject_base(&Pp, &Si, &In, Qtable, &Qm);
   Pp.vop_coding_type = 2u;                    /* B-VOP */
   Pp.wBackwardRefPictureIndex = 1u;

   Pp.TRD[0] = 0u;
   check_reject("trd 0", &In, VCODEC_MPEG4_REJ_TRB, "pp.trd", 0u);
   Pp.TRD[0] = 2u;
   Pp.TRB[0] = 0u;
   check_reject("trb 0", &In, VCODEC_MPEG4_REJ_TRB, "pp.trb", 0u);
   Pp.TRB[0] = 2u;
   check_reject("trb equals trd", &In, VCODEC_MPEG4_REJ_TRB, "pp.trb", 2u);
}

/* 对齐的拒绝：码流不是 8 字节对齐；量化表与直接模式缓冲不是 64 字节对齐。 */
static void
case_reject_align (void)
{
   DXVA_PicParams_MPEG4_PART2 Pp;
   DXVA_SliceInfo Si;
   VCODEC_MPEG4_BUILD_IN In;
   uint8_t Qtable[VCODEC_MPEG4_QTABLE_SIZE];
   DXVA_QmatrixData Qm;

   fill_reject_base(&Pp, &Si, &In, Qtable, &Qm);

   In.StreamGpu = 0x10000004u;
   check_reject("align stream", &In, VCODEC_MPEG4_REJ_ALIGN,
                "stream_gpu", 0x10000004u);
   In.StreamGpu = 0x10000000u;

   In.QtableGpu = 0x30000020u;
   check_reject("align qtable", &In, VCODEC_MPEG4_REJ_ALIGN,
                "qtable_gpu", 0x30000020u);
   In.QtableGpu = 0x30000040u;

   In.DirectMvGpu = 0x31000020u;
   check_reject("align direct mv", &In, VCODEC_MPEG4_REJ_ALIGN,
                "direct_mv_gpu", 0x31000020u);
}

/* 表面的拒绝：P-VOP 前向号 0xFFFF（"没有这个参考"）、前向表面有号但没有原生
 * 缓冲、当前表面号 128、B-VOP 后向号 0xFFFF。 */
static void
case_reject_surface (void)
{
   static VCODEC_VDPU121_SURFACE holes[VCODEC_VDPU121_MAX_SURFACES];
   DXVA_PicParams_MPEG4_PART2 Pp;
   DXVA_SliceInfo Si;
   VCODEC_MPEG4_BUILD_IN In;
   uint8_t Qtable[VCODEC_MPEG4_QTABLE_SIZE];
   DXVA_QmatrixData Qm;

   fill_reject_base(&Pp, &Si, &In, Qtable, &Qm);

   Pp.wForwardRefPictureIndex = 0xFFFFu;
   check_reject("surface fwd 0xffff", &In, VCODEC_MPEG4_REJ_SURFACE,
                "pp.forward_ref_index", 65535u);

   memcpy(holes, build_surfaces, sizeof(holes));
   holes[2].Luma = 0u;
   In.Surfaces = holes;
   Pp.wForwardRefPictureIndex = 2u;
   check_reject("surface fwd luma 0", &In, VCODEC_MPEG4_REJ_SURFACE,
                "pp.forward_ref_index", 2u);
   In.Surfaces = build_surfaces;

   Pp.wForwardRefPictureIndex = 0u;
   Pp.wDecodedPictureIndex = 128u;
   check_reject("surface current 128", &In, VCODEC_MPEG4_REJ_SURFACE,
                "pp.decoded_picture_index", 128u);
   Pp.wDecodedPictureIndex = 0u;

   Pp.vop_coding_type = 2u;
   Pp.TRB[0] = 1u;
   Pp.wBackwardRefPictureIndex = 0xFFFFu;
   check_reject("surface bwd 0xffff", &In, VCODEC_MPEG4_REJ_SURFACE,
                "pp.backward_ref_index", 65535u);
}

/* 发出失败：预留区只覆盖码流（[0x10000000, 0x10001000)），码流地址
 * 0x10000000 落在里面，写表核对在偏移 0x100（寄存器 64）那条按 IOVA_RESV 拒
 * 绝。量化表在发出之前已写进 QtableCpu，出参不改。 */
static void
case_reject_wtab (void)
{
   DXVA_PicParams_MPEG4_PART2 Pp;
   DXVA_SliceInfo Si;
   VCODEC_MPEG4_BUILD_IN In;
   VCODEC_MPEG4_BUILD_OUT Out;
   VCODEC_MPEG4_ERROR Err;
   RKG_VID_SUB_PRIV P;
   uint8_t Qtable[VCODEC_MPEG4_QTABLE_SIZE];
   DXVA_QmatrixData Qm;
   uint32_t Ret;

   fill_reject_base(&Pp, &Si, &In, Qtable, &Qm);
   In.ResvStart = 0x10000000u;
   In.ResvSize = 0x1000u;
   memset(Qtable, 0xAA, sizeof(Qtable));
   memset(&P, 0, sizeof(P));
   memset(&Out, 0xA5, sizeof(Out));

   Ret = vcodec_mpeg4_build(&In, &P, &Out, &Err);
   CHECK(Ret == VCODEC_MPEG4_REJ_WTAB, "WTAB build returned %s",
         vcodec_mpeg4_reason_name(Ret));
   CHECK(Err.Code == VCODEC_MPEG4_REJ_WTAB, "WTAB err code %s",
         vcodec_mpeg4_reason_name(Err.Code));
   CHECK(Err.SubCode == VCODEC_WTAB_REJ_IOVA_RESV, "WTAB subcode %s",
         vcodec_wtab_reason_name(Err.SubCode));
   CHECK(Err.Reg == 0x100u, "WTAB reg 0x%X, expected 0x100", (unsigned)Err.Reg);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "entry.value") == 0,
         "WTAB field %s, expected entry.value",
         Err.Field != NULL ? Err.Field : "(null)");
   CHECK(Err.Value == 0x10000000u, "WTAB value 0x%X, expected 0x10000000",
         (unsigned)Err.Value);
   CHECK(Out.Format == 0xA5A5u && Out.VopType == 0xA5u,
         "WTAB filled the output");
   CHECK(Qtable[0] == 8u, "WTAB qtable [0] %u, expected the default table 8",
         (unsigned)Qtable[0]);
}

int
main(void)
{
   case_dxr_size();
   case_q0();
   case_q1();
   case_ratios();
   case_reason_name();
   case_img_m1();
   case_img_m2();
   case_img_m3();
   case_img_m4();
   case_img_h1();
   case_img_h2();
   case_build_m3();
   case_build_h1();
   case_build_m1();
   case_reject_head();
   case_reject_slices();
   case_reject_trb();
   case_reject_align();
   case_reject_surface();
   case_reject_wtab();

   if (failures) {
      printf("vcodec_mpeg4: %d failure(s)\n", failures);
      return 1;
   }
   printf("vcodec_mpeg4: all passed\n");
   return 0;
}

