/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-H264、VID-ENC-HEVC、VID-ENC-JPEG

/*
 * 数值表的访问接口。
 *
 * 数据都在 venc_tables_data.c：由 venc_tables_import.py 从 MPP 的 Apache-2.0 文件
 * 生成，那份文件的头保留 MPP 的版权行与许可声明，这里只是在它之上给出只读的取值
 * 接口。缩放与量化表按 32 位字原样存，取 16 位项时按小端从字里取：偶数项是字的
 * 低半字、奇数项是高半字。
 *
 * 本层不分配内存、不写日志、没有全局可写状态，返回的都是指向常量数据的指针。
 */

#include "venc_h264.h"
#include "venc_h265.h"

/* 数据在 venc_tables_data.c；数组的长度跟着 venc_h264.h 与 venc_h265.h 的常量走。 */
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

const uint32_t *
venc_h264_flat_scl_words (void)
{
   return venc_h264_flat_scl_data;
}

uint16_t
venc_h264_flat_scl_cell (uint32_t Cell)
{
   uint32_t Word;

   if (Cell >= VENC_H264_FLAT_SCL_CELLS)
      return 0u;

   Word = venc_h264_flat_scl_data[Cell >> 1];
   if ((Cell & 1u) != 0u)
      return (uint16_t)(Word >> 16);

   return (uint16_t)(Word & 0xFFFFu);
}

const uint32_t *
venc_h264_lambda_qp (void)
{
   return venc_h264_lambda_data;
}

/* KLUT 的两段只差起点的四个字；P 片的一段仍在表内（第 4～27 项）。 */
const uint32_t *
venc_h264_klut_weight (uint32_t Intra)
{
   return &venc_h264_klut_weight_data[(Intra != 0u) ?
                                      VENC_H264_KLUT_I_START :
                                      VENC_H264_KLUT_P_START];
}

const int32_t *
venc_h264_aq_threshold (void)
{
   return venc_h264_aq_threshold_data;
}

const int32_t *
venc_h264_aq_step (uint32_t Intra)
{
   return (Intra != 0u) ? venc_h264_aq_step_i_data :
                         venc_h264_aq_step_p_data;
}

/* ===== HEVC（VENC_H265_FRAME 的调优段用；数据与出处见 venc_tables_data.c） ===== */

const uint32_t *
venc_h265_scl_words (void)
{
   return venc_h265_scl_data;
}

const uint32_t *
venc_h265_klut_weight (void)
{
   return venc_h265_klut_data;
}

const uint32_t *
venc_h265_lambda_satd (void)
{
   return venc_h265_lambda_satd_data;
}

/* I 片取 lamd_moda_qp、P 片取 lamd_modb_qp（vepu580_h265_global_cfg_set）。 */
const uint32_t *
venc_h265_lambda_mode (uint32_t Intra)
{
   return (Intra != 0u) ? venc_h265_lambda_mode_i_data :
                         venc_h265_lambda_mode_p_data;
}

const uint32_t *
venc_h265_aq_threshold (void)
{
   return venc_h265_aq_threshold_data;
}

const int32_t *
venc_h265_aq_step (void)
{
   return venc_h265_aq_step_data;
}
