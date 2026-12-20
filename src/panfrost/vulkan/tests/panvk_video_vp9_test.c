/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VP9 换算的纯函数单测（panvk_video_vp9.c 的 panvk_video_vp9_translate）。
 *
 * 输入用真实值：
 *   1. 往返：vcodec_vp9_vectors_data.h 的三段（vp9-conf-lf-deltas 352×240 32 帧、
 *      vp9-conf-size-66x66 66×66 11 帧、vp9-conf-10bit-yuv420 160×90 11 帧）的每一帧。
 *      单测把每帧的 DXVA_PicParams_VP9 与 DXVA_Slice_VPx_Short 逐字段反填成 StdVideo
 *      （图像信息、pColorConfig、pLoopFilter、pSegmentation、参考名槽号、三个偏移与
 *      参考槽的编码宽高），经本函数换回后逐字段相同。DXVA 结构与码流长度都是探针在
 *      寄存器库上出表的真实帧（数据文件头写明来源与生成命令）。
 *      例外字段（只这几项不比，逐项写明）：
 *        - StatusReportFeedbackNumber：向量里逐帧递增（1、2、3……，探针的 dump 生成器
 *          写的是提交计数），本函数恒写 1，该值不进寄存器库。
 *        - ref_frame_map 的槽次序与 ref_frame_coded_width/height 的排布：Vulkan 只给
 *          三个参考名各自的槽号，不给码流里 ref_frame_idx（8 槽池的缓冲下标），本函数
 *          按名次序把三项参考放进前三槽（文件头的"参考"一段）。单测先核"每个参考名
 *          的槽号与宽高"的语义（在向量的表里按表面号找尺寸），再把两边的这张表清零后
 *          逐字节比较其余字段。
 *        - stVP9Segments.pred_probs：temporal_update 为 0 时本函数写 255（dxva2_vp9.c
 *          同一写法；此时硬件不做时间预测），向量的值不参与计算，单测两边都归一到 255
 *          再比较。
 *   2. 四例偏移按片头字段逐项算出：
 *      (0,18,135,30000) 收、(32,50,50,900) 收（first_partition_size 为 0）、
 *      (20,18,135,900) 拒、(0,18,900,900) 拒；另核片控制的位置与长度从非压缩头起。
 *   3. 参考槽 -1：referenceNameSlotIndices 的负值写无效号 0xFF，ref_frame_map 的对应
 *      槽同样无效（宽高 0）；没有 pSetupReferenceSlot 时当前图像的表面号取 maxDpbSlots。
 *   4. 分段的四种功能（update_map、temporal_update、abs_or_delta、FeatureEnabled 的四个
 *      使能位）与 error_resilient_mode、帧内帧、仅帧内帧。三段真实向量没有打开分段的帧
 *      （数据文件里 stVP9Segments.wSegmentInfoFlags 全 0），这一项用 DXVA 的位布局构造
 *      取值（表项取可区分的数，含负的 feature_data），逐位核对换算结果。
 *   5. 改尺寸（IDR→P）两帧：取 libvpx 的 vp9 resize 样例（vp90-2-05-resize.ivf）
 *      里第 0 帧（关键帧 352×288，无参考）与第 3 帧（帧间帧，显式尺寸 282×173，三个
 *      found_ref 都为 0，参考名槽号对 352×288 的关键帧）。帧尺寸、帧型、参考名槽号、
 *      两个头的大小（18/65 与 19/3）都由按 FFmpeg vp9.c 口径重算的帧头得到
 *      （非压缩头 18 与 19 字节，首分区 65 与 3 字节）。本帧的
 *      ref_frame_coded_width/height 是 352/288，width/height 是 282/173，参考缩放由
 *      公共层按槽记入时的宽高算。
 *   6. 拒绝：色度不是 4:2:0、12 位、profile 与会话不符（1、3 与"未定"）、位深与会话
 *      不符、帧型与插值滤波的"未定"取值、frame_context_idx/reset_frame_context 越界、
 *      缺 pColorConfig/pLoopFilter、打开分段但没有表、槽号越界、参考名不在
 *      pReferenceSlots、参考多于 3 项、三个偏移乱序/到范围末尾/非压缩头为 0/头大小超过
 *      16 位、码流范围为 0。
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

#include "rockchip/vcodec/vcodec_vp9_vectors_data.h"

#include "vk_video.h"

/* ------------------------------------------------------------------ */
/* 被单测的接口（与 panvk_video_vp9.c 的同一份）                        */
/* ------------------------------------------------------------------ */

struct panvk_video_vp9_slot {
   int32_t slot_index;
   bool has_picture;
   uint32_t coded_width;
   uint32_t coded_height;
};

struct panvk_video_vp9_input {
   const StdVideoDecodeVP9PictureInfo *pic_info;
   uint32_t width;
   uint32_t height;
   uint32_t max_dpb_slots;
   bool has_setup;
   int32_t setup_slot;
   uint32_t ref_count;
   const struct panvk_video_vp9_slot *refs;
   int32_t ref_slots[STD_VIDEO_VP9_REFS_PER_FRAME];
   uint32_t uncompressed_header_offset;
   uint32_t compressed_header_offset;
   uint32_t tiles_offset;
   uint32_t stream_bytes;
   uint32_t expected_profile;
   uint32_t expected_bit_depth;
};

bool
panvk_video_vp9_translate(const struct panvk_video_vp9_input *in,
                          DXVA_PicParams_VP9 *pic,
                          DXVA_Slice_VPx_Short *slice,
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

#define VP9_MAX_DPB_SLOTS 9u

/* ------------------------------------------------------------------ */
/* 反填：DXVA → StdVideo                                               */
/* ------------------------------------------------------------------ */

/* 一帧反填要用的存放区。指针字段指向本结构自己的成员，因此 rf 只能按地址使用，
 * 不能拷贝。 */
struct rf {
   StdVideoDecodeVP9PictureInfo pic;
   StdVideoVP9ColorConfig color;
   StdVideoVP9LoopFilter loop;
   StdVideoVP9Segmentation seg;
   struct panvk_video_vp9_slot slots[STD_VIDEO_VP9_REFS_PER_FRAME];
   uint32_t slot_count;
   int32_t ref_slots[STD_VIDEO_VP9_REFS_PER_FRAME];
   bool has_setup;
   int32_t setup_slot;
   uint32_t width;
   uint32_t height;
   uint32_t unc_offset;
   uint32_t comp_offset;
   uint32_t tiles_offset;
   uint32_t stream_bytes;
   uint32_t profile;
   uint32_t bit_depth;
};

/* DXVA 图像项是否无效（Index7Bits 为 127；向量写 0x7F、本函数写 0xFF，都按它判）。 */
static bool
entry_invalid(const DXVA_PicEntry_VPx *e)
{
   return e->Index7Bits == 0x7Fu;
}

/* 在图像参数的 ref_frame_map 里按表面号找编码宽高（公共层的做法：同一表面占多槽
 * 时取任一）。找到返回 true 并写宽高。 */
static bool
slot_size_in_map(const DXVA_PicParams_VP9 *pic, uint32_t surface,
                 uint32_t *width, uint32_t *height)
{
   for (uint32_t j = 0; j < STD_VIDEO_VP9_NUM_REF_FRAMES; j++) {
      if (entry_invalid(&pic->ref_frame_map[j]))
         continue;
      if ((uint32_t)pic->ref_frame_map[j].Index7Bits == surface) {
         *width = pic->ref_frame_coded_width[j];
         *height = pic->ref_frame_coded_height[j];
         return true;
      }
   }

   return false;
}

/* 把一帧的 DXVA 结构反填成 StdVideo。反填覆盖本函数读的每个字段；DXVA 结构里没有
 * 对应 StdVideo 来源的项（保留字段）在这里先核对。规则（与 panvk_video_vp9_translate
 * 的注释逐项对应）：
 *   - wFormatAndPictureInfoFlags 逐位拆回图像信息、彩色配置与分段使能；
 *   - pLoopFilter 从滤波器等级、两个偏置表与 wControlInfoFlags 拆回；
 *   - pSegmentation 从 stVP9Segments 拆回（temporal_update 为 0 时 pred_probs 的
 *     255 归一化由比较函数做）；
 *   - 三个偏移：uncompressedHeaderOffset 取片控制的位置（真实向量是 0），
 *     compressedHeaderOffset 与 tilesOffset 由两个头大小往后加；
 *   - 参考名槽号取 frame_refs[i] 的低 7 位（无效取 -1），参考的编码宽高在
 *     ref_frame_map 里按同一表面号找；CurrPic 的低 7 位作 setup 槽号。 */
static void
rf_from_dxva(struct rf *rf, const DXVA_PicParams_VP9 *pic,
             const DXVA_Slice_VPx_Short *slice, uint32_t stream_bytes)
{
   const uint16_t wf = pic->wFormatAndPictureInfoFlags;
   const uint8_t ctrl = pic->wControlInfoFlags;
   const uint8_t segf = pic->stVP9Segments.wSegmentInfoFlags;
   uint32_t i;

   memset(rf, 0, sizeof(*rf));

   rf->profile = pic->profile;
   rf->bit_depth = (uint32_t)pic->BitDepthMinus8Luma + 8u;
   rf->width = pic->width;
   rf->height = pic->height;
   rf->stream_bytes = stream_bytes;

   rf->color.flags.color_range = 0;
   rf->color.BitDepth = pic->BitDepthMinus8Luma + 8u;
   rf->color.subsampling_x = (uint8_t)((wf >> 3) & 1u);
   rf->color.subsampling_y = (uint8_t)((wf >> 4) & 1u);
   rf->color.color_space = STD_VIDEO_VP9_COLOR_SPACE_UNKNOWN;

   rf->loop.flags.loop_filter_delta_enabled = ctrl & 1u;
   rf->loop.flags.loop_filter_delta_update = (ctrl >> 1) & 1u;
   rf->loop.loop_filter_level = (uint8_t)pic->filter_level;
   rf->loop.loop_filter_sharpness = (uint8_t)pic->sharpness_level;
   for (i = 0; i < 4u; i++)
      rf->loop.loop_filter_ref_deltas[i] = (int8_t)pic->ref_deltas[i];
   for (i = 0; i < 2u; i++)
      rf->loop.loop_filter_mode_deltas[i] = (int8_t)pic->mode_deltas[i];

   rf->seg.flags.segmentation_update_map = (segf >> 1) & 1u;
   rf->seg.flags.segmentation_temporal_update = (segf >> 2) & 1u;
   rf->seg.flags.segmentation_update_data = 0;
   rf->seg.flags.segmentation_abs_or_delta_update = (segf >> 3) & 1u;
   memcpy(rf->seg.segmentation_tree_probs, pic->stVP9Segments.tree_probs,
          sizeof(rf->seg.segmentation_tree_probs));
   memcpy(rf->seg.segmentation_pred_prob, pic->stVP9Segments.pred_probs,
          sizeof(rf->seg.segmentation_pred_prob));
   for (i = 0; i < STD_VIDEO_VP9_MAX_SEGMENTS; i++) {
      rf->seg.FeatureEnabled[i] = pic->stVP9Segments.feature_mask[i];
      for (uint32_t j = 0; j < STD_VIDEO_VP9_SEG_LVL_MAX; j++)
         rf->seg.FeatureData[i][j] = pic->stVP9Segments.feature_data[i][j];
   }

   rf->pic.flags.error_resilient_mode = (wf >> 2) & 1u;
   rf->pic.flags.intra_only = (wf >> 8) & 1u;
   rf->pic.flags.allow_high_precision_mv = (wf >> 13) & 1u;
   rf->pic.flags.refresh_frame_context = (wf >> 6) & 1u;
   rf->pic.flags.frame_parallel_decoding_mode = (wf >> 7) & 1u;
   rf->pic.flags.segmentation_enabled = segf & 1u;
   rf->pic.flags.show_frame = (wf >> 1) & 1u;
   rf->pic.flags.UsePrevFrameMvs = (ctrl >> 2) & 1u;
   rf->pic.profile = (StdVideoVP9Profile)pic->profile;
   rf->pic.frame_type = (StdVideoVP9FrameType)(wf & 1u);
   rf->pic.frame_context_idx = (wf >> 9) & 3u;
   rf->pic.reset_frame_context = (wf >> 11) & 3u;
   rf->pic.refresh_frame_flags = (wf & 1u) ? 0xFFu : 0x00u;
   rf->pic.interpolation_filter = (StdVideoVP9InterpolationFilter)pic->interp_filter;
   rf->pic.base_q_idx = (uint8_t)pic->base_qindex;
   rf->pic.delta_q_y_dc = (int8_t)pic->y_dc_delta_q;
   rf->pic.delta_q_uv_dc = (int8_t)pic->uv_dc_delta_q;
   rf->pic.delta_q_uv_ac = (int8_t)pic->uv_ac_delta_q;
   rf->pic.tile_cols_log2 = pic->log2_tile_cols;
   rf->pic.tile_rows_log2 = pic->log2_tile_rows;
   rf->pic.pColorConfig = &rf->color;
   rf->pic.pLoopFilter = &rf->loop;
   rf->pic.pSegmentation = rf->pic.flags.segmentation_enabled ? &rf->seg : NULL;

   rf->pic.ref_frame_sign_bias_mask = 0;
   for (i = 1; i <= 3u; i++)
      rf->pic.ref_frame_sign_bias_mask |=
         (uint8_t)((pic->ref_frame_sign_bias[i] != 0) << i);

   /* 槽表：三个参考名的表面号去重后各一项，宽高在 ref_frame_map 里按同一表面号
    * 找（公共层的做法）；名字无效（Index7Bits 为 127）时对应槽号写 -1。 */
   rf->slot_count = 0;
   for (i = 0; i < STD_VIDEO_VP9_REFS_PER_FRAME; i++) {
      uint32_t w = 0, h = 0, j;
      bool dup = false;

      if (entry_invalid(&pic->frame_refs[i])) {
         rf->ref_slots[i] = -1;
         continue;
      }
      rf->ref_slots[i] = (int32_t)pic->frame_refs[i].Index7Bits;
      for (j = 0; j < rf->slot_count; j++) {
         if (rf->slots[j].slot_index == rf->ref_slots[i])
            dup = true;
      }
      if (dup)
         continue;
      rf->slots[rf->slot_count].slot_index = rf->ref_slots[i];
      rf->slots[rf->slot_count].has_picture =
         slot_size_in_map(pic, (uint32_t)rf->ref_slots[i], &w, &h);
      rf->slots[rf->slot_count].coded_width = w;
      rf->slots[rf->slot_count].coded_height = h;
      rf->slot_count++;
   }

   rf->has_setup = true;
   rf->setup_slot = (int32_t)pic->CurrPic.Index7Bits;
   rf->width = pic->width;
   rf->height = pic->height;

   rf->unc_offset = slice->BSNALunitDataLocation;
   rf->comp_offset = rf->unc_offset + pic->uncompressed_header_size_byte_aligned;
   rf->tiles_offset = rf->comp_offset + pic->first_partition_size;
}

/* 比较图像参数：先核参考表的语义（每个参考名的表面号与宽高、其余槽无效），再把
 * 文件头列出的三项例外归一到同一值后逐字节比较。 */
static void
compare_pic(const DXVA_PicParams_VP9 *want, const DXVA_PicParams_VP9 *got,
            uint32_t stream_bytes, const char *what)
{
   DXVA_PicParams_VP9 a = *want;
   DXVA_PicParams_VP9 b = *got;
   uint32_t i;

   for (i = 0; i < STD_VIDEO_VP9_REFS_PER_FRAME; i++) {
      const uint32_t surface = want->frame_refs[i].Index7Bits;
      uint32_t w = 0, h = 0;

      CHECK((uint32_t)got->frame_refs[i].Index7Bits == surface,
            "%s: frame_refs[%u] is 0x%02x, want 0x%02x", what, (unsigned)i,
            (unsigned)got->frame_refs[i].bPicEntry, (unsigned)surface);
      if (surface == 127u) {
         CHECK(entry_invalid(&got->ref_frame_map[i]) &&
                  got->ref_frame_coded_width[i] == 0u &&
                  got->ref_frame_coded_height[i] == 0u,
               "%s: map[%u] is not invalid for a missing reference name %u",
               what, (unsigned)i, (unsigned)i);
         continue;
      }
      CHECK(slot_size_in_map(want, surface, &w, &h),
            "%s: the vector's ref_frame_map has no surface %u", what,
            (unsigned)surface);
      CHECK((uint32_t)got->ref_frame_map[i].Index7Bits == surface &&
               !entry_invalid(&got->ref_frame_map[i]),
            "%s: map[%u] is 0x%02x, want surface %u", what, (unsigned)i,
            (unsigned)got->ref_frame_map[i].bPicEntry, (unsigned)surface);
      CHECK(got->ref_frame_coded_width[i] == w &&
               got->ref_frame_coded_height[i] == h,
            "%s: map[%u] sizes are %u×%u, want %u×%u", what, (unsigned)i,
            (unsigned)got->ref_frame_coded_width[i],
            (unsigned)got->ref_frame_coded_height[i], (unsigned)w,
            (unsigned)h);
   }
   for (i = STD_VIDEO_VP9_REFS_PER_FRAME; i < STD_VIDEO_VP9_NUM_REF_FRAMES; i++) {
      CHECK(entry_invalid(&got->ref_frame_map[i]) &&
               got->ref_frame_coded_width[i] == 0u &&
               got->ref_frame_coded_height[i] == 0u,
            "%s: map[%u] is not invalid", what, (unsigned)i);
   }

   /* 例外字段归一。 */
   a.StatusReportFeedbackNumber = 0;
   b.StatusReportFeedbackNumber = 0;
   if (!(a.stVP9Segments.wSegmentInfoFlags & 0x4u))
      memset(a.stVP9Segments.pred_probs, 255,
             sizeof(a.stVP9Segments.pred_probs));
   if (!(b.stVP9Segments.wSegmentInfoFlags & 0x4u))
      memset(b.stVP9Segments.pred_probs, 255,
             sizeof(b.stVP9Segments.pred_probs));
   for (i = 0; i < STD_VIDEO_VP9_NUM_REF_FRAMES; i++) {
      if (entry_invalid(&a.ref_frame_map[i]))
         a.ref_frame_map[i].bPicEntry = 0xFFu;
      if (entry_invalid(&b.ref_frame_map[i]))
         b.ref_frame_map[i].bPicEntry = 0xFFu;
   }
   for (i = 0; i < STD_VIDEO_VP9_REFS_PER_FRAME; i++) {
      if (entry_invalid(&a.frame_refs[i]))
         a.frame_refs[i].bPicEntry = 0xFFu;
      if (entry_invalid(&b.frame_refs[i]))
         b.frame_refs[i].bPicEntry = 0xFFu;
   }
   memset(a.ref_frame_map, 0, sizeof(a.ref_frame_map));
   memset(b.ref_frame_map, 0, sizeof(b.ref_frame_map));
   memset(a.ref_frame_coded_width, 0, sizeof(a.ref_frame_coded_width));
   memset(b.ref_frame_coded_width, 0, sizeof(b.ref_frame_coded_width));
   memset(a.ref_frame_coded_height, 0, sizeof(a.ref_frame_coded_height));
   memset(b.ref_frame_coded_height, 0, sizeof(b.ref_frame_coded_height));

   CHECK(memcmp(&a, &b, sizeof(a)) == 0,
         "%s: the picture parameters differ (flags want 0x%04x got 0x%04x, "
         "CurrPic want 0x%02x got 0x%02x, sizes want %u×%u got %u×%u)",
         what, (unsigned)want->wFormatAndPictureInfoFlags,
         (unsigned)got->wFormatAndPictureInfoFlags,
         (unsigned)want->CurrPic.bPicEntry, (unsigned)got->CurrPic.bPicEntry,
         (unsigned)want->width, (unsigned)want->height, (unsigned)got->width,
         (unsigned)got->height);

   (void)stream_bytes;
}

static void
compare_slice(const DXVA_Slice_VPx_Short *want,
              const DXVA_Slice_VPx_Short *got, const char *what)
{
   CHECK(want->BSNALunitDataLocation == got->BSNALunitDataLocation &&
            want->SliceBytesInBuffer == got->SliceBytesInBuffer &&
            want->wBadSliceChopping == got->wBadSliceChopping,
         "%s: slice want (location %u size %u chop %u) got (%u %u %u)", what,
         (unsigned)want->BSNALunitDataLocation,
         (unsigned)want->SliceBytesInBuffer, (unsigned)want->wBadSliceChopping,
         (unsigned)got->BSNALunitDataLocation, (unsigned)got->SliceBytesInBuffer,
         (unsigned)got->wBadSliceChopping);
}

/* 一帧反填后经换算函数换回，再与真实 DXVA 结构逐项核对。 */
static void
roundtrip_frame(const struct rf *rf, const DXVA_PicParams_VP9 *want_pic,
                const DXVA_Slice_VPx_Short *want_slice, const char *what)
{
   struct panvk_video_vp9_input in;
   DXVA_PicParams_VP9 pic;
   DXVA_Slice_VPx_Short slice;
   char why[160] = "";

   memset(&in, 0, sizeof(in));
   in.pic_info = &rf->pic;
   in.width = rf->width;
   in.height = rf->height;
   in.max_dpb_slots = VP9_MAX_DPB_SLOTS;
   in.has_setup = rf->has_setup;
   in.setup_slot = rf->setup_slot;
   in.ref_count = rf->slot_count;
   in.refs = rf->slots;
   for (uint32_t i = 0; i < STD_VIDEO_VP9_REFS_PER_FRAME; i++)
      in.ref_slots[i] = rf->ref_slots[i];
   in.uncompressed_header_offset = rf->unc_offset;
   in.compressed_header_offset = rf->comp_offset;
   in.tiles_offset = rf->tiles_offset;
   in.stream_bytes = rf->stream_bytes;
   in.expected_profile = rf->profile;
   in.expected_bit_depth = rf->bit_depth;

   memset(&pic, 0, sizeof(pic));
   memset(&slice, 0, sizeof(slice));

   if (!panvk_video_vp9_translate(&in, &pic, &slice, why, sizeof(why))) {
      CHECK(false, "%s: the conversion refused the frame: %s", what, why);
      return;
   }

   compare_pic(want_pic, &pic, rf->stream_bytes, what);
   compare_slice(want_slice, &slice, what);
}

/* ------------------------------------------------------------------ */
/* 真实段                                                               */
/* ------------------------------------------------------------------ */

struct segment {
   const char *name;
   uint32_t profile;
   uint32_t bit_depth;
   const uint8_t *pic;
   const uint8_t *slices;
   const uint32_t *stream_bytes;
   uint32_t frames;
};

static void
test_vectors(void)
{
   static const struct segment segments[] = {
      { "vp9-conf-lf-deltas", 0u, 8u,
        &k_dump_vp9_conf_lf_deltas_pic[0][0],
        &k_dump_vp9_conf_lf_deltas_slice[0][0],
        k_dump_vp9_conf_lf_deltas_stream_bytes,
        32u },
      { "vp9-conf-size-66x66", 0u, 8u,
        &k_dump_vp9_conf_size_66x66_pic[0][0],
        &k_dump_vp9_conf_size_66x66_slice[0][0],
        k_dump_vp9_conf_size_66x66_stream_bytes,
        11u },
      { "vp9-conf-10bit-yuv420", 2u, 10u,
        &k_dump_vp9_conf_10bit_yuv420_pic[0][0],
        &k_dump_vp9_conf_10bit_yuv420_slice[0][0],
        k_dump_vp9_conf_10bit_yuv420_stream_bytes,
        11u },
   };

   for (uint32_t s = 0; s < (uint32_t)(sizeof(segments) / sizeof(segments[0])); s++) {
      const struct segment *seg = &segments[s];

      for (uint32_t f = 0; f < seg->frames; f++) {
         DXVA_PicParams_VP9 want_pic;
         DXVA_Slice_VPx_Short want_slice;
         struct rf rf;
         char what[96];

         memcpy(&want_pic, seg->pic + f * sizeof(want_pic), sizeof(want_pic));
         memcpy(&want_slice, seg->slices + f * sizeof(want_slice),
                sizeof(want_slice));
         snprintf(what, sizeof(what), "%s frame %u", seg->name, (unsigned)f);

         CHECK(want_pic.profile == seg->profile,
               "%s: the vector profile is %u", what,
               (unsigned)want_pic.profile);
         CHECK((uint32_t)want_pic.BitDepthMinus8Luma + 8u == seg->bit_depth,
               "%s: the vector bit depth is %u", what,
               (unsigned)want_pic.BitDepthMinus8Luma + 8u);

         rf_from_dxva(&rf, &want_pic, &want_slice, seg->stream_bytes[f]);
         CHECK(rf.comp_offset <= rf.tiles_offset &&
                  rf.tiles_offset < rf.stream_bytes,
               "%s: the vector offsets are %u/%u/%u in %u bytes", what,
               (unsigned)rf.unc_offset, (unsigned)rf.comp_offset,
               (unsigned)rf.tiles_offset, (unsigned)rf.stream_bytes);
         roundtrip_frame(&rf, &want_pic, &want_slice, what);
      }
   }
}

/* ------------------------------------------------------------------ */
/* 单个用例的公共构造                                                   */
/* ------------------------------------------------------------------ */

/* 一段真实帧（vp9-conf-lf-deltas 的第 0 帧）反填后的输入，供逐项用例改动。 */
static void
base_rf(struct rf *rf, DXVA_PicParams_VP9 *want_pic,
        DXVA_Slice_VPx_Short *want_slice)
{
   memcpy(want_pic, k_dump_vp9_conf_lf_deltas_pic[0], sizeof(*want_pic));
   memcpy(want_slice, k_dump_vp9_conf_lf_deltas_slice[0], sizeof(*want_slice));
   rf_from_dxva(rf, want_pic, want_slice,
                k_dump_vp9_conf_lf_deltas_stream_bytes[0]);
}

static void
base_input(const struct rf *rf, struct panvk_video_vp9_input *in)
{
   memset(in, 0, sizeof(*in));
   in->pic_info = &rf->pic;
   in->width = rf->width;
   in->height = rf->height;
   in->max_dpb_slots = VP9_MAX_DPB_SLOTS;
   in->has_setup = rf->has_setup;
   in->setup_slot = rf->setup_slot;
   in->ref_count = rf->slot_count;
   in->refs = rf->slots;
   for (uint32_t i = 0; i < STD_VIDEO_VP9_REFS_PER_FRAME; i++)
      in->ref_slots[i] = rf->ref_slots[i];
   in->uncompressed_header_offset = rf->unc_offset;
   in->compressed_header_offset = rf->comp_offset;
   in->tiles_offset = rf->tiles_offset;
   in->stream_bytes = rf->stream_bytes;
   in->expected_profile = rf->profile;
   in->expected_bit_depth = rf->bit_depth;
}

/* 运行一次换算并返回是否成功；why 带出原因。 */
static bool
run_translate(const struct panvk_video_vp9_input *in, DXVA_PicParams_VP9 *pic,
              DXVA_Slice_VPx_Short *slice, char *why, size_t why_size)
{
   memset(pic, 0, sizeof(*pic));
   memset(slice, 0, sizeof(*slice));
   return panvk_video_vp9_translate(in, pic, slice, why, why_size);
}

/* ------------------------------------------------------------------ */
/* 2. 三个偏移的四个例子                                                */
/* ------------------------------------------------------------------ */

static void
test_offsets(void)
{
   DXVA_PicParams_VP9 base_pic;
   DXVA_Slice_VPx_Short base_slice;
   struct rf rf;
   struct panvk_video_vp9_input in;
   DXVA_PicParams_VP9 pic;
   DXVA_Slice_VPx_Short slice;
   char why[160] = "";

   base_rf(&rf, &base_pic, &base_slice);

   /* (0, 18, 135, 30000)：收，非压缩头 18 字节、首分区 117 字节、片 30000 字节。 */
   base_input(&rf, &in);
   in.uncompressed_header_offset = 0;
   in.compressed_header_offset = 18;
   in.tiles_offset = 135;
   in.stream_bytes = 30000;
   CHECK(run_translate(&in, &pic, &slice, why, sizeof(why)),
         "(0,18,135,30000) was refused: %s", why);
   CHECK(pic.uncompressed_header_size_byte_aligned == 18u &&
            pic.first_partition_size == 117u,
         "the header sizes are %u/%u, want 18/117",
         (unsigned)pic.uncompressed_header_size_byte_aligned,
         (unsigned)pic.first_partition_size);
   CHECK(slice.BSNALunitDataLocation == 0u &&
            slice.SliceBytesInBuffer == 30000u,
         "the slice is (location %u size %u), want (0 30000)",
         (unsigned)slice.BSNALunitDataLocation,
         (unsigned)slice.SliceBytesInBuffer);

   /* (32, 50, 50, 900)：收，非压缩头 18 字节、首分区 0 字节、片 868 字节、位置 32。 */
   base_input(&rf, &in);
   in.uncompressed_header_offset = 32;
   in.compressed_header_offset = 50;
   in.tiles_offset = 50;
   in.stream_bytes = 900;
   why[0] = '\0';
   CHECK(run_translate(&in, &pic, &slice, why, sizeof(why)),
         "(32,50,50,900) was refused: %s", why);
   CHECK(pic.uncompressed_header_size_byte_aligned == 18u &&
            pic.first_partition_size == 0u,
         "the header sizes are %u/%u, want 18/0",
         (unsigned)pic.uncompressed_header_size_byte_aligned,
         (unsigned)pic.first_partition_size);
   CHECK(slice.BSNALunitDataLocation == 32u &&
            slice.SliceBytesInBuffer == 868u,
         "the slice is (location %u size %u), want (32 868)",
         (unsigned)slice.BSNALunitDataLocation,
         (unsigned)slice.SliceBytesInBuffer);

   /* (20, 18, 135, 900)：拒（非压缩头起点在压缩头之后）。 */
   base_input(&rf, &in);
   in.uncompressed_header_offset = 20;
   in.compressed_header_offset = 18;
   in.tiles_offset = 135;
   in.stream_bytes = 900;
   why[0] = '\0';
   CHECK(!run_translate(&in, &pic, &slice, why, sizeof(why)),
         "(20,18,135,900) was accepted");
   CHECK(why[0] != '\0', "(20,18,135,900): the refusal wrote no reason");

   /* (0, 18, 900, 900)：拒（瓦片起点到了范围末尾）。 */
   base_input(&rf, &in);
   in.uncompressed_header_offset = 0;
   in.compressed_header_offset = 18;
   in.tiles_offset = 900;
   in.stream_bytes = 900;
   why[0] = '\0';
   CHECK(!run_translate(&in, &pic, &slice, why, sizeof(why)),
         "(0,18,900,900) was accepted");
   CHECK(why[0] != '\0', "(0,18,900,900): the refusal wrote no reason");

   /* 非压缩头为 0（两个偏移相等）：拒（寄存器库拒绝 0 字节的非压缩头）。 */
   base_input(&rf, &in);
   in.uncompressed_header_offset = 0;
   in.compressed_header_offset = 0;
   in.tiles_offset = 100;
   in.stream_bytes = 900;
   why[0] = '\0';
   CHECK(!run_translate(&in, &pic, &slice, why, sizeof(why)),
         "an empty uncompressed header was accepted");

   /* 头大小超过 16 位：拒。 */
   base_input(&rf, &in);
   in.uncompressed_header_offset = 0;
   in.compressed_header_offset = 0x10000u;
   in.tiles_offset = 0x10000u + 1u;
   in.stream_bytes = 0x30000u;
   why[0] = '\0';
   CHECK(!run_translate(&in, &pic, &slice, why, sizeof(why)),
         "a 17-bit uncompressed header was accepted");

   /* 码流范围为 0：拒。 */
   base_input(&rf, &in);
   in.stream_bytes = 0;
   why[0] = '\0';
   CHECK(!run_translate(&in, &pic, &slice, why, sizeof(why)),
         "an empty bitstream range was accepted");
}

/* ------------------------------------------------------------------ */
/* 3. 参考槽与当前图像                                                 */
/* ------------------------------------------------------------------ */

static void
test_reference_slots(void)
{
   DXVA_PicParams_VP9 base_pic;
   DXVA_Slice_VPx_Short base_slice;
   struct rf rf;
   struct panvk_video_vp9_input in;
   DXVA_PicParams_VP9 pic;
   DXVA_Slice_VPx_Short slice;
   char why[160] = "";

   base_rf(&rf, &base_pic, &base_slice);

   /* 没有 setup 槽：当前图像的表面号取 maxDpbSlots（9），AssociatedFlag 为 0。 */
   base_input(&rf, &in);
   in.has_setup = false;
   in.setup_slot = 0;
   CHECK(run_translate(&in, &pic, &slice, why, sizeof(why)),
         "no-setup frame was refused: %s", why);
   CHECK(pic.CurrPic.Index7Bits == VP9_MAX_DPB_SLOTS &&
            pic.CurrPic.AssociatedFlag == 0,
         "CurrPic is 0x%02x, want surface %u with flag 0",
         (unsigned)pic.CurrPic.bPicEntry, (unsigned)VP9_MAX_DPB_SLOTS);

   /* setup 槽越界：拒。 */
   base_input(&rf, &in);
   in.setup_slot = (int32_t)VP9_MAX_DPB_SLOTS;
   why[0] = '\0';
   CHECK(!run_translate(&in, &pic, &slice, why, sizeof(why)),
         "setup slot 9 was accepted");

   /* 参考槽 -1：frame_refs 与 ref_frame_map 的对应项都是无效号，宽高 0；三个名字
    * 都无效时没有参考槽表。 */
   base_input(&rf, &in);
   in.ref_count = 0;
   in.refs = NULL;
   for (uint32_t i = 0; i < STD_VIDEO_VP9_REFS_PER_FRAME; i++)
      in.ref_slots[i] = -1;
   CHECK(run_translate(&in, &pic, &slice, why, sizeof(why)),
         "a frame with three missing references was refused: %s", why);
   for (uint32_t i = 0; i < STD_VIDEO_VP9_REFS_PER_FRAME; i++) {
      CHECK(pic.frame_refs[i].bPicEntry == 0xFFu,
            "frame_refs[%u] is 0x%02x, want 0xFF", (unsigned)i,
            (unsigned)pic.frame_refs[i].bPicEntry);
      CHECK(pic.ref_frame_map[i].bPicEntry == 0xFFu &&
               pic.ref_frame_coded_width[i] == 0u &&
               pic.ref_frame_coded_height[i] == 0u,
            "map[%u] is not invalid", (unsigned)i);
   }

   /* 参考名指向一个不在 pReferenceSlots 里的槽：拒（VUID 10809）。 */
   base_input(&rf, &in);
   in.ref_slots[0] = 5;
   why[0] = '\0';
   CHECK(!run_translate(&in, &pic, &slice, why, sizeof(why)),
         "a reference name for a slot outside pReferenceSlots was accepted");

   /* 参考槽的槽号越界：拒。 */
   base_input(&rf, &in);
   struct panvk_video_vp9_slot bad = { .slot_index = 9, .has_picture = true,
                                       .coded_width = 352, .coded_height = 240 };
   in.ref_count = 1;
   in.refs = &bad;
   for (uint32_t i = 0; i < STD_VIDEO_VP9_REFS_PER_FRAME; i++)
      in.ref_slots[i] = 9;
   why[0] = '\0';
   CHECK(!run_translate(&in, &pic, &slice, why, sizeof(why)),
         "a reference slot 9 was accepted");

   /* 参考多于三项：拒。 */
   base_input(&rf, &in);
   in.ref_count = 4;
   why[0] = '\0';
   CHECK(!run_translate(&in, &pic, &slice, why, sizeof(why)),
         "four reference slots were accepted");

   /* 命名的槽没有图像绑定：该参考按缺参考处理（map 无效），frame_refs 仍写槽号，
    * 跨帧层填当前帧并记缺失位图。 */
   base_input(&rf, &in);
   struct panvk_video_vp9_slot no_pic = {
      .slot_index = 0, .has_picture = false, .coded_width = 0, .coded_height = 0,
   };
   in.ref_count = 1;
   in.refs = &no_pic;
   in.ref_slots[0] = 0;
   CHECK(run_translate(&in, &pic, &slice, why, sizeof(why)),
         "a slot without a picture was refused: %s", why);
   CHECK(pic.frame_refs[0].Index7Bits == 0 &&
            pic.ref_frame_map[0].bPicEntry == 0xFFu,
         "the picture-less slot is (frame_refs 0x%02x map 0x%02x), want "
         "(surface 0 invalid map)",
         (unsigned)pic.frame_refs[0].bPicEntry,
         (unsigned)pic.ref_frame_map[0].bPicEntry);
}

/* ------------------------------------------------------------------ */
/* 4. 分段、容错、帧内与仅帧内                                         */
/* ------------------------------------------------------------------ */

static void
test_segmentation(void)
{
   DXVA_PicParams_VP9 base_pic;
   DXVA_Slice_VPx_Short base_slice;
   struct rf rf;
   struct panvk_video_vp9_input in;
   DXVA_PicParams_VP9 pic;
   DXVA_Slice_VPx_Short slice;
   char why[160] = "";

   base_rf(&rf, &base_pic, &base_slice);
   base_input(&rf, &in);

   /* 分段打开，四种功能都置：update_map、temporal_update、abs_or_delta，以及八个段
    * 的四个使能位与四个特征值。 */
   rf.pic.flags.segmentation_enabled = 1;
   rf.pic.pSegmentation = &rf.seg;
   rf.seg.flags.segmentation_update_map = 1;
   rf.seg.flags.segmentation_temporal_update = 1;
   rf.seg.flags.segmentation_update_data = 1;
   rf.seg.flags.segmentation_abs_or_delta_update = 1;
   for (uint32_t i = 0; i < STD_VIDEO_VP9_MAX_SEGMENTATION_TREE_PROBS; i++)
      rf.seg.segmentation_tree_probs[i] = (uint8_t)(200u - i);
   for (uint32_t i = 0; i < STD_VIDEO_VP9_MAX_SEGMENTATION_PRED_PROB; i++)
      rf.seg.segmentation_pred_prob[i] = (uint8_t)(180u - i);
   for (uint32_t i = 0; i < STD_VIDEO_VP9_MAX_SEGMENTS; i++) {
      rf.seg.FeatureEnabled[i] = (uint8_t)(0x0Fu & (0x0Fu >> (i & 3u)));
      for (uint32_t j = 0; j < STD_VIDEO_VP9_SEG_LVL_MAX; j++)
         rf.seg.FeatureData[i][j] = (int16_t)((int)i * 7 + (int)j - 20);
   }

   CHECK(run_translate(&in, &pic, &slice, why, sizeof(why)),
         "a segmented frame was refused: %s", why);
   CHECK(pic.stVP9Segments.wSegmentInfoFlags == 0x0Fu,
         "the segmentation flags are 0x%02x, want 0x0f",
         (unsigned)pic.stVP9Segments.wSegmentInfoFlags);
   for (uint32_t i = 0; i < STD_VIDEO_VP9_MAX_SEGMENTATION_TREE_PROBS; i++)
      CHECK(pic.stVP9Segments.tree_probs[i] == (uint8_t)(200u - i),
            "tree_probs[%u] is %u", (unsigned)i,
            (unsigned)pic.stVP9Segments.tree_probs[i]);
   for (uint32_t i = 0; i < STD_VIDEO_VP9_MAX_SEGMENTATION_PRED_PROB; i++)
      CHECK(pic.stVP9Segments.pred_probs[i] == (uint8_t)(180u - i),
            "pred_probs[%u] is %u", (unsigned)i,
            (unsigned)pic.stVP9Segments.pred_probs[i]);
   for (uint32_t i = 0; i < STD_VIDEO_VP9_MAX_SEGMENTS; i++) {
      CHECK(pic.stVP9Segments.feature_mask[i] ==
               (uint8_t)(0x0Fu & (0x0Fu >> (i & 3u))),
            "feature_mask[%u] is 0x%02x", (unsigned)i,
            (unsigned)pic.stVP9Segments.feature_mask[i]);
      for (uint32_t j = 0; j < STD_VIDEO_VP9_SEG_LVL_MAX; j++)
         CHECK(pic.stVP9Segments.feature_data[i][j] ==
                  (int16_t)((int)i * 7 + (int)j - 20),
               "feature_data[%u][%u] is %d", (unsigned)i, (unsigned)j,
               (int)pic.stVP9Segments.feature_data[i][j]);
   }

   /* temporal_update 为 0：pred_probs 写 255（dxva2_vp9.c 的同一写法；此时硬件不做
    * 时间预测）。 */
   rf.seg.flags.segmentation_temporal_update = 0;
   CHECK(run_translate(&in, &pic, &slice, why, sizeof(why)),
         "a segmented frame without temporal update was refused: %s", why);
   CHECK((pic.stVP9Segments.wSegmentInfoFlags & 0x4u) == 0u,
         "the temporal update bit is still set");
   for (uint32_t i = 0; i < STD_VIDEO_VP9_MAX_SEGMENTATION_PRED_PROB; i++)
      CHECK(pic.stVP9Segments.pred_probs[i] == 255u,
            "pred_probs[%u] is %u, want 255", (unsigned)i,
            (unsigned)pic.stVP9Segments.pred_probs[i]);

   /* 分段没有打开：不给表也可以，stVP9Segments 全 0。 */
   rf.pic.flags.segmentation_enabled = 0;
   rf.pic.pSegmentation = NULL;
   CHECK(run_translate(&in, &pic, &slice, why, sizeof(why)),
         "a frame without segmentation was refused: %s", why);
   CHECK(pic.stVP9Segments.wSegmentInfoFlags == 0u &&
            pic.stVP9Segments.tree_probs[0] == 0u &&
            pic.stVP9Segments.feature_mask[0] == 0u,
         "the segmentation table is not empty");

   /* 打开分段却没有表：拒。 */
   rf.pic.flags.segmentation_enabled = 1;
   rf.pic.pSegmentation = NULL;
   why[0] = '\0';
   CHECK(!run_translate(&in, &pic, &slice, why, sizeof(why)),
         "segmentation without a table was accepted");

   /* 容错帧、帧内帧与仅帧内帧的三个开关照语法元素写。 */
   base_input(&rf, &in);
   rf.pic.flags.segmentation_enabled = 0;
   rf.pic.pSegmentation = NULL;
   rf.pic.flags.error_resilient_mode = 1;
   rf.pic.flags.refresh_frame_context = 0; /* 容错帧按语法强制 0 */
   rf.pic.flags.frame_parallel_decoding_mode = 1; /* 容错帧按语法强制 1 */
   CHECK(run_translate(&in, &pic, &slice, why, sizeof(why)),
         "an error-resilient frame was refused: %s", why);
   CHECK(((pic.wFormatAndPictureInfoFlags >> 2) & 1u) == 1u &&
            ((pic.wFormatAndPictureInfoFlags >> 6) & 1u) == 0u &&
            ((pic.wFormatAndPictureInfoFlags >> 7) & 1u) == 1u,
         "error-resilient bits are 0x%04x",
         (unsigned)pic.wFormatAndPictureInfoFlags);

   rf.pic.frame_type = STD_VIDEO_VP9_FRAME_TYPE_KEY;
   rf.pic.flags.intra_only = 0;
   in.has_setup = false; /* 没有重建槽：当前图像的表面号取 maxDpbSlots */
   CHECK(run_translate(&in, &pic, &slice, why, sizeof(why)),
         "a key frame was refused: %s", why);
   CHECK((pic.wFormatAndPictureInfoFlags & 1u) == 0u &&
            ((pic.wFormatAndPictureInfoFlags >> 8) & 1u) == 0u,
         "key frame bits are 0x%04x",
         (unsigned)pic.wFormatAndPictureInfoFlags);
   CHECK(pic.frame_type == 0u &&
            (uint32_t)pic.CurrPic.Index7Bits == VP9_MAX_DPB_SLOTS,
         "the key frame is (frame_type %u CurrPic 0x%02x)",
         (unsigned)pic.frame_type, (unsigned)pic.CurrPic.bPicEntry);

   rf.pic.frame_type = STD_VIDEO_VP9_FRAME_TYPE_NON_KEY;
   rf.pic.flags.intra_only = 1;
   rf.pic.flags.error_resilient_mode = 0;
   rf.pic.flags.show_frame = 0; /* 仅帧内帧按语法是隐藏帧 */
   CHECK(run_translate(&in, &pic, &slice, why, sizeof(why)),
         "an intra-only frame was refused: %s", why);
   CHECK((pic.wFormatAndPictureInfoFlags & 1u) == 1u &&
            ((pic.wFormatAndPictureInfoFlags >> 8) & 1u) == 1u &&
            ((pic.wFormatAndPictureInfoFlags >> 1) & 1u) == 0u,
         "intra-only bits are 0x%04x",
         (unsigned)pic.wFormatAndPictureInfoFlags);
}

/* ------------------------------------------------------------------ */
/* 5. 改尺寸（IDR→P）两帧                                               */
/* ------------------------------------------------------------------ */

/* libvpx vp90-2-05-resize.ivf 的帧头（按 FFmpeg vp9.c 的非压缩头解析重算；两个头
 * 大小的口径是 vp9.c：读完 16 位 compressed-header-size 字段后按
 * (bits+7)/8 取整。有符号字面量的符号位在末尾而不是开头，见 vp9.c 的
 * get_sbits_inv）：
 *   第 0 帧：关键帧 352×288，非压缩头 18 字节（140 位），首分区 65 字节，
 *            帧长 3964；
 *   第 3 帧：帧间帧，显式尺寸 282×173，三个 found_ref 都为 0，
 *            参考名 LAST／GOLDEN／ALTREF 都指向第 0 帧的槽，非压缩头 19 字节
 *            （146 位），首分区 3 字节，帧长 261。
 * 三个偏移因此是 (0, 18, 83, 3964) 与 (0, 19, 22, 261)。 */
static void
test_resize(void)
{
   DXVA_PicParams_VP9 base_pic;
   DXVA_Slice_VPx_Short base_slice;
   struct rf rf;
   struct panvk_video_vp9_input in;
   DXVA_PicParams_VP9 pic;
   DXVA_Slice_VPx_Short slice;
   char why[160] = "";

   base_rf(&rf, &base_pic, &base_slice);
   base_input(&rf, &in);

   /* 关键帧：352×288，没有参考，当前表面的号 0。 */
   in.width = 352;
   in.height = 288;
   in.has_setup = true;
   in.setup_slot = 0;
   in.ref_count = 0;
   in.refs = NULL;
   for (uint32_t i = 0; i < STD_VIDEO_VP9_REFS_PER_FRAME; i++)
      in.ref_slots[i] = -1;
   rf.pic.frame_type = STD_VIDEO_VP9_FRAME_TYPE_KEY;
   rf.pic.flags.intra_only = 0;
   in.uncompressed_header_offset = 0;
   in.compressed_header_offset = 18;
   in.tiles_offset = 83;
   in.stream_bytes = 3964;
   CHECK(run_translate(&in, &pic, &slice, why, sizeof(why)),
         "the resize key frame was refused: %s", why);
   CHECK(pic.width == 352u && pic.height == 288u,
         "the key frame is %u×%u, want 352×288", (unsigned)pic.width,
         (unsigned)pic.height);

   /* 帧间帧：282×173，参考是 352×288 的槽 0。ref_frame_coded_width/height 记的是
    * 参考的尺寸，与当前帧不同；公共层按槽记入时的宽高算缩放。 */
   struct panvk_video_vp9_slot ref = {
      .slot_index = 0, .has_picture = true,
      .coded_width = 352, .coded_height = 288,
   };
   in.width = 282;
   in.height = 173;
   in.has_setup = true;
   in.setup_slot = 1;
   in.ref_count = 1;
   in.refs = &ref;
   for (uint32_t i = 0; i < STD_VIDEO_VP9_REFS_PER_FRAME; i++)
      in.ref_slots[i] = 0;
   rf.pic.frame_type = STD_VIDEO_VP9_FRAME_TYPE_NON_KEY;
   rf.pic.flags.intra_only = 0;
   rf.pic.flags.error_resilient_mode = 0;
   rf.pic.flags.show_frame = 1;
   rf.pic.ref_frame_sign_bias_mask = 0;
   in.uncompressed_header_offset = 0;
   in.compressed_header_offset = 19;
   in.tiles_offset = 22;
   in.stream_bytes = 261;
   why[0] = '\0';
   CHECK(run_translate(&in, &pic, &slice, why, sizeof(why)),
         "the resize inter frame was refused: %s", why);
   CHECK(pic.width == 282u && pic.height == 173u,
         "the inter frame is %u×%u, want 282×173", (unsigned)pic.width,
         (unsigned)pic.height);
   for (uint32_t i = 0; i < STD_VIDEO_VP9_REFS_PER_FRAME; i++) {
      CHECK(pic.frame_refs[i].Index7Bits == 0u,
            "frame_refs[%u] is 0x%02x, want surface 0", (unsigned)i,
            (unsigned)pic.frame_refs[i].bPicEntry);
      CHECK(pic.ref_frame_map[i].Index7Bits == 0u &&
               pic.ref_frame_coded_width[i] == 352u &&
               pic.ref_frame_coded_height[i] == 288u,
            "map[%u] is (surface 0x%02x %u×%u), want (0 352×288)",
            (unsigned)i, (unsigned)pic.ref_frame_map[i].bPicEntry,
            (unsigned)pic.ref_frame_coded_width[i],
            (unsigned)pic.ref_frame_coded_height[i]);
   }
   /* 当前帧的 width/height 与参考的编码宽高不同：这正是改尺寸的判据。 */
   CHECK(pic.ref_frame_coded_width[0] != pic.width &&
            pic.ref_frame_coded_height[0] != pic.height,
         "the reference size equals the current frame size");
}

/* ------------------------------------------------------------------ */
/* 6. 拒绝                                                              */
/* ------------------------------------------------------------------ */

static void
test_rejections(void)
{
   DXVA_PicParams_VP9 base_pic;
   DXVA_Slice_VPx_Short base_slice;
   struct rf rf;
   struct panvk_video_vp9_input in;
   DXVA_PicParams_VP9 pic;
   DXVA_Slice_VPx_Short slice;
   char why[160] = "";

   base_rf(&rf, &base_pic, &base_slice);

#define REFUSE(name, mutate, ...)                                              \
   do {                                                                        \
      base_rf(&rf, &base_pic, &base_slice);                                    \
      base_input(&rf, &in);                                                    \
      mutate;                                                                  \
      why[0] = '\0';                                                           \
      CHECK(!run_translate(&in, &pic, &slice, why, sizeof(why)), __VA_ARGS__); \
      CHECK(why[0] != '\0', "%s: the refusal wrote no reason", name);          \
   } while (0)

   /* 色度不是 4:2:0：两个 subsampling 位各自为 0 都拒。 */
   REFUSE("subsampling y", (rf.color.subsampling_y = 0),
          "subsampling_y 0 was accepted");
   REFUSE("subsampling x", (rf.color.subsampling_x = 0),
          "subsampling_x 0 was accepted");

   /* 12 位：拒（寄存器库同样拒绝）。 */
   REFUSE("12-bit", (rf.color.BitDepth = 12),
          "a 12-bit frame was accepted");

   /* profile 与会话不符：图像是 profile 2 而会话是 0。 */
   REFUSE("profile mismatch", (rf.pic.profile = STD_VIDEO_VP9_PROFILE_2),
          "profile 2 in a profile 0 session was accepted");

   /* 运算的"未定"取值：图像 profile 为 INVALID。 */
   REFUSE("profile invalid", (rf.pic.profile = STD_VIDEO_VP9_PROFILE_INVALID),
          "the INVALID profile was accepted");

   /* 会话 profile 1 与 3：不受理。 */
   REFUSE("session profile 1", (rf.pic.profile = STD_VIDEO_VP9_PROFILE_1,
                                in.expected_profile = 1),
          "a profile 1 session was accepted");
   REFUSE("session profile 3", (rf.pic.profile = STD_VIDEO_VP9_PROFILE_3,
                                in.expected_profile = 3),
          "a profile 3 session was accepted");

   /* profile 0 的 10 位：拒。 */
   REFUSE("profile 0 10-bit", (rf.color.BitDepth = 10),
          "10-bit in profile 0 was accepted");

   /* 位深与会话不符：profile 2 的会话是 10 位，图像是 8 位。 */
   REFUSE("bit depth mismatch", (rf.pic.profile = STD_VIDEO_VP9_PROFILE_2,
                                 in.expected_profile = 2,
                                 in.expected_bit_depth = 10,
                                 rf.color.BitDepth = 8),
          "an 8-bit frame in a 10-bit session was accepted");

   /* 帧型的"未定"取值。 */
   REFUSE("frame type invalid",
          (rf.pic.frame_type = STD_VIDEO_VP9_FRAME_TYPE_INVALID),
          "the INVALID frame type was accepted");

   /* 插值滤波的"未定"取值。 */
   REFUSE("interp invalid",
          (rf.pic.interpolation_filter =
              STD_VIDEO_VP9_INTERPOLATION_FILTER_INVALID),
          "the INVALID interpolation filter was accepted");

   /* frame_context_idx 与 reset_frame_context 由两位表示。 */
   REFUSE("frame context idx 4", (rf.pic.frame_context_idx = 4),
          "frame_context_idx 4 was accepted");
   REFUSE("reset frame context 4", (rf.pic.reset_frame_context = 4),
          "reset_frame_context 4 was accepted");

   /* 缺彩色配置与环路滤波：拒。 */
   REFUSE("no color config", (rf.pic.pColorConfig = NULL),
          "a frame without a color config was accepted");
   REFUSE("no loop filter", (rf.pic.pLoopFilter = NULL),
          "a frame without a loop filter was accepted");

   /* 当前输出的 codedExtent 为 0。 */
   REFUSE("zero extent", (in.width = 0),
          "a frame with a zero coded width was accepted");

   /* maxDpbSlots 为 0：解码会话允许（只用输出图像、不建 DPB 的帧），没有 setup
    * 槽与参考时换算通过（修前一律拒）。 */
   {
      base_rf(&rf, &base_pic, &base_slice);
      base_input(&rf, &in);
      in.max_dpb_slots = 0u;
      in.has_setup = false;
      in.ref_count = 0u;
      for (uint32_t i = 0; i < STD_VIDEO_VP9_REFS_PER_FRAME; i++)
         in.ref_slots[i] = -1;
      why[0] = '\0';
      CHECK(run_translate(&in, &pic, &slice, why, sizeof(why)),
            "maxDpbSlots 0 was refused: %s", why);
   }

#undef REFUSE
}

/* ------------------------------------------------------------------ */
/* main                                                                 */
/* ------------------------------------------------------------------ */

int
main(void)
{
   test_vectors();
   test_offsets();
   test_reference_slots();
   test_segmentation();
   test_resize();
   test_rejections();

   if (failures == 0)
      printf("panvk_video_vp9: all checks passed\n");
   else
      printf("panvk_video_vp9: %d of %d checks failed\n", failures, checks);

   return failures ? 1 : 0;
}
