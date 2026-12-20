/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-DEC、VID-VKV-ENC

/*
 * panvk_video_cmd.c --
 *     视频命令缓冲：分配、录制、复位、释放，以及 25 个允许命令在视频命令缓冲上的
 *     定义行为。
 *
 *     录制是线性链表 {种类, 载荷}（见 panvk_video_cmd.h）。四条视频命令中的
 *     CmdBeginVideoCodingKHR、CmdControlVideoCodingKHR、CmdEndVideoCodingKHR 与
 *     CmdDecodeVideoKHR 直接写成 panvk_ 前缀的入口，由入口层装进设备分派表；编码的
 *     CmdEncodeVideoKHR 与编码记录的其余部分在 panvk_video_enc_cmd.c（编码库的头只
 *     在 panvk_video_enc_*.c 里）。其余允许的命令由入口层转发到本文件的
 *     panvk_video_cmd_* 记录函数。
 *
 *     录制时把应用给的指针链上的值取下来：图像绑定的四个字段、事件句柄、事件数组、
 *     查询池与查询号。录制返回之后不再看应用的数组。
 *
 *     换算（decode 的格式参数换成 DXVA 结构）在录制时做完（设计判断第 2 条），经
 *     会话的换算函数按 pNext 选的格式钩子完成；没有格式结构、会话不匹配或换算
 *     不通过时记一条"不合格"的记录，执行一侧按它写查询 ERROR。
 *
 *     时间戳：视频解码队列族的 timestampValidBits 是 0，命令收到即写一行、不记录。
 *     屏障只留作按序的占位，执行时不做事。
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "util/log.h"
#include "util/macros.h"
#include "util/u_atomic.h"

#include "vk_alloc.h"
#include "vk_command_buffer.h"
#include "vk_command_pool.h"
#include "vk_device.h"
#include "vk_log.h"
#include "vk_util.h"

#include "panvk_entrypoints.h"

#include "panvk_video_cmd.h"

/* H.264 的换算钩子，实现在 panvk_video_h264.c。头文件只声明钩子的类型
 * （panvk_video_cmd_translate_fn），按格式的实现不进头：每种格式各自的实现追加
 * 一份 .c，本文件只把它们装进下面的选择函数。 */
bool
panvk_video_h264_record_translate(struct panvk_video_cmd_buffer *cmd,
                                  VkVideoSessionKHR video_session,
                                  const VkVideoDecodeInfoKHR *pDecodeInfo,
                                  struct panvk_video_cmd_translated *out,
                                  char *why, size_t why_size);

/* H.265 的换算钩子，实现在 panvk_video_h265.c。 */
bool
panvk_video_h265_record_translate(struct panvk_video_cmd_buffer *cmd,
                                  VkVideoSessionKHR video_session,
                                  const VkVideoDecodeInfoKHR *pDecodeInfo,
                                  struct panvk_video_cmd_translated *out,
                                  char *why, size_t why_size);

/* VP9 的换算钩子，实现在 panvk_video_vp9.c。 */
bool
panvk_video_vp9_record_translate(struct panvk_video_cmd_buffer *cmd,
                                 VkVideoSessionKHR video_session,
                                 const VkVideoDecodeInfoKHR *pDecodeInfo,
                                 struct panvk_video_cmd_translated *out,
                                 char *why, size_t why_size);

/* AV1 的换算钩子，实现在 panvk_video_av1.c。 */
bool
panvk_video_av1_record_translate(struct panvk_video_cmd_buffer *cmd,
                                 VkVideoSessionKHR video_session,
                                 const VkVideoDecodeInfoKHR *pDecodeInfo,
                                 struct panvk_video_cmd_translated *out,
                                 char *why, size_t why_size);

/* 这一类原因在这条命令缓冲上是不是第一次出现。第一次写全文，此后只计数
 * （背景知识：同一原因只写第一次）。 */
bool
panvk_video_cmd_reason_once(struct panvk_video_cmd_buffer *cmd,
                            enum panvk_video_cmd_reason reason)
{
   return p_atomic_inc_return(&cmd->diag.count[reason]) == 1;
}

/* ------------------------------------------------------------------ */
/* 记录链表的分配与释放                                                */
/* ------------------------------------------------------------------ */

struct panvk_video_cmd_record *
panvk_video_cmd_record_new(struct panvk_video_cmd_buffer *cmd, uint32_t kind,
                           uint32_t payload_size)
{
   if (vk_command_buffer_has_error(&cmd->vk))
      return NULL;

   /* 载荷从 8 字节对齐处开始，尾随的数组也按 8 对齐 */
   payload_size = (payload_size + 7u) & ~7u;

   struct vk_command_pool *pool = cmd->vk.pool;
   struct panvk_video_cmd_record *record = vk_zalloc2(
      &pool->base.device->alloc, &pool->alloc,
      sizeof(*record) + payload_size, 8, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);

   if (record == NULL) {
      if (panvk_video_cmd_reason_once(cmd, PANVK_VIDEO_CMD_REASON_ALLOC))
         mesa_loge("panvk: video command buffer %p: cannot record command %u: "
                   "out of host memory (%u bytes)",
                   (const void *)cmd, kind, payload_size);
      vk_command_buffer_set_error(&cmd->vk, VK_ERROR_OUT_OF_HOST_MEMORY);
      return NULL;
   }

   record->kind = kind;
   record->payload_size = payload_size;

   if (cmd->records.tail != NULL)
      cmd->records.tail->next = record;
   else
      cmd->records.head = record;
   cmd->records.tail = record;
   cmd->records.count++;

   return record;
}

static void
panvk_video_cmd_records_free(struct panvk_video_cmd_buffer *cmd)
{
   struct vk_command_pool *pool = cmd->vk.pool;
   struct panvk_video_cmd_record *record = cmd->records.head;

   while (record != NULL) {
      struct panvk_video_cmd_record *next = record->next;

      if (record->kind == PANVK_VIDEO_CMD_DECODE) {
         struct panvk_video_cmd_decode *decode =
            panvk_video_cmd_record_payload(record);

         if (decode->translated.data != NULL)
            vk_free2(&pool->base.device->alloc, &pool->alloc,
                     decode->translated.data);
      } else if (record->kind == PANVK_VIDEO_CMD_ENCODE) {
         /* 编码一帧的换算结果随记录释放（经 panvk_video_cmd_alloc 申请） */
         struct panvk_video_cmd_encode *encode =
            panvk_video_cmd_record_payload(record);

         if (encode->translated.data != NULL)
            vk_free2(&pool->base.device->alloc, &pool->alloc,
                     encode->translated.data);
      }

      vk_free2(&pool->base.device->alloc, &pool->alloc, record);
      record = next;
   }

   cmd->records.head = NULL;
   cmd->records.tail = NULL;
   cmd->records.count = 0;
}

void *
panvk_video_cmd_alloc(struct panvk_video_cmd_buffer *cmd, uint32_t size)
{
   struct vk_command_pool *pool = cmd->vk.pool;
   void *ptr = vk_alloc2(&pool->base.device->alloc, &pool->alloc, size, 8,
                         VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);

   if (ptr == NULL) {
      if (panvk_video_cmd_reason_once(cmd, PANVK_VIDEO_CMD_REASON_ALLOC))
         mesa_loge("panvk: video command buffer %p: cannot allocate %u bytes: "
                   "out of host memory",
                   (const void *)cmd, size);
      vk_command_buffer_set_error(&cmd->vk, VK_ERROR_OUT_OF_HOST_MEMORY);
   }

   return ptr;
}

/* ------------------------------------------------------------------ */
/* 命令缓冲的 ops                                                      */
/* ------------------------------------------------------------------ */

static VkResult
panvk_video_cmd_buffer_create(struct vk_command_pool *pool,
                              VkCommandBufferLevel level,
                              struct vk_command_buffer **out_cmd_buffer)
{
   struct panvk_video_cmd_buffer *cmd = vk_zalloc2(
      &pool->base.device->alloc, &pool->alloc, sizeof(*cmd), 8,
      VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);

   if (cmd == NULL)
      return vk_error(pool, VK_ERROR_OUT_OF_HOST_MEMORY);

   VkResult result = vk_command_buffer_init(
      pool, &cmd->vk, &panvk_video_cmd_buffer_ops, level);

   if (result != VK_SUCCESS) {
      vk_free2(&pool->base.device->alloc, &pool->alloc, cmd);
      return result;
   }

   *out_cmd_buffer = &cmd->vk;
   return VK_SUCCESS;
}

static void
panvk_video_cmd_buffer_reset(struct vk_command_buffer *vk_cmd_buffer,
                             VkCommandBufferResetFlags flags)
{
   struct panvk_video_cmd_buffer *cmd =
      (struct panvk_video_cmd_buffer *)vk_cmd_buffer;

   panvk_video_cmd_records_free(cmd);
   cmd->coding.active = false;
   cmd->coding.session = VK_NULL_HANDLE;
   cmd->coding.parameters = VK_NULL_HANDLE;
   cmd->active_queries.count = 0;
   cmd->rc_expect.known = false;
   memset(&cmd->rc_expect.value, 0, sizeof(cmd->rc_expect.value));

   /* 运行时的状态、错误位、标签与 render pass 状态 */
   vk_command_buffer_reset(vk_cmd_buffer);
}

static void
panvk_video_cmd_buffer_destroy(struct vk_command_buffer *vk_cmd_buffer)
{
   struct panvk_video_cmd_buffer *cmd =
      (struct panvk_video_cmd_buffer *)vk_cmd_buffer;
   struct vk_command_pool *pool = vk_cmd_buffer->pool;

   panvk_video_cmd_records_free(cmd);
   vk_command_buffer_finish(vk_cmd_buffer);
   vk_free2(&pool->base.device->alloc, &pool->alloc, cmd);
}

const struct vk_command_buffer_ops panvk_video_cmd_buffer_ops = {
   .create = panvk_video_cmd_buffer_create,
   .reset = panvk_video_cmd_buffer_reset,
   .destroy = panvk_video_cmd_buffer_destroy,
};

/* ------------------------------------------------------------------ */
/* Begin / End                                                         */
/* ------------------------------------------------------------------ */

VkResult
panvk_video_cmd_begin(struct panvk_video_cmd_buffer *cmd,
                      const VkCommandBufferBeginInfo *pBeginInfo)
{
   vk_command_buffer_begin(&cmd->vk, pBeginInfo);
   return VK_SUCCESS;
}

VkResult
panvk_video_cmd_end(struct panvk_video_cmd_buffer *cmd)
{
   return vk_command_buffer_end(&cmd->vk);
}

/* ------------------------------------------------------------------ */
/* 录制时取应用给的值                                                  */
/* ------------------------------------------------------------------ */

void
panvk_video_cmd_picture_copy(struct panvk_video_cmd_picture *dst,
                             const VkVideoPictureResourceInfoKHR *src)
{
   /* 只取字段：pNext 链上的指针在录制返回之后不再有效 */
   dst->coded_offset = src->codedOffset;
   dst->coded_extent = src->codedExtent;
   dst->base_array_layer = src->baseArrayLayer;
   dst->image_view = src->imageViewBinding;
}

void
panvk_video_cmd_slot_copy(struct panvk_video_cmd_slot *dst,
                          const VkVideoReferenceSlotInfoKHR *src)
{
   dst->slot_index = src->slotIndex;
   dst->has_picture = src->pPictureResource != NULL;

   if (dst->has_picture)
      panvk_video_cmd_picture_copy(&dst->picture, src->pPictureResource);
}

struct panvk_video_cmd_query
panvk_video_cmd_query_from_pnext(const void *pNext)
{
   struct panvk_video_cmd_query query = { .present = false };
   const VkVideoInlineQueryInfoKHR *info =
      vk_find_struct_const(pNext, VIDEO_INLINE_QUERY_INFO_KHR);

   if (info != NULL && info->queryPool != VK_NULL_HANDLE) {
      query.present = true;
      query.pool = info->queryPool;
      query.first = info->firstQuery;
      query.count = info->queryCount;
   }

   return query;
}

/* 换算函数的选择。按 pDecodeInfo 的 pNext 链上的格式结构选：每种格式的
 * picture info 结构类型唯一，规范也要求它与会话的编码操作一致（不一致的帧在换算
 * 里按会话核一次）。这里不看会话句柄：单测的用例用假句柄录制（核对记录载荷与
 * "没有换算"的两类原因），解引用它会在单测里崩。没有格式结构时回 NULL，这两类
 * 原因的行为相同。 */
static panvk_video_cmd_translate_fn
panvk_video_cmd_translate_lookup(const VkVideoDecodeInfoKHR *pDecodeInfo)
{
   if (vk_find_struct_const(pDecodeInfo->pNext,
                            VIDEO_DECODE_H264_PICTURE_INFO_KHR) != NULL)
      return panvk_video_h264_record_translate;
   if (vk_find_struct_const(pDecodeInfo->pNext,
                            VIDEO_DECODE_H265_PICTURE_INFO_KHR) != NULL)
      return panvk_video_h265_record_translate;
   if (vk_find_struct_const(pDecodeInfo->pNext,
                            VIDEO_DECODE_VP9_PICTURE_INFO_KHR) != NULL)
      return panvk_video_vp9_record_translate;
   if (vk_find_struct_const(pDecodeInfo->pNext,
                            VIDEO_DECODE_AV1_PICTURE_INFO_KHR) != NULL)
      return panvk_video_av1_record_translate;

   return NULL;
}

/* ------------------------------------------------------------------ */
/* 四条视频命令的入口                                                  */
/* ------------------------------------------------------------------ */

/* 视频命令的入口只对视频命令缓冲有意义：规范要求录制这些命令的命令缓冲来自视频
 * 族的池。不是视频的一份时（应用违反规则）不按视频结构取字段，写一行、不记录；
 * 同一原因在进程里只写第一次。 */
static void
panvk_video_cmd_wrong_buffer_type(VkCommandBuffer command_buffer)
{
   static uint32_t count;

   if (p_atomic_inc_return(&count) != 1)
      return;

   mesa_loge("panvk: video command buffer entry called with a command buffer "
             "that is not a video command buffer (%p): the command is ignored",
             (const void *)command_buffer);
}


VKAPI_ATTR void VKAPI_CALL
panvk_video_CmdBeginVideoCodingKHR(
   VkCommandBuffer commandBuffer,
   const VkVideoBeginCodingInfoKHR *pBeginCodingInfo)
{
   if (!panvk_video_cmd_is_video(commandBuffer)) {
      panvk_video_cmd_wrong_buffer_type(commandBuffer);
      return;
   }

   struct panvk_video_cmd_buffer *cmd =
      panvk_video_cmd_buffer_from_handle(commandBuffer);

   const uint32_t slot_count = pBeginCodingInfo->referenceSlotCount;
   const uint32_t payload_size =
      sizeof(struct panvk_video_cmd_begin_coding) +
      slot_count * sizeof(struct panvk_video_cmd_slot);

   struct panvk_video_cmd_record *record =
      panvk_video_cmd_record_new(cmd, PANVK_VIDEO_CMD_BEGIN_CODING,
                                 payload_size);
   if (record == NULL)
      return;

   struct panvk_video_cmd_begin_coding *begin =
      panvk_video_cmd_record_payload(record);

   begin->session = pBeginCodingInfo->videoSession;
   begin->parameters = pBeginCodingInfo->videoSessionParameters;
   begin->flags = pBeginCodingInfo->flags;
   begin->query = panvk_video_cmd_query_from_pnext(pBeginCodingInfo->pNext);
   begin->slot_count = slot_count;

   for (uint32_t i = 0; i < slot_count; i++)
      panvk_video_cmd_slot_copy(&begin->slots[i],
                                &pBeginCodingInfo->pReferenceSlots[i]);

   /* 编码会话在 pNext 上的码率信息：只取下来核对，不改状态 */
   panvk_video_enc_cmd_begin_coding(cmd, pBeginCodingInfo, begin);

   /* 录制时的编码范围：DECODE 与 ENCODE 从这里取会话与参数集对象（执行一侧按记录
    * 次序） */
   cmd->coding.active = true;
   cmd->coding.session = pBeginCodingInfo->videoSession;
   cmd->coding.parameters = pBeginCodingInfo->videoSessionParameters;
}

VKAPI_ATTR void VKAPI_CALL
panvk_video_CmdControlVideoCodingKHR(
   VkCommandBuffer commandBuffer,
   const VkVideoCodingControlInfoKHR *pCodingControlInfo)
{
   if (!panvk_video_cmd_is_video(commandBuffer)) {
      panvk_video_cmd_wrong_buffer_type(commandBuffer);
      return;
   }

   struct panvk_video_cmd_buffer *cmd =
      panvk_video_cmd_buffer_from_handle(commandBuffer);

   struct panvk_video_cmd_record *record = panvk_video_cmd_record_new(
      cmd, PANVK_VIDEO_CMD_CONTROL, sizeof(struct panvk_video_cmd_control));
   if (record == NULL)
      return;

   struct panvk_video_cmd_control *control =
      panvk_video_cmd_record_payload(record);

   control->flags = pCodingControlInfo->flags;
   control->query = panvk_video_cmd_query_from_pnext(pCodingControlInfo->pNext);

   /* 编码的两位：码率控制与质量级别。码率状态与录制时的换算
    * 结论在 panvk_video_enc_cmd.c 里取（编码库的头只在那边）。 */
   panvk_video_enc_cmd_control(cmd, pCodingControlInfo, control);

   /* 认识的三位之外再有的位写一行、记录照写。解码会话只认 RESET，编码会话认另两位；
    * 某一位对哪个会话有效由执行一侧按会话的编码操作判。 */
   if ((pCodingControlInfo->flags &
        ~(VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR |
          VK_VIDEO_CODING_CONTROL_ENCODE_RATE_CONTROL_BIT_KHR |
          VK_VIDEO_CODING_CONTROL_ENCODE_QUALITY_LEVEL_BIT_KHR)) != 0) {
      if (panvk_video_cmd_reason_once(cmd,
                                      PANVK_VIDEO_CMD_REASON_CONTROL_FLAGS))
         mesa_logw("panvk: video command buffer %p: coding control flags 0x%08x "
                   "carry bits other than RESET, ENCODE_RATE_CONTROL and "
                   "ENCODE_QUALITY_LEVEL; those bits have no effect",
                   (const void *)cmd, (unsigned)pCodingControlInfo->flags);
   }
}

VKAPI_ATTR void VKAPI_CALL
panvk_video_CmdEndVideoCodingKHR(
   VkCommandBuffer commandBuffer,
   const VkVideoEndCodingInfoKHR *pEndCodingInfo)
{
   if (!panvk_video_cmd_is_video(commandBuffer)) {
      panvk_video_cmd_wrong_buffer_type(commandBuffer);
      return;
   }

   struct panvk_video_cmd_buffer *cmd =
      panvk_video_cmd_buffer_from_handle(commandBuffer);

   struct panvk_video_cmd_record *record = panvk_video_cmd_record_new(
      cmd, PANVK_VIDEO_CMD_END_CODING, sizeof(struct panvk_video_cmd_end_coding));
   if (record == NULL)
      return;

   struct panvk_video_cmd_end_coding *end =
      panvk_video_cmd_record_payload(record);

   end->flags = pEndCodingInfo->flags;
   end->query = panvk_video_cmd_query_from_pnext(pEndCodingInfo->pNext);

   cmd->coding.active = false;
   cmd->coding.session = VK_NULL_HANDLE;
   cmd->coding.parameters = VK_NULL_HANDLE;
}

VKAPI_ATTR void VKAPI_CALL
panvk_video_CmdDecodeVideoKHR(VkCommandBuffer commandBuffer,
                              const VkVideoDecodeInfoKHR *pDecodeInfo)
{
   if (!panvk_video_cmd_is_video(commandBuffer)) {
      panvk_video_cmd_wrong_buffer_type(commandBuffer);
      return;
   }

   struct panvk_video_cmd_buffer *cmd =
      panvk_video_cmd_buffer_from_handle(commandBuffer);

   const uint32_t ref_count = pDecodeInfo->referenceSlotCount;
   const uint32_t payload_size =
      sizeof(struct panvk_video_cmd_decode) +
      ref_count * sizeof(struct panvk_video_cmd_slot);

   struct panvk_video_cmd_record *record = panvk_video_cmd_record_new(
      cmd, PANVK_VIDEO_CMD_DECODE, payload_size);
   if (record == NULL)
      return;

   /* 先清零：尾随的参考槽与 translated 都按零起（zalloc 已经清零整个载荷） */
   struct panvk_video_cmd_decode *decode =
      panvk_video_cmd_record_payload(record);

   decode->flags = pDecodeInfo->flags;
   decode->src_buffer = pDecodeInfo->srcBuffer;
   decode->src_offset = pDecodeInfo->srcBufferOffset;
   decode->src_range = pDecodeInfo->srcBufferRange;
   panvk_video_cmd_picture_copy(&decode->dst, &pDecodeInfo->dstPictureResource);

   if (pDecodeInfo->pSetupReferenceSlot != NULL) {
      decode->has_setup = true;
      panvk_video_cmd_slot_copy(&decode->setup,
                                pDecodeInfo->pSetupReferenceSlot);
   }

   decode->query = panvk_video_cmd_query_from_pnext(pDecodeInfo->pNext);
   decode->ref_count = ref_count;

   /* 一条 vkCmdDecodeVideoKHR 只发出一个视频解码操作，内联查询因此只有一个（规范
    * 的说明：queryCount 与命令发出的操作数一致）。应用给的个数不是 1 时按 1 记：
    * 0 个即没有查询；大于 1 时只写第一个，写一行原因。 */
   if (decode->query.present) {
      if (decode->query.count == 0) {
         decode->query.present = false;
      } else {
         static uint32_t count_mismatch;

         if (decode->query.count != 1 &&
             p_atomic_inc_return(&count_mismatch) == 1)
            mesa_logw("panvk: video command buffer %p: the inline query of "
                      "vkCmdDecodeVideoKHR asks %u queries for one decode "
                      "operation; only query %u is written",
                      (const void *)cmd, decode->query.count,
                      decode->query.first);
         decode->query.count = 1;
      }
   }

   for (uint32_t i = 0; i < ref_count; i++)
      panvk_video_cmd_slot_copy(&decode->refs[i],
                                &pDecodeInfo->pReferenceSlots[i]);

   /* 换算在录制时做完：pNext 链上的指针在这里还都有效。没有
    * 换算函数时记一条"不合格"的记录。
    *
    * 两类原因各用一个计数位：先出现"没有编码范围"时，后面"没有换算"的第一次仍要
    * 写全文（背景知识：不同原因各写第一次）。 */
   panvk_video_cmd_translate_fn translate = NULL;
   enum panvk_video_cmd_reason reason = PANVK_VIDEO_CMD_REASON_NO_TRANSLATE;

   if (!cmd->coding.active) {
      decode->unqualified = true;
      reason = PANVK_VIDEO_CMD_REASON_NO_CODING_SCOPE;
      snprintf(decode->why, sizeof(decode->why),
               "decode outside a video coding scope");
   } else {
      translate = panvk_video_cmd_translate_lookup(pDecodeInfo);
      if (translate == NULL) {
         decode->unqualified = true;
         snprintf(decode->why, sizeof(decode->why),
                  "no decoder translate for this session's codec operation");
      } else if (!translate(cmd, cmd->coding.session, pDecodeInfo,
                            &decode->translated, decode->why,
                            sizeof(decode->why))) {
         decode->unqualified = true;
      }
   }

   if (decode->unqualified) {
      cmd->diag.unqualified++;
      if (panvk_video_cmd_reason_once(cmd, reason))
         mesa_logw("panvk: video command buffer %p: decode %u is recorded as "
                   "unqualified: %s",
                   (const void *)cmd, cmd->records.count - 1, decode->why);
   }
}

/* ------------------------------------------------------------------ */
/* 其余允许的命令                                                      */
/* ------------------------------------------------------------------ */

void
panvk_video_cmd_barrier(struct panvk_video_cmd_buffer *cmd,
                        const VkDependencyInfo *pDependencyInfo)
{
   struct panvk_video_cmd_record *record = panvk_video_cmd_record_new(
      cmd, PANVK_VIDEO_CMD_BARRIER, sizeof(struct panvk_video_cmd_barrier));
   if (record == NULL)
      return;

   /* 视频图像恒为线性、布局转换没有动作；命令由一个线程按序执行，依赖天然满足。
    * 记录只留作按序的占位，执行时不做事。 */
   struct panvk_video_cmd_barrier *barrier =
      panvk_video_cmd_record_payload(record);

   barrier->dependency_flags = pDependencyInfo->dependencyFlags;
   barrier->memory_count = pDependencyInfo->memoryBarrierCount;
   barrier->buffer_count = pDependencyInfo->bufferMemoryBarrierCount;
   barrier->image_count = pDependencyInfo->imageMemoryBarrierCount;
}

void
panvk_video_cmd_set_event(struct panvk_video_cmd_buffer *cmd, VkEvent event,
                          const VkDependencyInfo *pDependencyInfo)
{
   /* 依赖信息与屏障同理：工作线程按序执行，事件在 CPU 上写，记录只要事件句柄
    * （执行见 panvk_video_decode.c）。 */
   (void)pDependencyInfo;

   struct panvk_video_cmd_record *record = panvk_video_cmd_record_new(
      cmd, PANVK_VIDEO_CMD_SET_EVENT, sizeof(struct panvk_video_cmd_set_event));
   if (record == NULL)
      return;

   ((struct panvk_video_cmd_set_event *)panvk_video_cmd_record_payload(record))
      ->event = event;
}

void
panvk_video_cmd_reset_event(struct panvk_video_cmd_buffer *cmd, VkEvent event,
                            VkPipelineStageFlags2 stage_mask)
{
   struct panvk_video_cmd_record *record = panvk_video_cmd_record_new(
      cmd, PANVK_VIDEO_CMD_RESET_EVENT,
      sizeof(struct panvk_video_cmd_reset_event));
   if (record == NULL)
      return;

   struct panvk_video_cmd_reset_event *reset_event =
      panvk_video_cmd_record_payload(record);

   reset_event->event = event;
   reset_event->stage_mask = stage_mask;
}

void
panvk_video_cmd_wait_events(struct panvk_video_cmd_buffer *cmd, uint32_t count,
                            const VkEvent *events,
                            const VkDependencyInfo *pDependencyInfos)
{
   (void)pDependencyInfos;

   const uint32_t payload_size =
      sizeof(struct panvk_video_cmd_wait_events) +
      count * sizeof(VkEvent);

   struct panvk_video_cmd_record *record = panvk_video_cmd_record_new(
      cmd, PANVK_VIDEO_CMD_WAIT_EVENTS, payload_size);
   if (record == NULL)
      return;

   struct panvk_video_cmd_wait_events *wait =
      panvk_video_cmd_record_payload(record);

   wait->event_count = count;

   /* 拷事件数组：录制返回之后应用给的数组不再有效 */
   if (count != 0)
      typed_memcpy(wait->events, events, count);
}

void
panvk_video_cmd_reset_query(struct panvk_video_cmd_buffer *cmd,
                            VkQueryPool pool, uint32_t first_query,
                            uint32_t query_count)
{
   struct panvk_video_cmd_record *record = panvk_video_cmd_record_new(
      cmd, PANVK_VIDEO_CMD_RESET_QUERY,
      sizeof(struct panvk_video_cmd_reset_query));
   if (record == NULL)
      return;

   struct panvk_video_cmd_reset_query *reset_query =
      panvk_video_cmd_record_payload(record);

   reset_query->pool = pool;
   reset_query->first_query = first_query;
   reset_query->query_count = query_count;
}

void
panvk_video_cmd_begin_query(struct panvk_video_cmd_buffer *cmd,
                            VkQueryPool pool, uint32_t query,
                            VkQueryControlFlags flags, uint32_t index)
{
   struct panvk_video_cmd_record *record = panvk_video_cmd_record_new(
      cmd, PANVK_VIDEO_CMD_BEGIN_QUERY,
      sizeof(struct panvk_video_cmd_begin_query));
   if (record == NULL)
      return;

   struct panvk_video_cmd_begin_query *begin_query =
      panvk_video_cmd_record_payload(record);

   begin_query->pool = pool;
   begin_query->query = query;
   begin_query->flags = flags;
   begin_query->index = index;

   /* 记下活动查询：编码的 ENCODE 记录把"活动查询或内联查询"中生效的那一个记进
    * 载荷。同一命令缓冲上同类型的查询不能同时进行，正常的应用最多压一层；栈溢出的
    * 不入栈（记录本身照写）。 */
   if (cmd->active_queries.count < PANVK_VIDEO_CMD_QUERY_DEPTH) {
      cmd->active_queries.entries[cmd->active_queries.count].pool = pool;
      cmd->active_queries.entries[cmd->active_queries.count].query = query;
      cmd->active_queries.entries[cmd->active_queries.count].index = index;
      cmd->active_queries.count++;
   }
}

void
panvk_video_cmd_end_query(struct panvk_video_cmd_buffer *cmd, VkQueryPool pool,
                          uint32_t query, uint32_t index)
{
   struct panvk_video_cmd_record *record = panvk_video_cmd_record_new(
      cmd, PANVK_VIDEO_CMD_END_QUERY,
      sizeof(struct panvk_video_cmd_end_query));
   if (record == NULL)
      return;

   struct panvk_video_cmd_end_query *end_query =
      panvk_video_cmd_record_payload(record);

   end_query->pool = pool;
   end_query->query = query;
   end_query->index = index;

   /* 从栈顶往下找同一个查询并移除：不配对的 END_QUERY 什么都不做（执行一侧写一行
    * 原因，录制这里不判）。 */
   for (uint32_t i = cmd->active_queries.count; i > 0; i--) {
      if (cmd->active_queries.entries[i - 1].pool == pool &&
          cmd->active_queries.entries[i - 1].query == query &&
          cmd->active_queries.entries[i - 1].index == index) {
         for (uint32_t j = i; j < cmd->active_queries.count; j++)
            cmd->active_queries.entries[j - 1] = cmd->active_queries.entries[j];
         cmd->active_queries.count--;
         break;
      }
   }
}

void
panvk_video_cmd_write_timestamp(struct panvk_video_cmd_buffer *cmd,
                                VkPipelineStageFlags2 stage_mask,
                                VkQueryPool pool, uint32_t query)
{
   /* 族的时间戳位数是 0：收到即写一行、不记录 */
   cmd->diag.count[PANVK_VIDEO_CMD_REASON_TIMESTAMP]++;
   mesa_logw("panvk: video command buffer %p: vkCmdWriteTimestamp2(stage 0x%016" PRIx64 ", "
             "pool %p, query %u) writes nothing: the video decode queue family "
             "reports 0 timestampValidBits",
             (const void *)cmd, (uint64_t)stage_mask, (const void *)pool, query);
}

/* ------------------------------------------------------------------ */
/* vkCmdExecuteCommands                                               */
/* ------------------------------------------------------------------ */

/* 记录的载荷里带换算块的两种：块随记录走（records_free 按 pool->alloc 放掉），复制
 * 记录时要另拷一份，否则两条命令缓冲共用一个指针、后释放的一条会二次释放。 */
static struct panvk_video_cmd_translated *
panvk_video_cmd_translated_of(struct panvk_video_cmd_record *record)
{
   if (record->kind == PANVK_VIDEO_CMD_DECODE)
      return &((struct panvk_video_cmd_decode *)
                  panvk_video_cmd_record_payload(record))
                 ->translated;
   if (record->kind == PANVK_VIDEO_CMD_ENCODE)
      return &((struct panvk_video_cmd_encode *)
                  panvk_video_cmd_record_payload(record))
                 ->translated;
   return NULL;
}

void
panvk_video_cmd_execute_commands(struct panvk_video_cmd_buffer *cmd,
                                 uint32_t count,
                                 const VkCommandBuffer *command_buffers)
{
   if (count == 0 || command_buffers == NULL)
      return;

   for (uint32_t i = 0; i < count; i++) {
      const VkCommandBuffer handle = command_buffers[i];

      /* 次级必须是视频的一份、次级级、已结束录制：三者之一不成立时这一条跳过，
       * 同一原因只写第一次全文（与录制一侧其它拒绝同一写法）。 */
      if (handle == VK_NULL_HANDLE || !panvk_video_cmd_is_video(handle)) {
         if (panvk_video_cmd_reason_once(
                cmd, PANVK_VIDEO_CMD_REASON_EXECUTE_BUFFER))
            mesa_logw("panvk: video command buffer %p: vkCmdExecuteCommands "
                      "skipped command buffer %p: it is not a video command "
                      "buffer", (const void *)cmd, (const void *)handle);
         continue;
      }

      struct panvk_video_cmd_buffer *secondary =
         panvk_video_cmd_buffer_from_handle(handle);

      if (secondary->vk.level != VK_COMMAND_BUFFER_LEVEL_SECONDARY) {
         if (panvk_video_cmd_reason_once(
                cmd, PANVK_VIDEO_CMD_REASON_EXECUTE_BUFFER))
            mesa_logw("panvk: video command buffer %p: vkCmdExecuteCommands "
                      "skipped command buffer %p: level is %d, want SECONDARY",
                      (const void *)cmd, (const void *)handle,
                      (int)secondary->vk.level);
         continue;
      }

      if (secondary->vk.state != MESA_VK_COMMAND_BUFFER_STATE_EXECUTABLE) {
         if (panvk_video_cmd_reason_once(
                cmd, PANVK_VIDEO_CMD_REASON_EXECUTE_BUFFER))
            mesa_logw("panvk: video command buffer %p: vkCmdExecuteCommands "
                      "skipped command buffer %p: state is %d, want EXECUTABLE",
                      (const void *)cmd, (const void *)handle,
                      (int)secondary->vk.state);
         continue;
      }

      /* 按录制次序整条接到主命令缓冲的末尾：执行的次序就是链表次序，因此二级的
       * 命令在原位展开，与它们录在主的同一位置等价。 */
      for (struct panvk_video_cmd_record *record = secondary->records.head;
           record != NULL; record = record->next) {
         struct panvk_video_cmd_record *copy = panvk_video_cmd_record_new(
            cmd, record->kind, record->payload_size);

         if (copy == NULL)
            break;

         memcpy(panvk_video_cmd_record_payload(copy),
                panvk_video_cmd_record_payload(record), record->payload_size);

         struct panvk_video_cmd_translated *dst_translated =
            panvk_video_cmd_translated_of(copy);
         const struct panvk_video_cmd_translated *src_translated =
            panvk_video_cmd_translated_of(record);

         if (dst_translated != NULL) {
            /* 先照值的指针清掉，分配失败或没有块时留下的就是 NULL */
            void *const data = src_translated->data;
            const uint32_t size = src_translated->size;

            dst_translated->data = NULL;
            dst_translated->size = size;

            if (data != NULL && size != 0) {
               void *copy_data = panvk_video_cmd_alloc(cmd, size);

               if (copy_data == NULL) {
                  /* 分配失败已在主命令缓冲上置了错误位，剩下的记录不再接 */
                  break;
               }
               memcpy(copy_data, data, size);
               dst_translated->data = copy_data;
            }
         }
      }

      /* 诊断计数按命令缓冲汇到主的一份：二级里写过的一行原因在主上不再写，计数
       * 仍然不漏。 */
      for (uint32_t r = 0; r < PANVK_VIDEO_CMD_REASON_COUNT; r++)
         cmd->diag.count[r] += secondary->diag.count[r];
      cmd->diag.unqualified += secondary->diag.unqualified;
   }
}

