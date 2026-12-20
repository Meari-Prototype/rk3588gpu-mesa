/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-DEC、VID-VKV-ENC

/*
 * panvk_video_rules.h --
 *     Vulkan 视频解码的判定规则，全部是静态内联纯函数：事实的文本化、专利开关
 *    与编码格式的报告计划、profile 的受理（先过运行时对 profile 组合的约束，
 *    再判本硬件）、每种 profile 的能力数值与视频格式。
 *
 *    能力的门槛判定不在这里重写：节点映射、0xE08 的门槛与 profile 计划在公共层
 *    VideoCaps.h，经 C 外壳 vcore_c.h 调用（vcore_c_build_profile_plan、
 *    vcore_c_codec_limits、vcore_c_decoder_size_supported）。本头只加 Vulkan
 *    与公共层之间的三件事：
 *      1. 报不报还要看就绪位与 RK_VK_VIDEO：计划行 reported 为真、就绪位置位、
 *         RK_VK_VIDEO 不为 0 三者同时成立才报；
 *      2. 规范对 profile 组合的约束取运行时的 vk_video_is_profile_supported；
 *      3. 本硬件收哪些 profile、每种 profile 的数值与视频格式（依据写在每个
 *         函数的注释里）。
 *
 *    只依赖 Vulkan 头、vcore_c.h 与本模块的 panvk_video.h（事实形状），C 与 C++
 *    都能包含（单测按 C 包含）。
 */

#ifndef PANVK_VIDEO_RULES_H
#define PANVK_VIDEO_RULES_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vulkan/vulkan.h"

#include "panvk_video.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 规范对 profile 组合的约束（实现与 C 外壳同值的地方在运行时 vk_video.c；
 * 本头按原型声明，避免把运行时的整份头带进来）。调用方必须先保证 pNext 里有
 * 对应编码的 profile 结构：运行时按 vk_find_struct_const 直取，不做空指针检查。 */
VkResult
vk_video_is_profile_supported(const VkVideoProfileInfoKHR *video_profile);

/* ---- 适配器键的四个开关 ------------------------------------------------------ */

enum panvk_video_switch_idx {
   PANVK_VIDEO_SWITCH_DEC_H264 = 0,
   PANVK_VIDEO_SWITCH_DEC_HEVC = 1,
   PANVK_VIDEO_SWITCH_ENC_H264 = 2,
   PANVK_VIDEO_SWITCH_ENC_HEVC = 3,
};

/* 一次开关读数的种类：取值与公共层 VideoCaps.h 的 SwitchKind 逐项相同（事实
 * 的读取端按同一组分法归类）。 */
enum panvk_video_switch_kind {
   PANVK_VIDEO_SWITCH_ON = 0,
   PANVK_VIDEO_SWITCH_OFF_VALUE = 1,
   PANVK_VIDEO_SWITCH_MISSING = 2,
   PANVK_VIDEO_SWITCH_WRONG_TYPE = 3,
   PANVK_VIDEO_SWITCH_NO_CALLBACK = 4,
   PANVK_VIDEO_SWITCH_CALL_FAILED = 5,
   PANVK_VIDEO_SWITCH_NOT_READY = 6,
   PANVK_VIDEO_SWITCH_BAD_STATUS = 7,
};

/* 开关在适配器键里的值名（窄字符，日志与文档用；与公共层 SwitchName 对解码两个
 * 开关的原文相同）。 */
static inline const char *
panvk_video_switch_name(unsigned idx)
{
   switch (idx) {
   case PANVK_VIDEO_SWITCH_DEC_H264: return "VideoDecodeH264";
   case PANVK_VIDEO_SWITCH_DEC_HEVC: return "VideoDecodeHevc";
   case PANVK_VIDEO_SWITCH_ENC_H264: return "VideoEncodeH264";
   case PANVK_VIDEO_SWITCH_ENC_HEVC: return "VideoEncodeHevc";
   default:                          return "(unknown)";
   }
}

/* 开关读数的短词（与公共层 SwitchKindText 同值）。 */
static inline const char *
panvk_video_switch_kind_text(uint32_t kind)
{
   switch (kind) {
   case PANVK_VIDEO_SWITCH_ON:          return "on";
   case PANVK_VIDEO_SWITCH_OFF_VALUE:   return "off-value";
   case PANVK_VIDEO_SWITCH_MISSING:     return "missing";
   case PANVK_VIDEO_SWITCH_WRONG_TYPE:  return "wrong-type";
   case PANVK_VIDEO_SWITCH_NO_CALLBACK: return "no-callback";
   case PANVK_VIDEO_SWITCH_CALL_FAILED: return "call-failed";
   case PANVK_VIDEO_SWITCH_NOT_READY:   return "not-ready";
   default:                             return "bad-status";
   }
}

/* RK_VK_VIDEO 的判定：不设与其它取值都不影响（开），只有恰为 "0" 关闭全部视频
 * 能力。known 为 0 表示取值不被认出（调用方写一行原因；判定仍按开）。 */
static inline int
panvk_video_env_switch_from_text(const char *text, int *known)
{
   if (text == NULL) {
      *known = 1;
      return 1;
   }
   if (strcmp(text, "0") == 0) {
      *known = 1;
      return 0;
   }
   if (strcmp(text, "1") == 0) {
      *known = 1;
      return 1;
   }
   *known = 0;
   return 1;
}

/* ---- 事实的文本 -------------------------------------------------------------- */

/* 视频单元名（与公共层 VideoCaps.h 的 VIDEO_NODE_NAMES 相同；单元 6 没有名字）。 */
static inline const char *
panvk_video_unit_name(unsigned unit)
{
   switch (unit) {
   case VCORE_C_UNIT_VDPU381: return "VDPU381";
   case VCORE_C_UNIT_VDPU981: return "VDPU981";
   case VCORE_C_UNIT_VEPU580: return "VEPU580";
   case VCORE_C_UNIT_VDPU121: return "VDPU121";
   case VCORE_C_UNIT_RKJPEGD: return "RKJPEGD";
   case VCORE_C_UNIT_RGA3:    return "RGA3";
   default:                   return NULL;
   }
}

/* 节点映射一段，拼法与公共层 VideoNodeMapText 相同（不写没有名字的单元 6）：
 * "node-map VDPU381=<n> … queried=<k> stop-nt=0x<8 位十六进制>"；没有发过查询时
 * 写 "node-map not-read (<原因>)"。返回 snprintf 的结果；cap 为 0 时不写。 */
static inline int
panvk_video_node_map_text(char *buf, size_t cap,
                          const struct panvk_video_facts *facts)
{
   if (!facts->nodes_read)
      return snprintf(buf, cap, "node-map not-read (%s)",
                      facts->fail_why[0] ? facts->fail_why : "unknown");

   int n = snprintf(buf, cap, "node-map");
   for (unsigned unit = 1; unit <= VCORE_C_UNIT_COUNT; unit++) {
      const char *name = panvk_video_unit_name(unit);
      if (name == NULL)
         continue;
      if (n < 0 || (size_t)n >= cap)
         return n;
      n += snprintf(buf + n, cap - (size_t)n, " %s=%u", name,
                    (unsigned)facts->node_ordinal[unit - 1]);
   }
   if (n >= 0 && (size_t)n < cap)
      n += snprintf(buf + n, cap - (size_t)n, " queried=%u stop-nt=0x%08x",
                    (unsigned)facts->nodes_queried,
                    (unsigned)facts->nodes_stop_nt);
   return n;
}

/* ---- 报不报：计划 + 就绪位 + RK_VK_VIDEO ------------------------------------ */

struct panvk_video_report_row {
   int         reported;
   const char *reason;   /* 报为 "reported"；不报写原因短词 */
};

struct panvk_video_report {
   uint32_t reported_count;
   struct panvk_video_report_row rows[PANVK_VIDEO_CODEC_COUNT];
};

/* 一个实现行的报告计划。公共层的计划按两开关、0xE08 与节点映射给出，
 * vcore_c_build_profile_plan 的判据是库就绪、输出就绪、节点可用、开关开。本函数
 * 再叠 Vulkan 的两位：就绪位（ready_mask）与 RK_VK_VIDEO（facts->env_on）。三者
 * 同时成立才报，原因按"环境关 → 库未就绪 → 公共层的原因"次序取。 */
static inline void
panvk_video_plan(const struct panvk_video_facts *facts, uint32_t ready_mask,
                 struct panvk_video_report *out)
{
   struct VcoreCVideoState state = {
      .ok = facts->e08_ok,
      .nt = facts->e08_nt,
      .status = facts->e08_status,
      .backfill = facts->e08_backfill,
      .size = facts->e08_size,
      .version = facts->e08_version,
      .nodes = facts->e08_nodes,
      .video_enable = facts->e08_video_enable,
      .running = facts->e08_running,
   };
   struct VcoreCNodeMap nodes;
   struct VcoreCProfilePlan plan;

   memcpy(nodes.ordinal, facts->node_ordinal, sizeof(nodes.ordinal));

   /* 解码两个开关：只有确认读到 DWORD（kind 为 ON 或 OFF_VALUE）才算"存在"；
    * 开与关的判定取公共层的 vcore_c_switch_on（存在且为 1 才开）。 */
   const struct panvk_video_switch_fact *h264 =
      &facts->sw[PANVK_VIDEO_SWITCH_DEC_H264];
   const struct panvk_video_switch_fact *hevc =
      &facts->sw[PANVK_VIDEO_SWITCH_DEC_HEVC];
   const int h264_present = h264->kind == PANVK_VIDEO_SWITCH_ON ||
                            h264->kind == PANVK_VIDEO_SWITCH_OFF_VALUE;
   const int hevc_present = hevc->kind == PANVK_VIDEO_SWITCH_ON ||
                            hevc->kind == PANVK_VIDEO_SWITCH_OFF_VALUE;
   const uint32_t h264_value = h264_present ? h264->value : 0u;
   const uint32_t hevc_value = hevc_present ? hevc->value : 0u;

   vcore_c_build_profile_plan(h264_present, h264_value, hevc_present, hevc_value,
                              &state, &nodes, &plan);

   memset(out, 0, sizeof(*out));
   for (unsigned i = 0; i < PANVK_VIDEO_CODEC_COUNT; i++) {
      const struct VcoreCProfileRow *row = &plan.rows[i];
      struct panvk_video_report_row *dec = &out->rows[i];
      const uint32_t ready = PANVK_VIDEO_CODEC_BIT(i);

      dec->reported = row->reported && (ready_mask & ready) && facts->env_on;
      if (!facts->env_on)
         dec->reason = "env-disabled";
      else if (!(ready_mask & ready))
         dec->reason = "lib-not-ready";
      else
         dec->reason = row->reason;
      if (dec->reported)
         out->reported_count++;
   }
}

/* ---- profile 的受理 ---------------------------------------------------------- */

static inline const void *
panvk_video_find_struct(const void *chain, VkStructureType s_type)
{
   const VkBaseInStructure *s = (const VkBaseInStructure *)chain;

   while (s != NULL) {
      if (s->sType == s_type)
         return s;
      s = s->pNext;
   }
   return NULL;
}

static inline VkResult
panvk_video_refuse(VkResult result, const char **reason, const char *why)
{
   if (reason != NULL)
      *reason = why;
   return result;
}

/* 本硬件收的 profile：
 *   · 视频处理一律 4:2:0、亮度与色度位深相同；
 *   · H.264 收 Constrained Baseline（STD_VIDEO_H264_PROFILE_IDC_BASELINE 在
 *     Vulkan 里就是 Constrained Baseline，见规范 h264_decode.adoc 的 profile 一节）、
 *     Main、High（8 位；High 另收 4:0:0），以及 High 10（4:2:0、10 位，见下面的
 *     组合检查）；pictureLayout 收逐行与交错行，不收交错分平面；FMO／ASO
 *     在码流解析时拒绝（vcodec_h264.h 的 VCODEC_H264_REJ_SLICE_GROUPS），不在
 *     profile 受理这一层；
 *   · H.265 收 Main、Main Still Picture、Main 10；
 *   · VP9 收 0、2；AV1 收 Main 的 8、10 位，filmGrainSupport 两值都收。
 * 判定次序：操作 → 运行时对组合的约束 → 编码专用参数 → 格式参数。格式参数的
 * 拒绝用 FORMAT_NOT_SUPPORTED，编码专用参数用 CODEC_NOT_SUPPORTED，H.264 的
 * 分平面用 PICTURE_LAYOUT_NOT_SUPPORTED（规范 videocoding.adoc 的三种错误说明）。
 * *out_codec 与 *reason 只在受理成功或失败之后写，可为 NULL。 */
static inline VkResult
panvk_video_profile_check(const VkVideoProfileInfoKHR *profile,
                          enum panvk_video_codec *out_codec,
                          const char **reason)
{
   const void *codec_info;
   uint32_t chroma, luma, chroma_depth;
   bool high_10 = false;
   VkResult result;

   if (out_codec != NULL)
      *out_codec = PANVK_VIDEO_CODEC_COUNT;

   switch (profile->videoCodecOperation) {
   case VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR:
      codec_info = panvk_video_find_struct(
         profile->pNext, VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PROFILE_INFO_KHR);
      break;
   case VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR:
      codec_info = panvk_video_find_struct(
         profile->pNext, VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_PROFILE_INFO_KHR);
      break;
   case VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR:
      codec_info = panvk_video_find_struct(
         profile->pNext, VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_PROFILE_INFO_KHR);
      break;
   case VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR:
      codec_info = panvk_video_find_struct(
         profile->pNext, VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_PROFILE_INFO_KHR);
      break;
   default:
      /* VK_VIDEO_CODEC_OPERATION_NONE_KHR 与四种编码操作都算操作不支持：本模块
       * 只实现解码。 */
      return panvk_video_refuse(
         VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR, reason, "operation");
   }
   if (codec_info == NULL)
      return panvk_video_refuse(
         VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR, reason, "codec");

   /* 规范对 profile 组合的约束（运行时已有）：放在硬件判定之前，格式与 profile
    * 自身不合规的输入按运行时给的错误码返回。 */
   result = vk_video_is_profile_supported(profile);
   if (result != VK_SUCCESS)
      return panvk_video_refuse(result, reason, "profile");

   chroma = (uint32_t)profile->chromaSubsampling;
   luma = (uint32_t)profile->lumaBitDepth;
   chroma_depth = (uint32_t)profile->chromaBitDepth;

   switch (profile->videoCodecOperation) {
   case VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR: {
      const VkVideoDecodeH264ProfileInfoKHR *h264 =
         (const VkVideoDecodeH264ProfileInfoKHR *)codec_info;
      const uint32_t layout = (uint32_t)h264->pictureLayout;
      if (layout != VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR &&
          layout !=
             VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_INTERLACED_INTERLEAVED_LINES_BIT_KHR)
         return panvk_video_refuse(
            VK_ERROR_VIDEO_PICTURE_LAYOUT_NOT_SUPPORTED_KHR, reason,
            "picture-layout");

      switch (h264->stdProfileIdc) {
      case STD_VIDEO_H264_PROFILE_IDC_BASELINE:
      case STD_VIDEO_H264_PROFILE_IDC_MAIN:
      case STD_VIDEO_H264_PROFILE_IDC_HIGH:
         break;
      case STD_VIDEO_H264_PROFILE_IDC_HIGH_10:
         /* High 10 只报 4:2:0 10 位这一种组合，其余（8 位、4:2:2、4:4:4、单色）都
          * 由下面的格式检查拒：置这个位，色度与位深两项按它再判一次。 */
         high_10 = true;
         break;
      default:
         return panvk_video_refuse(
            VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR, reason, "codec");
      }

      /* 色度：4:2:0 与单色（4:0:0）收，4:2:2 与 4:4:4 不收（解码单元的 H.264 输出
       * 只有 4:2:0、4:0:0 与 4:2:2 三种，本实现没接 4:2:2；TRM 表 5-4）。位深：8 位
       * 与 10 位都收，两个分量必须相同（High 10 是 4:2:0 10 位）；单色只在 8 位
       * （H.264 7.3.2.1.1 的 chroma_format_idc 为 0 只出现在 8 位的 profile 里）。 */
      if (chroma != VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR &&
          chroma != VK_VIDEO_CHROMA_SUBSAMPLING_MONOCHROME_BIT_KHR)
         return panvk_video_refuse(
            VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR, reason, "format");
      if (luma != chroma_depth ||
          (luma != VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR &&
           luma != VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR))
         return panvk_video_refuse(
            VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR, reason, "format");
      if (chroma == VK_VIDEO_CHROMA_SUBSAMPLING_MONOCHROME_BIT_KHR &&
          luma != VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR)
         return panvk_video_refuse(
            VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR, reason, "format");
      /* High 10 的剖面约束（H.264 7.4.1.2.1 与规范的 High 10 一节）：characteristics
       * 里 chroma_format_idc 为 1、bit_depth_luma_minus8 与 bit_depth_chroma_minus8
       * 为 2。本实现只收这一种，单色配 High 10 与 8 位配 High 10 都拒。 */
      if (high_10 &&
          (chroma != VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR ||
           luma != VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR))
         return panvk_video_refuse(
            VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR, reason, "format");

      if (out_codec != NULL)
         *out_codec = PANVK_VIDEO_CODEC_H264;
      break;
   }
   case VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR: {
      const VkVideoDecodeH265ProfileInfoKHR *h265 =
         (const VkVideoDecodeH265ProfileInfoKHR *)codec_info;
      enum panvk_video_codec codec = PANVK_VIDEO_CODEC_H265_MAIN;

      switch (h265->stdProfileIdc) {
      case STD_VIDEO_H265_PROFILE_IDC_MAIN:
      case STD_VIDEO_H265_PROFILE_IDC_MAIN_STILL_PICTURE:
         break;
      case STD_VIDEO_H265_PROFILE_IDC_MAIN_10:
         codec = PANVK_VIDEO_CODEC_H265_MAIN10;
         break;
      default:
         return panvk_video_refuse(
            VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR, reason, "codec");
      }

      if (chroma != VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR)
         return panvk_video_refuse(
            VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR, reason, "format");
      if (luma != chroma_depth ||
          (luma != VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR &&
           luma != VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR))
         return panvk_video_refuse(
            VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR, reason, "format");

      if (out_codec != NULL)
         *out_codec = codec;
      break;
   }
   case VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR: {
      const VkVideoDecodeVP9ProfileInfoKHR *vp9 =
         (const VkVideoDecodeVP9ProfileInfoKHR *)codec_info;
      enum panvk_video_codec codec;

      if (vp9->stdProfile == STD_VIDEO_VP9_PROFILE_0)
         codec = PANVK_VIDEO_CODEC_VP9_PROFILE0;
      else if (vp9->stdProfile == STD_VIDEO_VP9_PROFILE_2)
         codec = PANVK_VIDEO_CODEC_VP9_PROFILE2;
      else
         return panvk_video_refuse(
            VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR, reason, "codec");

      if (chroma != VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR)
         return panvk_video_refuse(
            VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR, reason, "format");
      if (luma != chroma_depth ||
          (luma != VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR &&
           luma != VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR))
         return panvk_video_refuse(
            VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR, reason, "format");

      if (out_codec != NULL)
         *out_codec = codec;
      break;
   }
   case VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR: {
      const VkVideoDecodeAV1ProfileInfoKHR *av1 =
         (const VkVideoDecodeAV1ProfileInfoKHR *)codec_info;

      if (av1->stdProfile != STD_VIDEO_AV1_PROFILE_MAIN)
         return panvk_video_refuse(
            VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR, reason, "codec");

      if (chroma != VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR)
         return panvk_video_refuse(
            VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR, reason, "format");
      if (luma != chroma_depth ||
          (luma != VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR &&
           luma != VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR))
         return panvk_video_refuse(
            VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR, reason, "format");

      /* filmGrainSupport 两值都收：颗粒帧的参考读内部参考面，应用的 DPB 图像
       * 只在与输出相同时有内容。 */

      if (out_codec != NULL)
         *out_codec = PANVK_VIDEO_CODEC_AV1_MAIN;
      break;
   }
   default:
      return panvk_video_refuse(
         VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR, reason, "operation");
   }

   if (reason != NULL)
      *reason = "reported";
   return VK_SUCCESS;
}

/* 一个 profile 报不报：受理成功，且它对应的编码格式行在报告计划里为真。
 * *reason 写原因短词（成功时 "reported"）。 */
static inline int
panvk_video_profile_reported(const VkVideoProfileInfoKHR *profile,
                             const struct panvk_video_facts *facts,
                             uint32_t ready_mask, const char **reason)
{
   enum panvk_video_codec codec;
   struct panvk_video_report report;
   VkResult result;

   result = panvk_video_profile_check(profile, &codec, reason);
   if (result != VK_SUCCESS)
      return 0;

   panvk_video_plan(facts, ready_mask, &report);
   if (!report.rows[codec].reported) {
      if (reason != NULL)
         *reason = report.rows[codec].reason;
      return 0;
   }

   if (reason != NULL)
      *reason = "reported";
   return 1;
}

/* ---- 每种 profile 的能力与视频格式 ------------------------------------------ */

/* 编码格式的 DPB 槽与活动参考数。 */
static inline void
panvk_video_codec_slots(enum panvk_video_codec codec, uint32_t *max_dpb_slots,
                        uint32_t *max_active_refs)
{
   switch (codec) {
   case PANVK_VIDEO_CODEC_H264:
   case PANVK_VIDEO_CODEC_H265_MAIN:
   case PANVK_VIDEO_CODEC_H265_MAIN10:
      *max_dpb_slots = 17;
      *max_active_refs = codec == PANVK_VIDEO_CODEC_H264 ? 16 : 15;
      break;
   case PANVK_VIDEO_CODEC_VP9_PROFILE0:
   case PANVK_VIDEO_CODEC_VP9_PROFILE2:
      *max_dpb_slots = 9;
      *max_active_refs = 3;
      break;
   case PANVK_VIDEO_CODEC_AV1_MAIN:
      *max_dpb_slots = 9;
      *max_active_refs = 7;
      break;
   default:
      *max_dpb_slots = 0;
      *max_active_refs = 0;
      break;
   }
}

/* 视频图像的译码访问粒度：H.264 是 16×16 宏块，其余取 64×64（编码块的上限，
 * 与 anv_video.c 的取法相同）。 */
static inline VkExtent2D
panvk_video_picture_access_granularity(enum panvk_video_codec codec)
{
   const VkExtent2D extent = {
      .width = (uint32_t)(codec == PANVK_VIDEO_CODEC_H264 ? 16 : 64),
      .height = (uint32_t)(codec == PANVK_VIDEO_CODEC_H264 ? 16 : 64),
   };

   return extent;
}

/* 每种 profile 的标头版本与最大级别。级别按核对后定下的第 2 条：
 * H.264 报 6.0（8K 单帧 129,600 个宏块超过 5.2 级的 MaxFS 36,864），HEVC、VP9 报
 * 6.1，AV1 报 5.1（4096×2304 的单帧尺寸与 60 fps 的像素率）。 */
static inline void
panvk_video_profile_level(const VkVideoProfileInfoKHR *profile,
                          const char **ext_name, uint32_t *spec_version,
                          uint32_t *level)
{
   switch (profile->videoCodecOperation) {
   case VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR:
      *ext_name = VK_STD_VULKAN_VIDEO_CODEC_H264_DECODE_EXTENSION_NAME;
      *spec_version = VK_STD_VULKAN_VIDEO_CODEC_H264_DECODE_SPEC_VERSION;
      *level = (uint32_t)STD_VIDEO_H264_LEVEL_IDC_6_0;
      break;
   case VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR:
      *ext_name = VK_STD_VULKAN_VIDEO_CODEC_H265_DECODE_EXTENSION_NAME;
      *spec_version = VK_STD_VULKAN_VIDEO_CODEC_H265_DECODE_SPEC_VERSION;
      *level = (uint32_t)STD_VIDEO_H265_LEVEL_IDC_6_1;
      break;
   case VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR:
      *ext_name = VK_STD_VULKAN_VIDEO_CODEC_VP9_DECODE_EXTENSION_NAME;
      *spec_version = VK_STD_VULKAN_VIDEO_CODEC_VP9_DECODE_SPEC_VERSION;
      *level = (uint32_t)STD_VIDEO_VP9_LEVEL_6_1;
      break;
   case VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR:
      *ext_name = VK_STD_VULKAN_VIDEO_CODEC_AV1_DECODE_EXTENSION_NAME;
      *spec_version = VK_STD_VULKAN_VIDEO_CODEC_AV1_DECODE_SPEC_VERSION;
      *level = (uint32_t)STD_VIDEO_AV1_LEVEL_5_1;
      break;
   default:
      *ext_name = NULL;
      *spec_version = 0;
      *level = 0;
      break;
   }
}

/* 填 VkVideoCapabilitiesKHR 与 pNext 上对应编码的能力结构。profile 不受理时返回
 * 那个错误码、不写任何字段。数值依据：
 *   - 尺寸界与像素率界取 vcore_c_codec_limits（公共层按格式的硬件界）；
 *   - maxDpbSlots、maxActiveReferencePictures 取；
 *   - 码流两个对齐取 1：码流由驱动经内部 GPU 队列拷进公共层的作业槽码流块，
 *     应用缓冲的偏移与大小没有对齐要求；
 *   - pictureAccessGranularity 见 panvk_video_picture_access_granularity；
 *   - 解码能力的 flags 只报 DPB_AND_OUTPUT_COINCIDE；基础能力的 flags 报
 *     SEPARATE_REFERENCE_IMAGES。 */
/* H.264 解码的编码尺寸上界：VDPU381 的 H.264 8K30（docs/external/rk3588-video/
 * README.md 的单元表），8K 的 H.264 level 6.0 MaxFS 139264 宏块即 512 × 272
 * 宏块 = 8192 × 4352；VideoCaps.h 的像素率界 7680 × 4320 × 30 与它同一档。
 * 公共层的 LimitsForCodec 给 H.264 的 16384 × 16384 是旧的通用占位值（D3D
 * 一侧仍按它报，本模块只收紧 Vulkan 报出的 maxCodedExtent）：FFmpeg 把会话
 * maxCodedExtent 直接取这个能力值（vulkan_decode.c:1341），16384 × 16384 让
 * 公共层在会话建立时按 2.16 GiB 码流块与 256 MiB/参考 colmv 预分配，6 帧就
 * 耗尽视频单元的 4 GiB 影页表。 */
#define PANVK_VIDEO_H264_MAX_CODED_WIDTH  8192u
#define PANVK_VIDEO_H264_MAX_CODED_HEIGHT 4352u

static inline VkResult
panvk_video_fill_capabilities(const VkVideoProfileInfoKHR *profile,
                              VkVideoCapabilitiesKHR *caps)
{
   enum panvk_video_codec codec;
   struct VcoreCCodecLimits limits;
   uint32_t max_dpb_slots, max_active_refs, level = 0, spec_version = 0;
   const char *ext_name = NULL;
   VkResult result;

   result = panvk_video_profile_check(profile, &codec, NULL);
   if (result != VK_SUCCESS)
      return result;

   vcore_c_codec_limits((uint32_t)codec, &limits);
   if (!limits.valid)
      return VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR;

   panvk_video_codec_slots(codec, &max_dpb_slots, &max_active_refs);
   panvk_video_profile_level(profile, &ext_name, &spec_version, &level);

   caps->flags = VK_VIDEO_CAPABILITY_SEPARATE_REFERENCE_IMAGES_BIT_KHR;
   caps->minBitstreamBufferOffsetAlignment = 1;
   caps->minBitstreamBufferSizeAlignment = 1;
   caps->pictureAccessGranularity = panvk_video_picture_access_granularity(codec);
   caps->minCodedExtent = (VkExtent2D){
      .width = limits.min_width,
      .height = limits.min_height,
   };
   caps->maxCodedExtent = (VkExtent2D){
      .width = limits.max_width,
      .height = limits.max_height,
   };
   /* H.264 按硬件实际范围收紧（见上面的两个常量）；其余格式的公共层界已经是
    * 硬件界（HEVC/VP9 8192 × 4352、AV1 4096 × 2304）。 */
   if (codec == PANVK_VIDEO_CODEC_H264) {
      if (caps->maxCodedExtent.width > PANVK_VIDEO_H264_MAX_CODED_WIDTH)
         caps->maxCodedExtent.width = PANVK_VIDEO_H264_MAX_CODED_WIDTH;
      if (caps->maxCodedExtent.height > PANVK_VIDEO_H264_MAX_CODED_HEIGHT)
         caps->maxCodedExtent.height = PANVK_VIDEO_H264_MAX_CODED_HEIGHT;
   }
   caps->maxDpbSlots = max_dpb_slots;
   caps->maxActiveReferencePictures = max_active_refs;
   snprintf(caps->stdHeaderVersion.extensionName,
            sizeof(caps->stdHeaderVersion.extensionName), "%s", ext_name);
   caps->stdHeaderVersion.specVersion = spec_version;

   VkVideoDecodeCapabilitiesKHR *decode_caps = (VkVideoDecodeCapabilitiesKHR *)
      panvk_video_find_struct(caps->pNext,
                              VK_STRUCTURE_TYPE_VIDEO_DECODE_CAPABILITIES_KHR);
   if (decode_caps != NULL)
      decode_caps->flags =
         VK_VIDEO_DECODE_CAPABILITY_DPB_AND_OUTPUT_COINCIDE_BIT_KHR;

   switch (profile->videoCodecOperation) {
   case VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR: {
      VkVideoDecodeH264CapabilitiesKHR *h264 =
         (VkVideoDecodeH264CapabilitiesKHR *)panvk_video_find_struct(
            caps->pNext,
            VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_CAPABILITIES_KHR);
      if (h264 != NULL) {
         h264->maxLevelIdc = (StdVideoH264LevelIdc)level;
         h264->fieldOffsetGranularity = (VkOffset2D){0, 0};
      }
      break;
   }
   case VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR: {
      VkVideoDecodeH265CapabilitiesKHR *h265 =
         (VkVideoDecodeH265CapabilitiesKHR *)panvk_video_find_struct(
            caps->pNext,
            VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_CAPABILITIES_KHR);
      if (h265 != NULL)
         h265->maxLevelIdc = (StdVideoH265LevelIdc)level;
      break;
   }
   case VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR: {
      VkVideoDecodeVP9CapabilitiesKHR *vp9 =
         (VkVideoDecodeVP9CapabilitiesKHR *)panvk_video_find_struct(
            caps->pNext,
            VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_CAPABILITIES_KHR);
      if (vp9 != NULL)
         vp9->maxLevel = (StdVideoVP9Level)level;
      break;
   }
   case VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR: {
      VkVideoDecodeAV1CapabilitiesKHR *av1 =
         (VkVideoDecodeAV1CapabilitiesKHR *)panvk_video_find_struct(
            caps->pNext,
            VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_CAPABILITIES_KHR);
      if (av1 != NULL)
         av1->maxLevel = (StdVideoAV1Level)level;
      break;
   }
   default:
      break;
   }

   return VK_SUCCESS;
}

/* 一个 profile 的视频图像格式：8 位取 NV12（VK_FORMAT_G8_B8R8_2PLANE_420_UNORM），
 * 10 位取 P010 的三平面打包 16 位形式
 * （VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16）。应用（FFmpeg、CTS）
 * 只认这两种。profile 不受理时返回 VK_FORMAT_UNDEFINED。 */
static inline VkFormat
panvk_video_format_for_profile(const VkVideoProfileInfoKHR *profile)
{
   enum panvk_video_codec codec;

   if (panvk_video_profile_check(profile, &codec, NULL) != VK_SUCCESS)
      return VK_FORMAT_UNDEFINED;

   return profile->lumaBitDepth == VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR
             ? VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16
             : VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
}

/* 填一条 VkVideoFormatPropertiesKHR。图像是线性的多平面图像，布局由公共层给；
 * tiling 不论线性还是最优都按同一种排法，这里报线性。usage
 * 必须至少含 VIDEO_DECODE_DST 或 VIDEO_DECODE_DPB 之一，否则拒绝（返回 0）。
 * 成功返回 1。 */
static inline int
panvk_video_fill_format_properties(const VkVideoProfileInfoKHR *profile,
                                   VkImageUsageFlags usage,
                                   VkVideoFormatPropertiesKHR *props)
{
   const VkImageUsageFlags video_usage =
      usage & (VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR |
               VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR);
   const VkFormat format = panvk_video_format_for_profile(profile);

   if (format == VK_FORMAT_UNDEFINED || video_usage == 0)
      return 0;

   props->format = format;
   props->componentMapping = (VkComponentMapping){
      .r = VK_COMPONENT_SWIZZLE_IDENTITY,
      .g = VK_COMPONENT_SWIZZLE_IDENTITY,
      .b = VK_COMPONENT_SWIZZLE_IDENTITY,
      .a = VK_COMPONENT_SWIZZLE_IDENTITY,
   };
   props->imageCreateFlags = 0;
   props->imageType = VK_IMAGE_TYPE_2D;
   props->imageTiling = VK_IMAGE_TILING_LINEAR;
   props->imageUsageFlags = video_usage;
   return 1;
}

/* 解码尺寸是否在界内：与 vcore_c_decoder_size_supported 同值（判据在公共层，
 * 本函数只按编码格式转发）。 */
static inline int
panvk_video_decoder_size_supported(enum panvk_video_codec codec,
                                   uint32_t width, uint32_t height)
{
   return vcore_c_decoder_size_supported((uint32_t)codec, width, height);
}

#ifdef __cplusplus
}
#endif

#endif /* PANVK_VIDEO_RULES_H */
