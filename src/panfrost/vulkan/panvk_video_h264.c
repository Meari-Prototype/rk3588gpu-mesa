/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-DEC

/*
 * panvk_video_h264.c --
 *     H.264 解码参数的换算：Vulkan 的 StdVideo 结构与 DPB 槽表 → DXVA 的
 *     DXVA_PicParams_H264、DXVA_Qmatrix_H264、DXVA_Slice_H264_Short。
 *
 *     公共层（src/rockchip/vcore 的 VideoCoreDecEndFrame）与寄存器库
 *     （vcodec_h264.h）只收 DXVA 结构，因此换算在录制时做完：
 *     panvk_video_cmd.c 的 vkCmdDecodeVideoKHR 按 pNext 链上的格式结构选到本文件的
 *     panvk_video_h264_record_translate，后者取会话参数、推出缩放表、把换算结果
 *     按 panvk_video_dec.h 的四段算式放进命令记录。
 *
 *     换算本身是纯函数 panvk_video_h264_translate：只读 StdVideo 结构与槽表，
 *     不碰会话、命令缓冲与内核，单测直接传入 vcodec_h264_vectors_data.h 的真实帧。
 *
 *     字段来源以 FFmpeg 的同一解析器两侧为准：
 *       · StdVideo 一侧：vulkan_h264.c 的 vk_h264_start_frame（当前图像与参考）、
 *         vk_h264_decode_slice（frame_num、idr_pic_id、is_intra、片偏移）、
 *         set_sps 与 set_pps（SPS、PPS 的每个成员）；
 *       · DXVA 一侧：dxva2_h264.c 的 ff_dxva2_h264_fill_picture_parameters（图像
 *         参数）、ff_dxva2_h264_fill_scaling_lists（量化矩阵）、fill_slice_short
 *         （片表）；
 *       · 两处对同一语法元素的写法不同时以 H.264 规范的定义为准，差异逐项写在
 *         panvk_video_h264_translate 的注释里。
 *
 *     范围：本实现报 H.264 的 Baseline（Constrained Baseline）、Main、High 三个
 *     profile，收 4:2:0 与单色（4:0:0）两种色度、8 位与 10 位两种位深（单色只在
 *     8 位），因此换算收 chroma_format_idc 为 0 或 1、两个位深为 0 或 2 且相同的
 *     参数集，4:2:2（2）与 4:4:4（3）仍拒绝（寄存器库同一口径；解码单元的 4:2:2
 *     输出本实现没接）。Vulkan 的 PPS 结构没有 FMO（slice group）的字段，DXVA 的
 *     num_slice_groups_minus1、slice_group_map_type 恒为 0；应用也无法表达打开的
 *     FMO。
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

#include "panvk_video.h"
#include "panvk_video_cmd.h"
#include "panvk_video_dec.h"

/* ------------------------------------------------------------------ */
/* 纯换算函数的接口                                                     */
/* ------------------------------------------------------------------ */

/* 一个 DPB 槽：表面号与该槽的
 * StdVideoDecodeH264ReferenceInfo。info 是应用给的 VkVideoDecodeH264DpbSlotInfoKHR
 * 上的 pStdReferenceInfo，录制时已拷进本记录（调用方保证只在本帧有效期内使用）。
 *
 * 本接口没有单独的头文件：换算只在本文件实现，单测里有一份逐字段相同的定义
 * （接口窄，两处必须同步修改）。 */
struct panvk_video_h264_slot {
   int32_t slot_index;
   const StdVideoDecodeH264ReferenceInfo *info;
};

/* 纯换算函数的输入：格式自己的 StdVideo 结构、槽表与片表。scaling 是已按
 * vk_video_derive_h264_scaling_list（含 SPS、PPS 回退）推出的八张表，次序为码流
 * 次序。stream_bytes 是这一帧的码流范围（VkVideoDecodeInfoKHR::srcBufferRange），
 * slice_offsets 是相对这个范围起点的片起点（VkVideoDecodeH264PictureInfoKHR::
 * pSliceOffsets），码流拷贝从 srcBufferOffset 起，因此偏移不变。 */
struct panvk_video_h264_input {
   const StdVideoDecodeH264PictureInfo *pic_info;
   const StdVideoH264SequenceParameterSet *sps;
   const StdVideoH264PictureParameterSet *pps;
   const StdVideoH264ScalingLists *scaling;
   /* 会话的 maxDpbSlots：没有 setup 槽时当前图像的表面号取它 */
   uint32_t max_dpb_slots;
   bool has_setup;
   int32_t setup_slot;
   uint32_t ref_count;
   const struct panvk_video_h264_slot *refs;
   uint32_t slice_count;
   const uint32_t *slice_offsets;
   uint32_t stream_bytes;
};

/* 纯换算函数。成功时把三种 DXVA 结构写到 pic、qm 与 slices（slices 至少
 * in->slice_count 项），回 true。拒绝时回 false，why 里写一行英文原因（含对象、字段
 * 与取值）。调用方先把 pic、qm、slices 清零或按本函数覆盖全部字段，本函数不读入参
 * 里的旧内容。 */
bool
panvk_video_h264_translate(const struct panvk_video_h264_input *in,
                           DXVA_PicParams_H264 *pic, DXVA_Qmatrix_H264 *qm,
                           DXVA_Slice_H264_Short *slices,
                           char *why, size_t why_size);

/* 记录时的换算钩子：panvk_video_cmd_translate_fn 的一份。
 *
 * 它从会话参数（或维护 2 的内联参数集）取 SPS、PPS，推出缩放表，建槽表，然后经
 * panvk_video_cmd_alloc 按 panvk_video_dec.h 的四段算式申请参数块并调用纯函数。
 * 拒绝时 why 写一行原因，记录由 panvk_video_cmd.c 标为不合格。 */
bool
panvk_video_h264_record_translate(struct panvk_video_cmd_buffer *cmd,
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

/* 一个 7 位的 DXVA 图像项：低 7 位是槽号，bit7 是 AssociatedFlag（长期参考标志，
 * 当前图像时是底场标志）。FFmpeg 的 fill_picture_entry（dxva2_h264.c）写同一格式：
 * index | (flag << 7)。 */
static void
fill_picture_entry(DXVA_PicEntry_H264 *entry, uint32_t slot, uint32_t flag)
{
   entry->Index7Bits = (UCHAR)(slot & 0x7Fu);
   entry->AssociatedFlag = (UCHAR)(flag & 0x1u);
}

/* ------------------------------------------------------------------ */
/* 纯换算                                                               */
/* ------------------------------------------------------------------ */

/*
 * 逐字段来源。左边是本函数写的 DXVA 字段，右边两列分别是 FFmpeg 两侧填同一语法
 * 元素的函数：vulkan_h264.c 把应用参数写成 StdVideo（set_sps、set_pps、
 * vk_h264_start_frame、vk_h264_fill_pict），dxva2_h264.c 从同一解析器的内部结构
 * 写成 DXVA（ff_dxva2_h264_fill_picture_parameters、fill_slice_short、
 * ff_dxva2_h264_fill_scaling_lists）。这样每一对的语义逐项对照过。
 *
 *   wFrameWidthInMbsMinus1
 *       ← sps->pic_width_in_mbs_minus1（set_sps 写 pic_width_in_mbs_minus1）；
 *         ff_dxva2_h264_fill_picture_parameters 写 h->mb_width - 1，同一值。
 *   wFrameHeightInMbsMinus1
 *       ← frame_mbs_only_flag 为 1 时取 sps->pic_height_in_map_units_minus1，
 *         为 0（场图像或 MBAFF）时取
 *         (2 - frame_mbs_only_flag) * (pic_height_in_map_units_minus1 + 1) - 1。
 *         依据：DXVA 的该字段是"含本图像的帧的宏块行数减 1"（dxva.h 的字段注释；
 *         d3d12_video_dec_h264.cpp 的 d3d12_video_decoder_get_frame_info_h264
 *         把帧高按 2 - frame_mbs_only_flag 折半，说明字段含两场）；
 *         vcodec_h264_pps.c 的 map_unit_height 按 frame_mbs_only_flag 把该字段
 *         折半成 PicHeightInMapUnits；ff_dxva2_h264_fill_picture_parameters
 *         （dxva2_h264.c）写 h->mb_height - 1，而 h264_ps.c 的
 *         mb_height 已乘 (2 - frame_mbs_only_flag)，h264_slice.c 原样取到
 *         h->mb_height。
 *   CurrPic
 *       ← 表面号取 setup 槽的 slotIndex（没有 setup 时取 maxDpbSlots，设计判断
 *         第 3 条）；AssociatedFlag 取 pic_info->flags.bottom_field_flag
 *         （vk_h264_start_frame 按 picture_structure 写 bottom_field_flag）；同一
 *         函数用 ff_dxva2_get_surface_index 与 PICT_BOTTOM_FIELD 写同一格式。
 *   num_ref_frames
 *       ← sps->max_num_ref_frames（set_sps）；ff_dxva2_h264_fill_picture_parameters写 sps->ref_frame_count。
 *   wBitFields 的十六位（逐位给出）
 *       bit0  field_pic_flag
 *             ← pic_info->flags.field_pic_flag（vk_h264_start_frame）；
 *               ff_dxva2_h264_fill_picture_parameters用 h->picture_structure != PICT_FRAME。
 *       bit1  MbaffFrameFlag
 *             ← sps->flags.mb_adaptive_frame_field_flag 且不是场图像（set_sps 写
 *               mb_adaptive_frame_field_flag）；ff_dxva2_h264_fill_picture_parameters写 sps->mb_aff &&
 *               picture_structure == PICT_FRAME。
 *       bit2  residual_colour_transform_flag
 *             ← sps->flags.separate_colour_plane_flag（set_sps 从
 *               residual_color_transform_flag 写）；ff_dxva2_h264_fill_picture_parameters写同一成员。
 *       bit3  sp_for_switch_flag
 *             ← 恒 0；ff_dxva2_h264_fill_picture_parameters注释里写明 FFmpeg 不实现（写 0）。
 *       bit4-5 chroma_format_idc
 *             ← sps->chroma_format_idc（set_sps）；ff_dxva2_h264_fill_picture_parameters写 sps->chroma_format_idc。
 *       bit6  RefPicFlag
 *             ← pic_info->flags.is_reference（vk_h264_start_frame 从 nal_ref_idc
 *               写 is_reference）；ff_dxva2_h264_fill_picture_parameters写 h->nal_ref_idc != 0。
 *       bit7  constrained_intra_pred_flag
 *             ← pps->flags.constrained_intra_pred_flag（set_pps）；ff_dxva2_h264_fill_picture_parameters写
 *               pps->constrained_intra_pred。
 *       bit8  weighted_pred_flag
 *             ← pps->flags.weighted_pred_flag（set_pps）；ff_dxva2_h264_fill_picture_parameters写 pps->weighted_pred。
 *       bit9-10 weighted_bipred_idc
 *             ← pps->weighted_bipred_idc（set_pps）；ff_dxva2_h264_fill_picture_parameters写 pps->weighted_bipred_idc。
 *       bit11 MbsConsecutiveFlag
 *             ← 恒 1；ff_dxva2_h264_fill_picture_parameters写常量 1。
 *       bit12 frame_mbs_only_flag
 *             ← sps->flags.frame_mbs_only_flag（set_sps）；ff_dxva2_h264_fill_picture_parameters写同一成员。
 *       bit13 transform_8x8_mode_flag
 *             ← pps->flags.transform_8x8_mode_flag（set_pps）；ff_dxva2_h264_fill_picture_parameters写
 *               pps->transform_8x8_mode。
 *       bit14 MinLumaBipredSize8x8Flag
 *             ← sps->level_idc >= STD_VIDEO_H264_LEVEL_IDC_3_1；ff_dxva2_h264_fill_picture_parameters写
 *               sps->level_idc >= 31（set_sps 的 level_idc 是 H.264 的十进值，
 *               StdVideo 的枚举按 1.0、1.1……6.2 顺序递增，3_1 是第 8 项）。
 *       bit15 IntraPicFlag
 *             ← pic_info->flags.is_intra（vk_h264_decode_slice 在发现非 I/SI 片时
 *               清掉）；ff_dxva2_h264_fill_picture_parameters先写 1，dxva2_h264_decode_slice 发现非 I 片时清 0，
 *               等价于"所有片都是 I/SI"。
 *   bit_depth_luma_minus8
 *       ← sps->bit_depth_luma_minus8（set_sps）；ff_dxva2_h264_fill_picture_parameters写 sps->bit_depth_luma - 8。
 *   bit_depth_chroma_minus8
 *       ← sps->bit_depth_chroma_minus8（set_sps）；ff_dxva2_h264_fill_picture_parameters写
 *         sps->bit_depth_chroma - 8。
 *   Reserved16Bits
 *       ← 恒 3（同 MPP 与 ff_dxva2_h264_fill_picture_parameters 的缺省写法；
 *         该字段不参与寄存器计算，vcodec_h264_test.c 核过取 0 与非 0 输出相同）。
 *   StatusReportFeedbackNumber
 *       ← 恒 1。ff_dxva2_h264_fill_picture_parameters每次递增（1 + report_id++），该值不进寄存器库；单测的往返
 *         把它列为例外。
 *   RefFrameList[16]
 *       ← 按 pReferenceSlots 的次序，低 7 位是 slotIndex，bit7 是
 *         StdVideoDecodeH264ReferenceInfo::flags.used_for_long_term_reference；
 *         没有参考的项写 0xFF。vk_h264_fill_pict 用 hp->slot 与 pic->long_ref 写
 *         同样的两个字段，ff_dxva2_h264_fill_picture_parameters用 ff_dxva2_get_surface_index 与 r->long_ref。
 *   CurrFieldOrderCnt[2]
 *       ← pic_info->PicOrderCnt[2]（vk_h264_start_frame 从 field_poc[0]、[1] 写）：
 *         帧图像两项都取；场图像只取本场的那一项，另一项写 0。ff_dxva2_h264_fill_picture_parameters在
 *         picture_structure 含该场时写对应的 field_poc，否则写 0。
 *   FieldOrderCntList[16][2]
 *       ← 每个参考的 StdVideoDecodeH264ReferenceInfo::PicOrderCnt[0]（顶场）与 [1]
 *         （底场）；参考的两个场标志都为 0（帧参考）时两项都取，只有一场时另一项
 *         写 0。vk_h264_fill_pict 按 is_field 与 picture_structure 写两个场标志；
 *         ff_dxva2_h264_fill_picture_parameters按 r->reference 的 PICT_TOP_FIELD/PICT_BOTTOM_FIELD 写两项。
 *   pic_init_qs_minus26
 *       ← pps->pic_init_qs_minus26（set_pps 写 init_qs - 26 - 6 * 位深增量）；
 *         ff_dxva2_h264_fill_picture_parameters写 pps->init_qs - 26。两者在 8 位时相等；本实现只报 8 位 profile，
 *         非 0 位深在下方拒绝。
 *   chroma_qp_index_offset
 *       ← pps->chroma_qp_index_offset（set_pps）；ff_dxva2_h264_fill_picture_parameters写
 *         pps->chroma_qp_index_offset[0]。
 *   second_chroma_qp_index_offset
 *       ← pps->second_chroma_qp_index_offset（set_pps）；ff_dxva2_h264_fill_picture_parameters写
 *         pps->chroma_qp_index_offset[1]。
 *   ContinuationFlag
 *       ← 恒 1；ff_dxva2_h264_fill_picture_parameters写常量 1。
 *   pic_init_qp_minus26
 *       ← pps->pic_init_qp_minus26（set_pps 写 init_qp - 26 - 6 * 位深增量）；
 *         ff_dxva2_h264_fill_picture_parameters写 pps->init_qp - 26。8 位时相等。
 *   num_ref_idx_l0_active_minus1
 *       ← pps->num_ref_idx_l0_default_active_minus1（set_pps 写 ref_count[0] - 1）；
 *         ff_dxva2_h264_fill_picture_parameters写 pps->ref_count[0] - 1（Vulkan 的成员本身就是 minus1）。
 *   num_ref_idx_l1_active_minus1
 *       ← pps->num_ref_idx_l1_default_active_minus1（set_pps 写 ref_count[1] - 1）；
 *         ff_dxva2_h264_fill_picture_parameters写 pps->ref_count[1] - 1。
 *   Reserved8BitsA
 *       ← 恒 0；ff_dxva2_h264_fill_picture_parameters写 0。
 *   FrameNumList[16]
 *       ← 每个参考的 StdVideoDecodeH264ReferenceInfo::FrameNum（vk_h264_fill_pict
 *         对长期参考写 pic_id、短期参考写 frame_num）；ff_dxva2_h264_fill_picture_parameters写
 *         r->long_ref ? r->pic_id : r->frame_num。
 *   UsedForReferenceFlags
 *       ← 每个参考两位：bit2i 顶场、bit2i+1 底场。参考的场标志都未置（帧参考）
 *         时两位都置；只置一场时只置那一位。vk_h264_fill_pict 按 PICT_TOP_FIELD/
 *         PICT_BOTTOM_FIELD 写两个场标志；ff_dxva2_h264_fill_picture_parameters按 r->reference 的同两位写。
 *   NonExistingFrameFlags
 *       ← 每个参考一位：Bit i 取
 *         StdVideoDecodeH264ReferenceInfo::flags.is_non_existing（vk_h264_fill_pict
 *         从 pic->invalid_gap 写）；ff_dxva2_h264_fill_picture_parameters不写这一项（恒 0，MPP 同），
 *         vcodec_h264_rps.c 按 (NonExistingFrameFlags >> i) & 1 读。
 *   frame_num
 *       ← pic_info->frame_num（vk_h264_decode_slice 写）；ff_dxva2_h264_fill_picture_parameters写
 *         h->poc.frame_num。
 *   log2_max_frame_num_minus4
 *       ← sps->log2_max_frame_num_minus4（set_sps 写 log2_max_frame_num - 4）；
 *         ff_dxva2_h264_fill_picture_parameters写同一成员。
 *   pic_order_cnt_type
 *       ← sps->pic_order_cnt_type（set_sps）；ff_dxva2_h264_fill_picture_parameters写 sps->poc_type。
 *   log2_max_pic_order_cnt_lsb_minus4
 *       ← pic_order_cnt_type 为 0 时取 sps->log2_max_pic_order_cnt_lsb_minus4
 *         （set_sps 写 log2_max_poc_lsb - 4，其他类型写 0）；ff_dxva2_h264_fill_picture_parameters只在
 *         poc_type 为 0 时写，其他类型留 0（下面清零后按零点）。
 *   delta_pic_order_always_zero_flag
 *       ← pic_order_cnt_type 为 1 时取 sps->flags.delta_pic_order_always_zero_flag
 *         （set_sps）；ff_dxva2_h264_fill_picture_parameters只在 poc_type 为 1 时写。
 *   direct_8x8_inference_flag
 *       ← sps->flags.direct_8x8_inference_flag（set_sps）；ff_dxva2_h264_fill_picture_parameters写同一成员。
 *   entropy_coding_mode_flag
 *       ← pps->flags.entropy_coding_mode_flag（set_pps）；ff_dxva2_h264_fill_picture_parameters写 pps->cabac。
 *   pic_order_present_flag
 *       ← pps->flags.bottom_field_pic_order_in_frame_present_flag（set_pps 写
 *         pic_order_present）；ff_dxva2_h264_fill_picture_parameters写 pps->pic_order_present。
 *   num_slice_groups_minus1、slice_group_map_type、slice_group_change_rate_minus1
 *       ← 恒 0。Vulkan 的 StdVideoH264PictureParameterSet 没有 FMO 的三个字段；
 *         ff_dxva2_h264_fill_picture_parameters写 pps->slice_group_count - 1、pps->mb_slice_group_map_type 与
 *         0（注释里写明未实现）。SliceGroupMap 同样留 0。
 *   deblocking_filter_control_present_flag
 *       ← pps->flags.deblocking_filter_control_present_flag（set_pps 写
 *         deblocking_filter_parameters_present）；ff_dxva2_h264_fill_picture_parameters写同一成员。
 *   redundant_pic_cnt_present_flag
 *       ← pps->flags.redundant_pic_cnt_present_flag（set_pps）；ff_dxva2_h264_fill_picture_parameters写同一成员。
 *   Reserved8BitsB
 *       ← 恒 0；ff_dxva2_h264_fill_picture_parameters写 0。
 *
 * Qmatrix：bScalingLists4x4[6][16] 逐元素取 in->scaling 的 6 份 4×4 表；
 * bScalingLists8x8[2][64] 只取 in->scaling 6 份 8×8 表中的 [0]（Intra Y）与
 * [1]（Inter Y），其余四份 DXVA 没有位置（见函数内的注释）。
 * vk_video_derive_h264_scaling_list 已含 SPS、PPS 回退，次序是码流次序；
 * ff_dxva2_h264_fill_scaling_lists 从 pps 的推导表按 ff_zigzag_scan /
 * ff_zigzag_direct 写成同一次序。
 *
 * 片表：BSNALunitDataLocation 取 pSliceOffsets[i]（vulkan_h264.c 的
 * vk_h264_decode_slice → ff_vk_decode_add_slice 写 NAL 起点，码流缓冲里是 Annex B
 * 起始码），SliceBytesInBuffer 是相邻偏移之差、最后一片是范围减最后偏移
 * （fill_slice_short 写 position 与 size），wBadSliceChopping 恒 0（ff_dxva2_h264_fill_picture_parameters）。
 */
bool
panvk_video_h264_translate(const struct panvk_video_h264_input *in,
                           DXVA_PicParams_H264 *pic, DXVA_Qmatrix_H264 *qm,
                           DXVA_Slice_H264_Short *slices,
                           char *why, size_t why_size)
{
   const StdVideoDecodeH264PictureInfo *info;
   const StdVideoH264SequenceParameterSet *sps;
   const StdVideoH264PictureParameterSet *pps;
   const StdVideoH264ScalingLists *lists;
   uint32_t cur_slot;
   uint32_t i;
   uint32_t wbits = 0;

   if (in == NULL || pic == NULL || qm == NULL || slices == NULL)
      return reject(why, why_size, "field=pic/qm/slices value=NULL: the H.264 "
                    "translate input or one of its outputs is empty");

   info = in->pic_info;
   sps = in->sps;
   pps = in->pps;
   lists = in->scaling;
   if (info == NULL || sps == NULL || pps == NULL || lists == NULL)
      return reject(why, why_size, "field=picInfo/sps/pps/scaling value=NULL: "
                    "the H.264 picture info, SPS, PPS or the derived scaling "
                    "lists are missing");

   /* 色度 4:2:0 与单色收，4:2:2 与 4:4:4 拒绝；位深 8 与 10 收，两个必须相同，
    * 单色只在 8 位（与寄存器库 vcodec_h264_pps.c 的检查同一口径）。 */
   if (sps->chroma_format_idc != STD_VIDEO_H264_CHROMA_FORMAT_IDC_420 &&
       sps->chroma_format_idc != STD_VIDEO_H264_CHROMA_FORMAT_IDC_MONOCHROME)
      return reject(why, why_size, "field=chroma_format_idc value=%u: only "
                    "4:2:0 and 4:0:0 are decoded (4:2:2 and 4:4:4 are not)",
                    (unsigned)sps->chroma_format_idc);
   if (sps->bit_depth_luma_minus8 != sps->bit_depth_chroma_minus8)
      return reject(why, why_size, "field=bit_depth_luma_minus8 value=%u "
                    "field=bit_depth_chroma_minus8 value=%u: the two bit depths "
                    "must be equal",
                    (unsigned)sps->bit_depth_luma_minus8,
                    (unsigned)sps->bit_depth_chroma_minus8);
   if (sps->bit_depth_luma_minus8 != 0u && sps->bit_depth_luma_minus8 != 2u)
      return reject(why, why_size, "field=bit_depth_luma_minus8 value=%u: only "
                    "8-bit and 10-bit are decoded",
                    (unsigned)sps->bit_depth_luma_minus8);
   if (sps->chroma_format_idc == STD_VIDEO_H264_CHROMA_FORMAT_IDC_MONOCHROME &&
       sps->bit_depth_luma_minus8 != 0u)
      return reject(why, why_size, "field=bit_depth_luma_minus8 value=%u: a "
                    "monochrome H.264 stream is 8-bit only",
                    (unsigned)sps->bit_depth_luma_minus8);
   if ((uint32_t)sps->pic_order_cnt_type > STD_VIDEO_H264_POC_TYPE_2)
      return reject(why, why_size, "field=pic_order_cnt_type value=%u: not a "
                    "defined POC type", (unsigned)sps->pic_order_cnt_type);
   /* 解码会话允许 maxDpbSlots 为 0（只用输出图像、不建 DPB 的全帧内会话）；
    * 有 setup 槽或参考槽时仍由 [0, maxDpbSlots) 的范围核对拒绝。7 位表面号的
    * 上限照旧。 */
   if (in->max_dpb_slots > 0x7Fu)
      return reject(why, why_size, "field=maxDpbSlots value=%u: the DXVA surface "
                    "number holds 7 bits",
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

   if (in->ref_count > 16u)
      return reject(why, why_size, "field=referenceSlotCount value=%u: the "
                    "DXVA reference list holds 16 entries",
                    (unsigned)in->ref_count);
   if (in->ref_count != 0u && in->refs == NULL)
      return reject(why, why_size, "field=pReferenceSlots value=NULL: the "
                    "reference count is %u", (unsigned)in->ref_count);
   for (i = 0; i < in->ref_count; i++) {
      if (in->refs[i].info == NULL)
         return reject(why, why_size, "field=referenceSlotCount[%u] "
                       "value=NULL: the slot has no H.264 reference info",
                       (unsigned)i);
      if (!panvk_video_cmd_slot_in_range(in->refs[i].slot_index,
                                         in->max_dpb_slots))
         return reject(why, why_size, "field=referenceSlotCount[%u].slotIndex "
                       "value=%d: the slot is outside [0, %u)", (unsigned)i,
                       (int)in->refs[i].slot_index, (unsigned)in->max_dpb_slots);
   }

   if (in->slice_count == 0u || in->slice_offsets == NULL || in->stream_bytes == 0u)
      return reject(why, why_size, "field=sliceCount value=%u "
                    "field=srcBufferRange value=%u: a frame needs a non-empty "
                    "bitstream range and at least one slice",
                    (unsigned)in->slice_count, (unsigned)in->stream_bytes);
   for (i = 0; i < in->slice_count; i++) {
      const uint32_t off = in->slice_offsets[i];

      if (off >= in->stream_bytes)
         return reject(why, why_size, "field=pSliceOffsets[%u] value=%u: the "
                       "slice start is at or past the bitstream range %u",
                       (unsigned)i, (unsigned)off,
                       (unsigned)in->stream_bytes);
      if (i != 0u && off <= in->slice_offsets[i - 1u])
         return reject(why, why_size, "field=pSliceOffsets[%u] value=%u: the "
                       "slice start is not after the previous start %u",
                       (unsigned)i, (unsigned)off,
                       (unsigned)in->slice_offsets[i - 1u]);
   }

   /* 图像参数。先清零：保留字段与 SliceGroupMap 保持 0。 */
   memset(pic, 0, sizeof(*pic));
   pic->wFrameWidthInMbsMinus1 = (USHORT)sps->pic_width_in_mbs_minus1;
   /* DXVA 的 wFrameHeightInMbsMinus1 是含本图像的帧的宏块行数减 1：frame_mbs_only
    * 为 1 时等于 map unit 数减 1，为 0（场 / MBAFF）时两场各占 map unit 行，帧高
    * 是 map unit 数的两倍。 */
   pic->wFrameHeightInMbsMinus1 = (USHORT)(
      (uint64_t)(2u - ((uint32_t)sps->flags.frame_mbs_only_flag & 1u)) *
         ((uint64_t)sps->pic_height_in_map_units_minus1 + 1u) - 1u);
   fill_picture_entry(&pic->CurrPic, cur_slot,
                      info->flags.bottom_field_flag);
   pic->num_ref_frames = (UCHAR)sps->max_num_ref_frames;

   wbits |= (uint32_t)(info->flags.field_pic_flag & 1u) << 0;
   wbits |= (uint32_t)((sps->flags.mb_adaptive_frame_field_flag &&
                        !info->flags.field_pic_flag) ? 1u : 0u) << 1;
   wbits |= (uint32_t)(sps->flags.separate_colour_plane_flag & 1u) << 2;
   /* bit3 sp_for_switch_flag：FFmpeg 两侧都不实现，写 0。 */
   wbits |= (((uint32_t)sps->chroma_format_idc) & 3u) << 4;
   wbits |= (uint32_t)(info->flags.is_reference & 1u) << 6;
   wbits |= (uint32_t)(pps->flags.constrained_intra_pred_flag & 1u) << 7;
   wbits |= (uint32_t)(pps->flags.weighted_pred_flag & 1u) << 8;
   wbits |= (((uint32_t)pps->weighted_bipred_idc) & 3u) << 9;
   wbits |= 1u << 11;
   wbits |= (uint32_t)(sps->flags.frame_mbs_only_flag & 1u) << 12;
   wbits |= (uint32_t)(pps->flags.transform_8x8_mode_flag & 1u) << 13;
   wbits |= (uint32_t)(sps->level_idc >= STD_VIDEO_H264_LEVEL_IDC_3_1) << 14;
   wbits |= (uint32_t)(info->flags.is_intra & 1u) << 15;
   pic->wBitFields = (USHORT)wbits;

   pic->bit_depth_luma_minus8 = (UCHAR)sps->bit_depth_luma_minus8;
   pic->bit_depth_chroma_minus8 = (UCHAR)sps->bit_depth_chroma_minus8;
   pic->Reserved16Bits = 3;
   pic->StatusReportFeedbackNumber = 1;

   /* 参考表：按 pReferenceSlots 的次序，没有参考的项写 0xFF。 */
   for (i = 0; i < 16u; i++) {
      if (i < in->ref_count) {
         const StdVideoDecodeH264ReferenceInfo *ref = in->refs[i].info;
         const uint32_t top = ref->flags.top_field_flag & 1u;
         const uint32_t bottom = ref->flags.bottom_field_flag & 1u;
         /* 两个场标志都未置表示帧参考，两个场都参与参考。 */
         const uint32_t frame = (top == 0u && bottom == 0u);

         fill_picture_entry(&pic->RefFrameList[i],
                            (uint32_t)in->refs[i].slot_index,
                            ref->flags.used_for_long_term_reference);
         if (top != 0u || frame)
            pic->FieldOrderCntList[i][0] = ref->PicOrderCnt[0];
         if (bottom != 0u || frame)
            pic->FieldOrderCntList[i][1] = ref->PicOrderCnt[1];
         pic->FrameNumList[i] = ref->FrameNum;
         pic->UsedForReferenceFlags |=
            ((top != 0u || frame) ? 1u : 0u) << (2u * i);
         pic->UsedForReferenceFlags |=
            ((bottom != 0u || frame) ? 2u : 0u) << (2u * i);
         if (ref->flags.is_non_existing)
            pic->NonExistingFrameFlags |= (USHORT)(1u << i);
      } else {
         pic->RefFrameList[i].bPicEntry = 0xFFu;
      }
   }

   /* 当前图像的两场 POC：帧图像取两项；场图像只取本场的一项，另一项为 0。 */
   if (!info->flags.field_pic_flag) {
      pic->CurrFieldOrderCnt[0] = info->PicOrderCnt[0];
      pic->CurrFieldOrderCnt[1] = info->PicOrderCnt[1];
   } else if (info->flags.bottom_field_flag) {
      pic->CurrFieldOrderCnt[1] = info->PicOrderCnt[1];
   } else {
      pic->CurrFieldOrderCnt[0] = info->PicOrderCnt[0];
   }

   pic->pic_init_qs_minus26 = pps->pic_init_qs_minus26;
   pic->chroma_qp_index_offset = pps->chroma_qp_index_offset;
   pic->second_chroma_qp_index_offset = pps->second_chroma_qp_index_offset;
   pic->ContinuationFlag = 1;
   pic->pic_init_qp_minus26 = pps->pic_init_qp_minus26;
   pic->num_ref_idx_l0_active_minus1 = pps->num_ref_idx_l0_default_active_minus1;
   pic->num_ref_idx_l1_active_minus1 = pps->num_ref_idx_l1_default_active_minus1;
   pic->Reserved8BitsA = 0;
   pic->frame_num = info->frame_num;
   pic->log2_max_frame_num_minus4 = sps->log2_max_frame_num_minus4;
   pic->pic_order_cnt_type = (UCHAR)sps->pic_order_cnt_type;
   if (sps->pic_order_cnt_type == STD_VIDEO_H264_POC_TYPE_0)
      pic->log2_max_pic_order_cnt_lsb_minus4 =
         sps->log2_max_pic_order_cnt_lsb_minus4;
   else if (sps->pic_order_cnt_type == STD_VIDEO_H264_POC_TYPE_1)
      pic->delta_pic_order_always_zero_flag =
         sps->flags.delta_pic_order_always_zero_flag;
   pic->direct_8x8_inference_flag = sps->flags.direct_8x8_inference_flag;
   pic->entropy_coding_mode_flag = pps->flags.entropy_coding_mode_flag;
   pic->pic_order_present_flag =
      pps->flags.bottom_field_pic_order_in_frame_present_flag;
   /* num_slice_groups_minus1、slice_group_map_type 与 SliceGroupMap 保持 0：
    * Vulkan 的 PPS 结构没有 FMO 字段（见文件头）。 */
   pic->deblocking_filter_control_present_flag =
      pps->flags.deblocking_filter_control_present_flag;
   pic->redundant_pic_cnt_present_flag =
      pps->flags.redundant_pic_cnt_present_flag;
   pic->Reserved8BitsB = 0;
   pic->slice_group_change_rate_minus1 = 0;

   /* 量化矩阵：输入已是推导后的码流次序，逐元素照抄。份数一律取 DXVA 数组的
    * 大小，不取 StdVideo 的常量：两边份数不同，按 StdVideo 的份数写会越过
    * DXVA_Qmatrix_H264 的末尾。
    *   - 4×4：两边都是 6 份（Intra Y/Cb/Cr、Inter Y/Cb/Cr），照抄。
    *   - 8×8：StdVideo 有 6 份（H.264 表 7-2 的次序：Intra Y、Inter Y、Intra Cb、
    *     Inter Cb、Intra Cr、Inter Cr），DXVA 只有 2 份
    *     [64]]，即 Intra Y 与
    *     Inter Y，取 StdVideo 的 [0]、[1]。其余四份是 4:4:4 的色度 8×8 表，DXVA
    *     没有位置。Intel 解码器同样只取这两份
    *     [参考: src/intel/vulkan/genX_cmd_video.c:1152-1164 AVC_8x8_Intra_MATRIX
    *     取 ScalingList8x8[0]，AVC_8x8_Inter_MATRIX 取 ScalingList8x8[1]]。 */
   for (i = 0; i < ARRAY_SIZE(qm->bScalingLists4x4); i++)
      memcpy(qm->bScalingLists4x4[i], lists->ScalingList4x4[i],
             sizeof(qm->bScalingLists4x4[i]));
   for (i = 0; i < ARRAY_SIZE(qm->bScalingLists8x8); i++)
      memcpy(qm->bScalingLists8x8[i], lists->ScalingList8x8[i],
             sizeof(qm->bScalingLists8x8[i]));

   /* 片表：位置取偏移，长度取相邻偏移之差，最后一片到范围末尾。 */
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

/* 在会话参数对象里按 id 找 SPS。不用运行时的 vk_video_find_h264_dec_std_sps：它
 * 找不到时解引用空指针（FIND 宏回 NULL，调用处直接取 &->base）。 */
static const StdVideoH264SequenceParameterSet *
find_sps(const struct vk_video_session_parameters *params, uint32_t id)
{
   if (params == NULL ||
       params->op != VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR)
      return NULL;

   for (uint32_t i = 0; i < params->h264_dec.h264_sps_count; i++) {
      if (params->h264_dec.h264_sps[i].base.seq_parameter_set_id == id)
         return &params->h264_dec.h264_sps[i].base;
   }

   return NULL;
}

static const StdVideoH264PictureParameterSet *
find_pps(const struct vk_video_session_parameters *params, uint32_t id)
{
   if (params == NULL ||
       params->op != VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR)
      return NULL;

   for (uint32_t i = 0; i < params->h264_dec.h264_pps_count; i++) {
      if (params->h264_dec.h264_pps[i].base.pic_parameter_set_id == id)
         return &params->h264_dec.h264_pps[i].base;
   }

   return NULL;
}

/* 一份参数集结构里 pScalingLists 是否可用（标志打开而指针为空时不能用
 * vk_video_derive_h264_scaling_list，它会直接解引用）。 */
static bool
scaling_lists_usable(bool present, const StdVideoH264ScalingLists *lists)
{
   return !present || lists != NULL;
}

bool
panvk_video_h264_record_translate(struct panvk_video_cmd_buffer *cmd,
                                  VkVideoSessionKHR video_session,
                                  const VkVideoDecodeInfoKHR *pDecodeInfo,
                                  struct panvk_video_cmd_translated *out,
                                  char *why, size_t why_size)
{
   struct vk_video_session *session = vk_video_session_from_handle(video_session);
   const VkVideoDecodeH264PictureInfoKHR *pic_info;
   const StdVideoDecodeH264PictureInfo *info;
   const StdVideoH264SequenceParameterSet *sps = NULL;
   const StdVideoH264PictureParameterSet *pps = NULL;
   const StdVideoH264ScalingLists *derived = NULL;
   StdVideoH264ScalingLists scaling;
   struct panvk_video_h264_slot slots[16];
   struct panvk_video_h264_input in;
   struct panvk_video_dec_params *params;
   uint32_t slot_count = 0;
   uint64_t total;
   void *block;
   char inner[96] = "";

   if (session == NULL || pDecodeInfo == NULL || out == NULL)
      return reject(why, why_size, "field=videoSession/decodeInfo value=NULL: "
                    "no session or decode info for the H.264 translate");

   if (session->op != VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR)
      return reject(why, why_size, "field=videoCodecOperation value=0x%x: the "
                    "session is not an H.264 decode session",
                    (unsigned)session->op);

   pic_info = vk_find_struct_const(pDecodeInfo->pNext,
                                   VIDEO_DECODE_H264_PICTURE_INFO_KHR);
   if (pic_info == NULL || pic_info->pStdPictureInfo == NULL)
      return reject(why, why_size, "field=pStdPictureInfo value=NULL: the "
                    "decode info carries no H.264 picture info");
   info = pic_info->pStdPictureInfo;

   /* SPS、PPS：维护 2 的内联参数优先（会话带 INLINE 位时）。只在内联结构里的两个
    * 指针都有效时用；缺一个就从会话参数对象取那一个。 */
   if (session->flags & VK_VIDEO_SESSION_CREATE_INLINE_SESSION_PARAMETERS_BIT_KHR) {
      const VkVideoDecodeH264InlineSessionParametersInfoKHR *inline_info =
         vk_find_struct_const(pDecodeInfo->pNext,
                              VIDEO_DECODE_H264_INLINE_SESSION_PARAMETERS_INFO_KHR);

      if (inline_info != NULL) {
         sps = inline_info->pStdSPS;
         pps = inline_info->pStdPPS;
      }
   }

   if (sps == NULL || pps == NULL) {
      const VkVideoSessionParametersKHR handle = cmd->coding.parameters;

      if (handle == VK_NULL_HANDLE)
         return reject(why, why_size, "field=videoSessionParameters "
                       "value=NULL: no H.264 session parameters are bound and "
                       "no inline parameter sets are given");

      const struct vk_video_session_parameters *params_obj =
         vk_video_session_parameters_from_handle(handle);

      if (sps == NULL)
         sps = find_sps(params_obj, info->seq_parameter_set_id);
      if (pps == NULL)
         pps = find_pps(params_obj, info->pic_parameter_set_id);
   }

   if (sps == NULL)
      return reject(why, why_size, "field=seq_parameter_set_id value=%u: no "
                    "H.264 SPS with this id is bound to the session",
                    (unsigned)info->seq_parameter_set_id);
   if (pps == NULL)
      return reject(why, why_size, "field=pic_parameter_set_id value=%u: no "
                    "H.264 PPS with this id is bound to the session",
                    (unsigned)info->pic_parameter_set_id);

   if (pps->seq_parameter_set_id != info->seq_parameter_set_id ||
       pps->pic_parameter_set_id != info->pic_parameter_set_id)
      return reject(why, why_size, "field=pic_parameter_set_id value=%u: the "
                    "active PPS names SPS %u and PPS %u, but the picture info "
                    "names SPS %u and PPS %u",
                    (unsigned)pps->pic_parameter_set_id,
                    (unsigned)pps->seq_parameter_set_id,
                    (unsigned)pps->pic_parameter_set_id,
                    (unsigned)info->seq_parameter_set_id,
                    (unsigned)info->pic_parameter_set_id);

   if (!scaling_lists_usable(sps->flags.seq_scaling_matrix_present_flag,
                             sps->pScalingLists) ||
       !scaling_lists_usable(pps->flags.pic_scaling_matrix_present_flag,
                             pps->pScalingLists))
      return reject(why, why_size, "field=pScalingLists value=NULL: a "
                    "parameter set enables its scaling matrix but carries no "
                    "scaling lists");

   /* 缩放表：SPS、PPS 两个来源与回退规则都在运行时的这一函数里，次序是码流次序，
    * 与 DXVA 的 Qmatrix 相同。 */
   vk_video_derive_h264_scaling_list(sps, pps, &scaling);
   derived = &scaling;

   /* 槽表：参考按 pReferenceSlots 的次序，表面号取 slotIndex。
    * 每个参考的 pNext 上必须有 VkVideoDecodeH264DpbSlotInfoKHR（VUID 07157）。 */
   if (pDecodeInfo->referenceSlotCount > 16u)
      return reject(why, why_size, "field=referenceSlotCount value=%u: the "
                    "DXVA reference list holds 16 entries",
                    (unsigned)pDecodeInfo->referenceSlotCount);

   for (uint32_t i = 0; i < pDecodeInfo->referenceSlotCount; i++) {
      const VkVideoReferenceSlotInfoKHR *slot = &pDecodeInfo->pReferenceSlots[i];
      const VkVideoDecodeH264DpbSlotInfoKHR *dpb_info =
         vk_find_struct_const(slot->pNext, VIDEO_DECODE_H264_DPB_SLOT_INFO_KHR);

      if (dpb_info == NULL || dpb_info->pStdReferenceInfo == NULL)
         return reject(why, why_size, "field=pReferenceSlots[%u] value=%d: the "
                       "slot has no H.264 reference info", (unsigned)i,
                       (int)slot->slotIndex);

      slots[slot_count].slot_index = slot->slotIndex;
      slots[slot_count].info = dpb_info->pStdReferenceInfo;
      slot_count++;
   }

   /* setup 槽：有 DPB 槽信息的 VUID（07156）要求那里也带 H.264 参考信息；换算只用
    * 图片信息里的底场标志，这里仍按 VUID 核对一遍。 */
   if (pDecodeInfo->pSetupReferenceSlot != NULL) {
      const VkVideoDecodeH264DpbSlotInfoKHR *dpb_info =
         vk_find_struct_const(pDecodeInfo->pSetupReferenceSlot->pNext,
                              VIDEO_DECODE_H264_DPB_SLOT_INFO_KHR);

      if (dpb_info == NULL || dpb_info->pStdReferenceInfo == NULL)
         return reject(why, why_size, "field=pSetupReferenceSlot value=%d: the "
                       "slot has no H.264 reference info",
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
   in.max_dpb_slots = session->max_dpb_slots;
   in.has_setup = pDecodeInfo->pSetupReferenceSlot != NULL;
   in.setup_slot = in.has_setup ? pDecodeInfo->pSetupReferenceSlot->slotIndex : 0;
   in.ref_count = slot_count;
   in.refs = slots;
   in.slice_count = pic_info->sliceCount;
   in.slice_offsets = pic_info->pSliceOffsets;
   in.stream_bytes = pDecodeInfo->srcBufferRange;

   /* 参数块：先设头，四段偏移由 panvk_video_dec.h 的算式给出。 */
   {
      const struct panvk_video_dec_params head = {
         .codec = (uint32_t)((struct panvk_video_session *)session)->codec,
         .pic_bytes = (uint32_t)sizeof(DXVA_PicParams_H264),
         .qm_bytes = (uint32_t)sizeof(DXVA_Qmatrix_H264),
         .huff_bytes = 0,
         .slice_size = (uint32_t)sizeof(DXVA_Slice_H264_Short),
         .slice_count = in.slice_count,
         .stream_bytes = in.stream_bytes,
      };

      total = panvk_video_dec_params_bytes(&head);
   }
   if (total > UINT32_MAX)
      return reject(why, why_size, "field=sliceCount value=%u: the translated "
                    "parameter block exceeds 4 GiB", (unsigned)in.slice_count);

   block = panvk_video_cmd_alloc(cmd, (uint32_t)total);
   if (block == NULL)
      return reject(why, why_size, "field=translated value=%llu: no host "
                    "memory for the H.264 parameter block",
                    (unsigned long long)total);

   params = block;
   /* 头先清零：result（本帧的执行结局）由执行一侧写，录制时必须为 0（NONE）。 */
   memset(params, 0, sizeof(*params));
   params->codec = ((struct panvk_video_session *)session)->codec;
   params->pic_bytes = (uint32_t)sizeof(DXVA_PicParams_H264);
   params->qm_bytes = (uint32_t)sizeof(DXVA_Qmatrix_H264);
   params->huff_bytes = 0;
   params->slice_size = (uint32_t)sizeof(DXVA_Slice_H264_Short);
   params->slice_count = in.slice_count;
   params->stream_bytes = in.stream_bytes;

   if (!panvk_video_h264_translate(
          &in,
          (DXVA_PicParams_H264 *)panvk_video_dec_params_at(
             params, panvk_video_dec_params_pic_offset(params)),
          (DXVA_Qmatrix_H264 *)panvk_video_dec_params_at(
             params, panvk_video_dec_params_qm_offset(params)),
          (DXVA_Slice_H264_Short *)panvk_video_dec_params_at(
             params, panvk_video_dec_params_slice_offset(params)),
          inner, sizeof(inner))) {
      /* 换算拒绝：命令缓冲的分配器归命令池，这块仍随记录一起释放；记录被标为
       * 不合格，不提交。 */
      return reject(why, why_size, "%s", inner);
   }

   out->data = block;
   out->size = (uint32_t)total;
   return true;
}
