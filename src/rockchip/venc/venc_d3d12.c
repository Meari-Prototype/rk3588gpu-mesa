/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-D12V-ENCX

/*
 * D3D12 视频编码的枚举到本库入参的换算（声明与理由见 venc_d3d12.h）。
 *
 * 每个函数只做三件事：核对 D3D12 的取值在本库的支持范围内，按规范与库的字段把
 * 值换过去，被拒时填出原因码、字段名与取值。支持与否的判定只有这一份：d12v-ddi
 * 的能力回答与 d12v-enc 的建编码器都调这里。函数之间不共享可写状态，表都是
 * 只读的常量。
 */

#include <string.h>

#include "venc_d3d12.h"

/* 填一个拒绝并返回原因码；Err 可省。 */
static uint32_t
reject (VENC_D3D12_ERROR *Err, uint32_t Code, const char *Field, uint32_t Value)
{
   if (Err != NULL) {
      Err->Code = Code;
      Err->Field = Field;
      Err->Value = Value;
   }
   return Code;
}

/*
 * GOP 的周期。D3D12 视频编码规范的 GOP 结构给出 "A=0; B=1 => IPPPPPPPP..." 与
 * "A=1; B=0 => IIIIIIIII..."（A 是 GOPLength、B 是 PPicturePeriod），GOPLength 为 0
 *（无限 GOP）时 PPicturePeriod 必须大于 0。本库不编 B 帧，PPicturePeriod 只收两种：
 * 1（GOP 内除起点外都是 P，GOPLength 任意，主机在 GOP 起点提交 IDR 或 I）与 0（全
 * 帧内，此时 GOPLength 只收 1：规范没有定义 GOPLength 大于 1 而 PPicturePeriod 为 0
 * 的组合）。H.264 与 HEVC 的 GOP 结构这两个字段含义相同，判定只写这一份。
 */
static uint32_t
gop_period_check (uint32_t GopLength, uint32_t PPicturePeriod,
                  VENC_D3D12_ERROR *Err)
{
   if (PPicturePeriod == 1u)
      return VENC_D3D12_OK;
   if (PPicturePeriod != 0u)
      return reject(Err, VENC_D3D12_REJ_GOP, "PPicturePeriod", PPicturePeriod);
   /* 无限 GOP（GOPLength 0）配 PPicturePeriod 0 违反的是规范写在 PPicturePeriod
    * 上的约束，按 PPicturePeriod 报。 */
   if (GopLength == 0u)
      return reject(Err, VENC_D3D12_REJ_GOP, "PPicturePeriod", PPicturePeriod);
   if (GopLength != 1u)
      return reject(Err, VENC_D3D12_REJ_GOP, "GOPLength", GopLength);
   return VENC_D3D12_OK;
}

/* 进入时把出参清成通过，避免调用方读到上一次的内容。 */
static void
error_clear (VENC_D3D12_ERROR *Err)
{
   if (Err != NULL) {
      Err->Code = VENC_D3D12_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }
}

/* H.264 level 枚举到 level_idc 的对照表：序号就是 D3D12 枚举的值。1b 档与 1.1
 * 档同值（11），靠 constraint_set3_flag 区分。 */
static const uint32_t h264_levels[] = {
   10u, 11u, 11u, 12u, 13u, 20u, 21u, 22u, 30u, 31u,
   32u, 40u, 41u, 42u, 50u, 51u, 52u, 60u, 61u, 62u,
};

#define H264_LEVEL_COUNT (sizeof(h264_levels) / sizeof(h264_levels[0]))

/* HEVC level 枚举到 general_level_idc 的对照表：general_level_idc 是 30 乘以
 * 级数。序号就是 D3D12 枚举的值。 */
static const uint32_t hevc_levels[] = {
   30u, 60u, 63u, 90u, 93u, 120u, 123u, 150u, 153u, 156u, 180u, 183u, 186u,
};

#define HEVC_LEVEL_COUNT (sizeof(hevc_levels) / sizeof(hevc_levels[0]))

/* HEVC 支持到 6 档（枚举 10）；H.264 支持到 5.2 档（枚举 16）。 */
#define H264_LEVEL_MAX 16u
#define HEVC_LEVEL_MAX 10u

uint32_t
venc_d3d12_h264_level_idc (uint32_t Level, uint32_t *LevelIdc,
                           VENC_D3D12_ERROR *Err)
{
   error_clear(Err);
   if (LevelIdc == NULL)
      return reject(Err, VENC_D3D12_REJ_INPUT, "level_idc", 0u);
   if ((Level >= H264_LEVEL_COUNT) || (Level > H264_LEVEL_MAX))
      return reject(Err, VENC_D3D12_REJ_LEVEL, "level", Level);
   *LevelIdc = h264_levels[Level];
   return VENC_D3D12_OK;
}

uint32_t
venc_d3d12_hevc_level_idc (uint32_t Level, uint32_t *LevelIdc,
                           VENC_D3D12_ERROR *Err)
{
   error_clear(Err);
   if (LevelIdc == NULL)
      return reject(Err, VENC_D3D12_REJ_INPUT, "level_idc", 0u);
   if ((Level >= HEVC_LEVEL_COUNT) || (Level > HEVC_LEVEL_MAX))
      return reject(Err, VENC_D3D12_REJ_LEVEL, "level", Level);
   *LevelIdc = hevc_levels[Level];
   return VENC_D3D12_OK;
}

/* 把 level_idc 反查成枚举，只在前 Max 项里查；1b 档（枚举 1）不参与反查，按尺寸
 * 选档不会选到它。查不到返回 VENC_D3D12_REJ_LEVEL。 */
static uint32_t
h264_level_from_idc (uint32_t Idc, uint32_t *Level, VENC_D3D12_ERROR *Err)
{
   uint32_t I;

   for (I = 0u; I <= H264_LEVEL_MAX; I++) {
      if (I == VENC_D3D12_H264_LEVEL_1B)
         continue;
      if (h264_levels[I] == Idc) {
         *Level = I;
         return VENC_D3D12_OK;
      }
   }
   return reject(Err, VENC_D3D12_REJ_LEVEL, "level", Idc);
}

static uint32_t
hevc_level_from_idc (uint32_t Idc, uint32_t *Level, VENC_D3D12_ERROR *Err)
{
   uint32_t I;

   for (I = 0u; I <= HEVC_LEVEL_MAX; I++) {
      if (hevc_levels[I] == Idc) {
         *Level = I;
         return VENC_D3D12_OK;
      }
   }
   return reject(Err, VENC_D3D12_REJ_LEVEL, "level", Idc);
}

uint32_t
venc_d3d12_h264_level_for_size (uint32_t Width, uint32_t Height,
                                uint32_t *Level, VENC_D3D12_ERROR *Err)
{
   uint32_t MbsW, MbsH;
   uint32_t Idc;

   error_clear(Err);
   if (Level == NULL)
      return reject(Err, VENC_D3D12_REJ_INPUT, "level", 0u);
   if (Width == 0u)
      return reject(Err, VENC_D3D12_REJ_INPUT, "width", Width);
   if (Height == 0u)
      return reject(Err, VENC_D3D12_REJ_INPUT, "height", Height);

   MbsW = (Width + VENC_H264_DIM_ALIGN - 1u) / VENC_H264_DIM_ALIGN;
   MbsH = (Height + VENC_H264_DIM_ALIGN - 1u) / VENC_H264_DIM_ALIGN;
   Idc = venc_h264_level_for_mbs(MbsW, MbsH);

   return h264_level_from_idc(Idc, Level, Err);
}

uint32_t
venc_d3d12_hevc_level_for_size (uint32_t Width, uint32_t Height,
                                uint32_t *Level, VENC_D3D12_ERROR *Err)
{
   uint32_t Idc;

   error_clear(Err);
   if (Level == NULL)
      return reject(Err, VENC_D3D12_REJ_INPUT, "level", 0u);
   if (Width == 0u)
      return reject(Err, VENC_D3D12_REJ_INPUT, "width", Width);
   if (Height == 0u)
      return reject(Err, VENC_D3D12_REJ_INPUT, "height", Height);

   Idc = venc_h265_level_for_size(Width, Height);

   return hevc_level_from_idc(Idc, Level, Err);
}

uint32_t
venc_d3d12_rc_mode (uint32_t RateControlMode, uint32_t *RcMode,
                    VENC_D3D12_ERROR *Err)
{
   error_clear(Err);
   if (RcMode == NULL)
      return reject(Err, VENC_D3D12_REJ_INPUT, "rc_mode", 0u);

   switch (RateControlMode) {
   case VENC_D3D12_RC_ABSOLUTE_QP_MAP:
      /* 绝对 QP 图：帧 QP 按常数 QP 给，块 QP 由 ROI 配置块决定，两者的差别只在
       * D3D12 层（码率模式与图的绝对标志），硬件走同一条固定 QP 路径。 */
      *RcMode = VENC_RC_MODE_CQP;
      break;
   case VENC_D3D12_RC_CQP:
      *RcMode = VENC_RC_MODE_CQP;
      break;
   case VENC_D3D12_RC_CBR:
      *RcMode = VENC_RC_MODE_CBR;
      break;
   case VENC_D3D12_RC_VBR:
      *RcMode = VENC_RC_MODE_PEAK_VBR;
      break;
   default:
      return reject(Err, VENC_D3D12_REJ_RC_MODE, "RateControlMode",
                    RateControlMode);
   }
   return VENC_D3D12_OK;
}

/* ---- H.264 ---- */

uint32_t
venc_d3d12_h264_ps (const VENC_D3D12_H264_CONFIG *Cfg, VENC_H264_EXT_PS *Ext,
                    VENC_D3D12_ERROR *Err)
{
   uint32_t ProfileIdc;
   uint32_t LevelIdc;
   uint32_t Ret;

   error_clear(Err);
   if (Cfg == NULL)
      return reject(Err, VENC_D3D12_REJ_INPUT, "cfg", 0u);
   if (Ext != NULL)
      memset(Ext, 0, sizeof(*Ext));

   switch (Cfg->Profile) {
   case VENC_D3D12_H264_PROFILE_MAIN:
      ProfileIdc = VENC_H264_PROFILE_MAIN;
      break;
   case VENC_D3D12_H264_PROFILE_HIGH:
      ProfileIdc = VENC_H264_PROFILE_HIGH;
      break;
   default:
      return reject(Err, VENC_D3D12_REJ_PROFILE, "profile", Cfg->Profile);
   }

   Ret = venc_d3d12_h264_level_idc(Cfg->Level, &LevelIdc, Err);
   if (Ret != VENC_D3D12_OK)
      return Ret;

   /* 三个标志位，0x8 与未定义的位都不支持；8×8 变换只在 HIGH。 */
   if ((Cfg->ConfigurationFlags &
        ~(VENC_D3D12_H264_FLAG_CONSTRAINED_INTRAPREDICTION |
          VENC_D3D12_H264_FLAG_ADAPTIVE_8X8_TRANSFORM |
          VENC_D3D12_H264_FLAG_CABAC_ENCODING)) != 0u)
      return reject(Err, VENC_D3D12_REJ_FLAG, "ConfigurationFlags",
                    Cfg->ConfigurationFlags);
   if ((Cfg->ConfigurationFlags & VENC_D3D12_H264_FLAG_ADAPTIVE_8X8_TRANSFORM) &&
       (ProfileIdc != VENC_H264_PROFILE_HIGH))
      return reject(Err, VENC_D3D12_REJ_FLAG, "ConfigurationFlags",
                    Cfg->ConfigurationFlags);

   /* 直接预测的三种取值都收下：本库不编 B 片，取值不进寄存器。 */
   if (Cfg->DirectModeConfig > VENC_D3D12_H264_DIRECT_SPATIAL)
      return reject(Err, VENC_D3D12_REJ_DIRECT, "DirectModeConfig",
                    Cfg->DirectModeConfig);

   if (Cfg->DisableDeblockingFilterConfig > VENC_D3D12_H264_DEBLOCK_SLICE_BOUNDARIES)
      return reject(Err, VENC_D3D12_REJ_DEBLOCK, "DisableDeblockingFilterConfig",
                    Cfg->DisableDeblockingFilterConfig);

   if (Cfg->SubregionLayoutMode != VENC_D3D12_SUBREGION_FULL_FRAME)
      return reject(Err, VENC_D3D12_REJ_SUBREGION, "FrameSubregionLayoutMode",
                    Cfg->SubregionLayoutMode);

   /* GOP：周期见 gop_period_check；POC 只收类型 0 与 2，两个长度位与参数集
    * 同界。 */
   Ret = gop_period_check(Cfg->GOPLength, Cfg->PPicturePeriod, Err);
   if (Ret != VENC_D3D12_OK)
      return Ret;
   if ((Cfg->PicOrderCntType != 0u) && (Cfg->PicOrderCntType != 2u))
      return reject(Err, VENC_D3D12_REJ_GOP, "pic_order_cnt_type",
                    Cfg->PicOrderCntType);
   if (Cfg->Log2MaxFrameNumMinus4 > VENC_H264_LOG2_MAX_FRAME_NUM_MINUS4)
      return reject(Err, VENC_D3D12_REJ_GOP, "log2_max_frame_num_minus4",
                    Cfg->Log2MaxFrameNumMinus4);
   if (Cfg->Log2MaxPocLsbMinus4 > VENC_H264_LOG2_MAX_POC_LSB_MINUS4)
      return reject(Err, VENC_D3D12_REJ_GOP, "log2_max_pic_order_cnt_lsb_minus4",
                    Cfg->Log2MaxPocLsbMinus4);

   if (Ext == NULL)
      return VENC_D3D12_OK;

   /* 宿主按 D3D12 规范第 6.0.0 节写的固定项与两个标志换过来的三项。 */
   Ext->Profile = ProfileIdc;
   Ext->PocType = Cfg->PicOrderCntType;
   Ext->Log2MaxFrameNumMinus4 = Cfg->Log2MaxFrameNumMinus4;
   Ext->Log2MaxPocLsbMinus4 = Cfg->Log2MaxPocLsbMinus4;
   Ext->EntropyCabac =
      ((Cfg->ConfigurationFlags & VENC_D3D12_H264_FLAG_CABAC_ENCODING) != 0u) ?
      1u : 0u;
   Ext->Transform8x8 =
      ((Cfg->ConfigurationFlags & VENC_D3D12_H264_FLAG_ADAPTIVE_8X8_TRANSFORM) != 0u) ?
      1u : 0u;
   Ext->ConstrainedIntra =
      ((Cfg->ConfigurationFlags &
        VENC_D3D12_H264_FLAG_CONSTRAINED_INTRAPREDICTION) != 0u) ? 1u : 0u;
   Ext->Direct8x8 = 1u;
   Ext->NumRefIdxL0 = VENC_H264_REF_IDX_DEFAULT;
   Ext->NumRefIdxL1 = VENC_H264_REF_IDX_DEFAULT;
   Ext->PicInitQp = VENC_H264_PIC_INIT_QP;
   Ext->ChromaQpOffset = 0;
   Ext->SecondChromaQpOffset = 0;
   Ext->WeightedPred = 0u;
   Ext->DeblockPresent = 1u;
   Ext->PpsId = Cfg->PpsId;

   return VENC_D3D12_OK;
}

/*
 * 每帧的参考核对，H.264 与 HEVC 同构；返回 VENC_D3D12_OK 或原因码。
 *
 * 本库一帧最多引用一张参考图：P 帧的 L0 恰好一项，L1 为 0；帧内帧（IDR 与 I）不带
 * L0 参考。
 * L0 的第一项是参考在描述符表里的下标，必须落在表内。
 *
 * 描述符表是主机管理的 DPB，条目数不设上限。D3D12 视频编码规范写明：硬件对参考
 * 个数的限制是 L0 与 L1 引用的唯一参考图数，主机可以在 DPB 里保留多于硬件能引用
 * 的图。上游 mesa 的 Media Foundation 编码前端在参考 P 帧的描述符表里同时放上一帧
 * 与本帧，共 2 条，而 L0 仅 1 项。当库要求表里恰好 1 条时，这些 P 帧全部被拒，
 * 该前端无法编码。因此，库仅按 L0 取参考，不限制表的条目数。
 */
static uint32_t
frame_refs_check (uint32_t IsIntra, uint32_t List0Count, uint32_t List1Count,
                  uint32_t DescCount, uint32_t L0Index, VENC_D3D12_ERROR *Err)
{
   if (List1Count != 0u)
      return reject(Err, VENC_D3D12_REJ_REF, "List1ReferenceFramesCount",
                    List1Count);

   if (!IsIntra) {
      if (List0Count != 1u)
         return reject(Err, VENC_D3D12_REJ_REF, "List0ReferenceFramesCount",
                       List0Count);
      if (DescCount == 0u)
         return reject(Err, VENC_D3D12_REJ_REF,
                       "ReferenceFramesReconPictureDescriptorsCount", DescCount);
      if (L0Index >= DescCount)
         return reject(Err, VENC_D3D12_REJ_REF, "List0ReferenceFrame", L0Index);
   } else if (List0Count != 0u) {
      return reject(Err, VENC_D3D12_REJ_REF, "List0ReferenceFramesCount",
                    List0Count);
   }

   return VENC_D3D12_OK;
}

/* D3D12 的帧类型换成本库的帧类型：IDR、P、I 三种，B 帧本库不编。两种编码的 D3D12
 * 帧类型枚举同值，换算只写这一份。 */
static uint32_t
frame_type_map (uint32_t FrameType, uint32_t *Out, VENC_D3D12_ERROR *Err)
{
   switch (FrameType) {
   case VENC_D3D12_FRAME_IDR:
      *Out = VENC_FRAME_IDR;
      return VENC_D3D12_OK;
   case VENC_D3D12_FRAME_P:
      *Out = VENC_FRAME_P;
      return VENC_D3D12_OK;
   case VENC_D3D12_FRAME_I:
      *Out = VENC_FRAME_I;
      return VENC_D3D12_OK;
   default:
      return reject(Err, VENC_D3D12_REJ_FRAME_TYPE, "FrameType", FrameType);
   }
}

/* H.264 8.2.4.1：帧编码短期参考的 PicNum（FrameNumWrap）。 */
static int32_t
h264_short_term_pic_num (uint32_t Fdon, uint32_t CurrFrameNum,
                         uint32_t MaxFrameNum)
{
   uint32_t Fn = Fdon % MaxFrameNum;

   return (Fn > CurrFrameNum) ? ((int32_t)Fn - (int32_t)MaxFrameNum) :
                                (int32_t)Fn;
}

/*
 * 开关打开时把 H.264 参考标记与列表修改规范化为定长 VENC_H264_REFMARK：
 * - IDR：adaptive=1 置 LongTermReferenceFlag=1，忽略操作列表、仅核对操作码在 0～6，
 *   L0 修改必须为 0（规约 D3D12_Video_Encoding_H264_HEVC.md:2934-2940；Chromium
 *   d3d12_video_encode_h264_delegate.cc:474-479, 534-540；mesa 前端占位 1 条）；
 * - 非参考帧（UsedAsReference=0）：片头无 dec_ref_pic_marking()，忽略 MMCO 不写也不拒
 *   （Chromium L1T2 T1 / L1T3 T2 仍带 adaptive=1 与 MMCO）；
 * - P/I 参考帧：adaptive=1 时收至多 3 条真实 MMCO（1～6），结束码 0 可有可无；
 * - P 帧 L0 修改：收至多 1 条真实修改（idc=0/1/2），结束码 3 可有可无；帧内帧必须为 0；
 * - L1 修改一律必须为 0。
 */
static uint32_t
h264_refmark_normalize (const VENC_D3D12_H264_PIC *Pic, uint32_t FrameType,
                        uint32_t IsIntra, VENC_H264_REFMARK *Rm,
                        VENC_D3D12_ERROR *Err)
{
   uint32_t I;

   memset(Rm, 0, sizeof(*Rm));

   if (Pic->List1RefPicModificationsCount != 0u)
      return reject(Err, VENC_D3D12_REJ_MARKING,
                    "List1RefPicModificationsCount",
                    Pic->List1RefPicModificationsCount);

   if (Pic->AdaptiveRefPicMarkingModeFlag > 1u)
      return reject(Err, VENC_D3D12_REJ_MARKING,
                    "adaptive_ref_pic_marking_mode_flag",
                    Pic->AdaptiveRefPicMarkingModeFlag);

   /* 1. 参考列表 0 修改。 */
   if (IsIntra) {
      if (Pic->List0RefPicModificationsCount != 0u)
         return reject(Err, VENC_D3D12_REJ_MARKING,
                       "List0RefPicModificationsCount",
                       Pic->List0RefPicModificationsCount);
   } else if (Pic->List0RefPicModificationsCount != 0u) {
      uint32_t ModCount = 0u;

      if (Pic->L0Mods == NULL)
         return reject(Err, VENC_D3D12_REJ_INPUT, "pList0RefPicModifications",
                       Pic->List0RefPicModificationsCount);
      for (I = 0u; I < Pic->List0RefPicModificationsCount; I++) {
         uint32_t Idc = Pic->L0Mods[I].ModificationOfPicNumsIdc;
         uint32_t Num;

         if (Idc == 3u)
            break;
         if (Idc > 2u)
            return reject(Err, VENC_D3D12_REJ_MARKING,
                          "modification_of_pic_nums_idc", Idc);
         if (ModCount >= VENC_H264_MAX_L0_MODS)
            return reject(Err, VENC_D3D12_REJ_MARKING,
                          "List0RefPicModificationsCount",
                          Pic->List0RefPicModificationsCount);
         if (Idc == 2u) {
            Num = Pic->L0Mods[I].LongTermPicNum;
            if (Num > 0xFFFFu)
               return reject(Err, VENC_D3D12_REJ_MARKING, "long_term_pic_num",
                             Num);
         } else {
            Num = Pic->L0Mods[I].AbsDiffPicNumMinus1;
            if (Num > 0xFFFFu)
               return reject(Err, VENC_D3D12_REJ_MARKING,
                             "abs_diff_pic_num_minus1", Num);
         }
         Rm->L0Mod.Flag = 1u;
         Rm->L0Mod.Idc = Idc;
         Rm->L0Mod.Num = Num;
         ModCount++;
      }
   }

   /* 2. 参考标记（dec_ref_pic_marking）。 */
   if (FrameType == VENC_FRAME_IDR) {
      if (Pic->AdaptiveRefPicMarkingModeFlag == 0u) {
         if (Pic->RefPicMarkingOperationsCommandsCount != 0u)
            return reject(Err, VENC_D3D12_REJ_MARKING,
                          "RefPicMarkingOperationsCommandsCount",
                          Pic->RefPicMarkingOperationsCommandsCount);
         return VENC_D3D12_OK;
      }
      if (Pic->RefPicMarkingOperationsCommandsCount != 0u) {
         if (Pic->Mmco == NULL)
            return reject(Err, VENC_D3D12_REJ_INPUT,
                          "pRefPicMarkingOperationsCommands",
                          Pic->RefPicMarkingOperationsCommandsCount);
         for (I = 0u; I < Pic->RefPicMarkingOperationsCommandsCount; I++) {
            uint32_t Op = Pic->Mmco[I].MemoryManagementControlOperation;

            if (Op > 6u)
               return reject(Err, VENC_D3D12_REJ_MARKING,
                             "memory_management_control_operation", Op);
            if (Op == 0u)
               break;
         }
      }
      Rm->LongTermReferenceFlag = 1u;
      return VENC_D3D12_OK;
   }

   /* 非参考帧：nal_ref_idc=0，片头没有 dec_ref_pic_marking()，一律忽略。 */
   if (Pic->UsedAsReference == 0u)
      return VENC_D3D12_OK;

   if (Pic->AdaptiveRefPicMarkingModeFlag == 0u) {
      if (Pic->RefPicMarkingOperationsCommandsCount != 0u)
         return reject(Err, VENC_D3D12_REJ_MARKING,
                       "RefPicMarkingOperationsCommandsCount",
                       Pic->RefPicMarkingOperationsCommandsCount);
      return VENC_D3D12_OK;
   }

   if (Pic->RefPicMarkingOperationsCommandsCount != 0u && Pic->Mmco == NULL)
      return reject(Err, VENC_D3D12_REJ_INPUT,
                    "pRefPicMarkingOperationsCommands",
                    Pic->RefPicMarkingOperationsCommandsCount);

   Rm->Adaptive = 1u;
   for (I = 0u; I < Pic->RefPicMarkingOperationsCommandsCount; I++) {
      uint32_t Op = Pic->Mmco[I].MemoryManagementControlOperation;
      uint32_t Param = 0u;
      uint32_t LtIdx = 0u;

      if (Op == 0u)
         break;
      if (Op > 6u)
         return reject(Err, VENC_D3D12_REJ_MARKING,
                       "memory_management_control_operation", Op);
      if (Rm->MmcoCount >= VENC_H264_MAX_MMCO)
         return reject(Err, VENC_D3D12_REJ_MARKING,
                       "RefPicMarkingOperationsCommandsCount",
                       Pic->RefPicMarkingOperationsCommandsCount);
      switch (Op) {
      case 1u:
         Param = Pic->Mmco[I].DifferenceOfPicNumsMinus1;
         if (Param > 0xFFFFu)
            return reject(Err, VENC_D3D12_REJ_MARKING,
                          "difference_of_pic_nums_minus1", Param);
         break;
      case 2u:
         Param = Pic->Mmco[I].LongTermPicNum;
         if (Param > 0xFFFFu)
            return reject(Err, VENC_D3D12_REJ_MARKING, "long_term_pic_num",
                          Param);
         break;
      case 3u:
         Param = Pic->Mmco[I].DifferenceOfPicNumsMinus1;
         LtIdx = Pic->Mmco[I].LongTermFrameIdx;
         if (Param > 0xFFFFu)
            return reject(Err, VENC_D3D12_REJ_MARKING,
                          "difference_of_pic_nums_minus1", Param);
         if (LtIdx > 0xFu)
            return reject(Err, VENC_D3D12_REJ_MARKING, "long_term_frame_idx",
                          LtIdx);
         break;
      case 4u:
         Param = Pic->Mmco[I].MaxLongTermFrameIdxPlus1;
         if (Param > 0xFFFFu)
            return reject(Err, VENC_D3D12_REJ_MARKING,
                          "max_long_term_frame_idx_plus1", Param);
         break;
      case 5u:
         break;
      case 6u:
         Param = Pic->Mmco[I].LongTermFrameIdx;
         if (Param > 0xFFFFu)
            return reject(Err, VENC_D3D12_REJ_MARKING, "long_term_frame_idx",
                          Param);
         break;
      default:
         return reject(Err, VENC_D3D12_REJ_MARKING,
                       "memory_management_control_operation", Op);
      }
      Rm->Mmco[Rm->MmcoCount].Op = Op;
      Rm->Mmco[Rm->MmcoCount].Param = Param;
      Rm->Mmco[Rm->MmcoCount].LtIdx = LtIdx;
      Rm->MmcoCount++;
   }

   return VENC_D3D12_OK;
}

/*
 * P 帧参考一致性核对（Descs 非空时）：保证解码端构造出的 RefPicList0[0] 与硬件
 * 读的 L0[0] 重建帧是同一张图。
 * - idc=2：L0[0] 必须是长期参考且 LongTermPictureIdx == long_term_pic_num；
 * - idc=0/1：L0[0] 必须是短期参考且 frame_num 等于按 8.2.4.3.1 算出的目标 PicNum；
 * - 无修改：L0[0] 必须是 8.2.4.2.1 默认排序的第一项（短期按 PicNum 降序在前，长期
 *   按 LongTermPicNum 升序在后；跳过上游 HMFT 放在表里的当前帧条目）。
 */
static uint32_t
h264_ref_consistency_check (const VENC_D3D12_H264_PIC *Pic,
                            const VENC_H264_REFMARK *Rm, uint32_t CurrFrameNum,
                            uint32_t MaxFrameNum, VENC_D3D12_ERROR *Err)
{
   const VENC_D3D12_H264_DESC *Ref;
   uint32_t L0 = Pic->List0ReferenceFrame;
   uint32_t J;

   if (Pic->Descs == NULL)
      return VENC_D3D12_OK;

   Ref = &Pic->Descs[L0];
   if (Rm->L0Mod.Flag != 0u) {
      if (Rm->L0Mod.Idc == 2u) {
         if (Ref->IsLongTermReference == 0)
            return reject(Err, VENC_D3D12_REJ_REF, "IsLongTermReference", 0u);
         if (Ref->LongTermPictureIdx != Rm->L0Mod.Num)
            return reject(Err, VENC_D3D12_REJ_REF, "long_term_pic_num",
                          Rm->L0Mod.Num);
         return VENC_D3D12_OK;
      }
      if (Ref->IsLongTermReference != 0)
         return reject(Err, VENC_D3D12_REJ_REF, "IsLongTermReference",
                       (uint32_t)Ref->IsLongTermReference);
      if (Rm->L0Mod.Num >= MaxFrameNum)
         return reject(Err, VENC_D3D12_REJ_MARKING, "abs_diff_pic_num_minus1",
                       Rm->L0Mod.Num);
      {
         uint32_t WantFn =
            (Rm->L0Mod.Idc == 0u) ?
               ((CurrFrameNum + MaxFrameNum - (Rm->L0Mod.Num + 1u)) % MaxFrameNum) :
               ((CurrFrameNum + Rm->L0Mod.Num + 1u) % MaxFrameNum);

         if ((Ref->FrameDecodingOrderNumber % MaxFrameNum) != WantFn)
            return reject(Err, VENC_D3D12_REJ_REF, "abs_diff_pic_num_minus1",
                          Rm->L0Mod.Num);
      }
      return VENC_D3D12_OK;
   }

   /* 无修改：按 H.264 8.2.4.2.1 默认排序核对 L0[0] 是否在最前。 */
   for (J = 0u; J < Pic->ReferenceFramesReconPictureDescriptorsCount; J++) {
      const VENC_D3D12_H264_DESC *Other = &Pic->Descs[J];

      if (J == L0)
         continue;
      /* 上游 HMFT 把当前帧的重建槽位也放进描述符表（与当前帧同 FDON 与 POC），
       * 它在解码本帧时还不在 DPB 里，不参与默认排序。 */
      if (Other->FrameDecodingOrderNumber == Pic->FrameDecodingOrderNumber &&
          Other->PictureOrderCountNumber == Pic->PictureOrderCountNumber)
         continue;
      if (Ref->IsLongTermReference != 0) {
         if (Other->IsLongTermReference == 0 ||
             Other->LongTermPictureIdx < Ref->LongTermPictureIdx)
            return reject(Err, VENC_D3D12_REJ_REF, "List0ReferenceFrame", L0);
      } else if (Other->IsLongTermReference == 0) {
         int32_t RefPn = h264_short_term_pic_num(Ref->FrameDecodingOrderNumber,
                                                 CurrFrameNum, MaxFrameNum);
         int32_t OtherPn = h264_short_term_pic_num(
            Other->FrameDecodingOrderNumber, CurrFrameNum, MaxFrameNum);

         if (OtherPn > RefPn)
            return reject(Err, VENC_D3D12_REJ_REF, "List0ReferenceFrame", L0);
      }
   }

   return VENC_D3D12_OK;
}

uint32_t
venc_d3d12_h264_frame (const VENC_D3D12_H264_PIC *Pic,
                       VENC_D3D12_H264_FRAME *Out, VENC_D3D12_ERROR *Err)
{
   VENC_H264_REFMARK RefMark;
   uint32_t MaxFrameNum;
   uint32_t FrameNum;
   uint32_t FrameType;
   uint32_t IsIntra;
   uint32_t Ret;

   error_clear(Err);
   if (Pic == NULL)
      return reject(Err, VENC_D3D12_REJ_INPUT, "pic", 0u);
   if (Out == NULL)
      return reject(Err, VENC_D3D12_REJ_INPUT, "out", 0u);
   memset(Out, 0, sizeof(*Out));
   memset(&RefMark, 0, sizeof(RefMark));

   Ret = frame_type_map(Pic->FrameType, &FrameType, Err);
   if (Ret != VENC_D3D12_OK)
      return Ret;
   IsIntra = venc_frame_is_intra(FrameType);

   /* 编解码数据的两个标志都不支持（受限帧内片的请求、参考表覆盖的请求），其余
    * 未定义的位同样拒绝。 */
   if (Pic->Flags != 0u)
      return reject(Err, VENC_D3D12_REJ_PIC_FLAG, "Flags", Pic->Flags);

   if (Pic->TemporalLayerIndex != 0u)
      return reject(Err, VENC_D3D12_REJ_TEMPORAL, "TemporalLayerIndex",
                    Pic->TemporalLayerIndex);

   Ret = frame_refs_check(IsIntra, Pic->List0ReferenceFramesCount,
                          Pic->List1ReferenceFramesCount,
                          Pic->ReferenceFramesReconPictureDescriptorsCount,
                          Pic->List0ReferenceFrame, Err);
   if (Ret != VENC_D3D12_OK)
      return Ret;

   if (Pic->AllowLtrRefMark == 0u) {
      if (Pic->AdaptiveRefPicMarkingModeFlag != 0u)
         return reject(Err, VENC_D3D12_REJ_MARKING,
                       "adaptive_ref_pic_marking_mode_flag",
                       Pic->AdaptiveRefPicMarkingModeFlag);
      if (Pic->RefPicMarkingOperationsCommandsCount != 0u)
         return reject(Err, VENC_D3D12_REJ_MARKING,
                       "RefPicMarkingOperationsCommandsCount",
                       Pic->RefPicMarkingOperationsCommandsCount);
      if (Pic->List0RefPicModificationsCount != 0u)
         return reject(Err, VENC_D3D12_REJ_MARKING,
                       "List0RefPicModificationsCount",
                       Pic->List0RefPicModificationsCount);
      if (Pic->List1RefPicModificationsCount != 0u)
         return reject(Err, VENC_D3D12_REJ_MARKING,
                       "List1RefPicModificationsCount",
                       Pic->List1RefPicModificationsCount);
   } else {
      Ret = h264_refmark_normalize(Pic, FrameType, IsIntra, &RefMark, Err);
      if (Ret != VENC_D3D12_OK)
         return Ret;
   }

   /* QP 图：不带图（0）或项数恰好是按 QPMapRegionPixelsSize 算出的项数时通过。项的
    * 取值与使用与否由录制层核对，这里只判个数。 */
   if (Pic->QPMapValuesCount != 0u &&
       Pic->QPMapValuesCount != Pic->QPMapBlocks)
      return reject(Err, VENC_D3D12_REJ_QP_MAP, "QPMapValuesCount",
                    Pic->QPMapValuesCount);

   if (Pic->Log2MaxFrameNumMinus4 > VENC_H264_LOG2_MAX_FRAME_NUM_MINUS4)
      return reject(Err, VENC_D3D12_REJ_GOP, "log2_max_frame_num_minus4",
                    Pic->Log2MaxFrameNumMinus4);

   MaxFrameNum = 1u << (Pic->Log2MaxFrameNumMinus4 + 4u);
   FrameNum = Pic->FrameDecodingOrderNumber % MaxFrameNum;

   if (Pic->AllowLtrRefMark != 0u && !IsIntra) {
      Ret = h264_ref_consistency_check(Pic, &RefMark, FrameNum, MaxFrameNum,
                                       Err);
      if (Ret != VENC_D3D12_OK)
         return Ret;
   }

   Out->FrameType = FrameType;
   Out->NonRef = (Pic->UsedAsReference != 0u) ? 0u : 1u;
   Out->FrameNum = FrameNum;
   Out->Poc = Pic->PictureOrderCountNumber;
   Out->IdrPicId = Pic->IdrPicId;
   Out->RefDescriptorIndex = IsIntra ? 0u : Pic->List0ReferenceFrame;
   Out->RefMark = RefMark;

   return VENC_D3D12_OK;
}

/* ---- H.264 长期参考的会话状态 ---- */

/* 能记进 Established 位的长期帧索引上限（16 位掩码）。 */
#define H264_LTR_MAX_INDEX 15u

void
venc_d3d12_h264_ltr_reset (VENC_D3D12_H264_LTR *Ltr)
{
   if (Ltr == NULL)
      return;
   memset(Ltr, 0, sizeof(*Ltr));
}

/* 这一帧看到的那一份状态：这一帧就是上一次记过的那一帧（命令列表 Reset 之后重录）
 * 时取 Prev 那一份，重录算出来的状态与第一次相同。 */
static void
h264_ltr_effective (const VENC_D3D12_H264_LTR *Ltr,
                    const VENC_D3D12_H264_FRAME *Frame, uint32_t *Max,
                    uint32_t *Established, uint32_t *Frames)
{
   const int Replay = Ltr->HasLast != 0u && Frame != NULL &&
                      Ltr->LastFrameNum == Frame->FrameNum &&
                      Ltr->LastPoc == Frame->Poc;

   *Max = Replay ? Ltr->PrevMaxLongTermFrameIdxPlus1 : Ltr->MaxLongTermFrameIdxPlus1;
   *Established = Replay ? Ltr->PrevEstablished : Ltr->Established;
   *Frames = Replay ? Ltr->PrevFrames : Ltr->Frames;
}

/* 一条 MMCO 对（Max, Established）的作用。Check 非 0 时只核对不改（核对用一份副本），
 * 为 0 时改这一份副本。参数越界、或引用了本会话没建立的长期帧索引时按 SESSION 拒绝。 */
static uint32_t
h264_ltr_mmco (uint32_t *Max, uint32_t *Established, int Check,
               const VENC_D3D12_H264_FRAME *Frame, VENC_D3D12_ERROR *Err)
{
   const VENC_H264_REFMARK *Rm = &Frame->RefMark;
   uint32_t I;

   for (I = 0u; I < Rm->MmcoCount && I < VENC_H264_MAX_MMCO; I++) {
      const VENC_H264_MMCO *Op = &Rm->Mmco[I];

      if (Op->Op == 2u) {
         /* 把一个长期参考标为不作参考：解码端手上得有这个索引的图。 */
         if (Op->Param > H264_LTR_MAX_INDEX)
            return reject(Err, VENC_D3D12_REJ_SESSION, "long_term_pic_num",
                          Op->Param);
         if (Check && (*Established & (1u << Op->Param)) == 0u)
            return reject(Err, VENC_D3D12_REJ_SESSION, "long_term_pic_num",
                          Op->Param);
         *Established &= ~(1u << Op->Param);
      } else if (Op->Op == 3u) {
         /* 把一个短期参考转成长期参考：索引不能超过 MaxLongTermFrameIdx。 */
         if (Op->LtIdx > H264_LTR_MAX_INDEX || (Check && Op->LtIdx >= *Max))
            return reject(Err, VENC_D3D12_REJ_SESSION, "long_term_frame_idx",
                          Op->LtIdx);
         *Established |= 1u << Op->LtIdx;
      } else if (Op->Op == 4u) {
         /* 重设 MaxLongTermFrameIdx，并把更大的索引标为不作参考。 */
         if (Op->Param > H264_LTR_MAX_INDEX + 1u)
            return reject(Err, VENC_D3D12_REJ_SESSION,
                          "max_long_term_frame_idx_plus1", Op->Param);
         *Established &= Op->Param >= H264_LTR_MAX_INDEX + 1u ?
                         0xFFFFu : ((1u << Op->Param) - 1u);
         *Max = Op->Param;
      } else if (Op->Op == 5u) {
         /* 全部标为不作参考，MaxLongTermFrameIdx 复位。 */
         *Established = 0u;
         *Max = 0u;
      } else if (Op->Op == 6u) {
         /* 把本帧记为某个长期帧索引：索引不能超过 MaxLongTermFrameIdx。 */
         if (Op->Param > H264_LTR_MAX_INDEX || (Check && Op->Param >= *Max))
            return reject(Err, VENC_D3D12_REJ_SESSION, "long_term_frame_idx",
                          Op->Param);
         *Established |= 1u << Op->Param;
      }
      /* op 1 只动短期参考，长期帧索引不变。 */
   }

   return VENC_D3D12_OK;
}

uint32_t
venc_d3d12_h264_ltr_check (const VENC_D3D12_H264_LTR *Ltr,
                           const VENC_D3D12_H264_FRAME *Frame,
                           VENC_D3D12_ERROR *Err)
{
   uint32_t Max, Established, Frames;

   error_clear(Err);
   if (Ltr == NULL || Frame == NULL)
      return reject(Err, VENC_D3D12_REJ_INPUT, "ltr", 0u);

   h264_ltr_effective(Ltr, Frame, &Max, &Established, &Frames);

   /* 一次编码器会话的第一帧必须是 IDR：应用换分辨率重建编码器时解码端已经把旧的
    * DPB 丢掉，第一帧若不是 IDR，这一帧（以及它之后直到下一个 IDR 的帧）在解码端
    * 没有能参考的图。 */
   if (Frames == 0u && Frame->FrameType == VENC_H264_FRAME_P)
      return reject(Err, VENC_D3D12_REJ_SESSION, "FrameType", Frame->FrameType);

   /* L0 修改指向长期帧索引（modification_of_pic_nums_idc = 2）时，这一帧参考的图
    * 必须在本会话里建立过。 */
   if (Frame->RefMark.L0Mod.Flag != 0u && Frame->RefMark.L0Mod.Idc == 2u &&
       (Frame->RefMark.L0Mod.Num > H264_LTR_MAX_INDEX ||
        (Established & (1u << Frame->RefMark.L0Mod.Num)) == 0u))
      return reject(Err, VENC_D3D12_REJ_SESSION, "long_term_pic_num",
                    Frame->RefMark.L0Mod.Num);

   if (Frame->NonRef != 0u || Frame->RefMark.Adaptive == 0u)
      return VENC_D3D12_OK;

   return h264_ltr_mmco(&Max, &Established, 1, Frame, Err);
}

void
venc_d3d12_h264_ltr_next (VENC_D3D12_H264_LTR *Ltr,
                          const VENC_D3D12_H264_FRAME *Frame)
{
   uint32_t Max, Established, Frames;

   if (Ltr == NULL || Frame == NULL)
      return;

   h264_ltr_effective(Ltr, Frame, &Max, &Established, &Frames);
   Ltr->PrevMaxLongTermFrameIdxPlus1 = Max;
   Ltr->PrevEstablished = Established;
   Ltr->PrevFrames = Frames;
   Ltr->LastFrameNum = Frame->FrameNum;
   Ltr->LastPoc = Frame->Poc;
   Ltr->HasLast = 1u;
   Frames++;

   if (Frame->FrameType == VENC_H264_FRAME_IDR) {
      /* 8.2.5.1：IDR 的 long_term_reference_flag 置 1 时本帧记为长期帧索引 0、
       * MaxLongTermFrameIdx = 0；置 0 时没有长期帧索引。片头这两项由
       * venc_d3d12_h264_frame 归一化，与解码端读到的一致。 */
      if (Frame->RefMark.LongTermReferenceFlag != 0u) {
         Max = 1u;
         Established = 1u;
      } else {
         Max = 0u;
         Established = 0u;
      }
   } else if (Frame->NonRef == 0u && Frame->RefMark.Adaptive != 0u) {
      h264_ltr_mmco(&Max, &Established, 0, Frame, NULL);
   }

   Ltr->MaxLongTermFrameIdxPlus1 = Max;
   Ltr->Established = Established;
   Ltr->Frames = Frames;
}

/* ---- HEVC ---- */

/* 编码宽高按 8 对齐：VEPU580 的 CTU 与最小 CU 都是 8 的倍数，宿主的 SPS 必须与
 * 它相等，否则边界上的 CU 划分不同。 */
static uint32_t
align8 (uint32_t Value)
{
   return (Value + VENC_H265_MIN_CB_SIZE - 1u) / VENC_H265_MIN_CB_SIZE *
          VENC_H265_MIN_CB_SIZE;
}

uint32_t
venc_d3d12_hevc_ps (const VENC_D3D12_HEVC_CONFIG *Cfg, VENC_H265_EXT_PS *Ext,
                    VENC_D3D12_ERROR *Err)
{
   uint32_t LevelIdc;
   uint32_t Ret;

   error_clear(Err);
   if (Cfg == NULL)
      return reject(Err, VENC_D3D12_REJ_INPUT, "cfg", 0u);
   if (Ext != NULL)
      memset(Ext, 0, sizeof(*Ext));

   if (Cfg->Profile != VENC_D3D12_HEVC_PROFILE_MAIN)
      return reject(Err, VENC_D3D12_REJ_PROFILE, "profile", Cfg->Profile);

   Ret = venc_d3d12_hevc_level_idc(Cfg->Level, &LevelIdc, Err);
   if (Ret != VENC_D3D12_OK)
      return Ret;

   if (Cfg->Tier != VENC_D3D12_HEVC_TIER_MAIN)
      return reject(Err, VENC_D3D12_REJ_TIER, "tier", Cfg->Tier);

   /* 只收跨片环路滤波的关闭位、SAO 与 AMP；受限帧内片、长期参考、变换跳过、受限
    * 帧内预测与未定义的位都不支持。AMP 收下只填 AmpEnabled，不改硬件的分割方式：
    * VEPU580 的帧间 CU 只用 PART_2Nx2N，它的 part_mode 码字与 amp_enabled_flag
    * 无关，两种取值下硬件写出的码流相同（见 venc_h265.h 中 VENC_H265_EXT_PS 的
    * 说明）。 */
   if ((Cfg->ConfigurationFlags &
        ~(VENC_D3D12_HEVC_FLAG_DISABLE_LOOP_FILTER_ACROSS_SLICES |
          VENC_D3D12_HEVC_FLAG_ENABLE_SAO_FILTER |
          VENC_D3D12_HEVC_FLAG_USE_ASYMETRIC_MOTION_PARTITION)) != 0u)
      return reject(Err, VENC_D3D12_REJ_FLAG, "ConfigurationFlags",
                    Cfg->ConfigurationFlags);

   if (Cfg->SubregionLayoutMode != VENC_D3D12_SUBREGION_FULL_FRAME)
      return reject(Err, VENC_D3D12_REJ_SUBREGION, "FrameSubregionLayoutMode",
                    Cfg->SubregionLayoutMode);

   Ret = gop_period_check(Cfg->GOPLength, Cfg->PPicturePeriod, Err);
   if (Ret != VENC_D3D12_OK)
      return Ret;
   if (Cfg->Log2MaxPocLsbMinus4 > VENC_H265_LOG2_MAX_POC_LSB_MINUS4)
      return reject(Err, VENC_D3D12_REJ_GOP, "log2_max_pic_order_cnt_lsb_minus4",
                    Cfg->Log2MaxPocLsbMinus4);

   /* 硬件固定的六项：CU 8×8～64×64、TU 4×4～32×32、两个变换层次深度 0/0。 */
   if (Cfg->MinLumaCodingUnitSize != VENC_D3D12_HEVC_CU_8X8)
      return reject(Err, VENC_D3D12_REJ_CU, "MinLumaCodingUnitSize",
                    Cfg->MinLumaCodingUnitSize);
   if (Cfg->MaxLumaCodingUnitSize != VENC_D3D12_HEVC_CU_64X64)
      return reject(Err, VENC_D3D12_REJ_CU, "MaxLumaCodingUnitSize",
                    Cfg->MaxLumaCodingUnitSize);
   if (Cfg->MinLumaTransformUnitSize != VENC_D3D12_HEVC_TU_4X4)
      return reject(Err, VENC_D3D12_REJ_TU, "MinLumaTransformUnitSize",
                    Cfg->MinLumaTransformUnitSize);
   if (Cfg->MaxLumaTransformUnitSize != VENC_D3D12_HEVC_TU_32X32)
      return reject(Err, VENC_D3D12_REJ_TU, "MaxLumaTransformUnitSize",
                    Cfg->MaxLumaTransformUnitSize);
   if (Cfg->MaxTransformHierarchyDepthInter != VENC_H265_MAX_TR_DEPTH)
      return reject(Err, VENC_D3D12_REJ_TR_DEPTH,
                    "max_transform_hierarchy_depth_inter",
                    Cfg->MaxTransformHierarchyDepthInter);
   if (Cfg->MaxTransformHierarchyDepthIntra != VENC_H265_MAX_TR_DEPTH)
      return reject(Err, VENC_D3D12_REJ_TR_DEPTH,
                    "max_transform_hierarchy_depth_intra",
                    Cfg->MaxTransformHierarchyDepthIntra);

   if (Ext == NULL)
      return VENC_D3D12_OK;

   Ext->Profile = VENC_H265_PROFILE_MAIN;
   Ext->CodedWidth = align8(Cfg->Width);
   Ext->CodedHeight = align8(Cfg->Height);
   Ext->Log2MaxPocLsbMinus4 = Cfg->Log2MaxPocLsbMinus4;
   Ext->SaoEnabled =
      ((Cfg->ConfigurationFlags & VENC_D3D12_HEVC_FLAG_ENABLE_SAO_FILTER) != 0u) ?
      1u : 0u;
   Ext->LoopFilterAcrossSlices =
      ((Cfg->ConfigurationFlags &
        VENC_D3D12_HEVC_FLAG_DISABLE_LOOP_FILTER_ACROSS_SLICES) != 0u) ? 0u : 1u;
   Ext->SliceChromaQpOffsetsPresent = 1u;
   Ext->ListsModificationPresent = 0u;
   Ext->StrongIntraSmoothing = 0u;
   Ext->Log2MinCbMinus3 = 0u;
   Ext->Log2DiffMaxMinCb = 3u;
   Ext->Log2MinTbMinus2 = 0u;
   Ext->Log2DiffMaxMinTb = 3u;
   Ext->MaxTrDepthInter = VENC_H265_MAX_TR_DEPTH;
   Ext->MaxTrDepthIntra = VENC_H265_MAX_TR_DEPTH;
   Ext->AmpEnabled =
      ((Cfg->ConfigurationFlags &
        VENC_D3D12_HEVC_FLAG_USE_ASYMETRIC_MOTION_PARTITION) != 0u) ? 1u : 0u;
   Ext->LongTermRefsPresent = 0u;
   Ext->TransformSkip = 0u;
   Ext->ConstrainedIntraPred = 0u;
   Ext->PpsId = 0u;

   return VENC_D3D12_OK;
}

uint32_t
venc_d3d12_hevc_frame (const VENC_D3D12_HEVC_PIC *Pic,
                       VENC_D3D12_HEVC_FRAME *Out, VENC_D3D12_ERROR *Err)
{
   uint32_t FrameType;
   uint32_t IsIntra;
   uint32_t Ret;

   error_clear(Err);
   if (Pic == NULL)
      return reject(Err, VENC_D3D12_REJ_INPUT, "pic", 0u);
   if (Out == NULL)
      return reject(Err, VENC_D3D12_REJ_INPUT, "out", 0u);
   memset(Out, 0, sizeof(*Out));

   Ret = frame_type_map(Pic->FrameType, &FrameType, Err);
   if (Ret != VENC_D3D12_OK)
      return Ret;
   IsIntra = venc_frame_is_intra(FrameType);

   if (Pic->Flags != 0u)
      return reject(Err, VENC_D3D12_REJ_PIC_FLAG, "Flags", Pic->Flags);

   if (Pic->TemporalLayerIndex != 0u)
      return reject(Err, VENC_D3D12_REJ_TEMPORAL, "TemporalLayerIndex",
                    Pic->TemporalLayerIndex);

   Ret = frame_refs_check(IsIntra, Pic->List0ReferenceFramesCount,
                          Pic->List1ReferenceFramesCount,
                          Pic->ReferenceFramesReconPictureDescriptorsCount,
                          Pic->List0ReferenceFrame, Err);
   if (Ret != VENC_D3D12_OK)
      return Ret;

   if (Pic->List0RefPicModificationsCount != 0u)
      return reject(Err, VENC_D3D12_REJ_MARKING,
                    "List0RefPicModificationsCount",
                    Pic->List0RefPicModificationsCount);
   if (Pic->List1RefPicModificationsCount != 0u)
      return reject(Err, VENC_D3D12_REJ_MARKING,
                    "List1RefPicModificationsCount",
                    Pic->List1RefPicModificationsCount);

   /* QP 图：不带图（0）或项数恰好是按 QPMapRegionPixelsSize 算出的项数时通过。项的
    * 取值与使用与否由录制层核对，这里只判个数。 */
   if (Pic->QPMapValuesCount != 0u &&
       Pic->QPMapValuesCount != Pic->QPMapBlocks)
      return reject(Err, VENC_D3D12_REJ_QP_MAP, "QPMapValuesCount",
                    Pic->QPMapValuesCount);

   Out->FrameType = FrameType;
   Out->NonRef = (Pic->UsedAsReference != 0u) ? 0u : 1u;
   Out->Poc = Pic->PictureOrderCountNumber;
   Out->RefPoc = IsIntra ? 0u : Pic->RefPictureOrderCountNumber;
   Out->RefDescriptorIndex = IsIntra ? 0u : Pic->List0ReferenceFrame;

   return VENC_D3D12_OK;
}

uint32_t
venc_d3d12_hevc_dpb_check (const VENC_D3D12_HEVC_DPB *Dpb,
                           const VENC_D3D12_HEVC_FRAME *Frame,
                           VENC_D3D12_ERROR *Err)
{
   uint32_t I;

   error_clear(Err);
   if ((Dpb == NULL) || (Frame == NULL))
      return reject(Err, VENC_D3D12_REJ_INPUT, "dpb", 0u);
   if (venc_frame_is_intra(Frame->FrameType))
      return VENC_D3D12_OK;
   for (I = 0u; (I < Dpb->Count) && (I < 2u); I++) {
      if (Dpb->Poc[I] == Frame->RefPoc)
         return VENC_D3D12_OK;
   }
   return reject(Err, VENC_D3D12_REJ_REF, "RefPictureOrderCountNumber",
                 Frame->RefPoc);
}

void
venc_d3d12_hevc_dpb_next (VENC_D3D12_HEVC_DPB *Dpb,
                          const VENC_D3D12_HEVC_FRAME *Frame)
{
   if ((Dpb == NULL) || (Frame == NULL))
      return;
   Dpb->Count = 0u;
   if (!venc_frame_is_intra(Frame->FrameType))
      Dpb->Poc[Dpb->Count++] = Frame->RefPoc;
   if (Frame->NonRef == 0u)
      Dpb->Poc[Dpb->Count++] = Frame->Poc;
}

const char *
venc_d3d12_reason_name (uint32_t Code)
{
   switch (Code) {
   case VENC_D3D12_OK:                return "OK";
   case VENC_D3D12_REJ_INPUT:         return "INPUT";
   case VENC_D3D12_REJ_PROFILE:       return "PROFILE";
   case VENC_D3D12_REJ_LEVEL:         return "LEVEL";
   case VENC_D3D12_REJ_TIER:          return "TIER";
   case VENC_D3D12_REJ_FLAG:          return "FLAG";
   case VENC_D3D12_REJ_DIRECT:        return "DIRECT";
   case VENC_D3D12_REJ_DEBLOCK:       return "DEBLOCK";
   case VENC_D3D12_REJ_GOP:           return "GOP";
   case VENC_D3D12_REJ_SUBREGION:     return "SUBREGION";
   case VENC_D3D12_REJ_CU:            return "CU";
   case VENC_D3D12_REJ_TU:            return "TU";
   case VENC_D3D12_REJ_TR_DEPTH:      return "TR_DEPTH";
   case VENC_D3D12_REJ_FRAME_TYPE:    return "FRAME_TYPE";
   case VENC_D3D12_REJ_PIC_FLAG:      return "PIC_FLAG";
   case VENC_D3D12_REJ_REF:           return "REF";
   case VENC_D3D12_REJ_MARKING:       return "MARKING";
   case VENC_D3D12_REJ_QP_MAP:        return "QP_MAP";
   case VENC_D3D12_REJ_TEMPORAL:      return "TEMPORAL";
   case VENC_D3D12_REJ_RC_MODE:       return "RC_MODE";
   case VENC_D3D12_REJ_SESSION:       return "SESSION";
   default:                           return "?";
   }
}
