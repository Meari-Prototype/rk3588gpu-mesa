/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频编码会话参数的覆盖与取回单测（panvk_video_enc_params.c 的五个覆盖函数、会话
 * 参数对象的建与更新，以及 vkGetEncodedVideoSessionParametersKHR）。
 *
 * 设备用 panvk_video_session_test_device_create（最小的逻辑设备，没有视频对象与队列），
 * 会话走 panvk_CreateVideoSessionKHR 的编码一支，参数对象走
 * panvk_CreateVideoSessionParametersKHR 与 _Update。对象里的参数集经运行时的
 * vk_video_find_h26x_enc_std_* 取出来逐字段核对；覆盖位经
 * vkGetEncodedVideoSessionParametersKHR 的反馈结构核对。
 *
 * 入参是 FFmpeg 的缺省参数集（真实输入）：
 *   · vulkan_encode_h264.c 的 init_sequence_headers → ff_hw_base_encode_init_params_h264
 *     （hw_base_encode_h264.c）：profile_idc 取最后一个支持的 profile（本机 High 100）、
 *     level_idc 按 1920×1080 与 30 帧/秒取 50、chroma_format_idc 1、两个位深 0、
 *     log2_max_frame_num_minus4 4、pic_order_cnt_type = 有 B 帧时 0 否则 2、
 *     log2_max_pic_order_cnt_lsb_minus4 4（类型 0）、max_num_ref_frames =
 *     dpb_frames = 1 + B 帧深度、1920×1080 的宏块数、frame_mbs_only_flag 1、
 *     direct_8x8_inference_flag 1、无裁剪；PPS 的 entropy_coding_mode_flag 在
 *     Baseline 为 0、其余为 1，两个参考列表的缺省数量 0，pic_init_qp_minus26 0
 *     （DEFAULT 码率控制时固定 QP 26），High 的 transform_8x8_mode_flag 1。
 *   · vulkan_encode_h265.c 与 hw_base_encode_h265.c：VPS 的 vps_max_sub_layers_minus1 0、
 *     max_dec_pic_buffering_minus1 1 + B 帧深度、max_num_reorder_pics B 帧深度；
 *     SPS 的 CTB 32（log2_diff_max_min_luma_coding_block_size 2）、变换块 4～32
 *     （log2_min 0、log2_diff 3）、两个变换层次深度 3、amp_enabled_flag 1、
 *     sample_adaptive_offset_enabled_flag 0、sps_temporal_mvp_enabled_flag 0、
 *     pcm_enabled_flag 0、num_short_term_ref_pic_sets 0、log2_max_pic_order_cnt_lsb_minus4 8、
 *     宽高写编码器 surface 的尺寸（按 32 对齐）并按裁剪窗收到编码尺寸
 *     （hw_base_encode_h265.c 的 pic_width/height_in_luma_samples 取 base_ctx 的
 *     surface 宽高，conf_win_*_offset 按 surface 与 avctx 的宽高之差除以 2）；
 *     PPS 的两个参考列表缺省数量 0、init_qp_minus26 0、cu_qp_delta_enabled_flag 1
 *     （非 DISABLED 码率控制）、diff_cu_qp_delta_depth 0、
 *     pps_loop_filter_across_slices_enabled_flag 1、去块的 control_present 与 disabled
 *     与两个偏移 0（FFmpeg 从不写 deblocking_filter_control_present_flag；库写 1，
 *     这是本库与 FFmpeg 的一处差别，覆盖后它为 1）。
 *   FFmpeg 的枚举里"未定"取值（STD_VIDEO_*_INVALID）另起一份 SPS 与 PPS，见用例 10。
 *
 * 用例：
 *   1. H.264 High、POC 类型 0 的一组（有 B 帧：max_num_ref_frames 2）：SPS 与 PPS 的
 *      每一项与覆盖表相同，反馈的 hasStdSPSOverrides、hasStdPPSOverrides、
 *      hasOverrides 都为真。其中 direct_8x8_inference_flag 与
 *      constrained_intra_pred_flag 取与库不同的应用值，核对覆盖不改它们。
 *   2. H.264 High、POC 类型 2 的一组（无 B 帧）：pic_order_cnt_type 改成 0，
 *      log2_max_pic_order_cnt_lsb_minus4 按脚本第 4 节取 5（min(12, max(0, 4 + 1))）。
 *   3. profile 66 与 77 的 PPS：66 的 entropy_coding_mode_flag 覆盖为 0、8×8 变换
 *      覆盖为 0；77 的熵编码保留 1、8×8 变换覆盖为 0；另带 1 的两个参考列表缺省
 *      数量、加权预测、缩放表等按表覆盖。
 *   4. 全部字段已是库取值的一组（两种格式）：覆盖函数不改、反馈的 hasOverrides 为假。
 *   5. H.265 的 FFmpeg 缺省一组：VPS、SPS、PPS 逐项与覆盖表相同。强帧内平滑取 0
 *      （库写 1），核对覆盖不改它。PPS 的去块 control_present 由 0 改成库的 1，因此
 *      这一份 PPS 也算改过。
 *   6. H.265 的尺寸覆盖：脚本第 5 节的五个尺寸各一份（纯函数，不经对象）。
 *   7. 模板：以覆盖过的对象作模板建新对象，新对象的覆盖位随模板。
 *   8. 更新：追加一个 PPS 只置它的位。
 *   9. 取回：三种容量（总长减一：不写、*pDataSize 为 0、返回 VK_INCOMPLETE，用 0xa5
 *      填充的缓冲原样；恰好；总长加一：多出的那一个字节不动），写出的 SPS 用本文件的
 *      位读取器解析回来与覆盖后的结构相同；请求的编号不存在时返回 VK_ERROR_UNKNOWN。
 *  10. 三个"未定"枚举值各一份 SPS：不改它们，profile_idc 与 level_idc 另写一行原因。
 *  11. videoMaintenance2 的禁止覆盖项（H.264 的 profile_idc、level_idc、
 *      chroma_format_idc、VUI 各项；H.265 的 profile_tier_level 各项、chroma_format_idc、
 *      VUI 各项）在覆盖前后逐项相同。
 *  12. 隔行的 H.264 SPS：建立与更新都拒绝，返回 VK_ERROR_INVALID_VIDEO_STD_PARAMETERS_KHR，
 *      对象不生成、更新不改对象。
 *  13. 位图的编号域：H.264 PPS 编号 200（第七个字）与 H.265 PPS 编号 40（第二个字）
 *      的置位与取回，以及同一对象里不存在的编号仍返回 VK_ERROR_UNKNOWN。
 *  14. H.265 PPS 的去块三项给非缺省值（disabled 1、beta 3、tc -2）：覆盖把三项拉回 0，
 *      deblocking_filter_override_enabled_flag 仍为 0。
 *  15. 覆盖位的查询（panvk_video_enc_params_override_bits）：改过的编号回参数集位，
 *      未改的、超出取值域的编号与空句柄回 0，编码格式与对象不符、对象是解码参数对象
 *      也返回 0。
 *  16. 超过 256 字节的合法 SPS（大 VUI/HRD，约 545 字节）：第一遍报出的长度等于运行
 *      时直接写出的大缓冲长度、大于 256，第二遍写出的字节数与它一致、内容逐字节相同，
 *      尾字节是 rbsp_trailing 的那一位，容量之外不动。
 */
// 文档：VID-VKV-ENC

#include "gen_macros.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vk_video.h"

#include "panvk_entrypoints.h"
#include "panvk_video.h"
#include "panvk_video_enc.h"
#include "panvk_video_enc_rules.h"

static VkDevice test_device;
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

/* 缓冲里的每一个字节都是 value：核对"不写"与"不写过头"。 */
static bool
all_bytes(const uint8_t *data, size_t size, uint8_t value)
{
   size_t i;

   for (i = 0; i < size; i++) {
      if (data[i] != value)
         return false;
   }
   return true;
}

/* ------------------------------------------------------------------ */
/* 环境与 profile                                                      */
/* ------------------------------------------------------------------ */

static void
env_init(void)
{
   test_device = panvk_video_session_test_device_create();
   CHECK(test_device != VK_NULL_HANDLE, "the test device was not created");
}

static void
env_fini(void)
{
   panvk_video_session_test_device_destroy(test_device);
   test_device = VK_NULL_HANDLE;
}

/* 一份编码 profile 的填法照 FFmpeg 的 vulkan_encode.c：4:2:0、两个 8 位，"
 * 编码操作按格式给。 */
static void
profile_init(VkVideoProfileInfoKHR *profile,
             VkVideoEncodeH264ProfileInfoKHR *h264,
             VkVideoEncodeH265ProfileInfoKHR *h265,
             enum panvk_video_enc_codec codec, uint32_t profile_idc)
{
   memset(profile, 0, sizeof(*profile));
   profile->sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
   profile->chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
   profile->lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
   profile->chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;

   if (codec == PANVK_VIDEO_ENC_CODEC_H264) {
      memset(h264, 0, sizeof(*h264));
      h264->sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_PROFILE_INFO_KHR;
      h264->stdProfileIdc = (StdVideoH264ProfileIdc)profile_idc;
      profile->videoCodecOperation = VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR;
      profile->pNext = h264;
   } else {
      memset(h265, 0, sizeof(*h265));
      h265->sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_PROFILE_INFO_KHR;
      h265->stdProfileIdc = (StdVideoH265ProfileIdc)profile_idc;
      profile->videoCodecOperation = VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR;
      profile->pNext = h265;
   }
}

/* 建一个编码会话：尺寸、DPB 槽与活动参考数取能力报的值，图像格式取编码的 4:2:0
 * 8 位格式，标头版本取能力报的值（FFmpeg 的建会话填法）。 */
static VkResult
session_create(enum panvk_video_enc_codec codec, uint32_t profile_idc,
               uint32_t width, uint32_t height, VkVideoSessionKHR *out)
{
   struct panvk_video_enc_caps caps;
   VkVideoProfileInfoKHR profile;
   VkVideoEncodeH264ProfileInfoKHR h264;
   VkVideoEncodeH265ProfileInfoKHR h265;
   VkExtensionProperties header;
   VkVideoSessionCreateInfoKHR info;

   profile_init(&profile, &h264, &h265, codec, profile_idc);
   panvk_video_enc_caps_get(codec, &caps);

   memset(&header, 0, sizeof(header));
   snprintf(header.extensionName, sizeof(header.extensionName), "%s",
            caps.std_header_version_name);
   header.specVersion = caps.std_header_version;

   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_CREATE_INFO_KHR;
   info.flags =
      VK_VIDEO_SESSION_CREATE_ALLOW_ENCODE_PARAMETER_OPTIMIZATIONS_BIT_KHR;
   info.pVideoProfile = &profile;
   info.pictureFormat = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
   info.referencePictureFormat = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
   info.maxCodedExtent.width = width;
   info.maxCodedExtent.height = height;
   info.maxDpbSlots = caps.max_dpb_slots;
   info.maxActiveReferencePictures = caps.max_active_reference_pictures;
   info.pStdHeaderVersion = &header;

   *out = VK_NULL_HANDLE;
   return panvk_CreateVideoSessionKHR(test_device, &info, NULL, out);
}

/* ------------------------------------------------------------------ */
/* FFmpeg 的缺省参数集                                                  */
/* ------------------------------------------------------------------ */

struct h264_units {
   StdVideoH264SequenceParameterSet sps;
   StdVideoH264SequenceParameterSetVui vui;
   StdVideoH264HrdParameters vui_hrd;
   StdVideoH264ScalingLists scaling;
   StdVideoH264PictureParameterSet pps;
};

/* 按 FFmpeg 的 hw_base_encode_h264.c 填一份 SPS 与 PPS。max_b_depth 是 B 帧深度
 * （vulkan_encode.c 取 avctx->max_b_frames）。PPS 的熵编码、8×8 变换、两个参考列表由
 * 调用方在返回后改（用例 3 按 profile 与"应用给得不合库的规则"另填）。 */
static void
h264_units_ffmpeg(struct h264_units *units, uint32_t width, uint32_t height,
                  StdVideoH264ProfileIdc profile_idc, int32_t max_b_depth,
                  uint8_t pps_id)
{
   memset(units, 0, sizeof(*units));

   /* VUI：FFmpeg 填的项（video_format 5 = 未指定，时间信息按 30 帧/秒，
    * bitstream_restriction 的两项按 B 帧深度）。 */
   units->vui.flags.video_signal_type_present_flag = 1;
   units->vui.video_format = 5;
   units->vui.flags.timing_info_present_flag = 1;
   units->vui.num_units_in_tick = 1;
   units->vui.time_scale = 60;
   units->vui.flags.fixed_frame_rate_flag = 1;
   units->vui.flags.bitstream_restriction_flag = 1;
   units->vui.max_num_reorder_frames = (uint32_t)max_b_depth;
   units->vui.max_dec_frame_buffering = (uint32_t)max_b_depth + 1u;

   units->sps.profile_idc = profile_idc;
   units->sps.flags.constraint_set1_flag =
      (profile_idc == STD_VIDEO_H264_PROFILE_IDC_BASELINE ||
       profile_idc == STD_VIDEO_H264_PROFILE_IDC_MAIN)
         ? 1u
         : 0u;
   units->sps.flags.constraint_set4_flag =
      (profile_idc == STD_VIDEO_H264_PROFILE_IDC_MAIN ||
       profile_idc == STD_VIDEO_H264_PROFILE_IDC_HIGH)
         ? 1u
         : 0u;
   units->sps.flags.constraint_set5_flag = units->sps.flags.constraint_set4_flag;
   units->sps.level_idc = STD_VIDEO_H264_LEVEL_IDC_5_0;
   units->sps.chroma_format_idc = STD_VIDEO_H264_CHROMA_FORMAT_IDC_420;
   units->sps.seq_parameter_set_id = 0u;
   units->sps.log2_max_frame_num_minus4 = 4u;
   units->sps.pic_order_cnt_type = max_b_depth != 0
                                      ? STD_VIDEO_H264_POC_TYPE_0
                                      : STD_VIDEO_H264_POC_TYPE_2;
   if (units->sps.pic_order_cnt_type == STD_VIDEO_H264_POC_TYPE_0)
      units->sps.log2_max_pic_order_cnt_lsb_minus4 = 4u;
   units->sps.max_num_ref_frames = (uint8_t)(1 + max_b_depth);
   /* FFmpeg 的宏块数按 16 向上对齐（vulkan_encode_h264.c 的 mb_width、mb_height）。 */
   units->sps.pic_width_in_mbs_minus1 = (width + 15u) / 16u - 1u;
   units->sps.pic_height_in_map_units_minus1 = (height + 15u) / 16u - 1u;
   units->sps.flags.frame_mbs_only_flag = 1u;
   units->sps.flags.direct_8x8_inference_flag = 1u;
   units->sps.flags.vui_parameters_present_flag = 1u;
   units->sps.pSequenceParameterSetVui = &units->vui;

   units->pps.seq_parameter_set_id = 0u;
   units->pps.pic_parameter_set_id = pps_id;
   units->pps.flags.entropy_coding_mode_flag =
      profile_idc == STD_VIDEO_H264_PROFILE_IDC_BASELINE ? 0u : 1u;
   units->pps.num_ref_idx_l0_default_active_minus1 = 0u;
   units->pps.num_ref_idx_l1_default_active_minus1 = 0u;
   units->pps.pic_init_qp_minus26 = 0;
   /* FFmpeg 不写 deblocking_filter_control_present_flag，留下结构里的 0；库写 1。 */
   units->pps.flags.deblocking_filter_control_present_flag = 0u;
   if (profile_idc == STD_VIDEO_H264_PROFILE_IDC_BASELINE ||
       profile_idc == STD_VIDEO_H264_PROFILE_IDC_MAIN) {
      units->pps.flags.transform_8x8_mode_flag = 0u;
   } else {
      units->pps.flags.transform_8x8_mode_flag = 1u;
   }
}

/* 一份"各项都已是库的取值"的 H.264 SPS 与 PPS（venc_h264_ps.c 的 ps_from_config 与
 * put_sps、put_pps 的取值），用于"覆盖函数不改"的一组。 */
static void
h264_units_library(struct h264_units *units, uint32_t width, uint32_t height)
{
   memset(units, 0, sizeof(*units));

   units->sps.profile_idc = STD_VIDEO_H264_PROFILE_IDC_HIGH;
   units->sps.level_idc = STD_VIDEO_H264_LEVEL_IDC_5_0;
   units->sps.chroma_format_idc = STD_VIDEO_H264_CHROMA_FORMAT_IDC_420;
   units->sps.seq_parameter_set_id = 0u;
   units->sps.log2_max_frame_num_minus4 = 12u;
   units->sps.pic_order_cnt_type = STD_VIDEO_H264_POC_TYPE_0;
   units->sps.log2_max_pic_order_cnt_lsb_minus4 = 12u;
   units->sps.max_num_ref_frames = 1u;
   units->sps.pic_width_in_mbs_minus1 = width / 16u - 1u;
   units->sps.pic_height_in_map_units_minus1 = height / 16u - 1u;
   units->sps.flags.frame_mbs_only_flag = 1u;
   units->sps.flags.direct_8x8_inference_flag = 1u;

   units->pps.seq_parameter_set_id = 0u;
   units->pps.pic_parameter_set_id = 0u;
   units->pps.flags.entropy_coding_mode_flag = 1u;
   units->pps.flags.transform_8x8_mode_flag = 1u;
   units->pps.flags.deblocking_filter_control_present_flag = 1u;
}

struct h265_units {
   StdVideoH265VideoParameterSet vps;
   StdVideoH265DecPicBufMgr vps_dpb;
   StdVideoH265ProfileTierLevel vps_ptl;
   StdVideoH265SequenceParameterSet sps;
   StdVideoH265DecPicBufMgr sps_dpb;
   StdVideoH265ProfileTierLevel sps_ptl;
   StdVideoH265SequenceParameterSetVui sps_vui;
   StdVideoH265ShortTermRefPicSet strps[STD_VIDEO_H265_MAX_SHORT_TERM_REF_PIC_SETS];
   StdVideoH265LongTermRefPicsSps lt;
   StdVideoH265PictureParameterSet pps;
};

/* 按 FFmpeg 的 hw_base_encode_h265.c 填一份 VPS、SPS 与 PPS。surface 是编码器 surface
 * 的宽高（按 32 对齐），FFmpeg 把它原样写进 SPS 的 pic_width/height_in_luma_samples；
 * coded 是要编码的宽高，两者不等时按 4:2:0 写裁剪窗（差除以 2，即 >> log2_chroma_w 与
 * >> log2_chroma_h）。调用方要给"应用自己声明的编码尺寸"时，两个参数给同一组值。 */
static void
h265_units_ffmpeg(struct h265_units *units, uint32_t surface_w, uint32_t surface_h,
                  uint32_t coded_w, uint32_t coded_h, int32_t max_b_depth)
{
   memset(units, 0, sizeof(*units));

   units->vps_ptl.flags.general_progressive_source_flag = 1u;
   units->vps_ptl.flags.general_non_packed_constraint_flag = 1u;
   units->vps_ptl.flags.general_frame_only_constraint_flag = 1u;
   units->vps_ptl.general_profile_idc = STD_VIDEO_H265_PROFILE_IDC_MAIN;
   units->vps_ptl.general_level_idc = STD_VIDEO_H265_LEVEL_IDC_5_1;

   units->vps.flags.vps_temporal_id_nesting_flag = 1u;
   units->vps.vps_video_parameter_set_id = 0u;
   units->vps.vps_max_sub_layers_minus1 = 0u;
   units->vps.flags.vps_sub_layer_ordering_info_present_flag = 0u;
   units->vps.flags.vps_timing_info_present_flag = 1u;
   units->vps.vps_num_units_in_tick = 1u;
   units->vps.vps_time_scale = 30u;
   units->vps_dpb.max_dec_pic_buffering_minus1[0] =
      (uint8_t)(1 + max_b_depth);
   units->vps_dpb.max_num_reorder_pics[0] = (uint8_t)max_b_depth;
   units->vps.pDecPicBufMgr = &units->vps_dpb;
   units->vps.pProfileTierLevel = &units->vps_ptl;

   units->sps_ptl = units->vps_ptl;
   units->sps.flags.sps_temporal_id_nesting_flag = 1u;
   units->sps.chroma_format_idc = STD_VIDEO_H265_CHROMA_FORMAT_IDC_420;
   units->sps.pic_width_in_luma_samples = surface_w;
   units->sps.pic_height_in_luma_samples = surface_h;
   if (coded_w != surface_w || coded_h != surface_h) {
      units->sps.flags.conformance_window_flag = 1u;
      units->sps.conf_win_right_offset = (surface_w - coded_w) / 2u;
      units->sps.conf_win_bottom_offset = (surface_h - coded_h) / 2u;
   }
   units->sps.sps_video_parameter_set_id = 0u;
   units->sps.sps_max_sub_layers_minus1 = 0u;
   units->sps.sps_seq_parameter_set_id = 0u;
   units->sps.log2_max_pic_order_cnt_lsb_minus4 = 8u;
   /* FFmpeg 的 CTB 32（log2_diff 2）、变换块 4～32、变换层次深度 3、AMP 开、
    * SAO 与 TMVP 关（hw_base_encode_h265.c 的注释说这些值来自 i965 的能力）。 */
   units->sps.log2_min_luma_coding_block_size_minus3 = 0u;
   units->sps.log2_diff_max_min_luma_coding_block_size = 2u;
   units->sps.log2_min_luma_transform_block_size_minus2 = 0u;
   units->sps.log2_diff_max_min_luma_transform_block_size = 3u;
   units->sps.max_transform_hierarchy_depth_inter = 3u;
   units->sps.max_transform_hierarchy_depth_intra = 3u;
   units->sps.flags.amp_enabled_flag = 1u;
   units->sps.flags.sample_adaptive_offset_enabled_flag = 0u;
   units->sps.flags.sps_temporal_mvp_enabled_flag = 0u;
   units->sps.flags.strong_intra_smoothing_enabled_flag = 1u;
   units->sps.num_short_term_ref_pic_sets = 0u;
   units->sps.flags.vui_parameters_present_flag = 1u;
   units->sps_dpb.max_dec_pic_buffering_minus1[0] =
      (uint8_t)(1 + max_b_depth);
   units->sps_dpb.max_num_reorder_pics[0] = (uint8_t)max_b_depth;
   units->sps.pDecPicBufMgr = &units->sps_dpb;
   units->sps.pProfileTierLevel = &units->sps_ptl;
   units->sps.pShortTermRefPicSet = units->strps;
   units->sps.pLongTermRefPicsSps = &units->lt;

   units->sps_vui.flags.video_signal_type_present_flag = 1u;
   units->sps_vui.video_format = 5u;
   units->sps_vui.flags.vui_timing_info_present_flag = 1u;
   units->sps_vui.vui_num_units_in_tick = 1u;
   units->sps_vui.vui_time_scale = 30u;
   units->sps_vui.flags.bitstream_restriction_flag = 1u;
   units->sps.pSequenceParameterSetVui = &units->sps_vui;

   units->pps.pps_pic_parameter_set_id = 0u;
   units->pps.pps_seq_parameter_set_id = 0u;
   units->pps.sps_video_parameter_set_id = 0u;
   units->pps.num_ref_idx_l0_default_active_minus1 = 0u;
   units->pps.num_ref_idx_l1_default_active_minus1 = 0u;
   units->pps.init_qp_minus26 = 0;
   units->pps.flags.cu_qp_delta_enabled_flag = 1u;
   units->pps.diff_cu_qp_delta_depth = 0u;
   units->pps.flags.cabac_init_present_flag = 1u;
   units->pps.flags.pps_loop_filter_across_slices_enabled_flag = 1u;
}

/* 一份"各项都已是库的取值"的 H.265 VPS、SPS 与 PPS（venc_h265_ps.c 的
 * venc_h265_ps_init）。 */
static void
h265_units_library(struct h265_units *units, uint32_t width, uint32_t height)
{
   memset(units, 0, sizeof(*units));

   units->vps_ptl.general_profile_idc = STD_VIDEO_H265_PROFILE_IDC_MAIN;
   units->vps_ptl.general_level_idc = STD_VIDEO_H265_LEVEL_IDC_5_1;
   units->vps.flags.vps_temporal_id_nesting_flag = 1u;
   units->vps.vps_max_sub_layers_minus1 = 0u;
   units->vps_dpb.max_dec_pic_buffering_minus1[0] = 2u;
   units->vps.pDecPicBufMgr = &units->vps_dpb;
   units->vps.pProfileTierLevel = &units->vps_ptl;

   units->sps_ptl = units->vps_ptl;
   units->sps.flags.sps_temporal_id_nesting_flag = 1u;
   units->sps.chroma_format_idc = STD_VIDEO_H265_CHROMA_FORMAT_IDC_420;
   units->sps.pic_width_in_luma_samples = width;
   units->sps.pic_height_in_luma_samples = height;
   units->sps.sps_max_sub_layers_minus1 = 0u;
   units->sps.log2_max_pic_order_cnt_lsb_minus4 = 12u;
   units->sps.log2_min_luma_coding_block_size_minus3 = 0u;
   units->sps.log2_diff_max_min_luma_coding_block_size = 3u;
   units->sps.log2_min_luma_transform_block_size_minus2 = 0u;
   units->sps.log2_diff_max_min_luma_transform_block_size = 3u;
   units->sps.flags.sample_adaptive_offset_enabled_flag = 1u;
   units->sps_dpb.max_dec_pic_buffering_minus1[0] = 2u;
   units->sps.pDecPicBufMgr = &units->sps_dpb;
   units->sps.pProfileTierLevel = &units->sps_ptl;
   units->sps.pShortTermRefPicSet = units->strps;
   units->sps.pLongTermRefPicsSps = &units->lt;

   units->pps.pps_pic_parameter_set_id = 0u;
   units->pps.flags.cabac_init_present_flag = 1u;
   units->pps.flags.cu_qp_delta_enabled_flag = 1u;
   units->pps.flags.deblocking_filter_control_present_flag = 1u;
}

/* ------------------------------------------------------------------ */
/* 会话参数对象的建、更新与取回                                        */
/* ------------------------------------------------------------------ */

/* 参数对象的句柄换成运行时的结构指针（覆盖位的查询按它取）。 */
static const struct vk_video_session_parameters *
params_of(VkVideoSessionParametersKHR handle)
{
   VK_FROM_HANDLE(vk_video_session_parameters, params, handle);

   return params;
}

static VkResult
h264_params_create(VkVideoSessionKHR session, VkVideoSessionParametersKHR templ,
                   uint32_t max_sps, uint32_t max_pps,
                   const VkVideoEncodeH264SessionParametersAddInfoKHR *add,
                   VkVideoSessionParametersKHR *out)
{
   VkVideoEncodeH264SessionParametersCreateInfoKHR h264_create;
   VkVideoSessionParametersCreateInfoKHR info;

   memset(&h264_create, 0, sizeof(h264_create));
   h264_create.sType =
      VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_CREATE_INFO_KHR;
   h264_create.maxStdSPSCount = max_sps;
   h264_create.maxStdPPSCount = max_pps;
   h264_create.pParametersAddInfo = add;

   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_CREATE_INFO_KHR;
   info.videoSessionParametersTemplate = templ;
   info.videoSession = session;
   info.pNext = &h264_create;

   *out = VK_NULL_HANDLE;
   return panvk_CreateVideoSessionParametersKHR(test_device, &info, NULL, out);
}

static VkResult
h265_params_create(VkVideoSessionKHR session, VkVideoSessionParametersKHR templ,
                   uint32_t max_vps, uint32_t max_sps, uint32_t max_pps,
                   const VkVideoEncodeH265SessionParametersAddInfoKHR *add,
                   VkVideoSessionParametersKHR *out)
{
   VkVideoEncodeH265SessionParametersCreateInfoKHR h265_create;
   VkVideoSessionParametersCreateInfoKHR info;

   memset(&h265_create, 0, sizeof(h265_create));
   h265_create.sType =
      VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_SESSION_PARAMETERS_CREATE_INFO_KHR;
   h265_create.maxStdVPSCount = max_vps;
   h265_create.maxStdSPSCount = max_sps;
   h265_create.maxStdPPSCount = max_pps;
   h265_create.pParametersAddInfo = add;

   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_CREATE_INFO_KHR;
   info.videoSessionParametersTemplate = templ;
   info.videoSession = session;
   info.pNext = &h265_create;

   *out = VK_NULL_HANDLE;
   return panvk_CreateVideoSessionParametersKHR(test_device, &info, NULL, out);
}

/* 对象里的参数集：经运行时的查找函数取（返回的是对象自己的存放区）。 */
static const StdVideoH264SequenceParameterSet *
stored_h264_sps(VkVideoSessionParametersKHR params, uint32_t id)
{
   return vk_video_find_h264_enc_std_sps(
      vk_video_session_parameters_from_handle(params), id);
}

static const StdVideoH264PictureParameterSet *
stored_h264_pps(VkVideoSessionParametersKHR params, uint32_t id)
{
   return vk_video_find_h264_enc_std_pps(
      vk_video_session_parameters_from_handle(params), id);
}

static const StdVideoH265VideoParameterSet *
stored_h265_vps(VkVideoSessionParametersKHR params, uint32_t id)
{
   return vk_video_find_h265_enc_std_vps(
      vk_video_session_parameters_from_handle(params), id);
}

static const StdVideoH265SequenceParameterSet *
stored_h265_sps(VkVideoSessionParametersKHR params, uint32_t id)
{
   return vk_video_find_h265_enc_std_sps(
      vk_video_session_parameters_from_handle(params), id);
}

static const StdVideoH265PictureParameterSet *
stored_h265_pps(VkVideoSessionParametersKHR params, uint32_t id)
{
   return vk_video_find_h265_enc_std_pps(
      vk_video_session_parameters_from_handle(params), id);
}

/* 取回一次：H.264 的两种参数集，反馈位与容量一并带出。 */
struct get_result {
   VkResult result;
   size_t size;
   VkBool32 has_overrides;
   VkBool32 has_sps;
   VkBool32 has_pps;
   VkBool32 has_vps;
};

static struct get_result
h264_get(VkVideoSessionParametersKHR params, bool write_sps, bool write_pps,
         uint32_t sps_id, uint32_t pps_id, size_t size, void *data)
{
   VkVideoEncodeH264SessionParametersGetInfoKHR get_info;
   VkVideoEncodeSessionParametersGetInfoKHR info;
   VkVideoEncodeH264SessionParametersFeedbackInfoKHR h264_feedback;
   VkVideoEncodeSessionParametersFeedbackInfoKHR feedback;
   struct get_result out;

   memset(&get_info, 0, sizeof(get_info));
   get_info.sType =
      VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_GET_INFO_KHR;
   get_info.writeStdSPS = write_sps ? VK_TRUE : VK_FALSE;
   get_info.writeStdPPS = write_pps ? VK_TRUE : VK_FALSE;
   get_info.stdSPSId = sps_id;
   get_info.stdPPSId = pps_id;

   memset(&h264_feedback, 0, sizeof(h264_feedback));
   h264_feedback.sType =
      VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_FEEDBACK_INFO_KHR;
   memset(&feedback, 0, sizeof(feedback));
   feedback.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_SESSION_PARAMETERS_FEEDBACK_INFO_KHR;
   feedback.pNext = &h264_feedback;

   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_SESSION_PARAMETERS_GET_INFO_KHR;
   info.pNext = &get_info;
   info.videoSessionParameters = params;

   memset(&out, 0, sizeof(out));
   out.size = size;
   out.result = panvk_GetEncodedVideoSessionParametersKHR(
      test_device, &info, &feedback, &out.size, data);
   out.has_overrides = feedback.hasOverrides;
   out.has_sps = h264_feedback.hasStdSPSOverrides;
   out.has_pps = h264_feedback.hasStdPPSOverrides;
   return out;
}

static struct get_result
h265_get(VkVideoSessionParametersKHR params, bool write_vps, bool write_sps,
         bool write_pps, uint32_t vps_id, uint32_t sps_id, uint32_t pps_id,
         size_t size, void *data)
{
   VkVideoEncodeH265SessionParametersGetInfoKHR get_info;
   VkVideoEncodeSessionParametersGetInfoKHR info;
   VkVideoEncodeH265SessionParametersFeedbackInfoKHR h265_feedback;
   VkVideoEncodeSessionParametersFeedbackInfoKHR feedback;
   struct get_result out;

   memset(&get_info, 0, sizeof(get_info));
   get_info.sType =
      VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_SESSION_PARAMETERS_GET_INFO_KHR;
   get_info.writeStdVPS = write_vps ? VK_TRUE : VK_FALSE;
   get_info.writeStdSPS = write_sps ? VK_TRUE : VK_FALSE;
   get_info.writeStdPPS = write_pps ? VK_TRUE : VK_FALSE;
   get_info.stdVPSId = vps_id;
   get_info.stdSPSId = sps_id;
   get_info.stdPPSId = pps_id;

   memset(&h265_feedback, 0, sizeof(h265_feedback));
   h265_feedback.sType =
      VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_SESSION_PARAMETERS_FEEDBACK_INFO_KHR;
   memset(&feedback, 0, sizeof(feedback));
   feedback.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_SESSION_PARAMETERS_FEEDBACK_INFO_KHR;
   feedback.pNext = &h265_feedback;

   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_SESSION_PARAMETERS_GET_INFO_KHR;
   info.pNext = &get_info;
   info.videoSessionParameters = params;

   memset(&out, 0, sizeof(out));
   out.size = size;
   out.result = panvk_GetEncodedVideoSessionParametersKHR(
      test_device, &info, &feedback, &out.size, data);
   out.has_overrides = feedback.hasOverrides;
   out.has_vps = h265_feedback.hasStdVPSOverrides;
   out.has_sps = h265_feedback.hasStdSPSOverrides;
   out.has_pps = h265_feedback.hasStdPPSOverrides;
   return out;
}

/* ------------------------------------------------------------------ */
/* 位读取器：把写出的 SPS 解析回来                                      */
/* ------------------------------------------------------------------ */

struct bit_reader {
   uint8_t bytes[512];
   size_t size;
   size_t pos; /* 位 */
};

/* 去掉 Annex B 的四字节起始码与防竞争字节（00 00 03 → 00 00），剩下 NAL 头与
 * RBSP。写出的参数集只有几十字节，512 字节的缓冲够用。 */
static void
reader_init(struct bit_reader *r, const uint8_t *data, size_t size)
{
   size_t i;
   size_t n = 0;
   size_t start = 0;

   if (size > 4u && data[0] == 0u && data[1] == 0u && data[2] == 0u &&
       data[3] == 1u)
      start = 4u;

   for (i = start; i < size && n < sizeof(r->bytes); i++) {
      if (i >= start + 2u && data[i] == 3u && data[i - 1u] == 0u &&
          data[i - 2u] == 0u)
         continue;
      r->bytes[n++] = data[i];
   }
   r->size = n;
   r->pos = 0;
}

static uint32_t
reader_bits(struct bit_reader *r, unsigned count)
{
   uint32_t value = 0u;
   unsigned i;

   for (i = 0; i < count; i++) {
      size_t pos = r->pos++;

      if (pos / 8u >= r->size)
         return value;
      value = (value << 1) |
              ((r->bytes[pos / 8u] >> (7u - (unsigned)(pos % 8u))) & 1u);
   }
   return value;
}

/* 无符号指数哥伦布。 */
static uint32_t
reader_ue(struct bit_reader *r)
{
   unsigned zeros = 0u;
   uint32_t value;

   while (reader_bits(r, 1u) == 0u && zeros < 32u)
      zeros++;
   value = (1u << zeros) - 1u + reader_bits(r, zeros);
   return value;
}

/* 写出的一份 SPS 里本测试关心的字段。 */
struct h264_sps_fields {
   uint32_t profile_idc;
   uint32_t level_idc;
   uint32_t chroma_format_idc;
   uint32_t log2_max_frame_num_minus4;
   uint32_t pic_order_cnt_type;
   uint32_t log2_max_pic_order_cnt_lsb_minus4;
   uint32_t max_num_ref_frames;
   uint32_t pic_width_in_mbs_minus1;
   uint32_t pic_height_in_map_units_minus1;
   uint32_t frame_mbs_only_flag;
};

static void
h264_parse_sps(const uint8_t *data, size_t size, struct h264_sps_fields *out)
{
   struct bit_reader r;

   memset(out, 0, sizeof(*out));
   reader_init(&r, data, size);
   reader_bits(&r, 8u); /* NAL 头 */
   out->profile_idc = reader_bits(&r, 8u);
   reader_bits(&r, 8u); /* 六个 constraint 位与两个保留位 */
   out->level_idc = reader_bits(&r, 8u);
   reader_ue(&r); /* seq_parameter_set_id */
   if (out->profile_idc == 100u) {
      out->chroma_format_idc = reader_ue(&r);
      reader_ue(&r); /* bit_depth_luma_minus8 */
      reader_ue(&r); /* bit_depth_chroma_minus8 */
      reader_bits(&r, 1u); /* qpprime_y_zero_transform_bypass_flag */
      reader_bits(&r, 1u); /* seq_scaling_matrix_present_flag */
   }
   out->log2_max_frame_num_minus4 = reader_ue(&r);
   out->pic_order_cnt_type = reader_ue(&r);
   if (out->pic_order_cnt_type == 0u)
      out->log2_max_pic_order_cnt_lsb_minus4 = reader_ue(&r);
   out->max_num_ref_frames = reader_ue(&r);
   reader_bits(&r, 1u); /* gaps_in_frame_num_value_allowed_flag */
   out->pic_width_in_mbs_minus1 = reader_ue(&r);
   out->pic_height_in_map_units_minus1 = reader_ue(&r);
   out->frame_mbs_only_flag = reader_bits(&r, 1u);
}

/* 写出的一份 H.265 SPS 里本测试关心的字段。 */
struct h265_sps_fields {
   uint32_t sps_max_sub_layers_minus1;
   uint32_t general_profile_idc;
   uint32_t general_level_idc;
   uint32_t chroma_format_idc;
   uint32_t pic_width_in_luma_samples;
   uint32_t pic_height_in_luma_samples;
   uint32_t conformance_window_flag;
   uint32_t conf_win_right_offset;
   uint32_t conf_win_bottom_offset;
   uint32_t log2_max_pic_order_cnt_lsb_minus4;
   uint32_t log2_min_luma_coding_block_size_minus3;
   uint32_t log2_diff_max_min_luma_coding_block_size;
   uint32_t log2_min_luma_transform_block_size_minus2;
   uint32_t log2_diff_max_min_luma_transform_block_size;
   uint32_t max_transform_hierarchy_depth_inter;
   uint32_t max_transform_hierarchy_depth_intra;
   uint32_t amp_enabled_flag;
   uint32_t pcm_enabled_flag;
   uint32_t num_short_term_ref_pic_sets;
};

static void
h265_parse_sps(const uint8_t *data, size_t size, struct h265_sps_fields *out)
{
   struct bit_reader r;

   memset(out, 0, sizeof(*out));
   reader_init(&r, data, size);
   reader_bits(&r, 16u); /* 两字节 NAL 头 */
   reader_bits(&r, 4u); /* sps_video_parameter_set_id */
   out->sps_max_sub_layers_minus1 = reader_bits(&r, 3u);
   reader_bits(&r, 1u); /* sps_temporal_id_nesting_flag */

   /* profile_tier_level(1, sps_max_sub_layers_minus1)：写出的字段依次是 2 位
    * profile_space、1 位 tier、5 位 profile_idc、32 位兼容位、四个 1 位标志、
    * 31 + 13 位保留位、8 位 level、子层不存在时没有子层的那 16 位。 */
   reader_bits(&r, 2u);
   reader_bits(&r, 1u);
   out->general_profile_idc = reader_bits(&r, 5u);
   reader_bits(&r, 32u);
   reader_bits(&r, 4u);
   reader_bits(&r, 31u);
   reader_bits(&r, 13u);
   out->general_level_idc = reader_bits(&r, 8u);
   if (out->sps_max_sub_layers_minus1 > 0u)
      reader_bits(&r, 16u);

   reader_ue(&r); /* sps_seq_parameter_set_id */
   out->chroma_format_idc = reader_ue(&r);
   out->pic_width_in_luma_samples = reader_ue(&r);
   out->pic_height_in_luma_samples = reader_ue(&r);
   out->conformance_window_flag = reader_bits(&r, 1u);
   if (out->conformance_window_flag) {
      reader_ue(&r); /* conf_win_left_offset */
      out->conf_win_right_offset = reader_ue(&r);
      reader_ue(&r); /* conf_win_top_offset */
      out->conf_win_bottom_offset = reader_ue(&r);
   }
   reader_ue(&r); /* bit_depth_luma_minus8 */
   reader_ue(&r); /* bit_depth_chroma_minus8 */
   out->log2_max_pic_order_cnt_lsb_minus4 = reader_ue(&r);
   reader_bits(&r, 1u); /* sps_sub_layer_ordering_info_present_flag */
   reader_ue(&r); /* sps_max_dec_pic_buffering_minus1[0] */
   reader_ue(&r); /* sps_max_num_reorder_pics[0] */
   reader_ue(&r); /* sps_max_latency_increase_plus1[0] */
   out->log2_min_luma_coding_block_size_minus3 = reader_ue(&r);
   out->log2_diff_max_min_luma_coding_block_size = reader_ue(&r);
   out->log2_min_luma_transform_block_size_minus2 = reader_ue(&r);
   out->log2_diff_max_min_luma_transform_block_size = reader_ue(&r);
   out->max_transform_hierarchy_depth_inter = reader_ue(&r);
   out->max_transform_hierarchy_depth_intra = reader_ue(&r);
   reader_bits(&r, 1u); /* scaling_list_enabled_flag */
   out->amp_enabled_flag = reader_bits(&r, 1u);
   reader_bits(&r, 1u); /* sample_adaptive_offset_enabled_flag */
   out->pcm_enabled_flag = reader_bits(&r, 1u);
   out->num_short_term_ref_pic_sets = reader_ue(&r);
}

/* ------------------------------------------------------------------ */
/* 用例 1、2：H.264 的 FFmpeg 缺省参数集                                */
/* ------------------------------------------------------------------ */

/* 一组 H.264 参数集的逐项核对：覆盖表的每一项与库的取值相同，未覆盖项与应用给的值
 * 相同（h264_units_ffmpeg 填的值）。 */
static void
h264_check_stored(VkVideoSessionParametersKHR params, const struct h264_units *units,
                  uint32_t sps_id, uint32_t pps_id, uint32_t want_poc_type,
                  uint32_t want_poc_lsb)
{
   const StdVideoH264SequenceParameterSet *sps = stored_h264_sps(params, sps_id);
   const StdVideoH264PictureParameterSet *pps = stored_h264_pps(params, pps_id);

   CHECK(sps != NULL, "H.264 SPS id %u is missing from the object", sps_id);
   CHECK(pps != NULL, "H.264 PPS id %u is missing from the object", pps_id);
   if (sps == NULL || pps == NULL)
      return;

   /* SPS：覆盖表的七项 */
   CHECK((uint32_t)sps->pic_order_cnt_type == want_poc_type,
         "pic_order_cnt_type is %d, expected %u", (int)sps->pic_order_cnt_type,
         want_poc_type);
   CHECK(sps->log2_max_pic_order_cnt_lsb_minus4 == want_poc_lsb,
         "log2_max_pic_order_cnt_lsb_minus4 is %u, expected %u",
         (unsigned)sps->log2_max_pic_order_cnt_lsb_minus4, want_poc_lsb);
   CHECK(sps->max_num_ref_frames == 1u, "max_num_ref_frames is %u, expected 1",
         (unsigned)sps->max_num_ref_frames);
   CHECK(sps->flags.separate_colour_plane_flag == 0u,
         "separate_colour_plane_flag is %u, expected 0",
         (unsigned)sps->flags.separate_colour_plane_flag);
   CHECK(sps->flags.qpprime_y_zero_transform_bypass_flag == 0u,
         "qpprime_y_zero_transform_bypass_flag is %u, expected 0",
         (unsigned)sps->flags.qpprime_y_zero_transform_bypass_flag);
   CHECK(sps->flags.seq_scaling_matrix_present_flag == 0u,
         "seq_scaling_matrix_present_flag is %u, expected 0",
         (unsigned)sps->flags.seq_scaling_matrix_present_flag);
   CHECK(sps->flags.frame_mbs_only_flag == 1u, "frame_mbs_only_flag is %u",
         (unsigned)sps->flags.frame_mbs_only_flag);
   CHECK(sps->flags.mb_adaptive_frame_field_flag == 0u,
         "mb_adaptive_frame_field_flag is %u, expected 0",
         (unsigned)sps->flags.mb_adaptive_frame_field_flag);

   /* SPS：不覆盖的项与应用给的值相同 */
   CHECK(sps->profile_idc == units->sps.profile_idc, "profile_idc is %d",
         (int)sps->profile_idc);
   CHECK(sps->level_idc == units->sps.level_idc, "level_idc is %d",
         (int)sps->level_idc);
   CHECK(sps->chroma_format_idc == units->sps.chroma_format_idc,
         "chroma_format_idc is %d", (int)sps->chroma_format_idc);
   CHECK(sps->log2_max_frame_num_minus4 == units->sps.log2_max_frame_num_minus4,
         "log2_max_frame_num_minus4 is %u",
         (unsigned)sps->log2_max_frame_num_minus4);
   CHECK(sps->pic_width_in_mbs_minus1 == units->sps.pic_width_in_mbs_minus1,
         "pic_width_in_mbs_minus1 is %u", (unsigned)sps->pic_width_in_mbs_minus1);
   CHECK(sps->pic_height_in_map_units_minus1 ==
            units->sps.pic_height_in_map_units_minus1,
         "pic_height_in_map_units_minus1 is %u",
         (unsigned)sps->pic_height_in_map_units_minus1);
   CHECK(sps->frame_crop_right_offset == units->sps.frame_crop_right_offset &&
            sps->frame_crop_bottom_offset == units->sps.frame_crop_bottom_offset,
         "frame_cropping changed (%u, %u)",
         (unsigned)sps->frame_crop_right_offset,
         (unsigned)sps->frame_crop_bottom_offset);
   CHECK(sps->flags.direct_8x8_inference_flag ==
            units->sps.flags.direct_8x8_inference_flag,
         "direct_8x8_inference_flag is %u",
         (unsigned)sps->flags.direct_8x8_inference_flag);
   CHECK(sps->flags.vui_parameters_present_flag == 1u &&
            sps->pSequenceParameterSetVui != NULL &&
            sps->pSequenceParameterSetVui->video_format == 5u &&
            sps->pSequenceParameterSetVui->time_scale == 60u,
         "the VUI was not carried over unchanged");
   CHECK(sps->seq_parameter_set_id == units->sps.seq_parameter_set_id,
         "seq_parameter_set_id is %u", (unsigned)sps->seq_parameter_set_id);

   /* PPS：覆盖表的七项（High 的两项按 profile 定） */
   CHECK(pps->num_ref_idx_l0_default_active_minus1 == 0u,
         "num_ref_idx_l0_default_active_minus1 is %u",
         (unsigned)pps->num_ref_idx_l0_default_active_minus1);
   CHECK(pps->num_ref_idx_l1_default_active_minus1 == 0u,
         "num_ref_idx_l1_default_active_minus1 is %u",
         (unsigned)pps->num_ref_idx_l1_default_active_minus1);
   CHECK(pps->flags.weighted_pred_flag == 0u, "weighted_pred_flag is %u",
         (unsigned)pps->flags.weighted_pred_flag);
   CHECK(pps->weighted_bipred_idc == STD_VIDEO_H264_WEIGHTED_BIPRED_IDC_DEFAULT,
         "weighted_bipred_idc is %d", (int)pps->weighted_bipred_idc);
   CHECK(pps->flags.pic_scaling_matrix_present_flag == 0u,
         "pic_scaling_matrix_present_flag is %u",
         (unsigned)pps->flags.pic_scaling_matrix_present_flag);
   CHECK(pps->flags.redundant_pic_cnt_present_flag == 0u,
         "redundant_pic_cnt_present_flag is %u",
         (unsigned)pps->flags.redundant_pic_cnt_present_flag);
   CHECK(pps->flags.bottom_field_pic_order_in_frame_present_flag == 0u,
         "bottom_field_pic_order_in_frame_present_flag is %u",
         (unsigned)pps->flags.bottom_field_pic_order_in_frame_present_flag);

   /* PPS：不覆盖的项与应用给的值相同 */
   if (units->sps.profile_idc == STD_VIDEO_H264_PROFILE_IDC_HIGH)
      CHECK(pps->flags.transform_8x8_mode_flag ==
               units->pps.flags.transform_8x8_mode_flag,
            "transform_8x8_mode_flag is %u (High keeps the application's value)",
            (unsigned)pps->flags.transform_8x8_mode_flag);
   CHECK(pps->flags.entropy_coding_mode_flag ==
            units->pps.flags.entropy_coding_mode_flag,
         "entropy_coding_mode_flag is %u",
         (unsigned)pps->flags.entropy_coding_mode_flag);
   CHECK(pps->pic_init_qp_minus26 == units->pps.pic_init_qp_minus26,
         "pic_init_qp_minus26 is %d", (int)pps->pic_init_qp_minus26);
   CHECK(pps->chroma_qp_index_offset == units->pps.chroma_qp_index_offset &&
            pps->second_chroma_qp_index_offset ==
               units->pps.second_chroma_qp_index_offset,
         "the chroma QP offsets changed");
   CHECK(pps->flags.constrained_intra_pred_flag ==
            units->pps.flags.constrained_intra_pred_flag,
         "constrained_intra_pred_flag is %u",
         (unsigned)pps->flags.constrained_intra_pred_flag);
   CHECK(pps->flags.deblocking_filter_control_present_flag ==
            units->pps.flags.deblocking_filter_control_present_flag,
         "deblocking_filter_control_present_flag is %u",
         (unsigned)pps->flags.deblocking_filter_control_present_flag);
   CHECK(pps->pic_parameter_set_id == pps_id, "pic_parameter_set_id is %u",
         (unsigned)pps->pic_parameter_set_id);
}

static void
test_h264_ffmpeg_poc0(void)
{
   struct h264_units units;
   StdVideoH264SequenceParameterSet sps_ptrs[1];
   StdVideoH264PictureParameterSet pps_ptrs[1];
   VkVideoEncodeH264SessionParametersAddInfoKHR add;
   VkVideoSessionKHR session = VK_NULL_HANDLE;
   VkVideoSessionParametersKHR params = VK_NULL_HANDLE;
   struct get_result got;
   VkResult result;

   env_init();
   result = session_create(PANVK_VIDEO_ENC_CODEC_H264,
                           STD_VIDEO_H264_PROFILE_IDC_HIGH, 1920u, 1080u,
                           &session);
   CHECK(result == VK_SUCCESS, "H.264 session: create returns %d", (int)result);
   if (result != VK_SUCCESS) {
      env_fini();
      return;
   }

   /* 有 B 帧的一组：max_num_ref_frames 2、POC 类型 0、log2_max_pic_order_cnt_lsb_minus4 4 */
   h264_units_ffmpeg(&units, 1920u, 1080u, STD_VIDEO_H264_PROFILE_IDC_HIGH, 1, 0u);
   CHECK(units.sps.max_num_ref_frames == 2u, "the FFmpeg SPS has %u ref frames",
         (unsigned)units.sps.max_num_ref_frames);
   /* 两项"不改"的项取与库不同的应用值（库的 direct_8x8_inference_flag 是 1、
    * constrained_intra_pred_flag 是 0），核对下面"不覆盖的项与应用给的值相同"的断言
    * 真的能分辨改与不改。 */
   units.sps.flags.direct_8x8_inference_flag = 0u;
   units.pps.flags.constrained_intra_pred_flag = 1u;

   sps_ptrs[0] = units.sps;
   pps_ptrs[0] = units.pps;
   memset(&add, 0, sizeof(add));
   add.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR;
   add.stdSPSCount = 1u;
   add.pStdSPSs = sps_ptrs;
   add.stdPPSCount = 1u;
   add.pStdPPSs = pps_ptrs;

   result = h264_params_create(session, VK_NULL_HANDLE, 1u, 1u, &add, &params);
   CHECK(result == VK_SUCCESS, "H.264 params: create returns %d", (int)result);
   if (result == VK_SUCCESS) {
      h264_check_stored(params, &units, 0u, 0u, 0u, 4u);

      got = h264_get(params, true, true, 0u, 0u, 0u, NULL);
      CHECK(got.result == VK_SUCCESS, "feedback query returns %d", (int)got.result);
      CHECK(got.has_sps == VK_TRUE, "hasStdSPSOverrides is false");
      /* FFmpeg 的 High PPS 各项已经是库的取值（熵编码 1、8×8 变换 1、两个参考列表的
       * 缺省数量 0、无加权预测与缩放表），因此 PPS 不置位："改过"位如实反映是否改过。
       * PPS 置位的一组见用例 3（profile 66 与 77）。 */
      CHECK(got.has_pps == VK_FALSE,
            "hasStdPPSOverrides is true; the FFmpeg High PPS already has the "
            "library values");
      CHECK(got.has_overrides == VK_TRUE, "hasOverrides is false");
      CHECK(got.size > 0u, "the encoded size is 0");

      panvk_DestroyVideoSessionParametersKHR(test_device, params, NULL);
   }

   panvk_DestroyVideoSessionKHR(test_device, session, NULL);
   env_fini();
}

static void
test_h264_ffmpeg_poc2(void)
{
   struct h264_units units;
   StdVideoH264SequenceParameterSet sps_ptrs[1];
   StdVideoH264PictureParameterSet pps_ptrs[1];
   VkVideoEncodeH264SessionParametersAddInfoKHR add;
   VkVideoSessionKHR session = VK_NULL_HANDLE;
   VkVideoSessionParametersKHR params = VK_NULL_HANDLE;
   VkResult result;

   env_init();
   result = session_create(PANVK_VIDEO_ENC_CODEC_H264,
                           STD_VIDEO_H264_PROFILE_IDC_HIGH, 1920u, 1080u,
                           &session);
   CHECK(result == VK_SUCCESS, "H.264 session: create returns %d", (int)result);
   if (result != VK_SUCCESS) {
      env_fini();
      return;
   }

   /* 无 B 帧的一组：POC 类型 2、max_num_ref_frames 1。类型 2 不改（驱动在编码之后把
    * 片头改写成类型 2，FFmpeg 不取回 SPS 的覆盖），log2 也不改（类型 2 的 SPS 不带
    * 这一项）；SPS 因此一项都不改，hasStdSPSOverrides 为假。 */
   h264_units_ffmpeg(&units, 1920u, 1080u, STD_VIDEO_H264_PROFILE_IDC_HIGH, 0, 0u);
   CHECK(units.sps.pic_order_cnt_type == STD_VIDEO_H264_POC_TYPE_2,
         "the FFmpeg SPS has POC type %d", (int)units.sps.pic_order_cnt_type);

   sps_ptrs[0] = units.sps;
   pps_ptrs[0] = units.pps;
   memset(&add, 0, sizeof(add));
   add.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR;
   add.stdSPSCount = 1u;
   add.pStdSPSs = sps_ptrs;
   add.stdPPSCount = 1u;
   add.pStdPPSs = pps_ptrs;

   result = h264_params_create(session, VK_NULL_HANDLE, 1u, 1u, &add, &params);
   CHECK(result == VK_SUCCESS, "H.264 params: create returns %d", (int)result);
   if (result == VK_SUCCESS) {
      struct get_result got;

      h264_check_stored(params, &units, 0u, 0u, 2u, 0u);
      got = h264_get(params, true, true, 0u, 0u, 0u, NULL);
      CHECK(got.result == VK_SUCCESS && got.has_sps == VK_FALSE,
            "the POC type 2 SPS: query %d, hasStdSPSOverrides %u (expected 0)",
            (int)got.result, (unsigned)got.has_sps);
      panvk_DestroyVideoSessionParametersKHR(test_device, params, NULL);
   }

   /* POC 类型 1：硬件的片头不带 delta_pic_order_cnt，改成类型 0；log2 取
    * min(12, max(0, 4 + 1)) = 5（类型 0 的低位要装得下 frame_num 的一圈）。 */
   units.sps.pic_order_cnt_type = STD_VIDEO_H264_POC_TYPE_1;
   sps_ptrs[0] = units.sps;
   result = h264_params_create(session, VK_NULL_HANDLE, 1u, 1u, &add, &params);
   CHECK(result == VK_SUCCESS, "H.264 POC type 1 params: create returns %d",
         (int)result);
   if (result == VK_SUCCESS) {
      h264_check_stored(params, &units, 0u, 0u, 0u, 5u);
      panvk_DestroyVideoSessionParametersKHR(test_device, params, NULL);
   }

   panvk_DestroyVideoSessionKHR(test_device, session, NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 3：profile 66 与 77 的 PPS                                      */
/* ------------------------------------------------------------------ */

/* 应用给了一份不合库的规则、也不合规范的 PPS（Baseline 带 CABAC、非 High 带 8×8
 * 变换、两个参考列表的缺省数量 1、加权预测、缩放表、冗余片计数、场序），覆盖后：
 * 熵编码在 66 为 0（A.2.1 要求 CAVLC）、在 77 保留 1；8×8 变换在 66 与 77 都为 0；
 * 其余按表改成库的取值。 */
static void
test_h264_pps_profiles(void)
{
   static const uint32_t profiles[2] = {
      STD_VIDEO_H264_PROFILE_IDC_BASELINE,
      STD_VIDEO_H264_PROFILE_IDC_MAIN,
   };
   uint32_t i;

   for (i = 0; i < 2u; i++) {
      struct h264_units units;
      StdVideoH264SequenceParameterSet sps_ptrs[1];
      StdVideoH264PictureParameterSet pps_ptrs[1];
      VkVideoEncodeH264SessionParametersAddInfoKHR add;
      VkVideoSessionKHR session = VK_NULL_HANDLE;
      VkVideoSessionParametersKHR params = VK_NULL_HANDLE;
      const StdVideoH264PictureParameterSet *pps;
      struct get_result got;
      VkResult result;

      env_init();
      result = session_create(PANVK_VIDEO_ENC_CODEC_H264, profiles[i], 1280u,
                              720u, &session);
      CHECK(result == VK_SUCCESS, "profile %u session: create returns %d",
            profiles[i], (int)result);
      if (result != VK_SUCCESS) {
         env_fini();
         continue;
      }

      h264_units_ffmpeg(&units, 1280u, 720u,
                        (StdVideoH264ProfileIdc)profiles[i], 0, 0u);
      units.pps.flags.entropy_coding_mode_flag = 1u;
      units.pps.flags.transform_8x8_mode_flag = 1u;
      units.pps.num_ref_idx_l0_default_active_minus1 = 1u;
      units.pps.num_ref_idx_l1_default_active_minus1 = 1u;
      units.pps.flags.weighted_pred_flag = 1u;
      units.pps.weighted_bipred_idc = STD_VIDEO_H264_WEIGHTED_BIPRED_IDC_EXPLICIT;
      units.pps.flags.pic_scaling_matrix_present_flag = 1u;
      units.pps.flags.redundant_pic_cnt_present_flag = 1u;
      units.pps.flags.bottom_field_pic_order_in_frame_present_flag = 1u;

      sps_ptrs[0] = units.sps;
      pps_ptrs[0] = units.pps;
      memset(&add, 0, sizeof(add));
      add.sType =
         VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR;
      add.stdSPSCount = 1u;
      add.pStdSPSs = sps_ptrs;
      add.stdPPSCount = 1u;
      add.pStdPPSs = pps_ptrs;

      result = h264_params_create(session, VK_NULL_HANDLE, 1u, 1u, &add, &params);
      CHECK(result == VK_SUCCESS, "profile %u params: create returns %d",
            profiles[i], (int)result);
      if (result == VK_SUCCESS) {
         pps = stored_h264_pps(params, 0u);
         CHECK(pps != NULL, "profile %u: the PPS is missing", profiles[i]);
         if (pps != NULL) {
            CHECK(pps->flags.entropy_coding_mode_flag ==
                     (profiles[i] == STD_VIDEO_H264_PROFILE_IDC_MAIN ? 1u : 0u),
                  "profile %u: entropy_coding_mode_flag is %u", profiles[i],
                  (unsigned)pps->flags.entropy_coding_mode_flag);
            CHECK(pps->flags.transform_8x8_mode_flag == 0u,
                  "profile %u: transform_8x8_mode_flag is %u", profiles[i],
                  (unsigned)pps->flags.transform_8x8_mode_flag);
            CHECK(pps->num_ref_idx_l0_default_active_minus1 == 0u &&
                     pps->num_ref_idx_l1_default_active_minus1 == 0u,
                  "profile %u: the reference list defaults are %u and %u",
                  profiles[i],
                  (unsigned)pps->num_ref_idx_l0_default_active_minus1,
                  (unsigned)pps->num_ref_idx_l1_default_active_minus1);
            CHECK(pps->flags.weighted_pred_flag == 0u &&
                     pps->weighted_bipred_idc ==
                        STD_VIDEO_H264_WEIGHTED_BIPRED_IDC_DEFAULT,
                  "profile %u: weighted prediction was not turned off",
                  profiles[i]);
            CHECK(pps->flags.pic_scaling_matrix_present_flag == 0u &&
                     pps->flags.redundant_pic_cnt_present_flag == 0u &&
                     pps->flags.bottom_field_pic_order_in_frame_present_flag == 0u,
                  "profile %u: the three flags were not cleared", profiles[i]);

            /* PPS 改过：它的位与 hasOverrides 都要置上。SPS 的 POC 类型 2 也改过，
             * 两者都为真。 */
            got = h264_get(params, false, true, 0u, 0u, 0u, NULL);
            CHECK(got.result == VK_SUCCESS, "profile %u: query returns %d",
                  profiles[i], (int)got.result);
            CHECK(got.has_pps == VK_TRUE,
                  "profile %u: hasStdPPSOverrides is false", profiles[i]);
            CHECK(got.has_overrides == VK_TRUE,
                  "profile %u: hasOverrides is false", profiles[i]);
         }
         panvk_DestroyVideoSessionParametersKHR(test_device, params, NULL);
      }

      panvk_DestroyVideoSessionKHR(test_device, session, NULL);
      env_fini();
   }
}

/* ------------------------------------------------------------------ */
/* 用例 4：全部字段已是库的取值                                          */
/* ------------------------------------------------------------------ */

static void
test_library_values(void)
{
   struct h264_units h264;
   struct h265_units h265;
   StdVideoH264SequenceParameterSet h264_sps_ptrs[1];
   StdVideoH264PictureParameterSet h264_pps_ptrs[1];
   StdVideoH265VideoParameterSet h265_vps_ptrs[1];
   StdVideoH265SequenceParameterSet h265_sps_ptrs[1];
   StdVideoH265PictureParameterSet h265_pps_ptrs[1];
   VkVideoEncodeH264SessionParametersAddInfoKHR h264_add;
   VkVideoEncodeH265SessionParametersAddInfoKHR h265_add;
   VkVideoSessionKHR session = VK_NULL_HANDLE;
   VkVideoSessionParametersKHR params = VK_NULL_HANDLE;
   struct panvk_video_enc_ps_override out;
   struct get_result got;
   VkResult result;

   /* 两个覆盖函数单独核一次：不改就是 changed 为假、没有改过项。 */
   h264_units_library(&h264, 1920u, 1080u);
   memset(&out, 0, sizeof(out));
   panvk_video_enc_override_h264_sps(&h264.sps, &out);
   CHECK(!out.changed && out.count == 0u,
         "the library H.264 SPS was overridden (%u item(s), first %s)", out.count,
         out.count != 0u ? out.changes[0].field : "-");
   memset(&out, 0, sizeof(out));
   panvk_video_enc_override_h264_pps(&h264.pps, STD_VIDEO_H264_PROFILE_IDC_HIGH,
                                    &out);
   CHECK(!out.changed && out.count == 0u,
         "the library H.264 PPS was overridden (%u item(s))", out.count);

   h265_units_library(&h265, 1920u, 1080u);
   memset(&out, 0, sizeof(out));
   panvk_video_enc_override_h265_vps(&h265.vps, &out);
   CHECK(!out.changed, "the library H.265 VPS was overridden (%u item(s))",
         out.count);
   memset(&out, 0, sizeof(out));
   panvk_video_enc_override_h265_sps(&h265.sps, &out);
   CHECK(!out.changed, "the library H.265 SPS was overridden (%u item(s): %s)",
         out.count, out.count != 0u ? out.changes[0].field : "-");
   memset(&out, 0, sizeof(out));
   panvk_video_enc_override_h265_pps(&h265.pps, &out);
   CHECK(!out.changed, "the library H.265 PPS was overridden (%u item(s): %s)",
         out.count, out.count != 0u ? out.changes[0].field : "-");

   /* 参数对象一侧：没有任何编号被改过，反馈的 hasOverrides 为假。 */
   env_init();
   result = session_create(PANVK_VIDEO_ENC_CODEC_H264,
                           STD_VIDEO_H264_PROFILE_IDC_HIGH, 1920u, 1080u,
                           &session);
   if (result == VK_SUCCESS) {
      h264_sps_ptrs[0] = h264.sps;
      h264_pps_ptrs[0] = h264.pps;
      memset(&h264_add, 0, sizeof(h264_add));
      h264_add.sType =
         VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR;
      h264_add.stdSPSCount = 1u;
      h264_add.pStdSPSs = h264_sps_ptrs;
      h264_add.stdPPSCount = 1u;
      h264_add.pStdPPSs = h264_pps_ptrs;
      result = h264_params_create(session, VK_NULL_HANDLE, 1u, 1u, &h264_add,
                                  &params);
      CHECK(result == VK_SUCCESS, "H.264 params: create returns %d", (int)result);
      if (result == VK_SUCCESS) {
         got = h264_get(params, true, true, 0u, 0u, 0u, NULL);
         CHECK(got.has_sps == VK_FALSE && got.has_pps == VK_FALSE,
               "H.264: the overrides are %u and %u, expected 0 and 0",
               (unsigned)got.has_sps, (unsigned)got.has_pps);
         CHECK(got.has_overrides == VK_FALSE, "H.264: hasOverrides is true");
         /* 覆盖位的查询：这一组没有改过，SPS 0 与 PPS 0 都回 0；编码格式与对象不符
          * （H.265 问一份 H.264 对象）也返回 0。 */
         CHECK(panvk_video_enc_params_override_bits(
                  params_of(params), (uint32_t)PANVK_VIDEO_ENC_CODEC_H264, 0u, 0u,
                  0u) == 0u,
               "the library H.264 object reports an overridden parameter set");
         CHECK(panvk_video_enc_params_override_bits(
                  params_of(params), (uint32_t)PANVK_VIDEO_ENC_CODEC_H265, 0u, 0u,
                  0u) == 0u,
               "an H.264 object reports bits for the H.265 codec");
         panvk_DestroyVideoSessionParametersKHR(test_device, params, NULL);
         params = VK_NULL_HANDLE;
      }
      panvk_DestroyVideoSessionKHR(test_device, session, NULL);
   }
   env_fini();

   env_init();
   result = session_create(PANVK_VIDEO_ENC_CODEC_H265,
                           STD_VIDEO_H265_PROFILE_IDC_MAIN, 1920u, 1080u,
                           &session);
   if (result == VK_SUCCESS) {
      h265_vps_ptrs[0] = h265.vps;
      h265_sps_ptrs[0] = h265.sps;
      h265_pps_ptrs[0] = h265.pps;
      memset(&h265_add, 0, sizeof(h265_add));
      h265_add.sType =
         VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_SESSION_PARAMETERS_ADD_INFO_KHR;
      h265_add.stdVPSCount = 1u;
      h265_add.pStdVPSs = h265_vps_ptrs;
      h265_add.stdSPSCount = 1u;
      h265_add.pStdSPSs = h265_sps_ptrs;
      h265_add.stdPPSCount = 1u;
      h265_add.pStdPPSs = h265_pps_ptrs;
      result = h265_params_create(session, VK_NULL_HANDLE, 1u, 1u, 1u, &h265_add,
                                  &params);
      CHECK(result == VK_SUCCESS, "H.265 params: create returns %d", (int)result);
      if (result == VK_SUCCESS) {
         got = h265_get(params, true, true, true, 0u, 0u, 0u, 0u, NULL);
         CHECK(got.has_vps == VK_FALSE && got.has_sps == VK_FALSE &&
                  got.has_pps == VK_FALSE,
               "H.265: the overrides are %u/%u/%u, expected all 0",
               (unsigned)got.has_vps, (unsigned)got.has_sps,
               (unsigned)got.has_pps);
         CHECK(got.has_overrides == VK_FALSE, "H.265: hasOverrides is true");
         /* 覆盖位的查询：VPS、SPS、PPS 的编号都是 0，没有改过，返回 0。 */
         CHECK(panvk_video_enc_params_override_bits(
                  params_of(params), (uint32_t)PANVK_VIDEO_ENC_CODEC_H265, 0u, 0u,
                  0u) == 0u,
               "the library H.265 object reports an overridden parameter set");
         panvk_DestroyVideoSessionParametersKHR(test_device, params, NULL);
      }
      panvk_DestroyVideoSessionKHR(test_device, session, NULL);
   }
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 5：H.265 的 FFmpeg 缺省参数集                                    */
/* ------------------------------------------------------------------ */

static void
test_h265_ffmpeg(void)
{
   struct h265_units units;
   StdVideoH265VideoParameterSet vps_ptrs[1];
   StdVideoH265SequenceParameterSet sps_ptrs[1];
   StdVideoH265PictureParameterSet pps_ptrs[1];
   VkVideoEncodeH265SessionParametersAddInfoKHR add;
   VkVideoSessionKHR session = VK_NULL_HANDLE;
   VkVideoSessionParametersKHR params = VK_NULL_HANDLE;
   const StdVideoH265VideoParameterSet *vps;
   const StdVideoH265SequenceParameterSet *sps;
   const StdVideoH265PictureParameterSet *pps;
   struct get_result got;
   VkResult result;

   env_init();
   result = session_create(PANVK_VIDEO_ENC_CODEC_H265,
                           STD_VIDEO_H265_PROFILE_IDC_MAIN, 1920u, 1080u,
                           &session);
   CHECK(result == VK_SUCCESS, "H.265 session: create returns %d", (int)result);
   if (result != VK_SUCCESS) {
      env_fini();
      return;
   }

   /* 1920×1080 在 FFmpeg 里落在 1920×1088 的 surface 上，SPS 写 surface 的宽高、
    * 下窗口写 4（裁回 1080 行）。强帧内平滑取 0（库写 1），核对覆盖不改它。 */
   h265_units_ffmpeg(&units, 1920u, 1088u, 1920u, 1080u, 0);
   units.sps.flags.strong_intra_smoothing_enabled_flag = 0u;
   vps_ptrs[0] = units.vps;
   sps_ptrs[0] = units.sps;
   pps_ptrs[0] = units.pps;
   memset(&add, 0, sizeof(add));
   add.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_SESSION_PARAMETERS_ADD_INFO_KHR;
   add.stdVPSCount = 1u;
   add.pStdVPSs = vps_ptrs;
   add.stdSPSCount = 1u;
   add.pStdSPSs = sps_ptrs;
   add.stdPPSCount = 1u;
   add.pStdPPSs = pps_ptrs;

   result = h265_params_create(session, VK_NULL_HANDLE, 1u, 1u, 1u, &add, &params);
   CHECK(result == VK_SUCCESS, "H.265 params: create returns %d", (int)result);
   if (result == VK_SUCCESS) {
      /* VPS：子层与 DPB 三项取库的取值（1 → 2 是 FFmpeg 与本库的一处差别）。 */
      vps = stored_h265_vps(params, 0u);
      CHECK(vps != NULL, "the VPS is missing");
      if (vps != NULL) {
         CHECK(vps->vps_max_sub_layers_minus1 == 0u,
               "vps_max_sub_layers_minus1 is %u",
               (unsigned)vps->vps_max_sub_layers_minus1);
         CHECK(vps->pDecPicBufMgr != NULL &&
                  vps->pDecPicBufMgr->max_dec_pic_buffering_minus1[0] == 2u &&
                  vps->pDecPicBufMgr->max_num_reorder_pics[0] == 0u &&
                  vps->pDecPicBufMgr->max_latency_increase_plus1[0] == 0u,
               "the VPS DPB manager was not overridden");
         CHECK(vps->pProfileTierLevel != NULL &&
                  vps->pProfileTierLevel->general_profile_idc ==
                     STD_VIDEO_H265_PROFILE_IDC_MAIN,
               "the VPS profile tier level changed");
      }

      /* SPS：CTB 64、变换块 4～32、两个变换层次深度 0、AMP 与 PCM 与长期参考与
       * TMVP 与缩放表与分离颜色平面 0、一个子层、DPB 三项、无短期参考集。 */
      sps = stored_h265_sps(params, 0u);
      CHECK(sps != NULL, "the SPS is missing");
      if (sps != NULL) {
         CHECK(sps->pic_width_in_luma_samples == 1920u &&
                  sps->pic_height_in_luma_samples == 1088u,
               "the SPS size is %ux%u",
               (unsigned)sps->pic_width_in_luma_samples,
               (unsigned)sps->pic_height_in_luma_samples);
         CHECK(sps->flags.conformance_window_flag == 1u &&
                  sps->conf_win_right_offset == 0u &&
                  sps->conf_win_bottom_offset == 4u,
               "the SPS window is flag %u, right %u, bottom %u",
               (unsigned)sps->flags.conformance_window_flag,
               (unsigned)sps->conf_win_right_offset,
               (unsigned)sps->conf_win_bottom_offset);
         CHECK(sps->log2_min_luma_coding_block_size_minus3 == 0u &&
                  sps->log2_diff_max_min_luma_coding_block_size == 3u,
               "the CTB size fields are %u and %u",
               (unsigned)sps->log2_min_luma_coding_block_size_minus3,
               (unsigned)sps->log2_diff_max_min_luma_coding_block_size);
         CHECK(sps->log2_min_luma_transform_block_size_minus2 == 0u &&
                  sps->log2_diff_max_min_luma_transform_block_size == 3u,
               "the transform block size fields are %u and %u",
               (unsigned)sps->log2_min_luma_transform_block_size_minus2,
               (unsigned)sps->log2_diff_max_min_luma_transform_block_size);
         CHECK(sps->max_transform_hierarchy_depth_inter == 0u &&
                  sps->max_transform_hierarchy_depth_intra == 0u,
               "the transform hierarchy depths are %u and %u",
               (unsigned)sps->max_transform_hierarchy_depth_inter,
               (unsigned)sps->max_transform_hierarchy_depth_intra);
         CHECK(sps->flags.long_term_ref_pics_present_flag == 0u &&
                  sps->flags.sps_temporal_mvp_enabled_flag == 0u &&
                  sps->flags.pcm_enabled_flag == 0u &&
                  sps->flags.scaling_list_enabled_flag == 0u &&
                  sps->flags.separate_colour_plane_flag == 0u,
               "one of the five SPS flags was not cleared");
         /* amp_enabled_flag 不覆盖：FFmpeg 写 1 且不取回它的覆盖；硬件的帧间 CU 只用
          * PART_2Nx2N，两种取值下码流相同。 */
         CHECK(sps->flags.amp_enabled_flag == 1u,
               "amp_enabled_flag is %u, FFmpeg writes 1 and the driver keeps it",
               (unsigned)sps->flags.amp_enabled_flag);
         CHECK(sps->sps_max_sub_layers_minus1 == 0u, "sps_max_sub_layers_minus1 is %u",
               (unsigned)sps->sps_max_sub_layers_minus1);
         CHECK(sps->pDecPicBufMgr != NULL &&
                  sps->pDecPicBufMgr->max_dec_pic_buffering_minus1[0] == 2u &&
                  sps->pDecPicBufMgr->max_num_reorder_pics[0] == 0u,
               "the SPS DPB manager was not overridden");
         CHECK(sps->num_short_term_ref_pic_sets == 0u,
               "num_short_term_ref_pic_sets is %u",
               (unsigned)sps->num_short_term_ref_pic_sets);
         /* 不覆盖的项：profile、level、POC 位宽、SAO、强帧内平滑、色度格式、VUI。 */
         CHECK(sps->chroma_format_idc == STD_VIDEO_H265_CHROMA_FORMAT_IDC_420,
               "chroma_format_idc is %d", (int)sps->chroma_format_idc);
         CHECK(sps->log2_max_pic_order_cnt_lsb_minus4 == 8u,
               "log2_max_pic_order_cnt_lsb_minus4 is %u",
               (unsigned)sps->log2_max_pic_order_cnt_lsb_minus4);
         CHECK(sps->flags.sample_adaptive_offset_enabled_flag == 0u,
               "sample_adaptive_offset_enabled_flag is %u",
               (unsigned)sps->flags.sample_adaptive_offset_enabled_flag);
         CHECK(sps->flags.strong_intra_smoothing_enabled_flag == 0u,
               "strong_intra_smoothing_enabled_flag is %u, expected the "
               "application's 0",
               (unsigned)sps->flags.strong_intra_smoothing_enabled_flag);
         CHECK(sps->pProfileTierLevel != NULL &&
                  sps->pProfileTierLevel->general_profile_idc ==
                     STD_VIDEO_H265_PROFILE_IDC_MAIN &&
                  sps->pProfileTierLevel->general_level_idc ==
                     STD_VIDEO_H265_LEVEL_IDC_5_1,
               "the SPS profile tier level changed");
         CHECK(sps->pSequenceParameterSetVui != NULL &&
                  sps->pSequenceParameterSetVui->video_format == 5u &&
                  sps->pSequenceParameterSetVui->vui_time_scale == 30u,
               "the SPS VUI was not carried over unchanged");
      }

      /* PPS：表的二十五项。FFmpeg 的这份 PPS 除 deblocking_filter_control_present_flag
       * 之外已是库的取值：FFmpeg 不写这一位（留 0），库写 1，因此 PPS 置位（库把父位与
       * disabled 与两个偏移一起钉住）。其余改过的一组见取回用例（那里给
       * tiles_enabled_flag 与 weighted_pred_flag）。 */
      pps = stored_h265_pps(params, 0u);
      CHECK(pps != NULL, "the PPS is missing");
      if (pps != NULL) {
         CHECK(pps->flags.deblocking_filter_control_present_flag == 1u &&
                  pps->flags.pps_deblocking_filter_disabled_flag == 0u &&
                  pps->pps_beta_offset_div2 == 0 && pps->pps_tc_offset_div2 == 0,
               "the deblocking fields are control %u, disabled %u, beta %d, tc %d",
               (unsigned)pps->flags.deblocking_filter_control_present_flag,
               (unsigned)pps->flags.pps_deblocking_filter_disabled_flag,
               (int)pps->pps_beta_offset_div2, (int)pps->pps_tc_offset_div2);
         CHECK(pps->num_ref_idx_l0_default_active_minus1 == 0u &&
                  pps->num_ref_idx_l1_default_active_minus1 == 0u,
               "the reference list defaults are %u and %u",
               (unsigned)pps->num_ref_idx_l0_default_active_minus1,
               (unsigned)pps->num_ref_idx_l1_default_active_minus1);
         CHECK(pps->init_qp_minus26 == 0, "init_qp_minus26 is %d",
               (int)pps->init_qp_minus26);
         CHECK(pps->flags.cu_qp_delta_enabled_flag == 1u &&
                  pps->diff_cu_qp_delta_depth == 0u,
               "the CU QP delta fields are %u and %u",
               (unsigned)pps->flags.cu_qp_delta_enabled_flag,
               (unsigned)pps->diff_cu_qp_delta_depth);
         CHECK(pps->flags.cabac_init_present_flag == 1u &&
                  pps->flags.sign_data_hiding_enabled_flag == 0u &&
                  pps->flags.output_flag_present_flag == 0u &&
                  pps->num_extra_slice_header_bits == 0u,
               "the CABAC init, sign hiding, output flag or extra bits changed");
         CHECK(pps->flags.weighted_pred_flag == 0u &&
                  pps->flags.weighted_bipred_flag == 0u &&
                  pps->flags.transquant_bypass_enabled_flag == 0u &&
                  pps->flags.tiles_enabled_flag == 0u &&
                  pps->flags.entropy_coding_sync_enabled_flag == 0u &&
                  pps->flags.dependent_slice_segments_enabled_flag == 0u,
               "one of the six PPS flags was not cleared");
         CHECK(pps->flags.deblocking_filter_override_enabled_flag == 0u &&
                  pps->flags.pps_scaling_list_data_present_flag == 0u &&
                  pps->log2_parallel_merge_level_minus2 == 0u &&
                  pps->flags.slice_segment_header_extension_present_flag == 0u &&
                  pps->flags.transform_skip_enabled_flag == 0u &&
                  pps->flags.constrained_intra_pred_flag == 0u,
               "one of the deblocking, scaling, merge level, extension, transform "
               "skip or constrained intra fields changed");
         CHECK(pps->flags.pps_loop_filter_across_slices_enabled_flag == 1u,
               "pps_loop_filter_across_slices_enabled_flag is %u",
               (unsigned)pps->flags.pps_loop_filter_across_slices_enabled_flag);
         CHECK(pps->pps_cb_qp_offset == 0 && pps->pps_cr_qp_offset == 0,
               "the chroma QP offsets changed");
         CHECK(pps->pps_pic_parameter_set_id == 0u, "the PPS id changed");
      }

      got = h265_get(params, true, true, true, 0u, 0u, 0u, 0u, NULL);
      CHECK(got.result == VK_SUCCESS, "the query returns %d", (int)got.result);
      CHECK(got.has_vps == VK_TRUE, "hasStdVPSOverrides is false");
      CHECK(got.has_sps == VK_TRUE, "hasStdSPSOverrides is false");
      CHECK(got.has_pps == VK_TRUE,
            "hasStdPPSOverrides is false; the deblocking control flag is overridden "
            "to the library's 1");
      CHECK(got.has_overrides == VK_TRUE, "hasOverrides is false");
      CHECK(got.size > 0u, "the encoded size is 0");

      panvk_DestroyVideoSessionParametersKHR(test_device, params, NULL);
   }

   panvk_DestroyVideoSessionKHR(test_device, session, NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 14：H.265 PPS 的去块三项非缺省值                                 */
/* ------------------------------------------------------------------ */

/* 应用把 pps_deblocking_filter_disabled_flag 给 1、两个偏移给非 0（都是规范允许的取值）：
 * 覆盖把三项拉回库的 0（硬件固定开去块、偏移 0），deblocking_filter_override_enabled_flag
 * 仍为 0。用例 5 的 FFmpeg PPS 这三项本来就是 0，分辨不出覆盖有没有把非 0 的值改掉。 */
static void
test_h265_deblocking(void)
{
   struct h265_units units;
   StdVideoH265VideoParameterSet vps_ptrs[1];
   StdVideoH265SequenceParameterSet sps_ptrs[1];
   StdVideoH265PictureParameterSet pps_ptrs[1];
   VkVideoEncodeH265SessionParametersAddInfoKHR add;
   VkVideoSessionKHR session = VK_NULL_HANDLE;
   VkVideoSessionParametersKHR params = VK_NULL_HANDLE;
   const StdVideoH265PictureParameterSet *pps;
   VkResult result;

   env_init();
   result = session_create(PANVK_VIDEO_ENC_CODEC_H265,
                           STD_VIDEO_H265_PROFILE_IDC_MAIN, 1920u, 1080u,
                           &session);
   CHECK(result == VK_SUCCESS, "H.265 session: create returns %d", (int)result);
   if (result != VK_SUCCESS) {
      env_fini();
      return;
   }

   h265_units_library(&units, 1920u, 1080u);
   units.pps.flags.pps_deblocking_filter_disabled_flag = 1u;
   units.pps.pps_beta_offset_div2 = (int8_t)3;
   units.pps.pps_tc_offset_div2 = (int8_t)-2;
   vps_ptrs[0] = units.vps;
   sps_ptrs[0] = units.sps;
   pps_ptrs[0] = units.pps;
   memset(&add, 0, sizeof(add));
   add.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_SESSION_PARAMETERS_ADD_INFO_KHR;
   add.stdVPSCount = 1u;
   add.pStdVPSs = vps_ptrs;
   add.stdSPSCount = 1u;
   add.pStdSPSs = sps_ptrs;
   add.stdPPSCount = 1u;
   add.pStdPPSs = pps_ptrs;

   result = h265_params_create(session, VK_NULL_HANDLE, 1u, 1u, 1u, &add, &params);
   CHECK(result == VK_SUCCESS, "H.265 params: create returns %d", (int)result);
   if (result == VK_SUCCESS) {
      pps = stored_h265_pps(params, 0u);
      CHECK(pps != NULL, "the PPS is missing");
      if (pps != NULL) {
         CHECK(pps->flags.pps_deblocking_filter_disabled_flag == 0u &&
                  pps->pps_beta_offset_div2 == 0 &&
                  pps->pps_tc_offset_div2 == 0,
               "the deblocking fields are disabled %u, beta %d, tc %d, expected "
               "all 0",
               (unsigned)pps->flags.pps_deblocking_filter_disabled_flag,
               (int)pps->pps_beta_offset_div2, (int)pps->pps_tc_offset_div2);
         CHECK(pps->flags.deblocking_filter_override_enabled_flag == 0u,
               "deblocking_filter_override_enabled_flag is %u",
               (unsigned)pps->flags.deblocking_filter_override_enabled_flag);
      }
      panvk_DestroyVideoSessionParametersKHR(test_device, params, NULL);
   }

   panvk_DestroyVideoSessionKHR(test_device, session, NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 6：H.265 的尺寸覆盖（纯函数，脚本第 5 节）                       */
/* ------------------------------------------------------------------ */

/* 应用的 SPS 给出编码尺寸与它自己的裁剪窗；驱动按 8 向上对齐，补的像素加进右与下两
 * 个窗口偏移（单位 2 像素）。宽高本来就对齐的一份不改。 */
static void
test_h265_size_override(void)
{
   static const struct {
      uint32_t width;
      uint32_t height;
      uint32_t crop_right;
      uint32_t crop_bottom;
      uint32_t want_width;
      uint32_t want_height;
      uint32_t want_right;
      uint32_t want_bottom;
      bool want_changed;
   } cases[] = {
      /* 1920×1080：已对齐，不动 */
      {1920u, 1080u, 0u, 0u, 1920u, 1080u, 0u, 0u, false},
      /* 1366×768：宽补 2，右窗口加 1 */
      {1366u, 768u, 0u, 0u, 1368u, 768u, 1u, 0u, true},
      /* 1918×1078：宽高各补 2，右与下窗口各加 1（脚本第 5 节的核对） */
      {1918u, 1078u, 0u, 0u, 1920u, 1080u, 1u, 1u, true},
      /* 1364×766：宽补 4（右加 2）、高补 2（下加 1） */
      {1364u, 766u, 0u, 0u, 1368u, 768u, 2u, 1u, true},
      /* 1920×1080 带应用自己的下窗口 4：已对齐，窗口原样 */
      {1920u, 1080u, 0u, 4u, 1920u, 1080u, 0u, 4u, false},
   };
   uint32_t i;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      struct h265_units units;
      struct panvk_video_enc_ps_override out;

      /* 除尺寸与窗口之外的各项都取库的取值，这样 changed 只反映尺寸这一项。 */
      h265_units_library(&units, cases[i].width, cases[i].height);
      units.sps.conf_win_right_offset = cases[i].crop_right;
      units.sps.conf_win_bottom_offset = cases[i].crop_bottom;
      units.sps.flags.conformance_window_flag =
         (cases[i].crop_right != 0u || cases[i].crop_bottom != 0u) ? 1u : 0u;

      memset(&out, 0, sizeof(out));
      panvk_video_enc_override_h265_sps(&units.sps, &out);

      CHECK(units.sps.pic_width_in_luma_samples == cases[i].want_width &&
               units.sps.pic_height_in_luma_samples == cases[i].want_height,
            "case %u: the size is %ux%u, expected %ux%u", i,
            (unsigned)units.sps.pic_width_in_luma_samples,
            (unsigned)units.sps.pic_height_in_luma_samples,
            cases[i].want_width, cases[i].want_height);
      CHECK(units.sps.conf_win_right_offset == cases[i].want_right &&
               units.sps.conf_win_bottom_offset == cases[i].want_bottom,
            "case %u: the window is (right %u, bottom %u), expected (%u, %u)", i,
            (unsigned)units.sps.conf_win_right_offset,
            (unsigned)units.sps.conf_win_bottom_offset, cases[i].want_right,
            cases[i].want_bottom);
      CHECK(out.changed == cases[i].want_changed,
            "case %u: changed is %u, expected %u", i, (unsigned)out.changed,
            (unsigned)cases[i].want_changed);
      if (!cases[i].want_changed) {
         CHECK(units.sps.flags.conformance_window_flag ==
                  (cases[i].crop_bottom != 0u ? 1u : 0u),
               "case %u: the conformance window flag changed", i);
      } else {
         CHECK(units.sps.flags.conformance_window_flag == 1u,
               "case %u: the conformance window flag is not set", i);
      }
   }
}

/* ------------------------------------------------------------------ */
/* 用例 7：模板                                                         */
/* ------------------------------------------------------------------ */

/* 以覆盖过的参数对象作模板建新对象：新对象里的参数集是覆盖过的取值，覆盖位随模板
 * （模板里的参数集已经覆盖过，重运行覆盖找不出改动，不复制位就会丢掉"改过"）。 */
static void
test_template(void)
{
   struct h264_units units;
   StdVideoH264SequenceParameterSet sps_ptrs[1];
   StdVideoH264PictureParameterSet pps_ptrs[1];
   VkVideoEncodeH264SessionParametersAddInfoKHR add;
   VkVideoSessionKHR session = VK_NULL_HANDLE;
   VkVideoSessionParametersKHR templ = VK_NULL_HANDLE;
   VkVideoSessionParametersKHR copy = VK_NULL_HANDLE;
   const StdVideoH264SequenceParameterSet *sps;
   struct get_result got;
   VkResult result;

   env_init();
   result = session_create(PANVK_VIDEO_ENC_CODEC_H264,
                           STD_VIDEO_H264_PROFILE_IDC_HIGH, 1920u, 1080u,
                           &session);
   CHECK(result == VK_SUCCESS, "H.264 session: create returns %d", (int)result);
   if (result != VK_SUCCESS) {
      env_fini();
      return;
   }

   /* max_num_ref_frames 2 让 SPS 被改过一项（库只编一个参考），模板才有"改过"位。 */
   h264_units_ffmpeg(&units, 1920u, 1080u, STD_VIDEO_H264_PROFILE_IDC_HIGH, 0, 0u);
   units.sps.max_num_ref_frames = 2u;
   sps_ptrs[0] = units.sps;
   pps_ptrs[0] = units.pps;
   memset(&add, 0, sizeof(add));
   add.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR;
   add.stdSPSCount = 1u;
   add.pStdSPSs = sps_ptrs;
   add.stdPPSCount = 1u;
   add.pStdPPSs = pps_ptrs;

   result = h264_params_create(session, VK_NULL_HANDLE, 1u, 1u, &add, &templ);
   CHECK(result == VK_SUCCESS, "the template: create returns %d", (int)result);

   if (result == VK_SUCCESS) {
      result = h264_params_create(session, templ, 1u, 1u, NULL, &copy);
      CHECK(result == VK_SUCCESS, "the copy: create returns %d", (int)result);
      if (result == VK_SUCCESS) {
         sps = stored_h264_sps(copy, 0u);
         CHECK(sps != NULL, "the copy has no SPS");
         if (sps != NULL) {
            CHECK(sps->pic_order_cnt_type == STD_VIDEO_H264_POC_TYPE_2 &&
                     sps->max_num_ref_frames == 1u &&
                     sps->log2_max_pic_order_cnt_lsb_minus4 == 0u,
                  "the copy holds POC type %d, %u ref frames, log2 %u",
                  (int)sps->pic_order_cnt_type,
                  (unsigned)sps->max_num_ref_frames,
                  (unsigned)sps->log2_max_pic_order_cnt_lsb_minus4);
         }
         got = h264_get(copy, true, true, 0u, 0u, 0u, NULL);
         CHECK(got.has_sps == VK_TRUE,
               "the copy lost the SPS override bit of the template");
         CHECK(got.has_overrides == VK_TRUE, "the copy: hasOverrides is false");
         panvk_DestroyVideoSessionParametersKHR(test_device, copy, NULL);
      }
      panvk_DestroyVideoSessionParametersKHR(test_device, templ, NULL);
   }

   panvk_DestroyVideoSessionKHR(test_device, session, NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 8：更新                                                         */
/* ------------------------------------------------------------------ */

/* 先建一个只带"各项已是库取值"的 SPS 的对象（没有改过），再追加一个带加权预测的
 * PPS：更新只置 PPS 的位，SPS 的位保持为假。 */
static void
test_update(void)
{
   struct h264_units sps_units;
   struct h264_units pps_units;
   StdVideoH264SequenceParameterSet sps_ptrs[1];
   StdVideoH264PictureParameterSet pps_ptrs[1];
   VkVideoEncodeH264SessionParametersAddInfoKHR add;
   VkVideoSessionParametersUpdateInfoKHR update;
   VkVideoSessionKHR session = VK_NULL_HANDLE;
   VkVideoSessionParametersKHR params = VK_NULL_HANDLE;
   const StdVideoH264PictureParameterSet *pps;
   struct get_result got;
   VkResult result;

   env_init();
   result = session_create(PANVK_VIDEO_ENC_CODEC_H264,
                           STD_VIDEO_H264_PROFILE_IDC_HIGH, 1920u, 1080u,
                           &session);
   CHECK(result == VK_SUCCESS, "H.264 session: create returns %d", (int)result);
   if (result != VK_SUCCESS) {
      env_fini();
      return;
   }

   /* 两个参数集的容量都给 2：运行时的 update 在"个数加新项达到上限"时回
    * VK_ERROR_TOO_MANY_OBJECTS。 */
   h264_units_library(&sps_units, 1920u, 1080u);
   sps_ptrs[0] = sps_units.sps;
   memset(&add, 0, sizeof(add));
   add.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR;
   add.stdSPSCount = 1u;
   add.pStdSPSs = sps_ptrs;

   result = h264_params_create(session, VK_NULL_HANDLE, 2u, 2u, &add, &params);
   CHECK(result == VK_SUCCESS, "params: create returns %d", (int)result);
   if (result != VK_SUCCESS) {
      panvk_DestroyVideoSessionKHR(test_device, session, NULL);
      env_fini();
      return;
   }

   got = h264_get(params, true, false, 0u, 0u, 0u, NULL);
   CHECK(got.has_sps == VK_FALSE, "the library SPS was overridden at create");

   /* 追加的 PPS 用 FFmpeg 的填法，再把加权预测打开（库只用 0）。 */
   h264_units_ffmpeg(&pps_units, 1920u, 1080u, STD_VIDEO_H264_PROFILE_IDC_HIGH,
                     0, 1u);
   pps_units.pps.flags.weighted_pred_flag = 1u;
   pps_ptrs[0] = pps_units.pps;
   memset(&add, 0, sizeof(add));
   add.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR;
   add.stdPPSCount = 1u;
   add.pStdPPSs = pps_ptrs;
   memset(&update, 0, sizeof(update));
   update.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_UPDATE_INFO_KHR;
   update.updateSequenceCount = 1u;
   update.pNext = &add;

   result = panvk_UpdateVideoSessionParametersKHR(test_device, params, &update);
   CHECK(result == VK_SUCCESS, "update returns %d", (int)result);

   pps = stored_h264_pps(params, 1u);
   CHECK(pps != NULL, "the added PPS is missing");
   if (pps != NULL)
      CHECK(pps->flags.weighted_pred_flag == 0u,
            "the added PPS was not overridden (weighted_pred_flag %u)",
            (unsigned)pps->flags.weighted_pred_flag);

   got = h264_get(params, true, true, 0u, 1u, 0u, NULL);
   CHECK(got.has_sps == VK_FALSE,
         "the SPS bit was set by an update that only added a PPS");
   CHECK(got.has_pps == VK_TRUE, "the added PPS bit is not set");
   CHECK(got.has_overrides == VK_TRUE, "hasOverrides is false");

   panvk_DestroyVideoSessionParametersKHR(test_device, params, NULL);
   panvk_DestroyVideoSessionKHR(test_device, session, NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 9：取回                                                         */
/* ------------------------------------------------------------------ */

static void
test_get_encoded_h264(void)
{
   struct h264_units units;
   StdVideoH264SequenceParameterSet sps_ptrs[1];
   StdVideoH264PictureParameterSet pps_ptrs[1];
   VkVideoEncodeH264SessionParametersAddInfoKHR add;
   VkVideoSessionKHR session = VK_NULL_HANDLE;
   VkVideoSessionParametersKHR params = VK_NULL_HANDLE;
   struct h264_sps_fields fields;
   uint8_t data[512];
   size_t total;
   struct get_result got;
   struct get_result sps_only;
   VkResult result;

   env_init();
   result = session_create(PANVK_VIDEO_ENC_CODEC_H264,
                           STD_VIDEO_H264_PROFILE_IDC_HIGH, 1920u, 1080u,
                           &session);
   CHECK(result == VK_SUCCESS, "H.264 session: create returns %d", (int)result);
   if (result != VK_SUCCESS) {
      env_fini();
      return;
   }

   /* POC 类型 2 的一组，max_num_ref_frames 取 2、PPS 的加权预测打开：SPS 与 PPS 都
    * 改过（POC 类型 2 本身不改）。 */
   h264_units_ffmpeg(&units, 1920u, 1080u, STD_VIDEO_H264_PROFILE_IDC_HIGH, 0, 0u);
   units.sps.max_num_ref_frames = 2u;
   units.pps.flags.weighted_pred_flag = 1u;
   sps_ptrs[0] = units.sps;
   pps_ptrs[0] = units.pps;
   memset(&add, 0, sizeof(add));
   add.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR;
   add.stdSPSCount = 1u;
   add.pStdSPSs = sps_ptrs;
   add.stdPPSCount = 1u;
   add.pStdPPSs = pps_ptrs;

   result = h264_params_create(session, VK_NULL_HANDLE, 1u, 1u, &add, &params);
   CHECK(result == VK_SUCCESS, "params: create returns %d", (int)result);
   if (result != VK_SUCCESS) {
      panvk_DestroyVideoSessionKHR(test_device, session, NULL);
      env_fini();
      return;
   }

   /* 容量 0（pData 为 NULL）：只问大小，反馈位照样填。 */
   got = h264_get(params, true, true, 0u, 0u, 0u, NULL);
   CHECK(got.result == VK_SUCCESS, "the size query returns %d", (int)got.result);
   CHECK(got.size > 0u, "the size query reports 0 bytes");
   CHECK(got.has_sps == VK_TRUE && got.has_pps == VK_TRUE,
         "the feedback bits are %u and %u, expected both true",
         (unsigned)got.has_sps, (unsigned)got.has_pps);
   CHECK(got.has_overrides == VK_TRUE, "hasOverrides is false");
   total = got.size;
   CHECK(total + 1u <= sizeof(data), "the encoded size %zu does not fit the "
         "buffer of %zu bytes", total, sizeof(data));

   /* 总长减一：不写、*pDataSize 写 0、返回 VK_INCOMPLETE，缓冲原样。 */
   memset(data, 0xa5, sizeof(data));
   got = h264_get(params, true, true, 0u, 0u, total - 1u, data);
   CHECK(got.result == VK_INCOMPLETE, "one byte short returns %d",
         (int)got.result);
   CHECK(got.size == 0u, "one byte short reports %zu bytes", got.size);
   CHECK(got.has_overrides == VK_TRUE,
         "hasOverrides is false on the incomplete call");
   CHECK(all_bytes(data, sizeof(data), 0xa5u),
         "one byte short wrote into the buffer");

   /* 恰好：容量等于总长，写完，*pDataSize 是写出的字节数；容量之外的一个字节
    * （data[total]，缓冲按 0xa5 填过）不动，按容量写过头时它会是第一个可观察的字节。 */
   memset(data, 0xa5, sizeof(data));
   got = h264_get(params, true, true, 0u, 0u, total, data);
   CHECK(got.result == VK_SUCCESS, "the exact call returns %d", (int)got.result);
   CHECK(got.size == total, "the exact call reports %zu bytes, expected %zu",
         got.size, total);
   CHECK(!all_bytes(data, total, 0xa5u), "the exact call wrote nothing");
   CHECK(data[total] == 0xa5u,
         "the exact call wrote past the encoded size (byte %zu is 0x%02x, "
         "expected 0xa5)", total, (unsigned)data[total]);

   /* 总长加一：写出的字节与恰好一遍相同，多出的那一个字节不动。 */
   memset(data, 0xa5, sizeof(data));
   got = h264_get(params, true, true, 0u, 0u, total + 1u, data);
   CHECK(got.result == VK_SUCCESS, "one byte extra returns %d", (int)got.result);
   CHECK(got.size == total, "one byte extra reports %zu bytes, expected %zu",
         got.size, total);
   CHECK(data[total] == 0xa5u,
         "one byte extra wrote past the encoded size (byte %zu is 0x%02x)", total,
         (unsigned)data[total]);

   /* 只取 SPS 得它的长度，再从合起来的码流里解析 SPS 的前几个字段。 */
   sps_only = h264_get(params, true, false, 0u, 0u, 0u, NULL);
   CHECK(sps_only.result == VK_SUCCESS && sps_only.size > 0u,
         "the SPS size query returns %d and %zu", (int)sps_only.result,
         sps_only.size);
   h264_parse_sps(data, sps_only.size, &fields);
   CHECK(fields.profile_idc == 100u, "the written profile_idc is %u (expected 100)",
         fields.profile_idc);
   CHECK(fields.level_idc == 50u,
         "the written level_idc is %u (expected 50, level 5.0)",
         fields.level_idc);
   CHECK(fields.chroma_format_idc == 1u,
         "the written chroma_format_idc is %u (expected 1)",
         fields.chroma_format_idc);
   CHECK(fields.log2_max_frame_num_minus4 == 4u,
         "the written log2_max_frame_num_minus4 is %u (expected 4)",
         fields.log2_max_frame_num_minus4);
   CHECK(fields.pic_order_cnt_type == 2u,
         "the written pic_order_cnt_type is %u (expected 2)",
         fields.pic_order_cnt_type);
   CHECK(fields.log2_max_pic_order_cnt_lsb_minus4 == 0u,
         "the written log2_max_pic_order_cnt_lsb_minus4 is %u (expected 0, a POC "
         "type 2 SPS does not carry it)",
         fields.log2_max_pic_order_cnt_lsb_minus4);
   CHECK(fields.max_num_ref_frames == 1u,
         "the written max_num_ref_frames is %u (expected 1)",
         fields.max_num_ref_frames);
   CHECK(fields.pic_width_in_mbs_minus1 == 119u &&
            fields.pic_height_in_map_units_minus1 == 67u,
         "the written size is %u + 1 by %u + 1 macroblocks",
         fields.pic_width_in_mbs_minus1, fields.pic_height_in_map_units_minus1);
   CHECK(fields.frame_mbs_only_flag == 1u, "the written frame_mbs_only_flag is %u",
         fields.frame_mbs_only_flag);

   /* 编号不存在：写一行原因并返回 VK_ERROR_UNKNOWN（这个命令的 errorcodes 里没有
    * VK_ERROR_INITIALIZATION_FAILED）。 */
   got = h264_get(params, true, false, 3u, 0u, 0u, NULL);
   CHECK(got.result == VK_ERROR_UNKNOWN,
         "a missing SPS id returns %d, expected VK_ERROR_UNKNOWN",
         (int)got.result);

   panvk_DestroyVideoSessionParametersKHR(test_device, params, NULL);
   panvk_DestroyVideoSessionKHR(test_device, session, NULL);
   env_fini();
}

static void
test_get_encoded_h265(void)
{
   struct h265_units units;
   StdVideoH265VideoParameterSet vps_ptrs[1];
   StdVideoH265SequenceParameterSet sps_ptrs[1];
   StdVideoH265PictureParameterSet pps_ptrs[1];
   VkVideoEncodeH265SessionParametersAddInfoKHR add;
   VkVideoSessionKHR session = VK_NULL_HANDLE;
   VkVideoSessionParametersKHR params = VK_NULL_HANDLE;
   struct h265_sps_fields fields;
   uint8_t data[512];
   size_t total;
   struct get_result got;
   struct get_result vps_only;
   VkResult result;

   env_init();
   result = session_create(PANVK_VIDEO_ENC_CODEC_H265,
                           STD_VIDEO_H265_PROFILE_IDC_MAIN, 1920u, 1080u,
                           &session);
   CHECK(result == VK_SUCCESS, "H.265 session: create returns %d", (int)result);
   if (result != VK_SUCCESS) {
      env_fini();
      return;
   }

   /* SPS 用 1918×1078（不按 8 对齐，应用没给窗口），PPS 打开 tile 与加权预测：
   * 三份参数集都改过。 */
   h265_units_ffmpeg(&units, 1918u, 1078u, 1918u, 1078u, 0);
   units.pps.flags.tiles_enabled_flag = 1u;
   units.pps.flags.weighted_pred_flag = 1u;
   vps_ptrs[0] = units.vps;
   sps_ptrs[0] = units.sps;
   pps_ptrs[0] = units.pps;
   memset(&add, 0, sizeof(add));
   add.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_SESSION_PARAMETERS_ADD_INFO_KHR;
   add.stdVPSCount = 1u;
   add.pStdVPSs = vps_ptrs;
   add.stdSPSCount = 1u;
   add.pStdSPSs = sps_ptrs;
   add.stdPPSCount = 1u;
   add.pStdPPSs = pps_ptrs;

   result = h265_params_create(session, VK_NULL_HANDLE, 1u, 1u, 1u, &add, &params);
   CHECK(result == VK_SUCCESS, "params: create returns %d", (int)result);
   if (result != VK_SUCCESS) {
      panvk_DestroyVideoSessionKHR(test_device, session, NULL);
      env_fini();
      return;
   }

   got = h265_get(params, true, true, true, 0u, 0u, 0u, 0u, NULL);
   CHECK(got.result == VK_SUCCESS, "the size query returns %d", (int)got.result);
   CHECK(got.size > 0u, "the size query reports 0 bytes");
   CHECK(got.has_vps == VK_TRUE && got.has_sps == VK_TRUE &&
            got.has_pps == VK_TRUE,
         "the feedback bits are %u/%u/%u, expected all true",
         (unsigned)got.has_vps, (unsigned)got.has_sps, (unsigned)got.has_pps);
   CHECK(got.has_overrides == VK_TRUE, "hasOverrides is false");
   total = got.size;
   CHECK(total + 1u <= sizeof(data), "the encoded size %zu does not fit the "
         "buffer of %zu bytes", total, sizeof(data));

   /* 总长减一：不写、*pDataSize 写 0、返回 VK_INCOMPLETE，缓冲原样。 */
   memset(data, 0xa5, sizeof(data));
   got = h265_get(params, true, true, true, 0u, 0u, 0u, total - 1u, data);
   CHECK(got.result == VK_INCOMPLETE, "one byte short returns %d",
         (int)got.result);
   CHECK(got.size == 0u, "one byte short reports %zu bytes", got.size);
   CHECK(all_bytes(data, sizeof(data), 0xa5u),
         "one byte short wrote into the buffer");

   /* 恰好：容量等于总长，写完，*pDataSize 是写出的字节数；容量之外的一个字节
    * （data[total]，缓冲按 0xa5 填过）不动，按容量写过头时它会是第一个可观察的字节。 */
   memset(data, 0xa5, sizeof(data));
   got = h265_get(params, true, true, true, 0u, 0u, 0u, total, data);
   CHECK(got.result == VK_SUCCESS, "the exact call returns %d", (int)got.result);
   CHECK(got.size == total, "the exact call reports %zu bytes, expected %zu",
         got.size, total);
   CHECK(!all_bytes(data, total, 0xa5u), "the exact call wrote nothing");
   CHECK(data[total] == 0xa5u,
         "the exact call wrote past the encoded size (byte %zu is 0x%02x, "
         "expected 0xa5)", total, (unsigned)data[total]);

   /* 总长加一：写出的字节与恰好一遍相同，多出的那一个字节不动。 */
   memset(data, 0xa5, sizeof(data));
   got = h265_get(params, true, true, true, 0u, 0u, 0u, total + 1u, data);
   CHECK(got.result == VK_SUCCESS, "one byte extra returns %d", (int)got.result);
   CHECK(got.size == total, "one byte extra reports %zu bytes, expected %zu",
         got.size, total);
   CHECK(data[total] == 0xa5u,
         "one byte extra wrote past the encoded size (byte %zu is 0x%02x)", total,
         (unsigned)data[total]);

   /* VPS 在合起来的码流最前面；只取 VPS 得它的长度，SPS 从那个偏移开始。 */
   vps_only = h265_get(params, true, false, false, 0u, 0u, 0u, 0u, NULL);
   CHECK(vps_only.result == VK_SUCCESS && vps_only.size > 0u &&
            vps_only.size < total,
         "the VPS size query returns %d and %zu", (int)vps_only.result,
         vps_only.size);
   memset(&fields, 0, sizeof(fields));
   if (vps_only.size < sizeof(data))
      h265_parse_sps(data + vps_only.size, total - vps_only.size, &fields);

   CHECK(fields.pic_width_in_luma_samples == 1920u &&
            fields.pic_height_in_luma_samples == 1080u,
         "the written size is %ux%u, expected 1920x1080",
         fields.pic_width_in_luma_samples, fields.pic_height_in_luma_samples);
   CHECK(fields.conformance_window_flag == 1u,
         "the written conformance_window_flag is %u, expected 1",
         fields.conformance_window_flag);
   CHECK(fields.conf_win_right_offset == 1u && fields.conf_win_bottom_offset == 1u,
         "the written window is (right %u, bottom %u), expected (1, 1)",
         fields.conf_win_right_offset, fields.conf_win_bottom_offset);
   CHECK(fields.sps_max_sub_layers_minus1 == 0u,
         "the written sps_max_sub_layers_minus1 is %u",
         fields.sps_max_sub_layers_minus1);
   CHECK(fields.general_profile_idc == 1u,
         "the written general_profile_idc is %u (expected 1, Main)",
         fields.general_profile_idc);
   CHECK(fields.general_level_idc == 153u,
         "the written general_level_idc is %u (expected 153, level 5.1)",
         fields.general_level_idc);
   CHECK(fields.chroma_format_idc == 1u,
         "the written chroma_format_idc is %u (expected 1)",
         fields.chroma_format_idc);
   CHECK(fields.log2_max_pic_order_cnt_lsb_minus4 == 8u,
         "the written log2_max_pic_order_cnt_lsb_minus4 is %u (expected 8)",
         fields.log2_max_pic_order_cnt_lsb_minus4);
   CHECK(fields.log2_min_luma_coding_block_size_minus3 == 0u &&
            fields.log2_diff_max_min_luma_coding_block_size == 3u,
         "the written CTB fields are %u and %u",
         fields.log2_min_luma_coding_block_size_minus3,
         fields.log2_diff_max_min_luma_coding_block_size);
   CHECK(fields.log2_min_luma_transform_block_size_minus2 == 0u &&
            fields.log2_diff_max_min_luma_transform_block_size == 3u,
         "the written transform block fields are %u and %u",
         fields.log2_min_luma_transform_block_size_minus2,
         fields.log2_diff_max_min_luma_transform_block_size);
   CHECK(fields.max_transform_hierarchy_depth_inter == 0u &&
            fields.max_transform_hierarchy_depth_intra == 0u,
         "the written transform hierarchy depths are %u and %u",
         fields.max_transform_hierarchy_depth_inter,
         fields.max_transform_hierarchy_depth_intra);
   CHECK(fields.amp_enabled_flag == 1u && fields.pcm_enabled_flag == 0u &&
            fields.num_short_term_ref_pic_sets == 0u,
         "the written amp, pcm or short term ref pic sets differ (0x%x/0x%x/%u; "
         "amp is FFmpeg's 1, kept)",
         fields.amp_enabled_flag, fields.pcm_enabled_flag,
         fields.num_short_term_ref_pic_sets);

   /* 编号不存在：写一行原因并返回 VK_ERROR_UNKNOWN（这个命令的 errorcodes 里没有
    * VK_ERROR_INITIALIZATION_FAILED）。 */
   got = h265_get(params, false, true, false, 0u, 5u, 0u, 0u, NULL);
   CHECK(got.result == VK_ERROR_UNKNOWN,
         "a missing SPS id returns %d, expected VK_ERROR_UNKNOWN",
         (int)got.result);

   panvk_DestroyVideoSessionParametersKHR(test_device, params, NULL);
   panvk_DestroyVideoSessionKHR(test_device, session, NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 16：超过 256 字节的合法 SPS                                      */
/* ------------------------------------------------------------------ */

/*
 * 大 VUI/HRD 的合法 SPS 超过 256 字节：运行时的内部缓冲按需加长，第一遍报出的就是真实
 * 长度（不以 256 字节为上限），第二遍写出的字节数与它一致、内容与运行时的编码器直接写
 * 的逐字节相同。SPS 用 FFmpeg 的一组，VUI 打开 nal 与 vcl 两份 HRD：cpb_cnt_minus1 取
 * 语法的上限 31，bit_rate 与 cpb_size 取 65534（ue(v) 的码字 31 位，编码器按 32 位缓冲
 * 写不出更长的码字），单份 HRD 约 252 字节，两份加 VUI 与 SPS 的其余字段共 544 字节。
 * 核两条：查长度报的字节数大于 256 且等于运行时直接写的字节数；第二遍写出的内容逐字节
 * 相同、尾字节是 rbsp_trailing、容量之外不动。
 */
static void
test_get_encoded_long_sps(void)
{
   struct h264_units units;
   StdVideoH264SequenceParameterSet sps_ptrs[1];
   VkVideoEncodeH264SessionParametersAddInfoKHR add;
   VkVideoSessionKHR session = VK_NULL_HANDLE;
   VkVideoSessionParametersKHR params = VK_NULL_HANDLE;
   uint8_t data[1024];
   uint8_t ref[1024];
   size_t sps_only, ref_size = 0;
   struct get_result got;
   VkResult result;
   uint32_t i;

   env_init();
   result = session_create(PANVK_VIDEO_ENC_CODEC_H264,
                           STD_VIDEO_H264_PROFILE_IDC_HIGH, 1920u, 1080u,
                           &session);
   CHECK(result == VK_SUCCESS, "H.264 session: create returns %d", (int)result);
   if (result != VK_SUCCESS) {
      env_fini();
      return;
   }

   h264_units_ffmpeg(&units, 1920u, 1080u, STD_VIDEO_H264_PROFILE_IDC_HIGH, 0,
                     0u);
   units.vui.flags.nal_hrd_parameters_present_flag = 1u;
   units.vui.flags.vcl_hrd_parameters_present_flag = 1u;
   units.vui.pHrdParameters = &units.vui_hrd;
   units.vui_hrd.cpb_cnt_minus1 = 31u;
   for (i = 0u; i < STD_VIDEO_H264_CPB_CNT_LIST_SIZE; i++) {
      units.vui_hrd.bit_rate_value_minus1[i] = 65534u;
      units.vui_hrd.cpb_size_value_minus1[i] = 65534u;
      units.vui_hrd.cbr_flag[i] = 1u;
   }
   units.vui_hrd.initial_cpb_removal_delay_length_minus1 = 23u;
   units.vui_hrd.cpb_removal_delay_length_minus1 = 23u;
   units.vui_hrd.dpb_output_delay_length_minus1 = 23u;
   units.vui_hrd.time_offset_length = 23u;

   /* 参照：运行时的编码器直接写一份大缓冲，长度与字节都从这里取。 */
   vk_video_encode_h264_sps(&units.sps, sizeof(ref), &ref_size, ref);
   CHECK(ref_size > 256u,
         "the reference SPS is %zu bytes, the case needs more than 256",
         ref_size);

   sps_ptrs[0] = units.sps;
   memset(&add, 0, sizeof(add));
   add.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR;
   add.stdSPSCount = 1u;
   add.pStdSPSs = sps_ptrs;

   result = h264_params_create(session, VK_NULL_HANDLE, 1u, 0u, &add, &params);
   CHECK(result == VK_SUCCESS, "params: create returns %d", (int)result);
   if (result != VK_SUCCESS) {
      panvk_DestroyVideoSessionKHR(test_device, session, NULL);
      env_fini();
      return;
   }

   /* 第一遍：只问 SPS 的大小，报出的必须是 545 上下的真实长度。 */
   got = h264_get(params, true, false, 0u, 0u, 0u, NULL);
   CHECK(got.result == VK_SUCCESS, "the size query returns %d", (int)got.result);
   CHECK(got.size == ref_size,
         "the size query reports %zu bytes, the runtime writes %zu",
         got.size, ref_size);
   CHECK(got.size > 256u, "the size query reports %zu bytes, expected more "
         "than 256", got.size);
   sps_only = got.size;

   /* 第二遍：容量恰好等于第一遍的长度，写满、内容与参照逐字节相同，容量之外不动。 */
   memset(data, 0xa5, sizeof(data));
   got = h264_get(params, true, false, 0u, 0u, sps_only, data);
   CHECK(got.result == VK_SUCCESS, "the exact call returns %d", (int)got.result);
   CHECK(got.size == sps_only,
         "the exact call reports %zu bytes, expected %zu", got.size, sps_only);
   CHECK(memcmp(data, ref, ref_size) == 0,
         "the written SPS differs from the runtime's bytes");
   CHECK(all_bytes(data + sps_only, sizeof(data) - sps_only, 0xa5u),
         "the exact call wrote past the encoded size");

   /* 尾字节是 rbsp_trailing 的那一位（单个 1 加补零）：截断的码流不会这么巧。 */
   CHECK((data[sps_only - 1u] & (data[sps_only - 1u] - 1u)) == 0u &&
            data[sps_only - 1u] != 0u,
         "the last byte is 0x%02x, expected a single set bit (rbsp_trailing)",
         (unsigned)data[sps_only - 1u]);

   panvk_DestroyVideoSessionParametersKHR(test_device, params, NULL);
   panvk_DestroyVideoSessionKHR(test_device, session, NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 12：隔行的 H.264 SPS                                            */
/* ------------------------------------------------------------------ */

/* 隔行的 SPS（frame_mbs_only_flag 0）：建立时拒绝并放净对象，更新时拒绝且不改对象。返回
 * 码取 VK_ERROR_INVALID_VIDEO_STD_PARAMETERS_KHR：它在 vkCreateVideoSessionParametersKHR
 * 与 vkUpdateVideoSessionParametersKHR 的 errorcodes 里，表示应用给的参数集不能当模板。 */
static void
test_h264_interlaced(void)
{
   struct h264_units units;
   StdVideoH264SequenceParameterSet sps_ptrs[1];
   VkVideoEncodeH264SessionParametersAddInfoKHR add;
   VkVideoSessionParametersUpdateInfoKHR update;
   VkVideoSessionKHR session = VK_NULL_HANDLE;
   VkVideoSessionParametersKHR params = VK_NULL_HANDLE;
   const StdVideoH264SequenceParameterSet *sps;
   VkResult result;

   env_init();
   result = session_create(PANVK_VIDEO_ENC_CODEC_H264,
                           STD_VIDEO_H264_PROFILE_IDC_HIGH, 1920u, 1080u,
                           &session);
   CHECK(result == VK_SUCCESS, "H.264 session: create returns %d", (int)result);
   if (result != VK_SUCCESS) {
      env_fini();
      return;
   }

   /* 1080 行的隔行 SPS：场高 544 行 = 34 个宏块行，即
    * pic_height_in_map_units_minus1 33。 */
   h264_units_ffmpeg(&units, 1920u, 1080u, STD_VIDEO_H264_PROFILE_IDC_HIGH, 0, 0u);
   units.sps.flags.frame_mbs_only_flag = 0u;
   units.sps.pic_height_in_map_units_minus1 = 33u;
   sps_ptrs[0] = units.sps;
   memset(&add, 0, sizeof(add));
   add.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR;
   add.stdSPSCount = 1u;
   add.pStdSPSs = sps_ptrs;

   /* 建立：拒绝，不生成对象。 */
   result = h264_params_create(session, VK_NULL_HANDLE, 2u, 1u, &add, &params);
   CHECK(result == VK_ERROR_INVALID_VIDEO_STD_PARAMETERS_KHR,
         "an interlaced SPS: create returns %d, expected "
         "VK_ERROR_INVALID_VIDEO_STD_PARAMETERS_KHR", (int)result);
   CHECK(params == VK_NULL_HANDLE,
         "an interlaced SPS still produced a parameters object");

   /* 先建一个帧编码的对象，再更新加一份隔行的 SPS（编号 1）：拒绝，对象里没有它。 */
   units.sps.flags.frame_mbs_only_flag = 1u;
   units.sps.pic_height_in_map_units_minus1 = 67u;
   sps_ptrs[0] = units.sps;
   result = h264_params_create(session, VK_NULL_HANDLE, 2u, 1u, &add, &params);
   CHECK(result == VK_SUCCESS, "the frame-coded params: create returns %d",
         (int)result);
   if (result == VK_SUCCESS) {
      StdVideoH264SequenceParameterSet interlaced = units.sps;

      interlaced.seq_parameter_set_id = 1u;
      interlaced.flags.frame_mbs_only_flag = 0u;
      interlaced.pic_height_in_map_units_minus1 = 33u;
      sps_ptrs[0] = interlaced;
      memset(&add, 0, sizeof(add));
      add.sType =
         VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR;
      add.stdSPSCount = 1u;
      add.pStdSPSs = sps_ptrs;
      memset(&update, 0, sizeof(update));
      update.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_UPDATE_INFO_KHR;
      update.updateSequenceCount = 1u;
      update.pNext = &add;

      result = panvk_UpdateVideoSessionParametersKHR(test_device, params,
                                                     &update);
      CHECK(result == VK_ERROR_INVALID_VIDEO_STD_PARAMETERS_KHR,
            "an interlaced SPS: update returns %d, expected "
            "VK_ERROR_INVALID_VIDEO_STD_PARAMETERS_KHR", (int)result);
      sps = stored_h264_sps(params, 1u);
      CHECK(sps == NULL, "the refused update added the interlaced SPS anyway");
      sps = stored_h264_sps(params, 0u);
      CHECK(sps != NULL && sps->flags.frame_mbs_only_flag == 1u,
            "the refused update changed the SPS in the object");
      panvk_DestroyVideoSessionParametersKHR(test_device, params, NULL);
   }

   panvk_DestroyVideoSessionKHR(test_device, session, NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 13：位图的编号域                                                */
/* ------------------------------------------------------------------ */

/* H.264 PPS 的编号域是 256 位（八个字）：取编号 200，位落第七个字。H.265 PPS 的编号域
 * 是 64 位（两个字）：取编号 40，位落第二个字。核对这两处置位与取回；同一对象里不存在
 * 的编号仍返回 VK_ERROR_UNKNOWN，位图不因同余或邻位而误置。 */
static void
test_bitmap_ids(void)
{
   struct h264_units h264;
   struct h265_units h265;
   StdVideoH264SequenceParameterSet h264_sps_ptrs[1];
   StdVideoH264PictureParameterSet h264_pps_ptrs[1];
   StdVideoH265VideoParameterSet h265_vps_ptrs[1];
   StdVideoH265SequenceParameterSet h265_sps_ptrs[1];
   StdVideoH265PictureParameterSet h265_pps_ptrs[1];
   VkVideoEncodeH264SessionParametersAddInfoKHR h264_add;
   VkVideoEncodeH265SessionParametersAddInfoKHR h265_add;
   VkVideoSessionKHR session = VK_NULL_HANDLE;
   VkVideoSessionParametersKHR params = VK_NULL_HANDLE;
   struct get_result got;
   VkResult result;

   /* H.264：SPS 编号 3、PPS 编号 200。POC 类型 2 与加权预测让两者都改过。 */
   env_init();
   result = session_create(PANVK_VIDEO_ENC_CODEC_H264,
                           STD_VIDEO_H264_PROFILE_IDC_HIGH, 1920u, 1080u,
                           &session);
   CHECK(result == VK_SUCCESS, "H.264 session: create returns %d", (int)result);
   if (result == VK_SUCCESS) {
      h264_units_ffmpeg(&h264, 1920u, 1080u, STD_VIDEO_H264_PROFILE_IDC_HIGH, 0,
                        200u);
      h264.sps.seq_parameter_set_id = 3u;
      h264.sps.max_num_ref_frames = 2u;
      h264.pps.seq_parameter_set_id = 3u;
      h264.pps.flags.weighted_pred_flag = 1u;
      h264_sps_ptrs[0] = h264.sps;
      h264_pps_ptrs[0] = h264.pps;
      memset(&h264_add, 0, sizeof(h264_add));
      h264_add.sType =
         VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR;
      h264_add.stdSPSCount = 1u;
      h264_add.pStdSPSs = h264_sps_ptrs;
      h264_add.stdPPSCount = 1u;
      h264_add.pStdPPSs = h264_pps_ptrs;

      result = h264_params_create(session, VK_NULL_HANDLE, 1u, 1u, &h264_add,
                                  &params);
      CHECK(result == VK_SUCCESS, "H.264 params: create returns %d", (int)result);
      if (result == VK_SUCCESS) {
         CHECK(stored_h264_sps(params, 3u) != NULL,
               "the SPS id 3 is missing from the object");
         CHECK(stored_h264_pps(params, 200u) != NULL,
               "the PPS id 200 is missing from the object");
         got = h264_get(params, true, true, 3u, 200u, 0u, NULL);
         CHECK(got.result == VK_SUCCESS, "the query returns %d", (int)got.result);
         CHECK(got.has_sps == VK_TRUE && got.has_pps == VK_TRUE,
               "the feedback bits for ids 3 and 200 are %u and %u, expected both "
               "true", (unsigned)got.has_sps, (unsigned)got.has_pps);
         CHECK(got.has_overrides == VK_TRUE, "hasOverrides is false");

         got = h264_get(params, true, false, 4u, 0u, 0u, NULL);
         CHECK(got.result == VK_ERROR_UNKNOWN,
               "the SPS id 4 next to the stored id 3 returns %d, expected "
               "VK_ERROR_UNKNOWN", (int)got.result);
         got = h264_get(params, false, true, 0u, 72u, 0u, NULL);
         CHECK(got.result == VK_ERROR_UNKNOWN,
               "the PPS id 72 (the same bit of another word) returns %d, expected "
               "VK_ERROR_UNKNOWN", (int)got.result);
         panvk_DestroyVideoSessionParametersKHR(test_device, params, NULL);
         params = VK_NULL_HANDLE;
      }
      panvk_DestroyVideoSessionKHR(test_device, session, NULL);
   }
   env_fini();

   /* H.265：PPS 编号 40（第二个字的第 8 位）。tile 让 PPS 改过。 */
   env_init();
   result = session_create(PANVK_VIDEO_ENC_CODEC_H265,
                           STD_VIDEO_H265_PROFILE_IDC_MAIN, 1920u, 1080u,
                           &session);
   CHECK(result == VK_SUCCESS, "H.265 session: create returns %d", (int)result);
   if (result == VK_SUCCESS) {
      h265_units_ffmpeg(&h265, 1920u, 1088u, 1920u, 1080u, 0);
      h265.pps.pps_pic_parameter_set_id = 40u;
      h265.pps.flags.tiles_enabled_flag = 1u;
      h265_vps_ptrs[0] = h265.vps;
      h265_sps_ptrs[0] = h265.sps;
      h265_pps_ptrs[0] = h265.pps;
      memset(&h265_add, 0, sizeof(h265_add));
      h265_add.sType =
         VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_SESSION_PARAMETERS_ADD_INFO_KHR;
      h265_add.stdVPSCount = 1u;
      h265_add.pStdVPSs = h265_vps_ptrs;
      h265_add.stdSPSCount = 1u;
      h265_add.pStdSPSs = h265_sps_ptrs;
      h265_add.stdPPSCount = 1u;
      h265_add.pStdPPSs = h265_pps_ptrs;

      result = h265_params_create(session, VK_NULL_HANDLE, 1u, 1u, 1u, &h265_add,
                                  &params);
      CHECK(result == VK_SUCCESS, "H.265 params: create returns %d", (int)result);
      if (result == VK_SUCCESS) {
         CHECK(stored_h265_pps(params, 40u) != NULL,
               "the PPS id 40 is missing from the object");
         got = h265_get(params, true, true, true, 0u, 0u, 40u, 0u, NULL);
         CHECK(got.result == VK_SUCCESS, "the query returns %d", (int)got.result);
         CHECK(got.has_pps == VK_TRUE,
               "hasStdPPSOverrides for id 40 is false");
         CHECK(got.has_overrides == VK_TRUE, "hasOverrides is false");

         got = h265_get(params, false, false, true, 0u, 0u, 8u, 0u, NULL);
         CHECK(got.result == VK_ERROR_UNKNOWN,
               "the PPS id 8 (the first word) returns %d, expected "
               "VK_ERROR_UNKNOWN", (int)got.result);
         panvk_DestroyVideoSessionParametersKHR(test_device, params, NULL);
      }
      panvk_DestroyVideoSessionKHR(test_device, session, NULL);
   }
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 10：规范未定义的枚举取值                                        */
/* ------------------------------------------------------------------ */

/* STD_VIDEO_H264_PROFILE_IDC_INVALID、_LEVEL_IDC_INVALID 与 _POC_TYPE_INVALID 各一份：
 * profile 与 level 不在覆盖表里、POC 类型只认 0 与 1、2，三者都不改，各写一行原因。
 * 先只调覆盖函数核对取值；再经参数对象核对建立时接受、对象里的取值保持原样。取回不在
 * 本用例里做：写码流的函数按 level 枚举取表，未定取值会触发它的断言，未定取值本来也不
 * 该走到那里。 */
static void
test_undefined_enums(void)
{
   struct h264_units units;
   struct panvk_video_enc_ps_override out;
   StdVideoH264SequenceParameterSet sps_ptrs[1];
   VkVideoEncodeH264SessionParametersAddInfoKHR add;
   VkVideoSessionKHR session = VK_NULL_HANDLE;
   VkVideoSessionParametersKHR params = VK_NULL_HANDLE;
   const StdVideoH264SequenceParameterSet *sps;
   VkResult result;

   h264_units_ffmpeg(&units, 1920u, 1080u, STD_VIDEO_H264_PROFILE_IDC_HIGH, 0, 0u);
   units.sps.profile_idc = STD_VIDEO_H264_PROFILE_IDC_INVALID;
   units.sps.level_idc = STD_VIDEO_H264_LEVEL_IDC_INVALID;
   units.sps.pic_order_cnt_type = STD_VIDEO_H264_POC_TYPE_INVALID;
   units.sps.log2_max_pic_order_cnt_lsb_minus4 = 3u;

   memset(&out, 0, sizeof(out));
   panvk_video_enc_override_h264_sps(&units.sps, &out);

   CHECK(units.sps.profile_idc == STD_VIDEO_H264_PROFILE_IDC_INVALID,
         "an undefined profile_idc was changed to %d", (int)units.sps.profile_idc);
   CHECK(units.sps.level_idc == STD_VIDEO_H264_LEVEL_IDC_INVALID,
         "an undefined level_idc was changed to %d", (int)units.sps.level_idc);
   CHECK(units.sps.pic_order_cnt_type == STD_VIDEO_H264_POC_TYPE_INVALID,
         "an undefined pic_order_cnt_type was changed to %d",
         (int)units.sps.pic_order_cnt_type);
   CHECK(units.sps.log2_max_pic_order_cnt_lsb_minus4 == 3u,
         "log2_max_pic_order_cnt_lsb_minus4 was changed to %u",
         (unsigned)units.sps.log2_max_pic_order_cnt_lsb_minus4);
   CHECK(out.unsupported_field != NULL &&
            strcmp(out.unsupported_field, "pic_order_cnt_type") == 0,
         "the undefined pic_order_cnt_type was not reported (field %s)",
         out.unsupported_field != NULL ? out.unsupported_field : "(null)");
   CHECK(out.unsupported_value == (int64_t)STD_VIDEO_H264_POC_TYPE_INVALID,
         "the reported value is %" PRId64, out.unsupported_value);
   /* 其余五项照旧覆盖：未定取值只挡它自己那一项。 */
   CHECK(units.sps.max_num_ref_frames == 1u &&
            units.sps.flags.frame_mbs_only_flag == 1u,
         "the other overrides did not run");

   /* 同一份 SPS 经参数对象：建立接受（未定取值不改，只写原因行），对象里的取值保持
    * 原样。会话的 profile 是 High，与 SPS 里的未定 profile_idc 无关。 */
   env_init();
   result = session_create(PANVK_VIDEO_ENC_CODEC_H264,
                           STD_VIDEO_H264_PROFILE_IDC_HIGH, 1920u, 1080u,
                           &session);
   CHECK(result == VK_SUCCESS, "H.264 session: create returns %d", (int)result);
   if (result == VK_SUCCESS) {
      sps_ptrs[0] = units.sps;
      memset(&add, 0, sizeof(add));
      add.sType =
         VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR;
      add.stdSPSCount = 1u;
      add.pStdSPSs = sps_ptrs;
      result = h264_params_create(session, VK_NULL_HANDLE, 1u, 1u, &add, &params);
      CHECK(result == VK_SUCCESS,
            "params with undefined enums: create returns %d", (int)result);
      if (result == VK_SUCCESS) {
         sps = stored_h264_sps(params, 0u);
         CHECK(sps != NULL, "the SPS with undefined enums is missing");
         if (sps != NULL) {
            CHECK(sps->profile_idc == STD_VIDEO_H264_PROFILE_IDC_INVALID &&
                     sps->level_idc == STD_VIDEO_H264_LEVEL_IDC_INVALID,
                  "the object holds profile %d and level %d, expected both "
                  "undefined", (int)sps->profile_idc, (int)sps->level_idc);
         }
         panvk_DestroyVideoSessionParametersKHR(test_device, params, NULL);
      }
      panvk_DestroyVideoSessionKHR(test_device, session, NULL);
   }
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 15：覆盖位的查询                                                */
/* ------------------------------------------------------------------ */

/* 录制一侧按本帧的参数集编号问参数对象"改过没有"
 * （panvk_video_enc_params_override_bits）：改过的编号回 PARAMETER_SET 一位，未改的、
 * 超出取值域的编号，以及空句柄、编码格式与对象不符、对象是解码参数对象都回 0，且不写
 * 原因（查询不是拒绝，拒绝的原因由录制一侧写）。 */
static void
test_override_bits_query(void)
{
   struct h264_units units;
   StdVideoH264SequenceParameterSet sps_ptrs[1];
   StdVideoH264PictureParameterSet pps_ptrs[1];
   VkVideoEncodeH264SessionParametersAddInfoKHR add;
   VkVideoSessionKHR session = VK_NULL_HANDLE;
   VkVideoSessionParametersKHR params = VK_NULL_HANDLE;
   const struct vk_video_session_parameters *vk_params;
   VkResult result;

   CHECK(panvk_video_enc_params_override_bits(
            NULL, (uint32_t)PANVK_VIDEO_ENC_CODEC_H264, 0u, 0u, 0u) == 0u,
         "a null object reports an overridden parameter set");

   /* 对象是解码参数对象：op 是解码操作，查询在 default 分支返回 0。这一份没有走
    * vkCreateVideoSessionParametersKHR：编码单测的测试设备没有解码会话
    * （panvk_video_session_test_device_create 的 device.video 为 NULL），无法创建真的解码
    * 参数对象；查询在回 0 之前只读 op 一项，因此用运行时的结构本身。 */
   {
      struct vk_video_session_parameters dec;

      memset(&dec, 0, sizeof(dec));
      dec.op = VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR;
      CHECK(panvk_video_enc_params_override_bits(
               &dec, (uint32_t)PANVK_VIDEO_ENC_CODEC_H264, 0u, 0u, 0u) == 0u,
            "a decode parameters object reports an overridden parameter set");
      dec.op = VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR;
      CHECK(panvk_video_enc_params_override_bits(
               &dec, (uint32_t)PANVK_VIDEO_ENC_CODEC_H265, 0u, 0u, 0u) == 0u,
            "a decode parameters object reports an overridden parameter set for "
            "H.265");
   }

   /* FFmpeg 的缺省参数集：SPS 0 被覆盖改过（max_num_ref_frames 2 -> 1、POC 类型 2 -> 0）。
    * 两个参考列表的缺省数量 FFmpeg 给 0（已是库的取值），这里给 1（应用可以给的合法
    * 取值，编码库的外部参数集入口只收 0），PPS 0 因此也被改过，下面核"只看 PPS"的一路。 */
   h264_units_ffmpeg(&units, 1920u, 1080u, STD_VIDEO_H264_PROFILE_IDC_HIGH, 0, 0u);
   units.pps.num_ref_idx_l0_default_active_minus1 = 1u;
   units.pps.num_ref_idx_l1_default_active_minus1 = 1u;

   env_init();
   result = session_create(PANVK_VIDEO_ENC_CODEC_H264,
                           STD_VIDEO_H264_PROFILE_IDC_HIGH, 1920u, 1080u,
                           &session);
   CHECK(result == VK_SUCCESS, "H.264 session: create returns %d", (int)result);
   if (result != VK_SUCCESS) {
      env_fini();
      return;
   }

   sps_ptrs[0] = units.sps;
   pps_ptrs[0] = units.pps;
   memset(&add, 0, sizeof(add));
   add.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR;
   add.stdSPSCount = 1u;
   add.pStdSPSs = sps_ptrs;
   add.stdPPSCount = 1u;
   add.pStdPPSs = pps_ptrs;

   result = h264_params_create(session, VK_NULL_HANDLE, 1u, 1u, &add, &params);
   CHECK(result == VK_SUCCESS, "H.264 params: create returns %d", (int)result);
   if (result == VK_SUCCESS) {
      vk_params = params_of(params);

      CHECK(panvk_video_enc_params_override_bits(
               vk_params, (uint32_t)PANVK_VIDEO_ENC_CODEC_H264, 0u, 0u, 0u) ==
               PANVK_VIDEO_ENC_CMD_OVERRIDE_PARAMETER_SET,
            "the overridden SPS 0 and PPS 0 give bits 0x%x",
            panvk_video_enc_params_override_bits(
               vk_params, (uint32_t)PANVK_VIDEO_ENC_CODEC_H264, 0u, 0u, 0u));
      /* 只看 PPS：SPS 的编号取对象里没有的 5，PPS 0 改过仍置位。 */
      CHECK(panvk_video_enc_params_override_bits(
               vk_params, (uint32_t)PANVK_VIDEO_ENC_CODEC_H264, 0u, 5u, 0u) ==
               PANVK_VIDEO_ENC_CMD_OVERRIDE_PARAMETER_SET,
            "an overridden PPS 0 alone does not set the bit");
      /* 两个编号都不在对象里：返回 0。 */
      CHECK(panvk_video_enc_params_override_bits(
               vk_params, (uint32_t)PANVK_VIDEO_ENC_CODEC_H264, 0u, 5u, 7u) ==
               0u,
            "a missing SPS 5 and PPS 7 set the bit");
      /* 超出取值域（SPS 0～31、PPS 0～255）：返回 0。 */
      CHECK(panvk_video_enc_params_override_bits(
               vk_params, (uint32_t)PANVK_VIDEO_ENC_CODEC_H264, 0u, 32u, 256u) ==
               0u,
            "out-of-range ids set the bit");
      /* 编码格式与对象不符：返回 0。 */
      CHECK(panvk_video_enc_params_override_bits(
               vk_params, (uint32_t)PANVK_VIDEO_ENC_CODEC_H265, 0u, 0u, 0u) ==
               0u,
            "an H.264 object reports bits for the H.265 codec");
      /* H.264 不看 vps_id：给一个别的值不改答案。 */
      CHECK(panvk_video_enc_params_override_bits(
               vk_params, (uint32_t)PANVK_VIDEO_ENC_CODEC_H264, 9u, 0u, 0u) ==
               PANVK_VIDEO_ENC_CMD_OVERRIDE_PARAMETER_SET,
            "H.264 looks at vps_id");

      panvk_DestroyVideoSessionParametersKHR(test_device, params, NULL);
   }

   panvk_DestroyVideoSessionKHR(test_device, session, NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 11：videoMaintenance2 的禁止覆盖项                               */
/* ------------------------------------------------------------------ */

/* 规范在 videoMaintenance2 打开时禁止覆盖的字段（H.264 的 profile_idc、level_idc、
 * chroma_format_idc、vui_parameters_present_flag 与 VUI 的各项；H.265 的
 * profile_tier_level 各项、chroma_format_idc 与 VUI 各项）在覆盖前后逐项相同：两张
 * 覆盖表里没有这类字段。这里把每一项都填成与应用无关的取值，覆盖后逐项比对。 */
static void
test_maintenance2(void)
{
   struct h264_units h264;
   struct h264_units h264_before;
   struct h265_units h265;
   struct h265_units h265_before;
   struct panvk_video_enc_ps_override out;

   /* H.264：VUI 的十二项全部打开并给出取值。 */
   h264_units_ffmpeg(&h264, 1920u, 1080u, STD_VIDEO_H264_PROFILE_IDC_HIGH, 1, 0u);
   h264.vui.flags.aspect_ratio_info_present_flag = 1u;
   h264.vui.aspect_ratio_idc = STD_VIDEO_H264_ASPECT_RATIO_IDC_EXTENDED_SAR;
   h264.vui.sar_width = 1u;
   h264.vui.sar_height = 1u;
   h264.vui.flags.overscan_info_present_flag = 1u;
   h264.vui.flags.overscan_appropriate_flag = 1u;
   h264.vui.flags.video_signal_type_present_flag = 1u;
   h264.vui.video_format = 5u;
   h264.vui.flags.video_full_range_flag = 1u;
   h264.vui.flags.color_description_present_flag = 1u;
   h264.vui.colour_primaries = 1u;
   h264.vui.transfer_characteristics = 1u;
   h264.vui.matrix_coefficients = 1u;
   h264.vui.flags.chroma_loc_info_present_flag = 1u;
   h264.vui.chroma_sample_loc_type_top_field = 0u;
   h264.vui.chroma_sample_loc_type_bottom_field = 0u;
   h264.vui.flags.timing_info_present_flag = 1u;
   h264.vui.num_units_in_tick = 1u;
   h264.vui.time_scale = 60u;
   h264.vui.flags.fixed_frame_rate_flag = 1u;
   h264.vui.flags.bitstream_restriction_flag = 1u;
   h264.vui.max_num_reorder_frames = 1u;
   h264.vui.max_dec_frame_buffering = 2u;
   h264_before = h264;

   memset(&out, 0, sizeof(out));
   panvk_video_enc_override_h264_sps(&h264.sps, &out);
   CHECK(h264.sps.profile_idc == h264_before.sps.profile_idc,
         "profile_idc changed from %d to %d", (int)h264_before.sps.profile_idc,
         (int)h264.sps.profile_idc);
   CHECK(h264.sps.level_idc == h264_before.sps.level_idc,
         "level_idc changed from %d to %d", (int)h264_before.sps.level_idc,
         (int)h264.sps.level_idc);
   CHECK(h264.sps.chroma_format_idc == h264_before.sps.chroma_format_idc,
         "chroma_format_idc changed from %d to %d",
         (int)h264_before.sps.chroma_format_idc, (int)h264.sps.chroma_format_idc);
   CHECK(h264.sps.flags.vui_parameters_present_flag == 1u &&
            h264.sps.pSequenceParameterSetVui == &h264.vui,
         "vui_parameters_present_flag changed");
   CHECK(memcmp(&h264.vui, &h264_before.vui, sizeof(h264.vui)) == 0,
         "a VUI field changed");

   /* H.265：profile_tier_level 各项与 VUI 各项。 */
   h265_units_ffmpeg(&h265, 1918u, 1078u, 1918u, 1078u, 1);
   h265.sps_vui.flags.aspect_ratio_info_present_flag = 1u;
   h265.sps_vui.aspect_ratio_idc = STD_VIDEO_H265_ASPECT_RATIO_IDC_EXTENDED_SAR;
   h265.sps_vui.sar_width = 1u;
   h265.sps_vui.sar_height = 1u;
   h265.sps_vui.flags.overscan_info_present_flag = 1u;
   h265.sps_vui.flags.overscan_appropriate_flag = 1u;
   h265.sps_vui.flags.video_signal_type_present_flag = 1u;
   h265.sps_vui.video_format = 5u;
   h265.sps_vui.flags.video_full_range_flag = 1u;
   h265.sps_vui.flags.colour_description_present_flag = 1u;
   h265.sps_vui.colour_primaries = 1u;
   h265.sps_vui.transfer_characteristics = 1u;
   h265.sps_vui.matrix_coeffs = 1u;
   h265.sps_vui.flags.chroma_loc_info_present_flag = 1u;
   h265.sps_vui.chroma_sample_loc_type_top_field = 0u;
   h265.sps_vui.chroma_sample_loc_type_bottom_field = 0u;
   h265.sps_vui.flags.neutral_chroma_indication_flag = 1u;
   h265.sps_vui.flags.field_seq_flag = 0u;
   h265.sps_vui.flags.frame_field_info_present_flag = 1u;
   h265.sps_vui.flags.default_display_window_flag = 1u;
   h265.sps_vui.def_disp_win_left_offset = 0u;
   h265.sps_vui.def_disp_win_right_offset = 1u;
   h265.sps_vui.def_disp_win_top_offset = 0u;
   h265.sps_vui.def_disp_win_bottom_offset = 1u;
   h265.sps_vui.flags.vui_timing_info_present_flag = 1u;
   h265.sps_vui.vui_num_units_in_tick = 1u;
   h265.sps_vui.vui_time_scale = 30u;
   h265.sps_vui.flags.vui_poc_proportional_to_timing_flag = 1u;
   h265.sps_vui.vui_num_ticks_poc_diff_one_minus1 = 0u;
   h265.sps_vui.flags.vui_hrd_parameters_present_flag = 0u;
   h265.sps_vui.flags.bitstream_restriction_flag = 1u;
   h265.sps_ptl.flags.general_tier_flag = 1u;
   h265.sps_ptl.general_level_idc = STD_VIDEO_H265_LEVEL_IDC_6_0;
   h265_before = h265;

   memset(&out, 0, sizeof(out));
   panvk_video_enc_override_h265_sps(&h265.sps, &out);
   CHECK(h265.sps.chroma_format_idc == h265_before.sps.chroma_format_idc,
         "chroma_format_idc changed from %d to %d",
         (int)h265_before.sps.chroma_format_idc, (int)h265.sps.chroma_format_idc);
   CHECK(h265.sps.flags.vui_parameters_present_flag == 1u &&
            h265.sps.pSequenceParameterSetVui == &h265.sps_vui,
         "vui_parameters_present_flag changed");
   CHECK(memcmp(&h265.sps_vui, &h265_before.sps_vui, sizeof(h265.sps_vui)) == 0,
         "an H.265 SPS VUI field changed");
   CHECK(h265.sps.pProfileTierLevel != NULL &&
            h265.sps.pProfileTierLevel->flags.general_tier_flag ==
               h265_before.sps_ptl.flags.general_tier_flag &&
            h265.sps.pProfileTierLevel->flags.general_progressive_source_flag ==
               h265_before.sps_ptl.flags.general_progressive_source_flag &&
            h265.sps.pProfileTierLevel->flags.general_interlaced_source_flag ==
               h265_before.sps_ptl.flags.general_interlaced_source_flag &&
            h265.sps.pProfileTierLevel->flags.general_frame_only_constraint_flag ==
               h265_before.sps_ptl.flags.general_frame_only_constraint_flag &&
            h265.sps.pProfileTierLevel->general_profile_idc ==
               h265_before.sps_ptl.general_profile_idc &&
            h265.sps.pProfileTierLevel->general_level_idc ==
               h265_before.sps_ptl.general_level_idc,
         "an H.265 profile tier level field changed");

   /* VPS 的 profile_tier_level 同样不动。 */
   memset(&out, 0, sizeof(out));
   panvk_video_enc_override_h265_vps(&h265.vps, &out);
   CHECK(h265.vps.pProfileTierLevel != NULL &&
            h265.vps.pProfileTierLevel->general_level_idc ==
               h265_before.vps_ptl.general_level_idc &&
            h265.vps.pProfileTierLevel->flags.general_tier_flag ==
               h265_before.vps_ptl.flags.general_tier_flag,
         "the H.265 VPS profile tier level changed");
}

/* ------------------------------------------------------------------ */

int
main(void)
{
   test_h264_ffmpeg_poc0();
   test_h264_ffmpeg_poc2();
   test_h264_pps_profiles();
   test_library_values();
   test_h265_ffmpeg();
   test_h265_deblocking();
   test_h265_size_override();
   test_template();
   test_update();
   test_get_encoded_h264();
   test_get_encoded_h265();
   test_get_encoded_long_sps();
   test_h264_interlaced();
   test_bitmap_ids();
   test_override_bits_query();
   test_undefined_enums();
   test_maintenance2();

   if (failures != 0) {
      printf("panvk_video_enc_params: %d check(s) failed\n", failures);
      return 1;
   }
   printf("panvk_video_enc_params: all checks passed\n");
   return 0;
}


