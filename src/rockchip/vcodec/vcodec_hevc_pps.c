/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-HEVC

/*
 * HEVC 的 SPS/PPS 格。
 *
 * 硬件按片头的 pps_id 取格：格的基址由 reg161 给出，每格 112 字节（14 个 64 位
 * 字）。本模块把标准 DXVA 的图像参数写成一份参数集，再复制到全部 64 格，因此
 * 片头取哪一格都一样。
 *
 * 格的位序按内存字节序从低位写起，与 MPP 的写包次序一致，本库用
 * vcodec_bits.h 的位写入器：SPS 段 128 位、PPS 段 128 位、tile 列宽 20 ×
 * 12 位、行高 22 × 12 位，格尾 102 位 0、2 位 1 与 32 位 1。标准 DXVA 结构
 * 没有 VPS 号、SPS 号与 pps_id，前两个写 0，pps_id 由调用方给。
 *
 * 有符号字段（init_qp_minus26、两个 QP 偏移、两个去块偏移）按补码写入字段宽度
 * 的位。tile 的项写 CTB 数减 1：0 表示该项不用或只有 1 个 CTB。
 *
 * 不支持的取值在写之前返回原因码与字段名、取值：图像参数为空、格缓冲为空或
 * 不足 7,168 字节、pps_id 不小于 64、tile 超过 20 列或 22 行、非均匀的列宽或
 * 行高之和把最后一列或一行算成 0 或负值。色度格式与位深的取舍由入口检查。
 */

#include <string.h>

#include <windows.h>
#include <dxva.h>

#include "vcodec_hevc.h"
#include "vcodec_bits.h"

static uint32_t
reject (VCODEC_HEVC_ERROR *Err, uint32_t Code, const char *Field,
        uint32_t Value)
{
   if (Err != NULL) {
      Err->Code  = Code;
      Err->Field = Field;
      Err->Value = Value;
   }
   return Code;
}

/* 写 Count 个 1，每次至多 32 位：位写入器按 32 位取值移位。 */
static void
put_ones (VCODEC_BITS *Bits, uint32_t Count)
{
   while (Count >= 32u) {
      vcodec_bits_put(Bits, 0xFFFFFFFFu, 32u);
      Count -= 32u;
   }
   if (Count != 0u)
      vcodec_bits_put(Bits, 0xFFFFFFFFu, Count);
}

/* 写 Count 个 0，每次至多 32 位。 */
static void
put_zeros (VCODEC_BITS *Bits, uint32_t Count)
{
   while (Count >= 32u) {
      vcodec_bits_put(Bits, 0u, 32u);
      Count -= 32u;
   }
   if (Count != 0u)
      vcodec_bits_put(Bits, 0u, Count);
}

/* SPS 的宽高：MinCb 个数 × MinCb 边长。 */
static uint32_t
sps_width (const DXVA_PicParams_HEVC *Pic, uint32_t Log2MinCb)
{
   return (uint32_t)Pic->PicWidthInMinCbsY << Log2MinCb;
}

static uint32_t
sps_height (const DXVA_PicParams_HEVC *Pic, uint32_t Log2MinCb)
{
   return (uint32_t)Pic->PicHeightInMinCbsY << Log2MinCb;
}

/*
 * 算 tile 的列宽与行高，单位是 CTB 数。没有 tile 时第 0 项是整幅的 CTB 列数与
 * 行数；有 tile 时按 uniform_spacing_flag 选一种算法，非均匀的末项取整幅的
 * CTB 数减去前面各项。整幅的 CTB 数不超过 512 列、272 行，各项用 32 位存。
 */
static uint32_t
compute_tiles (const DXVA_PicParams_HEVC *Pic, uint32_t CtbCols,
               uint32_t CtbRows, uint32_t *Column, uint32_t *Row,
               VCODEC_HEVC_ERROR *Err)
{
   uint32_t Cols;
   uint32_t Rows;
   uint32_t i;
   int32_t  Sum;

   memset(Column, 0, VCODEC_HEVC_SPSPPS_TILE_COLUMNS * sizeof(*Column));
   memset(Row, 0, VCODEC_HEVC_SPSPPS_TILE_ROWS * sizeof(*Row));

   if (Pic->tiles_enabled_flag == 0u) {
      Column[0] = CtbCols;
      Row[0] = CtbRows;
      return VCODEC_HEVC_OK;
   }

   Cols = (uint32_t)Pic->num_tile_columns_minus1 + 1u;
   Rows = (uint32_t)Pic->num_tile_rows_minus1 + 1u;

   if (Cols > VCODEC_HEVC_SPSPPS_TILE_COLUMNS)
      return reject(Err, VCODEC_HEVC_REJ_TILE, "num_tile_columns_minus1",
                    Pic->num_tile_columns_minus1);
   if (Rows > VCODEC_HEVC_SPSPPS_TILE_ROWS)
      return reject(Err, VCODEC_HEVC_REJ_TILE, "num_tile_rows_minus1",
                    Pic->num_tile_rows_minus1);

   if (Pic->uniform_spacing_flag != 0u) {
      /* 均匀：第 i 列是前 i + 1 份与 i 份 CTB 数的差；余数落在末尾几列。 */
      for (i = 0u; i < Cols; i++)
         Column[i] = ((i + 1u) * CtbCols) / Cols - (i * CtbCols) / Cols;
      for (i = 0u; i < Rows; i++)
         Row[i] = ((i + 1u) * CtbRows) / Rows - (i * CtbRows) / Rows;
   } else {
      /* 非均匀：前 Cols − 1 项来自结构，末项是余数。 */
      Sum = 0;
      for (i = 0u; i + 1u < Cols; i++) {
         Column[i] = (uint32_t)Pic->column_width_minus1[i] + 1u;
         Sum += (int32_t)Column[i];
      }
      if (Sum >= (int32_t)CtbCols)
         return reject(Err, VCODEC_HEVC_REJ_TILE, "tile.columns",
                       (uint32_t)Sum);
      Column[i] = (uint32_t)((int32_t)CtbCols - Sum);

      Sum = 0;
      for (i = 0u; i + 1u < Rows; i++) {
         Row[i] = (uint32_t)Pic->row_height_minus1[i] + 1u;
         Sum += (int32_t)Row[i];
      }
      if (Sum >= (int32_t)CtbRows)
         return reject(Err, VCODEC_HEVC_REJ_TILE, "tile.rows",
                       (uint32_t)Sum);
      Row[i] = (uint32_t)((int32_t)CtbRows - Sum);
   }

   return VCODEC_HEVC_OK;
}

/* 写一格。Column 与 Row 是算好的 tile 列宽与行高，单位是 CTB 数。 */
static void
write_cell (uint8_t *Cell, const DXVA_PicParams_HEVC *Pic, uint32_t PpsId,
            const uint32_t *Column, const uint32_t *Row)
{
   VCODEC_BITS Bits;
   uint32_t    Log2MinCb;
   uint32_t    Pcm;
   uint32_t    i;

   Log2MinCb = (uint32_t)Pic->log2_min_luma_coding_block_size_minus3 + 3u;
   Pcm = Pic->pcm_enabled_flag != 0u ? 1u : 0u;

   vcodec_bits_init(&Bits, Cell, VCODEC_HEVC_SPSPPS_CELL_SIZE);

   /* SPS 段。 */
   vcodec_bits_put(&Bits, 0u, VCODEC_HEVC_SPS_VPS_ID_WIDTH);
   vcodec_bits_put(&Bits, 0u, VCODEC_HEVC_SPS_SPS_ID_WIDTH);
   vcodec_bits_put(&Bits, Pic->chroma_format_idc,
                   VCODEC_HEVC_SPS_CHROMA_FORMAT_IDC_WIDTH);
   vcodec_bits_put(&Bits, sps_width(Pic, Log2MinCb),
                   VCODEC_HEVC_SPS_WIDTH_WIDTH);
   vcodec_bits_put(&Bits, sps_height(Pic, Log2MinCb),
                   VCODEC_HEVC_SPS_HEIGHT_WIDTH);
   vcodec_bits_put(&Bits, (uint32_t)Pic->bit_depth_luma_minus8 + 8u,
                   VCODEC_HEVC_SPS_BIT_DEPTH_LUMA_WIDTH);
   vcodec_bits_put(&Bits, (uint32_t)Pic->bit_depth_chroma_minus8 + 8u,
                   VCODEC_HEVC_SPS_BIT_DEPTH_CHROMA_WIDTH);
   vcodec_bits_put(&Bits, (uint32_t)Pic->log2_max_pic_order_cnt_lsb_minus4 + 4u,
                   VCODEC_HEVC_SPS_LOG2_MAX_POC_LSB_WIDTH);
   vcodec_bits_put(&Bits, Pic->log2_diff_max_min_luma_coding_block_size,
                   VCODEC_HEVC_SPS_LOG2_DIFF_MAX_MIN_CB_WIDTH);
   vcodec_bits_put(&Bits,
                   (uint32_t)Pic->log2_min_luma_coding_block_size_minus3 + 3u,
                   VCODEC_HEVC_SPS_LOG2_MIN_CB_WIDTH);
   vcodec_bits_put(&Bits,
                   (uint32_t)Pic->log2_min_transform_block_size_minus2 + 2u,
                   VCODEC_HEVC_SPS_LOG2_MIN_TB_WIDTH);
   vcodec_bits_put(&Bits, Pic->log2_diff_max_min_transform_block_size,
                   VCODEC_HEVC_SPS_LOG2_DIFF_MAX_MIN_TB_WIDTH);
   vcodec_bits_put(&Bits, Pic->max_transform_hierarchy_depth_inter,
                   VCODEC_HEVC_SPS_MAX_TB_DEPTH_INTER_WIDTH);
   vcodec_bits_put(&Bits, Pic->max_transform_hierarchy_depth_intra,
                   VCODEC_HEVC_SPS_MAX_TB_DEPTH_INTRA_WIDTH);
   vcodec_bits_put(&Bits, Pic->scaling_list_enabled_flag,
                   VCODEC_HEVC_SPS_SCALING_LIST_FLAG_WIDTH);
   vcodec_bits_put(&Bits, Pic->amp_enabled_flag,
                   VCODEC_HEVC_SPS_AMP_FLAG_WIDTH);
   vcodec_bits_put(&Bits, Pic->sample_adaptive_offset_enabled_flag,
                   VCODEC_HEVC_SPS_SAO_FLAG_WIDTH);
   vcodec_bits_put(&Bits, Pcm, VCODEC_HEVC_SPS_PCM_FLAG_WIDTH);
   vcodec_bits_put(&Bits,
                   Pcm != 0u ?
                   (uint32_t)Pic->pcm_sample_bit_depth_luma_minus1 + 1u : 0u,
                   VCODEC_HEVC_SPS_PCM_LUMA_DEPTH_WIDTH);
   vcodec_bits_put(&Bits,
                   Pcm != 0u ?
                   (uint32_t)Pic->pcm_sample_bit_depth_chroma_minus1 + 1u : 0u,
                   VCODEC_HEVC_SPS_PCM_CHROMA_DEPTH_WIDTH);
   vcodec_bits_put(&Bits, Pic->pcm_loop_filter_disabled_flag,
                   VCODEC_HEVC_SPS_PCM_LOOP_FILTER_FLAG_WIDTH);
   vcodec_bits_put(&Bits, Pic->log2_diff_max_min_pcm_luma_coding_block_size,
                   VCODEC_HEVC_SPS_LOG2_DIFF_MAX_MIN_PCM_CB_WIDTH);
   vcodec_bits_put(&Bits,
                   Pcm != 0u ?
                   (uint32_t)Pic->log2_min_pcm_luma_coding_block_size_minus3 +
                   3u : 0u,
                   VCODEC_HEVC_SPS_LOG2_MIN_PCM_CB_WIDTH);
   vcodec_bits_put(&Bits, Pic->num_short_term_ref_pic_sets,
                   VCODEC_HEVC_SPS_NUM_ST_RPS_WIDTH);
   vcodec_bits_put(&Bits, Pic->long_term_ref_pics_present_flag,
                   VCODEC_HEVC_SPS_LONG_TERM_FLAG_WIDTH);
   vcodec_bits_put(&Bits, Pic->num_long_term_ref_pics_sps,
                   VCODEC_HEVC_SPS_NUM_LT_RPS_WIDTH);
   vcodec_bits_put(&Bits, Pic->sps_temporal_mvp_enabled_flag,
                   VCODEC_HEVC_SPS_TEMPORAL_MVP_FLAG_WIDTH);
   vcodec_bits_put(&Bits, Pic->strong_intra_smoothing_enabled_flag,
                   VCODEC_HEVC_SPS_STRONG_SMOOTHING_FLAG_WIDTH);
   vcodec_bits_put(&Bits, 0u, VCODEC_HEVC_SPS_RESERVED_0_WIDTH);
   vcodec_bits_put(&Bits, Pic->sps_max_dec_pic_buffering_minus1,
                   VCODEC_HEVC_SPS_MAX_DPB_MINUS1_WIDTH);
   vcodec_bits_put(&Bits, 0u, VCODEC_HEVC_SPS_RESERVED_0_2_WIDTH);
   put_ones(&Bits, VCODEC_HEVC_SPS_RESERVED_F_WIDTH);

   /* PPS 段。 */
   vcodec_bits_put(&Bits, PpsId, VCODEC_HEVC_PPS_PPS_ID_WIDTH);
   vcodec_bits_put(&Bits, 0u, VCODEC_HEVC_PPS_SPS_ID_WIDTH);
   vcodec_bits_put(&Bits, Pic->dependent_slice_segments_enabled_flag,
                   VCODEC_HEVC_PPS_DEPENDENT_SLICES_FLAG_WIDTH);
   vcodec_bits_put(&Bits, Pic->output_flag_present_flag,
                   VCODEC_HEVC_PPS_OUTPUT_FLAG_PRESENT_FLAG_WIDTH);
   vcodec_bits_put(&Bits, Pic->num_extra_slice_header_bits,
                   VCODEC_HEVC_PPS_NUM_EXTRA_SLICE_BITS_WIDTH);
   vcodec_bits_put(&Bits, Pic->sign_data_hiding_enabled_flag,
                   VCODEC_HEVC_PPS_SIGN_DATA_HIDING_FLAG_WIDTH);
   vcodec_bits_put(&Bits, Pic->cabac_init_present_flag,
                   VCODEC_HEVC_PPS_CABAC_INIT_FLAG_WIDTH);
   vcodec_bits_put(&Bits,
                   (uint32_t)Pic->num_ref_idx_l0_default_active_minus1 + 1u,
                   VCODEC_HEVC_PPS_NUM_REF_L0_WIDTH);
   vcodec_bits_put(&Bits,
                   (uint32_t)Pic->num_ref_idx_l1_default_active_minus1 + 1u,
                   VCODEC_HEVC_PPS_NUM_REF_L1_WIDTH);
   vcodec_bits_put(&Bits, (uint32_t)(int32_t)Pic->init_qp_minus26,
                   VCODEC_HEVC_PPS_INIT_QP_MINUS26_WIDTH);
   vcodec_bits_put(&Bits, Pic->constrained_intra_pred_flag,
                   VCODEC_HEVC_PPS_CONSTRAINED_INTRA_FLAG_WIDTH);
   vcodec_bits_put(&Bits, Pic->transform_skip_enabled_flag,
                   VCODEC_HEVC_PPS_TRANSFORM_SKIP_FLAG_WIDTH);
   vcodec_bits_put(&Bits, Pic->cu_qp_delta_enabled_flag,
                   VCODEC_HEVC_PPS_CU_QP_DELTA_FLAG_WIDTH);
   vcodec_bits_put(&Bits,
                   Log2MinCb +
                   (uint32_t)Pic->log2_diff_max_min_luma_coding_block_size -
                   (uint32_t)Pic->diff_cu_qp_delta_depth,
                   VCODEC_HEVC_PPS_LOG2_MIN_CB_WIDTH);
   vcodec_bits_put(&Bits, (uint32_t)(int32_t)Pic->pps_cb_qp_offset,
                   VCODEC_HEVC_PPS_CB_QP_OFFSET_WIDTH);
   vcodec_bits_put(&Bits, (uint32_t)(int32_t)Pic->pps_cr_qp_offset,
                   VCODEC_HEVC_PPS_CR_QP_OFFSET_WIDTH);
   vcodec_bits_put(&Bits, Pic->pps_slice_chroma_qp_offsets_present_flag,
                   VCODEC_HEVC_PPS_SLICE_CHROMA_QP_FLAG_WIDTH);
   vcodec_bits_put(&Bits, Pic->weighted_pred_flag,
                   VCODEC_HEVC_PPS_WEIGHTED_PRED_FLAG_WIDTH);
   vcodec_bits_put(&Bits, Pic->weighted_bipred_flag,
                   VCODEC_HEVC_PPS_WEIGHTED_BIPRED_FLAG_WIDTH);
   vcodec_bits_put(&Bits, Pic->transquant_bypass_enabled_flag,
                   VCODEC_HEVC_PPS_TRANSQUANT_FLAG_WIDTH);
   vcodec_bits_put(&Bits, Pic->tiles_enabled_flag,
                   VCODEC_HEVC_PPS_TILES_FLAG_WIDTH);
   vcodec_bits_put(&Bits, Pic->entropy_coding_sync_enabled_flag,
                   VCODEC_HEVC_PPS_ENTROPY_SYNC_FLAG_WIDTH);
   vcodec_bits_put(&Bits, Pic->pps_loop_filter_across_slices_enabled_flag,
                   VCODEC_HEVC_PPS_LF_ACROSS_SLICES_FLAG_WIDTH);
   vcodec_bits_put(&Bits, Pic->loop_filter_across_tiles_enabled_flag,
                   VCODEC_HEVC_PPS_LF_ACROSS_TILES_FLAG_WIDTH);
   vcodec_bits_put(&Bits, Pic->deblocking_filter_override_enabled_flag,
                   VCODEC_HEVC_PPS_DEBLOCKING_OVERRIDE_FLAG_WIDTH);
   vcodec_bits_put(&Bits, Pic->pps_deblocking_filter_disabled_flag,
                   VCODEC_HEVC_PPS_DEBLOCKING_DISABLED_FLAG_WIDTH);
   vcodec_bits_put(&Bits, (uint32_t)(int32_t)Pic->pps_beta_offset_div2,
                   VCODEC_HEVC_PPS_BETA_OFFSET_WIDTH);
   vcodec_bits_put(&Bits, (uint32_t)(int32_t)Pic->pps_tc_offset_div2,
                   VCODEC_HEVC_PPS_TC_OFFSET_WIDTH);
   vcodec_bits_put(&Bits, Pic->lists_modification_present_flag,
                   VCODEC_HEVC_PPS_LISTS_MODIFICATION_FLAG_WIDTH);
   vcodec_bits_put(&Bits,
                   (uint32_t)Pic->log2_parallel_merge_level_minus2 + 2u,
                   VCODEC_HEVC_PPS_LOG2_PARALLEL_MERGE_WIDTH);
   vcodec_bits_put(&Bits, Pic->slice_segment_header_extension_present_flag,
                   VCODEC_HEVC_PPS_SLICE_EXT_FLAG_WIDTH);
   vcodec_bits_put(&Bits, 0u, VCODEC_HEVC_PPS_RESERVED_0_WIDTH);
   vcodec_bits_put(&Bits,
                   Pic->tiles_enabled_flag != 0u ?
                   (uint32_t)Pic->num_tile_columns_minus1 + 1u : 0u,
                   VCODEC_HEVC_PPS_NUM_TILE_COLUMNS_WIDTH);
   vcodec_bits_put(&Bits,
                   Pic->tiles_enabled_flag != 0u ?
                   (uint32_t)Pic->num_tile_rows_minus1 + 1u : 0u,
                   VCODEC_HEVC_PPS_NUM_TILE_ROWS_WIDTH);
   vcodec_bits_put(&Bits, 0u, VCODEC_HEVC_PPS_SPS_PPS_MODE_WIDTH);
   put_ones(&Bits, VCODEC_HEVC_PPS_RESERVED_BITS_WIDTH +
                   VCODEC_HEVC_PPS_RESERVED_WIDTH);

   /* tile：列宽与行高各写满 20、22 项，值为 CTB 数减 1。 */
   for (i = 0u; i < VCODEC_HEVC_SPSPPS_TILE_COLUMNS; i++)
      vcodec_bits_put(&Bits, Column[i] > 0u ? Column[i] - 1u : 0u,
                      VCODEC_HEVC_SPSPPS_TILE_BITS);
   for (i = 0u; i < VCODEC_HEVC_SPSPPS_TILE_ROWS; i++)
      vcodec_bits_put(&Bits, Row[i] > 0u ? Row[i] - 1u : 0u,
                      VCODEC_HEVC_SPSPPS_TILE_BITS);

   /* 格尾：102 位 0、2 位 1、32 位 1。 */
   put_zeros(&Bits, VCODEC_HEVC_SPSPPS_ZEROES_WIDTH);
   put_ones(&Bits, VCODEC_HEVC_SPSPPS_PADDING_BITS_WIDTH +
                   VCODEC_HEVC_SPSPPS_PADDING_WIDTH);
}

uint32_t
vcodec_hevc_spspps_write (const DXVA_PicParams_HEVC *Pic, uint32_t PpsId,
                          uint8_t *Cpu, uint32_t Size,
                          VCODEC_HEVC_ERROR *Err)
{
   uint32_t Column[VCODEC_HEVC_SPSPPS_TILE_COLUMNS];
   uint32_t Row[VCODEC_HEVC_SPSPPS_TILE_ROWS];
   uint32_t Log2MinCb;
   uint32_t Log2Ctb;
   uint32_t Ctb;
   uint32_t CtbCols;
   uint32_t CtbRows;
   uint32_t Code;
   uint32_t i;

   if (Err != NULL) {
      Err->Code  = VCODEC_HEVC_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }

   if (Pic == NULL)
      return reject(Err, VCODEC_HEVC_REJ_PIC_NULL, "pic", 0u);
   if (Cpu == NULL)
      return reject(Err, VCODEC_HEVC_REJ_PRIV_NULL, "spspps.cpu", 0u);
   if (Size < VCODEC_HEVC_PRIV_SPSPPS_SIZE)
      return reject(Err, VCODEC_HEVC_REJ_PRIV_SIZE, "spspps.size", Size);
   if (PpsId >= VCODEC_HEVC_SPSPPS_CELLS)
      return reject(Err, VCODEC_HEVC_REJ_PPS_ID, "pps_id", PpsId);

   Log2MinCb = (uint32_t)Pic->log2_min_luma_coding_block_size_minus3 + 3u;
   Log2Ctb = Log2MinCb +
             (uint32_t)Pic->log2_diff_max_min_luma_coding_block_size;
   Ctb = 1u << Log2Ctb;
   CtbCols = (sps_width(Pic, Log2MinCb) + Ctb - 1u) / Ctb;
   CtbRows = (sps_height(Pic, Log2MinCb) + Ctb - 1u) / Ctb;

   Code = compute_tiles(Pic, CtbCols, CtbRows, Column, Row, Err);
   if (Code != VCODEC_HEVC_OK)
      return Code;

   memset(Cpu, 0, VCODEC_HEVC_PRIV_SPSPPS_SIZE);
   for (i = 0u; i < VCODEC_HEVC_SPSPPS_CELLS; i++)
      write_cell(Cpu + i * VCODEC_HEVC_SPSPPS_CELL_SIZE, Pic, PpsId,
                 Column, Row);

   return VCODEC_HEVC_OK;
}
