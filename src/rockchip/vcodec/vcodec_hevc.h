/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-HEVC

/*
 * HEVC 解码寄存器库的接口：纯 C，只包含 C 标准头、<windows.h>、<dxva.h> 与
 * rk3588gpu_wddm.h；不分配内存，不写日志，没有全局可写状态，可重入。出错时
 * 返回原因码，出参给出字段名与取值。
 *
 * 本头现有缓冲布局、私有表初始化、SPS/PPS 格、缩放表、片头解析、参考集表、
 * 参考/POC 与入口八组。逐项算式的依据见 rk3588gpu-win/docs/video/decode-regs/hevc/reference.md。
 */

#ifndef VCODEC_HEVC_H
#define VCODEC_HEVC_H

#include <stdint.h>
#include <windows.h>
#include <dxva.h>

#include "rk3588gpu_wddm.h"
#include "vcodec_layout.h"
#include "vcodec_wtab.h"

/* 位深：Main 为 8 位，Main10 为 10 位；10 位是 RK 紧凑 10 位（每 4 像素
 * 5 字节），不是 P010。 */
#define VCODEC_HEVC_BIT_DEPTH_8      8u
#define VCODEC_HEVC_BIT_DEPTH_10     10u

/* 编码树块（CTB）的边长，取 SPS 的 log2_ctb_size 换算后的 16、32 或 64。 */
#define VCODEC_HEVC_CTB_16           16u
#define VCODEC_HEVC_CTB_32           32u
#define VCODEC_HEVC_CTB_64           64u

/* 尺寸界：宽、高各不小于 64，宽不超过 8192、高不超过 4352（与 VP9 同档）。 */
#define VCODEC_HEVC_MIN_DIM          64u
#define VCODEC_HEVC_MAX_WIDTH        8192u
#define VCODEC_HEVC_MAX_HEIGHT       4352u

/*
 * 私有表的四段（字节）：每帧一块，各段按 4 KiB 对齐。偏移是本库自定，与
 * MPP 的次序不同，写表里的地址取这里的偏移。
 *
 * CABAC 表 27,456 = 3 种 initType × 52 个 QP × 176 字节，取整到 28,672；
 * SPS/PPS 格 64 × 112 = 7,168，取整到 8,192；参考集表 32 × 4 + 64 × 48 =
 * 3,200，取整到 4,096；缩放表 1,248 + 96 + 12 + 4 = 1,360，取整到 4,096。
 */
#define VCODEC_HEVC_PRIV_CABAC_OFFSET      0u
#define VCODEC_HEVC_PRIV_CABAC_SIZE        27456u
#define VCODEC_HEVC_PRIV_SPSPPS_OFFSET     28672u
#define VCODEC_HEVC_PRIV_SPSPPS_SIZE       7168u
#define VCODEC_HEVC_PRIV_RPS_OFFSET        36864u
#define VCODEC_HEVC_PRIV_RPS_SIZE          3200u
#define VCODEC_HEVC_PRIV_SCALING_OFFSET    40960u
#define VCODEC_HEVC_PRIV_SCALING_SIZE      1360u
#define VCODEC_HEVC_PRIV_SIZE              45056u
#define VCODEC_HEVC_PRIV_ALIGN             4096u

/*
 * 缩放表段的硬件布局（MPP 的 scalingFactor_t）：1,248 + 96 + 12 + 4 = 1,360
 * 字节。scalingfactor0 依次放 4×4 六张（每张 16）、8×8 六张（每张 64）、16×16
 * 六张（每张 64）、32×32 两张（每张 64，后跟 128 字节 0）；矩阵都转置后按行写。
 * scalingfactor1 是六张 4×4 的光栅次序副本；scalingdc 是 16×16 的六个 DC 项与
 * 32×32 的两个 DC 项（每项后跟两个 0）；段尾 4 字节 0。
 */
#define VCODEC_HEVC_SCL_SIZE               1360u
#define VCODEC_HEVC_SCL_FACTOR0_OFFSET     0u
#define VCODEC_HEVC_SCL_FACTOR0_SIZE       1248u
#define VCODEC_HEVC_SCL_4X4_OFFSET         0u
#define VCODEC_HEVC_SCL_4X4_COUNT          6u
#define VCODEC_HEVC_SCL_4X4_ELEMENTS       16u
#define VCODEC_HEVC_SCL_8X8_OFFSET         96u
#define VCODEC_HEVC_SCL_8X8_COUNT          6u
#define VCODEC_HEVC_SCL_8X8_ELEMENTS       64u
#define VCODEC_HEVC_SCL_16X16_OFFSET       480u
#define VCODEC_HEVC_SCL_16X16_COUNT        6u
#define VCODEC_HEVC_SCL_32X32_OFFSET       864u
#define VCODEC_HEVC_SCL_32X32_COUNT        2u
#define VCODEC_HEVC_SCL_32X32_STRIDE       192u
#define VCODEC_HEVC_SCL_ZERO_SIZE          128u
#define VCODEC_HEVC_SCL_FACTOR1_OFFSET     1248u
#define VCODEC_HEVC_SCL_FACTOR1_SIZE       96u
#define VCODEC_HEVC_SCL_DC_OFFSET          1344u
#define VCODEC_HEVC_SCL_DC_SIZE            12u
#define VCODEC_HEVC_SCL_RESERVED_OFFSET    1356u
#define VCODEC_HEVC_SCL_RESERVED_SIZE      4u

/*
 * SPS/PPS 格：每格 112 字节（14 个 64 位字），共 64 格。硬件按片头的 pps_id
 * 取格，本库把同一份内容写到全部 64 格，因此片头取哪一格都一样。
 *
 * 位与宽度照 MPP 的 hal_h265d_vdpu34x.c 的 v345 写包（put_bits 从低位写起，
 * 每次至多 32 位）与主线 rkvdec-vdpu381-hevc.c 的 rkvdec_sps_pps_packet 两个
 * 紧凑结构；字段名按本库的用途自定。格的位序：SPS 段 bit 0～127，PPS 段
 * bit 128～255，tile 列宽 bit 256～495（20 项 × 12 位），tile 行高
 * bit 496～759（22 项 × 12 位），随后 102 位 0、2 位 1、32 位 1。
 *
 * 取值来源是 SDK 的 DXVA_PicParams_HEVC（SDK um\dxva.h 的
 * _DXVA_PicParams_HEVC）。标准结构没有 VPS 号与 SPS 号，SPS 段的两个字段与
 * PPS 段的 sps_id 都写 0 [推断]；pps_id 由调用方给（片头解析的结果）。
 * tile 的列数与行数上限是 20 列、22 行，与硬件的两个数组同宽。
 */
#define VCODEC_HEVC_SPSPPS_CELL_SIZE       112u
#define VCODEC_HEVC_SPSPPS_CELLS           64u
#define VCODEC_HEVC_SPSPPS_CELL_BITS       896u
#define VCODEC_HEVC_SPSPPS_TILE_COLUMNS    20u
#define VCODEC_HEVC_SPSPPS_TILE_ROWS       22u
#define VCODEC_HEVC_SPSPPS_TILE_BITS       12u

/* SPS 段的字段：位置是格内从低位起的位序号，宽度是位数。 */
#define VCODEC_HEVC_SPS_VPS_ID_BIT                    0u
#define VCODEC_HEVC_SPS_VPS_ID_WIDTH                  4u
#define VCODEC_HEVC_SPS_SPS_ID_BIT                    4u
#define VCODEC_HEVC_SPS_SPS_ID_WIDTH                  4u
#define VCODEC_HEVC_SPS_CHROMA_FORMAT_IDC_BIT         8u
#define VCODEC_HEVC_SPS_CHROMA_FORMAT_IDC_WIDTH       2u
#define VCODEC_HEVC_SPS_WIDTH_BIT                     10u
#define VCODEC_HEVC_SPS_WIDTH_WIDTH                   16u
#define VCODEC_HEVC_SPS_HEIGHT_BIT                    26u
#define VCODEC_HEVC_SPS_HEIGHT_WIDTH                  16u
#define VCODEC_HEVC_SPS_BIT_DEPTH_LUMA_BIT            42u
#define VCODEC_HEVC_SPS_BIT_DEPTH_LUMA_WIDTH          4u
#define VCODEC_HEVC_SPS_BIT_DEPTH_CHROMA_BIT          46u
#define VCODEC_HEVC_SPS_BIT_DEPTH_CHROMA_WIDTH        4u
#define VCODEC_HEVC_SPS_LOG2_MAX_POC_LSB_BIT          50u
#define VCODEC_HEVC_SPS_LOG2_MAX_POC_LSB_WIDTH        5u
#define VCODEC_HEVC_SPS_LOG2_DIFF_MAX_MIN_CB_BIT      55u
#define VCODEC_HEVC_SPS_LOG2_DIFF_MAX_MIN_CB_WIDTH    2u
#define VCODEC_HEVC_SPS_LOG2_MIN_CB_BIT               57u
#define VCODEC_HEVC_SPS_LOG2_MIN_CB_WIDTH             3u
#define VCODEC_HEVC_SPS_LOG2_MIN_TB_BIT               60u
#define VCODEC_HEVC_SPS_LOG2_MIN_TB_WIDTH             3u
#define VCODEC_HEVC_SPS_LOG2_DIFF_MAX_MIN_TB_BIT      63u
#define VCODEC_HEVC_SPS_LOG2_DIFF_MAX_MIN_TB_WIDTH    2u
#define VCODEC_HEVC_SPS_MAX_TB_DEPTH_INTER_BIT        65u
#define VCODEC_HEVC_SPS_MAX_TB_DEPTH_INTER_WIDTH      3u
#define VCODEC_HEVC_SPS_MAX_TB_DEPTH_INTRA_BIT        68u
#define VCODEC_HEVC_SPS_MAX_TB_DEPTH_INTRA_WIDTH      3u
#define VCODEC_HEVC_SPS_SCALING_LIST_FLAG_BIT         71u
#define VCODEC_HEVC_SPS_SCALING_LIST_FLAG_WIDTH       1u
#define VCODEC_HEVC_SPS_AMP_FLAG_BIT                  72u
#define VCODEC_HEVC_SPS_AMP_FLAG_WIDTH                1u
#define VCODEC_HEVC_SPS_SAO_FLAG_BIT                  73u
#define VCODEC_HEVC_SPS_SAO_FLAG_WIDTH                1u
#define VCODEC_HEVC_SPS_PCM_FLAG_BIT                  74u
#define VCODEC_HEVC_SPS_PCM_FLAG_WIDTH                1u
#define VCODEC_HEVC_SPS_PCM_LUMA_DEPTH_BIT            75u
#define VCODEC_HEVC_SPS_PCM_LUMA_DEPTH_WIDTH          4u
#define VCODEC_HEVC_SPS_PCM_CHROMA_DEPTH_BIT          79u
#define VCODEC_HEVC_SPS_PCM_CHROMA_DEPTH_WIDTH        4u
#define VCODEC_HEVC_SPS_PCM_LOOP_FILTER_FLAG_BIT      83u
#define VCODEC_HEVC_SPS_PCM_LOOP_FILTER_FLAG_WIDTH    1u
#define VCODEC_HEVC_SPS_LOG2_DIFF_MAX_MIN_PCM_CB_BIT  84u
#define VCODEC_HEVC_SPS_LOG2_DIFF_MAX_MIN_PCM_CB_WIDTH 3u
#define VCODEC_HEVC_SPS_LOG2_MIN_PCM_CB_BIT           87u
#define VCODEC_HEVC_SPS_LOG2_MIN_PCM_CB_WIDTH         3u
#define VCODEC_HEVC_SPS_NUM_ST_RPS_BIT                90u
#define VCODEC_HEVC_SPS_NUM_ST_RPS_WIDTH              7u
#define VCODEC_HEVC_SPS_LONG_TERM_FLAG_BIT            97u
#define VCODEC_HEVC_SPS_LONG_TERM_FLAG_WIDTH          1u
#define VCODEC_HEVC_SPS_NUM_LT_RPS_BIT                98u
#define VCODEC_HEVC_SPS_NUM_LT_RPS_WIDTH              6u
#define VCODEC_HEVC_SPS_TEMPORAL_MVP_FLAG_BIT         104u
#define VCODEC_HEVC_SPS_TEMPORAL_MVP_FLAG_WIDTH       1u
#define VCODEC_HEVC_SPS_STRONG_SMOOTHING_FLAG_BIT     105u
#define VCODEC_HEVC_SPS_STRONG_SMOOTHING_FLAG_WIDTH   1u
#define VCODEC_HEVC_SPS_RESERVED_0_BIT                106u
#define VCODEC_HEVC_SPS_RESERVED_0_WIDTH              7u
#define VCODEC_HEVC_SPS_MAX_DPB_MINUS1_BIT            113u
#define VCODEC_HEVC_SPS_MAX_DPB_MINUS1_WIDTH          4u
#define VCODEC_HEVC_SPS_RESERVED_0_2_BIT              117u
#define VCODEC_HEVC_SPS_RESERVED_0_2_WIDTH            3u
#define VCODEC_HEVC_SPS_RESERVED_F_BIT                120u
#define VCODEC_HEVC_SPS_RESERVED_F_WIDTH              8u

/* PPS 段的字段。 */
#define VCODEC_HEVC_PPS_PPS_ID_BIT                    128u
#define VCODEC_HEVC_PPS_PPS_ID_WIDTH                  6u
#define VCODEC_HEVC_PPS_SPS_ID_BIT                    134u
#define VCODEC_HEVC_PPS_SPS_ID_WIDTH                  4u
#define VCODEC_HEVC_PPS_DEPENDENT_SLICES_FLAG_BIT      138u
#define VCODEC_HEVC_PPS_DEPENDENT_SLICES_FLAG_WIDTH    1u
#define VCODEC_HEVC_PPS_OUTPUT_FLAG_PRESENT_FLAG_BIT  139u
#define VCODEC_HEVC_PPS_OUTPUT_FLAG_PRESENT_FLAG_WIDTH 1u
#define VCODEC_HEVC_PPS_NUM_EXTRA_SLICE_BITS_BIT      140u
#define VCODEC_HEVC_PPS_NUM_EXTRA_SLICE_BITS_WIDTH    13u
#define VCODEC_HEVC_PPS_SIGN_DATA_HIDING_FLAG_BIT     153u
#define VCODEC_HEVC_PPS_SIGN_DATA_HIDING_FLAG_WIDTH   1u
#define VCODEC_HEVC_PPS_CABAC_INIT_FLAG_BIT           154u
#define VCODEC_HEVC_PPS_CABAC_INIT_FLAG_WIDTH         1u
#define VCODEC_HEVC_PPS_NUM_REF_L0_BIT                155u
#define VCODEC_HEVC_PPS_NUM_REF_L0_WIDTH              4u
#define VCODEC_HEVC_PPS_NUM_REF_L1_BIT                159u
#define VCODEC_HEVC_PPS_NUM_REF_L1_WIDTH              4u
#define VCODEC_HEVC_PPS_INIT_QP_MINUS26_BIT           163u
#define VCODEC_HEVC_PPS_INIT_QP_MINUS26_WIDTH         7u
#define VCODEC_HEVC_PPS_CONSTRAINED_INTRA_FLAG_BIT    170u
#define VCODEC_HEVC_PPS_CONSTRAINED_INTRA_FLAG_WIDTH  1u
#define VCODEC_HEVC_PPS_TRANSFORM_SKIP_FLAG_BIT       171u
#define VCODEC_HEVC_PPS_TRANSFORM_SKIP_FLAG_WIDTH     1u
#define VCODEC_HEVC_PPS_CU_QP_DELTA_FLAG_BIT          172u
#define VCODEC_HEVC_PPS_CU_QP_DELTA_FLAG_WIDTH        1u
#define VCODEC_HEVC_PPS_LOG2_MIN_CB_BIT               173u
#define VCODEC_HEVC_PPS_LOG2_MIN_CB_WIDTH             3u
#define VCODEC_HEVC_PPS_CB_QP_OFFSET_BIT              176u
#define VCODEC_HEVC_PPS_CB_QP_OFFSET_WIDTH            5u
#define VCODEC_HEVC_PPS_CR_QP_OFFSET_BIT              181u
#define VCODEC_HEVC_PPS_CR_QP_OFFSET_WIDTH            5u
#define VCODEC_HEVC_PPS_SLICE_CHROMA_QP_FLAG_BIT      186u
#define VCODEC_HEVC_PPS_SLICE_CHROMA_QP_FLAG_WIDTH    1u
#define VCODEC_HEVC_PPS_WEIGHTED_PRED_FLAG_BIT        187u
#define VCODEC_HEVC_PPS_WEIGHTED_PRED_FLAG_WIDTH      1u
#define VCODEC_HEVC_PPS_WEIGHTED_BIPRED_FLAG_BIT      188u
#define VCODEC_HEVC_PPS_WEIGHTED_BIPRED_FLAG_WIDTH    1u
#define VCODEC_HEVC_PPS_TRANSQUANT_FLAG_BIT           189u
#define VCODEC_HEVC_PPS_TRANSQUANT_FLAG_WIDTH         1u
#define VCODEC_HEVC_PPS_TILES_FLAG_BIT                190u
#define VCODEC_HEVC_PPS_TILES_FLAG_WIDTH              1u
#define VCODEC_HEVC_PPS_ENTROPY_SYNC_FLAG_BIT         191u
#define VCODEC_HEVC_PPS_ENTROPY_SYNC_FLAG_WIDTH       1u
#define VCODEC_HEVC_PPS_LF_ACROSS_SLICES_FLAG_BIT     192u
#define VCODEC_HEVC_PPS_LF_ACROSS_SLICES_FLAG_WIDTH   1u
#define VCODEC_HEVC_PPS_LF_ACROSS_TILES_FLAG_BIT      193u
#define VCODEC_HEVC_PPS_LF_ACROSS_TILES_FLAG_WIDTH    1u
#define VCODEC_HEVC_PPS_DEBLOCKING_OVERRIDE_FLAG_BIT  194u
#define VCODEC_HEVC_PPS_DEBLOCKING_OVERRIDE_FLAG_WIDTH 1u
#define VCODEC_HEVC_PPS_DEBLOCKING_DISABLED_FLAG_BIT  195u
#define VCODEC_HEVC_PPS_DEBLOCKING_DISABLED_FLAG_WIDTH 1u
#define VCODEC_HEVC_PPS_BETA_OFFSET_BIT               196u
#define VCODEC_HEVC_PPS_BETA_OFFSET_WIDTH             4u
#define VCODEC_HEVC_PPS_TC_OFFSET_BIT                 200u
#define VCODEC_HEVC_PPS_TC_OFFSET_WIDTH               4u
#define VCODEC_HEVC_PPS_LISTS_MODIFICATION_FLAG_BIT   204u
#define VCODEC_HEVC_PPS_LISTS_MODIFICATION_FLAG_WIDTH 1u
#define VCODEC_HEVC_PPS_LOG2_PARALLEL_MERGE_BIT       205u
#define VCODEC_HEVC_PPS_LOG2_PARALLEL_MERGE_WIDTH     3u
#define VCODEC_HEVC_PPS_SLICE_EXT_FLAG_BIT            208u
#define VCODEC_HEVC_PPS_SLICE_EXT_FLAG_WIDTH          1u
#define VCODEC_HEVC_PPS_RESERVED_0_BIT                209u
#define VCODEC_HEVC_PPS_RESERVED_0_WIDTH              3u
#define VCODEC_HEVC_PPS_NUM_TILE_COLUMNS_BIT          212u
#define VCODEC_HEVC_PPS_NUM_TILE_COLUMNS_WIDTH        5u
#define VCODEC_HEVC_PPS_NUM_TILE_ROWS_BIT             217u
#define VCODEC_HEVC_PPS_NUM_TILE_ROWS_WIDTH           5u
#define VCODEC_HEVC_PPS_SPS_PPS_MODE_BIT              222u
#define VCODEC_HEVC_PPS_SPS_PPS_MODE_WIDTH            4u
#define VCODEC_HEVC_PPS_RESERVED_BITS_BIT             226u
#define VCODEC_HEVC_PPS_RESERVED_BITS_WIDTH           14u
#define VCODEC_HEVC_PPS_RESERVED_BIT                  240u
#define VCODEC_HEVC_PPS_RESERVED_WIDTH                16u

/* tile 与格尾：列宽、行高各写满 20、22 项；随后 102 位 0、2 位 1、32 位 1。 */
#define VCODEC_HEVC_SPSPPS_TILE_COLUMNS_BIT           256u
#define VCODEC_HEVC_SPSPPS_TILE_ROWS_BIT              496u
#define VCODEC_HEVC_SPSPPS_ZEROES_BIT                 760u
#define VCODEC_HEVC_SPSPPS_ZEROES_WIDTH               102u
#define VCODEC_HEVC_SPSPPS_PADDING_BITS_BIT           862u
#define VCODEC_HEVC_SPSPPS_PADDING_BITS_WIDTH         2u
#define VCODEC_HEVC_SPSPPS_PADDING_BIT                864u
#define VCODEC_HEVC_SPSPPS_PADDING_WIDTH              32u

/* 布局的原因码：与本层其它原因码一样是本层的参数检查，与内核无关。 */
#define VCODEC_HEVC_LAYOUT_OK              0u
#define VCODEC_HEVC_LAYOUT_REJ_SIZE_MIN    1u   /* 宽或高小于 64 */
#define VCODEC_HEVC_LAYOUT_REJ_SIZE_MAX    2u   /* 宽超过 8192 或高超过 4352 */
#define VCODEC_HEVC_LAYOUT_REJ_BIT_DEPTH   3u   /* 位深不是 8 或 10 */
#define VCODEC_HEVC_LAYOUT_REJ_CTB         4u   /* CTB 不是 16、32 或 64 */
#define VCODEC_HEVC_LAYOUT_REJ_STRIDE      5u   /* 行距不是 16 的倍数，或行距 / 16 超过 0xFFFF */
#define VCODEC_HEVC_LAYOUT_REJ_STRIDE_SMALL 6u  /* 行距小于 align(字节宽, 64) */
#define VCODEC_HEVC_LAYOUT_REJ_HEIGHT_ALIGN 7u  /* 对齐高度不是 8 的倍数，或亮度平面 / 16 不小于 2^28 */
#define VCODEC_HEVC_LAYOUT_REJ_HEIGHT_SMALL 8u  /* 对齐高度小于 align(高, 8) */
#define VCODEC_HEVC_LAYOUT_REJ_TOTAL       9u

/* 私有表的四段偏移与大小；Size 是整块的大小。 */
typedef struct VCODEC_HEVC_PRIV {
   uint32_t     CabacOffset;
   uint32_t     CabacSize;
   uint32_t     SpsPpsOffset;
   uint32_t     SpsPpsSize;
   uint32_t     RpsOffset;
   uint32_t     RpsSize;
   uint32_t     ScalingOffset;
   uint32_t     ScalingSize;
   uint32_t     Size;
} VCODEC_HEVC_PRIV;

/*
 * HEVC 的一整份布局。行距与对齐高度是调用方给的（来自输出表面或解码纹理
 * 自己的布局），本函数核对后随出参带回；其余各块是按尺寸算出的大小，调用方
 * 按这些数分配。行距与亮度平面大小的寄存器值以 16 字节为单位。
 *
 * 10 位的亮度一行是 ceil(宽 × 10 / 8) 字节，行距的下界跟着字节宽走；色度与
 * 亮度同行距，高是亮度的一半。
 */
typedef struct VCODEC_HEVC_LAYOUT {
   uint32_t     ByteWidth;       /* 亮度一行的字节数（10 位为 ceil(宽 × 10 / 8)） */
   uint32_t     Stride;          /* 行距（字节），16 的倍数且不小于 align(字节宽, 64) */
   uint32_t     StrideUnits;     /* 行距 / 16，写 reg018、reg019 */
   uint32_t     HeightAligned;   /* 按 8 行对齐后的高度 */
   uint64_t     YSize;           /* 亮度平面大小（字节）= 行距 × 对齐高度 */
   uint32_t     YSizeUnits;      /* 亮度平面大小 / 16，写 reg020 */
   uint64_t     ChromaOffset;    /* 色度起点 = 亮度平面大小 */
   uint64_t     ChromaSize;      /* 色度平面大小（字节），4:2:0 为亮度的一半 */
   uint64_t     SurfaceSize;     /* 整个表面（亮度加色度） */
   uint64_t     ColmvSize;       /* 每帧一块，按 128 字节对齐 */
   VCODEC_LAYOUT_RCB_ENTRY Rcb[VCODEC_RCB_COUNT];
   uint64_t     RcbSize;         /* 整块行缓冲的大小 */
   VCODEC_HEVC_PRIV Priv;        /* 私有表的四段偏移、大小与整块大小 */
   uint64_t     StreamSize;      /* 码流长度按 16 字节对齐再加 64 */
} VCODEC_HEVC_LAYOUT;

/*
 * 算一份 HEVC 布局。Width、Height 是图像的像素尺寸；BitDepth 取 8 或 10；
 * CtbSize 取 16、32 或 64；Stride 是调用方给的行距（字节）；HeightAligned
 * 是调用方给的按 8 行对齐后的高度；StreamLength 是这一帧码流的字节数。
 * 返回 VCODEC_HEVC_LAYOUT_OK 或原因码，Err 可省（NULL）；Out 可省（NULL），
 * 省时只做参数核对。
 */
uint32_t
vcodec_hevc_layout (uint32_t Width, uint32_t Height, uint32_t BitDepth,
                    uint32_t CtbSize, uint32_t Stride, uint32_t HeightAligned,
                    uint32_t StreamLength, VCODEC_HEVC_LAYOUT *Out,
                    VCODEC_LAYOUT_ERROR *Err);

/* 布局原因码的短名（SIZE_MIN、STRIDE_SMALL 等）；未知码返回 "?"。 */
const char *
vcodec_hevc_layout_reason_name (uint32_t Code);

/* 私有表初始化与后续写表共用的原因码。0 为成功；私有表的原因在段上。 */
#define VCODEC_HEVC_OK               0u
#define VCODEC_HEVC_REJ_PRIV_NULL    1u  /* Cpu 为空 */
#define VCODEC_HEVC_REJ_PRIV_SIZE    2u  /* Size 小于本段的常量：SPS/PPS 为
                                            VCODEC_HEVC_PRIV_SPSPPS_SIZE、
                                            参考集为 VCODEC_HEVC_PRIV_RPS_SIZE、
                                            缩放表为 VCODEC_HEVC_SCL_SIZE */
#define VCODEC_HEVC_REJ_PIC_NULL     3u  /* 图像参数结构为空 */
#define VCODEC_HEVC_REJ_PPS_ID       4u  /* pps_id 超出 6 位（不小于 64） */
#define VCODEC_HEVC_REJ_TILE         5u  /* tile 超过 20 列或 22 行，或非均匀宽度越界 */
#define VCODEC_HEVC_REJ_SCALING      6u  /* 缩放表使能但没有量化矩阵 */
#define VCODEC_HEVC_REJ_SLICE_NULL   7u  /* 片头解析的入参或出参为空 */
#define VCODEC_HEVC_REJ_SLICE_COUNT  8u  /* 片数为 0，或片段越出码流、长度不足 */
#define VCODEC_HEVC_REJ_SLICE_START  9u  /* 片段没有起始码或 NAL 头不完整 */
#define VCODEC_HEVC_REJ_SLICE_NAL   10u  /* NAL 类型不是片段（0～9、16～21） */
#define VCODEC_HEVC_REJ_SLICE_FIRST 11u  /* 第一个片段的 first_slice_segment_in_pic_flag 不是 1 */
#define VCODEC_HEVC_REJ_SLICE_BITS  12u  /* wNumBitsForShortTermRPSInSlice 与片头不符：显式集合时
                                            不等于读掉的位数，SPS 下标时既不是 0
                                            也不是下标的位数 */
#define VCODEC_HEVC_REJ_SLICE_SYNTAX 13u /* 其它语法值越界，或码流在片头里耗尽 */
#define VCODEC_HEVC_REJ_RPS        14u   /* 参考集表推不出：反推无解或集合越界 */
#define VCODEC_HEVC_REJ_RPS_LT     15u   /* 长期参考配不上 */
#define VCODEC_HEVC_REJ_TABLE_NULL 16u   /* 写表为空 */
#define VCODEC_HEVC_REJ_SURFACE_NULL 17u /* 表面表为空 */
#define VCODEC_HEVC_REJ_CUR_PIC    18u   /* CurrPic 未指定、无效，当前表面缺失，或当前表面的
                                            行距、对齐高度、位深与输出不同 */
#define VCODEC_HEVC_REJ_WTAB       19u   /* 写表的条目已满或本地核对不通过 */
#define VCODEC_HEVC_REJ_INPUT_NULL 20u   /* 输入结构为空 */
#define VCODEC_HEVC_REJ_STREAM_NULL 21u  /* 码流的 CPU 指针为空 */
#define VCODEC_HEVC_REJ_STREAM_CAP 22u   /* 码流缓冲容量小于补齐后的长度 */
#define VCODEC_HEVC_REJ_CHROMA     23u   /* chroma_format_idc 不是 1，或
                                            separate_colour_plane_flag 为 1 */
#define VCODEC_HEVC_REJ_BIT_DEPTH  24u   /* 两个位深不同，或不是 8 位、10 位 */
#define VCODEC_HEVC_REJ_LAYOUT     25u   /* 布局层拒绝：尺寸、CTB、行距或对齐高度 */
#define VCODEC_HEVC_REJ_SLICE_CHOP 26u   /* wBadSliceChopping 不是 0 */
#define VCODEC_HEVC_REJ_SLICE_ORDER 27u  /* 片段之间有间隙或重叠 */
#define VCODEC_HEVC_REJ_STREAM_EXTRA 28u /* 片表覆盖范围之外还有字节 */
#define VCODEC_HEVC_REJ_TOTAL      29u

/*
 * 出参。Code 与返回值相同，为 VCODEC_HEVC_OK 或原因码。Field 是出错的字段名，
 * 是静态字符串，调用方原样打印（"priv.cpu"、"priv.size"）；原因在输入结构上时
 * 是字段名。Value 是字段的取值；无取值的原因时为 0。成功时 Code 为
 * VCODEC_HEVC_OK、Field 为 NULL、Value 为 0。
 *
 * Reg 与 SubCode 只在 Code 为 VCODEC_HEVC_REJ_WTAB 时有效：Reg 是出错条目的寄存器偏移，SubCode
 * 是写表核对层的原因码（vcodec_wtab.h 的 VCODEC_WTAB_REJ_*，例如重复写同一
 * 偏移为 VCODEC_WTAB_REJ_DUP）。Value 仍是该条目写的值或核对层给出的取值。
 * 写表入口（*_build）开始时把两者清 0；其它原因码不写这两项。
 */
typedef struct VCODEC_HEVC_ERROR {
   uint32_t     Code;
   const char  *Field;
   uint32_t     Value;
   uint32_t     Reg;
   uint32_t     SubCode;
} VCODEC_HEVC_ERROR;

/*
 * 库内部用：把写表层的出错结果（vcodec_wtab.h 的 VCODEC_WTAB_ERROR）转成
 * VCODEC_HEVC_ERROR：Code 为 VCODEC_HEVC_REJ_WTAB，Field、Value、Reg 原样带回，
 * SubCode 取写表层的原因码。返回 VCODEC_HEVC_REJ_WTAB；Err 可省（NULL）。
 * 入口与参考层共用这一份，写成头里的 static inline：两个 .c 不再互调（rockchip
 * 零环）。
 */
static inline uint32_t
vcodec_hevc_reject_wtab (VCODEC_HEVC_ERROR *Err,
                         const struct VCODEC_WTAB_ERROR *W)
{
   if (Err != NULL) {
      Err->Code    = VCODEC_HEVC_REJ_WTAB;
      Err->Field   = W->Field;
      Err->Value   = W->Value;
      Err->Reg     = W->Reg;
      Err->SubCode = W->Code;
   }
   return VCODEC_HEVC_REJ_WTAB;
}

/*
 * 写私有表的静态部分：按规范 9.3.2.2 把导入的 initValue 生成 CABAC 表，写到
 * 偏移 0（3 种 initType × 52 个 QP × 176 字节，共 27,456 字节）；其余三段清 0。
 * 调用方在建立作业槽与设备重建后各调用一次。这一部分在作业执行期间不变，同一
 * 块缓冲可以给多个作业共用。Cpu 是私有表的 CPU 指针；Size 是这块缓冲的字节
 * 数，须不小于 VCODEC_HEVC_PRIV_SIZE。返回 VCODEC_HEVC_OK 或原因码，Err 可省
 * （NULL）。
 */
uint32_t
vcodec_hevc_priv_init (void *Cpu, uint32_t Size, VCODEC_HEVC_ERROR *Err);

/*
 * 写 SPS/PPS 段：把同一份 112 字节的参数集写到全部 64 格，段尾（64 × 112 =
 * 7,168 字节）之外不写。Pic 是 DXVA 的图像参数，SPS 与 PPS 的字段都从它取；
 * PpsId 是片头解析出的 pps_id，写进每格的 pps_id 字段，也是硬件取格的下标，
 * 须小于 64。Cpu 是段的首字节，Size 是段的大小，须不小于
 * VCODEC_HEVC_PRIV_SPSPPS_SIZE。标准结构没有 VPS 号与 SPS 号，这两个字段写 0。
 *
 * tile：没有 tile 时列宽与行高各写一项，取整幅的 CTB 列数与行数；有 tile 时
 * 列数取 num_tile_columns_minus1 + 1，按 uniform_spacing_flag 选均匀或非均匀
 * 算法；非均匀的末列、末行取整幅的 CTB 数减去前面各项。每项写满 12 位，
 * 值为 CTB 数减 1（0 表示该项不用或只有 1 个 CTB）。列数超过 20 或行数超过 22
 * 时拒绝；非均匀的前几项之和大于等于整幅的 CTB 数时也拒绝。
 *
 * 不支持的取值返回原因码，Err 给出字段名与取值：Pic 为空、Cpu 为空、Size 不足、
 * pps_id 不小于 64、tile 越界。成功时 Code 为 VCODEC_HEVC_OK、Field 为 NULL、
 * Value 为 0。
 */
uint32_t
vcodec_hevc_spspps_write (const DXVA_PicParams_HEVC *Pic, uint32_t PpsId,
                          uint8_t *Cpu, uint32_t Size,
                          VCODEC_HEVC_ERROR *Err);

/*
 * 写缩放表段：DXVA 的量化矩阵按编码次序（4×4 与 8×8 的对角线扫描）给出，本
 * 函数按规范 6.5.3 生成扫描次序，换回光栅后按 scalingFactor_t 的布局写 1,360
 * 字节（偏移见 VCODEC_HEVC_SCL_*）：scalingfactor0 的 4×4、8×8、16×16、32×32
 * 四个块都转置后按行写，scalingfactor1 是 4×4 的光栅次序副本，scalingdc 是 16×16
 * 与 32×32 的 DC 项，段尾 4 字节 0。
 *
 * 只在 Pic->scaling_list_enabled_flag 为 1 时写。为 1 而没有 Qm 时拒绝：缺省与
 * 预测矩阵由主机推好，库不自己算。为 0 时整段不动，PresentOut 写 0，调用方不
 * 写 reg180、也不置 reg012 的 scanlist_addr_valid_en。PresentOut 可省（NULL），
 * 非 0 表示写了这一段。Cpu 是段的首字节，Size 是段的大小，须不小于
 * VCODEC_HEVC_SCL_SIZE。成功时 Code 为 VCODEC_HEVC_OK、Field 为 NULL、Value 为 0。
 */
uint32_t
vcodec_hevc_scaling_write (const DXVA_PicParams_HEVC *Pic,
                           const DXVA_Qmatrix_HEVC *Qm,
                           uint8_t *Cpu, uint32_t Size,
                           uint32_t *PresentOut,
                           VCODEC_HEVC_ERROR *Err);

/*
 * 片头解析的缓冲上限：短期集合的项数（负数与正数之和）按 16 收，帧间预测的
 * 循环项数是 NumDeltaPocs[RefRpsIdx] + 1，按 17 收；长期参考不超过 32 项。
 * 规范 7.4.8 的上限是 15 项（两数之和不超过 sps_max_dec_pic_buffering_minus1，
 * 后者不超过 15），写参考集表时按 15 核对。
 */
#define VCODEC_HEVC_ST_RPS_MAX_PICS     16u
#define VCODEC_HEVC_ST_RPS_MAX_DELTAS   17u
#define VCODEC_HEVC_LT_RPS_MAX_PICS     32u

/*
 * 片头里的短期参考集。Present 为 1 表示片头显式给出（sps_flag 为 0）；否则
 * 整个结构为 0，集合由 sps 的下标给出。InterRefPicSetPredictionFlag 为 1 时
 * 用 DeltaIdxMinus1、DeltaRps 与两组标志描述预测，UsedByCurrPicFlag 与
 * UseDeltaFlag 的下标从 0 到 NumDeltaPocsOfRefRpsIdx（含）；否则用
 * NumNegativePics、NumPositivePics 与两组 s0、s1 语法值描述。
 *
 * DeltaPocS0Minus1、DeltaPocS1Minus1 是语法里的 minus1 值，不是累积后的
 * delta POC；累积按 H.265 7.4.8 由调用方算。
 */
typedef struct VCODEC_HEVC_SLICE_SHORT_TERM_RPS {
   uint32_t  Present;
   uint32_t  InterRefPicSetPredictionFlag;
   uint32_t  DeltaIdxMinus1;
   int32_t   DeltaRps;
   uint32_t  NumDeltaPocsOfRefRpsIdx;
   uint32_t  UsedByCurrPicFlag[VCODEC_HEVC_ST_RPS_MAX_DELTAS];
   uint32_t  UseDeltaFlag[VCODEC_HEVC_ST_RPS_MAX_DELTAS];
   uint32_t  NumNegativePics;
   uint32_t  NumPositivePics;
   uint32_t  DeltaPocS0Minus1[VCODEC_HEVC_ST_RPS_MAX_PICS];
   uint32_t  UsedByCurrPicS0Flag[VCODEC_HEVC_ST_RPS_MAX_PICS];
   uint32_t  DeltaPocS1Minus1[VCODEC_HEVC_ST_RPS_MAX_PICS];
   uint32_t  UsedByCurrPicS1Flag[VCODEC_HEVC_ST_RPS_MAX_PICS];
} VCODEC_HEVC_SLICE_SHORT_TERM_RPS;

/*
 * 片头里的长期参考。Count 是 num_long_term_sps 与 num_long_term_pics 之和；
 * 前 NumLongTermSps 项经 lt_idx_sps 引用 SPS 的列表（LtIdxSps），其余各项带
 * PocLsbLt 与 UsedByCurrPicLtFlag。每一项都带 DeltaPocMsbPresentFlag，
 * 为 1 时 DeltaPocMsbCycleLt 有效。
 */
typedef struct VCODEC_HEVC_SLICE_LONG_TERM_RPS {
   uint32_t  Count;
   uint32_t  NumLongTermSps;
   uint32_t  NumLongTermPics;
   uint32_t  LtIdxSps[VCODEC_HEVC_LT_RPS_MAX_PICS];
   uint32_t  PocLsbLt[VCODEC_HEVC_LT_RPS_MAX_PICS];
   uint32_t  UsedByCurrPicLtFlag[VCODEC_HEVC_LT_RPS_MAX_PICS];
   uint32_t  DeltaPocMsbPresentFlag[VCODEC_HEVC_LT_RPS_MAX_PICS];
   uint32_t  DeltaPocMsbCycleLt[VCODEC_HEVC_LT_RPS_MAX_PICS];
} VCODEC_HEVC_SLICE_LONG_TERM_RPS;

/*
 * 一帧第一个片段的片头。只填到长期参考一节为止的语法；其后的
 * slice_temporal_mvp_enabled_flag、参考表修改与 CABAC 部分不读。IDR 片段
 * （NAL 类型 19、20）没有 POC 与参考集两节，这两个结构为 0。
 *
 * ShortTermRpsBits 是本解析器从 sps_flag 之后到集合体或下标结束读掉的位数；
 * ShortTermRpsBitsDxva 是 DXVA 的 wNumBitsForShortTermRPSInSlice。片头显式
 * 给出集合时两者应相等；用 SPS 下标时主机有两种填法（0，或下标的位数
 * ceil(log2(num_short_term_ref_pic_sets))），两种都接受。失败时 Out 不保证
 * 完整。
 */
typedef struct VCODEC_HEVC_SLICE {
   uint32_t                           NalUnitType;
   uint32_t                           FirstSliceSegmentInPicFlag;
   uint32_t                           PpsId;
   uint32_t                           SliceType;
   uint32_t                           PicOutputFlag;
   uint32_t                           ColourPlaneId;
   uint32_t                           PicOrderCntLsb;
   uint32_t                           ShortTermRefPicSetSpsFlag;
   uint32_t                           ShortTermRefPicSetIdx;
   VCODEC_HEVC_SLICE_SHORT_TERM_RPS  StRps;
   VCODEC_HEVC_SLICE_LONG_TERM_RPS   LtRps;
   uint32_t                           ShortTermRpsBits;
   uint32_t                           ShortTermRpsBitsDxva;
   uint32_t                           SliceCount;
} VCODEC_HEVC_SLICE;

/*
 * 解析一帧第一个片段的片头，取参考集表要用的语法。Slices 是 DXVA 的片控制
 * 数组，Stream 是这一帧的码流（CPU 指针），StreamSize 是码流的字节数。
 *
 * 第一个片段从 BSNALunitDataLocation 起（含起始码），读到长期参考的末项为止；
 * 依赖片段与其后的片段只核对 NAL 类型（0～9、16～21），不解析片头。RBSP 里的防竞争
 * 字节在读字节时去掉；起始码接受 00 00 01 与 00 00 00 01 两种。
 *
 * 第一个片段的 first_slice_segment_in_pic_flag 不是 1、片段越出码流、没有
 * 起始码、NAL 类型不是片段、参考集位数与 wNumBitsForShortTermRPSInSlice 不符
 * （显式集合时须等于读掉的位数；SPS 下标时须为 0 或读掉的位数）、或语法值越界（pps_id 不小于 64、slice_type 不是 0～2、集合下标越界、
 * 项数超过 16 或 32、delta 值超过 32,767 等）时返回原因码，Err 给出字段名
 * 与取值；码流在片头里耗尽时 Field 为 "rbsp"。
 */
uint32_t
vcodec_hevc_slice_parse (const DXVA_PicParams_HEVC *Pic,
                         const DXVA_Slice_HEVC_Short *Slices,
                         uint32_t SliceCount,
                         const uint8_t *Stream, uint32_t StreamSize,
                         VCODEC_HEVC_SLICE *Out, VCODEC_HEVC_ERROR *Err);

/*
 * 参考集表的布局：先 32 个长期项（每项 4 字节：16 位 POC 低位、1 位"用于
 * 本帧"、15 位 0），再 64 个短期集合（每个 48 字节：4 位负数个数、4 位正数
 * 个数、15 组"16 位 delta POC + 1 位用于本帧"，按 64 位对齐后再补 64 位 0）。
 * 表的整段是 VCODEC_HEVC_PRIV_RPS_SIZE（3,200）字节，偏移见
 * VCODEC_HEVC_PRIV_RPS_OFFSET。
 */
#define VCODEC_HEVC_RPS_LT_ENTRIES     32u
#define VCODEC_HEVC_RPS_ST_SETS        64u
#define VCODEC_HEVC_RPS_ST_SET_BYTES   48u
#define VCODEC_HEVC_RPS_ST_DELTAS      15u

/* "没有写"的下标：StWritten 与 RefRpsIdx 用。 */
#define VCODEC_HEVC_RPS_NO_INDEX       0xFFFFFFFFu

/*
 * 一个短期参考集：负数项按 delta POC 降序（-1、-2 依次），正数项按升序。
 * DeltaPoc 是累积后的值，不是语法里的减一值；UsedByCurrPic 表示该项是否属于
 * 本帧的 RefPicSetStCurrBefore 或 After。数组按片头解析的缓冲上限 16 留位；
 * 规范 7.4.8 的上限是 15 项，与参考集表每个集合的 15 组相同，被预测集合的
 * 项数超过 15 时写表拒绝。
 */
typedef struct VCODEC_HEVC_RPS_SET {
   uint32_t  NumNegativePics;
   int32_t   DeltaPocS0[VCODEC_HEVC_ST_RPS_MAX_PICS];
   uint32_t  UsedByCurrPicS0[VCODEC_HEVC_ST_RPS_MAX_PICS];
   uint32_t  NumPositivePics;
   int32_t   DeltaPocS1[VCODEC_HEVC_ST_RPS_MAX_PICS];
   uint32_t  UsedByCurrPicS1[VCODEC_HEVC_ST_RPS_MAX_PICS];
} VCODEC_HEVC_RPS_SET;

/*
 * 写参考集表的出参。StWritten 是写了的 st 下标（片头用下标时是该下标，片头
 * 显式且预测时是反推出的 RefRpsIdx；IDR、显式且不预测或反推失败时为
 * VCODEC_HEVC_RPS_NO_INDEX）。LtWritten 是写了的 lt 项数，LtIndex 是这些项的
 * 下标，按片头 `lt_idx_sps` 首次引用的次序排（片头不要求升序；同一个 k 重复
 * 引用时只记一次）。RefRpsIdx 是片头预测反推出的被预测集合下标，没有反推时为
 * VCODEC_HEVC_RPS_NO_INDEX。Set 是还原本帧短期集合的结果，供调用方核对；IDR
 * 帧不还原，Set 为 0。
 */
typedef struct VCODEC_HEVC_RPS {
   uint32_t             StWritten;
   uint32_t             LtWritten;
   uint32_t             LtIndex[VCODEC_HEVC_RPS_LT_ENTRIES];
   uint32_t             RefRpsIdx;
   VCODEC_HEVC_RPS_SET  Set;
} VCODEC_HEVC_RPS;

/*
 * 还原本帧的短期参考集：RefPicList 中有效（bPicEntry 不是 0xFF 或 0x7F）且
 * AssociatedFlag 为 0 的项，delta = PicOrderCntValList[i] − CurrPicOrderCntVal；
 * 负值按 delta 降序、正值按升序。项出现在 RefPicSetStCurrBefore 或 After 里时
 * 置"用于本帧"。两个参考的 POC 相同（delta 为 0）或 delta 重复时拒绝，因为
 * 规范要求集合里的 delta 严格单调。Out 与 Err 可省（NULL）。
 */
uint32_t
vcodec_hevc_rps_current (const DXVA_PicParams_HEVC *Pic,
                         VCODEC_HEVC_RPS_SET *Out, VCODEC_HEVC_ERROR *Err);

/*
 * 写参考集表（3,200 字节；布局与原因码见 reference.md 的"参考集表"一节）。
 *
 * IDR 帧（NAL 类型 19、20）不还原 RefPicList，整张表为 0。片头用 SPS 下标时
 * 写 st[ShortTermRefPicSetIdx] = 还原的集合；片头显式且不预测时 st 段为 0；
 * 片头显式且预测时反推一组 st[RefRpsIdx]，使硬件按规范 7.4.8 由它、DeltaRps
 * 与两组标志推出的集合中"用于本帧"的各项等于还原的集合中"用于本帧"的各项
 * （不用于本帧的 Foll 项在 DPB 里可以缺失，不参与比较）。RefRpsIdx =
 * num_short_term_ref_pic_sets − (DeltaIdxMinus1 + 1)，被反推的集合项数是
 * ucNumDeltaPocsOfRefRpsIdx。长期参考经 lt_idx_sps 引用时写 lt[k]：POC 低位
 * 取所配的长期参考，"用于本帧"按它是否在 RefPicSetLtCurr，配对按
 * RefPicSetLtCurr 的次序，显式锚点带 delta_poc_msb_present_flag 时按完整 POC
 * 定位（8.3.2）；不用于本帧的 lt_idx_sps 项在没有可配的长期参考时写低位 0。
 * 显式给出的长期项由硬件自己解析，不写表。
 *
 * log2_max_pic_order_cnt_lsb_minus4 大于 12、反推无解、集合超过 15 项、用于
 * 本帧的长期参考配不上时返回原因码，Err 给出字段名与取值，Cpu 不动（不写半张
 * 表）。Cpu 是段的首字节，Size 是段的大小，须不小于 VCODEC_HEVC_PRIV_RPS_SIZE。
 * Out 与 Err 可省（NULL）。
 */
uint32_t
vcodec_hevc_rps_write (const DXVA_PicParams_HEVC *Pic,
                       const VCODEC_HEVC_SLICE *Slice,
                       uint8_t *Cpu, uint32_t Size,
                       VCODEC_HEVC_RPS *Out, VCODEC_HEVC_ERROR *Err);

/*
 * 参考的表面表：128 项，按 DXVA 的 Index7Bits 取。LumaGpu 是亮度平面的 GPU
 * 地址（表面起点），ColmvGpu 是这一帧 colmv 的 GPU 地址；两者都不为 0 表示表面
 * 已经分配。Stride（字节）、HeightAligned（行）与 BitDepth（8 或 10）是这个表面
 * 的布局：硬件对全部参考只用一套行距与亮度平面大小（reg018～020，取自输出表面），
 * 因此入口要求当前表面的三项等于 OutputStride、OutputHeight 与码流的位深，参考
 * 层把三项与当前表面不同的参考按缺失处理。ColmvValid 为 1 表示该号最近一次解码
 * 已提交且尺寸相同，可以作参考。
 */
#define VCODEC_HEVC_SURFACE_COUNT    128u

typedef struct VCODEC_HEVC_SURFACE {
   uint32_t     LumaGpu;
   uint32_t     ColmvGpu;
   uint32_t     Stride;
   uint32_t     HeightAligned;
   uint32_t     BitDepth;
   uint8_t      ColmvValid;
} VCODEC_HEVC_SURFACE;

/*
 * 参考的项数：DXVA 的 RefPicList 有十五项，硬件有十六个参考格。写表时第十五格
 * （下标 15）的 POC 写 0、地址填错误参考。
 */
#define VCODEC_HEVC_REF_LIST_COUNT   15u

/*
 * 参考与 POC 的出参。MissingRefs 的 bit i 为 1 表示 RefPicList[i] 有 bPicEntry
 * 不是 0xFF 或 0x7F，但表面缺失、colmv 无效，或 Stride、HeightAligned、BitDepth
 * 与当前表面不同；空槽不算缺失。ValidRefs 是写进
 * reg099 的整字：bPicEntry 有效的槽置 1（包括换成错误参考的槽），每四位一组、
 * 组后四位 0。错误参考是哪一项由三个互斥的字段区分：ErrorGray 为 1 表示它是
 * 调用方给的灰色表面（这时 ErrorRef 没有取值）；ErrorGray 为 0 而
 * ErrorIsCurrent 为 1 表示它是当前帧（ErrorRef 是当前帧的 Index7Bits）；
 * 两者都为 0 表示它是可用的参考（ErrorRef 是它的 Index7Bits）。
 * ErrorIntraMode 为 1 表示 reg021 的 error_intra_mode 写 1：错误参考是当前帧
 * 且没有灰色表面时。
 */
typedef struct VCODEC_HEVC_REFS {
   uint32_t     MissingRefs;
   uint32_t     ValidRefs;
   uint32_t     ErrorRef;
   uint32_t     ErrorIsCurrent;
   uint32_t     ErrorIntraMode;
   uint32_t     ErrorGray;
} VCODEC_HEVC_REFS;

/*
 * 写参考与 POC 的寄存器：reg021 的 error_intra_mode、reg065 的当前图 POC、
 * reg067～082 的十六个参考 POC、reg099 的参考有效位、reg103 的
 * ref_pic_layer_same_with_cur、reg132 的错误参考、reg164～179 的参考帧地址、
 * reg181～196 的参考 colmv 与 reg200～204 的 POC 高位。
 *
 * 参考按 DXVA 的 RefPicList 次序填：bPicEntry 不是 0xFF 或 0x7F 的槽有效，
 * POC 取 PicOrderCntValList[i]；有效但不可用（表面缺失、colmv 无效或布局与当前
 * 表面不同）的槽、以及空槽都换成错误参考的地址与 colmv，空槽的 POC 写 0。
 * 第十六格写 0 的 POC 与错误参考的
 * 地址，它没有 reg099 有效位，POC 高位也写 0。错误参考取 POC 与当前帧最接近的
 * 可用参考，差相同时取列表中靠前的一项；没有可用参考时取当前帧，ErrorIntraMode
 * 置 1。错误参考是当前帧时，换成它的槽在 POC 高位写 3，其余为 0，reg202、
 * reg203 与当前图的 reg204 写 0。MPP 只对空槽写 3；这里的"换成它的槽"包括
 * 空槽与有 bPicEntry 但不可用的槽，后者保留自己的 POC，写 3 才能与当前帧分开。
 *
 * Table 是已初始化的写表，本函数只追加、不排序、不核对；失败时条目数恢复为调用
 * 前的值。Pic 为空、Table 为空、Surfaces 为空、CurrPic 的 bPicEntry 为 0xFF 或
 * Index7Bits 为 0x7F、当前表面缺失、写表已满时返回原因码。Out 与 Err 可省（NULL）。
 *
 * Gray 是调用方给的错误参考表面（解码器自有的一块灰色表面），可为 NULL：没有可用
 * 参考且它的 LumaGpu 与 ColmvGpu 都非 0 时，错误参考用它的地址，reg021 的
 * error_intra_mode 写 0，POC 高位不写 3；为 NULL 或地址不全时与没有灰色表面相同
 * （错误参考是当前帧）。有可用参考时不看 Gray。
 */
uint32_t
vcodec_hevc_refs_write (const DXVA_PicParams_HEVC *Pic,
                        const VCODEC_HEVC_SURFACE *Surfaces,
                        const VCODEC_HEVC_SURFACE *Gray,
                        RKG_VID_SUB_PRIV *Table,
                        VCODEC_HEVC_REFS *Out, VCODEC_HEVC_ERROR *Err);

/*
 * 入口 vcodec_hevc_build 的输入，每帧一份。
 *
 * Pic 与 Slices 是 DXVA 的图像参数与片表；Qm 可为空，缩放表关闭时不读，打开时
 * 为空则拒绝。码流缓冲由 StreamGpu、StreamCpu、StreamLength 与 StreamCapacity
 * 给出，只放这一帧的片段：每片段以三字节或四字节起始码开头，NAL 类型为 0～9
 * 或 16～21，按片表次序首尾相接，覆盖整个 StreamLength，片外没有别的字节。
 * StreamCpu 可写：入口把 StreamLength 到 align(StreamLength, 16) + 64 之间的
 * 字节清 0，reg016 写补齐后的长度；StreamCapacity 是缓冲的字节数，须不小于这个
 * 长度。硬件从缓冲起点自己解析参数集与片头，不读片表的位置。
 *
 * Surfaces 是 128 项的表面表，按 CurrPic 与 RefPicList 的 Index7Bits 取；当前
 * 表面须已分配，它的 Stride、HeightAligned、BitDepth 须等于 OutputStride、
 * OutputHeight 与码流的位深，否则以 VCODEC_HEVC_REJ_CUR_PIC 拒绝。OutputStride 是输出行距（字节，16 的倍数且不小于
 * align(字节宽, 64)），OutputHeight 是对齐高度（8 的倍数且不小于 align(高, 8)）；
 * 宽、高、位深与 CTB 从 Pic 取。PrivGpu 与 PrivCpu 是这一帧私有表的两处地址，
 * SPS/PPS 格、参考集表与缩放表由本函数写进去；CABAC 表由
 * vcodec_hevc_priv_init 预先写一次。RcbGpu 是行缓冲块的起点，各类的偏移由
 * vcodec_hevc_layout 给出。ResvStart 与 ResvSize 是本进程的预留区，只用于本地
 * 核对。TimeoutThreshold 为 0 时 reg032 按像素数分档，非 0 时原样写该值
 * （故障用例写 1）。GrayErrorSurface 是调用方给的错误参考表面（解码器自有的
 * 灰色表面），可为 NULL：交给参考层，没有可用参考时作错误参考（见
 * vcodec_hevc_refs_write）。
 */
typedef struct VCODEC_HEVC_BUILD_IN {
   const DXVA_PicParams_HEVC   *Pic;
   const DXVA_Qmatrix_HEVC     *Qm;
   const DXVA_Slice_HEVC_Short *Slices;
   uint32_t                     SliceCount;
   uint32_t                     StreamGpu;
   uint8_t                     *StreamCpu;
   uint32_t                     StreamLength;
   uint32_t                     StreamCapacity;
   const VCODEC_HEVC_SURFACE   *Surfaces;
   uint32_t                     OutputStride;
   uint32_t                     OutputHeight;
   uint32_t                     PrivGpu;
   uint8_t                     *PrivCpu;
   uint32_t                     RcbGpu;
   uint64_t                     ResvStart;
   uint64_t                     ResvSize;
   uint32_t                     TimeoutThreshold;
   const VCODEC_HEVC_SURFACE   *GrayErrorSurface;
} VCODEC_HEVC_BUILD_IN;

/*
 * 入口的出参。PpsId 是片头解析出的 pps_id，也是 SPS/PPS 格的取项下标；
 * StWritten、LtWritten 与 LtIndex 说明参考集表写了哪几项（含义见
 * VCODEC_HEVC_RPS）；RefRpsIdx 是片头预测反推出的被预测集合下标；MissingRefs
 * 的 bit i 为 1 表示 RefPicList[i] 有 bPicEntry 但不可用（含义见 VCODEC_HEVC_REFS）；
 * SliceCount 是本帧的片段数。ErrorIsCurrent 与 ErrorGray 是参考层选出的错误
 * 参考类别（含义见 VCODEC_HEVC_REFS：ErrorGray 为 1 是灰色表面；ErrorGray 为 0
 * 而 ErrorIsCurrent 为 1 是当前帧；两者都为 0 是最接近 POC 的可用参考），调用方
 * 写进"参考缺失"那一行的日志。成功时 Out 的这些项都已填好，调用方按
 * MissingRefs 对每个缺失参考各写一条日志。
 */
typedef struct VCODEC_HEVC_BUILD_OUT {
   uint32_t     PpsId;
   uint32_t     StWritten;
   uint32_t     LtWritten;
   uint32_t     LtIndex[VCODEC_HEVC_RPS_LT_ENTRIES];
   uint32_t     RefRpsIdx;
   uint32_t     MissingRefs;
   uint32_t     SliceCount;
   uint32_t     ErrorIsCurrent;
   uint32_t     ErrorGray;
} VCODEC_HEVC_BUILD_OUT;

/*
 * 图像级寄存器与入口，每帧调用一次：核对并补零码流、写 SPS/PPS 格、参考集表与
 * 缩放表，再填公共、参数、地址、POC 高位与统计五段，按偏移升序输出到 Priv，出
 * 表前按内核的规则核对一遍。参考与 POC 的偏移（reg021、reg065、reg067～082、
 * reg099、reg103、reg132、reg164～179、reg181～196 与 reg200～204）由参考层写，
 * 本函数不重复写。缩放表关闭时不写 reg180，reg012 的 scanlist_addr_valid_en
 * 为 0；打开时写该段地址并把这一位置 1。帧内没有可用参考时 reg021 的
 * error_intra_mode 为 1，错误参考的格在 POC 高位写 3。Err 可省（NULL）。
 */
uint32_t
vcodec_hevc_build (const VCODEC_HEVC_BUILD_IN *In, RKG_VID_SUB_PRIV *Priv,
                   VCODEC_HEVC_BUILD_OUT *Out, VCODEC_HEVC_ERROR *Err);

/* 原因码的短名（OK、PIC_NULL、CHROMA 等）；未知码返回 "?"。 */
const char *
vcodec_hevc_reason_name (uint32_t Code);

#endif /* VCODEC_HEVC_H */
