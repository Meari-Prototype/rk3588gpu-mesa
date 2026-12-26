/*
 * Copyright (c) 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * Host tests that drive the real W3-M2 production paths:
 *   - panvk_emit_barrier / panvk_cmd_flush_pending_sync / cmd_flush_sync_points
 *   - queue progress ledger + prelude (cross-cmdbuf progress seqno catch-up)
 *   - real CmdResetEvent2 / CmdSetEvent2 / CmdWaitEvents2 on each subqueue's own
 *     stream (no deferred event ops, event waits never pruned)
 *   - real CmdDrawMeshTasksEXT, CmdBeginTransformFeedbackEXT, cmd_gs_compute_barrier
 *   - timestamp copy slot emitter and pool-mask read-subqueue decision
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vulkan/vulkan.h>

#include "vk_alloc.h"

#include "genxml/cs_builder.h"

#include "csf/panvk_cmd_buffer.h"
#include "csf/panvk_cmd_query_ts.h"
#include "csf/panvk_event.h"
#include "panvk_cmd_dispatch.h"
#include "panvk_cmd_precomp.h"
#include "panvk_cmd_ts.h"
#include "panvk_device.h"
#include "panvk_offline.h"
#include "panvk_precomp_cache.h"
#include "panvk_query_pool.h"
#include "panvk_shader.h"

#include "panvk_cs_eval.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

#define SQ_BIT(sq) BITFIELD_BIT(sq)
#define SQ_ALL BITFIELD_MASK(PANVK_SUBQUEUE_COUNT)

#define FAKE_CODE_WORDS 4096
#define REPORT_ADDR 0x1000u
#define INTERMEDIATE_ADDR 0x2000u
#define QUERY_STRIDE 64u
#define REPORT_BYTES 64u

/* Entry points whose prototypes are not in a shared header. */
VKAPI_ATTR void VKAPI_CALL panvk_per_arch(CmdResetEvent2)(
   VkCommandBuffer commandBuffer, VkEvent event, VkPipelineStageFlags2 stageMask);
VKAPI_ATTR void VKAPI_CALL panvk_per_arch(CmdSetEvent2)(
   VkCommandBuffer commandBuffer, VkEvent event,
   const VkDependencyInfo *pDependencyInfo);
VKAPI_ATTR void VKAPI_CALL panvk_per_arch(CmdWaitEvents2)(
   VkCommandBuffer commandBuffer, uint32_t eventCount,
   const VkEvent *pEvents, const VkDependencyInfo *pDependencyInfos);
VKAPI_ATTR void VKAPI_CALL panvk_per_arch(CmdDrawMeshTasksEXT)(
   VkCommandBuffer commandBuffer, uint32_t groupCountX, uint32_t groupCountY,
   uint32_t groupCountZ);
VKAPI_ATTR void VKAPI_CALL panvk_per_arch(CmdBeginTransformFeedbackEXT)(
   VkCommandBuffer commandBuffer, uint32_t firstCounterBuffer,
   uint32_t counterBufferCount, const VkBuffer *pCounterBuffers,
   const VkDeviceSize *pCounterBufferOffsets);
VKAPI_ATTR void VKAPI_CALL panvk_per_arch(CmdEndTransformFeedbackEXT)(
   VkCommandBuffer commandBuffer, uint32_t firstCounterBuffer,
   uint32_t counterBufferCount, const VkBuffer *pCounterBuffers,
   const VkDeviceSize *pCounterBufferOffsets);
VKAPI_ATTR void VKAPI_CALL panvk_per_arch(CmdExecuteCommands)(
   VkCommandBuffer commandBuffer, uint32_t commandBufferCount,
   const VkCommandBuffer *pCommandBuffers);
void panvk_per_arch(cmd_gs_compute_barrier)(struct panvk_cmd_buffer *cmdbuf);

struct fake_cmd {
   struct panvk_cmd_buffer *c;
   struct panvk_device *dev;
   struct u_trace_context utctx;
   uint64_t code[PANVK_SUBQUEUE_COUNT][FAKE_CODE_WORDS];
};

struct fake_event {
   struct vk_object_base base;
   struct panvk_priv_mem syncobjs;
   struct panvk_priv_bo bo;
};

static struct fake_cmd *
fake_create(bool need_device, VkCommandBufferLevel level)
{
   struct fake_cmd *f = calloc(1, sizeof(*f));

   f->c = calloc(1, sizeof(*f->c));
   f->c->vk.level = level;
   f->c->vk.base.type = VK_OBJECT_TYPE_COMMAND_BUFFER;

   if (need_device) {
      f->dev = calloc(1, sizeof(*f->dev));
      f->dev->vk.alloc = *vk_default_allocator();
      f->dev->vk.base.type = VK_OBJECT_TYPE_DEVICE;
      f->dev->csf.sb.all_iters_mask = 0xff;
      f->c->vk.base.device = &f->dev->vk;
   }

   const struct cs_builder_conf conf = {
      .nr_registers = 96,
      .nr_kernel_registers = 4,
      .ls_sb_slot = SB_ID(LS),
   };

   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      const struct cs_buffer buffer = {
         .cpu = f->code[i],
         .gpu = 0x100000 + i * 0x10000,
         .capacity = FAKE_CODE_WORDS,
      };

      cs_builder_init(&f->c->state.cs[i].builder, &conf, buffer);
      u_trace_init(&f->c->utrace.uts[i], &f->utctx);
   }

   return f;
}

static void
fake_destroy(struct fake_cmd *f)
{
   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      u_trace_fini(&f->c->utrace.uts[i]);
      cs_builder_fini(&f->c->state.cs[i].builder);
   }

   free(f->c);
   free(f->dev);
   free(f);
}

static unsigned
builder_words(struct cs_builder *b)
{
   return b->root_chunk.size + b->cur_chunk.pos;
}

static bool
builder_has_opcode(struct cs_builder *b, uint32_t want_opcode)
{
   if (!cs_is_valid(b))
      return false;

   const uint32_t words =
      (b->cur_chunk.buffer.cpu == b->root_chunk.buffer.cpu)
         ? b->cur_chunk.pos
         : b->root_chunk.size;
   const uint64_t *code =
      (b->cur_chunk.buffer.cpu == b->root_chunk.buffer.cpu)
         ? b->cur_chunk.buffer.cpu
         : b->root_chunk.buffer.cpu;

   for (uint32_t ip = 0; ip < words; ip++) {
      pan_cast_and_unpack(&code[ip], CS_BASE, base);
      if (base.opcode == want_opcode)
         return true;
   }

   return false;
}

struct fake_event_op {
   bool is_wait;
   uint32_t slot;
   uint32_t value;
   unsigned ip;
};

#define FAKE_MAX_EVENT_OPS 96

static unsigned
stream_event_ops(struct cs_builder *b, uint64_t sync_base,
                 struct fake_event_op *ops, unsigned max_ops)
{
   if (!cs_is_valid(b))
      return 0;

   const uint32_t words =
      (b->cur_chunk.buffer.cpu == b->root_chunk.buffer.cpu)
         ? b->cur_chunk.pos
         : b->root_chunk.size;
   const uint64_t *code =
      (b->cur_chunk.buffer.cpu == b->root_chunk.buffer.cpu)
         ? b->cur_chunk.buffer.cpu
         : b->root_chunk.buffer.cpu;
   uint64_t sync_addr = UINT64_MAX;
   uint32_t move32_val = 0;
   unsigned n = 0;

   for (uint32_t ip = 0; ip < words; ip++) {
      pan_cast_and_unpack(&code[ip], CS_BASE, base);

      switch (base.opcode) {
      case MALI_CS_OPCODE_MOVE48: {
         pan_cast_and_unpack(&code[ip], CS_MOVE48, instr);
         if (instr.destination == PANVK_CS_REG_SCRATCH_START)
            sync_addr = instr.immediate;
         break;
      }
      case MALI_CS_OPCODE_MOVE32: {
         pan_cast_and_unpack(&code[ip], CS_MOVE32, instr);
         if (instr.destination == PANVK_CS_REG_SCRATCH_START + 2)
            move32_val = instr.immediate;
         break;
      }
      case MALI_CS_OPCODE_SYNC_SET32:
      case MALI_CS_OPCODE_SYNC_WAIT32:
         if (n < max_ops && sync_addr >= sync_base &&
             sync_addr <
                sync_base + PANVK_SUBQUEUE_COUNT * sizeof(struct panvk_cs_sync32)) {
            ops[n++] = (struct fake_event_op){
               .is_wait = base.opcode == MALI_CS_OPCODE_SYNC_WAIT32,
               .slot = (uint32_t)((sync_addr - sync_base) /
                                  sizeof(struct panvk_cs_sync32)),
               .value = move32_val,
               .ip = ip,
            };
         }
         break;
      default:
         break;
      }
   }

   return n;
}

static unsigned
stream_first_opcode_ip(struct cs_builder *b, uint32_t want_opcode)
{
   if (!cs_is_valid(b))
      return UINT32_MAX;

   const uint32_t words =
      (b->cur_chunk.buffer.cpu == b->root_chunk.buffer.cpu)
         ? b->cur_chunk.pos
         : b->root_chunk.size;
   const uint64_t *code =
      (b->cur_chunk.buffer.cpu == b->root_chunk.buffer.cpu)
         ? b->cur_chunk.buffer.cpu
         : b->root_chunk.buffer.cpu;

   for (uint32_t ip = 0; ip < words; ip++) {
      pan_cast_and_unpack(&code[ip], CS_BASE, base);
      if (base.opcode == want_opcode)
         return ip;
   }

   return UINT32_MAX;
}

static unsigned
stream_event_wait_count(const struct fake_event_op *ops, unsigned n)
{
   unsigned count = 0;

   for (unsigned i = 0; i < n; i++)
      count += ops[i].is_wait;

   return count;
}

static uint32_t
stream_event_wait_mask(const struct fake_event_op *ops, unsigned n)
{
   uint32_t mask = 0;

   for (unsigned i = 0; i < n; i++) {
      if (ops[i].is_wait)
         mask |= BITFIELD_BIT(ops[i].slot);
   }

   return mask;
}

/* Extract event-slot operations from subqueue sq's own stream and assert that
 * no other subqueue's slot is ever written there: an event slot is only ever
 * written by its owning subqueue's stream. Waits on source slots are allowed. */
static unsigned
stream_own_event_ops(struct panvk_cmd_buffer *c, uint32_t sq,
                     struct fake_event_op *ops, unsigned max_ops)
{
   struct cs_builder *b = panvk_get_cs_builder(c, sq);
   const unsigned n = stream_event_ops(b, 0x300000, ops, max_ops);

   for (unsigned i = 0; i < n; i++) {
      CHECK(ops[i].is_wait || ops[i].slot == sq,
            "subqueue %u stream wrote event slot %u (cross-subqueue write)",
            sq, ops[i].slot);
   }

   return n;
}

static unsigned
stream_write_count(const struct fake_event_op *ops, unsigned n)
{
   return n - stream_event_wait_count(ops, n);
}

static void
apply_event_ops(uint32_t slots[PANVK_SUBQUEUE_COUNT],
                const struct fake_event_op *ops, unsigned n)
{
   for (unsigned i = 0; i < n; i++) {
      if (!ops[i].is_wait)
         slots[ops[i].slot] = ops[i].value;
   }
}

static bool
eval_stream(uint64_t *code, unsigned words, struct panvk_cs_eval *eval,
            const char *name)
{
   if (words == 0) {
      CHECK(false, "%s: empty stream", name);
      return false;
   }

   if (!panvk_cs_eval_run(eval, code, words)) {
      CHECK(false, "%s: evaluator: %s", name,
            eval->error ? eval->error : "unknown");
      return false;
   }

   return true;
}

static VkCommandBuffer
fake_cmd_handle(struct fake_cmd *f)
{
   return (VkCommandBuffer)(uintptr_t)&f->c->vk.base;
}

static VkEvent
fake_event_handle(struct fake_cmd *f, struct fake_event *ev)
{
   memset(ev, 0, sizeof(*ev));
   ev->base.type = VK_OBJECT_TYPE_EVENT;
   ev->base.device = &f->dev->vk;
   ev->bo.addr.dev = 0x300000;
   ev->syncobjs.bo = (uintptr_t)&ev->bo;
   ev->syncobjs.offset = 0;
   return (VkEvent)(uintptr_t)&ev->base;
}

/* Build a real deferred VT+FRAG barrier waiting on COMPUTE plus a cache
 * flush. The COMPUTE stream gets a sync64_add; VT/FRAG stay empty and record
 * pending wait/cache flush. */
static void
trigger_deferred_barrier(struct panvk_cmd_buffer *c)
{
   struct panvk_cs_deps deps = {0};

   deps.dst[PANVK_SUBQUEUE_VERTEX_TILER].wait_subqueue_mask =
      SQ_BIT(PANVK_SUBQUEUE_COMPUTE);
   deps.dst[PANVK_SUBQUEUE_FRAGMENT].wait_subqueue_mask =
      SQ_BIT(PANVK_SUBQUEUE_COMPUTE);
   deps.src[PANVK_SUBQUEUE_COMPUTE].wait_sb_mask = SB_MASK(LS);
   deps.src[PANVK_SUBQUEUE_VERTEX_TILER].wait_sb_mask = SB_MASK(LS);
   deps.src[PANVK_SUBQUEUE_FRAGMENT].wait_sb_mask = SB_MASK(LS);
   deps.src[PANVK_SUBQUEUE_VERTEX_TILER].cache_flush = (struct panvk_cache_flush_info){
      .l2 = MALI_CS_FLUSH_MODE_CLEAN,
      .lsc = MALI_CS_FLUSH_MODE_CLEAN,
      .others = MALI_CS_OTHER_FLUSH_MODE_INVALIDATE,
   };
   deps.src[PANVK_SUBQUEUE_FRAGMENT].cache_flush =
      deps.src[PANVK_SUBQUEUE_VERTEX_TILER].cache_flush;

   panvk_per_arch(emit_barrier)(c, deps);
}

/* ------------------------------------------------------------------------- */

static void
test_stage_masks(void)
{
   const uint32_t comp = SQ_BIT(PANVK_SUBQUEUE_COMPUTE);
   const uint32_t vt = SQ_BIT(PANVK_SUBQUEUE_VERTEX_TILER);
   const uint32_t frag = SQ_BIT(PANVK_SUBQUEUE_FRAGMENT);

   CHECK(panvk_stage_to_timestamp_subqueue_mask(
            VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, false) == comp,
         "compute-only TOP must map to COMPUTE only");
   CHECK(panvk_stage_to_timestamp_subqueue_mask(
            VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, false) == comp,
         "compute-only BOTTOM must map to COMPUTE only");
   CHECK(panvk_stage_to_timestamp_subqueue_mask(
            VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, true) == (vt | comp),
         "graphics TOP must map to VT|COMPUTE");
   CHECK(panvk_stage_to_timestamp_subqueue_mask(
            VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, true) == (frag | comp),
         "graphics BOTTOM must map to FRAG|COMPUTE");
   CHECK(panvk_stage_to_timestamp_subqueue_mask(
            VK_PIPELINE_STAGE_2_HOST_BIT, true) == comp,
         "HOST must map to COMPUTE only");
   CHECK(panvk_stage_to_timestamp_subqueue_mask(
            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, true) == comp,
         "COMPUTE_SHADER must map to COMPUTE");
   CHECK(panvk_stage_to_timestamp_subqueue_mask(
            VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT, false) == vt,
         "VERTEX_SHADER must map to VT");
   CHECK(panvk_stage_to_timestamp_subqueue_mask(
            VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, false) == frag,
         "FRAGMENT_SHADER must map to FRAG");
}

static void
test_cross_cmdbuf_timestamp_masks(void)
{
   CHECK(panvk_stats_query_is_compute_only(
            VK_QUERY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS_BIT),
         "COMPUTE_SHADER_INVOCATIONS alone must route to COMPUTE");
   CHECK(!panvk_stats_query_is_compute_only(
            VK_QUERY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS_BIT |
            VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT),
         "mixed stats stays on VT");
}

static void
test_timestamp_slot_emitter_real(void)
{
   uint8_t report[REPORT_BYTES];
   for (unsigned i = 0; i < sizeof(report); i++)
      report[i] = (uint8_t)i;

   /* Pure compute: only the COMPUTE stream exists; VT/FRAG stay empty and
    * the single COMPUTE stream copies all four report slots. */
   struct fake_cmd *f = fake_create(false, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
   struct panvk_cmd_buffer *c = f->c;

   panvk_timestamp_copy_emit_all_slots(c, QUERY_STRIDE, 1, REPORT_ADDR,
                                       INTERMEDIATE_ADDR);
   CHECK(cs_is_empty(&c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder),
         "copy slots: VT builder must stay empty for compute-only");
   CHECK(cs_is_empty(&c->state.cs[PANVK_SUBQUEUE_FRAGMENT].builder),
         "copy slots: FRAG builder must stay empty for compute-only");
   CHECK(!cs_is_empty(&c->state.cs[PANVK_SUBQUEUE_COMPUTE].builder),
         "copy slots: COMPUTE builder must carry the copy");

   struct cs_builder *b = &c->state.cs[PANVK_SUBQUEUE_COMPUTE].builder;
   cs_end(b);
   const unsigned words = b->root_chunk.size;

   uint8_t inter[REPORT_BYTES];
   memset(inter, 0xa5, sizeof(inter));

   struct panvk_cs_eval eval;
   panvk_cs_eval_init(&eval);
   CHECK(panvk_cs_eval_add_mem(&eval, REPORT_ADDR, report, sizeof(report)),
         "copy slots: register report mem");
   CHECK(panvk_cs_eval_add_mem(&eval, INTERMEDIATE_ADDR, inter,
                               sizeof(inter)),
         "copy slots: register intermediate mem");
   if (eval_stream(f->code[PANVK_SUBQUEUE_COMPUTE], words, &eval,
                   "compute timestamp copy")) {
      CHECK(memcmp(inter, report, 32) == 0,
            "compute copy must copy all four report slots");
      for (unsigned i = 32; i < sizeof(inter); i++) {
         CHECK(inter[i] == 0xa5,
               "compute copy touched byte %u past the report slots", i);
      }
   }
   fake_destroy(f);
}

static void
test_deferred_barrier_flush_real(void)
{
   struct fake_cmd *f = fake_create(false, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
   struct panvk_cmd_buffer *c = f->c;

   CHECK(cs_is_empty(&c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder),
         "initial VT empty");
   CHECK(cs_is_empty(&c->state.cs[PANVK_SUBQUEUE_FRAGMENT].builder),
         "initial FRAG empty");

   trigger_deferred_barrier(c);

   CHECK(cs_is_empty(&c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder),
         "deferred barrier must leave VT empty");
   CHECK(cs_is_empty(&c->state.cs[PANVK_SUBQUEUE_FRAGMENT].builder),
         "deferred barrier must leave FRAG empty");
   CHECK(c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].pending_wait_subqueue_mask ==
            SQ_BIT(PANVK_SUBQUEUE_COMPUTE),
         "VT pending wait must remember COMPUTE (got 0x%x)",
         (unsigned)c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER]
            .pending_wait_subqueue_mask);
   CHECK(!panvk_cache_flush_is_nop(
            &c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].pending_cache_flush),
         "VT pending cache flush must be non-nop");
   CHECK(c->state.sync_adds_total[PANVK_SUBQUEUE_COMPUTE] == 1,
         "emit_barrier must count the COMPUTE sync64_add (%" PRIu64 ")",
         c->state.sync_adds_total[PANVK_SUBQUEUE_COMPUTE]);
   CHECK(c->state.cs[PANVK_SUBQUEUE_COMPUTE].relative_sync_point == 1,
         "COMPUTE relative sync point must advance to 1");

   panvk_per_arch(cmd_flush_pending_sync)(c,
                                          PANVK_SUBQUEUE_VERTEX_TILER);
   CHECK(!cs_is_empty(&c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder),
         "flushing pending sync must materialize the VT stream");
   CHECK(c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].pending_wait_subqueue_mask ==
            0,
         "pending wait must be cleared after flush");
   CHECK(panvk_cache_flush_is_nop(
            &c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].pending_cache_flush),
         "pending cache flush must be cleared after flush");
   CHECK(builder_has_opcode(
            &c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder,
            MALI_CS_OPCODE_SYNC_WAIT64),
         "VT stream must contain a SYNC64_WAIT");
   CHECK(builder_has_opcode(
            &c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder,
            MALI_CS_OPCODE_FLUSH_CACHE2),
         "VT stream must contain a FLUSH_CACHE2");

   /* Negative: flushing again must not add anything. */
   const unsigned words =
      builder_words(&c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder);
   panvk_per_arch(cmd_flush_pending_sync)(c,
                                          PANVK_SUBQUEUE_VERTEX_TILER);
   CHECK(builder_words(&c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder) ==
            words,
         "second flush with nothing pending must be a no-op");

   /* FRAG still has its pending barrier until flushed. */
   CHECK(c->state.cs[PANVK_SUBQUEUE_FRAGMENT].pending_wait_subqueue_mask != 0,
         "FRAG pending wait must remain until its own flush");
   panvk_per_arch(cmd_flush_pending_sync)(c, PANVK_SUBQUEUE_FRAGMENT);
   CHECK(!cs_is_empty(&c->state.cs[PANVK_SUBQUEUE_FRAGMENT].builder),
         "FRAG pending barrier must materialize its own stream");

   fake_destroy(f);
}

/* Three-stream mode (state.force_all_streams, set by the D3D12 blt present,
 * ISS-D12-LAYR-ON12-T525): the three predicates fall back to the "three streams
 * per command buffer" values when force is true and are bit-identical to the
 * single-stream optimisation when it is false. */
static void
test_three_stream_mode_predicates(void)
{
   const uint32_t comp = SQ_BIT(PANVK_SUBQUEUE_COMPUTE);

   /* finish_cs: an empty, unsegmented stream is only ended in force mode. */
   CHECK(!panvk_cs_stream_needs_end(true, false, false),
         "empty stream without force: no end instructions");
   CHECK(panvk_cs_stream_needs_end(true, false, true),
         "empty stream with force: end instructions");
   CHECK(panvk_cs_stream_needs_end(false, false, false) &&
            panvk_cs_stream_needs_end(true, true, false),
         "non-empty or segmented stream: end instructions without force");

   /* Barrier source gate: narrowed only for compute-only buffers without
    * force. */
   CHECK(panvk_barrier_src_subqueue_gate(true, comp, false) == comp,
         "compute-only without force keeps only the live subqueues");
   CHECK(panvk_barrier_src_subqueue_gate(true, comp, true) == SQ_ALL,
         "compute-only with force keeps every source subqueue");
   CHECK(panvk_barrier_src_subqueue_gate(true, 0, true) == SQ_ALL,
         "an empty compute-only buffer with force keeps every source "
         "subqueue");
   CHECK(panvk_barrier_src_subqueue_gate(false, comp, false) == SQ_ALL &&
            panvk_barrier_src_subqueue_gate(false, comp, true) == SQ_ALL,
         "graphics buffers keep every source subqueue either way");

   /* Barrier destination: an empty VT/FRAG is only deferred without force. */
   CHECK(panvk_barrier_dst_can_defer(true, false, false, false),
         "empty primary destination without force is deferred");
   CHECK(!panvk_barrier_dst_can_defer(true, false, false, true),
         "empty primary destination with force is not deferred");
   CHECK(!panvk_barrier_dst_can_defer(true, false, true, false) &&
            !panvk_barrier_dst_can_defer(false, false, false, false) &&
            !panvk_barrier_dst_can_defer(true, true, false, false),
         "secondary, non-empty or segmented destinations are never deferred");
}

/* Real emit_barrier in three-stream mode: the same barrier that leaves VT/FRAG
 * empty in test_deferred_barrier_flush_real writes its waits straight into the
 * VT and FRAG streams, nothing is parked in pending. */
static void
test_three_stream_mode_barrier_real(void)
{
   struct fake_cmd *f = fake_create(false, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
   struct panvk_cmd_buffer *c = f->c;

   c->state.force_all_streams = true;
   trigger_deferred_barrier(c);

   CHECK(!cs_is_empty(&c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder),
         "force: the barrier writes into the VT stream");
   CHECK(!cs_is_empty(&c->state.cs[PANVK_SUBQUEUE_FRAGMENT].builder),
         "force: the barrier writes into the FRAG stream");
   CHECK(c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].pending_wait_subqueue_mask ==
               0 &&
            c->state.cs[PANVK_SUBQUEUE_FRAGMENT].pending_wait_subqueue_mask ==
               0,
         "force: nothing is parked in pending");
   CHECK(builder_has_opcode(
            &c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder,
            MALI_CS_OPCODE_SYNC_WAIT64),
         "force: the VT stream waits for COMPUTE with a SYNC64_WAIT");

   fake_destroy(f);
}

static void
test_cross_cmdbuf_progress_ledger_real(void)
{
   /* cmdbuf A: pure compute submission. A real deferred barrier makes
    * COMPUTE emit a sync64_add; flush_sync_points writes the COMPUTE progress
    * register and leaves VT/FRAG pending increments on a discardable path. */
   struct fake_cmd *a = fake_create(false, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
   struct panvk_cmd_buffer *ca = a->c;

   trigger_deferred_barrier(ca);
   CHECK(ca->state.sync_adds_total[PANVK_SUBQUEUE_COMPUTE] == 1,
         "cmdbuf A COMPUTE sync_adds_total must be 1");

   panvk_per_arch(cmd_flush_sync_points)(ca);
   CHECK(ca->state.progress_emitted[PANVK_SUBQUEUE_COMPUTE]
                                  [PANVK_SUBQUEUE_COMPUTE] == 1,
         "cmdbuf A COMPUTE stream must emit progress +1 (got %" PRIu64 ")",
         ca->state.progress_emitted[PANVK_SUBQUEUE_COMPUTE]
                                   [PANVK_SUBQUEUE_COMPUTE]);
   CHECK(ca->state.progress_emitted[PANVK_SUBQUEUE_VERTEX_TILER]
                                  [PANVK_SUBQUEUE_COMPUTE] == 0,
         "empty VT stream must not emit progress");
   CHECK(ca->state.cs[PANVK_SUBQUEUE_VERTEX_TILER]
            .pending_progress_sync[PANVK_SUBQUEUE_COMPUTE] == 1,
         "empty VT must defer the progress increment");
   CHECK(ca->state.cs[PANVK_SUBQUEUE_FRAGMENT]
            .pending_progress_sync[PANVK_SUBQUEUE_COMPUTE] == 1,
         "empty FRAG must defer the progress increment");

   struct panvk_queue_progress qp;
   panvk_queue_progress_init(&qp);
   panvk_queue_progress_account(&qp, ca->state.sync_adds_total,
                                ca->state.progress_emitted);
   CHECK(qp.deficit[PANVK_SUBQUEUE_VERTEX_TILER]
                  [PANVK_SUBQUEUE_COMPUTE] == 1,
         "queue ledger must owe VT 1 COMPUTE progress step (got %" PRIu64 ")",
         qp.deficit[PANVK_SUBQUEUE_VERTEX_TILER]
                   [PANVK_SUBQUEUE_COMPUTE]);
   CHECK(qp.deficit[PANVK_SUBQUEUE_FRAGMENT]
                  [PANVK_SUBQUEUE_COMPUTE] == 1,
         "queue ledger must owe FRAG 1 COMPUTE progress step");
   CHECK(qp.deficit[PANVK_SUBQUEUE_COMPUTE]
                  [PANVK_SUBQUEUE_COMPUTE] == 0,
         "COMPUTE already emitted its step");

   /* cmdbuf B: graphics side takes the prelude and evaluates the real
    * ADD_IMM64 emitter into the progress register. */
   uint64_t delta[PANVK_SUBQUEUE_COUNT];
   CHECK(panvk_queue_progress_take_prelude(&qp, PANVK_SUBQUEUE_VERTEX_TILER,
                                           delta),
         "VT prelude must be produced for the pending deficit");
   CHECK(delta[PANVK_SUBQUEUE_COMPUTE] == 1 &&
            delta[PANVK_SUBQUEUE_VERTEX_TILER] == 0 &&
            delta[PANVK_SUBQUEUE_FRAGMENT] == 0,
         "VT prelude delta must be COMPUTE +1 (got %" PRIu64 ", %" PRIu64
         ", %" PRIu64 ")",
         delta[0], delta[1], delta[2]);
   CHECK(qp.deficit[PANVK_SUBQUEUE_VERTEX_TILER]
                  [PANVK_SUBQUEUE_COMPUTE] == 0,
         "taking the prelude must clear the VT deficit");
   uint64_t empty_delta[PANVK_SUBQUEUE_COUNT];
   CHECK(!panvk_queue_progress_take_prelude(&qp, PANVK_SUBQUEUE_VERTEX_TILER,
                                            empty_delta),
         "a second take without new work must be empty");
   uint64_t comp_delta[PANVK_SUBQUEUE_COUNT];
   CHECK(!panvk_queue_progress_take_prelude(&qp, PANVK_SUBQUEUE_COMPUTE,
                                            comp_delta),
         "COMPUTE has no deficit");

   struct fake_cmd *pre = fake_create(false, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
   struct cs_builder *pb = &pre->c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder;
   panvk_emit_progress_prelude(pb, delta);
   cs_end(pb);
   const unsigned words = pb->root_chunk.size;

   struct panvk_cs_eval eval;
   panvk_cs_eval_init(&eval);
   if (eval_stream(pre->code[PANVK_SUBQUEUE_VERTEX_TILER], words, &eval,
                   "VT progress prelude")) {
      const uint32_t reg =
         PANVK_CS_REG_PROGRESS_SEQNO_START + PANVK_SUBQUEUE_COMPUTE * 2;
      CHECK(eval.regs[reg] == 1 && eval.regs[reg + 1] == 0,
            "prelude must bump COMPUTE progress reg to 1 (got %u:%u)",
            eval.regs[reg], eval.regs[reg + 1]);
      CHECK(eval.regs[PANVK_CS_REG_PROGRESS_SEQNO_START] == 0 &&
               eval.regs[PANVK_CS_REG_PROGRESS_SEQNO_START +
                         PANVK_SUBQUEUE_FRAGMENT * 2] == 0,
            "prelude must not touch VT/FRAG progress regs");
   }

   /* Wait predicate: before A's add completes syncobj is 1 and target is 1;
    * after A completes syncobj is 2 and the same target passes. */
   const uint32_t reg =
      PANVK_CS_REG_PROGRESS_SEQNO_START + PANVK_SUBQUEUE_COMPUTE * 2;
   const uint64_t progress = eval.regs[reg];
   CHECK(progress == 1, "prelude progress value must be 1");
   CHECK(!panvk_progress_wait_passed(1, progress, 0),
         "prelude-adjusted wait must still block before A executes");
   CHECK(panvk_progress_wait_passed(2, progress, 0),
         "prelude-adjusted wait must pass once A executed");

   /* Same cmdbuf flushing the deferred VT progress before submission must
    * account it as emitted instead of owing it to the queue. */
   struct fake_cmd *fl = fake_create(false, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
   struct panvk_cmd_buffer *cf = fl->c;
   trigger_deferred_barrier(cf);
   panvk_per_arch(cmd_flush_sync_points)(cf);
   panvk_per_arch(cmd_flush_pending_sync)(cf, PANVK_SUBQUEUE_VERTEX_TILER);
   CHECK(cf->state.progress_emitted[PANVK_SUBQUEUE_VERTEX_TILER]
                                  [PANVK_SUBQUEUE_COMPUTE] == 1,
         "emit_pending_progress_sync must record the VT progress increment "
         "(got %" PRIu64 ")",
         cf->state.progress_emitted[PANVK_SUBQUEUE_VERTEX_TILER]
                                   [PANVK_SUBQUEUE_COMPUTE]);
   struct panvk_queue_progress qp2;
   panvk_queue_progress_init(&qp2);
   panvk_queue_progress_account(&qp2, cf->state.sync_adds_total,
                                cf->state.progress_emitted);
   CHECK(qp2.deficit[PANVK_SUBQUEUE_VERTEX_TILER]
                   [PANVK_SUBQUEUE_COMPUTE] == 0,
         "VT emitted increment must leave no queue deficit");
   CHECK(qp2.deficit[PANVK_SUBQUEUE_FRAGMENT]
                   [PANVK_SUBQUEUE_COMPUTE] == 1,
         "FRAG still empty must still be owed one step");

   fake_destroy(a);
   fake_destroy(pre);
   fake_destroy(fl);
}

static void
test_event_commands_real(void)
{
   /* ResetEvent2: every subqueue writes only its own event slot on its own
    * stream (no deferred list, no cross-subqueue write). */
   {
      struct fake_cmd *f = fake_create(true, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
      struct panvk_cmd_buffer *c = f->c;
      struct fake_event ev;
      VkEvent eh = fake_event_handle(f, &ev);
      VkCommandBuffer ch = fake_cmd_handle(f);
      struct cs_builder *cb = &c->state.cs[PANVK_SUBQUEUE_COMPUTE].builder;

      cs_move64_to(cb, cs_scratch_reg64(cb, 0), 0x1122334455667788ull);

      panvk_per_arch(CmdResetEvent2)(ch, eh,
                                     VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);

      uint32_t slots[PANVK_SUBQUEUE_COUNT] = {1, 1, 1};
      for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
         struct fake_event_op ops[FAKE_MAX_EVENT_OPS];
         const unsigned n =
            stream_own_event_ops(c, i, ops, ARRAY_SIZE(ops));

         CHECK(!cs_is_empty(panvk_get_cs_builder(c, i)),
               "ResetEvent2 must emit on subqueue %u's own stream", i);
         CHECK(n == 1 && !ops[0].is_wait && ops[0].slot == i &&
                  ops[0].value == 0,
               "ResetEvent2 stream %u must contain only its own slot reset "
               "(n=%u, slot=%u, value=%u)",
               i, n, n ? ops[0].slot : 99u, n ? ops[0].value : 99u);
         apply_event_ops(slots, ops, n);
      }
      for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
         CHECK(slots[i] == 0,
               "ResetEvent2 must clear event slot %u (got %u)", i, slots[i]);
      }

      fake_destroy(f);
   }

   /* SetEvent2 after a deferred VT/FRAG barrier: the pending barrier wait and
    * cache flush on VT/FRAG must be flushed into each subqueue's own stream
    * before that subqueue's Set, and no stream writes another subqueue's slot. */
   {
      struct fake_cmd *f = fake_create(true, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
      struct panvk_cmd_buffer *c = f->c;
      struct fake_event ev;
      VkEvent eh = fake_event_handle(f, &ev);
      VkCommandBuffer ch = fake_cmd_handle(f);
      VkDependencyInfo empty_info = {
         .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
      };

      trigger_deferred_barrier(c);
      CHECK(cs_is_empty(&c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder) &&
               cs_is_empty(&c->state.cs[PANVK_SUBQUEUE_FRAGMENT].builder),
            "deferred barrier must leave VT/FRAG empty before SetEvent2");
      CHECK(c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER]
                   .pending_wait_subqueue_mask != 0 &&
               c->state.cs[PANVK_SUBQUEUE_FRAGMENT]
                   .pending_wait_subqueue_mask != 0,
            "deferred barrier must remember pending waits on VT/FRAG");

      panvk_per_arch(CmdSetEvent2)(ch, eh, &empty_info);

      CHECK(c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER]
                   .pending_wait_subqueue_mask == 0 &&
               c->state.cs[PANVK_SUBQUEUE_FRAGMENT]
                   .pending_wait_subqueue_mask == 0,
            "SetEvent2 must flush pending VT/FRAG sync before emitting");

      uint32_t slots[PANVK_SUBQUEUE_COUNT] = {0};
      for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
         struct cs_builder *b = panvk_get_cs_builder(c, i);
         struct fake_event_op ops[FAKE_MAX_EVENT_OPS];
         const unsigned n =
            stream_own_event_ops(c, i, ops, ARRAY_SIZE(ops));

         CHECK(!cs_is_empty(b),
               "SetEvent2 must materialize subqueue %u stream", i);
         CHECK(n == 1 && !ops[0].is_wait && ops[0].slot == i &&
                  ops[0].value == 1,
               "SetEvent2 stream %u must contain only its own slot set "
               "(n=%u, slot=%u, value=%u)",
               i, n, n ? ops[0].slot : 99u, n ? ops[0].value : 99u);
         if (i != PANVK_SUBQUEUE_COMPUTE) {
            const unsigned wait_ip =
               stream_first_opcode_ip(b, MALI_CS_OPCODE_SYNC_WAIT64);
            CHECK(wait_ip != UINT32_MAX && n == 1 && ops[0].ip > wait_ip,
                  "subqueue %u pending barrier wait must precede its SetEvent",
                  i);
         }
         apply_event_ops(slots, ops, n);
      }
      for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
         CHECK(slots[i] == 1,
               "SetEvent2 must set event slot %u (got %u)", i, slots[i]);
      }

      fake_destroy(f);
   }

   /* Reset -> draw -> Set -> Wait: all writes stay on their owning subqueue's
    * stream. On VT the stream order is Reset, draw work, Set; the COMPUTE
    * WaitEvents waits for the VT event slot without moving any VT write. */
   {
      struct fake_cmd *f = fake_create(true, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
      struct panvk_cmd_buffer *c = f->c;
      struct fake_event ev;
      VkEvent eh = fake_event_handle(f, &ev);
      VkCommandBuffer ch = fake_cmd_handle(f);

      c->state.has_gfx_work = true;
      panvk_per_arch(CmdResetEvent2)(ch, eh,
                                     VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT);

      struct cs_builder *vb = &c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder;
      struct fake_event_op ops[FAKE_MAX_EVENT_OPS];
      unsigned n = stream_own_event_ops(c, PANVK_SUBQUEUE_VERTEX_TILER, ops,
                                        ARRAY_SIZE(ops));
      CHECK(n == 1 && !ops[0].is_wait &&
               ops[0].slot == PANVK_SUBQUEUE_VERTEX_TILER &&
               ops[0].value == 0,
            "ResetEvent2 must emit the VT slot reset before draw work");
      const unsigned reset_ip = n ? ops[0].ip : UINT32_MAX;

      c->state.gfx.xfb.offsets = 0x400000;
      panvk_per_arch(CmdBeginTransformFeedbackEXT)(ch, 0, 0, NULL, NULL);
      CHECK(!cs_is_empty(vb), "real VT work must materialize VT");
      const unsigned store_ip =
         stream_first_opcode_ip(vb, MALI_CS_OPCODE_STORE_MULTIPLE);
      CHECK(store_ip != UINT32_MAX && reset_ip < store_ip,
            "VT Reset must precede VT draw work in the VT stream");

      VkDependencyInfo empty_info = {
         .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
      };
      panvk_per_arch(CmdSetEvent2)(ch, eh, &empty_info);

      n = stream_own_event_ops(c, PANVK_SUBQUEUE_VERTEX_TILER, ops,
                               ARRAY_SIZE(ops));
      CHECK(n == 2 && !ops[0].is_wait && !ops[1].is_wait &&
               ops[0].slot == PANVK_SUBQUEUE_VERTEX_TILER &&
               ops[0].value == 0 &&
               ops[1].slot == PANVK_SUBQUEUE_VERTEX_TILER &&
               ops[1].value == 1 && ops[1].ip > store_ip,
            "VT Set must follow VT draw work after the earlier Reset");

      VkMemoryBarrier2 wait_mb = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
         .srcStageMask = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT,
         .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
      };
      VkDependencyInfo wait_info = {
         .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
         .memoryBarrierCount = 1,
         .pMemoryBarriers = &wait_mb,
      };
      panvk_per_arch(CmdWaitEvents2)(ch, 1, &eh, &wait_info);

      struct fake_event_op cops[FAKE_MAX_EVENT_OPS];
      const unsigned cn = stream_own_event_ops(c, PANVK_SUBQUEUE_COMPUTE,
                                               cops, ARRAY_SIZE(cops));
      uint32_t compute_waits = 0;
      for (unsigned i = 0; i < cn; i++) {
         if (cops[i].is_wait) {
            compute_waits |= BITFIELD_BIT(cops[i].slot);
            continue;
         }
         CHECK(cops[i].slot == PANVK_SUBQUEUE_COMPUTE,
               "COMPUTE stream must only write its own event slot");
      }
      CHECK(compute_waits == BITFIELD_BIT(PANVK_SUBQUEUE_VERTEX_TILER),
            "COMPUTE WaitEvents must wait on the VT event slot (got 0x%x)",
            compute_waits);

      /* VT self-waits on its own source slot (baseline self-wait), after its
       * Reset/Set writes; FRAG does not take the COMPUTE-targeted WAIT. */
      struct fake_event_op vops[FAKE_MAX_EVENT_OPS];
      const unsigned vn = stream_own_event_ops(c, PANVK_SUBQUEUE_VERTEX_TILER,
                                               vops, ARRAY_SIZE(vops));
      CHECK(vn == 3 && stream_write_count(vops, vn) == 2 &&
               !vops[0].is_wait && vops[0].value == 0 &&
               !vops[1].is_wait && vops[1].value == 1 &&
               vops[2].is_wait &&
               stream_event_wait_mask(vops, vn) ==
                  BITFIELD_BIT(PANVK_SUBQUEUE_VERTEX_TILER),
            "VT stream must keep its Reset/Set then self-wait its own slot");
      struct fake_event_op fops[FAKE_MAX_EVENT_OPS];
      const unsigned fn = stream_own_event_ops(c, PANVK_SUBQUEUE_FRAGMENT,
                                               fops, ARRAY_SIZE(fops));
      CHECK(fn == 2 && !fops[0].is_wait && fops[0].value == 0 &&
               !fops[1].is_wait && fops[1].value == 1 &&
               stream_event_wait_count(fops, fn) == 0,
            "FRAG stream must contain only its own Reset/Set, no event WAIT");

      fake_destroy(f);
   }

   /* WaitEvents targeting VT emits its WAIT on VT's own stream; COMPUTE keeps
    * only its own Set write and does not take the VT WAIT. */
   {
      struct fake_cmd *f = fake_create(true, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
      struct panvk_cmd_buffer *c = f->c;
      struct fake_event ev;
      VkEvent eh = fake_event_handle(f, &ev);
      VkCommandBuffer ch = fake_cmd_handle(f);
      VkDependencyInfo empty_info = {
         .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
      };

      panvk_per_arch(CmdSetEvent2)(ch, eh, &empty_info);

      VkMemoryBarrier2 wait_mb = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
         .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
         .dstStageMask = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT,
      };
      VkDependencyInfo wait_info = {
         .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
         .memoryBarrierCount = 1,
         .pMemoryBarriers = &wait_mb,
      };
      panvk_per_arch(CmdWaitEvents2)(ch, 1, &eh, &wait_info);

      struct fake_event_op vops[FAKE_MAX_EVENT_OPS];
      const unsigned vn = stream_own_event_ops(c, PANVK_SUBQUEUE_VERTEX_TILER,
                                               vops, ARRAY_SIZE(vops));
      CHECK(stream_event_wait_mask(vops, vn) ==
               BITFIELD_BIT(PANVK_SUBQUEUE_COMPUTE),
            "WaitEvents targeting VT must emit WAIT for COMPUTE on VT stream "
            "(got 0x%x)",
            stream_event_wait_mask(vops, vn));
      /* VT has its own Set + the WAIT (no VT slot write from WaitEvents). */
      CHECK(stream_write_count(vops, vn) == 1 && !vops[0].is_wait &&
               vops[0].slot == PANVK_SUBQUEUE_VERTEX_TILER &&
               vops[0].value == 1,
            "VT stream must keep its own Set before the target WAIT");

      struct fake_event_op cops[FAKE_MAX_EVENT_OPS];
      const unsigned cn = stream_own_event_ops(c, PANVK_SUBQUEUE_COMPUTE,
                                               cops, ARRAY_SIZE(cops));
      /* COMPUTE is the source subqueue: it self-waits on its own slot after
       * its Set write (baseline self-wait), and never takes the VT WAIT. */
      CHECK(cn == 2 && stream_write_count(cops, cn) == 1 &&
               !cops[0].is_wait && cops[0].value == 1 &&
               cops[1].is_wait &&
               stream_event_wait_mask(cops, cn) ==
                  BITFIELD_BIT(PANVK_SUBQUEUE_COMPUTE),
            "COMPUTE must keep its own Set and self-wait, not the VT WAIT");
      struct fake_event_op fops[FAKE_MAX_EVENT_OPS];
      const unsigned fn = stream_own_event_ops(c, PANVK_SUBQUEUE_FRAGMENT,
                                               fops, ARRAY_SIZE(fops));
      CHECK(fn == 1 && !fops[0].is_wait &&
               fops[0].slot == PANVK_SUBQUEUE_FRAGMENT && fops[0].value == 1,
            "FRAG must not take a WAIT targeted at VT");

      fake_destroy(f);
   }
}

static void
test_event_cross_submit_order_real(void)
{
   /* Producer submit: pure compute SetEvent2 emits each slot's write on its
    * owning subqueue stream; nothing is moved onto COMPUTE at End. */
   struct fake_cmd *p = fake_create(true, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
   struct panvk_cmd_buffer *pc = p->c;
   struct fake_event pev;
   VkEvent peh = fake_event_handle(p, &pev);
   VkCommandBuffer pch = fake_cmd_handle(p);
   struct cs_builder *pb = &pc->state.cs[PANVK_SUBQUEUE_COMPUTE].builder;
   cs_move64_to(pb, cs_scratch_reg64(pb, 0), 0x1122334455667788ull);
   VkDependencyInfo empty_info = {
      .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
   };
   panvk_per_arch(CmdSetEvent2)(pch, peh, &empty_info);

   uint32_t slots[PANVK_SUBQUEUE_COUNT] = {0};
   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      struct fake_event_op pops[FAKE_MAX_EVENT_OPS];
      const unsigned pn =
         stream_own_event_ops(pc, i, pops, ARRAY_SIZE(pops));

      CHECK(pn == 1 && !pops[0].is_wait && pops[0].slot == i &&
               pops[0].value == 1,
            "producer SetEvent2 stream %u must only set its own slot", i);
      apply_event_ops(slots, pops, pn);
   }
   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      CHECK(slots[i] == 1,
            "producer submit must set event slot %u before consumer (got %u)",
            i, slots[i]);
   }

   /* Consumer submit (independent cmdbuf): no local graphics work, yet
    * WaitEvents with graphics source stages must keep waiting on all three
    * slots rather than narrowing them away. Only COMPUTE is a target, so
    * VT/FRAG streams stay empty. */
   struct fake_cmd *q = fake_create(true, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
   struct panvk_cmd_buffer *qc = q->c;
   struct fake_event cev;
   VkEvent ceh = fake_event_handle(q, &cev);
   VkCommandBuffer cch = fake_cmd_handle(q);
   VkMemoryBarrier2 wait_mb = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
      .srcStageMask = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT |
                      VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                      VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
      .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
   };
   VkDependencyInfo wait_info = {
      .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
      .memoryBarrierCount = 1,
      .pMemoryBarriers = &wait_mb,
   };
   panvk_per_arch(CmdWaitEvents2)(cch, 1, &ceh, &wait_info);

   struct fake_event_op cops[FAKE_MAX_EVENT_OPS];
   const unsigned cn =
      stream_own_event_ops(qc, PANVK_SUBQUEUE_COMPUTE, cops, ARRAY_SIZE(cops));
   const uint32_t waited = stream_event_wait_mask(cops, cn);
   CHECK(waited == BITFIELD_MASK(PANVK_SUBQUEUE_COUNT),
         "cross-submit WaitEvents must wait on all three source slots "
         "(got 0x%x)",
         waited);
   CHECK(stream_write_count(cops, cn) == 0,
         "WaitEvents must not write any event slot");
   for (unsigned i = 0; i < cn; i++) {
      CHECK(cops[i].is_wait && slots[cops[i].slot] == 1,
            "consumer WAIT on slot %u is not satisfied by producer submit",
            cops[i].slot);
   }
   /* Source subqueues self-wait their own slots (baseline self-wait); only
    * COMPUTE waits on all three source slots. No stream writes any slot. */
   struct fake_event_op vops[FAKE_MAX_EVENT_OPS];
   const unsigned vn =
      stream_own_event_ops(qc, PANVK_SUBQUEUE_VERTEX_TILER, vops,
                           ARRAY_SIZE(vops));
   CHECK(vn == 1 && vops[0].is_wait &&
            stream_event_wait_mask(vops, vn) ==
               BITFIELD_BIT(PANVK_SUBQUEUE_VERTEX_TILER) &&
            stream_write_count(vops, vn) == 0,
         "consumer VT must self-wait its own slot without writing");
   struct fake_event_op fops[FAKE_MAX_EVENT_OPS];
   const unsigned fn =
      stream_own_event_ops(qc, PANVK_SUBQUEUE_FRAGMENT, fops,
                           ARRAY_SIZE(fops));
   CHECK(fn == 1 && fops[0].is_wait &&
            stream_event_wait_mask(fops, fn) ==
               BITFIELD_BIT(PANVK_SUBQUEUE_FRAGMENT) &&
            stream_write_count(fops, fn) == 0,
         "consumer FRAG must self-wait its own slot without writing");

   /* FRAG-targeted WaitEvents must wait for a VT source slot (no tiler
    * scoreboard shortcut for event waits). This is the major-4 regression:
    * without the fix the FRAG stream would be empty and never wait. */
   {
      struct fake_cmd *g = fake_create(true, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
      struct panvk_cmd_buffer *gc = g->c;
      struct fake_event gev;
      VkEvent geh = fake_event_handle(g, &gev);
      VkCommandBuffer gch = fake_cmd_handle(g);
      VkMemoryBarrier2 vt_to_frag_mb = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
         .srcStageMask = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT,
         .dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
      };
      VkDependencyInfo vt_to_frag = {
         .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
         .memoryBarrierCount = 1,
         .pMemoryBarriers = &vt_to_frag_mb,
      };

      panvk_per_arch(CmdWaitEvents2)(gch, 1, &geh, &vt_to_frag);

      struct fake_event_op gops[FAKE_MAX_EVENT_OPS];
      const unsigned gn = stream_own_event_ops(gc, PANVK_SUBQUEUE_FRAGMENT,
                                               gops, ARRAY_SIZE(gops));
      CHECK(stream_event_wait_mask(gops, gn) &
               BITFIELD_BIT(PANVK_SUBQUEUE_VERTEX_TILER),
            "FRAG WaitEvents must wait on the VT event slot (got 0x%x)",
            stream_event_wait_mask(gops, gn));
      CHECK(stream_write_count(gops, gn) == 0,
            "FRAG WaitEvents must not write any event slot");
      struct fake_event_op gvops[FAKE_MAX_EVENT_OPS];
      const unsigned gvn = stream_own_event_ops(gc, PANVK_SUBQUEUE_VERTEX_TILER,
                                                gvops, ARRAY_SIZE(gvops));
      CHECK(gvn == 1 && gvops[0].is_wait &&
               stream_event_wait_mask(gvops, gvn) ==
                  BITFIELD_BIT(PANVK_SUBQUEUE_VERTEX_TILER) &&
               stream_write_count(gvops, gvn) == 0,
            "VT source must self-wait its own slot for the FRAG wait");
      CHECK(cs_is_empty(&gc->state.cs[PANVK_SUBQUEUE_COMPUTE].builder),
            "FRAG-targeted WaitEvents must not build COMPUTE stream");

      fake_destroy(g);
   }

   /* A later submit resets the event: each subqueue clears only its own slot
    * on its own stream (no COMPUTE fallback writing VT/FRAG slots). */
   struct fake_cmd *r = fake_create(true, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
   struct panvk_cmd_buffer *rc = r->c;
   struct fake_event rev;
   VkEvent reh = fake_event_handle(r, &rev);
   VkCommandBuffer rch = fake_cmd_handle(r);
   struct cs_builder *rb = &rc->state.cs[PANVK_SUBQUEUE_COMPUTE].builder;
   cs_move64_to(rb, cs_scratch_reg64(rb, 0), 0x1122334455667788ull);
   panvk_per_arch(CmdResetEvent2)(rch, reh,
                                  VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
   uint32_t reset_slots[PANVK_SUBQUEUE_COUNT] = {1, 1, 1};
   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      struct fake_event_op rops[FAKE_MAX_EVENT_OPS];
      const unsigned rn =
         stream_own_event_ops(rc, i, rops, ARRAY_SIZE(rops));

      CHECK(rn == 1 && !rops[0].is_wait && rops[0].slot == i &&
               rops[0].value == 0,
            "later submit ResetEvent must clear slot %u on its own stream", i);
      apply_event_ops(reset_slots, rops, rn);
   }
   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      CHECK(reset_slots[i] == 0,
            "later submit ResetEvent must clear slot %u (got %u)", i,
            reset_slots[i]);
   }

   /* Same-cmdbuf SetEvent2 followed by WaitEvents whose source stages include
    * all three slots: the COMPUTE Set is ordered before the WAIT on the
    * COMPUTE stream; VT/FRAG emit their own Sets on their own streams and
    * never carry the COMPUTE WAIT, so there is no deadlock and no cross-write. */
   {
      struct fake_cmd *w = fake_create(true, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
      struct panvk_cmd_buffer *wc = w->c;
      struct fake_event wev;
      VkEvent weh = fake_event_handle(w, &wev);
      VkCommandBuffer wch = fake_cmd_handle(w);
      VkDependencyInfo empty_info2 = {
         .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
      };
      panvk_per_arch(CmdSetEvent2)(wch, weh, &empty_info2);

      VkMemoryBarrier2 mb = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
         .srcStageMask = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT |
                         VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                         VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
         .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
      };
      VkDependencyInfo info = {
         .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
         .memoryBarrierCount = 1,
         .pMemoryBarriers = &mb,
      };
      panvk_per_arch(CmdWaitEvents2)(wch, 1, &weh, &info);

      struct fake_event_op wops[FAKE_MAX_EVENT_OPS];
      const unsigned wn = stream_own_event_ops(wc, PANVK_SUBQUEUE_COMPUTE,
                                               wops, ARRAY_SIZE(wops));
      int compute_set_idx = -1;
      for (unsigned i = 0; i < wn; i++) {
         if (!wops[i].is_wait) {
            CHECK(wops[i].slot == PANVK_SUBQUEUE_COMPUTE,
                  "COMPUTE stream must only write its own event slot");
            compute_set_idx = (int)i;
            continue;
         }
         if (wops[i].slot == PANVK_SUBQUEUE_COMPUTE) {
            CHECK(compute_set_idx >= 0 && compute_set_idx < (int)i,
                  "COMPUTE slot write must precede its WAIT on COMPUTE stream");
         }
      }
      CHECK(stream_event_wait_mask(wops, wn) ==
               BITFIELD_MASK(PANVK_SUBQUEUE_COUNT),
            "same-cmdbuf WaitEvents must wait on all source slots (got 0x%x)",
            stream_event_wait_mask(wops, wn));
      CHECK(stream_write_count(wops, wn) == 1 && !wops[0].is_wait &&
               wops[0].slot == PANVK_SUBQUEUE_COMPUTE && wops[0].value == 1,
            "same-cmdbuf COMPUTE stream must only write its own Set slot");

      struct fake_event_op vops[FAKE_MAX_EVENT_OPS];
      const unsigned vn = stream_own_event_ops(wc, PANVK_SUBQUEUE_VERTEX_TILER,
                                               vops, ARRAY_SIZE(vops));
      CHECK(vn == 2 && stream_write_count(vops, vn) == 1 &&
               !vops[0].is_wait &&
               vops[0].slot == PANVK_SUBQUEUE_VERTEX_TILER &&
               vops[0].value == 1 && vops[1].is_wait &&
               stream_event_wait_mask(vops, vn) ==
                  BITFIELD_BIT(PANVK_SUBQUEUE_VERTEX_TILER),
            "same-cmdbuf VT stream must keep its own Set then self-wait, "
            "never the COMPUTE WAIT");
      struct fake_event_op fops[FAKE_MAX_EVENT_OPS];
      const unsigned fn = stream_own_event_ops(wc, PANVK_SUBQUEUE_FRAGMENT,
                                               fops, ARRAY_SIZE(fops));
      CHECK(fn == 2 && stream_write_count(fops, fn) == 1 &&
               !fops[0].is_wait &&
               fops[0].slot == PANVK_SUBQUEUE_FRAGMENT &&
               fops[0].value == 1 && fops[1].is_wait &&
               stream_event_wait_mask(fops, fn) ==
                  BITFIELD_BIT(PANVK_SUBQUEUE_FRAGMENT),
            "same-cmdbuf FRAG stream must keep its own Set then self-wait, "
            "never the COMPUTE WAIT");

      fake_destroy(w);
   }

   fake_destroy(p);
   fake_destroy(q);
   fake_destroy(r);
}

/* Abstract view of one subqueue stream for the event reset deadlock check:
 * event slot waits/writes and the barrier's progress adds/waits, in stream
 * order. */
enum abs_op_kind {
   ABS_EV_WAIT,  /* SYNC_WAIT32 on an event slot: passes when slot > value */
   ABS_EV_SET,   /* SYNC_SET32 on an event slot */
   ABS_P_ADD,    /* SYNC_ADD64 on this subqueue's progress syncobj */
   ABS_P_WAIT,   /* SYNC_WAIT64 on subqueue j's progress: j's adds >= target */
};

struct abs_op {
   enum abs_op_kind kind;
   uint32_t idx;     /* event slot, or progress subqueue */
   uint64_t value;   /* compared/written value, or relative progress target */
};

#define ABS_MAX_OPS 64

/* Decode the subset of instructions the event and barrier paths emit. The
 * progress syncobj address comes from LOAD_MULTIPLE (subqueue context ->
 * syncobjs) into scratch d0 plus ADD_IMMEDIATE64 by j * sizeof(sync64); the
 * wait target is ADD_IMMEDIATE64 progress_seqno(j) + relative_sync_point into
 * scratch d2. The event slot address is a MOVE48 into scratch d0. */
static unsigned
stream_abs_ops(struct cs_builder *b, uint64_t ev_base, struct abs_op *ops,
               unsigned max_ops, bool *unknown)
{
   const uint32_t words =
      (b->cur_chunk.buffer.cpu == b->root_chunk.buffer.cpu)
         ? b->cur_chunk.pos
         : b->root_chunk.size;
   const uint64_t *code =
      (b->cur_chunk.buffer.cpu == b->root_chunk.buffer.cpu)
         ? b->cur_chunk.buffer.cpu
         : b->root_chunk.buffer.cpu;
   const uint32_t d0 = PANVK_CS_REG_SCRATCH_START;
   const uint32_t d2 = PANVK_CS_REG_SCRATCH_START + 2;
   enum { ADDR_NONE, ADDR_EVENT, ADDR_PROGRESS } addr_kind = ADDR_NONE;
   uint64_t addr = 0;
   uint32_t move32_val = 0;
   int wait_sq = -1;
   uint64_t wait_rel = 0;
   unsigned n = 0;

   *unknown = false;
   for (uint32_t ip = 0; ip < words; ip++) {
      pan_cast_and_unpack(&code[ip], CS_BASE, base);
      struct abs_op op = {0};
      bool emit = false;

      switch (base.opcode) {
      case MALI_CS_OPCODE_MOVE48: {
         pan_cast_and_unpack(&code[ip], CS_MOVE48, instr);
         if (instr.destination == d0) {
            addr_kind = ADDR_EVENT;
            addr = instr.immediate;
         }
         break;
      }
      case MALI_CS_OPCODE_MOVE32: {
         pan_cast_and_unpack(&code[ip], CS_MOVE32, instr);
         if (instr.destination == d2)
            move32_val = instr.immediate;
         break;
      }
      case MALI_CS_OPCODE_LOAD_MULTIPLE: {
         pan_cast_and_unpack(&code[ip], CS_LOAD_MULTIPLE, instr);
         if (instr.base_register == d0 &&
             instr.address == PANVK_CS_REG_SUBQUEUE_CTX_START &&
             instr.offset ==
                offsetof(struct panvk_cs_subqueue_context, syncobjs)) {
            addr_kind = ADDR_PROGRESS;
            addr = 0;
         } else if (instr.base_register <= d0 + 1 &&
                    instr.base_register + util_last_bit(instr.mask) > d0) {
            addr_kind = ADDR_NONE;
         }
         break;
      }
      case MALI_CS_OPCODE_ADD_IMMEDIATE64: {
         pan_cast_and_unpack(&code[ip], CS_ADD_IMM64, instr);
         if (instr.destination == d0 && instr.source == d0 &&
             addr_kind == ADDR_PROGRESS) {
            addr += instr.immediate;
         } else if (instr.destination == d2 &&
                    instr.source >= PANVK_CS_REG_PROGRESS_SEQNO_START &&
                    instr.source < PANVK_CS_REG_PROGRESS_SEQNO_START +
                                      2 * PANVK_SUBQUEUE_COUNT) {
            wait_sq = (int)(instr.source - PANVK_CS_REG_PROGRESS_SEQNO_START) / 2;
            wait_rel = (uint64_t)instr.immediate;
         }
         break;
      }
      case MALI_CS_OPCODE_SYNC_ADD64:
         if (addr_kind == ADDR_PROGRESS) {
            op = (struct abs_op){ABS_P_ADD,
                                 (uint32_t)(addr / sizeof(struct panvk_cs_sync64)),
                                 0};
            emit = true;
         }
         break;
      case MALI_CS_OPCODE_SYNC_WAIT64:
         if (addr_kind == ADDR_PROGRESS && wait_sq >= 0) {
            op = (struct abs_op){ABS_P_WAIT,
                                 (uint32_t)(addr / sizeof(struct panvk_cs_sync64)),
                                 wait_rel};
            emit = (int)op.idx == wait_sq;
            *unknown |= !emit;
         }
         break;
      case MALI_CS_OPCODE_SYNC_SET32:
      case MALI_CS_OPCODE_SYNC_WAIT32:
         if (addr_kind == ADDR_EVENT && addr >= ev_base &&
             addr < ev_base + PANVK_SUBQUEUE_COUNT * sizeof(struct panvk_cs_sync32)) {
            op = (struct abs_op){
               base.opcode == MALI_CS_OPCODE_SYNC_WAIT32 ? ABS_EV_WAIT : ABS_EV_SET,
               (uint32_t)((addr - ev_base) / sizeof(struct panvk_cs_sync32)),
               move32_val};
            emit = true;
         } else {
            *unknown = true;
         }
         break;
      default:
         break;
      }

      if (emit) {
         if (n == max_ops) {
            *unknown = true;
            return n;
         }
         ops[n++] = op;
      }
   }

   return n;
}

/* Worst-case scheduling for one priority order: the highest-priority stream
 * that can make progress runs as far as it can, then scheduling restarts from
 * the top. Returns false on deadlock with the blocked op of every stream in
 * why. Event slots start set (the event was signaled by an earlier command
 * buffer). */
static bool
abs_run(struct abs_op ops[PANVK_SUBQUEUE_COUNT][ABS_MAX_OPS],
        const unsigned n[PANVK_SUBQUEUE_COUNT],
        const uint32_t order[PANVK_SUBQUEUE_COUNT], char *why, size_t why_sz)
{
   unsigned ip[PANVK_SUBQUEUE_COUNT] = {0};
   uint64_t slots[PANVK_SUBQUEUE_COUNT] = {1, 1, 1};
   uint64_t adds[PANVK_SUBQUEUE_COUNT] = {0};

   for (;;) {
      bool progressed = false;

      for (uint32_t k = 0; k < PANVK_SUBQUEUE_COUNT && !progressed; k++) {
         const uint32_t s = order[k];

         while (ip[s] < n[s]) {
            const struct abs_op *op = &ops[s][ip[s]];

            if (op->kind == ABS_EV_WAIT && !(slots[op->idx] > op->value))
               break;
            if (op->kind == ABS_P_WAIT && adds[op->idx] < op->value)
               break;
            if (op->kind == ABS_EV_SET)
               slots[op->idx] = op->value;
            if (op->kind == ABS_P_ADD)
               adds[s]++;
            ip[s]++;
            progressed = true;
         }
      }

      bool done = true;
      for (uint32_t s = 0; s < PANVK_SUBQUEUE_COUNT; s++)
         done &= ip[s] == n[s];
      if (done)
         return true;

      if (!progressed) {
         size_t off = 0;
         for (uint32_t s = 0; s < PANVK_SUBQUEUE_COUNT && off < why_sz; s++) {
            if (ip[s] == n[s])
               continue;
            const struct abs_op *op = &ops[s][ip[s]];
            off += snprintf(why + off, why_sz - off,
                            " subqueue %u blocked at op %u (%s idx %u value %" PRIu64
                            ", slots %" PRIu64 "/%" PRIu64 "/%" PRIu64 ");",
                            s, ip[s],
                            op->kind == ABS_EV_WAIT ? "event wait" : "progress wait",
                            op->idx, op->value, slots[0], slots[1], slots[2]);
         }
         return false;
      }
   }
}

static void
test_event_reset_after_wait_real(void)
{
   /* The UE split-barrier tail that hung Satisfactory on Vulkan:
    *   vkCmdWaitEvents2(E, src=VERTEX_INPUT, dst=FS|CS|TS|MS)
    *   vkCmdResetEvent(E, ALL_COMMANDS)
    * in one command buffer, with E set by an earlier one. FRAG and COMPUTE
    * wait on E's VT slot; the reset must not clear any slot before every
    * other subqueue has passed its wait. Before the fix VT cleared its slot
    * right after its own wait, FRAG/COMPUTE stayed in SYNC_WAIT32 and the job
    * timed out. Every priority order must finish. */
   const uint32_t orders[6][PANVK_SUBQUEUE_COUNT] = {
      {0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0},
   };
   struct fake_cmd *f = fake_create(true, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
   struct panvk_cmd_buffer *c = f->c;
   struct fake_event ev;
   VkEvent eh = fake_event_handle(f, &ev);
   VkCommandBuffer ch = fake_cmd_handle(f);
   const VkMemoryBarrier2 mb = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
      .srcStageMask = VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT,
      .dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                      VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                      VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT |
                      VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT,
   };
   const VkDependencyInfo info = {
      .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
      .memoryBarrierCount = 1,
      .pMemoryBarriers = &mb,
   };

   panvk_per_arch(CmdWaitEvents2)(ch, 1, &eh, &info);
   panvk_per_arch(CmdResetEvent2)(ch, eh, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);

   struct abs_op ops[PANVK_SUBQUEUE_COUNT][ABS_MAX_OPS];
   unsigned n[PANVK_SUBQUEUE_COUNT];
   for (uint32_t s = 0; s < PANVK_SUBQUEUE_COUNT; s++) {
      bool unknown = false;
      n[s] = stream_abs_ops(panvk_get_cs_builder(c, s), 0x300000, ops[s],
                            ABS_MAX_OPS, &unknown);
      CHECK(!unknown, "subqueue %u: undecodable sync op in the stream", s);

      unsigned ev_writes = 0;
      for (unsigned i = 0; i < n[s]; i++) {
         if (ops[s][i].kind == ABS_EV_SET) {
            CHECK(ops[s][i].idx == s && ops[s][i].value == 0,
                  "subqueue %u must only clear its own slot (slot %u value %"
                  PRIu64 ")", s, ops[s][i].idx, ops[s][i].value);
            ev_writes++;
         }
         if (ops[s][i].kind == ABS_P_ADD)
            CHECK(ops[s][i].idx == s,
                  "subqueue %u must only add to its own progress (got %u)", s,
                  ops[s][i].idx);
      }
      CHECK(ev_writes == 1, "subqueue %u must clear its slot once (got %u)", s,
            ev_writes);
   }
   CHECK(n[PANVK_SUBQUEUE_FRAGMENT] > 0 && ops[PANVK_SUBQUEUE_FRAGMENT][0].kind ==
            ABS_EV_WAIT &&
            ops[PANVK_SUBQUEUE_FRAGMENT][0].idx == PANVK_SUBQUEUE_VERTEX_TILER,
         "FRAG must first wait on the event's VT slot");
   CHECK(n[PANVK_SUBQUEUE_COMPUTE] > 0 && ops[PANVK_SUBQUEUE_COMPUTE][0].kind ==
            ABS_EV_WAIT &&
            ops[PANVK_SUBQUEUE_COMPUTE][0].idx == PANVK_SUBQUEUE_VERTEX_TILER,
         "COMPUTE must first wait on the event's VT slot");

   for (unsigned o = 0; o < ARRAY_SIZE(orders); o++) {
      char why[512] = "";
      const bool ok = abs_run(ops, n, orders[o], why, sizeof(why));
      CHECK(ok, "order %u/%u/%u deadlocks:%s", orders[o][0], orders[o][1],
            orders[o][2], why);
   }

   fake_destroy(f);

   /* Same shape across command buffers: the wait was recorded earlier and
    * this command buffer only resets. VT/FRAG are empty here; the reset must
    * still make every subqueue wait for the others (their streams run after
    * their earlier work, where the waits are). */
   struct fake_cmd *r = fake_create(true, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
   struct fake_event rev;
   VkEvent reh = fake_event_handle(r, &rev);
   panvk_per_arch(CmdResetEvent2)(fake_cmd_handle(r), reh,
                                  VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
   for (uint32_t s = 0; s < PANVK_SUBQUEUE_COUNT; s++) {
      struct abs_op rops[ABS_MAX_OPS];
      bool unknown = false;
      const unsigned rn = stream_abs_ops(panvk_get_cs_builder(r->c, s), 0x300000,
                                         rops, ABS_MAX_OPS, &unknown);
      uint32_t waited = 0;
      int clear_at = -1;

      for (unsigned i = 0; i < rn; i++) {
         if (rops[i].kind == ABS_P_WAIT && clear_at < 0)
            waited |= BITFIELD_BIT(rops[i].idx);
         if (rops[i].kind == ABS_EV_SET)
            clear_at = (int)i;
      }
      CHECK(!unknown && clear_at >= 0,
            "cross-cmdbuf reset: subqueue %u must clear its slot", s);
      CHECK(waited == (SQ_ALL & ~SQ_BIT(s)),
            "cross-cmdbuf reset: subqueue %u must wait for the other two "
            "subqueues before clearing its slot (waited 0x%x)", s, waited);
   }
   fake_destroy(r);
}

static void
test_mesh_xfb_gs_entry_flush_real(void)
{
   /* Mesh draw entry with no shader bound still goes through the production
    * flush at entry: with pending barrier it materializes VT/FRAG; without
    * pending barrier both stay empty. */
   {
      struct fake_cmd *f1 = fake_create(true, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
      struct panvk_cmd_buffer *c1 = f1->c;
      trigger_deferred_barrier(c1);
      panvk_per_arch(CmdDrawMeshTasksEXT)(fake_cmd_handle(f1), 1, 1, 1);
      CHECK(!cs_is_empty(&c1->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder),
            "CmdDrawMeshTasksEXT must flush pending VT barrier");
      CHECK(!cs_is_empty(&c1->state.cs[PANVK_SUBQUEUE_FRAGMENT].builder),
            "CmdDrawMeshTasksEXT must flush pending FRAG barrier");
      CHECK(c1->state.cs[PANVK_SUBQUEUE_VERTEX_TILER]
               .pending_wait_subqueue_mask == 0,
            "mesh entry flush must clear VT pending wait");
      fake_destroy(f1);

      struct fake_cmd *f2 = fake_create(true, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
      struct panvk_cmd_buffer *c2 = f2->c;
      panvk_per_arch(CmdDrawMeshTasksEXT)(fake_cmd_handle(f2), 1, 1, 1);
      CHECK(cs_is_empty(&c2->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder),
            "mesh draw without pending sync must keep VT empty");
      CHECK(cs_is_empty(&c2->state.cs[PANVK_SUBQUEUE_FRAGMENT].builder),
            "mesh draw without pending sync must keep FRAG empty");
      fake_destroy(f2);
   }

   /* Real CmdBeginTransformFeedbackEXT: pending VT barrier must be emitted
    * before the XFB counter store stream. Compare against a clean recording:
    * the pending recording must be strictly longer and end with the same
    * instructions as the clean recording. */
   {
      struct fake_cmd *clean = fake_create(true, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
      clean->c->state.gfx.xfb.offsets = 0x400000;
      panvk_per_arch(CmdBeginTransformFeedbackEXT)(fake_cmd_handle(clean), 0, 0,
                                                   NULL, NULL);
      struct cs_builder *cb = &clean->c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER]
                                  .builder;
      cs_end(cb);
      const unsigned clean_words = cb->root_chunk.size;
      uint64_t clean_copy[FAKE_CODE_WORDS];
      memcpy(clean_copy, clean->code[PANVK_SUBQUEUE_VERTEX_TILER],
             clean_words * sizeof(uint64_t));

      struct fake_cmd *pend = fake_create(true, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
      struct panvk_cmd_buffer *cp = pend->c;
      cp->state.gfx.xfb.offsets = 0x400000;
      trigger_deferred_barrier(cp);
      panvk_per_arch(CmdBeginTransformFeedbackEXT)(fake_cmd_handle(pend), 0, 0,
                                                   NULL, NULL);
      struct cs_builder *pb = &cp->state.cs[PANVK_SUBQUEUE_VERTEX_TILER]
                                  .builder;
      cs_end(pb);
      const unsigned pend_words = pb->root_chunk.size;
      CHECK(pend_words > clean_words,
            "XFB begin entry must prepend the pending VT barrier (%u vs %u)",
            pend_words, clean_words);
      if (pend_words > clean_words) {
         CHECK(memcmp(pend->code[PANVK_SUBQUEUE_VERTEX_TILER] +
                         (pend_words - clean_words),
                      clean_copy, clean_words * sizeof(uint64_t)) == 0,
               "XFB counter stores must follow the flushed barrier in order");
      }
      CHECK(cp->state.cs[PANVK_SUBQUEUE_VERTEX_TILER]
               .pending_wait_subqueue_mask == 0,
            "XFB begin flush must clear VT pending wait");
      fake_destroy(clean);
      fake_destroy(pend);
   }

   /* Real cmd_gs_compute_barrier: positive with pending+unsynced, negative
    * with unsynced=false leaves pending sync untouched. */
   {
      struct fake_cmd *f = fake_create(true, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
      struct panvk_cmd_buffer *c = f->c;
      c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].gs_compute_unsynced = false;
      trigger_deferred_barrier(c);
      panvk_per_arch(cmd_gs_compute_barrier)(c);
      CHECK(cs_is_empty(&c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder),
            "gs_compute_barrier must no-op when not unsynced");
      CHECK(c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER]
               .pending_wait_subqueue_mask != 0,
            "no-op gs_compute_barrier must leave pending wait intact");

      c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].gs_compute_unsynced = true;
      panvk_per_arch(cmd_gs_compute_barrier)(c);
      CHECK(!cs_is_empty(&c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder),
            "gs_compute_barrier must flush pending VT barrier");
      CHECK(c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER]
               .pending_wait_subqueue_mask == 0,
            "gs_compute_barrier flush must clear pending wait");
      CHECK(!c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].gs_compute_unsynced,
            "gs_compute_barrier must clear the unsynced flag");
      fake_destroy(f);
   }
}

static void
test_secondary_progress_propagation_real(void)
{
   struct fake_cmd *prim = fake_create(false, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
   struct fake_cmd *sec = fake_create(false, VK_COMMAND_BUFFER_LEVEL_SECONDARY);

   /* Secondary records pure-compute work with one dispatch sync add and runs
    * the real End-style sync flush; then the primary executes it through the
    * real CmdExecuteCommands. */
   struct cs_builder *sb = &sec->c->state.cs[PANVK_SUBQUEUE_COMPUTE].builder;
   cs_move64_to(sb, cs_scratch_reg64(sb, 0), 0x1122334455667788ull);
   sec->c->state.cs[PANVK_SUBQUEUE_COMPUTE].relative_sync_point = 1;
   sec->c->state.sync_adds_total[PANVK_SUBQUEUE_COMPUTE] = 1;
   panvk_per_arch(cmd_flush_sync_points)(sec->c);
   cs_end(sb);
   CHECK(sec->c->state.sync_adds_total[PANVK_SUBQUEUE_COMPUTE] == 1,
         "secondary sync_adds_total must be 1");

   VkCommandBuffer sec_h = fake_cmd_handle(sec);
   panvk_per_arch(CmdExecuteCommands)(fake_cmd_handle(prim), 1, &sec_h);

   CHECK(prim->c->state.sync_adds_total[PANVK_SUBQUEUE_COMPUTE] == 1,
         "primary must inherit secondary sync_adds_total (got %" PRIu64 ")",
         prim->c->state.sync_adds_total[PANVK_SUBQUEUE_COMPUTE]);
   CHECK(prim->c->state.progress_emitted[PANVK_SUBQUEUE_COMPUTE]
                                    [PANVK_SUBQUEUE_COMPUTE] == 1,
         "primary COMPUTE stream must account the embedded secondary add "
         "(got %" PRIu64 ")",
         prim->c->state.progress_emitted[PANVK_SUBQUEUE_COMPUTE]
                                       [PANVK_SUBQUEUE_COMPUTE]);
   CHECK(prim->c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER]
            .pending_progress_sync[PANVK_SUBQUEUE_COMPUTE] == 1,
         "primary empty VT must inherit the secondary progress deficit");
   CHECK(prim->c->state.cs[PANVK_SUBQUEUE_FRAGMENT]
            .pending_progress_sync[PANVK_SUBQUEUE_COMPUTE] == 1,
         "primary empty FRAG must inherit the secondary progress deficit");

   struct panvk_queue_progress qp;
   panvk_queue_progress_init(&qp);
   panvk_queue_progress_account(&qp, prim->c->state.sync_adds_total,
                                prim->c->state.progress_emitted);
   CHECK(qp.deficit[PANVK_SUBQUEUE_VERTEX_TILER]
                  [PANVK_SUBQUEUE_COMPUTE] == 1 &&
            qp.deficit[PANVK_SUBQUEUE_FRAGMENT]
                     [PANVK_SUBQUEUE_COMPUTE] == 1 &&
            qp.deficit[PANVK_SUBQUEUE_COMPUTE]
                     [PANVK_SUBQUEUE_COMPUTE] == 0,
         "queue ledger after secondary must owe VT/FRAG one step only");

   fake_destroy(sec);
   fake_destroy(prim);
}

/* ------------------------------------------------------------------------- */
/* Real production paths for Blocker 1: drive the actual v10 functions
 * cmd_dispatch_job, dispatch_precomp, flush_tiling and issue_fragment_jobs and
 * check that each logical sync64 add is counted once even though v10 emits
 * one instruction per iter_sb match arm. */

#define REAL_BO_MAX 16u
#define REAL_BO_SIZE 65536u

static struct panvk_offline real_offline;
static struct pan_kmod_vm real_vm;
static struct pan_kmod_bo real_bos[REAL_BO_MAX];
static uint8_t real_bo_bytes[REAL_BO_MAX][REAL_BO_SIZE];
static unsigned real_bo_used;
static uint64_t real_next_va = 0x30000000ull;
static struct panvk_priv_bo real_preload;
static uint8_t real_preload_bytes[REAL_BO_SIZE];

static struct pan_kmod_bo *
real_bo_alloc(struct pan_kmod_dev *dev, struct pan_kmod_vm *exclusive_vm,
              uint64_t size, uint32_t flags, struct pan_kmod_alloc_failure *why)
{
   (void)exclusive_vm;
   (void)why;
   if (size > REAL_BO_SIZE || real_bo_used >= REAL_BO_MAX)
      return NULL;

   const unsigned i = real_bo_used++;
   struct pan_kmod_bo *bo = &real_bos[i];

   memset(bo, 0, sizeof(*bo));
   bo->refcnt = 1000;
   bo->size = size;
   bo->handle = 0x300u + i;
   bo->flags = flags;
   bo->dev = dev;
   bo->user_priv = real_bo_bytes[i];
   memset(real_bo_bytes[i], 0, sizeof(real_bo_bytes[i]));
   return bo;
}

static void
real_bo_free(struct pan_kmod_bo *bo)
{
   (void)bo;
}

static void *
real_bo_mmap(struct pan_kmod_bo *bo, off_t bo_offset, size_t size, int prot,
             int flags, void *host_addr)
{
   (void)prot;
   (void)flags;
   (void)host_addr;
   if (bo->user_priv == NULL || (uint64_t)bo_offset + size > bo->size)
      return MAP_FAILED;
   return (uint8_t *)bo->user_priv + bo_offset;
}

static int
real_flush_bo_map_syncs(struct pan_kmod_dev *dev)
{
   (void)dev;
   return 0;
}

static int
real_vm_bind(struct pan_kmod_vm *vm, enum pan_kmod_vm_op_mode mode,
             struct pan_kmod_vm_op *ops, uint32_t op_count)
{
   (void)vm;
   (void)mode;
   for (uint32_t i = 0; i < op_count; i++) {
      if (ops[i].type == PAN_KMOD_VM_OP_TYPE_MAP &&
          ops[i].va.start == PAN_KMOD_VM_MAP_AUTO_VA) {
         ops[i].va.start = real_next_va;
         real_next_va += ops[i].va.size;
      }
   }
   return 0;
}

static const struct pan_kmod_ops real_kmod_ops = {
   .bo_alloc = real_bo_alloc,
   .bo_free = real_bo_free,
   .bo_mmap = real_bo_mmap,
   .flush_bo_map_syncs = real_flush_bo_map_syncs,
   .vm_bind = real_vm_bind,
};

static void
real_env_init(void)
{
   char err[256];

   if (!panvk_per_arch(offline_init)(&real_offline,
                                     PANVK_OFFLINE_BOARD_GPU_ID,
                                     PANVK_OFFLINE_BOARD_GPU_VARIANT,
                                     PANVK_OFFLINE_BOARD_SHADER_PRESENT, err,
                                     sizeof(err))) {
      CHECK(false, "offline_init failed: %s", err);
      return;
   }

   memset(&real_vm, 0, sizeof(real_vm));
   real_vm.dev = &real_offline.kmod_dev;
   real_vm.flags = PAN_KMOD_VM_FLAG_AUTO_VA;
   real_vm.pgsize_bitmap = PAN_PGSIZE_4K;

   memset(real_bos, 0, sizeof(real_bos));
   real_bo_used = 0;
   real_next_va = 0x30000000ull;

   real_offline.kmod_dev.props.supported_bo_flags =
      PAN_KMOD_BO_FLAG_WB_MMAP | PAN_KMOD_BO_FLAG_GPU_UNCACHED;
   real_offline.kmod_dev.props.max_threads_per_core = 128;
   real_offline.kmod_dev.props.max_tasks_per_core = 1;
   real_offline.kmod_dev.props.max_threads_per_wg = 128;
   real_offline.kmod_dev.props.num_registers_per_core = 256;
   real_offline.kmod_dev.props.max_tls_instance_per_core = 128;
   real_offline.kmod_dev.ops = &real_kmod_ops;
   simple_mtx_init(&real_offline.kmod_dev.handle_to_bo.lock, mtx_plain);
   util_sparse_array_init(&real_offline.kmod_dev.handle_to_bo.array,
                          sizeof(struct pan_kmod_bo *), 512);
   simple_mtx_init(&real_offline.kmod_dev.pending_bo_syncs.lock, mtx_plain);
   util_dynarray_init(&real_offline.kmod_dev.pending_bo_syncs.array, NULL);

   real_offline.dev.kmod.dev = &real_offline.kmod_dev;
   real_offline.dev.kmod.vm = &real_vm;
#ifdef PAN_WDDM
   /* 真设备在 panvk_vX_device.c 里初始化私有 BO 的延迟释放表；这里的设备是手搭
    * 的，补上，否则建 BO 前顺手回收（panvk_priv_bo_retire_flush）会遍历全零的
    * 链表头。 */
   panvk_retire_init(&real_offline.dev.retire);
#endif
   real_offline.pdev.compute_core_mask = 1;
   real_offline.dev.csf.sb.count = 8;
   real_offline.dev.csf.sb.all_mask = 0xff;
   real_offline.dev.csf.sb.iter_count = PANVK_SB_ITER_COUNT;
   real_offline.dev.csf.sb.all_iters_mask =
      BITFIELD_RANGE(PANVK_SB_ITER_START, PANVK_SB_ITER_COUNT);

   memset(&real_preload, 0, sizeof(real_preload));
   real_preload.refcnt = 1000;
   real_preload.dev = &real_offline.dev;
   real_preload.addr.host = real_preload_bytes;
   real_preload.addr.dev = 0x10000;
   list_inithead(&real_preload.node);
   real_offline.dev.printf.bo = &real_preload;
   real_offline.dev.tiler_oom.handlers_bo = &real_preload;
   real_offline.dev.tiler_oom.handler_stride = 64;
}

static struct panvk_cmd_buffer *
real_cmd_create(struct u_trace_context *utctx,
                uint64_t code[PANVK_SUBQUEUE_COUNT][FAKE_CODE_WORDS])
{
   struct panvk_cmd_buffer *c = calloc(1, sizeof(*c));

   c->vk.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   c->vk.base.type = VK_OBJECT_TYPE_COMMAND_BUFFER;
   c->vk.base.device = &real_offline.dev.vk;

   const struct cs_builder_conf conf = {
      .nr_registers = 96,
      .nr_kernel_registers = 4,
      .ls_sb_slot = SB_ID(LS),
   };
   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      const struct cs_buffer buffer = {
         .cpu = code[i],
         .gpu = 0x100000 + i * 0x10000,
         .capacity = FAKE_CODE_WORDS,
      };
      cs_builder_init(&c->state.cs[i].builder, &conf, buffer);
      u_trace_init(&c->utrace.uts[i], utctx);
   }

   const struct panvk_pool_properties props = {
      .create_flags = PAN_KMOD_BO_FLAG_GPU_UNCACHED,
      .slab_size = 16384,
      .label = "test real desc pool",
      .owns_bos = true,
      .needs_locking = true,
      .prealloc = false,
   };
   panvk_pool_init(&c->desc_pool, &real_offline.dev, NULL, NULL, &props);
   return c;
}

static void
real_cmd_destroy(struct panvk_cmd_buffer *c)
{
   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      u_trace_fini(&c->utrace.uts[i]);
      cs_builder_fini(&c->state.cs[i].builder);
   }
   panvk_pool_cleanup(&c->desc_pool);
   free(c);
}

static unsigned
builder_opcode_count(struct cs_builder *b, uint32_t want_opcode)
{
   if (!cs_is_valid(b))
      return 0;

   const uint32_t words =
      (b->cur_chunk.buffer.cpu == b->root_chunk.buffer.cpu)
         ? b->cur_chunk.pos
         : b->root_chunk.size;
   const uint64_t *code =
      (b->cur_chunk.buffer.cpu == b->root_chunk.buffer.cpu)
         ? b->cur_chunk.buffer.cpu
         : b->root_chunk.buffer.cpu;
   unsigned count = 0;

   for (uint32_t ip = 0; ip < words; ip++) {
      pan_cast_and_unpack(&code[ip], CS_BASE, base);
      if (base.opcode == want_opcode)
         count++;
   }
   return count;
}

/* Verify that deferred SYNC_ADD64 / HEAP_OPERATION instructions emitted on v10
 * wait for all iteration scoreboard slots (not a single SB_WAIT_ITER(x) slot)
 * and signal DEFERRED_SYNC without self-waiting. */
static void
check_deferred_all_iters(struct cs_builder *b, uint32_t want_opcode,
                         uint32_t all_iters, const char *label)
{
   CHECK(cs_is_valid(b), "%s: invalid cs_builder", label);
   const uint32_t words =
      (b->cur_chunk.buffer.cpu == b->root_chunk.buffer.cpu)
         ? b->cur_chunk.pos
         : b->root_chunk.size;
   const uint64_t *code =
      (b->cur_chunk.buffer.cpu == b->root_chunk.buffer.cpu)
         ? b->cur_chunk.buffer.cpu
         : b->root_chunk.buffer.cpu;
   unsigned seen = 0;

   for (uint32_t ip = 0; ip < words; ip++) {
      pan_cast_and_unpack(&code[ip], CS_BASE, base);
      if (base.opcode != want_opcode)
         continue;

      uint32_t wait_mask = 0;
      unsigned signal_slot = 0;
      if (want_opcode == MALI_CS_OPCODE_SYNC_ADD64) {
         pan_cast_and_unpack(&code[ip], CS_SYNC_ADD64, ins);
         wait_mask = ins.wait_mask;
         signal_slot = ins.signal_slot;
      } else if (want_opcode == MALI_CS_OPCODE_HEAP_OPERATION) {
         pan_cast_and_unpack(&code[ip], CS_HEAP_OPERATION, ins);
         wait_mask = ins.wait_mask;
         signal_slot = ins.signal_slot;
      } else {
         CHECK(false, "%s: unsupported opcode %u", label, want_opcode);
         return;
      }

      seen++;
      CHECK(wait_mask == all_iters,
            "%s: deferred opcode %u wait_mask=0x%x, want all_iters=0x%x",
            label, want_opcode, wait_mask, all_iters);
      CHECK(signal_slot == SB_ID(DEFERRED_SYNC),
            "%s: deferred opcode %u signal_slot=%u, want DEFERRED_SYNC(%u)",
            label, want_opcode, signal_slot, (unsigned)SB_ID(DEFERRED_SYNC));
      CHECK((wait_mask & BITFIELD_BIT(signal_slot)) == 0,
            "%s: deferred opcode %u self-waits signal_slot=%u (mask=0x%x)",
            label, want_opcode, signal_slot, wait_mask);
   }

   CHECK(seen == 1, "%s: expected 1 deferred opcode %u, got %u",
         label, want_opcode, seen);
}

static struct panvk_shader *
real_fake_compute_shader(void)
{
   struct panvk_shader *shader =
      calloc(1, sizeof(*shader) + sizeof(struct panvk_shader_variant));
   shader->vk.stage = MESA_SHADER_COMPUTE;
   shader->variants[0].info.stage = MESA_SHADER_COMPUTE;
   shader->variants[0].info.work_reg_count = 16;
   shader->variants[0].cs.local_size.x = 1;
   shader->variants[0].cs.local_size.y = 1;
   shader->variants[0].cs.local_size.z = 1;
   return shader;
}

// real_env_init etc. use panvk_per_arch(offline_init) from panvk_offline.h.

void panvk_per_arch(cmd_dispatch_job_for_test)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_dispatch_info *info);
void panvk_per_arch(cmd_flush_tiling_for_test)(struct panvk_cmd_buffer *cmdbuf);
VkResult panvk_per_arch(cmd_issue_fragment_jobs_for_test)(
   struct panvk_cmd_buffer *cmdbuf);

static void
test_blocker1_real_dispatch_paths(void)
{
   real_env_init();

   /* Real cmd_dispatch_job: v10 iter_sb match emits several SYNC_ADD64
    * instructions but one logical add must be accounted once. */
   {
      struct u_trace_context utctx;
      uint64_t code[PANVK_SUBQUEUE_COUNT][FAKE_CODE_WORDS];
      struct panvk_cmd_buffer *c = real_cmd_create(&utctx, code);
      struct panvk_shader *shader = real_fake_compute_shader();
      struct panvk_dispatch_info info = {
         .direct.wg_count = {.x = 1, .y = 1, .z = 1},
      };
      c->state.compute.shader = shader;
      panvk_per_arch(cmd_dispatch_job_for_test)(c, &info);
      struct cs_builder *b =
         &c->state.cs[PANVK_SUBQUEUE_COMPUTE].builder;
      const unsigned emitted =
         builder_opcode_count(b, MALI_CS_OPCODE_SYNC_ADD64);
      CHECK(c->state.sync_adds_total[PANVK_SUBQUEUE_COMPUTE] == 1,
            "cmd_dispatch_job must count one logical COMPUTE sync64_add (got %"
            PRIu64 ")",
            c->state.sync_adds_total[PANVK_SUBQUEUE_COMPUTE]);
      CHECK(c->state.cs[PANVK_SUBQUEUE_COMPUTE].relative_sync_point == 1,
            "cmd_dispatch_job relative sync point must advance once");
      CHECK(emitted >= 1,
            "cmd_dispatch_job must emit its COMPUTE sync64_add instruction");
      CHECK(builder_has_opcode(b, MALI_CS_OPCODE_RUN_COMPUTE),
            "cmd_dispatch_job must emit RUN_COMPUTE");
      check_deferred_all_iters(b, MALI_CS_OPCODE_SYNC_ADD64,
                               real_offline.dev.csf.sb.all_iters_mask,
                               "cmd_dispatch_job");
      free(shader);
      real_cmd_destroy(c);
   }

   /* Real dispatch_precomp with a real precomp cache entry and real desc
    * pool allocation: multiple v10 match-arm SYNC_ADD64 instructions, one
    * logical count. */
   {
      struct u_trace_context utctx;
      uint64_t code[PANVK_SUBQUEUE_COUNT][FAKE_CODE_WORDS];
      struct panvk_cmd_buffer *c = real_cmd_create(&utctx, code);
      struct panvk_shader *shader = real_fake_compute_shader();
      struct panvk_precomp_cache cache;
      memset(&cache, 0, sizeof(cache));
      cache.dev = &real_offline.dev;
      cache.precomp[0] = shader;
      real_offline.dev.precomp_cache = &cache;

      struct panvk_precomp_ctx ctx = {
         .cmdbuf = c,
         .use_vt_stream = false,
      };
      panvk_per_arch(dispatch_precomp)(
         &ctx, panlib_1d(1), PANLIB_BARRIER_CSF_SYNC, 0, NULL, 0);

      struct cs_builder *b =
         &c->state.cs[PANVK_SUBQUEUE_COMPUTE].builder;
      const unsigned emitted =
         builder_opcode_count(b, MALI_CS_OPCODE_SYNC_ADD64);
      CHECK(c->state.sync_adds_total[PANVK_SUBQUEUE_COMPUTE] == 1,
            "dispatch_precomp must count one logical COMPUTE sync64_add (got %"
            PRIu64 ")",
            c->state.sync_adds_total[PANVK_SUBQUEUE_COMPUTE]);
      CHECK(c->state.cs[PANVK_SUBQUEUE_COMPUTE].relative_sync_point == 1,
            "dispatch_precomp relative sync point must advance once");
      CHECK(emitted >= 1,
            "dispatch_precomp must emit its COMPUTE sync64_add instruction");
      CHECK(builder_has_opcode(b, MALI_CS_OPCODE_RUN_COMPUTE),
            "dispatch_precomp must emit RUN_COMPUTE");
      check_deferred_all_iters(b, MALI_CS_OPCODE_SYNC_ADD64,
                               real_offline.dev.csf.sb.all_iters_mask,
                               "dispatch_precomp");
      real_offline.dev.precomp_cache = NULL;
      free(shader);
      real_cmd_destroy(c);
   }

   /* Real flush_tiling on VT. */
   {
      struct u_trace_context utctx;
      uint64_t code[PANVK_SUBQUEUE_COUNT][FAKE_CODE_WORDS];
      struct panvk_cmd_buffer *c = real_cmd_create(&utctx, code);
      c->state.gfx.render.tiler = 1;
      panvk_per_arch(cmd_flush_tiling_for_test)(c);
      struct cs_builder *b =
         &c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder;
      const unsigned emitted =
         builder_opcode_count(b, MALI_CS_OPCODE_SYNC_ADD64);
      CHECK(c->state.sync_adds_total[PANVK_SUBQUEUE_VERTEX_TILER] == 1,
            "flush_tiling must count one logical VT sync64_add (got %" PRIu64
            ")",
            c->state.sync_adds_total[PANVK_SUBQUEUE_VERTEX_TILER]);
      CHECK(c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].relative_sync_point == 1,
            "flush_tiling relative sync point must advance once");
      CHECK(emitted >= 1,
            "flush_tiling must emit its VT sync64_add instruction");
      CHECK(builder_has_opcode(b, MALI_CS_OPCODE_FINISH_TILING),
            "flush_tiling must emit FINISH_TILING");
      check_deferred_all_iters(b, MALI_CS_OPCODE_HEAP_OPERATION,
                               real_offline.dev.csf.sb.all_iters_mask,
                               "flush_tiling vt_end");
      check_deferred_all_iters(b, MALI_CS_OPCODE_SYNC_ADD64,
                               real_offline.dev.csf.sb.all_iters_mask,
                               "flush_tiling sync64_add");
      real_cmd_destroy(c);
   }

   /* Real issue_fragment_jobs on FRAG (no tiling work => td_count 0 but the
    * full entry, OOM context, wait and scoreboard update still run). */
   {
      struct u_trace_context utctx;
      uint64_t code[PANVK_SUBQUEUE_COUNT][FAKE_CODE_WORDS];
      struct panvk_cmd_buffer *c = real_cmd_create(&utctx, code);
      const VkResult res =
         panvk_per_arch(cmd_issue_fragment_jobs_for_test)(c);
      CHECK(res == VK_SUCCESS, "issue_fragment_jobs failed: %d", (int)res);
      struct cs_builder *b =
         &c->state.cs[PANVK_SUBQUEUE_FRAGMENT].builder;
      const unsigned emitted =
         builder_opcode_count(b, MALI_CS_OPCODE_SYNC_ADD64);
      CHECK(c->state.sync_adds_total[PANVK_SUBQUEUE_FRAGMENT] == 1,
            "issue_fragment_jobs must count one logical FRAG sync64_add (got %"
            PRIu64 ")",
            c->state.sync_adds_total[PANVK_SUBQUEUE_FRAGMENT]);
      CHECK(c->state.cs[PANVK_SUBQUEUE_FRAGMENT].relative_sync_point == 1,
            "issue_fragment_jobs relative sync point must advance once");
      CHECK(emitted >= 1,
            "issue_fragment_jobs must emit its FRAG sync64_add instruction");
      CHECK(builder_has_opcode(b, MALI_CS_OPCODE_SYNC_WAIT64),
            "issue_fragment_jobs must wait for tiling progress");
      real_cmd_destroy(c);
   }
}

int
main(void)
{
   test_stage_masks();
   test_cross_cmdbuf_timestamp_masks();
   test_timestamp_slot_emitter_real();
   test_deferred_barrier_flush_real();
   test_three_stream_mode_predicates();
   test_three_stream_mode_barrier_real();
   test_cross_cmdbuf_progress_ledger_real();
   test_event_commands_real();
   test_event_cross_submit_order_real();
   test_event_reset_after_wait_real();
   test_mesh_xfb_gs_entry_flush_real();
   test_secondary_progress_propagation_real();
   test_blocker1_real_dispatch_paths();

   printf("RESULT %s (%d failure(s))\n", failures ? "FAIL" : "PASS", failures);
   return failures ? 1 : 0;
}
