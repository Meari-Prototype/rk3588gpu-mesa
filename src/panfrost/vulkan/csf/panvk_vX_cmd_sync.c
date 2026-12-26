/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：VK-CMD-GFX、VK-CMD-COMP
 */

/* 命令缓冲的待冲刷同步：空着的子队列上暂存的屏障等待、缓存刷新与缺席的进度号
 * 增量，在第一次录真实工作之前冲刷进它自己的命令流（cmd_flush_pending_sync）；
 * emit_barrier 与它共用的两个发射助手也在这里。原在 panvk_vX_cmd_buffer.c。
 *
 * include 照抄 panvk_vX_cmd_buffer.c，搬过来的代码的编译上下文（宏与内联）因此与
 * 原处相同；只去掉那边 PAN_WDDM 下的 lib/kmod/pan_wddm_kmod.h（一致性判别实验的
 * 开关查询，这三个函数用不到）。 */

#include <inttypes.h>
#include <stdio.h>

#include "drm-uapi/panthor_drm.h"

#include "genxml/gen_macros.h"

#include "panvk_buffer.h"
#include "panvk_cmd_alloc.h"
#include "panvk_cmd_buffer.h"
#include "panvk_cmd_desc_state.h"
#include "panvk_cmd_gs.h"
#include "panvk_cmd_pool.h"
#include "panvk_cmd_push_constant.h"
#include "panvk_cmd_tess_chain.h"
#include "panvk_cmd_ts.h"
#include "panvk_cmd_query_ts.h"
#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_instance.h"
#include "panvk_instr.h"
#include "panvk_meta.h"
#include "panvk_physical_device.h"
#include "panvk_poly_heap.h"
#include "panvk_priv_bo.h"
#include "panvk_tls_layout.h"
#include "panvk_tracepoints.h"
#include "panvk_utrace.h"

#include "pan_desc.h"
#include "pan_encoder.h"

#include "pan_props.h"
#include "pan_samples.h"
#include "poly/geometry.h"

#include "util/bitscan.h"
#include "util/log.h"
#include "util/u_atomic.h"
#include "vk_descriptor_update_template.h"
#include "vk_format.h"
#include "vk_synchronization.h"

/* rk3588gpu-win：把这条流此前缺席的进度号增量补进它的进度号寄存器。空流在
 * flush_sync_points 里被跳过、增量记在 pending_progress_sync 中；这条流第一次要
 * 发等待或真实工作时先补上，之后等待的目标点才算得对。 */
void
panvk_per_arch(emit_pending_progress_sync)(struct panvk_cmd_buffer *cmdbuf,
                                           uint32_t subqueue)
{
   struct panvk_cs_state *cs_state = &cmdbuf->state.cs[subqueue];
   bool any = false;

   for (uint32_t j = 0; j < PANVK_SUBQUEUE_COUNT; j++)
      any |= cs_state->pending_progress_sync[j] != 0;

   if (!any)
      return;

   struct cs_builder *b = &cs_state->builder;

   cs_update_progress_seqno(b) {
      for (uint32_t j = 0; j < PANVK_SUBQUEUE_COUNT; j++) {
         int32_t rel = cs_state->pending_progress_sync[j];

         if (!rel)
            continue;

         cs_add64(b, cs_progress_seqno_reg(b, j), cs_progress_seqno_reg(b, j),
                  rel);
         cmdbuf->state.progress_emitted[subqueue][j] += (uint64_t)rel;
         cs_state->pending_progress_sync[j] = 0;
      }
   }
}

void
panvk_per_arch(emit_cache_flush)(struct panvk_cmd_buffer *cmdbuf,
                                 uint32_t subqueue, struct cs_builder *b,
                                 struct panvk_cache_flush_info cache_flush)
{
   struct cs_index flush_id = cs_scratch_reg32(b, 0);

   panvk_per_arch(panvk_instr_begin_work)(
      subqueue, cmdbuf, PANVK_INSTR_WORK_TYPE_FLUSH_CACHE);
   cs_move32_to(b, flush_id, 0);
   cs_flush_caches(b, cache_flush.l2, cache_flush.lsc, cache_flush.others,
                   flush_id, cs_defer(SB_IMM_MASK, SB_ID(IMM_FLUSH)));
   cs_wait_slot(b, SB_ID(IMM_FLUSH));
   struct panvk_instr_end_args instr_info_flush = {
      .flush_cache = {
         .l2 = cache_flush.l2,
         .lsc = cache_flush.lsc,
         .other = cache_flush.others,
      }};
   panvk_per_arch(panvk_instr_end_work)(
      subqueue, cmdbuf, PANVK_INSTR_WORK_TYPE_FLUSH_CACHE,
      &instr_info_flush);
}

void
panvk_per_arch(cmd_flush_pending_sync)(struct panvk_cmd_buffer *cmdbuf,
                                       enum panvk_subqueue_id subqueue)
{
   struct panvk_cs_state *cs_state = &cmdbuf->state.cs[subqueue];
   const uint32_t pending_wait = cs_state->pending_wait_subqueue_mask;
   const struct panvk_cache_flush_info pending_flush =
      cs_state->pending_cache_flush;
   bool has_pending_progress = false;

   for (uint32_t j = 0; j < PANVK_SUBQUEUE_COUNT; j++)
      has_pending_progress |= cs_state->pending_progress_sync[j] != 0;

   if (!pending_wait && panvk_cache_flush_is_nop(&pending_flush) &&
       !has_pending_progress)
      return;

   struct cs_builder *b = panvk_get_cs_builder(cmdbuf, subqueue);

   panvk_per_arch(emit_pending_progress_sync)(cmdbuf, subqueue);

   u_foreach_bit(j, pending_wait) {
      if (j == subqueue)
         continue;

      struct cs_index sync_addr = cs_scratch_reg64(b, 0);
      struct cs_index wait_val = cs_scratch_reg64(b, 2);

      cs_load64_to(b, sync_addr, cs_subqueue_ctx_reg(b),
                   offsetof(struct panvk_cs_subqueue_context, syncobjs));
      cs_add64(b, sync_addr, sync_addr, sizeof(struct panvk_cs_sync64) * j);

      cs_add64(b, wait_val, cs_progress_seqno_reg(b, j),
               cmdbuf->state.cs[j].relative_sync_point);

      panvk_instr_sync64_wait(cmdbuf, subqueue, false,
                              MALI_CS_CONDITION_GREATER, wait_val, sync_addr);
   }

   if (!panvk_cache_flush_is_nop(&pending_flush))
      panvk_per_arch(emit_cache_flush)(cmdbuf, subqueue, b, pending_flush);

   cs_state->pending_wait_subqueue_mask = 0;
   cs_state->pending_cache_flush = (struct panvk_cache_flush_info){0};
}
