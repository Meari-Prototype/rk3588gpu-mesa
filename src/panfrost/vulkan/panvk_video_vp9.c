/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-DEC

/*
 * panvk_video_vp9.c --
 *     VP9 解码参数的换算：Vulkan 的 StdVideoDecodeVP9PictureInfo 与 DPB 槽表 →
 *     DXVA 的 DXVA_PicParams_VP9 与一条 DXVA_Slice_VPx_Short。
 *
 *     公共层（src/rockchip/vcore 的 VideoCoreDecEndFrame）与寄存器库
 *     （vcodec_vp9.h）只收 DXVA 结构，因此换算在录制时做完：
 *     panvk_video_cmd.c 的 vkCmdDecodeVideoKHR 按 pNext 链上的格式结构选到本文件的
 *     panvk_video_vp9_record_translate，后者取会话的 profile 与位深、槽表与三个
 *     偏移，按 panvk_video_dec.h 的四段算式放进命令记录。
 *
 *     换算本身是纯函数 panvk_video_vp9_translate：只读 StdVideo 结构、槽表与三个
 *     偏移，不碰会话、命令缓冲与内核，单测直接传入 vcodec_vp9_vectors_data.h 的三段
 *     真实帧（352×240、66×66、10 位的 160×90）。
 *
 *     字段来源以 FFmpeg 的同一解析器两侧为准：
 *       · StdVideo 一侧：vulkan_vp9.c 的 vk_vp9_start_frame —— 图像信息（pStdPictureInfo
 *         的每个成员与三个子结构：pColorConfig、pLoopFilter、pSegmentation）、参考名
 *         到槽号的映射（referenceNameSlotIndices[3]）、三个偏移（uncompressedHeaderOffset
 *         取 0，compressedHeaderOffset = h.uncompressed_header_size，tilesOffset =
 *         uncompressed + compressed 的大小）；
 *       · DXVA 一侧：dxva2_vp9.c 的 ff_dxva2_vp9_fill_picture_parameters（每个图像
 *         参数字段）与 fill_slice_short（片表）；
 *       · Vulkan 一侧另一份取法：radv_video.c 的 get_vp9_param（位深取 pColorConfig、
 *         宽高取当前输出图像的 codedExtent、由三个偏移相减得到两个头大小、参考槽
 *         -1 写无效号、符号偏置取 ref_frame_sign_bias_mask）。
 *     位域的定义在 SDK 头的 um\dxva.h（DXVA_PicParams_VP9 的 wFormatAndPictureInfoFlags、
 *     wControlInfoFlags 与 DXVA_segmentation_VP9 的 wSegmentInfoFlags）；StdVideo 一侧
 *     在 include\vk_video\vulkan_video_codec_vp9std*.h。规范对三个偏移的语义在
 *     chapters\video\vp9_decode.adoc 第 58～72 行：三个都应小于码流范围的字节数。
 *
 *     三个偏移与两个头大小（vp9_decode.adoc 第 58～72 行；四例：
 *     (0,18,135,30000) 收、(32,50,50,900) 收（first_partition_size 为 0）、
 *     (20,18,135,900) 拒、(0,18,900,900) 拒）：
 *       uncompressed_header_size_byte_aligned = compressedHeaderOffset -
 *                                              uncompressedHeaderOffset
 *       first_partition_size                  = tilesOffset - compressedHeaderOffset
 *     次序须是 uncompressedHeaderOffset ≤ compressedHeaderOffset ≤ tilesOffset <
 *     srcBufferRange，非压缩头大小非 0（寄存器库 check_header_size 拒绝 0），两个头
 *     大小都装进 USHORT。码流交给公共层时从非压缩头起：片控制的 BSNALunitDataLocation
 *     写 uncompressedHeaderOffset、SliceBytesInBuffer 写 srcBufferRange 减它；命令记录
 *     照 srcBufferRange 整段拷进作业槽，公共层发现帧起点不是 0 时把这一段搬到块起点
 *     （VideoVp9State.h 的 PrepareFrame；寄存器库只收位置为 0 的片）。
 *
 *     参考：
 *       · referenceNameSlotIndices[3] 的下标是 VP9 的参考名 LAST、GOLDEN、ALTREF
 *         （vp9_decode.adoc 第 207～215 行：referenceNameSlotIndices[frame -
 *         STD_VIDEO_VP9_REFERENCE_NAME_LAST_FRAME]）。frame_refs[i] 的低 7 位写这个
 *         槽号，负值写无效号 0xFF（Index7Bits 与 AssociatedFlag 都是 1；公共层的
 *         PicEntryInvalid 按 Index7Bits 为 127 判无效）。
 *       · ref_frame_map[8]：Vulkan 不传达码流里 ref_frame_idx（8 槽参考池的缓冲
 *         下标，vp9_decode.adoc 没有对应成员），只有三个参考名各自的槽号。因此三项
 *         参考按名次序放进 ref_frame_map 的前三槽（LAST→0、GOLDEN→1、ALTREF→2，即
 *         VP9 的缺省映射），每槽带该参考图像的 codedExtent；下标 3～7 写 0xFF 与 0。
 *         下标 0～2 是有效项，名次序下它们分别是 LAST、GOLDEN、ALTREF 的有效表面。
 *         DXVA 规范不规定这张表的条目次序，也要求加速器不得从码流推导它
 *         （ms-dxva-specs 的 DXVA_VPx.pdf 的 ref_frame_map[] 一段："No particular
 *         order is specified for the ordering of the entries in the ref_frame_map[]
 *         array"，以及 "the accelerator must use the content of the ref_frame_map[]
 *         as provided by the accelerator rather than trying to derive this
 *         information from the bitstream"）。名次序填法保证跨帧层正确：
 *         vcodec_vp9_state.c 按 frame_refs 的表面号在整张表里找编码宽高，
 *         三个参考在名次序下都在表里。
 *         库的非压缩头核对 vcodec_vp9.c（check_inter_size）同样按池号在整张 8 项
 *         表里找 Index7Bits 相等的那一项（find_ref_slot），再取它的编码宽高：名次
 *         序填表与按池号填表两种宿主都对得上，被写的参考名是 GOLDEN 或 ALTREF 而
 *         码流的缓冲下标与名次序不一致时也不会读到另一个参考名的尺寸（T405 的
 *         A4.12 修掉了原先按池号直接索引的误拒）。
 *       · 参考的编码宽高取应用在 pReferenceSlots[i].pPictureResource->codedExtent
 *         给出的值；槽没有图像绑定时该参考按缺参考交给公共层
 *         （ref_frame_map 的那一项无效），跨帧层填当前帧并记缺失位图。
 *       · 符号偏置取 StdVideoDecodeVP9PictureInfo::ref_frame_sign_bias_mask 的第 1～3
 *         位（vp9_decode.adoc 第 253～255 行：位 i 对应 ref_frame_sign_bias[i]；第 0 位
 *         是帧内，DXVA 的 ref_frame_sign_bias[0] 保持 0，寄存器库只读 1～3）。
 *
 *     概率、分段图与环路滤波的跨帧状态由公共层持有：换算只把本帧
 *     图像参数里的分段表、环路滤波偏移与本帧的三个开关（refresh_frame_context、
 *     frame_parallel_decoding_mode、reset_frame_context）照语法元素写进 DXVA，跨帧状态
 *     由 VideoVp9State.h 与 vcodec_vp9_state.c 维护。RESET 记录重建公共层对象。
 *
 *     限制：本实现只报 profile 0（8 位）与 profile 2（10 位）两个 4:2:0 profile，
 *     因此换算拒绝 profile 1、3，拒绝 subsampling_x/y 不是 1 的彩色配置，拒绝
 *     profile 0 的 10 位与 profile 2 的 12 位（寄存器库同样拒绝 12 位），拒绝与会话
 *     的位深不一致的帧（输出图像的格式按会话的位深定，NV12 或 P010）。
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN 1
#endif
#ifndef NOMINMAX
#define NOMINMAX 1
#endif

/* panvk_video.h 的会话结构在实现段里（会话的编码格式与位深要用）。 */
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

#include "panvk_video.h"
#include "panvk_video_cmd.h"
#include "panvk_video_dec.h"

/* ------------------------------------------------------------------ */
/* 纯换算函数的接口                                                     */
/* ------------------------------------------------------------------ */

/* 一个参考槽：槽号与该槽图像的有无和 codedExtent。
 * 槽号取 VkVideoReferenceSlotInfoKHR::slotIndex，codedExtent 取同一结构的
 * pPictureResource 上的值；
 * 没有图像绑定时 has_picture 为假，该参考按缺参考处理。
 *
 * 本接口没有单独的头文件：换算只在本文件实现，单测里有一份逐字段相同的定义
 * （接口窄，两处必须同步修改）。 */
struct panvk_video_vp9_slot {
   int32_t slot_index;
   bool has_picture;
   uint32_t coded_width;
   uint32_t coded_height;
};

/* 纯换算函数的输入：StdVideo 图像信息、当前输出的 codedExtent、槽表、三个偏移与
 * 会话的 profile／位深。
 *
 * width、height 是当前输出图像的 codedExtent（VkVideoDecodeInfoKHR::dstPictureResource，
 * radv_video.c 的 get_vp9_param 同取法），写 DXVA 的 width、height。
 * ref_slots[3] 是 referenceNameSlotIndices[3]（下标 LAST、GOLDEN、ALTREF）：负值
 * 表示这一参考名没有参考。stream_bytes 是这一帧的码流范围
 * （VkVideoDecodeInfoKHR::srcBufferRange），三个偏移都相对这个范围起点。
 * expected_profile 是会话的 VP9 profile（0 或 2），expected_bit_depth 是会话的
 * 亮度位深（8 或 10）。 */
struct panvk_video_vp9_input {
   const StdVideoDecodeVP9PictureInfo *pic_info;
   uint32_t width;
   uint32_t height;
   /* 会话的 maxDpbSlots：没有 setup 槽时当前图像的表面号取它 */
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

/* 纯换算函数。成功时把图像参数写到 pic、把一条片控制写到 slice，回 true。拒绝时
 * 回 false，why 里写一行英文原因（含对象、字段与取值）。调用方先把 pic 与 slice
 * 清零，本函数不读入参里的旧内容。 */
bool
panvk_video_vp9_translate(const struct panvk_video_vp9_input *in,
                          DXVA_PicParams_VP9 *pic,
                          DXVA_Slice_VPx_Short *slice,
                          char *why, size_t why_size);

/* 记录时的换算钩子：panvk_video_cmd_translate_fn 的一份。
 *
 * 它从会话取 profile 与位深，从 pDecodeInfo 取当前输出的 codedExtent、参考槽与
 * 参考名映射、三个偏移，再按 panvk_video_dec.h 的四段算式申请参数块并调用纯函数。
 * 拒绝时 why 写一行原因，记录由 panvk_video_cmd.c 标为不合格。 */
bool
panvk_video_vp9_record_translate(struct panvk_video_cmd_buffer *cmd,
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

/* 一个 7 位的 DXVA 图像项：低 7 位是槽号，bit7 是 AssociatedFlag（VP9 的有效项
 * 要求它为 0，无效项两者都置 1，bPicEntry 即 0xFF）。FFmpeg 的 fill_picture_entry
 * （dxva2_vp9.c）写同一格式：index | (flag << 7)。 */
static void
fill_picture_entry(DXVA_PicEntry_VPx *entry, uint32_t slot, uint32_t flag)
{
   entry->Index7Bits = (UCHAR)(slot & 0x7Fu);
   entry->AssociatedFlag = (UCHAR)(flag & 0x1u);
}

static void
fill_invalid_entry(DXVA_PicEntry_VPx *entry)
{
   entry->bPicEntry = 0xFFu;
}

/* 图像与参考槽的 7 位表面号上界（公共层 VideoDecoderState.h 的 SURFACE_COUNT 是
 * 128，令 0x7F 不可用作表面号）。 */
#define VP9_SURFACE_LIMIT 0x7Fu

/* 查一个非负参考名槽号在槽表里的那一项；找不到时回 NULL。 */
static const struct panvk_video_vp9_slot *
find_slot(const struct panvk_video_vp9_input *in, int32_t slot_index)
{
   for (uint32_t i = 0; i < in->ref_count; i++) {
      if (in->refs[i].slot_index == slot_index)
         return &in->refs[i];
   }

   return NULL;
}

/* ------------------------------------------------------------------ */
/* 纯换算                                                               */
/* ------------------------------------------------------------------ */

/*
 * 逐字段来源。左边是本函数写的 DXVA 字段，右边两列分别是 FFmpeg 两侧填同一语法
 * 元素的函数：vulkan_vp9.c 的 vk_vp9_start_frame 把应用参数写成 StdVideo（含
 * pColorConfig、pLoopFilter、pSegmentation 三个子结构与参考名槽号），dxva2_vp9.c 的
 * ff_dxva2_vp9_fill_picture_parameters 从同一解析器的内部结构写成 DXVA。规范一侧
 * 的条目见 chapters\video\vp9_decode.adoc 的 "Std Picture Information" 一节。
 *
 *   CurrPic
 *       ← 表面号取 setup 槽的 slotIndex（没有 setup 时取 maxDpbSlots，设计判断第 3
 *         条）；AssociatedFlag 为 0。dxva2_vp9.c 用 ff_dxva2_get_surface_index 与
 *         标志 1 写同一项；VP9 的有效项 AssociatedFlag 按 ms-dxva-specs 的
 *         DXVA_VPx.pdf 要求为 0。
 *   profile
 *       ← 图像信息的 profile（vk_vp9_start_frame 从 frame_header 的两个 profile 位
 *         拼出）；须与会话的 profile 相同（radv_video.c 的 get_vp9_param 取会话的
 *         vp9.profile）。寄存器库按 0／2 决定 8／10 位的缓冲布局。
 *   wFormatAndPictureInfoFlags 的逐位（dxva2_vp9.c 的同一个表达式按位给出）：
 *       bit0  frame_type               ← frame_type（vk_vp9_start_frame）
 *       bit1  show_frame               ← flags.show_frame
 *       bit2  error_resilient_mode     ← flags.error_resilient_mode
 *       bit3  subsampling_x            ← pColorConfig->subsampling_x
 *       bit4  subsampling_y            ← pColorConfig->subsampling_y
 *       bit5  extra_plane              ← 恒 0：profile 1 的 4:4:4 才有第三个平面，
 *                                      本实现只收 4:2:0（dxva2_vp9.c 写常量 0）
 *       bit6  refresh_frame_context    ← flags.refresh_frame_context
 *       bit7  frame_parallel_decoding_mode ← flags.frame_parallel_decoding_mode
 *       bit8  intra_only               ← flags.intra_only
 *       bit9-10 frame_context_idx      ← frame_context_idx（2 位，0～3）
 *       bit11-12 reset_frame_context   ← reset_frame_context（2 位，0～3）
 *       bit13 allow_high_precision_mv  ← flags.allow_high_precision_mv（dxva2_vp9.c
 *         对关键帧强制 0，因为关键帧不带这一语法元素；本函数照输入写，Vulkan 的
 *         输入对不出现的元素应为 0）
 *       bit14-15 ReservedFormatInfo2Bits ← 0
 *   width、height
 *       ← 当前输出图像的 codedExtent（radv_video.c 取 dstPictureResource.
 *         codedExtent；寄存器库按这两个值核对码流的帧尺寸并算布局）。
 *   BitDepthMinus8Luma、BitDepthMinus8Chroma
 *       ← pColorConfig->BitDepth - 8（10 位是 2；dxva2_vp9.c 从像素格式的位深减 8）。
 *   interp_filter
 *       ← interpolation_filter（StdVideo 的定义是 EIGHTTAP=0、EIGHTTAP_SMOOTH=1、
 *         EIGHTTAP_SHARP=2、BILINEAR=3、SWITCHABLE=4，见
 *         include\vk_video\vulkan_video_codec_vp9std.h；DXVA 的表是 0 普通
 *         八抽头、1 平滑八抽头，即同一序号的另一种命名。dxva2_vp9.c 的 filtermode
 *         来自解析器，VP9 规范的顺序是 SMOOTH=0、普通八抽头=1，所以它把 0／1 互换
 *         后再写 DXVA；本函数的输入已是 StdVideo 的序号，直接照写）。
 *   Reserved8Bits ← 0。
 *   ref_frame_map[8]、ref_frame_coded_width[8]、ref_frame_coded_height[8]
 *       ← 见文件头的"参考"一段：三个参考名按名次序放进前三槽（槽号与 codedExtent），
 *         下标 3～7 写 0xFF 与 0。dxva2_vp9.c 按 8 个缓冲下标逐槽填 refs[i] 的帧并写
 *         它的宽高（DXVA 规范不规定次序）。下标 0～2 在名次序下是三个参考名的有效
 *         表面，不是无效项；跨帧层与库的头层核对都按 Index7Bits 在整张表里查（文件
 *         头的"参考"一段）。
 *   frame_refs[3]
 *       ← referenceNameSlotIndices[0..2] 的槽号（LAST、GOLDEN、ALTREF）；负值写
 *         0xFF（dxva2_vp9.c 对没有参考的项写 0xFF；radv_video.c 写 0x7f，两者
 *         的 Index7Bits 都是 127）。AssociatedFlag 为 0。
 *   ref_frame_sign_bias[4]
 *       ← 下标 0 是帧内，保持 0；下标 1～3 取 ref_frame_sign_bias_mask 的第 1～3 位
 *         （vp9_decode.adoc 第 253～255 行；vulkan_vp9.c 写同一个掩码，dxva2_vp9.c
 *         对 i+1 写 h.signbias[i]）。
 *   filter_level、sharpness_level
 *       ← pLoopFilter->loop_filter_level、loop_filter_sharpness（dxva2_vp9.c 取
 *         h.filter.level、h.filter.sharpness）。
 *   wControlInfoFlags
 *       bit0 mode_ref_delta_enabled ← pLoopFilter->flags.loop_filter_delta_enabled
 *       bit1 mode_ref_delta_update  ← pLoopFilter->flags.loop_filter_delta_update
 *       bit2 use_prev_in_find_mv_refs ← flags.UsePrevFrameMvs
 *       bit3-7 ← 0（dxva2_vp9.c 写同一组位，bit2 取 h.use_last_frame_mvs）。
 *   ref_deltas[4]、mode_deltas[2]
 *       ← pLoopFilter->loop_filter_ref_deltas[0..3]、
 *         loop_filter_mode_deltas[0..1]（DXVA 只有帧内、LAST、GOLDEN、ALTREF 四项；
 *         StdVideo 的 8 项表只取前 4 项，dxva2_vp9.c 的 i 循环到 4 与 2）。
 *   base_qindex、y_dc_delta_q、uv_dc_delta_q、uv_ac_delta_q
 *       ← base_q_idx、delta_q_y_dc、delta_q_uv_dc、delta_q_uv_ac（vulkan_vp9.c 的
 *         同一个赋值；dxva2_vp9.c 取 yac_qi、三个 qdelta）。
 *   stVP9Segments
 *       wSegmentInfoFlags 的 bit0 enabled ← flags.segmentation_enabled；
 *       bit1 update_map ← pSegmentation->flags.segmentation_update_map；
 *       bit2 temporal_update ← segmentation_temporal_update；
 *       bit3 abs_delta ← segmentation_abs_or_delta_update；
 *       bit4-7 保留 0（dxva2_vp9.c 的同一组位）。StdVideo 的
 *       segmentation_update_data 在 DXVA 结构里没有对应位，不写。
 *       tree_probs[7] ← pSegmentation->segmentation_tree_probs[0..6]。
 *       pred_probs[3] ← temporal_update 为 1 时取 segmentation_pred_prob[0..2]，
 *       为 0 时写 255（dxva2_vp9.c："if temporal … else memset(…, 255)"；此时硬件
 *       不做时间预测，这三项不参与计算）。
 *       feature_data[8][4] ← pSegmentation->FeatureData[8][4]（DXVA 的 SHORT 与
 *       StdVideo 的 int16_t 同宽；dxva2_vp9.c 按 q、lf、ref 三项写，第 4 项 skip
 *       没有数据、写 0）。
 *       feature_mask[8] ← pSegmentation->FeatureEnabled[8]（低 4 位是 q、lf、ref、
 *       skip 四个使能位，dxva2_vp9.c 按同一位次拼出）。
 *     分段没有打开时 pSegmentation 可以不给（RADV 同样只在打开时读它），本函数
 *     把整个 stVP9Segments 保持 0：dxva2_vp9.c 在禁用的帧上也照抄表值，但硬件不读
 *     禁用的段表，两种写法在下发的寄存器上相同（单测的向量这些项也是 0）。
 *   log2_tile_cols、log2_tile_rows
 *       ← tile_cols_log2、tile_rows_log2（dxva2_vp9.c 取 h.tiling 的两项）。
 *   uncompressed_header_size_byte_aligned、first_partition_size
 *       ← 由三个偏移相减（见文件头）：前者是 compressedHeaderOffset 减
 *         uncompressedHeaderOffset，后者是 tilesOffset 减 compressedHeaderOffset
 *         （dxva2_vp9.c 写 h.uncompressed_header_size 与 h.compressed_header_size，
 *         两者就是这三个偏移的两段差）。
 *   Reserved16Bits、Reserved32Bits ← 0。
 *   StatusReportFeedbackNumber ← 恒 1（dxva2_vp9.c 每次递增，该值不进寄存器库；单测
 *     的往返把它列为例外）。
 *
 * 片表（一条 DXVA_Slice_VPx_Short，VP9 一帧恰一片）：BSNALunitDataLocation 取
 * uncompressedHeaderOffset（码流交给公共层时从非压缩头起），SliceBytesInBuffer 是
 * srcBufferRange 减它，wBadSliceChopping 恒 0（dxva2_vp9.c 的 fill_slice_short 写
 * 位置、字节数与 0；它的片位置是相对帧起点的 0，本函数的位置是相对码流范围的偏移，
 * 公共层按后者把帧搬到作业槽块起点）。
 */
bool
panvk_video_vp9_translate(const struct panvk_video_vp9_input *in,
                          DXVA_PicParams_VP9 *pic,
                          DXVA_Slice_VPx_Short *slice,
                          char *why, size_t why_size)
{
   const StdVideoDecodeVP9PictureInfo *info;
   const StdVideoVP9ColorConfig *color;
   const StdVideoVP9LoopFilter *loop;
   const StdVideoVP9Segmentation *seg;
   uint32_t cur_slot;
   uint32_t i;
   uint32_t wflags = 0;
   uint32_t header_bytes;
   uint32_t first_bytes;

   if (in == NULL || pic == NULL || slice == NULL)
      return reject(why, why_size, "field=pic/slice value=NULL: the VP9 "
                    "translate input or one of its outputs is empty");

   info = in->pic_info;
   if (info == NULL)
      return reject(why, why_size, "field=pStdPictureInfo value=NULL: the "
                    "decode info carries no VP9 picture info");

   color = info->pColorConfig;
   loop = info->pLoopFilter;
   if (color == NULL)
      return reject(why, why_size, "field=pColorConfig value=NULL: the VP9 "
                    "picture info carries no color config (the bit depth and "
                    "subsampling are needed)");
   if (loop == NULL)
      return reject(why, why_size, "field=pLoopFilter value=NULL: the VP9 "
                    "picture info carries no loop filter (the filter level and "
                    "the deltas are needed)");

   /* profile 与会话一致；本实现只收 0 与 2（寄存器库同样只认这两个）。 */
   if (in->expected_profile != STD_VIDEO_VP9_PROFILE_0 &&
       in->expected_profile != STD_VIDEO_VP9_PROFILE_2)
      return reject(why, why_size, "field=sessionProfile value=%u: only VP9 "
                    "profile 0 and 2 are supported by this hardware",
                    (unsigned)in->expected_profile);
   if ((uint32_t)info->profile != in->expected_profile)
      return reject(why, why_size, "field=profile value=%d: the picture info "
                    "names this profile but the session was created with "
                    "profile %u", (int)info->profile,
                    (unsigned)in->expected_profile);

   /* 位深：profile 0 是 8 位，profile 2 收 10 位、拒 12 位；还要与会话的位深一致
    * （输出图像按会话的位深选 NV12 或 P010）。 */
   if (color->BitDepth != 8u && color->BitDepth != 10u && color->BitDepth != 12u)
      return reject(why, why_size, "field=BitDepth value=%u: not a VP9 bit "
                    "depth", (unsigned)color->BitDepth);
   if (color->BitDepth == 12u)
      return reject(why, why_size, "field=BitDepth value=12: 12-bit VP9 is not "
                    "supported by this hardware");
   if (info->profile == STD_VIDEO_VP9_PROFILE_0 && color->BitDepth != 8u)
      return reject(why, why_size, "field=BitDepth value=%u: profile 0 is "
                    "8-bit only", (unsigned)color->BitDepth);
   if ((uint32_t)color->BitDepth != in->expected_bit_depth)
      return reject(why, why_size, "field=BitDepth value=%u: the picture info "
                    "names this bit depth but the session was created with "
                    "%u-bit", (unsigned)color->BitDepth,
                    (unsigned)in->expected_bit_depth);

   if (color->subsampling_x != 1u || color->subsampling_y != 1u)
      return reject(why, why_size, "field=subsampling_x value=%u "
                    "field=subsampling_y value=%u: only 4:2:0 is supported by "
                    "this hardware", (unsigned)color->subsampling_x,
                    (unsigned)color->subsampling_y);

   if ((uint32_t)info->frame_type != STD_VIDEO_VP9_FRAME_TYPE_KEY &&
       (uint32_t)info->frame_type != STD_VIDEO_VP9_FRAME_TYPE_NON_KEY)
      return reject(why, why_size, "field=frame_type value=%d: not a defined "
                    "VP9 frame type", (int)info->frame_type);
   if ((uint32_t)info->interpolation_filter >
       (uint32_t)STD_VIDEO_VP9_INTERPOLATION_FILTER_SWITCHABLE)
      return reject(why, why_size, "field=interpolation_filter value=%d: not a "
                    "defined VP9 interpolation filter",
                    (int)info->interpolation_filter);
   if (info->frame_context_idx > 3u)
      return reject(why, why_size, "field=frame_context_idx value=%u: VP9 has "
                    "four frame contexts", (unsigned)info->frame_context_idx);
   if (info->reset_frame_context > 3u)
      return reject(why, why_size, "field=reset_frame_context value=%u: the "
                    "syntax element is 2 bits",
                    (unsigned)info->reset_frame_context);

   seg = info->pSegmentation;
   if (info->flags.segmentation_enabled && seg == NULL)
      return reject(why, why_size, "field=pSegmentation value=NULL: the "
                    "picture info enables segmentation but carries no "
                    "segmentation table");

   if (in->width == 0u || in->height == 0u)
      return reject(why, why_size, "field=codedExtent value=%ux%u: the output "
                    "picture needs a non-zero coded extent",
                    (unsigned)in->width, (unsigned)in->height);
   /* 解码会话允许 maxDpbSlots 为 0（只用输出图像、不建 DPB 的会话）；7 位表面号
    * 的上限照旧。 */
   if (in->max_dpb_slots > VP9_SURFACE_LIMIT)
      return reject(why, why_size, "field=maxDpbSlots value=%u: the DXVA surface "
                    "number holds 7 bits",
                    (unsigned)in->max_dpb_slots);

   /* 当前图像：有 setup 槽时表面号是它的 slotIndex，没有时用会话的临时号
    * maxDpbSlots。 */
   if (in->has_setup) {
      if (in->setup_slot < 0 || (uint32_t)in->setup_slot >= in->max_dpb_slots)
         return reject(why, why_size, "field=slotIndex value=%d: the setup "
                       "reference slot is outside [0, %u)",
                       (int)in->setup_slot, (unsigned)in->max_dpb_slots);
      cur_slot = (uint32_t)in->setup_slot;
   } else {
      cur_slot = in->max_dpb_slots;
   }

   if (in->ref_count > STD_VIDEO_VP9_REFS_PER_FRAME)
      return reject(why, why_size, "field=referenceSlotCount value=%u: VP9 "
                    "names at most %u references", (unsigned)in->ref_count,
                    (unsigned)STD_VIDEO_VP9_REFS_PER_FRAME);
   if (in->ref_count != 0u && in->refs == NULL)
      return reject(why, why_size, "field=pReferenceSlots value=NULL: the "
                    "reference count is %u", (unsigned)in->ref_count);
   for (i = 0; i < in->ref_count; i++) {
      if (in->refs[i].slot_index < 0 ||
          (uint32_t)in->refs[i].slot_index >= in->max_dpb_slots)
         return reject(why, why_size, "field=pReferenceSlots[%u].slotIndex "
                       "value=%d: the slot is outside [0, %u)", (unsigned)i,
                       (int)in->refs[i].slot_index,
                       (unsigned)in->max_dpb_slots);
   }

   /* 三个参考名的槽号：负值没有参考；非负值必须出现在槽表里（VUID 10809）。 */
   for (i = 0; i < STD_VIDEO_VP9_REFS_PER_FRAME; i++) {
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

   /* 三个偏移：次序、两项头大小与范围的关系。 */
   if (in->stream_bytes == 0u)
      return reject(why, why_size, "field=srcBufferRange value=0: a frame needs "
                    "a non-empty bitstream range");
   if (in->uncompressed_header_offset > in->compressed_header_offset ||
       in->compressed_header_offset > in->tiles_offset ||
       in->tiles_offset >= in->stream_bytes)
      return reject(why, why_size, "field=uncompressedHeaderOffset value=%u "
                    "field=compressedHeaderOffset value=%u field=tilesOffset "
                    "value=%u field=srcBufferRange value=%u: the three offsets "
                    "must be ordered and the tile offset must be below the "
                    "range", (unsigned)in->uncompressed_header_offset,
                    (unsigned)in->compressed_header_offset,
                    (unsigned)in->tiles_offset, (unsigned)in->stream_bytes);
   header_bytes = in->compressed_header_offset - in->uncompressed_header_offset;
   first_bytes = in->tiles_offset - in->compressed_header_offset;
   if (header_bytes == 0u)
      return reject(why, why_size, "field=compressedHeaderOffset value=%u: the "
                    "uncompressed header is empty (the register library rejects "
                    "a zero size)", (unsigned)in->compressed_header_offset);
   if (header_bytes > 0xFFFFu || first_bytes > 0xFFFFu)
      return reject(why, why_size, "field=compressedHeaderOffset value=%u "
                    "field=tilesOffset value=%u: the DXVA header sizes are "
                    "16-bit", (unsigned)in->compressed_header_offset,
                    (unsigned)in->tiles_offset);

   /* 图像参数。先清零：保留字段与未用的参考项保持 0。 */
   memset(pic, 0, sizeof(*pic));
   fill_picture_entry(&pic->CurrPic, cur_slot, 0);
   pic->profile = (UCHAR)info->profile;

   wflags |= (uint32_t)(info->frame_type == STD_VIDEO_VP9_FRAME_TYPE_NON_KEY)
             << 0;
   wflags |= (uint32_t)(info->flags.show_frame & 1u) << 1;
   wflags |= (uint32_t)(info->flags.error_resilient_mode & 1u) << 2;
   wflags |= (uint32_t)(color->subsampling_x & 1u) << 3;
   wflags |= (uint32_t)(color->subsampling_y & 1u) << 4;
   /* bit5 extra_plane：4:2:0 没有第三个平面，恒 0。 */
   wflags |= (uint32_t)(info->flags.refresh_frame_context & 1u) << 6;
   wflags |= (uint32_t)(info->flags.frame_parallel_decoding_mode & 1u) << 7;
   wflags |= (uint32_t)(info->flags.intra_only & 1u) << 8;
   wflags |= ((uint32_t)info->frame_context_idx & 3u) << 9;
   wflags |= ((uint32_t)info->reset_frame_context & 3u) << 11;
   wflags |= (uint32_t)(info->flags.allow_high_precision_mv & 1u) << 13;
   pic->wFormatAndPictureInfoFlags = (USHORT)wflags;

   pic->width = in->width;
   pic->height = in->height;
   pic->BitDepthMinus8Luma = (UCHAR)(color->BitDepth - 8u);
   pic->BitDepthMinus8Chroma = (UCHAR)(color->BitDepth - 8u);
   pic->interp_filter = (UCHAR)info->interpolation_filter;
   pic->Reserved8Bits = 0;

   /* 参考表：三项参考名按名次序放前三槽，下标 3～7 写 0xFF 与 0（文件头的
    * "参考"一段）。每项的 Index7Bits 是该项的槽号，跨帧层与库的头层核对都按这个
    * 槽号在整张表里查尺寸，名次序与码流的 ref_frame_idx 因此不必一致。下标 0～2
    * 是有效项。槽没有图像绑定时该项无效。 */
   for (i = 0; i < STD_VIDEO_VP9_NUM_REF_FRAMES; i++) {
      if (i < STD_VIDEO_VP9_REFS_PER_FRAME && in->ref_slots[i] >= 0) {
         const struct panvk_video_vp9_slot *slot =
            find_slot(in, in->ref_slots[i]);

         if (slot != NULL && slot->has_picture) {
            fill_picture_entry(&pic->ref_frame_map[i],
                               (uint32_t)slot->slot_index, 0);
            pic->ref_frame_coded_width[i] = slot->coded_width;
            pic->ref_frame_coded_height[i] = slot->coded_height;
            continue;
         }
      }
      fill_invalid_entry(&pic->ref_frame_map[i]);
      pic->ref_frame_coded_width[i] = 0;
      pic->ref_frame_coded_height[i] = 0;
   }

   /* 三个参考名各自的表面号：负值写无效号。 */
   for (i = 0; i < STD_VIDEO_VP9_REFS_PER_FRAME; i++) {
      if (in->ref_slots[i] >= 0)
         fill_picture_entry(&pic->frame_refs[i], (uint32_t)in->ref_slots[i], 0);
      else
         fill_invalid_entry(&pic->frame_refs[i]);
   }

   /* 符号偏置：位 i（1～3）对应 ref_frame_sign_bias[i]，帧内那一位保持 0。 */
   pic->ref_frame_sign_bias[0] = 0;
   for (i = STD_VIDEO_VP9_REFERENCE_NAME_LAST_FRAME;
        i <= STD_VIDEO_VP9_REFERENCE_NAME_ALTREF_FRAME; i++)
      pic->ref_frame_sign_bias[i] =
         (info->ref_frame_sign_bias_mask & (1u << i)) ? 1 : 0;

   pic->filter_level = (CHAR)loop->loop_filter_level;
   pic->sharpness_level = (CHAR)loop->loop_filter_sharpness;
   pic->wControlInfoFlags = (UCHAR)(
      (uint32_t)(loop->flags.loop_filter_delta_enabled & 1u) << 0 |
      (uint32_t)(loop->flags.loop_filter_delta_update & 1u) << 1 |
      (uint32_t)(info->flags.UsePrevFrameMvs & 1u) << 2);
   for (i = 0; i < 4u; i++)
      pic->ref_deltas[i] = (CHAR)loop->loop_filter_ref_deltas[i];
   for (i = 0; i < 2u; i++)
      pic->mode_deltas[i] = (CHAR)loop->loop_filter_mode_deltas[i];

   pic->base_qindex = (SHORT)info->base_q_idx;
   pic->y_dc_delta_q = (CHAR)info->delta_q_y_dc;
   pic->uv_dc_delta_q = (CHAR)info->delta_q_uv_dc;
   pic->uv_ac_delta_q = (CHAR)info->delta_q_uv_ac;

   /* 分段表：只在打开时写；四类特征的第 4 项 skip 没有数据，照输入（应为 0）。 */
   if (info->flags.segmentation_enabled) {
      pic->stVP9Segments.wSegmentInfoFlags = (UCHAR)(
         1u << 0 |
         (uint32_t)(seg->flags.segmentation_update_map & 1u) << 1 |
         (uint32_t)(seg->flags.segmentation_temporal_update & 1u) << 2 |
         (uint32_t)(seg->flags.segmentation_abs_or_delta_update & 1u) << 3);
      memcpy(pic->stVP9Segments.tree_probs, seg->segmentation_tree_probs,
             sizeof(pic->stVP9Segments.tree_probs));
      if (seg->flags.segmentation_temporal_update)
         memcpy(pic->stVP9Segments.pred_probs, seg->segmentation_pred_prob,
                sizeof(pic->stVP9Segments.pred_probs));
      else
         memset(pic->stVP9Segments.pred_probs, 255,
                sizeof(pic->stVP9Segments.pred_probs));
      for (i = 0; i < STD_VIDEO_VP9_MAX_SEGMENTS; i++) {
         pic->stVP9Segments.feature_mask[i] = (UCHAR)(
            seg->FeatureEnabled[i] &
            ((1u << STD_VIDEO_VP9_SEG_LVL_MAX) - 1u));
         for (uint32_t j = 0; j < STD_VIDEO_VP9_SEG_LVL_MAX; j++)
            pic->stVP9Segments.feature_data[i][j] = seg->FeatureData[i][j];
      }
   }

   pic->log2_tile_cols = info->tile_cols_log2;
   pic->log2_tile_rows = info->tile_rows_log2;
   pic->uncompressed_header_size_byte_aligned = (USHORT)header_bytes;
   pic->first_partition_size = (USHORT)first_bytes;
   pic->Reserved16Bits = 0;
   pic->Reserved32Bits = 0;
   pic->StatusReportFeedbackNumber = 1;

   /* 片表：一条，位置是非压缩头在码流范围里的偏移，长度到范围末尾。 */
   memset(slice, 0, sizeof(*slice));
   slice->BSNALunitDataLocation = in->uncompressed_header_offset;
   slice->SliceBytesInBuffer = in->stream_bytes - in->uncompressed_header_offset;
   slice->wBadSliceChopping = 0;

   return true;
}

/* ------------------------------------------------------------------ */
/* 记录时的换算                                                         */
/* ------------------------------------------------------------------ */

/* 会话的编码格式与亮度位深：profile 0 是 8 位，profile 2 是会话建的 8 或 10 位。 */
static bool
session_shape(const struct panvk_video_session *session,
              uint32_t *out_profile, uint32_t *out_bit_depth,
              char *why, size_t why_size)
{
   switch (session->codec) {
   case PANVK_VIDEO_CODEC_VP9_PROFILE0:
      *out_profile = STD_VIDEO_VP9_PROFILE_0;
      break;
   case PANVK_VIDEO_CODEC_VP9_PROFILE2:
      *out_profile = STD_VIDEO_VP9_PROFILE_2;
      break;
   default:
      return reject(why, why_size, "field=codec value=%u: the session is not a "
                    "VP9 decode session", (unsigned)session->codec);
   }

   if (session->vk.luma_bit_depth == VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR)
      *out_bit_depth = 10u;
   else if (session->vk.luma_bit_depth == VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR)
      *out_bit_depth = 8u;
   else
      return reject(why, why_size, "field=lumaBitDepth value=0x%x: the VP9 "
                    "session has neither an 8-bit nor a 10-bit profile",
                    (unsigned)session->vk.luma_bit_depth);

   return true;
}

bool
panvk_video_vp9_record_translate(struct panvk_video_cmd_buffer *cmd,
                                 VkVideoSessionKHR video_session,
                                 const VkVideoDecodeInfoKHR *pDecodeInfo,
                                 struct panvk_video_cmd_translated *out,
                                 char *why, size_t why_size)
{
   struct vk_video_session *session = vk_video_session_from_handle(video_session);
   const VkVideoDecodeVP9PictureInfoKHR *pic_info;
   struct panvk_video_vp9_slot slots[STD_VIDEO_VP9_REFS_PER_FRAME];
   struct panvk_video_vp9_input in;
   struct panvk_video_dec_params *params;
   uint32_t expected_profile = 0, expected_bit_depth = 0;
   uint32_t slot_count = 0;
   uint64_t total;
   void *block;
   char inner[96] = "";

   if (session == NULL || pDecodeInfo == NULL || out == NULL)
      return reject(why, why_size, "field=videoSession/decodeInfo value=NULL: "
                    "no session or decode info for the VP9 translate");

   if (session->op != VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR)
      return reject(why, why_size, "field=videoCodecOperation value=0x%x: the "
                    "session is not a VP9 decode session", (unsigned)session->op);

   if (!session_shape((const struct panvk_video_session *)session,
                       &expected_profile, &expected_bit_depth, why, why_size))
      return false;

   pic_info = vk_find_struct_const(pDecodeInfo->pNext,
                                   VIDEO_DECODE_VP9_PICTURE_INFO_KHR);
   if (pic_info == NULL || pic_info->pStdPictureInfo == NULL)
      return reject(why, why_size, "field=pStdPictureInfo value=NULL: the "
                    "decode info carries no VP9 picture info");

   if (pDecodeInfo->referenceSlotCount > STD_VIDEO_VP9_REFS_PER_FRAME)
      return reject(why, why_size, "field=referenceSlotCount value=%u: a VP9 "
                    "frame names at most %u references",
                    (unsigned)pDecodeInfo->referenceSlotCount,
                    (unsigned)STD_VIDEO_VP9_REFS_PER_FRAME);

   /* 槽表：槽号取 slotIndex，编码宽高取该槽图像的 codedExtent（设计判断第 4
    * 条）。没有图像绑定时不记宽高，纯函数把该参考按缺参考处理。 */
   for (uint32_t i = 0; i < pDecodeInfo->referenceSlotCount; i++) {
      const VkVideoReferenceSlotInfoKHR *slot = &pDecodeInfo->pReferenceSlots[i];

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
      slot_count++;
   }

   if (pDecodeInfo->srcBufferRange == 0u ||
       pDecodeInfo->srcBufferRange > UINT32_MAX)
      return reject(why, why_size, "field=srcBufferRange value=%llu: the DXVA "
                    "slice table holds 32-bit offsets, so the range must be "
                    "non-zero and below 4 GiB",
                    (unsigned long long)pDecodeInfo->srcBufferRange);

   memset(&in, 0, sizeof(in));
   in.pic_info = pic_info->pStdPictureInfo;
   in.width = pDecodeInfo->dstPictureResource.codedExtent.width;
   in.height = pDecodeInfo->dstPictureResource.codedExtent.height;
   in.max_dpb_slots = session->max_dpb_slots;
   in.has_setup = pDecodeInfo->pSetupReferenceSlot != NULL;
   in.setup_slot = in.has_setup ? pDecodeInfo->pSetupReferenceSlot->slotIndex : 0;
   in.ref_count = slot_count;
   in.refs = slots;
   for (uint32_t i = 0; i < STD_VIDEO_VP9_REFS_PER_FRAME; i++)
      in.ref_slots[i] = pic_info->referenceNameSlotIndices[i];
   in.uncompressed_header_offset = pic_info->uncompressedHeaderOffset;
   in.compressed_header_offset = pic_info->compressedHeaderOffset;
   in.tiles_offset = pic_info->tilesOffset;
   in.stream_bytes = (uint32_t)pDecodeInfo->srcBufferRange;
   in.expected_profile = expected_profile;
   in.expected_bit_depth = expected_bit_depth;

   /* 参数块：先设头，四段偏移由 panvk_video_dec.h 的算式给出。 */
   {
      const struct panvk_video_dec_params head = {
         .codec = (uint32_t)((struct panvk_video_session *)session)->codec,
         .pic_bytes = (uint32_t)sizeof(DXVA_PicParams_VP9),
         .qm_bytes = 0,
         .huff_bytes = 0,
         .slice_size = (uint32_t)sizeof(DXVA_Slice_VPx_Short),
         .slice_count = 1u,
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
                    "memory for the VP9 parameter block",
                    (unsigned long long)total);

   params = block;
   /* 头先清零：result（本帧的执行结局）由执行一侧写，录制时必须为 0（NONE）。 */
   memset(params, 0, sizeof(*params));
   params->codec = ((struct panvk_video_session *)session)->codec;
   params->pic_bytes = (uint32_t)sizeof(DXVA_PicParams_VP9);
   params->qm_bytes = 0;
   params->huff_bytes = 0;
   params->slice_size = (uint32_t)sizeof(DXVA_Slice_VPx_Short);
   params->slice_count = 1u;
   params->stream_bytes = in.stream_bytes;

   if (!panvk_video_vp9_translate(
          &in,
          (DXVA_PicParams_VP9 *)panvk_video_dec_params_at(
             params, panvk_video_dec_params_pic_offset(params)),
          (DXVA_Slice_VPx_Short *)panvk_video_dec_params_at(
             params, panvk_video_dec_params_slice_offset(params)),
          inner, sizeof(inner))) {
      /* 换算拒绝：命令缓冲的分配器归命令池，这块仍随记录一起释放；记录被标为
       * 不合格，不提交。 */
      return reject(why, why_size, "%s", inner);
   }

   out->data = block;
   out->size = (uint32_t)total;
   return true;
}
