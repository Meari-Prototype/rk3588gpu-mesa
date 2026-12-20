/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-H264、VID-ENC-HEVC、VID-ENC-JPEG

/*
 * H.264 与 HEVC 每帧写表共用的内部头。
 *
 * 只被 venc_h264_frame.c 与 venc_h265_frame.c 包含，声明不进 venc_wtab.h、
 * 不对外：编码探针直接编译库源文件，见不到这里的内容。
 */

#ifndef VENC_COMMON_FRAME_H
#define VENC_COMMON_FRAME_H

#include <stdint.h>

#include "venc_wtab.h"

/*
 * 控制段（0x0030～0x005C）的十二笔，两种编码共用：总线映射的端序与 AFBC 块
 * 大小、读通道未完成事务的判定位、看门狗、QoS 的开关与阈值、空闲检测、功能
 * 使能、RDO 门控与核号。启动位、中断、清除、状态与双核握手由内核写，这里
 * 没有。W16、H16 是一帧取整后的宽与高（像素），只进看门狗的四档时限。
 *
 * 成功返回 VENC_WTAB_OK；写表满时返回 VENC_WTAB_REJ_COUNT，Err 给出当时的
 * 条目数，调用方把它换成自己一层的"写表已满"。
 */
uint32_t
venc_common_ctrl_wtab (VENC_WTAB_PRIV *Priv, uint32_t W16, uint32_t H16,
                       VENC_WTAB_ERROR *Err);

#endif /* VENC_COMMON_FRAME_H */
