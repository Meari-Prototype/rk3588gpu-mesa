/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-AV1

/*
 * 本文件由 vcodec_av1_cdf_import.py 生成，不要手改。
 * vcodec_av1_cdf_data.c 里 72 张默认 CDF 表的声明。维数按 vcodec_av1.h 的硬件布局结构体写：
 * vcodec_av1_cdf_data.c 与 vcodec_av1_cdf.c 都包含本头，定义与声明不一致时编译报错；
 * 每张表与结构体字段的大小由 vcodec_av1_cdf.c 的 _Static_assert 核对。只有声明，不含数据。
 */

#ifndef VCODEC_AV1_CDF_DATA_H
#define VCODEC_AV1_CDF_DATA_H

#include <stdint.h>

extern const uint16_t vcodec_av1_cdf_data_partition[13][16];
extern const uint16_t vcodec_av1_cdf_data_kf_y_mode[5][5][12];
extern const uint16_t vcodec_av1_cdf_data_segment_pred[3];
extern const uint16_t vcodec_av1_cdf_data_spatial_pred_seg_tree[3][7];
extern const uint16_t vcodec_av1_cdf_data_mbskip[3];
extern const uint16_t vcodec_av1_cdf_data_delta_q[3];
extern const uint16_t vcodec_av1_cdf_data_delta_lf_multi[4][3];
extern const uint16_t vcodec_av1_cdf_data_delta_lf[3];
extern const uint16_t vcodec_av1_cdf_data_skip_mode[3];
extern const uint16_t vcodec_av1_cdf_data_vartx_part[22][1];
extern const uint16_t vcodec_av1_cdf_data_tx_size[4][3][2];
extern const uint16_t vcodec_av1_cdf_data_if_y_mode[4][12];
extern const uint16_t vcodec_av1_cdf_data_uv_mode[2][13][13];
extern const uint16_t vcodec_av1_cdf_data_intra_inter[4];
extern const uint16_t vcodec_av1_cdf_data_comp_inter[5];
extern const uint16_t vcodec_av1_cdf_data_single_ref[3][6];
extern const uint16_t vcodec_av1_cdf_data_comp_ref_type[5][1];
extern const uint16_t vcodec_av1_cdf_data_uni_comp_ref[3][3][1];
extern const uint16_t vcodec_av1_cdf_data_comp_ref[3][3];
extern const uint16_t vcodec_av1_cdf_data_comp_bwdref[3][2];
extern const uint16_t vcodec_av1_cdf_data_newmv[6];
extern const uint16_t vcodec_av1_cdf_data_zeromv[2];
extern const uint16_t vcodec_av1_cdf_data_refmv[9];
extern const uint16_t vcodec_av1_cdf_data_drl[3];
extern const uint16_t vcodec_av1_cdf_data_interp_filter[16][2];
extern const uint16_t vcodec_av1_cdf_data_mv_joint[3];
extern const uint16_t vcodec_av1_cdf_data_mv_class[2][10];
extern const uint16_t vcodec_av1_cdf_data_mv_class0_fp[2][2][3];
extern const uint16_t vcodec_av1_cdf_data_mv_fp[2][3];
extern const uint16_t vcodec_av1_cdf_data_mv_sign[2];
extern const uint16_t vcodec_av1_cdf_data_mv_class0_hp[2];
extern const uint16_t vcodec_av1_cdf_data_mv_hp[2];
extern const uint16_t vcodec_av1_cdf_data_mv_class0[2];
extern const uint16_t vcodec_av1_cdf_data_mv_bits[2][10];
extern const uint16_t vcodec_av1_cdf_data_obmc[22];
extern const uint16_t vcodec_av1_cdf_data_motion_mode[22][2];
extern const uint16_t vcodec_av1_cdf_data_inter_compound_mode[15][7];
extern const uint16_t vcodec_av1_cdf_data_compound_type[22][1];
extern const uint16_t vcodec_av1_cdf_data_interintra[4];
extern const uint16_t vcodec_av1_cdf_data_interintra_mode[4][3];
extern const uint16_t vcodec_av1_cdf_data_wedge_interintra[22];
extern const uint16_t vcodec_av1_cdf_data_wedge_idx[22][15];
extern const uint16_t vcodec_av1_cdf_data_palette_y_mode[7][3][1];
extern const uint16_t vcodec_av1_cdf_data_palette_uv_mode[2][1];
extern const uint16_t vcodec_av1_cdf_data_palette_y_size[7][6];
extern const uint16_t vcodec_av1_cdf_data_palette_uv_size[7][6];
extern const uint16_t vcodec_av1_cdf_data_cfl_sign[7];
extern const uint16_t vcodec_av1_cdf_data_cfl_alpha[6][15];
extern const uint16_t vcodec_av1_cdf_data_intrabc[1];
extern const uint16_t vcodec_av1_cdf_data_angle_delta[8][6];
extern const uint16_t vcodec_av1_cdf_data_filter_intra_mode[4];
extern const uint16_t vcodec_av1_cdf_data_filter_intra[22];
extern const uint16_t vcodec_av1_cdf_data_comp_group_idx[7][1];
extern const uint16_t vcodec_av1_cdf_data_compound_idx[6][1];
extern const uint16_t vcodec_av1_cdf_data_palette_y_color_index[18][8];
extern const uint16_t vcodec_av1_cdf_data_palette_uv_color_index[18][8];
extern const uint16_t vcodec_av1_cdf_data_tx_type_intra0[4][13][8];
extern const uint16_t vcodec_av1_cdf_data_tx_type_intra1[4][13][4];
extern const uint16_t vcodec_av1_cdf_data_tx_type_inter[2][4][16];
extern const uint16_t vcodec_av1_cdf_data_txb_skip[4][5][13][1];
extern const uint16_t vcodec_av1_cdf_data_eob_extra[4][5][2][9][1];
extern const uint16_t vcodec_av1_cdf_data_eob16[4][2][2][4];
extern const uint16_t vcodec_av1_cdf_data_eob32[4][2][2][8];
extern const uint16_t vcodec_av1_cdf_data_eob64[4][2][2][8];
extern const uint16_t vcodec_av1_cdf_data_eob128[4][2][2][8];
extern const uint16_t vcodec_av1_cdf_data_eob256[4][2][2][8];
extern const uint16_t vcodec_av1_cdf_data_eob512[4][2][2][16];
extern const uint16_t vcodec_av1_cdf_data_eob1024[4][2][2][16];
extern const uint16_t vcodec_av1_cdf_data_coeff_base_eob[4][5][2][4][2];
extern const uint16_t vcodec_av1_cdf_data_coeff_base[4][5][2][42][4];
extern const uint16_t vcodec_av1_cdf_data_dc_sign[4][2][3][1];
extern const uint16_t vcodec_av1_cdf_data_coeff_br[4][5][2][21][4];

#endif /* VCODEC_AV1_CDF_DATA_H */
