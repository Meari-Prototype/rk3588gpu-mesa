/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-ENC

/*
 * panvk_video_enc_h265.c --
 *     H.265 编码的格式一侧：录制时把应用的一帧（VkVideoEncodeH265PictureInfoKHR、
 *     片段头、已覆盖的 VPS、SPS 与 PPS、参考信息）换成编码库的参数集入参
 *     VENC_H265_EXT_PS 与 VENC_H265_ENCODE_EXT 的帧字段，执行一帧时经会话的接点表做
 *     参考核对、写表与结果判定，帧通过之后推进会话的参考状态。
 *
 *     与 H.264 同形（panvk_video_enc_h264.c）：不写日志、不分配内存、没有全局可写
 *     状态；拒绝的原因写进调用方给的 why（以 "<字段> value=<取值>; <原因>" 开头，不带
 *     field= 前缀：录制与执行两侧的行里已经各有一个 field=）；写表与结果判定直接调
 *     编码库的纯函数（venc_h265_build_ext、venc_h265_finish_ext、venc_h265_rc_result），
 *     库的原因短名、字段与取值原样带进 why。
 *
 *     换算块经 panvk_video_enc_translate_alloc 申请、随记录释放：头四项（帧类型、
 *     NonRef、codedExtent）由换算填，格式自己的结构接在头之后（换算、参考核对与参考
 *     状态推进都只读它）。
 *
 *     参数集的字段逐项取自覆盖之后的 VPS、SPS 与 PPS（覆盖见 panvk_video_enc_params.c，
 *     硬件不能照办的字段已改成库的取值），帧字段取自 picture info 与参考槽：
 *
 *       EXT_PS 字段                取自                                    依据
 *       Profile                   会话的 stdProfileIdc（SPS 的 general_profile_idc 只核
 *                                 不矛盾，见 h265_profile）
 *       CodedWidth                SPS.pic_width_in_luma_samples（覆盖后按 8） 语法元素同名
 *       CodedHeight               SPS.pic_height_in_luma_samples（同上）     语法元素同名
 *       Log2MaxPocLsbMinus4       SPS.log2_max_pic_order_cnt_lsb_minus4      语法元素同名；录制期只收 0～12
 *       SaoEnabled                SPS.flags.sample_adaptive_offset_enabled_flag
 *       LoopFilterAcrossSlices    PPS.flags.pps_loop_filter_across_slices_enabled_flag
 *       SliceChromaQpOffsetsPresent PPS.flags.pps_slice_chroma_qp_offsets_present_flag
 *       ListsModificationPresent  PPS.flags.lists_modification_present_flag
 *       StrongIntraSmoothing      SPS.flags.strong_intra_smoothing_enabled_flag
 *       Log2MinCbMinus3           SPS.log2_min_luma_coding_block_size_minus3
 *       Log2DiffMaxMinCb          SPS.log2_diff_max_min_luma_coding_block_size
 *       Log2MinTbMinus2           SPS.log2_min_luma_transform_block_size_minus2
 *       Log2DiffMaxMinTb          SPS.log2_diff_max_min_luma_transform_block_size
 *       MaxTrDepthInter           SPS.max_transform_hierarchy_depth_inter
 *       MaxTrDepthIntra           SPS.max_transform_hierarchy_depth_intra
 *       AmpEnabled                SPS.flags.amp_enabled_flag
 *       LongTermRefsPresent       SPS.flags.long_term_ref_pics_present_flag
 *       TransformSkip             PPS.flags.transform_skip_enabled_flag
 *       ConstrainedIntraPred      PPS.flags.constrained_intra_pred_flag
 *       PpsId                     PPS.pps_pic_parameter_set_id
 *
 *       前九项与 AmpEnabled 是应用（覆盖之后）给的取值（Profile 是会话的），库照用；其余九项是硬件与宿主
 *       必须一致的固定项（venc_h265_ps.c 的 venc_h265_ps_init 写的那一组，
 *       venc_h265_ext_ps 按 VENC_H265_EXT_REJ_FIXED 核）。AmpEnabled 不覆盖：硬件的
 *       帧间 CU 只用 PART_2Nx2N，它的 part_mode 码字与 amp_enabled_flag 无关，两种
 *       取值下码流都与 SPS 一致（依据见 venc_h265.h 的 VENC_H265_EXT_PS）。编码宽高取 SPS 的图像尺寸：编码核编的就是这一
 *       尺寸，交给库的 Width/Height 也是它（库按 8 对齐算码流与重建帧，再按
 *       VENC_H265_EXT_REJ_CODED_SIZE 核 CodedWidth/Height 与它相等）。SPS 尺寸可以比
 *       codedExtent 大，多出的行列由一致性窗口裁掉（H.265 7.4.3.2.1），判据见
 *       panvk_video_enc_rules.h 的 panvk_video_enc_h265_coded_size。
 *
 *       片段头（StdVideoEncodeH265SliceSegmentHeader）不进 EXT_PS：外部参数集入口没有
 *       片头字段，片头的片类型、QP 偏移、去块、TMVP、合并候选等由硬件按覆盖后的取值
 *       写（覆盖位见 panvk_video_enc_cmd.c 的 override_bits_h265）。换算仍核它的存在：
 *       一帧一片，片头缺了这一帧编不成。
 *
 *       VPS 只在参数对象里核存在（EXT_PS 没有 VPS 字段，片头里的 VPS 号由应用写进
 *       码流开头的 VPS 与它一致）；SPS 与 PPS 的字段按下表取。
 *
 *       帧字段                    取自
 *       FrameType                 pic_type（IDR → IDR，P → P，其余录制时拒绝）
 *       NonRef                    picture->flags.is_reference 取反
 *       Poc                       picture->PicOrderCntVal
 *       RefPoc                    参考槽 StdVideoEncodeH265ReferenceInfo::
 *                                 PicOrderCntVal
 *       Width、Height             SPS 的 pic_width/height_in_luma_samples（换算块头的
 *                                 enc_width/enc_height）
 *       Qp、地址、码流            工作线程给（帧 QP 与地址）
 *
 *     IDR 与 P 帧的填法与 FFmpeg 的 libavcodec/vulkan_encode_h265.c 相同：
 *     pic_type 取 IDR 或 P，IrapPicFlag 在 IDR 上为 1；PicOrderCntVal 逐帧由应用给
 *     （vulkan_encode_h265.c 第 205 行起按显示序号算，POC 类型 0 与 2 对 H.265 都是
 *     完整的 POC，本驱动不覆盖它）。P 帧的参考 POC 取参考槽的参考信息，不取会话的
 *     状态：写表的 delta_poc_s0_minus1 按它算（库要求 RefPoc 小于 Poc 且差不超过
 *     32768，7.4.8）。
 *
 *     参考核对：硬件不写参考列表重排与长期参考，解码端
 *     按缺省列表取参考。H.265 的解码端 DPB 在默认操作下有两项：本帧的参考（P 帧）与
 *     本帧（作参考时）。会话的参考状态因此记两项（panvk_video_enc_ref_state 的
 *     slots，H.264 只填第一项），P 帧的 (参考槽, POC) 必须落在其中，且
 *     RefPicList0[0] 等于参考槽、num_ref_idx_l0_active_minus1 为 0。H.265 没有
 *     frame_num（按 POC 排序），核对不比它，记 0。核不过的帧不改状态（由调用方保证不
 *     提交）；状态在通过帧之后的推进里换成"本帧的参考、本帧（作参考时）"，IDR 的清空
 *     也在那里（第 13 步）。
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
#include "venc_h265.h"

#include "panvk_video_cmd.h"
#include "panvk_video_enc.h"
#include "panvk_video_enc_rules.h"

/* ------------------------------------------------------------------ */
/* 换算块与写表出参的存储形状                                          */
/* ------------------------------------------------------------------ */

/* 换算块里格式自己的那一份：一帧的参数集入参与帧字段，其后是参考核对与参考状态推进
 * 要用的几项（录制时按应用的结构取下来，执行时不再看应用的指针）。
 *
 * 参考的三组字段：
 *   · has_setup、setup_slot：作参考的帧把重建帧写进 setup 槽，通过之后这一项成为
 *     会话参考状态里的"本帧"；
 *   · ref_count、ref_slot、ref_poc、ref_info_present：本帧的参考槽与它的
 *     StdVideoEncodeH265ReferenceInfo 的 PicOrderCntVal（H.265 的参考核对是
 *     "槽号 + POC 落在会话的两项状态里"）；
 *   · ref_list0_count、ref_list0_first：应用给的 num_ref_idx_l0_active_minus1 与
 *     RefPicList0[0]（缺省列表的第一项，解码端按它取参考）。 */
struct panvk_video_enc_h265_params {
   VENC_H265_EXT_PS ps;

   uint32_t frame_type; /* VENC_FRAME_IDR 或 VENC_FRAME_P，与换算块的头相同 */
   uint32_t is_reference;
   uint32_t poc;        /* 本帧的完整 POC（写表按参数集的位宽取低位） */
   uint32_t has_setup;
   uint32_t setup_slot;
   uint32_t ref_count;
   uint32_t ref_slot;
   int32_t ref_poc;     /* 参考帧的完整 POC（RefPoc） */
   uint32_t ref_info_present;
   uint32_t ref_list0_count;
   int32_t ref_list0_first;
};

/* 写表接点交回的库出参：布局（写表的地址与容量由它算）、参数集（结果换算用它的
 * 8×8 块数）与一帧的出参（结果判定按它，POC 的模也在这里）。三者都是库的结构，
 * 本头之外的定义只在包含 venc_h265.h 的源文件里，容量由下面的编译期核对保证。 */
struct panvk_video_enc_h265_pass {
   VENC_H265_LAYOUT layout;
   VENC_H265_PS ps;
   VENC_H265_OUT out;
};

static_assert(sizeof(struct panvk_video_enc_h265_pass) <=
                 PANVK_VIDEO_ENC_PASS_BYTES,
              "H.265 的写表出参超过 PANVK_VIDEO_ENC_PASS_BYTES");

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
h265_why(char *why, size_t cap, const char *field, int64_t value,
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
      /* 截断标记是三个点加结尾的 '\0'，要四个字节；容量不到 4 时没有地方放它们，
       * 就留 snprintf 已经写好的截断串（它自己以 '\0' 收尾）。 */
      if (cap >= 4u) {
         memcpy(why + cap - 4u, "...", 3u);
         why[cap - 1u] = '\0';
      }
   }
}

/* ------------------------------------------------------------------ */
/* 参数集的取用                                                        */
/* ------------------------------------------------------------------ */

/* 会话参数对象里指定编号的 VPS、SPS 与 PPS；没有时回 NULL。运行时的
 * vk_video_find_h265_enc_std_vps/sps/pps 按编号直取并且不查存在（找不到解引用空指针），
 * 因此本层先按个数与编号找一遍。 */
static const StdVideoH265VideoParameterSet *
h265_find_vps(const struct vk_video_session_parameters *params, uint32_t id)
{
   uint32_t i;

   for (i = 0; i < params->h265_enc.h265_vps_count; i++) {
      if ((uint32_t)params->h265_enc.h265_vps[i].base.vps_video_parameter_set_id ==
          id)
         return &params->h265_enc.h265_vps[i].base;
   }
   return NULL;
}

static const StdVideoH265SequenceParameterSet *
h265_find_sps(const struct vk_video_session_parameters *params, uint32_t id)
{
   uint32_t i;

   for (i = 0; i < params->h265_enc.h265_sps_count; i++) {
      if ((uint32_t)params->h265_enc.h265_sps[i].base.sps_seq_parameter_set_id ==
          id)
         return &params->h265_enc.h265_sps[i].base;
   }
   return NULL;
}

static const StdVideoH265PictureParameterSet *
h265_find_pps(const struct vk_video_session_parameters *params, uint32_t id)
{
   uint32_t i;

   for (i = 0; i < params->h265_enc.h265_pps_count; i++) {
      if ((uint32_t)params->h265_enc.h265_pps[i].base.pps_pic_parameter_set_id ==
          id)
         return &params->h265_enc.h265_pps[i].base;
   }
   return NULL;
}

/* StdVideoH265ProfileIdc 定义的 profile（vulkan_video_codec_h265std.h）。0 与
 * STD_VIDEO_H265_PROFILE_IDC_INVALID 不是 profile。 */
static bool
h265_profile_defined(uint32_t value)
{
   switch (value) {
   case STD_VIDEO_H265_PROFILE_IDC_MAIN:
   case STD_VIDEO_H265_PROFILE_IDC_MAIN_10:
   case STD_VIDEO_H265_PROFILE_IDC_MAIN_STILL_PICTURE:
   case STD_VIDEO_H265_PROFILE_IDC_FORMAT_RANGE_EXTENSIONS:
   case STD_VIDEO_H265_PROFILE_IDC_SCC_EXTENSIONS:
      return true;
   default:
      return false;
   }
}

/* 编码核按哪个 profile 编：取会话的 profile（VkVideoEncodeH265ProfileInfoKHR 的
 * stdProfileIdc，建会话时已核过，本驱动只收 Main）。SPS 的 general_profile_idc 由应用
 * 写进它自己的码流，这里只核它不与会话矛盾：
 *   · 是一种已定义的 profile 而不是会话的那一种 → 拒绝，原因写两种取值；
 *   · 0 或表外的取值不表示任何 profile，按会话的 profile 编。运行时深拷贝参数集时，
 *     应用没给 pProfileTierLevel 的 SPS 拿到的是全 0 的 profile_tier_level
 *     （vk_video.c 的 copy_or_zero_init），指针却不为空；只按 SPS 取会把 0 交给编码库，
 *     到执行一帧写表时才按 LAYOUT 拒绝。 */
static bool
h265_profile(const struct vk_video_session *vid,
             const StdVideoH265SequenceParameterSet *sps, uint32_t *profile,
             char *why, size_t why_size)
{
   const uint32_t session_profile = (uint32_t)vid->h265.profile_idc;
   const uint32_t sps_profile =
      sps->pProfileTierLevel != NULL
         ? (uint32_t)sps->pProfileTierLevel->general_profile_idc
         : 0u;

   if (h265_profile_defined(sps_profile) && sps_profile != session_profile) {
      char reason[160];

      snprintf(reason, sizeof(reason),
               "the SPS names another profile than the video session "
               "(stdProfileIdc %u)",
               (unsigned)session_profile);
      h265_why(why, why_size, "general_profile_idc", sps_profile, reason);
      return false;
   }
   *profile = session_profile;
   return true;
}

/* ------------------------------------------------------------------ */
/* 换算：应用的一帧换成参数集入参与帧字段（录制时调）                  */
/* ------------------------------------------------------------------ */

bool
panvk_video_enc_h265_translate(struct panvk_video_cmd_buffer *cmd,
                               VkVideoSessionKHR session,
                               VkVideoSessionParametersKHR parameters,
                               uint32_t codec,
                               const VkVideoEncodeInfoKHR *pEncodeInfo,
                               struct panvk_video_cmd_translated *out,
                               char *why, size_t why_size)
{
   const VkVideoEncodeH265PictureInfoKHR *picture_info;
   const StdVideoEncodeH265PictureInfo *picture;
   const StdVideoH265VideoParameterSet *vps;
   const StdVideoH265SequenceParameterSet *sps;
   const StdVideoH265PictureParameterSet *pps;
   struct vk_video_session_parameters *vk_params;
   struct panvk_video_enc_h265_params *params;
   struct panvk_video_enc_exec_head *head;
   VkExtent2D extent;
   VkExtent2D enc_size = {0u, 0u};
   uint32_t profile = 0u;

   if (codec != (uint32_t)PANVK_VIDEO_ENC_CODEC_H265) {
      h265_why(why, why_size, "codec", codec,
               "the H.265 translate got another codec");
      return false;
   }

   /* 格式结构与片段头：录制的公共段已核过个数与空指针，这里按同一次序再取一遍
    * （换算函数可以单独调，不能假定只从录制的入口进来）。片头的语法字段不进
    * EXT_PS（见文件头），这里只核它存在。 */
   picture_info = vk_find_struct_const(
      pEncodeInfo->pNext, VIDEO_ENCODE_H265_PICTURE_INFO_KHR);
   if (picture_info == NULL || picture_info->pStdPictureInfo == NULL) {
      h265_why(why, why_size, "pStdPictureInfo", 0,
               "the encode info carries no H.265 picture info");
      return false;
   }
   picture = picture_info->pStdPictureInfo;
   if (picture_info->naluSliceSegmentEntryCount != 1u ||
       picture_info->pNaluSliceSegmentEntries == NULL ||
       picture_info->pNaluSliceSegmentEntries[0].pStdSliceSegmentHeader == NULL) {
      h265_why(why, why_size, "naluSliceSegmentEntryCount",
               picture_info->naluSliceSegmentEntryCount,
               "one encode operation carries exactly one slice segment with a "
               "header");
      return false;
   }

   /* 本帧用的 VPS、SPS 与 PPS 来自 BEGIN_CODING 绑定的参数对象（已按覆盖表改过）。 */
   vk_params = parameters != VK_NULL_HANDLE
                  ? vk_video_session_parameters_from_handle(parameters)
                  : NULL;
   if (vk_params == NULL) {
      h265_why(why, why_size, "videoSessionParameters", 0,
               "the coding scope binds no session parameters object, so the "
               "parameter sets of this frame are not available");
      return false;
   }
   /* 参数对象的编码操作必须是 H.265：vk_video_session_parameters 的 h264_enc 与
    * h265_enc 是同一个 union 的两支（src/vulkan/runtime/vk_video.h），布局不同
    * （h265_vps 落在 h264_sps 上、h265_sps_count 落在 h264 的另一个计数字段上），
    * H.264 的参数对象按 H.265 读就是越界读与垃圾换算。录制一侧与 BEGIN_CODING 都不核
    * 会话和参数对象的格式，因此这里必须自己拒绝。 */
   if (vk_params->op != VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR) {
      h265_why(why, why_size, "videoSessionParameters", (int64_t)vk_params->op,
               "the session parameters object is not H.265 encode parameters, so "
               "its parameter sets are not the union member this frame reads (the "
               "H.265 VPS, SPS and PPS would be another format's fields)");
      return false;
   }
   /* StdVideoEncodeH265PictureInfo 的三个编号：VPS 号（SPS 里的）、SPS 号（PPS 里的）
    * 与 PPS 号（标准头的命名）。 */
   vps = h265_find_vps(vk_params, picture->sps_video_parameter_set_id);
   if (vps == NULL) {
      h265_why(why, why_size, "sps_video_parameter_set_id",
               picture->sps_video_parameter_set_id,
               "the session parameters object has no VPS with this id");
      return false;
   }
   sps = h265_find_sps(vk_params, picture->pps_seq_parameter_set_id);
   if (sps == NULL) {
      h265_why(why, why_size, "pps_seq_parameter_set_id",
               picture->pps_seq_parameter_set_id,
               "the session parameters object has no SPS with this id");
      return false;
   }
   pps = h265_find_pps(vk_params, picture->pps_pic_parameter_set_id);
   if (pps == NULL) {
      h265_why(why, why_size, "pps_pic_parameter_set_id",
               picture->pps_pic_parameter_set_id,
               "the session parameters object has no PPS with this id");
      return false;
   }
   /* 三个参数集的链：SPS 与 PPS 都要指向应用给的那一个 VPS，PPS 要指向那一个 SPS。 */
   if ((uint32_t)sps->sps_video_parameter_set_id !=
       (uint32_t)vps->vps_video_parameter_set_id ||
       (uint32_t)pps->sps_video_parameter_set_id !=
          (uint32_t)vps->vps_video_parameter_set_id) {
      h265_why(why, why_size, "sps_video_parameter_set_id",
               pps->sps_video_parameter_set_id,
               "the SPS and PPS must refer to the VPS the picture names");
      return false;
   }
   if ((uint32_t)pps->pps_seq_parameter_set_id !=
       (uint32_t)sps->sps_seq_parameter_set_id) {
      h265_why(why, why_size, "pps_seq_parameter_set_id",
               pps->pps_seq_parameter_set_id,
               "the PPS refers to another SPS than the picture names");
      return false;
   }
   /* EXT_PS 的 profile 取会话的 profile（见 h265_profile）。 */
   {
      const struct vk_video_session *vid =
         session != VK_NULL_HANDLE ? vk_video_session_from_handle(session) : NULL;

      if (vid == NULL) {
         h265_why(why, why_size, "videoSession", 0,
                  "the coding scope binds no video session, so the profile of "
                  "this frame is not available");
         return false;
      }
      if (!h265_profile(vid, sps, &profile, why, why_size))
         return false;
   }

   /* 编码尺寸：编码核编的是 SPS 的图像尺寸（覆盖之后是最小 CU 8 的整数倍），裁掉
    * 一致性窗口之后要等于 codedExtent，且不超过 codedExtent 取到访问粒度（CTU 64）的
    * 整数倍。判据与依据见 panvk_video_enc_rules.h 的 panvk_video_enc_h265_coded_size：
    * FFmpeg 按编码输入粒度 64 把 1920×1080 写成 1920×1088 加下边 4 的裁剪窗，这是
    * H.265 7.4.3.2.1 的正常写法。编码库按这一尺寸算布局，EXT_PS 的 CodedWidth/Height
    * 取自同一份 SPS，库的 VENC_H265_EXT_REJ_CODED_SIZE 在驱动路径上不会触发，是作为最后的处理。 */
   extent = pEncodeInfo->srcPictureResource.codedExtent;
   if (extent.width == 0u || extent.height == 0u) {
      h265_why(why, why_size, "codedExtent",
               (int64_t)extent.width * 0x10000 + (int64_t)extent.height,
               "the input picture's codedExtent is empty");
      return false;
   }
   {
      struct panvk_video_enc_caps caps;

      panvk_video_enc_caps_get(PANVK_VIDEO_ENC_CODEC_H265, &caps);
      if (!panvk_video_enc_h265_coded_size(sps, extent,
                                           caps.picture_access_granularity,
                                           &enc_size, why, why_size))
         return false;
   }

   params = panvk_video_enc_translate_alloc(cmd, (uint32_t)sizeof(*params), out);
   if (params == NULL) {
      h265_why(why, why_size, "translated", 0,
               "the command buffer could not allocate the translated block");
      return false;
   }
   head = panvk_video_enc_translate_head(out);

   /* 帧类型：IDR 要求 IrapPicFlag 为 1（片头按
    * IRAP 写，7.3.6.1），且必是参考帧——IDR_W_RADL 的 nal_unit_type 在 1～15 之外
    * 的参考一类，解码端一定把它放进 DPB；本驱动的参考状态按 is_reference 记它，应用给
    * 0 时两边分岔。 */
   switch (picture->pic_type) {
   case STD_VIDEO_H265_PICTURE_TYPE_IDR:
      if (picture->flags.IrapPicFlag == 0u) {
         h265_why(why, why_size, "IrapPicFlag", 0,
                  "pic_type is IDR while IrapPicFlag is 0");
         return false;
      }
      if (picture->flags.is_reference == 0u) {
         h265_why(why, why_size, "is_reference", 0,
                  "an IDR picture is a reference picture (H.265 8.2.1), but the "
                  "picture info marks it as not used for reference");
         return false;
      }
      params->frame_type = (uint32_t)VENC_FRAME_IDR;
      break;
   case STD_VIDEO_H265_PICTURE_TYPE_P:
      params->frame_type = (uint32_t)VENC_FRAME_P;
      break;
   default:
      h265_why(why, why_size, "pic_type", (int64_t)picture->pic_type,
               "only IDR and P pictures are encoded by this driver");
      return false;
   }

   /* 参数集字段逐项取自覆盖之后的 SPS 与 PPS（表见文件头，Profile 取会话的）。前九项
    * 与 AmpEnabled 是应用的值，其余九项是库的固定项；两侧都必须与库的取值一致，不一致时由 venc_h265_build_ext 按
    * VENC_H265_EXT_REJ_CODED_SIZE / _FIXED / _LOG2 等拒绝。 */
   params->ps.Profile = profile;
   params->ps.CodedWidth = sps->pic_width_in_luma_samples;
   params->ps.CodedHeight = sps->pic_height_in_luma_samples;
   params->ps.Log2MaxPocLsbMinus4 = sps->log2_max_pic_order_cnt_lsb_minus4;
   /* POC 位宽减 4 的语法是 u(4)（0～15），硬件与库只做 16 位的 POC 低位（4 加 12，
    * venc_h265_ps.c 的 VENC_H265_EXT_REJ_LOG2）。SPS 覆盖不改这一项
    * （panvk_video_enc_params.c 的 panvk_video_enc_override_h265_sps），应用给 13～
    * 15 时库要到写表（执行一帧的第 7 步）才拒，暴露晚；驱动先在这里拒，库的 REJ_LOG2
    * 是作为最后的处理。字段名与库的取值口径相同（语法元素名 + 原样取值）。 */
   if (params->ps.Log2MaxPocLsbMinus4 > VENC_H265_LOG2_MAX_POC_LSB_MINUS4) {
      h265_why(why, why_size, "log2_max_pic_order_cnt_lsb_minus4",
               params->ps.Log2MaxPocLsbMinus4,
               "the POC lsb the hardware and the library write is 16 bits at "
               "most (log2_max_pic_order_cnt_lsb_minus4 up to 12)");
      return false;
   }
   params->ps.SaoEnabled = sps->flags.sample_adaptive_offset_enabled_flag;
   params->ps.LoopFilterAcrossSlices =
      pps->flags.pps_loop_filter_across_slices_enabled_flag;
   params->ps.SliceChromaQpOffsetsPresent =
      pps->flags.pps_slice_chroma_qp_offsets_present_flag;
   params->ps.ListsModificationPresent = pps->flags.lists_modification_present_flag;
   params->ps.StrongIntraSmoothing =
      sps->flags.strong_intra_smoothing_enabled_flag;

   params->ps.Log2MinCbMinus3 = sps->log2_min_luma_coding_block_size_minus3;
   params->ps.Log2DiffMaxMinCb = sps->log2_diff_max_min_luma_coding_block_size;
   params->ps.Log2MinTbMinus2 = sps->log2_min_luma_transform_block_size_minus2;
   params->ps.Log2DiffMaxMinTb =
      sps->log2_diff_max_min_luma_transform_block_size;
   params->ps.MaxTrDepthInter = sps->max_transform_hierarchy_depth_inter;
   params->ps.MaxTrDepthIntra = sps->max_transform_hierarchy_depth_intra;
   params->ps.AmpEnabled = sps->flags.amp_enabled_flag;
   params->ps.LongTermRefsPresent = sps->flags.long_term_ref_pics_present_flag;
   params->ps.TransformSkip = pps->flags.transform_skip_enabled_flag;
   params->ps.ConstrainedIntraPred = pps->flags.constrained_intra_pred_flag;
   params->ps.PpsId = pps->pps_pic_parameter_set_id;

   /* 帧字段（表见文件头）。 */
   params->poc = (uint32_t)picture->PicOrderCntVal;
   params->is_reference = picture->flags.is_reference != 0u ? 1u : 0u;

   /* setup 槽：作参考的帧把重建帧写进它，通过之后它成为会话参考状态的"本帧"一项。 */
   /* 槽号先核：参考状态按槽号记，越出会话槽范围的槽号不是合法的 DPB 槽
    * （VUID-vkCmdEncodeVideoKHR-pEncodeInfo-08213、slotIndex-08217）。 */
   if (!panvk_video_enc_cmd_slots_check(session, pEncodeInfo, why, why_size))
      return false;
   if (pEncodeInfo->pSetupReferenceSlot != NULL) {
      params->has_setup = 1u;
      params->setup_slot = (uint32_t)pEncodeInfo->pSetupReferenceSlot->slotIndex;
   }

   /* 参考槽与它的参考信息：槽号与 PicOrderCntVal 要落在会话的两项状态里（核对在
    * ref_check 里做，这里只取下来）。H.265 没有 frame_num，参考状态的这一项不记。 */
   if (pEncodeInfo->referenceSlotCount != 0u &&
       pEncodeInfo->pReferenceSlots != NULL) {
      const VkVideoReferenceSlotInfoKHR *slot = &pEncodeInfo->pReferenceSlots[0];
      const VkVideoEncodeH265DpbSlotInfoKHR *dpb = vk_find_struct_const(
         slot->pNext, VIDEO_ENCODE_H265_DPB_SLOT_INFO_KHR);

      params->ref_count = 1u;
      params->ref_slot = (uint32_t)slot->slotIndex;
      if (dpb != NULL && dpb->pStdReferenceInfo != NULL) {
         params->ref_info_present = 1u;
         params->ref_poc = dpb->pStdReferenceInfo->PicOrderCntVal;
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
      head->enc_width = enc_size.width;
      head->enc_height = enc_size.height;
      head->slice_rewrite = 0u;
   }

   return true;
}

/* ------------------------------------------------------------------ */
/* 参考核对（执行一帧的第 4 步）                                        */
/* ------------------------------------------------------------------ */

/* 本帧的 (参考槽, POC) 是否落在会话的两项状态里。命中回 true；否则 *field 与 *value
 * 写出第一处不符的那一项（槽号找得到而 POC 不同给 referencePicOrderCnt，槽号根本不在
 * 呢给 referenceSlotIndex），调用方按它写一行。 */
static bool
h265_ref_in_dpb(const struct panvk_video_enc_ref_state *refs,
                const struct panvk_video_enc_h265_params *params,
                const char **field, int64_t *value)
{
   bool slot_seen = false;
   uint32_t i;

   for (i = 0; i < refs->count && i < (uint32_t)ARRAY_SIZE(refs->slots); i++) {
      const struct panvk_video_enc_ref_slot *entry = &refs->slots[i];

      if (!entry->valid || entry->slot_index != params->ref_slot)
         continue;
      slot_seen = true;
      if (entry->poc == (uint32_t)params->ref_poc)
         return true;
   }
   if (slot_seen) {
      *field = "referencePicOrderCnt";
      *value = params->ref_poc;
   } else {
      *field = "referenceSlotIndex";
      *value = (int64_t)params->ref_slot;
   }
   return false;
}

/* 参考核对：不过时把原因写进 why 并回非 0，会话的参考状态不动（调用方不提交这一帧）。
 *
 * IDR 只核"不许带参考槽"：清空状态不在这里做。核对是执行一帧的第 4 步，后面还有
 * 写表、提交、等栏与结果判定；IDR 过了核对而后续任何一步失败时这一帧没有提交，若
 * 状态在这里就清了，下一帧合法的 P（仍引用旧参考）会被 referenceState 拒绝。清空
 * 因此挪到 ref_update（第 13 步，只对真正通过的一帧生效）。
 *
 * P 帧要求会话里有一项以上的 DPB 状态，并且它的 (参考槽, POC) 落在其中；参考列表的
 * 第一项就是参考槽，且只有一个活动的 L0 参考。 */
static int
h265_ref_check(struct panvk_video_session *session, const void *translated,
               uint32_t size, char *why, size_t why_size)
{
   const struct panvk_video_enc_h265_params *params = translated;
   struct panvk_video_enc_ref_state *refs;

   if (params == NULL ||
       size < (uint32_t)sizeof(struct panvk_video_enc_h265_params)) {
      h265_why(why, why_size, "translated", size,
               "the translated block is smaller than one H.265 frame");
      return -1;
   }

   refs = panvk_video_enc_session_refs(session);
   if (refs == NULL) {
      h265_why(why, why_size, "session", 0,
               "the session has no encode state to check references against");
      return -1;
   }

   if (params->frame_type == (uint32_t)VENC_FRAME_IDR) {
      if (params->ref_count != 0u) {
         h265_why(why, why_size, "referenceSlotCount", params->ref_count,
                  "an IDR picture has no reference");
         return -1;
      }
      return 0;
   }

   /* P 帧：会话的参考状态里要有一项（IDR 之后是 IDR 一项）。 */
   if (refs->count == 0u) {
      h265_why(why, why_size, "referenceState", 0,
               "the encode session holds no reference picture (no IDR or "
               "reference picture of this session has been encoded), so the "
               "default list the P picture takes has no entry");
      return -1;
   }
   /* 作参考的帧要有 setup 槽，否则下一帧的状态里无处记它。 */
   if (params->is_reference != 0u && params->has_setup == 0u) {
      h265_why(why, why_size, "pSetupReferenceSlot", 0,
               "a reference picture must give the slot its reconstruction is "
               "written to");
      return -1;
   }
   if (params->ref_count != 1u) {
      h265_why(why, why_size, "referenceSlotCount", params->ref_count,
               "a P picture takes exactly one reference");
      return -1;
   }
   if (params->ref_info_present == 0u) {
      h265_why(why, why_size, "pStdReferenceInfo", 0,
               "the reference slot carries no StdVideoEncodeH265ReferenceInfo, "
               "so its PicOrderCntVal is not available");
      return -1;
   }
   /* 一张片只有一个活动的 L0 参考：num_ref_idx_l0_active_minus1 为 0。 */
   if (params->ref_list0_count != 0u) {
      h265_why(why, why_size, "num_ref_idx_l0_active_minus1",
               params->ref_list0_count,
               "the hardware writes no reference list modification and the "
               "decoder takes one L0 entry");
      return -1;
   }
   /* 缺省列表的第一项就是本帧的参考槽。 */
   if (params->ref_list0_first != (int32_t)params->ref_slot) {
      h265_why(why, why_size, "RefPicList0[0]", params->ref_list0_first,
               "the reference list's first entry is not the reference slot of "
               "this frame");
      return -1;
   }
   /* 参考的 (槽号, POC) 落在会话参考状态的两项里。 */
   {
      const char *field = NULL;
      int64_t value = 0;

      if (!h265_ref_in_dpb(refs, params, &field, &value)) {
         h265_why(why, why_size, field, value,
                  "the reference picture is not one of the two pictures the "
                  "encode session holds as references, so the default list "
                  "would name another picture");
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
h265_build(struct panvk_video_session *session, const void *translated,
           uint32_t size, const struct panvk_video_enc_frame *frame, void *priv,
           uint32_t priv_size, void *out, uint32_t out_size, char *why,
           size_t why_size)
{
   const struct panvk_video_enc_h265_params *params = translated;
   struct panvk_video_enc_h265_pass *pass = out;
   VENC_H265_ENCODE_EXT enc;
   VENC_H265_BUILD_ERROR err;
   uint32_t code;

   (void)session;

   if (params == NULL || frame == NULL || priv == NULL || pass == NULL ||
       size < (uint32_t)sizeof(*params) ||
       priv_size < (uint32_t)VENC_WTAB_PRIV_SIZE ||
       out_size < (uint32_t)sizeof(*pass)) {
      h265_why(why, why_size, "build", size,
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
   enc.Poc = params->poc;
   /* RefPoc 只对 P 帧有意义；帧内帧的参考集是空集，库不看它。 */
   enc.RefPoc = (uint32_t)params->ref_poc;
   enc.SrcLuma = frame->src_luma;
   enc.SrcChroma = frame->src_chroma;
   enc.SrcStride = frame->src_stride;
   enc.RecnWrite = frame->recn_write;
   enc.ThumbWrite = frame->thumb_write;
   enc.CmvWrite = frame->cmv_write;
   enc.RecnRef = frame->recn_ref;
   enc.ThumbRef = frame->thumb_ref;
   enc.CmvRef = frame->cmv_ref;
   enc.Stream = frame->stream;
   enc.StreamCap = frame->stream_cap;
   /* 预留区由本进程定，本驱动没有预留区（与 D3D12 一侧的传值相同）。 */
   enc.ResvStart = 0u;
   enc.ResvSize = 0u;
   enc.Layout = &pass->layout;
   enc.PsOut = &pass->ps;
   enc.Priv = priv;
   enc.Rc = frame->rc_frame;

   code = venc_h265_build_ext(&enc, &pass->out, &err);
   if (code != VENC_H265_BUILD_OK) {
      h265_why(why, why_size, err.Field != NULL ? err.Field : "table", err.Value,
               venc_h265_build_reason_name(code));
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
h265_finish(struct panvk_video_session *session, const void *out,
            uint32_t out_size, uint32_t status, uint32_t stream_bytes,
            uint32_t write_ptr, uint32_t stream_cap, uint32_t qp_sum,
            struct panvk_video_enc_pass *pass, char *why, size_t why_size)
{
   struct panvk_video_enc_h265_pass *block =
      (struct panvk_video_enc_h265_pass *)(uintptr_t)out;
   VENC_H265_STATUS st;
   VENC_H265_FINISH_ERROR err;
   VENC_RC_RESULT rc;
   uint32_t code;

   (void)session;

   if (block == NULL || pass == NULL ||
       out_size < (uint32_t)sizeof(struct panvk_video_enc_h265_pass)) {
      h265_why(why, why_size, "finish", out_size,
               "the result check needs the output of this frame's write table");
      return -1;
   }

   memset(&st, 0, sizeof(st));
   st.Status = status;
   st.StreamBytes = stream_bytes;
   st.WritePtr = write_ptr;
   st.StreamCap = stream_cap;
   memset(&err, 0, sizeof(err));

   code = venc_h265_finish_ext(&st, &block->out, &err);
   if (code == VENC_H265_FINISH_REJ_OVERFLOW ||
       code == VENC_H265_FINISH_REJ_LENGTH_MAX) {
      h265_why(why, why_size, err.Field != NULL ? err.Field : "stream",
               err.Value, venc_h265_finish_reason_name(code));
      return 1;
   }
   if (code != VENC_H265_FINISH_OK) {
      h265_why(why, why_size, err.Field != NULL ? err.Field : "status",
               err.Value, venc_h265_finish_reason_name(code));
      return -1;
   }

   /* 结果换成码率要的量：实际位数（本帧码流的总长度乘 8）、QP 和原样、块数是编码尺寸
    * 的 8×8 块数（与 H.264 的 16×16 宏块数不同，库按布局算）。 */
   memset(&rc, 0, sizeof(rc));
   code = venc_h265_rc_result(&block->out, &block->layout, qp_sum, &rc, &err);
   if (code != VENC_H265_FINISH_OK) {
      h265_why(why, why_size, err.Field != NULL ? err.Field : "rc", err.Value,
               venc_h265_finish_reason_name(code));
      return -1;
   }

   pass->bytes = block->out.FrameBytes;
   pass->qp_sum = qp_sum;
   pass->qp_blocks = rc.QpBlocks;
   pass->frame_bits = rc.FrameBits;
   return 0;
}

/* ------------------------------------------------------------------ */
/* 参考状态的推进（执行一帧的第 13 步）                                 */
/* ------------------------------------------------------------------ */

/* 帧通过之后推进会话的参考状态。H.265 的解码端 DPB 在默认操作下是两项：本帧的参考
 * （P 帧有）与本帧（作参考时）。推进因此把状态整份换成这两项，而不是像 H.264 那样只
 * 记最近一个参考帧：H.264 的 P 片按"解码次序里最近一个参考帧"取一个，H.265 的缺省
 * 列表按 DPB 取，前两帧都可能被下一个 P 参考。
 *
 * IDR 在这里清空状态（解码端的 DPB 在 IDR 之前的内容都被清掉），清空之后按 setup 槽
 * 写入这一帧。清空必须放在第 13 步而不是第 4 步的核对：核对通过之后这一帧还要写表、
 * 提交、等栏与判结果，任何一步失败它都没有提交，提前清空会让解码端还留着旧参考、驱动
 * 却认为没有。
 *
 * frame_num 一项 H.265 没有（HEVC 用 POC 排序），状态里记 0；核对不比它。
 * picture 记 NULL：本驱动不需要应用的图像记录（执行一侧按记录的参考槽取图像与地址）。
 */
static void
h265_ref_update(struct panvk_video_session *session, const void *translated,
                uint32_t size, const struct panvk_video_enc_frame *frame)
{
   const struct panvk_video_enc_h265_params *params = translated;
   struct panvk_video_enc_ref_state *refs;
   struct panvk_video_enc_ref_slot *slots;
   uint32_t written = 0u;
   uint32_t i;

   (void)frame;

   if (params == NULL ||
       size < (uint32_t)sizeof(struct panvk_video_enc_h265_params))
      return;

   refs = panvk_video_enc_session_refs(session);
   if (refs == NULL)
      return;

   slots = refs->slots;
   /* IDR：解码端的 DPB 从空开始，本帧的参考一项没有。整个表先清空，之后只按 setup
    * 槽写本帧（P 帧的两项不会残留）。 */
   if (params->frame_type == (uint32_t)VENC_FRAME_IDR)
      memset(slots, 0, sizeof(refs->slots));
   else if (params->ref_count == 1u) {
      /* P 帧：本帧的参考是状态的第一项。ref_check 已核过它与旧状态一致。 */
      slots[written].picture = NULL;
      slots[written].slot_index = params->ref_slot;
      slots[written].poc = (uint32_t)params->ref_poc;
      slots[written].frame_num = 0u;
      slots[written].valid = true;
      written++;
   }

   /* 作参考的帧必定有 setup 槽（ref_check 已核过）；没有时不记，避免把 0 槽号当成
    * 一个真的参考。 */
   if (params->is_reference != 0u && params->has_setup != 0u) {
      slots[written].picture = NULL;
      slots[written].slot_index = params->setup_slot;
      slots[written].poc = params->poc;
      slots[written].frame_num = 0u;
      slots[written].valid = true;
      written++;
   }

   /* 状态里只留这一次写下的几项：上一帧留下的项（例如两帧状态里多出来的那一项）要
    * 清掉，避免下一帧的核对看到一个已经不在 DPB 的参考。 */
   for (i = written; i < (uint32_t)ARRAY_SIZE(refs->slots); i++)
      memset(&slots[i], 0, sizeof(slots[i]));
   refs->count = written;
}

const struct panvk_video_enc_ops panvk_video_enc_h265_ops = {
   .ref_check = h265_ref_check,
   .build = h265_build,
   .finish = h265_finish,
   .ref_update = h265_ref_update,
};
