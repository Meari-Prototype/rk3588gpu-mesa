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

   /* Wrap stageMask with a VkDependencyInfo object so we can re-use
    * add_cs_deps(). */
   const VkMemoryBarrier2 barrier = {
      .srcStageMask = stageMask,
   };
   const VkDependencyInfo info = {
      .memoryBarrierCount = 1,
      .pMemoryBarriers = &barrier,
   };
   struct panvk_cs_deps deps = {0};

   panvk_per_arch(add_cs_deps)(cmdbuf, PANVK_BARRIER_STAGE_FIRST, &info, &deps,
                               false, false);

   const uint64_t syncobjs = panvk_priv_mem_dev_addr(event->syncobjs);

   /* rk3588gpu-win：事件命令是跨子队列同步原语，每个子队列只在自己的流上写、
    * 等自己的槽；发射前先冲刷本子队列此前暂存的屏障等待与缓存刷新，保证事件
    * 命令与同一子队列流上先录的工作顺序一致。绝不把 A 子队列的槽写到 B 子队列
    * 的流上。 */
   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      panvk_per_arch(cmd_flush_pending_sync)(cmdbuf, i);
      struct cs_builder *b = panvk_get_cs_builder(cmdbuf, i);

      panvk_emit_event_reset(b, syncobjs, i, deps.src[i].wait_sb_mask);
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
