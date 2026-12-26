/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-HEVC

/*
 * HEVC 编码的配置、缓冲布局与参数集。
 *
 * 本文件先给出配置检查与布局：按宽、高、profile 与输入行距算出 NV12 输入的行距与
 * 色度起点、重建帧的 FBC 头与体、缩略帧与同位运动矢量缓冲的大小、码流缓冲的最小
 * 容量。接着是参数集：按同样的宽、高与 profile 算出 VPS、SPS、PPS 的字段，写成
 * Annex B 的字节流，并给出基础段两个语法寄存器（0x3B4、0x3B8）在 HEVC 下的取值。
 * 然后是每帧的写表与每帧的入口、结果判定。再往后一节是外部参数集入口：参数集由
 * 调用方写在码流开头时用它，库只写片的 NAL。最后是参考帧管理（中立入参）：解码
 * 图像缓冲的参考核对与推进。声明都集中在本文件，实现在同目录的 venc_h265_*.c 里。
 *
 * 编码的范围是 Main（8 位 4:2:0）的 I 帧与 P 帧：CTU 64×64、最小 CU 8×8，一帧一片，
 * 不用 tile 与 WPP，P 帧只参考前一帧。范围以外的配置按原因码拒绝。
 *
 * 库不分配、不写日志、没有全局可写状态；入参超出范围时返回原因码，出参给出字段
 * 名与取值，由调用方写拒绝原因。
 */

#ifndef VENC_H265_H
#define VENC_H265_H

#include <stddef.h>
#include <stdint.h>

#include "venc_wtab.h"
#include "venc_rc.h"
#include "venc_roi.h"

/*
 * 配置检查与布局。
 *
 * 宽、高、奇偶与 profile 七项是布局与参数集共同的配置检查，码 1～7 只有这一套
 * （VENC_H265_CFG_REJ_*），两层都调 venc_h265_check_config；布局另有行距的三项
 * （8～10），参数集另有自己的两项。各码的取值与 H.264 一侧相同。
 */
#define VENC_H265_CFG_OK                  0u
#define VENC_H265_CFG_REJ_WIDTH_MIN       1u   /* 宽小于 64 */
#define VENC_H265_CFG_REJ_WIDTH_MAX       2u   /* 宽大于 4096 */
#define VENC_H265_CFG_REJ_HEIGHT_MIN      3u   /* 高小于 64 */
#define VENC_H265_CFG_REJ_HEIGHT_MAX      4u   /* 高大于 2304 */
#define VENC_H265_CFG_REJ_WIDTH_ODD       5u   /* 宽不是偶数 */
#define VENC_H265_CFG_REJ_HEIGHT_ODD      6u   /* 高不是偶数 */
#define VENC_H265_CFG_REJ_PROFILE         7u   /* profile 不是 1（Main） */
#define VENC_H265_CFG_REJ_TOTAL           8u

#define VENC_H265_LAYOUT_OK               VENC_H265_CFG_OK
#define VENC_H265_LAYOUT_REJ_STRIDE_MIN   8u   /* 行距小于宽 */
#define VENC_H265_LAYOUT_REJ_STRIDE_ALIGN 9u   /* 行距不是 16 的倍数 */
#define VENC_H265_LAYOUT_REJ_STRIDE_MAX   10u  /* 行距写不进 0x338 的 16 位 */
#define VENC_H265_LAYOUT_REJ_TOTAL        11u

/* profile 的取值就是 profile_tier_level 的 general_profile_idc；只收 Main。 */
#define VENC_H265_PROFILE_MAIN            1u

/* 尺寸的上下限：最小 64×64，最大 4096×2304；宽、高都取偶数。宽超过 4096 时厂商
 * 驱动要开 tile，本库不做 tile。 */
#define VENC_H265_MIN_DIM                 64u
#define VENC_H265_MAX_WIDTH               4096u
#define VENC_H265_MAX_HEIGHT              2304u

/* 编码的宽高（pic_width_in_luma_samples、pic_height_in_luma_samples）按最小 CU
 * 的 8 对齐；CTU 是 64×64。 */
#define VENC_H265_MIN_CB_SIZE             8u
#define VENC_H265_CTB_SIZE                64u

/* 输入的色度起点按"行距 × 按 16 对齐的高"放，与 H.264 一侧相同，同一块 NV12
 * 输入面两种编码都能用。 */
#define VENC_H265_INPUT_H_ALIGN           16u

/* 输入行距：不小于宽、是 16 的倍数，并装得进 0x338 的 16 位。 */
#define VENC_H265_STRIDE_ALIGN            16u
#define VENC_H265_STRIDE_MAX              0xFFFFu

/* FBC 头按 8 KiB、同位运动矢量缓冲按 256 字节向上对齐；缩略帧不对齐。 */
#define VENC_H265_FBC_HDR_ALIGN           8192u
#define VENC_H265_CMV_ALIGN               256u

/* 码流缓冲在"宽 × 高 × 3 / 2"之外另留的余量。 */
#define VENC_H265_STREAM_RESERVE          (64u * 1024u)

/*
 * 一份布局。与 H.264 一侧同名的字段含义相同。CodedW、CodedH 是参数集里的编码
 * 宽高，也是 0x310 的取整方式；CtbW、CtbH 是两个方向的 CTU 数；FbcH 是重建帧的
 * 行数，比 CTU 行多一行 CTU 给 FBC 硬件；StrideY、StrideC 写 0x334、0x338；其余
 * 是字节数。
 */
typedef struct VENC_H265_LAYOUT {
   uint32_t     Width;           /* 配置的宽（像素），偶数 */
   uint32_t     Height;          /* 配置的高（像素），偶数 */
   uint32_t     Profile;         /* 1（Main） */
   uint32_t     AlignW;          /* 宽按 64 向上对齐 */
   uint32_t     AlignH;          /* 高按 16 向上对齐：输入色度起点的行数 */
   uint32_t     CodedW;          /* 宽按 8 向上对齐：pic_width_in_luma_samples */
   uint32_t     CodedH;          /* 高按 8 向上对齐：pic_height_in_luma_samples */
   uint32_t     CtbW;            /* 宽方向的 CTU 数：AlignW / 64 */
   uint32_t     CtbH;            /* 高方向的 CTU 数：高按 64 向上对齐后除以 64 */
   uint32_t     FbcH;            /* (CtbH + 1) × 64：重建帧与缩略帧的行数 */
   uint32_t     StrideY;         /* 输入亮度行距（字节），写 0x334 */
   uint32_t     StrideC;         /* 输入色度行距 = StrideY，写 0x338 */
   uint64_t     ChromaStart;     /* 输入色度起点 = StrideY × AlignH */
   uint64_t     InputSize;       /* NV12 输入的最小大小（亮度加色度） */
   uint64_t     FbcHdrSize;      /* 一份重建帧的 FBC 头 */
   uint64_t     FbcBdySize;      /* 一份重建帧的 FBC 体 */
   uint64_t     RecnSize;        /* 一份重建帧 = FbcHdrSize + FbcBdySize */
   uint64_t     ThumbSize;       /* 一份缩略帧 */
   uint64_t     CmvSize;         /* 一份同位运动矢量缓冲，每份重建帧配一份 */
   uint64_t     StreamMin;       /* 码流缓冲的最小容量 */
} VENC_H265_LAYOUT;

/* 布局的出参：Code 与返回值相同；Field 是字段名（"width"、"height"、
 * "profile"、"stride"），Value 是该字段的取值。 */
typedef struct VENC_H265_LAYOUT_ERROR {
   uint32_t     Code;
   const char  *Field;
   uint32_t     Value;
} VENC_H265_LAYOUT_ERROR;

/*
 * 算一份布局。Width、Height 是图像的像素尺寸（64～4096 × 64～2304，都是偶数）；
 * Profile 是 general_profile_idc（只收 1）；StrideY 是调用方 NV12 输入亮度平面的
 * 行距（字节）。返回 VENC_H265_LAYOUT_OK 或原因码；Err 可省（NULL）。Out 可省
 * （NULL）时只做入参检查，不写布局。
 */
uint32_t
venc_h265_layout (uint32_t Width, uint32_t Height, uint32_t Profile,
                  uint32_t StrideY, VENC_H265_LAYOUT *Out,
                  VENC_H265_LAYOUT_ERROR *Err);

/* 布局原因码的短名（WIDTH_MAX、STRIDE_ALIGN 等）；未知码返回 "?"。 */
const char *
venc_h265_layout_reason_name (uint32_t Code);

/*
 * 布局与参数集共同的配置检查：宽、高的上下限，宽、高为偶数（4:2:0 的色度平面与
 * 2 像素的裁剪单位），profile 是 1。按这个次序判，返回 VENC_H265_CFG_OK 或
 * VENC_H265_CFG_REJ_*；不通过时 Field 是字段名（"width"、"height"、"profile"），
 * Value 是该字段的取值；通过时 Field 为 NULL、Value 为 0。Field、Value 都不能省。
 */
uint32_t
venc_h265_check_config (uint32_t Width, uint32_t Height, uint32_t Profile,
                        const char **Field, uint32_t *Value);

/* 配置检查原因码（0～7）的短名；其它码返回 NULL，由各层自己的表接着查。 */
const char *
venc_h265_config_reason_name (uint32_t Code);

/*
 * 参数集。
 */

/* 参数集的拒绝码：1～7 是配置检查的 VENC_H265_CFG_REJ_*，与布局同一套。 */
#define VENC_H265_PS_OK                   VENC_H265_CFG_OK
#define VENC_H265_PS_REJ_BUFFER           8u   /* 缓冲装不下写出的字节数 */
#define VENC_H265_PS_REJ_LEVEL            9u   /* level 下限不是 0 也不是本库的十三档之一 */
#define VENC_H265_PS_REJ_TOTAL            10u

/* level 由尺寸选定时的帧率：按 30 帧/秒核 Table A.9 的 MaxLumaSr。 */
#define VENC_H265_LEVEL_FPS               30u

/* 调用方不给 level 下限（LevelMin 为 0）时只按尺寸取。MPP 的缺省下限是 4 级
 *（h265e_api.c 的 h265->level = 120），调用方要照 MPP 时传这个值。 */
#define VENC_H265_LEVEL_NONE              0u
#define VENC_H265_LEVEL_MPP_DEFAULT       120u

/* 参数集的出参：Code 与返回值相同；Field 是字段名（"width"、"height"、
 * "profile"、"buffer"、"level"），Value 是该字段的取值或所需的字节数。 */
typedef struct VENC_H265_PS_ERROR {
   uint32_t     Code;
   const char  *Field;
   uint32_t     Value;
} VENC_H265_PS_ERROR;

/*
 * 按 Table A.8 与 Table A.9 取 level：CodedW、CodedH 是编码的宽高
 * （pic_width_in_luma_samples 与 pic_height_in_luma_samples），帧率按 30 帧/秒。
 * 返回最小的、同时满足 A.4.1 的 a）至 c）与 A.4.2 的取样率的一档的
 * general_level_idc（级数乘以 30）：宽乘高不超过 MaxLumaSr 除以帧率与 MaxLumaPs，
 * 宽、高都不超过 Sqrt(MaxLumaPs × 8)。本库只用到 6.2 级为止的十三档；都不满足时
 * 返回最高的 186，取值的合法性由宽高的检查保证。
 */
uint32_t
venc_h265_level_for_size (uint32_t CodedW, uint32_t CodedH);

/* general_level_idc 是不是本库用的十三档之一（30、60、63、90、93、120、123、
 * 150、153、156、180、183、186）。 */
int
venc_h265_level_valid (uint32_t LevelIdc);

/*
 * 参数集写的 level：调用方给下限，库只按尺寸上调（照 MPP h265e_ps.c 的
 * h265e_set_vps：配置的 level 为下限，帧尺寸要求更高时上调）。取 LevelMin 与
 * venc_h265_level_for_size 的较大者；LevelMin 为 VENC_H265_LEVEL_NONE 时就是后者。
 * LevelMin 的合法性由调用方先用 venc_h265_level_valid 判。
 *
 * 尺寸的判法比 MPP 严：MPP 只拿配置的宽乘高比 MaxLumaPs，本库按编码的宽高另核
 * 宽、高的上限与取样率。码率相关的上限（MaxBR、MaxCPB、MinCr）固定 QP 时不由库
 * 控制，由调用方给的下限约束。
 */
uint32_t
venc_h265_level_select (uint32_t LevelMin, uint32_t CodedW, uint32_t CodedH);

/* 参数集原因码的短名（WIDTH_MAX、BUFFER、LEVEL 等）；未知码返回 "?"。 */
const char *
venc_h265_ps_reason_name (uint32_t Code);

/*
 * 参数集的固定取值。只有一个 VPS、一个 SPS 与一个 PPS，编号都是 0；只有一个时域
 * 子层；CTU 64×64、最小 CU 8×8、变换块 4×4 至 32×32；不用缩放表、PCM、AMP、
 * tile 与 WPP；开 SAO 与 CU 级 QP 调整。取值照 MPP 的缺省配置，与之不同的只有
 * 不写 VUI 一项。
 */
#define VENC_H265_VPS_ID                       0u
#define VENC_H265_SPS_ID                       0u
#define VENC_H265_PPS_ID                       0u
#define VENC_H265_NAL_VPS                      32u  /* VPS_NUT */
#define VENC_H265_NAL_SPS                      33u  /* SPS_NUT */
#define VENC_H265_NAL_PPS                      34u  /* PPS_NUT */
#define VENC_H265_CHROMA_FORMAT_IDC            1u   /* 4:2:0 */
#define VENC_H265_SUB_WIDTH_C                  2u
#define VENC_H265_SUB_HEIGHT_C                 2u
#define VENC_H265_LOG2_MAX_POC_LSB_MINUS4      12u
#define VENC_H265_MAX_DEC_PIC_BUFFERING_MINUS1 2u
#define VENC_H265_PIC_INIT_QP                  26u

/*
 * 变换层次深度的上限：SPS 的 max_transform_hierarchy_depth_inter 与
 * max_transform_hierarchy_depth_intra 只收这个值。
 *
 * 依据：厂商驱动把两个 quadtree 深度置 1（h265e_ps.c 的
 * m_quadtreeTUMaxDepthInter/Intra），写进 SPS 时减 1，因此写出的深度是 0；硬件没有
 * 在 0x3B4、0x3B8 里收这一项，片数据按 SPS 的深度编，深度写大而硬件按 0 编时
 * split_transform_flag 的有无对不上、码流不可解。变换块的尺寸上限是 32×32（
 * Log2DiffMaxMinTb 3），深度最多到 3。
 *
 * 厂商能否编更深的层次没有查证：查证有结论时改本常量，并同步 venc_h265_ps_init 的
 * 两处赋值与外部参数集的固定项核对，其余代码不按深度分支。
 */
#define VENC_H265_MAX_TR_DEPTH                 0u

/*
 * 一份参数集。字段名按语法元素取，取值的单位与规范的语义一致；NumRefIdxL0、
 * NumRefIdxL1 是减一之前的值，PicInitQp 是加 26 之后的值。LoopFilterAcrossTiles
 * 不写进码流，取推断值，只给 0x3B8 用。VpsLen、SpsLen、PpsLen 是各自写出的字节数，
 * 都含四字节起始码；venc_h265_ps_init 把它们写 0，venc_h265_write_headers 写实际值。
 *
 * 末尾的 PpsId 是 PPS 的编号，写进 0x3BC 的 PPS 号。venc_h265_ps_init 写
 * VENC_H265_PPS_ID（0），与库自写参数集时的字节相同；外部参数集入口由调用方给，
 * 宿主的 PPS 编号因此可以与片头一致。
 */
typedef struct VENC_H265_PS {
   uint32_t     Width;                       /* 配置的宽（像素） */
   uint32_t     Height;                      /* 配置的高（像素） */
   uint32_t     Profile;                     /* general_profile_idc：1 */
   uint32_t     TierFlag;                    /* general_tier_flag：0 */
   uint32_t     LevelIdc;                    /* general_level_idc */
   uint32_t     MaxDecPicBufferingMinus1;    /* vps_/sps_max_dec_pic_buffering_minus1[0] */
   uint32_t     MaxNumReorderPics;           /* vps_/sps_max_num_reorder_pics[0] */
   uint32_t     MaxLatencyIncreasePlus1;     /* vps_/sps_max_latency_increase_plus1[0] */
   uint32_t     ChromaFormatIdc;             /* chroma_format_idc */
   uint32_t     PicWidthInLumaSamples;       /* 宽按 8 向上对齐 */
   uint32_t     PicHeightInLumaSamples;      /* 高按 8 向上对齐 */
   uint32_t     ConfWinLeft;                 /* conf_win_left_offset */
   uint32_t     ConfWinRight;                /* conf_win_right_offset */
   uint32_t     ConfWinTop;                  /* conf_win_top_offset */
   uint32_t     ConfWinBottom;               /* conf_win_bottom_offset */
   uint32_t     Log2MaxPocLsbMinus4;         /* log2_max_pic_order_cnt_lsb_minus4 */
   uint32_t     Log2MinCbMinus3;             /* log2_min_luma_coding_block_size_minus3 */
   uint32_t     Log2DiffMaxMinCb;            /* log2_diff_max_min_luma_coding_block_size */
   uint32_t     Log2MinTbMinus2;             /* log2_min_luma_transform_block_size_minus2 */
   uint32_t     Log2DiffMaxMinTb;            /* log2_diff_max_min_luma_transform_block_size */
   uint32_t     MaxTrDepthInter;             /* max_transform_hierarchy_depth_inter */
   uint32_t     MaxTrDepthIntra;             /* max_transform_hierarchy_depth_intra */
   uint32_t     ScalingListEnabled;          /* scaling_list_enabled_flag */
   uint32_t     AmpEnabled;                  /* amp_enabled_flag */
   uint32_t     SaoEnabled;                  /* sample_adaptive_offset_enabled_flag */
   uint32_t     PcmEnabled;                  /* pcm_enabled_flag */
   uint32_t     NumShortTermRefPicSets;      /* num_short_term_ref_pic_sets */
   uint32_t     LongTermRefsPresent;         /* long_term_ref_pics_present_flag */
   uint32_t     TemporalMvpEnabled;          /* sps_temporal_mvp_enabled_flag */
   uint32_t     StrongIntraSmoothing;        /* strong_intra_smoothing_enabled_flag */
   uint32_t     DependentSliceSegments;      /* dependent_slice_segments_enabled_flag */
   uint32_t     OutputFlagPresent;           /* output_flag_present_flag */
   uint32_t     NumExtraSliceHeaderBits;     /* num_extra_slice_header_bits */
   uint32_t     SignDataHiding;              /* sign_data_hiding_enabled_flag */
   uint32_t     CabacInitPresent;            /* cabac_init_present_flag */
   uint32_t     NumRefIdxL0;                 /* num_ref_idx_l0_default_active_minus1 加一 */
   uint32_t     NumRefIdxL1;                 /* num_ref_idx_l1_default_active_minus1 加一 */
   uint32_t     PicInitQp;                   /* init_qp_minus26 加 26 */
   uint32_t     ConstrainedIntraPred;        /* constrained_intra_pred_flag */
   uint32_t     TransformSkip;               /* transform_skip_enabled_flag */
   uint32_t     CuQpDeltaEnabled;            /* cu_qp_delta_enabled_flag */
   uint32_t     DiffCuQpDeltaDepth;          /* diff_cu_qp_delta_depth */
   int32_t      CbQpOffset;                  /* pps_cb_qp_offset */
   int32_t      CrQpOffset;                  /* pps_cr_qp_offset */
   uint32_t     SliceChromaQpOffsetsPresent; /* pps_slice_chroma_qp_offsets_present_flag */
   uint32_t     WeightedPred;                /* weighted_pred_flag */
   uint32_t     WeightedBipred;              /* weighted_bipred_flag */
   uint32_t     TransquantBypass;            /* transquant_bypass_enabled_flag */
   uint32_t     TilesEnabled;                /* tiles_enabled_flag */
   uint32_t     EntropyCodingSync;           /* entropy_coding_sync_enabled_flag */
   uint32_t     LoopFilterAcrossTiles;       /* loop_filter_across_tiles_enabled_flag（推断值） */
   uint32_t     LoopFilterAcrossSlices;      /* pps_loop_filter_across_slices_enabled_flag */
   uint32_t     DeblockingControlPresent;    /* deblocking_filter_control_present_flag */
   uint32_t     DeblockingOverrideEnabled;   /* deblocking_filter_override_enabled_flag */
   uint32_t     PpsDeblockingDisabled;       /* pps_deblocking_filter_disabled_flag */
   int32_t      BetaOffsetDiv2;              /* pps_beta_offset_div2 */
   int32_t      TcOffsetDiv2;                /* pps_tc_offset_div2 */
   uint32_t     ListsModificationPresent;    /* lists_modification_present_flag */
   uint32_t     Log2ParallelMergeLevelMinus2; /* log2_parallel_merge_level_minus2 */
   uint32_t     SliceHeaderExtensionPresent; /* slice_segment_header_extension_present_flag */
   uint32_t     VpsLen;                      /* VPS 的字节数，含起始码 */
   uint32_t     SpsLen;                      /* SPS 的字节数，含起始码 */
   uint32_t     PpsLen;                      /* PPS 的字节数，含起始码 */
   uint32_t     PpsId;                       /* slice_pic_parameter_set_id，写 0x3BC 的 PPS 号 */
} VENC_H265_PS;

/*
 * 由配置算出一份参数集的全部字段，不写字节。Width、Height、Profile 的要求与
 * venc_h265_check_config 相同；LevelMin 是 level 的下限（0 = 只按尺寸取，否则须是
 * venc_h265_level_valid 认的一档）。返回 VENC_H265_PS_OK 或原因码；Ps 不能省，
 * 拒绝时全部为 0；Err 可省（NULL）。
 */
uint32_t
venc_h265_ps_init (uint32_t Width, uint32_t Height, uint32_t Profile,
                   uint32_t LevelMin, VENC_H265_PS *Ps,
                   VENC_H265_PS_ERROR *Err);

/*
 * 写 VPS、SPS 与 PPS。Buf 是调用方的缓冲，三者按这个次序紧接着写，各带四字节
 * 起始码与防竞争字节；Cap 是 Buf 的容量。Width、Height、Profile、LevelMin 与
 * venc_h265_ps_init 相同。成功时 Ps 给出全部字段与三份的字节数（VpsLen、SpsLen、
 * PpsLen 之和就是写出的总字节数）。缓冲不够时按 VENC_H265_PS_REJ_BUFFER 拒绝，
 * Value 是需要的字节数，Buf 的内容不作数。返回 VENC_H265_PS_OK 或原因码；Buf 可
 * 为 NULL（Cap 按 0 处理，用来量长度）；Ps、Err 都可省（NULL）。
 */
uint32_t
venc_h265_write_headers (uint32_t Width, uint32_t Height, uint32_t Profile,
                         uint32_t LevelMin, uint8_t *Buf, size_t Cap,
                         VENC_H265_PS *Ps, VENC_H265_PS_ERROR *Err);

/*
 * 基础段的两个语法寄存器在 HEVC 下的取值。硬件按它们与片头的语法字段写片头与
 * 片数据，VPS、SPS 与 PPS 由本库写进码流开头，两边取自同一份 VENC_H265_PS。偏移
 * 与 H.264 相同、字段不同，字段在 vepu580_regs.h 的 VENC_580_H265_* 一节。
 */
typedef struct VENC_H265_PS_REGS {
   uint32_t     Sps;     /* 0x3B4：SAO、短期与长期参考、TMVP、POC 位宽、强平滑 */
   uint32_t     Pps;     /* 0x3B8：片段与片头的标志、起始 QP、CU 级 QP、环路滤波、去块覆盖、参考表修改 */
} VENC_H265_PS_REGS;

/* 由参数集的字段算出 0x3B4 与 0x3B8 的取值。Ps、Regs 都不能省。 */
void
venc_h265_ps_regs (const VENC_H265_PS *Ps, VENC_H265_PS_REGS *Regs);

/*
 * 每帧的控制段与基础段、调优段。
 */

/* 帧类型，取值与含义见 venc_rc.h 的 VENC_FRAME_*，与 H.264 一侧同值：IDR 写
 * IDR_W_RADL，P 写 TRAIL_R，I（非 IDR 的帧内帧）写 CRA_NUT。 */
#define VENC_H265_FRAME_IDR                 VENC_FRAME_IDR
#define VENC_H265_FRAME_P                   VENC_FRAME_P
#define VENC_H265_FRAME_I                   VENC_FRAME_I

/*
 * 数值表的长度（数据在 venc_tables_data.c，由 venc_tables_import.py 从 MPP 生成），
 * 取值接口在 venc_tables.c。
 */
#define VENC_H265_SCL_WORDS                 678u  /* 缩放表的字数（0x2200～0x2C94） */
#define VENC_H265_KLUT_WORDS                24u   /* 色度 KLUT 权重的字数（0x1084～0x10E0） */
#define VENC_H265_LAMBDA_COUNT              52u   /* 逐 QP 的 λ 表项数（QP 0～51） */
#define VENC_H265_AQ_COUNT                  16u   /* AQ 的阈值与步长档数 */

/*
 * 一帧的输入。调优段只用 FrameType 与 Qp 两项；控制段与基础段用其余字段：布局与
 * 参数集给出尺寸与两个语法寄存器，POC 与重建帧的编号给出片头与参考，各块地址是
 * 4 GiB 以下的 IOVA。HeaderLen 是已经写在码流缓冲开头的字节数（IDR 帧是参数集的
 * 长度，P 帧是 0）。
 *
 * 末尾六项由外部参数集入口填，自写参数集的入口不填（全 0），取 0 时的写表与
 * 自写参数集入口逐字节相同：
 * - NonRef 为 1 时本帧不作参考，0x300 的当前帧作参考位写 0；NAL 类型仍是
 *   TRAIL_R（IDR 帧必然作参考，给它 1 由入口拒绝）。
 * - RefPoc 是 P 帧参考帧的完整 POC，HasRefPoc 为 1 时按它算参考集的
 *   delta_poc_s0_minus1（Poc 减 RefPoc 减 1）；为 0 时按本库自写时的取法写 0
 *   （参考帧就是上一帧）。
 * - RecnRef、ThumbRef、CmvRef 是参考读的重建帧、缩略帧与同位运动矢量缓冲；为 0 时
 *   按 RecnIndex 取本帧写的那一份之外的另一份（自写参数集时的取法）。帧内帧（IDR
 *   与 I）不看这三项：不读参考，三路读都指本帧。
 *
 * Roi 可省（NULL 表示不开 ROI）。给出时 0x02C8 与 0x02CC 写两块缓冲的地址（带地址
 * 标志）、0x0300 的 roi_en 与 0x0390 的 roi_qp_en 写 1、0x103C 的 qpmap_mode 写 1；
 * 另行核对两个地址非 0 且按 8 字节对齐、两个上下限都不大于 51 且下限不大于上限。
 * 固定 QP 时八个区的 QP 上下限取它的两个值（码率控制开时仍取码率出参）。
 */
typedef struct VENC_H265_FRAME {
   uint32_t     FrameType;       /* VENC_H265_FRAME_IDR、_P 或 _I */
   uint32_t     Qp;              /* 0～51 */
   const VENC_H265_LAYOUT *Layout;   /* 宽、高、行距与各段的大小 */
   const VENC_H265_PS     *Ps;       /* 参数集的字段；0x3B4、0x3B8 由它算出 */
   uint32_t     Poc;             /* 本帧的 POC：0x3C4 按参数集的 POC 位宽取低位 */
   uint32_t     RecnIndex;       /* 本帧写哪一份重建帧：0 或 1，另一份给 P 帧参考 */
   uint32_t     SrcLuma;         /* NV12 亮度起点 */
   uint32_t     SrcChroma;       /* NV12 色度起点 */
   uint32_t     Recn[2];         /* 两份重建帧的起点 */
   uint32_t     Thumb[2];        /* 两份缩略帧的起点 */
   uint32_t     Cmv[2];          /* 两份同位运动矢量缓冲（TMVP 关，地址照 MPP 给） */
   uint32_t     Stream;          /* 码流缓冲的起点 */
   uint32_t     StreamCap;       /* 码流缓冲的容量（字节） */
   uint32_t     HeaderLen;       /* 已写在码流开头的字节数 */
   const VENC_RC_HW *Rc;         /* 码率段的取值（venc_rc_hw_params_h265 的出参）；NULL = 固定 QP */
   const VENC_ROI *Roi;          /* ROI 配置块的地址与八个区的 QP 上下限；NULL = 不开 */
   uint32_t     NonRef;          /* 1 = 本帧不作参考：0x300 的当前帧作参考位写 0 */
   uint32_t     RefPoc;          /* P 帧参考帧的完整 POC */
   uint32_t     HasRefPoc;       /* 1 = 按 RefPoc 算参考集的 POC 差；0 = 写 0 */
   uint32_t     RecnRef;         /* 参考读的重建帧；0 = 按 RecnIndex 取另一份 */
   uint32_t     ThumbRef;        /* 参考读的缩略帧；0 = 按 RecnIndex 取另一份 */
   uint32_t     CmvRef;          /* 参考读的同位运动矢量缓冲；0 = 按 RecnIndex 取另一份 */
} VENC_H265_FRAME;

/*
 * 每一帧的调优段：码率段的预分析部分（0x1040～0x10E0：活动度阈值、AQ 的阈值与
 * 步长、模式判决的 SAD 与活动度阈值、色度 KLUT）、参数段（0x1700～0x19CC：帧内
 * 代价的阈值与权重、量化偏置、运动搜索的 SQI、帧内预测与 RDO 的逐 QP λ）、帧内
 * 预分析（0x1B00～0x1B84 的分类表与 0x1C00～0x1CD4 的 Sobel 代价）、RDO 段
 * （0x2000～0x21E4）、缩放段（0x2200～0x2C98）与 OSD（0x3000～0x304C 与调色板）。
 * 码率段的 QP 调整、偏差阈值与 ROI（0x1000～0x103C）、基础段与控制段、OSD 八个
 * 区域的地址不在这里写。
 *
 * 取值的来由是厂商驱动的最终值（只取事实，代码自写）：先按 `vepu580_h265_sobel_cfg`、
 * `vepu580_h265_rdo_cfg`、`vepu580_h265_rdo_bias_cfg`、`vepu580_h265_scl_cfg` 与
 * `vepu580_h265_global_cfg_set` 的语义（hal_h265e_vepu580.c），再按厂商每帧最后
 * 无条件执行的调优补丁覆盖（hal_h265e_vepu580_tune.c 的
 * `vepu580_h265e_tune_reg_patch`）。补丁按场景标志选权重表的一行：厂商的缺省场景
 * （不是 IPC）且静止内容时场景标志为 2、当前帧运动标志为 0，本库固定取这一组，
 * 不做跨帧的运动与纹理统计。
 * - 数值表：缩放表、色度 KLUT 的权重、帧内预测与 RDO 的逐 QP λ、AQ 的阈值与步长
 *   由入库脚本从 MPP 生成（venc_tables_data.c）。缩放表与规范缺省列表逐值一致
 *   （推导核对见生成文件的注释）。
 * - 按片类型分开的项共两组：RDO 的逐 QP λ（I 片取 lamd_moda_qp、P 片取
 *   lamd_modb_qp）与 AQ 的阈值、步长（厂商按 I/P 选两张表，缺省两张相同，写表
 *   同值）。色度 KLUT 的偏移在 gen 里按片类型写 0 与 3，但调优补丁按场景标志
 *   覆盖成 0，本库两片都写 0。
 * - RDO 段：分割与涂抹的开关打开；十一块自适应判决的 CIME 阈值（帧内 24、48、64，
 *   帧间 32、144、300，跳过 1、2、4、6）、方差阈值（31、400 四组）与权重取补丁
 *   场景标志 2 的一行；64 与 32 块的切分阈值、切分与涂抹的倍率、16 块涂抹的 SAD
 *   阈值两片相同；两档帧内预分析的方差阈值 9、4 与模式数 5、权重 31、30。
 * - 参数段：帧内代价的阈值 2、6、16、36 与权重（补丁场景标志 2 的一行 20、19、
 *   18、17、19、21、22）、量化偏置（I 片 128、P 片 85）、运动搜索的 SQI 阈值与
 *   倍率（补丁后 4、8、24、24、0、3、8、4、32、128、0、0、0、1）、帧内预测的逐
 *   QP 权重与 RDO 的逐 QP 权重两张 λ 表。
 * - 帧内预分析：17 类的模式序号（前九类按 `vepu580_h265_sobel_cfg`，其余全 0）与
 *   Sobel 的阈值（64、200；64、400、8、100、100）、逐 QP 权重（补丁后 A、C 全 16，
 *   B、D 全 0，E 的低半 20000、高半 0）。
 * - 缩放段：前 678 个字整段取导入的表（`vepu580_h265_scl_tab`），末一字 0x2C98
 *   写 0。
 * - OSD：不叠加，反色的使能与阈值、八个区域的位置、256 色调色板都写 0；八个区
 *   域的地址由控制段与基础段那份写，这里不重复。
 *
 * 可写区段里保留的偏移不写（0x1030～0x103C、0x1710～0x1718、0x172C、0x1734～
 * 0x175C、0x1780～0x17FC、0x18D0～0x18FC、0x19D0～0x1AFC、0x1B88～0x1BFC、
 * 0x21E8～0x21FC、0x300C、0x3050～0x306C、0x3070～0x307C）。条目按偏移升序追加，
 * 不排序、不核对；调用方在出表前用 venc_wtab_finish 排序并核对。
 *
 * 入参只用 FrameType 与 Qp 两项。
 */

/* 调优段写表的原因码：本层检查入参。 */
#define VENC_H265_TUNE_OK                   0u
#define VENC_H265_TUNE_REJ_INPUT            1u   /* 入参的指针为空 */
#define VENC_H265_TUNE_REJ_TYPE             2u   /* 帧类型不是 IDR、P 或 I */
#define VENC_H265_TUNE_REJ_QP               3u   /* QP 大于 51 */
#define VENC_H265_TUNE_REJ_BUFFER           4u   /* 写表已满 */
#define VENC_H265_TUNE_REJ_TOTAL            5u

/* 调优段写表的出参：Code 与返回值相同；Field 是字段名（"frame"、"priv"、
 * "frame.type"、"qp"、"table"），Value 是该字段的取值或当时的条目数。 */
typedef struct VENC_H265_TUNE_ERROR {
   uint32_t     Code;
   const char  *Field;
   uint32_t     Value;
} VENC_H265_TUNE_ERROR;

/*
 * 按一帧的片类型把七段追加到 Priv。Priv 由调用方用 venc_wtab_init 初始化，格式
 * 号为 VENC_WTAB_FMT_H265E；本层从 Priv->Count 之后追加，不覆盖已有的条目，可写
 * 判定按头里的格式号选表。成功返回 VENC_H265_TUNE_OK；Err 可省（NULL）。
 */
uint32_t
venc_h265_tune_wtab (const VENC_H265_FRAME *In, VENC_WTAB_PRIV *Priv,
                     VENC_H265_TUNE_ERROR *Err);

/* 调优段原因码的短名（INPUT、TYPE、QP、BUFFER 等）；未知码返回 "?"。 */
const char *
venc_h265_tune_reason_name (uint32_t Code);

/*
 * 数值表的取值接口（数据在 venc_tables_data.c）：
 * - venc_h265_scl_words：缩放表的 678 个字，整段写 0x2200～0x2C94。
 * - venc_h265_klut_weight：色度 KLUT 的 24 个字，整段写 0x1084～0x10E0。
 * - venc_h265_lambda_satd：帧内预测的逐 QP 权重 52 项，写 0x1800～0x18CC。
 * - venc_h265_lambda_mode：RDO 的逐 QP 权重 52 项，写 0x1900～0x19CC；Intra 非 0
 *   取 I 片的 lamd_moda_qp，0 取 P 片的 lamd_modb_qp。
 * - venc_h265_aq_threshold、venc_h265_aq_step：AQ 的阈值与步长各 16 档，两片
 *   同值；步长写寄存器时按六位截断。
 */
const uint32_t *
venc_h265_scl_words (void);

const uint32_t *
venc_h265_klut_weight (void);

const uint32_t *
venc_h265_lambda_satd (void);

const uint32_t *
venc_h265_lambda_mode (uint32_t Intra);

const uint32_t *
venc_h265_aq_threshold (void);

const int32_t *
venc_h265_aq_step (void);

/*
 * 每一帧的控制段与基础段。
 *
 * 一次编码作业就是一张寄存器写表，一帧写一遍：本层给出控制段（0x0030～0x005C，
 * 与 H.264 共用一份写法，见 venc_common_frame.c）、基础段（0x0280～0x03F4：尺寸
 * 与填充、输入格式与行距、地址、语法、片头、参考与运动搜索）、码率段的固定 QP
 * 取值（0x1000～0x103C；接上码率控制后由码率出参给出）与 OSD 的八个地址
 * （0x3050～0x306C，不用，写普通值 0）。不写 0x304（双核握手由内核管）。条目共
 * 98 条，与调优段的 1321 条合计覆盖 HEVC 可写表的 1419 个偏移；条目按偏移升序
 * 追加，排序、核对与提交由调用方做。
 *
 * 取值的来由是厂商驱动的每帧写值（hal_h265e_vepu580.c 的 hal_h265e_v580_gen_regs
 * 与 vepu580_h265_set_pp_regs、set_slice_regs、set_ref_regs、set_me_regs、
 * set_hw_address、set_rc_regs；只取事实，代码自写）：
 * - 语法：enc_stnd 取 HEVC、当前帧作参考、带起始码；语法寄存器 0x3B4、0x3B8 由
 *   参数集算出。片头：NAL 类型 IDR 取 19（IDR_W_RADL）、P 取 1（TRAIL_R），
 *   片类型 I 片 2、P 片 1，SAO 两路开、TMVP 与去块覆盖关（参数集一包定的三件事），
 *   CABAC 初始化开（照 MPP 的缺省 cabac_init_flag）、合并候选上限 2。
 * - 三件事的写法：SPS 不带短期参考集，P 帧片头的短期标志写 0、参考集由硬件按
 *   0x3C8～0x3D4 直接写在片头（P 帧一个负向参考，在第 0x3CC 的使用位与张数）；
 *   去块覆盖位与两个偏移、关闭位写 0；TMVP 关，0x374 的两位写 0，0x29C、0x2A0
 *   照 MPP 给本帧与参考帧各自的同位运动矢量缓冲地址。
 * - 地址：输入三个（NV12 的第二、三笔都是色度起点）、重建写的头与体、参考读的
 *   头与体、同位运动矢量的写与读、缩略帧写与读、码流的四笔。体是头加 FBC 头的
 *   长度。帧内帧（IDR 与 I）不读参考，参考读、同位运动矢量读与缩略帧读都指向
 *   本帧，不写 0 地址。
 * - 运动搜索：粗搜索范围 384 × 256 起步，随图像收缩（细搜索固定 7 × 5，帧号差
 *   1）；缓存的 RAM 高度、宽度与行缓冲宽度照厂商提交前的重算，行缓冲覆盖整行
 *   CTU；预测运动矢量的范围 P 帧 5 × 5、I 帧 0，候选 2 个。
 * - 码率段固定 QP：九个 QP 调整量与九个偏差阈值写 0，八个 ROI 区的 QP 上下限都
 *   写本帧的 QP、QP 图的模式写 0；0x350～0x358 的三个寄存器与 H.264 固定 QP
 *   同一口径（开关 0、QP 上下限都是本帧 QP、目标位数 0）。有码率出参时这 15 条
 *   取 venc_rc_hw_params_h265 的出参，帧 QP 与码率决定是同一个。
 * - 看门狗与控制段随共用函数：时限按编码宽高（8 对齐后）的像素数分四档。
 *
 * 本层不分配内存、不写日志、没有全局可写状态；入参超出范围时返回原因码，出参
 * 给出字段名与取值，由调用方写拒绝原因。
 */

/* 输入 NV12 的色度格式号，写 0x318 的 src_cfmt。 */
#define VENC_H265_SRC_CFMT_NV12             6u

/* 运动搜索的粗搜索范围上限（32 像素块）与细搜索的固定范围（同 MPP 的写法）。 */
#define VENC_H265_ME_RME_H                  7u
#define VENC_H265_ME_RME_V                  5u

/* 每帧写表的原因码：本层检查入参，内核的核对另由 venc_wtab_check 给出。 */
#define VENC_H265_FRAME_OK                  0u
#define VENC_H265_FRAME_REJ_INPUT           1u   /* 入参的指针为空 */
#define VENC_H265_FRAME_REJ_TYPE            2u   /* 帧类型不是 IDR、P 或 I */
#define VENC_H265_FRAME_REJ_QP              3u   /* QP 大于 51，或码率出参的帧 QP 与本帧不同 */
#define VENC_H265_FRAME_REJ_RECN            4u   /* 重建帧的编号不是 0 或 1 */
#define VENC_H265_FRAME_REJ_STREAM          5u   /* 码流容量为 0 或上界越过 4 GiB */
#define VENC_H265_FRAME_REJ_ADDRESS         6u   /* 地址加上一段长度越过 4 GiB */
#define VENC_H265_FRAME_REJ_BUFFER          7u   /* 写表已满 */
#define VENC_H265_FRAME_REJ_ROI             8u   /* ROI 的地址为 0、未按 8 字节对齐，或八个区的上下限越界 */
#define VENC_H265_FRAME_REJ_TOTAL           9u

/* 每帧写表的出参：Code 与返回值相同；Field 是字段名（"frame.type"、"qp"、
 * "rc.pic_qp"、"recn.index"、"stream.cap" 等），Value 是该字段的取值或当时的
 * 条目数。 */
typedef struct VENC_H265_FRAME_ERROR {
   uint32_t     Code;
   const char  *Field;
   uint32_t     Value;
} VENC_H265_FRAME_ERROR;

/*
 * 按一帧的输入把控制段、基础段、码率段的固定 QP 取值与 OSD 的八个地址追加到
 * Priv。Priv 由调用方用 venc_wtab_init 初始化，格式号为 VENC_WTAB_FMT_H265E；
 * 本层从 Priv->Count 之后追加。成功返回 VENC_H265_FRAME_OK；Err 可省（NULL）。
 */
uint32_t
venc_h265_frame_wtab (const VENC_H265_FRAME *In, VENC_WTAB_PRIV *Priv,
                      VENC_H265_FRAME_ERROR *Err);

/* 每帧写表原因码的短名（INPUT、TYPE、QP、BUFFER 等）；未知码返回 "?"。 */
const char *
venc_h265_frame_reason_name (uint32_t Code);

/*
 * 每帧的入口与结果。
 *
 * 入口每帧调用一次：按配置算出布局与参数集，把控制段与基础段的 98 条、调优段的
 * 1321 条追加到同一张写表，排序后按内核的规则核对一遍，再核对可写区段的 1419 个
 * 偏移都在表里（缺一个就按 TABLE 拒绝，不补 0）。通过时写表恰好 1419 条，每个
 * 偏移一次。IDR 帧另把 VPS、SPS 与 PPS 写在码流缓冲的开头，P 帧假定参数集已经
 * 在缓冲里。
 *
 * 结果在作业完成之后调用：拿内核读回的状态段判定成败，判定次序与 H.264 相同
 * （同一组状态寄存器 0x02C、0x4000、0x402C）。通过时给出本帧码流的总长度并推进
 * 序列状态；不通过时写原因，序列状态不动，调用方可以重试同一帧。
 *
 * 序列状态由调用方保存并传进传出，库本身没有跨帧状态。IDR 帧写进片头的 POC 由
 * 库按规范写 0，入参的不看；P 帧与 I 帧要求 HaveIdr 为 1（没有通过判定的 IDR
 * 就没有参考帧，硬件会读未初始化的重建缓冲；码流也须从 IDR 开始），POC 在 65536
 * 以内（回绕到 0 之后仍然可以编）。
 */

/*
 * 一帧写出的三个 NAL 头取值（H.265 表 7-1）：IDR 帧取 IDR_W_RADL，P 帧取 TRAIL_R，
 * 非 IDR 的帧内帧取 CRA_NUT（D3D12 视频编码规范为 HEVC 的 I 帧给出的取值）。CRA 是
 * 随机访问点：片头有 no_output_of_prior_pics_flag（写 0）与 POC 低位、短期参考集
 * （写空集，7.3.6.1），本帧之后的帧只参考它或它之后的帧。
 */
#define VENC_H265_NAL_IDR_W_RADL            19u
#define VENC_H265_NAL_TRAIL_R               1u
#define VENC_H265_NAL_CRA_NUT               21u

/* 帧类型对应的 NAL 类型（帧类型须已核过）。 */
static inline uint32_t
venc_h265_nal_type (uint32_t FrameType)
{
   if (FrameType == VENC_H265_FRAME_IDR)
      return VENC_H265_NAL_IDR_W_RADL;
   if (FrameType == VENC_H265_FRAME_I)
      return VENC_H265_NAL_CRA_NUT;
   return VENC_H265_NAL_TRAIL_R;
}

/*
 * 序列状态，由调用方在两帧之间保存，初值全 0。Poc 写片头的
 * slice_pic_order_cnt_lsb（16 位，按 65536 回绕，回绕后的 0 是合法的值）；
 * RecnIndex 是 0 或 1，指出本帧写哪一份重建帧，另一份由 P 帧读作参考。HaveIdr
 * 由结果判定在 IDR 帧通过后置 1：为 0 时序列里还没有可参考的帧，P 帧与 I 帧按
 * 原因拒绝。
 */
typedef struct VENC_H265_SEQ {
   uint32_t     Poc;             /* slice_pic_order_cnt_lsb，按 65536 回绕 */
   uint32_t     RecnIndex;       /* 本帧写哪一份重建帧：0 或 1 */
   uint32_t     HaveIdr;         /* 1 = 序列里已有通过结果判定的 IDR 帧 */
} VENC_H265_SEQ;

/*
 * 一帧的片头字段，供探针把码流解析回来逐项比较。片头里没有 frame_num 与
 * idr_pic_id（HEVC 用 POC 排序）；SliceQpDelta 是片头的 slice_qp_delta，等于
 * Qp 减 PPS 的 pic_init_qp（26）。
 */
typedef struct VENC_H265_SLICE {
   uint32_t     NalType;         /* 19 = IDR_W_RADL、1 = TRAIL_R */
   uint32_t     SliceType;       /* 2 = I 片、1 = P 片 */
   uint32_t     PocLsb;          /* slice_pic_order_cnt_lsb */
   uint32_t     Qp;              /* 本帧的 QP（PPS 的 26 加偏移） */
   int32_t      SliceQpDelta;    /* Qp − 26 */
} VENC_H265_SLICE;

/*
 * 一帧的入口入参。宽度、高度、profile、level 下限、QP 与帧类型是配置；
 * LevelMin 为 0 时 level 只按尺寸取（venc_h265_level_select）；Seq 是调用方
 * 保存的序列状态；其余是各块的 GPU 地址与码流缓冲。
 *
 * SrcStride 是 NV12 输入亮度平面的行距（字节），布局要求它不小于宽、是 16 的
 * 倍数。SrcChroma 由调用方给出（等于 SrcLuma 加布局的 ChromaStart）。StreamCpu
 * 是码流缓冲可写的 CPU 指针，IDR 帧要写参数集，P 帧可以给 NULL。ResvStart 与
 * ResvSize 是本进程的预留区，传给本地核对；没有预留区时 ResvSize 写 0。
 *
 * Layout、Ps、Priv 是库写出结果的存储，由调用方分配，都不能省：布局与参数集的
 * 字段留给调用方在结果判定与下一帧复用，写表就是提交私有数据本身。
 *
 * Rc 可省：不为 NULL 时帧 QP 取 Rc->Qp（Qp 不看），帧类型须与 FrameType 相同，
 * 码率段按 venc_rc_hw_params_h265 与布局的 CTU 数写；为 NULL 时与不开码率控制
 * 的写法逐字节相同。
 */
typedef struct VENC_H265_ENCODE {
   uint32_t          Width;
   uint32_t          Height;
   uint32_t          Profile;   /* 1（Main） */
   uint32_t          LevelMin;  /* level 的下限，0 或十三档之一 */
   uint32_t          FrameType; /* VENC_H265_FRAME_IDR、_P 或 _I */
   uint32_t          Qp;        /* 0～51 */
   VENC_H265_SEQ     Seq;
   uint32_t          SrcLuma;
   uint32_t          SrcChroma;
   uint32_t          SrcStride;
   uint32_t          Recn[2];
   uint32_t          Thumb[2];
   uint32_t          Cmv[2];    /* 两份同位运动矢量缓冲的起点 */
   uint32_t          Stream;
   uint8_t          *StreamCpu;
   uint32_t          StreamCap;
   uint64_t          ResvStart;
   uint64_t          ResvSize;
   VENC_H265_LAYOUT *Layout;
   VENC_H265_PS     *Ps;
   VENC_WTAB_PRIV   *Priv;
   const VENC_RC_FRAME *Rc;     /* 码率控制的决定（venc_rc_frame_start 的出参）；NULL = 按 Qp 固定 */
} VENC_H265_ENCODE;

/* 一帧的出参：参数集长度、片头字段、写表的条数与 POC 的回绕模。HeaderLen 是
 * IDR 帧写在码流开头的字节数（VPS、SPS 与 PPS），P 帧为 0；FrameBytes 只在
 * 结果判定通过之后有意义；MaxPocLsb 是 65536，供结果判定推进序列状态。 */
typedef struct VENC_H265_OUT {
   uint32_t          HeaderLen;
   uint32_t          FrameBytes;
   uint32_t          EntryCount;    /* 写表条数，通过时为 1419 */
   uint32_t          AddressCount;  /* 带地址标志的条数 */
   uint32_t          MaxPocLsb;     /* 65536：log2_max_pic_order_cnt_lsb 是 16 */
   VENC_H265_SLICE   Slice;
} VENC_H265_OUT;

/* 每帧入口的原因码。Layout、Ps、Frame、Table、RC 五类另把内层的码放在 Inner
 * 里（RC 一类是 venc_rc.h 的原因码）。外部参数集的拒绝也按 PS 报：外部参数集就是
 * 宿主写的那份参数集，内层码是 VENC_H265_EXT_*。 */
#define VENC_H265_BUILD_OK                  0u
#define VENC_H265_BUILD_REJ_INPUT           1u   /* 入参的指针为空 */
#define VENC_H265_BUILD_REJ_LAYOUT          2u   /* 布局拒绝 */
#define VENC_H265_BUILD_REJ_PS              3u   /* 参数集拒绝（含外部参数集） */
#define VENC_H265_BUILD_REJ_TYPE            4u   /* 帧类型不是 IDR、P 或 I */
#define VENC_H265_BUILD_REJ_QP              5u   /* QP 大于 51 */
#define VENC_H265_BUILD_REJ_SEQ             6u   /* POC 与参考帧的 POC 越界，或 P 帧之前没有通过判定的 IDR */
#define VENC_H265_BUILD_REJ_STREAM_MIN      7u   /* 码流容量小于布局的最小值 */
#define VENC_H265_BUILD_REJ_STREAM_HDR      8u   /* IDR 帧没有可写的 CPU 指针 */
#define VENC_H265_BUILD_REJ_FRAME           9u   /* 控制段与基础段的入参检查 */
#define VENC_H265_BUILD_REJ_TABLE           10u  /* 写表本地核对未通过，或有可写偏移没写 */
#define VENC_H265_BUILD_REJ_RC              11u  /* 码率出参与本帧不符，或码率段的取值被拒 */
#define VENC_H265_BUILD_REJ_TOTAL           12u

/* 入口的出参：Code 与返回值相同；Field 是字段名（"width"、"stream.cap" 等），
 * Value 是该字段的取值或条目数；Inner 是 Layout、Ps、Frame、Table、RC 五类的
 * 内层原因码，其余为 0；Detail 是写表核对失败时的寄存器偏移，其余为 0。写表缺可
 * 写偏移时由 venc_wtab_finish 的整表齐备一步拒绝：Field 是 "entry.full_table"、
 * Inner 是 VENC_WTAB_REJ_FORMAT、Detail 是缺的第一个偏移。 */
typedef struct VENC_H265_BUILD_ERROR {
   uint32_t     Code;
   const char  *Field;
   uint32_t     Value;
   uint32_t     Inner;
   uint32_t     Detail;
} VENC_H265_BUILD_ERROR;

/*
 * 按一帧的入参算出写表（写到 In->Priv），IDR 帧另写参数集。成功返回
 * VENC_H265_BUILD_OK，Out 给出条数与片头字段；Err 可省（NULL）。被拒时
 * In->Priv 的内容不作数，码流缓冲不写。
 */
uint32_t
venc_h265_build (const VENC_H265_ENCODE *In, VENC_H265_OUT *Out,
                 VENC_H265_BUILD_ERROR *Err);

/* 入口原因码的短名（INPUT、LAYOUT、SEQ、TABLE 等）；未知码返回 "?"。 */
const char *
venc_h265_build_reason_name (uint32_t Code);

/*
 * 结果判定的入参：内核在作业完成或失败时读回的三个状态寄存器与本帧的码流容量。
 * Status 是 0x02C（bit0 完成、bit2 安全清除完成、bit4～bit9 是错误位）；
 * StreamBytes 是 0x4000（本次写出的字节数）；WritePtr 是 0x402C（bit0 是溢出位）；
 * StreamCap 与入口的容量相同。
 */
typedef struct VENC_H265_STATUS {
   uint32_t     Status;
   uint32_t     StreamBytes;
   uint32_t     WritePtr;
   uint32_t     StreamCap;
} VENC_H265_STATUS;

/* 结果判定的原因码。判定次序就是下面的次序，与 H.264 的同一组取值。 */
#define VENC_H265_FINISH_OK                 0u
#define VENC_H265_FINISH_REJ_INPUT          1u   /* 入参的指针为空，或 Out 不是入口通过后的出参 */
#define VENC_H265_FINISH_REJ_INCOMPLETE     2u   /* 0x02C 没有 bit0 */
#define VENC_H265_FINISH_REJ_ERROR          3u   /* 0x02C 有错误位 */
#define VENC_H265_FINISH_REJ_LENGTH_ZERO    4u   /* 0x4000 为 0 */
#define VENC_H265_FINISH_REJ_LENGTH_MAX     5u   /* 参数集长度加 0x4000 超过容量 */
#define VENC_H265_FINISH_REJ_OVERFLOW       6u   /* 0x402C 的 bit0 为 1 */
#define VENC_H265_FINISH_REJ_TOTAL          7u

/* 结果判定的出参：Code 与返回值相同；Field 是字段名（"status.reg"、
 * "status.length"、"status.writeptr"）；Value 是寄存器的读数或字节数；Bits 是
 * 0x02C 的错误位（其余原因为 0）；Limit 是判定用到的容量。 */
typedef struct VENC_H265_FINISH_ERROR {
   uint32_t     Code;
   const char  *Field;
   uint32_t     Value;
   uint32_t     Bits;
   uint32_t     Limit;
} VENC_H265_FINISH_ERROR;

/*
 * 按状态读数判定本帧：0x02C 有 bit0 且没有错误位；0x4000 非 0 且参数集长度加它
 * 不超过容量；0x402C 没有溢出位。通过时 Out->FrameBytes 写本帧码流的总长度
 *（参数集长度加 0x4000），并推进 Seq：交换重建帧的编号，POC 加一（按 Out 的
 * MaxPocLsb 回绕）；IDR 帧推进成 IDR 之后的第一帧（POC 1），并置 HaveIdr。
 * 不通过时写原因，Seq 不动。Err 可省（NULL）。
 */
uint32_t
venc_h265_finish (const VENC_H265_STATUS *Status, VENC_H265_OUT *Out,
                  VENC_H265_SEQ *Seq, VENC_H265_FINISH_ERROR *Err);

/*
 * 把一帧的结果换成码率控制 venc_rc_frame_end 的入参：实际位数是本帧码流的总长度
 * （Out->FrameBytes，IDR 帧含参数集）乘 8；QP 和是内核读回的 0x400C（各块 QP
 * 之和），原样传入；块数是编码尺寸里的 8×8 块数（CodedW / 8 × CodedH / 8），与
 * H.264 的 16×16 宏块数不同。Out 须是 venc_h265_finish 通过后的出参
 * （FrameBytes 非 0）。成功返回 VENC_H265_FINISH_OK；Err 可省。
 */
uint32_t
venc_h265_rc_result (const VENC_H265_OUT *Out, const VENC_H265_LAYOUT *Layout,
                     uint32_t QpSum, VENC_RC_RESULT *Res,
                     VENC_H265_FINISH_ERROR *Err);

/* 结果判定原因码的短名（INPUT、INCOMPLETE、ERROR、LENGTH_ZERO 等）；未知码
 * 返回 "?"。 */
const char *
venc_h265_finish_reason_name (uint32_t Code);

/* ---- 外部参数集入口 ---- */

/*
 * 外部参数集入口：参数集由调用方（宿主）写在码流缓冲的开头，驱动只写片的 NAL。
 *
 * D3D12 视频编码规定宿主按 API 的载荷写出整条码流，包括 VUI、VPS、SPS、PPS 与片头
 * 之外的各层头；库因此不写参数集，片的 NAL 从调用方给的起点开始写，结果的字节数
 * 只是片 NAL 的字节数。调用方逐帧给出 POC、参考帧的 POC 与本帧读写哪几块重建帧，
 * 库不推进、不保存跨帧状态：同一组入参每次写出的写表相同。
 *
 * 与自写参数集的原入口相比，只有取值的来源不同：参数集的字段来自下面的
 * VENC_H265_EXT_PS，POC 与参考来自本帧的入参。写表的算法、两层写表函数与本地核对
 * 是同一份，所以同一帧同一组字段时两条路径的写表相同。
 *
 * 参数集的期望值由 D3D12 规范第 6.0.1 节给出（strong_intra_smoothing_enabled_flag 0、
 * pps_slice_chroma_qp_offsets_present_flag 1、pps_loop_filter_across_slices_enabled_flag
 * 按配置标志、lists_modification_present_flag 按有无修改、其余的固定值见下表）；
 * 本层只核范围与硬件固定的九项，取值由调用方的换算给出。
 */

/*
 * 调用方给出的参数集字段：字段名与 SPS、PPS 的语法元素同名，取值的单位与规范一致。
 * 前五项、AmpEnabled 与 POC 位宽按调用方给，其余是硬件与宿主必须一致的部分：只有
 * 编码宽高、一个 CU 尺寸与一个 TU 尺寸的组合、变换层次深度 0/0 与几个关掉的工具。
 *
 * AmpEnabled 两种取值都收，只写进参数集：VEPU580 的帧间 CU 只用 PART_2Nx2N（每个 CTU
 * 85 个 PU，正好是 CU64、4 个 CU32、16 个 CU16、64 个 CU8 各一个 PU [参考:
 * ext-src/rk3588-trm/text/part1-ch05-vpu.txt 第 5.6.8.3.1 节
 * ROI_FMV_STRUCT "Each CTU has 85 PUs"]；硬件没有分区方式的开关，MPP 也不把
 * amp_enabled_flag 交给编码寄存器 [参考: ext-src/rockchip-mpp/mpp/
 * hal/rkenc/h265e/hal_h265e_vepu580.c 的 vepu580_h265_set_slice_regs]），而 H.265 表 9-45 里 PART_2Nx2N 的 part_mode 码字
 * 在 amp_enabled_flag 为 0 与 1 时都是 "1"，帧内的 part_mode 与此标志无关。所以两种
 * 取值下硬件写出的码流相同，按应用写的 SPS 都能正确解。
 */
typedef struct VENC_H265_EXT_PS {
   uint32_t     Profile;                     /* general_profile_idc：只收 1 */
   uint32_t     CodedWidth;                  /* 宿主 SPS 的 pic_width_in_luma_samples */
   uint32_t     CodedHeight;                 /* 宿主 SPS 的 pic_height_in_luma_samples */
   uint32_t     Log2MaxPocLsbMinus4;         /* 0～12 */
   uint32_t     SaoEnabled;                  /* sample_adaptive_offset_enabled_flag */
   uint32_t     LoopFilterAcrossSlices;      /* pps_loop_filter_across_slices_enabled_flag */
   uint32_t     SliceChromaQpOffsetsPresent; /* pps_slice_chroma_qp_offsets_present_flag */
   uint32_t     ListsModificationPresent;    /* lists_modification_present_flag */
   uint32_t     StrongIntraSmoothing;        /* strong_intra_smoothing_enabled_flag */
   uint32_t     Log2MinCbMinus3;             /* 只收 0（8×8） */
   uint32_t     Log2DiffMaxMinCb;            /* 只收 3（64×64） */
   uint32_t     Log2MinTbMinus2;             /* 只收 0（4×4） */
   uint32_t     Log2DiffMaxMinTb;            /* 只收 3（32×32） */
   uint32_t     MaxTrDepthInter;             /* 只收 VENC_H265_MAX_TR_DEPTH */
   uint32_t     MaxTrDepthIntra;             /* 同上 */
   uint32_t     AmpEnabled;                  /* amp_enabled_flag：0 或 1（见下） */
   uint32_t     LongTermRefsPresent;         /* 只收 0 */
   uint32_t     TransformSkip;               /* 只收 0 */
   uint32_t     ConstrainedIntraPred;        /* 只收 0 */
   uint32_t     PpsId;                       /* slice_pic_parameter_set_id：0～63 */
} VENC_H265_EXT_PS;

/* 外部参数集的原因码。1～7 是配置检查的 VENC_H265_CFG_REJ_*，与布局、参数集同一套；
 * 8 起是外部参数集自己的。判定的次序就是下表的次序。 */
#define VENC_H265_EXT_OK                   VENC_H265_CFG_OK
#define VENC_H265_EXT_REJ_CODED_SIZE       8u   /* 编码宽高与库的（按 8 对齐）不等 */
#define VENC_H265_EXT_REJ_LOG2             9u   /* POC 位宽减 4 大于 12 */
#define VENC_H265_EXT_REJ_FIXED            10u  /* 硬件固定的九项之一不是规定值 */
#define VENC_H265_EXT_REJ_PPS_ID           11u  /* PpsId 大于 63 */
#define VENC_H265_EXT_REJ_FLAG             12u  /* 六个 0/1 字段任一大于 1 */
#define VENC_H265_EXT_REJ_TOTAL            13u

/* 外部参数集的出参：Code 与返回值相同；Field 是字段名（"pic_width_in_luma_samples"、
 * "sample_adaptive_offset_enabled_flag" 等），Value 是该字段的取值。 */
typedef struct VENC_H265_EXT_ERROR {
   uint32_t     Code;
   const char  *Field;
   uint32_t     Value;
} VENC_H265_EXT_ERROR;

/*
 * 按调用方的字段核对并填出一份参数集。Ext 与 Ps 都不能省。宽、高、profile 先按
 * venc_h265_check_config 判（1～7），其余字段按次序判：编码宽高（与库按 8 对齐的
 * 尺寸比较）、POC 位宽、硬件固定的九项（两个 CU、两个 TU 的尺寸、两个变换层次
 * 深度、长期参考、变换跳过、受限帧内预测）、PPS 编号、六个 0/1 字段（前五项与
 * AmpEnabled）。
 *
 * 填出的 Ps 先取 venc_h265_ps_init 的缺省字段（level 只按尺寸取），再换成调用方的
 * 六个 0/1 字段与 POC 位宽、PPS 编号；VpsLen、SpsLen、PpsLen 写 0：外部参数集入口不写参数集
 * 字节。编码宽高的核对是为了宿主与硬件按同一尺寸编：宿主的 SPS 是
 * align(宽, 子区域块) 的值，VEPU580 按 8 对齐，两者不等时边界上的 CU 划分不同、
 * 码流按错误的尺寸解。
 *
 * 返回 VENC_H265_EXT_OK 或原因码；Err 可省（NULL）。被拒时 Ps 全为 0。
 */
uint32_t
venc_h265_ext_ps (const VENC_H265_EXT_PS *Ext, uint32_t Width, uint32_t Height,
                  VENC_H265_PS *Ps, VENC_H265_EXT_ERROR *Err);

/* 外部参数集原因码的短名（CODED_SIZE、LOG2、FIXED 等）；未知码返回 "?"。 */
const char *
venc_h265_ext_reason_name (uint32_t Code);

/*
 * 外部参数集入口的一帧入参。Width、Height 与 SrcStride 是配置（布局由它算）；
 * Ps 是调用方给出的参数集字段，PsOut 是库按它填出的参数集（两者都不能省，PsOut
 * 留着给结果判定与下一帧复用）；Priv 是写表的存储。
 *
 * Poc 是完整的 POC，库按参数集的 POC 位宽取低位写片头（大于模的值也收）；
 * RefPoc 是 P 帧参考帧的完整 POC，库按它算参考集的 delta_poc_s0_minus1（要求
 * RefPoc 小于 Poc 且差不超过 32768，7.4.8）。帧内帧（IDR 与 I）的参考集是空集，
 * RefPoc 不看。
 *
 * NonRef 为 1 表示本帧不作参考（P 帧与 I 帧可以）；FrameType 为 IDR 时给 1 按帧
 * 类型拒绝。RecnWrite、ThumbWrite、CmvWrite 是本帧写的重建帧、缩略帧与同位运动
 * 矢量缓冲，RecnRef、ThumbRef、CmvRef 是参考读的那三块（帧内帧不看后三项）。
 *
 * Stream 是缓冲地址加本帧的 FrameStartOffset：参数集由调用方写在它之前。因此本帧的
 * HeaderLen 恒为 0，StreamCap 只要求非 0 且上界不越过 4 GiB，不按布局的 StreamMin
 * 判：码流缓冲的大小由宿主定，容量不够由硬件的溢出位报出（结果判定按 OVERFLOW 与
 * LENGTH_MAX 拒绝）。Rc 与 VENC_H265_ENCODE.Rc 相同，可省。
 *
 * Roi 可省：给出时本帧开 ROI，写表把两块缓冲的地址写进 0x02C8 与 0x02CC（带地址
 * 标志），0x0300 的 roi_en、0x0390 的 roi_qp_en 与 0x103C 的 qpmap_mode 置 1。码率
 * 控制开时八个区的 QP 上下限仍取码率出参；不开时取 Roi 的两个值。
 */
typedef struct VENC_H265_ENCODE_EXT {
   uint32_t          Width;
   uint32_t          Height;
   const VENC_H265_EXT_PS *Ps;    /* 调用方给出的参数集字段 */
   uint32_t          FrameType;   /* VENC_H265_FRAME_IDR、_P 或 _I */
   uint32_t          NonRef;      /* 1 = 本帧不作参考 */
   uint32_t          Qp;          /* 0～51 */
   uint32_t          Poc;         /* 完整的 POC，写片头时按参数集的位宽取低位 */
   uint32_t          RefPoc;      /* P 帧参考帧的完整 POC */
   uint32_t          SrcLuma;
   uint32_t          SrcChroma;
   uint32_t          SrcStride;
   uint32_t          RecnWrite;   /* 本帧写的重建帧 */
   uint32_t          ThumbWrite;  /* 本帧写的缩略帧 */
   uint32_t          CmvWrite;    /* 本帧写的同位运动矢量缓冲 */
   uint32_t          RecnRef;     /* 参考读的重建帧（帧内帧不看） */
   uint32_t          ThumbRef;    /* 参考读的缩略帧（帧内帧不看） */
   uint32_t          CmvRef;      /* 参考读的同位运动矢量缓冲（帧内帧不看） */
   uint32_t          Stream;      /* 码流缓冲的起点加本帧的 FrameStartOffset */
   uint32_t          StreamCap;
   uint64_t          ResvStart;
   uint64_t          ResvSize;
   VENC_H265_LAYOUT *Layout;
   VENC_H265_PS     *PsOut;       /* 库填出的参数集 */
   VENC_WTAB_PRIV   *Priv;
   const VENC_RC_FRAME *Rc;
   const VENC_ROI   *Roi;         /* ROI 配置块的地址与八个区的 QP 上下限；NULL = 不开 */
} VENC_H265_ENCODE_EXT;

/*
 * 外部参数集入口：按一帧的入参算出写表（写到 In->Priv）与参数集（写到 In->PsOut），
 * 不写参数集字节。成功返回 VENC_H265_BUILD_OK，Out 给出条数、片头字段与 POC 的模；
 * Err 可省（NULL）。被拒时 In->Priv 的内容不作数，码流缓冲不写。
 *
 * 判定的次序：入参的指针 → 布局 → 外部参数集（原因码是 VENC_H265_BUILD_REJ_PS，
 * 内层码是 VENC_H265_EXT_*） → 帧类型与 NonRef → QP 与码率出参 → POC 与参考帧的
 * POC → 码率段的取值 → 两层写表、排序与本地核对、全覆盖判定。原因码与
 * venc_h265_build 共用一套。
 */
uint32_t
venc_h265_build_ext (const VENC_H265_ENCODE_EXT *In, VENC_H265_OUT *Out,
                     VENC_H265_BUILD_ERROR *Err);

/*
 * 外部参数集入口的结果判定：判定的次序、原因码与 venc_h265_finish 相同，通过时
 * Out->FrameBytes 是 0x4000 的读数（本入口的 HeaderLen 为 0，结果不含参数集长度）。
 *
 * 库不推进任何序列状态，也不接收序列状态：POC 与重建帧由调用方逐帧给。
 * 码率的结果换算照用 venc_h265_rc_result。Err 可省（NULL）。
 */
uint32_t
venc_h265_finish_ext (const VENC_H265_STATUS *Status, VENC_H265_OUT *Out,
                      VENC_H265_FINISH_ERROR *Err);

/* ---- 解码图像缓冲的参考核对（venc_h265_dpb.c） ---- */

/*
 * 与 API 无关：入参是本节的中立结构，前端各自把 API 的结构换过来（目前只有 D3D12
 * 前端，换算在 src/panfrost/d3d12/d3d12_video_enc_map.c，它再把本节的原因码换回
 * 自己的原因码）。出参的 Field 沿用 D3D12 结构字段名的式样。
 */
#define VENC_H265_DPB_OK         0u
#define VENC_H265_DPB_REJ_INPUT  1u   /* 入参指针为空 */
#define VENC_H265_DPB_REJ_REF    2u   /* P 帧的参考已不在解码图像缓冲里 */

/* 出参：Code 与返回值相同；Field 是字段名，Value 是该字段的取值。 */
typedef struct VENC_H265_DPB_ERROR {
   uint32_t     Code;
   const char  *Field;
   uint32_t     Value;
} VENC_H265_DPB_ERROR;

/*
 * HEVC 解码图像缓冲里还留着、可以被下一帧参考的图（H.265 8.3.2）。本库每帧写出的
 * 短期参考集：帧内帧（IDR 与 CRA）是空集，P 帧只有它参考的那一张；不在本帧参考集
 * 里的图在解码本帧时被标为"不作参考"，此后不能再被参考。因此解完一帧之后能被参考
 * 的只有两张：本帧参考集里的那一张（P 帧的 RefPoc）与本帧自己（作参考时）。
 * 下一帧的参考不在其中时码流不成立，例如 CRA 之后的 P 帧参考 CRA 之前的图
 *（8.3.2："When the current picture is a trailing picture, there shall be no
 * picture in the RPS that precedes the associated IRAP picture in output order or
 * decoding order."），或参考一张不作参考的帧。
 *
 * 状态由调用方按执行次序在两帧之间保存（D3D12 前端是 `d3d12_video_enc` 的
 * hevc_dpb），初值全 0（还没有可参考的图）。
 */
typedef struct VENC_H265_DPB {
   uint32_t     Count;                      /* Poc 里有效的项数：0～2 */
   uint32_t     Poc[2];                     /* 可被参考的图的完整 POC */
} VENC_H265_DPB;

/* 参考核对读的那几项（一帧换算结果的子集）。 */
typedef struct VENC_H265_REF_PIC {
   uint32_t     FrameType;                  /* VENC_H265_FRAME_IDR、_P 或 _I */
   uint32_t     NonRef;                     /* 1 = 本帧不作参考 */
   uint32_t     Poc;                        /* 完整的 POC */
   uint32_t     RefPoc;                     /* P 帧参考帧的完整 POC；帧内帧为 0 */
} VENC_H265_REF_PIC;

/* 核对一帧的参考：帧内帧通过；P 帧的 RefPoc 须在 Dpb 里，不在时按 REF 拒绝，字段
 * 写 RefPictureOrderCountNumber、取值写 RefPoc。Dpb 或 Frame 为空按 INPUT 拒绝（字段
 * "dpb"）。Dpb 不改。Err 可省（NULL）。 */
uint32_t
venc_h265_dpb_check (const VENC_H265_DPB *Dpb, const VENC_H265_REF_PIC *Frame,
                     VENC_H265_DPB_ERROR *Err);

/* 一帧编成之后推进 Dpb：清空，P 帧放进 RefPoc，本帧作参考时放进本帧的 POC。Dpb 或
 * Frame 为空时不做事。 */
void
venc_h265_dpb_next (VENC_H265_DPB *Dpb, const VENC_H265_REF_PIC *Frame);

#endif /* VENC_H265_H */
