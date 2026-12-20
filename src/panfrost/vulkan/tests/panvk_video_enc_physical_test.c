/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * Vulkan 视频编码的物理设备一侧单测（panvk_video_physical.c 的编码部分、
 * panvk_physical_device.c 的编码队列族属性与三个视频查询入口）。
 *
 * 输入取真实值：
 *   - 视频事实用开发板实测的一套（节点映射 VDPU381=1 VDPU981=2 VEPU580=3、版本 2
 *     回填 104 字节、VideoEnable = 1、Running = 1、四个开关全开），另用编码开关关、
 *     没有 VEPU580 节点、0xE08 读失败、在运行位 0、RK_VK_VIDEO = 0 各一套；
 *   - profile 链按 FFmpeg 的 vulkan_encode.c 与一致性测试 vktVideoCapabilitiesTests
 *     的写法组织（VkVideoEncodeUsageInfoKHR 加编码专用结构）；
 *   - 枚举的"无""未定"取值各输入一遍：VK_VIDEO_CODEC_OPERATION_NONE_KHR、
 *     STD_VIDEO_H264_PROFILE_IDC_INVALID、VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DEFAULT_KHR
 *     （质量级别的首选模式）；
 *   - 能力的期望值与 panvk_video_enc_rules.h 相同，
 *     H.264 的 stdSyntaxFlags 另按 profile 收窄（66 去掉 0x1000 与 0x200、77 去掉
 *     0x200、100 全留）。
 *
 * 格式特性里的视频位（第 6 节）：NV12 与 P010 按就绪位与事实带解码、编码各两位，
 * 非视频格式不带；设备入口的新旧两个结构都核。
 *
 * 编码就绪位是编译期常量（现在是 0），设备入口因此按"两位都不置"运行一遍：扩展表、
 * 特性、队列族数与属性都与起点相同，编码查询一律拒绝。纯函数与内部门槛函数带就绪位
 * 入参，单测按 0、只有 H.264、两个都就绪三档传值，后续置位时这里不用改。
 */
// 文档：VID-VKV-DEC、VID-VKV-ENC

#include "genxml/gen_macros.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/glsl_types.h"
#include "panvk_entrypoints.h"
#include "panvk_offline.h"

#include "panvk_video.h"
#include "panvk_video_enc_rules.h"
#include "panvk_video_rules.h"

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

/* 开发板实测的节点映射与 0xE08 读数、四开关全开（与 panvk_video_enc_rules_test
 * 同一套）。 */
static struct panvk_video_facts
board_facts(void)
{
   struct panvk_video_facts facts;

   memset(&facts, 0, sizeof(facts));
   facts.node_ordinal[VCORE_C_UNIT_VDPU381 - 1] = 1;
   facts.node_ordinal[VCORE_C_UNIT_VDPU981 - 1] = 2;
   facts.node_ordinal[VCORE_C_UNIT_VEPU580 - 1] = 3;
   facts.nodes_read = 1;
   facts.nodes_queried = 3;
   for (unsigned i = 0; i < PANVK_VIDEO_SWITCH_COUNT; i++) {
      facts.sw[i].kind = PANVK_VIDEO_SWITCH_ON;
      facts.sw[i].value = 1;
   }
   facts.e08_ok = 1;
   facts.e08_size = 104;
   facts.e08_version = 2;
   facts.e08_nodes = 5;
   facts.e08_video_enable = 1;
   facts.e08_running = 1;
   facts.e08_backfill = 104;
   facts.env_on = 1;
   facts.env_known = 1;
   return facts;
}

/* ---------------------------------------------------------------- */
/* profile 与能力链的存放处                                          */
/* ---------------------------------------------------------------- */

struct profile_chain {
   VkVideoProfileInfoKHR info;
   VkVideoEncodeUsageInfoKHR usage;
   union {
      VkVideoEncodeH264ProfileInfoKHR h264;
      VkVideoEncodeH265ProfileInfoKHR h265;
      VkVideoDecodeH264ProfileInfoKHR dec_h264;
   } codec;
};

static void
profile_base(struct profile_chain *chain, VkVideoCodecOperationFlagBitsKHR op)
{
   memset(chain, 0, sizeof(*chain));
   chain->info.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
   chain->info.videoCodecOperation = op;
   chain->info.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
   chain->info.lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
   chain->info.chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
   chain->usage.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_USAGE_INFO_KHR;
   chain->usage.videoUsageHints = VK_VIDEO_ENCODE_USAGE_DEFAULT_KHR;
   chain->usage.videoContentHints = VK_VIDEO_ENCODE_CONTENT_DEFAULT_KHR;
   chain->usage.tuningMode = VK_VIDEO_ENCODE_TUNING_MODE_DEFAULT_KHR;
   chain->info.pNext = &chain->usage;
}

static void
profile_h264(struct profile_chain *chain, StdVideoH264ProfileIdc idc)
{
   profile_base(chain, VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR);
   chain->codec.h264.sType =
      VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_PROFILE_INFO_KHR;
   chain->codec.h264.stdProfileIdc = idc;
   chain->usage.pNext = &chain->codec.h264;
}

static void
profile_h264_10bit(struct profile_chain *chain, StdVideoH264ProfileIdc idc)
{
   profile_h264(chain, idc);
   chain->info.lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR;
   chain->info.chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR;
}

static void
profile_h265(struct profile_chain *chain, StdVideoH265ProfileIdc idc)
{
   profile_base(chain, VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR);
   chain->codec.h265.sType =
      VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_PROFILE_INFO_KHR;
   chain->codec.h265.stdProfileIdc = idc;
   chain->usage.pNext = &chain->codec.h265;
}

/* 解码的 H.264 profile：编码的规则不受理它（操作不支持）。 */
static void
profile_decode_h264(struct profile_chain *chain)
{
   memset(chain, 0, sizeof(*chain));
   chain->info.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
   chain->info.videoCodecOperation = VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR;
   chain->info.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
   chain->info.lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
   chain->info.chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
   chain->codec.dec_h264.sType =
      VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PROFILE_INFO_KHR;
   chain->codec.dec_h264.stdProfileIdc = STD_VIDEO_H264_PROFILE_IDC_MAIN;
   chain->codec.dec_h264.pictureLayout =
      VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR;
   chain->info.pNext = &chain->codec.dec_h264;
}

/* 能力的输出：主结构加 pNext 上编码与格式专用的能力结构。 */
struct caps_chain {
   VkVideoCapabilitiesKHR caps;
   VkVideoEncodeCapabilitiesKHR enc;
   union {
      VkVideoEncodeH264CapabilitiesKHR h264;
      VkVideoEncodeH265CapabilitiesKHR h265;
   } codec;
};

/* 按格式填 pNext 上的能力结构；have_enc 与 have_codec 为假时链上少那一项，供"缺
 * 结构"两例用。 */
static void
caps_chain_init(struct caps_chain *chain, enum panvk_video_enc_codec codec,
                bool have_enc, bool have_codec)
{
   memset(chain, 0, sizeof(*chain));
   chain->caps.sType = VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR;
   chain->enc.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_CAPABILITIES_KHR;

   if (codec == PANVK_VIDEO_ENC_CODEC_H264)
      chain->codec.h264.sType =
         VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_CAPABILITIES_KHR;
   else
      chain->codec.h265.sType =
         VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_CAPABILITIES_KHR;

   if (have_codec)
      chain->enc.pNext = &chain->codec;
   if (have_enc)
      chain->caps.pNext = &chain->enc;
   else if (have_codec)
      chain->caps.pNext = &chain->codec;
}

struct quality_chain {
   VkVideoEncodeQualityLevelPropertiesKHR props;
   union {
      VkVideoEncodeH264QualityLevelPropertiesKHR h264;
      VkVideoEncodeH265QualityLevelPropertiesKHR h265;
   } codec;
};

static void
quality_chain_init(struct quality_chain *chain, enum panvk_video_enc_codec codec,
                   bool have_props)
{
   memset(chain, 0, sizeof(*chain));
   chain->props.sType =
      VK_STRUCTURE_TYPE_VIDEO_ENCODE_QUALITY_LEVEL_PROPERTIES_KHR;
   if (!have_props)
      return;

   if (codec == PANVK_VIDEO_ENC_CODEC_H264) {
      chain->codec.h264.sType =
         VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_QUALITY_LEVEL_PROPERTIES_KHR;
      chain->props.pNext = &chain->codec.h264;
   } else {
      chain->codec.h265.sType =
         VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_QUALITY_LEVEL_PROPERTIES_KHR;
      chain->props.pNext = &chain->codec.h265;
   }
}

/* ---------------------------------------------------------------- */
/* 1. 编码报告集与编解码操作位                                        */
/* ---------------------------------------------------------------- */

static void
test_enc_reported_codecs(void)
{
   struct panvk_video_facts facts = board_facts();

   /* 就绪位全 0：一个编码格式都不报，与没有编码代码的设备相同。 */
   CHECK(panvk_video_enc_reported_codecs(&facts, 0) == 0,
         "ready 0 still reports encode codecs");

   /* 只有 H.264 就绪、两个都就绪。 */
   CHECK(panvk_video_enc_reported_codecs(
            &facts, PANVK_VIDEO_CODEC_ENC_H264) == PANVK_VIDEO_CODEC_ENC_H264,
         "H.264-only ready mask reports other encode rows");
   CHECK(panvk_video_enc_reported_codecs(
            &facts, PANVK_VIDEO_CODEC_ENC_H264 | PANVK_VIDEO_CODEC_ENC_H265) ==
            (PANVK_VIDEO_CODEC_ENC_H264 | PANVK_VIDEO_CODEC_ENC_H265),
         "both-ready does not report both encode rows");

   /* 编码开关关（VideoEncodeHevc = 0）：只报 H.264。 */
   facts.sw[PANVK_VIDEO_ENC_SWITCH_IDX_HEVC].kind = PANVK_VIDEO_ENC_SWITCH_KIND_OFF;
   facts.sw[PANVK_VIDEO_ENC_SWITCH_IDX_HEVC].value = 0;
   CHECK(panvk_video_enc_reported_codecs(
            &facts, PANVK_VIDEO_CODEC_ENC_H264 | PANVK_VIDEO_CODEC_ENC_H265) ==
            PANVK_VIDEO_CODEC_ENC_H264,
         "H.265 switch off still reports the H.265 row");

   /* 没有 VEPU580 节点、0xE08 读失败、视频位 0、在运行位 0、RK_VK_VIDEO = 0。 */
   {
      struct panvk_video_facts no_node = board_facts();
      struct panvk_video_facts no_e08 = board_facts();
      struct panvk_video_facts no_video = board_facts();
      struct panvk_video_facts not_running = board_facts();
      struct panvk_video_facts no_env = board_facts();
      const uint32_t both = PANVK_VIDEO_CODEC_ENC_H264 |
                            PANVK_VIDEO_CODEC_ENC_H265;

      no_node.node_ordinal[VCORE_C_UNIT_VEPU580 - 1] = 0;
      CHECK(panvk_video_enc_reported_codecs(&no_node, both) == 0,
            "facts without the VEPU580 node still report encode codecs");

      no_e08.e08_ok = 0;
      CHECK(panvk_video_enc_reported_codecs(&no_e08, both) == 0,
            "unreadable 0xE08 still reports encode codecs");

      no_video.e08_video_enable = 0;
      CHECK(panvk_video_enc_reported_codecs(&no_video, both) == 0,
            "video disabled still reports encode codecs");

      not_running.e08_running = 0;
      CHECK(panvk_video_enc_reported_codecs(&not_running, both) == 0,
            "not running still reports encode codecs");

      no_env.env_on = 0;
      CHECK(panvk_video_enc_reported_codecs(&no_env, both) == 0,
            "RK_VK_VIDEO=0 still reports encode codecs");
   }
}

static void
test_enc_codec_operations(void)
{
   CHECK(panvk_video_codec_operations(0) == 0,
         "0 bits still report codec operations");
   CHECK(panvk_video_codec_operations(PANVK_VIDEO_CODEC_ENC_H264) ==
            VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR,
         "H.264 encode bit maps to 0x%x",
         (unsigned)panvk_video_codec_operations(PANVK_VIDEO_CODEC_ENC_H264));
   CHECK(panvk_video_codec_operations(PANVK_VIDEO_CODEC_ENC_H265) ==
            VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR,
         "H.265 encode bit maps to 0x%x",
         (unsigned)panvk_video_codec_operations(PANVK_VIDEO_CODEC_ENC_H265));
   CHECK(panvk_video_codec_operations(PANVK_VIDEO_CODEC_ENC_H264 |
                                      PANVK_VIDEO_CODEC_ENC_H265) ==
            (VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR |
             VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR),
         "both encode bits map to 0x%x",
         (unsigned)panvk_video_codec_operations(PANVK_VIDEO_CODEC_ENC_H264 |
                                                PANVK_VIDEO_CODEC_ENC_H265));
}

/* ---------------------------------------------------------------- */
/* 2. 编码能力                                                        */
/* ---------------------------------------------------------------- */

static void
check_caps_common(const struct caps_chain *chain, uint32_t access_granularity)
{
   CHECK(chain->caps.minCodedExtent.width == 64 &&
            chain->caps.minCodedExtent.height == 64,
         "minCodedExtent is %ux%u, want 64x64", chain->caps.minCodedExtent.width,
         chain->caps.minCodedExtent.height);
   CHECK(chain->caps.maxCodedExtent.width == 4096 &&
            chain->caps.maxCodedExtent.height == 2304,
         "maxCodedExtent is %ux%u, want 4096x2304",
         chain->caps.maxCodedExtent.width, chain->caps.maxCodedExtent.height);
   CHECK(chain->caps.pictureAccessGranularity.width == access_granularity &&
            chain->caps.pictureAccessGranularity.height == access_granularity,
         "pictureAccessGranularity is %ux%u, want %ux%u",
         chain->caps.pictureAccessGranularity.width,
         chain->caps.pictureAccessGranularity.height, access_granularity,
         access_granularity);
   CHECK(chain->caps.minBitstreamBufferOffsetAlignment == 8 &&
            chain->caps.minBitstreamBufferSizeAlignment == 8,
         "bitstream alignments are %llu/%llu, want 8/8",
         (unsigned long long)chain->caps.minBitstreamBufferOffsetAlignment,
         (unsigned long long)chain->caps.minBitstreamBufferSizeAlignment);
   /* FFmpeg 的 Vulkan 编码器每帧占一个 DPB 槽，async_depth 取缺省 2 时同时占住
    * 4 个（libavcodec/vulkan_encode.c 的 vulkan_encode_issue，找不到空槽时
    * av_assert0 结束进程），报出的槽数不能少于 4。 */
   CHECK(chain->caps.maxDpbSlots == PANVK_VIDEO_ENC_MAX_DPB_SLOTS &&
            chain->caps.maxDpbSlots >= 4 &&
            chain->caps.maxActiveReferencePictures == 1,
         "DPB is %u slots / %u refs, want %u / 1", chain->caps.maxDpbSlots,
         chain->caps.maxActiveReferencePictures,
         (unsigned)PANVK_VIDEO_ENC_MAX_DPB_SLOTS);
   CHECK(chain->caps.flags == 0, "capability flags are 0x%x, want 0",
         (unsigned)chain->caps.flags);

   CHECK(chain->enc.flags ==
            (VK_VIDEO_ENCODE_CAPABILITY_PRECEDING_EXTERNALLY_ENCODED_BYTES_BIT_KHR |
             VK_VIDEO_ENCODE_CAPABILITY_INSUFFICIENT_BITSTREAM_BUFFER_RANGE_DETECTION_BIT_KHR),
         "encode capability flags are 0x%x", (unsigned)chain->enc.flags);
   CHECK(chain->enc.rateControlModes ==
            (VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR |
             VK_VIDEO_ENCODE_RATE_CONTROL_MODE_CBR_BIT_KHR |
             VK_VIDEO_ENCODE_RATE_CONTROL_MODE_VBR_BIT_KHR),
         "rateControlModes are 0x%x", (unsigned)chain->enc.rateControlModes);
   CHECK(chain->enc.maxRateControlLayers == 1,
         "maxRateControlLayers is %u, want 1", chain->enc.maxRateControlLayers);
   CHECK(chain->enc.maxBitrate == 800000000ull,
         "maxBitrate is %llu, want 800,000,000",
         (unsigned long long)chain->enc.maxBitrate);
   CHECK(chain->enc.maxQualityLevels == 1, "maxQualityLevels is %u, want 1",
         chain->enc.maxQualityLevels);
   CHECK(chain->enc.encodeInputPictureGranularity.width == access_granularity &&
            chain->enc.encodeInputPictureGranularity.height == access_granularity,
         "encodeInputPictureGranularity is %ux%u",
         chain->enc.encodeInputPictureGranularity.width,
         chain->enc.encodeInputPictureGranularity.height);
   CHECK(chain->enc.supportedEncodeFeedbackFlags ==
            (VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BUFFER_OFFSET_BIT_KHR |
             VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BYTES_WRITTEN_BIT_KHR |
             VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_HAS_OVERRIDES_BIT_KHR),
         "supportedEncodeFeedbackFlags are 0x%x",
         (unsigned)chain->enc.supportedEncodeFeedbackFlags);
}

static void
test_capabilities_h264(void)
{
   struct panvk_video_facts facts = board_facts();
   const uint32_t ready = PANVK_VIDEO_CODEC_ENC_H264;
   struct profile_chain profile;
   struct caps_chain chain;
   const char *reason = NULL;
   VkResult result;

   /* 就绪位全 0：不报，返回 CODEC_NOT_SUPPORTED，原因是 not ready。 */
   profile_h264(&profile, STD_VIDEO_H264_PROFILE_IDC_HIGH);
   caps_chain_init(&chain, PANVK_VIDEO_ENC_CODEC_H264, true, true);
   result = panvk_video_enc_capabilities(&facts, 0, &profile.info, &chain.caps,
                                         &reason);
   CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
         "ready 0 returned 0x%x, want CODEC_NOT_SUPPORTED", (unsigned)result);
   CHECK(reason != NULL && strcmp(reason, "not ready") == 0,
         "ready 0 reason is %s, want not ready", reason ? reason : "(null)");

   /* High（100）：数值照规则表，两位 stdSyntaxFlags 都留。 */
   caps_chain_init(&chain, PANVK_VIDEO_ENC_CODEC_H264, true, true);
   result = panvk_video_enc_capabilities(&facts, ready, &profile.info,
                                         &chain.caps, &reason);
   CHECK(result == VK_SUCCESS, "H.264 High capabilities returned 0x%x",
         (unsigned)result);
   if (result == VK_SUCCESS) {
      check_caps_common(&chain, 16);
      CHECK(strcmp(chain.caps.stdHeaderVersion.extensionName,
                   VK_STD_VULKAN_VIDEO_CODEC_H264_ENCODE_EXTENSION_NAME) == 0,
            "H.264 std header name is %s",
            chain.caps.stdHeaderVersion.extensionName);
      CHECK(chain.caps.stdHeaderVersion.specVersion ==
               VK_STD_VULKAN_VIDEO_CODEC_H264_ENCODE_SPEC_VERSION,
            "H.264 std header version is %u",
            chain.caps.stdHeaderVersion.specVersion);
      CHECK(chain.codec.h264.maxLevelIdc == STD_VIDEO_H264_LEVEL_IDC_5_2,
            "H.264 maxLevelIdc is %u, want 5.2",
            (unsigned)chain.codec.h264.maxLevelIdc);
      CHECK(chain.codec.h264.maxSliceCount == 1,
            "H.264 maxSliceCount is %u, want 1",
            chain.codec.h264.maxSliceCount);
      CHECK(chain.codec.h264.maxPPictureL0ReferenceCount == 1 &&
               chain.codec.h264.maxBPictureL0ReferenceCount == 0 &&
               chain.codec.h264.maxL1ReferenceCount == 0 &&
               chain.codec.h264.maxTemporalLayerCount == 1,
            "H.264 reference counts are %u/%u/%u/%u, want 1/0/0/1",
            chain.codec.h264.maxPPictureL0ReferenceCount,
            chain.codec.h264.maxBPictureL0ReferenceCount,
            chain.codec.h264.maxL1ReferenceCount,
            chain.codec.h264.maxTemporalLayerCount);
      CHECK(chain.codec.h264.minQp == 0 && chain.codec.h264.maxQp == 51,
            "H.264 QP range is %d..%d, want 0..51", chain.codec.h264.minQp,
            chain.codec.h264.maxQp);
      CHECK(chain.codec.h264.flags ==
               VK_VIDEO_ENCODE_H264_CAPABILITY_PER_PICTURE_TYPE_MIN_MAX_QP_BIT_KHR,
            "H.264 flags are 0x%x, want PER_PICTURE_TYPE_MIN_MAX_QP",
            (unsigned)chain.codec.h264.flags);
      /* High：CABAC 与变换 8x8 都收，常量照规则表的原值。 */
      CHECK(chain.codec.h264.stdSyntaxFlags ==
               PANVK_VIDEO_ENC_H264_STD_SYNTAX_FLAGS,
            "H.264 High stdSyntaxFlags are 0x%x, want 0x%x",
            (unsigned)chain.codec.h264.stdSyntaxFlags,
            (unsigned)PANVK_VIDEO_ENC_H264_STD_SYNTAX_FLAGS);
   }

   /* Main（77）：变换 8x8 不被 venc_h264_ext_ps 收，清掉 0x200。 */
   profile_h264(&profile, STD_VIDEO_H264_PROFILE_IDC_MAIN);
   caps_chain_init(&chain, PANVK_VIDEO_ENC_CODEC_H264, true, true);
   result = panvk_video_enc_capabilities(&facts, ready, &profile.info,
                                         &chain.caps, &reason);
   CHECK(result == VK_SUCCESS, "H.264 Main capabilities returned 0x%x",
         (unsigned)result);
   if (result == VK_SUCCESS) {
      CHECK(chain.codec.h264.stdSyntaxFlags ==
               (PANVK_VIDEO_ENC_H264_STD_SYNTAX_FLAGS & ~0x00000200u),
            "H.264 Main stdSyntaxFlags are 0x%x, want 0x%x",
            (unsigned)chain.codec.h264.stdSyntaxFlags,
            (unsigned)(PANVK_VIDEO_ENC_H264_STD_SYNTAX_FLAGS & ~0x00000200u));
   }

   /* Constrained Baseline（66）：CABAC 与变换 8x8 都不被收，清掉 0x1000 与 0x200。 */
   profile_h264(&profile, STD_VIDEO_H264_PROFILE_IDC_BASELINE);
   caps_chain_init(&chain, PANVK_VIDEO_ENC_CODEC_H264, true, true);
   result = panvk_video_enc_capabilities(&facts, ready, &profile.info,
                                         &chain.caps, &reason);
   CHECK(result == VK_SUCCESS, "H.264 Baseline capabilities returned 0x%x",
         (unsigned)result);
   if (result == VK_SUCCESS) {
      CHECK(chain.codec.h264.stdSyntaxFlags ==
               (PANVK_VIDEO_ENC_H264_STD_SYNTAX_FLAGS & ~0x00001200u),
            "H.264 Baseline stdSyntaxFlags are 0x%x, want 0x%x",
            (unsigned)chain.codec.h264.stdSyntaxFlags,
            (unsigned)(PANVK_VIDEO_ENC_H264_STD_SYNTAX_FLAGS & ~0x00001200u));
   }
}

static void
test_capabilities_h265(void)
{
   struct panvk_video_facts facts = board_facts();
   const uint32_t ready = PANVK_VIDEO_CODEC_ENC_H264 | PANVK_VIDEO_CODEC_ENC_H265;
   struct profile_chain profile;
   struct caps_chain chain;
   VkResult result;

   profile_h265(&profile, STD_VIDEO_H265_PROFILE_IDC_MAIN);
   caps_chain_init(&chain, PANVK_VIDEO_ENC_CODEC_H265, true, true);
   result = panvk_video_enc_capabilities(&facts, ready, &profile.info,
                                         &chain.caps, NULL);
   CHECK(result == VK_SUCCESS, "H.265 capabilities returned 0x%x",
         (unsigned)result);
   if (result == VK_SUCCESS) {
      check_caps_common(&chain, 64);
      CHECK(strcmp(chain.caps.stdHeaderVersion.extensionName,
                   VK_STD_VULKAN_VIDEO_CODEC_H265_ENCODE_EXTENSION_NAME) == 0,
            "H.265 std header name is %s",
            chain.caps.stdHeaderVersion.extensionName);
      CHECK(chain.codec.h265.maxLevelIdc == STD_VIDEO_H265_LEVEL_IDC_6_0,
            "H.265 maxLevelIdc is %u, want 6.0",
            (unsigned)chain.codec.h265.maxLevelIdc);
      CHECK(chain.codec.h265.maxSliceSegmentCount == 1 &&
               chain.codec.h265.maxTiles.width == 1 &&
               chain.codec.h265.maxTiles.height == 1,
            "H.265 slices/tiles are %u / %ux%u, want 1 / 1x1",
            chain.codec.h265.maxSliceSegmentCount, chain.codec.h265.maxTiles.width,
            chain.codec.h265.maxTiles.height);
      CHECK(chain.codec.h265.ctbSizes == VK_VIDEO_ENCODE_H265_CTB_SIZE_64_BIT_KHR,
            "H.265 ctbSizes are 0x%x, want 64",
            (unsigned)chain.codec.h265.ctbSizes);
      CHECK(chain.codec.h265.transformBlockSizes == 0xfu,
            "H.265 transformBlockSizes are 0x%x, want 0xf",
            (unsigned)chain.codec.h265.transformBlockSizes);
      CHECK(chain.codec.h265.maxSubLayerCount == 1,
            "H.265 maxSubLayerCount is %u, want 1",
            chain.codec.h265.maxSubLayerCount);
      CHECK(chain.codec.h265.stdSyntaxFlags ==
               PANVK_VIDEO_ENC_H265_STD_SYNTAX_FLAGS,
            "H.265 stdSyntaxFlags are 0x%x, want 0x%x",
            (unsigned)chain.codec.h265.stdSyntaxFlags,
            (unsigned)PANVK_VIDEO_ENC_H265_STD_SYNTAX_FLAGS);
   }
}

static void
test_capabilities_refused(void)
{
   struct panvk_video_facts facts = board_facts();
   const uint32_t ready = PANVK_VIDEO_CODEC_ENC_H264 | PANVK_VIDEO_CODEC_ENC_H265;
   struct profile_chain profile;
   struct caps_chain chain;
   const char *reason = NULL;
   VkResult result;

   /* 缺 VkVideoEncodeCapabilitiesKHR：操作级的答案写不出来。 */
   profile_h264(&profile, STD_VIDEO_H264_PROFILE_IDC_MAIN);
   caps_chain_init(&chain, PANVK_VIDEO_ENC_CODEC_H264, false, true);
   reason = NULL;
   result = panvk_video_enc_capabilities(&facts, ready, &profile.info,
                                         &chain.caps, &reason);
   CHECK(result == VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR,
         "missing encode caps returned 0x%x, want OPERATION_NOT_SUPPORTED",
         (unsigned)result);
   CHECK(reason != NULL && strcmp(reason, "missing-encode-caps") == 0,
         "missing encode caps reason is %s", reason ? reason : "(null)");

   /* 缺格式的能力结构：格式级的答案写不出来。 */
   caps_chain_init(&chain, PANVK_VIDEO_ENC_CODEC_H264, true, false);
   reason = NULL;
   result = panvk_video_enc_capabilities(&facts, ready, &profile.info,
                                         &chain.caps, &reason);
   CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
         "missing codec caps returned 0x%x, want CODEC_NOT_SUPPORTED",
         (unsigned)result);
   CHECK(reason != NULL && strcmp(reason, "missing-codec-caps") == 0,
         "missing codec caps reason is %s", reason ? reason : "(null)");

   /* 10 位：本硬件只做 8 位（运行时对 profile 组合的约束先拒）。 */
   profile_h264_10bit(&profile, STD_VIDEO_H264_PROFILE_IDC_HIGH);
   caps_chain_init(&chain, PANVK_VIDEO_ENC_CODEC_H264, true, true);
   result = panvk_video_enc_capabilities(&facts, ready, &profile.info,
                                         &chain.caps, NULL);
   CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
         "10-bit profile returned 0x%x, want CODEC_NOT_SUPPORTED",
         (unsigned)result);

   /* 不收的 profile：H.265 Main 10。 */
   profile_h265(&profile, STD_VIDEO_H265_PROFILE_IDC_MAIN_10);
   caps_chain_init(&chain, PANVK_VIDEO_ENC_CODEC_H265, true, true);
   result = panvk_video_enc_capabilities(&facts, ready, &profile.info,
                                         &chain.caps, NULL);
   CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
         "H.265 Main 10 returned 0x%x, want CODEC_NOT_SUPPORTED",
         (unsigned)result);

   /* 枚举的未定取值：formatIdc INVALID、操作 NONE、解码 profile。 */
   profile_h264(&profile, STD_VIDEO_H264_PROFILE_IDC_INVALID);
   caps_chain_init(&chain, PANVK_VIDEO_ENC_CODEC_H264, true, true);
   result = panvk_video_enc_capabilities(&facts, ready, &profile.info,
                                         &chain.caps, NULL);
   CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
         "H.264 INVALID profile returned 0x%x", (unsigned)result);

   {
      struct profile_chain none;
      struct profile_chain dec;

      memset(&none, 0, sizeof(none));
      none.info.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
      none.info.videoCodecOperation = VK_VIDEO_CODEC_OPERATION_NONE_KHR;
      none.info.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
      none.info.lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
      none.info.chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
      caps_chain_init(&chain, PANVK_VIDEO_ENC_CODEC_H264, true, true);
      reason = NULL;
      result = panvk_video_enc_capabilities(&facts, ready, &none.info,
                                            &chain.caps, &reason);
      CHECK(result == VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR,
            "NONE operation returned 0x%x, want OPERATION_NOT_SUPPORTED",
            (unsigned)result);
      CHECK(reason != NULL && strcmp(reason, "operation") == 0,
            "NONE operation reason is %s", reason ? reason : "(null)");

      profile_decode_h264(&dec);
      caps_chain_init(&chain, PANVK_VIDEO_ENC_CODEC_H264, true, true);
      result = panvk_video_enc_capabilities(&facts, ready, &dec.info,
                                            &chain.caps, NULL);
      CHECK(result == VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR,
            "decode profile returned 0x%x, want OPERATION_NOT_SUPPORTED",
            (unsigned)result);
   }

   /* 门槛不成立：编码开关关，原因 switch-off。 */
   {
      struct panvk_video_facts no_sw = board_facts();

      no_sw.sw[PANVK_VIDEO_ENC_SWITCH_IDX_H264].kind =
         PANVK_VIDEO_ENC_SWITCH_KIND_OFF;
      no_sw.sw[PANVK_VIDEO_ENC_SWITCH_IDX_H264].value = 0;
      profile_h264(&profile, STD_VIDEO_H264_PROFILE_IDC_MAIN);
      caps_chain_init(&chain, PANVK_VIDEO_ENC_CODEC_H264, true, true);
      reason = NULL;
      result = panvk_video_enc_capabilities(&no_sw, ready, &profile.info,
                                            &chain.caps, &reason);
      CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
            "H.264 switch off returned 0x%x", (unsigned)result);
      CHECK(reason != NULL && strcmp(reason, "switch-off") == 0,
            "H.264 switch off reason is %s", reason ? reason : "(null)");
   }
}

/* ---------------------------------------------------------------- */
/* 3. 视频格式                                                        */
/* ---------------------------------------------------------------- */

static void
test_format_list(void)
{
   const uint32_t ready = PANVK_VIDEO_CODECS_READY |
                          PANVK_VIDEO_CODEC_ENC_H264 | PANVK_VIDEO_CODEC_ENC_H265;
   const uint32_t enc_ready = PANVK_VIDEO_CODEC_ENC_H264 |
                              PANVK_VIDEO_CODEC_ENC_H265;
   const VkImageUsageFlags src = VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR;
   const VkImageUsageFlags dpb = VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR;
   const VkImageUsageFlags dec_dst = VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR;
   struct panvk_video_facts facts = board_facts();
   struct profile_chain h264, h265, dec;
   VkFormat format = VK_FORMAT_UNDEFINED;
   const char *reason = NULL;
   VkResult result = VK_SUCCESS;

   /* 没有 profile 列表：0 个格式。 */
   CHECK(panvk_video_formats_for_profiles(&facts, ready, NULL, 0, src, &format,
                                          &result, &reason) ==
            PANVK_VIDEO_FORMAT_LIST_NO_PROFILE,
         "empty profile list is not NO_PROFILE");
   CHECK(reason != NULL && strcmp(reason, "no-profile-list") == 0,
         "empty profile list reason is %s", reason ? reason : "(null)");

   /* 一项编码 profile，编码输入：NV12。 */
   profile_h264(&h264, STD_VIDEO_H264_PROFILE_IDC_MAIN);
   format = VK_FORMAT_UNDEFINED;
   CHECK(panvk_video_formats_for_profiles(&facts, ready, &h264.info, 1, src,
                                          &format, &result, &reason) ==
            PANVK_VIDEO_FORMAT_LIST_OK,
         "single encode profile is not OK (reason %s)",
         reason ? reason : "(null)");
   CHECK(format == VK_FORMAT_G8_B8R8_2PLANE_420_UNORM,
         "encode input format is %d, want NV12", (int)format);

   /* H.264 与 H.265 两项编码 profile，编码输入：同一格式（NV12）。 */
   {
      VkVideoProfileInfoKHR two[2];

      profile_h264(&h264, STD_VIDEO_H264_PROFILE_IDC_HIGH);
      profile_h265(&h265, STD_VIDEO_H265_PROFILE_IDC_MAIN);
      two[0] = h264.info;
      two[1] = h265.info;
      format = VK_FORMAT_UNDEFINED;
      CHECK(panvk_video_formats_for_profiles(&facts, ready, two, 2, src, &format,
                                             &result, &reason) ==
               PANVK_VIDEO_FORMAT_LIST_OK,
            "two encode profiles are not OK (reason %s)",
            reason ? reason : "(null)");
      CHECK(format == VK_FORMAT_G8_B8R8_2PLANE_420_UNORM,
            "two encode profiles format is %d, want NV12", (int)format);

      /* 同一组 profile、编码 DPB：DPB 的层距按单一编码格式算，0 个格式。 */
      format = VK_FORMAT_UNDEFINED;
      CHECK(panvk_video_formats_for_profiles(&facts, ready, two, 2, dpb, &format,
                                             &result, &reason) ==
               PANVK_VIDEO_FORMAT_LIST_EMPTY,
            "two profiles with DPB is not EMPTY (reason %s)",
            reason ? reason : "(null)");
      CHECK(reason != NULL && strcmp(reason, "dpb-multi-profile") == 0,
            "two profiles with DPB reason is %s", reason ? reason : "(null)");

      /* 一项编码 profile、编码 DPB：NV12。 */
      format = VK_FORMAT_UNDEFINED;
      CHECK(panvk_video_formats_for_profiles(&facts, ready, &h264.info, 1, dpb,
                                             &format, &result, &reason) ==
               PANVK_VIDEO_FORMAT_LIST_OK,
            "single profile with DPB is not OK (reason %s)",
            reason ? reason : "(null)");
      CHECK(format == VK_FORMAT_G8_B8R8_2PLANE_420_UNORM,
            "DPB format is %d, want NV12", (int)format);
   }

   /* 编码与解码各一项，SRC|DECODE_DST：两边的格式相同，返回 NV12）。 */
   {
      VkVideoProfileInfoKHR two[2];

      profile_h264(&h264, STD_VIDEO_H264_PROFILE_IDC_MAIN);
      profile_decode_h264(&dec);
      two[0] = h264.info;
      two[1] = dec.info;
      format = VK_FORMAT_UNDEFINED;
      CHECK(panvk_video_formats_for_profiles(&facts, ready, two, 2,
                                             src | dec_dst, &format, &result,
                                             &reason) ==
               PANVK_VIDEO_FORMAT_LIST_OK,
            "encode plus decode profiles are not OK (reason %s)",
            reason ? reason : "(null)");
      CHECK(format == VK_FORMAT_G8_B8R8_2PLANE_420_UNORM,
            "encode plus decode format is %d, want NV12", (int)format);
   }

   /* 编码 DPB 与别的用途：0 个格式。 */
   profile_h264(&h264, STD_VIDEO_H264_PROFILE_IDC_MAIN);
   CHECK(panvk_video_formats_for_profiles(&facts, ready, &h264.info, 1,
                                          dpb | VK_IMAGE_USAGE_SAMPLED_BIT, &format,
                                          &result, &reason) ==
            PANVK_VIDEO_FORMAT_LIST_EMPTY,
         "DPB plus sampled is not EMPTY (reason %s)",
         reason ? reason : "(null)");
   CHECK(reason != NULL && strcmp(reason, "dpb-with-others") == 0,
         "DPB plus sampled reason is %s", reason ? reason : "(null)");

   /* 编码 DST：本硬件不收。 */
   CHECK(panvk_video_formats_for_profiles(
            &facts, ready, &h264.info, 1,
            VK_IMAGE_USAGE_VIDEO_ENCODE_DST_BIT_KHR, &format, &result,
            &reason) == PANVK_VIDEO_FORMAT_LIST_USAGE_REFUSED,
         "encode DST usage is not USAGE_REFUSED");
   CHECK(reason != NULL && strcmp(reason, "encode-dst") == 0,
         "encode DST reason is %s", reason ? reason : "(null)");

   /* 编码就绪位全 0：编码用途整个拒绝，与起点相同。 */
   CHECK(panvk_video_formats_for_profiles(&facts, PANVK_VIDEO_CODECS_READY,
                                          &h264.info, 1, src, &format, &result,
                                          &reason) ==
            PANVK_VIDEO_FORMAT_LIST_USAGE_REFUSED,
         "encode usage with ready 0 is not USAGE_REFUSED");
   CHECK(reason != NULL && strcmp(reason, "encode-usage") == 0,
         "encode usage with ready 0 reason is %s", reason ? reason : "(null)");

   /* 编码开关关：列出的编码 profile 不报，返回 CODEC_NOT_SUPPORTED。 */
   {
      struct panvk_video_facts no_sw = board_facts();

      no_sw.sw[PANVK_VIDEO_ENC_SWITCH_IDX_H264].kind =
         PANVK_VIDEO_ENC_SWITCH_KIND_OFF;
      no_sw.sw[PANVK_VIDEO_ENC_SWITCH_IDX_H264].value = 0;
      result = VK_SUCCESS;
      reason = NULL;
      CHECK(panvk_video_formats_for_profiles(&no_sw, ready, &h264.info, 1, src,
                                             &format, &result, &reason) ==
               PANVK_VIDEO_FORMAT_LIST_REFUSED,
            "H.264 switch off formats are not REFUSED");
      CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
            "H.264 switch off formats returned 0x%x", (unsigned)result);
      CHECK(reason != NULL && strcmp(reason, "switch-off") == 0,
            "H.264 switch off formats reason is %s", reason ? reason : "(null)");
   }

   /* 不受理的 profile（H.265 Main 10）：整个查询返回它的错误码。 */
   profile_h265(&h265, STD_VIDEO_H265_PROFILE_IDC_MAIN_10);
   result = VK_SUCCESS;
   CHECK(panvk_video_formats_for_profiles(&facts, ready, &h265.info, 1, src,
                                          &format, &result, &reason) ==
            PANVK_VIDEO_FORMAT_LIST_REFUSED,
         "H.265 Main 10 formats are not REFUSED");
   CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
         "H.265 Main 10 formats returned 0x%x", (unsigned)result);

   (void)enc_ready;
}

static void
test_format_entries(void)
{
   const VkImageUsageFlags src = VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR;
   const VkImageUsageFlags dpb = VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR;
   VkVideoFormatPropertiesKHR props;

   /* 编码输入：NV12、OPTIMAL、带三个建图像位、不带 DISJOINT；用途含编码输入与
    * 采样、两个传输位（多平面 YCbCr 没有颜色附件位）。 */
   memset(&props, 0, sizeof(props));
   props.sType = VK_STRUCTURE_TYPE_VIDEO_FORMAT_PROPERTIES_KHR;
   CHECK(panvk_video_format_entry(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, src,
                                  &props) == 1,
         "encode input has no format entry");
   CHECK(props.imageTiling == VK_IMAGE_TILING_OPTIMAL,
         "encode input tiling is %d, want OPTIMAL", (int)props.imageTiling);
   CHECK(props.imageCreateFlags ==
            (VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT |
             VK_IMAGE_CREATE_EXTENDED_USAGE_BIT |
             VK_IMAGE_CREATE_VIDEO_PROFILE_INDEPENDENT_BIT_KHR),
         "encode input create flags are 0x%x",
         (unsigned)props.imageCreateFlags);
   CHECK(props.imageUsageFlags ==
            (src | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
             VK_IMAGE_USAGE_TRANSFER_DST_BIT),
         "encode input usage is 0x%x", (unsigned)props.imageUsageFlags);

   /* 编码 DPB：用途只有 DPB，建图像位不含 VIDEO_PROFILE_INDEPENDENT（规范禁止带
    * 这一位的图像有 ENCODE_DPB 用途），也不含 DISJOINT。 */
   memset(&props, 0, sizeof(props));
   props.sType = VK_STRUCTURE_TYPE_VIDEO_FORMAT_PROPERTIES_KHR;
   CHECK(panvk_video_format_entry(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, dpb,
                                  &props) == 1,
         "encode DPB has no format entry");
   CHECK(props.imageTiling == VK_IMAGE_TILING_OPTIMAL,
         "encode DPB tiling is %d, want OPTIMAL", (int)props.imageTiling);
   CHECK(props.imageCreateFlags ==
            (VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT |
             VK_IMAGE_CREATE_EXTENDED_USAGE_BIT),
         "encode DPB create flags are 0x%x", (unsigned)props.imageCreateFlags);
   CHECK(!(props.imageCreateFlags &
           VK_IMAGE_CREATE_VIDEO_PROFILE_INDEPENDENT_BIT_KHR),
         "encode DPB create flags contain VIDEO_PROFILE_INDEPENDENT");
   CHECK(props.imageUsageFlags == dpb, "encode DPB usage is 0x%x, want 0x%x",
         (unsigned)props.imageUsageFlags, (unsigned)dpb);
}

/* ---------------------------------------------------------------- */
/* 4. 质量级别                                                        */
/* ---------------------------------------------------------------- */

static void
test_quality_level(void)
{
   struct panvk_video_facts facts = board_facts();
   const uint32_t ready = PANVK_VIDEO_CODEC_ENC_H264 | PANVK_VIDEO_CODEC_ENC_H265;
   struct profile_chain profile;
   struct quality_chain chain;
   VkPhysicalDeviceVideoEncodeQualityLevelInfoKHR info;
   const char *reason = NULL;
   VkResult result;

   /* 0 号级别、H.264 Main：级别与工具集来自规则表，首选熵编码 CABAC。 */
   profile_h264(&profile, STD_VIDEO_H264_PROFILE_IDC_MAIN);
   quality_chain_init(&chain, PANVK_VIDEO_ENC_CODEC_H264, true);
   info = (VkPhysicalDeviceVideoEncodeQualityLevelInfoKHR){
      .sType =
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_ENCODE_QUALITY_LEVEL_INFO_KHR,
      .pVideoProfile = &profile.info,
      .qualityLevel = 0,
   };
   result = panvk_video_enc_quality_level_properties(&facts, ready, &info,
                                                     &chain.props, &reason);
   CHECK(result == VK_SUCCESS, "quality level 0 returned 0x%x",
         (unsigned)result);
   if (result == VK_SUCCESS) {
      CHECK(chain.props.preferredRateControlMode ==
               VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DEFAULT_KHR,
            "preferredRateControlMode is 0x%x, want DEFAULT",
            (unsigned)chain.props.preferredRateControlMode);
      CHECK(chain.props.preferredRateControlLayerCount == 0,
            "preferredRateControlLayerCount is %u, want 0",
            chain.props.preferredRateControlLayerCount);
      CHECK(chain.codec.h264.preferredGopFrameCount == 60 &&
               chain.codec.h264.preferredIdrPeriod == 60,
            "H.264 GOP/IDR are %u/%u, want 60/60",
            chain.codec.h264.preferredGopFrameCount,
            chain.codec.h264.preferredIdrPeriod);
      CHECK(chain.codec.h264.preferredConsecutiveBFrameCount == 0 &&
               chain.codec.h264.preferredTemporalLayerCount == 1,
            "H.264 B frames / temporal layers are %u/%u, want 0/1",
            chain.codec.h264.preferredConsecutiveBFrameCount,
            chain.codec.h264.preferredTemporalLayerCount);
      CHECK(chain.codec.h264.preferredConstantQp.qpI == 26 &&
               chain.codec.h264.preferredConstantQp.qpP == 26 &&
               chain.codec.h264.preferredConstantQp.qpB == 26,
            "H.264 constant QP is %u/%u/%u, want 26/26/26",
            chain.codec.h264.preferredConstantQp.qpI,
            chain.codec.h264.preferredConstantQp.qpP,
            chain.codec.h264.preferredConstantQp.qpB);
      CHECK(chain.codec.h264.preferredMaxL0ReferenceCount == 1 &&
               chain.codec.h264.preferredMaxL1ReferenceCount == 0,
            "H.264 L0/L1 are %u/%u, want 1/0",
            chain.codec.h264.preferredMaxL0ReferenceCount,
            chain.codec.h264.preferredMaxL1ReferenceCount);
      CHECK(chain.codec.h264.preferredStdEntropyCodingModeFlag == VK_TRUE,
            "H.264 Main does not prefer CABAC (flag %u)",
            chain.codec.h264.preferredStdEntropyCodingModeFlag);
   }

   /* H.264 High 同值，首选熵编码仍 CABAC。 */
   profile_h264(&profile, STD_VIDEO_H264_PROFILE_IDC_HIGH);
   quality_chain_init(&chain, PANVK_VIDEO_ENC_CODEC_H264, true);
   result = panvk_video_enc_quality_level_properties(&facts, ready, &info,
                                                     &chain.props, &reason);
   CHECK(result == VK_SUCCESS, "H.264 High quality level returned 0x%x",
         (unsigned)result);
   if (result == VK_SUCCESS)
      CHECK(chain.codec.h264.preferredStdEntropyCodingModeFlag == VK_TRUE,
            "H.264 High does not prefer CABAC (flag %u)",
            chain.codec.h264.preferredStdEntropyCodingModeFlag);

   /* H.264 Constrained Baseline：库拒 CABAC，首选熵编码改成 VK_FALSE。 */
   profile_h264(&profile, STD_VIDEO_H264_PROFILE_IDC_BASELINE);
   quality_chain_init(&chain, PANVK_VIDEO_ENC_CODEC_H264, true);
   result = panvk_video_enc_quality_level_properties(&facts, ready, &info,
                                                     &chain.props, &reason);
   CHECK(result == VK_SUCCESS, "H.264 Baseline quality level returned 0x%x",
         (unsigned)result);
   if (result == VK_SUCCESS)
      CHECK(chain.codec.h264.preferredStdEntropyCodingModeFlag == VK_FALSE,
            "H.264 Baseline still prefers CABAC (flag %u)",
            chain.codec.h264.preferredStdEntropyCodingModeFlag);

   /* H.265：子层 1，其余同值。 */
   profile_h265(&profile, STD_VIDEO_H265_PROFILE_IDC_MAIN);
   quality_chain_init(&chain, PANVK_VIDEO_ENC_CODEC_H265, true);
   result = panvk_video_enc_quality_level_properties(&facts, ready, &info,
                                                     &chain.props, &reason);
   CHECK(result == VK_SUCCESS, "H.265 quality level returned 0x%x",
         (unsigned)result);
   if (result == VK_SUCCESS)
      CHECK(chain.codec.h265.preferredSubLayerCount == 1,
            "H.265 preferredSubLayerCount is %u, want 1",
            chain.codec.h265.preferredSubLayerCount);

   /* 1 号级别：只收 0。 */
   profile_h264(&profile, STD_VIDEO_H264_PROFILE_IDC_MAIN);
   quality_chain_init(&chain, PANVK_VIDEO_ENC_CODEC_H264, true);
   info.qualityLevel = 1;
   reason = NULL;
   result = panvk_video_enc_quality_level_properties(&facts, ready, &info,
                                                     &chain.props, &reason);
   CHECK(result == VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR,
         "quality level 1 returned 0x%x, want OPERATION_NOT_SUPPORTED",
         (unsigned)result);
   CHECK(reason != NULL && strcmp(reason, "quality-level") == 0,
         "quality level 1 reason is %s", reason ? reason : "(null)");
   info.qualityLevel = 0;

   /* 缺格式的质量级别属性结构。 */
   quality_chain_init(&chain, PANVK_VIDEO_ENC_CODEC_H264, false);
   reason = NULL;
   result = panvk_video_enc_quality_level_properties(&facts, ready, &info,
                                                     &chain.props, &reason);
   CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
         "missing quality props returned 0x%x, want CODEC_NOT_SUPPORTED",
         (unsigned)result);
   CHECK(reason != NULL && strcmp(reason, "missing-quality-props") == 0,
         "missing quality props reason is %s", reason ? reason : "(null)");

   /* 就绪位全 0：不报。 */
   quality_chain_init(&chain, PANVK_VIDEO_ENC_CODEC_H264, true);
   reason = NULL;
   result = panvk_video_enc_quality_level_properties(&facts, 0, &info,
                                                     &chain.props, &reason);
   CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
         "quality level with ready 0 returned 0x%x", (unsigned)result);
   CHECK(reason != NULL && strcmp(reason, "not ready") == 0,
         "quality level with ready 0 reason is %s", reason ? reason : "(null)");
}

/* ---------------------------------------------------------------- */
/* 5. 离线设备上的入口                                                */
/* ---------------------------------------------------------------- */

static VkPhysicalDevice
pdev_handle(void)
{
   return panvk_physical_device_to_handle(&offline->pdev);
}

static void
test_extension_gate(void)
{
   struct vk_device_extension_table ext;
   struct vk_features features;
   struct panvk_video_facts facts;

   /* 开发板事实 + 编译期的就绪位：编码队列的扩展随"至少一位编码就绪"报，H.264 与
    * H.265 两项各按自己那一位报（现在 H.264 置、H.265 不置）；基础三项与
    * maintenance1、2 由解码的那一侧决定。 */
   offline->pdev.video = board_facts();

   panvk_per_arch(get_physical_device_extensions)(&offline->pdev, &ext);
   CHECK(ext.KHR_video_encode_queue == (PANVK_VIDEO_CODECS_ENC_READY != 0u) &&
            ext.KHR_video_encode_h264 ==
               ((PANVK_VIDEO_CODECS_ENC_READY & PANVK_VIDEO_CODEC_ENC_H264) !=
                0u) &&
            ext.KHR_video_encode_h265 ==
               ((PANVK_VIDEO_CODECS_ENC_READY & PANVK_VIDEO_CODEC_ENC_H265) !=
                0u),
         "encode extensions queue/h264/h265 are %d/%d/%d with the ready bits at "
         "0x%x",
         (int)ext.KHR_video_encode_queue, (int)ext.KHR_video_encode_h264,
         (int)ext.KHR_video_encode_h265,
         (unsigned)PANVK_VIDEO_CODECS_ENC_READY);

   /* 解码侧照旧：就绪位编码两位不置不影响解码的扩展。 */
   {
      const uint32_t reported =
         panvk_video_reported_codecs(&offline->pdev.video, PANVK_VIDEO_CODECS_READY);
      const bool any = reported != 0;

      CHECK(ext.KHR_video_queue == any, "video queue extension is %d, want %d",
            (int)ext.KHR_video_queue, (int)any);
      CHECK(ext.KHR_video_maintenance1 == any &&
               ext.KHR_video_maintenance2 == any,
            "video maintenance extensions are %d/%d, want %d",
            (int)ext.KHR_video_maintenance1, (int)ext.KHR_video_maintenance2,
            (int)any);
   }

   panvk_per_arch(get_physical_device_features)(&offline->instance,
                                                &offline->pdev, &features);
   CHECK(features.videoMaintenance1 == (ext.KHR_video_maintenance1) &&
            features.videoMaintenance2 == (ext.KHR_video_maintenance2),
         "video maintenance features do not follow the extensions");

   /* RK_VK_VIDEO=0：一项视频扩展都不报，编码的两项也在其中。 */
   facts = board_facts();
   facts.env_on = 0;
   offline->pdev.video = facts;

   panvk_per_arch(get_physical_device_extensions)(&offline->pdev, &ext);
   CHECK(!ext.KHR_video_queue && !ext.KHR_video_decode_queue &&
            !ext.KHR_video_encode_queue && !ext.KHR_video_encode_h264 &&
            !ext.KHR_video_encode_h265 && !ext.KHR_video_maintenance1 &&
            !ext.KHR_video_maintenance2,
         "RK_VK_VIDEO=0 still reports video extensions");

   panvk_per_arch(get_physical_device_features)(&offline->instance,
                                                &offline->pdev, &features);
   CHECK(!features.videoMaintenance1 && !features.videoMaintenance2,
         "RK_VK_VIDEO=0 still reports video features");

   offline->pdev.video = board_facts();
}

static void
test_queue_family_entrypoint(void)
{
   VkQueueFamilyProperties2 props[3];
   VkQueueFamilyVideoPropertiesKHR video[3];
   VkQueueFamilyQueryResultStatusPropertiesKHR query_status[3];
   VkQueueFamilyGlobalPriorityPropertiesKHR priority[3];
   uint32_t count;

   memset(props, 0, sizeof(props));
   memset(video, 0, sizeof(video));
   memset(query_status, 0, sizeof(query_status));
   memset(priority, 0, sizeof(priority));

   for (unsigned i = 0; i < ARRAY_SIZE(props); i++) {
      props[i].sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2;
      video[i].sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_VIDEO_PROPERTIES_KHR;
      query_status[i].sType =
         VK_STRUCTURE_TYPE_QUEUE_FAMILY_QUERY_RESULT_STATUS_PROPERTIES_KHR;
      priority[i].sType =
         VK_STRUCTURE_TYPE_QUEUE_FAMILY_GLOBAL_PRIORITY_PROPERTIES_KHR;
      props[i].pNext = &video[i];
      video[i].pNext = &query_status[i];
      query_status[i].pNext = &priority[i];
   }

   /* 按编译期的就绪位：报了编码格式才有编码族，编码族排在解码族之后；没有报编码格式
    * 时族数与起点相同（GPU 加解码族）。编码族带 VIDEO_ENCODE 位与报出的编码操作，
    * 其余族一位编码操作都不带。 */
   offline->pdev.video = board_facts();
   offline->pdev.queue_families.count = 0;

   count = ARRAY_SIZE(props);
   panvk_GetPhysicalDeviceQueueFamilyProperties2(pdev_handle(), &count, props);

   {
      const uint32_t reported = panvk_video_reported_codecs(
         &offline->pdev.video, PANVK_VIDEO_CODECS_READY);
      const uint32_t enc = panvk_video_enc_reported_codecs(
         &offline->pdev.video, PANVK_VIDEO_CODECS_ENC_READY);
      const uint32_t want = 1u + (reported != 0 ? 1u : 0u) + (enc != 0 ? 1u : 0u);

      CHECK(count == want,
            "ready 0x%x reports %u queue families, want %u",
            (unsigned)PANVK_VIDEO_CODECS_ENC_READY, count, want);

      for (uint32_t i = 0; i < count; i++) {
         const bool enc_family =
            (props[i].queueFamilyProperties.queueFlags &
             VK_QUEUE_VIDEO_ENCODE_BIT_KHR) != 0;

         CHECK(enc_family == (i + 1u == count && enc != 0u),
               "family %u is %san encode family with the encode ready bits at "
               "0x%x", i, enc_family ? "" : "not ",
               (unsigned)PANVK_VIDEO_CODECS_ENC_READY);
         if (enc_family) {
            CHECK(video[i].videoCodecOperations ==
                     panvk_video_codec_operations(enc),
                  "the encode family reports operations 0x%x, the ready bits are "
                  "0x%x", (unsigned)video[i].videoCodecOperations,
                  (unsigned)enc);
         } else {
            CHECK((video[i].videoCodecOperations &
                   (VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR |
                    VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR)) == 0,
                  "family %u reports encode operations 0x%x", i,
                  (unsigned)video[i].videoCodecOperations);
         }
      }
   }

   /* 报出编码族的那张表（编码就绪位置了 H.264 之后 init 会算出的同一张）：族 2 的属性
    * 按队列族的布局。设备入口读预先算好的表，因此这里手工传入一张。 */
   panvk_queue_family_table_build(&offline->pdev.queue_families, false,
                                 PANVK_VIDEO_CODECS_ALL, true);
   CHECK(offline->pdev.queue_families.count == 3,
         "family table with video decode and encode has %u entries, want 3",
         offline->pdev.queue_families.count);

   count = ARRAY_SIZE(props);
   panvk_GetPhysicalDeviceQueueFamilyProperties2(pdev_handle(), &count, props);
   CHECK(count == 3, "encode-ready table reports %u families, want 3", count);
   if (count >= 3) {
      CHECK(props[2].queueFamilyProperties.queueFlags ==
               VK_QUEUE_VIDEO_ENCODE_BIT_KHR,
            "encode family flags are 0x%x, want VIDEO_ENCODE only",
            (unsigned)props[2].queueFamilyProperties.queueFlags);
      CHECK(props[2].queueFamilyProperties.queueCount == 1,
            "encode family queue count is %u, want 1",
            props[2].queueFamilyProperties.queueCount);
      CHECK(props[2].queueFamilyProperties.timestampValidBits == 0,
            "encode family timestampValidBits is %u, want 0",
            props[2].queueFamilyProperties.timestampValidBits);
      CHECK(props[2].queueFamilyProperties.minImageTransferGranularity.width == 1 &&
               props[2].queueFamilyProperties.minImageTransferGranularity.height ==
                  1 &&
               props[2].queueFamilyProperties.minImageTransferGranularity.depth == 1,
            "encode family granularity is %u,%u,%u, want 1,1,1",
            props[2].queueFamilyProperties.minImageTransferGranularity.width,
            props[2].queueFamilyProperties.minImageTransferGranularity.height,
            props[2].queueFamilyProperties.minImageTransferGranularity.depth);
      CHECK(query_status[2].queryResultStatusSupport == VK_TRUE,
            "encode family does not report query result status support");
      CHECK(priority[2].priorityCount == 1 &&
               priority[2].priorities[0] == VK_QUEUE_GLOBAL_PRIORITY_MEDIUM,
            "encode family global priorities are %u / 0x%x, want 1 MEDIUM",
            priority[2].priorityCount, (unsigned)priority[2].priorities[0]);
      CHECK(video[2].videoCodecOperations ==
               panvk_video_codec_operations(PANVK_VIDEO_CODECS_ENC_READY),
            "encode family reports operations 0x%x with the ready bits at 0x%x",
            (unsigned)video[2].videoCodecOperations,
            (unsigned)PANVK_VIDEO_CODECS_ENC_READY);
   }

   /* 还原离线设备的族表（后面的用例按 init 的算法现算）。 */
   offline->pdev.queue_families.count = 0;
}

static void
test_video_query_entrypoints(void)
{
   struct profile_chain h264;
   struct caps_chain caps;
   struct quality_chain quality;
   VkPhysicalDeviceVideoEncodeQualityLevelInfoKHR quality_info;
   VkVideoProfileListInfoKHR list;
   VkPhysicalDeviceVideoFormatInfoKHR format_info;
   const char *reason = NULL;
   uint32_t count;
   VkResult result;

   /* 编译期置了 H.264 一位：能力、质量级别与格式三个入口受理 H.264 的 profile，与
    * 就绪位传入 H.264 的纯函数同一回答。 */
   profile_h264(&h264, STD_VIDEO_H264_PROFILE_IDC_MAIN);
   offline->pdev.video = board_facts();

   caps_chain_init(&caps, PANVK_VIDEO_ENC_CODEC_H264, true, true);
   result = panvk_GetPhysicalDeviceVideoCapabilitiesKHR(pdev_handle(), &h264.info,
                                                        &caps.caps);
   CHECK(result == VK_SUCCESS,
         "encode capability entrypoint returned 0x%x, want success",
         (unsigned)result);

   quality_chain_init(&quality, PANVK_VIDEO_ENC_CODEC_H264, true);
   quality_info = (VkPhysicalDeviceVideoEncodeQualityLevelInfoKHR){
      .sType =
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_ENCODE_QUALITY_LEVEL_INFO_KHR,
      .pVideoProfile = &h264.info,
      .qualityLevel = 0,
   };
   result = panvk_GetPhysicalDeviceVideoEncodeQualityLevelPropertiesKHR(
      pdev_handle(), &quality_info, &quality.props);
   CHECK(result == VK_SUCCESS,
         "quality level entrypoint returned 0x%x, want success",
         (unsigned)result);

   list = (VkVideoProfileListInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR,
      .profileCount = 1,
      .pProfiles = &h264.info,
   };
   format_info = (VkPhysicalDeviceVideoFormatInfoKHR){
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_FORMAT_INFO_KHR,
      .pNext = &list,
      .imageUsage = VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR,
   };

   count = 0;
   result = panvk_GetPhysicalDeviceVideoFormatPropertiesKHR(
      pdev_handle(), &format_info, &count, NULL);
   CHECK(result == VK_SUCCESS && count == 1u,
         "encode input format entrypoint returned 0x%x with %u format(s), want "
         "success with 1",
         (unsigned)result, count);

   /* 图像格式查询：编码就绪位置上之后放行（与下面传入 H.264 的一位同一回答）。 */
   reason = NULL;
   result = panvk_video_check_image_format(
      &offline->pdev, PANVK_VIDEO_CODECS_READY | PANVK_VIDEO_CODECS_ENC_READY,
      VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR, 0, &list, &reason);
   CHECK(result == VK_SUCCESS,
         "encode image format returned 0x%x with the ready bits at 0x%x, want "
         "success",
         (unsigned)result, (unsigned)PANVK_VIDEO_CODECS_ENC_READY);

   /* 就绪位传入上编码两位：编码用途放行（判据与入口同一份函数）。 */
   result = panvk_video_check_image_format(
      &offline->pdev,
      PANVK_VIDEO_CODECS_READY | PANVK_VIDEO_CODEC_ENC_H264,
      VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR, 0, &list, &reason);
   CHECK(result == VK_SUCCESS,
         "H.264-ready encode image format returned 0x%x", (unsigned)result);

   /* 编码 DST 用途：一直拒绝。 */
   result = panvk_video_check_image_format(
      &offline->pdev,
      PANVK_VIDEO_CODECS_READY | PANVK_VIDEO_CODEC_ENC_H264,
      VK_IMAGE_USAGE_VIDEO_ENCODE_DST_BIT_KHR, 0, &list, &reason);
   CHECK(result == VK_ERROR_IMAGE_USAGE_NOT_SUPPORTED_KHR,
         "encode DST image format returned 0x%x", (unsigned)result);

   /* 编码用途没有 profile 列表：FORMAT_NOT_SUPPORTED。 */
   result = panvk_video_check_image_format(
      &offline->pdev,
      PANVK_VIDEO_CODECS_READY | PANVK_VIDEO_CODEC_ENC_H264,
      VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR, 0, NULL, &reason);
   CHECK(result == VK_ERROR_FORMAT_NOT_SUPPORTED,
         "encode image format without profiles returned 0x%x",
         (unsigned)result);

   /* 就绪位置上、但编码开关关：列出的编码 profile 不报，CODEC_NOT_SUPPORTED，
    * 原因 switch-off。 */
   {
      struct panvk_video_facts no_sw = board_facts();

      no_sw.sw[PANVK_VIDEO_ENC_SWITCH_IDX_H264].kind =
         PANVK_VIDEO_ENC_SWITCH_KIND_OFF;
      no_sw.sw[PANVK_VIDEO_ENC_SWITCH_IDX_H264].value = 0;
      offline->pdev.video = no_sw;

      reason = NULL;
      result = panvk_video_check_image_format(
         &offline->pdev, PANVK_VIDEO_CODECS_READY | PANVK_VIDEO_CODEC_ENC_H264,
         VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR, 0, &list, &reason);
      CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
            "encode profile with the switch off returned 0x%x",
            (unsigned)result);
      CHECK(reason != NULL && strcmp(reason, "switch-off") == 0,
            "encode profile with the switch off reason is %s",
            reason ? reason : "(null)");

      offline->pdev.video = board_facts();
   }

   /* 编码就绪位两位都不置：编码用途按 IMAGE_USAGE_NOT_SUPPORTED 拒绝（同一个函数
    * 在两位不置时的回答，与起点相同）。 */
   reason = NULL;
   result = panvk_video_check_image_format(&offline->pdev, PANVK_VIDEO_CODECS_READY,
                                           VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR,
                                           0, &list, &reason);
   CHECK(result == VK_ERROR_IMAGE_USAGE_NOT_SUPPORTED_KHR,
         "encode profile with ready 0 returned 0x%x", (unsigned)result);
   CHECK(reason != NULL && strcmp(reason, "encode-usage") == 0,
         "encode profile with ready 0 reason is %s", reason ? reason : "(null)");
}

/* ---------------------------------------------------------------- */
/* 6. 格式特性里的视频位                                              */
/* ---------------------------------------------------------------- */

/* 视频图像格式查询报出的格式要在 vkGetPhysicalDeviceFormatProperties2 的特性里带上
 * 对应的视频位（videocoding.adoc 的 vkGetPhysicalDeviceVideoFormatPropertiesKHR
 * 一节）。FFmpeg 的 hwcontext_vulkan 按 optimalTilingFeatures 的
 * VIDEO_ENCODE_INPUT 位决定帧池图像带不带 VIDEO_ENCODE_SRC（ff_vk_map_feats_to_usage），
 * 不带时编码器建输入视图超出图像用途。纯函数按就绪位三档与事实两套传值；设备入口
 * 按编译期就绪位核 NV12、P010 与一个非视频格式。 */
static void
test_format_features(void)
{
   const VkFormatFeatureFlags2 dec_bits =
      VK_FORMAT_FEATURE_2_VIDEO_DECODE_OUTPUT_BIT_KHR |
      VK_FORMAT_FEATURE_2_VIDEO_DECODE_DPB_BIT_KHR;
   const VkFormatFeatureFlags2 enc_bits =
      VK_FORMAT_FEATURE_2_VIDEO_ENCODE_INPUT_BIT_KHR |
      VK_FORMAT_FEATURE_2_VIDEO_ENCODE_DPB_BIT_KHR;
   const struct panvk_video_facts facts = board_facts();
   struct panvk_video_facts off = board_facts();
   VkFormatFeatureFlags2 f;

   /* 解码六个格式与编码两位都就绪：NV12 四位全有，P010 只有解码两位。 */
   f = panvk_video_format_features(&facts, PANVK_VIDEO_CODECS_ALL |
                                              PANVK_VIDEO_CODEC_ENC_H264 |
                                              PANVK_VIDEO_CODEC_ENC_H265,
                                   VK_FORMAT_G8_B8R8_2PLANE_420_UNORM);
   CHECK(f == (dec_bits | enc_bits), "NV12 with all ready reports 0x%llx",
         (unsigned long long)f);
   f = panvk_video_format_features(&facts, PANVK_VIDEO_CODECS_ALL |
                                              PANVK_VIDEO_CODEC_ENC_H264,
                                   VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16);
   CHECK(f == dec_bits, "P010 with all ready reports 0x%llx",
         (unsigned long long)f);

   /* 只有 H.264 解码与 H.264 编码：NV12 四位，P010 一位都没有（H.264 只收 8 位）。 */
   f = panvk_video_format_features(
      &facts, PANVK_VIDEO_CODEC_BIT(PANVK_VIDEO_CODEC_H264) |
                 PANVK_VIDEO_CODEC_ENC_H264,
      VK_FORMAT_G8_B8R8_2PLANE_420_UNORM);
   CHECK(f == (dec_bits | enc_bits), "NV12 with H.264 only reports 0x%llx",
         (unsigned long long)f);
   f = panvk_video_format_features(
      &facts, PANVK_VIDEO_CODEC_BIT(PANVK_VIDEO_CODEC_H264) |
                 PANVK_VIDEO_CODEC_ENC_H264,
      VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16);
   CHECK(f == 0, "P010 with H.264 only reports 0x%llx", (unsigned long long)f);

   /* 编码两位不置：NV12 只有解码两位。 */
   f = panvk_video_format_features(&facts, PANVK_VIDEO_CODECS_ALL,
                                   VK_FORMAT_G8_B8R8_2PLANE_420_UNORM);
   CHECK(f == dec_bits, "NV12 without encode ready reports 0x%llx",
         (unsigned long long)f);

   /* 就绪位全 0、RK_VK_VIDEO=0、非视频格式：一位都没有。 */
   f = panvk_video_format_features(&facts, 0, VK_FORMAT_G8_B8R8_2PLANE_420_UNORM);
   CHECK(f == 0, "NV12 with ready 0 reports 0x%llx", (unsigned long long)f);
   off.env_on = 0;
   f = panvk_video_format_features(&off, PANVK_VIDEO_CODECS_ALL |
                                            PANVK_VIDEO_CODEC_ENC_H264,
                                   VK_FORMAT_G8_B8R8_2PLANE_420_UNORM);
   CHECK(f == 0, "NV12 with RK_VK_VIDEO=0 reports 0x%llx", (unsigned long long)f);
   f = panvk_video_format_features(&facts, PANVK_VIDEO_CODECS_ALL |
                                              PANVK_VIDEO_CODEC_ENC_H264,
                                   VK_FORMAT_R8_UNORM);
   CHECK(f == 0, "R8_UNORM reports video bits 0x%llx", (unsigned long long)f);

   /* 设备入口（编译期就绪位）：FFmpeg 读 FormatProperties3 的 optimalTilingFeatures，
    * 旧结构的 32 位字段也要带上（这几位都在低 32 位）。 */
   {
      const VkFormatFeatureFlags2 want_nv12 = panvk_video_format_features(
         &facts, PANVK_VIDEO_CODECS_READY | PANVK_VIDEO_CODECS_ENC_READY,
         VK_FORMAT_G8_B8R8_2PLANE_420_UNORM);
      VkFormatProperties3 p3 = {.sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3};
      VkFormatProperties2 p2 = {
         .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2,
         .pNext = &p3,
      };

      offline->pdev.video = board_facts();
      CHECK((want_nv12 & VK_FORMAT_FEATURE_2_VIDEO_ENCODE_INPUT_BIT_KHR) ==
               (PANVK_VIDEO_CODECS_ENC_READY != 0u
                   ? VK_FORMAT_FEATURE_2_VIDEO_ENCODE_INPUT_BIT_KHR
                   : 0u),
            "NV12 encode input bit does not follow the encode ready bits 0x%x",
            (unsigned)PANVK_VIDEO_CODECS_ENC_READY);

      panvk_GetPhysicalDeviceFormatProperties2(
         pdev_handle(), VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, &p2);
      CHECK((p3.optimalTilingFeatures & (dec_bits | enc_bits)) == want_nv12 &&
               (p3.linearTilingFeatures & (dec_bits | enc_bits)) == want_nv12,
            "NV12 entrypoint video bits optimal 0x%llx linear 0x%llx, want 0x%llx",
            (unsigned long long)(p3.optimalTilingFeatures & (dec_bits | enc_bits)),
            (unsigned long long)(p3.linearTilingFeatures & (dec_bits | enc_bits)),
            (unsigned long long)want_nv12);
      CHECK((p2.formatProperties.optimalTilingFeatures &
             (VkFormatFeatureFlags)(dec_bits | enc_bits)) ==
               (VkFormatFeatureFlags)want_nv12,
            "NV12 legacy optimalTilingFeatures video bits 0x%x, want 0x%x",
            (unsigned)(p2.formatProperties.optimalTilingFeatures &
                       (VkFormatFeatureFlags)(dec_bits | enc_bits)),
            (unsigned)want_nv12);
      /* 视频位只加在视频位上：非视频的特性与未加视频位前的取样、拷贝位照旧在。 */
      CHECK((p3.optimalTilingFeatures & VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT) &&
               (p3.optimalTilingFeatures & VK_FORMAT_FEATURE_2_TRANSFER_DST_BIT),
            "NV12 entrypoint lost the sampled or transfer bits: 0x%llx",
            (unsigned long long)p3.optimalTilingFeatures);

      panvk_GetPhysicalDeviceFormatProperties2(pdev_handle(), VK_FORMAT_R8_UNORM,
                                               &p2);
      CHECK((p3.optimalTilingFeatures & (dec_bits | enc_bits)) == 0,
            "R8_UNORM entrypoint reports video bits 0x%llx",
            (unsigned long long)p3.optimalTilingFeatures);
   }
}

int
main(void)
{
   char err[256] = "";

   glsl_type_singleton_init_or_ref();

   offline = malloc(sizeof(*offline));
   if (offline == NULL ||
       !panvk_per_arch(offline_init)(offline, PANVK_OFFLINE_BOARD_GPU_ID,
                                     PANVK_OFFLINE_BOARD_GPU_VARIANT,
                                     PANVK_OFFLINE_BOARD_SHADER_PRESENT, err,
                                     sizeof(err))) {
      fprintf(stderr, "offline_init failed: %s\n", err);
      free(offline);
      glsl_type_singleton_decref();
      return 1;
   }

   offline->pdev.video = board_facts();

   test_enc_reported_codecs();
   test_enc_codec_operations();
   test_capabilities_h264();
   test_capabilities_h265();
   test_capabilities_refused();
   test_format_list();
   test_format_entries();
   test_quality_level();
   test_extension_gate();
   test_queue_family_entrypoint();
   test_video_query_entrypoints();
   test_format_features();

   free(offline);
   glsl_type_singleton_decref();

   if (failures == 0)
      printf("panvk_video_enc_physical: all checks passed\n");
   else
      printf("panvk_video_enc_physical: %d check(s) failed\n", failures);

   return failures ? 1 : 0;
}
