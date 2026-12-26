/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-H264、VID-ENC-HEVC

/*
 * 本文件由 venc_tables_import.py 生成，不要手改。
 * venc_tables_data.c 里 13 张数值表的声明；数组长度取 venc_h264.h 与 venc_h265.h 的常量。
 * venc_tables_data.c 与 venc_tables.c 都包含本头，名字、类型或长度不一致时编译报错。只有声明，不含数据。
 */

#ifndef VENC_TABLES_DATA_H
#define VENC_TABLES_DATA_H

#include <stdint.h>

#include "venc_h264.h"
#include "venc_h265.h"

extern const uint32_t venc_h264_flat_scl_data[VENC_H264_FLAT_SCL_WORDS];
extern const uint32_t venc_h264_klut_weight_data[VENC_H264_KLUT_TABLE_WORDS];
extern const uint32_t venc_h264_lambda_data[VENC_H264_LAMBDA_COUNT];
extern const int32_t venc_h264_aq_threshold_data[VENC_H264_AQ_COUNT];
extern const int32_t venc_h264_aq_step_p_data[VENC_H264_AQ_COUNT];
extern const int32_t venc_h264_aq_step_i_data[VENC_H264_AQ_COUNT];
extern const uint32_t venc_h265_scl_data[VENC_H265_SCL_WORDS];
extern const uint32_t venc_h265_klut_data[VENC_H265_KLUT_WORDS];
extern const uint32_t venc_h265_lambda_satd_data[VENC_H265_LAMBDA_COUNT];
extern const uint32_t venc_h265_lambda_mode_i_data[VENC_H265_LAMBDA_COUNT];
extern const uint32_t venc_h265_lambda_mode_p_data[VENC_H265_LAMBDA_COUNT];
extern const uint32_t venc_h265_aq_threshold_data[VENC_H265_AQ_COUNT];
extern const int32_t venc_h265_aq_step_data[VENC_H265_AQ_COUNT];

#endif /* VENC_TABLES_DATA_H */
