/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-COM

/*
 * VDPU381（瑞芯微称 VDPU34X）的寄存器：五段的单元内字节偏移，以及本库用到的
 * 字段的移位与宽度。写表里的 Reg 就是这个字节偏移，寄存器号 = 偏移 / 4。
 *
 * 位与宽度照 MPP 的 vdpu34x_com.h 与主线的 rkvdec-vdpu381-regs.h；字段名按
 * 本库的用途自定。段的范围见 rk3588gpu-win/docs/video/decode-regs/common/design.md。
 */

#ifndef VDPU381_REGS_H
#define VDPU381_REGS_H

#include <stdint.h>

#include "vcodec_layout.h"
#include "vcodec_wtab.h"

/* 五段的起始偏移（字节）。段尾是每段最后一个寄存器的偏移，用于核对段与段
 * 不重叠、也不越过内核允许写的上界 0x458。 */
#define VDPU381_SEG_COMMON_BASE    0x020u  /* 寄存器 8～32：公共 */
#define VDPU381_SEG_PARAM_BASE     0x100u  /* 寄存器 64～112：参数 */
#define VDPU381_SEG_ADDR_BASE      0x200u  /* 寄存器 128～197：地址 */
#define VDPU381_SEG_POC_HIGH_BASE  0x320u  /* 寄存器 200～204：POC 高位 */
#define VDPU381_SEG_STAT_BASE      0x400u  /* 寄存器 256～277：统计 */

#define VDPU381_SEG_COMMON_END     0x080u
#define VDPU381_SEG_PARAM_END      0x1C0u
#define VDPU381_SEG_ADDR_END       0x314u
#define VDPU381_SEG_POC_HIGH_END   0x330u
#define VDPU381_SEG_STAT_END       0x454u

/* 寄存器号到写表里的字节偏移。地址段与统计段里没有字段的寄存器也用它。 */
#define VDPU381_REG(n) ((uint32_t)(n) * 4u)

/* 公共段（寄存器 8～32）。内核自管的 0x028、0x02C 不在这里：本库不写。 */
#define VDPU381_REG_IN_OUT           0x020u  /* reg008：字节序与交换 */
#define VDPU381_REG_DEC_MODE         0x024u  /* reg009：解码格式 */
#define VDPU381_REG_SECONDARY_EN     0x030u  /* reg012：次要使能 */
#define VDPU381_REG_EN_MODE_SET      0x034u  /* reg013：错误与中断模式 */
#define VDPU381_REG_FBC_PARAM        0x038u  /* reg014：帧缓冲压缩参数 */
#define VDPU381_REG_STREAM_PARAM     0x03Cu  /* reg015：码流参数 */
#define VDPU381_REG_STREAM_LEN       0x040u  /* reg016：码流长度 */
#define VDPU381_REG_SLICE_NUM        0x044u  /* reg017：片数上限 */
#define VDPU381_REG_Y_HOR_STRIDE     0x048u  /* reg018：亮度行距 */
#define VDPU381_REG_UV_HOR_STRIDE    0x04Cu  /* reg019：色度行距 */
#define VDPU381_REG_Y_STRIDE         0x050u  /* reg020：亮度平面大小 */
#define VDPU381_REG_ERROR_CTRL       0x054u  /* reg021：错误处理 */
#define VDPU381_REG_ERR_ROI_START    0x058u  /* reg022：错误 ROI 起点 */
#define VDPU381_REG_ERR_ROI_END      0x05Cu  /* reg023：错误 ROI 终点 */
#define VDPU381_REG_CABAC_ERR_EN_LO  0x060u  /* reg024：CABAC 错误使能低 32 位 */
#define VDPU381_REG_CABAC_ERR_EN_HI  0x064u  /* reg025：CABAC 错误使能高 30 位 */
#define VDPU381_REG_BLOCK_GATING     0x068u  /* reg026：块门控 */
#define VDPU381_REG_CORE_SAFE_PIXELS 0x06Cu  /* reg027：核安全像素坐标 */
#define VDPU381_REG_MULTI_CORE_CTRL  0x070u  /* reg028：多核与 POC 控制 */
#define VDPU381_REG_SCALE_DOWN_CTRL  0x074u  /* reg029：缩放控制 */
#define VDPU381_REG_Y_SCALE_STRIDE   0x078u  /* reg030：亮度缩放行距 */
#define VDPU381_REG_UV_SCALE_STRIDE  0x07Cu  /* reg031：色度缩放行距 */
#define VDPU381_REG_TIMEOUT          0x080u  /* reg032：硬件超时阈值 */

#define VDPU381_REG009_DEC_MODE_SHIFT          0u
#define VDPU381_REG009_DEC_MODE_WIDTH          10u

#define VDPU381_REG012_WR_DDR_ALIGN_EN_SHIFT   0u
#define VDPU381_REG012_WR_DDR_ALIGN_EN_WIDTH   1u

#define VDPU381_REG012_COLMV_COMPRESS_EN_SHIFT 1u
#define VDPU381_REG012_COLMV_COMPRESS_EN_WIDTH 1u

#define VDPU381_REG012_FBC_E_SHIFT             2u
#define VDPU381_REG012_FBC_E_WIDTH             1u

#define VDPU381_REG012_BUSPR_SLOT_DISABLE_SHIFT 4u
#define VDPU381_REG012_BUSPR_SLOT_DISABLE_WIDTH 1u

#define VDPU381_REG012_ERROR_INFO_EN_SHIFT     5u
#define VDPU381_REG012_ERROR_INFO_EN_WIDTH     1u

#define VDPU381_REG012_INFO_COLLECT_EN_SHIFT   6u
#define VDPU381_REG012_INFO_COLLECT_EN_WIDTH   1u

#define VDPU381_REG012_WAIT_RESET_EN_SHIFT     7u
#define VDPU381_REG012_WAIT_RESET_EN_WIDTH     1u

#define VDPU381_REG012_SCANLIST_ADDR_VALID_EN_SHIFT 8u
#define VDPU381_REG012_SCANLIST_ADDR_VALID_EN_WIDTH 1u

#define VDPU381_REG012_SCALE_DOWN_EN_SHIFT     9u
#define VDPU381_REG012_SCALE_DOWN_EN_WIDTH     1u

#define VDPU381_REG012_ERROR_CFG_WR_DISABLE_SHIFT 10u
#define VDPU381_REG012_ERROR_CFG_WR_DISABLE_WIDTH 1u

#define VDPU381_REG013_TIMEOUT_MODE_SHIFT      0u
#define VDPU381_REG013_TIMEOUT_MODE_WIDTH      1u

#define VDPU381_REG013_REQ_TIMEOUT_RST_SEL_SHIFT 1u
#define VDPU381_REG013_REQ_TIMEOUT_RST_SEL_WIDTH 1u

#define VDPU381_REG013_DEC_COMMONIRQ_MODE_SHIFT 3u
#define VDPU381_REG013_DEC_COMMONIRQ_MODE_WIDTH 1u

#define VDPU381_REG013_STMERROR_WAITDECFIFO_EMPTY_SHIFT 6u
#define VDPU381_REG013_STMERROR_WAITDECFIFO_EMPTY_WIDTH 1u

#define VDPU381_REG013_H26X_STREAMD_ERROR_MODE_SHIFT 9u
#define VDPU381_REG013_H26X_STREAMD_ERROR_MODE_WIDTH 1u

#define VDPU381_REG013_ALLOW_NOT_WR_UNREF_BFRAME_SHIFT 12u
#define VDPU381_REG013_ALLOW_NOT_WR_UNREF_BFRAME_WIDTH 1u

#define VDPU381_REG013_FBC_OUTPUT_WR_DISABLE_SHIFT 13u
#define VDPU381_REG013_FBC_OUTPUT_WR_DISABLE_WIDTH 1u

#define VDPU381_REG013_COLMV_ERROR_MODE_SHIFT  15u
#define VDPU381_REG013_COLMV_ERROR_MODE_WIDTH  1u

#define VDPU381_REG013_H26X_ERROR_MODE_SHIFT   18u
#define VDPU381_REG013_H26X_ERROR_MODE_WIDTH   1u

#define VDPU381_REG013_YCACHERD_PRIOR_SHIFT    21u
#define VDPU381_REG013_YCACHERD_PRIOR_WIDTH    1u

#define VDPU381_REG013_CUR_PIC_IS_IDR_SHIFT    24u
#define VDPU381_REG013_CUR_PIC_IS_IDR_WIDTH    1u

#define VDPU381_REG013_RIGHT_AUTO_RST_DISABLE_SHIFT 26u
#define VDPU381_REG013_RIGHT_AUTO_RST_DISABLE_WIDTH 1u

#define VDPU381_REG013_FRAME_END_ERR_RST_FLAG_SHIFT 27u
#define VDPU381_REG013_FRAME_END_ERR_RST_FLAG_WIDTH 1u

#define VDPU381_REG013_RD_PRIOR_MODE_SHIFT     28u
#define VDPU381_REG013_RD_PRIOR_MODE_WIDTH     1u

#define VDPU381_REG013_RD_CTRL_PRIOR_MODE_SHIFT 29u
#define VDPU381_REG013_RD_CTRL_PRIOR_MODE_WIDTH 1u

#define VDPU381_REG013_FILTER_OUTBUF_MODE_SHIFT 31u
#define VDPU381_REG013_FILTER_OUTBUF_MODE_WIDTH 1u

#define VDPU381_REG015_RLC_MODE_DIRECT_WRITE_SHIFT 0u
#define VDPU381_REG015_RLC_MODE_DIRECT_WRITE_WIDTH 1u

#define VDPU381_REG015_RLC_MODE_SHIFT          1u
#define VDPU381_REG015_RLC_MODE_WIDTH          1u

#define VDPU381_REG015_STRM_START_BIT_SHIFT    5u
#define VDPU381_REG015_STRM_START_BIT_WIDTH    7u

#define VDPU381_REG017_SLICE_NUM_SHIFT         0u
#define VDPU381_REG017_SLICE_NUM_WIDTH         25u

#define VDPU381_REG018_Y_HOR_STRIDE_SHIFT      0u
#define VDPU381_REG018_Y_HOR_STRIDE_WIDTH      16u

#define VDPU381_REG019_UV_HOR_STRIDE_SHIFT     0u
#define VDPU381_REG019_UV_HOR_STRIDE_WIDTH     16u

#define VDPU381_REG020_Y_STRIDE_SHIFT          0u
#define VDPU381_REG020_Y_STRIDE_WIDTH          28u

#define VDPU381_REG021_INTER_ERROR_PRC_MODE_SHIFT 0u
#define VDPU381_REG021_INTER_ERROR_PRC_MODE_WIDTH 1u

#define VDPU381_REG021_ERROR_INTRA_MODE_SHIFT  1u
#define VDPU381_REG021_ERROR_INTRA_MODE_WIDTH  1u

#define VDPU381_REG021_ERROR_DEB_EN_SHIFT      2u
#define VDPU381_REG021_ERROR_DEB_EN_WIDTH      1u

#define VDPU381_REG025_CABAC_ERR_EN_HIGHBITS_SHIFT 0u
#define VDPU381_REG025_CABAC_ERR_EN_HIGHBITS_WIDTH 30u

#define VDPU381_REG026_BLOCK_GATING_SHIFT      0u
#define VDPU381_REG026_BLOCK_GATING_WIDTH      20u

#define VDPU381_REG026_REG_CFG_GATING_EN_SHIFT 31u
#define VDPU381_REG026_REG_CFG_GATING_EN_WIDTH 1u

/* 参数段（寄存器 64～112），H.264 用到的部分。 */
#define VDPU381_REG_H26X_SET         0x100u  /* reg064：首片与码流形态 */
#define VDPU381_REG_CUR_TOP_POC      0x104u  /* reg065：当前顶场 POC */
#define VDPU381_REG_CUR_BOT_POC      0x108u  /* reg066：当前底场 POC */
#define VDPU381_REG_REF_POC          0x10Cu  /* reg067～098：三十二个场 POC */
#define VDPU381_REG_REF_INFO         0x18Cu  /* reg099～102：每参考 8 位 */
#define VDPU381_REG_ERROR_REF_INFO   0x1C0u  /* reg112：错误参考的场信息 */

#define VDPU381_REG064_H26X_FRAME_ORSLICE_SHIFT 0u
#define VDPU381_REG064_H26X_FRAME_ORSLICE_WIDTH 1u

#define VDPU381_REG064_H26X_RPS_MODE_SHIFT     1u
#define VDPU381_REG064_H26X_RPS_MODE_WIDTH     1u

#define VDPU381_REG064_H26X_STREAM_MODE_SHIFT  2u
#define VDPU381_REG064_H26X_STREAM_MODE_WIDTH  1u

#define VDPU381_REG064_H26X_STREAM_LASTPACKET_SHIFT 3u
#define VDPU381_REG064_H26X_STREAM_LASTPACKET_WIDTH 1u

#define VDPU381_REG064_H264_FIRSTSLICE_FLAG_SHIFT 4u
#define VDPU381_REG064_H264_FIRSTSLICE_FLAG_WIDTH 1u

/* 每参考一格 8 位：位 0～3 的四个标志，格子按 8 位排。 */
#define VDPU381_REF_INFO_SLOT_BITS           8u
#define VDPU381_REF_INFO_SLOTS_PER_REG       4u

#define VDPU381_REF_INFO_REF_FIELD_BIT       0u
#define VDPU381_REF_INFO_TOP_FIELD_USED_BIT  1u
#define VDPU381_REF_INFO_BOT_FIELD_USED_BIT  2u
#define VDPU381_REF_INFO_COLMV_USED_BIT      3u

/* 第 slot 格所在的寄存器与格内的位偏移。slot 取 0～15。 */
#define VDPU381_REF_INFO_REG(slot) \
   (VDPU381_REG_REF_INFO + ((uint32_t)(slot) / VDPU381_REF_INFO_SLOTS_PER_REG) * 4u)
#define VDPU381_REF_INFO_SLOT_SHIFT(slot) \
   (((uint32_t)(slot) % VDPU381_REF_INFO_SLOTS_PER_REG) * VDPU381_REF_INFO_SLOT_BITS)

#define VDPU381_REG112_REF_ERROR_FIELD_SHIFT   0u
#define VDPU381_REG112_REF_ERROR_FIELD_WIDTH   1u

#define VDPU381_REG112_REF_ERROR_TOPFIELD_SHIFT 1u
#define VDPU381_REG112_REF_ERROR_TOPFIELD_WIDTH 1u

#define VDPU381_REG112_REF_ERROR_TOPFIELD_USED_SHIFT 2u
#define VDPU381_REG112_REF_ERROR_TOPFIELD_USED_WIDTH 1u

#define VDPU381_REG112_REF_ERROR_BOTFIELD_USED_SHIFT 3u
#define VDPU381_REG112_REF_ERROR_BOTFIELD_USED_WIDTH 1u

/* 地址段（寄存器 128～197）。码流、输出、colmv、行缓冲、私有表三段与参考帧。 */
#define VDPU381_REG_RLC_BASE         0x200u  /* reg128：码流起点 */
#define VDPU381_REG_RLCWRITE_BASE    0x204u  /* reg129：码流写回起点 */
#define VDPU381_REG_DECOUT_BASE      0x208u  /* reg130：输出表面起点 */
#define VDPU381_REG_COLMV_CUR_BASE   0x20Cu  /* reg131：当前帧 colmv */
#define VDPU381_REG_ERROR_REF_BASE   0x210u  /* reg132：错误参考的表面 */
#define VDPU381_REG_RCB_INTRA_BASE   0x214u  /* reg133：行缓冲，帧内（行） */
#define VDPU381_REG_RCB_TRANSD_ROW   0x218u  /* reg134：行缓冲，变换（行） */
#define VDPU381_REG_RCB_TRANSD_COL   0x21Cu  /* reg135：行缓冲，变换（列） */
#define VDPU381_REG_RCB_STRMD_ROW    0x220u  /* reg136：行缓冲，码流（行） */
#define VDPU381_REG_RCB_INTER_ROW    0x224u  /* reg137：行缓冲，帧间（行） */
#define VDPU381_REG_RCB_INTER_COL    0x228u  /* reg138：行缓冲，帧间（列） */
#define VDPU381_REG_RCB_DBLK_BASE    0x22Cu  /* reg139：行缓冲，去块 */
#define VDPU381_REG_RCB_SAO_BASE     0x230u  /* reg140：行缓冲，SAO */
#define VDPU381_REG_RCB_FBC_BASE     0x234u  /* reg141：行缓冲，FBC */
#define VDPU381_REG_RCB_FILT_COL     0x238u  /* reg142：行缓冲，滤波（列） */
#define VDPU381_REG_ADDR_RSVD_143    0x23Cu  /* reg143～159：保留，写 0 */
#define VDPU381_REG_DELTA_PROB_BASE  0x280u  /* reg160：仅 VP9 用，写 0 */
#define VDPU381_REG_PPS_HEAD_BASE    0x284u  /* reg161：SPS/PPS 格 */
#define VDPU381_REG_LAST_PROB_BASE   0x288u  /* reg162：仅 VP9 用，写 0 */
#define VDPU381_REG_RPS_BASE         0x28Cu  /* reg163：初始参考表 */
#define VDPU381_REG_REF_BASE         0x290u  /* reg164～179：十六个参考帧 */
#define VDPU381_REG_SCANLIST_BASE    0x2D0u  /* reg180：缩放表 */
#define VDPU381_REG_REF_COLMV_BASE   0x2D4u  /* reg181～196：十六个参考的 colmv */
#define VDPU381_REG_CABAC_TABLE_BASE 0x314u  /* reg197：CABAC 表 */

#define VDPU381_REF_COUNT            16u

/* POC 高位段（寄存器 200～204）：每参考 4 位，每寄存器 8 个参考。 */
#define VDPU381_REG_REF_POC_HIGH     0x320u  /* reg200～203：三十二个参考 */
#define VDPU381_REG_CUR_POC_HIGH     0x330u  /* reg204：当前图的 POC 高位 */

#define VDPU381_POC_HIGH_REF_BITS            4u
#define VDPU381_POC_HIGH_REFS_PER_REG        8u

#define VDPU381_POC_HIGH_REF_REG(ref) \
   (VDPU381_REG_REF_POC_HIGH + ((uint32_t)(ref) / VDPU381_POC_HIGH_REFS_PER_REG) * 4u)
#define VDPU381_POC_HIGH_REF_SHIFT(ref) \
   (((uint32_t)(ref) % VDPU381_POC_HIGH_REFS_PER_REG) * VDPU381_POC_HIGH_REF_BITS)

#define VDPU381_REG204_CUR_POC_HIGH_SHIFT      0u
#define VDPU381_REG204_CUR_POC_HIGH_WIDTH      4u

/* 统计段（寄存器 256～277）。本库写其中 17 个；0x41C（工作计数）与
 * 0x424～0x430（性能选择）由内核管，不写。下面只列要设字段的三个。 */
#define VDPU381_REG_STAT_PERF_CTRL0  0x400u  /* reg256 */
#define VDPU381_REG_STAT_PERF_CTRL1  0x404u  /* reg257 */
#define VDPU381_REG_STAT_QOS_CTRL    0x438u  /* reg270 */
#define VDPU381_REG_STAT_QOS_WAIT    0x43Cu  /* reg271 */

#define VDPU381_REG256_AXI_PERF_WORK_E_SHIFT   0u
#define VDPU381_REG256_AXI_PERF_WORK_E_WIDTH   1u

#define VDPU381_REG256_AXI_PERF_CLR_E_SHIFT    1u
#define VDPU381_REG256_AXI_PERF_CLR_E_WIDTH    1u

#define VDPU381_REG256_AXI_CNT_TYPE_SHIFT      3u
#define VDPU381_REG256_AXI_CNT_TYPE_WIDTH      1u

#define VDPU381_REG257_ADDR_ALIGN_TYPE_SHIFT   0u
#define VDPU381_REG257_ADDR_ALIGN_TYPE_WIDTH   2u

#define VDPU381_REG270_BUS2MC_BUFFER_QOS_LEVEL_SHIFT 0u
#define VDPU381_REG270_BUS2MC_BUFFER_QOS_LEVEL_WIDTH 8u

#define VDPU381_REG270_AXI_RD_HURRY_LEVEL_SHIFT 16u
#define VDPU381_REG270_AXI_RD_HURRY_LEVEL_WIDTH 2u

#define VDPU381_REG270_AXI_WR_QOS_SHIFT        20u
#define VDPU381_REG270_AXI_WR_QOS_WIDTH        2u

#define VDPU381_REG270_AXI_WR_HURRY_LEVEL_SHIFT 24u
#define VDPU381_REG270_AXI_WR_HURRY_LEVEL_WIDTH 2u

#define VDPU381_REG270_AXI_RD_QOS_SHIFT        28u
#define VDPU381_REG270_AXI_RD_QOS_WIDTH        2u

/* 把 value 取低 width 位后左移 shift 位，给一个寄存器字用。width 为 32 时
 * 取整个 32 位；shift 与 width 之和必须不大于 32，调用方保证。 */
uint32_t vdpu381_field_pack(uint32_t value, uint32_t shift, uint32_t width);

/*
 * VDPU381 三种格式（H.264、HEVC、VP9）共用的写表段。
 *
 * 下面的函数都直接追加到已由 vcodec_wtab_init 初始化的写表，不排序、不核对；
 * 入口写完五段后调 vcodec_wtab_finish。返回 VCODEC_WTAB_OK 或核对层的原因码
 * （VCODEC_WTAB_REJ_*）。出错时 W 给出：Code 为核对层原因码，Field 与 Value
 * 为核对层给出的字段名与取值，Reg 为追加失败的那一条的寄存器偏移。各格式的
 * 入口把它转成自己的 *_ERROR：Code 为该格式的 WTAB，Reg、SubCode 取 W 的
 * Reg、Code。W 可省（NULL）。
 */
/* 追加一条普通值或地址值；表满时 W->Reg 是这一条的偏移。 */
uint32_t vdpu381_add_value(RKG_VID_SUB_PRIV *Table, uint32_t Reg,
                           uint32_t Value, VCODEC_WTAB_ERROR *W);
uint32_t vdpu381_add_addr(RKG_VID_SUB_PRIV *Table, uint32_t Reg,
                          uint32_t Iova, VCODEC_WTAB_ERROR *W);

/*
 * 公共段（寄存器 8～32）里各格式取值不同的部分。其余寄存器写 0，reg026
 * 写 RK3588 的块门控。
 *
 * StrideUnits、YSizeUnits 取输出表面布局（vcodec_layout_surface）的结果，
 * 写入时经 reg018～020 的字段宽度截取；布局已核对它们不超出字段。
 * WriteErrorCtrl 为 0 时不写 reg021：HEVC 的 reg021 由参考层按错误参考写。
 */
typedef struct VDPU381_COMMON {
   uint32_t DecMode;         /* reg009：格式号 */
   uint32_t Reg012;          /* 次要使能，整字 */
   uint32_t Reg013;          /* 错误与中断模式，整字 */
   uint32_t StreamSize;      /* reg016：补齐后的码流长度 */
   uint32_t SliceNum;        /* reg017：片数上限 */
   uint32_t StrideUnits;     /* reg018、reg019：行距 / 16 */
   uint32_t YSizeUnits;      /* reg020：亮度平面大小 / 16 */
   uint32_t WriteErrorCtrl;  /* 1：写 reg021 */
   uint32_t ErrorCtrl;       /* reg021，整字 */
   uint32_t Reg028;          /* 多核与 POC 控制，整字（VP9 的概率下标） */
   uint32_t Timeout;         /* reg032：vdpu381_timeout_threshold 的结果 */
} VDPU381_COMMON;

uint32_t vdpu381_write_common(RKG_VID_SUB_PRIV *Table, const VDPU381_COMMON *C,
                              VCODEC_WTAB_ERROR *W);

/*
 * 地址段的十类行缓冲（reg133～142）：第 i 类写 RcbGpu + Rcb[i].Offset，带地址
 * 标志。Rcb 是布局给出的 VCODEC_RCB_COUNT 项（寄存器号、块内偏移与大小）。
 */
uint32_t vdpu381_write_rcb(RKG_VID_SUB_PRIV *Table, uint32_t RcbGpu,
                           const VCODEC_LAYOUT_RCB_ENTRY *Rcb,
                           VCODEC_WTAB_ERROR *W);

/*
 * 统计段（寄存器 256～277）。取值照 MPP 的 vdpu34x_setup_statistic，按本头的
 * 字段拼出：reg256 打开性能计数、清计数并按字节计；reg257 的 addr_align_type
 * 为 1；reg270 的 bus2mc_buffer_qos_level 255、axi_rd_hurry_level 3、
 * axi_wr_qos 1、axi_wr_hurry_level 1、axi_rd_qos 3（合成 0x311300FF）；其余
 * 写 0。内核自管的 0x41C 与 0x424～0x430 不写。
 */
uint32_t vdpu381_write_stat(RKG_VID_SUB_PRIV *Table, VCODEC_WTAB_ERROR *W);

/* 统计段三个寄存器的取值，供 vdpu381_write_stat 与单测用。 */
uint32_t vdpu381_stat_perf_ctrl0(void);
uint32_t vdpu381_stat_perf_ctrl1(void);
uint32_t vdpu381_stat_qos_ctrl(void);

/* 硬件超时阈值（reg032）的四档：像素数小于 1080P、4K、8K 的上界时依次取
 * 前三档，其余取最大值。 */
#define VDPU381_TIMEOUT_1080P_PIXELS (1920u * 1088u)
#define VDPU381_TIMEOUT_4K_PIXELS    (4096u * 2304u)
#define VDPU381_TIMEOUT_8K_PIXELS    (7680u * 4320u)
#define VDPU381_TIMEOUT_1080P        0x00EFFFFFu
#define VDPU381_TIMEOUT_4K           0x02CFFFFFu
#define VDPU381_TIMEOUT_8K           0x04FFFFFFu
#define VDPU381_TIMEOUT_MAX          0xFFFFFFFFu

/*
 * 硬件超时阈值。Override 非 0 时原样返回（故障用例写 1）。否则按
 * AlignedWidth × AlignedHeight 与上面四档比较，比较用"小于"：像素数恰好
 * 等于某档上界时落到下一档。宽高由各格式对齐后给出：H.264 与 HEVC 照主线
 * 取解码格式的尺寸，宽按 64、高按 16 对齐；VP9 在主线的 VDPU381 上没有实现，
 * 宽高都按超块 64 对齐。VDPU981 上的 AV1 不用本函数，照主线与 MPP 写固定值。
 */
uint32_t vdpu381_timeout_threshold(uint32_t Override, uint32_t AlignedWidth,
                                   uint32_t AlignedHeight);

#endif /* VDPU381_REGS_H */
