/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-AV1

/*
 * AV1 默认 CDF 的组装（VDPU981）。
 *
 * 默认概率由脚本从主线 rockchip_av1_entropymode.c 的 BSD-2 表段生成到
 * vcodec_av1_cdf_data.c，本文件只做装配：清 0 主表，按 base_q_idx 的档放入
 * 系数表，放入其余默认表与普通 MV 组。硬件布局见 vcodec_av1.h 的两个结构体，
 * 字段次序与大小是硬件事实，对照 MPP common/av1d_common.h 核对过。
 *
 * 系数表按 base_q_idx 分四档：不超过 20、60、120，其余。这四档只在系数相关的
 * 十三张表上不同，其余表四档相同。
 *
 * 每参考帧的 CDF：prepare 按 primary_ref_frame 选默认表或 primary ref 的副本，
 * 组装本作业的输入表；finish 按 disable_frame_end_update_cdf 把输出表取回到本
 * 帧表面的副本。输入表与输出表各 12,288 字节，只用到前 12,256 字节的主表；
 * 表面的副本另有普通 MV 组与 intrabc 组，帧内帧换用 intrabc 组。
 *
 * 本层不分配内存、不写日志、没有全局可写状态，结果只取决于入参。
 */

#include <stddef.h>
#include <string.h>

#include "vcodec_av1.h"
#include "vcodec_av1_cdf_data.h"

/*
 * 结构体的大小与 MV 区的偏移是硬件的约定；单测另按字节核对。
 */
_Static_assert(sizeof(VCODEC_AV1_MV_CDF) == VCODEC_AV1_CDF_MV_SIZE,
               "MV CDF group must be 138 bytes");
_Static_assert(offsetof(VCODEC_AV1_CDF_MAIN, Mv) == VCODEC_AV1_CDF_MV_OFFSET,
               "MV area must be at offset 2192");
_Static_assert(sizeof(VCODEC_AV1_CDF_MAIN) == VCODEC_AV1_CDF_MAIN_SIZE,
               "main CDF table must be 12256 bytes");

/* 副本的两组 MV 紧接主表，末尾的填充只用于对齐。 */
_Static_assert(VCODEC_AV1_CDF_COPY_MV_OFFSET == VCODEC_AV1_CDF_MAIN_SIZE,
               "normal MV group must follow the main table");
_Static_assert(VCODEC_AV1_CDF_COPY_INTRABC_OFFSET ==
               (VCODEC_AV1_CDF_COPY_MV_OFFSET + VCODEC_AV1_CDF_MV_SIZE),
               "intrabc group must follow the normal MV group");
_Static_assert(VCODEC_AV1_CDF_COPY_DATA_SIZE ==
               (VCODEC_AV1_CDF_COPY_INTRABC_OFFSET + VCODEC_AV1_CDF_MV_SIZE),
               "copy data size must cover both MV groups");
_Static_assert(VCODEC_AV1_CDF_COPY_SIZE >= VCODEC_AV1_CDF_COPY_DATA_SIZE,
               "copy allocation must hold the data size");

/* 生成表与硬件布局字段逐个对大小（表的声明在生成的 vcodec_av1_cdf_data.h）。四档系数表按一档对字段，
 * 另核第一维是 VCODEC_AV1_CDF_Q_CTX_COUNT。生成脚本的维数与 vcodec_av1.h 不一致时这里编译失败。 */
#define CDF_MAIN_FIELD_SIZE(f) sizeof(((VCODEC_AV1_CDF_MAIN *)0)->f)
#define CDF_MV_FIELD_SIZE(f)   sizeof(((VCODEC_AV1_MV_CDF *)0)->f)
_Static_assert(sizeof(vcodec_av1_cdf_data_partition) ==
               CDF_MAIN_FIELD_SIZE(Partition), "partition");
_Static_assert(sizeof(vcodec_av1_cdf_data_kf_y_mode) == CDF_MAIN_FIELD_SIZE(KfYMode), "kf_y_mode");
_Static_assert(sizeof(vcodec_av1_cdf_data_segment_pred) ==
               CDF_MAIN_FIELD_SIZE(SegmentPred), "segment_pred");
_Static_assert(sizeof(vcodec_av1_cdf_data_spatial_pred_seg_tree) ==
               CDF_MAIN_FIELD_SIZE(SegmentTree), "spatial_pred_seg_tree");
_Static_assert(sizeof(vcodec_av1_cdf_data_mbskip) == CDF_MAIN_FIELD_SIZE(Mbskip), "mbskip");
_Static_assert(sizeof(vcodec_av1_cdf_data_delta_q) == CDF_MAIN_FIELD_SIZE(DeltaQ), "delta_q");
_Static_assert(sizeof(vcodec_av1_cdf_data_delta_lf_multi) ==
               CDF_MAIN_FIELD_SIZE(DeltaLfMulti), "delta_lf_multi");
_Static_assert(sizeof(vcodec_av1_cdf_data_delta_lf) == CDF_MAIN_FIELD_SIZE(DeltaLf), "delta_lf");
_Static_assert(sizeof(vcodec_av1_cdf_data_skip_mode) == CDF_MAIN_FIELD_SIZE(SkipMode), "skip_mode");
_Static_assert(sizeof(vcodec_av1_cdf_data_vartx_part) ==
               CDF_MAIN_FIELD_SIZE(VarTxPart), "vartx_part");
_Static_assert(sizeof(vcodec_av1_cdf_data_tx_size) == CDF_MAIN_FIELD_SIZE(TxSize), "tx_size");
_Static_assert(sizeof(vcodec_av1_cdf_data_if_y_mode) == CDF_MAIN_FIELD_SIZE(IfYMode), "if_y_mode");
_Static_assert(sizeof(vcodec_av1_cdf_data_uv_mode) == CDF_MAIN_FIELD_SIZE(UvMode), "uv_mode");
_Static_assert(sizeof(vcodec_av1_cdf_data_intra_inter) ==
               CDF_MAIN_FIELD_SIZE(IntraInter), "intra_inter");
_Static_assert(sizeof(vcodec_av1_cdf_data_comp_inter) ==
               CDF_MAIN_FIELD_SIZE(CompInter), "comp_inter");
_Static_assert(sizeof(vcodec_av1_cdf_data_single_ref) ==
               CDF_MAIN_FIELD_SIZE(SingleRef), "single_ref");
_Static_assert(sizeof(vcodec_av1_cdf_data_comp_ref_type) ==
               CDF_MAIN_FIELD_SIZE(CompRefType), "comp_ref_type");
_Static_assert(sizeof(vcodec_av1_cdf_data_uni_comp_ref) ==
               CDF_MAIN_FIELD_SIZE(UniCompRef), "uni_comp_ref");
_Static_assert(sizeof(vcodec_av1_cdf_data_comp_ref) == CDF_MAIN_FIELD_SIZE(CompRef), "comp_ref");
_Static_assert(sizeof(vcodec_av1_cdf_data_comp_bwdref) ==
               CDF_MAIN_FIELD_SIZE(CompBwdRef), "comp_bwdref");
_Static_assert(sizeof(vcodec_av1_cdf_data_newmv) == CDF_MAIN_FIELD_SIZE(NewMv), "newmv");
_Static_assert(sizeof(vcodec_av1_cdf_data_zeromv) == CDF_MAIN_FIELD_SIZE(ZeroMv), "zeromv");
_Static_assert(sizeof(vcodec_av1_cdf_data_refmv) == CDF_MAIN_FIELD_SIZE(RefMv), "refmv");
_Static_assert(sizeof(vcodec_av1_cdf_data_drl) == CDF_MAIN_FIELD_SIZE(Drl), "drl");
_Static_assert(sizeof(vcodec_av1_cdf_data_interp_filter) ==
               CDF_MAIN_FIELD_SIZE(InterpFilter), "interp_filter");
_Static_assert(sizeof(vcodec_av1_cdf_data_obmc) == CDF_MAIN_FIELD_SIZE(Obmc), "obmc");
_Static_assert(sizeof(vcodec_av1_cdf_data_motion_mode) ==
               CDF_MAIN_FIELD_SIZE(MotionMode), "motion_mode");
_Static_assert(sizeof(vcodec_av1_cdf_data_inter_compound_mode) ==
               CDF_MAIN_FIELD_SIZE(InterCompoundMode), "inter_compound_mode");
_Static_assert(sizeof(vcodec_av1_cdf_data_compound_type) ==
               CDF_MAIN_FIELD_SIZE(CompoundType), "compound_type");
_Static_assert(sizeof(vcodec_av1_cdf_data_interintra) ==
               CDF_MAIN_FIELD_SIZE(InterIntra), "interintra");
_Static_assert(sizeof(vcodec_av1_cdf_data_interintra_mode) ==
               CDF_MAIN_FIELD_SIZE(InterIntraMode), "interintra_mode");
_Static_assert(sizeof(vcodec_av1_cdf_data_wedge_interintra) ==
               CDF_MAIN_FIELD_SIZE(WedgeInterIntra), "wedge_interintra");
_Static_assert(sizeof(vcodec_av1_cdf_data_wedge_idx) == CDF_MAIN_FIELD_SIZE(WedgeIdx), "wedge_idx");
_Static_assert(sizeof(vcodec_av1_cdf_data_palette_y_mode) ==
               CDF_MAIN_FIELD_SIZE(PaletteYMode), "palette_y_mode");
_Static_assert(sizeof(vcodec_av1_cdf_data_palette_uv_mode) ==
               CDF_MAIN_FIELD_SIZE(PaletteUvMode), "palette_uv_mode");
_Static_assert(sizeof(vcodec_av1_cdf_data_palette_y_size) ==
               CDF_MAIN_FIELD_SIZE(PaletteYSize), "palette_y_size");
_Static_assert(sizeof(vcodec_av1_cdf_data_palette_uv_size) ==
               CDF_MAIN_FIELD_SIZE(PaletteUvSize), "palette_uv_size");
_Static_assert(sizeof(vcodec_av1_cdf_data_cfl_sign) == CDF_MAIN_FIELD_SIZE(CflSign), "cfl_sign");
_Static_assert(sizeof(vcodec_av1_cdf_data_cfl_alpha) == CDF_MAIN_FIELD_SIZE(CflAlpha), "cfl_alpha");
_Static_assert(sizeof(vcodec_av1_cdf_data_intrabc) == CDF_MAIN_FIELD_SIZE(IntraBc), "intrabc");
_Static_assert(sizeof(vcodec_av1_cdf_data_angle_delta) ==
               CDF_MAIN_FIELD_SIZE(AngleDelta), "angle_delta");
_Static_assert(sizeof(vcodec_av1_cdf_data_filter_intra_mode) ==
               CDF_MAIN_FIELD_SIZE(FilterIntraMode), "filter_intra_mode");
_Static_assert(sizeof(vcodec_av1_cdf_data_filter_intra) ==
               CDF_MAIN_FIELD_SIZE(FilterIntra), "filter_intra");
_Static_assert(sizeof(vcodec_av1_cdf_data_comp_group_idx) ==
               CDF_MAIN_FIELD_SIZE(CompGroupIdx), "comp_group_idx");
_Static_assert(sizeof(vcodec_av1_cdf_data_compound_idx) ==
               CDF_MAIN_FIELD_SIZE(CompoundIdx), "compound_idx");
_Static_assert(sizeof(vcodec_av1_cdf_data_palette_y_color_index) ==
               CDF_MAIN_FIELD_SIZE(PaletteYColorIndex), "palette_y_color_index");
_Static_assert(sizeof(vcodec_av1_cdf_data_palette_uv_color_index) ==
               CDF_MAIN_FIELD_SIZE(PaletteUvColorIndex), "palette_uv_color_index");
_Static_assert(sizeof(vcodec_av1_cdf_data_tx_type_intra0) ==
               CDF_MAIN_FIELD_SIZE(TxTypeIntra0), "tx_type_intra0");
_Static_assert(sizeof(vcodec_av1_cdf_data_tx_type_intra1) ==
               CDF_MAIN_FIELD_SIZE(TxTypeIntra1), "tx_type_intra1");
_Static_assert(sizeof(vcodec_av1_cdf_data_tx_type_inter) ==
               CDF_MAIN_FIELD_SIZE(TxTypeInter), "tx_type_inter");
_Static_assert(sizeof(vcodec_av1_cdf_data_mv_joint) == CDF_MV_FIELD_SIZE(Joint), "mv_joint");
_Static_assert(sizeof(vcodec_av1_cdf_data_mv_sign) == CDF_MV_FIELD_SIZE(Sign), "mv_sign");
_Static_assert(sizeof(vcodec_av1_cdf_data_mv_class) == CDF_MV_FIELD_SIZE(Class), "mv_class");
_Static_assert(sizeof(vcodec_av1_cdf_data_mv_class0_fp) ==
               CDF_MV_FIELD_SIZE(Class0Fp), "mv_class0_fp");
_Static_assert(sizeof(vcodec_av1_cdf_data_mv_fp) == CDF_MV_FIELD_SIZE(Fp), "mv_fp");
_Static_assert(sizeof(vcodec_av1_cdf_data_mv_class0_hp) ==
               CDF_MV_FIELD_SIZE(Class0Hp), "mv_class0_hp");
_Static_assert(sizeof(vcodec_av1_cdf_data_mv_hp) == CDF_MV_FIELD_SIZE(Hp), "mv_hp");
_Static_assert(sizeof(vcodec_av1_cdf_data_mv_class0) == CDF_MV_FIELD_SIZE(Class0), "mv_class0");
_Static_assert(sizeof(vcodec_av1_cdf_data_mv_bits) == CDF_MV_FIELD_SIZE(Bits), "mv_bits");
_Static_assert(sizeof(vcodec_av1_cdf_data_txb_skip[0]) == CDF_MAIN_FIELD_SIZE(TxbSkip), "txb_skip");
_Static_assert(sizeof(vcodec_av1_cdf_data_txb_skip) ==
               VCODEC_AV1_CDF_Q_CTX_COUNT * sizeof(vcodec_av1_cdf_data_txb_skip[0]), "txb_skip q ctx");
_Static_assert(sizeof(vcodec_av1_cdf_data_eob_extra[0]) ==
               CDF_MAIN_FIELD_SIZE(EobExtra), "eob_extra");
_Static_assert(sizeof(vcodec_av1_cdf_data_eob_extra) ==
               VCODEC_AV1_CDF_Q_CTX_COUNT * sizeof(vcodec_av1_cdf_data_eob_extra[0]), "eob_extra q ctx");
_Static_assert(sizeof(vcodec_av1_cdf_data_eob16[0]) == CDF_MAIN_FIELD_SIZE(EobFlag16), "eob16");
_Static_assert(sizeof(vcodec_av1_cdf_data_eob16) ==
               VCODEC_AV1_CDF_Q_CTX_COUNT * sizeof(vcodec_av1_cdf_data_eob16[0]), "eob16 q ctx");
_Static_assert(sizeof(vcodec_av1_cdf_data_eob32[0]) == CDF_MAIN_FIELD_SIZE(EobFlag32), "eob32");
_Static_assert(sizeof(vcodec_av1_cdf_data_eob32) ==
               VCODEC_AV1_CDF_Q_CTX_COUNT * sizeof(vcodec_av1_cdf_data_eob32[0]), "eob32 q ctx");
_Static_assert(sizeof(vcodec_av1_cdf_data_eob64[0]) == CDF_MAIN_FIELD_SIZE(EobFlag64), "eob64");
_Static_assert(sizeof(vcodec_av1_cdf_data_eob64) ==
               VCODEC_AV1_CDF_Q_CTX_COUNT * sizeof(vcodec_av1_cdf_data_eob64[0]), "eob64 q ctx");
_Static_assert(sizeof(vcodec_av1_cdf_data_eob128[0]) == CDF_MAIN_FIELD_SIZE(EobFlag128), "eob128");
_Static_assert(sizeof(vcodec_av1_cdf_data_eob128) ==
               VCODEC_AV1_CDF_Q_CTX_COUNT * sizeof(vcodec_av1_cdf_data_eob128[0]), "eob128 q ctx");
_Static_assert(sizeof(vcodec_av1_cdf_data_eob256[0]) == CDF_MAIN_FIELD_SIZE(EobFlag256), "eob256");
_Static_assert(sizeof(vcodec_av1_cdf_data_eob256) ==
               VCODEC_AV1_CDF_Q_CTX_COUNT * sizeof(vcodec_av1_cdf_data_eob256[0]), "eob256 q ctx");
_Static_assert(sizeof(vcodec_av1_cdf_data_eob512[0]) == CDF_MAIN_FIELD_SIZE(EobFlag512), "eob512");
_Static_assert(sizeof(vcodec_av1_cdf_data_eob512) ==
               VCODEC_AV1_CDF_Q_CTX_COUNT * sizeof(vcodec_av1_cdf_data_eob512[0]), "eob512 q ctx");
_Static_assert(sizeof(vcodec_av1_cdf_data_eob1024[0]) ==
               CDF_MAIN_FIELD_SIZE(EobFlag1024), "eob1024");
_Static_assert(sizeof(vcodec_av1_cdf_data_eob1024) ==
               VCODEC_AV1_CDF_Q_CTX_COUNT * sizeof(vcodec_av1_cdf_data_eob1024[0]), "eob1024 q ctx");
_Static_assert(sizeof(vcodec_av1_cdf_data_coeff_base_eob[0]) ==
               CDF_MAIN_FIELD_SIZE(CoeffBaseEob), "coeff_base_eob");
_Static_assert(sizeof(vcodec_av1_cdf_data_coeff_base_eob) ==
               VCODEC_AV1_CDF_Q_CTX_COUNT * sizeof(vcodec_av1_cdf_data_coeff_base_eob[0]), "coeff_base_eob q ctx");
_Static_assert(sizeof(vcodec_av1_cdf_data_coeff_base[0]) ==
               CDF_MAIN_FIELD_SIZE(CoeffBase), "coeff_base");
_Static_assert(sizeof(vcodec_av1_cdf_data_coeff_base) ==
               VCODEC_AV1_CDF_Q_CTX_COUNT * sizeof(vcodec_av1_cdf_data_coeff_base[0]), "coeff_base q ctx");
_Static_assert(sizeof(vcodec_av1_cdf_data_dc_sign[0]) == CDF_MAIN_FIELD_SIZE(DcSign), "dc_sign");
_Static_assert(sizeof(vcodec_av1_cdf_data_dc_sign) ==
               VCODEC_AV1_CDF_Q_CTX_COUNT * sizeof(vcodec_av1_cdf_data_dc_sign[0]), "dc_sign q ctx");
_Static_assert(sizeof(vcodec_av1_cdf_data_coeff_br[0]) == CDF_MAIN_FIELD_SIZE(CoeffBr), "coeff_br");
_Static_assert(sizeof(vcodec_av1_cdf_data_coeff_br) ==
               VCODEC_AV1_CDF_Q_CTX_COUNT * sizeof(vcodec_av1_cdf_data_coeff_br[0]), "coeff_br q ctx");

uint32_t
vcodec_av1_cdf_q_ctx (uint32_t BaseQIndex)
{
   if (BaseQIndex <= 20)
      return 0;
   if (BaseQIndex <= 60)
      return 1;
   if (BaseQIndex <= 120)
      return 2;
   return 3;
}

/* 普通组与 intrabc 组的默认值相同：AOM 的默认表只有一组，主线在组装 intrabc
 * 组时也复制同一批数组。两个入口分开，是因为硬件把它们放在输入表的不同位置。 */
static void
copy_mv (VCODEC_AV1_MV_CDF *Out)
{
   memcpy(Out->Joint, vcodec_av1_cdf_data_mv_joint, sizeof(Out->Joint));
   memcpy(Out->Sign, vcodec_av1_cdf_data_mv_sign, sizeof(Out->Sign));
   memcpy(Out->Class, vcodec_av1_cdf_data_mv_class, sizeof(Out->Class));
   memcpy(Out->Class0Fp, vcodec_av1_cdf_data_mv_class0_fp,
          sizeof(Out->Class0Fp));
   memcpy(Out->Fp, vcodec_av1_cdf_data_mv_fp, sizeof(Out->Fp));
   memcpy(Out->Class0Hp, vcodec_av1_cdf_data_mv_class0_hp,
          sizeof(Out->Class0Hp));
   memcpy(Out->Hp, vcodec_av1_cdf_data_mv_hp, sizeof(Out->Hp));
   memcpy(Out->Class0, vcodec_av1_cdf_data_mv_class0, sizeof(Out->Class0));
   memcpy(Out->Bits, vcodec_av1_cdf_data_mv_bits, sizeof(Out->Bits));
}

void
vcodec_av1_cdf_default_mv (VCODEC_AV1_MV_CDF *Out)
{
   copy_mv(Out);
}

void
vcodec_av1_cdf_default_intrabc (VCODEC_AV1_MV_CDF *Out)
{
   copy_mv(Out);
}

void
vcodec_av1_cdf_default_main (uint32_t BaseQIndex, VCODEC_AV1_CDF_MAIN *Out)
{
   uint32_t Q = vcodec_av1_cdf_q_ctx(BaseQIndex);

   memset(Out, 0, sizeof(*Out));

   memcpy(Out->Partition, vcodec_av1_cdf_data_partition,
          sizeof(Out->Partition));
   memcpy(Out->KfYMode, vcodec_av1_cdf_data_kf_y_mode,
          sizeof(Out->KfYMode));
   memcpy(Out->SegmentPred, vcodec_av1_cdf_data_segment_pred,
          sizeof(Out->SegmentPred));
   memcpy(Out->SegmentTree, vcodec_av1_cdf_data_spatial_pred_seg_tree,
          sizeof(Out->SegmentTree));
   memcpy(Out->Mbskip, vcodec_av1_cdf_data_mbskip, sizeof(Out->Mbskip));
   memcpy(Out->DeltaQ, vcodec_av1_cdf_data_delta_q, sizeof(Out->DeltaQ));
   memcpy(Out->DeltaLfMulti, vcodec_av1_cdf_data_delta_lf_multi,
          sizeof(Out->DeltaLfMulti));
   memcpy(Out->DeltaLf, vcodec_av1_cdf_data_delta_lf, sizeof(Out->DeltaLf));
   memcpy(Out->SkipMode, vcodec_av1_cdf_data_skip_mode,
          sizeof(Out->SkipMode));
   memcpy(Out->VarTxPart, vcodec_av1_cdf_data_vartx_part,
          sizeof(Out->VarTxPart));
   memcpy(Out->TxSize, vcodec_av1_cdf_data_tx_size, sizeof(Out->TxSize));
   memcpy(Out->IfYMode, vcodec_av1_cdf_data_if_y_mode,
          sizeof(Out->IfYMode));
   memcpy(Out->UvMode, vcodec_av1_cdf_data_uv_mode, sizeof(Out->UvMode));
   memcpy(Out->IntraInter, vcodec_av1_cdf_data_intra_inter,
          sizeof(Out->IntraInter));
   memcpy(Out->CompInter, vcodec_av1_cdf_data_comp_inter,
          sizeof(Out->CompInter));
   memcpy(Out->SingleRef, vcodec_av1_cdf_data_single_ref,
          sizeof(Out->SingleRef));
   memcpy(Out->CompRefType, vcodec_av1_cdf_data_comp_ref_type,
          sizeof(Out->CompRefType));
   memcpy(Out->UniCompRef, vcodec_av1_cdf_data_uni_comp_ref,
          sizeof(Out->UniCompRef));
   memcpy(Out->CompRef, vcodec_av1_cdf_data_comp_ref, sizeof(Out->CompRef));
   memcpy(Out->CompBwdRef, vcodec_av1_cdf_data_comp_bwdref,
          sizeof(Out->CompBwdRef));
   memcpy(Out->NewMv, vcodec_av1_cdf_data_newmv, sizeof(Out->NewMv));
   memcpy(Out->ZeroMv, vcodec_av1_cdf_data_zeromv, sizeof(Out->ZeroMv));
   memcpy(Out->RefMv, vcodec_av1_cdf_data_refmv, sizeof(Out->RefMv));
   memcpy(Out->Drl, vcodec_av1_cdf_data_drl, sizeof(Out->Drl));
   memcpy(Out->InterpFilter, vcodec_av1_cdf_data_interp_filter,
          sizeof(Out->InterpFilter));
   vcodec_av1_cdf_default_mv(&Out->Mv);
   memcpy(Out->Obmc, vcodec_av1_cdf_data_obmc, sizeof(Out->Obmc));
   memcpy(Out->MotionMode, vcodec_av1_cdf_data_motion_mode,
          sizeof(Out->MotionMode));
   memcpy(Out->InterCompoundMode, vcodec_av1_cdf_data_inter_compound_mode,
          sizeof(Out->InterCompoundMode));
   memcpy(Out->CompoundType, vcodec_av1_cdf_data_compound_type,
          sizeof(Out->CompoundType));
   memcpy(Out->InterIntra, vcodec_av1_cdf_data_interintra,
          sizeof(Out->InterIntra));
   memcpy(Out->InterIntraMode, vcodec_av1_cdf_data_interintra_mode,
          sizeof(Out->InterIntraMode));
   memcpy(Out->WedgeInterIntra, vcodec_av1_cdf_data_wedge_interintra,
          sizeof(Out->WedgeInterIntra));
   memcpy(Out->WedgeIdx, vcodec_av1_cdf_data_wedge_idx,
          sizeof(Out->WedgeIdx));
   memcpy(Out->PaletteYMode, vcodec_av1_cdf_data_palette_y_mode,
          sizeof(Out->PaletteYMode));
   memcpy(Out->PaletteUvMode, vcodec_av1_cdf_data_palette_uv_mode,
          sizeof(Out->PaletteUvMode));
   memcpy(Out->PaletteYSize, vcodec_av1_cdf_data_palette_y_size,
          sizeof(Out->PaletteYSize));
   memcpy(Out->PaletteUvSize, vcodec_av1_cdf_data_palette_uv_size,
          sizeof(Out->PaletteUvSize));
   memcpy(Out->CflSign, vcodec_av1_cdf_data_cfl_sign, sizeof(Out->CflSign));
   memcpy(Out->CflAlpha, vcodec_av1_cdf_data_cfl_alpha,
          sizeof(Out->CflAlpha));
   memcpy(Out->IntraBc, vcodec_av1_cdf_data_intrabc, sizeof(Out->IntraBc));
   memcpy(Out->AngleDelta, vcodec_av1_cdf_data_angle_delta,
          sizeof(Out->AngleDelta));
   memcpy(Out->FilterIntraMode, vcodec_av1_cdf_data_filter_intra_mode,
          sizeof(Out->FilterIntraMode));
   memcpy(Out->FilterIntra, vcodec_av1_cdf_data_filter_intra,
          sizeof(Out->FilterIntra));
   memcpy(Out->CompGroupIdx, vcodec_av1_cdf_data_comp_group_idx,
          sizeof(Out->CompGroupIdx));
   memcpy(Out->CompoundIdx, vcodec_av1_cdf_data_compound_idx,
          sizeof(Out->CompoundIdx));
   memcpy(Out->PaletteYColorIndex,
          vcodec_av1_cdf_data_palette_y_color_index,
          sizeof(Out->PaletteYColorIndex));
   memcpy(Out->PaletteUvColorIndex,
          vcodec_av1_cdf_data_palette_uv_color_index,
          sizeof(Out->PaletteUvColorIndex));
   memcpy(Out->TxTypeIntra0, vcodec_av1_cdf_data_tx_type_intra0,
          sizeof(Out->TxTypeIntra0));
   memcpy(Out->TxTypeIntra1, vcodec_av1_cdf_data_tx_type_intra1,
          sizeof(Out->TxTypeIntra1));
   memcpy(Out->TxTypeInter, vcodec_av1_cdf_data_tx_type_inter,
          sizeof(Out->TxTypeInter));
   memcpy(Out->TxbSkip, vcodec_av1_cdf_data_txb_skip[Q],
          sizeof(Out->TxbSkip));
   memcpy(Out->EobExtra, vcodec_av1_cdf_data_eob_extra[Q],
          sizeof(Out->EobExtra));
   memcpy(Out->EobFlag16, vcodec_av1_cdf_data_eob16[Q],
          sizeof(Out->EobFlag16));
   memcpy(Out->EobFlag32, vcodec_av1_cdf_data_eob32[Q],
          sizeof(Out->EobFlag32));
   memcpy(Out->EobFlag64, vcodec_av1_cdf_data_eob64[Q],
          sizeof(Out->EobFlag64));
   memcpy(Out->EobFlag128, vcodec_av1_cdf_data_eob128[Q],
          sizeof(Out->EobFlag128));
   memcpy(Out->EobFlag256, vcodec_av1_cdf_data_eob256[Q],
          sizeof(Out->EobFlag256));
   memcpy(Out->EobFlag512, vcodec_av1_cdf_data_eob512[Q],
          sizeof(Out->EobFlag512));
   memcpy(Out->EobFlag1024, vcodec_av1_cdf_data_eob1024[Q],
          sizeof(Out->EobFlag1024));
   memcpy(Out->CoeffBaseEob, vcodec_av1_cdf_data_coeff_base_eob[Q],
          sizeof(Out->CoeffBaseEob));
   memcpy(Out->CoeffBase, vcodec_av1_cdf_data_coeff_base[Q],
          sizeof(Out->CoeffBase));
   memcpy(Out->DcSign, vcodec_av1_cdf_data_dc_sign[Q],
          sizeof(Out->DcSign));
   memcpy(Out->CoeffBr, vcodec_av1_cdf_data_coeff_br[Q],
          sizeof(Out->CoeffBr));
}

/* 源的判定：primary_ref_frame 为 7（帧内帧与错误恢复帧）或调用方没有给副本
 * 时用默认表。帧内帧与错误恢复帧在码流里必为 7，所以这里不看 frame_type 与
 * 错误恢复标志。 */
static int
cdf_uses_default (const DXVA_PicParams_AV1 *Pp, const uint8_t *SrcCdf)
{
   return SrcCdf == NULL ||
          (uint32_t)Pp->primary_ref_frame == VCODEC_AV1_PRIMARY_REF_NONE;
}

/* 帧内帧是 KEY 与 INTRA_ONLY：它们的帧内块用 intrabc 的 MV 概率。错误恢复的
 * 帧间帧（INTER、SWITCH）仍用普通 MV 概率，不算帧内帧。 */
static int
cdf_frame_is_intra (const DXVA_PicParams_AV1 *Pp)
{
   uint32_t Type = (uint32_t)Pp->format.frame_type;

   return Type == VCODEC_AV1_FRAME_TYPE_KEY ||
          Type == VCODEC_AV1_FRAME_TYPE_INTRA_ONLY;
}

/* 取源的两组 MV 概率：默认用默认组，否则从副本尾部取。普通组与 intrabc 组的
 * 默认值相同，分开取用是因为硬件把它们放在输入表与副本的不同位置。 */
static void
cdf_source_mv (int IsDefault, const uint8_t *SrcCdf, VCODEC_AV1_MV_CDF *Mv,
               VCODEC_AV1_MV_CDF *Intrabc)
{
   if (IsDefault) {
      vcodec_av1_cdf_default_mv(Mv);
      vcodec_av1_cdf_default_intrabc(Intrabc);
   } else {
      memcpy(Mv, SrcCdf + VCODEC_AV1_CDF_COPY_MV_OFFSET, sizeof(*Mv));
      memcpy(Intrabc, SrcCdf + VCODEC_AV1_CDF_COPY_INTRABC_OFFSET,
             sizeof(*Intrabc));
   }
}

void
vcodec_av1_cdf_prepare (const DXVA_PicParams_AV1 *Pp, const uint8_t *SrcCdf,
                        uint8_t *InTable)
{
   VCODEC_AV1_MV_CDF Mv;
   VCODEC_AV1_CDF_MAIN Default;
   int Intra = cdf_frame_is_intra(Pp);

   if (cdf_uses_default(Pp, SrcCdf)) {
      vcodec_av1_cdf_default_main(Pp->quantization.base_qindex, &Default);
      memcpy(InTable, &Default, VCODEC_AV1_CDF_MAIN_SIZE);
      if (Intra)
         vcodec_av1_cdf_default_intrabc(&Mv);
      else
         vcodec_av1_cdf_default_mv(&Mv);
   } else {
      memcpy(InTable, SrcCdf, VCODEC_AV1_CDF_MAIN_SIZE);
      memcpy(&Mv, SrcCdf + (Intra ? VCODEC_AV1_CDF_COPY_INTRABC_OFFSET
                                  : VCODEC_AV1_CDF_COPY_MV_OFFSET),
             sizeof(Mv));
   }

   /* 主表里的 MV 区是硬件读 intrabc 概率的位置，整组覆盖。 */
   memcpy(InTable + VCODEC_AV1_CDF_MV_OFFSET, &Mv, sizeof(Mv));
}

void
vcodec_av1_cdf_finish (const DXVA_PicParams_AV1 *Pp, const uint8_t *SrcCdf,
                       const uint8_t *OutTable, uint8_t *DstCdf)
{
   VCODEC_AV1_CDF_MAIN Default;
   VCODEC_AV1_MV_CDF Mv;
   VCODEC_AV1_MV_CDF Intrabc;
   int Intra = cdf_frame_is_intra(Pp);
   int IsDefault = cdf_uses_default(Pp, SrcCdf);

   /* 码流声明本帧不更新 CDF：本帧沿用源，输出表不动用它。 */
   if (Pp->coding.disable_frame_end_update_cdf != 0) {
      if (IsDefault) {
         vcodec_av1_cdf_default_main(Pp->quantization.base_qindex, &Default);
         memcpy(DstCdf, &Default, VCODEC_AV1_CDF_MAIN_SIZE);
         vcodec_av1_cdf_default_mv(&Mv);
         vcodec_av1_cdf_default_intrabc(&Intrabc);
         memcpy(DstCdf + VCODEC_AV1_CDF_COPY_MV_OFFSET, &Mv, sizeof(Mv));
         memcpy(DstCdf + VCODEC_AV1_CDF_COPY_INTRABC_OFFSET, &Intrabc,
                sizeof(Intrabc));
      } else {
         memcpy(DstCdf, SrcCdf, VCODEC_AV1_CDF_COPY_DATA_SIZE);
      }
      return;
   }

   /* 主表整份取输出表；输出表的 MV 区随后按帧内与否分流。 */
   memcpy(DstCdf, OutTable, VCODEC_AV1_CDF_MAIN_SIZE);
   cdf_source_mv(IsDefault, SrcCdf, &Mv, &Intrabc);

   if (Intra) {
      /* 帧内帧：输出的 MV 区是解码更新过的 intrabc 概率，存为 intrabc 组；
       * 普通 MV 组与主表的 MV 区取源。 */
      memcpy(DstCdf + VCODEC_AV1_CDF_COPY_INTRABC_OFFSET,
             OutTable + VCODEC_AV1_CDF_MV_OFFSET,
             VCODEC_AV1_CDF_MV_SIZE);
      memcpy(DstCdf + VCODEC_AV1_CDF_MV_OFFSET, &Mv, sizeof(Mv));
      memcpy(DstCdf + VCODEC_AV1_CDF_COPY_MV_OFFSET, &Mv, sizeof(Mv));
   } else {
      /* 帧间帧：输出的 MV 区是更新过的普通 MV 概率，存为主表的 MV 区与普通
       * MV 组；intrabc 组取源。 */
      memcpy(DstCdf + VCODEC_AV1_CDF_COPY_MV_OFFSET,
             OutTable + VCODEC_AV1_CDF_MV_OFFSET,
             VCODEC_AV1_CDF_MV_SIZE);
      memcpy(DstCdf + VCODEC_AV1_CDF_COPY_INTRABC_OFFSET, &Intrabc,
             sizeof(Intrabc));
   }
}
