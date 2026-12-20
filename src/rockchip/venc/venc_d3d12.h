/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-D12V-ENCX

/*
 * D3D12 视频编码的枚举到本库入参的换算。
 *
 * D3D12 视频编码把配置分成几组枚举：profile、level、tier、帧类型、CU 与 TU 的
 * 尺寸、去块方式、直接预测方式、码率模式、配置标志与子区域方式。本文件把这些
 * 取值另定成 VENC_D3D12_* 常量，并提供两组纯函数：一组把 D3D12 的配置换算成
 * 外部参数集入口的字段（venc_d3d12_h264_ps、venc_d3d12_hevc_ps），一组把图像
 * 控制换算成每帧入口的字段（venc_d3d12_h264_frame、venc_d3d12_hevc_frame）；
 * 另有 level 与码率模式的换算函数。
 *
 * 常量不引用 D3D12 的枚举：本库在普通 x64 单测档、ARM64 档与编码探针里都要编，
 * 那些档的 INCLUDE 里没有 d3d12umddi.h。每个常量的注释写出 D3D12 头里的枚举名，
 * 由 D3D12 前端（d12v-enc）在编译期断言两边相等。没有 WDK 头，头文件也不包含
 * 任何系统头之外的依赖。
 *
 * 每个换算函数在入参不受支持时返回原因码，出参给出字段名与取值；d12v-ddi 的
 * 能力回答与 d12v-enc 的建编码器调同一组函数，支持的判定只有这一份。函数不分配
 * 内存、不写日志、没有全局可写状态。
 */

#ifndef VENC_D3D12_H
#define VENC_D3D12_H

#include <stdint.h>

#include "venc_h264.h"
#include "venc_h265.h"

/* ---- 常量 ---- */

/* H.264 profile，对应 D3D12DDI_VIDEO_ENCODER_PROFILE_H264_0080（MAIN、HIGH、
 * HIGH_10）。 */
#define VENC_D3D12_H264_PROFILE_MAIN      0u
#define VENC_D3D12_H264_PROFILE_HIGH      1u
#define VENC_D3D12_H264_PROFILE_HIGH_10   2u

/* H.264 level，对应 D3D12DDI_VIDEO_ENCODER_LEVELS_H264_0080（0～19）。数值是
 * 枚举的序号，换算成 level_idc 的对照表在 venc_d3d12.c 里。 */
#define VENC_D3D12_H264_LEVEL_1           0u
#define VENC_D3D12_H264_LEVEL_1B          1u
#define VENC_D3D12_H264_LEVEL_11          2u
#define VENC_D3D12_H264_LEVEL_12          3u
#define VENC_D3D12_H264_LEVEL_13          4u
#define VENC_D3D12_H264_LEVEL_2           5u
#define VENC_D3D12_H264_LEVEL_21          6u
#define VENC_D3D12_H264_LEVEL_22          7u
#define VENC_D3D12_H264_LEVEL_3           8u
#define VENC_D3D12_H264_LEVEL_31          9u
#define VENC_D3D12_H264_LEVEL_32          10u
#define VENC_D3D12_H264_LEVEL_4           11u
#define VENC_D3D12_H264_LEVEL_41          12u
#define VENC_D3D12_H264_LEVEL_42          13u
#define VENC_D3D12_H264_LEVEL_5           14u
#define VENC_D3D12_H264_LEVEL_51          15u
#define VENC_D3D12_H264_LEVEL_52          16u
#define VENC_D3D12_H264_LEVEL_6           17u
#define VENC_D3D12_H264_LEVEL_61          18u
#define VENC_D3D12_H264_LEVEL_62          19u

/* HEVC profile，对应 D3D12DDI_VIDEO_ENCODER_PROFILE_HEVC_0080（MAIN、MAIN10）。 */
#define VENC_D3D12_HEVC_PROFILE_MAIN      0u
#define VENC_D3D12_HEVC_PROFILE_MAIN10    1u

/* HEVC tier，对应 D3D12DDI_VIDEO_ENCODER_TIER_HEVC_0080（MAIN、HIGH）。 */
#define VENC_D3D12_HEVC_TIER_MAIN         0u
#define VENC_D3D12_HEVC_TIER_HIGH         1u

/* HEVC level，对应 D3D12DDI_VIDEO_ENCODER_LEVELS_HEVC_0080（0～12）。 */
#define VENC_D3D12_HEVC_LEVEL_1           0u
#define VENC_D3D12_HEVC_LEVEL_2           1u
#define VENC_D3D12_HEVC_LEVEL_21          2u
#define VENC_D3D12_HEVC_LEVEL_3           3u
#define VENC_D3D12_HEVC_LEVEL_31          4u
#define VENC_D3D12_HEVC_LEVEL_4           5u
#define VENC_D3D12_HEVC_LEVEL_41          6u
#define VENC_D3D12_HEVC_LEVEL_5           7u
#define VENC_D3D12_HEVC_LEVEL_51          8u
#define VENC_D3D12_HEVC_LEVEL_52          9u
#define VENC_D3D12_HEVC_LEVEL_6           10u
#define VENC_D3D12_HEVC_LEVEL_61          11u
#define VENC_D3D12_HEVC_LEVEL_62          12u

/* 帧类型，对应 D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_H264_0080 与
 * D3D12DDI_VIDEO_ENCODER_FRAME_TYPE_HEVC_0080（两者同值）。 */
#define VENC_D3D12_FRAME_I                0u
#define VENC_D3D12_FRAME_P                1u
#define VENC_D3D12_FRAME_B                2u
#define VENC_D3D12_FRAME_IDR              3u

/* HEVC 的 CU 尺寸，对应 D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_0080_CUSIZE。 */
#define VENC_D3D12_HEVC_CU_8X8            0u
#define VENC_D3D12_HEVC_CU_16X16          1u
#define VENC_D3D12_HEVC_CU_32X32          2u
#define VENC_D3D12_HEVC_CU_64X64          3u

/* HEVC 的 TU 尺寸，对应 D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_TUSIZE_0082_0。 */
#define VENC_D3D12_HEVC_TU_4X4            0u
#define VENC_D3D12_HEVC_TU_8X8            1u
#define VENC_D3D12_HEVC_TU_16X16          2u
#define VENC_D3D12_HEVC_TU_32X32          3u

/* H.264 的去块方式，对应
 * D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_SLICES_DEBLOCKING_MODES_0082_0。
 * 枚举的取值就是片头 disable_deblocking_filter_idc 的 0、1、2；3～6 本库不支持。 */
#define VENC_D3D12_H264_DEBLOCK_ALL       0u
#define VENC_D3D12_H264_DEBLOCK_DISABLE_ALL 1u
#define VENC_D3D12_H264_DEBLOCK_SLICE_BOUNDARIES 2u

/* H.264 的直接预测方式，对应
 * D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_DIRECT_MODES_0080。本库只编 I
 * 片与 P 片，三种取值都收下，不影响寄存器。 */
#define VENC_D3D12_H264_DIRECT_DISABLED   0u
#define VENC_D3D12_H264_DIRECT_TEMPORAL   1u
#define VENC_D3D12_H264_DIRECT_SPATIAL    2u

/* 码率模式，对应 D3D12DDI_VIDEO_ENCODER_RATE_CONTROL_MODE_0080。 */
#define VENC_D3D12_RC_ABSOLUTE_QP_MAP     0u
#define VENC_D3D12_RC_CQP                 1u
#define VENC_D3D12_RC_CBR                 2u
#define VENC_D3D12_RC_VBR                 3u
#define VENC_D3D12_RC_QVBR                4u

/* 子区域方式，对应 D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_LAYOUT_MODE_0080。本库
 * 一帧一片，只收 FULL_FRAME。 */
#define VENC_D3D12_SUBREGION_FULL_FRAME   0u
#define VENC_D3D12_SUBREGION_BYTES        1u
#define VENC_D3D12_SUBREGION_SQUARE_ROWS  2u
#define VENC_D3D12_SUBREGION_UNIFORM_ROWS 3u
#define VENC_D3D12_SUBREGION_UNIFORM_FRAME 4u

/* H.264 的配置标志，对应 D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_H264_FLAG。 */
#define VENC_D3D12_H264_FLAG_CONSTRAINED_INTRAPREDICTION 0x1u
#define VENC_D3D12_H264_FLAG_ADAPTIVE_8X8_TRANSFORM      0x2u
#define VENC_D3D12_H264_FLAG_CABAC_ENCODING              0x4u
#define VENC_D3D12_H264_FLAG_REQUEST_INTRA_CONSTRAINED_SLICES 0x8u

/* HEVC 的配置标志，对应
 * D3D12DDI_VIDEO_ENCODER_CODEC_CONFIGURATION_HEVC_FLAG_0082_0。 */
#define VENC_D3D12_HEVC_FLAG_DISABLE_LOOP_FILTER_ACROSS_SLICES 0x1u
#define VENC_D3D12_HEVC_FLAG_REQUEST_INTRA_CONSTRAINED_SLICES  0x2u
#define VENC_D3D12_HEVC_FLAG_ENABLE_SAO_FILTER                 0x4u
#define VENC_D3D12_HEVC_FLAG_ENABLE_LONG_TERM_REFERENCES       0x8u
#define VENC_D3D12_HEVC_FLAG_USE_ASYMETRIC_MOTION_PARTITION    0x10u
#define VENC_D3D12_HEVC_FLAG_ENABLE_TRANSFORM_SKIPPING         0x20u
#define VENC_D3D12_HEVC_FLAG_USE_CONSTRAINED_INTRAPREDICTION   0x40u

/* 图像控制标志里的"本帧作参考"，对应
 * D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_FLAG_0080_USED_AS_REFERENCE_PICTURE。 */
#define VENC_D3D12_PIC_FLAG_USED_AS_REFERENCE 0x1u

/* H.264 图像控制编解码数据的标志，对应
 * D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_FLAG_0080 与 0099 的两个
 * 位：本库都不支持。 */
#define VENC_D3D12_H264_PIC_FLAG_REQUEST_INTRA_CONSTRAINED_SLICES 0x1u
#define VENC_D3D12_H264_PIC_FLAG_REQUEST_NUM_REF_IDX_OVERRIDE     0x2u

/* HEVC 图像控制编解码数据的标志，对应
 * D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_HEVC_FLAG_0082_0 与 0099 的两个
 * 位：本库都不支持。 */
#define VENC_D3D12_HEVC_PIC_FLAG_REQUEST_INTRA_CONSTRAINED_SLICES 0x1u
#define VENC_D3D12_HEVC_PIC_FLAG_REQUEST_NUM_REF_IDX_OVERRIDE     0x2u

/* ---- 原因码 ---- */

#define VENC_D3D12_OK                     0u
#define VENC_D3D12_REJ_INPUT              1u   /* 入参或出参的指针为空 */
#define VENC_D3D12_REJ_PROFILE            2u   /* profile 不是本库支持的一档 */
#define VENC_D3D12_REJ_LEVEL              3u   /* level 超出本库支持的范围 */
#define VENC_D3D12_REJ_TIER               4u   /* tier 不是 MAIN */
#define VENC_D3D12_REJ_FLAG               5u   /* 配置标志含不支持的位 */
#define VENC_D3D12_REJ_DIRECT             6u   /* 直接预测方式不是 0、1、2 */
#define VENC_D3D12_REJ_DEBLOCK            7u   /* 去块方式不是 0、1、2 */
#define VENC_D3D12_REJ_GOP                8u   /* GOP 的周期或长度位不受支持 */
#define VENC_D3D12_REJ_SUBREGION          9u   /* 子区域方式不是 FULL_FRAME */
#define VENC_D3D12_REJ_CU                 10u  /* CU 尺寸不是 8×8～64×64 */
#define VENC_D3D12_REJ_TU                 11u  /* TU 尺寸不是 4×4～32×32 */
#define VENC_D3D12_REJ_TR_DEPTH           12u  /* 变换层次深度不是 0/0 */
#define VENC_D3D12_REJ_FRAME_TYPE         13u  /* 帧类型不是 I、P 或 IDR */
#define VENC_D3D12_REJ_PIC_FLAG           14u  /* 图像控制标志含不支持的位 */
#define VENC_D3D12_REJ_REF                15u  /* 参考列表的个数不受支持，L0 的下标落在描述符表外，或 HEVC 的参考已不在解码图像缓冲里 */
#define VENC_D3D12_REJ_MARKING            16u  /* 参考标记或列表修改未开启、语法非法或超出硬件条数上限 */
#define VENC_D3D12_REJ_QP_MAP             17u  /* 图像控制带 QP 图 */
#define VENC_D3D12_REJ_TEMPORAL           18u  /* 时间层不是 0 */
#define VENC_D3D12_REJ_RC_MODE            19u  /* 码率模式不是 CQP、CBR、VBR */
#define VENC_D3D12_REJ_SESSION            20u  /* 本会话还没有 IDR，或长期参考的索引本会话没有建立 */
#define VENC_D3D12_REJ_TOTAL              21u

/* 换算的出参：Code 与返回值相同；Field 是 D3D12 结构的字段名（"profile"、
 * "MinLumaCodingUnitSize" 等），Value 是该字段的取值或读到的计数。 */
typedef struct VENC_D3D12_ERROR {
   uint32_t     Code;
   const char  *Field;
   uint32_t     Value;
} VENC_D3D12_ERROR;

/* 原因码的短名（PROFILE、CU、REF 等）；未知码返回 "?"。 */
const char *
venc_d3d12_reason_name (uint32_t Code);

/* ---- H.264 ---- */

/*
 * 编码配置里与参数集有关的部分：profile、level、三个配置枚举、GOP 中本库使用的
 * 字段与图像控制里的 PPS 编号。GOPLength 只在 PPicturePeriod 为 0（全帧内）时读，
 * 要求为 1；GOP 的三个 UCHAR 就是 SPS 的三个长度位与 POC 类型。
 */
typedef struct VENC_D3D12_H264_CONFIG {
   uint32_t     Profile;                    /* VENC_D3D12_H264_PROFILE_* */
   uint32_t     Level;                      /* VENC_D3D12_H264_LEVEL_* */
   uint32_t     ConfigurationFlags;         /* VENC_D3D12_H264_FLAG_* 的或 */
   uint32_t     DirectModeConfig;           /* VENC_D3D12_H264_DIRECT_* */
   uint32_t     DisableDeblockingFilterConfig; /* VENC_D3D12_H264_DEBLOCK_* */
   uint32_t     SubregionLayoutMode;        /* VENC_D3D12_SUBREGION_*，只收 FULL_FRAME */
   uint32_t     GOPLength;                  /* GOP 的长度：PPicturePeriod 为 0 时只收 1，为 1 时任意 */
   uint32_t     PPicturePeriod;             /* 1（P 帧，没有 B 帧）或 0（全帧内） */
   uint32_t     PicOrderCntType;            /* pic_order_cnt_type：只收 0 或 2 */
   uint32_t     Log2MaxFrameNumMinus4;      /* log2_max_frame_num_minus4：0～12 */
   uint32_t     Log2MaxPocLsbMinus4;        /* log2_max_pic_order_cnt_lsb_minus4：0～12 */
   uint32_t     PpsId;                      /* pic_parameter_set_id：0～255 */
} VENC_D3D12_H264_CONFIG;

/*
 * 把 H.264 的编码配置换算成外部参数集入口的字段。Ext 可为 NULL（只判支持与否）。
 * 期望值写死的字段照 D3D12 规范第 6.0.0 节取：PicInitQp 26、两个色度偏移 0、
 * WeightedPred 0、DeblockPresent 1、Direct8x8 1、两个 NumRefIdx 1。
 *
 * 支持的判定次序：profile → level → 配置标志（0x2 只在 HIGH）→ 直接预测方式 →
 * 去块方式 → 子区域方式 → GOP（PPicturePeriod 与 GOPLength、POC 类型、两个长度
 * 位）。被拒时 Ext 全为 0。
 */
uint32_t
venc_d3d12_h264_ps (const VENC_D3D12_H264_CONFIG *Cfg, VENC_H264_EXT_PS *Ext,
                    VENC_D3D12_ERROR *Err);

/*
 * D3D12 H.264 参考标记操作、列表修改操作与参考描述符的纯 C 镜像（不引 WDK 头；
 * d3d12_video_enc.c 用 _Static_assert 锁住与 WDK 结构的 sizeof 及每个字段偏移）：
 * - VENC_D3D12_H264_MMCO 镜像 D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_REFERENCE_PICTURE_MARKING_OPERATION_0082_0；
 * - VENC_D3D12_H264_MOD 镜像 D3D12DDI_VIDEO_ENCODER_PICTURE_CONTROL_CODEC_DATA_H264_REFERENCE_PICTURE_LIST_MODIFICATION_OPERATION_0082_0；
 * - VENC_D3D12_H264_DESC 镜像 D3D12DDI_VIDEO_ENCODER_REFERENCE_PICTURE_DESCRIPTOR_H264_0080。
 */
typedef struct VENC_D3D12_H264_MMCO {
   uint8_t      MemoryManagementControlOperation;
   uint32_t     DifferenceOfPicNumsMinus1;
   uint32_t     LongTermPicNum;
   uint32_t     LongTermFrameIdx;
   uint32_t     MaxLongTermFrameIdxPlus1;
} VENC_D3D12_H264_MMCO;

typedef struct VENC_D3D12_H264_MOD {
   uint8_t      ModificationOfPicNumsIdc;
   uint32_t     AbsDiffPicNumMinus1;
   uint32_t     LongTermPicNum;
} VENC_D3D12_H264_MOD;

typedef struct VENC_D3D12_H264_DESC {
   uint32_t     ReconstructedPictureResourceIndex;
   int32_t      IsLongTermReference;
   uint32_t     LongTermPictureIdx;
   uint32_t     PictureOrderCountNumber;
   uint32_t     FrameDecodingOrderNumber;
   uint32_t     TemporalLayerIndex;
} VENC_D3D12_H264_DESC;

/*
 * 图像控制里与每帧入口有关的部分。Flags 是编解码数据的标志，UsedAsReference 是
 * 图像控制标志的 0x1；Log2MaxFrameNumMinus4 取自同一序列的 GOP，用来算 frame_num
 * 的模。List0ReferenceFrame 是 pList0ReferenceFrames 的第一项，即参考帧在重建帧
 * 描述符表里的下标。
 *
 * AllowLtrRefMark 为 0（VideoEncodeH264Ltr 关闭）时与现状逐位相同：adaptive、MMCO、
 * L0/L1 修改任一非 0 即按 MARKING 拒绝。为 1（开关打开）时按 VEPU580 容量规范化
 * 为定长 RefMark：IDR 置 LongTermReferenceFlag；非参考帧忽略 MMCO；P 参考帧收至多
 * 3 条真实 MMCO（1～6）与至多 1 条 L0 修改（0～2），并在 Descs 非空时核对参考一致。
 */
typedef struct VENC_D3D12_H264_PIC {
   uint32_t     FrameType;                  /* VENC_D3D12_FRAME_* */
   uint32_t     Flags;                      /* VENC_D3D12_H264_PIC_FLAG_* 的或 */
   uint32_t     UsedAsReference;            /* 图像控制的作参考位：0 或 1 */
   uint32_t     IdrPicId;                   /* idr_pic_id */
   uint32_t     PictureOrderCountNumber;    /* 完整的 POC */
   uint32_t     FrameDecodingOrderNumber;   /* 解码顺序的帧号 */
   uint32_t     TemporalLayerIndex;         /* 只收 0 */
   uint32_t     Log2MaxFrameNumMinus4;      /* 同一序列的 GOP 字段：0～12 */
   uint32_t     List0ReferenceFramesCount;  /* P 帧只收 1，IDR 帧与 I 帧收 0 */
   uint32_t     List1ReferenceFramesCount;  /* 只收 0 */
   uint32_t     ReferenceFramesReconPictureDescriptorsCount; /* 描述符表的条目数：不限，P 帧至少 1 条 */
   uint32_t     AdaptiveRefPicMarkingModeFlag; /* 开关关时只收 0；开时收 0 或 1 */
   uint32_t     RefPicMarkingOperationsCommandsCount; /* 开关关时只收 0；开时按规则规范化 */
   uint32_t     List0RefPicModificationsCount; /* 开关关时只收 0；开时至多 1 条真实修改 */
   uint32_t     List1RefPicModificationsCount; /* 只收 0 */
   uint32_t     QPMapValuesCount;           /* 0，或等于 QPMapBlocks */
   uint32_t     QPMapBlocks;                /* 按 QPMapRegionPixelsSize 算出的期望项数 */
   uint32_t     List0ReferenceFrame;        /* pList0ReferenceFrames[0]：参考在描述符表里的下标 */
   uint32_t     AllowLtrRefMark;            /* 1 = 允许长期参考、MMCO 与 L0 修改；0 = 照旧拒收 */
   const VENC_D3D12_H264_MMCO *Mmco;        /* pRefPicMarkingOperationsCommands（可为 NULL） */
   const VENC_D3D12_H264_MOD  *L0Mods;      /* pList0RefPicModifications（可为 NULL） */
   const VENC_D3D12_H264_DESC *Descs;       /* pReferenceFramesReconPictureDescriptors（可为 NULL） */
} VENC_D3D12_H264_PIC;

/* 一帧的换算结果：库的帧类型、是否作参考、片头的三项、参考下标与规范化参考标记。 */
typedef struct VENC_D3D12_H264_FRAME {
   uint32_t          FrameType;             /* VENC_H264_FRAME_IDR、_P 或 _I */
   uint32_t          NonRef;                /* 1 = 本帧不作参考 */
   uint32_t          FrameNum;              /* FrameDecodingOrderNumber 按 MaxFrameNum 的模 */
   uint32_t          Poc;                   /* 完整的 POC，库写片头时取低位 */
   uint32_t          IdrPicId;              /* idr_pic_id，只有 IDR 帧写进片头 */
   uint32_t          RefDescriptorIndex;    /* P 帧参考在描述符表里的下标；帧内帧为 0 */
   VENC_H264_REFMARK RefMark;               /* 规范化后的 L0 修改与参考标记；全 0 表示现状 */
} VENC_D3D12_H264_FRAME;

/* 把 H.264 的图像控制换算成每帧入口的字段。帧类型 IDR、P、I 依次换成库的
 * VENC_H264_FRAME_IDR、_P、_I；B 帧拒绝。判定的次序：指针 → 帧类型 → 编解码
 * 数据标志 → 时间层 → 参考（L1 为 0；P 帧的 L0 恰好一项，且 L0 的下标落在描述符
 * 表内；帧内帧不带 L0 参考；描述符表的条目数不限，主机可以在表里保留本帧不引用
 * 的图）→ 参考标记与列表修改 → QP 图。被拒时 Out 全为 0。 */
uint32_t
venc_d3d12_h264_frame (const VENC_D3D12_H264_PIC *Pic,
                       VENC_D3D12_H264_FRAME *Out, VENC_D3D12_ERROR *Err);

/*
 * 一次编码器会话里 H.264 长期参考的状态（8.2.5.4 的 MaxLongTermFrameIdx 与"哪些
 * 长期帧索引上有图"）。会话指一次建编码器到拆编码器：应用换分辨率重建编码器时是
 * 一次新会话，状态从全 0 起。
 *
 * 为什么要在驱动里记一份：长期参考的索引只由片头的 MMCO 建立，解码端按收到的片头
 * 推进同一份状态。应用（Chromium 的 D3D12VEA 委托）每帧按自己那份状态发 MMCO 4 与
 * MMCO 6；重建之后若第一帧不是 IDR、或 MMCO 引用了本会话还没建立的长期帧索引，解
 * 码端在 8.2.5.4 上找不到那张图，只能丢掉这一帧（实测 L1T2 换分辨率的爬坡期约 25%
 * 的帧就是这样丢的：编码侧 `fail=0 reject=0`，接收端 `framesdropped` 却一直涨）。
 * 记下状态就能在录制阶段拒掉这类请求，而不是把解码端必然丢掉的片写出去。
 *
 * 状态由调用方按录制次序保存（`d3d12_video_enc` 的 h264_ltr），初值全 0。Prev* 与
 * LastFrameNum/LastPoc 用来认出"同一帧被重录"（命令列表 Reset 之后重录）：重录时核
 * 对与推进都回到重录之前的那份状态上算，同一帧记两遍不会把状态推两格。
 */
typedef struct VENC_D3D12_H264_LTR {
   uint32_t MaxLongTermFrameIdxPlus1;      /* MaxLongTermFrameIdx + 1：0 = 没有长期帧索引 */
   uint32_t Established;                   /* bit i = 长期帧索引 i 上有图（低 16 位） */
   uint32_t Frames;                        /* 本会话已记过的帧数：0 = 还没有 IDR */
   uint32_t PrevMaxLongTermFrameIdxPlus1;  /* 上一帧记过之前的状态（重录时用） */
   uint32_t PrevEstablished;
   uint32_t PrevFrames;
   uint32_t LastFrameNum;                  /* 上一次记过的帧：frame_num 与 POC */
   uint32_t LastPoc;
   uint32_t HasLast;                       /* 1 = LastFrameNum/LastPoc 有效 */
} VENC_D3D12_H264_LTR;

/* 会话的开始：全 0（没有长期帧索引，还没有 IDR）。 */
void
venc_d3d12_h264_ltr_reset (VENC_D3D12_H264_LTR *Ltr);

/* 把一帧的换算结果与这份状态核对，不改状态。通过返回 VENC_D3D12_OK；不一致时按
 * SESSION 拒绝，字段写 "FrameType"（本会话还没有 IDR，却来了 P 帧）、
 * "long_term_pic_num"（L0 修改或 MMCO 2 指向本会话没建立的长期帧索引）或
 * "long_term_frame_idx"（MMCO 3/6 的索引超出 MaxLongTermFrameIdx）。 */
uint32_t
venc_d3d12_h264_ltr_check (const VENC_D3D12_H264_LTR *Ltr,
                           const VENC_D3D12_H264_FRAME *Frame,
                           VENC_D3D12_ERROR *Err);

/* 一帧通过核对之后推进状态：IDR 按片头的 long_term_reference_flag 重设，非 IDR 的
 * 参考帧按 MMCO 2/3/4/5/6 改索引与 MaxLongTermFrameIdx（缩放窗口不动长期帧）。
 * 同一帧重录时先回到 Prev 再重算，结果与第一次相同。 */
void
venc_d3d12_h264_ltr_next (VENC_D3D12_H264_LTR *Ltr,
                          const VENC_D3D12_H264_FRAME *Frame);

/* ---- HEVC ---- */

/*
 * 编码配置里与参数集有关的部分。Width、Height 是图像的尺寸，换算出的编码宽高按
 * 8 对齐；CU 与 TU 的尺寸与两个变换层次深度原样来自编解码配置。
 */
typedef struct VENC_D3D12_HEVC_CONFIG {
   uint32_t     Profile;                    /* VENC_D3D12_HEVC_PROFILE_* */
   uint32_t     Level;                      /* VENC_D3D12_HEVC_LEVEL_* */
   uint32_t     Tier;                       /* VENC_D3D12_HEVC_TIER_* */
   uint32_t     ConfigurationFlags;         /* VENC_D3D12_HEVC_FLAG_* 的或 */
   uint32_t     MinLumaCodingUnitSize;      /* VENC_D3D12_HEVC_CU_*，只收 8×8 */
   uint32_t     MaxLumaCodingUnitSize;      /* 只收 64×64 */
   uint32_t     MinLumaTransformUnitSize;   /* VENC_D3D12_HEVC_TU_*，只收 4×4 */
   uint32_t     MaxLumaTransformUnitSize;   /* 只收 32×32 */
   uint32_t     MaxTransformHierarchyDepthInter; /* 只收 VENC_H265_MAX_TR_DEPTH */
   uint32_t     MaxTransformHierarchyDepthIntra; /* 同上 */
   uint32_t     SubregionLayoutMode;        /* 只收 FULL_FRAME */
   uint32_t     GOPLength;                  /* PPicturePeriod 为 0 时只收 1，为 1 时任意 */
   uint32_t     PPicturePeriod;             /* 1 或 0（全帧内） */
   uint32_t     Log2MaxPocLsbMinus4;        /* log2_max_pic_order_cnt_lsb_minus4：0～12 */
   uint32_t     Width;                      /* 图像的宽（像素） */
   uint32_t     Height;                     /* 图像的高（像素） */
} VENC_D3D12_HEVC_CONFIG;

/*
 * 把 HEVC 的编码配置换算成外部参数集入口的字段。Ext 可为 NULL。编码宽高按 8 对齐
 * （VEPU580 的 CTU 与最小 CU 都按 8 对齐，宿主 SPS 的编码宽高必须与它相等）。
 * 期望值写死的字段照 D3D12 规范第 6.0.1 节取：片级色度 QP 偏移存在 1、参考表修改
 * 存在 0、强帧内平滑 0、AMP 按 USE_ASYMETRIC_MOTION_PARTITION 取 0 或 1、长期参考 0、变换跳过 0、受限帧内预测 0、PPS 编号 0。
 *
 * 判定的次序：profile → level → tier → 配置标志 → 子区域方式 → GOP（PPicturePeriod
 * 与 GOPLength、POC 位宽）→ CU 的两个尺寸 → TU 的两个尺寸 → 两个变换层次深度。
 * 被拒时 Ext 全为 0。
 */
uint32_t
venc_d3d12_hevc_ps (const VENC_D3D12_HEVC_CONFIG *Cfg, VENC_H265_EXT_PS *Ext,
                    VENC_D3D12_ERROR *Err);

/* HEVC 的图像控制里与每帧入口有关的部分，与 H.264 一侧同构；HEVC 没有 frame_num，
 * 参考帧的 POC 直接来自参考描述符的 PictureOrderCountNumber。 */
typedef struct VENC_D3D12_HEVC_PIC {
   uint32_t     FrameType;                  /* VENC_D3D12_FRAME_* */
   uint32_t     Flags;                      /* VENC_D3D12_HEVC_PIC_FLAG_* 的或 */
   uint32_t     UsedAsReference;            /* 图像控制的作参考位：0 或 1 */
   uint32_t     PictureOrderCountNumber;    /* 完整的 POC */
   uint32_t     TemporalLayerIndex;         /* 只收 0 */
   uint32_t     List0ReferenceFramesCount;  /* P 帧只收 1，IDR 帧与 I 帧收 0 */
   uint32_t     List1ReferenceFramesCount;  /* 只收 0 */
   uint32_t     ReferenceFramesReconPictureDescriptorsCount; /* 描述符表的条目数：不限，P 帧至少 1 条 */
   uint32_t     List0RefPicModificationsCount; /* 只收 0 */
   uint32_t     List1RefPicModificationsCount; /* 只收 0 */
   uint32_t     QPMapValuesCount;           /* 0，或等于 QPMapBlocks */
   uint32_t     QPMapBlocks;                /* 按 QPMapRegionPixelsSize 算出的期望项数 */
   uint32_t     List0ReferenceFrame;        /* pList0ReferenceFrames[0]：参考在描述符表里的下标 */
   uint32_t     RefPictureOrderCountNumber; /* 参考描述符的 PictureOrderCountNumber */
} VENC_D3D12_HEVC_PIC;

/* 一帧的换算结果：库的帧类型、是否作参考、本帧与参考帧的 POC、参考的下标。 */
typedef struct VENC_D3D12_HEVC_FRAME {
   uint32_t     FrameType;                  /* VENC_H265_FRAME_IDR、_P 或 _I */
   uint32_t     NonRef;                     /* 1 = 本帧不作参考 */
   uint32_t     Poc;                        /* 完整的 POC */
   uint32_t     RefPoc;                     /* P 帧参考帧的完整 POC；帧内帧为 0 */
   uint32_t     RefDescriptorIndex;         /* P 帧参考在描述符表里的下标；帧内帧为 0 */
} VENC_D3D12_HEVC_FRAME;

/* 把 HEVC 的图像控制换算成每帧入口的字段，判定的次序与 H.264 一侧相同（没有参考
 * 标记一项）。被拒时 Out 全为 0。 */
uint32_t
venc_d3d12_hevc_frame (const VENC_D3D12_HEVC_PIC *Pic,
                       VENC_D3D12_HEVC_FRAME *Out, VENC_D3D12_ERROR *Err);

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
 * 状态由调用方按执行次序在两帧之间保存，初值全 0（还没有可参考的图）。
 */
typedef struct VENC_D3D12_HEVC_DPB {
   uint32_t     Count;                      /* Poc 里有效的项数：0～2 */
   uint32_t     Poc[2];                     /* 可被参考的图的完整 POC */
} VENC_D3D12_HEVC_DPB;

/* 核对一帧的参考：帧内帧通过；P 帧的 RefPoc 须在 Dpb 里，不在时按 REF 拒绝，字段
 * 写 RefPictureOrderCountNumber、取值写 RefPoc。Dpb 不改。 */
uint32_t
venc_d3d12_hevc_dpb_check (const VENC_D3D12_HEVC_DPB *Dpb,
                           const VENC_D3D12_HEVC_FRAME *Frame,
                           VENC_D3D12_ERROR *Err);

/* 一帧编成之后推进 Dpb：清空，P 帧放进 RefPoc，本帧作参考时放进本帧的 POC。 */
void
venc_d3d12_hevc_dpb_next (VENC_D3D12_HEVC_DPB *Dpb,
                          const VENC_D3D12_HEVC_FRAME *Frame);

/* ---- level 与码率模式 ---- */

/*
 * level 枚举换算成 level_idc / general_level_idc。H.264 收 0～16（1 档到 5.2，
 * 其中 1b 换算成 11，constraint_set3_flag 由宿主写进 SPS），HEVC 收 0～10（1 档到
 * 6）；超出部分（H.264 的 6、6.1、6.2 与 HEVC 的 6.1、6.2）按 LEVEL 拒绝，因为库的
 * 尺寸上限只要到 5.2 与 6。LevelIdc 不能省，被拒时不写。
 */
uint32_t
venc_d3d12_h264_level_idc (uint32_t Level, uint32_t *LevelIdc,
                           VENC_D3D12_ERROR *Err);
uint32_t
venc_d3d12_hevc_level_idc (uint32_t Level, uint32_t *LevelIdc,
                           VENC_D3D12_ERROR *Err);

/*
 * 按尺寸取最小的 level 枚举：H.264 先按 16 对齐算宏块数，调 venc_h264_level_for_mbs；
 * HEVC 调 venc_h265_level_for_size；再把 level_idc 反查成枚举。1b 档不参与反查（按
 * 尺寸选档不会选到它）。尺寸要求超出 5.2 或 6 时按 LEVEL 拒绝，Value 是 level_idc。
 */
uint32_t
venc_d3d12_h264_level_for_size (uint32_t Width, uint32_t Height,
                                uint32_t *Level, VENC_D3D12_ERROR *Err);
uint32_t
venc_d3d12_hevc_level_for_size (uint32_t Width, uint32_t Height,
                                uint32_t *Level, VENC_D3D12_ERROR *Err);

/*
 * 码率模式换算成 VENC_RC_MODE_*：CQP 3、CBR 0、VBR（峰值码率）1。ABSOLUTE_QP_MAP
 * 换成与 CQP 相同的固定 QP 模式（3）：硬件侧的差别只在块 QP 的来源，帧 QP 仍由码率
 * 出参照 CQP 给；QVBR 本库不支持。RcMode 不能省，被拒时不写。
 */
uint32_t
venc_d3d12_rc_mode (uint32_t RateControlMode, uint32_t *RcMode,
                    VENC_D3D12_ERROR *Err);

#endif /* VENC_D3D12_H */
