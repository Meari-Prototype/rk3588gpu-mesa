/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频事实与能力规则的纯函数单测（panvk_video_rules.h）。
 *
 * 输入用真实值：
 *   - 节点映射与 0xE08 读数取开发板实测（`VDPU381=1 VDPU981=2 VEPU580=3`，版本 2
 *     回填 104 字节、VideoEnable = 1、Running = 1）；AV1 关的映射取开发板实测的
 *     `VDPU381=1 VEPU580=2`；
 *   - 四个专利开关的值名与读数按适配器键的 REG_DWORD；
 *   - profile 的数值按参考脚本 vkv_dec_ref.py 第 4、5 节（级别与 DPB 槽）；
 *   - 枚举的"无""未定"取值（VK_VIDEO_CODEC_OPERATION_NONE_KHR、
 *     STD_VIDEO_H264_PROFILE_IDC_INVALID、STD_VIDEO_H265_PROFILE_IDC_INVALID、
 *     STD_VIDEO_VP9_PROFILE_INVALID、STD_VIDEO_AV1_PROFILE_INVALID、
 *     VK_VIDEO_CHROMA_SUBSAMPLING_INVALID_KHR、
 *     VK_VIDEO_COMPONENT_BIT_DEPTH_INVALID_KHR）各输入一遍。
 *
 * 只测纯判定，不建设备。
 */
// 文档：VID-VKV-DEC、VID-VKV-ENC

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vulkan/vulkan.h>

#include "panvk_video.h"
#include "panvk_video_rules.h"

/* colmv 分档的算式与生产同一份（VideoCaps.h 的 H264ColmvBytesForExtent 用
 * vcodec_layout_colmv_size）。 */
#include "rockchip/vcodec/vcodec_layout.h"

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

/* 开发板实测的节点映射与 0xE08 读数、四开关全开加上就绪位全 1 的一套事实。 */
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
   facts.nodes_stop_nt = 0;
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
   facts.node_ordinal[VCORE_C_UNIT_VEPU580 - 1] = 2;
   facts.nodes_queried = 2;
   return facts;
}

static VkVideoProfileInfoKHR
make_profile(VkVideoCodecOperationFlagBitsKHR op,
             VkVideoChromaSubsamplingFlagBitsKHR chroma,
             VkVideoComponentBitDepthFlagBitsKHR luma,
             VkVideoComponentBitDepthFlagBitsKHR chroma_depth, void *codec_info)
{
   VkVideoProfileInfoKHR profile = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR,
      .pNext = codec_info,
      .videoCodecOperation = op,
      .chromaSubsampling = chroma,
      .lumaBitDepth = luma,
      .chromaBitDepth = chroma_depth,
   };

   return profile;
}

static VkVideoDecodeH264ProfileInfoKHR
h264_info(StdVideoH264ProfileIdc idc,
          VkVideoDecodeH264PictureLayoutFlagBitsKHR layout)
{
   VkVideoDecodeH264ProfileInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PROFILE_INFO_KHR,
      .stdProfileIdc = idc,
      .pictureLayout = layout,
   };

   return info;
}

static VkVideoDecodeH265ProfileInfoKHR
h265_info(StdVideoH265ProfileIdc idc)
{
   VkVideoDecodeH265ProfileInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_PROFILE_INFO_KHR,
      .stdProfileIdc = idc,
   };

   return info;
}

static VkVideoDecodeVP9ProfileInfoKHR
vp9_info(StdVideoVP9Profile profile)
{
   VkVideoDecodeVP9ProfileInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_PROFILE_INFO_KHR,
      .stdProfile = profile,
   };

   return info;
}

static VkVideoDecodeAV1ProfileInfoKHR
av1_info(StdVideoAV1Profile profile, VkBool32 film_grain)
{
   VkVideoDecodeAV1ProfileInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_PROFILE_INFO_KHR,
      .stdProfile = profile,
      .filmGrainSupport = film_grain,
   };

   return info;
}

/* ---- 1. 计划与数值 ---------------------------------------------------------- */

static void
test_plan_and_caps(void)
{
   const struct panvk_video_facts facts = board_facts();
   struct panvk_video_report report;
   const uint32_t ready = PANVK_VIDEO_CODECS_ALL;

   panvk_video_plan(&facts, ready, &report);

   CHECK(report.reported_count == PANVK_VIDEO_CODEC_COUNT,
         "reported %u rows, expected %u",
         (unsigned)report.reported_count, (unsigned)PANVK_VIDEO_CODEC_COUNT);
   for (unsigned i = 0; i < PANVK_VIDEO_CODEC_COUNT; i++)
      CHECK(report.rows[i].reported,
            "codec %u not reported (reason %s)", i, report.rows[i].reason);

   /* 节点映射的文本与开发板实测相同，四个开关都写 on(1)。 */
   {
      char text[256];
      panvk_video_node_map_text(text, sizeof(text), &facts);
      CHECK(strstr(text, "VDPU381=1 VDPU981=2 VEPU580=3") != NULL,
            "node map text \"%s\" misses the board mapping", text);
      CHECK(strstr(text, "queried=3 stop-nt=0x00000000") != NULL,
            "node map text \"%s\" misses queried/stop-nt", text);
   }

   /* H.264：级别 6.0（16）、DPB 17、活动参考 16、16×16 的访问粒度、
    * 8192×4352（VDPU381 的 H.264 8K30；见 panvk_video_rules.h 的两个常量）、NV12。 */
   {
      VkVideoDecodeH264ProfileInfoKHR info =
         h264_info(STD_VIDEO_H264_PROFILE_IDC_MAIN,
                   VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR);
      VkVideoProfileInfoKHR profile = make_profile(
         VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR,
         VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR, &info);
      VkVideoDecodeCapabilitiesKHR decode_caps = {
         .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_CAPABILITIES_KHR,
      };
      VkVideoDecodeH264CapabilitiesKHR ext = {
         .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_CAPABILITIES_KHR,
      };
      VkVideoCapabilitiesKHR caps = {
         .sType = VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR,
         .pNext = &decode_caps,
      };
      decode_caps.pNext = &ext;

      CHECK(panvk_video_profile_reported(&profile, &facts, ready, NULL) == 1,
            "H.264 Main not reported");
      CHECK(panvk_video_fill_capabilities(&profile, &caps) == VK_SUCCESS,
            "H.264 caps failed");
      CHECK(ext.maxLevelIdc == STD_VIDEO_H264_LEVEL_IDC_6_0,
            "H.264 maxLevelIdc %d, expected %d", (int)ext.maxLevelIdc,
            (int)STD_VIDEO_H264_LEVEL_IDC_6_0);
      CHECK(ext.maxLevelIdc != STD_VIDEO_H264_LEVEL_IDC_INVALID,
            "H.264 maxLevelIdc is INVALID");
      CHECK(caps.maxDpbSlots == 17 && caps.maxActiveReferencePictures == 16,
            "H.264 dpb %u/%u, expected 17/16",
            (unsigned)caps.maxDpbSlots,
            (unsigned)caps.maxActiveReferencePictures);
      CHECK(caps.pictureAccessGranularity.width == 16 &&
               caps.pictureAccessGranularity.height == 16,
            "H.264 granularity %ux%u, expected 16x16",
            (unsigned)caps.pictureAccessGranularity.width,
            (unsigned)caps.pictureAccessGranularity.height);
      CHECK(caps.minCodedExtent.width == 64 && caps.minCodedExtent.height == 64,
            "H.264 min extent %ux%u, expected 64x64",
            (unsigned)caps.minCodedExtent.width,
            (unsigned)caps.minCodedExtent.height);
      CHECK(caps.maxCodedExtent.width == 8192 &&
               caps.maxCodedExtent.height == 4352,
            "H.264 max extent %ux%u, expected 8192x4352",
            (unsigned)caps.maxCodedExtent.width,
            (unsigned)caps.maxCodedExtent.height);
      /* 硬件实际范围：至少覆盖 4K，且比公共层的旧占位值 16384 小（放开上限
       * 会让 FFmpeg 按 16384×16384 建会话，预分配 2.16 GiB + 256 MiB/参考帧
       * 的 colmv，几帧就耗尽视频单元的 4 GiB 影页表）。 */
      CHECK(caps.maxCodedExtent.width >= 4096u &&
               caps.maxCodedExtent.height >= 2304u,
            "H.264 max extent %ux%u does not cover 4096x2304",
            (unsigned)caps.maxCodedExtent.width,
            (unsigned)caps.maxCodedExtent.height);
      CHECK(caps.maxCodedExtent.width < 16384u &&
               caps.maxCodedExtent.height < 16384u,
            "H.264 max extent %ux%u still uses the 16384 placeholder",
            (unsigned)caps.maxCodedExtent.width,
            (unsigned)caps.maxCodedExtent.height);
      CHECK(caps.maxCodedExtent.width <= 8192u &&
               caps.maxCodedExtent.height <= 4352u,
            "H.264 max extent %ux%u is above the hardware 8192x4352",
            (unsigned)caps.maxCodedExtent.width,
            (unsigned)caps.maxCodedExtent.height);
      CHECK(caps.minBitstreamBufferOffsetAlignment == 1 &&
               caps.minBitstreamBufferSizeAlignment == 1,
            "H.264 bitstream alignments %" PRIu64 "/%" PRIu64 ", expected 1/1",
            caps.minBitstreamBufferOffsetAlignment,
            caps.minBitstreamBufferSizeAlignment);
      CHECK(caps.flags == VK_VIDEO_CAPABILITY_SEPARATE_REFERENCE_IMAGES_BIT_KHR,
            "H.264 capability flags 0x%x", (unsigned)caps.flags);
      CHECK(decode_caps.flags ==
               VK_VIDEO_DECODE_CAPABILITY_DPB_AND_OUTPUT_COINCIDE_BIT_KHR,
            "H.264 decode capability flags 0x%x",
            (unsigned)decode_caps.flags);
      CHECK(strcmp(caps.stdHeaderVersion.extensionName,
                   VK_STD_VULKAN_VIDEO_CODEC_H264_DECODE_EXTENSION_NAME) == 0 &&
               caps.stdHeaderVersion.specVersion ==
                  VK_STD_VULKAN_VIDEO_CODEC_H264_DECODE_SPEC_VERSION,
            "H.264 std header \"%s\" %u",
            caps.stdHeaderVersion.extensionName,
            (unsigned)caps.stdHeaderVersion.specVersion);
      CHECK(panvk_video_format_for_profile(&profile) ==
               VK_FORMAT_G8_B8R8_2PLANE_420_UNORM,
            "H.264 format 0x%x", (unsigned)panvk_video_format_for_profile(&profile));
   }

   /* HEVC Main 与 Main10：级别 6.1（11）、DPB 17、活动参考 15、64×64 的粒度、
    * 8192×4352 的尺寸界；Main 是 NV12，Main10 是 P010。 */
   {
      VkVideoDecodeH265ProfileInfoKHR main =
         h265_info(STD_VIDEO_H265_PROFILE_IDC_MAIN);
      VkVideoProfileInfoKHR profile = make_profile(
         VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR,
         VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR, &main);
      VkVideoDecodeH265CapabilitiesKHR ext = {
         .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_CAPABILITIES_KHR,
      };
      VkVideoCapabilitiesKHR caps = {
         .sType = VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR,
         .pNext = &ext,
      };

      CHECK(panvk_video_fill_capabilities(&profile, &caps) == VK_SUCCESS,
            "HEVC Main caps failed");
      CHECK(ext.maxLevelIdc == STD_VIDEO_H265_LEVEL_IDC_6_1,
            "HEVC maxLevelIdc %d, expected %d", (int)ext.maxLevelIdc,
            (int)STD_VIDEO_H265_LEVEL_IDC_6_1);
      CHECK(caps.maxDpbSlots == 17 && caps.maxActiveReferencePictures == 15,
            "HEVC dpb %u/%u, expected 17/15",
            (unsigned)caps.maxDpbSlots,
            (unsigned)caps.maxActiveReferencePictures);
      CHECK(caps.pictureAccessGranularity.width == 64 &&
               caps.pictureAccessGranularity.height == 64,
            "HEVC granularity %ux%u, expected 64x64",
            (unsigned)caps.pictureAccessGranularity.width,
            (unsigned)caps.pictureAccessGranularity.height);
      CHECK(caps.maxCodedExtent.width == 8192 &&
               caps.maxCodedExtent.height == 4352,
            "HEVC max extent %ux%u, expected 8192x4352",
            (unsigned)caps.maxCodedExtent.width,
            (unsigned)caps.maxCodedExtent.height);
      CHECK(panvk_video_format_for_profile(&profile) ==
               VK_FORMAT_G8_B8R8_2PLANE_420_UNORM,
            "HEVC Main format is not NV12");
   }
   {
      VkVideoDecodeH265ProfileInfoKHR main10 =
         h265_info(STD_VIDEO_H265_PROFILE_IDC_MAIN_10);
      VkVideoProfileInfoKHR profile = make_profile(
         VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR,
         VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR, &main10);

      CHECK(panvk_video_profile_reported(&profile, &facts, ready, NULL) == 1,
            "HEVC Main10 not reported");
      CHECK(panvk_video_format_for_profile(&profile) ==
               VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16,
            "HEVC Main10 format 0x%x",
            (unsigned)panvk_video_format_for_profile(&profile));
   }

   /* VP9 profile 0 与 2：级别 6.1（12）、DPB 9、活动参考 3；profile 0 是 NV12，
    * profile 2 是 P010。 */
   for (unsigned i = 0; i < 2; i++) {
      const StdVideoVP9Profile sp =
         i == 0 ? STD_VIDEO_VP9_PROFILE_0 : STD_VIDEO_VP9_PROFILE_2;
      const VkVideoComponentBitDepthFlagBitsKHR depth =
         i == 0 ? VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR
                : VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR;
      VkVideoDecodeVP9ProfileInfoKHR info = vp9_info(sp);
      VkVideoProfileInfoKHR profile = make_profile(
         VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR,
         VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR, depth, depth, &info);
      VkVideoDecodeVP9CapabilitiesKHR ext = {
         .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_CAPABILITIES_KHR,
      };
      VkVideoCapabilitiesKHR caps = {
         .sType = VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR,
         .pNext = &ext,
      };

      CHECK(panvk_video_profile_reported(&profile, &facts, ready, NULL) == 1,
            "VP9 profile %u not reported", sp);
      CHECK(panvk_video_fill_capabilities(&profile, &caps) == VK_SUCCESS,
            "VP9 profile %u caps failed", sp);
      CHECK(ext.maxLevel == STD_VIDEO_VP9_LEVEL_6_1,
            "VP9 maxLevel %d, expected %d", (int)ext.maxLevel,
            (int)STD_VIDEO_VP9_LEVEL_6_1);
      CHECK(caps.maxDpbSlots == 9 && caps.maxActiveReferencePictures == 3,
            "VP9 dpb %u/%u, expected 9/3",
            (unsigned)caps.maxDpbSlots,
            (unsigned)caps.maxActiveReferencePictures);
      CHECK(caps.maxCodedExtent.width == 8192 &&
               caps.maxCodedExtent.height == 4352,
            "VP9 max extent %ux%u, expected 8192x4352",
            (unsigned)caps.maxCodedExtent.width,
            (unsigned)caps.maxCodedExtent.height);
      CHECK(panvk_video_format_for_profile(&profile) ==
               (i == 0 ? VK_FORMAT_G8_B8R8_2PLANE_420_UNORM
                       : VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16),
            "VP9 profile %u format 0x%x", sp,
            (unsigned)panvk_video_format_for_profile(&profile));
   }

   /* AV1 Main：级别 5.1（13）、DPB 9、活动参考 7、4096×2304；8 位 NV12、10 位
    * P010；filmGrainSupport 两值都收。 */
   for (unsigned i = 0; i < 2; i++) {
      const VkVideoComponentBitDepthFlagBitsKHR depth =
         i == 0 ? VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR
                : VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR;
      VkVideoDecodeAV1ProfileInfoKHR info =
         av1_info(STD_VIDEO_AV1_PROFILE_MAIN, i == 0 ? VK_FALSE : VK_TRUE);
      VkVideoProfileInfoKHR profile = make_profile(
         VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR,
         VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR, depth, depth, &info);
      VkVideoDecodeAV1CapabilitiesKHR ext = {
         .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_CAPABILITIES_KHR,
      };
      VkVideoCapabilitiesKHR caps = {
         .sType = VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR,
         .pNext = &ext,
      };

      CHECK(panvk_video_profile_reported(&profile, &facts, ready, NULL) == 1,
            "AV1 Main (%u-bit, film grain %u) not reported", 8 + 2 * i, i);
      CHECK(panvk_video_fill_capabilities(&profile, &caps) == VK_SUCCESS,
            "AV1 Main caps failed");
      CHECK(ext.maxLevel == STD_VIDEO_AV1_LEVEL_5_1,
            "AV1 maxLevel %d, expected %d", (int)ext.maxLevel,
            (int)STD_VIDEO_AV1_LEVEL_5_1);
      CHECK(caps.maxDpbSlots == 9 && caps.maxActiveReferencePictures == 7,
            "AV1 dpb %u/%u, expected 9/7",
            (unsigned)caps.maxDpbSlots,
            (unsigned)caps.maxActiveReferencePictures);
      CHECK(caps.maxCodedExtent.width == 4096 &&
               caps.maxCodedExtent.height == 2304,
            "AV1 max extent %ux%u, expected 4096x2304",
            (unsigned)caps.maxCodedExtent.width,
            (unsigned)caps.maxCodedExtent.height);
      CHECK(panvk_video_format_for_profile(&profile) ==
               (i == 0 ? VK_FORMAT_G8_B8R8_2PLANE_420_UNORM
                       : VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16),
            "AV1 format 0x%x", (unsigned)panvk_video_format_for_profile(&profile));
   }
}

/* ---- 2. AV1 关的节点映射 ----------------------------------------------------- */

static void
test_av1_node_unavailable(void)
{
   const struct panvk_video_facts facts = board_facts_no_av1();
   struct panvk_video_report report;

   panvk_video_plan(&facts, PANVK_VIDEO_CODECS_ALL, &report);
   CHECK(!report.rows[PANVK_VIDEO_CODEC_AV1_MAIN].reported,
         "AV1 reported without its node");
   CHECK(strcmp(report.rows[PANVK_VIDEO_CODEC_AV1_MAIN].reason,
                "node-unavailable") == 0,
         "AV1 reason \"%s\", expected node-unavailable",
         report.rows[PANVK_VIDEO_CODEC_AV1_MAIN].reason);
   CHECK(report.reported_count == PANVK_VIDEO_CODEC_COUNT - 1,
         "reported %u rows, expected %u", (unsigned)report.reported_count,
         (unsigned)(PANVK_VIDEO_CODEC_COUNT - 1));
   CHECK(report.rows[PANVK_VIDEO_CODEC_H264].reported &&
            report.rows[PANVK_VIDEO_CODEC_H265_MAIN].reported &&
            report.rows[PANVK_VIDEO_CODEC_H265_MAIN10].reported &&
            report.rows[PANVK_VIDEO_CODEC_VP9_PROFILE0].reported &&
            report.rows[PANVK_VIDEO_CODEC_VP9_PROFILE2].reported,
         "the other five rows are not reported");
}

/* ---- 3. 专利开关关 ----------------------------------------------------------- */

static void
test_switches_off(void)
{
   struct panvk_video_facts facts = board_facts();
   struct panvk_video_report report;

   facts.sw[PANVK_VIDEO_SWITCH_DEC_H264].kind = PANVK_VIDEO_SWITCH_OFF_VALUE;
   facts.sw[PANVK_VIDEO_SWITCH_DEC_H264].value = 0;
   facts.sw[PANVK_VIDEO_SWITCH_DEC_HEVC].kind = PANVK_VIDEO_SWITCH_OFF_VALUE;
   facts.sw[PANVK_VIDEO_SWITCH_DEC_HEVC].value = 0;

   panvk_video_plan(&facts, PANVK_VIDEO_CODECS_ALL, &report);
   CHECK(!report.rows[PANVK_VIDEO_CODEC_H264].reported &&
         !report.rows[PANVK_VIDEO_CODEC_H265_MAIN].reported &&
         !report.rows[PANVK_VIDEO_CODEC_H265_MAIN10].reported,
         "a row with its switch off is reported");
   CHECK(report.rows[PANVK_VIDEO_CODEC_H264].reason != NULL &&
         strcmp(report.rows[PANVK_VIDEO_CODEC_H264].reason, "switch-off") == 0,
         "H.264 reason \"%s\", expected switch-off",
         report.rows[PANVK_VIDEO_CODEC_H264].reason);
   CHECK(report.rows[PANVK_VIDEO_CODEC_VP9_PROFILE0].reported &&
         report.rows[PANVK_VIDEO_CODEC_VP9_PROFILE2].reported &&
         report.rows[PANVK_VIDEO_CODEC_AV1_MAIN].reported,
         "VP9/AV1 must stay reported");
   CHECK(report.reported_count == 3, "reported %u rows, expected 3",
         (unsigned)report.reported_count);
}

/* ---- 4. 就绪位与 RK_VK_VIDEO ------------------------------------------------ */

static void
test_ready_and_env(void)
{
   const struct panvk_video_facts board = board_facts();
   struct panvk_video_report report;
   struct panvk_video_facts facts;
   int known = -1;

   panvk_video_plan(&board, 0, &report);
   CHECK(report.reported_count == 0, "ready mask 0 reported %u rows",
         (unsigned)report.reported_count);
   CHECK(strcmp(report.rows[PANVK_VIDEO_CODEC_H264].reason, "lib-not-ready") == 0,
         "ready 0 reason \"%s\"", report.rows[PANVK_VIDEO_CODEC_H264].reason);

   facts = board;
   facts.env_on = 0;
   panvk_video_plan(&facts, PANVK_VIDEO_CODECS_ALL, &report);
   CHECK(report.reported_count == 0, "RK_VK_VIDEO=0 reported %u rows",
         (unsigned)report.reported_count);
   CHECK(strcmp(report.rows[PANVK_VIDEO_CODEC_H264].reason, "env-disabled") == 0,
         "env 0 reason \"%s\"", report.rows[PANVK_VIDEO_CODEC_H264].reason);

   CHECK(panvk_video_env_switch_from_text(NULL, &known) == 1 && known == 1,
         "unset RK_VK_VIDEO must leave video enabled");
   CHECK(panvk_video_env_switch_from_text("1", &known) == 1 && known == 1,
         "\"1\" must leave video enabled");
   CHECK(panvk_video_env_switch_from_text("0", &known) == 0 && known == 1,
         "\"0\" must disable video");
   CHECK(panvk_video_env_switch_from_text("no", &known) == 1 && known == 0,
         "an unknown value must leave video enabled and be reported unknown");
}

/* ---- 5. 不受理的 profile ---------------------------------------------------- */

static void
test_refused_profiles(void)
{
   VkResult result;
   enum panvk_video_codec codec;

   /* 操作不支持：VK_VIDEO_CODEC_OPERATION_NONE_KHR 与编码操作。 */
   {
      VkVideoProfileInfoKHR profile = make_profile(
         VK_VIDEO_CODEC_OPERATION_NONE_KHR,
         VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR, NULL);
      result = panvk_video_profile_check(&profile, &codec, NULL);
      CHECK(result == VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR,
            "NONE operation: %d", (int)result);
   }
   {
      VkVideoProfileInfoKHR profile = make_profile(
         VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR,
         VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR, NULL);
      result = panvk_video_profile_check(&profile, &codec, NULL);
      CHECK(result == VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR,
            "encode operation: %d", (int)result);
   }

   /* H.264：High 配 10 位与 High 配 4:2:2 由运行时的组合约束拒绝（CODEC；High 10
    * 的组合见 test_h264_high_10）；不认识的 idc
    * （含 INVALID）与 Extended 由本硬件拒绝（CODEC）；交错分平面是 PICTURE_LAYOUT；
    * 未定的格式参数由运行时拒绝。 */
   {
      VkVideoDecodeH264ProfileInfoKHR info = h264_info(
         STD_VIDEO_H264_PROFILE_IDC_HIGH,
         VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR);
      VkVideoProfileInfoKHR profile = make_profile(
         VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR,
         VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR, &info);
      result = panvk_video_profile_check(&profile, &codec, NULL);
      CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
            "H.264 High 10: %d", (int)result);
   }
   {
      VkVideoDecodeH264ProfileInfoKHR info = h264_info(
         STD_VIDEO_H264_PROFILE_IDC_HIGH,
         VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR);
      VkVideoProfileInfoKHR profile = make_profile(
         VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR,
         VK_VIDEO_CHROMA_SUBSAMPLING_422_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR, &info);
      result = panvk_video_profile_check(&profile, &codec, NULL);
      CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
            "H.264 4:2:2: %d", (int)result);
   }
   {
      VkVideoDecodeH264ProfileInfoKHR info = h264_info(
         (StdVideoH264ProfileIdc)88, /* Extended：Vulkan 的枚举里没有，按未受理 */
         VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR);
      VkVideoProfileInfoKHR profile = make_profile(
         VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR,
         VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR, &info);
      result = panvk_video_profile_check(&profile, &codec, NULL);
      CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
            "H.264 Extended: %d", (int)result);
   }
   {
      VkVideoDecodeH264ProfileInfoKHR info =
         h264_info(STD_VIDEO_H264_PROFILE_IDC_INVALID,
                   VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR);
      VkVideoProfileInfoKHR profile = make_profile(
         VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR,
         VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR, &info);
      result = panvk_video_profile_check(&profile, &codec, NULL);
      CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
            "H.264 INVALID idc: %d", (int)result);
   }
   {
      VkVideoDecodeH264ProfileInfoKHR info = h264_info(
         STD_VIDEO_H264_PROFILE_IDC_MAIN,
         VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_INTERLACED_SEPARATE_PLANES_BIT_KHR);
      VkVideoProfileInfoKHR profile = make_profile(
         VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR,
         VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR, &info);
      result = panvk_video_profile_check(&profile, &codec, NULL);
      CHECK(result == VK_ERROR_VIDEO_PICTURE_LAYOUT_NOT_SUPPORTED_KHR,
            "H.264 separate planes: %d", (int)result);
   }
   {
      VkVideoDecodeH264ProfileInfoKHR info = h264_info(
         STD_VIDEO_H264_PROFILE_IDC_MAIN,
         VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR);
      VkVideoProfileInfoKHR profile = make_profile(
         VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR,
         VK_VIDEO_CHROMA_SUBSAMPLING_INVALID_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR, &info);
      result = panvk_video_profile_check(&profile, &codec, NULL);
      CHECK(result != VK_SUCCESS, "H.264 INVALID chroma accepted");
   }
   {
      VkVideoDecodeH264ProfileInfoKHR info = h264_info(
         STD_VIDEO_H264_PROFILE_IDC_MAIN,
         VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR);
      VkVideoProfileInfoKHR profile = make_profile(
         VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR,
         VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_INVALID_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR, &info);
      result = panvk_video_profile_check(&profile, &codec, NULL);
      CHECK(result != VK_SUCCESS, "H.264 INVALID luma depth accepted");
   }

   /* H.265：Range Extensions（4）与 INVALID 是 CODEC；10/8 混合位深是 FORMAT。 */
   {
      VkVideoDecodeH265ProfileInfoKHR info =
         h265_info(STD_VIDEO_H265_PROFILE_IDC_FORMAT_RANGE_EXTENSIONS);
      VkVideoProfileInfoKHR profile = make_profile(
         VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR,
         VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR, &info);
      result = panvk_video_profile_check(&profile, &codec, NULL);
      CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
            "H.265 Range Extensions: %d", (int)result);
   }
   {
      VkVideoDecodeH265ProfileInfoKHR info =
         h265_info(STD_VIDEO_H265_PROFILE_IDC_INVALID);
      VkVideoProfileInfoKHR profile = make_profile(
         VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR,
         VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR, &info);
      result = panvk_video_profile_check(&profile, &codec, NULL);
      CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
            "H.265 INVALID idc: %d", (int)result);
   }
   {
      VkVideoDecodeH265ProfileInfoKHR info =
         h265_info(STD_VIDEO_H265_PROFILE_IDC_MAIN_10);
      VkVideoProfileInfoKHR profile = make_profile(
         VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR,
         VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR, &info);
      result = panvk_video_profile_check(&profile, &codec, NULL);
      CHECK(result == VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR,
            "H.265 mixed bit depth: %d", (int)result);
   }

   /* VP9 profile 1、3 与 INVALID 都是 CODEC。 */
   {
      const StdVideoVP9Profile profiles[3] = {
         STD_VIDEO_VP9_PROFILE_1, STD_VIDEO_VP9_PROFILE_3,
         STD_VIDEO_VP9_PROFILE_INVALID,
      };
      for (unsigned i = 0; i < 3; i++) {
         VkVideoDecodeVP9ProfileInfoKHR info = vp9_info(profiles[i]);
         VkVideoProfileInfoKHR profile = make_profile(
            VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR,
            VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
            VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
            VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR, &info);
         result = panvk_video_profile_check(&profile, &codec, NULL);
         CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
               "VP9 profile %d: %d", (int)profiles[i], (int)result);
      }
   }

   /* AV1 High 与 INVALID 都是 CODEC。 */
   {
      const StdVideoAV1Profile profiles[2] = {
         STD_VIDEO_AV1_PROFILE_HIGH, STD_VIDEO_AV1_PROFILE_INVALID,
      };
      for (unsigned i = 0; i < 2; i++) {
         VkVideoDecodeAV1ProfileInfoKHR info = av1_info(profiles[i], VK_FALSE);
         VkVideoProfileInfoKHR profile = make_profile(
            VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR,
            VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
            VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
            VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR, &info);
         result = panvk_video_profile_check(&profile, &codec, NULL);
         CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
               "AV1 profile %d: %d", (int)profiles[i], (int)result);
      }
   }

   /* 受理的基线组合：H.264 Constrained Baseline（Vulkan 的
    * STD_VIDEO_H264_PROFILE_IDC_BASELINE 就是 Constrained Baseline）、H.265
    * Main Still Picture。 */
   {
      VkVideoDecodeH264ProfileInfoKHR info = h264_info(
         STD_VIDEO_H264_PROFILE_IDC_BASELINE,
         VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR);
      VkVideoProfileInfoKHR profile = make_profile(
         VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR,
         VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR, &info);
      result = panvk_video_profile_check(&profile, &codec, NULL);
      CHECK(result == VK_SUCCESS && codec == PANVK_VIDEO_CODEC_H264,
            "H.264 Constrained Baseline refused: %d", (int)result);
   }
   {
      VkVideoDecodeH265ProfileInfoKHR info =
         h265_info(STD_VIDEO_H265_PROFILE_IDC_MAIN_STILL_PICTURE);
      VkVideoProfileInfoKHR profile = make_profile(
         VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR,
         VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
         VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR, &info);
      result = panvk_video_profile_check(&profile, &codec, NULL);
      CHECK(result == VK_SUCCESS && codec == PANVK_VIDEO_CODEC_H265_MAIN,
            "H.265 Main Still Picture refused: %d", (int)result);
   }
}

/* ---- 6. H.264 的 High 10 与单色 --------------------------------------------- */

/* 报出的是 High（8 位，另收 4:0:0）与 High 10（4:2:0、10 位）两种组合：High 10 的
 * 约束按 H.264 7.4.1.2.1（chroma_format_idc 为 1、两个 bit_depth_minus8 为 2），
 * 硬件依据是 TRM 5.1.1 的 H.264 Main10 一行与表 5-4 的输出格式。运行时的
 * vk_video_is_profile_supported 只放这一种，驱动再判一遍。 */
static void
test_h264_high_10(void)
{
   VkVideoDecodeH264ProfileInfoKHR info = h264_info(
      STD_VIDEO_H264_PROFILE_IDC_HIGH_10,
      VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR);
   VkVideoProfileInfoKHR profile;
   enum panvk_video_codec codec;
   VkResult result;

   /* 4:2:0 10 位受理，归 H.264 这一行（10 位输出走 P010，与 HEVC Main10 同一条路）。 */
   profile = make_profile(VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR,
                          VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
                          VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR,
                          VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR, &info);
   result = panvk_video_profile_check(&profile, &codec, NULL);
   CHECK(result == VK_SUCCESS && codec == PANVK_VIDEO_CODEC_H264,
         "H.264 High 10 4:2:0 10-bit refused: %d", (int)result);

   /* 其余组合都拒（运行时的剖面约束给 CODEC）：8 位、两个位深不同、4:2:2、4:0:0。 */
   {
      static const struct {
         VkVideoChromaSubsamplingFlagBitsKHR chroma;
         VkVideoComponentBitDepthFlagBitsKHR luma;
         VkVideoComponentBitDepthFlagBitsKHR chroma_depth;
         const char *what;
      } refused[] = {
         {VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
          VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
          VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR, "4:2:0 8-bit"},
         {VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
          VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR,
          VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR, "4:2:0 luma 10 / chroma 8"},
         {VK_VIDEO_CHROMA_SUBSAMPLING_422_BIT_KHR,
          VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR,
          VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR, "4:2:2 10-bit"},
         {VK_VIDEO_CHROMA_SUBSAMPLING_MONOCHROME_BIT_KHR,
          VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
          VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR, "4:0:0 8-bit"},
      };

      for (unsigned i = 0; i < sizeof(refused) / sizeof(refused[0]); i++) {
         profile = make_profile(VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR,
                                refused[i].chroma, refused[i].luma,
                                refused[i].chroma_depth, &info);
         result = panvk_video_profile_check(&profile, &codec, NULL);
         CHECK(result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR,
               "H.264 High 10 %s accepted or wrong code: %d", refused[i].what,
               (int)result);
      }
   }

   /* High 的单色（4:0:0 8 位）照旧受理：这条不动，作为上面四项的对照。 */
   info = h264_info(STD_VIDEO_H264_PROFILE_IDC_HIGH,
                    VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR);
   profile = make_profile(VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR,
                          VK_VIDEO_CHROMA_SUBSAMPLING_MONOCHROME_BIT_KHR,
                          VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
                          VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR, &info);
   result = panvk_video_profile_check(&profile, &codec, NULL);
   CHECK(result == VK_SUCCESS && codec == PANVK_VIDEO_CODEC_H264,
         "H.264 High 4:0:0 8-bit refused: %d", (int)result);
}

/* ---- 7. 解码尺寸界 ---------------------------------------------------------- */

static void
check_size(enum panvk_video_codec codec, uint32_t width, uint32_t height,
           int expected)
{
   const int got = panvk_video_decoder_size_supported(codec, width, height);

   CHECK(got == expected, "codec %u %ux%u: got %d, expected %d",
         (unsigned)codec, width, height, got, expected);
   CHECK(got == vcore_c_decoder_size_supported((uint32_t)codec, width, height),
         "codec %u %ux%u: panvk %d differs from vcore_c %d", (unsigned)codec,
         width, height, got,
         vcore_c_decoder_size_supported((uint32_t)codec, width, height));
}

static void
test_sizes(void)
{
   /* H.264 的界是 64～16384 且宽高必须是偶数（VideoCaps.h 的 LimitsForCodec）。 */
   check_size(PANVK_VIDEO_CODEC_H264, 63, 64, 0);
   check_size(PANVK_VIDEO_CODEC_H264, 64, 64, 1);
   check_size(PANVK_VIDEO_CODEC_H264, 65, 64, 0);
   check_size(PANVK_VIDEO_CODEC_H264, 16384, 16384, 1);
   check_size(PANVK_VIDEO_CODEC_H264, 16385, 16384, 0);

   /* HEVC 与 VP9 是 64～8192 × 4352，不要求偶数。 */
   check_size(PANVK_VIDEO_CODEC_H265_MAIN10, 8192, 4352, 1);
   check_size(PANVK_VIDEO_CODEC_H265_MAIN10, 8193, 4352, 0);
   check_size(PANVK_VIDEO_CODEC_VP9_PROFILE2, 8192, 4352, 1);
   check_size(PANVK_VIDEO_CODEC_VP9_PROFILE2, 64, 4353, 0);

   /* AV1 是 64～4096 × 2304。 */
   check_size(PANVK_VIDEO_CODEC_AV1_MAIN, 4096, 2304, 1);
   check_size(PANVK_VIDEO_CODEC_AV1_MAIN, 4097, 2304, 0);
}

/* ---- 8. H.264 colmv 按实际帧尺寸分档 --------------------------------------- */

/* 生产算式（vcore_decode.cpp 的 core_colmv_size 与寄存器库 vcodec_layout.h 同一
 * 份）：帧编码（压缩布局）与场编码（块布局乘 2）取大。这里用 colmv_compressed
 * 与本地算式拼出，不依赖 vcodec_layout_colmv_size（后者在 f-t389b 这种 sccache
 * 对象上与 rkvcore 链接时有 COMDAT 冲突，见回执）。 */
static uint64_t
test_align_up(uint64_t v, uint64_t a)
{
   return (v + a - 1u) & ~(a - 1u);
}

static uint64_t
h264_colmv_bytes(uint32_t width, uint32_t height)
{
   const uint64_t wa = test_align_up(width, 64u);
   const uint64_t frame =
      vcodec_layout_colmv_compressed((uint32_t)wa,
                                     (uint32_t)test_align_up(height, 64u),
                                     64u, 16u);
   const uint64_t rows = (height + 15u) / 16u;
   const uint64_t field_h = (rows + 1u) / 2u * 16u;
   const uint64_t ha = test_align_up(field_h, 64u);
   const uint64_t field =
      test_align_up((wa / 4u) * (ha / 4u) * 16u, 128u) * 2u;

   return frame > field ? frame : field;
}

static void
test_h264_colmv_scaling(void)
{
   const uint64_t at_1080 = h264_colmv_bytes(1920u, 1088u);
   const uint64_t at_4k = h264_colmv_bytes(3840u, 2176u);
   const uint64_t at_8k = h264_colmv_bytes(8192u, 4352u);
   const uint64_t at_max_placeholder = h264_colmv_bytes(16384u, 16384u);

   /* 1080p 的一份 colmv 远小于 8K 的上界，更远小于旧的 16384×16384 占位值
    * （修前每号一律按 256 MiB 建）。 */
   CHECK(at_1080 < at_8k / 8u,
         "1080p colmv %llu is not far below the 8K bound %llu",
         (unsigned long long)at_1080, (unsigned long long)at_8k);
   CHECK(at_8k < at_max_placeholder / 6u,
         "8K colmv %llu is not far below the 16384 placeholder %llu",
         (unsigned long long)at_8k,
         (unsigned long long)at_max_placeholder);
   /* 4K 的像素数是 1080p 的 4 倍（3840×2176 / 1920×1088），colmv 随面积线性
    * 缩放，不是固定为上界。 */
   CHECK(at_4k > at_1080 * 35u / 10u && at_4k < at_1080 * 45u / 10u,
         "4K colmv %llu is not about 4x the 1080p %llu",
         (unsigned long long)at_4k, (unsigned long long)at_1080);
   CHECK(at_8k > at_4k * 39u / 10u && at_8k < at_4k * 46u / 10u,
         "8K colmv %llu is not about 4x the 4K %llu",
         (unsigned long long)at_8k, (unsigned long long)at_4k);
}

int
main(void)
{
   test_plan_and_caps();
   test_av1_node_unavailable();
   test_switches_off();
   test_ready_and_env();
   test_refused_profiles();
   test_h264_high_10();
   test_sizes();
   test_h264_colmv_scaling();

   if (failures) {
      printf("panvk_video_rules: %d check(s) failed\n", failures);
      return 1;
   }

   printf("panvk_video_rules: all checks passed\n");
   return 0;
}
