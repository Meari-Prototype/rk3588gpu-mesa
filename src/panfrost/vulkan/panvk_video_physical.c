/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-DEC、VID-VKV-ENC

/*
 * panvk_video_physical.c --
 *     物理设备一侧的视频查询：一个格式报不报、视频图像格式、能力回填，以及
 *     vkGetPhysicalDeviceVideoCapabilitiesKHR、
 *     vkGetPhysicalDeviceVideoFormatPropertiesKHR 与
 *     vkGetPhysicalDeviceVideoEncodeQualityLevelPropertiesKHR 三个入口。
 *
 *     判定与数值都在 panvk_video_rules.h（解码）与 panvk_video_enc_rules.h（编码）
 *     里，每条的依据写在那里；本文件只把它们合成入口要的回答：报告计划叠就绪位
 *     （解码的 PANVK_VIDEO_CODECS_READY、编码的 PANVK_VIDEO_CODECS_ENC_READY）与
 *     RK_VK_VIDEO 之后，哪些格式报出、视频图像是哪种格式、能力填什么。
 *     队列族那一侧（哪些族报出、编解码操作位）的纯函数也在这里，物理设备的属性
 *     表与主机单测共用。
 *
 *     就绪位入参是解码与编码两组的组合：解码只取低六位（PANVK_VIDEO_CODEC_BIT），
 *     编码取第六、七位（PANVK_VIDEO_CODEC_ENC_H264/H265），两组不重叠。物理设备
 *     传两者的并集，主机单测按各格式传入值。
 *
 *     拒绝与"0 个格式"都写一行原因（对象、字段与取值），同一类原因只写第一次，
 *     之后只计数：应用在枚举能力时会反复问同一个不受理的 profile。
 */

#include <stdint.h>
#include <string.h>

#include "util/log.h"
#include "util/u_atomic.h"

#include "vk_util.h"

#include "panvk_device.h"
#include "panvk_video_enc_rules.h"
#include "panvk_video_rules.h"

/* 视频图像的用途位：解码写出的那一张（DST）与 DPB。本硬件只报
 * DPB_AND_OUTPUT_COINCIDE，同一张图像可以两种用途都要。 */
#define PANVK_VIDEO_DECODE_IMAGE_USAGE                                        \
   (VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR |                                 \
    VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR)

/* 解码一侧的全部视频用途位：解码写出的那一张、DPB 与解码输入。 */
#define PANVK_VIDEO_DECODE_ANY_IMAGE_USAGE                                    \
   (PANVK_VIDEO_DECODE_IMAGE_USAGE | VK_IMAGE_USAGE_VIDEO_DECODE_SRC_BIT_KHR)

/* 编码的三种图像用途：编码输入（SRC）、编码 DST 与编码 DPB。本硬件收前两种，
 * ENCODE_DST 没有任何编码操作使用，查询一律拒绝。 */
#define PANVK_VIDEO_ENCODE_ANY_IMAGE_USAGE                                    \
   (VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR |                                 \
    VK_IMAGE_USAGE_VIDEO_ENCODE_DST_BIT_KHR |                                 \
    VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR)

/* 编码两位就绪位（与解码六位不重叠）。 */
#define PANVK_VIDEO_ENC_READY_BITS                                            \
   (PANVK_VIDEO_CODEC_ENC_H264 | PANVK_VIDEO_CODEC_ENC_H265)

/* 物理设备的入口交给纯函数的两组就绪位：解码六位与编码两位。 */
#define PANVK_VIDEO_READY_MASK                                                \
   (PANVK_VIDEO_CODECS_READY | PANVK_VIDEO_CODECS_ENC_READY)

/* 编码格式的视频图像：只做 8 位 4:2:0，编码输入与 DPB 都是 NV12（与解码的 8 位
 * 图像同一布局，）。 */
#define PANVK_VIDEO_ENC_FORMAT VK_FORMAT_G8_B8R8_2PLANE_420_UNORM

/* 一个编码操作（要求是本硬件做的那两个之一；AV1 编码也归这里，由 profile 判定
 * 按"操作不支持"拒绝）。 */
static bool
panvk_video_is_encode_operation(VkVideoCodecOperationFlagBitsKHR op)
{
   return op == VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR ||
          op == VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR ||
          op == VK_VIDEO_CODEC_OPERATION_ENCODE_AV1_BIT_KHR;
}

/* ------------------------------------------------------------------ */
/* 1. 报告计划                                                         */
/* ------------------------------------------------------------------ */

uint32_t
panvk_video_reported_codecs(const struct panvk_video_facts *facts,
                            uint32_t ready_mask)
{
   struct panvk_video_report report;
   uint32_t codecs = 0;

   panvk_video_plan(facts, ready_mask, &report);
   for (unsigned i = 0; i < PANVK_VIDEO_CODEC_COUNT; i++) {
      if (report.rows[i].reported)
         codecs |= PANVK_VIDEO_CODEC_BIT(i);
   }

   return codecs;
}

VkVideoCodecOperationFlagsKHR
panvk_video_codec_operations(uint32_t reported_codecs)
{
   VkVideoCodecOperationFlagsKHR ops = 0;

   if (reported_codecs & PANVK_VIDEO_CODEC_BIT(PANVK_VIDEO_CODEC_H264))
      ops |= VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR;
   if (reported_codecs & (PANVK_VIDEO_CODEC_BIT(PANVK_VIDEO_CODEC_H265_MAIN) |
                          PANVK_VIDEO_CODEC_BIT(PANVK_VIDEO_CODEC_H265_MAIN10)))
      ops |= VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR;
   if (reported_codecs & (PANVK_VIDEO_CODEC_BIT(PANVK_VIDEO_CODEC_VP9_PROFILE0) |
                          PANVK_VIDEO_CODEC_BIT(PANVK_VIDEO_CODEC_VP9_PROFILE2)))
      ops |= VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR;
   if (reported_codecs & PANVK_VIDEO_CODEC_BIT(PANVK_VIDEO_CODEC_AV1_MAIN))
      ops |= VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR;

   /* 编码的两位：解码的六个格式位占低六位，编码的两位就绪位在第六、七位，同一个
    * 函数按位直接取，调用方按族种类传解码或编码的一组。 */
   if (reported_codecs & PANVK_VIDEO_CODEC_ENC_H264)
      ops |= VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR;
   if (reported_codecs & PANVK_VIDEO_CODEC_ENC_H265)
      ops |= VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR;

   return ops;
}

/* 已报出的编码格式位：两个编码格式各按 panvk_video_enc_rules.h 的门槛判一遍，成立
 * 的置 PANVK_VIDEO_CODEC_ENC_H264/_H265。ready_mask 编码两位之外位不参与。0 表示
 * 一种编码格式都不报：不报编码扩展、不报编码队列族、编码查询一律拒绝，与没有编码
 * 代码的设备相同。 */
uint32_t
panvk_video_enc_reported_codecs(const struct panvk_video_facts *facts,
                                uint32_t ready_mask)
{
   uint32_t codecs = 0;

   for (unsigned i = 0; i < PANVK_VIDEO_ENC_CODEC_COUNT; i++) {
      const enum panvk_video_enc_codec codec = (enum panvk_video_enc_codec)i;
      const char *why = panvk_video_enc_profile_reported(
         facts, codec, ready_mask & PANVK_VIDEO_ENC_READY_BITS, facts->env_on);

      if (strcmp(why, "reported") == 0) {
         codecs |= codec == PANVK_VIDEO_ENC_CODEC_H265
                      ? PANVK_VIDEO_CODEC_ENC_H265
                      : PANVK_VIDEO_CODEC_ENC_H264;
      }
   }

   return codecs;
}

/* ------------------------------------------------------------------ */
/* 2. 能力查询                                                         */
/* ------------------------------------------------------------------ */

VkResult
panvk_video_capabilities(const struct panvk_video_facts *facts,
                         uint32_t ready_mask,
                         const VkVideoProfileInfoKHR *profile,
                         VkVideoCapabilitiesKHR *caps, const char **reason)
{
   struct panvk_video_report report;
   enum panvk_video_codec codec;
   VkResult result;

   /* 先按本硬件收哪些 profile 判：不受理时返回那个错误码，不写任何字段。 */
   result = panvk_video_profile_check(profile, &codec, reason);
   if (result != VK_SUCCESS)
      return result;

   /* 再判这个格式报不报：就绪位为 0（该格式未就绪）或 RK_VK_VIDEO=0 时不报，
   * 原因取报告计划里的短词。 */
   panvk_video_plan(facts, ready_mask, &report);
   if (!report.rows[codec].reported) {
      if (reason != NULL)
         *reason = report.rows[codec].reason;
      return VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR;
   }

   return panvk_video_fill_capabilities(profile, caps);
}

/* ---- 编码：按 profile 收窄 H.264 的两位 ----- */

/* 编码库的 H.264 stdSyntaxFlags 常量（0x3fa38）按 High 报，是基准；
 * （报出的位表示"实现支持应用给的那一项、不必覆盖"）：
 *   · 0x00000200 TRANSFORM_8X8_MODE_FLAG_SET 只有 profile 100（High）收，66 与 77 被
 *     venc_h264_ext_ps 拒（原因码 VENC_H264_EXT_REJ_TRANSFORM）；
 *   · 0x00001000 ENTROPY_CODING_MODE_FLAG_SET（CABAC）只有 77（Main）与 100 收，
 *     66（Constrained Baseline）被拒（VENC_H264_EXT_REJ_ENTROPY）。
 * 本文件按应用给的 profile 把这两位清掉，不改编码库的常量。 */
#define PANVK_VIDEO_ENC_H264_STD_TRANSFORM_8X8 0x00000200u
#define PANVK_VIDEO_ENC_H264_STD_ENTROPY_CABAC 0x00001000u

/* 按 profile 收窄 H.264 能力结构里那两位。不是在码流里覆盖（覆盖表见
 * panvk_video_enc_rules.h），而是报出时就不声明支持：应用照报出的位给参数，库照收。 */
static void
panvk_video_enc_h264_narrow_by_profile(const VkVideoProfileInfoKHR *profile,
                                       VkVideoCapabilitiesKHR *caps)
{
   const VkVideoEncodeH264ProfileInfoKHR *h264_profile =
      (const VkVideoEncodeH264ProfileInfoKHR *)panvk_video_enc_find_struct(
         profile->pNext, VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_PROFILE_INFO_KHR);
   VkVideoEncodeH264CapabilitiesKHR *h264 =
      (VkVideoEncodeH264CapabilitiesKHR *)panvk_video_enc_find_struct(
         caps->pNext, VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_CAPABILITIES_KHR);

   if (h264 == NULL || h264_profile == NULL)
      return;

   switch (h264_profile->stdProfileIdc) {
   case STD_VIDEO_H264_PROFILE_IDC_BASELINE:
      h264->stdSyntaxFlags &=
         ~(PANVK_VIDEO_ENC_H264_STD_TRANSFORM_8X8 |
           PANVK_VIDEO_ENC_H264_STD_ENTROPY_CABAC);
      break;
   case STD_VIDEO_H264_PROFILE_IDC_MAIN:
      h264->stdSyntaxFlags &= ~PANVK_VIDEO_ENC_H264_STD_TRANSFORM_8X8;
      break;
   default:
      /* High 两个 profile 都收，照编码库的常量报。 */
      break;
   }
}

/* 编码查询的输出结构：pNext 链上必须有 s_type 这一项，缺时按 missing 回错误码并写
 * 原因短词 why。规范把这些结构列为 Valid Usage（缺了是应用的错误，
 * videocoding.adoc 的 VUID 07186～07188、encode.adoc 的 VUID 08257、08258），
 * 本实现不写未初始化的内存、也不回 VK_SUCCESS：两条命令的返回码只允许视频 profile
 * 的四个错误码与内存错误（vk.xml 的 errorcodes），缺哪一层就按那一层回——
 * 缺操作级结构（VkVideoEncodeCapabilitiesKHR）回 OPERATION_NOT_SUPPORTED，缺格式级
 * 结构回 CODEC_NOT_SUPPORTED。 */
static VkResult
panvk_video_enc_require_struct(const void *chain, VkStructureType s_type,
                               VkResult missing, const char **reason,
                               const char *why)
{
   if (panvk_video_enc_find_struct(chain, s_type) == NULL)
      return panvk_video_enc_refuse(missing, reason, why);

   return VK_SUCCESS;
}

/* ---- 编码：拒绝日志里的视频事实 --------------------------------------------- */

/* 一行编码拒绝日志的后半段：把门槛用到的视频事实按实际取值写出来。门槛函数
 * 定位是哪一个不成立，因此每一行都带这六项。 */
#define PANVK_VIDEO_ENC_FACTS_LOG                                               \
   "e08Ok=%d videoEnable=%u running=%u vepu580Node=%u h264Switch=%s/%u "      \
   "hevcSwitch=%s/%u"

#define PANVK_VIDEO_ENC_FACTS_ARGS(facts)                                       \
   (facts)->e08_ok, (unsigned)(facts)->e08_video_enable,                        \
      (unsigned)(facts)->e08_running, (unsigned)panvk_video_enc_node(facts),    \
      panvk_video_switch_kind_text(                                             \
         (facts)->sw[PANVK_VIDEO_ENC_SWITCH_IDX_H264].kind),                    \
      (unsigned)(facts)->sw[PANVK_VIDEO_ENC_SWITCH_IDX_H264].value,             \
      panvk_video_switch_kind_text(                                             \
         (facts)->sw[PANVK_VIDEO_ENC_SWITCH_IDX_HEVC].kind),                    \
      (unsigned)(facts)->sw[PANVK_VIDEO_ENC_SWITCH_IDX_HEVC].value

VkResult
panvk_video_enc_capabilities(const struct panvk_video_facts *facts,
                             uint32_t ready_mask,
                             const VkVideoProfileInfoKHR *profile,
                             VkVideoCapabilitiesKHR *caps, const char **reason)
{
   const char *why = "reported";
   enum panvk_video_enc_codec codec;
   VkResult result;

   /* 先按本硬件收哪些编码 profile 判：不受理时返回那个错误码，不写任何字段。 */
   result = panvk_video_enc_profile_check(profile, &codec, &why);
   if (result != VK_SUCCESS)
      goto refuse;

   /* 再核输出结构：缺操作级的编码能力结构或缺该格式的能力结构时拒绝。 */
   result = panvk_video_enc_require_struct(
      caps->pNext, VK_STRUCTURE_TYPE_VIDEO_ENCODE_CAPABILITIES_KHR,
      VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR, &why,
      "missing-encode-caps");
   if (result != VK_SUCCESS)
      goto refuse;
   result = panvk_video_enc_require_struct(
      caps->pNext,
      codec == PANVK_VIDEO_ENC_CODEC_H265
         ? VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_CAPABILITIES_KHR
         : VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_CAPABILITIES_KHR,
      VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR, &why,
      "missing-codec-caps");
   if (result != VK_SUCCESS)
      goto refuse;

   /* 最后判这个格式报不报：就绪位没置、开关没开、节点没有或 0xE08 不可用时不报，
    * 原因取编码规则的短词。 */
   why = panvk_video_enc_profile_reported(facts, codec,
                                         ready_mask & PANVK_VIDEO_ENC_READY_BITS,
                                         facts->env_on);
   if (strcmp(why, "reported") != 0) {
      result = VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR;
      goto refuse;
   }

   result = panvk_video_enc_fill_capabilities(profile, caps);
   if (result != VK_SUCCESS) {
      why = "profile";
      goto refuse;
   }

   /* 编码库的数值照抄之后，按 profile 收窄 H.264 的两位（见上面的说明）。 */
   if (codec == PANVK_VIDEO_ENC_CODEC_H264)
      panvk_video_enc_h264_narrow_by_profile(profile, caps);

   return VK_SUCCESS;

refuse:
   if (reason != NULL)
      *reason = why;
   return result;
}

/* 编码质量级别的属性查询。profile 与级别都受理、且格式报出时才写
 * 字段，数值取 panvk_video_enc_rules.h 里的质量级别表。
 *
 * 级别只收 0（编码能力的 maxQualityLevels 为 1）：应用给的级别不小于 1 是 Valid
 * Usage（encode.adoc 的 VUID 08261），本实现按"这一级没有能力"拒绝，返回码与缺
 * 操作级结构相同（原因短词 "quality-level"）。 */
VkResult
panvk_video_enc_quality_level_properties(
   const struct panvk_video_facts *facts, uint32_t ready_mask,
   const VkPhysicalDeviceVideoEncodeQualityLevelInfoKHR *info,
   VkVideoEncodeQualityLevelPropertiesKHR *props, const char **reason)
{
   const VkVideoProfileInfoKHR *profile = info->pVideoProfile;
   const char *why = "reported";
   enum panvk_video_enc_codec codec;
   VkResult result;

   result = panvk_video_enc_profile_check(profile, &codec, &why);
   if (result != VK_SUCCESS)
      goto refuse;

   /* 输出结构：该格式的质量级别属性结构必须有。 */
   result = panvk_video_enc_require_struct(
      props->pNext,
      codec == PANVK_VIDEO_ENC_CODEC_H265
         ? VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_QUALITY_LEVEL_PROPERTIES_KHR
         : VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_QUALITY_LEVEL_PROPERTIES_KHR,
      VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR, &why,
      "missing-quality-props");
   if (result != VK_SUCCESS)
      goto refuse;

   if (info->qualityLevel != 0) {
      why = "quality-level";
      result = VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR;
      goto refuse;
   }

   why = panvk_video_enc_profile_reported(facts, codec,
                                         ready_mask & PANVK_VIDEO_ENC_READY_BITS,
                                         facts->env_on);
   if (strcmp(why, "reported") != 0) {
      result = VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR;
      goto refuse;
   }

   result = panvk_video_enc_fill_quality_level_properties(profile, props);
   if (result != VK_SUCCESS) {
      why = "profile";
      goto refuse;
   }

   /* 首选熵编码报 CABAC，Constrained Baseline 只做 CAVLC：库对 profile 66 拒
    * CABAC（VENC_H264_EXT_REJ_ENTROPY，与能力结构里收窄的那一位同一依据），首选值
    * 因此改成 VK_FALSE。Main 与 High 照编码库的值报。 */
   if (codec == PANVK_VIDEO_ENC_CODEC_H264) {
      const VkVideoEncodeH264ProfileInfoKHR *h264_profile =
         (const VkVideoEncodeH264ProfileInfoKHR *)panvk_video_enc_find_struct(
            profile->pNext, VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_PROFILE_INFO_KHR);
      VkVideoEncodeH264QualityLevelPropertiesKHR *h264_props =
         (VkVideoEncodeH264QualityLevelPropertiesKHR *)
            panvk_video_enc_find_struct(
               props->pNext,
               VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_QUALITY_LEVEL_PROPERTIES_KHR);

      if (h264_props != NULL && h264_profile != NULL &&
          h264_profile->stdProfileIdc == STD_VIDEO_H264_PROFILE_IDC_BASELINE)
         h264_props->preferredStdEntropyCodingModeFlag = VK_FALSE;
   }

   return VK_SUCCESS;

refuse:
   if (reason != NULL)
      *reason = why;
   return result;
}

/* ------------------------------------------------------------------ */
/* 3. 视频图像格式                                                     */
/* ------------------------------------------------------------------ */

/* 用途位与格式特性位的对应（formats.adoc 的 Format Feature Dependent Image Usage
 * Flags 表）。查询报出的格式必须在它的最优 tiling 特性里带上所报用途的这一位：不带
 * 时应用按报出的参数建图像会被格式特性打回，CTS 的 video.formats 组把这种回答判
 * bad optimal features（vktVideoCapabilitiesTests.cpp 的 formats::test）。 */
static const struct {
   VkImageUsageFlags usage;
   VkFormatFeatureFlags2 feature;
} panvk_video_usage_features[] = {
   {VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR,
    VK_FORMAT_FEATURE_2_VIDEO_DECODE_OUTPUT_BIT_KHR},
   {VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR,
    VK_FORMAT_FEATURE_2_VIDEO_DECODE_DPB_BIT_KHR},
   {VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR,
    VK_FORMAT_FEATURE_2_VIDEO_ENCODE_INPUT_BIT_KHR},
   {VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR,
    VK_FORMAT_FEATURE_2_VIDEO_ENCODE_DPB_BIT_KHR},
};

enum panvk_video_format_list_status
panvk_video_formats_for_profiles(const struct panvk_video_facts *facts,
                                 uint32_t ready_mask,
                                 const VkVideoProfileInfoKHR *profiles,
                                 uint32_t profile_count,
                                 VkImageUsageFlags image_usage,
                                 VkFormat *format, VkResult *result,
                                 const char **reason)
{
   const uint32_t enc_ready = ready_mask & PANVK_VIDEO_ENC_READY_BITS;
   const bool enc_dpb =
      (image_usage & VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR) != 0;
   struct panvk_video_report report;
   VkFormat list_format = VK_FORMAT_UNDEFINED;
   bool enc_profile = false;

   if (format != NULL)
      *format = VK_FORMAT_UNDEFINED;
   if (result != NULL)
      *result = VK_SUCCESS;
   if (reason != NULL)
      *reason = "reported";

   /* 编码 DST 用途没有任何编码操作使用，本硬件也不收：按规范的
    * IMAGE_USAGE_NOT_SUPPORTED 拒绝。 */
   if ((image_usage & VK_IMAGE_USAGE_VIDEO_ENCODE_DST_BIT_KHR) != 0) {
      if (reason != NULL)
         *reason = "encode-dst";
      return PANVK_VIDEO_FORMAT_LIST_USAGE_REFUSED;
   }

   /* 编码就绪位两位都没置时整族编码用途都不收（与没有编码代码的设备相同）：
   * 编码输入与编码 DPB 的查询按 IMAGE_USAGE_NOT_SUPPORTED 拒绝。 */
   if ((image_usage & (VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR |
                       VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR)) != 0 &&
       enc_ready == 0) {
      if (reason != NULL)
         *reason = "encode-usage";
      return PANVK_VIDEO_FORMAT_LIST_USAGE_REFUSED;
   }

   /* 一位视频用途都没有的查询没有可报的格式。 */
   if ((image_usage & (PANVK_VIDEO_DECODE_ANY_IMAGE_USAGE |
                       PANVK_VIDEO_ENCODE_ANY_IMAGE_USAGE)) == 0) {
      if (reason != NULL)
         *reason = "no-video-usage";
      return PANVK_VIDEO_FORMAT_LIST_USAGE_REFUSED;
   }

   /* 编码 DPB 的图像只有 DPB 一种用途：DPB 每层是一份重建帧，布局按单一编码格式
    * 算，带别的用途（编码输入、解码的两位或采样等）时没有一种图像
    * 同时满足，回 0 个格式。 */
   if (enc_dpb && image_usage != VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR) {
      if (reason != NULL)
         *reason = "dpb-with-others";
      return PANVK_VIDEO_FORMAT_LIST_EMPTY;
   }

   /* 规范要求 pNext 上有 VkVideoProfileListInfoKHR 且 profileCount 大于 0
    * （videocoding.adoc 的 VUID-vkGetPhysicalDeviceVideoFormatPropertiesKHR-pNext-06812）。
    * 应用不合规时按 0 个格式回答，写一行原因。 */
   if (profiles == NULL || profile_count == 0) {
      if (reason != NULL)
         *reason = "no-profile-list";
      return PANVK_VIDEO_FORMAT_LIST_NO_PROFILE;
   }

   /* DPB 的层距按单一编码格式算：列出两个及以上的 profile 时回 0 个格式。 */
   if (enc_dpb && profile_count > 1) {
      if (reason != NULL)
         *reason = "dpb-multi-profile";
      return PANVK_VIDEO_FORMAT_LIST_EMPTY;
   }

   panvk_video_plan(facts, ready_mask, &report);

   for (uint32_t i = 0; i < profile_count; i++) {
      const VkVideoProfileInfoKHR *profile = &profiles[i];
      VkFormat profile_format;

      if (panvk_video_is_encode_operation(profile->videoCodecOperation)) {
         enum panvk_video_enc_codec enc_codec;
         const char *enc_why = "reported";
         VkResult check;

         enc_profile = true;
         /* 任何一个 profile 不受理时，整个查询返回它的错误码
          * （videocoding.adoc 的"if any of the video profiles ... are not supported"）。 */
         check = panvk_video_enc_profile_check(profile, &enc_codec, &enc_why);
         if (check != VK_SUCCESS) {
            if (reason != NULL)
               *reason = enc_why;
            if (result != NULL)
               *result = check;
            return PANVK_VIDEO_FORMAT_LIST_REFUSED;
         }

         enc_why = panvk_video_enc_profile_reported(facts, enc_codec, enc_ready,
                                                    facts->env_on);
         if (strcmp(enc_why, "reported") != 0) {
            if (reason != NULL)
               *reason = enc_why;
            if (result != NULL)
               *result = VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR;
            return PANVK_VIDEO_FORMAT_LIST_REFUSED;
         }

         profile_format = PANVK_VIDEO_ENC_FORMAT;
      } else {
         enum panvk_video_codec codec;
         VkResult check;

         check = panvk_video_profile_check(profile, &codec, reason);
         if (check != VK_SUCCESS) {
            if (result != NULL)
               *result = check;
            return PANVK_VIDEO_FORMAT_LIST_REFUSED;
         }
         if (!report.rows[codec].reported) {
            if (reason != NULL)
               *reason = report.rows[codec].reason;
            if (result != NULL)
               *result = VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR;
            return PANVK_VIDEO_FORMAT_LIST_REFUSED;
         }

         profile_format = panvk_video_format_for_profile(profile);
         if (profile_format == VK_FORMAT_UNDEFINED) {
            if (result != NULL)
               *result = VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR;
            return PANVK_VIDEO_FORMAT_LIST_REFUSED;
         }
      }

      /* 所有 profile 共用一种格式：解码与编码的图像同一布局，8 位与
       * 10 位混用时没有一种格式同时满足两边，返回 0 个格式。 */
      if (list_format != VK_FORMAT_UNDEFINED && list_format != profile_format) {
         if (reason != NULL)
            *reason = "format-mix";
         return PANVK_VIDEO_FORMAT_LIST_EMPTY;
      }
      list_format = profile_format;
   }

   /* 报出的这一个格式必须撑得住所报的每一种视频用途：它的格式特性里没有对应的
    * 视频位时，报这个用途就自相矛盾（见上面的 panvk_video_usage_features）。
    *
    * 本硬件编码只做 8 位 4:2:0，格式特性里编码两位只挂在 NV12 上
    * （panvk_video_format_features）；10 位的解码 profile 配上编码输入或编码 DPB
    * 时格式是 P010、特性里只有解码两位，这种组合回 0 个格式，与 "format-mix" 同一
    * 口径。8 位的解码 profile 配上编码用途不受影响：格式是 NV12，特性里带编码两位。
    */
   {
      const VkFormatFeatureFlags2 features =
         panvk_video_format_features(facts, ready_mask, list_format);
      VkImageUsageFlags unbacked = 0;

      for (uint32_t i = 0; i < ARRAY_SIZE(panvk_video_usage_features); i++) {
         const VkImageUsageFlags usage = panvk_video_usage_features[i].usage;

         /* 列表里只有解码 profile、且查询带解码用途时，编码输入用途位不参与校验：
          * 应用（FFmpeg 的 vulkan_decode.c）在设备同时报编码与解码时会给解码格式
          * 查询拼上 VIDEO_ENCODE_SRC（混合位），P010 的解码格式本就不带编码
          * 特性；按 FFmpeg 的查询把合法的 10 位解码格式滤掉会让它拿不到任何格式
          * （hwrc -40）。纯 ENCODE_SRC 没有解码用途，仍按 format-features 回 0 个
          * 格式（CTS 的 decode_av1_g10x6_..._encode_src）。编码 DPB 用途不在此列：
          * 它是一份重建帧的层距/用途，与解码输出不是同一种图像。 */
         if ((image_usage & usage) != 0 &&
             (features & panvk_video_usage_features[i].feature) == 0) {
            if (!enc_profile &&
                (image_usage & PANVK_VIDEO_DECODE_IMAGE_USAGE) != 0 &&
                usage == VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR)
               continue;
            unbacked |= usage;
         }
      }

      if (unbacked != 0) {
         if (reason != NULL)
            *reason = "format-features";
         return PANVK_VIDEO_FORMAT_LIST_EMPTY;
      }
   }

   if (format != NULL)
      *format = list_format;

   return PANVK_VIDEO_FORMAT_LIST_OK;
}

int
panvk_video_format_entry(VkFormat format, VkImageUsageFlags image_usage,
                         VkVideoFormatPropertiesKHR *props)
{
   if (format != VK_FORMAT_G8_B8R8_2PLANE_420_UNORM &&
       format != VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16)
      return 0;
   if (props == NULL)
      return 0;

   props->format = format;
   props->componentMapping = (VkComponentMapping){
      .r = VK_COMPONENT_SWIZZLE_IDENTITY,
      .g = VK_COMPONENT_SWIZZLE_IDENTITY,
      .b = VK_COMPONENT_SWIZZLE_IDENTITY,
      .a = VK_COMPONENT_SWIZZLE_IDENTITY,
   };
   props->imageType = VK_IMAGE_TYPE_2D;

   /* 图像的内存排法只有公共层那一种（行距 256 字节等），视频单元只认它；tiling 报
    * OPTIMAL，应用可以照这个参数建图像。线性是解码报出的另一种
    * 口径（panvk_video_rules.h 的同一个函数），与应用实际拿到的这一份不一致，
    * 本文件按应用拿到的 OPTIMAL 为准。 */
   props->imageTiling = VK_IMAGE_TILING_OPTIMAL;

   if ((image_usage & VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR) != 0) {
      /* 编码 DPB：每层是一份重建帧，用途只有 DPB。建图像允许换视图格式
       * （MUTABLE_FORMAT）与视图用途超出图像用途（EXTENDED_USAGE），不带
       * VIDEO_PROFILE_INDEPENDENT：规范禁止带这一位的图像同时有 ENCODE_DPB 用途
       * （resources.adoc 的 VUID-VkImageCreateInfo-flags-08331），也不带 DISJOINT
       * （两个平面在同一分配里按固定偏移排）。 */
      props->imageCreateFlags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT |
                                VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
      props->imageUsageFlags = VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR;
      return 1;
   }

   /* 建图像时允许换视图格式（MUTABLE_FORMAT）、允许视图用途超出图像用途
    * （EXTENDED_USAGE，线性多平面的视频图像要按平面取样），以及 maintenance1 的
    * 与 profile 无关（VIDEO_PROFILE_INDEPENDENT）。不带 DISJOINT：两个平面必须在
    * 同一分配里按固定偏移排。 */
   props->imageCreateFlags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT |
                              VK_IMAGE_CREATE_EXTENDED_USAGE_BIT |
                              VK_IMAGE_CREATE_VIDEO_PROFILE_INDEPENDENT_BIT_KHR;

   /* 视频的几位之外，这两种格式可以取样（YCbCr 转换）与拷贝。解码用途请求时把
    * 解码的两张图像用途一并带上（DPB 与输出同图）；编码输入请求时带上编码输入。
    * 颜色附件位不带：多平面 YCbCr 格式在 PanVK 的格式特性里没有这一位
    * （panvk_physical_device.c 的 get_image_format_features 把它清掉）。 */
   props->imageUsageFlags =
      (image_usage & PANVK_VIDEO_DECODE_ANY_IMAGE_USAGE) |
      VK_IMAGE_USAGE_SAMPLED_BIT |
      VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
      VK_IMAGE_USAGE_TRANSFER_DST_BIT;
   /* 硬件编码输入只做 8 位 4:2:0（NV12）；10 位的 G10X6 只有解码位，不报虚假的
    * ENCODE_SRC（否则与格式特性对不上，CTS 按特性位核每个用途）。 */
   if (format == PANVK_VIDEO_ENC_FORMAT)
      props->imageUsageFlags |=
         image_usage & VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR;
   if ((image_usage & PANVK_VIDEO_DECODE_ANY_IMAGE_USAGE) != 0)
      props->imageUsageFlags |= PANVK_VIDEO_DECODE_IMAGE_USAGE;

   return 1;
}

VkFormatFeatureFlags2
panvk_video_format_features(const struct panvk_video_facts *facts,
                            uint32_t ready_mask, VkFormat format)
{
   /* 规范要求视频图像格式查询报出的每个格式，在 vkGetPhysicalDeviceFormatProperties2
    * 的最优 tiling 特性里带上它所报用途对应的视频特性位（videocoding.adoc 的
    * vkGetPhysicalDeviceVideoFormatPropertiesKHR 一节；用途与特性位的对应见
    * formats.adoc 的 Format Feature Dependent Image Usage Flags 表）。FFmpeg 的
    * hwcontext_vulkan 只按这些特性位给帧池图像加 VIDEO_ENCODE_SRC 用途，不报时
    * 编码器给输入帧建 ENCODE_SRC 视图会超出图像用途。
    *
    * 判定与 panvk_video_formats_for_profiles 一致：
    *   - 编码：报出任一编码格式时，NV12 有编码输入与编码 DPB 两种用途；
    *   - 解码：格式按 profile 的亮度位深取（panvk_video_format_for_profile），
    *     H.264 只收 8 位，其余五个解码格式 8 位与 10 位都收。DPB 与输出重合，
    *     两位一起报。 */
   const uint32_t dec =
      panvk_video_reported_codecs(facts, ready_mask & PANVK_VIDEO_CODECS_ALL);
   const uint32_t enc = panvk_video_enc_reported_codecs(facts, ready_mask);
   const uint32_t dec_10bit =
      dec & ~PANVK_VIDEO_CODEC_BIT(PANVK_VIDEO_CODEC_H264);
   const VkFormatFeatureFlags2 dec_bits =
      VK_FORMAT_FEATURE_2_VIDEO_DECODE_OUTPUT_BIT_KHR |
      VK_FORMAT_FEATURE_2_VIDEO_DECODE_DPB_BIT_KHR;
   VkFormatFeatureFlags2 features = 0;

   if (format == PANVK_VIDEO_ENC_FORMAT) {
      if (dec != 0)
         features |= dec_bits;
      if (enc != 0)
         features |= VK_FORMAT_FEATURE_2_VIDEO_ENCODE_INPUT_BIT_KHR |
                     VK_FORMAT_FEATURE_2_VIDEO_ENCODE_DPB_BIT_KHR;
   } else if (format == VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16) {
      if (dec_10bit != 0)
         features |= dec_bits;
   }

   return features;
}

/* ------------------------------------------------------------------ */
/* 4. 图像格式查询的视频用途                                           */
/* ------------------------------------------------------------------ */

/* 这一类原因是不是第一次出现（定义在下面第 5 节）。 */
static bool
panvk_video_refusal_first(const char *reason);

/* 查询里的视频用途能不能被设备报出的任意一种视频格式撑住（不带 profile 列表的
 * 查询用这一条：没有 profile 可对，就按全部视频格式的格式特性合集核对用途）。 */
static bool
panvk_video_usage_backed(const struct panvk_video_facts *facts,
                         uint32_t ready_mask, VkImageUsageFlags image_usage)
{
   const VkFormatFeatureFlags2 features =
      panvk_video_format_features(facts, ready_mask, PANVK_VIDEO_ENC_FORMAT) |
      panvk_video_format_features(
         facts, ready_mask,
         VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16);

   for (uint32_t i = 0; i < ARRAY_SIZE(panvk_video_usage_features); i++) {
      if ((image_usage & panvk_video_usage_features[i].usage) != 0 &&
          (features & panvk_video_usage_features[i].feature) == 0)
         return false;
   }
   return true;
}

VkResult
panvk_video_check_image_format(
   const struct panvk_physical_device *physical_device, uint32_t ready_mask,
   VkImageUsageFlags image_usage, VkImageCreateFlags image_flags,
   const void *pNext, const char **reason)
{
   const VkVideoProfileListInfoKHR *list = (const VkVideoProfileListInfoKHR *)
      panvk_video_find_struct(pNext,
                              VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR);
   const VkImageUsageFlags video_usage =
      PANVK_VIDEO_DECODE_ANY_IMAGE_USAGE | PANVK_VIDEO_ENCODE_ANY_IMAGE_USAGE;
   struct panvk_video_report report;
   VkResult result;
   const char *why = "reported";

   if (reason != NULL)
      *reason = "reported";

   /* 不是视频用途：查询的其余部分照旧。 */
   if ((image_usage & video_usage) == 0)
      return VK_SUCCESS;

   /* 编码 DST 用途没有编码操作使用，本硬件不收。 */
   if ((image_usage & VK_IMAGE_USAGE_VIDEO_ENCODE_DST_BIT_KHR) != 0) {
      why = "encode-dst";
      result = VK_ERROR_IMAGE_USAGE_NOT_SUPPORTED_KHR;
      goto refuse;
   }

   /* 编码就绪位两位都没置时编码用途不收（与没有编码代码的设备相同）。 */
   if ((image_usage & (VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR |
                       VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR)) != 0 &&
       (ready_mask & PANVK_VIDEO_ENC_READY_BITS) == 0) {
      why = "encode-usage";
      result = VK_ERROR_IMAGE_USAGE_NOT_SUPPORTED_KHR;
      goto refuse;
   }

   /* 视频用途的图像要能对上视频 profile：VkImageCreateInfo 的 VUID 04815/04816
    * 要求它的 pNext 上有 VkVideoProfileListInfoKHR 且 profileCount 大于 0。本函数
    * 也服务于 Vulkan 1.0 的 vkGetPhysicalDeviceImageFormatProperties（那里的
    * VkPhysicalDeviceImageFormatInfo2 没有 profile 列表，也不能有）：这一条只属于
    * 建图像那条路径，不施加在这个查询上。没有列表时按设备报出的视频格式合集核对
    * 用途，用途撑得住就放行（CTS 的 *_layered_dpb 组查 DPB 图像格式时正是没有
    * profile 列表）。与 profile 无关的图像（maintenance1 的那一位）不受这一条。 */
   if ((list == NULL || list->profileCount == 0) &&
       (image_flags & VK_IMAGE_CREATE_VIDEO_PROFILE_INDEPENDENT_BIT_KHR) != 0)
      return VK_SUCCESS;

   if (list == NULL || list->profileCount == 0) {
      /* 编码用途的查询仍按建图像一侧的同一口径拒绝：编码侧（T480）的规则把
       * "编码用途必须带 profile 列表"当作契约，见 panvk_video_enc_physical_test。 */
      if ((image_usage & PANVK_VIDEO_ENCODE_ANY_IMAGE_USAGE) != 0) {
         why = "no-profile-list";
         result = VK_ERROR_FORMAT_NOT_SUPPORTED;
         goto refuse;
      }
      if (!panvk_video_usage_backed(&physical_device->video, ready_mask,
                                    image_usage)) {
         why = "format-features";
         result = VK_ERROR_IMAGE_USAGE_NOT_SUPPORTED_KHR;
         goto refuse;
      }
      return VK_SUCCESS;
   }

   panvk_video_plan(&physical_device->video, ready_mask, &report);
   for (uint32_t i = 0; i < list->profileCount; i++) {
      const VkVideoProfileInfoKHR *profile = &list->pProfiles[i];

      if (panvk_video_is_encode_operation(profile->videoCodecOperation)) {
         enum panvk_video_enc_codec enc_codec;
         const char *enc_why = "reported";

         result = panvk_video_enc_profile_check(profile, &enc_codec, &enc_why);
         if (result != VK_SUCCESS) {
            why = enc_why;
            goto refuse;
         }

         enc_why = panvk_video_enc_profile_reported(
            &physical_device->video, enc_codec,
            ready_mask & PANVK_VIDEO_ENC_READY_BITS, physical_device->video.env_on);
         if (strcmp(enc_why, "reported") != 0) {
            why = enc_why;
            result = VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR;
            goto refuse;
         }
      } else {
         enum panvk_video_codec codec;

         result = panvk_video_profile_check(profile, &codec, &why);
         if (result != VK_SUCCESS)
            goto refuse;
         if (!report.rows[codec].reported) {
            why = report.rows[codec].reason;
            result = VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR;
            goto refuse;
         }
      }
   }

   return VK_SUCCESS;

refuse:
   if (reason != NULL)
      *reason = why;
   if (panvk_video_refusal_first(why)) {
      mesa_logw("panvk: image format query refused for video usage (object="
                "physical device 0x%p, field=usage, value=0x%x, flags=0x%x, "
                "profiles=%u, reason=%s, result=0x%x); later queries with this "
                "reason are counted",
                (const void *)physical_device, (unsigned)image_usage,
                (unsigned)image_flags,
                list ? (unsigned)list->profileCount : 0u, why,
                (unsigned)result);
   }
   return result;
}

/* ------------------------------------------------------------------ */
/* 5. 拒绝的日志                                                       */
/* ------------------------------------------------------------------ */

/* 拒绝原因的分类：同一类只写第一次全文，之后只计数。原因是 panvk_video_rules.h 的
 * 短词（"operation"、"codec"、"format"、"picture-layout"、"profile"、
 * "lib-not-ready"、"env-disabled"）、panvk_video_enc_rules.h 的短词
 * （"not-capable"、"node unavailable"、"switch-off"、"not ready"、
 * "disabled by RK_VK_VIDEO"）或公共层的报告计划短词（"node-unavailable"、
 * "10bit-output-not-ready"、"switch-off"），本文件另加几个查询自己的原因。 */
enum panvk_video_refusal {
   PANVK_VIDEO_REFUSAL_PROFILE_OPERATION = 0,
   PANVK_VIDEO_REFUSAL_PROFILE_CODEC,
   PANVK_VIDEO_REFUSAL_PROFILE_FORMAT,
   PANVK_VIDEO_REFUSAL_PROFILE_LAYOUT,
   PANVK_VIDEO_REFUSAL_PROFILE_OTHER,
   PANVK_VIDEO_REFUSAL_LIB_NOT_READY,
   PANVK_VIDEO_REFUSAL_OUTPUT_NOT_READY,
   PANVK_VIDEO_REFUSAL_NODE,
   PANVK_VIDEO_REFUSAL_SWITCH,
   PANVK_VIDEO_REFUSAL_ENV,
   PANVK_VIDEO_REFUSAL_USAGE,
   PANVK_VIDEO_REFUSAL_NO_PROFILE_LIST,
   PANVK_VIDEO_REFUSAL_FORMAT_MIX,
   /* 编码一侧：缺输出结构、质量级别不在范围内、编码操作不可用 */
   PANVK_VIDEO_REFUSAL_ENC_STRUCT,
   PANVK_VIDEO_REFUSAL_ENC_QUALITY,
   PANVK_VIDEO_REFUSAL_ENC_CAPABILITY,
   PANVK_VIDEO_REFUSAL_COUNT,
};

static enum panvk_video_refusal
panvk_video_refusal_kind(const char *reason)
{
   if (reason == NULL)
      return PANVK_VIDEO_REFUSAL_PROFILE_CODEC;
   if (strcmp(reason, "operation") == 0)
      return PANVK_VIDEO_REFUSAL_PROFILE_OPERATION;
   if (strcmp(reason, "codec") == 0)
      return PANVK_VIDEO_REFUSAL_PROFILE_CODEC;
   if (strcmp(reason, "format") == 0)
      return PANVK_VIDEO_REFUSAL_PROFILE_FORMAT;
   if (strcmp(reason, "picture-layout") == 0)
      return PANVK_VIDEO_REFUSAL_PROFILE_LAYOUT;
   if (strcmp(reason, "lib-not-ready") == 0)
      return PANVK_VIDEO_REFUSAL_LIB_NOT_READY;
   if (strcmp(reason, "10bit-output-not-ready") == 0)
      return PANVK_VIDEO_REFUSAL_OUTPUT_NOT_READY;
   if (strcmp(reason, "node-unavailable") == 0 ||
       strcmp(reason, "node unavailable") == 0)
      return PANVK_VIDEO_REFUSAL_NODE;
   if (strcmp(reason, "switch-off") == 0)
      return PANVK_VIDEO_REFUSAL_SWITCH;
   if (strcmp(reason, "env-disabled") == 0 ||
       strcmp(reason, "disabled by RK_VK_VIDEO") == 0)
      return PANVK_VIDEO_REFUSAL_ENV;
   if (strcmp(reason, "encode-usage") == 0 ||
       strcmp(reason, "encode-dst") == 0 ||
       strcmp(reason, "no-video-usage") == 0 ||
       strcmp(reason, "dpb-with-others") == 0 ||
       strcmp(reason, "dpb-multi-profile") == 0 ||
       strcmp(reason, "format-features") == 0)
      return PANVK_VIDEO_REFUSAL_USAGE;
   if (strcmp(reason, "no-profile-list") == 0)
      return PANVK_VIDEO_REFUSAL_NO_PROFILE_LIST;
   if (strcmp(reason, "format-mix") == 0)
      return PANVK_VIDEO_REFUSAL_FORMAT_MIX;
   if (strcmp(reason, "missing-encode-caps") == 0 ||
       strcmp(reason, "missing-codec-caps") == 0 ||
       strcmp(reason, "missing-quality-props") == 0 ||
       strcmp(reason, "no-profile") == 0)
      return PANVK_VIDEO_REFUSAL_ENC_STRUCT;
   if (strcmp(reason, "quality-level") == 0)
      return PANVK_VIDEO_REFUSAL_ENC_QUALITY;
   if (strcmp(reason, "not-capable") == 0 || strcmp(reason, "not ready") == 0)
      return PANVK_VIDEO_REFUSAL_ENC_CAPABILITY;
   return PANVK_VIDEO_REFUSAL_PROFILE_OTHER;
}

/* 这一类原因是不是第一次出现。查询可以从多个线程同时来，计数用原子加。 */
static bool
panvk_video_refusal_first(const char *reason)
{
   static uint32_t counts[PANVK_VIDEO_REFUSAL_COUNT];

   return p_atomic_inc_return(&counts[panvk_video_refusal_kind(reason)]) == 1;
}

/* ------------------------------------------------------------------ */
/* 6. 入口                                                             */
/* ------------------------------------------------------------------ */

VKAPI_ATTR VkResult VKAPI_CALL
panvk_GetPhysicalDeviceVideoCapabilitiesKHR(
   VkPhysicalDevice physicalDevice, const VkVideoProfileInfoKHR *pVideoProfile,
   VkVideoCapabilitiesKHR *pCapabilities)
{
   VK_FROM_HANDLE(panvk_physical_device, physical_device, physicalDevice);
   const char *reason = "reported";
   VkResult result;

   /* 编码的操作走编码的规则（pNext 上要有编码的两个能力结构），其余走解码的规则；
    * 两条规则各自按操作判定，分派只看操作是哪一类。 */
   if (panvk_video_is_encode_operation(pVideoProfile->videoCodecOperation)) {
      result = panvk_video_enc_capabilities(
         &physical_device->video, PANVK_VIDEO_READY_MASK, pVideoProfile,
         pCapabilities, &reason);
   } else {
      result = panvk_video_capabilities(&physical_device->video,
                                        PANVK_VIDEO_READY_MASK, pVideoProfile,
                                        pCapabilities, &reason);
   }

   if (result != VK_SUCCESS && panvk_video_refusal_first(reason)) {
      mesa_logw("panvk: video capability query refused (object=physical device "
                "0x%p, field=video profile, codecOperation=0x%x, reason=%s, "
                "result=0x%x, " PANVK_VIDEO_ENC_FACTS_LOG "); later queries with "
                "this reason are counted",
                (void *)physical_device,
                pVideoProfile ? (unsigned)pVideoProfile->videoCodecOperation : 0u,
                reason, (unsigned)result,
                PANVK_VIDEO_ENC_FACTS_ARGS(&physical_device->video));
   }

   return result;
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_GetPhysicalDeviceVideoFormatPropertiesKHR(
   VkPhysicalDevice physicalDevice,
   const VkPhysicalDeviceVideoFormatInfoKHR *pVideoFormatInfo,
   uint32_t *pVideoFormatPropertyCount,
   VkVideoFormatPropertiesKHR *pVideoFormatProperties)
{
   VK_FROM_HANDLE(panvk_physical_device, physical_device, physicalDevice);
   const VkVideoProfileListInfoKHR *list = (const VkVideoProfileListInfoKHR *)
      panvk_video_find_struct(pVideoFormatInfo->pNext,
                              VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR);
   const VkImageUsageFlags image_usage = pVideoFormatInfo->imageUsage;
   const char *reason = "reported";
   VkFormat format = VK_FORMAT_UNDEFINED;
   VkResult refused = VK_SUCCESS;
   VkResult result;

   enum panvk_video_format_list_status status = panvk_video_formats_for_profiles(
      &physical_device->video, PANVK_VIDEO_READY_MASK,
      list ? list->pProfiles : NULL, list ? list->profileCount : 0, image_usage,
      &format, &refused, &reason);

   switch (status) {
   case PANVK_VIDEO_FORMAT_LIST_USAGE_REFUSED:
      result = VK_ERROR_IMAGE_USAGE_NOT_SUPPORTED_KHR;
      break;
   case PANVK_VIDEO_FORMAT_LIST_REFUSED:
      result = refused;
      break;
   default:
      result = VK_SUCCESS;
      break;
   }

   if (result != VK_SUCCESS && panvk_video_refusal_first(reason)) {
      mesa_logw("panvk: video format query refused (object=physical device 0x%p, "
                "field=imageUsage, value=0x%x, profiles=%u, reason=%s, "
                "result=0x%x, " PANVK_VIDEO_ENC_FACTS_LOG "); later queries with "
                "this reason are counted",
                (void *)physical_device, (unsigned)image_usage,
                list ? (unsigned)list->profileCount : 0u, reason,
                (unsigned)result,
                PANVK_VIDEO_ENC_FACTS_ARGS(&physical_device->video));
   } else if (result == VK_SUCCESS && status != PANVK_VIDEO_FORMAT_LIST_OK &&
              panvk_video_refusal_first(reason)) {
      mesa_logw("panvk: video format query returns no formats (object=physical "
                "device 0x%p, field=imageUsage, value=0x%x, profiles=%u, "
                "reason=%s, " PANVK_VIDEO_ENC_FACTS_LOG "); later queries with "
                "this reason are counted",
                (void *)physical_device, (unsigned)image_usage,
                list ? (unsigned)list->profileCount : 0u, reason,
                PANVK_VIDEO_ENC_FACTS_ARGS(&physical_device->video));
   }

   VK_OUTARRAY_MAKE_TYPED(VkVideoFormatPropertiesKHR, out, pVideoFormatProperties,
                          pVideoFormatPropertyCount);

   if (status == PANVK_VIDEO_FORMAT_LIST_OK) {
      vk_outarray_append_typed(VkVideoFormatPropertiesKHR, &out, props) {
         panvk_video_format_entry(format, image_usage, props);
      }
   }

   /* 拒绝与"0 个格式"的返回码在上面算好；写成功的查询才取输出数组的状态
    * （应用给的数组不够时是 VK_INCOMPLETE）。 */
   {
      VkResult out_status = vk_outarray_status(&out);

      return result != VK_SUCCESS ? result : out_status;
   }
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_GetPhysicalDeviceVideoEncodeQualityLevelPropertiesKHR(
   VkPhysicalDevice physicalDevice,
   const VkPhysicalDeviceVideoEncodeQualityLevelInfoKHR *pQualityLevelInfo,
   VkVideoEncodeQualityLevelPropertiesKHR *pQualityLevelProperties)
{
   VK_FROM_HANDLE(panvk_physical_device, physical_device, physicalDevice);
   const char *reason = "reported";
   VkResult result = panvk_video_enc_quality_level_properties(
      &physical_device->video, PANVK_VIDEO_READY_MASK, pQualityLevelInfo,
      pQualityLevelProperties, &reason);

   if (result != VK_SUCCESS && panvk_video_refusal_first(reason)) {
      const VkVideoProfileInfoKHR *profile =
         pQualityLevelInfo != NULL ? pQualityLevelInfo->pVideoProfile : NULL;

      mesa_logw("panvk: video encode quality level query refused (object="
                "physical device 0x%p, field=qualityLevel, value=%u, "
                "codecOperation=0x%x, reason=%s, result=0x%x, " PANVK_VIDEO_ENC_FACTS_LOG
                "); later queries with this reason are counted",
                (void *)physical_device,
                pQualityLevelInfo ? (unsigned)pQualityLevelInfo->qualityLevel : 0u,
                profile ? (unsigned)profile->videoCodecOperation : 0u, reason,
                (unsigned)result,
                PANVK_VIDEO_ENC_FACTS_ARGS(&physical_device->video));
   }

   return result;
}

