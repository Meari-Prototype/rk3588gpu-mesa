/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-ENC

/*
 * panvk_video_enc_cmd.c --
 *     Vulkan 视频编码的命令录制：vkCmdEncodeVideoKHR 的记录、CONTROL 的码率与质量
 *     级别、BEGIN_CODING 的码率核对，以及覆盖位的纯函数。
 *
 *     与解码的记录同一张链表、同一套分配（panvk_video_cmd.c 的
 *     panvk_video_cmd_record_new 与 panvk_video_cmd_alloc）：载荷按记录种类定长，
 *     录制时把应用给的指针链上的值全部取下来，录制返回之后不再看应用的数组、pNext
 *     链与参数集结构。
 *
 *     一帧的库入参在录制时换算完：按格式实现换算函数，经
 *     panvk_video_enc_cmd_set_translate 装进本文件的表；没有装时这一帧记一条
 *     "没有换算"的不合格记录，执行一侧只写查询 ERROR。编码格式取自 pNext 上的
 *     格式 picture info 结构（两种格式的结构类型唯一），因此录制不看会话句柄；参数
 *     对象的句柄要看一次——覆盖位的参数集部分从它的"改过"位图里查（主机单测因此给
 *     BEGIN_CODING 一个真的参数对象）。
 *
 *     录制时已能判定的拒绝写在下面（一帧只记第一条）：片数不是 1、generatePrefixNalu
 *     为真、B 片、非 IDR 的 I 帧、参考多于 1、flags 非 0、codedOffset 不是 (0, 0)
 *     （编码的 codedOffsetGranularity 是 (0, 0)）。换算里另核槽号与 setup 槽的有无
 *     （VUID-08213、08217、08377，panvk_video_enc_cmd_slots_check）。原因行按种类分项
 *     计数：同一原因在这条命令缓冲上第一次写全文，此后只计数。
 *
 *     CONTROL 的码率部分：把应用给的码率参数取成一份（struct panvk_video_cmd_rc_state
 *     的字段）并按换算核一遍；换算拒绝的记录标"码率不合格"，执行一侧不看
 *     会话的码率状态、只写一行原因。换算用的宽高是能力的最小编码尺寸：CONTROL 在
 *     录制时不带帧尺寸（codedExtent 由 vkCmdEncodeVideoKHR 给），而尺寸界在建会话时
 *     已核过，这里只用于库的参数核对；执行一侧按会话的 maxCodedExtent 重新
 *     算一份配置交给 panvk_video_enc_rc_control。
 *
 *     BEGIN_CODING 的码率信息只作核对：规范要求它与执行时会话的
 *     码率状态一致。录制线程没有会话状态的副本（会话的码率状态由工作线程推进，无锁
 *     读取是数据竞争），因此与"本命令缓冲上一次记下的期望"比较：BEGIN_CODING 的
 *     副本或 CONTROL 的 ENCODE_RATE_CONTROL 与 RESET。不一致写一行，不拒绝。
 */

#include <assert.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "util/log.h"
#include "util/macros.h"
#include "util/u_atomic.h"

#include "vk_command_buffer.h"
#include "vk_log.h"
#include "vk_util.h"
#include "vk_video.h"

#include "panvk_entrypoints.h"

#include "panvk_video_cmd.h"
#include "panvk_video_enc.h"
#include "panvk_video_enc_rules.h"

/* CONTROL 记录里的码率状态只有应用给的那一段：它的字段与 struct
 * panvk_video_enc_rc_state 的开头逐字段相同，字节数也一样（模型状态与进度不存，
 * 见 panvk_video_cmd.h 的 struct panvk_video_enc_rc_params）。两处定义分开放，
 * 改其中一个就先改这里。 */
static_assert(sizeof(struct panvk_video_enc_rc_params) ==
                 PANVK_VIDEO_ENC_RC_PARAMS_BYTES,
              "PANVK_VIDEO_ENC_RC_PARAMS_BYTES 与记录里的码率状态不同长");
static_assert(PANVK_VIDEO_ENC_RC_PARAMS_BYTES % 8u == 0u,
              "记录里的码率状态要按 8 字节对齐（执行一侧按 rc_state 的指针读）");
/* 长度是 8 的倍数只说明末端的补齐。执行一侧按 panvk_video_cmd_control_rc 换成
 * rc_state 的指针读，rc 放在记录里的偏移同样要是 8 的倍数，因此对偏移另断一条。 */
static_assert(offsetof(struct panvk_video_cmd_control, rc) % 8u == 0u,
              "记录里的码率状态所在偏移要按 8 字节对齐（执行一侧按 rc_state 的指针读）");
static_assert(offsetof(struct panvk_video_enc_rc_state, mode) ==
                 offsetof(struct panvk_video_enc_rc_params, mode),
              "记录里的码率状态与 rc_state 的 mode 不同位");
static_assert(offsetof(struct panvk_video_enc_rc_state, use_min_qp) ==
                 offsetof(struct panvk_video_enc_rc_params, use_min_qp),
              "记录里的码率状态与 rc_state 的 use_min_qp 不同位");
static_assert(offsetof(struct panvk_video_enc_rc_state, max_qp_p) ==
                 offsetof(struct panvk_video_enc_rc_params, max_qp_p),
              "记录里的码率状态与 rc_state 的 max_qp_p 不同位");

/* 质量级别的个数：能力报 maxQualityLevels 为 1（两种格式相同，见
 * panvk_video_enc_caps_get），只有 0 级。 */
#define PANVK_VIDEO_ENC_QUALITY_LEVELS 1u

/* H.264 的每帧一片：片数组的长度必须是 1（能力报 maxSliceCount 1，H.265 的
 * maxSliceSegmentCount 也是 1）。 */

/* ------------------------------------------------------------------ */
/* 换算函数的表                                                        */
/* ------------------------------------------------------------------ */

/* 按编码格式的表，下标取 enum panvk_video_enc_codec。各格式在各自的实现里装；
 * 装与取都发生在建会话与录制时，不在提交线程上。 */
static panvk_video_enc_translate_fn enc_translate[PANVK_VIDEO_ENC_CODEC_COUNT];

void
panvk_video_enc_cmd_set_translate(uint32_t codec,
                                  panvk_video_enc_translate_fn translate)
{
   if (codec >= (uint32_t)PANVK_VIDEO_ENC_CODEC_COUNT)
      return;
   enc_translate[codec] = translate;
}

panvk_video_enc_translate_fn
panvk_video_enc_cmd_translate(uint32_t codec)
{
   if (codec >= (uint32_t)PANVK_VIDEO_ENC_CODEC_COUNT)
      return NULL;
   return enc_translate[codec];
}

/* ------------------------------------------------------------------ */
/* 覆盖位的纯函数                                    */
/* ------------------------------------------------------------------ */

/* H.264 的片头比较。硬件写的取值与依据：
 *
 *   · num_ref_idx_active_override_flag 写 0：venc_h264_frame.c 的 set_slice_regs
 *     把片头的两个寄存器（0x3BC 与 0x3C4）从 0 起填，只放片类型、PPS 号、帧号与
 *     去块的三项；0x3C4 的"列表 0 覆盖"位因此是 0（vepu580_regs.h 的
 *     VENC_580_SLICE_REF_LIST0_OVERRIDE 在置位之外一律为 0，注释写明"参考列表与
 *     去块…参考、列表 0 覆盖"）。
 *   · cabac_init_idc 写 0：同一处注释"CABAC 的起始上下文与覆盖标志都写 0"，
 *     0x3BC 的 VENC_580_SLICE_CABAC_INIT_IDC 从 0 起填。
 *   · direct_spatial_mv_pred_flag：只有 B 片的片头有这一位（7.3.3），本实现拒绝 B 片；
 *     P 片与 IDR 片的片头没有它，硬件也不写，因此不计入覆盖位。
 *   · slice_alpha_c0_offset_div2 与 slice_beta_offset_div2：硬件按 In->DeblockAlpha、
 *     DeblockBeta 写 0x3C4 的两个四位字段（set_slice_regs 的注释"两个偏移按四位
 *     补码写"），从应用的片头取这两个值，因此恒等、不计入覆盖位。
 *
 * slice 为空时只回参数集的位（应用给的片头结构缺失是另一条原因，由录制函数判）。 */
uint32_t
panvk_video_enc_cmd_override_bits_h264(uint32_t parameter_set_bits,
                                       const StdVideoEncodeH264PictureInfo *picture,
                                       const StdVideoEncodeH264SliceHeader *slice)
{
   uint32_t bits = parameter_set_bits;

   (void)picture;

   if (slice == NULL)
      return bits;

   if (slice->flags.num_ref_idx_active_override_flag != 0u)
      bits |= PANVK_VIDEO_ENC_CMD_OVERRIDE_REF_IDX;
   if (slice->cabac_init_idc != 0u)
      bits |= PANVK_VIDEO_ENC_CMD_OVERRIDE_CABAC_INIT;

   return bits;
}

/* H.265 的片头比较。硬件写的取值与依据（venc_h265_frame.c 的 set_slice_regs）：
 *
 *   · num_ref_idx_active_override_flag 写 0：0x3C0 的参考号覆盖位按"参考号与 PPS 的
 *     缺省值比"算，P 片相等写 0；I 片没有参考集，但 I 片的片头也没有这一位
 *     （7.3.6.3 只在 slice_type 不是 I 时有），应用置 1 时无法照办。
 *   · slice_temporal_mvp_enabled_flag 写 0：注释"TMVP 关，0x374 的两位写 0"。
 *   · short_term_ref_pic_set_sps_flag 写 0：注释"SPS 不带短期参考集，P 帧片头的
 *     短期标志写 0、参考集由硬件按 0x3C8～0x3D4 直接写在片头"。
 *   · collocated_from_l0_flag 写 1：0x3C8 的 VENC_580_H265_SLICE_ID_COL_FROM_L0
 *     写 1，注释"同位参考来自 L0"。
 *   · MaxNumMergeCand 写 2：0x3C8 的 VENC_580_H265_SLICE_ID_MAX_MERGE 写 2，
 *     注释"合并候选上限 2（照 MPP 的缺省）"。
 *
 * slice_temporal_mvp_enabled_flag 与 short_term_ref_pic_set_sps_flag 在应用的
 * StdVideoEncodeH265PictureInfoFlags 里（HEVC 把这两位放在图像一级），因此本函数的
 * 入参另有 picture。 */
uint32_t
panvk_video_enc_cmd_override_bits_h265(
   uint32_t parameter_set_bits, const StdVideoEncodeH265PictureInfo *picture,
   const StdVideoEncodeH265SliceSegmentHeader *slice)
{
   uint32_t bits = parameter_set_bits;

   if (slice != NULL) {
      if (slice->flags.num_ref_idx_active_override_flag != 0u)
         bits |= PANVK_VIDEO_ENC_CMD_OVERRIDE_REF_IDX;
      if (slice->flags.collocated_from_l0_flag != 1u)
         bits |= PANVK_VIDEO_ENC_CMD_OVERRIDE_COLLOCATED;
      if (slice->MaxNumMergeCand != 2u)
         bits |= PANVK_VIDEO_ENC_CMD_OVERRIDE_MERGE;
   }

   if (picture != NULL) {
      if (picture->flags.slice_temporal_mvp_enabled_flag != 0u)
         bits |= PANVK_VIDEO_ENC_CMD_OVERRIDE_TMVP;
      if (picture->flags.short_term_ref_pic_set_sps_flag != 0u)
         bits |= PANVK_VIDEO_ENC_CMD_OVERRIDE_RPS;
   }

   return bits;
}

/* ------------------------------------------------------------------ */
/* 码率信息的一份（BEGIN_CODING 的核对与 CONTROL 的换算共用）           */
/* ------------------------------------------------------------------ */

/* 把应用的码率信息取成一份。pNext 上两种格式的结构至多一个与会话的编码操作相符，
 * 这里两个都看、与出现的那一个取字段。 */
static void
enc_rc_check_fill(const VkVideoEncodeRateControlInfoKHR *info,
                  struct panvk_video_cmd_rc_check *out)
{
   const VkVideoEncodeH264RateControlInfoKHR *rate_h264;
   const VkVideoEncodeH265RateControlInfoKHR *rate_h265;

   memset(out, 0, sizeof(*out));

   if (info == NULL)
      return;

   out->present = true;
   out->mode = (uint32_t)info->rateControlMode;
   out->layer_count = info->layerCount;
   out->virtual_buffer_ms = info->virtualBufferSizeInMs;
   out->initial_virtual_buffer_ms = info->initialVirtualBufferSizeInMs;

   if (info->layerCount != 0u && info->pLayers != NULL) {
      const VkVideoEncodeRateControlLayerInfoKHR *layer = &info->pLayers[0];
      const VkVideoEncodeH264RateControlLayerInfoKHR *layer_h264 =
         vk_find_struct_const(
            layer->pNext, VIDEO_ENCODE_H264_RATE_CONTROL_LAYER_INFO_KHR);
      const VkVideoEncodeH265RateControlLayerInfoKHR *layer_h265 =
         vk_find_struct_const(
            layer->pNext, VIDEO_ENCODE_H265_RATE_CONTROL_LAYER_INFO_KHR);

      out->average_bitrate = layer->averageBitrate;
      out->peak_bitrate = layer->maxBitrate;
      out->frame_rate_num = layer->frameRateNumerator;
      out->frame_rate_den = layer->frameRateDenominator;

      if (layer_h264 != NULL) {
         out->use_min_qp = layer_h264->useMinQp != VK_FALSE;
         out->use_max_qp = layer_h264->useMaxQp != VK_FALSE;
         out->min_qp_i = layer_h264->minQp.qpI;
         out->min_qp_p = layer_h264->minQp.qpP;
         out->max_qp_i = layer_h264->maxQp.qpI;
         out->max_qp_p = layer_h264->maxQp.qpP;
      } else if (layer_h265 != NULL) {
         out->use_min_qp = layer_h265->useMinQp != VK_FALSE;
         out->use_max_qp = layer_h265->useMaxQp != VK_FALSE;
         out->min_qp_i = layer_h265->minQp.qpI;
         out->min_qp_p = layer_h265->minQp.qpP;
         out->max_qp_i = layer_h265->maxQp.qpI;
         out->max_qp_p = layer_h265->maxQp.qpP;
      }
   }

   rate_h264 = vk_find_struct_const(
      info->pNext, VIDEO_ENCODE_H264_RATE_CONTROL_INFO_KHR);
   rate_h265 = vk_find_struct_const(
      info->pNext, VIDEO_ENCODE_H265_RATE_CONTROL_INFO_KHR);

   if (rate_h264 != NULL) {
      out->gop_frames = rate_h264->gopFrameCount;
      out->idr_period = rate_h264->idrPeriod;
      out->consecutive_b_frames = rate_h264->consecutiveBFrameCount;
      out->temporal_layer_count = rate_h264->temporalLayerCount;
   } else if (rate_h265 != NULL) {
      out->gop_frames = rate_h265->gopFrameCount;
      out->idr_period = rate_h265->idrPeriod;
      out->consecutive_b_frames = rate_h265->consecutiveBFrameCount;
      out->temporal_layer_count = rate_h265->subLayerCount;
   }
}

/* 两份码率状态是否逐项相同（encode-rate-control-state-matching）。两份都经
 * enc_rc_check_fill 填过（先 memset），填充字节也是同一个值，按字节比即可。 */
static bool
enc_rc_check_equal(const struct panvk_video_cmd_rc_check *a,
                   const struct panvk_video_cmd_rc_check *b)
{
   return memcmp(a, b, sizeof(*a)) == 0;
}

/* 应用给的码率模式换成会话码率状态的模式。不是四种之一时回 false。 */
static bool
enc_rc_mode_convert(uint32_t mode, enum panvk_video_enc_rc_mode *out)
{
   switch (mode) {
   case VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR:
      *out = PANVK_VIDEO_ENC_RC_DISABLED;
      return true;
   case VK_VIDEO_ENCODE_RATE_CONTROL_MODE_CBR_BIT_KHR:
      *out = PANVK_VIDEO_ENC_RC_CBR;
      return true;
   case VK_VIDEO_ENCODE_RATE_CONTROL_MODE_VBR_BIT_KHR:
      *out = PANVK_VIDEO_ENC_RC_VBR;
      return true;
   case VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DEFAULT_KHR:
      *out = PANVK_VIDEO_ENC_RC_DEFAULT;
      return true;
   default:
      return false;
   }
}

/* ------------------------------------------------------------------ */
/* CONTROL 的编码部分                                                  */
/* ------------------------------------------------------------------ */

void
panvk_video_enc_cmd_control(struct panvk_video_cmd_buffer *cmd,
                            const VkVideoCodingControlInfoKHR *pCodingControlInfo,
                            struct panvk_video_cmd_control *control)
{
   const bool want_rc =
      (pCodingControlInfo->flags &
       VK_VIDEO_CODING_CONTROL_ENCODE_RATE_CONTROL_BIT_KHR) != 0u;
   const bool want_quality =
      (pCodingControlInfo->flags &
       VK_VIDEO_CODING_CONTROL_ENCODE_QUALITY_LEVEL_BIT_KHR) != 0u;

   /* RESET 把会话的码率状态置回 DEFAULT：期望值随之清空（其余字段按 DEFAULT 读作
    * 全 0）。 */
   if ((pCodingControlInfo->flags & VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR) != 0u) {
      cmd->rc_expect.known = true;
      memset(&cmd->rc_expect.value, 0, sizeof(cmd->rc_expect.value));
   }

   if (want_quality) {
      const VkVideoEncodeQualityLevelInfoKHR *info = vk_find_struct_const(
         pCodingControlInfo->pNext, VIDEO_ENCODE_QUALITY_LEVEL_INFO_KHR);

      if (info == NULL) {
         if (panvk_video_cmd_reason_once(cmd,
                                         PANVK_VIDEO_CMD_REASON_CONTROL_QUALITY))
            mesa_logw("panvk: video command buffer %p: vkCmdControlVideoCodingKHR "
                      "with ENCODE_QUALITY_LEVEL carries no "
                      "VkVideoEncodeQualityLevelInfoKHR (object=control record "
                      "field=pNext value=absent); the record keeps the session's "
                      "quality level",
                      (const void *)cmd);
      } else if (info->qualityLevel >= PANVK_VIDEO_ENC_QUALITY_LEVELS) {
         if (panvk_video_cmd_reason_once(cmd,
                                         PANVK_VIDEO_CMD_REASON_CONTROL_QUALITY))
            mesa_logw("panvk: video command buffer %p: vkCmdControlVideoCodingKHR "
                      "asks quality level %u (object=control record "
                      "field=qualityLevel value=%u capability=0..%u); the record "
                      "keeps the session's quality level",
                      (const void *)cmd, info->qualityLevel, info->qualityLevel,
                      PANVK_VIDEO_ENC_QUALITY_LEVELS - 1u);
      } else {
         control->has_quality_level = true;
         control->quality_level = info->qualityLevel;
      }
   }

   if (!want_rc)
      return;

   {
      const VkVideoEncodeRateControlInfoKHR *info =
         vk_find_struct_const(pCodingControlInfo->pNext,
                              VIDEO_ENCODE_RATE_CONTROL_INFO_KHR);
      struct panvk_video_cmd_rc_check check;
      const VkVideoEncodeH265RateControlInfoKHR *rate_h265;
      struct panvk_video_enc_caps caps;
      enum panvk_video_enc_codec codec = PANVK_VIDEO_ENC_CODEC_H264;
      VENC_RC_CFG cfg;
      VENC_RC_ERROR err;

      if (info == NULL) {
         if (panvk_video_cmd_reason_once(
                cmd, PANVK_VIDEO_CMD_REASON_CONTROL_RC_MISSING))
            mesa_logw("panvk: video command buffer %p: vkCmdControlVideoCodingKHR "
                      "with ENCODE_RATE_CONTROL carries no "
                      "VkVideoEncodeRateControlInfoKHR (object=control record "
                      "field=pNext value=absent); the record does not change the "
                      "session's rate control state",
                      (const void *)cmd);
         return;
      }

      control->rc_present = true;
      enc_rc_check_fill(info, &check);

      /* 格式专用的码率信息指示会话的编码格式（两种格式的结构类型唯一）；没有时
       * 按 H.264 的尺寸界核参数（两者的最小编码尺寸都不为 0，尺寸界本身在建会话时
       * 核过）。 */
      rate_h265 = vk_find_struct_const(
         info->pNext, VIDEO_ENCODE_H265_RATE_CONTROL_INFO_KHR);
      if (rate_h265 != NULL)
         codec = PANVK_VIDEO_ENC_CODEC_H265;

      control->initial_virtual_buffer_ms = check.initial_virtual_buffer_ms;
      control->consecutive_b_frames = check.consecutive_b_frames;
      control->temporal_layer_count = check.temporal_layer_count;

      /* 应用给的那一段逐项记进记录（记录里只有这一段，见 panvk_video_cmd.h 的
       * struct panvk_video_enc_rc_params）。 */
      control->rc.average_bitrate = check.average_bitrate;
      control->rc.peak_bitrate = check.peak_bitrate;
      control->rc.gop_length = check.gop_frames;
      control->rc.idr_period = check.idr_period;
      control->rc.layer_count = check.layer_count;
      control->rc.frame_rate_num = check.frame_rate_num;
      control->rc.frame_rate_den = check.frame_rate_den;
      control->rc.virtual_buffer_ms = check.virtual_buffer_ms;
      control->rc.use_min_qp = check.use_min_qp;
      control->rc.use_max_qp = check.use_max_qp;
      control->rc.min_qp_i = check.min_qp_i;
      control->rc.min_qp_p = check.min_qp_p;
      control->rc.max_qp_i = check.max_qp_i;
      control->rc.max_qp_p = check.max_qp_p;
      control->rc.mode = PANVK_VIDEO_ENC_RC_DEFAULT;

      if (!enc_rc_mode_convert(check.mode, &control->rc.mode)) {
         control->rc_rejected = true;
         control->rc_reject_code = VENC_RC_REJ_MODE;
         control->rc_reject_value = check.mode;
         snprintf(control->rc_reject_field, sizeof(control->rc_reject_field),
                  "rateControlMode");
         if (panvk_video_cmd_reason_once(cmd,
                                         PANVK_VIDEO_CMD_REASON_CONTROL_RC_MODE))
            mesa_logw("panvk: video command buffer %p: vkCmdControlVideoCodingKHR "
                      "is recorded as unqualified (object=control record "
                      "field=rateControlMode value=0x%08x); the mode is not one of "
                      "the four the driver records, the record does not change the "
                      "session's rate control state",
                      (const void *)cmd, check.mode);
         return;
      }

      /* 录制时按换算核一遍（见文件头：宽高按能力的最小编码尺寸）。 */
      panvk_video_enc_caps_get(codec, &caps);
      err.Code = VENC_RC_OK;
      err.Field = NULL;
      err.Value = 0;
      memset(&cfg, 0, sizeof(cfg));

      if (panvk_video_enc_rc_cfg(panvk_video_cmd_control_rc(control),
                                 caps.min_coded_extent.width,
                                 caps.min_coded_extent.height, &cfg,
                                 &err) == PANVK_VIDEO_ENC_RC_CFG_REJECTED) {
         control->rc_rejected = true;
         control->rc_reject_code = err.Code;
         control->rc_reject_value = err.Value;
         snprintf(control->rc_reject_field, sizeof(control->rc_reject_field), "%s",
                  err.Field != NULL ? err.Field : "config");
         if (panvk_video_cmd_reason_once(
                cmd, PANVK_VIDEO_CMD_REASON_CONTROL_RC_REJECTED))
            mesa_logw("panvk: video command buffer %p: vkCmdControlVideoCodingKHR "
                      "is recorded as unqualified (object=control record "
                      "field=%s value=%" PRIu64 " code=%u (%s)); the rate control "
                      "parameters are refused, the record does not change the "
                      "session's rate control state",
                      (const void *)cmd, control->rc_reject_field,
                      control->rc_reject_value, control->rc_reject_code,
                      venc_rc_reason_name(control->rc_reject_code));
         return;
      }

      /* 受理的这一份成为本命令缓冲的期望值（其后的 BEGIN_CODING 与它比）。 */
      cmd->rc_expect.known = true;
      cmd->rc_expect.value = check;
   }
}

/* ------------------------------------------------------------------ */
/* BEGIN_CODING 的码率核对                                             */
/* ------------------------------------------------------------------ */

void
panvk_video_enc_cmd_begin_coding(
   struct panvk_video_cmd_buffer *cmd,
   const VkVideoBeginCodingInfoKHR *pBeginCodingInfo,
   struct panvk_video_cmd_begin_coding *begin)
{
   const VkVideoEncodeRateControlInfoKHR *info = vk_find_struct_const(
      pBeginCodingInfo->pNext, VIDEO_ENCODE_RATE_CONTROL_INFO_KHR);

   enc_rc_check_fill(info, &begin->rc);

   /* 规范：pNext 上没有 VkVideoEncodeRateControlInfoKHR 时，隐含一个空结构，表示当前
    * 的码率模式为 DEFAULT（videocoding.adoc 的 vkCmdBeginVideoCodingKHR 一节）。驱动
    * 有意不核对这个隐含的 DEFAULT：FFmpeg 对每个 force_idr 帧都不带这条结构
    * （vulkan_encode.c 第 285 行），照 DEFAULT 比较会为每个 IDR 写一行假的"码率不一致"，
    * 还把期望清成零、让下一帧再报一次。因此不带时既不比较，也不改本命令缓冲记下的
    * 期望。 */
   if (!begin->rc.present)
      return;

   /* 只作核对、不改状态。首次 BEGIN 只记不比：会话的码率状态可能
    * 由前一条命令缓冲配置过，录制线程没有它的副本。 */
   if (cmd->rc_expect.known &&
       !enc_rc_check_equal(&begin->rc, &cmd->rc_expect.value)) {
      if (panvk_video_cmd_reason_once(cmd,
                                      PANVK_VIDEO_CMD_REASON_BEGIN_RC_MISMATCH))
         mesa_logw("panvk: video command buffer %p: vkCmdBeginVideoCodingKHR states "
                   "rate control mode 0x%x with %u layer(s) (%" PRIu64 " bit/s) "
                   "while this command buffer last recorded mode 0x%x with %u "
                   "layer(s) (%" PRIu64 " bit/s) (object=begin coding record "
                   "field=rateControlMode value=0x%x); the driver does not change "
                   "the session's rate control state",
                   (const void *)cmd, begin->rc.mode, begin->rc.layer_count,
                   begin->rc.average_bitrate, cmd->rc_expect.value.mode,
                   cmd->rc_expect.value.layer_count,
                   cmd->rc_expect.value.average_bitrate, begin->rc.mode);
   }

   cmd->rc_expect.known = true;
   cmd->rc_expect.value = begin->rc;
}

/* ------------------------------------------------------------------ */
/* vkCmdEncodeVideoKHR                                                 */
/* ------------------------------------------------------------------ */

/* 把字段与取值写在人读原因之前：why 是定长数组，装不下时截掉的是后面的散文，字段与
 * 取值一定留在开头。执行一侧只把 why 写进查询的错误行，这两项因此必须留在 why
 * 里，不能只在录制时的那一行日志里有。末尾装不下时留省略号，不写半截句子。 */
static void
encode_why_format(char *why, size_t cap, const char *field, int64_t value,
                  const char *reason)
{
   int written;

   written = snprintf(why, cap, "field=%s value=%" PRId64 "; %s", field, value,
                      reason);
   if (written < 0) {
      why[0] = '\0';
      return;
   }
   if ((size_t)written >= cap) {
      /* 被截断：snprintf 已写满缓冲区并以 0 结尾，把尾巴换成省略号。 */
      memcpy(why + cap - 4u, "...", 3u);
      why[cap - 1u] = '\0';
   }
}

bool
panvk_video_enc_cmd_slots_check(VkVideoSessionKHR session,
                                const VkVideoEncodeInfoKHR *pEncodeInfo,
                                char *why, size_t why_size)
{
   VK_FROM_HANDLE(vk_video_session, vs, session);
   uint32_t max_dpb_slots;
   uint32_t i;

   if (vs == NULL) {
      snprintf(why, why_size,
               "videoSession value=0; no video session is bound, so the DPB "
               "slot range of this frame is unknown");
      return false;
   }
   max_dpb_slots = vs->max_dpb_slots;

   /* setup 槽的有无（VUID-vkCmdEncodeVideoKHR-pEncodeInfo-08377）与图像资源
    * （VUID-VkVideoEncodeInfoKHR-pSetupReferenceSlot-08240）：判据在
    * panvk_video_enc_rules.h，执行一侧再核一次用的是同一个函数。 */
   if (!panvk_video_enc_setup_slot_check(
          max_dpb_slots, pEncodeInfo->pSetupReferenceSlot != NULL,
          pEncodeInfo->pSetupReferenceSlot != NULL &&
             pEncodeInfo->pSetupReferenceSlot->pPictureResource != NULL,
          why, why_size))
      return false;

   if (pEncodeInfo->pSetupReferenceSlot != NULL &&
       !panvk_video_cmd_slot_in_range(
          pEncodeInfo->pSetupReferenceSlot->slotIndex, max_dpb_slots)) {
      snprintf(why, why_size,
               "pSetupReferenceSlot->slotIndex value=%d; the slot is outside "
               "[0, %u), the session's maxDpbSlots",
               (int)pEncodeInfo->pSetupReferenceSlot->slotIndex,
               (unsigned)max_dpb_slots);
      return false;
   }
   if (pEncodeInfo->pReferenceSlots == NULL)
      return true;
   for (i = 0; i < pEncodeInfo->referenceSlotCount; i++) {
      const int32_t slot = pEncodeInfo->pReferenceSlots[i].slotIndex;

      if (!panvk_video_cmd_slot_in_range(slot, max_dpb_slots)) {
         snprintf(why, why_size,
                  "pReferenceSlots[%u].slotIndex value=%d; the slot is outside "
                  "[0, %u), the session's maxDpbSlots",
                  (unsigned)i, (int)slot, (unsigned)max_dpb_slots);
         return false;
      }
   }
   return true;
}

/* 一条编码记录的拒绝：标不合格、写原因行（同一原因只写第一次）。 */
static void
encode_reject(struct panvk_video_cmd_buffer *cmd, uint32_t record_index,
              struct panvk_video_cmd_encode *encode,
              enum panvk_video_cmd_reason reason, const char *field,
              int64_t value, const char *why)
{
   encode->unqualified = true;
   encode_why_format(encode->why, sizeof(encode->why), field, value, why);
   cmd->diag.unqualified++;

   if (panvk_video_cmd_reason_once(cmd, reason))
      mesa_logw("panvk: video command buffer %p: vkCmdEncodeVideoKHR is recorded as "
                "unqualified (object=encode record %u field=%s value=%" PRId64
                "); %s",
                (const void *)cmd, record_index, field, value, why);
}

/* 不合格但没有具体拒绝项时（编码范围、没有换算、换算拒绝）：原因行由调用方给。 */
static void
encode_unqualified(struct panvk_video_cmd_buffer *cmd, uint32_t record_index,
                   struct panvk_video_cmd_encode *encode,
                   enum panvk_video_cmd_reason reason, const char *field)
{
   encode->unqualified = true;
   cmd->diag.unqualified++;

   if (panvk_video_cmd_reason_once(cmd, reason))
      mesa_logw("panvk: video command buffer %p: vkCmdEncodeVideoKHR is recorded as "
                "unqualified (object=encode record %u field=%s); %s",
                (const void *)cmd, record_index, field,
                encode->why[0] != '\0' ? encode->why : "see the reason above");
}

/* 一个参考槽的参考信息：pNext 上的 VkVideoEncodeH26xDpbSlotInfoKHR 指向的
 * StdVideoEncodeH26xReferenceInfo 按值取下来（录制返回之后不再有效）。 */
static void
encode_slot_ref_info(struct panvk_video_cmd_enc_slot *dst,
                     const VkVideoReferenceSlotInfoKHR *src, uint32_t codec)
{
   if (codec == (uint32_t)PANVK_VIDEO_ENC_CODEC_H264) {
      const VkVideoEncodeH264DpbSlotInfoKHR *dpb = vk_find_struct_const(
         src->pNext, VIDEO_ENCODE_H264_DPB_SLOT_INFO_KHR);

      if (dpb != NULL && dpb->pStdReferenceInfo != NULL) {
         dst->has_ref_info = true;
         dst->ref_info.h264 = *dpb->pStdReferenceInfo;
      }
   } else if (codec == (uint32_t)PANVK_VIDEO_ENC_CODEC_H265) {
      const VkVideoEncodeH265DpbSlotInfoKHR *dpb = vk_find_struct_const(
         src->pNext, VIDEO_ENCODE_H265_DPB_SLOT_INFO_KHR);

      if (dpb != NULL && dpb->pStdReferenceInfo != NULL) {
         dst->has_ref_info = true;
         dst->ref_info.h265 = *dpb->pStdReferenceInfo;
      }
   }
}

VKAPI_ATTR void VKAPI_CALL
panvk_video_CmdEncodeVideoKHR(VkCommandBuffer commandBuffer,
                              const VkVideoEncodeInfoKHR *pEncodeInfo)
{
   if (!panvk_video_cmd_is_video(commandBuffer)) {
      /* 规范要求录制这条命令的命令缓冲来自视频族的池。不是视频的一份时（应用违反
       * 规则）不按视频结构取字段，写一行、不记录；同一原因在进程里只写第一次。 */
      static uint32_t count;

      if (p_atomic_inc_return(&count) == 1)
         mesa_loge("panvk: vkCmdEncodeVideoKHR called with a command buffer that is "
                   "not a video command buffer (%p): the command is ignored",
                   (const void *)commandBuffer);
      return;
   }

   struct panvk_video_cmd_buffer *cmd =
      panvk_video_cmd_buffer_from_handle(commandBuffer);

   struct panvk_video_cmd_record *record = panvk_video_cmd_record_new(
      cmd, PANVK_VIDEO_CMD_ENCODE, sizeof(struct panvk_video_cmd_encode));
   if (record == NULL)
      return;

   struct panvk_video_cmd_encode *encode =
      panvk_video_cmd_record_payload(record);
   const uint32_t record_index = cmd->records.count - 1;

   const VkVideoEncodeH264PictureInfoKHR *picture_h264 =
      vk_find_struct_const(pEncodeInfo->pNext,
                           VIDEO_ENCODE_H264_PICTURE_INFO_KHR);
   const VkVideoEncodeH265PictureInfoKHR *picture_h265 =
      vk_find_struct_const(pEncodeInfo->pNext,
                           VIDEO_ENCODE_H265_PICTURE_INFO_KHR);
   const uint32_t entry_count =
      picture_h264 != NULL ? picture_h264->naluSliceEntryCount
      : picture_h265 != NULL ? picture_h265->naluSliceSegmentEntryCount
                             : 0u;
   const StdVideoEncodeH264SliceHeader *slice_h264 = NULL;
   const StdVideoEncodeH265SliceSegmentHeader *slice_h265 = NULL;
   const StdVideoEncodeH264PictureInfo *std_h264 = NULL;
   const StdVideoEncodeH265PictureInfo *std_h265 = NULL;
   const uint32_t codec =
      picture_h264 != NULL ? (uint32_t)PANVK_VIDEO_ENC_CODEC_H264
      : picture_h265 != NULL ? (uint32_t)PANVK_VIDEO_ENC_CODEC_H265
                             : (uint32_t)PANVK_VIDEO_ENC_CODEC_COUNT;

   encode->codec = codec;

   /* 公共字段：全部取字段，不保留应用的指针。 */
   encode->flags = pEncodeInfo->flags;
   panvk_video_cmd_picture_copy(&encode->src, &pEncodeInfo->srcPictureResource);
   encode->dst_buffer = pEncodeInfo->dstBuffer;
   encode->dst_offset = pEncodeInfo->dstBufferOffset;
   encode->dst_range = pEncodeInfo->dstBufferRange;
   encode->preceding_bytes = pEncodeInfo->precedingExternallyEncodedBytes;

   if (pEncodeInfo->pSetupReferenceSlot != NULL) {
      encode->has_setup = true;
      panvk_video_cmd_slot_copy(&encode->setup.slot,
                                pEncodeInfo->pSetupReferenceSlot);
      encode_slot_ref_info(&encode->setup, pEncodeInfo->pSetupReferenceSlot,
                           codec);
   }

   /* 参考槽至多 1 个：多于 1 个时只取第一个，记录标不合格（下面判）。 */
   if (pEncodeInfo->referenceSlotCount != 0u &&
       pEncodeInfo->pReferenceSlots != NULL) {
      encode->ref_count = 1;
      panvk_video_cmd_slot_copy(&encode->refs[0].slot,
                                &pEncodeInfo->pReferenceSlots[0]);
      encode_slot_ref_info(&encode->refs[0], &pEncodeInfo->pReferenceSlots[0],
                           codec);
   }

   /* 查询：pNext 上的内联查询优先；没有时取录制时最内层的活动查询（规范不让两者
    * 同时生效，两者都有时按内联查询记）。一条编码命令只发出一个操作，内联查询因此
    * 只有一个（与解码的同一条规则）：个数不是 1 时按 1 记，写一行原因。 */
   encode->query = panvk_video_cmd_query_from_pnext(pEncodeInfo->pNext);
   if (!encode->query.present && cmd->active_queries.count != 0u) {
      const uint32_t last = cmd->active_queries.count - 1u;

      encode->query.present = true;
      encode->query.pool = cmd->active_queries.entries[last].pool;
      encode->query.first = cmd->active_queries.entries[last].query;
      encode->query.count = 1;
   } else if (encode->query.present) {
      if (encode->query.count == 0u) {
         encode->query.present = false;
      } else {
         static uint32_t count_mismatch;

         if (encode->query.count != 1u &&
             p_atomic_inc_return(&count_mismatch) == 1)
            mesa_logw("panvk: video command buffer %p: the inline query of "
                      "vkCmdEncodeVideoKHR asks %u queries for one encode "
                      "operation; only query %u is written",
                      (const void *)cmd, encode->query.count,
                      encode->query.first);
         encode->query.count = 1;
      }
   }

   /* 格式结构：两种格式的结构至多一个（规范要求它与会话的编码操作一致）。 */
   if (picture_h264 != NULL && picture_h265 != NULL) {
      encode_reject(cmd, record_index, encode,
                    PANVK_VIDEO_CMD_REASON_ENCODE_NO_PICTURE_INFO, "pNext", 0,
                    "pNext carries both H.264 and H.265 picture info structures");
      return;
   }
   if (codec == (uint32_t)PANVK_VIDEO_ENC_CODEC_COUNT) {
      encode_reject(cmd, record_index, encode,
                    PANVK_VIDEO_CMD_REASON_ENCODE_NO_PICTURE_INFO, "pNext", 0,
                    "pNext carries no H.264 or H.265 picture info structure");
      return;
   }
   if (picture_h264 != NULL) {
      std_h264 = picture_h264->pStdPictureInfo;
      if (std_h264 == NULL) {
         encode_reject(cmd, record_index, encode,
                       PANVK_VIDEO_CMD_REASON_ENCODE_NO_PICTURE_INFO,
                       "pStdPictureInfo", 0,
                       "the picture info has no StdVideoEncodeH264PictureInfo");
         return;
      }
      /* 本帧用的参数集编号：H.264 没有 VPS，vps_id 保持 0。 */
      encode->sps_id = std_h264->seq_parameter_set_id;
      encode->pps_id = std_h264->pic_parameter_set_id;
   } else {
      std_h265 = picture_h265->pStdPictureInfo;
      if (std_h265 == NULL) {
         encode_reject(cmd, record_index, encode,
                       PANVK_VIDEO_CMD_REASON_ENCODE_NO_PICTURE_INFO,
                       "pStdPictureInfo", 0,
                       "the picture info has no StdVideoEncodeH265PictureInfo");
         return;
      }
      /* StdVideoEncodeH265PictureInfo 的两个编号是 SPS 里的 VPS 编号与 PPS 里的两个
       * 编号（标准头的命名）。 */
      encode->vps_id = std_h265->sps_video_parameter_set_id;
      encode->sps_id = std_h265->pps_seq_parameter_set_id;
      encode->pps_id = std_h265->pps_pic_parameter_set_id;
   }

   /* 1. 片数不是 1（一帧一片：能力报 maxSliceCount 与 maxSliceSegmentCount 都是 1）。 */
   if (entry_count != 1u) {
      encode_reject(cmd, record_index, encode,
                    PANVK_VIDEO_CMD_REASON_ENCODE_SLICE_COUNT,
                    picture_h264 != NULL ? "naluSliceEntryCount"
                                         : "naluSliceSegmentEntryCount",
                    entry_count, "one encode operation carries exactly one slice");
      return;
   }
   if (picture_h264 != NULL) {
      if (picture_h264->pNaluSliceEntries == NULL ||
          picture_h264->pNaluSliceEntries[0].pStdSliceHeader == NULL) {
         encode_reject(cmd, record_index, encode,
                       PANVK_VIDEO_CMD_REASON_ENCODE_SLICE_COUNT,
                       "pStdSliceHeader", 0,
                       "the single slice entry carries no "
                       "StdVideoEncodeH264SliceHeader");
         return;
      }
      slice_h264 = picture_h264->pNaluSliceEntries[0].pStdSliceHeader;
      encode->constant_qp = picture_h264->pNaluSliceEntries[0].constantQp;
   } else {
      if (picture_h265->pNaluSliceSegmentEntries == NULL ||
          picture_h265->pNaluSliceSegmentEntries[0].pStdSliceSegmentHeader ==
             NULL) {
         encode_reject(cmd, record_index, encode,
                       PANVK_VIDEO_CMD_REASON_ENCODE_SLICE_COUNT,
                       "pStdSliceSegmentHeader", 0,
                       "the single slice segment entry carries no "
                       "StdVideoEncodeH265SliceSegmentHeader");
         return;
      }
      slice_h265 =
         picture_h265->pNaluSliceSegmentEntries[0].pStdSliceSegmentHeader;
      encode->constant_qp =
         picture_h265->pNaluSliceSegmentEntries[0].constantQp;
   }

   /* 2. generatePrefixNalu 为真：库只写片的 NAL，前缀 NAL 不写。H.265 的
    * VkVideoEncodeH265PictureInfoKHR 没有这一项，不判。 */
   if (picture_h264 != NULL && picture_h264->generatePrefixNalu != VK_FALSE) {
      encode_reject(cmd, record_index, encode,
                    PANVK_VIDEO_CMD_REASON_ENCODE_PREFIX_NALU,
                    "generatePrefixNalu", 1,
                    "the encoder library writes no prefix NAL unit");
      return;
   }

   /* 3. B 片与 4. 非 IDR 的 I 帧：本实现只编 IDR 与 P。 */
   if (picture_h264 != NULL) {
      if (std_h264->primary_pic_type == STD_VIDEO_H264_PICTURE_TYPE_B) {
         encode_reject(cmd, record_index, encode,
                       PANVK_VIDEO_CMD_REASON_ENCODE_B_SLICE,
                       "primary_pic_type", (int64_t)std_h264->primary_pic_type,
                       "B pictures are not encoded by this driver");
         return;
      }
      if (std_h264->primary_pic_type == STD_VIDEO_H264_PICTURE_TYPE_I) {
         encode_reject(cmd, record_index, encode,
                       PANVK_VIDEO_CMD_REASON_ENCODE_I_FRAME,
                       "primary_pic_type", (int64_t)std_h264->primary_pic_type,
                       "an I picture that is not an IDR picture is not encoded by "
                       "this driver");
         return;
      }
      if (std_h264->primary_pic_type != STD_VIDEO_H264_PICTURE_TYPE_IDR &&
          std_h264->primary_pic_type != STD_VIDEO_H264_PICTURE_TYPE_P) {
         encode_reject(cmd, record_index, encode,
                       PANVK_VIDEO_CMD_REASON_ENCODE_PIC_TYPE,
                       "primary_pic_type", (int64_t)std_h264->primary_pic_type,
                       "the picture type is not IDR or P");
         return;
      }
   } else {
      if (std_h265->pic_type == STD_VIDEO_H265_PICTURE_TYPE_B) {
         encode_reject(cmd, record_index, encode,
                       PANVK_VIDEO_CMD_REASON_ENCODE_B_SLICE, "pic_type",
                       (int64_t)std_h265->pic_type,
                       "B pictures are not encoded by this driver");
         return;
      }
      if (std_h265->pic_type == STD_VIDEO_H265_PICTURE_TYPE_I) {
         encode_reject(cmd, record_index, encode,
                       PANVK_VIDEO_CMD_REASON_ENCODE_I_FRAME, "pic_type",
                       (int64_t)std_h265->pic_type,
                       "an I picture that is not an IDR picture is not encoded by "
                       "this driver");
         return;
      }
      if (std_h265->pic_type != STD_VIDEO_H265_PICTURE_TYPE_IDR &&
          std_h265->pic_type != STD_VIDEO_H265_PICTURE_TYPE_P) {
         encode_reject(cmd, record_index, encode,
                       PANVK_VIDEO_CMD_REASON_ENCODE_PIC_TYPE, "pic_type",
                       (int64_t)std_h265->pic_type,
                       "the picture type is not IDR or P");
         return;
      }
   }

   /* 5. 参考多于 1（或个数非 0 而数组为空）：本实现只编一个参考（能力报
    * maxActiveReferencePictures 1）。 */
   if (pEncodeInfo->referenceSlotCount != 0u &&
       pEncodeInfo->pReferenceSlots == NULL) {
      encode_reject(cmd, record_index, encode,
                    PANVK_VIDEO_CMD_REASON_ENCODE_REFS, "pReferenceSlots", 0,
                    "pReferenceSlots is NULL while referenceSlotCount is not 0");
      return;
   }
   if (pEncodeInfo->referenceSlotCount > 1u) {
      encode_reject(cmd, record_index, encode,
                    PANVK_VIDEO_CMD_REASON_ENCODE_REFS, "referenceSlotCount",
                    pEncodeInfo->referenceSlotCount,
                    "one encode operation takes at most one reference picture");
      return;
   }

   /* 6. flags 非 0：VkVideoEncodeFlagsKHR 目前没有任何位，非 0 的取值无法照办。 */
   if (pEncodeInfo->flags != 0u) {
      encode_reject(cmd, record_index, encode,
                    PANVK_VIDEO_CMD_REASON_ENCODE_FLAGS, "flags",
                    (int64_t)pEncodeInfo->flags,
                    "VkVideoEncodeFlagsKHR defines no bits");
      return;
   }

   /* 7. codedOffset 不是 codedOffsetGranularity 的倍数（vkCmdEncodeVideoKHR 的
    * VUID-08208、08214、08218，输入、setup 与参考各判一次）。编码一侧的
    * codedOffsetGranularity 按 encode.adoc 的定义是 (0, 0)（"Unless otherwise
    * defined, the value of the x and y members of codedOffsetGranularity are 0"，H.264
    * 与 H.265 编码都没有另行定义），0 的整数倍只有 0：三处的 codedOffset 都必须是
    * (0, 0)。编码核也只能从平面起点读写（执行一侧同样核这一条）。 */
   {
      const VkExtent2D granularity = {0u, 0u};

      {
         const VkOffset2D *offsets[3];
         const char *fields[3] = {
            "srcPictureResource.codedOffset",
            "pSetupReferenceSlot->pPictureResource->codedOffset",
            "pReferenceSlots[0].pPictureResource->codedOffset",
         };
         const VkOffset2D src_offset = encode->src.coded_offset;
         const VkOffset2D setup_offset =
            encode->has_setup ? encode->setup.slot.picture.coded_offset
                              : (VkOffset2D){ 0, 0 };
         const VkOffset2D ref_offset =
            encode->ref_count != 0u ? encode->refs[0].slot.picture.coded_offset
                                    : (VkOffset2D){ 0, 0 };
         const bool setup_checked = encode->has_setup;
         const bool ref_checked = encode->ref_count != 0u;
         uint32_t i;

         offsets[0] = &src_offset;
         offsets[1] = &setup_offset;
         offsets[2] = &ref_offset;

         for (i = 0; i < 3u; i++) {
            if (i == 1u && !setup_checked)
               continue;
            if (i == 2u && !ref_checked)
               continue;
            if (offsets[i]->x != 0 || offsets[i]->y != 0) {
               char why[160];

               /* 字段路径由 encode_reject 的注记给出（why 以 field=… value=… 开头），
                * 原因里不再重复，字数留给坐标与粒度。value 记 x，y 在原因里。 */
               snprintf(why, sizeof(why),
                        "offset (%d, %d) is not a multiple of the encode "
                        "codedOffsetGranularity %ux%u, so it must be (0, 0)",
                        offsets[i]->x, offsets[i]->y, granularity.width,
                        granularity.height);
               encode_reject(cmd, record_index, encode,
                             PANVK_VIDEO_CMD_REASON_ENCODE_CODED_OFFSET, fields[i],
                             (int64_t)offsets[i]->x, why);
               return;
            }
         }
      }
   }

   /* 覆盖位：参数集的位按 BEGIN_CODING 绑定的参数对象在本帧的三个编号上查（那份
    * "改过"位图在参数对象的私有结构里，经 panvk_video_enc_params_override_bits 取），
    * 片头比较的位由两个纯函数按硬件写的取值置。录制时查完，执行一侧不再看参数对象。
    */
   {
      VK_FROM_HANDLE(vk_video_session_parameters, enc_params,
                     cmd->coding.parameters);
      const uint32_t ps_bits = panvk_video_enc_params_override_bits(
         enc_params, codec, encode->vps_id, encode->sps_id, encode->pps_id);

      if (picture_h264 != NULL) {
         encode->override_bits = panvk_video_enc_cmd_override_bits_h264(
            ps_bits, std_h264, slice_h264);
      } else {
         encode->override_bits = panvk_video_enc_cmd_override_bits_h265(
            ps_bits, std_h265, slice_h265);
      }
   }

   /* 换算：必须在录制时做完。不在编码范围或没有换算函数时记
    * 一条不合格的记录，执行一侧只写 ERROR。 */
   if (!cmd->coding.active) {
      snprintf(encode->why, sizeof(encode->why),
               "encode outside a video coding scope");
      encode_unqualified(cmd, record_index, encode,
                         PANVK_VIDEO_CMD_REASON_ENCODE_NO_SCOPE, "codingScope");
      return;
   }

   {
      panvk_video_enc_translate_fn translate =
         panvk_video_enc_cmd_translate(codec);

      if (translate == NULL) {
         snprintf(encode->why, sizeof(encode->why),
                  "no encode translate is installed for codec %u", codec);
         encode_unqualified(cmd, record_index, encode,
                            PANVK_VIDEO_CMD_REASON_ENCODE_NO_TRANSLATE,
                            "enc_translate");
         return;
      }

      if (!translate(cmd, cmd->coding.session, cmd->coding.parameters, codec,
                     pEncodeInfo, &encode->translated, encode->why,
                     sizeof(encode->why))) {
         encode_unqualified(cmd, record_index, encode,
                            PANVK_VIDEO_CMD_REASON_ENCODE_TRANSLATE,
                            "translate");
      }
   }
}
