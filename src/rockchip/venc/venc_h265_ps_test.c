/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * HEVC 参数集的单测：level 按每档的边界两侧输入；字节与取值的期望由按规范语法
 * 另写的参考实现算出（不调本库），并由读回测试 rkvenc_h265_parse 再按规范语法读
 * 一遍。全部在进程内运行，不访问硬件。
 * 文档：VID-ENC-HEVC
 */

#include <stdio.h>
#include <string.h>

#include "venc_h265.h"
#include "vepu580_regs.h"

static int failures;

#define CHECK(cond) do {                                              \
   if (!(cond)) {                                                     \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
      failures++;                                                     \
   }                                                                  \
} while (0)

/* ===================== level ===================== */

typedef struct LEVEL_SIZE_CASE {
   uint32_t     CodedW;
   uint32_t     CodedH;
   uint32_t     Expect;
} LEVEL_SIZE_CASE;

static void
test_level_for_size (void)
{
   static const LEVEL_SIZE_CASE Cases[] = {
      {    64u,    64u,  30u },   /* 4096 个取样，1 级 */
      {   128u,   144u,  30u },   /* 乘 30 正好等于 1 级的 MaxLumaSr */
      {   136u,   144u,  60u },   /* 超过 1 级的取样率 */
      {   176u,   144u,  60u },
      {   536u,     8u,  30u },   /* 宽的平方正好不超过 1 级的 MaxLumaPs × 8 */
      {   544u,     8u,  60u },   /* 超过 1 级的宽上限 */
      {   352u,   288u,  60u },
      {   640u,   360u,  63u },
      {   960u,   544u,  90u },
      {  1280u,   720u,  93u },
      {  1920u,  1080u, 120u },
      {  2048u,  1088u, 120u },
      {  2560u,  1440u, 150u },
      {  3840u,  2160u, 150u },
      {  4096u,  2160u, 150u },
      {  4096u,  2176u, 150u },   /* 正好等于 5 级的 MaxLumaPs 与 MaxLumaSr */
      {  4096u,  2184u, 180u },   /* 超过 5 级 */
      {  4096u,  2304u, 180u },   /* 本库的最大尺寸 */
      { 16384u, 16384u, 186u },   /* 超过全部十三档，回最高档 */
      { 4294967288u, 8u, 186u },  /* 宽的平方要 64 位 */
      { 8u, 4294967288u, 186u },
   };
   size_t I;

   for (I = 0; I < sizeof(Cases) / sizeof(Cases[0]); I++) {
      uint32_t Got = venc_h265_level_for_size(Cases[I].CodedW, Cases[I].CodedH);

      if (Got != Cases[I].Expect)
         printf("level_for_size %ux%u: got %u, expect %u\n",
                Cases[I].CodedW, Cases[I].CodedH, Got, Cases[I].Expect);
      CHECK(Got == Cases[I].Expect);
   }
}

static void
test_level_valid (void)
{
   static const uint32_t Valid[] = {
      30u, 60u, 63u, 90u, 93u, 120u, 123u, 150u, 153u, 156u, 180u, 183u, 186u,
   };
   /* 31 是 H.264 的 3.1 级的写法，189 是本库不用的 6.3 级。 */
   static const uint32_t Invalid[] = {
      0u, 1u, 31u, 121u, 189u, 210u, 255u, 0xFFFFFFFFu,
   };
   size_t I;

   for (I = 0; I < sizeof(Valid) / sizeof(Valid[0]); I++) {
      if (venc_h265_level_valid(Valid[I]) != 1)
         printf("level_valid %u: expect 1\n", Valid[I]);
      CHECK(venc_h265_level_valid(Valid[I]) == 1);
   }
   for (I = 0; I < sizeof(Invalid) / sizeof(Invalid[0]); I++) {
      if (venc_h265_level_valid(Invalid[I]) != 0)
         printf("level_valid %u: expect 0\n", Invalid[I]);
      CHECK(venc_h265_level_valid(Invalid[I]) == 0);
   }
}

typedef struct LEVEL_SELECT_CASE {
   uint32_t     LevelMin;
   uint32_t     CodedW;
   uint32_t     CodedH;
   uint32_t     Expect;
} LEVEL_SELECT_CASE;

static void
test_level_select (void)
{
   static const LEVEL_SELECT_CASE Cases[] = {
      {   0u,  176u,  144u,  60u },
      { 120u,  176u,  144u, 120u },
      {  93u, 1920u, 1080u, 120u },
      { 186u, 4096u, 2304u, 186u },
      {  30u,   64u,   64u,  30u },
      { VENC_H265_LEVEL_MPP_DEFAULT, 1280u, 720u, 120u },
   };
   size_t I;

   for (I = 0; I < sizeof(Cases) / sizeof(Cases[0]); I++) {
      uint32_t Got = venc_h265_level_select(Cases[I].LevelMin, Cases[I].CodedW,
                                            Cases[I].CodedH);

      if (Got != Cases[I].Expect)
         printf("level_select %u %ux%u: got %u, expect %u\n",
                Cases[I].LevelMin, Cases[I].CodedW, Cases[I].CodedH, Got,
                Cases[I].Expect);
      CHECK(Got == Cases[I].Expect);
   }
}

/* ===================== 短名与宏值 ===================== */

static void
test_ps_reason_names (void)
{
   static const char *const Names[] = {
      "OK", "WIDTH_MIN", "WIDTH_MAX", "HEIGHT_MIN", "HEIGHT_MAX",
      "WIDTH_ODD", "HEIGHT_ODD", "PROFILE",
   };
   uint32_t Code;

   for (Code = 0; Code < sizeof(Names) / sizeof(Names[0]); Code++)
      CHECK(strcmp(venc_h265_ps_reason_name(Code), Names[Code]) == 0);
   CHECK(strcmp(venc_h265_ps_reason_name(8u), "BUFFER") == 0);
   CHECK(strcmp(venc_h265_ps_reason_name(9u), "LEVEL") == 0);
   CHECK(strcmp(venc_h265_ps_reason_name(10u), "?") == 0);
   CHECK(strcmp(venc_h265_ps_reason_name(0xFFFFFFFFu), "?") == 0);

   CHECK(VENC_H265_PS_OK == 0u);
   CHECK(VENC_H265_PS_REJ_BUFFER == 8u);
   CHECK(VENC_H265_PS_REJ_LEVEL == 9u);
   CHECK(VENC_H265_PS_REJ_TOTAL == 10u);
   CHECK(VENC_H265_LEVEL_NONE == 0u);
   CHECK(VENC_H265_LEVEL_MPP_DEFAULT == 120u);
   CHECK(VENC_H265_LEVEL_FPS == 30u);
}

static void
test_ps_constants (void)
{
   CHECK(VENC_H265_VPS_ID == 0u);
   CHECK(VENC_H265_SPS_ID == 0u);
   CHECK(VENC_H265_PPS_ID == 0u);
   CHECK(VENC_H265_NAL_VPS == 32u);
   CHECK(VENC_H265_NAL_SPS == 33u);
   CHECK(VENC_H265_NAL_PPS == 34u);
   CHECK(VENC_H265_CHROMA_FORMAT_IDC == 1u);
   CHECK(VENC_H265_SUB_WIDTH_C == 2u);
   CHECK(VENC_H265_SUB_HEIGHT_C == 2u);
   CHECK(VENC_H265_LOG2_MAX_POC_LSB_MINUS4 == 12u);
   CHECK(VENC_H265_MAX_DEC_PIC_BUFFERING_MINUS1 == 2u);
   CHECK(VENC_H265_PIC_INIT_QP == 26u);
}

/* ===================== 参数集的字段 ===================== */

/* 与尺寸无关的 53 个字段，期望值按 MPP 的缺省配置与本库不写 VUI 的选择。 */
static void
check_fixed_fields (const VENC_H265_PS *Ps)
{
   CHECK(Ps->Profile == 1u);
   CHECK(Ps->TierFlag == 0u);
   CHECK(Ps->MaxDecPicBufferingMinus1 == 2u);
   CHECK(Ps->MaxNumReorderPics == 0u);
   CHECK(Ps->MaxLatencyIncreasePlus1 == 0u);
   CHECK(Ps->ChromaFormatIdc == 1u);
   CHECK(Ps->ConfWinLeft == 0u);
   CHECK(Ps->ConfWinTop == 0u);
   CHECK(Ps->Log2MaxPocLsbMinus4 == 12u);
   CHECK(Ps->Log2MinCbMinus3 == 0u);
   CHECK(Ps->Log2DiffMaxMinCb == 3u);
   CHECK(Ps->Log2MinTbMinus2 == 0u);
   CHECK(Ps->Log2DiffMaxMinTb == 3u);
   CHECK(Ps->MaxTrDepthInter == 0u);
   CHECK(Ps->MaxTrDepthIntra == 0u);
   CHECK(Ps->ScalingListEnabled == 0u);
   CHECK(Ps->AmpEnabled == 0u);
   CHECK(Ps->SaoEnabled == 1u);
   CHECK(Ps->PcmEnabled == 0u);
   CHECK(Ps->NumShortTermRefPicSets == 0u);
   CHECK(Ps->LongTermRefsPresent == 0u);
   CHECK(Ps->TemporalMvpEnabled == 0u);
   CHECK(Ps->StrongIntraSmoothing == 1u);
   CHECK(Ps->DependentSliceSegments == 0u);
   CHECK(Ps->OutputFlagPresent == 0u);
   CHECK(Ps->NumExtraSliceHeaderBits == 0u);
   CHECK(Ps->SignDataHiding == 0u);
   CHECK(Ps->CabacInitPresent == 1u);
   CHECK(Ps->NumRefIdxL0 == 1u);
   CHECK(Ps->NumRefIdxL1 == 1u);
   CHECK(Ps->PicInitQp == 26u);
   CHECK(Ps->ConstrainedIntraPred == 0u);
   CHECK(Ps->TransformSkip == 0u);
   CHECK(Ps->CuQpDeltaEnabled == 1u);
   CHECK(Ps->DiffCuQpDeltaDepth == 0u);
   CHECK(Ps->CbQpOffset == 0);
   CHECK(Ps->CrQpOffset == 0);
   CHECK(Ps->SliceChromaQpOffsetsPresent == 0u);
   CHECK(Ps->WeightedPred == 0u);
   CHECK(Ps->WeightedBipred == 0u);
   CHECK(Ps->TransquantBypass == 0u);
   CHECK(Ps->TilesEnabled == 0u);
   CHECK(Ps->EntropyCodingSync == 0u);
   CHECK(Ps->LoopFilterAcrossTiles == 1u);
   CHECK(Ps->LoopFilterAcrossSlices == 0u);
   CHECK(Ps->DeblockingControlPresent == 1u);
   CHECK(Ps->DeblockingOverrideEnabled == 0u);
   CHECK(Ps->PpsDeblockingDisabled == 0u);
   CHECK(Ps->BetaOffsetDiv2 == 0);
   CHECK(Ps->TcOffsetDiv2 == 0);
   CHECK(Ps->ListsModificationPresent == 1u);
   CHECK(Ps->Log2ParallelMergeLevelMinus2 == 0u);
   CHECK(Ps->SliceHeaderExtensionPresent == 0u);
}

typedef struct PS_INIT_CASE {
   uint32_t     Width;
   uint32_t     Height;
   uint32_t     LevelMin;
   uint32_t     LevelIdc;
   uint32_t     CodedW;
   uint32_t     CodedH;
   uint32_t     ConfWinRight;
   uint32_t     ConfWinBottom;
} PS_INIT_CASE;

static void
test_ps_init (void)
{
   static const PS_INIT_CASE Cases[] = {
      {   64u,   64u,   0u,  30u,   64u,   64u, 0u, 0u },
      {  176u,  144u,   0u,  60u,  176u,  144u, 0u, 0u },
      { 1280u,  720u,   0u,  93u, 1280u,  720u, 0u, 0u },
      /* 1080 是 8 的倍数，不裁剪（H.264 一侧按 16 对齐要裁 8 行）。 */
      { 1920u, 1080u,   0u, 120u, 1920u, 1080u, 0u, 0u },
      { 1918u, 1078u,   0u, 120u, 1920u, 1080u, 1u, 1u },
      { 4096u, 2304u,   0u, 180u, 4096u, 2304u, 0u, 0u },
      {  176u,  144u, 120u, 120u,  176u,  144u, 0u, 0u },
      {   66u,   66u,   0u,  30u,   72u,   72u, 3u, 3u },
   };
   size_t I;

   for (I = 0; I < sizeof(Cases) / sizeof(Cases[0]); I++) {
      const PS_INIT_CASE *C = &Cases[I];
      VENC_H265_PS Ps;
      VENC_H265_PS_ERROR Err;
      uint32_t Code;

      Code = venc_h265_ps_init(C->Width, C->Height, VENC_H265_PROFILE_MAIN,
                               C->LevelMin, &Ps, &Err);
      if (Code != VENC_H265_PS_OK)
         printf("ps_init %ux%u level %u: code %u\n", C->Width, C->Height,
                C->LevelMin, Code);
      CHECK(Code == VENC_H265_PS_OK);
      CHECK(Err.Code == 0u);
      CHECK(Err.Field == NULL);
      CHECK(Err.Value == 0u);

      CHECK(Ps.Width == C->Width);
      CHECK(Ps.Height == C->Height);
      CHECK(Ps.LevelIdc == C->LevelIdc);
      CHECK(Ps.PicWidthInLumaSamples == C->CodedW);
      CHECK(Ps.PicHeightInLumaSamples == C->CodedH);
      CHECK(Ps.ConfWinRight == C->ConfWinRight);
      CHECK(Ps.ConfWinBottom == C->ConfWinBottom);
      CHECK(Ps.ConfWinLeft == 0u);
      CHECK(Ps.ConfWinTop == 0u);
      CHECK(Ps.VpsLen == 0u);
      CHECK(Ps.SpsLen == 0u);
      CHECK(Ps.PpsLen == 0u);
      check_fixed_fields(&Ps);
   }
}

typedef struct PS_REJECT_CASE {
   uint32_t     Width;
   uint32_t     Height;
   uint32_t     Profile;
   uint32_t     LevelMin;
   int          UseErr;       /* 0 时 Err 传 NULL */
   uint32_t     Expect;
   const char  *Field;
   uint32_t     Value;
} PS_REJECT_CASE;

static void
test_ps_init_rejects (void)
{
   static const VENC_H265_PS Zero;
   static const PS_REJECT_CASE Cases[] = {
      {  63u,  64u, 1u,   0u, 1, 1u, "width",    63u },
      {  64u,  64u, 2u,   0u, 1, 7u, "profile",   2u },
      /* 31 是 H.264 写法的 3.1 级，HEVC 不认。 */
      { 176u, 144u, 1u,  31u, 1, 9u, "level",    31u },
      { 176u, 144u, 1u, 189u, 1, 9u, "level",   189u },
      { 176u, 144u, 1u,  31u, 0, 9u, NULL,        0u },
   };
   size_t I;

   for (I = 0; I < sizeof(Cases) / sizeof(Cases[0]); I++) {
      const PS_REJECT_CASE *C = &Cases[I];
      VENC_H265_PS Ps;
      VENC_H265_PS_ERROR Err;
      uint32_t Code;

      memset(&Ps, 0xA5, sizeof(Ps));
      Code = venc_h265_ps_init(C->Width, C->Height, C->Profile, C->LevelMin,
                               &Ps, C->UseErr ? &Err : NULL);
      if (Code != C->Expect)
         printf("ps_init reject #%u: got %u, expect %u\n", (unsigned)I, Code,
                C->Expect);
      CHECK(Code == C->Expect);
      if (C->UseErr) {
         CHECK(Err.Code == C->Expect);
         CHECK(Err.Field != NULL && strcmp(Err.Field, C->Field) == 0);
         CHECK(Err.Value == C->Value);
      }
      CHECK(memcmp(&Ps, &Zero, sizeof(Ps)) == 0);
   }
}

/* ===================== 字节流 ===================== */

/*
 * 期望字节由按规范语法另写的参考实现写出并读回自检过；每个 NAL 含四字节起始码，
 * 其中 profile_tier_level 一长串零里的 03 是防竞争字节。VPS 各组只差下标 24 的
 * level 一个字节。
 */

/* 64×64：编码 64×64，level 30，不裁剪。 */
static const uint8_t vps_64x64[] = {
   0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x0C, 0x01, 0xFF, 0xFF, 0x01, 0x60,
   0x00, 0x00, 0x03, 0x00, 0x80, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00,
   0x1E, 0xBC, 0x09,
};
static const uint8_t sps_64x64[] = {
   0x00, 0x00, 0x00, 0x01, 0x42, 0x01, 0x01, 0x01, 0x60, 0x00, 0x00, 0x03,
   0x00, 0x80, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x1E, 0xA0, 0x20,
   0x81, 0x05, 0x8D, 0xBE, 0x49, 0x32, 0x92,
};

/* 176×144：编码 176×144，level 60，不裁剪。 */
static const uint8_t vps_176x144[] = {
   0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x0C, 0x01, 0xFF, 0xFF, 0x01, 0x60,
   0x00, 0x00, 0x03, 0x00, 0x80, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00,
   0x3C, 0xBC, 0x09,
};
static const uint8_t sps_176x144[] = {
   0x00, 0x00, 0x00, 0x01, 0x42, 0x01, 0x01, 0x01, 0x60, 0x00, 0x00, 0x03,
   0x00, 0x80, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x3C, 0xA0, 0x16,
   0x20, 0x24, 0x58, 0xDB, 0xE4, 0x93, 0x29, 0x20,
};

/* 1280×720：编码 1280×720，level 93，不裁剪。 */
static const uint8_t vps_1280x720[] = {
   0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x0C, 0x01, 0xFF, 0xFF, 0x01, 0x60,
   0x00, 0x00, 0x03, 0x00, 0x80, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00,
   0x5D, 0xBC, 0x09,
};
static const uint8_t sps_1280x720[] = {
   0x00, 0x00, 0x00, 0x01, 0x42, 0x01, 0x01, 0x01, 0x60, 0x00, 0x00, 0x03,
   0x00, 0x80, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x5D, 0xA0, 0x02,
   0x80, 0x80, 0x2D, 0x16, 0x36, 0xF9, 0x24, 0xCA, 0x48,
};

/* 1920×1080：编码 1920×1080，level 120，不裁剪。 */
static const uint8_t vps_1920x1080[] = {
   0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x0C, 0x01, 0xFF, 0xFF, 0x01, 0x60,
   0x00, 0x00, 0x03, 0x00, 0x80, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00,
   0x78, 0xBC, 0x09,
};
static const uint8_t sps_1920x1080[] = {
   0x00, 0x00, 0x00, 0x01, 0x42, 0x01, 0x01, 0x01, 0x60, 0x00, 0x00, 0x03,
   0x00, 0x80, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x78, 0xA0, 0x03,
   0xC0, 0x80, 0x10, 0xE5, 0x8D, 0xBE, 0x49, 0x32, 0x92,
};

/* 1918×1078：编码 1920×1080，level 120，裁剪右 1、下 1（各 2 像素）。 */
static const uint8_t vps_1918x1078[] = {
   0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x0C, 0x01, 0xFF, 0xFF, 0x01, 0x60,
   0x00, 0x00, 0x03, 0x00, 0x80, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00,
   0x78, 0xBC, 0x09,
};
static const uint8_t sps_1918x1078[] = {
   0x00, 0x00, 0x00, 0x01, 0x42, 0x01, 0x01, 0x01, 0x60, 0x00, 0x00, 0x03,
   0x00, 0x80, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x78, 0xA0, 0x03,
   0xC0, 0x80, 0x10, 0xE7, 0x55, 0x8D, 0xBE, 0x49, 0x32, 0x92,
};

/* 4096×2304：编码 4096×2304，level 180，不裁剪。 */
static const uint8_t vps_4096x2304[] = {
   0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x0C, 0x01, 0xFF, 0xFF, 0x01, 0x60,
   0x00, 0x00, 0x03, 0x00, 0x80, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00,
   0xB4, 0xBC, 0x09,
};
static const uint8_t sps_4096x2304[] = {
   0x00, 0x00, 0x00, 0x01, 0x42, 0x01, 0x01, 0x01, 0x60, 0x00, 0x00, 0x03,
   0x00, 0x80, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0xB4, 0xA0, 0x00,
   0x80, 0x08, 0x00, 0x90, 0x16, 0x36, 0xF9, 0x24, 0xCA, 0x48,
};

/* 176×144、level 下限 120：编码 176×144，level 120，不裁剪。 */
static const uint8_t vps_176x144_l120[] = {
   0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x0C, 0x01, 0xFF, 0xFF, 0x01, 0x60,
   0x00, 0x00, 0x03, 0x00, 0x80, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00,
   0x78, 0xBC, 0x09,
};
static const uint8_t sps_176x144_l120[] = {
   0x00, 0x00, 0x00, 0x01, 0x42, 0x01, 0x01, 0x01, 0x60, 0x00, 0x00, 0x03,
   0x00, 0x80, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x78, 0xA0, 0x16,
   0x20, 0x24, 0x58, 0xDB, 0xE4, 0x93, 0x29, 0x20,
};

/* PPS 与尺寸无关，七组相同。 */
static const uint8_t pps_all[] = {
   0x00, 0x00, 0x00, 0x01, 0x44, 0x01, 0xC0, 0xF3, 0xC0, 0x4D, 0x90,
};

typedef struct HEADER_CASE {
   const char    *Name;
   uint32_t       Width, Height, LevelMin;
   uint32_t       LevelIdc, ConfWinRight, ConfWinBottom;
   const uint8_t *Vps; size_t VpsLen;
   const uint8_t *Sps; size_t SpsLen;
} HEADER_CASE;

static const HEADER_CASE header_cases[] = {
   { "64x64",        64u,   64u,   0u,  30u, 0u, 0u,
     vps_64x64, sizeof(vps_64x64),        sps_64x64, sizeof(sps_64x64) },
   { "176x144",     176u,  144u,   0u,  60u, 0u, 0u,
     vps_176x144, sizeof(vps_176x144),      sps_176x144, sizeof(sps_176x144) },
   { "1280x720",   1280u,  720u,   0u,  93u, 0u, 0u,
     vps_1280x720, sizeof(vps_1280x720),     sps_1280x720, sizeof(sps_1280x720) },
   { "1920x1080",  1920u, 1080u,   0u, 120u, 0u, 0u,
     vps_1920x1080, sizeof(vps_1920x1080),    sps_1920x1080, sizeof(sps_1920x1080) },
   { "1918x1078",  1918u, 1078u,   0u, 120u, 1u, 1u,
     vps_1918x1078, sizeof(vps_1918x1078),    sps_1918x1078, sizeof(sps_1918x1078) },
   { "4096x2304",  4096u, 2304u,   0u, 180u, 0u, 0u,
     vps_4096x2304, sizeof(vps_4096x2304),    sps_4096x2304, sizeof(sps_4096x2304) },
   { "176x144/120", 176u,  144u, 120u, 120u, 0u, 0u,
     vps_176x144_l120, sizeof(vps_176x144_l120), sps_176x144_l120, sizeof(sps_176x144_l120) },
};

static void
check_bytes (const char *Name, const char *What, const uint8_t *Got,
             const uint8_t *Want, size_t Len)
{
   size_t I;

   if (memcmp(Got, Want, Len) == 0)
      return;

   printf("FAIL %s %s:\n  got :", Name, What);
   for (I = 0; I < Len; I++)
      printf(" %02X", Got[I]);
   printf("\n  want:");
   for (I = 0; I < Len; I++)
      printf(" %02X", Want[I]);
   printf("\n");
   failures++;
}

static void
test_write_headers (void)
{
   size_t I;

   /* 长度表：VPS 27 字节；SPS 31 至 34 字节；PPS 11 字节。 */
   CHECK(sizeof(vps_64x64) == 27u && sizeof(sps_64x64) == 31u);
   CHECK(sizeof(sps_176x144) == 32u && sizeof(sps_1280x720) == 33u);
   CHECK(sizeof(sps_1920x1080) == 33u && sizeof(sps_1918x1078) == 34u);
   CHECK(sizeof(sps_4096x2304) == 34u && sizeof(sps_176x144_l120) == 32u);
   CHECK(sizeof(pps_all) == 11u);

   for (I = 0; I < sizeof(header_cases) / sizeof(header_cases[0]); I++) {
      const HEADER_CASE *C = &header_cases[I];
      uint8_t Buf[128];
      VENC_H265_PS Ps;
      VENC_H265_PS_ERROR Err;
      uint32_t Code;
      size_t Total = C->VpsLen + C->SpsLen + sizeof(pps_all);

      memset(Buf, 0xAA, sizeof(Buf));
      Code = venc_h265_write_headers(C->Width, C->Height, VENC_H265_PROFILE_MAIN,
                                     C->LevelMin, Buf, sizeof(Buf), &Ps, &Err);
      if (Code != VENC_H265_PS_OK)
         printf("write_headers %s: code %u\n", C->Name, Code);
      CHECK(Code == VENC_H265_PS_OK);
      CHECK(Err.Code == 0u);
      CHECK(Err.Field == NULL);
      CHECK(Err.Value == 0u);
      if (Code != VENC_H265_PS_OK)
         continue;

      if (Ps.VpsLen != C->VpsLen || Ps.SpsLen != C->SpsLen ||
          Ps.PpsLen != sizeof(pps_all))
         printf("write_headers %s: len %u/%u/%u, expect %u/%u/%u\n", C->Name,
                Ps.VpsLen, Ps.SpsLen, Ps.PpsLen, (unsigned)C->VpsLen,
                (unsigned)C->SpsLen, (unsigned)sizeof(pps_all));
      CHECK(Ps.VpsLen == C->VpsLen);
      CHECK(Ps.SpsLen == C->SpsLen);
      CHECK(Ps.PpsLen == sizeof(pps_all));
      if (Ps.VpsLen != C->VpsLen || Ps.SpsLen != C->SpsLen ||
          Ps.PpsLen != sizeof(pps_all))
         continue;

      check_bytes(C->Name, "VPS", Buf, C->Vps, C->VpsLen);
      check_bytes(C->Name, "SPS", Buf + C->VpsLen, C->Sps, C->SpsLen);
      check_bytes(C->Name, "PPS", Buf + C->VpsLen + C->SpsLen, pps_all,
                  sizeof(pps_all));
      CHECK(Buf[Total] == 0xAA);

      CHECK(Ps.LevelIdc == C->LevelIdc);
      CHECK(Ps.ConfWinRight == C->ConfWinRight);
      CHECK(Ps.ConfWinBottom == C->ConfWinBottom);
      check_fixed_fields(&Ps);
   }
}

typedef struct HEADER_REJECT_CASE {
   uint32_t     Width;
   uint32_t     Height;
   uint32_t     Profile;
   uint32_t     LevelMin;
   int          UseBuf;       /* 0 时 Buf 传 NULL */
   size_t       Cap;
   int          UseOut;       /* 0 时 Ps 与 Err 都传 NULL */
   uint32_t     Expect;
   const char  *Field;
   uint32_t     Value;
} HEADER_REJECT_CASE;

static void
test_write_headers_rejects (void)
{
   static const VENC_H265_PS Zero;
   static const HEADER_REJECT_CASE Cases[] = {
      {  176u,  144u, 1u,  0u, 1,  69u, 1, 8u, "buffer",  70u },
      {  176u,  144u, 1u,  0u, 0,   0u, 1, 8u, "buffer",  70u },
      { 4096u, 2304u, 1u,  0u, 1,  27u, 1, 8u, "buffer",  72u },
      /* 正好够：写出的 70 个字节与 176×144 一组相同。 */
      {  176u,  144u, 1u,  0u, 1,  70u, 0, 0u, NULL,       0u },
      {   63u,   64u, 1u,  0u, 1, 128u, 1, 1u, "width",   63u },
      {  176u,  144u, 2u,  0u, 1, 128u, 1, 7u, "profile",  2u },
      {  176u,  144u, 1u, 31u, 1, 128u, 1, 9u, "level",   31u },
   };
   size_t I;

   for (I = 0; I < sizeof(Cases) / sizeof(Cases[0]); I++) {
      const HEADER_REJECT_CASE *C = &Cases[I];
      uint8_t Buf[128];
      VENC_H265_PS Ps;
      VENC_H265_PS_ERROR Err;
      uint32_t Code;

      memset(Buf, 0xAA, sizeof(Buf));
      memset(&Ps, 0xA5, sizeof(Ps));
      Code = venc_h265_write_headers(C->Width, C->Height, C->Profile,
                                     C->LevelMin, C->UseBuf ? Buf : NULL,
                                     C->Cap, C->UseOut ? &Ps : NULL,
                                     C->UseOut ? &Err : NULL);
      if (Code != C->Expect)
         printf("write_headers reject #%u: got %u, expect %u\n", (unsigned)I,
                Code, C->Expect);
      CHECK(Code == C->Expect);

      if (C->UseOut) {
         CHECK(Err.Code == C->Expect);
         CHECK(Err.Field != NULL && strcmp(Err.Field, C->Field) == 0);
         CHECK(Err.Value == C->Value);
         CHECK(memcmp(&Ps, &Zero, sizeof(Ps)) == 0);
      } else {
         /* 第 4 行：与 test_write_headers 的 176×144 一组同一份字节。 */
         check_bytes("176x144/cap70", "VPS", Buf, vps_176x144,
                     sizeof(vps_176x144));
         check_bytes("176x144/cap70", "SPS", Buf + sizeof(vps_176x144),
                     sps_176x144, sizeof(sps_176x144));
         check_bytes("176x144/cap70", "PPS",
                     Buf + sizeof(vps_176x144) + sizeof(sps_176x144),
                     pps_all, sizeof(pps_all));
         CHECK(Buf[70] == 0xAA);
      }
   }
}

/* ===================== 0x3B4 与 0x3B8 ===================== */

typedef struct REG_MACRO_CASE {
   uint32_t     Shift;        /* 宏的取值 */
   uint32_t     Mask;
   uint32_t     WantShift;    /* 按厂商寄存器结构换算的起始位与掩码 */
   uint32_t     WantMask;
   int          IsPps;        /* 0 是 0x3B4，1 是 0x3B8 */
} REG_MACRO_CASE;

static void
test_regs_macros (void)
{
   /* 次序与厂商结构里位域的声明次序相同，起始位逐个递增。 */
   static const REG_MACRO_CASE Cases[] = {
      { VENC_580_H265_SPS_SAO_EN_SHIFT, VENC_580_H265_SPS_SAO_EN_MASK,
        0u, 0x00000001u, 0 },
      { VENC_580_H265_SPS_NUM_ST_REF_PIC_SHIFT,
        VENC_580_H265_SPS_NUM_ST_REF_PIC_MASK, 1u, 0x0000007Fu, 0 },
      { VENC_580_H265_SPS_LT_REF_PIC_PRESENT_SHIFT,
        VENC_580_H265_SPS_LT_REF_PIC_PRESENT_MASK, 8u, 0x00000001u, 0 },
      { VENC_580_H265_SPS_NUM_LT_REF_PIC_SHIFT,
        VENC_580_H265_SPS_NUM_LT_REF_PIC_MASK, 9u, 0x0000003Fu, 0 },
      { VENC_580_H265_SPS_TMVP_EN_SHIFT, VENC_580_H265_SPS_TMVP_EN_MASK,
        15u, 0x00000001u, 0 },
      { VENC_580_H265_SPS_LOG2_MAX_POC_LSB_MINUS4_SHIFT,
        VENC_580_H265_SPS_LOG2_MAX_POC_LSB_MINUS4_MASK, 16u, 0x0000000Fu, 0 },
      { VENC_580_H265_SPS_STRONG_INTRA_SMOOTHING_SHIFT,
        VENC_580_H265_SPS_STRONG_INTRA_SMOOTHING_MASK, 20u, 0x00000001u, 0 },
      { VENC_580_H265_PPS_DEPENDENT_SLICE_EN_SHIFT,
        VENC_580_H265_PPS_DEPENDENT_SLICE_EN_MASK, 0u, 0x00000001u, 1 },
      { VENC_580_H265_PPS_OUTPUT_FLAG_PRESENT_SHIFT,
        VENC_580_H265_PPS_OUTPUT_FLAG_PRESENT_MASK, 1u, 0x00000001u, 1 },
      { VENC_580_H265_PPS_NUM_EXTRA_SLICE_HDR_BITS_SHIFT,
        VENC_580_H265_PPS_NUM_EXTRA_SLICE_HDR_BITS_MASK, 2u, 0x00000007u, 1 },
      { VENC_580_H265_PPS_SIGN_DATA_HIDING_SHIFT,
        VENC_580_H265_PPS_SIGN_DATA_HIDING_MASK, 5u, 0x00000001u, 1 },
      { VENC_580_H265_PPS_CABAC_INIT_PRESENT_SHIFT,
        VENC_580_H265_PPS_CABAC_INIT_PRESENT_MASK, 6u, 0x00000001u, 1 },
      { VENC_580_H265_PPS_INIT_QP_SHIFT, VENC_580_H265_PPS_INIT_QP_MASK,
        7u, 0x0000003Fu, 1 },
      { VENC_580_H265_PPS_CU_QP_DELTA_EN_SHIFT,
        VENC_580_H265_PPS_CU_QP_DELTA_EN_MASK, 13u, 0x00000001u, 1 },
      { VENC_580_H265_PPS_SLICE_CHROMA_QP_OFFSETS_SHIFT,
        VENC_580_H265_PPS_SLICE_CHROMA_QP_OFFSETS_MASK, 14u, 0x00000001u, 1 },
      { VENC_580_H265_PPS_LF_ACROSS_SLICES_SHIFT,
        VENC_580_H265_PPS_LF_ACROSS_SLICES_MASK, 15u, 0x00000001u, 1 },
      { VENC_580_H265_PPS_DEBLOCK_OVERRIDE_EN_SHIFT,
        VENC_580_H265_PPS_DEBLOCK_OVERRIDE_EN_MASK, 16u, 0x00000001u, 1 },
      { VENC_580_H265_PPS_LISTS_MOD_PRESENT_SHIFT,
        VENC_580_H265_PPS_LISTS_MOD_PRESENT_MASK, 17u, 0x00000001u, 1 },
      { VENC_580_H265_PPS_SLICE_HDR_EXT_PRESENT_SHIFT,
        VENC_580_H265_PPS_SLICE_HDR_EXT_PRESENT_MASK, 18u, 0x00000001u, 1 },
      { VENC_580_H265_PPS_CU_QP_DELTA_DEPTH_SHIFT,
        VENC_580_H265_PPS_CU_QP_DELTA_DEPTH_MASK, 19u, 0x00000003u, 1 },
      { VENC_580_H265_PPS_LF_ACROSS_TILES_SHIFT,
        VENC_580_H265_PPS_LF_ACROSS_TILES_MASK, 21u, 0x00000001u, 1 },
   };
   uint32_t Used[2] = { 0u, 0u };
   size_t I;

   CHECK(VENC_580_H265_REG_SPS == 0x03B4u);
   CHECK(VENC_580_H265_REG_PPS == 0x03B8u);
   CHECK(sizeof(Cases) / sizeof(Cases[0]) == 21u);

   for (I = 0; I < sizeof(Cases) / sizeof(Cases[0]); I++) {
      const REG_MACRO_CASE *C = &Cases[I];
      uint32_t Bits = C->Mask << C->Shift;

      if (C->Shift != C->WantShift || C->Mask != C->WantMask)
         printf("regs macro #%u: shift %u mask 0x%08X, expect %u 0x%08X\n",
                (unsigned)I, C->Shift, C->Mask, C->WantShift, C->WantMask);
      CHECK(C->Shift == C->WantShift);
      CHECK(C->Mask == C->WantMask);
      if ((Used[C->IsPps] & Bits) != 0u)
         printf("regs macro #%u overlaps 0x%08X\n", (unsigned)I,
                Used[C->IsPps] & Bits);
      CHECK((Used[C->IsPps] & Bits) == 0u);
      Used[C->IsPps] |= Bits;
   }

   CHECK(Used[0] == 0x001FFFFFu);
   CHECK(Used[1] == 0x003FFFFFu);
}

static void
test_ps_regs (void)
{
   /* 与 test_write_headers 相同的六组尺寸；两个寄存器的取值与尺寸无关。 */
   static const uint32_t Sizes[][2] = {
      {   64u,   64u },
      {  176u,  144u },
      { 1280u,  720u },
      { 1920u, 1080u },
      { 1918u, 1078u },
      { 4096u, 2304u },
   };
   size_t I;

   for (I = 0; I < sizeof(Sizes) / sizeof(Sizes[0]); I++) {
      VENC_H265_PS Ps;
      VENC_H265_PS_REGS Regs;
      uint32_t Code;
      uint32_t S;
      uint32_t P;

      Code = venc_h265_ps_init(Sizes[I][0], Sizes[I][1], VENC_H265_PROFILE_MAIN,
                               0u, &Ps, NULL);
      CHECK(Code == VENC_H265_PS_OK);
      if (Code != VENC_H265_PS_OK)
         continue;

      memset(&Regs, 0xA5, sizeof(Regs));
      venc_h265_ps_regs(&Ps, &Regs);
      if (Regs.Sps != 0x001C0001u || Regs.Pps != 0x00222D40u)
         printf("ps_regs %ux%u: sps 0x%08X pps 0x%08X\n", Sizes[I][0],
                Sizes[I][1], Regs.Sps, Regs.Pps);
      CHECK(Regs.Sps == 0x001C0001u);
      CHECK(Regs.Pps == 0x00222D40u);

      if (I != 0)
         continue;

      /* 第一组逐字段读回，与参数集的字段相同。 */
      S = Regs.Sps;
      P = Regs.Pps;
      CHECK(venc_reg_field_get(S, VENC_580_H265_SPS_SAO_EN_SHIFT,
                               VENC_580_H265_SPS_SAO_EN_MASK) == Ps.SaoEnabled);
      CHECK(venc_reg_field_get(S, VENC_580_H265_SPS_NUM_ST_REF_PIC_SHIFT,
                               VENC_580_H265_SPS_NUM_ST_REF_PIC_MASK) ==
            Ps.NumShortTermRefPicSets);
      CHECK(venc_reg_field_get(S, VENC_580_H265_SPS_LT_REF_PIC_PRESENT_SHIFT,
                               VENC_580_H265_SPS_LT_REF_PIC_PRESENT_MASK) ==
            Ps.LongTermRefsPresent);
      CHECK(venc_reg_field_get(S, VENC_580_H265_SPS_NUM_LT_REF_PIC_SHIFT,
                               VENC_580_H265_SPS_NUM_LT_REF_PIC_MASK) == 0u);
      CHECK(venc_reg_field_get(S, VENC_580_H265_SPS_TMVP_EN_SHIFT,
                               VENC_580_H265_SPS_TMVP_EN_MASK) ==
            Ps.TemporalMvpEnabled);
      CHECK(venc_reg_field_get(S, VENC_580_H265_SPS_LOG2_MAX_POC_LSB_MINUS4_SHIFT,
                               VENC_580_H265_SPS_LOG2_MAX_POC_LSB_MINUS4_MASK) ==
            Ps.Log2MaxPocLsbMinus4);
      CHECK(venc_reg_field_get(S, VENC_580_H265_SPS_STRONG_INTRA_SMOOTHING_SHIFT,
                               VENC_580_H265_SPS_STRONG_INTRA_SMOOTHING_MASK) ==
            Ps.StrongIntraSmoothing);
      CHECK(venc_reg_field_get(P, VENC_580_H265_PPS_DEPENDENT_SLICE_EN_SHIFT,
                               VENC_580_H265_PPS_DEPENDENT_SLICE_EN_MASK) ==
            Ps.DependentSliceSegments);
      CHECK(venc_reg_field_get(P, VENC_580_H265_PPS_OUTPUT_FLAG_PRESENT_SHIFT,
                               VENC_580_H265_PPS_OUTPUT_FLAG_PRESENT_MASK) ==
            Ps.OutputFlagPresent);
      CHECK(venc_reg_field_get(P, VENC_580_H265_PPS_NUM_EXTRA_SLICE_HDR_BITS_SHIFT,
                               VENC_580_H265_PPS_NUM_EXTRA_SLICE_HDR_BITS_MASK) ==
            Ps.NumExtraSliceHeaderBits);
      CHECK(venc_reg_field_get(P, VENC_580_H265_PPS_SIGN_DATA_HIDING_SHIFT,
                               VENC_580_H265_PPS_SIGN_DATA_HIDING_MASK) ==
            Ps.SignDataHiding);
      CHECK(venc_reg_field_get(P, VENC_580_H265_PPS_CABAC_INIT_PRESENT_SHIFT,
                               VENC_580_H265_PPS_CABAC_INIT_PRESENT_MASK) ==
            Ps.CabacInitPresent);
      CHECK(venc_reg_field_get(P, VENC_580_H265_PPS_INIT_QP_SHIFT,
                               VENC_580_H265_PPS_INIT_QP_MASK) == Ps.PicInitQp);
      CHECK(venc_reg_field_get(P, VENC_580_H265_PPS_CU_QP_DELTA_EN_SHIFT,
                               VENC_580_H265_PPS_CU_QP_DELTA_EN_MASK) ==
            Ps.CuQpDeltaEnabled);
      CHECK(venc_reg_field_get(P, VENC_580_H265_PPS_SLICE_CHROMA_QP_OFFSETS_SHIFT,
                               VENC_580_H265_PPS_SLICE_CHROMA_QP_OFFSETS_MASK) ==
            Ps.SliceChromaQpOffsetsPresent);
      CHECK(venc_reg_field_get(P, VENC_580_H265_PPS_LF_ACROSS_SLICES_SHIFT,
                               VENC_580_H265_PPS_LF_ACROSS_SLICES_MASK) ==
            Ps.LoopFilterAcrossSlices);
      CHECK(venc_reg_field_get(P, VENC_580_H265_PPS_DEBLOCK_OVERRIDE_EN_SHIFT,
                               VENC_580_H265_PPS_DEBLOCK_OVERRIDE_EN_MASK) ==
            Ps.DeblockingOverrideEnabled);
      CHECK(venc_reg_field_get(P, VENC_580_H265_PPS_LISTS_MOD_PRESENT_SHIFT,
                               VENC_580_H265_PPS_LISTS_MOD_PRESENT_MASK) ==
            Ps.ListsModificationPresent);
      CHECK(venc_reg_field_get(P, VENC_580_H265_PPS_SLICE_HDR_EXT_PRESENT_SHIFT,
                               VENC_580_H265_PPS_SLICE_HDR_EXT_PRESENT_MASK) ==
            Ps.SliceHeaderExtensionPresent);
      CHECK(venc_reg_field_get(P, VENC_580_H265_PPS_CU_QP_DELTA_DEPTH_SHIFT,
                               VENC_580_H265_PPS_CU_QP_DELTA_DEPTH_MASK) ==
            Ps.DiffCuQpDeltaDepth);
      CHECK(venc_reg_field_get(P, VENC_580_H265_PPS_LF_ACROSS_TILES_SHIFT,
                               VENC_580_H265_PPS_LF_ACROSS_TILES_MASK) ==
            Ps.LoopFilterAcrossTiles);
   }
}

typedef struct REG_FIELD_CASE {
   const char  *Name;
   size_t       Offset;       /* 要置的字段在 VENC_H265_PS 里的偏移 */
   int          HasField;     /* 0 时不置任何字段 */
   uint32_t     Value;
   uint32_t     Sps;
   uint32_t     Pps;
} REG_FIELD_CASE;

#define FIELD_FULL(f, s, p) \
   { #f, offsetof(VENC_H265_PS, f), 1, 0xFFFFFFFFu, s, p }

static void
test_ps_regs_fields (void)
{
   /* 一行只置一个字段，其余全为 0；NUM_LT_REF_PIC（bit 9～14）在任何一行都是 0。 */
   static const REG_FIELD_CASE Cases[] = {
      FIELD_FULL(SaoEnabled,                  0x00000001u, 0u),
      FIELD_FULL(NumShortTermRefPicSets,      0x000000FEu, 0u),
      FIELD_FULL(LongTermRefsPresent,         0x00000100u, 0u),
      FIELD_FULL(TemporalMvpEnabled,          0x00008000u, 0u),
      FIELD_FULL(Log2MaxPocLsbMinus4,         0x000F0000u, 0u),
      FIELD_FULL(StrongIntraSmoothing,        0x00100000u, 0u),
      FIELD_FULL(DependentSliceSegments,      0u, 0x00000001u),
      FIELD_FULL(OutputFlagPresent,           0u, 0x00000002u),
      FIELD_FULL(NumExtraSliceHeaderBits,     0u, 0x0000001Cu),
      FIELD_FULL(SignDataHiding,              0u, 0x00000020u),
      FIELD_FULL(CabacInitPresent,            0u, 0x00000040u),
      FIELD_FULL(PicInitQp,                   0u, 0x00001F80u),
      FIELD_FULL(CuQpDeltaEnabled,            0u, 0x00002000u),
      FIELD_FULL(SliceChromaQpOffsetsPresent, 0u, 0x00004000u),
      FIELD_FULL(LoopFilterAcrossSlices,      0u, 0x00008000u),
      FIELD_FULL(DeblockingOverrideEnabled,   0u, 0x00010000u),
      FIELD_FULL(ListsModificationPresent,    0u, 0x00020000u),
      FIELD_FULL(SliceHeaderExtensionPresent, 0u, 0x00040000u),
      FIELD_FULL(DiffCuQpDeltaDepth,          0u, 0x00180000u),
      FIELD_FULL(LoopFilterAcrossTiles,       0u, 0x00200000u),
      { "PicInitQp=26", offsetof(VENC_H265_PS, PicInitQp), 1, 26u,
        0u, 0x00000D00u },
      { "Log2MaxPocLsbMinus4=12", offsetof(VENC_H265_PS, Log2MaxPocLsbMinus4),
        1, 12u, 0x000C0000u, 0u },
      { "zero", 0u, 0, 0u, 0u, 0u },
   };
   size_t I;

   CHECK(sizeof(Cases) / sizeof(Cases[0]) == 23u);

   for (I = 0; I < sizeof(Cases) / sizeof(Cases[0]); I++) {
      const REG_FIELD_CASE *C = &Cases[I];
      VENC_H265_PS Ps;
      VENC_H265_PS_REGS Regs;

      memset(&Ps, 0, sizeof(Ps));
      if (C->HasField)
         memcpy((uint8_t *)&Ps + C->Offset, &C->Value, sizeof(C->Value));
      memset(&Regs, 0xA5, sizeof(Regs));
      venc_h265_ps_regs(&Ps, &Regs);
      if (Regs.Sps != C->Sps || Regs.Pps != C->Pps)
         printf("ps_regs field %s: sps 0x%08X pps 0x%08X, expect 0x%08X 0x%08X\n",
                C->Name, Regs.Sps, Regs.Pps, C->Sps, C->Pps);
      CHECK(Regs.Sps == C->Sps);
      CHECK(Regs.Pps == C->Pps);
   }
}

#undef FIELD_FULL

int
main (void)
{
   test_level_for_size();
   test_level_valid();
   test_level_select();
   test_ps_reason_names();
   test_ps_constants();
   test_ps_init();
   test_ps_init_rejects();
   test_write_headers();
   test_write_headers_rejects();
   test_regs_macros();
   test_ps_regs();
   test_ps_regs_fields();

   if (failures != 0) {
      printf("venc_h265_ps: %d failure(s)\n", failures);
      return 1;
   }
   printf("venc_h265_ps: all passed\n");
   return 0;
}
