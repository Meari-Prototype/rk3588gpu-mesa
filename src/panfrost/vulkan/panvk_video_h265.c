/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-DEC

/*
 * panvk_video_h265.c --
 *     H.265（HEVC）解码参数的换算：Vulkan 的 StdVideo 结构与 DPB 槽表 → DXVA 的
 *     DXVA_PicParams_HEVC、DXVA_Qmatrix_HEVC、DXVA_Slice_HEVC_Short。
 *
 *     公共层（src/rockchip/vcore 的 VideoCoreDecEndFrame）与寄存器库
 *     （vcodec_hevc.h）只收 DXVA 结构，因此换算在录制时做完：
 *     panvk_video_cmd.c 的 vkCmdDecodeVideoKHR 按 pNext 链上的格式结构选到本文件的
 *     panvk_video_h265_record_translate，后者取会话参数、推出缩放表、把换算结果
 *     按 panvk_video_dec.h 的四段算式放进命令记录。
 *
 *     换算本身是纯函数 panvk_video_h265_translate：只读 StdVideo 结构与槽表，
 *     不碰会话、命令缓冲与内核，单测直接传入 vcodec_hevc_vectors_data.h 的真实帧与
 *     vdecprobe_hevc_vectors.h 的同一批真实帧。
 *
 *     字段来源以 FFmpeg 的同一解析器两侧为准：
 *       · StdVideo 一侧：vulkan_hevc.c 的 vk_hevc_start_frame（图像信息与参考）、
 *         set_sps（SPS 的每个成员）、set_pps（PPS 的每个成员）；
 *       · DXVA 一侧：dxva2_hevc.c 的 ff_dxva2_hevc_fill_picture_parameters（图像
 *         参数）、ff_dxva2_hevc_fill_scaling_lists（量化矩阵）；
 *       · 位域的定义在 SDK 头的 um\dxva.h（DXVA_PicParams_HEVC 的两个无名字段
 *         wFormatAndSequenceInfoFlags、dwCodingParamToolFlags、
 *         dwCodingSettingPicturePropertyFlags 与 DXVA_PicEntry_HEVC）；
 *         StdVideo 一侧的定义在 include\vk_video\vulkan_video_codec_h265std.h。
 *       · 两处对同一语法元素的写法不同时以 H.265 规范的定义为准，差异逐项写在
 *         panvk_video_h265_translate 的注释里。
 *
 *     像素尺寸的两个字段是本文件最容易抄错的一对：DXVA 的 PicWidthInMinCbsY 与
 *     PicHeightInMinCbsY 的单位是最小编码块（MinCbSizeY），既不是像素数，也不是
 *     CTB 数。寄存器库 vcodec_hevc.c 的 picture_geometry 把它们乘回
 *     1 << (log2_min_luma_coding_block_size_minus3 + 3) 才得到像素宽高，
 *     vcodec_hevc_pps.c 的 sps_width/sps_height 同样按 MinCb 个数左移。因此换算
 *     必须写 pic_width_in_luma_samples >> (log2_min_luma_coding_block_size_minus3 + 3)，
 *     不能直接抄像素数；真实向量 hevc-main-320x240 的编码尺寸是 320×256、MinCb 是
 *     8，这两个字段因此是 40 与 32（不是 320、256，也不是 CTB 32 的 10 与 8）。
 *
 *     限制：本实现只报 H.265 的 Main（8 位）与 Main 10（10 位）两个 4:2:0 profile，
 *     Main Still Picture 用 Main 的编码格式号（panvk_video_session.c 的 profile
 *     判定）。因此换算拒绝 chroma_format_idc 不是 1、separate_colour_plane_flag
 *     为 1、两个位深与会话不符的参数集（寄存器库同样拒绝），并拒绝 SPS 的
 *     range extension、SCC（palette）扩展（DXVA 结构没有这些字段）。SPS 的
 *     multilayer 扩展在 Vulkan 的 StdVideoH265SequenceParameterSet 里没有对应的
 *     成员（vulkan_video_codec_h265std.h 的 StdVideoH265SpsFlags 只有 range 与
 *     SCC 两个扩展位），应用无法表达，因此这里没有可核的字段。
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN 1
#endif
#ifndef NOMINMAX
#define NOMINMAX 1
#endif

/* panvk_video.h 的会话结构在实现段里（会话的编码格式要用）。 */
#define PANVK_VIDEO_DEVICE_IMPL 1

#include <windows.h>
#include <dxva.h>

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vk_util.h"
#include "vk_video.h"

#include "util/log.h"
#include "util/macros.h"
#include "util/u_atomic.h"

#include "panvk_video.h"
#include "panvk_video_cmd.h"
#include "panvk_video_dec.h"

/* ------------------------------------------------------------------ */
/* 纯换算函数的接口                                                     */
/* ------------------------------------------------------------------ */

/* 一个 DPB 槽：表面号与该槽的
 * StdVideoDecodeH265ReferenceInfo。info 是应用给的 VkVideoDecodeH265DpbSlotInfoKHR
 * 上的 pStdReferenceInfo，录制时已拷进本记录（调用方保证只在本帧有效期内使用）。
 *
 * 本接口没有单独的头文件：换算只在本文件实现，单测里有一份逐字段相同的定义
 * （接口窄，两处必须同步修改）。 */
struct panvk_video_h265_slot {
   int32_t slot_index;
   const StdVideoDecodeH265ReferenceInfo *info;
};

/* 纯换算函数的输入：格式自己的 StdVideo 结构、槽表与片表。
 *
 * scaling 是 vk_video_derive_h265_scaling_list 选出的量化矩阵：PPS 有表时取 PPS，
 * 否则取 SPS，SPS 打开缩放表而没有数据时取运行时的缺省表；scaling_list_enabled_flag
 * 为 0 时该函数回 NULL，本换算也回 qm = NULL（块里 qm_bytes 为 0，公共层不写
 * reg180）。expected_bit_depth 是会话的位深增量（0 是 8 位、2 是 10 位，由会话的
 * 编码格式号决定）。
 *
 * stream_bytes 是这一帧的码流范围（VkVideoDecodeInfoKHR::srcBufferRange），
 * slice_offsets 是相对这个范围起点的片起点
 * （VkVideoDecodeH265PictureInfoKHR::pSliceSegmentOffsets），码流拷贝从
 * srcBufferOffset 起，因此偏移不变。 */
struct panvk_video_h265_input {
   const StdVideoDecodeH265PictureInfo *pic_info;
   const StdVideoH265SequenceParameterSet *sps;
   const StdVideoH265PictureParameterSet *pps;
   const StdVideoH265ScalingLists *scaling;
   uint32_t expected_bit_depth;
   /* 会话的 maxDpbSlots：没有 setup 槽时当前图像的表面号取它 */
   uint32_t max_dpb_slots;
   bool has_setup;
   int32_t setup_slot;
   uint32_t ref_count;
   const struct panvk_video_h265_slot *refs;
   uint32_t slice_count;
   const uint32_t *slice_offsets;
   uint32_t stream_bytes;
};

/* 纯换算函数。成功时把三种 DXVA 结构写到 pic、qm 与 slices（slices 至少
 * in->slice_count 项），回 true。qm 只在 scaling_list_enabled_flag 为 1 时使用，
 * 此时必须非 NULL；为 0 时传 NULL，本函数不写它。拒绝时回 false，why 里写一行
 * 英文原因（含对象、字段与取值）。调用方先把 pic、qm、slices 清零或按本函数覆盖
 * 全部字段，本函数不读入参里的旧内容。 */
bool
panvk_video_h265_translate(const struct panvk_video_h265_input *in,
                           DXVA_PicParams_HEVC *pic, DXVA_Qmatrix_HEVC *qm,
                           DXVA_Slice_HEVC_Short *slices,
                           char *why, size_t why_size);

/* 记录时的换算钩子：panvk_video_cmd_translate_fn 的一份。
 *
 * 它从会话参数（或维护 2 的内联参数集）取 SPS、PPS，推出缩放表，建槽表，然后经
 * panvk_video_cmd_alloc 按 panvk_video_dec.h 的四段算式申请参数块并调用纯函数。
 * 拒绝时 why 写一行原因，记录由 panvk_video_cmd.c 标为不合格。 */
bool
panvk_video_h265_record_translate(struct panvk_video_cmd_buffer *cmd,
                                  VkVideoSessionKHR video_session,
                                  const VkVideoDecodeInfoKHR *pDecodeInfo,
                                  struct panvk_video_cmd_translated *out,
                                  char *why, size_t why_size);

/* ------------------------------------------------------------------ */
/* 原因行                                                               */
/* ------------------------------------------------------------------ */

static bool
reject(char *why, size_t why_size, const char *fmt, ...)
{
   if (why != NULL && why_size != 0) {
      va_list ap;

      va_start(ap, fmt);
      vsnprintf(why, why_size, fmt, ap);
      va_end(ap);
   }

   return false;
}

/* 一个 7 位的 DXVA 图像项：低 7 位是槽号，bit7 是 AssociatedFlag（长期参考标志）。
 * FFmpeg 的 fill_picture_entry（dxva2_hevc.c）写同一格式：index | (flag << 7)。 */
static void
fill_picture_entry(DXVA_PicEntry_HEVC *entry, uint32_t slot, uint32_t flag)
{
   entry->Index7Bits = (UCHAR)(slot & 0x7Fu);
   entry->AssociatedFlag = (UCHAR)(flag & 0x1u);
}

/* 图像与参考槽的 7 位表面号上界（公共层 VideoDecoderState.h 的 SURFACE_COUNT 是
 * 128，令 0x7F 不可用作表面号）。 */
#define H265_SURFACE_LIMIT 0x7Fu

/* DXVA 的参考表与三个参考集列表的项数。 */
#define H265_REF_LIST_SIZE 15u
#define H265_RPS_LIST_SIZE 8u

/* tile 的列数与行数上界：DXVA 的 column_width_minus1[19] 与
 * row_height_minus1[21]（um\dxva.h）存的是前 N−1 项的 minus1，末项不写、
 * 由寄存器库推出，因此最多 20 列、22 行（vcodec_hevc.h 的同一上限）。 */
#define H265_MAX_TILE_COLUMNS 20u
#define H265_MAX_TILE_ROWS 22u

/* 把一个 Vulkan 的参考集列表项（DPB 槽号，或 STD_VIDEO_H265_NO_REFERENCE_PICTURE）
 * 换成 DXVA 的 RefPicList 下标。找不到时回 0xFF（"no reference picture"）：应用
 * 给出的槽号不在 pReferenceSlots 里（超出说明的合法范围），公共层按缺参考处理。
 * 查 RefPicList 的已填前缀：后面的项是 0xFF，不必查。 */
static uint32_t
h265_ref_list_index(const DXVA_PicParams_HEVC *pic, uint32_t ref_count,
                    uint8_t slot)
{
   uint32_t i;

   if (slot == (uint8_t)STD_VIDEO_H265_NO_REFERENCE_PICTURE)
      return 0xFFu;

   for (i = 0; i < ref_count; i++) {
      if (pic->RefPicList[i].bPicEntry != 0xFFu &&
          pic->RefPicList[i].Index7Bits == (slot & 0x7Fu))
         return i;
   }

   return 0xFFu;
}

/* ------------------------------------------------------------------ */
/* 纯换算                                                               */
/* ------------------------------------------------------------------ */

/*
 * 逐字段来源。左边是本函数写的 DXVA 字段，右边两列分别是 FFmpeg 两侧填同一语法
 * 元素的函数：vulkan_hevc.c 把应用参数写成 StdVideo（set_sps、set_pps、
 * vk_hevc_start_frame），dxva2_hevc.c 从同一解析器的内部结构写成 DXVA
 * （ff_dxva2_hevc_fill_picture_parameters、ff_dxva2_hevc_fill_scaling_lists）。
 * 位域的位置取自 um\dxva.h 的 DXVA_PicParams_HEVC；StdVideo 的
 * 成员名取自 include\vk_video\vulkan_video_codec_h265std.h 的
 * StdVideoH265SequenceParameterSet、StdVideoH265PictureParameterSet 与
 * vulkan_video_codec_h265std_decode.h 的 StdVideoDecodeH265PictureInfo。
 *
 *   PicWidthInMinCbsY
 *       ← sps->pic_width_in_luma_samples >> (sps->log2_min_luma_coding_block_size_minus3 + 3)。
 *         单位是最小编码块个数：hevc\ps.c:1678 的 min_cb_width = width >> log2_min_cb_size，
 *         ff_dxva2_hevc_fill_picture_parameters 写 sps->min_cb_width；寄存器库
 *         vcodec_hevc.c 的 picture_geometry 与 vcodec_hevc_pps.c 的 sps_width 都按
 *         1 << (minus3 + 3) 乘回像素宽，故不能抄像素数。
 *   PicHeightInMinCbsY
 *       ← sps->pic_height_in_luma_samples 的同一算式（hevc\ps.c:1679 的
 *         min_cb_height；ff_dxva2_hevc_fill_picture_parameters 写 sps->min_cb_height；
 *         vcodec_hevc_pps.c 的 sps_height 乘回像素高）。HEVC 没有帧/场的区分，
 *         也没有 map unit：这两个字段既不能抄像素数，也不能抄 CTB 行数
 *         （320×256 且 MinCb 8 时是 32，不是 256，也不是 8）。
 *   wFormatAndSequenceInfoFlags 的十六位（逐位给出；um\dxva.h）
 *       bit0-1  chroma_format_idc
 *             ← sps->chroma_format_idc（set_sps）；ff_dxva2_hevc_fill_picture_parameters
 *               写 sps->chroma_format_idc。
 *       bit2    separate_colour_plane_flag
 *             ← sps->flags.separate_colour_plane_flag（set_sps）；同一函数写
 *               sps->separate_colour_plane。
 *       bit3-5  bit_depth_luma_minus8
 *             ← sps->bit_depth_luma_minus8（set_sps 写 bit_depth - 8）；同一函数写
 *               sps->bit_depth - 8。
 *       bit6-8  bit_depth_chroma_minus8
 *             ← sps->bit_depth_chroma_minus8；同一函数写 sps->bit_depth_chroma - 8。
 *       bit9-12 log2_max_pic_order_cnt_lsb_minus4
 *             ← sps->log2_max_pic_order_cnt_lsb_minus4（set_sps 写
 *               log2_max_poc_lsb - 4）；同一函数写 sps->log2_max_poc_lsb - 4。
 *       bit13   NoPicReorderingFlag
 *             ← sps->pDecPicBufMgr->max_num_reorder_pics[sps_max_sub_layers_minus1]
 *               为 0 时 1。探针与寄存器库的向量用同一口径（vdecprobe_hevc.h 的
 *               HpheFillPicParams 写 MaxNumReorderPics == 0 ? 1 : 0，真实向量
 *               的 320×240 帧因此是 1）；FFmpeg 的 dxva2 一侧写常量 0，该位只
 *               是给加速器的提示，寄存器库不读它。
 *       bit14   NoBiPredFlag
 *             ← 恒 0（vdecprobe_hevc.h 写 0、FFmpeg 写 0；DXVA 规范把它定义为
 *               "没有双向预测"，Vulkan 的 StdVideo 没有对应成员）。
 *       bit15   ReservedBits1
 *             ← 恒 0（um\dxva.h）。
 *   CurrPic
 *       ← 表面号取 setup 槽的 slotIndex（没有 setup 时取 maxDpbSlots，设计判断
 *         第 3 条）；AssociatedFlag 恒 0（HEVC 没有场图像，FFmpeg 的
 *         fill_picture_entry(&pp->CurrPic, ..., 0) 同样写 0）。
 *   sps_max_dec_pic_buffering_minus1
 *       ← sps->pDecPicBufMgr->max_dec_pic_buffering_minus1[sps_max_sub_layers_minus1]
 *         （set_sps 按子层写）；ff_dxva2_hevc_fill_picture_parameters 写
 *         temporal_layer[max_sub_layers - 1].max_dec_pic_buffering - 1。
 *   log2_min_luma_coding_block_size_minus3
 *       ← sps->log2_min_luma_coding_block_size_minus3；同一函数写 sps->log2_min_cb_size - 3。
 *   log2_diff_max_min_luma_coding_block_size
 *       ← sps->log2_diff_max_min_luma_coding_block_size；同一函数写
 *         sps->log2_diff_max_min_coding_block_size。
 *   log2_min_transform_block_size_minus2
 *       ← sps->log2_min_luma_transform_block_size_minus2；同一函数写
 *         sps->log2_min_tb_size - 2。
 *   log2_diff_max_min_transform_block_size
 *       ← sps->log2_diff_max_min_luma_transform_block_size；同一函数写
 *         sps->log2_max_trafo_size - sps->log2_min_tb_size。
 *   max_transform_hierarchy_depth_inter / _intra
 *       ← SPS 的两个同名成员；同一函数写同名的 sps 成员。
 *   num_short_term_ref_pic_sets
 *       ← sps->num_short_term_ref_pic_sets；同一函数写 sps->nb_st_rps。
 *   num_long_term_ref_pics_sps
 *       ← sps->num_long_term_ref_pics_sps；同一函数写同名成员。
 *   num_ref_idx_l0/l1_default_active_minus1
 *       ← pps->num_ref_idx_l0/l1_default_active_minus1（set_pps 写
 *         num_ref_idx_l0_default_active - 1，Vulkan 的成员本身就是 minus1）；
 *         ff_dxva2_hevc_fill_picture_parameters 写 pps->num_ref_idx_l0_default_active - 1。
 *   init_qp_minus26
 *       ← pps->init_qp_minus26（set_pps 写 pic_init_qp_minus26）；同一函数写
 *         pps->pic_init_qp_minus26。
 *   ucNumDeltaPocsOfRefRpsIdx
 *       ← pic_info->NumDeltaPocsOfRefRpsIdx（vk_hevc_start_frame 从
 *         short_term_rps->rps_idx_num_delta_pocs 写）；FFmpeg 的 DXVA 一侧只在
 *         片头显式给出、且用帧间预测时写 h->sh.short_term_rps->rps_idx_num_delta_pocs，
 *         规范定义的值都是 NumDeltaPocs[RefRpsIdx]（vulkan_video_codec_h265std.h 与
 *         h265_decode.adoc 第 386～390 行）。
 *   wNumBitsForShortTermRPSInSlice
 *       ← pic_info->NumBitsForSTRefPicSetInSlice（vk_hevc_start_frame 只在
 *         short_term_ref_pic_set_sps_flag 为 0 时写该值，否则写 0，与
 *         h265_decode.adoc 第 384～386 行一致）；同一函数写
 *         h->sh.short_term_ref_pic_set_size。寄存器库按片头重算这一节
 *         （vcodec_hevc_slice.c），sps 下标时 0 与下标位数两种都接受。
 *   ReservedBits2
 *       ← 恒 0（um\dxva.h）。
 *   dwCodingParamToolFlags（um\dxva.h）
 *       bit0    scaling_list_enabled_flag
 *             ← sps->flags.scaling_list_enabled_flag（set_sps）；ff_dxva2_hevc_fill_picture_parameters
 *               写 sps->scaling_list_enabled。
 *       bit1    amp_enabled_flag ← sps->flags.amp_enabled_flag；同一函数写 sps->amp_enabled。
 *       bit2    sample_adaptive_offset_enabled_flag
 *             ← sps->flags.sample_adaptive_offset_enabled_flag；同一函数写 sps->sao_enabled。
 *       bit3    pcm_enabled_flag ← sps->flags.pcm_enabled_flag；同一函数写 sps->pcm_enabled。
 *       bit4-7  pcm_sample_bit_depth_luma_minus1
 *             ← pcm 打开时 sps->pcm_sample_bit_depth_luma_minus1，否则 0（set_sps 写
 *               sps->pcm.bit_depth - 1；同一函数同样只在 pcm 打开时写）。
 *       bit8-11 pcm_sample_bit_depth_chroma_minus1 ← 同一算式与同一条件。
 *       bit12-13 log2_min_pcm_luma_coding_block_size_minus3
 *             ← pcm 打开时 sps->log2_min_pcm_luma_coding_block_size_minus3，否则 0；
 *               同一函数写 sps->pcm.log2_min_pcm_cb_size - 3。
 *       bit14-15 log2_diff_max_min_pcm_luma_coding_block_size
 *             ← pcm 打开时 sps->log2_diff_max_min_pcm_luma_coding_block_size，否则 0；
 *               同一函数写 log2_max_pcm_cb_size - log2_min_pcm_cb_size。
 *       bit16   pcm_loop_filter_disabled_flag ← sps->flags.pcm_loop_filter_disabled_flag。
 *       bit17   long_term_ref_pics_present_flag ← sps->flags.long_term_ref_pics_present_flag。
 *       bit18   sps_temporal_mvp_enabled_flag ← sps->flags.sps_temporal_mvp_enabled_flag。
 *       bit19   strong_intra_smoothing_enabled_flag ← sps->flags.strong_intra_smoothing_enabled_flag。
 *       bit20   dependent_slice_segments_enabled_flag ← pps->flags.dependent_slice_segments_enabled_flag。
 *       bit21   output_flag_present_flag ← pps->flags.output_flag_present_flag。
 *       bit22-24 num_extra_slice_header_bits ← pps->num_extra_slice_header_bits。
 *       bit25   sign_data_hiding_enabled_flag ← pps->flags.sign_data_hiding_enabled_flag。
 *       bit26   cabac_init_present_flag ← pps->flags.cabac_init_present_flag。
 *       bit27-31 ReservedBits3 ← 恒 0（um\dxva.h）。
 *   dwCodingSettingPicturePropertyFlags（um\dxva.h）
 *       bit0    constrained_intra_pred_flag ← pps->flags.constrained_intra_pred_flag。
 *       bit1    transform_skip_enabled_flag ← pps->flags.transform_skip_enabled_flag。
 *       bit2    cu_qp_delta_enabled_flag ← pps->flags.cu_qp_delta_enabled_flag。
 *       bit3    pps_slice_chroma_qp_offsets_present_flag
 *             ← pps->flags.pps_slice_chroma_qp_offsets_present_flag（set_pps 写
 *               pic_slice_level_chroma_qp_offsets_present_flag）。
 *       bit4    weighted_pred_flag ← pps->flags.weighted_pred_flag。
 *       bit5    weighted_bipred_flag ← pps->flags.weighted_bipred_flag。
 *       bit6    transquant_bypass_enabled_flag ← pps->flags.transquant_bypass_enabled_flag。
 *       bit7    tiles_enabled_flag ← pps->flags.tiles_enabled_flag。
 *       bit8    entropy_coding_sync_enabled_flag ← pps->flags.entropy_coding_sync_enabled_flag。
 *       bit9    uniform_spacing_flag ← pps->flags.uniform_spacing_flag。
 *       bit10   loop_filter_across_tiles_enabled_flag
 *             ← tiles 打开时 pps->flags.loop_filter_across_tiles_enabled_flag，否则
 *               0（规范只在 tiles 打开时有这一项；ff_dxva2_hevc_fill_picture_parameters
 *               同样用 tiles_enabled_flag ? ... : 0）。
 *       bit11   pps_loop_filter_across_slices_enabled_flag
 *             ← pps->flags.pps_loop_filter_across_slices_enabled_flag。
 *       bit12   deblocking_filter_override_enabled_flag
 *             ← pps->flags.deblocking_filter_override_enabled_flag。
 *       bit13   pps_deblocking_filter_disabled_flag
 *             ← pps->flags.pps_deblocking_filter_disabled_flag（set_pps 写 disable_dbf）。
 *       bit14   lists_modification_present_flag ← pps->flags.lists_modification_present_flag。
 *       bit15   slice_segment_header_extension_present_flag
 *             ← pps->flags.slice_segment_header_extension_present_flag。
 *       bit16   IrapPicFlag ← pic_info->flags.IrapPicFlag（vk_hevc_start_frame 从
 *               IS_IRAP 写）；ff_dxva2_hevc_fill_picture_parameters 写 IS_IRAP(h)。
 *       bit17   IdrPicFlag ← pic_info->flags.IdrPicFlag（vk_hevc_start_frame 从 IS_IDR 写）；
 *               同一函数写 IS_IDR(h)。
 *       bit18   IntraPicFlag ← pic_info->flags.IrapPicFlag。StdVideo 没有"整帧都是
 *               I 片"的成员，FFmpeg 两侧（vulkan_hevc.c 与 dxva2_hevc.c）都用 IRAP
 *               表示这一位，本换算照此。
 *       bit19-31 ReservedBits4 ← 恒 0（um\dxva.h）。
 *   pps_cb_qp_offset / pps_cr_qp_offset
 *       ← pps->pps_cb_qp_offset / pps->pps_cr_qp_offset；同一函数写
 *         pps->cb_qp_offset / pps->cr_qp_offset。
 *   num_tile_columns_minus1 / num_tile_rows_minus1
 *       ← tiles 打开时 pps->num_tile_columns_minus1 / pps->num_tile_rows_minus1，
 *         否则 0（同一函数同样只在 tiles 打开时写）。
 *   column_width_minus1[19] / row_height_minus1[21]
 *       ← 只在 tiles 打开且 uniform_spacing_flag 为 0 时填：数组存前 N−1 项，取
 *         pps->column_width_minus1[]（set_pps 只写 num_tile_columns - 1 项，最后一
 *         列由规范推导，见 hevc/ps.c:2361）。数组容量 19／21 恰好放得下 20／22
 *         个 tile 的前 N−1 项；最后一项不写，由寄存器库按整幅 CTB 数减去前几项
 *         推出（vcodec_hevc_pps.c 的 compute_tiles 只读前 Cols−1 项，后者的
 *         tile 上限也随容量是 20 列、22 行，见 vcodec_hevc.h）。
 *         uniform_spacing_flag 为 1 时整段留 0，由寄存器库按
 *         num_tile_columns_minus1 均分。CTB 列数是
 *         ceil(pic_width_in_luma_samples / CtbSizeY)，CtbSizeY 由 SPS 的
 *         log2_min_luma_coding_block_size_minus3 与
 *         log2_diff_max_min_luma_coding_block_size 相加得到（hevc/ps.c:1674 的同一算式）。
 *   diff_cu_qp_delta_depth
 *       ← pps->diff_cu_qp_delta_depth；同一函数写同名成员。
 *   pps_beta_offset_div2 / pps_tc_offset_div2
 *       ← pps->pps_beta_offset_div2 / pps->pps_tc_offset_div2（Vulkan 的成员已是
 *         div2 值）；同一函数写 pps->beta_offset / 2 与 pps->tc_offset / 2。
 *   log2_parallel_merge_level_minus2
 *       ← pps->log2_parallel_merge_level_minus2；同一函数写
 *         pps->log2_parallel_merge_level - 2。
 *   CurrPicOrderCntVal
 *       ← pic_info->PicOrderCntVal（vk_hevc_start_frame 写 h->poc）；同一函数写 h->poc。
 *   RefPicList[15]
 *       ← 按 pReferenceSlots 的次序，低 7 位是 slotIndex，bit7 是
 *         StdVideoDecodeH265ReferenceInfo::flags.used_for_long_term_reference；
 *         没有参考的项写 0xFF。vk_hevc_fill_pict 用 pic_id 与
 *         HEVC_FRAME_FLAG_LONG_REF 写同样的两个字段；ff_dxva2_hevc_fill_picture_parameters
 *         用 ff_dxva2_get_surface_index 与同一位。
 *   ReservedBits5
 *       ← 恒 0（um\dxva.h）。
 *   PicOrderCntValList[15]
 *       ← 每个参考的 StdVideoDecodeH265ReferenceInfo::PicOrderCntVal；空项写 0
 *         （ff_dxva2_hevc_fill_picture_parameters 写 frame->poc，空项写 0）。
 *   RefPicSetStCurrBefore[8] / RefPicSetStCurrAfter[8] / RefPicSetLtCurr[8]
 *       ← pic_info 的三个同名数组，每项是 DPB 槽号（h265_decode.adoc 第 392～400
 *         行：identifies an active reference picture using its DPB slot index，或
 *         STD_VIDEO_H265_NO_REFERENCE_PICTURE）；DXVA 的数组是 RefPicList 的下标，
 *         因此按槽号在 RefPicList 里查下标，查不到（或应用给的槽号不在
 *         pReferenceSlots 里）写 0xFF。ff_dxva2_hevc_fill_picture_parameters 的
 *         DO_REF_LIST 宏用 get_refpic_index 写同一含义的下标。
 *   ReservedBits6 / ReservedBits7
 *       ← 恒 0（um\dxva.h）。
 *   StatusReportFeedbackNumber
 *       ← 恒 1。ff_dxva2_hevc_fill_picture_parameters 每次递增（1 + report_id++），
 *         该值不进寄存器库；单测的往返把它列为例外。
 *
 * Qmatrix：ucScalingLists0[6][16]、ucScalingLists1[6][64]、ucScalingLists2[6][64]、
 * ucScalingLists3[2][64] 逐元素取 in->scaling 的 ScalingList4x4、8x8、16x16、
 * 32x32；ucScalingListDCCoefSizeID2[6] 与 SizeID3[2] 取 ScalingListDCCoef16x16 与
 * ScalingListDCCoef32x32。FFmpeg 的 ff_dxva2_hevc_fill_scaling_lists 从同一份
 * 表按对角线扫描次序写同一批数组（set_sps/set_pps 的 copy_scaling_list 也是同一
 * 次序）。scaling_list_enabled_flag 为 0 时不调用（qm 传 NULL、块里 qm_bytes 0）。
 *
 * 片表：BSNALunitDataLocation 取 pSliceSegmentOffsets[i]（vulkan_hevc.c 的
 * vk_hevc_decode_slice → ff_vk_decode_add_slice 写 NAL 起点，码流缓冲里是 Annex B
 * 起始码），SliceBytesInBuffer 是相邻偏移之差、最后一片是范围减最后偏移
 * （dxva2_hevc.c 的 fill_slice_short 写 position 与 size），wBadSliceChopping 恒 0
 * （同一函数）。
 */
bool
panvk_video_h265_translate(const struct panvk_video_h265_input *in,
                           DXVA_PicParams_HEVC *pic, DXVA_Qmatrix_HEVC *qm,
                           DXVA_Slice_HEVC_Short *slices,
                           char *why, size_t why_size)
{
   const StdVideoDecodeH265PictureInfo *info;
   const StdVideoH265SequenceParameterSet *sps;
   const StdVideoH265PictureParameterSet *pps;
   const StdVideoH265ScalingLists *lists;
   const StdVideoH265DecPicBufMgr *dpbm;
   uint32_t cur_slot;
   uint32_t log2_min_cb;
   uint32_t log2_ctb;
   uint32_t ctb_cols;
   uint32_t ctb_rows;
   uint32_t wbits;
   uint32_t tool;
   uint32_t prop;
   uint32_t i;

   if (in == NULL || pic == NULL || slices == NULL)
      return reject(why, why_size, "field=pic/slices value=NULL: the H.265 "
                    "translate input or one of its outputs is empty");

   info = in->pic_info;
   sps = in->sps;
   pps = in->pps;
   lists = in->scaling;
   if (info == NULL || sps == NULL || pps == NULL)
      return reject(why, why_size, "field=picInfo/sps/pps value=NULL: the H.265 "
                    "picture info or one of the active parameter sets is "
                    "missing");

   if ((uint32_t)sps->chroma_format_idc !=
       STD_VIDEO_H265_CHROMA_FORMAT_IDC_420)
      return reject(why, why_size, "field=chroma_format_idc value=%u: only "
                    "4:2:0 is supported by this hardware",
                    (unsigned)sps->chroma_format_idc);
   if (sps->flags.separate_colour_plane_flag)
      return reject(why, why_size, "field=separate_colour_plane_flag value=1: "
                    "only 4:2:0 without separate colour planes is supported by "
                    "this hardware");
   if (sps->bit_depth_luma_minus8 != sps->bit_depth_chroma_minus8)
      return reject(why, why_size, "field=bit_depth_luma_minus8 value=%u "
                    "field=bit_depth_chroma_minus8 value=%u: the two component "
                    "bit depths differ", (unsigned)sps->bit_depth_luma_minus8,
                    (unsigned)sps->bit_depth_chroma_minus8);
   if (sps->bit_depth_luma_minus8 != in->expected_bit_depth)
      return reject(why, why_size, "field=bit_depth_luma_minus8 value=%u "
                    "expected=%u: the SPS bit depth does not match the "
                    "session's profile", (unsigned)sps->bit_depth_luma_minus8,
                    (unsigned)in->expected_bit_depth);
   if (sps->bit_depth_luma_minus8 != 0u && sps->bit_depth_luma_minus8 != 2u)
      return reject(why, why_size, "field=bit_depth_luma_minus8 value=%u: only "
                    "8-bit (0) and 10-bit (2) are supported",
                    (unsigned)sps->bit_depth_luma_minus8);
   if (sps->flags.sps_range_extension_flag)
      return reject(why, why_size, "field=sps_range_extension_flag value=1: the "
                    "range extension is not supported by this hardware's "
                    "decode path");
   if (sps->flags.sps_scc_extension_flag)
      return reject(why, why_size, "field=sps_scc_extension_flag value=1: the "
                    "screen content coding extension is not supported by this "
                    "hardware's decode path");
   if (sps->flags.palette_mode_enabled_flag)
      return reject(why, why_size, "field=palette_mode_enabled_flag value=1: "
                    "palette coding is not supported by this hardware's "
                    "decode path");
   if (sps->flags.sps_palette_predictor_initializers_present_flag)
      return reject(why, why_size, "field=sps_palette_predictor_initializers_"
                    "present_flag value=1: palette coding is not supported by "
                    "this hardware's decode path");
   if (sps->sps_max_sub_layers_minus1 >= STD_VIDEO_H265_SUBLAYERS_LIST_SIZE)
      return reject(why, why_size, "field=sps_max_sub_layers_minus1 value=%u: "
                    "the sub-layer ordering tables hold %u entries",
                    (unsigned)sps->sps_max_sub_layers_minus1,
                    (unsigned)STD_VIDEO_H265_SUBLAYERS_LIST_SIZE);
   dpbm = sps->pDecPicBufMgr;
   if (dpbm == NULL)
      return reject(why, why_size, "field=pDecPicBufMgr value=NULL: the SPS "
                    "carries no decoded picture buffer manager");

   /* 量化矩阵：打开缩放表时必须给出，关闭时必须不给。 */
   if (sps->flags.scaling_list_enabled_flag) {
      if (lists == NULL)
         return reject(why, why_size, "field=pScalingLists value=NULL: the SPS "
                       "enables its scaling list but the derived matrices are "
                       "missing");
      if (qm == NULL)
         return reject(why, why_size, "field=qm value=NULL: the SPS enables its "
                       "scaling list but the quantisation matrix output is "
                       "empty");
   } else {
      if (qm != NULL)
         return reject(why, why_size, "field=qmatrix value=set: the SPS disables "
                       "its scaling list, so no quantisation matrix may be "
                       "given");
   }

   /* 尺寸：两个 DXVA 字段是最小编码块的个数（见文件头与上方注释）。 */
   log2_min_cb = (uint32_t)sps->log2_min_luma_coding_block_size_minus3 + 3u;
   if (log2_min_cb > 6u)
      return reject(why, why_size, "field=log2_min_luma_coding_block_size_minus3 "
                    "value=%u: the derived minimum coding block size 1<<%u is "
                    "not one of 8, 16, 32, 64",
                    (unsigned)sps->log2_min_luma_coding_block_size_minus3,
                    (unsigned)log2_min_cb);
   log2_ctb = log2_min_cb +
              (uint32_t)sps->log2_diff_max_min_luma_coding_block_size;
   if (log2_ctb > 6u)
      return reject(why, why_size, "field=log2_diff_max_min_luma_coding_block_"
                    "size value=%u: the derived coding tree block size 1<<%u "
                    "exceeds 64",
                    (unsigned)sps->log2_diff_max_min_luma_coding_block_size,
                    (unsigned)log2_ctb);
   {
      const uint32_t min_cb = 1u << log2_min_cb;

      if (sps->pic_width_in_luma_samples < min_cb ||
          sps->pic_height_in_luma_samples < min_cb)
         return reject(why, why_size, "field=pic_width_in_luma_samples value=%u "
                       "field=pic_height_in_luma_samples value=%u: both must be "
                       "at least the minimum coding block size %u",
                       (unsigned)sps->pic_width_in_luma_samples,
                       (unsigned)sps->pic_height_in_luma_samples,
                       (unsigned)min_cb);
      if ((sps->pic_width_in_luma_samples >> log2_min_cb) > 0xFFFFu ||
          (sps->pic_height_in_luma_samples >> log2_min_cb) > 0xFFFFu)
         return reject(why, why_size, "field=pic_width_in_luma_samples value=%u "
                       "field=pic_height_in_luma_samples value=%u: the minimum "
                       "coding block counts exceed the 16-bit DXVA fields",
                       (unsigned)sps->pic_width_in_luma_samples,
                       (unsigned)sps->pic_height_in_luma_samples);
   }
   ctb_cols = (sps->pic_width_in_luma_samples + (1u << log2_ctb) - 1u) >>
              log2_ctb;
   ctb_rows = (sps->pic_height_in_luma_samples + (1u << log2_ctb) - 1u) >>
              log2_ctb;
   if (ctb_cols > 0x7FFFFFFFu || ctb_rows > 0x7FFFFFFFu)
      return reject(why, why_size, "field=CtbSizeInCtbsY value=%u,%u: the "
                    "coding tree block counts overflow the tile arithmetic",
                    (unsigned)ctb_cols, (unsigned)ctb_rows);

   /* 解码会话允许 maxDpbSlots 为 0（只用输出图像、不建 DPB 的全帧内会话）；
    * 有 setup 槽或参考槽时仍由 [0, maxDpbSlots) 的范围核对拒绝。7 位表面号的
    * 上限照旧。 */
   if (in->max_dpb_slots >= H265_SURFACE_LIMIT)
      return reject(why, why_size, "field=maxDpbSlots value=%u: the DXVA surface "
                    "number holds 7 bits and must not be 0x7f",
                    (unsigned)in->max_dpb_slots);

   /* 当前图像：有 setup 槽时表面号是它的 slotIndex，没有时用会话的临时号
    * maxDpbSlots。 */
   if (in->has_setup) {
      if (!panvk_video_cmd_slot_in_range(in->setup_slot, in->max_dpb_slots))
         return reject(why, why_size, "field=slotIndex value=%d: the setup "
                       "reference slot is outside [0, %u)",
                       (int)in->setup_slot, (unsigned)in->max_dpb_slots);
      cur_slot = (uint32_t)in->setup_slot;
   } else {
      cur_slot = in->max_dpb_slots;
   }

   if (in->ref_count > H265_REF_LIST_SIZE)
      return reject(why, why_size, "field=referenceSlotCount value=%u: the "
                    "DXVA H.265 reference list holds %u entries",
                    (unsigned)in->ref_count, (unsigned)H265_REF_LIST_SIZE);
   if (in->ref_count != 0u && in->refs == NULL)
      return reject(why, why_size, "field=pReferenceSlots value=NULL: the "
                    "reference count is %u", (unsigned)in->ref_count);

   /* 图像参数。先清零：保留字段、tile 数组与空参考项保持 0。 */
   memset(pic, 0, sizeof(*pic));
   pic->PicWidthInMinCbsY = (USHORT)(sps->pic_width_in_luma_samples >> log2_min_cb);
   pic->PicHeightInMinCbsY =
      (USHORT)(sps->pic_height_in_luma_samples >> log2_min_cb);

   wbits = 0;
   wbits |= ((uint32_t)sps->chroma_format_idc & 3u) << 0;
   wbits |= (uint32_t)(sps->flags.separate_colour_plane_flag & 1u) << 2;
   wbits |= ((uint32_t)sps->bit_depth_luma_minus8 & 7u) << 3;
   wbits |= ((uint32_t)sps->bit_depth_chroma_minus8 & 7u) << 6;
   wbits |= ((uint32_t)sps->log2_max_pic_order_cnt_lsb_minus4 & 15u) << 9;
   wbits |= (uint32_t)(dpbm->max_num_reorder_pics[sps->sps_max_sub_layers_minus1] == 0u)
            << 13;
   /* bit14 NoBiPredFlag 恒 0；bit15 ReservedBits1 恒 0。 */
   pic->wFormatAndSequenceInfoFlags = (USHORT)wbits;

   fill_picture_entry(&pic->CurrPic, cur_slot, 0);
   pic->sps_max_dec_pic_buffering_minus1 =
      dpbm->max_dec_pic_buffering_minus1[sps->sps_max_sub_layers_minus1];
   pic->log2_min_luma_coding_block_size_minus3 =
      sps->log2_min_luma_coding_block_size_minus3;
   pic->log2_diff_max_min_luma_coding_block_size =
      sps->log2_diff_max_min_luma_coding_block_size;
   pic->log2_min_transform_block_size_minus2 =
      sps->log2_min_luma_transform_block_size_minus2;
   pic->log2_diff_max_min_transform_block_size =
      sps->log2_diff_max_min_luma_transform_block_size;
   pic->max_transform_hierarchy_depth_inter =
      sps->max_transform_hierarchy_depth_inter;
   pic->max_transform_hierarchy_depth_intra =
      sps->max_transform_hierarchy_depth_intra;
   pic->num_short_term_ref_pic_sets = sps->num_short_term_ref_pic_sets;
   pic->num_long_term_ref_pics_sps = sps->num_long_term_ref_pics_sps;
   pic->num_ref_idx_l0_default_active_minus1 =
      pps->num_ref_idx_l0_default_active_minus1;
   pic->num_ref_idx_l1_default_active_minus1 =
      pps->num_ref_idx_l1_default_active_minus1;
   pic->init_qp_minus26 = pps->init_qp_minus26;
   pic->ucNumDeltaPocsOfRefRpsIdx = info->NumDeltaPocsOfRefRpsIdx;
   pic->wNumBitsForShortTermRPSInSlice = info->NumBitsForSTRefPicSetInSlice;

   tool = 0;
   tool |= (uint32_t)(sps->flags.scaling_list_enabled_flag & 1u) << 0;
   tool |= (uint32_t)(sps->flags.amp_enabled_flag & 1u) << 1;
   tool |= (uint32_t)(sps->flags.sample_adaptive_offset_enabled_flag & 1u) << 2;
   tool |= (uint32_t)(sps->flags.pcm_enabled_flag & 1u) << 3;
   if (sps->flags.pcm_enabled_flag) {
      tool |= ((uint32_t)sps->pcm_sample_bit_depth_luma_minus1 & 15u) << 4;
      tool |= ((uint32_t)sps->pcm_sample_bit_depth_chroma_minus1 & 15u) << 8;
      tool |= ((uint32_t)sps->log2_min_pcm_luma_coding_block_size_minus3 & 3u) << 12;
      tool |= ((uint32_t)sps->log2_diff_max_min_pcm_luma_coding_block_size & 3u) << 14;
   }
   tool |= (uint32_t)(sps->flags.pcm_loop_filter_disabled_flag & 1u) << 16;
   tool |= (uint32_t)(sps->flags.long_term_ref_pics_present_flag & 1u) << 17;
   tool |= (uint32_t)(sps->flags.sps_temporal_mvp_enabled_flag & 1u) << 18;
   tool |= (uint32_t)(sps->flags.strong_intra_smoothing_enabled_flag & 1u) << 19;
   tool |= (uint32_t)(pps->flags.dependent_slice_segments_enabled_flag & 1u) << 20;
   tool |= (uint32_t)(pps->flags.output_flag_present_flag & 1u) << 21;
   tool |= ((uint32_t)pps->num_extra_slice_header_bits & 7u) << 22;
   tool |= (uint32_t)(pps->flags.sign_data_hiding_enabled_flag & 1u) << 25;
   tool |= (uint32_t)(pps->flags.cabac_init_present_flag & 1u) << 26;
   /* bit27-31 ReservedBits3 恒 0。 */
   pic->dwCodingParamToolFlags = tool;

   prop = 0;
   prop |= (uint32_t)(pps->flags.constrained_intra_pred_flag & 1u) << 0;
   prop |= (uint32_t)(pps->flags.transform_skip_enabled_flag & 1u) << 1;
   prop |= (uint32_t)(pps->flags.cu_qp_delta_enabled_flag & 1u) << 2;
   prop |= (uint32_t)(pps->flags.pps_slice_chroma_qp_offsets_present_flag & 1u) << 3;
   prop |= (uint32_t)(pps->flags.weighted_pred_flag & 1u) << 4;
   prop |= (uint32_t)(pps->flags.weighted_bipred_flag & 1u) << 5;
   prop |= (uint32_t)(pps->flags.transquant_bypass_enabled_flag & 1u) << 6;
   prop |= (uint32_t)(pps->flags.tiles_enabled_flag & 1u) << 7;
   prop |= (uint32_t)(pps->flags.entropy_coding_sync_enabled_flag & 1u) << 8;
   prop |= (uint32_t)(pps->flags.uniform_spacing_flag & 1u) << 9;
   if (pps->flags.tiles_enabled_flag)
      prop |= (uint32_t)(pps->flags.loop_filter_across_tiles_enabled_flag & 1u)
              << 10;
   prop |= (uint32_t)(pps->flags.pps_loop_filter_across_slices_enabled_flag & 1u)
           << 11;
   prop |= (uint32_t)(pps->flags.deblocking_filter_override_enabled_flag & 1u) << 12;
   prop |= (uint32_t)(pps->flags.pps_deblocking_filter_disabled_flag & 1u) << 13;
   prop |= (uint32_t)(pps->flags.lists_modification_present_flag & 1u) << 14;
   prop |= (uint32_t)(pps->flags.slice_segment_header_extension_present_flag & 1u)
           << 15;
   prop |= (uint32_t)(info->flags.IrapPicFlag & 1u) << 16;
   prop |= (uint32_t)(info->flags.IdrPicFlag & 1u) << 17;
   /* bit18 IntraPicFlag：StdVideo 没有这一项，FFmpeg 两侧都用 IRAP 表示。 */
   prop |= (uint32_t)(info->flags.IrapPicFlag & 1u) << 18;
   /* bit19-31 ReservedBits4 恒 0。 */
   pic->dwCodingSettingPicturePropertyFlags = prop;

   pic->pps_cb_qp_offset = pps->pps_cb_qp_offset;
   pic->pps_cr_qp_offset = pps->pps_cr_qp_offset;

   /* tile：只在打开时写列数与行数；非均匀时写前 N−1 项的宽高。 */
   if (pps->flags.tiles_enabled_flag) {
      const uint32_t cols = (uint32_t)pps->num_tile_columns_minus1 + 1u;
      const uint32_t rows = (uint32_t)pps->num_tile_rows_minus1 + 1u;

      if ((uint32_t)pps->num_tile_columns_minus1 + 1u > H265_MAX_TILE_COLUMNS ||
          (uint32_t)pps->num_tile_rows_minus1 + 1u > H265_MAX_TILE_ROWS)
         return reject(why, why_size, "field=num_tile_columns_minus1 value=%u "
                       "field=num_tile_rows_minus1 value=%u: at most %u columns "
                       "and %u rows are supported (the DXVA arrays hold the "
                       "first N-1 widths and heights)",
                       (unsigned)pps->num_tile_columns_minus1,
                       (unsigned)pps->num_tile_rows_minus1,
                       (unsigned)H265_MAX_TILE_COLUMNS,
                       (unsigned)H265_MAX_TILE_ROWS);

      pic->num_tile_columns_minus1 = pps->num_tile_columns_minus1;
      pic->num_tile_rows_minus1 = pps->num_tile_rows_minus1;

      if (!pps->flags.uniform_spacing_flag) {
         uint64_t sum = 0;

         /* 只写前 N−1 项；末项由寄存器库按整幅 CTB 数推出，本数组不写。 */
         for (i = 0; i + 1u < cols; i++) {
            pic->column_width_minus1[i] = pps->column_width_minus1[i];
            sum += (uint64_t)pps->column_width_minus1[i] + 1u;
         }
         if (sum >= (uint64_t)ctb_cols)
            return reject(why, why_size, "field=column_width_minus1 value=%llu: "
                          "the first %u tile columns exceed the picture's %u "
                          "CTB columns", (unsigned long long)sum,
                          (unsigned)(cols - 1u), (unsigned)ctb_cols);

         sum = 0;
         for (i = 0; i + 1u < rows; i++) {
            pic->row_height_minus1[i] = pps->row_height_minus1[i];
            sum += (uint64_t)pps->row_height_minus1[i] + 1u;
         }
         if (sum >= (uint64_t)ctb_rows)
            return reject(why, why_size, "field=row_height_minus1 value=%llu: "
                          "the first %u tile rows exceed the picture's %u CTB "
                          "rows", (unsigned long long)sum,
                          (unsigned)(rows - 1u), (unsigned)ctb_rows);
      }
   }

   pic->diff_cu_qp_delta_depth = pps->diff_cu_qp_delta_depth;
   pic->pps_beta_offset_div2 = pps->pps_beta_offset_div2;
   pic->pps_tc_offset_div2 = pps->pps_tc_offset_div2;
   pic->log2_parallel_merge_level_minus2 =
      pps->log2_parallel_merge_level_minus2;
   pic->CurrPicOrderCntVal = info->PicOrderCntVal;
   pic->StatusReportFeedbackNumber = 1;

   /* 参考表：按 pReferenceSlots 的次序，没有参考的项写 0xFF。 */
   for (i = 0; i < H265_REF_LIST_SIZE; i++) {
      if (i < in->ref_count) {
         const struct panvk_video_h265_slot *slot = &in->refs[i];

         if (slot->info == NULL)
            return reject(why, why_size, "field=referenceSlotCount[%u] "
                          "value=NULL: the slot has no H.265 reference info",
                          (unsigned)i);
         if (!panvk_video_cmd_slot_in_range(slot->slot_index,
                                            in->max_dpb_slots))
            return reject(why, why_size, "field=referenceSlotCount[%u].slotIndex "
                          "value=%d: the slot is outside [0, %u)", (unsigned)i,
                          (int)slot->slot_index, (unsigned)in->max_dpb_slots);

         fill_picture_entry(&pic->RefPicList[i], (uint32_t)slot->slot_index,
                            slot->info->flags.used_for_long_term_reference);
         pic->PicOrderCntValList[i] = slot->info->PicOrderCntVal;
      } else {
         pic->RefPicList[i].bPicEntry = 0xFFu;
         pic->PicOrderCntValList[i] = 0;
      }
   }

   /* 三个参考集列表：Vulkan 给的是槽号，DXVA 要 RefPicList 的下标。查不到时写
    * 0xFF（"no reference picture"），公共层按缺参考处理。 */
   for (i = 0; i < H265_RPS_LIST_SIZE; i++) {
      pic->RefPicSetStCurrBefore[i] =
         (UCHAR)h265_ref_list_index(pic, in->ref_count,
                                    info->RefPicSetStCurrBefore[i]);
      pic->RefPicSetStCurrAfter[i] =
         (UCHAR)h265_ref_list_index(pic, in->ref_count,
                                    info->RefPicSetStCurrAfter[i]);
      pic->RefPicSetLtCurr[i] =
         (UCHAR)h265_ref_list_index(pic, in->ref_count,
                                    info->RefPicSetLtCurr[i]);
   }

   /* 量化矩阵：输入已是推导后的码流次序，逐元素照抄。 */
   if (qm != NULL) {
      for (i = 0; i < STD_VIDEO_H265_SCALING_LIST_4X4_NUM_LISTS; i++)
         memcpy(qm->ucScalingLists0[i], lists->ScalingList4x4[i],
                STD_VIDEO_H265_SCALING_LIST_4X4_NUM_ELEMENTS);
      for (i = 0; i < STD_VIDEO_H265_SCALING_LIST_8X8_NUM_LISTS; i++)
         memcpy(qm->ucScalingLists1[i], lists->ScalingList8x8[i],
                STD_VIDEO_H265_SCALING_LIST_8X8_NUM_ELEMENTS);
      for (i = 0; i < STD_VIDEO_H265_SCALING_LIST_16X16_NUM_LISTS; i++)
         memcpy(qm->ucScalingLists2[i], lists->ScalingList16x16[i],
                STD_VIDEO_H265_SCALING_LIST_16X16_NUM_ELEMENTS);
      for (i = 0; i < STD_VIDEO_H265_SCALING_LIST_32X32_NUM_LISTS; i++)
         memcpy(qm->ucScalingLists3[i], lists->ScalingList32x32[i],
                STD_VIDEO_H265_SCALING_LIST_32X32_NUM_ELEMENTS);
      memcpy(qm->ucScalingListDCCoefSizeID2, lists->ScalingListDCCoef16x16,
             STD_VIDEO_H265_SCALING_LIST_16X16_NUM_LISTS);
      memcpy(qm->ucScalingListDCCoefSizeID3, lists->ScalingListDCCoef32x32,
             STD_VIDEO_H265_SCALING_LIST_32X32_NUM_LISTS);
   }

   /* 片表：位置取偏移，长度取相邻偏移之差，最后一片到范围末尾。 */
   if (in->slice_count == 0u || in->slice_offsets == NULL ||
       in->stream_bytes == 0u)
      return reject(why, why_size, "field=sliceSegmentCount value=%u "
                    "field=srcBufferRange value=%u: a frame needs a non-empty "
                    "bitstream range and at least one slice",
                    (unsigned)in->slice_count, (unsigned)in->stream_bytes);
   for (i = 0; i < in->slice_count; i++) {
      const uint32_t off = in->slice_offsets[i];

      if (off >= in->stream_bytes)
         return reject(why, why_size, "field=pSliceSegmentOffsets[%u] value=%u: "
                       "the slice start is at or past the bitstream range %u",
                       (unsigned)i, (unsigned)off, (unsigned)in->stream_bytes);
      if (i != 0u && off <= in->slice_offsets[i - 1u])
         return reject(why, why_size, "field=pSliceSegmentOffsets[%u] value=%u: "
                       "the slice start is not after the previous start %u",
                       (unsigned)i, (unsigned)off,
                       (unsigned)in->slice_offsets[i - 1u]);
   }
   for (i = 0; i < in->slice_count; i++) {
      const uint32_t off = in->slice_offsets[i];
      const uint32_t end = (i + 1u < in->slice_count)
                              ? in->slice_offsets[i + 1u]
                              : in->stream_bytes;

      memset(&slices[i], 0, sizeof(slices[i]));
      slices[i].BSNALunitDataLocation = off;
      slices[i].SliceBytesInBuffer = end - off;
      slices[i].wBadSliceChopping = 0;
   }

   return true;
}

/* ------------------------------------------------------------------ */
/* 记录时的换算                                                         */
/* ------------------------------------------------------------------ */

/* 在会话参数对象里按 id 找 SPS/PPS。不用运行时的 vk_video_find_h265_dec_std_sps/pps：
 * 它们找不到时解引用空指针（FIND 宏回 NULL，调用处直接取 &->base）。 */
static const StdVideoH265SequenceParameterSet *
find_sps(const struct vk_video_session_parameters *params, uint32_t id)
{
   if (params == NULL ||
       params->op != VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR)
      return NULL;

   for (uint32_t i = 0; i < params->h265_dec.h265_sps_count; i++) {
      if (params->h265_dec.h265_sps[i].base.sps_seq_parameter_set_id == id)
         return &params->h265_dec.h265_sps[i].base;
   }

   return NULL;
}

static const StdVideoH265PictureParameterSet *
find_pps(const struct vk_video_session_parameters *params, uint32_t id)
{
   if (params == NULL ||
       params->op != VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR)
      return NULL;

   for (uint32_t i = 0; i < params->h265_dec.h265_pps_count; i++) {
      if (params->h265_dec.h265_pps[i].base.pps_pic_parameter_set_id == id)
         return &params->h265_dec.h265_pps[i].base;
   }

   return NULL;
}

/* 一份参数集结构里 pScalingLists 是否可用（标志打开而指针为空时不能用
 * vk_video_derive_h265_scaling_list，它会把空指针交回）。 */
static bool
scaling_lists_usable(bool present, const StdVideoH265ScalingLists *lists)
{
   return !present || lists != NULL;
}

/* 两个参数集的缩放表是否带齐（H.265 规范 7.3.2.2.1：SPS 看
 * sps_scaling_list_data_present_flag、PPS 看 pps_scaling_list_data_present_flag；
 * scaling_list_enabled_flag 只决定用不用缩放表，为 1 而 data_present 为 0 时用缺省
 * 表、不要求 pScalingLists）。录制时的参数集核对与单测都用这一份。 */
bool
panvk_video_h265_scaling_lists_ok(const StdVideoH265SequenceParameterSet *sps,
                                  const StdVideoH265PictureParameterSet *pps)
{
   if (sps == NULL || pps == NULL)
      return false;
   return scaling_lists_usable(sps->flags.sps_scaling_list_data_present_flag,
                               sps->pScalingLists) &&
          scaling_lists_usable(pps->flags.pps_scaling_list_data_present_flag,
                               pps->pScalingLists);
}

/* 参考集列表指到 pReferenceSlots 之外的槽：换算把这一项写成 0xFF（"no reference
 * picture"），公共层按缺参考处理。应用给出的槽号应属于本帧的活动参考
 * （h265_decode.adoc 第 392～400 行），越出时写一行原因：列表名、槽号与本帧的参考
 * 项数。同类只写第一次，此后只计数，避免日志被重复行占满（背景知识：同一原因只写
 * 第一次）。 */
static void
warn_missing_refs(struct panvk_video_cmd_buffer *cmd,
                  const StdVideoDecodeH265PictureInfo *info,
                  const struct panvk_video_h265_slot *slots,
                  uint32_t slot_count)
{
   static const char *const names[3] = {
      "RefPicSetStCurrBefore",
      "RefPicSetStCurrAfter",
      "RefPicSetLtCurr",
   };
   const uint8_t *const lists[3] = {
      info->RefPicSetStCurrBefore,
      info->RefPicSetStCurrAfter,
      info->RefPicSetLtCurr,
   };
   static uint32_t count;
   uint32_t list = 0;
   uint32_t index = 0;
   uint32_t slot = 0;
   bool missing = false;
   uint32_t l;
   uint32_t i;

   for (l = 0; l < 3 && !missing; l++) {
      for (i = 0; i < H265_RPS_LIST_SIZE; i++) {
         const uint8_t entry = lists[l][i];
         bool present = false;
         uint32_t s;

         if (entry == (uint8_t)STD_VIDEO_H265_NO_REFERENCE_PICTURE)
            continue;
         for (s = 0; s < slot_count; s++) {
            if (slots[s].slot_index == (int32_t)entry) {
               present = true;
               break;
            }
         }
         if (!present) {
            list = l;
            index = i;
            slot = entry;
            missing = true;
            break;
         }
      }
   }

   if (!missing)
      return;

   /* 同一原因只写第一次，此后只计数。 */
   if (p_atomic_inc_return(&count) != 1)
      return;

   mesa_logw("panvk: video command buffer %p: H.265 %s[%u] names DPB slot %u, "
             "which is not in the frame's %u reference slots; the entry is "
             "recorded as no reference picture (0xFF)",
             (const void *)cmd, names[list], (unsigned)index, (unsigned)slot,
             (unsigned)slot_count);
}

bool
panvk_video_h265_record_translate(struct panvk_video_cmd_buffer *cmd,
                                  VkVideoSessionKHR video_session,
                                  const VkVideoDecodeInfoKHR *pDecodeInfo,
                                  struct panvk_video_cmd_translated *out,
                                  char *why, size_t why_size)
{
   struct vk_video_session *session = vk_video_session_from_handle(video_session);
   const VkVideoDecodeH265PictureInfoKHR *pic_info;
   const StdVideoDecodeH265PictureInfo *info;
   const StdVideoH265SequenceParameterSet *sps = NULL;
   const StdVideoH265PictureParameterSet *pps = NULL;
   const StdVideoH265ScalingLists *derived = NULL;
   struct panvk_video_h265_slot slots[H265_REF_LIST_SIZE];
   struct panvk_video_h265_input in;
   struct panvk_video_dec_params *params;
   uint32_t expected_bit_depth;
   uint32_t slot_count = 0;
   uint64_t total;
   void *block;
   char inner[96] = "";

   if (session == NULL || pDecodeInfo == NULL || out == NULL)
      return reject(why, why_size, "field=videoSession/decodeInfo value=NULL: "
                    "no session or decode info for the H.265 translate");

   if (session->op != VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR)
      return reject(why, why_size, "field=videoCodecOperation value=0x%x: the "
                    "session is not an H.265 decode session",
                    (unsigned)session->op);

   /* 会话的编码格式号决定位深增量：Main 是 8 位，Main 10 是 10 位（Main Still
    * Picture 用 Main 的号）。其它格式号不可能出现在 H.265 会话上。 */
   switch (((struct panvk_video_session *)session)->codec) {
   case PANVK_VIDEO_CODEC_H265_MAIN:
      expected_bit_depth = 0u;
      break;
   case PANVK_VIDEO_CODEC_H265_MAIN10:
      expected_bit_depth = 2u;
      break;
   default:
      return reject(why, why_size, "field=codec value=%u: the H.265 session "
                    "carries a codec that is neither Main nor Main 10",
                    (unsigned)((struct panvk_video_session *)session)->codec);
   }

   pic_info = vk_find_struct_const(pDecodeInfo->pNext,
                                   VIDEO_DECODE_H265_PICTURE_INFO_KHR);
   if (pic_info == NULL || pic_info->pStdPictureInfo == NULL)
      return reject(why, why_size, "field=pStdPictureInfo value=NULL: the "
                    "decode info carries no H.265 picture info");
   info = pic_info->pStdPictureInfo;

   /* SPS、PPS：维护 2 的内联参数优先（会话带 INLINE 位时）。内联结构里的 VPS
    * 不参与换算：DXVA_PicParams_HEVC 没有 VPS 的字段（um\dxva.h 的该结构从
    * PicWidthInMinCbsY 起，VPS 信息在 StdVideo 一侧只用于选择 SPS）。 */
   if (session->flags & VK_VIDEO_SESSION_CREATE_INLINE_SESSION_PARAMETERS_BIT_KHR) {
      const VkVideoDecodeH265InlineSessionParametersInfoKHR *inline_info =
         vk_find_struct_const(pDecodeInfo->pNext,
                              VIDEO_DECODE_H265_INLINE_SESSION_PARAMETERS_INFO_KHR);

      if (inline_info != NULL) {
         sps = inline_info->pStdSPS;
         pps = inline_info->pStdPPS;
      }
   }

   if (sps == NULL || pps == NULL) {
      const VkVideoSessionParametersKHR handle = cmd->coding.parameters;

      if (handle == VK_NULL_HANDLE)
         return reject(why, why_size, "field=videoSessionParameters "
                       "value=NULL: no H.265 session parameters are bound and "
                       "no inline parameter sets are given");

      const struct vk_video_session_parameters *params_obj =
         vk_video_session_parameters_from_handle(handle);

      if (sps == NULL)
         sps = find_sps(params_obj, info->pps_seq_parameter_set_id);
      if (pps == NULL)
         pps = find_pps(params_obj, info->pps_pic_parameter_set_id);
   }

   if (sps == NULL)
      return reject(why, why_size, "field=pps_seq_parameter_set_id value=%u: "
                    "no H.265 SPS with this id is bound to the session",
                    (unsigned)info->pps_seq_parameter_set_id);
   if (pps == NULL)
      return reject(why, why_size, "field=pps_pic_parameter_set_id value=%u: "
                    "no H.265 PPS with this id is bound to the session",
                    (unsigned)info->pps_pic_parameter_set_id);

   if (sps->sps_seq_parameter_set_id != info->pps_seq_parameter_set_id ||
       pps->pps_pic_parameter_set_id != info->pps_pic_parameter_set_id ||
       pps->pps_seq_parameter_set_id != info->pps_seq_parameter_set_id)
      return reject(why, why_size, "field=pps_pic_parameter_set_id value=%u: "
                    "the active PPS names SPS %u and PPS %u, but the picture "
                    "info names SPS %u and PPS %u",
                    (unsigned)pps->pps_pic_parameter_set_id,
                    (unsigned)pps->pps_seq_parameter_set_id,
                    (unsigned)pps->pps_pic_parameter_set_id,
                    (unsigned)info->pps_seq_parameter_set_id,
                    (unsigned)info->pps_pic_parameter_set_id);
   if (pps->sps_video_parameter_set_id != info->sps_video_parameter_set_id ||
       sps->sps_video_parameter_set_id != info->sps_video_parameter_set_id)
      return reject(why, why_size, "field=sps_video_parameter_set_id value=%u: "
                    "the active SPS and PPS name VPS %u and %u, but the "
                    "picture info names VPS %u",
                    (unsigned)(sps->sps_video_parameter_set_id),
                    (unsigned)sps->sps_video_parameter_set_id,
                    (unsigned)pps->sps_video_parameter_set_id,
                    (unsigned)info->sps_video_parameter_set_id);

   /* 缩放表：SPS 要看 sps_scaling_list_data_present_flag（H.265 规范 7.3.2.2.1：
    * 这一位为 0 时用缺省表，不要求带表；scaling_list_enabled_flag 只决定用不用
    * 缩放表）。PPS 的 pps_scaling_list_data_present_flag 同一语义。 */
   if (!panvk_video_h265_scaling_lists_ok(sps, pps))
      return reject(why, why_size, "field=pScalingLists value=NULL: a "
                    "parameter set enables its scaling matrix but carries no "
                    "scaling lists");

   /* 缩放表：PPS、SPS、缺省表的三个来源与回退规则都在运行时的这一函数里，次序是
    * 码流次序，与 DXVA 的 Qmatrix 相同；scaling_list_enabled_flag 为 0 时回 NULL
    * （此时不给矩阵，块里 qm_bytes 为 0）。 */
   vk_video_derive_h265_scaling_list(sps, pps, &derived);

   /* 槽表：参考按 pReferenceSlots 的次序，表面号取 slotIndex。
    * 每个参考的 pNext 上必须有 VkVideoDecodeH265DpbSlotInfoKHR（VUID 08228）。 */
   if (pDecodeInfo->referenceSlotCount > H265_REF_LIST_SIZE)
      return reject(why, why_size, "field=referenceSlotCount value=%u: the "
                    "DXVA H.265 reference list holds %u entries",
                    (unsigned)pDecodeInfo->referenceSlotCount,
                    (unsigned)H265_REF_LIST_SIZE);

   for (uint32_t i = 0; i < pDecodeInfo->referenceSlotCount; i++) {
      const VkVideoReferenceSlotInfoKHR *slot = &pDecodeInfo->pReferenceSlots[i];
      const VkVideoDecodeH265DpbSlotInfoKHR *dpb_info =
         vk_find_struct_const(slot->pNext, VIDEO_DECODE_H265_DPB_SLOT_INFO_KHR);

      if (dpb_info == NULL || dpb_info->pStdReferenceInfo == NULL)
         return reject(why, why_size, "field=pReferenceSlots[%u] value=%d: the "
                       "slot has no H.265 reference info", (unsigned)i,
                       (int)slot->slotIndex);

      slots[slot_count].slot_index = slot->slotIndex;
      slots[slot_count].info = dpb_info->pStdReferenceInfo;
      slot_count++;
   }

   /* setup 槽：有 DPB 槽信息的 VUID（08227）要求那里也带 H.265 参考信息；换算只
    * 用图像信息里的三个标志，这里仍按 VUID 核一遍。 */
   if (pDecodeInfo->pSetupReferenceSlot != NULL) {
      const VkVideoDecodeH265DpbSlotInfoKHR *dpb_info =
         vk_find_struct_const(pDecodeInfo->pSetupReferenceSlot->pNext,
                              VIDEO_DECODE_H265_DPB_SLOT_INFO_KHR);

      if (dpb_info == NULL || dpb_info->pStdReferenceInfo == NULL)
         return reject(why, why_size, "field=pSetupReferenceSlot value=%d: the "
                       "slot has no H.265 reference info",
                       (int)pDecodeInfo->pSetupReferenceSlot->slotIndex);
   }

   if (pDecodeInfo->srcBufferRange == 0u ||
       pDecodeInfo->srcBufferRange > UINT32_MAX)
      return reject(why, why_size, "field=srcBufferRange value=%llu: the DXVA "
                    "slice table holds 32-bit offsets, so the range must be "
                    "non-zero and below 4 GiB",
                    (unsigned long long)pDecodeInfo->srcBufferRange);

   memset(&in, 0, sizeof(in));
   in.pic_info = info;
   in.sps = sps;
   in.pps = pps;
   in.scaling = derived;
   in.expected_bit_depth = expected_bit_depth;
   in.max_dpb_slots = session->max_dpb_slots;
   in.has_setup = pDecodeInfo->pSetupReferenceSlot != NULL;
   in.setup_slot = in.has_setup ? pDecodeInfo->pSetupReferenceSlot->slotIndex : 0;
   in.ref_count = slot_count;
   in.refs = slots;
   in.slice_count = pic_info->sliceSegmentCount;
   in.slice_offsets = pic_info->pSliceSegmentOffsets;
   in.stream_bytes = pDecodeInfo->srcBufferRange;

   /* 参数块：先设头，四段偏移由 panvk_video_dec.h 的算式给出。 */
   {
      const struct panvk_video_dec_params head = {
         .codec = (uint32_t)((struct panvk_video_session *)session)->codec,
         .pic_bytes = (uint32_t)sizeof(DXVA_PicParams_HEVC),
         .qm_bytes = derived != NULL ? (uint32_t)sizeof(DXVA_Qmatrix_HEVC) : 0u,
         .huff_bytes = 0,
         .slice_size = (uint32_t)sizeof(DXVA_Slice_HEVC_Short),
         .slice_count = in.slice_count,
         .stream_bytes = in.stream_bytes,
      };

      total = panvk_video_dec_params_bytes(&head);
   }
   if (total > UINT32_MAX)
      return reject(why, why_size, "field=sliceSegmentCount value=%u: the "
                    "translated parameter block exceeds 4 GiB",
                    (unsigned)in.slice_count);

   block = panvk_video_cmd_alloc(cmd, (uint32_t)total);
   if (block == NULL)
      return reject(why, why_size, "field=translated value=%llu: no host "
                    "memory for the H.265 parameter block",
                    (unsigned long long)total);

   params = block;
   /* 头先清零：result（本帧的执行结局）由执行一侧写，录制时必须为 0（NONE）。 */
   memset(params, 0, sizeof(*params));
   params->codec = ((struct panvk_video_session *)session)->codec;
   params->pic_bytes = (uint32_t)sizeof(DXVA_PicParams_HEVC);
   params->qm_bytes = derived != NULL ? (uint32_t)sizeof(DXVA_Qmatrix_HEVC) : 0u;
   params->huff_bytes = 0;
   params->slice_size = (uint32_t)sizeof(DXVA_Slice_HEVC_Short);
   params->slice_count = in.slice_count;
   params->stream_bytes = in.stream_bytes;

   if (!panvk_video_h265_translate(
          &in,
          (DXVA_PicParams_HEVC *)panvk_video_dec_params_at(
             params, panvk_video_dec_params_pic_offset(params)),
          derived != NULL
             ? (DXVA_Qmatrix_HEVC *)panvk_video_dec_params_at(
                  params, panvk_video_dec_params_qm_offset(params))
             : NULL,
          (DXVA_Slice_HEVC_Short *)panvk_video_dec_params_at(
             params, panvk_video_dec_params_slice_offset(params)),
          inner, sizeof(inner))) {
      /* 换算拒绝：命令缓冲的分配器归命令池，这块仍随记录一起释放；记录被标为
       * 不合格，不提交。 */
      return reject(why, why_size, "%s", inner);
   }

   warn_missing_refs(cmd, info, slots, slot_count);

   out->data = block;
   out->size = (uint32_t)total;
   return true;
}
