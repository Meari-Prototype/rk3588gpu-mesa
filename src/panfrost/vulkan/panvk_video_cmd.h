/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-DEC、VID-VKV-ENC

/*
 * panvk_video_cmd.h --
 *     Vulkan 视频解码命令缓冲与它的入口层。
 *
 *     视频队列族的命令池分出的命令缓冲是独立类型 struct panvk_video_cmd_buffer
 *     （首成员 struct vk_command_buffer）：运行时的命令缓冲状态、标签与
 *     vk_command_buffer_init/reset/finish 全部沿用，3D 命令缓冲的路径一行不改。
 *
 *     录制是线性链表：每个节点 {种类, 载荷}，载荷按种类定长或带尾随数组。驱动的
 *     执行一侧（工作线程）按链表次序解释；录制时把应用给的指针链上的值取下来存进
 *     载荷，录制返回之后不再看应用的数组。
 *
 *     解码与编码的记录在同一张链表里：解码的载荷与换算在 panvk_video_cmd.c，编码的
 *     （ENCODE、CONTROL 的码率与质量级别、BEGIN_CODING 的码率核对）在
 *     panvk_video_enc_cmd.c。两者共用的取值与分配在本头下面声明。
 *
 *     入口层（panvk_video_layer.c）在设备分派表的最前面装一层 panvk_video_* 入口：
 *     命令缓冲的 ops 指向本文件的视频一份时按视频记录，否则原样转到下一层。因此
 *     3D 命令缓冲的行为与起点相同（只是多一次转发），没有视频族（解码或编码）的
 *     设备不装层。
 *
 *     本头只被实现了视频命令缓冲的 .c 与它的单测包含，不含任何内核契约头：它被
 *     panvk_cmd_pool.c 这一无条件编译的共享 TU 包含（只在 _WIN32 下），因此这里
 *     不能出现 Windows 与 kmod 的头。
 */

#ifndef PANVK_VIDEO_CMD_H
#define PANVK_VIDEO_CMD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "vulkan/vulkan_core.h"

#include "vk_command_buffer.h"

/* 编码记录的 CONTROL 载荷里有会话码率状态的一份（应用给的那一段）。本头因此要
 * 那个结构的定义；它只带 Vulkan 头与工具头，不带编码库的头（见它的文件头）。它
 * 声明的一个入口按 struct vk_video_session_parameters 的指针取名，那个类型在这里
 * 只前向声明即可（定义在运行时 vk_video.h，本头不依赖它）。 */
struct vk_video_session_parameters;

#include "panvk_video_enc.h"

struct vk_device;
struct vk_device_dispatch_table;
struct vk_video_session;

/* 记录的种类。次序即本头声明的次序（诊断用；执行按链表次序）。
 *
 * 没有标签与时间戳的种类：标签类命令走运行时的公共实现（只动 vk_command_buffer
 * 的 labels），时间戳在位数为 0 的族上收到即写一行、不记录。 */
enum panvk_video_cmd_kind {
   PANVK_VIDEO_CMD_BEGIN_CODING = 0,
   PANVK_VIDEO_CMD_CONTROL,
   PANVK_VIDEO_CMD_END_CODING,
   PANVK_VIDEO_CMD_DECODE,
   PANVK_VIDEO_CMD_ENCODE,
   PANVK_VIDEO_CMD_BARRIER,
   PANVK_VIDEO_CMD_SET_EVENT,
   PANVK_VIDEO_CMD_RESET_EVENT,
   PANVK_VIDEO_CMD_WAIT_EVENTS,
   PANVK_VIDEO_CMD_RESET_QUERY,
   PANVK_VIDEO_CMD_BEGIN_QUERY,
   PANVK_VIDEO_CMD_END_QUERY,
   PANVK_VIDEO_CMD_KIND_COUNT,
};

/* 每种拒绝与失败的原因。每类在一条命令缓冲上第一次出现时写全文，此后只计数。 */
enum panvk_video_cmd_reason {
   PANVK_VIDEO_CMD_REASON_ALLOC = 0,
   PANVK_VIDEO_CMD_REASON_NO_TRANSLATE,
   PANVK_VIDEO_CMD_REASON_NO_CODING_SCOPE,
   PANVK_VIDEO_CMD_REASON_CONTROL_FLAGS,
   PANVK_VIDEO_CMD_REASON_TIMESTAMP,
   /* 编码：录制时已能判定的七种拒绝各占一项（panvk_video_enc_cmd.c），另有格式、
    * 编码范围与换算三项。 */
   PANVK_VIDEO_CMD_REASON_ENCODE_NO_PICTURE_INFO,
   PANVK_VIDEO_CMD_REASON_ENCODE_SLICE_COUNT,
   PANVK_VIDEO_CMD_REASON_ENCODE_PREFIX_NALU,
   PANVK_VIDEO_CMD_REASON_ENCODE_B_SLICE,
   PANVK_VIDEO_CMD_REASON_ENCODE_I_FRAME,
   PANVK_VIDEO_CMD_REASON_ENCODE_PIC_TYPE,
   PANVK_VIDEO_CMD_REASON_ENCODE_REFS,
   PANVK_VIDEO_CMD_REASON_ENCODE_FLAGS,
   PANVK_VIDEO_CMD_REASON_ENCODE_CODED_OFFSET,
   PANVK_VIDEO_CMD_REASON_ENCODE_NO_SCOPE,
   PANVK_VIDEO_CMD_REASON_ENCODE_NO_TRANSLATE,
   PANVK_VIDEO_CMD_REASON_ENCODE_TRANSLATE,
   /* 编码的 CONTROL 与 BEGIN_CODING。 */
   PANVK_VIDEO_CMD_REASON_CONTROL_RC_MISSING,
   PANVK_VIDEO_CMD_REASON_CONTROL_RC_MODE,
   PANVK_VIDEO_CMD_REASON_CONTROL_RC_REJECTED,
   PANVK_VIDEO_CMD_REASON_CONTROL_QUALITY,
   PANVK_VIDEO_CMD_REASON_BEGIN_RC_MISMATCH,
   /* vkCmdExecuteCommands：进入的次级命令缓冲不是一个可执行的视频命令缓冲。 */
   PANVK_VIDEO_CMD_REASON_EXECUTE_BUFFER,
   PANVK_VIDEO_CMD_REASON_COUNT,
};

/* 一条记录。载荷紧跟在这个头之后（offsetof(payload) 是 16，按 8 字节对齐）。
 * 一次录制一条分配，复位与销毁整条链表一起放掉。 */
struct panvk_video_cmd_record {
   struct panvk_video_cmd_record *next;
   uint32_t kind;
   uint32_t payload_size;
   uint8_t payload[];
};

static inline void *
panvk_video_cmd_record_payload(const struct panvk_video_cmd_record *record)
{
   return (void *)((uint8_t *)record +
                   offsetof(struct panvk_video_cmd_record, payload));
}

/* 一张视频图像的绑定。pNext 链上的指针在录制返回之后不再有效，因此只取字段。 */
struct panvk_video_cmd_picture {
   VkOffset2D coded_offset;
   VkExtent2D coded_extent;
   uint32_t base_array_layer;
   /* 应用给的图像视图。句柄在录制返回之后仍然有效（应用保证提交完成前不销毁），
     执行时再换成 panvk 的图像对象。 */
   VkImageView image_view;
};

/* 一张视频图像在图像里的层号（解码与编码的执行一侧共用）。
 *
 * VkVideoPictureResourceInfoKHR::baseArrayLayer 是相对于 imageViewBinding 建立时的
 * 子资源范围的层号，必须小于视图的 layerCount
 * [参考: ext-src/vulkan-docs/chapters/videocoding.adoc:65-68、102-104]。因此图像里的
 * 层号 = 视图的起始层 + baseArrayLayer。一张多层 DPB 图像常见的用法是每个槽一个单层
 * 视图（起始层各不相同、baseArrayLayer 都是 0），不加视图的起始层，所有槽都会落到
 * 第 0 层。
 *
 * 合格时写 *out_layer 并回 true。不合格（baseArrayLayer 不小于视图的 layerCount，或
 * 换算出的层号不在图像的层数之内）时回 false，并把原因（视图的两项与图像的层数）写进
 * why，供调用者的拒绝行使用。 */
static inline bool
panvk_video_cmd_picture_layer(const struct panvk_video_cmd_picture *pic,
                              uint32_t view_base_layer,
                              uint32_t view_layer_count, uint32_t image_layers,
                              uint32_t *out_layer, char *why, size_t why_size)
{
   if (pic->base_array_layer >= view_layer_count) {
      snprintf(why, why_size,
               "baseArrayLayer is relative to the image view and must be below "
               "the view's layerCount (view baseArrayLayer %u layerCount %u, "
               "image arrayLayers %u); the frame is not submitted",
               view_base_layer, view_layer_count, image_layers);
      return false;
   }
   if (view_base_layer >= image_layers ||
       pic->base_array_layer >= image_layers - view_base_layer) {
      snprintf(why, why_size,
               "the view's baseArrayLayer plus the picture's baseArrayLayer is "
               "past the image's array layers (view baseArrayLayer %u layerCount "
               "%u, image arrayLayers %u); the frame is not submitted",
               view_base_layer, view_layer_count, image_layers);
      return false;
   }
   *out_layer = view_base_layer + pic->base_array_layer;
   return true;
}

/* 一个 DPB 槽号是否在会话的槽范围 [0, maxDpbSlots) 之内（解码各格式的换算与编码
 * 的录制共用）。规范：setup 槽与每个参考槽的 slotIndex 必须小于会话的 maxDpbSlots
 * （VUID-vkCmdDecodeVideoKHR-pDecodeInfo-07170、VUID-vkCmdDecodeVideoKHR-slotIndex-07256
 * [参考: ext-src/vulkan-docs/chapters/video/decode.adoc:615-618、634-638]；
 * VUID-vkCmdEncodeVideoKHR-pEncodeInfo-08213、VUID-vkCmdEncodeVideoKHR-slotIndex-08217
 * [参考: ext-src/vulkan-docs/chapters/video/encode.adoc:1173-1177、1191-1195]）。
 * 负的槽号不是合法的槽。 */
static inline bool
panvk_video_cmd_slot_in_range(int32_t slot_index, uint32_t max_dpb_slots)
{
   return slot_index >= 0 && (uint32_t)slot_index < max_dpb_slots;
}

/* 一个参考槽：槽号与（可选的）图像绑定。 */
struct panvk_video_cmd_slot {
   int32_t slot_index;
   bool has_picture;
   struct panvk_video_cmd_picture picture;
};

/* maintenance1 的内联查询（VkVideoInlineQueryInfoKHR 在参数的 pNext 链上）。 */
struct panvk_video_cmd_query {
   bool present;
   VkQueryPool pool;
   uint32_t first;
   uint32_t count;
};

/* 码率状态的一份副本，只取应用给的字段：与 VkVideoEncodeRateControlInfoKHR、它
 * pNext 上的格式专用码率信息（H.264、H.265）以及第 0 层结构逐项对应。BEGIN_CODING
 * 的载荷用它核对，ENCODE 不与它有关系；执行一侧用的完整状态是 CONTROL 载荷里的
 * struct panvk_video_enc_rc_state。 */
struct panvk_video_cmd_rc_check {
   bool present;
   uint32_t mode;      /* VkVideoEncodeRateControlModeFlagBitsKHR 的取值 */
   uint32_t layer_count;
   uint64_t average_bitrate;
   uint64_t peak_bitrate;
   uint32_t frame_rate_num;
   uint32_t frame_rate_den;
   uint32_t virtual_buffer_ms;
   uint32_t initial_virtual_buffer_ms;
   uint32_t gop_frames;
   uint32_t idr_period;
   uint32_t consecutive_b_frames;
   uint32_t temporal_layer_count; /* H.264 的 temporalLayerCount、H.265 的 subLayerCount */
   bool use_min_qp;
   bool use_max_qp;
   int32_t min_qp_i;
   int32_t min_qp_p;
   int32_t max_qp_i;
   int32_t max_qp_p;
};

/* BEGIN_CODING 的载荷：会话、参数集对象、绑定的槽（尾随 slots[]）。编码会话的
 * 码率信息（pNext 上的 VkVideoEncodeRateControlInfoKHR）只作核对，驱动不改状态。 */
struct panvk_video_cmd_begin_coding {
   VkVideoSessionKHR session;
   VkVideoSessionParametersKHR parameters;
   VkVideoBeginCodingFlagsKHR flags;
   struct panvk_video_cmd_query query;
   struct panvk_video_cmd_rc_check rc;
   uint32_t slot_count;
   struct panvk_video_cmd_slot slots[];
};

/* CONTROL 记录里的码率状态：只存应用给的那一段（struct panvk_video_enc_rc_state 的
 * 开头 PANVK_VIDEO_ENC_RC_PARAMS_BYTES 字节，字段与次序逐项相同）。模型状态与进度
 * （8576 字节的 model 区与三个标志）是会话自己的，每条记录存一份只会让 CONTROL 记录
 * 多出 8.6 KB 的零。
 *
 * 取用时经 panvk_video_cmd_control_rc 换成 const struct panvk_video_enc_rc_state *：
 * 换算与 CONTROL 的执行只看开头那一段，两者按同一个类型读。偏移 0 是这个约定
 * 的硬前提，panvk_video_enc_cmd.c 有编译期核对。 */
struct panvk_video_enc_rc_params {
   enum panvk_video_enc_rc_mode mode;
   int32_t qp;
   uint64_t average_bitrate;
   uint64_t peak_bitrate;
   uint32_t gop_length;
   uint32_t idr_period;

   uint32_t layer_count;
   uint32_t frame_rate_num;
   uint32_t frame_rate_den;
   uint32_t virtual_buffer_ms;
   bool use_min_qp;
   bool use_max_qp;
   int32_t min_qp_i;
   int32_t min_qp_p;
   int32_t max_qp_i;
   int32_t max_qp_p;
};

/* CONTROL 的载荷。RESET 与解码相同；编码另认两位：
 *   · ENCODE_RATE_CONTROL：应用给的码率状态的一份（rc），与录制时换算的结论
 *     （rc_rejected）。换算拒绝的记录不改会话的码率状态，执行时写一行原因；
 *   · ENCODE_QUALITY_LEVEL：质量级别（能力报 maxQualityLevels 1）。
 * 其余位在录制时写一行、照记。 */
struct panvk_video_cmd_control {
   VkVideoCodingControlFlagsKHR flags;
   struct panvk_video_cmd_query query;

   /* 码率部分。rc 只有应用给的那一段（见 struct panvk_video_enc_rc_params）。 */
   bool rc_present;
   bool rc_rejected;
   uint32_t rc_reject_code;   /* 编码库的原因码 VENC_RC_* */
   uint64_t rc_reject_value;
   char rc_reject_field[24];
   uint32_t initial_virtual_buffer_ms;
   uint32_t consecutive_b_frames;
   uint32_t temporal_layer_count;
   struct panvk_video_enc_rc_params rc;

   /* 质量级别部分 */
   bool has_quality_level;
   uint32_t quality_level;
};

/* CONTROL 记录里的码率状态，按换算接点要的类型给：只有开头
 * PANVK_VIDEO_ENC_RC_PARAMS_BYTES 字节有意义，函数自己也只读这一段。指针指向记录里
 * 的那一份，记录存活期间有效。 */
static inline const struct panvk_video_enc_rc_state *
panvk_video_cmd_control_rc(const struct panvk_video_cmd_control *control)
{
   return (const struct panvk_video_enc_rc_state *)(const void *)&control->rc;
}

/* END_CODING 的载荷。 */
struct panvk_video_cmd_end_coding {
   VkVideoEndCodingFlagsKHR flags;
   struct panvk_video_cmd_query query;
};

/* 录制时交给换算函数的块：格式自己的结构（录制时填），随本记录释放。 */
struct panvk_video_cmd_translated {
   void *data;
   uint32_t size;
};

/* DECODE 的载荷。绑定全部取字段；换算在录制时做完，结果放进
 * translated。没有会话的换算函数时记录标为不合格（执行一侧按它写查询 ERROR）。
 * 参考槽尾随在载荷之后（refs[]）。 */
struct panvk_video_cmd_decode {
   VkVideoDecodeFlagsKHR flags;
   VkBuffer src_buffer;
   VkDeviceSize src_offset;
   VkDeviceSize src_range;
   struct panvk_video_cmd_picture dst;
   /* pSetupReferenceSlot 为空时 has_setup 为假 */
   bool has_setup;
   struct panvk_video_cmd_slot setup;
   struct panvk_video_cmd_query query;
   struct panvk_video_cmd_translated translated;
   /* 不合格：没有换算、没有编码范围、换算拒绝等。why 是原因行 */
   bool unqualified;
   char why[96];
   uint32_t ref_count;
   struct panvk_video_cmd_slot refs[];
};

/* 编码一帧的参考信息：StdVideoEncodeH26xReferenceInfo 的副本（两种格式各自的
 * 结构，只用一个）。pNext 上的 VkVideoEncodeH26xDpbSlotInfoKHR 指向的一份在录制
 * 返回之后不再有效，这里按值取下来。 */
union panvk_video_cmd_ref_info {
   StdVideoEncodeH264ReferenceInfo h264;
   StdVideoEncodeH265ReferenceInfo h265;
};

/* 编码的一个槽：槽号、图像（codedOffset、codedExtent、层号、视图）与参考信息的
 * 副本。 */
struct panvk_video_cmd_enc_slot {
   struct panvk_video_cmd_slot slot;
   bool has_ref_info;
   union panvk_video_cmd_ref_info ref_info;
};

/* ENCODE 的载荷。录制时把应用的结构换算完：translated 是
 * 编码库的换算结果（外部参数集结构与一帧的字段），随记录释放；其余
 * 字段全部是录制时取下的值，录制返回之后不再看应用的指针、pNext 链与数组。
 *
 * 参考槽至多 1 个：应用给多于 1 个时记录标不合格，
 * refs[] 里只放第一个，ref_count 是记下的个数。query 是本帧生效的查询，内联查询
 * （pNext 上，至多一个）或录制时的活动查询（vkCmdBeginQuery 起的），两者至多一个。
 *
 * override_bits 是覆盖位，录制时按两道来源合起来置好：参数集的位
 * 由 BEGIN_CODING 绑定的参数对象在本帧的三个编号上查（panvk_video_enc_params.c 的
 * panvk_video_enc_params_override_bits，那份"改过"位图在参数对象的私有结构里），片头
 * 比较的几位按硬件写的取值置。位定义在 panvk_video_enc.h 的
 * enum panvk_video_enc_cmd_override_bit。
 * vps_id、sps_id、pps_id 记下本帧用的参数集编号（查参数集的位与写反馈用）。 */
struct panvk_video_cmd_encode {
   VkVideoEncodeFlagsKHR flags;
   uint32_t codec; /* enum panvk_video_enc_codec 的取值 */
   /* 本帧用的参数集编号（H.264 是 SPS 与 PPS，H.265 是 SPS 的 VPS 编号与 PPS 的
      两个编号）。录制时记下，供执行一侧补覆盖位的参数集部分与写反馈。 */
   uint32_t vps_id;
   uint32_t sps_id;
   uint32_t pps_id;
   struct panvk_video_cmd_picture src;
   VkBuffer dst_buffer;
   VkDeviceSize dst_offset;
   VkDeviceSize dst_range;
   uint32_t preceding_bytes;
   int32_t constant_qp; /* 一条片的 constantQp（一帧一片） */
   bool has_setup;
   struct panvk_video_cmd_enc_slot setup;
   uint32_t ref_count;
   struct panvk_video_cmd_enc_slot refs[1];
   struct panvk_video_cmd_query query;
   uint32_t override_bits;
   struct panvk_video_cmd_translated translated;
   /* 不合格：录制时已能判定的拒绝、没有换算、不在编码范围等。why 是原因行，以
    * "field=<字段> value=<取值>; <人读原因>" 的次序写：字段与取值在前，执行一侧把它们
    * 写进查询的错误行。192 字节够最长的字段路径（参考槽的 codedOffset 那一项，50 个
    * 字符）加一整句原因；装不下时末尾留省略号，截掉的是后面的散文。 */
   bool unqualified;
   char why[192];
};

/* 覆盖位的位定义在 panvk_video_enc.h 的
 * enum panvk_video_enc_cmd_override_bit：参数集的位由参数对象一侧的查询给出，片头
 * 比较的几位由下面的纯函数按硬件写的取值置位。 */

/* BARRIER 的载荷：只留作按序的占位，执行时不做事。 */
struct panvk_video_cmd_barrier {
   VkDependencyFlags dependency_flags;
   uint32_t memory_count;
   uint32_t buffer_count;
   uint32_t image_count;
};

/* SET_EVENT 的载荷。执行时工作线程按 CPU 的 vkSetEvent 同一写法写事件。 */
struct panvk_video_cmd_set_event {
   VkEvent event;
};

/* RESET_EVENT 的载荷。 */
struct panvk_video_cmd_reset_event {
   VkEvent event;
   VkPipelineStageFlags2 stage_mask;
};

/* WAIT_EVENTS 的载荷：事件数组尾随（events[]）。 */
struct panvk_video_cmd_wait_events {
   uint32_t event_count;
   VkEvent events[];
};

/* RESET_QUERY 的载荷。 */
struct panvk_video_cmd_reset_query {
   VkQueryPool pool;
   uint32_t first_query;
   uint32_t query_count;
};

/* BEGIN_QUERY / END_QUERY 的载荷。index 是 CmdBeginQueryIndexedEXT 的 index，
 * 1.0 版的 CmdBeginQuery / CmdEndQuery 记 0。 */
struct panvk_video_cmd_begin_query {
   VkQueryPool pool;
   uint32_t query;
   VkQueryControlFlags flags;
   uint32_t index;
};

struct panvk_video_cmd_end_query {
   VkQueryPool pool;
   uint32_t query;
   uint32_t index;
};

/* 视频命令缓冲。首成员必须是 struct vk_command_buffer：入口层按 ops 判断类型，
 * 运行时与 3D 一侧按 vk_command_buffer 的约定取得句柄。 */

/* 活动查询栈的深度：同一命令缓冲上同类型的查询不能同时进行
 * （VUID-vkCmdBeginQuery-queryPool-01922），正常的应用最多压一层；给 4 层是为了
 * 不因应用违反那条约束而丢记。 */
#define PANVK_VIDEO_CMD_QUERY_DEPTH 4

struct panvk_video_cmd_buffer {
   struct vk_command_buffer vk;

   /* 记录的线性链表（录制次序） */
   struct {
      struct panvk_video_cmd_record *head;
      struct panvk_video_cmd_record *tail;
      uint32_t count;
   } records;

   /* 录制时的编码范围（BEGIN_CODING 置、END_CODING 清）。只用于录制时的换算：
      DECODE 与 ENCODE 的会话与参数集对象从这里取（执行的次序由记录表达）。 */
   struct {
      bool active;
      VkVideoSessionKHR session;
      VkVideoSessionParametersKHR parameters;
   } coding;

   /* 录制时的活动查询（vkCmdBeginQuery 起、vkCmdEndQuery 止）。ENCODE 记录把它与
      pNext 上的内联查询中生效的那一个记进载荷；栈溢出的不入栈。 */
   struct {
      uint32_t count;
      struct {
         VkQueryPool pool;
         uint32_t query;
         uint32_t index;
      } entries[PANVK_VIDEO_CMD_QUERY_DEPTH];
   } active_queries;

   /* 码率状态的期望值：本命令缓冲上一次记下的码率状态（BEGIN_CODING 的副本，或
      CONTROL 的 ENCODE_RATE_CONTROL 与 RESET）。BEGIN_CODING 的码率信息与它比较，
      不一致写一行。known 为假表示这条命令缓冲还没有记下过，
      此时只记不比较。 */
   struct {
      bool known;
      struct panvk_video_cmd_rc_check value;
   } rc_expect;

   struct {
      uint32_t count[PANVK_VIDEO_CMD_REASON_COUNT];
      /* 不合格记录数（诊断用） */
      uint32_t unqualified;
   } diag;
};

VK_DEFINE_HANDLE_CASTS(panvk_video_cmd_buffer, vk.base, VkCommandBuffer,
                       VK_OBJECT_TYPE_COMMAND_BUFFER)

/* 视频的一份命令缓冲 ops：视频队列族的池在 vk_command_pool_init 之后换成它。 */
extern const struct vk_command_buffer_ops panvk_video_cmd_buffer_ops;

/* 一条命令缓冲是不是视频的一份（入口层与单测共用）。 */
static inline bool
panvk_video_cmd_is_video(VkCommandBuffer command_buffer)
{
   return vk_command_buffer_from_handle(command_buffer)->ops ==
          &panvk_video_cmd_buffer_ops;
}

/* ------------------------------------------------------------------ */
/* 入口层                                                               */
/* ------------------------------------------------------------------ */

/* 设备建了视频解码队列时在分派表的最前面装一层 panvk_video_* 入口：下一层的表在
 * 这里存一份（按设备查），`pQueueCreateInfos` 里没有视频族时什么都不做。
 * 失败回 VK_ERROR_OUT_OF_HOST_MEMORY，分派表保持原样。 */
VkResult
panvk_video_layer_install(struct vk_device *device,
                          const VkDeviceCreateInfo *pCreateInfo);

/* 拆层：恢复被换掉的入口并放掉存下的下一层表。没有装过时什么都不做。 */
void
panvk_video_layer_uninstall(struct vk_device *device);

/* ------------------------------------------------------------------ */
/* 录制（入口层对视频命令缓冲调这些）                                  */
/* ------------------------------------------------------------------ */

/* 视频命令缓冲的 Begin / End：运行时的状态机 + 记录链表。 */
VkResult
panvk_video_cmd_begin(struct panvk_video_cmd_buffer *cmd,
                      const VkCommandBufferBeginInfo *pBeginInfo);
VkResult
panvk_video_cmd_end(struct panvk_video_cmd_buffer *cmd);

void
panvk_video_cmd_barrier(struct panvk_video_cmd_buffer *cmd,
                        const VkDependencyInfo *pDependencyInfo);
void
panvk_video_cmd_set_event(struct panvk_video_cmd_buffer *cmd, VkEvent event,
                          const VkDependencyInfo *pDependencyInfo);
void
panvk_video_cmd_reset_event(struct panvk_video_cmd_buffer *cmd, VkEvent event,
                            VkPipelineStageFlags2 stage_mask);
void
panvk_video_cmd_wait_events(struct panvk_video_cmd_buffer *cmd, uint32_t count,
                            const VkEvent *events,
                            const VkDependencyInfo *pDependencyInfos);
void
panvk_video_cmd_reset_query(struct panvk_video_cmd_buffer *cmd,
                            VkQueryPool pool, uint32_t first_query,
                            uint32_t query_count);
void
panvk_video_cmd_begin_query(struct panvk_video_cmd_buffer *cmd,
                            VkQueryPool pool, uint32_t query,
                            VkQueryControlFlags flags, uint32_t index);
void
panvk_video_cmd_end_query(struct panvk_video_cmd_buffer *cmd, VkQueryPool pool,
                          uint32_t query, uint32_t index);
/* 族的时间戳位数为 0：写一行、不记录。 */
void
panvk_video_cmd_write_timestamp(struct panvk_video_cmd_buffer *cmd,
                                VkPipelineStageFlags2 stage_mask,
                                VkQueryPool pool, uint32_t query);

/* vkCmdExecuteCommands：把每个次级命令缓冲的记录按次序接到 cmd 的链表末尾（cmd 是
 * 正在录制的主命令缓冲）。记录按值复制，换算结果另拷一份，两条命令缓冲各自持有；
 * 录制之后次级的记录不变，应用可以再执行同一个次级。不是视频命令缓冲、不是次级、
 * 或不在可执行态的那一条写一行原因并跳过（录制因此不受一条不合格的次级影响）。 */
void
panvk_video_cmd_execute_commands(struct panvk_video_cmd_buffer *cmd,
                                 uint32_t count,
                                 const VkCommandBuffer *command_buffers);

/* 一条记录要的内存从命令池的分配器取；归命令缓冲，复位与销毁时放掉。失败时把
 * 命令缓冲置为 VK_ERROR_OUT_OF_HOST_MEMORY 并返回 NULL。 */
void *
panvk_video_cmd_alloc(struct panvk_video_cmd_buffer *cmd, uint32_t size);

/* 追加一条记录（载荷按 8 字节对齐，尾随数组也算在 payload_size 里）。失败时同上。 */
struct panvk_video_cmd_record *
panvk_video_cmd_record_new(struct panvk_video_cmd_buffer *cmd, uint32_t kind,
                           uint32_t payload_size);

/* 这一类原因在这条命令缓冲上是不是第一次出现（编码的记录函数共用；第一次写全文，
 * 此后只计数）。 */
bool
panvk_video_cmd_reason_once(struct panvk_video_cmd_buffer *cmd,
                            enum panvk_video_cmd_reason reason);

/* 录制时取应用给的值（解码与编码的记录共用）：图像的四个字段、一个参考槽、
 * pNext 链上的内联查询。只取字段，不保留应用的指针。 */
void
panvk_video_cmd_picture_copy(struct panvk_video_cmd_picture *dst,
                             const VkVideoPictureResourceInfoKHR *src);
void
panvk_video_cmd_slot_copy(struct panvk_video_cmd_slot *dst,
                          const VkVideoReferenceSlotInfoKHR *src);
struct panvk_video_cmd_query
panvk_video_cmd_query_from_pnext(const void *pNext);

/* ------------------------------------------------------------------ */
/* 编码的记录（panvk_video_enc_cmd.c）                                 */
/* ------------------------------------------------------------------ */

/* 编码一帧的换算：把应用的格式结构、已覆盖的会话参数集与参考信息换成编码库的外部
 * 参数集结构与一帧的字段（按格式实现），内存经 panvk_video_cmd_alloc
 * 申请、随记录释放。false 表示这一帧不合格（原因写进 why）。
 *
 * 参数在录制返回之后失效，因此换算必须在录制时做完。
 * parameters 是 BEGIN_CODING 绑定的会话参数对象（已按覆盖表改过）。 */
typedef bool (*panvk_video_enc_translate_fn)(
   struct panvk_video_cmd_buffer *cmd, VkVideoSessionKHR session,
   VkVideoSessionParametersKHR parameters, uint32_t codec,
   const VkVideoEncodeInfoKHR *pEncodeInfo,
   struct panvk_video_cmd_translated *out, char *why, size_t why_size);

/* 按编码格式装、取换算函数：codec 取 enum panvk_video_enc_codec 的取值。按格式
 * 在各自的实现里装；没有装时 ENCODE 记一条"没有换算"的不合格记录（执行一侧只写
 * 查询 ERROR）。装与取都只在建会话与录制时发生，不在提交线程上。 */
void
panvk_video_enc_cmd_set_translate(uint32_t codec,
                                  panvk_video_enc_translate_fn translate);
panvk_video_enc_translate_fn
panvk_video_enc_cmd_translate(uint32_t codec);

/* 编码一帧的 DPB 槽核对（两种格式的换算共用）：会话有 DPB 槽时必须给 setup 槽且它
 * 带图像资源（VUID-vkCmdEncodeVideoKHR-pEncodeInfo-08377、
 * VUID-VkVideoEncodeInfoKHR-pSetupReferenceSlot-08240，panvk_video_enc_rules.h 的
 * panvk_video_enc_setup_slot_check）；setup 槽与每个参考槽的 slotIndex 都要在会话的
 * [0, maxDpbSlots) 之内（panvk_video_cmd_slot_in_range）。session 是
 * BEGIN_CODING 绑定的会话；为 VK_NULL_HANDLE 时槽范围无从得知，同样不合格。
 * 不合格时把字段、取值与会话的 maxDpbSlots 写进 why 并回 false。 */
bool
panvk_video_enc_cmd_slots_check(VkVideoSessionKHR session,
                                const VkVideoEncodeInfoKHR *pEncodeInfo,
                                char *why, size_t why_size);

/* 覆盖位的纯函数：parameter_set_bits | 片头比较。parameter_set_bits
 * 由调用方给（本帧用的参数集被驱动改过的位）；片头比较对比应用的片头（H.265 另有
 * picture info 的两个标志）与硬件写的取值，不同即置 enum 里的位。
 *
 * 只读入参：不写日志、不分配内存、没有全局可写状态。硬件写的取值与依据写在
 * panvk_video_enc_cmd.c 的各函数注释里。 */
uint32_t
panvk_video_enc_cmd_override_bits_h264(uint32_t parameter_set_bits,
                                       const StdVideoEncodeH264PictureInfo *picture,
                                       const StdVideoEncodeH264SliceHeader *slice);
uint32_t
panvk_video_enc_cmd_override_bits_h265(uint32_t parameter_set_bits,
                                       const StdVideoEncodeH265PictureInfo *picture,
                                       const StdVideoEncodeH265SliceSegmentHeader *slice);

/* CONTROL 与 BEGIN_CODING 的编码部分，由 panvk_video_cmd.c 的入口在写完公共字段
 * 之后调（编码库的头只在 panvk_video_enc_*.c 里，因此这两段不在 panvk_video_cmd.c）。 */
void
panvk_video_enc_cmd_control(struct panvk_video_cmd_buffer *cmd,
                            const VkVideoCodingControlInfoKHR *pCodingControlInfo,
                            struct panvk_video_cmd_control *control);
void
panvk_video_enc_cmd_begin_coding(
   struct panvk_video_cmd_buffer *cmd,
   const VkVideoBeginCodingInfoKHR *pBeginCodingInfo,
   struct panvk_video_cmd_begin_coding *begin);

/* ------------------------------------------------------------------ */
/* 换算钩子                                                             */
/* ------------------------------------------------------------------ */

/* 会话的换算函数：把 pDecodeInfo 链上的格式参数换成执行一侧要存的块，经
 * panvk_video_cmd_alloc 申请。false 表示这一帧不合格（原因写进 why，记录仍写出但
 * 标为 unqualified）。按格式的实现由 panvk_video_cmd.c 的选择函数装进这一项。 */
typedef bool (*panvk_video_cmd_translate_fn)(
   struct panvk_video_cmd_buffer *cmd, VkVideoSessionKHR session,
   const VkVideoDecodeInfoKHR *pDecodeInfo,
   struct panvk_video_cmd_translated *out, char *why, size_t why_size);

#endif /* PANVK_VIDEO_CMD_H */
