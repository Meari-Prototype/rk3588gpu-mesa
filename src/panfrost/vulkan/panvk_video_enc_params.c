/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-ENC

/*
 * panvk_video_enc_params.c --
 *     Vulkan 视频编码的会话参数对象：把 SPS、PPS（H.265 另有 VPS）里硬件不能照办的
 *     字段改成编码库的取值并记下"改过"的编号，以及 vkGetEncodedVideoSessionParametersKHR
 *     写出改过的参数集码流与如实的覆盖位。
 *
 *     另有一项只读的查询供编码命令录制一侧使用：给定一帧的三个参数集编号，回该帧的
 *     参数集部分有没有被改过（panvk_video_enc.h 的
 *     panvk_video_enc_params_override_bits）。"改过"位图只在本文件里，录制一侧因此
 *     经这个函数取，不另读对象。
 *
 *     对象用本文件定义的外层结构 struct panvk_video_session_params 建：首成员是运行时
 *     的 struct vk_video_session_parameters（深拷贝、查找与写码流都在 runtime/vk_video.c），
 *     其后是各参数集种类的"改过"位图与"已写过全文日志"的位图。运行时按结构大小分配，
 *     所以对象的地址就是内层结构的地址，两边的指针可以直接换用。
 *
 *     覆盖在建立之后与每次更新之后做一次，遍历对象里的全部参数集：第一次改过的项
 *     置该编号的位，此后重运行覆盖不再改（值已经是库的取值），位保持。因此位图只增不减，
 *     与规范对覆盖位的语义一致（这一编号的参数集被驱动改过）。以另一个参数对象作模板
 *     时，模板的位图一并复制：模板里的参数集已经覆盖过，重运行覆盖找不出改动，不复制
 *     就丢了"改过"这一事实。
 *
 *     覆盖函数的每一项都对着编码库的取值或外部入口的核对，依据写在各函数里：
 *       · 库自写参数集的取值：src/rockchip/venc 的 venc_h264_ps.c（ps_from_config、
 *         put_sps、put_pps）与 venc_h265_ps.c（venc_h265_ps_init、put_sps、put_pps）；
 *       · 外部参数集入口收下的字段：venc_h264.h 的 VENC_H264_EXT_PS（DeblockPresent、
 *         PicInitQp、两个色度偏移、ConstrainedIntra、Direct8x8 等）与 venc_h265.h 的
 *         VENC_H265_EXT_PS（五个 0/1 字段）。外部入口收下的字段照应用的值用，不覆盖；
 *         与片头、片数据有关的字段一律取库的值。
 *
 *     videoMaintenance2 打开时不得覆盖的字段（H.264 的 profile_idc、level_idc、
 *     chroma_format_idc、VUI 各项；H.265 的 profile_tier_level 各项、chroma_format_idc、
 *     VUI 各项）在这张表里一项也没有：覆盖函数不看这个开关，单测核对这些字段在覆盖
 *     前后逐项相同。
 *
 *     应用给的枚举里"未定"一类取值（INVALID）不改：写一行原因，与其它拒绝同一口径
 *     （首次写全文带 count=，此后累计次数为 2 的幂时再写一行带 count= 的全文）。
 *
 *     取回的拒绝（请求的编号不在对象里、pNext 缺取回信息结构、对象或 pDataSize 为空、
 *     编码操作不是 H.264 与 H.265）回 VK_ERROR_UNKNOWN：它在这个命令的 errorcodes 里，
 *     语义是应用给了驱动不能照办的输入。隔行的 H.264 SPS 在建立与更新时拒绝，回
 *     VK_ERROR_INVALID_VIDEO_STD_PARAMETERS_KHR。
 *
 *     原因行的去重按"原因种类 + 相关编号"记在对象自己的位图里，与覆盖全文的位图分开：
 *     同一编号的拒绝与覆盖正文互不吞掉。第一次写全文，此后只计数，累计次数为 2 的幂时
 *     再写一行带 count= 的全文（写出的仍是调用点的全文，只是每次出现都会多一个
 *     count=，日志不会被重复行占满）。
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vk_alloc.h"
#include "vk_device.h"
#include "vk_log.h"
#include "vk_object.h"
#include "vk_util.h"
#include "vk_video.h"

#include "util/log.h"
#include "util/macros.h"
#include "util/u_atomic.h"

#include "venc_h264.h"
#include "venc_h265.h"

#include "panvk_device.h"
#include "panvk_video_enc.h"
#include "panvk_video_enc_rules.h"

/* ------------------------------------------------------------------ */
/* 覆盖结果的小工具                                                    */
/* ------------------------------------------------------------------ */

/* 记一项修改：字段名、原值与新值。取值相同时什么都不记（位图也就不会置位）。 */
static void
ps_note(struct panvk_video_enc_ps_override *out, const char *field,
        int64_t before, int64_t after)
{
   if (out == NULL || before == after)
      return;

   out->changed = true;
   if (out->count >= PANVK_VIDEO_ENC_PS_MAX_CHANGES)
      return;
   out->changes[out->count].field = field;
   out->changes[out->count].before = before;
   out->changes[out->count].after = after;
   out->count++;
}

/* 记一个规范未定义的取值：不改，只让调用方写一行原因。多个时记第一个。 */
static void
ps_unsupported(struct panvk_video_enc_ps_override *out, const char *field,
               int64_t value)
{
   if (out == NULL || out->unsupported_field != NULL)
      return;
   out->unsupported_field = field;
   out->unsupported_value = value;
}

/* 把一项改成库的取值：原值与新值不同就记一项。member 是标准结构的成员（flags 的成员
 * 写 flags.名称），field 是规范里的语法元素名（标准头的成员去掉 flags. 前缀）。 */
#define PS_SET(out, obj, member, field, value)                                 \
   do {                                                                        \
      int64_t ps_before_ = (int64_t)(obj)->member;                             \
      (obj)->member = (value);                                                 \
      ps_note((out), (field), ps_before_, (int64_t)(obj)->member);             \
   } while (0)

/* ------------------------------------------------------------------ */
/* H.264                                                               */
/* ------------------------------------------------------------------ */

/* H.264 的 SPS 覆盖。
 *
 * 改：
 *   pic_order_cnt_type 1 → 0：硬件按类型 0 写片头（0x3B4 没有 POC 类型字段），类型 1
 *      的片头另有 delta_pic_order_cnt，外部参数集入口不收（venc_h264_ext_ps 只收 0 与
 *      2）；类型 1 的偏移项 pOffsetForRefFrame、offset_for_non_ref_pic 与类型 0 都不写，
 *      改成 0 之后码流自洽。类型 2 不改：硬件写出的片 NAL 在结果判定之后改写成类型 2
 *      的片头（编码库的 venc_h264_slice_poc2，去掉 pic_order_cnt_lsb，见
 *      panvk_video_enc_h264.c 的 h264_rewrite）。类型 2 必须保留：应用不一定换用驱动
 *      改过的 SPS——FFmpeg 只取回 PPS 的覆盖，SPS 照自己的写进码流
 *      （libavcodec/vulkan_encode_h264.c 的 parse_feedback_units），片头若按类型 0
 *      写，解码端按应用的 SPS 读片头就会错位；RADV 也不覆盖 H.264 的 SPS
 *      （radv_video_enc.c 的取回把 hasStdSPSOverrides 写 VK_FALSE）。
 *   log2_max_pic_order_cnt_lsb_minus4（只在类型 1 改成 0 时）→
 *      min(12, max(应用值, log2_max_frame_num_minus4 + 1))：类型 0 时这个位宽要装得下
 *      frame_num 的完整一圈（8.2.1.1 的推导与类型 1 在 P 帧序列上一致）；上限 12 是外部
 *      参数集入口收的界（VENC_H264_EXT_REJ_LOG2），也是库自写参数集的取值
 *      （VENC_H264_LOG2_MAX_POC_LSB_MINUS4）。
 *   max_num_ref_frames → 1：库的 VENC_H264_MAX_NUM_REF_FRAMES，只编一个参考（设计
 *      第 1、4 条）。
 *   separate_colour_plane_flag → 0：只做 4:2:0。这一位只在 chroma_format_idc 为 3 时
 *      跟在 SPS 里（venc_h264_ps.c 的 put_sps 不写它，本驱动写出的 SPS 也不写），
 *      4:2:0 时按 7.4.2.1.1 推断为 0。
 *   qpprime_y_zero_transform_bypass_flag → 0、seq_scaling_matrix_present_flag → 0：
 *      venc_h264_ps.c 的 put_sps 在 profile 100 也写这两个 0。
 *   frame_mbs_only_flag → 1、mb_adaptive_frame_field_flag → 0：库只编帧
 *      （venc_h264_ps.c 的 put_sps 写 frame_mbs_only_flag 1）。隔行的 SPS
 *      （frame_mbs_only_flag 0）不改到这一步：pic_height_in_map_units_minus1 是场高，
 *      frame_crop_*_offset 的单位按 7.4.2.1.1 是 2 - frame_mbs_only_flag 倍的色度
 *      采样，只把这一位改成 1 会写出高度减半、裁剪窗也按错的单位算的码流；调用方在
 *      覆盖之前拒绝，见 ps_h264_sps_check。
 *
 * 不改（应用的值照用；其中 profile_idc、level_idc、chroma_format_idc 与 VUI 各项在
 * videoMaintenance2 打开时规范禁止覆盖）：
 *   profile_idc、level_idc、chroma_format_idc、VUI 与 frame_cropping 四项、
 *   log2_max_frame_num_minus4（外部参数集入口按应用的值收）、direct_8x8_inference_flag
 *   （EXT_PS.Direct8x8）、bit_depth_luma_minus8 与 bit_depth_chroma_minus8（只编 8 位；
 *   库在 profile 100 写 0，运行时的写出在 profile 100 照应用的值写）、参数集编号。
 *   profile_idc 与 level_idc 为未定取值时不改，另写一行原因（码流按 8 位写
 *   profile_idc，未定的取值会被截断成一个别的 profile），见 ps_h264_sps_check。 */
void
panvk_video_enc_override_h264_sps(StdVideoH264SequenceParameterSet *sps,
                                  struct panvk_video_enc_ps_override *out)
{
   uint32_t poc_lsb;
   uint32_t floor;

   switch (sps->pic_order_cnt_type) {
   case STD_VIDEO_H264_POC_TYPE_0:
   case STD_VIDEO_H264_POC_TYPE_2:
      break;
   case STD_VIDEO_H264_POC_TYPE_1:
      floor = (uint32_t)sps->log2_max_frame_num_minus4 + 1u;
      poc_lsb = (uint32_t)sps->log2_max_pic_order_cnt_lsb_minus4;
      if (poc_lsb < floor)
         poc_lsb = floor;
      if (poc_lsb > 12u)
         poc_lsb = 12u;

      PS_SET(out, sps, pic_order_cnt_type, "pic_order_cnt_type",
             STD_VIDEO_H264_POC_TYPE_0);
      PS_SET(out, sps, log2_max_pic_order_cnt_lsb_minus4,
             "log2_max_pic_order_cnt_lsb_minus4", (uint8_t)poc_lsb);
      break;
   default:
      /* 规范只定义 0、1、2；INVALID 一类取值没有可循的语义，不改。 */
      ps_unsupported(out, "pic_order_cnt_type",
                     (int64_t)sps->pic_order_cnt_type);
      break;
   }

   PS_SET(out, sps, max_num_ref_frames, "max_num_ref_frames",
          (uint8_t)VENC_H264_MAX_NUM_REF_FRAMES);
   PS_SET(out, sps, flags.separate_colour_plane_flag,
          "separate_colour_plane_flag", 0u);
   PS_SET(out, sps, flags.qpprime_y_zero_transform_bypass_flag,
          "qpprime_y_zero_transform_bypass_flag", 0u);
   PS_SET(out, sps, flags.seq_scaling_matrix_present_flag,
          "seq_scaling_matrix_present_flag", 0u);
   PS_SET(out, sps, flags.frame_mbs_only_flag, "frame_mbs_only_flag", 1u);
   PS_SET(out, sps, flags.mb_adaptive_frame_field_flag,
          "mb_adaptive_frame_field_flag", 0u);
}

/* H.264 的 PPS 覆盖。
 *
 * 改：
 *   num_ref_idx_l0_default_active_minus1 与 num_ref_idx_l1_default_active_minus1 → 0：
 *      库只编一个参考（venc_h264_ps.c 写 NumRefIdxL0/L1 为 1，即减一后为 0；
 *      venc_h264_ext_ps 也只收 VENC_H264_REF_IDX_DEFAULT）。
 *   weighted_pred_flag → 0、weighted_bipred_idc → 0：库不用加权预测（put_pps 写 0，
 *      EXT_PS.WeightedPred 只收 0；不编 B 帧，weighted_bipred_idc 只写 0）。
 *   pic_scaling_matrix_present_flag → 0：库不用缩放表（put_pps 写 0）。
 *   redundant_pic_cnt_present_flag → 0：put_pps 写 0。
 *   bottom_field_pic_order_in_frame_present_flag → 0：库只编帧（put_pps 写 0）。
 *   transform_8x8_mode_flag 在 profile 不是 100 时 → 0：这一位只跟在 High 的 PPS 里
 *      （venc_h264_ps.c 的 put_pps 只在 100 写，venc_h264_ext_ps 的
 *      VENC_H264_EXT_REJ_TRANSFORM 只在 100 收 1）。
 *   entropy_coding_mode_flag 在 profile 66 时 → 0：A.2.1 要求 Constrained Baseline 用
 *      CAVLC（venc_h264_ps.c 的 ps_from_config 按 profile 定，venc_h264_ext_ps 的
 *      VENC_H264_EXT_REJ_ENTROPY）。profile 77 与 100 用 CABAC，照应用的值。
 *
 * 不改：pic_init_qp_minus26 与两个色度 QP 偏移（外部入口的 PicInitQp、
 * ChromaQpOffset、SecondChromaQpOffset 按应用的值收）、constrained_intra_pred_flag
 * （EXT_PS.ConstrainedIntra）、deblocking_filter_control_present_flag
 * （EXT_PS.DeblockPresent 收 0 与 1）、两个参数集编号。 */
void
panvk_video_enc_override_h264_pps(StdVideoH264PictureParameterSet *pps,
                                  StdVideoH264ProfileIdc profile_idc,
                                  struct panvk_video_enc_ps_override *out)
{
   PS_SET(out, pps, num_ref_idx_l0_default_active_minus1,
          "num_ref_idx_l0_default_active_minus1", (uint8_t)0u);
   PS_SET(out, pps, num_ref_idx_l1_default_active_minus1,
          "num_ref_idx_l1_default_active_minus1", (uint8_t)0u);
   PS_SET(out, pps, flags.weighted_pred_flag, "weighted_pred_flag", 0u);
   PS_SET(out, pps, weighted_bipred_idc, "weighted_bipred_idc",
          STD_VIDEO_H264_WEIGHTED_BIPRED_IDC_DEFAULT);
   PS_SET(out, pps, flags.pic_scaling_matrix_present_flag,
          "pic_scaling_matrix_present_flag", 0u);
   PS_SET(out, pps, flags.redundant_pic_cnt_present_flag,
          "redundant_pic_cnt_present_flag", 0u);
   PS_SET(out, pps, flags.bottom_field_pic_order_in_frame_present_flag,
          "bottom_field_pic_order_in_frame_present_flag", 0u);

   if (profile_idc != STD_VIDEO_H264_PROFILE_IDC_HIGH)
      PS_SET(out, pps, flags.transform_8x8_mode_flag,
             "transform_8x8_mode_flag", 0u);
   if (profile_idc == STD_VIDEO_H264_PROFILE_IDC_BASELINE)
      PS_SET(out, pps, flags.entropy_coding_mode_flag,
             "entropy_coding_mode_flag", 0u);
}

/* ------------------------------------------------------------------ */
/* H.265                                                               */
/* ------------------------------------------------------------------ */

/* DPB 的三项：H.265 把它们放在 StdVideoH265DecPicBufMgr 里，由两份参数集的
 * pDecPicBufMgr 指向。标准头按 const 声明这个指针，实际存放区是会话对象自己的
 * （vk_video_h265_sps.dec_pic_buf_mgr 与 vk_video_h265_vps.dec_pic_buf_mgr），覆盖要写
 * 它，因此按存放区写。字段名带上参数集种类，日志里能分清是哪一份。
 *
 * 取值是库自写参数集的（venc_h265_ps.c 的 venc_h265_ps_init）：max_dec_pic_buffering_minus1
 * 取 VENC_H265_MAX_DEC_PIC_BUFFERING_MINUS1（库留本帧与参考帧两份再多一份）、
 * max_num_reorder_pics 0（不用 B 帧，不重排）、max_latency_increase_plus1 0（不限延迟）。
 * SPS 与 VPS 写成同一组：7.4.7.1 要求 VPS 的这三个值与 SPS 相容。 */
static void
ps_h265_dpb(struct panvk_video_enc_ps_override *out,
            const StdVideoH265DecPicBufMgr *mgr_const, const char *name_dec,
            const char *name_reorder, const char *name_latency)
{
   StdVideoH265DecPicBufMgr *mgr;

   if (mgr_const == NULL)
      return;
   mgr = (StdVideoH265DecPicBufMgr *)(uintptr_t)mgr_const;

   PS_SET(out, mgr, max_dec_pic_buffering_minus1[0], name_dec,
          (uint8_t)VENC_H265_MAX_DEC_PIC_BUFFERING_MINUS1);
   PS_SET(out, mgr, max_num_reorder_pics[0], name_reorder, (uint8_t)0u);
   PS_SET(out, mgr, max_latency_increase_plus1[0], name_latency, (uint32_t)0u);
}

/* H.265 的 VPS 覆盖：子层与 DPB 三项随 SPS（venc_h265_ps.c 的 venc_h265_ps_init 与
 * put_vps 写的就是同一组值）。profile_tier_level 各项与时间信息不改。 */
void
panvk_video_enc_override_h265_vps(StdVideoH265VideoParameterSet *vps,
                                  struct panvk_video_enc_ps_override *out)
{
   PS_SET(out, vps, vps_max_sub_layers_minus1, "vps_max_sub_layers_minus1",
          (uint8_t)0u);
   ps_h265_dpb(out, vps->pDecPicBufMgr, "vps_max_dec_pic_buffering_minus1[0]",
               "vps_max_num_reorder_pics[0]",
               "vps_max_latency_increase_plus1[0]");
}

/* H.265 的 SPS 覆盖。
 *
 * 改：
 *   pic_width_in_luma_samples 与 pic_height_in_luma_samples：按最小 CU 8 向上对齐
 *      （venc_h265_ps.c 的 CodedW、CodedH 用 VENC_H265_MIN_CB_SIZE）。补的像素在右与
 *      下，加进 conf_win_right_offset 与 conf_win_bottom_offset；裁剪窗的单位是 2 像素，
 *      所以加"补的像素数除以 2"（venc_h265_ps.c 的 ConfWinRight、ConfWinBottom 用
 *      VENC_H265_SUB_WIDTH_C、VENC_H265_SUB_HEIGHT_C）。宽高本来就对齐时窗口不动。
 *   log2_min_luma_coding_block_size_minus3 → 0、log2_diff_max_min_luma_coding_block_size
 *      → 3：一个 CTU 64×64、最小 CU 8×8（VENC_H265_CTB_SIZE、VENC_H265_MIN_CB_SIZE；
 *      venc_h265_ps.c 写 0 与 3，VENC_H265_EXT_REJ_FIXED 也只收这两个值）。
 *   log2_min_luma_transform_block_size_minus2 → 0、log2_diff_max_min_luma_transform_block_size
 *      → 3：变换块 4×4 至 32×32（venc_h265_ps.c 写 0 与 3，外部入口同名两项同值）。
 *   max_transform_hierarchy_depth_inter 与 ..._intra → 0：不分层变换（库的
 *      VENC_H265_MAX_TR_DEPTH；深度写大而硬件按 0 编时 split_transform_flag 的有无对不上）。
 *   long_term_ref_pics_present_flag、sps_temporal_mvp_enabled_flag、
 *      pcm_enabled_flag、scaling_list_enabled_flag、separate_colour_plane_flag → 0：
 *      venc_h265_ps.c 写 0（LongTermRefsPresent、TemporalMvpEnabled、PcmEnabled、
 *      ScalingListEnabled；只做 4:2:0 所以 separate_colour_plane 为 0）。
 *   sps_max_sub_layers_minus1 → 0：只有一个子层（能力报的 maxSubLayerCount 1）。
 *   pDecPicBufMgr 三项：见 ps_h265_dpb。
 *   num_short_term_ref_pic_sets → 0：硬件在片头写短期参考集（venc_h265_ps.c 的
 *      NumShortTermRefPicSets 写 0；SPS 里带集合要让硬件改写 short_term_ref_pic_set_sps_flag，
 *      这一组合没有厂商实测）。
 *
 * 不改：general_profile_idc、general_level_idc（PTL，videoMaintenance2 打开时禁止覆盖）、
 *   VUI 各项、log2_max_pic_order_cnt_lsb_minus4（外部入口收 0～12）、
 *   sample_adaptive_offset_enabled_flag（EXT_PS.SaoEnabled 收 0 与 1）、
 *   strong_intra_smoothing_enabled_flag（EXT_PS.StrongIntraSmoothing）、chroma_format_idc、
 *   两个色度 QP 偏移、参数集编号；
 *   amp_enabled_flag（EXT_PS.AmpEnabled 收 0 与 1）：硬件的帧间 CU 只用 PART_2Nx2N，
 *   它的 part_mode 码字在两种取值下都是 "1"（H.265 表 9-45），码流与应用写的 SPS 一致。
 *   不能覆盖：FFmpeg 写 1 且不取回这一项的覆盖（vulkan_encode_h265.c 只取回尺寸、
 *   裁剪窗、CU/TU 尺寸与变换深度），覆盖了也不会进 FFmpeg 写出的 SPS。 */
void
panvk_video_enc_override_h265_sps(StdVideoH265SequenceParameterSet *sps,
                                  struct panvk_video_enc_ps_override *out)
{
   uint32_t width = sps->pic_width_in_luma_samples;
   uint32_t height = sps->pic_height_in_luma_samples;
   uint32_t aligned_w =
      (width + VENC_H265_MIN_CB_SIZE - 1u) / VENC_H265_MIN_CB_SIZE *
      VENC_H265_MIN_CB_SIZE;
   uint32_t aligned_h =
      (height + VENC_H265_MIN_CB_SIZE - 1u) / VENC_H265_MIN_CB_SIZE *
      VENC_H265_MIN_CB_SIZE;

   PS_SET(out, sps, pic_width_in_luma_samples, "pic_width_in_luma_samples",
          aligned_w);
   PS_SET(out, sps, pic_height_in_luma_samples, "pic_height_in_luma_samples",
          aligned_h);
   if (aligned_w != width || aligned_h != height) {
      PS_SET(out, sps, flags.conformance_window_flag,
             "conformance_window_flag", 1u);
      if (aligned_w != width)
         PS_SET(out, sps, conf_win_right_offset, "conf_win_right_offset",
                sps->conf_win_right_offset +
                   (aligned_w - width) / VENC_H265_SUB_WIDTH_C);
      if (aligned_h != height)
         PS_SET(out, sps, conf_win_bottom_offset, "conf_win_bottom_offset",
                sps->conf_win_bottom_offset +
                   (aligned_h - height) / VENC_H265_SUB_HEIGHT_C);
   }

   /* CTU 64×64、最小 CU 8×8：log2_diff = log2(64 / 8) = 3。 */
   PS_SET(out, sps, log2_min_luma_coding_block_size_minus3,
          "log2_min_luma_coding_block_size_minus3", (uint8_t)0u);
   PS_SET(out, sps, log2_diff_max_min_luma_coding_block_size,
          "log2_diff_max_min_luma_coding_block_size", (uint8_t)3u);
   /* 变换块 4×4 至 32×32：log2_min = 0、log2_diff = log2(32 / 4) = 3。 */
   PS_SET(out, sps, log2_min_luma_transform_block_size_minus2,
          "log2_min_luma_transform_block_size_minus2", (uint8_t)0u);
   PS_SET(out, sps, log2_diff_max_min_luma_transform_block_size,
          "log2_diff_max_min_luma_transform_block_size", (uint8_t)3u);
   PS_SET(out, sps, max_transform_hierarchy_depth_inter,
          "max_transform_hierarchy_depth_inter",
          (uint8_t)VENC_H265_MAX_TR_DEPTH);
   PS_SET(out, sps, max_transform_hierarchy_depth_intra,
          "max_transform_hierarchy_depth_intra",
          (uint8_t)VENC_H265_MAX_TR_DEPTH);

   PS_SET(out, sps, flags.long_term_ref_pics_present_flag,
          "long_term_ref_pics_present_flag", 0u);
   PS_SET(out, sps, flags.sps_temporal_mvp_enabled_flag,
          "sps_temporal_mvp_enabled_flag", 0u);
   PS_SET(out, sps, flags.pcm_enabled_flag, "pcm_enabled_flag", 0u);
   PS_SET(out, sps, flags.scaling_list_enabled_flag, "scaling_list_enabled_flag",
          0u);
   PS_SET(out, sps, flags.separate_colour_plane_flag,
          "separate_colour_plane_flag", 0u);

   PS_SET(out, sps, sps_max_sub_layers_minus1, "sps_max_sub_layers_minus1",
          (uint8_t)0u);
   ps_h265_dpb(out, sps->pDecPicBufMgr, "sps_max_dec_pic_buffering_minus1[0]",
               "sps_max_num_reorder_pics[0]",
               "sps_max_latency_increase_plus1[0]");
   PS_SET(out, sps, num_short_term_ref_pic_sets, "num_short_term_ref_pic_sets",
          (uint8_t)0u);
}

/* H.265 的 PPS 覆盖：下表每一项都取库的取值（venc_h265_ps.c 的 venc_h265_ps_init 与
 * put_pps），依据逐项写在对应用的一行。改：
 *   num_ref_idx_l0/l1_default_active_minus1 → 0：库只编一个参考（NumRefIdxL0/L1 为 1）。
 *   init_qp_minus26 → 0：库的片头按 QP 26 写 slice_qp_delta（PicInitQp 为
 *      VENC_H265_PIC_INIT_QP，put_pps 写 PicInitQp 减 26）。
 *   cu_qp_delta_enabled_flag → 1 与 diff_cu_qp_delta_depth → 0：库按 CU 调 QP
 *      （CuQpDeltaEnabled 1、DiffCuQpDeltaDepth 0）。
 *   sign_data_hiding_enabled_flag → 0、cabac_init_present_flag → 1、
 *   output_flag_present_flag → 0、num_extra_slice_header_bits → 0（SignDataHiding、
 *   CabacInitPresent、OutputFlagPresent、NumExtraSliceHeaderBits）。
 *   weighted_pred_flag 与 weighted_bipred_flag → 0：不用加权预测、不编 B 帧
 *      （WeightedPred、WeightedBipred）。
 *   transquant_bypass_enabled_flag → 0、tiles_enabled_flag → 0、
 *   entropy_coding_sync_enabled_flag → 0（TransquantBypass、TilesEnabled、
 *   EntropyCodingSync）。
 *   dependent_slice_segments_enabled_flag → 0：一帧一片（DependentSliceSegments）。
 *   deblocking_filter_control_present_flag → 1、pps_deblocking_filter_disabled_flag → 0、
 *   pps_beta_offset_div2 → 0、pps_tc_offset_div2 → 0：库写 control_present 1，其后的
 *   disabled 0 与两个偏移 0（venc_h265_ps.c 的 DeblockingControlPresent、
 *   PpsDeblockingDisabled、BetaOffsetDiv2、TcOffsetDiv2；put_pps 按 7.3.3.1 的次序
 *   写出这四项）。四项都不在外部入口 VENC_H265_EXT_PS 里，PPS 寄存器 0x3B8 的十四个
 *   字段里只有 DEBLOCK_OVERRIDE_EN 一个去块字段，按取库的值。四项与
 *   deblocking_filter_override_enabled_flag 一起钉：7.4.3.3.1 只在 control_present 为 1
 *   时读写 disabled 与两个偏移，应用给 disabled 1 或非 0 的偏移（都是合法取值）时解码端
 *   按 PPS 关去块或带偏移去块，而硬件固定开去块、偏移 0，override_enabled 又已钉成 0、
 *   片头不带去块参数，参考帧与解码端因此不一致。
 *   deblocking_filter_override_enabled_flag → 0（DeblockingOverrideEnabled）、
 *   pps_scaling_list_data_present_flag → 0（scaling_list_enabled_flag 为 0 时 7.4.3.3.1
 *   要求这一位为 0，put_pps 写 0）。
 *   log2_parallel_merge_level_minus2 → 0（Log2ParallelMergeLevelMinus2）。
 *   slice_segment_header_extension_present_flag → 0（SliceHeaderExtensionPresent）。
 *   transform_skip_enabled_flag → 0（TransformSkip 只收 0）、
 *   constrained_intra_pred_flag → 0（ConstrainedIntraPred 只收 0）。
 *
 * 不改：pps_loop_filter_across_slices_enabled_flag（EXT_PS.LoopFilterAcrossSlices）、
 *   pps_slice_chroma_qp_offsets_present_flag（EXT_PS.SliceChromaQpOffsetsPresent）、
 *   lists_modification_present_flag（EXT_PS.ListsModificationPresent）、两个色度 QP 偏移
 *   （CbQpOffset、CrQpOffset）、两个参数集编号。 */
void
panvk_video_enc_override_h265_pps(StdVideoH265PictureParameterSet *pps,
                                  struct panvk_video_enc_ps_override *out)
{
   PS_SET(out, pps, num_ref_idx_l0_default_active_minus1,
          "num_ref_idx_l0_default_active_minus1", (uint8_t)0u);
   PS_SET(out, pps, num_ref_idx_l1_default_active_minus1,
          "num_ref_idx_l1_default_active_minus1", (uint8_t)0u);
   PS_SET(out, pps, init_qp_minus26, "init_qp_minus26", (int8_t)0);
   PS_SET(out, pps, flags.cu_qp_delta_enabled_flag, "cu_qp_delta_enabled_flag",
          1u);
   PS_SET(out, pps, diff_cu_qp_delta_depth, "diff_cu_qp_delta_depth",
          (uint8_t)0u);
   PS_SET(out, pps, flags.sign_data_hiding_enabled_flag,
          "sign_data_hiding_enabled_flag", 0u);
   PS_SET(out, pps, flags.cabac_init_present_flag, "cabac_init_present_flag", 1u);
   PS_SET(out, pps, flags.output_flag_present_flag, "output_flag_present_flag",
          0u);
   PS_SET(out, pps, num_extra_slice_header_bits, "num_extra_slice_header_bits",
          (uint8_t)0u);
   PS_SET(out, pps, flags.weighted_pred_flag, "weighted_pred_flag", 0u);
   PS_SET(out, pps, flags.weighted_bipred_flag, "weighted_bipred_flag", 0u);
   PS_SET(out, pps, flags.transquant_bypass_enabled_flag,
          "transquant_bypass_enabled_flag", 0u);
   PS_SET(out, pps, flags.tiles_enabled_flag, "tiles_enabled_flag", 0u);
   PS_SET(out, pps, flags.entropy_coding_sync_enabled_flag,
          "entropy_coding_sync_enabled_flag", 0u);
   PS_SET(out, pps, flags.dependent_slice_segments_enabled_flag,
          "dependent_slice_segments_enabled_flag", 0u);
   PS_SET(out, pps, flags.deblocking_filter_control_present_flag,
          "deblocking_filter_control_present_flag", 1u);
   PS_SET(out, pps, flags.pps_deblocking_filter_disabled_flag,
          "pps_deblocking_filter_disabled_flag", 0u);
   PS_SET(out, pps, pps_beta_offset_div2, "pps_beta_offset_div2", (int8_t)0);
   PS_SET(out, pps, pps_tc_offset_div2, "pps_tc_offset_div2", (int8_t)0);
   PS_SET(out, pps, flags.deblocking_filter_override_enabled_flag,
          "deblocking_filter_override_enabled_flag", 0u);
   PS_SET(out, pps, flags.pps_scaling_list_data_present_flag,
          "pps_scaling_list_data_present_flag", 0u);
   PS_SET(out, pps, log2_parallel_merge_level_minus2,
          "log2_parallel_merge_level_minus2", (uint8_t)0u);
   PS_SET(out, pps, flags.slice_segment_header_extension_present_flag,
          "slice_segment_header_extension_present_flag", 0u);
   PS_SET(out, pps, flags.transform_skip_enabled_flag,
          "transform_skip_enabled_flag", 0u);
   PS_SET(out, pps, flags.constrained_intra_pred_flag,
          "constrained_intra_pred_flag", 0u);
}

/* ------------------------------------------------------------------ */
/* 会话参数对象                                                        */
/* ------------------------------------------------------------------ */

/* 参数集的种类。位图的编号域按规范：H.264 的 SPS 0～31、PPS 0～255；H.265 的 VPS 与
 * SPS 0～15、PPS 0～63。最多 256 位，8 个字。 */
enum panvk_video_enc_ps_kind {
   PANVK_VIDEO_ENC_PS_H264_SPS = 0,
   PANVK_VIDEO_ENC_PS_H264_PPS,
   PANVK_VIDEO_ENC_PS_H265_VPS,
   PANVK_VIDEO_ENC_PS_H265_SPS,
   PANVK_VIDEO_ENC_PS_H265_PPS,
   PANVK_VIDEO_ENC_PS_KIND_COUNT,
};

#define PANVK_VIDEO_ENC_PS_BITMAP_WORDS 8

/* 参数集种类的短名（日志用）。 */
static const char *
ps_kind_name(enum panvk_video_enc_ps_kind kind)
{
   switch (kind) {
   case PANVK_VIDEO_ENC_PS_H264_SPS:
      return "H.264 SPS";
   case PANVK_VIDEO_ENC_PS_H264_PPS:
      return "H.264 PPS";
   case PANVK_VIDEO_ENC_PS_H265_VPS:
      return "H.265 VPS";
   case PANVK_VIDEO_ENC_PS_H265_SPS:
      return "H.265 SPS";
   case PANVK_VIDEO_ENC_PS_H265_PPS:
      return "H.265 PPS";
   default:
      return "?";
   }
}

/* 一种参数集的编号位数（位图只用其中的低位）。 */
static uint32_t
ps_kind_bits(enum panvk_video_enc_ps_kind kind)
{
   switch (kind) {
   case PANVK_VIDEO_ENC_PS_H264_SPS:
      return 32u;
   case PANVK_VIDEO_ENC_PS_H264_PPS:
      return 256u;
   case PANVK_VIDEO_ENC_PS_H265_VPS:
   case PANVK_VIDEO_ENC_PS_H265_SPS:
      return 16u;
   case PANVK_VIDEO_ENC_PS_H265_PPS:
      return 64u;
   default:
      return 0u;
   }
}

/* 拒绝与"不改"的原因种类：位图与计数按这一种类与该原因相关的参数集编号置位。
 *   · 前五项是取回时对象里没有该编号的参数集，编号是参数集编号；
 *   · 其后的四项与编号无关，只占编号 0；
 *   · 其后的四项是 H.264 SPS 的拒绝或保留应用取值的原因，编号是该 SPS 的编号：
 *     profile_idc、level_idc 与 pic_order_cnt_type 未定不改、隔行拒绝；
 *   · 最后一项是第二遍写出的字节数与第一遍报的长度不符，编号是该参数集的编号。 */
enum panvk_video_enc_ps_reason {
   PANVK_VIDEO_ENC_PS_REASON_MISSING_H264_SPS = 0,
   PANVK_VIDEO_ENC_PS_REASON_MISSING_H264_PPS,
   PANVK_VIDEO_ENC_PS_REASON_MISSING_H265_VPS,
   PANVK_VIDEO_ENC_PS_REASON_MISSING_H265_SPS,
   PANVK_VIDEO_ENC_PS_REASON_MISSING_H265_PPS,
   PANVK_VIDEO_ENC_PS_REASON_MISSING_H264_GET_INFO,
   PANVK_VIDEO_ENC_PS_REASON_MISSING_H265_GET_INFO,
   PANVK_VIDEO_ENC_PS_REASON_NULL_DATA_SIZE,
   PANVK_VIDEO_ENC_PS_REASON_UNSUPPORTED_OP,
   PANVK_VIDEO_ENC_PS_REASON_H264_PROFILE_IDC,
   PANVK_VIDEO_ENC_PS_REASON_H264_LEVEL_IDC,
   PANVK_VIDEO_ENC_PS_REASON_H264_POC_TYPE,
   PANVK_VIDEO_ENC_PS_REASON_H264_INTERLACED,
   PANVK_VIDEO_ENC_PS_REASON_TRUNCATED_PS,
   PANVK_VIDEO_ENC_PS_REASON_COUNT,
};

/* 原因位图的编号域。参数的编号对 256 取模：H.264 PPS 的编号域正好 256，取回时应用给
 * 的编号可能超出，超出的与同余的编号共用一格，不影响"同一原因只写第一次"。 */
#define PANVK_VIDEO_ENC_PS_REASON_IDS 256

/* 驱动的会话参数对象：首成员是运行时的结构（按它分配与查找），其后是位图。
 *   · modified：该编号的参数集被覆盖改过（vkGetEncodedVideoSessionParametersKHR 的
 *     覆盖位取它）；
 *   · logged：该编号的覆盖全文日志已经写过（同一对象同一编号只写第一次）；
 *   · reason_logged 与 reason_count：该原因（该编号）的拒绝或"不改"行写过没有、
 *     出现过几次。H.264 SPS 的隔行拒绝与 profile_idc、level_idc、pic_order_cnt_type
 *     三项未定取值不改都记在这里。与 logged 分开：那份位图去重的是覆盖全文，共用会让
 *     同编号的拒绝吞掉覆盖的正文。
 * 全部由 vk_object_zalloc 清零。
 *
 * modified 按原子的读改写访问，其余位图与计数按普通读写。原因：规范要求应用对同一个
 * 参数对象的建立、更新与取回做外部同步，并发 update 同一个对象因此被排除；但它允许
 * 录制引用此前已加入的参数集，即使同时有一个 update 正在加入新项。所以录制线程在
 * panvk_video_enc_params_override_bits 里读 modified 时，update 线程可能正在置位。
 * 这份位图只置不清：一个编号的位一旦置上就不再清；写者只有 panvk_video_enc_params_create
 * （新对象，发布之前）与 panvk_video_enc_params_update 两个入口，并发 update 已被规范
 * 排除，因此不会有两个写者同时改同一个字而丢掉一位。读改写用原子操作，让录制线程的读
 * 与 update 的置位不再是 C 数据竞争。
 * logged、reason_logged 与 reason_count 只在建立、更新与取回上访问，这几个调用规范要求
 * 应用外部同步，保持普通读写。 */
struct panvk_video_session_params {
   struct vk_video_session_parameters vk;
   uint32_t modified[PANVK_VIDEO_ENC_PS_KIND_COUNT][PANVK_VIDEO_ENC_PS_BITMAP_WORDS];
   uint32_t logged[PANVK_VIDEO_ENC_PS_KIND_COUNT][PANVK_VIDEO_ENC_PS_BITMAP_WORDS];
   uint32_t
      reason_logged[PANVK_VIDEO_ENC_PS_REASON_COUNT][PANVK_VIDEO_ENC_PS_BITMAP_WORDS];
   uint8_t reason_count[PANVK_VIDEO_ENC_PS_REASON_COUNT]
                       [PANVK_VIDEO_ENC_PS_REASON_IDS];
};

/* 对象为空时没有对象可以记原因，用文件级的一份计数：整个进程里第一次与累计次数为
 * 2 的幂时写。计数用原子加：多个线程同时取回空对象时，彼此的计数不会丢掉，行也不会
 * 互相吞掉。 */
static uint32_t ps_null_object_count;

/* 编号是否落在该种类的取值域内。 */
static bool
ps_id_valid(enum panvk_video_enc_ps_kind kind, uint32_t id)
{
   return id < ps_kind_bits(kind);
}

static bool
ps_bit_test(const uint32_t *bitmap, uint32_t id)
{
   return (bitmap[id / 32u] & (1u << (id % 32u))) != 0u;
}

static void
ps_bit_set(uint32_t *bitmap, uint32_t id)
{
   bitmap[id / 32u] |= 1u << (id % 32u);
}

/* modified 位图的一格：置位用比较交换重试，读用原子读。录制线程读这一份位图，update
 * 线程可能同时在置位（规范允许这一组合，见 struct panvk_video_session_params 的注释），
 * util/u_atomic.h 没有"或"的原子操作，因此按老值读到新值一致为止重试。 */
static void
ps_bit_or_atomic(uint32_t *bitmap, uint32_t id)
{
   uint32_t *word = &bitmap[id / 32u];
   const uint32_t bit = 1u << (id % 32u);
   uint32_t old = p_atomic_read(word);

   while ((old & bit) == 0u) {
      const uint32_t prev = p_atomic_cmpxchg(word, old, old | bit);

      if (prev == old)
         return;
      old = prev;
   }
}

static bool
ps_bit_test_atomic(const uint32_t *bitmap, uint32_t id)
{
   return (p_atomic_read(&bitmap[id / 32u]) & (1u << (id % 32u))) != 0u;
}

/* 置位并返回"此前为 0"。 */
static bool
ps_bit_set_once(uint32_t *bitmap, uint32_t id)
{
   bool first = !ps_bit_test(bitmap, id);

   ps_bit_set(bitmap, id);
   return first;
}

/* 计一次该原因（该编号）并把累计次数写进出参；回答这一次该不该写日志：第一次写全文，
 * 此后只在累计次数为 2 的幂时再写（2、4、8……）；写出的仍是调用点的全文，不是短行，
 * 行里带 count= 就能看出重复的量，日志又不会被重复行占满。计数到 255 之后不再增，
 * 也不再写。 */
static bool
ps_reason_should_log(struct panvk_video_session_params *params,
                     enum panvk_video_enc_ps_reason reason, uint32_t id,
                     uint32_t *count_out)
{
   uint32_t slot_id = id % PANVK_VIDEO_ENC_PS_REASON_IDS;
   uint8_t *count = &params->reason_count[reason][slot_id];
   bool first = ps_bit_set_once(params->reason_logged[reason], slot_id);

   if (*count < UINT8_MAX)
      (*count)++;
   *count_out = *count;
   return first || (*count & (*count - 1u)) == 0u;
}

/* 对象为空的那一条没有对象可记：用文件级的计数，判据同上。 */
static bool
ps_null_object_should_log(uint32_t *count_out)
{
   uint32_t count = p_atomic_inc_return(&ps_null_object_count);

   *count_out = count;
   return count == 1u || (count & (count - 1u)) == 0u;
}

/* 把改过项的字段名与前后取值排成一行（"a=1->2, b=0->1"）。装不下时写省略号并在此
 * 截断。 */
static void
ps_format_changes(char *buf, size_t cap,
                  const struct panvk_video_enc_ps_override *out)
{
   size_t used = 0;
   uint32_t i;

   if (cap == 0u)
      return;
   buf[0] = '\0';

   for (i = 0; i < out->count; i++) {
      int written;

      if (used + 4u >= cap) {
         memcpy(buf + used, "...", 3u);
         buf[used + 3u] = '\0';
         return;
      }
      written = snprintf(buf + used, cap - used, "%s%s=%" PRId64 "->%" PRId64,
                         i == 0u ? "" : ", ", out->changes[i].field,
                         out->changes[i].before, out->changes[i].after);
      if (written < 0) {
         buf[used] = '\0';
         return;
      }
      if ((size_t)written >= cap - used) {
         /* 这一项被截断：snprintf 已写满缓冲区并以 0 结尾，把尾巴换成省略号。 */
         memcpy(buf + cap - 4u, "...", 3u);
         buf[cap - 1u] = '\0';
         return;
      }
      used += (size_t)written;
   }
}

/* 一次覆盖的结果落到对象上：置该编号的位；同一编号第一次时写一行全文（改过的字段与
 * 前后取值）。规范未定义的取值另记一个原因：首次写全文带 count=，此后该原因的累计次数
 * 为 2 的幂时再写一行带 count=（与其它拒绝同一口径）。 */
static void
ps_apply_one(struct panvk_video_session_params *params,
             enum panvk_video_enc_ps_kind kind, uint32_t id,
             const struct panvk_video_enc_ps_override *out)
{
   uint32_t *modified = params->modified[kind];
   uint32_t *logged = params->logged[kind];
   uint32_t count;
   char text[768];

   if (!ps_id_valid(kind, id))
      return;
   if (out->changed)
      ps_bit_or_atomic(modified, id);

   if (ps_bit_set_once(logged, id) && out->changed) {
      ps_format_changes(text, sizeof(text), out);
      mesa_logi("panvk: video session parameters %p: overrode %s id %u (%s)",
                (void *)params, ps_kind_name(kind), id, text);
   }
   /* 目前只有 H.264 SPS 的未定 pic_order_cnt_type 会产生 unsupported_field。 */
   if (out->unsupported_field != NULL &&
       ps_reason_should_log(params, PANVK_VIDEO_ENC_PS_REASON_H264_POC_TYPE, id,
                            &count))
      mesa_logw("panvk: video session parameters %p: %s id %u: field %s value "
                "%" PRId64 " is not defined by the standard, left unchanged "
                "(count=%u)",
                (void *)params, ps_kind_name(kind), id, out->unsupported_field,
                out->unsupported_value, count);
}

/* H.264 SPS 里有三处保留应用的取值：两处写原因行，一处拒绝。
 *
 * profile_idc 与 level_idc 为未定取值（INVALID）时不改，写一行原因。写码流的函数把
 * profile_idc 按 8 位写出（vl_bitstream_put_bits 取低 8 位），未定的取值 0x7FFFFFFF
 * 会被静默写成 0xFF，码流里是一个别的 profile；level_idc 经 level 表换成 8 位，同样
 * 不是应用给的值。
 *
 * frame_mbs_only_flag 为 0（隔行）时拒绝，返回 VK_ERROR_INVALID_VIDEO_STD_PARAMETERS_KHR。
 * 隔行的 SPS 里 pic_height_in_map_units_minus1 是场高，frame_crop_*_offset 的单位按
 * 7.4.2.1.1 是 2 - frame_mbs_only_flag 倍的色度采样；硬件只编帧，只把这两个标志改成帧
 * 编码会写出高度减半、裁剪窗按错的单位算的码流，运行时的片头写出在隔行 SPS 上也直接
 * 断言（vk_video.c 的 frame_mbs_only_flag 一段）。这个码在 vkCreateVideoSessionParametersKHR
 * 与 vkUpdateVideoSessionParametersKHR 的 errorcodes 里都有（vk.xml 的两条命令）。
 *
 * 三条都在覆盖之前判：覆盖函数是纯函数，不写日志也不回错误。 */
static VkResult
ps_h264_sps_check(struct panvk_video_session_params *params, uint32_t id,
                  const StdVideoH264SequenceParameterSet *sps)
{
   uint32_t count;

   if (sps->flags.frame_mbs_only_flag == 0u) {
      if (ps_reason_should_log(params, PANVK_VIDEO_ENC_PS_REASON_H264_INTERLACED,
                               id, &count))
         mesa_logw("panvk: video session parameters %p: refused H.264 SPS id %u "
                   "(field=frame_mbs_only_flag value=0, field="
                   "pic_height_in_map_units_minus1 value=%u); only frame coding is "
                   "supported, an interlaced SPS describes half the height and "
                   "cropping in field units (count=%u)",
                   (void *)params, id,
                   (unsigned)sps->pic_height_in_map_units_minus1, count);
      return VK_ERROR_INVALID_VIDEO_STD_PARAMETERS_KHR;
   }

   if (sps->profile_idc == STD_VIDEO_H264_PROFILE_IDC_INVALID &&
       ps_reason_should_log(params, PANVK_VIDEO_ENC_PS_REASON_H264_PROFILE_IDC, id,
                            &count))
      mesa_logw("panvk: video session parameters %p: H.264 SPS id %u: field "
                "profile_idc value=%d is not defined by the standard, left "
                "unchanged; the stream writes it as 8 bits (count=%u)",
                (void *)params, id, (int)sps->profile_idc, count);

   if (sps->level_idc == STD_VIDEO_H264_LEVEL_IDC_INVALID &&
       ps_reason_should_log(params, PANVK_VIDEO_ENC_PS_REASON_H264_LEVEL_IDC, id,
                            &count))
      mesa_logw("panvk: video session parameters %p: H.264 SPS id %u: field "
                "level_idc value=%d is not defined by the standard, left "
                "unchanged; the stream maps it through the level table (count=%u)",
                (void *)params, id, (int)sps->level_idc, count);

   return VK_SUCCESS;
}

/* 更新信息里新加的 H.264 SPS：判据与 ps_h264_sps_check 相同，在运行时装进对象之前核
 * 一遍。原因：运行时的 update 成功后对象里就有新的参数集，隔行的一份拒绝时已经装上，
 * 对象里留下一份没覆盖的 SPS。 */
static VkResult
ps_update_check_h264(struct panvk_video_session_params *params,
                     const VkVideoSessionParametersUpdateInfoKHR *pUpdateInfo)
{
   const VkVideoEncodeH264SessionParametersAddInfoKHR *add =
      vk_find_struct_const(pUpdateInfo->pNext,
                           VIDEO_ENCODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR);
   uint32_t i;

   if (add == NULL ||
       params->vk.op != VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR)
      return VK_SUCCESS;

   for (i = 0; i < add->stdSPSCount; i++) {
      VkResult result =
         ps_h264_sps_check(params, add->pStdSPSs[i].seq_parameter_set_id,
                           &add->pStdSPSs[i]);
      if (result != VK_SUCCESS)
         return result;
   }
   return VK_SUCCESS;
}

/* 遍历对象里的全部参数集，逐个调覆盖函数。check_h264 为真时先核 H.264 SPS 的三条
 * 判据：建立时对象里的参数集都来自应用，要核一遍；更新时新加的 SPS 已由
 * ps_update_check_h264 核过并写过原因行，这里再核会让同一条原因在一次更新里写两遍，
 * 因此更新传假。已覆盖过的参数集取值已是库的取值，重运行覆盖找不出改动，位保持不变。
 * 返回第一个拒绝的码。 */
static VkResult
ps_apply_all(struct panvk_video_session_params *params, bool check_h264)
{
   struct panvk_video_enc_ps_override out;
   uint32_t i;

   switch (params->vk.op) {
   case VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR:
      for (i = 0; i < params->vk.h264_enc.h264_sps_count; i++) {
         struct vk_video_h264_sps *sps = &params->vk.h264_enc.h264_sps[i];

         if (check_h264) {
            VkResult result =
               ps_h264_sps_check(params, sps->base.seq_parameter_set_id,
                                 &sps->base);

            if (result != VK_SUCCESS)
               return result;
         }
         memset(&out, 0, sizeof(out));
         panvk_video_enc_override_h264_sps(&sps->base, &out);
         ps_apply_one(params, PANVK_VIDEO_ENC_PS_H264_SPS,
                      sps->base.seq_parameter_set_id, &out);
      }
      for (i = 0; i < params->vk.h264_enc.h264_pps_count; i++) {
         struct vk_video_h264_pps *pps = &params->vk.h264_enc.h264_pps[i];

         memset(&out, 0, sizeof(out));
         panvk_video_enc_override_h264_pps(&pps->base,
                                           params->vk.h264_enc.profile_idc,
                                           &out);
         ps_apply_one(params, PANVK_VIDEO_ENC_PS_H264_PPS,
                      pps->base.pic_parameter_set_id, &out);
      }
      break;
   case VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR:
      for (i = 0; i < params->vk.h265_enc.h265_vps_count; i++) {
         struct vk_video_h265_vps *vps = &params->vk.h265_enc.h265_vps[i];

         memset(&out, 0, sizeof(out));
         panvk_video_enc_override_h265_vps(&vps->base, &out);
         ps_apply_one(params, PANVK_VIDEO_ENC_PS_H265_VPS,
                      vps->base.vps_video_parameter_set_id, &out);
      }
      for (i = 0; i < params->vk.h265_enc.h265_sps_count; i++) {
         struct vk_video_h265_sps *sps = &params->vk.h265_enc.h265_sps[i];

         memset(&out, 0, sizeof(out));
         panvk_video_enc_override_h265_sps(&sps->base, &out);
         ps_apply_one(params, PANVK_VIDEO_ENC_PS_H265_SPS,
                      sps->base.sps_seq_parameter_set_id, &out);
      }
      for (i = 0; i < params->vk.h265_enc.h265_pps_count; i++) {
         struct vk_video_h265_pps *pps = &params->vk.h265_enc.h265_pps[i];

         memset(&out, 0, sizeof(out));
         panvk_video_enc_override_h265_pps(&pps->base, &out);
         ps_apply_one(params, PANVK_VIDEO_ENC_PS_H265_PPS,
                      pps->base.pps_pic_parameter_set_id, &out);
      }
      break;
   default:
      break;
   }
   return VK_SUCCESS;
}

/* 模板对象的位图随新对象：模板里的参数集已经覆盖过，重运行覆盖找不出改动，不复制就
 * 丢了"改过"这一事实。模板的编码操作与本对象不同时按没有模板处理（规范只允许同一
 * 编码操作的模板）。 */
static void
ps_copy_template_bits(struct panvk_video_session_params *params,
                      VkVideoSessionParametersKHR videoSessionParametersTemplate)
{
   VK_FROM_HANDLE(vk_video_session_parameters, templ_vk,
                  videoSessionParametersTemplate);
   struct panvk_video_session_params *templ;

   if (templ_vk == NULL || templ_vk->op != params->vk.op)
      return;
   templ = (struct panvk_video_session_params *)templ_vk;
   memcpy(params->modified, templ->modified, sizeof(params->modified));
}

VkResult
panvk_video_enc_params_create(
   struct panvk_device *device,
   const VkVideoSessionParametersCreateInfoKHR *pCreateInfo,
   const VkAllocationCallbacks *pAllocator,
   VkVideoSessionParametersKHR *pVideoSessionParameters)
{
   struct panvk_video_session_params *params;
   VkResult result;

   params = vk_video_session_parameters_create(&device->vk, pCreateInfo,
                                               pAllocator, sizeof(*params));
   if (params == NULL)
      return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);

   ps_copy_template_bits(params, pCreateInfo->videoSessionParametersTemplate);
   result = ps_apply_all(params, true);
   if (result != VK_SUCCESS) {
      /* 拒绝（隔行的 H.264 SPS）：对象还没交给应用，放净后回拒绝的码。原因行已经由
       * ps_h264_sps_check 写过。 */
      vk_video_session_parameters_destroy(&device->vk, pAllocator, &params->vk);
      return result;
   }

   *pVideoSessionParameters = vk_video_session_parameters_to_handle(&params->vk);
   return VK_SUCCESS;
}

VkResult
panvk_video_enc_params_update(
   struct vk_video_session_parameters *vk_params,
   const VkVideoSessionParametersUpdateInfoKHR *pUpdateInfo)
{
   struct panvk_video_session_params *params =
      (struct panvk_video_session_params *)vk_params;
   VkResult result;

   result = ps_update_check_h264(params, pUpdateInfo);
   if (result != VK_SUCCESS)
      return result;

   result = vk_video_session_parameters_update(vk_params, pUpdateInfo);
   if (result != VK_SUCCESS)
      return result;

   return ps_apply_all(params, false);
}

/* ------------------------------------------------------------------ */
/* 取回                                                                */
/* ------------------------------------------------------------------ */

/* 编号在对象里不存在：应用违反了 vkGetEncodedVideoSessionParametersKHR 的合法使用
 * （请求的参数集编号必须已经在对象里），驱动按拒绝处理，写一行原因。返回码取
 * VK_ERROR_UNKNOWN：这个命令的 errorcodes 只有 VK_ERROR_OUT_OF_HOST_MEMORY、
 * VK_ERROR_OUT_OF_DEVICE_MEMORY、VK_ERROR_UNKNOWN 与 VK_ERROR_VALIDATION_FAILED
 * （vk.xml 的这一条），规范正文只描述成功与 VK_INCOMPLETE。UNKNOWN 在这四个里，
 * 语义就是应用给了驱动不能照办的输入；单测按它核对。 */
static VkResult
ps_refuse_missing(struct panvk_video_session_params *params,
                  enum panvk_video_enc_ps_kind kind, const char *field,
                  uint32_t id)
{
   static const enum panvk_video_enc_ps_reason reasons[] = {
      [PANVK_VIDEO_ENC_PS_H264_SPS] = PANVK_VIDEO_ENC_PS_REASON_MISSING_H264_SPS,
      [PANVK_VIDEO_ENC_PS_H264_PPS] = PANVK_VIDEO_ENC_PS_REASON_MISSING_H264_PPS,
      [PANVK_VIDEO_ENC_PS_H265_VPS] = PANVK_VIDEO_ENC_PS_REASON_MISSING_H265_VPS,
      [PANVK_VIDEO_ENC_PS_H265_SPS] = PANVK_VIDEO_ENC_PS_REASON_MISSING_H265_SPS,
      [PANVK_VIDEO_ENC_PS_H265_PPS] = PANVK_VIDEO_ENC_PS_REASON_MISSING_H265_PPS,
   };
   uint32_t count;

   if ((uint32_t)kind < ARRAY_SIZE(reasons) &&
       ps_reason_should_log(params, reasons[kind], id, &count))
      mesa_logw("panvk: video session parameters %p: cannot encode %s (field=%s "
                "value=%u); no such parameter set in the object (count=%u)",
                (void *)params, ps_kind_name(kind), field, id, count);
   return VK_ERROR_UNKNOWN;
}

/* 第二遍写出的字节数与第一遍报的长度不符：运行时的编码器在容量不够时停写、只把写
 * 出的字节数累加回去（vl_bitstream 的 overflow），码流因此是截断的，不能回
 * VK_SUCCESS。容量是驱动自己按第一遍的长度给的，走到这里说明两遍不一致（编码器依
 * 赖的输入在两遍之间变了，或者长度算错），回 VK_ERROR_UNKNOWN 并在日志里给出两份
 * 长度，不把半截码流当成成功交出去。*pDataSize 与上面几条拒绝一样不写。 */
static VkResult
ps_refuse_truncated(struct panvk_video_session_params *params,
                    enum panvk_video_enc_ps_kind kind, uint32_t id,
                    size_t size, size_t written)
{
   uint32_t count;

   if (ps_reason_should_log(params, PANVK_VIDEO_ENC_PS_REASON_TRUNCATED_PS, id,
                            &count))
      mesa_logw("panvk: video session parameters %p: cannot encode %s id %u "
                "(field=pDataSize value=%zu); the encoder stopped after %zu "
                "bytes, the parameter set is truncated (count=%u)",
                (void *)params, ps_kind_name(kind), id, size, written, count);
   return VK_ERROR_UNKNOWN;
}

/* 一份参数集的覆盖位（编号不在取值域内时为假）。 */
static VkBool32
ps_modified(const struct panvk_video_session_params *params,
            enum panvk_video_enc_ps_kind kind, uint32_t id)
{
   if (!ps_id_valid(kind, id))
      return VK_FALSE;
   return ps_bit_test_atomic(params->modified[kind], id) ? VK_TRUE : VK_FALSE;
}

/* ------------------------------------------------------------------ */
/* 覆盖位的查询（录制一侧取参数集部分）                                 */
/* ------------------------------------------------------------------ */

/* 覆盖位里的参数集部分（panvk_video_enc.h 的 panvk_video_enc_params_override_bits）：
 * 按本帧的参数集编号取"改过"位，改过一份就回 PARAMETER_SET 一位。
 *
 * 不查对象里有没有该编号的参数集：位图只为对象里有的参数集置位（ps_apply_one 的调
 * 用点遍历对象里的全部参数集），编号对不上的位因此恒为 0。
 *
 * 读位图用原子读（ps_bit_test_atomic）：录制这条命令的线程与 update 参数对象的线程
 * 可以并行（规范允许录制引用此前已加入的参数集，同时有 update 在加入新项），读到的是
 * 那次置位之前或之后的值，两种取值都符合规范。已经记下的记录不受此后的 update 影响：
 * 本函数在录制时调用一次，结果存进记录。
 *
 * 查询不写原因：句柄为空、对象不是编码对象、编码格式与对象不符时都回 0。这是查询，
 * 不是拒绝——录制一侧用它算出覆盖位，帧本身的不合格另有拒绝路径写原因，这一处再写
 * 会把同一类原因分散到两行。 */
uint32_t
panvk_video_enc_params_override_bits(
   const struct vk_video_session_parameters *params, uint32_t codec,
   uint32_t vps_id, uint32_t sps_id, uint32_t pps_id)
{
   const struct panvk_video_session_params *ps;
   bool modified = false;

   if (params == NULL)
      return 0u;
   /* 外层结构与运行时结构同址（见文件头），指针可以直接换用。 */
   ps = (const struct panvk_video_session_params *)params;

   switch (params->op) {
   case VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR:
      if (codec != (uint32_t)PANVK_VIDEO_ENC_CODEC_H264)
         return 0u;
      modified = ps_modified(ps, PANVK_VIDEO_ENC_PS_H264_SPS, sps_id) ||
                 ps_modified(ps, PANVK_VIDEO_ENC_PS_H264_PPS, pps_id);
      break;
   case VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR:
      if (codec != (uint32_t)PANVK_VIDEO_ENC_CODEC_H265)
         return 0u;
      /* H.265 的 SPS 里的 VPS 编号与 PPS 里的两个编号各自是一份参数集的编号。 */
      modified = ps_modified(ps, PANVK_VIDEO_ENC_PS_H265_VPS, vps_id) ||
                 ps_modified(ps, PANVK_VIDEO_ENC_PS_H265_SPS, sps_id) ||
                 ps_modified(ps, PANVK_VIDEO_ENC_PS_H265_PPS, pps_id);
      break;
   default:
      return 0u;
   }

   return modified ? PANVK_VIDEO_ENC_CMD_OVERRIDE_PARAMETER_SET : 0u;
}

VkResult
panvk_video_enc_params_get_encoded(
   VkDevice _device,
   const VkVideoEncodeSessionParametersGetInfoKHR *pVideoSessionParametersInfo,
   VkVideoEncodeSessionParametersFeedbackInfoKHR *pFeedbackInfo,
   size_t *pDataSize, void *pData)
{
   VK_FROM_HANDLE(vk_video_session_parameters, vk_params,
                  pVideoSessionParametersInfo->videoSessionParameters);
   struct panvk_video_session_params *params;
   size_t total_size = 0;
   VkBool32 has_overrides = VK_FALSE;

   (void)_device;

   if (vk_params == NULL) {
      uint32_t count;

      if (ps_null_object_should_log(&count))
         mesa_logw("panvk: vkGetEncodedVideoSessionParameters: refused (field="
                   "videoSessionParameters value=VK_NULL_HANDLE); the handle is "
                   "VK_NULL_HANDLE (count=%u)", count);
      return VK_ERROR_UNKNOWN;
   }
   params = (struct panvk_video_session_params *)vk_params;
   if (pDataSize == NULL) {
      uint32_t count;

      if (ps_reason_should_log(params, PANVK_VIDEO_ENC_PS_REASON_NULL_DATA_SIZE,
                               0u, &count))
         mesa_logw("panvk: video session parameters %p: "
                   "vkGetEncodedVideoSessionParameters: refused (field=pDataSize "
                   "value=NULL); the size is not reported (count=%u)",
                   (void *)params, count);
      return VK_ERROR_UNKNOWN;
   }

   switch (vk_params->op) {
   case VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR: {
      const VkVideoEncodeH264SessionParametersGetInfoKHR *get_info =
         vk_find_struct_const(
            pVideoSessionParametersInfo->pNext,
            VIDEO_ENCODE_H264_SESSION_PARAMETERS_GET_INFO_KHR);
      VkVideoEncodeH264SessionParametersFeedbackInfoKHR *h264_feedback =
         pFeedbackInfo != NULL
            ? vk_find_struct(pFeedbackInfo->pNext,
                             VIDEO_ENCODE_H264_SESSION_PARAMETERS_FEEDBACK_INFO_KHR)
            : NULL;
      const StdVideoH264SequenceParameterSet *sps = NULL;
      const StdVideoH264PictureParameterSet *pps = NULL;
      const bool high = params->vk.h264_enc.profile_idc ==
                        STD_VIDEO_H264_PROFILE_IDC_HIGH;
      size_t sps_size = 0;
      size_t pps_size = 0;
      size_t written = 0;
      VkBool32 sps_over = VK_FALSE;
      VkBool32 pps_over = VK_FALSE;

      if (get_info == NULL) {
         uint32_t count;

         if (ps_reason_should_log(
                params, PANVK_VIDEO_ENC_PS_REASON_MISSING_H264_GET_INFO, 0u,
                &count))
            mesa_logw("panvk: video session parameters %p: cannot encode H.264 "
                      "parameter sets (field=pNext value=NULL); the H.264 get "
                      "info structure is missing (count=%u)", (void *)params,
                      count);
         return VK_ERROR_UNKNOWN;
      }
      if (get_info->writeStdSPS) {
         sps = vk_video_find_h264_enc_std_sps(&params->vk, get_info->stdSPSId);
         if (sps == NULL)
            return ps_refuse_missing(params, PANVK_VIDEO_ENC_PS_H264_SPS,
                                     "stdSPSId", get_info->stdSPSId);
         /* 第一遍不给缓冲，走运行时的内部缓冲：它以 VL_BITSTREAM_MAX_BUFFER
          * （vl_bitstream.h）起步，装不下就加长，所以这里报出的是真实长度——带大
          * VUI 或 HRD 的合法 SPS 超过 256 字节也不截断。第二遍按这个长度写用户缓
          * 冲，写出的字节数与第一遍不符时拒绝（见 ps_refuse_truncated）。 */
         vk_video_encode_h264_sps(sps, 0, &sps_size, NULL);
         sps_over = ps_modified(params, PANVK_VIDEO_ENC_PS_H264_SPS,
                                get_info->stdSPSId);
      }
      if (get_info->writeStdPPS) {
         pps = vk_video_find_h264_enc_std_pps(&params->vk, get_info->stdPPSId);
         if (pps == NULL)
            return ps_refuse_missing(params, PANVK_VIDEO_ENC_PS_H264_PPS,
                                     "stdPPSId", get_info->stdPPSId);
         vk_video_encode_h264_pps(pps, high, 0, &pps_size, NULL);
         pps_over = ps_modified(params, PANVK_VIDEO_ENC_PS_H264_PPS,
                                get_info->stdPPSId);
      }
      total_size = sps_size + pps_size;
      has_overrides = (VkBool32)((sps_over || pps_over) ? VK_TRUE : VK_FALSE);
      if (h264_feedback != NULL) {
         h264_feedback->hasStdSPSOverrides = sps_over;
         h264_feedback->hasStdPPSOverrides = pps_over;
      }
      if (pData != NULL && *pDataSize >= total_size) {
         if (sps != NULL) {
            vk_video_encode_h264_sps(sps, total_size, &written, pData);
            if (written != sps_size)
               return ps_refuse_truncated(params, PANVK_VIDEO_ENC_PS_H264_SPS,
                                          get_info->stdSPSId, sps_size, written);
         }
         if (pps != NULL) {
            written = 0;
            vk_video_encode_h264_pps(pps, high, total_size - sps_size, &written,
                                     (char *)pData + sps_size);
            if (written != pps_size)
               return ps_refuse_truncated(params, PANVK_VIDEO_ENC_PS_H264_PPS,
                                          get_info->stdPPSId, pps_size, written);
         }
      }
      break;
   }
   case VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR: {
      const VkVideoEncodeH265SessionParametersGetInfoKHR *get_info =
         vk_find_struct_const(
            pVideoSessionParametersInfo->pNext,
            VIDEO_ENCODE_H265_SESSION_PARAMETERS_GET_INFO_KHR);
      VkVideoEncodeH265SessionParametersFeedbackInfoKHR *h265_feedback =
         pFeedbackInfo != NULL
            ? vk_find_struct(pFeedbackInfo->pNext,
                             VIDEO_ENCODE_H265_SESSION_PARAMETERS_FEEDBACK_INFO_KHR)
            : NULL;
      const StdVideoH265VideoParameterSet *vps = NULL;
      const StdVideoH265SequenceParameterSet *sps = NULL;
      const StdVideoH265PictureParameterSet *pps = NULL;
      size_t vps_size = 0;
      size_t sps_size = 0;
      size_t pps_size = 0;
      size_t written = 0;
      VkBool32 vps_over = VK_FALSE;
      VkBool32 sps_over = VK_FALSE;
      VkBool32 pps_over = VK_FALSE;

      if (get_info == NULL) {
         uint32_t count;

         if (ps_reason_should_log(
                params, PANVK_VIDEO_ENC_PS_REASON_MISSING_H265_GET_INFO, 0u,
                &count))
            mesa_logw("panvk: video session parameters %p: cannot encode H.265 "
                      "parameter sets (field=pNext value=NULL); the H.265 get "
                      "info structure is missing (count=%u)", (void *)params,
                      count);
         return VK_ERROR_UNKNOWN;
      }
      if (get_info->writeStdVPS) {
         vps = vk_video_find_h265_enc_std_vps(&params->vk, get_info->stdVPSId);
         if (vps == NULL)
            return ps_refuse_missing(params, PANVK_VIDEO_ENC_PS_H265_VPS,
                                     "stdVPSId", get_info->stdVPSId);
         /* 同 H.264 一条：第一遍走运行时的可增长内部缓冲，这里报出的也是真实长度。 */
         vk_video_encode_h265_vps(vps, 0, &vps_size, NULL);
         vps_over = ps_modified(params, PANVK_VIDEO_ENC_PS_H265_VPS,
                                get_info->stdVPSId);
      }
      if (get_info->writeStdSPS) {
         sps = vk_video_find_h265_enc_std_sps(&params->vk, get_info->stdSPSId);
         if (sps == NULL)
            return ps_refuse_missing(params, PANVK_VIDEO_ENC_PS_H265_SPS,
                                     "stdSPSId", get_info->stdSPSId);
         vk_video_encode_h265_sps(sps, 0, &sps_size, NULL);
         sps_over = ps_modified(params, PANVK_VIDEO_ENC_PS_H265_SPS,
                                get_info->stdSPSId);
      }
      if (get_info->writeStdPPS) {
         pps = vk_video_find_h265_enc_std_pps(&params->vk, get_info->stdPPSId);
         if (pps == NULL)
            return ps_refuse_missing(params, PANVK_VIDEO_ENC_PS_H265_PPS,
                                     "stdPPSId", get_info->stdPPSId);
         vk_video_encode_h265_pps(pps, 0, &pps_size, NULL);
         pps_over = ps_modified(params, PANVK_VIDEO_ENC_PS_H265_PPS,
                                get_info->stdPPSId);
      }
      total_size = vps_size + sps_size + pps_size;
      has_overrides =
         (VkBool32)((vps_over || sps_over || pps_over) ? VK_TRUE : VK_FALSE);
      if (h265_feedback != NULL) {
         h265_feedback->hasStdVPSOverrides = vps_over;
         h265_feedback->hasStdSPSOverrides = sps_over;
         h265_feedback->hasStdPPSOverrides = pps_over;
      }
      if (pData != NULL && *pDataSize >= total_size) {
         if (vps != NULL) {
            vk_video_encode_h265_vps(vps, total_size, &written, pData);
            if (written != vps_size)
               return ps_refuse_truncated(params, PANVK_VIDEO_ENC_PS_H265_VPS,
                                          get_info->stdVPSId, vps_size, written);
         }
         if (sps != NULL) {
            written = 0;
            vk_video_encode_h265_sps(sps, total_size - vps_size, &written,
                                     (char *)pData + vps_size);
            if (written != sps_size)
               return ps_refuse_truncated(params, PANVK_VIDEO_ENC_PS_H265_SPS,
                                          get_info->stdSPSId, sps_size, written);
         }
         if (pps != NULL) {
            written = 0;
            vk_video_encode_h265_pps(pps, total_size - vps_size - sps_size,
                                     &written,
                                     (char *)pData + vps_size + sps_size);
            if (written != pps_size)
               return ps_refuse_truncated(params, PANVK_VIDEO_ENC_PS_H265_PPS,
                                          get_info->stdPPSId, pps_size, written);
         }
      }
      break;
   }
   default: {
      uint32_t count;

      if (ps_reason_should_log(params, PANVK_VIDEO_ENC_PS_REASON_UNSUPPORTED_OP,
                               0u, &count))
         mesa_logw("panvk: video session parameters %p: cannot encode parameter "
                   "sets (field=codecOperation value=0x%x); only H.264 and H.265 "
                   "encode objects hold an encoded form (count=%u)",
                   (void *)params, (uint32_t)vk_params->op, count);
      return VK_ERROR_UNKNOWN;
   }
   }

   if (pFeedbackInfo != NULL)
      pFeedbackInfo->hasOverrides = has_overrides;

   /* 反馈位在 pData 为 NULL 与返回 VK_INCOMPLETE 时也要填（规范明说）。容量不足时
    * 一个字节都不写，*pDataSize 写 0；够写时上面已经按真实长度写完。 */
   if (pData != NULL && *pDataSize < total_size) {
      *pDataSize = 0;
      return VK_INCOMPLETE;
   }

   *pDataSize = total_size;
   return VK_SUCCESS;
}

/* vkGetEncodedVideoSessionParametersKHR 的入口。本文件只在 Windows 档编，其它档这个
 * 符号弱引用为 0，与编码的其它入口相同。 */
VKAPI_ATTR VkResult VKAPI_CALL
panvk_GetEncodedVideoSessionParametersKHR(
   VkDevice device,
   const VkVideoEncodeSessionParametersGetInfoKHR *pVideoSessionParametersInfo,
   VkVideoEncodeSessionParametersFeedbackInfoKHR *pFeedbackInfo,
   size_t *pDataSize, void *pData)
{
   return panvk_video_enc_params_get_encoded(device, pVideoSessionParametersInfo,
                                             pFeedbackInfo, pDataSize, pData);
}
