/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * H.265（HEVC）换算的纯函数单测（panvk_video_h265.c 的
 * panvk_video_h265_translate）。
 *
 * 输入用真实值：
 *   1. 往返：vcodec_hevc_vectors_data.h 的三段（hevc-main-320x240、
 *      hevc-main-1280x720、hevc-main10-320x240）的每一帧，以及
 *      vdecprobe_hevc_vectors.h 的同一批 22 帧（后者另给片头的 sps 下标标志
 *      UsesSpsRpsIndex、POC 与 CTB 边长）。单测把每帧的 DXVA_PicParams_HEVC、
 *      DXVA_Qmatrix_HEVC 与片表逐字段反填成 StdVideo（SPS、PPS、图像信息、三个
 *      参考集列表、参考信息、片偏移、码流范围），经本函数换回三种 DXVA 结构后逐
 *      字节相同。这也不是自设输入：DXVA 结构与码流长度都是探针在寄存器库上出表的
 *      真实帧（两处头文件写明来源）。
 *      例外字段（只这几项不比，逐项写明）：
 *        - StatusReportFeedbackNumber：向量里是 0（探针的 dump 生成器不写），本函数
 *          恒写 1，该值不进寄存器库。
 *        - wNumBitsForShortTermRPSInSlice：片头用 SPS 下标时（sps_flag 为 1）规范
 *          要求 Vulkan 的输入为 0，而向量里写的是下标的位数（320×240 段 num_st 1
 *          是 0 位、1280×720 段 num_st 7 是 3 位）。换算按输入写，于是 sps 下标帧
 *          换回的值是 0 而向量里是下标位数；单测另断言"向量值等于下标位数、换算
 *          值是 0"，寄存器库的片头解析对这种帧接受两种取值（vcodec_hevc_slice.c）。
 *        - dwCodingSettingPicturePropertyFlags 的 bit16-18（IrapPicFlag、IdrPicFlag、
 *          IntraPicFlag）：真实向量按第 0 帧的 NAL 类型（19）把三位都置位
 *          （hevc-main-320x240 的 f0 表是 0x00070806，参数集在
 *          vdecprobe_hevc_vectors.h 的 f0_pp[28..31] 是 06 08 07 00）；本函数按
 *          vk_hevc_start_frame 的口径从图像信息的两个标志写 bit16、bit17，bit18 由
 *          IrapPicFlag 派生（StdVideo 没有 IntraPicFlag）。往返的期望值以图像信息
 *          能表达的两位为准，所以比较时掩掉这三位；单测的 IRAP 用例按真实 NAL
 *          类型核这三位的全部取值。
 *   2. 像素尺寸两个字段（PicWidthInMinCbsY/PicHeightInMinCbsY）是 MinCb 个数，
 *      不是像素数，也不是 CTB 数：用 320×256（MinCb 8、CTB 32）与 1280×720
 *      （MinCb 8、CTB 64）两例断言 40/32 与 160/90，并核寄存器库乘回像素宽高的
 *      算式（vcodec_hevc.c 的 picture_geometry、vcodec_hevc_pps.c 的 sps_width/
 *      sps_height）。
 *   3. 脚本第 3 节的两例位域（dwCodingParamToolFlags 0x60c0007、
 *      dwCodingSettingPicturePropertyFlags IDR 0x70914）与 IRAP 的三种 NAL
 *      （IDR、CRA、非 IRAP）。
 *   4. 参考集：槽号与 RefPicList 下标的对应（乱序、缺一项、15 项满、长期参考、
 *      不存在的参考；16 项拒绝）。
 *   5. 缩放表：PPS 有、SPS 有、两者都有、打开但没有数据（运行时的缺省表）、关闭
 *      （不给矩阵）五种来源。表值取运行时缺省表（vk_video.c 的
 *      h265_scaling_list_default，规范 7.4.7 的缺省矩阵）与把它按列表号错开一位的
 *      第二份，以便区分 PPS 与 SPS 的优先级；工作区没有带缩放表的真实 HEVC 码流，
 *      这一项的"真实输入"因此取规范缺省矩阵本身。
 *   6. 非均匀 tile（列宽行高只写前 N−1 项，末项由寄存器库按整幅 CTB 数推出）、
 *      均匀 tile（数组留 0）与容量上界（20 列、22 行收，21 列、23 行拒绝）。
 *   7. IDR→P 两帧：用 hevc-main-320x240 的前两帧。第一帧（IDR）没有参考、setup
 *      槽是 0；第二帧（P）的参考槽就是 0，换算后 RefPicList[0] 是 0、
 *      RefPicSetStCurrBefore[0] 是 0。这一条钉住"表面号在结束帧记入"的前提：
 *      VideoDecoderState.h 的 RecordCurrentSurface 在结束帧把当前表面号写进表并
 *      持久到提交成功，panvk_video_decode.c 的第四步（8 位参考改记）只对表里已有
 *      的号调 VideoCoreDecSurfaceSetLuma，因此第二帧的参考能找到 0 号、SetLuma
 *      的路径成立。SetLuma 本身在公共层执行，由 panvk_video_decode 的单测覆盖。
 *   8. 拒绝：色度不是 4:2:0、separate_colour_plane、位深与会话不符、range/SCC/
 *      palette 扩展、子层数越界、没有 DPB 管理、槽号与参考越界、片表越界、tile
 *      越界、缩放表缺失或多余，以及枚举的"未定"取值。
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

#include "rockchip/vcodec/vcodec_hevc_vectors_data.h"
#include "vdecprobe_hevc_vectors.h"

#include "vk_video.h"

/* ------------------------------------------------------------------ */
/* 被单测的接口（与 panvk_video_h265.c 的同一份）                       */
/* ------------------------------------------------------------------ */

struct panvk_video_h265_slot {
   int32_t slot_index;
   const StdVideoDecodeH265ReferenceInfo *info;
};

struct panvk_video_h265_input {
   const StdVideoDecodeH265PictureInfo *pic_info;
   const StdVideoH265SequenceParameterSet *sps;
   const StdVideoH265PictureParameterSet *pps;
   const StdVideoH265ScalingLists *scaling;
   uint32_t expected_bit_depth;
   uint32_t max_dpb_slots;
   bool has_setup;
   int32_t setup_slot;
   uint32_t ref_count;
   const struct panvk_video_h265_slot *refs;
   uint32_t slice_count;
   const uint32_t *slice_offsets;
   uint32_t stream_bytes;
};

bool
panvk_video_h265_translate(const struct panvk_video_h265_input *in,
                           DXVA_PicParams_HEVC *pic, DXVA_Qmatrix_HEVC *qm,
                           DXVA_Slice_HEVC_Short *slices,
                           char *why, size_t why_size);

/* 录制时参数集的缩放表核对（panvk_video_h265.c 的同一份；没有单独的头文件）。 */
bool
panvk_video_h265_scaling_lists_ok(
   const StdVideoH265SequenceParameterSet *sps,
   const StdVideoH265PictureParameterSet *pps);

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

/* 一帧反填要用的槽数与片数上界（真实段最多 15 个参考、2 片，另留一项给越界用例）。 */
#define MAX_REFS 16u
#define DXVA_REF_LIST_SIZE 15u
#define H265_RPS_SIZE 8u
#define MAX_SLICES 64u

/* 一次反填的存放区：SPS、DPB 管理、PPS、缩放表、图像信息、参考与槽表、片偏移。
 * 指针字段指向本结构自己的成员，因此 rf 只能按地址使用，不能拷贝。 */
struct rf {
   StdVideoH265SequenceParameterSet sps;
   StdVideoH265DecPicBufMgr dpbm;
   StdVideoH265PictureParameterSet pps;
   StdVideoH265ScalingLists scaling;
   StdVideoDecodeH265PictureInfo pic;
   StdVideoDecodeH265ReferenceInfo refs[MAX_REFS];
   struct panvk_video_h265_slot slots[MAX_REFS];
   uint32_t offsets[MAX_SLICES];
   uint32_t ref_count;
   uint32_t slice_count;
   uint32_t stream_bytes;
   bool has_setup;
   int32_t setup_slot;
   bool sps_index;
};

/* 比较图像参数，跳过上面文件头列出的三组例外字段。 */
static void
compare_pic(const DXVA_PicParams_HEVC *want, const DXVA_PicParams_HEVC *got,
            bool sps_index, const char *what)
{
   DXVA_PicParams_HEVC a = *want;
   DXVA_PicParams_HEVC b = *got;

   a.StatusReportFeedbackNumber = 0;
   b.StatusReportFeedbackNumber = 0;
   if (sps_index) {
      a.wNumBitsForShortTermRPSInSlice = 0;
      b.wNumBitsForShortTermRPSInSlice = 0;
   }
   a.dwCodingSettingPicturePropertyFlags &= ~0x70000u;
   b.dwCodingSettingPicturePropertyFlags &= ~0x70000u;

   CHECK(memcmp(&a, &b, sizeof(a)) == 0,
         "%s: the picture parameters differ (tool flags want 0x%08x got 0x%08x, "
         "picture flags want 0x%08x got 0x%08x, RefPicList[0] want 0x%02x got "
         "0x%02x, st curr before[0] want %u got %u)",
         what, (unsigned)want->dwCodingParamToolFlags,
         (unsigned)got->dwCodingParamToolFlags,
         (unsigned)want->dwCodingSettingPicturePropertyFlags,
         (unsigned)got->dwCodingSettingPicturePropertyFlags,
         (unsigned)want->RefPicList[0].bPicEntry,
         (unsigned)got->RefPicList[0].bPicEntry,
         (unsigned)want->RefPicSetStCurrBefore[0],
         (unsigned)got->RefPicSetStCurrBefore[0]);
}

static void
compare_qm(const DXVA_Qmatrix_HEVC *want, const DXVA_Qmatrix_HEVC *got,
           const char *what)
{
   CHECK(memcmp(want, got, sizeof(*want)) == 0,
         "%s: the quantisation matrices differ", what);
}

static void
compare_slices(const DXVA_Slice_HEVC_Short *want,
               const DXVA_Slice_HEVC_Short *got, uint32_t count,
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

/* SPS 与 PPS 的帧编号位数：num_short_term_ref_pic_sets 个下标要几位
 * （ceil(log2(num_short_term_ref_pic_sets))；1 与 0 个都是 0 位）。 */
static uint32_t
sps_index_bits(uint32_t num_sets)
{
   uint32_t bits = 0;

   while ((1u << bits) < num_sets)
      bits++;

   return bits;
}

/* 把一个 DXVA 的参考集列表项（RefPicList 的下标，0xFF 是空）换回 Vulkan 的槽号
 * （DPB 槽号，0xFF 是"no reference picture"）。 */
static uint32_t
slot_of_index(const DXVA_PicParams_HEVC *pic, uint32_t count, uint8_t entry)
{
   if (entry == 0xFFu || (uint32_t)entry >= DXVA_REF_LIST_SIZE ||
       (uint32_t)entry >= count)
      return 0xFFu;
   if (pic->RefPicList[entry].bPicEntry == 0xFFu)
      return 0xFFu;

   return pic->RefPicList[entry].Index7Bits;
}

/* 把一帧的 DXVA 结构反填成 StdVideo。反填覆盖本函数读的每个字段；DXVA 结构里没有
 * 对应 StdVideo 来源的项（保留字段、NoBiPredFlag、IntraPicFlag）在这里先核对，
 * 否则往返不可能成立。
 *
 * 反填的规则（与 panvk_video_h265_translate 的注释逐项对应）：
 *   - 两个尺寸字段乘回 MinCb 边长得到 pic_width_in_luma_samples 与
 *     pic_height_in_luma_samples（MinCb 边长取 log2_min_luma_coding_block_size_minus3
 *     + 3）；
 *   - 两个位域逐位拆回 SPS、PPS 或图像信息的同名标志；NoPicReorderingFlag 为 1 时
 *     max_num_reorder_pics 取 0，为 0 时取 1（能产生同一位即可）；
 *   - CurrPic 的低 7 位作 setup 槽号；RefPicList 的连续非 0xFF 前缀作参考，低 7 位
 *     作槽号，bit7 作长期标志；PicOrderCntValList 作每个参考的 POC；
 *   - 三个参考集列表的下标换回 RefPicList 那几项的槽号（0xFF 仍写
 *     STD_VIDEO_H265_NO_REFERENCE_PICTURE）；
 *   - 片偏移取 BSNALunitDataLocation，码流范围取最后一片的位置加长度；
 *   - sps_index 说明片头用了 SPS 的集合：此时 NumBitsForSTRefPicSetInSlice 按规范
 *     填 0，否则填向量里的位数。 */
static bool
rf_from_dxva(struct rf *rf, const DXVA_PicParams_HEVC *pic,
             const DXVA_Qmatrix_HEVC *qm,
             const DXVA_Slice_HEVC_Short *slices, uint32_t slice_count,
             uint32_t stream_bytes, bool sps_index, const char *what)
{
   const uint16_t wf = pic->wFormatAndSequenceInfoFlags;
   const uint32_t tool = pic->dwCodingParamToolFlags;
   const uint32_t prop = pic->dwCodingSettingPicturePropertyFlags;
   const uint32_t log2_min_cb =
      (uint32_t)pic->log2_min_luma_coding_block_size_minus3 + 3u;
   uint32_t ref_count = 0;
   uint32_t i;

   memset(rf, 0, sizeof(*rf));
   rf->sps_index = sps_index;

   /* SPS。 */
   rf->sps.flags.separate_colour_plane_flag = (wf >> 2) & 1u;
   rf->sps.flags.scaling_list_enabled_flag = tool & 1u;
   rf->sps.flags.amp_enabled_flag = (tool >> 1) & 1u;
   rf->sps.flags.sample_adaptive_offset_enabled_flag = (tool >> 2) & 1u;
   rf->sps.flags.pcm_enabled_flag = (tool >> 3) & 1u;
   rf->sps.flags.pcm_loop_filter_disabled_flag = (tool >> 16) & 1u;
   rf->sps.flags.long_term_ref_pics_present_flag = (tool >> 17) & 1u;
   rf->sps.flags.sps_temporal_mvp_enabled_flag = (tool >> 18) & 1u;
   rf->sps.flags.strong_intra_smoothing_enabled_flag = (tool >> 19) & 1u;
   rf->sps.flags.sps_scaling_list_data_present_flag = 0u;
   rf->sps.flags.sps_range_extension_flag = 0u;
   rf->sps.flags.sps_scc_extension_flag = 0u;
   rf->sps.flags.palette_mode_enabled_flag = 0u;
   rf->sps.flags.sps_palette_predictor_initializers_present_flag = 0u;
   rf->sps.chroma_format_idc = (StdVideoH265ChromaFormatIdc)(wf & 3u);
   rf->sps.pic_width_in_luma_samples =
      (uint32_t)pic->PicWidthInMinCbsY << log2_min_cb;
   rf->sps.pic_height_in_luma_samples =
      (uint32_t)pic->PicHeightInMinCbsY << log2_min_cb;
   rf->sps.sps_video_parameter_set_id = 0u;
   rf->sps.sps_max_sub_layers_minus1 = 0u;
   rf->sps.sps_seq_parameter_set_id = 0u;
   rf->sps.bit_depth_luma_minus8 = (wf >> 3) & 7u;
   rf->sps.bit_depth_chroma_minus8 = (wf >> 6) & 7u;
   rf->sps.log2_max_pic_order_cnt_lsb_minus4 = (wf >> 9) & 15u;
   rf->sps.log2_min_luma_coding_block_size_minus3 =
      pic->log2_min_luma_coding_block_size_minus3;
   rf->sps.log2_diff_max_min_luma_coding_block_size =
      pic->log2_diff_max_min_luma_coding_block_size;
   rf->sps.log2_min_luma_transform_block_size_minus2 =
      pic->log2_min_transform_block_size_minus2;
   rf->sps.log2_diff_max_min_luma_transform_block_size =
      pic->log2_diff_max_min_transform_block_size;
   rf->sps.max_transform_hierarchy_depth_inter =
      pic->max_transform_hierarchy_depth_inter;
   rf->sps.max_transform_hierarchy_depth_intra =
      pic->max_transform_hierarchy_depth_intra;
   rf->sps.num_short_term_ref_pic_sets = pic->num_short_term_ref_pic_sets;
   rf->sps.num_long_term_ref_pics_sps = pic->num_long_term_ref_pics_sps;
   rf->sps.pcm_sample_bit_depth_luma_minus1 = (tool >> 4) & 15u;
   rf->sps.pcm_sample_bit_depth_chroma_minus1 = (tool >> 8) & 15u;
   rf->sps.log2_min_pcm_luma_coding_block_size_minus3 = (tool >> 12) & 3u;
   rf->sps.log2_diff_max_min_pcm_luma_coding_block_size = (tool >> 14) & 3u;
   rf->dpbm.max_dec_pic_buffering_minus1[0] =
      pic->sps_max_dec_pic_buffering_minus1;
   rf->dpbm.max_num_reorder_pics[0] =
      (wf >> 13) & 1u ? 0u : 1u;
   rf->sps.pDecPicBufMgr = &rf->dpbm;
   if (rf->sps.flags.scaling_list_enabled_flag && qm != NULL) {
      memcpy(rf->scaling.ScalingList4x4, qm->ucScalingLists0,
             sizeof(rf->scaling.ScalingList4x4));
      memcpy(rf->scaling.ScalingList8x8, qm->ucScalingLists1,
             sizeof(rf->scaling.ScalingList8x8));
      memcpy(rf->scaling.ScalingList16x16, qm->ucScalingLists2,
             sizeof(rf->scaling.ScalingList16x16));
      memcpy(rf->scaling.ScalingList32x32, qm->ucScalingLists3,
             sizeof(rf->scaling.ScalingList32x32));
      memcpy(rf->scaling.ScalingListDCCoef16x16, qm->ucScalingListDCCoefSizeID2,
             sizeof(rf->scaling.ScalingListDCCoef16x16));
      memcpy(rf->scaling.ScalingListDCCoef32x32, qm->ucScalingListDCCoefSizeID3,
             sizeof(rf->scaling.ScalingListDCCoef32x32));
      rf->sps.pScalingLists = &rf->scaling;
   }

   /* PPS。 */
   rf->pps.flags.constrained_intra_pred_flag = prop & 1u;
   rf->pps.flags.transform_skip_enabled_flag = (prop >> 1) & 1u;
   rf->pps.flags.cu_qp_delta_enabled_flag = (prop >> 2) & 1u;
   rf->pps.flags.pps_slice_chroma_qp_offsets_present_flag = (prop >> 3) & 1u;
   rf->pps.flags.weighted_pred_flag = (prop >> 4) & 1u;
   rf->pps.flags.weighted_bipred_flag = (prop >> 5) & 1u;
   rf->pps.flags.transquant_bypass_enabled_flag = (prop >> 6) & 1u;
   rf->pps.flags.tiles_enabled_flag = (prop >> 7) & 1u;
   rf->pps.flags.entropy_coding_sync_enabled_flag = (prop >> 8) & 1u;
   rf->pps.flags.uniform_spacing_flag = (prop >> 9) & 1u;
   rf->pps.flags.loop_filter_across_tiles_enabled_flag = (prop >> 10) & 1u;
   rf->pps.flags.pps_loop_filter_across_slices_enabled_flag = (prop >> 11) & 1u;
   rf->pps.flags.deblocking_filter_override_enabled_flag = (prop >> 12) & 1u;
   rf->pps.flags.pps_deblocking_filter_disabled_flag = (prop >> 13) & 1u;
   rf->pps.flags.lists_modification_present_flag = (prop >> 14) & 1u;
   rf->pps.flags.slice_segment_header_extension_present_flag = (prop >> 15) & 1u;
   rf->pps.flags.pps_scaling_list_data_present_flag = 0u;
   rf->pps.flags.dependent_slice_segments_enabled_flag = (tool >> 20) & 1u;
   rf->pps.flags.output_flag_present_flag = (tool >> 21) & 1u;
   rf->pps.flags.sign_data_hiding_enabled_flag = (tool >> 25) & 1u;
   rf->pps.flags.cabac_init_present_flag = (tool >> 26) & 1u;
   rf->pps.pps_pic_parameter_set_id = 0u;
   rf->pps.pps_seq_parameter_set_id = 0u;
   rf->pps.sps_video_parameter_set_id = 0u;
   rf->pps.num_extra_slice_header_bits = (tool >> 22) & 7u;
   rf->pps.num_ref_idx_l0_default_active_minus1 =
      pic->num_ref_idx_l0_default_active_minus1;
   rf->pps.num_ref_idx_l1_default_active_minus1 =
      pic->num_ref_idx_l1_default_active_minus1;
   rf->pps.init_qp_minus26 = pic->init_qp_minus26;
   rf->pps.diff_cu_qp_delta_depth = pic->diff_cu_qp_delta_depth;
   rf->pps.pps_cb_qp_offset = pic->pps_cb_qp_offset;
   rf->pps.pps_cr_qp_offset = pic->pps_cr_qp_offset;
   rf->pps.pps_beta_offset_div2 = pic->pps_beta_offset_div2;
   rf->pps.pps_tc_offset_div2 = pic->pps_tc_offset_div2;
   rf->pps.log2_parallel_merge_level_minus2 =
      pic->log2_parallel_merge_level_minus2;
   rf->pps.num_tile_columns_minus1 = pic->num_tile_columns_minus1;
   rf->pps.num_tile_rows_minus1 = pic->num_tile_rows_minus1;
   for (i = 0; i + 1u < (uint32_t)pic->num_tile_columns_minus1 + 1u; i++)
      rf->pps.column_width_minus1[i] = pic->column_width_minus1[i];
   for (i = 0; i + 1u < (uint32_t)pic->num_tile_rows_minus1 + 1u; i++)
      rf->pps.row_height_minus1[i] = pic->row_height_minus1[i];
   if (rf->sps.flags.scaling_list_enabled_flag && qm != NULL)
      rf->pps.pScalingLists = &rf->scaling;

   /* 图像信息。IsReference 没有 DXVA 的去处（RefPicFlag 只在 H.264 的结构里有），
    * 反填取 1 只是为了让字段有值；本函数不读它。 */
   rf->pic.flags.IrapPicFlag = (prop >> 16) & 1u;
   rf->pic.flags.IdrPicFlag = (prop >> 17) & 1u;
   rf->pic.flags.IsReference = 1u;
   rf->pic.flags.short_term_ref_pic_set_sps_flag = sps_index ? 1u : 0u;
   rf->pic.sps_video_parameter_set_id = 0u;
   rf->pic.pps_seq_parameter_set_id = 0u;
   rf->pic.pps_pic_parameter_set_id = 0u;
   rf->pic.NumDeltaPocsOfRefRpsIdx = pic->ucNumDeltaPocsOfRefRpsIdx;
   rf->pic.NumBitsForSTRefPicSetInSlice =
      sps_index ? 0u : pic->wNumBitsForShortTermRPSInSlice;
   rf->pic.PicOrderCntVal = pic->CurrPicOrderCntVal;

   /* 参考：RefPicList 的连续非 0xFF 前缀。 */
   for (i = 0; i < DXVA_REF_LIST_SIZE; i++) {
      if (pic->RefPicList[i].bPicEntry == 0xFFu)
         break;
      ref_count++;
   }
   for (i = ref_count; i < DXVA_REF_LIST_SIZE; i++) {
      CHECK(pic->RefPicList[i].bPicEntry == 0xFFu,
            "%s: RefPicList[%u] is 0x%02x after the %u-th reference; the "
            "conversion fills references from index 0 without holes",
            what, (unsigned)i, (unsigned)pic->RefPicList[i].bPicEntry,
            (unsigned)ref_count);
   }
   rf->ref_count = ref_count;
   for (i = 0; i < ref_count; i++) {
      rf->refs[i].flags.used_for_long_term_reference =
         pic->RefPicList[i].AssociatedFlag & 1u;
      rf->refs[i].flags.unused_for_reference = 0u;
      rf->refs[i].PicOrderCntVal = pic->PicOrderCntValList[i];
      rf->slots[i].slot_index = pic->RefPicList[i].Index7Bits;
      rf->slots[i].info = &rf->refs[i];
   }

   for (i = 0; i < H265_RPS_SIZE; i++) {
      rf->pic.RefPicSetStCurrBefore[i] = (uint8_t)slot_of_index(
         pic, ref_count, pic->RefPicSetStCurrBefore[i]);
      rf->pic.RefPicSetStCurrAfter[i] = (uint8_t)slot_of_index(
         pic, ref_count, pic->RefPicSetStCurrAfter[i]);
      rf->pic.RefPicSetLtCurr[i] = (uint8_t)slot_of_index(
         pic, ref_count, pic->RefPicSetLtCurr[i]);
   }

   /* setup 槽与临时表面号：真实帧的 CurrPic 都在 0..maxDpbSlots-1，按 setup 槽反填。 */
   rf->has_setup = true;
   rf->setup_slot = pic->CurrPic.Index7Bits;

   /* 片表。 */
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
roundtrip_frame(const struct rf *rf, const DXVA_PicParams_HEVC *want_pic,
                const DXVA_Qmatrix_HEVC *want_qm,
                const DXVA_Slice_HEVC_Short *want_slices,
                uint32_t max_dpb_slots, uint32_t expected_bit_depth,
                const char *what)
{
   struct panvk_video_h265_input in;
   DXVA_PicParams_HEVC pic;
   DXVA_Qmatrix_HEVC qm;
   DXVA_Slice_HEVC_Short slices[MAX_SLICES];
   char why[160] = "";

   memset(&in, 0, sizeof(in));
   in.pic_info = &rf->pic;
   in.sps = &rf->sps;
   in.pps = &rf->pps;
   in.scaling = rf->sps.pScalingLists;
   in.expected_bit_depth = expected_bit_depth;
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

   if (!panvk_video_h265_translate(
            &in, &pic, rf->sps.pScalingLists != NULL ? &qm : NULL, slices, why,
            sizeof(why))) {
      CHECK(false, "%s: the conversion refused the frame: %s", what, why);
      return;
   }

   compare_pic(want_pic, &pic, rf->sps_index, what);
   if (rf->sps.pScalingLists != NULL)
      compare_qm(want_qm, &qm, what);
   compare_slices(want_slices, slices, rf->slice_count, what);

   /* SPS 下标帧的两项单独核：向量里写的是下标的位数，换算按规范的输入写 0。 */
   if (rf->sps_index) {
      const uint32_t bits = sps_index_bits(want_pic->num_short_term_ref_pic_sets);

      CHECK(want_pic->wNumBitsForShortTermRPSInSlice == bits,
            "%s: the vector writes %u bits for the SPS index but %u sets need "
            "%u", what, (unsigned)want_pic->wNumBitsForShortTermRPSInSlice,
            (unsigned)want_pic->num_short_term_ref_pic_sets, (unsigned)bits);
      CHECK(pic.wNumBitsForShortTermRPSInSlice == 0u,
            "%s: the conversion writes %u bits for an SPS-index frame, want 0",
            what, (unsigned)pic.wNumBitsForShortTermRPSInSlice);
   }
}

/* ------------------------------------------------------------------ */
/* 真实段一：vcodec_hevc_vectors_data.h                                 */
/* ------------------------------------------------------------------ */

struct segment {
   const char *name;
   uint32_t bit_depth;
   const uint8_t *pic;
   const uint8_t *qm;
   const uint32_t *qm_present;
   const uint8_t *slices;
   const uint32_t *slice_count;
   const uint32_t *stream_bytes;
   uint32_t frames;
   uint32_t slices_per_frame;
};

static void
test_vectors(void)
{
   static const struct segment segments[] = {
      { "hevc-main-320x240", 8u,
        &k_dump_hevc_main_320x240_pic[0][0], &k_dump_hevc_main_320x240_qm[0][0],
        k_dump_hevc_main_320x240_qm_present,
        &k_dump_hevc_main_320x240_slices[0][0][0],
        k_dump_hevc_main_320x240_slice_count,
        k_dump_hevc_main_320x240_stream_bytes,
        (uint32_t)(sizeof(k_dump_hevc_main_320x240_stream_bytes) /
                   sizeof(k_dump_hevc_main_320x240_stream_bytes[0])),
        1u },
      { "hevc-main-1280x720", 8u,
        &k_dump_hevc_main_1280x720_pic[0][0], &k_dump_hevc_main_1280x720_qm[0][0],
        k_dump_hevc_main_1280x720_qm_present,
        &k_dump_hevc_main_1280x720_slices[0][0][0],
        k_dump_hevc_main_1280x720_slice_count,
        k_dump_hevc_main_1280x720_stream_bytes,
        (uint32_t)(sizeof(k_dump_hevc_main_1280x720_stream_bytes) /
                   sizeof(k_dump_hevc_main_1280x720_stream_bytes[0])),
        2u },
      { "hevc-main10-320x240", 10u,
        &k_dump_hevc_main10_320x240_pic[0][0],
        &k_dump_hevc_main10_320x240_qm[0][0],
        k_dump_hevc_main10_320x240_qm_present,
        &k_dump_hevc_main10_320x240_slices[0][0][0],
        k_dump_hevc_main10_320x240_slice_count,
        k_dump_hevc_main10_320x240_stream_bytes,
        (uint32_t)(sizeof(k_dump_hevc_main10_320x240_stream_bytes) /
                   sizeof(k_dump_hevc_main10_320x240_stream_bytes[0])),
        1u },
   };

   for (uint32_t s = 0; s < sizeof(segments) / sizeof(segments[0]); s++) {
      const struct segment *seg = &segments[s];

      for (uint32_t f = 0; f < seg->frames; f++) {
         DXVA_PicParams_HEVC want_pic;
         DXVA_Qmatrix_HEVC want_qm;
         DXVA_Slice_HEVC_Short want_slices[MAX_SLICES];
         struct rf rf;
         char what[96];
         const uint32_t count = seg->slice_count[f];
         bool sps_index;

         snprintf(what, sizeof(what), "%s frame %u", seg->name, (unsigned)f);
         CHECK(count <= MAX_SLICES, "%s: %u slices exceed the test array", what,
               (unsigned)count);

         memcpy(&want_pic,
                seg->pic + (size_t)f * sizeof(DXVA_PicParams_HEVC),
                sizeof(want_pic));
         /* 片头用 SPS 的集合时，向量里的位数等于集合下标的位数（探针取片头读掉的
          * 位数）；显式集合至少有 1 位，因此"0 位"或"等于下标位数"只剩 SPS 下标
          * 一种。这条判定与 vdecprobe_hevc_vectors.h 的 UsesSpsRpsIndex 一致。 */
         sps_index = want_pic.wNumBitsForShortTermRPSInSlice ==
                     sps_index_bits(want_pic.num_short_term_ref_pic_sets);
         memcpy(&want_qm,
                seg->qm + (size_t)f * sizeof(DXVA_Qmatrix_HEVC),
                sizeof(want_qm));
         for (uint32_t i = 0; i < count && i < MAX_SLICES; i++) {
            memcpy(&want_slices[i],
                   seg->slices +
                      ((size_t)f * seg->slices_per_frame + i) *
                         sizeof(DXVA_Slice_HEVC_Short),
                   sizeof(DXVA_Slice_HEVC_Short));
         }

         if (!rf_from_dxva(&rf, &want_pic,
                           seg->qm_present[f] != 0u ? &want_qm : NULL,
                           want_slices, count, seg->stream_bytes[f], sps_index,
                           what))
            continue;

         /* 片表必须与真实码流范围自洽：最后一片到范围末尾。 */
         CHECK(rf.stream_bytes ==
                  want_slices[count - 1].BSNALunitDataLocation +
                     want_slices[count - 1].SliceBytesInBuffer,
               "%s: the slice table does not end at stream_bytes %u", what,
               (unsigned)rf.stream_bytes);

         roundtrip_frame(&rf, &want_pic, &want_qm, want_slices, 17u,
                         seg->bit_depth == 10u ? 2u : 0u, what);
      }
   }
}

/* ------------------------------------------------------------------ */
/* 真实段二：vdecprobe_hevc_vectors.h（同一批帧，另带片头语义）          */
/* ------------------------------------------------------------------ */

static void
test_probe_vectors(void)
{
   for (uint32_t s = 0; s < VDVH_SEGMENT_COUNT; s++) {
      const VDVH_SEGMENT *seg = &k_vdvh_segments[s];

      for (uint32_t f = 0; f < seg->FrameCount; f++) {
         const VDVH_FRAME *frame = &seg->Frames[f];
         DXVA_PicParams_HEVC want_pic;
         DXVA_Qmatrix_HEVC want_qm;
         DXVA_Slice_HEVC_Short want_slices[MAX_SLICES];
         struct rf rf;
         char what[96];

         memset(&want_qm, 0, sizeof(want_qm));
         snprintf(what, sizeof(what), "%s frame %u (probe)", seg->Name,
                  (unsigned)f);
         CHECK(frame->SliceCount <= MAX_SLICES,
               "%s: %u slices exceed the test array", what,
               (unsigned)frame->SliceCount);

         memcpy(&want_pic, frame->PicParams, sizeof(want_pic));
         memcpy(want_slices, frame->Slices,
                (size_t)frame->SliceCount * sizeof(DXVA_Slice_HEVC_Short));

         CHECK(want_pic.CurrPicOrderCntVal == frame->Poc,
               "%s: the vector POC is %d, the probe metadata says %d", what,
               (int)want_pic.CurrPicOrderCntVal, (int)frame->Poc);
         CHECK((uint32_t)want_pic.log2_min_luma_coding_block_size_minus3 + 3u +
                  want_pic.log2_diff_max_min_luma_coding_block_size ==
                  frame->CtbLog2,
               "%s: the vector CTB log2 is %u, the probe metadata says %u",
               what, (unsigned)(want_pic.log2_min_luma_coding_block_size_minus3 + 3u +
                                want_pic.log2_diff_max_min_luma_coding_block_size),
               (unsigned)frame->CtbLog2);

         if (frame->Qmatrix != NULL)
            memcpy(&want_qm, frame->Qmatrix, sizeof(want_qm));

         if (!rf_from_dxva(&rf, &want_pic, frame->Qmatrix != NULL ? &want_qm : NULL,
                           want_slices, frame->SliceCount,
                           (uint32_t)frame->Bytes,
                           frame->UsesSpsRpsIndex != 0u, what))
            continue;

         CHECK(rf.stream_bytes ==
                  want_slices[frame->SliceCount - 1].BSNALunitDataLocation +
                     want_slices[frame->SliceCount - 1].SliceBytesInBuffer,
               "%s: the slice table does not end at the frame length %u", what,
               (unsigned)rf.stream_bytes);

         roundtrip_frame(&rf, &want_pic, &want_qm, want_slices, 17u,
                         seg->BitDepth == 10u ? 2u : 0u, what);
      }
   }
}

/* ------------------------------------------------------------------ */
/* 合成输入的基础                                                       */
/* ------------------------------------------------------------------ */

/* 一个可解的最小帧：320×256 编码（可见 320×240）、MinCb 8、CTB 32、progressive
 * 8 位 4:2:0、没有参考、一片从 0 起、范围 16 字节。各用例在此基础上改一处。
 * 缩放表默认关闭（DXVA 的 qm 只在打开时给）。 */
struct base {
   StdVideoH265SequenceParameterSet sps;
   StdVideoH265DecPicBufMgr dpbm;
   StdVideoH265PictureParameterSet pps;
   StdVideoH265ScalingLists scaling;
   StdVideoDecodeH265PictureInfo pic;
   StdVideoDecodeH265ReferenceInfo refs[MAX_REFS];
   int32_t slot_index[MAX_REFS];
   struct panvk_video_h265_slot slot_of_info[MAX_REFS];
   uint32_t offsets[4];
   char why[160];
};

static void
base_init(struct base *b)
{
   uint32_t i;

   memset(b, 0, sizeof(*b));

   b->sps.chroma_format_idc = STD_VIDEO_H265_CHROMA_FORMAT_IDC_420;
   b->sps.pic_width_in_luma_samples = 320u;
   b->sps.pic_height_in_luma_samples = 256u;
   b->sps.log2_min_luma_coding_block_size_minus3 = 0u; /* MinCb 8 */
   b->sps.log2_diff_max_min_luma_coding_block_size = 2u; /* CTB 32 */
   b->sps.log2_min_luma_transform_block_size_minus2 = 0u;
   b->sps.log2_diff_max_min_luma_transform_block_size = 3u;
   b->sps.max_transform_hierarchy_depth_inter = 2u;
   b->sps.max_transform_hierarchy_depth_intra = 2u;
   b->sps.num_short_term_ref_pic_sets = 1u;
   b->sps.bit_depth_luma_minus8 = 0u;
   b->sps.bit_depth_chroma_minus8 = 0u;
   b->sps.log2_max_pic_order_cnt_lsb_minus4 = 4u;
   b->dpbm.max_dec_pic_buffering_minus1[0] = 1u;
   b->dpbm.max_num_reorder_pics[0] = 1u;
   b->sps.pDecPicBufMgr = &b->dpbm;

   b->pps.pps_pic_parameter_set_id = 0u;
   b->pps.pps_seq_parameter_set_id = 0u;
   b->pps.sps_video_parameter_set_id = 0u;
   b->pps.num_ref_idx_l0_default_active_minus1 = 0u;
   b->pps.num_ref_idx_l1_default_active_minus1 = 0u;

   b->pic.flags.IrapPicFlag = 1u;
   b->pic.flags.IdrPicFlag = 1u;
   b->pic.flags.IsReference = 1u;
   b->pic.flags.short_term_ref_pic_set_sps_flag = 1u;
   for (i = 0; i < H265_RPS_SIZE; i++) {
      b->pic.RefPicSetStCurrBefore[i] = STD_VIDEO_H265_NO_REFERENCE_PICTURE;
      b->pic.RefPicSetStCurrAfter[i] = STD_VIDEO_H265_NO_REFERENCE_PICTURE;
      b->pic.RefPicSetLtCurr[i] = STD_VIDEO_H265_NO_REFERENCE_PICTURE;
   }

   for (i = 0; i < MAX_REFS; i++)
      b->slot_index[i] = (int32_t)i;

   b->offsets[0] = 0u;
}

static bool
run_base(struct base *b, uint32_t ref_count, bool has_setup, int32_t setup_slot,
         uint32_t slice_count, uint32_t stream_bytes, uint32_t expected_bit_depth,
         DXVA_PicParams_HEVC *pic, DXVA_Qmatrix_HEVC *qm,
         DXVA_Slice_HEVC_Short *slices)
{
   struct panvk_video_h265_input in;
   const bool matrix = b->sps.flags.scaling_list_enabled_flag != 0u;
   uint32_t i;

   memset(pic, 0, sizeof(*pic));
   if (qm != NULL)
      memset(qm, 0, sizeof(*qm));
   memset(slices, 0, sizeof(DXVA_Slice_HEVC_Short) * (size_t)slice_count);
   b->why[0] = '\0';

   for (i = 0; i < ref_count; i++) {
      b->refs[i].flags.unused_for_reference = 0u;
      b->slot_of_info[i].slot_index = b->slot_index[i];
      b->slot_of_info[i].info = &b->refs[i];
   }

   memset(&in, 0, sizeof(in));
   in.pic_info = &b->pic;
   in.sps = &b->sps;
   in.pps = &b->pps;
   in.scaling = matrix ? &b->scaling : NULL;
   in.expected_bit_depth = expected_bit_depth;
   in.max_dpb_slots = 17u;
   in.has_setup = has_setup;
   in.setup_slot = setup_slot;
   in.ref_count = ref_count;
   in.refs = b->slot_of_info;
   in.slice_count = slice_count;
   in.slice_offsets = b->offsets;
   in.stream_bytes = stream_bytes;

   return panvk_video_h265_translate(&in, pic, matrix ? qm : NULL, slices,
                                     b->why, sizeof(b->why));
}

/* ------------------------------------------------------------------ */
/* 像素尺寸：两个字段是 MinCb 个数                                         */
/* ------------------------------------------------------------------ */

static void
test_frame_size(void)
{
   struct base b;
   DXVA_PicParams_HEVC pic;
   DXVA_Qmatrix_HEVC qm;
   DXVA_Slice_HEVC_Short slices[1];

   /* 320×256 编码、MinCb 8、CTB 32：MinCb 数是 40 与 32（不是 320、256，也不是
    * CTB 的 10 与 8）。寄存器库把两个字段乘 1<<(0+3) 回像素宽高。 */
   base_init(&b);
   CHECK(run_base(&b, 0u, true, 0, 1u, 16u, 0u, &pic, &qm, slices),
         "320x256 refused: %s", b.why);
   CHECK(pic.PicWidthInMinCbsY == 40u,
         "320 pixels with MinCb 8: PicWidthInMinCbsY %u, want 40",
         (unsigned)pic.PicWidthInMinCbsY);
   CHECK(pic.PicHeightInMinCbsY == 32u,
         "256 pixels with MinCb 8: PicHeightInMinCbsY %u, want 32 (not 256 "
         "pixels and not 8 CTB rows)", (unsigned)pic.PicHeightInMinCbsY);
   CHECK((uint32_t)pic.PicWidthInMinCbsY *
            (1u << (b.sps.log2_min_luma_coding_block_size_minus3 + 3u)) ==
            b.sps.pic_width_in_luma_samples,
         "the register library reads %u pixels from %u MinCb",
         (unsigned)((uint32_t)pic.PicWidthInMinCbsY *
                    (1u << (b.sps.log2_min_luma_coding_block_size_minus3 + 3u))),
         (unsigned)pic.PicWidthInMinCbsY);

   /* 1280×720、MinCb 8、CTB 64：MinCb 数是 160 与 90（不是 1280、720，也不是
    * CTB 的 20 与 12）。这两组数在本例里两两不等，可直接区分三种抄法。 */
   base_init(&b);
   b.sps.pic_width_in_luma_samples = 1280u;
   b.sps.pic_height_in_luma_samples = 720u;
   b.sps.chroma_format_idc = STD_VIDEO_H265_CHROMA_FORMAT_IDC_420;
   CHECK(run_base(&b, 0u, true, 0, 1u, 16u, 0u, &pic, &qm, slices),
         "1280x720 refused: %s", b.why);
   CHECK(pic.PicWidthInMinCbsY == 160u && pic.PicHeightInMinCbsY == 90u,
         "1280x720 with MinCb 8: %u/%u, want 160/90",
         (unsigned)pic.PicWidthInMinCbsY,
         (unsigned)pic.PicHeightInMinCbsY);

   /* 10 位的 320×256 同一算式（位深不影响这两个字段）。 */
   base_init(&b);
   b.sps.bit_depth_luma_minus8 = 2u;
   b.sps.bit_depth_chroma_minus8 = 2u;
   CHECK(run_base(&b, 0u, true, 0, 1u, 16u, 2u, &pic, &qm, slices),
         "10-bit 320x256 refused: %s", b.why);
   CHECK(pic.PicWidthInMinCbsY == 40u && pic.PicHeightInMinCbsY == 32u,
         "10-bit 320x256: %u/%u, want 40/32",
         (unsigned)pic.PicWidthInMinCbsY,
         (unsigned)pic.PicHeightInMinCbsY);
}

/* ------------------------------------------------------------------ */
/* 位域：脚本第 3 节的两例                                              */
/* ------------------------------------------------------------------ */

static void
test_bitfields(void)
{
   struct base b;
   DXVA_PicParams_HEVC pic;
   DXVA_Qmatrix_HEVC qm;
   DXVA_Slice_HEVC_Short slices[1];

   /* 脚本第 3 节的七个工具标志：scaling_list_enabled、amp、sao、
    * sps_temporal_mvp、strong_intra_smoothing、sign_data_hiding、cabac_init
    * → 0x060c0007。缩放表打开，因此同时给出平坦 16 的矩阵。 */
   base_init(&b);
   b.sps.flags.scaling_list_enabled_flag = 1u;
   b.sps.flags.amp_enabled_flag = 1u;
   b.sps.flags.sample_adaptive_offset_enabled_flag = 1u;
   b.sps.flags.sps_temporal_mvp_enabled_flag = 1u;
   b.sps.flags.strong_intra_smoothing_enabled_flag = 1u;
   b.pps.flags.sign_data_hiding_enabled_flag = 1u;
   b.pps.flags.cabac_init_present_flag = 1u;
   memset(&b.scaling, 0, sizeof(b.scaling));
   memset(b.scaling.ScalingList4x4, 16, sizeof(b.scaling.ScalingList4x4));
   memset(b.scaling.ScalingList8x8, 16, sizeof(b.scaling.ScalingList8x8));
   memset(b.scaling.ScalingList16x16, 16, sizeof(b.scaling.ScalingList16x16));
   memset(b.scaling.ScalingList32x32, 16, sizeof(b.scaling.ScalingList32x32));
   b.sps.pScalingLists = &b.scaling;
   b.pps.pScalingLists = &b.scaling;

   /* 脚本第 3 节图像侧的四位加 IRAP 三位：cu_qp_delta、weighted_pred、
    * entropy_coding_sync、pps_loop_filter_across_slices，再加 IDR 的
    * IrapPicFlag、IdrPicFlag、IntraPicFlag → 0x00070914。 */
   b.pps.flags.cu_qp_delta_enabled_flag = 1u;
   b.pps.flags.weighted_pred_flag = 1u;
   b.pps.flags.entropy_coding_sync_enabled_flag = 1u;
   b.pps.flags.pps_loop_filter_across_slices_enabled_flag = 1u;
   b.pic.flags.IrapPicFlag = 1u;
   b.pic.flags.IdrPicFlag = 1u;
   CHECK(run_base(&b, 0u, true, 0, 1u, 16u, 0u, &pic, &qm, slices),
         "IDR bit fields refused: %s", b.why);
   CHECK(pic.dwCodingParamToolFlags == 0x060c0007u,
         "dwCodingParamToolFlags 0x%08x, want 0x060c0007",
         (unsigned)pic.dwCodingParamToolFlags);
   CHECK(pic.dwCodingSettingPicturePropertyFlags == 0x00070914u,
         "dwCodingSettingPicturePropertyFlags 0x%08x, want 0x00070914",
         (unsigned)pic.dwCodingSettingPicturePropertyFlags);

   /* IRAP 的三种 NAL：IDR（19/20）、CRA（16～18 一类）、非 IRAP。StdVideo 只有
    * 两个标志，IntraPicFlag 按 FFmpeg 两侧的口径取 IRAP。 */
   base_init(&b);
   b.pic.flags.IrapPicFlag = 1u;
   b.pic.flags.IdrPicFlag = 1u;
   CHECK(run_base(&b, 0u, true, 0, 1u, 16u, 0u, &pic, &qm, slices),
         "IDR NAL refused: %s", b.why);
   CHECK(((pic.dwCodingSettingPicturePropertyFlags >> 16) & 7u) == 7u,
         "IDR NAL: the three picture flags are 0x%x, want 7",
         (unsigned)((pic.dwCodingSettingPicturePropertyFlags >> 16) & 7u));

   base_init(&b);
   b.pic.flags.IrapPicFlag = 1u;
   b.pic.flags.IdrPicFlag = 0u;
   CHECK(run_base(&b, 0u, true, 0, 1u, 16u, 0u, &pic, &qm, slices),
         "CRA NAL refused: %s", b.why);
   CHECK(((pic.dwCodingSettingPicturePropertyFlags >> 16) & 7u) == 5u,
         "CRA NAL: the three picture flags are 0x%x, want 5 (IRAP and intra, "
         "not IDR)", (unsigned)((pic.dwCodingSettingPicturePropertyFlags >> 16) & 7u));

   base_init(&b);
   b.pic.flags.IrapPicFlag = 0u;
   b.pic.flags.IdrPicFlag = 0u;
   CHECK(run_base(&b, 0u, true, 0, 1u, 16u, 0u, &pic, &qm, slices),
         "non-IRAP NAL refused: %s", b.why);
   CHECK(((pic.dwCodingSettingPicturePropertyFlags >> 16) & 7u) == 0u,
         "non-IRAP NAL: the three picture flags are 0x%x, want 0",
         (unsigned)((pic.dwCodingSettingPicturePropertyFlags >> 16) & 7u));
}

/* ------------------------------------------------------------------ */
/* 参考集：槽号与 RefPicList 下标的对应                                  */
/* ------------------------------------------------------------------ */

static void
test_reference_indexes(void)
{
   struct base b;
   DXVA_PicParams_HEVC pic;
   DXVA_Qmatrix_HEVC qm;
   DXVA_Slice_HEVC_Short slices[1];

   /* 乱序：pReferenceSlots 的次序是槽 5、2、9，三个列表各指一项，DXVA 的数组
    * 应是 RefPicList 的下标 2、1、0。 */
   base_init(&b);
   b.slot_index[0] = 5;
   b.slot_index[1] = 2;
   b.slot_index[2] = 9;
   b.refs[2].PicOrderCntVal = 7;
   b.pic.RefPicSetStCurrBefore[0] = 9u;
   b.pic.RefPicSetStCurrAfter[0] = 2u;
   b.pic.RefPicSetLtCurr[0] = 5u;
   CHECK(run_base(&b, 3u, true, 3, 1u, 16u, 0u, &pic, &qm, slices),
         "out-of-order references refused: %s", b.why);
   CHECK(pic.RefPicList[0].Index7Bits == 5u &&
            pic.RefPicList[1].Index7Bits == 2u &&
            pic.RefPicList[2].Index7Bits == 9u,
         "out-of-order: RefPicList is %u/%u/%u, want 5/2/9",
         (unsigned)pic.RefPicList[0].Index7Bits,
         (unsigned)pic.RefPicList[1].Index7Bits,
         (unsigned)pic.RefPicList[2].Index7Bits);
   CHECK(pic.RefPicSetStCurrBefore[0] == 2u &&
            pic.RefPicSetStCurrAfter[0] == 1u &&
            pic.RefPicSetLtCurr[0] == 0u,
         "out-of-order: the three lists are %u/%u/%u, want 2/1/0",
         (unsigned)pic.RefPicSetStCurrBefore[0],
         (unsigned)pic.RefPicSetStCurrAfter[0],
         (unsigned)pic.RefPicSetLtCurr[0]);
   CHECK(pic.PicOrderCntValList[2] == 7,
         "out-of-order: PicOrderCntValList[2] %d, want 7",
         (int)pic.PicOrderCntValList[2]);

   /* 缺一项：列表指到槽 4，可它不在 pReferenceSlots 里 → 0xFF。应用给的
    * NO_REFERENCE_PICTURE 也仍是 0xFF。 */
   base_init(&b);
   b.slot_index[0] = 2;
   b.pic.RefPicSetStCurrBefore[0] = 4u;
   b.pic.RefPicSetStCurrBefore[1] = STD_VIDEO_H265_NO_REFERENCE_PICTURE;
   CHECK(run_base(&b, 1u, true, 1, 1u, 16u, 0u, &pic, &qm, slices),
         "missing reference refused: %s", b.why);
   CHECK(pic.RefPicSetStCurrBefore[0] == 0xFFu &&
            pic.RefPicSetStCurrBefore[1] == 0xFFu,
         "missing reference: the list is %u/%u, want 255/255",
         (unsigned)pic.RefPicSetStCurrBefore[0],
         (unsigned)pic.RefPicSetStCurrBefore[1]);

   /* 15 项满：槽 0～14 按次序，长期参考只置 bit7；LtCurr 从最后一项往回排。 */
   base_init(&b);
   for (uint32_t i = 0; i < DXVA_REF_LIST_SIZE; i++) {
      b.slot_index[i] = (int32_t)i;
      b.refs[i].PicOrderCntVal = (int32_t)i;
   }
   b.refs[0].flags.used_for_long_term_reference = 1u;
   for (uint32_t i = 0; i < H265_RPS_SIZE; i++)
      b.pic.RefPicSetStCurrBefore[i] = (uint8_t)(i);
   CHECK(run_base(&b, DXVA_REF_LIST_SIZE, true, 15, 1u, 16u, 0u, &pic, &qm,
                  slices),
         "15 references refused: %s", b.why);
   CHECK(pic.RefPicList[0].bPicEntry == 0x80u,
         "15 references: RefPicList[0] is 0x%02x, want 0x80 (slot 0 long-term)",
         (unsigned)pic.RefPicList[0].bPicEntry);
   CHECK(pic.RefPicList[14].bPicEntry == 14u,
         "15 references: RefPicList[14] is 0x%02x, want 14",
         (unsigned)pic.RefPicList[14].bPicEntry);
   CHECK(pic.RefPicSetStCurrBefore[7] == 7u,
         "15 references: RefPicSetStCurrBefore[7] %u, want 7",
         (unsigned)pic.RefPicSetStCurrBefore[7]);
}

/* ------------------------------------------------------------------ */
/* 片表                                                                 */
/* ------------------------------------------------------------------ */

static void
test_slices(void)
{
   struct base b;
   DXVA_PicParams_HEVC pic;
   DXVA_Qmatrix_HEVC qm;
   DXVA_Slice_HEVC_Short slices[4];

   base_init(&b);

   /* 一片 0 → 4096。 */
   b.offsets[0] = 0u;
   CHECK(run_base(&b, 0u, true, 0, 1u, 4096u, 0u, &pic, &qm, slices),
         "single slice refused: %s", b.why);
   CHECK(slices[0].BSNALunitDataLocation == 0u &&
            slices[0].SliceBytesInBuffer == 4096u,
         "single slice: (location %u size %u), want (0 4096)",
         (unsigned)slices[0].BSNALunitDataLocation,
         (unsigned)slices[0].SliceBytesInBuffer);

   /* 三片 [0, 1000, 2500] 4096 → 1000/1500/1596。 */
   b.offsets[1] = 1000u;
   b.offsets[2] = 2500u;
   CHECK(run_base(&b, 0u, true, 0, 3u, 4096u, 0u, &pic, &qm, slices),
         "three slices refused: %s", b.why);
   CHECK(slices[0].SliceBytesInBuffer == 1000u &&
            slices[1].SliceBytesInBuffer == 1500u &&
            slices[2].SliceBytesInBuffer == 1596u,
         "three slices: sizes %u/%u/%u, want 1000/1500/1596",
         (unsigned)slices[0].SliceBytesInBuffer,
         (unsigned)slices[1].SliceBytesInBuffer,
         (unsigned)slices[2].SliceBytesInBuffer);
}

/* ------------------------------------------------------------------ */
/* 缩放表：四种来源与"关闭时不给矩阵"                                   */
/* ------------------------------------------------------------------ */

/* 把一份表按列表号错开一位：六张 4×4/8×8/16×16 与两张 32×32 的次序互换，
 * DC 项跟着换。值本身取自运行时缺省表（规范 7.4.7 的缺省矩阵），只换次序，以便
 * 区分 PPS 与 SPS 的优先级。 */
static void
shift_lists(StdVideoH265ScalingLists *dst, const StdVideoH265ScalingLists *src)
{
   uint32_t i;

   memset(dst, 0, sizeof(*dst));
   for (i = 0; i < STD_VIDEO_H265_SCALING_LIST_4X4_NUM_LISTS; i++)
      memcpy(dst->ScalingList4x4[i], src->ScalingList4x4[(i + 1u) % 6u],
             STD_VIDEO_H265_SCALING_LIST_4X4_NUM_ELEMENTS);
   for (i = 0; i < STD_VIDEO_H265_SCALING_LIST_8X8_NUM_LISTS; i++)
      memcpy(dst->ScalingList8x8[i], src->ScalingList8x8[(i + 1u) % 6u],
             STD_VIDEO_H265_SCALING_LIST_8X8_NUM_ELEMENTS);
   for (i = 0; i < STD_VIDEO_H265_SCALING_LIST_16X16_NUM_LISTS; i++)
      memcpy(dst->ScalingList16x16[i], src->ScalingList16x16[(i + 1u) % 6u],
             STD_VIDEO_H265_SCALING_LIST_16X16_NUM_ELEMENTS);
   for (i = 0; i < STD_VIDEO_H265_SCALING_LIST_32X32_NUM_LISTS; i++)
      memcpy(dst->ScalingList32x32[i], src->ScalingList32x32[(i + 1u) % 2u],
             STD_VIDEO_H265_SCALING_LIST_32X32_NUM_ELEMENTS);
   for (i = 0; i < STD_VIDEO_H265_SCALING_LIST_16X16_NUM_LISTS; i++)
      dst->ScalingListDCCoef16x16[i] = src->ScalingListDCCoef16x16[(i + 1u) % 6u];
   for (i = 0; i < STD_VIDEO_H265_SCALING_LIST_32X32_NUM_LISTS; i++)
      dst->ScalingListDCCoef32x32[i] = src->ScalingListDCCoef32x32[(i + 1u) % 2u];
}

/* 运行一帧，量化矩阵的期望值由调用方给出（dxva 形态）。scaling 是传给换算的表。 */
static void
run_scaling(struct base *b, const StdVideoH265ScalingLists *scaling,
            const DXVA_Qmatrix_HEVC *want_qm, const char *what)
{
   struct panvk_video_h265_input in;
   DXVA_PicParams_HEVC pic;
   DXVA_Qmatrix_HEVC qm;
   DXVA_Slice_HEVC_Short slices[1];
   char why[160] = "";

   memset(&in, 0, sizeof(in));
   in.pic_info = &b->pic;
   in.sps = &b->sps;
   in.pps = &b->pps;
   in.scaling = scaling;
   in.expected_bit_depth = 0u;
   in.max_dpb_slots = 17u;
   in.has_setup = true;
   in.setup_slot = 0;
   in.ref_count = 0u;
   in.refs = NULL;
   in.slice_count = 1u;
   in.slice_offsets = b->offsets;
   in.stream_bytes = 16u;

   memset(&pic, 0, sizeof(pic));
   memset(&qm, 0, sizeof(qm));
   memset(slices, 0, sizeof(slices));
   CHECK(panvk_video_h265_translate(&in, &pic, scaling != NULL ? &qm : NULL,
                                    slices, why, sizeof(why)),
         "%s: the conversion refused the frame: %s", what, why);
   if (scaling != NULL && want_qm != NULL)
      compare_qm(want_qm, &qm, what);
}

static void
dxva_from_lists(DXVA_Qmatrix_HEVC *qm, const StdVideoH265ScalingLists *lists)
{
   memset(qm, 0, sizeof(*qm));
   memcpy(qm->ucScalingLists0, lists->ScalingList4x4, sizeof(qm->ucScalingLists0));
   memcpy(qm->ucScalingLists1, lists->ScalingList8x8, sizeof(qm->ucScalingLists1));
   memcpy(qm->ucScalingLists2, lists->ScalingList16x16, sizeof(qm->ucScalingLists2));
   memcpy(qm->ucScalingLists3, lists->ScalingList32x32, sizeof(qm->ucScalingLists3));
   memcpy(qm->ucScalingListDCCoefSizeID2, lists->ScalingListDCCoef16x16,
          sizeof(qm->ucScalingListDCCoefSizeID2));
   memcpy(qm->ucScalingListDCCoefSizeID3, lists->ScalingListDCCoef32x32,
          sizeof(qm->ucScalingListDCCoefSizeID3));
}

static void
test_scaling(void)
{
   struct base b;
   StdVideoH265ScalingLists def;
   StdVideoH265ScalingLists alt;
   const StdVideoH265ScalingLists *selected;
   DXVA_Qmatrix_HEVC want_def;
   DXVA_Qmatrix_HEVC want_alt;
   char why[160] = "";

   /* 运行时的缺省表：打开缩放表、两个"有数据"标志都为 0 时 derive 交回它。
    * 这份表是 vk_video.c 的 h265_scaling_list_default，即规范 7.4.7 的缺省矩阵。 */
   memset(&b, 0, sizeof(b));
   base_init(&b);
   b.sps.flags.scaling_list_enabled_flag = 1u;
   b.sps.flags.sps_scaling_list_data_present_flag = 0u;
   b.pps.flags.pps_scaling_list_data_present_flag = 0u;
   selected = NULL;
   vk_video_derive_h265_scaling_list(&b.sps, &b.pps, &selected);
   CHECK(selected != NULL, "the runtime default list is missing");
   if (selected == NULL)
      return;
   memcpy(&def, selected, sizeof(def));
   shift_lists(&alt, &def);
   dxva_from_lists(&want_def, &def);
   dxva_from_lists(&want_alt, &alt);

   /* 1. PPS 有：SPS 关闭数据，PPS 带 alt 表；derive 取 PPS，矩阵等于 alt。 */
   base_init(&b);
   b.sps.flags.scaling_list_enabled_flag = 1u;
   b.sps.flags.sps_scaling_list_data_present_flag = 0u;
   b.sps.pScalingLists = NULL;
   b.pps.flags.pps_scaling_list_data_present_flag = 1u;
   b.pps.pScalingLists = &alt;
   selected = NULL;
   vk_video_derive_h265_scaling_list(&b.sps, &b.pps, &selected);
   CHECK(selected == &alt, "PPS present: the derivation did not take the PPS");
   run_scaling(&b, selected, &want_alt, "PPS source");

   /* 2. SPS 有：PPS 没有数据，SPS 带 def 表；derive 取 SPS，矩阵等于 def。 */
   base_init(&b);
   b.sps.flags.scaling_list_enabled_flag = 1u;
   b.sps.flags.sps_scaling_list_data_present_flag = 1u;
   b.sps.pScalingLists = &def;
   b.pps.flags.pps_scaling_list_data_present_flag = 0u;
   b.pps.pScalingLists = NULL;
   selected = NULL;
   vk_video_derive_h265_scaling_list(&b.sps, &b.pps, &selected);
   CHECK(selected == &def, "SPS present: the derivation did not take the SPS");
   run_scaling(&b, selected, &want_def, "SPS source");

   /* 3. 两者都有：PPS 覆盖 SPS，矩阵等于 PPS 的 alt 表。 */
   base_init(&b);
   b.sps.flags.scaling_list_enabled_flag = 1u;
   b.sps.flags.sps_scaling_list_data_present_flag = 1u;
   b.sps.pScalingLists = &def;
   b.pps.flags.pps_scaling_list_data_present_flag = 1u;
   b.pps.pScalingLists = &alt;
   selected = NULL;
   vk_video_derive_h265_scaling_list(&b.sps, &b.pps, &selected);
   CHECK(selected == &alt, "both present: the PPS did not override the SPS");
   run_scaling(&b, selected, &want_alt, "both sources");

   /* 4. 打开但没有数据：derive 交回运行时的缺省表，矩阵等于 def。 */
   base_init(&b);
   b.sps.flags.scaling_list_enabled_flag = 1u;
   b.sps.flags.sps_scaling_list_data_present_flag = 0u;
   b.sps.pScalingLists = NULL;
   b.pps.flags.pps_scaling_list_data_present_flag = 0u;
   b.pps.pScalingLists = NULL;
   selected = NULL;
   vk_video_derive_h265_scaling_list(&b.sps, &b.pps, &selected);
   CHECK(selected != NULL && memcmp(selected, &def, sizeof(def)) == 0,
         "no data: the derivation did not take the default list");
   run_scaling(&b, selected, &want_def, "runtime default");

   /* 5. 关闭：derive 返回 NULL，换算不给矩阵；此时传非 NULL 的矩阵要拒绝。 */
   base_init(&b);
   b.sps.flags.scaling_list_enabled_flag = 0u;
   selected = NULL;
   vk_video_derive_h265_scaling_list(&b.sps, &b.pps, &selected);
   CHECK(selected == NULL, "disabled: the derivation still returns a list");
   run_scaling(&b, NULL, NULL, "scaling list disabled");

   {
      struct panvk_video_h265_input in;
      DXVA_PicParams_HEVC pic;
      DXVA_Qmatrix_HEVC qm;
      DXVA_Slice_HEVC_Short slices[1];

      memset(&in, 0, sizeof(in));
      in.pic_info = &b.pic;
      in.sps = &b.sps;
      in.pps = &b.pps;
      in.scaling = &alt;
      in.expected_bit_depth = 0u;
      in.max_dpb_slots = 17u;
      in.has_setup = true;
      in.setup_slot = 0;
      in.slice_count = 1u;
      in.slice_offsets = b.offsets;
      in.stream_bytes = 16u;
      memset(&pic, 0, sizeof(pic));
      memset(&qm, 0, sizeof(qm));
      CHECK(!panvk_video_h265_translate(&in, &pic, &qm, slices, why,
                                        sizeof(why)),
            "a matrix was accepted while the scaling list is disabled");
   }

   /* 打开而没有矩阵：传 NULL 的 scaling 要拒绝。 */
   base_init(&b);
   b.sps.flags.scaling_list_enabled_flag = 1u;
   b.sps.pScalingLists = NULL;
   b.pps.pScalingLists = NULL;
   {
      struct panvk_video_h265_input in;
      DXVA_PicParams_HEVC pic;
      DXVA_Qmatrix_HEVC qm;
      DXVA_Slice_HEVC_Short slices[1];

      memset(&in, 0, sizeof(in));
      in.pic_info = &b.pic;
      in.sps = &b.sps;
      in.pps = &b.pps;
      in.scaling = NULL;
      in.expected_bit_depth = 0u;
      in.max_dpb_slots = 17u;
      in.has_setup = true;
      in.setup_slot = 0;
      in.slice_count = 1u;
      in.slice_offsets = b.offsets;
      in.stream_bytes = 16u;
      memset(&pic, 0, sizeof(pic));
      memset(&qm, 0, sizeof(qm));
      CHECK(!panvk_video_h265_translate(&in, &pic, NULL, slices, why,
                                        sizeof(why)),
            "an SPS with scaling enabled was accepted without a matrix");
      CHECK(strstr(why, "pScalingLists") != NULL || strstr(why, "qm") != NULL,
            "scaling enabled without a matrix: reason is \"%s\"", why);
   }
}

/* ------------------------------------------------------------------ */
/* tile：非均匀与均匀                                                   */
/* ------------------------------------------------------------------ */

static void
test_tiles(void)
{
   struct base b;
   DXVA_PicParams_HEVC pic;
   DXVA_Qmatrix_HEVC qm;
   DXVA_Slice_HEVC_Short slices[1];

   /* 320×256、CTB 32 → 10 列 8 行 CTB。两列两行非均匀：第一列 4 个 CTB、
    * 第二列 6 个；第一行 3 个 CTB、第二行 5 个。DXVA 的数组只存前 N−1 项的 minus1
    * （列 4−1=3、行 3−1=2），末项（列 6、行 5）不写，由寄存器库按整幅 CTB 数推出。 */
   base_init(&b);
   b.pps.flags.tiles_enabled_flag = 1u;
   b.pps.flags.uniform_spacing_flag = 0u;
   b.pps.flags.loop_filter_across_tiles_enabled_flag = 1u;
   b.pps.num_tile_columns_minus1 = 1u;
   b.pps.num_tile_rows_minus1 = 1u;
   b.pps.column_width_minus1[0] = 3u; /* 4 个 CTB */
   b.pps.row_height_minus1[0] = 2u;    /* 3 个 CTB */
   CHECK(run_base(&b, 0u, true, 0, 1u, 16u, 0u, &pic, &qm, slices),
         "non-uniform tiles refused: %s", b.why);
   CHECK(pic.num_tile_columns_minus1 == 1u && pic.num_tile_rows_minus1 == 1u,
         "non-uniform tiles: counts %u/%u, want 1/1",
         (unsigned)pic.num_tile_columns_minus1,
         (unsigned)pic.num_tile_rows_minus1);
   CHECK(pic.column_width_minus1[0] == 3u && pic.column_width_minus1[1] == 0u,
         "non-uniform tiles: columns %u/%u, want 3 and an unwritten 0 (the "
         "register library derives the last 6 CTB from the picture)",
         (unsigned)pic.column_width_minus1[0],
         (unsigned)pic.column_width_minus1[1]);
   CHECK(pic.row_height_minus1[0] == 2u && pic.row_height_minus1[1] == 0u,
         "non-uniform tiles: rows %u/%u, want 2 and an unwritten 0 (the "
         "register library derives the last 5 CTB from the picture)",
         (unsigned)pic.row_height_minus1[0],
         (unsigned)pic.row_height_minus1[1]);
   CHECK(((pic.dwCodingSettingPicturePropertyFlags >> 7) & 1u) == 1u &&
            ((pic.dwCodingSettingPicturePropertyFlags >> 9) & 1u) == 0u &&
            ((pic.dwCodingSettingPicturePropertyFlags >> 10) & 1u) == 1u,
         "non-uniform tiles: the flags are 0x%08x",
         (unsigned)pic.dwCodingSettingPicturePropertyFlags);

   /* 均匀：三列两行，uniform_spacing_flag 为 1。DXVA 的两个数组留 0，由寄存器库
    * 按 num_tile_columns_minus1/rows 均分（vcodec_hevc_pps.c 的 compute_tiles）。 */
   base_init(&b);
   b.pps.flags.tiles_enabled_flag = 1u;
   b.pps.flags.uniform_spacing_flag = 1u;
   b.pps.num_tile_columns_minus1 = 2u;
   b.pps.num_tile_rows_minus1 = 1u;
   CHECK(run_base(&b, 0u, true, 0, 1u, 16u, 0u, &pic, &qm, slices),
         "uniform tiles refused: %s", b.why);
   CHECK(pic.num_tile_columns_minus1 == 2u && pic.num_tile_rows_minus1 == 1u,
         "uniform tiles: counts %u/%u, want 2/1",
         (unsigned)pic.num_tile_columns_minus1,
         (unsigned)pic.num_tile_rows_minus1);
   for (uint32_t i = 0; i < 19u; i++)
      CHECK(pic.column_width_minus1[i] == 0u,
            "uniform tiles: column_width_minus1[%u] is %u, want 0", (unsigned)i,
            (unsigned)pic.column_width_minus1[i]);
   for (uint32_t i = 0; i < 21u; i++)
      CHECK(pic.row_height_minus1[i] == 0u,
            "uniform tiles: row_height_minus1[%u] is %u, want 0", (unsigned)i,
            (unsigned)pic.row_height_minus1[i]);

   /* 上界：DXVA 的两个数组存前 N−1 项，容量是 20 列、22 行。640×704、CTB 32 的
    * 整幅是 20 列 22 行 CTB，均匀分满 20 列 22 行时收；列数与行数数组都留 0。 */
   base_init(&b);
   b.sps.pic_width_in_luma_samples = 640u;
   b.sps.pic_height_in_luma_samples = 704u;
   b.pps.flags.tiles_enabled_flag = 1u;
   b.pps.flags.uniform_spacing_flag = 1u;
   b.pps.num_tile_columns_minus1 = 19u;
   b.pps.num_tile_rows_minus1 = 21u;
   CHECK(run_base(&b, 0u, true, 0, 1u, 16u, 0u, &pic, &qm, slices),
         "20 columns and 22 rows refused: %s", b.why);
   CHECK(pic.num_tile_columns_minus1 == 19u && pic.num_tile_rows_minus1 == 21u,
         "20 columns and 22 rows: counts %u/%u, want 19/21",
         (unsigned)pic.num_tile_columns_minus1,
         (unsigned)pic.num_tile_rows_minus1);
   for (uint32_t i = 0; i < 19u; i++)
      CHECK(pic.column_width_minus1[i] == 0u,
            "20 columns: column_width_minus1[%u] is %u, want 0", (unsigned)i,
            (unsigned)pic.column_width_minus1[i]);
   for (uint32_t i = 0; i < 21u; i++)
      CHECK(pic.row_height_minus1[i] == 0u,
            "22 rows: row_height_minus1[%u] is %u, want 0", (unsigned)i,
            (unsigned)pic.row_height_minus1[i]);
}

/* ------------------------------------------------------------------ */
/* IDR → P 两帧                                                         */
/* ------------------------------------------------------------------ */

static void
test_idr_then_p(void)
{
   DXVA_PicParams_HEVC idr_pic;
   DXVA_PicParams_HEVC p_pic;
   DXVA_Slice_HEVC_Short idr_slices[MAX_SLICES];
   DXVA_Slice_HEVC_Short p_slices[MAX_SLICES];
   struct rf rf;
   char why[160] = "";
   struct panvk_video_h265_input in;
   DXVA_PicParams_HEVC got;
   DXVA_Slice_HEVC_Short got_slices[MAX_SLICES];

   /* hevc-main-320x240 的前两帧：第 0 帧是 IDR（没有参考、setup 槽 0），第 1 帧
    * 是 P（参考槽 0，即第 0 帧的 setup 槽）。 */
   memcpy(&idr_pic, k_dump_hevc_main_320x240_pic[0], sizeof(idr_pic));
   memcpy(&p_pic, k_dump_hevc_main_320x240_pic[1], sizeof(p_pic));
   memcpy(idr_slices, &k_dump_hevc_main_320x240_slices[0][0][0],
          (size_t)k_dump_hevc_main_320x240_slice_count[0] *
             sizeof(DXVA_Slice_HEVC_Short));
   memcpy(p_slices, &k_dump_hevc_main_320x240_slices[1][0][0],
          (size_t)k_dump_hevc_main_320x240_slice_count[1] *
             sizeof(DXVA_Slice_HEVC_Short));

   CHECK(idr_pic.CurrPic.Index7Bits == 0u && idr_pic.RefPicList[0].bPicEntry == 0xFFu,
         "the IDR frame is not a reference-less surface 0 (CurrPic 0x%02x "
         "RefPicList[0] 0x%02x)", (unsigned)idr_pic.CurrPic.bPicEntry,
         (unsigned)idr_pic.RefPicList[0].bPicEntry);

   /* 第 0 帧：没有参考，当前表面号 0。结束帧把 0 号记进表面表（公共层的
    * RecordCurrentSurface），提交成功后持久。 */
   CHECK(rf_from_dxva(&rf, &idr_pic, NULL, idr_slices,
                      k_dump_hevc_main_320x240_slice_count[0],
                      k_dump_hevc_main_320x240_stream_bytes[0], true,
                      "IDR frame"),
         "the IDR frame does not reverse-fill");
   memset(&got, 0, sizeof(got));
   memset(got_slices, 0, sizeof(got_slices));
   in = (struct panvk_video_h265_input){
      .pic_info = &rf.pic,
      .sps = &rf.sps,
      .pps = &rf.pps,
      .scaling = rf.sps.pScalingLists,
      .expected_bit_depth = 0u,
      .max_dpb_slots = 17u,
      .has_setup = rf.has_setup,
      .setup_slot = rf.setup_slot,
      .ref_count = rf.ref_count,
      .refs = rf.slots,
      .slice_count = rf.slice_count,
      .slice_offsets = rf.offsets,
      .stream_bytes = rf.stream_bytes,
   };
   CHECK(panvk_video_h265_translate(&in, &got, NULL, got_slices, why,
                                    sizeof(why)),
         "the IDR frame was refused: %s", why);
   CHECK(got.CurrPic.Index7Bits == 0u && got.CurrPic.AssociatedFlag == 0u,
         "the IDR frame writes CurrPic 0x%02x, want surface 0",
         (unsigned)got.CurrPic.bPicEntry);

   /* 第 1 帧：参考槽 0。换算后 RefPicList[0] 是 0、RefPicSetStCurrBefore[0] 是
    * 下标 0，即它在参考表里找得到。panvk_video_decode.c 的第四步随后对这个 0 号
    * 调 VideoCoreDecSurfaceSetLuma：表里已有 0 号（第 0 帧结束帧记入），只改亮度
    * 地址，因此成功路径成立。 */
   CHECK(p_pic.CurrPic.Index7Bits == 1u && p_pic.RefPicList[0].bPicEntry == 0u &&
            p_pic.RefPicSetStCurrBefore[0] == 0u,
         "the P frame does not point at surface 0 (CurrPic 0x%02x "
         "RefPicList[0] 0x%02x StCurrBefore[0] %u)",
         (unsigned)p_pic.CurrPic.bPicEntry,
         (unsigned)p_pic.RefPicList[0].bPicEntry,
         (unsigned)p_pic.RefPicSetStCurrBefore[0]);

   CHECK(rf_from_dxva(&rf, &p_pic, NULL, p_slices,
                      k_dump_hevc_main_320x240_slice_count[1],
                      k_dump_hevc_main_320x240_stream_bytes[1], true,
                      "P frame"),
         "the P frame does not reverse-fill");
   CHECK(rf.ref_count == 1u && rf.slots[0].slot_index == 0,
         "the P frame carries %u references and the first slot is %d, want 1 "
         "and slot 0", (unsigned)rf.ref_count, (int)rf.slots[0].slot_index);
   memset(&got, 0, sizeof(got));
   memset(got_slices, 0, sizeof(got_slices));
   in = (struct panvk_video_h265_input){
      .pic_info = &rf.pic,
      .sps = &rf.sps,
      .pps = &rf.pps,
      .scaling = rf.sps.pScalingLists,
      .expected_bit_depth = 0u,
      .max_dpb_slots = 17u,
      .has_setup = rf.has_setup,
      .setup_slot = rf.setup_slot,
      .ref_count = rf.ref_count,
      .refs = rf.slots,
      .slice_count = rf.slice_count,
      .slice_offsets = rf.offsets,
      .stream_bytes = rf.stream_bytes,
   };
   CHECK(panvk_video_h265_translate(&in, &got, NULL, got_slices, why,
                                    sizeof(why)),
         "the P frame was refused: %s", why);
   CHECK(got.CurrPic.Index7Bits == 1u,
         "the P frame writes CurrPic %u, want surface 1",
         (unsigned)got.CurrPic.Index7Bits);
   CHECK(got.RefPicList[0].bPicEntry == 0u,
         "the P frame writes RefPicList[0] 0x%02x, want surface 0 (the IDR "
         "frame's setup slot)", (unsigned)got.RefPicList[0].bPicEntry);
   CHECK(got.RefPicSetStCurrBefore[0] == 0u,
         "the P frame writes RefPicSetStCurrBefore[0] %u, want index 0",
         (unsigned)got.RefPicSetStCurrBefore[0]);
   CHECK(got.CurrPicOrderCntVal == 1 && got.PicOrderCntValList[0] == 0,
         "the P frame writes POC %d with reference POC %d, want 1 and 0",
         (int)got.CurrPicOrderCntVal, (int)got.PicOrderCntValList[0]);
}

/* ------------------------------------------------------------------ */
/* 拒绝：参数集、槽、片表与 tile                                        */
/* ------------------------------------------------------------------ */

static void
test_rejections(void)
{
   struct base b;
   DXVA_PicParams_HEVC pic;
   DXVA_Qmatrix_HEVC qm;
   DXVA_Slice_HEVC_Short slices[4];

   /* 色度不是 4:2:0：4:0:0、4:2:2、4:4:4 与"未定"取值各一条。 */
   base_init(&b);
   b.sps.chroma_format_idc = STD_VIDEO_H265_CHROMA_FORMAT_IDC_MONOCHROME;
   CHECK(!run_base(&b, 0u, true, 0, 1u, 16u, 0u, &pic, &qm, slices),
         "4:0:0 was accepted");
   CHECK(strstr(b.why, "chroma_format_idc") != NULL,
         "4:0:0: reason is \"%s\"", b.why);

   base_init(&b);
   b.sps.chroma_format_idc = STD_VIDEO_H265_CHROMA_FORMAT_IDC_422;
   CHECK(!run_base(&b, 0u, true, 0, 1u, 16u, 0u, &pic, &qm, slices),
         "4:2:2 was accepted");
   CHECK(strstr(b.why, "chroma_format_idc") != NULL,
         "4:2:2: reason is \"%s\"", b.why);

   base_init(&b);
   b.sps.chroma_format_idc = STD_VIDEO_H265_CHROMA_FORMAT_IDC_444;
   CHECK(!run_base(&b, 0u, true, 0, 1u, 16u, 0u, &pic, &qm, slices),
         "4:4:4 was accepted");
   CHECK(strstr(b.why, "chroma_format_idc") != NULL,
         "4:4:4: reason is \"%s\"", b.why);

   base_init(&b);
   b.sps.chroma_format_idc = STD_VIDEO_H265_CHROMA_FORMAT_IDC_INVALID;
   CHECK(!run_base(&b, 0u, true, 0, 1u, 16u, 0u, &pic, &qm, slices),
         "the invalid chroma format was accepted");
   CHECK(strstr(b.why, "chroma_format_idc") != NULL,
         "invalid chroma format: reason is \"%s\"", b.why);

   /* 分开的色度平面（4:4:4 的附属标志）：拒绝并写原因。 */
   base_init(&b);
   b.sps.flags.separate_colour_plane_flag = 1u;
   CHECK(!run_base(&b, 0u, true, 0, 1u, 16u, 0u, &pic, &qm, slices),
         "separate colour planes were accepted");
   CHECK(strstr(b.why, "separate_colour_plane_flag") != NULL,
         "separate colour planes: reason is \"%s\"", b.why);

   /* 位深与会话不符：8 位会话收到 9 位，10 位会话收到 8 位；两个色度位深不等。 */
   base_init(&b);
   b.sps.bit_depth_luma_minus8 = 1u;
   b.sps.bit_depth_chroma_minus8 = 1u;
   CHECK(!run_base(&b, 0u, true, 0, 1u, 16u, 0u, &pic, &qm, slices),
         "9-bit in an 8-bit session was accepted");
   CHECK(strstr(b.why, "bit_depth_luma_minus8") != NULL,
         "9-bit: reason is \"%s\"", b.why);

   base_init(&b);
   b.sps.bit_depth_luma_minus8 = 0u;
   b.sps.bit_depth_chroma_minus8 = 0u;
   CHECK(!run_base(&b, 0u, true, 0, 1u, 16u, 2u, &pic, &qm, slices),
         "8-bit in a 10-bit session was accepted");
   CHECK(strstr(b.why, "bit_depth_luma_minus8") != NULL,
         "8-bit in a 10-bit session: reason is \"%s\"", b.why);

   base_init(&b);
   b.sps.bit_depth_luma_minus8 = 0u;
   b.sps.bit_depth_chroma_minus8 = 2u;
   CHECK(!run_base(&b, 0u, true, 0, 1u, 16u, 0u, &pic, &qm, slices),
         "mixed bit depths were accepted");
   CHECK(strstr(b.why, "bit_depth") != NULL,
         "mixed bit depths: reason is \"%s\"", b.why);

   /* 三个 SPS 扩展标志。 */
   base_init(&b);
   b.sps.flags.sps_range_extension_flag = 1u;
   CHECK(!run_base(&b, 0u, true, 0, 1u, 16u, 0u, &pic, &qm, slices),
         "the range extension was accepted");
   CHECK(strstr(b.why, "range_extension") != NULL,
         "range extension: reason is \"%s\"", b.why);

   base_init(&b);
   b.sps.flags.sps_scc_extension_flag = 1u;
   CHECK(!run_base(&b, 0u, true, 0, 1u, 16u, 0u, &pic, &qm, slices),
         "the SCC extension was accepted");
   CHECK(strstr(b.why, "scc_extension") != NULL,
         "SCC extension: reason is \"%s\"", b.why);

   base_init(&b);
   b.sps.flags.palette_mode_enabled_flag = 1u;
   CHECK(!run_base(&b, 0u, true, 0, 1u, 16u, 0u, &pic, &qm, slices),
         "palette mode was accepted");
   CHECK(strstr(b.why, "palette_mode_enabled_flag") != NULL,
         "palette mode: reason is \"%s\"", b.why);

   base_init(&b);
   b.sps.flags.sps_palette_predictor_initializers_present_flag = 1u;
   CHECK(!run_base(&b, 0u, true, 0, 1u, 16u, 0u, &pic, &qm, slices),
         "palette predictor initialisers were accepted");
   CHECK(strstr(b.why, "palette_predictor") != NULL,
         "palette initialisers: reason is \"%s\"", b.why);

   /* 子层数与 DPB 管理：7 个子层越界，缺 pDecPicBufMgr。 */
   base_init(&b);
   b.sps.sps_max_sub_layers_minus1 = STD_VIDEO_H265_SUBLAYERS_LIST_SIZE;
   CHECK(!run_base(&b, 0u, true, 0, 1u, 16u, 0u, &pic, &qm, slices),
         "7 sub-layers were accepted");
   CHECK(strstr(b.why, "sps_max_sub_layers_minus1") != NULL,
         "7 sub-layers: reason is \"%s\"", b.why);

   base_init(&b);
   b.sps.pDecPicBufMgr = NULL;
   CHECK(!run_base(&b, 0u, true, 0, 1u, 16u, 0u, &pic, &qm, slices),
         "an SPS without a DPB manager was accepted");
   CHECK(strstr(b.why, "pDecPicBufMgr") != NULL,
         "no DPB manager: reason is \"%s\"", b.why);

   /* 缩放表（H.265 规范 7.3.2.2.1）：SPS 打开缩放表但 sps_scaling_list_data_present_flag
    * 为 0 时用缺省表，pScalingLists 可以为空（slist 段修前按 enabled 要求指针，误拒）；
    * data_present 为 1 时表必须带上。PPS 的 pps_scaling_list_data_present_flag 同一
    * 语义。这一条是录制时的参数集核对（panvk_video_h265_scaling_lists_ok）。 */
   base_init(&b);
   b.sps.flags.scaling_list_enabled_flag = 1u;
   b.sps.flags.sps_scaling_list_data_present_flag = 0u;
   b.sps.pScalingLists = NULL;
   b.pps.pScalingLists = NULL;
   CHECK(panvk_video_h265_scaling_lists_ok(&b.sps, &b.pps),
         "enabled scaling list without data present is refused");

   base_init(&b);
   b.sps.flags.scaling_list_enabled_flag = 1u;
   b.sps.flags.sps_scaling_list_data_present_flag = 1u;
   b.sps.pScalingLists = NULL;
   b.pps.pScalingLists = NULL;
   CHECK(!panvk_video_h265_scaling_lists_ok(&b.sps, &b.pps),
         "SPS scaling list data present without lists was accepted");

   base_init(&b);
   b.sps.flags.scaling_list_enabled_flag = 0u;
   b.sps.flags.sps_scaling_list_data_present_flag = 0u;
   b.sps.pScalingLists = NULL;
   b.pps.pScalingLists = NULL;
   CHECK(panvk_video_h265_scaling_lists_ok(&b.sps, &b.pps),
         "disabled scaling list is refused");

   base_init(&b);
   b.sps.flags.scaling_list_enabled_flag = 1u;
   b.sps.flags.sps_scaling_list_data_present_flag = 0u;
   b.pps.flags.pps_scaling_list_data_present_flag = 1u;
   b.pps.pScalingLists = NULL;
   CHECK(!panvk_video_h265_scaling_lists_ok(&b.sps, &b.pps),
         "PPS scaling list data present without lists was accepted");

   /* 槽号：maxDpbSlots 为 0（无 setup 槽的全帧内流放行，有 setup 槽由 setup 槽
    * 范围核对拒绝）；setup 槽越界；参考槽越界；16 项超过 15。 */
   base_init(&b);
   {
      struct panvk_video_h265_input in;

      memset(&in, 0, sizeof(in));
      in.pic_info = &b.pic;
      in.sps = &b.sps;
      in.pps = &b.pps;
      in.max_dpb_slots = 0u;
      in.has_setup = false;
      in.setup_slot = 0;
      in.slice_count = 1u;
      in.slice_offsets = b.offsets;
      in.stream_bytes = 16u;
      memset(&pic, 0, sizeof(pic));
      CHECK(panvk_video_h265_translate(&in, &pic, NULL, slices, b.why,
                                       sizeof(b.why)),
            "maxDpbSlots 0 without setup was refused: %s", b.why);

      in.has_setup = true;
      in.setup_slot = 0;
      memset(&pic, 0, sizeof(pic));
      CHECK(!panvk_video_h265_translate(&in, &pic, NULL, slices, b.why,
                                        sizeof(b.why)),
            "maxDpbSlots 0 with a setup slot was accepted");
      CHECK(strstr(b.why, "slotIndex") != NULL,
            "maxDpbSlots 0 with a setup slot: reason is \"%s\"", b.why);
   }

   base_init(&b);
   CHECK(!run_base(&b, 0u, true, 17, 1u, 16u, 0u, &pic, &qm, slices),
         "a setup slot outside [0,17) was accepted");
   CHECK(strstr(b.why, "slotIndex") != NULL,
         "setup slot 17: reason is \"%s\"", b.why);

   base_init(&b);
   b.slot_index[0] = 17;
   CHECK(!run_base(&b, 1u, true, 0, 1u, 16u, 0u, &pic, &qm, slices),
         "a reference slot outside [0,17) was accepted");
   CHECK(strstr(b.why, "slotIndex") != NULL,
         "reference slot 17: reason is \"%s\"", b.why);

   base_init(&b);
   CHECK(!run_base(&b, 16u, true, 0, 1u, 16u, 0u, &pic, &qm, slices),
         "16 references were accepted");
   CHECK(strstr(b.why, "referenceSlotCount") != NULL,
         "16 references: reason is \"%s\"", b.why);

   /* 片表：片数为 0、范围 0、偏移不递增、起点等于范围。 */
   base_init(&b);
   CHECK(!run_base(&b, 0u, true, 0, 0u, 16u, 0u, &pic, &qm, slices),
         "a frame without slices was accepted");
   CHECK(strstr(b.why, "sliceSegmentCount") != NULL,
         "no slices: reason is \"%s\"", b.why);

   base_init(&b);
   CHECK(!run_base(&b, 0u, true, 0, 1u, 0u, 0u, &pic, &qm, slices),
         "a zero-length bitstream range was accepted");
   CHECK(strstr(b.why, "srcBufferRange") != NULL,
         "zero range: reason is \"%s\"", b.why);

   base_init(&b);
   b.offsets[1] = 0u;
   CHECK(!run_base(&b, 0u, true, 0, 2u, 100u, 0u, &pic, &qm, slices),
         "duplicate slice offsets were accepted");
   CHECK(strstr(b.why, "not after the previous start") != NULL,
         "duplicate offsets: reason is \"%s\"", b.why);

   base_init(&b);
   b.offsets[0] = 100u;
   CHECK(!run_base(&b, 0u, true, 0, 1u, 100u, 0u, &pic, &qm, slices),
         "a slice starting at the range end was accepted");
   CHECK(strstr(b.why, "at or past the bitstream range") != NULL,
         "slice at the range end: reason is \"%s\"", b.why);

   /* tile：列数 21、行数 23 越界（容量是 20 列、22 行）；非均匀的前几列超过整幅
    * CTB 数。 */
   base_init(&b);
   b.pps.flags.tiles_enabled_flag = 1u;
   b.pps.flags.uniform_spacing_flag = 1u;
   b.pps.num_tile_columns_minus1 = 20u;
   CHECK(!run_base(&b, 0u, true, 0, 1u, 16u, 0u, &pic, &qm, slices),
         "21 tile columns were accepted");
   CHECK(strstr(b.why, "num_tile_columns_minus1") != NULL,
         "21 tile columns: reason is \"%s\"", b.why);

   base_init(&b);
   b.pps.flags.tiles_enabled_flag = 1u;
   b.pps.flags.uniform_spacing_flag = 1u;
   b.pps.num_tile_rows_minus1 = 22u;
   CHECK(!run_base(&b, 0u, true, 0, 1u, 16u, 0u, &pic, &qm, slices),
         "23 tile rows were accepted");
   CHECK(strstr(b.why, "num_tile_rows_minus1") != NULL,
         "23 tile rows: reason is \"%s\"", b.why);

   base_init(&b);
   b.pps.flags.tiles_enabled_flag = 1u;
   b.pps.flags.uniform_spacing_flag = 0u;
   b.pps.num_tile_columns_minus1 = 1u;
   b.pps.column_width_minus1[0] = 11u; /* 12 个 CTB > 整幅的 10 列 */
   CHECK(!run_base(&b, 0u, true, 0, 1u, 16u, 0u, &pic, &qm, slices),
         "tile columns wider than the picture were accepted");
   CHECK(strstr(b.why, "column_width_minus1") != NULL,
         "tile columns too wide: reason is \"%s\"", b.why);
}

/* ------------------------------------------------------------------ */
/* 入口                                                                 */
/* ------------------------------------------------------------------ */

int
main(void)
{
   test_vectors();
   test_probe_vectors();
   test_frame_size();
   test_bitfields();
   test_reference_indexes();
   test_slices();
   test_scaling();
   test_tiles();
   test_idr_then_p();
   test_rejections();

   if (failures != 0) {
      printf("panvk_video_h265: %d of %d checks failed\n", failures, checks);
      return 1;
   }

   printf("panvk_video_h265: all checks passed\n");
   return 0;
}
