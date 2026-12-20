/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoLegacyState_test.cpp --
 *    VideoLegacyState.h 纯逻辑的逐值单测（VDPU121 三种旧格式的解码器状态）。
 *      1. 结构大小：SDK dxva.h 的六个结构按 #pragma pack(1) 的打包，文件头部用
 *         static_assert 锁住（44、516、22、62、1168、10）。
 *      2. 缓冲规则：六种格式各一份规则与各接一组合法缓冲；量化矩阵多一份、
 *         片多一片、少码流、两份片控制按现有原因；VP8 交量化矩阵按
 *         QUANT_MATRIX 拒。
 *      3. 块大小：48×48、176×144、720×576、1920×1080、1920×1088、1432×888 的
 *         FrameSize、SegmapSize 与 DirectMvSize 逐项等于参考实现的布局算式；
 *         47×48、1936×1088、1920×1104 拒 VCODEC_VDPU121_REJ_SIZE。
 *      4. MPEG-1/2 组输入（真实输入）：tcela-6 的图像参数（寄存器库映像用例 A
 *         的 720×480）与两张量化矩阵，三种 CODEC_MPEG* 各一次，Mode 依次为
 *         MPEG2、MPEG1、BOTH，其余字段与调用方给的值一致。
 *      5. MPEG-4 组输入（真实输入）：寄存器库映像用例 M1（I-VOP 320×240）与
 *         M3（B-VOP 544×352，TRB 1 TRD 2）的两份图像参数，字段透传含
 *         DirectMvGpu。
 *      6. VP8 组输入（真实输入）：vp80-00-comprehensive-001 第 0、1 帧，帧头由
 *         vcodec_vp8_hdr_parse 解出后按宿主口径填 DXVA（与寄存器库单测同一份
 *         填法），关键帧判定真、假，分段图与概率表的地址透传。
 *      7. 等关键帧：置位后依次交 P、I（MPEG-2）、P-VOP、I-VOP（MPEG-4）、帧间、
 *         关键（VP8）：非关键帧拒、关键帧清除；拒绝字段 wait-key 与各格式的
 *         关键帧字段名。
 *      8. "未定/未指定"的取值：bPicStructure 0（状态层不判结构）、
 *         vop_coding_type 3（S-VOP 不是关键帧）、VP8 的 Index7Bits 0x7F（无效
 *         参考）、MPEG 系表面号 128 与 0xFFFF（越界）。
 *      9. N-VOP：vop_coded = 0 判为 N-VOP，= 1 不是；MPEG 系与 VP8 恒假。
 *     10. 表面号表：写入（换号覆盖、VopType 清 0）、VopType 记录、按 Luma 清
 *         项、按号 forget。
 *
 *    真实输入（
 *    第一个序列头的两张（与寄存器库单测 vcodec_mpeg2_test.c 同一份，脚本生成）；
 *    VP8 取本机真实样本 vp80-00-comprehensive-001.ivf 的第 0、1 帧载荷（与
 *    vcodec_vp8_test.c 同一份，脚本生成）；MPEG-4 取寄存器库映像用例 M1/M3 的
 *    图像参数。运行时还没有调过这些视频入口，没有开发板的参数原文；DXVA 结构的
 *    "未定/未指定"取值按 SDK 头文件逐值输入。
 *
 *    构建：src/rockchip/vcore/meson.build 的 d3d10umd_video_legacy_state（只
 *    x64 host，同 d3d10umd_video_vp9_state）。块大小调 vcodec_vdpu121_layout、
 *    VP8 帧头解析调 vcodec_vp8_hdr_parse，故链 idep_rkvcodec；-I 指向主仓库
 *    driver/（契约头）。
 * 文档：VID-D11V-LEGCY
 */
#include <windows.h>

#include "VideoLegacyState.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

using namespace d3d10umd_vidlegacy;

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

/* SDK 头文件的结构大小（dxva.h 的 #pragma pack(1) 区）；打包一变，位域字段与
 * 表面号的偏移都会错位。 */
static_assert(sizeof(DXVA_PictureParameters) == 44, "DXVA_PictureParameters 的大小变了");
static_assert(sizeof(DXVA_QmatrixData) == 516, "DXVA_QmatrixData 的大小变了");
static_assert(sizeof(DXVA_SliceInfo) == 22, "DXVA_SliceInfo 的大小变了");
static_assert(sizeof(DXVA_PicParams_MPEG4_PART2) == 62, "DXVA_PicParams_MPEG4_PART2 的大小变了");
static_assert(sizeof(DXVA_PicParams_VP8) == 1168, "DXVA_PicParams_VP8 的大小变了");
static_assert(sizeof(DXVA_Slice_VPx_Short) == 10, "DXVA_Slice_VPx_Short 的大小变了");

/* ------------------------------------------------------------------ */
/* 真实输入 */
/* ------------------------------------------------------------------ */

/* tcela-6.bits 第一个序列头的两张矩阵（码流次序 = Z 字形次序），与寄存器库单测
 * vcodec_mpeg2_test.c 同一份，脚本生成，不手改。 */
static const uint16_t tcela6_intra_zz[64] = { 8, 16, 16, 19, 16, 19, 22, 22, 22, 22, 22, 22, 26, 24, 26, 27, 27, 27, 26, 26, 26, 26, 27, 27, 27, 29, 29, 29, 34, 34, 34, 29, 29, 29, 27, 27, 29, 29, 32, 32, 34, 34, 37, 38, 37, 35, 35, 34, 35, 38, 38, 40, 40, 40, 48, 48, 46, 46, 56, 56, 58, 69, 69, 83 };
static const uint16_t tcela6_inter_zz[64] = { 16, 17, 17, 19, 18, 19, 20, 20, 20, 20, 22, 21, 22, 21, 22, 23, 23, 24, 23, 24, 23, 25, 25, 26, 25, 26, 24, 25, 26, 26, 27, 27, 28, 27, 27, 26, 28, 29, 29, 30, 29, 29, 28, 31, 31, 32, 31, 32, 30, 33, 34, 33, 34, 33, 36, 35, 36, 35, 38, 39, 38, 41, 40, 43 };

/* tcela-6 的量化矩阵缓冲：亮度两张交真实矩阵（bNewQmatrix = {1,1,0,0}），色度
 * 两张随亮度（寄存器库单测 Q1 用例的同一口径）。 */
static DXVA_QmatrixData
MakeQmTcela6(void)
{
   DXVA_QmatrixData qm;
   memset(&qm, 0, sizeof(qm));
   qm.bNewQmatrix[0] = 1u;
   qm.bNewQmatrix[1] = 1u;
   memcpy(qm.Qmatrix[0], tcela6_intra_zz, sizeof(tcela6_intra_zz));
   memcpy(qm.Qmatrix[1], tcela6_inter_zz, sizeof(tcela6_inter_zz));
   return qm;
}

/* tcela-6 的图像参数（寄存器库映像用例 A 的输入）：720×480 的 P 图，当前号 2、
 * 前向 1、后向无（0xFFFF），PCE 与 Fcodes 取寄存器库单测的原值。 */
static DXVA_PictureParameters
MakeMpegPp(void)
{
   DXVA_PictureParameters pp;
   memset(&pp, 0, sizeof(pp));
   pp.wDecodedPictureIndex = 2;
   pp.wForwardRefPictureIndex = 1;
   pp.wBackwardRefPictureIndex = 0xFFFF;
   pp.wPicWidthInMBminus1 = 44;   /* (44 + 1) × 16 = 720 */
   pp.wPicHeightInMBminus1 = 29;  /* (29 + 1) × 16 = 480 */
   pp.bPicStructure = 3;
   pp.bChromaFormat = 1;
   pp.wBitstreamFcodes = 0x22FF;
   pp.wBitstreamPCEelements = 0x7D90;
   return pp;
}

/* 寄存器库映像用例 M1 的图像参数：I-VOP 320×240，前向与后向号 0xFFFF，与
 * vcodec_mpeg4_test.c 同一份。vop_coded 置 1：映像用例不读这一位，宿主交
 * coded VOP 时是 1（0 是 N-VOP，走结束帧的拷贝分支，在 N-VOP 用例里输）。 */
static DXVA_PicParams_MPEG4_PART2
MakeMpeg4I(void)
{
   DXVA_PicParams_MPEG4_PART2 pp;
   memset(&pp, 0, sizeof(pp));
   pp.vop_coding_type = 0u;
   pp.vop_coded = 1u;
   pp.vop_width = 320u;
   pp.vop_height = 240u;
   pp.vop_quant = 4u;
   pp.vop_time_increment_resolution = 5u;
   pp.wDecodedPictureIndex = 0u;
   pp.wForwardRefPictureIndex = 0xFFFFu;
   pp.wBackwardRefPictureIndex = 0xFFFFu;
   pp.intra_dc_vlc_thr = 1u;
   return pp;
}

/* 寄存器库映像用例 M3 的图像参数：B-VOP 544×352，后向表面记的是 P，TRB 1
 * TRD 2，quant_type、四分之一样本与交替扫描置位，与 vcodec_mpeg4_test.c 同
 * 一份。vop_coded 置 1（同上）。 */
static DXVA_PicParams_MPEG4_PART2
MakeMpeg4B(void)
{
   DXVA_PicParams_MPEG4_PART2 pp;
   memset(&pp, 0, sizeof(pp));
   pp.vop_coding_type = 2u;
   pp.vop_coded = 1u;
   pp.vop_width = 544u;
   pp.vop_height = 352u;
   pp.vop_quant = 8u;
   pp.vop_time_increment_resolution = 30000u;
   pp.wDecodedPictureIndex = 2u;
   pp.wForwardRefPictureIndex = 0u;
   pp.wBackwardRefPictureIndex = 1u;
   pp.vop_rounding_type = 1u;
   pp.vop_fcode_forward = 1u;
   pp.vop_fcode_backward = 2u;
   pp.quant_type = 1u;
   pp.quarter_sample = 1u;
   pp.alternate_vertical_scan_flag = 1u;
   pp.TRB[0] = 1u;
   pp.TRD[0] = 2u;
   return pp;
}

/* vp80-00-comprehensive-001.ivf 第 0 帧（关键帧 664 字节）与第 1 帧（帧间帧
 * 554 字节），原样取自 IVF 帧载荷，与寄存器库单测 vcodec_vp8_test.c 的
 * vp8_001_f0/vp8_001_f1 同一份，脚本生成，不手改。 */
static const uint8_t vp8_001_f0[664] = {
   0x50, 0x1D, 0x00, 0x9D, 0x01, 0x2A, 0xB0, 0x00, 0x90, 0x00, 0x00, 0x07, 0x08, 0x85, 0x85, 0x88,
   0x85, 0x84, 0x88, 0x02, 0x02, 0x03, 0x55, 0xD2, 0x82, 0xF1, 0x8E, 0xD1, 0x00, 0x13, 0xEE, 0x83,
   0x17, 0x70, 0xD0, 0xF8, 0x34, 0xDC, 0x9E, 0x9A, 0x6F, 0x7A, 0x6B, 0xB0, 0x26, 0x33, 0xF7, 0xE1,
   0xBA, 0x59, 0xEF, 0x1E, 0x97, 0xE6, 0xC4, 0x4E, 0x49, 0x72, 0x22, 0x6D, 0x72, 0x1A, 0xEB, 0x53,
   0x48, 0x32, 0x3A, 0x22, 0x44, 0x5A, 0x61, 0xC5, 0x1F, 0xD8, 0xB2, 0xF3, 0x3C, 0xB6, 0x40, 0x7B,
   0x7B, 0x83, 0x74, 0xB8, 0x56, 0xFB, 0xDC, 0xAC, 0x00, 0x01, 0x55, 0xFC, 0x9D, 0xDA, 0x9C, 0x5F,
   0xF0, 0xFE, 0x7A, 0xF1, 0xC4, 0x9A, 0xA9, 0x04, 0x0A, 0xFD, 0x51, 0xE2, 0xCA, 0x64, 0x57, 0xDA,
   0x5C, 0x0C, 0x16, 0x95, 0x54, 0x79, 0x48, 0xDC, 0x2C, 0x26, 0xF9, 0x27, 0x52, 0x1F, 0xC2, 0xD6,
   0x6E, 0xDC, 0xA6, 0xAE, 0x95, 0x02, 0xFF, 0xAF, 0xA7, 0xDD, 0xA1, 0xB1, 0x7E, 0x03, 0x8D, 0x98,
   0x14, 0x6C, 0x80, 0x39, 0x86, 0x65, 0x13, 0x33, 0xAD, 0xDC, 0x2E, 0x84, 0xAA, 0xA8, 0xAA, 0xE4,
   0x93, 0x10, 0x18, 0xCA, 0x31, 0xE8, 0xA2, 0x1B, 0x49, 0x9E, 0xC0, 0xE2, 0x94, 0xC6, 0x80, 0x70,
   0xE0, 0xF8, 0x41, 0x91, 0x92, 0xC4, 0xAB, 0xF1, 0x46, 0xDE, 0x8B, 0xFE, 0x3C, 0x3E, 0x2D, 0xC0,
   0xB4, 0x90, 0xC3, 0x62, 0xEF, 0xC7, 0xFB, 0x8F, 0xE0, 0x13, 0x79, 0x0F, 0x52, 0x64, 0xFB, 0x2B,
   0x65, 0x17, 0x6F, 0x25, 0x2A, 0x9C, 0xFB, 0x98, 0x86, 0xB4, 0x09, 0x8B, 0x37, 0x67, 0x54, 0x32,
   0x7E, 0xCC, 0x07, 0xFF, 0xB4, 0x15, 0xD0, 0x11, 0x30, 0x2E, 0x0F, 0x12, 0xC9, 0xFF, 0xFD, 0x9B,
   0x69, 0x44, 0x65, 0x60, 0xFE, 0xFF, 0xAB, 0x52, 0x8A, 0x9A, 0x31, 0xBD, 0xCC, 0x8D, 0x1E, 0x31,
   0x35, 0x8A, 0x27, 0x32, 0x9D, 0xD2, 0xCA, 0xC8, 0x26, 0x0A, 0xE2, 0x4A, 0x12, 0xBA, 0x3B, 0x8B,
   0x89, 0xA1, 0x3B, 0x05, 0x54, 0x96, 0xCC, 0xE6, 0x6A, 0x56, 0x3E, 0xCD, 0xD6, 0x13, 0x46, 0x40,
   0x21, 0x64, 0x0B, 0xA3, 0xF9, 0x0A, 0x9A, 0xB4, 0x66, 0xE3, 0x5B, 0x36, 0xEA, 0x0A, 0x56, 0xBF,
   0xF3, 0xAC, 0x42, 0xCD, 0x7A, 0x36, 0xCE, 0xC3, 0x4B, 0x15, 0x6B, 0xDB, 0x6E, 0x23, 0x94, 0x69,
   0x44, 0xD4, 0x42, 0x51, 0x8F, 0x21, 0x41, 0x4A, 0x24, 0x15, 0x0D, 0xEA, 0x3B, 0x5F, 0xDD, 0xC2,
   0xF1, 0x0F, 0x9B, 0x73, 0x49, 0x3E, 0x82, 0x16, 0x44, 0x77, 0x0F, 0x80, 0x35, 0x04, 0x1A, 0x7F,
   0xB3, 0x17, 0xAC, 0xF9, 0x38, 0xC9, 0x57, 0x74, 0xCD, 0x03, 0x95, 0xBB, 0xEC, 0xE4, 0x53, 0x2A,
   0x6F, 0xF1, 0x51, 0x12, 0xD7, 0x78, 0xAF, 0x3A, 0x77, 0x86, 0x21, 0xFA, 0xA8, 0x05, 0x99, 0x9A,
   0xC8, 0x9B, 0x4E, 0x72, 0xC9, 0xD5, 0x75, 0x7E, 0x7F, 0x09, 0xDF, 0x02, 0x70, 0x59, 0xC4, 0x28,
   0x04, 0x88, 0x4F, 0x59, 0xE8, 0x30, 0xC9, 0x66, 0xA2, 0x51, 0xEF, 0x40, 0xC5, 0xBC, 0xAC, 0x74,
   0x03, 0xFF, 0x6A, 0xB2, 0xD4, 0x1A, 0x3B, 0x2C, 0x4A, 0x66, 0xA8, 0xED, 0x18, 0x62, 0x93, 0x4A,
   0xCB, 0x07, 0x86, 0x7B, 0x70, 0x0F, 0xB0, 0x5E, 0xA6, 0xDD, 0xE1, 0x1A, 0x99, 0xD3, 0x2A, 0xF7,
   0x98, 0x06, 0x93, 0xBF, 0xA7, 0x8E, 0x13, 0x50, 0x44, 0xBC, 0xCE, 0x36, 0x17, 0x1B, 0x1F, 0x15,
   0xB3, 0x22, 0x3E, 0xD9, 0x88, 0xE3, 0xA4, 0xA1, 0x60, 0xDE, 0x37, 0x53, 0x0B, 0xBE, 0x0C, 0xE8,
   0xD0, 0xFA, 0xDD, 0x1F, 0xA6, 0xDA, 0xF7, 0xB3, 0x97, 0x44, 0xF1, 0x23, 0x29, 0xEE, 0xBF, 0xF6,
   0xF2, 0x1D, 0xD8, 0x58, 0x20, 0xD7, 0x77, 0xA6, 0xF9, 0xB0, 0x6B, 0xCD, 0xDA, 0x06, 0xC0, 0x2F,
   0x50, 0x95, 0xC6, 0x07, 0x2A, 0xBF, 0x46, 0x27, 0x59, 0x52, 0xC3, 0xC7, 0xE6, 0xD7, 0xCB, 0x00,
   0x53, 0x76, 0x3E, 0x44, 0x4F, 0xAB, 0x4D, 0xBD, 0xFF, 0x5D, 0xEA, 0xF3, 0xA9, 0x14, 0x0E, 0x4D,
   0xB9, 0xE4, 0xDE, 0x9E, 0xB0, 0xA7, 0xF1, 0x41, 0x79, 0x30, 0xA4, 0xA8, 0x2E, 0xB5, 0x42, 0x40,
   0x08, 0xF8, 0x00, 0xBF, 0xDC, 0xE4, 0xE0, 0xFF, 0x54, 0x1B, 0x34, 0xE2, 0xED, 0x2C, 0x03, 0x96,
   0x9E, 0xB9, 0xEA, 0x6D, 0x46, 0xA9, 0x51, 0x6C, 0xFF, 0xA2, 0xD1, 0x84, 0x0B, 0xA9, 0xD5, 0xD2,
   0xB5, 0x08, 0x62, 0x17, 0x7F, 0x5C, 0xCC, 0xDB, 0x5C, 0x2B, 0xE1, 0x2A, 0x6D, 0x45, 0xF8, 0xF0,
   0x32, 0x58, 0xB4, 0xC8, 0x36, 0x2C, 0xA6, 0x1B, 0xC4, 0x87, 0x4D, 0x29, 0xE6, 0x2F, 0x3B, 0x2E,
   0xD2, 0x80, 0x75, 0xF9, 0x81, 0x22, 0x2E, 0x5E, 0x61, 0xF7, 0xAC, 0xB0, 0xB6, 0x35, 0xD8, 0x38,
   0xA8, 0xF4, 0xEF, 0xAC, 0xE7, 0x3A, 0x87, 0xFF, 0x0D, 0x84, 0x94, 0x4C, 0x6D, 0x81, 0x01, 0xD0,
   0x83, 0x65, 0x16, 0x57, 0xB4, 0x6C, 0x8E, 0x00,
};
static const uint8_t vp8_001_f1[554] = {
   0x51, 0x0C, 0x00, 0x00, 0x10, 0x10, 0x00, 0x1E, 0xCB, 0x03, 0xDC, 0xC3, 0xED, 0xEF, 0x1D, 0x30,
   0xE3, 0x45, 0xC8, 0x86, 0xA6, 0xA4, 0x9C, 0x8E, 0x72, 0xEE, 0xAE, 0x46, 0x79, 0x53, 0x58, 0x0B,
   0x01, 0xB1, 0xF4, 0x06, 0x5C, 0xC0, 0x18, 0xB8, 0x2B, 0xA0, 0x00, 0x3F, 0x06, 0x9A, 0x28, 0x55,
   0x3B, 0x5F, 0x2B, 0x02, 0x14, 0x03, 0x93, 0xDF, 0x09, 0xE3, 0x22, 0x23, 0x53, 0xD3, 0xA8, 0x84,
   0x34, 0x05, 0x0D, 0xEC, 0xA9, 0x49, 0x72, 0xEE, 0x9F, 0x4A, 0x0E, 0xBE, 0x98, 0xBC, 0x01, 0x08,
   0x9E, 0xD5, 0x6A, 0xB2, 0x47, 0x0C, 0x19, 0xE0, 0x60, 0x3E, 0x3C, 0x75, 0xEF, 0x65, 0xC6, 0x6C,
   0x4F, 0xDB, 0x05, 0x38, 0x40, 0xFD, 0xE0, 0x05, 0x6B, 0xB5, 0x02, 0xC3, 0xEB, 0x8E, 0x18, 0x64,
   0xF9, 0xE7, 0x7C, 0x98, 0x43, 0x2A, 0x5A, 0x80, 0xFB, 0xEA, 0x20, 0x08, 0x98, 0x56, 0x73, 0x16,
   0x26, 0x38, 0x5F, 0x3A, 0x7B, 0x7E, 0xF3, 0x0F, 0xE3, 0xBB, 0xA8, 0x76, 0x58, 0xBC, 0xB6, 0xFD,
   0xA2, 0x66, 0xDB, 0xFF, 0x84, 0x61, 0x29, 0xF4, 0x93, 0x23, 0x7E, 0x78, 0x4C, 0x1C, 0x31, 0x45,
   0xB4, 0x1A, 0xA7, 0x0E, 0x1C, 0xAA, 0x7A, 0xDD, 0x85, 0xDA, 0xE5, 0xA8, 0x92, 0xCA, 0x81, 0xAC,
   0x72, 0x5D, 0xA1, 0x12, 0x18, 0xF9, 0xEE, 0xFD, 0x31, 0xF3, 0xDF, 0x4B, 0x87, 0x75, 0x80, 0x2C,
   0x12, 0x03, 0xB6, 0x1F, 0x08, 0x3C, 0x7B, 0x32, 0x89, 0xE1, 0xAE, 0xA6, 0x41, 0x43, 0x4D, 0xD6,
   0xBB, 0x0D, 0x9C, 0x9D, 0x36, 0x35, 0xC5, 0xA7, 0xF8, 0xEC, 0x18, 0xD2, 0x12, 0x9B, 0x90, 0x84,
   0x9C, 0xD8, 0x92, 0x7E, 0xE9, 0xBA, 0x97, 0x53, 0x53, 0xCB, 0x07, 0xDA, 0x81, 0xD0, 0x5F, 0xD6,
   0x87, 0x94, 0x64, 0xB9, 0xCA, 0x33, 0x2C, 0xB8, 0x14, 0x04, 0x13, 0xE4, 0x1B, 0xE3, 0xB5, 0x1F,
   0xCB, 0xFC, 0xF1, 0x79, 0xC6, 0xC6, 0x32, 0xCF, 0x28, 0x2E, 0x05, 0x8A, 0xE4, 0x57, 0x08, 0x23,
   0xD7, 0x31, 0xEF, 0x81, 0x8A, 0x0A, 0xAB, 0x2E, 0x80, 0x1E, 0x4A, 0x95, 0x78, 0x69, 0xED, 0xF6,
   0x00, 0x55, 0x5C, 0x38, 0x1F, 0x8C, 0xD9, 0x6E, 0x6C, 0x1E, 0xCE, 0x1C, 0xA4, 0xF9, 0x1D, 0xFF,
   0xE6, 0xCD, 0x66, 0xC3, 0x35, 0xE8, 0x84, 0xD7, 0xE4, 0xAC, 0xBF, 0x5B, 0x6F, 0x32, 0x7E, 0x55,
   0x66, 0xB2, 0xA8, 0x1E, 0x8B, 0xCB, 0x70, 0xCF, 0xA1, 0x63, 0xD4, 0xA8, 0xB1, 0xC0, 0x1F, 0xA6,
   0xBF, 0xCF, 0x6B, 0xAF, 0xB4, 0xBC, 0x38, 0x12, 0xBC, 0x1E, 0x72, 0x48, 0x7D, 0xC9, 0xC9, 0xE9,
   0x28, 0xD0, 0xCD, 0xE3, 0xF5, 0x45, 0x91, 0xAD, 0x7B, 0xBA, 0x5B, 0x10, 0xD3, 0x85, 0xAD, 0x49,
   0x15, 0xF6, 0x89, 0x3E, 0x50, 0x21, 0x18, 0xDC, 0x4E, 0xCE, 0xBD, 0x6C, 0xE9, 0xA9, 0x40, 0xF3,
   0x78, 0x97, 0xF9, 0x71, 0xE0, 0x18, 0x32, 0xAD, 0xAC, 0xF8, 0x3F, 0x42, 0xA7, 0x43, 0x2B, 0x32,
   0xBD, 0xAD, 0x77, 0xB5, 0x87, 0xF8, 0xE0, 0xFE, 0x7E, 0x93, 0xB7, 0xFE, 0x40, 0x19, 0x29, 0x4E,
   0x4B, 0x80, 0x77, 0x0F, 0xA8, 0xC0, 0x17, 0xA1, 0xF1, 0xB8, 0x4F, 0x6C, 0xEE, 0x08, 0xE6, 0x78,
   0x98, 0x45, 0x71, 0xBF, 0xEA, 0xE9, 0x34, 0x3A, 0x49, 0x44, 0xC8, 0xB1, 0x79, 0x5C, 0x14, 0x37,
   0xF4, 0x77, 0xF8, 0x8F, 0xDA, 0xE6, 0x8E, 0x6C, 0x20, 0xF7, 0x75, 0x35, 0x8C, 0x43, 0x49, 0x21,
   0x34, 0xB0, 0x19, 0x16, 0x2F, 0x2B, 0x9A, 0x64, 0x8F, 0x39, 0x45, 0x9B, 0x7A, 0x27, 0x96, 0xC6,
   0x4D, 0x95, 0xDC, 0x03, 0x6C, 0xEA, 0xEA, 0x60, 0xA8, 0x16, 0xB4, 0x24, 0xA6, 0x9A, 0x68, 0x49,
   0xCB, 0xF2, 0x22, 0xB5, 0xDA, 0x2D, 0xD2, 0x0C, 0xAD, 0x57, 0xBA, 0x5A, 0x8D, 0xA0, 0x0A, 0x98,
   0x31, 0x64, 0xAD, 0x9A, 0xA0, 0x6B, 0x40, 0xCD, 0x90, 0xBA, 0x16, 0xC5, 0x22, 0x92, 0x70, 0x00,
   0x0E, 0xFD, 0x70, 0x4A, 0x48, 0x58, 0xA7, 0xE6, 0x1C, 0x4A, 0xC3, 0x07, 0xE9, 0xE0, 0x39, 0x1E,
   0x96, 0x38, 0x8C, 0x5E, 0xC1, 0x5B, 0x26, 0x43, 0xD9, 0xC0,
};

/* VP8 一帧的 DXVA 图像参数：帧头由 vcodec_vp8_hdr_parse 从真实码流解出，按宿主
 * 口径填 DXVA（与寄存器库单测 vcodec_vp8_test.c 的 fill_build_in 同一份填法）：
 * 尺寸只有关键帧有（帧间帧沿用关键帧的 176×144），gld_fb_idx 给无效号 0x7F。 */
static DXVA_PicParams_VP8
MakeVp8Pp(const uint8_t *frame, uint32_t len)
{
   VCODEC_VP8_HDR hdr;
   memset(&hdr, 0, sizeof(hdr));
   CHECK(vcodec_vp8_hdr_parse(frame, len, &hdr, NULL) == VCODEC_VP8_OK);

   DXVA_PicParams_VP8 pp;
   memset(&pp, 0, sizeof(pp));
   pp.frame_type = (hdr.KeyFrame != 0u) ? 0u : 1u;
   pp.version = (UCHAR)hdr.Version;
   pp.show_frame = (UCHAR)hdr.ShowFrame;
   pp.first_part_size = hdr.FirstPartSize;
   pp.width = (hdr.KeyFrame != 0u) ? hdr.Width : 176u;
   pp.height = (hdr.KeyFrame != 0u) ? hdr.Height : 144u;
   pp.log2_nbr_of_dct_partitions = (UCHAR)hdr.Log2Parts;
   pp.filter_type = (UCHAR)hdr.FilterType;
   pp.filter_level = (UCHAR)hdr.FilterLevel;
   pp.sharpness_level = (UCHAR)hdr.Sharpness;
   pp.mb_no_coeff_skip = (UCHAR)hdr.MbNoCoeffSkip;
   pp.base_qindex = (UCHAR)hdr.YAcQi;
   pp.CurrPic.Index7Bits = 1u;
   pp.lst_fb_idx.Index7Bits = 0u;
   pp.gld_fb_idx.Index7Bits = 0x7Fu;
   pp.alt_fb_idx.Index7Bits = 2u;
   return pp;
}

/* ------------------------------------------------------------------ */
/* 2. 缓冲规则 */
/* ------------------------------------------------------------------ */

static void
test_buffer_rules(void)
{
   /* 六种格式各一份规则：图像参数、量化矩阵、片单元、片数上限。 */
   struct {
      d3d10umd_vidcaps::Codec codec;
      uint32_t                pic;
      uint32_t                qm;
      uint32_t                unit;
      uint32_t                max;
      bool                    many;
   } rows[] = {
      { d3d10umd_vidcaps::CODEC_MPEG2,     44,   516, 22, 544, false },
      { d3d10umd_vidcaps::CODEC_MPEG1,     44,   516, 22, 544, false },
      { d3d10umd_vidcaps::CODEC_MPEG2AND1, 44,   516, 22, 544, false },
      { d3d10umd_vidcaps::CODEC_MPEG4_SP,  62,   516, 22, 544, false },
      { d3d10umd_vidcaps::CODEC_MPEG4_ASP, 62,   516, 22, 544, false },
      { d3d10umd_vidcaps::CODEC_VP8,       1168, 0,   10, 1,   true  },
   };
   for (uint32_t i = 0; i < sizeof(rows) / sizeof(rows[0]); ++i) {
      const d3d10umd_viddec::BufferSetRule r = LegacyBufferSetRule(rows[i].codec);
      CHECK(r.picSize == rows[i].pic && r.qmSize == rows[i].qm &&
            r.sliceUnit == rows[i].unit && r.sliceMax == rows[i].max &&
            r.sliceManyIsCount == rows[i].many);
   }
   /* 非 VDPU121 的格式回全 0 的规则：任何图像参数都过不了大小核对。 */
   const d3d10umd_viddec::BufferSetRule rh = LegacyBufferSetRule(d3d10umd_vidcaps::CODEC_H264);
   CHECK(rh.picSize == 0u && rh.qmSize == 0u && rh.sliceUnit == 0u && rh.sliceMax == 0u);

   /* MPEG-2 的合法组：图像参数、量化矩阵、3 项片控制、码流。 */
   d3d10umd_viddec::BufferItem items[5];
   items[0] = { d3d10umd_viddec::BUFFER_PICTURE_PARAMETERS, 44u };
   items[1] = { d3d10umd_viddec::BUFFER_INVERSE_QUANTIZATION_MATRIX, 516u };
   items[2] = { d3d10umd_viddec::BUFFER_SLICE_CONTROL, 22u * 3u };
   items[3] = { d3d10umd_viddec::BUFFER_BITSTREAM, 4096u };
   d3d10umd_viddec::BufferSetCheck c =
      CheckLegacyBufferSet(items, 4u, d3d10umd_vidcaps::CODEC_MPEG2);
   CHECK(c.status == d3d10umd_viddec::BUFFERSET_OK && c.sliceCount == 3u);

   /* 多一份量化矩阵：按 QUANT_MATRIX_MANY 报。 */
   items[4] = { d3d10umd_viddec::BUFFER_INVERSE_QUANTIZATION_MATRIX, 516u };
   c = CheckLegacyBufferSet(items, 5u, d3d10umd_vidcaps::CODEC_MPEG2);
   CHECK(c.status == d3d10umd_viddec::BUFFERSET_QUANT_MATRIX_MANY);
   /* 量化矩阵大小不符（恰一份、224 字节）：按 QUANT_MATRIX_SIZE 报。两份以上
    * 先按 QUANT_MATRIX_MANY 报（核对顺序在前），所以这里单独一组。 */
   d3d10umd_viddec::BufferItem qsz[4] = {
      { d3d10umd_viddec::BUFFER_PICTURE_PARAMETERS, 44u },
      { d3d10umd_viddec::BUFFER_INVERSE_QUANTIZATION_MATRIX, 224u },
      { d3d10umd_viddec::BUFFER_SLICE_CONTROL, 22u },
      { d3d10umd_viddec::BUFFER_BITSTREAM, 4096u },
   };
   c = CheckLegacyBufferSet(qsz, 4u, d3d10umd_vidcaps::CODEC_MPEG2);
   CHECK(c.status == d3d10umd_viddec::BUFFERSET_QUANT_MATRIX_SIZE && c.offendingSize == 224u);

   /* 片多一片（545 × 22）：按 SLICE_CONTROL_COUNT 报。 */
   d3d10umd_viddec::BufferItem more[4] = {
      { d3d10umd_viddec::BUFFER_PICTURE_PARAMETERS, 44u },
      { d3d10umd_viddec::BUFFER_INVERSE_QUANTIZATION_MATRIX, 516u },
      { d3d10umd_viddec::BUFFER_SLICE_CONTROL, 22u * 545u },
      { d3d10umd_viddec::BUFFER_BITSTREAM, 4096u },
   };
   c = CheckLegacyBufferSet(more, 4u, d3d10umd_vidcaps::CODEC_MPEG2);
   CHECK(c.status == d3d10umd_viddec::BUFFERSET_SLICE_CONTROL_COUNT);

   /* 少码流：按 BITSTREAM_MISSING 报。 */
   c = CheckLegacyBufferSet(items, 3u, d3d10umd_vidcaps::CODEC_MPEG2);
   CHECK(c.status == d3d10umd_viddec::BUFFERSET_BITSTREAM_MISSING);

   /* 两份片控制（MPEG 系按 MISSING 报，照 H.264 的口径）。 */
   d3d10umd_viddec::BufferItem two[5] = {
      { d3d10umd_viddec::BUFFER_PICTURE_PARAMETERS, 44u },
      { d3d10umd_viddec::BUFFER_INVERSE_QUANTIZATION_MATRIX, 516u },
      { d3d10umd_viddec::BUFFER_SLICE_CONTROL, 22u },
      { d3d10umd_viddec::BUFFER_SLICE_CONTROL, 22u },
      { d3d10umd_viddec::BUFFER_BITSTREAM, 4096u },
   };
   c = CheckLegacyBufferSet(two, 5u, d3d10umd_vidcaps::CODEC_MPEG2);
   CHECK(c.status == d3d10umd_viddec::BUFFERSET_SLICE_CONTROL_MISSING);

   /* MPEG-4 的合法组：图像参数 62 字节，其余同 MPEG 系。 */
   d3d10umd_viddec::BufferItem m4[4] = {
      { d3d10umd_viddec::BUFFER_PICTURE_PARAMETERS, 62u },
      { d3d10umd_viddec::BUFFER_INVERSE_QUANTIZATION_MATRIX, 516u },
      { d3d10umd_viddec::BUFFER_SLICE_CONTROL, 22u },
      { d3d10umd_viddec::BUFFER_BITSTREAM, 2048u },
   };
   c = CheckLegacyBufferSet(m4, 4u, d3d10umd_vidcaps::CODEC_MPEG4_ASP);
   CHECK(c.status == d3d10umd_viddec::BUFFERSET_OK && c.sliceCount == 1u);
   /* MPEG-4 的图像参数按 MPEG-2 的 44 字节交：大小不符。 */
   m4[0].size = 44u;
   c = CheckLegacyBufferSet(m4, 4u, d3d10umd_vidcaps::CODEC_MPEG4_SP);
   CHECK(c.status == d3d10umd_viddec::BUFFERSET_PIC_PARAMS_SIZE && c.offendingSize == 44u);

   /* VP8 的合法组：图像参数、1 项片控制、码流；交了量化矩阵按 QUANT_MATRIX 拒。 */
   d3d10umd_viddec::BufferItem v8[3] = {
      { d3d10umd_viddec::BUFFER_PICTURE_PARAMETERS, 1168u },
      { d3d10umd_viddec::BUFFER_SLICE_CONTROL, 10u },
      { d3d10umd_viddec::BUFFER_BITSTREAM, 664u },
   };
   c = CheckLegacyBufferSet(v8, 3u, d3d10umd_vidcaps::CODEC_VP8);
   CHECK(c.status == d3d10umd_viddec::BUFFERSET_OK && c.sliceCount == 1u);
   d3d10umd_viddec::BufferItem v8q[4] = {
      { d3d10umd_viddec::BUFFER_PICTURE_PARAMETERS, 1168u },
      { d3d10umd_viddec::BUFFER_INVERSE_QUANTIZATION_MATRIX, 516u },
      { d3d10umd_viddec::BUFFER_SLICE_CONTROL, 10u },
      { d3d10umd_viddec::BUFFER_BITSTREAM, 664u },
   };
   c = CheckLegacyBufferSet(v8q, 4u, d3d10umd_vidcaps::CODEC_VP8);
   CHECK(c.status == d3d10umd_viddec::BUFFERSET_QUANT_MATRIX &&
         c.offendingType == d3d10umd_viddec::BUFFER_INVERSE_QUANTIZATION_MATRIX);
   /* 两份片控制（VP8 按项数报，照 VP9 的口径）。 */
   d3d10umd_viddec::BufferItem v8two[4] = {
      { d3d10umd_viddec::BUFFER_PICTURE_PARAMETERS, 1168u },
      { d3d10umd_viddec::BUFFER_SLICE_CONTROL, 10u },
      { d3d10umd_viddec::BUFFER_SLICE_CONTROL, 10u },
      { d3d10umd_viddec::BUFFER_BITSTREAM, 664u },
   };
   c = CheckLegacyBufferSet(v8two, 4u, d3d10umd_vidcaps::CODEC_VP8);
   CHECK(c.status == d3d10umd_viddec::BUFFERSET_SLICE_CONTROL_COUNT);
}

/* ------------------------------------------------------------------ */
/* 3. 块大小（期望取自参考实现第 1 节的布局算式）                        */
/* ------------------------------------------------------------------ */

static void
test_block_sizes(void)
{
   struct {
      uint32_t w, h;
      uint32_t frame;
      uint32_t segmap;
      uint32_t direct;
   } rows[] = {
      { 48,   48,   4096,    64,   192    },
      { 176,  144,  40960,   64,   1600   },
      { 720,  576,  622592,  448,  25920  },
      { 1920, 1080, 3133440, 2048, 130560 },
      { 1920, 1088, 3133440, 2048, 130560 },
      { 1432, 888,  1937408, 1280, 80640  },
   };
   for (uint32_t i = 0; i < sizeof(rows) / sizeof(rows[0]); ++i) {
      /* VP8：分段图取布局值，直接模式缓冲为 0。 */
      LegacyBlocksResult r = LegacyBlockSizes(d3d10umd_vidcaps::CODEC_VP8, rows[i].w, rows[i].h);
      CHECK(r.status == LEGACY_BLOCKS_OK);
      CHECK(r.sizes.frameSize == rows[i].frame);
      CHECK(r.sizes.segmapSize == rows[i].segmap);
      CHECK(r.sizes.directMvSize == 0u);
      CHECK(r.sizes.auxSize == LEGACY_AUX_SIZE);
      CHECK(r.code == VCODEC_VDPU121_OK);
      /* MPEG-4：直接模式缓冲取布局值，分段图为 0。 */
      r = LegacyBlockSizes(d3d10umd_vidcaps::CODEC_MPEG4_ASP, rows[i].w, rows[i].h);
      CHECK(r.status == LEGACY_BLOCKS_OK);
      CHECK(r.sizes.frameSize == rows[i].frame);
      CHECK(r.sizes.segmapSize == 0u);
      CHECK(r.sizes.directMvSize == rows[i].direct);
      /* MPEG-2：两块解码器级缓冲都不用。 */
      r = LegacyBlockSizes(d3d10umd_vidcaps::CODEC_MPEG2, rows[i].w, rows[i].h);
      CHECK(r.status == LEGACY_BLOCKS_OK);
      CHECK(r.sizes.frameSize == rows[i].frame);
      CHECK(r.sizes.segmapSize == 0u && r.sizes.directMvSize == 0u);
   }

   /* 越界（宽小于 48、宽大于 1920、高大于 1088）：布局层拒 REJ_SIZE。 */
   static const uint32_t bad[][2] = {
      { 47,   48    },
      { 1936, 1088  },
      { 1920, 1104  },
   };
   for (uint32_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
      const LegacyBlocksResult r =
         LegacyBlockSizes(d3d10umd_vidcaps::CODEC_VP8, bad[i][0], bad[i][1]);
      CHECK(r.status == LEGACY_BLOCKS_REJECTED && r.code == VCODEC_VDPU121_REJ_SIZE);
      CHECK(r.sizes.frameSize == 0u && r.sizes.auxSize == 0u);
   }
}

/* ------------------------------------------------------------------ */
/* 4. MPEG-1/2 组输入（真实输入）                                       */
/* ------------------------------------------------------------------ */

static void
test_mpeg2_prepare(void)
{
   DXVA_PictureParameters pp = MakeMpegPp();
   DXVA_QmatrixData qm = MakeQmTcela6();
   DXVA_SliceInfo si[3];
   memset(si, 0, sizeof(si));
   si[0].dwSliceDataLocation = 13;
   si[0].dwSliceBitsInBuffer = 8000;
   si[1].dwSliceDataLocation = 1013;
   si[1].dwSliceBitsInBuffer = 7200;
   si[2].dwSliceDataLocation = 1913;
   si[2].dwSliceBitsInBuffer = 9600;
   LegacySurfaces surfaces;
   memset(&surfaces, 0, sizeof(surfaces));
   surfaces[0].Luma = 0x25000000u;
   surfaces[1].Luma = 0x21000000u;
   surfaces[2].Luma = 0x20000000u;
   uint8_t qtable[VCODEC_MPEG2_QTABLE_SIZE];
   memset(qtable, 0xAA, sizeof(qtable));

   /* 三种 CODEC_MPEG* 各一次，Mode 依次为 MPEG2、MPEG1、BOTH。 */
   const d3d10umd_vidcaps::Codec modes[3] = {
      d3d10umd_vidcaps::CODEC_MPEG2, d3d10umd_vidcaps::CODEC_MPEG1,
      d3d10umd_vidcaps::CODEC_MPEG2AND1,
   };
   const uint32_t wantMode[3] = {
      VCODEC_MPEG2_MODE_MPEG2, VCODEC_MPEG2_MODE_MPEG1, VCODEC_MPEG2_MODE_BOTH,
   };
   for (uint32_t i = 0; i < 3; ++i) {
      const VCODEC_MPEG2_BUILD_IN in =
         PrepareMpeg2Build(modes[i], pp, &qm, si, 3u, 0x10000000u, 4096u,
                           surfaces, 0x30000040u, qtable);
      CHECK(in.Mode == wantMode[i]);
      CHECK(in.Pp == &pp && in.Qm == &qm && in.Slices == si && in.SliceCount == 3u);
      CHECK(in.StreamGpu == 0x10000000u && in.StreamLength == 4096u);
      CHECK(in.Surfaces == surfaces);
      CHECK(in.QtableGpu == 0x30000040u && in.QtableCpu == qtable);
      CHECK(in.ResvStart == 0u && in.ResvSize == 0u);
   }
   /* 本帧没交量化矩阵：Qm 为 NULL（矩阵跨帧持久，不交就沿用）。 */
   const VCODEC_MPEG2_BUILD_IN in0 =
      PrepareMpeg2Build(d3d10umd_vidcaps::CODEC_MPEG2, pp, NULL, si, 1u,
                        0x10000000u, 4096u, surfaces, 0x30000040u, qtable);
   CHECK(in0.Qm == NULL && in0.SliceCount == 1u && in0.Mode == VCODEC_MPEG2_MODE_MPEG2);

   /* 图像参数的归一读取：720×480、关键帧按 bPicIntra。 */
   const LegacyPicInfo pi = MpegPicInfo(pp);
   CHECK(pi.curr == 2u && pi.currValid);
   CHECK(pi.refs[0] == 1u && pi.refValid[0]);
   CHECK(pi.refs[1] == 0xFFFFu && !pi.refValid[1]);
   CHECK(!pi.keyframe && pi.keyValue == 0u);
   CHECK(pi.width == 720u && pi.height == 480u);
}

/* ------------------------------------------------------------------ */
/* 5. MPEG-4 组输入（真实输入）                                         */
/* ------------------------------------------------------------------ */

static void
test_mpeg4_prepare(void)
{
   DXVA_PicParams_MPEG4_PART2 i1 = MakeMpeg4I();
   DXVA_PicParams_MPEG4_PART2 b3 = MakeMpeg4B();
   DXVA_QmatrixData qm = MakeQmTcela6();
   DXVA_SliceInfo si;
   memset(&si, 0, sizeof(si));
   si.dwSliceDataLocation = 3u;
   si.wMBbitOffset = 45;
   LegacySurfaces surfaces;
   memset(&surfaces, 0, sizeof(surfaces));
   surfaces[0].Luma = 0x20000000u;
   surfaces[0].VopType = 0u;
   surfaces[1].Luma = 0x21000000u;
   surfaces[1].VopType = 1u;
   uint8_t qtable[VCODEC_MPEG4_QTABLE_SIZE];
   memset(qtable, 0xA5, sizeof(qtable));

   /* B-VOP（M3）：字段透传，直接模式缓冲取解码器级块的地址。 */
   const VCODEC_MPEG4_BUILD_IN inb =
      PrepareMpeg4Build(b3, &qm, &si, 1u, 0x10000000u, 9000u, surfaces,
                        0x30000040u, qtable, 0x31000000u);
   CHECK(inb.Pp == &b3 && inb.Qm == &qm && inb.Slices == &si && inb.SliceCount == 1u);
   CHECK(inb.StreamGpu == 0x10000000u && inb.StreamLength == 9000u);
   CHECK(inb.Surfaces == surfaces);
   CHECK(inb.QtableGpu == 0x30000040u && inb.QtableCpu == qtable);
   CHECK(inb.DirectMvGpu == 0x31000000u);
   CHECK(inb.ResvStart == 0u && inb.ResvSize == 0u);

   /* I-VOP（M1）：量化矩阵与直接模式缓冲都按"本帧没交 / 不用"传。 */
   const VCODEC_MPEG4_BUILD_IN ini =
      PrepareMpeg4Build(i1, NULL, &si, 1u, 0x10000000u, 4096u, surfaces,
                        0x30000040u, qtable, 0x31000000u);
   CHECK(ini.Qm == NULL && ini.DirectMvGpu == 0x31000000u && ini.Pp == &i1);

   /* 图像参数的归一读取：I-VOP 是关键帧、不是 N-VOP；B-VOP 不是关键帧。 */
   const LegacyPicInfo pi = Mpeg4PicInfo(i1);
   CHECK(pi.curr == 0u && pi.currValid);
   CHECK(pi.refs[0] == 0xFFFFu && !pi.refValid[0]);
   CHECK(pi.keyframe && !pi.nvop && pi.keyValue == 0u);
   CHECK(pi.width == 320u && pi.height == 240u);
   const LegacyPicInfo pb = Mpeg4PicInfo(b3);
   CHECK(!pb.keyframe && pb.keyValue == 2u && !pb.nvop);
   CHECK(pb.refs[0] == 0u && pb.refs[1] == 1u && pb.refValid[0] && pb.refValid[1]);
}

/* ------------------------------------------------------------------ */
/* 6. VP8 组输入（真实输入）                                            */
/* ------------------------------------------------------------------ */

static void
test_vp8_prepare(void)
{
   const DXVA_PicParams_VP8 pk = MakeVp8Pp(vp8_001_f0, (uint32_t)sizeof(vp8_001_f0));
   const DXVA_PicParams_VP8 pi = MakeVp8Pp(vp8_001_f1, (uint32_t)sizeof(vp8_001_f1));

   /* 关键帧判定：001 第 0 帧为真、第 1 帧为假；尺寸都是 176×144。 */
   const LegacyPicInfo ik = Vp8PicInfo(pk);
   CHECK(ik.keyframe && ik.keyValue == 0u);
   CHECK(ik.curr == 1u && ik.currValid);
   CHECK(ik.refs[0] == 2u && ik.refValid[0]);
   CHECK(ik.refs[1] == 0x7Fu && !ik.refValid[1]);
   CHECK(ik.refs[2] == 0u && ik.refValid[2]);
   CHECK(ik.width == 176u && ik.height == 144u);
   const LegacyPicInfo ii = Vp8PicInfo(pi);
   CHECK(!ii.keyframe && ii.keyValue == 1u);
   CHECK(ii.width == 176u && ii.height == 144u);

   DXVA_Slice_VPx_Short slice;
   memset(&slice, 0, sizeof(slice));
   slice.BSNALunitDataLocation = 0u;
   slice.SliceBytesInBuffer = (UINT)sizeof(vp8_001_f0);
   LegacySurfaces surfaces;
   memset(&surfaces, 0, sizeof(surfaces));
   surfaces[0].Luma = 0x21000000u;
   surfaces[1].Luma = 0x20000000u;
   surfaces[2].Luma = 0x22000000u;
   uint8_t prob[VCODEC_VP8_PROBS_SIZE];
   uint8_t segmap[64];
   memset(prob, 0x5A, sizeof(prob));
   memset(segmap, 0xA5, sizeof(segmap));

   /* 分段图的地址与大小透传（解码器级一块；大小取布局的 SegmapSize）。 */
   const VCODEC_VP8_BUILD_IN in =
      PrepareVp8Build(pk, slice, 0x10000000u, vp8_001_f0, (uint32_t)sizeof(vp8_001_f0),
                      surfaces, 0x30000000u, prob, 0x31000000u, segmap,
                      (uint32_t)sizeof(segmap));
   CHECK(in.Pp == &pk && in.Slice == &slice);
   CHECK(in.StreamGpu == 0x10000000u && in.StreamCpu == vp8_001_f0 &&
         in.StreamLength == sizeof(vp8_001_f0));
   CHECK(in.Surfaces == surfaces);
   CHECK(in.ProbGpu == 0x30000000u && in.ProbCpu == prob);
   CHECK(in.SegmapGpu == 0x31000000u && in.SegmapCpu == segmap &&
         in.SegmapSize == 64u);
   CHECK(in.ResvStart == 0u && in.ResvSize == 0u);
   /* 分段图大小与布局一致：176×144 的 SegmapSize 是 64。 */
   CHECK(LegacyBlockSizes(d3d10umd_vidcaps::CODEC_VP8, 176u, 144u).sizes.segmapSize ==
         (uint32_t)sizeof(segmap));
}

/* ------------------------------------------------------------------ */
/* 7. 等关键帧 */
/* ------------------------------------------------------------------ */

static void
test_keyframe_wait(void)
{
   d3d10umd_viddec::RecoveryWait w;
   d3d10umd_viddec::RecoveryWaitInit(w);

   /* MPEG-2：未等待照收；置位后 P 拒、I 收（清除）；清除后照收。 */
   DXVA_PictureParameters pp = MakeMpegPp();
   pp.bPicIntra = 0u;
   LegacyFrameAdmit a = LegacyAdmit(w, pp);
   CHECK(a.status == LEGACY_ADMIT_OK && a.value == 0u);
   d3d10umd_viddec::RecoveryWaitMarkFailed(w);
   a = LegacyAdmit(w, pp);
   CHECK(a.status == LEGACY_ADMIT_NOT_KEYFRAME && a.value == 0u);
   pp.bPicIntra = 1u;
   a = LegacyAdmit(w, pp);
   CHECK(a.status == LEGACY_ADMIT_KEYFRAME_RECOVER && a.value == 1u);
   a = LegacyAdmit(w, pp);
   CHECK(a.status == LEGACY_ADMIT_OK);

   /* MPEG-4：置位后 P-VOP 拒（取值 1）、I-VOP 收。 */
   DXVA_PicParams_MPEG4_PART2 m4 = MakeMpeg4I();
   m4.vop_coding_type = 1u;
   d3d10umd_viddec::RecoveryWaitMarkFailed(w);
   a = LegacyAdmit(w, m4);
   CHECK(a.status == LEGACY_ADMIT_NOT_KEYFRAME && a.value == 1u);
   m4.vop_coding_type = 0u;
   a = LegacyAdmit(w, m4);
   CHECK(a.status == LEGACY_ADMIT_KEYFRAME_RECOVER);
   /* 归一读取的同一路径：LegacyPicInfo 直接进 LegacyAdmit。 */
   d3d10umd_viddec::RecoveryWaitMarkFailed(w);
   a = LegacyAdmit(w, Mpeg4PicInfo(m4));
   CHECK(a.status == LEGACY_ADMIT_KEYFRAME_RECOVER);

   /* VP8：置位后帧间（001 第 1 帧）拒、关键（第 0 帧）收。 */
   const DXVA_PicParams_VP8 pk = MakeVp8Pp(vp8_001_f0, (uint32_t)sizeof(vp8_001_f0));
   const DXVA_PicParams_VP8 pi = MakeVp8Pp(vp8_001_f1, (uint32_t)sizeof(vp8_001_f1));
   d3d10umd_viddec::RecoveryWaitMarkFailed(w);
   a = LegacyAdmit(w, pi);
   CHECK(a.status == LEGACY_ADMIT_NOT_KEYFRAME && a.value == 1u);
   a = LegacyAdmit(w, pk);
   CHECK(a.status == LEGACY_ADMIT_KEYFRAME_RECOVER && a.value == 0u);

   /* 拒绝行的字段：wait-key 与各格式的关键帧字段名。 */
   CHECK(strcmp(LegacyAdmitFieldText(), "wait-key") == 0);
   CHECK(strcmp(LegacyKeyframeFieldText(d3d10umd_vidcaps::CODEC_MPEG2), "bPicIntra") == 0);
   CHECK(strcmp(LegacyKeyframeFieldText(d3d10umd_vidcaps::CODEC_MPEG1), "bPicIntra") == 0);
   CHECK(strcmp(LegacyKeyframeFieldText(d3d10umd_vidcaps::CODEC_MPEG2AND1), "bPicIntra") == 0);
   CHECK(strcmp(LegacyKeyframeFieldText(d3d10umd_vidcaps::CODEC_MPEG4_SP), "vop_coding_type") == 0);
   CHECK(strcmp(LegacyKeyframeFieldText(d3d10umd_vidcaps::CODEC_MPEG4_ASP), "vop_coding_type") == 0);
   CHECK(strcmp(LegacyKeyframeFieldText(d3d10umd_vidcaps::CODEC_VP8), "frame_type") == 0);
}

/* ------------------------------------------------------------------ */
/* 8. "未定/未指定"的取值 */
/* ------------------------------------------------------------------ */

static void
test_unspecified_values(void)
{
   d3d10umd_viddec::RecoveryWait w;
   d3d10umd_viddec::RecoveryWaitInit(w);
   d3d10umd_viddec::RecoveryWaitMarkFailed(w);

   /* MPEG：bPicStructure 0（DXVA 未定值）——状态层不判结构，关键帧仍按
    * bPicIntra 判（寄存器库在组输入时按 REJ_STRUCTURE 拒）。 */
   DXVA_PictureParameters pp;
   memset(&pp, 0, sizeof(pp));
   pp.bPicStructure = 0u;
   pp.bPicIntra = 1u;
   LegacyPicInfo pi = MpegPicInfo(pp);
   CHECK(pi.keyframe && pi.keyValue == 1u && !pi.nvop);
   LegacyFrameAdmit a = LegacyAdmit(w, pp);
   CHECK(a.status == LEGACY_ADMIT_KEYFRAME_RECOVER);
   /* bPicIntra 0（P 图）：等待中拒，字段 wait-key、取值 0。上面的关键帧已清除
    * 等待，重新置位。 */
   d3d10umd_viddec::RecoveryWaitMarkFailed(w);
   pp.bPicIntra = 0u;
   a = LegacyAdmit(w, pp);
   CHECK(a.status == LEGACY_ADMIT_NOT_KEYFRAME && a.value == 0u);

   /* MPEG-4：vop_coding_type 3（S-VOP，DXVA 的保留类型）不是关键帧，等待中
    * 拒、取值 3；寄存器库在组输入时按 VOP 类型拒。 */
   DXVA_PicParams_MPEG4_PART2 m4;
   memset(&m4, 0, sizeof(m4));
   m4.vop_coding_type = 3u;
   pi = Mpeg4PicInfo(m4);
   CHECK(!pi.keyframe && pi.keyValue == 3u);
   a = LegacyAdmit(w, m4);
   CHECK(a.status == LEGACY_ADMIT_NOT_KEYFRAME && a.value == 3u);

   /* VP8：参考的 Index7Bits 0x7F 是无效号（bPicEntry 0xFF 同判，两种写法都输
    * 一遍）；CurrPic 无效时当前号不可用。 */
   DXVA_PicParams_VP8 vp;
   memset(&vp, 0, sizeof(vp));
   vp.frame_type = 1u;
   vp.alt_fb_idx.bPicEntry = 0xFFu;
   vp.gld_fb_idx.Index7Bits = 0x7Fu;
   pi = Vp8PicInfo(vp);
   CHECK(pi.refs[0] == 0x7Fu && !pi.refValid[0]);
   CHECK(pi.refs[1] == 0x7Fu && !pi.refValid[1]);
   CHECK(pi.refs[2] == 0u && pi.refValid[2]);
   CHECK(!pi.keyframe && pi.keyValue == 1u);
   CHECK(pi.curr == 0u && pi.currValid);
   vp.CurrPic.bPicEntry = 0xFFu;
   pi = Vp8PicInfo(vp);
   CHECK(pi.curr == 0x7Fu && !pi.currValid);

   /* MPEG 系表面号 128 与 0xFFFF：越界（≥ 128 视为无效）。 */
   DXVA_PictureParameters pm;
   memset(&pm, 0, sizeof(pm));
   pm.wDecodedPictureIndex = 128;
   pm.wForwardRefPictureIndex = 0xFFFF;
   pm.wBackwardRefPictureIndex = 200;
   pi = MpegPicInfo(pm);
   CHECK(pi.curr == 128u && !pi.currValid);
   CHECK(pi.refs[0] == 0xFFFFu && !pi.refValid[0]);
   CHECK(pi.refs[1] == 200u && !pi.refValid[1]);

   /* 字段名：日志按"对象、字段、取值"写。 */
   CHECK(strcmp(LegacyCurrFieldText(d3d10umd_vidcaps::CODEC_MPEG2), "wDecodedPictureIndex") == 0);
   CHECK(strcmp(LegacyCurrFieldText(d3d10umd_vidcaps::CODEC_MPEG4_SP), "wDecodedPictureIndex") == 0);
   CHECK(strcmp(LegacyCurrFieldText(d3d10umd_vidcaps::CODEC_VP8), "CurrPic.Index7Bits") == 0);
   CHECK(strcmp(LegacyRefFieldText(d3d10umd_vidcaps::CODEC_MPEG2, 0u), "wForwardRefPictureIndex") == 0);
   CHECK(strcmp(LegacyRefFieldText(d3d10umd_vidcaps::CODEC_MPEG2, 1u), "wBackwardRefPictureIndex") == 0);
   CHECK(strcmp(LegacyRefFieldText(d3d10umd_vidcaps::CODEC_MPEG4_ASP, 0u), "wForwardRefPictureIndex") == 0);
   CHECK(strcmp(LegacyRefFieldText(d3d10umd_vidcaps::CODEC_VP8, 0u), "alt_fb_idx") == 0);
   CHECK(strcmp(LegacyRefFieldText(d3d10umd_vidcaps::CODEC_VP8, 1u), "gld_fb_idx") == 0);
   CHECK(strcmp(LegacyRefFieldText(d3d10umd_vidcaps::CODEC_VP8, 2u), "lst_fb_idx") == 0);
}

/* ------------------------------------------------------------------ */
/* 9. N-VOP                                                            */
/* ------------------------------------------------------------------ */

static void
test_nvop(void)
{
   /* MPEG-4：vop_coded = 0 判为 N-VOP，= 1 不是。 */
   DXVA_PicParams_MPEG4_PART2 m4 = MakeMpeg4I();
   CHECK(!Mpeg4PicInfo(m4).nvop);
   m4.vop_coded = 0u;
   CHECK(Mpeg4PicInfo(m4).nvop);
   /* N-VOP 与 VOP 类型无关：I-VOP 交 vop_coded = 0 也是 N-VOP。 */
   CHECK(Mpeg4PicInfo(m4).keyframe);

   /* 其它格式恒假。 */
   CHECK(!MpegPicInfo(MakeMpegPp()).nvop);
   const DXVA_PicParams_VP8 vp = MakeVp8Pp(vp8_001_f0, (uint32_t)sizeof(vp8_001_f0));
   CHECK(!Vp8PicInfo(vp).nvop);
}

/* ------------------------------------------------------------------ */
/* 10. 表面号表 */
/* ------------------------------------------------------------------ */

static void
test_surface_table(void)
{
   LegacySurfaces t;
   memset(&t, 0, sizeof(t));

   /* 记入：Luma 写入、VopType 清 0；MPEG-4 的 VopType 在提交成功之后另记。 */
   LegacySurfaceWrite wr = LegacySurfaceRecord(t, 3u, 0x20003000u);
   CHECK(wr.status == LEGACY_SURFACE_OK && wr.index == 3u);
   CHECK(t[3].Luma == 0x20003000u && t[3].VopType == 0u);
   CHECK(LegacySurfaceRecordVopType(t, 3u, 1u));
   CHECK(t[3].VopType == 1u);

   /* 同号换块覆盖：Luma 换新、VopType 清 0。 */
   wr = LegacySurfaceRecord(t, 3u, 0x20003800u);
   CHECK(wr.status == LEGACY_SURFACE_OK);
   CHECK(t[3].Luma == 0x20003800u && t[3].VopType == 0u);

   /* 越界与零地址：各自的原因。 */
   CHECK(LegacySurfaceRecord(t, SURFACE_COUNT, 0x20003000u).status ==
         LEGACY_SURFACE_BAD_INDEX);
   CHECK(LegacySurfaceRecord(t, 5u, 0u).status == LEGACY_SURFACE_NO_LUMA);
   CHECK(!LegacySurfaceRecordVopType(t, SURFACE_COUNT, 1u));

   /* 按 Luma 清项：清掉的号带出、表项整项清 0；不在表里的地址清 0 项。 */
   LegacySurfaceRecord(t, 7u, 0x20007000u);
   uint32_t cleared[SURFACE_COUNT];
   uint32_t n = LegacySurfaceClearLuma(t, 0x20003800u, cleared);
   CHECK(n == 1u && cleared[0] == 3u);
   CHECK(t[3].Luma == 0u && t[3].VopType == 0u);
   CHECK(t[7].Luma == 0x20007000u);
   CHECK(LegacySurfaceClearLuma(t, 0xDEADBEEFu, cleared) == 0u);
   CHECK(LegacySurfaceClearLuma(t, 0u, cleared) == 0u);

   /* 按号 forget：表项整项清 0（Luma 与 VopType），原生块不在表里。 */
   LegacySurfaceRecord(t, 9u, 0x20009000u);
   LegacySurfaceRecordVopType(t, 9u, 2u);
   CHECK(LegacySurfaceForget(t, 9u));
   CHECK(t[9].Luma == 0u && t[9].VopType == 0u);
   CHECK(!LegacySurfaceForget(t, 9u)); /* 再清一次：本来没有块 */
   CHECK(!LegacySurfaceForget(t, SURFACE_COUNT));
}

/* ------------------------------------------------------------------ */
/* 11. VDPU121 复位窗口内的延迟完成判定 */
/* ------------------------------------------------------------------ */

static void
test_v121_job_judge(void)
{
   /* 开发板实测序列（matrixbench 末帧报错触发后台复位 → sony-ct3 首帧提交）：
    *   · matrixbench 第 10 个提交（作业 10）：执行后报 0x4dc = 0x00001001，
    *     LegOk 5->6、LegStart 5->6、LegFail 4->5 → FAILED；
    *   · sony-ct3 首帧第一次提交（作业 11）：落在作业 10 触发的后台复位窗口内，
    *     内核按 VidResetAsk=1 走延迟完成（not executed），LegOk 6->6、LegStart 6->6、
    *     LegFail 5->5、LegReject 0->0 → DEFERRED；
    *   · 栅栏到点时后台复位已完成，重提同一写表（作业 12）：LegOk 6->7、
    *     LegStart 6->7、LegFail 5->5 → OK。 */
   CHECK(LegacyV121JobJudge(true, 5u, 5u, 4u, 0u, 0u, 0u,
                            true, 6u, 6u, 5u, 0u, 0u, 0u) ==
         LEGACY_V121_JOB_FAILED);
   CHECK(LegacyV121JobJudge(true, 6u, 6u, 5u, 0u, 0u, 0u,
                            true, 6u, 6u, 5u, 0u, 0u, 0u) ==
         LEGACY_V121_JOB_DEFERRED);
   CHECK(LegacyV121JobJudge(true, 6u, 6u, 5u, 0u, 0u, 0u,
                            true, 7u, 7u, 5u, 0u, 0u, 0u) ==
         LEGACY_V121_JOB_OK);

   /* 开发板实测第二段（matrixbench-both 末帧作业 38 失败后，zelda 首帧作业 39 落在
    * 复位窗口内未执行，重提后作业 40 正常完成）：LegFail 9->10，随后 10->10。 */
   CHECK(LegacyV121JobJudge(true, 23u, 23u, 9u, 0u, 0u, 0u,
                            true, 24u, 24u, 10u, 0u, 0u, 0u) ==
         LEGACY_V121_JOB_FAILED);
   CHECK(LegacyV121JobJudge(true, 24u, 24u, 10u, 0u, 0u, 0u,
                            true, 24u, 24u, 10u, 0u, 0u, 0u) ==
         LEGACY_V121_JOB_DEFERRED);
   CHECK(LegacyV121JobJudge(true, 24u, 24u, 10u, 0u, 0u, 0u,
                            true, 25u, 25u, 10u, 0u, 0u, 0u) ==
         LEGACY_V121_JOB_OK);

   /* 计数不可用、写表拒绝（LegReject 增长，不重提）、无影目录拒启动（LegOk 涨而
    * LegStart 不涨，不重提）、软件超时与页错误。 */
   CHECK(LegacyV121JobJudge(false, 0u, 0u, 0u, 0u, 0u, 0u,
                            true, 0u, 0u, 0u, 0u, 0u, 0u) ==
         LEGACY_V121_JOB_OK);
   CHECK(LegacyV121JobJudge(true, 6u, 6u, 5u, 0u, 0u, 0u,
                            false, 0u, 0u, 0u, 0u, 0u, 0u) ==
         LEGACY_V121_JOB_OK);
   CHECK(LegacyV121JobJudge(true, 6u, 6u, 5u, 0u, 0u, 0u,
                            true, 6u, 6u, 5u, 0u, 0u, 1u) ==
         LEGACY_V121_JOB_OK);
   CHECK(LegacyV121JobJudge(true, 6u, 6u, 5u, 0u, 0u, 0u,
                            true, 7u, 6u, 5u, 0u, 0u, 0u) ==
         LEGACY_V121_JOB_OK);
   CHECK(LegacyV121JobJudge(true, 6u, 6u, 5u, 0u, 0u, 0u,
                            true, 7u, 7u, 5u, 1u, 0u, 0u) ==
         LEGACY_V121_JOB_FAILED);
   CHECK(LegacyV121JobJudge(true, 6u, 6u, 5u, 0u, 0u, 0u,
                            true, 7u, 7u, 5u, 0u, 1u, 0u) ==
         LEGACY_V121_JOB_FAILED);
}

int
main(void)
{
   test_buffer_rules();
   test_block_sizes();
   test_mpeg2_prepare();
   test_mpeg4_prepare();
   test_vp8_prepare();
   test_keyframe_wait();
   test_unspecified_values();
   test_nvop();
   test_surface_table();
   test_v121_job_judge();

   if (g_failures != 0) {
      fprintf(stderr, "d3d10umd_video_legacy_state: %d FAILURE(S)\n", g_failures);
      return 1;
   }
   printf("d3d10umd_video_legacy_state: all checks passed\n");
   return 0;
}
