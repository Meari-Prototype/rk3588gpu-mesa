/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 编码 H.264 的换算与参考核对单测（panvk_video_enc_h264.c）。
 *
 * 设备用离线设备（panvk_offline.h），命令缓冲走驱动原样的分配（视频族的池），换算块
 * 经 panvk_video_enc_translate_alloc 申请、随记录释放；会话与参数对象建在一个最小的
 * 逻辑设备上（与 panvk_video_enc_cmd 单测同一写法），覆盖在参数对象建立时已经运行过，
 * 因此换算读到的是覆盖之后的 SPS 与 PPS。换算、参考核对与参考状态推进都直接调驱动的
 * 实现（panvk_video_enc_h264_translate 与 panvk_video_enc_h264_ops），不经执行一侧。
 *
 * 入参照三类真实数据：
 *   · 开发板导出的向量（venc_h264_vectors_data.h）：176×144、profile 66、QP 30、行距
 *     176、码流容量 103552 的两帧（IDR 与 P）。单测按库自写参数集的同一组取值反填成
 *     StdVideo 的 SPS 与 PPS，经换算换回 EXT_PS 与帧字段并与向量逐项比，再经
 *     venc_h264_build_ext 出写表，与向量的期望写表逐条比。
 *   · FFmpeg 的每帧填法（libavcodec/vulkan_encode_h264.c 的 vk_enc_h264_update_pic_info
 *     与 setup_slices）：IDR 加 29 个 P，POC 类型 2、两个长度位都是 0，覆盖之后
 *     log2_max_pic_order_cnt_lsb_minus4 为 1、Poc 序列 0、2、…、58 与参考脚本第 4 节
 *     第一例逐帧相同（片头的低位与按 8.2.1.1 解出的 POC 都比）。
 *   · 参考脚本第 6 节的 A～F 六组：IDR 与 P 的槽号、POC、FrameNum 逐帧核参考状态；
 *     另加 G 组：FFmpeg 的取槽次序（槽号 0～3 轮转）。
 *
 * 用例：
 *   1. 就绪位：编译期的编码就绪位只有 H.264 一位；建 H.264 会话时装上本文件的换算与
 *      接点表。
 *   2. 向量两帧的往返（EXT_PS、帧字段、写表）。
 *   3. 写表缓冲的复用：同一块 16 KB 的 priv 留上残渣、不清零再写一次，与清零的另
 *      一块写同一帧逐字节相同（库的写表入口自己整块清零）。
 *   4. FFmpeg 的 30 帧 POC 序列。
 *   5. 参考核对七组 A～G 逐帧的结论（ok / reject）。
 *   6. 拒绝：SPS 宽与 codedExtent 不符、未定的 picture type、IDR 而 IdrPicFlag 为 0、
 *      IDR 而 is_reference 为 0、非 IDR 的 I、B、RefPicList0[0] 与参考槽不同、P 帧没有
 *      参考、绑定的参数对象是 H.265 的编码参数（按 H.264 读它会读错 union 的另一支）。
 *   7. 未定取值三例（STD_VIDEO_H264_PICTURE_TYPE_INVALID、
 *      STD_VIDEO_H264_PROFILE_IDC_INVALID、STD_VIDEO_H264_LEVEL_IDC_INVALID）各一遍：
 *      前两例走到拒绝并写出字段与取值，第三例的 level 由库按宏块数算、不进写表。
 *   8. IDR 的清空时机：过了核对但没提交的 IDR 不动参考状态（下一帧合法的 P 仍能过），
 *      提交成功的 IDR 清空并按 setup 槽写入。
 *
 * 只输出文本，不建窗口，不碰开发板。
 */
// 文档：VID-VKV-ENC

#define PANVK_VIDEO_DEVICE_IMPL 1

#include "genxml/gen_macros.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 编码库：换算要填的外部参数集、写表与结果判定，以及开发板导出的向量。 */
#include "venc_h264.h"
#include "venc_h264_vectors_data.h"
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
   VkVideoEncodeH264ProfileInfoKHR h264;
   VkExtensionProperties header;
   VkVideoSessionCreateInfoKHR info;
   VkVideoSessionKHR session = VK_NULL_HANDLE;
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
   info.maxCodedExtent = (VkExtent2D){ width, height };
   info.maxDpbSlots = caps.max_dpb_slots;
   info.maxActiveReferencePictures = caps.max_active_reference_pictures;
   info.pStdHeaderVersion = &header;

   result = panvk_CreateVideoSessionKHR(device, &info, NULL, &session);
   CHECK(result == VK_SUCCESS, "create the H.264 session returns %d",
         (int)result);
   return session;
}

/* 按给定的 SPS、PPS 建一份参数对象（覆盖在这里已运行过一次）。 */
static VkVideoSessionParametersKHR
params_object_create(VkDevice device, VkVideoSessionKHR session,
                     const StdVideoH264SequenceParameterSet *sps,
                     const StdVideoH264PictureParameterSet *pps)
{
   VkVideoEncodeH264SessionParametersAddInfoKHR add;
   VkVideoEncodeH264SessionParametersCreateInfoKHR create;
   VkVideoSessionParametersCreateInfoKHR info;
   VkVideoSessionParametersKHR handle = VK_NULL_HANDLE;
   VkResult result;

   memset(&add, 0, sizeof(add));
   add.sType =
      VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR;
   add.stdSPSCount = 1u;
   add.pStdSPSs = sps;
   add.stdPPSCount = 1u;
   add.pStdPPSs = pps;

   memset(&create, 0, sizeof(create));
   create.sType =
      VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_CREATE_INFO_KHR;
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

/* 一份 H.265 编码的会话与参数对象（参数集留空：本用例只核 H.264 的换算按 op 拒绝它，
 * 不读它的 VPS、SPS 与 PPS）。同址的 union 让按 H.264 读它会读成另一支的字段，这正是
 * 换算必须自己拒绝的理由。 */
static bool
h265_objects_create(VkDevice device, VkVideoSessionKHR *session_out,
                    VkVideoSessionParametersKHR *params_out)
{
   struct panvk_video_enc_caps caps;
   VkVideoProfileInfoKHR profile;
   VkVideoEncodeH265ProfileInfoKHR h265;
   VkExtensionProperties header;
   VkVideoSessionCreateInfoKHR info;
   VkVideoEncodeH265SessionParametersCreateInfoKHR create;
   VkVideoSessionParametersCreateInfoKHR params_info;
   VkVideoSessionKHR session = VK_NULL_HANDLE;
   VkVideoSessionParametersKHR params = VK_NULL_HANDLE;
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
   info.maxCodedExtent = (VkExtent2D){ k_venc_dump_width, k_venc_dump_height };
   info.maxDpbSlots = caps.max_dpb_slots;
   info.maxActiveReferencePictures = caps.max_active_reference_pictures;
   info.pStdHeaderVersion = &header;

   result = panvk_CreateVideoSessionKHR(device, &info, NULL, &session);
   CHECK(result == VK_SUCCESS, "create the H.265 session returns %d",
         (int)result);
   if (session == VK_NULL_HANDLE)
      return false;

   memset(&create, 0, sizeof(create));
   create.sType =
      VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_SESSION_PARAMETERS_CREATE_INFO_KHR;
   create.maxStdVPSCount = 1u;
   create.maxStdSPSCount = 1u;
   create.maxStdPPSCount = 1u;

   memset(&params_info, 0, sizeof(params_info));
   params_info.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_CREATE_INFO_KHR;
   params_info.videoSession = session;
   params_info.pNext = &create;

   result = panvk_CreateVideoSessionParametersKHR(device, &params_info, NULL,
                                                  &params);
   CHECK(result == VK_SUCCESS, "create the H.265 parameters object returns %d",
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
               const StdVideoH264SequenceParameterSet *sps,
               const StdVideoH264PictureParameterSet *pps)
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
                                          sps, pps);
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

/* 一套 H.264 一帧的入参（照 FFmpeg vulkan_encode_h264.c 的每帧填法：一帧一片，
 * 片头的 direct_spatial_mv_pred_flag 1、num_ref_idx_active_override_flag 0、
 * cabac_init_idc 0、alpha/beta 0，picture info 的 IdrPicFlag 与 primary_pic_type 按帧）。
 * setup 与参考槽的参考信息分成两份：setup_info 是本帧自己的 POC 与帧号，ref_info 是
 * 参考槽的（两者在 P 帧上不同）。 */
struct test_frame {
   VkVideoPictureResourceInfoKHR src;
   VkVideoPictureResourceInfoKHR dpb;
   StdVideoEncodeH264ReferenceInfo setup_info;
   StdVideoEncodeH264ReferenceInfo ref_info;
   VkVideoEncodeH264DpbSlotInfoKHR setup_dpb;
   VkVideoEncodeH264DpbSlotInfoKHR ref_dpb;
   VkVideoReferenceSlotInfoKHR setup;
   VkVideoReferenceSlotInfoKHR ref;
   VkVideoReferenceSlotInfoKHR refs[1];
   StdVideoEncodeH264ReferenceListsInfo ref_lists;
   StdVideoEncodeH264PictureInfo picture;
   StdVideoEncodeH264SliceHeader slice;
   VkVideoEncodeH264NaluSliceInfoKHR slice_entry;
   VkVideoEncodeH264PictureInfoKHR picture_info;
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

   f->setup_dpb = (VkVideoEncodeH264DpbSlotInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_DPB_SLOT_INFO_KHR,
      .pStdReferenceInfo = &f->setup_info,
   };
   f->ref_dpb = (VkVideoEncodeH264DpbSlotInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_DPB_SLOT_INFO_KHR,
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

   f->ref_lists = (StdVideoEncodeH264ReferenceListsInfo){
      .num_ref_idx_l0_active_minus1 = 0,
      .num_ref_idx_l1_active_minus1 = 0,
      .RefPicList0 = { 0 },
      .RefPicList1 = { 0 },
   };

   f->picture = (StdVideoEncodeH264PictureInfo){
      .flags = { .IdrPicFlag = 0, .is_reference = 1 },
      .seq_parameter_set_id = 0,
      .pic_parameter_set_id = 0,
      .idr_pic_id = 0,
      .primary_pic_type = STD_VIDEO_H264_PICTURE_TYPE_P,
      .frame_num = 1,
      .PicOrderCnt = 2,
      .temporal_id = 0,
      .pRefLists = &f->ref_lists,
   };

   f->slice = (StdVideoEncodeH264SliceHeader){
      .flags = { .direct_spatial_mv_pred_flag = 1,
                 .num_ref_idx_active_override_flag = 0 },
      .first_mb_in_slice = 0,
      .slice_type = STD_VIDEO_H264_SLICE_TYPE_P,
      .slice_alpha_c0_offset_div2 = 0,
      .slice_beta_offset_div2 = 0,
      .slice_qp_delta = 0,
      .cabac_init_idc = STD_VIDEO_H264_CABAC_INIT_IDC_0,
      .disable_deblocking_filter_idc =
         STD_VIDEO_H264_DISABLE_DEBLOCKING_FILTER_IDC_ENABLED,
      .pWeightTable = NULL,
   };

   f->slice_entry = (VkVideoEncodeH264NaluSliceInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_NALU_SLICE_INFO_KHR,
      .constantQp = (int32_t)k_venc_dump_qp,
      .pStdSliceHeader = &f->slice,
   };

   f->picture_info = (VkVideoEncodeH264PictureInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_PICTURE_INFO_KHR,
      .pNaluSliceEntries = &f->slice_entry,
      .naluSliceEntryCount = 1,
      .pStdPictureInfo = &f->picture,
   };

   f->info = (VkVideoEncodeInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_INFO_KHR,
      .pNext = &f->picture_info,
      .srcPictureResource = f->src,
      .dstBuffer = (VkBuffer)(uintptr_t)0x5000,
      .dstBufferOffset = 0,
      .dstBufferRange = k_venc_dump_stream_cap,
      .pSetupReferenceSlot = &f->setup,
      .referenceSlotCount = 1,
      .pReferenceSlots = f->refs,
      .precedingExternallyEncodedBytes = 0,
   };
   f->refs[0] = f->ref;
}

/* 一帧的 IDR 标记：picture info 的 IdrPicFlag 与 primary_pic_type、片类型、帧号与
 * POC 都按 IDR 填（FFmpeg 的 vk_enc_h264_update_pic_info 对 IDR 写 frame_num 0）。 */
static void
frame_make_idr(struct test_frame *f)
{
   f->picture.flags.IdrPicFlag = 1;
   f->picture.primary_pic_type = STD_VIDEO_H264_PICTURE_TYPE_IDR;
   f->picture.frame_num = 0;
   f->picture.PicOrderCnt = 0;
   f->slice.slice_type = STD_VIDEO_H264_SLICE_TYPE_I;
   f->setup_info.primary_pic_type = STD_VIDEO_H264_PICTURE_TYPE_IDR;
   f->setup_info.FrameNum = 0;
   f->setup_info.PicOrderCnt = 0;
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

/* 换算块里格式自己的那一份：结构与 panvk_video_enc_h264.c 的
 * struct h264_payload 同一布局（那个结构只在该 .c 里，公共头不带编码
 * 库的类型）。执行单测也按这个形状写；本文件的用例按它读换算的结果。 */
struct h264_payload {
   VENC_H264_EXT_PS ps;
   uint32_t frame_num;
   uint32_t poc;
   uint32_t idr_pic_id;
   uint32_t deblock_idc;
   int32_t deblock_beta;
   int32_t deblock_alpha;

   uint32_t frame_type;
   uint32_t is_reference;
   uint32_t has_setup;
   uint32_t setup_slot;
   uint32_t ref_count;
   uint32_t ref_slot;
   uint32_t ref_frame_num;
   int32_t ref_poc;
   uint32_t ref_info_present;
   uint32_t ref_list0_count;
   int32_t ref_list0_first;
};

static const struct h264_payload *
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

/* ------------------------------------------------------------------ */
/* 1. 就绪位与接点表的装载                                             */
/* ------------------------------------------------------------------ */

/* 向量那一组参数集（定义在第 2 节），本节先用到。 */
static void vector_sps(StdVideoH264SequenceParameterSet *sps);
static void vector_pps(StdVideoH264PictureParameterSet *pps);

static void
test_readiness(void)
{
   StdVideoH264SequenceParameterSet sps;
   StdVideoH264PictureParameterSet pps;
   struct test_objects objects;
   struct panvk_video_session *session;

   /* 编译期的编码就绪位：H.264 与 H.265 两位都已置（H.265 一位已接上它的换算
    * 之后置）。本用例只核 H.264 这一位的装载，两位的报出见 H.265 的换算单测与队列族
    * 单测。 */
   CHECK((PANVK_VIDEO_CODECS_ENC_READY & PANVK_VIDEO_CODEC_ENC_H264) != 0u,
         "the H.264 ready bit is 0 (the encode ready mask is 0x%x)",
         (unsigned)PANVK_VIDEO_CODECS_ENC_READY);
   CHECK((PANVK_VIDEO_CODECS_ENC_READY & PANVK_VIDEO_CODEC_ENC_H265) != 0u,
         "the H.265 ready bit is 0 after its translate exists (mask 0x%x)",
         (unsigned)PANVK_VIDEO_CODECS_ENC_READY);

   vector_sps(&sps);
   vector_pps(&pps);
   objects_create(&objects, 176u, 144u, &sps, &pps);
   if (objects.session == VK_NULL_HANDLE) {
      objects_destroy(&objects);
      return;
   }

   /* 建会话一处按格式装：换算进录制的表，接点进会话的 ops。 */
   session = (struct panvk_video_session *)vk_video_session_from_handle(
      objects.session);
   CHECK(session != NULL && session->enc != NULL,
         "the H.264 session has no encode state");
   if (session != NULL && session->enc != NULL) {
      const struct panvk_video_enc_session *enc = session->enc;

      CHECK(enc->ops == &panvk_video_enc_h264_ops,
            "the H.264 session does not take the H.264 encode ops");
   }
   CHECK(panvk_video_enc_cmd_translate(PANVK_VIDEO_ENC_CODEC_H264) ==
            panvk_video_enc_h264_translate,
         "the recording table does not hold the H.264 translate");

   objects_destroy(&objects);
}

/* ------------------------------------------------------------------ */
/* 2. 开发板向量的往返                                                 */
/* ------------------------------------------------------------------ */

/* 与编码库自写的 SPS、PPS 同一组取值（venc_h264_ps.c 的 ps_from_config、put_sps 与
 * put_pps 写的就是这一组）：向量里的两帧就是这一组参数集写出来的写表。 */
static void
vector_sps(StdVideoH264SequenceParameterSet *sps)
{
   memset(sps, 0, sizeof(*sps));
   sps->profile_idc = (StdVideoH264ProfileIdc)k_venc_dump_profile;
   sps->level_idc = (StdVideoH264LevelIdc)k_venc_dump_level;
   sps->chroma_format_idc = STD_VIDEO_H264_CHROMA_FORMAT_IDC_420;
   sps->seq_parameter_set_id = 0u;
   sps->log2_max_frame_num_minus4 = VENC_H264_LOG2_MAX_FRAME_NUM_MINUS4;
   sps->pic_order_cnt_type = STD_VIDEO_H264_POC_TYPE_0;
   sps->log2_max_pic_order_cnt_lsb_minus4 = VENC_H264_LOG2_MAX_POC_LSB_MINUS4;
   sps->max_num_ref_frames = VENC_H264_MAX_NUM_REF_FRAMES;
   sps->pic_width_in_mbs_minus1 =
      k_venc_dump_width / VENC_H264_DIM_ALIGN - 1u;
   sps->pic_height_in_map_units_minus1 =
      k_venc_dump_height / VENC_H264_DIM_ALIGN - 1u;
   sps->frame_crop_left_offset = 0u;
   sps->frame_crop_right_offset = 0u;
   sps->frame_crop_top_offset = 0u;
   sps->frame_crop_bottom_offset = 0u;
   sps->flags.frame_mbs_only_flag = 1u;
   sps->flags.direct_8x8_inference_flag = 1u;
}

static void
vector_pps(StdVideoH264PictureParameterSet *pps)
{
   memset(pps, 0, sizeof(*pps));
   pps->seq_parameter_set_id = 0u;
   pps->pic_parameter_set_id = 0u;
   pps->num_ref_idx_l0_default_active_minus1 = 0u;
   pps->num_ref_idx_l1_default_active_minus1 = 0u;
   pps->pic_init_qp_minus26 = 0;
   pps->pic_init_qs_minus26 = 0;
   pps->chroma_qp_index_offset = 0;
   pps->second_chroma_qp_index_offset = 0;
   pps->flags.entropy_coding_mode_flag = 0u;
   pps->flags.transform_8x8_mode_flag = 0u;
   pps->flags.constrained_intra_pred_flag = 0u;
   pps->flags.weighted_pred_flag = 0u;
   pps->flags.deblocking_filter_control_present_flag = 1u;
}

/* 与向量同一组的外部参数集：换成这一组时，外部参数集入口与非外部入口写出的写表
 * 逐条相同（venc_h264_ps.c 的 ps_from_config 与 venc_h264_ext_ps 是同一份填写）。 */
static void
vector_ext_ps(VENC_H264_EXT_PS *ps)
{
   memset(ps, 0, sizeof(*ps));
   ps->Profile = (uint32_t)k_venc_dump_profile;
   ps->PocType = 0u;
   ps->Log2MaxFrameNumMinus4 = VENC_H264_LOG2_MAX_FRAME_NUM_MINUS4;
   ps->Log2MaxPocLsbMinus4 = VENC_H264_LOG2_MAX_POC_LSB_MINUS4;
   ps->EntropyCabac = 0u;
   ps->Transform8x8 = 0u;
   ps->ConstrainedIntra = 0u;
   ps->Direct8x8 = 1u;
   ps->NumRefIdxL0 = VENC_H264_REF_IDX_DEFAULT;
   ps->NumRefIdxL1 = VENC_H264_REF_IDX_DEFAULT;
   ps->PicInitQp = VENC_H264_PIC_INIT_QP;
   ps->ChromaQpOffset = 0;
   ps->SecondChromaQpOffset = 0;
   ps->WeightedPred = 0u;
   ps->DeblockPresent = 1u;
   ps->PpsId = 0u;
}

/* 写表接点交回的库出参（与 panvk_video_enc_h264.c 的存储形状相同）。 */
struct pass_block {
   VENC_H264_LAYOUT layout;
   VENC_H264_PS ps;
   VENC_H264_OUT out;
};

/* 一帧的地址与 QP：向量里的那几个（两帧的地址表相同，帧类型与重建帧的索引按帧取）。
 * 码流起点取向量自己的那一个：外部参数集入口的 Stream 就是片 NAL 的起点（参数集由
 * 应用写在它之前），因此写表的码流写起点比向量低 HeaderLen 字节，
 * table_matches_vector 按这一条比。 */
static void
vector_frame_args(struct panvk_video_enc_frame *args, uint32_t frame)
{
   const uint32_t recn_index = k_venc_dump_seq[frame][3];

   memset(args, 0, sizeof(*args));
   args->frame_type = k_venc_dump_frame_type[frame];
   args->qp = k_venc_dump_qp;
   args->non_ref = 0u;
   args->width = k_venc_dump_width;
   args->height = k_venc_dump_height;
   args->src_luma = k_venc_dump_src[0];
   args->src_chroma = k_venc_dump_src[1];
   args->src_stride = k_venc_dump_stride;
   args->recn_write = k_venc_dump_recn[frame][recn_index];
   args->thumb_write = k_venc_dump_thumb[frame][recn_index];
   args->recn_ref = k_venc_dump_recn[frame][recn_index ^ 1u];
   args->thumb_ref = k_venc_dump_thumb[frame][recn_index ^ 1u];
   args->stream = k_venc_dump_stream[frame];
   args->stream_cap = k_venc_dump_stream_cap;
   args->rc_frame = NULL;
}

/* 码流写起点的寄存器（venc_h264_frame.c 的 PUT_ADDR(VENC_580_REG_ADDR_STREAM_START,
 * Stream + HeaderLen)）：外部参数集入口的 HeaderLen 恒 0，向量那一帧的参数集写在缓冲区
 * 开头，因此这一条比向量低 HeaderLen 字节，其余条目逐条相同。 */
#define VENC_580_STREAM_START_REG 0x02BCu

/* 写表与向量的期望写表逐条比：头与条数相同，每条寄存器的偏移与标志相同，取值除码流
 * 写起点那一项之外相同（那一项少 HeaderLen 字节，见上）。返回不同处的条目号，相同
 * 时回 -1。 */
static int32_t
table_diff_entry(const VENC_WTAB_PRIV *priv, uint32_t frame)
{
   const RKG_VID_REG_ENTRY *got = priv->Entry;
   const uint8_t *want = k_venc_dump_table[frame];
   const uint32_t header_bytes = 16u;
   uint32_t i;

   if (priv->Magic != RKG_VID_SUB_PRIV_MAGIC ||
       priv->Version != RKG_VID_SUB_PRIV_VERSION ||
       priv->Unit != VENC_WTAB_UNIT_VEPU580 ||
       priv->Format != VENC_WTAB_FMT_H264E || priv->Flags != 0u ||
       priv->Count != k_venc_dump_entries[frame])
      return 0;

   for (i = 0; i < priv->Count; i++) {
      RKG_VID_REG_ENTRY w;

      memcpy(&w, want + header_bytes + i * sizeof(w), sizeof(w));
      if (got[i].Reg != w.Reg || got[i].Flags != w.Flags)
         return (int32_t)i;
      if (got[i].Reg == VENC_580_STREAM_START_REG) {
         if ((uint64_t)got[i].Value + k_venc_dump_header_len[frame] !=
             (uint64_t)w.Value)
            return (int32_t)i;
      } else if (got[i].Value != w.Value) {
         return (int32_t)i;
      }
   }
   return -1;
}

static void
test_vectors(void)
{
   StdVideoH264SequenceParameterSet sps;
   StdVideoH264PictureParameterSet pps;
   struct test_objects objects;
   struct panvk_video_session *session;
   uint32_t frame;

   vector_sps(&sps);
   vector_pps(&pps);
   objects_create(&objects, k_venc_dump_width, k_venc_dump_height, &sps, &pps);
   if (objects.session == VK_NULL_HANDLE || objects.params == VK_NULL_HANDLE) {
      objects_destroy(&objects);
      return;
   }
   session = (struct panvk_video_session *)vk_video_session_from_handle(
      objects.session);

   for (frame = 0; frame < VENC_DUMP_FRAME_COUNT; frame++) {
      struct test_frame f;
      struct panvk_video_cmd_encode *encode;
      const struct h264_payload *params;
      const struct panvk_video_enc_exec_head *head;
      VENC_H264_EXT_PS want;
      struct panvk_video_enc_frame args;
      struct pass_block pass;
      VENC_WTAB_PRIV priv;
      char why[160];
      int ret;

      frame_init(&f, k_venc_dump_width, k_venc_dump_height);
      if (k_venc_dump_frame_type[frame] == (uint32_t)VENC_FRAME_IDR)
         frame_make_idr(&f);

      /* 序列状态与参考：帧号、POC 与 idr_pic_id 取向量；P 帧的参考是上一帧的 setup
       * 槽（IDR 写槽 0，P 帧写槽 1），参考信息是上一帧的帧号与 POC。 */
      f.picture.frame_num = k_venc_dump_seq[frame][0];
      f.picture.PicOrderCnt = (int32_t)k_venc_dump_seq[frame][1];
      f.picture.idr_pic_id = (uint16_t)k_venc_dump_seq[frame][2];
      f.setup_info.FrameNum = f.picture.frame_num;
      f.setup_info.PicOrderCnt = f.picture.PicOrderCnt;
      f.slice.disable_deblocking_filter_idc =
         (StdVideoH264DisableDeblockingFilterIdc)k_venc_dump_deblock[frame];
      f.slice.slice_alpha_c0_offset_div2 = 0;
      f.slice.slice_beta_offset_div2 = 0;
      if (frame == 0u) {
         f.info.pReferenceSlots = NULL;
         f.info.referenceSlotCount = 0u;
      } else {
         f.setup.slotIndex = 1;
         f.refs[0].slotIndex = 0;
         f.ref_lists.RefPicList0[0] = 0u;
         f.ref_info.primary_pic_type = STD_VIDEO_H264_PICTURE_TYPE_IDR;
         f.ref_info.FrameNum = k_venc_dump_seq[0][0];
         f.ref_info.PicOrderCnt = (int32_t)k_venc_dump_seq[0][1];
      }

      encode = record_frame(&objects, &f);
      CHECK(encode != NULL && !encode->unqualified,
            "frame %u is recorded as unqualified (%s)", frame,
            encode != NULL ? encode->why : "no record");
      if (encode == NULL || encode->unqualified)
         continue;

      params = encode_payload(encode);
      CHECK(params != NULL, "frame %u has no translated block", frame);
      if (params == NULL)
         continue;
      head = panvk_video_enc_translate_head(&encode->translated);

      /* 头的四项：帧类型、NonRef 与 codedExtent 由换算填。 */
      CHECK(head != NULL && head->frame_type == k_venc_dump_frame_type[frame],
            "frame %u head frame type is %u", frame,
            head != NULL ? head->frame_type : 0u);
      CHECK(head != NULL && head->non_ref == 0u, "frame %u head non_ref is %u",
            frame, head != NULL ? head->non_ref : 0u);
      CHECK(head != NULL && head->coded_width == k_venc_dump_width &&
               head->coded_height == k_venc_dump_height,
            "frame %u head extent is %ux%u", frame,
            head != NULL ? head->coded_width : 0u,
            head != NULL ? head->coded_height : 0u);

      /* EXT_PS 与帧字段逐项相同。 */
      vector_ext_ps(&want);
      CHECK(memcmp(&params->ps, &want, sizeof(want)) == 0,
            "frame %u EXT_PS differs from the library's own parameter sets",
            frame);
      CHECK(params->frame_num == k_venc_dump_seq[frame][0] &&
               params->poc == k_venc_dump_seq[frame][1] &&
               params->idr_pic_id == k_venc_dump_seq[frame][2],
            "frame %u frame_num/poc/idr_pic_id are %u/%u/%u", frame,
            params->frame_num, params->poc, params->idr_pic_id);
      CHECK(params->deblock_idc == k_venc_dump_deblock[frame] &&
               params->deblock_alpha == 0 && params->deblock_beta == 0,
            "frame %u deblock fields are %u/%d/%d", frame, params->deblock_idc,
            params->deblock_alpha, params->deblock_beta);

      /* 参考核对：IDR 通过并清空，P 帧的参考是上一帧。 */
      why[0] = '\0';
      CHECK(panvk_video_enc_h264_ops.ref_check(session, params,
                                               payload_size(encode), why,
                                               sizeof(why)) == 0,
            "frame %u is refused by the reference check (%s)", frame, why);

      /* 写表：与向量的期望写表逐字节相同。 */
      vector_frame_args(&args, frame);
      memset(&priv, 0, sizeof(priv));
      memset(&pass, 0, sizeof(pass));
      why[0] = '\0';
      ret = panvk_video_enc_h264_ops.build(
         session, params, payload_size(encode), &args, &priv, sizeof(priv),
         &pass, sizeof(pass), why, sizeof(why));
      CHECK(ret == 0, "frame %u write table is refused (%s)", frame, why);
      if (ret == 0) {
         const int32_t diff = table_diff_entry(&priv, frame);

         CHECK(diff < 0, "frame %u write table differs from the vector at entry "
                         "%d (reg 0x%03x, got 0x%08x)",
               frame, (int)diff,
               diff >= 0 ? priv.Entry[diff].Reg : 0u,
               diff >= 0 ? priv.Entry[diff].Value : 0u);
         CHECK(priv.Count == k_venc_dump_entries[frame] &&
                  pass.out.EntryCount == k_venc_dump_entries[frame],
               "frame %u table holds %u/%u entries, the vector has %u", frame,
               priv.Count, pass.out.EntryCount, k_venc_dump_entries[frame]);
      }

      /* 结果判定：开发板实测的一帧 0xE0A 出参（判定 1、233 字节、QP 和 2970）在
       * 提交之后由结果判定给它字节数；这里只核判定本身通过且字节数与读数相同。 */
      {
         struct panvk_video_enc_pass result;
         VENC_H264_OUT before = pass.out;

         (void)before;
         memset(&result, 0, sizeof(result));
         why[0] = '\0';
         ret = panvk_video_enc_h264_ops.finish(
            session, &pass, sizeof(pass), 1u /* 0x02C 的完成位 */, 233u, 0u,
            k_venc_dump_stream_cap, 2970u, &result, why, sizeof(why));
         CHECK(ret == 0, "frame %u result check is refused (%s)", frame, why);
         if (ret == 0) {
            CHECK(result.bytes == 233u, "frame %u result bytes are %u", frame,
                  result.bytes);
            CHECK(result.qp_sum == 2970u && result.qp_blocks != 0u,
                  "frame %u result QP is %u over %u blocks", frame,
                  result.qp_sum, result.qp_blocks);
         }
      }

      /* 推进参考状态。 */
      panvk_video_enc_h264_ops.ref_update(session, params, payload_size(encode),
                                          &args);
   }

   /* 两帧之后会话的参考状态是第二帧（槽 1、POC 2、帧号 1）。 */
   if (session != NULL && session->enc != NULL) {
      struct panvk_video_enc_session *enc = session->enc;
      struct panvk_video_enc_ref_state *refs = &enc->refs;

      CHECK(refs->count == 1u && refs->slots[0].valid &&
               refs->slots[0].slot_index == 1u && refs->slots[0].poc == 2u &&
               refs->slots[0].frame_num == 1u,
            "the reference state is %u/%u/%u (count %u)", refs->slots[0].valid,
            refs->slots[0].slot_index, refs->slots[0].poc, refs->count);
   }

   objects_destroy(&objects);
}

/* ------------------------------------------------------------------ */
/* 3. 写表缓冲的复用                                                   */
/* ------------------------------------------------------------------ */

/* 执行一侧把同一块 16 KB 的 priv（VENC_WTAB_PRIV）在两遍写表之间复用、只在遍循环
 * 之外清一次（panvk_video_enc_exec.c 写表前的 memset）。依据是编码库的写表入口一进
 * 来就 venc_wtab_init_unit 把整块 16400 字节清 0（venc_wtab.c 的 venc_wtab_init 与
 * venc_wtab_init_unit，venc_h264.c 的 build_table 第一句），第二遍不读第一遍的残留。
 *
 * 这里用库的真接点（ops.build → venc_h264_build_ext）核它：同一块 priv 先写 IDR
 * 帧（表 A）；再把整块涂上 0xA5 的残渣、**不清零**写 P 帧（表 B）；另起一块清零的
 * priv 写同一个 P 帧（表 C）。B 与 C 必须逐字节相同，包括 1341 个条目之外、任何
 * 条目都没写到的字节——只有库自己整块清零才做得到。残渣不能省：A 的条目之外本来
 * 就是 0（调用方先清过），而 P 帧的条目数也是 1341、会覆盖 A 的全部条目，不涂残渣
 * 的话"库清不清零"在 B 与 C 上看不出来。A 与 C 是两帧的表（条目数同为 1341，取值
 * 不同，下面的断言核这一点，避免复用对照成了同一个表自比）。 */
static void
test_priv_reuse(void)
{
   StdVideoH264SequenceParameterSet sps;
   StdVideoH264PictureParameterSet pps;
   struct test_objects objects;
   struct panvk_video_session *session;
   const struct h264_payload *params[VENC_DUMP_FRAME_COUNT];
   uint32_t sizes[VENC_DUMP_FRAME_COUNT];
   struct panvk_video_enc_frame args;
   struct pass_block pass;
   VENC_WTAB_PRIV dirty;
   VENC_WTAB_PRIV fresh;
   VENC_WTAB_PRIV first;
   uint32_t frame;
   char why[160];
   int ret;

   vector_sps(&sps);
   vector_pps(&pps);
   objects_create(&objects, k_venc_dump_width, k_venc_dump_height, &sps, &pps);
   if (objects.session == VK_NULL_HANDLE || objects.params == VK_NULL_HANDLE) {
      objects_destroy(&objects);
      return;
   }
   session = (struct panvk_video_session *)vk_video_session_from_handle(
      objects.session);
   memset(params, 0, sizeof(params));
   memset(sizes, 0, sizeof(sizes));

   /* 两帧照向量的填法各录一遍：帧 0 是 IDR、帧 1 是 P。 */
   for (frame = 0; frame < VENC_DUMP_FRAME_COUNT; frame++) {
      struct test_frame f;
      struct panvk_video_cmd_encode *encode;

      frame_init(&f, k_venc_dump_width, k_venc_dump_height);
      if (k_venc_dump_frame_type[frame] == (uint32_t)VENC_FRAME_IDR)
         frame_make_idr(&f);
      f.picture.frame_num = k_venc_dump_seq[frame][0];
      f.picture.PicOrderCnt = (int32_t)k_venc_dump_seq[frame][1];
      f.picture.idr_pic_id = (uint16_t)k_venc_dump_seq[frame][2];
      f.setup_info.FrameNum = f.picture.frame_num;
      f.setup_info.PicOrderCnt = f.picture.PicOrderCnt;
      f.slice.disable_deblocking_filter_idc =
         (StdVideoH264DisableDeblockingFilterIdc)k_venc_dump_deblock[frame];
      f.slice.slice_alpha_c0_offset_div2 = 0;
      f.slice.slice_beta_offset_div2 = 0;
      if (frame == 0u) {
         f.info.pReferenceSlots = NULL;
         f.info.referenceSlotCount = 0u;
      } else {
         f.setup.slotIndex = 1;
         f.refs[0].slotIndex = 0;
         f.ref_lists.RefPicList0[0] = 0u;
         f.ref_info.primary_pic_type = STD_VIDEO_H264_PICTURE_TYPE_IDR;
         f.ref_info.FrameNum = k_venc_dump_seq[0][0];
         f.ref_info.PicOrderCnt = (int32_t)k_venc_dump_seq[0][1];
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
   vector_frame_args(&args, 0u);
   args.frame_type = params[0]->frame_type;
   why[0] = '\0';
   ret = panvk_video_enc_h264_ops.build(
      session, params[0], sizes[0], &args, &dirty, sizeof(dirty), &pass,
      sizeof(pass), why, sizeof(why));
   CHECK(ret == 0, "the reuse case IDR write table is refused (%s)", why);
   first = dirty;

   /* B：整块涂成 0xA5 的残渣，不清零，写 P 帧。 */
   memset(&dirty, 0xA5, sizeof(dirty));
   memset(&pass, 0, sizeof(pass));
   vector_frame_args(&args, 1u);
   args.frame_type = params[1]->frame_type;
   why[0] = '\0';
   ret = panvk_video_enc_h264_ops.build(
      session, params[1], sizes[1], &args, &dirty, sizeof(dirty), &pass,
      sizeof(pass), why, sizeof(why));
   CHECK(ret == 0, "the reused table's P write table is refused (%s)", why);

   /* C：清零的另一块 priv 写同一个 P 帧。 */
   memset(&fresh, 0, sizeof(fresh));
   memset(&pass, 0, sizeof(pass));
   why[0] = '\0';
   ret = panvk_video_enc_h264_ops.build(
      session, params[1], sizes[1], &args, &fresh, sizeof(fresh), &pass,
      sizeof(pass), why, sizeof(why));
   CHECK(ret == 0, "the fresh table's P write table is refused (%s)", why);

   /* B 与 C 逐字节相同：库进写表入口就把 16400 字节整块清零，残渣没有一个字节
    * 活到第二遍。 */
   CHECK(memcmp(&dirty, &fresh, sizeof(fresh)) == 0,
         "the 16 KB table reused without clearing differs from a fresh one");

   /* A 与 C 是两帧的表：取值不同（条目数同为 1341）。没有差异就说明上面比的是同
    * 一个表。 */
   CHECK(memcmp(&first, &fresh, sizeof(fresh)) != 0,
         "the IDR and P write tables are identical, so the reuse case compares "
         "a table with itself");

   objects_destroy(&objects);
}

/* ------------------------------------------------------------------ */
/* 4. FFmpeg 的每帧填法与 POC 序列                                     */
/* ------------------------------------------------------------------ */

/* 8.2.1.1 的 POC 推导（逐帧、无 MMCO5）：本帧的 POC 是 msb 加 pic_order_cnt_lsb，msb
 * 按上一张参考帧的低位与本帧低位之差加或减一圈。 */
static int32_t
poc_from_lsb(const uint32_t *lsb, uint32_t count, uint32_t max_lsb,
             uint32_t index)
{
   int32_t prev_msb = 0;
   uint32_t prev_lsb = 0;
   int32_t poc = 0;
   uint32_t i;

   for (i = 0; i <= index; i++) {
      int32_t msb = prev_msb;

      if (i == 0u) {
         msb = 0;
      } else if (lsb[i] < prev_lsb && prev_lsb - lsb[i] >= max_lsb / 2u) {
         msb = prev_msb + (int32_t)max_lsb;
      } else if (lsb[i] > prev_lsb && lsb[i] - prev_lsb > max_lsb / 2u) {
         msb = prev_msb - (int32_t)max_lsb;
      }
      poc = msb + (int32_t)lsb[i];
      prev_msb = msb;
      prev_lsb = lsb[i];
   }
   return poc;
}

/* FFmpeg 的每帧填法：IDR 加 29 个 P（GOP 30），显示序号 d 的 POC 是 2d（POC 类型 2
 * 时乘 2，算式见 vulkan_encode_h264.c），帧号是 d 按 MaxFrameNum 回绕（SPS 的
 * log2_max_frame_num_minus4 为 0，MaxFrameNum 16）。参数集的 POC 类型 2 不被覆盖：换算
 * 给库 PocType 2 与库的低位宽 12（硬件的过渡片头按 16 位写 POC 低位，结果判定之后改写
 * 成类型 2 的片头，见 test_poc2_rewrite），换算块头的 slice_rewrite 为 1。 */
#define FFMPEG_FRAMES 30u
#define FFMPEG_GOP    30u

static void
test_ffmpeg_poc(void)
{
   StdVideoH264SequenceParameterSet sps;
   StdVideoH264PictureParameterSet pps;
   struct test_objects objects;
   struct panvk_video_session *session;
   struct vk_video_session_parameters *vk_params;
   uint32_t lsb[FFMPEG_FRAMES];
   uint32_t frame;
   uint32_t max_lsb;

   memset(&sps, 0, sizeof(sps));
   sps.profile_idc = STD_VIDEO_H264_PROFILE_IDC_BASELINE;
   sps.level_idc = STD_VIDEO_H264_LEVEL_IDC_1_1;
   sps.chroma_format_idc = STD_VIDEO_H264_CHROMA_FORMAT_IDC_420;
   sps.seq_parameter_set_id = 0u;
   sps.log2_max_frame_num_minus4 = 0u;
   sps.pic_order_cnt_type = STD_VIDEO_H264_POC_TYPE_2;
   sps.log2_max_pic_order_cnt_lsb_minus4 = 0u;
   sps.max_num_ref_frames = 2u;
   sps.pic_width_in_mbs_minus1 = 176u / VENC_H264_DIM_ALIGN - 1u;
   sps.pic_height_in_map_units_minus1 = 144u / VENC_H264_DIM_ALIGN - 1u;
   sps.flags.frame_mbs_only_flag = 1u;
   sps.flags.direct_8x8_inference_flag = 1u;
   vector_pps(&pps);

   objects_create(&objects, 176u, 144u, &sps, &pps);
   if (objects.session == VK_NULL_HANDLE || objects.params == VK_NULL_HANDLE) {
      objects_destroy(&objects);
      return;
   }
   session = (struct panvk_video_session *)vk_video_session_from_handle(
      objects.session);

   /* 覆盖之后的 SPS：POC 类型 2 与低位宽 0 都不改（类型 2 的 SPS 不带低位宽）。 */
   vk_params = vk_video_session_parameters_from_handle(objects.params);
   CHECK(vk_params != NULL && vk_params->h264_enc.h264_sps_count == 1u,
         "the parameters object holds no SPS");
   if (vk_params == NULL || vk_params->h264_enc.h264_sps_count != 1u) {
      objects_destroy(&objects);
      return;
   }
   CHECK(vk_params->h264_enc.h264_sps[0].base.pic_order_cnt_type ==
            STD_VIDEO_H264_POC_TYPE_2 &&
            vk_params->h264_enc.h264_sps[0].base
                  .log2_max_pic_order_cnt_lsb_minus4 == 0u,
         "the override changed the POC type 2 SPS (type %d, lsb %u)",
         (int)vk_params->h264_enc.h264_sps[0].base.pic_order_cnt_type,
         vk_params->h264_enc.h264_sps[0].base.log2_max_pic_order_cnt_lsb_minus4);
   max_lsb = 1u << (VENC_H264_LOG2_MAX_POC_LSB_MINUS4 + 4u); /* 硬件的过渡片头 */

   for (frame = 0; frame < FFMPEG_FRAMES; frame++) {
      const uint32_t display_order = frame; /* 全是参考帧，帧号等于显示序号 */
      const int32_t want_poc = 2 * (int32_t)display_order;
      struct test_frame f;
      struct panvk_video_cmd_encode *encode;
      const struct h264_payload *params;
      struct panvk_video_enc_frame args;
      struct pass_block pass;
      VENC_WTAB_PRIV priv;
      char why[160];
      int ret;

      frame_init(&f, 176u, 144u);
      if (frame == 0u)
         frame_make_idr(&f);
      f.picture.frame_num = display_order % 16u;
      f.picture.PicOrderCnt = want_poc;
      f.picture.idr_pic_id = 0u;
      f.setup_info.FrameNum = f.picture.frame_num;
      f.setup_info.PicOrderCnt = want_poc;
      f.setup.slotIndex = (int32_t)(frame % 2u);
      if (frame != 0u) {
         f.refs[0].slotIndex = (int32_t)((frame - 1u) % 2u);
         f.ref_lists.RefPicList0[0] = (uint8_t)((frame - 1u) % 2u);
         /* 参考信息按参考帧自己的片类型写：第 1 帧参考的是 IDR，其后都参考 P 帧
          * （核对不比这一项，但真实输入要自洽）。 */
         f.ref_info.primary_pic_type = frame == 1u
                                          ? STD_VIDEO_H264_PICTURE_TYPE_IDR
                                          : STD_VIDEO_H264_PICTURE_TYPE_P;
         f.ref_info.FrameNum = (frame - 1u) % 16u;
         f.ref_info.PicOrderCnt = 2 * (int32_t)(frame - 1u);
      } else {
         f.info.pReferenceSlots = NULL;
         f.info.referenceSlotCount = 0u;
      }

      encode = record_frame(&objects, &f);
      CHECK(encode != NULL && !encode->unqualified,
            "frame %u is recorded as unqualified (%s)", frame,
            encode != NULL ? encode->why : "no record");
      if (encode == NULL || encode->unqualified)
         continue;
      params = encode_payload(encode);
      CHECK(params != NULL &&
               params->ps.Log2MaxPocLsbMinus4 == VENC_H264_LOG2_MAX_POC_LSB_MINUS4 &&
               params->ps.PocType == 2u,
            "frame %u EXT_PS keeps POC type %u with %u bits", frame,
            params != NULL ? params->ps.PocType : 0u,
            params != NULL ? params->ps.Log2MaxPocLsbMinus4 : 0u);
      if (params == NULL)
         continue;
      {
         const struct panvk_video_enc_exec_head *head =
            panvk_video_enc_translate_head(&encode->translated);

         CHECK(head != NULL && head->slice_rewrite == 1u &&
                  head->enc_width == 176u && head->enc_height == 144u,
               "frame %u head asks slice rewrite %u, coded size %ux%u", frame,
               head != NULL ? head->slice_rewrite : 0u,
               head != NULL ? head->enc_width : 0u,
               head != NULL ? head->enc_height : 0u);
      }

      /* 换算给库的 Poc 是应用给的完整 POC（类型 2 时的显示序号乘 2）。 */
      CHECK((int32_t)params->poc == want_poc,
            "frame %u Poc is %d, FFmpeg gives %d", frame, (int32_t)params->poc,
            want_poc);

      /* 片头的 pic_order_cnt_lsb 取 POC 的低位：写表之后库的出参给出它。 */
      vector_frame_args(&args, 0u);
      args.frame_type = params->frame_type;
      args.qp = k_venc_dump_qp;
      memset(&priv, 0, sizeof(priv));
      memset(&pass, 0, sizeof(pass));
      why[0] = '\0';
      ret = panvk_video_enc_h264_ops.build(
         session, params, payload_size(encode), &args, &priv, sizeof(priv),
         &pass, sizeof(pass), why, sizeof(why));
      CHECK(ret == 0, "frame %u write table is refused (%s)", frame, why);
      if (ret != 0)
         continue;
      CHECK(pass.out.Slice.PocLsb == (uint32_t)want_poc % max_lsb,
            "frame %u slice pic_order_cnt_lsb is %u, want %u", frame,
            pass.out.Slice.PocLsb, (uint32_t)want_poc % max_lsb);
      lsb[frame] = pass.out.Slice.PocLsb;

      why[0] = '\0';
      CHECK(panvk_video_enc_h264_ops.ref_check(session, params,
                                               payload_size(encode), why,
                                               sizeof(why)) == 0,
            "frame %u is refused by the reference check (%s)", frame, why);
      panvk_video_enc_h264_ops.ref_update(session, params, payload_size(encode),
                                          &args);
   }

   /* 按 8.2.1.1 解出的 POC 序列与参考脚本第 4 节第一例相同：0、2、…、58。 */
   for (frame = 0; frame < FFMPEG_FRAMES; frame++) {
      const int32_t got = poc_from_lsb(lsb, FFMPEG_FRAMES, max_lsb, frame);

      CHECK(got == 2 * (int32_t)frame, "frame %u decodes to POC %d, want %d",
            frame, got, 2 * (int32_t)frame);
   }

   objects_destroy(&objects);
}

/* ------------------------------------------------------------------ */
/* 5. 参考核对：参考脚本第 6 节的 A～F 六组与 FFmpeg 取槽的 G 组       */
/* ------------------------------------------------------------------ */

/* 一组用例：名字与逐帧的期望结论（"ok" 或 "reject"，按空格分开）。 */
struct ref_case {
   const char *name;
   const char *want;
};

/* 脚本第 6 节的 A～F 六组（H.264 一列）与 FFmpeg 取槽次序的 G 组。 */
static const struct ref_case ref_cases[] = {
   { "A alternate slots", "ok ok ok ok" },
   { "B non-ref with setup", "ok ok ok ok" },
   { "C stale reference", "ok ok reject" },
   { "D P before IDR", "reject" },
   { "E ref poc differs", "ok reject" },
   { "F skip back one", "ok ok reject ok" },
   { "G FFmpeg slot rotation", "ok ok ok ok ok ok" },
};

/* 七组的逐帧输入。A 到 F 与脚本的 SEQ 逐项相同，槽号取 0 或 1（脚本的 F 组第 3 帧
 * 写 2，这里换成 0——该帧在参考槽与 POC 上本来就核不过，结论不变）。
 *
 * G 组按 FFmpeg 的 Vulkan 编码器的取槽次序：每帧发出时占第一个空槽，帧不再被参考且
 * 已取回结果时放回（libavcodec/vulkan_encode.c 的 vulkan_encode_issue 与
 * vulkan_encode_free_pic，hw_base_encode.c 的 hw_base_encode_clear_old）。只编 P 帧、
 * async_depth 取缺省 2 时同时占住 4 个槽，槽号依次是 0、1、2、3，第 5 帧起回到 0；
 * POC 按 FFmpeg 的 H.264 写法逐帧加 2，每个 P 帧参考上一帧。 */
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
   /* B non-ref with setup：第 2 帧不作参考，照样给 setup 槽 1（VUID-08377：有 DPB
    * 槽的会话每帧都给 setup 槽；槽不被激活，最近一个参考帧仍是 IDR）。 */
   { { true, 0, true, 0, -1, 0 },
     { false, 1, false, 2, 0, 0 },
     { false, 1, true, 4, 0, 0 },
     { false, 0, true, 6, 1, 4 } },
   /* C stale reference */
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
     { false, 1, true, 2, 0, 0 },
     { false, 2, true, 4, 1, 2 },
     { false, 3, true, 6, 2, 4 },
     { false, 0, true, 8, 3, 6 },
     { false, 1, true, 10, 0, 8 } },
};

/* 每组唯一的拒绝落在哪一帧、哪个字段（A、B、G 三组没有拒绝）。字段名与核对里写出的
 * 那一项相同。核对分两段、按这一项接一项比：先 h264_ref_check 的会话与本帧一侧——
 * referenceState → pSetupReferenceSlot → num_ref_idx_l0_active_minus1 →
 * RefPicList0[0]；再 h264_ref_matches 的参考三项——referenceSlotCount →
 * pStdReferenceInfo → referenceSlotIndex → referencePicOrderCnt →
 * referenceFrameNum。因此 C、F 两组"参考槽过期"的输入先落在 RefPicList0[0] 上
 * （应用的参考槽与它自己的列表第一项同时指向旧槽，会话记的槽号不同，列表项比参考
 * 槽号早比）；referenceSlotIndex 单独的拒绝另有一条用例（test_rejects 的 6c）。 */
static const struct {
   uint32_t frame;
   const char *field;
} ref_reject[] = {
   { 0u, NULL },
   { 0u, NULL },
   { 2u, "RefPicList0[0]" },
   { 0u, "referenceState" },
   { 1u, "referencePicOrderCnt" },
   { 2u, "RefPicList0[0]" },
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
   StdVideoH264SequenceParameterSet sps;
   StdVideoH264PictureParameterSet pps;
   struct test_objects objects;
   struct panvk_video_session *session;
   struct panvk_video_enc_session *enc;
   uint32_t group;

   vector_sps(&sps);
   vector_pps(&pps);
   objects_create(&objects, k_venc_dump_width, k_venc_dump_height, &sps, &pps);
   if (objects.session == VK_NULL_HANDLE || objects.params == VK_NULL_HANDLE) {
      objects_destroy(&objects);
      return;
   }
   session = (struct panvk_video_session *)vk_video_session_from_handle(
      objects.session);
   enc = session->enc;
   CHECK(enc != NULL, "the H.264 reference case session has no encode state");
   if (enc == NULL) {
      objects_destroy(&objects);
      return;
   }

   for (group = 0; group < sizeof(ref_cases) / sizeof(ref_cases[0]); group++) {
      const uint32_t count = ref_frame_count[group];
      int32_t last_ref = -1; /* 会话里最近一个参考帧的下标（-1 = 还没有） */
      bool last_ref_idr = false; /* 最近一个参考帧是不是 IDR（参考信息的片类型） */
      uint32_t frame;

      /* 每组从 RESET 之后的状态开始（会话的参考状态为空）。 */
      panvk_video_enc_session_lock(session);
      panvk_video_enc_session_reset(session);
      panvk_video_enc_session_unlock(session);

      for (frame = 0; frame < count; frame++) {
         struct test_frame f;
         struct panvk_video_cmd_encode *encode;
         const struct h264_payload *params;
         struct panvk_video_enc_frame args;
         struct panvk_video_enc_ref_state before;
         struct panvk_video_enc_ref_state after;
         char why[160];
         bool ok;
         bool want_ok;
         int ret;

         frame_init(&f, k_venc_dump_width, k_venc_dump_height);
         if (ref_frames[group][frame].idr)
            frame_make_idr(&f);
         f.picture.frame_num = frame;
         f.picture.PicOrderCnt = ref_frames[group][frame].poc;
         f.picture.flags.is_reference = ref_frames[group][frame].is_ref ? 1u : 0u;
         f.setup_info.FrameNum = f.picture.frame_num;
         f.setup_info.PicOrderCnt = f.picture.PicOrderCnt;
         f.setup.slotIndex = ref_frames[group][frame].setup;
         f.info.pSetupReferenceSlot =
            ref_frames[group][frame].setup >= 0 ? &f.setup : NULL;
         if (ref_frames[group][frame].ref_slot >= 0) {
            /* 参考的帧号取自会话里"最近一个参考帧"：组内的帧号等于下标，最近一个
             * 参考帧由下面通过的那些帧推进（核不过的帧不改状态，与脚本的跟踪一致）。 */
            f.refs[0].slotIndex = ref_frames[group][frame].ref_slot;
            f.ref_lists.RefPicList0[0] =
               (uint8_t)ref_frames[group][frame].ref_slot;
            f.ref_info.primary_pic_type = last_ref_idr
                                             ? STD_VIDEO_H264_PICTURE_TYPE_IDR
                                             : STD_VIDEO_H264_PICTURE_TYPE_P;
            f.ref_info.FrameNum = last_ref >= 0 ? (uint32_t)last_ref : 0u;
            f.ref_info.PicOrderCnt = ref_frames[group][frame].ref_poc;
         } else {
            f.info.pReferenceSlots = NULL;
            f.info.referenceSlotCount = 0u;
         }

         encode = record_frame(&objects, &f);
         CHECK(encode != NULL && !encode->unqualified,
               "%s frame %u is recorded as unqualified (%s)", ref_cases[group].name,
               frame, encode != NULL ? encode->why : "no record");
         if (encode == NULL || encode->unqualified)
            continue;
         params = encode_payload(encode);
         if (params == NULL)
            continue;

         /* 拒绝不许动状态：核对前后整份 refs 逐字节相同。 */
         before = enc->refs;
         why[0] = '\0';
         ret = panvk_video_enc_h264_ops.ref_check(session, params,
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
            panvk_video_enc_h264_ops.ref_update(session, params,
                                                payload_size(encode), &args);
            if (ref_frames[group][frame].is_ref) {
               last_ref = (int32_t)frame;
               last_ref_idr = ref_frames[group][frame].idr;
            }
         }
      }
   }

   objects_destroy(&objects);
}

/* ------------------------------------------------------------------ */
/* 6. 拒绝与未定取值                                                   */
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

static void
test_rejects(void)
{
   StdVideoH264SequenceParameterSet sps;
   StdVideoH264PictureParameterSet pps;
   struct test_objects objects;

   vector_sps(&sps);
   vector_pps(&pps);
   objects_create(&objects, 176u, 144u, &sps, &pps);
   if (objects.session == VK_NULL_HANDLE || objects.params == VK_NULL_HANDLE) {
      objects_destroy(&objects);
      return;
   }

   /* 1. SPS 的宽与 codedExtent 不符（SPS 写 176，帧给 192）。 */
   {
      struct test_frame f;

      frame_init(&f, 192u, 144u);
      frame_make_idr(&f);
      check_rejected(&f, &objects, "pic_width_in_mbs_minus1",
                     "the SPS width differs from codedExtent");
   }

   /* 2. 未定的 picture type 与非 IDR 的 I、B（录制一段已判的三种）。 */
   {
      struct test_frame f;

      frame_init(&f, 176u, 144u);
      f.picture.primary_pic_type = STD_VIDEO_H264_PICTURE_TYPE_INVALID;
      check_rejected(&f, &objects, "primary_pic_type",
                     "the picture type is INVALID");

      frame_init(&f, 176u, 144u);
      f.picture.primary_pic_type = STD_VIDEO_H264_PICTURE_TYPE_I;
      f.slice.slice_type = STD_VIDEO_H264_SLICE_TYPE_I;
      check_rejected(&f, &objects, "primary_pic_type",
                     "an I picture that is not IDR");

      frame_init(&f, 176u, 144u);
      f.picture.primary_pic_type = STD_VIDEO_H264_PICTURE_TYPE_B;
      f.slice.slice_type = STD_VIDEO_H264_SLICE_TYPE_B;
      check_rejected(&f, &objects, "primary_pic_type", "a B picture");
   }

   /* 3. IDR 而 IdrPicFlag 为 0（primary_pic_type 与 IdrPicFlag 自相矛盾）。 */
   {
      struct test_frame f;

      frame_init(&f, 176u, 144u);
      f.picture.primary_pic_type = STD_VIDEO_H264_PICTURE_TYPE_IDR;
      f.picture.flags.IdrPicFlag = 0u;
      check_rejected(&f, &objects, "IdrPicFlag",
                     "an IDR picture without IdrPicFlag");
   }

   /* 3b. IDR 而 is_reference 为 0（7.4.1：IDR 片一定是参考片）。执行一侧对 IDR 强制
    * NonRef 为 0，写出的片头也是参考片；不拒绝的话参考状态会按 is_reference 不记它，
    * 与解码端分岔。 */
   {
      struct test_frame f;

      frame_init(&f, 176u, 144u);
      frame_make_idr(&f);
      f.picture.flags.is_reference = 0u;
      check_rejected(&f, &objects, "is_reference",
                     "an IDR picture marked as not used for reference");
   }

   /* 3c. 槽号越出会话的 [0, maxDpbSlots)（VUID-vkCmdEncodeVideoKHR-pEncodeInfo-08213、
    * slotIndex-08217）：会话按能力建，maxDpbSlots 是 PANVK_VIDEO_ENC_MAX_DPB_SLOTS（16）。
    * setup 槽 16、参考槽 16 与参考槽 -1 各一帧，录制时拒绝，原因写字段、取值与范围；
    * 槽 15 是最后一个合法槽，仍然录下。 */
   {
      struct test_frame f;
      char want[96];

      frame_init(&f, 176u, 144u);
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

      frame_init(&f, 176u, 144u);
      f.refs[0].slotIndex = (int32_t)PANVK_VIDEO_ENC_MAX_DPB_SLOTS;
      snprintf(want, sizeof(want),
               "pReferenceSlots[0].slotIndex value=%u; the slot is outside "
               "[0, %u)",
               (unsigned)PANVK_VIDEO_ENC_MAX_DPB_SLOTS,
               (unsigned)PANVK_VIDEO_ENC_MAX_DPB_SLOTS);
      check_rejected(&f, &objects, want,
                     "the reference slot equals maxDpbSlots");

      frame_init(&f, 176u, 144u);
      f.refs[0].slotIndex = -1;
      check_rejected(&f, &objects, "pReferenceSlots[0].slotIndex value=-1",
                     "a negative reference slot");

      frame_init(&f, 176u, 144u);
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

   /* 4. 未定的 profile_idc：覆盖不改它，写表时库按 profile 拒（原因写 profile）。 */
   {
      StdVideoH264SequenceParameterSet bad = sps;
      VkVideoSessionParametersKHR bad_params;

      bad.profile_idc = STD_VIDEO_H264_PROFILE_IDC_INVALID;
      bad_params = params_object_create(objects.device, objects.session, &bad,
                                        &pps);
      if (bad_params != VK_NULL_HANDLE) {
         struct test_frame f;
         struct panvk_video_cmd_encode *encode;
         const struct h264_payload *params;
         struct panvk_video_enc_frame args;
         struct pass_block pass;
         VENC_WTAB_PRIV priv;
         char why[160];
         int ret;

         frame_init(&f, 176u, 144u);
         frame_make_idr(&f);
         f.info.pReferenceSlots = NULL;
         f.info.referenceSlotCount = 0u;

         /* 这一帧要用这一份参数对象：录制的会话与参数对象在同一台最小设备上。 */
         {
            struct test_objects bad_objects = objects;

            bad_objects.params = bad_params;
            encode = record_frame(&bad_objects, &f);
         }
         CHECK(encode != NULL && !encode->unqualified,
               "the INVALID profile is refused when recording (%s)",
               encode != NULL ? encode->why : "no record");
         params = encode_payload(encode);
         if (params != NULL) {
            vector_frame_args(&args, 0u);
            args.frame_type = params->frame_type;
            memset(&priv, 0, sizeof(priv));
            memset(&pass, 0, sizeof(pass));
            why[0] = '\0';
            ret = panvk_video_enc_h264_ops.build(
               NULL, params, payload_size(encode), &args, &priv, sizeof(priv),
               &pass, sizeof(pass), why, sizeof(why));
            CHECK(ret != 0 && strstr(why, "profile") != NULL,
                  "the INVALID profile is not refused by the write table (%s)",
                  why);
         }
         panvk_DestroyVideoSessionParametersKHR(objects.device, bad_params, NULL);
      }
   }

   /* 5. 未定的 level_idc：level 由库按宏块数算，不进写表（与有效值写出同一张表）。 */
   {
      StdVideoH264SequenceParameterSet bad = sps;
      VkVideoSessionParametersKHR bad_params;

      bad.level_idc = STD_VIDEO_H264_LEVEL_IDC_INVALID;
      bad_params = params_object_create(objects.device, objects.session, &bad,
                                        &pps);
      if (bad_params != VK_NULL_HANDLE) {
         struct test_frame f;
         struct panvk_video_cmd_encode *encode;
         const struct h264_payload *params;
         struct panvk_video_enc_frame args;
         struct pass_block pass;
         VENC_WTAB_PRIV priv;
         char why[160];

         frame_init(&f, 176u, 144u);
         frame_make_idr(&f);
         f.info.pReferenceSlots = NULL;
         f.info.referenceSlotCount = 0u;
         {
            struct test_objects bad_objects = objects;

            bad_objects.params = bad_params;
            encode = record_frame(&bad_objects, &f);
         }
         params = encode_payload(encode);
         CHECK(encode != NULL && !encode->unqualified && params != NULL,
               "the INVALID level is refused when recording (%s)",
               encode != NULL ? encode->why : "no record");
         if (params != NULL) {
            VENC_H264_EXT_PS want;

            vector_ext_ps(&want);
            CHECK(memcmp(&params->ps, &want, sizeof(want)) == 0,
                  "the INVALID level changed the EXT_PS (level is the "
                  "library's own)");
            vector_frame_args(&args, 0u);
            args.frame_type = params->frame_type;
            memset(&priv, 0, sizeof(priv));
            memset(&pass, 0, sizeof(pass));
            why[0] = '\0';
            CHECK(panvk_video_enc_h264_ops.build(
                     NULL, params, payload_size(encode), &args, &priv,
                     sizeof(priv), &pass, sizeof(pass), why, sizeof(why)) == 0,
                  "the INVALID level changed the write table (%s)", why);
         }
         panvk_DestroyVideoSessionParametersKHR(objects.device, bad_params, NULL);
      }
   }

   /* 6. 参考：P 帧没有参考（状态为空）与 RefPicList0[0] 与参考槽不同。 */
   {
      struct test_frame f;
      struct panvk_video_cmd_encode *encode;
      const struct h264_payload *params;
      struct panvk_video_enc_ref_state before;
      struct panvk_video_enc_ref_state after;
      struct panvk_video_session *session;
      struct panvk_video_enc_session *enc;
      char why[160];

      session = (struct panvk_video_session *)vk_video_session_from_handle(
         objects.session);
      enc = session->enc;
      CHECK(enc != NULL, "the reject case session has no encode state");
      if (enc == NULL) {
         objects_destroy(&objects);
         return;
      }
      panvk_video_enc_session_lock(session);
      panvk_video_enc_session_reset(session);
      panvk_video_enc_session_unlock(session);

      frame_init(&f, 176u, 144u);
      f.picture.frame_num = 1u;
      f.picture.PicOrderCnt = 2;
      f.setup.slotIndex = 1;
      f.refs[0].slotIndex = 0;
      f.ref_lists.RefPicList0[0] = 0u;
      f.ref_info.FrameNum = 0u;
      f.ref_info.PicOrderCnt = 0;
      encode = record_frame(&objects, &f);
      params = encode_payload(encode);
      CHECK(params != NULL, "the first P frame has no translated block");
      if (params != NULL) {
         before = enc->refs;
         why[0] = '\0';
         CHECK(panvk_video_enc_h264_ops.ref_check(session, params,
                                                  payload_size(encode), why,
                                                  sizeof(why)) != 0,
               "a P frame without any reference is accepted");
         after = enc->refs;
         CHECK(memcmp(&before, &after, sizeof(before)) == 0,
               "the rejected P frame changed the reference state");
         CHECK(strstr(why, "referenceState") != NULL,
               "the reason for the missing reference is \"%s\"", why);
      }

      /* 先让一个 IDR 成为参考，再给 P 帧一个不同的 RefPicList0[0]。 */
      {
         struct test_frame idr;
         struct panvk_video_cmd_encode *idr_encode;
         const struct h264_payload *idr_params;
         struct panvk_video_enc_frame args;

         frame_init(&idr, 176u, 144u);
         frame_make_idr(&idr);
         idr.info.pReferenceSlots = NULL;
         idr.info.referenceSlotCount = 0u;
         idr_encode = record_frame(&objects, &idr);
         idr_params = encode_payload(idr_encode);
         CHECK(idr_params != NULL, "the IDR has no translated block");
         if (idr_params != NULL) {
            before = enc->refs;
            why[0] = '\0';
            CHECK(panvk_video_enc_h264_ops.ref_check(
                     session, idr_params, payload_size(idr_encode), why,
                     sizeof(why)) == 0,
                  "the IDR is refused (%s)", why);
            /* 核对（第 4 步）不动状态：清空在 ref_update 里（第 13 步）。 */
            after = enc->refs;
            CHECK(memcmp(&before, &after, sizeof(before)) == 0,
                  "the reference check cleared the state before the frame was "
                  "committed");
            memset(&args, 0, sizeof(args));
            args.frame_type = idr_params->frame_type;
            panvk_video_enc_h264_ops.ref_update(session, idr_params,
                                                payload_size(idr_encode), &args);
         }
      }

      /* 参考槽与状态一致（槽 0），但应用给的缺省列表第一项不是它：核不过。 */
      f.refs[0].slotIndex = 0;
      f.ref_lists.RefPicList0[0] = 1u;
      f.info.pReferenceSlots = f.refs;
      encode = record_frame(&objects, &f);
      params = encode_payload(encode);
      CHECK(params != NULL, "the mismatching P frame has no translated block");
      if (params != NULL) {
         before = enc->refs;
         why[0] = '\0';
         CHECK(panvk_video_enc_h264_ops.ref_check(session, params,
                                                  payload_size(encode), why,
                                                  sizeof(why)) != 0,
               "a default list entry that is not the reference slot is accepted");
         after = enc->refs;
         CHECK(memcmp(&before, &after, sizeof(before)) == 0,
               "the rejected list entry changed the reference state");
         CHECK(strstr(why, "RefPicList0[0]") != NULL,
               "the reason for the wrong list entry is \"%s\"", why);
      }

      /* 6b. IDR 带参考槽：核不过，原因写 referenceSlotCount，状态不动。 */
      {
         struct test_frame idr;
         struct panvk_video_cmd_encode *idr_encode;
         const struct h264_payload *idr_params;

         frame_init(&idr, 176u, 144u);
         frame_make_idr(&idr);
         idr.info.referenceSlotCount = 1u;
         idr_encode = record_frame(&objects, &idr);
         idr_params = encode_payload(idr_encode);
         CHECK(idr_params != NULL, "the IDR with a reference has no block");
         if (idr_params != NULL) {
            before = enc->refs;
            why[0] = '\0';
            CHECK(panvk_video_enc_h264_ops.ref_check(
                     session, idr_params, payload_size(idr_encode), why,
                     sizeof(why)) != 0,
                  "an IDR that carries a reference is accepted");
            after = enc->refs;
            CHECK(memcmp(&before, &after, sizeof(before)) == 0,
                  "the rejected IDR changed the reference state");
            CHECK(strstr(why, "referenceSlotCount") != NULL,
                  "the reason for the IDR reference is \"%s\"", why);
         }
      }

      /* 6c. 参考槽号与状态不同（槽 1 对状态槽 0），缺省列表第一项却是状态槽：
       * 列表项那一步放行，拒绝落在 referenceSlotIndex。 */
      {
         struct test_frame g;
         struct panvk_video_cmd_encode *g_encode;
         const struct h264_payload *g_params;

         frame_init(&g, 176u, 144u);
         g.picture.frame_num = 2u;
         g.picture.PicOrderCnt = 4;
         g.setup.slotIndex = 1;
         g.setup_info.FrameNum = 2u;
         g.setup_info.PicOrderCnt = 4;
         g.refs[0].slotIndex = 1;
         g.ref_lists.RefPicList0[0] = 0u; /* 与状态槽相同 */
         g.ref_info.FrameNum = 0u;
         g.ref_info.PicOrderCnt = 0;
         g_encode = record_frame(&objects, &g);
         g_params = encode_payload(g_encode);
         CHECK(g_params != NULL, "the wrong-slot P frame has no block");
         if (g_params != NULL) {
            before = enc->refs;
            why[0] = '\0';
            CHECK(panvk_video_enc_h264_ops.ref_check(
                     session, g_params, payload_size(g_encode), why,
                     sizeof(why)) != 0,
                  "a reference slot other than the state slot is accepted");
            after = enc->refs;
            CHECK(memcmp(&before, &after, sizeof(before)) == 0,
                  "the rejected reference slot changed the reference state");
            CHECK(strstr(why, "referenceSlotIndex") != NULL,
                  "the reason for the wrong reference slot is \"%s\"", why);
         }
      }
   }

   /* 7. 绑定的参数对象是 H.265：换算按 op 拒绝。本文件的最低防线——BEGIN_CODING 与
    * 录制都不核会话和参数对象的格式，picture info 的格式取自录制的结构；根治"picture
    * info 的格式与会话的编码操作一致"在 panvk_video_enc_cmd.c，不在这里。 */
   {
      VkVideoSessionKHR h265_session = VK_NULL_HANDLE;
      VkVideoSessionParametersKHR h265_params = VK_NULL_HANDLE;

      if (h265_objects_create(objects.device, &h265_session, &h265_params)) {
         struct test_frame f;
         char why[192];

         frame_init(&f, 176u, 144u);
         frame_make_idr(&f);
         f.info.pReferenceSlots = NULL;
         f.info.referenceSlotCount = 0u;

         /* 换算单独调。换算表是进程级的（panvk_video_enc_cmd.c 的 enc_translate），
          * 本用例前面已经建过 H.264 会话，表里就装上了 H.264 的换算：H.265 会话 +
          * H.265 参数对象 + H.264 picture info 在录制期同样会进 H.264 换算。这里
          * 直接调换算，是换算入口的最低防线（录制期的那条路径由 H.264 会话上的
          * 用例覆盖）。 */
         why[0] = '\0';
         CHECK(!panvk_video_enc_h264_translate(
                  NULL, VK_NULL_HANDLE, h265_params,
                  (uint32_t)PANVK_VIDEO_ENC_CODEC_H264, &f.info, NULL, why,
                  sizeof(why)),
               "the H.264 translate takes an H.265 parameters object");
         CHECK(strstr(why, "videoSessionParameters") != NULL,
               "the reason for the H.265 parameters object is \"%s\"", why);
         {
            char want[64];

            snprintf(want, sizeof(want), "value=%lld",
                     (long long)(int64_t)
                        VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR);
            CHECK(strstr(why, want) != NULL,
                  "the reason does not carry the object's op (\"%s\", want "
                  "\"%s\")",
                  why, want);
         }

         panvk_DestroyVideoSessionParametersKHR(objects.device, h265_params, NULL);
         panvk_DestroyVideoSessionKHR(objects.device, h265_session, NULL);
      }
   }

   objects_destroy(&objects);
}

/* ------------------------------------------------------------------ */
/* IDR 的清空时机（见文件头的用例清单）                                   */
/* ------------------------------------------------------------------ */

/* 录一帧并取换算块与它的大小；录制被拒时返回 NULL（大小写 0）。 */
static const struct h264_payload *
record_translated(const struct test_objects *objects, struct test_frame *f,
                  uint32_t *size)
{
   struct panvk_video_cmd_encode *encode = record_frame(objects, f);

   *size = 0u;
   CHECK(encode != NULL && !encode->unqualified,
         "the timing case frame is recorded as unqualified (%s)",
         encode != NULL ? encode->why : "no record");
   if (encode == NULL || encode->unqualified)
      return NULL;
   *size = payload_size(encode);
   return encode_payload(encode);
}

/* 核对通过与参考状态推进的一帧（不进执行一侧的写表与提交）。 */
static bool
check_and_update(struct panvk_video_session *session,
                 const struct h264_payload *params, uint32_t size,
                 const char *what)
{
   struct panvk_video_enc_frame args;
   char why[192];

   why[0] = '\0';
   if (panvk_video_enc_h264_ops.ref_check(session, params, size, why,
                                          sizeof(why)) != 0) {
      printf("FAIL: %s is refused by the reference check (%s)\n", what, why);
      failures++;
      return false;
   }
   memset(&args, 0, sizeof(args));
   args.frame_type = params->frame_type;
   panvk_video_enc_h264_ops.ref_update(session, params, size, &args);
   return true;
}

static void
test_idr_update_timing(void)
{
   StdVideoH264SequenceParameterSet sps;
   StdVideoH264PictureParameterSet pps;
   struct test_objects objects;
   struct panvk_video_session *session;
   struct panvk_video_enc_session *enc;
   struct panvk_video_enc_ref_state before;
   struct panvk_video_enc_ref_state after;
   char why[192];

   vector_sps(&sps);
   vector_pps(&pps);
   objects_create(&objects, k_venc_dump_width, k_venc_dump_height, &sps, &pps);
   if (objects.session == VK_NULL_HANDLE || objects.params == VK_NULL_HANDLE) {
      objects_destroy(&objects);
      return;
   }
   session = (struct panvk_video_session *)vk_video_session_from_handle(
      objects.session);
   enc = session->enc;
   CHECK(enc != NULL, "the IDR timing case session has no encode state");
   if (enc == NULL) {
      objects_destroy(&objects);
      return;
   }
   panvk_video_enc_session_lock(session);
   panvk_video_enc_session_reset(session);
   panvk_video_enc_session_unlock(session);

   /* 先让会话里有一个参考：IDR（槽 0、POC 0）之后一个 P（槽 1、POC 2、帧号 1）。 */
   {
      struct test_frame f;
      const struct h264_payload *params;
      uint32_t size;

      frame_init(&f, k_venc_dump_width, k_venc_dump_height);
      frame_make_idr(&f);
      f.info.pReferenceSlots = NULL;
      f.info.referenceSlotCount = 0u;
      params = record_translated(&objects, &f, &size);
      if (params == NULL) {
         objects_destroy(&objects);
         return;
      }
      if (!check_and_update(session, params, size, "the timing case IDR")) {
         objects_destroy(&objects);
         return;
      }

      frame_init(&f, k_venc_dump_width, k_venc_dump_height);
      f.picture.frame_num = 1u;
      f.picture.PicOrderCnt = 2;
      f.setup.slotIndex = 1;
      f.setup_info.FrameNum = 1u;
      f.setup_info.PicOrderCnt = 2;
      f.refs[0].slotIndex = 0;
      f.ref_lists.RefPicList0[0] = 0u;
      f.ref_info.primary_pic_type = STD_VIDEO_H264_PICTURE_TYPE_IDR;
      f.ref_info.FrameNum = 0u;
      f.ref_info.PicOrderCnt = 0;
      params = record_translated(&objects, &f, &size);
      if (params == NULL) {
         objects_destroy(&objects);
         return;
      }
      if (!check_and_update(session, params, size, "the timing case P")) {
         objects_destroy(&objects);
         return;
      }
   }
   CHECK(enc->refs.count == 1u && enc->refs.slots[0].slot_index == 1u &&
            enc->refs.slots[0].poc == 2u,
         "the timing case leaves the wrong reference state (%u/%u/%u)",
         enc->refs.count, enc->refs.slots[0].slot_index, enc->refs.slots[0].poc);

   before = enc->refs;

   /* 一个 IDR 过了核对但后续写表/提交失败（不调 ref_update）：整份状态与之前逐字节
    * 相同（旧实现会在这里就清空）。 */
   {
      struct test_frame f;
      const struct h264_payload *params;
      uint32_t size;

      frame_init(&f, k_venc_dump_width, k_venc_dump_height);
      frame_make_idr(&f);
      f.picture.PicOrderCnt = 4;
      f.setup_info.PicOrderCnt = 4;
      f.info.pReferenceSlots = NULL;
      f.info.referenceSlotCount = 0u;
      params = record_translated(&objects, &f, &size);
      CHECK(params != NULL, "the uncommitted IDR has no translated block");
      if (params != NULL) {
         why[0] = '\0';
         CHECK(panvk_video_enc_h264_ops.ref_check(session, params, size, why,
                                                  sizeof(why)) == 0,
               "the uncommitted IDR is refused by the reference check (%s)",
               why);
         after = enc->refs;
         CHECK(memcmp(&before, &after, sizeof(before)) == 0,
               "the reference check cleared the state before the IDR was "
               "committed");
      }
   }

   /* 紧接一个 P（仍引用前一帧：槽 1、POC 2、帧号 1）必须仍然通过：上一帧的 IDR
    * 没有提交，解码端还留着旧参考。旧实现把清空放在核对里，这一帧会被 referenceState
    * 拒绝。 */
   {
      struct test_frame f;
      const struct h264_payload *params;
      uint32_t size;

      frame_init(&f, k_venc_dump_width, k_venc_dump_height);
      f.picture.frame_num = 2u;
      f.picture.PicOrderCnt = 6;
      f.setup.slotIndex = 0;
      f.setup_info.FrameNum = 2u;
      f.setup_info.PicOrderCnt = 6;
      f.refs[0].slotIndex = 1;
      f.ref_lists.RefPicList0[0] = 1u;
      f.ref_info.primary_pic_type = STD_VIDEO_H264_PICTURE_TYPE_P;
      f.ref_info.FrameNum = 1u;
      f.ref_info.PicOrderCnt = 2;
      params = record_translated(&objects, &f, &size);
      CHECK(params != NULL, "the P after the failed IDR has no block");
      if (params != NULL) {
         why[0] = '\0';
         CHECK(panvk_video_enc_h264_ops.ref_check(session, params, size, why,
                                                  sizeof(why)) == 0,
               "the P referencing the old reference is refused after an IDR "
               "that never committed (%s)",
               why);
      }
   }

   /* 一个提交成功的 IDR（setup 槽 2；会话有 DPB 槽，每帧都要给 setup 槽，
    * VUID-08377）：清空状态之后只剩这一帧，旧参考（槽 1、POC 2）不再存在，下一个 P
    * 引用它时按 RefPicList0[0] 拒绝（缺省列表的第一项是槽 2）。 */
   {
      struct test_frame f;
      const struct h264_payload *params;
      uint32_t size;

      frame_init(&f, k_venc_dump_width, k_venc_dump_height);
      frame_make_idr(&f);
      f.picture.PicOrderCnt = 4;
      f.setup_info.PicOrderCnt = 4;
      f.setup.slotIndex = 2;
      f.info.pReferenceSlots = NULL;
      f.info.referenceSlotCount = 0u;
      params = record_translated(&objects, &f, &size);
      CHECK(params != NULL, "the committed IDR has no translated block");
      if (params != NULL) {
         CHECK(check_and_update(session, params, size, "the committed IDR"),
               "the committed IDR does not pass");
      }
      CHECK(enc->refs.count == 1u && enc->refs.slots[0].valid &&
               enc->refs.slots[0].slot_index == 2u && enc->refs.slots[0].poc == 4u,
            "the committed IDR did not replace the reference state (count %u, "
            "slot %u, POC %u)",
            enc->refs.count, enc->refs.slots[0].slot_index, enc->refs.slots[0].poc);
   }

   /* 旧参考的 P 现在按 referenceState 拒绝。 */
   {
      struct test_frame f;
      const struct h264_payload *params;
      uint32_t size;

      frame_init(&f, k_venc_dump_width, k_venc_dump_height);
      f.picture.frame_num = 3u;
      f.picture.PicOrderCnt = 8;
      f.setup.slotIndex = 0;
      f.setup_info.FrameNum = 3u;
      f.setup_info.PicOrderCnt = 8;
      f.refs[0].slotIndex = 1;
      f.ref_lists.RefPicList0[0] = 1u;
      f.ref_info.FrameNum = 1u;
      f.ref_info.PicOrderCnt = 2;
      params = record_translated(&objects, &f, &size);
      CHECK(params != NULL, "the P after the committed IDR has no block");
      if (params != NULL) {
         why[0] = '\0';
         CHECK(panvk_video_enc_h264_ops.ref_check(session, params, size, why,
                                                  sizeof(why)) != 0,
               "the P referencing the old reference is accepted after the IDR "
               "was committed");
         CHECK(strstr(why, "RefPicList0[0]") != NULL,
               "the reason after the committed IDR is \"%s\"", why);
      }
   }

   /* 再一个带 setup 槽的 IDR：清空之后按 setup 槽写入这一帧（槽 0、POC 4、帧号 0）。 */
   {
      struct test_frame f;
      const struct h264_payload *params;
      uint32_t size;

      frame_init(&f, k_venc_dump_width, k_venc_dump_height);
      frame_make_idr(&f);
      f.picture.PicOrderCnt = 4;
      f.setup_info.PicOrderCnt = 4;
      f.info.pReferenceSlots = NULL;
      f.info.referenceSlotCount = 0u;
      params = record_translated(&objects, &f, &size);
      CHECK(params != NULL, "the setup IDR has no translated block");
      if (params != NULL) {
         CHECK(check_and_update(session, params, size, "the setup IDR"),
               "the IDR with a setup slot does not pass");
      }
      CHECK(enc->refs.count == 1u &&
               enc->refs.slots[0].valid &&
               enc->refs.slots[0].slot_index == 0u &&
               enc->refs.slots[0].poc == 4u &&
               enc->refs.slots[0].frame_num == 0u,
            "the IDR with a setup slot writes %u/%u/%u (count %u)",
            enc->refs.slots[0].valid,
            enc->refs.slots[0].slot_index,
            enc->refs.slots[0].poc, enc->refs.count);
   }

   objects_destroy(&objects);
}

/* ------------------------------------------------------------------ */
/* main                                                                */
/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* POC 类型 2 的片头改写（h264_rewrite）                                */
/* ------------------------------------------------------------------ */

/* 位写入器与读取器：RBSP 上写读，转义与去转义另做（7.4.1 的 emulation_prevention）。 */
struct bit_writer {
   uint8_t buf[256];
   uint32_t bits;
};

static void
bw_put(struct bit_writer *w, uint32_t value, uint32_t count)
{
   while (count-- > 0u) {
      const uint32_t bit = (value >> count) & 1u;

      if (bit != 0u)
         w->buf[w->bits / 8u] |= (uint8_t)(0x80u >> (w->bits % 8u));
      w->bits++;
   }
}

static void
bw_ue(struct bit_writer *w, uint32_t value)
{
   const uint32_t code = value + 1u;
   uint32_t len = 0u;

   while ((code >> len) > 1u)
      len++;
   bw_put(w, 0u, len);
   bw_put(w, code, len + 1u);
}

static void
bw_se(struct bit_writer *w, int32_t value)
{
   bw_ue(w, value > 0 ? (uint32_t)(2 * value - 1) : (uint32_t)(-2 * value));
}

struct bit_reader {
   const uint8_t *buf;
   uint32_t bytes;
   uint32_t bits;
};

static uint32_t
br_get(struct bit_reader *r, uint32_t count)
{
   uint32_t value = 0u;

   while (count-- > 0u) {
      uint32_t bit = 0u;

      if (r->bits / 8u < r->bytes)
         bit = (r->buf[r->bits / 8u] >> (7u - r->bits % 8u)) & 1u;
      value = (value << 1) | bit;
      r->bits++;
   }
   return value;
}

static uint32_t
br_ue(struct bit_reader *r)
{
   uint32_t zeros = 0u;

   while (br_get(r, 1u) == 0u && zeros < 32u)
      zeros++;
   return ((1u << zeros) - 1u) + br_get(r, zeros);
}

static int32_t
br_se(struct bit_reader *r)
{
   const uint32_t code = br_ue(r);

   return (code & 1u) != 0u ? (int32_t)((code + 1u) / 2u) : -(int32_t)(code / 2u);
}

/* RBSP 加四字节起始码与 NAL 头写成 Annex B 的 NAL：两个零字节之后的 0x00～0x03 前插
 * 0x03。回 NAL 的字节数。 */
static uint32_t
nal_escape(uint8_t nal_header, const uint8_t *rbsp, uint32_t bytes, uint8_t *out)
{
   uint32_t n = 0u;
   uint32_t zeros = 0u;
   uint32_t i;

   out[n++] = 0u;
   out[n++] = 0u;
   out[n++] = 0u;
   out[n++] = 1u;
   out[n++] = nal_header;
   for (i = 0; i < bytes; i++) {
      if (zeros >= 2u && rbsp[i] <= 3u) {
         out[n++] = 3u;
         zeros = 0u;
      }
      out[n++] = rbsp[i];
      zeros = rbsp[i] == 0u ? zeros + 1u : 0u;
   }
   return n;
}

/* 去掉起始码与 NAL 头、去转义，回 RBSP 的字节数。 */
static uint32_t
nal_unescape(const uint8_t *nal, uint32_t bytes, uint8_t *out)
{
   uint32_t n = 0u;
   uint32_t zeros = 0u;
   uint32_t i;

   for (i = 5u; i < bytes; i++) {
      if (zeros >= 2u && nal[i] == 3u) {
         zeros = 0u;
         continue;
      }
      out[n++] = nal[i];
      zeros = nal[i] == 0u ? zeros + 1u : 0u;
   }
   return n;
}

/* 硬件按 POC 类型 0 写出的片 NAL 改写成类型 2：参数与 FFmpeg 的 h264_vulkan 那一路相同
 * （开发板实测，ff-h264.log 与 ff-enc.txt：High、CABAC、固定 QP 18，PPS 的
 * pic_init_qp_minus26 为 -8，所以片头的 slice_qp_delta 是 0；cabac_init_idc 0；
 * deblocking_filter_control_present_flag 1、disable_deblocking_filter_idc 0；
 * log2_max_frame_num_minus4 4）。过渡片头的 POC 低位按库的 16 位写。改写之后按类型 2
 * 的语法读回：frame_num、idr_pic_id、slice_qp_delta、cabac_init_idc 与去块三项都与改写
 * 前相同，pic_order_cnt_lsb 不再出现，片数据逐字节相同；字节数与码率位数换成改写后的。
 * 改写后放不下码流容量时回 1（INSUFFICIENT_BITSTREAM_BUFFER_RANGE）。 */
static void
test_poc2_rewrite(void)
{
   static const uint8_t data[] = { 0x8a, 0x51, 0x37, 0xc4, 0x29, 0x6e, 0xb3, 0x7d };
   uint32_t idr;

   for (idr = 0; idr < 2u; idr++) {
      struct bit_writer w;
      struct bit_reader r;
      struct pass_block block;
      struct panvk_video_enc_pass pass;
      uint8_t stream[512];
      uint8_t scratch[512];
      uint8_t rbsp[512];
      const uint32_t frame_num = idr != 0u ? 0u : 7u;
      const uint32_t poc_lsb = idr != 0u ? 0u : 14u;
      uint32_t nal_bytes;
      uint32_t rbsp_bytes;
      uint32_t i;
      char why[192];
      int ret;

      memset(&w, 0, sizeof(w));
      bw_ue(&w, 0u);                                /* first_mb_in_slice */
      bw_ue(&w, idr != 0u ? 2u : 0u);               /* slice_type：I 2、P 0 */
      bw_ue(&w, 0u);                                /* pic_parameter_set_id */
      bw_put(&w, frame_num, 8u);                    /* frame_num：4 + 4 位 */
      if (idr != 0u)
         bw_ue(&w, 1u);                             /* idr_pic_id */
      bw_put(&w, poc_lsb, 16u);                     /* pic_order_cnt_lsb：12 + 4 位 */
      if (idr == 0u) {
         bw_put(&w, 0u, 1u);                        /* num_ref_idx_active_override_flag */
         bw_put(&w, 0u, 1u);                        /* ref_pic_list_modification_flag_l0 */
         bw_put(&w, 0u, 1u);                        /* adaptive_ref_pic_marking_mode_flag */
         bw_ue(&w, 0u);                             /* cabac_init_idc */
      } else {
         bw_put(&w, 0u, 1u);                        /* no_output_of_prior_pics_flag */
         bw_put(&w, 0u, 1u);                        /* long_term_reference_flag */
      }
      bw_se(&w, 0);                                 /* slice_qp_delta */
      bw_ue(&w, 0u);                                /* disable_deblocking_filter_idc */
      bw_se(&w, 0);                                 /* slice_alpha_c0_offset_div2 */
      bw_se(&w, 0);                                 /* slice_beta_offset_div2 */
      while ((w.bits % 8u) != 0u)
         bw_put(&w, 1u, 1u);                        /* cabac_alignment_one_bit */
      for (i = 0; i < ARRAY_SIZE(data); i++)
         bw_put(&w, data[i], 8u);

      memset(stream, 0, sizeof(stream));
      nal_bytes = nal_escape(idr != 0u ? 0x65u : 0x41u, w.buf, w.bits / 8u, stream);

      memset(&block, 0, sizeof(block));
      block.ps.PicWidthInMbs = 120u;
      block.ps.PicHeightInMbs = 68u;
      block.ps.Log2MaxFrameNumMinus4 = 4u;
      block.ps.Log2MaxPocLsbMinus4 = VENC_H264_LOG2_MAX_POC_LSB_MINUS4;
      block.ps.EntropyMode = 1u;
      block.ps.DeblockPresent = 1u;
      block.ps.PicInitQp = 18u;
      block.ps.PocType = 2u;
      block.out.FrameBytes = nal_bytes;

      memset(&pass, 0, sizeof(pass));
      pass.bytes = nal_bytes;
      pass.qp_sum = 18u * 120u * 68u;
      why[0] = '\0';
      ret = panvk_video_enc_h264_ops.rewrite(NULL, &block, sizeof(block), stream,
                                             sizeof(stream), scratch,
                                             sizeof(scratch), &pass, why,
                                             sizeof(why));
      CHECK(ret == 0, "%s: the POC type 2 rewrite fails (%s)",
            idr != 0u ? "IDR" : "P", why);
      if (ret != 0)
         continue;
      CHECK(pass.bytes < nal_bytes && pass.bytes == block.out.FrameBytes &&
               pass.frame_bits == (uint64_t)pass.bytes * 8u &&
               pass.qp_blocks == 120u * 68u,
            "%s: the rewritten slice is %u bytes (was %u), %" PRIu64 " bits, %u "
            "blocks", idr != 0u ? "IDR" : "P", pass.bytes, nal_bytes,
            pass.frame_bits, pass.qp_blocks);
      CHECK(stream[4] == (idr != 0u ? 0x65u : 0x41u),
            "%s: the NAL header is 0x%02x", idr != 0u ? "IDR" : "P", stream[4]);

      rbsp_bytes = nal_unescape(stream, pass.bytes, rbsp);
      memset(&r, 0, sizeof(r));
      r.buf = rbsp;
      r.bytes = rbsp_bytes;
      CHECK(br_ue(&r) == 0u, "first_mb_in_slice");
      CHECK(br_ue(&r) == (idr != 0u ? 2u : 0u), "slice_type");
      CHECK(br_ue(&r) == 0u, "pic_parameter_set_id");
      CHECK(br_get(&r, 8u) == frame_num, "frame_num");
      if (idr != 0u)
         CHECK(br_ue(&r) == 1u, "idr_pic_id");
      /* 类型 2：此处不再有 pic_order_cnt_lsb。 */
      if (idr == 0u) {
         uint32_t cabac_init_idc;

         CHECK(br_get(&r, 1u) == 0u, "num_ref_idx_active_override_flag");
         CHECK(br_get(&r, 1u) == 0u, "ref_pic_list_modification_flag_l0");
         CHECK(br_get(&r, 1u) == 0u, "adaptive_ref_pic_marking_mode_flag");
         cabac_init_idc = br_ue(&r);
         CHECK(cabac_init_idc == 0u,
               "P: cabac_init_idc reads %u after the rewrite, FFmpeg writes 0",
               cabac_init_idc);
      } else {
         CHECK(br_get(&r, 2u) == 0u, "IDR dec_ref_pic_marking");
      }
      {
         const int32_t qp_delta = br_se(&r);

         CHECK(qp_delta == 0,
               "%s: slice_qp_delta reads %d after the rewrite, FFmpeg's QP 18 "
               "with pic_init_qp 18 gives 0",
               idr != 0u ? "IDR" : "P", qp_delta);
      }
      CHECK(br_ue(&r) == 0u, "disable_deblocking_filter_idc");
      CHECK(br_se(&r) == 0 && br_se(&r) == 0, "the two deblocking offsets");
      while ((r.bits % 8u) != 0u)
         CHECK(br_get(&r, 1u) == 1u, "cabac_alignment_one_bit");
      CHECK(rbsp_bytes - r.bits / 8u == ARRAY_SIZE(data) &&
               memcmp(rbsp + r.bits / 8u, data, ARRAY_SIZE(data)) == 0,
            "%s: the slice data moved or changed (%u bytes after the header)",
            idr != 0u ? "IDR" : "P", rbsp_bytes - r.bits / 8u);
   }

   /* 暂存区只有 8 字节（比改写后的片短）：库报容量不够，接点返回 1。 */
   {
      struct bit_writer w;
      struct pass_block block;
      struct panvk_video_enc_pass pass;
      uint8_t stream[512];
      uint8_t scratch[8];
      uint32_t nal_bytes;
      char why[192];
      int ret;

      memset(&w, 0, sizeof(w));
      bw_ue(&w, 0u);
      bw_ue(&w, 0u);
      bw_ue(&w, 0u);
      bw_put(&w, 3u, 8u);
      bw_put(&w, 6u, 16u);
      bw_put(&w, 0u, 3u);
      bw_ue(&w, 0u);
      bw_se(&w, 0);
      bw_ue(&w, 0u);
      bw_se(&w, 0);
      bw_se(&w, 0);
      while ((w.bits % 8u) != 0u)
         bw_put(&w, 1u, 1u);
      bw_put(&w, 0x5au, 8u);
      bw_put(&w, 0xa5u, 8u);
      memset(stream, 0, sizeof(stream));
      nal_bytes = nal_escape(0x41u, w.buf, w.bits / 8u, stream);

      memset(&block, 0, sizeof(block));
      block.ps.PicWidthInMbs = 120u;
      block.ps.PicHeightInMbs = 68u;
      block.ps.Log2MaxFrameNumMinus4 = 4u;
      block.ps.Log2MaxPocLsbMinus4 = VENC_H264_LOG2_MAX_POC_LSB_MINUS4;
      block.ps.EntropyMode = 1u;
      block.ps.DeblockPresent = 1u;
      block.ps.PocType = 2u;
      block.out.FrameBytes = nal_bytes;
      memset(&pass, 0, sizeof(pass));
      pass.bytes = nal_bytes;
      why[0] = '\0';
      ret = panvk_video_enc_h264_ops.rewrite(NULL, &block, sizeof(block), stream,
                                             sizeof(stream), scratch,
                                             sizeof(scratch), &pass, why,
                                             sizeof(why));
      CHECK(ret == 1, "a scratch of 8 bytes for a %u byte slice returns %d, want 1 "
            "(%s)", nal_bytes, ret, why);
   }
}

int
main(void)
{
   setvbuf(stdout, NULL, _IONBF, 0);

   offline = calloc(1, sizeof(*offline));
   if (offline == NULL) {
      printf("FAIL: cannot allocate the offline device\n");
      return 1;
   }

   glsl_type_singleton_init_or_ref();

   env_init();
   if (failures == 0)
      pool_create();

   if (failures == 0) {
      test_readiness();
      test_vectors();
      test_priv_reuse();
      test_ffmpeg_poc();
      test_references();
      test_rejects();
      test_idr_update_timing();
      test_poc2_rewrite();
   }

   panvk_video_layer_uninstall(&offline->dev.vk);
   free(offline);
   glsl_type_singleton_decref();

   if (failures != 0) {
      printf("panvk_video_enc_h264: %d check(s) failed\n", failures);
      return 1;
   }
   printf("panvk_video_enc_h264: all checks passed\n");
   return 0;
}
