/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_iep2_vectors.h -- IEP2 编排的单测向量：vcore 的 vcore_iep2_runner_test.c、
 * D3D12 的 d3d12_vp_hw_test.c 与 D3D11 的 VideoCore_test.cpp 共同包含；不进任何
 * 产品库。三处单测按同一份向量核对，任何一处的公式或接线偏了都会失败。
 *
 * 两组：
 *   1. 720×480 顶场优先一次作业：入参（尺寸、两个行距、场序、三帧 6 个地址、两帧
 *      输出 4 个地址与 md/mv/roi 3 个地址）与 60 条期望写表；
 *   2. 一组运动直方图（28 个字）与它给 720×480 的下一个作业算出的真运动矢量表项
 *      （0x128 与 0x12C）。
 *
 * 只用 C 与 C++ 都收的写法（位置初始化、static const、宏），只包含 <stdint.h>：
 * 写表条目用本头自定义的 { reg, val } 结构，不引契约头的 RKG_VID_REG_ENTRY；
 * 直方图长度写字面 28（等于 IEP2_HIST_WORDS），用到它的单测自己加静态断言。
 */
// 文档：VID-D11V-RGA
#pragma once

#include <stdint.h>

/* ---- 1. 720×480 顶场优先一次作业 ---- */

#define VCORE_IEP2_VEC_WIDTH        720u
#define VCORE_IEP2_VEC_HEIGHT       480u
#define VCORE_IEP2_VEC_SRC_STRIDE   768u
#define VCORE_IEP2_VEC_DST_STRIDE   768u
#define VCORE_IEP2_VEC_FIELD_ORDER  0u          /* 顶场优先 */

/* 三帧：当前帧、下一帧、上一帧的亮度与色度。 */
#define VCORE_IEP2_VEC_CUR_Y        0x01000000u
#define VCORE_IEP2_VEC_CUR_UV       0x01060000u
#define VCORE_IEP2_VEC_NXT_Y        0x01100000u
#define VCORE_IEP2_VEC_NXT_UV       0x01160000u
#define VCORE_IEP2_VEC_PRE_Y        0x01200000u
#define VCORE_IEP2_VEC_PRE_UV       0x01260000u

/* 两帧输出（顶场帧、底场帧）的亮度与色度。 */
#define VCORE_IEP2_VEC_TOP_Y        0x03000000u
#define VCORE_IEP2_VEC_TOP_C        0x03060000u
#define VCORE_IEP2_VEC_BOT_Y        0x03100000u
#define VCORE_IEP2_VEC_BOT_C        0x03160000u

/* 三块缓冲：运动检测、运动矢量、ROI。 */
#define VCORE_IEP2_VEC_MD           0x02000000u
#define VCORE_IEP2_VEC_MV           0x02200000u
#define VCORE_IEP2_VEC_ROI          0x02210000u

struct vcore_iep2_vec_entry {
   uint32_t reg;
   uint32_t val;
};

#define VCORE_IEP2_VEC_WTAB_COUNT   60u

/* 720x480 I5O2 TFF 写表的期望（跳过内核自管的 0x008 共 60 条；
 * 仅目的行距 768 与目的色度偏移 0x60000 随会话 NV12 实距调整并逐条核对）。 */
static const struct vcore_iep2_vec_entry vcore_iep2_vec_wtab_720x480_tff[] = {
   { 0x004u, 0x00010303u }, { 0x038u, 0x01DF02CFu },
   { 0x030u, 0x00C000C0u }, { 0x034u, 0x000000C0u },
   { 0x040u, 0x0002FF01u },
   { 0x060u, 0x01000000u }, { 0x06Cu, 0x01060000u },
   { 0x070u, 0x00000000u }, { 0x064u, 0x01100000u },
   { 0x074u, 0x01160000u }, { 0x078u, 0x00000000u },
   { 0x068u, 0x01200000u }, { 0x07Cu, 0x01260000u },
   { 0x080u, 0x00000000u }, { 0x084u, 0x02000000u },
   { 0x088u, 0x02200000u }, { 0x0C0u, 0x02000000u },
   { 0x0C4u, 0x02200000u }, { 0x08Cu, 0x02210000u },
   { 0x0B0u, 0x03000000u }, { 0x0B8u, 0x03060000u },
   { 0x0B4u, 0x03100000u }, { 0x0BCu, 0x03160000u },
   { 0x0E0u, 0x00000164u }, { 0x0E4u, 0x3C3C001Eu },
   { 0x0F0u, 0x00000000u }, { 0x0F4u, 0x00000000u },
   { 0x0F8u, 0x00000000u }, { 0x0FCu, 0x00020092u },
   { 0x120u, 0x001444A5u }, { 0x124u, 0x00001B24u },
   { 0x130u, 0x0000000Cu }, { 0x134u, 0x00000001u },
   { 0x100u, 0x00000000u }, { 0x104u, 0x00000000u },
   { 0x108u, 0x00000000u }, { 0x10Cu, 0x00000000u },
   { 0x110u, 0x00000000u }, { 0x114u, 0x00000000u },
   { 0x118u, 0x00000000u }, { 0x11Cu, 0x00000000u },
   { 0x140u, 0x00000000u }, { 0x144u, 0x00000000u },
   { 0x148u, 0x00000000u }, { 0x14Cu, 0x00000000u },
   { 0x150u, 0x01010000u }, { 0x154u, 0x06050302u },
   { 0x158u, 0x0F0D0A08u }, { 0x15Cu, 0x1C191512u },
   { 0x160u, 0x2B282420u }, { 0x164u, 0x3634312Eu },
   { 0x168u, 0x3D3C3A38u }, { 0x16Cu, 0x40403F3Eu },
   { 0x170u, 0x40404040u }, { 0x174u, 0x40404040u },
   { 0x178u, 0x40404040u }, { 0x17Cu, 0x40404040u },
   { 0x128u, 0x00000000u }, { 0x12Cu, 0x00000000u },
   { 0x138u, 0x001004FFu },
};

/* ---- 2. 运动直方图与下一个作业的真运动矢量表项 ---- */

#define VCORE_IEP2_VEC_HIST_WORDS   28u
#define VCORE_IEP2_VEC_HIST_INT_STS 1u          /* 中断状态：bit0 帧完成 */

/* 720 × 480 的五个非零字，前三项达门限（表 3、−2、−5 有效）。 */
static const uint32_t vcore_iep2_vec_hist[28] = {
   0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u,
   0u, 0u, 0u, 0x00FD0000u, 0u, 0x00000190u, 0x00FC1388u, 0x03840000u,
   0u, 0x001E0000u, 0u, 0u, 0u, 0u, 0u, 0u,
   0u, 0u, 0u, 0u,
};

/* 上面这组直方图给 720×480 的下一个作业写出的真运动矢量表项。 */
#define VCORE_IEP2_VEC_HIST_MV_TRU0 0x00EDF90Du /* 0x128 */
#define VCORE_IEP2_VEC_HIST_MV_TRU1 0x00000000u /* 0x12C */
