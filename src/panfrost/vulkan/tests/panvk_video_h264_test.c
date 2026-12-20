/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * H.264 换算的纯函数单测（panvk_video_h264.c 的 panvk_video_h264_translate）。
 *
 * 输入用真实值：
 *   1. 往返：vcodec_h264_vectors_data.h 的六个段（pcm-176x144、pcm-1920x1080、
 *      h264 baseline/main/high/main-b）的每一帧。单测把每帧的 DXVA_PicParams_H264、
 *      DXVA_Qmatrix_H264 与片表逐字段反填成 StdVideo（SPS、PPS、推导后的缩放表、
 *      图像信息、参考信息、片偏移、码流范围），经本函数换回三种 DXVA 结构后逐字节
 *      相同。这不是自设输入：DXVA 结构与码流长度都是探针在寄存器库上出表的真实帧
 *      （VCODEC_H264_VECTORS_DATA_H 文件头写明来源）。
 *      例外字段（只这几项不比）：StatusReportFeedbackNumber（探针按帧递增 1、2、3…，
 *      本函数恒写 1，该值不进寄存器库）；Reserved16Bits（本函数恒写 3）；
 *      Reserved8BitsA、Reserved8BitsB、slice_group_change_rate_minus1 与
 *      SliceGroupMap（本函数恒写 0，输入里的保留字段反填不回来）。
 *   2. 脚本第 2 节的六例片（偏移与范围）；第 3 节的四例 wBitFields（0x7850、0xf850、
 *      0x6c51、0x4812）与 UsedForReferenceFlags 0x1f。
 *   3. 缩放表的四种来源（SPS、PPS、两者、都没有＝平坦 16）。真实参数集取
 *      mesa/tests/vdecprobe/vdecprobe_test.c 里 FRExt1_Panasonic 的八份 PPS 定义
 *      推出的八张表（该文件按 JM 19.0 与 FFmpeg 算出，传送次序，与 DXVA 相同）；
 *      这段的参数集 NAL 不在头文件里，单测原样嵌入它的推导结果（探针已验证过那
 *      771 字节参数集与这些表逐项相等）。
 *   4. 参考 0、1、16 项；长期参考；不存在帧；顶场与底场各作参考；当前图像为顶场、
 *      底场；没有 setup 槽（用会话的临时表面号 maxDpbSlots）。
 *      （拒绝）、STD_VIDEO_H264_CHROMA_FORMAT_IDC_INVALID（拒绝）、
 *      STD_VIDEO_H264_WEIGHTED_BIPRED_IDC_INVALID（两位原值照写）。
 *      VK_VIDEO_CODEC_OPERATION_NONE_KHR 不由本换算读（录制时按格式结构选换算），
 *      由入口层与命令缓冲的单测覆盖。
 *   5. 量化矩阵的写入长度：DXVA_Qmatrix_H264 之后紧跟 256 字节 0xA5 哨兵，真实帧
 *      换算后哨兵不变；StdVideo 的 6 份 8×8 表各填 0x10 + k 时，DXVA 的两份依次为
 *      0x10（Intra Y）与 0x11（Inter Y）。
 *
 * 换算接口没有单独的头文件（换算只在一份源文件里实现），下面的结构与函数声明与
 * 实现里逐字段相同，两处必须同步修改。
 */
// 文档：VID-VKV-DEC

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vulkan/vulkan.h>

#include "rockchip/vcodec/vcodec_h264_vectors_data.h"

#include "vk_video.h"

/* ------------------------------------------------------------------ */
/* 被单测的接口（与 panvk_video_h264.c 的同一份）                       */
/* ------------------------------------------------------------------ */

struct panvk_video_h264_slot {
   int32_t slot_index;
   const StdVideoDecodeH264ReferenceInfo *info;
};

struct panvk_video_h264_input {
   const StdVideoDecodeH264PictureInfo *pic_info;
   const StdVideoH264SequenceParameterSet *sps;
   const StdVideoH264PictureParameterSet *pps;
   const StdVideoH264ScalingLists *scaling;
   uint32_t max_dpb_slots;
   bool has_setup;
   int32_t setup_slot;
   uint32_t ref_count;
   const struct panvk_video_h264_slot *refs;
   uint32_t slice_count;
   const uint32_t *slice_offsets;
   uint32_t stream_bytes;
};

bool
panvk_video_h264_translate(const struct panvk_video_h264_input *in,
                           DXVA_PicParams_H264 *pic, DXVA_Qmatrix_H264 *qm,
                           DXVA_Slice_H264_Short *slices,
                           char *why, size_t why_size);

/* ------------------------------------------------------------------ */
/* 检查与打印                                                           */
/* ------------------------------------------------------------------ */

static int failures;
static int checks;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      checks++;                                                                \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 一帧反填要用的槽数与片数上界（真实段最多 4 片；参考最多 16 项，另留一项用于
 * 越界用例）。 */
#define MAX_REFS 17u
#define DXVA_REF_LIST_SIZE 16u
#define MAX_SLICES 64u

/* 一次反填的存放区：SPS、PPS、缩放表、图像信息、参考与槽表、片偏移。 */
struct rf {
   StdVideoH264SequenceParameterSet sps;
   StdVideoH264PictureParameterSet pps;
   StdVideoH264ScalingLists scaling;
   StdVideoDecodeH264PictureInfo pic;
   StdVideoDecodeH264ReferenceInfo refs[MAX_REFS];
   struct panvk_video_h264_slot slots[MAX_REFS];
   uint32_t offsets[MAX_SLICES];
   uint32_t ref_count;
   uint32_t slice_count;
   uint32_t stream_bytes;
   bool has_setup;
   int32_t setup_slot;
};

/* 比较图像参数，跳过上面列出的例外字段。 */
static void
compare_pic(const DXVA_PicParams_H264 *want, const DXVA_PicParams_H264 *got,
            const char *what)
{
   DXVA_PicParams_H264 a = *want;
   DXVA_PicParams_H264 b = *got;

   a.StatusReportFeedbackNumber = 0;
   b.StatusReportFeedbackNumber = 0;
   a.Reserved16Bits = 0;
   b.Reserved16Bits = 0;
   a.Reserved8BitsA = 0;
   b.Reserved8BitsA = 0;
   a.Reserved8BitsB = 0;
   b.Reserved8BitsB = 0;
   a.slice_group_change_rate_minus1 = 0;
   b.slice_group_change_rate_minus1 = 0;
   memset(a.SliceGroupMap, 0, sizeof(a.SliceGroupMap));
   memset(b.SliceGroupMap, 0, sizeof(b.SliceGroupMap));

   CHECK(memcmp(&a, &b, sizeof(a)) == 0,
         "%s: the picture parameters differ (wBitFields want 0x%04x got 0x%04x, "
         "UsedForReferenceFlags want 0x%08x got 0x%08x)",
         what, (unsigned)want->wBitFields, (unsigned)got->wBitFields,
         (unsigned)want->UsedForReferenceFlags,
         (unsigned)got->UsedForReferenceFlags);
}

static void
compare_qm(const DXVA_Qmatrix_H264 *want, const DXVA_Qmatrix_H264 *got,
           const char *what)
{
   CHECK(memcmp(want, got, sizeof(*want)) == 0,
         "%s: the quantisation matrices differ", what);
}

static void
compare_slices(const DXVA_Slice_H264_Short *want,
               const DXVA_Slice_H264_Short *got, uint32_t count,
               const char *what)
{
   for (uint32_t i = 0; i < count; i++) {
      CHECK(want[i].BSNALunitDataLocation == got[i].BSNALunitDataLocation &&
               want[i].SliceBytesInBuffer == got[i].SliceBytesInBuffer &&
               want[i].wBadSliceChopping == got[i].wBadSliceChopping,
            "%s: slice %u want (location %u size %u chop %u) got (%u %u %u)",
            what, (unsigned)i, (unsigned)want[i].BSNALunitDataLocation,
            (unsigned)want[i].SliceBytesInBuffer,
            (unsigned)want[i].wBadSliceChopping,
            (unsigned)got[i].BSNALunitDataLocation,
            (unsigned)got[i].SliceBytesInBuffer,
            (unsigned)got[i].wBadSliceChopping);
   }
}

/* ------------------------------------------------------------------ */
/* 反填：DXVA → StdVideo                                               */
/* ------------------------------------------------------------------ */

/* 把一帧的 DXVA 结构反填成 StdVideo。反填覆盖本函数读的每个字段；DXVA 结构里没有
 * 对应 StdVideo 来源的项（保留字段、FMO 三项）在这里先核对取 0，否则往返不可能成立。
 *
 * 反填的规则（与 panvk_video_h264_translate 的注释逐项对应）：
 *   - wBitFields 的每一位拆回 SPS、PPS 或图像信息的同名标志；场图像的
 *     MbaffFrameFlag 在 DXVA 里恒 0，SPS 的 mb_adaptive_frame_field_flag 因此取 0；
 *   - level_idc 只能从 MinLumaBipredSize8x8Flag 反推，取 >= 3.1 或 3.0；
 *   - CurrPic 的低 7 位作 setup 槽号，bit7 作图像信息的 bottom_field_flag；
 *   - RefFrameList 的连续非 0xFF 前缀作参考，低 7 位作槽号，bit7 作长期标志；
 *   - UsedForReferenceFlags 的两位为 3 时反填帧参考（两个场标志都不置），为 1/2 时
 *     反填顶场/底场参考；
 *   - NonExistingFrameFlags 的第 i 位作该参考的 is_non_existing；
 *   - 片偏移取 BSNALunitDataLocation，码流范围取最后一片的位置加长度。 */
static bool
rf_from_dxva(struct rf *rf, const DXVA_PicParams_H264 *pic,
             const DXVA_Qmatrix_H264 *qm,
             const DXVA_Slice_H264_Short *slices, uint32_t slice_count,
             uint32_t stream_bytes, const char *what)
{
   uint32_t ref_count = 0;
   uint32_t i;
   const uint16_t wbf = pic->wBitFields;

   memset(rf, 0, sizeof(*rf));

   /* FMO：Vulkan 的 PPS 没有这三个字段，DXVA 一侧必须是 0。 */
   CHECK(pic->num_slice_groups_minus1 == 0u &&
            pic->slice_group_map_type == 0u &&
            pic->slice_group_change_rate_minus1 == 0u,
         "%s: the picture parameters carry FMO state (%u/%u/%u), which the "
         "Vulkan PPS cannot express", what,
         (unsigned)pic->num_slice_groups_minus1,
         (unsigned)pic->slice_group_map_type,
         (unsigned)pic->slice_group_change_rate_minus1);
   for (i = 0; i < sizeof(pic->SliceGroupMap); i++) {
      CHECK(pic->SliceGroupMap[i] == 0u,
            "%s: SliceGroupMap[%u] is %u, want 0", what, (unsigned)i,
            (unsigned)pic->SliceGroupMap[i]);
   }

   /* SPS */
   rf->sps.flags.frame_mbs_only_flag = (wbf >> 12) & 1u;
   rf->sps.flags.mb_adaptive_frame_field_flag =
      ((wbf & 1u) == 0u) ? (uint32_t)((wbf >> 1) & 1u) : 0u;
   rf->sps.flags.separate_colour_plane_flag = (wbf >> 2) & 1u;
   rf->sps.flags.direct_8x8_inference_flag = pic->direct_8x8_inference_flag;
   rf->sps.flags.delta_pic_order_always_zero_flag =
      pic->delta_pic_order_always_zero_flag;
   rf->sps.chroma_format_idc = (StdVideoH264ChromaFormatIdc)((wbf >> 4) & 3u);
   rf->sps.level_idc = ((wbf >> 14) & 1u)
                          ? STD_VIDEO_H264_LEVEL_IDC_3_1
                          : STD_VIDEO_H264_LEVEL_IDC_3_0;
   rf->sps.seq_parameter_set_id = 0u;
   rf->sps.bit_depth_luma_minus8 = pic->bit_depth_luma_minus8;
   rf->sps.bit_depth_chroma_minus8 = pic->bit_depth_chroma_minus8;
   rf->sps.log2_max_frame_num_minus4 = pic->log2_max_frame_num_minus4;
   rf->sps.pic_order_cnt_type = (StdVideoH264PocType)pic->pic_order_cnt_type;
   rf->sps.log2_max_pic_order_cnt_lsb_minus4 =
      pic->log2_max_pic_order_cnt_lsb_minus4;
   rf->sps.max_num_ref_frames = pic->num_ref_frames;
   rf->sps.pic_width_in_mbs_minus1 = pic->wFrameWidthInMbsMinus1;
   /* 反算 map unit 数：wFrameHeightInMbsMinus1 是帧的宏块行数减 1，frame_mbs_only
    * 为 1 时与 map unit 数相等，为 0（场 / MBAFF）时帧的宏块行数是 map unit 数的
    * 两倍（与 vcodec_h264_pps.c 的 map_unit_height 折半同一算式）。 */
   if (rf->sps.flags.frame_mbs_only_flag)
      rf->sps.pic_height_in_map_units_minus1 =
         pic->wFrameHeightInMbsMinus1;
   else
      rf->sps.pic_height_in_map_units_minus1 =
         (uint32_t)((pic->wFrameHeightInMbsMinus1 + 1u) / 2u - 1u);

   /* PPS */
   rf->pps.flags.constrained_intra_pred_flag = (wbf >> 7) & 1u;
   rf->pps.flags.weighted_pred_flag = (wbf >> 8) & 1u;
   rf->pps.flags.transform_8x8_mode_flag = (wbf >> 13) & 1u;
   rf->pps.flags.entropy_coding_mode_flag = pic->entropy_coding_mode_flag;
   rf->pps.flags.bottom_field_pic_order_in_frame_present_flag =
      pic->pic_order_present_flag;
   rf->pps.flags.deblocking_filter_control_present_flag =
      pic->deblocking_filter_control_present_flag;
   rf->pps.flags.redundant_pic_cnt_present_flag =
      pic->redundant_pic_cnt_present_flag;
   rf->pps.seq_parameter_set_id = 0u;
   rf->pps.pic_parameter_set_id = 0u;
   rf->pps.num_ref_idx_l0_default_active_minus1 =
      pic->num_ref_idx_l0_active_minus1;
   rf->pps.num_ref_idx_l1_default_active_minus1 =
      pic->num_ref_idx_l1_active_minus1;
   rf->pps.weighted_bipred_idc =
      (StdVideoH264WeightedBipredIdc)((wbf >> 9) & 3u);
   rf->pps.pic_init_qp_minus26 = pic->pic_init_qp_minus26;
   rf->pps.pic_init_qs_minus26 = pic->pic_init_qs_minus26;
   rf->pps.chroma_qp_index_offset = pic->chroma_qp_index_offset;
   rf->pps.second_chroma_qp_index_offset = pic->second_chroma_qp_index_offset;

   /* 量化矩阵：DXVA 与 StdVideo 都是码流次序，逐元素照抄。4×4 两边都是 6 份；
    * 8×8 DXVA 只有 2 份（Intra Y、Inter Y），抄到 StdVideo 的 [0]、[1]。其余
    * 四份（4:4:4 的色度表）按 vk_video_derive_h264_scaling_list 对缺表的回退
    * 规则填：第 j 份取第 j-2 份，即 Cb、Cr 的 Intra 表同 Intra Y，Inter 表同
    * Inter Y。 */
   memcpy(rf->scaling.ScalingList4x4, qm->bScalingLists4x4,
          sizeof(rf->scaling.ScalingList4x4));
   memcpy(rf->scaling.ScalingList8x8, qm->bScalingLists8x8,
          sizeof(qm->bScalingLists8x8));
   for (i = 2; i < STD_VIDEO_H264_SCALING_LIST_8X8_NUM_LISTS; i++)
      memcpy(rf->scaling.ScalingList8x8[i], rf->scaling.ScalingList8x8[i - 2],
             sizeof(rf->scaling.ScalingList8x8[i]));

   /* 图像信息 */
   rf->pic.flags.field_pic_flag = wbf & 1u;
   rf->pic.flags.is_intra = (wbf >> 15) & 1u;
   rf->pic.flags.IdrPicFlag = 0u; /* DXVA 没有这一位，换算也不读 */
   rf->pic.flags.bottom_field_flag = (pic->CurrPic.AssociatedFlag & 1u);
   rf->pic.flags.is_reference = (wbf >> 6) & 1u;
   rf->pic.flags.complementary_field_pair = 0u;
   rf->pic.seq_parameter_set_id = 0u;
   rf->pic.pic_parameter_set_id = 0u;
   rf->pic.frame_num = pic->frame_num;
   rf->pic.idr_pic_id = 0u;
   rf->pic.PicOrderCnt[0] = pic->CurrFieldOrderCnt[0];
   rf->pic.PicOrderCnt[1] = pic->CurrFieldOrderCnt[1];

   /* 参考：RefFrameList 的连续非 0xFF 前缀。 */
   for (i = 0; i < DXVA_REF_LIST_SIZE; i++) {
      if (pic->RefFrameList[i].bPicEntry == 0xFFu)
         break;
      ref_count++;
   }
   for (i = ref_count; i < DXVA_REF_LIST_SIZE; i++) {
      CHECK(pic->RefFrameList[i].bPicEntry == 0xFFu,
            "%s: RefFrameList[%u] is 0x%02x after the %u-th reference; the "
            "conversion fills references from index 0 without holes",
            what, (unsigned)i,
            (unsigned)pic->RefFrameList[i].bPicEntry, (unsigned)ref_count);
   }
   rf->ref_count = ref_count;

   for (i = 0; i < ref_count; i++) {
      const uint32_t used = (pic->UsedForReferenceFlags >> (2u * i)) & 3u;
      const bool top = (used & 1u) != 0u;
      const bool bottom = (used & 2u) != 0u;

      rf->refs[i].flags.top_field_flag = top;
      rf->refs[i].flags.bottom_field_flag = bottom;
      rf->refs[i].flags.used_for_long_term_reference =
         pic->RefFrameList[i].AssociatedFlag & 1u;
      rf->refs[i].flags.is_non_existing =
         (pic->NonExistingFrameFlags >> i) & 1u;
      rf->refs[i].FrameNum = pic->FrameNumList[i];
      rf->refs[i].PicOrderCnt[0] = pic->FieldOrderCntList[i][0];
      rf->refs[i].PicOrderCnt[1] = pic->FieldOrderCntList[i][1];

      rf->slots[i].slot_index = pic->RefFrameList[i].Index7Bits;
      rf->slots[i].info = &rf->refs[i];
   }

   /* setup 槽与临时表面号：真实帧的 CurrPic 都在 0..maxDpbSlots-1，按 setup 槽反填。 */
   rf->has_setup = true;
   rf->setup_slot = pic->CurrPic.Index7Bits;

   /* 片表 */
   rf->slice_count = slice_count;
   for (i = 0; i < slice_count; i++) {
      rf->offsets[i] = slices[i].BSNALunitDataLocation;
      CHECK(slices[i].wBadSliceChopping == 0u,
            "%s: slice %u has wBadSliceChopping %u", what, (unsigned)i,
            (unsigned)slices[i].wBadSliceChopping);
   }
   rf->stream_bytes = stream_bytes;

   return ref_count <= DXVA_REF_LIST_SIZE;
}

/* 一帧反填后经换算函数换回，再与真实 DXVA 结构逐项核对。 */
static void
roundtrip_frame(const struct rf *rf, const DXVA_PicParams_H264 *want_pic,
                const DXVA_Qmatrix_H264 *want_qm,
                const DXVA_Slice_H264_Short *want_slices,
                uint32_t max_dpb_slots, const char *what)
{
   struct panvk_video_h264_input in;
   DXVA_PicParams_H264 pic;
   DXVA_Qmatrix_H264 qm;
   DXVA_Slice_H264_Short slices[MAX_SLICES];
   char why[160] = "";

   memset(&in, 0, sizeof(in));
   in.pic_info = &rf->pic;
   in.sps = &rf->sps;
   in.pps = &rf->pps;
   in.scaling = &rf->scaling;
   in.max_dpb_slots = max_dpb_slots;
   in.has_setup = rf->has_setup;
   in.setup_slot = rf->setup_slot;
   in.ref_count = rf->ref_count;
   in.refs = rf->slots;
   in.slice_count = rf->slice_count;
   in.slice_offsets = rf->offsets;
   in.stream_bytes = rf->stream_bytes;

   memset(&pic, 0, sizeof(pic));
   memset(&qm, 0, sizeof(qm));
   memset(slices, 0, sizeof(slices));

   if (!panvk_video_h264_translate(&in, &pic, &qm, slices, why, sizeof(why))) {
      CHECK(false, "%s: the conversion refused the frame: %s", what, why);
      return;
   }

   compare_pic(want_pic, &pic, what);
   compare_qm(want_qm, &qm, what);
   compare_slices(want_slices, slices, rf->slice_count, what);
}

/* ------------------------------------------------------------------ */
/* 六个真实段的往返                                                     */
/* ------------------------------------------------------------------ */

struct segment {
   const char *name;
   const uint8_t *pic;
   const uint8_t *qm;
   const uint8_t *slices;
   const uint32_t *stream_bytes;
   const uint16_t *slice_count;
   uint32_t frames;
   uint32_t slices_per_frame;
};

static void
test_vectors(void)
{
   static const struct segment segments[] = {
      { "pcm-176x144",
        &k_dump_pcm_176x144_pic[0][0], &k_dump_pcm_176x144_qm[0][0],
        &k_dump_pcm_176x144_slices[0][0][0],
        k_dump_pcm_176x144_stream_bytes, k_dump_pcm_176x144_slice_count,
        (uint32_t)(sizeof(k_dump_pcm_176x144_stream_bytes) /
                   sizeof(k_dump_pcm_176x144_stream_bytes[0])),
        1u },
      { "pcm-1920x1080",
        &k_dump_pcm_1920x1080_pic[0][0], &k_dump_pcm_1920x1080_qm[0][0],
        &k_dump_pcm_1920x1080_slices[0][0][0],
        k_dump_pcm_1920x1080_stream_bytes,
        k_dump_pcm_1920x1080_slice_count,
        (uint32_t)(sizeof(k_dump_pcm_1920x1080_stream_bytes) /
                   sizeof(k_dump_pcm_1920x1080_stream_bytes[0])),
        1u },
      { "h264-baseline",
        &k_dump_h264_baseline_pic[0][0], &k_dump_h264_baseline_qm[0][0],
        &k_dump_h264_baseline_slices[0][0][0],
        k_dump_h264_baseline_stream_bytes, k_dump_h264_baseline_slice_count,
        (uint32_t)(sizeof(k_dump_h264_baseline_stream_bytes) /
                   sizeof(k_dump_h264_baseline_stream_bytes[0])),
        1u },
      { "h264-main",
        &k_dump_h264_main_pic[0][0], &k_dump_h264_main_qm[0][0],
        &k_dump_h264_main_slices[0][0][0], k_dump_h264_main_stream_bytes,
        k_dump_h264_main_slice_count,
        (uint32_t)(sizeof(k_dump_h264_main_stream_bytes) /
                   sizeof(k_dump_h264_main_stream_bytes[0])),
        1u },
      { "h264-high",
        &k_dump_h264_high_pic[0][0], &k_dump_h264_high_qm[0][0],
        &k_dump_h264_high_slices[0][0][0], k_dump_h264_high_stream_bytes,
        k_dump_h264_high_slice_count,
        (uint32_t)(sizeof(k_dump_h264_high_stream_bytes) /
                   sizeof(k_dump_h264_high_stream_bytes[0])),
        4u },
      { "h264-main-b",
        &k_dump_h264_main_b_pic[0][0], &k_dump_h264_main_b_qm[0][0],
        &k_dump_h264_main_b_slices[0][0][0],
        k_dump_h264_main_b_stream_bytes, k_dump_h264_main_b_slice_count,
        (uint32_t)(sizeof(k_dump_h264_main_b_stream_bytes) /
                   sizeof(k_dump_h264_main_b_stream_bytes[0])),
        1u },
   };

   for (uint32_t s = 0; s < sizeof(segments) / sizeof(segments[0]); s++) {
      const struct segment *seg = &segments[s];

      for (uint32_t f = 0; f < seg->frames; f++) {
         DXVA_PicParams_H264 want_pic;
         DXVA_Qmatrix_H264 want_qm;
         DXVA_Slice_H264_Short want_slices[MAX_SLICES];
         struct rf rf;
         char what[96];
         uint32_t count = seg->slice_count[f];

         snprintf(what, sizeof(what), "%s frame %u", seg->name,
                  (unsigned)f);
         CHECK(count <= MAX_SLICES, "%s: %u slices exceed the test array", what,
               (unsigned)count);

         memcpy(&want_pic,
                seg->pic + (size_t)f * sizeof(DXVA_PicParams_H264),
                sizeof(want_pic));
         memcpy(&want_qm,
                seg->qm + (size_t)f * sizeof(DXVA_Qmatrix_H264),
                sizeof(want_qm));
         for (uint32_t i = 0; i < count && i < MAX_SLICES; i++) {
            memcpy(&want_slices[i],
                   seg->slices +
                      ((size_t)f * seg->slices_per_frame + i) *
                         sizeof(DXVA_Slice_H264_Short),
                   sizeof(DXVA_Slice_H264_Short));
         }

         if (!rf_from_dxva(&rf, &want_pic, &want_qm, want_slices, count,
                           seg->stream_bytes[f], what))
            continue;

         /* 片表必须与真实码流范围自洽：偏移递增、最后一片到范围末尾。 */
         CHECK(rf.stream_bytes ==
                  want_slices[count - 1].BSNALunitDataLocation +
                     want_slices[count - 1].SliceBytesInBuffer,
               "%s: the slice table does not end at stream_bytes %u", what,
               (unsigned)rf.stream_bytes);

         roundtrip_frame(&rf, &want_pic, &want_qm, want_slices, 17u, what);
      }
   }
}

/* ------------------------------------------------------------------ */
/* 合成输入的基础                                                       */
/* ------------------------------------------------------------------ */

/* 平坦 16 的缩放表（与运行时的缺省来源相同）。 */
static void
flat_scaling(StdVideoH264ScalingLists *lists)
{
   memset(lists, 0, sizeof(*lists));
   memset(lists->ScalingList4x4, 16, sizeof(lists->ScalingList4x4));
   memset(lists->ScalingList8x8, 16, sizeof(lists->ScalingList8x8));
}

/* 一个可解的最小帧：176×144 的 progressive 帧、CAVLC、8 位 4:2:0、无参考、
 * 一片从 0 起、范围 16 字节。各用例在此基础上改一处。 */
struct base {
   StdVideoH264SequenceParameterSet sps;
   StdVideoH264PictureParameterSet pps;
   StdVideoH264ScalingLists scaling;
   StdVideoDecodeH264PictureInfo pic;
   StdVideoDecodeH264ReferenceInfo refs[MAX_REFS];
   struct panvk_video_h264_slot slots[MAX_REFS];
   uint32_t offsets[4];
   char why[160];
};

static void
base_init(struct base *b)
{
   memset(b, 0, sizeof(*b));

   b->sps.flags.frame_mbs_only_flag = 1u;
   b->sps.flags.direct_8x8_inference_flag = 1u;
   b->sps.chroma_format_idc = STD_VIDEO_H264_CHROMA_FORMAT_IDC_420;
   b->sps.level_idc = STD_VIDEO_H264_LEVEL_IDC_4_0;
   b->sps.log2_max_frame_num_minus4 = 4u;
   b->sps.pic_order_cnt_type = STD_VIDEO_H264_POC_TYPE_2;
   b->sps.max_num_ref_frames = 1u;
   b->sps.pic_width_in_mbs_minus1 = 10u;  /* 176 */
   b->sps.pic_height_in_map_units_minus1 = 8u; /* 144 */
   b->sps.seq_parameter_set_id = 0u;

   b->pps.flags.entropy_coding_mode_flag = 0u;
   b->pps.weighted_bipred_idc = STD_VIDEO_H264_WEIGHTED_BIPRED_IDC_DEFAULT;
   b->pps.seq_parameter_set_id = 0u;
   b->pps.pic_parameter_set_id = 0u;

   b->pic.seq_parameter_set_id = 0u;
   b->pic.pic_parameter_set_id = 0u;
   b->pic.frame_num = 0u;
   b->pic.flags.is_reference = 1u;
   b->pic.flags.is_intra = 1u;

   flat_scaling(&b->scaling);
   b->offsets[0] = 0u;
}

static bool
run_base(struct base *b, uint32_t ref_count, bool has_setup, int32_t setup_slot,
         uint32_t slice_count, uint32_t stream_bytes, DXVA_PicParams_H264 *pic,
         DXVA_Qmatrix_H264 *qm, DXVA_Slice_H264_Short *slices)
{
   struct panvk_video_h264_input in;

   memset(pic, 0, sizeof(*pic));
   memset(qm, 0, sizeof(*qm));
   memset(slices, 0, sizeof(DXVA_Slice_H264_Short) * (size_t)slice_count);
   b->why[0] = '\0';

   for (uint32_t i = 0; i < ref_count; i++) {
      b->slots[i].slot_index = (int32_t)i;
      b->slots[i].info = &b->refs[i];
   }

   memset(&in, 0, sizeof(in));
   in.pic_info = &b->pic;
   in.sps = &b->sps;
   in.pps = &b->pps;
   in.scaling = &b->scaling;
   in.max_dpb_slots = 17u;
   in.has_setup = has_setup;
   in.setup_slot = setup_slot;
   in.ref_count = ref_count;
   in.refs = b->slots;
   in.slice_count = slice_count;
   in.slice_offsets = b->offsets;
   in.stream_bytes = stream_bytes;

   return panvk_video_h264_translate(&in, pic, qm, slices, b->why,
                                     sizeof(b->why));
}

/* ------------------------------------------------------------------ */
/* 帧高度：wFrameHeightInMbsMinus1 是帧的宏块行数减 1                   */
/* ------------------------------------------------------------------ */

static void
test_frame_height(void)
{
   struct base b;
   DXVA_PicParams_H264 pic;
   DXVA_Qmatrix_H264 qm;
   DXVA_Slice_H264_Short slices[1];
   uint32_t frame_mb_rows;
   uint32_t map_units;

   /* 帧序列（frame_mbs_only_flag 为 1）：字段等于 map unit 数减 1。 */
   base_init(&b);
   b.sps.flags.frame_mbs_only_flag = 1u;
   b.sps.pic_height_in_map_units_minus1 = 8u; /* 9 个 map unit，144 行 */
   CHECK(run_base(&b, 0u, true, 0, 1u, 16u, &pic, &qm, slices),
         "frame-only height refused: %s", b.why);
   CHECK(pic.wFrameHeightInMbsMinus1 == 8u,
         "frame-only height: wFrameHeightInMbsMinus1 %u, want 8",
         (unsigned)pic.wFrameHeightInMbsMinus1);

   /* 场图像 / MBAFF（frame_mbs_only_flag 为 0）：18 个 map unit 的帧是 36 个宏块行，
    * DXVA 字段是 35（2 * 18 - 1）。本用例同时按寄存器库的折半口径核一遍：
    * vcodec_h264_pps.c 的 map_unit_height 把该字段按 2 - frame_mbs_only_flag 折半
    * 回 PicHeightInMapUnits，(35 + 1) / (2 - 0) = 18。 */
   base_init(&b);
   b.sps.flags.frame_mbs_only_flag = 0u;
   b.sps.pic_height_in_map_units_minus1 = 17u; /* 18 个 map unit */
   b.pic.flags.field_pic_flag = 1u;
   CHECK(run_base(&b, 0u, true, 0, 1u, 16u, &pic, &qm, slices),
         "field height refused: %s", b.why);
   CHECK(pic.wFrameHeightInMbsMinus1 == 35u,
         "field height: wFrameHeightInMbsMinus1 %u, want 2 * 18 - 1 = 35",
         (unsigned)pic.wFrameHeightInMbsMinus1);
   frame_mb_rows = (uint32_t)pic.wFrameHeightInMbsMinus1 + 1u;
   map_units = frame_mb_rows /
               (2u - (uint32_t)pic.frame_mbs_only_flag);
   CHECK(map_units == 18u,
         "field height: the register library reads %u map units from %u frame "
         "macroblock rows, want 18", (unsigned)map_units,
         (unsigned)frame_mb_rows);
}

/* ------------------------------------------------------------------ */
/* 位域：脚本第 3 节的四例                                              */
/* ------------------------------------------------------------------ */

static void
test_bitfields(void)
{
   struct base b;
   DXVA_PicParams_H264 pic;
   DXVA_Qmatrix_H264 qm;
   DXVA_Slice_H264_Short slices[1];

   /* progressive P：0x7850（chroma 4:2:0、RefPic、transform_8x8、MinLuma、MbsConsec） */
   base_init(&b);
   b.sps.flags.frame_mbs_only_flag = 1u;
   b.sps.level_idc = STD_VIDEO_H264_LEVEL_IDC_4_0;
   b.pps.flags.transform_8x8_mode_flag = 1u;
   b.pic.flags.is_intra = 0u;
   b.pic.frame_num = 0u;
   CHECK(run_base(&b, 0u, true, 0, 1u, 16u, &pic, &qm, slices),
         "progressive P refused: %s", b.why);
   CHECK(pic.wBitFields == 0x7850u, "progressive P: wBitFields 0x%04x, want "
         "0x7850", (unsigned)pic.wBitFields);

   /* progressive IDR：0xf850，只把 IntraPicFlag 置位 */
   base_init(&b);
   b.sps.flags.frame_mbs_only_flag = 1u;
   b.sps.level_idc = STD_VIDEO_H264_LEVEL_IDC_4_0;
   b.pps.flags.transform_8x8_mode_flag = 1u;
   b.pic.flags.is_intra = 1u;
   CHECK(run_base(&b, 0u, true, 0, 1u, 16u, &pic, &qm, slices),
         "progressive IDR refused: %s", b.why);
   CHECK(pic.wBitFields == 0xf850u, "progressive IDR: wBitFields 0x%04x, want "
         "0xf850", (unsigned)pic.wBitFields);

   /* 场图像：0x6c51（field_pic、chroma 4:2:0、RefPic、weighted_bipred_idc 2、
    * transform_8x8、MinLuma、MbsConsec）。场图像要求 frame_mbs_only_flag 为 0
    * （同一函数写 sps->frame_mbs_only_flag）。 */
   base_init(&b);
   b.sps.flags.frame_mbs_only_flag = 0u;
   b.sps.level_idc = STD_VIDEO_H264_LEVEL_IDC_4_0;
   b.pps.flags.transform_8x8_mode_flag = 1u;
   b.pps.weighted_bipred_idc = STD_VIDEO_H264_WEIGHTED_BIPRED_IDC_IMPLICIT;
   b.pic.flags.field_pic_flag = 1u;
   b.pic.flags.bottom_field_flag = 0u;
   b.pic.flags.is_intra = 0u;
   CHECK(run_base(&b, 0u, true, 0, 1u, 16u, &pic, &qm, slices),
         "field picture refused: %s", b.why);
   CHECK(pic.wBitFields == 0x6c51u, "field picture: wBitFields 0x%04x, want "
         "0x6c51", (unsigned)pic.wBitFields);
   CHECK(pic.CurrPic.AssociatedFlag == 0u,
         "top field: CurrPic.AssociatedFlag %u, want 0",
         (unsigned)pic.CurrPic.AssociatedFlag);
   CHECK(pic.CurrFieldOrderCnt[0] == 0 && pic.CurrFieldOrderCnt[1] == 0,
         "top field: CurrFieldOrderCnt [%d,%d]", (int)pic.CurrFieldOrderCnt[0],
         (int)pic.CurrFieldOrderCnt[1]);

   /* MBAFF 非参考帧：0x4812（MbaffFrameFlag、chroma 4:2:0、MbsConsec、MinLuma）。
    * MBAFF 同样要求 frame_mbs_only_flag 为 0。 */
   base_init(&b);
   b.sps.flags.frame_mbs_only_flag = 0u;
   b.sps.flags.mb_adaptive_frame_field_flag = 1u;
   b.sps.level_idc = STD_VIDEO_H264_LEVEL_IDC_4_0;
   b.pic.flags.is_reference = 0u;
   b.pic.flags.is_intra = 0u;
   CHECK(run_base(&b, 0u, true, 0, 1u, 16u, &pic, &qm, slices),
         "MBAFF non-reference refused: %s", b.why);
   CHECK(pic.wBitFields == 0x4812u, "MBAFF non-reference: wBitFields 0x%04x, "
         "want 0x4812", (unsigned)pic.wBitFields);

   /* 位域之外：当前图像为底场时 AssociatedFlag 置位，底场 POC 取 [1]，[0] 为 0。 */
   base_init(&b);
   b.pic.flags.field_pic_flag = 1u;
   b.pic.flags.bottom_field_flag = 1u;
   b.pic.PicOrderCnt[0] = 7;
   b.pic.PicOrderCnt[1] = 9;
   CHECK(run_base(&b, 0u, true, 0, 1u, 16u, &pic, &qm, slices),
         "bottom field refused: %s", b.why);
   CHECK(pic.CurrPic.AssociatedFlag == 1u,
         "bottom field: CurrPic.AssociatedFlag %u, want 1",
         (unsigned)pic.CurrPic.AssociatedFlag);
   CHECK(pic.CurrFieldOrderCnt[0] == 0 && pic.CurrFieldOrderCnt[1] == 9,
         "bottom field: CurrFieldOrderCnt [%d,%d], want [0,9]",
         (int)pic.CurrFieldOrderCnt[0], (int)pic.CurrFieldOrderCnt[1]);

   /* 顶场：CurrPic 的表面号与底场相同，AssociatedFlag 为 0，POC 只取 [0]。 */
   base_init(&b);
   b.pic.flags.field_pic_flag = 1u;
   b.pic.flags.bottom_field_flag = 0u;
   b.pic.PicOrderCnt[0] = 7;
   b.pic.PicOrderCnt[1] = 9;
   CHECK(run_base(&b, 0u, true, 2, 1u, 16u, &pic, &qm, slices),
         "top field refused: %s", b.why);
   CHECK(pic.CurrPic.Index7Bits == 2u && pic.CurrPic.AssociatedFlag == 0u,
         "top field: CurrPic is 0x%02x, want index 2 flag 0",
         (unsigned)pic.CurrPic.bPicEntry);
   CHECK(pic.CurrFieldOrderCnt[0] == 7 && pic.CurrFieldOrderCnt[1] == 0,
         "top field: CurrFieldOrderCnt [%d,%d], want [7,0]",
         (int)pic.CurrFieldOrderCnt[0], (int)pic.CurrFieldOrderCnt[1]);
}

/* ------------------------------------------------------------------ */
/* 参考表：0、1、16 项，长期、不存在、顶场与底场                        */
/* ------------------------------------------------------------------ */

static void
test_references(void)
{
   struct base b;
   DXVA_PicParams_H264 pic;
   DXVA_Qmatrix_H264 qm;
   DXVA_Slice_H264_Short slices[1];

   /* 0 项：RefFrameList 全 0xFF，UsedForReferenceFlags 0。 */
   base_init(&b);
   CHECK(run_base(&b, 0u, true, 0, 1u, 16u, &pic, &qm, slices),
         "zero references refused: %s", b.why);
   for (uint32_t i = 0; i < 16u; i++)
      CHECK(pic.RefFrameList[i].bPicEntry == 0xFFu,
            "zero references: RefFrameList[%u] is 0x%02x", (unsigned)i,
            (unsigned)pic.RefFrameList[i].bPicEntry);
   CHECK(pic.UsedForReferenceFlags == 0u, "zero references: flags 0x%08x",
         (unsigned)pic.UsedForReferenceFlags);

   /* 1 项：帧参考、两个场都参与参考（UsedForReferenceFlags 的两位都置）。 */
   base_init(&b);
   b.refs[0].FrameNum = 3u;
   b.refs[0].PicOrderCnt[0] = 4;
   b.refs[0].PicOrderCnt[1] = 6;
   CHECK(run_base(&b, 1u, true, 1, 1u, 16u, &pic, &qm, slices),
         "one reference refused: %s", b.why);
   CHECK(pic.RefFrameList[0].bPicEntry == 0x00u && pic.RefFrameList[0].Index7Bits == 0u,
         "one reference: RefFrameList[0] is 0x%02x",
         (unsigned)pic.RefFrameList[0].bPicEntry);
   CHECK(pic.UsedForReferenceFlags == 0x3u,
         "one frame reference: flags 0x%08x, want 0x00000003",
         (unsigned)pic.UsedForReferenceFlags);
   CHECK(pic.FrameNumList[0] == 3u && pic.FieldOrderCntList[0][0] == 4 &&
            pic.FieldOrderCntList[0][1] == 6,
         "one reference: frame_num %u poc [%d,%d], want 3 [4,6]",
         (unsigned)pic.FrameNumList[0], (int)pic.FieldOrderCntList[0][0],
         (int)pic.FieldOrderCntList[0][1]);

   /* 16 项：槽 0～15，各为帧参考。 */
   base_init(&b);
   for (uint32_t i = 0; i < 16u; i++) {
      b.refs[i].FrameNum = (uint16_t)i;
      b.refs[i].PicOrderCnt[0] = (int32_t)i;
      b.refs[i].PicOrderCnt[1] = (int32_t)i;
   }
   CHECK(run_base(&b, 16u, true, 16, 1u, 16u, &pic, &qm, slices),
         "sixteen references refused: %s", b.why);
   CHECK(pic.UsedForReferenceFlags == 0xFFFFFFFFu,
         "sixteen frame references: flags 0x%08x",
         (unsigned)pic.UsedForReferenceFlags);
   CHECK(pic.RefFrameList[15].Index7Bits == 15u &&
            pic.FrameNumList[15] == 15u,
         "sixteen references: RefFrameList[15] 0x%02x FrameNumList[15] %u",
         (unsigned)pic.RefFrameList[15].bPicEntry,
         (unsigned)pic.FrameNumList[15]);

   /* 长期参考：bPicEntry 的 bit7。 */
   base_init(&b);
   b.refs[0].FrameNum = 5u;
   b.refs[0].flags.used_for_long_term_reference = 1u;
   CHECK(run_base(&b, 1u, true, 1, 1u, 16u, &pic, &qm, slices),
         "long-term reference refused: %s", b.why);
   CHECK(pic.RefFrameList[0].bPicEntry == 0x80u,
         "long-term reference: RefFrameList[0] is 0x%02x, want 0x80",
         (unsigned)pic.RefFrameList[0].bPicEntry);
   CHECK(pic.FrameNumList[0] == 5u, "long-term reference: FrameNumList[0] %u",
         (unsigned)pic.FrameNumList[0]);

   /* 不存在帧：NonExistingFrameFlags 的第 0 位。 */
   base_init(&b);
   b.refs[0].flags.is_non_existing = 1u;
   CHECK(run_base(&b, 1u, true, 1, 1u, 16u, &pic, &qm, slices),
         "non-existing reference refused: %s", b.why);
   CHECK(pic.NonExistingFrameFlags == 0x1u,
         "non-existing reference: NonExistingFrameFlags 0x%04x, want 0x0001",
         (unsigned)pic.NonExistingFrameFlags);

   /* 顶场作参考：只置顶场一位，FieldOrderCntList 只用 [0]。 */
   base_init(&b);
   b.refs[0].flags.top_field_flag = 1u;
   b.refs[0].PicOrderCnt[0] = 8;
   b.refs[0].PicOrderCnt[1] = 11;
   CHECK(run_base(&b, 1u, true, 1, 1u, 16u, &pic, &qm, slices),
         "top field reference refused: %s", b.why);
   CHECK(pic.UsedForReferenceFlags == 0x1u,
         "top field reference: flags 0x%08x, want 0x00000001",
         (unsigned)pic.UsedForReferenceFlags);
   CHECK(pic.FieldOrderCntList[0][0] == 8 && pic.FieldOrderCntList[0][1] == 0,
         "top field reference: poc [%d,%d], want [8,0]",
         (int)pic.FieldOrderCntList[0][0], (int)pic.FieldOrderCntList[0][1]);

   /* 底场作参考：只置底场一位。 */
   base_init(&b);
   b.refs[0].flags.bottom_field_flag = 1u;
   b.refs[0].PicOrderCnt[0] = 8;
   b.refs[0].PicOrderCnt[1] = 11;
   CHECK(run_base(&b, 1u, true, 1, 1u, 16u, &pic, &qm, slices),
         "bottom field reference refused: %s", b.why);
   CHECK(pic.UsedForReferenceFlags == 0x2u,
         "bottom field reference: flags 0x%08x, want 0x00000002",
         (unsigned)pic.UsedForReferenceFlags);
   CHECK(pic.FieldOrderCntList[0][0] == 0 && pic.FieldOrderCntList[0][1] == 11,
         "bottom field reference: poc [%d,%d], want [0,11]",
         (int)pic.FieldOrderCntList[0][0], (int)pic.FieldOrderCntList[0][1]);

   /* 交错行布局下两场都在同一子区域：一个槽的两场标志都置，与帧参考同效。 */
   base_init(&b);
   b.refs[0].flags.top_field_flag = 1u;
   b.refs[0].flags.bottom_field_flag = 1u;
   b.refs[0].PicOrderCnt[0] = 4;
   b.refs[0].PicOrderCnt[1] = 6;
   CHECK(run_base(&b, 1u, true, 1, 1u, 16u, &pic, &qm, slices),
         "two-field reference refused: %s", b.why);
   CHECK(pic.UsedForReferenceFlags == 0x3u,
         "two-field reference: flags 0x%08x, want 0x00000003",
         (unsigned)pic.UsedForReferenceFlags);
   CHECK(pic.FieldOrderCntList[0][0] == 4 && pic.FieldOrderCntList[0][1] == 6,
         "two-field reference: poc [%d,%d], want [4,6]",
         (int)pic.FieldOrderCntList[0][0], (int)pic.FieldOrderCntList[0][1]);

   /* 脚本第 3 节的 UsedForReferenceFlags 0x1f：两个帧参考加一个顶场参考。 */
   base_init(&b);
   b.refs[0].PicOrderCnt[0] = 1;
   b.refs[1].FrameNum = 1u;
   b.refs[1].PicOrderCnt[0] = 2;
   b.refs[2].flags.top_field_flag = 1u;
   b.refs[2].PicOrderCnt[0] = 3;
   b.refs[2].PicOrderCnt[1] = 4;
   CHECK(run_base(&b, 3u, true, 3, 1u, 16u, &pic, &qm, slices),
         "UsedForReferenceFlags 0x1f refused: %s", b.why);
   CHECK(pic.UsedForReferenceFlags == 0x1Fu,
         "2 frames + 1 top field: flags 0x%08x, want 0x0000001f",
         (unsigned)pic.UsedForReferenceFlags);

   /* 没有 setup 槽：表面号用会话的临时号 maxDpbSlots（17），底场标志为 0。 */
   base_init(&b);
   CHECK(run_base(&b, 0u, false, 0, 1u, 16u, &pic, &qm, slices),
         "no setup slot refused: %s", b.why);
   CHECK(pic.CurrPic.Index7Bits == 17u && pic.CurrPic.AssociatedFlag == 0u,
         "no setup slot: CurrPic is 0x%02x, want index 17 flag 0",
         (unsigned)pic.CurrPic.bPicEntry);

   /* 第二场与第一场同 setup 槽：CurrPic 表面号相同，底场标志只随本场。 */
   base_init(&b);
   b.pic.flags.field_pic_flag = 1u;
   b.pic.flags.bottom_field_flag = 1u;
   CHECK(run_base(&b, 0u, true, 4, 1u, 16u, &pic, &qm, slices),
         "second field refused: %s", b.why);
   CHECK(pic.CurrPic.Index7Bits == 4u && pic.CurrPic.AssociatedFlag == 1u,
         "second field: CurrPic is 0x%02x, want index 4 flag 1",
         (unsigned)pic.CurrPic.bPicEntry);
}

/* ------------------------------------------------------------------ */
/* 片表：脚本第 2 节的六例                                              */
/* ------------------------------------------------------------------ */

static void
test_slices(void)
{
   struct base b;
   DXVA_PicParams_H264 pic;
   DXVA_Qmatrix_H264 qm;
   DXVA_Slice_H264_Short slices[4];

   base_init(&b);

   /* [0] 4096 -> 4096 */
   b.offsets[0] = 0u;
   CHECK(run_base(&b, 0u, true, 0, 1u, 4096u, &pic, &qm, slices),
         "single slice refused: %s", b.why);
   CHECK(slices[0].BSNALunitDataLocation == 0u &&
            slices[0].SliceBytesInBuffer == 4096u &&
            slices[0].wBadSliceChopping == 0u,
         "single slice: (location %u size %u chop %u), want (0 4096 0)",
         (unsigned)slices[0].BSNALunitDataLocation,
         (unsigned)slices[0].SliceBytesInBuffer,
         (unsigned)slices[0].wBadSliceChopping);

   /* [0, 1000, 2500] 4096 -> [1000, 1500, 1596] */
   b.offsets[0] = 0u;
   b.offsets[1] = 1000u;
   b.offsets[2] = 2500u;
   CHECK(run_base(&b, 0u, true, 0, 3u, 4096u, &pic, &qm, slices),
         "three slices refused: %s", b.why);
   CHECK(slices[0].SliceBytesInBuffer == 1000u &&
            slices[1].SliceBytesInBuffer == 1500u &&
            slices[2].SliceBytesInBuffer == 1596u &&
            slices[0].BSNALunitDataLocation == 0u &&
            slices[1].BSNALunitDataLocation == 1000u &&
            slices[2].BSNALunitDataLocation == 2500u,
         "three slices: sizes %u/%u/%u, want 1000/1500/1596",
         (unsigned)slices[0].SliceBytesInBuffer,
         (unsigned)slices[1].SliceBytesInBuffer,
         (unsigned)slices[2].SliceBytesInBuffer);

   /* [16, 1000] 4000 -> [984, 3000] */
   b.offsets[0] = 16u;
   b.offsets[1] = 1000u;
   CHECK(run_base(&b, 0u, true, 0, 2u, 4000u, &pic, &qm, slices),
         "two slices refused: %s", b.why);
   CHECK(slices[0].SliceBytesInBuffer == 984u &&
            slices[1].SliceBytesInBuffer == 3000u,
         "two slices: sizes %u/%u, want 984/3000",
         (unsigned)slices[0].SliceBytesInBuffer,
         (unsigned)slices[1].SliceBytesInBuffer);

   /* [0, 0] 100 -> 拒绝（偏移不递增） */
   b.offsets[0] = 0u;
   b.offsets[1] = 0u;
   CHECK(!run_base(&b, 0u, true, 0, 2u, 100u, &pic, &qm, slices),
         "duplicate slice offsets were accepted");
   CHECK(strstr(b.why, "not after the previous start") != NULL,
         "duplicate slice offsets: reason is \"%s\"", b.why);

   /* [100, 50] 200 -> 拒绝（偏移递减） */
   b.offsets[0] = 100u;
   b.offsets[1] = 50u;
   CHECK(!run_base(&b, 0u, true, 0, 2u, 200u, &pic, &qm, slices),
         "decreasing slice offsets were accepted");
   CHECK(strstr(b.why, "not after the previous start") != NULL,
         "decreasing slice offsets: reason is \"%s\"", b.why);

   /* [4096] 4096 -> 拒绝（起点等于范围，最后一片长度 0） */
   b.offsets[0] = 4096u;
   CHECK(!run_base(&b, 0u, true, 0, 1u, 4096u, &pic, &qm, slices),
         "a slice starting at the range end was accepted");
   CHECK(strstr(b.why, "at or past the bitstream range") != NULL,
         "slice at range end: reason is \"%s\"", b.why);

   /* 片数为 0 与范围为 0 各一条原因。 */
   CHECK(!run_base(&b, 0u, true, 0, 0u, 4096u, &pic, &qm, slices),
         "a frame without slices was accepted");
   CHECK(strstr(b.why, "sliceCount") != NULL,
         "no slices: reason is \"%s\"", b.why);
   b.offsets[0] = 0u;
   CHECK(!run_base(&b, 0u, true, 0, 1u, 0u, &pic, &qm, slices),
         "a zero-length bitstream range was accepted");
   CHECK(strstr(b.why, "srcBufferRange") != NULL,
         "zero range: reason is \"%s\"", b.why);
}

/* ------------------------------------------------------------------ */
/* 缩放表：四种来源与 FRExt1_Panasonic 的真实参数集                     */
/* ------------------------------------------------------------------ */

/* 八个 PPS 定义的八张表，传送次序（DXVA 与探针的次序）。取自
 * mesa/tests/vdecprobe/vdecprobe_test.c 的 k_frext1_4x4 / k_frext1_8x8（那里的注释
 * 写明由 ref_tables.py 按 JM 19.0 与 FFmpeg 从 FRExt1_Panasonic.avc 的 771 字节
 * 参数集算出，勿手工修改）。 */
static const uint8_t k_frext1_4x4[8][6][16] = {
  {
    { 6, 12, 12, 19, 19, 19, 26, 26, 26, 26, 31, 31, 31, 35, 35, 39 },
    { 6, 13, 12, 19, 18, 19, 27, 26, 27, 28, 33, 31, 32, 35, 36, 39 },
    { 6, 12, 12, 19, 20, 19, 26, 26, 26, 26, 31, 32, 31, 35, 35, 40 },
    { 9, 13, 13, 18, 18, 18, 21, 21, 21, 21, 24, 24, 24, 27, 27, 30 },
    { 9, 14, 13, 17, 18, 19, 24, 23, 22, 21, 24, 25, 26, 28, 27, 30 },
    { 9, 13, 13, 18, 19, 18, 21, 21, 21, 21, 24, 25, 24, 27, 27, 31 },
  },
  {
    { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 },
    { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 },
    { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 },
    { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 },
    { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 },
    { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 },
  },
  {
    { 6, 12, 12, 19, 19, 19, 26, 26, 26, 26, 31, 31, 31, 35, 35, 39 },
    { 6, 12, 12, 19, 19, 19, 26, 26, 26, 26, 31, 31, 31, 35, 35, 39 },
    { 6, 12, 12, 19, 19, 19, 26, 26, 26, 26, 31, 31, 31, 35, 35, 39 },
    { 9, 13, 13, 18, 18, 18, 21, 21, 21, 21, 24, 24, 24, 27, 27, 30 },
    { 9, 13, 13, 18, 18, 18, 21, 21, 21, 21, 24, 24, 24, 27, 27, 30 },
    { 9, 13, 13, 18, 18, 18, 21, 21, 21, 21, 24, 24, 24, 27, 27, 30 },
  },
  {
    { 6, 13, 13, 20, 20, 20, 28, 28, 28, 28, 32, 32, 32, 37, 37, 42 },
    { 6, 13, 13, 20, 20, 20, 28, 28, 28, 28, 32, 32, 32, 37, 37, 42 },
    { 6, 13, 13, 20, 20, 20, 28, 28, 28, 28, 32, 32, 32, 37, 37, 42 },
    { 10, 14, 14, 20, 20, 20, 24, 24, 24, 24, 27, 27, 27, 30, 30, 34 },
    { 10, 14, 14, 20, 20, 20, 24, 24, 24, 24, 27, 27, 27, 30, 30, 34 },
    { 10, 14, 14, 20, 20, 20, 24, 24, 24, 24, 27, 27, 27, 30, 30, 34 },
  },
  {
    { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 },
    { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 },
    { 1, 255, 1, 255, 1, 255, 1, 255, 1, 255, 1, 255, 1, 255, 1, 255 },
    { 255, 1, 255, 1, 255, 1, 255, 1, 255, 1, 255, 1, 255, 1, 255, 1 },
    { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 },
    { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 },
  },
  {
    { 136, 8, 136, 8, 136, 8, 136, 8, 136, 8, 136, 8, 136, 8, 136, 8 },
    { 135, 6, 133, 4, 131, 2, 129, 129, 129, 129, 129, 129, 129, 129, 129, 129 },
    { 136, 7, 135, 6, 134, 5, 133, 4, 132, 3, 131, 2, 130, 1, 129, 1 },
    { 136, 7, 135, 6, 134, 5, 133, 4, 132, 3, 131, 2, 130, 1, 129, 1 },
    { 136, 8, 136, 8, 136, 8, 136, 8, 136, 8, 136, 8, 136, 8, 136, 8 },
    { 135, 6, 133, 4, 131, 2, 129, 129, 129, 129, 129, 129, 129, 129, 129, 129 },
  },
  {
    { 6, 12, 12, 19, 19, 19, 26, 26, 26, 26, 31, 31, 31, 35, 35, 39 },
    { 6, 12, 12, 19, 19, 19, 26, 26, 26, 26, 31, 31, 31, 35, 35, 39 },
    { 6, 12, 12, 19, 20, 19, 26, 26, 26, 26, 31, 32, 31, 35, 35, 40 },
    { 10, 14, 14, 20, 20, 20, 24, 24, 24, 24, 27, 27, 27, 30, 30, 34 },
    { 9, 14, 13, 17, 18, 19, 24, 23, 22, 21, 24, 25, 26, 28, 27, 30 },
    { 9, 14, 13, 17, 18, 19, 24, 23, 22, 21, 24, 25, 26, 28, 27, 30 },
  },
  {
    { 6, 12, 12, 19, 19, 19, 26, 26, 26, 26, 31, 31, 31, 35, 35, 39 },
    { 6, 12, 12, 19, 19, 19, 26, 26, 26, 26, 31, 31, 31, 35, 35, 39 },
    { 6, 12, 12, 19, 19, 19, 26, 26, 26, 26, 31, 31, 31, 35, 35, 39 },
    { 10, 14, 14, 20, 20, 20, 24, 24, 24, 24, 27, 27, 27, 30, 30, 34 },
    { 10, 14, 14, 20, 20, 20, 24, 24, 24, 24, 27, 27, 27, 30, 30, 34 },
    { 10, 14, 14, 20, 20, 20, 24, 24, 24, 24, 27, 27, 27, 30, 30, 34 },
  },
};
static const uint8_t k_frext1_8x8[8][2][64] = {
  {
    {
      6, 10, 10, 13, 12, 13, 16, 16, 16, 16, 19, 19,
      19, 19, 19, 24, 24, 24, 24, 24, 24, 26, 26, 26,
      26, 26, 26, 26, 28, 28, 28, 28, 28, 28, 28, 28,
      31, 31, 31, 31, 31, 31, 31, 33, 33, 33, 33, 33,
      33, 35, 35, 35, 35, 35, 37, 37, 37, 37, 39, 39,
      39, 42, 42, 44,
    },
    {
      9, 12, 12, 14, 13, 14, 16, 16, 16, 16, 18, 18,
      18, 18, 18, 19, 19, 19, 19, 19, 19, 21, 21, 21,
      21, 21, 21, 21, 22, 22, 22, 22, 22, 22, 22, 22,
      24, 24, 24, 24, 24, 24, 24, 25, 25, 25, 25, 25,
      25, 27, 27, 27, 27, 27, 28, 28, 28, 28, 30, 30,
      30, 31, 31, 33,
    },
  },
  {
    {
      1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
      1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
      1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
      1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
      1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
      1, 1, 1, 1,
    },
    {
      1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
      1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
      1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
      1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
      1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
      1, 1, 1, 1,
    },
  },
  {
    {
      6, 10, 10, 13, 12, 13, 16, 16, 16, 16, 19, 19,
      19, 19, 19, 24, 24, 24, 24, 24, 24, 26, 26, 26,
      26, 26, 26, 26, 28, 28, 28, 28, 28, 28, 28, 28,
      31, 31, 31, 31, 31, 31, 31, 33, 33, 33, 33, 33,
      33, 35, 35, 35, 35, 35, 37, 37, 37, 37, 39, 39,
      39, 42, 42, 44,
    },
    {
      9, 12, 12, 14, 13, 14, 16, 16, 16, 16, 18, 18,
      18, 18, 18, 19, 19, 19, 19, 19, 19, 21, 21, 21,
      21, 21, 21, 21, 22, 22, 22, 22, 22, 22, 22, 22,
      24, 24, 24, 24, 24, 24, 24, 25, 25, 25, 25, 25,
      25, 27, 27, 27, 27, 27, 28, 28, 28, 28, 30, 30,
      30, 31, 31, 33,
    },
  },
  {
    {
      6, 10, 10, 13, 11, 13, 16, 16, 16, 16, 18, 18,
      18, 18, 18, 23, 23, 23, 23, 23, 23, 25, 25, 25,
      25, 25, 25, 25, 27, 27, 27, 27, 27, 27, 27, 27,
      29, 29, 29, 29, 29, 29, 29, 31, 31, 31, 31, 31,
      31, 33, 33, 33, 33, 33, 36, 36, 36, 36, 38, 38,
      38, 40, 40, 42,
    },
    {
      9, 13, 13, 15, 13, 15, 17, 17, 17, 17, 19, 19,
      19, 19, 19, 21, 21, 21, 21, 21, 21, 22, 22, 22,
      22, 22, 22, 22, 24, 24, 24, 24, 24, 24, 24, 24,
      25, 25, 25, 25, 25, 25, 25, 27, 27, 27, 27, 27,
      27, 28, 28, 28, 28, 28, 30, 30, 30, 30, 32, 32,
      32, 33, 33, 35,
    },
  },
  {
    {
      255, 1, 255, 1, 255, 1, 255, 1, 255, 1, 255, 1,
      255, 1, 255, 1, 255, 1, 255, 1, 255, 1, 255, 1,
      255, 1, 255, 1, 255, 1, 255, 1, 255, 1, 255, 1,
      255, 1, 255, 1, 255, 1, 255, 1, 255, 1, 255, 1,
      255, 1, 255, 1, 255, 1, 255, 1, 255, 1, 255, 1,
      255, 1, 255, 1,
    },
    {
      1, 255, 1, 255, 1, 255, 1, 255, 1, 255, 1, 255,
      1, 255, 1, 255, 1, 255, 1, 255, 1, 255, 1, 255,
      1, 255, 1, 255, 1, 255, 1, 255, 1, 255, 1, 255,
      1, 255, 1, 255, 1, 255, 1, 255, 1, 255, 1, 255,
      1, 255, 1, 255, 1, 255, 1, 255, 1, 255, 1, 255,
      1, 255, 1, 255,
    },
  },
  {
    {
      136, 8, 136, 8, 136, 8, 136, 8, 136, 8, 136, 8,
      136, 8, 136, 8, 136, 8, 136, 8, 136, 8, 136, 8,
      136, 8, 136, 8, 136, 8, 136, 8, 136, 8, 136, 8,
      136, 8, 136, 8, 136, 8, 136, 8, 136, 8, 136, 8,
      136, 8, 136, 8, 136, 8, 136, 8, 136, 8, 136, 8,
      136, 8, 136, 8,
    },
    {
      136, 8, 136, 8, 136, 8, 136, 8, 136, 8, 136, 8,
      136, 8, 136, 8, 136, 8, 136, 8, 136, 8, 136, 8,
      136, 8, 136, 8, 136, 8, 136, 8, 136, 8, 136, 8,
      136, 8, 136, 8, 136, 8, 136, 8, 136, 8, 136, 8,
      136, 8, 136, 8, 136, 8, 136, 8, 136, 8, 136, 8,
      136, 8, 136, 8,
    },
  },
  {
    {
      6, 10, 10, 13, 11, 13, 16, 16, 16, 16, 18, 18,
      18, 18, 18, 23, 23, 23, 23, 23, 23, 25, 25, 25,
      25, 25, 25, 25, 27, 27, 27, 27, 27, 27, 27, 27,
      29, 29, 29, 29, 29, 29, 29, 31, 31, 31, 31, 31,
      31, 33, 33, 33, 33, 33, 36, 36, 36, 36, 38, 38,
      38, 40, 40, 42,
    },
    {
      9, 13, 13, 15, 13, 15, 17, 17, 17, 17, 19, 19,
      19, 19, 19, 21, 21, 21, 21, 21, 21, 22, 22, 22,
      22, 22, 22, 22, 24, 24, 24, 24, 24, 24, 24, 24,
      25, 25, 25, 25, 25, 25, 25, 27, 27, 27, 27, 27,
      27, 28, 28, 28, 28, 28, 30, 30, 30, 30, 32, 32,
      32, 33, 33, 35,
    },
  },
  {
    {
      6, 10, 10, 13, 11, 13, 16, 16, 16, 16, 18, 18,
      18, 18, 18, 23, 23, 23, 23, 23, 23, 25, 25, 25,
      25, 25, 25, 25, 27, 27, 27, 27, 27, 27, 27, 27,
      29, 29, 29, 29, 29, 29, 29, 31, 31, 31, 31, 31,
      31, 33, 33, 33, 33, 33, 36, 36, 36, 36, 38, 38,
      38, 40, 40, 42,
    },
    {
      9, 13, 13, 15, 13, 15, 17, 17, 17, 17, 19, 19,
      19, 19, 19, 21, 21, 21, 21, 21, 21, 22, 22, 22,
      22, 22, 22, 22, 24, 24, 24, 24, 24, 24, 24, 24,
      25, 25, 25, 25, 25, 25, 25, 27, 27, 27, 27, 27,
      27, 28, 28, 28, 28, 28, 30, 30, 30, 30, 32, 32,
      32, 33, 33, 35,
    },
  },
};

static void
frext_lists(StdVideoH264ScalingLists *lists, uint32_t def)
{
   memset(lists, 0, sizeof(*lists));
   lists->scaling_list_present_mask = 0x00FFu; /* 六张 4x4 加两张 8x8 */
   lists->use_default_scaling_matrix_mask = 0;
   memcpy(lists->ScalingList4x4, k_frext1_4x4[def],
          sizeof(lists->ScalingList4x4));
   /* 定义表只有 2 份 8×8（Intra Y、Inter Y），只抄这两份；其余四份不在
    * scaling_list_present_mask 里，推导时按回退规则填，输入留 0。 */
   memcpy(lists->ScalingList8x8, k_frext1_8x8[def],
          sizeof(k_frext1_8x8[def]));
}

static void
compare_qm_frext(const DXVA_Qmatrix_H264 *qm, uint32_t def, const char *what)
{
   CHECK(memcmp(qm->bScalingLists4x4, k_frext1_4x4[def],
                sizeof(k_frext1_4x4[def])) == 0,
         "%s: the 4x4 lists are not definition %u", what, (unsigned)def);
   CHECK(memcmp(qm->bScalingLists8x8, k_frext1_8x8[def],
                sizeof(k_frext1_8x8[def])) == 0,
         "%s: the 8x8 lists are not definition %u", what, (unsigned)def);
}

/* 运行时推导只填八张表（两个掩码不填），换算也只读八张表：比较与转交都只取数组。 */
static void
copy_list_arrays(StdVideoH264ScalingLists *dst,
                 const StdVideoH264ScalingLists *src)
{
   memcpy(dst->ScalingList4x4, src->ScalingList4x4,
          sizeof(dst->ScalingList4x4));
   memcpy(dst->ScalingList8x8, src->ScalingList8x8,
          sizeof(dst->ScalingList8x8));
}

static bool
lists_arrays_equal(const StdVideoH264ScalingLists *a,
                   const StdVideoH264ScalingLists *b)
{
   for (int i = 0; i < 6; i++)
      for (int j = 0; j < 16; j++)
         if (a->ScalingList4x4[i][j] != b->ScalingList4x4[i][j]) {
            printf("DIFF 4x4[%d][%d] got %u want %u\n", i, j,
                   (unsigned)a->ScalingList4x4[i][j],
                   (unsigned)b->ScalingList4x4[i][j]);
            return false;
         }
   for (int i = 0; i < 2; i++)
      for (int j = 0; j < 64; j++)
         if (a->ScalingList8x8[i][j] != b->ScalingList8x8[i][j]) {
            printf("DIFF 8x8[%d][%d] got %u want %u\n", i, j,
                   (unsigned)a->ScalingList8x8[i][j],
                   (unsigned)b->ScalingList8x8[i][j]);
            return false;
         }
   return true;
}

static void
test_scaling(void)
{
   struct base b;
   StdVideoH264ScalingLists source;
   StdVideoH264ScalingLists both;
   StdVideoH264ScalingLists derived;
   DXVA_PicParams_H264 pic;
   DXVA_Qmatrix_H264 qm;
   DXVA_Slice_H264_Short slices[1];

   for (uint32_t def = 0; def < 8u; def++) {
      /* 1. PPS 有：PPS 打开缩放表、SPS 没有。推导后按 PPS 的表。 */
      base_init(&b);
      frext_lists(&source, def);
      b.pps.flags.pic_scaling_matrix_present_flag = 1u;
      b.pps.pScalingLists = &source;
      b.sps.flags.seq_scaling_matrix_present_flag = 0u;
      b.sps.pScalingLists = NULL;
      vk_video_derive_h264_scaling_list(&b.sps, &b.pps, &derived);
      CHECK(lists_arrays_equal(&derived, &source),
            "pdef%u: the PPS-derived lists differ from the input",
            (unsigned)def);
      copy_list_arrays(&b.scaling, &derived);
      CHECK(run_base(&b, 0u, true, 0, 1u, 16u, &pic, &qm, slices),
            "pdef%u refused: %s", (unsigned)def, b.why);
      compare_qm_frext(&qm, def, "PPS source");

      /* 2. SPS 有：SPS 打开、PPS 没有。八张表都在时推导后与 SPS 的表相同。 */
      base_init(&b);
      frext_lists(&source, def);
      b.sps.flags.seq_scaling_matrix_present_flag = 1u;
      b.sps.pScalingLists = &source;
      b.pps.flags.pic_scaling_matrix_present_flag = 0u;
      b.pps.pScalingLists = NULL;
      vk_video_derive_h264_scaling_list(&b.sps, &b.pps, &derived);
      CHECK(lists_arrays_equal(&derived, &source),
            "sdef%u: the SPS-derived lists differ from the input",
            (unsigned)def);
      copy_list_arrays(&b.scaling, &derived);
      CHECK(run_base(&b, 0u, true, 0, 1u, 16u, &pic, &qm, slices),
            "sdef%u refused: %s", (unsigned)def, b.why);
      compare_qm_frext(&qm, def, "SPS source");

      /* 3. 两者都有：PPS 覆盖 SPS（回退规则 B 只在 PPS 缺表时用）。取下一个
       * 定义作 PPS，SPS 用这一个定义，结果必须等于 PPS 的表。 */
      base_init(&b);
      frext_lists(&source, def);
      frext_lists(&both, (def + 1u) & 7u);
      b.sps.flags.seq_scaling_matrix_present_flag = 1u;
      b.sps.pScalingLists = &source;
      b.pps.flags.pic_scaling_matrix_present_flag = 1u;
      b.pps.pScalingLists = &both;
      vk_video_derive_h264_scaling_list(&b.sps, &b.pps, &derived);
      CHECK(lists_arrays_equal(&derived, &both),
            "bdef%u: the PPS did not override the SPS lists",
            (unsigned)def);
      copy_list_arrays(&b.scaling, &derived);
      CHECK(run_base(&b, 0u, true, 0, 1u, 16u, &pic, &qm, slices),
            "bdef%u refused: %s", (unsigned)def, b.why);
      compare_qm_frext(&qm, (def + 1u) & 7u, "both sources");
   }

   /* 4. 都没有：平坦 16。 */
   base_init(&b);
   b.sps.flags.seq_scaling_matrix_present_flag = 0u;
   b.sps.pScalingLists = NULL;
   b.pps.flags.pic_scaling_matrix_present_flag = 0u;
   b.pps.pScalingLists = NULL;
   vk_video_derive_h264_scaling_list(&b.sps, &b.pps, &derived);
   copy_list_arrays(&b.scaling, &derived);
   CHECK(run_base(&b, 0u, true, 0, 1u, 16u, &pic, &qm, slices),
         "neither source refused: %s", b.why);
   for (uint32_t i = 0; i < 6u; i++)
      for (uint32_t j = 0; j < 16u; j++)
         CHECK(qm.bScalingLists4x4[i][j] == 16u,
               "flat: 4x4[%u][%u] is %u", (unsigned)i, (unsigned)j,
               (unsigned)qm.bScalingLists4x4[i][j]);
   for (uint32_t i = 0; i < 2u; i++)
      for (uint32_t j = 0; j < 64u; j++)
         CHECK(qm.bScalingLists8x8[i][j] == 16u,
               "flat: 8x8[%u][%u] is %u", (unsigned)i, (unsigned)j,
               (unsigned)qm.bScalingLists8x8[i][j]);
}

/* ------------------------------------------------------------------ */
/* 量化矩阵的写入长度与 8×8 两份的取法                                   */
/* ------------------------------------------------------------------ */

/* 尾部哨兵的长度：StdVideo 有 6 份 8×8 表，DXVA 只有 2 份，按 StdVideo 份数写时
 * 多写 4×64 字节；哨兵至少覆盖这一段。 */
#define QM_GUARD_BYTES 256u
#define QM_GUARD_FILL 0xA5u

/* DXVA_Qmatrix_H264 只由 UCHAR 数组组成，对齐为 1，guard 紧跟在 qm 之后，没有填充。 */
struct qm_guarded {
   DXVA_Qmatrix_H264 qm;
   uint8_t guard[QM_GUARD_BYTES];
};

static void
qm_guard_init(struct qm_guarded *g)
{
   memset(&g->qm, 0, sizeof(g->qm));
   memset(g->guard, QM_GUARD_FILL, sizeof(g->guard));
}

/* 核对哨兵仍全为 0xA5；被改写时报首个被改写的偏移（相对 qm 之后的第一个字节）。 */
static void
qm_guard_check(const struct qm_guarded *g, const char *what)
{
   uint32_t first = QM_GUARD_BYTES;

   for (uint32_t i = 0; i < QM_GUARD_BYTES; i++) {
      if (g->guard[i] != QM_GUARD_FILL) {
         first = i;
         break;
      }
   }
   CHECK(first == QM_GUARD_BYTES,
         "%s: the conversion wrote past DXVA_Qmatrix_H264 (%u bytes): guard "
         "byte %u is 0x%02x, want 0x%02x", what,
         (unsigned)sizeof(DXVA_Qmatrix_H264), (unsigned)first,
         first < QM_GUARD_BYTES ? (unsigned)g->guard[first] : 0u,
         (unsigned)QM_GUARD_FILL);
}

/* 1. 真实帧：h264-high 第 0 帧（High profile，帧内含 8×8 变换的量化矩阵）反填后
 *    换算，qm 之后的哨兵不得被改写。
 * 2. 6 份 8×8 表各填不同的值（第 k 份全为 0x10 + k）：DXVA 的 [0] 取 Intra Y
 *    （全 0x10），[1] 取 Inter Y（全 0x11），其余四份不写进 DXVA。 */
static void
test_qm_bounds(void)
{
   struct qm_guarded g;
   DXVA_PicParams_H264 want_pic;
   DXVA_Qmatrix_H264 want_qm;
   DXVA_Slice_H264_Short want_slices[MAX_SLICES];
   DXVA_PicParams_H264 pic;
   DXVA_Slice_H264_Short slices[MAX_SLICES];
   struct panvk_video_h264_input in;
   struct rf rf;
   struct base b;
   char why[160] = "";
   const uint32_t count = k_dump_h264_high_slice_count[0];

   CHECK(count >= 1u && count <= 4u,
         "qm guard: h264-high frame 0 has %u slices", (unsigned)count);
   memcpy(&want_pic, &k_dump_h264_high_pic[0][0], sizeof(want_pic));
   memcpy(&want_qm, &k_dump_h264_high_qm[0][0], sizeof(want_qm));
   for (uint32_t i = 0; i < count && i < 4u; i++)
      memcpy(&want_slices[i], &k_dump_h264_high_slices[0][i][0],
             sizeof(want_slices[i]));

   if (rf_from_dxva(&rf, &want_pic, &want_qm, want_slices, count,
                    k_dump_h264_high_stream_bytes[0], "qm guard")) {
      memset(&in, 0, sizeof(in));
      in.pic_info = &rf.pic;
      in.sps = &rf.sps;
      in.pps = &rf.pps;
      in.scaling = &rf.scaling;
      in.max_dpb_slots = 17u;
      in.has_setup = rf.has_setup;
      in.setup_slot = rf.setup_slot;
      in.ref_count = rf.ref_count;
      in.refs = rf.slots;
      in.slice_count = rf.slice_count;
      in.slice_offsets = rf.offsets;
      in.stream_bytes = rf.stream_bytes;

      memset(&pic, 0, sizeof(pic));
      memset(slices, 0, sizeof(slices));
      qm_guard_init(&g);
      CHECK(panvk_video_h264_translate(&in, &pic, &g.qm, slices, why,
                                       sizeof(why)),
            "qm guard: the conversion refused h264-high frame 0: %s", why);
      qm_guard_check(&g, "h264-high frame 0");
      compare_qm(&want_qm, &g.qm, "qm guard h264-high frame 0");
   }

   base_init(&b);
   for (uint32_t k = 0; k < STD_VIDEO_H264_SCALING_LIST_8X8_NUM_LISTS; k++)
      memset(b.scaling.ScalingList8x8[k], (int)(0x10u + k),
             sizeof(b.scaling.ScalingList8x8[k]));
   qm_guard_init(&g);
   CHECK(run_base(&b, 0u, true, 0, 1u, 16u, &pic, &g.qm, slices),
         "qm pick refused: %s", b.why);
   /* run_base 先清零 qm，哨兵不受影响。 */
   qm_guard_check(&g, "qm pick");
   for (uint32_t i = 0; i < 2u; i++)
      for (uint32_t j = 0; j < 64u; j++)
         CHECK(g.qm.bScalingLists8x8[i][j] == 0x10u + i,
               "qm pick: 8x8[%u][%u] is 0x%02x, want 0x%02x", (unsigned)i,
               (unsigned)j, (unsigned)g.qm.bScalingLists8x8[i][j],
               (unsigned)(0x10u + i));
}

/* ------------------------------------------------------------------ */
/* 拒绝：参数集与槽                                              */
/* ------------------------------------------------------------------ */

static void
test_rejections(void)
{
   struct base b;
   DXVA_PicParams_H264 pic;
   DXVA_Qmatrix_H264 qm;
   DXVA_Slice_H264_Short slices[1];

   /* 色度：4:0:0 与 4:2:0 收，4:2:2、4:4:4 与"未定"取值拒绝。4:0:0 的格子里色度
    * 字段写 0，与 4:2:0 的同一帧相比只有这两位的差别。 */
   base_init(&b);
   b.sps.chroma_format_idc = STD_VIDEO_H264_CHROMA_FORMAT_IDC_MONOCHROME;
   CHECK(run_base(&b, 0u, true, 0, 1u, 16u, &pic, &qm, slices),
         "4:0:0 was refused: %s", b.why);
   CHECK(pic.chroma_format_idc == 0u, "4:0:0: pic chroma_format_idc is %u",
         (unsigned)pic.chroma_format_idc);

   base_init(&b);
   b.sps.chroma_format_idc = STD_VIDEO_H264_CHROMA_FORMAT_IDC_422;
   CHECK(!run_base(&b, 0u, true, 0, 1u, 16u, &pic, &qm, slices),
         "4:2:2 was accepted");
   CHECK(strstr(b.why, "chroma_format_idc") != NULL,
         "4:2:2: reason is \"%s\"", b.why);

   base_init(&b);
   b.sps.chroma_format_idc = STD_VIDEO_H264_CHROMA_FORMAT_IDC_444;
   CHECK(!run_base(&b, 0u, true, 0, 1u, 16u, &pic, &qm, slices),
         "4:4:4 was accepted");
   CHECK(strstr(b.why, "chroma_format_idc") != NULL,
         "4:4:4: reason is \"%s\"", b.why);

   base_init(&b);
   b.sps.chroma_format_idc = STD_VIDEO_H264_CHROMA_FORMAT_IDC_INVALID;
   CHECK(!run_base(&b, 0u, true, 0, 1u, 16u, &pic, &qm, slices),
         "the invalid chroma format was accepted");
   CHECK(strstr(b.why, "chroma_format_idc") != NULL,
         "invalid chroma format: reason is \"%s\"", b.why);

   /* 位深：8 位与 10 位（两个分量都是 2）收；两个位深不同、不是 0 或 2、单色配
    * 10 位三条拒绝。 */
   base_init(&b);
   b.sps.bit_depth_luma_minus8 = 2u;
   b.sps.bit_depth_chroma_minus8 = 2u;
   CHECK(run_base(&b, 0u, true, 0, 1u, 16u, &pic, &qm, slices),
         "10-bit was refused: %s", b.why);
   CHECK(pic.bit_depth_luma_minus8 == 2u && pic.bit_depth_chroma_minus8 == 2u,
         "10-bit: pic depths are %u/%u", (unsigned)pic.bit_depth_luma_minus8,
         (unsigned)pic.bit_depth_chroma_minus8);

   base_init(&b);
   b.sps.bit_depth_luma_minus8 = 2u;
   CHECK(!run_base(&b, 0u, true, 0, 1u, 16u, &pic, &qm, slices),
         "the two bit depths differ and were accepted");
   CHECK(strstr(b.why, "bit_depth_chroma_minus8") != NULL,
         "unequal depths: reason is \"%s\"", b.why);

   base_init(&b);
   b.sps.bit_depth_luma_minus8 = 1u;
   b.sps.bit_depth_chroma_minus8 = 1u;
   CHECK(!run_base(&b, 0u, true, 0, 1u, 16u, &pic, &qm, slices),
         "9-bit was accepted");
   CHECK(strstr(b.why, "bit_depth_luma_minus8") != NULL,
         "9-bit: reason is \"%s\"", b.why);

   base_init(&b);
   b.sps.chroma_format_idc = STD_VIDEO_H264_CHROMA_FORMAT_IDC_MONOCHROME;
   b.sps.bit_depth_luma_minus8 = 2u;
   b.sps.bit_depth_chroma_minus8 = 2u;
   CHECK(!run_base(&b, 0u, true, 0, 1u, 16u, &pic, &qm, slices),
         "10-bit monochrome was accepted");
   CHECK(strstr(b.why, "bit_depth_luma_minus8") != NULL,
         "10-bit monochrome: reason is \"%s\"", b.why);

   /* 未定的 POC 类型 */
   base_init(&b);
   b.sps.pic_order_cnt_type = STD_VIDEO_H264_POC_TYPE_INVALID;
   CHECK(!run_base(&b, 0u, true, 0, 1u, 16u, &pic, &qm, slices),
         "an invalid POC type was accepted");
   CHECK(strstr(b.why, "pic_order_cnt_type") != NULL,
         "invalid POC type: reason is \"%s\"", b.why);

   /* 参考槽越界（maxDpbSlots 17 时 17 号越界） */
   base_init(&b);
   b.refs[0].FrameNum = 1u;
   for (uint32_t i = 0; i < 1u; i++) {
      b.slots[i].slot_index = 17;
      b.slots[i].info = &b.refs[i];
   }
   {
      struct panvk_video_h264_input in;
      memset(&in, 0, sizeof(in));
      in.pic_info = &b.pic;
      in.sps = &b.sps;
      in.pps = &b.pps;
      in.scaling = &b.scaling;
      in.max_dpb_slots = 17u;
      in.has_setup = true;
      in.setup_slot = 0;
      in.ref_count = 1u;
      in.refs = b.slots;
      in.slice_count = 1u;
      in.slice_offsets = b.offsets;
      in.stream_bytes = 16u;
      memset(&pic, 0, sizeof(pic));
      memset(&qm, 0, sizeof(qm));
      CHECK(!panvk_video_h264_translate(&in, &pic, &qm, slices, b.why,
                                        sizeof(b.why)),
            "an out-of-range reference slot was accepted");
      CHECK(strstr(b.why, "slotIndex") != NULL,
            "out-of-range slot: reason is \"%s\"", b.why);
   }

   /* 参考 17 项超过 DXVA 的 16 项 */
   base_init(&b);
   {
      struct panvk_video_h264_input in;

      for (uint32_t i = 0; i < 17u; i++) {
         b.refs[i].FrameNum = (uint16_t)i;
         b.slots[i].slot_index = (int32_t)i;
         b.slots[i].info = &b.refs[i];
      }
      memset(&in, 0, sizeof(in));
      in.pic_info = &b.pic;
      in.sps = &b.sps;
      in.pps = &b.pps;
      in.scaling = &b.scaling;
      in.max_dpb_slots = 17u;
      in.has_setup = true;
      in.setup_slot = 0;
      in.ref_count = 17u;
      in.refs = b.slots;
      in.slice_count = 1u;
      in.slice_offsets = b.offsets;
      in.stream_bytes = 16u;
      memset(&pic, 0, sizeof(pic));
      memset(&qm, 0, sizeof(qm));
      CHECK(!panvk_video_h264_translate(&in, &pic, &qm, slices, b.why,
                                        sizeof(b.why)),
            "17 references were accepted");
      CHECK(strstr(b.why, "referenceSlotCount") != NULL,
            "17 references: reason is \"%s\"", b.why);
   }

   /* 未定枚举：level_idc INVALID 按 >= 3.1 处理，weighted_bipred_idc INVALID 的
    * 两位原值照写。 */
   base_init(&b);
   b.sps.level_idc = STD_VIDEO_H264_LEVEL_IDC_INVALID;
   b.pps.weighted_bipred_idc = STD_VIDEO_H264_WEIGHTED_BIPRED_IDC_INVALID;
   b.pic.flags.is_intra = 0u;
   CHECK(run_base(&b, 0u, true, 0, 1u, 16u, &pic, &qm, slices),
         "invalid level/weighted_bipred refused: %s", b.why);
   CHECK((pic.wBitFields >> 14 & 1u) == 1u,
         "level INVALID: MinLumaBipredSize8x8Flag is 0, want 1");
   CHECK(((pic.wBitFields >> 9) & 3u) == 3u,
         "weighted_bipred_idc INVALID: the two bits are %u, want 3",
         (unsigned)((pic.wBitFields >> 9) & 3u));
}

/* ------------------------------------------------------------------ */
/* 入口                                                                 */
/* ------------------------------------------------------------------ */

int
main(void)
{
   test_vectors();
   test_frame_height();
   test_bitfields();
   test_references();
   test_slices();
   test_scaling();
   test_qm_bounds();
   test_rejections();

   if (failures != 0) {
      printf("panvk_video_h264: %d of %d checks failed\n", failures, checks);
      return 1;
   }

   printf("panvk_video_h264: all checks passed\n");
   return 0;
}
