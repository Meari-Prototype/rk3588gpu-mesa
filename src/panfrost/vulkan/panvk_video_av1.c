/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-DEC

/*
 * panvk_video_av1.c --
 *     AV1 解码参数的换算：Vulkan 的 StdVideoDecodeAV1PictureInfo 与活跃序列头 →
 *     DXVA 的 DXVA_PicParams_AV1 与 DXVA_Tile_AV1 数组。
 *
 *     公共层（src/rockchip/vcore 的 VideoCoreDecEndFrame）与寄存器库
 *     （vcodec_av1.h）只收 DXVA 结构，因此换算在录制时做完：
 *     panvk_video_cmd.c 的 vkCmdDecodeVideoKHR 按 pNext 链上的格式结构选到本文件的
 *     panvk_video_av1_record_translate，后者取会话 profile 与位深、活跃序列头（会话
 *     参数集对象或 maintenance2 的内联参数）、槽表与 tile 数组，按 panvk_video_dec.h
 *     的四段算式放进命令记录。
 *
 *     换算本身是纯函数 panvk_video_av1_translate：只读 StdVideo 结构、序列头、槽表
 *     与 tile 数组，不碰会话、命令缓冲与内核，单测直接传入 vcodec_av1_vectors_data.h
 *     的真实帧（8 位 66×66 段与 10 位段）。
 *
 *     字段来源以 FFmpeg 的同一解析器两侧与 RADV 为准：
 *       · StdVideo 一侧：vulkan_av1.c 的 vk_av1_params_fill（序列头的全部语法元素）
 *         与 vk_av1_start_frame（图像信息、七个参考名到槽号的映射
 *         referenceNameSlotIndices[7]、tile 表与 tile 偏移）；
 *       · DXVA 一侧：dxva2_av1.c 的 ff_dxva2_av1_fill_picture_parameters（每个图像
 *         参数字段与胶片颗粒）与 dxva2_av1_decode_slice（每个 DXVA_Tile_AV1）；
 *       · Vulkan 一侧另一份取法：radv_video.c 的 get_av1_param
 *         （宽高取 dstPictureResource.codedExtent、max_width/max_height 与 seq_profile
 *         取序列头、位深取 pColorConfig、superres_denom 由 coded_denom 加 9、CDF
 *         与参考表面表的取用）。
 *     位域的定义在 SDK 头的 um\dxva.h（DXVA_PicParams_AV1 的 tiles、coding、
 *     format、loop_filter、quantization、cdef、segmentation、film_grain 各段）；
 *     StdVideo 一侧在 include\vk_video\vulkan_video_codec_av1std*.h。规范一侧的
 *     条目见 chapters\video\av1_decode.adoc 的 "Std Picture Information" 与
 *     "AV1 Decode Bitstream Data Access" 两节。
 *
 *     参考：Vulkan 只给 7 个参考名到槽号的表
 *     referenceNameSlotIndices[7]（名字 LAST、LAST2、LAST3、GOLDEN、BREF、ALTREF2、
 *     ALTREF），没有 8 项的参考帧表。填法：
 *       · 纹理号 = 槽号：应用在 Vulkan 侧用 DPB 槽号，驱动把它
 *         同时当 DXVA 的纹理号（表面表按纹理号一项，公共层第一次用作当前帧时按它
 *         建内部参考面）。
 *       · frame_refs[i].Index = i（i = 0～6），RefFrameMapTextureIndex[i] 是该参考名
 *         的槽号（没有参考或槽没有图像绑定时 0xFF），[7] = 0xFF。
 *         理由：库按"frame_refs[i].Index → RefFrameMapTextureIndex[槽]"两级取纹理号
 *         （vcodec_av1.h 的 vcodec_av1_primary_ref_texture、vcodec_av1_state.c 的
 *         rebuild_ref_order_hints、vcodec_av1_refs.c 与 vcodec_av1_mfmv.c 的
 *         Slot = frame_refs[i].Index; Tex = RefFrameMapTextureIndex[Slot]）。第一级取
 *         恒等（Index = i）时第二级取到的就是该参考名的槽号。primary_ref_frame 是
 *         参考名的下标（0～6，7 是 PRIMARY_REF_NONE），库直接用它索引 frame_refs
 *         （vcodec_av1_filter.c 的 frame_refs[primary_ref_frame]），经同一条路径得到
 *         该表面的 CDF 副本与分段图，因此 0～6 与参考名一一对应。
 *       · 下标 7（DPB 槽 7）不由这 7 个参考名命名。库只用它重建 RefOrderHint[7]
 *         （RebuildRefOrderHints），skip 模式与投影只走 7 个参考名，0xFF 不影响结果。
 *         库自己的单测也按这一填法（vcodec_av1_test.c 的 frame_refs[i].Index
 *         = i）。
 *
 *     tile：DataOffset、DataSize 取
 *     VkVideoDecodeAV1PictureInfoKHR::pTileOffsets、pTileSizes（相对码流范围起点；
 *     本驱动把整个 srcBufferRange 原样拷进作业槽的码流块，偏移照样有效）。DataOffset
 *     的基准与库的 StreamLength 相同（vcodec_av1_tile.c 按 Tiles[].DataOffset 与
 *     StreamLength 核对，硬件从首 tile 偏移按 16 字节取整后读）。tile 的行列由排列
 *     算：光栅次序第 i 项的行是 i / TileCols、列是 i % TileCols（dxva2_av1.c 从解析器
 *     的 tile_group_info 取同一对值）。tile 数 1～128、TileCols 与 TileRows 各
 *     1～64、个数等于两者之积，越界拒绝。tile 的宽高（以超块计、不减 1）：
 *     uniform_tile_spacing_flag 为 1 时按序列头的超块大小与本帧编码宽高推导
 *     （规范 6.8.14；RADV 的 get_av1_param 在 uniform 时同此推导，因为 pWidthInSbsMinus1
 *     在 uniform 时不由规范定义），为 0 时取 pWidthInSbsMinus1、pHeightInSbsMinus1
 *     加 1。pMiColStarts、pMiRowStarts 不用（规范注记建议实现忽略它们）。
 *     frameHeaderOffset 只用来核对落在码流范围内（整个范围拷入，帧头 OBU 在 tile
 *     数据之前；库不读它的位置）。
 *
 *     OrderHint、SavedOrderHints：公共层按表面号保存每一帧自己的
 *     OrderHint 与它解码时各参考名的 OrderHint（vcodec_av1_surface_commit），跨帧推导
 *     只读自己保存的那一份（vcodec_av1_state.c 的 rebuild_ref_order_hints）；DXVA 的
 *     图像参数里没有逐参考的 order hint 字段（只有当前帧的 order_hint 与
 *     参考名→槽号→纹理号的两级表）。因此 Vulkan 给的 OrderHints 与各参考槽
 *     VkVideoDecodeAV1DpbSlotInfoKHR 的 StdVideoDecodeAV1ReferenceInfo 只用来交叉核对：
 *     某个参考名指向的表面自己报的 OrderHint 应等于本帧 OrderHints[名字 + 1]，
 *     setup 槽参考信息的 SavedOrderHints[8] 应等于 OrderHints[8]。不一致时以公共层
 *     保存的值为准（库本来就只用自己的表，本函数不写任何逐参考 order hint），
 *     并在录制处写一行（同一原因在进程里只写第一次）。
 *
 *     胶片颗粒：filmGrainSupport 为真且 apply_grain 为 1 时按颗粒
 *     参数填，输出是 VkVideoDecodeInfoKHR::dstPictureResource（公共层的后处理器直接
 *     写它）；VUID 要求它与 setup 图像不同（av1_decode.adoc 第 490～498 行，即使不报
 *     DPB_AND_OUTPUT_DISTINCT 也如此），相同时拒绝并写原因（panvk_video_av1_resources_differ
 *     在录制处核对）。带颗粒的帧不写 pSetupReferenceSlot 的图像：
 *     解码结果不受影响，参考读的是公共层的内部参考面。
 *
 *     限制：本硬件只收 AV1 Main（seq_profile 0）的 8 位与 10 位、4:2:0、非单色；
 *     12 位、其它 profile、其它子采样与单色都拒绝（寄存器库同样拒绝）。
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN 1
#endif
#ifndef NOMINMAX
#define NOMINMAX 1
#endif

/* panvk_video.h 的会话结构在实现段里（会话的编码格式、位深与 profile 要用）。 */
#define PANVK_VIDEO_DEVICE_IMPL 1

#include <windows.h>
#include <dxva.h>

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vk_util.h"
#include "vk_video.h"

#include "util/log.h"
#include "util/macros.h"
#include "util/u_atomic.h"

#include "panvk_video.h"
#include "panvk_video_cmd.h"
#include "panvk_video_dec.h"

/* ------------------------------------------------------------------ */
/* 纯换算函数的接口                                                     */
/* ------------------------------------------------------------------ */

/* 一个参考槽：槽号、该槽图像的有无与 codedExtent、
 * 以及该槽的参考信息里的 OrderHint（VkVideoDecodeAV1DpbSlotInfoKHR 的
 * StdVideoDecodeAV1ReferenceInfo；应用没给这个结构时 has_order_hint 为假）。 */
struct panvk_video_av1_slot {
   int32_t slot_index;
   bool has_picture;
   uint32_t coded_width;
   uint32_t coded_height;
   bool has_order_hint;
   uint8_t order_hint;
};

/* 纯换算函数的输入：StdVideo 图像信息、活跃序列头、当前输出的 codedExtent、槽表、
 * 参考名到槽号的表、tile 数组与码流范围。
 *
 * width、height 是当前输出图像的 codedExtent（VkVideoDecodeInfoKHR::dstPictureResource，
 * radv_video.c 的 get_av1_param 同取法）；超分辨率时这是放大后的宽，内部参考面与
 * tile 网格按水平下采样后的宽算（库的 vcodec_av1_coded_width）。ref_slots[7] 是
 * referenceNameSlotIndices[7]（下标 LAST～ALTREF）：负值表示这一参考名没有参考。
 * stream_bytes 是这一帧的码流范围；frameHeaderOffset 与 tile 偏移都相对它的起点。
 * expected_bit_depth 是会话的亮度位深（8 或 10）；film_grain_support 是会话 profile
 * 的 filmGrainSupport。 */
struct panvk_video_av1_input {
   const StdVideoDecodeAV1PictureInfo *pic_info;
   const StdVideoAV1SequenceHeader *seq;
   uint32_t width;
   uint32_t height;
   /* 会话的 maxDpbSlots：没有 setup 槽时当前图像的表面号取它 */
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

/* 纯换算函数。成功时把图像参数写到 pic、把 tile 数组写到 tiles（至多 tile_cap 项），
 * 回 true。out_hint_mismatch（可为 NULL）收到 order hint 的交叉核对结果：位 0～6 对应
 * 七个参考名，位 7 表示 setup 槽的 SavedOrderHints 与 OrderHints 不一致；不一致不拒绝
 * 这一帧（公共层用自己的表）。out_tile_size_bytes（可为 NULL）收到帧头
 * tile_size_bytes_minus_1 + 1（1～4），由调用方写入 PanVK 参数块并透传给寄存器库。
 * 拒绝时回 false，why 里写一行英文原因（含对象、字段与取值）。调用方先把 pic 与
 * tiles 清零，本函数不读入参里的旧内容。 */
bool
panvk_video_av1_translate(const struct panvk_video_av1_input *in,
                          DXVA_PicParams_AV1 *pic, DXVA_Tile_AV1 *tiles,
                          uint32_t tile_cap, uint32_t *out_hint_mismatch,
                          uint32_t *out_tile_size_bytes,
                          char *why, size_t why_size);

/* 两个视频图像资源是不是同一份（图画视图、层号、codedOffset 与 codedExtent 都相同）。
 * 胶片颗粒帧要求输出与重建图像不同（av1_decode.adoc 第 490～498 行），相同时调用方
 * 拒绝这一帧。任一为 NULL 时回"不同"（没有可比较的重建图像）。 */
bool
panvk_video_av1_resources_differ(const VkVideoPictureResourceInfoKHR *a,
                                 const VkVideoPictureResourceInfoKHR *b);

/* 记录时的换算钩子：panvk_video_cmd_translate_fn 的一份。
 *
 * 它从会话取编码格式、位深与 filmGrainSupport，从活跃序列头（会话参数集对象或内联
 * 参数）取序列级字段，从 pDecodeInfo 取当前输出的 codedExtent、参考槽与参考名映射、
 * Gather 出来的参考 OrderHint 以及 tile 数组，再按 panvk_video_dec.h 的四段算式申请
 * 参数块并调用纯函数。拒绝时 why 写一行原因，记录由 panvk_video_cmd.c 标为不合格。 */
bool
panvk_video_av1_record_translate(struct panvk_video_cmd_buffer *cmd,
                                 VkVideoSessionKHR video_session,
                                 const VkVideoDecodeInfoKHR *pDecodeInfo,
                                 struct panvk_video_cmd_translated *out,
                                 char *why, size_t why_size);

/* ------------------------------------------------------------------ */
/* 原因行                                                               */
/* ------------------------------------------------------------------ */

static bool
reject(char *why, size_t why_size, const char *fmt, ...)
{
   if (why != NULL && why_size != 0) {
      va_list ap;

      va_start(ap, fmt);
      vsnprintf(why, why_size, fmt, ap);
      va_end(ap);
   }

   return false;
}

/* 图像与参考槽的 7 位纹理号上界（公共层 VideoDecoderState.h 的 SURFACE_COUNT 是
 * 128，纹理号 0～127 可用）。 */
#define AV1_TEXTURE_LIMIT 127u

/* 一帧的 tile 数上界（vcodec_av1.h 的 VCODEC_AV1_MAX_TILES；库要求个数等于
 * TileCols × TileRows 且不超过它）。 */
#define AV1_TILE_COUNT_LIMIT 128u

/* tile 的行列上界（vcodec_av1.h 的 VCODEC_AV1_MAX_TILE_COLS 与
 * VCODEC_AV1_MAX_TILE_ROWS 都是 64，DXVA 的 widths[64]、heights[64] 同宽）。 */
#define AV1_TILE_COLS_LIMIT 64u

/* 会话的 maxDpbSlots 上界（7 位纹理号）。解码会话允许 maxDpbSlots 为 0（只用
 * 输出图像、不建 DPB 的全帧内会话）；有 setup 槽或参考槽时仍由
 * [0, maxDpbSlots) 的范围核对拒绝。 */
static bool
av1_slot_limit(uint32_t max_dpb_slots)
{
   return max_dpb_slots <= AV1_TEXTURE_LIMIT;
}

/* 查一个非负槽号在槽表里的那一项；找不到时回 NULL。 */
static const struct panvk_video_av1_slot *
find_slot(const struct panvk_video_av1_input *in, int32_t slot_index)
{
   for (uint32_t i = 0; i < in->ref_count; i++) {
      if (in->refs[i].slot_index == slot_index)
         return &in->refs[i];
   }

   return NULL;
}

/* 一个参考名 i（frame_refs 的下标）指向的表面纹理号：槽号有效且该槽有图像时是槽号，
 * 否则 0xFF（无效纹理号）。 */
static uint32_t
name_texture(const struct panvk_video_av1_input *in, uint32_t i)
{
   const struct panvk_video_av1_slot *slot;

   if (in->ref_slots[i] < 0)
      return 0xFFu;
   slot = find_slot(in, in->ref_slots[i]);
   if (slot == NULL || !slot->has_picture)
      return 0xFFu;
   return (uint32_t)slot->slot_index;
}

/* 超分辨率时的编码宽（规范 5.9.9 的水平下采样）：与库的 vcodec_av1_coded_width
 * 同一算式（(放大宽 × 8 + 分母 / 2) / 分母，不足 16 时取不超过放大宽的 16）。 */
static uint32_t
coded_width(uint32_t width, bool use_superres, uint32_t superres_denom)
{
   uint32_t down;

   if (!use_superres || width == 0u || superres_denom < 9u ||
       superres_denom > 16u)
      return width;
   down = (uint32_t)(((uint64_t)width * 8u + superres_denom / 2u) /
                     superres_denom);
   if (down < 16u)
      down = width < 16u ? width : 16u;
   return down;
}

/* 按超块数取整。 */
static uint32_t
ceil_div(uint32_t a, uint32_t b)
{
   return (a + b - 1u) / b;
}

/* ------------------------------------------------------------------ */
/* 纯换算                                                               */
/* ------------------------------------------------------------------ */

/*
 * 逐字段来源。左边是本函数写的 DXVA 字段，右边两列分别是 FFmpeg 两侧填同一语法
 * 元素的函数：vulkan_av1.c 的 vk_av1_params_fill / vk_av1_start_frame 把应用参数写成
 * StdVideo（含 pTileInfo、pQuantization、pSegmentation、pLoopFilter、pCDEF、
 * pLoopRestoration、pGlobalMotion、pFilmGrain 各子结构与参考名槽号），dxva2_av1.c 的
 * ff_dxva2_av1_fill_picture_parameters 从同一解析器的内部结构写成 DXVA。规范一侧的条目
 * 见 chapters\video\av1_decode.adoc 的 "Std Picture Information" 一节。
 *
 *   width、height
 *       ← 当前输出图像的 codedExtent（radv_video.c 的 get_av1_param 取
 *         dstPictureResource.codedExtent；dxva2 取 avctx->width/height）。超分辨率时
 *         这里是放大后的宽，编码宽由 superres_denom 推出（文件头的 coded_width）。
 *   max_width、max_height
 *       ← 序列头的 max_frame_width_minus_1 / max_frame_height_minus_1 加 1
 *         （dxva2_av1.c 与 radv_video.c 的同一取法）。
 *   CurrPicTextureIndex
 *       ← 当前帧的纹理号 = setup 槽的 slotIndex，没有 setup 槽时用会话的临时号
 *         maxDpbSlots。dxva2_av1.c 用 ff_dxva2_get_surface_index
 *         取同一项（表面号），radv 的 CurrPic 同理。
 *   superres_denom
 *       ← use_superres 为 1 时 coded_denom + 9，为 0 时 8（dxva2_av1.c 的
 *         AV1_SUPERRES_DENOM_MIN 与 AV1_SUPERRES_NUM，radv_video.c 附近
 *         同一算式）；库只收 8～16。
 *   bitdepth、seq_profile
 *       ← 序列头 pColorConfig->BitDepth 与 seq_profile（dxva2 的
 *         get_bit_depth_from_seq、radv 的 pColorConfig->BitDepth 与 seq_profile）。
 *         本函数只收 profile 0、位深 8 与 10，且位深与会话相同。
 *   tiles.cols、tiles.rows、tiles.context_update_id
 *       ← pTileInfo 的 TileCols、TileRows、context_update_tile_id（dxva2 的
 *         frame_header 同名字段）。cols、rows 各 1～64，个数等于 tile 数组项数。
 *   tiles.widths[64]、tiles.heights[64]
 *       ← 每个 tile 的宽、高，以超块计、不减 1（dxva2 写 width_in_sbs_minus_1 加 1）。
 *         uniform_tile_spacing_flag 为 1 时按规范 6.8.14 由超块数与 TileCols/TileRows
 *         推导（radv_video.c 同此推导）；为 0 时取 pWidthInSbsMinus1、pHeightInSbsMinus1
 *         加 1。
 *   coding 的 26 位（dxva2_av1.c 的同一个表达式按位给出）：
 *       use_128x128_superblock ← seq->flags.use_128x128_superblock
 *       intra_edge_filter       ← seq->flags.enable_intra_edge_filter
 *       interintra_compound     ← seq->flags.enable_interintra_compound
 *       masked_compound         ← seq->flags.enable_masked_compound
 *       warped_motion           ← flags.allow_warped_motion（dxva2 取
 *                                 frame_header->allow_warped_motion）
 *       dual_filter             ← seq->flags.enable_dual_filter
 *       jnt_comp                ← seq->flags.enable_jnt_comp
 *       screen_content_tools    ← flags.allow_screen_content_tools
 *       integer_mv              ← flags.force_integer_mv（dxva2 取解析器的
 *                                 force_integer_mv，帧内帧规范强制为 1）
 *       cdef                    ← seq->flags.enable_cdef
 *       restoration             ← seq->flags.enable_restoration
 *       film_grain              ← seq->flags.film_grain_params_present
 *       intrabc                 ← flags.allow_intrabc
 *       high_precision_mv       ← flags.allow_high_precision_mv
 *       switchable_motion_mode  ← flags.is_motion_mode_switchable
 *       filter_intra            ← seq->flags.enable_filter_intra
 *       disable_frame_end_update_cdf ← flags.disable_frame_end_update_cdf
 *       disable_cdf_update      ← flags.disable_cdf_update
 *       reference_mode          ← flags.reference_select
 *       skip_mode               ← flags.skip_mode_present
 *       reduced_tx_set          ← flags.reduced_tx_set
 *       superres                ← flags.use_superres
 *       tx_mode                 ← TxMode（0 ONLY_4X4、1 LARGEST、2 SELECT；库再换成
 *                                 寄存器值 0/3/4）
 *       use_ref_frame_mvs       ← flags.use_ref_frame_mvs
 *       enable_ref_frame_mvs    ← seq->flags.enable_ref_frame_mvs
 *       reference_frame_update  ← refresh_frame_flags 非 0（dxva2 写常量 1 因为它不接
 *                                 show_existing_frame；Vulkan 给了这一项）
 *   format 的各位：
 *       frame_type ← pic->frame_type（0 KEY、1 INTER、2 INTRA_ONLY、3 SWITCH）
 *       show_frame ← 恒 1：vkCmdDecodeVideoKHR 只解显示帧，show_existing_frame 不
 *                    经过解码（radv_video.c 同写 1）
 *       showable_frame ← 恒 1（Vulkan 的 StdVideo 结构没有这一项；radv 同写 1。
 *                       库不读这一位）
 *       subsampling_x/y ← seq->pColorConfig 的两项；mono_chrome ←
 *                        pColorConfig->flags.mono_chrome
 *   primary_ref_frame、order_hint
 *       ← pic 的同名字段（primary_ref_frame 7 表示 PRIMARY_REF_NONE）。
 *   order_hint_bits
 *       ← seq->flags.enable_order_hint 为 1 时 order_hint_bits_minus_1 加 1，否则 0
 *         （dxva2 同一取法；库按 0 表示不启用）。
 *   frame_refs[7]（名字 LAST～ALTREF）
 *       Index：恒为 i（0～6，理由见文件头）。
 *       width/height ← 该参考名槽图像的 codedExtent（；
 *         dxva2 取参考 AVFrame 的 width/height）。没有参考或槽没有图像时 0。
 *       wmmat[6]、wmtype ← pGlobalMotion 的第 i + 1 项（名字 LAST 对应数组下标 1；
 *         dxva2 取 gm_params[AV1_REF_FRAME_LAST + i] 与 gm_type[同一个下标]）。
 *       wminvalid ← 该参考有效且 GmType 是 IDENTITY（0）时为 1，否则 0（Vulkan
 *         不直接给这一位；vdecprobe 的 VpaFillPicParams 按同一规则写，dxva2 取
 *         解析器算出的 gm_invalid）。参考无效时 wmmat/wmtype 也写 0：库对缺失的
 *         参考填当前帧的地址与宽高（vcodec_av1_refs.c 的文件头），这些参数不参与
 *         计算，与探针的填法一致。
 *   RefFrameMapTextureIndex[8]
 *       ← 槽号到纹理号：下标 i（0～6）写该参考名的槽号（无参考时 0xFF），[7] 写
 *         0xFF（文件头的"参考"一段）。库按两级取（vcodec_av1_state.c 的
 *         rebuild_ref_order_hints 与 vcodec_av1_refs.c 的 Slot/Tex）。
 *   loop_filter
 *       filter_level[0..1]、filter_level_u、filter_level_v ←
 *         pLoopFilter->loop_filter_level[0..3]（dxva2 同此四分流）。
 *       sharpness_level ← pLoopFilter->loop_filter_sharpness。
 *       mode_ref_delta_enabled/update ← pLoopFilter 的同名 flags。
 *       delta_lf_multi/delta_lf_present ← pic->flags 的同名位（dxva2 取 frame_header）。
 *       ref_deltas[8] ← pLoopFilter->loop_filter_ref_deltas[0..7]；
 *       mode_deltas[2] ← loop_filter_mode_deltas[0..1]。
 *       delta_lf_res ← pic->delta_lf_res。
 *       frame_restoration_type[3] ← pLoopRestoration->FrameRestorationType[0..2]
 *         （StdVideo 与 DXVA 的编号相同：0 NONE、1 WIENER、2 SGRPROJ、3 SWITCHABLE）。
 *       log2_restoration_unit_size[3] ← 有任何一个平面用环路恢复时为
 *         5 + pLoopRestoration->LoopRestorationSize[i]（DXVA 要 log2(像素单位)，
 *         StdVideo 给的是 log2 - 5；dxva2 写 6 + lr_unit_shift，vdecprobe 写
 *         VpaLog2Floor(像素单位)），否则写 8（库在不启用恢复时不读这三项）。
 *   quantization
 *       delta_q_present ← pic->flags.delta_q_present；delta_q_res ← pic->delta_q_res。
 *       base_qindex ← pQuantization->base_q_idx；
 *       y_dc/u_dc/v_dc/u_ac/v_ac ← DeltaQYDc、DeltaQUDc、DeltaQVDc、DeltaQUAc、
 *         DeltaQVAc。
 *       qm_y/u/v ← using_qmatrix 为 1 时取 pQuantization 的三项，为 0 时三项都写
 *         0xFF（dxva2 与 radv 同一写法；库按 0xFF 表示不用）。
 *   cdef
 *       damping ← cdef_damping_minus_3；bits ← cdef_bits；
 *       y_strengths[i].primary/secondary ← cdef_y_pri_strength[i] /
 *         cdef_y_sec_strength[i]；uv_strengths 同理（6 位与 2 位位域截断，
 *         dxva2 与 vdecprobe 同写）。
 *   interp_filter
 *       ← pic->interpolation_filter 原值。StdVideo 的枚举名与 AV1 规范 6.8.2 的编号在
 *         0/1 两项上不同（头文件写成 EIGHTTAP=0、EIGHTTAP_SMOOTH=1），但参考应用
 *         vulkan_av1.c 与 dxva2_av1.c 都把规范的原始值写进这一项，寄存器库也按规范值
 *         用（vdecprobe 的 VpaFillPicParams 写 Fh->InterpolationFilter），因此原值拷贝。
 *   segmentation
 *       ControlFlags 的四位 ← pic->flags 的 segmentation_enabled、update_map、
 *         temporal_update、update_data（dxva2 取 frame_header->segmentation 的同名项）。
 *       feature_mask[i].mask ← pSegmentation->FeatureEnabled[i]（低 8 位是 8 个 feature
 *         的使能位）；feature_data[i][j] ← pSegmentation->FeatureData[i][j]。
 *         两项都按 StdVideo 的值写，不看 segmentation_enabled：语法元素不出现时应用
 *         按前一帧的值填（ffmpeg 与 dxva2 都照抄，库只在 enabled 为 1 时读）。
 *   film_grain
 *       apply_grain ← flags.apply_grain；scaling_shift_minus8 ←
 *         grain_scaling_minus_8；chroma_scaling_from_luma、overlap_flag、
 *         clip_to_restricted_range ← pFilmGrain->flags 的三位；ar_coeff_lag、
 *         ar_coeff_shift_minus6 ← ar_coeff_lag、ar_coeff_shift_minus_6；
 *         grain_scale_shift ← grain_scale_shift；matrix_coeff_is_identity ←
 *         pColorConfig->matrix_coefficients 为 IDENTITY；grain_seed ← grain_seed；
 *         num_y/cb/cr_points 与 scaling_points 的 count 项 ← 同名数组；
 *         ar_coeffs_y[24]、ar_coeffs_cb/cr[25] ← ar_coeffs_*_plus_128（UCHAR 与 int8
 *         同一位宽，原样拷贝）；cb/cr_mult、cb/cr_luma_mult、cb/cr_offset ← 同名项
 *         （dxva2 同一组赋值）。apply_grain 为 0 时整段保持 0。
 *   Reserved32Bits ← 0。
 *   StatusReportFeedbackNumber ← 恒 1（不进寄存器库；dxva2 也留 0，vdecprobe 逐帧递增）。
 *
 * 片表（n 项 DXVA_Tile_AV1，n 是 tile 数）：
 *   DataOffset、DataSize ← pTileOffsets[i]、pTileSizes[i]（相对码流范围起点；dxva2 写
 *     组偏移加组内偏移与字节数）。row、column ← i / TileCols、i % TileCols（dxva2 取
 *     解析器的 tile_row/tile_column，光栅次序下两值相同）。
 *   Reserved16Bits ← 0；anchor_frame ← 255（DXVA 规定不属于 tile list OBU 的 tile
 *     写 255 [参考: ext-src/ms-learn-dxva-legacy/ns-dxva-dxva_tile_av1.md]，dxva2 与
 *     mesa 的 D3D12 视频在 large_scale_tile 为 0 时也写 0xFF；本库不做大尺度 tile，
 *     收到其余取值时拒绝）；Reserved8Bits ← 0。
 */
bool
panvk_video_av1_translate(const struct panvk_video_av1_input *in,
                          DXVA_PicParams_AV1 *pic, DXVA_Tile_AV1 *tiles,
                          uint32_t tile_cap, uint32_t *out_hint_mismatch,
                          uint32_t *out_tile_size_bytes,
                          char *why, size_t why_size)
{
   const StdVideoDecodeAV1PictureInfo *info;
   const StdVideoAV1SequenceHeader *seq;
   const StdVideoAV1ColorConfig *color;
   const StdVideoAV1TileInfo *tile_info;
   const StdVideoAV1Quantization *quant;
   const StdVideoAV1Segmentation *seg;
   const StdVideoAV1LoopFilter *loop;
   const StdVideoAV1CDEF *cdef;
   const StdVideoAV1LoopRestoration *lr;
   const StdVideoAV1GlobalMotion *gm;
   const StdVideoAV1FilmGrain *grain;
   uint32_t cur_slot;
   uint32_t i, j;
   uint32_t wflags = 0;
   uint32_t superres_denom;
   uint32_t cols, rows, count;
   uint32_t sb_size, cw, sb_cols, sb_rows;
   uint32_t mismatch = 0;

   if (out_hint_mismatch != NULL)
      *out_hint_mismatch = 0u;
   if (out_tile_size_bytes != NULL)
      *out_tile_size_bytes = 0u;

   if (in == NULL || pic == NULL || tiles == NULL)
      return reject(why, why_size, "field=pic/tiles value=NULL: the AV1 "
                    "translate input or one of its outputs is empty");

   info = in->pic_info;
   if (info == NULL)
      return reject(why, why_size, "field=pStdPictureInfo value=NULL: the "
                    "decode info carries no AV1 picture info");
   seq = in->seq;
   if (seq == NULL)
      return reject(why, why_size, "field=pStdSequenceHeader value=NULL: no "
                    "active AV1 sequence header is available for this frame");
   color = seq->pColorConfig;
   if (color == NULL)
      return reject(why, why_size, "field=pColorConfig value=NULL: the "
                    "sequence header carries no color config (the bit depth and "
                    "the subsampling are needed)");

   tile_info = info->pTileInfo;
   quant = info->pQuantization;
   seg = info->pSegmentation;
   loop = info->pLoopFilter;
   cdef = info->pCDEF;
   lr = info->pLoopRestoration;
   gm = info->pGlobalMotion;

   if (tile_info == NULL)
      return reject(why, why_size, "field=pTileInfo value=NULL: the picture "
                    "info carries no tile info");
   if ((uint32_t)tile_info->tile_size_bytes_minus_1 > 3u)
      return reject(why, why_size, "field=tile_size_bytes_minus_1 value=%u: "
                    "the AV1 tile size field is 1..4 bytes",
                    (unsigned)tile_info->tile_size_bytes_minus_1);
   if (quant == NULL)
      return reject(why, why_size, "field=pQuantization value=NULL: the "
                    "picture info carries no quantization");
   if (loop == NULL)
      return reject(why, why_size, "field=pLoopFilter value=NULL: the picture "
                    "info carries no loop filter");
   if (cdef == NULL)
      return reject(why, why_size, "field=pCDEF value=NULL: the picture info "
                    "carries no CDEF parameters");
   /* 环路恢复只在码流打开它（UsesLr）时才用到；关闭时 spec 允许
    * pLoopRestoration 为空（CTS 的 separated 组正是这样交帧的），此时不拒。 */
   if (lr == NULL && info->flags.UsesLr != 0u)
      return reject(why, why_size, "field=pLoopRestoration value=NULL: the "
                    "picture info enables loop restoration but carries no loop "
                    "restoration parameters");
   if (gm == NULL)
      return reject(why, why_size, "field=pGlobalMotion value=NULL: the "
                    "picture info carries no global motion parameters");
   if (info->flags.segmentation_enabled && seg == NULL)
      return reject(why, why_size, "field=pSegmentation value=NULL: the "
                    "picture info enables segmentation but carries no "
                    "segmentation table");

   /* 本硬件只收 Main 的 8 位与 10 位、4:2:0、非单色（寄存器库同样拒绝）。 */
   if ((uint32_t)seq->seq_profile != (uint32_t)STD_VIDEO_AV1_PROFILE_MAIN)
      return reject(why, why_size, "field=seq_profile value=%u: this hardware "
                    "decodes AV1 Main only", (unsigned)seq->seq_profile);
   if (color->BitDepth != 8u && color->BitDepth != 10u)
      return reject(why, why_size, "field=BitDepth value=%u: this hardware "
                    "decodes AV1 at 8 and 10 bits", (unsigned)color->BitDepth);
   if ((uint32_t)color->BitDepth != in->expected_bit_depth)
      return reject(why, why_size, "field=BitDepth value=%u: the sequence "
                    "header names this bit depth but the session was created "
                    "with %u-bit", (unsigned)color->BitDepth,
                    (unsigned)in->expected_bit_depth);
   if (color->subsampling_x != 1u || color->subsampling_y != 1u)
      return reject(why, why_size, "field=subsampling_x value=%u "
                    "field=subsampling_y value=%u: only 4:2:0 is supported by "
                    "this hardware", (unsigned)color->subsampling_x,
                    (unsigned)color->subsampling_y);
   if (color->flags.mono_chrome != 0u)
      return reject(why, why_size, "field=mono_chrome value=%u: monochrome AV1 "
                    "is not supported by this hardware",
                    (unsigned)color->flags.mono_chrome);
   /* matrix_coefficients 是 8 位无符号语法元素（AV1 规范 §5.5.2 / §6.4.2，含 15..255
    * 保留值，例如 argon test1019 的 255）；仅拒超出 8 位域或 StdVideo 哨兵 0x7FFFFFFF。 */
   if ((uint32_t)color->matrix_coefficients > 255u)
      return reject(why, why_size, "field=matrix_coefficients value=%d: out of "
                    "8-bit AV1 matrix_coefficients range (0..255)",
                    (int)color->matrix_coefficients);

   /* 帧型、变换方式、插值滤波与主参考名的取值界（库按两三位字段用它们）。 */
   if ((uint32_t)info->frame_type > (uint32_t)STD_VIDEO_AV1_FRAME_TYPE_SWITCH)
      return reject(why, why_size, "field=frame_type value=%d: not a defined "
                    "AV1 frame type", (int)info->frame_type);
   if ((uint32_t)info->TxMode > (uint32_t)STD_VIDEO_AV1_TX_MODE_SELECT)
      return reject(why, why_size, "field=TxMode value=%d: not a defined AV1 "
                    "transform mode", (int)info->TxMode);
   if ((uint32_t)info->interpolation_filter >
       (uint32_t)STD_VIDEO_AV1_INTERPOLATION_FILTER_SWITCHABLE)
      return reject(why, why_size, "field=interpolation_filter value=%d: not a "
                    "defined AV1 interpolation filter",
                    (int)info->interpolation_filter);
   if (info->primary_ref_frame > 7u)
      return reject(why, why_size, "field=primary_ref_frame value=%u: the "
                    "syntax element is 3 bits (7 is PRIMARY_REF_NONE)",
                    (unsigned)info->primary_ref_frame);
   if (info->delta_q_res > 3u)
      return reject(why, why_size, "field=delta_q_res value=%u: the syntax "
                    "element is 2 bits", (unsigned)info->delta_q_res);
   if (info->delta_lf_res > 3u)
      return reject(why, why_size, "field=delta_lf_res value=%u: the syntax "
                    "element is 2 bits", (unsigned)info->delta_lf_res);

   {
      uint32_t bits = seq->flags.enable_order_hint
                         ? (uint32_t)seq->order_hint_bits_minus_1 + 1u
                         : 0u;

      if (bits > 8u)
         return reject(why, why_size, "field=order_hint_bits_minus_1 value=%u: "
                       "AV1 order hints carry at most 8 bits",
                       (unsigned)seq->order_hint_bits_minus_1);
   }

   /* 输出尺寸、当前帧的表面号与槽表。 */
   if (in->width == 0u || in->height == 0u)
      return reject(why, why_size, "field=codedExtent value=%ux%u: the output "
                    "picture needs a non-zero coded extent",
                    (unsigned)in->width, (unsigned)in->height);
   if (!av1_slot_limit(in->max_dpb_slots))
      return reject(why, why_size, "field=maxDpbSlots value=%u: the DXVA "
                    "texture number holds 7 bits",
                    (unsigned)in->max_dpb_slots);

   if (in->has_setup) {
      if (!panvk_video_cmd_slot_in_range(in->setup_slot, in->max_dpb_slots))
         return reject(why, why_size, "field=slotIndex value=%d: the setup "
                       "reference slot is outside [0, %u)",
                       (int)in->setup_slot, (unsigned)in->max_dpb_slots);
      cur_slot = (uint32_t)in->setup_slot;
   } else {
      cur_slot = in->max_dpb_slots;
   }
   if (cur_slot > AV1_TEXTURE_LIMIT)
      return reject(why, why_size, "field=CurrPicTextureIndex value=%u: the "
                    "DXVA texture number holds 7 bits", (unsigned)cur_slot);

   if (in->ref_count > STD_VIDEO_AV1_REFS_PER_FRAME)
      return reject(why, why_size, "field=referenceSlotCount value=%u: AV1 "
                    "names at most %u references", (unsigned)in->ref_count,
                    (unsigned)STD_VIDEO_AV1_REFS_PER_FRAME);
   if (in->ref_count != 0u && in->refs == NULL)
      return reject(why, why_size, "field=pReferenceSlots value=NULL: the "
                    "reference count is %u", (unsigned)in->ref_count);
   for (i = 0; i < in->ref_count; i++) {
      if (!panvk_video_cmd_slot_in_range(in->refs[i].slot_index,
                                         in->max_dpb_slots))
         return reject(why, why_size, "field=pReferenceSlots[%u].slotIndex "
                       "value=%d: the slot is outside [0, %u)", (unsigned)i,
                       (int)in->refs[i].slot_index,
                       (unsigned)in->max_dpb_slots);
   }

   /* 参考名的槽号：负值没有参考；非负值必须出现在槽表里（VUID 10809）。 */
   for (i = 0; i < STD_VIDEO_AV1_REFS_PER_FRAME; i++) {
      if (in->ref_slots[i] >= 0 &&
          (uint32_t)in->ref_slots[i] >= in->max_dpb_slots)
         return reject(why, why_size, "field=referenceNameSlotIndices[%u] "
                       "value=%d: the slot is outside [0, %u)", (unsigned)i,
                       (int)in->ref_slots[i], (unsigned)in->max_dpb_slots);
      if (in->ref_slots[i] >= 0 && find_slot(in, in->ref_slots[i]) == NULL)
         return reject(why, why_size, "field=referenceNameSlotIndices[%u] "
                       "value=%d: no element of pReferenceSlots has this "
                       "slotIndex", (unsigned)i, (int)in->ref_slots[i]);
   }

   /* 超分辨率：分母 8～16（库拒绝其它取值）；编码宽按水平下采样算。 */
   if (info->flags.use_superres && info->coded_denom > 7u)
      return reject(why, why_size, "field=coded_denom value=%u: the syntax "
                    "element is 3 bits", (unsigned)info->coded_denom);
   superres_denom = info->flags.use_superres ? (uint32_t)info->coded_denom + 9u
                                             : 8u;
   if (superres_denom < 8u || superres_denom > 16u)
      return reject(why, why_size, "field=superres_denom value=%u: this "
                    "hardware takes 8..16", (unsigned)superres_denom);

   sb_size = seq->flags.use_128x128_superblock ? 128u : 64u;
   cw = coded_width(in->width, info->flags.use_superres != 0u, superres_denom);
   /* 逐帧编码宽高的下界按 AV1 规范 5.9.8 与 MPP 取 16（vcodec_av1.h 的
    * VCODEC_AV1_FRAME_MIN_DIM）；建解码器缓冲分配的布局下界仍是 64。 */
   if (cw < 16u || in->height < 16u)
      return reject(why, why_size, "field=coded_width value=%u field=height "
                    "value=%u: a frame must be at least 16x16",
                    (unsigned)cw, (unsigned)in->height);

   /* tile：个数 1～128，行列 1～64 且个数等于两者之积。 */
   if (in->stream_bytes == 0u)
      return reject(why, why_size, "field=srcBufferRange value=0: a frame needs "
                    "a non-empty bitstream range");
   if (in->frame_header_offset >= in->stream_bytes)
      return reject(why, why_size, "field=frameHeaderOffset value=%u "
                    "field=srcBufferRange value=%u: the frame header OBU must "
                    "lie inside the bitstream range",
                    (unsigned)in->frame_header_offset,
                    (unsigned)in->stream_bytes);
   if (in->tile_count == 0u || in->tile_count > AV1_TILE_COUNT_LIMIT)
      return reject(why, why_size, "field=tileCount value=%u: this hardware "
                    "takes 1..%u tiles per frame", (unsigned)in->tile_count,
                    (unsigned)AV1_TILE_COUNT_LIMIT);
   if (in->tile_count > tile_cap)
      return reject(why, why_size, "field=tileCount value=%u: the output tile "
                    "array holds %u entries", (unsigned)in->tile_count,
                    (unsigned)tile_cap);
   if (in->tile_offsets == NULL || in->tile_sizes == NULL)
      return reject(why, why_size, "field=pTileOffsets value=%s "
                    "field=pTileSizes value=%s: the tile count is %u",
                    in->tile_offsets == NULL ? "NULL" : "set",
                    in->tile_sizes == NULL ? "NULL" : "set",
                    (unsigned)in->tile_count);

   cols = tile_info->TileCols;
   rows = tile_info->TileRows;
   if (cols == 0u || cols > AV1_TILE_COLS_LIMIT)
      return reject(why, why_size, "field=TileCols value=%u: this hardware "
                    "takes 1..%u tile columns", (unsigned)cols,
                    (unsigned)AV1_TILE_COLS_LIMIT);
   if (rows == 0u || rows > AV1_TILE_COLS_LIMIT)
      return reject(why, why_size, "field=TileRows value=%u: this hardware "
                    "takes 1..%u tile rows", (unsigned)rows,
                    (unsigned)AV1_TILE_COLS_LIMIT);
   count = cols * rows;
   if (count != in->tile_count)
      return reject(why, why_size, "field=tileCount value=%u "
                    "TileCols value=%u TileRows value=%u: the tile count must "
                    "equal TileCols * TileRows", (unsigned)in->tile_count,
                    (unsigned)cols, (unsigned)rows);
   if (tile_info->context_update_tile_id >= count)
      return reject(why, why_size, "field=context_update_tile_id value=%u: the "
                    "frame has %u tiles",
                    (unsigned)tile_info->context_update_tile_id,
                    (unsigned)count);

   /* 覆盖范围：越界、乱序与重叠（vcodec_av1_tile.c 在库一侧再核一次）。 */
   {
      uint32_t prev_end = in->tile_offsets[0];

      for (i = 0; i < in->tile_count; i++) {
         const uint32_t start = in->tile_offsets[i];
         const uint32_t size = in->tile_sizes[i];

         if (start > in->stream_bytes)
            return reject(why, why_size, "field=pTileOffsets[%u] value=%u "
                          "field=srcBufferRange value=%u: the tile starts past "
                          "the bitstream range", (unsigned)i, (unsigned)start,
                          (unsigned)in->stream_bytes);
         if (size == 0u || size > in->stream_bytes - start)
            return reject(why, why_size, "field=pTileSizes[%u] value=%u "
                          "field=pTileOffsets[%u] value=%u "
                          "field=srcBufferRange value=%u: the tile must be "
                          "non-empty and inside the bitstream range",
                          (unsigned)i, (unsigned)size, (unsigned)i,
                          (unsigned)start, (unsigned)in->stream_bytes);
         if (i > 0u) {
            if (start < in->tile_offsets[i - 1u])
               return reject(why, why_size, "field=pTileOffsets[%u] value=%u: "
                             "the tiles are not in raster order", (unsigned)i,
                             (unsigned)start);
            if (start < prev_end)
               return reject(why, why_size, "field=pTileOffsets[%u] value=%u: "
                             "this tile overlaps the previous tile ending at "
                             "%u", (unsigned)i, (unsigned)start,
                             (unsigned)prev_end);
         }
         if (start + size > prev_end)
            prev_end = start + size;
      }
   }

   /* 图像参数。先清零：保留字段与未用的项保持 0。 */
   memset(pic, 0, sizeof(*pic));
   pic->width = in->width;
   pic->height = in->height;
   pic->max_width = (uint32_t)seq->max_frame_width_minus_1 + 1u;
   pic->max_height = (uint32_t)seq->max_frame_height_minus_1 + 1u;
   pic->CurrPicTextureIndex = (UCHAR)cur_slot;
   pic->superres_denom = (UCHAR)superres_denom;
   pic->bitdepth = (UCHAR)color->BitDepth;
   pic->seq_profile = (UCHAR)seq->seq_profile;

   pic->tiles.cols = (UCHAR)cols;
   pic->tiles.rows = (UCHAR)rows;
   pic->tiles.context_update_id = (USHORT)tile_info->context_update_tile_id;
   if (tile_info->flags.uniform_tile_spacing_flag) {
      uint32_t tile_w, tile_h, sum;

      sb_cols = ceil_div(cw, sb_size);
      sb_rows = ceil_div(in->height, sb_size);
      if (cols > sb_cols || rows > sb_rows)
         return reject(why, why_size, "field=TileCols value=%u "
                       "TileRows value=%u: the uniform spacing names more "
                       "tiles than the frame's %ux%u superblocks",
                       (unsigned)cols, (unsigned)rows, (unsigned)sb_cols,
                       (unsigned)sb_rows);
      tile_w = ceil_div(sb_cols, cols);
      sum = 0u;
      for (i = 0u; (i + 1u) < cols; i++) {
         pic->tiles.widths[i] = (USHORT)tile_w;
         sum += tile_w;
      }
      pic->tiles.widths[cols - 1u] = (USHORT)(sb_cols - sum);
      if (pic->tiles.widths[cols - 1u] == 0u)
         return reject(why, why_size, "field=TileCols value=%u: uniform "
                       "spacing leaves the last tile column empty on %u "
                       "superblocks", (unsigned)cols, (unsigned)sb_cols);
      tile_h = ceil_div(sb_rows, rows);
      sum = 0u;
      for (i = 0u; (i + 1u) < rows; i++) {
         pic->tiles.heights[i] = (USHORT)tile_h;
         sum += tile_h;
      }
      pic->tiles.heights[rows - 1u] = (USHORT)(sb_rows - sum);
      if (pic->tiles.heights[rows - 1u] == 0u)
         return reject(why, why_size, "field=TileRows value=%u: uniform "
                       "spacing leaves the last tile row empty on %u "
                       "superblocks", (unsigned)rows, (unsigned)sb_rows);
   } else {
      if (tile_info->pWidthInSbsMinus1 == NULL ||
          tile_info->pHeightInSbsMinus1 == NULL)
         return reject(why, why_size, "field=pWidthInSbsMinus1 value=%s "
                       "field=pHeightInSbsMinus1 value=%s: uniform tile "
                       "spacing is off, so the per-tile superblock sizes are "
                       "needed",
                       tile_info->pWidthInSbsMinus1 == NULL ? "NULL" : "set",
                       tile_info->pHeightInSbsMinus1 == NULL ? "NULL" : "set");
      for (i = 0; i < cols; i++) {
         const uint32_t w = (uint32_t)tile_info->pWidthInSbsMinus1[i] + 1u;

         if (w > AV1_TILE_COLS_LIMIT)
            return reject(why, why_size, "field=pWidthInSbsMinus1[%u] value=%u: "
                          "a tile spans at most %u superblocks", (unsigned)i,
                          (unsigned)tile_info->pWidthInSbsMinus1[i],
                          (unsigned)AV1_TILE_COLS_LIMIT);
         pic->tiles.widths[i] = (USHORT)w;
      }
      for (i = 0; i < rows; i++) {
         const uint32_t h = (uint32_t)tile_info->pHeightInSbsMinus1[i] + 1u;

         if (h > AV1_TILE_COLS_LIMIT)
            return reject(why, why_size, "field=pHeightInSbsMinus1[%u] "
                          "value=%u: a tile spans at most %u superblocks",
                          (unsigned)i,
                          (unsigned)tile_info->pHeightInSbsMinus1[i],
                          (unsigned)AV1_TILE_COLS_LIMIT);
         pic->tiles.heights[i] = (USHORT)h;
      }
   }

   wflags |= (uint32_t)(seq->flags.use_128x128_superblock & 1u) << 0;
   wflags |= (uint32_t)(seq->flags.enable_intra_edge_filter & 1u) << 1;
   wflags |= (uint32_t)(seq->flags.enable_interintra_compound & 1u) << 2;
   wflags |= (uint32_t)(seq->flags.enable_masked_compound & 1u) << 3;
   wflags |= (uint32_t)(info->flags.allow_warped_motion & 1u) << 4;
   wflags |= (uint32_t)(seq->flags.enable_dual_filter & 1u) << 5;
   wflags |= (uint32_t)(seq->flags.enable_jnt_comp & 1u) << 6;
   wflags |= (uint32_t)(info->flags.allow_screen_content_tools & 1u) << 7;
   wflags |= (uint32_t)(info->flags.force_integer_mv & 1u) << 8;
   wflags |= (uint32_t)(seq->flags.enable_cdef & 1u) << 9;
   wflags |= (uint32_t)(seq->flags.enable_restoration & 1u) << 10;
   wflags |= (uint32_t)(seq->flags.film_grain_params_present & 1u) << 11;
   wflags |= (uint32_t)(info->flags.allow_intrabc & 1u) << 12;
   wflags |= (uint32_t)(info->flags.allow_high_precision_mv & 1u) << 13;
   wflags |= (uint32_t)(info->flags.is_motion_mode_switchable & 1u) << 14;
   wflags |= (uint32_t)(seq->flags.enable_filter_intra & 1u) << 15;
   wflags |= (uint32_t)(info->flags.disable_frame_end_update_cdf & 1u) << 16;
   wflags |= (uint32_t)(info->flags.disable_cdf_update & 1u) << 17;
   wflags |= (uint32_t)(info->flags.reference_select & 1u) << 18;
   wflags |= (uint32_t)(info->flags.skip_mode_present & 1u) << 19;
   wflags |= (uint32_t)(info->flags.reduced_tx_set & 1u) << 20;
   wflags |= (uint32_t)(info->flags.use_superres & 1u) << 21;
   wflags |= ((uint32_t)info->TxMode & 3u) << 22;
   wflags |= (uint32_t)(info->flags.use_ref_frame_mvs & 1u) << 24;
   wflags |= (uint32_t)(seq->flags.enable_ref_frame_mvs & 1u) << 25;
   wflags |= (uint32_t)(info->refresh_frame_flags != 0u ? 1u : 0u) << 26;
   pic->coding.CodingParamToolFlags = wflags;

   pic->format.frame_type = (UCHAR)((uint32_t)info->frame_type & 3u);
   pic->format.show_frame = 1u;
   pic->format.showable_frame = 1u;
   pic->format.subsampling_x = (UCHAR)(color->subsampling_x & 1u);
   pic->format.subsampling_y = (UCHAR)(color->subsampling_y & 1u);
   pic->format.mono_chrome = (UCHAR)(color->flags.mono_chrome & 1u);

   pic->primary_ref_frame = (UCHAR)info->primary_ref_frame;
   pic->order_hint = info->OrderHint;
   pic->order_hint_bits = (UCHAR)(seq->flags.enable_order_hint
                                     ? (uint32_t)seq->order_hint_bits_minus_1 + 1u
                                     : 0u);

   /* 参考：Index 恒为参考名下标；宽高取该槽图像的 codedExtent；全局运动取
    * pGlobalMotion 的名字下标（LAST 是 1）；无效参考的全局运动写 0。 */
   for (i = 0; i < STD_VIDEO_AV1_NUM_REF_FRAMES; i++) {
      if (i < STD_VIDEO_AV1_REFS_PER_FRAME) {
         const uint32_t tex = name_texture(in, i);
         const struct panvk_video_av1_slot *slot =
            tex != 0xFFu ? find_slot(in, in->ref_slots[i]) : NULL;

         pic->frame_refs[i].Index = (UCHAR)i;
         pic->RefFrameMapTextureIndex[i] = (UCHAR)tex;
         if (slot != NULL && slot->has_picture) {
            const uint32_t name = i + 1u;
            int32_t mat[6];

            pic->frame_refs[i].width = slot->coded_width;
            pic->frame_refs[i].height = slot->coded_height;
            for (j = 0; j < 6u; j++) {
               mat[j] = gm->gm_params[name][j];
               pic->frame_refs[i].wmmat[j] = mat[j];
            }
            pic->frame_refs[i].wmtype = (UCHAR)(gm->GmType[name] & 3u);
            pic->frame_refs[i].wminvalid =
               (UCHAR)(gm->GmType[name] == 0u ? 1u : 0u);
         }
         continue;
      }
      pic->RefFrameMapTextureIndex[i] = 0xFFu;
   }

   /* order hint 的交叉核对：参考名 i 指向的表面自己报的 OrderHint 应等于本帧
    * OrderHints[i + 1]；setup 槽的 SavedOrderHints[8] 应等于 OrderHints[8]。 */
   for (i = 0; i < STD_VIDEO_AV1_REFS_PER_FRAME; i++) {
      const struct panvk_video_av1_slot *slot;

      if (in->ref_slots[i] < 0)
         continue;
      slot = find_slot(in, in->ref_slots[i]);
      if (slot == NULL || !slot->has_order_hint)
         continue;
      if (slot->order_hint != info->OrderHints[i + 1u])
         mismatch |= 1u << i;
   }
   if (in->has_saved_order_hints) {
      for (j = 0; j < STD_VIDEO_AV1_NUM_REF_FRAMES; j++) {
         if (in->saved_order_hints[j] != info->OrderHints[j]) {
            mismatch |= 1u << 7;
            break;
         }
      }
   }
   if (out_hint_mismatch != NULL)
      *out_hint_mismatch = mismatch;

   /* 环路滤波、环路恢复与量化。 */
   pic->loop_filter.filter_level[0] = loop->loop_filter_level[0];
   pic->loop_filter.filter_level[1] = loop->loop_filter_level[1];
   pic->loop_filter.filter_level_u = loop->loop_filter_level[2];
   pic->loop_filter.filter_level_v = loop->loop_filter_level[3];
   pic->loop_filter.sharpness_level = loop->loop_filter_sharpness;
   pic->loop_filter.mode_ref_delta_enabled =
      (UCHAR)(loop->flags.loop_filter_delta_enabled & 1u);
   pic->loop_filter.mode_ref_delta_update =
      (UCHAR)(loop->flags.loop_filter_delta_update & 1u);
   pic->loop_filter.delta_lf_multi = (UCHAR)(info->flags.delta_lf_multi & 1u);
   pic->loop_filter.delta_lf_present = (UCHAR)(info->flags.delta_lf_present & 1u);
   for (i = 0; i < STD_VIDEO_AV1_TOTAL_REFS_PER_FRAME; i++)
      pic->loop_filter.ref_deltas[i] = (CHAR)loop->loop_filter_ref_deltas[i];
   for (i = 0; i < STD_VIDEO_AV1_LOOP_FILTER_ADJUSTMENTS; i++)
      pic->loop_filter.mode_deltas[i] = (CHAR)loop->loop_filter_mode_deltas[i];
   pic->loop_filter.delta_lf_res = (UCHAR)info->delta_lf_res;
   {
      uint32_t uses_lr = 0u;
      const bool have_lr = lr != NULL;

      for (i = 0; i < 3u && have_lr; i++) {
         /* StdVideo 的枚举"未定"取值（0x7FFFFFFF）不是语法元素的取值：拒。 */
         if ((uint32_t)lr->FrameRestorationType[i] >
             (uint32_t)STD_VIDEO_AV1_FRAME_RESTORATION_TYPE_SWITCHABLE)
            return reject(why, why_size, "field=FrameRestorationType[%u] "
                          "value=%d: not a defined AV1 frame restoration type",
                          (unsigned)i, (int)lr->FrameRestorationType[i]);
         if ((uint32_t)lr->FrameRestorationType[i] !=
             (uint32_t)STD_VIDEO_AV1_FRAME_RESTORATION_TYPE_NONE)
            uses_lr = 1u;
      }
      for (i = 0; i < 3u; i++) {
         /* 没有表（UsesLr 为 0）时三个平面都是"无恢复"、log2 单位按 8 写。 */
         pic->loop_filter.frame_restoration_type[i] =
            have_lr ? (UCHAR)((uint32_t)lr->FrameRestorationType[i] & 3u) : 0u;
         if (have_lr && uses_lr) {
            const uint32_t log2 =
                (uint32_t)lr->LoopRestorationSize[i] + 5u;

            if (log2 < 5u || log2 > 8u)
               return reject(why, why_size, "field=LoopRestorationSize[%u] "
                             "value=%u: this hardware takes log2 units 5..8",
                             (unsigned)i,
                             (unsigned)lr->LoopRestorationSize[i]);
            pic->loop_filter.log2_restoration_unit_size[i] = (USHORT)log2;
         } else {
            pic->loop_filter.log2_restoration_unit_size[i] = 8u;
         }
      }
   }

   pic->quantization.delta_q_present =
      (UCHAR)(info->flags.delta_q_present & 1u);
   pic->quantization.delta_q_res = (UCHAR)info->delta_q_res;
   pic->quantization.base_qindex = quant->base_q_idx;
   pic->quantization.y_dc_delta_q = (CHAR)quant->DeltaQYDc;
   pic->quantization.u_dc_delta_q = (CHAR)quant->DeltaQUDc;
   pic->quantization.v_dc_delta_q = (CHAR)quant->DeltaQVDc;
   pic->quantization.u_ac_delta_q = (CHAR)quant->DeltaQUAc;
   pic->quantization.v_ac_delta_q = (CHAR)quant->DeltaQVAc;
   if (quant->flags.using_qmatrix) {
      pic->quantization.qm_y = quant->qm_y;
      pic->quantization.qm_u = quant->qm_u;
      pic->quantization.qm_v = quant->qm_v;
   } else {
      pic->quantization.qm_y = 0xFFu;
      pic->quantization.qm_u = 0xFFu;
      pic->quantization.qm_v = 0xFFu;
   }

   pic->cdef.damping = (UCHAR)(cdef->cdef_damping_minus_3 & 3u);
   pic->cdef.bits = (UCHAR)(cdef->cdef_bits & 3u);
   for (i = 0; i < STD_VIDEO_AV1_MAX_CDEF_FILTER_STRENGTHS; i++) {
      pic->cdef.y_strengths[i].primary = (UCHAR)(cdef->cdef_y_pri_strength[i] & 0x3Fu);
      pic->cdef.y_strengths[i].secondary = (UCHAR)(cdef->cdef_y_sec_strength[i] & 3u);
      pic->cdef.uv_strengths[i].primary = (UCHAR)(cdef->cdef_uv_pri_strength[i] & 0x3Fu);
      pic->cdef.uv_strengths[i].secondary = (UCHAR)(cdef->cdef_uv_sec_strength[i] & 3u);
   }

   pic->interp_filter = (UCHAR)info->interpolation_filter;

   if (seg != NULL) {
      pic->segmentation.enabled =
         (UCHAR)(info->flags.segmentation_enabled & 1u);
      pic->segmentation.update_map =
         (UCHAR)(info->flags.segmentation_update_map & 1u);
      pic->segmentation.update_data =
         (UCHAR)(info->flags.segmentation_update_data & 1u);
      pic->segmentation.temporal_update =
         (UCHAR)(info->flags.segmentation_temporal_update & 1u);
      for (i = 0; i < STD_VIDEO_AV1_MAX_SEGMENTS; i++) {
         pic->segmentation.feature_mask[i].mask =
            (UCHAR)(seg->FeatureEnabled[i] & 0xFFu);
         for (j = 0; j < STD_VIDEO_AV1_SEG_LVL_MAX; j++)
            pic->segmentation.feature_data[i][j] =
               (SHORT)seg->FeatureData[i][j];
      }
   }

   /* 胶片颗粒：只在 filmGrainSupport 为真且 apply_grain 为 1 时填。 */
   if (info->flags.apply_grain) {
      uint32_t gflags = 0;

      if (!in->film_grain_support)
         return reject(why, why_size, "field=apply_grain value=1: the session "
                       "profile was created with filmGrainSupport "
                       "VK_FALSE, so this driver cannot apply film grain");
      if (!seq->flags.film_grain_params_present)
         return reject(why, why_size, "field=film_grain_params_present "
                       "value=0: the sequence header does not carry film grain "
                       "parameters but this frame applies grain");
      grain = info->pFilmGrain;
      if (grain == NULL)
         return reject(why, why_size, "field=pFilmGrain value=NULL: the "
                       "picture info applies film grain but carries no grain "
                       "parameters");
      if (grain->num_y_points > STD_VIDEO_AV1_MAX_NUM_Y_POINTS)
         return reject(why, why_size, "field=num_y_points value=%u: at most "
                       "%u luma scaling points", (unsigned)grain->num_y_points,
                       (unsigned)STD_VIDEO_AV1_MAX_NUM_Y_POINTS);
      if (grain->num_cb_points > STD_VIDEO_AV1_MAX_NUM_CB_POINTS ||
          grain->num_cr_points > STD_VIDEO_AV1_MAX_NUM_CR_POINTS)
         return reject(why, why_size, "field=num_cb_points value=%u "
                       "field=num_cr_points value=%u: at most %u chroma "
                       "scaling points", (unsigned)grain->num_cb_points,
                       (unsigned)grain->num_cr_points,
                       (unsigned)STD_VIDEO_AV1_MAX_NUM_CB_POINTS);

      gflags |= 1u << 0; /* apply_grain */
      gflags |= (uint32_t)(grain->grain_scaling_minus_8 & 3u) << 1;
      gflags |= (uint32_t)(grain->flags.chroma_scaling_from_luma & 1u) << 3;
      gflags |= (uint32_t)(grain->ar_coeff_lag & 3u) << 4;
      gflags |= (uint32_t)(grain->ar_coeff_shift_minus_6 & 3u) << 6;
      gflags |= (uint32_t)(grain->grain_scale_shift & 3u) << 8;
      gflags |= (uint32_t)(grain->flags.overlap_flag & 1u) << 10;
      gflags |= (uint32_t)(grain->flags.clip_to_restricted_range & 1u) << 11;
      gflags |= (uint32_t)(color->matrix_coefficients ==
                                   STD_VIDEO_AV1_MATRIX_COEFFICIENTS_IDENTITY
                              ? 1u
                              : 0u)
                << 12;
      pic->film_grain.ControlFlags = (USHORT)gflags;
      pic->film_grain.grain_seed = grain->grain_seed;
      pic->film_grain.num_y_points = grain->num_y_points;
      for (i = 0; i < grain->num_y_points; i++) {
         pic->film_grain.scaling_points_y[i][0] = grain->point_y_value[i];
         pic->film_grain.scaling_points_y[i][1] = grain->point_y_scaling[i];
      }
      pic->film_grain.num_cb_points = grain->num_cb_points;
      for (i = 0; i < grain->num_cb_points; i++) {
         pic->film_grain.scaling_points_cb[i][0] = grain->point_cb_value[i];
         pic->film_grain.scaling_points_cb[i][1] = grain->point_cb_scaling[i];
      }
      pic->film_grain.num_cr_points = grain->num_cr_points;
      for (i = 0; i < grain->num_cr_points; i++) {
         pic->film_grain.scaling_points_cr[i][0] = grain->point_cr_value[i];
         pic->film_grain.scaling_points_cr[i][1] = grain->point_cr_scaling[i];
      }
      for (i = 0; i < STD_VIDEO_AV1_MAX_NUM_POS_LUMA; i++)
         pic->film_grain.ar_coeffs_y[i] = (UCHAR)grain->ar_coeffs_y_plus_128[i];
      for (i = 0; i < STD_VIDEO_AV1_MAX_NUM_POS_CHROMA; i++) {
         pic->film_grain.ar_coeffs_cb[i] = (UCHAR)grain->ar_coeffs_cb_plus_128[i];
         pic->film_grain.ar_coeffs_cr[i] = (UCHAR)grain->ar_coeffs_cr_plus_128[i];
      }
      pic->film_grain.cb_mult = grain->cb_mult;
      pic->film_grain.cb_luma_mult = grain->cb_luma_mult;
      pic->film_grain.cr_mult = grain->cr_mult;
      pic->film_grain.cr_luma_mult = grain->cr_luma_mult;
      pic->film_grain.cb_offset = (SHORT)grain->cb_offset;
      pic->film_grain.cr_offset = (SHORT)grain->cr_offset;
   }

   pic->Reserved32Bits = 0;
   pic->StatusReportFeedbackNumber = 1;

   /* 片表：位置与长度取应用给的数组，行列由光栅次序与 TileCols 算出。 */
   for (i = 0; i < in->tile_count; i++) {
      memset(&tiles[i], 0, sizeof(tiles[i]));
      tiles[i].DataOffset = in->tile_offsets[i];
      tiles[i].DataSize = in->tile_sizes[i];
      tiles[i].row = (USHORT)(i / cols);
      tiles[i].column = (USHORT)(i % cols);
      /* 255：不属于 tile list OBU 的 tile 的 anchor_frame 取值（DXVA 规定）。 */
      tiles[i].anchor_frame = 0xFFu;
   }

   if (out_tile_size_bytes != NULL)
      *out_tile_size_bytes = (uint32_t)tile_info->tile_size_bytes_minus_1 + 1u;
   return true;
}

/* ------------------------------------------------------------------ */
/* 两个图像资源是否同一份                                               */
/* ------------------------------------------------------------------ */

bool
panvk_video_av1_resources_differ(const VkVideoPictureResourceInfoKHR *a,
                                 const VkVideoPictureResourceInfoKHR *b)
{
   if (a == NULL || b == NULL)
      return true;
   return a->imageViewBinding != b->imageViewBinding ||
          a->baseArrayLayer != b->baseArrayLayer ||
          a->codedOffset.x != b->codedOffset.x ||
          a->codedOffset.y != b->codedOffset.y ||
          a->codedExtent.width != b->codedExtent.width ||
          a->codedExtent.height != b->codedExtent.height;
}

/* ------------------------------------------------------------------ */
/* 记录时的换算                                                         */
/* ------------------------------------------------------------------ */

/* order hint 交叉核对不一致的行：同一原因在进程里只写第一次。 */
static uint32_t av1_hint_mismatch_count;

/* 会话的编码格式与位深：AV1 main 的位深由会话创建时的 profile 定（8 或 10）。 */
static bool
session_shape(const struct panvk_video_session *session, uint32_t *out_bit_depth,
              bool *out_grain, char *why, size_t why_size)
{
   if (session->codec != PANVK_VIDEO_CODEC_AV1_MAIN)
      return reject(why, why_size, "field=codec value=%u: the session is not an "
                    "AV1 Main decode session", (unsigned)session->codec);

   if (session->vk.luma_bit_depth == VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR)
      *out_bit_depth = 10u;
   else if (session->vk.luma_bit_depth == VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR)
      *out_bit_depth = 8u;
   else
      return reject(why, why_size, "field=lumaBitDepth value=0x%x: the AV1 "
                    "session has neither an 8-bit nor a 10-bit profile",
                    (unsigned)session->vk.luma_bit_depth);

   *out_grain = session->vk.av1.film_grain_support != 0;
   return true;
}

/* 活跃序列头：maintenance2 的内联参数优先（会话带 INLINE 位时），否则取会话参数集
 * 对象里深拷贝的那一份（vk_video_deep_copy_av1_seq_hdr 把 pColorConfig 与
 * pTimingInfo 指回对象自己的成员）。 */
static const StdVideoAV1SequenceHeader *
session_sequence_header(const struct vk_video_session *session,
                        VkVideoSessionParametersKHR handle,
                        const VkVideoDecodeInfoKHR *pDecodeInfo)
{
   const StdVideoAV1SequenceHeader *seq = NULL;

   if (session->flags & VK_VIDEO_SESSION_CREATE_INLINE_SESSION_PARAMETERS_BIT_KHR) {
      const VkVideoDecodeAV1InlineSessionParametersInfoKHR *inline_info =
         vk_find_struct_const(pDecodeInfo->pNext,
                              VIDEO_DECODE_AV1_INLINE_SESSION_PARAMETERS_INFO_KHR);

      if (inline_info != NULL)
         seq = inline_info->pStdSequenceHeader;
   }
   if (seq == NULL && handle != VK_NULL_HANDLE) {
      const struct vk_video_session_parameters *params =
         vk_video_session_parameters_from_handle(handle);

      if (params != NULL)
         seq = &params->av1_dec.seq_hdr.base;
   }

   return seq;
}

bool
panvk_video_av1_record_translate(struct panvk_video_cmd_buffer *cmd,
                                 VkVideoSessionKHR video_session,
                                 const VkVideoDecodeInfoKHR *pDecodeInfo,
                                 struct panvk_video_cmd_translated *out,
                                 char *why, size_t why_size)
{
   struct vk_video_session *session = vk_video_session_from_handle(video_session);
   const VkVideoDecodeAV1PictureInfoKHR *pic_info;
   const StdVideoDecodeAV1PictureInfo *info;
   const StdVideoAV1SequenceHeader *seq;
   const StdVideoAV1TileInfo *tile_info;
   struct panvk_video_av1_slot slots[STD_VIDEO_AV1_REFS_PER_FRAME];
   struct panvk_video_av1_input in;
   struct panvk_video_dec_params *params;
   uint32_t expected_bit_depth = 0;
   bool grain_support = false;
   uint32_t slot_count = 0;
   uint32_t mismatch = 0;
   uint64_t total;
   void *block;
   char inner[96] = "";

   if (session == NULL || pDecodeInfo == NULL || out == NULL)
      return reject(why, why_size, "field=videoSession/decodeInfo value=NULL: "
                    "no session or decode info for the AV1 translate");

   if (session->op != VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR)
      return reject(why, why_size, "field=videoCodecOperation value=0x%x: the "
                    "session is not an AV1 decode session", (unsigned)session->op);

   if (!session_shape((const struct panvk_video_session *)session,
                      &expected_bit_depth, &grain_support, why, why_size))
      return false;

   pic_info = vk_find_struct_const(pDecodeInfo->pNext,
                                   VIDEO_DECODE_AV1_PICTURE_INFO_KHR);
   if (pic_info == NULL || pic_info->pStdPictureInfo == NULL)
      return reject(why, why_size, "field=pStdPictureInfo value=NULL: the "
                    "decode info carries no AV1 picture info");
   info = pic_info->pStdPictureInfo;
   tile_info = info->pTileInfo;
   if (tile_info != NULL && (uint32_t)tile_info->tile_size_bytes_minus_1 > 3u)
      return reject(why, why_size, "field=tile_size_bytes_minus_1 value=%u: "
                    "the AV1 tile size field is 1..4 bytes",
                    (unsigned)tile_info->tile_size_bytes_minus_1);

   seq = session_sequence_header(session, cmd->coding.parameters, pDecodeInfo);
   if (seq == NULL)
      return reject(why, why_size, "field=pStdSequenceHeader value=NULL: no "
                    "AV1 sequence header is bound (no session parameters "
                    "object and no inline parameters)");

   if (pDecodeInfo->referenceSlotCount > STD_VIDEO_AV1_REFS_PER_FRAME)
      return reject(why, why_size, "field=referenceSlotCount value=%u: an AV1 "
                    "frame names at most %u references",
                    (unsigned)pDecodeInfo->referenceSlotCount,
                    (unsigned)STD_VIDEO_AV1_REFS_PER_FRAME);

   /* 槽表：槽号取 slotIndex，编码宽高取该槽图像的 codedExtent，
    * 参考信息里若有 OrderHint 也取下来做交叉核对。 */
   for (uint32_t i = 0; i < pDecodeInfo->referenceSlotCount; i++) {
      const VkVideoReferenceSlotInfoKHR *slot = &pDecodeInfo->pReferenceSlots[i];
      const VkVideoDecodeAV1DpbSlotInfoKHR *dpb_info =
         vk_find_struct_const(slot->pNext, VIDEO_DECODE_AV1_DPB_SLOT_INFO_KHR);

      slots[slot_count].slot_index = slot->slotIndex;
      slots[slot_count].has_picture = slot->pPictureResource != NULL;
      slots[slot_count].coded_width =
         slot->pPictureResource != NULL
            ? slot->pPictureResource->codedExtent.width
            : 0u;
      slots[slot_count].coded_height =
         slot->pPictureResource != NULL
            ? slot->pPictureResource->codedExtent.height
            : 0u;
      slots[slot_count].has_order_hint =
         dpb_info != NULL && dpb_info->pStdReferenceInfo != NULL;
      slots[slot_count].order_hint =
         slots[slot_count].has_order_hint
            ? dpb_info->pStdReferenceInfo->OrderHint
            : 0u;
      slot_count++;
   }

   if (pDecodeInfo->srcBufferRange == 0u ||
       pDecodeInfo->srcBufferRange > UINT32_MAX)
      return reject(why, why_size, "field=srcBufferRange value=%llu: the DXVA "
                    "tile table holds 32-bit offsets, so the range must be "
                    "non-zero and below 4 GiB",
                    (unsigned long long)pDecodeInfo->srcBufferRange);

   /* 带颗粒的帧：输出资源必须与重建图像不同（av1_decode.adoc 第 490～498 行）。 */
   if (info->flags.apply_grain && grain_support &&
       pDecodeInfo->pSetupReferenceSlot != NULL &&
       !panvk_video_av1_resources_differ(&pDecodeInfo->dstPictureResource,
                                         pDecodeInfo->pSetupReferenceSlot
                                            ->pPictureResource))
      return reject(why, why_size, "field=dstPictureResource value=setup "
                    "reference resource: film grain is applied, so the decode "
                    "output picture must differ from the reconstructed picture");

   memset(&in, 0, sizeof(in));
   in.pic_info = info;
   in.seq = seq;
   in.width = pDecodeInfo->dstPictureResource.codedExtent.width;
   in.height = pDecodeInfo->dstPictureResource.codedExtent.height;
   in.max_dpb_slots = session->max_dpb_slots;
   in.has_setup = pDecodeInfo->pSetupReferenceSlot != NULL;
   in.setup_slot = in.has_setup ? pDecodeInfo->pSetupReferenceSlot->slotIndex : 0;
   in.ref_count = slot_count;
   in.refs = slots;
   for (uint32_t i = 0; i < STD_VIDEO_AV1_REFS_PER_FRAME; i++)
      in.ref_slots[i] = pic_info->referenceNameSlotIndices[i];
   if (pDecodeInfo->pSetupReferenceSlot != NULL) {
      const VkVideoDecodeAV1DpbSlotInfoKHR *dpb_info =
         vk_find_struct_const(pDecodeInfo->pSetupReferenceSlot->pNext,
                              VIDEO_DECODE_AV1_DPB_SLOT_INFO_KHR);

      if (dpb_info != NULL && dpb_info->pStdReferenceInfo != NULL) {
         in.has_saved_order_hints = true;
         memcpy(in.saved_order_hints,
                dpb_info->pStdReferenceInfo->SavedOrderHints,
                sizeof(in.saved_order_hints));
      }
   }
   in.frame_header_offset = pic_info->frameHeaderOffset;
   in.tile_count = pic_info->tileCount;
   in.tile_offsets = pic_info->pTileOffsets;
   in.tile_sizes = pic_info->pTileSizes;
   in.stream_bytes = (uint32_t)pDecodeInfo->srcBufferRange;
   in.expected_bit_depth = expected_bit_depth;
   in.film_grain_support = grain_support;

   /* 参数块：先设头，四段偏移由 panvk_video_dec.h 的算式给出。tile 表之后没有
    * 量化矩阵与霍夫曼表（AV1 没有）。 */
   if (in.tile_count == 0u || in.tile_count > AV1_TILE_COUNT_LIMIT)
      return reject(why, why_size, "field=tileCount value=%u: this hardware "
                    "takes 1..%u tiles per frame", (unsigned)in.tile_count,
                    (unsigned)AV1_TILE_COUNT_LIMIT);
   {
      const struct panvk_video_dec_params head = {
         .codec = (uint32_t)((struct panvk_video_session *)session)->codec,
         .pic_bytes = (uint32_t)sizeof(DXVA_PicParams_AV1),
         .qm_bytes = 0,
         .huff_bytes = 0,
         .slice_size = (uint32_t)sizeof(DXVA_Tile_AV1),
         .slice_count = in.tile_count,
         .stream_bytes = in.stream_bytes,
      };

      total = panvk_video_dec_params_bytes(&head);
   }
   if (total > UINT32_MAX)
      return reject(why, why_size, "field=translated value=%llu: the translated "
                    "parameter block exceeds 4 GiB",
                    (unsigned long long)total);

   block = panvk_video_cmd_alloc(cmd, (uint32_t)total);
   if (block == NULL)
      return reject(why, why_size, "field=translated value=%llu: no host "
                    "memory for the AV1 parameter block",
                    (unsigned long long)total);

   params = block;
   /* 头先清零：result（本帧的执行结局）由执行一侧写，录制时必须为 0（NONE）。 */
   memset(params, 0, sizeof(*params));
   params->codec = ((struct panvk_video_session *)session)->codec;
   params->pic_bytes = (uint32_t)sizeof(DXVA_PicParams_AV1);
   params->qm_bytes = 0;
   params->huff_bytes = 0;
   params->slice_size = (uint32_t)sizeof(DXVA_Tile_AV1);
   params->slice_count = in.tile_count;
   params->stream_bytes = in.stream_bytes;

   if (!panvk_video_av1_translate(
          &in,
          (DXVA_PicParams_AV1 *)panvk_video_dec_params_at(
             params, panvk_video_dec_params_pic_offset(params)),
          (DXVA_Tile_AV1 *)panvk_video_dec_params_at(
             params, panvk_video_dec_params_slice_offset(params)),
          in.tile_count, &mismatch, NULL, inner, sizeof(inner))) {
      /* 换算拒绝：命令缓冲的分配器归命令池，这块仍随记录一起释放；记录被标为
       * 不合格，不提交。 */
      return reject(why, why_size, "%s", inner);
   }
   if (tile_info != NULL)
      params->av1_tile_size_bytes =
         (uint32_t)tile_info->tile_size_bytes_minus_1 + 1u;

   /* order hint 不一致不拒绝这一帧：公共层只用自己的表面表推导（库本来就只读
    * 它保存的 OrderHint），DXVA 里没有逐参考的 order hint 字段可写。 */
   if (mismatch != 0u && p_atomic_inc_return(&av1_hint_mismatch_count) == 1)
      mesa_logw("panvk: video command buffer %p: AV1 order hints disagree "
                "(field=OrderHints value=0x%x, bits 0..6 are reference names, "
                "bit 7 is the setup slot's SavedOrderHints); the decoder layer "
                "keeps its own per-surface order hints and decodes this frame "
                "with them, so the per-reference OrderHint and SavedOrderHints "
                "values are not written into the DXVA picture parameters",
                (const void *)cmd, mismatch);

   out->data = block;
   out->size = (uint32_t)total;
   return true;
}
