/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-HEVC

/*
 * HEVC 编码的参数集。
 *
 * 取值的来由：
 * - level 的档位取 Table A.8（MaxLumaPs）与 Table A.9 的 Main tier（MaxLumaSr），
 *   只用到 6.2 级为止的十三档。尺寸要求的一档按编码的宽高选出：同时满足 A.4.1 的
 *   a）至 c）（宽乘高不超过 MaxLumaPs，宽、高都不超过 Sqrt(MaxLumaPs × 8)）与
 *   A.4.2 按 30 帧/秒的取样率（宽乘高乘 30 不超过 MaxLumaSr）。
 * - 调用方给 level 下限，库只按尺寸上调，照 MPP（h265e_ps.c 的 h265e_set_vps）；
 *   码率相关的上限在固定 QP 时由调用方给的下限约束。
 * - 参数集的固定取值照 MPP 的缺省配置：h265e_api.c 的初始化与 h265e_ps.c 的
 *   h265e_set_vps、h265e_set_sps、h265e_set_pps。
 * - 编码的宽高按最小 CU 8 向上对齐；补的像素都在右边与下边，裁剪窗只有右与下两项，
 *   以 2 像素（SubWidthC、SubHeightC）为单位。
 * - POC 的低位取 16 位（log2_max_pic_order_cnt_lsb_minus4 = 12）。
 * - DPB 照 MPP 取 3 份：本库实际只用本帧与参考帧两份，多留的一份不超过 A.4.2 的
 *   MaxDpbSize。
 * - SPS 不带短期参考集（num_short_term_ref_pic_sets = 0），P 帧的参考集由硬件写在
 *   片头，照 MPP。改为在 SPS 里放集合要让硬件改写 short_term_ref_pic_set_sps_flag，
 *   这一组合没有厂商实测。
 * - 不写 VUI，与 MPP 不同：VUI 是 Annex E 的信息，不参与解码；MPP 写的时间信息要
 *   帧率，本库的配置里没有帧率；H.264 一侧同样不写。
 * - lists_modification_present_flag 照 MPP 取 1：只有一个参考帧时 NumPicTotalCurr
 *   是 1，片头里不出现 ref_pic_lists_modification()，取 1 与取 0 写出的片头相同。
 *
 * 字节流：VPS、SPS、PPS 三个 NAL 按 7.3.2.1、7.3.2.2.1、7.3.2.3.1 的语法次序与
 * 7.4 的语义写成 Annex B 的字节流，每个 NAL 依次是四字节起始码、两字节 NAL 头、
 * RBSP 与 rbsp_trailing_bits；防竞争字节由位写入器（venc_bits.h）插。
 * profile_tier_level 的兼容位第 2 位为 1，保留位按规范里这一支的分支写（与 MPP
 * 一次写 44 个零位得到的位相同）。本库不写 VUI，也不写任何扩展。
 *
 * 基础段的两个语法寄存器 0x3B4、0x3B8 由写参数集用的同一份字段算出，硬件写片头时
 * 用的取值与写出的参数集不会写岔。
 *
 * 外部参数集入口（venc_h265_ext_ps）的字段由调用方给：本层先取 venc_h265_ps_init 的
 * 缺省字段，再按次序核对范围、换成调用方的值，三个长度写 0——参数集字节由宿主写在
 * 码流开头，本层不写。
 *
 * 本层不分配内存、不写日志、没有全局可写状态，结果只取决于入参。
 */

#include <string.h>

#include "venc_bits.h"
#include "venc_h265.h"
#include "vepu580_regs.h"

/*
 * Table A.8 与 Table A.9 的 Main tier。这一版规范另有 6.3 至 7.2 四档，较早的
 * 解码器不一定认，本库的最大尺寸也在 6 级之内，所以不列。
 */
typedef struct VENC_H265_LEVEL {
   uint32_t     Idc;          /* general_level_idc */
   uint32_t     MaxLumaPs;    /* Table A.8（亮度取样数） */
   uint32_t     MaxLumaSr;    /* Table A.9 的 Main tier（亮度取样数/秒） */
} VENC_H265_LEVEL;

static const VENC_H265_LEVEL ps_levels[] = {
   {  30u,    36864u,     552960u },
   {  60u,   122880u,    3686400u },
   {  63u,   245760u,    7372800u },
   {  90u,   552960u,   16588800u },
   {  93u,   983040u,   33177600u },
   { 120u,  2228224u,   66846720u },
   { 123u,  2228224u,  133693440u },
   { 150u,  8912896u,  267386880u },
   { 153u,  8912896u,  534773760u },
   { 156u,  8912896u, 1069547520u },
   { 180u, 35651584u, 1069547520u },
   { 183u, 35651584u, 2139095040u },
   { 186u, 35651584u, 4278190080u },
};

#define PS_LEVEL_COUNT (sizeof(ps_levels) / sizeof(ps_levels[0]))

static uint32_t
reject (VENC_H265_PS_ERROR *Err, uint32_t Code, const char *Field,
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
venc_h265_ps_reason_name (uint32_t Code)
{
   const char *Name = venc_h265_config_reason_name(Code);

   if (Name != NULL)
      return Name;
   if (Code == VENC_H265_PS_REJ_BUFFER)
      return "BUFFER";
   if (Code == VENC_H265_PS_REJ_LEVEL)
      return "LEVEL";
   return "?";
}

static const char *const ext_reason[] = {
   "CODED_SIZE",
   "LOG2",
   "FIXED",
   "PPS_ID",
   "FLAG",
};

const char *
venc_h265_ext_reason_name (uint32_t Code)
{
   const char *Name = venc_h265_config_reason_name(Code);

   if (Name != NULL)
      return Name;
   if (Code >= VENC_H265_EXT_REJ_CODED_SIZE && Code < VENC_H265_EXT_REJ_TOTAL)
      return ext_reason[Code - VENC_H265_EXT_REJ_CODED_SIZE];
   return "?";
}

/*
 * 四条判据按次序用 && 连接，"宽乘高不超过 MaxLumaPs"必须排在最前：到算取样率时
 * 宽乘高已不超过 35651584，乘 30 不会溢出 64 位；两个 32 位数之积先乘 30 则可能
 * 超过 2^64。
 */
uint32_t
venc_h265_level_for_size (uint32_t CodedW, uint32_t CodedH)
{
   uint64_t Size = (uint64_t)CodedW * (uint64_t)CodedH;
   uint64_t W2 = (uint64_t)CodedW * (uint64_t)CodedW;
   uint64_t H2 = (uint64_t)CodedH * (uint64_t)CodedH;
   size_t I;

   /* b）与 c）的 Sqrt(MaxLumaPs × 8) 用平方比较，不引入浮点。 */
   for (I = 0; I < PS_LEVEL_COUNT; I++) {
      uint64_t MaxPs8 = (uint64_t)ps_levels[I].MaxLumaPs * 8u;

      if (Size <= ps_levels[I].MaxLumaPs &&
          W2 <= MaxPs8 &&
          H2 <= MaxPs8 &&
          Size * VENC_H265_LEVEL_FPS <= ps_levels[I].MaxLumaSr)
         return ps_levels[I].Idc;
   }

   /* 超出十三档的上限：给最高档，取值的合法性由宽高的检查保证。 */
   return ps_levels[PS_LEVEL_COUNT - 1u].Idc;
}

int
venc_h265_level_valid (uint32_t LevelIdc)
{
   size_t I;

   for (I = 0; I < PS_LEVEL_COUNT; I++) {
      if (ps_levels[I].Idc == LevelIdc)
         return 1;
   }
   return 0;
}

uint32_t
venc_h265_level_select (uint32_t LevelMin, uint32_t CodedW, uint32_t CodedH)
{
   uint32_t BySize = venc_h265_level_for_size(CodedW, CodedH);

   return (LevelMin > BySize) ? LevelMin : BySize;
}

uint32_t
venc_h265_ps_init (uint32_t Width, uint32_t Height, uint32_t Profile,
                   uint32_t LevelMin, VENC_H265_PS *Ps,
                   VENC_H265_PS_ERROR *Err)
{
   const char *Field;
   uint32_t Value;
   uint32_t Code;
   uint32_t CodedW, CodedH;

   memset(Ps, 0, sizeof(*Ps));
   if (Err != NULL) {
      Err->Code = VENC_H265_PS_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }

   /* 与布局共用一份配置检查：尺寸与 profile 先查，避免算出不合规的参数集。 */
   Code = venc_h265_check_config(Width, Height, Profile, &Field, &Value);
   if (Code != VENC_H265_CFG_OK)
      return reject(Err, Code, Field, Value);
   if (LevelMin != VENC_H265_LEVEL_NONE && !venc_h265_level_valid(LevelMin))
      return reject(Err, VENC_H265_PS_REJ_LEVEL, "level", LevelMin);

   /* 宽高已查过不超过 4096，加 7 不会溢出。 */
   CodedW = (Width + VENC_H265_MIN_CB_SIZE - 1u) / VENC_H265_MIN_CB_SIZE *
            VENC_H265_MIN_CB_SIZE;
   CodedH = (Height + VENC_H265_MIN_CB_SIZE - 1u) / VENC_H265_MIN_CB_SIZE *
            VENC_H265_MIN_CB_SIZE;

   Ps->Width = Width;
   Ps->Height = Height;
   Ps->Profile = VENC_H265_PROFILE_MAIN;
   Ps->TierFlag = 0u;                     /* Main tier */
   Ps->LevelIdc = venc_h265_level_select(LevelMin, CodedW, CodedH);
   Ps->MaxDecPicBufferingMinus1 = VENC_H265_MAX_DEC_PIC_BUFFERING_MINUS1;
   Ps->MaxNumReorderPics = 0u;            /* 不用 B 帧，不重排 */
   Ps->MaxLatencyIncreasePlus1 = 0u;      /* 不限延迟 */
   Ps->ChromaFormatIdc = VENC_H265_CHROMA_FORMAT_IDC;
   Ps->PicWidthInLumaSamples = CodedW;
   Ps->PicHeightInLumaSamples = CodedH;
   Ps->ConfWinLeft = 0u;                  /* 不在左边补像素 */
   Ps->ConfWinRight = (CodedW - Width) / VENC_H265_SUB_WIDTH_C;
   Ps->ConfWinTop = 0u;                   /* 不在上边补像素 */
   Ps->ConfWinBottom = (CodedH - Height) / VENC_H265_SUB_HEIGHT_C;
   Ps->Log2MaxPocLsbMinus4 = VENC_H265_LOG2_MAX_POC_LSB_MINUS4;
   Ps->Log2MinCbMinus3 = 0u;              /* 最小 CU 8×8 */
   Ps->Log2DiffMaxMinCb = 3u;             /* CTU 64×64 */
   Ps->Log2MinTbMinus2 = 0u;              /* 最小 TU 4×4 */
   Ps->Log2DiffMaxMinTb = 3u;             /* 最大 TU 32×32 */
   Ps->MaxTrDepthInter = VENC_H265_MAX_TR_DEPTH; /* 不分层变换 */
   Ps->MaxTrDepthIntra = VENC_H265_MAX_TR_DEPTH; /* 同上 */
   Ps->ScalingListEnabled = 0u;           /* 不用缩放表 */
   Ps->AmpEnabled = 0u;                   /* 不用 AMP */
   Ps->SaoEnabled = 1u;
   Ps->PcmEnabled = 0u;                   /* 不用 PCM */
   Ps->NumShortTermRefPicSets = 0u;       /* 不在 SPS 里放短期参考集 */
   Ps->LongTermRefsPresent = 0u;          /* 不用长期参考 */
   Ps->TemporalMvpEnabled = 0u;           /* 不用时域运动矢量预测 */
   Ps->StrongIntraSmoothing = 1u;
   Ps->DependentSliceSegments = 0u;       /* 不用非独立片段，一帧一片 */
   Ps->OutputFlagPresent = 0u;            /* 不用 pic_output_flag */
   Ps->NumExtraSliceHeaderBits = 0u;      /* 不用片头的额外位 */
   Ps->SignDataHiding = 0u;               /* 不用符号位隐藏 */
   Ps->CabacInitPresent = 1u;
   Ps->NumRefIdxL0 = 1u;
   Ps->NumRefIdxL1 = 1u;
   Ps->PicInitQp = VENC_H265_PIC_INIT_QP;
   Ps->ConstrainedIntraPred = 0u;         /* 不用受限帧内预测 */
   Ps->TransformSkip = 0u;                /* 不用变换跳过 */
   Ps->CuQpDeltaEnabled = 1u;
   Ps->DiffCuQpDeltaDepth = 0u;           /* QP 的调整以 64×64 为单位 */
   Ps->CbQpOffset = 0;                    /* 不用色度 QP 偏移 */
   Ps->CrQpOffset = 0;                    /* 不用色度 QP 偏移 */
   Ps->SliceChromaQpOffsetsPresent = 0u;  /* 不用片级色度 QP 偏移 */
   Ps->WeightedPred = 0u;                 /* 不用加权预测 */
   Ps->WeightedBipred = 0u;               /* 不用双向加权预测 */
   Ps->TransquantBypass = 0u;             /* 不用变换量化旁路 */
   Ps->TilesEnabled = 0u;                 /* 不用 tile */
   Ps->EntropyCodingSync = 0u;            /* 不用 WPP */
   Ps->LoopFilterAcrossTiles = 1u;        /* tiles_enabled_flag 为 0 时的推断值 */
   Ps->LoopFilterAcrossSlices = 0u;       /* 不跨片滤波，一帧一片时不起作用 */
   Ps->DeblockingControlPresent = 1u;
   Ps->DeblockingOverrideEnabled = 0u;    /* 不用片头覆盖去块参数 */
   Ps->PpsDeblockingDisabled = 0u;        /* 不关去块 */
   Ps->BetaOffsetDiv2 = 0;                /* 不用去块的 beta 偏移 */
   Ps->TcOffsetDiv2 = 0;                  /* 不用去块的 tc 偏移 */
   Ps->ListsModificationPresent = 1u;
   Ps->Log2ParallelMergeLevelMinus2 = 0u; /* 不用并行合并 */
   Ps->SliceHeaderExtensionPresent = 0u;  /* 不用片头扩展 */
   Ps->VpsLen = 0u;                       /* 由 venc_h265_write_headers 写 */
   Ps->SpsLen = 0u;
   Ps->PpsLen = 0u;
   Ps->PpsId = VENC_H265_PPS_ID;          /* 自写的 PPS 编号 0 */

   return VENC_H265_PS_OK;
}

/* 起始码与 7.3.1.2 的两字节 NAL 头：只有基础层（nuh_layer_id 0）与一个时域子层。 */
static void
put_nal_header (VENC_BITS *Bits, uint32_t Type)
{
   venc_bits_start_nal(Bits);
   venc_bits_put_bits(Bits, 0u, 1u);                 /* forbidden_zero_bit */
   venc_bits_put_bits(Bits, Type, 6u);               /* nal_unit_type */
   venc_bits_put_bits(Bits, 0u, 6u);                 /* nuh_layer_id */
   venc_bits_put_bits(Bits, 1u, 3u);                 /* nuh_temporal_id_plus1 */
}

/*
 * 7.3.3 的 profile_tier_level( 1, 0 )：只有一个子层，子层的部分都不写。兼容位
 * 第 2 位为 1，保留位走 general_profile_compatibility_flag[ 2 ] 为真的一支。
 */
static void
put_ptl (VENC_BITS *Bits, const VENC_H265_PS *Ps)
{
   venc_bits_put_bits(Bits, 0u, 2u);                 /* general_profile_space */
   venc_bits_put_bits(Bits, Ps->TierFlag, 1u);       /* general_tier_flag */
   venc_bits_put_bits(Bits, Ps->Profile, 5u);        /* general_profile_idc */
   /* general_profile_compatibility_flag[ 0..31 ]：兼容位第 1、2 位为 1（Main 与
    * Main 10），依据 A.3.2 的 NOTE。 */
   venc_bits_put_bits(Bits, 0x60000000u, 32u);
   venc_bits_put_bits(Bits, 1u, 1u);                 /* general_progressive_source_flag */
   venc_bits_put_bits(Bits, 0u, 1u);                 /* general_interlaced_source_flag */
   venc_bits_put_bits(Bits, 0u, 1u);                 /* general_non_packed_constraint_flag */
   venc_bits_put_bits(Bits, 0u, 1u);                 /* general_frame_only_constraint_flag */
   venc_bits_put_bits(Bits, 0u, 7u);                 /* general_reserved_zero_7bits */
   venc_bits_put_bits(Bits, 0u, 1u);                 /* general_one_picture_only_constraint_flag */
   venc_bits_put_bits(Bits, 0u, 32u);                /* general_reserved_zero_35bits 的前 32 位 */
   venc_bits_put_bits(Bits, 0u, 3u);                 /* general_reserved_zero_35bits 的后 3 位 */
   venc_bits_put_bits(Bits, 0u, 1u);                 /* general_inbld_flag */
   venc_bits_put_bits(Bits, Ps->LevelIdc, 8u);       /* general_level_idc */
}

/* 7.3.2.1 的 video_parameter_set_rbsp()：一层、一个子层，不带时间信息与 HRD。 */
static void
put_vps (VENC_BITS *Bits, const VENC_H265_PS *Ps)
{
   put_nal_header(Bits, VENC_H265_NAL_VPS);

   venc_bits_put_bits(Bits, VENC_H265_VPS_ID, 4u);   /* vps_video_parameter_set_id */
   venc_bits_put_bits(Bits, 1u, 1u);                 /* vps_base_layer_internal_flag */
   venc_bits_put_bits(Bits, 1u, 1u);                 /* vps_base_layer_available_flag */
   venc_bits_put_bits(Bits, 0u, 6u);                 /* vps_max_layers_minus1 */
   venc_bits_put_bits(Bits, 0u, 3u);                 /* vps_max_sub_layers_minus1 */
   venc_bits_put_bits(Bits, 1u, 1u);                 /* vps_temporal_id_nesting_flag */
   venc_bits_put_bits(Bits, 0xFFFFu, 16u);           /* vps_reserved_0xffff_16bits */
   put_ptl(Bits, Ps);
   venc_bits_put_bits(Bits, 1u, 1u);                 /* vps_sub_layer_ordering_info_present_flag */
   venc_bits_put_ue(Bits, Ps->MaxDecPicBufferingMinus1); /* vps_max_dec_pic_buffering_minus1[ 0 ] */
   venc_bits_put_ue(Bits, Ps->MaxNumReorderPics);    /* vps_max_num_reorder_pics[ 0 ] */
   venc_bits_put_ue(Bits, Ps->MaxLatencyIncreasePlus1); /* vps_max_latency_increase_plus1[ 0 ] */
   venc_bits_put_bits(Bits, 0u, 6u);                 /* vps_max_layer_id */
   venc_bits_put_ue(Bits, 0u);                       /* vps_num_layer_sets_minus1 */
   venc_bits_put_bits(Bits, 0u, 1u);                 /* vps_timing_info_present_flag */
   venc_bits_put_bits(Bits, 0u, 1u);                 /* vps_extension_flag */
   venc_bits_rbsp_trailing(Bits);
}

/* 7.3.2.2.1 的 seq_parameter_set_rbsp()：不带短期参考集、VUI 与扩展。 */
static void
put_sps (VENC_BITS *Bits, const VENC_H265_PS *Ps)
{
   put_nal_header(Bits, VENC_H265_NAL_SPS);

   venc_bits_put_bits(Bits, VENC_H265_VPS_ID, 4u);   /* sps_video_parameter_set_id */
   venc_bits_put_bits(Bits, 0u, 3u);                 /* sps_max_sub_layers_minus1 */
   venc_bits_put_bits(Bits, 1u, 1u);                 /* sps_temporal_id_nesting_flag */
   put_ptl(Bits, Ps);
   venc_bits_put_ue(Bits, VENC_H265_SPS_ID);         /* sps_seq_parameter_set_id */
   venc_bits_put_ue(Bits, Ps->ChromaFormatIdc);      /* chroma_format_idc，不是 3，不写 separate_colour_plane_flag */
   venc_bits_put_ue(Bits, Ps->PicWidthInLumaSamples);  /* pic_width_in_luma_samples */
   venc_bits_put_ue(Bits, Ps->PicHeightInLumaSamples); /* pic_height_in_luma_samples */
   if ((Ps->ConfWinLeft | Ps->ConfWinRight | Ps->ConfWinTop | Ps->ConfWinBottom) != 0u) {
      venc_bits_put_bits(Bits, 1u, 1u);              /* conformance_window_flag */
      venc_bits_put_ue(Bits, Ps->ConfWinLeft);
      venc_bits_put_ue(Bits, Ps->ConfWinRight);
      venc_bits_put_ue(Bits, Ps->ConfWinTop);
      venc_bits_put_ue(Bits, Ps->ConfWinBottom);
   } else {
      venc_bits_put_bits(Bits, 0u, 1u);
   }
   venc_bits_put_ue(Bits, 0u);                       /* bit_depth_luma_minus8 */
   venc_bits_put_ue(Bits, 0u);                       /* bit_depth_chroma_minus8 */
   venc_bits_put_ue(Bits, Ps->Log2MaxPocLsbMinus4);  /* log2_max_pic_order_cnt_lsb_minus4 */
   venc_bits_put_bits(Bits, 1u, 1u);                 /* sps_sub_layer_ordering_info_present_flag */
   venc_bits_put_ue(Bits, Ps->MaxDecPicBufferingMinus1); /* sps_max_dec_pic_buffering_minus1[ 0 ] */
   venc_bits_put_ue(Bits, Ps->MaxNumReorderPics);    /* sps_max_num_reorder_pics[ 0 ] */
   venc_bits_put_ue(Bits, Ps->MaxLatencyIncreasePlus1); /* sps_max_latency_increase_plus1[ 0 ] */
   venc_bits_put_ue(Bits, Ps->Log2MinCbMinus3);      /* log2_min_luma_coding_block_size_minus3 */
   venc_bits_put_ue(Bits, Ps->Log2DiffMaxMinCb);     /* log2_diff_max_min_luma_coding_block_size */
   venc_bits_put_ue(Bits, Ps->Log2MinTbMinus2);      /* log2_min_luma_transform_block_size_minus2 */
   venc_bits_put_ue(Bits, Ps->Log2DiffMaxMinTb);     /* log2_diff_max_min_luma_transform_block_size */
   venc_bits_put_ue(Bits, Ps->MaxTrDepthInter);      /* max_transform_hierarchy_depth_inter */
   venc_bits_put_ue(Bits, Ps->MaxTrDepthIntra);      /* max_transform_hierarchy_depth_intra */
   venc_bits_put_bits(Bits, Ps->ScalingListEnabled, 1u); /* scaling_list_enabled_flag，为 0，不写缩放表 */
   venc_bits_put_bits(Bits, Ps->AmpEnabled, 1u);     /* amp_enabled_flag */
   venc_bits_put_bits(Bits, Ps->SaoEnabled, 1u);     /* sample_adaptive_offset_enabled_flag */
   venc_bits_put_bits(Bits, Ps->PcmEnabled, 1u);     /* pcm_enabled_flag，为 0，不写 PCM 的五项 */
   venc_bits_put_ue(Bits, Ps->NumShortTermRefPicSets); /* num_short_term_ref_pic_sets，为 0，不写 st_ref_pic_set */
   venc_bits_put_bits(Bits, Ps->LongTermRefsPresent, 1u); /* long_term_ref_pics_present_flag，为 0 */
   venc_bits_put_bits(Bits, Ps->TemporalMvpEnabled, 1u); /* sps_temporal_mvp_enabled_flag */
   venc_bits_put_bits(Bits, Ps->StrongIntraSmoothing, 1u); /* strong_intra_smoothing_enabled_flag */
   venc_bits_put_bits(Bits, 0u, 1u);                 /* vui_parameters_present_flag：不写 VUI */
   venc_bits_put_bits(Bits, 0u, 1u);                 /* sps_extension_present_flag */
   venc_bits_rbsp_trailing(Bits);
}

/* 7.3.2.3.1 的 pic_parameter_set_rbsp()：不带 tile、缩放表与扩展。 */
static void
put_pps (VENC_BITS *Bits, const VENC_H265_PS *Ps)
{
   put_nal_header(Bits, VENC_H265_NAL_PPS);

   venc_bits_put_ue(Bits, Ps->PpsId);                /* pps_pic_parameter_set_id，自写参数集时是 VENC_H265_PPS_ID */
   venc_bits_put_ue(Bits, VENC_H265_SPS_ID);         /* pps_seq_parameter_set_id */
   venc_bits_put_bits(Bits, Ps->DependentSliceSegments, 1u); /* dependent_slice_segments_enabled_flag */
   venc_bits_put_bits(Bits, Ps->OutputFlagPresent, 1u); /* output_flag_present_flag */
   venc_bits_put_bits(Bits, Ps->NumExtraSliceHeaderBits, 3u); /* num_extra_slice_header_bits */
   venc_bits_put_bits(Bits, Ps->SignDataHiding, 1u); /* sign_data_hiding_enabled_flag */
   venc_bits_put_bits(Bits, Ps->CabacInitPresent, 1u); /* cabac_init_present_flag */
   venc_bits_put_ue(Bits, Ps->NumRefIdxL0 - 1u);     /* num_ref_idx_l0_default_active_minus1 */
   venc_bits_put_ue(Bits, Ps->NumRefIdxL1 - 1u);     /* num_ref_idx_l1_default_active_minus1 */
   venc_bits_put_se(Bits, (int32_t)Ps->PicInitQp - (int32_t)VENC_H265_PIC_INIT_QP); /* init_qp_minus26 */
   venc_bits_put_bits(Bits, Ps->ConstrainedIntraPred, 1u); /* constrained_intra_pred_flag */
   venc_bits_put_bits(Bits, Ps->TransformSkip, 1u);  /* transform_skip_enabled_flag */
   venc_bits_put_bits(Bits, Ps->CuQpDeltaEnabled, 1u); /* cu_qp_delta_enabled_flag */
   if (Ps->CuQpDeltaEnabled)
      venc_bits_put_ue(Bits, Ps->DiffCuQpDeltaDepth); /* diff_cu_qp_delta_depth */
   venc_bits_put_se(Bits, Ps->CbQpOffset);           /* pps_cb_qp_offset */
   venc_bits_put_se(Bits, Ps->CrQpOffset);           /* pps_cr_qp_offset */
   venc_bits_put_bits(Bits, Ps->SliceChromaQpOffsetsPresent, 1u); /* pps_slice_chroma_qp_offsets_present_flag */
   venc_bits_put_bits(Bits, Ps->WeightedPred, 1u);   /* weighted_pred_flag */
   venc_bits_put_bits(Bits, Ps->WeightedBipred, 1u); /* weighted_bipred_flag */
   venc_bits_put_bits(Bits, Ps->TransquantBypass, 1u); /* transquant_bypass_enabled_flag */
   /* tiles_enabled_flag 为 0：不写 tile 一段，loop_filter_across_tiles_enabled_flag
    * 取推断值，只存在 Ps 里。 */
   venc_bits_put_bits(Bits, Ps->TilesEnabled, 1u);   /* tiles_enabled_flag */
   venc_bits_put_bits(Bits, Ps->EntropyCodingSync, 1u); /* entropy_coding_sync_enabled_flag */
   venc_bits_put_bits(Bits, Ps->LoopFilterAcrossSlices, 1u); /* pps_loop_filter_across_slices_enabled_flag */
   venc_bits_put_bits(Bits, Ps->DeblockingControlPresent, 1u); /* deblocking_filter_control_present_flag */
   if (Ps->DeblockingControlPresent) {
      venc_bits_put_bits(Bits, Ps->DeblockingOverrideEnabled, 1u); /* deblocking_filter_override_enabled_flag */
      venc_bits_put_bits(Bits, Ps->PpsDeblockingDisabled, 1u); /* pps_deblocking_filter_disabled_flag */
      if (!Ps->PpsDeblockingDisabled) {
         venc_bits_put_se(Bits, Ps->BetaOffsetDiv2);  /* pps_beta_offset_div2 */
         venc_bits_put_se(Bits, Ps->TcOffsetDiv2);    /* pps_tc_offset_div2 */
      }
   }
   /* scaling_list_enabled_flag 为 0 时 7.4.3.3.1 要求这一位为 0。 */
   venc_bits_put_bits(Bits, 0u, 1u);                 /* pps_scaling_list_data_present_flag */
   venc_bits_put_bits(Bits, Ps->ListsModificationPresent, 1u); /* lists_modification_present_flag */
   venc_bits_put_ue(Bits, Ps->Log2ParallelMergeLevelMinus2); /* log2_parallel_merge_level_minus2 */
   venc_bits_put_bits(Bits, Ps->SliceHeaderExtensionPresent, 1u); /* slice_segment_header_extension_present_flag */
   venc_bits_put_bits(Bits, 0u, 1u);                 /* pps_extension_present_flag */
   venc_bits_rbsp_trailing(Bits);
}

uint32_t
venc_h265_write_headers (uint32_t Width, uint32_t Height, uint32_t Profile,
                         uint32_t LevelMin, uint8_t *Buf, size_t Cap,
                         VENC_H265_PS *Ps, VENC_H265_PS_ERROR *Err)
{
   VENC_H265_PS Local;
   VENC_BITS Bits;
   size_t VpsLen, SpsLen;
   uint32_t Code;

   if (Ps != NULL)
      memset(Ps, 0, sizeof(*Ps));

   /* venc_h265_ps_init 已按拒绝填好 Err（Err 为 NULL 时不写）。 */
   Code = venc_h265_ps_init(Width, Height, Profile, LevelMin, &Local, Err);
   if (Code != VENC_H265_PS_OK)
      return Code;

   /* 自写参数集时 PPS 编号是库的常量：写出的 PPS、字段与片头的 0x3BC 同源，
    * 调用方改了这个字段也不会让参数集的字节与片头写岔。 */
   Local.PpsId = VENC_H265_PPS_ID;

   venc_bits_init(&Bits, Buf, Cap);
   put_vps(&Bits, &Local);
   VpsLen = venc_bits_len(&Bits);
   put_sps(&Bits, &Local);
   SpsLen = venc_bits_len(&Bits) - VpsLen;
   put_pps(&Bits, &Local);

   if (!venc_bits_ok(&Bits)) {
      /* 容量不足：Value 给出真实需要的字节数，调用方据此放大缓冲。三份参数集
       * 的长度是几十字节，装进 32 位不成问题。 */
      return reject(Err, VENC_H265_PS_REJ_BUFFER, "buffer",
                    (uint32_t)venc_bits_len(&Bits));
   }

   Local.VpsLen = (uint32_t)VpsLen;
   Local.SpsLen = (uint32_t)SpsLen;
   Local.PpsLen = (uint32_t)(venc_bits_len(&Bits) - VpsLen - SpsLen);
   if (Ps != NULL)
      *Ps = Local;

   return VENC_H265_PS_OK;
}

void
venc_h265_ps_regs (const VENC_H265_PS *Ps, VENC_H265_PS_REGS *Regs)
{
   uint32_t Sps = 0u;
   uint32_t Pps = 0u;

   Sps = venc_reg_field_set(Sps, VENC_580_H265_SPS_SAO_EN_SHIFT,
                            VENC_580_H265_SPS_SAO_EN_MASK, Ps->SaoEnabled);
   Sps = venc_reg_field_set(Sps, VENC_580_H265_SPS_NUM_ST_REF_PIC_SHIFT,
                            VENC_580_H265_SPS_NUM_ST_REF_PIC_MASK,
                            Ps->NumShortTermRefPicSets);
   Sps = venc_reg_field_set(Sps, VENC_580_H265_SPS_LT_REF_PIC_PRESENT_SHIFT,
                            VENC_580_H265_SPS_LT_REF_PIC_PRESENT_MASK,
                            Ps->LongTermRefsPresent);
   /* num_long_term_ref_pics_sps：long_term_ref_pics_present_flag 为 0，SPS 里
    * 没有这一项，VENC_H265_PS 也就没有对应的字段，取 0。 */
   Sps = venc_reg_field_set(Sps, VENC_580_H265_SPS_NUM_LT_REF_PIC_SHIFT,
                            VENC_580_H265_SPS_NUM_LT_REF_PIC_MASK, 0u);
   Sps = venc_reg_field_set(Sps, VENC_580_H265_SPS_TMVP_EN_SHIFT,
                            VENC_580_H265_SPS_TMVP_EN_MASK,
                            Ps->TemporalMvpEnabled);
   Sps = venc_reg_field_set(Sps, VENC_580_H265_SPS_LOG2_MAX_POC_LSB_MINUS4_SHIFT,
                            VENC_580_H265_SPS_LOG2_MAX_POC_LSB_MINUS4_MASK,
                            Ps->Log2MaxPocLsbMinus4);
   Sps = venc_reg_field_set(Sps, VENC_580_H265_SPS_STRONG_INTRA_SMOOTHING_SHIFT,
                            VENC_580_H265_SPS_STRONG_INTRA_SMOOTHING_MASK,
                            Ps->StrongIntraSmoothing);

   Pps = venc_reg_field_set(Pps, VENC_580_H265_PPS_DEPENDENT_SLICE_EN_SHIFT,
                            VENC_580_H265_PPS_DEPENDENT_SLICE_EN_MASK,
                            Ps->DependentSliceSegments);
   Pps = venc_reg_field_set(Pps, VENC_580_H265_PPS_OUTPUT_FLAG_PRESENT_SHIFT,
                            VENC_580_H265_PPS_OUTPUT_FLAG_PRESENT_MASK,
                            Ps->OutputFlagPresent);
   Pps = venc_reg_field_set(Pps, VENC_580_H265_PPS_NUM_EXTRA_SLICE_HDR_BITS_SHIFT,
                            VENC_580_H265_PPS_NUM_EXTRA_SLICE_HDR_BITS_MASK,
                            Ps->NumExtraSliceHeaderBits);
   Pps = venc_reg_field_set(Pps, VENC_580_H265_PPS_SIGN_DATA_HIDING_SHIFT,
                            VENC_580_H265_PPS_SIGN_DATA_HIDING_MASK,
                            Ps->SignDataHiding);
   Pps = venc_reg_field_set(Pps, VENC_580_H265_PPS_CABAC_INIT_PRESENT_SHIFT,
                            VENC_580_H265_PPS_CABAC_INIT_PRESENT_MASK,
                            Ps->CabacInitPresent);
   Pps = venc_reg_field_set(Pps, VENC_580_H265_PPS_INIT_QP_SHIFT,
                            VENC_580_H265_PPS_INIT_QP_MASK, Ps->PicInitQp);
   Pps = venc_reg_field_set(Pps, VENC_580_H265_PPS_CU_QP_DELTA_EN_SHIFT,
                            VENC_580_H265_PPS_CU_QP_DELTA_EN_MASK,
                            Ps->CuQpDeltaEnabled);
   Pps = venc_reg_field_set(Pps, VENC_580_H265_PPS_SLICE_CHROMA_QP_OFFSETS_SHIFT,
                            VENC_580_H265_PPS_SLICE_CHROMA_QP_OFFSETS_MASK,
                            Ps->SliceChromaQpOffsetsPresent);
   Pps = venc_reg_field_set(Pps, VENC_580_H265_PPS_LF_ACROSS_SLICES_SHIFT,
                            VENC_580_H265_PPS_LF_ACROSS_SLICES_MASK,
                            Ps->LoopFilterAcrossSlices);
   Pps = venc_reg_field_set(Pps, VENC_580_H265_PPS_DEBLOCK_OVERRIDE_EN_SHIFT,
                            VENC_580_H265_PPS_DEBLOCK_OVERRIDE_EN_MASK,
                            Ps->DeblockingOverrideEnabled);
   Pps = venc_reg_field_set(Pps, VENC_580_H265_PPS_LISTS_MOD_PRESENT_SHIFT,
                            VENC_580_H265_PPS_LISTS_MOD_PRESENT_MASK,
                            Ps->ListsModificationPresent);
   Pps = venc_reg_field_set(Pps, VENC_580_H265_PPS_SLICE_HDR_EXT_PRESENT_SHIFT,
                            VENC_580_H265_PPS_SLICE_HDR_EXT_PRESENT_MASK,
                            Ps->SliceHeaderExtensionPresent);
   Pps = venc_reg_field_set(Pps, VENC_580_H265_PPS_CU_QP_DELTA_DEPTH_SHIFT,
                            VENC_580_H265_PPS_CU_QP_DELTA_DEPTH_MASK,
                            Ps->DiffCuQpDeltaDepth);
   Pps = venc_reg_field_set(Pps, VENC_580_H265_PPS_LF_ACROSS_TILES_SHIFT,
                            VENC_580_H265_PPS_LF_ACROSS_TILES_MASK,
                            Ps->LoopFilterAcrossTiles);

   Regs->Sps = Sps;
   Regs->Pps = Pps;
}

static uint32_t
reject_ext (VENC_H265_EXT_ERROR *Err, uint32_t Code, const char *Field,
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
venc_h265_ext_ps (const VENC_H265_EXT_PS *Ext, uint32_t Width, uint32_t Height,
                  VENC_H265_PS *Ps, VENC_H265_EXT_ERROR *Err)
{
   VENC_H265_PS_ERROR PsErr;
   const char *Field;
   uint32_t Value;
   uint32_t CodedW;
   uint32_t CodedH;
   uint32_t Code;

   memset(Ps, 0, sizeof(*Ps));

   if (Err != NULL) {
      Err->Code = VENC_H265_EXT_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }

   /* 宽、高、profile 与布局、自写参数集共用一份配置检查（码 1～7）。 */
   Code = venc_h265_check_config(Width, Height, Ext->Profile, &Field, &Value);
   if (Code != VENC_H265_CFG_OK)
      return reject_ext(Err, Code, Field, Value);

   /* 编码宽高：库的布局按最小 CU 的 8 对齐，宿主的 SPS 按子区域块对齐。两者不等
    * 时边界上的 CU 划分不同，码流按错误的尺寸解，因此只比较、不按调用方的值改
    * 布局。宽高的上下限已由配置检查保证，加 7 不会溢出。 */
   CodedW = (Width + VENC_H265_MIN_CB_SIZE - 1u) / VENC_H265_MIN_CB_SIZE *
            VENC_H265_MIN_CB_SIZE;
   CodedH = (Height + VENC_H265_MIN_CB_SIZE - 1u) / VENC_H265_MIN_CB_SIZE *
            VENC_H265_MIN_CB_SIZE;
   if (Ext->CodedWidth != CodedW)
      return reject_ext(Err, VENC_H265_EXT_REJ_CODED_SIZE,
                        "pic_width_in_luma_samples", Ext->CodedWidth);
   if (Ext->CodedHeight != CodedH)
      return reject_ext(Err, VENC_H265_EXT_REJ_CODED_SIZE,
                        "pic_height_in_luma_samples", Ext->CodedHeight);

   /* POC 的低位位宽：规范允许 0 至 12。 */
   if (Ext->Log2MaxPocLsbMinus4 > 12u)
      return reject_ext(Err, VENC_H265_EXT_REJ_LOG2,
                        "log2_max_pic_order_cnt_lsb_minus4",
                        Ext->Log2MaxPocLsbMinus4);

   /* 硬件与宿主必须一致的九项：两个 CU、两个 TU 的尺寸（CTU 64、最小 CU 8、
    * 变换块 4 至 32）、两个变换层次深度（VENC_H265_MAX_TR_DEPTH）、长期参考、
    * 变换跳过与受限帧内预测都只收 0 或本库定的值。AMP 不在其中：硬件的帧间 CU 只用
    * PART_2Nx2N，两种 amp_enabled_flag 下码流相同（见 venc_h265.h 的
    * VENC_H265_EXT_PS），按 0/1 字段判。深度写大而硬件按 0 编时
    * split_transform_flag 的有无对不上。 */
   if (Ext->Log2MinCbMinus3 != 0u)
      return reject_ext(Err, VENC_H265_EXT_REJ_FIXED,
                        "log2_min_luma_coding_block_size_minus3",
                        Ext->Log2MinCbMinus3);
   if (Ext->Log2DiffMaxMinCb != 3u)
      return reject_ext(Err, VENC_H265_EXT_REJ_FIXED,
                        "log2_diff_max_min_luma_coding_block_size",
                        Ext->Log2DiffMaxMinCb);
   if (Ext->Log2MinTbMinus2 != 0u)
      return reject_ext(Err, VENC_H265_EXT_REJ_FIXED,
                        "log2_min_luma_transform_block_size_minus2",
                        Ext->Log2MinTbMinus2);
   if (Ext->Log2DiffMaxMinTb != 3u)
      return reject_ext(Err, VENC_H265_EXT_REJ_FIXED,
                        "log2_diff_max_min_luma_transform_block_size",
                        Ext->Log2DiffMaxMinTb);
   if (Ext->MaxTrDepthInter != VENC_H265_MAX_TR_DEPTH)
      return reject_ext(Err, VENC_H265_EXT_REJ_FIXED,
                        "max_transform_hierarchy_depth_inter",
                        Ext->MaxTrDepthInter);
   if (Ext->MaxTrDepthIntra != VENC_H265_MAX_TR_DEPTH)
      return reject_ext(Err, VENC_H265_EXT_REJ_FIXED,
                        "max_transform_hierarchy_depth_intra",
                        Ext->MaxTrDepthIntra);
   if (Ext->LongTermRefsPresent != 0u)
      return reject_ext(Err, VENC_H265_EXT_REJ_FIXED,
                        "long_term_ref_pics_present_flag",
                        Ext->LongTermRefsPresent);
   if (Ext->TransformSkip != 0u)
      return reject_ext(Err, VENC_H265_EXT_REJ_FIXED, "transform_skip_enabled_flag",
                        Ext->TransformSkip);
   if (Ext->ConstrainedIntraPred != 0u)
      return reject_ext(Err, VENC_H265_EXT_REJ_FIXED,
                        "constrained_intra_pred_flag", Ext->ConstrainedIntraPred);

   /* slice_pic_parameter_set_id 是 0～63；0x3BC 的 PPS 号是 6 位。 */
   if (Ext->PpsId > 63u)
      return reject_ext(Err, VENC_H265_EXT_REJ_PPS_ID, "slice_pic_parameter_set_id",
                        Ext->PpsId);

   /* 六个 0/1 字段：各自的语法元素只有一位。 */
   if (Ext->SaoEnabled > 1u)
      return reject_ext(Err, VENC_H265_EXT_REJ_FLAG,
                        "sample_adaptive_offset_enabled_flag", Ext->SaoEnabled);
   if (Ext->LoopFilterAcrossSlices > 1u)
      return reject_ext(Err, VENC_H265_EXT_REJ_FLAG,
                        "pps_loop_filter_across_slices_enabled_flag",
                        Ext->LoopFilterAcrossSlices);
   if (Ext->SliceChromaQpOffsetsPresent > 1u)
      return reject_ext(Err, VENC_H265_EXT_REJ_FLAG,
                        "pps_slice_chroma_qp_offsets_present_flag",
                        Ext->SliceChromaQpOffsetsPresent);
   if (Ext->ListsModificationPresent > 1u)
      return reject_ext(Err, VENC_H265_EXT_REJ_FLAG,
                        "lists_modification_present_flag",
                        Ext->ListsModificationPresent);
   if (Ext->StrongIntraSmoothing > 1u)
      return reject_ext(Err, VENC_H265_EXT_REJ_FLAG,
                        "strong_intra_smoothing_enabled_flag",
                        Ext->StrongIntraSmoothing);
   if (Ext->AmpEnabled > 1u)
      return reject_ext(Err, VENC_H265_EXT_REJ_FLAG, "amp_enabled_flag",
                        Ext->AmpEnabled);

   /* 填字段：先取缺省的一份（宽高、裁剪、level 与固定的九项都由它算，level 只按
    * 尺寸取），再换成调用方的六个 0/1 字段与 POC 位宽、PPS 编号。三个长度留 0。
    *
    * 上面已按同一份配置检查与 profile 判过，这一步只能通过；保留失败分支是为了不
    * 把未填的参数集交给调用方。可能出现的失败码就是配置检查的 1～7，与外部参数集
    * 的 1～7 同一组取值，字段名与取值原样带出。 */
   Code = venc_h265_ps_init(Width, Height, Ext->Profile, VENC_H265_LEVEL_NONE,
                            Ps, &PsErr);
   if (Code != VENC_H265_PS_OK)
      return reject_ext(Err, Code, PsErr.Field, PsErr.Value);

   Ps->SaoEnabled = Ext->SaoEnabled;
   Ps->LoopFilterAcrossSlices = Ext->LoopFilterAcrossSlices;
   Ps->SliceChromaQpOffsetsPresent = Ext->SliceChromaQpOffsetsPresent;
   Ps->ListsModificationPresent = Ext->ListsModificationPresent;
   Ps->StrongIntraSmoothing = Ext->StrongIntraSmoothing;
   Ps->AmpEnabled = Ext->AmpEnabled;
   Ps->Log2MaxPocLsbMinus4 = Ext->Log2MaxPocLsbMinus4;
   Ps->PpsId = Ext->PpsId;

   return VENC_H265_EXT_OK;
}
