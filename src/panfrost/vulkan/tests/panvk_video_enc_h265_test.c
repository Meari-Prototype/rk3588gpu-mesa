/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 编码 H.265 的换算与参考核对单测（panvk_video_enc_h265.c）。
 *
 * 设备用离线设备（panvk_offline.h），命令缓冲走驱动原样的分配（视频族的池），换算块
 * 经 panvk_video_enc_translate_alloc 申请、随记录释放；会话与参数对象建在一个最小的
 * 逻辑设备上（与 panvk_video_enc_h264_test 同一写法），覆盖在参数对象建立时已经运行过，
 * 因此换算读到的是覆盖之后的 VPS、SPS 与 PPS。换算、参考核对与参考状态推进都直接调
 * 驱动的实现（panvk_video_enc_h265_translate 与 panvk_video_enc_h265_ops），不经执行
 * 一侧。
 *
 * 入参照两类真实数据：
 *   · FFmpeg 的缺省参数集（libavcodec/hw_base_encode_h265.c 的同一份，单测也用
 *     这一份）：CTB 32、AMP 开、SAO 与 TMVP 关、POC 位宽 8，覆盖之后 CTB 64、AMP 关、
 *     编码宽高按 8 对齐。IDR 加 29 个 P（GOP 30，POC 是显示序号），每帧的 EXT_PS 与
 *     库的 venc_h265_ps_init 的固定十项逐项对照，再经 venc_h265_build_ext 出写表。
 *     与 FFmpeg 的唯一差别是 strong_intra_smoothing_enabled_flag 取 1（FFmpeg
 *      hw_base_encode_h265.c 不设置它、保持 0；单测夹具也取 1）。
 *   · 参考脚本第 6 节的 A～F 六组（H.265 一列）：IDR 与 P 的槽号、POC 逐帧核会话的
 *     两项参考状态。
 *
 * 用例：
 *   1. 就绪位：编译期的编码就绪位把 H.264 与 H.265 两位都置上；建 H.265 会话时装上本
 *      文件的换算与接点表。
 *   2. FFmpeg 的 30 帧：EXT_PS 逐项（应用值取覆盖之后的 SPS/PPS，固定十项与编码宽高
 *      取 venc_h265_ps_init 的结果）、头的四项、build 不拒绝。
 *   3. 尺寸三组 1920×1080、1366×768、1918×1078：覆盖之后的 CodedWidth/CodedHeight 与
 *      库按 8 对齐的结果相同，裁剪窗与脚本第 5 节相同。
 *   4. 参考核对六组 A～F 逐帧的结论（ok / reject），拒绝时整份 refs 不变、拒绝落在
 *      哪一帧的哪个字段。
 *   5. 拒绝：SPS 宽高与 codedExtent 不符、未定的 pic_type、非 IDR 的 I、B、IDR 而
 *      IrapPicFlag 为 0、IDR 而 is_reference 为 0、P 帧没有参考、参考不在状态里
 *      （槽号 / POC 两处）、RefPicList0[0] 与参考槽不同、绑定的参数对象是 H.264 的
 *      编码参数（按 H.265 读它会读错 union 的另一支）。
 *   6. 写表缓冲的复用：同一块 16 KB 的 priv 留上残渣、不清零再写一帧，与清零的另一块
 *      写同一帧逐字节相同（库的写表入口自己整块清零）。
 *   7. 结果判定（panvk_video_enc_h265.c 的 finish 接点）：开发板读数判定 1 与 233 字节
 *      通过（bytes、qp_blocks、frame_bits、qp_sum 逐项），另两条各自回 1（LENGTH_MAX
 *      与 OVERFLOW，判据取库的短名与字段）。
 *   8. POC 位宽的录制期拒绝：SPS 的 log2_max_pic_order_cnt_lsb_minus4 给 13 时录制即
 *      拒（库的 REJ_LOG2 作为最后的处理），给 12 时通过且写表不拒。
 *   9. EXT_PS 的 profile 取会话的：SPS 的 general_profile_idc 为 Main、0（开发板实测）
 *      或没有 profile_tier_level 时 Profile 都是 1 且写表不拒；为 Main 10 时录制即拒。
 *
 * 只输出文本，不建窗口，不碰开发板。
 */
// 文档：VID-VKV-ENC

#define PANVK_VIDEO_DEVICE_IMPL 1

#include "genxml/gen_macros.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 编码库：换算要填的外部参数集、写表与结果判定，与直接调库作对照。 */
#include "venc_h265.h"
#include "venc_wtab.h"

#include "panvk_cmd_pool.h"
#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_offline.h"
#include "panvk_video.h"
#include "panvk_video_cmd.h"
#include "panvk_video_enc.h"
#include "panvk_video_enc_rules.h"

#include "vk_command_buffer.h"
#include "vk_command_pool.h"
#include "vk_common_entrypoints.h"
#include "vk_device.h"
#include "vk_object.h"
#include "vk_util.h"
#include "vk_video.h"

static struct panvk_offline *offline;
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

/* ------------------------------------------------------------------ */
/* 离线设备与视频命令缓冲                                              */
/* ------------------------------------------------------------------ */

static VkResult VKAPI_CALL
fake_next_BeginCommandBuffer(VkCommandBuffer commandBuffer,
                             const VkCommandBufferBeginInfo *pBeginInfo)
{
   (void)commandBuffer;
   (void)pBeginInfo;
   return VK_SUCCESS;
}

static VkResult VKAPI_CALL
fake_next_EndCommandBuffer(VkCommandBuffer commandBuffer)
{
   (void)commandBuffer;
   return VK_SUCCESS;
}

static void
fake_3d_reset(struct vk_command_buffer *command_buffer,
              VkCommandBufferResetFlags flags)
{
   (void)command_buffer;
   (void)flags;
}

static const struct vk_command_buffer_ops fake_3d_ops = {
   .reset = fake_3d_reset,
};

static VkDevice
device_handle(void)
{
   return panvk_device_to_handle(&offline->dev);
}

/* 装层到视频解码族：视频族的池分出的命令缓冲带视频的一份 ops，换算块经它申请。 */
static void
env_init(void)
{
   char err[256];
   const float priority = 1.0f;
   const VkDeviceQueueCreateInfo queue_info = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = (uint32_t)PANVK_QUEUE_FAMILY_VIDEO_DECODE,
      .queueCount = 1,
      .pQueuePriorities = &priority,
   };
   const VkDeviceCreateInfo create_info = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &queue_info,
   };

   if (!panvk_per_arch(offline_init)(offline, PANVK_OFFLINE_BOARD_GPU_ID,
                                     PANVK_OFFLINE_BOARD_GPU_VARIANT,
                                     PANVK_OFFLINE_BOARD_SHADER_PRESENT, err,
                                     sizeof(err))) {
      printf("FAIL: offline_init: %s\n", err);
      failures++;
      return;
   }

   offline->dev.vk.command_buffer_ops = &fake_3d_ops;
   offline->dev.vk.dispatch_table.AllocateCommandBuffers =
      vk_common_AllocateCommandBuffers;
   offline->dev.vk.dispatch_table.FreeCommandBuffers =
      vk_common_FreeCommandBuffers;
   offline->dev.vk.dispatch_table.ResetCommandBuffer =
      vk_common_ResetCommandBuffer;
   offline->dev.vk.dispatch_table.ResetCommandPool =
      vk_common_ResetCommandPool;
   offline->dev.vk.dispatch_table.TrimCommandPool = vk_common_TrimCommandPool;
   offline->dev.vk.dispatch_table.CreateCommandPool = panvk_CreateCommandPool;
   offline->dev.vk.dispatch_table.DestroyCommandPool = panvk_DestroyCommandPool;
   offline->dev.vk.dispatch_table.BeginCommandBuffer =
      fake_next_BeginCommandBuffer;
   offline->dev.vk.dispatch_table.EndCommandBuffer = fake_next_EndCommandBuffer;

   if (panvk_video_layer_install(&offline->dev.vk, &create_info) != VK_SUCCESS) {
      printf("FAIL: the video layer is not installed\n");
      failures++;
   }
}

static struct panvk_cmd_pool *test_pool;

static void
pool_create(void)
{
   const VkCommandPoolCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = (uint32_t)PANVK_QUEUE_FAMILY_VIDEO_DECODE,
   };
   VkCommandPool handle = VK_NULL_HANDLE;
   VkResult result =
      panvk_CreateCommandPool(device_handle(), &info, NULL, &handle);

   CHECK(result == VK_SUCCESS, "create the video pool returns %d", (int)result);
   test_pool = panvk_cmd_pool_from_handle(handle);
}

static VkCommandBuffer
command_buffer_allocate(void)
{
   const VkCommandBufferAllocateInfo info = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = panvk_cmd_pool_to_handle(test_pool),
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   VkCommandBuffer handle = VK_NULL_HANDLE;
   VkResult result = vk_common_AllocateCommandBuffers(device_handle(), &info,
                                                      &handle);

   CHECK(result == VK_SUCCESS, "allocate a command buffer returns %d",
         (int)result);
   return handle;
}

/* ------------------------------------------------------------------ */
/* 参数集：FFmpeg 的缺省填法（单测的同一份）                       */
/* ------------------------------------------------------------------ */

/* 一份 VPS、SPS、PPS 与它们的嵌套结构。宽高按应用声明的编码尺寸给（不按 32 对齐给
 * surface），覆盖会把宽高按 8 对齐并把补的像素加进右与下的裁剪窗。 */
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

/* 按 FFmpeg 的 hw_base_encode_h265.c 填一份 VPS、SPS 与 PPS：CTB 32、AMP 开、
 * SAO/TMVP 关、POC 位宽 8、变换层次深度 3、PPS 的 CABAC 初始化与 CU 级 QP 开。
 * 与 FFmpeg 的唯一差别是 strong_intra_smoothing_enabled_flag（见下面的赋值）：本夹具
 * 与单测的同一份夹具一致（FFmpeg 的缺省 + strong_intra_smoothing 1）。 */
static void
h265_units_ffmpeg(struct h265_units *units, uint32_t width, uint32_t height)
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
   units->vps_dpb.max_dec_pic_buffering_minus1[0] = 1u;
   units->vps_dpb.max_num_reorder_pics[0] = 0u;
   units->vps.pDecPicBufMgr = &units->vps_dpb;
   units->vps.pProfileTierLevel = &units->vps_ptl;

   units->sps_ptl = units->vps_ptl;
   units->sps.flags.sps_temporal_id_nesting_flag = 1u;
   units->sps.chroma_format_idc = STD_VIDEO_H265_CHROMA_FORMAT_IDC_420;
   units->sps.pic_width_in_luma_samples = width;
   units->sps.pic_height_in_luma_samples = height;
   units->sps.sps_video_parameter_set_id = 0u;
   units->sps.sps_max_sub_layers_minus1 = 0u;
   units->sps.sps_seq_parameter_set_id = 0u;
   units->sps.log2_max_pic_order_cnt_lsb_minus4 = 8u;
   units->sps.log2_min_luma_coding_block_size_minus3 = 0u;
   units->sps.log2_diff_max_min_luma_coding_block_size = 2u;
   units->sps.log2_min_luma_transform_block_size_minus2 = 0u;
   units->sps.log2_diff_max_min_luma_transform_block_size = 3u;
   units->sps.max_transform_hierarchy_depth_inter = 3u;
   units->sps.max_transform_hierarchy_depth_intra = 3u;
   units->sps.flags.amp_enabled_flag = 1u;
   units->sps.flags.sample_adaptive_offset_enabled_flag = 0u;
   units->sps.flags.sps_temporal_mvp_enabled_flag = 0u;
   /* 单测同一份（FFmpeg 的缺省 + strong_intra_smoothing 1）：FFmpeg 的
    * hw_base_encode_h265.c 不设置这一位，夹具取 1 与单测保持一致（覆盖不改它，
    * 值原样进 EXT_PS.StrongIntraSmoothing）。 */
   units->sps.flags.strong_intra_smoothing_enabled_flag = 1u;
   units->sps.num_short_term_ref_pic_sets = 0u;
   units->sps.flags.vui_parameters_present_flag = 1u;
   units->sps_dpb.max_dec_pic_buffering_minus1[0] = 1u;
   units->sps_dpb.max_num_reorder_pics[0] = 0u;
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

/* ------------------------------------------------------------------ */
/* 参数对象、会话与一条命令缓冲的录制                                  */
/* ------------------------------------------------------------------ */

/* 一份会话参数对象与它所在的最小逻辑设备、会话。 */
struct test_objects {
   VkDevice device;
   VkVideoSessionKHR session;
   VkVideoSessionParametersKHR params;
};

static VkVideoSessionKHR
session_create(VkDevice device, uint32_t width, uint32_t height)
{
   struct panvk_video_enc_caps caps;
   VkVideoProfileInfoKHR profile;
   VkVideoEncodeH265ProfileInfoKHR h265;
   VkExtensionProperties header;
   VkVideoSessionCreateInfoKHR info;
   VkVideoSessionKHR session = VK_NULL_HANDLE;
   VkResult result;

   panvk_video_enc_caps_get(PANVK_VIDEO_ENC_CODEC_H265, &caps);

   memset(&profile, 0, sizeof(profile));
   profile.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
   profile.videoCodecOperation = VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR;
   profile.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
   profile.lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
   profile.chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;

   memset(&h265, 0, sizeof(h265));
   h265.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_PROFILE_INFO_KHR;
   h265.stdProfileIdc = STD_VIDEO_H265_PROFILE_IDC_MAIN;
   profile.pNext = &h265;

   memset(&header, 0, sizeof(header));
   snprintf(header.extensionName, sizeof(header.extensionName), "%s",
            caps.std_header_version_name);
   header.specVersion = caps.std_header_version;

   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_CREATE_INFO_KHR;
   info.pVideoProfile = &profile;
   info.pictureFormat = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
   info.referencePictureFormat = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
   info.maxCodedExtent = (VkExtent2D){ width, height };
   info.maxDpbSlots = caps.max_dpb_slots;
   info.maxActiveReferencePictures = caps.max_active_reference_pictures;
   info.pStdHeaderVersion = &header;

   result = panvk_CreateVideoSessionKHR(device, &info, NULL, &session);
   CHECK(result == VK_SUCCESS, "create the H.265 session returns %d",
         (int)result);
   return session;
}

/* 按给定的 VPS、SPS 与 PPS 建一份参数对象（覆盖在这里已运行过一次）。 */
static VkVideoSessionParametersKHR
params_object_create(VkDevice device, VkVideoSessionKHR session,
                     const struct h265_units *units)
{
   VkVideoEncodeH265SessionParametersAddInfoKHR add;
   VkVideoEncodeH265SessionParametersCreateInfoKHR create;
   VkVideoSessionParametersCreateInfoKHR info;
   VkVideoSessionParametersKHR handle = VK_NULL_HANDLE;
   VkResult result;

   memset(&add, 0, sizeof(add));
   add.sType =
      VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_SESSION_PARAMETERS_ADD_INFO_KHR;
   add.stdVPSCount = 1u;
   add.pStdVPSs = &units->vps;
   add.stdSPSCount = 1u;
   add.pStdSPSs = &units->sps;
   add.stdPPSCount = 1u;
   add.pStdPPSs = &units->pps;

   memset(&create, 0, sizeof(create));
   create.sType =
      VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_SESSION_PARAMETERS_CREATE_INFO_KHR;
   create.maxStdVPSCount = 1u;
   create.maxStdSPSCount = 1u;
   create.maxStdPPSCount = 1u;
   create.pParametersAddInfo = &add;

   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_CREATE_INFO_KHR;
   info.videoSession = session;
   info.pNext = &create;

   result = panvk_CreateVideoSessionParametersKHR(device, &info, NULL, &handle);
   CHECK(result == VK_SUCCESS, "create the parameters object returns %d",
         (int)result);
   return handle;
}

/* 一份 H.264 编码的会话与参数对象（参数集留空：本用例只核 H.265 的换算按 op 拒绝它，
 * 不读它的 SPS 与 PPS）。同址的 union 让按 H.265 读它会读成另一支的字段，这正是换算
 * 必须自己拒绝的理由。 */
static bool
h264_objects_create(VkDevice device, VkVideoSessionKHR *session_out,
                    VkVideoSessionParametersKHR *params_out)
{
   struct panvk_video_enc_caps caps;
   VkVideoProfileInfoKHR profile;
   VkVideoEncodeH264ProfileInfoKHR h264;
   VkExtensionProperties header;
   VkVideoSessionCreateInfoKHR info;
   VkVideoEncodeH264SessionParametersCreateInfoKHR create;
   VkVideoSessionParametersCreateInfoKHR params_info;
   VkVideoSessionKHR session = VK_NULL_HANDLE;
   VkVideoSessionParametersKHR params = VK_NULL_HANDLE;
   VkResult result;

   panvk_video_enc_caps_get(PANVK_VIDEO_ENC_CODEC_H264, &caps);

   memset(&profile, 0, sizeof(profile));
   profile.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
   profile.videoCodecOperation = VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR;
   profile.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
   profile.lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
   profile.chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;

   memset(&h264, 0, sizeof(h264));
   h264.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_PROFILE_INFO_KHR;
   h264.stdProfileIdc = STD_VIDEO_H264_PROFILE_IDC_BASELINE;
   profile.pNext = &h264;

   memset(&header, 0, sizeof(header));
   snprintf(header.extensionName, sizeof(header.extensionName), "%s",
            caps.std_header_version_name);
   header.specVersion = caps.std_header_version;

   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_CREATE_INFO_KHR;
   info.pVideoProfile = &profile;
   info.pictureFormat = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
   info.referencePictureFormat = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
   info.maxCodedExtent = (VkExtent2D){ 176u, 144u };
   info.maxDpbSlots = caps.max_dpb_slots;
   info.maxActiveReferencePictures = caps.max_active_reference_pictures;
   info.pStdHeaderVersion = &header;

   result = panvk_CreateVideoSessionKHR(device, &info, NULL, &session);
   CHECK(result == VK_SUCCESS, "create the H.264 session returns %d",
         (int)result);
   if (session == VK_NULL_HANDLE)
      return false;

   memset(&create, 0, sizeof(create));
   create.sType =
      VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_CREATE_INFO_KHR;
   create.maxStdSPSCount = 1u;
   create.maxStdPPSCount = 1u;

   memset(&params_info, 0, sizeof(params_info));
   params_info.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_CREATE_INFO_KHR;
   params_info.videoSession = session;
   params_info.pNext = &create;

   result = panvk_CreateVideoSessionParametersKHR(device, &params_info, NULL,
                                                  &params);
   CHECK(result == VK_SUCCESS, "create the H.264 parameters object returns %d",
         (int)result);
   if (params == VK_NULL_HANDLE) {
      panvk_DestroyVideoSessionKHR(device, session, NULL);
      return false;
   }

   *session_out = session;
   *params_out = params;
   return true;
}

static void
objects_create(struct test_objects *objects, uint32_t width, uint32_t height,
               const struct h265_units *units)
{
   memset(objects, 0, sizeof(*objects));
   objects->device = panvk_video_session_test_device_create();
   CHECK(objects->device != VK_NULL_HANDLE,
         "the encode test device was not created");
   if (objects->device == VK_NULL_HANDLE)
      return;
   objects->session = session_create(objects->device, width, height);
   if (objects->session == VK_NULL_HANDLE)
      return;
   objects->params = params_object_create(objects->device, objects->session,
                                          units);
}

static void
objects_destroy(struct test_objects *objects)
{
   if (objects->params != VK_NULL_HANDLE)
      panvk_DestroyVideoSessionParametersKHR(objects->device, objects->params,
                                             NULL);
   if (objects->session != VK_NULL_HANDLE)
      panvk_DestroyVideoSessionKHR(objects->device, objects->session, NULL);
   if (objects->device != VK_NULL_HANDLE)
      panvk_video_session_test_device_destroy(objects->device);
   memset(objects, 0, sizeof(*objects));
}

/* 一套 H.265 一帧的入参（照 FFmpeg vulkan_encode_h265.c 的每帧填法：一帧一片，
 * picture info 的 IrapPicFlag 与 is_reference 按帧，片段头的两个 QP 偏移为 0）。
 * setup 与参考槽的参考信息分成两份：setup_info 是本帧自己的 POC，ref_info 是参考槽
 * 的（两者在 P 帧上不同）。 */
struct test_frame {
   VkVideoPictureResourceInfoKHR src;
   VkVideoPictureResourceInfoKHR dpb;
   StdVideoEncodeH265ReferenceInfo setup_info;
   StdVideoEncodeH265ReferenceInfo ref_info;
   VkVideoEncodeH265DpbSlotInfoKHR setup_dpb;
   VkVideoEncodeH265DpbSlotInfoKHR ref_dpb;
   VkVideoReferenceSlotInfoKHR setup;
   VkVideoReferenceSlotInfoKHR ref;
   VkVideoReferenceSlotInfoKHR refs[1];
   StdVideoEncodeH265ReferenceListsInfo ref_lists;
   StdVideoEncodeH265PictureInfo picture;
   StdVideoEncodeH265SliceSegmentHeader slice;
   VkVideoEncodeH265NaluSliceSegmentInfoKHR slice_entry;
   VkVideoEncodeH265PictureInfoKHR picture_info;
   VkVideoEncodeInfoKHR info;
};

/* 两个参考槽的图像（层 1 是 DPB），输入图像层 0。codedExtent 由用例给。 */
static void
frame_init(struct test_frame *f, uint32_t width, uint32_t height)
{
   memset(f, 0, sizeof(*f));

   f->src = (VkVideoPictureResourceInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR,
      .codedOffset = { 0, 0 },
      .codedExtent = { width, height },
      .baseArrayLayer = 0,
      .imageViewBinding = (VkImageView)(uintptr_t)0x4000,
   };
   f->dpb = (VkVideoPictureResourceInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR,
      .codedOffset = { 0, 0 },
      .codedExtent = { width, height },
      .baseArrayLayer = 1,
      .imageViewBinding = (VkImageView)(uintptr_t)0x4001,
   };

   f->setup_dpb = (VkVideoEncodeH265DpbSlotInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_DPB_SLOT_INFO_KHR,
      .pStdReferenceInfo = &f->setup_info,
   };
   f->ref_dpb = (VkVideoEncodeH265DpbSlotInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_DPB_SLOT_INFO_KHR,
      .pStdReferenceInfo = &f->ref_info,
   };
   f->setup = (VkVideoReferenceSlotInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR,
      .pNext = &f->setup_dpb,
      .slotIndex = 0,
      .pPictureResource = &f->dpb,
   };
   f->ref = (VkVideoReferenceSlotInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR,
      .pNext = &f->ref_dpb,
      .slotIndex = 0,
      .pPictureResource = &f->dpb,
   };

   f->ref_lists = (StdVideoEncodeH265ReferenceListsInfo){
      .num_ref_idx_l0_active_minus1 = 0,
      .num_ref_idx_l1_active_minus1 = 0,
      .RefPicList0 = { 0 },
      .RefPicList1 = { 0 },
   };

   f->picture = (StdVideoEncodeH265PictureInfo){
      .flags = { .is_reference = 1, .IrapPicFlag = 0, .pic_output_flag = 1 },
      .pic_type = STD_VIDEO_H265_PICTURE_TYPE_P,
      .sps_video_parameter_set_id = 0,
      .pps_seq_parameter_set_id = 0,
      .pps_pic_parameter_set_id = 0,
      .PicOrderCntVal = 1,
      .pRefLists = &f->ref_lists,
   };

   f->slice = (StdVideoEncodeH265SliceSegmentHeader){
      .flags = { .collocated_from_l0_flag = 1 },
      .slice_type = STD_VIDEO_H265_SLICE_TYPE_P,
      .slice_segment_address = 0,
      .MaxNumMergeCand = 2,
      .slice_qp_delta = 0,
   };

   f->slice_entry = (VkVideoEncodeH265NaluSliceSegmentInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_NALU_SLICE_SEGMENT_INFO_KHR,
      .constantQp = 26,
      .pStdSliceSegmentHeader = &f->slice,
   };

   f->picture_info = (VkVideoEncodeH265PictureInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_PICTURE_INFO_KHR,
      .pNaluSliceSegmentEntries = &f->slice_entry,
      .naluSliceSegmentEntryCount = 1,
      .pStdPictureInfo = &f->picture,
   };

   f->info = (VkVideoEncodeInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_INFO_KHR,
      .pNext = &f->picture_info,
      .srcPictureResource = f->src,
      .dstBuffer = (VkBuffer)(uintptr_t)0x5000,
      .dstBufferOffset = 0,
      .dstBufferRange = 0x600000u,
      .pSetupReferenceSlot = &f->setup,
      .referenceSlotCount = 1,
      .pReferenceSlots = f->refs,
      .precedingExternallyEncodedBytes = 0,
   };
   f->refs[0] = f->ref;
}

/* 一帧的 IDR 标记：picture info 的 pic_type、IrapPicFlag 与 is_reference，片段头与
 * 参考信息都按 IDR 填（POC 0）。 */
static void
frame_make_idr(struct test_frame *f)
{
   f->picture.flags.IrapPicFlag = 1;
   f->picture.flags.is_reference = 1;
   f->picture.pic_type = STD_VIDEO_H265_PICTURE_TYPE_IDR;
   f->picture.PicOrderCntVal = 0;
   f->slice.slice_type = STD_VIDEO_H265_SLICE_TYPE_I;
   f->setup_info.pic_type = STD_VIDEO_H265_PICTURE_TYPE_IDR;
   f->setup_info.PicOrderCntVal = 0;
}

/* 录一帧：视频族的命令缓冲上 BEGIN_CODING（绑定会话与参数对象）→ 一帧 ENCODE →
 * END_CODING。返回这条 ENCODE 记录的载荷（换算是录制时做的）。 */
static struct panvk_video_cmd_encode *
record_frame(const struct test_objects *objects, struct test_frame *f)
{
   VkCommandBuffer handle = command_buffer_allocate();
   const VkCommandBufferBeginInfo begin = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   };
   VkVideoBeginCodingInfoKHR coding = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_BEGIN_CODING_INFO_KHR,
      .videoSession = objects->session,
      .videoSessionParameters = objects->params,
   };
   const VkVideoEndCodingInfoKHR end = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_END_CODING_INFO_KHR,
   };
   struct panvk_video_cmd_buffer *cmd;
   struct panvk_video_cmd_encode *encode = NULL;
   struct panvk_video_cmd_record *record;

   CHECK(offline->dev.vk.dispatch_table.BeginCommandBuffer(handle, &begin) ==
            VK_SUCCESS,
         "begin returns an error");
   offline->dev.vk.dispatch_table.CmdBeginVideoCodingKHR(handle, &coding);
   offline->dev.vk.dispatch_table.CmdEncodeVideoKHR(handle, &f->info);
   offline->dev.vk.dispatch_table.CmdEndVideoCodingKHR(handle, &end);
   CHECK(offline->dev.vk.dispatch_table.EndCommandBuffer(handle) == VK_SUCCESS,
         "end returns an error");

   cmd = panvk_video_cmd_buffer_from_handle(handle);
   for (record = cmd->records.head; record != NULL; record = record->next) {
      if (record->kind == PANVK_VIDEO_CMD_ENCODE)
         encode = panvk_video_cmd_record_payload(record);
   }
   CHECK(encode != NULL, "the command buffer recorded no encode record");
   return encode;
}

/* 换算块里格式自己的那一份：结构与 panvk_video_enc_h265.c 的
 * struct panvk_video_enc_h265_params 同一布局（那个结构只在该 .c 里，公共头不带编码
 * 库的类型）。本文件的用例按它读换算的结果。 */
struct h265_payload {
   VENC_H265_EXT_PS ps;

   uint32_t frame_type;
   uint32_t is_reference;
   uint32_t poc;
   uint32_t has_setup;
   uint32_t setup_slot;
   uint32_t ref_count;
   uint32_t ref_slot;
   int32_t ref_poc;
   uint32_t ref_info_present;
   uint32_t ref_list0_count;
   int32_t ref_list0_first;
};

/* 写表接点交回的库出参：与 panvk_video_enc_h265.c 的 pass 同一布局。 */
struct pass_block {
   VENC_H265_LAYOUT layout;
   VENC_H265_PS ps;
   VENC_H265_OUT out;
};

static const struct h265_payload *
encode_payload(const struct panvk_video_cmd_encode *encode)
{
   return encode != NULL && encode->translated.data != NULL &&
                  encode->translated.size > sizeof(struct panvk_video_enc_exec_head)
               ? (const void *)((const uint8_t *)encode->translated.data +
                                sizeof(struct panvk_video_enc_exec_head))
               : NULL;
}

static uint32_t
payload_size(const struct panvk_video_cmd_encode *encode)
{
   return encode != NULL && encode->translated.size >
                               sizeof(struct panvk_video_enc_exec_head)
               ? encode->translated.size -
                    (uint32_t)sizeof(struct panvk_video_enc_exec_head)
               : 0u;
}

static const struct panvk_video_enc_exec_head *
encode_head(const struct panvk_video_cmd_encode *encode)
{
   return encode != NULL && encode->translated.data != NULL &&
                  encode->translated.size >= sizeof(struct panvk_video_enc_exec_head)
               ? (const void *)encode->translated.data
               : NULL;
}

/* 一帧的写表入参：地址都取 4 GiB 以下的值（执行一侧填同样形状的一份）。 */
static void
frame_args(struct panvk_video_enc_frame *args, const struct h265_payload *params,
           uint32_t width, uint32_t height)
{
   memset(args, 0, sizeof(*args));
   args->frame_type = params->frame_type;
   args->non_ref = params->is_reference != 0u ? 0u : 1u;
   args->qp = 26;
   args->width = width;
   args->height = height;
   args->src_luma = 0x10000000u;
   args->src_chroma = 0x10100000u;
   args->src_stride = 1920u;
   args->recn_write = 0x20000000u;
   args->thumb_write = 0x30000000u;
   args->cmv_write = 0x40000000u;
   args->recn_ref = 0x21000000u;
   args->thumb_ref = 0x31000000u;
   args->cmv_ref = 0x41000000u;
   args->stream = 0x50000000u;
   args->stream_cap = 0x600000u;
}

/* ------------------------------------------------------------------ */
/* 1. 就绪位与接点表的装载                                             */
/* ------------------------------------------------------------------ */

static void
test_readiness(void)
{
   struct h265_units units;
   struct test_objects objects;
   struct panvk_video_session *session;

   /* 编译期的编码就绪位：H.264 与 H.265 两位都已置（各置一位）。 */
   CHECK((PANVK_VIDEO_CODECS_ENC_READY & PANVK_VIDEO_CODEC_ENC_H264) != 0u,
         "the H.264 ready bit is 0 (the encode ready mask is 0x%x)",
         (unsigned)PANVK_VIDEO_CODECS_ENC_READY);
   CHECK((PANVK_VIDEO_CODECS_ENC_READY & PANVK_VIDEO_CODEC_ENC_H265) != 0u,
         "the H.265 ready bit is 0 after its translate exists (mask 0x%x)",
         (unsigned)PANVK_VIDEO_CODECS_ENC_READY);

   h265_units_ffmpeg(&units, 1920u, 1080u);
   objects_create(&objects, 1920u, 1080u, &units);
   if (objects.session == VK_NULL_HANDLE) {
      objects_destroy(&objects);
      return;
   }

   /* 建会话一处按格式装：换算进录制的表，接点进会话的 ops。 */
   session = (struct panvk_video_session *)vk_video_session_from_handle(
      objects.session);
   CHECK(session != NULL && session->enc != NULL,
         "the H.265 session has no encode state");
   if (session != NULL && session->enc != NULL) {
      const struct panvk_video_enc_session *enc = session->enc;

      CHECK(enc->ops == &panvk_video_enc_h265_ops,
            "the H.265 session does not take the H.265 encode ops");
   }
   CHECK(panvk_video_enc_cmd_translate(PANVK_VIDEO_ENC_CODEC_H265) ==
            panvk_video_enc_h265_translate,
         "the recording table does not hold the H.265 translate");

   objects_destroy(&objects);
}

/* ------------------------------------------------------------------ */
/* 2. FFmpeg 的 30 帧：EXT_PS 逐项、头的四项与写表                    */
/* ------------------------------------------------------------------ */

/* EXT_PS 的一项：应用值取覆盖之后的 SPS/PPS，固定十项与编码宽高取库
 * venc_h265_ps_init 的结果。 */
#define CHECK_PS(name, want_value)                                            \
   CHECK(params->ps.name == (uint32_t)(want_value),                          \
         "EXT_PS.%s is %u, want %u", #name, (unsigned)params->ps.name,        \
         (unsigned)(want_value))

#define FFMPEG_FRAMES 30u

static void
test_ffmpeg_frames(void)
{
   struct h265_units units;
   struct test_objects objects;
   struct panvk_video_session *session;
   const struct vk_video_session_parameters *vk_params;
   const StdVideoH265VideoParameterSet *vps;
   const StdVideoH265SequenceParameterSet *sps;
   const StdVideoH265PictureParameterSet *pps;
   VENC_H265_PS lib;
   VENC_H265_PS_ERROR lib_err;
   uint32_t frame;

   h265_units_ffmpeg(&units, 1920u, 1080u);
   objects_create(&objects, 1920u, 1080u, &units);
   if (objects.session == VK_NULL_HANDLE || objects.params == VK_NULL_HANDLE) {
      objects_destroy(&objects);
      return;
   }
   session = (struct panvk_video_session *)vk_video_session_from_handle(
      objects.session);

   vk_params = vk_video_session_parameters_from_handle(objects.params);
   CHECK(vk_params != NULL && vk_params->op ==
                                 VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR,
         "the parameters object is not H.265 encode parameters");
   if (vk_params == NULL)
      goto out;

   /* 覆盖之后的参数集（参数对象建立时已运行过覆盖）。 */
   vps = vk_video_find_h265_enc_std_vps(vk_params, 0u);
   sps = vk_video_find_h265_enc_std_sps(vk_params, 0u);
   pps = vk_video_find_h265_enc_std_pps(vk_params, 0u);
   CHECK(vps != NULL && sps != NULL && pps != NULL,
         "the parameters object does not hold the VPS, SPS and PPS");
   if (vps == NULL || sps == NULL || pps == NULL)
      goto out;

   /* 库的固定取值（直接调库作对照）：宽高是应用声明的 1920×1080。 */
   memset(&lib, 0, sizeof(lib));
   memset(&lib_err, 0, sizeof(lib_err));
   CHECK(venc_h265_ps_init(1920u, 1080u, VENC_H265_PROFILE_MAIN,
                           VENC_H265_LEVEL_NONE, &lib, &lib_err) ==
            VENC_H265_PS_OK,
         "venc_h265_ps_init refuses 1920x1080 (%s)",
         venc_h265_ps_reason_name(lib_err.Code));

   for (frame = 0; frame < FFMPEG_FRAMES; frame++) {
      struct test_frame f;
      struct panvk_video_cmd_encode *encode;
      const struct h265_payload *params;
      const struct panvk_video_enc_exec_head *head;
      struct panvk_video_enc_frame args;
      struct pass_block pass;
      VENC_WTAB_PRIV priv;
      char why[192];
      int ret;

      frame_init(&f, 1920u, 1080u);
      if (frame == 0u)
         frame_make_idr(&f);
      /* FFmpeg 的 H.265 POC 是显示序号减最近一个 IDR（vulkan_encode_h265.c 第 193
       * 行），GOP 30 里就是帧号。期望来源：本文件按 vulkan_encode_h265.c 的
       * display_order - last_idr 的帧号填 POC（29 个 P 的 POC 就是 1～29），片头的
       * POC 低位再按 2^(log2_max_pic_order_cnt_lsb_minus4 + 4) 取模自算；没有外部
       * 向量或开发板码流与它交叉核对。 */
      f.picture.PicOrderCntVal = (int32_t)frame;
      f.setup_info.PicOrderCntVal = (int32_t)frame;
      f.setup.slotIndex = (int32_t)(frame % 2u);
      if (frame == 0u) {
         f.info.pReferenceSlots = NULL;
         f.info.referenceSlotCount = 0u;
      } else {
         f.refs[0].slotIndex = (int32_t)((frame - 1u) % 2u);
         f.ref_lists.RefPicList0[0] = (uint8_t)((frame - 1u) % 2u);
         f.ref_info.pic_type = frame == 1u ? STD_VIDEO_H265_PICTURE_TYPE_IDR
                                            : STD_VIDEO_H265_PICTURE_TYPE_P;
         f.ref_info.PicOrderCntVal = (int32_t)(frame - 1u);
      }

      encode = record_frame(&objects, &f);
      CHECK(encode != NULL && !encode->unqualified,
            "frame %u is recorded as unqualified (%s)", frame,
            encode != NULL ? encode->why : "no record");
      if (encode == NULL || encode->unqualified)
         continue;
      params = encode_payload(encode);
      head = encode_head(encode);
      CHECK(params != NULL && head != NULL,
            "frame %u has no translated block", frame);
      if (params == NULL || head == NULL)
         continue;

      /* EXT_PS 逐项：前九项、AmpEnabled 与 PPS 编号取覆盖之后的参数集。 */
      CHECK_PS(Profile, sps->pProfileTierLevel->general_profile_idc);
      CHECK_PS(CodedWidth, sps->pic_width_in_luma_samples);
      CHECK_PS(CodedHeight, sps->pic_height_in_luma_samples);
      CHECK_PS(Log2MaxPocLsbMinus4, sps->log2_max_pic_order_cnt_lsb_minus4);
      CHECK_PS(SaoEnabled, sps->flags.sample_adaptive_offset_enabled_flag);
      CHECK_PS(LoopFilterAcrossSlices,
               pps->flags.pps_loop_filter_across_slices_enabled_flag);
      CHECK_PS(SliceChromaQpOffsetsPresent,
               pps->flags.pps_slice_chroma_qp_offsets_present_flag);
      CHECK_PS(ListsModificationPresent,
               pps->flags.lists_modification_present_flag);
      CHECK_PS(StrongIntraSmoothing,
               sps->flags.strong_intra_smoothing_enabled_flag);
      CHECK_PS(PpsId, pps->pps_pic_parameter_set_id);
      /* AmpEnabled 取应用的值（FFmpeg 写 1，驱动不覆盖）。 */
      CHECK_PS(AmpEnabled, sps->flags.amp_enabled_flag);
      CHECK_PS(AmpEnabled, 1u);

      /* 固定九项与编码宽高：与库的 venc_h265_ps_init 结果相同。 */
      CHECK_PS(Log2MinCbMinus3, lib.Log2MinCbMinus3);
      CHECK_PS(Log2DiffMaxMinCb, lib.Log2DiffMaxMinCb);
      CHECK_PS(Log2MinTbMinus2, lib.Log2MinTbMinus2);
      CHECK_PS(Log2DiffMaxMinTb, lib.Log2DiffMaxMinTb);
      CHECK_PS(MaxTrDepthInter, lib.MaxTrDepthInter);
      CHECK_PS(MaxTrDepthIntra, lib.MaxTrDepthIntra);
      CHECK_PS(LongTermRefsPresent, lib.LongTermRefsPresent);
      CHECK_PS(TransformSkip, lib.TransformSkip);
      CHECK_PS(ConstrainedIntraPred, lib.ConstrainedIntraPred);
      CHECK_PS(CodedWidth, lib.PicWidthInLumaSamples);
      CHECK_PS(CodedHeight, lib.PicHeightInLumaSamples);

      /* 头的四项（帧类型、NonRef 与 codedExtent）。 */
      CHECK(head->frame_type == params->frame_type,
            "frame %u head frame_type is %u, want %u", frame,
            (unsigned)head->frame_type, (unsigned)params->frame_type);
      CHECK(head->non_ref == (params->is_reference != 0u ? 0u : 1u),
            "frame %u head non_ref is %u", frame, (unsigned)head->non_ref);
      CHECK(head->coded_width == 1920u && head->coded_height == 1080u,
            "frame %u head codedExtent is %ux%u", frame,
            (unsigned)head->coded_width, (unsigned)head->coded_height);

      /* 写表：库不拒绝，IDR 与 P 的片头字段与 POC 的低位都对。 */
      frame_args(&args, params, 1920u, 1080u);
      memset(&priv, 0, sizeof(priv));
      memset(&pass, 0, sizeof(pass));
      why[0] = '\0';
      ret = panvk_video_enc_h265_ops.build(
         session, params, payload_size(encode), &args, &priv, sizeof(priv),
         &pass, sizeof(pass), why, sizeof(why));
      CHECK(ret == 0, "frame %u is refused by the write table (%s)", frame, why);
      if (ret != 0)
         continue;
      CHECK(pass.out.Slice.NalType ==
               (frame == 0u ? VENC_H265_NAL_IDR_W_RADL : VENC_H265_NAL_TRAIL_R),
            "frame %u NAL type is %u", frame, (unsigned)pass.out.Slice.NalType);
      CHECK(pass.out.Slice.PocLsb ==
               (uint32_t)frame % (1u << (sps->log2_max_pic_order_cnt_lsb_minus4 + 4u)),
            "frame %u slice pic_order_cnt_lsb is %u, want %u", frame,
            (unsigned)pass.out.Slice.PocLsb,
            (unsigned)((uint32_t)frame %
                       (1u << (sps->log2_max_pic_order_cnt_lsb_minus4 + 4u))));
   }

   (void)vps;
out:
   objects_destroy(&objects);
}

/* ------------------------------------------------------------------ */
/* 3. 尺寸三组：覆盖之后与库的 8 对齐相同                              */
/* ------------------------------------------------------------------ */

/* 一组的期望：应用声明的宽高、覆盖之后的编码宽高、两个裁剪窗（脚本第 5 节，单位是
 * 2 像素）。 */
static const struct {
   uint32_t width;
   uint32_t height;
   uint32_t coded_width;
   uint32_t coded_height;
   uint32_t conf_win_right;
   uint32_t conf_win_bottom;
} size_cases[] = {
   { 1920u, 1080u, 1920u, 1080u, 0u, 0u },
   { 1366u, 768u, 1368u, 768u, 1u, 0u },
   { 1918u, 1078u, 1920u, 1080u, 1u, 1u },
};

static void
test_sizes(void)
{
   uint32_t i;

   for (i = 0; i < sizeof(size_cases) / sizeof(size_cases[0]); i++) {
      const uint32_t width = size_cases[i].width;
      const uint32_t height = size_cases[i].height;
      struct h265_units units;
      struct test_objects objects;
      const struct vk_video_session_parameters *vk_params;
      const StdVideoH265SequenceParameterSet *sps;
      VENC_H265_PS lib;
      VENC_H265_PS_ERROR lib_err;
      struct test_frame f;
      struct panvk_video_cmd_encode *encode;
      const struct h265_payload *params;
      struct panvk_video_enc_frame args;
      struct pass_block pass;
      VENC_WTAB_PRIV priv;
      char why[192];
      int ret;

      h265_units_ffmpeg(&units, width, height);
      objects_create(&objects, 1920u, 1080u, &units);
      if (objects.session == VK_NULL_HANDLE || objects.params == VK_NULL_HANDLE) {
         objects_destroy(&objects);
         continue;
      }

      vk_params = vk_video_session_parameters_from_handle(objects.params);
      sps = vk_params != NULL ? vk_video_find_h265_enc_std_sps(vk_params, 0u)
                              : NULL;
      CHECK(sps != NULL, "%ux%u: the parameters object holds no SPS", width,
            height);

      /* 覆盖之后的 SPS：宽高按 8 对齐，补的像素进右与下的裁剪窗。 */
      if (sps != NULL) {
         CHECK(sps->pic_width_in_luma_samples == size_cases[i].coded_width,
               "%ux%u: SPS width is %u, want %u", width, height,
               (unsigned)sps->pic_width_in_luma_samples,
               (unsigned)size_cases[i].coded_width);
         CHECK(sps->pic_height_in_luma_samples == size_cases[i].coded_height,
               "%ux%u: SPS height is %u, want %u", width, height,
               (unsigned)sps->pic_height_in_luma_samples,
               (unsigned)size_cases[i].coded_height);
         if (size_cases[i].coded_width != width ||
             size_cases[i].coded_height != height) {
            CHECK(sps->flags.conformance_window_flag == 1u,
                  "%ux%u: the conformance window flag is not set", width,
                  height);
         }
         CHECK(sps->conf_win_right_offset == size_cases[i].conf_win_right,
               "%ux%u: conf_win_right_offset is %u, want %u", width, height,
               (unsigned)sps->conf_win_right_offset,
               (unsigned)size_cases[i].conf_win_right);
         CHECK(sps->conf_win_bottom_offset == size_cases[i].conf_win_bottom,
               "%ux%u: conf_win_bottom_offset is %u, want %u", width, height,
               (unsigned)sps->conf_win_bottom_offset,
               (unsigned)size_cases[i].conf_win_bottom);
      }

      /* 库的按 8 对齐结果（直接调库对照）。 */
      memset(&lib, 0, sizeof(lib));
      memset(&lib_err, 0, sizeof(lib_err));
      CHECK(venc_h265_ps_init(width, height, VENC_H265_PROFILE_MAIN,
                              VENC_H265_LEVEL_NONE, &lib, &lib_err) ==
               VENC_H265_PS_OK,
            "%ux%u: venc_h265_ps_init refuses it (%s)", width, height,
            venc_h265_ps_reason_name(lib_err.Code));
      CHECK(lib.PicWidthInLumaSamples == size_cases[i].coded_width &&
               lib.PicHeightInLumaSamples == size_cases[i].coded_height,
            "%ux%u: the library aligns to %ux%u", width, height,
            (unsigned)lib.PicWidthInLumaSamples,
            (unsigned)lib.PicHeightInLumaSamples);

      /* 一帧 IDR：CodedWidth/CodedHeight 与库相同，写表不拒绝。 */
      frame_init(&f, width, height);
      frame_make_idr(&f);
      f.info.pReferenceSlots = NULL;
      f.info.referenceSlotCount = 0u;
      encode = record_frame(&objects, &f);
      CHECK(encode != NULL && !encode->unqualified,
            "%ux%u: the frame is recorded as unqualified (%s)", width, height,
            encode != NULL ? encode->why : "no record");
      params = encode_payload(encode);
      if (encode == NULL || encode->unqualified || params == NULL) {
         objects_destroy(&objects);
         continue;
      }
      CHECK(params->ps.CodedWidth == lib.PicWidthInLumaSamples &&
               params->ps.CodedHeight == lib.PicHeightInLumaSamples,
            "%ux%u: EXT_PS coded size is %ux%u, the library's is %ux%u", width,
            height, (unsigned)params->ps.CodedWidth,
            (unsigned)params->ps.CodedHeight,
            (unsigned)lib.PicWidthInLumaSamples,
            (unsigned)lib.PicHeightInLumaSamples);

      frame_args(&args, params, width, height);
      memset(&priv, 0, sizeof(priv));
      memset(&pass, 0, sizeof(pass));
      why[0] = '\0';
      ret = panvk_video_enc_h265_ops.build(
         NULL, params, payload_size(encode), &args, &priv, sizeof(priv), &pass,
         sizeof(pass), why, sizeof(why));
      CHECK(ret == 0, "%ux%u: the write table is refused (%s)", width, height,
            why);

      objects_destroy(&objects);
   }
}

/* ------------------------------------------------------------------ */
/* 4. 参考核对：参考脚本第 6 节的 A～F 六组（H.265 一列）与 FFmpeg 取槽的 G 组 */
/* ------------------------------------------------------------------ */

/* 一组用例：名字与逐帧的期望结论（"ok" 或 "reject"，按空格分开）。 */
struct ref_case {
   const char *name;
   const char *want;
};

/* 脚本第 6 节的 A～F 六组（H.265 一列）。C 组与 H.264 的不同：DPB 的两项里还留着
 * IDR，第三帧参考它仍然合法；F 组的第三帧在 H.265 一列通过、第四帧才拒。 */
static const struct ref_case ref_cases[] = {
   { "A alternate slots", "ok ok ok ok" },
   { "B non-ref with setup", "ok ok ok ok" },
   { "C stale reference", "ok ok ok" },
   { "D P before IDR", "reject" },
   { "E ref poc differs", "ok reject" },
   { "F skip back one", "ok ok ok reject" },
   { "G FFmpeg slot rotation", "ok ok ok ok ok ok" },
};

/* 七组的逐帧输入：A 到 F 与脚本的 SEQ 逐项相同（H.265 用槽号与 POC 两项）。槽号取
 * 0 或 1（脚本的 F 组第 3 帧写 2，这里换成 0——该帧在参考与 POC 上本来就核不过，
 * 结论不变）。
 *
 * G 组按 FFmpeg 的 Vulkan 编码器的取槽次序：每帧发出时占第一个空槽，帧不再被参考且
 * 已取回结果时放回（libavcodec/vulkan_encode.c 的 vulkan_encode_issue 与
 * vulkan_encode_free_pic，hw_base_encode.c 的 hw_base_encode_clear_old）。只编 P 帧、
 * async_depth 取缺省 2 时同时占住 4 个槽，槽号依次是 0、1、2、3，第 5 帧起回到 0；
 * POC 按 FFmpeg 的 H.265 写法逐帧加 1（vulkan_encode_h265.c 的
 * pic_order_cnt = display_order - last_idr_frame），每个 P 帧参考上一帧。 */
static const struct {
   bool idr;
   int setup;
   bool is_ref;
   int32_t poc;
   int ref_slot;
   int32_t ref_poc;
} ref_frames[][6] = {
   /* A alternate slots */
   { { true, 0, true, 0, -1, 0 },
     { false, 1, true, 2, 0, 0 },
     { false, 0, true, 4, 1, 2 },
     { false, 1, true, 6, 0, 4 } },
   /* B non-ref with setup：第 2 帧不作参考，照样给 setup 槽 1（maxDpbSlots 不为 0 的
    * 会话每帧都要给 setup 槽，VUID-vkCmdEncodeVideoKHR-pEncodeInfo-08377；槽不被激活，
    * 参考状态仍只有 IDR 一项）。 */
   { { true, 0, true, 0, -1, 0 },
     { false, 1, false, 2, 0, 0 },
     { false, 1, true, 4, 0, 0 },
     { false, 0, true, 6, 1, 4 } },
   /* C stale reference：DPB 的两项是 (0,0) 与 (0,4)，第三帧参考 (0,0) 仍在其中。 */
   { { true, 0, true, 0, -1, 0 },
     { false, 1, true, 2, 0, 0 },
     { false, 0, true, 4, 0, 0 } },
   /* D P before IDR */
   { { false, 0, true, 0, 1, 0 } },
   /* E ref poc differs */
   { { true, 0, true, 0, -1, 0 },
     { false, 1, true, 2, 0, 8 } },
   /* F skip back one */
   { { true, 0, true, 0, -1, 0 },
     { false, 1, true, 1, 0, 0 },
     { false, 0, true, 2, 0, 0 },
     { false, 0, true, 3, 1, 1 } },
   /* G FFmpeg slot rotation */
   { { true, 0, true, 0, -1, 0 },
     { false, 1, true, 1, 0, 0 },
     { false, 2, true, 2, 1, 1 },
     { false, 3, true, 3, 2, 2 },
     { false, 0, true, 4, 3, 3 },
     { false, 1, true, 5, 0, 4 } },
};

/* 每组唯一的拒绝落在哪一帧、哪个字段（A、B、C、G 四组没有拒绝）。字段名与核对里写出的
 * 那一项相同。核对按这一项接一项比：referenceState → pSetupReferenceSlot →
 * referenceSlotCount → pStdReferenceInfo → num_ref_idx_l0_active_minus1 →
 * RefPicList0[0] → referenceSlotIndex / referencePicOrderCnt。 */
static const struct {
   uint32_t frame;
   const char *field;
} ref_reject[] = {
   { 0u, NULL },
   { 0u, NULL },
   { 0u, NULL },
   { 0u, "referenceState" },
   { 1u, "referencePicOrderCnt" },
   { 3u, "referenceSlotIndex" },
   { 0u, NULL },
};

/* 每组的帧数。 */
static const uint32_t ref_frame_count[] = { 4u, 4u, 3u, 1u, 2u, 4u, 6u };

/* 结论串里第 index 项（"ok" 或 "reject"），按空格分开。 */
static bool
ref_want_ok(const char *want, uint32_t index, bool *out_ok)
{
   uint32_t i = 0;
   const char *p = want;

   for (;;) {
      if (*p == '\0')
         return false;
      if (i == index) {
         *out_ok = strncmp(p, "ok", 2u) == 0;
         return true;
      }
      while (*p != '\0' && *p != ' ')
         p++;
      while (*p == ' ')
         p++;
      i++;
   }
}

static void
test_references(void)
{
   struct h265_units units;
   struct test_objects objects;
   struct panvk_video_session *session;
   struct panvk_video_enc_session *enc;
   uint32_t group;

   h265_units_ffmpeg(&units, 1920u, 1080u);
   objects_create(&objects, 1920u, 1080u, &units);
   if (objects.session == VK_NULL_HANDLE || objects.params == VK_NULL_HANDLE) {
      objects_destroy(&objects);
      return;
   }
   session = (struct panvk_video_session *)vk_video_session_from_handle(
      objects.session);
   enc = session->enc;
   CHECK(enc != NULL, "the H.265 reference case session has no encode state");
   if (enc == NULL) {
      objects_destroy(&objects);
      return;
   }

   for (group = 0; group < sizeof(ref_cases) / sizeof(ref_cases[0]); group++) {
      const uint32_t count = ref_frame_count[group];
      uint32_t frame;

      /* 每组从 RESET 之后的状态开始（会话的参考状态为空）。 */
      panvk_video_enc_session_lock(session);
      panvk_video_enc_session_reset(session);
      panvk_video_enc_session_unlock(session);

      for (frame = 0; frame < count; frame++) {
         struct test_frame f;
         struct panvk_video_cmd_encode *encode;
         const struct h265_payload *params;
         struct panvk_video_enc_frame args;
         struct panvk_video_enc_ref_state before;
         struct panvk_video_enc_ref_state after;
         char why[192];
         bool ok;
         bool want_ok;
         int ret;

         frame_init(&f, 1920u, 1080u);
         if (ref_frames[group][frame].idr)
            frame_make_idr(&f);
         f.picture.PicOrderCntVal = ref_frames[group][frame].poc;
         f.picture.flags.is_reference =
            ref_frames[group][frame].is_ref ? 1u : 0u;
         f.setup_info.PicOrderCntVal = f.picture.PicOrderCntVal;
         f.setup_info.pic_type = ref_frames[group][frame].idr
                                    ? STD_VIDEO_H265_PICTURE_TYPE_IDR
                                    : STD_VIDEO_H265_PICTURE_TYPE_P;
         f.setup.slotIndex = ref_frames[group][frame].setup;
         f.info.pSetupReferenceSlot =
            ref_frames[group][frame].setup >= 0 ? &f.setup : NULL;
         if (ref_frames[group][frame].ref_slot >= 0) {
            f.refs[0].slotIndex = ref_frames[group][frame].ref_slot;
            f.ref_lists.RefPicList0[0] =
               (uint8_t)ref_frames[group][frame].ref_slot;
            f.ref_info.PicOrderCntVal = ref_frames[group][frame].ref_poc;
            f.ref_info.pic_type = STD_VIDEO_H265_PICTURE_TYPE_P;
         } else {
            f.info.pReferenceSlots = NULL;
            f.info.referenceSlotCount = 0u;
         }

         encode = record_frame(&objects, &f);
         CHECK(encode != NULL && !encode->unqualified,
               "%s frame %u is recorded as unqualified (%s)",
               ref_cases[group].name, frame,
               encode != NULL ? encode->why : "no record");
         if (encode == NULL || encode->unqualified)
            continue;
         params = encode_payload(encode);
         if (params == NULL)
            continue;

         /* 拒绝不许动状态：核对前后整份 refs 逐字节相同。 */
         before = enc->refs;
         why[0] = '\0';
         ret = panvk_video_enc_h265_ops.ref_check(session, params,
                                                  payload_size(encode), why,
                                                  sizeof(why));
         after = enc->refs;
         ok = ret == 0;
         CHECK(ref_want_ok(ref_cases[group].want, frame, &want_ok),
               "%s has no expectation for frame %u", ref_cases[group].name,
               frame);
         CHECK(ok == want_ok, "%s frame %u is %s, the script says %s (%s)",
               ref_cases[group].name, frame, ok ? "accepted" : "rejected",
               want_ok ? "accepted" : "rejected", why);
         if (!ok) {
            CHECK(memcmp(&before, &after, sizeof(before)) == 0,
                  "%s frame %u changed the reference state although it is "
                  "rejected",
                  ref_cases[group].name, frame);
            CHECK(ref_reject[group].field != NULL &&
                     frame == ref_reject[group].frame &&
                     strstr(why, ref_reject[group].field) != NULL,
                  "%s frame %u is rejected on \"%s\", the case expects \"%s\" at "
                  "frame %u",
                  ref_cases[group].name, frame, why,
                  ref_reject[group].field != NULL ? ref_reject[group].field : "-",
                  (unsigned)ref_reject[group].frame);
         }

         if (ok) {
            memset(&args, 0, sizeof(args));
            args.frame_type = params->frame_type;
            panvk_video_enc_h265_ops.ref_update(session, params,
                                                payload_size(encode), &args);
         }
      }
   }

   objects_destroy(&objects);
}

/* ------------------------------------------------------------------ */
/* 5. 拒绝                                                            */
/* ------------------------------------------------------------------ */

/* 一帧的录制是否被拒、原因里是否带字段名。 */
static void
check_rejected(struct test_frame *f, const struct test_objects *objects,
               const char *field, const char *what)
{
   struct panvk_video_cmd_encode *encode = record_frame(objects, f);

   CHECK(encode != NULL && encode->unqualified, "%s: the frame is not refused",
         what);
   if (encode == NULL || !encode->unqualified)
      return;
   CHECK(strstr(encode->why, field) != NULL,
         "%s: the reason is \"%s\", it does not name %s", what, encode->why,
         field);
}

/* 录一帧并取换算块与它的大小；录制被拒时返回 NULL。 */
static const struct h265_payload *
record_translated(const struct test_objects *objects, struct test_frame *f,
                  uint32_t *size)
{
   struct panvk_video_cmd_encode *encode = record_frame(objects, f);

   *size = 0u;
   CHECK(encode != NULL && !encode->unqualified,
         "the reject case frame is recorded as unqualified (%s)",
         encode != NULL ? encode->why : "no record");
   if (encode == NULL || encode->unqualified)
      return NULL;
   *size = payload_size(encode);
   return encode_payload(encode);
}

/* FFmpeg 的 hevc_vulkan 在 1920×1080 上的 SPS（开发板实测，ff-hevc.log）：
 * pic_height_in_luma_samples 1088（按编码输入粒度 64 取整）、conformance_window_flag 1、
 * conf_win_bottom_offset 4（8 行，SubHeightC 2），codedExtent 1920×1080。录制照收；
 * 换算块头的 codedExtent 是 1920×1080，编码尺寸是 SPS 的 1920×1088；库按 1920×1088
 * 写表不拒。同一 SPS 去掉裁剪窗时裁剪后的高 1088 不是 1080，按 conf_win_bottom_offset
 * 拒。 */
static void
test_conformance_window(void)
{
   struct h265_units units;
   struct test_objects objects;
   struct panvk_video_session *session;
   struct test_frame f;
   struct panvk_video_cmd_encode *encode;
   const struct h265_payload *params;
   const struct panvk_video_enc_exec_head *head;
   struct panvk_video_enc_frame args;
   struct pass_block pass;
   VENC_WTAB_PRIV priv;
   char why[192];
   int ret;

   h265_units_ffmpeg(&units, 1920u, 1088u);
   units.sps.flags.conformance_window_flag = 1u;
   units.sps.conf_win_bottom_offset = 4u;
   objects_create(&objects, 1920u, 1088u, &units);
   if (objects.session == VK_NULL_HANDLE || objects.params == VK_NULL_HANDLE) {
      objects_destroy(&objects);
      return;
   }
   session = (struct panvk_video_session *)vk_video_session_from_handle(
      objects.session);

   frame_init(&f, 1920u, 1080u);
   frame_make_idr(&f);
   f.info.pReferenceSlots = NULL;
   f.info.referenceSlotCount = 0u;
   encode = record_frame(&objects, &f);
   CHECK(encode != NULL && !encode->unqualified,
         "the FFmpeg SPS 1920x1088 with a 4 unit bottom window is refused (%s)",
         encode != NULL ? encode->why : "no record");
   if (encode != NULL && !encode->unqualified) {
      head = panvk_video_enc_translate_head(&encode->translated);
      params = encode_payload(encode);
      CHECK(head != NULL && head->coded_width == 1920u &&
               head->coded_height == 1080u && head->enc_width == 1920u &&
               head->enc_height == 1088u,
            "the head holds codedExtent %ux%u and coded size %ux%u, want "
            "1920x1080 and 1920x1088",
            head != NULL ? (unsigned)head->coded_width : 0u,
            head != NULL ? (unsigned)head->coded_height : 0u,
            head != NULL ? (unsigned)head->enc_width : 0u,
            head != NULL ? (unsigned)head->enc_height : 0u);
      if (head != NULL && params != NULL) {
         frame_args(&args, params, head->enc_width, head->enc_height);
         memset(&priv, 0, sizeof(priv));
         memset(&pass, 0, sizeof(pass));
         why[0] = '\0';
         ret = panvk_video_enc_h265_ops.build(session, params,
                                              payload_size(encode), &args, &priv,
                                              sizeof(priv), &pass, sizeof(pass),
                                              why, sizeof(why));
         CHECK(ret == 0, "the write table refuses the 1920x1088 frame (%s)", why);
      }
   }
   objects_destroy(&objects);

   /* 同一 SPS 不带裁剪窗：解码输出 1920×1088，不是输入的 1920×1080。 */
   h265_units_ffmpeg(&units, 1920u, 1088u);
   objects_create(&objects, 1920u, 1088u, &units);
   if (objects.session == VK_NULL_HANDLE || objects.params == VK_NULL_HANDLE) {
      objects_destroy(&objects);
      return;
   }
   frame_init(&f, 1920u, 1080u);
   frame_make_idr(&f);
   f.info.pReferenceSlots = NULL;
   f.info.referenceSlotCount = 0u;
   check_rejected(&f, &objects, "conf_win_bottom_offset value=0",
                  "the SPS 1920x1088 without a conformance window");
   objects_destroy(&objects);
}

static void
test_rejects(void)
{
   struct h265_units units;
   struct test_objects objects;
   struct panvk_video_session *session;
   struct panvk_video_enc_session *enc;

   h265_units_ffmpeg(&units, 1920u, 1080u);
   objects_create(&objects, 1920u, 1080u, &units);
   if (objects.session == VK_NULL_HANDLE || objects.params == VK_NULL_HANDLE) {
      objects_destroy(&objects);
      return;
   }
   session = (struct panvk_video_session *)vk_video_session_from_handle(
      objects.session);
   enc = session->enc;

   /* 1. SPS 的宽与 codedExtent 不符（SPS 1920、无裁剪窗，帧给 1912）：裁掉一致性窗口
    * 之后的宽 1920 不是 1912，按 conf_win_right_offset 拒。 */
   {
      struct test_frame f;

      frame_init(&f, 1912u, 1080u);
      frame_make_idr(&f);
      check_rejected(&f, &objects, "conf_win_right_offset value=0",
                     "the SPS width differs from codedExtent");
   }
   /* 1a. 槽号越出会话的 [0, maxDpbSlots)（VUID-vkCmdEncodeVideoKHR-pEncodeInfo-08213、
    * slotIndex-08217）：会话按能力建，maxDpbSlots 是 PANVK_VIDEO_ENC_MAX_DPB_SLOTS（16）。
    * setup 槽 16、参考槽 16 与参考槽 -1 各一帧，录制时拒绝，原因写字段、取值与范围；
    * 槽 15 是最后一个合法槽，仍然录下。 */
   {
      struct test_frame f;
      char want[96];

      frame_init(&f, 1920u, 1080u);
      frame_make_idr(&f);
      f.info.pReferenceSlots = NULL;
      f.info.referenceSlotCount = 0u;
      f.setup.slotIndex = (int32_t)PANVK_VIDEO_ENC_MAX_DPB_SLOTS;
      snprintf(want, sizeof(want),
               "pSetupReferenceSlot->slotIndex value=%u; the slot is outside "
               "[0, %u)",
               (unsigned)PANVK_VIDEO_ENC_MAX_DPB_SLOTS,
               (unsigned)PANVK_VIDEO_ENC_MAX_DPB_SLOTS);
      check_rejected(&f, &objects, want, "the setup slot equals maxDpbSlots");

      frame_init(&f, 1920u, 1080u);
      f.refs[0].slotIndex = (int32_t)PANVK_VIDEO_ENC_MAX_DPB_SLOTS;
      snprintf(want, sizeof(want),
               "pReferenceSlots[0].slotIndex value=%u; the slot is outside "
               "[0, %u)",
               (unsigned)PANVK_VIDEO_ENC_MAX_DPB_SLOTS,
               (unsigned)PANVK_VIDEO_ENC_MAX_DPB_SLOTS);
      check_rejected(&f, &objects, want,
                     "the reference slot equals maxDpbSlots");

      frame_init(&f, 1920u, 1080u);
      f.refs[0].slotIndex = -1;
      check_rejected(&f, &objects, "pReferenceSlots[0].slotIndex value=-1",
                     "a negative reference slot");

      frame_init(&f, 1920u, 1080u);
      frame_make_idr(&f);
      f.info.pReferenceSlots = NULL;
      f.info.referenceSlotCount = 0u;
      f.setup.slotIndex = (int32_t)PANVK_VIDEO_ENC_MAX_DPB_SLOTS - 1;
      {
         struct panvk_video_cmd_encode *encode = record_frame(&objects, &f);

         CHECK(encode != NULL && !encode->unqualified,
               "setup slot %u (the last slot) is recorded as unqualified (%s)",
               (unsigned)PANVK_VIDEO_ENC_MAX_DPB_SLOTS - 1u,
               encode != NULL ? encode->why : "no record");
      }
   }

   /* 1b. SPS 的高与 codedExtent 不符（SPS 1080、无裁剪窗，帧给 1920×1072）。 */
   {
      struct test_frame f;

      frame_init(&f, 1920u, 1072u);
      frame_make_idr(&f);
      check_rejected(&f, &objects, "conf_win_bottom_offset value=0",
                     "the SPS height differs from codedExtent");
   }

   /* 2. 未定的 pic_type 与非 IDR 的 I、B（录制一段已判的三种）。 */
   {
      struct test_frame f;

      frame_init(&f, 1920u, 1080u);
      f.picture.pic_type = STD_VIDEO_H265_PICTURE_TYPE_INVALID;
      check_rejected(&f, &objects, "pic_type", "the picture type is INVALID");

      frame_init(&f, 1920u, 1080u);
      f.picture.pic_type = STD_VIDEO_H265_PICTURE_TYPE_I;
      f.slice.slice_type = STD_VIDEO_H265_SLICE_TYPE_I;
      check_rejected(&f, &objects, "pic_type", "an I picture that is not IDR");

      frame_init(&f, 1920u, 1080u);
      f.picture.pic_type = STD_VIDEO_H265_PICTURE_TYPE_B;
      check_rejected(&f, &objects, "pic_type", "a B picture");

      /* 换算自己的拒绝（录制一段在它之前已判，这里直接调换算：走的是同一条录制路径
       * 上的命令缓冲，不建记录）。 */
      {
         VkCommandBuffer handle = command_buffer_allocate();
         struct panvk_video_cmd_buffer *cmd =
            panvk_video_cmd_buffer_from_handle(handle);
         struct panvk_video_cmd_translated translated;
         char why[192];

         frame_init(&f, 1920u, 1080u);
         f.picture.pic_type = STD_VIDEO_H265_PICTURE_TYPE_INVALID;
         memset(&translated, 0, sizeof(translated));
         why[0] = '\0';
         CHECK(!panvk_video_enc_h265_translate(
                  cmd, objects.session, objects.params,
                  (uint32_t)PANVK_VIDEO_ENC_CODEC_H265, &f.info, &translated,
                  why, sizeof(why)),
               "the H.265 translate takes an INVALID picture type");
         CHECK(strstr(why, "pic_type") != NULL,
               "the translate's reason for INVALID is \"%s\"", why);
      }
   }

   /* 3. IDR 而 IrapPicFlag 为 0（pic_type 与 IrapPicFlag 自相矛盾）。 */
   {
      struct test_frame f;

      frame_init(&f, 1920u, 1080u);
      frame_make_idr(&f);
      f.picture.flags.IrapPicFlag = 0u;
      check_rejected(&f, &objects, "IrapPicFlag",
                     "an IDR picture without IrapPicFlag");
   }

   /* 3b. IDR 而 is_reference 为 0（IDR_W_RADL 一定是参考片）。执行一侧对 IDR 强制
    * NonRef 为 0，写出的片头也是参考片；不拒绝的话参考状态会按 is_reference 不记它，
    * 与解码端分岔。 */
   {
      struct test_frame f;

      frame_init(&f, 1920u, 1080u);
      frame_make_idr(&f);
      f.picture.flags.is_reference = 0u;
      check_rejected(&f, &objects, "is_reference",
                     "an IDR picture marked as not used for reference");
   }

   /* 4. 参考：空状态下的 P 帧、参考槽不在状态、参考 POC 不符、列表第一项与参考槽
    * 不同。每种拒绝前后整份 refs 逐字节相同。 */
   if (enc != NULL) {
      /* 4a. 空状态下的 P 帧（参考一项、缺省列表第一项都对，只是会话没有 DPB）。 */
      {
         struct test_frame f;
         uint32_t size = 0u;
         const struct h265_payload *params;
         struct panvk_video_enc_ref_state before;
         struct panvk_video_enc_ref_state after;
         char why[192];

         panvk_video_enc_session_lock(session);
         panvk_video_enc_session_reset(session);
         panvk_video_enc_session_unlock(session);

         frame_init(&f, 1920u, 1080u);
         f.picture.PicOrderCntVal = 2;
         f.setup.slotIndex = 1;
         f.setup_info.PicOrderCntVal = 2;
         f.refs[0].slotIndex = 0;
         f.ref_lists.RefPicList0[0] = 0u;
         f.ref_info.PicOrderCntVal = 0;
         params = record_translated(&objects, &f, &size);
         CHECK(params != NULL, "the empty-state P frame has no block");
         if (params != NULL) {
            before = enc->refs;
            why[0] = '\0';
            CHECK(panvk_video_enc_h265_ops.ref_check(session, params, size, why,
                                                     sizeof(why)) != 0,
                  "a P frame before any IDR is accepted");
            after = enc->refs;
            CHECK(memcmp(&before, &after, sizeof(before)) == 0,
                  "the rejected P frame changed the reference state");
            CHECK(strstr(why, "referenceState") != NULL,
                  "the reason for the empty state is \"%s\"", why);
         }
      }

      /* 4b..4d 先把状态建成 IDR 的一项 (0,0)。 */
      {
         struct test_frame idr;
         uint32_t size = 0u;
         const struct h265_payload *params;

         panvk_video_enc_session_lock(session);
         panvk_video_enc_session_reset(session);
         panvk_video_enc_session_unlock(session);
         frame_init(&idr, 1920u, 1080u);
         frame_make_idr(&idr);
         idr.info.pReferenceSlots = NULL;
         idr.info.referenceSlotCount = 0u;
         params = record_translated(&objects, &idr, &size);
         if (params != NULL) {
            struct panvk_video_enc_frame args;
            char why[192];

            why[0] = '\0';
            CHECK(panvk_video_enc_h265_ops.ref_check(session, params, size, why,
                                                     sizeof(why)) == 0,
                  "the IDR is refused by the reference check (%s)", why);
            memset(&args, 0, sizeof(args));
            args.frame_type = params->frame_type;
            panvk_video_enc_h265_ops.ref_update(session, params, size, &args);
         }
      }

      /* 4b. 参考槽 1 而状态里只有槽 0（缺省列表第一项也写 1）。 */
      {
         struct test_frame f;
         uint32_t size = 0u;
         const struct h265_payload *params;
         struct panvk_video_enc_ref_state before;
         struct panvk_video_enc_ref_state after;
         char why[192];

         frame_init(&f, 1920u, 1080u);
         f.picture.PicOrderCntVal = 2;
         f.setup.slotIndex = 1;
         f.setup_info.PicOrderCntVal = 2;
         f.refs[0].slotIndex = 1;
         f.ref_lists.RefPicList0[0] = 1u;
         f.ref_info.PicOrderCntVal = 0;
         params = record_translated(&objects, &f, &size);
         CHECK(params != NULL, "the wrong-slot P frame has no block");
         if (params != NULL) {
            before = enc->refs;
            why[0] = '\0';
            CHECK(panvk_video_enc_h265_ops.ref_check(session, params, size, why,
                                                     sizeof(why)) != 0,
                  "a reference slot the DPB does not hold is accepted");
            after = enc->refs;
            CHECK(memcmp(&before, &after, sizeof(before)) == 0,
                  "the rejected reference slot changed the reference state");
            CHECK(strstr(why, "referenceSlotIndex") != NULL,
                  "the reason for the wrong reference slot is \"%s\"", why);
         }
      }

      /* 4c. 参考槽在状态里而 POC 不同。 */
      {
         struct test_frame f;
         uint32_t size = 0u;
         const struct h265_payload *params;
         struct panvk_video_enc_ref_state before;
         struct panvk_video_enc_ref_state after;
         char why[192];

         frame_init(&f, 1920u, 1080u);
         f.picture.PicOrderCntVal = 2;
         f.setup.slotIndex = 1;
         f.setup_info.PicOrderCntVal = 2;
         f.refs[0].slotIndex = 0;
         f.ref_lists.RefPicList0[0] = 0u;
         f.ref_info.PicOrderCntVal = 8;
         params = record_translated(&objects, &f, &size);
         CHECK(params != NULL, "the wrong-POC P frame has no block");
         if (params != NULL) {
            before = enc->refs;
            why[0] = '\0';
            CHECK(panvk_video_enc_h265_ops.ref_check(session, params, size, why,
                                                     sizeof(why)) != 0,
                  "a reference POC the DPB does not hold is accepted");
            after = enc->refs;
            CHECK(memcmp(&before, &after, sizeof(before)) == 0,
                  "the rejected reference POC changed the reference state");
            CHECK(strstr(why, "referencePicOrderCnt") != NULL,
                  "the reason for the reference POC is \"%s\"", why);
         }
      }

      /* 4d. 缺省列表的第一项与参考槽不同（槽 1 对列表项 0）。 */
      {
         struct test_frame f;
         uint32_t size = 0u;
         const struct h265_payload *params;
         struct panvk_video_enc_ref_state before;
         struct panvk_video_enc_ref_state after;
         char why[192];

         frame_init(&f, 1920u, 1080u);
         f.picture.PicOrderCntVal = 2;
         f.setup.slotIndex = 1;
         f.setup_info.PicOrderCntVal = 2;
         f.refs[0].slotIndex = 1;
         f.ref_lists.RefPicList0[0] = 0u;
         f.ref_info.PicOrderCntVal = 0;
         params = record_translated(&objects, &f, &size);
         CHECK(params != NULL, "the wrong-list P frame has no block");
         if (params != NULL) {
            before = enc->refs;
            why[0] = '\0';
            CHECK(panvk_video_enc_h265_ops.ref_check(session, params, size, why,
                                                     sizeof(why)) != 0,
                  "a list entry other than the reference slot is accepted");
            after = enc->refs;
            CHECK(memcmp(&before, &after, sizeof(before)) == 0,
                  "the rejected list entry changed the reference state");
            CHECK(strstr(why, "RefPicList0[0]") != NULL,
                  "the reason for the list entry is \"%s\"", why);
         }
      }
   }

   /* 5. 绑定的参数对象是 H.264：换算按 op 拒绝。本文件的最低防线——BEGIN_CODING 与
    * 录制都不核会话和参数对象的格式，picture info 的格式取自录制的结构。 */
   {
      VkVideoSessionKHR h264_session = VK_NULL_HANDLE;
      VkVideoSessionParametersKHR h264_params = VK_NULL_HANDLE;

      if (h264_objects_create(objects.device, &h264_session, &h264_params)) {
         struct test_frame f;
         char why[192];

         frame_init(&f, 1920u, 1080u);
         frame_make_idr(&f);
         f.info.pReferenceSlots = NULL;
         f.info.referenceSlotCount = 0u;

         why[0] = '\0';
         CHECK(!panvk_video_enc_h265_translate(
                  NULL, VK_NULL_HANDLE, h264_params,
                  (uint32_t)PANVK_VIDEO_ENC_CODEC_H265, &f.info, NULL, why,
                  sizeof(why)),
               "the H.265 translate takes an H.264 parameters object");
         CHECK(strstr(why, "videoSessionParameters") != NULL,
               "the reason for the H.264 parameters object is \"%s\"", why);
         {
            char want[64];

            snprintf(want, sizeof(want), "value=%lld",
                     (long long)(int64_t)
                        VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR);
            CHECK(strstr(why, want) != NULL,
                  "the reason does not carry the object's op (\"%s\", want "
                  "\"%s\")",
                  why, want);
         }

         panvk_DestroyVideoSessionParametersKHR(objects.device, h264_params, NULL);
         panvk_DestroyVideoSessionKHR(objects.device, h264_session, NULL);
      }
   }

   objects_destroy(&objects);
}

/* ------------------------------------------------------------------ */
/* 6. 写表缓冲的复用                                                   */
/* ------------------------------------------------------------------ */

static void
test_priv_reuse(void)
{
   struct h265_units units;
   struct test_objects objects;
   struct panvk_video_session *session;
   const struct h265_payload *params[2];
   uint32_t sizes[2];
   struct panvk_video_enc_frame args;
   struct pass_block pass;
   VENC_WTAB_PRIV dirty;
   VENC_WTAB_PRIV fresh;
   VENC_WTAB_PRIV first;
   uint32_t frame;
   char why[192];
   int ret;

   h265_units_ffmpeg(&units, 1920u, 1080u);
   objects_create(&objects, 1920u, 1080u, &units);
   if (objects.session == VK_NULL_HANDLE || objects.params == VK_NULL_HANDLE) {
      objects_destroy(&objects);
      return;
   }
   session = (struct panvk_video_session *)vk_video_session_from_handle(
      objects.session);
   memset(params, 0, sizeof(params));
   memset(sizes, 0, sizeof(sizes));

   /* 两帧：帧 0 是 IDR（POC 0），帧 1 是 P（POC 2，参考 IDR 的槽 0）。 */
   for (frame = 0; frame < 2u; frame++) {
      struct test_frame f;
      struct panvk_video_cmd_encode *encode;

      frame_init(&f, 1920u, 1080u);
      if (frame == 0u)
         frame_make_idr(&f);
      f.picture.PicOrderCntVal = (int32_t)(2u * frame);
      f.setup_info.PicOrderCntVal = f.picture.PicOrderCntVal;
      f.setup.slotIndex = (int32_t)(frame % 2u);
      if (frame == 0u) {
         f.info.pReferenceSlots = NULL;
         f.info.referenceSlotCount = 0u;
      } else {
         f.refs[0].slotIndex = 0;
         f.ref_lists.RefPicList0[0] = 0u;
         f.ref_info.PicOrderCntVal = 0;
      }
      encode = record_frame(&objects, &f);
      CHECK(encode != NULL && !encode->unqualified,
            "the reuse case frame %u is recorded as unqualified (%s)", frame,
            encode != NULL ? encode->why : "no record");
      if (encode == NULL || encode->unqualified)
         continue;
      params[frame] = encode_payload(encode);
      sizes[frame] = payload_size(encode);
      CHECK(params[frame] != NULL,
            "the reuse case frame %u has no translated block", frame);
   }

   if (params[0] == NULL || params[1] == NULL) {
      objects_destroy(&objects);
      return;
   }

   /* A：清零的 priv 写 IDR。 */
   memset(&dirty, 0, sizeof(dirty));
   memset(&pass, 0, sizeof(pass));
   frame_args(&args, params[0], 1920u, 1080u);
   why[0] = '\0';
   ret = panvk_video_enc_h265_ops.build(
      session, params[0], sizes[0], &args, &dirty, sizeof(dirty), &pass,
      sizeof(pass), why, sizeof(why));
   CHECK(ret == 0, "the reuse case IDR write table is refused (%s)", why);
   first = dirty;

   /* B：整块涂成 0xA5 的残渣，不清零，写 P 帧。 */
   memset(&dirty, 0xA5, sizeof(dirty));
   memset(&pass, 0, sizeof(pass));
   frame_args(&args, params[1], 1920u, 1080u);
   why[0] = '\0';
   ret = panvk_video_enc_h265_ops.build(
      session, params[1], sizes[1], &args, &dirty, sizeof(dirty), &pass,
      sizeof(pass), why, sizeof(why));
   CHECK(ret == 0, "the reused table's P write table is refused (%s)", why);

   /* C：清零的另一块 priv 写同一个 P 帧。 */
   memset(&fresh, 0, sizeof(fresh));
   memset(&pass, 0, sizeof(pass));
   why[0] = '\0';
   ret = panvk_video_enc_h265_ops.build(
      session, params[1], sizes[1], &args, &fresh, sizeof(fresh), &pass,
      sizeof(pass), why, sizeof(why));
   CHECK(ret == 0, "the fresh table's P write table is refused (%s)", why);

   /* B 与 C 逐字节相同：库进写表入口就把 16400 字节整块清零，残渣没有一个字节活到
    * 第二遍。 */
   CHECK(memcmp(&dirty, &fresh, sizeof(fresh)) == 0,
         "the 16 KB table reused without clearing differs from a fresh one");

   /* A 与 C 是两帧的表：取值不同。没有差异就说明上面比的是同一个表。 */
   CHECK(memcmp(&first, &fresh, sizeof(fresh)) != 0,
         "the IDR and P write tables are identical, so the reuse case compares "
         "a table with itself");

   objects_destroy(&objects);
}

/* ------------------------------------------------------------------ */
/* 7. 结果判定：开发板的读数、LENGTH_MAX 与 OVERFLOW                  */
/* ------------------------------------------------------------------ */

/* 结果判定的三条：0xE0A 的三个读数（0x02C 的状态、0x4000 的字节数、0x402C 的写
 * 指针）按 venc_h265.c 的 finish_status 判（库头写明 bit0 是完成位、bit4～bit9 是
 * 错误位、0x402C 的 bit0 是溢出位；H.265 的 DONE 是 0x1、错误位掩码 0x3F0，与 H.264
 * 同值）。
 *
 * 期望来源：
 *   · 通过一条：完成位 1、0x4000 的读数 233。这两个读数与 H.264 一侧的结果判定用例
 *     同源（panvk_video_enc_h264_test.c 的结果判定用例：开发板实测判定 1、233 字节），
 *     两边读的是同一组寄存器。
 *   · QP 和 324000：venc_h265.c 的 venc_h265_rc_result 注释里开发板实测（1920×1080、
 *     固定 QP 10 时 0x400C 的读数为 324000，即 32400 个 8×8 块）。本用例的帧 QP 取
 *     10，读数因此原样可用作期望。
 *   · bytes / frame_bits / qp_blocks 取自库：bytes 是 venc_h265_finish_ext 写的
 *     FrameBytes（本入口 HeaderLen 恒 0，等于 0x4000 的读数）；frame_bits 是
 *     venc_h265_rc_result 按它乘 8；qp_blocks 是布局的 CodedW/8 × CodedH/8。
 *   · 两条拒绝：LENGTH_MAX 是 0x4000 的读数超过容量；OVERFLOW 是 0x402C 的 bit0。
 *     两者的判据取库的短名（venc_h265_finish_reason_name）与字段名（status.length、
 *     status.writeptr），不在这里另写字符串。 */
static void
test_finish(void)
{
   struct h265_units units;
   struct test_objects objects;
   struct panvk_video_session *session;
   struct test_frame f;
   const struct h265_payload *params;
   struct panvk_video_enc_frame args;
   struct pass_block block;
   struct panvk_video_enc_pass result;
   VENC_WTAB_PRIV priv;
   const uint32_t stream_bytes = 233u;
   const uint32_t qp_sum = 324000u;
   /* 两条拒绝的期望短名由库给出（原因码与原因短名同表），不在本文件另写字符串。 */
   const char *const length_max_reason =
      venc_h265_finish_reason_name(VENC_H265_FINISH_REJ_LENGTH_MAX);
   const char *const overflow_reason =
      venc_h265_finish_reason_name(VENC_H265_FINISH_REJ_OVERFLOW);
   uint32_t size = 0u;
   uint32_t stream_cap;
   uint32_t qp_blocks;
   char why[192];
   int ret;

   h265_units_ffmpeg(&units, 1920u, 1080u);
   objects_create(&objects, 1920u, 1080u, &units);
   if (objects.session == VK_NULL_HANDLE || objects.params == VK_NULL_HANDLE) {
      objects_destroy(&objects);
      return;
   }
   session = (struct panvk_video_session *)vk_video_session_from_handle(
      objects.session);

   /* 结果判定要用写表出参里的布局与参数集：先录一帧 IDR 并写表。 */
   frame_init(&f, 1920u, 1080u);
   frame_make_idr(&f);
   f.info.pReferenceSlots = NULL;
   f.info.referenceSlotCount = 0u;
   params = record_translated(&objects, &f, &size);
   if (params == NULL)
      goto out;

   frame_args(&args, params, 1920u, 1080u);
   /* 帧 QP 取 10：QP 和的开发板读数是在这一档实测的。 */
   args.qp = 10u;
   memset(&priv, 0, sizeof(priv));
   memset(&block, 0, sizeof(block));
   why[0] = '\0';
   ret = panvk_video_enc_h265_ops.build(session, params, size, &args, &priv,
                                        sizeof(priv), &block, sizeof(block),
                                        why, sizeof(why));
   CHECK(ret == 0, "the result case write table is refused (%s)", why);
   if (ret != 0)
      goto out;

   /* 容量与块数取自库的布局：容量取 StreamMin；块数是编码尺寸的 8×8 块数
    * （1920/8 × 1080/8 = 32400，与 QP 和读数同一口径）。 */
   stream_cap = block.layout.StreamMin;
   qp_blocks = (block.layout.CodedW / 8u) * (block.layout.CodedH / 8u);
   CHECK(qp_blocks == 32400u,
         "the layout has %u 8x8 blocks, the QP sum reading was taken over 32400",
         qp_blocks);

   /* a. LENGTH_MAX：0x4000 的读数超过容量（本入口的 HeaderLen 恒 0）。回 1，原因带
    * 库的字段名与短名，写出参不动。 */
   memset(&result, 0, sizeof(result));
   why[0] = '\0';
   ret = panvk_video_enc_h265_ops.finish(
      session, &block, sizeof(block), 1u /* 0x02C 的完成位 */, stream_cap + 1u,
      0u, stream_cap, qp_sum, &result, why, sizeof(why));
   CHECK(ret == 1, "the over-long stream answers %d, want 1 (%s)", ret, why);
   CHECK(strstr(why, "status.length") != NULL,
         "the over-long stream is rejected on \"%s\", want status.length", why);
   CHECK(strstr(why, length_max_reason) != NULL,
         "the over-long stream's reason is \"%s\", want %s", why,
         length_max_reason);
   CHECK(result.bytes == 0u && result.qp_blocks == 0u,
         "the rejected stream filled the result (%u bytes, %u blocks)",
         result.bytes, result.qp_blocks);

   /* b. OVERFLOW：0x402C 的 bit0（库的 VENC_H265_STREAM_OVERFLOW）为 1；长度在容量
    * 之内，先判的三条都过。 */
   memset(&result, 0, sizeof(result));
   why[0] = '\0';
   ret = panvk_video_enc_h265_ops.finish(
      session, &block, sizeof(block), 1u, stream_bytes,
      1u /* 0x402C 的溢出位 */, stream_cap, qp_sum, &result, why, sizeof(why));
   CHECK(ret == 1, "the overflow answers %d, want 1 (%s)", ret, why);
   CHECK(strstr(why, "status.writeptr") != NULL,
         "the overflow is rejected on \"%s\", want status.writeptr", why);
   CHECK(strstr(why, overflow_reason) != NULL,
         "the overflow's reason is \"%s\", want %s", why, overflow_reason);
   CHECK(result.bytes == 0u, "the rejected overflow wrote %u bytes",
         result.bytes);

   /* c. 通过：开发板读数的完成位与 233 字节。 */
   memset(&result, 0, sizeof(result));
   why[0] = '\0';
   ret = panvk_video_enc_h265_ops.finish(
      session, &block, sizeof(block), 1u /* 0x02C 的完成位 */, stream_bytes, 0u,
      stream_cap, qp_sum, &result, why, sizeof(why));
   CHECK(ret == 0, "the board reading is refused (%s)", why);
   if (ret == 0) {
      CHECK(result.bytes == stream_bytes, "the result has %u bytes, want %u",
            result.bytes, stream_bytes);
      CHECK(result.qp_sum == qp_sum, "the result QP sum is %u, want %u",
            result.qp_sum, qp_sum);
      CHECK(result.qp_blocks == qp_blocks,
            "the result has %u 8x8 blocks, the layout gives %u",
            result.qp_blocks, qp_blocks);
      CHECK(result.frame_bits == (uint64_t)stream_bytes * 8u,
            "the result has %llu bits, want %llu",
            (unsigned long long)result.frame_bits,
            (unsigned long long)((uint64_t)stream_bytes * 8u));
   }

out:
   objects_destroy(&objects);
}

/* ------------------------------------------------------------------ */
/* 8. POC 位宽的录制期拒绝：13 拒、12 过                              */
/* ------------------------------------------------------------------ */

/* 上界取库的 VENC_H265_EXT_REJ_LOG2（venc_h265_ps.c：Log2MaxPocLsbMinus4 大于 12
 * 拒）。语法是 u(4)（0～15），13～15 在语法之内却超出硬件只做的 16 位 POC 低位；
 * 驱动在录制时就拒（原因字段名与库相同、取值原样），12 是上界、录制与写表都过。 */
static void
test_log2_max_poc_lsb(void)
{
   static const uint32_t values[] = { 13u, 12u };
   uint32_t i;

   for (i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
      const uint32_t value = values[i];
      struct h265_units units;
      struct test_objects objects;
      struct test_frame f;

      h265_units_ffmpeg(&units, 1920u, 1080u);
      units.sps.log2_max_pic_order_cnt_lsb_minus4 = value;
      objects_create(&objects, 1920u, 1080u, &units);
      if (objects.session == VK_NULL_HANDLE || objects.params == VK_NULL_HANDLE) {
         objects_destroy(&objects);
         continue;
      }

      frame_init(&f, 1920u, 1080u);
      frame_make_idr(&f);
      f.info.pReferenceSlots = NULL;
      f.info.referenceSlotCount = 0u;

      if (value > 12u) {
         struct panvk_video_cmd_encode *encode = record_frame(&objects, &f);
         char want[32];

         CHECK(encode != NULL && encode->unqualified,
               "log2_max_pic_order_cnt_lsb_minus4 %u is not refused at recording",
               value);
         if (encode != NULL && encode->unqualified) {
            CHECK(strstr(encode->why, "log2_max_pic_order_cnt_lsb_minus4") != NULL,
                  "the reason is \"%s\", it does not name the syntax element",
                  encode->why);
            snprintf(want, sizeof(want), "value=%u", value);
            CHECK(strstr(encode->why, want) != NULL,
                  "the reason is \"%s\", it does not carry %s", encode->why,
                  want);
         }
      } else {
         /* 12 是上界：换算通过、EXT_PS 原样带 12，库的 REJ_LOG2（大于 12）不触发。 */
         const struct h265_payload *params;
         struct panvk_video_enc_frame args;
         struct pass_block pass;
         VENC_WTAB_PRIV priv;
         uint32_t size = 0u;
         char why[192];
         int ret;

         params = record_translated(&objects, &f, &size);
         CHECK(params != NULL,
               "log2_max_pic_order_cnt_lsb_minus4 %u has no translated block",
               value);
         if (params != NULL) {
            CHECK(params->ps.Log2MaxPocLsbMinus4 == value,
                  "EXT_PS.Log2MaxPocLsbMinus4 is %u, want %u",
                  (unsigned)params->ps.Log2MaxPocLsbMinus4, value);
            frame_args(&args, params, 1920u, 1080u);
            memset(&priv, 0, sizeof(priv));
            memset(&pass, 0, sizeof(pass));
            why[0] = '\0';
            ret = panvk_video_enc_h265_ops.build(
               NULL, params, size, &args, &priv, sizeof(priv), &pass,
               sizeof(pass), why, sizeof(why));
            CHECK(ret == 0,
                  "the write table refuses log2_max_pic_order_cnt_lsb_minus4 %u "
                  "(%s)",
                  value, why);
         }
      }

      objects_destroy(&objects);
   }
}

/* ------------------------------------------------------------------ */
/* 9. EXT_PS 的 profile                                               */
/* ------------------------------------------------------------------ */

/* 会话按 Main 建（session_create）。EXT_PS.Profile 取会话的 profile，SPS 的
 * general_profile_idc 只核不矛盾：
 *   a. FFmpeg 的写法（vulkan_encode_h265.c 把 general_profile_idc 填成
 *      ff_vk_h265_profile_to_vk(Main)，即 STD_VIDEO_H265_PROFILE_IDC_MAIN）：Profile 1；
 *   b. general_profile_idc 为 0（开发板实测：FFmpeg hevc_vulkan 的第一帧写表按
 *      "profile value=0; LAYOUT" 拒绝）：按会话的 Main 编，Profile 1；
 *   c. SPS 不给 pProfileTierLevel：运行时深拷贝时补一份全 0 的 profile_tier_level，
 *      同 b；
 *   d. general_profile_idc 为 Main 10（已定义、与会话不同）：录制即拒，原因写
 *      general_profile_idc 与它的取值 2；
 *   e. general_profile_idc 为 STD_VIDEO_H265_PROFILE_IDC_INVALID（0x7FFFFFFF，FFmpeg
 *      的 ff_vk_h265_profile_to_vk 遇到未知 profile 时交的值）：表外，按会话的 Main
 *      编，Profile 1。
 * a～c 与 e 都接着写一张表，库不拒（库只收 Profile 1）。 */
static void
test_profile(void)
{
   static const struct {
      const char *name;
      uint32_t sps_profile;
      bool no_ptl;
      bool refused;
   } cases[] = {
      { "ffmpeg main", STD_VIDEO_H265_PROFILE_IDC_MAIN, false, false },
      { "profile 0", 0u, false, false },
      { "no profile_tier_level", 0u, true, false },
      { "main 10", STD_VIDEO_H265_PROFILE_IDC_MAIN_10, false, true },
      { "ffmpeg invalid", (uint32_t)STD_VIDEO_H265_PROFILE_IDC_INVALID, false, false },
   };
   uint32_t i;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      struct h265_units units;
      struct test_objects objects;
      struct test_frame f;

      h265_units_ffmpeg(&units, 1920u, 1080u);
      units.sps_ptl.general_profile_idc =
         (StdVideoH265ProfileIdc)cases[i].sps_profile;
      if (cases[i].no_ptl)
         units.sps.pProfileTierLevel = NULL;
      objects_create(&objects, 1920u, 1080u, &units);
      if (objects.session == VK_NULL_HANDLE || objects.params == VK_NULL_HANDLE) {
         objects_destroy(&objects);
         continue;
      }

      frame_init(&f, 1920u, 1080u);
      frame_make_idr(&f);
      f.info.pReferenceSlots = NULL;
      f.info.referenceSlotCount = 0u;

      if (cases[i].refused) {
         struct panvk_video_cmd_encode *encode = record_frame(&objects, &f);

         CHECK(encode != NULL && encode->unqualified,
               "%s: the SPS profile %u is not refused at recording",
               cases[i].name, cases[i].sps_profile);
         if (encode != NULL && encode->unqualified)
            CHECK(strstr(encode->why, "general_profile_idc value=2") != NULL,
                  "%s: the reason is \"%s\", it does not carry "
                  "general_profile_idc value=2",
                  cases[i].name, encode->why);
      } else {
         const struct h265_payload *params;
         struct panvk_video_enc_frame args;
         struct pass_block pass;
         VENC_WTAB_PRIV priv;
         uint32_t size = 0u;
         char why[192];
         int ret;

         params = record_translated(&objects, &f, &size);
         CHECK(params != NULL, "%s: the frame has no translated block",
               cases[i].name);
         if (params != NULL) {
            CHECK(params->ps.Profile == VENC_H265_PROFILE_MAIN,
                  "%s: EXT_PS.Profile is %u, want %u", cases[i].name,
                  (unsigned)params->ps.Profile, (unsigned)VENC_H265_PROFILE_MAIN);
            frame_args(&args, params, 1920u, 1080u);
            memset(&priv, 0, sizeof(priv));
            memset(&pass, 0, sizeof(pass));
            why[0] = '\0';
            ret = panvk_video_enc_h265_ops.build(
               NULL, params, size, &args, &priv, sizeof(priv), &pass,
               sizeof(pass), why, sizeof(why));
            CHECK(ret == 0, "%s: the write table refuses the frame (%s)",
                  cases[i].name, why);
         }
      }

      objects_destroy(&objects);
   }
}

/* ------------------------------------------------------------------ */

static void
setup(void)
{
   offline = calloc(1, sizeof(*offline));
   if (offline == NULL) {
      printf("FAIL: cannot allocate the offline device\n");
      failures++;
      return;
   }
   env_init();
   pool_create();
}

static void
teardown(void)
{
   free(offline);
   offline = NULL;
}

int
main(void)
{
   setup();

   test_readiness();
   test_ffmpeg_frames();
   test_sizes();
   test_references();
   test_rejects();
   test_conformance_window();
   test_priv_reuse();
   test_finish();
   test_log2_max_poc_lsb();
   test_profile();

   teardown();

   if (failures != 0) {
      printf("panvk_video_enc_h265: %d check(s) failed\n", failures);
      return 1;
   }
   printf("panvk_video_enc_h265: all checks passed\n");
   return 0;
}
