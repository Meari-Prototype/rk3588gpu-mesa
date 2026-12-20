/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * AV1 换算的纯函数单测（panvk_video_av1.c 的 panvk_video_av1_translate 与
 * panvk_video_av1_resources_differ）。
 *
 * 输入用真实值：
 *   1. 往返：vcodec_av1_vectors_data.h 的三段（av1-1-b8-01-size-66x66 66×66 8 位 2 帧、
 *      av1-1-b10-00-quantizer-40 640×360 10 位 2 帧、av1-1-b10-23-film_grain-50
 *      352×288 10 位 11 个提交帧）的每一个提交帧。单测把每帧的 DXVA_PicParams_AV1
 *      与 DXVA_Tile_AV1 反填成 StdVideo（活跃序列头、图像信息与其七个子结构、参考名到
 *      槽号、tile 信息与 tile 偏移），经本函数换回后逐字段相同。DXVA 结构与 tile 表
 *      都是探针在寄存器库上出表的真实帧（数据文件头写明来源与生成命令）。
 *      例外字段（只这几项不比，逐项写明）：
 *        - StatusReportFeedbackNumber：向量里逐帧递增（提交计数），本函数恒写 1，
 *          该值不进寄存器库。
 *        - format.show_frame 与 format.showable_frame：Vulkan 的
 *          StdVideoDecodeAV1PictureInfo 没有这两项，本函数恒写 1（radv_video.c 同写
 *          1；经 vkCmdDecodeVideoKHR 解码的帧都要写输出图像，不显示的帧也一样）。
 *          向量的值是帧头的 show_frame、showable_frame（不显示或不可显示的帧是 0）。
 *          比较时把这两位（bit2、bit3）掩掉，其余 format 位逐个比。
 *        - frame_refs[].Index 与 RefFrameMapTextureIndex：Vulkan 只给 7 个参考名到槽号
 *          的表，本函数按"Index = i、RefFrameMapTextureIndex[i] = 该名的槽号"填（文件头
 *          的"参考"一段）。单测按两级取纹理号的等价关系比较：本函数取出的
 *          RefFrameMapTextureIndex[frame_refs[i].Index] 与向量取出的
 *          RefFrameMapTextureIndex[frame_refs[i].Index] 必须是同一个纹理号（没有参考时
 *          两边都是 0xFF）；RefFrameMapTextureIndex[7] 本函数恒为 0xFF，向量里 DPB 槽 7
 *          可能存着没有被这 7 个参考名命名的表面，这一项不比（库只用 7 个参考名取
 *          skip 模式与投影，槽 7 不参与）。
 *        - frame_refs[].Index 本身不逐字节比（见上一条）。
 *      参考的 OrderHint 与 SavedOrderHints 按 FFmpeg 的 order_hint_info 从向量的提交
 *      次序重建：每个表面保存最近一次解入的帧的 order hint；参考名 i 的
 *      OrderHints[i + 1] 与它指向的表面自己的 OrderHint 相等，setup 槽的
 *      SavedOrderHints = OrderHints（本函数交叉核对的结果必须为 0）。
 *   2. tile 1、2、128 收，129 拒；tile 个数与 TileCols × TileRows 不符拒；偏移越界、
 *      大小 0、乱序、重叠各拒。
 *   3. 胶片颗粒开与关（真实 10 位颗粒段）、颗粒参数逐项（合成的可区分取值）、
 *      filmGrainSupport 为假时 apply_grain 拒、缺 pFilmGrain 拒、序列头没有颗粒参数
 *      却 apply_grain 拒。
 *   4. 关键帧、仅帧内帧、切换帧；primary_ref_frame 0、6、7；没有 setup 槽时当前图像
 *      的表面号取会话的临时号 maxDpbSlots（9）。
 *   5. 超分辨率：use_superres 与 coded_denom（分母 9～16），tile 宽高按编码宽推导。
 *   6. 序列头来自参数集对象与内联参数两路：同一帧传入"深拷贝的序列头（pColorConfig
 *      指回对象自己的成员）"与"内联的序列头"两遍，结果逐字节相同。
 *   7. 拒绝：profile 2、12 位、单色、子采样不是 4:2:0、位深与会话不符、帧型与变换/
 *      插值方式的越界值；SDK 头的六个"未定"取值（0x7FFFFFFF）逐个输入并拒：
 *      STD_VIDEO_AV1_PROFILE_INVALID、STD_VIDEO_AV1_FRAME_TYPE_INVALID、
 *      STD_VIDEO_AV1_TX_MODE_INVALID、STD_VIDEO_AV1_INTERPOLATION_FILTER_INVALID、
 *      STD_VIDEO_AV1_FRAME_RESTORATION_TYPE_INVALID、
 *      STD_VIDEO_AV1_MATRIX_COEFFICIENTS_INVALID；primary_ref_frame 越界、
 *      delta_q_res/delta_lf_res 越界、order_hint_bits 超过 8、输出 codedExtent 为 0、
 *      编码宽高小于 16（逐帧下界，55×424 放行）、maxDpbSlots 超过 127、maxDpbSlots
 *      为 0 时有 setup 槽或参考槽（无 setup/参考的全帧内流放行）、setup 槽与参考名
 *      槽号越界、参考名不在
 *      pReferenceSlots、参考多于 7 项、缺七个子结构指针、tile 个数与行列越界、
 *      frameHeaderOffset 不在范围内、两个图像资源相同（胶片颗粒的 VUID）。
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

#include "rockchip/vcodec/vcodec_av1_vectors_data.h"

#include "vk_video.h"

/* ------------------------------------------------------------------ */
/* 被单测的接口（与 panvk_video_av1.c 的同一份）                        */
/* ------------------------------------------------------------------ */

struct panvk_video_av1_slot {
   int32_t slot_index;
   bool has_picture;
   uint32_t coded_width;
   uint32_t coded_height;
   bool has_order_hint;
   uint8_t order_hint;
};

struct panvk_video_av1_input {
   const StdVideoDecodeAV1PictureInfo *pic_info;
   const StdVideoAV1SequenceHeader *seq;
   uint32_t width;
   uint32_t height;
   uint32_t max_dpb_slots;
   bool has_setup;
   int32_t setup_slot;
   uint32_t ref_count;
   const struct panvk_video_av1_slot *refs;
   int32_t ref_slots[STD_VIDEO_AV1_REFS_PER_FRAME];
   bool has_saved_order_hints;
   uint8_t saved_order_hints[STD_VIDEO_AV1_NUM_REF_FRAMES];
   uint32_t frame_header_offset;
   uint32_t tile_count;
   const uint32_t *tile_offsets;
   const uint32_t *tile_sizes;
   uint32_t stream_bytes;
   uint32_t expected_bit_depth;
   bool film_grain_support;
};

bool
panvk_video_av1_translate(const struct panvk_video_av1_input *in,
                          DXVA_PicParams_AV1 *pic, DXVA_Tile_AV1 *tiles,
                          uint32_t tile_cap, uint32_t *out_hint_mismatch,
                          uint32_t *out_tile_size_bytes,
                          char *why, size_t why_size);

bool
panvk_video_av1_resources_differ(const VkVideoPictureResourceInfoKHR *a,
                                 const VkVideoPictureResourceInfoKHR *b);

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

/* ------------------------------------------------------------------ */
/* 一帧的存放区                                                         */
/* ------------------------------------------------------------------ */

/* 结构里的指针字段指向本结构自己的成员，因此 fixture 只能按地址使用，不能拷贝。 */
struct fixture {
   StdVideoAV1SequenceHeader seq;
   StdVideoAV1ColorConfig color;
   StdVideoAV1TimingInfo timing;
   StdVideoAV1TileInfo tile;
   StdVideoAV1Quantization quant;
   StdVideoAV1Segmentation seg;
   StdVideoAV1LoopFilter loop;
   StdVideoAV1CDEF cdef;
   StdVideoAV1LoopRestoration lr;
   StdVideoAV1GlobalMotion gm;
   StdVideoAV1FilmGrain grain;
   StdVideoDecodeAV1PictureInfo pic;
   uint16_t width_minus1[64];
   uint16_t height_minus1[64];
   struct panvk_video_av1_slot slots[STD_VIDEO_AV1_REFS_PER_FRAME];
   uint32_t slot_count;
   uint32_t tile_offsets[128];
   uint32_t tile_sizes[128];
   struct panvk_video_av1_input in;
};

/* 一个能通过的 64×64 关键帧：8 位、4:2:0、一个 tile，没有参考。 */
static void
default_frame(struct fixture *f)
{
   memset(f, 0, sizeof(*f));

   f->seq.seq_profile = STD_VIDEO_AV1_PROFILE_MAIN;
   f->seq.max_frame_width_minus_1 = 63;
   f->seq.max_frame_height_minus_1 = 63;
   f->seq.flags.enable_cdef = 1;
   f->seq.flags.enable_restoration = 1;
   f->seq.pColorConfig = &f->color;
   f->seq.pTimingInfo = NULL;
   f->color.BitDepth = 8;
   f->color.subsampling_x = 1;
   f->color.subsampling_y = 1;
   f->color.matrix_coefficients = STD_VIDEO_AV1_MATRIX_COEFFICIENTS_IDENTITY;

   f->tile.TileCols = 1;
   f->tile.TileRows = 1;
   f->tile.flags.uniform_tile_spacing_flag = 1;

   f->pic.frame_type = STD_VIDEO_AV1_FRAME_TYPE_KEY;
   f->pic.primary_ref_frame = 7;
   f->pic.pTileInfo = &f->tile;
   f->pic.pQuantization = &f->quant;
   f->pic.pSegmentation = &f->seg;
   f->pic.pLoopFilter = &f->loop;
   f->pic.pCDEF = &f->cdef;
   f->pic.pLoopRestoration = &f->lr;
   f->pic.pGlobalMotion = &f->gm;
   f->pic.pFilmGrain = &f->grain;

   f->lr.FrameRestorationType[0] = STD_VIDEO_AV1_FRAME_RESTORATION_TYPE_NONE;
   f->lr.FrameRestorationType[1] = STD_VIDEO_AV1_FRAME_RESTORATION_TYPE_NONE;
   f->lr.FrameRestorationType[2] = STD_VIDEO_AV1_FRAME_RESTORATION_TYPE_NONE;
   f->lr.LoopRestorationSize[0] = 3;
   f->lr.LoopRestorationSize[1] = 3;
   f->lr.LoopRestorationSize[2] = 3;

   f->in.width = 64;
   f->in.height = 64;
   f->in.max_dpb_slots = 9;
   f->in.has_setup = true;
   f->in.setup_slot = 0;
   f->in.frame_header_offset = 0;
   f->in.tile_count = 1;
   f->tile_offsets[0] = 0;
   f->tile_sizes[0] = 64;
   f->in.stream_bytes = 64;
   f->in.expected_bit_depth = 8;
   f->in.film_grain_support = true;
   f->slot_count = 0;
   for (uint32_t i = 0; i < STD_VIDEO_AV1_REFS_PER_FRAME; i++)
      f->in.ref_slots[i] = -1;
}

/* 把 fixture 的指针接好并调换算。 */
static bool
run(struct fixture *f, DXVA_PicParams_AV1 *pic, DXVA_Tile_AV1 *tiles,
    uint32_t *mismatch, char *why, size_t why_size)
{
   f->in.pic_info = &f->pic;
   f->in.seq = &f->seq;
   f->in.refs = f->slots;
   f->in.ref_count = f->slot_count;
   f->in.tile_offsets = f->tile_offsets;
   f->in.tile_sizes = f->tile_sizes;
   return panvk_video_av1_translate(&f->in, pic, tiles, 128, mismatch, NULL,
                                    why, why_size);
}

/* 一组换算结果。 */
struct result {
   DXVA_PicParams_AV1 pic;
   DXVA_Tile_AV1 tiles[128];
   char why[160];
};

/* 运行一帧，失败时打印原因。 */
static bool
expect_ok(struct fixture *f, struct result *r, const char *what)
{
   bool ok;

   memset(r, 0, sizeof(*r));
   ok = run(f, &r->pic, r->tiles, NULL, r->why, sizeof(r->why));
   checks++;
   if (!ok) {
      printf("FAIL %s: the frame was refused: %s\n", what, r->why);
      failures++;
   }
   return ok;
}

/* 运行一帧，要求拒绝。 */
static void
expect_refuse(struct fixture *f, const char *what)
{
   struct result r;

   memset(&r, 0, sizeof(r));
   checks++;
   if (run(f, &r.pic, r.tiles, NULL, r.why, sizeof(r.why))) {
      printf("FAIL %s: the frame was accepted (width=%u height=%u)\n", what,
             (unsigned)f->in.width, (unsigned)f->in.height);
      failures++;
   } else if (r.why[0] == '\0') {
      printf("FAIL %s: the frame was refused without a reason\n", what);
      failures++;
   }
}

#define REFUSE(label, field, value, ...)                                       \
   do {                                                                        \
      default_frame(&f);                                                       \
      f.field = value;                                                         \
      expect_refuse(&f, label);                                                \
   } while (0)

/* ------------------------------------------------------------------ */
/* 逐字段比较                                                           */
/* ------------------------------------------------------------------ */

static void
cmp_uint(const char *seg, uint32_t item, const char *field, uint64_t want,
         uint64_t got)
{
   checks++;
   if (want != got) {
      printf("FAIL %s[%u] %s: want %" PRIu64 " got %" PRIu64 "\n", seg,
             (unsigned)item, field, want, got);
      failures++;
   }
}

static void
cmp_mem(const char *seg, uint32_t item, const char *field, const void *want,
        const void *got, size_t bytes)
{
   checks++;
   if (memcmp(want, got, bytes) != 0) {
      size_t k;

      for (k = 0; k < bytes; k++) {
         if (((const uint8_t *)want)[k] != ((const uint8_t *)got)[k])
            break;
      }
      printf("FAIL %s[%u] %s: byte %zu want 0x%02x got 0x%02x\n", seg,
             (unsigned)item, field, k, ((const uint8_t *)want)[k],
             ((const uint8_t *)got)[k]);
      failures++;
   }
}

/* DXVA 的 tx_mode 是 2 位字段，放的是标准的变换方式（0 ONLY_4X4、1 LARGEST、
 * 2 SELECT），与 StdVideo 的 TxMode 同值。 */
static uint32_t
std_tx_mode(uint32_t dxva_tx_mode)
{
   return dxva_tx_mode & 3u;
}

/* ------------------------------------------------------------------ */
/* 往返：真实向量                                                       */
/* ------------------------------------------------------------------ */

/* 把一帧的真实 DXVA 结构与 tile 表反填进 fixture，再调换算并与向量逐字段比较。
 * hint 表按提交次序维护：每个表面最近一次解入的帧的 order hint。 */
static void
roundtrip_one(const char *seg, uint32_t item, const DXVA_PicParams_AV1 *vec,
              const DXVA_Tile_AV1 *vec_tiles, uint32_t vec_tile_count,
              uint32_t surface, uint32_t stream_bytes, uint32_t bit_depth,
              uint8_t *hint)
{
   struct fixture f;
   struct result r;
   uint32_t ref_count = 0;
   uint32_t i, j;

   default_frame(&f);
   f.in.width = vec->width;
   f.in.height = vec->height;
   f.in.stream_bytes = stream_bytes;
   f.in.expected_bit_depth = bit_depth;
   f.in.film_grain_support = true;
   f.in.has_setup = true;
   f.in.setup_slot = (int32_t)surface;
   f.in.max_dpb_slots = 9;

   /* 序列头：从向量的 coding 位与尺寸反填。 */
   f.seq.seq_profile = (StdVideoAV1Profile)vec->seq_profile;
   f.seq.max_frame_width_minus_1 = vec->max_width - 1u;
   f.seq.max_frame_height_minus_1 = vec->max_height - 1u;
   f.seq.flags.use_128x128_superblock = vec->coding.use_128x128_superblock;
   f.seq.flags.enable_intra_edge_filter = vec->coding.intra_edge_filter;
   f.seq.flags.enable_interintra_compound = vec->coding.interintra_compound;
   f.seq.flags.enable_masked_compound = vec->coding.masked_compound;
   f.seq.flags.enable_dual_filter = vec->coding.dual_filter;
   f.seq.flags.enable_jnt_comp = vec->coding.jnt_comp;
   f.seq.flags.enable_ref_frame_mvs = vec->coding.enable_ref_frame_mvs;
   f.seq.flags.enable_cdef = vec->coding.cdef;
   f.seq.flags.enable_restoration = vec->coding.restoration;
   f.seq.flags.enable_filter_intra = vec->coding.filter_intra;
   f.seq.flags.film_grain_params_present = vec->coding.film_grain;
   f.seq.flags.enable_order_hint = vec->order_hint_bits != 0u;
   f.seq.order_hint_bits_minus_1 =
      vec->order_hint_bits != 0u ? (uint8_t)(vec->order_hint_bits - 1u) : 0u;
   f.color.BitDepth = vec->bitdepth;
   f.color.subsampling_x = vec->format.subsampling_x;
   f.color.subsampling_y = vec->format.subsampling_y;
   f.color.flags.mono_chrome = vec->format.mono_chrome;
   f.color.matrix_coefficients =
      vec->film_grain.matrix_coeff_is_identity
         ? STD_VIDEO_AV1_MATRIX_COEFFICIENTS_IDENTITY
         : STD_VIDEO_AV1_MATRIX_COEFFICIENTS_UNSPECIFIED;

   /* 图像信息。 */
   f.pic.frame_type = (StdVideoAV1FrameType)vec->format.frame_type;
   f.pic.flags.error_resilient_mode = 0;
   f.pic.flags.allow_warped_motion = vec->coding.warped_motion;
   f.pic.flags.allow_screen_content_tools = vec->coding.screen_content_tools;
   f.pic.flags.force_integer_mv = vec->coding.integer_mv;
   f.pic.flags.is_filter_switchable = 0;
   f.pic.flags.allow_intrabc = vec->coding.intrabc;
   f.pic.flags.allow_high_precision_mv = vec->coding.high_precision_mv;
   f.pic.flags.is_motion_mode_switchable = vec->coding.switchable_motion_mode;
   f.pic.flags.use_ref_frame_mvs = vec->coding.use_ref_frame_mvs;
   f.pic.flags.disable_frame_end_update_cdf =
      vec->coding.disable_frame_end_update_cdf;
   f.pic.flags.reduced_tx_set = vec->coding.reduced_tx_set;
   f.pic.flags.reference_select = vec->coding.reference_mode;
   f.pic.flags.skip_mode_present = vec->coding.skip_mode;
   f.pic.flags.delta_q_present = vec->quantization.delta_q_present;
   f.pic.flags.delta_lf_present = vec->loop_filter.delta_lf_present;
   f.pic.flags.delta_lf_multi = vec->loop_filter.delta_lf_multi;
   f.pic.flags.segmentation_enabled = vec->segmentation.enabled;
   f.pic.flags.segmentation_update_map = vec->segmentation.update_map;
   f.pic.flags.segmentation_temporal_update = vec->segmentation.temporal_update;
   f.pic.flags.segmentation_update_data = vec->segmentation.update_data;
   f.pic.flags.UsesLr = 0;
   f.pic.flags.apply_grain = vec->film_grain.apply_grain;
   f.pic.flags.use_superres = vec->coding.superres;
   f.pic.flags.disable_cdf_update = vec->coding.disable_cdf_update;
   f.pic.primary_ref_frame = vec->primary_ref_frame;
   f.pic.OrderHint = vec->order_hint;
   f.pic.refresh_frame_flags = vec->coding.reference_frame_update ? 0xFFu : 0;
   f.pic.TxMode = (StdVideoAV1TxMode)std_tx_mode(vec->coding.tx_mode);
   f.pic.delta_q_res = vec->quantization.delta_q_res;
   f.pic.delta_lf_res = vec->loop_filter.delta_lf_res;
   f.pic.coded_denom =
      vec->coding.superres ? (uint8_t)(vec->superres_denom - 9u) : 0u;
   f.pic.interpolation_filter =
      (StdVideoAV1InterpolationFilter)vec->interp_filter;

   /* tile 信息：向量给的是每列、每行的超块数（不减 1），按非 uniform 反填。 */
   f.tile.TileCols = vec->tiles.cols;
   f.tile.TileRows = vec->tiles.rows;
   f.tile.context_update_tile_id = vec->tiles.context_update_id;
   f.tile.flags.uniform_tile_spacing_flag = 0;
   for (i = 0; i < vec->tiles.cols; i++)
      f.width_minus1[i] = (uint16_t)(vec->tiles.widths[i] - 1u);
   for (i = 0; i < vec->tiles.rows; i++)
      f.height_minus1[i] = (uint16_t)(vec->tiles.heights[i] - 1u);
   f.tile.pWidthInSbsMinus1 = f.width_minus1;
   f.tile.pHeightInSbsMinus1 = f.height_minus1;

   /* 量化、分段、环路滤波、CDEF、环路恢复、全局运动、颗粒。 */
   f.quant.flags.using_qmatrix = vec->quantization.qm_y != 0xFFu;
   f.quant.flags.diff_uv_delta = 0;
   f.quant.base_q_idx = vec->quantization.base_qindex;
   f.quant.DeltaQYDc = vec->quantization.y_dc_delta_q;
   f.quant.DeltaQUDc = vec->quantization.u_dc_delta_q;
   f.quant.DeltaQUAc = vec->quantization.u_ac_delta_q;
   f.quant.DeltaQVDc = vec->quantization.v_dc_delta_q;
   f.quant.DeltaQVAc = vec->quantization.v_ac_delta_q;
   f.quant.qm_y = vec->quantization.qm_y;
   f.quant.qm_u = vec->quantization.qm_u;
   f.quant.qm_v = vec->quantization.qm_v;

   for (i = 0; i < STD_VIDEO_AV1_MAX_SEGMENTS; i++) {
      f.seg.FeatureEnabled[i] = vec->segmentation.feature_mask[i].mask;
      for (j = 0; j < STD_VIDEO_AV1_SEG_LVL_MAX; j++)
         f.seg.FeatureData[i][j] = vec->segmentation.feature_data[i][j];
   }

   f.loop.flags.loop_filter_delta_enabled =
      vec->loop_filter.mode_ref_delta_enabled;
   f.loop.flags.loop_filter_delta_update =
      vec->loop_filter.mode_ref_delta_update;
   f.loop.loop_filter_level[0] = vec->loop_filter.filter_level[0];
   f.loop.loop_filter_level[1] = vec->loop_filter.filter_level[1];
   f.loop.loop_filter_level[2] = vec->loop_filter.filter_level_u;
   f.loop.loop_filter_level[3] = vec->loop_filter.filter_level_v;
   f.loop.loop_filter_sharpness = vec->loop_filter.sharpness_level;
   for (i = 0; i < STD_VIDEO_AV1_TOTAL_REFS_PER_FRAME; i++)
      f.loop.loop_filter_ref_deltas[i] = vec->loop_filter.ref_deltas[i];
   for (i = 0; i < STD_VIDEO_AV1_LOOP_FILTER_ADJUSTMENTS; i++)
      f.loop.loop_filter_mode_deltas[i] = vec->loop_filter.mode_deltas[i];

   f.cdef.cdef_damping_minus_3 = vec->cdef.damping;
   f.cdef.cdef_bits = vec->cdef.bits;
   for (i = 0; i < STD_VIDEO_AV1_MAX_CDEF_FILTER_STRENGTHS; i++) {
      f.cdef.cdef_y_pri_strength[i] = vec->cdef.y_strengths[i].primary;
      f.cdef.cdef_y_sec_strength[i] = vec->cdef.y_strengths[i].secondary;
      f.cdef.cdef_uv_pri_strength[i] = vec->cdef.uv_strengths[i].primary;
      f.cdef.cdef_uv_sec_strength[i] = vec->cdef.uv_strengths[i].secondary;
   }

   {
      uint32_t uses_lr = 0u;

      for (i = 0; i < 3u; i++) {
         f.lr.FrameRestorationType[i] =
            (StdVideoAV1FrameRestorationType)vec->loop_filter
               .frame_restoration_type[i];
         if (vec->loop_filter.frame_restoration_type[i] != 0u)
            uses_lr = 1u;
      }
      /* 向量的 log2 单位在 UsesLr 时由解析器按三个平面各算一份（与哪个平面用
       * 哪种恢复无关），没有恢复时写 8。 */
      for (i = 0; i < 3u; i++) {
         f.lr.LoopRestorationSize[i] =
            uses_lr
               ? (uint16_t)(vec->loop_filter.log2_restoration_unit_size[i] - 5u)
               : 3u;
      }
      f.pic.flags.UsesLr = uses_lr;
   }

   for (i = 0; i < 7u; i++) {
      const uint32_t name = i + 1u;

      f.gm.GmType[name] = vec->frame_refs[i].wmtype;
      for (j = 0; j < 6u; j++)
         f.gm.gm_params[name][j] = vec->frame_refs[i].wmmat[j];
   }

   {
      const DXVA_PicParams_AV1 *v = vec;

      f.grain.flags.chroma_scaling_from_luma = v->film_grain.chroma_scaling_from_luma;
      f.grain.flags.overlap_flag = v->film_grain.overlap_flag;
      f.grain.flags.clip_to_restricted_range = v->film_grain.clip_to_restricted_range;
      f.grain.flags.update_grain = 0;
      f.grain.grain_scaling_minus_8 = v->film_grain.scaling_shift_minus8;
      f.grain.ar_coeff_lag = v->film_grain.ar_coeff_lag;
      f.grain.ar_coeff_shift_minus_6 = v->film_grain.ar_coeff_shift_minus6;
      f.grain.grain_scale_shift = v->film_grain.grain_scale_shift;
      f.grain.grain_seed = v->film_grain.grain_seed;
      f.grain.film_grain_params_ref_idx = 0;
      f.grain.num_y_points = v->film_grain.num_y_points;
      for (i = 0; i < v->film_grain.num_y_points; i++) {
         f.grain.point_y_value[i] = v->film_grain.scaling_points_y[i][0];
         f.grain.point_y_scaling[i] = v->film_grain.scaling_points_y[i][1];
      }
      f.grain.num_cb_points = v->film_grain.num_cb_points;
      for (i = 0; i < v->film_grain.num_cb_points; i++) {
         f.grain.point_cb_value[i] = v->film_grain.scaling_points_cb[i][0];
         f.grain.point_cb_scaling[i] = v->film_grain.scaling_points_cb[i][1];
      }
      f.grain.num_cr_points = v->film_grain.num_cr_points;
      for (i = 0; i < v->film_grain.num_cr_points; i++) {
         f.grain.point_cr_value[i] = v->film_grain.scaling_points_cr[i][0];
         f.grain.point_cr_scaling[i] = v->film_grain.scaling_points_cr[i][1];
      }
      for (i = 0; i < STD_VIDEO_AV1_MAX_NUM_POS_LUMA; i++)
         f.grain.ar_coeffs_y_plus_128[i] = (int8_t)v->film_grain.ar_coeffs_y[i];
      for (i = 0; i < STD_VIDEO_AV1_MAX_NUM_POS_CHROMA; i++) {
         f.grain.ar_coeffs_cb_plus_128[i] =
            (int8_t)v->film_grain.ar_coeffs_cb[i];
         f.grain.ar_coeffs_cr_plus_128[i] =
            (int8_t)v->film_grain.ar_coeffs_cr[i];
      }
      f.grain.cb_mult = v->film_grain.cb_mult;
      f.grain.cb_luma_mult = v->film_grain.cb_luma_mult;
      f.grain.cb_offset = (uint16_t)v->film_grain.cb_offset;
      f.grain.cr_mult = v->film_grain.cr_mult;
      f.grain.cr_luma_mult = v->film_grain.cr_luma_mult;
      f.grain.cr_offset = (uint16_t)v->film_grain.cr_offset;
   }

   /* 参考名 → 槽号：纹理号取向量两级取出的结果（参考名与帧内槽号的等价关系）。 */
   f.pic.OrderHints[0] = 0;
   for (i = 0; i < STD_VIDEO_AV1_REFS_PER_FRAME; i++) {
      const int32_t vec_idx = vec->frame_refs[i].Index;
      uint32_t tex = 0xFFu;

      if (vec_idx >= 0 && vec_idx < (int32_t)STD_VIDEO_AV1_NUM_REF_FRAMES)
         tex = vec->RefFrameMapTextureIndex[vec_idx];
      if (tex != 0xFFu && (uint32_t)tex < 128u) {
         uint32_t k;

         f.in.ref_slots[i] = (int32_t)tex;
         f.pic.OrderHints[i + 1u] = hint[tex];
         for (k = 0; k < ref_count; k++) {
            if (f.slots[k].slot_index == (int32_t)tex)
               break;
         }
         if (k == ref_count) {
            f.slots[ref_count].slot_index = (int32_t)tex;
            f.slots[ref_count].has_picture = true;
            f.slots[ref_count].coded_width = vec->frame_refs[i].width;
            f.slots[ref_count].coded_height = vec->frame_refs[i].height;
            f.slots[ref_count].has_order_hint = true;
            f.slots[ref_count].order_hint = hint[tex];
            ref_count++;
         }
      } else {
         f.in.ref_slots[i] = -1;
         f.pic.OrderHints[i + 1u] = 0;
      }
   }
   f.slot_count = ref_count;
   f.in.has_saved_order_hints = true;
   memcpy(f.in.saved_order_hints, f.pic.OrderHints, sizeof(f.in.saved_order_hints));

   /* tile 表。 */
   f.in.tile_count = vec_tile_count;
   for (i = 0; i < vec_tile_count; i++) {
      f.tile_offsets[i] = vec_tiles[i].DataOffset;
      f.tile_sizes[i] = vec_tiles[i].DataSize;
   }

   memset(&r, 0, sizeof(r));
   {
      char why[160] = "";
      uint32_t mismatch = 0;
      uint32_t *m = &mismatch;

      if (!run(&f, &r.pic, r.tiles, m, why, sizeof(why))) {
         printf("FAIL %s[%u]: the frame was refused: %s\n", seg,
                (unsigned)item, why);
         failures++;
         checks++;
         return;
      }
      checks++;
      if (mismatch != 0u) {
         printf("FAIL %s[%u]: order hint cross-check reported 0x%x\n", seg,
                (unsigned)item, mismatch);
         failures++;
      }
   }

   /* 逐字段比较。 */
   cmp_uint(seg, item, "width", vec->width, r.pic.width);
   cmp_uint(seg, item, "height", vec->height, r.pic.height);
   cmp_uint(seg, item, "max_width", vec->max_width, r.pic.max_width);
   cmp_uint(seg, item, "max_height", vec->max_height, r.pic.max_height);
   cmp_uint(seg, item, "CurrPicTextureIndex", vec->CurrPicTextureIndex,
            r.pic.CurrPicTextureIndex);
   cmp_uint(seg, item, "superres_denom", vec->superres_denom,
            r.pic.superres_denom);
   cmp_uint(seg, item, "bitdepth", vec->bitdepth, r.pic.bitdepth);
   cmp_uint(seg, item, "seq_profile", vec->seq_profile, r.pic.seq_profile);
   cmp_mem(seg, item, "tiles", &vec->tiles, &r.pic.tiles, sizeof(vec->tiles));
   cmp_mem(seg, item, "coding", &vec->coding, &r.pic.coding,
           sizeof(vec->coding));
   checks++;
   if (((vec->format.FormatAndPictureInfoFlags ^
         r.pic.format.FormatAndPictureInfoFlags) & 0xF3u) != 0u) {
      printf("FAIL %s[%u] format: want 0x%02x got 0x%02x (show_frame and "
             "showable_frame masked)\n", seg, (unsigned)item,
             (unsigned)vec->format.FormatAndPictureInfoFlags,
             (unsigned)r.pic.format.FormatAndPictureInfoFlags);
      failures++;
   }
   cmp_uint(seg, item, "primary_ref_frame", vec->primary_ref_frame,
            r.pic.primary_ref_frame);
   cmp_uint(seg, item, "order_hint", vec->order_hint, r.pic.order_hint);
   cmp_uint(seg, item, "order_hint_bits", vec->order_hint_bits,
            r.pic.order_hint_bits);

   /* 参考的两级取号等价关系：本函数 frame_refs[i].Index 是 i，第二级取到的纹理号
    * 必须与向量按它自己的 Index 取到的纹理号相同。Index 本身不比。 */
   for (i = 0; i < STD_VIDEO_AV1_REFS_PER_FRAME; i++) {
      const int32_t vec_idx = vec->frame_refs[i].Index;
      uint32_t vec_tex = 0xFFu;

      if (vec_idx >= 0 && vec_idx < (int32_t)STD_VIDEO_AV1_NUM_REF_FRAMES)
         vec_tex = vec->RefFrameMapTextureIndex[vec_idx];
      cmp_uint(seg, item, "two-level texture", vec_tex,
               r.pic.RefFrameMapTextureIndex[i]);
      cmp_uint(seg, item, "frame_refs Index", i, r.pic.frame_refs[i].Index);
      cmp_uint(seg, item, "frame_refs width", vec->frame_refs[i].width,
               r.pic.frame_refs[i].width);
      cmp_uint(seg, item, "frame_refs height", vec->frame_refs[i].height,
               r.pic.frame_refs[i].height);
      cmp_mem(seg, item, "frame_refs wmmat", vec->frame_refs[i].wmmat,
              r.pic.frame_refs[i].wmmat, sizeof(vec->frame_refs[i].wmmat));
      cmp_uint(seg, item, "frame_refs GlobalMotionFlags",
               vec->frame_refs[i].GlobalMotionFlags,
               r.pic.frame_refs[i].GlobalMotionFlags);
      cmp_uint(seg, item, "frame_refs Reserved16Bits",
               vec->frame_refs[i].Reserved16Bits,
               r.pic.frame_refs[i].Reserved16Bits);
   }
   cmp_uint(seg, item, "RefFrameMapTextureIndex[7]", 0xFFu,
            r.pic.RefFrameMapTextureIndex[7]);

   cmp_mem(seg, item, "loop_filter", &vec->loop_filter, &r.pic.loop_filter,
           sizeof(vec->loop_filter));
   cmp_mem(seg, item, "quantization", &vec->quantization, &r.pic.quantization,
           sizeof(vec->quantization));
   cmp_mem(seg, item, "cdef", &vec->cdef, &r.pic.cdef, sizeof(vec->cdef));
   cmp_uint(seg, item, "interp_filter", vec->interp_filter, r.pic.interp_filter);
   cmp_mem(seg, item, "segmentation", &vec->segmentation, &r.pic.segmentation,
           sizeof(vec->segmentation));
   cmp_mem(seg, item, "film_grain", &vec->film_grain, &r.pic.film_grain,
           sizeof(vec->film_grain));
   cmp_uint(seg, item, "Reserved32Bits", vec->Reserved32Bits,
            r.pic.Reserved32Bits);

   for (i = 0; i < vec_tile_count; i++) {
      cmp_uint(seg, item, "tile DataOffset", vec_tiles[i].DataOffset,
               r.tiles[i].DataOffset);
      cmp_uint(seg, item, "tile DataSize", vec_tiles[i].DataSize,
               r.tiles[i].DataSize);
      cmp_uint(seg, item, "tile row", vec_tiles[i].row, r.tiles[i].row);
      cmp_uint(seg, item, "tile column", vec_tiles[i].column,
               r.tiles[i].column);
      cmp_uint(seg, item, "tile Reserved16Bits", vec_tiles[i].Reserved16Bits,
               r.tiles[i].Reserved16Bits);
      /* 255：不属于 tile list OBU 的 tile 的 anchor_frame 取值。向量是按 dxva2 录的
       * 0，换算按 DXVA 的规定改写 255，这里比较 255 而不是向量里的取值。 */
      cmp_uint(seg, item, "tile anchor_frame", 0xFFu, r.tiles[i].anchor_frame);
      cmp_uint(seg, item, "tile Reserved8Bits", vec_tiles[i].Reserved8Bits,
               r.tiles[i].Reserved8Bits);
   }

   /* 保存 order hint：每个有效的 DPB 槽存入本帧的 order hint（规范 7.20）。 */
   for (i = 0; i < STD_VIDEO_AV1_NUM_REF_FRAMES; i++) {
      const uint32_t tex = vec->RefFrameMapTextureIndex[i];

      if (tex != 0xFFu && tex < 128u)
         hint[tex] = vec->order_hint;
   }
}

/* 一段向量的往返。tile_item_stride 是一项（帧）的 tile 数组字节数。 */
static void
roundtrip_vectors(const char *seg, const uint8_t *pics, uint32_t pic_stride,
                  const uint8_t *tiles, uint32_t tile_item_stride,
                  const uint32_t *tile_counts, const uint32_t *submit,
                  const uint32_t *surfaces, uint32_t items,
                  const uint32_t *stream_bytes, uint32_t bit_depth)
{
   uint8_t hint[128];

   memset(hint, 0, sizeof(hint));
   uint32_t sub = 0;

   for (uint32_t item = 0; item < items; item++) {
      DXVA_PicParams_AV1 vec;
      DXVA_Tile_AV1 vec_tiles[4];
      uint32_t count;
      const uint8_t *tile_base;

      if (!submit[item])
         continue; /* show_existing_frame 不经过解码 */
      /* pic、tiles、tile_count 与 stream_bytes 只按提交帧编号；surface 按项编号
       * （项里含 show_existing_frame）。 */
      count = tile_counts[sub];
      tile_base = tiles + sub * tile_item_stride;
      memcpy(&vec, pics + sub * pic_stride, sizeof(vec));
      memset(vec_tiles, 0, sizeof(vec_tiles));
      if (count > 4u) {
         printf("FAIL %s[%u]: the test holds 4 tiles, the segment has %u\n", seg,
                (unsigned)item, (unsigned)count);
         failures++;
         continue;
      }
      for (uint32_t t = 0; t < count; t++)
         memcpy(&vec_tiles[t], tile_base + t * sizeof(DXVA_Tile_AV1),
                sizeof(DXVA_Tile_AV1));
      roundtrip_one(seg, item, &vec, vec_tiles, count, surfaces[item],
                    stream_bytes[sub], bit_depth, hint);
      sub++;
   }
}

/* 8 位 66×66 两帧。 */
static void
test_vectors_66x66(void)
{
   roundtrip_vectors(
      "av1-1-b8-01-size-66x66",
      (const uint8_t *)k_dump_av1_1_b8_01_size_66x66_pic,
      sizeof(k_dump_av1_1_b8_01_size_66x66_pic[0]),
      (const uint8_t *)k_dump_av1_1_b8_01_size_66x66_tiles,
      sizeof(k_dump_av1_1_b8_01_size_66x66_tiles[0]),
      k_dump_av1_1_b8_01_size_66x66_tile_count,
      k_dump_av1_1_b8_01_size_66x66_submit,
      k_dump_av1_1_b8_01_size_66x66_surface,
      k_dump_av1_1_b8_01_size_66x66_item_count,
      k_dump_av1_1_b8_01_size_66x66_stream_bytes, 8u);
}

/* 10 位 640×360 两帧。 */
static void
test_vectors_10bit(void)
{
   roundtrip_vectors(
      "av1-1-b10-00-quantizer-40",
      (const uint8_t *)k_dump_av1_1_b10_00_quantizer_40_pic,
      sizeof(k_dump_av1_1_b10_00_quantizer_40_pic[0]),
      (const uint8_t *)k_dump_av1_1_b10_00_quantizer_40_tiles,
      sizeof(k_dump_av1_1_b10_00_quantizer_40_tiles[0]),
      k_dump_av1_1_b10_00_quantizer_40_tile_count,
      k_dump_av1_1_b10_00_quantizer_40_submit,
      k_dump_av1_1_b10_00_quantizer_40_surface,
      k_dump_av1_1_b10_00_quantizer_40_item_count,
      k_dump_av1_1_b10_00_quantizer_40_stream_bytes, 10u);
}

/* 10 位 352×288 胶片颗粒 11 个提交帧（颗粒开与关都在这一段里）。 */
static void
test_vectors_grain(void)
{
   roundtrip_vectors(
      "av1-1-b10-23-film_grain-50",
      (const uint8_t *)k_dump_av1_1_b10_23_film_grain_50_pic,
      sizeof(k_dump_av1_1_b10_23_film_grain_50_pic[0]),
      (const uint8_t *)k_dump_av1_1_b10_23_film_grain_50_tiles,
      sizeof(k_dump_av1_1_b10_23_film_grain_50_tiles[0]),
      k_dump_av1_1_b10_23_film_grain_50_tile_count,
      k_dump_av1_1_b10_23_film_grain_50_submit,
      k_dump_av1_1_b10_23_film_grain_50_surface,
      k_dump_av1_1_b10_23_film_grain_50_item_count,
      k_dump_av1_1_b10_23_film_grain_50_stream_bytes, 10u);
}


/* ------------------------------------------------------------------ */
/* tile 个数、行列与覆盖范围                                            */
/* ------------------------------------------------------------------ */

static void
test_tiles(void)
{
   struct fixture f;
   struct result r;
   uint32_t i;

   /* 两个 tile：列 2、行 1，均匀分到 128×64 的两个 64 像素超块。 */
   default_frame(&f);
   f.in.width = 128;
   f.in.height = 64;
   f.tile.TileCols = 2;
   f.tile.TileRows = 1;
   f.in.tile_count = 2;
   f.tile_offsets[0] = 0;
   f.tile_sizes[0] = 8;
   f.tile_offsets[1] = 8;
   f.tile_sizes[1] = 8;
   f.in.stream_bytes = 32;
   if (expect_ok(&f, &r, "two tiles")) {
      CHECK(r.pic.tiles.cols == 2 && r.pic.tiles.rows == 1,
            "two-tile frame: cols=%u rows=%u", (unsigned)r.pic.tiles.cols,
            (unsigned)r.pic.tiles.rows);
      CHECK(r.pic.tiles.widths[0] == 1 && r.pic.tiles.widths[1] == 1,
            "two-tile widths are %u/%u",
            (unsigned)r.pic.tiles.widths[0], (unsigned)r.pic.tiles.widths[1]);
      CHECK(r.tiles[0].row == 0 && r.tiles[0].column == 0 &&
               r.tiles[1].row == 0 && r.tiles[1].column == 1,
            "two-tile row/column are %u/%u and %u/%u",
            (unsigned)r.tiles[0].row, (unsigned)r.tiles[0].column,
            (unsigned)r.tiles[1].row, (unsigned)r.tiles[1].column);
   }

   /* 128 个 tile：16 列 × 8 行，每格一个超块。 */
   default_frame(&f);
   f.in.width = 1024;
   f.in.height = 512;
   f.tile.TileCols = 16;
   f.tile.TileRows = 8;
   f.in.tile_count = 128;
   for (i = 0; i < 128u; i++) {
      f.tile_offsets[i] = i * 4u;
      f.tile_sizes[i] = 3u;
   }
   f.in.stream_bytes = 512;
   if (expect_ok(&f, &r, "128 tiles")) {
      CHECK(r.pic.tiles.widths[15] == 1 && r.pic.tiles.heights[7] == 1,
            "128-tile widths/heights are %u/%u",
            (unsigned)r.pic.tiles.widths[15],
            (unsigned)r.pic.tiles.heights[7]);
      CHECK(r.tiles[127].row == 7 && r.tiles[127].column == 15,
            "tile 127 is row %u column %u", (unsigned)r.tiles[127].row,
            (unsigned)r.tiles[127].column);
   }

   /* 129 个 tile：拒（超出 128）。 */
   default_frame(&f);
   f.in.width = 192;
   f.in.height = 2752;
   f.tile.TileCols = 3;
   f.tile.TileRows = 43;
   f.in.tile_count = 129;
   /* 只填数组装得下的 128 项：拒绝只看 tile_count，第 129 项的偏移不会被读。 */
   for (i = 0; i < 128u; i++) {
      f.tile_offsets[i] = i * 4u;
      f.tile_sizes[i] = 3u;
   }
   f.in.stream_bytes = 520;
   expect_refuse(&f, "129 tiles");

   /* 个数与 TileCols × TileRows 不符。 */
   default_frame(&f);
   f.tile.TileCols = 2;
   f.in.width = 128;
   f.in.tile_count = 1;
   expect_refuse(&f, "tile count against TileCols");

   /* 偏移越过码流范围、大小为 0、大小越过范围、乱序、重叠。 */
   default_frame(&f);
   f.tile_offsets[0] = 64;
   f.tile_sizes[0] = 8;
   expect_refuse(&f, "tile offset past the range");

   default_frame(&f);
   f.tile_sizes[0] = 0;
   expect_refuse(&f, "zero tile size");

   default_frame(&f);
   f.tile_sizes[0] = 65;
   expect_refuse(&f, "tile size past the range");

   default_frame(&f);
   f.tile.TileCols = 2;
   f.in.width = 128;
   f.in.tile_count = 2;
   f.tile_offsets[0] = 8;
   f.tile_sizes[0] = 8;
   f.tile_offsets[1] = 0;
   f.tile_sizes[1] = 8;
   f.in.stream_bytes = 32;
   expect_refuse(&f, "tiles out of raster order");

   default_frame(&f);
   f.tile.TileCols = 2;
   f.in.width = 128;
   f.in.tile_count = 2;
   f.tile_offsets[0] = 0;
   f.tile_sizes[0] = 8;
   f.tile_offsets[1] = 4;
   f.tile_sizes[1] = 8;
   f.in.stream_bytes = 32;
   expect_refuse(&f, "overlapping tiles");

   /* TileCols / TileRows 为 0 与超过 64；context_update_tile_id 越过 tile 数。 */
   default_frame(&f);
   f.tile.TileCols = 0;
   expect_refuse(&f, "zero TileCols");

   default_frame(&f);
   f.tile.TileCols = 65;
   f.in.width = 4096;
   f.in.tile_count = 65;
   for (i = 0; i < 65u; i++) {
      f.tile_offsets[i] = i * 4u;
      f.tile_sizes[i] = 3u;
   }
   f.in.stream_bytes = 264;
   expect_refuse(&f, "65 TileCols");

   default_frame(&f);
   f.tile.TileRows = 65;
   f.in.height = 4160;
   f.in.tile_count = 65;
   for (i = 0; i < 65u; i++) {
      f.tile_offsets[i] = i * 4u;
      f.tile_sizes[i] = 3u;
   }
   f.in.stream_bytes = 264;
   expect_refuse(&f, "65 TileRows");

   default_frame(&f);
   f.tile.context_update_tile_id = 1;
   expect_refuse(&f, "context_update_tile_id past the tile count");

   /* 均匀分布要求列数不大于超块数，且最后一列不为空。 */
   default_frame(&f);
   f.tile.TileCols = 2;
   f.in.width = 64;
   f.in.tile_count = 2;
   f.tile_offsets[0] = 0;
   f.tile_sizes[0] = 8;
   f.tile_offsets[1] = 8;
   f.tile_sizes[1] = 8;
   f.in.stream_bytes = 32;
   expect_refuse(&f, "uniform TileCols past the superblock count");

   default_frame(&f);
   f.tile.TileCols = 3;
   f.in.width = 200;
   f.in.tile_count = 3;
   f.tile_offsets[0] = 0;
   f.tile_sizes[0] = 8;
   f.tile_offsets[1] = 8;
   f.tile_sizes[1] = 8;
   f.tile_offsets[2] = 16;
   f.tile_sizes[2] = 8;
   f.in.stream_bytes = 48;
   expect_refuse(&f, "uniform spacing leaving the last tile column empty");

   /* 非均匀：缺 pWidthInSbsMinus1；宽超过 64 个超块。 */
   default_frame(&f);
   f.tile.flags.uniform_tile_spacing_flag = 0;
   expect_refuse(&f, "non-uniform tiles without superblock sizes");

   default_frame(&f);
   f.tile.flags.uniform_tile_spacing_flag = 0;
   f.width_minus1[0] = 64;
   f.tile.pWidthInSbsMinus1 = f.width_minus1;
   f.tile.pHeightInSbsMinus1 = f.height_minus1;
   expect_refuse(&f, "tile width past 64 superblocks");

   /* 非均匀的正例：tile 宽高直接取 pWidthInSbsMinus1、pHeightInSbsMinus1。 */
   default_frame(&f);
   f.tile.flags.uniform_tile_spacing_flag = 0;
   f.width_minus1[0] = 0;
   f.height_minus1[0] = 0;
   f.tile.pWidthInSbsMinus1 = f.width_minus1;
   f.tile.pHeightInSbsMinus1 = f.height_minus1;
   if (expect_ok(&f, &r, "non-uniform tile")) {
      CHECK(r.pic.tiles.widths[0] == 1 && r.pic.tiles.heights[0] == 1,
            "non-uniform widths/heights are %u/%u",
            (unsigned)r.pic.tiles.widths[0],
            (unsigned)r.pic.tiles.heights[0]);
   }
}

/* ------------------------------------------------------------------ */
/* 胶片颗粒                                                             */
/* ------------------------------------------------------------------ */

static void
test_film_grain(void)
{
   struct fixture f;
   struct result r;
   uint32_t flags;

   /* 关：apply_grain 为 0 时整段保持 0。 */
   default_frame(&f);
   if (expect_ok(&f, &r, "film grain off"))
      CHECK(r.pic.film_grain.ControlFlags == 0u &&
               r.pic.film_grain.num_y_points == 0u &&
               r.pic.film_grain.grain_seed == 0u,
            "film grain off wrote ControlFlags=0x%x points=%u",
            (unsigned)r.pic.film_grain.ControlFlags,
            (unsigned)r.pic.film_grain.num_y_points);

   /* 开：可区分的取值逐项核对。 */
   default_frame(&f);
   f.seq.flags.film_grain_params_present = 1;
   f.pic.flags.apply_grain = 1;
   f.grain.flags.chroma_scaling_from_luma = 1;
   f.grain.flags.overlap_flag = 1;
   f.grain.flags.clip_to_restricted_range = 1;
   f.grain.grain_scaling_minus_8 = 2;
   f.grain.ar_coeff_lag = 3;
   f.grain.ar_coeff_shift_minus_6 = 3;
   f.grain.grain_scale_shift = 2;
   f.grain.grain_seed = 0x1234;
   f.grain.film_grain_params_ref_idx = 1;
   f.grain.num_y_points = 3;
   f.grain.point_y_value[0] = 10;
   f.grain.point_y_scaling[0] = 20;
   f.grain.num_cb_points = 2;
   f.grain.point_cb_value[0] = 30;
   f.grain.point_cb_scaling[0] = 40;
   f.grain.num_cr_points = 1;
   f.grain.point_cr_value[0] = 50;
   f.grain.point_cr_scaling[0] = 60;
   f.grain.ar_coeffs_y_plus_128[0] = -1;
   f.grain.ar_coeffs_cb_plus_128[24] = -2;
   f.grain.ar_coeffs_cr_plus_128[0] = -3;
   f.grain.cb_mult = 0x80;
   f.grain.cb_luma_mult = 0x90;
   f.grain.cb_offset = 0x0123;
   f.grain.cr_mult = 0x70;
   f.grain.cr_luma_mult = 0x60;
   f.grain.cr_offset = 0x0456;

   if (expect_ok(&f, &r, "film grain on")) {
      flags = 1u | (2u << 1) | (1u << 3) | (3u << 4) | (3u << 6) |
              (2u << 8) | (1u << 10) | (1u << 11) | (1u << 12);
      CHECK(r.pic.film_grain.ControlFlags == (USHORT)flags,
            "film grain ControlFlags are 0x%x want 0x%x",
            (unsigned)r.pic.film_grain.ControlFlags, (unsigned)flags);
      CHECK(r.pic.film_grain.grain_seed == 0x1234,
            "grain_seed is 0x%x", (unsigned)r.pic.film_grain.grain_seed);
      CHECK(r.pic.film_grain.num_y_points == 3 &&
               r.pic.film_grain.num_cb_points == 2 &&
               r.pic.film_grain.num_cr_points == 1,
            "grain point counts are %u/%u/%u",
            (unsigned)r.pic.film_grain.num_y_points,
            (unsigned)r.pic.film_grain.num_cb_points,
            (unsigned)r.pic.film_grain.num_cr_points);
      CHECK(r.pic.film_grain.scaling_points_y[0][0] == 10 &&
               r.pic.film_grain.scaling_points_y[0][1] == 20 &&
               r.pic.film_grain.scaling_points_cb[0][0] == 30 &&
               r.pic.film_grain.scaling_points_cb[0][1] == 40 &&
               r.pic.film_grain.scaling_points_cr[0][0] == 50 &&
               r.pic.film_grain.scaling_points_cr[0][1] == 60,
            "grain scaling points are not the picture info's values");
      CHECK(r.pic.film_grain.ar_coeffs_y[0] == 0xFFu &&
               r.pic.film_grain.ar_coeffs_cb[24] == 0xFEu &&
               r.pic.film_grain.ar_coeffs_cr[0] == 0xFDu,
            "grain AR coefficients are 0x%02x/0x%02x/0x%02x",
            (unsigned)r.pic.film_grain.ar_coeffs_y[0],
            (unsigned)r.pic.film_grain.ar_coeffs_cb[24],
            (unsigned)r.pic.film_grain.ar_coeffs_cr[0]);
      CHECK(r.pic.film_grain.cb_mult == 0x80 &&
               r.pic.film_grain.cb_luma_mult == 0x90 &&
               r.pic.film_grain.cb_offset == 0x0123 &&
               r.pic.film_grain.cr_mult == 0x70 &&
               r.pic.film_grain.cr_luma_mult == 0x60 &&
               r.pic.film_grain.cr_offset == 0x0456,
            "grain chroma multipliers/offsets are not the picture info's");
   }

   /* filmGrainSupport 为假时 apply_grain 拒。 */
   default_frame(&f);
   f.seq.flags.film_grain_params_present = 1;
   f.pic.flags.apply_grain = 1;
   f.in.film_grain_support = false;
   expect_refuse(&f, "apply_grain without filmGrainSupport");

   /* 序列头没有颗粒参数却 apply_grain：拒。 */
   default_frame(&f);
   f.pic.flags.apply_grain = 1;
   expect_refuse(&f, "apply_grain without sequence grain parameters");

   /* 缺 pFilmGrain：拒。 */
   default_frame(&f);
   f.seq.flags.film_grain_params_present = 1;
   f.pic.flags.apply_grain = 1;
   f.pic.pFilmGrain = NULL;
   expect_refuse(&f, "apply_grain without pFilmGrain");

   /* 点位超过上限：拒。 */
   default_frame(&f);
   f.seq.flags.film_grain_params_present = 1;
   f.pic.flags.apply_grain = 1;
   f.grain.num_y_points = STD_VIDEO_AV1_MAX_NUM_Y_POINTS + 1u;
   expect_refuse(&f, "too many luma scaling points");
}

/* ------------------------------------------------------------------ */
/* 帧型、参考名与主参考                                                 */
/* ------------------------------------------------------------------ */

static void
test_frame_types(void)
{
   struct fixture f;
   struct result r;
   uint32_t t;
   uint32_t i;

   for (t = STD_VIDEO_AV1_FRAME_TYPE_KEY; t <= STD_VIDEO_AV1_FRAME_TYPE_SWITCH;
        t++) {
      default_frame(&f);
      f.pic.frame_type = (StdVideoAV1FrameType)t;
      if (expect_ok(&f, &r, "frame type")) {
         CHECK(r.pic.format.frame_type == t,
               "frame type %u came out as %u", (unsigned)t,
               (unsigned)r.pic.format.frame_type);
      }
   }

   /* 七个参考名各指向自己的槽：primary_ref_frame 0 与 6 用它索引 frame_refs，
    * 7 表示没有主参考。 */
   default_frame(&f);
   f.pic.frame_type = STD_VIDEO_AV1_FRAME_TYPE_INTER;
   f.in.width = 128;
   f.in.height = 64;
   for (i = 0; i < STD_VIDEO_AV1_REFS_PER_FRAME; i++) {
      f.slots[i].slot_index = (int32_t)i;
      f.slots[i].has_picture = true;
      f.slots[i].coded_width = 128;
      f.slots[i].coded_height = 64;
      f.slots[i].has_order_hint = true;
      f.slots[i].order_hint = 0;
      f.in.ref_slots[i] = (int32_t)i;
      f.pic.OrderHints[i + 1u] = 0;
   }
   f.slot_count = STD_VIDEO_AV1_REFS_PER_FRAME;
   for (t = 0; t <= 7u; t++) {
      f.pic.primary_ref_frame = (uint8_t)t;
      if (expect_ok(&f, &r, "primary_ref_frame")) {
         CHECK(r.pic.primary_ref_frame == t,
               "primary_ref_frame %u came out as %u", (unsigned)t,
               (unsigned)r.pic.primary_ref_frame);
         if (t < 7u) {
            CHECK(r.pic.frame_refs[t].Index == t,
                  "frame_refs[%u].Index is %u", (unsigned)t,
                  (unsigned)r.pic.frame_refs[t].Index);
            CHECK(r.pic.RefFrameMapTextureIndex[t] == t,
                  "RefFrameMapTextureIndex[%u] is 0x%02x", (unsigned)t,
                  (unsigned)r.pic.RefFrameMapTextureIndex[t]);
         }
      }
   }

   /* 没有 setup 槽：当前图像的表面号取会话的临时号 maxDpbSlots（这里是 9，
    * panvk_video_rules.h 与脚本第 5 节的真实取值）。 */
   default_frame(&f);
   f.in.has_setup = false;
   if (expect_ok(&f, &r, "no setup slot"))
      CHECK(r.pic.CurrPicTextureIndex == 9,
            "no-setup CurrPicTextureIndex is %u want 9",
            (unsigned)r.pic.CurrPicTextureIndex);
}

/* ------------------------------------------------------------------ */
/* 超分辨率                                                             */
/* ------------------------------------------------------------------ */

static void
test_superres(void)
{
   struct fixture f;
   struct result r;

   default_frame(&f);
   f.in.width = 128;
   f.in.height = 64;
   f.pic.flags.use_superres = 1;
   f.pic.coded_denom = 1;
   f.tile.TileCols = 2;
   f.tile.TileRows = 1;
   f.in.tile_count = 2;
   f.tile_offsets[0] = 0;
   f.tile_sizes[0] = 8;
   f.tile_offsets[1] = 8;
   f.tile_sizes[1] = 8;
   f.in.stream_bytes = 32;

   if (expect_ok(&f, &r, "superres")) {
      CHECK(r.pic.superres_denom == 10,
            "superres_denom is %u want 10", (unsigned)r.pic.superres_denom);
      CHECK(r.pic.coding.superres == 1u, "coding.superres is %u",
            (unsigned)r.pic.coding.superres);
      CHECK(r.pic.width == 128 && r.pic.height == 64,
            "superres width/height are %u/%u", (unsigned)r.pic.width,
            (unsigned)r.pic.height);
      /* 编码宽是 (128 × 8 + 5) / 10 = 102，两个超块分给两列。 */
      CHECK(r.pic.tiles.widths[0] == 1 && r.pic.tiles.widths[1] == 1,
            "superres tile widths are %u/%u",
            (unsigned)r.pic.tiles.widths[0], (unsigned)r.pic.tiles.widths[1]);
   }

   /* coded_denom 8 给出分母 17：拒。 */
   default_frame(&f);
   f.pic.flags.use_superres = 1;
   f.pic.coded_denom = 8;
   expect_refuse(&f, "superres_denom 17");
}

/* ------------------------------------------------------------------ */
/* tile_size_bytes 透传（test1019 形状）                                 */
/* ------------------------------------------------------------------ */

static void
test_tile_size_bytes(void)
{
   struct fixture f;
   struct result r;
   uint32_t bytes = 0;

   default_frame(&f);
   f.color.BitDepth = 10;
   f.in.expected_bit_depth = 10;
   f.seq.max_frame_width_minus_1 = 109;
   f.seq.max_frame_height_minus_1 = 1081;
   f.in.width = 110;
   f.in.height = 1082;
   f.tile.TileCols = 2;
   f.tile.TileRows = 2;
   f.tile.context_update_tile_id = 0;
   f.tile.tile_size_bytes_minus_1 = 1;
   f.in.tile_count = 4;
   f.in.stream_bytes = 120;
   f.tile_offsets[0] = 7;
   f.tile_sizes[0] = 20;
   f.tile_offsets[1] = 34;
   f.tile_sizes[1] = 20;
   f.tile_offsets[2] = 61;
   f.tile_sizes[2] = 20;
   f.tile_offsets[3] = 88;
   f.tile_sizes[3] = 20;
   f.in.pic_info = &f.pic;
   f.in.seq = &f.seq;
   f.in.refs = f.slots;
   f.in.tile_offsets = f.tile_offsets;
   f.in.tile_sizes = f.tile_sizes;

   memset(&r, 0, sizeof(r));
   checks++;
   if (!panvk_video_av1_translate(&f.in, &r.pic, r.tiles, 128, NULL, &bytes,
                                  r.why, sizeof(r.why))) {
      printf("FAIL tile_size_bytes: test1019 frame refused: %s\n", r.why);
      failures++;
   } else {
      CHECK(bytes == 2u, "tile_size_bytes 1 -> %u, want 2", (unsigned)bytes);
      CHECK(r.pic.tiles.cols == 2u && r.pic.tiles.rows == 2u,
            "test1019 tile grid %u x %u", (unsigned)r.pic.tiles.cols,
            (unsigned)r.pic.tiles.rows);
   }

   /* tile_size_bytes_minus_1 = 3 给出 4 字节。 */
   f.tile.tile_size_bytes_minus_1 = 3;
   bytes = 0;
   memset(&r, 0, sizeof(r));
   checks++;
   if (!panvk_video_av1_translate(&f.in, &r.pic, r.tiles, 128, NULL, &bytes,
                                  r.why, sizeof(r.why))) {
      printf("FAIL tile_size_bytes 4: frame refused: %s\n", r.why);
      failures++;
   } else {
      CHECK(bytes == 4u, "tile_size_bytes 3 -> %u, want 4", (unsigned)bytes);
   }

   /* 两位字段只收 0..3（1..4 字节）；4 拒且不写输出。 */
   f.tile.tile_size_bytes_minus_1 = 4;
   bytes = 0xFFFFFFFFu;
   memset(&r, 0, sizeof(r));
   checks++;
   if (panvk_video_av1_translate(&f.in, &r.pic, r.tiles, 128, NULL, &bytes,
                                  r.why, sizeof(r.why))) {
      printf("FAIL tile_size_bytes_minus_1 4: the frame was accepted\n");
      failures++;
   } else if (bytes != 0u || r.why[0] == '\0') {
      printf("FAIL tile_size_bytes_minus_1 4: bytes=%u why='%s'\n",
             (unsigned)bytes, r.why);
      failures++;
   }
}

/* ------------------------------------------------------------------ */
/* 序列头两路（参数集对象的深拷贝与内联参数）                            */
/* ------------------------------------------------------------------ */

static void
test_sequence_header_paths(void)
{
   struct fixture f;
   struct result stored_run;
   struct result inline_run;
   StdVideoAV1SequenceHeader stored_seq;
   StdVideoAV1ColorConfig stored_color;
   StdVideoAV1TimingInfo stored_timing;
   const StdVideoAV1SequenceHeader *inline_seq;

   default_frame(&f);
   inline_seq = &f.seq;

   /* 内联参数：pColorConfig 直接指向应用栈上的彩色配置。 */
   f.in.seq = inline_seq;
   if (!expect_ok(&f, &inline_run, "inline sequence header"))
      return;

   /* 参数集对象一侧：运行时 vk_video_deep_copy_av1_seq_hdr 把序列头拷一份，并把
    * pColorConfig、pTimingInfo 指回对象自己的成员。 */
   memset(&stored_seq, 0, sizeof(stored_seq));
   memcpy(&stored_seq, inline_seq, sizeof(stored_seq));
   stored_color = f.color;
   stored_timing = f.timing;
   stored_seq.pColorConfig = &stored_color;
   stored_seq.pTimingInfo = &stored_timing;
   f.in.seq = &stored_seq;
   if (!expect_ok(&f, &stored_run, "stored sequence header"))
      return;

   checks++;
   if (memcmp(&stored_run.pic, &inline_run.pic, sizeof(stored_run.pic)) != 0) {
      printf("FAIL the stored and inline sequence headers convert differently\n");
      failures++;
   }
}

/* ------------------------------------------------------------------ */
/* order hint 的交叉核对                                                */
/* ------------------------------------------------------------------ */

static void
test_order_hints(void)
{
   struct fixture f;
   struct result r;
   uint32_t mismatch = 0;
   char why[160] = "";

   default_frame(&f);
   f.pic.frame_type = STD_VIDEO_AV1_FRAME_TYPE_INTER;
   f.in.width = 128;
   f.in.height = 64;
   for (uint32_t i = 0; i < STD_VIDEO_AV1_REFS_PER_FRAME; i++) {
      f.slots[i].slot_index = (int32_t)i;
      f.slots[i].has_picture = true;
      f.slots[i].coded_width = 128;
      f.slots[i].coded_height = 64;
      f.slots[i].has_order_hint = true;
      f.slots[i].order_hint = (uint8_t)(i * 3u);
      f.in.ref_slots[i] = (int32_t)i;
      f.pic.OrderHints[i + 1u] = (uint8_t)(i * 3u);
   }
   f.slot_count = STD_VIDEO_AV1_REFS_PER_FRAME;
   f.in.has_saved_order_hints = true;
   memcpy(f.in.saved_order_hints, f.pic.OrderHints, sizeof(f.in.saved_order_hints));

   /* 一致：核对结果为 0，不拒绝。 */
   memset(&r, 0, sizeof(r));
   checks++;
   if (!run(&f, &r.pic, r.tiles, &mismatch, why, sizeof(why))) {
      printf("FAIL order hints: the consistent frame was refused: %s\n", why);
      failures++;
   } else if (mismatch != 0u) {
      printf("FAIL order hints: the consistent frame reported 0x%x\n",
             mismatch);
      failures++;
   }

   /* 参考名 1 的 OrderHint 与它指向的表面不一致：位 1，仍不拒绝。 */
   f.pic.OrderHints[2] ^= 0x40u;
   memset(&r, 0, sizeof(r));
   mismatch = 0;
   why[0] = '\0';
   checks++;
   if (!run(&f, &r.pic, r.tiles, &mismatch, why, sizeof(why))) {
      printf("FAIL order hints: a mismatch refused the frame: %s\n", why);
      failures++;
   } else if ((mismatch & (1u << 1)) == 0u) {
      printf("FAIL order hints: reference name 1 reported 0x%x\n", mismatch);
      failures++;
   }

   /* setup 槽的 SavedOrderHints 不一致：位 7。 */
   f.pic.OrderHints[2] ^= 0x40u;
   f.in.saved_order_hints[5] ^= 0x80u;
   memset(&r, 0, sizeof(r));
   mismatch = 0;
   why[0] = '\0';
   checks++;
   if (!run(&f, &r.pic, r.tiles, &mismatch, why, sizeof(why))) {
      printf("FAIL order hints: saved hints refused the frame: %s\n", why);
      failures++;
   } else if ((mismatch & (1u << 7)) == 0u) {
      printf("FAIL order hints: saved mismatch reported 0x%x\n", mismatch);
      failures++;
   }

   /* 参考槽没给 StdVideoDecodeAV1ReferenceInfo：跳过核对，不拒绝。 */
   default_frame(&f);
   f.in.ref_slots[0] = 0;
   f.slots[0].slot_index = 0;
   f.slots[0].has_picture = true;
   f.slots[0].coded_width = 64;
   f.slots[0].coded_height = 64;
   f.slots[0].has_order_hint = false;
   f.slot_count = 1;
   f.pic.OrderHints[1] = 0x20;
   f.in.has_saved_order_hints = false;
   memset(&r, 0, sizeof(r));
   mismatch = 0;
   why[0] = '\0';
   checks++;
   if (!run(&f, &r.pic, r.tiles, &mismatch, why, sizeof(why))) {
      printf("FAIL order hints: a reference without reference info was "
             "refused: %s\n", why);
      failures++;
   } else if (mismatch != 0u) {
      printf("FAIL order hints: a missing reference info reported 0x%x\n",
             mismatch);
      failures++;
   }
}

/* ------------------------------------------------------------------ */
/* 两个图像资源的比较                                                   */
/* ------------------------------------------------------------------ */

static void
test_resources_differ(void)
{
   VkVideoPictureResourceInfoKHR a;
   VkVideoPictureResourceInfoKHR b;

   memset(&a, 0, sizeof(a));
   memset(&b, 0, sizeof(b));
   a.imageViewBinding = (VkImageView)0x1000;
   a.baseArrayLayer = 1;
   a.codedOffset.x = 0;
   a.codedOffset.y = 0;
   a.codedExtent.width = 64;
   a.codedExtent.height = 64;
   b = a;

   CHECK(!panvk_video_av1_resources_differ(&a, &b),
         "two equal picture resources are reported as different");
   b.baseArrayLayer = 2;
   CHECK(panvk_video_av1_resources_differ(&a, &b),
         "a different layer is reported as the same resource");
   b = a;
   b.imageViewBinding = (VkImageView)0x2000;
   CHECK(panvk_video_av1_resources_differ(&a, &b),
         "a different image view is reported as the same resource");
   b = a;
   b.codedExtent.width = 128;
   CHECK(panvk_video_av1_resources_differ(&a, &b),
         "a different coded extent is reported as the same resource");
   CHECK(panvk_video_av1_resources_differ(&a, NULL),
         "a missing reconstructed picture is reported as the same resource");
}

/* ------------------------------------------------------------------ */
/* 拒绝                                                                 */
/* ------------------------------------------------------------------ */

static void
test_rejections(void)
{
   struct fixture f;
   struct result r;

   /* 序列头与图像信息的指针。 */
   default_frame(&f);
   f.in.pic_info = NULL;
   f.in.seq = &f.seq;
   f.in.refs = f.slots;
   f.in.tile_offsets = f.tile_offsets;
   f.in.tile_sizes = f.tile_sizes;
   memset(&r, 0, sizeof(r));
   checks++;
   if (panvk_video_av1_translate(&f.in, &r.pic, r.tiles, 128, NULL, NULL,
                                 r.why, sizeof(r.why))) {
      printf("FAIL no picture info: the frame was accepted\n");
      failures++;
   }

   default_frame(&f);
   f.in.pic_info = &f.pic;
   f.in.seq = NULL;
   f.in.refs = f.slots;
   f.in.tile_offsets = f.tile_offsets;
   f.in.tile_sizes = f.tile_sizes;
   memset(&r, 0, sizeof(r));
   checks++;
   if (panvk_video_av1_translate(&f.in, &r.pic, r.tiles, 128, NULL, NULL,
                                 r.why, sizeof(r.why))) {
      printf("FAIL no sequence header: the frame was accepted\n");
      failures++;
   }

   REFUSE("profile 2", seq.seq_profile, STD_VIDEO_AV1_PROFILE_PROFESSIONAL);
   REFUSE("12-bit", color.BitDepth, 12);
   REFUSE("bit depth 10 against an 8-bit session", color.BitDepth, 10);
   REFUSE("monochrome", color.flags.mono_chrome, 1);
   REFUSE("subsampling_x 0", color.subsampling_x, 0);
   REFUSE("subsampling_y 0", color.subsampling_y, 0);
   REFUSE("frame type 4", pic.frame_type, 4);
   REFUSE("transform mode 3", pic.TxMode, 3);
   REFUSE("interpolation filter 5", pic.interpolation_filter, 5);
   /* SDK 头的六个"未定"取值（都是 0x7FFFFFFF）逐个输入：拒。 */
   REFUSE("STD_VIDEO_AV1_PROFILE_INVALID", seq.seq_profile,
          STD_VIDEO_AV1_PROFILE_INVALID);
   REFUSE("STD_VIDEO_AV1_FRAME_TYPE_INVALID", pic.frame_type,
          STD_VIDEO_AV1_FRAME_TYPE_INVALID);
   REFUSE("STD_VIDEO_AV1_TX_MODE_INVALID", pic.TxMode,
          STD_VIDEO_AV1_TX_MODE_INVALID);
   REFUSE("STD_VIDEO_AV1_INTERPOLATION_FILTER_INVALID",
          pic.interpolation_filter,
          STD_VIDEO_AV1_INTERPOLATION_FILTER_INVALID);
   REFUSE("STD_VIDEO_AV1_FRAME_RESTORATION_TYPE_INVALID",
          lr.FrameRestorationType[0],
          STD_VIDEO_AV1_FRAME_RESTORATION_TYPE_INVALID);
   REFUSE("STD_VIDEO_AV1_MATRIX_COEFFICIENTS_INVALID",
          color.matrix_coefficients,
          STD_VIDEO_AV1_MATRIX_COEFFICIENTS_INVALID);
   REFUSE("matrix_coefficients 256",
          color.matrix_coefficients,
          (StdVideoAV1MatrixCoefficients)256);
   REFUSE("matrix_coefficients -1",
          color.matrix_coefficients,
          (StdVideoAV1MatrixCoefficients)-1);
   REFUSE("primary_ref_frame 8", pic.primary_ref_frame, 8);
   REFUSE("delta_q_res 4", pic.delta_q_res, 4);
   REFUSE("delta_lf_res 4", pic.delta_lf_res, 4);
   REFUSE("zero width", in.width, 0);
   REFUSE("zero height", in.height, 0);
   REFUSE("coded width 15", in.width, 15);
   REFUSE("coded height 15", in.height, 15);
   REFUSE("maxDpbSlots 128", in.max_dpb_slots, 128);
   REFUSE("setup slot -1", in.setup_slot, -1);
   REFUSE("setup slot 9", in.setup_slot, 9);
   REFUSE("zero stream", in.stream_bytes, 0);
   REFUSE("frame header offset at the range end", in.frame_header_offset, 64);
   REFUSE("zero tile count", in.tile_count, 0);

   /* 15×424：编码宽低于逐帧下界 16，拒。 */
   default_frame(&f);
   f.in.width = 15;
   f.in.height = 424;
   expect_refuse(&f, "15x424 frame");

   /* 55×424（argon_filmgrain_10_test1019 的尺寸）且 matrix_coefficients=255
    *（AV1 §5.5.2 合法的 8 位保留值）：逐帧编码宽可以小于 64，保留的矩阵系数也须放行
    * 且不得误置 film_grain 的 IDENTITY 位（bit 12）。 */
   default_frame(&f);
   f.in.width = 55;
   f.in.height = 424;
   f.color.matrix_coefficients = (StdVideoAV1MatrixCoefficients)255;
   if (expect_ok(&f, &r, "55x424 frame with reserved matrix_coefficients=255")) {
      CHECK(r.pic.width == 55u && r.pic.height == 424u,
            "55x424 pic width/height are %u/%u", (unsigned)r.pic.width,
            (unsigned)r.pic.height);
      CHECK((r.pic.film_grain.ControlFlags & (1u << 12)) == 0u,
            "reserved matrix_coefficients=255 must not set identity bit");
   }
   /* 启用 film_grain 时，matrix_coefficients=15..255 也放行且 bit 12 保持 0，
    * 而 IDENTITY(0) 仍置位 bit 12。 */
   default_frame(&f);
   f.seq.flags.film_grain_params_present = 1;
   f.pic.flags.apply_grain = 1;
   f.color.matrix_coefficients = (StdVideoAV1MatrixCoefficients)255;
   if (expect_ok(&f, &r, "apply_grain with matrix_coefficients=255"))
      CHECK((r.pic.film_grain.ControlFlags & (1u << 12)) == 0u,
            "apply_grain matrix_coefficients=255 bit12=0");
   default_frame(&f);
   f.seq.flags.film_grain_params_present = 1;
   f.pic.flags.apply_grain = 1;
   f.color.matrix_coefficients = STD_VIDEO_AV1_MATRIX_COEFFICIENTS_IDENTITY;
   if (expect_ok(&f, &r, "apply_grain with matrix_coefficients=IDENTITY"))
      CHECK((r.pic.film_grain.ControlFlags & (1u << 12)) != 0u,
            "apply_grain matrix_coefficients=IDENTITY bit12=1");

   /* maxDpbSlots 为 0：没有 setup 槽、没有参考的全帧内流放行，当前表面号取临时号
    * 0；有 setup 槽或有参考槽仍由 [0, maxDpbSlots) 拒绝。 */
   default_frame(&f);
   f.in.max_dpb_slots = 0;
   f.in.has_setup = false;
   if (expect_ok(&f, &r, "maxDpbSlots 0 without setup"))
      CHECK(r.pic.CurrPicTextureIndex == 0u,
            "maxDpbSlots 0 no-setup CurrPicTextureIndex is %u",
            (unsigned)r.pic.CurrPicTextureIndex);

   default_frame(&f);
   f.in.max_dpb_slots = 0;
   f.in.has_setup = true;
   f.in.setup_slot = 0;
   expect_refuse(&f, "maxDpbSlots 0 with setup");

   default_frame(&f);
   f.in.max_dpb_slots = 0;
   f.in.has_setup = false;
   f.slot_count = 1;
   f.slots[0].slot_index = 0;
   f.slots[0].has_picture = true;
   f.slots[0].coded_width = 64;
   f.slots[0].coded_height = 64;
   f.in.ref_slots[0] = 0;
   expect_refuse(&f, "maxDpbSlots 0 with reference");

   default_frame(&f);
   f.seq.flags.enable_order_hint = 1;
   f.seq.order_hint_bits_minus_1 = 8;
   expect_refuse(&f, "order hint bits 9");

   default_frame(&f);
   f.pic.pTileInfo = NULL;
   expect_refuse(&f, "no pTileInfo");
   default_frame(&f);
   f.pic.pQuantization = NULL;
   expect_refuse(&f, "no pQuantization");
   default_frame(&f);
   f.pic.pLoopFilter = NULL;
   expect_refuse(&f, "no pLoopFilter");
   default_frame(&f);
   f.pic.pCDEF = NULL;
   expect_refuse(&f, "no pCDEF");
   default_frame(&f);
   f.pic.pLoopRestoration = NULL;      /* UsesLr = 0（default_frame 的缺省） */
   expect_ok(&f, &r, "no pLoopRestoration with UsesLr 0");
   default_frame(&f);
   f.pic.pLoopRestoration = NULL;
   f.pic.flags.UsesLr = 1;             /* 码流打开环路恢复：仍然要表 */
   expect_refuse(&f, "no pLoopRestoration with UsesLr 1");
   default_frame(&f);
   f.pic.pGlobalMotion = NULL;
   expect_refuse(&f, "no pGlobalMotion");
   default_frame(&f);
   f.seq.pColorConfig = NULL;
   expect_refuse(&f, "no pColorConfig");

   default_frame(&f);
   f.pic.flags.segmentation_enabled = 1;
   f.pic.pSegmentation = NULL;
   expect_refuse(&f, "segmentation without a table");

   /* 参考槽：槽号越界、参考名不在 pReferenceSlots。 */
   default_frame(&f);
   f.slots[0].slot_index = 9;
   f.slots[0].has_picture = true;
   f.slots[0].coded_width = 64;
   f.slots[0].coded_height = 64;
   f.slot_count = 1;
   f.in.ref_slots[0] = 9;
   expect_refuse(&f, "reference slot past maxDpbSlots");

   default_frame(&f);
   f.in.ref_slots[0] = 1;
   expect_refuse(&f, "reference name without a slot");

   /* 参考多于 7 项：纯函数直接收到 8 项时拒（录制处也按 referenceSlotCount 先拒，
    * 这里核换算函数自己的界）。 */
   default_frame(&f);
   f.in.pic_info = &f.pic;
   f.in.seq = &f.seq;
   f.in.refs = f.slots;
   f.in.tile_offsets = f.tile_offsets;
   f.in.tile_sizes = f.tile_sizes;
   f.in.ref_count = 8;
   memset(&r, 0, sizeof(r));
   checks++;
   if (panvk_video_av1_translate(&f.in, &r.pic, r.tiles, 128, NULL, NULL,
                                 r.why, sizeof(r.why))) {
      printf("FAIL more than 7 references: the frame was accepted\n");
      failures++;
   }

   /* 环路恢复的 log2 单位超过 8。 */
   default_frame(&f);
   f.lr.FrameRestorationType[0] = STD_VIDEO_AV1_FRAME_RESTORATION_TYPE_WIENER;
   f.lr.LoopRestorationSize[0] = 4;
   expect_refuse(&f, "restoration unit past log2 8");

   /* tile 数组长度小于 tile 数：拒。 */
   default_frame(&f);
   f.tile.TileCols = 2;
   f.in.width = 128;
   f.in.tile_count = 2;
   f.tile_offsets[0] = 0;
   f.tile_sizes[0] = 8;
   f.tile_offsets[1] = 8;
   f.tile_sizes[1] = 8;
   f.in.stream_bytes = 32;
   f.in.pic_info = &f.pic;
   f.in.seq = &f.seq;
   f.in.refs = f.slots;
   f.in.tile_offsets = f.tile_offsets;
   f.in.tile_sizes = f.tile_sizes;
   memset(&r, 0, sizeof(r));
   checks++;
   if (panvk_video_av1_translate(&f.in, &r.pic, r.tiles, 1, NULL, NULL,
                                 r.why, sizeof(r.why))) {
      printf("FAIL small tile array: the frame was accepted\n");
      failures++;
   }

   /* tile 偏移数组为空。 */
   default_frame(&f);
   f.in.pic_info = &f.pic;
   f.in.seq = &f.seq;
   f.in.refs = f.slots;
   f.in.tile_offsets = NULL;
   f.in.tile_sizes = f.tile_sizes;
   memset(&r, 0, sizeof(r));
   checks++;
   if (panvk_video_av1_translate(&f.in, &r.pic, r.tiles, 128, NULL, NULL,
                                 r.why, sizeof(r.why))) {
      printf("FAIL no tile offsets: the frame was accepted\n");
      failures++;
   }
}

/* ------------------------------------------------------------------ */
/* main                                                                 */
/* ------------------------------------------------------------------ */

int
main(void)
{
   test_vectors_66x66();
   test_vectors_10bit();
   test_vectors_grain();
   test_tiles();
   test_film_grain();
   test_frame_types();
   test_superres();
   test_tile_size_bytes();
   test_sequence_header_paths();
   test_order_hints();
   test_resources_differ();
   test_rejections();

   if (failures == 0)
      printf("panvk_video_av1: all checks passed\n");
   else
      printf("panvk_video_av1: %d of %d checks failed\n", failures, checks);

   return failures ? 1 : 0;
}
