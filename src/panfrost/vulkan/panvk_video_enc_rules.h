/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-ENC

/*
 * panvk_video_enc_rules.h --
 *     Vulkan 视频编码的判定规则，全部是静态内联纯函数：由物理设备读到的视频事实
 *     算出两种编码格式报不报、一种 profile 的能力数值与质量级别属性。
 *
 *     编码的能力数值取自编码库（src/rockchip/venc）的常量与本事的设计，不另算：
 *     尺寸界是编码库的配置界，码率上限与缺省 QP 是码率模块的常量，pictureAccess-
 *     Granularity 是编码块的尺寸（H.264 的宏块 16×16、H.265 的 CTU 64×64）。
 *
 *     本头只依赖 Vulkan 头、视频标准头、panvk_video.h 的事实结构与编码库的三个
 *     常量头。解码规则的 panvk_video_rules.h 不包含：两个小工具（pNext 上找结构、
 *     写原因并回错误码）按同值另写一份，开关的下标与"存在且为 1 才开"的取值也按
 *     同值另写一份。C 与 C++ 都能包含（单测按 C 包含）。
 */

#ifndef PANVK_VIDEO_ENC_RULES_H
#define PANVK_VIDEO_ENC_RULES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vulkan/vulkan.h"

#include "venc_h264.h"
#include "venc_h265.h"
#include "venc_rc.h"

#include "panvk_video.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 规范对 profile 组合的约束（实现与 C 外壳同值的地方在运行时 vk_video.c；
 * 本头按原型声明，避免把运行时的整份头带进来。解码规则的 panvk_video_rules.h
 * 声明的是同一项，两个头同时包含时声明相同）。调用方必须先保证 pNext 里有对应
 * 编码的 profile 结构：运行时按 vk_find_struct_const 直取，不做空指针检查。 */
VkResult
vk_video_is_profile_supported(const VkVideoProfileInfoKHR *video_profile);

/* ---- 两种编码格式与事实里两个开关 -------------------------------------------- */

/* 编码格式。不复用解码的 enum panvk_video_codec：那六个值既是解码的格式，又是
 * profile 计划的行号；编码只有两种格式、各自一行。取值可能与解码的枚举相同
 * （两套都从 0 起编号），语义不同，用哪一个由调用方的入参类型决定。 */
enum panvk_video_enc_codec {
   PANVK_VIDEO_ENC_CODEC_H264 = 0,
   PANVK_VIDEO_ENC_CODEC_H265 = 1,
   PANVK_VIDEO_ENC_CODEC_COUNT = 2,
};

/* 事实里两个编码开关的下标：与 panvk_video_rules.h 的 enum panvk_video_switch_idx
 * 相同（解码 H.264、解码 HEVC 在前，编码两个在后）。值名与 D3D12 的
 * d3d12_video_rules.h 相同，窄字符的一份写在这里。 */
#define PANVK_VIDEO_ENC_SWITCH_IDX_H264 2
#define PANVK_VIDEO_ENC_SWITCH_IDX_HEVC 3

/* 开关读数"存在且为 1 才开"：事实的读取端把读到 REG_DWORD 且取值为 1 归为
 * kind = ON（0），读到别的值归为 OFF（1），没读到或读失败归为 MISSING 及以上。
 * 三个取值与 panvk_video_rules.h 的 enum panvk_video_switch_kind 相同；判定只看
 * ON 一项。 */
#define PANVK_VIDEO_ENC_SWITCH_KIND_ON 0
#define PANVK_VIDEO_ENC_SWITCH_KIND_OFF 1
#define PANVK_VIDEO_ENC_SWITCH_KIND_MISSING 2

/* 一种编码格式的开关读数下标。 */
static inline unsigned
panvk_video_enc_switch_idx(enum panvk_video_enc_codec codec)
{
   return codec == PANVK_VIDEO_ENC_CODEC_H265 ? PANVK_VIDEO_ENC_SWITCH_IDX_HEVC
                                              : PANVK_VIDEO_ENC_SWITCH_IDX_H264;
}

/* 两个开关的值名（日志用）：按格式给。 */
static inline const char *
panvk_video_enc_switch_name(enum panvk_video_enc_codec codec)
{
   return codec == PANVK_VIDEO_ENC_CODEC_H265 ? "VideoEncodeHevc"
                                              : "VideoEncodeH264";
}

/* 事实里 VEPU580 的节点序（0 = 没有该单元的节点）：单元 3 的节点，见
 * panvk_video.h 的 node_ordinal。 */
static inline uint32_t
panvk_video_enc_node(const struct panvk_video_facts *facts)
{
   return facts->node_ordinal[VCORE_C_UNIT_VEPU580 - 1];
}

/* ---- 两个小工具 -------------------------------------------------------------- */

/* pNext 链上按结构类型找一项；没有时回 NULL。与解码规则的 panvk_video_find_struct
 * 同值。 */
static inline const void *
panvk_video_enc_find_struct(const void *chain, VkStructureType s_type)
{
   const VkBaseInStructure *s = (const VkBaseInStructure *)chain;

   while (s != NULL) {
      if (s->sType == s_type)
         return s;
      s = s->pNext;
   }
   return NULL;
}

/* 写原因短词（可为 NULL）并回错误码。与解码规则的 panvk_video_refuse 同值。 */
static inline VkResult
panvk_video_enc_refuse(VkResult result, const char **reason, const char *why)
{
   if (reason != NULL)
      *reason = why;
   return result;
}

/* ---- profile 的受理 ---------------------------------------------------------- */

/* 本硬件收的编码 profile：
 *   · 视频处理一律 4:2:0，亮度与色度都是 8 位；
 *   · H.264 收 Constrained Baseline（STD_VIDEO_H264_PROFILE_IDC_BASELINE 在 Vulkan
 *     里就是 Constrained Baseline，编码库置 constraint_set1_flag）、Main、High；
 *   · H.265 只收 Main。
 * 判定次序：操作 → 运行时对 profile 组合的约束 → 格式 → profile。运行时的
 * vk_video_is_profile_supported 先过一遍规范对 profile 组合的约束（位数与
 * profile 的搭配等），本硬件再按上面的范围收窄。格式的拒绝用
 * FORMAT_NOT_SUPPORTED、profile 的拒绝用 CODEC_NOT_SUPPORTED，与解码规则同一分法。
 * *out_codec 与 *reason 只在判定之后写，可为 NULL。 */
static inline VkResult
panvk_video_enc_profile_check(const VkVideoProfileInfoKHR *profile,
                              enum panvk_video_enc_codec *out_codec,
                              const char **reason)
{
   const void *codec_info;
   uint32_t chroma, luma, chroma_depth;
   enum panvk_video_enc_codec codec;
   VkResult result;

   if (out_codec != NULL)
      *out_codec = PANVK_VIDEO_ENC_CODEC_COUNT;

   switch (profile->videoCodecOperation) {
   case VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR:
      codec_info = panvk_video_enc_find_struct(
         profile->pNext, VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_PROFILE_INFO_KHR);
      codec = PANVK_VIDEO_ENC_CODEC_H264;
      break;
   case VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR:
      codec_info = panvk_video_enc_find_struct(
         profile->pNext, VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_PROFILE_INFO_KHR);
      codec = PANVK_VIDEO_ENC_CODEC_H265;
      break;
   default:
      /* NONE、四种解码操作与 AV1 编码都算操作不支持：本模块只做 H.264 与 H.265
       * 编码。 */
      return panvk_video_enc_refuse(
         VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR, reason, "operation");
   }
   if (codec_info == NULL)
      return panvk_video_enc_refuse(
         VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR, reason, "codec");

   /* 规范对 profile 组合的约束（运行时 vk_video.c 的实现）。放在本硬件判定之前：
    * 位数与 profile 自相矛盾的输入按运行时给的错误码返回。 */
   result = vk_video_is_profile_supported(profile);
   if (result != VK_SUCCESS)
      return panvk_video_enc_refuse(result, reason, "profile");

   chroma = (uint32_t)profile->chromaSubsampling;
   luma = (uint32_t)profile->lumaBitDepth;
   chroma_depth = (uint32_t)profile->chromaBitDepth;

   /* 本硬件只做 4:2:0、8 位。 */
   if (chroma != VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR)
      return panvk_video_enc_refuse(
         VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR, reason, "format");
   if (luma != VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR ||
       chroma_depth != VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR)
      return panvk_video_enc_refuse(
         VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR, reason, "format");

   switch (codec) {
   case PANVK_VIDEO_ENC_CODEC_H264: {
      const VkVideoEncodeH264ProfileInfoKHR *h264 =
         (const VkVideoEncodeH264ProfileInfoKHR *)codec_info;

      switch (h264->stdProfileIdc) {
      case STD_VIDEO_H264_PROFILE_IDC_BASELINE:
      case STD_VIDEO_H264_PROFILE_IDC_MAIN:
      case STD_VIDEO_H264_PROFILE_IDC_HIGH:
         break;
      default:
         return panvk_video_enc_refuse(
            VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR, reason, "codec");
      }
      break;
   }
   case PANVK_VIDEO_ENC_CODEC_H265: {
      const VkVideoEncodeH265ProfileInfoKHR *h265 =
         (const VkVideoEncodeH265ProfileInfoKHR *)codec_info;

      if (h265->stdProfileIdc != STD_VIDEO_H265_PROFILE_IDC_MAIN)
         return panvk_video_enc_refuse(
            VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR, reason, "codec");
      break;
   }
   default:
      return panvk_video_enc_refuse(
         VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR, reason, "operation");
   }

   if (out_codec != NULL)
      *out_codec = codec;
   if (reason != NULL)
      *reason = "reported";
   return VK_SUCCESS;
}

/* ---- 报不报 ------------------------------------------------------------------ */

/* 一种编码格式报不报。返回 "reported"，或第一个不成立
 * 的那一项的原因短词：
 *   "not-capable"             0xE08 读不到、视频没开或不在运行
 *   "node unavailable"        节点映射里没有 VEPU580 的节点
 *   "switch-off"              该编码标准的开关没开（开发板缺省读取为 missing，按关）
 *   "not ready"               就绪位没置（两种格式的验收通过之前都走这条）
 *   "disabled by RK_VK_VIDEO" RK_VK_VIDEO 为 0
 * 判定的次序就是上面的次序。ready_mask 取 panvk_video.h 的
 * PANVK_VIDEO_CODEC_ENC_H264 与 _H265 两位；env 是 RK_VK_VIDEO 的判定（事实的
 * env_on，单独传入以便传入值）。 */
static inline const char *
panvk_video_enc_profile_reported(const struct panvk_video_facts *facts,
                                 enum panvk_video_enc_codec codec,
                                 uint32_t ready_mask, int env)
{
   const uint32_t ready_bit = codec == PANVK_VIDEO_ENC_CODEC_H265
                                 ? PANVK_VIDEO_CODEC_ENC_H265
                                 : PANVK_VIDEO_CODEC_ENC_H264;

   /* 编码能力：0xE08 的读数可用、视频开、在运行（与 D3D12 的
    * d3d12_video_classes_judge 的编码一项同一组条件）。 */
   if (!facts->e08_ok || facts->e08_video_enable != 1u ||
       facts->e08_running != 1u)
      return "not-capable";
   if (panvk_video_enc_node(facts) == 0u)
      return "node unavailable";
   if (facts->sw[panvk_video_enc_switch_idx(codec)].kind !=
       PANVK_VIDEO_ENC_SWITCH_KIND_ON)
      return "switch-off";
   if ((ready_mask & ready_bit) == 0u)
      return "not ready";
   if (!env)
      return "disabled by RK_VK_VIDEO";
   return "reported";
}

/* ---- H.264 的 stdSyntaxFlags ------------------------------------------------- */

/* VkVideoEncodeH264CapabilitiesKHR::stdSyntaxFlags 的取值（
 * 十一位）。每一位表示"实现支持应用给的那一项、不必覆盖"；依据分两类：参数集
 * 字段是编码库的外部参数集入口收下并照用的（venc_h264.h 的 VENC_H264_EXT_PS 与
 * venc_h264_ext_ps 的核对），片头字段由硬件按本帧入参写。
 *
 * 报的位：
 *   0x00000008 CHROMA_QP_INDEX_OFFSET           ← EXT_PS.ChromaQpOffset（-12～12 收）
 *   0x00000010 SECOND_CHROMA_QP_INDEX_OFFSET    ← EXT_PS.SecondChromaQpOffset（同上）
 *   0x00000020 PIC_INIT_QP_MINUS26              ← EXT_PS.PicInitQp 减 26（0～51 收）
 *   0x00000200 TRANSFORM_8X8_MODE_FLAG_SET      ← EXT_PS.Transform8x8（profile 100 收 1）
 *   0x00000800 ENTROPY_CODING_MODE_FLAG_UNSET   ← EXT_PS.EntropyCabac 为 0（CAVLC，
 *                                                 三个 profile 都收）
 *   0x00001000 ENTROPY_CODING_MODE_FLAG_SET     ← EXT_PS.EntropyCabac 为 1（CABAC，
 *                                                 profile 77、100 收）
 *   0x00002000 DIRECT_8X8_INFERENCE_FLAG_UNSET  ← EXT_PS.Direct8x8 为 0
 *   0x00004000 CONSTRAINED_INTRA_PRED_FLAG_SET  ← EXT_PS.ConstrainedIntra 为 1
 *   0x00008000 DEBLOCKING_FILTER_DISABLED       ← VENC_H264_ENCODE_EXT.DeblockIdc 为 1，
 *                                                 硬件按它写片头
 *   0x00010000 DEBLOCKING_FILTER_ENABLED        ← DeblockIdc 为 0
 *   0x00020000 DEBLOCKING_FILTER_PARTIAL        ← DeblockIdc 为 2
 *
 * 不报的位与覆盖值（硬件不能照办的字段一律按库的值改写，覆盖表照此写
 * 覆盖表）：
 *   0x00000001 SEPARATE_COLOR_PLANE_FLAG_SET   → separate_colour_plane_flag 覆盖为 0
 *                                                （只做 4:2:0）
 *   0x00000002 QPPRIME_Y_ZERO_TRANSFORM_BYPASS → qpprime_y_zero_transform_bypass_flag
 *                                                覆盖为 0（venc_h264_ps.c 写 0）
 *   0x00000004 SCALING_MATRIX_PRESENT_FLAG_SET → seq/pic_scaling_matrix_present
 *                                                覆盖为 0（venc_h264_ps.c 写 0）
 *   0x00000040 WEIGHTED_PRED_FLAG_SET          → weighted_pred_flag 覆盖为 0
 *                                                （EXT_PS.WeightedPred 只收 0）
 *   0x00000080 WEIGHTED_BIPRED_IDC_EXPLICIT    → weighted_bipred_idc 覆盖为 0
 *   0x00000100 WEIGHTED_BIPRED_IDC_IMPLICIT       （不编 B 帧）
 *   0x00000400 DIRECT_SPATIAL_MV_PRED_UNSET    → direct_spatial_mv_pred_flag 覆盖为 1
 *                                                （只在 B 片出现，不编 B 帧）
 *   0x00080000 SLICE_QP_DELTA                  → slice_qp_delta 覆盖为库按 QP 算的值
 *                                                （应用不给这一项）
 *   0x00100000 DIFFERENT_SLICE_QP_DELTA        → 一帧一片，各片相同 */
#define PANVK_VIDEO_ENC_H264_STD_SYNTAX_FLAGS 0x0003fa38u

/* ---- H.265 的 stdSyntaxFlags ------------------------------------------------- */

/* VkVideoEncodeH265CapabilitiesKHR::stdSyntaxFlags 的取值（0x1802，参考脚本第 3
 * 节）。报的位：
 *   0x00000002 SAMPLE_ADAPTIVE_OFFSET_ENABLED_FLAG_SET ← EXT_PS.SaoEnabled（0/1 收）
 *   0x00000800 TRANSFORM_SKIP_ENABLED_FLAG_UNSET      ← EXT_PS.TransformSkip 只收 0
 *   0x00001000 PPS_SLICE_CHROMA_QP_OFFSETS_PRESENT    ←
 *              EXT_PS.SliceChromaQpOffsetsPresent（0/1 收）
 *
 * 不报的位与覆盖值（覆盖表照此写）：
 *   0x00000001 SEPARATE_COLOR_PLANE            → 覆盖为 0（只做 4:2:0）
 *   0x00000004 SCALING_LIST_DATA_PRESENT       → 覆盖为 0（ScalingListEnabled 0）
 *   0x00000008 PCM_ENABLED                     → 覆盖为 0（PcmEnabled 0）
 *   0x00000010 SPS_TEMPORAL_MVP_ENABLED        → 覆盖为 0（TemporalMvpEnabled 0）
 *   0x00000020 INIT_QP_MINUS26                 → 覆盖为库的 PicInitQp 减 26
 *                                                （EXT_PS 没有这一项）
 *   0x00000040 WEIGHTED_PRED_FLAG_SET          → 覆盖为 0（不编 B 帧）
 *   0x00000080 WEIGHTED_BIPRED_FLAG_SET        → 覆盖为 0（不用双向加权预测）
 *   0x00000100 LOG2_PARALLEL_MERGE_LEVEL_MINUS2→ 覆盖为 0
 *                                                （Log2ParallelMergeLevelMinus2 0）
 *   0x00000200 SIGN_DATA_HIDING_ENABLED        → 覆盖为 0（SignDataHiding 0）
 *   0x00000400 TRANSFORM_SKIP_ENABLED_FLAG_SET → 覆盖为 0（TransformSkip 只收 0）
 *   0x00002000 TRANSQUANT_BYPASS_ENABLED       → 覆盖为 0（TransquantBypass 0）
 *   0x00004000 CONSTRAINED_INTRA_PRED_SET      → 覆盖为 0（EXT_PS 只收 0）
 *   0x00008000 ENTROPY_CODING_SYNC_ENABLED     → 覆盖为 0（EntropyCodingSync 0）
 *   0x00010000 DEBLOCKING_FILTER_OVERRIDE      → 覆盖为 0
 *                                                （DeblockingOverrideEnabled 0）
 *   0x00020000 DEPENDENT_SLICE_SEGMENTS_ENABLED→ 覆盖为 0（一帧一片）
 *   0x00040000 DEPENDENT_SLICE_SEGMENT_FLAG    → 覆盖为 0（一帧一片）
 *   0x00080000 SLICE_QP_DELTA                  → 覆盖为库按 QP 算的值
 *   0x00100000 DIFFERENT_SLICE_QP_DELTA        → 覆盖为 0（一帧一片） */
#define PANVK_VIDEO_ENC_H265_STD_SYNTAX_FLAGS 0x00001802u

/* ---- 能力数值 ---------------------------------------------------------------- */

/* 一种编码格式的全部能力数值。把这里的字段照抄进
 * 应用的 VkVideoCapabilitiesKHR 与 pNext 上对应编码的能力结构；验收时
 * 按它核对。字段的取值来源写在各处注释里。 */
struct panvk_video_enc_caps {
   /* VkVideoCapabilitiesKHR 的字段 */
   VkExtent2D min_coded_extent;      /* 编码库的配置下界 */
   VkExtent2D max_coded_extent;      /* 编码库的配置上界 */
   VkExtent2D picture_access_granularity;
   uint32_t   min_bitstream_buffer_offset_alignment;
   uint32_t   min_bitstream_buffer_size_alignment;
   uint32_t   max_dpb_slots;
   uint32_t   max_active_reference_pictures;
   const char *std_header_version_name;
   uint32_t   std_header_version;

   /* VkVideoEncodeCapabilitiesKHR 的字段 */
   uint32_t   encode_flags;
   uint32_t   rate_control_modes;
   uint32_t   max_rate_control_layers;
   uint64_t   max_bitrate;
   uint32_t   max_quality_levels;
   VkExtent2D encode_input_picture_granularity;
   uint32_t   supported_encode_feedback_flags;

   /* 两种格式各自的 VkVideoEncodeH26xCapabilitiesKHR 的字段。不适用于该格式的
    * 项取 0（H.264 没有 maxTiles，H.265 没有 maxSliceCount）。 */
   uint32_t   std_flags;
   uint32_t   max_level_idc;
   uint32_t   max_slice_count;
   uint32_t   max_slice_segment_count;
   VkExtent2D max_tiles;
   uint32_t   ctb_sizes;
   uint32_t   transform_block_sizes;
   uint32_t   max_p_picture_l0_reference_count;
   uint32_t   max_b_picture_l0_reference_count;
   uint32_t   max_l1_reference_count;
   uint32_t   max_temporal_layer_count;
   uint32_t   max_sub_layer_count;
   int32_t    min_qp;
   int32_t    max_qp;
   uint32_t   std_syntax_flags;
};

/* 编码会话的 DPB 槽数上限（两种格式相同）。
 *
 * DPB 槽是应用给参考图像起的编号，硬件一帧只读一个参考（活动参考数另报 1），槽数
 * 只决定应用同时能占住多少份重建帧。FFmpeg 的 Vulkan 编码器给每一帧在发出时占一个
 * 空槽，这一帧不再被参考且已取回结果时才放回（libavcodec/vulkan_encode.c 的
 * vulkan_encode_issue 与 vulkan_encode_free_pic）；找不到空槽时 av_assert0 结束
 * 进程。只编 P 帧、async_depth 取缺省 2 时同时占住 4 个槽（在途 2 帧、上一帧的参考、
 * 再上一帧的参考），async_depth 为 n 时占 n + 2 个。取 16 与 ANV 的编码能力相同
 * （anv_video.c 的 ANV_VIDEO_H264_MAX_NUM_REF_FRAME 与 ANV_VIDEO_H265_MAX_NUM_REF_FRAME），
 * 也是 H.265 的 DPB 上限（STD_VIDEO_H265_MAX_DPB_SIZE）。代价：FFmpeg 按槽数建分层
 * DPB 图像，1920×1080 一层约 3.4 MB，16 层约 54 MB。 */
#define PANVK_VIDEO_ENC_MAX_DPB_SLOTS 16u

/* 一份编码格式的能力数值。codec 不在两种之内时全 0。
 *
 * 数值依据：
 *   · 尺寸界取编码库的配置界 64×64～4096×2304（venc_h264.h、venc_h265.h 的
 *     VENC_H26x_MIN_DIM/_MAX_WIDTH/_MAX_HEIGHT）；
 *   · pictureAccessGranularity 取编码块的尺寸：H.264 的宏块 16×16
 *     （VENC_H264_DIM_ALIGN），H.265 的 CTU 64×64（VENC_H265_CTB_SIZE）；
 *   · 码流的两个对齐取 8：VEPU580 的码流写指针只用地址的 bit 30:3；
 *   · maxDpbSlots 取 PANVK_VIDEO_ENC_MAX_DPB_SLOTS（理由见该常量）、
 *     maxActiveReferencePictures 1，参考数各 1、0、0（只编 IDR 与 P 帧，一帧一片，
 *     最多一个参考）；
 *   · stdHeaderVersion 取 vk.xml 的 VK_STD_vulkan_video_codec_h26x_encode 版本；
 *   · 编码能力的 flags 0x3（preceding externally encoded bytes 与码流越界的检测，
 *     后者为查询写 INSUFFICIENT_BITSTREAM_BUFFER_RANGE 的依据）、
 *     rateControlModes 0x7（DISABLED、CBR、PEAK_VBR）、maxRateControlLayers 1、
 *     maxBitrate 取 VENC_RC_BPS_MAX、maxQualityLevels 1、
 *     encodeInputPictureGranularity 与 pictureAccessGranularity 相同（RADV
 *     radv_video.c 的同一写法）、supportedEncodeFeedbackFlags 0x7（三项反馈都报）；
 *   · 两种格式的 std flags 都是 0x40（per-picture-type min/max QP：I 与 P 各自
 *     一个 QP）、maxLevelIdc 按（30 帧/秒下 H.264 5.2、H.265 6.0）、
 *     QP 0～51，两个 GopRemainingFrames 为假；
 *   · H.265 的 ctbSizes 0x4（64×64）、transformBlockSizes 0xf（4、8、16、32），
 *     maxTiles 1×1（不用 tile），maxSliceSegmentCount 1、maxSubLayerCount 1。 */
static inline void
panvk_video_enc_caps_get(enum panvk_video_enc_codec codec,
                         struct panvk_video_enc_caps *out)
{
   struct panvk_video_enc_caps caps;

   memset(&caps, 0, sizeof(caps));

   switch (codec) {
   case PANVK_VIDEO_ENC_CODEC_H264:
      caps.min_coded_extent = (VkExtent2D){VENC_H264_MIN_DIM, VENC_H264_MIN_DIM};
      caps.max_coded_extent =
         (VkExtent2D){VENC_H264_MAX_WIDTH, VENC_H264_MAX_HEIGHT};
      caps.picture_access_granularity =
         (VkExtent2D){VENC_H264_DIM_ALIGN, VENC_H264_DIM_ALIGN};
      caps.std_header_version_name =
         VK_STD_VULKAN_VIDEO_CODEC_H264_ENCODE_EXTENSION_NAME;
      caps.std_header_version =
         VK_STD_VULKAN_VIDEO_CODEC_H264_ENCODE_SPEC_VERSION;
      caps.max_level_idc = (uint32_t)STD_VIDEO_H264_LEVEL_IDC_5_2;
      caps.max_slice_count = 1;
      caps.max_temporal_layer_count = 1;
      caps.std_syntax_flags = PANVK_VIDEO_ENC_H264_STD_SYNTAX_FLAGS;
      break;
   case PANVK_VIDEO_ENC_CODEC_H265:
      caps.min_coded_extent = (VkExtent2D){VENC_H265_MIN_DIM, VENC_H265_MIN_DIM};
      caps.max_coded_extent =
         (VkExtent2D){VENC_H265_MAX_WIDTH, VENC_H265_MAX_HEIGHT};
      caps.picture_access_granularity =
         (VkExtent2D){VENC_H265_CTB_SIZE, VENC_H265_CTB_SIZE};
      caps.std_header_version_name =
         VK_STD_VULKAN_VIDEO_CODEC_H265_ENCODE_EXTENSION_NAME;
      caps.std_header_version =
         VK_STD_VULKAN_VIDEO_CODEC_H265_ENCODE_SPEC_VERSION;
      caps.max_level_idc = (uint32_t)STD_VIDEO_H265_LEVEL_IDC_6_0;
      caps.max_slice_segment_count = 1;
      caps.max_tiles = (VkExtent2D){1, 1};
      caps.ctb_sizes = VK_VIDEO_ENCODE_H265_CTB_SIZE_64_BIT_KHR;
      caps.transform_block_sizes = VK_VIDEO_ENCODE_H265_TRANSFORM_BLOCK_SIZE_4_BIT_KHR |
                                   VK_VIDEO_ENCODE_H265_TRANSFORM_BLOCK_SIZE_8_BIT_KHR |
                                   VK_VIDEO_ENCODE_H265_TRANSFORM_BLOCK_SIZE_16_BIT_KHR |
                                   VK_VIDEO_ENCODE_H265_TRANSFORM_BLOCK_SIZE_32_BIT_KHR;
      caps.max_sub_layer_count = 1;
      caps.std_syntax_flags = PANVK_VIDEO_ENC_H265_STD_SYNTAX_FLAGS;
      break;
   default:
      memset(out, 0, sizeof(*out));
      return;
   }

   caps.min_bitstream_buffer_offset_alignment = 8;
   caps.min_bitstream_buffer_size_alignment = 8;
   caps.max_dpb_slots = PANVK_VIDEO_ENC_MAX_DPB_SLOTS;
   caps.max_active_reference_pictures = 1;

   caps.encode_flags =
      VK_VIDEO_ENCODE_CAPABILITY_PRECEDING_EXTERNALLY_ENCODED_BYTES_BIT_KHR |
      VK_VIDEO_ENCODE_CAPABILITY_INSUFFICIENT_BITSTREAM_BUFFER_RANGE_DETECTION_BIT_KHR;
   caps.rate_control_modes = VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR |
                             VK_VIDEO_ENCODE_RATE_CONTROL_MODE_CBR_BIT_KHR |
                             VK_VIDEO_ENCODE_RATE_CONTROL_MODE_VBR_BIT_KHR;
   caps.max_rate_control_layers = 1;
   caps.max_bitrate = VENC_RC_BPS_MAX;
   caps.max_quality_levels = 1;
   caps.encode_input_picture_granularity = caps.picture_access_granularity;
   caps.supported_encode_feedback_flags =
      VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BUFFER_OFFSET_BIT_KHR |
      VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BYTES_WRITTEN_BIT_KHR |
      VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_HAS_OVERRIDES_BIT_KHR;

   caps.std_flags = VK_VIDEO_ENCODE_H264_CAPABILITY_PER_PICTURE_TYPE_MIN_MAX_QP_BIT_KHR;
   caps.max_p_picture_l0_reference_count = 1;
   caps.max_b_picture_l0_reference_count = 0;
   caps.max_l1_reference_count = 0;
   caps.min_qp = 0;
   caps.max_qp = 51;

   *out = caps;
}

/* 填一个 profile 的 VkVideoCapabilitiesKHR 与其 pNext 上的两个编码能力结构。
 * profile 不受理时返回那个错误码、不写任何字段。基础能力的 flags 报 0：编码的
 * 参考图像与重建帧由会话自己管，不需要 SEPARATE_REFERENCE_IMAGES；pNext 上没有
 * 的结构不写。 */
static inline VkResult
panvk_video_enc_fill_capabilities(const VkVideoProfileInfoKHR *profile,
                                  VkVideoCapabilitiesKHR *caps)
{
   struct panvk_video_enc_caps enc;
   enum panvk_video_enc_codec codec;
   VkResult result;

   result = panvk_video_enc_profile_check(profile, &codec, NULL);
   if (result != VK_SUCCESS)
      return result;

   panvk_video_enc_caps_get(codec, &enc);

   caps->flags = 0;
   caps->minBitstreamBufferOffsetAlignment =
      enc.min_bitstream_buffer_offset_alignment;
   caps->minBitstreamBufferSizeAlignment = enc.min_bitstream_buffer_size_alignment;
   caps->pictureAccessGranularity = enc.picture_access_granularity;
   caps->minCodedExtent = enc.min_coded_extent;
   caps->maxCodedExtent = enc.max_coded_extent;
   caps->maxDpbSlots = enc.max_dpb_slots;
   caps->maxActiveReferencePictures = enc.max_active_reference_pictures;
   snprintf(caps->stdHeaderVersion.extensionName,
            sizeof(caps->stdHeaderVersion.extensionName), "%s",
            enc.std_header_version_name);
   caps->stdHeaderVersion.specVersion = enc.std_header_version;

   VkVideoEncodeCapabilitiesKHR *encode_caps = (VkVideoEncodeCapabilitiesKHR *)
      panvk_video_enc_find_struct(caps->pNext,
                                  VK_STRUCTURE_TYPE_VIDEO_ENCODE_CAPABILITIES_KHR);
   if (encode_caps != NULL) {
      encode_caps->flags = enc.encode_flags;
      encode_caps->rateControlModes = enc.rate_control_modes;
      encode_caps->maxRateControlLayers = enc.max_rate_control_layers;
      encode_caps->maxBitrate = enc.max_bitrate;
      encode_caps->maxQualityLevels = enc.max_quality_levels;
      encode_caps->encodeInputPictureGranularity =
         enc.encode_input_picture_granularity;
      encode_caps->supportedEncodeFeedbackFlags =
         enc.supported_encode_feedback_flags;
   }

   if (codec == PANVK_VIDEO_ENC_CODEC_H264) {
      VkVideoEncodeH264CapabilitiesKHR *h264 =
         (VkVideoEncodeH264CapabilitiesKHR *)panvk_video_enc_find_struct(
            caps->pNext,
            VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_CAPABILITIES_KHR);
      if (h264 != NULL) {
         h264->flags = (VkVideoEncodeH264CapabilityFlagsKHR)enc.std_flags;
         h264->maxLevelIdc = (StdVideoH264LevelIdc)enc.max_level_idc;
         h264->maxSliceCount = enc.max_slice_count;
         h264->maxPPictureL0ReferenceCount = enc.max_p_picture_l0_reference_count;
         h264->maxBPictureL0ReferenceCount = enc.max_b_picture_l0_reference_count;
         h264->maxL1ReferenceCount = enc.max_l1_reference_count;
         h264->maxTemporalLayerCount = enc.max_temporal_layer_count;
         h264->expectDyadicTemporalLayerPattern = VK_FALSE;
         h264->minQp = enc.min_qp;
         h264->maxQp = enc.max_qp;
         h264->prefersGopRemainingFrames = VK_FALSE;
         h264->requiresGopRemainingFrames = VK_FALSE;
         h264->stdSyntaxFlags = enc.std_syntax_flags;
      }
   } else {
      VkVideoEncodeH265CapabilitiesKHR *h265 =
         (VkVideoEncodeH265CapabilitiesKHR *)panvk_video_enc_find_struct(
            caps->pNext,
            VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_CAPABILITIES_KHR);
      if (h265 != NULL) {
         h265->flags = (VkVideoEncodeH265CapabilityFlagsKHR)enc.std_flags;
         h265->maxLevelIdc = (StdVideoH265LevelIdc)enc.max_level_idc;
         h265->maxSliceSegmentCount = enc.max_slice_segment_count;
         h265->maxTiles = enc.max_tiles;
         h265->ctbSizes = (VkVideoEncodeH265CtbSizeFlagsKHR)enc.ctb_sizes;
         h265->transformBlockSizes =
            (VkVideoEncodeH265TransformBlockSizeFlagsKHR)enc.transform_block_sizes;
         h265->maxPPictureL0ReferenceCount = enc.max_p_picture_l0_reference_count;
         h265->maxBPictureL0ReferenceCount = enc.max_b_picture_l0_reference_count;
         h265->maxL1ReferenceCount = enc.max_l1_reference_count;
         h265->maxSubLayerCount = enc.max_sub_layer_count;
         h265->expectDyadicTemporalSubLayerPattern = VK_FALSE;
         h265->minQp = enc.min_qp;
         h265->maxQp = enc.max_qp;
         h265->prefersGopRemainingFrames = VK_FALSE;
         h265->requiresGopRemainingFrames = VK_FALSE;
         h265->stdSyntaxFlags = enc.std_syntax_flags;
      }
   }

   return VK_SUCCESS;
}

/* ---- 编码一帧的两条录制期判据 ------------------------------------------------ */

/* 写原因串：以 "<字段> value=<取值>; " 开头，后接人读的原因，装不下时截在末尾。与
 * panvk_video_enc_h264.c、panvk_video_enc_h265.c 的原因串同一形状（不带 field= 前缀，
 * 录制与执行两侧的行里各有自己的 field=）。 */
static inline void
panvk_video_enc_rule_why(char *why, size_t why_size, const char *field,
                         long long value, const char *reason)
{
   if (why == NULL || why_size == 0u)
      return;
   snprintf(why, why_size, "%s value=%lld; %s", field, value, reason);
}

/* setup 槽的有无（VUID-vkCmdEncodeVideoKHR-pEncodeInfo-08377）：
 *   "pEncodeInfo->pSetupReferenceSlot must not be NULL unless the bound video
 *   session was created with VkVideoSessionCreateInfoKHR::maxDpbSlots equal to
 *   zero"（encode.adoc 的 vkCmdEncodeVideoKHR 有效用法）。
 * 规范在同一节另写一句：maxDpbSlots 不为 0 时一律要给 setup 槽，只有按编码格式的语义
 * 请求了参考帧建立（is_reference 为 1）时那个槽才被激活；不作参考的帧照样给 setup 槽，
 * 槽里的内容在编码之后未定义。
 *
 * max_dpb_slots 为 0 的会话（只编帧内）不给 setup 槽：重建帧写进会话内存（执行一侧
 * 判会话内存绑了没有）；给了 setup 槽时由槽号的判据（VUID-08213，槽号小于
 * maxDpbSlots）拒绝。has_setup 为真而 has_picture 为假是 pPictureResource 为空：
 * 规范要求 setup 槽指向一份图像资源（VUID-VkVideoEncodeInfoKHR-pSetupReferenceSlot-
 * 08240："its pPictureResource must not be NULL"）。
 *
 * 不合格时把字段、取值与原因写进 why 并回 false。 */
static inline bool
panvk_video_enc_setup_slot_check(uint32_t max_dpb_slots, bool has_setup,
                                 bool has_picture, char *why, size_t why_size)
{
   if (max_dpb_slots != 0u && !has_setup) {
      char reason[224];

      snprintf(reason, sizeof(reason),
               "the session has maxDpbSlots %u, so every encode operation gives a "
               "setup reference slot (VUID-vkCmdEncodeVideoKHR-pEncodeInfo-08377), "
               "also for a picture that is not a reference picture",
               (unsigned)max_dpb_slots);
      panvk_video_enc_rule_why(why, why_size, "pSetupReferenceSlot", 0, reason);
      return false;
   }
   if (has_setup && !has_picture) {
      panvk_video_enc_rule_why(
         why, why_size, "pSetupReferenceSlot->pPictureResource", 0,
         "the setup reference slot names no picture resource, so the "
         "reconstructed picture has no place (VUID-VkVideoEncodeInfoKHR-"
         "pSetupReferenceSlot-08240)");
      return false;
   }
   return true;
}

/* H.265 的编码尺寸：编码核编的图像是 SPS 的 pic_width_in_luma_samples ×
 * pic_height_in_luma_samples，不是 codedExtent 按 8 取整。依据：
 *   · H.265 7.4.3.2.1：pic_width_in_luma_samples 与 pic_height_in_luma_samples
 *     "shall be an integer multiple of MinCbSizeY"，多出的行列由一致性窗口裁掉
 *     （conf_win_*_offset 指定解码输出的矩形，单位是 SubWidthC、SubHeightC）；
 *   · Vulkan 规范没有规定 SPS 尺寸与 codedExtent 的关系；编码访问的图像范围是
 *     codedExtent 向上取到 pictureAccessGranularity 的整数倍（h265_encode.adoc 的
 *     "H.265 Encode Picture Data Access"），编码输入按 encodeInputPictureGranularity
 *     取数（encode.adoc：codedExtent 之外到粒度边界的像素会参与编码）；
 *   · FFmpeg 按 encodeInputPictureGranularity 取整得 SPS 尺寸、差值写进一致性窗口
 *     （libavcodec/vulkan_encode.c 的 surface_width/height，hw_base_encode_h265.c
 *     的 conf_win_*）；RADV 按 SPS 尺寸编，padding 是 SPS 尺寸与 codedExtent 之差
 *     （radv_video_enc.c 的 radv_enc_session_init）。
 *
 * 判定次序：
 *   1. 宽、高是 MinCbSizeY（1 << (log2_min_luma_coding_block_size_minus3 + 3)）的
 *      整数倍（7.4.3.2.1）；
 *   2. 一致性窗口的左、上偏移为 0：编码核从平面起点读（codedOffset 只能是 0），解码
 *      输出的矩形从 (0, 0) 起才是编码输入的那一块；
 *   3. 裁掉右、下两边之后的尺寸等于 codedExtent（4:2:0 的 SubWidthC、SubHeightC 都
 *      是 2，conformance_window_flag 为 0 时四个偏移按 0 计）；
 *   4. SPS 尺寸不超过 codedExtent 向上取到 granularity（pictureAccessGranularity）
 *      的整数倍：再大编码核就要读写规范允许访问的范围之外。
 * 通过时 *out_size 写 SPS 尺寸（交给编码库作编码宽高）并回 true；不通过时写原因、
 * 回 false。 */
static inline bool
panvk_video_enc_h265_coded_size(const StdVideoH265SequenceParameterSet *sps,
                                VkExtent2D coded_extent, VkExtent2D granularity,
                                VkExtent2D *out_size, char *why, size_t why_size)
{
   const uint32_t min_cb = 1u << (sps->log2_min_luma_coding_block_size_minus3 + 3u);
   const uint32_t width = sps->pic_width_in_luma_samples;
   const uint32_t height = sps->pic_height_in_luma_samples;
   const bool window = sps->flags.conformance_window_flag != 0u;
   const uint32_t left = window ? sps->conf_win_left_offset : 0u;
   const uint32_t right = window ? sps->conf_win_right_offset : 0u;
   const uint32_t top = window ? sps->conf_win_top_offset : 0u;
   const uint32_t bottom = window ? sps->conf_win_bottom_offset : 0u;
   const uint64_t crop_w = 2ull * right;
   const uint64_t crop_h = 2ull * bottom;
   const uint32_t gw = granularity.width != 0u ? granularity.width : 1u;
   const uint32_t gh = granularity.height != 0u ? granularity.height : 1u;
   const uint64_t limit_w =
      ((uint64_t)coded_extent.width + gw - 1u) / gw * gw;
   const uint64_t limit_h =
      ((uint64_t)coded_extent.height + gh - 1u) / gh * gh;
   char reason[200];

   if (width == 0u || width % min_cb != 0u) {
      snprintf(reason, sizeof(reason),
               "the SPS width is not a non-zero multiple of MinCbSizeY %u "
               "(H.265 7.4.3.2.1)", (unsigned)min_cb);
      panvk_video_enc_rule_why(why, why_size, "pic_width_in_luma_samples", width,
                               reason);
      return false;
   }
   if (height == 0u || height % min_cb != 0u) {
      snprintf(reason, sizeof(reason),
               "the SPS height is not a non-zero multiple of MinCbSizeY %u "
               "(H.265 7.4.3.2.1)", (unsigned)min_cb);
      panvk_video_enc_rule_why(why, why_size, "pic_height_in_luma_samples",
                               height, reason);
      return false;
   }
   if (left != 0u || top != 0u) {
      snprintf(reason, sizeof(reason),
               "the conformance window starts at (%u, %u) while the encoder reads "
               "the input picture from (0, 0); conf_win_top_offset is %u",
               (unsigned)(2u * left), (unsigned)(2u * top), (unsigned)top);
      panvk_video_enc_rule_why(why, why_size, "conf_win_left_offset", left,
                               reason);
      return false;
   }
   if (crop_w >= width || (uint64_t)width - crop_w != coded_extent.width) {
      snprintf(reason, sizeof(reason),
               "the SPS width %u minus 2 x conf_win_right_offset is not the "
               "codedExtent width %u, so the decoded output is not the input "
               "picture", (unsigned)width, (unsigned)coded_extent.width);
      panvk_video_enc_rule_why(why, why_size, "conf_win_right_offset", right,
                               reason);
      return false;
   }
   if (crop_h >= height || (uint64_t)height - crop_h != coded_extent.height) {
      snprintf(reason, sizeof(reason),
               "the SPS height %u minus 2 x conf_win_bottom_offset is not the "
               "codedExtent height %u, so the decoded output is not the input "
               "picture", (unsigned)height, (unsigned)coded_extent.height);
      panvk_video_enc_rule_why(why, why_size, "conf_win_bottom_offset", bottom,
                               reason);
      return false;
   }
   if (width > limit_w || height > limit_h) {
      snprintf(reason, sizeof(reason),
               "the SPS size %ux%u reaches past the codedExtent %ux%u rounded up "
               "to the picture access granularity %ux%u (%ux%u)",
               (unsigned)width, (unsigned)height, (unsigned)coded_extent.width,
               (unsigned)coded_extent.height, (unsigned)gw, (unsigned)gh,
               (unsigned)limit_w, (unsigned)limit_h);
      panvk_video_enc_rule_why(why, why_size,
                               width > limit_w ? "pic_width_in_luma_samples"
                                               : "pic_height_in_luma_samples",
                               width > limit_w ? width : height, reason);
      return false;
   }

   out_size->width = width;
   out_size->height = height;
   return true;
}

/* ---- 质量级别属性 ------------------------------------------------------------ */

/* 填一个 profile 的质量级别属性（第二种编码格式只有一项，即 0 号级别）。写法照
 * RADV 的 radv_GetPhysicalDeviceVideoEncodeQualityLevelPropertiesKHR
 * （radv_video_enc.c）：
 *   · 首选码率控制模式 DEFAULT、层数 0；
 *   · 首选 GOP 60、IDR 周期 60、B 帧 0、固定 QP 26/26/26（VENC_RC_CQP_DEFAULT_QP，
 *     与 DEFAULT 的取值同一个数）、L0 1、L1 0；
 *   · H.264 另报时域层 1 与首选熵编码 CABAC，H.265 另报子层 1；
 *   · preferredRateControlFlags 报 0：本实现不做 HRD 合规（能力 flags 没有
 *     HRD_COMPLIANCE），与 RADV 报 ATTEMPT_HRD_COMPLIANCE 不同。
 * profile 不受理时返回那个错误码、不写任何字段。 */
static inline VkResult
panvk_video_enc_fill_quality_level_properties(
   const VkVideoProfileInfoKHR *profile,
   VkVideoEncodeQualityLevelPropertiesKHR *props)
{
   enum panvk_video_enc_codec codec;
   VkResult result;

   result = panvk_video_enc_profile_check(profile, &codec, NULL);
   if (result != VK_SUCCESS)
      return result;

   props->preferredRateControlMode = VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DEFAULT_KHR;
   props->preferredRateControlLayerCount = 0;

   if (codec == PANVK_VIDEO_ENC_CODEC_H264) {
      VkVideoEncodeH264QualityLevelPropertiesKHR *h264 =
         (VkVideoEncodeH264QualityLevelPropertiesKHR *)
            panvk_video_enc_find_struct(
               props->pNext,
               VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_QUALITY_LEVEL_PROPERTIES_KHR);
      if (h264 != NULL) {
         h264->preferredRateControlFlags = 0;
         h264->preferredGopFrameCount = 60;
         h264->preferredIdrPeriod = 60;
         h264->preferredConsecutiveBFrameCount = 0;
         h264->preferredTemporalLayerCount = 1;
         h264->preferredConstantQp.qpI = VENC_RC_CQP_DEFAULT_QP;
         h264->preferredConstantQp.qpP = VENC_RC_CQP_DEFAULT_QP;
         h264->preferredConstantQp.qpB = VENC_RC_CQP_DEFAULT_QP;
         h264->preferredMaxL0ReferenceCount = 1;
         h264->preferredMaxL1ReferenceCount = 0;
         h264->preferredStdEntropyCodingModeFlag = VK_TRUE;
      }
   } else {
      VkVideoEncodeH265QualityLevelPropertiesKHR *h265 =
         (VkVideoEncodeH265QualityLevelPropertiesKHR *)
            panvk_video_enc_find_struct(
               props->pNext,
               VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_QUALITY_LEVEL_PROPERTIES_KHR);
      if (h265 != NULL) {
         h265->preferredRateControlFlags = 0;
         h265->preferredGopFrameCount = 60;
         h265->preferredIdrPeriod = 60;
         h265->preferredConsecutiveBFrameCount = 0;
         h265->preferredSubLayerCount = 1;
         h265->preferredConstantQp.qpI = VENC_RC_CQP_DEFAULT_QP;
         h265->preferredConstantQp.qpP = VENC_RC_CQP_DEFAULT_QP;
         h265->preferredConstantQp.qpB = VENC_RC_CQP_DEFAULT_QP;
         h265->preferredMaxL0ReferenceCount = 1;
         h265->preferredMaxL1ReferenceCount = 0;
      }
   }

   return VK_SUCCESS;
}

#ifdef __cplusplus
}
#endif

#endif /* PANVK_VIDEO_ENC_RULES_H */
