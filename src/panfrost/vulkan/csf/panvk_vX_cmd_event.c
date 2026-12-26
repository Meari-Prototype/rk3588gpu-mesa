/*
 * Copyright © 2024 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#include "panvk_cmd_buffer.h"
#include "panvk_cmd_query_ts.h"
#include "panvk_entrypoints.h"
#include "panvk_event.h"
#include "panvk_instr.h"
#include "panvk_meta.h"

#include "util/bitscan.h"

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdResetEvent2)(VkCommandBuffer commandBuffer, VkEvent _event,
                               VkPipelineStageFlags2 stageMask)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   VK_FROM_HANDLE(panvk_event, event, _event);

   /* rk3588gpu-win：复位的第一同步范围是 stageMask 里此前的全部命令，横跨所有
    * 子队列，其中包括别的子队列上挂在本事件上的 WaitEvents。事件是每个子队列一个
    * 槽、各清各的；只等本子队列的计分板时，跑在前面的子队列会在别的子队列走到
    * 它们的等待之前就把自己的槽清掉，那些等待就永远等不到。实例：UE 的拆分屏障
    * 在一个命令缓冲里 WaitEvents2(src=VERTEX_INPUT, dst=FS|CS) 后紧跟
    * ResetEvent(ALL_COMMANDS)，VT 等过自己的槽立刻清零，FRAG 还在做上一个渲染
    * 通道，走到等待时槽已是 0，FRAG 与 COMPUTE 停在 SYNC_WAIT32，5 s 后作业超时、
    * 设备丢失。
    *
    * 所以先发一道"stageMask 涉及的子队列 → 全部子队列"的屏障，再各清各的槽：
    *  - 源侧按事件等待的口径取（add_cs_deps 的 is_event_wait）：不做"FRAG 已隐含
    *    等 VT"一类裁剪（那是片元作业的次序，不管 VT 流上的 SYNC_WAIT32），也不按
    *    本命令缓冲的活跃流收窄；
    *  - 不把空着的 VT/FRAG 当成休眠（keep_all_streams）：要等的 WaitEvents 落在
    *    更早的命令缓冲时，空流上的进度号加法排在那条流之前的工作之后，照样能等到。
    *    原先的复位本来就在三条流上都发指令，不多出流。
    * 槽仍只由所属子队列在自己的流上写，置位与复位在每个槽上都按流的次序发生。 */
   const VkMemoryBarrier2 barrier = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
      .srcStageMask = stageMask,
      .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
   };
   const VkDependencyInfo info = {
      .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
      .memoryBarrierCount = 1,
      .pMemoryBarriers = &barrier,
   };
   struct panvk_cs_deps deps = {0};

   panvk_per_arch(add_cs_deps)(cmdbuf, PANVK_BARRIER_STAGE_FIRST, &info, &deps,
                               false, true);
   deps.keep_all_streams = true;
   panvk_per_arch(emit_barrier)(cmdbuf, deps);

   const uint64_t syncobjs = panvk_priv_mem_dev_addr(event->syncobjs);

   /* 事件命令是跨子队列同步原语，每个子队列只在自己的流上写、等自己的槽；发射前
    * 先冲刷本子队列此前暂存的屏障等待与缓存刷新，保证事件命令与同一子队列流上
    * 先录的工作顺序一致。绝不把 A 子队列的槽写到 B 子队列的流上。本子队列此前的
    * 工作上面的屏障已等过（cs_wait_slots），复位不再等计分板。 */
   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      panvk_per_arch(cmd_flush_pending_sync)(cmdbuf, i);
      struct cs_builder *b = panvk_get_cs_builder(cmdbuf, i);

      panvk_emit_event_reset(b, syncobjs, i, 0);
   }
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdSetEvent2)(VkCommandBuffer commandBuffer, VkEvent _event,
                             const VkDependencyInfo *pDependencyInfo)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   VK_FROM_HANDLE(panvk_event, event, _event);
   struct panvk_cs_deps deps = {0};

   panvk_per_arch(add_cs_deps)(cmdbuf, PANVK_BARRIER_STAGE_FIRST,
                               pDependencyInfo, &deps, true, false);

   /* vkCmdSetEvents() is not allowed to be called mid-render-pass */
   assert(!deps.needs_fb_barrier);

   const uint64_t syncobjs = panvk_priv_mem_dev_addr(event->syncobjs);

   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      panvk_per_arch(cmd_flush_pending_sync)(cmdbuf, i);
      struct cs_builder *b = panvk_get_cs_builder(cmdbuf, i);

      panvk_emit_event_set(b, syncobjs, i, deps.src[i].wait_sb_mask,
                           deps.src[i].cache_flush);
   }
}

static void
cmd_wait_event(struct panvk_cmd_buffer *cmdbuf, struct panvk_event *event,
               const VkDependencyInfo *info, struct panvk_cs_deps *trans_deps,
               bool *needs_trans_barrier)
{
   struct panvk_cs_deps deps = {0};

   /* WaitEvents 的源阶段描述的是事件置位方的子队列，不是本命令缓冲里已有的
    * 工作：不能按本命令缓冲的活跃流收窄，否则跨 submit 的等待会被悄悄丢掉。 */
   panvk_per_arch(add_cs_deps)(cmdbuf, PANVK_BARRIER_STAGE_FIRST, info, &deps,
                               false, true);

   const uint64_t syncobjs = panvk_priv_mem_dev_addr(event->syncobjs);

   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      const uint32_t wait_mask = deps.dst[i].wait_subqueue_mask;

      if (!wait_mask)
         continue;

      /* 等待只放在目标子队列自己的流上，且先冲刷该流此前暂存的屏障等待与缓存
       * 刷新，保持与本路录制顺序一致。 */
      panvk_per_arch(cmd_flush_pending_sync)(cmdbuf, i);
      struct cs_builder *b = panvk_get_cs_builder(cmdbuf, i);

      panvk_emit_event_wait(b, syncobjs, wait_mask);
   }

   if (deps.needs_layout_transitions) {
      for (uint32_t i = 0; i < info->imageMemoryBarrierCount; i++) {
         const VkImageMemoryBarrier2 *barrier = &info->pImageMemoryBarriers[i];

         panvk_per_arch(cmd_transition_image_layout)(
            panvk_cmd_buffer_to_handle(cmdbuf), barrier);
      }

      panvk_per_arch(add_cs_deps)(
         cmdbuf, PANVK_BARRIER_STAGE_AFTER_LAYOUT_TRANSITION,
         info, trans_deps, false, true);
      *needs_trans_barrier = true;
   }
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdWaitEvents2)(VkCommandBuffer commandBuffer,
                               uint32_t eventCount, const VkEvent *pEvents,
                               const VkDependencyInfo *pDependencyInfos)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);

   struct panvk_cs_deps trans_deps = {0};
   bool needs_trans_barrier = false;

   for (uint32_t i = 0; i < eventCount; i++) {
      VK_FROM_HANDLE(panvk_event, event, pEvents[i]);
      const VkDependencyInfo *info = &pDependencyInfos[i];

      cmd_wait_event(cmdbuf, event, info, &trans_deps, &needs_trans_barrier);
   }

   if (needs_trans_barrier) {
      assert(!trans_deps.needs_fb_barrier);

      panvk_per_arch(emit_barrier)(cmdbuf, trans_deps);
   }
}
