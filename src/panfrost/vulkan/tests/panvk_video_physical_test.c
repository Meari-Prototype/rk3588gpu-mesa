/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * Vulkan 视频物理设备一侧的查询单测（panvk_video_physical.c 与 panvk_device.h 的
 * 队列族计划）。
 *
 * 输入取真实值：
 *   - 视频事实用开发板实测的一套（节点 `VDPU381=1 VDPU981=2 VEPU580=3`、版本 2
 *     回填 104 字节、VideoEnable = 1、Running = 1、四个开关全开）与 AV1 关的一套
 *     （`VDPU381=1 VEPU580=2`），与 panvk_video_rules_test 相同；
 *   - 队列族、扩展、特性与两个视频查询入口走离线设备上的同一组入口（离线设备不读
 *     视频事实，测试里传入上面那套），与驱动建物理设备时用的是同一批函数；
 *   - profile 链按 FFmpeg 的 vulkan_decode.c 与一致性测试 vktVideoCapabilitiesTests
 *     的写法组织（VkVideoDecodeUsageInfoKHR 加编码专用结构）；
 *   - 枚举的"无""未定"取值各输入一遍：VK_VIDEO_CODEC_OPERATION_NONE_KHR、
 *     STD_VIDEO_H264_PROFILE_IDC_INVALID、STD_VIDEO_H265_PROFILE_IDC_INVALID、
 *     STD_VIDEO_VP9_PROFILE_INVALID、STD_VIDEO_AV1_PROFILE_INVALID；
 *   - 能力的期望值与 panvk_video_rules_test 相同（参考脚本第 4、5 节）。
 *
 * 横跨的能力数值由 panvk_video_rules.h 的同一个函数给出，这里核的是物理设备那一侧
 * 的合成：族数、扩展表、特性、查询的返回码、视频图像格式与它的建图像参数按各就绪
 * 位取值。纯函数（报告计划、队列族计划、能力、格式、图像格式查询）带就绪位入参，
 * 测试按 0、单个格式、全部三档传值；设备入口（扩展表、特性、队列族属性、两个视频
 * 查询）读的是编译期的 PANVK_VIDEO_CODECS_READY，测试的期望由该常量的位与同一份
 * 报告计划推出（不写死某几种格式），所以后续再置一位时这里不用改。"就绪位为 0
 * 时与起点逐项相同"在纯函数上传入 0 核一次，设备入口另用 RK_VK_VIDEO=0 核一次；入口层
 * 的"未就绪格式被拒"一条取一个尚未就绪的格式（当前是 AV1），六种都就绪之后跳过并列
 * 一行说明。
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

/* 开发板实测的节点映射与 0xE08 读数、四开关全开。 */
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

/* AV1 关、编码开时的节点映射：VDPU381=1、VEPU580=2（开发板实测）。 */
static struct panvk_video_facts
board_facts_no_av1(void)
{
   struct panvk_video_facts facts = board_facts();

   facts.node_ordinal[VCORE_C_UNIT_VDPU981 - 1] = 0;
   facts.e08_nodes = 4;
   return facts;
}

/* 一条 profile 链的存放处：pNext 上的结构要稳定地址，全部放在这里。 */
struct profile_chain {
   VkVideoProfileInfoKHR info;
   VkVideoDecodeUsageInfoKHR usage;
   union {
      VkVideoDecodeH264ProfileInfoKHR h264;
      VkVideoDecodeH265ProfileInfoKHR h265;
      VkVideoDecodeVP9ProfileInfoKHR vp9;
      VkVideoDecodeAV1ProfileInfoKHR av1;
      VkVideoEncodeH264ProfileInfoKHR enc_h264;
   } codec;
};

static void
profile_base(struct profile_chain *chain, VkVideoCodecOperationFlagBitsKHR op,
             VkVideoChromaSubsamplingFlagsKHR chroma,
             VkVideoComponentBitDepthFlagsKHR luma,
             VkVideoComponentBitDepthFlagsKHR chroma_depth)
{
   memset(chain, 0, sizeof(*chain));
   chain->info.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
   chain->info.videoCodecOperation = op;
   chain->info.chromaSubsampling = chroma;
   chain->info.lumaBitDepth = luma;
   chain->info.chromaBitDepth = chroma_depth;
   chain->usage.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_USAGE_INFO_KHR;
   chain->usage.videoUsageHints = VK_VIDEO_DECODE_USAGE_DEFAULT_KHR;
}

static void
profile_h264(struct profile_chain *chain, StdVideoH264ProfileIdc idc,
             VkVideoDecodeH264PictureLayoutFlagBitsKHR layout,
             VkVideoChromaSubsamplingFlagsKHR chroma,
             VkVideoComponentBitDepthFlagsKHR luma,
             VkVideoComponentBitDepthFlagsKHR chroma_depth)
{
   profile_base(chain, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, chroma,
                luma, chroma_depth);
   chain->codec.h264.sType =
      VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PROFILE_INFO_KHR;
   chain->codec.h264.stdProfileIdc = idc;
   chain->codec.h264.pictureLayout = layout;
   chain->usage.pNext = &chain->codec.h264;
   chain->info.pNext = &chain->usage;
}

static void
profile_h265(struct profile_chain *chain, StdVideoH265ProfileIdc idc,
             VkVideoChromaSubsamplingFlagsKHR chroma,
             VkVideoComponentBitDepthFlagsKHR luma,
             VkVideoComponentBitDepthFlagsKHR chroma_depth)
{
   profile_base(chain, VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR, chroma,
                luma, chroma_depth);
   chain->codec.h265.sType =
      VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_PROFILE_INFO_KHR;
   chain->codec.h265.stdProfileIdc = idc;
   chain->usage.pNext = &chain->codec.h265;
   chain->info.pNext = &chain->usage;
}

static void
profile_vp9(struct profile_chain *chain, StdVideoVP9Profile std_profile,
            VkVideoChromaSubsamplingFlagsKHR chroma,
            VkVideoComponentBitDepthFlagsKHR luma,
            VkVideoComponentBitDepthFlagsKHR chroma_depth)
{
   profile_base(chain, VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR, chroma,
                luma, chroma_depth);
   chain->codec.vp9.sType =
      VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_PROFILE_INFO_KHR;
   chain->codec.vp9.stdProfile = std_profile;
   chain->usage.pNext = &chain->codec.vp9;
   chain->info.pNext = &chain->usage;
}

static void
profile_av1(struct profile_chain *chain, StdVideoAV1Profile std_profile,
            VkBool32 film_grain, VkVideoChromaSubsamplingFlagsKHR chroma,
            VkVideoComponentBitDepthFlagsKHR luma,
            VkVideoComponentBitDepthFlagsKHR chroma_depth)
{
   profile_base(chain, VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR, chroma,
                luma, chroma_depth);
   chain->codec.av1.sType =
      VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_PROFILE_INFO_KHR;
   chain->codec.av1.stdProfile = std_profile;
   chain->codec.av1.filmGrainSupport = film_grain;
   chain->usage.pNext = &chain->codec.av1;
   chain->info.pNext = &chain->usage;
}

#define PROFILE_8BIT                                                           \
   VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,                                    \
   VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,                                     \
   VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR

#define PROFILE_10BIT                                                          \
   VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,                                    \
   VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR,                                    \
   VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR

static void
h264_8bit(struct profile_chain *chain, StdVideoH264ProfileIdc idc)
{
   profile_h264(chain, idc, VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR,
                PROFILE_8BIT);
}

/* H.264 编码 profile：pNext 上是编码专用的 profile 结构。编码的受理规则只按
 * profile 的操作与 profile 结构判，用途结构不在这一条链上（本文件的解码链挂的是
 * VkVideoDecodeUsageInfoKHR，编码不能照用）。 */
static void
h264_encode_8bit(struct profile_chain *chain, StdVideoH264ProfileIdc idc)
{
   memset(chain, 0, sizeof(*chain));
   chain->info.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
   chain->info.videoCodecOperation =
      VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR;
   chain->info.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
   chain->info.lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
   chain->info.chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
   chain->codec.enc_h264.sType =
      VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_PROFILE_INFO_KHR;
   chain->codec.enc_h264.stdProfileIdc = idc;
   chain->info.pNext = &chain->codec.enc_h264;
}

static void
h265_10bit(struct profile_chain *chain, StdVideoH265ProfileIdc idc)
{
   profile_h265(chain, idc, PROFILE_10BIT);
}

/* 能力的输出：主结构加 pNext 上解码与编码专用的能力结构。 */
struct caps_chain {
   VkVideoCapabilitiesKHR caps;
   VkVideoDecodeCapabilitiesKHR decode;
   union {
      VkVideoDecodeH264CapabilitiesKHR h264;
      VkVideoDecodeH265CapabilitiesKHR h265;
      VkVideoDecodeVP9CapabilitiesKHR vp9;
      VkVideoDecodeAV1CapabilitiesKHR av1;
   } codec;
};

static void
caps_chain_init(struct caps_chain *chain, enum panvk_video_codec codec)
{
   memset(chain, 0, sizeof(*chain));
   chain->caps.sType = VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR;
   chain->decode.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_CAPABILITIES_KHR;

   switch (codec) {
   case PANVK_VIDEO_CODEC_H264:
      chain->codec.h264.sType =
         VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_CAPABILITIES_KHR;
      chain->decode.pNext = &chain->codec.h264;
      break;
   case PANVK_VIDEO_CODEC_H265_MAIN:
   case PANVK_VIDEO_CODEC_H265_MAIN10:
      chain->codec.h265.sType =
         VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_CAPABILITIES_KHR;
      chain->decode.pNext = &chain->codec.h265;
      break;
   case PANVK_VIDEO_CODEC_VP9_PROFILE0:
   case PANVK_VIDEO_CODEC_VP9_PROFILE2:
      chain->codec.vp9.sType =
         VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_CAPABILITIES_KHR;
      chain->decode.pNext = &chain->codec.vp9;
      break;
   case PANVK_VIDEO_CODEC_AV1_MAIN:
      chain->codec.av1.sType =
         VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_CAPABILITIES_KHR;
      chain->decode.pNext = &chain->codec.av1;
      break;
   default:
      break;
   }
   chain->caps.pNext = &chain->decode;
}

/* ------------------------------------------------------------------ */
/* 1. 报告计划与队列族                                                 */
/* ------------------------------------------------------------------ */

static void
test_reported_codecs(void)
{
   struct panvk_video_facts facts = board_facts();
   struct panvk_video_facts no_av1 = board_facts_no_av1();

   /* 就绪位全 0：一个格式都不报，与没有视频代码的设备相同。 */
   CHECK(panvk_video_reported_codecs(&facts, 0) == 0,
         "ready 0 still reports codecs");

   /* 只有 H.264 就绪：只报这一位。 */
   CHECK(panvk_video_reported_codecs(
            &facts, PANVK_VIDEO_CODEC_BIT(PANVK_VIDEO_CODEC_H264)) ==
            PANVK_VIDEO_CODEC_BIT(PANVK_VIDEO_CODEC_H264),
         "H.264-only ready mask reports other rows");

   /* 全部就绪：六行都报。 */
   CHECK(panvk_video_reported_codecs(&facts, PANVK_VIDEO_CODECS_ALL) ==
            PANVK_VIDEO_CODECS_ALL,
         "all-ready reports 0x%x of 0x3f",
         (unsigned)panvk_video_reported_codecs(&facts, PANVK_VIDEO_CODECS_ALL));

   /* AV1 关（VDPU981 没有节点）：AV1 一行不报，其余五行照报。 */
   CHECK(panvk_video_reported_codecs(&no_av1, PANVK_VIDEO_CODECS_ALL) ==
            (PANVK_VIDEO_CODECS_ALL &
             ~PANVK_VIDEO_CODEC_BIT(PANVK_VIDEO_CODEC_AV1_MAIN)),
         "AV1-off facts still report the AV1 row");

   /* RK_VK_VIDEO=0：全部不报。 */
   facts.env_on = 0;
   CHECK(panvk_video_reported_codecs(&facts, PANVK_VIDEO_CODECS_ALL) == 0,
         "RK_VK_VIDEO=0 still reports codecs");
}

static void
test_queue_family_plan(void)
{
   /* Windows 上稀疏绑定关，BIND 族不报；就绪位为 0 时只有 GPU 一族，与起点相同。
    * 这个单测只在 Windows x64 上运行，族号按 Windows 的排序。 */
   static const uint32_t families[] = {
      PANVK_QUEUE_FAMILY_GPU,
      PANVK_QUEUE_FAMILY_BIND,
      PANVK_QUEUE_FAMILY_VIDEO_DECODE,
   };
   uint32_t count;

   /* 就绪位全 0：族数与起点相同（GPU 一族）。 */
   count = 0;
   for (unsigned i = 0; i < ARRAY_SIZE(families); i++) {
      if (panvk_queue_family_reported(families[i], false, 0))
         count++;
   }
   CHECK(count == 1, "ready 0 reports %u queue families, start had 1", count);

   /* 只有 H.264：视频族报出，总数 2。 */
   count = 0;
   for (unsigned i = 0; i < ARRAY_SIZE(families); i++) {
      if (panvk_queue_family_reported(
             families[i], false,
             PANVK_VIDEO_CODEC_BIT(PANVK_VIDEO_CODEC_H264)))
         count++;
   }
   CHECK(count == 2, "H.264-only reports %u queue families, want 2", count);

   /* 全部格式：仍是 2（视频族只有一条队列族）。 */
   count = 0;
   for (unsigned i = 0; i < ARRAY_SIZE(families); i++) {
      if (panvk_queue_family_reported(families[i], false,
                                      PANVK_VIDEO_CODECS_ALL))
         count++;
   }
   CHECK(count == 2, "all-ready reports %u queue families, want 2", count);

   /* 稀疏绑定也报的目标：BIND 与视频族都在时是 3 族。 */
   count = 0;
   for (unsigned i = 0; i < ARRAY_SIZE(families); i++) {
      if (panvk_queue_family_reported(families[i], true,
                                      PANVK_VIDEO_CODECS_ALL))
         count++;
   }
   CHECK(count == 3, "sparse plus video reports %u queue families, want 3",
         count);

   /* 族号：Windows 上 GPU = 0、视频族 = 1、BIND = 2。 */
   CHECK(PANVK_QUEUE_FAMILY_GPU == 0, "GPU family is %u, want 0",
         (unsigned)PANVK_QUEUE_FAMILY_GPU);
   CHECK(PANVK_QUEUE_FAMILY_VIDEO_DECODE == 1,
         "video family is %u, want 1",
         (unsigned)PANVK_QUEUE_FAMILY_VIDEO_DECODE);
   CHECK(PANVK_QUEUE_FAMILY_BIND == 2, "bind family is %u, want 2",
         (unsigned)PANVK_QUEUE_FAMILY_BIND);
}

static void
test_codec_operations(void)
{
   CHECK(panvk_video_codec_operations(0) == 0,
         "0 codec bits still report operations");

   CHECK(panvk_video_codec_operations(
            PANVK_VIDEO_CODEC_BIT(PANVK_VIDEO_CODEC_H264)) ==
            VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR,
         "H.264 bits map to other operations");

   CHECK(panvk_video_codec_operations(
            PANVK_VIDEO_CODEC_BIT(PANVK_VIDEO_CODEC_H265_MAIN10)) ==
            VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR,
         "H.265 Main10 bits map to other operations");

   CHECK(panvk_video_codec_operations(
            PANVK_VIDEO_CODEC_BIT(PANVK_VIDEO_CODEC_VP9_PROFILE2)) ==
            VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR,
         "VP9 profile 2 bits map to other operations");

   CHECK(panvk_video_codec_operations(
            PANVK_VIDEO_CODEC_BIT(PANVK_VIDEO_CODEC_AV1_MAIN)) ==
            VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR,
         "AV1 bits map to other operations");

   CHECK(panvk_video_codec_operations(PANVK_VIDEO_CODECS_ALL) ==
            (VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR |
             VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR |
             VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR |
             VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR),
         "all codecs map to 0x%x",
         (unsigned)panvk_video_codec_operations(PANVK_VIDEO_CODECS_ALL));
}

/* ------------------------------------------------------------------ */
/* 2. 能力查询                                                         */
/* ------------------------------------------------------------------ */

static void
check_caps_common(const struct caps_chain *chain)
{
   CHECK(chain->caps.flags ==
            VK_VIDEO_CAPABILITY_SEPARATE_REFERENCE_IMAGES_BIT_KHR,
         "capability flags are 0x%x, want SEPARATE_REFERENCE_IMAGES",
         (unsigned)chain->caps.flags);
   CHECK(chain->caps.minBitstreamBufferOffsetAlignment == 1,
         "bitstream offset alignment is %llu, want 1",
         (unsigned long long)chain->caps.minBitstreamBufferOffsetAlignment);
   CHECK(chain->caps.minBitstreamBufferSizeAlignment == 1,
         "bitstream size alignment is %llu, want 1",
         (unsigned long long)chain->caps.minBitstreamBufferSizeAlignment);
   CHECK(chain->decode.flags ==
            VK_VIDEO_DECODE_CAPABILITY_DPB_AND_OUTPUT_COINCIDE_BIT_KHR,
         "decode capability flags are 0x%x, want DPB_AND_OUTPUT_COINCIDE",
         (unsigned)chain->decode.flags);
}

static void
test_capabilities_h264(void)
{
   struct panvk_video_facts facts = board_facts();
   struct profile_chain profile;
   struct caps_chain chain;
   const char *reason = NULL;
   VkResult result;

   h264_8bit(&profile, STD_VIDEO_H264_PROFILE_IDC_MAIN);

   /* 就绪位全 0：这个格式不报，返回 CODEC_NOT_SUPPORTED，原因是 lib-not-ready。 */
   caps_chain_init(&chain, PANVK_VIDEO_CODEC_H264);
   result = panvk_video_capabilities(&facts, 0, &profile.info, &chain.caps,
                                     &reason);
   CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
         "ready 0 returned 0x%x, want CODEC_NOT_SUPPORTED", (unsigned)result);
   CHECK(reason != NULL && strcmp(reason, "lib-not-ready") == 0,
         "ready 0 reason is %s, want lib-not-ready",
         reason ? reason : "(null)");

   /* 只有 H.264 就绪：照单赋值与参考脚本第 4、5 节相同。 */
   caps_chain_init(&chain, PANVK_VIDEO_CODEC_H264);
   result = panvk_video_capabilities(
      &facts, PANVK_VIDEO_CODEC_BIT(PANVK_VIDEO_CODEC_H264), &profile.info,
      &chain.caps, NULL);
   CHECK(result == VK_SUCCESS, "H.264 capabilities returned 0x%x",
         (unsigned)result);
   if (result == VK_SUCCESS) {
      check_caps_common(&chain);
      CHECK(chain.caps.pictureAccessGranularity.width == 16 &&
               chain.caps.pictureAccessGranularity.height == 16,
            "H.264 access granularity is %ux%u, want 16x16",
            chain.caps.pictureAccessGranularity.width,
            chain.caps.pictureAccessGranularity.height);
      CHECK(chain.caps.minCodedExtent.width == 64 &&
               chain.caps.minCodedExtent.height == 64,
            "H.264 minCodedExtent is %ux%u, want 64x64",
            chain.caps.minCodedExtent.width, chain.caps.minCodedExtent.height);
      CHECK(chain.caps.maxCodedExtent.width == 8192 &&
               chain.caps.maxCodedExtent.height == 4352,
            "H.264 maxCodedExtent is %ux%u, want 8192x4352 (VDPU381 H.264 8K30)",
            chain.caps.maxCodedExtent.width, chain.caps.maxCodedExtent.height);
      CHECK(chain.caps.maxDpbSlots == 17 &&
               chain.caps.maxActiveReferencePictures == 16,
            "H.264 DPB is %u slots / %u refs, want 17 / 16",
            chain.caps.maxDpbSlots, chain.caps.maxActiveReferencePictures);
      CHECK(strcmp(chain.caps.stdHeaderVersion.extensionName,
                   VK_STD_VULKAN_VIDEO_CODEC_H264_DECODE_EXTENSION_NAME) == 0,
            "H.264 std header name is %s",
            chain.caps.stdHeaderVersion.extensionName);
      CHECK(chain.caps.stdHeaderVersion.specVersion ==
               VK_STD_VULKAN_VIDEO_CODEC_H264_DECODE_SPEC_VERSION,
            "H.264 std header version is %u",
            chain.caps.stdHeaderVersion.specVersion);
      CHECK(chain.codec.h264.maxLevelIdc == STD_VIDEO_H264_LEVEL_IDC_6_0,
            "H.264 maxLevelIdc is %u, want 6.0",
            (unsigned)chain.codec.h264.maxLevelIdc);
      CHECK(chain.codec.h264.fieldOffsetGranularity.x == 0 &&
               chain.codec.h264.fieldOffsetGranularity.y == 0,
            "H.264 field offset granularity is %d,%d, want 0,0",
            chain.codec.h264.fieldOffsetGranularity.x,
            chain.codec.h264.fieldOffsetGranularity.y);
   }

   /* 只有 H.264 就绪、H.265 Main 10 的位尚未置时，Main 10 的 profile 不报：
    * 返回 CODEC_NOT_SUPPORTED，原因同一个。 */
   {
      struct profile_chain h265;
      struct caps_chain h265_chain;

      h265_10bit(&h265, STD_VIDEO_H265_PROFILE_IDC_MAIN_10);
      caps_chain_init(&h265_chain, PANVK_VIDEO_CODEC_H265_MAIN10);
      reason = NULL;
      result = panvk_video_capabilities(
         &facts, PANVK_VIDEO_CODEC_BIT(PANVK_VIDEO_CODEC_H264), &h265.info,
         &h265_chain.caps, &reason);
      CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
            "H.264-ready H.265 Main 10 query returned 0x%x", (unsigned)result);
      CHECK(reason != NULL && strcmp(reason, "lib-not-ready") == 0,
            "H.265 Main 10 reason is %s, want lib-not-ready",
            reason ? reason : "(null)");
   }
}

static void
test_capabilities_other_codecs(void)
{
   struct panvk_video_facts facts = board_facts();
   struct profile_chain profile;
   struct caps_chain chain;
   VkResult result;

   /* H.265 Main10：64～8192 × 4352，17 槽、15 个活动参考，级别 6.1。 */
   h265_10bit(&profile, STD_VIDEO_H265_PROFILE_IDC_MAIN_10);
   caps_chain_init(&chain, PANVK_VIDEO_CODEC_H265_MAIN10);
   result = panvk_video_capabilities(&facts, PANVK_VIDEO_CODECS_ALL,
                                     &profile.info, &chain.caps, NULL);
   CHECK(result == VK_SUCCESS, "H.265 capabilities returned 0x%x",
         (unsigned)result);
   if (result == VK_SUCCESS) {
      check_caps_common(&chain);
      CHECK(chain.caps.pictureAccessGranularity.width == 64 &&
               chain.caps.pictureAccessGranularity.height == 64,
            "H.265 access granularity is %ux%u, want 64x64",
            chain.caps.pictureAccessGranularity.width,
            chain.caps.pictureAccessGranularity.height);
      CHECK(chain.caps.maxCodedExtent.width == 8192 &&
               chain.caps.maxCodedExtent.height == 4352,
            "H.265 maxCodedExtent is %ux%u, want 8192x4352",
            chain.caps.maxCodedExtent.width, chain.caps.maxCodedExtent.height);
      CHECK(chain.caps.maxDpbSlots == 17 &&
               chain.caps.maxActiveReferencePictures == 15,
            "H.265 DPB is %u slots / %u refs, want 17 / 15",
            chain.caps.maxDpbSlots, chain.caps.maxActiveReferencePictures);
      CHECK(chain.codec.h265.maxLevelIdc == STD_VIDEO_H265_LEVEL_IDC_6_1,
            "H.265 maxLevelIdc is %u, want 6.1",
            (unsigned)chain.codec.h265.maxLevelIdc);
   }

   /* VP9 profile 0：9 槽、3 个活动参考，级别 6.1。 */
   profile_vp9(&profile, STD_VIDEO_VP9_PROFILE_0, PROFILE_8BIT);
   caps_chain_init(&chain, PANVK_VIDEO_CODEC_VP9_PROFILE0);
   result = panvk_video_capabilities(&facts, PANVK_VIDEO_CODECS_ALL,
                                     &profile.info, &chain.caps, NULL);
   CHECK(result == VK_SUCCESS, "VP9 capabilities returned 0x%x",
         (unsigned)result);
   if (result == VK_SUCCESS) {
      check_caps_common(&chain);
      CHECK(chain.caps.maxDpbSlots == 9 &&
               chain.caps.maxActiveReferencePictures == 3,
            "VP9 DPB is %u slots / %u refs, want 9 / 3",
            chain.caps.maxDpbSlots, chain.caps.maxActiveReferencePictures);
      CHECK(chain.codec.vp9.maxLevel == STD_VIDEO_VP9_LEVEL_6_1,
            "VP9 maxLevel is %u, want 6.1",
            (unsigned)chain.codec.vp9.maxLevel);
   }

   /* AV1 Main：9 槽、7 个活动参考，级别 5.1，4096 × 2304。 */
   profile_av1(&profile, STD_VIDEO_AV1_PROFILE_MAIN, VK_TRUE, PROFILE_8BIT);
   caps_chain_init(&chain, PANVK_VIDEO_CODEC_AV1_MAIN);
   result = panvk_video_capabilities(&facts, PANVK_VIDEO_CODECS_ALL,
                                     &profile.info, &chain.caps, NULL);
   CHECK(result == VK_SUCCESS, "AV1 capabilities returned 0x%x",
         (unsigned)result);
   if (result == VK_SUCCESS) {
      check_caps_common(&chain);
      CHECK(chain.caps.maxDpbSlots == 9 &&
               chain.caps.maxActiveReferencePictures == 7,
            "AV1 DPB is %u slots / %u refs, want 9 / 7",
            chain.caps.maxDpbSlots, chain.caps.maxActiveReferencePictures);
      CHECK(chain.caps.maxCodedExtent.width == 4096 &&
               chain.caps.maxCodedExtent.height == 2304,
            "AV1 maxCodedExtent is %ux%u, want 4096x2304",
            chain.caps.maxCodedExtent.width, chain.caps.maxCodedExtent.height);
      CHECK(chain.codec.av1.maxLevel == STD_VIDEO_AV1_LEVEL_5_1,
            "AV1 maxLevel is %u, want 5.1",
            (unsigned)chain.codec.av1.maxLevel);
   }

   /* AV1 关的事实：AV1 行不报，即使就绪位为全 1。 */
   {
      struct panvk_video_facts no_av1 = board_facts_no_av1();

      profile_av1(&profile, STD_VIDEO_AV1_PROFILE_MAIN, VK_FALSE, PROFILE_8BIT);
      caps_chain_init(&chain, PANVK_VIDEO_CODEC_AV1_MAIN);
      result = panvk_video_capabilities(&no_av1, PANVK_VIDEO_CODECS_ALL,
                                        &profile.info, &chain.caps, NULL);
      CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
            "AV1-off query returned 0x%x", (unsigned)result);
   }
}

static void
test_unhandled_profiles(void)
{
   struct panvk_video_facts facts = board_facts();
   struct profile_chain profile;
   struct caps_chain chain;
   VkResult result;

   caps_chain_init(&chain, PANVK_VIDEO_CODEC_H264);

   /* H.264 High 10（8 位的行只收 8 位）：运行时的 profile 组合约束先拒绝，
    * 与 panvk_video_rules_test 的期望相同（CODEC_NOT_SUPPORTED）。 */
   profile_h264(&profile, STD_VIDEO_H264_PROFILE_IDC_HIGH,
                VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR,
                VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
                VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR,
                VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR);
   result = panvk_video_capabilities(&facts, PANVK_VIDEO_CODECS_ALL,
                                     &profile.info, &chain.caps, NULL);
   CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
         "H.264 High 10 returned 0x%x, want CODEC_NOT_SUPPORTED",
         (unsigned)result);

   /* H.264 4:2:2：同样由运行时的组合约束拒绝（CODEC_NOT_SUPPORTED）。 */
   profile_h264(&profile, STD_VIDEO_H264_PROFILE_IDC_MAIN,
                VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR,
                VK_VIDEO_CHROMA_SUBSAMPLING_422_BIT_KHR,
                VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
                VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR);
   result = panvk_video_capabilities(&facts, PANVK_VIDEO_CODECS_ALL,
                                     &profile.info, &chain.caps, NULL);
   CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
         "H.264 4:2:2 returned 0x%x, want CODEC_NOT_SUPPORTED",
         (unsigned)result);

   /* H.264 分平面交错：pictureLayout 不支持。 */
   profile_h264(
      &profile, STD_VIDEO_H264_PROFILE_IDC_MAIN,
      VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_INTERLACED_SEPARATE_PLANES_BIT_KHR,
      PROFILE_8BIT);
   result = panvk_video_capabilities(&facts, PANVK_VIDEO_CODECS_ALL,
                                     &profile.info, &chain.caps, NULL);
   CHECK(result == VK_ERROR_VIDEO_PICTURE_LAYOUT_NOT_SUPPORTED_KHR,
         "H.264 separate planes returned 0x%x, want PICTURE_LAYOUT",
         (unsigned)result);

   /* 枚举的未定取值：编码操作的 NONE、各格式的 INVALID。 */
   {
      struct profile_chain op_none;
      struct profile_chain h265_invalid;
      struct profile_chain vp9_invalid;
      struct profile_chain av1_invalid;

      memset(&op_none, 0, sizeof(op_none));
      op_none.info.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
      op_none.info.videoCodecOperation = VK_VIDEO_CODEC_OPERATION_NONE_KHR;
      op_none.info.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
      op_none.info.lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
      op_none.info.chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
      result = panvk_video_capabilities(&facts, PANVK_VIDEO_CODECS_ALL,
                                        &op_none.info, &chain.caps, NULL);
      CHECK(result == VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR,
            "NONE operation returned 0x%x, want OPERATION_NOT_SUPPORTED",
            (unsigned)result);

      profile_h264(&profile, STD_VIDEO_H264_PROFILE_IDC_INVALID,
                   VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR,
                   PROFILE_8BIT);
      result = panvk_video_capabilities(&facts, PANVK_VIDEO_CODECS_ALL,
                                        &profile.info, &chain.caps, NULL);
      CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
            "H.264 INVALID profile returned 0x%x", (unsigned)result);

      profile_h265(&h265_invalid, STD_VIDEO_H265_PROFILE_IDC_INVALID,
                   PROFILE_8BIT);
      result = panvk_video_capabilities(&facts, PANVK_VIDEO_CODECS_ALL,
                                        &h265_invalid.info, &chain.caps, NULL);
      CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
            "H.265 INVALID profile returned 0x%x", (unsigned)result);

      profile_vp9(&vp9_invalid, STD_VIDEO_VP9_PROFILE_INVALID, PROFILE_8BIT);
      result = panvk_video_capabilities(&facts, PANVK_VIDEO_CODECS_ALL,
                                        &vp9_invalid.info, &chain.caps, NULL);
      CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
            "VP9 INVALID profile returned 0x%x", (unsigned)result);

      profile_av1(&av1_invalid, STD_VIDEO_AV1_PROFILE_INVALID, VK_FALSE,
                  PROFILE_8BIT);
      result = panvk_video_capabilities(&facts, PANVK_VIDEO_CODECS_ALL,
                                        &av1_invalid.info, &chain.caps, NULL);
      CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
            "AV1 INVALID profile returned 0x%x", (unsigned)result);
   }
}

/* ------------------------------------------------------------------ */
/* 3. 视频图像格式                                                     */
/* ------------------------------------------------------------------ */

static void
check_format_entry(VkFormat format, VkImageUsageFlags usage)
{
   VkVideoFormatPropertiesKHR props;

   memset(&props, 0, sizeof(props));
   props.sType = VK_STRUCTURE_TYPE_VIDEO_FORMAT_PROPERTIES_KHR;

   CHECK(panvk_video_format_entry(format, usage, &props) == 1,
         "format %d has no entry", (int)format);
   CHECK(props.format == format, "entry format is %d, want %d",
         (int)props.format, (int)format);
   CHECK(props.imageType == VK_IMAGE_TYPE_2D, "entry type is %d, want 2D",
         (int)props.imageType);
   CHECK(props.imageTiling == VK_IMAGE_TILING_OPTIMAL,
         "entry tiling is %d, want OPTIMAL", (int)props.imageTiling);
   CHECK(props.imageCreateFlags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
         "entry flags 0x%x lack MUTABLE_FORMAT",
         (unsigned)props.imageCreateFlags);
   CHECK(props.imageCreateFlags & VK_IMAGE_CREATE_EXTENDED_USAGE_BIT,
         "entry flags 0x%x lack EXTENDED_USAGE",
         (unsigned)props.imageCreateFlags);
   CHECK(props.imageCreateFlags &
            VK_IMAGE_CREATE_VIDEO_PROFILE_INDEPENDENT_BIT_KHR,
         "entry flags 0x%x lack VIDEO_PROFILE_INDEPENDENT",
         (unsigned)props.imageCreateFlags);
   CHECK(!(props.imageCreateFlags & VK_IMAGE_CREATE_DISJOINT_BIT),
         "entry flags 0x%x contain DISJOINT",
         (unsigned)props.imageCreateFlags);
   CHECK((props.imageUsageFlags & usage) == usage,
         "entry usage 0x%x lacks requested 0x%x",
         (unsigned)props.imageUsageFlags, (unsigned)usage);
   CHECK(props.imageUsageFlags & VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR,
         "entry usage 0x%x lacks DECODE_DST",
         (unsigned)props.imageUsageFlags);
   CHECK(props.imageUsageFlags & VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR,
         "entry usage 0x%x lacks DECODE_DPB",
         (unsigned)props.imageUsageFlags);
   CHECK(props.imageUsageFlags & VK_IMAGE_USAGE_SAMPLED_BIT,
         "entry usage 0x%x lacks SAMPLED", (unsigned)props.imageUsageFlags);
   CHECK(props.imageUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
         "entry usage 0x%x lacks TRANSFER_SRC",
         (unsigned)props.imageUsageFlags);
   CHECK(props.imageUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT,
         "entry usage 0x%x lacks TRANSFER_DST",
         (unsigned)props.imageUsageFlags);
   CHECK(props.componentMapping.r == VK_COMPONENT_SWIZZLE_IDENTITY &&
            props.componentMapping.g == VK_COMPONENT_SWIZZLE_IDENTITY &&
            props.componentMapping.b == VK_COMPONENT_SWIZZLE_IDENTITY &&
            props.componentMapping.a == VK_COMPONENT_SWIZZLE_IDENTITY,
         "entry component mapping is not identity");
}

static void
test_format_entries(void)
{
   const VkImageUsageFlags dst = VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR;
   const VkImageUsageFlags dpb = VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR;

   check_format_entry(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, dst);
   check_format_entry(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, dpb | dst);
   check_format_entry(VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16,
                      dst);

   /* 编码输入位只报在 8 位 NV12 上；10 位 G10X6 即使查询带 ENCODE_SRC 也不报
    * 虚假的 ENCODE_SRC 位（它的格式特性里没有编码输入位）。 */
   {
      const VkImageUsageFlags src = VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR |
                                    VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                    VK_IMAGE_USAGE_SAMPLED_BIT;
      VkVideoFormatPropertiesKHR nv12, p010;

      memset(&nv12, 0, sizeof(nv12));
      nv12.sType = VK_STRUCTURE_TYPE_VIDEO_FORMAT_PROPERTIES_KHR;
      CHECK(panvk_video_format_entry(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, src,
                                     &nv12) == 1,
            "NV12 encode src has no video format entry");
      CHECK((nv12.imageUsageFlags & VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR) != 0,
            "NV12 entry usage 0x%x lost ENCODE_SRC",
            (unsigned)nv12.imageUsageFlags);

      memset(&p010, 0, sizeof(p010));
      p010.sType = VK_STRUCTURE_TYPE_VIDEO_FORMAT_PROPERTIES_KHR;
      CHECK(panvk_video_format_entry(
               VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16, src,
               &p010) == 1,
            "G10X6 encode src has no video format entry");
      CHECK((p010.imageUsageFlags & VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR) == 0,
            "G10X6 entry usage 0x%x reports ENCODE_SRC without the feature bit",
            (unsigned)p010.imageUsageFlags);
      CHECK((p010.imageUsageFlags & VK_IMAGE_USAGE_SAMPLED_BIT) != 0 &&
               (p010.imageUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0,
            "G10X6 entry usage 0x%x lost SAMPLED/TRANSFER_SRC",
            (unsigned)p010.imageUsageFlags);
   }

   /* 不是本硬件收的视频格式：不填。 */
   {
      VkVideoFormatPropertiesKHR props;

      memset(&props, 0, sizeof(props));
      CHECK(panvk_video_format_entry(VK_FORMAT_G16_B16R16_2PLANE_420_UNORM,
                                     dst, &props) == 0,
            "G16_B16R16 2-plane got a video format entry");
      CHECK(panvk_video_format_entry(VK_FORMAT_UNDEFINED, dst, &props) == 0,
            "VK_FORMAT_UNDEFINED got a video format entry");
   }
}

static void
test_format_list(void)
{
   const VkImageUsageFlags dst = VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR;
   const VkImageUsageFlags dpb = VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR;
   struct panvk_video_facts facts = board_facts();
   struct profile_chain p0, p1;
   VkFormat format = VK_FORMAT_UNDEFINED;
   const char *reason = NULL;
   VkResult result = VK_SUCCESS;

   /* 没有 profile 列表 / 列表为空：0 个格式。 */
   CHECK(panvk_video_formats_for_profiles(&facts, PANVK_VIDEO_CODECS_ALL, NULL,
                                          0, dst, &format, &result,
                                          &reason) ==
            PANVK_VIDEO_FORMAT_LIST_NO_PROFILE,
         "empty profile list is not NO_PROFILE");
   CHECK(reason != NULL && strcmp(reason, "no-profile-list") == 0,
         "empty profile list reason is %s", reason ? reason : "(null)");
   CHECK(result == VK_SUCCESS, "empty profile list returned 0x%x",
         (unsigned)result);

   /* 一项 8 位 H.264：NV12。 */
   h264_8bit(&p0, STD_VIDEO_H264_PROFILE_IDC_MAIN);
   CHECK(panvk_video_formats_for_profiles(&facts, PANVK_VIDEO_CODECS_ALL,
                                          &p0.info, 1, dst, &format, &result,
                                          &reason) == PANVK_VIDEO_FORMAT_LIST_OK,
         "single 8-bit profile is not OK (reason %s)",
         reason ? reason : "(null)");
   CHECK(format == VK_FORMAT_G8_B8R8_2PLANE_420_UNORM,
         "8-bit profile format is %d, want NV12", (int)format);

   /* 一项 10 位 H.265 Main10，DPB 用途：P010 的三平面打包形式。 */
   h265_10bit(&p0, STD_VIDEO_H265_PROFILE_IDC_MAIN_10);
   format = VK_FORMAT_UNDEFINED;
   CHECK(panvk_video_formats_for_profiles(&facts, PANVK_VIDEO_CODECS_ALL,
                                          &p0.info, 1, dpb, &format, &result,
                                          &reason) == PANVK_VIDEO_FORMAT_LIST_OK,
         "single 10-bit profile is not OK (reason %s)",
         reason ? reason : "(null)");
   CHECK(format == VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16,
         "10-bit profile format is %d, want G10X6 2-plane", (int)format);

   /* 只有解码 profile 的列表带编码输入用途（FFmpeg vulkan_decode.c 在设备同报
    * 编码与解码时给解码格式查询拼 VIDEO_ENCODE_SRC）：编码位不参与校验，10 位
    * 解码的 P010 仍然报出（修前按格式特性过滤成 0 个格式，hwrc -40）。 */
   {
      const VkImageUsageFlags dec_enc =
         dpb | VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR;

      h265_10bit(&p0, STD_VIDEO_H265_PROFILE_IDC_MAIN_10);
      format = VK_FORMAT_UNDEFINED;
      CHECK(panvk_video_formats_for_profiles(
               &facts,
               PANVK_VIDEO_CODECS_ALL | PANVK_VIDEO_CODECS_ENC_READY,
               &p0.info, 1, dec_enc, &format, &result, &reason) ==
               PANVK_VIDEO_FORMAT_LIST_OK,
            "10-bit decode profile with ENCODE_SRC usage is not OK (reason %s)",
            reason ? reason : "(null)");
      CHECK(format == VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16,
            "10-bit decode profile with ENCODE_SRC format is %d, want G10X6",
            (int)format);
   }

   /* 两项都是 8 位：取共同的一种格式（NV12）。 */
   {
      struct profile_chain h264, vp9;
      VkVideoProfileInfoKHR two[2];

      h264_8bit(&h264, STD_VIDEO_H264_PROFILE_IDC_HIGH);
      profile_vp9(&vp9, STD_VIDEO_VP9_PROFILE_0, PROFILE_8BIT);
      two[0] = h264.info;
      two[1] = vp9.info;
      format = VK_FORMAT_UNDEFINED;
      CHECK(panvk_video_formats_for_profiles(&facts, PANVK_VIDEO_CODECS_ALL,
                                              two, 2, dst, &format, &result,
                                              &reason) ==
               PANVK_VIDEO_FORMAT_LIST_OK,
            "two 8-bit profiles are not OK (reason %s)",
            reason ? reason : "(null)");
      CHECK(format == VK_FORMAT_G8_B8R8_2PLANE_420_UNORM,
            "two 8-bit profiles format is %d, want NV12", (int)format);
   }

   /* 8 位与 10 位混用：没有一种格式同时满足，0 个格式。 */
   {
      struct profile_chain h264, h265;
      VkVideoProfileInfoKHR two[2];

      h264_8bit(&h264, STD_VIDEO_H264_PROFILE_IDC_MAIN);
      h265_10bit(&h265, STD_VIDEO_H265_PROFILE_IDC_MAIN_10);
      two[0] = h264.info;
      two[1] = h265.info;
      format = VK_FORMAT_UNDEFINED;
      CHECK(panvk_video_formats_for_profiles(&facts, PANVK_VIDEO_CODECS_ALL,
                                              two, 2, dst, &format, &result,
                                              &reason) ==
               PANVK_VIDEO_FORMAT_LIST_EMPTY,
            "8-bit plus 10-bit is not EMPTY (reason %s)",
            reason ? reason : "(null)");
      CHECK(reason != NULL && strcmp(reason, "format-mix") == 0,
            "mixed formats reason is %s", reason ? reason : "(null)");
   }

   /* 编码用途：本硬件没有编码。 */
   h264_8bit(&p1, STD_VIDEO_H264_PROFILE_IDC_MAIN);
   CHECK(panvk_video_formats_for_profiles(
            &facts, PANVK_VIDEO_CODECS_ALL, &p1.info, 1,
            VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR, &format, &result,
            &reason) == PANVK_VIDEO_FORMAT_LIST_USAGE_REFUSED,
         "encode usage is not USAGE_REFUSED");
   CHECK(reason != NULL && strcmp(reason, "encode-usage") == 0,
         "encode usage reason is %s", reason ? reason : "(null)");

   /* 一位视频用途都没有：0 个格式（不是视频查询）。 */
   CHECK(panvk_video_formats_for_profiles(&facts, PANVK_VIDEO_CODECS_ALL,
                                          &p1.info, 1, VK_IMAGE_USAGE_SAMPLED_BIT,
                                          &format, &result,
                                          &reason) ==
            PANVK_VIDEO_FORMAT_LIST_USAGE_REFUSED,
         "sampled-only usage is not USAGE_REFUSED");

   /* 就绪位全 0：列出的 profile 不报，返回 CODEC_NOT_SUPPORTED。 */
   result = VK_SUCCESS;
   h264_8bit(&p0, STD_VIDEO_H264_PROFILE_IDC_MAIN);
   CHECK(panvk_video_formats_for_profiles(&facts, 0, &p0.info, 1, dst, &format,
                                          &result, &reason) ==
            PANVK_VIDEO_FORMAT_LIST_REFUSED,
         "ready 0 formats are not REFUSED");
   CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
         "ready 0 formats returned 0x%x", (unsigned)result);

   /* 不受理的 profile：整个查询返回它的错误码。 */
   profile_h264(&p0, STD_VIDEO_H264_PROFILE_IDC_MAIN,
                VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR,
                VK_VIDEO_CHROMA_SUBSAMPLING_422_BIT_KHR,
                VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
                VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR);
   result = VK_SUCCESS;
   CHECK(panvk_video_formats_for_profiles(&facts, PANVK_VIDEO_CODECS_ALL,
                                          &p0.info, 1, dst, &format, &result,
                                          &reason) ==
            PANVK_VIDEO_FORMAT_LIST_REFUSED,
         "4:2:2 profile formats are not REFUSED");
   CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
         "4:2:2 profile formats returned 0x%x", (unsigned)result);
}

/* 报出的格式必须撑得住所报的用途：格式特性里没有对应的视频位时回 0 个格式。
 *
 * 判据取自 CTS 的 video.formats 组（vktVideoCapabilitiesTests.cpp 的 formats::test）：
 * 它按 kUsageToFeatureMap 把用途换成格式特性位，对报出的每个格式核
 * vkGetPhysicalDeviceFormatProperties2 的最优 tiling 特性里有这一位。本硬件编码只做
 * 8 位 4:2:0，编码两位只挂在 NV12 上（panvk_video_format_features），所以"10 位解码
 * profile + 编码用途"这种组合必须在格式列表里回 0 个格式：报 P010 出去就与格式特性
 * 对不上（CTS 的 video.formats.decode_av1_*_encode_{dpb,src}_420_10bit 两条 Fail 就
 * 是这么来的）。8 位的同一组合不受影响，仍是 NV12。 */
static void
test_format_list_usage_features(void)
{
   const uint32_t ready = PANVK_VIDEO_CODECS_ALL | PANVK_VIDEO_CODECS_ENC_READY;
   struct panvk_video_facts facts = board_facts();
   struct profile_chain h265, av1, av1_8bit;
   struct {
      VkImageUsageFlags usage;
      VkFormatFeatureFlags2 feature;
      const char *name;
   } map[] = {
      {VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR,
       VK_FORMAT_FEATURE_2_VIDEO_DECODE_OUTPUT_BIT_KHR, "decode dst"},
      {VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR,
       VK_FORMAT_FEATURE_2_VIDEO_DECODE_DPB_BIT_KHR, "decode dpb"},
      {VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR,
       VK_FORMAT_FEATURE_2_VIDEO_ENCODE_INPUT_BIT_KHR, "encode src"},
      {VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR,
       VK_FORMAT_FEATURE_2_VIDEO_ENCODE_DPB_BIT_KHR, "encode dpb"},
   };
   VkResult result = VK_SUCCESS;
   const char *reason = NULL;

   h265_10bit(&h265, STD_VIDEO_H265_PROFILE_IDC_MAIN_10);
   profile_av1(&av1, STD_VIDEO_AV1_PROFILE_MAIN, VK_FALSE, PROFILE_10BIT);
   profile_av1(&av1_8bit, STD_VIDEO_AV1_PROFILE_MAIN, VK_FALSE, PROFILE_8BIT);

   /* 10 位的解码 profile 配编码 DPB：0 个格式，原因 format-features。 */
   {
      VkFormat format = VK_FORMAT_UNDEFINED;

      reason = NULL;
      CHECK(panvk_video_formats_for_profiles(
               &facts, ready, &h265.info, 1,
               VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR, &format, &result,
               &reason) == PANVK_VIDEO_FORMAT_LIST_EMPTY,
            "10-bit H.265 with encode DPB is not EMPTY (reason %s)",
            reason ? reason : "(null)");
      CHECK(reason != NULL && strcmp(reason, "format-features") == 0,
            "10-bit H.265 with encode DPB reason is %s",
            reason ? reason : "(null)");
      CHECK(format == VK_FORMAT_UNDEFINED,
            "10-bit H.265 with encode DPB wrote format %d", (int)format);
   }

   /* CTS 的那两条：AV1 解码 profile（10 位）+ 编码 DPB / 编码输入，都回 0 个格式。 */
   {
      VkFormat format = VK_FORMAT_UNDEFINED;

      reason = NULL;
      CHECK(panvk_video_formats_for_profiles(
               &facts, ready, &av1.info, 1,
               VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR, &format, &result,
               &reason) == PANVK_VIDEO_FORMAT_LIST_EMPTY,
            "10-bit AV1 with encode DPB is not EMPTY (reason %s)",
            reason ? reason : "(null)");
      CHECK(reason != NULL && strcmp(reason, "format-features") == 0,
            "10-bit AV1 with encode DPB reason is %s",
            reason ? reason : "(null)");

      /* 10 位 AV1 解码 profile + 纯 ENCODE_SRC（CTS 的
       * decode_av1_g10x6_..._encode_src_420_10bit）：没有解码用途，编码输入位
       * 按格式特性过滤成 0 个格式。 */
      reason = NULL;
      format = VK_FORMAT_UNDEFINED;
      CHECK(panvk_video_formats_for_profiles(
               &facts, ready, &av1.info, 1,
               VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR, &format, &result,
               &reason) == PANVK_VIDEO_FORMAT_LIST_EMPTY,
            "10-bit AV1 with pure encode src is not EMPTY (reason %s)",
            reason ? reason : "(null)");
      CHECK(reason != NULL && strcmp(reason, "format-features") == 0,
            "10-bit AV1 with pure encode src reason is %s",
            reason ? reason : "(null)");
      CHECK(format == VK_FORMAT_UNDEFINED,
            "10-bit AV1 with pure encode src wrote format %d", (int)format);

      /* FFmpeg 的混合位查询（DECODE_DST | DECODE_DPB | TRANSFER_SRC | SAMPLED |
       * ENCODE_SRC）：解码用途在场，编码输入位不参与校验，合法的 P010 解码格式
       * 照报（修前按格式特性过滤成 0 个格式，hwrc -40）。 */
      reason = NULL;
      format = VK_FORMAT_UNDEFINED;
      CHECK(panvk_video_formats_for_profiles(
               &facts, ready, &av1.info, 1,
               VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR |
                  VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR |
                  VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                  VK_IMAGE_USAGE_SAMPLED_BIT |
                  VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR,
               &format, &result, &reason) == PANVK_VIDEO_FORMAT_LIST_OK,
            "10-bit AV1 with mixed decode/encode src is not OK (reason %s)",
            reason ? reason : "(null)");
      CHECK(format == VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16,
            "10-bit AV1 with mixed decode/encode src format is %d, want P010",
            (int)format);
      if (format == VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16) {
         VkVideoFormatPropertiesKHR props;

         memset(&props, 0, sizeof(props));
         props.sType = VK_STRUCTURE_TYPE_VIDEO_FORMAT_PROPERTIES_KHR;
         CHECK(panvk_video_format_entry(
                  format,
                  VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR |
                     VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR |
                     VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                     VK_IMAGE_USAGE_SAMPLED_BIT |
                     VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR,
                  &props) == 1,
               "P010 mixed entry is missing");
         CHECK((props.imageUsageFlags &
                VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR) == 0,
               "P010 mixed entry usage 0x%x reports ENCODE_SRC",
               (unsigned)props.imageUsageFlags);
      }
   }

   /* 10 位的解码用途照旧：P010，并且特性里有解码两位。 */
   {
      VkFormat format = VK_FORMAT_UNDEFINED;
      const VkFormatFeatureFlags2 features =
         panvk_video_format_features(&facts, ready,
                                     VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16);

      CHECK(panvk_video_formats_for_profiles(
               &facts, ready, &h265.info, 1,
               VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR, &format, &result,
               &reason) == PANVK_VIDEO_FORMAT_LIST_OK,
            "10-bit H.265 with decode DPB is not OK (reason %s)",
            reason ? reason : "(null)");
      CHECK(format == VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16,
            "10-bit H.265 with decode DPB format is %d", (int)format);
      CHECK((features & VK_FORMAT_FEATURE_2_VIDEO_DECODE_DPB_BIT_KHR) != 0,
            "P010 features 0x%llx lack the decode DPB bit",
            (unsigned long long)features);
   }

   /* 8 位的同一组合仍报 NV12：CTS 的 8 位两条（decode_av1_g8_b8r8_..._encode_*）
    * 一直是 Pass，这一条盯住改动没有把它们收掉。 */
   {
      VkFormat format = VK_FORMAT_UNDEFINED;

      CHECK(panvk_video_formats_for_profiles(
               &facts, ready, &av1_8bit.info, 1,
               VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR, &format, &result,
               &reason) == PANVK_VIDEO_FORMAT_LIST_OK,
            "8-bit AV1 with encode DPB is not OK (reason %s)",
            reason ? reason : "(null)");
      CHECK(format == VK_FORMAT_G8_B8R8_2PLANE_420_UNORM,
            "8-bit AV1 with encode DPB format is %d, want NV12", (int)format);

      format = VK_FORMAT_UNDEFINED;
      CHECK(panvk_video_formats_for_profiles(
               &facts, ready, &av1_8bit.info, 1,
               VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR, &format, &result,
               &reason) == PANVK_VIDEO_FORMAT_LIST_OK,
            "8-bit AV1 with encode src is not OK (reason %s)",
            reason ? reason : "(null)");
      CHECK(format == VK_FORMAT_G8_B8R8_2PLANE_420_UNORM,
            "8-bit AV1 with encode src format is %d, want NV12", (int)format);
   }

   /* 一般的不变式（CTS 逐条核的就是它）：四种用途在两种解码 profile 下逐个查，
    * 凡查出来的格式，它的格式特性里必须带上这一位。 */
   for (unsigned p = 0; p < 2; p++) {
      const VkVideoProfileInfoKHR *profile =
         p == 0 ? &h265.info : &av1.info;

      for (unsigned i = 0; i < ARRAY_SIZE(map); i++) {
         VkFormat format = VK_FORMAT_UNDEFINED;

         if (panvk_video_formats_for_profiles(&facts, ready, profile, 1,
                                              map[i].usage, &format, &result,
                                              &reason) !=
             PANVK_VIDEO_FORMAT_LIST_OK)
            continue;

         /* 只有解码 profile 的查询里，编码输入位按 FFmpeg 的拼接放行、不要求
          * 格式带 ENCODE_INPUT 特性（见 panvk_video_formats_for_profiles 的
          * format-features 一段）。 */
         if (map[i].usage == VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR)
            continue;

         CHECK((panvk_video_format_features(&facts, ready, format) &
                map[i].feature) != 0,
               "profile %u %s reports format %d without its feature bit",
               p, map[i].name, (int)format);
      }
   }
}

/* ------------------------------------------------------------------ */
/* 4. 图像格式查询的视频用途                                           */
/* ------------------------------------------------------------------ */

static void
test_image_format_check(void)
{
   const VkImageUsageFlags dst = VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR;
   struct profile_chain profile;
   VkVideoProfileListInfoKHR list;
   const char *reason = NULL;
   VkResult result;

   /* 不是视频用途：放行。 */
   result = panvk_video_check_image_format(&offline->pdev,
                                           PANVK_VIDEO_CODECS_ALL,
                                           VK_IMAGE_USAGE_SAMPLED_BIT, 0, NULL,
                                           &reason);
   CHECK(result == VK_SUCCESS, "sampled-only image usage is refused with 0x%x",
         (unsigned)result);

   /* 编码用途：IMAGE_USAGE_NOT_SUPPORTED。 */
   reason = NULL;
   result = panvk_video_check_image_format(
      &offline->pdev, PANVK_VIDEO_CODECS_ALL,
      VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR, 0, NULL, &reason);
   CHECK(result == VK_ERROR_IMAGE_USAGE_NOT_SUPPORTED_KHR,
         "encode usage returned 0x%x, want IMAGE_USAGE_NOT_SUPPORTED",
         (unsigned)result);
   CHECK(reason != NULL && strcmp(reason, "encode-usage") == 0,
         "encode usage reason is %s", reason ? reason : "(null)");

   /* 解码用途没有 profile 列表：Vulkan 1.0 的 vkGetPhysicalDeviceImageFormatProperties
    * 没有 profile 列表（也不该有），不能按 VkImageCreateInfo 的 VUID 04815 拒绝；
    * 按设备报出的视频格式合集核对用途后放行。 */
   reason = NULL;
   result = panvk_video_check_image_format(&offline->pdev,
                                           PANVK_VIDEO_CODECS_ALL, dst, 0, NULL,
                                           &reason);
   CHECK(result == VK_SUCCESS,
         "decode usage without profiles returned 0x%x, want success",
         (unsigned)result);

   /* 同一路径的 DPB 用途（CTS 的 *_layered_dpb 组查的就是这一个）。 */
   result = panvk_video_check_image_format(
      &offline->pdev, PANVK_VIDEO_CODECS_ALL,
      VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR, 0, NULL, &reason);
   CHECK(result == VK_SUCCESS,
         "decode DPB usage without profiles returned 0x%x, want success",
         (unsigned)result);

   /* 与 profile 无关的图像（maintenance1 的那一位）不受 profile 列表这一条。 */
   result = panvk_video_check_image_format(
      &offline->pdev, PANVK_VIDEO_CODECS_ALL, dst,
      VK_IMAGE_CREATE_VIDEO_PROFILE_INDEPENDENT_BIT_KHR, NULL, &reason);
   CHECK(result == VK_SUCCESS,
         "profile-independent image is refused with 0x%x", (unsigned)result);

   /* 列出的 profile 在就绪位全 0 时不报：CODEC_NOT_SUPPORTED，reason lib-not-ready。 */
   h264_8bit(&profile, STD_VIDEO_H264_PROFILE_IDC_MAIN);
   list = (VkVideoProfileListInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR,
      .profileCount = 1,
      .pProfiles = &profile.info,
   };
   reason = NULL;
   result = panvk_video_check_image_format(&offline->pdev, 0, dst, 0, &list,
                                           &reason);
   CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
         "ready 0 image format returned 0x%x", (unsigned)result);
   CHECK(reason != NULL && strcmp(reason, "lib-not-ready") == 0,
         "ready 0 image format reason is %s", reason ? reason : "(null)");

   /* 就绪位为 H.264 时同一个查询放行。 */
   result = panvk_video_check_image_format(
      &offline->pdev, PANVK_VIDEO_CODEC_BIT(PANVK_VIDEO_CODEC_H264), dst, 0,
      &list, &reason);
   CHECK(result == VK_SUCCESS, "H.264-ready image format returned 0x%x",
         (unsigned)result);
}

/* ------------------------------------------------------------------ */
/* 5. 离线设备上的入口                                                 */
/* ------------------------------------------------------------------ */

static VkPhysicalDevice
pdev_handle(void)
{
   return panvk_physical_device_to_handle(&offline->pdev);
}

static void
test_extension_feature_gate(void)
{
   struct vk_device_extension_table ext;
   struct vk_features features;
   struct panvk_video_facts facts;
   struct panvk_video_report report;
   bool any, h264, h265, vp9, av1;

   /* 视频扩展与特性跟就绪位一起报。期望由编译期的就绪位与报告计划推出：开发板事实
    * 下哪一种格式的计划行为真、它的位又置了，就报它的扩展与特性；任一行报出时再报
    * queue、decode_queue 与 maintenance1/2。 */
   offline->pdev.video = board_facts();
   facts = offline->pdev.video;
   panvk_video_plan(&facts, PANVK_VIDEO_CODECS_READY, &report);
   any = report.reported_count > 0;
   h264 = report.rows[PANVK_VIDEO_CODEC_H264].reported;
   h265 = report.rows[PANVK_VIDEO_CODEC_H265_MAIN].reported ||
          report.rows[PANVK_VIDEO_CODEC_H265_MAIN10].reported;
   vp9 = report.rows[PANVK_VIDEO_CODEC_VP9_PROFILE0].reported ||
         report.rows[PANVK_VIDEO_CODEC_VP9_PROFILE2].reported;
   av1 = report.rows[PANVK_VIDEO_CODEC_AV1_MAIN].reported;

   panvk_per_arch(get_physical_device_extensions)(&offline->pdev, &ext);
   CHECK(ext.KHR_video_queue == any && ext.KHR_video_decode_queue == any &&
            ext.KHR_video_decode_h264 == h264 &&
            ext.KHR_video_decode_h265 == h265 &&
            ext.KHR_video_decode_vp9 == vp9 &&
            ext.KHR_video_decode_av1 == av1 &&
            ext.KHR_video_maintenance1 == any &&
            ext.KHR_video_maintenance2 == any,
         "video extensions do not follow the ready mask 0x%x (any %d h264 %d "
         "h265 %d vp9 %d av1 %d)", (unsigned)PANVK_VIDEO_CODECS_READY, (int)any,
         (int)h264, (int)h265, (int)vp9, (int)av1);

   panvk_per_arch(get_physical_device_features)(&offline->instance,
                                                &offline->pdev, &features);
   CHECK(features.videoMaintenance1 == any &&
            features.videoMaintenance2 == any &&
            features.videoDecodeVP9 == vp9,
         "video features do not follow the ready bits (any %d vp9 %d)",
         (int)any, (int)vp9);

   /* 就绪位为 0 的那一档：报告计划一行都不报，扩展与特性因此逐项与起点相同。
    * 设备入口的 READY 是编译期常量、没法在测试里置为 0，所以在纯函数上传入 0 核
    * 这一档（扩展与特性都由同一个报告计划推出来）。 */
   facts = board_facts();
   {
      struct panvk_video_report report;

      panvk_video_plan(&facts, 0, &report);
      CHECK(report.reported_count == 0,
            "ready mask 0 reports %u codec rows", report.reported_count);
   }
   CHECK(panvk_video_reported_codecs(&facts, 0) == 0,
         "ready mask 0 reports codecs at the device side");

   /* RK_VK_VIDEO=0：就绪位不为 0 也一项都不报，设备入口与起点逐项相同。 */
   facts.env_on = 0;
   offline->pdev.video = facts;

   panvk_per_arch(get_physical_device_extensions)(&offline->pdev, &ext);
   CHECK(!ext.KHR_video_queue && !ext.KHR_video_decode_queue &&
            !ext.KHR_video_decode_h264 && !ext.KHR_video_decode_h265 &&
            !ext.KHR_video_decode_vp9 && !ext.KHR_video_decode_av1 &&
            !ext.KHR_video_maintenance1 && !ext.KHR_video_maintenance2,
         "RK_VK_VIDEO=0 still reports video extensions");

   panvk_per_arch(get_physical_device_features)(&offline->instance,
                                                &offline->pdev, &features);
   CHECK(!features.videoMaintenance1 && !features.videoMaintenance2 &&
            !features.videoDecodeVP9,
         "RK_VK_VIDEO=0 still reports video features");

   /* 起点上的两项照旧：同步 2 与几何着色的开关与视频无关。 */
   CHECK(ext.KHR_synchronization2, "synchronization2 is not reported");
}

static void
test_queue_family_entrypoint(void)
{
   VkQueueFamilyProperties2 props[2];
   VkQueueFamilyVideoPropertiesKHR video[2];
   VkQueueFamilyQueryResultStatusPropertiesKHR query_status[2];
   VkQueueFamilyGlobalPriorityPropertiesKHR priority[2];
   uint32_t count = ARRAY_SIZE(props);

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

   /* 离线设备上传入开发板的事实。族数与视频族的编解码操作位由就绪位与报告计划推出：
    * 任一种格式报出时报 GPU 与视频解码两族，视频族只含报出格式的操作位。就绪位为
    * 0 时只有 GPU 一族的断言在 test_queue_family_plan 里传入 0 核。 */
   offline->pdev.video = board_facts();
   {
      const uint32_t reported =
         panvk_video_reported_codecs(&offline->pdev.video,
                                     PANVK_VIDEO_CODECS_READY);
      const VkVideoCodecOperationFlagsKHR expected_ops =
         panvk_video_codec_operations(reported);

      panvk_GetPhysicalDeviceQueueFamilyProperties2(pdev_handle(), &count, props);
      CHECK(count == (reported != 0u ? 2u : 1u),
            "ready mask 0x%x reports %u queue families, want %u",
            (unsigned)PANVK_VIDEO_CODECS_READY, count,
            reported != 0u ? 2u : 1u);
      if (count >= 1) {
         /* 族 0 是 GPU：各项与起点相同。 */
         CHECK(props[0].queueFamilyProperties.queueFlags ==
                  (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT |
                   VK_QUEUE_TRANSFER_BIT),
               "GPU family flags are 0x%x",
               (unsigned)props[0].queueFamilyProperties.queueFlags);
         CHECK(props[0].queueFamilyProperties.queueCount == 1,
               "GPU family queue count is %u",
               props[0].queueFamilyProperties.queueCount);
         CHECK(props[0].queueFamilyProperties.timestampValidBits == 0,
               "offline GPU timestampValidBits is %u, want 0",
               props[0].queueFamilyProperties.timestampValidBits);
         CHECK(props[0].queueFamilyProperties.minImageTransferGranularity.depth ==
                  1,
               "GPU family granularity is %u,%u,%u",
               props[0].queueFamilyProperties.minImageTransferGranularity.width,
               props[0].queueFamilyProperties.minImageTransferGranularity.height,
               props[0].queueFamilyProperties.minImageTransferGranularity.depth);
         CHECK(video[0].videoCodecOperations == 0,
               "GPU family reports video operations 0x%x",
               (unsigned)video[0].videoCodecOperations);
         CHECK(query_status[0].queryResultStatusSupport == VK_FALSE,
               "GPU family claims query result status support");
         CHECK(priority[0].priorityCount == 0,
               "offline GPU family reports %u global priorities",
               priority[0].priorityCount);
      }

      if (count >= 2) {
         /* 族 1 是视频解码：只有解码位（不带 TRANSFER）、一条队列、时间戳 0、编解码
          * 操作位由已就绪的格式推出、查询结果状态支持、全局优先级只报 MEDIUM。 */
         CHECK(props[1].queueFamilyProperties.queueFlags ==
                  VK_QUEUE_VIDEO_DECODE_BIT_KHR,
               "video family flags are 0x%x, want VIDEO_DECODE only",
               (unsigned)props[1].queueFamilyProperties.queueFlags);
         CHECK(props[1].queueFamilyProperties.queueCount == 1,
               "video family queue count is %u, want 1",
               props[1].queueFamilyProperties.queueCount);
         CHECK(props[1].queueFamilyProperties.timestampValidBits == 0,
               "video family timestampValidBits is %u, want 0",
               props[1].queueFamilyProperties.timestampValidBits);
         CHECK(props[1].queueFamilyProperties.minImageTransferGranularity.width ==
                  1 &&
                  props[1].queueFamilyProperties.minImageTransferGranularity.height ==
                     1 &&
                  props[1].queueFamilyProperties.minImageTransferGranularity.depth ==
                     1,
               "video family granularity is %u,%u,%u, want 1,1,1",
               props[1].queueFamilyProperties.minImageTransferGranularity.width,
               props[1].queueFamilyProperties.minImageTransferGranularity.height,
               props[1].queueFamilyProperties.minImageTransferGranularity.depth);
         CHECK(video[1].videoCodecOperations == expected_ops,
               "video family codec operations are 0x%x, want 0x%x",
               (unsigned)video[1].videoCodecOperations,
               (unsigned)expected_ops);
         CHECK(query_status[1].queryResultStatusSupport == VK_TRUE,
               "video family does not report query result status support");
         CHECK(priority[1].priorityCount == 1 &&
                  priority[1].priorities[0] == VK_QUEUE_GLOBAL_PRIORITY_MEDIUM,
               "video family global priorities are %u / 0x%x, want 1 MEDIUM",
               priority[1].priorityCount, (unsigned)priority[1].priorities[0]);
      }
   }
}

static void
test_video_query_entrypoints(void)
{
   struct profile_chain h264;
   struct profile_chain enc_h264;
   struct profile_chain av1;
   struct caps_chain chain;
   VkVideoProfileListInfoKHR list;
   VkPhysicalDeviceVideoFormatInfoKHR format_info;
   VkVideoFormatPropertiesKHR format_props;
   uint32_t count;
   VkResult result;

   /* 已就绪的 H.264：能力查询成功，格式查询回一项 NV12。 */
   h264_8bit(&h264, STD_VIDEO_H264_PROFILE_IDC_MAIN);

   caps_chain_init(&chain, PANVK_VIDEO_CODEC_H264);
   result = panvk_GetPhysicalDeviceVideoCapabilitiesKHR(pdev_handle(),
                                                        &h264.info,
                                                        &chain.caps);
   CHECK(result == VK_SUCCESS,
         "H.264 entrypoint capabilities returned 0x%x", (unsigned)result);
   if (result == VK_SUCCESS) {
      check_caps_common(&chain);
      CHECK(chain.caps.pictureAccessGranularity.width == 16 &&
               chain.caps.pictureAccessGranularity.height == 16,
            "H.264 entrypoint access granularity is %ux%u, want 16x16",
            chain.caps.pictureAccessGranularity.width,
            chain.caps.pictureAccessGranularity.height);
   }

   list = (VkVideoProfileListInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR,
      .profileCount = 1,
      .pProfiles = &h264.info,
   };
   format_info = (VkPhysicalDeviceVideoFormatInfoKHR){
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_FORMAT_INFO_KHR,
      .pNext = &list,
      .imageUsage = VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR,
   };

   count = 0;
   result = panvk_GetPhysicalDeviceVideoFormatPropertiesKHR(
      pdev_handle(), &format_info, &count, NULL);
   CHECK(result == VK_SUCCESS,
         "H.264 entrypoint formats returned 0x%x", (unsigned)result);
   CHECK(count == 1, "H.264 entrypoint reports %u formats, want 1", count);

   memset(&format_props, 0, sizeof(format_props));
   format_props.sType = VK_STRUCTURE_TYPE_VIDEO_FORMAT_PROPERTIES_KHR;
   count = 1;
   result = panvk_GetPhysicalDeviceVideoFormatPropertiesKHR(
      pdev_handle(), &format_info, &count, &format_props);
   CHECK(result == VK_SUCCESS && count == 1,
         "H.264 entrypoint data call returned 0x%x with %u formats",
         (unsigned)result, count);
   CHECK(format_props.format == VK_FORMAT_G8_B8R8_2PLANE_420_UNORM,
         "H.264 entrypoint format is %d, want NV12", (int)format_props.format);
   CHECK(format_props.imageType == VK_IMAGE_TYPE_2D &&
            format_props.imageTiling == VK_IMAGE_TILING_OPTIMAL,
         "H.264 entrypoint type/tiling are %d/%d, want 2D/OPTIMAL",
         (int)format_props.imageType, (int)format_props.imageTiling);
   CHECK((format_props.imageCreateFlags &
          (VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT |
           VK_IMAGE_CREATE_EXTENDED_USAGE_BIT |
           VK_IMAGE_CREATE_VIDEO_PROFILE_INDEPENDENT_BIT_KHR)) ==
            (VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT |
             VK_IMAGE_CREATE_EXTENDED_USAGE_BIT |
             VK_IMAGE_CREATE_VIDEO_PROFILE_INDEPENDENT_BIT_KHR) &&
            !(format_props.imageCreateFlags & VK_IMAGE_CREATE_DISJOINT_BIT),
         "H.264 entrypoint create flags are 0x%x",
         (unsigned)format_props.imageCreateFlags);
   CHECK((format_props.imageUsageFlags &
          (VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR |
           VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR |
           VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
           VK_IMAGE_USAGE_TRANSFER_DST_BIT)) ==
            (VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR |
             VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR |
             VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
             VK_IMAGE_USAGE_TRANSFER_DST_BIT),
         "H.264 entrypoint usage flags are 0x%x",
         (unsigned)format_props.imageUsageFlags);

   /* 未就绪格式的入口层拒绝：取 AV1（本测试置位时它仍未就绪）。能力查询与格式查询
    * 都按 CODEC_NOT_SUPPORTED 拒绝，count 不写。六种格式的位都置了之后没有未就绪的
    * 格式可查，这一条跳过——"就绪位全 0 时不报"由纯函数传入 0 与后面的 RK_VK_VIDEO=0
    * 两条覆盖。 */
   if (!(PANVK_VIDEO_CODECS_READY &
         PANVK_VIDEO_CODEC_BIT(PANVK_VIDEO_CODEC_AV1_MAIN))) {
      profile_av1(&av1, STD_VIDEO_AV1_PROFILE_MAIN, VK_TRUE, PROFILE_8BIT);

      caps_chain_init(&chain, PANVK_VIDEO_CODEC_AV1_MAIN);
      result = panvk_GetPhysicalDeviceVideoCapabilitiesKHR(pdev_handle(),
                                                           &av1.info,
                                                           &chain.caps);
      CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
            "AV1 entrypoint capabilities returned 0x%x, want CODEC_NOT_SUPPORTED",
            (unsigned)result);

      list = (VkVideoProfileListInfoKHR){
         .sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR,
         .profileCount = 1,
         .pProfiles = &av1.info,
      };
      format_info = (VkPhysicalDeviceVideoFormatInfoKHR){
         .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_FORMAT_INFO_KHR,
         .pNext = &list,
         .imageUsage = VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR,
      };

      count = 0;
      result = panvk_GetPhysicalDeviceVideoFormatPropertiesKHR(
         pdev_handle(), &format_info, &count, NULL);
      CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
            "AV1 entrypoint formats returned 0x%x, want CODEC_NOT_SUPPORTED",
            (unsigned)result);
      CHECK(count == 0, "refused format query wrote count %u", count);
   } else {
      printf("panvk_video_physical: every codec row is ready; the entrypoint "
             "not-ready case is skipped\n");
   }

   /* 编码用途 + H.264 编码 profile：就绪位置了 H.264 之后编码输入不再整族按
    * IMAGE_USAGE_NOT_SUPPORTED 拒绝，改按列出的编码 profile 判。这里用真正的 H.264
    * 编码 profile 链（之前用的是解码 profile 链）：回一项 NV12，且报出的图像用途里有
    * 编码输入、没有解码的两位。 */
   h264_encode_8bit(&enc_h264, STD_VIDEO_H264_PROFILE_IDC_MAIN);
   list = (VkVideoProfileListInfoKHR){
      .sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR,
      .profileCount = 1,
      .pProfiles = &enc_h264.info,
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
         "entrypoint encode usage with an H.264 encode profile returned 0x%x "
         "with %u format(s), want success with 1",
         (unsigned)result, count);
   if (result == VK_SUCCESS && count == 1u) {
      memset(&format_props, 0, sizeof(format_props));
      format_props.sType = VK_STRUCTURE_TYPE_VIDEO_FORMAT_PROPERTIES_KHR;
      count = 1;
      result = panvk_GetPhysicalDeviceVideoFormatPropertiesKHR(
         pdev_handle(), &format_info, &count, &format_props);
      CHECK(result == VK_SUCCESS && count == 1u,
            "entrypoint encode usage data call returned 0x%x with %u format(s)",
            (unsigned)result, count);
      CHECK(format_props.format == VK_FORMAT_G8_B8R8_2PLANE_420_UNORM,
            "entrypoint encode usage format is %d, want NV12",
            (int)format_props.format);
      CHECK((format_props.imageUsageFlags &
             VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR) != 0 &&
               (format_props.imageUsageFlags &
                (VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR |
                 VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR)) == 0,
            "entrypoint encode usage reports 0x%x, want ENCODE_SRC without "
            "the decode bits",
            (unsigned)format_props.imageUsageFlags);
   }

   /* 解码 profile + 编码用途：这一组合是断言的对象。驱动侧不交叉核对：
    * 格式查询走 panvk_video_formats_for_profiles（panvk_video_physical.c 第 3 节，
    * 按 profile 列表与就绪码选格式）与 panvk_video_format_entry（同节，按请求的
    * usage 填 imageUsageFlags）；panvk_video_check_image_format（第 4 节，图像格式
    * 请求把编码输入报进 imageUsageFlags。这条锁定的是现有行为，不是置位后的
    * 想保的行为；要改为拒绝就得动 panvk_video_physical.c，不在本测试的范围。 */
   list.pProfiles = &h264.info;
   format_info.pNext = &list;
   count = 0;
   result = panvk_GetPhysicalDeviceVideoFormatPropertiesKHR(
      pdev_handle(), &format_info, &count, NULL);
   CHECK(result == VK_SUCCESS && count == 1u,
         "decode profile with encode usage returned 0x%x with %u format(s), "
         "want success with 1 (the driver does not cross-check)",
         (unsigned)result, count);
   if (result == VK_SUCCESS && count == 1u) {
      memset(&format_props, 0, sizeof(format_props));
      format_props.sType = VK_STRUCTURE_TYPE_VIDEO_FORMAT_PROPERTIES_KHR;
      count = 1;
      result = panvk_GetPhysicalDeviceVideoFormatPropertiesKHR(
         pdev_handle(), &format_info, &count, &format_props);
      CHECK(result == VK_SUCCESS && count == 1u &&
               (format_props.imageUsageFlags &
                VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR) != 0,
            "decode profile with encode usage reports 0x%x (result 0x%x), and "
            "the usage is filled from the query, not from the profile",
            (unsigned)format_props.imageUsageFlags, (unsigned)result);
   }

   /* 没有 profile 列表：0 个格式、VK_SUCCESS。 */
   format_info.pNext = NULL;
   format_info.imageUsage = VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR;
   count = 0;
   result = panvk_GetPhysicalDeviceVideoFormatPropertiesKHR(
      pdev_handle(), &format_info, &count, NULL);
   CHECK(result == VK_SUCCESS, "entrypoint without profiles returned 0x%x",
         (unsigned)result);
   CHECK(count == 0, "entrypoint without profiles wrote count %u", count);
}

/* ------------------------------------------------------------------ */
/* Encode quality level properties entrypoint                          */
/* ------------------------------------------------------------------ */

struct encode_profile_chain {
   VkVideoProfileInfoKHR info;
   VkVideoEncodeUsageInfoKHR usage;
   union {
      VkVideoEncodeH264ProfileInfoKHR h264;
      VkVideoEncodeH265ProfileInfoKHR h265;
   } codec;
};

static void
encode_profile_init(struct encode_profile_chain *chain,
                    VkVideoCodecOperationFlagBitsKHR op)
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
encode_profile_h264(struct encode_profile_chain *chain, StdVideoH264ProfileIdc idc)
{
   encode_profile_init(chain, VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR);
   chain->codec.h264.sType =
      VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_PROFILE_INFO_KHR;
   chain->codec.h264.stdProfileIdc = idc;
   chain->usage.pNext = &chain->codec.h264;
}

static void
encode_profile_h265(struct encode_profile_chain *chain, StdVideoH265ProfileIdc idc)
{
   encode_profile_init(chain, VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR);
   chain->codec.h265.sType =
      VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_PROFILE_INFO_KHR;
   chain->codec.h265.stdProfileIdc = idc;
   chain->usage.pNext = &chain->codec.h265;
}

struct quality_chain {
   VkVideoEncodeQualityLevelPropertiesKHR props;
   union {
      VkVideoEncodeH264QualityLevelPropertiesKHR h264;
      VkVideoEncodeH265QualityLevelPropertiesKHR h265;
   } codec;
};

static void
quality_chain_init(struct quality_chain *chain, bool h265, bool have_props)
{
   /* Poison every field first so a partially filled result is detected. */
   memset(chain, 0xA5, sizeof(*chain));
   chain->props.sType =
      VK_STRUCTURE_TYPE_VIDEO_ENCODE_QUALITY_LEVEL_PROPERTIES_KHR;
   chain->props.pNext = NULL;
   if (!have_props)
      return;

   if (h265) {
      chain->codec.h265.sType =
         VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_QUALITY_LEVEL_PROPERTIES_KHR;
      chain->codec.h265.pNext = NULL;
      chain->props.pNext = &chain->codec.h265;
   } else {
      chain->codec.h264.sType =
         VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_QUALITY_LEVEL_PROPERTIES_KHR;
      chain->codec.h264.pNext = NULL;
      chain->props.pNext = &chain->codec.h264;
   }
}

static void
check_quality_common(const struct quality_chain *chain, const char *what)
{
   CHECK(chain->props.preferredRateControlMode ==
            VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DEFAULT_KHR,
         "%s: preferredRateControlMode is 0x%x, want DEFAULT", what,
         (unsigned)chain->props.preferredRateControlMode);
   CHECK(chain->props.preferredRateControlLayerCount == 0,
         "%s: preferredRateControlLayerCount is %u, want 0", what,
         chain->props.preferredRateControlLayerCount);
}

static void
test_encode_quality_level_entrypoint(void)
{
   struct encode_profile_chain profile;
   struct profile_chain decode_profile;
   struct quality_chain chain;
   VkPhysicalDeviceVideoEncodeQualityLevelInfoKHR info;
   VkResult result;

   /* The entrypoint reads the physical device's video facts; start from the
    * fully capable board so both H.264 and H.265 are reported. */
   offline->pdev.video = board_facts();

   /* H.264 Main: every field explicitly filled. */
   encode_profile_h264(&profile, STD_VIDEO_H264_PROFILE_IDC_MAIN);
   quality_chain_init(&chain, false, true);
   info = (VkPhysicalDeviceVideoEncodeQualityLevelInfoKHR){
      .sType =
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_ENCODE_QUALITY_LEVEL_INFO_KHR,
      .pVideoProfile = &profile.info,
      .qualityLevel = 0,
   };
   result = panvk_GetPhysicalDeviceVideoEncodeQualityLevelPropertiesKHR(
      pdev_handle(), &info, &chain.props);
   CHECK(result == VK_SUCCESS,
         "H.264 Main quality level 0 returned 0x%x, want VK_SUCCESS",
         (unsigned)result);
   if (result == VK_SUCCESS) {
      check_quality_common(&chain, "H.264 Main");
      CHECK(chain.codec.h264.preferredRateControlFlags == 0,
            "H.264 Main: preferredRateControlFlags is 0x%x, want 0",
            (unsigned)chain.codec.h264.preferredRateControlFlags);
      CHECK(chain.codec.h264.preferredGopFrameCount == 60,
            "H.264 Main: preferredGopFrameCount is %u, want 60",
            chain.codec.h264.preferredGopFrameCount);
      CHECK(chain.codec.h264.preferredIdrPeriod == 60,
            "H.264 Main: preferredIdrPeriod is %u, want 60",
            chain.codec.h264.preferredIdrPeriod);
      CHECK(chain.codec.h264.preferredConsecutiveBFrameCount == 0,
            "H.264 Main: preferredConsecutiveBFrameCount is %u, want 0",
            chain.codec.h264.preferredConsecutiveBFrameCount);
      CHECK(chain.codec.h264.preferredTemporalLayerCount == 1,
            "H.264 Main: preferredTemporalLayerCount is %u, want 1",
            chain.codec.h264.preferredTemporalLayerCount);
      CHECK(chain.codec.h264.preferredConstantQp.qpI == 26 &&
               chain.codec.h264.preferredConstantQp.qpP == 26 &&
               chain.codec.h264.preferredConstantQp.qpB == 26,
            "H.264 Main: constant QP is %u/%u/%u, want 26/26/26",
            chain.codec.h264.preferredConstantQp.qpI,
            chain.codec.h264.preferredConstantQp.qpP,
            chain.codec.h264.preferredConstantQp.qpB);
      CHECK(chain.codec.h264.preferredMaxL0ReferenceCount == 1 &&
               chain.codec.h264.preferredMaxL1ReferenceCount == 0,
            "H.264 Main: L0/L1 are %u/%u, want 1/0",
            chain.codec.h264.preferredMaxL0ReferenceCount,
            chain.codec.h264.preferredMaxL1ReferenceCount);
      CHECK(chain.codec.h264.preferredStdEntropyCodingModeFlag == VK_TRUE,
            "H.264 Main: preferredStdEntropyCodingModeFlag is %u, want TRUE",
            chain.codec.h264.preferredStdEntropyCodingModeFlag);
   }

   /* H.264 High: same values, CABAC preferred. */
   encode_profile_h264(&profile, STD_VIDEO_H264_PROFILE_IDC_HIGH);
   quality_chain_init(&chain, false, true);
   result = panvk_GetPhysicalDeviceVideoEncodeQualityLevelPropertiesKHR(
      pdev_handle(), &info, &chain.props);
   CHECK(result == VK_SUCCESS,
         "H.264 High quality level 0 returned 0x%x, want VK_SUCCESS",
         (unsigned)result);
   if (result == VK_SUCCESS) {
      CHECK(chain.codec.h264.preferredStdEntropyCodingModeFlag == VK_TRUE,
            "H.264 High: CABAC flag is %u, want TRUE",
            chain.codec.h264.preferredStdEntropyCodingModeFlag);
      CHECK(chain.codec.h264.preferredGopFrameCount == 60 &&
               chain.codec.h264.preferredIdrPeriod == 60,
            "H.264 High: GOP/IDR are %u/%u, want 60/60",
            chain.codec.h264.preferredGopFrameCount,
            chain.codec.h264.preferredIdrPeriod);
   }

   /* H.264 Constrained Baseline: CABAC is narrowed to VK_FALSE while the
    * remaining encoder-specific fields are still the same. */
   encode_profile_h264(&profile, STD_VIDEO_H264_PROFILE_IDC_BASELINE);
   quality_chain_init(&chain, false, true);
   result = panvk_GetPhysicalDeviceVideoEncodeQualityLevelPropertiesKHR(
      pdev_handle(), &info, &chain.props);
   CHECK(result == VK_SUCCESS,
         "H.264 Baseline quality level 0 returned 0x%x, want VK_SUCCESS",
         (unsigned)result);
   if (result == VK_SUCCESS) {
      CHECK(chain.codec.h264.preferredStdEntropyCodingModeFlag == VK_FALSE,
            "H.264 Baseline: CABAC flag is %u, want FALSE",
            chain.codec.h264.preferredStdEntropyCodingModeFlag);
      CHECK(chain.codec.h264.preferredMaxL0ReferenceCount == 1 &&
               chain.codec.h264.preferredConstantQp.qpI == 26,
            "H.264 Baseline: L0=%u QP=%u, want 1/26",
            chain.codec.h264.preferredMaxL0ReferenceCount,
            chain.codec.h264.preferredConstantQp.qpI);
   }

   /* H.265 Main: full encoder-specific result. */
   encode_profile_h265(&profile, STD_VIDEO_H265_PROFILE_IDC_MAIN);
   quality_chain_init(&chain, true, true);
   result = panvk_GetPhysicalDeviceVideoEncodeQualityLevelPropertiesKHR(
      pdev_handle(), &info, &chain.props);
   CHECK(result == VK_SUCCESS,
         "H.265 Main quality level 0 returned 0x%x, want VK_SUCCESS",
         (unsigned)result);
   if (result == VK_SUCCESS) {
      check_quality_common(&chain, "H.265 Main");
      CHECK(chain.codec.h265.preferredRateControlFlags == 0,
            "H.265 Main: preferredRateControlFlags is 0x%x, want 0",
            (unsigned)chain.codec.h265.preferredRateControlFlags);
      CHECK(chain.codec.h265.preferredGopFrameCount == 60 &&
               chain.codec.h265.preferredIdrPeriod == 60,
            "H.265 Main: GOP/IDR are %u/%u, want 60/60",
            chain.codec.h265.preferredGopFrameCount,
            chain.codec.h265.preferredIdrPeriod);
      CHECK(chain.codec.h265.preferredConsecutiveBFrameCount == 0,
            "H.265 Main: preferredConsecutiveBFrameCount is %u, want 0",
            chain.codec.h265.preferredConsecutiveBFrameCount);
      CHECK(chain.codec.h265.preferredSubLayerCount == 1,
            "H.265 Main: preferredSubLayerCount is %u, want 1",
            chain.codec.h265.preferredSubLayerCount);
      CHECK(chain.codec.h265.preferredConstantQp.qpI == 26 &&
               chain.codec.h265.preferredConstantQp.qpP == 26 &&
               chain.codec.h265.preferredConstantQp.qpB == 26,
            "H.265 Main: constant QP is %u/%u/%u, want 26/26/26",
            chain.codec.h265.preferredConstantQp.qpI,
            chain.codec.h265.preferredConstantQp.qpP,
            chain.codec.h265.preferredConstantQp.qpB);
      CHECK(chain.codec.h265.preferredMaxL0ReferenceCount == 1 &&
               chain.codec.h265.preferredMaxL1ReferenceCount == 0,
            "H.265 Main: L0/L1 are %u/%u, want 1/0",
            chain.codec.h265.preferredMaxL0ReferenceCount,
            chain.codec.h265.preferredMaxL1ReferenceCount);
   }

   /* Invalid qualityLevel (only level 0 exists): exact error and untouched
    * output. */
   encode_profile_h264(&profile, STD_VIDEO_H264_PROFILE_IDC_MAIN);
   quality_chain_init(&chain, false, true);
   info.qualityLevel = 1;
   result = panvk_GetPhysicalDeviceVideoEncodeQualityLevelPropertiesKHR(
      pdev_handle(), &info, &chain.props);
   CHECK(result == VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR,
         "quality level 1 returned 0x%x, want OPERATION_NOT_SUPPORTED",
         (unsigned)result);
   CHECK(chain.props.preferredRateControlMode ==
            (VkVideoEncodeRateControlModeFlagBitsKHR)0xA5A5A5A5u &&
            chain.codec.h264.preferredGopFrameCount == 0xA5A5A5A5u,
         "quality level 1 wrote into the output properties");
   info.qualityLevel = 0;

   /* Missing the codec-specific quality-level properties structure. */
   encode_profile_h264(&profile, STD_VIDEO_H264_PROFILE_IDC_MAIN);
   quality_chain_init(&chain, false, false);
   result = panvk_GetPhysicalDeviceVideoEncodeQualityLevelPropertiesKHR(
      pdev_handle(), &info, &chain.props);
   CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
         "missing H.264 quality props returned 0x%x, want CODEC_NOT_SUPPORTED",
         (unsigned)result);
   CHECK(chain.props.preferredRateControlMode ==
            (VkVideoEncodeRateControlModeFlagBitsKHR)0xA5A5A5A5u,
         "missing quality props wrote preferredRateControlMode");

   /* H.265 profile with an H.264 quality-level properties struct: rejected. */
   encode_profile_h265(&profile, STD_VIDEO_H265_PROFILE_IDC_MAIN);
   quality_chain_init(&chain, false, true);
   result = panvk_GetPhysicalDeviceVideoEncodeQualityLevelPropertiesKHR(
      pdev_handle(), &info, &chain.props);
   CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
         "H.265 with H.264 quality props returned 0x%x, want CODEC_NOT_SUPPORTED",
         (unsigned)result);

   /* Unsupported encode profiles. */
   encode_profile_h264(&profile, STD_VIDEO_H264_PROFILE_IDC_INVALID);
   quality_chain_init(&chain, false, true);
   result = panvk_GetPhysicalDeviceVideoEncodeQualityLevelPropertiesKHR(
      pdev_handle(), &info, &chain.props);
   CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
         "H.264 INVALID profile returned 0x%x, want CODEC_NOT_SUPPORTED",
         (unsigned)result);

   encode_profile_h265(&profile, STD_VIDEO_H265_PROFILE_IDC_MAIN_10);
   quality_chain_init(&chain, true, true);
   result = panvk_GetPhysicalDeviceVideoEncodeQualityLevelPropertiesKHR(
      pdev_handle(), &info, &chain.props);
   CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
         "H.265 Main10 encode profile returned 0x%x, want CODEC_NOT_SUPPORTED",
         (unsigned)result);

   /* Decode operation passed to the encode quality query. */
   h264_8bit(&decode_profile, STD_VIDEO_H264_PROFILE_IDC_MAIN);
   info.pVideoProfile = &decode_profile.info;
   quality_chain_init(&chain, false, true);
   result = panvk_GetPhysicalDeviceVideoEncodeQualityLevelPropertiesKHR(
      pdev_handle(), &info, &chain.props);
   CHECK(result == VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR,
         "decode profile on encode quality query returned 0x%x, want "
         "OPERATION_NOT_SUPPORTED",
         (unsigned)result);
   info.pVideoProfile = &profile.info;

   /* Encoder not reported: the entrypoint refuses with CODEC_NOT_SUPPORTED. */
   offline->pdev.video = board_facts();
   offline->pdev.video.env_on = 0;
   encode_profile_h264(&profile, STD_VIDEO_H264_PROFILE_IDC_MAIN);
   quality_chain_init(&chain, false, true);
   result = panvk_GetPhysicalDeviceVideoEncodeQualityLevelPropertiesKHR(
      pdev_handle(), &info, &chain.props);
   CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
         "disabled H.264 encode quality query returned 0x%x, want "
         "CODEC_NOT_SUPPORTED",
         (unsigned)result);
   offline->pdev.video = board_facts();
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

   /* 离线设备不读视频事实：传入开发板实测的一套，此后各入口读的是它。 */
   offline->pdev.video = board_facts();

   test_reported_codecs();
   test_queue_family_plan();
   test_codec_operations();
   test_capabilities_h264();
   test_capabilities_other_codecs();
   test_unhandled_profiles();
   test_format_entries();
   test_format_list();
   test_format_list_usage_features();
   test_image_format_check();
   test_extension_feature_gate();
   test_queue_family_entrypoint();
   test_video_query_entrypoints();
   test_encode_quality_level_entrypoint();

   free(offline);
   glsl_type_singleton_decref();

   if (failures == 0)
      printf("panvk_video_physical: all checks passed\n");
   else
      printf("panvk_video_physical: %d check(s) failed\n", failures);

   return failures ? 1 : 0;
}
