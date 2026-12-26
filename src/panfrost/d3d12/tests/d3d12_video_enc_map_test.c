/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 * 文档：VID-D12V-ENCX
 */

/*
 * D3D12 编码枚举的换算与参考帧管理的同名包装（d3d12_video_enc_map.c）的单测（模块
 * 文档 rk3588gpu-win/docs/video/d3d12-video/encode-ext/）；用例从
 * src/rockchip/venc/venc_ext_test.c 原样搬来。
 *
 * level 与码率模式的换算、参数的换算与拒绝、按尺寸取 level、一帧的换算与拒绝、
 * mesa 依次试的六组 HEVC 配置、每个不受支持的枚举取值；长期参考的会话状态与 HEVC
 * 解码图像缓冲的参考核对经同名包装走一遍，核编码库的中立原因码换回 VENC_D3D12_*
 * 之后码、字段与取值不变。另补一例：换算里"计数非 0 而数组指针为空"的 INPUT。
 * 全部在进程内运行，不建设备、不访问硬件。
 */

#include <stdio.h>
#include <string.h>

#include "d3d12_video_enc_map.h"

static int failures;

#define CHECK(cond) do {                                              \
   if (!(cond)) {                                                     \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
      failures++;                                                     \
   }                                                                  \
} while (0)

/* ===================== D3D12 编码枚举的换算 ===================== */

/*
 * 期望值取自 D3D12 头里的枚举（各枚举的起始行与取值见 reference.md 的"D3D12 编码
 * 枚举的换算"一节）与 D3D12 规范第 6.0.0、6.0.1 节的期望值。典型配置的形状照 mesa
 * 的 MFT：IPPP 时 POC 类型 2、POC 位宽比帧号位宽多 1；HEVC 的六组配置逐组抄 mesa
 * 的能力探测（d3d12_video_screen.cpp 的 d3d12_video_encode_get_hevc_codec_support）。
 */

/* 核一次拒绝：原因码、字段名与取值都要对上。 */
static void
d12_expect (const char *Name, uint32_t Ret, const VENC_D3D12_ERROR *E,
            uint32_t Code, const char *Field, uint32_t Value)
{
   if (Ret != Code) {
      printf("FAIL %s: %s (%u), want %s (%u)\n", Name,
             venc_d3d12_reason_name(Ret), Ret,
             venc_d3d12_reason_name(Code), Code);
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

/* 一组典型配置：High、CABAC、8×8 变换、POC 类型 2、帧号 8 位、POC 9 位、PPS 0。 */
static void
d12_h264_config (VENC_D3D12_H264_CONFIG *Cfg)
{
   memset(Cfg, 0, sizeof(*Cfg));
   Cfg->Profile = VENC_D3D12_H264_PROFILE_HIGH;
   Cfg->Level = VENC_D3D12_H264_LEVEL_31;
   Cfg->ConfigurationFlags = VENC_D3D12_H264_FLAG_CABAC_ENCODING |
                             VENC_D3D12_H264_FLAG_ADAPTIVE_8X8_TRANSFORM;
   Cfg->DirectModeConfig = VENC_D3D12_H264_DIRECT_SPATIAL;
   Cfg->DisableDeblockingFilterConfig = VENC_D3D12_H264_DEBLOCK_ALL;
   Cfg->SubregionLayoutMode = VENC_D3D12_SUBREGION_FULL_FRAME;
   Cfg->GOPLength = 60u;
   Cfg->PPicturePeriod = 1u;
   Cfg->PicOrderCntType = 2u;
   Cfg->Log2MaxFrameNumMinus4 = 4u;
   Cfg->Log2MaxPocLsbMinus4 = 5u;
   Cfg->PpsId = 0u;
}

/* 一组典型配置：Main、4 档、MAIN tier、SAO、CU 8～64、TU 4～32、深度 0/0、
 * 1920×1080。 */
static void
d12_hevc_config (VENC_D3D12_HEVC_CONFIG *Cfg)
{
   memset(Cfg, 0, sizeof(*Cfg));
   Cfg->Profile = VENC_D3D12_HEVC_PROFILE_MAIN;
   Cfg->Level = VENC_D3D12_HEVC_LEVEL_4;
   Cfg->Tier = VENC_D3D12_HEVC_TIER_MAIN;
   Cfg->ConfigurationFlags = VENC_D3D12_HEVC_FLAG_ENABLE_SAO_FILTER;
   Cfg->MinLumaCodingUnitSize = VENC_D3D12_HEVC_CU_8X8;
   Cfg->MaxLumaCodingUnitSize = VENC_D3D12_HEVC_CU_64X64;
   Cfg->MinLumaTransformUnitSize = VENC_D3D12_HEVC_TU_4X4;
   Cfg->MaxLumaTransformUnitSize = VENC_D3D12_HEVC_TU_32X32;
   Cfg->MaxTransformHierarchyDepthInter = VENC_H265_MAX_TR_DEPTH;
   Cfg->MaxTransformHierarchyDepthIntra = VENC_H265_MAX_TR_DEPTH;
   Cfg->SubregionLayoutMode = VENC_D3D12_SUBREGION_FULL_FRAME;
   Cfg->GOPLength = 60u;
   Cfg->PPicturePeriod = 1u;
   Cfg->Log2MaxPocLsbMinus4 = 4u;
   Cfg->Width = 1920u;
   Cfg->Height = 1080u;
}

/* level 与码率模式的换算：每一档的 idc、超出上限的两档拒绝、按尺寸取的四个值。 */
static void
test_d3d12_levels (void)
{
   static const uint32_t h264_idc[] = {
      10u, 11u, 11u, 12u, 13u, 20u, 21u, 22u, 30u, 31u,
      32u, 40u, 41u, 42u, 50u, 51u, 52u,
   };
   static const uint32_t hevc_idc[] = {
      30u, 60u, 63u, 90u, 93u, 120u, 123u, 150u, 153u, 156u, 180u,
   };
   VENC_D3D12_ERROR E;
   uint32_t I;
   uint32_t Idc;
   uint32_t Level;

   for (I = 0u; I < (uint32_t)(sizeof(h264_idc) / sizeof(h264_idc[0])); I++) {
      Idc = 0u;
      CHECK(venc_d3d12_h264_level_idc(I, &Idc, &E) == VENC_D3D12_OK);
      if (Idc != h264_idc[I]) {
         printf("FAIL h264 level %u -> %u, want %u\n", I, Idc, h264_idc[I]);
         failures++;
      }
   }
   /* 表里的两个边界：16 是 5.2（52），17～19 是 6、6.1、6.2，超出库的上限。 */
   Idc = 0u;
   CHECK(venc_d3d12_h264_level_idc(VENC_D3D12_H264_LEVEL_52, &Idc, &E) ==
         VENC_D3D12_OK);
   CHECK(Idc == 52u);
   for (I = 17u; I <= 19u; I++) {
      Idc = 0u;
      d12_expect("h264 level over", venc_d3d12_h264_level_idc(I, &Idc, &E), &E,
                 VENC_D3D12_REJ_LEVEL, "level", I);
      CHECK(Idc == 0u);
   }

   for (I = 0u; I < (uint32_t)(sizeof(hevc_idc) / sizeof(hevc_idc[0])); I++) {
      Idc = 0u;
      CHECK(venc_d3d12_hevc_level_idc(I, &Idc, &E) == VENC_D3D12_OK);
      if (Idc != hevc_idc[I]) {
         printf("FAIL hevc level %u -> %u, want %u\n", I, Idc, hevc_idc[I]);
         failures++;
      }
   }
   Idc = 0u;
   CHECK(venc_d3d12_hevc_level_idc(VENC_D3D12_HEVC_LEVEL_6, &Idc, &E) ==
         VENC_D3D12_OK);
   CHECK(Idc == 180u);
   for (I = 11u; I <= 12u; I++) {
      Idc = 0u;
      d12_expect("hevc level over", venc_d3d12_hevc_level_idc(I, &Idc, &E), &E,
                 VENC_D3D12_REJ_LEVEL, "level", I);
      CHECK(Idc == 0u);
   }

   /* 按尺寸取最小的一档：1920×1080 是 4 档（H.264 枚举 11、HEVC 枚举 5），
    * 4096×2304 是 5.2 与 6（枚举 16、10）。 */
   Level = 0u;
   CHECK(venc_d3d12_h264_level_for_size(1920u, 1080u, &Level, &E) ==
         VENC_D3D12_OK);
   CHECK(Level == VENC_D3D12_H264_LEVEL_4);
   Level = 0u;
   CHECK(venc_d3d12_h264_level_for_size(4096u, 2304u, &Level, &E) ==
         VENC_D3D12_OK);
   CHECK(Level == VENC_D3D12_H264_LEVEL_52);
   Level = 0u;
   CHECK(venc_d3d12_hevc_level_for_size(1920u, 1080u, &Level, &E) ==
         VENC_D3D12_OK);
   CHECK(Level == VENC_D3D12_HEVC_LEVEL_4);
   Level = 0u;
   CHECK(venc_d3d12_hevc_level_for_size(4096u, 2304u, &Level, &E) ==
         VENC_D3D12_OK);
   CHECK(Level == VENC_D3D12_HEVC_LEVEL_6);

   /* 入参为空：出参与 Err 之外的两个指针。 */
   d12_expect("level idc null", venc_d3d12_h264_level_idc(0u, NULL, &E), &E,
              VENC_D3D12_REJ_INPUT, "level_idc", 0u);
   d12_expect("level size zero", venc_d3d12_h264_level_for_size(0u, 1080u,
                                                               &Level, &E), &E,
              VENC_D3D12_REJ_INPUT, "width", 0u);
}

/* 码率模式：CQP 3、CBR 0、VBR 1；ABSOLUTE_QP_MAP 与 QVBR 拒绝。 */
static void
test_d3d12_rc_modes (void)
{
   VENC_D3D12_ERROR E;
   uint32_t Mode;

   Mode = 0xFFFFFFFFu;
   CHECK(venc_d3d12_rc_mode(VENC_D3D12_RC_CQP, &Mode, &E) == VENC_D3D12_OK);
   CHECK(Mode == VENC_RC_MODE_CQP);
   Mode = 0xFFFFFFFFu;
   CHECK(venc_d3d12_rc_mode(VENC_D3D12_RC_CBR, &Mode, &E) == VENC_D3D12_OK);
   CHECK(Mode == VENC_RC_MODE_CBR);
   Mode = 0xFFFFFFFFu;
   CHECK(venc_d3d12_rc_mode(VENC_D3D12_RC_VBR, &Mode, &E) == VENC_D3D12_OK);
   CHECK(Mode == VENC_RC_MODE_PEAK_VBR);
   /* 绝对 QP 图换成与 CQP 相同的固定 QP 模式：块 QP 由 ROI 配置块决定。 */
   Mode = 0xFFFFFFFFu;
   CHECK(venc_d3d12_rc_mode(VENC_D3D12_RC_ABSOLUTE_QP_MAP, &Mode, &E) ==
         VENC_D3D12_OK);
   CHECK(Mode == VENC_RC_MODE_CQP);
   CHECK(E.Code == VENC_D3D12_OK && E.Field == NULL && E.Value == 0u);
   d12_expect("rc qvbr", venc_d3d12_rc_mode(VENC_D3D12_RC_QVBR, &Mode, &E), &E,
              VENC_D3D12_REJ_RC_MODE, "RateControlMode", VENC_D3D12_RC_QVBR);
}

/* H.264 参数集的换算：换算表的每一组、典型配置的两个寄存器。 */
static void
test_d3d12_h264_ps (void)
{
   VENC_D3D12_H264_CONFIG Cfg;
   VENC_H264_EXT_PS Ext;
   VENC_H264_PS Ps;
   VENC_H264_EXT_ERROR PsErr;
   VENC_H264_PS_REGS Regs;
   VENC_D3D12_ERROR E;
   uint32_t I;

   /* profile：MAIN 换 77、HIGH 换 100；HIGH_10 拒绝。 */
   d12_h264_config(&Cfg);
   Cfg.Profile = VENC_D3D12_H264_PROFILE_MAIN;
   Cfg.ConfigurationFlags = VENC_D3D12_H264_FLAG_CABAC_ENCODING;
   CHECK(venc_d3d12_h264_ps(&Cfg, &Ext, &E) == VENC_D3D12_OK);
   CHECK(Ext.Profile == VENC_H264_PROFILE_MAIN);
   Cfg.Profile = VENC_D3D12_H264_PROFILE_HIGH;
   CHECK(venc_d3d12_h264_ps(&Cfg, &Ext, &E) == VENC_D3D12_OK);
   CHECK(Ext.Profile == VENC_H264_PROFILE_HIGH);
   Cfg.Profile = VENC_D3D12_H264_PROFILE_HIGH_10;
   memset(&Ext, 0xAA, sizeof(Ext));
   d12_expect("h264 profile", venc_d3d12_h264_ps(&Cfg, &Ext, &E), &E,
              VENC_D3D12_REJ_PROFILE, "profile",
              VENC_D3D12_H264_PROFILE_HIGH_10);
   CHECK(Ext.Profile == 0u);

   /* 三个标志位各一例；0x2 只在 HIGH，0x1 也收。 */
   d12_h264_config(&Cfg);
   Cfg.ConfigurationFlags = VENC_D3D12_H264_FLAG_CONSTRAINED_INTRAPREDICTION;
   CHECK(venc_d3d12_h264_ps(&Cfg, &Ext, &E) == VENC_D3D12_OK);
   CHECK(Ext.ConstrainedIntra == 1u && Ext.EntropyCabac == 0u &&
         Ext.Transform8x8 == 0u);
   Cfg.ConfigurationFlags = VENC_D3D12_H264_FLAG_ADAPTIVE_8X8_TRANSFORM;
   CHECK(venc_d3d12_h264_ps(&Cfg, &Ext, &E) == VENC_D3D12_OK);
   CHECK(Ext.Transform8x8 == 1u);
   Cfg.ConfigurationFlags = VENC_D3D12_H264_FLAG_CABAC_ENCODING;
   CHECK(venc_d3d12_h264_ps(&Cfg, &Ext, &E) == VENC_D3D12_OK);
   CHECK(Ext.EntropyCabac == 1u);
   /* MAIN 加 8×8 变换、0x8、未定义位 0x100 各拒绝。 */
   Cfg.Profile = VENC_D3D12_H264_PROFILE_MAIN;
   Cfg.ConfigurationFlags = VENC_D3D12_H264_FLAG_ADAPTIVE_8X8_TRANSFORM;
   d12_expect("h264 8x8 main", venc_d3d12_h264_ps(&Cfg, &Ext, &E), &E,
              VENC_D3D12_REJ_FLAG, "ConfigurationFlags",
              VENC_D3D12_H264_FLAG_ADAPTIVE_8X8_TRANSFORM);
   Cfg.Profile = VENC_D3D12_H264_PROFILE_HIGH;
   Cfg.ConfigurationFlags = 0x8u;
   d12_expect("h264 flag 8", venc_d3d12_h264_ps(&Cfg, &Ext, &E), &E,
              VENC_D3D12_REJ_FLAG, "ConfigurationFlags", 0x8u);
   Cfg.ConfigurationFlags = 0x100u;
   d12_expect("h264 flag 100", venc_d3d12_h264_ps(&Cfg, &Ext, &E), &E,
              VENC_D3D12_REJ_FLAG, "ConfigurationFlags", 0x100u);

   /* 直接预测：三种都收，3 拒绝。 */
   d12_h264_config(&Cfg);
   for (I = 0u; I <= VENC_D3D12_H264_DIRECT_SPATIAL; I++) {
      Cfg.DirectModeConfig = I;
      CHECK(venc_d3d12_h264_ps(&Cfg, &Ext, &E) == VENC_D3D12_OK);
   }
   Cfg.DirectModeConfig = 3u;
   d12_expect("h264 direct", venc_d3d12_h264_ps(&Cfg, &Ext, &E), &E,
              VENC_D3D12_REJ_DIRECT, "DirectModeConfig", 3u);

   /* 去块：0、1、2 收，3～6 拒绝。 */
   d12_h264_config(&Cfg);
   for (I = VENC_D3D12_H264_DEBLOCK_ALL;
        I <= VENC_D3D12_H264_DEBLOCK_SLICE_BOUNDARIES; I++) {
      Cfg.DisableDeblockingFilterConfig = I;
      CHECK(venc_d3d12_h264_ps(&Cfg, &Ext, &E) == VENC_D3D12_OK);
   }
   for (I = 3u; I <= 6u; I++) {
      Cfg.DisableDeblockingFilterConfig = I;
      d12_expect("h264 deblock", venc_d3d12_h264_ps(&Cfg, &Ext, &E), &E,
                 VENC_D3D12_REJ_DEBLOCK, "DisableDeblockingFilterConfig", I);
   }

   /* 子区域：只收 FULL_FRAME，1～4 拒绝。 */
   d12_h264_config(&Cfg);
   for (I = 1u; I <= 4u; I++) {
      Cfg.SubregionLayoutMode = I;
      d12_expect("h264 subregion", venc_d3d12_h264_ps(&Cfg, &Ext, &E), &E,
                 VENC_D3D12_REJ_SUBREGION, "FrameSubregionLayoutMode", I);
   }

   /* GOP：PPicturePeriod 1 通过（上游 MFT 的 GOP 30/1）；PPicturePeriod 0 只在
    * GOPLength 1（全帧内，规范的 "A=1; B=0 => IIIIIIIII..."）时通过，取开发板实测的
    * 探测输入 {GOPLength 1, PPicturePeriod 0, POC 类型 0, 两个长度位 0}；GOPLength
    * 60 按 GOPLength 拒绝，GOPLength 0（无限 GOP 要求 PPicturePeriod 大于 0）按
    * PPicturePeriod 拒绝；PPicturePeriod
    * 2、POC 类型 1、两个长度位 13 拒绝。 */
   d12_h264_config(&Cfg);
   Cfg.GOPLength = 30u;
   Cfg.PPicturePeriod = 1u;
   CHECK(venc_d3d12_h264_ps(&Cfg, &Ext, &E) == VENC_D3D12_OK);
   d12_h264_config(&Cfg);
   Cfg.GOPLength = 1u;
   Cfg.PPicturePeriod = 0u;
   Cfg.PicOrderCntType = 0u;
   Cfg.Log2MaxFrameNumMinus4 = 0u;
   Cfg.Log2MaxPocLsbMinus4 = 0u;
   CHECK(venc_d3d12_h264_ps(&Cfg, &Ext, &E) == VENC_D3D12_OK);
   CHECK(E.Code == VENC_D3D12_OK && Ext.Log2MaxFrameNumMinus4 == 0u &&
         Ext.Log2MaxPocLsbMinus4 == 0u && Ext.PocType == 0u);
   Cfg.GOPLength = 60u;
   d12_expect("h264 all intra gop 60", venc_d3d12_h264_ps(&Cfg, &Ext, &E), &E,
              VENC_D3D12_REJ_GOP, "GOPLength", 60u);
   Cfg.GOPLength = 0u;
   d12_expect("h264 infinite gop 0", venc_d3d12_h264_ps(&Cfg, &Ext, &E), &E,
              VENC_D3D12_REJ_GOP, "PPicturePeriod", 0u);
   Cfg.GOPLength = 1u;
   Cfg.PPicturePeriod = 2u;
   d12_expect("h264 gop 2", venc_d3d12_h264_ps(&Cfg, &Ext, &E), &E,
              VENC_D3D12_REJ_GOP, "PPicturePeriod", 2u);
   d12_h264_config(&Cfg);
   Cfg.PicOrderCntType = 1u;
   d12_expect("h264 poc type", venc_d3d12_h264_ps(&Cfg, &Ext, &E), &E,
              VENC_D3D12_REJ_GOP, "pic_order_cnt_type", 1u);
   d12_h264_config(&Cfg);
   Cfg.Log2MaxPocLsbMinus4 = 13u;
   d12_expect("h264 log2 poc", venc_d3d12_h264_ps(&Cfg, &Ext, &E), &E,
              VENC_D3D12_REJ_GOP, "log2_max_pic_order_cnt_lsb_minus4", 13u);
   Cfg.Log2MaxPocLsbMinus4 = 5u;
   Cfg.Log2MaxFrameNumMinus4 = 13u;
   d12_expect("h264 log2 frame", venc_d3d12_h264_ps(&Cfg, &Ext, &E), &E,
              VENC_D3D12_REJ_GOP, "log2_max_frame_num_minus4", 13u);

   /* 典型配置：换算出的十六个字段，再交外部参数集入口，核两个寄存器。 */
   d12_h264_config(&Cfg);
   Cfg.PpsId = 0u;
   CHECK(venc_d3d12_h264_ps(&Cfg, &Ext, &E) == VENC_D3D12_OK);
   CHECK(E.Code == VENC_D3D12_OK && E.Field == NULL && E.Value == 0u);
   CHECK(Ext.Profile == 100u);
   CHECK(Ext.PocType == 2u);
   CHECK(Ext.Log2MaxFrameNumMinus4 == 4u);
   CHECK(Ext.Log2MaxPocLsbMinus4 == 5u);
   CHECK(Ext.EntropyCabac == 1u);
   CHECK(Ext.Transform8x8 == 1u);
   CHECK(Ext.ConstrainedIntra == 0u);
   CHECK(Ext.Direct8x8 == 1u);
   CHECK(Ext.NumRefIdxL0 == 1u && Ext.NumRefIdxL1 == 1u);
   CHECK(Ext.PicInitQp == 26u);
   CHECK(Ext.ChromaQpOffset == 0 && Ext.SecondChromaQpOffset == 0);
   CHECK(Ext.WeightedPred == 0u);
   CHECK(Ext.DeblockPresent == 1u);
   CHECK(Ext.PpsId == 0u);
   CHECK(venc_h264_ext_ps(&Ext, 1920u, 1080u, &Ps, &PsErr) ==
         VENC_H264_EXT_OK);
   venc_h264_ps_regs(&Ps, &Regs);
   CHECK(Regs.Sps == 0x000000B4u);
   CHECK(Regs.Pps == 0x01000D03u);

   /* Ext 可为 NULL：只判支持与否。 */
   CHECK(venc_d3d12_h264_ps(&Cfg, NULL, &E) == VENC_D3D12_OK);
   d12_expect("h264 cfg null", venc_d3d12_h264_ps(NULL, &Ext, &E), &E,
              VENC_D3D12_REJ_INPUT, "cfg", 0u);
}

/* HEVC 参数集的换算、mesa 的六组配置与典型配置的两个寄存器。 */
static void
test_d3d12_hevc_ps (void)
{
   /* mesa 依次试的六组：CU、TU 与两个深度逐组抄 d3d12_video_screen.cpp。 */
   static const struct {
      uint32_t CuMin, CuMax, TuMin, TuMax;
      uint32_t DepthInter, DepthIntra;
      uint32_t Code;
      const char *Field;
      uint32_t Value;
   } mesa[] = {
      { VENC_D3D12_HEVC_CU_16X16, VENC_D3D12_HEVC_CU_32X32,
        VENC_D3D12_HEVC_TU_4X4, VENC_D3D12_HEVC_TU_32X32, 3u, 3u,
        VENC_D3D12_REJ_CU, "MinLumaCodingUnitSize", VENC_D3D12_HEVC_CU_16X16 },
      { VENC_D3D12_HEVC_CU_8X8, VENC_D3D12_HEVC_CU_32X32,
        VENC_D3D12_HEVC_TU_4X4, VENC_D3D12_HEVC_TU_32X32, 3u, 3u,
        VENC_D3D12_REJ_CU, "MaxLumaCodingUnitSize", VENC_D3D12_HEVC_CU_32X32 },
      { VENC_D3D12_HEVC_CU_8X8, VENC_D3D12_HEVC_CU_32X32,
        VENC_D3D12_HEVC_TU_4X4, VENC_D3D12_HEVC_TU_32X32, 0u, 0u,
        VENC_D3D12_REJ_CU, "MaxLumaCodingUnitSize", VENC_D3D12_HEVC_CU_32X32 },
      { VENC_D3D12_HEVC_CU_8X8, VENC_D3D12_HEVC_CU_32X32,
        VENC_D3D12_HEVC_TU_4X4, VENC_D3D12_HEVC_TU_32X32, 2u, 2u,
        VENC_D3D12_REJ_CU, "MaxLumaCodingUnitSize", VENC_D3D12_HEVC_CU_32X32 },
      { VENC_D3D12_HEVC_CU_8X8, VENC_D3D12_HEVC_CU_64X64,
        VENC_D3D12_HEVC_TU_4X4, VENC_D3D12_HEVC_TU_32X32, 2u, 2u,
        VENC_D3D12_REJ_TR_DEPTH, "max_transform_hierarchy_depth_inter", 2u },
      { VENC_D3D12_HEVC_CU_8X8, VENC_D3D12_HEVC_CU_64X64,
        VENC_D3D12_HEVC_TU_4X4, VENC_D3D12_HEVC_TU_32X32, 4u, 4u,
        VENC_D3D12_REJ_TR_DEPTH, "max_transform_hierarchy_depth_inter", 4u },
   };
   VENC_D3D12_HEVC_CONFIG Cfg;
   VENC_H265_EXT_PS Ext;
   VENC_H265_PS Ps;
   VENC_H265_EXT_ERROR PsErr;
   VENC_H265_PS_REGS Regs;
   VENC_D3D12_ERROR E;
   uint32_t I;

   /* profile、level、tier。 */
   d12_hevc_config(&Cfg);
   CHECK(venc_d3d12_hevc_ps(&Cfg, &Ext, &E) == VENC_D3D12_OK);
   CHECK(Ext.Profile == VENC_H265_PROFILE_MAIN);
   Cfg.Profile = VENC_D3D12_HEVC_PROFILE_MAIN10;
   d12_expect("hevc profile", venc_d3d12_hevc_ps(&Cfg, &Ext, &E), &E,
              VENC_D3D12_REJ_PROFILE, "profile",
              VENC_D3D12_HEVC_PROFILE_MAIN10);
   d12_hevc_config(&Cfg);
   Cfg.Level = VENC_D3D12_HEVC_LEVEL_61;
   d12_expect("hevc level", venc_d3d12_hevc_ps(&Cfg, &Ext, &E), &E,
              VENC_D3D12_REJ_LEVEL, "level", VENC_D3D12_HEVC_LEVEL_61);
   Cfg.Level = VENC_D3D12_HEVC_LEVEL_4;
   Cfg.Tier = VENC_D3D12_HEVC_TIER_HIGH;
   d12_expect("hevc tier", venc_d3d12_hevc_ps(&Cfg, &Ext, &E), &E,
              VENC_D3D12_REJ_TIER, "tier", VENC_D3D12_HEVC_TIER_HIGH);

   /* 配置标志：0x1、0x4、0x10 各一例、0x5 与 0x14 同时收；0x2、0x8、0x20、0x40 与
    * 未定义的 0x100 拒绝。0x10（AMP）只把 AmpEnabled 填 1，其余字段不变。 */
   d12_hevc_config(&Cfg);
   Cfg.ConfigurationFlags = VENC_D3D12_HEVC_FLAG_DISABLE_LOOP_FILTER_ACROSS_SLICES;
   CHECK(venc_d3d12_hevc_ps(&Cfg, &Ext, &E) == VENC_D3D12_OK);
   CHECK(Ext.LoopFilterAcrossSlices == 0u && Ext.SaoEnabled == 0u);
   Cfg.ConfigurationFlags = VENC_D3D12_HEVC_FLAG_ENABLE_SAO_FILTER;
   CHECK(venc_d3d12_hevc_ps(&Cfg, &Ext, &E) == VENC_D3D12_OK);
   CHECK(Ext.SaoEnabled == 1u && Ext.LoopFilterAcrossSlices == 1u);
   Cfg.ConfigurationFlags = VENC_D3D12_HEVC_FLAG_DISABLE_LOOP_FILTER_ACROSS_SLICES |
                            VENC_D3D12_HEVC_FLAG_ENABLE_SAO_FILTER;
   CHECK(venc_d3d12_hevc_ps(&Cfg, &Ext, &E) == VENC_D3D12_OK);
   CHECK(Ext.SaoEnabled == 1u && Ext.LoopFilterAcrossSlices == 0u);
   CHECK(Ext.AmpEnabled == 0u);
   Cfg.ConfigurationFlags = VENC_D3D12_HEVC_FLAG_USE_ASYMETRIC_MOTION_PARTITION;
   CHECK(venc_d3d12_hevc_ps(&Cfg, &Ext, &E) == VENC_D3D12_OK);
   CHECK(Ext.AmpEnabled == 1u && Ext.SaoEnabled == 0u &&
         Ext.LoopFilterAcrossSlices == 1u);
   Cfg.ConfigurationFlags = VENC_D3D12_HEVC_FLAG_ENABLE_SAO_FILTER |
                            VENC_D3D12_HEVC_FLAG_USE_ASYMETRIC_MOTION_PARTITION;
   CHECK(venc_d3d12_hevc_ps(&Cfg, &Ext, &E) == VENC_D3D12_OK);
   CHECK(Ext.AmpEnabled == 1u && Ext.SaoEnabled == 1u &&
         Ext.LoopFilterAcrossSlices == 1u);
   d12_hevc_config(&Cfg);
   /* 其余已定义与未定义的位逐个拒绝。 */
   {
      static const uint32_t bad_flags[] = { 0x2u, 0x8u, 0x20u, 0x40u, 0x100u };

      for (I = 0u; I < (uint32_t)(sizeof(bad_flags) / sizeof(bad_flags[0]));
           I++) {
         Cfg.ConfigurationFlags = bad_flags[I];
         d12_expect("hevc flags", venc_d3d12_hevc_ps(&Cfg, &Ext, &E), &E,
                    VENC_D3D12_REJ_FLAG, "ConfigurationFlags", bad_flags[I]);
      }
   }

   /* 子区域与 GOP。 */
   d12_hevc_config(&Cfg);
   for (I = 1u; I <= 4u; I++) {
      Cfg.SubregionLayoutMode = I;
      d12_expect("hevc subregion", venc_d3d12_hevc_ps(&Cfg, &Ext, &E), &E,
                 VENC_D3D12_REJ_SUBREGION, "FrameSubregionLayoutMode", I);
   }
   d12_hevc_config(&Cfg);
   Cfg.PPicturePeriod = 2u;
   d12_expect("hevc gop", venc_d3d12_hevc_ps(&Cfg, &Ext, &E), &E,
              VENC_D3D12_REJ_GOP, "PPicturePeriod", 2u);
   /* 全帧内：开发板实测的探测输入 {GOPLength 1, PPicturePeriod 0, POC 位宽 0}
    * 通过；PPicturePeriod 0 配 GOPLength 60 按 GOPLength 拒绝，配 GOPLength 0 按
    * PPicturePeriod 拒绝。 */
   Cfg.GOPLength = 1u;
   Cfg.PPicturePeriod = 0u;
   Cfg.Log2MaxPocLsbMinus4 = 0u;
   CHECK(venc_d3d12_hevc_ps(&Cfg, &Ext, &E) == VENC_D3D12_OK);
   CHECK(E.Code == VENC_D3D12_OK && Ext.Log2MaxPocLsbMinus4 == 0u);
   Cfg.GOPLength = 60u;
   d12_expect("hevc all intra gop 60", venc_d3d12_hevc_ps(&Cfg, &Ext, &E), &E,
              VENC_D3D12_REJ_GOP, "GOPLength", 60u);
   Cfg.GOPLength = 0u;
   d12_expect("hevc infinite gop 0", venc_d3d12_hevc_ps(&Cfg, &Ext, &E), &E,
              VENC_D3D12_REJ_GOP, "PPicturePeriod", 0u);
   Cfg.PPicturePeriod = 1u;
   Cfg.Log2MaxPocLsbMinus4 = 13u;
   d12_expect("hevc log2", venc_d3d12_hevc_ps(&Cfg, &Ext, &E), &E,
              VENC_D3D12_REJ_GOP, "log2_max_pic_order_cnt_lsb_minus4", 13u);

   /* CU 与 TU：每个"收"的尺寸各一例，其余组合拒绝。 */
   d12_hevc_config(&Cfg);
   Cfg.MinLumaCodingUnitSize = VENC_D3D12_HEVC_CU_16X16;
   d12_expect("hevc cu min", venc_d3d12_hevc_ps(&Cfg, &Ext, &E), &E,
              VENC_D3D12_REJ_CU, "MinLumaCodingUnitSize",
              VENC_D3D12_HEVC_CU_16X16);
   d12_hevc_config(&Cfg);
   Cfg.MaxLumaCodingUnitSize = VENC_D3D12_HEVC_CU_32X32;
   d12_expect("hevc cu max", venc_d3d12_hevc_ps(&Cfg, &Ext, &E), &E,
              VENC_D3D12_REJ_CU, "MaxLumaCodingUnitSize",
              VENC_D3D12_HEVC_CU_32X32);
   d12_hevc_config(&Cfg);
   Cfg.MinLumaTransformUnitSize = VENC_D3D12_HEVC_TU_8X8;
   d12_expect("hevc tu min", venc_d3d12_hevc_ps(&Cfg, &Ext, &E), &E,
              VENC_D3D12_REJ_TU, "MinLumaTransformUnitSize",
              VENC_D3D12_HEVC_TU_8X8);
   d12_hevc_config(&Cfg);
   Cfg.MaxLumaTransformUnitSize = VENC_D3D12_HEVC_TU_16X16;
   d12_expect("hevc tu max", venc_d3d12_hevc_ps(&Cfg, &Ext, &E), &E,
              VENC_D3D12_REJ_TU, "MaxLumaTransformUnitSize",
              VENC_D3D12_HEVC_TU_16X16);

   /* 两个变换层次深度：先判 inter。 */
   d12_hevc_config(&Cfg);
   Cfg.MaxTransformHierarchyDepthIntra = 1u;
   d12_expect("hevc depth intra", venc_d3d12_hevc_ps(&Cfg, &Ext, &E), &E,
              VENC_D3D12_REJ_TR_DEPTH, "max_transform_hierarchy_depth_intra", 1u);
   Cfg.MaxTransformHierarchyDepthInter = 1u;
   d12_expect("hevc depth both", venc_d3d12_hevc_ps(&Cfg, &Ext, &E), &E,
              VENC_D3D12_REJ_TR_DEPTH, "max_transform_hierarchy_depth_inter", 1u);

   /* mesa 的六组：全部拒绝，第 5、6 组是变换层次深度。 */
   for (I = 0u; I < (uint32_t)(sizeof(mesa) / sizeof(mesa[0])); I++) {
      d12_hevc_config(&Cfg);
      Cfg.ConfigurationFlags = 0u;
      Cfg.MinLumaCodingUnitSize = mesa[I].CuMin;
      Cfg.MaxLumaCodingUnitSize = mesa[I].CuMax;
      Cfg.MinLumaTransformUnitSize = mesa[I].TuMin;
      Cfg.MaxLumaTransformUnitSize = mesa[I].TuMax;
      Cfg.MaxTransformHierarchyDepthInter = mesa[I].DepthInter;
      Cfg.MaxTransformHierarchyDepthIntra = mesa[I].DepthIntra;
      d12_expect("mesa hevc", venc_d3d12_hevc_ps(&Cfg, &Ext, &E), &E,
                 mesa[I].Code, mesa[I].Field, mesa[I].Value);
   }

   /* 典型配置：编码宽高 1920×1080 与 ext-mf-sao 两个寄存器。 */
   d12_hevc_config(&Cfg);
   CHECK(venc_d3d12_hevc_ps(&Cfg, &Ext, &E) == VENC_D3D12_OK);
   CHECK(E.Code == VENC_D3D12_OK && E.Field == NULL && E.Value == 0u);
   CHECK(Ext.CodedWidth == 1920u && Ext.CodedHeight == 1080u);
   CHECK(Ext.Log2MaxPocLsbMinus4 == 4u);
   CHECK(Ext.SaoEnabled == 1u && Ext.LoopFilterAcrossSlices == 1u);
   CHECK(Ext.SliceChromaQpOffsetsPresent == 1u);
   CHECK(Ext.ListsModificationPresent == 0u);
   CHECK(Ext.StrongIntraSmoothing == 0u);
   CHECK(Ext.MaxTrDepthInter == VENC_H265_MAX_TR_DEPTH &&
         Ext.MaxTrDepthIntra == VENC_H265_MAX_TR_DEPTH);
   CHECK(venc_h265_ext_ps(&Ext, 1920u, 1080u, &Ps, &PsErr) ==
         VENC_H265_EXT_OK);
   venc_h265_ps_regs(&Ps, &Regs);
   CHECK(Regs.Sps == 0x00040001u);
   CHECK(Regs.Pps == 0x0020ED40u);

   /* 编码宽高按 8 对齐。 */
   Cfg.Width = 1918u;
   Cfg.Height = 1078u;
   CHECK(venc_d3d12_hevc_ps(&Cfg, &Ext, &E) == VENC_D3D12_OK);
   CHECK(Ext.CodedWidth == 1920u && Ext.CodedHeight == 1080u);

   CHECK(venc_d3d12_hevc_ps(&Cfg, NULL, &E) == VENC_D3D12_OK);
   d12_expect("hevc cfg null", venc_d3d12_hevc_ps(NULL, &Ext, &E), &E,
              VENC_D3D12_REJ_INPUT, "cfg", 0u);
}

/* 一帧的换算：IDR、P、P 不作参考、帧号的模、参考的下标与三组拒绝。 */
static void
d12_h264_pic (VENC_D3D12_H264_PIC *Pic)
{
   memset(Pic, 0, sizeof(*Pic));
   Pic->FrameType = VENC_D3D12_FRAME_P;
   Pic->UsedAsReference = VENC_D3D12_PIC_FLAG_USED_AS_REFERENCE;
   Pic->PictureOrderCountNumber = 2u;
   Pic->FrameDecodingOrderNumber = 1u;
   Pic->Log2MaxFrameNumMinus4 = 4u;
   Pic->List0ReferenceFramesCount = 1u;
   Pic->ReferenceFramesReconPictureDescriptorsCount = 1u;
   Pic->List0ReferenceFrame = 0u;
}

/* 给一帧填至多两条 MMCO（Op1 为 0 时只有一条）。 */
static void
ltr_mmco (VENC_D3D12_H264_FRAME *Frame, uint32_t Op0, uint32_t Param0,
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
 * 一次编码器会话里 H.264 长期参考状态的核对与推进（venc_d3d12_h264_ltr_check /
 * _next）：会话从空起，IDR 按片头的 long_term_reference_flag 重设，MMCO 2/3/4/5/6
 * 按 8.2.5.4 改长期帧索引与 MaxLongTermFrameIdx；本会话还没有 IDR 的 P 帧、以及引用
 * 本会话没有建立的长期帧索引的帧被拒。同一帧重录两遍时状态不推两格。
 */
static void
test_d3d12_h264_ltr_state (void)
{
   VENC_D3D12_H264_LTR Ltr;
   VENC_D3D12_H264_FRAME Frame;
   VENC_D3D12_ERROR E;

   /* 会话开始：没有长期帧索引，还没有 IDR。 */
   venc_d3d12_h264_ltr_reset(&Ltr);
   CHECK(Ltr.Frames == 0u && Ltr.MaxLongTermFrameIdxPlus1 == 0u &&
         Ltr.Established == 0u);

   /* 一次会话的第一帧是 P 帧：本会话没有 IDR，拒绝。 */
   memset(&Frame, 0, sizeof(Frame));
   Frame.FrameType = VENC_H264_FRAME_P;
   Frame.NonRef = 0u;
   Frame.FrameNum = 2u;
   Frame.Poc = 4u;
   d12_expect("ltr first frame", venc_d3d12_h264_ltr_check(&Ltr, &Frame, &E),
              &E, VENC_D3D12_REJ_SESSION, "FrameType", VENC_H264_FRAME_P);

   /* 带长期标记的 IDR：MaxLongTermFrameIdx = 0、长期帧索引 0 有图。 */
   Frame.FrameType = VENC_H264_FRAME_IDR;
   Frame.FrameNum = 0u;
   Frame.Poc = 0u;
   Frame.RefMark.LongTermReferenceFlag = 1u;
   CHECK(venc_d3d12_h264_ltr_check(&Ltr, &Frame, &E) == VENC_D3D12_OK);
   venc_d3d12_h264_ltr_next(&Ltr, &Frame);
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
   CHECK(venc_d3d12_h264_ltr_check(&Ltr, &Frame, &E) == VENC_D3D12_OK);
   venc_d3d12_h264_ltr_next(&Ltr, &Frame);
   CHECK(Ltr.Frames == 2u && Ltr.MaxLongTermFrameIdxPlus1 == 1u &&
         Ltr.Established == 0x1u);

   /* L1T2 的 T0 参考帧：MMCO [4:1, 6:0]，把索引 0 换成自己。 */
   Frame.FrameType = VENC_H264_FRAME_P;
   Frame.NonRef = 0u;
   Frame.FrameNum = 2u;
   Frame.Poc = 4u;
   ltr_mmco(&Frame, 4u, 1u, 6u, 0u);
   CHECK(venc_d3d12_h264_ltr_check(&Ltr, &Frame, &E) == VENC_D3D12_OK);
   venc_d3d12_h264_ltr_next(&Ltr, &Frame);
   CHECK(Ltr.Frames == 3u && Ltr.MaxLongTermFrameIdxPlus1 == 1u &&
         Ltr.Established == 0x1u);

   /* 同一帧重录一遍：状态不推两格。 */
   CHECK(venc_d3d12_h264_ltr_check(&Ltr, &Frame, &E) == VENC_D3D12_OK);
   venc_d3d12_h264_ltr_next(&Ltr, &Frame);
   CHECK(Ltr.Frames == 3u && Ltr.MaxLongTermFrameIdxPlus1 == 1u &&
         Ltr.Established == 0x1u);

   /* MMCO 6 的索引超出 MaxLongTermFrameIdx（索引 1，最大只有 0）：拒绝。 */
   {
      VENC_D3D12_H264_LTR Copy = Ltr;

      memset(&Frame, 0, sizeof(Frame));
      Frame.FrameType = VENC_H264_FRAME_P;
      Frame.FrameNum = 3u;
      Frame.Poc = 6u;
      ltr_mmco(&Frame, 6u, 1u, 0u, 0u);
      d12_expect("ltr mmco 6 past max",
                 venc_d3d12_h264_ltr_check(&Copy, &Frame, &E), &E,
                 VENC_D3D12_REJ_SESSION, "long_term_frame_idx", 1u);
      /* MMCO 2 指向没有建立的索引 1：拒绝。 */
      ltr_mmco(&Frame, 2u, 1u, 0u, 0u);
      d12_expect("ltr mmco 2 unset",
                 venc_d3d12_h264_ltr_check(&Copy, &Frame, &E), &E,
                 VENC_D3D12_REJ_SESSION, "long_term_pic_num", 1u);
      /* L0 修改指向没有建立的索引 1：拒绝（非参考帧也核）。 */
      memset(&Frame.RefMark, 0, sizeof(Frame.RefMark));
      Frame.NonRef = 1u;
      Frame.RefMark.L0Mod.Flag = 1u;
      Frame.RefMark.L0Mod.Idc = 2u;
      Frame.RefMark.L0Mod.Num = 1u;
      d12_expect("ltr l0 unset",
                 venc_d3d12_h264_ltr_check(&Copy, &Frame, &E), &E,
                 VENC_D3D12_REJ_SESSION, "long_term_pic_num", 1u);
   }

   /* MMCO 4 放大 MaxLongTermFrameIdx 之后，索引 1 才可建立；MMCO 5 清空全部。 */
   memset(&Frame, 0, sizeof(Frame));
   Frame.FrameType = VENC_H264_FRAME_P;
   Frame.FrameNum = 3u;
   Frame.Poc = 6u;
   ltr_mmco(&Frame, 4u, 2u, 6u, 1u);
   CHECK(venc_d3d12_h264_ltr_check(&Ltr, &Frame, &E) == VENC_D3D12_OK);
   venc_d3d12_h264_ltr_next(&Ltr, &Frame);
   CHECK(Ltr.MaxLongTermFrameIdxPlus1 == 2u && Ltr.Established == 0x3u);

   Frame.FrameNum = 4u;
   Frame.Poc = 8u;
   ltr_mmco(&Frame, 5u, 0u, 0u, 0u);
   CHECK(venc_d3d12_h264_ltr_check(&Ltr, &Frame, &E) == VENC_D3D12_OK);
   venc_d3d12_h264_ltr_next(&Ltr, &Frame);
   CHECK(Ltr.MaxLongTermFrameIdxPlus1 == 0u && Ltr.Established == 0u);
   /* 清空之后 MMCO 6 的索引 0 又超出 MaxLongTermFrameIdx：拒绝。 */
   Frame.FrameNum = 5u;
   Frame.Poc = 10u;
   ltr_mmco(&Frame, 6u, 0u, 0u, 0u);
   d12_expect("ltr mmco 6 after 5",
              venc_d3d12_h264_ltr_check(&Ltr, &Frame, &E), &E,
              VENC_D3D12_REJ_SESSION, "long_term_frame_idx", 0u);

   /* 不带长期标记的 IDR：MaxLongTermFrameIdx 回到"没有"，索引 0 不再有图。 */
   venc_d3d12_h264_ltr_reset(&Ltr);
   memset(&Frame, 0, sizeof(Frame));
   Frame.FrameType = VENC_H264_FRAME_IDR;
   CHECK(venc_d3d12_h264_ltr_check(&Ltr, &Frame, &E) == VENC_D3D12_OK);
   venc_d3d12_h264_ltr_next(&Ltr, &Frame);
   CHECK(Ltr.Frames == 1u && Ltr.MaxLongTermFrameIdxPlus1 == 0u &&
         Ltr.Established == 0u);

   /* 空指针：入参拒绝。 */
   d12_expect("ltr null", venc_d3d12_h264_ltr_check(NULL, &Frame, &E), &E,
              VENC_D3D12_REJ_INPUT, "ltr", 0u);
}

static void
test_d3d12_h264_frame (void)
{
   VENC_D3D12_H264_PIC Pic;
   VENC_D3D12_H264_FRAME Out;
   VENC_D3D12_ERROR E;

   /* IDR：不要参考，不作参考位为 1 时 NonRef 0。 */
   d12_h264_pic(&Pic);
   Pic.FrameType = VENC_D3D12_FRAME_IDR;
   Pic.FrameDecodingOrderNumber = 0u;
   Pic.PictureOrderCountNumber = 0u;
   Pic.List0ReferenceFramesCount = 0u;
   Pic.ReferenceFramesReconPictureDescriptorsCount = 0u;
   CHECK(venc_d3d12_h264_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   CHECK(Out.FrameType == VENC_H264_FRAME_IDR);
   CHECK(Out.NonRef == 0u);
   CHECK(Out.FrameNum == 0u && Out.Poc == 0u && Out.IdrPicId == 0u);
   CHECK(Out.RefDescriptorIndex == 0u);

   /* P 与不作参考的 P。 */
   d12_h264_pic(&Pic);
   CHECK(venc_d3d12_h264_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   CHECK(Out.FrameType == VENC_H264_FRAME_P);
   CHECK(Out.NonRef == 0u);
   CHECK(Out.FrameNum == 1u && Out.Poc == 2u && Out.RefDescriptorIndex == 0u);
   Pic.UsedAsReference = 0u;
   CHECK(venc_d3d12_h264_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   CHECK(Out.NonRef == 1u);
   CHECK(Out.FrameType == VENC_H264_FRAME_P);

   /* 帧号的模：300 按 256 回绕成 44。 */
   d12_h264_pic(&Pic);
   Pic.FrameDecodingOrderNumber = 300u;
   Pic.PictureOrderCountNumber = 300u;
   Pic.IdrPicId = 7u;
   Pic.List0ReferenceFrame = 0u;
   CHECK(venc_d3d12_h264_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   CHECK(Out.FrameNum == 44u);
   CHECK(Out.Poc == 300u && Out.IdrPicId == 7u);

   /* 非 IDR 的帧内帧（全帧内 GOP 的第 2 帧起，上游 MFT 的 GOP 跟踪给 I）：不要
    * 参考，帧号与 POC 正常换算；描述符表可以留着上一帧（主机管理的 DPB）；不作
    * 参考的 I 帧 NonRef 1；带 L0 参考拒绝。 */
   d12_h264_pic(&Pic);
   Pic.FrameType = VENC_D3D12_FRAME_I;
   Pic.List0ReferenceFramesCount = 0u;
   Pic.FrameDecodingOrderNumber = 3u;
   Pic.PictureOrderCountNumber = 6u;
   CHECK(venc_d3d12_h264_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   CHECK(Out.FrameType == VENC_H264_FRAME_I && Out.NonRef == 0u);
   CHECK(Out.FrameNum == 3u && Out.Poc == 6u && Out.RefDescriptorIndex == 0u);
   Pic.ReferenceFramesReconPictureDescriptorsCount = 0u;
   Pic.UsedAsReference = 0u;
   CHECK(venc_d3d12_h264_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   CHECK(Out.FrameType == VENC_H264_FRAME_I && Out.NonRef == 1u);
   Pic.List0ReferenceFramesCount = 1u;
   d12_expect("h264 i frame with ref", venc_d3d12_h264_frame(&Pic, &Out, &E),
              &E, VENC_D3D12_REJ_REF, "List0ReferenceFramesCount", 1u);

   /* B 帧、两个参考、时间层、参考标记、列表修改、QP 图、P 没有参考。 */
   d12_h264_pic(&Pic);
   Pic.FrameType = VENC_D3D12_FRAME_B;
   d12_expect("h264 b frame", venc_d3d12_h264_frame(&Pic, &Out, &E), &E,
              VENC_D3D12_REJ_FRAME_TYPE, "FrameType", VENC_D3D12_FRAME_B);
   d12_h264_pic(&Pic);
   Pic.List0ReferenceFramesCount = 2u;
   d12_expect("h264 two refs", venc_d3d12_h264_frame(&Pic, &Out, &E), &E,
              VENC_D3D12_REJ_REF, "List0ReferenceFramesCount", 2u);
   d12_h264_pic(&Pic);
   Pic.List1ReferenceFramesCount = 1u;
   d12_expect("h264 l1", venc_d3d12_h264_frame(&Pic, &Out, &E), &E,
              VENC_D3D12_REJ_REF, "List1ReferenceFramesCount", 1u);
   d12_h264_pic(&Pic);
   Pic.TemporalLayerIndex = 1u;
   d12_expect("h264 temporal", venc_d3d12_h264_frame(&Pic, &Out, &E), &E,
              VENC_D3D12_REJ_TEMPORAL, "TemporalLayerIndex", 1u);
   d12_h264_pic(&Pic);
   Pic.AdaptiveRefPicMarkingModeFlag = 1u;
   d12_expect("h264 marking", venc_d3d12_h264_frame(&Pic, &Out, &E), &E,
              VENC_D3D12_REJ_MARKING, "adaptive_ref_pic_marking_mode_flag", 1u);
   d12_h264_pic(&Pic);
   Pic.List0RefPicModificationsCount = 1u;
   d12_expect("h264 list mod", venc_d3d12_h264_frame(&Pic, &Out, &E), &E,
              VENC_D3D12_REJ_MARKING, "List0RefPicModificationsCount", 1u);
   d12_h264_pic(&Pic);
   Pic.QPMapValuesCount = 1u;
   d12_expect("h264 qp map", venc_d3d12_h264_frame(&Pic, &Out, &E), &E,
              VENC_D3D12_REJ_QP_MAP, "QPMapValuesCount", 1u);
   /* QP 图的项数：1920×1080 按 16×16 是 120 × 68 = 8160 项，等于期望值时通过；
    * 少一项拒绝；期望项数存在而不带图（0）也通过。 */
   d12_h264_pic(&Pic);
   Pic.QPMapValuesCount = 8160u;
   Pic.QPMapBlocks = 8160u;
   CHECK(venc_d3d12_h264_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   Pic.QPMapValuesCount = 8159u;
   d12_expect("h264 qp map count", venc_d3d12_h264_frame(&Pic, &Out, &E), &E,
              VENC_D3D12_REJ_QP_MAP, "QPMapValuesCount", 8159u);
   Pic.QPMapValuesCount = 0u;
   CHECK(venc_d3d12_h264_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   d12_h264_pic(&Pic);
   Pic.List0ReferenceFramesCount = 0u;
   d12_expect("h264 no ref", venc_d3d12_h264_frame(&Pic, &Out, &E), &E,
              VENC_D3D12_REJ_REF, "List0ReferenceFramesCount", 0u);

   /* 描述符表是主机管理的 DPB，条目数不限；参考由 L0 的下标在表里取。取值由上游
    * MFT 源码推出：参考 P 帧的描述符表里是上一帧与本帧两条，L0 一项、指向第 0
    * 条；上游 d3d12 驱动的 DPB 存储池是 17 张，表长按 17 再输入一次。两条描述符时
    * 的换算结果与一条时逐项相同。 */
   d12_h264_pic(&Pic);
   Pic.ReferenceFramesReconPictureDescriptorsCount = 2u;
   CHECK(venc_d3d12_h264_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   CHECK(Out.FrameType == VENC_H264_FRAME_P && Out.NonRef == 0u);
   CHECK(Out.FrameNum == 1u && Out.Poc == 2u && Out.IdrPicId == 0u);
   CHECK(Out.RefDescriptorIndex == 0u);
   Pic.List0ReferenceFrame = 1u;
   CHECK(venc_d3d12_h264_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   CHECK(Out.RefDescriptorIndex == 1u);
   Pic.ReferenceFramesReconPictureDescriptorsCount = 17u;
   Pic.List0ReferenceFrame = 16u;
   CHECK(venc_d3d12_h264_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   CHECK(Out.RefDescriptorIndex == 16u);

   /* L0 的下标落在表外，或 P 帧的表为空：拒绝。 */
   Pic.List0ReferenceFrame = 17u;
   d12_expect("h264 l0 past descriptors", venc_d3d12_h264_frame(&Pic, &Out, &E),
              &E, VENC_D3D12_REJ_REF, "List0ReferenceFrame", 17u);
   d12_h264_pic(&Pic);
   Pic.ReferenceFramesReconPictureDescriptorsCount = 0u;
   d12_expect("h264 no descriptors", venc_d3d12_h264_frame(&Pic, &Out, &E), &E,
              VENC_D3D12_REJ_REF, "ReferenceFramesReconPictureDescriptorsCount",
              0u);

   /* IDR 帧：描述符表一条与两条都通过，L0 仍然必须为 0。 */
   d12_h264_pic(&Pic);
   Pic.FrameType = VENC_D3D12_FRAME_IDR;
   Pic.List0ReferenceFramesCount = 0u;
   Pic.ReferenceFramesReconPictureDescriptorsCount = 1u;
   CHECK(venc_d3d12_h264_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   CHECK(Out.FrameType == VENC_H264_FRAME_IDR && Out.RefDescriptorIndex == 0u);
   Pic.ReferenceFramesReconPictureDescriptorsCount = 2u;
   CHECK(venc_d3d12_h264_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   CHECK(Out.FrameType == VENC_H264_FRAME_IDR && Out.RefDescriptorIndex == 0u);
   Pic.List0ReferenceFramesCount = 1u;
   d12_expect("h264 idr with ref", venc_d3d12_h264_frame(&Pic, &Out, &E), &E,
              VENC_D3D12_REJ_REF, "List0ReferenceFramesCount", 1u);

   d12_h264_pic(&Pic);
   Pic.Flags = VENC_D3D12_H264_PIC_FLAG_REQUEST_INTRA_CONSTRAINED_SLICES;
   d12_expect("h264 pic flag", venc_d3d12_h264_frame(&Pic, &Out, &E), &E,
              VENC_D3D12_REJ_PIC_FLAG, "Flags",
              VENC_D3D12_H264_PIC_FLAG_REQUEST_INTRA_CONSTRAINED_SLICES);

   d12_expect("h264 pic null", venc_d3d12_h264_frame(NULL, &Out, &E), &E,
              VENC_D3D12_REJ_INPUT, "pic", 0u);
   d12_expect("h264 out null", venc_d3d12_h264_frame(&Pic, NULL, &E), &E,
              VENC_D3D12_REJ_INPUT, "out", 0u);
}

/*
 * D3D12 H.264 长期参考与 MMCO / L0 修改的规范化与一致检查：
 * - AllowLtrRefMark=0（开关关）：MMCO 与列表修改与改前逐项同拒；
 * - AllowLtrRefMark=1（开关开）：覆盖 Chromium L1T1 IDR/P、mesa IDR、L1T2 T1 非参考、
 *   L1T3 T2 非参考、3 条 MMCO 变通、无尾随结束符、HMFT 短期修改与带当前帧条目的 DPB、
 *   以及超条数、非法 op/idc、L0 描述符不一致与默认排序不符的拒绝路径。
 */
static void
test_d3d12_h264_ltr_frame (void)
{
   VENC_D3D12_H264_PIC Pic;
   VENC_D3D12_H264_FRAME Out;
   VENC_D3D12_H264_MMCO Mmco[4];
   VENC_D3D12_H264_MOD Mods[2];
   VENC_D3D12_H264_DESC Descs[2];
   VENC_D3D12_ERROR E;

   /* 开关关（AllowLtrRefMark=0）：即使带完整指针，仍按改前四处逐一拒绝。 */
   memset(Mmco, 0, sizeof(Mmco));
   Mmco[0].MemoryManagementControlOperation = 6u;
   Mmco[1].MemoryManagementControlOperation = 0u;
   d12_h264_pic(&Pic);
   Pic.AllowLtrRefMark = 0u;
   Pic.RefPicMarkingOperationsCommandsCount = 2u;
   Pic.Mmco = Mmco;
   d12_expect("ltr off mmco count", venc_d3d12_h264_frame(&Pic, &Out, &E), &E,
              VENC_D3D12_REJ_MARKING, "RefPicMarkingOperationsCommandsCount", 2u);
   d12_h264_pic(&Pic);
   Pic.AllowLtrRefMark = 0u;
   Pic.List1RefPicModificationsCount = 1u;
   d12_expect("ltr off l1 mod", venc_d3d12_h264_frame(&Pic, &Out, &E), &E,
              VENC_D3D12_REJ_MARKING, "List1RefPicModificationsCount", 1u);

   /* 1. L1T1 IDR（Chromium：adaptive=1 + [{6,0},{0}]）-> LongTermReferenceFlag=1。 */
   d12_h264_pic(&Pic);
   Pic.AllowLtrRefMark = 1u;
   Pic.FrameType = VENC_D3D12_FRAME_IDR;
   Pic.FrameDecodingOrderNumber = 0u;
   Pic.PictureOrderCountNumber = 0u;
   Pic.List0ReferenceFramesCount = 0u;
   Pic.ReferenceFramesReconPictureDescriptorsCount = 0u;
   Pic.AdaptiveRefPicMarkingModeFlag = 1u;
   Pic.RefPicMarkingOperationsCommandsCount = 2u;
   Pic.Mmco = Mmco;
   CHECK(venc_d3d12_h264_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   CHECK(Out.RefMark.LongTermReferenceFlag == 1u &&
         Out.RefMark.Adaptive == 0u && Out.RefMark.MmcoCount == 0u &&
         Out.RefMark.L0Mod.Flag == 0u);

   /* 2. mesa 前端 IDR（adaptive=1 + [{0}]）同样 -> LongTermReferenceFlag=1。 */
   memset(Mmco, 0, sizeof(Mmco));
   Mmco[0].MemoryManagementControlOperation = 0u;
   Pic.RefPicMarkingOperationsCommandsCount = 1u;
   CHECK(venc_d3d12_h264_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   CHECK(Out.RefMark.LongTermReferenceFlag == 1u && Out.RefMark.Adaptive == 0u);

   /* 3. 普通 IDR（adaptive=0）-> LongTermReferenceFlag=0。 */
   Pic.AdaptiveRefPicMarkingModeFlag = 0u;
   Pic.RefPicMarkingOperationsCommandsCount = 0u;
   Pic.Mmco = NULL;
   CHECK(venc_d3d12_h264_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   CHECK(Out.RefMark.LongTermReferenceFlag == 0u);

   /* 4. L1T1 P：[{4,1},{6,0},{0}] + L0 mod [{2,0},{3}] + LTR 描述符。 */
   memset(Mmco, 0, sizeof(Mmco));
   Mmco[0].MemoryManagementControlOperation = 4u;
   Mmco[0].MaxLongTermFrameIdxPlus1 = 1u;
   Mmco[1].MemoryManagementControlOperation = 6u;
   Mmco[1].LongTermFrameIdx = 0u;
   Mmco[2].MemoryManagementControlOperation = 0u;
   memset(Mods, 0, sizeof(Mods));
   Mods[0].ModificationOfPicNumsIdc = 2u;
   Mods[0].LongTermPicNum = 0u;
   Mods[1].ModificationOfPicNumsIdc = 3u;
   memset(Descs, 0, sizeof(Descs));
   Descs[0].IsLongTermReference = 1;
   Descs[0].LongTermPictureIdx = 0u;
   d12_h264_pic(&Pic);
   Pic.AllowLtrRefMark = 1u;
   Pic.AdaptiveRefPicMarkingModeFlag = 1u;
   Pic.RefPicMarkingOperationsCommandsCount = 3u;
   Pic.Mmco = Mmco;
   Pic.List0RefPicModificationsCount = 2u;
   Pic.L0Mods = Mods;
   Pic.Descs = Descs;
   CHECK(venc_d3d12_h264_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   CHECK(Out.RefMark.L0Mod.Flag == 1u && Out.RefMark.L0Mod.Idc == 2u &&
         Out.RefMark.L0Mod.Num == 0u);
   CHECK(Out.RefMark.Adaptive == 1u && Out.RefMark.MmcoCount == 2u);
   CHECK(Out.RefMark.Mmco[0].Op == 4u && Out.RefMark.Mmco[0].Param == 1u);
   CHECK(Out.RefMark.Mmco[1].Op == 6u && Out.RefMark.Mmco[1].Param == 0u);

   /* 5. L1T2 T1 非参考 P：UsedAsReference=0，忽略 adaptive=1 与 MMCO，保留 L0 修改。 */
   Pic.UsedAsReference = 0u;
   Pic.RefPicMarkingOperationsCommandsCount = 1u;
   Mmco[0].MemoryManagementControlOperation = 0u;
   CHECK(venc_d3d12_h264_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   CHECK(Out.NonRef == 1u && Out.RefMark.Adaptive == 0u &&
         Out.RefMark.MmcoCount == 0u && Out.RefMark.L0Mod.Flag == 1u);

   /* 6. L1T3 T2 非参考 P：带实操作 MMCO [{2,1},{0}]，非参考同样忽略。 */
   Mmco[0].MemoryManagementControlOperation = 2u;
   Mmco[0].LongTermPicNum = 1u;
   Mmco[1].MemoryManagementControlOperation = 0u;
   Pic.RefPicMarkingOperationsCommandsCount = 2u;
   CHECK(venc_d3d12_h264_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   CHECK(Out.RefMark.Adaptive == 0u && Out.RefMark.MmcoCount == 0u);

   /* 7. 3 条 MMCO 变通 [2:1, 4:2, 6:1]（无尾随结束符 0/3 同样收）。 */
   memset(Mmco, 0, sizeof(Mmco));
   Mmco[0].MemoryManagementControlOperation = 2u; Mmco[0].LongTermPicNum = 1u;
   Mmco[1].MemoryManagementControlOperation = 4u; Mmco[1].MaxLongTermFrameIdxPlus1 = 2u;
   Mmco[2].MemoryManagementControlOperation = 6u; Mmco[2].LongTermFrameIdx = 1u;
   Mods[0].ModificationOfPicNumsIdc = 2u;
   Mods[0].LongTermPicNum = 1u;
   Descs[0].LongTermPictureIdx = 1u;
   Pic.UsedAsReference = VENC_D3D12_PIC_FLAG_USED_AS_REFERENCE;
   Pic.RefPicMarkingOperationsCommandsCount = 3u;
   Pic.List0RefPicModificationsCount = 1u;
   CHECK(venc_d3d12_h264_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   CHECK(Out.RefMark.MmcoCount == 3u && Out.RefMark.Mmco[0].Op == 2u &&
         Out.RefMark.Mmco[1].Op == 4u && Out.RefMark.Mmco[2].Op == 6u &&
         Out.RefMark.L0Mod.Flag == 1u && Out.RefMark.L0Mod.Num == 1u);

   /* 8. 短期 L0 修改 {idc=0, abs_diff_pic_num_minus1=1}（当前 frame_num=5 -> 参考 3）。 */
   memset(Mods, 0, sizeof(Mods));
   Mods[0].ModificationOfPicNumsIdc = 0u;
   Mods[0].AbsDiffPicNumMinus1 = 1u;
   memset(Descs, 0, sizeof(Descs));
   Descs[0].IsLongTermReference = 0;
   Descs[0].FrameDecodingOrderNumber = 3u;
   d12_h264_pic(&Pic);
   Pic.AllowLtrRefMark = 1u;
   Pic.FrameDecodingOrderNumber = 5u;
   Pic.PictureOrderCountNumber = 10u;
   Pic.List0RefPicModificationsCount = 1u;
   Pic.L0Mods = Mods;
   Pic.Descs = Descs;
   CHECK(venc_d3d12_h264_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   CHECK(Out.RefMark.L0Mod.Flag == 1u && Out.RefMark.L0Mod.Idc == 0u &&
         Out.RefMark.L0Mod.Num == 1u);

   /* 9. 上游 HMFT 快照（描述符表含上一帧与本帧两条，无修改）：跳过本帧后通过默认排序。 */
   memset(Descs, 0, sizeof(Descs));
   Descs[0].FrameDecodingOrderNumber = 0u; Descs[0].PictureOrderCountNumber = 0u;
   Descs[1].FrameDecodingOrderNumber = 1u; Descs[1].PictureOrderCountNumber = 2u;
   d12_h264_pic(&Pic);
   Pic.AllowLtrRefMark = 1u;
   Pic.ReferenceFramesReconPictureDescriptorsCount = 2u;
   Pic.List0ReferenceFrame = 0u;
   Pic.Descs = Descs;
   CHECK(venc_d3d12_h264_frame(&Pic, &Out, &E) == VENC_D3D12_OK);

   /* 10. 拒绝路径：4 条实操作 MMCO、2 条实操作 L0 修改、op=7、idc=4、L0 与描述符不符、
    *     无修改但 L0[0] 不在 8.2.4.2.1 最前。 */
   memset(Mmco, 0, sizeof(Mmco));
   Mmco[0].MemoryManagementControlOperation = 1u;
   Mmco[1].MemoryManagementControlOperation = 2u;
   Mmco[2].MemoryManagementControlOperation = 4u;
   Mmco[3].MemoryManagementControlOperation = 6u;
   d12_h264_pic(&Pic);
   Pic.AllowLtrRefMark = 1u;
   Pic.AdaptiveRefPicMarkingModeFlag = 1u;
   Pic.RefPicMarkingOperationsCommandsCount = 4u;
   Pic.Mmco = Mmco;
   d12_expect("ltr 4 mmco", venc_d3d12_h264_frame(&Pic, &Out, &E), &E,
              VENC_D3D12_REJ_MARKING, "RefPicMarkingOperationsCommandsCount", 4u);

   Mmco[0].MemoryManagementControlOperation = 7u;
   Pic.RefPicMarkingOperationsCommandsCount = 1u;
   d12_expect("ltr bad op", venc_d3d12_h264_frame(&Pic, &Out, &E), &E,
              VENC_D3D12_REJ_MARKING, "memory_management_control_operation", 7u);

   memset(Mods, 0, sizeof(Mods));
   Mods[0].ModificationOfPicNumsIdc = 2u;
   Mods[1].ModificationOfPicNumsIdc = 2u;
   d12_h264_pic(&Pic);
   Pic.AllowLtrRefMark = 1u;
   Pic.List0RefPicModificationsCount = 2u;
   Pic.L0Mods = Mods;
   d12_expect("ltr 2 mods", venc_d3d12_h264_frame(&Pic, &Out, &E), &E,
              VENC_D3D12_REJ_MARKING, "List0RefPicModificationsCount", 2u);

   Mods[0].ModificationOfPicNumsIdc = 4u;
   Pic.List0RefPicModificationsCount = 1u;
   d12_expect("ltr bad idc", venc_d3d12_h264_frame(&Pic, &Out, &E), &E,
              VENC_D3D12_REJ_MARKING, "modification_of_pic_nums_idc", 4u);

   /* idc=2 指到短期参考描述符 / 长期编号不符 -> REJ_REF。 */
   Mods[0].ModificationOfPicNumsIdc = 2u;
   Mods[0].LongTermPicNum = 0u;
   memset(Descs, 0, sizeof(Descs));
   Descs[0].IsLongTermReference = 0;
   Pic.Descs = Descs;
   d12_expect("ltr idc2 non-ltr desc", venc_d3d12_h264_frame(&Pic, &Out, &E), &E,
              VENC_D3D12_REJ_REF, "IsLongTermReference", 0u);
   Descs[0].IsLongTermReference = 1;
   Descs[0].LongTermPictureIdx = 1u;
   d12_expect("ltr idc2 idx mismatch", venc_d3d12_h264_frame(&Pic, &Out, &E), &E,
              VENC_D3D12_REJ_REF, "long_term_pic_num", 0u);

   /* 无修改但 DPB 里有更近的短期参考（frame_num 4 > 2），L0[0] 却指 2 -> REJ_REF。 */
   memset(Descs, 0, sizeof(Descs));
   Descs[0].FrameDecodingOrderNumber = 2u; Descs[0].PictureOrderCountNumber = 4u;
   Descs[1].FrameDecodingOrderNumber = 4u; Descs[1].PictureOrderCountNumber = 8u;
   d12_h264_pic(&Pic);
   Pic.AllowLtrRefMark = 1u;
   Pic.FrameDecodingOrderNumber = 5u;
   Pic.PictureOrderCountNumber = 10u;
   Pic.ReferenceFramesReconPictureDescriptorsCount = 2u;
   Pic.List0ReferenceFrame = 0u;
   Pic.Descs = Descs;
   d12_expect("ltr default order mismatch", venc_d3d12_h264_frame(&Pic, &Out, &E),
              &E, VENC_D3D12_REJ_REF, "List0ReferenceFrame", 0u);
}

/* HEVC 的一帧：参考帧的 POC 来自参考描述符。 */
static void
d12_hevc_pic (VENC_D3D12_HEVC_PIC *Pic)
{
   memset(Pic, 0, sizeof(*Pic));
   Pic->FrameType = VENC_D3D12_FRAME_P;
   Pic->UsedAsReference = VENC_D3D12_PIC_FLAG_USED_AS_REFERENCE;
   Pic->PictureOrderCountNumber = 302u;
   Pic->List0ReferenceFramesCount = 1u;
   Pic->ReferenceFramesReconPictureDescriptorsCount = 1u;
   Pic->List0ReferenceFrame = 0u;
   Pic->RefPictureOrderCountNumber = 300u;
}

static void
test_d3d12_hevc_frame (void)
{
   VENC_D3D12_HEVC_PIC Pic;
   VENC_D3D12_HEVC_FRAME Out;
   VENC_D3D12_ERROR E;

   d12_hevc_pic(&Pic);
   Pic.FrameType = VENC_D3D12_FRAME_IDR;
   Pic.PictureOrderCountNumber = 0u;
   Pic.List0ReferenceFramesCount = 0u;
   Pic.ReferenceFramesReconPictureDescriptorsCount = 0u;
   Pic.RefPictureOrderCountNumber = 0u;
   CHECK(venc_d3d12_hevc_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   CHECK(Out.FrameType == VENC_H265_FRAME_IDR && Out.NonRef == 0u);
   CHECK(Out.Poc == 0u && Out.RefPoc == 0u && Out.RefDescriptorIndex == 0u);

   d12_hevc_pic(&Pic);
   CHECK(venc_d3d12_hevc_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   CHECK(Out.FrameType == VENC_H265_FRAME_P && Out.NonRef == 0u);
   CHECK(Out.Poc == 302u && Out.RefPoc == 300u);
   Pic.UsedAsReference = 0u;
   CHECK(venc_d3d12_hevc_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   CHECK(Out.NonRef == 1u);

   /* 非 IDR 的帧内帧：不要参考，POC 正常，参考帧的 POC 不看。 */
   d12_hevc_pic(&Pic);
   Pic.FrameType = VENC_D3D12_FRAME_I;
   Pic.List0ReferenceFramesCount = 0u;
   CHECK(venc_d3d12_hevc_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   CHECK(Out.FrameType == VENC_H265_FRAME_I && Out.NonRef == 0u);
   CHECK(Out.Poc == 302u && Out.RefPoc == 0u && Out.RefDescriptorIndex == 0u);
   Pic.List0ReferenceFramesCount = 1u;
   d12_expect("hevc i frame with ref", venc_d3d12_hevc_frame(&Pic, &Out, &E),
              &E, VENC_D3D12_REJ_REF, "List0ReferenceFramesCount", 1u);
   d12_hevc_pic(&Pic);
   Pic.FrameType = VENC_D3D12_FRAME_B;
   d12_expect("hevc b frame", venc_d3d12_hevc_frame(&Pic, &Out, &E), &E,
              VENC_D3D12_REJ_FRAME_TYPE, "FrameType", VENC_D3D12_FRAME_B);
   d12_hevc_pic(&Pic);
   Pic.List0ReferenceFramesCount = 2u;
   d12_expect("hevc two refs", venc_d3d12_hevc_frame(&Pic, &Out, &E), &E,
              VENC_D3D12_REJ_REF, "List0ReferenceFramesCount", 2u);
   d12_hevc_pic(&Pic);
   Pic.QPMapValuesCount = 1u;
   d12_expect("hevc qp map", venc_d3d12_hevc_frame(&Pic, &Out, &E), &E,
              VENC_D3D12_REJ_QP_MAP, "QPMapValuesCount", 1u);
   /* HEVC 的项数同一口径：1080p 是 120 × 68 = 8160 项。 */
   d12_hevc_pic(&Pic);
   Pic.QPMapValuesCount = 8160u;
   Pic.QPMapBlocks = 8160u;
   CHECK(venc_d3d12_hevc_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   Pic.QPMapValuesCount = 8161u;
   d12_expect("hevc qp map count", venc_d3d12_hevc_frame(&Pic, &Out, &E), &E,
              VENC_D3D12_REJ_QP_MAP, "QPMapValuesCount", 8161u);
   Pic.QPMapValuesCount = 0u;
   CHECK(venc_d3d12_hevc_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   d12_hevc_pic(&Pic);
   Pic.TemporalLayerIndex = 1u;
   d12_expect("hevc temporal", venc_d3d12_hevc_frame(&Pic, &Out, &E), &E,
              VENC_D3D12_REJ_TEMPORAL, "TemporalLayerIndex", 1u);

   /* 描述符表的条目数不限（说明见 H.264 一侧）；参考帧的 POC 取自 L0 的下标所指
    * 的描述符，由调用方从表里取出后传入。取值由上游 MFT 源码推出：参考 P 帧的表
    * 里是上一帧与本帧两条。 */
   d12_hevc_pic(&Pic);
   Pic.ReferenceFramesReconPictureDescriptorsCount = 2u;
   CHECK(venc_d3d12_hevc_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   CHECK(Out.FrameType == VENC_H265_FRAME_P && Out.RefDescriptorIndex == 0u);
   CHECK(Out.Poc == 302u && Out.RefPoc == 300u);
   Pic.List0ReferenceFrame = 1u;
   Pic.RefPictureOrderCountNumber = 298u;
   CHECK(venc_d3d12_hevc_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   CHECK(Out.RefDescriptorIndex == 1u && Out.RefPoc == 298u);
   Pic.List0ReferenceFrame = 2u;
   d12_expect("hevc l0 past descriptors", venc_d3d12_hevc_frame(&Pic, &Out, &E),
              &E, VENC_D3D12_REJ_REF, "List0ReferenceFrame", 2u);
   d12_hevc_pic(&Pic);
   Pic.ReferenceFramesReconPictureDescriptorsCount = 0u;
   d12_expect("hevc no descriptors", venc_d3d12_hevc_frame(&Pic, &Out, &E), &E,
              VENC_D3D12_REJ_REF, "ReferenceFramesReconPictureDescriptorsCount",
              0u);
   d12_hevc_pic(&Pic);
   Pic.List0ReferenceFramesCount = 0u;
   d12_expect("hevc no ref", venc_d3d12_hevc_frame(&Pic, &Out, &E), &E,
              VENC_D3D12_REJ_REF, "List0ReferenceFramesCount", 0u);
   d12_hevc_pic(&Pic);
   Pic.List1ReferenceFramesCount = 1u;
   d12_expect("hevc l1", venc_d3d12_hevc_frame(&Pic, &Out, &E), &E,
              VENC_D3D12_REJ_REF, "List1ReferenceFramesCount", 1u);
   d12_hevc_pic(&Pic);
   Pic.FrameType = VENC_D3D12_FRAME_IDR;
   Pic.List0ReferenceFramesCount = 0u;
   Pic.ReferenceFramesReconPictureDescriptorsCount = 2u;
   CHECK(venc_d3d12_hevc_frame(&Pic, &Out, &E) == VENC_D3D12_OK);
   CHECK(Out.FrameType == VENC_H265_FRAME_IDR);
   CHECK(Out.RefPoc == 0u && Out.RefDescriptorIndex == 0u);
   Pic.List0ReferenceFramesCount = 1u;
   d12_expect("hevc idr with ref", venc_d3d12_hevc_frame(&Pic, &Out, &E), &E,
              VENC_D3D12_REJ_REF, "List0ReferenceFramesCount", 1u);

   d12_expect("hevc pic null", venc_d3d12_hevc_frame(NULL, &Out, &E), &E,
              VENC_D3D12_REJ_INPUT, "pic", 0u);
   d12_expect("hevc out null", venc_d3d12_hevc_frame(&Pic, NULL, &E), &E,
              VENC_D3D12_REJ_INPUT, "out", 0u);
}

/* 一帧的换算结果，只填参考核对用到的四项。 */
static VENC_D3D12_HEVC_FRAME
d12_hevc_dpb_frame (uint32_t FrameType, uint32_t Poc, uint32_t RefPoc,
                    uint32_t NonRef)
{
   VENC_D3D12_HEVC_FRAME F;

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
test_d3d12_hevc_dpb (void)
{
   VENC_D3D12_HEVC_DPB Dpb;
   VENC_D3D12_HEVC_FRAME F;
   VENC_D3D12_ERROR E;

   memset(&Dpb, 0, sizeof(Dpb));
   F = d12_hevc_dpb_frame(VENC_H265_FRAME_P, 1u, 0u, 0u);
   d12_expect("hevc dpb p before irap", venc_d3d12_hevc_dpb_check(&Dpb, &F, &E),
              &E, VENC_D3D12_REJ_REF, "RefPictureOrderCountNumber", 0u);

   F = d12_hevc_dpb_frame(VENC_H265_FRAME_IDR, 0u, 0u, 0u);
   CHECK(venc_d3d12_hevc_dpb_check(&Dpb, &F, &E) == VENC_D3D12_OK);
   venc_d3d12_hevc_dpb_next(&Dpb, &F);
   CHECK(Dpb.Count == 1u && Dpb.Poc[0] == 0u);
   F = d12_hevc_dpb_frame(VENC_H265_FRAME_P, 1u, 0u, 0u);
   CHECK(venc_d3d12_hevc_dpb_check(&Dpb, &F, &E) == VENC_D3D12_OK);
   venc_d3d12_hevc_dpb_next(&Dpb, &F);
   CHECK(Dpb.Count == 2u && Dpb.Poc[0] == 0u && Dpb.Poc[1] == 1u);
   F = d12_hevc_dpb_frame(VENC_H265_FRAME_I, 2u, 0u, 0u);
   CHECK(venc_d3d12_hevc_dpb_check(&Dpb, &F, &E) == VENC_D3D12_OK);
   venc_d3d12_hevc_dpb_next(&Dpb, &F);
   CHECK(Dpb.Count == 1u && Dpb.Poc[0] == 2u);
   F = d12_hevc_dpb_frame(VENC_H265_FRAME_P, 3u, 1u, 0u);
   d12_expect("hevc dpb p across cra", venc_d3d12_hevc_dpb_check(&Dpb, &F, &E),
              &E, VENC_D3D12_REJ_REF, "RefPictureOrderCountNumber", 1u);
   F = d12_hevc_dpb_frame(VENC_H265_FRAME_P, 3u, 2u, 0u);
   CHECK(venc_d3d12_hevc_dpb_check(&Dpb, &F, &E) == VENC_D3D12_OK);

   /* 不作参考的 CRA 之后，可参考的图为空。 */
   F = d12_hevc_dpb_frame(VENC_H265_FRAME_I, 4u, 0u, 1u);
   venc_d3d12_hevc_dpb_next(&Dpb, &F);
   CHECK(Dpb.Count == 0u);
   F = d12_hevc_dpb_frame(VENC_H265_FRAME_P, 5u, 4u, 0u);
   d12_expect("hevc dpb p on non-ref cra",
              venc_d3d12_hevc_dpb_check(&Dpb, &F, &E), &E, VENC_D3D12_REJ_REF,
              "RefPictureOrderCountNumber", 4u);
}

/*
 * 真实输入：编码核还没有在开发板上按 D3D12 的枚举运行过，按 D3D12 头把每个枚举里
 * 本库不支持的取值各输入一遍（"单测要使用真实输入"的未上板一支）。
 * 与上面各表的拒绝用例重复的部分也再走一遍，保证枚举的每个取值都有确定的结果。
 */
static void
test_d3d12_unsupported_values (void)
{
   VENC_D3D12_H264_CONFIG H;
   VENC_D3D12_HEVC_CONFIG V;
   VENC_D3D12_H264_PIC HP;
   VENC_D3D12_HEVC_PIC VP;
   VENC_D3D12_H264_FRAME HOut;
   VENC_D3D12_HEVC_FRAME VOut;
   VENC_D3D12_ERROR E;
   uint32_t I;
   uint32_t Idc;

   /* H.264 level 17～19 与 HEVC level 11、12。 */
   for (I = 17u; I <= 19u; I++) {
      Idc = 0u;
      d12_expect("real h264 level", venc_d3d12_h264_level_idc(I, &Idc, &E), &E,
                 VENC_D3D12_REJ_LEVEL, "level", I);
   }
   for (I = 11u; I <= 12u; I++) {
      Idc = 0u;
      d12_expect("real hevc level", venc_d3d12_hevc_level_idc(I, &Idc, &E), &E,
                 VENC_D3D12_REJ_LEVEL, "level", I);
   }

   /* 排除在外的 profile、tier、帧类型、CU、TU、去块、直接预测、子区域与码率。 */
   d12_h264_config(&H);
   H.Profile = VENC_D3D12_H264_PROFILE_HIGH_10;
   d12_expect("real h264 profile", venc_d3d12_h264_ps(&H, NULL, &E), &E,
              VENC_D3D12_REJ_PROFILE, "profile",
              VENC_D3D12_H264_PROFILE_HIGH_10);
   d12_hevc_config(&V);
   V.Profile = VENC_D3D12_HEVC_PROFILE_MAIN10;
   d12_expect("real hevc profile", venc_d3d12_hevc_ps(&V, NULL, &E), &E,
              VENC_D3D12_REJ_PROFILE, "profile",
              VENC_D3D12_HEVC_PROFILE_MAIN10);
   d12_hevc_config(&V);
   V.Tier = VENC_D3D12_HEVC_TIER_HIGH;
   d12_expect("real hevc tier", venc_d3d12_hevc_ps(&V, NULL, &E), &E,
              VENC_D3D12_REJ_TIER, "tier", VENC_D3D12_HEVC_TIER_HIGH);

   /* 帧类型：I、P、IDR 收，B（2）与枚举之外的 4 拒绝。 */
   for (I = 2u; I <= 4u; I += 2u) {
      d12_h264_pic(&HP);
      HP.FrameType = I;
      d12_expect("real h264 frame type",
                 venc_d3d12_h264_frame(&HP, &HOut, &E), &E,
                 VENC_D3D12_REJ_FRAME_TYPE, "FrameType", I);
      d12_hevc_pic(&VP);
      VP.FrameType = I;
      d12_expect("real hevc frame type",
                 venc_d3d12_hevc_frame(&VP, &VOut, &E), &E,
                 VENC_D3D12_REJ_FRAME_TYPE, "FrameType", I);
   }

   for (I = 1u; I <= 2u; I++) {
      d12_hevc_config(&V);
      V.MinLumaCodingUnitSize = I;
      d12_expect("real hevc cu min", venc_d3d12_hevc_ps(&V, NULL, &E), &E,
                 VENC_D3D12_REJ_CU, "MinLumaCodingUnitSize", I);
      d12_hevc_config(&V);
      V.MaxLumaCodingUnitSize = I;
      d12_expect("real hevc cu max", venc_d3d12_hevc_ps(&V, NULL, &E), &E,
                 VENC_D3D12_REJ_CU, "MaxLumaCodingUnitSize", I);
      d12_hevc_config(&V);
      V.MinLumaTransformUnitSize = I;
      d12_expect("real hevc tu min", venc_d3d12_hevc_ps(&V, NULL, &E), &E,
                 VENC_D3D12_REJ_TU, "MinLumaTransformUnitSize", I);
      d12_hevc_config(&V);
      V.MaxLumaTransformUnitSize = I;
      d12_expect("real hevc tu max", venc_d3d12_hevc_ps(&V, NULL, &E), &E,
                 VENC_D3D12_REJ_TU, "MaxLumaTransformUnitSize", I);
   }

   for (I = 3u; I <= 6u; I++) {
      d12_h264_config(&H);
      H.DisableDeblockingFilterConfig = I;
      d12_expect("real h264 deblock", venc_d3d12_h264_ps(&H, NULL, &E), &E,
                 VENC_D3D12_REJ_DEBLOCK, "DisableDeblockingFilterConfig", I);
   }
   for (I = 1u; I <= 4u; I++) {
      d12_h264_config(&H);
      H.SubregionLayoutMode = I;
      d12_expect("real h264 subregion", venc_d3d12_h264_ps(&H, NULL, &E), &E,
                 VENC_D3D12_REJ_SUBREGION, "FrameSubregionLayoutMode", I);
      d12_hevc_config(&V);
      V.SubregionLayoutMode = I;
      d12_expect("real hevc subregion", venc_d3d12_hevc_ps(&V, NULL, &E), &E,
                 VENC_D3D12_REJ_SUBREGION, "FrameSubregionLayoutMode", I);
   }

   /* 码率模式的两个真实取值：ABSOLUTE_QP_MAP 换成固定 QP（见上一组），QVBR 仍
    * 拒绝。 */
   {
      uint32_t Mode = 0xFFFFFFFFu;

      d12_expect("real rc", venc_d3d12_rc_mode(VENC_D3D12_RC_QVBR, &Mode, &E),
                 &E, VENC_D3D12_REJ_RC_MODE, "RateControlMode",
                 VENC_D3D12_RC_QVBR);
   }

   /* H.264 的 0x8 与 0x100、HEVC 的 0x2、0x8、0x20、0x40、0x100 拒绝；HEVC 的 0x10
    * （AMP）收下，AmpEnabled 填 1。 */
   d12_h264_config(&H);
   H.ConfigurationFlags = 0x8u;
   d12_expect("real h264 flag 8", venc_d3d12_h264_ps(&H, NULL, &E), &E,
              VENC_D3D12_REJ_FLAG, "ConfigurationFlags", 0x8u);
   H.ConfigurationFlags = 0x100u;
   d12_expect("real h264 flag 100", venc_d3d12_h264_ps(&H, NULL, &E), &E,
              VENC_D3D12_REJ_FLAG, "ConfigurationFlags", 0x100u);
   {
      static const uint32_t bad_flags[] = { 0x2u, 0x8u, 0x20u, 0x40u, 0x100u };
      VENC_H265_EXT_PS AmpExt;

      d12_hevc_config(&V);
      V.ConfigurationFlags = VENC_D3D12_HEVC_FLAG_USE_ASYMETRIC_MOTION_PARTITION;
      CHECK(venc_d3d12_hevc_ps(&V, &AmpExt, &E) == VENC_D3D12_OK);
      CHECK(AmpExt.AmpEnabled == 1u);
      for (I = 0u; I < (uint32_t)(sizeof(bad_flags) / sizeof(bad_flags[0]));
           I++) {
         d12_hevc_config(&V);
         V.ConfigurationFlags = bad_flags[I];
         d12_expect("real hevc flag", venc_d3d12_hevc_ps(&V, NULL, &E), &E,
                    VENC_D3D12_REJ_FLAG, "ConfigurationFlags", bad_flags[I]);
      }
   }

   /* 原因码的短名。 */
   CHECK(strcmp(venc_d3d12_reason_name(VENC_D3D12_OK), "OK") == 0);
   CHECK(strcmp(venc_d3d12_reason_name(VENC_D3D12_REJ_TR_DEPTH), "TR_DEPTH") == 0);
   CHECK(strcmp(venc_d3d12_reason_name(VENC_D3D12_REJ_RC_MODE), "RC_MODE") == 0);
   CHECK(strcmp(venc_d3d12_reason_name(0xFFFFu), "?") == 0);
}

/*
 * 换算里"计数非 0 而数组指针为空"的 INPUT（编码库按中立的 INPUT 拒绝，换算层换回
 * VENC_D3D12_REJ_INPUT，字段与取值原样）：开着长期参考的参考 P 帧，adaptive = 1、
 * 一条 MMCO 而 pRefPicMarkingOperationsCommands 为空；一条 L0 修改而
 * pList0RefPicModifications 为空。被拒时出参全为 0。
 */
static void
test_d3d12_refs_input (void)
{
   VENC_D3D12_H264_PIC Pic;
   VENC_D3D12_H264_FRAME Out, Zero;
   VENC_D3D12_ERROR E;

   memset(&Zero, 0, sizeof(Zero));
   d12_h264_pic(&Pic);
   Pic.AllowLtrRefMark = 1u;
   Pic.AdaptiveRefPicMarkingModeFlag = 1u;
   Pic.RefPicMarkingOperationsCommandsCount = 1u;
   Pic.Mmco = NULL;
   d12_expect("refs input mmco null", venc_d3d12_h264_frame(&Pic, &Out, &E),
              &E, VENC_D3D12_REJ_INPUT, "pRefPicMarkingOperationsCommands", 1u);
   CHECK(memcmp(&Out, &Zero, sizeof(Out)) == 0);

   d12_h264_pic(&Pic);
   Pic.AllowLtrRefMark = 1u;
   Pic.List0RefPicModificationsCount = 1u;
   Pic.L0Mods = NULL;
   d12_expect("refs input l0 mods null",
              venc_d3d12_h264_frame(&Pic, &Out, &E), &E, VENC_D3D12_REJ_INPUT,
              "pList0RefPicModifications", 1u);
   CHECK(memcmp(&Out, &Zero, sizeof(Out)) == 0);
}

int
main (void)
{
   test_d3d12_levels();
   test_d3d12_rc_modes();
   test_d3d12_h264_ps();
   test_d3d12_hevc_ps();
   test_d3d12_h264_frame();
   test_d3d12_h264_ltr_frame();
   test_d3d12_h264_ltr_state();
   test_d3d12_hevc_frame();
   test_d3d12_hevc_dpb();
   test_d3d12_unsupported_values();
   test_d3d12_refs_input();

   if (failures != 0) {
      printf("d3d12_video_enc_map: %d failure(s)\n", failures);
      return 1;
   }
   printf("d3d12_video_enc_map: all passed\n");
   return 0;
}
