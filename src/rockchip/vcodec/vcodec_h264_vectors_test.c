/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 真实输入单测：按 vdecprobe -dump -c 出的数组重建库的输入。
 *
 * 四段 Media Foundation 向量（Baseline、Main、High（CAVLC、8x8 变换、每帧四片）、带 B 帧的 Main）与两种尺寸的
 * I_PCM 码流，每帧的 DXVA 结构、表面地址、码流长度与库的输出都在
 * vcodec_h264_vectors_data.h 里。本文件逐帧调 vcodec_h264_build，把写表与 SPS/PPS
 * 格和数组里的值逐字节核对；Baseline 关键帧的 SPS/PPS 格再按格里的位序逐字段
 * 与参数集里的取值核对。另按参考实现（MPP 的 VDPU34x/381 H.264 与主线 rkvdec）手算
 * 的值核对：每帧码流只有这一帧的片与 reg016、reg128；帧间各帧的参考信息、参考地址、
 * POC 与 RPS；High 档的 8x8 变换位、缩放表使能与缩放表，以及缺省缩放表的光栅次序。
 * 向量里没有隔行码流：1920×1080 的输入改成场编码与 MBAFF 各一例，核对 SPS 高度与
 * colmv 大小（check_interlaced）。
 *
 * 码流数组里没有原始字节，只保留库要读的每个片的起始码与 NAL 头：数组给的片偏移处
 * 写起始码与 NAL 头，其余字节为 0。库用第一个片判 IDR，并查片表之外有没有片，不解析
 * 片语法。
 * 文档：VID-REG-H264
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vcodec_h264.h"
#include "vcodec_layout.h"
#include "vcodec_h264_vectors_data.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 本进程的预留区取开发板的一例；dump 的假地址在 0x20000000 附近，都在区外。 */
#define VEC_RESV_START 0x200000ull
#define VEC_RESV_SIZE  0x10000000ull

typedef struct {
   const char                       *Name;
   uint32_t                          Frames;
   uint32_t                          StreamGpu;
   uint32_t                          PrivGpu;
   uint32_t                          RcbGpu;
   uint32_t                          Stride;
   uint32_t                          OutputHeight;
   uint32_t                          PrivSize;
   uint32_t                          RcbSize;
   uint32_t                          SurfaceCount;
   const uint32_t                   *LumaGpu;
   const uint32_t                   *ColmvGpu;
   const uint32_t                   *StreamBytes;
   const uint16_t                   *SliceCount;
   uint32_t                          MaxSlices;
   const uint8_t                    *Slices;      /* 按 MaxSlices × 结构大小排 */
   const uint8_t (*Pic)[sizeof(DXVA_PicParams_H264)];
   const uint8_t (*Qm)[sizeof(DXVA_Qmatrix_H264)];
   const uint8_t (*Table)[RKG_VID_SUB_PRIV_SIZE];
   const uint8_t (*SpsPps)[VCODEC_H264_SPSPPS_CELL_SIZE];
   uint32_t                          CheckSpsPpsFields;
   const uint32_t                   *WantStreamBytes; /* 每帧排好的码流长度；NULL 时只核对排法 */
} VEC_SEGMENT;

/*
 * 四段 MF 向量每帧排好的码流长度。按 DXVA 与 MPP 的约定，一帧的码流缓冲只有这一帧
 * 的片，每片 00 00 01 开头、首尾相接（MPP h264d_parse.c 拷 g_start_precode
 * 与 NAL；h264d_fill.c 的 BSNALunitDataLocation 取当前的 strm_offset）。长度按
 * 探针的 vdecprobe_vectors.h 里各片 NAL 的边界手算：每片 3 字节起始码加"NAL 头到
 * 下一个起始码"的字节数。
 */
static const uint32_t want_bytes_baseline[] = { 561u, 1032u, 1020u };
static const uint32_t want_bytes_main[] = { 298u, 261u, 247u };
static const uint32_t want_bytes_high[] = { 1806u, 1016u, 1183u };
static const uint32_t want_bytes_main_b[] = { 346u, 398u, 27u, 263u };

static const VEC_SEGMENT Segments[] = {
   {
      "pcm-176x144", 2u,
      k_dump_pcm_176x144_stream_gpu, k_dump_pcm_176x144_priv_gpu, k_dump_pcm_176x144_rcb_gpu,
      k_dump_pcm_176x144_stride, k_dump_pcm_176x144_output_height,
      k_dump_pcm_176x144_priv_size, k_dump_pcm_176x144_rcb_size, k_dump_pcm_176x144_surface_count,
      k_dump_pcm_176x144_luma_gpu, k_dump_pcm_176x144_colmv_gpu, k_dump_pcm_176x144_stream_bytes,
      k_dump_pcm_176x144_slice_count, 1u, (const uint8_t *)k_dump_pcm_176x144_slices,
      k_dump_pcm_176x144_pic, k_dump_pcm_176x144_qm, k_dump_pcm_176x144_table,
      k_dump_pcm_176x144_spspps, 0u,
      NULL,
   },
   {
      "pcm-1920x1080", 2u,
      k_dump_pcm_1920x1080_stream_gpu, k_dump_pcm_1920x1080_priv_gpu, k_dump_pcm_1920x1080_rcb_gpu,
      k_dump_pcm_1920x1080_stride, k_dump_pcm_1920x1080_output_height,
      k_dump_pcm_1920x1080_priv_size, k_dump_pcm_1920x1080_rcb_size, k_dump_pcm_1920x1080_surface_count,
      k_dump_pcm_1920x1080_luma_gpu, k_dump_pcm_1920x1080_colmv_gpu, k_dump_pcm_1920x1080_stream_bytes,
      k_dump_pcm_1920x1080_slice_count, 1u, (const uint8_t *)k_dump_pcm_1920x1080_slices,
      k_dump_pcm_1920x1080_pic, k_dump_pcm_1920x1080_qm, k_dump_pcm_1920x1080_table,
      k_dump_pcm_1920x1080_spspps, 0u,
      NULL,
   },
   {
      "h264-baseline", 3u,
      k_dump_h264_baseline_stream_gpu, k_dump_h264_baseline_priv_gpu, k_dump_h264_baseline_rcb_gpu,
      k_dump_h264_baseline_stride, k_dump_h264_baseline_output_height,
      k_dump_h264_baseline_priv_size, k_dump_h264_baseline_rcb_size, k_dump_h264_baseline_surface_count,
      k_dump_h264_baseline_luma_gpu, k_dump_h264_baseline_colmv_gpu, k_dump_h264_baseline_stream_bytes,
      k_dump_h264_baseline_slice_count, 1u, (const uint8_t *)k_dump_h264_baseline_slices,
      k_dump_h264_baseline_pic, k_dump_h264_baseline_qm, k_dump_h264_baseline_table,
      k_dump_h264_baseline_spspps, 1u,
      want_bytes_baseline,
   },
   {
      "h264-main", 3u,
      k_dump_h264_main_stream_gpu, k_dump_h264_main_priv_gpu, k_dump_h264_main_rcb_gpu,
      k_dump_h264_main_stride, k_dump_h264_main_output_height,
      k_dump_h264_main_priv_size, k_dump_h264_main_rcb_size, k_dump_h264_main_surface_count,
      k_dump_h264_main_luma_gpu, k_dump_h264_main_colmv_gpu, k_dump_h264_main_stream_bytes,
      k_dump_h264_main_slice_count, 1u, (const uint8_t *)k_dump_h264_main_slices,
      k_dump_h264_main_pic, k_dump_h264_main_qm, k_dump_h264_main_table,
      k_dump_h264_main_spspps, 0u,
      want_bytes_main,
   },
   {
      "h264-high", 3u,
      k_dump_h264_high_stream_gpu, k_dump_h264_high_priv_gpu, k_dump_h264_high_rcb_gpu,
      k_dump_h264_high_stride, k_dump_h264_high_output_height,
      k_dump_h264_high_priv_size, k_dump_h264_high_rcb_size, k_dump_h264_high_surface_count,
      k_dump_h264_high_luma_gpu, k_dump_h264_high_colmv_gpu, k_dump_h264_high_stream_bytes,
      k_dump_h264_high_slice_count, 4u, (const uint8_t *)k_dump_h264_high_slices,
      k_dump_h264_high_pic, k_dump_h264_high_qm, k_dump_h264_high_table,
      k_dump_h264_high_spspps, 0u,
      want_bytes_high,
   },
   {
      "h264-main-b", 4u,
      k_dump_h264_main_b_stream_gpu, k_dump_h264_main_b_priv_gpu, k_dump_h264_main_b_rcb_gpu,
      k_dump_h264_main_b_stride, k_dump_h264_main_b_output_height,
      k_dump_h264_main_b_priv_size, k_dump_h264_main_b_rcb_size, k_dump_h264_main_b_surface_count,
      k_dump_h264_main_b_luma_gpu, k_dump_h264_main_b_colmv_gpu, k_dump_h264_main_b_stream_bytes,
      k_dump_h264_main_b_slice_count, 1u, (const uint8_t *)k_dump_h264_main_b_slices,
      k_dump_h264_main_b_pic, k_dump_h264_main_b_qm, k_dump_h264_main_b_table,
      k_dump_h264_main_b_spspps, 0u,
      want_bytes_main_b,
   },
};

/* 从低位读起的位读取器，与 vcodec_bits.h 写入的方向相同。 */
typedef struct {
   const uint8_t *Data;
   uint32_t       Pos;
} VEC_BITS;

static uint32_t
bits_get (VEC_BITS *B, uint32_t Width)
{
   uint32_t i;
   uint32_t Value = 0u;

   for (i = 0u; i < Width; i++) {
      Value |= (uint32_t)((B->Data[B->Pos / 8u] >> (B->Pos % 8u)) & 1u) << i;
      B->Pos++;
   }
   return Value;
}

static int32_t
bits_signed (uint32_t Raw, uint32_t Width)
{
   uint32_t Sign = 1u << (Width - 1u);

   if ((Raw & Sign) != 0u)
      return (int32_t)Raw - (int32_t)(1u << Width);
   return (int32_t)Raw;
}

static void
check_zero_bits (VEC_BITS *B, uint32_t EndBit, const char *What)
{
   uint32_t i;

   for (i = B->Pos; i < EndBit; i++) {
      if (((B->Data[i / 8u] >> (i % 8u)) & 1u) != 0u) {
         CHECK(0, "%s: bit %u is 1, padding must be 0", What, i);
         return;
      }
   }
}

/* 缩放表使能位的期望：八张表里有不是 16 的项时为 1。 */
static uint32_t
scaling_enable_expected (const DXVA_Qmatrix_H264 *Qm)
{
   uint32_t i;
   uint32_t j;

   for (i = 0u; i < VCODEC_H264_SCL_4X4_COUNT; i++) {
      for (j = 0u; j < VCODEC_H264_SCL_4X4_SIZE; j++) {
         if (Qm->bScalingLists4x4[i][j] != 16u)
            return 1u;
      }
   }
   for (i = 0u; i < VCODEC_H264_SCL_8X8_COUNT; i++) {
      for (j = 0u; j < VCODEC_H264_SCL_8X8_SIZE; j++) {
         if (Qm->bScalingLists8x8[i][j] != 16u)
            return 1u;
      }
   }
   return 0u;
}

/* 长期参考位图：有效项的 AssociatedFlag。 */
static uint32_t
long_term_expected (const DXVA_PicParams_H264 *Pic)
{
   uint32_t Map = 0u;
   uint32_t i;

   for (i = 0u; i < 16u; i++) {
      if (Pic->RefFrameList[i].bPicEntry != 0xFFu &&
          Pic->RefFrameList[i].AssociatedFlag != 0u)
         Map |= 1u << i;
   }
   return Map;
}

/*
 * 逐字段核对 Baseline 关键帧的 SPS/PPS 格：格的内容由参数集里的取值与库的固定写法
 * 决定。ScalingGpu 是 reg180 与 PPS 末 32 位写的缩放表地址。
 */
static void
check_spspps_fields (const DXVA_PicParams_H264 *Pic, const uint8_t *Cell,
                     uint32_t ScalingGpu)
{
   VEC_BITS B;
   uint32_t v;

   B.Data = Cell;
   B.Pos = 0u;

   /* SPS 的 32 字节。 */
   v = bits_get(&B, 13u);
   CHECK(v == 0x1FFFu, "sps id/profile/constraint = 0x%x, expected all ones", v);
   v = bits_get(&B, 2u);
   CHECK(v == Pic->chroma_format_idc, "sps chroma_format_idc = %u, expected %u", v,
         (unsigned)Pic->chroma_format_idc);
   v = bits_get(&B, 3u);
   CHECK(v == Pic->bit_depth_luma_minus8, "sps bit_depth_luma_minus8 = %u, expected %u", v,
         (unsigned)Pic->bit_depth_luma_minus8);
   v = bits_get(&B, 3u);
   CHECK(v == Pic->bit_depth_chroma_minus8, "sps bit_depth_chroma_minus8 = %u, expected %u", v,
         (unsigned)Pic->bit_depth_chroma_minus8);
   v = bits_get(&B, 1u);
   CHECK(v == 0u, "sps qpprime_y_zero_transform_bypass_flag = %u, expected 0", v);
   v = bits_get(&B, 4u);
   CHECK(v == Pic->log2_max_frame_num_minus4, "sps log2_max_frame_num_minus4 = %u, expected %u", v,
         (unsigned)Pic->log2_max_frame_num_minus4);
   v = bits_get(&B, 5u);
   CHECK(v == Pic->num_ref_frames, "sps num_ref_frames = %u, expected %u", v,
         (unsigned)Pic->num_ref_frames);
   v = bits_get(&B, 2u);
   CHECK(v == Pic->pic_order_cnt_type, "sps pic_order_cnt_type = %u, expected %u", v,
         (unsigned)Pic->pic_order_cnt_type);
   v = bits_get(&B, 4u);
   CHECK(v == Pic->log2_max_pic_order_cnt_lsb_minus4,
         "sps log2_max_pic_order_cnt_lsb_minus4 = %u, expected %u", v,
         (unsigned)Pic->log2_max_pic_order_cnt_lsb_minus4);
   v = bits_get(&B, 1u);
   CHECK(v == Pic->delta_pic_order_always_zero_flag,
         "sps delta_pic_order_always_zero_flag = %u, expected %u", v,
         (unsigned)Pic->delta_pic_order_always_zero_flag);
   v = bits_get(&B, 12u);
   CHECK(v == (uint32_t)Pic->wFrameWidthInMbsMinus1 + 1u,
         "sps width in mbs = %u, expected %u", v,
         (unsigned)Pic->wFrameWidthInMbsMinus1 + 1u);
   /* 高度是 PicHeightInMapUnits：DXVA 的帧高按 (2 − frame_mbs_only_flag) 折算
    * （MPP h264d_fill.c 填 pic_height_in_map_units_minus1，主线
    * rkvdec-vdpu381-h264.c 写 pic_height_in_map_units_minus1 + 1）。 */
   v = bits_get(&B, 12u);
   CHECK(v == ((uint32_t)Pic->wFrameHeightInMbsMinus1 + 1u) / (2u - (Pic->frame_mbs_only_flag != 0u ? 1u : 0u)),
         "sps height in map units = %u, expected %u", v,
         ((unsigned)Pic->wFrameHeightInMbsMinus1 + 1u) / (2u - (Pic->frame_mbs_only_flag != 0u ? 1u : 0u)));
   v = bits_get(&B, 1u);
   CHECK(v == Pic->frame_mbs_only_flag, "sps frame_mbs_only_flag = %u, expected %u", v,
         (unsigned)Pic->frame_mbs_only_flag);
   v = bits_get(&B, 1u);
   CHECK(v == Pic->MbaffFrameFlag, "sps MbaffFrameFlag = %u, expected %u", v,
         (unsigned)Pic->MbaffFrameFlag);
   v = bits_get(&B, 1u);
   CHECK(v == Pic->direct_8x8_inference_flag, "sps direct_8x8_inference_flag = %u, expected %u", v,
         (unsigned)Pic->direct_8x8_inference_flag);
   v = bits_get(&B, 1u);
   CHECK(v == 1u, "sps mvc_extension_enable = %u, expected 1", v);
   v = bits_get(&B, 2u);
   CHECK(v == 1u, "sps num_views = %u, expected 1 (MVC off)", v);
   check_zero_bits(&B, 256u, "sps");
   B.Pos = 256u;

   /* PPS 的 16 字节。 */
   v = bits_get(&B, 13u);
   CHECK(v == 0x1FFFu, "pps pps_id/sps_id = 0x%x, expected all ones", v);
   v = bits_get(&B, 1u);
   CHECK(v == Pic->entropy_coding_mode_flag, "pps entropy_coding_mode_flag = %u, expected %u", v,
         (unsigned)Pic->entropy_coding_mode_flag);
   v = bits_get(&B, 1u);
   CHECK(v == Pic->pic_order_present_flag, "pps pic_order_present_flag = %u, expected %u", v,
         (unsigned)Pic->pic_order_present_flag);
   v = bits_get(&B, 5u);
   CHECK(v == Pic->num_ref_idx_l0_active_minus1, "pps num_ref_idx_l0_active_minus1 = %u, expected %u",
         v, (unsigned)Pic->num_ref_idx_l0_active_minus1);
   v = bits_get(&B, 5u);
   CHECK(v == Pic->num_ref_idx_l1_active_minus1, "pps num_ref_idx_l1_active_minus1 = %u, expected %u",
         v, (unsigned)Pic->num_ref_idx_l1_active_minus1);
   v = bits_get(&B, 1u);
   CHECK(v == Pic->weighted_pred_flag, "pps weighted_pred_flag = %u, expected %u", v,
         (unsigned)Pic->weighted_pred_flag);
   v = bits_get(&B, 2u);
   CHECK(v == Pic->weighted_bipred_idc, "pps weighted_bipred_idc = %u, expected %u", v,
         (unsigned)Pic->weighted_bipred_idc);
   v = bits_get(&B, 7u);
   CHECK(bits_signed(v, 7u) == (int32_t)Pic->pic_init_qp_minus26,
         "pps pic_init_qp_minus26 = %d, expected %d", (int)bits_signed(v, 7u),
         (int)Pic->pic_init_qp_minus26);
   v = bits_get(&B, 6u);
   CHECK(bits_signed(v, 6u) == (int32_t)Pic->pic_init_qs_minus26,
         "pps pic_init_qs_minus26 = %d, expected %d", (int)bits_signed(v, 6u),
         (int)Pic->pic_init_qs_minus26);
   v = bits_get(&B, 5u);
   CHECK(bits_signed(v, 5u) == (int32_t)Pic->chroma_qp_index_offset,
         "pps chroma_qp_index_offset = %d, expected %d", (int)bits_signed(v, 5u),
         (int)Pic->chroma_qp_index_offset);
   v = bits_get(&B, 1u);
   CHECK(v == Pic->deblocking_filter_control_present_flag,
         "pps deblocking_filter_control_present_flag = %u, expected %u", v,
         (unsigned)Pic->deblocking_filter_control_present_flag);
   v = bits_get(&B, 1u);
   CHECK(v == Pic->constrained_intra_pred_flag, "pps constrained_intra_pred_flag = %u, expected %u",
         v, (unsigned)Pic->constrained_intra_pred_flag);
   v = bits_get(&B, 1u);
   CHECK(v == Pic->redundant_pic_cnt_present_flag,
         "pps redundant_pic_cnt_present_flag = %u, expected %u", v,
         (unsigned)Pic->redundant_pic_cnt_present_flag);
   v = bits_get(&B, 1u);
   CHECK(v == Pic->transform_8x8_mode_flag, "pps transform_8x8_mode_flag = %u, expected %u", v,
         (unsigned)Pic->transform_8x8_mode_flag);
   v = bits_get(&B, 5u);
   CHECK(bits_signed(v, 5u) == (int32_t)Pic->second_chroma_qp_index_offset,
         "pps second_chroma_qp_index_offset = %d, expected %d", (int)bits_signed(v, 5u),
         (int)Pic->second_chroma_qp_index_offset);
   v = bits_get(&B, 1u);
   CHECK(v == 0u, "pps scaling_list_enable = %u, expected 0 (flat qmatrix)", v);
   v = bits_get(&B, 32u);
   CHECK(v == ScalingGpu, "pps scaling list address = 0x%08x, expected 0x%08x", v, ScalingGpu);
   v = bits_get(&B, 16u);
   CHECK(v == long_term_expected(Pic), "pps long-term bitmap = 0x%04x, expected 0x%04x", v,
         long_term_expected(Pic));
   v = bits_get(&B, 16u);
   CHECK(v == 0u, "pps layer id bitmap = 0x%04x, expected 0", v);
   check_zero_bits(&B, 384u, "pps");

   /* 256 格内容相同：只抽查最后一格的同一字段。 */
   CHECK(memcmp(Cell, Cell + (VCODEC_H264_SPSPPS_CELLS - 1u) * VCODEC_H264_SPSPPS_CELL_SIZE,
                VCODEC_H264_SPSPPS_CELL_SIZE) == 0,
         "the last of 256 sps/pps cells differs from the first");
}

/* 写表里偏移 Reg 的一条；没有时返回 NULL。 */
static const RKG_VID_REG_ENTRY *
find_entry (const RKG_VID_SUB_PRIV *Table, uint32_t Reg)
{
   uint32_t i;

   for (i = 0u; i < Table->Count; i++) {
      if (Table->Entry[i].Reg == Reg)
         return &Table->Entry[i];
   }
   return NULL;
}

/* 偏移 Reg 的值与期望相同；Iova 为 1 时还要求是地址条目。 */
static void
expect_reg (const char *Name, uint32_t Frame, const RKG_VID_SUB_PRIV *Table, uint32_t Reg,
            uint32_t Want, uint32_t Iova)
{
   const RKG_VID_REG_ENTRY *E = find_entry(Table, Reg);

   CHECK(E != NULL, "%s frame %u: reg 0x%03X is missing", Name, Frame, Reg);
   if (E == NULL)
      return;
   CHECK(E->Value == Want, "%s frame %u: reg 0x%03X = 0x%08X, expected 0x%08X", Name, Frame, Reg,
         E->Value, Want);
   if (Iova != 0u)
      CHECK((E->Flags & RKG_VID_REG_F_IOVA) != 0u, "%s frame %u: reg 0x%03X is not an address entry",
            Name, Frame, Reg);
}

/*
 * 这一帧的码流缓冲按 DXVA 与 MPP 的约定排：片 0 在偏移 0，各片首尾相接，最后一片
 * 结束处就是码流长度；reg016（0x040）是码流长度按 16 字节向上对齐（MPP
 * h264d_fill.c 的 DataSize = MPP_ALIGN(strm_offset, 16)，经 hal_h264d_com.c
 * 与 hal_h264d_vdpu34x.c 写进 reg016_str_len），reg128、reg129（0x200、0x204）
 * 都是码流起点（hal_h264d_vdpu34x.c）。
 * 整段码流一次提交时 reg016 是整段的长度，单元解出的是码流开头那一帧。
 */
static void
check_stream_layout (const VEC_SEGMENT *S, uint32_t Frame, const DXVA_Slice_H264_Short *Slices,
                     uint32_t SliceCount, uint32_t StreamLength, const RKG_VID_SUB_PRIV *Out)
{
   uint32_t Pos = 0u;
   uint32_t i;

   for (i = 0u; i < SliceCount; i++) {
      CHECK(Slices[i].BSNALunitDataLocation == Pos,
            "%s frame %u: slice %u at %u, expected %u (slices back to back from 0)", S->Name, Frame, i,
            (unsigned)Slices[i].BSNALunitDataLocation, Pos);
      Pos = Slices[i].BSNALunitDataLocation + Slices[i].SliceBytesInBuffer;
   }
   CHECK(Pos == StreamLength, "%s frame %u: the last slice ends at %u, the stream has %u byte(s)",
         S->Name, Frame, Pos, StreamLength);
   if (S->WantStreamBytes != NULL)
      CHECK(StreamLength == S->WantStreamBytes[Frame], "%s frame %u: stream %u byte(s), expected %u",
            S->Name, Frame, StreamLength, S->WantStreamBytes[Frame]);
   expect_reg(S->Name, Frame, Out, 0x040u, (StreamLength + 15u) & ~15u, 0u);
   expect_reg(S->Name, Frame, Out, 0x200u, S->StreamGpu, 1u);
   expect_reg(S->Name, Frame, Out, 0x204u, S->StreamGpu, 1u);
}

/*
 * 帧间各帧的期望，按参考实现的算法手算。
 *   - reg099（0x18C）每个参考 8 位：bit0 按场编码、bit1 顶场使用、bit2 底场使用、
 *     bit3 colmv 有效（MPP vdpu34x_com.h 的位定义，hal_h264d_vdpu34x.c
 *     的填法）。帧参考两场都用、colmv 有效，为 0x0E；空槽为 0。
 *   - reg164～179（0x290 起）第 i 个参考的亮度地址，空槽填最近一个有效参考
 *     （hal_h264d_vdpu34x.c 与 426-428 的 near_index）；reg181～196（0x2D4 起）是同一表面
 *     的 colmv。Slot0 是第 0 槽的表面，Rest 是其余各槽的表面。
 *   - reg065、reg066（0x104、0x108）是当前图两场的 POC，reg067+2i、reg068+2i（0x10C 起）
 *     是第 i 个参考两场的 POC（hal_h264d_vdpu34x.c、392-393）。POC 的值取探针向量头
 *     （vdecprobe_vectors.h）按解码顺序给出的 DecodePoc：baseline 与 high 为 0、2、4，
 *     main-b 为 0、2、1、3；帧图两场相同。
 *   - POC 高位（0x320～0x32C）：没有槽被替换成当前帧，全为 0（hal_h264d_vdpu34x.c）。
 *   - RPS（私有表 RPS 段）：前 16 个 16 位是 frame_num 折算值，之后 16 位 0、16 位层号，
 *     再是 P、B0、B1 三张表各 32 项 7 位，项值为 DPB 下标 | 有效位 0x10 | 底场 0x20
 *     （hal_h264d_vdpu34x.c 的 prepare_framerps）。P 表按 PicNum 降序（H.264
 *     8.2.4.2.1）；B0 先取 POC 小于当前的降序、再取大于当前的升序，B1 反过来（8.2.4.2.3）。
 */
typedef struct {
   const char *Segment;
   uint32_t    Frame;
   uint32_t    RefCount;
   uint32_t    RefInfo;
   uint32_t    Slot0;
   uint32_t    Rest;
   int32_t     CurPoc;
   int32_t     RefPoc[2];
   uint16_t    Wrap[2];
   uint8_t     P[2];
   uint8_t     B0[2];
   uint8_t     B1[2];
   uint32_t    CheckB;
   uint32_t    ErrorSurface;  /* reg132 的表面下标 */
   uint32_t    ErrorCtrl;     /* reg021 */
} VEC_INTER_CASE;

/*
 * ErrorSurface 与 ErrorCtrl 按 MPP hal_h264d_vdpu34x.c 的参考循环手算：取
 * FrameNumList 小于当前 frame_num 且大于 0 的最大者作错误参考；选中且
 * weighted_pred_flag 为 0（这几段都是 0）时 reg021 为 0x4，没有选中时错误参考是
 * 当前帧、reg021 为 0x6。各帧的 frame_num 与 FrameNumList 取数据头里的 DXVA 结构：
 * baseline 与 high 第 1 帧 frame_num 1、参考 frame_num 0，不选；baseline 第 2 帧
 * frame_num 2、参考 frame_num 1（表面 1）；main-b 第 2、3 帧 frame_num 2，参考
 * frame_num 0 与 1，选 frame_num 1 的表面 1。
 */
static const VEC_INTER_CASE InterCases[] = {
   /* baseline 第 1、2 帧：P，一个参考（num_ref_frames 为 1） */
   { "h264-baseline", 1u, 1u, 0x0000000Eu, 0u, 0u, 2, { 0, 0 }, { 0u, 0u }, { 0x10u, 0u },
     { 0u, 0u }, { 0u, 0u }, 0u, 1u, 0x6u },
   { "h264-baseline", 2u, 1u, 0x0000000Eu, 1u, 1u, 4, { 2, 0 }, { 1u, 0u }, { 0x10u, 0u },
     { 0u, 0u }, { 0u, 0u }, 0u, 1u, 0x4u },
   /* high 第 1 帧：P，四个片，参考与 baseline 第 1 帧相同 */
   { "h264-high", 1u, 1u, 0x0000000Eu, 0u, 0u, 2, { 0, 0 }, { 0u, 0u }, { 0x10u, 0u },
     { 0u, 0u }, { 0u, 0u }, 0u, 1u, 0x6u },
   /* main-b 解码顺序第 2 帧：B（POC 1），参考 I（POC 0）与 P（POC 2） */
   { "h264-main-b", 2u, 2u, 0x00000E0Eu, 0u, 1u, 1, { 0, 2 }, { 0u, 1u }, { 0x11u, 0x10u },
     { 0x10u, 0x11u }, { 0x11u, 0x10u }, 1u, 1u, 0x4u },
   /* main-b 解码顺序第 3 帧：P（POC 3），B 帧不作参考，参考仍是 I 与 P */
   { "h264-main-b", 3u, 2u, 0x00000E0Eu, 0u, 1u, 3, { 0, 2 }, { 0u, 1u }, { 0x11u, 0x10u },
     { 0u, 0u }, { 0u, 0u }, 0u, 1u, 0x4u },
};

/* 实际核对过的帧间用例数与 High 用例数；test_vectors 核对每个用例都执行到了。 */
static uint32_t inter_checked;
static uint32_t high_checked;

static void
check_inter (const VEC_SEGMENT *S, uint32_t Frame, const RKG_VID_SUB_PRIV *Out, const uint8_t *Rps)
{
   uint32_t c;
   uint32_t i;

   for (c = 0u; c < (sizeof(InterCases) / sizeof(InterCases[0])); c++) {
      const VEC_INTER_CASE *K = &InterCases[c];
      VEC_BITS              B;
      uint32_t              List;

      if (strcmp(K->Segment, S->Name) != 0 || K->Frame != Frame)
         continue;
      inter_checked++;
      expect_reg(S->Name, Frame, Out, 0x034u, 0x00048201u, 0u);   /* cur_pic_is_idr 为 0 */
      expect_reg(S->Name, Frame, Out, 0x18Cu, K->RefInfo, 0u);
      for (i = 1u; i < 4u; i++)
         expect_reg(S->Name, Frame, Out, 0x18Cu + 4u * i, 0u, 0u);
      for (i = 0u; i < 16u; i++) {
         uint32_t Surface = (i == 0u) ? K->Slot0 : K->Rest;

         expect_reg(S->Name, Frame, Out, 0x290u + 4u * i, S->LumaGpu[Surface], 1u);
         expect_reg(S->Name, Frame, Out, 0x2D4u + 4u * i, S->ColmvGpu[Surface], 1u);
      }
      expect_reg(S->Name, Frame, Out, 0x104u, (uint32_t)K->CurPoc, 0u);
      expect_reg(S->Name, Frame, Out, 0x108u, (uint32_t)K->CurPoc, 0u);
      for (i = 0u; i < 16u; i++) {
         uint32_t Want = (i < K->RefCount) ? (uint32_t)K->RefPoc[i] : 0u;

         expect_reg(S->Name, Frame, Out, 0x10Cu + 8u * i, Want, 0u);
         expect_reg(S->Name, Frame, Out, 0x110u + 8u * i, Want, 0u);
      }
      for (i = 0u; i < 4u; i++)
         expect_reg(S->Name, Frame, Out, 0x320u + 4u * i, 0u, 0u);
      expect_reg(S->Name, Frame, Out, 0x210u, S->LumaGpu[K->ErrorSurface], 1u);
      expect_reg(S->Name, Frame, Out, 0x054u, K->ErrorCtrl, 0u);

      B.Data = Rps;
      B.Pos = 0u;
      for (i = 0u; i < 16u; i++) {
         uint32_t Want = (i < K->RefCount) ? K->Wrap[i] : 0u;
         uint32_t v = bits_get(&B, 16u);

         CHECK(v == Want, "%s frame %u: rps frame_num_wrap[%u] = %u, expected %u", S->Name, Frame, i, v,
               Want);
      }
      CHECK(bits_get(&B, 32u) == 0u, "%s frame %u: rps reserved and layer bits are not 0", S->Name,
            Frame);
      for (List = 0u; List < 3u; List++) {
         const uint8_t *Want = (List == 0u) ? K->P : ((List == 1u) ? K->B0 : K->B1);

         for (i = 0u; i < 32u; i++) {
            uint32_t v = bits_get(&B, 7u);

            if (List != 0u && K->CheckB == 0u)
               continue;
            CHECK(v == ((i < 2u) ? Want[i] : 0u), "%s frame %u: rps list %u entry %u = 0x%02X, expected 0x%02X",
                  S->Name, Frame, List, i, v, (i < 2u) ? Want[i] : 0u);
         }
      }
   }
}

/*
 * High 档。第 0 帧的 PPS 格（PPS 从格的第 256 位起）：entropy_coding_mode_flag 在 PPS 的
 * 第 13 位，transform_8x8_mode_flag 在第 49 位，scaling_list_enable 在第 55 位，其后 32 位
 * 是缩放表地址（MPP hal_h264d_vdpu34x.c 的位序）。这一段是 CAVLC 加 8x8 变换：码流
 * PPS 的 RBSP 是 CE 3C B0（entropy_coding_mode_flag 0、transform_8x8_mode_flag 1）；系统编码器
 * 打开 8x8 变换时出的 CABAC 码流连系统解码器也解不出来，向量生成程序因此对 High 段用 CAVLC。
 * 这一段的 SPS 与 PPS 都没有缩放表，使能位为 0
 * （MPP h264d_fill.c：pic_scaling_matrix_present_flag 或
 * seq_scaling_matrix_present_flag 为 1 时才置 1）；缩放表段是八张平坦 16。地址按主线
 * rkvdec-vdpu381-h264.c 与 363-364 写缩放表段，reg012 的 scanlist_addr_valid_en
 * 为 1（hal_h264d_vdpu34x.c）。
 */
static void
check_high (const VEC_SEGMENT *S, uint32_t Frame, const uint8_t *Cell, const uint8_t *Scaling,
            uint32_t ScalingGpu, const RKG_VID_SUB_PRIV *Out)
{
   VEC_BITS B;
   uint32_t i;

   if (strcmp(S->Name, "h264-high") != 0 || Frame != 0u)
      return;
   high_checked++;
   B.Data = Cell;
   B.Pos = 256u + 13u;
   CHECK(bits_get(&B, 1u) == 0u, "high frame 0: pps entropy_coding_mode_flag is not 0 (the segment is CAVLC)");
   B.Pos = 256u + 49u;
   CHECK(bits_get(&B, 1u) == 1u, "high frame 0: pps transform_8x8_mode_flag is not 1");
   CHECK(bits_get(&B, 5u) == 0u, "high frame 0: pps second_chroma_qp_index_offset is not 0");
   CHECK(bits_get(&B, 1u) == 0u, "high frame 0: pps scaling_list_enable is not 0");
   CHECK(bits_get(&B, 32u) == ScalingGpu, "high frame 0: pps scaling list address is not 0x%08X",
         ScalingGpu);
   for (i = 0u; i < 6u * 16u + 2u * 64u; i++)
      CHECK(Scaling[i] == 16u, "high frame 0: scaling byte %u = %u, expected 16", i, Scaling[i]);
   expect_reg(S->Name, Frame, Out, 0x2D0u, ScalingGpu, 1u);
   {
      const RKG_VID_REG_ENTRY *E = find_entry(Out, 0x030u);

      CHECK(E != NULL && (E->Value & (1u << 8)) != 0u,
            "high frame 0: reg012 scanlist_addr_valid_en is not set (0x%08X)", E != NULL ? E->Value : 0u);
   }
}

/* H.264 Table 7-3、7-4 的缺省表，按 DXVA 的之字形次序（码流里的列表次序）。 */
static const uint8_t zz_default_4x4_intra[16] = {
   6, 13, 13, 20, 20, 20, 28, 28, 28, 28, 32, 32, 32, 37, 37, 42,
};
static const uint8_t zz_default_4x4_inter[16] = {
   10, 14, 14, 20, 20, 20, 24, 24, 24, 24, 27, 27, 27, 30, 30, 34,
};
static const uint8_t zz_default_8x8_intra[64] = {
   6,  10, 10, 13, 11, 13, 16, 16, 16, 16, 18, 18, 18, 18, 18, 23,
   23, 23, 23, 23, 23, 25, 25, 25, 25, 25, 25, 25, 27, 27, 27, 27,
   27, 27, 27, 27, 29, 29, 29, 29, 29, 29, 29, 31, 31, 31, 31, 31,
   31, 33, 33, 33, 33, 33, 36, 36, 36, 36, 38, 38, 38, 40, 40, 42,
};
static const uint8_t zz_default_8x8_inter[64] = {
   9,  13, 13, 15, 13, 15, 17, 17, 17, 17, 19, 19, 19, 19, 19, 21,
   21, 21, 21, 21, 21, 22, 22, 22, 22, 22, 22, 22, 24, 24, 24, 24,
   24, 24, 24, 24, 25, 25, 25, 25, 25, 25, 25, 27, 27, 27, 27, 27,
   27, 28, 28, 28, 28, 28, 30, 30, 30, 30, 32, 32, 32, 33, 33, 35,
};

/* 同四张表的光栅次序：MPP h264d_scalist.c 的 Default4x4Intra、Default4x4Inter、
 * Default8x8Intra、Default8x8Inter，MPP 把它们原样拷进缩放表（hal_h264d_vdpu34x.c）。 */
static const uint8_t mpp_default_4x4_intra[16] = {
   6, 13, 20, 28, 13, 20, 28, 32, 20, 28, 32, 37, 28, 32, 37, 42,
};
static const uint8_t mpp_default_4x4_inter[16] = {
   10, 14, 20, 24, 14, 20, 24, 27, 20, 24, 27, 30, 24, 27, 30, 34,
};
static const uint8_t mpp_default_8x8_intra[64] = {
   6, 10, 13, 16, 18, 23, 25, 27, 10, 11, 16, 18, 23, 25, 27, 29,
   13, 16, 18, 23, 25, 27, 29, 31, 16, 18, 23, 25, 27, 29, 31, 33,
   18, 23, 25, 27, 29, 31, 33, 36, 23, 25, 27, 29, 31, 33, 36, 38,
   25, 27, 29, 31, 33, 36, 38, 40, 27, 29, 31, 33, 36, 38, 40, 42,
};
static const uint8_t mpp_default_8x8_inter[64] = {
   9, 13, 15, 17, 19, 21, 22, 24, 13, 13, 17, 19, 21, 22, 24, 25,
   15, 17, 19, 21, 22, 24, 25, 27, 17, 19, 21, 22, 24, 25, 27, 28,
   19, 21, 22, 24, 25, 27, 28, 30, 21, 22, 24, 25, 27, 28, 30, 32,
   22, 24, 25, 27, 28, 30, 32, 33, 24, 25, 27, 28, 30, 32, 33, 35,
};

/*
 * 缺省缩放表：High 第 0 帧的输入改用 Table 7-3、7-4 的缺省表（SPS 写了
 * seq_scaling_matrix_present_flag、各表都按 Table 7-2 回退到缺省表时 DXVA 给出的就是这
 * 一组），缩放表段应与 MPP 的光栅次序缺省表逐字节相同，PPS 的使能位为 1。
 */
static void
check_default_scaling (const VCODEC_H264_BUILD_IN *Base, const VCODEC_LAYOUT *Layout)
{
   DXVA_Qmatrix_H264    Qm;
   VCODEC_H264_BUILD_IN In = *Base;
   RKG_VID_SUB_PRIV     Out;
   VCODEC_H264_ERROR    Err;
   const uint8_t       *Scl;
   VEC_BITS             B;
   uint32_t             i;
   uint32_t             j;

   for (i = 0u; i < 6u; i++)
      memcpy(Qm.bScalingLists4x4[i], (i < 3u) ? zz_default_4x4_intra : zz_default_4x4_inter, 16u);
   memcpy(Qm.bScalingLists8x8[0], zz_default_8x8_intra, 64u);
   memcpy(Qm.bScalingLists8x8[1], zz_default_8x8_inter, 64u);
   In.Qm = &Qm;
   CHECK(vcodec_h264_build(&In, &Out, NULL, &Err) == VCODEC_H264_OK, "default scaling: build refused %s = %u",
         Err.Field != NULL ? Err.Field : "?", Err.Value);
   Scl = In.PrivCpu + Layout->Priv.ScalingOffset;
   for (i = 0u; i < 6u; i++) {
      const uint8_t *Want = (i < 3u) ? mpp_default_4x4_intra : mpp_default_4x4_inter;

      for (j = 0u; j < 16u; j++)
         CHECK(Scl[i * 16u + j] == Want[j], "default scaling: 4x4 list %u byte %u = %u, expected %u", i, j,
               Scl[i * 16u + j], Want[j]);
   }
   for (i = 0u; i < 2u; i++) {
      const uint8_t *Want = (i == 0u) ? mpp_default_8x8_intra : mpp_default_8x8_inter;

      for (j = 0u; j < 64u; j++)
         CHECK(Scl[96u + i * 64u + j] == Want[j], "default scaling: 8x8 list %u byte %u = %u, expected %u", i,
               j, Scl[96u + i * 64u + j], Want[j]);
   }
   B.Data = In.PrivCpu + Layout->Priv.SpsPpsOffset;
   B.Pos = 256u + 55u;
   CHECK(bits_get(&B, 1u) == 1u, "default scaling: pps scaling_list_enable is not 1");
}

/* 一帧：按数组重建输入，调库，逐字节核对写表与 SPS/PPS 格。 */
static void
check_frame (const VEC_SEGMENT *S, uint32_t Frame)
{
   DXVA_PicParams_H264       Pic;
   DXVA_Qmatrix_H264         Qm;
   DXVA_Slice_H264_Short     Slices[8];
   VCODEC_H264_BUILD_IN      In;
   VCODEC_H264_SURFACE       Surfaces[VCODEC_H264_SURFACE_COUNT];
   VCODEC_H264_ERROR         Err;
   VCODEC_LAYOUT             Layout;
   VCODEC_LAYOUT_ERROR       LErr;
   RKG_VID_SUB_PRIV          Out;
   static uint8_t            PrivCpu[VCODEC_H264_PRIV_SIZE];
   uint8_t                  *Stream;
   uint32_t                  SliceCount;
   uint32_t                  StreamLength;
   uint32_t                  Ret;
   uint32_t                  i;

   memset(&Pic, 0, sizeof(Pic));
   memset(&Qm, 0, sizeof(Qm));
   memset(Slices, 0, sizeof(Slices));
   memcpy(&Pic, S->Pic[Frame], sizeof(Pic));
   memcpy(&Qm, S->Qm[Frame], sizeof(Qm));
   SliceCount = S->SliceCount[Frame];
   CHECK(SliceCount <= (sizeof(Slices) / sizeof(Slices[0])), "%s frame %u: %u slices",
         S->Name, Frame, SliceCount);
   if (SliceCount > (sizeof(Slices) / sizeof(Slices[0])))
      return;
   memcpy(Slices, S->Slices + Frame * S->MaxSlices * sizeof(DXVA_Slice_H264_Short),
          SliceCount * sizeof(DXVA_Slice_H264_Short));

   StreamLength = S->StreamBytes[Frame];
   Stream = (uint8_t *)malloc((size_t)StreamLength);
   CHECK(Stream != NULL, "%s frame %u: malloc(%u) failed", S->Name, Frame, StreamLength);
   if (Stream == NULL)
      return;
   memset(Stream, 0, (size_t)StreamLength);
   for (i = 0u; i < SliceCount; i++) {
      uint32_t Off = Slices[i].BSNALunitDataLocation;
      uint8_t  Nal = (i == 0u && Frame == 0u) ? 0x65u : 0x41u;

      if (Off + 4u > StreamLength) {
         CHECK(0, "%s frame %u: slice %u offset %u past stream %u", S->Name, Frame, i, Off,
               StreamLength);
         continue;
      }
      Stream[Off] = 0u;
      Stream[Off + 1u] = 0u;
      Stream[Off + 2u] = 1u;
      Stream[Off + 3u] = Nal;
   }

   Ret = vcodec_layout(((uint32_t)Pic.wFrameWidthInMbsMinus1 + 1u) << 4,
                       ((uint32_t)Pic.wFrameHeightInMbsMinus1 + 1u) << 4,
                       S->Stride, Pic.frame_mbs_only_flag, StreamLength, &Layout, &LErr);
   CHECK(Ret == VCODEC_LAYOUT_OK, "%s frame %u: layout refused %s = %u", S->Name, Frame,
         LErr.Field != NULL ? LErr.Field : "?", LErr.Value);
   if (Ret != VCODEC_LAYOUT_OK) {
      free(Stream);
      return;
   }
   CHECK(Layout.Surface.Stride == S->Stride && Layout.Surface.Height == S->OutputHeight,
         "%s frame %u: layout %ux%u, dump %ux%u", S->Name, Frame, Layout.Surface.Stride,
         Layout.Surface.Height, S->Stride, S->OutputHeight);
   CHECK(Layout.Priv.Size == S->PrivSize, "%s frame %u: priv size %u, dump %u", S->Name, Frame,
         Layout.Priv.Size, S->PrivSize);
   CHECK(Layout.RcbSize == S->RcbSize, "%s frame %u: rcb size %u, dump %u", S->Name, Frame,
         (unsigned)Layout.RcbSize, S->RcbSize);

   memset(Surfaces, 0, sizeof(Surfaces));
   for (i = 0u; i < S->SurfaceCount; i++) {
      Surfaces[i].LumaGpu = S->LumaGpu[i];
      Surfaces[i].ColmvGpu = S->ColmvGpu[i];
      Surfaces[i].FieldCoded = 0u;
      Surfaces[i].ColmvValid = 1u;
   }

   memset(&Err, 0, sizeof(Err));
   Ret = vcodec_h264_priv_init(PrivCpu, (uint32_t)Layout.Priv.Size, &Err);
   CHECK(Ret == VCODEC_H264_OK, "%s frame %u: priv_init refused %s = %u", S->Name, Frame,
         Err.Field != NULL ? Err.Field : "?", Err.Value);

   memset(&In, 0, sizeof(In));
   In.Pic = &Pic;
   In.Qm = &Qm;
   In.Slices = Slices;
   In.SliceCount = SliceCount;
   In.StreamGpu = S->StreamGpu;
   In.StreamCpu = Stream;
   In.StreamLength = StreamLength;
   In.Surfaces = Surfaces;
   In.OutputStride = S->Stride;
   In.OutputHeight = Layout.Surface.Height;
   In.PrivGpu = S->PrivGpu;
   In.PrivCpu = PrivCpu;
   In.RcbGpu = S->RcbGpu;
   In.ResvStart = VEC_RESV_START;
   In.ResvSize = VEC_RESV_SIZE;
   In.TimeoutThreshold = 0u;

   Ret = vcodec_h264_build(&In, &Out, NULL, &Err);
   CHECK(Ret == VCODEC_H264_OK, "%s frame %u: build refused %s = %u", S->Name, Frame,
         Err.Field != NULL ? Err.Field : "?", Err.Value);
   if (Ret == VCODEC_H264_OK) {
      CHECK(memcmp(&Out, S->Table[Frame], RKG_VID_SUB_PRIV_SIZE) == 0,
            "%s frame %u: the write table differs from the dump", S->Name, Frame);
      CHECK(memcmp(PrivCpu + Layout.Priv.SpsPpsOffset, S->SpsPps[Frame],
                   VCODEC_H264_SPSPPS_CELL_SIZE) == 0,
            "%s frame %u: the SPS/PPS cell differs from the dump", S->Name, Frame);
      if (S->CheckSpsPpsFields != 0u && Frame == 0u) {
         check_spspps_fields(&Pic, PrivCpu + Layout.Priv.SpsPpsOffset,
                             S->PrivGpu + Layout.Priv.ScalingOffset);
         CHECK(scaling_enable_expected(&Qm) == 0u,
               "%s frame %u: the qmatrix is not flat 16", S->Name, Frame);
      }
      check_stream_layout(S, Frame, Slices, SliceCount, StreamLength, &Out);
      check_inter(S, Frame, &Out, PrivCpu + Layout.Priv.RpsOffset);
      check_high(S, Frame, PrivCpu + Layout.Priv.SpsPpsOffset, PrivCpu + Layout.Priv.ScalingOffset,
                 S->PrivGpu + Layout.Priv.ScalingOffset, &Out);
      if (strcmp(S->Name, "h264-high") == 0 && Frame == 0u)
         check_default_scaling(&In, &Layout);
   }

   free(Stream);
}

/* 128 字节向上对齐。 */
static uint64_t
align128 (uint64_t Value)
{
   return (Value + 127u) / 128u * 128u;
}

/*
 * 场编码与 MBAFF。向量里没有隔行码流，这里取 pcm-1920x1080 第 0 帧的 DXVA 输入
 * （68 个宏块行），只改 frame_mbs_only_flag 为 0，再分别置 field_pic_flag（PAFF
 * 的顶场）或 MbaffFrameFlag（MBAFF 帧），即 1080i 的两种编码。期望按参考实现
 * 计算：
 *   - SPS 格的高度是 PicHeightInMapUnits = 68 / 2 = 34（主线 rkvdec-vdpu381-h264.c
 *     写 pic_height_in_map_units_minus1 + 1）。
 *   - colmv 按 MPP 的 vdpu34x_h264d_setup_colmv_buf：宽 align(1920, 64)、高
 *     align(34 × 16, 64) = 576，不压缩，块数 宽 / 4 × 高 / 4，每块 16 字节，按 128
 *     对齐后乘 2，为 2211840。按帧高 1088 再乘 2 的算法得 4177920，新算法不大于它，
 *     按旧算法分配的调用方仍然够用。
 */
static void
check_interlaced (const VEC_SEGMENT *S, uint32_t FieldPic, const char *Kind)
{
   DXVA_PicParams_H264       Pic;
   DXVA_Qmatrix_H264         Qm;
   DXVA_Slice_H264_Short     Slices[8];
   VCODEC_H264_BUILD_IN      In;
   VCODEC_H264_SURFACE       Surfaces[VCODEC_H264_SURFACE_COUNT];
   VCODEC_H264_ERROR         Err;
   VCODEC_LAYOUT             Layout;
   VCODEC_LAYOUT_ERROR       LErr;
   RKG_VID_SUB_PRIV          Out;
   static uint8_t            PrivCpu[VCODEC_H264_PRIV_SIZE];
   uint8_t                  *Stream;
   VEC_BITS                  B;
   uint32_t                  SliceCount, StreamLength, Width, FrameRows, MapUnits;
   uint64_t                  WantColmv, OldColmv;
   uint32_t                  Ret, i;

   memcpy(&Pic, S->Pic[0], sizeof(Pic));
   memcpy(&Qm, S->Qm[0], sizeof(Qm));
   Pic.frame_mbs_only_flag = 0u;
   Pic.field_pic_flag = FieldPic;
   Pic.MbaffFrameFlag = FieldPic != 0u ? 0u : 1u;
   Pic.CurrPic.AssociatedFlag = 0u;

   SliceCount = S->SliceCount[0];
   memset(Slices, 0, sizeof(Slices));
   if (SliceCount > (sizeof(Slices) / sizeof(Slices[0]))) {
      CHECK(0, "%s %s: %u slices", S->Name, Kind, SliceCount);
      return;
   }
   memcpy(Slices, S->Slices, SliceCount * sizeof(DXVA_Slice_H264_Short));

   StreamLength = S->StreamBytes[0];
   Stream = (uint8_t *)calloc(1u, (size_t)StreamLength);
   CHECK(Stream != NULL, "%s %s: calloc(%u) failed", S->Name, Kind, StreamLength);
   if (Stream == NULL)
      return;
   for (i = 0u; i < SliceCount; i++) {
      uint32_t Off = Slices[i].BSNALunitDataLocation;

      if (Off + 4u > StreamLength)
         continue;
      Stream[Off + 2u] = 1u;
      Stream[Off + 3u] = 0x65u;
   }

   Width = ((uint32_t)Pic.wFrameWidthInMbsMinus1 + 1u) << 4;
   FrameRows = (uint32_t)Pic.wFrameHeightInMbsMinus1 + 1u;
   MapUnits = FrameRows / 2u;
   Ret = vcodec_layout(Width, FrameRows << 4, S->Stride, 0u, StreamLength, &Layout, &LErr);
   CHECK(Ret == VCODEC_LAYOUT_OK, "%s %s: layout refused %s = %u", S->Name, Kind,
         LErr.Field != NULL ? LErr.Field : "?", LErr.Value);
   if (Ret != VCODEC_LAYOUT_OK) {
      free(Stream);
      return;
   }

   WantColmv = align128((uint64_t)((Width + 63u) / 64u * 64u) / 4u *
                        ((MapUnits * 16u + 63u) / 64u * 64u / 4u) * 16u) * 2u;
   OldColmv = align128((uint64_t)((Width + 63u) / 64u * 64u) / 4u *
                       ((FrameRows * 16u + 63u) / 64u * 64u / 4u) * 16u) * 2u;
   CHECK(MapUnits == 34u, "%s %s: map units %u, expected 34", S->Name, Kind, MapUnits);
   CHECK(Layout.ColmvSize == WantColmv && WantColmv == 2211840u,
         "%s %s: colmv %llu, MPP %llu", S->Name, Kind, (unsigned long long)Layout.ColmvSize,
         (unsigned long long)WantColmv);
   CHECK(Layout.ColmvSize <= OldColmv, "%s %s: colmv %llu exceeds the frame-height size %llu",
         S->Name, Kind, (unsigned long long)Layout.ColmvSize, (unsigned long long)OldColmv);
   CHECK(Layout.ColmvSize == vcodec_layout_colmv_size(Width, FrameRows << 4, 16u, 0u),
         "%s %s: layout colmv differs from vcodec_layout_colmv_size", S->Name, Kind);

   memset(Surfaces, 0, sizeof(Surfaces));
   for (i = 0u; i < S->SurfaceCount; i++) {
      Surfaces[i].LumaGpu = S->LumaGpu[i];
      Surfaces[i].ColmvGpu = S->ColmvGpu[i];
      Surfaces[i].FieldCoded = (uint8_t)FieldPic;
      Surfaces[i].ColmvValid = 1u;
   }
   memset(&Err, 0, sizeof(Err));
   CHECK(vcodec_h264_priv_init(PrivCpu, (uint32_t)Layout.Priv.Size, &Err) == VCODEC_H264_OK,
         "%s %s: priv_init refused", S->Name, Kind);

   memset(&In, 0, sizeof(In));
   In.Pic = &Pic;
   In.Qm = &Qm;
   In.Slices = Slices;
   In.SliceCount = SliceCount;
   In.StreamGpu = S->StreamGpu;
   In.StreamCpu = Stream;
   In.StreamLength = StreamLength;
   In.Surfaces = Surfaces;
   In.OutputStride = S->Stride;
   In.OutputHeight = Layout.Surface.Height;
   In.PrivGpu = S->PrivGpu;
   In.PrivCpu = PrivCpu;
   In.RcbGpu = S->RcbGpu;
   In.ResvStart = VEC_RESV_START;
   In.ResvSize = VEC_RESV_SIZE;

   Ret = vcodec_h264_build(&In, &Out, NULL, &Err);
   CHECK(Ret == VCODEC_H264_OK, "%s %s: build refused %s = %u", S->Name, Kind,
         Err.Field != NULL ? Err.Field : "?", Err.Value);
   if (Ret == VCODEC_H264_OK) {
      B.Data = PrivCpu + Layout.Priv.SpsPpsOffset;
      B.Pos = 38u;
      CHECK(bits_get(&B, 12u) == Width / 16u, "%s %s: sps width", S->Name, Kind);
      CHECK(bits_get(&B, 12u) == MapUnits, "%s %s: sps height is not %u map units", S->Name, Kind,
            MapUnits);
      CHECK(bits_get(&B, 1u) == 0u, "%s %s: sps frame_mbs_only_flag is not 0", S->Name, Kind);
      CHECK(bits_get(&B, 1u) == (FieldPic != 0u ? 0u : 1u), "%s %s: sps MbaffFrameFlag", S->Name,
            Kind);
      /* reg012 的 colmv 压缩位为 0（场编码与 MBAFF 都不压缩）。 */
      expect_reg(S->Name, 0u, &Out, 0x030u, 0x00000180u, 0u);
   }

   /* 帧的宏块行数为奇数时（67 行）拒绝，写出字段与取值。 */
   Pic.wFrameHeightInMbsMinus1 = 66u;
   Ret = vcodec_h264_build(&In, &Out, NULL, &Err);
   CHECK(Ret == VCODEC_H264_REJ_FIELD_HEIGHT && Err.Field != NULL &&
            strcmp(Err.Field, "wFrameHeightInMbsMinus1") == 0 && Err.Value == 66u,
         "%s %s odd rows: code %u field %s value %u", S->Name, Kind, Ret,
         Err.Field != NULL ? Err.Field : "?", Err.Value);

   free(Stream);
}

static void
test_interlaced (void)
{
   uint32_t s;

   for (s = 0u; s < (sizeof(Segments) / sizeof(Segments[0])); s++) {
      if (strcmp(Segments[s].Name, "pcm-1920x1080") != 0)
         continue;
      check_interlaced(&Segments[s], 1u, "paff top field");
      check_interlaced(&Segments[s], 0u, "mbaff frame");
      return;
   }
   CHECK(0, "segment pcm-1920x1080 not found");
}

static void
test_vectors (void)
{
   uint32_t s;
   uint32_t f;
   uint32_t Frames = 0u;

   for (s = 0u; s < (sizeof(Segments) / sizeof(Segments[0])); s++) {
      for (f = 0u; f < Segments[s].Frames; f++) {
         check_frame(&Segments[s], f);
         Frames++;
      }
   }
   CHECK(inter_checked == (uint32_t)(sizeof(InterCases) / sizeof(InterCases[0])),
         "%u of %u inter-frame cases matched a frame", inter_checked,
         (unsigned)(sizeof(InterCases) / sizeof(InterCases[0])));
   CHECK(high_checked == 1u, "the high-profile case matched %u frame(s), expected 1", high_checked);
   printf("vectors: %u segments, %u frames, %u inter-frame cases, %u high-profile case\n",
          (unsigned)(sizeof(Segments) / sizeof(Segments[0])), Frames, inter_checked, high_checked);
}

/* h264-main 第 0 帧那一片与 h264-high 第 0 帧四片开头的字节（起始码、NAL 头与片头，
 * 取自探针的 vdecprobe_vectors.h）与各片的字节数。 */
static const uint8_t main0_head[12] = { 0x00, 0x00, 0x01, 0x65, 0x88, 0x80, 0x4B, 0xFF,
                                        0xB8, 0xF7, 0x78, 0x8C };
static const uint32_t high0_bytes[4] = { 444u, 425u, 484u, 453u };
static const uint8_t high0_head[4][12] = {
   { 0x00, 0x00, 0x01, 0x65, 0x88, 0x80, 0x41, 0xEF, 0xBF, 0x0F, 0x0F, 0xA8 },
   { 0x00, 0x00, 0x01, 0x65, 0x02, 0x60, 0x88, 0x04, 0x1E, 0xFB, 0xF2, 0xF8 },
   { 0x00, 0x00, 0x01, 0x65, 0x01, 0x2E, 0x22, 0x01, 0x07, 0xBF, 0xD9, 0xAA },
   { 0x00, 0x00, 0x01, 0x65, 0x01, 0xC4, 0x22, 0x01, 0x07, 0xBE, 0xE1, 0xFF },
};

static const VEC_SEGMENT *
find_segment (const char *Name)
{
   uint32_t s;

   for (s = 0u; s < (sizeof(Segments) / sizeof(Segments[0])); s++) {
      if (strcmp(Segments[s].Name, Name) == 0)
         return &Segments[s];
   }
   return NULL;
}

static void
expect_slices (const char *What, const DXVA_PicParams_H264 *Pic,
               const DXVA_Slice_H264_Short *Slices, uint32_t Count, const uint8_t *Stream,
               uint32_t Length, uint32_t WantErrors, uint32_t WantIndex, uint32_t WantMissing)
{
   VCODEC_H264_SLICE_CHECK C;
   uint32_t Ret = vcodec_h264_check_slices(Pic, Slices, Count, Stream, Length, &C);

   CHECK(Ret == WantErrors && C.Errors == WantErrors && C.Index == WantIndex &&
            C.MissingMbs == WantMissing,
         "%s: errors 0x%02x slice %u field %s value %u missing %u, expected 0x%02x slice %u "
         "missing %u", What, Ret, C.Index, C.Field != NULL ? C.Field : "-", C.Value,
         C.MissingMbs, WantErrors, WantIndex, WantMissing);
   printf("slices: %s -> errors 0x%02x slice %u field %s value %u missing %u\n", What, Ret,
          C.Index, C.Field != NULL ? C.Field : "-", C.Value, C.MissingMbs);
}

/* 片头核对。输入是开发板上解码统计用到的两段：main 第 0 帧（一片 298 字节）与 high
 * 第 0 帧（四片，first_mb_in_slice 0、75、150、225，整帧 300 个宏块）。片数据用 0xAB
 * 填充：核对只读片头。 */
static void
test_slice_headers (void)
{
   const VEC_SEGMENT    *M = find_segment("h264-main");
   const VEC_SEGMENT    *H = find_segment("h264-high");
   DXVA_PicParams_H264   Pic;
   DXVA_Slice_H264_Short One;
   DXVA_Slice_H264_Short S[4], T[4];
   uint8_t               Buf[2048];
   uint32_t              Pos = 0u;
   uint32_t              i;

   CHECK(M != NULL && H != NULL, "segments h264-main and h264-high not found");
   if (M == NULL || H == NULL)
      return;

   /* main 第 0 帧 */
   memset(&Pic, 0, sizeof(Pic));
   memcpy(&Pic, M->Pic[0], sizeof(Pic));
   memset(&One, 0, sizeof(One));
   One.SliceBytesInBuffer = 298u;
   memset(Buf, 0xAB, sizeof(Buf));
   memcpy(Buf, main0_head, sizeof(main0_head));
   expect_slices("main frame 0", &Pic, &One, 1u, Buf, 298u, 0u, 0u, 0u);

   /* 开发板实测的截断帧：一片只留 149 字节，片表同样写 149。片头完整，片头核对查不
    * 出，解码核也没有报；这是已知限制，期望值 0。 */
   One.SliceBytesInBuffer = 149u;
   expect_slices("main frame 0 cut to 149 bytes", &Pic, &One, 1u, Buf, 149u, 0u, 0u, 0u);
   /* 同样截断而片表仍写 298 */
   One.SliceBytesInBuffer = 298u;
   expect_slices("main frame 0, slice table past the stream", &Pic, &One, 1u, Buf, 149u,
                 VCODEC_H264_SLICE_ERR_CUT, 0u, 0u);
   /* 片的位置在码流之外 */
   One.BSNALunitDataLocation = 298u;
   expect_slices("main frame 0, location past the stream", &Pic, &One, 1u, Buf, 298u,
                 VCODEC_H264_SLICE_ERR_RANGE, 0u, 0u);
   One.BSNALunitDataLocation = 0u;

   /* NAL 头之后插 00 96：first_mb_in_slice 由 0（1 位）变为 300（ue 码 17 位，最后一位
    * 是原来的那一位），其余片头不变；整帧 300 个宏块，300 越界。 */
   memcpy(Buf, main0_head, 4u);
   Buf[4] = 0x00u;
   Buf[5] = 0x96u;
   memcpy(Buf + 6u, main0_head + 4u, 8u);
   One.SliceBytesInBuffer = 300u;
   expect_slices("main frame 0, first_mb_in_slice 300", &Pic, &One, 1u, Buf, 300u,
                 VCODEC_H264_SLICE_ERR_FIRST_MB, 0u, 0u);
   /* 同一片在 640x480 的图像里没有越界，而是第一片不从 0 起 */
   Pic.wFrameWidthInMbsMinus1 = 39u;
   Pic.wFrameHeightInMbsMinus1 = 29u;
   expect_slices("first slice starts at macroblock 300", &Pic, &One, 1u, Buf, 300u,
                 VCODEC_H264_SLICE_ERR_MISSING, 0u, 300u);
   /* 场图 1200 / 2 = 600 个宏块；MBAFF 按宏块对，300 对是第 600 个宏块 */
   Pic.MbaffFrameFlag = 1u;
   Pic.frame_mbs_only_flag = 0u;
   expect_slices("mbaff, first slice starts at pair 300", &Pic, &One, 1u, Buf, 300u,
                 VCODEC_H264_SLICE_ERR_MISSING, 0u, 600u);
   Pic.wFrameHeightInMbsMinus1 = 14u;
   expect_slices("mbaff, pair 300 of 300", &Pic, &One, 1u, Buf, 300u,
                 VCODEC_H264_SLICE_ERR_FIRST_MB, 0u, 0u);
   Pic.field_pic_flag = 1u;
   Pic.MbaffFrameFlag = 0u;
   expect_slices("field, macroblock 300 of 300", &Pic, &One, 1u, Buf, 300u,
                 VCODEC_H264_SLICE_ERR_FIRST_MB, 0u, 0u);

   /* slice_type 10（0x88 → 0x8B）、SP（1 00100 …）与 IDR 图像里的 P（1 1 1…） */
   memcpy(&Pic, M->Pic[0], sizeof(Pic));
   memset(Buf, 0xAB, sizeof(Buf));
   memcpy(Buf, main0_head, sizeof(main0_head));
   One.SliceBytesInBuffer = 298u;
   Buf[4] = 0x8Bu;
   expect_slices("slice_type 10", &Pic, &One, 1u, Buf, 298u, VCODEC_H264_SLICE_ERR_TYPE, 0u, 0u);
   Buf[4] = 0x93u;  /* 1 00100 11：slice_type 3（SP） */
   expect_slices("slice_type 3", &Pic, &One, 1u, Buf, 298u, VCODEC_H264_SLICE_ERR_TYPE, 0u, 0u);
   Buf[4] = 0xE0u;  /* 1 1 1…：slice_type 0（P） */
   expect_slices("IDR with a P slice", &Pic, &One, 1u, Buf, 298u, VCODEC_H264_SLICE_ERR_TYPE, 0u,
                 0u);
   Buf[3] = 0x41u;  /* 非 IDR 的 P 片 */
   expect_slices("non-IDR P slice", &Pic, &One, 1u, Buf, 298u, 0u, 0u, 0u);

   /* NAL 头：forbidden_zero_bit、类型 2（数据分区）、0 */
   Buf[3] = 0xE5u;
   expect_slices("forbidden_zero_bit", &Pic, &One, 1u, Buf, 298u, VCODEC_H264_SLICE_ERR_NAL, 0u,
                 0u);
   Buf[3] = 0x62u;
   expect_slices("nal_unit_type 2", &Pic, &One, 1u, Buf, 298u, VCODEC_H264_SLICE_ERR_NAL, 0u, 0u);
   /* 整片被 0 填充 */
   memset(Buf, 0, sizeof(Buf));
   expect_slices("all zero slice", &Pic, &One, 1u, Buf, 298u, VCODEC_H264_SLICE_ERR_START, 0u, 0u);
   /* 片头读不出：NAL 头之后全 0（前导 0 过多） */
   memcpy(Buf, main0_head, 4u);
   expect_slices("slice header of zeros", &Pic, &One, 1u, Buf, 298u, VCODEC_H264_SLICE_ERR_HEADER,
                 0u, 0u);
   /* 片头在 NAL 头之后就没有了 */
   memcpy(Buf, main0_head, sizeof(main0_head));
   One.SliceBytesInBuffer = 4u;
   expect_slices("slice ends after the NAL header", &Pic, &One, 1u, Buf, 298u,
                 VCODEC_H264_SLICE_ERR_HEADER, 0u, 0u);
   /* 片的范围里先有 AUD（NAL 类型 9），其后才是片：不报错；只有 AUD 时报 NAL */
   {
      static const uint8_t aud[6] = { 0x00, 0x00, 0x01, 0x09, 0x10, 0x00 };

      memset(Buf, 0xAB, sizeof(Buf));
      memcpy(Buf, aud, sizeof(aud));
      memcpy(Buf + sizeof(aud), main0_head, sizeof(main0_head));
      One.SliceBytesInBuffer = 304u;
      expect_slices("AUD before the slice", &Pic, &One, 1u, Buf, 304u, 0u, 0u, 0u);
      One.SliceBytesInBuffer = 5u;
      expect_slices("AUD only", &Pic, &One, 1u, Buf, 304u, VCODEC_H264_SLICE_ERR_NAL, 0u, 0u);
   }
   /* 四字节起始码与起始码前多出的零 */
   memset(Buf, 0xAB, sizeof(Buf));
   memset(Buf, 0, 3u);
   memcpy(Buf + 3u, main0_head, sizeof(main0_head));
   One.SliceBytesInBuffer = 301u;
   expect_slices("leading zero bytes", &Pic, &One, 1u, Buf, 301u, 0u, 0u, 0u);

   /* high 第 0 帧的四片 */
   memcpy(&Pic, H->Pic[0], sizeof(Pic));
   memset(Buf, 0xAB, sizeof(Buf));
   memset(S, 0, sizeof(S));
   for (i = 0u; i < 4u; i++) {
      S[i].BSNALunitDataLocation = Pos;
      S[i].SliceBytesInBuffer = high0_bytes[i];
      memcpy(Buf + Pos, high0_head[i], sizeof(high0_head[i]));
      Pos += high0_bytes[i];
   }
   CHECK(Pos == 1806u, "high frame 0 is %u bytes, expected 1806", Pos);
   expect_slices("high frame 0", &Pic, S, 4u, Buf, Pos, 0u, 0u, 0u);
   expect_slices("high frame 0 without the first slice", &Pic, S + 1, 3u, Buf, Pos,
                 VCODEC_H264_SLICE_ERR_MISSING, 0u, 75u);
   /* 缺中间或末尾的片：片头看不出，期望 0 */
   T[0] = S[0];
   T[1] = S[2];
   T[2] = S[3];
   expect_slices("high frame 0 without the second slice", &Pic, T, 3u, Buf, Pos, 0u, 0u, 0u);
   expect_slices("high frame 0 without the last slice", &Pic, S, 3u, Buf, Pos, 0u, 0u, 0u);
   /* 第二片重复、第三片在第二片之前 */
   T[0] = S[0];
   T[1] = S[1];
   T[2] = S[1];
   expect_slices("slice repeated", &Pic, T, 3u, Buf, Pos, VCODEC_H264_SLICE_ERR_ORDER, 2u, 0u);
   T[1] = S[2];
   expect_slices("slice order", &Pic, T, 3u, Buf, Pos, VCODEC_H264_SLICE_ERR_ORDER, 2u, 0u);
   Pic.redundant_pic_cnt_present_flag = 1u;
   expect_slices("slice order with redundant slices", &Pic, T, 3u, Buf, Pos, 0u, 0u, 0u);
   Pic.redundant_pic_cnt_present_flag = 0u;
   /* 第二片的起始码被改掉 */
   Buf[high0_bytes[0] + 2u] = 0x00u;
   expect_slices("second slice without a start code", &Pic, S, 4u, Buf, Pos,
                 VCODEC_H264_SLICE_ERR_START, 1u, 0u);

   CHECK(vcodec_h264_check_slices(NULL, S, 4u, Buf, Pos, NULL) == 0u, "NULL pic");
   CHECK(vcodec_h264_check_slices(&Pic, NULL, 4u, Buf, Pos, NULL) == 0u, "NULL slices");
   CHECK(vcodec_h264_check_slices(&Pic, S, 4u, NULL, Pos, NULL) == 0u, "NULL stream");
}

/* 长度寄存器 reg016：应用交 298 字节写 304，交 149 字节写 160（按 16 向上对齐，MPP
 * h264d_fill.c 同一算法），不按缓冲的整块长度（开发板上的码流缓冲是 1179 字节）。 */
static void
test_stream_length (void)
{
   static const uint32_t Bytes[4] = { 298u, 149u, 160u, 1u };
   static const uint32_t Want[4] = { 304u, 160u, 160u, 16u };
   const VEC_SEGMENT    *M = find_segment("h264-main");
   DXVA_PicParams_H264   Pic;
   DXVA_Qmatrix_H264     Qm;
   DXVA_Slice_H264_Short One;
   VCODEC_H264_SURFACE   Surfaces[VCODEC_H264_SURFACE_COUNT];
   VCODEC_H264_BUILD_IN  In;
   VCODEC_H264_ERROR     Err;
   RKG_VID_SUB_PRIV      Out;
   static uint8_t        PrivCpu[VCODEC_H264_PRIV_SIZE];
   uint8_t               Buf[1184];
   uint32_t              i, n;

   CHECK(M != NULL, "segment h264-main not found");
   if (M == NULL)
      return;
   memcpy(&Pic, M->Pic[0], sizeof(Pic));
   memcpy(&Qm, M->Qm[0], sizeof(Qm));
   memset(Surfaces, 0, sizeof(Surfaces));
   for (i = 0u; i < M->SurfaceCount; i++) {
      Surfaces[i].LumaGpu = M->LumaGpu[i];
      Surfaces[i].ColmvGpu = M->ColmvGpu[i];
      Surfaces[i].ColmvValid = 1u;
   }
   for (n = 0u; n < 3u; n++) {
      memset(Buf, 0, sizeof(Buf));
      memset(Buf, 0xAB, Bytes[n]);
      memcpy(Buf, main0_head, sizeof(main0_head));
      memset(&One, 0, sizeof(One));
      One.SliceBytesInBuffer = Bytes[n];
      memset(&In, 0, sizeof(In));
      In.Pic = &Pic;
      In.Qm = &Qm;
      In.Slices = &One;
      In.SliceCount = 1u;
      In.StreamGpu = M->StreamGpu;
      In.StreamCpu = Buf;
      In.StreamLength = Bytes[n];
      In.StreamCapacity = 1179u;
      In.Surfaces = Surfaces;
      In.OutputStride = M->Stride;
      In.OutputHeight = M->OutputHeight;
      In.PrivGpu = M->PrivGpu;
      In.PrivCpu = PrivCpu;
      In.RcbGpu = M->RcbGpu;
      In.ResvStart = VEC_RESV_START;
      In.ResvSize = VEC_RESV_SIZE;
      memset(&Err, 0, sizeof(Err));
      CHECK(vcodec_h264_build(&In, &Out, NULL, &Err) == VCODEC_H264_OK,
            "%u bytes: build refused %s = %u", Bytes[n], Err.Field != NULL ? Err.Field : "?",
            Err.Value);
      expect_reg("h264-main length", Bytes[n], &Out, 0x040u, Want[n], 0u);
      /* 出错检测的几个寄存器：与 MPP 在 RK3588 上的写值相同 */
      expect_reg("h264-main reg013", Bytes[n], &Out, 0x034u, 0x01048201u, 0u);
      expect_reg("h264-main reg017", Bytes[n], &Out, 0x044u, 0x00003FFFu, 0u);
      expect_reg("h264-main reg021", Bytes[n], &Out, 0x054u, 0x00000006u, 0u);
      expect_reg("h264-main reg024", Bytes[n], &Out, 0x060u, 0u, 0u);
      expect_reg("h264-main reg025", Bytes[n], &Out, 0x064u, 0u, 0u);
      expect_reg("h264-main reg026", Bytes[n], &Out, 0x068u, 0x800FFFEFu, 0u);
   }
   CHECK(vcodec_layout_stream_size(Bytes[3]) == Want[3], "1 byte is padded to 16");
}

/* 单色（4:0:0）与 10 位：同一段真实向量（h264-main 的第 0 帧），色度与位深取单色与
 * 10 位两种，其余字段与码流不动，核对库照常出写表、参数集格的色度与两个位深原样写
 * 进格，以及 10 位要按紧凑 10 位的一行核行距；4:2:2 与 4:4:4 被拒。
 *
 * 这里核的是写表与参数集格。像素无法在主机上核对（解码单元在开发板上），一致性码流
 * 的逐帧像素 MD5 留给 VID-REG-H264 的上板切片，本文件只保证同一份输入下库的产出与
 * 手算一致。 */
static void
test_mono_and_10bit (void)
{
   const VEC_SEGMENT    *M = find_segment("h264-main");
   DXVA_PicParams_H264   Pic;
   DXVA_Qmatrix_H264     Qm;
   DXVA_Slice_H264_Short One;
   VCODEC_H264_SURFACE   Surfaces[VCODEC_H264_SURFACE_COUNT];
   VCODEC_H264_BUILD_IN  In;
   VCODEC_H264_ERROR     Err;
   RKG_VID_SUB_PRIV      Out;
   VCODEC_LAYOUT         Layout;
   VCODEC_LAYOUT_ERROR   LErr;
   static uint8_t        PrivCpu[VCODEC_H264_PRIV_SIZE];
   uint32_t              CompactWidth, Stride, Bytes, i;
   uint8_t               Buf[2048];

   CHECK(M != NULL, "segment h264-main not found");
   if (M == NULL)
      return;

   memcpy(&Pic, M->Pic[0], sizeof(Pic));
   memcpy(&Qm, M->Qm[0], sizeof(Qm));
   memset(Surfaces, 0, sizeof(Surfaces));
   for (i = 0u; i < M->SurfaceCount; i++) {
      Surfaces[i].LumaGpu = M->LumaGpu[i];
      Surfaces[i].ColmvGpu = M->ColmvGpu[i];
      Surfaces[i].ColmvValid = 1u;
   }

   Bytes = M->StreamBytes[0];
   memset(&LErr, 0, sizeof(LErr));
   CHECK(vcodec_layout(((uint32_t)Pic.wFrameWidthInMbsMinus1 + 1u) * 16u,
                       ((uint32_t)Pic.wFrameHeightInMbsMinus1 + 1u) * 16u,
                       M->Stride, 1u, Bytes, &Layout, &LErr) == VCODEC_LAYOUT_OK,
         "layout refused %s = %u", LErr.Field != NULL ? LErr.Field : "?",
         LErr.Value);
   memset(Buf, 0, sizeof(Buf));
   memcpy(Buf, main0_head, sizeof(main0_head));
   memset(&One, 0, sizeof(One));
   One.SliceBytesInBuffer = Bytes;
   memset(&In, 0, sizeof(In));
   In.Pic = &Pic;
   In.Qm = &Qm;
   In.Slices = &One;
   In.SliceCount = 1u;
   In.StreamGpu = M->StreamGpu;
   In.StreamCpu = Buf;
   In.StreamLength = Bytes;
   In.StreamCapacity = (uint32_t)sizeof(Buf);
   In.Surfaces = Surfaces;
   In.OutputStride = M->Stride;
   In.OutputHeight = M->OutputHeight;
   In.PrivGpu = M->PrivGpu;
   In.PrivCpu = PrivCpu;
   In.RcbGpu = M->RcbGpu;
   In.ResvStart = VEC_RESV_START;
   In.ResvSize = VEC_RESV_SIZE;

   /* 单色：色度字段 0 进格，行距仍是 8 位的一行，写表通过。 */
   Pic.chroma_format_idc = 0u;
   Pic.bit_depth_luma_minus8 = 0u;
   Pic.bit_depth_chroma_minus8 = 0u;
   memset(&Err, 0, sizeof(Err));
   CHECK(vcodec_h264_build(&In, &Out, NULL, &Err) == VCODEC_H264_OK,
         "mono: build refused %s = %u",
         Err.Field != NULL ? Err.Field : "?", Err.Value);
   check_spspps_fields(&Pic, PrivCpu + Layout.Priv.SpsPpsOffset,
                      M->PrivGpu + Layout.Priv.ScalingOffset);
   expect_reg("mono", 0u, &Out, 0x048u, M->Stride / 16u, 0u);

   /* 10 位：亮度一行是紧凑 10 位的 ceil(宽 × 10 / 8)，行距取它的 64 对齐值；格里的
    * 两个位深写 2。 */
   Pic.chroma_format_idc = 1u;
   Pic.bit_depth_luma_minus8 = 2u;
   Pic.bit_depth_chroma_minus8 = 2u;
   CompactWidth =
      ((((uint32_t)Pic.wFrameWidthInMbsMinus1 + 1u) * 16u) * 10u + 7u) / 8u;
   Stride = (CompactWidth + 63u) / 64u * 64u;
   In.OutputStride = Stride;
   memset(&Err, 0, sizeof(Err));
   CHECK(vcodec_h264_build(&In, &Out, NULL, &Err) == VCODEC_H264_OK,
         "10 bit: build refused %s = %u",
         Err.Field != NULL ? Err.Field : "?", Err.Value);
   check_spspps_fields(&Pic, PrivCpu + Layout.Priv.SpsPpsOffset,
                      M->PrivGpu + Layout.Priv.ScalingOffset);
   expect_reg("10 bit", 0u, &Out, 0x048u, Stride / 16u, 0u);

   /* 10 位码流配 8 位的行距（这一段向量的行距）：拒绝，免得单元按紧凑 10 位的一行
    * 越过表面。 */
   In.OutputStride = M->Stride;
   memset(&Err, 0, sizeof(Err));
   CHECK(vcodec_h264_build(&In, &Out, NULL, &Err) == VCODEC_H264_REJ_STRIDE,
         "10 bit on 8 bit surface: code %u (%s), expected REJ_STRIDE",
         vcodec_h264_build(&In, &Out, NULL, &Err),
         vcodec_h264_reason_name(VCODEC_H264_REJ_STRIDE));
   CHECK(Err.Field != NULL && strcmp(Err.Field, "output.stride") == 0,
         "10 bit on 8 bit surface: field '%s'",
         Err.Field != NULL ? Err.Field : "(null)");
   CHECK(Err.Value == M->Stride, "10 bit on 8 bit surface: value %u", Err.Value);

   /* 4:2:2 与 4:4:4 仍被拒，取值原样带回。 */
   for (i = 2u; i < 4u; i++) {
      Pic.chroma_format_idc = (USHORT)i;
      Pic.bit_depth_luma_minus8 = 0u;
      Pic.bit_depth_chroma_minus8 = 0u;
      In.OutputStride = M->Stride;
      memset(&Err, 0, sizeof(Err));
      CHECK(vcodec_h264_build(&In, &Out, NULL, &Err) == VCODEC_H264_REJ_CHROMA,
            "chroma %u: code %u", i,
            vcodec_h264_build(&In, &Out, NULL, &Err));
      CHECK(Err.Field != NULL && strcmp(Err.Field, "chroma_format_idc") == 0,
            "chroma %u: field '%s'", i,
            Err.Field != NULL ? Err.Field : "(null)");
      CHECK(Err.Value == i, "chroma %u: value %u", i, Err.Value);
   }
}

int
main (void)
{
   test_vectors();
   test_interlaced();
   test_slice_headers();
   test_stream_length();
   test_mono_and_10bit();

   if (failures) {
      printf("vcodec_h264_vectors: %d failure(s)\n", failures);
      return 1;
   }
   printf("vcodec_h264_vectors: all passed\n");
   return 0;
}
