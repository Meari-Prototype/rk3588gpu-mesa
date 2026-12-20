/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 编码命令录制的主机单测（panvk_video_enc_cmd.c、panvk_video_cmd.c 的编码部分与
 * panvk_video_layer.c 的编码一族）。
 *
 * 设备用离线设备（panvk_offline.h）；命令池、命令缓冲的分配、复位与释放全部走驱动
 * 的原样路径（panvk_CreateCommandPool、vk_common_AllocateCommandBuffers 等），运行时
 * 的命令缓冲状态断言开着。视频命令缓冲从解码族的池分出来（视频的一份 ops，编码族的
 * 池是同一份），3D 命令缓冲从一个 GPU 族的池分出来。
 *
 * 会话的句柄是假的（录制不看它），会话参数对象是真的：覆盖位的参数集部分由录制时从
 * BEGIN_CODING 绑定的参数对象里查，句柄必须是真的对象。两份 H.264 参数对象建在一个
 * 最小的逻辑设备上（与 panvk_video_enc_params 单测同一写法）：一份各项已是编码库的
 * 取值（覆盖不改它），一份是 FFmpeg 的缺省参数集（覆盖改它）。
 *
 * 参数照 FFmpeg 的 vulkan_encode_h264.c 与 vulkan_encode_h265.c 的每帧填法：
 *   · H.264：一帧一片，片头 direct_spatial_mv_pred_flag 1、num_ref_idx_active_override_flag
 *     0（P 片，setup_slices）、cabac_init_idc 0、alpha/beta 0；
 *     picture info 的 IdrPicFlag 与 primary_pic_type 按帧，frame_num 与 PicOrderCnt
 *     逐帧加一，constantQp 26（init_pic_params）。
 *   · H.265：片头 MaxNumMergeCand 5、collocated_from_l0_flag 1（setup_slices），
 *     349 行），picture info 的 short_term_ref_pic_set_sps_flag 0、TemporalId 0
 *     均在 picture info 里按帧填。
 *   · 另有一组按编码库的片头取值调过的输入（MaxNumMergeCand 2），用来核覆盖位为 0。
 *
 * 用例：
 *   1. 录制、结束、复位、再录制四态；编码范围的开关与活动查询栈的清理；解码族与编码
 *      族的池都给出视频的一份 ops。
 *   2. ENCODE、CONTROL、BEGIN_CODING 的次序与载荷（H.264 IDR、H.264 P、H.265 IDR）；
 *      覆盖位的参数集部分：参数集未改时为 0，参数集改过时只有该位。
 *   3. 录制返回之后改写应用的结构、参考数组与片数组，记录不变。
 *   4. CONTROL 的码率：RESET|ENCODE_RATE_CONTROL、DEFAULT 模式、参考脚本第 8 节的
 *      三例拒绝、质量级别；BEGIN_CODING 的码率信息只作核对（两次不同的声明写一行），
 *      不带该结构时不比、不改期望。
 *   5. 七种录制拒绝（codedOffset 的输入槽与 setup 槽各一），原因行各一次（按
 *      cmd->diag.count 计）；why 以 field=<字段> value=<取值> 开头，人读原因在分号之后
 *      且不被截断。
 *   6. 覆盖位的纯函数：H.264 与 H.265 的硬件取值一致为 0，cabac_init_idc 为 1 与
 *      MaxNumMergeCand 为 5 时置位，参数集的位按入参带出。
 *   7. 入口层：编码族也装层；3D 命令缓冲的入口转到下一层；视频命令缓冲不转。
 */
// 文档：VID-VKV-ENC

#include "genxml/gen_macros.h"

#include <inttypes.h>
#include <io.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "panvk_cmd_pool.h"
#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_offline.h"
#include "panvk_physical_device.h"
#include "panvk_video.h"
#include "panvk_video_cmd.h"
#include "panvk_video_enc_rules.h"

#include "vk_command_buffer.h"
#include "vk_command_pool.h"
#include "vk_common_entrypoints.h"
#include "vk_device.h"
#include "vk_object.h"
#include "vk_util.h"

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
/* 下一层的假表                                                        */
/* ------------------------------------------------------------------ */

static struct {
   uint32_t begin_cmd_buffer;
   uint32_t end_cmd_buffer;
   uint32_t pipeline_barrier2;
   uint32_t encode_video;
} next_stats;

static void
next_stats_reset(void)
{
   memset(&next_stats, 0, sizeof(next_stats));
}

static VkResult VKAPI_CALL
fake_next_BeginCommandBuffer(VkCommandBuffer commandBuffer,
                             const VkCommandBufferBeginInfo *pBeginInfo)
{
   (void)commandBuffer;
   (void)pBeginInfo;
   next_stats.begin_cmd_buffer++;
   return VK_SUCCESS;
}

static VkResult VKAPI_CALL
fake_next_EndCommandBuffer(VkCommandBuffer commandBuffer)
{
   (void)commandBuffer;
   next_stats.end_cmd_buffer++;
   return VK_SUCCESS;
}

static void VKAPI_CALL
fake_next_CmdPipelineBarrier2(VkCommandBuffer commandBuffer,
                              const VkDependencyInfo *pDependencyInfo)
{
   (void)commandBuffer;
   (void)pDependencyInfo;
   next_stats.pipeline_barrier2++;
}

static void VKAPI_CALL
fake_next_CmdEncodeVideoKHR(VkCommandBuffer commandBuffer,
                            const VkVideoEncodeInfoKHR *pEncodeInfo)
{
   (void)commandBuffer;
   (void)pEncodeInfo;
   next_stats.encode_video++;
}

/* 3D 命令缓冲的 ops：单测只按"不是视频的一份"判断，并需要一个非空的 reset。 */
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

/* ------------------------------------------------------------------ */
/* 环境                                                                */
/* ------------------------------------------------------------------ */

static VkDevice
device_handle(void)
{
   return panvk_device_to_handle(&offline->dev);
}

/* 装层：family 是应用给的族号（设备的族表为空时族号即种类：Windows 上解码族 1、
 * 编码族 3）。 */
static void
layer_install(uint32_t family)
{
   const float priority = 1.0f;
   const VkDeviceQueueCreateInfo queue_info = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = family,
      .queueCount = 1,
      .pQueuePriorities = &priority,
   };
   const VkDeviceCreateInfo create_info = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &queue_info,
   };

   VkResult result = panvk_video_layer_install(&offline->dev.vk, &create_info);

   CHECK(result == VK_SUCCESS, "layer install (family %u) returns %d", family,
         (int)result);
}

/* install_family 取 PANVK_QUEUE_FAMILY_COUNT 时不装层（入口层自己的用例装它想要的
 * 族）；其余按该族装一层，四个视频命令于是指向驱动的入口。 */
static void
env_init(uint32_t install_family)
{
   char err[256];

   if (!panvk_per_arch(offline_init)(offline, PANVK_OFFLINE_BOARD_GPU_ID,
                                     PANVK_OFFLINE_BOARD_GPU_VARIANT,
                                     PANVK_OFFLINE_BOARD_SHADER_PRESENT, err,
                                     sizeof(err))) {
      printf("FAIL: offline_init: %s\n", err);
      failures++;
      return;
   }

   /* vk_device_init 时驱动会填的几项 */
   offline->dev.vk.command_buffer_ops = &fake_3d_ops;
   offline->dev.vk.dispatch_table.AllocateCommandBuffers =
      vk_common_AllocateCommandBuffers;
   offline->dev.vk.dispatch_table.FreeCommandBuffers =
      vk_common_FreeCommandBuffers;
   offline->dev.vk.dispatch_table.ResetCommandBuffer =
      vk_common_ResetCommandBuffer;
   offline->dev.vk.dispatch_table.ResetCommandPool =
      vk_common_ResetCommandPool;
   offline->dev.vk.dispatch_table.TrimCommandPool =
      vk_common_TrimCommandPool;
   offline->dev.vk.dispatch_table.CreateCommandPool = panvk_CreateCommandPool;
   offline->dev.vk.dispatch_table.DestroyCommandPool = panvk_DestroyCommandPool;

   /* 入口层会换掉的入口先装一层计数的假实现 */
   offline->dev.vk.dispatch_table.BeginCommandBuffer =
      fake_next_BeginCommandBuffer;
   offline->dev.vk.dispatch_table.EndCommandBuffer = fake_next_EndCommandBuffer;
   offline->dev.vk.dispatch_table.CmdPipelineBarrier2 =
      fake_next_CmdPipelineBarrier2;
   offline->dev.vk.dispatch_table.CmdEncodeVideoKHR = fake_next_CmdEncodeVideoKHR;

   next_stats_reset();

   if (install_family != (uint32_t)PANVK_QUEUE_FAMILY_COUNT)
      layer_install(install_family);
}

static void
env_fini(void)
{
   panvk_video_layer_uninstall(&offline->dev.vk);
}

static struct panvk_cmd_pool *
pool_create(uint32_t family)
{
   const VkCommandPoolCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = family,
   };

   VkCommandPool handle = VK_NULL_HANDLE;
   VkResult result =
      panvk_CreateCommandPool(device_handle(), &info, NULL, &handle);

   CHECK(result == VK_SUCCESS, "create pool (family %u) returns %d", family,
         (int)result);

   return panvk_cmd_pool_from_handle(handle);
}

static VkCommandBuffer
command_buffer_allocate(struct panvk_cmd_pool *pool, VkCommandBufferLevel level)
{
   const VkCommandBufferAllocateInfo info = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = panvk_cmd_pool_to_handle(pool),
      .level = level,
      .commandBufferCount = 1,
   };

   VkCommandBuffer handle = VK_NULL_HANDLE;
   VkResult result = vk_common_AllocateCommandBuffers(device_handle(), &info,
                                                      &handle);

   CHECK(result == VK_SUCCESS, "allocate command buffer returns %d",
         (int)result);

   return handle;
}

/* ------------------------------------------------------------------ */
/* 真的会话参数对象                                                    */
/* ------------------------------------------------------------------ */

/* 覆盖位的参数集部分由录制一侧从 BEGIN_CODING 绑定的参数对象里查，句柄因此必须是真的
 * 对象（解引用假句柄会崩）。这两份参数集建在一个最小的逻辑设备上（与
 * panvk_video_enc_params 单测同一写法），会话的句柄仍是假的：录制不看它。
 *
 * 编号与下面 h264_frame 用的一致（SPS 1、PPS 2）：
 *   · library：各项已是编码库的取值（照 library 单测的"库取值"一组），覆盖不改它，
 *     参数集的位因此为 0；
 *   · changed：FFmpeg 的缺省参数集（High、无 B 帧时 POC 类型 2、max_num_ref_frames
 *     2、PPS 不写 deblocking_filter_control_present_flag），覆盖会改它。 */
struct enc_params_objects {
   VkDevice device;
   VkVideoSessionKHR session;
   VkVideoSessionParametersKHR library;
   VkVideoSessionParametersKHR changed;
};

/* 各项已是库的取值的一组（编码库 venc_h264_ps.c 的 ps_from_config、put_sps、put_pps
 * 写的就是这一组）：覆盖不改，参数集的位为 0。 */
static void
params_h264_library(StdVideoH264SequenceParameterSet *sps,
                    StdVideoH264PictureParameterSet *pps)
{
   memset(sps, 0, sizeof(*sps));
   sps->profile_idc = STD_VIDEO_H264_PROFILE_IDC_HIGH;
   sps->level_idc = STD_VIDEO_H264_LEVEL_IDC_5_0;
   sps->chroma_format_idc = STD_VIDEO_H264_CHROMA_FORMAT_IDC_420;
   sps->seq_parameter_set_id = 1u;
   sps->log2_max_frame_num_minus4 = 12u;
   sps->pic_order_cnt_type = STD_VIDEO_H264_POC_TYPE_0;
   sps->log2_max_pic_order_cnt_lsb_minus4 = 12u;
   sps->max_num_ref_frames = 1u;
   sps->pic_width_in_mbs_minus1 = 320u / 16u - 1u;
   sps->pic_height_in_map_units_minus1 = 240u / 16u - 1u;
   sps->flags.frame_mbs_only_flag = 1u;
   sps->flags.direct_8x8_inference_flag = 1u;

   memset(pps, 0, sizeof(*pps));
   pps->seq_parameter_set_id = 1u;
   pps->pic_parameter_set_id = 2u;
   pps->flags.entropy_coding_mode_flag = 1u;
   pps->flags.transform_8x8_mode_flag = 1u;
   pps->flags.deblocking_filter_control_present_flag = 1u;
}

/* FFmpeg 的缺省参数集（hw_base_encode_h264.c）：POC 类型 2 与 max_num_ref_frames 2
 * 都被覆盖改成库的取值，PPS 的去块 control_present 由 0 改成库的 1。 */
static void
params_h264_changed(StdVideoH264SequenceParameterSet *sps,
                    StdVideoH264PictureParameterSet *pps)
{
   memset(sps, 0, sizeof(*sps));
   sps->profile_idc = STD_VIDEO_H264_PROFILE_IDC_HIGH;
   sps->level_idc = STD_VIDEO_H264_LEVEL_IDC_5_0;
   sps->chroma_format_idc = STD_VIDEO_H264_CHROMA_FORMAT_IDC_420;
   sps->seq_parameter_set_id = 1u;
   sps->log2_max_frame_num_minus4 = 4u;
   sps->pic_order_cnt_type = STD_VIDEO_H264_POC_TYPE_2;
   sps->max_num_ref_frames = 2u;
   sps->pic_width_in_mbs_minus1 = 320u / 16u - 1u;
   sps->pic_height_in_map_units_minus1 = 240u / 16u - 1u;
   sps->flags.frame_mbs_only_flag = 1u;
   sps->flags.direct_8x8_inference_flag = 1u;

   memset(pps, 0, sizeof(*pps));
   pps->seq_parameter_set_id = 1u;
   pps->pic_parameter_set_id = 2u;
   pps->flags.entropy_coding_mode_flag = 1u;
   pps->flags.transform_8x8_mode_flag = 1u;
}

static VkVideoSessionParametersKHR
params_object_create(VkDevice device, VkVideoSessionKHR session, bool library)
{
   StdVideoH264SequenceParameterSet sps;
   StdVideoH264PictureParameterSet pps;
   VkVideoEncodeH264SessionParametersAddInfoKHR add;
   VkVideoEncodeH264SessionParametersCreateInfoKHR create;
   VkVideoSessionParametersCreateInfoKHR info;
   VkVideoSessionParametersKHR handle = VK_NULL_HANDLE;
   VkResult result;

   if (library)
      params_h264_library(&sps, &pps);
   else
      params_h264_changed(&sps, &pps);

   memset(&add, 0, sizeof(add));
   add.sType =
      VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR;
   add.stdSPSCount = 1u;
   add.pStdSPSs = &sps;
   add.stdPPSCount = 1u;
   add.pStdPPSs = &pps;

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
   CHECK(result == VK_SUCCESS, "create a session parameters object returns %d",
         (int)result);
   return result == VK_SUCCESS ? handle : VK_NULL_HANDLE;
}

/* 建最小的逻辑设备与一个 H.264 编码会话，再建上面两份参数对象。 */
static void
params_objects_create(struct enc_params_objects *objects)
{
   struct panvk_video_enc_caps caps;
   VkVideoProfileInfoKHR profile;
   VkVideoEncodeH264ProfileInfoKHR h264;
   VkExtensionProperties header;
   VkVideoSessionCreateInfoKHR info;
   VkResult result;

   memset(objects, 0, sizeof(*objects));
   panvk_video_enc_caps_get(PANVK_VIDEO_ENC_CODEC_H264, &caps);

   memset(&profile, 0, sizeof(profile));
   profile.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
   profile.videoCodecOperation = VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR;
   profile.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
   profile.lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
   profile.chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;

   memset(&h264, 0, sizeof(h264));
   h264.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_PROFILE_INFO_KHR;
   h264.stdProfileIdc = STD_VIDEO_H264_PROFILE_IDC_HIGH;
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
   info.maxCodedExtent = (VkExtent2D){ 320u, 240u };
   info.maxDpbSlots = caps.max_dpb_slots;
   info.maxActiveReferencePictures = caps.max_active_reference_pictures;
   info.pStdHeaderVersion = &header;

   objects->device = panvk_video_session_test_device_create();
   CHECK(objects->device != VK_NULL_HANDLE,
         "the parameters test device was not created");
   if (objects->device == VK_NULL_HANDLE)
      return;

   result = panvk_CreateVideoSessionKHR(objects->device, &info, NULL,
                                       &objects->session);
   CHECK(result == VK_SUCCESS, "create the parameters session returns %d",
         (int)result);
   if (result != VK_SUCCESS)
      return;

   objects->library = params_object_create(objects->device, objects->session,
                                           true);
   objects->changed = params_object_create(objects->device, objects->session,
                                           false);
}

static void
params_objects_destroy(struct enc_params_objects *objects)
{
   if (objects->library != VK_NULL_HANDLE)
      panvk_DestroyVideoSessionParametersKHR(objects->device, objects->library,
                                             NULL);
   if (objects->changed != VK_NULL_HANDLE)
      panvk_DestroyVideoSessionParametersKHR(objects->device, objects->changed,
                                             NULL);
   if (objects->session != VK_NULL_HANDLE)
      panvk_DestroyVideoSessionKHR(objects->device, objects->session, NULL);
   if (objects->device != VK_NULL_HANDLE)
      panvk_video_session_test_device_destroy(objects->device);
   memset(objects, 0, sizeof(*objects));
}

static void
command_buffer_begin(VkCommandBuffer handle)
{
   const VkCommandBufferBeginInfo info = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   };

   VkResult result =
      offline->dev.vk.dispatch_table.BeginCommandBuffer(handle, &info);
   CHECK(result == VK_SUCCESS, "begin returns %d", (int)result);
}

static void
command_buffer_end(VkCommandBuffer handle)
{
   VkResult result = offline->dev.vk.dispatch_table.EndCommandBuffer(handle);

   CHECK(result == VK_SUCCESS, "end returns %d", (int)result);
}

static void
command_buffer_reset(VkCommandBuffer handle)
{
   VkResult result =
      offline->dev.vk.dispatch_table.ResetCommandBuffer(handle, 0);

   CHECK(result == VK_SUCCESS, "reset returns %d", (int)result);
}

static struct panvk_video_cmd_buffer *
video_cmd(VkCommandBuffer handle)
{
   CHECK(panvk_video_cmd_is_video(handle),
         "command buffer %p is not a video command buffer",
         (const void *)handle);
   return panvk_video_cmd_buffer_from_handle(handle);
}

static void VKAPI_CALL
cmd_begin_coding(VkCommandBuffer handle, VkVideoSessionKHR session,
                 VkVideoSessionParametersKHR parameters, const void *pnext)
{
   VkVideoBeginCodingInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_BEGIN_CODING_INFO_KHR,
      .pNext = pnext,
      .videoSession = session,
      .videoSessionParameters = parameters,
   };

   offline->dev.vk.dispatch_table.CmdBeginVideoCodingKHR(handle, &info);
}

static void VKAPI_CALL
cmd_end_coding(VkCommandBuffer handle)
{
   const VkVideoEndCodingInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_END_CODING_INFO_KHR,
   };

   offline->dev.vk.dispatch_table.CmdEndVideoCodingKHR(handle, &info);
}

static void VKAPI_CALL
cmd_control(VkCommandBuffer handle, VkVideoCodingControlFlagsKHR flags,
            const void *pnext)
{
   const VkVideoCodingControlInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_CODING_CONTROL_INFO_KHR,
      .pNext = pnext,
      .flags = flags,
   };

   offline->dev.vk.dispatch_table.CmdControlVideoCodingKHR(handle, &info);
}

/* 一套 H.264 一帧的入参（FFmpeg 的每帧填法）。测试按需要改字段。 */
struct h264_frame {
   VkVideoPictureResourceInfoKHR src;
   VkVideoPictureResourceInfoKHR dpb;
   StdVideoEncodeH264ReferenceInfo ref_info;
   VkVideoEncodeH264DpbSlotInfoKHR setup_dpb;
   VkVideoEncodeH264DpbSlotInfoKHR ref_dpb;
   VkVideoReferenceSlotInfoKHR setup;
   VkVideoReferenceSlotInfoKHR ref;
   StdVideoEncodeH264ReferenceListsInfo ref_lists;
   StdVideoEncodeH264PictureInfo picture;
   StdVideoEncodeH264SliceHeader slice;
   VkVideoEncodeH264NaluSliceInfoKHR slice_entry;
   VkVideoEncodeH264PictureInfoKHR picture_info;
   VkVideoEncodeInfoKHR info;
   VkVideoInlineQueryInfoKHR query;
};

static void
h264_frame_init(struct h264_frame *f, bool idr)
{
   memset(f, 0, sizeof(*f));

   f->src = (VkVideoPictureResourceInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR,
      .codedOffset = { 0, 0 },
      .codedExtent = { 320, 240 },
      .baseArrayLayer = 0,
      .imageViewBinding = (VkImageView)(uintptr_t)0x4000,
   };
   f->dpb = (VkVideoPictureResourceInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR,
      .codedOffset = { 0, 0 },
      .codedExtent = { 320, 240 },
      .baseArrayLayer = 1,
      .imageViewBinding = (VkImageView)(uintptr_t)0x4001,
   };

   /* 参考信息：FFmpeg 的 h264dpb_info（字段取自本帧的 picture info） */
   f->ref_info = (StdVideoEncodeH264ReferenceInfo){
      .flags = { .used_for_long_term_reference = 0 },
      .primary_pic_type = idr ? STD_VIDEO_H264_PICTURE_TYPE_IDR
                              : STD_VIDEO_H264_PICTURE_TYPE_P,
      .FrameNum = idr ? 0u : 0u,
      .PicOrderCnt = 0,
      .long_term_pic_num = 0,
      .long_term_frame_idx = 0,
      .temporal_id = 0,
   };

   f->setup_dpb = (VkVideoEncodeH264DpbSlotInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_DPB_SLOT_INFO_KHR,
      .pStdReferenceInfo = &f->ref_info,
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

   /* 参考列表：一个负向参考（FFmpeg 的 setup_refs 在 P 帧填 RefPicList0[0] 0） */
   f->ref_lists = (StdVideoEncodeH264ReferenceListsInfo){
      .flags = { 0 },
      .num_ref_idx_l0_active_minus1 = 0,
      .num_ref_idx_l1_active_minus1 = 0,
      .RefPicList0 = { 0 },
      .RefPicList1 = { 0 },
   };

   f->picture = (StdVideoEncodeH264PictureInfo){
      .flags =
         {
            .IdrPicFlag = idr ? 1u : 0u,
            .is_reference = 1,
            .no_output_of_prior_pics_flag = 0,
            .long_term_reference_flag = 0,
            .adaptive_ref_pic_marking_mode_flag = 0,
         },
      .seq_parameter_set_id = 0,
      .pic_parameter_set_id = 0,
      .idr_pic_id = 0,
      .primary_pic_type = idr ? STD_VIDEO_H264_PICTURE_TYPE_IDR
                              : STD_VIDEO_H264_PICTURE_TYPE_P,
      .frame_num = idr ? 0u : 1u,
      .PicOrderCnt = idr ? 0 : 2,
      .temporal_id = 0,
      .pRefLists = &f->ref_lists,
   };

   f->slice = (StdVideoEncodeH264SliceHeader){
      .flags =
         {
            .direct_spatial_mv_pred_flag = 1,
            .num_ref_idx_active_override_flag = 0,
         },
      .first_mb_in_slice = 1,
      .slice_type = idr ? STD_VIDEO_H264_SLICE_TYPE_I
                        : STD_VIDEO_H264_SLICE_TYPE_P,
      .slice_alpha_c0_offset_div2 = 0,
      .slice_beta_offset_div2 = 0,
      .slice_qp_delta = 0,
      .cabac_init_idc = STD_VIDEO_H264_CABAC_INIT_IDC_0,
      .disable_deblocking_filter_idc =
         STD_VIDEO_H264_DISABLE_DEBLOCKING_FILTER_IDC_DISABLED,
      .pWeightTable = NULL,
   };

   f->slice_entry = (VkVideoEncodeH264NaluSliceInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_NALU_SLICE_INFO_KHR,
      .constantQp = 26,
      .pStdSliceHeader = &f->slice,
   };
   f->picture_info = (VkVideoEncodeH264PictureInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_PICTURE_INFO_KHR,
      .naluSliceEntryCount = 1,
      .pNaluSliceEntries = &f->slice_entry,
      .pStdPictureInfo = &f->picture,
      .generatePrefixNalu = VK_FALSE,
   };
   f->query = (VkVideoInlineQueryInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_INLINE_QUERY_INFO_KHR,
      .queryPool = (VkQueryPool)(uintptr_t)0x3000,
      .firstQuery = 7,
      .queryCount = 1,
   };

   f->info = (VkVideoEncodeInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_INFO_KHR,
      .pNext = &f->picture_info,
      .flags = 0,
      .dstBuffer = (VkBuffer)(uintptr_t)0x6000,
      .dstBufferOffset = 128,
      .dstBufferRange = 65536,
      .srcPictureResource = f->src,
      .pSetupReferenceSlot = &f->setup,
      .referenceSlotCount = idr ? 0u : 1u,
      .pReferenceSlots = idr ? NULL : &f->ref,
      .precedingExternallyEncodedBytes = 0,
   };
}

/* 一套 H.265 一帧的入参（FFmpeg 的每帧填法）。 */
struct h265_frame {
   VkVideoPictureResourceInfoKHR src;
   VkVideoPictureResourceInfoKHR dpb;
   StdVideoEncodeH265ReferenceInfo ref_info;
   VkVideoEncodeH265DpbSlotInfoKHR setup_dpb;
   StdVideoEncodeH265ReferenceListsInfo ref_lists;
   VkVideoReferenceSlotInfoKHR setup;
   StdVideoEncodeH265PictureInfo picture;
   StdVideoEncodeH265SliceSegmentHeader slice;
   VkVideoEncodeH265NaluSliceSegmentInfoKHR slice_entry;
   VkVideoEncodeH265PictureInfoKHR picture_info;
   VkVideoEncodeInfoKHR info;
};

static void
h265_frame_init(struct h265_frame *f, bool idr)
{
   memset(f, 0, sizeof(*f));

   f->src = (VkVideoPictureResourceInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR,
      .codedOffset = { 0, 0 },
      .codedExtent = { 320, 240 },
      .baseArrayLayer = 0,
      .imageViewBinding = (VkImageView)(uintptr_t)0x4100,
   };
   f->dpb = (VkVideoPictureResourceInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR,
      .codedOffset = { 0, 0 },
      .codedExtent = { 320, 240 },
      .baseArrayLayer = 1,
      .imageViewBinding = (VkImageView)(uintptr_t)0x4101,
   };

   f->ref_info = (StdVideoEncodeH265ReferenceInfo){
      .flags = { 0 },
      .pic_type = idr ? STD_VIDEO_H265_PICTURE_TYPE_IDR
                      : STD_VIDEO_H265_PICTURE_TYPE_P,
      .PicOrderCntVal = 0,
      .TemporalId = 0,
   };
   f->setup_dpb = (VkVideoEncodeH265DpbSlotInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_DPB_SLOT_INFO_KHR,
      .pStdReferenceInfo = &f->ref_info,
   };
   f->setup = (VkVideoReferenceSlotInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR,
      .pNext = &f->setup_dpb,
      .slotIndex = 0,
      .pPictureResource = &f->dpb,
   };
   f->ref_lists = (StdVideoEncodeH265ReferenceListsInfo){
      .flags = { 0 },
      .num_ref_idx_l0_active_minus1 = 0,
      .num_ref_idx_l1_active_minus1 = 0,
      .RefPicList0 = { 0 },
      .RefPicList1 = { 0 },
      .list_entry_l0 = { 0 },
      .list_entry_l1 = { 0 },
   };
   f->picture = (StdVideoEncodeH265PictureInfo){
      .flags =
         {
            .is_reference = 1,
            .IrapPicFlag = idr ? 1u : 0u,
            .pic_output_flag = 1,
            .short_term_ref_pic_set_sps_flag = 0,
            .slice_temporal_mvp_enabled_flag = 0,
         },
      .pic_type = idr ? STD_VIDEO_H265_PICTURE_TYPE_IDR
                      : STD_VIDEO_H265_PICTURE_TYPE_P,
      .sps_video_parameter_set_id = 0,
      .pps_seq_parameter_set_id = 0,
      .pps_pic_parameter_set_id = 0,
      .PicOrderCntVal = 0,
      .TemporalId = 0,
      .pRefLists = &f->ref_lists,
   };
   f->slice = (StdVideoEncodeH265SliceSegmentHeader){
      .flags =
         {
            .first_slice_segment_in_pic_flag = 1,
            .dependent_slice_segment_flag = 0,
            .slice_sao_luma_flag = 1,
            .slice_sao_chroma_flag = 1,
            .num_ref_idx_active_override_flag = 0,
            .collocated_from_l0_flag = 1,
         },
      .slice_type = idr ? STD_VIDEO_H265_SLICE_TYPE_I
                        : STD_VIDEO_H265_SLICE_TYPE_P,
      .slice_segment_address = 0,
      .collocated_ref_idx = 0,
      .MaxNumMergeCand = 5,
      .slice_qp_delta = 0,
      .pWeightTable = NULL,
   };
   f->slice_entry = (VkVideoEncodeH265NaluSliceSegmentInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_NALU_SLICE_SEGMENT_INFO_KHR,
      .constantQp = 26,
      .pStdSliceSegmentHeader = &f->slice,
   };
   f->picture_info = (VkVideoEncodeH265PictureInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_PICTURE_INFO_KHR,
      .naluSliceSegmentEntryCount = 1,
      .pNaluSliceSegmentEntries = &f->slice_entry,
      .pStdPictureInfo = &f->picture,
   };
   f->info = (VkVideoEncodeInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_INFO_KHR,
      .pNext = &f->picture_info,
      .flags = 0,
      .dstBuffer = (VkBuffer)(uintptr_t)0x6100,
      .dstBufferOffset = 0,
      .dstBufferRange = 65536,
      .srcPictureResource = f->src,
      .pSetupReferenceSlot = &f->setup,
      .referenceSlotCount = 0,
      .pReferenceSlots = NULL,
      .precedingExternallyEncodedBytes = 0,
   };
}

/* 一条命令缓冲里最后一条记录（没有时 NULL）。 */
static struct panvk_video_cmd_record *
last_record(struct panvk_video_cmd_buffer *cmd)
{
   return cmd->records.tail;
}

/* 一条记录按种类数它的次序：第 index 条（从 0 起）的记录。 */
static struct panvk_video_cmd_record *
record_at(struct panvk_video_cmd_buffer *cmd, uint32_t index)
{
   struct panvk_video_cmd_record *record = cmd->records.head;

   while (record != NULL && index != 0u) {
      record = record->next;
      index--;
   }

   return record;
}

static struct panvk_video_cmd_encode *
encode_record(struct panvk_video_cmd_buffer *cmd)
{
   struct panvk_video_cmd_record *record = last_record(cmd);

   if (record == NULL || record->kind != PANVK_VIDEO_CMD_ENCODE) {
      CHECK(false, "the last record is not an ENCODE record");
      return NULL;
   }

   return panvk_video_cmd_record_payload(record);
}

/* ------------------------------------------------------------------ */
/* 用例 1：四态                                                        */
/* ------------------------------------------------------------------ */

static void
test_states(void)
{
   env_init(PANVK_QUEUE_FAMILY_VIDEO_DECODE);

   struct panvk_cmd_pool *pool = pool_create(PANVK_QUEUE_FAMILY_VIDEO_DECODE);
   VkCommandBuffer handle =
      command_buffer_allocate(pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
   struct panvk_video_cmd_buffer *cmd = video_cmd(handle);

   CHECK(cmd->vk.ops == &panvk_video_cmd_buffer_ops,
         "the video pool gives the video command buffer ops");
   CHECK(cmd->records.count == 0u, "a fresh command buffer has no records");

   const VkVideoSessionKHR session = (VkVideoSessionKHR)(uintptr_t)0x1000;
   const VkVideoSessionParametersKHR parameters =
      (VkVideoSessionParametersKHR)(uintptr_t)0x2000;

   /* 录制 */
   command_buffer_begin(handle);
   cmd_begin_coding(handle, session, parameters, NULL);
   CHECK(cmd->coding.active, "begin coding opens the recording scope");
   CHECK(cmd->records.count == 1u, "one record after begin coding");

   /* 结束 */
   cmd_end_coding(handle);
   CHECK(!cmd->coding.active, "end coding closes the recording scope");
   command_buffer_end(handle);
   CHECK(cmd->records.count == 2u, "two records after end coding");

   /* 复位 */
   command_buffer_reset(handle);
   CHECK(cmd->records.count == 0u, "reset drops the records");
   CHECK(!cmd->coding.active, "reset drops the recording scope");
   CHECK(cmd->active_queries.count == 0u, "reset drops the active queries");
   CHECK(!cmd->rc_expect.known, "reset drops the expected rate control state");

   /* 再录制 */
   command_buffer_begin(handle);
   cmd_begin_coding(handle, session, parameters, NULL);
   cmd_control(handle, VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR, NULL);
   cmd_end_coding(handle);
   command_buffer_end(handle);
   CHECK(cmd->records.count == 3u, "re-recording gives %u records, want 3",
         cmd->records.count);

   /* 编码族的池同样给出视频的一份 ops：两个视频族共用同一个命令缓冲类型与同一张
    * ops 表，应用的编码命令在编码族分出的命令缓冲上才记得到记录。 */
   {
      struct panvk_cmd_pool *enc_pool =
         pool_create(PANVK_QUEUE_FAMILY_VIDEO_ENCODE);

      CHECK(enc_pool->vk.command_buffer_ops == &panvk_video_cmd_buffer_ops,
            "the encode family pool gives the video command buffer ops");

      VkCommandBuffer enc_handle =
         command_buffer_allocate(enc_pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY);

      CHECK(panvk_video_cmd_is_video(enc_handle),
            "a command buffer from the encode family pool is a video one");

      panvk_DestroyCommandPool(device_handle(),
                               panvk_cmd_pool_to_handle(enc_pool), NULL);
   }

   panvk_DestroyCommandPool(device_handle(), panvk_cmd_pool_to_handle(pool),
                            NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 2、3：次序、载荷与录制之后的改写                                */
/* ------------------------------------------------------------------ */

/* 一个假的换算函数：核对会话，记下参数集对象的句柄（由用例核对是哪一份），经记录侧的
 * 分配器要 8 字节。 */
static uint32_t fake_translate_calls;
static VkVideoSessionParametersKHR fake_translate_parameters;

static bool
fake_translate(struct panvk_video_cmd_buffer *cmd, VkVideoSessionKHR session,
               VkVideoSessionParametersKHR parameters, uint32_t codec,
               const VkVideoEncodeInfoKHR *pEncodeInfo,
               struct panvk_video_cmd_translated *out, char *why,
               size_t why_size)
{
   (void)why;
   (void)why_size;

   fake_translate_calls++;
   fake_translate_parameters = parameters;
   CHECK(session == (VkVideoSessionKHR)(uintptr_t)0x1000,
         "the translate gets the session of the coding scope");
   CHECK(codec == (uint32_t)PANVK_VIDEO_ENC_CODEC_H264 ||
            codec == (uint32_t)PANVK_VIDEO_ENC_CODEC_H265,
         "the translate gets codec %u, want H.264 or H.265", codec);
   CHECK(pEncodeInfo != NULL, "the translate gets the encode info");

   out->data = panvk_video_cmd_alloc(cmd, 8);
   out->size = 8;
   if (out->data != NULL)
      memset(out->data, 0xa5, 8);

   return out->data != NULL;
}

static void
test_records(void)
{
   struct enc_params_objects params;

   /* 覆盖位的参数集部分从 BEGIN_CODING 绑定的参数对象里查，因此给一个真的对象：
    * 这里的 library 一份各项已是库的取值，覆盖不改它（参数集的位为 0）。 */
   params_objects_create(&params);
   env_init(PANVK_QUEUE_FAMILY_VIDEO_DECODE);

   struct panvk_cmd_pool *pool = pool_create(PANVK_QUEUE_FAMILY_VIDEO_DECODE);
   VkCommandBuffer handle =
      command_buffer_allocate(pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
   struct panvk_video_cmd_buffer *cmd = video_cmd(handle);

   panvk_video_enc_cmd_set_translate(PANVK_VIDEO_ENC_CODEC_H264, fake_translate);
   fake_translate_calls = 0;

   struct h264_frame idr;
   struct h264_frame p;

   h264_frame_init(&idr, true);
   h264_frame_init(&p, false);
   /* 参数集编号取自 picture info（FFmpeg 每帧按 SPS、PPS 的编号填） */
   idr.picture.seq_parameter_set_id = 1;
   idr.picture.pic_parameter_set_id = 2;
   /* IDR 帧带内联查询（FFmpeg 的每帧都用一个查询）；P 帧用录制时的活动查询 */
   idr.picture_info.pNext = &idr.query;

   command_buffer_begin(handle);
   cmd_begin_coding(handle, (VkVideoSessionKHR)(uintptr_t)0x1000,
                    params.library, NULL);
   offline->dev.vk.dispatch_table.CmdEncodeVideoKHR(handle, &idr.info);

   /* 活动查询：起一条，P 帧记它 */
   offline->dev.vk.dispatch_table.CmdBeginQuery(
      handle, (VkQueryPool)(uintptr_t)0x3100, 3, 0);
   offline->dev.vk.dispatch_table.CmdEncodeVideoKHR(handle, &p.info);
   offline->dev.vk.dispatch_table.CmdEndQuery(handle,
                                              (VkQueryPool)(uintptr_t)0x3100, 3);
   cmd_end_coding(handle);
   command_buffer_end(handle);

   CHECK(cmd->records.count == 6u, "record count is %u, want 6",
         cmd->records.count);

   {
      enum panvk_video_cmd_kind expected[6] = {
         PANVK_VIDEO_CMD_BEGIN_CODING,
         PANVK_VIDEO_CMD_ENCODE,
         PANVK_VIDEO_CMD_BEGIN_QUERY,
         PANVK_VIDEO_CMD_ENCODE,
         PANVK_VIDEO_CMD_END_QUERY,
         PANVK_VIDEO_CMD_END_CODING,
      };

      for (uint32_t i = 0; i < 6u; i++) {
         struct panvk_video_cmd_record *record = record_at(cmd, i);

         CHECK(record != NULL && record->kind == expected[i],
               "record %u is kind %u, want %u", i,
               record != NULL ? record->kind : PANVK_VIDEO_CMD_KIND_COUNT,
               (uint32_t)expected[i]);
      }
   }

   CHECK(fake_translate_calls == 2u, "the translate ran %u times, want 2",
         fake_translate_calls);

   /* IDR 的载荷 */
   {
      struct panvk_video_cmd_record *record = record_at(cmd, 1);
      struct panvk_video_cmd_encode *encode =
         record != NULL ? panvk_video_cmd_record_payload(record) : NULL;

      if (encode != NULL) {
         CHECK(encode->flags == 0u, "ENCODE flags 0x%08x", (unsigned)encode->flags);
         CHECK(encode->codec == (uint32_t)PANVK_VIDEO_ENC_CODEC_H264,
               "ENCODE codec %u", encode->codec);
         CHECK(encode->src.coded_extent.width == 320u &&
                  encode->src.coded_extent.height == 240u &&
                  encode->src.base_array_layer == 0u &&
                  encode->src.image_view == (VkImageView)(uintptr_t)0x4000,
               "ENCODE source picture");
         CHECK(encode->dst_buffer == (VkBuffer)(uintptr_t)0x6000 &&
                  encode->dst_offset == 128u && encode->dst_range == 65536u,
               "ENCODE bitstream buffer");
         CHECK(encode->constant_qp == 26, "ENCODE constantQp %d",
               encode->constant_qp);
         CHECK(encode->has_setup && encode->setup.slot.slot_index == 0 &&
                  encode->setup.slot.picture.base_array_layer == 1u,
               "ENCODE setup slot");
         CHECK(encode->setup.has_ref_info &&
                  encode->setup.ref_info.h264.primary_pic_type ==
                     STD_VIDEO_H264_PICTURE_TYPE_IDR,
               "ENCODE setup reference info");
         CHECK(encode->ref_count == 0u, "the IDR frame has no reference slot");
         CHECK(encode->query.present &&
                  encode->query.pool == (VkQueryPool)(uintptr_t)0x3000 &&
                  encode->query.first == 7u && encode->query.count == 1u,
               "ENCODE inline query");
         /* 参数对象里的 SPS 1 与 PPS 2 各项已是库的取值（没有改过），片头也与硬件写
          * 的一致：覆盖位为 0，只有片头比较那一路走过。 */
         CHECK(encode->override_bits == 0u, "ENCODE override bits 0x%x",
               encode->override_bits);
         CHECK(encode->sps_id == 1u && encode->pps_id == 2u,
               "ENCODE parameter set ids (%u, %u), want (1, 2)", encode->sps_id,
               encode->pps_id);
         CHECK(!encode->unqualified, "ENCODE is qualified: %s", encode->why);
         CHECK(encode->translated.data != NULL && encode->translated.size == 8u,
               "ENCODE translated block");
         if (encode->translated.data != NULL)
            CHECK(((const uint8_t *)encode->translated.data)[0] == 0xa5u,
                  "ENCODE translated block holds the translate's bytes");
      }
   }

   /* P 帧的载荷：一个参考、活动查询、precedingExternallyEncodedBytes */
   {
      struct panvk_video_cmd_record *record = record_at(cmd, 3);
      struct panvk_video_cmd_encode *encode =
         record != NULL ? panvk_video_cmd_record_payload(record) : NULL;

      if (encode != NULL) {
         CHECK(encode->ref_count == 1u, "the P frame has one reference slot");
         CHECK(encode->refs[0].slot.slot_index == 0 &&
                  encode->refs[0].has_ref_info &&
                  encode->refs[0].ref_info.h264.FrameNum == 0u &&
                  encode->refs[0].ref_info.h264.PicOrderCnt == 0,
               "ENCODE reference slot");
         CHECK(encode->query.present &&
                  encode->query.pool == (VkQueryPool)(uintptr_t)0x3100 &&
                  encode->query.first == 3u && encode->query.count == 1u,
               "ENCODE active query (pool %p, query %u)",
               (const void *)encode->query.pool, encode->query.first);
      }
   }

   CHECK(fake_translate_parameters == params.library,
         "the translate gets the coding scope's parameters object (%p, want %p)",
         (const void *)fake_translate_parameters, (const void *)params.library);

   /* 录制返回之后改写本条命令的入参（idr.info 里的那一份）、片结构、参考数组与片
    * 数组：记录不变）。改 idr.src 不改本条命令的入参——
    * h264_frame_init 已把 src 按值拷进 info.srcPictureResource。 */
   idr.info.srcPictureResource.codedOffset.x = 16;
   idr.info.srcPictureResource.codedExtent.width = 1920;
   idr.info.srcPictureResource.imageViewBinding = (VkImageView)(uintptr_t)0x9999;
   idr.slice.cabac_init_idc = STD_VIDEO_H264_CABAC_INIT_IDC_2;
   idr.slice.flags.num_ref_idx_active_override_flag = 1;
   idr.picture.primary_pic_type = STD_VIDEO_H264_PICTURE_TYPE_B;
   idr.picture.frame_num = 77;
   idr.picture_info.naluSliceEntryCount = 0;
   idr.slice_entry.constantQp = 51;
   idr.ref_info.FrameNum = 55;
   p.ref.slotIndex = 9;
   p.dpb.codedExtent.width = 64;
   idr.query.firstQuery = 99;

   {
      struct panvk_video_cmd_encode *idr_encode =
         panvk_video_cmd_record_payload(record_at(cmd, 1));
      struct panvk_video_cmd_encode *p_encode =
         panvk_video_cmd_record_payload(record_at(cmd, 3));

      CHECK(idr_encode->src.coded_offset.x == 0 &&
               idr_encode->src.coded_extent.width == 320,
            "the ENCODE source picture is unchanged after the app rewrites it");
      CHECK(idr_encode->src.image_view == (VkImageView)(uintptr_t)0x4000,
            "the ENCODE image view is unchanged");
      CHECK(idr_encode->constant_qp == 26, "the ENCODE constantQp is unchanged");
      CHECK(idr_encode->setup.ref_info.h264.FrameNum == 0u,
            "the ENCODE reference info is unchanged");
      /* 片头改成 cabac_init_idc 2 与 override 1 之后，覆盖位仍只含录制时算出的值
       * （片头与硬件一致、参数集未改，因此为 0）。 */
      CHECK(idr_encode->override_bits == 0u,
            "the ENCODE override bits are 0x%x after the app rewrites the slice "
            "header", idr_encode->override_bits);
      /* 查询：应用改 firstQuery 不影响已记下的查询号 */
      CHECK(idr_encode->query.first == 7u,
            "the ENCODE query is %u after the app rewrites it",
            idr_encode->query.first);
      /* P 帧参考槽：应用改 slotIndex 与图像的 codedExtent 不影响记录 */
      CHECK(p_encode->ref_count == 1u &&
               p_encode->refs[0].slot.slot_index == 0,
            "the ENCODE reference slot index is %d after the app rewrites it",
            p_encode->refs[0].slot.slot_index);
      CHECK(p_encode->refs[0].slot.picture.coded_extent.width == 320u &&
               p_encode->refs[0].slot.picture.coded_extent.height == 240u,
            "the ENCODE reference extent is %ux%u after the app rewrites it",
            p_encode->refs[0].slot.picture.coded_extent.width,
            p_encode->refs[0].slot.picture.coded_extent.height);
   }

   /* H.265 的 IDR：另一种格式的载荷（片条目与 picture info 的结构不同） */
   {
      struct h265_frame h265;

      h265_frame_init(&h265, true);
      h265.picture.pps_seq_parameter_set_id = 1;
      h265.picture.pps_pic_parameter_set_id = 3;
      panvk_video_enc_cmd_set_translate(PANVK_VIDEO_ENC_CODEC_H265,
                                        fake_translate);
      command_buffer_reset(handle);
      command_buffer_begin(handle);
      /* 参数对象是 H.264 的一份：编码格式与对象不符，参数集的位回 0（查编号在哪个
       * 位图上取决于格式，不符时不猜），片头比较仍然。 */
      cmd_begin_coding(handle, (VkVideoSessionKHR)(uintptr_t)0x1000,
                       params.library, NULL);
      offline->dev.vk.dispatch_table.CmdEncodeVideoKHR(handle, &h265.info);
      command_buffer_end(handle);

      struct panvk_video_cmd_encode *encode = encode_record(cmd);

      CHECK(fake_translate_parameters == params.library,
            "the H.265 translate gets the H.264 parameters object (%p)",
            (const void *)fake_translate_parameters);
      if (encode != NULL) {
         CHECK(encode->codec == (uint32_t)PANVK_VIDEO_ENC_CODEC_H265,
               "H.265 ENCODE codec %u", encode->codec);
         CHECK(encode->src.coded_extent.width == 320u, "H.265 ENCODE source");
         CHECK(encode->sps_id == 1u && encode->pps_id == 3u,
               "H.265 ENCODE parameter set ids (%u, %u), want (1, 3)",
               encode->sps_id, encode->pps_id);
         CHECK(encode->setup.has_ref_info &&
                  encode->setup.ref_info.h265.pic_type ==
                     STD_VIDEO_H265_PICTURE_TYPE_IDR,
               "H.265 ENCODE setup reference info");
         /* 片头 MaxNumMergeCand 5：库写 2，覆盖位置位 */
         CHECK((encode->override_bits &
                PANVK_VIDEO_ENC_CMD_OVERRIDE_MERGE) != 0u,
               "H.265 override bits 0x%x carry the merge candidate difference",
               encode->override_bits);
         CHECK((encode->override_bits &
                PANVK_VIDEO_ENC_CMD_OVERRIDE_PARAMETER_SET) == 0u,
               "H.265 override bits 0x%x carry no parameter set bit for an H.264 "
               "object", encode->override_bits);
         CHECK(!encode->unqualified, "H.265 ENCODE is qualified: %s",
               encode->why);
      }
   }

   /* 参数集改过：同一帧换成 FFmpeg 的缺省参数对象（SPS 1 与 PPS 2 都被覆盖改过），
    * 参数集的位为真；片头仍是那一份与硬件一致的（片头比较的位不变）。 */
   {
      struct h264_frame f;

      h264_frame_init(&f, true);
      f.picture.seq_parameter_set_id = 1;
      f.picture.pic_parameter_set_id = 2;
      command_buffer_reset(handle);
      command_buffer_begin(handle);
      cmd_begin_coding(handle, (VkVideoSessionKHR)(uintptr_t)0x1000,
                       params.changed, NULL);
      offline->dev.vk.dispatch_table.CmdEncodeVideoKHR(handle, &f.info);
      command_buffer_end(handle);

      struct panvk_video_cmd_encode *encode = encode_record(cmd);

      CHECK(fake_translate_parameters == params.changed,
            "the translate gets the changed parameters object (%p)",
            (const void *)fake_translate_parameters);
      if (encode != NULL) {
         CHECK((encode->override_bits &
                PANVK_VIDEO_ENC_CMD_OVERRIDE_PARAMETER_SET) != 0u,
               "ENCODE override bits 0x%x lack the parameter set bit for "
               "overridden SPS 1 and PPS 2", encode->override_bits);
         CHECK(encode->override_bits ==
                  PANVK_VIDEO_ENC_CMD_OVERRIDE_PARAMETER_SET,
               "ENCODE override bits 0x%x, want only the parameter set bit",
               encode->override_bits);
         CHECK(!encode->unqualified, "ENCODE with overrides is qualified: %s",
               encode->why);
      }
   }

   panvk_video_enc_cmd_set_translate(PANVK_VIDEO_ENC_CODEC_H264, NULL);
   panvk_video_enc_cmd_set_translate(PANVK_VIDEO_ENC_CODEC_H265, NULL);

   panvk_DestroyCommandPool(device_handle(), panvk_cmd_pool_to_handle(pool),
                            NULL);
   env_fini();
   params_objects_destroy(&params);
}

/* ------------------------------------------------------------------ */
/* 用例 4：CONTROL 的码率与质量级别                                     */
/* ------------------------------------------------------------------ */

/* 一份码率信息：模式、一层的平均与峰值码率、帧率、两个缓冲时长，以及格式专用的
 * 码率信息（GOP、IDR 周期、B 帧数、时域层数）。 */
struct rc_case {
   VkVideoEncodeH264RateControlLayerInfoKHR layer_h264;
   VkVideoEncodeRateControlLayerInfoKHR layer;
   VkVideoEncodeH264RateControlInfoKHR rate_h264;
   VkVideoEncodeRateControlInfoKHR info;
};

static void
rc_case_init(struct rc_case *c, VkVideoEncodeRateControlModeFlagBitsKHR mode,
             uint64_t average, uint64_t peak, uint32_t fps_num, uint32_t fps_den)
{
   memset(c, 0, sizeof(*c));

   c->layer_h264 = (VkVideoEncodeH264RateControlLayerInfoKHR){
      .sType =
         VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_RATE_CONTROL_LAYER_INFO_KHR,
      .useMinQp = VK_FALSE,
      .useMaxQp = VK_FALSE,
   };
   c->layer = (VkVideoEncodeRateControlLayerInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_RATE_CONTROL_LAYER_INFO_KHR,
      .pNext = &c->layer_h264,
      .averageBitrate = average,
      .maxBitrate = peak,
      .frameRateNumerator = fps_num,
      .frameRateDenominator = fps_den,
   };
   c->rate_h264 = (VkVideoEncodeH264RateControlInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_RATE_CONTROL_INFO_KHR,
      .gopFrameCount = 60,
      .idrPeriod = 60,
      .consecutiveBFrameCount = 0,
      .temporalLayerCount = 1,
   };
   c->info = (VkVideoEncodeRateControlInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_RATE_CONTROL_INFO_KHR,
      .pNext = &c->rate_h264,
      .rateControlMode = mode,
      .layerCount = 1,
      .pLayers = &c->layer,
      .virtualBufferSizeInMs = 0,
      .initialVirtualBufferSizeInMs = 1000,
   };
}

static void
test_control(void)
{
   env_init(PANVK_QUEUE_FAMILY_VIDEO_DECODE);

   struct panvk_cmd_pool *pool = pool_create(PANVK_QUEUE_FAMILY_VIDEO_DECODE);
   VkCommandBuffer handle =
      command_buffer_allocate(pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
   struct panvk_video_cmd_buffer *cmd = video_cmd(handle);

   /* 例 1：RESET|ENCODE_RATE_CONTROL，CBR 4 Mbit/s、30/1、GOP 60（参考脚本第 8 节
    * 的第三行） */
   {
      struct rc_case c;

      rc_case_init(&c, VK_VIDEO_ENCODE_RATE_CONTROL_MODE_CBR_BIT_KHR, 4000000u,
                   4000000u, 30u, 1u);
      command_buffer_begin(handle);
      cmd_begin_coding(handle, (VkVideoSessionKHR)(uintptr_t)0x1000,
                       (VkVideoSessionParametersKHR)(uintptr_t)0x2000, NULL);
      cmd_control(handle,
                  VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR |
                     VK_VIDEO_CODING_CONTROL_ENCODE_RATE_CONTROL_BIT_KHR,
                  &c.info);
      command_buffer_end(handle);

      struct panvk_video_cmd_record *record = last_record(cmd);
      struct panvk_video_cmd_control *control =
         record != NULL ? panvk_video_cmd_record_payload(record) : NULL;

      if (control != NULL) {
         CHECK(control->flags == (VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR |
                                  VK_VIDEO_CODING_CONTROL_ENCODE_RATE_CONTROL_BIT_KHR),
               "CONTROL flags 0x%08x", (unsigned)control->flags);
         CHECK(control->rc_present, "CONTROL carries the rate control state");
         CHECK(!control->rc_rejected, "the CBR parameters are accepted: %s",
               control->rc_reject_field);
         CHECK(control->rc.mode == PANVK_VIDEO_ENC_RC_CBR,
               "CONTROL rate control mode %u", (unsigned)control->rc.mode);
         CHECK(control->rc.average_bitrate == 4000000u &&
                  control->rc.peak_bitrate == 4000000u,
               "CONTROL bitrates");
         CHECK(control->rc.frame_rate_num == 30u &&
                  control->rc.frame_rate_den == 1u,
               "CONTROL frame rate");
         CHECK(control->rc.layer_count == 1u, "CONTROL layer count %u",
               control->rc.layer_count);
         CHECK(control->rc.gop_length == 60u && control->rc.idr_period == 60u,
               "CONTROL GOP %u and IDR period %u", control->rc.gop_length,
               control->rc.idr_period);
         CHECK(control->initial_virtual_buffer_ms == 1000u,
               "CONTROL initial virtual buffer %u ms",
               control->initial_virtual_buffer_ms);
         CHECK(cmd->rc_expect.known &&
                  cmd->rc_expect.value.mode ==
                     (uint32_t)VK_VIDEO_ENCODE_RATE_CONTROL_MODE_CBR_BIT_KHR,
               "the accepted state becomes the expected one");
      }
   }

   /* 例 2：DEFAULT 模式（脚本第一行）：不进库的模型，换算给 FIXED_QP */
   {
      struct rc_case c;

      rc_case_init(&c, VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DEFAULT_KHR, 0, 0, 0, 0);
      c.info.layerCount = 0;
      c.info.pLayers = NULL;
      command_buffer_reset(handle);
      command_buffer_begin(handle);
      cmd_begin_coding(handle, (VkVideoSessionKHR)(uintptr_t)0x1000,
                       (VkVideoSessionParametersKHR)(uintptr_t)0x2000, NULL);
      cmd_control(handle,
                  VK_VIDEO_CODING_CONTROL_ENCODE_RATE_CONTROL_BIT_KHR,
                  &c.info);
      command_buffer_end(handle);

      struct panvk_video_cmd_control *control = panvk_video_cmd_record_payload(
         last_record(cmd));

      CHECK(control->rc_present && !control->rc_rejected,
            "the DEFAULT mode is accepted");
      CHECK(control->rc.mode == PANVK_VIDEO_ENC_RC_DEFAULT,
            "DEFAULT maps to the default mode, got %u",
            (unsigned)control->rc.mode);
   }

   /* 例 3：脚本第 8 节的三例拒绝（平均码率 999、峰值低于平均、帧率分母 70000） */
   {
      struct rc_case cases[3];
      const char *fields[3] = { "averageBitrate", "maxBitrate",
                                "frameRateDenominator" };

      rc_case_init(&cases[0], VK_VIDEO_ENCODE_RATE_CONTROL_MODE_CBR_BIT_KHR, 999u,
                   999u, 30u, 1u);
      rc_case_init(&cases[1], VK_VIDEO_ENCODE_RATE_CONTROL_MODE_VBR_BIT_KHR,
                   4000000u, 3000000u, 30u, 1u);
      rc_case_init(&cases[2], VK_VIDEO_ENCODE_RATE_CONTROL_MODE_CBR_BIT_KHR,
                   4000000u, 4000000u, 30u, 70000u);

      command_buffer_reset(handle);
      command_buffer_begin(handle);
      cmd_begin_coding(handle, (VkVideoSessionKHR)(uintptr_t)0x1000,
                       (VkVideoSessionParametersKHR)(uintptr_t)0x2000, NULL);

      for (uint32_t i = 0; i < 3u; i++) {
         cmd_control(handle,
                     VK_VIDEO_CODING_CONTROL_ENCODE_RATE_CONTROL_BIT_KHR,
                     &cases[i].info);

         struct panvk_video_cmd_control *control =
            panvk_video_cmd_record_payload(last_record(cmd));

         CHECK(control->rc_present && control->rc_rejected,
               "rate control case %u is recorded as refused", i);
         CHECK(strcmp(control->rc_reject_field, fields[i]) == 0,
               "rate control case %u names field %s, want %s", i,
               control->rc_reject_field, fields[i]);
      }

      command_buffer_end(handle);
   }

   /* 例 4：质量级别（能力报 1 级：0 受理、1 拒绝并记一行） */
   {
      const VkVideoEncodeQualityLevelInfoKHR level0 = {
         .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_QUALITY_LEVEL_INFO_KHR,
         .qualityLevel = 0,
      };
      const VkVideoEncodeQualityLevelInfoKHR level1 = {
         .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_QUALITY_LEVEL_INFO_KHR,
         .qualityLevel = 1,
      };

      command_buffer_reset(handle);
      command_buffer_begin(handle);
      cmd_control(handle, VK_VIDEO_CODING_CONTROL_ENCODE_QUALITY_LEVEL_BIT_KHR,
                  &level0);

      struct panvk_video_cmd_control *control =
         panvk_video_cmd_record_payload(last_record(cmd));

      CHECK(control->has_quality_level && control->quality_level == 0u,
            "quality level 0 is recorded");

      cmd_control(handle, VK_VIDEO_CODING_CONTROL_ENCODE_QUALITY_LEVEL_BIT_KHR,
                  &level1);
      control = panvk_video_cmd_record_payload(last_record(cmd));
      CHECK(!control->has_quality_level,
            "quality level 1 is not recorded (the capability reports 1 level)");
      CHECK(cmd->diag.count[PANVK_VIDEO_CMD_REASON_CONTROL_QUALITY] == 1u,
            "the quality level refusal wrote %u reason lines, want 1",
            cmd->diag.count[PANVK_VIDEO_CMD_REASON_CONTROL_QUALITY]);
      command_buffer_end(handle);
   }

   /* 例 5：BEGIN_CODING 的码率信息只作核对：两次不同的声明写一行、不拒绝 */
   {
      struct rc_case cbr;
      struct rc_case vbr;

      rc_case_init(&cbr, VK_VIDEO_ENCODE_RATE_CONTROL_MODE_CBR_BIT_KHR, 4000000u,
                   4000000u, 30u, 1u);
      rc_case_init(&vbr, VK_VIDEO_ENCODE_RATE_CONTROL_MODE_VBR_BIT_KHR, 4000000u,
                   6000000u, 30u, 1u);

      command_buffer_reset(handle);
      command_buffer_begin(handle);
      cmd_begin_coding(handle, (VkVideoSessionKHR)(uintptr_t)0x1000,
                       (VkVideoSessionParametersKHR)(uintptr_t)0x2000, &cbr.info);
      cmd_end_coding(handle);
      cmd_begin_coding(handle, (VkVideoSessionKHR)(uintptr_t)0x1000,
                       (VkVideoSessionParametersKHR)(uintptr_t)0x2000, &vbr.info);
      cmd_end_coding(handle);
      command_buffer_end(handle);

      CHECK(cmd->diag.count[PANVK_VIDEO_CMD_REASON_BEGIN_RC_MISMATCH] == 1u,
            "the begin coding mismatch wrote %u reason lines, want 1",
            cmd->diag.count[PANVK_VIDEO_CMD_REASON_BEGIN_RC_MISMATCH]);
      CHECK(cmd->records.count == 4u,
            "both coding scopes are recorded (%u records)", cmd->records.count);
   }

   /* 例 6：BEGIN_CODING 不带码率信息（FFmpeg 对每个 force_idr 帧给空的 pNext）。规范
    * 把这条结构定义为"期望的当前码率状态"，缺省即不作声明：既不比较，也不改本命令
    * 缓冲记下的期望。照零值比较会为每个 IDR 写一行假的不一致，还会把期望清成零。
    * 三段编码范围在同一次录制里，期望不经过复位。 */
   {
      struct rc_case cbr;
      uint32_t before;

      rc_case_init(&cbr, VK_VIDEO_ENCODE_RATE_CONTROL_MODE_CBR_BIT_KHR, 4000000u,
                   4000000u, 30u, 1u);
      command_buffer_reset(handle);
      command_buffer_begin(handle);

      /* 第一段：不带码率信息，此前没有期望值，因此只记不比 */
      cmd_begin_coding(handle, (VkVideoSessionKHR)(uintptr_t)0x1000,
                       VK_NULL_HANDLE, NULL);
      cmd_end_coding(handle);
      before = cmd->diag.count[PANVK_VIDEO_CMD_REASON_BEGIN_RC_MISMATCH];
      CHECK(!cmd->rc_expect.known,
            "a begin coding without rate control info recorded an expectation");

      /* 码率控制成为期望 */
      cmd_control(handle,
                  VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR |
                     VK_VIDEO_CODING_CONTROL_ENCODE_RATE_CONTROL_BIT_KHR,
                  &cbr.info);
      CHECK(cmd->rc_expect.known &&
               cmd->rc_expect.value.mode ==
                  (uint32_t)VK_VIDEO_ENCODE_RATE_CONTROL_MODE_CBR_BIT_KHR,
            "the accepted CBR state is the expected one (mode 0x%x)",
            cmd->rc_expect.value.mode);

      /* 第二段：不带码率信息，有期望值：不比、也不改期望 */
      cmd_begin_coding(handle, (VkVideoSessionKHR)(uintptr_t)0x1000,
                       VK_NULL_HANDLE, NULL);
      cmd_end_coding(handle);

      CHECK(cmd->diag.count[PANVK_VIDEO_CMD_REASON_BEGIN_RC_MISMATCH] == before,
            "a begin coding without rate control info wrote %u mismatch line(s), "
            "want %u",
            cmd->diag.count[PANVK_VIDEO_CMD_REASON_BEGIN_RC_MISMATCH], before);
      CHECK(cmd->rc_expect.known &&
               cmd->rc_expect.value.mode ==
                  (uint32_t)VK_VIDEO_ENCODE_RATE_CONTROL_MODE_CBR_BIT_KHR,
            "a begin coding without rate control info changed the expected mode "
            "to 0x%x",
            cmd->rc_expect.value.mode);

      /* 第三段：带同一份码率信息，与保留下来的期望相同，同样不写不一致 */
      cmd_begin_coding(handle, (VkVideoSessionKHR)(uintptr_t)0x1000,
                       VK_NULL_HANDLE, &cbr.info);
      cmd_end_coding(handle);
      command_buffer_end(handle);

      CHECK(cmd->diag.count[PANVK_VIDEO_CMD_REASON_BEGIN_RC_MISMATCH] == before,
            "the matching rate control info after an absent one wrote %u "
            "mismatch line(s), want %u",
            cmd->diag.count[PANVK_VIDEO_CMD_REASON_BEGIN_RC_MISMATCH], before);
   }

   panvk_DestroyCommandPool(device_handle(), panvk_cmd_pool_to_handle(pool),
                            NULL);
   env_fini();
}

/* ------------------------------------------------------------------ */
/* 用例 5：七种录制拒绝                                                */
/* ------------------------------------------------------------------ */

/* why 的开头是字段与取值，人读原因在分号之后：执行一侧按 why 写查询的错误行，定长的
 * why 装不下时截掉的是后面的散文，字段与取值一定留在开头。 */
static void
check_why_note(const char *why, const char *field, int64_t value)
{
   char want[96];
   int written = snprintf(want, sizeof(want), "field=%s value=%" PRId64 "; ",
                          field, value);

   if (written <= 0 || (size_t)written >= sizeof(want)) {
      CHECK(false, "the expected note of field %s does not fit in %zu bytes",
            field, sizeof(want));
      return;
   }
   CHECK(strncmp(why, want, strlen(want)) == 0,
         "the reason does not start with \"%s\": %s", want, why);
}

static void
test_rejects(void)
{
   struct enc_params_objects params;

   env_init(PANVK_QUEUE_FAMILY_VIDEO_DECODE);

   struct panvk_cmd_pool *pool = pool_create(PANVK_QUEUE_FAMILY_VIDEO_DECODE);
   VkCommandBuffer handle =
      command_buffer_allocate(pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
   struct panvk_video_cmd_buffer *cmd = video_cmd(handle);

   /* 换算装一个：拒绝要在换算之前判定 */
   panvk_video_enc_cmd_set_translate(PANVK_VIDEO_ENC_CODEC_H264, fake_translate);
   fake_translate_calls = 0;

   /* "没有换算"一例走到覆盖位那一步，参数对象因此给真的（各项已是库的取值） */
   params_objects_create(&params);

   command_buffer_begin(handle);
   cmd_begin_coding(handle, (VkVideoSessionKHR)(uintptr_t)0x1000,
                    params.library, NULL);

   /* 1. 片数不是 1 */
   {
      struct h264_frame f;

      h264_frame_init(&f, true);
      f.picture_info.naluSliceEntryCount = 2;
      offline->dev.vk.dispatch_table.CmdEncodeVideoKHR(handle, &f.info);

      struct panvk_video_cmd_encode *encode = encode_record(cmd);

      if (encode != NULL) {
         CHECK(encode->unqualified, "two slices are unqualified");
         CHECK(strstr(encode->why, "exactly one slice") != NULL,
               "the two-slice reason: %s", encode->why);
         check_why_note(encode->why, "naluSliceEntryCount", 2);
      }
   }

   /* 2. generatePrefixNalu 为真 */
   {
      struct h264_frame f;

      h264_frame_init(&f, true);
      f.picture_info.generatePrefixNalu = VK_TRUE;
      offline->dev.vk.dispatch_table.CmdEncodeVideoKHR(handle, &f.info);

      struct panvk_video_cmd_encode *encode = encode_record(cmd);

      if (encode != NULL) {
         CHECK(encode->unqualified, "a prefix NAL is unqualified");
         CHECK(strstr(encode->why, "prefix NAL") != NULL,
               "the prefix NAL reason: %s", encode->why);
         check_why_note(encode->why, "generatePrefixNalu", 1);
      }
   }

   /* 3. B 片 */
   {
      struct h264_frame f;

      h264_frame_init(&f, false);
      f.picture.primary_pic_type = STD_VIDEO_H264_PICTURE_TYPE_B;
      offline->dev.vk.dispatch_table.CmdEncodeVideoKHR(handle, &f.info);

      struct panvk_video_cmd_encode *encode = encode_record(cmd);

      if (encode != NULL) {
         CHECK(encode->unqualified, "a B picture is unqualified");
         CHECK(strstr(encode->why, "B pictures") != NULL, "the B reason: %s",
               encode->why);
         check_why_note(encode->why, "primary_pic_type",
                        (int64_t)STD_VIDEO_H264_PICTURE_TYPE_B);
      }
   }

   /* 4. 非 IDR 的 I 帧 */
   {
      struct h264_frame f;

      h264_frame_init(&f, true);
      f.picture.flags.IdrPicFlag = 0;
      f.picture.primary_pic_type = STD_VIDEO_H264_PICTURE_TYPE_I;
      offline->dev.vk.dispatch_table.CmdEncodeVideoKHR(handle, &f.info);

      struct panvk_video_cmd_encode *encode = encode_record(cmd);

      if (encode != NULL) {
         CHECK(encode->unqualified, "an I picture is unqualified");
         CHECK(strstr(encode->why, "not an IDR picture") != NULL,
               "the I reason: %s", encode->why);
         check_why_note(encode->why, "primary_pic_type",
                        (int64_t)STD_VIDEO_H264_PICTURE_TYPE_I);
      }
   }

   /* 5. 参考多于 1 */
   {
      struct h264_frame f;
      VkVideoReferenceSlotInfoKHR refs[2];

      h264_frame_init(&f, false);
      refs[0] = f.ref;
      refs[0].slotIndex = 0;
      refs[1] = f.ref;
      refs[1].slotIndex = 1;
      f.info.referenceSlotCount = 2;
      f.info.pReferenceSlots = refs;
      offline->dev.vk.dispatch_table.CmdEncodeVideoKHR(handle, &f.info);

      struct panvk_video_cmd_encode *encode = encode_record(cmd);

      if (encode != NULL) {
         CHECK(encode->unqualified, "two references are unqualified");
         CHECK(strstr(encode->why, "at most one reference") != NULL,
               "the references reason: %s", encode->why);
         check_why_note(encode->why, "referenceSlotCount", 2);
      }
   }

   /* 6. flags 非 0 */
   {
      struct h264_frame f;

      h264_frame_init(&f, true);
      f.info.flags = 1u;
      offline->dev.vk.dispatch_table.CmdEncodeVideoKHR(handle, &f.info);

      struct panvk_video_cmd_encode *encode = encode_record(cmd);

      if (encode != NULL) {
         CHECK(encode->unqualified, "non-zero flags are unqualified");
         CHECK(strstr(encode->why, "defines no bits") != NULL,
               "the flags reason: %s", encode->why);
         check_why_note(encode->why, "flags", 1);
      }
   }

   /* 7. codedOffset 不是 (0, 0)：编码的 codedOffsetGranularity 是 (0, 0)（encode.adoc
    * 的定义，VUID-08208），偏移 8,0 不合格。 */
   {
      struct h264_frame f;

      h264_frame_init(&f, true);
      f.src.codedOffset = (VkOffset2D){ 8, 0 };
      f.info.srcPictureResource = f.src;
      offline->dev.vk.dispatch_table.CmdEncodeVideoKHR(handle, &f.info);

      struct panvk_video_cmd_encode *encode = encode_record(cmd);

      if (encode != NULL) {
         CHECK(encode->unqualified, "a misaligned coded offset is unqualified");
         CHECK(strstr(encode->why, "codedOffsetGranularity 0x0") != NULL,
               "the codedOffset reason: %s", encode->why);
         /* value 是偏移的 x，y 在原因里。 */
         check_why_note(encode->why, "srcPictureResource.codedOffset", 8);
         CHECK(strstr(encode->why, "...") == NULL,
               "the codedOffset reason is cut: %s", encode->why);
      }
   }

   /* 7b. codedOffset 的 setup 槽：字段路径最长的一项（50 个字符）。字段与取值仍写在
    * 开头，整句原因也装进记录（why 192 字节），末尾不留省略号。 */
   {
      struct h264_frame f;

      h264_frame_init(&f, true);
      f.dpb.codedOffset = (VkOffset2D){ 8, 0 };
      offline->dev.vk.dispatch_table.CmdEncodeVideoKHR(handle, &f.info);

      struct panvk_video_cmd_encode *encode = encode_record(cmd);

      if (encode != NULL) {
         CHECK(encode->unqualified,
               "a misaligned setup coded offset is unqualified");
         check_why_note(encode->why,
                        "pSetupReferenceSlot->pPictureResource->codedOffset", 8);
         CHECK(strstr(encode->why, "codedOffsetGranularity 0x0") != NULL,
               "the setup codedOffset reason keeps the granularity: %s",
               encode->why);
         CHECK(strstr(encode->why, "...") == NULL,
               "the setup codedOffset reason is cut: %s", encode->why);
      }
   }

   /* 8. 没有换算函数：不合格，换算没有被调用 */
   {
      struct h264_frame f;

      panvk_video_enc_cmd_set_translate(PANVK_VIDEO_ENC_CODEC_H264, NULL);
      h264_frame_init(&f, true);
      offline->dev.vk.dispatch_table.CmdEncodeVideoKHR(handle, &f.info);

      struct panvk_video_cmd_encode *encode = encode_record(cmd);

      if (encode != NULL) {
         CHECK(encode->unqualified, "no translate is unqualified");
         CHECK(encode->translated.data == NULL, "no translate gives no block");
      }
      CHECK(fake_translate_calls == 0u,
            "the translate did not run in the reject cases (%u)",
            fake_translate_calls);
   }

   cmd_end_coding(handle);
   command_buffer_end(handle);

   /* 原因行各一次（同一原因只写第一次） */
   CHECK(cmd->diag.count[PANVK_VIDEO_CMD_REASON_ENCODE_SLICE_COUNT] == 1u,
         "slice count reason %u",
         cmd->diag.count[PANVK_VIDEO_CMD_REASON_ENCODE_SLICE_COUNT]);
   CHECK(cmd->diag.count[PANVK_VIDEO_CMD_REASON_ENCODE_PREFIX_NALU] == 1u,
         "prefix NAL reason %u",
         cmd->diag.count[PANVK_VIDEO_CMD_REASON_ENCODE_PREFIX_NALU]);
   CHECK(cmd->diag.count[PANVK_VIDEO_CMD_REASON_ENCODE_B_SLICE] == 1u,
         "B picture reason %u",
         cmd->diag.count[PANVK_VIDEO_CMD_REASON_ENCODE_B_SLICE]);
   CHECK(cmd->diag.count[PANVK_VIDEO_CMD_REASON_ENCODE_I_FRAME] == 1u,
         "I picture reason %u",
         cmd->diag.count[PANVK_VIDEO_CMD_REASON_ENCODE_I_FRAME]);
   CHECK(cmd->diag.count[PANVK_VIDEO_CMD_REASON_ENCODE_REFS] == 1u,
         "references reason %u",
         cmd->diag.count[PANVK_VIDEO_CMD_REASON_ENCODE_REFS]);
   CHECK(cmd->diag.count[PANVK_VIDEO_CMD_REASON_ENCODE_FLAGS] == 1u,
         "flags reason %u", cmd->diag.count[PANVK_VIDEO_CMD_REASON_ENCODE_FLAGS]);
   CHECK(cmd->diag.count[PANVK_VIDEO_CMD_REASON_ENCODE_CODED_OFFSET] == 2u,
         "coded offset reason %u (input and setup slot)",
         cmd->diag.count[PANVK_VIDEO_CMD_REASON_ENCODE_CODED_OFFSET]);
   CHECK(cmd->diag.count[PANVK_VIDEO_CMD_REASON_ENCODE_NO_TRANSLATE] == 1u,
         "no translate reason %u",
         cmd->diag.count[PANVK_VIDEO_CMD_REASON_ENCODE_NO_TRANSLATE]);
   CHECK(cmd->diag.unqualified == 9u, "unqualified count %u, want 9",
         cmd->diag.unqualified);

   panvk_video_enc_cmd_set_translate(PANVK_VIDEO_ENC_CODEC_H264, NULL);

   panvk_DestroyCommandPool(device_handle(), panvk_cmd_pool_to_handle(pool),
                            NULL);
   env_fini();
   params_objects_destroy(&params);
}

/* ------------------------------------------------------------------ */
/* 用例 6：覆盖位的纯函数                                              */
/* ------------------------------------------------------------------ */

static void
test_override_bits(void)
{
   struct h264_frame h264;
   struct h265_frame h265;
   uint32_t bits;

   /* H.264：FFmpeg 的片头与硬件写的一致（num_ref_idx_active_override_flag 0、
    * cabac_init_idc 0、direct_spatial 1 与 alpha/beta 由硬件按应用值写） */
   h264_frame_init(&h264, false);
   bits = panvk_video_enc_cmd_override_bits_h264(0u, &h264.picture, &h264.slice);
   CHECK(bits == 0u, "H.264 consistent slice header gives bits 0x%x", bits);

   /* 参数集的位按入参带出 */
   bits = panvk_video_enc_cmd_override_bits_h264(
      PANVK_VIDEO_ENC_CMD_OVERRIDE_PARAMETER_SET, &h264.picture, &h264.slice);
   CHECK(bits == PANVK_VIDEO_ENC_CMD_OVERRIDE_PARAMETER_SET,
         "H.264 keeps the parameter set bit (0x%x)", bits);

   /* cabac_init_idc 为 1：硬件写 0，置位 */
   h264.slice.cabac_init_idc = STD_VIDEO_H264_CABAC_INIT_IDC_1;
   bits = panvk_video_enc_cmd_override_bits_h264(0u, &h264.picture, &h264.slice);
   CHECK(bits == PANVK_VIDEO_ENC_CMD_OVERRIDE_CABAC_INIT,
         "H.264 cabac_init_idc 1 gives bits 0x%x, want 0x%x", bits,
         (uint32_t)PANVK_VIDEO_ENC_CMD_OVERRIDE_CABAC_INIT);
   h264.slice.cabac_init_idc = STD_VIDEO_H264_CABAC_INIT_IDC_0;

   /* num_ref_idx_active_override_flag 为 1：硬件写 0，置位 */
   h264.slice.flags.num_ref_idx_active_override_flag = 1;
   bits = panvk_video_enc_cmd_override_bits_h264(0u, &h264.picture, &h264.slice);
   CHECK(bits == PANVK_VIDEO_ENC_CMD_OVERRIDE_REF_IDX,
         "H.264 num_ref_idx_active_override_flag 1 gives bits 0x%x", bits);

   /* H.265：按编码库的片头取值（MaxNumMergeCand 2、collocated_from_l0_flag 1）为 0 */
   h265_frame_init(&h265, false);
   h265.slice.MaxNumMergeCand = 2;
   bits = panvk_video_enc_cmd_override_bits_h265(0u, &h265.picture, &h265.slice);
   CHECK(bits == 0u, "H.265 slice header with the library values gives bits 0x%x",
         bits);

   /* FFmpeg 的 MaxNumMergeCand 5：与库的 2 不同，置位 */
   h265.slice.MaxNumMergeCand = 5;
   bits = panvk_video_enc_cmd_override_bits_h265(0u, &h265.picture, &h265.slice);
   CHECK(bits == PANVK_VIDEO_ENC_CMD_OVERRIDE_MERGE,
         "H.265 MaxNumMergeCand 5 gives bits 0x%x, want 0x%x", bits,
         (uint32_t)PANVK_VIDEO_ENC_CMD_OVERRIDE_MERGE);
   h265.slice.MaxNumMergeCand = 2;

   /* collocated_from_l0_flag 0：硬件写 1，置位 */
   h265.slice.flags.collocated_from_l0_flag = 0;
   bits = panvk_video_enc_cmd_override_bits_h265(0u, &h265.picture, &h265.slice);
   CHECK(bits == PANVK_VIDEO_ENC_CMD_OVERRIDE_COLLOCATED,
         "H.265 collocated_from_l0_flag 0 gives bits 0x%x", bits);
   h265.slice.flags.collocated_from_l0_flag = 1;

   /* slice_temporal_mvp_enabled_flag 为 1：硬件写 0，置位 */
   h265.picture.flags.slice_temporal_mvp_enabled_flag = 1;
   bits = panvk_video_enc_cmd_override_bits_h265(0u, &h265.picture, &h265.slice);
   CHECK(bits == PANVK_VIDEO_ENC_CMD_OVERRIDE_TMVP,
         "H.265 slice_temporal_mvp_enabled_flag 1 gives bits 0x%x", bits);
   h265.picture.flags.slice_temporal_mvp_enabled_flag = 0;

   /* short_term_ref_pic_set_sps_flag 为 1：硬件写 0，置位 */
   h265.picture.flags.short_term_ref_pic_set_sps_flag = 1;
   bits = panvk_video_enc_cmd_override_bits_h265(0u, &h265.picture, &h265.slice);
   CHECK(bits == PANVK_VIDEO_ENC_CMD_OVERRIDE_RPS,
         "H.265 short_term_ref_pic_set_sps_flag 1 gives bits 0x%x", bits);
   h265.picture.flags.short_term_ref_pic_set_sps_flag = 0;

   /* 片头与 picture info 缺失时只回参数集的位 */
   CHECK(panvk_video_enc_cmd_override_bits_h264(0u, NULL, NULL) == 0u,
         "H.264 without a slice gives bits 0");
   CHECK(panvk_video_enc_cmd_override_bits_h265(
            PANVK_VIDEO_ENC_CMD_OVERRIDE_PARAMETER_SET, NULL, NULL) ==
            PANVK_VIDEO_ENC_CMD_OVERRIDE_PARAMETER_SET,
         "H.265 without picture info keeps the parameter set bit");
}

/* ------------------------------------------------------------------ */
/* 用例 7：入口层                                                      */
/* ------------------------------------------------------------------ */

/* 假的 3D 命令缓冲：只给入口层按 ops 判断用。 */
static struct vk_command_buffer fake_3d;

static struct vk_command_buffer *
fake_3d_command_buffer(void)
{
   memset(&fake_3d, 0, sizeof(fake_3d));
   vk_object_base_init(&offline->dev.vk, &fake_3d.base,
                       VK_OBJECT_TYPE_COMMAND_BUFFER);
   fake_3d.ops = &fake_3d_ops;
   return &fake_3d;
}

static void
test_layer(void)
{
   /* 编码族（族号 3，设备的族表为空时即种类）也装层 */
   env_init(PANVK_QUEUE_FAMILY_COUNT);
   layer_install(PANVK_QUEUE_FAMILY_VIDEO_ENCODE);

   CHECK(offline->dev.vk.dispatch_table.CmdEncodeVideoKHR ==
            panvk_video_CmdEncodeVideoKHR,
         "the encode entry is installed for the encode family");
   CHECK(offline->dev.vk.dispatch_table.CmdDecodeVideoKHR ==
            panvk_video_CmdDecodeVideoKHR,
         "the decode entry is installed for the encode family");

   /* 3D 命令缓冲：转发的入口走到下一层 */
   {
      VkCommandBuffer handle = (VkCommandBuffer)fake_3d_command_buffer();
      const VkCommandBufferBeginInfo begin_info = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      };
      const VkDependencyInfo dep = {
         .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
      };
      struct h264_frame f;

      next_stats_reset();
      CHECK(offline->dev.vk.dispatch_table.BeginCommandBuffer(handle,
                                                             &begin_info) ==
               VK_SUCCESS,
            "a 3D command buffer begins");
      offline->dev.vk.dispatch_table.CmdPipelineBarrier2(handle, &dep);

      CHECK(next_stats.begin_cmd_buffer == 1u,
            "the 3D begin reached the next layer %u times",
            next_stats.begin_cmd_buffer);
      CHECK(next_stats.pipeline_barrier2 == 1u,
            "the 3D barrier reached the next layer %u times",
            next_stats.pipeline_barrier2);

      /* 编码命令不是视频的一份：不记录、不转给下一层 */
      h264_frame_init(&f, true);
      offline->dev.vk.dispatch_table.CmdEncodeVideoKHR(handle, &f.info);
      CHECK(next_stats.encode_video == 0u,
            "the 3D encode command did not reach the next layer (%u)",
            next_stats.encode_video);
   }

   env_fini();

   /* 视频命令缓冲（解码族的池）：录像走视频的一份，不转给下一层 */
   env_init(PANVK_QUEUE_FAMILY_COUNT);
   layer_install(PANVK_QUEUE_FAMILY_VIDEO_DECODE);
   {
      struct panvk_cmd_pool *pool =
         pool_create(PANVK_QUEUE_FAMILY_VIDEO_DECODE);
      VkCommandBuffer handle =
         command_buffer_allocate(pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
      struct panvk_video_cmd_buffer *cmd = video_cmd(handle);
      struct h264_frame f;

      panvk_video_enc_cmd_set_translate(PANVK_VIDEO_ENC_CODEC_H264,
                                        fake_translate);
      next_stats_reset();

      command_buffer_begin(handle);
      /* 这一例只看记录条数与入口层的行为，参数对象给空（BEGIN_CODING 允许为空）：
       * 覆盖位的参数集部分因此为 0，片头比较仍然。 */
      cmd_begin_coding(handle, (VkVideoSessionKHR)(uintptr_t)0x1000,
                       VK_NULL_HANDLE, NULL);
      h264_frame_init(&f, true);
      offline->dev.vk.dispatch_table.CmdEncodeVideoKHR(handle, &f.info);
      cmd_end_coding(handle);
      command_buffer_end(handle);

      CHECK(cmd->records.count == 3u,
            "the video command buffer records the encode command (%u records)",
            cmd->records.count);
      CHECK(next_stats.begin_cmd_buffer == 0u &&
               next_stats.end_cmd_buffer == 0u &&
               next_stats.encode_video == 0u,
            "a video command buffer does not reach the next layer");

      panvk_video_enc_cmd_set_translate(PANVK_VIDEO_ENC_CODEC_H264, NULL);
      panvk_DestroyCommandPool(device_handle(), panvk_cmd_pool_to_handle(pool),
                               NULL);
   }
   env_fini();

   /* 没有视频族的设备不装层：分派表保持原样（编码就绪位全 0 时的行为） */
   env_init(PANVK_QUEUE_FAMILY_COUNT);
   {
      const float priority = 1.0f;
      const VkDeviceQueueCreateInfo queue_info = {
         .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
         .queueFamilyIndex = PANVK_QUEUE_FAMILY_GPU,
         .queueCount = 1,
         .pQueuePriorities = &priority,
      };
      const VkDeviceCreateInfo create_info = {
         .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
         .queueCreateInfoCount = 1,
         .pQueueCreateInfos = &queue_info,
      };
      VkResult result =
         panvk_video_layer_install(&offline->dev.vk, &create_info);

      CHECK(result == VK_SUCCESS, "install without a video family returns %d",
            (int)result);
      CHECK(offline->dev.vk.dispatch_table.BeginCommandBuffer ==
               fake_next_BeginCommandBuffer,
            "the dispatch table is unchanged without a video family");
      CHECK(offline->dev.vk.dispatch_table.CmdEncodeVideoKHR ==
               fake_next_CmdEncodeVideoKHR,
            "the encode entry is unchanged without a video family");
   }
   env_fini();

   /* 族表有内容时按族号换种类：解码不报、编码报的设备上族 1 是编码族（族号连续，编码族
    * 因此可能落在 1），装层；同一张表上族 0（GPU）不装层。 */
   env_init(PANVK_QUEUE_FAMILY_COUNT);
   {
      struct panvk_physical_device *pdev = to_panvk_physical_device(
         offline->dev.vk.physical);

      pdev->queue_families.count = 2u;
      pdev->queue_families.kinds[0] = (uint8_t)PANVK_QUEUE_FAMILY_GPU;
      pdev->queue_families.kinds[1] = (uint8_t)PANVK_QUEUE_FAMILY_VIDEO_ENCODE;
   }
   layer_install(1u);
   CHECK(offline->dev.vk.dispatch_table.CmdEncodeVideoKHR ==
            panvk_video_CmdEncodeVideoKHR,
         "the encode entry is installed for family 1 of the {GPU, VIDEO_ENCODE} "
         "table");
   env_fini();

   env_init(PANVK_QUEUE_FAMILY_COUNT);
   {
      struct panvk_physical_device *pdev = to_panvk_physical_device(
         offline->dev.vk.physical);

      pdev->queue_families.count = 2u;
      pdev->queue_families.kinds[0] = (uint8_t)PANVK_QUEUE_FAMILY_GPU;
      pdev->queue_families.kinds[1] = (uint8_t)PANVK_QUEUE_FAMILY_VIDEO_ENCODE;
   }
   layer_install(0u);
   CHECK(offline->dev.vk.dispatch_table.CmdEncodeVideoKHR ==
            fake_next_CmdEncodeVideoKHR,
         "the encode entry is not installed for family 0 (GPU) of the "
         "{GPU, VIDEO_ENCODE} table");
   env_fini();
}

/* ------------------------------------------------------------------ */

int
main(void)
{
   offline = calloc(1, sizeof(*offline));
   if (offline == NULL) {
      printf("FAIL: cannot allocate the offline device\n");
      return 1;
   }

   /* 逐个用例打印：用例之间的断言失败要能看到最后一条 */
   setvbuf(stdout, NULL, _IONBF, 0);

   glsl_type_singleton_init_or_ref();

   test_states();
   test_records();
   test_control();
   test_rejects();
   test_override_bits();
   test_layer();

   free(offline);
   glsl_type_singleton_decref();

   if (failures != 0) {
      printf("panvk_video_enc_cmd: %d check(s) failed\n", failures);
      return 1;
   }

   printf("panvk_video_enc_cmd: all checks passed\n");
   return 0;
}
