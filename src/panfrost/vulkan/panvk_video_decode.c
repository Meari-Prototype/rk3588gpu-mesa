/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-DEC

/*
 * panvk_video_decode.c --
 *     视频解码命令的执行：工作线程按记录的次序解释 BEGIN_CODING、CONTROL 与
 *     DECODE，DECODE 一帧按下面的八步做完（次序即判定次序，前一步不合格时后面的
 *     不再做）：
 *
 *       1. 录制时标为不合格的记录（没有编码范围、没有换算函数、换算拒绝）→ 结果
 *          ERROR，不碰会话。
 *       2. 取会话锁；会话处在"未初始化"（从没执行过 RESET）→ 写一行、结果 ERROR。
 *          规则："Video session objects are created in _uninitialized_ state"
 *          [参考: ext-src/vulkan-docs/chapters/videocoding.adoc:1282-1287]。
 *       3. 核绑定：输出图像格式、层号、codedOffset 只能 0、codedExtent 不大于会话
 *          与图像；参考槽号小于 maxDpbSlots 且不重复；8 位格式的参考行距等于输出
 *          行距（单元对全部参考只用一套行距，见下）。
 *       4. RESET（CONTROL 记录）：第一次只置"已初始化"；之后在途作业由
 *          VideoCoreDecDestroy 等完，再 VideoCoreDecBuild；重建失败时会话标坏，
 *          后续帧 ERROR。
 *       5. 取地址：输出与各参考图像的 32 位地址 = 内存映射 + 绑定偏移 + 层号 ×
 *          层距 + 平面偏移。10 位格式（H.265 Main 10 与 VP9 profile 2）的输出目标
 *          换成会话的紧凑面（按本帧的表面号第一次作当前帧时建，见
 *          panvk_video_b10.c）：target 回紧凑面、compact 为 1，应用图像由公共层
 *          解完之后的 convert 写。
 *       6. 8 位格式按参考改记（VideoCoreDecSurfaceSetLuma）；表里没有的槽不造项
 *          （公共层按缺参考处理）。
 *       7. VideoCoreDecPickSlot → 拷码流 → 片表副本 → 填一帧的输入与交还口 →
 *          VideoCoreDecEndFrame（target 按上一步交出；convert 转交 panvk_video_b10.c
 *          把紧凑面写成应用的 P010；record 不做事）。
 *       8. 结局：OK → COMPLETE，其余 → ERROR；设备丢失时置队列丢失并让调用方停止
 *          执行本段后面的命令。结果记进记录的执行上下文（查询按它写）。
 *
 *     行距为什么必须相等（第 3 步）：H.264 与 HEVC 的单元对全部参考只用一套行距
 *     与亮度平面大小（vcodec_hevc.h 的表面表一段："硬件对全部参考只用一套行距与
 *     亮度平面大小（reg018～020，取自输出表面）"；vcodec_h264.h 的表面只有亮度
 *     与 colmv 两个地址，行距取 OutputStride）。VP9 的参考行距是每表面一项
 *     （vcodec_vp9.h 的 VCODEC_VP9_SURFACE.Stride 写 reg079～084），但本包的表面号
 *     表在 PanVK 一侧只改亮度地址、不造项，参考一律按缺参考处理；VP9 的执行按
 *     表里已有的那一项判断。
 *
 *     片表为什么要副本：结束帧会按片表就地改排码流与片表（H.264），同一张命令
 *     缓冲可以提交多次，记录里的原件不能改。图像参数与量化矩阵只读，直接用记录里
 *     的。
 *
 *     码流先拷一遍：视频单元读的是作业槽码流块的 32 位地址，应用的码流缓冲可以在
 *     CPU 不可见的类型上；公共层的结束帧还要就地改排码流。拷贝在选槽之后做（选槽
 *     的 CPU 等待保证这一槽的上一帧已经读完）。WC 可映射（HOST_VISIBLE |
 *     HOST_COHERENT，非 NO_MMAP 且非 WB_MMAP）的源码流直接 pan_kmod_bo_mmap +
 *     memcpy 到码流块，不经内部 GPU 队列；其余或 mmap 失败时经内部 GPU 队列
 *     （panvk_video_gpu.c）并由工作线程 CPU 等完成。
 *
 *     失败与拒绝一律写一行（对象、字段与取值），同一原因在进程里只写第一次全文，
 *     此后只计数（背景知识：同一原因只写第一次）。
 */

/* 本文件要看 panvk_video.h 的会话定义与 panvk_video_queue.h / panvk_video_gpu.h 的
 * 实现段，在包含任何头之前打开实现段的开关（与 panvk_video_session.c 相同）。 */
#define PANVK_VIDEO_DEVICE_IMPL 1

/* vk_wddm_sync.h 与 kmod 的视频头会带进 windows.h / d3dkmthk.h，两个宏必须先于任何
 * 可能引入它们的头（照 csf/panvk_vX_gpu_queue.c 的文件头）。 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN 1
#endif
#ifndef NOMINMAX
#define NOMINMAX 1
#endif

#include <windows.h>
#include <dxva.h>

#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "util/log.h"
#include "util/macros.h"
#include "util/simple_mtx.h"
#include "util/u_atomic.h"

#include "vk_device.h"
#include "vk_log.h"
#include "vk_queue.h"
#include "vk_video.h"

#include "kmod/pan_kmod.h"

#include "panvk_buffer.h"
#include "panvk_device.h"
#include "panvk_device_memory.h"
#include "panvk_image.h"
#include "panvk_video.h"
#include "panvk_video_cmd.h"
#include "panvk_video_dec.h"
#include "panvk_video_gpu.h"
#include "panvk_video_queue.h"

/* 本实现的四种格式里参考槽最多的一项在 panvk_video_dec.h（单测与执行一侧共用）。 */

/* 10 位格式的紧凑面（实现在 panvk_video_b10.c）。本文件没有它的头，声明在这里与
 * panvk_video_b10.c 的同一份。 */
int
panvk_video_b10_prepare(void *session_ctx, uint32_t surface, uint64_t dst_luma,
                        uint64_t dst_chroma, uint32_t dst_stride,
                        uint32_t width, uint32_t height,
                        uint32_t *out_luma, uint32_t *out_chroma,
                        uint32_t *out_stride, uint32_t *out_aligned_height);

/* ------------------------------------------------------------------ */
/* 原因与计数                                                          */
/* ------------------------------------------------------------------ */

/* 每类拒绝与失败。同类在进程里第一次出现时写全文，此后只计数：应用反复提交同一种
 * 不合格的帧时日志不被重复行占满。 */
enum panvk_video_dec_reason {
   PANVK_VIDEO_DEC_REASON_UNQUALIFIED = 0,
   PANVK_VIDEO_DEC_REASON_NO_SESSION,
   PANVK_VIDEO_DEC_REASON_NOT_RESET,
   PANVK_VIDEO_DEC_REASON_SESSION_BAD,
   PANVK_VIDEO_DEC_REASON_UNBOUND,
   PANVK_VIDEO_DEC_REASON_IMAGE,
   PANVK_VIDEO_DEC_REASON_FORMAT,
   PANVK_VIDEO_DEC_REASON_LAYER,
   PANVK_VIDEO_DEC_REASON_CODED_OFFSET,
   PANVK_VIDEO_DEC_REASON_CODED_EXTENT,
   PANVK_VIDEO_DEC_REASON_SLOT,
   PANVK_VIDEO_DEC_REASON_SLOT_DUP,
   PANVK_VIDEO_DEC_REASON_STRIDE,
   PANVK_VIDEO_DEC_REASON_PARAMS,
   PANVK_VIDEO_DEC_REASON_ADDRESS,
   PANVK_VIDEO_DEC_REASON_COMPACT,
   PANVK_VIDEO_DEC_REASON_PICK,
   PANVK_VIDEO_DEC_REASON_STREAM,
   PANVK_VIDEO_DEC_REASON_COPY,
   PANVK_VIDEO_DEC_REASON_SLICES,
   PANVK_VIDEO_DEC_REASON_RESULT,
   PANVK_VIDEO_DEC_REASON_REBUILD,
   PANVK_VIDEO_DEC_REASON_REBIND,
   PANVK_VIDEO_DEC_REASON_COUNT,
};

static uint32_t dec_reason_count[PANVK_VIDEO_DEC_REASON_COUNT];

static bool
dec_reason_first(enum panvk_video_dec_reason reason)
{
   return p_atomic_inc_return(&dec_reason_count[reason]) == 1;
}

/* 这一帧被拒（参数或绑定不合格，不提交）的一行：对象、绑定名、字段、取值、帧号与
 * 编码格式，detail 说明为什么。 */
static void
dec_refuse(enum panvk_video_dec_reason reason,
           const struct panvk_video_session *session, uint32_t frame,
           const char *binding, const char *field, uint64_t value,
           const char *detail)
{
   if (!dec_reason_first(reason))
      return;
   mesa_logw("panvk: video decode frame refused (object=video session %p "
             "binding=%s field=%s value=%" PRIu64 " frame=%u codec=%u; %s)",
             (const void *)session, binding != NULL ? binding : "none", field,
             value, frame, (unsigned)(session != NULL ? session->codec : 0u),
             detail);
}

/* 这一帧执行失败的一行（同样是每类原因第一次全文）。 */
static void
dec_fail(enum panvk_video_dec_reason reason,
         const struct panvk_video_session *session, uint32_t frame,
         const char *binding, const char *field, uint64_t value,
         const char *detail)
{
   if (!dec_reason_first(reason))
      return;
   mesa_loge("panvk: video decode frame failed (object=video session %p "
             "binding=%s field=%s value=%" PRIu64 " frame=%u codec=%u; %s)",
             (const void *)session, binding != NULL ? binding : "none", field,
             value, frame, (unsigned)(session != NULL ? session->codec : 0u),
             detail);
}

/* 帧号：记录里没有帧号字段（录制时不计），执行一侧按提交的次序取一个进程内单调的
 * 序号。它只用于日志与公共层的限频。 */
static uint32_t dec_frame_seq;

static uint32_t
dec_next_frame(void)
{
   return p_atomic_inc_return(&dec_frame_seq);
}

/* ------------------------------------------------------------------ */
/* 记录的执行上下文                                                    */
/* ------------------------------------------------------------------ */

/* 一条记录的执行结局记在它的换算块头上（struct panvk_video_dec_params 的 result），
 * 因此不需要另按记录地址记表：记录复位或销毁时换算块随之放掉，地址复用的新记录
 * 拿到的是自己刚清零的头一项。录制时标为不合格的记录没有换算块，它的结局按
 * "永远 ERROR"回答（这类记录不解）。 */
static void
dec_record_note(const struct panvk_video_cmd_decode *decode, uint32_t result)
{
   struct panvk_video_dec_params *params;

   if (decode == NULL)
      return;
   params = decode->translated.data;
   if (params == NULL || decode->translated.size < sizeof(*params))
      return;
   params->result = result;
}

uint32_t
panvk_video_decode_record_result(const void *record)
{
   const struct panvk_video_cmd_decode *decode =
      (const struct panvk_video_cmd_decode *)record;

   if (decode == NULL)
      return PANVK_VIDEO_DEC_RECORD_NONE;
   if (decode->unqualified)
      return PANVK_VIDEO_DEC_RECORD_ERROR;
   if (decode->translated.data == NULL ||
       decode->translated.size < sizeof(struct panvk_video_dec_params))
      return PANVK_VIDEO_DEC_RECORD_NONE;
   return ((const struct panvk_video_dec_params *)
              decode->translated.data)->result;
}

/* ------------------------------------------------------------------ */
/* 只供单测的换法                                                      */
/* ------------------------------------------------------------------ */

/* 码流拷贝换成直接写码流块（不经内部 GPU 队列）：bytes 是单测登记的真实码流。 */
static struct {
   const void *bytes;
   uint32_t size;
} dec_test_stream;

void
panvk_video_decode_test_stream(const void *bytes, uint32_t size)
{
   dec_test_stream.bytes = bytes;
   dec_test_stream.size = size;
}

/* 码流缓冲的缓存维护换成假入口（NULL 时走 kmod 的排队入口与假入口之外的 mmap）。
 * 主机单测的码流缓冲没有真的内存对象，用它记 CLEAN 与设备 flush 两次动作。 */
enum panvk_video_decode_stream_sync_op {
   PANVK_VIDEO_DECODE_STREAM_SYNC_CLEAN = 0,
   PANVK_VIDEO_DECODE_STREAM_SYNC_FLUSH,
};

typedef void (*panvk_video_decode_stream_sync_fn)(
   const struct panvk_buffer *buffer, uint64_t offset, uint64_t bytes,
   enum panvk_video_decode_stream_sync_op op);

static panvk_video_decode_stream_sync_fn dec_stream_sync_hook;

void
panvk_video_decode_test_stream_sync(panvk_video_decode_stream_sync_fn fn)
{
   dec_stream_sync_hook = fn;
}

/* 取内部 GPU 队列换成假入口（NULL 时走 panvk_video_gpu_get）：单测用它统计
 * 码流拷贝是否回退到了内部 GPU 队列。 */
typedef struct panvk_video_gpu *(*panvk_video_decode_gpu_get_fn)(
   struct panvk_video_queue *queue);

static panvk_video_decode_gpu_get_fn dec_gpu_get_hook;

void
panvk_video_decode_test_gpu_get(panvk_video_decode_gpu_get_fn fn)
{
   dec_gpu_get_hook = fn;
}

/* 只供单测：一块由命令池持有的内存（与换算函数用的同一入口；命令缓冲复位时放掉）。 */
void *
panvk_video_decode_test_alloc(struct panvk_video_cmd_buffer *cmd, uint32_t bytes)
{
   return panvk_video_cmd_alloc(cmd, bytes);
}

/* 最近一次执行算出的输出目标（与 target 回调交出的是同一份）。 */
static struct panvk_video_dec_target dec_last_target;

void
panvk_video_decode_test_target(uint32_t *out_luma, uint32_t *out_chroma,
                               uint32_t *out_stride, uint32_t *out_aligned_height,
                               uint32_t *out_compact, uint32_t *out_dxgi)
{
   if (out_luma != NULL)
      *out_luma = dec_last_target.luma;
   if (out_chroma != NULL)
      *out_chroma = dec_last_target.chroma;
   if (out_stride != NULL)
      *out_stride = dec_last_target.stride;
   if (out_aligned_height != NULL)
      *out_aligned_height = dec_last_target.aligned_height;
   if (out_compact != NULL)
      *out_compact = dec_last_target.compact;
   if (out_dxgi != NULL)
      *out_dxgi = dec_last_target.dxgi;
}

/* ------------------------------------------------------------------ */
/* 图像的绑定与地址                                                    */
/* ------------------------------------------------------------------ */

/* 一张图像绑定（VkVideoPictureResourceInfoKHR 取下来的字段）解析出来的图像与层。 */
struct dec_picture {
   struct panvk_image *image;
   uint32_t layer;
};

/* 这是不是 8 位会话：8 位的参考行距必须等于输出行距（见文件头）。 */
static bool
dec_session_is_8bit(const struct panvk_video_session *session)
{
   return session->vk.luma_bit_depth == VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR &&
          session->vk.chroma_bit_depth == VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
}

/* 这是不是写紧凑面的 10 位会话（本实现三种：H.265 Main 10、VP9 profile 2 与 10 位的
 * H.264 会话——H.264 的 10 位没有单独的编码格式行，位深取会话声明的
 * lumaBitDepth）。AV1 不走这一条：它的参考是公共层自己的内部参考面，后处理器直接
 * 写应用的图像（设计判断第 8 条）。 */
static bool
dec_session_is_b10(const struct panvk_video_session *session)
{
   if (session->codec == PANVK_VIDEO_CODEC_H265_MAIN10 ||
       session->codec == PANVK_VIDEO_CODEC_VP9_PROFILE2)
      return true;
   return session->codec == PANVK_VIDEO_CODEC_H264 &&
          session->vk.luma_bit_depth == VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR;
}

/* 这是不是单色（4:0:0）会话：H.264 的 4:0:0 profile 只有一个平面，解码单元只写
 * 亮度，参考与输出都按单平面取地址。 */
static bool
dec_session_is_mono(const struct panvk_video_session *session)
{
   return session->codec == PANVK_VIDEO_CODEC_H264 &&
          session->vk.chroma_subsampling ==
             VK_VIDEO_CHROMA_SUBSAMPLING_MONOCHROME_BIT_KHR;
}

/* 这是不是 AV1 会话：参考读内部参考面，应用的参考图像既不改记也不读。 */
static bool
dec_session_is_av1(const struct panvk_video_session *session)
{
   return session->codec == PANVK_VIDEO_CODEC_AV1_MAIN;
}

/* 这是不是 VP9 会话：参考行距按每表面一项写在 vcodec_vp9.h 的表面表
 * （VCODEC_VP9_SURFACE.Stride，reg079～084），输出与参考各自写自己的行距，因此
 * 不要求两者相等（与 H.264/HEVC 共用一套行距的写法不同）。 */
static bool
dec_session_is_vp9(const struct panvk_video_session *session)
{
   return session->codec == PANVK_VIDEO_CODEC_VP9_PROFILE0 ||
          session->codec == PANVK_VIDEO_CODEC_VP9_PROFILE2;
}

/* 这一帧带不带胶片颗粒（录制时换算好的 DXVA_PicParams_AV1 的 film_grain.apply_grain）。
 * 只有 AV1 会话与够大的参数块才有这一项。 */
static bool
dec_frame_applies_grain(const struct panvk_video_session *session,
                        const struct panvk_video_dec_params *params)
{
   const DXVA_PicParams_AV1 *pic;

   if (!dec_session_is_av1(session) ||
       params->pic_bytes != (uint32_t)sizeof(DXVA_PicParams_AV1))
      return false;
   pic = panvk_video_dec_params_at(params,
                                   panvk_video_dec_params_pic_offset(params));
   return pic->film_grain.apply_grain != 0u;
}

/* 核对一张图像的绑定（第 3 步的一部分）：图像视图与图像、视频用途、格式、层号、
 * codedOffset 与 codedExtent。binding 是绑定名（"dst"、"setup" 或 "ref"）。不合格
 * 时写一行并回 false。 */
static bool
dec_picture_check(const struct panvk_video_session *session, uint32_t frame,
                  const struct panvk_video_cmd_picture *pic, const char *binding,
                  struct dec_picture *out)
{
   struct vk_image_view *view;
   struct panvk_image *image;
   uint32_t layer;
   char why[256];

   if (pic->image_view == VK_NULL_HANDLE) {
      dec_refuse(PANVK_VIDEO_DEC_REASON_IMAGE, session, frame, binding,
                 "imageViewBinding", 0,
                 "the picture resource has no image view; the frame is not "
                 "submitted");
      return false;
   }
   /* 图像视图对象以 struct vk_image_view 为首成员（panvk_image_view.h 是每架构的
    * 头，本文件是共享 TU，不包含它）：这里只要视图上绑的那张图像。 */
   view = vk_image_view_from_handle(pic->image_view);
   if (view == NULL || view->image == NULL) {
      dec_refuse(PANVK_VIDEO_DEC_REASON_IMAGE, session, frame, binding,
                 "imageViewBinding", (uint64_t)(uintptr_t)pic->image_view,
                 "the image view of the picture resource is not a live image "
                 "view; the frame is not submitted");
      return false;
   }
   image = container_of(view->image, struct panvk_image, vk);

   /* 解码写出的画面只有按视频布局排的两种格式：不带解码用途的图像没有那份
    * 布局，写进去会落到别处。 */
   if (!image->video.valid) {
      dec_refuse(PANVK_VIDEO_DEC_REASON_IMAGE, session, frame, binding,
                 "image.usage", (uint64_t)image->vk.usage,
                 "the image bound to this frame was not created with "
                 "VIDEO_DECODE_DST or VIDEO_DECODE_DPB usage, so it has no video "
                 "layout; the frame is not submitted");
      return false;
   }
   if (image->vk.format != session->vk.picture_format) {
      dec_refuse(PANVK_VIDEO_DEC_REASON_FORMAT, session, frame, binding,
                 "image.format", (uint64_t)image->vk.format,
                 "the image format is not the session's picture format; the "
                 "frame is not submitted");
      return false;
   }
   if (!panvk_video_cmd_picture_layer(pic, view->base_array_layer,
                                      view->layer_count, image->vk.array_layers,
                                      &layer, why, sizeof(why))) {
      dec_refuse(PANVK_VIDEO_DEC_REASON_LAYER, session, frame, binding,
                 "baseArrayLayer", (uint64_t)pic->base_array_layer, why);
      return false;
   }
   /* codedOffset 的粒度对四种格式都是 0（H.264 分平面场除外，本实现不做），因此只有
    * 0 是可实现的取值。规则：codedOffsetGranularity 两项是 0
    * [参考: ext-src/vulkan-docs/chapters/videocoding.adoc:3582-3595]。 */
   if (pic->coded_offset.x != 0 || pic->coded_offset.y != 0) {
      dec_refuse(PANVK_VIDEO_DEC_REASON_CODED_OFFSET, session, frame, binding,
                 "codedOffset",
                 (uint64_t)(uint32_t)pic->coded_offset.x * 0x10000u +
                 (uint64_t)(uint32_t)pic->coded_offset.y,
                 "codedOffset must be 0 for this coded offset granularity; the "
                 "frame is not submitted");
      return false;
   }
   /* 编码尺寸不大于会话的 maxCodedExtent，也不大于图像本身。 */
   if (pic->coded_extent.width == 0 || pic->coded_extent.height == 0 ||
       pic->coded_extent.width > session->vk.max_coded.width ||
       pic->coded_extent.height > session->vk.max_coded.height ||
       pic->coded_extent.width > image->vk.extent.width ||
       pic->coded_extent.height > image->vk.extent.height) {
      dec_refuse(PANVK_VIDEO_DEC_REASON_CODED_EXTENT, session, frame, binding,
                 "codedExtent",
                 (uint64_t)pic->coded_extent.width * 0x10000u +
                 (uint64_t)pic->coded_extent.height,
                 "codedExtent must be non-zero and no larger than the session's "
                 "maxCodedExtent and the image; the frame is not submitted");
      return false;
   }

   out->image = image;
   out->layer = layer;
   return true;
}

/* 一张图像的 32 位地址（第 5 步）：每个平面的地址 = 内存的 32 位映射 + 绑定偏移 +
 * 层号 × 层距 + 平面偏移。视频单元只认 4 GiB 以下的地址。不合格时写一行并回
 * false。 */
static bool
dec_picture_address(const struct panvk_video_session *session, uint32_t frame,
                    const struct dec_picture *pic, const char *binding,
                    uint32_t *out_luma, uint32_t *out_chroma)
{
   const struct panvk_image *image = pic->image;
   const uint64_t layer_stride = image->video.array_stride_B;
   uint32_t plane;

   *out_luma = 0;
   *out_chroma = 0;
   /* 单色会话的图只有一个平面（解码单元只写亮度，色度地址用不到）；其余会话要两个
    * 平面（亮度与色度）。 */
   const uint32_t planes_wanted = dec_session_is_mono(session) ? 1u : 2u;
   if (image->video.plane_count < planes_wanted) {
      dec_refuse(PANVK_VIDEO_DEC_REASON_IMAGE, session, frame, binding,
                 "image.planeCount", image->video.plane_count,
                 planes_wanted == 1u
                    ? "a monochrome picture needs one plane and the image has "
                      "none; the frame is not submitted"
                    : "the picture format takes two planes; the frame is not "
                      "submitted");
      return false;
   }
   if (pic->layer != 0 && layer_stride == 0) {
      dec_refuse(PANVK_VIDEO_DEC_REASON_ADDRESS, session, frame, binding,
                 "image.arrayStride", 0,
                 "the image has no layer stride but a layer above 0 is bound; "
                 "the frame is not submitted");
      return false;
   }

   for (plane = 0; plane < 2u; plane++) {
      const struct panvk_image_plane *image_plane = &image->planes[plane];
      uint64_t base;
      uint64_t address;

      if (image_plane->mem == NULL) {
         dec_refuse(PANVK_VIDEO_DEC_REASON_ADDRESS, session, frame, binding,
                    "image.memory", (uint64_t)plane,
                    "the image plane has no memory bound; the frame is not "
                    "submitted");
         return false;
      }
      base = panvk_video_memory_map32(
         session->device, image_plane->mem, image_plane->mem_offset);
      if (base == 0u) {
         dec_refuse(PANVK_VIDEO_DEC_REASON_ADDRESS, session, frame, binding,
                    "image.memory32", (uint64_t)plane,
                    "the image plane has no 32-bit video address below 4 GiB "
                    "(the mapping wrote its own reason); the frame is not "
                    "submitted");
         return false;
      }
      address = base + (uint64_t)pic->layer * layer_stride +
                image->video.plane_offset_B[plane];
      if (address > 0xFFFFFFFFull) {
         dec_refuse(PANVK_VIDEO_DEC_REASON_ADDRESS, session, frame, binding,
                    "image.address", address,
                    "the plane address of the image reaches past 4 GiB; the "
                    "frame is not submitted");
         return false;
      }
      if (plane == 0u)
         *out_luma = (uint32_t)address;
      else
         *out_chroma = (uint32_t)address;
   }
   return true;
}

/* 图像两个平面的 GPU 地址（Mali 上的着色器读写用）：内存对象的 GPU 地址加绑定
 * 偏移、层号乘层距与平面偏移，与 dec_picture_address 同一组偏移，只是起点换成
 * 内存对象的 GPU 地址。平面数、层距与内存绑定已由先调的 dec_picture_address
 * 核过；这里只拒绝没有 GPU 地址的内存对象。 */
static bool
dec_picture_gpu_address(const struct panvk_video_session *session,
                        uint32_t frame, const struct dec_picture *pic,
                        const char *binding, uint64_t *out_luma,
                        uint64_t *out_chroma)
{
   const struct panvk_image *image = pic->image;
   uint32_t plane;

   *out_luma = 0;
   *out_chroma = 0;
   for (plane = 0; plane < 2u; plane++) {
      const struct panvk_image_plane *image_plane = &image->planes[plane];
      uint64_t address;

      if (image_plane->mem == NULL || image_plane->mem->addr.dev == 0u) {
         dec_refuse(PANVK_VIDEO_DEC_REASON_ADDRESS, session, frame, binding,
                    "image.gpuAddress", (uint64_t)plane,
                    "the memory bound to the image plane has no GPU address, so "
                    "the 10-bit conversion cannot write it; the frame is not "
                    "submitted");
         return false;
      }
      address = image_plane->mem->addr.dev + image_plane->mem_offset +
                (uint64_t)pic->layer * image->video.array_stride_B +
                image->video.plane_offset_B[plane];
      if (plane == 0u)
         *out_luma = address;
      else
         *out_chroma = address;
   }
   return true;
}

/* ------------------------------------------------------------------ */
/* 一帧                                                                */
/* ------------------------------------------------------------------ */

/* 码流拷进作业槽的码流块：先判定长度（0 与大于块都不拷），真实路径经内部 GPU 队列
 * 录一次拷贝并 CPU 等完成；单测登记了码流时直接写块。回 0 成功；-ENODEV 设备丢失
 * （已置队列丢失）；-1 失败（原因已写）。 */
/* 码流缓冲的 Clean：应用用 HostVisible | Coherent | Cached（Type 3 = WB_MMAP |
 * WB_MMAP_COHERENT）建码流缓冲且写后不调 vkFlushMappedMemoryRanges 时，Mali 读到
 * 旧 RAM，VDPU381 全部超时。CLEAN 只对可缓存且非 IO 一致的映射做，绝不对 NO_MMAP
 * 映射调 mmap；Type 2（WB_MMAP 无 COHERENT）的显式 flush 条目也同时清出。 */
static void
dec_stream_cache_clean(VkBuffer src_buffer, uint64_t src_offset, uint32_t bytes)
{
   struct panvk_buffer *buf;
   struct pan_kmod_bo *bo;
   uint64_t off;
   uint64_t bo_size;
   uint64_t sync_bytes;

   if (bytes == 0u)
      return;
   buf = panvk_buffer_from_handle(src_buffer);
   if (buf == NULL || buf->mem == NULL || buf->mem->bo == NULL)
      return;
   bo = buf->mem->bo;
   if ((bo->flags & PAN_KMOD_BO_FLAG_WB_MMAP) == 0u ||
       (bo->flags & PAN_KMOD_BO_FLAG_IO_COHERENT) != 0u ||
       (bo->flags & PAN_KMOD_BO_FLAG_NO_MMAP) != 0u)
      return;

   off = buf->mem_offset + src_offset;
   bo_size = pan_kmod_bo_size(bo);
   sync_bytes = off < bo_size ? MIN2((uint64_t)bytes, bo_size - off) : 0u;

   if ((bo->flags & PAN_KMOD_BO_FLAG_WB_MMAP_COHERENT) != 0u &&
       sync_bytes != 0u) {
      void *base = pan_kmod_bo_mmap(bo, 0, (size_t)bo_size,
                                    PROT_READ | PROT_WRITE, MAP_SHARED, NULL);
      if (base != MAP_FAILED) {
         if (dec_stream_sync_hook != NULL) {
            dec_stream_sync_hook(buf, off, sync_bytes,
                                 PANVK_VIDEO_DECODE_STREAM_SYNC_CLEAN);
         } else {
            pan_kmod_queue_bo_map_sync(bo, off, (uint8_t *)base + off,
                                       sync_bytes,
                                       PAN_KMOD_BO_SYNC_CPU_CACHE_FLUSH);
         }
         (void)pan_kmod_bo_munmap(bo, base, (size_t)bo_size);
      }
   }

   if (bo->dev != NULL) {
      if (dec_stream_sync_hook != NULL) {
         dec_stream_sync_hook(buf, off, sync_bytes,
                              PANVK_VIDEO_DECODE_STREAM_SYNC_FLUSH);
      } else {
         pan_kmod_flush_bo_map_syncs(bo->dev);
      }
   }
}

static int
dec_copy_stream(struct panvk_video_queue *queue,
                struct panvk_video_session *session, uint32_t frame,
                const struct panvk_video_cmd_decode *decode,
                struct panvk_video_gpu_block *block, uint32_t bytes)
{
   struct panvk_video_gpu *gpu;
   VkCommandBuffer cmdbuf = VK_NULL_HANDLE;
   VkResult result;

   if (dec_test_stream.bytes != NULL) {
      if (dec_test_stream.size < bytes) {
         dec_fail(PANVK_VIDEO_DEC_REASON_COPY, session, frame, "dst",
                  "testStream", dec_test_stream.size,
                  "the registered test bitstream is smaller than this frame's "
                  "bitstream; the frame is not submitted");
         return -1;
      }
      memcpy(panvk_video_gpu_block_cpu(block), dec_test_stream.bytes, bytes);
      return 0;
   }

   /* WC 可映射（HOST_VISIBLE | HOST_COHERENT，非 NO_MMAP 且非 WB_MMAP）的源码流
    * 直接经 CPU 映射拷进作业槽码流块，避开懒建内部 GPU 队列与首次拷贝命令的冷
    * 编译；视频队列执行前已等完所有 wait_semaphores，前置 GPU 写入已落 DRAM。
    * NO_MMAP / WB_MMAP 缓冲与 mmap 失败仍回退到下面的缓存维护 + GPU 队列路径。 */
   {
      struct panvk_buffer *buf =
         panvk_buffer_from_handle(decode->src_buffer);
      struct pan_kmod_bo *bo =
         (buf != NULL && buf->mem != NULL) ? buf->mem->bo : NULL;
      uint8_t *dst = panvk_video_gpu_block_cpu(block);

      if (bo != NULL && dst != NULL &&
          (bo->flags & (PAN_KMOD_BO_FLAG_NO_MMAP |
                        PAN_KMOD_BO_FLAG_WB_MMAP)) == 0u) {
         const uint64_t bo_size = pan_kmod_bo_size(bo);
         const uint64_t off = buf->mem_offset + decode->src_offset;

         if (off <= bo_size && (uint64_t)bytes <= bo_size - off) {
            void *base = pan_kmod_bo_mmap(bo, 0, (size_t)bo_size, PROT_READ,
                                          MAP_SHARED, NULL);

            if (base != MAP_FAILED) {
               memcpy(dst, (const uint8_t *)base + off, bytes);
               (void)pan_kmod_bo_munmap(bo, base, (size_t)bo_size);
               return 0;
            }
         }
      }
   }

   dec_stream_cache_clean(decode->src_buffer, decode->src_offset, bytes);

   gpu = dec_gpu_get_hook != NULL ? dec_gpu_get_hook(queue)
                                  : panvk_video_gpu_get(queue);
   if (gpu == NULL) {
      dec_fail(PANVK_VIDEO_DEC_REASON_COPY, session, frame, "dst", "gpuQueue", 0,
               "the queue has no internal GPU queue; the frame is not "
               "submitted");
      return -1;
   }
   result = panvk_video_gpu_begin(gpu, &cmdbuf);
   if (result != VK_SUCCESS) {
      dec_fail(PANVK_VIDEO_DEC_REASON_COPY, session, frame, "dst", "cmdbuf",
               (uint64_t)(unsigned)result,
               "no internal command buffer is taken; the frame is not "
               "submitted");
      return result == VK_ERROR_DEVICE_LOST ? -ENODEV : -1;
   }
   result = panvk_video_gpu_record_bitstream_copy(
      gpu, decode->src_buffer, decode->src_offset, bytes, block);
   if (result != VK_SUCCESS) {
      dec_fail(PANVK_VIDEO_DEC_REASON_COPY, session, frame, "dst", "copy",
               (uint64_t)(unsigned)result,
               "recording the bitstream copy failed (the copy wrote its own "
               "reason); the frame is not submitted");
      return result == VK_ERROR_DEVICE_LOST ? -ENODEV : -1;
   }
   result = panvk_video_gpu_end_and_wait(gpu);
   if (result != VK_SUCCESS) {
      dec_fail(PANVK_VIDEO_DEC_REASON_COPY, session, frame, "dst", "copyWait",
               (uint64_t)(unsigned)result,
               "the bitstream copy is not submitted or did not complete; the "
               "frame is not submitted");
      return result == VK_ERROR_DEVICE_LOST ? -ENODEV : -1;
   }
   return 0;
}

/* 记录的执行结果（第 8 步）：公共层的结局码换算成记录的执行结局。设备丢失的两种
 * 返回值（这里与公共层的结局）都接同一条路。 */
static uint32_t
dec_result_of(int32_t core_result)
{
   return core_result == 0 ? PANVK_VIDEO_DEC_RECORD_COMPLETE
                           : PANVK_VIDEO_DEC_RECORD_ERROR;
}

/* 一帧的八步（见文件头）。结果写进记录的执行上下文；回 0 继续执行后面的记录，
 * -ENODEV 设备丢失（已置队列丢失）。 */
int
panvk_video_decode_frame(struct panvk_video_queue *queue,
                         struct panvk_video_session *session,
                         const struct panvk_video_cmd_decode *decode)
{
   const uint32_t frame = dec_next_frame();
   const struct panvk_video_dec_params *params;
   struct dec_picture dst;
   struct dec_picture refs[PANVK_VIDEO_DEC_MAX_REFS];
   uint32_t ref_count;
   uint32_t i;
   struct panvk_video_dec_target target;
   uint32_t dst_luma = 0, dst_chroma = 0;
   void *block = NULL;
   uint64_t block_size = 0, block_va = 0;
   uint32_t slot = 0;
   uint64_t wait_fence = 0;
   int ret;
   uint32_t result = PANVK_VIDEO_DEC_RECORD_ERROR;

   if (queue == NULL || decode == NULL)
      return -1;

   /* 1. 录制时已经标为不合格：原因在录制时写过，这一帧不提交。 */
   if (decode->unqualified) {
      if (dec_reason_first(PANVK_VIDEO_DEC_REASON_UNQUALIFIED)) {
         mesa_logw("panvk: video decode frame refused (object=decode record %p "
                   "binding=none field=unqualified value=1 frame=%u; %s)",
                   (const void *)decode, frame,
                   decode->why[0] != '\0'
                      ? decode->why
                      : "the record was marked unqualified when it was "
                        "recorded");
      }
      dec_record_note(decode, result);
      return 0;
   }
   if (session == NULL) {
      if (dec_reason_first(PANVK_VIDEO_DEC_REASON_NO_SESSION)) {
         mesa_logw("panvk: video decode frame refused (object=decode record %p "
                   "binding=none field=session value=NULL frame=%u; the decode "
                   "record is not inside a video coding scope, so there is no "
                   "session to decode with)", (const void *)decode, frame);
      }
      dec_record_note(decode, result);
      return 0;
   }

   /* 2. 取会话锁；未初始化（从没执行过 RESET）时这一帧不能解。 */
   simple_mtx_lock(&session->lock);
   if (!session->initialized) {
      dec_refuse(PANVK_VIDEO_DEC_REASON_NOT_RESET, session, frame, "none",
                 "initialized", 0,
                 "the session has not been reset since it was created "
                 "(VkVideoCodingControlInfoKHR RESET is required before the "
                 "first frame); the frame is not submitted");
      simple_mtx_unlock(&session->lock);
      dec_record_note(decode, result);
      return 0;
   }
   if (session->bad) {
      dec_refuse(PANVK_VIDEO_DEC_REASON_SESSION_BAD, session, frame, "none",
                 "sessionState", 1,
                 "an earlier reset could not rebuild the decoder blocks, or a "
                 "rebind failed; this session decodes no more frames");
      simple_mtx_unlock(&session->lock);
      dec_record_note(decode, result);
      return 0;
   }
   if (session->queue != queue || session->dec == NULL) {
      dec_refuse(PANVK_VIDEO_DEC_REASON_UNBOUND, session, frame, "none",
                 "queue", (uint64_t)(uintptr_t)session->queue,
                 "the session is not bound to the queue that runs this frame "
                 "(no BEGIN_CODING of this queue ran before it); the frame is "
                 "not submitted");
      simple_mtx_unlock(&session->lock);
      dec_record_note(decode, result);
      return 0;
   }

   /* 换算好的参数块：录制时按格式填好，执行一侧只按字节数取指针。 */
   params = decode->translated.data;
   if (params == NULL || decode->translated.size < sizeof(*params)) {
      dec_refuse(PANVK_VIDEO_DEC_REASON_PARAMS, session, frame, "none",
                 "translated", decode->translated.size,
                 "the recorded translation of this frame is missing or smaller "
                 "than its header; the frame is not submitted");
      goto out_unlock;
   }
   {
      const uint64_t want_bytes = panvk_video_dec_params_bytes(params);

      if (params->codec != (uint32_t)session->codec ||
          params->pic_bytes == 0 || params->slice_size == 0 ||
          params->slice_count == 0 || params->stream_bytes == 0 ||
          want_bytes > decode->translated.size) {
         dec_refuse(PANVK_VIDEO_DEC_REASON_PARAMS, session, frame, "none",
                    "translated", want_bytes,
                    "the recorded translation does not carry one picture "
                    "parameter block, a slice table and a bitstream for this "
                    "session's codec; the frame is not submitted");
         goto out_unlock;
      }
   }

   /* 3. 核绑定：输出图像、参考槽号与不重复、8 位格式的行距。 */
   if (!dec_picture_check(session, frame, &decode->dst, "dst", &dst))
      goto out_unlock;
   ref_count = decode->ref_count;
   if (ref_count > session->vk.max_active_ref_pics ||
       ref_count > PANVK_VIDEO_DEC_MAX_REFS) {
      dec_refuse(PANVK_VIDEO_DEC_REASON_SLOT, session, frame, "none",
                 "referenceSlotCount", ref_count,
                 "the frame names more reference slots than the session's "
                 "maxActiveReferencePictures; the frame is not submitted");
      goto out_unlock;
   }

   {
      const int32_t max_dpb = (int32_t)session->vk.max_dpb_slots;
      int32_t seen[PANVK_VIDEO_DEC_MAX_REFS + 1u];
      uint32_t seen_count = 0;

      /* 本帧的表面号（pSetupReferenceSlot 的 slotIndex）与各参考的槽号都在会话的
       * DPB 槽范围里，且互不相同。没有 pSetupReferenceSlot 时换算函数用会话的临时
       * 号 maxDpbSlots，这里不另造。 */
      if (decode->has_setup) {
         if (decode->setup.slot_index < 0 ||
             decode->setup.slot_index >= max_dpb) {
            dec_refuse(PANVK_VIDEO_DEC_REASON_SLOT, session, frame, "setup",
                       "slotIndex", (uint64_t)decode->setup.slot_index,
                       "the setup reference slot is outside the session's DPB "
                       "slot range (0..maxDpbSlots-1); the frame is not "
                       "submitted");
            goto out_unlock;
         }
         seen[seen_count++] = decode->setup.slot_index;
      }
      for (i = 0; i < ref_count; i++) {
         const struct panvk_video_cmd_slot *ref = &decode->refs[i];
         uint32_t k;

         if (ref->slot_index < 0 || ref->slot_index >= max_dpb) {
            dec_refuse(PANVK_VIDEO_DEC_REASON_SLOT, session, frame, "ref",
                       "slotIndex", (uint64_t)ref->slot_index,
                       "a reference slot is outside the session's DPB slot "
                       "range (0..maxDpbSlots-1); the frame is not submitted");
            goto out_unlock;
         }
         for (k = 0; k < seen_count; k++) {
            if (seen[k] == ref->slot_index) {
               dec_refuse(PANVK_VIDEO_DEC_REASON_SLOT_DUP, session, frame,
                          "ref", "slotIndex", (uint64_t)ref->slot_index,
                          "the same DPB slot is named twice by this frame (the "
                          "setup slot counts as a name); the frame is not "
                          "submitted");
               goto out_unlock;
            }
         }
         seen[seen_count++] = ref->slot_index;

         refs[i].image = NULL;
         refs[i].layer = 0;
         if (!ref->has_picture)
            continue;
         if (!dec_picture_check(session, frame, &ref->picture, "ref", &refs[i]))
            goto out_unlock;
         /* 8 位格式的参考行距等于输出行距：单元对全部参考只用一套行距
          * （vcodec_h264.h 与 vcodec_hevc.h 的表面表一段）。AV1 的参考读公共层的
          * 内部参考面，VP9 的参考行距按每表面一项写在 VCODEC_VP9_SURFACE.Stride，
          * 两者都不读应用的参考图像行距，因此没有这一条。 */
         if (!dec_session_is_av1(session) && !dec_session_is_vp9(session) &&
             dec_session_is_8bit(session) &&
             refs[i].image->video.row_pitch_B != dst.image->video.row_pitch_B) {
            dec_refuse(PANVK_VIDEO_DEC_REASON_STRIDE, session, frame, "ref",
                       "image.rowPitch", refs[i].image->video.row_pitch_B,
                       "a reference image's row pitch is not the output image's "
                       "row pitch, and the decode unit programs one row pitch "
                       "for all surfaces; the frame is not submitted");
            goto out_unlock;
         }
      }
   }
   /* 本实现只报 DPB 与输出重合：设了 setup 槽时它的图像必须与输出
    * 图像是同一张图像、同一层，否则这一帧的写法与报出的能力不符。带胶片颗粒的 AV1
    * 帧是例外：VUID 要求应用的输出图像与重建图像不同（av1_decode.adoc 第 490～498
    * 行），录制时已核对两者的资源不同；这一帧只写输出图像，DPB 图像不写（设计第
    * 9 条，参考读公共层的内部参考面）。 */
   if (decode->has_setup && decode->setup.has_picture) {
      struct dec_picture setup;

      if (!dec_picture_check(session, frame, &decode->setup.picture, "setup",
                             &setup))
         goto out_unlock;
      if (dec_frame_applies_grain(session, params)) {
         /* 胶片颗粒帧：输出与重建图像不同是规则，不在此拒绝。 */
      } else if (setup.image != dst.image || setup.layer != dst.layer) {
         dec_refuse(PANVK_VIDEO_DEC_REASON_IMAGE, session, frame, "setup",
                    "pPictureResource",
                    (uint64_t)(uintptr_t)decode->setup.picture.image_view,
                    "the setup reference picture must be the same image layer "
                    "as the decode output picture, because this implementation "
                    "supports DPB and output coinciding only; the frame is not "
                    "submitted");
         goto out_unlock;
      }
   }

   /* 5. 取地址：输出与各参考图像的 32 位地址。 */
   if (!dec_picture_address(session, frame, &dst, "dst", &dst_luma, &dst_chroma))
      goto out_unlock;
   if (dst.image->video.row_pitch_B > 0xFFFFFFFFull ||
       dst.image->video.row_pitch_B == 0 ||
       dst.image->video.aligned_height_px == 0) {
      dec_refuse(PANVK_VIDEO_DEC_REASON_ADDRESS, session, frame, "dst",
                 "image.rowPitch", dst.image->video.row_pitch_B,
                 "the output image's row pitch or aligned height does not fit "
                 "the decode target; the frame is not submitted");
      goto out_unlock;
   }
   memset(&target, 0, sizeof target);
   target.luma = dst_luma;
   target.chroma = dst_chroma;
   target.stride = (uint32_t)dst.image->video.row_pitch_B;
   target.aligned_height = dst.image->video.aligned_height_px;
   target.compact = 0;
   target.dxgi = session->output_dxgi;

   /* 10 位格式写会话的紧凑面：解码单元写它的两个平面，公共层解完之后的 convert
    * 把它转成应用的 P010。面号与换算函数交给公共层的 CurrPic 相同：有 setup 槽时
    * 是它的 slotIndex，没有时用会话的临时号 maxDpbSlots。 */
   if (dec_session_is_b10(session)) {
      uint32_t compact_luma = 0, compact_chroma = 0;
      uint32_t compact_stride = 0, compact_aligned = 0;
      const uint32_t surface = decode->has_setup
                                  ? (uint32_t)decode->setup.slot_index
                                  : session->vk.max_dpb_slots;
      uint64_t dst_luma_gpu = 0, dst_chroma_gpu = 0;

      /* 转换着色器在 Mali 上写应用图像，用内存对象的 GPU 地址；解码单元用的
       * 32 位视频地址不交给它。 */
      if (!dec_picture_gpu_address(session, frame, &dst, "dst", &dst_luma_gpu,
                                   &dst_chroma_gpu))
         goto out_unlock;
      if (panvk_video_b10_prepare(session, surface, dst_luma_gpu,
                                  dst_chroma_gpu, target.stride,
                                  dst.image->vk.extent.width,
                                  dst.image->vk.extent.height, &compact_luma,
                                  &compact_chroma, &compact_stride,
                                  &compact_aligned) != 0) {
         dec_fail(PANVK_VIDEO_DEC_REASON_COMPACT, session, frame, "dst",
                  "compactSurface", surface,
                  "the compact reference surface of this 10-bit frame could not "
                  "be created; the frame is not submitted");
         goto out_unlock;
      }
      target.luma = compact_luma;
      target.chroma = compact_chroma;
      target.stride = compact_stride;
      target.aligned_height = compact_aligned;
      target.compact = 1;
   }
   dec_last_target = target;

   /* 6. 8 位格式按参考改记亮度地址。表里没有的槽不造项（SetLuma 回 -EINVAL）；
    * 公共层按"缺参考"处理，这一帧仍然提交。AV1 的参考读公共层的内部参考面，应用
    * 参考图像的地址不参与解码，因此不取、也不改记。 */
   if (!dec_session_is_av1(session) && !dec_session_is_b10(session)) {
      for (i = 0; i < ref_count; i++) {
         uint32_t luma32 = 0, chroma32 = 0;

         if (refs[i].image == NULL)
            continue;
         if (!dec_picture_address(session, frame, &refs[i], "ref", &luma32,
                                  &chroma32))
            goto out_unlock;
         (void)panvk_video_dec_surface_set_luma(
            session->dec, (uint32_t)decode->refs[i].slot_index,
            (uint64_t)luma32);
      }
   }

   /* 7. 选作业槽 → 拷码流 → 片表副本 → 一帧的输入 → 结束帧。 */
   ret = panvk_video_dec_pick_slot(session->dec, &slot, &wait_fence);
   if (ret != 0) {
      if (ret == -ENODEV) {
         dec_fail(PANVK_VIDEO_DEC_REASON_PICK, session, frame, "none",
                  "jobSlot", wait_fence,
                  "the device is lost while waiting for a job slot");
         simple_mtx_unlock(&session->lock);
         dec_record_note(decode, result);
         vk_queue_set_lost(&queue->vk,
                           "video session %p: waiting a job slot to fence "
                           "%" PRIu64 " lost the device",
                           (const void *)session, wait_fence);
         return -ENODEV;
      }
      dec_fail(PANVK_VIDEO_DEC_REASON_PICK, session, frame, "none", "jobSlot",
               wait_fence,
               "no job slot could be taken for this frame; the frame is not "
               "submitted");
      goto out_unlock;
   }
   if (panvk_video_dec_slot_stream(session->dec, slot, &block, &block_size,
                                   &block_va) != 0 || block == NULL) {
      dec_fail(PANVK_VIDEO_DEC_REASON_STREAM, session, frame, "none",
               "bitstreamBlock", slot,
               "the job slot has no bitstream block; the frame is not "
               "submitted");
      goto out_unlock;
   }
   if (block_size == 0)
      block_size = panvk_video_gpu_block_size(block);
   if ((uint64_t)params->stream_bytes > block_size) {
      dec_fail(PANVK_VIDEO_DEC_REASON_STREAM, session, frame, "none",
               "srcBufferRange", params->stream_bytes,
               "the frame's bitstream is larger than the job slot's bitstream "
               "block; the frame is not submitted");
      goto out_unlock;
   }
   ret = dec_copy_stream(queue, session, frame, decode, block,
                         params->stream_bytes);
   if (ret != 0) {
      if (ret == -ENODEV) {
         simple_mtx_unlock(&session->lock);
         dec_record_note(decode, result);
         return -ENODEV;
      }
      goto out_unlock;
   }

   {
      const uint64_t slice_bytes =
         (uint64_t)params->slice_size * params->slice_count;
      void *slices;
      struct panvk_video_dec_frame in;
      struct panvk_video_dec_outcome out;

      /* 片表的可写副本：结束帧就地改排码流与片表，记录里的原件不能改。 */
      slices = malloc((size_t)slice_bytes);
      if (slices == NULL) {
         dec_fail(PANVK_VIDEO_DEC_REASON_SLICES, session, frame, "none",
                  "sliceControl", slice_bytes,
                  "no host memory for the slice table copy; the frame is not "
                  "submitted");
         goto out_unlock;
      }
      memcpy(slices,
             panvk_video_dec_params_at(
                params, panvk_video_dec_params_slice_offset(params)),
             (size_t)slice_bytes);

      memset(&in, 0, sizeof in);
      in.slot = slot;
      in.frame = frame;
      in.stream_bytes = params->stream_bytes;
      in.slice_cap = params->slice_count;
      in.pic = panvk_video_dec_params_at(
         params, panvk_video_dec_params_pic_offset(params));
      in.pic_bytes = params->pic_bytes;
      in.qm = params->qm_bytes != 0u
                 ? panvk_video_dec_params_at(
                      params, panvk_video_dec_params_qm_offset(params))
                 : NULL;
      in.qm_bytes = params->qm_bytes;
      in.slices = slices;
      in.slice_size = params->slice_size;
      in.slice_count = params->slice_count;
      in.av1_tile_size_bytes = params->av1_tile_size_bytes;

      memset(&out, 0, sizeof out);
      if (panvk_video_dec_end_frame(session->dec, &in, &target, &out) != 0) {
         dec_fail(PANVK_VIDEO_DEC_REASON_SLICES, session, frame, "none",
                  "endFrame", 0,
                  "the decoder object is not built; the frame is not decoded");
         free(slices);
         goto out_unlock;
      }
      free(slices);

      /* 8. 结局：OK → COMPLETE，其余 → ERROR。设备丢失时置队列丢失并让调用方停
       * 止执行本段后面的命令。 */
      result = dec_result_of(out.result);
      if (out.result == 4) {
         dec_fail(PANVK_VIDEO_DEC_REASON_RESULT, session, frame, "none",
                  "result", (uint64_t)(uint32_t)out.result,
                  "the decoder layer reports the device lost; later commands of "
                  "this segment do not run");
         simple_mtx_unlock(&session->lock);
         dec_record_note(decode, result);
         vk_queue_set_lost(&queue->vk,
                           "video session %p: decoding a frame lost the device",
                           (const void *)session);
         return -ENODEV;
      }
      if (result != PANVK_VIDEO_DEC_RECORD_COMPLETE) {
         dec_fail(PANVK_VIDEO_DEC_REASON_RESULT, session, frame, "none",
                  "result", (uint64_t)(uint32_t)out.result,
                  "the decoder layer refused or failed this frame (the detail "
                  "is written by the decoder layer); the query reports ERROR");
      }
   }

out_unlock:
   simple_mtx_unlock(&session->lock);
   dec_record_note(decode, result);
   return 0;
}

/* ------------------------------------------------------------------ */
/* BEGIN_CODING 与 CONTROL                                             */
/* ------------------------------------------------------------------ */

int
panvk_video_decode_begin(struct panvk_video_queue *queue,
                         struct panvk_video_session *session)
{
   if (queue == NULL || session == NULL)
      return 0;

   simple_mtx_lock(&session->lock);
   if (session->queue != queue) {
      /* 会话可以在没有视频队列的设备上建；执行时绑到这条队列。绑在另一条队列上
       * 时先经公共层的重绑等旧队列上的最后一个作业，再换句柄。 */
      if (session->queue != NULL && session->dec != NULL) {
         const uint32_t frame = dec_next_frame();
         const int ret = panvk_video_dec_object_rebind(
            session->dec, session->node_home, session->node_job);

         if (ret != 0) {
            session->bad = true;
            session->queue = queue;
            if (ret == -ENODEV) {
               dec_fail(PANVK_VIDEO_DEC_REASON_REBIND, session, frame, "none",
                        "sessionQueue", 0,
                        "waiting the last job of the previous queue lost the "
                        "device; this session decodes no more frames");
               simple_mtx_unlock(&session->lock);
               vk_queue_set_lost(&queue->vk,
                                 "video session %p: rebinding to another queue "
                                 "lost the device", (const void *)session);
               return -ENODEV;
            }
            dec_fail(PANVK_VIDEO_DEC_REASON_REBIND, session, frame, "none",
                     "sessionQueue", 0,
                     "the last job of the previous queue was not waited for "
                     "and the queue handles stay unchanged; this session "
                     "decodes no more frames");
         }
      }
      session->queue = queue;
   }
   simple_mtx_unlock(&session->lock);
   return 0;
}

int
panvk_video_decode_control(struct panvk_video_queue *queue,
                           struct panvk_video_session *session, uint32_t flags,
                           uint32_t frame)
{
   const uint32_t my_frame = frame != 0u ? frame : dec_next_frame();

   (void)queue;
   if (session == NULL) {
      if (dec_reason_first(PANVK_VIDEO_DEC_REASON_NO_SESSION)) {
         mesa_logw("panvk: video coding control ignored (object=control record "
                   "binding=none field=session value=NULL frame=%u; the control "
                   "command is not inside a video coding scope)", my_frame);
      }
      return 0;
   }
   if ((flags & VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR) == 0u)
      return 0; /* 本实现只认 RESET；其余位在录制时写过一行 */

   simple_mtx_lock(&session->lock);
   if (!session->initialized) {
      /* 第一次只置"已初始化"：建会话时刚建过块，没有要重置的东西。 */
      session->initialized = true;
      simple_mtx_unlock(&session->lock);
      return 0;
   }
   if (session->bad || session->dec == NULL) {
      simple_mtx_unlock(&session->lock);
      return 0;
   }
   /* 之后：等在途作业（VideoCoreDecDestroy）再重建（VideoCoreDecBuild）。公共层
    * 没有单独的重置入口；重置少见（换流、寻址），代价可以接受。 */
   {
      const int ret = panvk_video_dec_object_rebuild(session->dec);

      if (ret != 0) {
         session->bad = true;
         dec_fail(PANVK_VIDEO_DEC_REASON_REBUILD, session, my_frame, "none",
                  "rebuild", (uint64_t)(uint32_t)(-ret),
                  ret == -2
                     ? "the wait before the reset did not complete, so the "
                       "32-bit addresses are kept and the blocks are not "
                       "rebuilt; this session decodes no more frames"
                     : "the decoder blocks could not be rebuilt after the "
                       "reset; this session decodes no more frames");
      }
   }
   simple_mtx_unlock(&session->lock);
   return 0;
}
