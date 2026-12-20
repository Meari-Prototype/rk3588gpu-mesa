/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-HEVC

/*
 * VDPU381 的 HEVC 寄存器：参数段（寄存器 64～112）、POC 高位段（寄存器
 * 200～204）与 HEVC 用到的公共段取值。
 *
 * 公共段（寄存器 8～32）与地址段（寄存器 128～197）的寄存器常量与 H.264 共用，
 * 照 vdpu381_regs.h，不在这里重复。本文件补三处 HEVC 独有的部分：参考的 POC
 * 表与参考有效位（参数段）、POC 高位的格数、以及带地址标志的寄存器集合。
 *
 * 位与宽度照 MPP 的 hal/rkdec/inc/vdpu34x_com.h 与主线 rkvdec-vdpu381-regs.h；
 * 字段名按本库的用途自定，不沿用 MPP 的拼写。段的范围见
 * rk3588gpu-win/docs/video/decode-regs/common/design.md。
 */

#ifndef VDPU381_HEVC_REGS_H
#define VDPU381_HEVC_REGS_H

#include <stdint.h>

#include "vdpu381_regs.h"

/* 格式号：reg009 的 dec_mode 对 HEVC 是 0，与厂商内核的 RKVDEC_FMT_H265D 同号。
 * 宽度照 vdpu381_regs.h 的 REG009_DEC_MODE_*。 */
#define VDPU381_HEVC_DEC_MODE      0u

/*
 * 参数段（寄存器 64～112）在 HEVC 里的划分：
 *
 * | 寄存器 | 偏移 | 内容 |
 * |---|---|---|
 * | reg064 | 0x100 | 帧或片、参考集方式、码流形态与末包 |
 * | reg065 | 0x104 | 当前图的 POC |
 * | reg066 | 0x108 | H.264 的底场 POC，HEVC 写 0 |
 * | reg067～082 | 0x10C～0x148 | 十六个参考的 POC |
 * | reg083～098 | 0x14C～0x188 | H.264 的其余场 POC，HEVC 写 0 |
 * | reg099 | 0x18C | 十五个参考的有效位 |
 * | reg100～102 | 0x190～0x198 | H.264 的参考场信息，HEVC 写 0 |
 * | reg103 | 0x19C | 当前图与参考在同一层 |
 * | reg104 | 0x1A0 | 层与参考层的标志，HEVC 只解一层，写 0 |
 * | reg105～111 | 0x1A4～0x1BC | reg105 属 AVS2 与 VP9，reg106～111 仅 VP9；HEVC 写 0 |
 * | reg112 | 0x1C0 | 错误参考的场信息，HEVC 写 0 |
 *
 * reg064 的五个位与 H.264 共用，照 vdpu381_regs.h 的 REG064_H26X_* 与
 * REG064_H264_FIRSTSLICE_FLAG；MPP 与主线在这五位上都写 0，首片与参考集由
 * 硬件从片头自己解析。
 */

/* reg067～082：十六个参考的 POC，整寄存器宽。HEVC 的 RefPicList 有十五项，
 * 第十六项写 0。 */
#define VDPU381_REG_HEVC_REF_POC       VDPU381_REG_REF_POC
#define VDPU381_HEVC_REF_POC_COUNT     16u

#define VDPU381_HEVC_REF_POC_REG(ref) \
   (VDPU381_REG_HEVC_REF_POC + (uint32_t)(ref) * 4u)

/* reg083～098：保留，写 0。 */
#define VDPU381_REG_HEVC_RSVD_83       0x14Cu
#define VDPU381_HEVC_RSVD_83_COUNT     16u

/* reg099：十五个参考的有效位。每四位一组，组内是四个参考的有效位，组后四位
 * 留 0；最后一组后五位（bit27～31）留 0。无效的参考写 0。 */
#define VDPU381_REG_HEVC_REF_VALID     0x18Cu
#define VDPU381_HEVC_REF_VALID_COUNT   15u
#define VDPU381_HEVC_REF_VALID_GROUP   4u
#define VDPU381_HEVC_REF_VALID_GROUP_BITS 8u
#define VDPU381_HEVC_REF_VALID_WIDTH   1u

#define VDPU381_HEVC_REF_VALID_SHIFT(ref) \
   ((((uint32_t)(ref) / VDPU381_HEVC_REF_VALID_GROUP) * \
     VDPU381_HEVC_REF_VALID_GROUP_BITS) + \
    ((uint32_t)(ref) % VDPU381_HEVC_REF_VALID_GROUP))

/* reg100～102：H.264 的参考场信息，HEVC 写 0。 */
#define VDPU381_REG_HEVC_RSVD_100      0x190u
#define VDPU381_HEVC_RSVD_100_COUNT    3u

/* reg103：当前图与参考在同一层，低十六位每位一个参考，HEVC 全写 1；高位与
 * 本格式无关，写 0。 */
#define VDPU381_REG_HEVC_REF_SAME_LAYER           0x19Cu
#define VDPU381_REG103_HEVC_REF_SAME_LAYER_SHIFT  0u
#define VDPU381_REG103_HEVC_REF_SAME_LAYER_WIDTH  16u

/* reg104：层的标志。HEVC 只解一层，八个字段都写 0。 */
#define VDPU381_REG_HEVC_LAYER                     0x1A0u

#define VDPU381_REG104_HEVC_POC_LSB_NOT_PRESENT_SHIFT    0u
#define VDPU381_REG104_HEVC_POC_LSB_NOT_PRESENT_WIDTH    1u
#define VDPU381_REG104_HEVC_NUM_DIRECT_REF_LAYERS_SHIFT  1u
#define VDPU381_REG104_HEVC_NUM_DIRECT_REF_LAYERS_WIDTH  6u
#define VDPU381_REG104_HEVC_NUM_REFLAYER_PICS_SHIFT      8u
#define VDPU381_REG104_HEVC_NUM_REFLAYER_PICS_WIDTH      6u
#define VDPU381_REG104_HEVC_DEFAULT_REF_LAYERS_ACTIVE_SHIFT 14u
#define VDPU381_REG104_HEVC_DEFAULT_REF_LAYERS_ACTIVE_WIDTH 1u
#define VDPU381_REG104_HEVC_MAX_ONE_ACTIVE_REF_LAYER_SHIFT 15u
#define VDPU381_REG104_HEVC_MAX_ONE_ACTIVE_REF_LAYER_WIDTH 1u
#define VDPU381_REG104_HEVC_POC_RESET_INFO_PRESENT_SHIFT 16u
#define VDPU381_REG104_HEVC_POC_RESET_INFO_PRESENT_WIDTH 1u
#define VDPU381_REG104_HEVC_VPS_POC_LSB_ALIGNED_SHIFT    17u
#define VDPU381_REG104_HEVC_VPS_POC_LSB_ALIGNED_WIDTH    1u
#define VDPU381_REG104_HEVC_MVC_POC15_VALID_SHIFT        18u
#define VDPU381_REG104_HEVC_MVC_POC15_VALID_WIDTH        1u

/* reg105～111：reg105 属 AVS2 与 VP9，reg106～111 仅 VP9；HEVC 写 0。 */
#define VDPU381_REG_HEVC_RSVD_105      0x1A4u
#define VDPU381_HEVC_RSVD_105_COUNT    7u

/*
 * POC 高位段（寄存器 200～204）。HEVC 的 POC 是 32 位，低 32 位在 reg065 与
 * reg067～082；高位格只用来把"缺失参考换成当前帧"的参考与当前帧分开：这种格
 * 写 3，其余写 0。reg200 放参考 0～7，reg201 放参考 8～15；HEVC 用到前十五个
 * 格，reg202、reg203 与 reg204 的当前图格都写 0。格位换算照 vdpu381_regs.h 的
 * VDPU381_POC_HIGH_REF_REG 与 VDPU381_POC_HIGH_REF_SHIFT，与参考有效位一一
 * 对应。
 */
#define VDPU381_HEVC_POC_HIGH_REFS     15u
#define VDPU381_HEVC_POC_HIGH_SELF     3u
#define VDPU381_HEVC_POC_HIGH_OTHER    0u

/*
 * 公共段（寄存器 8～32）里 HEVC 用到的字段都在 vdpu381_regs.h 里：
 * reg012 的 wr_ddr_align_en、colmv_compress_en、wait_reset_en 与
 * scanlist_addr_valid_en；reg013 的 timeout_mode、h26x_streamd_error_mode、
 * colmv_error_mode、h26x_error_mode 与 cur_pic_is_idr；reg021 的
 * inter_error_prc_mode、error_intra_mode 与 error_deb_en；reg026 的
 * block_gating 与 reg_cfg_gating_en；reg017 的 slice_num。reg024、reg025 与
 * reg032 是整寄存器宽，HEVC 写 0 与超时阈值。
 */

/*
 * reg180：缩放表段的 GPU 地址。只在 scaling_list_enabled_flag = 1 时写；同时把
 * reg012 的 scanlist_addr_valid_en 置 1，否则硬件不读这一段。字段的移位与宽度
 * 照 vdpu381_regs.h，与 H.264 的同名字段相同。
 */
#define VDPU381_REG_HEVC_SCANLIST               VDPU381_REG_SCANLIST_BASE
#define VDPU381_REG012_HEVC_SCANLIST_ADDR_VALID_EN_SHIFT \
   VDPU381_REG012_SCANLIST_ADDR_VALID_EN_SHIFT
#define VDPU381_REG012_HEVC_SCANLIST_ADDR_VALID_EN_WIDTH 1u

/*
 * HEVC 带地址标志的寄存器集合：码流、输出、colmv 与行缓冲（reg128～142），
 * SPS/PPS 格（reg161）、参考集表（reg163），参考帧、缩放表、参考 colmv 与
 * CABAC 表（reg164～197），与 H.264 相同。地址段到 reg197（0x314）为止，
 * reg198、reg199 不在地址段。reg160 与 reg162 只有 VP9 用，HEVC 写普通值 0。
 */
static inline uint32_t
vdpu381_hevc_reg_is_addr (uint32_t reg)
{
   if (reg >= VDPU381_REG_RLC_BASE && reg <= VDPU381_REG_RCB_FILT_COL)
      return 1u;                      /* reg128～142 */
   if (reg == VDPU381_REG_PPS_HEAD_BASE || reg == VDPU381_REG_RPS_BASE)
      return 1u;                      /* reg161、reg163 */
   if (reg >= VDPU381_REG_REF_BASE && reg <= VDPU381_REG_CABAC_TABLE_BASE)
      return 1u;                      /* reg164～197 */
   return 0u;
}

#endif /* VDPU381_HEVC_REGS_H */
