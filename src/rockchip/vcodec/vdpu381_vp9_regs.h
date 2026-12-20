/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-VP9

/*
 * VDPU381 的 VP9 寄存器：VP9 用到、而 vdpu381_regs.h 没有拆字段的公共段字段，
 * 参数段与地址段里 VP9 专属的寄存器偏移，以及它们的移位与宽度。公共段、地址段
 * 与统计段里与 H.264 共用的寄存器常量照 vdpu381_regs.h，不在这里重复。
 *
 * 位与宽度照 MPP 的 hal/rkdec/inc/vdpu34x_com.h 与 hal/rkdec/vp9d/
 * hal_vp9d_vdpu34x.c（两者只有 Apache-2.0，只读，只取位的位置）；逐项的出处见
 * rk3588gpu-win/docs/video/decode-regs/vp9/reference.md。字段名按本库的用途自定，不沿用 MPP
 * 的拼写。段的范围见 rk3588gpu-win/docs/video/decode-regs/common/design.md。
 */

#ifndef VDPU381_VP9_REGS_H
#define VDPU381_VP9_REGS_H

#include <stdint.h>

#include "vdpu381_regs.h"

/* 公共段（寄存器 8～32）里 VP9 用到、公共头没有拆字段的：reg028（多核控制）
 * 的两个概率表下标。写读各占 3 位，取上下文号加 1，
 * 读缺省表时写 0。偏移 0x028、0x02C 是 reg010、reg011，由内核管，与本寄存器
 * 无关。 */
#define VDPU381_REG028_VP9_PROB_WRITE_IDX_SHIFT   0u
#define VDPU381_REG028_VP9_PROB_WRITE_IDX_WIDTH   3u

#define VDPU381_REG028_VP9_PROB_READ_IDX_SHIFT    4u
#define VDPU381_REG028_VP9_PROB_READ_IDX_WIDTH    3u

/*
 * 参数段（寄存器 64～112）的 VP9 部分。reg064、reg065 与 H.264 的首片、顶场
 * POC 同偏移，VP9 的含义不同；reg066、reg077、reg101、reg102、reg104、reg105
 * 与 reg112 的 VP9 写 0，不拆字段。整寄存器宽的帧号只给寄存器常量。
 */
#define VDPU381_REG_VP9_HEAD          0x100u  /* reg064：压缩头在帧内的字节偏移 */
#define VDPU381_REG_VP9_FRAME_NUM     0x104u  /* reg065：当前帧号 */
#define VDPU381_REG_VP9_SEG_FEATURE   0x10Cu  /* reg067～074：上一帧的段 feature，每段一个寄存器 */
#define VDPU381_REG_VP9_SEG_INFO      0x12Cu  /* reg075：上一帧的显示、尺寸与段开关 */
#define VDPU381_REG_VP9_TX_REF_MODE   0x130u  /* reg076：压缩头解出的变换与参考方式 */
#define VDPU381_REG_VP9_DATA_SIZE     0x138u  /* reg078：压缩头之后的码流长度 */
#define VDPU381_REG_VP9_REF_STRIDE    0x13Cu  /* reg079～084：三个参考的行距 */
#define VDPU381_REG_VP9_REF_Y_SIZE    0x154u  /* reg085～087：三个参考的亮度平面大小 */
#define VDPU381_REG_VP9_REF_SCALE     0x160u  /* reg088～093：三个参考的运动矢量缩放 */
#define VDPU381_REG_VP9_REF_DELTA     0x178u  /* reg094：上一帧的参考环路滤波偏移 */
#define VDPU381_REG_VP9_REF_FRAME_NUM 0x17Cu  /* reg095～097：三个参考的帧号 */
#define VDPU381_REG_VP9_COL_FRAME_NUM 0x188u  /* reg098：colmv 的参考帧号 */
#define VDPU381_REG_VP9_PROB_FRAME_NUM 0x18Cu /* reg099：概率表的参考帧号 */
#define VDPU381_REG_VP9_SEG_FRAME_NUM 0x190u  /* reg100：段图的参考帧号 */
#define VDPU381_REG_VP9_PROB_CTRL     0x19Cu  /* reg103：概率表的更新、读选与写回开关 */
#define VDPU381_REG_VP9_REF_PIC_SIZE  0x1A8u  /* reg106～111：三个参考的编码宽高 */

/* reg064：压缩头在帧内的字节偏移；硬件从帧的第 0 字节自己解析非压缩头，本库
 * 恒写 0。 */
#define VDPU381_REG064_VP9_HEAD_OFFSET_SHIFT      0u
#define VDPU381_REG064_VP9_HEAD_OFFSET_WIDTH      16u

/* 第 ref 个参考（0～2）的帧号寄存器。 */
#define VDPU381_VP9_REF_FRAME_NUM_REG(ref) \
   (VDPU381_REG_VP9_REF_FRAME_NUM + (uint32_t)(ref) * 4u)

/* reg067～074：上一帧的段 feature，每段一个寄存器。feature 掩码的位 0～3 依次
 * 是量化、环路滤波、参考帧与跳过，数据跟在各自的使能位后。abs_delta 是本帧的段绝对模式位。 */
#define VDPU381_VP9_SEG_COUNT                      8u
#define VDPU381_REG067_VP9_SEG_ABS_DELTA_SHIFT     0u
#define VDPU381_REG067_VP9_SEG_ABS_DELTA_WIDTH     1u
#define VDPU381_REG067_VP9_SEG_Q_EN_SHIFT          1u
#define VDPU381_REG067_VP9_SEG_Q_EN_WIDTH          1u
#define VDPU381_REG067_VP9_SEG_Q_DELTA_SHIFT       2u
#define VDPU381_REG067_VP9_SEG_Q_DELTA_WIDTH       9u
#define VDPU381_REG067_VP9_SEG_LF_EN_SHIFT         11u
#define VDPU381_REG067_VP9_SEG_LF_EN_WIDTH         1u
#define VDPU381_REG067_VP9_SEG_LF_DELTA_SHIFT      12u
#define VDPU381_REG067_VP9_SEG_LF_DELTA_WIDTH      7u
#define VDPU381_REG067_VP9_SEG_REF_EN_SHIFT        19u
#define VDPU381_REG067_VP9_SEG_REF_EN_WIDTH        1u
#define VDPU381_REG067_VP9_SEG_REF_IDX_SHIFT       20u
#define VDPU381_REG067_VP9_SEG_REF_IDX_WIDTH       2u
#define VDPU381_REG067_VP9_SEG_SKIP_EN_SHIFT       22u
#define VDPU381_REG067_VP9_SEG_SKIP_EN_WIDTH       1u

/* 第 seg 段（0～7）所在的寄存器偏移。 */
#define VDPU381_VP9_SEG_REG(seg) \
   (VDPU381_REG_VP9_SEG_FEATURE + (uint32_t)(seg) * 4u)

/* reg075：低 14 位是上一帧的两套模式偏移（每套 7 位），位 14 留 0，其后是段
 * 图轮换与上一帧的四个标志。 */
#define VDPU381_REG075_VP9_MODE_DELTAS_SHIFT       0u
#define VDPU381_REG075_VP9_MODE_DELTAS_WIDTH       14u
#define VDPU381_REG075_VP9_SEG_UPDATE_SHIFT        15u
#define VDPU381_REG075_VP9_SEG_UPDATE_WIDTH        1u
#define VDPU381_REG075_VP9_SEG_EN_LAST_SHIFT       16u
#define VDPU381_REG075_VP9_SEG_EN_LAST_WIDTH       1u
#define VDPU381_REG075_VP9_SHOW_LAST_SHIFT         17u
#define VDPU381_REG075_VP9_SHOW_LAST_WIDTH         1u
#define VDPU381_REG075_VP9_INTRA_ONLY_LAST_SHIFT   18u
#define VDPU381_REG075_VP9_INTRA_ONLY_LAST_WIDTH   1u
#define VDPU381_REG075_VP9_SIZE_MATCH_SHIFT        19u
#define VDPU381_REG075_VP9_SIZE_MATCH_WIDTH        1u

/* reg076：压缩头解出的变换模式（TX_MODE_SELECT 为 4，其余 0～3）与参考方式（单、
 * 复合、选择为 0、1、2）。 */
#define VDPU381_REG076_VP9_TX_MODE_SHIFT           0u
#define VDPU381_REG076_VP9_TX_MODE_WIDTH           3u
#define VDPU381_REG076_VP9_REF_MODE_SHIFT          3u
#define VDPU381_REG076_VP9_REF_MODE_WIDTH          2u

/* reg078：码流长度减去压缩头长度。 */
#define VDPU381_REG078_VP9_DATA_SIZE_SHIFT         0u
#define VDPU381_REG078_VP9_DATA_SIZE_WIDTH         24u

/* reg079～087：三个参考的行距与亮度平面大小，取参考表面自己的值，行距与大小
 * 都以 16 字节为 1 格；参考无效时写 0，只把地址（reg164～166、reg181～183）
 * 回退到当前帧（MPP 的 HAL 在无效槽上不写这三组的做法）。行距
 * 16 位，平面大小 28 位。ref 取 0～2（LAST、GOLDEN、ALTREF）。 */
#define VDPU381_REG079_VP9_REF_STRIDE_SHIFT        0u
#define VDPU381_REG079_VP9_REF_STRIDE_WIDTH        16u
#define VDPU381_REG085_VP9_REF_Y_SIZE_SHIFT        0u
#define VDPU381_REG085_VP9_REF_Y_SIZE_WIDTH        28u

#define VDPU381_VP9_REF_STRIDE_Y_REG(ref) \
   (VDPU381_REG_VP9_REF_STRIDE + (uint32_t)(ref) * 8u)
#define VDPU381_VP9_REF_STRIDE_UV_REG(ref) \
   (VDPU381_REG_VP9_REF_STRIDE + (uint32_t)(ref) * 8u + 4u)
#define VDPU381_VP9_REF_Y_SIZE_REG(ref) \
   (VDPU381_REG_VP9_REF_Y_SIZE + (uint32_t)(ref) * 4u)

/* reg088～093：运动矢量缩放，每参考横、竖各一个 16 位值，本库按
 * (参考宽 << 14) / 宽、(参考高 << 14) / 高 自算，SDK 的 DXVA_PicParams_VP9
 * 没有 mvscale 字段；只在帧间帧写。 */
#define VDPU381_REG088_VP9_REF_SCALE_SHIFT         0u
#define VDPU381_REG088_VP9_REF_SCALE_WIDTH         16u

#define VDPU381_VP9_REF_SCALE_HOR_REG(ref) \
   (VDPU381_REG_VP9_REF_SCALE + (uint32_t)(ref) * 8u)
#define VDPU381_VP9_REF_SCALE_VER_REG(ref) \
   (VDPU381_REG_VP9_REF_SCALE + (uint32_t)(ref) * 8u + 4u)

/* reg094：上一帧的四个参考环路滤波偏移，每项 7 位补码，帧内帧写 0。 */
#define VDPU381_REG094_VP9_REF_DELTAS_SHIFT        0u
#define VDPU381_REG094_VP9_REF_DELTAS_WIDTH        28u

/* reg103：概率表的更新、读选与写回。位 0～19 本库不写；十二个开关在位
 * 20～31，inter_coef 的刷新位恒 0。 */
#define VDPU381_REG103_VP9_UPDATE_EN_SHIFT         20u
#define VDPU381_REG103_VP9_UPDATE_EN_WIDTH         1u
#define VDPU381_REG103_VP9_REFRESH_EN_SHIFT        21u
#define VDPU381_REG103_VP9_REFRESH_EN_WIDTH        1u
#define VDPU381_REG103_VP9_SAVE_EN_SHIFT           22u
#define VDPU381_REG103_VP9_SAVE_EN_WIDTH           1u
#define VDPU381_REG103_VP9_INTRA_ONLY_SHIFT        23u
#define VDPU381_REG103_VP9_INTRA_ONLY_WIDTH        1u
#define VDPU381_REG103_VP9_TX_MODE_REFRESH_EN_SHIFT 24u
#define VDPU381_REG103_VP9_TX_MODE_REFRESH_EN_WIDTH 1u
#define VDPU381_REG103_VP9_REF_MODE_REFRESH_EN_SHIFT 25u
#define VDPU381_REG103_VP9_REF_MODE_REFRESH_EN_WIDTH 1u
#define VDPU381_REG103_VP9_SINGLE_REF_REFRESH_EN_SHIFT 26u
#define VDPU381_REG103_VP9_SINGLE_REF_REFRESH_EN_WIDTH 1u
#define VDPU381_REG103_VP9_COMP_REF_REFRESH_EN_SHIFT 27u
#define VDPU381_REG103_VP9_COMP_REF_REFRESH_EN_WIDTH 1u
#define VDPU381_REG103_VP9_INTERP_REFRESH_EN_SHIFT 28u
#define VDPU381_REG103_VP9_INTERP_REFRESH_EN_WIDTH 1u
#define VDPU381_REG103_VP9_HIGH_PREC_MV_SHIFT      29u
#define VDPU381_REG103_VP9_HIGH_PREC_MV_WIDTH      1u
#define VDPU381_REG103_VP9_LAST_KEY_FRAME_SHIFT    30u
#define VDPU381_REG103_VP9_LAST_KEY_FRAME_WIDTH    1u
#define VDPU381_REG103_VP9_INTER_COEF_REFRESH_EN_SHIFT 31u
#define VDPU381_REG103_VP9_INTER_COEF_REFRESH_EN_WIDTH 1u

/* reg106～111：三个参考的编码宽高（DXVA 的 ref_frame_coded_width/height），
 * 各 16 位。 */
#define VDPU381_REG106_VP9_REF_WIDTH_SHIFT         0u
#define VDPU381_REG106_VP9_REF_WIDTH_WIDTH         16u
#define VDPU381_REG107_VP9_REF_HEIGHT_SHIFT        0u
#define VDPU381_REG107_VP9_REF_HEIGHT_WIDTH        16u

#define VDPU381_VP9_REF_WIDTH_REG(ref) \
   (VDPU381_REG_VP9_REF_PIC_SIZE + (uint32_t)(ref) * 8u)
#define VDPU381_VP9_REF_HEIGHT_REG(ref) \
   (VDPU381_REG_VP9_REF_PIC_SIZE + (uint32_t)(ref) * 8u + 4u)

/*
 * 地址段（寄存器 128～197）的 VP9 部分。码流、输出、colmv、行缓冲
 * （reg128～131 与 reg133～142）与参考表、参考 colmv 的组基址照公共头；reg161
 * （SPS/PPS 格）、reg163（初始参考表）与 reg197（CABAC 表）的偏移也在公共头，
 * VP9 写 0。下面是 VP9 专属的五个。reg160（差分表）与 reg162（读的概率表）
 * 的偏移也在公共头。reg167 是本帧计数区的起点，落在每帧块加 8192 处。
 */
#define VDPU381_REG_VP9_COUNT_BASE     0x29Cu  /* reg167：本帧计数区起点 */
#define VDPU381_REG_VP9_SEG_LAST_BASE  0x2A0u  /* reg168：上一帧的段图 */
#define VDPU381_REG_VP9_SEG_CUR_BASE   0x2A4u  /* reg169：当前帧的段图 */
#define VDPU381_REG_VP9_PREV_COLMV_BASE 0x2A8u /* reg170：上一帧的 colmv */
#define VDPU381_REG_VP9_PROB_WRITE_BASE 0x2B0u /* reg172：概率写回的帧上下文 */

/* 第 ref 个参考（0～2）的表面地址与 colmv 地址：LAST、GOLDEN、ALTREF 用
 * 参考表的前三格与参考 colmv 的前三格。 */
#define VDPU381_VP9_REF_ADDR_REG(ref) \
   (VDPU381_REG_REF_BASE + (uint32_t)(ref) * 4u)
#define VDPU381_VP9_REF_COLMV_ADDR_REG(ref) \
   (VDPU381_REG_REF_COLMV_BASE + (uint32_t)(ref) * 4u)

/*
 * VP9 带地址标志的寄存器集合：128～142、160、162、164～172、180～197，共
 * 44 个。写表里落在集合里的条目以地址追加，其余
 * 地址段偏移写普通值 0。
 */
static inline uint32_t
vdpu381_vp9_reg_is_addr (uint32_t reg)
{
   if (reg >= VDPU381_REG_RLC_BASE && reg <= VDPU381_REG_RCB_FILT_COL)
      return 1u;                      /* reg128～142 */
   if (reg == VDPU381_REG_DELTA_PROB_BASE || reg == VDPU381_REG_LAST_PROB_BASE)
      return 1u;                      /* reg160、reg162 */
   if (reg >= VDPU381_REG_REF_BASE && reg <= VDPU381_REG_VP9_PROB_WRITE_BASE)
      return 1u;                      /* reg164～172 */
   if (reg >= VDPU381_REG_SCANLIST_BASE && reg <= VDPU381_REG_CABAC_TABLE_BASE)
      return 1u;                      /* reg180～197 */
   return 0u;
}

#endif /* VDPU381_VP9_REGS_H */
