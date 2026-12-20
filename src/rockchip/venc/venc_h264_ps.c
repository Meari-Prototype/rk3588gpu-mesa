/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-H264

/*
 * H.264 的 SPS 与 PPS。
 *
 * 两份参数集按 7.3.2.1.1 与 7.3.2.2 的语法顺序、7.4 的语义写成 Annex B 的字节流：
 * 每个 NAL 单元四字节起始码、NAL 头、RBSP 的内容与 rbsp_trailing_bits，内容里的
 * 00 00 00 至 00 00 03 由位写入器插防竞争字节（venc_bits.h）。基础段的两个语法
 * 寄存器 0x3B4、0x3B8 由同一份字段算出，两边不会写岔。
 *
 * 取值的来由：
 * - level 照 MPP（h264e_sps.c 的 h264e_sps_update）：调用方给下限，库只按尺寸上调。
 *   尺寸要求的一档由一帧宽、高方向的宏块数与 30 帧/秒按 Table A-1 选出：一帧的
 *   宏块数不超过 MaxFS、乘帧率不超过 MaxMBPS，且宽、高方向的宏块数都不超过
 *   Sqrt(MaxFS × 8)（A.3.1 的 f) 与 g)）。固定 QP 时码率不受控制，MaxBR、MaxCPB 与
 *   MinCR 的上限由调用方给的下限约束：例如 176×144、QP 10 的帧按尺寸只要 1.1 档，
 *   码流会超出 1.1 档 192 kbit/s 的 MaxBR，MPP 的缺省下限是 3.1。
 * - 编码的宽高按 16 向上对齐（pic_width_in_mbs_minus1 加一是这个宏块数）；配置的
 *   宽高更小时写 frame_cropping_flag，偏移以 4:2:0 的裁剪单位 2 像素计。
 * - profile 66 是 Constrained Baseline，置 constraint_set1_flag；77 与 100 的六位
 *   都置 0。7.4.2.1.1 的 NOTE 1 要求 profile 100 的前三位为 0；本库只编 I 片与
 *   P 片、不用加权预测，符合 Main 的约束，所以 66 置上这一位是准确的。
 * - 熵编码按 profile 定：A.2.1 要求 profile 66 的 entropy_coding_mode_flag 为 0，
 *   77 与 100 用 CABAC。transform_8x8_mode_flag 只在 100 写 1（它按 more_rbsp_data
 *   跟在 redundant_pic_cnt_present_flag 之后，66 与 77 不写这一段）。
 * - direct_8x8_inference_flag 取 1：A.3.2 的 c) 要求 Main 与 High 在相应的 level
 *   下为 1，Baseline 与 Constrained Baseline 没有 B 片、这一位不参与解码。
 * - 两个长度变量的位宽取 12，片头的 frame_num 与 poc_lsb 都是 16 位，正好够用。
 * - 外部参数集入口（venc_h264_ext_ps）的字段由调用方给：本层按次序核对范围后填出
 *   一份参数集，SpsLen 与 PpsLen 写 0——参数集字节由宿主写在码流开头，本层不写。
 *
 * 本层不分配内存、不写日志、没有全局可写状态，结果只取决于入参。
 */

#include <string.h>

#include "venc_bits.h"
#include "venc_h264.h"
#include "vepu580_regs.h"

/*
 * Table A-1 的档位：level_idc、MaxMBPS（宏块/秒）、MaxFS（宏块）。1b 档与 1 档的
 * 两个上限相同，只用 constraint_set3_flag 与 level_idc 11 一起表示，本库不选它。
 */
typedef struct VENC_H264_LEVEL {
   uint32_t     Idc;
   uint32_t     MaxMbps;
   uint32_t     MaxFs;
} VENC_H264_LEVEL;

static const VENC_H264_LEVEL ps_levels[] = {
   { 10u,    1485u,     99u },
   { 11u,    3000u,    396u },
   { 12u,    6000u,    396u },
   { 13u,   11880u,    396u },
   { 20u,   11880u,    396u },
   { 21u,   19800u,    792u },
   { 22u,   20250u,   1620u },
   { 30u,   40500u,   1620u },
   { 31u,  108000u,   3600u },
   { 32u,  216000u,   5120u },
   { 40u,  245760u,   8192u },
   { 41u,  245760u,   8192u },
   { 42u,  522240u,   8704u },
   { 50u,  589824u,  22080u },
   { 51u,  983040u,  36864u },
   { 52u, 2073600u,  36864u },
   { 60u, 4177920u, 139264u },
   { 61u, 8355840u, 139264u },
   { 62u, 16711680u, 139264u },
};

#define PS_LEVEL_COUNT (sizeof(ps_levels) / sizeof(ps_levels[0]))

static uint32_t
reject (VENC_H264_PS_ERROR *Err, uint32_t Code, const char *Field,
        uint32_t Value)
{
   if (Err != NULL) {
      Err->Code = Code;
      Err->Field = Field;
      Err->Value = Value;
   }
   return Code;
}

const char *
venc_h264_ps_reason_name (uint32_t Code)
{
   const char *Name = venc_h264_config_reason_name(Code);

   if (Name != NULL)
      return Name;
   if (Code == VENC_H264_PS_REJ_BUFFER)
      return "BUFFER";
   if (Code == VENC_H264_PS_REJ_LEVEL)
      return "LEVEL";
   return "?";
}

uint32_t
venc_h264_level_for_mbs (uint32_t MbsW, uint32_t MbsH)
{
   uint64_t Mbs = (uint64_t)MbsW * (uint64_t)MbsH;
   size_t I;

   /* 宏块数乘帧率会溢出 32 位，改核"宏块数不超过 MaxMBPS 除以帧率"，对整数
    * 与相乘等价。g) 的 Sqrt(MaxFS × 8) 用平方比较，不引入浮点。 */
   for (I = 0; I < PS_LEVEL_COUNT; I++) {
      uint64_t MaxFs8 = (uint64_t)ps_levels[I].MaxFs * 8u;

      if (Mbs <= ps_levels[I].MaxFs &&
          Mbs <= ps_levels[I].MaxMbps / VENC_H264_LEVEL_FPS &&
          (uint64_t)MbsW * MbsW <= MaxFs8 &&
          (uint64_t)MbsH * MbsH <= MaxFs8)
         return ps_levels[I].Idc;
   }

   /* 超出 Table A-1 的上限：给最高档，取值的合法性由宽高的检查保证。 */
   return ps_levels[PS_LEVEL_COUNT - 1u].Idc;
}

int
venc_h264_level_valid (uint32_t LevelIdc)
{
   size_t I;

   for (I = 0; I < PS_LEVEL_COUNT; I++) {
      if (ps_levels[I].Idc == LevelIdc)
         return 1;
   }
   return 0;
}

uint32_t
venc_h264_level_select (uint32_t LevelMin, uint32_t MbsW, uint32_t MbsH)
{
   uint32_t BySize = venc_h264_level_for_mbs(MbsW, MbsH);

   return (LevelMin > BySize) ? LevelMin : BySize;
}

/* 由配置算出两份参数集的全部字段，不写字节。 */
static void
ps_from_config (uint32_t Width, uint32_t Height, uint32_t Profile,
                uint32_t LevelMin, VENC_H264_PS *Ps)
{
   uint32_t MbsW = (Width + VENC_H264_DIM_ALIGN - 1u) / VENC_H264_DIM_ALIGN;
   uint32_t MbsH = (Height + VENC_H264_DIM_ALIGN - 1u) / VENC_H264_DIM_ALIGN;

   memset(Ps, 0, sizeof(*Ps));
   Ps->Width = Width;
   Ps->Height = Height;
   Ps->Profile = Profile;

   Ps->PicWidthInMbs = MbsW;
   Ps->PicHeightInMbs = MbsH;
   Ps->LevelIdc = venc_h264_level_select(LevelMin, MbsW, MbsH);

   /* 编码的宽高减配置的宽高就是补出来的像素；裁剪单位是 2 像素。 */
   Ps->CropLeft = 0u;
   Ps->CropRight = (MbsW * VENC_H264_DIM_ALIGN - Width) / VENC_H264_SUB_WIDTH_C;
   Ps->CropTop = 0u;
   Ps->CropBottom = (MbsH * VENC_H264_DIM_ALIGN - Height) /
                    VENC_H264_SUB_HEIGHT_C;

   Ps->ChromaFormatIdc = VENC_H264_CHROMA_FORMAT_IDC;
   Ps->Log2MaxFrameNumMinus4 = VENC_H264_LOG2_MAX_FRAME_NUM_MINUS4;
   Ps->Log2MaxPocLsbMinus4 = VENC_H264_LOG2_MAX_POC_LSB_MINUS4;
   Ps->MaxNumRefFrames = VENC_H264_MAX_NUM_REF_FRAMES;
   Ps->NumRefIdxL0 = VENC_H264_REF_IDX_DEFAULT;
   Ps->NumRefIdxL1 = VENC_H264_REF_IDX_DEFAULT;
   Ps->Direct8x8 = 1u;
   /* 66 只能是 CAVLC；77 与 100 有 CABAC。 */
   Ps->EntropyMode = (Profile == VENC_H264_PROFILE_BASELINE) ? 0u : 1u;
   Ps->Transform8x8 = (Profile == VENC_H264_PROFILE_HIGH) ? 1u : 0u;
   Ps->PicInitQp = VENC_H264_PIC_INIT_QP;
   Ps->ChromaQpOffset = 0u;
   Ps->SecondChromaQpOffset = 0u;
   Ps->WeightedPred = 0u;
   Ps->DeblockPresent = 1u;
   /* 外部参数集入口追回的三项：自写参数集时 PPS 编号 0、POC 类型 0、帧内预测不受限。 */
   Ps->PpsId = VENC_H264_PPS_ID;
   Ps->PocType = 0u;
   Ps->ConstrainedIntra = 0u;
}

/* 写 SPS 的一个 NAL 单元：NAL 头、seq_parameter_set_data 与回填的尾位。 */
static void
put_sps (VENC_BITS *Bits, const VENC_H264_PS *Ps)
{
   int High = (Ps->Profile == VENC_H264_PROFILE_HIGH);

   venc_bits_start_nal(Bits);
   venc_bits_put_bits(Bits, 0u, 1u);                    /* forbidden_zero_bit */
   venc_bits_put_bits(Bits, VENC_H264_NAL_REF_IDC, 2u);
   venc_bits_put_bits(Bits, VENC_H264_NAL_TYPE_SPS, 5u);

   venc_bits_put_bits(Bits, Ps->Profile, 8u);
   venc_bits_put_bits(Bits, 0u, 1u);                    /* constraint_set0_flag */
   venc_bits_put_bits(Bits,
                      (Ps->Profile == VENC_H264_PROFILE_BASELINE) ? 1u : 0u,
                      1u);                             /* constraint_set1_flag */
   venc_bits_put_bits(Bits, 0u, 1u);                    /* constraint_set2_flag */
   venc_bits_put_bits(Bits, 0u, 1u);                    /* constraint_set3_flag */
   venc_bits_put_bits(Bits, 0u, 1u);                    /* constraint_set4_flag */
   venc_bits_put_bits(Bits, 0u, 1u);                    /* constraint_set5_flag */
   venc_bits_put_bits(Bits, 0u, 2u);                    /* reserved_zero_2bits */
   venc_bits_put_bits(Bits, Ps->LevelIdc, 8u);
   venc_bits_put_ue(Bits, VENC_H264_SPS_ID);

   if (High) {
      venc_bits_put_ue(Bits, Ps->ChromaFormatIdc);
      venc_bits_put_ue(Bits, 0u);                       /* bit_depth_luma_minus8 */
      venc_bits_put_ue(Bits, 0u);                       /* bit_depth_chroma_minus8 */
      venc_bits_put_bits(Bits, 0u, 1u);   /* qpprime_y_zero_transform_bypass_flag */
      venc_bits_put_bits(Bits, 0u, 1u);            /* seq_scaling_matrix_present */
   }

   venc_bits_put_ue(Bits, Ps->Log2MaxFrameNumMinus4);
   venc_bits_put_ue(Bits, 0u);                           /* pic_order_cnt_type */
   venc_bits_put_ue(Bits, Ps->Log2MaxPocLsbMinus4);
   venc_bits_put_ue(Bits, Ps->MaxNumRefFrames);
   venc_bits_put_bits(Bits, 0u, 1u);      /* gaps_in_frame_num_value_allowed_flag */
   venc_bits_put_ue(Bits, Ps->PicWidthInMbs - 1u);
   venc_bits_put_ue(Bits, Ps->PicHeightInMbs - 1u);
   venc_bits_put_bits(Bits, 1u, 1u);                    /* frame_mbs_only_flag */
   venc_bits_put_bits(Bits, Ps->Direct8x8, 1u);

   if ((Ps->CropLeft | Ps->CropRight | Ps->CropTop | Ps->CropBottom) != 0u) {
      venc_bits_put_bits(Bits, 1u, 1u);                 /* frame_cropping_flag */
      venc_bits_put_ue(Bits, Ps->CropLeft);
      venc_bits_put_ue(Bits, Ps->CropRight);
      venc_bits_put_ue(Bits, Ps->CropTop);
      venc_bits_put_ue(Bits, Ps->CropBottom);
   } else {
      venc_bits_put_bits(Bits, 0u, 1u);
   }

   venc_bits_put_bits(Bits, 0u, 1u);             /* vui_parameters_present_flag */
   venc_bits_rbsp_trailing(Bits);
}

/* 写 PPS 的一个 NAL 单元。8x8 变换那一小段只在 profile 100 写。 */
static void
put_pps (VENC_BITS *Bits, const VENC_H264_PS *Ps)
{
   int High = (Ps->Profile == VENC_H264_PROFILE_HIGH);

   venc_bits_start_nal(Bits);
   venc_bits_put_bits(Bits, 0u, 1u);                    /* forbidden_zero_bit */
   venc_bits_put_bits(Bits, VENC_H264_NAL_REF_IDC, 2u);
   venc_bits_put_bits(Bits, VENC_H264_NAL_TYPE_PPS, 5u);

   venc_bits_put_ue(Bits, Ps->PpsId);
   venc_bits_put_ue(Bits, VENC_H264_SPS_ID);
   venc_bits_put_bits(Bits, Ps->EntropyMode, 1u);
   venc_bits_put_bits(Bits, 0u, 1u);  /* bottom_field_pic_order_in_frame_present */
   venc_bits_put_ue(Bits, 0u);                        /* num_slice_groups_minus1 */
   venc_bits_put_ue(Bits, Ps->NumRefIdxL0 - 1u);
   venc_bits_put_ue(Bits, Ps->NumRefIdxL1 - 1u);
   venc_bits_put_bits(Bits, Ps->WeightedPred, 1u);
   venc_bits_put_bits(Bits, 0u, 2u);                              /* weighted_bipred_idc */
   venc_bits_put_se(Bits, (int32_t)Ps->PicInitQp -
                          (int32_t)VENC_H264_PIC_INIT_QP);  /* pic_init_qp_minus26 */
   venc_bits_put_se(Bits, 0);                             /* pic_init_qs_minus26 */
   venc_bits_put_se(Bits, (int32_t)Ps->ChromaQpOffset);
   venc_bits_put_bits(Bits, Ps->DeblockPresent, 1u);
   venc_bits_put_bits(Bits, Ps->ConstrainedIntra, 1u);
   venc_bits_put_bits(Bits, 0u, 1u);                    /* redundant_pic_cnt_present_flag */

   if (High) {
      venc_bits_put_bits(Bits, Ps->Transform8x8, 1u);
      venc_bits_put_bits(Bits, 0u, 1u);              /* pic_scaling_matrix_present */
      venc_bits_put_se(Bits, (int32_t)Ps->SecondChromaQpOffset);
   }

   venc_bits_rbsp_trailing(Bits);
}

uint32_t
venc_h264_write_headers (uint32_t Width, uint32_t Height, uint32_t Profile,
                         uint32_t LevelMin, uint8_t *Buf, size_t Cap,
                         VENC_H264_PS *Ps, VENC_H264_PS_ERROR *Err)
{
   VENC_H264_PS Local;
   VENC_BITS Bits;
   size_t SpsLen;
   const char *Field;
   uint32_t Value;
   uint32_t Code;

   if (Ps != NULL)
      memset(Ps, 0, sizeof(*Ps));

   if (Err != NULL) {
      Err->Code = VENC_H264_PS_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }

   /* 与布局共用一份配置检查：尺寸与 profile 先查，避免写出不合规的参数集。 */
   Code = venc_h264_check_config(Width, Height, Profile, &Field, &Value);
   if (Code != VENC_H264_CFG_OK)
      return reject(Err, Code, Field, Value);
   if (LevelMin != VENC_H264_LEVEL_NONE && !venc_h264_level_valid(LevelMin))
      return reject(Err, VENC_H264_PS_REJ_LEVEL, "level", LevelMin);

   ps_from_config(Width, Height, Profile, LevelMin, &Local);

   venc_bits_init(&Bits, Buf, Cap);
   put_sps(&Bits, &Local);
   SpsLen = venc_bits_len(&Bits);
   put_pps(&Bits, &Local);

   if (!venc_bits_ok(&Bits)) {
      /* 容量不足：Value 给出真实需要的字节数，调用方据此放大缓冲。两份参数集
       * 的长度是几十字节，装进 32 位不成问题。 */
      size_t Need = venc_bits_len(&Bits);

      return reject(Err, VENC_H264_PS_REJ_BUFFER, "buffer", (uint32_t)Need);
   }

   Local.SpsLen = (uint32_t)SpsLen;
   Local.PpsLen = (uint32_t)(venc_bits_len(&Bits) - SpsLen);
   if (Ps != NULL)
      *Ps = Local;

   return VENC_H264_PS_OK;
}

void
venc_h264_ps_regs (const VENC_H264_PS *Ps, VENC_H264_PS_REGS *Regs)
{
   uint32_t Sps = 0u;
   uint32_t Pps = 0u;

   Sps = venc_reg_field_set(Sps, VENC_580_SPS_LOG2_MAX_FRAME_NUM_MINUS4_SHIFT,
                            VENC_580_SPS_LOG2_MAX_FRAME_NUM_MINUS4_MASK,
                            Ps->Log2MaxFrameNumMinus4);
   Sps = venc_reg_field_set(Sps, VENC_580_SPS_DIRECT_8X8_SHIFT,
                            VENC_580_SPS_DIRECT_8X8_MASK, Ps->Direct8x8);
   Sps = venc_reg_field_set(Sps, VENC_580_SPS_POC_LSB_MINUS4_SHIFT,
                            VENC_580_SPS_POC_LSB_MINUS4_MASK,
                            Ps->Log2MaxPocLsbMinus4);

   Pps = venc_reg_field_set(Pps, VENC_580_PPS_ENTROPY_MODE_SHIFT,
                            VENC_580_PPS_ENTROPY_MODE_MASK, Ps->EntropyMode);
   Pps = venc_reg_field_set(Pps, VENC_580_PPS_TRANSFORM_8X8_SHIFT,
                            VENC_580_PPS_TRANSFORM_8X8_MASK, Ps->Transform8x8);
   /* 帧内预测是否受限取自 PPS 的同名字段（厂商驱动的 setup_vepu580_codec 按
    * pps->constrained_intra_pred 写这一位）；自写参数集时是 0。 */
   Pps = venc_reg_field_set(Pps, VENC_580_PPS_CONSTRAIN_INTRA_SHIFT,
                            VENC_580_PPS_CONSTRAIN_INTRA_MASK,
                            Ps->ConstrainedIntra);
   Pps = venc_reg_field_set(Pps, VENC_580_PPS_REF0_NUM_M1_SHIFT,
                            VENC_580_PPS_REF0_NUM_M1_MASK,
                            Ps->NumRefIdxL0 - 1u);
   Pps = venc_reg_field_set(Pps, VENC_580_PPS_REF1_NUM_M1_SHIFT,
                            VENC_580_PPS_REF1_NUM_M1_MASK,
                            Ps->NumRefIdxL1 - 1u);
   Pps = venc_reg_field_set(Pps, VENC_580_PPS_INIT_QP_SHIFT,
                            VENC_580_PPS_INIT_QP_MASK, Ps->PicInitQp);
   Pps = venc_reg_field_set(Pps, VENC_580_PPS_CB_OFFSET_SHIFT,
                            VENC_580_PPS_CB_OFFSET_MASK, Ps->ChromaQpOffset);
   Pps = venc_reg_field_set(Pps, VENC_580_PPS_CR_OFFSET_SHIFT,
                            VENC_580_PPS_CR_OFFSET_MASK, Ps->SecondChromaQpOffset);
   Pps = venc_reg_field_set(Pps, VENC_580_PPS_WEIGHTED_PRED_SHIFT,
                            VENC_580_PPS_WEIGHTED_PRED_MASK, Ps->WeightedPred);
   Pps = venc_reg_field_set(Pps, VENC_580_PPS_DEBLOCK_PRESENT_SHIFT,
                            VENC_580_PPS_DEBLOCK_PRESENT_MASK,
                            Ps->DeblockPresent);

   Regs->Sps = Sps;
   Regs->Pps = Pps;
}

/* 外部参数集的短名：8 起按码减 VENC_H264_EXT_REJ_POC_TYPE 取。 */
static const char *const ext_reason[] = {
   "POC_TYPE",
   "LOG2",
   "ENTROPY",
   "TRANSFORM",
   "REF_IDX",
   "QP",
   "WEIGHTED",
   "PPS_ID",
   "FLAG",
};

const char *
venc_h264_ext_reason_name (uint32_t Code)
{
   const char *Name = venc_h264_config_reason_name(Code);

   if (Name != NULL)
      return Name;
   if (Code >= VENC_H264_EXT_REJ_POC_TYPE && Code < VENC_H264_EXT_REJ_TOTAL)
      return ext_reason[Code - VENC_H264_EXT_REJ_POC_TYPE];
   return "?";
}

static uint32_t
reject_ext (VENC_H264_EXT_ERROR *Err, uint32_t Code, const char *Field,
            uint32_t Value)
{
   if (Err != NULL) {
      Err->Code = Code;
      Err->Field = Field;
      Err->Value = Value;
   }
   return Code;
}

uint32_t
venc_h264_ext_ps (const VENC_H264_EXT_PS *Ext, uint32_t Width, uint32_t Height,
                  VENC_H264_PS *Ps, VENC_H264_EXT_ERROR *Err)
{
   uint32_t MbsW;
   uint32_t MbsH;
   const char *Field;
   uint32_t Value;
   uint32_t Code;

   memset(Ps, 0, sizeof(*Ps));

   if (Err != NULL) {
      Err->Code = VENC_H264_EXT_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }

   /* 宽、高、profile 与布局、自写参数集共用一份配置检查（码 1～7）。 */
   Code = venc_h264_check_config(Width, Height, Ext->Profile, &Field, &Value);
   if (Code != VENC_H264_CFG_OK)
      return reject_ext(Err, Code, Field, Value);

   /* D3D12 只收 POC 类型 0 与 2；2 时片头由调用方在作业完成后改写。硬件不认这一项
    *（0x3B4 没有这个字段），只存进参数集。 */
   if (Ext->PocType != 0u && Ext->PocType != 2u)
      return reject_ext(Err, VENC_H264_EXT_REJ_POC_TYPE, "poc_type",
                        Ext->PocType);

   /* 两个长度位：规范允许 0 至 12。 */
   if (Ext->Log2MaxFrameNumMinus4 > 12u)
      return reject_ext(Err, VENC_H264_EXT_REJ_LOG2,
                        "log2_max_frame_num_minus4",
                        Ext->Log2MaxFrameNumMinus4);
   if (Ext->Log2MaxPocLsbMinus4 > 12u)
      return reject_ext(Err, VENC_H264_EXT_REJ_LOG2, "log2_max_poc_lsb_minus4",
                        Ext->Log2MaxPocLsbMinus4);

   /* A.2.1：Baseline 的 entropy_coding_mode_flag 只能是 0（CAVLC）。 */
   if (Ext->Profile == VENC_H264_PROFILE_BASELINE && Ext->EntropyCabac == 1u)
      return reject_ext(Err, VENC_H264_EXT_REJ_ENTROPY,
                        "entropy_coding_mode_flag", Ext->EntropyCabac);

   /* transform_8x8_mode_flag 只跟在 High 的 PPS 里，66 与 77 不收。 */
   if (Ext->Transform8x8 == 1u && Ext->Profile != VENC_H264_PROFILE_HIGH)
      return reject_ext(Err, VENC_H264_EXT_REJ_TRANSFORM,
                        "transform_8x8_mode_flag", Ext->Transform8x8);

   /* 序列只有一个参考帧：两个列表的缺省数量都是 1。 */
   if (Ext->NumRefIdxL0 != VENC_H264_REF_IDX_DEFAULT)
      return reject_ext(Err, VENC_H264_EXT_REJ_REF_IDX, "num_ref_idx_l0",
                        Ext->NumRefIdxL0);
   if (Ext->NumRefIdxL1 != VENC_H264_REF_IDX_DEFAULT)
      return reject_ext(Err, VENC_H264_EXT_REJ_REF_IDX, "num_ref_idx_l1",
                        Ext->NumRefIdxL1);

   /* 起始 QP 与两个色度偏移：前者是 pic_init_qp_minus26 加 26 的最终 QP（0～51），
    * 直接写进 0x3B8 的 6 位字段，码流侧再减 26 写 pic_init_qp_minus26；后者是 5 位
    * 补码，规范的范围是 -12～12。 */
   if (Ext->PicInitQp > 51u)
      return reject_ext(Err, VENC_H264_EXT_REJ_QP, "pic_init_qp",
                        Ext->PicInitQp);
   if (Ext->ChromaQpOffset < -12 || Ext->ChromaQpOffset > 12)
      return reject_ext(Err, VENC_H264_EXT_REJ_QP, "chroma_qp_index_offset",
                        (uint32_t)Ext->ChromaQpOffset);
   if (Ext->SecondChromaQpOffset < -12 || Ext->SecondChromaQpOffset > 12)
      return reject_ext(Err, VENC_H264_EXT_REJ_QP,
                        "second_chroma_qp_index_offset",
                        (uint32_t)Ext->SecondChromaQpOffset);

   /* 本库只编 I 片与 P 片，不用加权预测。 */
   if (Ext->WeightedPred != 0u)
      return reject_ext(Err, VENC_H264_EXT_REJ_WEIGHTED, "weighted_pred_flag",
                        Ext->WeightedPred);

   /* pic_parameter_set_id 是 0～255；0x3BC 的 PPS 号是 8 位。 */
   if (Ext->PpsId > 255u)
      return reject_ext(Err, VENC_H264_EXT_REJ_PPS_ID, "pic_parameter_set_id",
                        Ext->PpsId);

   /* 四个 0/1 字段：各自的语法元素只有一位。 */
   if (Ext->EntropyCabac > 1u)
      return reject_ext(Err, VENC_H264_EXT_REJ_FLAG, "entropy_coding_mode_flag",
                        Ext->EntropyCabac);
   if (Ext->ConstrainedIntra > 1u)
      return reject_ext(Err, VENC_H264_EXT_REJ_FLAG,
                        "constrained_intra_pred_flag", Ext->ConstrainedIntra);
   if (Ext->Direct8x8 > 1u)
      return reject_ext(Err, VENC_H264_EXT_REJ_FLAG, "direct_8x8_inference_flag",
                        Ext->Direct8x8);
   if (Ext->DeblockPresent > 1u)
      return reject_ext(Err, VENC_H264_EXT_REJ_FLAG,
                        "deblocking_filter_control_present_flag",
                        Ext->DeblockPresent);

   /* 填字段：宽高、宏块数与裁剪四项照自写参数集的算法；LevelIdc 只供打印与运动搜索
    * 的矢量上限用，不写进寄存器。SpsLen、PpsLen 留 0。 */
   MbsW = (Width + VENC_H264_DIM_ALIGN - 1u) / VENC_H264_DIM_ALIGN;
   MbsH = (Height + VENC_H264_DIM_ALIGN - 1u) / VENC_H264_DIM_ALIGN;

   Ps->Width = Width;
   Ps->Height = Height;
   Ps->Profile = Ext->Profile;
   Ps->LevelIdc = venc_h264_level_for_mbs(MbsW, MbsH);
   Ps->PicWidthInMbs = MbsW;
   Ps->PicHeightInMbs = MbsH;
   Ps->CropLeft = 0u;
   Ps->CropRight = (MbsW * VENC_H264_DIM_ALIGN - Width) / VENC_H264_SUB_WIDTH_C;
   Ps->CropTop = 0u;
   Ps->CropBottom = (MbsH * VENC_H264_DIM_ALIGN - Height) /
                    VENC_H264_SUB_HEIGHT_C;
   Ps->ChromaFormatIdc = VENC_H264_CHROMA_FORMAT_IDC;
   Ps->Log2MaxFrameNumMinus4 = Ext->Log2MaxFrameNumMinus4;
   Ps->Log2MaxPocLsbMinus4 = Ext->Log2MaxPocLsbMinus4;
   Ps->MaxNumRefFrames = VENC_H264_MAX_NUM_REF_FRAMES;
   Ps->NumRefIdxL0 = Ext->NumRefIdxL0;
   Ps->NumRefIdxL1 = Ext->NumRefIdxL1;
   Ps->Direct8x8 = Ext->Direct8x8;
   Ps->EntropyMode = Ext->EntropyCabac;
   Ps->Transform8x8 = Ext->Transform8x8;
   Ps->PicInitQp = Ext->PicInitQp;
   Ps->ChromaQpOffset = (uint32_t)Ext->ChromaQpOffset;
   Ps->SecondChromaQpOffset = (uint32_t)Ext->SecondChromaQpOffset;
   Ps->WeightedPred = Ext->WeightedPred;
   Ps->DeblockPresent = Ext->DeblockPresent;
   Ps->PpsId = Ext->PpsId;
   Ps->PocType = Ext->PocType;
   Ps->ConstrainedIntra = Ext->ConstrainedIntra;

   return VENC_H264_EXT_OK;
}
