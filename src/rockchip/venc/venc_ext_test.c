/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * H.264 与 HEVC 外部参数集入口、H.264 片头改写与参考帧管理（中立入参）的单测。
 *
 * 外部参数集的三组字段各核一次 0x3B4 与 0x3B8（期望值取自另写的参考实现，它按
 * vepu580_regs.h 的位域重算寄存器），再按两组字段各编五帧，核片头的三个寄存器、
 * 0x300 的当前帧作参考位与条数；同一帧两条路径（自写参数集与外部参数集）的写表
 * 逐条比较；参数集的每个原因码一例，每帧入参的拒绝各一例；结果判定照
 * venc_h264_finish 的同一组用例过一遍，并核它不推进序列状态。
 *
 * HEVC 一侧同构：三组字段的两个语法寄存器、编码宽高的三例、三帧的片头与参考集、
 * POC 按时宽取低位、参考帧 POC 的两例拒绝、参数集的每个原因码与判定次序、同一帧
 * 两条路径的写表、不推进任何状态的结果判定。
 *
 * 片头改写的六组片 NAL（三组的片数据是 CABAC：IDR 片、P 片、不作参考的 P 片；三组是
 * CAVLC：P 片、IDR 片、P 片，其中一组去掉整字节、一组改写后变长）逐字节比较改写前后
 * 的 NAL，再核每个原因码各一例。全部在进程内运行，不访问硬件。
 *
 * 参考帧管理（venc_h264_refs.c、venc_h265_dpb.c）：长期参考会话状态的核对与推进、
 * HEVC 解码图像缓冲的参考核对、参考标记规范化与 L0 一致核对的中立用例。D3D12
 * 换算的用例在 src/panfrost/d3d12/tests/d3d12_video_enc_map_test.c。
 * 文档：VID-ENC-H264
 */

#include <stdio.h>
#include <string.h>

#include "venc_bits.h"
#include "venc_h264.h"
#include "venc_h265.h"

static int failures;

#define CHECK(cond) do {                                              \
   if (!(cond)) {                                                     \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
      failures++;                                                     \
   }                                                                  \
} while (0)

/*
 * 一帧的公共地址：开发板上的第一块分配 0x10200000 与它之后的四块；预留区
 * [0x200000, 0x10200000) 在核对写表时传入，所以这些地址都在预留区之外。
 */
#define TEST_RESV_START  0x00200000ull
#define TEST_RESV_SIZE   0x10000000ull
#define TEST_SRC_LUMA    0x10200000u
#define TEST_RECN0       0x11000000u
#define TEST_RECN1       0x12000000u
#define TEST_THUMB0      0x13000000u
#define TEST_THUMB1      0x13800000u
#define TEST_STREAM      0x14000000u

/* 一帧写表通过时的条数与地址条数（H.264 的可写偏移 1341 个，用到的地址 13 条）。 */
#define TEST_ENTRIES     1341u
#define TEST_ADDRESSES   13u

/* 片头三个寄存器与 0x300 的偏移。 */
#define TEST_REG_NAL       0x03B0u
#define TEST_REG_SPS       0x03B4u
#define TEST_REG_PPS       0x03B8u
#define TEST_REG_SLICE     0x03BCu
#define TEST_REG_SLICE_ID  0x03C0u
#define TEST_REG_SYN       0x0300u
#define TEST_REG_MARK0     0x03C8u

/* 码流缓冲的起点与上界两个地址条目：两条路径在这两条上必然不同。 */
#define TEST_REG_STREAM_BOTTOM 0x02B4u
#define TEST_REG_STREAM_READ   0x02B8u

/* 0x300 的当前帧作参考位（bit2）、开 ROI 的 roi_en（bit1）。
 *
 * 0x0390 的 roi_qp_en 在 bit0；0x300 的帧 QP 在 bit8 起六位。 */
#define TEST_SYN_CUR_REF_SHIFT 2u
#define TEST_SYN_CUR_REF_MASK  0x00000001u
#define TEST_SYN_ROI_EN_SHIFT  1u
#define TEST_SYN_ROI_EN_MASK   0x00000001u
#define TEST_SYN_QP_SHIFT      8u
#define TEST_SYN_QP_MASK       0x0000003Fu
#define TEST_ROI_EN_QP_SHIFT   0u
#define TEST_ROI_EN_QP_MASK    0x00000001u

/* 0x3B0 的 nal_ref_idc（bit0 起两位）与 nal_unit_type（bit2 起五位）。 */
#define TEST_NAL_REF_SHIFT     0u
#define TEST_NAL_REF_MASK      0x00000003u
#define TEST_NAL_TYPE_SHIFT    2u
#define TEST_NAL_TYPE_MASK     0x0000001Fu

/* 0x03C8（VEPU580_SYNT_REFM0_H264）的 long_term_reference_flag（bit1）。 */
#define TEST_MARK0_LONG_TERM_SHIFT 1u
#define TEST_MARK0_LONG_TERM_MASK  0x00000001u

/*
 * 外部参数集的公共字段：与单测表的"未列的字段"一致（Direct8x8 1、两个参考列表 1、
 * PicInitQp 26、两个色度偏移 0、WeightedPred 0、DeblockPresent 1）。profile 取 100，
 * 这样 CABAC 与 8×8 变换都收；原因码的用例只改要触发的那一项。
 */
static void
ext_default (VENC_H264_EXT_PS *Ext)
{
   memset(Ext, 0, sizeof(*Ext));
   Ext->Profile = VENC_H264_PROFILE_HIGH;
   Ext->PocType = 0u;
   Ext->Log2MaxFrameNumMinus4 = VENC_H264_LOG2_MAX_FRAME_NUM_MINUS4;
   Ext->Log2MaxPocLsbMinus4 = VENC_H264_LOG2_MAX_POC_LSB_MINUS4;
   Ext->EntropyCabac = 1u;
   Ext->Transform8x8 = 1u;
   Ext->ConstrainedIntra = 0u;
   Ext->Direct8x8 = 1u;
   Ext->NumRefIdxL0 = VENC_H264_REF_IDX_DEFAULT;
   Ext->NumRefIdxL1 = VENC_H264_REF_IDX_DEFAULT;
   Ext->PicInitQp = VENC_H264_PIC_INIT_QP;
   Ext->ChromaQpOffset = 0;
   Ext->SecondChromaQpOffset = 0;
   Ext->WeightedPred = 0u;
   Ext->DeblockPresent = 1u;
   Ext->PpsId = 0u;
}

/* ===================== 外部参数集的三组字段 ===================== */

/* 三组字段：两个长度位写减 4 之后的值；寄存器期望取自参考实现。 */
typedef struct EXT_GROUP {
   const char  *Name;
   uint32_t     Profile;
   uint32_t     PocType;
   uint32_t     Log2Frame;
   uint32_t     Log2Poc;
   uint32_t     Entropy;
   uint32_t     Transform;
   uint32_t     Constrained;
   uint32_t     PpsId;
   uint32_t     Sps;             /* 0x3B4 */
   uint32_t     Pps;             /* 0x3B8 */
} EXT_GROUP;

static const EXT_GROUP ext_groups[] = {
   /* A：High、CABAC、8×8 变换、POC 类型 2。 */
   { "ext-high-cabac-poc2", 100u, 2u,  4u,  5u, 1u, 1u, 0u,   0u,
     0x000000B4u, 0x01000D03u },
   /* B：Main、CAVLC、受限帧内预测、PPS 编号 3。 */
   { "ext-main-cavlc-poc0",  77u, 0u,  0u,  2u, 0u, 0u, 1u,   3u,
     0x00000050u, 0x01000D04u },
   /* C：Main、CABAC、两个长度位都取上限 12、PPS 编号 255。 */
   { "ext-main-cabac-max",   77u, 0u, 12u, 12u, 1u, 0u, 0u, 255u,
     0x0000019Cu, 0x01000D01u },
};

/* 按一组字段填外部参数集的入参。 */
static void
group_ext (const EXT_GROUP *G, VENC_H264_EXT_PS *Ext)
{
   ext_default(Ext);
   Ext->Profile = G->Profile;
   Ext->PocType = G->PocType;
   Ext->Log2MaxFrameNumMinus4 = G->Log2Frame;
   Ext->Log2MaxPocLsbMinus4 = G->Log2Poc;
   Ext->EntropyCabac = G->Entropy;
   Ext->Transform8x8 = G->Transform;
   Ext->ConstrainedIntra = G->Constrained;
   Ext->PpsId = G->PpsId;
}

static void
test_ext_ps_groups (void)
{
   size_t I;

   for (I = 0; I < sizeof(ext_groups) / sizeof(ext_groups[0]); I++) {
      const EXT_GROUP *G = &ext_groups[I];
      VENC_H264_EXT_PS Ext;
      VENC_H264_PS Ps;
      VENC_H264_PS_REGS Regs;
      VENC_H264_EXT_ERROR Err;
      uint32_t MbsW;
      uint32_t MbsH;

      group_ext(G, &Ext);
      memset(&Ps, 0xAA, sizeof(Ps));
      memset(&Err, 0xAA, sizeof(Err));
      /* 176×144：宽按 16 对齐是 11 个宏块，高是 9 个。 */
      CHECK(venc_h264_ext_ps(&Ext, 176u, 144u, &Ps, &Err) == VENC_H264_EXT_OK);
      CHECK(Err.Code == VENC_H264_EXT_OK);

      /* 宽高、宏块数与裁剪照自写参数集的算法；两个长度占 0（本入口不写参数集）。 */
      MbsW = 11u;
      MbsH = 9u;
      CHECK(Ps.Width == 176u && Ps.Height == 144u);
      CHECK(Ps.Profile == G->Profile);
      CHECK(Ps.PicWidthInMbs == MbsW && Ps.PicHeightInMbs == MbsH);
      CHECK(Ps.CropLeft == 0u && Ps.CropTop == 0u);
      CHECK(Ps.CropRight == (MbsW * 16u - 176u) / 2u);
      CHECK(Ps.CropBottom == (MbsH * 16u - 144u) / 2u);
      CHECK(Ps.LevelIdc == venc_h264_level_for_mbs(MbsW, MbsH));
      CHECK(Ps.SpsLen == 0u && Ps.PpsLen == 0u);
      CHECK(Ps.PpsId == G->PpsId);
      CHECK(Ps.PocType == G->PocType);
      CHECK(Ps.ConstrainedIntra == G->Constrained);

      venc_h264_ps_regs(&Ps, &Regs);
      if (Regs.Sps != G->Sps || Regs.Pps != G->Pps) {
         printf("FAIL %s: 0x3B4 0x%08X (want 0x%08X), 0x3B8 0x%08X (want 0x%08X)\n",
                G->Name, Regs.Sps, G->Sps, Regs.Pps, G->Pps);
         failures++;
      }
   }

   /* 边界：起始 QP 51、两个色度偏移取 -12 与 12、PPS 编号 255 都收。 */
   {
      VENC_H264_EXT_PS Ext;
      VENC_H264_PS Ps;
      VENC_H264_PS_REGS Regs;

      ext_default(&Ext);
      Ext.PicInitQp = 51u;
      Ext.ChromaQpOffset = -12;
      Ext.SecondChromaQpOffset = 12;
      Ext.PpsId = 255u;
      memset(&Ps, 0, sizeof(Ps));
      CHECK(venc_h264_ext_ps(&Ext, 176u, 144u, &Ps, NULL) == VENC_H264_EXT_OK);
      venc_h264_ps_regs(&Ps, &Regs);
      /* 起始 QP 51 写进 6 位字段；两个色度偏移按 5 位补码：-12 是 0x14、12 是 0x0C。 */
      CHECK((Regs.Pps & 0x00001F80u) == (51u << 7));
      CHECK((Regs.Pps & 0x0003E000u) == (0x14u << 13));
      CHECK((Regs.Pps & 0x007C0000u) == (0x0Cu << 18));
   }

   /* 原因码的短名：1～7 与配置检查共用，8 起是自己的。 */
   CHECK(strcmp(venc_h264_ext_reason_name(VENC_H264_EXT_OK), "OK") == 0);
   CHECK(strcmp(venc_h264_ext_reason_name(VENC_H264_CFG_REJ_PROFILE),
                "PROFILE") == 0);
   CHECK(strcmp(venc_h264_ext_reason_name(VENC_H264_EXT_REJ_POC_TYPE),
                "POC_TYPE") == 0);
   CHECK(strcmp(venc_h264_ext_reason_name(VENC_H264_EXT_REJ_LOG2), "LOG2") == 0);
   CHECK(strcmp(venc_h264_ext_reason_name(VENC_H264_EXT_REJ_ENTROPY),
                "ENTROPY") == 0);
   CHECK(strcmp(venc_h264_ext_reason_name(VENC_H264_EXT_REJ_TRANSFORM),
                "TRANSFORM") == 0);
   CHECK(strcmp(venc_h264_ext_reason_name(VENC_H264_EXT_REJ_REF_IDX),
                "REF_IDX") == 0);
   CHECK(strcmp(venc_h264_ext_reason_name(VENC_H264_EXT_REJ_QP), "QP") == 0);
   CHECK(strcmp(venc_h264_ext_reason_name(VENC_H264_EXT_REJ_WEIGHTED),
                "WEIGHTED") == 0);
   CHECK(strcmp(venc_h264_ext_reason_name(VENC_H264_EXT_REJ_PPS_ID),
                "PPS_ID") == 0);
   CHECK(strcmp(venc_h264_ext_reason_name(VENC_H264_EXT_REJ_FLAG), "FLAG") == 0);
   CHECK(strcmp(venc_h264_ext_reason_name(VENC_H264_EXT_REJ_TOTAL), "?") == 0);
   CHECK(strcmp(venc_h264_ext_reason_name(99u), "?") == 0);
}

/* 外部参数集的原因码：每个码一例，核码、字段名与取值；被拒时 Ps 全为 0。 */
static void
expect_ext_reject (VENC_H264_EXT_PS *Ext, uint32_t Width, uint32_t Height,
                   uint32_t Code, const char *Field, uint32_t Value)
{
   VENC_H264_PS Ps;
   VENC_H264_EXT_ERROR Err;
   uint32_t Ret;

   memset(&Ps, 0xAA, sizeof(Ps));
   memset(&Err, 0xAA, sizeof(Err));
   Ret = venc_h264_ext_ps(Ext, Width, Height, &Ps, &Err);
   if (Ret != Code) {
      printf("FAIL expect %s got %s (%u)\n",
             venc_h264_ext_reason_name(Code),
             venc_h264_ext_reason_name(Ret), Ret);
      failures++;
   }
   CHECK(Err.Code == Ret);
   CHECK(Err.Field != NULL);
   if ((Err.Field != NULL) && (Field != NULL))
      CHECK(strcmp(Err.Field, Field) == 0);
   CHECK(Err.Value == Value);
   CHECK(Ps.SpsLen == 0u && Ps.PpsLen == 0u && Ps.LevelIdc == 0u);
}

static void
test_ext_rejects (void)
{
   VENC_H264_EXT_PS Ext;

   /* 码 1～7：与布局、自写参数集共用的配置检查。 */
   ext_default(&Ext);
   expect_ext_reject(&Ext, 62u, 144u, VENC_H264_CFG_REJ_WIDTH_MIN, "width",
                     62u);
   expect_ext_reject(&Ext, 4097u, 144u, VENC_H264_CFG_REJ_WIDTH_MAX, "width",
                     4097u);
   expect_ext_reject(&Ext, 176u, 0u, VENC_H264_CFG_REJ_HEIGHT_MIN, "height",
                     0u);
   expect_ext_reject(&Ext, 176u, 2305u, VENC_H264_CFG_REJ_HEIGHT_MAX, "height",
                     2305u);
   expect_ext_reject(&Ext, 65u, 144u, VENC_H264_CFG_REJ_WIDTH_ODD, "width",
                     65u);
   expect_ext_reject(&Ext, 176u, 65u, VENC_H264_CFG_REJ_HEIGHT_ODD, "height",
                     65u);
   Ext.Profile = 0u;
   expect_ext_reject(&Ext, 176u, 144u, VENC_H264_CFG_REJ_PROFILE, "profile",
                     0u);

   /* 码 8：POC 类型只收 0 与 2。 */
   ext_default(&Ext);
   Ext.PocType = 1u;
   expect_ext_reject(&Ext, 176u, 144u, VENC_H264_EXT_REJ_POC_TYPE, "poc_type",
                     1u);

   /* 码 9：两个长度位到 12 为止。 */
   ext_default(&Ext);
   Ext.Log2MaxFrameNumMinus4 = 13u;
   expect_ext_reject(&Ext, 176u, 144u, VENC_H264_EXT_REJ_LOG2,
                     "log2_max_frame_num_minus4", 13u);
   ext_default(&Ext);
   Ext.Log2MaxPocLsbMinus4 = 13u;
   expect_ext_reject(&Ext, 176u, 144u, VENC_H264_EXT_REJ_LOG2,
                     "log2_max_poc_lsb_minus4", 13u);

   /* 码 10：profile 66 不能开 CABAC（另带 8×8 变换，核判定次序：先报 ENTROPY）。 */
   ext_default(&Ext);
   Ext.Profile = VENC_H264_PROFILE_BASELINE;
   Ext.EntropyCabac = 1u;
   expect_ext_reject(&Ext, 176u, 144u, VENC_H264_EXT_REJ_ENTROPY,
                     "entropy_coding_mode_flag", 1u);

   /* 码 11：8×8 变换只在 profile 100 收 1。 */
   ext_default(&Ext);
   Ext.Profile = VENC_H264_PROFILE_MAIN;
   Ext.Transform8x8 = 1u;
   expect_ext_reject(&Ext, 176u, 144u, VENC_H264_EXT_REJ_TRANSFORM,
                     "transform_8x8_mode_flag", 1u);

   /* 码 12：两个参考列表的缺省数量都是 1。 */
   ext_default(&Ext);
   Ext.NumRefIdxL0 = 2u;
   expect_ext_reject(&Ext, 176u, 144u, VENC_H264_EXT_REJ_REF_IDX,
                     "num_ref_idx_l0", 2u);
   ext_default(&Ext);
   Ext.NumRefIdxL1 = 2u;
   expect_ext_reject(&Ext, 176u, 144u, VENC_H264_EXT_REJ_REF_IDX,
                     "num_ref_idx_l1", 2u);

   /* 码 13：起始 QP 与两个色度偏移。 */
   ext_default(&Ext);
   Ext.PicInitQp = 52u;
   expect_ext_reject(&Ext, 176u, 144u, VENC_H264_EXT_REJ_QP, "pic_init_qp",
                     52u);
   ext_default(&Ext);
   Ext.ChromaQpOffset = -13;
   expect_ext_reject(&Ext, 176u, 144u, VENC_H264_EXT_REJ_QP,
                     "chroma_qp_index_offset", (uint32_t)-13);
   ext_default(&Ext);
   Ext.SecondChromaQpOffset = 13;
   expect_ext_reject(&Ext, 176u, 144u, VENC_H264_EXT_REJ_QP,
                     "second_chroma_qp_index_offset", 13u);

   /* 码 14：不用加权预测。 */
   ext_default(&Ext);
   Ext.WeightedPred = 1u;
   expect_ext_reject(&Ext, 176u, 144u, VENC_H264_EXT_REJ_WEIGHTED,
                     "weighted_pred_flag", 1u);

   /* 码 15：PPS 编号是 0～255。 */
   ext_default(&Ext);
   Ext.PpsId = 256u;
   expect_ext_reject(&Ext, 176u, 144u, VENC_H264_EXT_REJ_PPS_ID,
                     "pic_parameter_set_id", 256u);

   /* 码 16：四个 0/1 字段各一例。 */
   ext_default(&Ext);
   Ext.EntropyCabac = 2u;
   expect_ext_reject(&Ext, 176u, 144u, VENC_H264_EXT_REJ_FLAG,
                     "entropy_coding_mode_flag", 2u);
   ext_default(&Ext);
   Ext.ConstrainedIntra = 2u;
   expect_ext_reject(&Ext, 176u, 144u, VENC_H264_EXT_REJ_FLAG,
                     "constrained_intra_pred_flag", 2u);
   ext_default(&Ext);
   Ext.Direct8x8 = 2u;
   expect_ext_reject(&Ext, 176u, 144u, VENC_H264_EXT_REJ_FLAG,
                     "direct_8x8_inference_flag", 2u);
   ext_default(&Ext);
   Ext.DeblockPresent = 2u;
   expect_ext_reject(&Ext, 176u, 144u, VENC_H264_EXT_REJ_FLAG,
                     "deblocking_filter_control_present_flag", 2u);

   /* 判定次序：POC 类型 1 且 PPS 编号 256，先报 POC_TYPE。 */
   ext_default(&Ext);
   Ext.PocType = 1u;
   Ext.PpsId = 256u;
   expect_ext_reject(&Ext, 176u, 144u, VENC_H264_EXT_REJ_POC_TYPE, "poc_type",
                     1u);
}

/* ===================== 每帧 ===================== */

/* 一帧的公共准备：一组参数集字段、布局、各块地址与写表。 */
typedef struct TEST_EXT {
   VENC_H264_EXT_PS     Ext;
   VENC_H264_ENCODE_EXT Enc;
   VENC_H264_LAYOUT     Layout;
   VENC_H264_PS         Ps;
   VENC_H264_OUT        Out;
   VENC_WTAB_PRIV       Priv;
} TEST_EXT;

static void
ext_setup (TEST_EXT *T, const VENC_H264_EXT_PS *Ext, uint32_t Width,
           uint32_t Height, uint32_t Type, uint32_t NonRef, uint32_t FrameNum,
           uint32_t Poc, uint32_t IdrPicId)
{
   memset(T, 0, sizeof(*T));
   T->Ext = *Ext;

   /* 行距取按 16 对齐的宽：布局要求行距是 16 的倍数。 */
   CHECK(venc_h264_layout(Width, Height, Ext->Profile,
                          (Width + 15u) & ~15u, &T->Layout, NULL) ==
         VENC_H264_LAYOUT_OK);

   T->Enc.Width = Width;
   T->Enc.Height = Height;
   T->Enc.Ps = &T->Ext;
   T->Enc.FrameType = Type;
   T->Enc.NonRef = NonRef;
   T->Enc.Qp = 30u;
   T->Enc.DeblockIdc = 0u;
   T->Enc.DeblockBeta = 0;
   T->Enc.DeblockAlpha = 0;
   T->Enc.FrameNum = FrameNum;
   T->Enc.Poc = Poc;
   T->Enc.IdrPicId = IdrPicId;
   T->Enc.SrcLuma = TEST_SRC_LUMA;
   T->Enc.SrcChroma = TEST_SRC_LUMA + (uint32_t)T->Layout.ChromaStart;
   T->Enc.SrcStride = (Width + 15u) & ~15u;
   T->Enc.RecnWrite = TEST_RECN0;
   T->Enc.RecnRef = TEST_RECN1;
   T->Enc.ThumbWrite = TEST_THUMB0;
   T->Enc.ThumbRef = TEST_THUMB1;
   T->Enc.Stream = TEST_STREAM;
   T->Enc.StreamCap = (uint32_t)T->Layout.StreamMin;
   T->Enc.ResvStart = TEST_RESV_START;
   T->Enc.ResvSize = TEST_RESV_SIZE;
   T->Enc.Layout = &T->Layout;
   T->Enc.PsOut = &T->Ps;
   T->Enc.Priv = &T->Priv;
}

/* 一帧的入口：成功时返回 OK、写表 1341 条且全覆盖；失败时打印原因码与字段。 */
static int
ext_ok (TEST_EXT *T, const char *Name)
{
   VENC_H264_BUILD_ERROR Err;
   uint32_t Missing = 0u;
   uint32_t Ret;

   memset(&Err, 0, sizeof(Err));
   Ret = venc_h264_build_ext(&T->Enc, &T->Out, &Err);
   if (Ret != VENC_H264_BUILD_OK) {
      printf("FAIL %s: build %s field %s value 0x%X inner %u\n", Name,
             venc_h264_build_reason_name(Ret),
             (Err.Field != NULL) ? Err.Field : "(null)", Err.Value, Err.Inner);
      failures++;
      return 0;
   }

   CHECK(T->Out.EntryCount == TEST_ENTRIES);
   CHECK(T->Out.EntryCount == venc_wtab_writable_count());
   CHECK(T->Out.AddressCount == TEST_ADDRESSES);
   /* 参数集由宿主写在码流开头：本入口不写它，长度恒为 0。 */
   CHECK(T->Out.HeaderLen == 0u);
   CHECK(T->Priv.Count == TEST_ENTRIES);
   CHECK(venc_wtab_complete(&T->Priv, &Missing) == 1u);
   return 1;
}

/* 按偏移找一条条目；找不到时返回 NULL。 */
static const RKG_VID_REG_ENTRY *
find_entry (const VENC_WTAB_PRIV *Priv, uint32_t Reg)
{
   uint32_t I;

   for (I = 0u; I < Priv->Count; I++) {
      if (Priv->Entry[I].Reg == Reg)
         return &Priv->Entry[I];
   }
   return NULL;
}

/* 核一个寄存器的整值。 */
static void
check_reg (const VENC_WTAB_PRIV *Priv, uint32_t Reg, uint32_t Want,
           const char *Name)
{
   const RKG_VID_REG_ENTRY *E = find_entry(Priv, Reg);

   if (E == NULL) {
      printf("FAIL %s: 0x%04X missing\n", Name, Reg);
      failures++;
      return;
   }
   if (E->Value != Want) {
      printf("FAIL %s: 0x%04X = 0x%08X, want 0x%08X\n", Name, Reg, E->Value,
             Want);
      failures++;
   }
}

/* 核一个寄存器里的一段字段。 */
static void
check_field (const VENC_WTAB_PRIV *Priv, uint32_t Reg, uint32_t Want,
             uint32_t Shift, uint32_t Mask, const char *Name)
{
   const RKG_VID_REG_ENTRY *E = find_entry(Priv, Reg);
   uint32_t Got;

   if (E == NULL) {
      printf("FAIL %s: 0x%04X missing\n", Name, Reg);
      failures++;
      return;
   }
   Got = (E->Value & (Mask << Shift)) >> Shift;
   if (Got != Want) {
      printf("FAIL %s: 0x%04X field %u = %u, want %u (reg 0x%08X)\n", Name, Reg,
             Shift, Got, Want, E->Value);
      failures++;
   }
}

/* 五帧的片头期望：0x3B0、0x3BC、0x3C0 与 0x300 的当前帧作参考位。 */
typedef struct EXT_FRAME_CASE {
   const char  *Name;
   uint32_t     FrameType;
   uint32_t     NonRef;
   uint32_t     FrameNum;
   uint32_t     Poc;
   uint32_t     IdrPicId;
   uint32_t     Nal;             /* 0x3B0 */
   uint32_t     Slice;           /* 0x3BC */
   uint32_t     SliceId;         /* 0x3C0 */
   uint32_t     CurRef;          /* 0x300 的当前帧作参考位 */
} EXT_FRAME_CASE;

/* A 组（High、CABAC、帧号 8 位、POC 9 位）：帧号 17 在 256 以内，POC 34 在 512 以内。 */
static const EXT_FRAME_CASE group_a_frames[] = {
   { "idr",      VENC_H264_FRAME_IDR, 0u,  0u,  0u, 0u,
     0x00000017u, 0x00000002u, 0x00000000u, 1u },
   { "p1",       VENC_H264_FRAME_P,   0u,  1u,  2u, 0u,
     0x00000007u, 0x00010000u, 0x0002FFFFu, 1u },
   { "p-nonref", VENC_H264_FRAME_P,   1u,  2u,  4u, 0u,
     0x00000004u, 0x00020000u, 0x0004FFFFu, 0u },
   { "p-wrap",   VENC_H264_FRAME_P,   0u, 17u, 34u, 0u,
     0x00000007u, 0x00110000u, 0x0022FFFFu, 1u },
   { "idr-id7",  VENC_H264_FRAME_IDR, 0u,  0u,  0u, 7u,
     0x00000017u, 0x00000002u, 0x00000007u, 1u },
   /* IDR 帧即使 In->NonRef 为 1 也按作参考写片头：nal_ref_idc 3、当前帧作参考位 1
    * （7.4.1 要求 IDR 的 nal_ref_idc 不为 0）。 */
   { "idr-nonref", VENC_H264_FRAME_IDR, 1u, 0u,  0u, 0u,
     0x00000017u, 0x00000002u, 0x00000000u, 1u },
};

/* B 组（Main、CAVLC、帧号 4 位、POC 6 位）：帧号按 16 回绕后给 1，POC 34 取低位 34。 */
static const EXT_FRAME_CASE group_b_frames[] = {
   { "idr",      VENC_H264_FRAME_IDR, 0u,  0u,  0u, 0u,
     0x00000017u, 0x0000000Eu, 0x00000000u, 1u },
   { "p1",       VENC_H264_FRAME_P,   0u,  1u,  2u, 0u,
     0x00000007u, 0x0001000Cu, 0x0002FFFFu, 1u },
   { "p-nonref", VENC_H264_FRAME_P,   1u,  2u,  4u, 0u,
     0x00000004u, 0x0002000Cu, 0x0004FFFFu, 0u },
   { "p-wrap",   VENC_H264_FRAME_P,   0u,  1u, 34u, 0u,
     0x00000007u, 0x0001000Cu, 0x0022FFFFu, 1u },
   { "idr-id7",  VENC_H264_FRAME_IDR, 0u,  0u,  0u, 7u,
     0x00000017u, 0x0000000Eu, 0x00000007u, 1u },
   /* 同 A 组：IDR 带 NonRef 为 1 仍写作参考。 */
   { "idr-nonref", VENC_H264_FRAME_IDR, 1u, 0u,  0u, 0u,
     0x00000017u, 0x0000000Eu, 0x00000000u, 1u },
};

/* 一组字段的五个帧：条数、片头三个寄存器、参考位与出参的片头字段。 */
static void
run_group_frames (const EXT_GROUP *G, const EXT_FRAME_CASE *Frames,
                  uint32_t Count)
{
   VENC_H264_EXT_PS Ext;
   TEST_EXT T;
   uint32_t I;

   group_ext(G, &Ext);
   for (I = 0u; I < Count; I++) {
      const EXT_FRAME_CASE *F = &Frames[I];

      ext_setup(&T, &Ext, 176u, 144u, F->FrameType, F->NonRef, F->FrameNum,
                F->Poc, F->IdrPicId);
      if (!ext_ok(&T, F->Name))
         continue;

      check_reg(&T.Priv, TEST_REG_NAL, F->Nal, F->Name);
      check_reg(&T.Priv, TEST_REG_SLICE, F->Slice, F->Name);
      check_reg(&T.Priv, TEST_REG_SLICE_ID, F->SliceId, F->Name);
      check_field(&T.Priv, TEST_REG_SYN, F->CurRef, TEST_SYN_CUR_REF_SHIFT,
                  TEST_SYN_CUR_REF_MASK, F->Name);
      /* 参数集的两个寄存器每帧相同。 */
      check_reg(&T.Priv, TEST_REG_SPS, G->Sps, F->Name);
      check_reg(&T.Priv, TEST_REG_PPS, G->Pps, F->Name);

      /* 出参的片头字段与写表一致。 */
      CHECK(T.Out.Slice.NalRefIdc == ((F->Nal & TEST_NAL_REF_MASK) >>
                                      TEST_NAL_REF_SHIFT));
      CHECK(T.Out.Slice.NalType == ((F->Nal & (TEST_NAL_TYPE_MASK <<
                                               TEST_NAL_TYPE_SHIFT)) >>
                                    TEST_NAL_TYPE_SHIFT));
      CHECK(T.Out.Slice.FrameNum == F->FrameNum);
      CHECK(T.Out.Slice.PocLsb == (F->Poc & (T.Out.MaxPocLsb - 1u)));
      CHECK(T.Out.MaxFrameNum == (1u << (G->Log2Frame + 4u)));
      CHECK(T.Out.MaxPocLsb == (1u << (G->Log2Poc + 4u)));
   }
}

/* 每帧入参的拒绝：IDR 的帧号、P 帧的帧号上界、帧类型、QP、idr_pic_id 越界。 */
static void
expect_build_ext_reject (TEST_EXT *T, VENC_H264_BUILD_ERROR *Err,
                         uint32_t Code, const char *Field, uint32_t Value)
{
   uint32_t Ret;

   memset(Err, 0, sizeof(*Err));
   memset(&T->Out, 0xAA, sizeof(T->Out));
   Ret = venc_h264_build_ext(&T->Enc, &T->Out, Err);
   if (Ret != Code) {
      printf("FAIL expect %s got %s (%u)\n",
             venc_h264_build_reason_name(Code),
             venc_h264_build_reason_name(Ret), Ret);
      failures++;
   }
   CHECK(Err->Code == Ret);
   CHECK(Err->Field != NULL);
   if ((Err->Field != NULL) && (Field != NULL))
      CHECK(strcmp(Err->Field, Field) == 0);
   CHECK(Err->Value == Value);
   CHECK(T->Out.EntryCount == 0u && T->Out.HeaderLen == 0u);
}

static void
test_build_ext_rejects (void)
{
   VENC_H264_EXT_PS Ext;
   TEST_EXT T;
   VENC_H264_BUILD_ERROR Err;

   /* A 组字段：帧号 8 位（上界 256）、POC 9 位（上界 512）。 */
   ext_default(&Ext);
   Ext.Profile = VENC_H264_PROFILE_HIGH;
   Ext.PocType = 2u;
   Ext.Log2MaxFrameNumMinus4 = 4u;
   Ext.Log2MaxPocLsbMinus4 = 5u;

   /* IDR 帧的帧号必须为 0（7.4.3）。 */
   ext_setup(&T, &Ext, 176u, 144u, VENC_H264_FRAME_IDR, 0u, 1u, 0u, 0u);
   expect_build_ext_reject(&T, &Err, VENC_H264_BUILD_REJ_SEQ, "frame_num", 1u);

   /* P 帧的帧号等于 MaxFrameNum（256）时拒绝，不猜回绕的结果。 */
   ext_setup(&T, &Ext, 176u, 144u, VENC_H264_FRAME_P, 0u, 256u, 0u, 0u);
   expect_build_ext_reject(&T, &Err, VENC_H264_BUILD_REJ_SEQ, "frame_num",
                           256u);

   /* IDR 帧给 NonRef 为 1：IDR 必然作参考（7.4.1 要求 nal_ref_idc 不为 0），入口收下
    * 并按作参考写片头，见 test_build_ext_idr_non_ref。 */

   /* idr_pic_id 是 16 位。 */
   ext_setup(&T, &Ext, 176u, 144u, VENC_H264_FRAME_IDR, 0u, 0u, 0u, 65536u);
   expect_build_ext_reject(&T, &Err, VENC_H264_BUILD_REJ_SEQ, "idr_pic_id",
                           65536u);

   /* 帧类型与 QP 的拒绝与 venc_h264_build 同码。 */
   ext_setup(&T, &Ext, 176u, 144u, 3u, 0u, 0u, 0u, 0u);
   expect_build_ext_reject(&T, &Err, VENC_H264_BUILD_REJ_TYPE, "frame.type", 3u);
   ext_setup(&T, &Ext, 176u, 144u, VENC_H264_FRAME_IDR, 0u, 0u, 0u, 0u);
   T.Enc.Qp = 52u;
   expect_build_ext_reject(&T, &Err, VENC_H264_BUILD_REJ_QP, "qp", 52u);

   /* 入参的指针为空。 */
   CHECK(venc_h264_build_ext(NULL, &T.Out, &Err) == VENC_H264_BUILD_REJ_INPUT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "encode") == 0);
   CHECK(venc_h264_build_ext(&T.Enc, NULL, NULL) == VENC_H264_BUILD_REJ_INPUT);
   T.Enc.PsOut = NULL;
   expect_build_ext_reject(&T, &Err, VENC_H264_BUILD_REJ_INPUT, "ps_out", 0u);
   T.Enc.PsOut = &T.Ps;

   /* 外部参数集的拒绝转成 13：内层码是外部参数集的原因码。 */
   Ext.PocType = 1u;
   ext_setup(&T, &Ext, 176u, 144u, VENC_H264_FRAME_IDR, 0u, 0u, 0u, 0u);
   expect_build_ext_reject(&T, &Err, VENC_H264_BUILD_REJ_EXT_PS, "poc_type",
                           1u);
   CHECK(Err.Inner == VENC_H264_EXT_REJ_POC_TYPE);
   CHECK(strcmp(venc_h264_build_reason_name(VENC_H264_BUILD_REJ_EXT_PS),
                "EXT_PS") == 0);
   CHECK(strcmp(venc_h264_build_reason_name(VENC_H264_BUILD_REJ_TOTAL), "?") ==
         0);

   /* 码流容量小于布局的最小值（103,552）也收：容量由宿主定，不按 StreamMin 判。 */
   Ext.PocType = 2u;
   ext_setup(&T, &Ext, 176u, 144u, VENC_H264_FRAME_IDR, 0u, 0u, 0u, 0u);
   CHECK(T.Enc.StreamCap == 103552u);
   T.Enc.StreamCap = 4096u;
   CHECK(ext_ok(&T, "stream.cap 4096") == 1);
}

/*
 * IDR 帧带 NonRef 为 1（WebCodecs 手动参考下关键帧不带 update 时的输入）：IDR 必然
 * 作参考，7.4.1 要求它的 nal_ref_idc 不为 0，所以入口收下并按作参考写片头——0x3B0
 * 的 nal_ref_idc 写 3（nal_unit_type 仍是 5），0x300 的当前帧作参考位写 1，出参的
 * 片头字段同值。真正不作参考的 P 帧与 I 帧不受影响（两组的 p-nonref 用例）。
 *
 * 长期参考标记也随之可用：IDR 的 long_term_reference_flag 只在作参考时有意义，
 * 以前 NonRef 为 1 时两处参考位写 0 而 0x3C8 仍写长期标记，读码端会看到
 * "作参考的长期帧" 与 nal_ref_idc 0 矛盾。
 */
static void
test_build_ext_idr_non_ref (void)
{
   VENC_H264_EXT_PS Ext;
   VENC_H264_REFMARK Rm;
   TEST_EXT T;

   ext_default(&Ext);
   Ext.Profile = VENC_H264_PROFILE_HIGH;
   Ext.PocType = 2u;
   Ext.Log2MaxFrameNumMinus4 = 4u;
   Ext.Log2MaxPocLsbMinus4 = 5u;

   ext_setup(&T, &Ext, 176u, 144u, VENC_H264_FRAME_IDR, 1u, 0u, 0u, 0u);
   if (!ext_ok(&T, "idr non_ref"))
      return;

   /* 0x3B0：nal_ref_idc 3、nal_unit_type 5。 */
   check_reg(&T.Priv, TEST_REG_NAL, 0x00000017u, "idr non_ref");
   check_field(&T.Priv, TEST_REG_NAL, VENC_H264_NAL_REF_IDC, TEST_NAL_REF_SHIFT,
               TEST_NAL_REF_MASK, "idr non_ref");
   /* 0x300 的当前帧作参考位为 1。 */
   check_field(&T.Priv, TEST_REG_SYN, 1u, TEST_SYN_CUR_REF_SHIFT,
               TEST_SYN_CUR_REF_MASK, "idr non_ref");
   /* 出参的片头字段与写表一致。 */
   CHECK(T.Out.Slice.NalRefIdc == VENC_H264_NAL_REF_IDC);
   CHECK(T.Out.Slice.NalType == 5u);

   /* IDR 带长期标记（长期参考）：参考位照作参考写，无需 NonRef 为 0；0x03C8 的
    * long_term_reference_flag 仍写 1。 */
   memset(&Rm, 0, sizeof(Rm));
   Rm.LongTermReferenceFlag = 1u;
   ext_setup(&T, &Ext, 176u, 144u, VENC_H264_FRAME_IDR, 1u, 0u, 0u, 0u);
   T.Enc.RefMark = &Rm;
   if (ext_ok(&T, "idr non_ref long_term")) {
      check_field(&T.Priv, TEST_REG_NAL, VENC_H264_NAL_REF_IDC,
                  TEST_NAL_REF_SHIFT, TEST_NAL_REF_MASK,
                  "idr non_ref long_term");
      check_field(&T.Priv, TEST_REG_SYN, 1u, TEST_SYN_CUR_REF_SHIFT,
                  TEST_SYN_CUR_REF_MASK, "idr non_ref long_term");
      check_field(&T.Priv, TEST_REG_MARK0, 1u, TEST_MARK0_LONG_TERM_SHIFT,
                  TEST_MARK0_LONG_TERM_MASK, "idr non_ref long_term");
   }
}

/* ===================== ROI 段 ===================== */

/*
 * ROI 配置块的两个槽（D3D12 层由编码器堆给出）：基础块与 QP 块的地址，八个区允许
 * 的 QP 范围 0～51（图的调整量 −51～51 不被夹回）。地址取 8 字节对齐，且在本地核对
 * 的预留区之外（本文件的预留区是 [0x200000, 0x10200000)）。
 */
static const VENC_ROI test_roi = {
   0x15000000u, 0x15020000u, 0u, 51u,
};

/* 数一张写表里的地址条目。 */
static uint32_t
count_addresses (const VENC_WTAB_PRIV *Priv)
{
   uint32_t Count = 0u;
   uint32_t I;

   for (I = 0u; I < Priv->Count; I++) {
      if ((Priv->Entry[I].Flags & RKG_VID_REG_F_IOVA) != 0u)
         Count++;
   }
   return Count;
}

/* 核 0x1030～0x103C 的八对 QP 上下限与 qpmap_mode：每字两对、各六位，
 * QP0 从区 0 的下限开始，QP3 的最高两位是模式。 */
static void
check_roi_area (const VENC_WTAB_PRIV *Priv, uint32_t Min, uint32_t Max,
                uint32_t Mode, const char *Name)
{
   uint32_t W0 = Min | (Max << 6) | (Min << 12) | (Max << 18) | (Min << 24);
   uint32_t W1 = Max | (Min << 6) | (Max << 12) | (Min << 18) | (Max << 24);
   uint32_t W2 = Min | (Max << 6) | (Min << 12) | (Max << 18) | (Min << 24);

   check_reg(Priv, 0x1030u, W0, Name);
   check_reg(Priv, 0x1034u, W1, Name);
   check_reg(Priv, 0x1038u, W2, Name);
   check_reg(Priv, 0x103Cu, Max | (Mode << 30), Name);
}

/* 核开 ROI 时的公共五项：两条地址（带地址标志）、0x0300 的 roi_en 与帧 QP、
 * 0x0390 的 roi_qp_en、八个区的上下限与 qpmap_mode、地址条目数加 2。 */
static void
check_roi_frame (const VENC_WTAB_PRIV *Priv, uint32_t Qp, uint32_t AreaMin,
                 uint32_t AreaMax, const char *Name)
{
   const RKG_VID_REG_ENTRY *E;

   E = find_entry(Priv, 0x02C8u);
   CHECK(E != NULL && E->Value == test_roi.BaseAddr &&
         (E->Flags & RKG_VID_REG_F_IOVA) != 0u);
   E = find_entry(Priv, 0x02CCu);
   CHECK(E != NULL && E->Value == test_roi.QpAddr &&
         (E->Flags & RKG_VID_REG_F_IOVA) != 0u);
   /* 0x0300 的 roi_en（bit1）与帧 QP（bit8 起六位）。 */
   check_field(Priv, 0x0300u, 1u, TEST_SYN_ROI_EN_SHIFT, TEST_SYN_ROI_EN_MASK,
               Name);
   check_field(Priv, 0x0300u, Qp, TEST_SYN_QP_SHIFT, TEST_SYN_QP_MASK, Name);
   /* 0x0390 的 roi_qp_en（bit0）；另两位不开。 */
   check_field(Priv, 0x0390u, 1u, TEST_ROI_EN_QP_SHIFT, TEST_ROI_EN_QP_MASK,
               Name);
   check_roi_area(Priv, AreaMin, AreaMax, 1u, Name);
   CHECK(count_addresses(Priv) == TEST_ADDRESSES + 2u);
}

/*
 * H.264 的 ROI 段：固定 QP 取 ROI 的上下限，码率控制开时仍取码率出参；两个地址与
 * 两个使能位；ROI 为 NULL 时写表逐条相同（条目数与地址条目数都不变）。拒绝路径按
 * 每帧写表的 ROI 原因码，字段名与取值原样带出。
 */
static void
test_roi_frame (void)
{
   VENC_H264_EXT_PS Ext;
   VENC_H264_BUILD_ERROR Err;
   VENC_RC_FRAME RcFrame;
   VENC_RC_HW RcHw;
   VENC_RC_ERROR RcErr;
   TEST_EXT Off;
   TEST_EXT T;
   VENC_ROI Roi;

   ext_default(&Ext);
   Ext.Profile = VENC_H264_PROFILE_HIGH;
   Ext.PocType = 2u;
   Ext.Log2MaxFrameNumMinus4 = 4u;
   Ext.Log2MaxPocLsbMinus4 = 5u;

   /* 不开 ROI：1341 条、13 条地址。 */
   ext_setup(&Off, &Ext, 1920u, 1080u, VENC_H264_FRAME_IDR, 0u, 0u, 0u, 0u);
   CHECK(ext_ok(&Off, "roi off") == 1);

   /* 固定 QP 30 开 ROI：条目数不变，地址多两条。 */
   ext_setup(&T, &Ext, 1920u, 1080u, VENC_H264_FRAME_IDR, 0u, 0u, 0u, 0u);
   T.Enc.Roi = &test_roi;
   memset(&Err, 0, sizeof(Err));
   CHECK(venc_h264_build_ext(&T.Enc, &T.Out, &Err) == VENC_H264_BUILD_OK);
   if (Err.Code != VENC_H264_BUILD_OK) {
      printf("FAIL roi fixed qp: build %s field %s value 0x%X\n",
             venc_h264_build_reason_name(Err.Code),
             (Err.Field != NULL) ? Err.Field : "(null)", Err.Value);
      failures++;
   }
   CHECK(T.Out.EntryCount == TEST_ENTRIES);
   CHECK(T.Out.AddressCount == TEST_ADDRESSES + 2u);
   CHECK(T.Priv.Count == TEST_ENTRIES);
   check_roi_frame(&T.Priv, 30u, 0u, 51u, "roi fixed qp");

   /* 码率控制开（CBR，1920×1080 的 120×68 个宏块）：八个区仍取码率出参的上下限，
    * Roi 的两个值不看。 */
   memset(&RcFrame, 0, sizeof(RcFrame));
   RcFrame.TargetBits = 579710;
   RcFrame.FrameType = VENC_RC_FRAME_P;
   RcFrame.Qp = 30u;
   RcFrame.QpMin = 20u;
   RcFrame.QpMax = 40u;
   RcFrame.RcEnable = 1u;
   CHECK(venc_rc_hw_params(&RcFrame, 120u, 68u, &RcHw, &RcErr) == VENC_RC_OK);
   CHECK(RcHw.RoiQpMin == 20u && RcHw.RoiQpMax == 40u);

   ext_setup(&T, &Ext, 1920u, 1080u, VENC_H264_FRAME_P, 0u, 1u, 2u, 0u);
   T.Enc.Roi = &test_roi;
   T.Enc.Rc = &RcFrame;
   memset(&Err, 0, sizeof(Err));
   CHECK(venc_h264_build_ext(&T.Enc, &T.Out, &Err) == VENC_H264_BUILD_OK);
   CHECK(T.Out.EntryCount == TEST_ENTRIES);
   check_roi_frame(&T.Priv, 30u, RcHw.RoiQpMin, RcHw.RoiQpMax, "roi with rc");

   /* 拒绝：基础块地址 0、QP 块地址未按 8 字节对齐、下限大于上限、上限大于 51。 */
   ext_setup(&T, &Ext, 1920u, 1080u, VENC_H264_FRAME_IDR, 0u, 0u, 0u, 0u);
   Roi = test_roi;
   Roi.BaseAddr = 0u;
   T.Enc.Roi = &Roi;
   expect_build_ext_reject(&T, &Err, VENC_H264_BUILD_REJ_FRAME,
                           "roi.base_addr", 0u);
   CHECK(Err.Inner == VENC_H264_FRAME_REJ_ROI);
   Roi = test_roi;
   Roi.QpAddr = 0x10020004u;
   T.Enc.Roi = &Roi;
   expect_build_ext_reject(&T, &Err, VENC_H264_BUILD_REJ_FRAME, "roi.qp_addr",
                           0x10020004u);
   CHECK(Err.Inner == VENC_H264_FRAME_REJ_ROI);
   Roi = test_roi;
   Roi.AreaQpMin = 30u;
   Roi.AreaQpMax = 20u;
   T.Enc.Roi = &Roi;
   expect_build_ext_reject(&T, &Err, VENC_H264_BUILD_REJ_FRAME, "roi.area_min",
                           30u);
   Roi = test_roi;
   Roi.AreaQpMax = 52u;
   T.Enc.Roi = &Roi;
   expect_build_ext_reject(&T, &Err, VENC_H264_BUILD_REJ_FRAME, "roi.area_max",
                           52u);
}

/* ===================== 同一帧两条路径 ===================== */

/*
 * 同一帧两条路径：venc_h264_build（库自写参数集）与 venc_h264_build_ext（字段取前者
 * 读出的值、PPS 编号 0、POC 类型 0）。两张写表排序后逐条相同，只有码流缓冲的起点与
 * 上界两个地址条目不同：外部参数集入口的 Stream 是原入口的 Stream 加参数集长度，
 * 上界随容量一起减掉同样的字节，所以 stream.bottom 与 stream.read 各差参数集长度，
 * stream.top 与 stream.start 两边相同。
 */
static void
test_two_paths (void)
{
   VENC_H264_LAYOUT LayoutA;
   VENC_H264_LAYOUT LayoutB;
   VENC_H264_PS PsA;
   VENC_H264_PS PsB;
   VENC_H264_OUT OutA;
   VENC_H264_OUT OutB;
   VENC_H264_BUILD_ERROR ErrA;
   VENC_H264_BUILD_ERROR ErrB;
   VENC_H264_ENCODE EncA;
   VENC_H264_ENCODE_EXT EncB;
   VENC_H264_EXT_PS Ext;
   VENC_WTAB_PRIV PrivA;
   VENC_WTAB_PRIV PrivB;
   uint8_t Stream[256];
   uint32_t Header;
   uint32_t I;

   /* 原入口：176×144 Baseline、QP 30、IDR，参数集写在码流开头。 */
   memset(&EncA, 0, sizeof(EncA));
   memset(&LayoutA, 0, sizeof(LayoutA));
   memset(&PsA, 0, sizeof(PsA));
   memset(Stream, 0xAA, sizeof(Stream));
   CHECK(venc_h264_layout(176u, 144u, VENC_H264_PROFILE_BASELINE, 176u,
                          &LayoutA, NULL) == VENC_H264_LAYOUT_OK);
   EncA.Width = 176u;
   EncA.Height = 144u;
   EncA.Profile = VENC_H264_PROFILE_BASELINE;
   EncA.FrameType = VENC_H264_FRAME_IDR;
   EncA.Qp = 30u;
   EncA.DeblockIdc = 0u;
   EncA.SrcLuma = TEST_SRC_LUMA;
   EncA.SrcChroma = TEST_SRC_LUMA + (uint32_t)LayoutA.ChromaStart;
   EncA.SrcStride = 176u;
   EncA.Recn[0] = TEST_RECN0;
   EncA.Recn[1] = TEST_RECN1;
   EncA.Thumb[0] = TEST_THUMB0;
   EncA.Thumb[1] = TEST_THUMB1;
   EncA.Stream = TEST_STREAM;
   EncA.StreamCpu = Stream;
   EncA.StreamCap = (uint32_t)LayoutA.StreamMin;
   EncA.ResvStart = TEST_RESV_START;
   EncA.ResvSize = TEST_RESV_SIZE;
   EncA.Layout = &LayoutA;
   EncA.Ps = &PsA;
   EncA.Priv = &PrivA;
   memset(&ErrA, 0, sizeof(ErrA));
   CHECK(venc_h264_build(&EncA, &OutA, &ErrA) == VENC_H264_BUILD_OK);
   Header = OutA.HeaderLen;
   CHECK(Header == 21u);

   /* 外部参数集入口：字段全部取自前者读出的参数集。 */
   memset(&Ext, 0, sizeof(Ext));
   Ext.Profile = PsA.Profile;
   Ext.PocType = PsA.PocType;
   Ext.Log2MaxFrameNumMinus4 = PsA.Log2MaxFrameNumMinus4;
   Ext.Log2MaxPocLsbMinus4 = PsA.Log2MaxPocLsbMinus4;
   Ext.EntropyCabac = PsA.EntropyMode;
   Ext.Transform8x8 = PsA.Transform8x8;
   Ext.ConstrainedIntra = PsA.ConstrainedIntra;
   Ext.Direct8x8 = PsA.Direct8x8;
   Ext.NumRefIdxL0 = PsA.NumRefIdxL0;
   Ext.NumRefIdxL1 = PsA.NumRefIdxL1;
   Ext.PicInitQp = PsA.PicInitQp;
   Ext.ChromaQpOffset = (int32_t)PsA.ChromaQpOffset;
   Ext.SecondChromaQpOffset = (int32_t)PsA.SecondChromaQpOffset;
   Ext.WeightedPred = PsA.WeightedPred;
   Ext.DeblockPresent = PsA.DeblockPresent;
   Ext.PpsId = 0u;

   memset(&EncB, 0, sizeof(EncB));
   memset(&LayoutB, 0, sizeof(LayoutB));
   memset(&PsB, 0, sizeof(PsB));
   EncB.Width = 176u;
   EncB.Height = 144u;
   EncB.Ps = &Ext;
   EncB.FrameType = VENC_H264_FRAME_IDR;
   EncB.NonRef = 0u;
   EncB.Qp = 30u;
   EncB.DeblockIdc = 0u;
   EncB.FrameNum = EncA.Seq.FrameNum;
   EncB.Poc = EncA.Seq.PocLsb;
   EncB.IdrPicId = EncA.Seq.IdrPicId;
   EncB.SrcLuma = EncA.SrcLuma;
   EncB.SrcChroma = EncA.SrcChroma;
   EncB.SrcStride = EncA.SrcStride;
   EncB.RecnWrite = EncA.Recn[0];
   EncB.RecnRef = EncA.Recn[1];
   EncB.ThumbWrite = EncA.Thumb[0];
   EncB.ThumbRef = EncA.Thumb[1];
   EncB.Stream = EncA.Stream + Header;
   EncB.StreamCap = EncA.StreamCap - Header;
   EncB.ResvStart = TEST_RESV_START;
   EncB.ResvSize = TEST_RESV_SIZE;
   EncB.Layout = &LayoutB;
   EncB.PsOut = &PsB;
   EncB.Priv = &PrivB;
   memset(&ErrB, 0, sizeof(ErrB));
   CHECK(venc_h264_build_ext(&EncB, &OutB, &ErrB) == VENC_H264_BUILD_OK);
   CHECK(OutB.HeaderLen == 0u);
   CHECK(OutB.EntryCount == OutA.EntryCount);

   /* 两张表逐条比较；两个码流起点条目另核差值。 */
   CHECK(PrivA.Count == PrivB.Count);
   if (PrivA.Count == PrivB.Count) {
      for (I = 0u; I < PrivA.Count; I++) {
         const RKG_VID_REG_ENTRY *A = &PrivA.Entry[I];
         const RKG_VID_REG_ENTRY *B = &PrivB.Entry[I];

         if (A->Reg != B->Reg) {
            printf("FAIL two paths: entry %u reg 0x%04X vs 0x%04X\n",
                   (unsigned)I, A->Reg, B->Reg);
            failures++;
            continue;
         }
         if (A->Reg == TEST_REG_STREAM_BOTTOM || A->Reg == TEST_REG_STREAM_READ) {
            if (B->Value != A->Value + Header) {
               printf("FAIL two paths: 0x%04X 0x%08X vs 0x%08X\n", A->Reg,
                      A->Value, B->Value);
               failures++;
            }
            continue;
         }
         if (A->Value != B->Value || A->Flags != B->Flags) {
            printf("FAIL two paths: 0x%04X 0x%08X/%u vs 0x%08X/%u\n", A->Reg,
                   A->Value, A->Flags, B->Value, B->Flags);
            failures++;
         }
      }
   }
}

/* ===================== 结果判定 ===================== */

/* 结果判定：与 venc_h264_finish 同一组用例，另核不推进序列状态（Out 不被改）。 */
static void
test_finish_ext (void)
{
   VENC_H264_EXT_PS Ext;
   TEST_EXT T;
   VENC_H264_STATUS St;
   VENC_H264_FINISH_ERROR Err;
   VENC_H264_OUT Blank;
   uint32_t Cap;
   uint32_t Mod;

   ext_default(&Ext);
   ext_setup(&T, &Ext, 176u, 144u, VENC_H264_FRAME_IDR, 0u, 0u, 0u, 0u);
   CHECK(ext_ok(&T, "finish IDR") == 1);
   Cap = T.Enc.StreamCap;
   CHECK(Cap == 103552u);

   /* 通过：0x02C 只有完成位与片完成位，0x4000 是片 NAL 的字节数；本入口的 HeaderLen
    * 是 0，FrameBytes 就是这个读数。 */
   St.Status = 0x00000009u;
   St.StreamBytes = 1000u;
   St.WritePtr = 0x14000A00u;
   St.StreamCap = Cap;
   Mod = T.Out.MaxFrameNum;
   memset(&Err, 0xAA, sizeof(Err));
   CHECK(venc_h264_finish_ext(&St, &T.Out, &Err) == VENC_H264_FINISH_OK);
   CHECK(Err.Code == VENC_H264_FINISH_OK);
   CHECK(T.Out.FrameBytes == 1000u);
   /* 不推进序列状态：出参的两个模与条数不动。 */
   CHECK(T.Out.MaxFrameNum == Mod && T.Out.MaxPocLsb == 65536u);
   CHECK(T.Out.EntryCount == TEST_ENTRIES);

   /* 只有 bit2（安全清除完成）没有 bit0：没有完成过一帧。 */
   St.Status = 0x00000004u;
   CHECK(venc_h264_finish_ext(&St, &T.Out, &Err) ==
         VENC_H264_FINISH_REJ_INCOMPLETE);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "status.reg") == 0);
   CHECK(Err.Value == 0x00000004u);

   /* 每个错误位单独一遍，再一遍组合：都带完成位。 */
   St.Status = 0x00000011u;
   CHECK(venc_h264_finish_ext(&St, &T.Out, &Err) ==
         VENC_H264_FINISH_REJ_ERROR);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "status.reg") == 0);
   CHECK(Err.Bits == 0x00000010u);
   St.Status = 0x00000001u | 0x000003F0u;
   CHECK(venc_h264_finish_ext(&St, &T.Out, &Err) ==
         VENC_H264_FINISH_REJ_ERROR);
   CHECK(Err.Bits == 0x000003F0u);

   /* 长度：0x4000 为 0；超过容量一个字节；恰好等于容量通过。 */
   St.Status = 0x00000001u;
   St.StreamBytes = 0u;
   CHECK(venc_h264_finish_ext(&St, &T.Out, &Err) ==
         VENC_H264_FINISH_REJ_LENGTH_ZERO);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "status.length") == 0);
   CHECK(Err.Value == 0u);
   CHECK(Err.Limit == Cap);

   St.StreamBytes = Cap + 1u;
   CHECK(venc_h264_finish_ext(&St, &T.Out, &Err) ==
         VENC_H264_FINISH_REJ_LENGTH_MAX);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "status.length") == 0);
   CHECK(Err.Value == Cap + 1u);
   CHECK(Err.Limit == Cap);

   St.StreamBytes = Cap;
   CHECK(venc_h264_finish_ext(&St, &T.Out, &Err) == VENC_H264_FINISH_OK);
   CHECK(T.Out.FrameBytes == Cap);

   /* 0x402C 的溢出位：bit0 为 1。 */
   St.StreamBytes = 100u;
   St.WritePtr = 0x14000065u;
   CHECK(venc_h264_finish_ext(&St, &T.Out, &Err) ==
         VENC_H264_FINISH_REJ_OVERFLOW);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "status.writeptr") == 0);
   CHECK(Err.Value == 0x14000065u);

   /* 入参的指针为空。 */
   memset(&Err, 0xAA, sizeof(Err));
   CHECK(venc_h264_finish_ext(NULL, &T.Out, &Err) ==
         VENC_H264_FINISH_REJ_INPUT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "status") == 0);
   CHECK(venc_h264_finish_ext(&St, NULL, &Err) == VENC_H264_FINISH_REJ_INPUT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "out") == 0);

   /* Out 不是入口通过后的出参（两个模为 0）：按 INPUT 拒绝，不按 0 取模。 */
   memset(&Blank, 0, sizeof(Blank));
   CHECK(venc_h264_finish_ext(&St, &Blank, &Err) == VENC_H264_FINISH_REJ_INPUT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "out.max_frame_num") == 0);
   Blank.MaxFrameNum = 256u;
   CHECK(venc_h264_finish_ext(&St, &Blank, &Err) == VENC_H264_FINISH_REJ_INPUT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "out.max_poc_lsb") == 0);
}

/* ===================== 片头改写（POC 类型 2） ===================== */

/*
 * 八组片 NAL 的输入与期望：前六组取自参考实现（按 7.3.3 与 7.4.1 生成）。Ps 的公共字段是
 * PocType 2、DeblockPresent 1；长度位写"位宽"，即加 4 之后的值，各组在表里另给。
 */
static const uint8_t poc2_idr_cabac_src[] = {
   0x00, 0x00, 0x00, 0x01, 0x65, 0xB8, 0x02, 0x00, 0x07, 0xFF, 0x9C,
   0x00, 0x00, 0x05, 0x31, 0x00, 0x00, 0x03, 0x00, 0x7E, 0x80,
};

static const uint8_t poc2_idr_cabac_dst[] = {
   0x00, 0x00, 0x00, 0x01, 0x65, 0xB8, 0x02, 0x0F, 0xFF, 0x9C, 0x00,
   0x00, 0x05, 0x31, 0x00, 0x00, 0x03, 0x00, 0x7E, 0x80,
};

static const uint8_t poc2_p_cabac_src[] = {
   0x00, 0x00, 0x00, 0x01, 0x61, 0xE0, 0x20, 0x21, 0x22, 0x00, 0x00,
   0x03, 0x01, 0xE5, 0x40, 0x00, 0x00, 0x03, 0x02, 0xC0,
};

static const uint8_t poc2_p_cabac_dst[] = {
   0x00, 0x00, 0x00, 0x01, 0x61, 0xE0, 0x22, 0x45, 0x00, 0x00, 0x03,
   0x01, 0xE5, 0x40, 0x00, 0x00, 0x03, 0x02, 0xC0,
};

static const uint8_t poc2_p_cabac_nonref_src[] = {
   0x00, 0x00, 0x00, 0x01, 0x01, 0xD8, 0x10, 0x10, 0xFF, 0x11, 0x22,
   0x00, 0x00, 0x03, 0x03, 0x80,
};

static const uint8_t poc2_p_cabac_nonref_dst[] = {
   0x00, 0x00, 0x00, 0x01, 0x01, 0xD8, 0x11, 0xFF, 0x11, 0x22, 0x00,
   0x00, 0x03, 0x03, 0x80,
};

static const uint8_t poc2_p_cavlc_shift_src[] = {
   0x00, 0x00, 0x00, 0x01, 0x61, 0xEA, 0xA0, 0xDA, 0x28, 0x00, 0x00,
   0x0D, 0x60, 0x00, 0x00, 0x10, 0x00, 0x0B, 0xC0,
};

/* 位移之后新出现两个 00 00 0x，多两个防竞争字节：19 字节变 20 字节。 */
static const uint8_t poc2_p_cavlc_shift_dst[] = {
   0x00, 0x00, 0x00, 0x01, 0x61, 0xEA, 0x1B, 0x45, 0x00, 0x00, 0x03,
   0x01, 0xAC, 0x00, 0x00, 0x03, 0x02, 0x00, 0x01, 0x78,
};

static const uint8_t poc2_idr_cavlc_shift_src[] = {
   0x00, 0x00, 0x00, 0x01, 0x65, 0xB4, 0x04, 0x00, 0x11, 0x21, 0x6C,
   0x00, 0x00, 0x03, 0x00, 0x70, 0xA8,
};

static const uint8_t poc2_idr_cavlc_shift_dst[] = {
   0x00, 0x00, 0x00, 0x01, 0x65, 0xB4, 0x04, 0x04, 0x48, 0x5B, 0x00,
   0x00, 0x03, 0x00, 0x1C, 0x2A,
};

static const uint8_t poc2_p_cavlc_aligned_src[] = {
   0x00, 0x00, 0x00, 0x01, 0x61, 0xEE, 0x1C, 0x29, 0x80, 0x00, 0x06,
   0x0C,
};

/* 去掉的 8 位正好是一个整字节：12 字节变 11 字节。 */
static const uint8_t poc2_p_cavlc_aligned_dst[] = {
   0x00, 0x00, 0x00, 0x01, 0x61, 0xEE, 0x29, 0x80, 0x00, 0x06, 0x0C,
};

/* 非 IDR 的帧内帧（nal_unit_type 1、slice_type I）：片头没有 idr_pic_id，也没有 P 片的
 * 两个标志与 CABAC 的 cabac_init_idc；作参考时有 adaptive_ref_pic_marking_mode_flag。
 * 按 7.3.3 逐位写出、按 7.4.1 加防竞争字节，CABAC 一组作参考，CAVLC 一组不作参考。 */
static const uint8_t poc2_i_cabac_src[] = {
   0x00, 0x00, 0x00, 0x01, 0x61, 0xB8, 0x08, 0x08, 0x4F, 0x12, 0x00,
   0x00, 0x03, 0x03, 0xE5, 0x80,
};

static const uint8_t poc2_i_cabac_dst[] = {
   0x00, 0x00, 0x00, 0x01, 0x61, 0xB8, 0x08, 0x9F, 0x12, 0x00, 0x00,
   0x03, 0x03, 0xE5, 0x80,
};

static const uint8_t poc2_i_cavlc_nonref_src[] = {
   0x00, 0x00, 0x00, 0x01, 0x01, 0xB9, 0x99, 0xFB, 0x38, 0xC0,
};

static const uint8_t poc2_i_cavlc_nonref_dst[] = {
   0x00, 0x00, 0x00, 0x01, 0x01, 0xB9, 0xBF, 0x67, 0x18,
};

/* p-cabac 的 num_ref_idx_active_override_flag 置 1 再重新转义。 */
static const uint8_t poc2_p_cabac_override_src[] = {
   0x00, 0x00, 0x00, 0x01, 0x61, 0xE0, 0x20, 0x29, 0x22, 0x00, 0x00,
   0x03, 0x01, 0xE5, 0x40, 0x00, 0x00, 0x03, 0x02, 0xC0,
};

typedef struct POC2_CASE {
   const uint8_t *Src;
   uint32_t       SrcLen;
   const uint8_t *Dst;
   uint32_t       DstLen;
} POC2_CASE;

#define POC2_ARRAY(a) a, (uint32_t)sizeof(a)

static const POC2_CASE poc2_cases[] = {
   /* 帧号 8 位、POC 9 位、CABAC 的 IDR 片。 */
   { POC2_ARRAY(poc2_idr_cabac_src), POC2_ARRAY(poc2_idr_cabac_dst) },
   /* 帧号 8 位、POC 9 位、CABAC 的 P 片。 */
   { POC2_ARRAY(poc2_p_cabac_src), POC2_ARRAY(poc2_p_cabac_dst) },
   /* 同上，不作参考（nal_ref_idc 0）、PPS 编号 2。 */
   { POC2_ARRAY(poc2_p_cabac_nonref_src), POC2_ARRAY(poc2_p_cabac_nonref_dst) },
   /* 帧号 4 位、POC 5 位、CAVLC：位移之后多两个防竞争字节。 */
   { POC2_ARRAY(poc2_p_cavlc_shift_src), POC2_ARRAY(poc2_p_cavlc_shift_dst) },
   /* 帧号 4 位、POC 6 位、CAVLC 的 IDR 片。 */
   { POC2_ARRAY(poc2_idr_cavlc_shift_src), POC2_ARRAY(poc2_idr_cavlc_shift_dst) },
   /* 帧号 4 位、POC 8 位、CAVLC：去掉的位数正好是整字节。 */
   { POC2_ARRAY(poc2_p_cavlc_aligned_src), POC2_ARRAY(poc2_p_cavlc_aligned_dst) },
   /* 帧号 8 位、POC 9 位、CABAC 的非 IDR 帧内片（作参考）。 */
   { POC2_ARRAY(poc2_i_cabac_src), POC2_ARRAY(poc2_i_cabac_dst) },
   /* 帧号 4 位、POC 5 位、CAVLC 的非 IDR 帧内片（不作参考）。 */
   { POC2_ARRAY(poc2_i_cavlc_nonref_src), POC2_ARRAY(poc2_i_cavlc_nonref_dst) },
};

/* 各组的长度位与熵编码，与上面的数组一一对应。 */
typedef struct POC2_GROUP {
   uint32_t Log2Frame;
   uint32_t Log2Poc;
   uint32_t Entropy;
} POC2_GROUP;

static const POC2_GROUP poc2_groups[] = {
   /* 帧号位宽 8（4+4）、POC 位宽 9（5+4），CABAC。 */
   { 4u, 5u, 1u },
   { 4u, 5u, 1u },
   { 4u, 5u, 1u },
   /* 帧号位宽 4、POC 位宽 5，CAVLC。 */
   { 0u, 1u, 0u },
   /* 帧号位宽 4、POC 位宽 6，CAVLC。 */
   { 0u, 2u, 0u },
   /* 帧号位宽 4、POC 位宽 8，CAVLC。 */
   { 0u, 4u, 0u },
   /* 非 IDR 的帧内片两组：CABAC 帧号 8、POC 9；CAVLC 帧号 4、POC 5。 */
   { 4u, 5u, 1u },
   { 0u, 1u, 0u },
};

/* 片头改写的参数集：POC 类型 2、去块参数存在，其余字段本层不用。 */
static void
poc2_ps_default (VENC_H264_PS *Ps)
{
   memset(Ps, 0, sizeof(*Ps));
   Ps->Profile = VENC_H264_PROFILE_HIGH;
   Ps->PocType = 2u;
   Ps->Log2MaxFrameNumMinus4 = 4u;
   Ps->Log2MaxPocLsbMinus4 = 5u;
   Ps->EntropyMode = 1u;
   Ps->DeblockPresent = 1u;
   Ps->PpsId = 0u;
}

/* 八组输入的改写与逐字节比较；不一致时打印第一处不同的偏移与两个字节。 */
static void
test_poc2_cases (void)
{
   VENC_H264_PS Ps;
   VENC_H264_POC2_ERROR Err;
   uint8_t Dst[64];
   uint32_t DstLen;
   size_t I;

   for (I = 0; I < sizeof(poc2_cases) / sizeof(poc2_cases[0]); I++) {
      const POC2_CASE *C = &poc2_cases[I];
      const POC2_GROUP *G = &poc2_groups[I];
      uint32_t J;
      int Same = 1;

      poc2_ps_default(&Ps);
      Ps.Log2MaxFrameNumMinus4 = G->Log2Frame;
      Ps.Log2MaxPocLsbMinus4 = G->Log2Poc;
      Ps.EntropyMode = G->Entropy;

      memset(Dst, 0xAA, sizeof(Dst));
      CHECK(venc_h264_slice_poc2(&Ps, C->Src, C->SrcLen, Dst, sizeof(Dst),
                                &DstLen, NULL, &Err) == VENC_H264_POC2_OK);
      CHECK(DstLen == C->DstLen);
      for (J = 0; J < C->DstLen && J < DstLen; J++) {
         if (Dst[J] != C->Dst[J]) {
            printf("FAIL poc2 case %u: byte %u is 0x%02X, want 0x%02X\n",
                   (uint32_t)I, J, Dst[J], C->Dst[J]);
            Same = 0;
         }
      }
      CHECK(Same);
   }
}

/* 每个原因码各一例；判定次序取表里的次序。 */
static void
test_poc2_rejects (void)
{
   VENC_H264_PS Ps;
   VENC_H264_POC2_ERROR Err;
   uint8_t Dst[64];
   uint8_t Bad[64];
   uint32_t DstLen;
   uint32_t Len;

   poc2_ps_default(&Ps);

   /* POC 类型 0：本层只改写 POC 类型 2。 */
   Ps.PocType = 0u;
   CHECK(venc_h264_slice_poc2(&Ps, poc2_idr_cabac_src,
                             (uint32_t)sizeof(poc2_idr_cabac_src), Dst,
                             sizeof(Dst), &DstLen, NULL, &Err) ==
         VENC_H264_POC2_REJ_POC_TYPE);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "ps.poc_type") == 0);
   CHECK(Err.Value == 0u);
   CHECK(DstLen == 0u);
   Ps.PocType = 2u;

   /* 容量：p-cavlc-shift 要 20 字节，给 19 时按 BUFFER 拒绝并报出 20。它的字段是
    * 帧号位宽 4、POC 位宽 5、CAVLC。 */
   Ps.Log2MaxFrameNumMinus4 = 0u;
   Ps.Log2MaxPocLsbMinus4 = 1u;
   Ps.EntropyMode = 0u;
   CHECK(venc_h264_slice_poc2(&Ps, poc2_p_cavlc_shift_src,
                             (uint32_t)sizeof(poc2_p_cavlc_shift_src), Dst,
                             19u, &DstLen, NULL, &Err) ==
         VENC_H264_POC2_REJ_BUFFER);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "dst_cap") == 0);
   CHECK(Err.Value == 20u);
   CHECK(DstLen == 0u);

   /* 回到 CABAC 的一组字段：后面几例的片 NAL 按帧号位宽 8、POC 位宽 9 写。 */
   Ps.Log2MaxFrameNumMinus4 = 4u;
   Ps.Log2MaxPocLsbMinus4 = 5u;
   Ps.EntropyMode = 1u;

   /* 起始码：只有三字节的起始码 00 00 01，第 4 字节起照原 NAL；库按四字节判，
    * 在开头就报，位置 0。 */
   Len = (uint32_t)sizeof(poc2_idr_cabac_src) - 4u;
   memcpy(&Bad[3], &poc2_idr_cabac_src[4], Len);
   Bad[0] = 0x00;
   Bad[1] = 0x00;
   Bad[2] = 0x01;
   CHECK(venc_h264_slice_poc2(&Ps, Bad, Len + 3u, Dst, sizeof(Dst), &DstLen,
                             NULL, &Err) == VENC_H264_POC2_REJ_START_CODE);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "start_code") == 0);
   CHECK(Err.Value == 0u);

   /* 输入里再接一个 00 00 00 01 61：片 NAL 之后又出现起始码，报它出现的位置。 */
   Len = (uint32_t)sizeof(poc2_p_cavlc_aligned_src);
   memcpy(Bad, poc2_p_cavlc_aligned_src, Len);
   Bad[Len + 0u] = 0x00;
   Bad[Len + 1u] = 0x00;
   Bad[Len + 2u] = 0x00;
   Bad[Len + 3u] = 0x01;
   Bad[Len + 4u] = 0x61;
   CHECK(venc_h264_slice_poc2(&Ps, Bad, Len + 5u, Dst, sizeof(Dst), &DstLen,
                             NULL, &Err) == VENC_H264_POC2_REJ_START_CODE);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "start_code") == 0);
   CHECK(Err.Value == Len + 1u);

   /* NAL 头：类型 6；类型 5 而 nal_ref_idc 0。 */
   memcpy(Bad, poc2_p_cabac_src, sizeof(poc2_p_cabac_src));
   Bad[4] = 0x66;
   CHECK(venc_h264_slice_poc2(&Ps, Bad, (uint32_t)sizeof(poc2_p_cabac_src),
                             Dst, sizeof(Dst), &DstLen, NULL, &Err) ==
         VENC_H264_POC2_REJ_NAL);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "nal_unit_type") == 0);
   CHECK(Err.Value == 6u);

   memcpy(Bad, poc2_idr_cabac_src, sizeof(poc2_idr_cabac_src));
   Bad[4] = 0x05;
   CHECK(venc_h264_slice_poc2(&Ps, Bad, (uint32_t)sizeof(poc2_idr_cabac_src),
                             Dst, sizeof(Dst), &DstLen, NULL, &Err) ==
         VENC_H264_POC2_REJ_NAL);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "nal_ref_idc") == 0);
   CHECK(Err.Value == 0u);

   /* 头字节在（5 字节）就先判 NAL，不先报片头读不完：原因码的次序是 NAL 在
    * TRUNCATED 之前。 */
   Bad[0] = 0x00;
   Bad[1] = 0x00;
   Bad[2] = 0x00;
   Bad[3] = 0x01;
   Bad[4] = 0x66;
   CHECK(venc_h264_slice_poc2(&Ps, Bad, 5u, Dst, sizeof(Dst), &DstLen,
                             NULL, &Err) == VENC_H264_POC2_REJ_NAL);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "nal_unit_type") == 0);
   CHECK(Err.Value == 6u);

   /* 连 NAL 头字节都没有（4 字节）：这时才报片头读不完，Value 是 SrcLen。 */
   CHECK(venc_h264_slice_poc2(&Ps, Bad, 4u, Dst, sizeof(Dst), &DstLen,
                             NULL, &Err) == VENC_H264_POC2_REJ_TRUNCATED);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "nal_unit_type") == 0);
   CHECK(Err.Value == 4u);

   /* 截到前 7 字节：片头没读完就到了末尾，Value 是已读的位数（NAL 头之后 16 位）。 */
   CHECK(venc_h264_slice_poc2(&Ps, poc2_idr_cabac_src, 7u, Dst, sizeof(Dst),
                             &DstLen, NULL, &Err) ==
         VENC_H264_POC2_REJ_TRUNCATED);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "pic_order_cnt_lsb") == 0);
   CHECK(Err.Value == 16u);

   /* num_ref_idx_active_override_flag 为 1：本库不编多参考。 */
   CHECK(venc_h264_slice_poc2(&Ps, poc2_p_cabac_override_src,
                             (uint32_t)sizeof(poc2_p_cabac_override_src), Dst,
                             sizeof(Dst), &DstLen, NULL, &Err) ==
         VENC_H264_POC2_REJ_FIELD);
   CHECK(Err.Field != NULL &&
         strcmp(Err.Field, "num_ref_idx_active_override_flag") == 0);
   CHECK(Err.Value == 1u);

   /* Src 与 Dst 是同一块：按 INPUT 拒绝（改写可能变长）。 */
   memcpy(Bad, poc2_p_cabac_src, sizeof(poc2_p_cabac_src));
   CHECK(venc_h264_slice_poc2(&Ps, Bad, (uint32_t)sizeof(poc2_p_cabac_src),
                             Bad, (uint32_t)sizeof(poc2_p_cabac_src),
                             &DstLen, NULL, &Err) == VENC_H264_POC2_REJ_INPUT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "src") == 0);
   CHECK(Err.Value == (uint32_t)sizeof(poc2_p_cabac_src));

   /* 入参的指针为空：Value 是 0（空指针没有可报的取值）。 */
   CHECK(venc_h264_slice_poc2(NULL, poc2_p_cabac_src,
                              (uint32_t)sizeof(poc2_p_cabac_src), Dst,
                              sizeof(Dst), &DstLen, NULL, &Err) ==
         VENC_H264_POC2_REJ_INPUT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "ps") == 0);
   CHECK(Err.Value == 0u);
   CHECK(venc_h264_slice_poc2(&Ps, NULL, 0u, Dst, sizeof(Dst), &DstLen,
                             NULL, &Err) == VENC_H264_POC2_REJ_INPUT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "src") == 0);
   CHECK(Err.Value == 0u);
   CHECK(venc_h264_slice_poc2(&Ps, poc2_p_cabac_src,
                              (uint32_t)sizeof(poc2_p_cabac_src), NULL,
                              sizeof(Dst), &DstLen, NULL, &Err) ==
         VENC_H264_POC2_REJ_INPUT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "dst") == 0);
   CHECK(Err.Value == 0u);
   CHECK(venc_h264_slice_poc2(&Ps, poc2_p_cabac_src,
                              (uint32_t)sizeof(poc2_p_cabac_src), Dst,
                              sizeof(Dst), NULL, NULL, &Err) ==
         VENC_H264_POC2_REJ_INPUT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "dst_len") == 0);
   CHECK(Err.Value == 0u);

   /* 判定的次序：PocType 与起始码同时不合规时报 POC 类型（先判）。 */
   Ps.PocType = 1u;
   CHECK(venc_h264_slice_poc2(&Ps, Bad, 3u, Dst, sizeof(Dst), &DstLen,
                             NULL, &Err) == VENC_H264_POC2_REJ_POC_TYPE);
   Ps.PocType = 2u;

   /* 原因码的短名。 */
   CHECK(strcmp(venc_h264_poc2_reason_name(VENC_H264_POC2_OK), "?") == 0);
   CHECK(strcmp(venc_h264_poc2_reason_name(VENC_H264_POC2_REJ_INPUT),
                "INPUT") == 0);
   CHECK(strcmp(venc_h264_poc2_reason_name(VENC_H264_POC2_REJ_POC_TYPE),
                "POC_TYPE") == 0);
   CHECK(strcmp(venc_h264_poc2_reason_name(VENC_H264_POC2_REJ_START_CODE),
                "START_CODE") == 0);
   CHECK(strcmp(venc_h264_poc2_reason_name(VENC_H264_POC2_REJ_NAL), "NAL") == 0);
   CHECK(strcmp(venc_h264_poc2_reason_name(VENC_H264_POC2_REJ_TRUNCATED),
                "TRUNCATED") == 0);
   CHECK(strcmp(venc_h264_poc2_reason_name(VENC_H264_POC2_REJ_FIELD),
                "FIELD") == 0);
   CHECK(strcmp(venc_h264_poc2_reason_name(VENC_H264_POC2_REJ_BUFFER),
                "BUFFER") == 0);
   CHECK(strcmp(venc_h264_poc2_reason_name(VENC_H264_POC2_REJ_REFMARK),
                "REFMARK") == 0);
   CHECK(strcmp(venc_h264_poc2_reason_name(VENC_H264_POC2_REJ_TOTAL), "?") == 0);
}

/*
 * 独立于改写器的片 NAL 构造器（按 H.264 7.3.3 语法写出 POC0 或 POC2 片 NAL），
 * 用来构造带参考列表修改与 MMCO 的测试输入与逐字节期望输出。
 */
static uint32_t
poc2_build_test_slice (const VENC_H264_PS *Ps, uint32_t NalRefIdc,
                       uint32_t NalType, uint32_t SliceType, uint32_t FrameNum,
                       uint32_t IdrPicId, uint32_t PocLsb, int IncludePocLsb,
                       const VENC_H264_REFMARK *Rm, int BadIdc, int BadMmco,
                       const uint8_t *Payload, uint32_t PayloadBytes,
                       uint8_t *Out, uint32_t Cap)
{
   VENC_BITS B;
   uint32_t I;

   venc_bits_init(&B, Out, Cap);
   venc_bits_start_nal(&B);
   venc_bits_put_bits(&B, (NalRefIdc << 5) | NalType, 8u);
   venc_bits_put_ue(&B, 0u);                /* first_mb_in_slice */
   venc_bits_put_ue(&B, SliceType);         /* slice_type */
   venc_bits_put_ue(&B, Ps->PpsId);         /* pic_parameter_set_id */
   venc_bits_put_bits(&B, FrameNum, Ps->Log2MaxFrameNumMinus4 + 4u);
   if (NalType == 5u)
      venc_bits_put_ue(&B, IdrPicId);
   if (IncludePocLsb)
      venc_bits_put_bits(&B, PocLsb, Ps->Log2MaxPocLsbMinus4 + 4u);
   if (SliceType == 0u || SliceType == 5u) {
      venc_bits_put_bits(&B, 0u, 1u);       /* num_ref_idx_active_override_flag */
      if (BadIdc >= 0) {
         venc_bits_put_bits(&B, 1u, 1u);
         venc_bits_put_ue(&B, (uint32_t)BadIdc);
         venc_bits_put_ue(&B, 3u);
      } else if (Rm != NULL && Rm->L0Mod.Flag != 0u) {
         venc_bits_put_bits(&B, 1u, 1u);
         venc_bits_put_ue(&B, Rm->L0Mod.Idc);
         venc_bits_put_ue(&B, Rm->L0Mod.Num);
         venc_bits_put_ue(&B, 3u);
      } else {
         venc_bits_put_bits(&B, 0u, 1u);
      }
   }
   if (NalRefIdc != 0u) {
      if (NalType == 5u) {
         venc_bits_put_bits(&B, Rm != NULL ? Rm->NoOutputOfPriorPics : 0u, 1u);
         venc_bits_put_bits(&B, Rm != NULL ? Rm->LongTermReferenceFlag : 0u, 1u);
      } else if (BadMmco >= 0) {
         venc_bits_put_bits(&B, 1u, 1u);
         venc_bits_put_ue(&B, (uint32_t)BadMmco);
         venc_bits_put_ue(&B, 0u);
      } else if (Rm != NULL && Rm->Adaptive != 0u) {
         venc_bits_put_bits(&B, 1u, 1u);
         for (I = 0u; I < Rm->MmcoCount; I++) {
            uint32_t Op = Rm->Mmco[I].Op;

            venc_bits_put_ue(&B, Op);
            if (Op == 1u || Op == 2u || Op == 4u || Op == 6u) {
               venc_bits_put_ue(&B, Rm->Mmco[I].Param);
            } else if (Op == 3u) {
               venc_bits_put_ue(&B, Rm->Mmco[I].Param);
               venc_bits_put_ue(&B, Rm->Mmco[I].LtIdx);
            }
         }
         venc_bits_put_ue(&B, 0u);
      } else {
         venc_bits_put_bits(&B, 0u, 1u);
      }
   }
   if (Ps->EntropyMode != 0u && (SliceType == 0u || SliceType == 5u))
      venc_bits_put_ue(&B, 0u);             /* cabac_init_idc */
   venc_bits_put_se(&B, 0);                 /* slice_qp_delta */
   if (Ps->DeblockPresent != 0u) {
      venc_bits_put_ue(&B, 0u);             /* disable_deblocking_filter_idc */
      venc_bits_put_se(&B, 0);              /* slice_alpha_c0_offset_div2 */
      venc_bits_put_se(&B, 0);              /* slice_beta_offset_div2 */
   }
   if (Ps->EntropyMode != 0u) {
      while (B.AccBits != 0u)
         venc_bits_put_bits(&B, 1u, 1u);    /* cabac_alignment_one_bit */
   }
   for (I = 0u; I < PayloadBytes; I++)
      venc_bits_put_bits(&B, Payload[I], 8u);
   venc_bits_rbsp_trailing(&B);
   CHECK(venc_bits_ok(&B) == 1);
   return (uint32_t)venc_bits_len(&B);
}

/*
 * POC 2 改写器的参考列表修改与 MMCO 转写、比对与拒绝路径：
 * - L1T1 P（CABAC 与 CAVLC 位移）、L1T2 T1 非参考 P、IDR long_term_reference_flag=1、
 *   3 条 MMCO [2:1,4:2,6:1]、MMCO 3 + MMCO 5 + MMCO 1、短期 L0 修改 idc=0；
 * - Want 与硬件片头逐项相符时通过、输出与独立构造器逐字节相同；
 * - Want 各项不符时返回 REJ_REFMARK 且 Err.{Field, Expected, Value} 准确；
 * - 硬件码流语法非法（idc=4、mmco=7）时返回 REJ_FIELD。
 */
static void
test_poc2_refmark (void)
{
   static const uint8_t Payload[] = { 0x12u, 0x00u, 0x00u, 0x01u, 0xABu, 0x55u };
   VENC_H264_PS Ps;
   VENC_H264_REFMARK Rm, BadWant;
   VENC_H264_POC2_ERROR Err;
   uint8_t Src[128], Expect[128], Dst[128];
   uint32_t SrcLen, ExpLen, DstLen;

   /* 1. L1T1 P（CABAC）：L0 mod {idc=2, num=0} + MMCO [4:1, 6:0]。 */
   poc2_ps_default(&Ps);
   memset(&Rm, 0, sizeof(Rm));
   Rm.L0Mod.Flag = 1u;
   Rm.L0Mod.Idc = 2u;
   Rm.L0Mod.Num = 0u;
   Rm.Adaptive = 1u;
   Rm.MmcoCount = 2u;
   Rm.Mmco[0].Op = 4u; Rm.Mmco[0].Param = 1u;
   Rm.Mmco[1].Op = 6u; Rm.Mmco[1].Param = 0u;
   SrcLen = poc2_build_test_slice(&Ps, 3u, 1u, 0u, 1u, 0u, 2u, 1, &Rm, -1, -1,
                                  Payload, sizeof(Payload), Src, sizeof(Src));
   ExpLen = poc2_build_test_slice(&Ps, 3u, 1u, 0u, 1u, 0u, 2u, 0, &Rm, -1, -1,
                                  Payload, sizeof(Payload), Expect, sizeof(Expect));
   CHECK(venc_h264_slice_poc2(&Ps, Src, SrcLen, Dst, sizeof(Dst), &DstLen,
                              &Rm, &Err) == VENC_H264_POC2_OK);
   CHECK(DstLen == ExpLen && memcmp(Dst, Expect, ExpLen) == 0);

   /* 逐项破坏 Want，核 REJ_REFMARK 的 Field、Expected、Value。 */
   BadWant = Rm;
   BadWant.L0Mod.Flag = 0u;
   CHECK(venc_h264_slice_poc2(&Ps, Src, SrcLen, Dst, sizeof(Dst), &DstLen,
                              &BadWant, &Err) == VENC_H264_POC2_REJ_REFMARK);
   CHECK(strcmp(Err.Field, "ref_pic_list_modification_flag_l0") == 0 &&
         Err.Expected == 0u && Err.Value == 1u);

   BadWant = Rm;
   BadWant.L0Mod.Idc = 0u;
   CHECK(venc_h264_slice_poc2(&Ps, Src, SrcLen, Dst, sizeof(Dst), &DstLen,
                              &BadWant, &Err) == VENC_H264_POC2_REJ_REFMARK);
   CHECK(strcmp(Err.Field, "modification_of_pic_nums_idc") == 0 &&
         Err.Expected == 0u && Err.Value == 2u);

   BadWant = Rm;
   BadWant.L0Mod.Num = 1u;
   CHECK(venc_h264_slice_poc2(&Ps, Src, SrcLen, Dst, sizeof(Dst), &DstLen,
                              &BadWant, &Err) == VENC_H264_POC2_REJ_REFMARK);
   CHECK(strcmp(Err.Field, "long_term_pic_num") == 0 &&
         Err.Expected == 1u && Err.Value == 0u);

   BadWant = Rm;
   BadWant.Adaptive = 0u;
   BadWant.MmcoCount = 0u;
   CHECK(venc_h264_slice_poc2(&Ps, Src, SrcLen, Dst, sizeof(Dst), &DstLen,
                              &BadWant, &Err) == VENC_H264_POC2_REJ_REFMARK);
   CHECK(strcmp(Err.Field, "adaptive_ref_pic_marking_mode_flag") == 0 &&
         Err.Expected == 0u && Err.Value == 1u);

   BadWant = Rm;
   BadWant.MmcoCount = 1u;
   CHECK(venc_h264_slice_poc2(&Ps, Src, SrcLen, Dst, sizeof(Dst), &DstLen,
                              &BadWant, &Err) == VENC_H264_POC2_REJ_REFMARK);
   CHECK(strcmp(Err.Field, "mmco.count") == 0 &&
         Err.Expected == 1u && Err.Value == 2u);

   BadWant = Rm;
   BadWant.Mmco[1].Op = 2u;
   CHECK(venc_h264_slice_poc2(&Ps, Src, SrcLen, Dst, sizeof(Dst), &DstLen,
                              &BadWant, &Err) == VENC_H264_POC2_REJ_REFMARK);
   CHECK(strcmp(Err.Field, "mmco[1].op") == 0 &&
         Err.Expected == 2u && Err.Value == 6u);

   BadWant = Rm;
   BadWant.Mmco[0].Param = 2u;
   CHECK(venc_h264_slice_poc2(&Ps, Src, SrcLen, Dst, sizeof(Dst), &DstLen,
                              &BadWant, &Err) == VENC_H264_POC2_REJ_REFMARK);
   CHECK(strcmp(Err.Field, "mmco[0].param") == 0 &&
         Err.Expected == 2u && Err.Value == 1u);

   /* 2. L1T1 P（CAVLC 非字节对齐位移）：含 00 00 01 防竞争字节重转义。 */
   Ps.EntropyMode = 0u;
   Ps.Log2MaxFrameNumMinus4 = 0u;
   Ps.Log2MaxPocLsbMinus4 = 1u;
   SrcLen = poc2_build_test_slice(&Ps, 3u, 1u, 0u, 3u, 0u, 6u, 1, &Rm, -1, -1,
                                  Payload, sizeof(Payload), Src, sizeof(Src));
   ExpLen = poc2_build_test_slice(&Ps, 3u, 1u, 0u, 3u, 0u, 6u, 0, &Rm, -1, -1,
                                  Payload, sizeof(Payload), Expect, sizeof(Expect));
   CHECK(venc_h264_slice_poc2(&Ps, Src, SrcLen, Dst, sizeof(Dst), &DstLen,
                              &Rm, &Err) == VENC_H264_POC2_OK);
   CHECK(DstLen == ExpLen && memcmp(Dst, Expect, ExpLen) == 0);

   /* 3. L1T2 T1 非参考 P（nal_ref_idc=0）：带 L0 修改、无 dec_ref_pic_marking。 */
   poc2_ps_default(&Ps);
   memset(&Rm, 0, sizeof(Rm));
   Rm.L0Mod.Flag = 1u;
   Rm.L0Mod.Idc = 2u;
   Rm.L0Mod.Num = 0u;
   SrcLen = poc2_build_test_slice(&Ps, 0u, 1u, 0u, 2u, 0u, 4u, 1, &Rm, -1, -1,
                                  Payload, sizeof(Payload), Src, sizeof(Src));
   ExpLen = poc2_build_test_slice(&Ps, 0u, 1u, 0u, 2u, 0u, 4u, 0, &Rm, -1, -1,
                                  Payload, sizeof(Payload), Expect, sizeof(Expect));
   CHECK(venc_h264_slice_poc2(&Ps, Src, SrcLen, Dst, sizeof(Dst), &DstLen,
                              &Rm, &Err) == VENC_H264_POC2_OK);
   CHECK(DstLen == ExpLen && memcmp(Dst, Expect, ExpLen) == 0);

   /* 4. IDR（long_term_reference_flag=1）及不符拒绝。 */
   memset(&Rm, 0, sizeof(Rm));
   Rm.LongTermReferenceFlag = 1u;
   SrcLen = poc2_build_test_slice(&Ps, 3u, 5u, 2u, 0u, 1u, 0u, 1, &Rm, -1, -1,
                                  Payload, sizeof(Payload), Src, sizeof(Src));
   ExpLen = poc2_build_test_slice(&Ps, 3u, 5u, 2u, 0u, 1u, 0u, 0, &Rm, -1, -1,
                                  Payload, sizeof(Payload), Expect, sizeof(Expect));
   CHECK(venc_h264_slice_poc2(&Ps, Src, SrcLen, Dst, sizeof(Dst), &DstLen,
                              &Rm, &Err) == VENC_H264_POC2_OK);
   CHECK(DstLen == ExpLen && memcmp(Dst, Expect, ExpLen) == 0);
   BadWant = Rm;
   BadWant.LongTermReferenceFlag = 0u;
   CHECK(venc_h264_slice_poc2(&Ps, Src, SrcLen, Dst, sizeof(Dst), &DstLen,
                              &BadWant, &Err) == VENC_H264_POC2_REJ_REFMARK);
   CHECK(strcmp(Err.Field, "long_term_reference_flag") == 0 &&
         Err.Expected == 0u && Err.Value == 1u);

   /* 5. 3 条 MMCO [2:1, 4:2, 6:1] + MMCO 3（含 long_term_frame_idx）与 MMCO 5。 */
   memset(&Rm, 0, sizeof(Rm));
   Rm.L0Mod.Flag = 1u;
   Rm.L0Mod.Idc = 0u;
   Rm.L0Mod.Num = 2u;
   Rm.Adaptive = 1u;
   Rm.MmcoCount = 3u;
   Rm.Mmco[0].Op = 3u; Rm.Mmco[0].Param = 1u; Rm.Mmco[0].LtIdx = 2u;
   Rm.Mmco[1].Op = 5u; Rm.Mmco[1].Param = 0u;
   Rm.Mmco[2].Op = 1u; Rm.Mmco[2].Param = 3u;
   SrcLen = poc2_build_test_slice(&Ps, 3u, 1u, 0u, 5u, 0u, 10u, 1, &Rm, -1, -1,
                                  Payload, sizeof(Payload), Src, sizeof(Src));
   ExpLen = poc2_build_test_slice(&Ps, 3u, 1u, 0u, 5u, 0u, 10u, 0, &Rm, -1, -1,
                                  Payload, sizeof(Payload), Expect, sizeof(Expect));
   CHECK(venc_h264_slice_poc2(&Ps, Src, SrcLen, Dst, sizeof(Dst), &DstLen,
                              &Rm, &Err) == VENC_H264_POC2_OK);
   CHECK(DstLen == ExpLen && memcmp(Dst, Expect, ExpLen) == 0);
   BadWant = Rm;
   BadWant.Mmco[0].LtIdx = 3u;
   CHECK(venc_h264_slice_poc2(&Ps, Src, SrcLen, Dst, sizeof(Dst), &DstLen,
                              &BadWant, &Err) == VENC_H264_POC2_REJ_REFMARK);
   CHECK(strcmp(Err.Field, "mmco[0].long_term_frame_idx") == 0 &&
         Err.Expected == 3u && Err.Value == 2u);

   /* 6. 非法语法：idc=4 与 mmco=7 均按 REJ_FIELD 拒绝。 */
   SrcLen = poc2_build_test_slice(&Ps, 3u, 1u, 0u, 1u, 0u, 2u, 1, NULL, 4, -1,
                                  Payload, sizeof(Payload), Src, sizeof(Src));
   CHECK(venc_h264_slice_poc2(&Ps, Src, SrcLen, Dst, sizeof(Dst), &DstLen,
                              NULL, &Err) == VENC_H264_POC2_REJ_FIELD);
   CHECK(strcmp(Err.Field, "modification_of_pic_nums_idc") == 0 &&
         Err.Value == 4u);

   SrcLen = poc2_build_test_slice(&Ps, 3u, 1u, 0u, 1u, 0u, 2u, 1, NULL, -1, 7,
                                  Payload, sizeof(Payload), Src, sizeof(Src));
   CHECK(venc_h264_slice_poc2(&Ps, Src, SrcLen, Dst, sizeof(Dst), &DstLen,
                              NULL, &Err) == VENC_H264_POC2_REJ_FIELD);
   CHECK(strcmp(Err.Field, "memory_management_control_operation") == 0 &&
         Err.Value == 7u);
}

/* ===================== HEVC 外部参数集入口 ===================== */

/*
 * HEVC 一侧的用例与 H.264 一侧同构：三组字段各核一次 0x3B4 与 0x3B8（期望值取自
 * 另写的参考实现，它按 vepu580_regs.h 的位域重算寄存器），编码宽高的三例，三帧的
 * 片头、参考集与两个语法寄存器，POC 按时宽取低位，参考帧 POC 的两例拒绝；参数集的
 * 每个原因码一例（硬件固定的九项逐个改一遍）与判定次序；同一帧两条路径（自写参数集
 * 与外部参数集）的写表逐条比较；结果判定照 venc_h265_finish 的同一组用例过一遍，
 * 并核它不推进任何状态。全部在进程内运行，不访问硬件。
 */

/* 一帧写表通过时的条数与地址条数（HEVC 的可写偏移 1419 个，用到的地址 15 条）。 */
#define HEXT_ENTRIES     1419u
#define HEXT_ADDRESSES   15u

/* 一帧的公共地址：与 H.264 的用例错开，都在预留区 [0x200000, 0x10200000) 之外。 */
#define HEXT_RESV_START  0x00200000ull
#define HEXT_RESV_SIZE   0x10000000ull
#define HEXT_SRC_LUMA    0x10200000u
#define HEXT_RECN_W      0x11000000u
#define HEXT_RECN_R      0x12000000u
#define HEXT_THUMB_W     0x13000000u
#define HEXT_THUMB_R     0x13800000u
#define HEXT_CMV_W       0x14000000u
#define HEXT_CMV_R       0x14100000u
#define HEXT_STREAM      0x15000000u

/* 片头、参考集与码流地址条目的偏移。 */
#define HEXT_REG_SYN           0x0300u
#define HEXT_REG_NAL           0x03B0u
#define HEXT_REG_SPS           0x03B4u
#define HEXT_REG_PPS           0x03B8u
#define HEXT_REG_SLICE         0x03BCu
#define HEXT_REG_SLICE_ID      0x03C0u
#define HEXT_REG_SLICE_POC     0x03C4u
#define HEXT_REG_REF_SET1      0x03CCu
#define HEXT_REG_REF_SET2      0x03D0u
#define HEXT_REG_STREAM_BOTTOM 0x02B4u
#define HEXT_REG_STREAM_READ   0x02B8u

/* 片头里用到的字段：0x300 的当前帧作参考位（bit2）、0x3BC 的 PPS 号（bit25 起
 * 六位）、0x3C0 的片级色度 QP 偏移（bit11 起五位）与跨片环路滤波（bit8）。 */
#define HEXT_SYN_CUR_REF_SHIFT  2u
#define HEXT_SYN_CUR_REF_MASK   0x00000001u
#define HEXT_SLICE_PPS_ID_SHIFT 25u
#define HEXT_SLICE_PPS_ID_MASK  0x0000003Fu
#define HEXT_SLICE_CB_QP_SHIFT  11u
#define HEXT_SLICE_CB_QP_MASK   0x0000001Fu
#define HEXT_SLICE_LF_SHIFT     8u
#define HEXT_SLICE_LF_MASK      0x00000001u

/* 参数集的三组字段：SAO、POC 位宽减 4 与跨片滤波按组给，其余固定（片级色度 QP
 * 偏移 1、参考表修改 0、强帧内平滑 0），两个寄存器的期望取自参考实现。 */
typedef struct HEXT_GROUP {
   const char  *Name;
   uint32_t     Sao;          /* sample_adaptive_offset_enabled_flag */
   uint32_t     Log2Poc;      /* log2_max_pic_order_cnt_lsb_minus4 */
   uint32_t     LfAcross;     /* pps_loop_filter_across_slices_enabled_flag */
   uint32_t     Sps;          /* 0x3B4 */
   uint32_t     Pps;          /* 0x3B8 */
} HEXT_GROUP;

static const HEXT_GROUP hext_groups[] = {
   { "ext-mf-sao",     1u,  4u, 1u, 0x00040001u, 0x0020ED40u },
   { "ext-nosao-nolf", 0u, 12u, 0u, 0x000C0000u, 0x00206D40u },
   { "ext-sao-poc8",   1u,  8u, 1u, 0x00080001u, 0x0020ED40u },
};

#define HEXT_GROUP_COUNT (sizeof(hext_groups) / sizeof(hext_groups[0]))

/*
 * 外部参数集的公共字段：硬件固定的九项取库的规定值（两个 CU 与两个 TU 的尺寸、
 * 变换层次深度、长期参考、变换跳过、受限帧内预测）与 AMP 0，其余按组改。编码宽高由
 * hext_group 按尺寸填。
 */
static void
hext_default (VENC_H265_EXT_PS *Ext)
{
   memset(Ext, 0, sizeof(*Ext));
   Ext->Profile = VENC_H265_PROFILE_MAIN;
   Ext->Log2MaxPocLsbMinus4 = VENC_H265_LOG2_MAX_POC_LSB_MINUS4;
   Ext->SaoEnabled = 1u;
   Ext->LoopFilterAcrossSlices = 0u;
   Ext->SliceChromaQpOffsetsPresent = 0u;
   Ext->ListsModificationPresent = 1u;
   Ext->StrongIntraSmoothing = 1u;
   Ext->Log2MinCbMinus3 = 0u;
   Ext->Log2DiffMaxMinCb = 3u;
   Ext->Log2MinTbMinus2 = 0u;
   Ext->Log2DiffMaxMinTb = 3u;
   Ext->MaxTrDepthInter = VENC_H265_MAX_TR_DEPTH;
   Ext->MaxTrDepthIntra = VENC_H265_MAX_TR_DEPTH;
   Ext->AmpEnabled = 0u;
   Ext->LongTermRefsPresent = 0u;
   Ext->TransformSkip = 0u;
   Ext->ConstrainedIntraPred = 0u;
   Ext->PpsId = 0u;
}

/* 一组的字段：库按 8 对齐的编码宽高、组里的三项与固定为 1、0、0 的三项。 */
static void
hext_group (const HEXT_GROUP *G, uint32_t Width, uint32_t Height,
            VENC_H265_EXT_PS *Ext)
{
   hext_default(Ext);
   Ext->CodedWidth = (Width + VENC_H265_MIN_CB_SIZE - 1u) /
                     VENC_H265_MIN_CB_SIZE * VENC_H265_MIN_CB_SIZE;
   Ext->CodedHeight = (Height + VENC_H265_MIN_CB_SIZE - 1u) /
                      VENC_H265_MIN_CB_SIZE * VENC_H265_MIN_CB_SIZE;
   Ext->Log2MaxPocLsbMinus4 = G->Log2Poc;
   Ext->SaoEnabled = G->Sao;
   Ext->LoopFilterAcrossSlices = G->LfAcross;
   Ext->SliceChromaQpOffsetsPresent = 1u;
   Ext->ListsModificationPresent = 0u;
   Ext->StrongIntraSmoothing = 0u;
}

/* 期望参数集按给定原因码拒绝：码、字段名、取值与全 0 的出参。 */
static void
expect_hext_reject (const VENC_H265_EXT_PS *Ext, uint32_t Width,
                    uint32_t Height, uint32_t Code, const char *Field,
                    uint32_t Value)
{
   VENC_H265_PS Ps;
   VENC_H265_EXT_ERROR Err;
   const uint8_t *Bytes = (const uint8_t *)&Ps;
   uint32_t Zero = 1u;
   uint32_t Ret;
   size_t I;

   memset(&Ps, 0xAA, sizeof(Ps));
   memset(&Err, 0xAA, sizeof(Err));
   Ret = venc_h265_ext_ps(Ext, Width, Height, &Ps, &Err);
   if (Ret != Code) {
      printf("FAIL ext_ps expect %s got %s (field %s)\n",
             venc_h265_ext_reason_name(Code),
             venc_h265_ext_reason_name(Ret),
             (Err.Field != NULL) ? Err.Field : "(null)");
      failures++;
   }
   CHECK(Err.Code == Ret);
   CHECK(Err.Field != NULL && Field != NULL && strcmp(Err.Field, Field) == 0);
   CHECK(Err.Value == Value);
   for (I = 0; I < sizeof(Ps); I++) {
      if (Bytes[I] != 0u)
         Zero = 0u;
   }
   CHECK(Zero == 1u);
}

static void
hevc_test_ext_ps_groups (void)
{
   VENC_H265_EXT_PS Ext;
   VENC_H265_PS Ps;
   VENC_H265_PS_REGS Regs;
   VENC_H265_EXT_ERROR Err;
   size_t I;

   for (I = 0; I < HEXT_GROUP_COUNT; I++) {
      const HEXT_GROUP *G = &hext_groups[I];

      hext_group(G, 1920u, 1080u, &Ext);
      memset(&Ps, 0xAA, sizeof(Ps));
      memset(&Err, 0xAA, sizeof(Err));
      CHECK(venc_h265_ext_ps(&Ext, 1920u, 1080u, &Ps, &Err) ==
            VENC_H265_EXT_OK);
      CHECK(Err.Code == VENC_H265_EXT_OK);
      CHECK(Err.Field == NULL && Err.Value == 0u);

      venc_h265_ps_regs(&Ps, &Regs);
      if (Regs.Sps != G->Sps) {
         printf("FAIL %s: 0x3B4 = 0x%08X, want 0x%08X\n", G->Name, Regs.Sps,
                G->Sps);
         failures++;
      }
      if (Regs.Pps != G->Pps) {
         printf("FAIL %s: 0x3B8 = 0x%08X, want 0x%08X\n", G->Name, Regs.Pps,
                G->Pps);
         failures++;
      }
      CHECK(Regs.Sps == G->Sps);
      CHECK(Regs.Pps == G->Pps);

      /* 外部参数集入口不写参数集字节，三个长度是 0；编码宽高由库按 8 对齐填，
       * level 只按尺寸取。 */
      CHECK(Ps.VpsLen == 0u && Ps.SpsLen == 0u && Ps.PpsLen == 0u);
      CHECK(Ps.PicWidthInLumaSamples == 1920u);
      CHECK(Ps.PicHeightInLumaSamples == 1080u);
      CHECK(Ps.ConfWinRight == 0u && Ps.ConfWinBottom == 0u);
      CHECK(Ps.LevelIdc == venc_h265_level_for_size(1920u, 1080u));
      /* 六项按调用方写进参数集。 */
      CHECK(Ps.SaoEnabled == G->Sao);
      CHECK(Ps.Log2MaxPocLsbMinus4 == G->Log2Poc);
      CHECK(Ps.LoopFilterAcrossSlices == G->LfAcross);
      CHECK(Ps.SliceChromaQpOffsetsPresent == 1u);
      CHECK(Ps.ListsModificationPresent == 0u);
      CHECK(Ps.StrongIntraSmoothing == 0u);
      CHECK(Ps.PpsId == 0u);
   }

   /* 宿主的 SPS 按 64 对齐（1088）与库按 8 对齐（1080）不等：按 CODED_SIZE 拒。 */
   hext_group(&hext_groups[0], 1920u, 1080u, &Ext);
   Ext.CodedHeight = 1088u;
   expect_hext_reject(&Ext, 1920u, 1080u, VENC_H265_EXT_REJ_CODED_SIZE,
                      "pic_height_in_luma_samples", 1088u);
   Ext.CodedHeight = 1080u;
   Ext.CodedWidth = 1984u;
   expect_hext_reject(&Ext, 1920u, 1080u, VENC_H265_EXT_REJ_CODED_SIZE,
                      "pic_width_in_luma_samples", 1984u);

   /* 1918×1078 的库编码宽高也是 1920×1080：按 1920×1080 给出的宿主尺寸收下。 */
   hext_group(&hext_groups[0], 1918u, 1078u, &Ext);
   CHECK(Ext.CodedWidth == 1920u && Ext.CodedHeight == 1080u);
   memset(&Err, 0xAA, sizeof(Err));
   CHECK(venc_h265_ext_ps(&Ext, 1918u, 1078u, &Ps, &Err) == VENC_H265_EXT_OK);
   CHECK(Ps.PicWidthInLumaSamples == 1920u);
   CHECK(Ps.PicHeightInLumaSamples == 1080u);
   CHECK(Ps.ConfWinRight == 1u && Ps.ConfWinBottom == 1u);
}

static void
hevc_test_ext_rejects (void)
{
   VENC_H265_EXT_PS Ext;

   /* 1～7：尺寸与 profile 的配置检查，与布局、自写参数集同一套码。 */
   hext_group(&hext_groups[0], 1920u, 1080u, &Ext);
   expect_hext_reject(&Ext, 62u, 1080u, VENC_H265_CFG_REJ_WIDTH_MIN, "width",
                      62u);
   expect_hext_reject(&Ext, 4098u, 1080u, VENC_H265_CFG_REJ_WIDTH_MAX, "width",
                      4098u);
   expect_hext_reject(&Ext, 1920u, 62u, VENC_H265_CFG_REJ_HEIGHT_MIN, "height",
                      62u);
   expect_hext_reject(&Ext, 1920u, 2306u, VENC_H265_CFG_REJ_HEIGHT_MAX, "height",
                      2306u);
   expect_hext_reject(&Ext, 1919u, 1080u, VENC_H265_CFG_REJ_WIDTH_ODD, "width",
                      1919u);
   expect_hext_reject(&Ext, 1920u, 1079u, VENC_H265_CFG_REJ_HEIGHT_ODD, "height",
                      1079u);
   Ext.Profile = 2u;
   expect_hext_reject(&Ext, 1920u, 1080u, VENC_H265_CFG_REJ_PROFILE, "profile",
                      2u);
   Ext.Profile = VENC_H265_PROFILE_MAIN;

   /* 9：POC 位宽减 4 大于 12。 */
   Ext.Log2MaxPocLsbMinus4 = 13u;
   expect_hext_reject(&Ext, 1920u, 1080u, VENC_H265_EXT_REJ_LOG2,
                      "log2_max_pic_order_cnt_lsb_minus4", 13u);
   Ext.Log2MaxPocLsbMinus4 = VENC_H265_LOG2_MAX_POC_LSB_MINUS4;

   /* 10：硬件固定的九项，逐个改为错值。 */
   Ext.Log2MinCbMinus3 = 1u;
   expect_hext_reject(&Ext, 1920u, 1080u, VENC_H265_EXT_REJ_FIXED,
                      "log2_min_luma_coding_block_size_minus3", 1u);
   Ext.Log2MinCbMinus3 = 0u;
   Ext.Log2DiffMaxMinCb = 2u;
   expect_hext_reject(&Ext, 1920u, 1080u, VENC_H265_EXT_REJ_FIXED,
                      "log2_diff_max_min_luma_coding_block_size", 2u);
   Ext.Log2DiffMaxMinCb = 3u;
   Ext.Log2MinTbMinus2 = 1u;
   expect_hext_reject(&Ext, 1920u, 1080u, VENC_H265_EXT_REJ_FIXED,
                      "log2_min_luma_transform_block_size_minus2", 1u);
   Ext.Log2MinTbMinus2 = 0u;
   Ext.Log2DiffMaxMinTb = 2u;
   expect_hext_reject(&Ext, 1920u, 1080u, VENC_H265_EXT_REJ_FIXED,
                      "log2_diff_max_min_luma_transform_block_size", 2u);
   Ext.Log2DiffMaxMinTb = 3u;
   Ext.MaxTrDepthInter = 2u;
   expect_hext_reject(&Ext, 1920u, 1080u, VENC_H265_EXT_REJ_FIXED,
                      "max_transform_hierarchy_depth_inter", 2u);
   Ext.MaxTrDepthInter = VENC_H265_MAX_TR_DEPTH;
   Ext.MaxTrDepthIntra = 2u;
   expect_hext_reject(&Ext, 1920u, 1080u, VENC_H265_EXT_REJ_FIXED,
                      "max_transform_hierarchy_depth_intra", 2u);
   Ext.MaxTrDepthIntra = VENC_H265_MAX_TR_DEPTH;
   /* AMP 不是固定项：amp_enabled_flag 1 收下并写进 Ps（FFmpeg 的 H.265 SPS 写 1，
    * 硬件的帧间 CU 只用 PART_2Nx2N，两种取值下码流相同）。 */
   Ext.AmpEnabled = 1u;
   {
      VENC_H265_PS AmpPs;
      VENC_H265_EXT_ERROR AmpErr;

      memset(&AmpPs, 0, sizeof(AmpPs));
      CHECK(venc_h265_ext_ps(&Ext, 1920u, 1080u, &AmpPs, &AmpErr) ==
            VENC_H265_EXT_OK);
      CHECK(AmpPs.AmpEnabled == 1u);
   }
   Ext.AmpEnabled = 0u;
   Ext.LongTermRefsPresent = 1u;
   expect_hext_reject(&Ext, 1920u, 1080u, VENC_H265_EXT_REJ_FIXED,
                      "long_term_ref_pics_present_flag", 1u);
   Ext.LongTermRefsPresent = 0u;
   Ext.TransformSkip = 1u;
   expect_hext_reject(&Ext, 1920u, 1080u, VENC_H265_EXT_REJ_FIXED,
                      "transform_skip_enabled_flag", 1u);
   Ext.TransformSkip = 0u;
   Ext.ConstrainedIntraPred = 1u;
   expect_hext_reject(&Ext, 1920u, 1080u, VENC_H265_EXT_REJ_FIXED,
                      "constrained_intra_pred_flag", 1u);
   Ext.ConstrainedIntraPred = 0u;

   /* 11：PPS 编号是 0～63。 */
   Ext.PpsId = 64u;
   expect_hext_reject(&Ext, 1920u, 1080u, VENC_H265_EXT_REJ_PPS_ID,
                      "slice_pic_parameter_set_id", 64u);
   Ext.PpsId = 0u;

   /* 12：六个 0/1 字段。 */
   Ext.SaoEnabled = 2u;
   expect_hext_reject(&Ext, 1920u, 1080u, VENC_H265_EXT_REJ_FLAG,
                      "sample_adaptive_offset_enabled_flag", 2u);
   Ext.SaoEnabled = 1u;
   Ext.LoopFilterAcrossSlices = 2u;
   expect_hext_reject(&Ext, 1920u, 1080u, VENC_H265_EXT_REJ_FLAG,
                      "pps_loop_filter_across_slices_enabled_flag", 2u);
   Ext.LoopFilterAcrossSlices = 0u;
   Ext.SliceChromaQpOffsetsPresent = 2u;
   expect_hext_reject(&Ext, 1920u, 1080u, VENC_H265_EXT_REJ_FLAG,
                      "pps_slice_chroma_qp_offsets_present_flag", 2u);
   Ext.SliceChromaQpOffsetsPresent = 0u;
   Ext.ListsModificationPresent = 2u;
   expect_hext_reject(&Ext, 1920u, 1080u, VENC_H265_EXT_REJ_FLAG,
                      "lists_modification_present_flag", 2u);
   Ext.ListsModificationPresent = 1u;
   Ext.StrongIntraSmoothing = 2u;
   expect_hext_reject(&Ext, 1920u, 1080u, VENC_H265_EXT_REJ_FLAG,
                      "strong_intra_smoothing_enabled_flag", 2u);
   Ext.StrongIntraSmoothing = 1u;
   Ext.AmpEnabled = 2u;
   expect_hext_reject(&Ext, 1920u, 1080u, VENC_H265_EXT_REJ_FLAG,
                      "amp_enabled_flag", 2u);
   Ext.AmpEnabled = 0u;

   /* 原因码的短名：0 与 1～7 与配置检查共用，8 起是外部参数集的。 */
   CHECK(strcmp(venc_h265_ext_reason_name(VENC_H265_EXT_OK), "OK") == 0);
   CHECK(strcmp(venc_h265_ext_reason_name(VENC_H265_CFG_REJ_WIDTH_MIN),
                "WIDTH_MIN") == 0);
   CHECK(strcmp(venc_h265_ext_reason_name(VENC_H265_CFG_REJ_PROFILE),
                "PROFILE") == 0);
   CHECK(strcmp(venc_h265_ext_reason_name(VENC_H265_EXT_REJ_CODED_SIZE),
                "CODED_SIZE") == 0);
   CHECK(strcmp(venc_h265_ext_reason_name(VENC_H265_EXT_REJ_LOG2), "LOG2") == 0);
   CHECK(strcmp(venc_h265_ext_reason_name(VENC_H265_EXT_REJ_FIXED), "FIXED") ==
         0);
   CHECK(strcmp(venc_h265_ext_reason_name(VENC_H265_EXT_REJ_PPS_ID), "PPS_ID") ==
         0);
   CHECK(strcmp(venc_h265_ext_reason_name(VENC_H265_EXT_REJ_FLAG), "FLAG") == 0);
   CHECK(strcmp(venc_h265_ext_reason_name(VENC_H265_EXT_REJ_TOTAL), "?") == 0);

   /* 判定次序：编码宽高先于 POC 位宽，POC 位宽先于固定项，固定项先于 PPS 编号，
    * PPS 编号先于 0/1 字段。 */
   hext_group(&hext_groups[0], 1920u, 1080u, &Ext);
   Ext.CodedHeight = 1088u;
   Ext.Log2MaxPocLsbMinus4 = 13u;
   expect_hext_reject(&Ext, 1920u, 1080u, VENC_H265_EXT_REJ_CODED_SIZE,
                      "pic_height_in_luma_samples", 1088u);
   hext_group(&hext_groups[0], 1920u, 1080u, &Ext);
   Ext.Log2MaxPocLsbMinus4 = 13u;
   Ext.MaxTrDepthInter = 2u;
   expect_hext_reject(&Ext, 1920u, 1080u, VENC_H265_EXT_REJ_LOG2,
                      "log2_max_pic_order_cnt_lsb_minus4", 13u);
   hext_group(&hext_groups[0], 1920u, 1080u, &Ext);
   Ext.MaxTrDepthInter = 2u;
   Ext.PpsId = 64u;
   expect_hext_reject(&Ext, 1920u, 1080u, VENC_H265_EXT_REJ_FIXED,
                      "max_transform_hierarchy_depth_inter", 2u);
   hext_group(&hext_groups[0], 1920u, 1080u, &Ext);
   Ext.PpsId = 64u;
   Ext.SaoEnabled = 2u;
   expect_hext_reject(&Ext, 1920u, 1080u, VENC_H265_EXT_REJ_PPS_ID,
                      "slice_pic_parameter_set_id", 64u);
}

/* 一帧的外部参数集入口：入参、布局、参数集、写表与出参。 */
typedef struct HEXT_ENC {
   VENC_H265_ENCODE_EXT In;
   VENC_H265_LAYOUT     Layout;
   VENC_H265_PS         Ps;
   VENC_WTAB_PRIV       Priv;
   VENC_H265_OUT        Out;
} HEXT_ENC;

/* 一帧的公共准备：地址取预留区之后的固定块，码流容量取布局的最小值。布局不通过
 * 时只留下全 0 的布局。P 帧的用例照序列里已经有 IDR 的样子给参考帧的 POC；IDR 帧
 * 不看它。 */
static void
hext_setup (HEXT_ENC *T, const VENC_H265_EXT_PS *Ext, uint32_t Width,
            uint32_t Height, uint32_t Type, uint32_t NonRef, uint32_t Poc,
            uint32_t RefPoc)
{
   memset(T, 0, sizeof(*T));

   if (venc_h265_layout(Width, Height, VENC_H265_PROFILE_MAIN,
                        (Width + 15u) & ~15u, &T->Layout, NULL) ==
       VENC_H265_LAYOUT_OK) {
      T->In.SrcChroma = HEXT_SRC_LUMA + (uint32_t)T->Layout.ChromaStart;
      T->In.StreamCap = (uint32_t)T->Layout.StreamMin;
   } else {
      T->In.SrcChroma = HEXT_SRC_LUMA;
   }

   T->In.Width = Width;
   T->In.Height = Height;
   T->In.Ps = Ext;
   T->In.FrameType = Type;
   T->In.NonRef = NonRef;
   T->In.Qp = 30u;
   T->In.Poc = Poc;
   T->In.RefPoc = RefPoc;
   T->In.SrcLuma = HEXT_SRC_LUMA;
   T->In.SrcStride = (Width + 15u) & ~15u;
   T->In.RecnWrite = HEXT_RECN_W;
   T->In.ThumbWrite = HEXT_THUMB_W;
   T->In.CmvWrite = HEXT_CMV_W;
   T->In.RecnRef = HEXT_RECN_R;
   T->In.ThumbRef = HEXT_THUMB_R;
   T->In.CmvRef = HEXT_CMV_R;
   T->In.Stream = HEXT_STREAM;
   T->In.ResvStart = HEXT_RESV_START;
   T->In.ResvSize = HEXT_RESV_SIZE;
   T->In.Layout = &T->Layout;
   T->In.PsOut = &T->Ps;
   T->In.Priv = &T->Priv;
}

/* 一帧的入口：成功时返回 OK，写表 1419 条、排序后通过本地核对、全覆盖。 */
static int
hext_ok (HEXT_ENC *T, const char *Name)
{
   VENC_H265_BUILD_ERROR Err;
   VENC_WTAB_ERROR WErr;
   uint32_t Missing = 0u;
   uint32_t Ret;

   memset(&Err, 0xAA, sizeof(Err));
   memset(&T->Out, 0xAA, sizeof(T->Out));
   Ret = venc_h265_build_ext(&T->In, &T->Out, &Err);
   if (Ret != VENC_H265_BUILD_OK) {
      printf("FAIL %s: build_ext %s field %s value 0x%X inner %u\n", Name,
             venc_h265_build_reason_name(Ret),
             (Err.Field != NULL) ? Err.Field : "(null)", Err.Value, Err.Inner);
      failures++;
      return 0;
   }
   CHECK(Err.Code == VENC_H265_BUILD_OK);
   CHECK(T->Priv.Count == venc_wtab_writable_count_fmt(VENC_WTAB_FMT_H265E));
   CHECK(T->Priv.Count == HEXT_ENTRIES);
   CHECK(T->Out.EntryCount == HEXT_ENTRIES);
   CHECK(T->Out.AddressCount == HEXT_ADDRESSES);
   /* 参数集由宿主写在码流开头：本入口不写它，长度恒为 0。 */
   CHECK(T->Out.HeaderLen == 0u);
   CHECK(venc_wtab_complete(&T->Priv, &Missing) == 1u);

   memset(&WErr, 0xAA, sizeof(WErr));
   if (venc_wtab_check(&T->Priv, HEXT_RESV_START, HEXT_RESV_SIZE, &WErr) !=
       VENC_WTAB_OK) {
      printf("FAIL %s: check %s at 0x%04X\n", Name,
             venc_wtab_reason_name(WErr.Code), WErr.Reg);
      failures++;
   }
   return 1;
}

/* 三帧的片头期望：NAL 类型、当前帧作参考位、POC 与参考帧的 POC。 */
typedef struct HEXT_FRAME_CASE {
   const char  *Name;
   uint32_t     FrameType;
   uint32_t     NonRef;
   uint32_t     Poc;
   uint32_t     RefPoc;
   uint32_t     Nal;          /* 0x3B0 */
   uint32_t     CurRef;       /* 0x300 的当前帧作参考位 */
} HEXT_FRAME_CASE;

static const HEXT_FRAME_CASE hext_frames[] = {
   { "idr",      VENC_H265_FRAME_IDR, 0u, 0u, 0u, 19u, 1u },
   { "p1",       VENC_H265_FRAME_P,   0u, 1u, 0u,  1u, 1u },
   { "p-nonref", VENC_H265_FRAME_P,   1u, 2u, 1u,  1u, 0u },
};

/* 三帧：片头的 NAL 类型与参考位、参考集的 POC 差与使用位、PPS 号、片级色度 QP
 * 偏移、跨片滤波与两个语法寄存器。 */
static void
hevc_test_frames (void)
{
   VENC_H265_EXT_PS Ext;
   HEXT_ENC T;
   size_t I;

   hext_group(&hext_groups[0], 1920u, 1080u, &Ext);
   for (I = 0; I < sizeof(hext_frames) / sizeof(hext_frames[0]); I++) {
      const HEXT_FRAME_CASE *F = &hext_frames[I];
      int Idr = (F->FrameType == VENC_H265_FRAME_IDR);

      hext_setup(&T, &Ext, 1920u, 1080u, F->FrameType, F->NonRef, F->Poc,
                 F->RefPoc);
      if (!hext_ok(&T, F->Name))
         continue;

      check_reg(&T.Priv, HEXT_REG_NAL, F->Nal, F->Name);
      check_field(&T.Priv, HEXT_REG_SYN, F->CurRef, HEXT_SYN_CUR_REF_SHIFT,
                  HEXT_SYN_CUR_REF_MASK, F->Name);
      /* 参考集的 POC 差减一为 0；使用位与负向张数 P 帧 1、IDR 0。 */
      check_reg(&T.Priv, HEXT_REG_REF_SET2, 0u, F->Name);
      check_field(&T.Priv, HEXT_REG_REF_SET1, Idr ? 0u : 1u, 0u, 0x0000000Fu,
                  F->Name);
      check_field(&T.Priv, HEXT_REG_REF_SET1, Idr ? 0u : 1u, 5u, 0x0000001Fu,
                  F->Name);
      /* PPS 号与片级色度 QP 偏移都是 0；跨片滤波取组的 1。 */
      check_field(&T.Priv, HEXT_REG_SLICE, 0u, HEXT_SLICE_PPS_ID_SHIFT,
                  HEXT_SLICE_PPS_ID_MASK, F->Name);
      check_field(&T.Priv, HEXT_REG_SLICE_ID, 0u, HEXT_SLICE_CB_QP_SHIFT,
                  HEXT_SLICE_CB_QP_MASK, F->Name);
      check_field(&T.Priv, HEXT_REG_SLICE_ID, 1u, HEXT_SLICE_LF_SHIFT,
                  HEXT_SLICE_LF_MASK, F->Name);
      /* 参数集的两个寄存器每帧相同。 */
      check_reg(&T.Priv, HEXT_REG_SPS, hext_groups[0].Sps, F->Name);
      check_reg(&T.Priv, HEXT_REG_PPS, hext_groups[0].Pps, F->Name);

      /* 出参的片头字段与写表一致：POC 按参数集的位宽（8 位）取低位。 */
      CHECK(T.Out.Slice.NalType == F->Nal);
      CHECK(T.Out.Slice.PocLsb == (F->Poc & 0xFFu));
      CHECK(T.Out.MaxPocLsb == 256u);
   }
}

/* POC 300 按位宽 8 取低位是 44（参考实现的表）。 */
static void
hevc_test_poc (void)
{
   VENC_H265_EXT_PS Ext;
   HEXT_ENC T;

   hext_group(&hext_groups[0], 1920u, 1080u, &Ext);
   hext_setup(&T, &Ext, 1920u, 1080u, VENC_H265_FRAME_P, 0u, 300u, 299u);
   if (hext_ok(&T, "poc 300")) {
      check_reg(&T.Priv, HEXT_REG_SLICE_POC, 44u, "poc 300");
      CHECK(T.Out.Slice.PocLsb == 44u);
   }
}

/* 参考帧 POC 的两例拒绝：等于当前 POC；差超过 32768。 */
static void
hevc_test_ref_poc_rejects (void)
{
   VENC_H265_EXT_PS Ext;
   HEXT_ENC T;
   VENC_H265_BUILD_ERROR Err;

   hext_group(&hext_groups[0], 1920u, 1080u, &Ext);

   hext_setup(&T, &Ext, 1920u, 1080u, VENC_H265_FRAME_P, 0u, 5u, 5u);
   memset(&Err, 0xAA, sizeof(Err));
   CHECK(venc_h265_build_ext(&T.In, &T.Out, &Err) ==
         VENC_H265_BUILD_REJ_SEQ);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "ref_poc") == 0);
   CHECK(Err.Value == 5u);

   hext_setup(&T, &Ext, 1920u, 1080u, VENC_H265_FRAME_P, 0u, 40000u, 0u);
   memset(&Err, 0xAA, sizeof(Err));
   CHECK(venc_h265_build_ext(&T.In, &T.Out, &Err) ==
         VENC_H265_BUILD_REJ_SEQ);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "ref_poc") == 0);
   CHECK(Err.Value == 0u);
}

/* 每帧入参的其他拒绝：帧类型、IDR 不作参考、QP、空指针、参数集的转码与码流容量。 */
static void
hevc_test_build_rejects (void)
{
   VENC_H265_EXT_PS Ext;
   HEXT_ENC T;
   VENC_H265_BUILD_ERROR Err;

   hext_group(&hext_groups[0], 1920u, 1080u, &Ext);

   hext_setup(&T, &Ext, 1920u, 1080u, 3u, 0u, 0u, 0u);
   CHECK(venc_h265_build_ext(&T.In, &T.Out, &Err) ==
         VENC_H265_BUILD_REJ_TYPE);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "frame.type") == 0);
   CHECK(Err.Value == 3u);

   hext_setup(&T, &Ext, 1920u, 1080u, VENC_H265_FRAME_IDR, 1u, 0u, 0u);
   CHECK(venc_h265_build_ext(&T.In, &T.Out, &Err) ==
         VENC_H265_BUILD_REJ_TYPE);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "non_ref") == 0);
   CHECK(Err.Value == 1u);

   hext_setup(&T, &Ext, 1920u, 1080u, VENC_H265_FRAME_IDR, 0u, 0u, 0u);
   T.In.Qp = 52u;
   CHECK(venc_h265_build_ext(&T.In, &T.Out, &Err) == VENC_H265_BUILD_REJ_QP);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "qp") == 0);
   CHECK(Err.Value == 52u);

   hext_setup(&T, &Ext, 1920u, 1080u, VENC_H265_FRAME_IDR, 0u, 0u, 0u);
   CHECK(venc_h265_build_ext(NULL, &T.Out, &Err) == VENC_H265_BUILD_REJ_INPUT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "encode") == 0);
   CHECK(venc_h265_build_ext(&T.In, NULL, NULL) == VENC_H265_BUILD_REJ_INPUT);
   T.In.PsOut = NULL;
   CHECK(venc_h265_build_ext(&T.In, &T.Out, &Err) == VENC_H265_BUILD_REJ_INPUT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "ps_out") == 0);
   T.In.PsOut = &T.Ps;

   /* 外部参数集的拒绝按参数集的码（3）报：内层码是外部参数集的原因码。 */
   Ext.MaxTrDepthInter = 2u;
   hext_setup(&T, &Ext, 1920u, 1080u, VENC_H265_FRAME_IDR, 0u, 0u, 0u);
   CHECK(venc_h265_build_ext(&T.In, &T.Out, &Err) == VENC_H265_BUILD_REJ_PS);
   CHECK(Err.Field != NULL &&
         strcmp(Err.Field, "max_transform_hierarchy_depth_inter") == 0);
   CHECK(Err.Value == 2u);
   CHECK(Err.Inner == VENC_H265_EXT_REJ_FIXED);
   CHECK(strcmp(venc_h265_build_reason_name(VENC_H265_BUILD_REJ_PS), "PS") == 0);
   CHECK(strcmp(venc_h265_build_reason_name(VENC_H265_BUILD_REJ_TOTAL), "?") ==
         0);
   Ext.MaxTrDepthInter = VENC_H265_MAX_TR_DEPTH;

   /* 码流容量小于布局的最小值（176×144 是 103,552）也收：容量由宿主定，不按
    * StreamMin 判。 */
   hext_group(&hext_groups[0], 176u, 144u, &Ext);
   hext_setup(&T, &Ext, 176u, 144u, VENC_H265_FRAME_IDR, 0u, 0u, 0u);
   CHECK(T.In.StreamCap == 103552u);
   T.In.StreamCap = 4096u;
   CHECK(hext_ok(&T, "stream.cap 4096") == 1);
}

/* ===================== HEVC 同一帧两条路径 ===================== */

/* 两张表逐条比较：码流缓冲的下界与读起点两个地址条目按 Header 允许差值，其余
 * 逐条相同（寄存器、取值与地址标志）。 */
static void
hext_compare_tables (const VENC_WTAB_PRIV *A, const VENC_WTAB_PRIV *B,
                     uint32_t Header, const char *Name)
{
   uint32_t I;

   CHECK(A->Count == B->Count);
   if (A->Count != B->Count) {
      printf("FAIL %s: %u vs %u entries\n", Name, A->Count, B->Count);
      return;
   }
   for (I = 0u; I < A->Count; I++) {
      const RKG_VID_REG_ENTRY *EA = &A->Entry[I];
      const RKG_VID_REG_ENTRY *EB = &B->Entry[I];

      if (EA->Reg != EB->Reg) {
         printf("FAIL %s: entry %u reg 0x%04X vs 0x%04X\n", Name,
                (unsigned)I, EA->Reg, EB->Reg);
         failures++;
         continue;
      }
      if (EA->Reg == HEXT_REG_STREAM_BOTTOM ||
          EA->Reg == HEXT_REG_STREAM_READ) {
         if (EB->Value != EA->Value + Header) {
            printf("FAIL %s: 0x%04X 0x%08X vs 0x%08X\n", Name, EA->Reg,
                   EA->Value, EB->Value);
            failures++;
         }
         continue;
      }
      if (EA->Value != EB->Value || EA->Flags != EB->Flags) {
         printf("FAIL %s: 0x%04X 0x%08X/%u vs 0x%08X/%u\n", Name, EA->Reg,
                EA->Value, EA->Flags, EB->Value, EB->Flags);
         failures++;
      }
   }
}

/* 外部参数集的字段全取原入口读出的参数集。 */
static void
hext_from_ps (const VENC_H265_PS *Ps, VENC_H265_EXT_PS *Ext)
{
   hext_default(Ext);
   Ext->Profile = Ps->Profile;
   Ext->CodedWidth = Ps->PicWidthInLumaSamples;
   Ext->CodedHeight = Ps->PicHeightInLumaSamples;
   Ext->Log2MaxPocLsbMinus4 = Ps->Log2MaxPocLsbMinus4;
   Ext->SaoEnabled = Ps->SaoEnabled;
   Ext->LoopFilterAcrossSlices = Ps->LoopFilterAcrossSlices;
   Ext->SliceChromaQpOffsetsPresent = Ps->SliceChromaQpOffsetsPresent;
   Ext->ListsModificationPresent = Ps->ListsModificationPresent;
   Ext->StrongIntraSmoothing = Ps->StrongIntraSmoothing;
   Ext->Log2MinCbMinus3 = Ps->Log2MinCbMinus3;
   Ext->Log2DiffMaxMinCb = Ps->Log2DiffMaxMinCb;
   Ext->Log2MinTbMinus2 = Ps->Log2MinTbMinus2;
   Ext->Log2DiffMaxMinTb = Ps->Log2DiffMaxMinTb;
   Ext->MaxTrDepthInter = Ps->MaxTrDepthInter;
   Ext->MaxTrDepthIntra = Ps->MaxTrDepthIntra;
   Ext->AmpEnabled = Ps->AmpEnabled;
   Ext->LongTermRefsPresent = Ps->LongTermRefsPresent;
   Ext->TransformSkip = Ps->TransformSkip;
   Ext->ConstrainedIntraPred = Ps->ConstrainedIntraPred;
   Ext->PpsId = Ps->PpsId;
}

/*
 * 同一帧两条路径：venc_h265_build（库自写参数集）与 venc_h265_build_ext（字段取前者
 * 读出的值；Stream 是前者的 Stream 加参数集长度，StreamCap 减同样的字节）。两张写表
 * 排序后逐条相同，只有码流缓冲的下界与读起点两个地址条目（0x02B4、0x02B8）各差参数集
 * 长度：外部参数集入口的码流从参数集之后开始，上界与写起点两边相同。P 帧的参数集长度
 * 是 0，两张表逐条相同。
 */
static void
hevc_test_two_paths (void)
{
   static uint8_t Stream[103552];
   VENC_H265_LAYOUT LayoutA;
   VENC_H265_PS PsA;
   VENC_H265_OUT OutA;
   VENC_H265_BUILD_ERROR ErrA;
   VENC_H265_ENCODE EncA;
   VENC_H265_EXT_PS Ext;
   HEXT_ENC B;
   VENC_WTAB_PRIV PrivA;
   uint32_t Header;

   /* 原入口：176×144、Main、QP 30、IDR。 */
   memset(&EncA, 0, sizeof(EncA));
   memset(&LayoutA, 0, sizeof(LayoutA));
   memset(&PsA, 0, sizeof(PsA));
   memset(Stream, 0xAA, sizeof(Stream));
   CHECK(venc_h265_layout(176u, 144u, VENC_H265_PROFILE_MAIN, 176u, &LayoutA,
                          NULL) == VENC_H265_LAYOUT_OK);
   EncA.Width = 176u;
   EncA.Height = 144u;
   EncA.Profile = VENC_H265_PROFILE_MAIN;
   EncA.LevelMin = VENC_H265_LEVEL_NONE;
   EncA.FrameType = VENC_H265_FRAME_IDR;
   EncA.Qp = 30u;
   EncA.SrcLuma = HEXT_SRC_LUMA;
   EncA.SrcChroma = HEXT_SRC_LUMA + (uint32_t)LayoutA.ChromaStart;
   EncA.SrcStride = 176u;
   EncA.Recn[0] = HEXT_RECN_W;
   EncA.Recn[1] = HEXT_RECN_R;
   EncA.Thumb[0] = HEXT_THUMB_W;
   EncA.Thumb[1] = HEXT_THUMB_R;
   EncA.Cmv[0] = HEXT_CMV_W;
   EncA.Cmv[1] = HEXT_CMV_R;
   EncA.Stream = HEXT_STREAM;
   EncA.StreamCpu = Stream;
   EncA.StreamCap = (uint32_t)LayoutA.StreamMin;
   EncA.ResvStart = HEXT_RESV_START;
   EncA.ResvSize = HEXT_RESV_SIZE;
   EncA.Layout = &LayoutA;
   EncA.Ps = &PsA;
   EncA.Priv = &PrivA;
   memset(&ErrA, 0, sizeof(ErrA));
   CHECK(venc_h265_build(&EncA, &OutA, &ErrA) == VENC_H265_BUILD_OK);
   Header = OutA.HeaderLen;
   CHECK(Header == 70u);

   hext_from_ps(&PsA, &Ext);
   hext_setup(&B, &Ext, 176u, 144u, VENC_H265_FRAME_IDR, 0u, 0u, 0u);
   B.In.Stream = EncA.Stream + Header;
   B.In.StreamCap = EncA.StreamCap - Header;
   if (hext_ok(&B, "two paths idr")) {
      CHECK(B.Out.EntryCount == OutA.EntryCount);
      CHECK(B.Out.AddressCount == OutA.AddressCount);
      hext_compare_tables(&PrivA, &B.Priv, Header, "two paths idr");
   }

   /* 接着一帧 P：序列状态给 POC 1、已经有 IDR，参考帧的 POC 是 0。参数集长度是 0，
    * 两条路径的地址条目也相同。 */
   EncA.FrameType = VENC_H265_FRAME_P;
   EncA.Seq.Poc = 1u;
   EncA.Seq.RecnIndex = 0u;
   EncA.Seq.HaveIdr = 1u;
   memset(&OutA, 0xAA, sizeof(OutA));
   memset(&PrivA, 0xAA, sizeof(PrivA));
   memset(&ErrA, 0, sizeof(ErrA));
   CHECK(venc_h265_build(&EncA, &OutA, &ErrA) == VENC_H265_BUILD_OK);
   CHECK(OutA.HeaderLen == 0u);

   hext_setup(&B, &Ext, 176u, 144u, VENC_H265_FRAME_P, 0u, 1u, 0u);
   if (hext_ok(&B, "two paths p")) {
      CHECK(B.Out.EntryCount == OutA.EntryCount);
      hext_compare_tables(&PrivA, &B.Priv, 0u, "two paths p");
      check_reg(&B.Priv, HEXT_REG_REF_SET2, 0u, "two paths p");
   }
}

/* ===================== HEVC 结果判定 ===================== */

/* 结果判定：与 venc_h265_finish 同一组用例，另核不推进任何状态（出参的模、条数与
 * POC 低位不动，同一组状态再判一次仍然通过）。 */
static void
hevc_test_finish_ext (void)
{
   VENC_H265_EXT_PS Ext;
   HEXT_ENC T;
   VENC_H265_STATUS St;
   VENC_H265_FINISH_ERROR Err;
   VENC_H265_OUT Blank;
   uint32_t Cap;

   hext_group(&hext_groups[0], 1920u, 1080u, &Ext);
   hext_setup(&T, &Ext, 1920u, 1080u, VENC_H265_FRAME_IDR, 0u, 0u, 0u);
   CHECK(hext_ok(&T, "finish IDR") == 1);
   Cap = T.In.StreamCap;

   /* 通过：0x02C 只有完成位与片完成位，0x4000 是片 NAL 的字节数；本入口的 HeaderLen
    * 是 0，FrameBytes 就是这个读数。 */
   St.Status = 0x00000009u;
   St.StreamBytes = 1000u;
   St.WritePtr = 0x15000A00u;
   St.StreamCap = Cap;
   memset(&Err, 0xAA, sizeof(Err));
   CHECK(venc_h265_finish_ext(&St, &T.Out, &Err) == VENC_H265_FINISH_OK);
   CHECK(Err.Code == VENC_H265_FINISH_OK);
   CHECK(T.Out.FrameBytes == 1000u);
   CHECK(T.Out.MaxPocLsb == 256u);
   CHECK(T.Out.EntryCount == HEXT_ENTRIES);
   CHECK(T.Out.Slice.PocLsb == 0u);
   /* 不推进：同一组状态再判一次仍然通过，长度不变。 */
   CHECK(venc_h265_finish_ext(&St, &T.Out, &Err) == VENC_H265_FINISH_OK);
   CHECK(T.Out.FrameBytes == 1000u);

   /* 只有 bit2（安全清除完成）没有 bit0：没有完成过一帧。 */
   St.Status = 0x00000004u;
   CHECK(venc_h265_finish_ext(&St, &T.Out, &Err) ==
         VENC_H265_FINISH_REJ_INCOMPLETE);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "status.reg") == 0);
   CHECK(Err.Value == 0x00000004u);

   /* 错误位：单独一位与六位组合，都带完成位。 */
   St.Status = 0x00000011u;
   CHECK(venc_h265_finish_ext(&St, &T.Out, &Err) ==
         VENC_H265_FINISH_REJ_ERROR);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "status.reg") == 0);
   CHECK(Err.Bits == 0x00000010u);
   St.Status = 0x00000001u | 0x000003F0u;
   CHECK(venc_h265_finish_ext(&St, &T.Out, &Err) ==
         VENC_H265_FINISH_REJ_ERROR);
   CHECK(Err.Bits == 0x000003F0u);

   /* 长度：0x4000 为 0；超过容量一个字节；恰好等于容量通过。 */
   St.Status = 0x00000001u;
   St.StreamBytes = 0u;
   CHECK(venc_h265_finish_ext(&St, &T.Out, &Err) ==
         VENC_H265_FINISH_REJ_LENGTH_ZERO);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "status.length") == 0);
   CHECK(Err.Value == 0u);
   CHECK(Err.Limit == Cap);

   St.StreamBytes = Cap + 1u;
   CHECK(venc_h265_finish_ext(&St, &T.Out, &Err) ==
         VENC_H265_FINISH_REJ_LENGTH_MAX);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "status.length") == 0);
   CHECK(Err.Value == Cap + 1u);
   CHECK(Err.Limit == Cap);

   St.StreamBytes = Cap;
   CHECK(venc_h265_finish_ext(&St, &T.Out, &Err) == VENC_H265_FINISH_OK);
   CHECK(T.Out.FrameBytes == Cap);

   /* 0x402C 的溢出位：bit0 为 1。 */
   St.StreamBytes = 100u;
   St.WritePtr = 0x15000065u;
   CHECK(venc_h265_finish_ext(&St, &T.Out, &Err) ==
         VENC_H265_FINISH_REJ_OVERFLOW);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "status.writeptr") == 0);
   CHECK(Err.Value == 0x15000065u);

   /* 入参的指针为空。 */
   memset(&Err, 0xAA, sizeof(Err));
   CHECK(venc_h265_finish_ext(NULL, &T.Out, &Err) ==
         VENC_H265_FINISH_REJ_INPUT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "status") == 0);
   CHECK(venc_h265_finish_ext(&St, NULL, &Err) == VENC_H265_FINISH_REJ_INPUT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "out") == 0);

   /* Out 不是入口通过后的出参（POC 的模为 0）：按 INPUT 拒绝，不按 0 取模。 */
   memset(&Blank, 0, sizeof(Blank));
   CHECK(venc_h265_finish_ext(&St, &Blank, &Err) == VENC_H265_FINISH_REJ_INPUT);
   CHECK(Err.Field != NULL && strcmp(Err.Field, "out.max_poc_lsb") == 0);
}

/* ===================== 参考帧管理（中立入参） ===================== */

/* 核一次拒绝：原因码、字段名与取值都要对上（参考帧管理的中立出参）。 */
static void
ref_expect (const char *Name, uint32_t Ret, const VENC_H264_REFS_ERROR *E,
            uint32_t Code, const char *Field, uint32_t Value)
{
   if (Ret != Code) {
      printf("FAIL %s: code %u, want %u\n", Name, Ret, Code);
      failures++;
      return;
   }
   CHECK(E->Code == Ret);
   if (Field != NULL) {
      CHECK(E->Field != NULL);
      if (E->Field != NULL)
         CHECK(strcmp(E->Field, Field) == 0);
   }
   CHECK(E->Value == Value);
}

/* 同上，HEVC 解码图像缓冲的中立出参。 */
static void
dpb_expect (const char *Name, uint32_t Ret, const VENC_H265_DPB_ERROR *E,
            uint32_t Code, const char *Field, uint32_t Value)
{
   if (Ret != Code) {
      printf("FAIL %s: code %u, want %u\n", Name, Ret, Code);
      failures++;
      return;
   }
   CHECK(E->Code == Ret);
   if (Field != NULL) {
      CHECK(E->Field != NULL);
      if (E->Field != NULL)
         CHECK(strcmp(E->Field, Field) == 0);
   }
   CHECK(E->Value == Value);
}

/* 给一帧填至多两条 MMCO（Op1 为 0 时只有一条）。 */
static void
ltr_mmco (VENC_H264_REF_PIC *Frame, uint32_t Op0, uint32_t Param0,
          uint32_t Op1, uint32_t Param1)
{
   memset(Frame->RefMark.Mmco, 0, sizeof(Frame->RefMark.Mmco));
   Frame->RefMark.Adaptive = 1u;
   Frame->RefMark.Mmco[0].Op = Op0;
   Frame->RefMark.Mmco[0].Param = Param0;
   Frame->RefMark.MmcoCount = 1u;
   if (Op1 != 0u) {
      Frame->RefMark.Mmco[1].Op = Op1;
      Frame->RefMark.Mmco[1].Param = Param1;
      Frame->RefMark.MmcoCount = 2u;
   }
}

/*
 * 一次编码器会话里 H.264 长期参考状态的核对与推进（venc_h264_ltr_check /
 * _next）：会话从空起，IDR 按片头的 long_term_reference_flag 重设，MMCO 2/3/4/5/6
 * 按 8.2.5.4 改长期帧索引与 MaxLongTermFrameIdx；本会话还没有 IDR 的 P 帧、以及引用
 * 本会话没有建立的长期帧索引的帧被拒。同一帧重录两遍时状态不推两格。
 */
static void
test_h264_ltr_state (void)
{
   VENC_H264_LTR Ltr;
   VENC_H264_REF_PIC Frame;
   VENC_H264_REFS_ERROR E;

   /* 会话开始：没有长期帧索引，还没有 IDR。 */
   venc_h264_ltr_reset(&Ltr);
   CHECK(Ltr.Frames == 0u && Ltr.MaxLongTermFrameIdxPlus1 == 0u &&
         Ltr.Established == 0u);

   /* 一次会话的第一帧是 P 帧：本会话没有 IDR，拒绝。 */
   memset(&Frame, 0, sizeof(Frame));
   Frame.FrameType = VENC_H264_FRAME_P;
   Frame.NonRef = 0u;
   Frame.FrameNum = 2u;
   Frame.Poc = 4u;
   ref_expect("ltr first frame", venc_h264_ltr_check(&Ltr, &Frame, &E),
              &E, VENC_H264_REFS_REJ_SESSION, "FrameType", VENC_H264_FRAME_P);

   /* 带长期标记的 IDR：MaxLongTermFrameIdx = 0、长期帧索引 0 有图。 */
   Frame.FrameType = VENC_H264_FRAME_IDR;
   Frame.FrameNum = 0u;
   Frame.Poc = 0u;
   Frame.RefMark.LongTermReferenceFlag = 1u;
   CHECK(venc_h264_ltr_check(&Ltr, &Frame, &E) == VENC_H264_REFS_OK);
   venc_h264_ltr_next(&Ltr, &Frame);
   CHECK(Ltr.Frames == 1u && Ltr.MaxLongTermFrameIdxPlus1 == 1u &&
         Ltr.Established == 0x1u);

   /* L1T2 的 T1 非参考帧：引用长期帧索引 0，片头没有参考标记。 */
   memset(&Frame, 0, sizeof(Frame));
   Frame.FrameType = VENC_H264_FRAME_P;
   Frame.NonRef = 1u;
   Frame.FrameNum = 1u;
   Frame.Poc = 2u;
   Frame.RefMark.L0Mod.Flag = 1u;
   Frame.RefMark.L0Mod.Idc = 2u;
   Frame.RefMark.L0Mod.Num = 0u;
   CHECK(venc_h264_ltr_check(&Ltr, &Frame, &E) == VENC_H264_REFS_OK);
   venc_h264_ltr_next(&Ltr, &Frame);
   CHECK(Ltr.Frames == 2u && Ltr.MaxLongTermFrameIdxPlus1 == 1u &&
         Ltr.Established == 0x1u);

   /* L1T2 的 T0 参考帧：MMCO [4:1, 6:0]，把索引 0 换成自己。 */
   Frame.FrameType = VENC_H264_FRAME_P;
   Frame.NonRef = 0u;
   Frame.FrameNum = 2u;
   Frame.Poc = 4u;
   ltr_mmco(&Frame, 4u, 1u, 6u, 0u);
   CHECK(venc_h264_ltr_check(&Ltr, &Frame, &E) == VENC_H264_REFS_OK);
   venc_h264_ltr_next(&Ltr, &Frame);
   CHECK(Ltr.Frames == 3u && Ltr.MaxLongTermFrameIdxPlus1 == 1u &&
         Ltr.Established == 0x1u);

   /* 同一帧重录一遍：状态不推两格。 */
   CHECK(venc_h264_ltr_check(&Ltr, &Frame, &E) == VENC_H264_REFS_OK);
   venc_h264_ltr_next(&Ltr, &Frame);
   CHECK(Ltr.Frames == 3u && Ltr.MaxLongTermFrameIdxPlus1 == 1u &&
         Ltr.Established == 0x1u);

   /* MMCO 6 的索引超出 MaxLongTermFrameIdx（索引 1，最大只有 0）：拒绝。 */
   {
      VENC_H264_LTR Copy = Ltr;

      memset(&Frame, 0, sizeof(Frame));
      Frame.FrameType = VENC_H264_FRAME_P;
      Frame.FrameNum = 3u;
      Frame.Poc = 6u;
      ltr_mmco(&Frame, 6u, 1u, 0u, 0u);
      ref_expect("ltr mmco 6 past max",
                 venc_h264_ltr_check(&Copy, &Frame, &E), &E,
                 VENC_H264_REFS_REJ_SESSION, "long_term_frame_idx", 1u);
      /* MMCO 2 指向没有建立的索引 1：拒绝。 */
      ltr_mmco(&Frame, 2u, 1u, 0u, 0u);
      ref_expect("ltr mmco 2 unset",
                 venc_h264_ltr_check(&Copy, &Frame, &E), &E,
                 VENC_H264_REFS_REJ_SESSION, "long_term_pic_num", 1u);
      /* L0 修改指向没有建立的索引 1：拒绝（非参考帧也核）。 */
      memset(&Frame.RefMark, 0, sizeof(Frame.RefMark));
      Frame.NonRef = 1u;
      Frame.RefMark.L0Mod.Flag = 1u;
      Frame.RefMark.L0Mod.Idc = 2u;
      Frame.RefMark.L0Mod.Num = 1u;
      ref_expect("ltr l0 unset",
                 venc_h264_ltr_check(&Copy, &Frame, &E), &E,
                 VENC_H264_REFS_REJ_SESSION, "long_term_pic_num", 1u);
   }

   /* MMCO 4 放大 MaxLongTermFrameIdx 之后，索引 1 才可建立；MMCO 5 清空全部。 */
   memset(&Frame, 0, sizeof(Frame));
   Frame.FrameType = VENC_H264_FRAME_P;
   Frame.FrameNum = 3u;
   Frame.Poc = 6u;
   ltr_mmco(&Frame, 4u, 2u, 6u, 1u);
   CHECK(venc_h264_ltr_check(&Ltr, &Frame, &E) == VENC_H264_REFS_OK);
   venc_h264_ltr_next(&Ltr, &Frame);
   CHECK(Ltr.MaxLongTermFrameIdxPlus1 == 2u && Ltr.Established == 0x3u);

   Frame.FrameNum = 4u;
   Frame.Poc = 8u;
   ltr_mmco(&Frame, 5u, 0u, 0u, 0u);
   CHECK(venc_h264_ltr_check(&Ltr, &Frame, &E) == VENC_H264_REFS_OK);
   venc_h264_ltr_next(&Ltr, &Frame);
   CHECK(Ltr.MaxLongTermFrameIdxPlus1 == 0u && Ltr.Established == 0u);
   /* 清空之后 MMCO 6 的索引 0 又超出 MaxLongTermFrameIdx：拒绝。 */
   Frame.FrameNum = 5u;
   Frame.Poc = 10u;
   ltr_mmco(&Frame, 6u, 0u, 0u, 0u);
   ref_expect("ltr mmco 6 after 5",
              venc_h264_ltr_check(&Ltr, &Frame, &E), &E,
              VENC_H264_REFS_REJ_SESSION, "long_term_frame_idx", 0u);

   /* 不带长期标记的 IDR：MaxLongTermFrameIdx 回到"没有"，索引 0 不再有图。 */
   venc_h264_ltr_reset(&Ltr);
   memset(&Frame, 0, sizeof(Frame));
   Frame.FrameType = VENC_H264_FRAME_IDR;
   CHECK(venc_h264_ltr_check(&Ltr, &Frame, &E) == VENC_H264_REFS_OK);
   venc_h264_ltr_next(&Ltr, &Frame);
   CHECK(Ltr.Frames == 1u && Ltr.MaxLongTermFrameIdxPlus1 == 0u &&
         Ltr.Established == 0u);

   /* 空指针：入参拒绝。 */
   ref_expect("ltr null", venc_h264_ltr_check(NULL, &Frame, &E), &E,
              VENC_H264_REFS_REJ_INPUT, "ltr", 0u);
}

/* 一帧的换算结果，只填参考核对用到的四项。 */
static VENC_H265_REF_PIC
dpb_frame (uint32_t FrameType, uint32_t Poc, uint32_t RefPoc,
           uint32_t NonRef)
{
   VENC_H265_REF_PIC F;

   memset(&F, 0, sizeof(F));
   F.FrameType = FrameType;
   F.Poc = Poc;
   F.RefPoc = RefPoc;
   F.NonRef = NonRef;
   return F;
}

/*
 * HEVC 的参考核对按执行次序走一段序列：IDR(0)、P(1→0)、CRA(2)、P(3→2) 通过；
 * CRA 之后参考 CRA 之前的图（P(3→1)）、P 帧参考不作参考的 CRA、序列里还没有可参考
 * 的图时的 P 帧，都按 REF 拒绝，字段 RefPictureOrderCountNumber、取值是参考的 POC。
 */
static void
test_h265_dpb (void)
{
   VENC_H265_DPB Dpb;
   VENC_H265_REF_PIC F;
   VENC_H265_DPB_ERROR E;

   memset(&Dpb, 0, sizeof(Dpb));
   F = dpb_frame(VENC_H265_FRAME_P, 1u, 0u, 0u);
   dpb_expect("hevc dpb p before irap", venc_h265_dpb_check(&Dpb, &F, &E),
              &E, VENC_H265_DPB_REJ_REF, "RefPictureOrderCountNumber", 0u);

   F = dpb_frame(VENC_H265_FRAME_IDR, 0u, 0u, 0u);
   CHECK(venc_h265_dpb_check(&Dpb, &F, &E) == VENC_H265_DPB_OK);
   venc_h265_dpb_next(&Dpb, &F);
   CHECK(Dpb.Count == 1u && Dpb.Poc[0] == 0u);
   F = dpb_frame(VENC_H265_FRAME_P, 1u, 0u, 0u);
   CHECK(venc_h265_dpb_check(&Dpb, &F, &E) == VENC_H265_DPB_OK);
   venc_h265_dpb_next(&Dpb, &F);
   CHECK(Dpb.Count == 2u && Dpb.Poc[0] == 0u && Dpb.Poc[1] == 1u);
   F = dpb_frame(VENC_H265_FRAME_I, 2u, 0u, 0u);
   CHECK(venc_h265_dpb_check(&Dpb, &F, &E) == VENC_H265_DPB_OK);
   venc_h265_dpb_next(&Dpb, &F);
   CHECK(Dpb.Count == 1u && Dpb.Poc[0] == 2u);
   F = dpb_frame(VENC_H265_FRAME_P, 3u, 1u, 0u);
   dpb_expect("hevc dpb p across cra", venc_h265_dpb_check(&Dpb, &F, &E),
              &E, VENC_H265_DPB_REJ_REF, "RefPictureOrderCountNumber", 1u);
   F = dpb_frame(VENC_H265_FRAME_P, 3u, 2u, 0u);
   CHECK(venc_h265_dpb_check(&Dpb, &F, &E) == VENC_H265_DPB_OK);

   /* 不作参考的 CRA 之后，可参考的图为空。 */
   F = dpb_frame(VENC_H265_FRAME_I, 4u, 0u, 1u);
   venc_h265_dpb_next(&Dpb, &F);
   CHECK(Dpb.Count == 0u);
   F = dpb_frame(VENC_H265_FRAME_P, 5u, 4u, 0u);
   dpb_expect("hevc dpb p on non-ref cra",
              venc_h265_dpb_check(&Dpb, &F, &E), &E, VENC_H265_DPB_REJ_REF,
              "RefPictureOrderCountNumber", 4u);
}

/* 一帧参考帧管理的中立入参：P 参考帧、frame_num 3、POC 6、描述符表 Descs 的前 Count 条。 */
static void
refs_in (VENC_H264_REFS_IN *In, const VENC_H264_REF_DESC *Descs, uint32_t Count)
{
   memset(In, 0, sizeof(*In));
   In->UsedAsReference = 1u;
   In->PictureOrderCountNumber = 6u;
   In->FrameDecodingOrderNumber = 3u;
   In->ReferenceFramesReconPictureDescriptorsCount = Count;
   In->Descs = Descs;
}

/*
 * 参考标记的规范化与 L0 一致核对（venc_h264_refmark_normalize /
 * venc_h264_ref_consistency_check）直接按中立入参调：IDR 的长期标记、非参考帧忽略
 * MMCO、参考 P 帧收三条 MMCO、第四条与 L1 修改按 MARKING 拒绝、计数非 0 而数组为空
 * 按 INPUT 拒绝；长期 L0 修改与描述符一致才通过；无修改时 L0[0] 必须是默认排序的
 * 第一项；空指针、MaxFrameNum 为 0 与 L0 越界各一例。
 */
static void
test_h264_refs_normalize (void)
{
   VENC_H264_REFS_IN In;
   VENC_H264_REFMARK Rm, Zero;
   VENC_H264_REFS_ERROR E;
   VENC_H264_MMCO_CMD Mmco[4];
   VENC_H264_MOD_CMD Mod;
   VENC_H264_REF_DESC Descs[2];

   memset(&Zero, 0, sizeof(Zero));
   memset(Mmco, 0, sizeof(Mmco));
   memset(&Mod, 0, sizeof(Mod));
   memset(Descs, 0, sizeof(Descs));

   /* IDR、adaptive = 1、一条结束码：置长期标记，不收 MMCO。 */
   refs_in(&In, NULL, 0u);
   In.AdaptiveRefPicMarkingModeFlag = 1u;
   In.RefPicMarkingOperationsCommandsCount = 1u;
   In.Mmco = Mmco;
   CHECK(venc_h264_refmark_normalize(&In, VENC_H264_FRAME_IDR, 1u, &Rm, &E) ==
         VENC_H264_REFS_OK);
   CHECK(E.Code == VENC_H264_REFS_OK && E.Field == NULL);
   CHECK(Rm.LongTermReferenceFlag == 1u && Rm.MmcoCount == 0u &&
         Rm.Adaptive == 0u);

   /* 不作参考的 P 帧带 MMCO 6：片头没有参考标记，规范化结果全 0。 */
   refs_in(&In, NULL, 0u);
   In.UsedAsReference = 0u;
   In.AdaptiveRefPicMarkingModeFlag = 1u;
   In.RefPicMarkingOperationsCommandsCount = 1u;
   Mmco[0].MemoryManagementControlOperation = 6u;
   In.Mmco = Mmco;
   CHECK(venc_h264_refmark_normalize(&In, VENC_H264_FRAME_P, 0u, &Rm, &E) ==
         VENC_H264_REFS_OK);
   CHECK(memcmp(&Rm, &Zero, sizeof(Rm)) == 0);

   /* 参考 P 帧 MMCO {1, 2, 6, 0}：收三条，结束码不计。 */
   refs_in(&In, NULL, 0u);
   In.AdaptiveRefPicMarkingModeFlag = 1u;
   In.RefPicMarkingOperationsCommandsCount = 4u;
   Mmco[0].MemoryManagementControlOperation = 1u;
   Mmco[0].DifferenceOfPicNumsMinus1 = 0u;
   Mmco[1].MemoryManagementControlOperation = 2u;
   Mmco[1].LongTermPicNum = 0u;
   Mmco[2].MemoryManagementControlOperation = 6u;
   Mmco[2].LongTermFrameIdx = 0u;
   Mmco[3].MemoryManagementControlOperation = 0u;
   In.Mmco = Mmco;
   CHECK(venc_h264_refmark_normalize(&In, VENC_H264_FRAME_P, 0u, &Rm, &E) ==
         VENC_H264_REFS_OK);
   CHECK(Rm.Adaptive == 1u && Rm.MmcoCount == 3u);
   CHECK(Rm.Mmco[0].Op == 1u && Rm.Mmco[1].Op == 2u && Rm.Mmco[2].Op == 6u);

   /* 四条真实 MMCO：超出硬件的三条上限，按 MARKING 拒绝，取值是条数。 */
   Mmco[3].MemoryManagementControlOperation = 1u;
   ref_expect("refs four mmco",
              venc_h264_refmark_normalize(&In, VENC_H264_FRAME_P, 0u, &Rm, &E),
              &E, VENC_H264_REFS_REJ_MARKING,
              "RefPicMarkingOperationsCommandsCount", 4u);
   memset(Mmco, 0, sizeof(Mmco));

   /* L1 修改一律拒绝。 */
   refs_in(&In, NULL, 0u);
   In.List1RefPicModificationsCount = 1u;
   ref_expect("refs l1 mods",
              venc_h264_refmark_normalize(&In, VENC_H264_FRAME_P, 0u, &Rm, &E),
              &E, VENC_H264_REFS_REJ_MARKING, "List1RefPicModificationsCount",
              1u);

   /* 参考 P 帧 adaptive = 1、一条 MMCO 而数组为空：INPUT，字段是数组的名字。 */
   refs_in(&In, NULL, 0u);
   In.AdaptiveRefPicMarkingModeFlag = 1u;
   In.RefPicMarkingOperationsCommandsCount = 1u;
   In.Mmco = NULL;
   ref_expect("refs mmco null",
              venc_h264_refmark_normalize(&In, VENC_H264_FRAME_P, 0u, &Rm, &E),
              &E, VENC_H264_REFS_REJ_INPUT, "pRefPicMarkingOperationsCommands",
              1u);

   /* L0 修改 idc 2 指向长期描述符：长期帧索引一致时通过，改掉索引按 REF 拒绝。 */
   Descs[0].IsLongTermReference = 1;
   Descs[0].LongTermPictureIdx = 0u;
   Descs[0].PictureOrderCountNumber = 0u;
   Descs[0].FrameDecodingOrderNumber = 0u;
   refs_in(&In, Descs, 1u);
   In.List0RefPicModificationsCount = 1u;
   Mod.ModificationOfPicNumsIdc = 2u;
   Mod.LongTermPicNum = 0u;
   In.L0Mods = &Mod;
   CHECK(venc_h264_refmark_normalize(&In, VENC_H264_FRAME_P, 0u, &Rm, &E) ==
         VENC_H264_REFS_OK);
   CHECK(Rm.L0Mod.Flag == 1u && Rm.L0Mod.Idc == 2u && Rm.L0Mod.Num == 0u);
   CHECK(venc_h264_ref_consistency_check(&In, &Rm, 3u, 16u, &E) ==
         VENC_H264_REFS_OK);
   Descs[0].LongTermPictureIdx = 1u;
   ref_expect("refs l0 long term idx",
              venc_h264_ref_consistency_check(&In, &Rm, 3u, 16u, &E), &E,
              VENC_H264_REFS_REJ_REF, "long_term_pic_num", 0u);

   /* 无修改：两条短期描述符（解码序 1 与 2），L0 指 1 那条不是默认排序的第一项
    * （PicNum 大的在前），按 REF 拒绝；改指 2 那条通过。 */
   memset(Descs, 0, sizeof(Descs));
   Descs[0].PictureOrderCountNumber = 2u;
   Descs[0].FrameDecodingOrderNumber = 1u;
   Descs[1].PictureOrderCountNumber = 4u;
   Descs[1].FrameDecodingOrderNumber = 2u;
   refs_in(&In, Descs, 2u);
   In.List0ReferenceFrame = 0u;
   CHECK(venc_h264_refmark_normalize(&In, VENC_H264_FRAME_P, 0u, &Rm, &E) ==
         VENC_H264_REFS_OK);
   CHECK(memcmp(&Rm, &Zero, sizeof(Rm)) == 0);
   ref_expect("refs l0 not first",
              venc_h264_ref_consistency_check(&In, &Rm, 3u, 16u, &E), &E,
              VENC_H264_REFS_REJ_REF, "List0ReferenceFrame", 0u);
   In.List0ReferenceFrame = 1u;
   CHECK(venc_h264_ref_consistency_check(&In, &Rm, 3u, 16u, &E) ==
         VENC_H264_REFS_OK);
   CHECK(E.Code == VENC_H264_REFS_OK && E.Field == NULL);

   /* L0 的下标落在描述符表外：REF，取值是下标。 */
   In.List0ReferenceFrame = 2u;
   ref_expect("refs l0 out of table",
              venc_h264_ref_consistency_check(&In, &Rm, 3u, 16u, &E), &E,
              VENC_H264_REFS_REJ_REF, "List0ReferenceFrame", 2u);
   /* MaxFrameNum 为 0：INPUT，不按 0 取模。 */
   In.List0ReferenceFrame = 1u;
   ref_expect("refs max frame num 0",
              venc_h264_ref_consistency_check(&In, &Rm, 3u, 0u, &E), &E,
              VENC_H264_REFS_REJ_INPUT, "MaxFrameNum", 0u);

   /* 空指针：两个入口都按 INPUT 拒绝，字段 "pic"。 */
   ref_expect("refs normalize null",
              venc_h264_refmark_normalize(NULL, VENC_H264_FRAME_P, 0u, &Rm, &E),
              &E, VENC_H264_REFS_REJ_INPUT, "pic", 0u);
   ref_expect("refs normalize rm null",
              venc_h264_refmark_normalize(&In, VENC_H264_FRAME_P, 0u, NULL, &E),
              &E, VENC_H264_REFS_REJ_INPUT, "pic", 0u);
   ref_expect("refs consistency null",
              venc_h264_ref_consistency_check(NULL, &Rm, 3u, 16u, &E), &E,
              VENC_H264_REFS_REJ_INPUT, "pic", 0u);
   /* Err 可省。 */
   CHECK(venc_h264_ref_consistency_check(&In, &Rm, 3u, 16u, NULL) ==
         VENC_H264_REFS_OK);
}

/* ===================== 非 IDR 的帧内帧与改前的写表 ===================== */

/* 一张写表按 RKG_VID_REG_ENTRY 的字节取 FNV-1a 64 摘要（结构 8 字节、没有填充）。 */
static unsigned long long
wtab_fnv (const VENC_WTAB_PRIV *Priv)
{
   const unsigned char *B = (const unsigned char *)Priv->Entry;
   size_t N = (size_t)Priv->Count * sizeof(Priv->Entry[0]);
   unsigned long long H = 1469598103934665603ull;
   size_t I;

   for (I = 0; I < N; I++) {
      H ^= B[I];
      H *= 1099511628211ull;
   }
   return H;
}

/* 两张写表逐条比较，偏移 Skip0、Skip1 两条允许取值不同（其余寄存器、取值与标志
 * 都相同），返回不同的条数（不含两条例外）。 */
static uint32_t
wtab_diff (const VENC_WTAB_PRIV *A, const VENC_WTAB_PRIV *B, uint32_t Skip0,
           uint32_t Skip1, const char *Name)
{
   uint32_t Diff = 0u;
   uint32_t I;

   if (A->Count != B->Count) {
      printf("FAIL %s: %u vs %u entries\n", Name, A->Count, B->Count);
      failures++;
      return 1u;
   }
   for (I = 0u; I < A->Count; I++) {
      const RKG_VID_REG_ENTRY *EA = &A->Entry[I];
      const RKG_VID_REG_ENTRY *EB = &B->Entry[I];

      if (EA->Reg != EB->Reg || EA->Flags != EB->Flags) {
         Diff++;
         continue;
      }
      if (EA->Value != EB->Value && EA->Reg != Skip0 && EA->Reg != Skip1) {
         printf("FAIL %s: 0x%04X = 0x%08X vs 0x%08X\n", Name, EA->Reg,
                EA->Value, EB->Value);
         Diff++;
      }
   }
   return Diff;
}

/*
 * 改前的写表：IDR 与 P 帧在补非 IDR 的帧内帧之后逐字节不变。摘要是改动之前的库
 * （同一组入参）算出的，下面逐帧重算并比较；入参覆盖三种 profile、两种 POC 类型、
 * 不作参考的 P 帧与 1080p。
 */
typedef struct DIGEST_H264 {
   const char  *Name;
   uint32_t     Profile;
   uint32_t     PocType;
   uint32_t     Type;
   uint32_t     NonRef;
   uint32_t     FrameNum;
   uint32_t     Poc;
   uint32_t     IdrPicId;
   uint32_t     Width;
   uint32_t     Height;
   unsigned long long Fnv;
} DIGEST_H264;

static const DIGEST_H264 digest_h264[] = {
   { "high-idr",      100u, 2u, VENC_H264_FRAME_IDR, 0u, 0u,  0u, 3u,  176u,  144u,
     0xfe676ea460163736ull },
   { "high-p",        100u, 2u, VENC_H264_FRAME_P,   0u, 1u,  2u, 0u,  176u,  144u,
     0x6e01d0f6b7eb71cdull },
   { "high-p-nonref", 100u, 2u, VENC_H264_FRAME_P,   1u, 2u,  4u, 0u,  176u,  144u,
     0x033fd4293d18bc9bull },
   { "main-idr-1080",  77u, 0u, VENC_H264_FRAME_IDR, 0u, 0u,  0u, 0u, 1920u, 1080u,
     0x920e0368e3e85e2full },
   { "main-p-1080",    77u, 0u, VENC_H264_FRAME_P,   0u, 7u, 14u, 0u, 1920u, 1080u,
     0xfca1a27a8b5c4f91ull },
   { "base-p-320",     66u, 0u, VENC_H264_FRAME_P,   0u, 3u,  6u, 0u,  320u,  240u,
     0x36f45fb58bfd9170ull },
};

/* 摘要用的 H.264 一帧：外部参数集字段按 profile 取熵编码与 8×8 变换，两个长度位
 * 4 与 5，地址与 TEST_* 相同。 */
static uint32_t
digest_h264_build (const DIGEST_H264 *C, VENC_WTAB_PRIV *Priv,
                   VENC_H264_OUT *Out)
{
   VENC_H264_EXT_PS Ext;
   VENC_H264_ENCODE_EXT Enc;
   VENC_H264_LAYOUT Layout;
   VENC_H264_PS Ps;
   VENC_H264_BUILD_ERROR Err;

   ext_default(&Ext);
   Ext.Profile = C->Profile;
   Ext.PocType = C->PocType;
   Ext.Log2MaxFrameNumMinus4 = 4u;
   Ext.Log2MaxPocLsbMinus4 = 5u;
   Ext.EntropyCabac = (C->Profile != VENC_H264_PROFILE_BASELINE) ? 1u : 0u;
   Ext.Transform8x8 = (C->Profile == VENC_H264_PROFILE_HIGH) ? 1u : 0u;
   memset(&Enc, 0, sizeof(Enc));
   memset(Priv, 0, sizeof(*Priv));
   CHECK(venc_h264_layout(C->Width, C->Height, C->Profile,
                          (C->Width + 15u) & ~15u, &Layout, NULL) ==
         VENC_H264_LAYOUT_OK);
   Enc.Width = C->Width;
   Enc.Height = C->Height;
   Enc.Ps = &Ext;
   Enc.FrameType = C->Type;
   Enc.NonRef = C->NonRef;
   Enc.Qp = 30u;
   Enc.FrameNum = C->FrameNum;
   Enc.Poc = C->Poc;
   Enc.IdrPicId = C->IdrPicId;
   Enc.SrcLuma = TEST_SRC_LUMA;
   Enc.SrcChroma = TEST_SRC_LUMA + (uint32_t)Layout.ChromaStart;
   Enc.SrcStride = (C->Width + 15u) & ~15u;
   Enc.RecnWrite = TEST_RECN0;
   Enc.RecnRef = TEST_RECN1;
   Enc.ThumbWrite = TEST_THUMB0;
   Enc.ThumbRef = TEST_THUMB1;
   Enc.Stream = TEST_STREAM;
   Enc.StreamCap = (uint32_t)Layout.StreamMin;
   Enc.ResvStart = TEST_RESV_START;
   Enc.ResvSize = TEST_RESV_SIZE;
   Enc.Layout = &Layout;
   Enc.PsOut = &Ps;
   Enc.Priv = Priv;
   return venc_h264_build_ext(&Enc, Out, &Err);
}

typedef struct DIGEST_H265 {
   const char  *Name;
   uint32_t     Type;
   uint32_t     NonRef;
   uint32_t     Poc;
   uint32_t     RefPoc;
   uint32_t     Width;
   uint32_t     Height;
   unsigned long long Fnv;
} DIGEST_H265;

static const DIGEST_H265 digest_h265[] = {
   { "idr",      VENC_H265_FRAME_IDR, 0u,   0u,   0u, 1920u, 1080u,
     0x009574b7ce8d574eull },
   { "p",        VENC_H265_FRAME_P,   0u,   1u,   0u, 1920u, 1080u,
     0x3ea4936ba6cb1933ull },
   { "p-nonref", VENC_H265_FRAME_P,   1u,   2u,   1u, 1920u, 1080u,
     0x1dfbe9f7ff93ee24ull },
   { "idr-320",  VENC_H265_FRAME_IDR, 0u,   0u,   0u,  320u,  240u,
     0x738104bba4cbc4c8ull },
   { "p-320",    VENC_H265_FRAME_P,   0u, 300u, 299u,  320u,  240u,
     0x516bf64bb07f5c8cull },
};

/* 摘要用的 HEVC 一帧：POC 位宽 8、SAO 与跨片滤波开、片级色度 QP 偏移存在；三块
 * 参考读的地址与本帧写的不同。 */
static uint32_t
digest_h265_build (const DIGEST_H265 *C, uint32_t Type, uint32_t Poc,
                   VENC_WTAB_PRIV *Priv, VENC_H265_OUT *Out)
{
   VENC_H265_EXT_PS Ext;
   VENC_H265_ENCODE_EXT Enc;
   VENC_H265_LAYOUT Layout;
   VENC_H265_PS Ps;
   VENC_H265_BUILD_ERROR Err;

   hext_default(&Ext);
   Ext.CodedWidth = (C->Width + 7u) & ~7u;
   Ext.CodedHeight = (C->Height + 7u) & ~7u;
   Ext.Log2MaxPocLsbMinus4 = 4u;
   Ext.SaoEnabled = 1u;
   Ext.LoopFilterAcrossSlices = 1u;
   Ext.SliceChromaQpOffsetsPresent = 1u;
   Ext.ListsModificationPresent = 0u;
   Ext.StrongIntraSmoothing = 0u;
   memset(&Enc, 0, sizeof(Enc));
   memset(Priv, 0, sizeof(*Priv));
   CHECK(venc_h265_layout(C->Width, C->Height, VENC_H265_PROFILE_MAIN,
                          (C->Width + 15u) & ~15u, &Layout, NULL) ==
         VENC_H265_LAYOUT_OK);
   Enc.Width = C->Width;
   Enc.Height = C->Height;
   Enc.Ps = &Ext;
   Enc.FrameType = Type;
   Enc.NonRef = C->NonRef;
   Enc.Qp = 30u;
   Enc.Poc = Poc;
   Enc.RefPoc = C->RefPoc;
   Enc.SrcLuma = 0x10200000u;
   Enc.SrcChroma = 0x10200000u + (uint32_t)Layout.ChromaStart;
   Enc.SrcStride = (C->Width + 15u) & ~15u;
   Enc.RecnWrite = 0x11000000u;
   Enc.ThumbWrite = 0x13000000u;
   Enc.CmvWrite = 0x13400000u;
   Enc.RecnRef = 0x12000000u;
   Enc.ThumbRef = 0x13800000u;
   Enc.CmvRef = 0x13C00000u;
   Enc.Stream = 0x14000000u;
   Enc.StreamCap = (uint32_t)Layout.StreamMin;
   Enc.ResvStart = HEXT_RESV_START;
   Enc.ResvSize = HEXT_RESV_SIZE;
   Enc.Layout = &Layout;
   Enc.PsOut = &Ps;
   Enc.Priv = Priv;
   return venc_h265_build_ext(&Enc, Out, &Err);
}

static void
test_unchanged_tables (void)
{
   static VENC_WTAB_PRIV Priv;
   VENC_H264_OUT Out;
   VENC_H265_OUT HOut;
   size_t I;

   for (I = 0; I < sizeof(digest_h264) / sizeof(digest_h264[0]); I++) {
      const DIGEST_H264 *C = &digest_h264[I];

      CHECK(digest_h264_build(C, &Priv, &Out) == VENC_H264_BUILD_OK);
      CHECK(Priv.Count == TEST_ENTRIES);
      if (wtab_fnv(&Priv) != C->Fnv) {
         printf("FAIL h264 %s: table digest %016llx, before the change %016llx\n",
                C->Name, wtab_fnv(&Priv), C->Fnv);
         failures++;
      }
   }
   for (I = 0; I < sizeof(digest_h265) / sizeof(digest_h265[0]); I++) {
      const DIGEST_H265 *C = &digest_h265[I];

      CHECK(digest_h265_build(C, C->Type, C->Poc, &Priv, &HOut) ==
            VENC_H265_BUILD_OK);
      CHECK(Priv.Count == HEXT_ENTRIES);
      if (wtab_fnv(&Priv) != C->Fnv) {
         printf("FAIL hevc %s: table digest %016llx, before the change %016llx\n",
                C->Name, wtab_fnv(&Priv), C->Fnv);
         failures++;
      }
   }
}

/*
 * H.264 全帧内 GOP：IDR 之后三帧非 IDR 的帧内帧（frame_num 1、2、3，POC 2、4、6，
 * 第三帧不作参考）。期望值按 7.3.3 与 VEPU580 的位域写：0x3B0 的 nal_unit_type 1
 *（IDR 为 5），nal_ref_idc 3（不作参考 0）；0x3BC 的 slice_type 2（I）与 frame_num；
 * 0x3C0 的 idr_pic_id 写 0xFFFF（只有 IDR 的片头有这个字段）、POC 低位。A 组 PPS
 * 编号 0、B 组 3（0x3BC 的 bit 2 起）。
 */
static const EXT_FRAME_CASE group_a_intra[] = {
   { "a-idr",      VENC_H264_FRAME_IDR, 0u, 0u, 0u, 5u,
     0x00000017u, 0x00000002u, 0x00000005u, 1u },
   { "a-i1",       VENC_H264_FRAME_I,   0u, 1u, 2u, 5u,
     0x00000007u, 0x00010002u, 0x0002FFFFu, 1u },
   { "a-i2",       VENC_H264_FRAME_I,   0u, 2u, 4u, 5u,
     0x00000007u, 0x00020002u, 0x0004FFFFu, 1u },
   { "a-i3-nonref", VENC_H264_FRAME_I,  1u, 3u, 6u, 5u,
     0x00000004u, 0x00030002u, 0x0006FFFFu, 0u },
};

static const EXT_FRAME_CASE group_b_intra[] = {
   { "b-idr",      VENC_H264_FRAME_IDR, 0u, 0u, 0u, 0u,
     0x00000017u, 0x0000000Eu, 0x00000000u, 1u },
   { "b-i1",       VENC_H264_FRAME_I,   0u, 1u, 2u, 0u,
     0x00000007u, 0x0001000Eu, 0x0002FFFFu, 1u },
   { "b-i2",       VENC_H264_FRAME_I,   0u, 2u, 4u, 0u,
     0x00000007u, 0x0002000Eu, 0x0004FFFFu, 1u },
   { "b-i3-wrap",  VENC_H264_FRAME_I,   0u, 3u, 70u, 0u,
     0x00000007u, 0x0003000Eu, 0x0006FFFFu, 1u },
};

static void
test_h264_intra_frames (void)
{
   static VENC_WTAB_PRIV IdrTab;
   VENC_H264_EXT_PS Ext;
   VENC_H264_BUILD_ERROR Err;
   VENC_RC_FRAME Rc;
   TEST_EXT T;
   size_t I;

   run_group_frames(&ext_groups[0], group_a_intra,
                    (uint32_t)(sizeof(group_a_intra) / sizeof(group_a_intra[0])));
   run_group_frames(&ext_groups[1], group_b_intra,
                    (uint32_t)(sizeof(group_b_intra) / sizeof(group_b_intra[0])));

   /* 出参的片头字段：片类型 I、非 IDR 的 idr_pic_id 写 0xFFFF。 */
   group_ext(&ext_groups[0], &Ext);
   ext_setup(&T, &Ext, 176u, 144u, VENC_H264_FRAME_I, 0u, 1u, 2u, 5u);
   if (ext_ok(&T, "i out")) {
      CHECK(T.Out.Slice.NalType == VENC_H264_NAL_TYPE_P);
      CHECK(T.Out.Slice.SliceType == 2u);
      CHECK(T.Out.Slice.IdrPicId == 0xFFFFu);
      CHECK(T.Out.Slice.NalRefIdc == VENC_H264_NAL_REF_IDC);
   }

   /* 同一组入参的 IDR 帧与 I 帧：除 0x3B0（nal_unit_type）与 0x3C0（idr_pic_id）外
    * 写表逐条相同，即参考读指本帧、预测运动矢量范围 0、调优段取 I 片的表，与 IDR
    * 同一套帧内取值。 */
   for (I = 0; I < 2u; I++) {
      group_ext(&ext_groups[I], &Ext);
      ext_setup(&T, &Ext, 176u, 144u, VENC_H264_FRAME_IDR, 0u, 0u, 0u, 0u);
      if (!ext_ok(&T, "idr for compare"))
         continue;
      IdrTab = T.Priv;
      ext_setup(&T, &Ext, 176u, 144u, VENC_H264_FRAME_I, 0u, 0u, 0u, 0u);
      if (!ext_ok(&T, "i for compare"))
         continue;
      CHECK(wtab_diff(&IdrTab, &T.Priv, TEST_REG_NAL, TEST_REG_SLICE_ID,
                      "h264 idr vs i") == 0u);
      check_reg(&T.Priv, TEST_REG_SLICE_ID, 0x0000FFFFu, "h264 i idr_pic_id");
   }

   /* 码率出参：I 帧对码率模型的 I 帧，给 P 帧的决定按 RC 拒绝。 */
   group_ext(&ext_groups[0], &Ext);
   ext_setup(&T, &Ext, 176u, 144u, VENC_H264_FRAME_I, 0u, 1u, 2u, 0u);
   memset(&Rc, 0, sizeof(Rc));
   Rc.FrameType = VENC_RC_FRAME_P;
   Rc.Qp = 30u;
   T.Enc.Rc = &Rc;
   expect_build_ext_reject(&T, &Err, VENC_H264_BUILD_REJ_RC, "rc.frame_type",
                           VENC_RC_FRAME_P);
   CHECK(venc_frame_rc_type(VENC_H264_FRAME_I) == VENC_RC_FRAME_I);
   CHECK(venc_frame_rc_type(VENC_H264_FRAME_IDR) == VENC_RC_FRAME_I);
   CHECK(venc_frame_rc_type(VENC_H264_FRAME_P) == VENC_RC_FRAME_P);

   /* I 帧的 frame_num 不必为 0，上界照 MaxFrameNum（256）判。 */
   ext_setup(&T, &Ext, 176u, 144u, VENC_H264_FRAME_I, 0u, 256u, 0u, 0u);
   expect_build_ext_reject(&T, &Err, VENC_H264_BUILD_REJ_SEQ, "frame_num",
                           256u);
}

/*
 * HEVC 全帧内 GOP：IDR 之后三帧非 IDR 的帧内帧（POC 1、2、3，第三帧不作参考）。
 * NAL 类型 IDR 19、I 21（CRA_NUT，D3D12 视频编码规范给 HEVC 的 I 帧的取值）；片类型
 * 2；参考集两个张数 0（CRA 的片头有空的参考集）；POC 低位按位宽 8 写；同一 POC 的
 * IDR 与 I 帧写表只有 0x3B0 不同。
 */
static void
test_h265_intra_frames (void)
{
   static VENC_WTAB_PRIV IdrTab;
   static VENC_WTAB_PRIV Priv;
   static const struct {
      const char *Name;
      uint32_t    Type;
      uint32_t    NonRef;
      uint32_t    Poc;
      uint32_t    Nal;
      uint32_t    CurRef;
   } seq[] = {
      { "idr",      VENC_H265_FRAME_IDR, 0u, 0u, 19u, 1u },
      { "i1",       VENC_H265_FRAME_I,   0u, 1u, 21u, 1u },
      { "i2",       VENC_H265_FRAME_I,   0u, 2u, 21u, 1u },
      { "i3-nonref", VENC_H265_FRAME_I,  1u, 3u, 21u, 0u },
      { "i-wrap",   VENC_H265_FRAME_I,   0u, 300u, 21u, 1u },
   };
   DIGEST_H265 C;
   VENC_H265_OUT Out;
   size_t I;

   memset(&C, 0, sizeof(C));
   C.Width = 1920u;
   C.Height = 1080u;
   for (I = 0; I < sizeof(seq) / sizeof(seq[0]); I++) {
      C.NonRef = seq[I].NonRef;
      C.RefPoc = 0u;
      if (digest_h265_build(&C, seq[I].Type, seq[I].Poc, &Priv, &Out) !=
          VENC_H265_BUILD_OK) {
         printf("FAIL hevc intra %s: build\n", seq[I].Name);
         failures++;
         continue;
      }
      check_reg(&Priv, HEXT_REG_NAL, seq[I].Nal, seq[I].Name);
      check_field(&Priv, HEXT_REG_SYN, seq[I].CurRef, HEXT_SYN_CUR_REF_SHIFT,
                  HEXT_SYN_CUR_REF_MASK, seq[I].Name);
      check_reg(&Priv, HEXT_REG_REF_SET1, 0u, seq[I].Name);
      check_reg(&Priv, HEXT_REG_REF_SET2, 0u, seq[I].Name);
      check_reg(&Priv, HEXT_REG_SLICE_POC, seq[I].Poc & 0xFFu, seq[I].Name);
      CHECK(Out.Slice.NalType == seq[I].Nal);
      CHECK(Out.Slice.SliceType == 2u);
      CHECK(Out.Slice.PocLsb == (seq[I].Poc & 0xFFu));
   }

   /* 同一 POC 的 IDR 与 I 帧：只有 NAL 类型不同。 */
   C.NonRef = 0u;
   CHECK(digest_h265_build(&C, VENC_H265_FRAME_IDR, 5u, &IdrTab, &Out) ==
         VENC_H265_BUILD_OK);
   CHECK(digest_h265_build(&C, VENC_H265_FRAME_I, 5u, &Priv, &Out) ==
         VENC_H265_BUILD_OK);
   CHECK(wtab_diff(&IdrTab, &Priv, HEXT_REG_NAL, HEXT_REG_NAL,
                   "hevc idr vs i") == 0u);
   CHECK(venc_h265_nal_type(VENC_H265_FRAME_I) == VENC_H265_NAL_CRA_NUT);
   CHECK(VENC_H265_NAL_CRA_NUT == 21u);
}

int
main (void)
{
   test_ext_ps_groups();
   test_ext_rejects();
   run_group_frames(&ext_groups[0], group_a_frames,
                    (uint32_t)(sizeof(group_a_frames) /
                               sizeof(group_a_frames[0])));
   run_group_frames(&ext_groups[1], group_b_frames,
                    (uint32_t)(sizeof(group_b_frames) /
                               sizeof(group_b_frames[0])));
   test_build_ext_rejects();
   test_build_ext_idr_non_ref();
   test_roi_frame();
   test_two_paths();
   test_finish_ext();
   test_poc2_cases();
   test_poc2_rejects();
   test_poc2_refmark();
   hevc_test_ext_ps_groups();
   hevc_test_ext_rejects();
   hevc_test_frames();
   hevc_test_poc();
   hevc_test_ref_poc_rejects();
   hevc_test_build_rejects();
   hevc_test_two_paths();
   hevc_test_finish_ext();
   test_h264_ltr_state();
   test_h265_dpb();
   test_h264_refs_normalize();
   test_unchanged_tables();
   test_h264_intra_frames();
   test_h265_intra_frames();

   if (failures != 0) {
      printf("venc_ext: %d failure(s)\n", failures);
      return 1;
   }
   printf("venc_ext: all passed\n");
   return 0;
}
