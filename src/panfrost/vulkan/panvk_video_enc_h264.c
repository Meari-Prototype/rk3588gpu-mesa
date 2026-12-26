/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-ENC

/*
 * panvk_video_enc_h264.c --
 *     H.264 编码的格式一侧：录制时把应用的一帧（VkVideoEncodeH264PictureInfoKHR、片
 *     信息、已覆盖的 SPS 与 PPS、参考信息）换成编码库的参数集入参
 *     VENC_H264_EXT_PS 与 VENC_H264_ENCODE_EXT 的帧字段，执行一帧时经会话的接点表做
 *     参考核对、写表与结果判定，帧通过之后推进会话的参考状态。
 *
 *     本文件不写日志、不分配内存、没有全局可写状态：拒绝的原因写进调用方给的 why
 *     （以 "<字段> value=<取值>; <原因>" 开头，不带 field= 前缀：录制与执行两侧的行里
 *     已经各有一个 field=），由录制一段与工作线程各写一行；
 *     写表与结果判定直接调编码库的纯函数（venc_h264_build_ext、venc_h264_finish_ext、
 *     venc_h264_rc_result），库的原因短名、字段与取值原样带进 why。
 *
 *     换算块经 panvk_video_enc_translate_alloc 申请、随记录释放：头四项（帧类型、
 *     NonRef、codedExtent）由换算填，格式自己的结构接在头之后（换算、参考核对与参考
 *     状态推进都只读它）。
 *
 *     参数集的字段逐项取自覆盖之后的 SPS、PPS（覆盖见 panvk_video_enc_params.c，硬件
 *     不能照办的字段已改成库的取值），帧字段取自 picture info 与片头：
 *
 *       EXT_PS 字段           取自                                       依据
 *       Profile              SPS.profile_idc                            语法元素同名
 *       PocType              SPS.pic_order_cnt_type（覆盖后为 0 或 2）    语法元素同名
 *       Log2MaxFrameNumMinus4 SPS.log2_max_frame_num_minus4              语法元素同名
 *       Log2MaxPocLsbMinus4  类型 0：SPS.log2_max_pic_order_cnt_lsb_minus4；
 *                            类型 2：VENC_H264_LOG2_MAX_POC_LSB_MINUS4（只定硬件
 *                            过渡片头里 POC 低位的位宽，改写时去掉）
 *       EntropyCabac         PPS.flags.entropy_coding_mode_flag          语法元素同名
 *       Transform8x8         PPS.flags.transform_8x8_mode_flag           语法元素同名
 *       ConstrainedIntra     PPS.flags.constrained_intra_pred_flag       语法元素同名
 *       Direct8x8            SPS.flags.direct_8x8_inference_flag         语法元素同名
 *       NumRefIdxL0          PPS.num_ref_idx_l0_default_active_minus1+1  语法元素同名
 *       NumRefIdxL1          PPS.num_ref_idx_l1_default_active_minus1+1  语法元素同名
 *       PicInitQp            PPS.pic_init_qp_minus26+26                  语法元素同名
 *       ChromaQpOffset       PPS.chroma_qp_index_offset                  语法元素同名
 *       SecondChromaQpOffset PPS.second_chroma_qp_index_offset           语法元素同名
 *       WeightedPred         PPS.flags.weighted_pred_flag                语法元素同名
 *       DeblockPresent       PPS.flags.deblocking_filter_control_present 语法元素同名
 *       PpsId                PPS.pic_parameter_set_id                    语法元素同名
 *
 *       帧字段                取自
 *       FrameType            primary_pic_type（IDR 且 IdrPicFlag 为 1 → IDR，P → P）
 *       NonRef               picture->flags.is_reference 取反
 *       FrameNum             picture->frame_num
 *       Poc                  picture->PicOrderCnt
 *       IdrPicId             picture->idr_pic_id
 *       DeblockIdc           片头 disable_deblocking_filter_idc
 *       DeblockAlpha         片头 slice_alpha_c0_offset_div2
 *       DeblockBeta          片头 slice_beta_offset_div2
 *       Width、Height        codedExtent（与 SPS 的宏块数、裁剪逐项核过）
 *       Qp、地址、码流       工作线程给（帧 QP 与地址）
 *
 *     IDR 与 P 帧的填法与 FFmpeg 的 libavcodec/vulkan_encode_h264.c 相同：IDR 的
 *     primary_pic_type 取 IDR、IdrPicFlag 1，P 帧取 P；FrameNum 与 PicOrderCnt 逐帧由
 *     应用给（FFmpeg 的 vk_enc_h264_update_pic_info 第 160～201 行按显示序号算，POC
 *     类型 2 时乘 2）。
 *
 *     POC 类型 2：硬件只按类型 0 写片头（0x3B4 没有 POC 类型字段），片头里多一个
 *     pic_order_cnt_lsb。SPS 是类型 2 时换算置头的 slice_rewrite，执行一侧在结果判定
 *     之后经 h264_rewrite 把整片改写成类型 2 的片 NAL（编码库的 venc_h264_slice_poc2，
 *     MPP 的 h264e_vepu_stream_amend_proc 同一做法，D3D12 一侧也用它）。改写之后的片头
 *     与应用的 SPS 一致，应用不必换用驱动取回的 SPS。
 *
 *     参考核对：硬件不写参考列表重排与长期参考，
 *     解码端按缺省列表取参考，P 片拿到的是解码次序里最近一个参考帧。会话的参考状态
 *     记下它的槽号、PicOrderCnt 与 FrameNum；P 帧的参考槽与 pRefLists->RefPicList0[0]
 *     都必须等于它，num_ref_idx_l0_active_minus1 为 0。核不过的帧不改状态（由调用方
 *     保证不提交）。IDR 的清空与作参考帧的写入都在第 13 步的参考状态推进里做（清空
 *     之后按 setup 槽写入）：核对通过之后这一帧还要写表、提交、等栏与判结果，任何
 *     一步失败它都没有提交，状态不能提前动。
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "util/macros.h"

#include "vk_object.h"
#include "vk_util.h"
#include "vk_video.h"

/* 编码库的头只由 panvk_video_enc_*.c 包含。 */
#include "venc_h264.h"
#include "rockchip/vcore/vcore_encode.h"

#include "panvk_video_cmd.h"
#include "panvk_video_enc.h"
#include "panvk_video_enc_rules.h"

/* ------------------------------------------------------------------ */
/* 换算块与写表出参的存储形状                                          */
/* ------------------------------------------------------------------ */

/* 换算块里格式自己的那一份：一帧的参数集入参与帧字段，其后是参考核对与参考状态推进
 * 要用的几项（录制时按应用的结构取下来，执行时不再看应用的指针）。
 *
 * 前八项是执行单测按本实现的形状写下的那一组（venc_h264_ext_ps 与帧号字段），
 * 保持相同的成员与次序；其余几项只有本文件的参考核对与参考状态推进读。
 *
 * 参考的三组字段：
 *   · setup_slot、is_reference：作参考的帧把重建帧写进 setup 槽，通过之后这一项成为
 *     会话的参考状态；
 *   · ref_count、ref_slot、ref_frame_num、ref_poc、ref_info_present：本帧的参考槽与它
 *     的 StdVideoEncodeH264ReferenceInfo（槽号、FrameNum 与 PicOrderCnt 三项都要等于
 *     会话的参考状态）；
 *   · ref_list0_count、ref_list0_first：应用给的 num_ref_idx_l0_active_minus1 与
 *     RefPicList0[0]（缺省列表的第一项，解码端按它取参考）。 */
struct panvk_video_enc_h264_params {
   VENC_H264_EXT_PS ps;
   uint32_t frame_num;
   uint32_t poc;
   uint32_t idr_pic_id;
   uint32_t deblock_idc;
   int32_t deblock_beta;
   int32_t deblock_alpha;

   uint32_t frame_type; /* VENC_FRAME_IDR 或 VENC_FRAME_P，与换算块的头相同 */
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

/* 写表接点交回的库出参：布局（写表的地址与容量由它算）、参数集（结果换算用它的
 * 宏块数）与一帧的出参（结果判定按它，两个模也在这里）。三者都是库的结构，本头之外
 * 的定义只在包含 venc_h264.h 的源文件里，容量由下面的编译期核对保证。 */
struct panvk_video_enc_h264_pass {
   VENC_H264_LAYOUT layout;
   VENC_H264_PS ps;
   VENC_H264_OUT out;
};

static_assert(sizeof(struct panvk_video_enc_h264_pass) <=
                 PANVK_VIDEO_ENC_PASS_BYTES,
              "H.264 的写表出参超过 PANVK_VIDEO_ENC_PASS_BYTES");

/* ------------------------------------------------------------------ */
/* 原因行                                                              */
/* ------------------------------------------------------------------ */

/* 把字段与取值写在人读原因之前：why 是定长数组，装不下时截掉的是后面的散文，字段与
 * 取值一定留在开头（执行一侧把它们原样写进拒绝的那一行日志，见
 * panvk_video_enc_exec.c 的 enc_refuse 与 enc_fail）。
 *
 * 不写 "field=" 前缀：录制一侧（panvk_video_enc_cmd.c 的 encode_unqualified）与执行
 * 一侧（enc_refuse / enc_fail）的行里已经各有自己的 field=，再带一次同一行会出现两个
 * 同名的键；这里只写字段名与取值，读日志时按第一个 field= 取拒绝的桶、按本串取具体
 * 那一项。 */
static void
h264_why(char *why, size_t cap, const char *field, int64_t value,
         const char *reason)
{
   int written;

   if (why == NULL || cap == 0u)
      return;

   written = snprintf(why, cap, "%s value=%lld; %s", field, (long long)value,
                      reason);
   if (written < 0) {
      why[0] = '\0';
      return;
   }
   if ((size_t)written >= cap) {
      memcpy(why + cap - 4u, "...", 3u);
      why[cap - 1u] = '\0';
   }
}

/* ------------------------------------------------------------------ */
/* 参数集的取用                                                        */
/* ------------------------------------------------------------------ */

/* 会话参数对象里指定编号的 SPS；没有时回 NULL。运行时的
 * vk_video_find_h264_enc_std_sps 按编号直取并且不查存在（找不到解引用空指针），
 * 因此本层先按个数与编号找一遍。 */
static const StdVideoH264SequenceParameterSet *
h264_find_sps(const struct vk_video_session_parameters *params, uint32_t id)
{
   uint32_t i;

   for (i = 0; i < params->h264_enc.h264_sps_count; i++) {
      if ((uint32_t)params->h264_enc.h264_sps[i].base.seq_parameter_set_id == id)
         return &params->h264_enc.h264_sps[i].base;
   }
   return NULL;
}

static const StdVideoH264PictureParameterSet *
h264_find_pps(const struct vk_video_session_parameters *params, uint32_t id)
{
   uint32_t i;

   for (i = 0; i < params->h264_enc.h264_pps_count; i++) {
      if ((uint32_t)params->h264_enc.h264_pps[i].base.pic_parameter_set_id == id)
         return &params->h264_enc.h264_pps[i].base;
   }
   return NULL;
}

/* 宽、高按编码块（宏块 16×16）向上取整。 */
static uint32_t
h264_align16(uint32_t value)
{
   return (value + VENC_H264_DIM_ALIGN - 1u) / VENC_H264_DIM_ALIGN *
          VENC_H264_DIM_ALIGN;
}

/* SPS 与 codedExtent 是否描述同一张图：库按 codedExtent 算宏块数与裁剪，应用的 SPS
 * 必须与它一致，否则写出 SPS 的裁剪窗与重建帧的实际尺寸不符。
 *
 *   · pic_width_in_mbs_minus1 加一乘 16 等于 codedExtent 的宽按 16 取整；
 *   · pic_height_in_map_units_minus1 加一乘 16 等于高按 16 取整（覆盖之后
 *     frame_mbs_only_flag 恒为 1，一个 map unit 是 16 行）；
 *   · frame_crop_left_offset 与 frame_crop_top_offset 为 0，right 与 bottom 等于
 *     （取整后的尺寸减 codedExtent）除以二（4:2:0 的两个裁剪单位是 2×2 像素）。
 *
 * 不符合时把 SPS 推出的值与 codedExtent 的值都写进 why。 */
static bool
h264_check_extent(const StdVideoH264SequenceParameterSet *sps, uint32_t width,
                  uint32_t height, char *why, size_t why_size)
{
   const uint32_t mbs_w = sps->pic_width_in_mbs_minus1 + 1u;
   const uint32_t mbs_h = sps->pic_height_in_map_units_minus1 + 1u;
   const uint32_t sps_width = mbs_w * VENC_H264_DIM_ALIGN;
   const uint32_t sps_height = mbs_h * VENC_H264_DIM_ALIGN;
   const uint32_t want_width = h264_align16(width);
   const uint32_t want_height = h264_align16(height);
   const uint32_t want_right =
      (want_width - width) / VENC_H264_SUB_WIDTH_C;
   const uint32_t want_bottom =
      (want_height - height) / VENC_H264_SUB_HEIGHT_C;

   if (sps_width != want_width) {
      /* value 传字段的原值（pic_width_in_mbs_minus1），宏块数与取整后的宽度写在
       * 括号里：字段名与取值必须是同一个语法元素，否则对照规范时少一。 */
      h264_why(why, why_size, "pic_width_in_mbs_minus1",
               sps->pic_width_in_mbs_minus1,
               "the SPS width in macroblocks times 16 is not the codedExtent's "
               "width rounded up to 16");
      /* 两个取值都写进人读部分：why 的容量够（录制给的 192 字节）。 */
      if (why != NULL && why_size != 0u) {
         const size_t used = strlen(why);
         const uint32_t left = (uint32_t)(why_size - used);

         snprintf(why + used, left,
                  " (SPS macroblocks %u, SPS width %u, codedExtent width %u)",
                  mbs_w, sps_width, width);
      }
      return false;
   }
   if (sps_height != want_height) {
      h264_why(why, why_size, "pic_height_in_map_units_minus1",
               sps->pic_height_in_map_units_minus1,
               "the SPS height in map units times 16 is not the codedExtent's "
               "height rounded up to 16");
      if (why != NULL && why_size != 0u) {
         const size_t used = strlen(why);
         const uint32_t left = (uint32_t)(why_size - used);

         snprintf(why + used, left,
                  " (SPS map units %u, SPS height %u, codedExtent height %u)",
                  mbs_h, sps_height, height);
      }
      return false;
   }
   if (sps->frame_crop_left_offset != 0u || sps->frame_crop_top_offset != 0u ||
       sps->frame_crop_right_offset != want_right ||
       sps->frame_crop_bottom_offset != want_bottom) {
      h264_why(why, why_size, "frame_crop_right_offset",
               (int64_t)sps->frame_crop_right_offset,
               "the SPS cropping does not match the codedExtent the library "
               "writes the SPS from");
      if (why != NULL && why_size != 0u) {
         const size_t used = strlen(why);
         const uint32_t left = (uint32_t)(why_size - used);

         snprintf(why + used, left,
                  " (sps crop l/r/t/b %u/%u/%u/%u, codedExtent %ux%u wants "
                  "l/r/t/b 0/%u/0/%u)",
                  sps->frame_crop_left_offset, sps->frame_crop_right_offset,
                  sps->frame_crop_top_offset, sps->frame_crop_bottom_offset,
                  width, height, want_right, want_bottom);
      }
      return false;
   }
   return true;
}

/* ------------------------------------------------------------------ */
/* 换算：应用的一帧换成参数集入参与帧字段（录制时调）                  */
/* ------------------------------------------------------------------ */

bool
panvk_video_enc_h264_translate(struct panvk_video_cmd_buffer *cmd,
                               VkVideoSessionKHR session,
                               VkVideoSessionParametersKHR parameters,
                               uint32_t codec,
                               const VkVideoEncodeInfoKHR *pEncodeInfo,
                               struct panvk_video_cmd_translated *out,
                               char *why, size_t why_size)
{
   const VkVideoEncodeH264PictureInfoKHR *picture_info;
   const StdVideoEncodeH264PictureInfo *picture;
   const StdVideoEncodeH264SliceHeader *slice;
   const StdVideoH264SequenceParameterSet *sps;
   const StdVideoH264PictureParameterSet *pps;
   struct vk_video_session_parameters *vk_params;
   struct panvk_video_enc_h264_params *params;
   struct panvk_video_enc_exec_head *head;
   VkExtent2D extent;

   if (codec != (uint32_t)PANVK_VIDEO_ENC_CODEC_H264) {
      h264_why(why, why_size, "codec", codec,
               "the H.264 translate got another codec");
      return false;
   }

   /* 格式结构与片头：录制的公共段已核过个数与空指针，这里按同一次序再取一遍
    * （换算函数可以单独调，不能假定只从录制的入口进来）。 */
   picture_info = vk_find_struct_const(
      pEncodeInfo->pNext, VIDEO_ENCODE_H264_PICTURE_INFO_KHR);
   if (picture_info == NULL || picture_info->pStdPictureInfo == NULL) {
      h264_why(why, why_size, "pStdPictureInfo", 0,
               "the encode info carries no H.264 picture info");
      return false;
   }
   picture = picture_info->pStdPictureInfo;
   if (picture_info->naluSliceEntryCount != 1u ||
       picture_info->pNaluSliceEntries == NULL ||
       picture_info->pNaluSliceEntries[0].pStdSliceHeader == NULL) {
      h264_why(why, why_size, "naluSliceEntryCount",
               picture_info->naluSliceEntryCount,
               "one encode operation carries exactly one slice with a header");
      return false;
   }
   slice = picture_info->pNaluSliceEntries[0].pStdSliceHeader;

   /* 本帧用的 SPS 与 PPS 来自 BEGIN_CODING 绑定的参数对象（已按覆盖表改过）。 */
   vk_params = parameters != VK_NULL_HANDLE
                  ? vk_video_session_parameters_from_handle(parameters)
                  : NULL;
   if (vk_params == NULL) {
      h264_why(why, why_size, "videoSessionParameters", 0,
               "the coding scope binds no session parameters object, so the SPS "
               "and PPS of this frame are not available");
      return false;
   }
   /* 参数对象的编码操作必须是 H.264：vk_video_session_parameters 的 h264_enc 与
    * h265_enc 是同一个 union 的两支（src/vulkan/runtime/vk_video.h），布局不同
    * （h264_sps_count 落在 H.265 的 max_h265_pps_count 上、h264_sps 落在 h265_vps
    * 上），H.265 的参数对象按 H.264 读就是越界读与垃圾换算。录制一侧与 BEGIN_CODING
    * 都不核会话和参数对象的格式（picture info 的格式取自录制的结构，会话格式在建时
    * 也不强制就绪），因此这里必须自己拒绝。 */
   if (vk_params->op != VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR) {
      h264_why(why, why_size, "videoSessionParameters", (int64_t)vk_params->op,
               "the session parameters object is not H.264 encode parameters, "
               "so its parameter sets are not the union member this frame reads "
               "(the H.264 SPS and PPS would be another format's fields)");
      return false;
   }
   sps = h264_find_sps(vk_params, picture->seq_parameter_set_id);
   if (sps == NULL) {
      h264_why(why, why_size, "seq_parameter_set_id",
               picture->seq_parameter_set_id,
               "the session parameters object has no SPS with this id");
      return false;
   }
   pps = h264_find_pps(vk_params, picture->pic_parameter_set_id);
   if (pps == NULL) {
      h264_why(why, why_size, "pic_parameter_set_id",
               picture->pic_parameter_set_id,
               "the session parameters object has no PPS with this id");
      return false;
   }
   if ((uint32_t)pps->seq_parameter_set_id !=
       (uint32_t)sps->seq_parameter_set_id) {
      h264_why(why, why_size, "seq_parameter_set_id",
               pps->seq_parameter_set_id,
               "the PPS refers to another SPS than the picture names");
      return false;
   }

   /* 编码尺寸：SPS 的宏块数与裁剪要与 codedExtent 一致（库按 codedExtent 写 SPS 与
    * 重建帧的布局）。 */
   extent = pEncodeInfo->srcPictureResource.codedExtent;
   if (extent.width == 0u || extent.height == 0u) {
      h264_why(why, why_size, "codedExtent",
               (int64_t)extent.width * 0x10000 + (int64_t)extent.height,
               "the input picture's codedExtent is empty");
      return false;
   }
   if (!h264_check_extent(sps, extent.width, extent.height, why, why_size))
      return false;

   params = panvk_video_enc_translate_alloc(cmd, (uint32_t)sizeof(*params), out);
   if (params == NULL) {
      h264_why(why, why_size, "translated", 0,
               "the command buffer could not allocate the translated block");
      return false;
   }
   head = panvk_video_enc_translate_head(out);

   /* 帧类型：IDR 要求 IdrPicFlag 为 1（7.3.3 只在
    * 那一位为 1 时有 idr_pic_id，硬件按 IDR 写片头）。 */
   switch (picture->primary_pic_type) {
   case STD_VIDEO_H264_PICTURE_TYPE_IDR:
      if (picture->flags.IdrPicFlag == 0u) {
         h264_why(why, why_size, "IdrPicFlag", 0,
                  "primary_pic_type is IDR while IdrPicFlag is 0");
         return false;
      }
      /* 7.4.1：IDR 片是参考片（nal_ref_idc 非 0），对所有会话都成立——只编帧内的
       * 会话里应用也须给 is_reference = 1，给 0 视为与该条矛盾。库对 IDR + NonRef=1
       * 按帧类型拒绝（src/rockchip/venc/venc_h264.c），执行一侧又对 IDR 强制
       * NonRef=0，因此驱动只有"拒绝"或"静默当参考"两条路；这里选拒绝。应用给不参
       * 考的 IDR 时解码端一定把它当参考，而本驱动的参考状态按 is_reference 不记它，
       * 下一帧的核对就与解码端分岔。拒绝也与 R4 的清空时机一致：IDR 的状态由
       * ref_update 写，写什么取决于这里的 is_reference。 */
      if (picture->flags.is_reference == 0u) {
         h264_why(why, why_size, "is_reference", 0,
                  "an IDR picture is always a reference picture (H.264 7.4.1), "
                  "but the picture info marks it as not used for reference");
         return false;
      }
      params->frame_type = (uint32_t)VENC_FRAME_IDR;
      break;
   case STD_VIDEO_H264_PICTURE_TYPE_P:
      params->frame_type = (uint32_t)VENC_FRAME_P;
      break;
   default:
      h264_why(why, why_size, "primary_pic_type",
               (int64_t)picture->primary_pic_type,
               "only IDR and P pictures are encoded by this driver");
      return false;
   }

   /* 参数集字段逐项取自覆盖之后的 SPS、PPS（表见文件头）。 */
   params->ps.Profile = (uint32_t)sps->profile_idc;
   params->ps.PocType = (uint32_t)sps->pic_order_cnt_type;
   params->ps.Log2MaxFrameNumMinus4 = sps->log2_max_frame_num_minus4;
   /* 类型 2 的 SPS 不带 log2_max_pic_order_cnt_lsb_minus4（7.3.2.1.1 只在类型 0 时
    * 有），结构里的值没有语义；硬件的过渡片头按库的位宽写 POC 低位，改写时去掉。 */
   params->ps.Log2MaxPocLsbMinus4 =
      sps->pic_order_cnt_type == STD_VIDEO_H264_POC_TYPE_2
         ? VENC_H264_LOG2_MAX_POC_LSB_MINUS4
         : sps->log2_max_pic_order_cnt_lsb_minus4;
   params->ps.EntropyCabac = pps->flags.entropy_coding_mode_flag;
   params->ps.Transform8x8 = pps->flags.transform_8x8_mode_flag;
   params->ps.ConstrainedIntra = pps->flags.constrained_intra_pred_flag;
   params->ps.Direct8x8 = sps->flags.direct_8x8_inference_flag;
   params->ps.NumRefIdxL0 = (uint32_t)pps->num_ref_idx_l0_default_active_minus1 + 1u;
   params->ps.NumRefIdxL1 = (uint32_t)pps->num_ref_idx_l1_default_active_minus1 + 1u;
   params->ps.PicInitQp = (uint32_t)((int32_t)pps->pic_init_qp_minus26 + 26);
   params->ps.ChromaQpOffset = pps->chroma_qp_index_offset;
   params->ps.SecondChromaQpOffset = pps->second_chroma_qp_index_offset;
   params->ps.WeightedPred = pps->flags.weighted_pred_flag;
   params->ps.DeblockPresent = pps->flags.deblocking_filter_control_present_flag;
   params->ps.PpsId = pps->pic_parameter_set_id;

   /* 帧字段（表见文件头）。 */
   params->frame_num = picture->frame_num;
   params->poc = (uint32_t)picture->PicOrderCnt;
   params->idr_pic_id = picture->idr_pic_id;
   params->deblock_idc = (uint32_t)slice->disable_deblocking_filter_idc;
   params->deblock_alpha = slice->slice_alpha_c0_offset_div2;
   params->deblock_beta = slice->slice_beta_offset_div2;
   params->is_reference = picture->flags.is_reference != 0u ? 1u : 0u;

   /* setup 槽：作参考的帧把重建帧写进它，通过之后它成为会话的参考状态。 */
   /* 槽号先核：参考状态按槽号记，越出会话槽范围的槽号不是合法的 DPB 槽
    * （VUID-vkCmdEncodeVideoKHR-pEncodeInfo-08213、slotIndex-08217）。 */
   if (!panvk_video_enc_cmd_slots_check(session, pEncodeInfo, why, why_size))
      return false;
   if (pEncodeInfo->pSetupReferenceSlot != NULL) {
      params->has_setup = 1u;
      params->setup_slot = (uint32_t)pEncodeInfo->pSetupReferenceSlot->slotIndex;
   }

   /* 参考槽与它的参考信息：槽号、FrameNum 与 PicOrderCnt 三项都要等于会话的参考
    * 状态（核对在 ref_check 里做，这里只取下来）。 */
   if (pEncodeInfo->referenceSlotCount != 0u &&
       pEncodeInfo->pReferenceSlots != NULL) {
      const VkVideoReferenceSlotInfoKHR *slot = &pEncodeInfo->pReferenceSlots[0];
      const VkVideoEncodeH264DpbSlotInfoKHR *dpb = vk_find_struct_const(
         slot->pNext, VIDEO_ENCODE_H264_DPB_SLOT_INFO_KHR);

      params->ref_count = 1u;
      params->ref_slot = (uint32_t)slot->slotIndex;
      if (dpb != NULL && dpb->pStdReferenceInfo != NULL) {
         params->ref_info_present = 1u;
         params->ref_frame_num = dpb->pStdReferenceInfo->FrameNum;
         params->ref_poc = dpb->pStdReferenceInfo->PicOrderCnt;
      }
   }

   /* 应用的参考列表：缺省列表的第一项与 num_ref_idx_l0_active_minus1。没有列表时
    * ref_list0_first 记 -1（与 RefPicList0 的"没有这一项"同义），核对时必然不等。 */
   params->ref_list0_first = -1;
   if (picture->pRefLists != NULL) {
      params->ref_list0_count = picture->pRefLists->num_ref_idx_l0_active_minus1;
      params->ref_list0_first = (int32_t)picture->pRefLists->RefPicList0[0];
   }

   /* 换算块的头：执行一侧按它取帧类型、NonRef 与 codedExtent。 */
   if (head != NULL) {
      head->frame_type = params->frame_type;
      head->non_ref = params->is_reference != 0u ? 0u : 1u;
      head->coded_width = extent.width;
      head->coded_height = extent.height;
      /* 编码库按 codedExtent 算宏块数，与 SPS 的宏块数已由 h264_check_extent 核过。 */
      head->enc_width = extent.width;
      head->enc_height = extent.height;
      head->slice_rewrite =
         params->ps.PocType == (uint32_t)STD_VIDEO_H264_POC_TYPE_2 ? 1u : 0u;
   }

   return true;
}

/* ------------------------------------------------------------------ */
/* 参考核对（执行一帧的第 4 步）                                        */
/* ------------------------------------------------------------------ */

/* 会话的参考状态与这一帧的对承载帧比较：槽号、PicOrderCnt、FrameNum 三项都要相同。
 * *field 与 *value 写出第一处不符的字段与取值（不写日志，调用方按它写一行）。 */
static bool
h264_ref_matches(const struct panvk_video_enc_ref_state *refs,
                 const struct panvk_video_enc_h264_params *params,
                 const char **field, int64_t *value)
{
   const struct panvk_video_enc_ref_slot *last = &refs->slots[0];

   if (params->ref_count != 1u) {
      *field = "referenceSlotCount";
      *value = params->ref_count;
      return false;
   }
   if (params->ref_info_present == 0u) {
      *field = "pStdReferenceInfo";
      *value = 0;
      return false;
   }
   if (params->ref_slot != last->slot_index) {
      *field = "referenceSlotIndex";
      *value = params->ref_slot;
      return false;
   }
   if ((uint32_t)params->ref_poc != last->poc) {
      *field = "referencePicOrderCnt";
      *value = params->ref_poc;
      return false;
   }
   if (params->ref_frame_num != last->frame_num) {
      *field = "referenceFrameNum";
      *value = params->ref_frame_num;
      return false;
   }
   return true;
}

/* 参考核对：不过时把原因写进 why 并回非 0，会话的参考状态不动（调用方不提交这一帧）。
 *
 * IDR 只核"不许带参考槽"：清空状态不在这里做。核对是执行一帧的第 4 步，后面还有
 * 写表、提交、等栏与结果判定；IDR 过了核对而后续任何一步失败时这一帧没有提交，若
 * 状态在这里就清了，下一帧合法的 P（仍引用旧参考）会被 referenceState 拒绝。清空
 * 因此挪到 ref_update（第 13 步，只对真正通过的一帧生效）。
 *
 * P 帧要求会话里有一个参考，并且它的三项与 P 片按缺省列表取到的那一项相同。 */
static int
h264_ref_check(struct panvk_video_session *session, const void *translated,
               uint32_t size, char *why, size_t why_size)
{
   const struct panvk_video_enc_h264_params *params = translated;
   struct panvk_video_enc_ref_state *refs;

   if (params == NULL ||
       size < (uint32_t)sizeof(struct panvk_video_enc_h264_params)) {
      h264_why(why, why_size, "translated", size,
               "the translated block is smaller than one H.264 frame");
      return -1;
   }

   refs = panvk_video_enc_session_refs(session);
   if (refs == NULL) {
      h264_why(why, why_size, "session", 0,
               "the session has no encode state to check references against");
      return -1;
   }

   if (params->frame_type == (uint32_t)VENC_FRAME_IDR) {
      if (params->ref_count != 0u) {
         h264_why(why, why_size, "referenceSlotCount", params->ref_count,
                  "an IDR picture has no reference");
         return -1;
      }
      return 0;
   }

   /* P 帧：会话里要有最近一个参考帧。 */
   if (refs->count == 0u || !refs->slots[0].valid) {
      h264_why(why, why_size, "referenceState", 0,
               "no reference frame has been encoded yet, so the default list "
               "the decoder takes has no entry");
      return -1;
   }
   /* 作参考的帧要有 setup 槽，否则下一帧的参考状态无处记它的槽号。 */
   if (params->is_reference != 0u && params->has_setup == 0u) {
      h264_why(why, why_size, "pSetupReferenceSlot", 0,
               "a reference picture must give the slot its reconstruction is "
               "written to");
      return -1;
   }
   /* 一张片只有一个活动的 L0 参考：num_ref_idx_l0_active_minus1 为 0。 */
   if (params->ref_list0_count != 0u) {
      h264_why(why, why_size, "num_ref_idx_l0_active_minus1",
               params->ref_list0_count,
               "the hardware writes no reference list modification and the "
               "decoder takes one L0 entry");
      return -1;
   }
   /* 缺省列表的第一项就是会话记下的那一个参考。 */
   if (params->ref_list0_first != (int32_t)refs->slots[0].slot_index) {
      h264_why(why, why_size, "RefPicList0[0]", params->ref_list0_first,
               "the reference list's first entry is not the DPB slot of the "
               "most recent reference frame");
      return -1;
   }
   {
      const char *field = NULL;
      int64_t value = 0;

      if (!h264_ref_matches(refs, params, &field, &value)) {
         h264_why(why, why_size, field, value,
                  "the reference picture does not match the most recent "
                  "reference frame the session recorded");
         return -1;
      }
   }
   return 0;
}

/* ------------------------------------------------------------------ */
/* 写表（执行一帧的第 7 步）                                            */
/* ------------------------------------------------------------------ */

/* 按一帧的地址与 QP 出写表（写进 priv，16400 字节的提交私有数据）与库的出参（写进
 * out，会话的 pass 区）。库被拒时把原因短名、字段与取值写进 why 并回非 0。 */
static int
h264_build(struct panvk_video_session *session, const void *translated,
           uint32_t size, const struct panvk_video_enc_frame *frame, void *priv,
           uint32_t priv_size, void *out, uint32_t out_size, char *why,
           size_t why_size)
{
   const struct panvk_video_enc_h264_params *params = translated;
   struct panvk_video_enc_h264_pass *pass = out;
   VENC_H264_ENCODE_EXT enc;
   VENC_H264_BUILD_ERROR err;
   uint32_t code;

   (void)session;

   if (params == NULL || frame == NULL || priv == NULL || pass == NULL ||
       size < (uint32_t)sizeof(*params) ||
       priv_size < (uint32_t)VENC_WTAB_PRIV_SIZE ||
       out_size < (uint32_t)sizeof(*pass)) {
      h264_why(why, why_size, "build", size,
               "the write table needs a full translated block, a 16400 byte "
               "private area and room for the library's output");
      return -1;
   }

   memset(&enc, 0, sizeof(enc));
   memset(&err, 0, sizeof(err));
   enc.Width = frame->width;
   enc.Height = frame->height;
   enc.Ps = &params->ps;
   enc.FrameType = frame->frame_type;
   enc.NonRef = frame->non_ref;
   enc.Qp = frame->qp;
   enc.DeblockIdc = params->deblock_idc;
   enc.DeblockBeta = params->deblock_beta;
   enc.DeblockAlpha = params->deblock_alpha;
   enc.FrameNum = params->frame_num;
   enc.Poc = params->poc;
   enc.IdrPicId = params->idr_pic_id;
   enc.SrcLuma = frame->src_luma;
   enc.SrcChroma = frame->src_chroma;
   enc.SrcStride = frame->src_stride;
   enc.RecnWrite = frame->recn_write;
   enc.ThumbWrite = frame->thumb_write;
   enc.RecnRef = frame->recn_ref;
   enc.ThumbRef = frame->thumb_ref;
   enc.Stream = frame->stream;
   enc.StreamCap = frame->stream_cap;
   /* 预留区由本进程定，本驱动没有预留区（与 D3D12 一侧的传值相同）。 */
   enc.ResvStart = 0u;
   enc.ResvSize = 0u;
   enc.Layout = &pass->layout;
   enc.PsOut = &pass->ps;
   enc.Priv = priv;
   enc.Rc = frame->rc_frame;

   code = venc_h264_build_ext(&enc, &pass->out, &err);
   if (code != VENC_H264_BUILD_OK) {
      h264_why(why, why_size, err.Field != NULL ? err.Field : "table", err.Value,
               venc_h264_build_reason_name(code));
      return -1;
   }
   return 0;
}

/* ------------------------------------------------------------------ */
/* 结果判定（执行一帧的第 11 步）                                       */
/* ------------------------------------------------------------------ */

/* 按 0xE0A 的三个读数（状态、码流字节数、写指针）、码流容量与硬件读回的 QP 和判本帧，
 * 写 *pass。库的 OVERFLOW 与 LENGTH_MAX 回 1（码流范围不够），其余拒绝回 -1，通过
 * 回 0；被拒时把原因短名、字段与取值写进 why。 */
static int
h264_finish(struct panvk_video_session *session, const void *out,
            uint32_t out_size, uint32_t status, uint32_t stream_bytes,
            uint32_t write_ptr, uint32_t stream_cap, uint32_t qp_sum,
            struct panvk_video_enc_pass *pass, char *why, size_t why_size)
{
   struct panvk_video_enc_h264_pass *block =
      (struct panvk_video_enc_h264_pass *)(uintptr_t)out;
   VENC_H264_STATUS st;
   VENC_H264_FINISH_ERROR err;
   VENC_RC_RESULT rc;
   uint32_t code;

   (void)session;

   if (block == NULL || pass == NULL ||
       out_size < (uint32_t)sizeof(struct panvk_video_enc_h264_pass)) {
      h264_why(why, why_size, "finish", out_size,
               "the result check needs the output of this frame's write table");
      return -1;
   }

   memset(&st, 0, sizeof(st));
   st.Status = status;
   st.StreamBytes = stream_bytes;
   st.WritePtr = write_ptr;
   st.StreamCap = stream_cap;
   memset(&err, 0, sizeof(err));

   code = venc_h264_finish_ext(&st, &block->out, &err);
   if (code == VENC_H264_FINISH_REJ_OVERFLOW ||
       code == VENC_H264_FINISH_REJ_LENGTH_MAX) {
      h264_why(why, why_size, err.Field != NULL ? err.Field : "stream",
               err.Value, venc_h264_finish_reason_name(code));
      return 1;
   }
   if (code != VENC_H264_FINISH_OK) {
      h264_why(why, why_size, err.Field != NULL ? err.Field : "status",
               err.Value, venc_h264_finish_reason_name(code));
      return -1;
   }

   /* 结果换成码率要的量：实际位数（本帧码流的总长度乘 8）、QP 和原样、块数是参数集的
    * 宏块数。 */
   memset(&rc, 0, sizeof(rc));
   code = venc_h264_rc_result(&block->out, &block->ps, qp_sum, &rc, &err);
   if (code != VENC_H264_FINISH_OK) {
      h264_why(why, why_size, err.Field != NULL ? err.Field : "rc",
               err.Value, venc_h264_finish_reason_name(code));
      return -1;
   }

   pass->bytes = block->out.FrameBytes;
   pass->qp_sum = qp_sum;
   pass->qp_blocks = rc.QpBlocks;
   pass->frame_bits = rc.FrameBits;
   return 0;
}

/* ------------------------------------------------------------------ */
/* POC 类型 2 的片头改写（执行一帧第 11 步之后）                        */
/* ------------------------------------------------------------------ */

/* 硬件按 POC 类型 0 写出的片 NAL 改写成类型 2 的片 NAL：读回片头、去掉
 * pic_order_cnt_lsb、片数据按去掉的位数移动（编码库的 venc_h264_slice_poc2，经 vcore 的
 * vcore_enc_h264_poc2）。读片头用本帧写表时库给出的参数集（block->ps：两个长度位、
 * 熵编码、去块参数存在与 PocType）。
 *
 * stream 是码流缓冲的映射，scratch 是调用方按 vcore_enc_h264_poc2_host_bytes 分配的
 * 主机工作区：vcore 把片拷进工作区的副本、改写进工作区的后段，通过后整段拷回码流起点
 * （改写后的 NAL 可能比原来长：CAVLC 位移之后新出现的 00 00 0x 要补防竞争字节，不能
 * 原地做）。改写后的长度超过码流容量回 1（与编码核写越界同一结局：
 * INSUFFICIENT_BITSTREAM_BUFFER_RANGE）；工作区按调用方算的上界给，库报 BUFFER（含
 * 工作区小于片长）而所需长度仍不超过码流容量时也按"容量不够"处理，不猜别的原因。
 * 改写容量取 min(上界, 工作区后段)，上界不超过码流容量，所以通过之后的"超过码流
 * 容量"走不到，留作防御。
 *
 * 通过后本帧的字节数换成改写后的长度，码率位数按它重算（与 D3D12 一侧在
 * venc_h264_rc_result 之前改写同一口径）。 */
static int
h264_rewrite(struct panvk_video_session *session, const void *out,
             uint32_t out_size, uint8_t *stream, uint32_t stream_cap,
             uint8_t *scratch, uint32_t scratch_cap,
             struct panvk_video_enc_pass *pass, char *why, size_t why_size)
{
   struct panvk_video_enc_h264_pass *block =
      (struct panvk_video_enc_h264_pass *)(uintptr_t)out;
   VENC_H264_POC2_ERROR err;
   VENC_H264_FINISH_ERROR rc_err;
   VENC_RC_RESULT rc;
   uint32_t src_len;
   uint32_t dst_len = 0u;
   uint32_t code;

   (void)session;

   if (block == NULL || pass == NULL || stream == NULL || scratch == NULL ||
       out_size < (uint32_t)sizeof(struct panvk_video_enc_h264_pass)) {
      h264_why(why, why_size, "rewrite", out_size,
               "the slice header rewrite needs this frame's library output, the "
               "bitstream and a scratch area");
      return -1;
   }
   src_len = block->out.FrameBytes;
   if (src_len == 0u || src_len > stream_cap) {
      h264_why(why, why_size, "FrameBytes", src_len,
               "the encoded slice length is outside the bitstream range");
      return -1;
   }

   memset(&err, 0, sizeof(err));
   /* Vulkan Video 编码暂未启用 LTR / MMCO，不核对参考标记（Want = NULL）。 */
   code = vcore_enc_h264_poc2(&block->ps, stream, src_len, stream, stream_cap,
                              &dst_len, NULL, scratch, scratch_cap, &err);
   if (code == VENC_H264_POC2_REJ_BUFFER) {
      h264_why(why, why_size, "rewrittenBytes", err.Value,
               "the slice rewritten to POC type 2 does not fit the bitstream "
               "range");
      return 1;
   }
   if (code != VENC_H264_POC2_OK) {
      char reason[96];

      snprintf(reason, sizeof(reason),
               "rewriting the slice header to POC type 2 failed (%s)",
               venc_h264_poc2_reason_name(code));
      h264_why(why, why_size, err.Field != NULL ? err.Field : "slice", err.Value,
               reason);
      return -1;
   }
   if (dst_len > stream_cap) {
      h264_why(why, why_size, "rewrittenBytes", dst_len,
               "the slice rewritten to POC type 2 does not fit the bitstream "
               "range");
      return 1;
   }

   block->out.FrameBytes = dst_len;
   memset(&rc, 0, sizeof(rc));
   memset(&rc_err, 0, sizeof(rc_err));
   code = venc_h264_rc_result(&block->out, &block->ps, pass->qp_sum, &rc, &rc_err);
   if (code != VENC_H264_FINISH_OK) {
      h264_why(why, why_size, rc_err.Field != NULL ? rc_err.Field : "rc",
               rc_err.Value, venc_h264_finish_reason_name(code));
      return -1;
   }
   pass->bytes = dst_len;
   pass->qp_blocks = rc.QpBlocks;
   pass->frame_bits = rc.FrameBits;
   return 0;
}

/* ------------------------------------------------------------------ */
/* 参考状态的推进（执行一帧的第 13 步）                                 */
/* ------------------------------------------------------------------ */

/* 帧通过之后推进会话的参考状态：作参考的帧成为"最近一个参考帧"（setup 槽、POC 与
 * 帧号）；不作参考的帧不改状态（解码端在缺省列表里仍然看到上一个参考）。
 *
 * IDR 在这里清空状态（解码端的 DPB 在 IDR 之后从空开始，8.2.1.1 的 prevPicOrderCnt
 * 也归零），清空之后按 setup 槽写入这一帧。清空必须放在第 13 步而不是第 4 步的核对：
 * 核对通过之后这一帧还要写表、提交、等栏与判结果，任何一步失败它都没有提交，提前
 * 清空会让解码端还留着旧参考、驱动却认为没有。
 *
 * picture 记 NULL：本驱动不需要应用的图像记录（执行一侧按记录的参考槽取图像与地址，
 * 参考状态只用来核对下一次的参考）。 */
static void
h264_ref_update(struct panvk_video_session *session, const void *translated,
                uint32_t size, const struct panvk_video_enc_frame *frame)
{
   const struct panvk_video_enc_h264_params *params = translated;
   struct panvk_video_enc_ref_state *refs;
   struct panvk_video_enc_ref_slot *slot;

   (void)frame;

   if (params == NULL ||
       size < (uint32_t)sizeof(struct panvk_video_enc_h264_params))
      return;

   /* 不作参考的帧到此为止，先于取会话状态返回（与旧实现的防御性次序一致，会话指针
    * 为空时也不再去取 refs）。IDR 的清空不受影响：IDR 必是参考帧（换算已拒绝不参考
    * 的 IDR，7.4.1）。 */
   if (params->is_reference == 0u)
      return;

   refs = panvk_video_enc_session_refs(session);
   if (refs == NULL)
      return;

   if (params->frame_type == (uint32_t)VENC_FRAME_IDR) {
      refs->count = 0u;
      memset(&refs->slots[0], 0, sizeof(refs->slots[0]));
   }

   /* 作参考的帧必定有 setup 槽（ref_check 已核过）；没有时不记，避免把 0 槽号当成
    * 一个真的参考。 */
   if (params->has_setup == 0u)
      return;

   slot = &refs->slots[0];
   slot->picture = NULL;
   slot->slot_index = params->setup_slot;
   slot->poc = params->poc;
   slot->frame_num = params->frame_num;
   slot->valid = true;
   refs->count = 1u;
}

const struct panvk_video_enc_ops panvk_video_enc_h264_ops = {
   .ref_check = h264_ref_check,
   .build = h264_build,
   .finish = h264_finish,
   .ref_update = h264_ref_update,
   .rewrite = h264_rewrite,
};
