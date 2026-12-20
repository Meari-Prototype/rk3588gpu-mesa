/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频编码事实与能力规则的纯函数单测（panvk_video_enc_rules.h）。
 *
 * 输入用真实值：
 *   - 节点映射与 0xE08 读数取开发板实测（`VDPU381=1 VDPU981=2 VEPU580=3`，版本 2
 *     回填 104 字节、VideoEnable = 1、Running = 1）；AV1 关的映射取开发板实测的
 *     `VDPU381=1 VEPU580=2`；
 *   - 编码两个开关（VideoEncodeH264、VideoEncodeHevc）按开发板判据设定的目标态取开
 *     （REG_DWORD 为 1）；开发板实际读数是 missing(0)（`enc-h264-switch=missing(0)`、
 *     `enc-hevc-switch=missing(0)`），按关处理。两个取值各有用例；
 *   - 能力数值按参考脚本 vkv_enc_ref.py 第 2 节（30 帧/秒下 H.264 5.2、H.265 6.0）
 *     与第 3 节（各能力掩码）；
 *   - profile 的枚举按 vk.xml 与两个标准头，另把"无""未定"取值
 *     （VK_VIDEO_CODEC_OPERATION_NONE_KHR、VK_VIDEO_CHROMA_SUBSAMPLING_INVALID_KHR、
 *     VK_VIDEO_COMPONENT_BIT_DEPTH_INVALID_KHR、STD_VIDEO_H264_PROFILE_IDC_INVALID、
 *     STD_VIDEO_H265_PROFILE_IDC_INVALID、VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DEFAULT_KHR）
 *     各输入一遍。
 *
 * 只测纯判定，不建设备、不碰编码库的实现（只用到它的常量头）。另包含解码规则的
 * panvk_video_rules.h，只为一处：RK_VK_VIDEO 的文本映射
 * panvk_video_env_switch_from_text（静态内联，事实的读取端也调它）。本头与编码规则
 * 头可同时包含，两边对 vk_video_is_profile_supported 的声明相同。
 */
// 文档：VID-VKV-ENC

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <vulkan/vulkan.h>

#include "panvk_video.h"
#include "panvk_video_enc_rules.h"
#include "panvk_video_rules.h"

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

/* 开发板实测的节点映射与 0xE08 读数，编码两个开关取开发板判据设定的目标态（开）
 * 的一套事实。 */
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
   facts.sw[PANVK_VIDEO_ENC_SWITCH_IDX_H264].kind = PANVK_VIDEO_ENC_SWITCH_KIND_ON;
   facts.sw[PANVK_VIDEO_ENC_SWITCH_IDX_H264].value = 1;
   facts.sw[PANVK_VIDEO_ENC_SWITCH_IDX_HEVC].kind = PANVK_VIDEO_ENC_SWITCH_KIND_ON;
   facts.sw[PANVK_VIDEO_ENC_SWITCH_IDX_HEVC].value = 1;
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

/* 两种编码格式的就绪位都置上（验收通过之后的取值）。 */
static uint32_t
all_ready(void)
{
   return PANVK_VIDEO_CODEC_ENC_H264 | PANVK_VIDEO_CODEC_ENC_H265;
}

/* 一份 H.264 编码 profile。 */
static void
make_h264_profile(VkVideoProfileInfoKHR *profile,
                  VkVideoEncodeH264ProfileInfoKHR *info,
                  StdVideoH264ProfileIdc idc, uint32_t chroma, uint32_t luma,
                  uint32_t chroma_depth)
{
   memset(profile, 0, sizeof(*profile));
   memset(info, 0, sizeof(*info));
   info->sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_PROFILE_INFO_KHR;
   info->stdProfileIdc = idc;
   profile->sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
   profile->pNext = info;
   profile->videoCodecOperation = VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR;
   profile->chromaSubsampling = (VkVideoChromaSubsamplingFlagBitsKHR)chroma;
   profile->lumaBitDepth = (VkVideoComponentBitDepthFlagBitsKHR)luma;
   profile->chromaBitDepth = (VkVideoComponentBitDepthFlagBitsKHR)chroma_depth;
}

/* 一份 H.265 编码 profile。 */
static void
make_h265_profile(VkVideoProfileInfoKHR *profile,
                  VkVideoEncodeH265ProfileInfoKHR *info,
                  StdVideoH265ProfileIdc idc, uint32_t chroma, uint32_t luma,
                  uint32_t chroma_depth)
{
   memset(profile, 0, sizeof(*profile));
   memset(info, 0, sizeof(*info));
   info->sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_PROFILE_INFO_KHR;
   info->stdProfileIdc = idc;
   profile->sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
   profile->pNext = info;
   profile->videoCodecOperation = VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR;
   profile->chromaSubsampling = (VkVideoChromaSubsamplingFlagBitsKHR)chroma;
   profile->lumaBitDepth = (VkVideoComponentBitDepthFlagBitsKHR)luma;
   profile->chromaBitDepth = (VkVideoComponentBitDepthFlagBitsKHR)chroma_depth;
}

/* 用例 1：开发板实测的节点与 0xE08 读数、编码两个开关取判据设定的目标态（开）、
 * 两种格式的就绪位都置，两种格式都报；能力数值与参考脚本第 2、3 节相同。 */
static void
test_report_and_caps(void)
{
   struct panvk_video_facts facts = board_facts();
   VkVideoProfileInfoKHR profile;
   VkVideoEncodeH264ProfileInfoKHR h264_info;
   VkVideoEncodeH265ProfileInfoKHR h265_info;
   enum panvk_video_enc_codec codec;
   const char *reason = NULL;

   CHECK(strcmp(panvk_video_enc_profile_reported(&facts, PANVK_VIDEO_ENC_CODEC_H264,
                                                all_ready(), facts.env_on),
                "reported") == 0,
         "H.264 profile not reported with switches on");
   CHECK(strcmp(panvk_video_enc_profile_reported(&facts, PANVK_VIDEO_ENC_CODEC_H265,
                                                all_ready(), facts.env_on),
                "reported") == 0,
         "H.265 profile not reported with switches on");
   CHECK(panvk_video_enc_node(&facts) == 3u, "VEPU580 node %u (expected 3)",
         (unsigned)panvk_video_enc_node(&facts));

   /* 收的五个 profile。 */
   static const struct {
      StdVideoH264ProfileIdc idc;
      const char *name;
   } h264_ok[] = {
      {STD_VIDEO_H264_PROFILE_IDC_BASELINE, "constrained baseline"},
      {STD_VIDEO_H264_PROFILE_IDC_MAIN, "main"},
      {STD_VIDEO_H264_PROFILE_IDC_HIGH, "high"},
   };

   for (unsigned i = 0; i < sizeof(h264_ok) / sizeof(h264_ok[0]); i++) {
      make_h264_profile(&profile, &h264_info, h264_ok[i].idc,
                        VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
                        VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
                        VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR);
      codec = PANVK_VIDEO_ENC_CODEC_COUNT;
      reason = NULL;
      CHECK(panvk_video_enc_profile_check(&profile, &codec, &reason) == VK_SUCCESS,
            "H.264 %s refused (%s)", h264_ok[i].name,
            reason != NULL ? reason : "?");
      CHECK(codec == PANVK_VIDEO_ENC_CODEC_H264, "H.264 %s codec %d",
            h264_ok[i].name, (int)codec);
   }

   make_h265_profile(&profile, &h265_info, STD_VIDEO_H265_PROFILE_IDC_MAIN,
                     VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR);
   codec = PANVK_VIDEO_ENC_CODEC_COUNT;
   reason = NULL;
   CHECK(panvk_video_enc_profile_check(&profile, &codec, &reason) == VK_SUCCESS,
         "H.265 main refused (%s)", reason != NULL ? reason : "?");
   CHECK(codec == PANVK_VIDEO_ENC_CODEC_H265, "H.265 main codec %d", (int)codec);
}

/* 用例 1 的后半：H.264 的能力数值（参考脚本第 2、3 节）。 */
static void
test_h264_caps(void)
{
   struct {
      VkVideoCapabilitiesKHR caps;
      VkVideoEncodeCapabilitiesKHR enc;
      VkVideoEncodeH264CapabilitiesKHR std;
   } c;
   VkVideoProfileInfoKHR profile;
   VkVideoEncodeH264ProfileInfoKHR info;

   memset(&c, 0, sizeof(c));
   c.caps.sType = VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR;
   c.caps.pNext = &c.enc;
   c.enc.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_CAPABILITIES_KHR;
   c.enc.pNext = &c.std;
   c.std.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_CAPABILITIES_KHR;

   make_h264_profile(&profile, &info, STD_VIDEO_H264_PROFILE_IDC_HIGH,
                     VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR);
   CHECK(panvk_video_enc_fill_capabilities(&profile, &c.caps) == VK_SUCCESS,
         "H.264 fill capabilities failed");

   /* 通用：编码尺寸界 64×64～4096×2304，访问粒度 16×16（宏块），码流对齐 8。 */
   CHECK(c.caps.flags == 0u, "H.264 caps flags 0x%x", (unsigned)c.caps.flags);
   CHECK(c.caps.minCodedExtent.width == 64u && c.caps.minCodedExtent.height == 64u,
         "H.264 minCodedExtent %ux%u", (unsigned)c.caps.minCodedExtent.width,
         (unsigned)c.caps.minCodedExtent.height);
   CHECK(c.caps.maxCodedExtent.width == 4096u &&
            c.caps.maxCodedExtent.height == 2304u,
         "H.264 maxCodedExtent %ux%u", (unsigned)c.caps.maxCodedExtent.width,
         (unsigned)c.caps.maxCodedExtent.height);
   CHECK(c.caps.pictureAccessGranularity.width == 16u &&
            c.caps.pictureAccessGranularity.height == 16u,
         "H.264 pictureAccessGranularity %ux%u",
         (unsigned)c.caps.pictureAccessGranularity.width,
         (unsigned)c.caps.pictureAccessGranularity.height);
   CHECK(c.caps.minBitstreamBufferOffsetAlignment == 8u &&
            c.caps.minBitstreamBufferSizeAlignment == 8u,
         "H.264 bitstream alignment %u/%u",
         (unsigned)c.caps.minBitstreamBufferOffsetAlignment,
         (unsigned)c.caps.minBitstreamBufferSizeAlignment);
   CHECK(c.caps.maxDpbSlots == PANVK_VIDEO_ENC_MAX_DPB_SLOTS, "H.264 maxDpbSlots %u",
         (unsigned)c.caps.maxDpbSlots);
   CHECK(c.caps.maxActiveReferencePictures == 1u,
         "H.264 maxActiveReferencePictures %u",
         (unsigned)c.caps.maxActiveReferencePictures);
   CHECK(strcmp(c.caps.stdHeaderVersion.extensionName,
                VK_STD_VULKAN_VIDEO_CODEC_H264_ENCODE_EXTENSION_NAME) == 0,
         "H.264 stdHeaderVersion name \"%s\"",
         c.caps.stdHeaderVersion.extensionName);
   CHECK(c.caps.stdHeaderVersion.specVersion == 0x00400000u,
         "H.264 stdHeaderVersion 0x%x (expected 1.0.0 = 0x400000)",
         (unsigned)c.caps.stdHeaderVersion.specVersion);

   /* 编码能力：flags 0x3、码率模式 0x7、层 1、上限 800,000,000、质量级别 1、
    * 输入粒度与访问粒度相同、反馈 0x7。 */
   CHECK(c.enc.flags == 0x3u, "H.264 encode flags 0x%x", (unsigned)c.enc.flags);
   CHECK(c.enc.rateControlModes == 0x7u, "H.264 rateControlModes 0x%x",
         (unsigned)c.enc.rateControlModes);
   CHECK(c.enc.maxRateControlLayers == 1u, "H.264 maxRateControlLayers %u",
         (unsigned)c.enc.maxRateControlLayers);
   CHECK(c.enc.maxBitrate == 800000000u, "H.264 maxBitrate %llu",
         (unsigned long long)c.enc.maxBitrate);
   CHECK(c.enc.maxQualityLevels == 1u, "H.264 maxQualityLevels %u",
         (unsigned)c.enc.maxQualityLevels);
   CHECK(c.enc.encodeInputPictureGranularity.width ==
               c.caps.pictureAccessGranularity.width &&
            c.enc.encodeInputPictureGranularity.height ==
               c.caps.pictureAccessGranularity.height,
         "H.264 encodeInputPictureGranularity %ux%u",
         (unsigned)c.enc.encodeInputPictureGranularity.width,
         (unsigned)c.enc.encodeInputPictureGranularity.height);
   CHECK(c.enc.supportedEncodeFeedbackFlags == 0x7u,
         "H.264 supportedEncodeFeedbackFlags 0x%x",
         (unsigned)c.enc.supportedEncodeFeedbackFlags);

   /* H.264 自己的能力：flags 0x40（I 与 P 各自一个 QP）、level 5.2、一帧一片、
    * 参考 1/0/0、一个时域层、QP 0～51、两个 GOP 余量为假、十一位语法标志。 */
   CHECK(c.std.flags == 0x40u, "H.264 std flags 0x%x", (unsigned)c.std.flags);
   CHECK((uint32_t)c.std.maxLevelIdc == 15u, "H.264 maxLevelIdc %u",
         (unsigned)c.std.maxLevelIdc);
   CHECK(c.std.maxSliceCount == 1u, "H.264 maxSliceCount %u",
         (unsigned)c.std.maxSliceCount);
   CHECK(c.std.maxPPictureL0ReferenceCount == 1u, "H.264 P L0 %u",
         (unsigned)c.std.maxPPictureL0ReferenceCount);
   CHECK(c.std.maxBPictureL0ReferenceCount == 0u, "H.264 B L0 %u",
         (unsigned)c.std.maxBPictureL0ReferenceCount);
   CHECK(c.std.maxL1ReferenceCount == 0u, "H.264 L1 %u",
         (unsigned)c.std.maxL1ReferenceCount);
   CHECK(c.std.maxTemporalLayerCount == 1u, "H.264 maxTemporalLayerCount %u",
         (unsigned)c.std.maxTemporalLayerCount);
   CHECK(c.std.expectDyadicTemporalLayerPattern == VK_FALSE,
         "H.264 expectDyadicTemporalLayerPattern");
   CHECK(c.std.minQp == 0 && c.std.maxQp == 51, "H.264 QP %d～%d", (int)c.std.minQp,
         (int)c.std.maxQp);
   CHECK(c.std.prefersGopRemainingFrames == VK_FALSE &&
            c.std.requiresGopRemainingFrames == VK_FALSE,
         "H.264 GopRemainingFrames %u/%u",
         (unsigned)c.std.prefersGopRemainingFrames,
         (unsigned)c.std.requiresGopRemainingFrames);
   CHECK(c.std.stdSyntaxFlags == 0x0003fa38u, "H.264 stdSyntaxFlags 0x%x",
         (unsigned)c.std.stdSyntaxFlags);

   /* 十一位逐个核对（参考脚本第 3 节的掩码）。 */
   const VkVideoEncodeH264StdFlagsKHR h264_bits =
      VK_VIDEO_ENCODE_H264_STD_CHROMA_QP_INDEX_OFFSET_BIT_KHR |
      VK_VIDEO_ENCODE_H264_STD_SECOND_CHROMA_QP_INDEX_OFFSET_BIT_KHR |
      VK_VIDEO_ENCODE_H264_STD_PIC_INIT_QP_MINUS26_BIT_KHR |
      VK_VIDEO_ENCODE_H264_STD_TRANSFORM_8X8_MODE_FLAG_SET_BIT_KHR |
      VK_VIDEO_ENCODE_H264_STD_ENTROPY_CODING_MODE_FLAG_UNSET_BIT_KHR |
      VK_VIDEO_ENCODE_H264_STD_ENTROPY_CODING_MODE_FLAG_SET_BIT_KHR |
      VK_VIDEO_ENCODE_H264_STD_DIRECT_8X8_INFERENCE_FLAG_UNSET_BIT_KHR |
      VK_VIDEO_ENCODE_H264_STD_CONSTRAINED_INTRA_PRED_FLAG_SET_BIT_KHR |
      VK_VIDEO_ENCODE_H264_STD_DEBLOCKING_FILTER_DISABLED_BIT_KHR |
      VK_VIDEO_ENCODE_H264_STD_DEBLOCKING_FILTER_ENABLED_BIT_KHR |
      VK_VIDEO_ENCODE_H264_STD_DEBLOCKING_FILTER_PARTIAL_BIT_KHR;

   CHECK(c.std.stdSyntaxFlags == (VkVideoEncodeH264StdFlagsKHR)h264_bits,
         "H.264 stdSyntaxFlags bits 0x%x", (unsigned)h264_bits);
}

/* 用例 1 的后半：H.265 的能力数值。 */
static void
test_h265_caps(void)
{
   struct {
      VkVideoCapabilitiesKHR caps;
      VkVideoEncodeCapabilitiesKHR enc;
      VkVideoEncodeH265CapabilitiesKHR std;
   } c;
   VkVideoProfileInfoKHR profile;
   VkVideoEncodeH265ProfileInfoKHR info;

   memset(&c, 0, sizeof(c));
   c.caps.sType = VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR;
   c.caps.pNext = &c.enc;
   c.enc.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_CAPABILITIES_KHR;
   c.enc.pNext = &c.std;
   c.std.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_CAPABILITIES_KHR;

   make_h265_profile(&profile, &info, STD_VIDEO_H265_PROFILE_IDC_MAIN,
                     VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR);
   CHECK(panvk_video_enc_fill_capabilities(&profile, &c.caps) == VK_SUCCESS,
         "H.265 fill capabilities failed");

   CHECK(c.caps.minCodedExtent.width == 64u && c.caps.minCodedExtent.height == 64u,
         "H.265 minCodedExtent %ux%u", (unsigned)c.caps.minCodedExtent.width,
         (unsigned)c.caps.minCodedExtent.height);
   CHECK(c.caps.maxCodedExtent.width == 4096u &&
            c.caps.maxCodedExtent.height == 2304u,
         "H.265 maxCodedExtent %ux%u", (unsigned)c.caps.maxCodedExtent.width,
         (unsigned)c.caps.maxCodedExtent.height);
   CHECK(c.caps.pictureAccessGranularity.width == 64u &&
            c.caps.pictureAccessGranularity.height == 64u,
         "H.265 pictureAccessGranularity %ux%u",
         (unsigned)c.caps.pictureAccessGranularity.width,
         (unsigned)c.caps.pictureAccessGranularity.height);
   CHECK(c.caps.minBitstreamBufferOffsetAlignment == 8u &&
            c.caps.minBitstreamBufferSizeAlignment == 8u,
         "H.265 bitstream alignment %u/%u",
         (unsigned)c.caps.minBitstreamBufferOffsetAlignment,
         (unsigned)c.caps.minBitstreamBufferSizeAlignment);
   CHECK(c.caps.maxDpbSlots == PANVK_VIDEO_ENC_MAX_DPB_SLOTS &&
            c.caps.maxActiveReferencePictures == 1u,
         "H.265 DPB %u/%u", (unsigned)c.caps.maxDpbSlots,
         (unsigned)c.caps.maxActiveReferencePictures);
   CHECK(strcmp(c.caps.stdHeaderVersion.extensionName,
                VK_STD_VULKAN_VIDEO_CODEC_H265_ENCODE_EXTENSION_NAME) == 0,
         "H.265 stdHeaderVersion name \"%s\"",
         c.caps.stdHeaderVersion.extensionName);
   CHECK(c.caps.stdHeaderVersion.specVersion == 0x00400000u,
         "H.265 stdHeaderVersion 0x%x", (unsigned)c.caps.stdHeaderVersion.specVersion);

   CHECK(c.enc.flags == 0x3u && c.enc.rateControlModes == 0x7u,
         "H.265 encode flags 0x%x rc 0x%x", (unsigned)c.enc.flags,
         (unsigned)c.enc.rateControlModes);
   CHECK(c.enc.supportedEncodeFeedbackFlags == 0x7u,
         "H.265 supportedEncodeFeedbackFlags 0x%x",
         (unsigned)c.enc.supportedEncodeFeedbackFlags);

   CHECK(c.std.flags == 0x40u, "H.265 std flags 0x%x", (unsigned)c.std.flags);
   CHECK((uint32_t)c.std.maxLevelIdc == 10u, "H.265 maxLevelIdc %u",
         (unsigned)c.std.maxLevelIdc);
   CHECK(c.std.maxSliceSegmentCount == 1u, "H.265 maxSliceSegmentCount %u",
         (unsigned)c.std.maxSliceSegmentCount);
   CHECK(c.std.maxTiles.width == 1u && c.std.maxTiles.height == 1u,
         "H.265 maxTiles %ux%u", (unsigned)c.std.maxTiles.width,
         (unsigned)c.std.maxTiles.height);
   CHECK(c.std.ctbSizes == 0x4u, "H.265 ctbSizes 0x%x", (unsigned)c.std.ctbSizes);
   CHECK(c.std.transformBlockSizes == 0xfu, "H.265 transformBlockSizes 0x%x",
         (unsigned)c.std.transformBlockSizes);
   CHECK(c.std.maxPPictureL0ReferenceCount == 1u &&
            c.std.maxBPictureL0ReferenceCount == 0u &&
            c.std.maxL1ReferenceCount == 0u,
         "H.265 refs %u/%u/%u", (unsigned)c.std.maxPPictureL0ReferenceCount,
         (unsigned)c.std.maxBPictureL0ReferenceCount,
         (unsigned)c.std.maxL1ReferenceCount);
   CHECK(c.std.maxSubLayerCount == 1u, "H.265 maxSubLayerCount %u",
         (unsigned)c.std.maxSubLayerCount);
   CHECK(c.std.minQp == 0 && c.std.maxQp == 51, "H.265 QP %d～%d", (int)c.std.minQp,
         (int)c.std.maxQp);
   CHECK(c.std.prefersGopRemainingFrames == VK_FALSE &&
            c.std.requiresGopRemainingFrames == VK_FALSE,
         "H.265 GopRemainingFrames");
   CHECK(c.std.stdSyntaxFlags == 0x00001802u, "H.265 stdSyntaxFlags 0x%x",
         (unsigned)c.std.stdSyntaxFlags);

   const VkVideoEncodeH265StdFlagsKHR h265_bits =
      VK_VIDEO_ENCODE_H265_STD_SAMPLE_ADAPTIVE_OFFSET_ENABLED_FLAG_SET_BIT_KHR |
      VK_VIDEO_ENCODE_H265_STD_TRANSFORM_SKIP_ENABLED_FLAG_UNSET_BIT_KHR |
      VK_VIDEO_ENCODE_H265_STD_PPS_SLICE_CHROMA_QP_OFFSETS_PRESENT_FLAG_SET_BIT_KHR;

   CHECK(c.std.stdSyntaxFlags == (VkVideoEncodeH265StdFlagsKHR)h265_bits,
         "H.265 stdSyntaxFlags bits 0x%x", (unsigned)h265_bits);
}

/* 用例 1 的末段与质量级别属性（照 RADV 的写法）。 */
static void
test_quality_level(void)
{
   struct {
      VkVideoEncodeQualityLevelPropertiesKHR props;
      VkVideoEncodeH264QualityLevelPropertiesKHR h264;
   } q;
   struct {
      VkVideoEncodeQualityLevelPropertiesKHR props;
      VkVideoEncodeH265QualityLevelPropertiesKHR h265;
   } q2;
   VkVideoProfileInfoKHR profile;
   VkVideoEncodeH264ProfileInfoKHR h264_info;
   VkVideoEncodeH265ProfileInfoKHR h265_info;

   memset(&q, 0, sizeof(q));
   q.props.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_QUALITY_LEVEL_PROPERTIES_KHR;
   q.props.pNext = &q.h264;
   q.h264.sType =
      VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_QUALITY_LEVEL_PROPERTIES_KHR;

   make_h264_profile(&profile, &h264_info, STD_VIDEO_H264_PROFILE_IDC_HIGH,
                     VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR);
   CHECK(panvk_video_enc_fill_quality_level_properties(&profile, &q.props) ==
            VK_SUCCESS,
         "H.264 quality level failed");
   /* 首选码率模式 DEFAULT（"无"的取值），层数 0。 */
   CHECK(q.props.preferredRateControlMode ==
            VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DEFAULT_KHR,
         "H.264 preferredRateControlMode %d",
         (int)q.props.preferredRateControlMode);
   CHECK(q.props.preferredRateControlLayerCount == 0u,
         "H.264 preferredRateControlLayerCount %u",
         (unsigned)q.props.preferredRateControlLayerCount);
   CHECK(q.h264.preferredRateControlFlags == 0u,
         "H.264 preferredRateControlFlags 0x%x",
         (unsigned)q.h264.preferredRateControlFlags);
   CHECK(q.h264.preferredGopFrameCount == 60u && q.h264.preferredIdrPeriod == 60u,
         "H.264 gop %u idr %u", (unsigned)q.h264.preferredGopFrameCount,
         (unsigned)q.h264.preferredIdrPeriod);
   CHECK(q.h264.preferredConsecutiveBFrameCount == 0u,
         "H.264 B frames %u", (unsigned)q.h264.preferredConsecutiveBFrameCount);
   CHECK(q.h264.preferredTemporalLayerCount == 1u,
         "H.264 temporal layers %u", (unsigned)q.h264.preferredTemporalLayerCount);
   CHECK(q.h264.preferredConstantQp.qpI == 26 && q.h264.preferredConstantQp.qpP == 26 &&
            q.h264.preferredConstantQp.qpB == 26,
         "H.264 QP %d/%d/%d", (int)q.h264.preferredConstantQp.qpI,
         (int)q.h264.preferredConstantQp.qpP, (int)q.h264.preferredConstantQp.qpB);
   CHECK(q.h264.preferredMaxL0ReferenceCount == 1u &&
            q.h264.preferredMaxL1ReferenceCount == 0u,
         "H.264 preferred refs %u/%u", (unsigned)q.h264.preferredMaxL0ReferenceCount,
         (unsigned)q.h264.preferredMaxL1ReferenceCount);
   CHECK(q.h264.preferredStdEntropyCodingModeFlag == VK_TRUE,
         "H.264 preferred entropy coding (expected CABAC)");

   memset(&q2, 0, sizeof(q2));
   q2.props.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_QUALITY_LEVEL_PROPERTIES_KHR;
   q2.props.pNext = &q2.h265;
   q2.h265.sType =
      VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_QUALITY_LEVEL_PROPERTIES_KHR;

   make_h265_profile(&profile, &h265_info, STD_VIDEO_H265_PROFILE_IDC_MAIN,
                     VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR);
   CHECK(panvk_video_enc_fill_quality_level_properties(&profile, &q2.props) ==
            VK_SUCCESS,
         "H.265 quality level failed");
   CHECK(q2.h265.preferredRateControlFlags == 0u,
         "H.265 preferredRateControlFlags 0x%x",
         (unsigned)q2.h265.preferredRateControlFlags);
   CHECK(q2.h265.preferredGopFrameCount == 60u && q2.h265.preferredIdrPeriod == 60u &&
            q2.h265.preferredConsecutiveBFrameCount == 0u,
         "H.265 gop %u idr %u B %u", (unsigned)q2.h265.preferredGopFrameCount,
         (unsigned)q2.h265.preferredIdrPeriod,
         (unsigned)q2.h265.preferredConsecutiveBFrameCount);
   CHECK(q2.h265.preferredSubLayerCount == 1u, "H.265 sub layers %u",
         (unsigned)q2.h265.preferredSubLayerCount);
   CHECK(q2.h265.preferredConstantQp.qpI == 26 &&
            q2.h265.preferredConstantQp.qpP == 26 &&
            q2.h265.preferredConstantQp.qpB == 26,
         "H.265 QP %d/%d/%d", (int)q2.h265.preferredConstantQp.qpI,
         (int)q2.h265.preferredConstantQp.qpP, (int)q2.h265.preferredConstantQp.qpB);
   CHECK(q2.h265.preferredMaxL0ReferenceCount == 1u &&
            q2.h265.preferredMaxL1ReferenceCount == 0u,
         "H.265 preferred refs %u/%u", (unsigned)q2.h265.preferredMaxL0ReferenceCount,
         (unsigned)q2.h265.preferredMaxL1ReferenceCount);
}

/* 用例 2：两个开关分别关、都关，以及开发板缺省的 missing 读数（按关）。开关为 1
 * 的目标态见用例 1。 */
static void
test_switches_off(void)
{
   struct panvk_video_facts facts = board_facts();

   facts.sw[PANVK_VIDEO_ENC_SWITCH_IDX_H264].kind = PANVK_VIDEO_ENC_SWITCH_KIND_OFF;
   facts.sw[PANVK_VIDEO_ENC_SWITCH_IDX_H264].value = 0;
   CHECK(strcmp(panvk_video_enc_profile_reported(&facts, PANVK_VIDEO_ENC_CODEC_H264,
                                                all_ready(), facts.env_on),
                "switch-off") == 0,
         "H.264 switch off not reported as switch-off");
   CHECK(strcmp(panvk_video_enc_profile_reported(&facts, PANVK_VIDEO_ENC_CODEC_H265,
                                                all_ready(), facts.env_on),
                "reported") == 0,
         "H.265 must stay reported while only H.264 is off");

   facts = board_facts();
   facts.sw[PANVK_VIDEO_ENC_SWITCH_IDX_HEVC].kind = PANVK_VIDEO_ENC_SWITCH_KIND_OFF;
   facts.sw[PANVK_VIDEO_ENC_SWITCH_IDX_HEVC].value = 0;
   CHECK(strcmp(panvk_video_enc_profile_reported(&facts, PANVK_VIDEO_ENC_CODEC_H265,
                                                all_ready(), facts.env_on),
                "switch-off") == 0,
         "H.265 switch off not reported as switch-off");
   CHECK(strcmp(panvk_video_enc_profile_reported(&facts, PANVK_VIDEO_ENC_CODEC_H264,
                                                all_ready(), facts.env_on),
                "reported") == 0,
         "H.264 must stay reported while only H.265 is off");

   facts = board_facts();
   facts.sw[PANVK_VIDEO_ENC_SWITCH_IDX_H264].kind = PANVK_VIDEO_ENC_SWITCH_KIND_OFF;
   facts.sw[PANVK_VIDEO_ENC_SWITCH_IDX_HEVC].kind = PANVK_VIDEO_ENC_SWITCH_KIND_OFF;
   CHECK(strcmp(panvk_video_enc_profile_reported(&facts, PANVK_VIDEO_ENC_CODEC_H264,
                                                all_ready(), facts.env_on),
                "switch-off") == 0 &&
            strcmp(panvk_video_enc_profile_reported(
                      &facts, PANVK_VIDEO_ENC_CODEC_H265, all_ready(),
                      facts.env_on),
                   "switch-off") == 0,
         "both switches off not reported as switch-off");

   /* 开关没读到（开发板缺省的读数 missing）也按关。 */
   facts = board_facts();
   facts.sw[PANVK_VIDEO_ENC_SWITCH_IDX_H264].kind = PANVK_VIDEO_ENC_SWITCH_KIND_MISSING;
   CHECK(strcmp(panvk_video_enc_profile_reported(&facts, PANVK_VIDEO_ENC_CODEC_H264,
                                                all_ready(), facts.env_on),
                "switch-off") == 0,
         "H.264 switch missing not reported as switch-off");
}

/* 用例 3：映射 VDPU381=1 VEPU580=2（AV1 关、没有 VDPU981 的节点）。 */
static void
test_av1_off_mapping(void)
{
   struct panvk_video_facts facts = board_facts();

   memset(facts.node_ordinal, 0, sizeof(facts.node_ordinal));
   facts.node_ordinal[VCORE_C_UNIT_VDPU381 - 1] = 1;
   facts.node_ordinal[VCORE_C_UNIT_VEPU580 - 1] = 2;
   facts.nodes_queried = 2;

   CHECK(panvk_video_enc_node(&facts) == 2u, "VEPU580 node %u (expected 2)",
         (unsigned)panvk_video_enc_node(&facts));
   CHECK(strcmp(panvk_video_enc_profile_reported(&facts, PANVK_VIDEO_ENC_CODEC_H264,
                                                all_ready(), facts.env_on),
                "reported") == 0,
         "H.264 not reported with VEPU580 at node 2");
   CHECK(strcmp(panvk_video_enc_profile_reported(&facts, PANVK_VIDEO_ENC_CODEC_H265,
                                                all_ready(), facts.env_on),
                "reported") == 0,
         "H.265 not reported with VEPU580 at node 2");
}

/* 用例 4：没有 VEPU580 的节点、0xE08 读失败、视频位 0、在运行位 0。 */
static void
test_not_capable(void)
{
   struct panvk_video_facts facts;

   facts = board_facts();
   facts.node_ordinal[VCORE_C_UNIT_VEPU580 - 1] = 0;
   CHECK(strcmp(panvk_video_enc_profile_reported(&facts, PANVK_VIDEO_ENC_CODEC_H264,
                                                all_ready(), facts.env_on),
                "node unavailable") == 0,
         "missing VEPU580 node not reported as node unavailable");

   facts = board_facts();
   facts.e08_ok = 0;
   CHECK(strcmp(panvk_video_enc_profile_reported(&facts, PANVK_VIDEO_ENC_CODEC_H264,
                                                all_ready(), facts.env_on),
                "not-capable") == 0,
         "0xE08 read failure not reported as not-capable");

   facts = board_facts();
   facts.e08_video_enable = 0;
   CHECK(strcmp(panvk_video_enc_profile_reported(&facts, PANVK_VIDEO_ENC_CODEC_H265,
                                                all_ready(), facts.env_on),
                "not-capable") == 0,
         "video enable 0 not reported as not-capable");

   facts = board_facts();
   facts.e08_running = 0;
   CHECK(strcmp(panvk_video_enc_profile_reported(&facts, PANVK_VIDEO_ENC_CODEC_H264,
                                                all_ready(), facts.env_on),
                "not-capable") == 0,
         "running 0 not reported as not-capable");
}

/* 用例 5：就绪位、RK_VK_VIDEO 的三种取值（0、1、不认的取值，经真实映射）。 */
static void
test_ready_and_env(void)
{
   struct panvk_video_facts facts = board_facts();

   /* 两位都没置：两种格式都不报，原因为就绪位。 */
   CHECK(strcmp(panvk_video_enc_profile_reported(&facts, PANVK_VIDEO_ENC_CODEC_H264, 0,
                                                facts.env_on),
                "not ready") == 0,
         "ready bits 0 (H.264) not reported as not ready");
   CHECK(strcmp(panvk_video_enc_profile_reported(&facts, PANVK_VIDEO_ENC_CODEC_H265, 0,
                                                facts.env_on),
                "not ready") == 0,
         "ready bits 0 (H.265) not reported as not ready");

   /* 只置一位时另一位仍不报。 */
   CHECK(strcmp(panvk_video_enc_profile_reported(&facts, PANVK_VIDEO_ENC_CODEC_H265,
                                                PANVK_VIDEO_CODEC_ENC_H264,
                                                facts.env_on),
                "not ready") == 0,
         "H.265 reported with only the H.264 ready bit");

   /* RK_VK_VIDEO = 0：不报，原因为环境开关。 */
   CHECK(strcmp(panvk_video_enc_profile_reported(&facts, PANVK_VIDEO_ENC_CODEC_H264,
                                                all_ready(), 0),
                "disabled by RK_VK_VIDEO") == 0,
         "RK_VK_VIDEO=0 not reported as disabled by RK_VK_VIDEO");

   /* RK_VK_VIDEO 的文本映射：被测的判定只吃算好的 env_on，文本到 env_on/env_known
    * 的换算由 panvk_video_rules.h 的 panvk_video_env_switch_from_text 负责（事实的
    * 读取端调的是它），这里真的调一遍，再把它算出的值传入判定。 */
   int known = -1;

   snprintf(facts.env_text, sizeof(facts.env_text), "%s", "1");
   facts.env_on = panvk_video_env_switch_from_text(facts.env_text, &known);
   facts.env_known = known;
   CHECK(facts.env_on == 1 && facts.env_known == 1,
         "RK_VK_VIDEO=1 mapped to on=%d known=%d", facts.env_on, facts.env_known);
   CHECK(strcmp(panvk_video_enc_profile_reported(&facts, PANVK_VIDEO_ENC_CODEC_H264,
                                                all_ready(), facts.env_on),
                "reported") == 0,
         "RK_VK_VIDEO=1 must leave the profile reported");

   snprintf(facts.env_text, sizeof(facts.env_text), "%s", "abc");
   facts.env_on = panvk_video_env_switch_from_text(facts.env_text, &known);
   facts.env_known = known;
   CHECK(facts.env_on == 1 && facts.env_known == 0,
         "RK_VK_VIDEO=abc mapped to on=%d known=%d", facts.env_on, facts.env_known);
   CHECK(strcmp(panvk_video_enc_profile_reported(&facts, PANVK_VIDEO_ENC_CODEC_H265,
                                                all_ready(), facts.env_on),
                "reported") == 0,
         "RK_VK_VIDEO=abc must leave the profile reported");

   /* "0" 经同一个映射后关闭：不认的取值按开、恰为 "0" 才关。 */
   snprintf(facts.env_text, sizeof(facts.env_text), "%s", "0");
   facts.env_on = panvk_video_env_switch_from_text(facts.env_text, &known);
   facts.env_known = known;
   CHECK(facts.env_on == 0 && facts.env_known == 1,
         "RK_VK_VIDEO=0 mapped to on=%d known=%d", facts.env_on, facts.env_known);
   CHECK(strcmp(panvk_video_enc_profile_reported(&facts, PANVK_VIDEO_ENC_CODEC_H265,
                                                all_ready(), facts.env_on),
                "disabled by RK_VK_VIDEO") == 0,
         "mapped RK_VK_VIDEO=0 not reported as disabled by RK_VK_VIDEO");
}

/* 用例 6：不受理的 profile 与格式，逐项返回对应的错误码。 */
static void
test_refused_profiles(void)
{
   VkVideoProfileInfoKHR profile;
   VkVideoEncodeH264ProfileInfoKHR h264_info;
   VkVideoEncodeH265ProfileInfoKHR h265_info;
   enum panvk_video_enc_codec codec;
   const char *reason = NULL;

   /* H.264 High 10：运行时按"只有 High 4:4:4 允许非 8 位"拒绝。 */
   make_h264_profile(&profile, &h264_info, STD_VIDEO_H264_PROFILE_IDC_HIGH,
                     VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR);
   reason = NULL;
   CHECK(panvk_video_enc_profile_check(&profile, NULL, &reason) ==
            VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
         "H.264 High 10 not refused (%s)", reason != NULL ? reason : "?");

   /* H.264 High 4:4:4：profile 不在本硬件收的三个之内。 */
   make_h264_profile(&profile, &h264_info,
                     STD_VIDEO_H264_PROFILE_IDC_HIGH_444_PREDICTIVE,
                     VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR);
   reason = NULL;
   CHECK(panvk_video_enc_profile_check(&profile, NULL, &reason) ==
            VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
         "H.264 High 4:4:4 not refused (%s)", reason != NULL ? reason : "?");
   CHECK(reason != NULL && strcmp(reason, "codec") == 0, "H.264 4:4:4 reason %s",
         reason != NULL ? reason : "?");

   /* H.264 profile 的"未定"取值。 */
   make_h264_profile(&profile, &h264_info, STD_VIDEO_H264_PROFILE_IDC_INVALID,
                     VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR);
   CHECK(panvk_video_enc_profile_check(&profile, NULL, NULL) ==
            VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
         "H.264 profile INVALID not refused");

   /* H.264 High 4:4:4 加 4:2:2：格式不受理（运行时放行这个组合，按本硬件拒绝）。 */
   make_h264_profile(&profile, &h264_info,
                     STD_VIDEO_H264_PROFILE_IDC_HIGH_444_PREDICTIVE,
                     VK_VIDEO_CHROMA_SUBSAMPLING_422_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR);
   reason = NULL;
   CHECK(panvk_video_enc_profile_check(&profile, NULL, &reason) ==
            VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR,
         "H.264 4:2:2 not refused (%s)", reason != NULL ? reason : "?");
   CHECK(reason != NULL && strcmp(reason, "format") == 0, "H.264 4:2:2 reason %s",
         reason != NULL ? reason : "?");

   /* 色度取"未定"值。 */
   make_h264_profile(&profile, &h264_info,
                     STD_VIDEO_H264_PROFILE_IDC_HIGH_444_PREDICTIVE,
                     VK_VIDEO_CHROMA_SUBSAMPLING_INVALID_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR);
   CHECK(panvk_video_enc_profile_check(&profile, NULL, NULL) ==
            VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR,
         "H.264 chroma INVALID not refused");

   /* 位深取"未定"值。 */
   make_h264_profile(&profile, &h264_info,
                     STD_VIDEO_H264_PROFILE_IDC_HIGH_444_PREDICTIVE,
                     VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_INVALID_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_INVALID_KHR);
   CHECK(panvk_video_enc_profile_check(&profile, NULL, NULL) ==
            VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR,
         "H.264 bit depth INVALID not refused");

   /* H.265 Main 10。 */
   make_h265_profile(&profile, &h265_info, STD_VIDEO_H265_PROFILE_IDC_MAIN_10,
                     VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR);
   CHECK(panvk_video_enc_profile_check(&profile, NULL, NULL) ==
            VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
         "H.265 Main 10 not refused");

   /* H.265 Main Still Picture。 */
   make_h265_profile(&profile, &h265_info,
                     STD_VIDEO_H265_PROFILE_IDC_MAIN_STILL_PICTURE,
                     VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR);
   CHECK(panvk_video_enc_profile_check(&profile, NULL, NULL) ==
            VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
         "H.265 Main Still Picture not refused");

   /* H.265 Range Extensions。 */
   make_h265_profile(&profile, &h265_info,
                     STD_VIDEO_H265_PROFILE_IDC_FORMAT_RANGE_EXTENSIONS,
                     VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR);
   CHECK(panvk_video_enc_profile_check(&profile, NULL, NULL) ==
            VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
         "H.265 Range Extensions not refused");

   /* H.265 profile 的"未定"取值。 */
   make_h265_profile(&profile, &h265_info, STD_VIDEO_H265_PROFILE_IDC_INVALID,
                     VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR);
   CHECK(panvk_video_enc_profile_check(&profile, NULL, NULL) ==
            VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
         "H.265 profile INVALID not refused");

   /* 亮度与色度位深混用（8 位与 10 位）：Main 10 组合运行时放行，按本硬件拒绝。 */
   make_h265_profile(&profile, &h265_info, STD_VIDEO_H265_PROFILE_IDC_MAIN_10,
                     VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR,
                     VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR);
   CHECK(panvk_video_enc_profile_check(&profile, NULL, NULL) ==
            VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR,
         "H.265 mixed bit depth not refused");

   /* 操作取"无"的取值。 */
   memset(&profile, 0, sizeof(profile));
   profile.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
   profile.videoCodecOperation = VK_VIDEO_CODEC_OPERATION_NONE_KHR;
   profile.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
   profile.lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
   profile.chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
   reason = NULL;
   CHECK(panvk_video_enc_profile_check(&profile, NULL, &reason) ==
            VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR,
         "NONE not refused (%s)", reason != NULL ? reason : "?");
   CHECK(reason != NULL && strcmp(reason, "operation") == 0, "NONE reason %s",
         reason != NULL ? reason : "?");

   /* 能力与质量级别的入口同样不写字段。 */
   VkVideoCapabilitiesKHR caps;
   memset(&caps, 0xAA, sizeof(caps));
   CHECK(panvk_video_enc_fill_capabilities(&profile, &caps) ==
            VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR,
         "NONE fill capabilities not refused");
   CHECK(caps.maxDpbSlots == 0xAAAAAAAAu, "refused fill wrote maxDpbSlots 0x%x",
         (unsigned)caps.maxDpbSlots);

   VkVideoEncodeQualityLevelPropertiesKHR qp;
   memset(&qp, 0xAA, sizeof(qp));
   CHECK(panvk_video_enc_fill_quality_level_properties(&profile, &qp) ==
            VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR,
         "NONE quality level not refused");
   CHECK(qp.preferredRateControlLayerCount == 0xAAAAAAAAu,
         "refused quality level wrote layer count 0x%x",
         (unsigned)qp.preferredRateControlLayerCount);

   /* 缺 profile 专用的那一项：按缺少编码信息拒绝。 */
   memset(&profile, 0, sizeof(profile));
   profile.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
   profile.videoCodecOperation = VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR;
   profile.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
   profile.lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
   profile.chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
   CHECK(panvk_video_enc_profile_check(&profile, NULL, NULL) ==
            VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
         "missing encode profile info not refused");

   /* 编码格式的枚举不复用解码的 enum panvk_video_codec：两套枚举的取值可以相同，
    * 语义不同，用哪一个由调用方的入参类型决定。这里核它声称的三件事：
    *   · 编码枚举的取值恰好是互不相同的 0～COUNT-1，个数等于 COUNT；
    *   · 按编码枚举取开关，得到的是编码的两个下标与值名（2、3），而不是解码的两个
    *     （0、1）——同一数值在编码侧的入口里是编码语义；
    *   · 只认编码枚举的 caps_get 对 COUNT 给空能力，两个取值各给非空。 */
   static const enum panvk_video_enc_codec enc_codecs[] = {
      PANVK_VIDEO_ENC_CODEC_H264,
      PANVK_VIDEO_ENC_CODEC_H265,
   };
   unsigned seen[PANVK_VIDEO_ENC_CODEC_COUNT] = {0};

   CHECK(sizeof(enc_codecs) / sizeof(enc_codecs[0]) == PANVK_VIDEO_ENC_CODEC_COUNT,
         "encode codec count %u (expected %u)",
         (unsigned)(sizeof(enc_codecs) / sizeof(enc_codecs[0])),
         (unsigned)PANVK_VIDEO_ENC_CODEC_COUNT);
   CHECK(PANVK_VIDEO_ENC_CODEC_H264 != PANVK_VIDEO_ENC_CODEC_H265,
         "encode codec enum values collide");
   for (unsigned i = 0; i < sizeof(enc_codecs) / sizeof(enc_codecs[0]); i++) {
      const unsigned value = (unsigned)enc_codecs[i];

      CHECK(value < PANVK_VIDEO_ENC_CODEC_COUNT,
            "encode codec value %u outside 0..COUNT-1", value);
      if (value < PANVK_VIDEO_ENC_CODEC_COUNT)
         seen[value]++;
   }
   for (unsigned i = 0; i < PANVK_VIDEO_ENC_CODEC_COUNT; i++) {
      CHECK(seen[i] == 1, "encode codec value %u used %u time(s), expected once", i,
            seen[i]);
   }

   CHECK(panvk_video_enc_switch_idx(PANVK_VIDEO_ENC_CODEC_H264) ==
            PANVK_VIDEO_ENC_SWITCH_IDX_H264 &&
            panvk_video_enc_switch_idx(PANVK_VIDEO_ENC_CODEC_H265) ==
               PANVK_VIDEO_ENC_SWITCH_IDX_HEVC,
         "encode switch idx %u/%u (expected %u/%u)",
         panvk_video_enc_switch_idx(PANVK_VIDEO_ENC_CODEC_H264),
         panvk_video_enc_switch_idx(PANVK_VIDEO_ENC_CODEC_H265),
         PANVK_VIDEO_ENC_SWITCH_IDX_H264, PANVK_VIDEO_ENC_SWITCH_IDX_HEVC);
   CHECK(strcmp(panvk_video_enc_switch_name(PANVK_VIDEO_ENC_CODEC_H264),
                "VideoEncodeH264") == 0 &&
            strcmp(panvk_video_enc_switch_name(PANVK_VIDEO_ENC_CODEC_H265),
                   "VideoEncodeHevc") == 0,
         "encode switch name %s/%s",
         panvk_video_enc_switch_name(PANVK_VIDEO_ENC_CODEC_H264),
         panvk_video_enc_switch_name(PANVK_VIDEO_ENC_CODEC_H265));

   codec = PANVK_VIDEO_ENC_CODEC_COUNT;
   struct panvk_video_enc_caps ecaps;
   memset(&ecaps, 0xAA, sizeof(ecaps));
   panvk_video_enc_caps_get(codec, &ecaps);
   CHECK(ecaps.max_dpb_slots == 0u && ecaps.max_bitrate == 0u,
         "caps_get with codec COUNT not empty");
   for (unsigned i = 0; i < sizeof(enc_codecs) / sizeof(enc_codecs[0]); i++) {
      memset(&ecaps, 0xAA, sizeof(ecaps));
      panvk_video_enc_caps_get(enc_codecs[i], &ecaps);
      CHECK(ecaps.max_dpb_slots == PANVK_VIDEO_ENC_MAX_DPB_SLOTS &&
               ecaps.max_bitrate != 0u,
            "caps_get with encode codec %u empty", (unsigned)enc_codecs[i]);
   }
}

/* 用例 7：解码的 profile 交给编码规则。 */
static void
test_decode_profiles_refused(void)
{
   VkVideoProfileInfoKHR profile;
   VkVideoDecodeH264ProfileInfoKHR h264_dec;
   VkVideoDecodeH265ProfileInfoKHR h265_dec;

   memset(&profile, 0, sizeof(profile));
   memset(&h264_dec, 0, sizeof(h264_dec));
   h264_dec.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PROFILE_INFO_KHR;
   h264_dec.stdProfileIdc = STD_VIDEO_H264_PROFILE_IDC_HIGH;
   h264_dec.pictureLayout = VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR;
   profile.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
   profile.pNext = &h264_dec;
   profile.videoCodecOperation = VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR;
   profile.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
   profile.lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
   profile.chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
   CHECK(panvk_video_enc_profile_check(&profile, NULL, NULL) ==
            VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR,
         "H.264 decode profile accepted by the encode rules");

   memset(&profile, 0, sizeof(profile));
   memset(&h265_dec, 0, sizeof(h265_dec));
   h265_dec.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_PROFILE_INFO_KHR;
   h265_dec.stdProfileIdc = STD_VIDEO_H265_PROFILE_IDC_MAIN;
   profile.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
   profile.pNext = &h265_dec;
   profile.videoCodecOperation = VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR;
   profile.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
   profile.lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
   profile.chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
   CHECK(panvk_video_enc_profile_check(&profile, NULL, NULL) ==
            VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR,
         "H.265 decode profile accepted by the encode rules");

   /* 解码的 AV1 与 VP9 同样不认。 */
   profile.videoCodecOperation = VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR;
   CHECK(panvk_video_enc_profile_check(&profile, NULL, NULL) ==
            VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR,
         "VP9 decode profile accepted by the encode rules");
   profile.videoCodecOperation = VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR;
   CHECK(panvk_video_enc_profile_check(&profile, NULL, NULL) ==
            VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR,
         "AV1 decode profile accepted by the encode rules");
}

/* setup 槽的有无（VUID-vkCmdEncodeVideoKHR-pEncodeInfo-08377）：maxDpbSlots 0 时不给
 * setup 槽照收；maxDpbSlots 大于 0 时不给 setup 槽拒绝，原因写字段、取值与 VUID；给了
 * setup 槽而没有图像资源同样拒绝（VUID-08215）。 */
static void
test_setup_slot(void)
{
   char why[256];

   why[0] = '\0';
   CHECK(panvk_video_enc_setup_slot_check(0u, false, false, why, sizeof(why)),
         "maxDpbSlots 0 without a setup slot is refused (%s)", why);
   why[0] = '\0';
   CHECK(panvk_video_enc_setup_slot_check(16u, true, true, why, sizeof(why)),
         "maxDpbSlots 16 with a setup slot is refused (%s)", why);

   why[0] = '\0';
   CHECK(!panvk_video_enc_setup_slot_check(16u, false, false, why, sizeof(why)),
         "maxDpbSlots 16 without a setup slot is accepted");
   CHECK(strncmp(why, "pSetupReferenceSlot value=0;", 28u) == 0 &&
            strstr(why, "maxDpbSlots 16") != NULL &&
            strstr(why, "VUID-vkCmdEncodeVideoKHR-pEncodeInfo-08377") != NULL,
         "the missing setup slot reason is \"%s\"", why);

   why[0] = '\0';
   CHECK(!panvk_video_enc_setup_slot_check(2u, true, false, why, sizeof(why)),
         "a setup slot without a picture resource is accepted");
   CHECK(strstr(why, "pPictureResource") != NULL,
         "the missing picture resource reason is \"%s\"", why);
}

/* H.265 的编码尺寸（panvk_video_enc_h265_coded_size），粒度取能力的 64×64：
 *   · FFmpeg 的 SPS 1920×1088、一致性窗口下边 4（8 行），codedExtent 1920×1080（开发板
 *     实测，ff-hevc.log）→ 收，编码尺寸 1920×1088；
 *   · 同一 SPS 无裁剪窗 → 拒，原因写 conf_win_bottom_offset；
 *   · 640×480 的 SPS、codedExtent 640×480 → 收；
 *   · 1368×768、右边 1（2 列），codedExtent 1366×768（覆盖表把 1366 补到 8 的倍数的
 *     写法）→ 收；
 *   · 宽不是 MinCbSizeY 8 的倍数（1366）→ 拒；
 *   · 左边窗非 0 → 拒；
 *   · SPS 1920×1152、下边 36：裁剪后 1080，但超出 1080 取到 64 的 1088 → 拒。 */
static void
test_h265_coded_size(void)
{
   const VkExtent2D gran = {64u, 64u};
   StdVideoH265SequenceParameterSet sps;
   VkExtent2D size;
   char why[256];

   memset(&sps, 0, sizeof(sps));
   sps.log2_min_luma_coding_block_size_minus3 = 0u;
   sps.pic_width_in_luma_samples = 1920u;
   sps.pic_height_in_luma_samples = 1088u;
   sps.flags.conformance_window_flag = 1u;
   sps.conf_win_bottom_offset = 4u;
   size.width = size.height = 0u;
   why[0] = '\0';
   CHECK(panvk_video_enc_h265_coded_size(&sps, (VkExtent2D){1920u, 1080u}, gran,
                                         &size, why, sizeof(why)) &&
            size.width == 1920u && size.height == 1088u,
         "FFmpeg 1920x1088 with bottom 4: refused or size %ux%u (%s)", size.width,
         size.height, why);

   sps.flags.conformance_window_flag = 0u;
   why[0] = '\0';
   CHECK(!panvk_video_enc_h265_coded_size(&sps, (VkExtent2D){1920u, 1080u}, gran,
                                          &size, why, sizeof(why)),
         "1920x1088 without a window is accepted for codedExtent 1920x1080");
   CHECK(strncmp(why, "conf_win_bottom_offset value=0;", 31u) == 0,
         "the reason without a window is \"%s\"", why);

   memset(&sps, 0, sizeof(sps));
   sps.pic_width_in_luma_samples = 640u;
   sps.pic_height_in_luma_samples = 480u;
   why[0] = '\0';
   CHECK(panvk_video_enc_h265_coded_size(&sps, (VkExtent2D){640u, 480u}, gran,
                                         &size, why, sizeof(why)) &&
            size.width == 640u && size.height == 480u,
         "640x480: refused (%s)", why);

   sps.pic_width_in_luma_samples = 1368u;
   sps.pic_height_in_luma_samples = 768u;
   sps.flags.conformance_window_flag = 1u;
   sps.conf_win_right_offset = 1u;
   why[0] = '\0';
   CHECK(panvk_video_enc_h265_coded_size(&sps, (VkExtent2D){1366u, 768u}, gran,
                                         &size, why, sizeof(why)) &&
            size.width == 1368u && size.height == 768u,
         "1368x768 with right 1 for 1366x768: refused (%s)", why);

   sps.pic_width_in_luma_samples = 1366u;
   sps.flags.conformance_window_flag = 0u;
   sps.conf_win_right_offset = 0u;
   why[0] = '\0';
   CHECK(!panvk_video_enc_h265_coded_size(&sps, (VkExtent2D){1366u, 768u}, gran,
                                          &size, why, sizeof(why)) &&
            strncmp(why, "pic_width_in_luma_samples value=1366;", 37u) == 0,
         "a width of 1366 (not a multiple of 8): \"%s\"", why);

   sps.pic_width_in_luma_samples = 1920u;
   sps.pic_height_in_luma_samples = 1080u;
   sps.flags.conformance_window_flag = 1u;
   sps.conf_win_left_offset = 4u;
   why[0] = '\0';
   CHECK(!panvk_video_enc_h265_coded_size(&sps, (VkExtent2D){1912u, 1080u}, gran,
                                          &size, why, sizeof(why)) &&
            strncmp(why, "conf_win_left_offset value=4;", 29u) == 0,
         "a left window: \"%s\"", why);

   memset(&sps, 0, sizeof(sps));
   sps.pic_width_in_luma_samples = 1920u;
   sps.pic_height_in_luma_samples = 1152u;
   sps.flags.conformance_window_flag = 1u;
   sps.conf_win_bottom_offset = 36u;
   why[0] = '\0';
   CHECK(!panvk_video_enc_h265_coded_size(&sps, (VkExtent2D){1920u, 1080u}, gran,
                                          &size, why, sizeof(why)) &&
            strncmp(why, "pic_height_in_luma_samples value=1152;", 38u) == 0,
         "1152 rows for codedExtent 1080: \"%s\"", why);
}

int
main(void)
{
   test_setup_slot();
   test_h265_coded_size();
   test_report_and_caps();
   test_h264_caps();
   test_h265_caps();
   test_quality_level();
   test_switches_off();
   test_av1_off_mapping();
   test_not_capable();
   test_ready_and_env();
   test_refused_profiles();
   test_decode_profiles_refused();

   if (failures) {
      printf("panvk_video_enc_rules: %d check(s) failed\n", failures);
      return 1;
   }

   printf("panvk_video_enc_rules: all checks passed\n");
   return 0;
}
