/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 真实输入单测：按 vdecprobe -dump -c 出的数组重建库的输入，逐帧调
 * vcodec_av1_cdf_prepare 与 vcodec_av1_build_ex，把 CDF 输入表、写表与出参和数组里的值
 * 逐字节核对。
 *
 * 八段 libaom 的 AV1 测试码流（66×66、196×196、CDF 更新、运动矢量投影、8 位与 10 位
 * 胶片颗粒、帧内块复制，共 36 个提交帧，另有 6 个 show_existing_frame 项不提交）。
 * 每帧的 DXVA 两结构、tile 表、这一帧的 tile 数据、CDF 输入表、整张写表与库的出参都在
 * vcodec_av1_vectors_data.h 里；假地址从 0x20000000 起按 4 KiB 排，开发板预留区
 * [0x200000, 0x10200000) 判通过。表面表与 CDF 副本按 dump 的同一做法准备：十项表面
 * 各一块 CDF 副本（12,544 字节，按 64 对齐），初始 Valid 为 0；每帧先组装 CDF 输入表、
 * 再出写表，最后按 finish 的规则写回本帧表面的副本（dump 不解码，输出表按输入表原样填）。
 * 入口的解码器级布局也与 dump 相同，按这一段的最大尺寸、位深与 tile 列数算一份传入。
 *
 * 第一段（av1-1-b8-01-size-66x66）的关键帧与第一个帧间帧另按"单测要求"逐字段核对
 * 参数段与地址段：期望值按 av1/reference.md 第 5、6、8、9、13 节的语义手算，依据写在
 * 用例注释里；表本身仍由库按最终源码出表，不在这里手改。
 *
 * 8 位胶片颗粒段的第 0 帧另把 DXVA 交给 vcodec_av1_fg_blocks，颗粒块与按规范独立重算的
 * 参照值逐项核对（test_grain_board）：写表里没有 AR 系数，系数的口径只在颗粒缓冲里体现。
 * 文档：VID-REG-AV1
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vcodec_av1.h"
#include "vcodec_av1_vectors_data.h"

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
#define VEC_RESV_START   0x200000ull
#define VEC_RESV_SIZE    0x10000000ull

/* dump 的表面池：八个参考槽、当前帧与一个余量。 */
#define VEC_SURFACE_POOL 10u

typedef struct {
   const char                       *Name;
   uint32_t                          Frames;
   uint32_t                          Items;
   uint32_t                          MaxTiles;
   uint32_t                          Width;
   uint32_t                          Height;
   uint32_t                          BitDepth;
   uint32_t                          TileCols;
   uint32_t                          Stride;
   uint32_t                          HeightAligned;
   uint32_t                          StreamSize;
   uint32_t                          DecSize;
   uint32_t                          JobSize;
   uint32_t                          RefSize;
   uint32_t                          PpSize;
   uint32_t                          RefChromaOffset;
   uint32_t                          RefMvOffset;
   uint32_t                          PpChromaOffset;
   uint32_t                          StreamGpu;
   uint32_t                          DecGpu;
   uint32_t                          JobGpu;
   uint32_t                          CdfInGpu;
   uint32_t                          CdfOutGpu;
   const uint32_t                   *LumaGpu;
   const uint32_t                   *ChromaGpu;
   const uint32_t                   *MvGpu;
   const uint32_t                   *OutputGpu;
   const uint32_t                   *Submit;
   const uint32_t                   *Surface;
   const uint32_t                   *StreamBytes;
   const uint32_t                   *StreamOff;
   const uint8_t                    *StreamData;
   const uint8_t                   (*Pic)[sizeof(DXVA_PicParams_AV1)];
   const uint32_t                   *TileCounts;
   const uint8_t                    *Tiles;
   const uint8_t                   (*CdfIn)[VCODEC_AV1_CDF_TABLE_SIZE];
   const uint8_t                   (*Table)[RKG_VID_SUB_PRIV_SIZE];
   const uint32_t                   *OutPrimaryRef;
   const uint32_t                   *OutDefaultCdf;
   const uint32_t                   *OutMissingRefs;
   const uint32_t                   *OutTileCount;
   const uint32_t                   *OutTileSizeBytes;
   const uint32_t                   *OutApplyGrain;
} SEG;

static const SEG Segments[] = {
   {
      "av1-1-b8-01-size-66x66", 2u, 2u, 1u,
      66u, 66u, 8u, 1u, 80u, 72u,
      352u, 69632u, 24576u, 16384u, 8640u, 4356u, 6592u, 5760u,
      k_dump_av1_1_b8_01_size_66x66_stream_gpu,
      k_dump_av1_1_b8_01_size_66x66_dec_gpu,
      k_dump_av1_1_b8_01_size_66x66_job_gpu,
      k_dump_av1_1_b8_01_size_66x66_cdf_in_gpu,
      k_dump_av1_1_b8_01_size_66x66_cdf_out_gpu,
      k_dump_av1_1_b8_01_size_66x66_luma_gpu,
      k_dump_av1_1_b8_01_size_66x66_chroma_gpu,
      k_dump_av1_1_b8_01_size_66x66_mv_gpu,
      k_dump_av1_1_b8_01_size_66x66_output_gpu,
      k_dump_av1_1_b8_01_size_66x66_submit,
      k_dump_av1_1_b8_01_size_66x66_surface,
      k_dump_av1_1_b8_01_size_66x66_stream_bytes,
      k_dump_av1_1_b8_01_size_66x66_stream_off,
      k_dump_av1_1_b8_01_size_66x66_stream_data,
      k_dump_av1_1_b8_01_size_66x66_pic,
      k_dump_av1_1_b8_01_size_66x66_tile_count,
      (const uint8_t *)k_dump_av1_1_b8_01_size_66x66_tiles,
      k_dump_av1_1_b8_01_size_66x66_cdf_in,
      k_dump_av1_1_b8_01_size_66x66_table,
      k_dump_av1_1_b8_01_size_66x66_out_primary_ref,
      k_dump_av1_1_b8_01_size_66x66_out_default_cdf,
      k_dump_av1_1_b8_01_size_66x66_out_missing_refs,
      k_dump_av1_1_b8_01_size_66x66_out_tile_count,
      k_dump_av1_1_b8_01_size_66x66_out_tile_size_bytes,
      k_dump_av1_1_b8_01_size_66x66_out_apply_grain,
   },
   {
      "av1-1-b8-01-size-196x196", 2u, 2u, 1u,
      196u, 196u, 8u, 1u, 208u, 200u,
      576u, 90112u, 24576u, 77824u, 62400u, 38416u, 57664u, 41600u,
      k_dump_av1_1_b8_01_size_196x196_stream_gpu,
      k_dump_av1_1_b8_01_size_196x196_dec_gpu,
      k_dump_av1_1_b8_01_size_196x196_job_gpu,
      k_dump_av1_1_b8_01_size_196x196_cdf_in_gpu,
      k_dump_av1_1_b8_01_size_196x196_cdf_out_gpu,
      k_dump_av1_1_b8_01_size_196x196_luma_gpu,
      k_dump_av1_1_b8_01_size_196x196_chroma_gpu,
      k_dump_av1_1_b8_01_size_196x196_mv_gpu,
      k_dump_av1_1_b8_01_size_196x196_output_gpu,
      k_dump_av1_1_b8_01_size_196x196_submit,
      k_dump_av1_1_b8_01_size_196x196_surface,
      k_dump_av1_1_b8_01_size_196x196_stream_bytes,
      k_dump_av1_1_b8_01_size_196x196_stream_off,
      k_dump_av1_1_b8_01_size_196x196_stream_data,
      k_dump_av1_1_b8_01_size_196x196_pic,
      k_dump_av1_1_b8_01_size_196x196_tile_count,
      (const uint8_t *)k_dump_av1_1_b8_01_size_196x196_tiles,
      k_dump_av1_1_b8_01_size_196x196_cdf_in,
      k_dump_av1_1_b8_01_size_196x196_table,
      k_dump_av1_1_b8_01_size_196x196_out_primary_ref,
      k_dump_av1_1_b8_01_size_196x196_out_default_cdf,
      k_dump_av1_1_b8_01_size_196x196_out_missing_refs,
      k_dump_av1_1_b8_01_size_196x196_out_tile_count,
      k_dump_av1_1_b8_01_size_196x196_out_tile_size_bytes,
      k_dump_av1_1_b8_01_size_196x196_out_apply_grain,
   },
   {
      "av1-1-b8-04-cdfupdate", 2u, 2u, 1u,
      352u, 288u, 8u, 1u, 352u, 288u,
      30800u, 110592u, 24576u, 188416u, 152064u, 101376u, 152064u, 101376u,
      k_dump_av1_1_b8_04_cdfupdate_stream_gpu,
      k_dump_av1_1_b8_04_cdfupdate_dec_gpu,
      k_dump_av1_1_b8_04_cdfupdate_job_gpu,
      k_dump_av1_1_b8_04_cdfupdate_cdf_in_gpu,
      k_dump_av1_1_b8_04_cdfupdate_cdf_out_gpu,
      k_dump_av1_1_b8_04_cdfupdate_luma_gpu,
      k_dump_av1_1_b8_04_cdfupdate_chroma_gpu,
      k_dump_av1_1_b8_04_cdfupdate_mv_gpu,
      k_dump_av1_1_b8_04_cdfupdate_output_gpu,
      k_dump_av1_1_b8_04_cdfupdate_submit,
      k_dump_av1_1_b8_04_cdfupdate_surface,
      k_dump_av1_1_b8_04_cdfupdate_stream_bytes,
      k_dump_av1_1_b8_04_cdfupdate_stream_off,
      k_dump_av1_1_b8_04_cdfupdate_stream_data,
      k_dump_av1_1_b8_04_cdfupdate_pic,
      k_dump_av1_1_b8_04_cdfupdate_tile_count,
      (const uint8_t *)k_dump_av1_1_b8_04_cdfupdate_tiles,
      k_dump_av1_1_b8_04_cdfupdate_cdf_in,
      k_dump_av1_1_b8_04_cdfupdate_table,
      k_dump_av1_1_b8_04_cdfupdate_out_primary_ref,
      k_dump_av1_1_b8_04_cdfupdate_out_default_cdf,
      k_dump_av1_1_b8_04_cdfupdate_out_missing_refs,
      k_dump_av1_1_b8_04_cdfupdate_out_tile_count,
      k_dump_av1_1_b8_04_cdfupdate_out_tile_size_bytes,
      k_dump_av1_1_b8_04_cdfupdate_out_apply_grain,
   },
   {
      "av1-1-b8-06-mfmv", 4u, 4u, 1u,
      352u, 288u, 8u, 1u, 352u, 288u,
      29952u, 110592u, 24576u, 188416u, 152064u, 101376u, 152064u, 101376u,
      k_dump_av1_1_b8_06_mfmv_stream_gpu,
      k_dump_av1_1_b8_06_mfmv_dec_gpu,
      k_dump_av1_1_b8_06_mfmv_job_gpu,
      k_dump_av1_1_b8_06_mfmv_cdf_in_gpu,
      k_dump_av1_1_b8_06_mfmv_cdf_out_gpu,
      k_dump_av1_1_b8_06_mfmv_luma_gpu,
      k_dump_av1_1_b8_06_mfmv_chroma_gpu,
      k_dump_av1_1_b8_06_mfmv_mv_gpu,
      k_dump_av1_1_b8_06_mfmv_output_gpu,
      k_dump_av1_1_b8_06_mfmv_submit,
      k_dump_av1_1_b8_06_mfmv_surface,
      k_dump_av1_1_b8_06_mfmv_stream_bytes,
      k_dump_av1_1_b8_06_mfmv_stream_off,
      k_dump_av1_1_b8_06_mfmv_stream_data,
      k_dump_av1_1_b8_06_mfmv_pic,
      k_dump_av1_1_b8_06_mfmv_tile_count,
      (const uint8_t *)k_dump_av1_1_b8_06_mfmv_tiles,
      k_dump_av1_1_b8_06_mfmv_cdf_in,
      k_dump_av1_1_b8_06_mfmv_table,
      k_dump_av1_1_b8_06_mfmv_out_primary_ref,
      k_dump_av1_1_b8_06_mfmv_out_default_cdf,
      k_dump_av1_1_b8_06_mfmv_out_missing_refs,
      k_dump_av1_1_b8_06_mfmv_out_tile_count,
      k_dump_av1_1_b8_06_mfmv_out_tile_size_bytes,
      k_dump_av1_1_b8_06_mfmv_out_apply_grain,
   },
   {
      "av1-1-b8-23-film_grain-50", 11u, 14u, 1u,
      352u, 288u, 8u, 1u, 352u, 288u,
      15136u, 110592u, 24576u, 188416u, 152064u, 101376u, 152064u, 101376u,
      k_dump_av1_1_b8_23_film_grain_50_stream_gpu,
      k_dump_av1_1_b8_23_film_grain_50_dec_gpu,
      k_dump_av1_1_b8_23_film_grain_50_job_gpu,
      k_dump_av1_1_b8_23_film_grain_50_cdf_in_gpu,
      k_dump_av1_1_b8_23_film_grain_50_cdf_out_gpu,
      k_dump_av1_1_b8_23_film_grain_50_luma_gpu,
      k_dump_av1_1_b8_23_film_grain_50_chroma_gpu,
      k_dump_av1_1_b8_23_film_grain_50_mv_gpu,
      k_dump_av1_1_b8_23_film_grain_50_output_gpu,
      k_dump_av1_1_b8_23_film_grain_50_submit,
      k_dump_av1_1_b8_23_film_grain_50_surface,
      k_dump_av1_1_b8_23_film_grain_50_stream_bytes,
      k_dump_av1_1_b8_23_film_grain_50_stream_off,
      k_dump_av1_1_b8_23_film_grain_50_stream_data,
      k_dump_av1_1_b8_23_film_grain_50_pic,
      k_dump_av1_1_b8_23_film_grain_50_tile_count,
      (const uint8_t *)k_dump_av1_1_b8_23_film_grain_50_tiles,
      k_dump_av1_1_b8_23_film_grain_50_cdf_in,
      k_dump_av1_1_b8_23_film_grain_50_table,
      k_dump_av1_1_b8_23_film_grain_50_out_primary_ref,
      k_dump_av1_1_b8_23_film_grain_50_out_default_cdf,
      k_dump_av1_1_b8_23_film_grain_50_out_missing_refs,
      k_dump_av1_1_b8_23_film_grain_50_out_tile_count,
      k_dump_av1_1_b8_23_film_grain_50_out_tile_size_bytes,
      k_dump_av1_1_b8_23_film_grain_50_out_apply_grain,
   },
   {
      "av1-1-b10-00-quantizer-40", 2u, 2u, 1u,
      640u, 360u, 10u, 1u, 1280u, 360u,
      7072u, 155648u, 24576u, 495616u, 691200u, 288000u, 432000u, 460800u,
      k_dump_av1_1_b10_00_quantizer_40_stream_gpu,
      k_dump_av1_1_b10_00_quantizer_40_dec_gpu,
      k_dump_av1_1_b10_00_quantizer_40_job_gpu,
      k_dump_av1_1_b10_00_quantizer_40_cdf_in_gpu,
      k_dump_av1_1_b10_00_quantizer_40_cdf_out_gpu,
      k_dump_av1_1_b10_00_quantizer_40_luma_gpu,
      k_dump_av1_1_b10_00_quantizer_40_chroma_gpu,
      k_dump_av1_1_b10_00_quantizer_40_mv_gpu,
      k_dump_av1_1_b10_00_quantizer_40_output_gpu,
      k_dump_av1_1_b10_00_quantizer_40_submit,
      k_dump_av1_1_b10_00_quantizer_40_surface,
      k_dump_av1_1_b10_00_quantizer_40_stream_bytes,
      k_dump_av1_1_b10_00_quantizer_40_stream_off,
      k_dump_av1_1_b10_00_quantizer_40_stream_data,
      k_dump_av1_1_b10_00_quantizer_40_pic,
      k_dump_av1_1_b10_00_quantizer_40_tile_count,
      (const uint8_t *)k_dump_av1_1_b10_00_quantizer_40_tiles,
      k_dump_av1_1_b10_00_quantizer_40_cdf_in,
      k_dump_av1_1_b10_00_quantizer_40_table,
      k_dump_av1_1_b10_00_quantizer_40_out_primary_ref,
      k_dump_av1_1_b10_00_quantizer_40_out_default_cdf,
      k_dump_av1_1_b10_00_quantizer_40_out_missing_refs,
      k_dump_av1_1_b10_00_quantizer_40_out_tile_count,
      k_dump_av1_1_b10_00_quantizer_40_out_tile_size_bytes,
      k_dump_av1_1_b10_00_quantizer_40_out_apply_grain,
   },
   {
      "av1-1-b10-23-film_grain-50", 11u, 14u, 1u,
      352u, 288u, 10u, 1u, 704u, 288u,
      14832u, 118784u, 24576u, 225280u, 304128u, 126720u, 190080u, 202752u,
      k_dump_av1_1_b10_23_film_grain_50_stream_gpu,
      k_dump_av1_1_b10_23_film_grain_50_dec_gpu,
      k_dump_av1_1_b10_23_film_grain_50_job_gpu,
      k_dump_av1_1_b10_23_film_grain_50_cdf_in_gpu,
      k_dump_av1_1_b10_23_film_grain_50_cdf_out_gpu,
      k_dump_av1_1_b10_23_film_grain_50_luma_gpu,
      k_dump_av1_1_b10_23_film_grain_50_chroma_gpu,
      k_dump_av1_1_b10_23_film_grain_50_mv_gpu,
      k_dump_av1_1_b10_23_film_grain_50_output_gpu,
      k_dump_av1_1_b10_23_film_grain_50_submit,
      k_dump_av1_1_b10_23_film_grain_50_surface,
      k_dump_av1_1_b10_23_film_grain_50_stream_bytes,
      k_dump_av1_1_b10_23_film_grain_50_stream_off,
      k_dump_av1_1_b10_23_film_grain_50_stream_data,
      k_dump_av1_1_b10_23_film_grain_50_pic,
      k_dump_av1_1_b10_23_film_grain_50_tile_count,
      (const uint8_t *)k_dump_av1_1_b10_23_film_grain_50_tiles,
      k_dump_av1_1_b10_23_film_grain_50_cdf_in,
      k_dump_av1_1_b10_23_film_grain_50_table,
      k_dump_av1_1_b10_23_film_grain_50_out_primary_ref,
      k_dump_av1_1_b10_23_film_grain_50_out_default_cdf,
      k_dump_av1_1_b10_23_film_grain_50_out_missing_refs,
      k_dump_av1_1_b10_23_film_grain_50_out_tile_count,
      k_dump_av1_1_b10_23_film_grain_50_out_tile_size_bytes,
      k_dump_av1_1_b10_23_film_grain_50_out_apply_grain,
   },
   {
      "av1-1-b8-16-intra_only-intrabc-extreme-dv", 2u, 2u, 1u,
      1920u, 1080u, 8u, 1u, 1920u, 1080u,
      170160u, 602112u, 24576u, 3543040u, 3110400u, 2073600u, 3110400u, 2073600u,
      k_dump_av1_1_b8_16_intra_only_intrabc_extreme_dv_stream_gpu,
      k_dump_av1_1_b8_16_intra_only_intrabc_extreme_dv_dec_gpu,
      k_dump_av1_1_b8_16_intra_only_intrabc_extreme_dv_job_gpu,
      k_dump_av1_1_b8_16_intra_only_intrabc_extreme_dv_cdf_in_gpu,
      k_dump_av1_1_b8_16_intra_only_intrabc_extreme_dv_cdf_out_gpu,
      k_dump_av1_1_b8_16_intra_only_intrabc_extreme_dv_luma_gpu,
      k_dump_av1_1_b8_16_intra_only_intrabc_extreme_dv_chroma_gpu,
      k_dump_av1_1_b8_16_intra_only_intrabc_extreme_dv_mv_gpu,
      k_dump_av1_1_b8_16_intra_only_intrabc_extreme_dv_output_gpu,
      k_dump_av1_1_b8_16_intra_only_intrabc_extreme_dv_submit,
      k_dump_av1_1_b8_16_intra_only_intrabc_extreme_dv_surface,
      k_dump_av1_1_b8_16_intra_only_intrabc_extreme_dv_stream_bytes,
      k_dump_av1_1_b8_16_intra_only_intrabc_extreme_dv_stream_off,
      k_dump_av1_1_b8_16_intra_only_intrabc_extreme_dv_stream_data,
      k_dump_av1_1_b8_16_intra_only_intrabc_extreme_dv_pic,
      k_dump_av1_1_b8_16_intra_only_intrabc_extreme_dv_tile_count,
      (const uint8_t *)k_dump_av1_1_b8_16_intra_only_intrabc_extreme_dv_tiles,
      k_dump_av1_1_b8_16_intra_only_intrabc_extreme_dv_cdf_in,
      k_dump_av1_1_b8_16_intra_only_intrabc_extreme_dv_table,
      k_dump_av1_1_b8_16_intra_only_intrabc_extreme_dv_out_primary_ref,
      k_dump_av1_1_b8_16_intra_only_intrabc_extreme_dv_out_default_cdf,
      k_dump_av1_1_b8_16_intra_only_intrabc_extreme_dv_out_missing_refs,
      k_dump_av1_1_b8_16_intra_only_intrabc_extreme_dv_out_tile_count,
      k_dump_av1_1_b8_16_intra_only_intrabc_extreme_dv_out_tile_size_bytes,
      k_dump_av1_1_b8_16_intra_only_intrabc_extreme_dv_out_apply_grain,
   },
};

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

/* 偏移 Reg 的值与期望相同；Iova 非 0 还要求带地址标志，为 0 要求不带。 */
static void
expect_reg (const char *Name, uint32_t Frame, const RKG_VID_SUB_PRIV *Table,
            uint32_t Reg, uint32_t Want, uint32_t Iova)
{
   const RKG_VID_REG_ENTRY *E = find_entry(Table, Reg);

   CHECK(E != NULL, "%s frame %u: reg 0x%03X is missing", Name, Frame, Reg);
   if (E == NULL)
      return;
   CHECK(E->Value == Want, "%s frame %u: reg 0x%03X = 0x%08X, expected 0x%08X",
         Name, Frame, Reg, E->Value, Want);
   CHECK(((E->Flags & RKG_VID_REG_F_IOVA) != 0u) == (Iova != 0u),
         "%s frame %u: reg 0x%03X address flag is %u, expected %u", Name, Frame,
         Reg, (unsigned)((E->Flags & RKG_VID_REG_F_IOVA) != 0u), Iova != 0u);
}

/*
 * 解码器级块的段偏移，66×66、8 位、tile 列 1 的手算（av1/reference.md 第 1.3 节）：
 * 高按 64 取整是 128，超块行数 2，条带数 3。
 *   DbData 128×12 = 1536（偏移 0）；DbCtrl 128×2×16/4 = 1024（偏移 4096）；
 *   Cdef 2×44×8×16/8 = 1408（偏移 8192）；Sr 2×(3040+1280) = 8704（偏移 12288）；
 *   Lr 3×1536 = 4608（偏移 24576）；GlobalModel 2048（偏移 32768）；
 *   TileInfo 2048（偏移 36864）；FilmGrain 14336（偏移 40960）；McSync 4096（偏移
 *   57344）；全 0 段图区与 mv 区同大（偏移 61440），按 4 KiB 取整后合计 69632，
 *   与段头的 dec_size 一致。
 */
#define VEC_DEC_DB_DATA   0x0000u
#define VEC_DEC_DB_CTRL   0x1000u
#define VEC_DEC_CDEF      0x2000u
#define VEC_DEC_SR        0x3000u
#define VEC_DEC_LR        0x6000u
#define VEC_DEC_GM        0x8000u
#define VEC_DEC_TILE_INFO 0x9000u
#define VEC_DEC_MC_SYNC   0xE000u

/*
 * 第一段第 0 帧（关键帧）的参数段与地址段的手算期望。输入（数据文件的 pic[0] 与段头）：
 * 66×66，8 位，profile 0，frame_type 0（KEY），show_frame 1，primary_ref 7，order_hint 0/7，
 * coding 0x0680876F（128×128 超块、CDEF、环路恢复、帧内边缘滤波、复合预测的四个开关、
 * 双滤波、tx_mode 2、帧内、无颗粒、无帧内块复制），qindex 161、差值全 0、量化矩阵级全
 * 0xFF，环路滤波四个基准级全 0、锐度 0、参考与模式调整启用，环路恢复 Y 为维纳、单位
 * log2 7，CDEF 阻尼 2、强度组数 1，插值滤波 0；tile 1×1、context_update_id 0；码流 340
 * 字节。当前表面 0：亮度 0x20018000、色度 0x20019900、mv 0x2001A580；七个参考的槽号
 * 0xFF（无效）。解码器级块 0x20001000，每作业块 0x20012000（CDF 输入 0x20012000、输出
 * 0x20015000），码流 0x20000000，后处理器输出 0x2004A000。
 *   - reg002 时钟门控 bit10：0x400。
 *   - reg003 解码方式 17（bit27～31）、输出不压缩（bit8）、写 mv（bit12）、两个亮度基准
 *     级都是 0 → 滤波关闭（bit14）：0x88005100。
 *   - reg004 参考帧数 0、高 9 个单位（bit6～18）、宽 9 个单位（bit19～31）：0x00480240。
 *   - reg005 帧头开关：错误恢复（bit2，关键帧）、整数 mv（bit3，帧内帧）、双滤波（bit7）、
 *     联合复合（bit8）、滤波帧内（bit9）、帧内边缘（bit10）、帧内帧间复合（bit12）、掩码
 *     复合（bit13）、CDEF（bit14）、显示本帧（bit16）：0x0001778C。
 *   - reg006 码流载荷长度 340：0x154。
 *   - reg007 CDEF 阻尼 2（bit3～4）、强度组数 1（bit5～6）：0x30。
 *   - reg008 位深差 0、基础量化指数 161（bit8～15）、帧内帧（bit16）、放大宽度 66
 *     （bit17～31）：0x0085A100。
 *   - reg009 三个投影组都没选中参考 → 类型 7（bit5～13），缩放分母 0、last_active_seg 0：
 *     0x00003FE0。
 *   - reg010 tile 转置（bit0）、tile 数 1×1（行 bit10～16、列 bit17～23）：0x00020401。
 *   - reg011 变换方式 SELECT → 4（bit27～29）、tile 大小字段 4 字节 → 3（bit30～31）、
 *     上下文更新的 tile 是 0（bit11）：0xE0000800。
 *   - reg012 最大块 7（128×128 超块，bit10～12）、最小块 3（bit13～15）、高补零 6
 *     （bit26～28）、宽补零 6（bit29～31）：0xD8007C00。
 *   - reg013 分段关闭、无损 0、三个差值 0：0。
 *   - reg018 环路恢复方式：Y 维纳（1）、U 与 V 不用（0）→ 0x04000000。
 *   - reg019 环路恢复单位：三个平面都写 2（8 位、log2 7 → 128 像素）→ 0xA8000000。
 *   - reg031、032 不允许 skip 模式 → 两个参考都写 1（LAST，bit26～29）：0x04000000。
 *   - reg047、048 量化矩阵级 0xFF 截成 15（bit27～30）：0x78000000。
 *   - reg049 量化矩阵级 V 15（bit14～17）、参考 6、7 的调整 -1（0x7F，bit0～13）：
 *     0x0003FFFF。
 *   - reg050、reg056 不写，整字为 0：MPP 的 HAL 对同一码流在这两个寄存器写 0
 *     （寄存器对照测试台 regoracle -mpp-dump 的读数），输入的序列最大宽高 66
 *     不进写表。
 *   - reg058 burst 16、总线宽 2：0x210；reg265 两个 64 的未完成事务阈值：0x01004000；
 *     reg266 错误隐藏 0；reg314 解码对齐 64：0x40。
 *   - reg318、319 超时：固定周期数 0xFFFFFFF，置覆盖位 bit31：0x8FFFFFFF（主线
 *     rockchip_vpu981_hw_av1_dec.c、MPP hal_av1d_vdpu.c）。
 * 地址段：
 *   - 当前帧的亮度、色度、mv 与总是标的十一组（全局运动、CDEF、超分辨率、环路恢复、
 *     tile 信息、码流、CDF 输出、CDF 输入、两块 MC 同步、去块数据、去块控制）都带地址
 *     标志；段图（81）与颗粒（95）本帧不用，写普通值 0；七个参考按帧内帧处理，填当前
 *     帧的三个地址、不标地址标志。
 *   - 后处理器输出的亮度 0x2004A000、色度 0x2004A000 + 5760 = 0x2004B680，都带地址标志。
 */
static void
check_key_frame (const SEG *S, const RKG_VID_SUB_PRIV *Out)
{
   uint32_t i;

   expect_reg(S->Name, 0u, Out, 0x008u, 0x00000400u, 0u);
   expect_reg(S->Name, 0u, Out, 0x00Cu, 0x88005100u, 0u);
   expect_reg(S->Name, 0u, Out, 0x010u, 0x00480240u, 0u);
   expect_reg(S->Name, 0u, Out, 0x014u, 0x0001778Cu, 0u);
   expect_reg(S->Name, 0u, Out, 0x018u, 0x00000154u, 0u);
   expect_reg(S->Name, 0u, Out, 0x01Cu, 0x00000030u, 0u);
   expect_reg(S->Name, 0u, Out, 0x020u, 0x0085A100u, 0u);
   expect_reg(S->Name, 0u, Out, 0x024u, 0x00003FE0u, 0u);
   expect_reg(S->Name, 0u, Out, 0x028u, 0x00020401u, 0u);
   expect_reg(S->Name, 0u, Out, 0x02Cu, 0xE0000800u, 0u);
   expect_reg(S->Name, 0u, Out, 0x030u, 0xD8007C00u, 0u);
   expect_reg(S->Name, 0u, Out, 0x034u, 0x00000000u, 0u);
   expect_reg(S->Name, 0u, Out, 0x048u, 0x04000000u, 0u);
   expect_reg(S->Name, 0u, Out, 0x04Cu, 0xA8000000u, 0u);
   expect_reg(S->Name, 0u, Out, 0x07Cu, 0x04000000u, 0u);
   expect_reg(S->Name, 0u, Out, 0x080u, 0x04000000u, 0u);
   expect_reg(S->Name, 0u, Out, 0x0BCu, 0x78000000u, 0u);
   expect_reg(S->Name, 0u, Out, 0x0C0u, 0x78000000u, 0u);
   expect_reg(S->Name, 0u, Out, 0x0C4u, 0x0003FFFFu, 0u);
   expect_reg(S->Name, 0u, Out, 0x0C8u, 0x00000000u, 0u);
   expect_reg(S->Name, 0u, Out, 0x0E0u, 0x00000000u, 0u);
   expect_reg(S->Name, 0u, Out, 0x0E8u, 0x00000210u, 0u);
   expect_reg(S->Name, 0u, Out, 0x0ECu, 0x00200000u, 0u);
   expect_reg(S->Name, 0u, Out, 0x0F0u, 0x00000000u, 0u);
   expect_reg(S->Name, 0u, Out, 0x424u, 0x01004000u, 0u);
   expect_reg(S->Name, 0u, Out, 0x428u, 0x00000000u, 0u);
   expect_reg(S->Name, 0u, Out, 0x4E8u, 0x00000040u, 0u);
   expect_reg(S->Name, 0u, Out, 0x4F8u, 0x8FFFFFFFu, 0u);
   expect_reg(S->Name, 0u, Out, 0x4FCu, 0x8FFFFFFFu, 0u);

   expect_reg(S->Name, 0u, Out, 0x104u, S->LumaGpu[0], 1u);
   expect_reg(S->Name, 0u, Out, 0x14Cu, S->DecGpu + VEC_DEC_GM, 1u);
   expect_reg(S->Name, 0u, Out, 0x154u, S->DecGpu + VEC_DEC_CDEF, 1u);
   expect_reg(S->Name, 0u, Out, 0x164u, S->DecGpu + VEC_DEC_SR, 1u);
   expect_reg(S->Name, 0u, Out, 0x16Cu, S->DecGpu + VEC_DEC_LR, 1u);
   expect_reg(S->Name, 0u, Out, 0x18Cu, S->ChromaGpu[0], 1u);
   expect_reg(S->Name, 0u, Out, 0x214u, S->MvGpu[0], 1u);
   expect_reg(S->Name, 0u, Out, 0x29Cu, S->DecGpu + VEC_DEC_TILE_INFO, 1u);
   expect_reg(S->Name, 0u, Out, 0x2A4u, S->StreamGpu, 1u);
   expect_reg(S->Name, 0u, Out, 0x2ACu, S->CdfOutGpu, 1u);
   expect_reg(S->Name, 0u, Out, 0x2B4u, S->CdfInGpu, 1u);
   expect_reg(S->Name, 0u, Out, 0x2BCu, S->DecGpu + VEC_DEC_MC_SYNC, 1u);
   expect_reg(S->Name, 0u, Out, 0x2C4u, S->DecGpu + VEC_DEC_MC_SYNC, 1u);
   expect_reg(S->Name, 0u, Out, 0x2CCu, S->DecGpu + VEC_DEC_DB_DATA, 1u);
   expect_reg(S->Name, 0u, Out, 0x2DCu, S->DecGpu + VEC_DEC_DB_CTRL, 1u);
   expect_reg(S->Name, 0u, Out, 0x518u, S->OutputGpu[0], 1u);
   expect_reg(S->Name, 0u, Out, 0x520u, S->OutputGpu[0] + S->PpChromaOffset, 1u);

   expect_reg(S->Name, 0u, Out, 0x144u, 0u, 0u);
   expect_reg(S->Name, 0u, Out, 0x15Cu, 0u, 0u);
   expect_reg(S->Name, 0u, Out, 0x174u, 0u, 0u);
   expect_reg(S->Name, 0u, Out, 0x17Cu, 0u, 0u);
   expect_reg(S->Name, 0u, Out, 0x184u, 0u, 0u);
   expect_reg(S->Name, 0u, Out, 0x1CCu, 0u, 0u);
   expect_reg(S->Name, 0u, Out, 0x1D4u, 0u, 0u);

   for (i = 0u; i < VCODEC_AV1_REFS_PER_FRAME; i++) {
      expect_reg(S->Name, 0u, Out, 0x10Cu + 8u * i, S->LumaGpu[0], 0u);
      expect_reg(S->Name, 0u, Out, 0x194u + 8u * i, S->ChromaGpu[0], 0u);
      expect_reg(S->Name, 0u, Out, 0x21Cu + 8u * i, S->MvGpu[0], 0u);
   }
}

/*
 * 第一段第 1 帧（第一个帧间帧）的手算期望。输入（pic[1] 与段头）：66×66，8 位，
 * frame_type 1（INTER），show_frame 1，primary_ref 7（用默认 CDF），order_hint 1/7，
 * coding 0x0780E67F（在关键帧的开关上多出时间运动矢量、可切换运动方式、翘曲运动与
 * 高精度运动矢量，整数 mv 为 0），qindex 161，环路滤波基准级 4/5/0/4，环路恢复三个
 * 平面都不用、单位 log2 8，CDEF 阻尼 2、强度组数 0，插值滤波 4；码流 19 字节。当前表面
 * 1：亮度 0x2001D000、色度 0x2001E900、mv 0x2001F580；七个参考的槽号 0～6，都映射到
 * 纹理号 0（表面 0 已提交且尺寸相同，全部可用）。
 *   - reg003 两个亮度基准级不为 0 → 滤波不关闭：0x88001100。
 *   - reg004 参考帧数 1（七个槽都映射到同一个纹理号 0，同一帧缓冲只计一次）：
 *     0x00480241。
 *   - reg005 双滤波、联合复合、滤波帧内、帧内边缘、时间运动矢量（bit11）、帧内帧间
 *     复合、掩码复合、CDEF、可切换运动方式（bit15）、显示本帧、翘曲运动（bit18），
 *     另加参考缩放的开关（bit0，用到参考的帧恒为 1）：0x0005FF81。错误恢复（bit2）
 *     为 0：这一帧 primary_ref 为 7，但 use_ref_frame_mvs 为 1，规范 5.9.2 在错误
 *     恢复帧里令 use_ref_frame_mvs = 0，所以它不是错误恢复帧。
 *   - reg006 码流长度 19：0x13；reg007 阻尼 2、强度组数 0：0x10。
 *   - reg008 帧间帧 → 帧内位为 0：0x0084A100。
 *   - reg011 变换方式 4、tile 大小字段 3、上下文更新、插值滤波 4（bit8～10）、高精度
 *     mv（bit7）：0xE0000C80。
 *   - reg018 三个平面都不用环路恢复：0；reg019 单位 log2 8 → 256 像素 → 3，三个平面：
 *     0xFC000000。
 *   - reg059 参考 0 的调整 1（bit21～27），四个参考的符号位都是 0（参考都在当前帧之前）：
 *     0x00200000。
 * 地址段：
 *   - 当前帧的三个地址换成本帧表面 1，七个参考的亮度、色度、mv 都填表面 0 的三个地址，
 *     带地址标志（帧间帧的七个参考硬件会读，缺失的参考也标）；其余同上。
 *   - 后处理器输出换成表面 1：0x2004D000 与 0x2004D000 + 5760 = 0x2004E680。
 */
static void
check_inter_frame (const SEG *S, const RKG_VID_SUB_PRIV *Out)
{
   uint32_t i;

   expect_reg(S->Name, 1u, Out, 0x008u, 0x00000400u, 0u);
   expect_reg(S->Name, 1u, Out, 0x00Cu, 0x88001100u, 0u);
   expect_reg(S->Name, 1u, Out, 0x010u, 0x00480241u, 0u);
   expect_reg(S->Name, 1u, Out, 0x014u, 0x0005FF81u, 0u);
   expect_reg(S->Name, 1u, Out, 0x018u, 0x00000013u, 0u);
   expect_reg(S->Name, 1u, Out, 0x01Cu, 0x00000010u, 0u);
   expect_reg(S->Name, 1u, Out, 0x020u, 0x0084A100u, 0u);
   expect_reg(S->Name, 1u, Out, 0x024u, 0x00003FE0u, 0u);
   expect_reg(S->Name, 1u, Out, 0x028u, 0x00020401u, 0u);
   expect_reg(S->Name, 1u, Out, 0x02Cu, 0xE0000C80u, 0u);
   expect_reg(S->Name, 1u, Out, 0x030u, 0xD8007C00u, 0u);
   expect_reg(S->Name, 1u, Out, 0x034u, 0x00000000u, 0u);
   expect_reg(S->Name, 1u, Out, 0x048u, 0x00000000u, 0u);
   expect_reg(S->Name, 1u, Out, 0x04Cu, 0xFC000000u, 0u);
   expect_reg(S->Name, 1u, Out, 0x07Cu, 0x04000000u, 0u);
   expect_reg(S->Name, 1u, Out, 0x080u, 0x04000000u, 0u);
   expect_reg(S->Name, 1u, Out, 0x0BCu, 0x78000000u, 0u);
   expect_reg(S->Name, 1u, Out, 0x0C0u, 0x78000000u, 0u);
   expect_reg(S->Name, 1u, Out, 0x0C4u, 0x0003FFFFu, 0u);
   expect_reg(S->Name, 1u, Out, 0x0C8u, 0x00000000u, 0u);
   expect_reg(S->Name, 1u, Out, 0x0E0u, 0x00000000u, 0u);
   expect_reg(S->Name, 1u, Out, 0x0E8u, 0x00000210u, 0u);
   expect_reg(S->Name, 1u, Out, 0x0ECu, 0x00200000u, 0u);
   expect_reg(S->Name, 1u, Out, 0x0F0u, 0x00000000u, 0u);
   expect_reg(S->Name, 1u, Out, 0x424u, 0x01004000u, 0u);
   expect_reg(S->Name, 1u, Out, 0x428u, 0x00000000u, 0u);
   expect_reg(S->Name, 1u, Out, 0x4E8u, 0x00000040u, 0u);
   expect_reg(S->Name, 1u, Out, 0x4F8u, 0x8FFFFFFFu, 0u);
   expect_reg(S->Name, 1u, Out, 0x4FCu, 0x8FFFFFFFu, 0u);

   expect_reg(S->Name, 1u, Out, 0x104u, S->LumaGpu[1], 1u);
   expect_reg(S->Name, 1u, Out, 0x14Cu, S->DecGpu + VEC_DEC_GM, 1u);
   expect_reg(S->Name, 1u, Out, 0x154u, S->DecGpu + VEC_DEC_CDEF, 1u);
   expect_reg(S->Name, 1u, Out, 0x164u, S->DecGpu + VEC_DEC_SR, 1u);
   expect_reg(S->Name, 1u, Out, 0x16Cu, S->DecGpu + VEC_DEC_LR, 1u);
   expect_reg(S->Name, 1u, Out, 0x18Cu, S->ChromaGpu[1], 1u);
   expect_reg(S->Name, 1u, Out, 0x214u, S->MvGpu[1], 1u);
   expect_reg(S->Name, 1u, Out, 0x29Cu, S->DecGpu + VEC_DEC_TILE_INFO, 1u);
   expect_reg(S->Name, 1u, Out, 0x2A4u, S->StreamGpu, 1u);
   expect_reg(S->Name, 1u, Out, 0x2ACu, S->CdfOutGpu, 1u);
   expect_reg(S->Name, 1u, Out, 0x2B4u, S->CdfInGpu, 1u);
   expect_reg(S->Name, 1u, Out, 0x2BCu, S->DecGpu + VEC_DEC_MC_SYNC, 1u);
   expect_reg(S->Name, 1u, Out, 0x2C4u, S->DecGpu + VEC_DEC_MC_SYNC, 1u);
   expect_reg(S->Name, 1u, Out, 0x2CCu, S->DecGpu + VEC_DEC_DB_DATA, 1u);
   expect_reg(S->Name, 1u, Out, 0x2DCu, S->DecGpu + VEC_DEC_DB_CTRL, 1u);
   expect_reg(S->Name, 1u, Out, 0x518u, S->OutputGpu[1], 1u);
   expect_reg(S->Name, 1u, Out, 0x520u, S->OutputGpu[1] + S->PpChromaOffset, 1u);

   expect_reg(S->Name, 1u, Out, 0x144u, 0u, 0u);
   expect_reg(S->Name, 1u, Out, 0x15Cu, 0u, 0u);
   expect_reg(S->Name, 1u, Out, 0x174u, 0u, 0u);
   expect_reg(S->Name, 1u, Out, 0x17Cu, 0u, 0u);
   expect_reg(S->Name, 1u, Out, 0x184u, 0u, 0u);
   expect_reg(S->Name, 1u, Out, 0x1CCu, 0u, 0u);
   expect_reg(S->Name, 1u, Out, 0x1D4u, 0u, 0u);

   for (i = 0u; i < VCODEC_AV1_REFS_PER_FRAME; i++) {
      expect_reg(S->Name, 1u, Out, 0x10Cu + 8u * i, S->LumaGpu[0], 1u);
      expect_reg(S->Name, 1u, Out, 0x194u + 8u * i, S->ChromaGpu[0], 1u);
      expect_reg(S->Name, 1u, Out, 0x21Cu + 8u * i, S->MvGpu[0], 1u);
   }
}

/* CDF 源：primary_ref_frame 为 7 或 primary ref 的表面无效时为空（用默认表），否则是
 * 那一帧表面的 CDF 副本。与 vdecprobe -dump -c 的取法相同。 */
static const uint8_t *
cdf_source (const DXVA_PicParams_AV1 *Pp, const VCODEC_AV1_SURFACE *Surfaces)
{
   uint32_t Slot;
   uint32_t Tex;

   if (Pp->primary_ref_frame == VCODEC_AV1_PRIMARY_REF_NONE)
      return NULL;
   if (Pp->primary_ref_frame >= VCODEC_AV1_REFS_PER_FRAME)
      return NULL;
   Slot = (uint32_t)Pp->frame_refs[Pp->primary_ref_frame].Index;
   if (Slot >= VCODEC_AV1_NUM_REF_FRAMES)
      return NULL;
   Tex = (uint32_t)Pp->RefFrameMapTextureIndex[Slot];
   if (Tex >= VEC_SURFACE_POOL)
      return NULL;
   if (Surfaces[Tex].Valid == 0u)
      return NULL;
   return Surfaces[Tex].Cdf;
}

/* 一帧：按数组重建输入，先组装 CDF 输入表再调库，逐字节核对 CDF 输入表、写表与出参；
 * 之后按 finish 的规则写回本帧表面的 CDF 副本。FieldCheck 非 0 时对第 0、1 帧另做逐
 * 字段核对。 */
static void
check_frame (const SEG *S, const VCODEC_AV1_LAYOUT *DecoderLayout,
             uint32_t Frame, uint32_t FieldCheck, uint8_t *Stream,
             uint8_t *Dec, uint8_t *Job, VCODEC_AV1_SURFACE *Surfaces)
{
   DXVA_PicParams_AV1  Pic;
   DXVA_Tile_AV1       Tiles[VCODEC_AV1_MAX_TILES];
   VCODEC_AV1_BUILD_IN In;
   VCODEC_AV1_BUILD_OUT Out;
   VCODEC_AV1_FRAME    Derived;
   VCODEC_LAYOUT_ERROR Err;
   VCODEC_AV1_ERROR    BErr;
   RKG_VID_SUB_PRIV    Table;
   const uint8_t      *SrcCdf;
   uint8_t            *CdfIn = Job + (S->CdfInGpu - S->JobGpu);
   uint8_t            *CdfOut = Job + (S->CdfOutGpu - S->JobGpu);
   uint32_t            Curr;
   uint32_t            Bytes;
   uint32_t            Count;
   uint32_t            Ret;
   uint32_t            i;

   memcpy(&Pic, S->Pic[Frame], sizeof(Pic));
   Bytes = S->StreamBytes[Frame];
   Count = S->TileCounts[Frame];
   CHECK(Count >= 1u && Count <= S->MaxTiles && Count <= VCODEC_AV1_MAX_TILES,
         "%s frame %u: tile count %u, the data file holds %u", S->Name, Frame,
         Count, S->MaxTiles);
   if (Count < 1u || Count > S->MaxTiles || Count > VCODEC_AV1_MAX_TILES)
      return;
   memcpy(Tiles, S->Tiles + ((size_t)Frame * S->MaxTiles) * sizeof(Tiles[0]),
          (size_t)Count * sizeof(Tiles[0]));
   CHECK(S->StreamOff[Frame + 1u] - S->StreamOff[Frame] == Bytes,
         "%s frame %u: the stream bytes are %u long, expected %u", S->Name,
         Frame, S->StreamOff[Frame + 1u] - S->StreamOff[Frame], Bytes);

   /* tile 表覆盖整个码流：首 tile 从 0 起、各 tile 首尾相接。 */
   CHECK(Tiles[0].DataOffset == 0u, "%s frame %u: the first tile starts at %u",
         S->Name, Frame, Tiles[0].DataOffset);
   for (i = 0u; i + 1u < Count; i++)
      CHECK(Tiles[i + 1u].DataOffset == Tiles[i].DataOffset + Tiles[i].DataSize,
            "%s frame %u: tile %u ends at %u, tile %u starts at %u", S->Name,
            Frame, i, Tiles[i].DataOffset + Tiles[i].DataSize, i + 1u,
            Tiles[i + 1u].DataOffset);
   CHECK(Tiles[Count - 1u].DataOffset + Tiles[Count - 1u].DataSize == Bytes,
         "%s frame %u: the tile table ends at %u, the stream is %u long", S->Name,
         Frame, Tiles[Count - 1u].DataOffset + Tiles[Count - 1u].DataSize, Bytes);

   memset(Stream, 0, S->StreamSize);
   memcpy(Stream, S->StreamData + S->StreamOff[Frame], Bytes);
   memset(Dec, 0, (size_t)DecoderLayout->Dec.Size);
   memset(Job, 0, S->JobSize);

   Curr = Pic.CurrPicTextureIndex;
   CHECK(Curr < VEC_SURFACE_POOL, "%s frame %u: current texture %u, the pool holds %u",
         S->Name, Frame, Curr, VEC_SURFACE_POOL);
   if (Curr >= VEC_SURFACE_POOL)
      return;

   SrcCdf = cdf_source(&Pic, Surfaces);
   vcodec_av1_cdf_prepare(&Pic, SrcCdf, CdfIn);
   CHECK(memcmp(CdfIn, S->CdfIn[Frame], VCODEC_AV1_CDF_TABLE_SIZE) == 0,
         "%s frame %u: the CDF input table differs from the dump", S->Name, Frame);

   memset(&In, 0, sizeof(In));
   memset(&Out, 0, sizeof(Out));
   memset(&Err, 0, sizeof(Err));
   memset(&BErr, 0, sizeof(BErr));
   In.Pp = &Pic;
   In.Tiles = Tiles;
   In.TileCount = Count;
   In.StreamGpu = S->StreamGpu;
   In.StreamCpu = Stream;
   In.StreamLength = Bytes;
   In.StreamCapacity = S->StreamSize;
   In.Surfaces = Surfaces;
   In.OutputAddr = S->OutputGpu[Pic.CurrPicTextureIndex];
   In.OutputStride = S->Stride;
   In.OutputHeightAligned = S->HeightAligned;
   In.OutputFormat = (S->BitDepth == VCODEC_AV1_BIT_DEPTH_10) ? VCODEC_AV1_PP_FORMAT_P010
                                                             : VCODEC_AV1_PP_FORMAT_NV12;
   In.DecGpu = S->DecGpu;
   In.DecCpu = Dec;
   In.CdfInGpu = S->CdfInGpu;
   In.CdfOutGpu = S->CdfOutGpu;
   In.Priv = &Table;
   In.ResvStart = VEC_RESV_START;
   In.ResvSize = VEC_RESV_SIZE;
   In.TimeoutThreshold = 0u;
   In.DecoderLayout = DecoderLayout;

   Ret = vcodec_av1_build_ex(&In, &Out, &BErr);
   CHECK(Ret == VCODEC_AV1_BUILD_OK, "%s frame %u: build refused %s = %u (%s)",
         S->Name, Frame, BErr.Field != NULL ? BErr.Field : "?", BErr.Value,
         vcodec_av1_build_reason_name(Ret));
   if (Ret != VCODEC_AV1_BUILD_OK)
      return;
   CHECK(memcmp(&Table, S->Table[Frame], RKG_VID_SUB_PRIV_SIZE) == 0,
         "%s frame %u: the write table differs from the dump", S->Name, Frame);
   CHECK(Out.PrimaryRefTexture == S->OutPrimaryRef[Frame] &&
         Out.DefaultCdf == S->OutDefaultCdf[Frame] &&
         Out.MissingRefs == S->OutMissingRefs[Frame] &&
         Out.TileCount == S->OutTileCount[Frame] &&
         Out.TileSizeBytes == S->OutTileSizeBytes[Frame] &&
         Out.ApplyGrain == S->OutApplyGrain[Frame],
         "%s frame %u: out primary=%u default=%u missing=0x%X tiles=%u size=%u grain=%u",
         S->Name, Frame, Out.PrimaryRefTexture, Out.DefaultCdf, Out.MissingRefs,
         Out.TileCount, Out.TileSizeBytes, Out.ApplyGrain);

   if (FieldCheck != 0u) {
      if (Frame == 0u)
         check_key_frame(S, &Table);
      else if (Frame == 1u)
         check_inter_frame(S, &Table);
   }

   /* 这里不解码：CDF 输出表按输入表原样填（相当于硬件没有更新 CDF），再按 finish 的
    * 规则写回本帧表面的副本。帧间帧因此拿到 primary ref 那一帧的副本，与 dump 相同。 */
   memcpy(CdfOut, CdfIn, VCODEC_AV1_CDF_TABLE_SIZE);
   vcodec_av1_cdf_finish(&Pic, SrcCdf, CdfOut, Surfaces[Curr].Cdf);
   memset(&Derived, 0, sizeof(Derived));
   Ret = vcodec_av1_state_derive(&Pic, Surfaces, &Derived, &Err);
   CHECK(Ret == VCODEC_AV1_STATE_OK, "%s frame %u: state derive refused %s = %u",
         S->Name, Frame, Err.Field != NULL ? Err.Field : "?", Err.Value);
   if (Ret != VCODEC_AV1_STATE_OK)
      return;
   vcodec_av1_surface_commit(&Pic, Surfaces, &Derived, Surfaces[Curr].LumaAddr,
                             Surfaces[Curr].ChromaAddr, Surfaces[Curr].MvAddr,
                             Surfaces[Curr].Cdf);
}

/* 一段：表面表与 CDF 副本按段的常量准备，按 submit 数组逐帧重建并提交（show_existing
 * 的项不提交）。FieldCheck 非 0 时对该段第 0、1 帧另做逐字段核对（只有第一段传 1）。 */
static void
check_segment (const SEG *S, uint32_t FieldCheck)
{
   VCODEC_AV1_SURFACE Surfaces[VCODEC_AV1_SURFACE_COUNT];
   uint8_t           *CdfBase[VEC_SURFACE_POOL];
   uint8_t           *Stream;
   uint8_t           *Dec;
   uint8_t           *Job;
   VCODEC_AV1_LAYOUT  DecoderLayout;
   VCODEC_LAYOUT_ERROR Err;
   uint32_t           Frame = 0u;
   uint32_t           Ret;
   uint32_t           i;

   CHECK(S->StreamOff[0] == 0u, "%s: the first stream offset is not 0", S->Name);
   CHECK(S->DecSize >= 4096u && S->JobSize >= 24576u, "%s: blocks %u/%u",
         S->Name, S->DecSize, S->JobSize);
   CHECK(S->CdfOutGpu - S->JobGpu == 12288u, "%s: the CDF output table is at +%u",
         S->Name, S->CdfOutGpu - S->JobGpu);
   CHECK(S->Frames >= 1u && S->Items >= S->Frames, "%s: %u frame(s) in %u item(s)",
         S->Name, S->Frames, S->Items);

   /* 解码器级布局与 vdecprobe 建解码缓冲时相同：按这一段的最大尺寸、位深、tile
    * 列数与最长一帧算；解码器级块按它的大小分配。 */
   memset(&DecoderLayout, 0, sizeof(DecoderLayout));
   memset(&Err, 0, sizeof(Err));
   Ret = vcodec_av1_layout(S->Width, S->Height, S->BitDepth, S->TileCols,
                           (S->BitDepth == VCODEC_AV1_BIT_DEPTH_10)
                              ? VCODEC_AV1_PP_FORMAT_P010
                              : VCODEC_AV1_PP_FORMAT_NV12,
                           S->Stride, S->HeightAligned, S->StreamSize,
                           &DecoderLayout, &Err);
   CHECK(Ret == VCODEC_AV1_LAYOUT_OK, "%s: decoder layout refused %s = %u",
         S->Name, Err.Field != NULL ? Err.Field : "?", Err.Value);
   if (Ret != VCODEC_AV1_LAYOUT_OK)
      return;

   Stream = (uint8_t *)calloc(1u, S->StreamSize);
   Dec = (uint8_t *)calloc(1u, (size_t)DecoderLayout.Dec.Size);
   Job = (uint8_t *)calloc(1u, S->JobSize);
   CHECK(Stream != NULL && Dec != NULL && Job != NULL, "%s: calloc failed", S->Name);
   if (Stream == NULL || Dec == NULL || Job == NULL) {
      free(Stream);
      free(Dec);
      free(Job);
      return;
   }

   /* 表面表与 dump 相同：十项都有三个地址与一份 CDF 副本，初始都没有提交过。 */
   memset(Surfaces, 0, sizeof(Surfaces));
   memset(CdfBase, 0, sizeof(CdfBase));
   for (i = 0u; i < VEC_SURFACE_POOL; i++) {
      CdfBase[i] = (uint8_t *)malloc((size_t)VCODEC_AV1_CDF_COPY_SIZE + 63u);
      CHECK(CdfBase[i] != NULL, "%s: malloc failed for CDF copy %u", S->Name, i);
      if (CdfBase[i] == NULL)
         break;
      Surfaces[i].Cdf = (uint8_t *)(((uintptr_t)CdfBase[i] + 63u) & ~(uintptr_t)63u);
      memset(Surfaces[i].Cdf, 0, VCODEC_AV1_CDF_COPY_SIZE);
      Surfaces[i].LumaAddr = S->LumaGpu[i];
      Surfaces[i].ChromaAddr = S->ChromaGpu[i];
      Surfaces[i].MvAddr = S->MvGpu[i];
      Surfaces[i].Valid = 0u;
   }

   if (i == VEC_SURFACE_POOL) {
      for (i = 0u; i < S->Items; i++) {
         const DXVA_PicParams_AV1 *Pp;

         if (S->Submit[i] == 0u)
            continue;
         CHECK(Frame < S->Frames, "%s: item %u is past the %u submitted frame(s)",
               S->Name, i, S->Frames);
         if (Frame >= S->Frames)
            break;
         Pp = (const DXVA_PicParams_AV1 *)S->Pic[Frame];
         CHECK(S->Surface[i] == (uint32_t)Pp->CurrPicTextureIndex,
               "%s item %u: surface %u, the picture says %u", S->Name, i,
               S->Surface[i], (unsigned)Pp->CurrPicTextureIndex);
         check_frame(S, &DecoderLayout, Frame, FieldCheck, Stream, Dec, Job,
                     Surfaces);
         Frame++;
      }
   }
   CHECK(Frame == S->Frames, "%s: %u submitted frame(s), the data file holds %u",
         S->Name, Frame, S->Frames);

   for (i = 0u; i < VEC_SURFACE_POOL; i++)
      free(CdfBase[i]);
   free(Stream);
   free(Dec);
   free(Job);
}

static void
test_vectors (void)
{
   uint32_t s;
   uint32_t Frames = 0u;
   uint32_t Items = 0u;

   for (s = 0u; s < (sizeof(Segments) / sizeof(Segments[0])); s++) {
      check_segment(&Segments[s], (s == 0u) ? 1u : 0u);
      Frames += Segments[s].Frames;
      Items += Segments[s].Items;
   }
   printf("vectors: %u segments, %u frames, %u items\n",
          (unsigned)(sizeof(Segments) / sizeof(Segments[0])), Frames, Items);
}

/*
 * 胶片颗粒的真实输入：av1-1-b8-23-film_grain-50 第 0 帧（开发板上实际提交的一帧）的 DXVA，
 * 经 vcodec_av1_fg_blocks 生成的颗粒块与按规范 7.18.3.3 独立重算的值逐项相同。
 * 这一帧：种子 7391、lag 3、ar_coeff_shift 7、grain_scale_shift 0、7/5/6 个 scaling 点。
 * DXVA 的 AR 系数是加 128 之后的原值：亮度第 0 项系数 -2 填 126、Cb 第 23 项 +95 填 223。
 * 参照值的取法：亮度块取 73 × 82 整块的 [9 + y][9 + x]，色度取 38 × 44 整块的
 * [6 + y][6 + x]，与库输出的 64 × 64、32 × 32 块同一位置。按有符号系数填 DXVA 时，
 * 库多减一次 128，这几项都不相同。
 */
static void
test_grain_board (void)
{
   static const int16_t LumaRow0[8] = { 51, -42, -42, 22, 83, 44, 11, -13 };
   static const int16_t LumaRow32[8] = { -86, 32, 5, -64, -4, -15, -36, 19 };
   static const int16_t LumaRow63[8] = { 34, 37, -53, -53, 66, 71, 59, 37 };
   static const int16_t CbRow0[4] = { -16, 2, 27, -26 };
   static const int16_t CbRow31[4] = { -67, -28, 46, 34 };
   static const int16_t CrRow0[4] = { -26, 72, -22, 1 };
   static const int16_t CrRow31[4] = { 36, 67, 39, 19 };
   static VCODEC_AV1_FG_BLOCKS Blocks;
   DXVA_PicParams_AV1  Pic;
   VCODEC_LAYOUT_ERROR Err;
   uint32_t Ret, i;

   memcpy(&Pic, k_dump_av1_1_b8_23_film_grain_50_pic[0], sizeof(Pic));
   CHECK(Pic.film_grain.apply_grain == 1u && Pic.film_grain.grain_seed == 7391u &&
         Pic.film_grain.ar_coeff_lag == 3u,
         "film grain frame 0: apply %u seed %u lag %u", Pic.film_grain.apply_grain,
         Pic.film_grain.grain_seed, Pic.film_grain.ar_coeff_lag);
   CHECK(Pic.film_grain.ar_coeffs_y[0] == 126u && Pic.film_grain.ar_coeffs_cb[23] == 223u &&
         Pic.film_grain.ar_coeffs_cr[23] == 208u,
         "film grain frame 0: ar y0 %u cb23 %u cr23 %u (want the +128 values 126, 223, 208)",
         Pic.film_grain.ar_coeffs_y[0], Pic.film_grain.ar_coeffs_cb[23],
         Pic.film_grain.ar_coeffs_cr[23]);

   Ret = vcodec_av1_fg_blocks(&Pic, &Blocks, &Err);
   CHECK(Ret == VCODEC_AV1_FG_OK, "film grain frame 0: blocks refused %s = %u",
         Err.Field ? Err.Field : "?", Err.Value);
   for (i = 0u; i < 8u; i++) {
      CHECK(Blocks.Luma[0][i] == LumaRow0[i], "film grain luma[0][%u] = %d, expected %d",
            i, Blocks.Luma[0][i], LumaRow0[i]);
      CHECK(Blocks.Luma[32][i] == LumaRow32[i], "film grain luma[32][%u] = %d, expected %d",
            i, Blocks.Luma[32][i], LumaRow32[i]);
      CHECK(Blocks.Luma[63][56u + i] == LumaRow63[i],
            "film grain luma[63][%u] = %d, expected %d", 56u + i, Blocks.Luma[63][56u + i],
            LumaRow63[i]);
   }
   for (i = 0u; i < 4u; i++) {
      CHECK(Blocks.Cb[0][i] == CbRow0[i], "film grain cb[0][%u] = %d, expected %d", i,
            Blocks.Cb[0][i], CbRow0[i]);
      CHECK(Blocks.Cb[31][28u + i] == CbRow31[i], "film grain cb[31][%u] = %d, expected %d",
            28u + i, Blocks.Cb[31][28u + i], CbRow31[i]);
      CHECK(Blocks.Cr[0][i] == CrRow0[i], "film grain cr[0][%u] = %d, expected %d", i,
            Blocks.Cr[0][i], CrRow0[i]);
      CHECK(Blocks.Cr[31][28u + i] == CrRow31[i], "film grain cr[31][%u] = %d, expected %d",
            28u + i, Blocks.Cr[31][28u + i], CrRow31[i]);
   }
}

int
main (void)
{
   test_vectors();
   test_grain_board();

   if (failures) {
      printf("vcodec_av1_vectors: %d failure(s)\n", failures);
      return 1;
   }
   printf("vcodec_av1_vectors: all passed\n");
   return 0;
}
