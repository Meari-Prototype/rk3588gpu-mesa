/*
 * Copyright © 2024 Collabora Ltd.
 * Copyright © 2025 Arm Ltd.
 * SPDX-License-Identifier: MIT
 */
#include <stdint.h>
#include "util/os_time.h"
#include "util/u_atomic.h"

#include "cs_builder.h"

#include "vk_enum_defines.h"
#include "vk_log.h"
#include "vk_synchronization.h"

#include "genxml/gen_macros.h"

#include "panvk_acceleration_structure.h"
#include "panvk_buffer.h"
#include "panvk_cmd_alloc.h"
#include "panvk_cmd_buffer.h"
#include "panvk_cmd_gs.h"
#include "panvk_cmd_meta.h"
#include "panvk_cmd_precomp.h"
#include "panvk_cmd_query_ts.h"
#include "panvk_cmd_ts.h"
#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_macros.h"
#include "panvk_query_copy.h"
#include "panvk_query_pool.h"
#include "panvk_queue.h"

static enum panvk_subqueue_id
panvk_subqueue_for_query_pool(struct panvk_query_pool *pool)
{
   VkQueryType type = pool->vk.query_type;

   /* timestamp queries are not handled here , because they may be written
    * from any subqueue */
   switch (type) {
   case VK_QUERY_TYPE_OCCLUSION:
      return PANVK_SUBQUEUE_FRAGMENT;
#if defined(_WIN32)
   case VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR:
      /* rk3588gpu-win：结果状态查询与遮挡查询同款（一个 64 位报告加
       * 一个可用标志），清零与复制都发在遮挡查询同一条流上。报告由视频队列的
       * 工作线程在 CPU 上写，3D 队列这里只搬字与清零。 */
      return PANVK_SUBQUEUE_FRAGMENT;
   case VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR:
      /* rk3588gpu-win：编码反馈查询与结果状态查询同一写法——反馈报告、
       * 结果状态与可用标志由视频队列的工作线程在 CPU 上写，3D 队列这里只搬字与
       * 清零：结果值按 feedback_count 搬，逐条查询的寻址按 query_stride 步进，
       * 带 WITH_STATUS 时另从 status_mem 搬状态字；清零按每条的 reports_per_query
       * 个报告。因此同样发在遮挡查询的流上。 */
      return PANVK_SUBQUEUE_FRAGMENT;
#endif
   case VK_QUERY_TYPE_PRIMITIVES_GENERATED_EXT:
   case VK_QUERY_TYPE_MESH_PRIMITIVES_GENERATED_EXT:
   case VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT:
      /* rk3588gpu-win：流输出查询的两个计数器由 pre-GS 在顶点/分块命令流上
       * 累加；图元生成查询的计数也在这条流上（pre-GS、计数内核或命令流里的
       * 加法）。清零与复制发在同一条流上，与绘制的先后由同一条命令流保证，
       * 复制等的可用位也是这条流置的。
       *
       * rk3588gpu-win：网格图元生成查询的报告由网格主段（RUN_COMPUTE）在这条流上加，
       * 清零、收尾与复制的取法同上。 */
      return PANVK_SUBQUEUE_VERTEX_TILER;
   case VK_QUERY_TYPE_PIPELINE_STATISTICS:
      /* rk3588gpu-win：计数器大多在顶点/分块命令流上写（绘制时的输入装配
       * 与顶点调用用 libpan 内核，计算调用在 cmd_dispatch 里加，见
       * rk3588gpu-win/docs/vulkan/gs-tess-so/pipeline-stats/design.md）。片元调用是片元队列上的
       * 原子加，所以清零、复制仍在顶点/分块流上，含片元调用位的池子的刷缓存与
       * 可用位改到片元流上，排在片元作业之后。
       *
       * rk3588gpu-win：只含 COMPUTE_SHADER_INVOCATIONS_BIT 的池子整条闭环都在计算
       * 子队列上（计数器由 cmd_dispatch 在计算流上发，清零/置可用/复制也在那里），
       * 不凭空建一条 VT 流。 */
      if (panvk_stats_query_is_compute_only(pool->vk.pipeline_statistics))
         return PANVK_SUBQUEUE_COMPUTE;
      return PANVK_SUBQUEUE_VERTEX_TILER;
#if PAN_ARCH >= 10
   case VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR:
   case VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SERIALIZATION_SIZE_KHR:
   case VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SERIALIZATION_BOTTOM_LEVEL_POINTERS_KHR:
   case VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SIZE_KHR:
      /* 加速结构的四种属性：报告由写属性的命令在这条流上从结构头部搬进来
       * （CmdWriteAccelerationStructuresPropertiesKHR，见本文件末尾），清零与
       * 复制发在同一条流上，与写入的先后由命令流的次序保证。 */
      return PANVK_SUBQUEUE_COMPUTE;
#endif
   default:
      UNREACHABLE("Unsupported query type");
   }
}

/* rk3588gpu-win：含片元调用位的统计查询，报告也会被片元流上的原子加写。顶点/
 * 分块流上要改同一块报告之前（Begin 与 Reset 的清零、新查询的计数内核、带等待位
 * 的复制），必须先等片元流上已经记录在案的片元作业写完，否则清零可能被上一次查询
 * 还未完成的原子加盖掉，复制可能读到还没置上的可用位。
 *
 * 跨子队列的次序用同步对象，不用计分板：片元流先等自己的 L/S 与 DEFERRED_SYNC
 * 槽，再把自己的进度号加一；顶点/分块流等这个进度号。等 DEFERRED_SYNC 能覆盖上
 * 一次片元作业：上一次收尾的刷缓存与置可用位也挂在这个槽上，而它们自己等过全部
 * 迭代槽（片元作业的结束信号按迭代槽登记在 FINISH_FRAGMENT 的下一个槽上）。写法
 * 照 finish_queries 里的屏障。
 */
static void
panvk_cmd_wait_fragment_stats_writes(struct panvk_cmd_buffer *cmd)
{
   struct panvk_cs_deps deps = {0};

   deps.dst[PANVK_SUBQUEUE_VERTEX_TILER].wait_subqueue_mask =
      BITFIELD_BIT(PANVK_SUBQUEUE_FRAGMENT);
   deps.src[PANVK_SUBQUEUE_FRAGMENT].wait_sb_mask =
      SB_MASK(LS) | SB_MASK(DEFERRED_SYNC);

   panvk_per_arch(emit_barrier)(cmd, deps);
}

/* 只有含片元调用位的统计查询池在顶点/分块流上要等片元流。 */
static bool
panvk_stats_pool_has_fs_invocations(struct panvk_query_pool *pool)
{
   return pool->vk.query_type == VK_QUERY_TYPE_PIPELINE_STATISTICS &&
          (pool->vk.pipeline_statistics &
           VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT);
}

/* At the API level, a query consists of a status and a result.  Both are
 * uninitialized initially.  There are these query operations:
 *
 *  - Reset op sets the status to unavailable and leaves the result undefined.
 *  - Begin/End pair or Write op sets the status to available and the result
 *    to the final query value.  Because of VK_QUERY_RESULT_PARTIAL_BIT, the
 *    result must hold valid intermediate query values while the query is
 *    active.
 *  - Copy op copies the result and optionally the status to a buffer.
 *
 * All query operations define execution dependencies among themselves when
 * they reference the same queries.  The only exception is the Copy op when
 * VK_QUERY_RESULT_WAIT_BIT is not set.
 *
 * We use a panvk_cs_sync32 to store the status of a query:
 *
 *  - Reset op waits on all prior query operations affecting the query before
 *    setting the seqno to 0 synchronously.
 *  - Begin op does not access the seqno.
 *  - End or Write op sets the seqno to 1 asynchronously.
 *  - Copy op waits on the seqno only when VK_QUERY_RESULT_WAIT_BIT is set.
 *
 * Because Reset op acts as a full barrier, End or Write op knows the seqno is
 * 0 and does not need to wait.
 */

/* Default path for query types that don't need special logic */
static void
reset_queries_batch(struct cs_builder *b, struct cs_index addr,
               struct cs_index zero_regs, uint32_t query_count)
{
   const uint32_t regs_per_query = 2;
   const uint32_t queries_per_batch = zero_regs.size / regs_per_query;
   uint32_t remaining_queries = query_count;

   assert(zero_regs.size > 2 && ALIGN_POT(zero_regs.size, 2) == zero_regs.size);

   if (query_count > queries_per_batch * 4) {
      struct cs_index counter = cs_reg32(b, zero_regs.reg + zero_regs.size - 1);
      struct cs_index new_zero_regs =
         cs_reg_tuple(b, zero_regs.reg, zero_regs.size - 2);
      const uint32_t adjusted_queries_per_batch =
         new_zero_regs.size / regs_per_query;
      uint32_t full_batches = query_count / adjusted_queries_per_batch;

      cs_move32_to(b, counter, full_batches);
      cs_while(b, MALI_CS_CONDITION_GREATER, counter) {
         cs_store(b, new_zero_regs, addr, BITFIELD_MASK(new_zero_regs.size), 0);
         cs_add64(b, addr, addr, new_zero_regs.size * sizeof(uint32_t));
         cs_add32(b, counter, counter, -1);
      }

      remaining_queries =
         query_count - (full_batches * adjusted_queries_per_batch);
   }

   for (uint32_t i = 0; i < remaining_queries; i += queries_per_batch) {
      struct cs_index new_zero_regs = cs_reg_tuple(
         b, zero_regs.reg,
         MIN2(remaining_queries - i, queries_per_batch) * regs_per_query);

      /* rk3588gpu-win：每条查询占 regs_per_query 个字（两个 32 位字 = 8 字节），
       * 偏移必须按字算；此前漏乘 regs_per_query，9 条以上的后段写到前面去了，
       * 第 9 条起残留旧状态。 */
      cs_store(b, new_zero_regs, addr, BITFIELD_MASK(new_zero_regs.size),
               i * regs_per_query * sizeof(uint32_t));
   }
}

/* rk3588gpu-win：多报告查询（流输出查询每条两个报告，管线统计每条 1～11
 * 个）按每条 reports 个报告清零。reset_queries_batch 按每条一个报告写，不能用。
 */
static void
reset_multi_report_queries(struct cs_builder *b, struct panvk_query_pool *pool,
                           uint32_t first_query, uint32_t query_count)
{
   const uint32_t reports = pool->reports_per_query;
   const uint32_t reports_per_store = 4;
   struct cs_index addr = cs_scratch_reg64(b, 8);
   struct cs_index zeros = cs_scratch_reg_tuple(b, 0, reports_per_store * 2);
   struct cs_index counter = cs_scratch_reg32(b, 10);

   for (unsigned i = 0; i < zeros.size; i++)
      cs_move32_to(b, cs_scratch_reg32(b, i), 0);

   cs_move64_to(b, addr, panvk_query_report_dev_addr(pool, first_query));
   cs_move32_to(b, counter, query_count);
   cs_while(b, MALI_CS_CONDITION_GREATER, counter) {
      for (uint32_t done = 0; done < reports;
           done += MIN2(reports - done, reports_per_store)) {
         struct cs_index store_src = cs_reg_tuple(
            b, zeros.reg,
            MIN2(reports - done, reports_per_store) *
               (sizeof(struct panvk_query_report) / sizeof(uint32_t)));

         cs_store(b, store_src, addr, BITFIELD_MASK(store_src.size),
                  done * sizeof(struct panvk_query_report));
      }

      cs_add64(b, addr, addr, reports * sizeof(struct panvk_query_report));
      cs_add32(b, counter, counter, -1);
   }
}

static void
panvk_cmd_reset_queries(struct panvk_cmd_buffer *cmd,
                        struct panvk_query_pool *pool, uint32_t first_query,
                        uint32_t query_count)
{
   enum panvk_subqueue_id subqueue =
      panvk_subqueue_for_query_pool(pool);
   struct cs_builder *b = panvk_get_cs_builder(cmd, subqueue);

   /* rk3588gpu-win：含片元调用位的统计查询，报告也会被片元流写；先等片元流上
    * 已有的写完成再清零。 */
   if (panvk_stats_pool_has_fs_invocations(pool))
      panvk_cmd_wait_fragment_stats_writes(cmd);

   /* 上面那道等待可能被推迟进空流；清零本身是真实工作，先冲刷。 */
   panvk_per_arch(cmd_flush_pending_sync)(cmd, subqueue);
   b = panvk_get_cs_builder(cmd, subqueue);

   /* Wait on deferred sync to ensure all prior query operations have
    * completed
    */
   cs_wait_slot(b, SB_ID(DEFERRED_SYNC));

   struct cs_index addr = cs_scratch_reg64(b, 16);
   struct cs_index zero_regs = cs_scratch_reg_tuple(b, 0, 16);

   for (uint32_t i = 0; i < zero_regs.size; i += 2)
      cs_move64_to(b, cs_scratch_reg64(b, i), 0);

   /* Zero all query syncobj so it reports non-available. We don't use
    * cs_sync32_set() because no-one is waiting on this syncobj with
    * cs_sync32_wait(). The only reason we use a syncobj is so we can
    * defer the signalling in the issue_fragmnent_jobs() path. */
   cs_move64_to(b, addr, panvk_query_available_dev_addr(pool, first_query));
   reset_queries_batch(b, addr, zero_regs, query_count);

   /* rk3588gpu-win：编码反馈查询的结果状态另存在 status_mem（每条一个报告），
    * 复位时与可用标志、反馈报告一起清零，避免池复用留下上一条查询的状态。
    * 放在 reset_multi_report_queries 之前：它会改写暂存寄存器 0..10，清零要用的
    * zero_regs 此时还保持全 0。 */
   if (pool->vk.query_type == VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR) {
      cs_move64_to(b, addr, panvk_query_status_dev_addr(pool, first_query));
      reset_queries_batch(b, addr, zero_regs, query_count);
   }

   cs_move64_to(b, addr, panvk_query_report_dev_addr(pool, first_query));
   if (pool->vk.query_type == VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT ||
       pool->vk.query_type == VK_QUERY_TYPE_PIPELINE_STATISTICS ||
       /* rk3588gpu-win：编码反馈查询每条 1～3 个报告（启用的反馈位），
        * 按每条的报告个数清零，与管线统计同一写法。 */
       pool->vk.query_type == VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR)
      reset_multi_report_queries(b, pool, first_query, query_count);
   else
      reset_queries_batch(b, addr, zero_regs, query_count);

   /* reset_queries_batch() only does the stores, we need to flush those explicitly
    * here. */
   cs_flush_stores(b);

   /* We flush the caches to make the new value visible to the CPU. */
   struct cs_index flush_id = cs_scratch_reg32(b, 0);

   cs_flush_caches(b, MALI_CS_FLUSH_MODE_CLEAN, MALI_CS_FLUSH_MODE_CLEAN,
                   MALI_CS_OTHER_FLUSH_MODE_NONE, flush_id,
                   cs_defer(SB_IMM_MASK, SB_ID(IMM_FLUSH)));
   cs_wait_slot(b, SB_ID(IMM_FLUSH));
}

/* 把一条结果的 reports 个报告读进 values，每个报告占 word_regs 个寄存器。32 位
 * 结果只读报告的低 32 位。first_report 是这条结果的第一个报告相对 res_addr 的
 * 报告号。 */
static void
load_result_values(struct cs_builder *b, struct cs_index values,
                   struct cs_index res_addr, uint32_t first_report,
                   uint32_t reports, uint32_t word_regs)
{
   for (uint32_t j = 0; j < reports; j++) {
      struct cs_index res =
         cs_reg_tuple(b, values.reg + (j * word_regs), word_regs);

      cs_load_to(b, res, res_addr, BITFIELD_MASK(res.size),
                 (first_report + j) * sizeof(struct panvk_query_report));
   }
}

/* 读一条结果的可用位。查询池里的可用位是 32 位同步对象的序号，0 为不可用。
 * 64 位结果的可用位是一个 64 位字，高 32 位补 0：只写低 32 位时，高 32 位留着
 * 目标缓冲原有的内容，应用会把不可用的查询读成可用。 */
static void
load_result_avail(struct cs_builder *b, struct cs_index avail,
                  struct cs_index avail_addr, int offset)
{
   cs_load32_to(b, cs_reg32(b, avail.reg), avail_addr, offset);
   if (avail.size == 2)
      cs_move32_to(b, cs_reg32(b, avail.reg + 1), 0);
}

/* 一批搬 query_count 条结果，布局见 panvk_query_copy.h。
 *
 * 先读全部可用位、等读完，再读结果值：结束查询时先把计数写回内存再置可用位，
 * 按这个次序读，读到可用位非 0 时结果值一定是最终值。不带等待位与部分结果位时，
 * 不可用的查询只写可用位，不写结果值。
 *
 * rk3588gpu-win：结果状态另存一条报告的查询（编码反馈查询）带
 * VK_QUERY_RESULT_WITH_STATUS_BIT_KHR 时，状态字从 extra_addr（status_mem 的
 * 设备地址）读、写在每条的 avail_offset 处。规范要求这时查询已可用
 * （VUID-vkCmdCopyQueryPoolResults-None-08752），因此状态与结果值一律写，也不读
 * 可用位（store_status 与 store_avail 不会同时为真，VUID-09443）。extra_addr 在
 * 这两种布局里指的不是同一块内存，但每条查询的步进都是 8 字节（可用标志与状态
 * 报告各占 8 字节），所以共用同一个地址寄存器。
 */
static void
copy_result_batch(struct cs_builder *b,
                  const struct panvk_query_copy_layout *layout,
                  uint32_t reports, struct cs_index dst_addr,
                  VkDeviceSize dst_stride, struct cs_index res_addr,
                  struct cs_index extra_addr, struct cs_index scratch_regs,
                  uint32_t query_count)
{
   const uint32_t word_regs = layout->word_regs;
   const uint32_t extra_stride =
      layout->store_status ? sizeof(struct panvk_query_report)
                           : sizeof(struct panvk_cs_sync32);

   /* 一条结果一个寄存器也不用（结果个数 0、又没有可用位与状态可写）：没有要搬的
    * 字，调用方本应跳过。 */
   if (layout->regs_per_query == 0)
      return;

   assert(query_count <= scratch_regs.size / layout->regs_per_query);

   if (layout->load_avail) {
      for (uint32_t i = 0; i < query_count; i++) {
         struct cs_index avail = cs_reg_tuple(
            b,
            scratch_regs.reg + (i * layout->regs_per_query) +
               layout->value_regs,
            word_regs);

         load_result_avail(b, avail, extra_addr, i * extra_stride);
      }

      cs_flush_loads(b);
   } else if (layout->store_status) {
      /* 全部状态字先读完再写，与可用位的读法相同。状态报告在 status_mem 里每条
       * 查询一个，与可用标志一样按一条 8 字节步进。 */
      for (uint32_t i = 0; i < query_count; i++) {
         struct cs_index status = cs_reg_tuple(
            b,
            scratch_regs.reg + (i * layout->regs_per_query) +
               layout->value_regs,
            word_regs);

         load_result_values(b, status, extra_addr, i, 1, word_regs);
      }

      cs_flush_loads(b);
   }

   for (uint32_t i = 0; i < query_count; i++) {
      const uint32_t base = scratch_regs.reg + (i * layout->regs_per_query);
      struct cs_index values = cs_undef();
      struct cs_index extra =
         cs_reg_tuple(b, base + layout->value_regs, word_regs);

      if (layout->value_regs != 0)
         values = cs_reg_tuple(b, base, layout->value_regs);

      if (layout->values_if_available) {
         /* 结果个数为 0 时没有值要按可用位决定写不写，只剩可用位本身。 */
         if (layout->value_regs != 0) {
            if (layout->zero_if_unavailable) {
               /* rk3588gpu-win：结果状态查询带 WITH_STATUS，不可用时写
                * NOT_READY（0），与 GetQueryPoolResults 一致。 */
               cs_if(b, MALI_CS_CONDITION_NEQUAL, cs_reg32(b, extra.reg)) {
                  load_result_values(b, values, res_addr, i * reports, reports,
                                     word_regs);
                  cs_store(b, values, dst_addr, BITFIELD_MASK(values.size),
                           i * dst_stride);
               }
               cs_else(b) {
                  for (uint32_t r = 0; r < values.size; r++)
                     cs_move32_to(b, cs_reg32(b, values.reg + r), 0);
                  cs_store(b, values, dst_addr, BITFIELD_MASK(values.size),
                           i * dst_stride);
               }
            } else {
               cs_if(b, MALI_CS_CONDITION_NEQUAL, cs_reg32(b, extra.reg)) {
                  load_result_values(b, values, res_addr, i * reports, reports,
                                     word_regs);
                  cs_store(b, values, dst_addr, BITFIELD_MASK(values.size),
                           i * dst_stride);
               }
            }
         }

         if (layout->store_avail)
            cs_store(b, extra, dst_addr, BITFIELD_MASK(extra.size),
                     (i * dst_stride) + layout->avail_offset);
      } else {
         if (layout->value_regs != 0)
            load_result_values(b, values, res_addr, i * reports, reports,
                               word_regs);
      }
   }

   /* 结果值总是写时，结果值与可用位或状态字在寄存器里连着，一次写完。 */
   if (!layout->values_if_available) {
      const uint32_t store_regs =
         layout->value_regs +
         ((layout->store_avail || layout->store_status) ? word_regs : 0);

      if (store_regs != 0) {
         for (uint32_t i = 0; i < query_count; i++) {
            struct cs_index store_src = cs_reg_tuple(
               b, scratch_regs.reg + (i * layout->regs_per_query), store_regs);

            cs_store(b, store_src, dst_addr, BITFIELD_MASK(store_regs),
                     i * dst_stride);
         }
      }
   }

   /* Flush the stores. */
   cs_flush_stores(b);
}

/* 逐个报告把一条结果的结果值从 res_addr 搬到 dst_addr，每次只占 res 这一个字的
 * 寄存器。 */
static void
copy_values_one_by_one(struct cs_builder *b, struct cs_index res,
                       struct cs_index res_addr, struct cs_index dst_addr,
                       uint32_t reports)
{
   for (uint32_t j = 0; j < reports; j++) {
      load_result_values(b, res, res_addr, j, 1, res.size);
      cs_store(b, res, dst_addr, BITFIELD_MASK(res.size),
               j * res.size * sizeof(uint32_t));
   }
}

/* rk3588gpu-win：一条结果里最多 11 个计数器（64 位结果加可用位要 24 个暂存
 * 寄存器），超过 copy_result_batch 可用的 11 个，改为逐条查询、逐个报告搬。
 * 每搬一个报告只占一个字的寄存器，查询多时用循环，命令流不随数量增长。可用位
 * 与结果值的读写次序、写不写结果值，与 copy_result_batch 相同。
 *
 * rk3588gpu-win：query_stride 是逐条查询的寻址跨度（编码反馈查询按池子的
 * 报告跨度步进，与结果值个数分开）。
 *
 * 这条路径只被"一条结果超过 11 个暂存寄存器"的查询类型用到，当前只有管线统计
 * （11 个计数器，64 位加可用位是 24 个）。编码反馈查询的结果个数 ≤ 3，64 位加
 * WITH_STATUS 最坏也只占 8 个暂存寄存器，一批总能放下 1 条以上，永远走
 * copy_result_batch；它的结果状态字因此不在这里再搬一遍（store_status 在这条路径
 * 上不可达）。 */
static void
copy_result_reports(struct cs_builder *b,
                    const struct panvk_query_copy_layout *layout,
                    uint32_t reports, struct cs_index dst_addr,
                    VkDeviceSize dst_stride, uint64_t query_stride,
                    struct cs_index res_addr, struct cs_index extra_addr,
                    uint32_t query_count)
{
   const uint32_t word_regs = layout->word_regs;
   const uint32_t extra_stride = sizeof(struct panvk_cs_sync32);
   struct cs_index res = cs_scratch_reg_tuple(b, 0, word_regs);
   struct cs_index avail = cs_scratch_reg_tuple(b, 2, word_regs);
   struct cs_index counter = cs_scratch_reg32(b, 4);

   cs_move32_to(b, counter, query_count);
   cs_while(b, MALI_CS_CONDITION_GREATER, counter) {
      if (layout->load_avail) {
         load_result_avail(b, avail, extra_addr, 0);
         cs_flush_loads(b);
      }

      if (layout->values_if_available) {
         cs_if(b, MALI_CS_CONDITION_NEQUAL, cs_reg32(b, avail.reg))
            copy_values_one_by_one(b, res, res_addr, dst_addr, reports);
      } else {
         copy_values_one_by_one(b, res, res_addr, dst_addr, reports);
      }

      if (layout->store_avail)
         cs_store(b, avail, dst_addr, BITFIELD_MASK(avail.size),
                  layout->avail_offset);

      cs_add64(b, dst_addr, dst_addr, dst_stride);
      cs_add64(b, res_addr, res_addr, query_stride);
      cs_add64(b, extra_addr, extra_addr, extra_stride);
      cs_add32(b, counter, counter, -1);
   }

   cs_flush_stores(b);
}

static void
panvk_copy_query_results(struct panvk_cmd_buffer *cmd,
                         struct panvk_query_pool *pool,
                         uint32_t first_query, uint32_t query_count,
                         uint64_t dst_buffer_addr,
                         VkDeviceSize stride,
                         VkQueryResultFlags flags)
{
   enum panvk_subqueue_id subqueue =
      panvk_subqueue_for_query_pool(pool);
   struct cs_builder *b = panvk_get_cs_builder(cmd, subqueue);

   /* rk3588gpu-win：含片元调用位的池子，可用位由片元流置；带等待位时先按 Begin
    * 的同一种等待等片元流写完，否则只等本流的 DEFERRED_SYNC 等不到它。 */
   if ((flags & VK_QUERY_RESULT_WAIT_BIT) &&
       panvk_stats_pool_has_fs_invocations(pool))
      panvk_cmd_wait_fragment_stats_writes(cmd);

   panvk_per_arch(cmd_flush_pending_sync)(cmd, subqueue);
   b = panvk_get_cs_builder(cmd, subqueue);

   /* Wait for query syncobjs to be signalled. */
   if (flags & VK_QUERY_RESULT_WAIT_BIT)
      cs_wait_slot(b, SB_ID(DEFERRED_SYNC));

   /* rk3588gpu-win：流输出查询每条有两个报告，管线统计每条有启用的计数器
    * 那么多个，其余查询一个。字宽、可用位的位置与写不写结果值见
    * panvk_query_copy.h。
    *
    * rk3588gpu-win：编码反馈查询要把"结果值的个数"（feedback_count，
    * 可以为 0）与"逐条查询的寻址跨度"（pool->query_stride，feedback_count 为 0 时
    * 由占位 1 个报告保住非 0）分开：值按前者搬，地址按后者步进。其余查询两者相等
    * （pool->query_stride 就是 reports × 8）。
    * 带 WITH_STATUS 的编码反馈查询还要从 status_mem 读状态字，写在值之后。 */
   const uint32_t reports = panvk_query_result_count(pool);
#if defined(_WIN32)
   const bool store_status =
      pool->vk.query_type == VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR &&
      (flags & VK_QUERY_RESULT_WITH_STATUS_BIT_KHR) != 0;
   /* rk3588gpu-win：结果状态查询的状态就是唯一结果值，带 WITH_STATUS 时
    * 未就绪写 NOT_READY（0），与 GetQueryPoolResults 对齐。 */
   const bool result_status_only =
      pool->vk.query_type == VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR;
#else
   const bool store_status = false;
   const bool result_status_only = false;
#endif
   const struct panvk_query_copy_layout layout =
      panvk_query_copy_layout_get_ex(flags, reports, store_status,
                                     result_status_only);
   const uint64_t query_stride = pool->query_stride;

   /* 结果个数为 0、又没有可用位与状态可写（只有等待位或部分结果位）：一个字节都
    * 不写。等待位要等的已经在上面等过。 */
   if (layout.regs_per_query == 0)
      return;

   struct cs_index dst_addr = cs_scratch_reg64(b, 16);
   struct cs_index res_addr = cs_scratch_reg64(b, 14);
   struct cs_index extra_addr = cs_scratch_reg64(b, 12);
   struct cs_index counter = cs_scratch_reg32(b, 11);
   struct cs_index scratch_regs = cs_scratch_reg_tuple(b, 0, 11);
   /* extra_addr 指可用标志（available_mem）或结果状态（status_mem），两者每条
    * 查询都是 8 字节，共用一个寄存器。 */
   const uint64_t extra_stride =
      store_status ? sizeof(struct panvk_query_report) : sizeof(uint64_t);

   /* 一批的条数受暂存寄存器个数与写目标缓冲的 16 位有符号偏移限制。 */
   const uint32_t queries_per_batch =
      panvk_query_copy_queries_per_batch(&layout, scratch_regs.size, stride);

   /* rk3588gpu-win：报告太多、一批放不进暂存寄存器时逐条搬。 */
   if (queries_per_batch == 0) {
      cs_move64_to(b, dst_addr, dst_buffer_addr);
      cs_move64_to(b, res_addr, panvk_query_report_dev_addr(pool, first_query));
      cs_move64_to(b, extra_addr,
                   store_status
                      ? panvk_query_status_dev_addr(pool, first_query)
                      : panvk_query_available_dev_addr(pool, first_query));
      copy_result_reports(b, &layout, reports, dst_addr, stride, query_stride,
                          res_addr, extra_addr, query_count);
      return;
   }

   /* Stop unrolling the loop when it takes more than 2 steps to copy the
    * queries. */
   if (query_count > 2 * queries_per_batch) {
      uint32_t copied_query_count =
         query_count - (query_count % queries_per_batch);

      cs_move32_to(b, counter, copied_query_count);
      cs_move64_to(b, dst_addr, dst_buffer_addr);
      cs_move64_to(b, res_addr, panvk_query_report_dev_addr(pool, first_query));
      cs_move64_to(b, extra_addr,
                   store_status
                      ? panvk_query_status_dev_addr(pool, first_query)
                      : panvk_query_available_dev_addr(pool, first_query));
      cs_while(b, MALI_CS_CONDITION_GREATER, counter) {
         copy_result_batch(b, &layout, reports, dst_addr, stride, res_addr,
                           extra_addr, scratch_regs, queries_per_batch);

         cs_add32(b, counter, counter, -queries_per_batch);
         cs_add64(b, dst_addr, dst_addr, queries_per_batch * stride);
         cs_add64(b, res_addr, res_addr, queries_per_batch * query_stride);
         cs_add64(b, extra_addr, extra_addr,
                  queries_per_batch * extra_stride);
      }

      dst_buffer_addr += stride * copied_query_count;
      first_query += copied_query_count;
      query_count -= copied_query_count;
   }

   for (uint32_t i = 0; i < query_count; i += queries_per_batch) {
      cs_move64_to(b, dst_addr, dst_buffer_addr + (i * stride));
      cs_move64_to(b, res_addr,
                   panvk_query_report_dev_addr(pool, i + first_query));
      cs_move64_to(b, extra_addr,
                   store_status
                      ? panvk_query_status_dev_addr(pool, i + first_query)
                      : panvk_query_available_dev_addr(pool, i + first_query));
      copy_result_batch(b, &layout, reports, dst_addr, stride, res_addr,
                        extra_addr, scratch_regs,
                        MIN2(queries_per_batch, query_count - i));
   }
}

static void
panvk_cmd_begin_occlusion_query(struct panvk_cmd_buffer *cmd,
                                struct panvk_query_pool *pool, uint32_t query,
                                VkQueryControlFlags flags)
{
   uint64_t report_addr = panvk_query_report_dev_addr(pool, query);

   cmd->state.gfx.occlusion_query.ptr = report_addr;
   cmd->state.gfx.occlusion_query.syncobj =
      panvk_query_available_dev_addr(pool, query);
   cmd->state.gfx.occlusion_query.mode = flags & VK_QUERY_CONTROL_PRECISE_BIT
                                            ? MALI_OCCLUSION_MODE_COUNTER
                                            : MALI_OCCLUSION_MODE_PREDICATE;
   gfx_state_set_dirty(cmd, OQ);

   /* From the Vulkan spec:
    *
    *   "When an occlusion query begins, the count of passing samples
    *    always starts at zero."
    *
    */
   panvk_per_arch(cmd_flush_pending_sync)(cmd, PANVK_SUBQUEUE_FRAGMENT);
   struct cs_builder *b = panvk_get_cs_builder(cmd, PANVK_SUBQUEUE_FRAGMENT);

   struct cs_index report_addr_gpu = cs_scratch_reg64(b, 0);
   struct cs_index clear_value = cs_scratch_reg64(b, 2);
   cs_move64_to(b, report_addr_gpu, report_addr);
   cs_move64_to(b, clear_value, 0);
   cs_store64(b, clear_value, report_addr_gpu, 0);
   cs_flush_stores(b);
}

static void
panvk_cmd_end_occlusion_query(struct panvk_cmd_buffer *cmd,
                              struct panvk_query_pool *pool, uint32_t query)
{
   uint64_t syncobj_addr = panvk_query_available_dev_addr(pool, query);
   struct panvk_device *dev = to_panvk_device(cmd->vk.base.device);

   cmd->state.gfx.occlusion_query.ptr = 0;
   cmd->state.gfx.occlusion_query.syncobj = 0;
   cmd->state.gfx.occlusion_query.mode = MALI_OCCLUSION_MODE_DISABLED;
   gfx_state_set_dirty(cmd, OQ);

   /* If the render pass is active, we let EndRendering take care of the
    * occlusion query end when the fragment job is issued. */
   if (cmd->state.gfx.render.oq.last == syncobj_addr)
      return;

   /* Multiview can only be active inside of a renderpass.
    * A query that begins in a subpass, must end in the same subpass.
    * Therefore, if the occlusion query ends outside of a render pass, multiview
    * should not be active. */
   assert(cmd->state.gfx.render.view_mask == 0);

   panvk_per_arch(cmd_flush_pending_sync)(cmd, PANVK_SUBQUEUE_FRAGMENT);
   struct cs_builder *b = panvk_get_cs_builder(cmd, PANVK_SUBQUEUE_FRAGMENT);
   struct cs_index oq_syncobj = cs_scratch_reg64(b, 0);
   struct cs_index val = cs_scratch_reg32(b, 2);

   /* OQ accumulates sample counts to the report which is on a cached memory.
    * Wait for the accumulation and flush the caches.
    */
   cs_move32_to(b, val, 0);
   cs_flush_caches(
      b, MALI_CS_FLUSH_MODE_CLEAN, MALI_CS_FLUSH_MODE_CLEAN,
      MALI_CS_OTHER_FLUSH_MODE_NONE, val,
      cs_defer(dev->csf.sb.all_iters_mask, SB_ID(DEFERRED_FLUSH)));

   /* Signal the query syncobj after the flush is effective. */
   cs_move32_to(b, val, 1);
   cs_move64_to(b, oq_syncobj, panvk_query_available_dev_addr(pool, query));
   cs_sync32_set(b, true, MALI_CS_SYNC_SCOPE_CSG, val, oq_syncobj,
                 cs_defer(SB_MASK(DEFERRED_FLUSH), SB_ID(DEFERRED_SYNC)));
}

/* 这一次写之前两条图形子队列有没有有效流。判据只读现有的命令流与段表，加上命令
 * 缓冲状态里"录过真正的图形工作"的标记（见 panvk_cmd_query_ts.h 的
 * panvk_timestamp_query_gfx_streams）：
 *   - 本命令缓冲录过绘制、渲染通道、blit/clear/图形 copy，或执行过含图形工作的
 *     次级命令缓冲（state.has_gfx_work）；
 *   - 正在渲染通道里（含次级命令缓冲继承的渲染上下文）；
 *   - 段表里有落在图形子队列的段（切出的段各占一条流）；
 *   - 顶点/分块或片元构建器已经录了命令。
 * 四者都不成立时就是只有计算派发的命令缓冲，特殊阶段只写计算子队列。判据一旦
 * 为真就记进 state.has_gfx_work（只增不减）。 */
static bool
panvk_cmd_timestamp_gfx_streams(struct panvk_cmd_buffer *cmd)
{
   const bool in_render_ctx =
      cmd->state.gfx.render.tiler || inherits_render_ctx(cmd);

   bool has_gfx_segment = false;
   uint32_t nonempty_sq_mask = 0;

   const struct panvk_cs_segment *segs = cmd->segments.data;
   const unsigned nsegs = panvk_cmdbuf_segment_stream_count(cmd);

   for (unsigned s = 0; s < nsegs; s++) {
      if (segs[s].subqueue == PANVK_SUBQUEUE_VERTEX_TILER ||
          segs[s].subqueue == PANVK_SUBQUEUE_FRAGMENT)
         has_gfx_segment = true;
   }

   if (!cs_is_empty(panvk_get_cs_builder(cmd, PANVK_SUBQUEUE_VERTEX_TILER)))
      nonempty_sq_mask |= BITFIELD_BIT(PANVK_SUBQUEUE_VERTEX_TILER);

   if (!cs_is_empty(panvk_get_cs_builder(cmd, PANVK_SUBQUEUE_FRAGMENT)))
      nonempty_sq_mask |= BITFIELD_BIT(PANVK_SUBQUEUE_FRAGMENT);

   const bool gfx_streams = panvk_timestamp_query_gfx_streams(
      cmd->state.has_gfx_work, in_render_ctx, has_gfx_segment,
      nonempty_sq_mask);

   cmd->state.has_gfx_work |= gfx_streams;

   return gfx_streams;
}

static void
panvk_cmd_reset_timestamp_queries(struct panvk_cmd_buffer *cmd,
                                  struct panvk_query_pool *pool,
                                  uint32_t first_query, uint32_t query_count)
{
   /* 有图形工作时三条流各清自己那一个报告槽（与改动前逐位相同）。没有图形工作时
    * 只在信息子队列（计算）上清：原来无条件遍历三条子队列，紧随其后的
    * WriteTimestamp(TOP_OF_PIPE) 因此必被判为"有图形流"——图形构建器被这几条清零
    * 命令填成非空——纯计算命令缓冲于是每次提交多出两条空流，时间戳也落进两条
    * 图形流，跨子队列的起止差几十到两百微秒。 */
   const bool gfx_streams = panvk_cmd_timestamp_gfx_streams(cmd);
   const uint32_t reset_sq_mask =
      panvk_timestamp_reset_subqueue_mask(gfx_streams);

   for (uint32_t sq = 0; sq < PANVK_SUBQUEUE_COUNT; ++sq) {
      if ((reset_sq_mask & BITFIELD_BIT(sq)) == 0)
         continue;

      panvk_per_arch(cmd_flush_pending_sync)(cmd, sq);
      struct cs_builder *b = panvk_get_cs_builder(cmd, sq);

      /* 纯计算：一条流清整条查询的 4 个报告槽（8 个 32 位字 = 32 字节）。有图形
       * 工作时每条流清自己那一个槽（2 个字），信息子队列顺带清 ts_info（4 个字）。
       * 两处算法在 panvk_cmd_query_ts.h 里，单测照同一份算。 */
      const uint32_t words = panvk_timestamp_reset_words(gfx_streams, sq);
      const int offset = panvk_timestamp_reset_offset(gfx_streams, sq);

      struct cs_index zeros = cs_scratch_reg_tuple(b, 0, words);
      struct cs_index zero64 = cs_scratch_reg64(b, 0);
      struct cs_index addr = cs_scratch_reg64(b, words);
      struct cs_index counter = cs_scratch_reg32(b, words + 2);

      for (uint32_t i = 0; i < zeros.size; i += 2)
         cs_move64_to(b, cs_scratch_reg64(b, i), 0);

      cs_move32_to(b, counter, query_count);
      cs_move64_to(b, addr, panvk_query_report_dev_addr(pool, first_query));

      /* Wait for timestamp writes. */
      cs_wait_slot(b, SB_ID(LS));

      cs_while(b, MALI_CS_CONDITION_GREATER, counter) {
         /* If the info subqueue is the last one, it can reset the info field in
          * one store because of the memory layout of the query report values. */
         STATIC_ASSERT(PANVK_QUERY_TS_INFO_SUBQUEUE ==
                       PANVK_SUBQUEUE_COUNT - 1);
         if (zeros.size > 2)
            cs_store(b, zeros, addr, BITFIELD_MASK(zeros.size), offset);
         else
            cs_store64(b, zero64, addr, offset);

         cs_add64(b, addr, addr, pool->query_stride);
         cs_add32(b, counter, counter, -1);
      }

      cs_flush_stores(b);
   }

   /* 纯计算时两条图形子队列的报告槽也在计算流上清了：之后要是又录了图形工作并在
    * 图形流上写时间戳，那一次写之前先等这道清零落地（见
    * panvk_cmd_write_timestamp_query 里的 ts_reset_fence_sq_mask）。有图形工作时
    * 每条流清自己的槽，同一条流上的次序由命令流保证，不需要这道等待。
    *
    * 跨命令缓冲的竞态：规范要求复位时这些查询不得还在用（VUID 略），应用读过结果
    * 或等过栅栏之后才复位，那一次提交的全部子队列已经结束；上一张命令缓冲的收尾
    * （finish_queries）也等过写过时间戳的子队列才置可用位。 */
   if (!gfx_streams)
      cmd->state.ts_reset_fence_sq_mask |=
         panvk_timestamp_reset_fence_subqueue_mask();

   /* Reset availability from the info subqueue because we also use that queue
    * to signal the availability later. */
   struct cs_builder *b =
      panvk_get_cs_builder(cmd, PANVK_QUERY_TS_INFO_SUBQUEUE);
   struct cs_index addr = cs_scratch_reg64(b, 16);
   struct cs_index zero_regs = cs_scratch_reg_tuple(b, 0, 16);
   cs_move64_to(b, addr, panvk_query_available_dev_addr(pool, first_query));
   reset_queries_batch(b, addr, zero_regs, query_count);
   cs_flush_stores(b);
}

static void
panvk_cs_write_ts_info(struct panvk_cmd_buffer *cmd,
                       VkPipelineStageFlags2 stage,
                       struct panvk_query_pool *pool, uint32_t first_query,
                       uint32_t write_sq_mask)
{
   const uint32_t n_views =
      MAX2(1, util_bitcount(cmd->state.gfx.render.view_mask));

   /* Store the timestamp info needed during copy. */
   panvk_per_arch(cmd_flush_pending_sync)(cmd, PANVK_QUERY_TS_INFO_SUBQUEUE);
   struct cs_builder *b =
      panvk_get_cs_builder(cmd, PANVK_QUERY_TS_INFO_SUBQUEUE);
   struct cs_index addr = cs_scratch_reg64(b, 0);
   struct cs_index info = cs_scratch_reg64(b, 2);
   int offset = PANVK_SUBQUEUE_COUNT * sizeof(struct panvk_query_report);

   uint64_t ts_info = panvk_timestamp_info_encode(
      stage == VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT ? PANVK_QUERY_TS_OP_MIN
                                                   : PANVK_QUERY_TS_OP_MAX,
      write_sq_mask);

   cs_move64_to(b, info, ts_info);
   for (uint32_t query = first_query; query < first_query + n_views; ++query) {
      cs_move64_to(b, addr, panvk_query_report_dev_addr(pool, query));
      cs_store64(b, info, addr, offset);
   }
}

static void
panvk_add_finished_query(struct panvk_cmd_buffer *cmd,
                         VkPipelineStageFlags2 stage,
                         struct panvk_query_pool *pool, uint32_t query)
{
   struct cs_builder *b =
      panvk_get_cs_builder(cmd, PANVK_QUERY_TS_INFO_SUBQUEUE);

   struct pan_ptr new_ts_node = panvk_cmd_alloc_dev_mem(
      cmd, desc, sizeof(struct panvk_cs_timestamp_query), 8);

   *((struct panvk_cs_timestamp_query *)new_ts_node.cpu) =
      (struct panvk_cs_timestamp_query){
         .node = {.next = 0},
         .reports = panvk_query_report_dev_addr(pool, query),
         .avail = panvk_query_available_dev_addr(pool, query),
      };

   struct cs_index new_node_ptr = cs_scratch_reg64(b, 0);
   cs_move64_to(b, new_node_ptr, new_ts_node.gpu);

   cs_single_link_list_add_tail(
      b, cs_subqueue_ctx_reg(b),
      offsetof(struct panvk_cs_subqueue_context, render.ts_done_chain),
      new_node_ptr, offsetof(struct panvk_cs_timestamp_query, node),
      cs_scratch_reg_tuple(b, 10, 4));
}

static void
panvk_cs_defer_timestamp(struct panvk_cmd_buffer *cmd,
                         VkPipelineStageFlags2 stage,
                         struct panvk_query_pool *pool, uint32_t query,
                         uint32_t write_sq_mask)
{
   /* Deferring top of pipe doesn't make sense. */
   assert(VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT != stage);

   const uint32_t n_views =
      MAX2(1, util_bitcount(cmd->state.gfx.render.view_mask));

   /* Each subqueue in write_sq_mask must write a timestamp value.
    * Additionally, the info subqueue needs to move the deferred timestamp
    * into the list of timestamps to be signalled later - Regardless of
    * whether a timestamp is needed from that subqueue.
    */
   for (uint32_t sq = 0; sq < PANVK_SUBQUEUE_COUNT; ++sq) {
      if (((write_sq_mask | BITFIELD_BIT(PANVK_QUERY_TS_INFO_SUBQUEUE)) &
           BITFIELD_BIT(sq)) == 0)
         continue;

      bool write_report =
         (sq != PANVK_QUERY_TS_INFO_SUBQUEUE) ||
         (write_sq_mask & BITFIELD_BIT(PANVK_QUERY_TS_INFO_SUBQUEUE)) != 0;

      panvk_per_arch(cmd_flush_pending_sync)(cmd, sq);
      struct cs_builder *b = panvk_get_cs_builder(cmd, sq);

      for (uint32_t q = query; q < query + n_views; ++q) {
         struct pan_ptr new_ts_node = panvk_cmd_alloc_dev_mem(
            cmd, desc, sizeof(struct panvk_cs_timestamp_query), 8);
         *((struct panvk_cs_timestamp_query *)new_ts_node.cpu) =
            (struct panvk_cs_timestamp_query){
               .node = {.next = 0},
               .reports =
                  write_report ? panvk_query_report_dev_addr(pool, q) : 0,
               .avail = panvk_query_available_dev_addr(pool, q),
            };

         struct cs_index new_node_ptr = cs_scratch_reg64(b, 0);
         cs_move64_to(b, new_node_ptr, new_ts_node.gpu);
         cs_single_link_list_add_tail(
            b, cs_subqueue_ctx_reg(b),
            offsetof(struct panvk_cs_subqueue_context, render.ts_chain),
            new_node_ptr, offsetof(struct panvk_cs_timestamp_query, node),
            cs_scratch_reg_tuple(b, 10, 4));
      }
   }

   /* 延迟的写同样会落到这些子队列上（EndRendering 的 handle_deferred_queries
    * 在各自的流上写报告），收尾要等它们（finish_queries）。 */
   cmd->state.ts_written_sq_mask |= write_sq_mask;
}

static void
panvk_cs_write_timestamp(struct panvk_cmd_buffer *cmd,
                         VkPipelineStageFlags2 stage,
                         struct panvk_query_pool *pool, uint32_t query,
                         uint32_t write_sq_mask)
{
   struct panvk_device *dev = to_panvk_device(cmd->vk.base.device);

   const uint32_t n_views =
      MAX2(1, util_bitcount(cmd->state.gfx.render.view_mask));

   for (uint32_t sq = 0; sq < PANVK_SUBQUEUE_COUNT; ++sq) {
      if ((write_sq_mask & BITFIELD_BIT(sq)) == 0)
         continue;

      panvk_per_arch(cmd_flush_pending_sync)(cmd, sq);
      struct cs_builder *b = panvk_get_cs_builder(cmd, sq);
      struct cs_index addr = cs_scratch_reg64(b, 0);
      int offset = sq * sizeof(struct panvk_query_report);

      for (uint32_t q = query; q < query + n_views; ++q) {
         /* Wait for prev. timestamp so they increase monotonically. */
         cs_wait_slot(b, SB_ID(LS));
         cs_move64_to(b, addr, panvk_query_report_dev_addr(pool, q));
         cs_store_state(b, addr, offset, MALI_CS_STATE_TIMESTAMP,
                        cs_defer(dev->csf.sb.all_iters_mask, SB_ID(LS)));
      }
   }

   /* 收尾只等实际写过时间戳的子队列（finish_queries）。 */
   cmd->state.ts_written_sq_mask |= write_sq_mask;

   /* Store the queries syncobj for signalling at the end of this cmdbuf. */
   for (uint32_t q = query; q < query + n_views; ++q)
      panvk_add_finished_query(cmd, stage, pool, q);
}

static void
panvk_cmd_write_timestamp_query(struct panvk_cmd_buffer *cmd,
                                VkPipelineStageFlags2 stage,
                                struct panvk_query_pool *pool, uint32_t query)
{
   /* Store the actual timestamp values per subqueue. 只有计算派发时特殊阶段只写
    * 计算子队列（见 panvk_cmd_query_ts.h 与 panvk_cmd_timestamp_gfx_streams）。 */
   const uint32_t write_sq_mask = panvk_stage_to_timestamp_subqueue_mask(
      stage, panvk_cmd_timestamp_gfx_streams(cmd));

   /* 报告槽在计算流上清过（纯计算命令缓冲的清零），这一次又要往图形流上写：
    * 图形流先等计算流把那次清零落地。两条子队列同在一个提交的不同包里跑，
    * 图形流的存可能被计算流的清零盖掉。只在"清零时还没有图形工作、之后又录了
    * 图形时间戳"这一小撮情况里走到这里（见
    * panvk_cmd_reset_timestamp_queries）。 */
   const uint32_t fence_sq_mask =
      write_sq_mask & cmd->state.ts_reset_fence_sq_mask &
      panvk_timestamp_reset_fence_subqueue_mask();
   if (fence_sq_mask) {
      struct panvk_cs_deps deps = {0};

      u_foreach_bit(sq, fence_sq_mask)
         deps.dst[sq].wait_subqueue_mask =
            BITFIELD_BIT(PANVK_QUERY_TS_INFO_SUBQUEUE);

      deps.src[PANVK_QUERY_TS_INFO_SUBQUEUE].wait_sb_mask = SB_MASK(LS);
      panvk_per_arch(emit_barrier)(cmd, deps);

      cmd->state.ts_reset_fence_sq_mask &= ~fence_sq_mask;
   }

   /* The timestamp has to be written after RUN_FRAGMENT if we are inside
    * a renderpass at the moment and cover the F subqueue.
    */
   const bool in_rp = cmd->state.gfx.render.tiler || inherits_render_ctx(cmd);
   const bool defer =
      in_rp && (write_sq_mask & BITFIELD_BIT(PANVK_SUBQUEUE_FRAGMENT));

   if (defer)
      panvk_cs_defer_timestamp(cmd, stage, pool, query, write_sq_mask);
   else
      panvk_cs_write_timestamp(cmd, stage, pool, query, write_sq_mask);

   panvk_cs_write_ts_info(cmd, stage, pool, query, write_sq_mask);

   cmd->state.contains_timestamp_queries = true;
}

/* 时间戳结果复制第 1 步（真实生产路径与主机单测共用）：在复制点保证此前
 * VT/FRAG 上的时间戳写入完成（VT/FRAG 空时不建流），再把所有四个报告槽
 * （VT/FRAG/COMPUTE/ts_info，共 32 字节）从 query report 搬到中间缓冲。复制
 * 不再依赖录制期掩码，乱序录制、并行/复用命令缓冲与跨命令缓冲复制都按执行
 * 时的报告内存与 ts_info 取值；纯计算仍只在 COMPUTE 上出指令。 */
void
panvk_per_arch(cmd_emit_timestamp_copy_dependency)(
   struct panvk_cmd_buffer *cmd)
{
   struct panvk_cs_deps deps = {0};
   uint32_t wait_subqueue_mask = 0;

   /* 只把本命令缓冲上确实有源工作/段/待处理同步的图形子队列设为等待源
    * （见 panvk_cmd_query_ts.h 的 panvk_timestamp_copy_source_active）。
    * 次级命令缓冲里空着的 VT/FRAG 不会被 emit_barrier 推迟，无条件设等待
    * 会给两条空流写 cs_wait_slots 与 sync64_add，把它们变成非空流；只对活跃
    * 的源发等待，纯计算的次级命令缓冲复制就只在 COMPUTE 上出指令。 */
   for (uint32_t sq = 0; sq < PANVK_SUBQUEUE_COUNT; sq++) {
      if (sq == PANVK_SUBQUEUE_COMPUTE)
         continue;

      if (!panvk_timestamp_copy_source_active(cmd, sq))
         continue;

      wait_subqueue_mask |= BITFIELD_BIT(sq);
      deps.src[sq].wait_sb_mask = SB_MASK(LS) | SB_MASK(DEFERRED_SYNC);
   }

   if (!wait_subqueue_mask)
      return;

   deps.dst[PANVK_SUBQUEUE_COMPUTE].wait_subqueue_mask = wait_subqueue_mask;
   panvk_per_arch(emit_barrier)(cmd, deps);
}

static void
panvk_copy_timestamp_report_slots(struct panvk_cmd_buffer *cmd,
                                  struct panvk_query_pool *pool,
                                  uint32_t first_query, uint32_t query_count,
                                  uint64_t intermediate_addr)
{
   panvk_per_arch(cmd_emit_timestamp_copy_dependency)(cmd);
   cmd->state.contains_ts_report_copy = true;

   panvk_timestamp_copy_emit_all_slots(
      cmd, pool->query_stride, query_count,
      panvk_query_report_dev_addr(pool, first_query), intermediate_addr);
}

void
panvk_per_arch(cmd_copy_timestamp_report_slots_for_test)(
   struct panvk_cmd_buffer *cmd, struct panvk_query_pool *pool,
   uint32_t first_query, uint32_t query_count, uint64_t intermediate_addr)
{
   panvk_copy_timestamp_report_slots(cmd, pool, first_query, query_count,
                                     intermediate_addr);
}

static void
panvk_copy_timestamp_query_results(struct panvk_cmd_buffer *cmd,
                                   struct panvk_query_pool *pool,
                                   uint32_t first_query, uint32_t query_count,
                                   uint64_t dst_buffer_addr,
                                   VkDeviceSize stride,
                                   VkQueryResultFlags flags)
{
   /*
    * Step 1:
    * The point of this is to have each subqueue "save" its own value
    * into a buffer, such that any following query operations like reset
    * don't have to worry about destroying the result before other
    * subqueues are done with it.
    */

   uint32_t query_stride = pool->query_stride;
   size_t buf_sz = query_count * query_stride;
   struct pan_ptr intermediate_buf =
      panvk_cmd_alloc_dev_mem(cmd, desc, buf_sz, 16);

   /* rk3588gpu-win：复制不再依赖录制期掩码（录制顺序、并行录制、复用 cmdbuf
    * 与提交顺序都可能不同）。第 1 步屏障 + 全槽搬进中间缓冲与主机单测共用
    * panvk_copy_timestamp_report_slots。纯计算仍只在 COMPUTE 流上出指令，
    * VT/FRAG 保持 0 指令/不提交硬件流。 */
   panvk_copy_timestamp_report_slots(cmd, pool, first_query, query_count,
                                     intermediate_buf.gpu);

   /* Step 2: Copy from the intermediate into the application buffer. */

   const struct panlib_copy_ts_query_result_args push = {
      .pool_addr = intermediate_buf.gpu,
      .available_addr = panvk_query_available_dev_addr(pool, first_query),
      .query_stride = pool->query_stride,
      /* The intermediate buffer starts at first_query. */
      .first_query = 0,
      .query_count = query_count,
      .report_count = pool->reports_per_query,
      .dst_addr = dst_buffer_addr,
      .dst_stride = stride,
      .flags = flags,
   };

   struct panvk_precomp_ctx precomp_ctx = panvk_per_arch(precomp_cs)(cmd);
   panlib_copy_ts_query_result_struct(&precomp_ctx, panlib_1d(query_count),
                                      PANLIB_BARRIER_CSF_SYNC, push);
}

/* 把顶点/分块命令流上的一份查询结果清零：words 个 32 位字，从 addr 起。poly 的
 * 计数器与命令流里的加法都只写每个报告的低 32 位，高 32 位由这里清掉。 */
static void
panvk_cmd_clear_vt_reports(struct panvk_cmd_buffer *cmd, uint64_t report_addr,
                           unsigned words)
{
   panvk_per_arch(cmd_flush_pending_sync)(cmd, PANVK_SUBQUEUE_VERTEX_TILER);
   struct cs_builder *b =
      panvk_get_cs_builder(cmd, PANVK_SUBQUEUE_VERTEX_TILER);
   struct cs_index addr = cs_scratch_reg64(b, 0);
   struct cs_index zeros = cs_scratch_reg_tuple(b, 2, words);

   for (unsigned i = 0; i < zeros.size; i++)
      cs_move32_to(b, cs_scratch_reg32(b, 2 + i), 0);

   cs_move64_to(b, addr, report_addr);
   cs_store(b, zeros, addr, BITFIELD_MASK(zeros.size), 0);
   cs_flush_stores(b);
}

/* 图元生成查询。报告由顶点/分块命令流写，一次绘制只走一种来源（见
 * panvk_cmd_gs_params.h 的 panvk_prims_generated_source）：应用的几何着色器由
 * poly 的 pre-GS 累加，细分由读细分输出绘制参数的内核累加，其余由绘制入口按输入
 * 拓扑累加。清零、累加与收尾都在这一条命令流上，次序由命令流保证；放在别的子队列
 * 上时，清零与收尾同 pre-GS 的累加没有先后关系。
 *
 * Begin 把报告地址记在流号下并清零（规范：查询开始时计数从 0 起）。上一次用这份
 * 报告的查询在 End 里等过全部 iter 槽，这里直接清不会与还在运行的计算抢同一个
 * 地址。 */
static void
panvk_cmd_begin_prims_generated_query(struct panvk_cmd_buffer *cmd,
                                      struct panvk_query_pool *pool,
                                      uint32_t query, uint32_t stream)
{
   const uint64_t report = panvk_query_report_dev_addr(pool, query);

   cmd->state.gfx.prims_generated_query.report[stream] = report;
   panvk_cmd_clear_vt_reports(cmd, report, 2);
}

/* rk3588gpu-win：这条命令流上的计数写完之后刷缓存并置可用位。调用方先等
 * 计算写完（cmd_gs_compute_barrier）。报告在缓存的设备内存里：先把缓存写回，
 * 写回生效之后才置可用位。
 */
static void
panvk_cmd_signal_query_available(struct panvk_cmd_buffer *cmd,
                                 struct panvk_query_pool *pool, uint32_t query)
{
   panvk_per_arch(cmd_flush_pending_sync)(cmd, PANVK_SUBQUEUE_VERTEX_TILER);
   struct cs_builder *b =
      panvk_get_cs_builder(cmd, PANVK_SUBQUEUE_VERTEX_TILER);
   struct cs_index query_syncobj = cs_scratch_reg64(b, 0);
   struct cs_index val = cs_scratch_reg32(b, 2);

   cs_move32_to(b, val, 0);
   cs_flush_caches(
      b, MALI_CS_FLUSH_MODE_CLEAN, MALI_CS_FLUSH_MODE_CLEAN,
      MALI_CS_OTHER_FLUSH_MODE_NONE, val,
      cs_defer(SB_IMM_MASK, SB_ID(DEFERRED_FLUSH)));

   /* Signal the query syncobj after the flush is effective. */
   cs_move32_to(b, val, 1);
   cs_move64_to(b, query_syncobj, panvk_query_available_dev_addr(pool, query));
   cs_sync32_set(b, true, MALI_CS_SYNC_SCOPE_CSG, val, query_syncobj,
                 cs_defer(SB_MASK(DEFERRED_FLUSH), SB_ID(DEFERRED_SYNC)));
}

/* rk3588gpu-win：片元流上刷缓存并置可用位。片元调用是片元作业里的原子加，报告
 * 在缓存的设备内存里，所以先等全部 iter 槽（含刚发的片元作业），再刷缓存，缓存
 * 写回之后才置可用位。写法照 panvk_cmd_end_occlusion_query。用在渲染通道外记录
 * 的 End：那时片元作业已经发出，等得到。
 *
 * 同一个报告还有顶点/分块流上的计数（输入装配与顶点调用的内核、计算调用、pre-GS）。
 * 这条路径没有片元作业替我们等顶点/分块流，所以先发一次跨子队列的等待：顶点/分块
 * 流等自己的 L/S 完成（写入到 L2），片元流再等它的进度号。
 */
static void
panvk_cmd_signal_stats_available_on_fragment(struct panvk_cmd_buffer *cmd,
                                             struct panvk_query_pool *pool,
                                             uint32_t query)
{
   struct panvk_device *dev = to_panvk_device(cmd->vk.base.device);
   struct cs_builder *b = panvk_get_cs_builder(cmd, PANVK_SUBQUEUE_FRAGMENT);
   struct cs_index query_syncobj = cs_scratch_reg64(b, 0);
   struct cs_index val = cs_scratch_reg32(b, 2);
   struct panvk_cs_deps deps = {0};

   deps.dst[PANVK_SUBQUEUE_FRAGMENT].wait_subqueue_mask =
      BITFIELD_BIT(PANVK_SUBQUEUE_VERTEX_TILER);
   deps.src[PANVK_SUBQUEUE_VERTEX_TILER].wait_sb_mask = SB_MASK(LS);
   panvk_per_arch(emit_barrier)(cmd, deps);
   /* 这条屏障可能被推迟进空着的片元流；下面马上要写片元流，先冲刷出来。 */
   panvk_per_arch(cmd_flush_pending_sync)(cmd, PANVK_SUBQUEUE_FRAGMENT);
   b = panvk_get_cs_builder(cmd, PANVK_SUBQUEUE_FRAGMENT);

   cs_move32_to(b, val, 0);
   cs_flush_caches(b, MALI_CS_FLUSH_MODE_CLEAN, MALI_CS_FLUSH_MODE_CLEAN,
                   MALI_CS_OTHER_FLUSH_MODE_NONE, val,
                   cs_defer(dev->csf.sb.all_iters_mask, SB_ID(DEFERRED_FLUSH)));

   cs_move32_to(b, val, 1);
   cs_move64_to(b, query_syncobj, panvk_query_available_dev_addr(pool, query));
   cs_sync32_set(b, true, MALI_CS_SYNC_SCOPE_CSG, val, query_syncobj,
                 cs_defer(SB_MASK(DEFERRED_FLUSH), SB_ID(DEFERRED_SYNC)));
}

/* rk3588gpu-win：渲染通道内记录的 End 推迟到 EndRendering：片元作业在那一刻才
 * 发出。这里每个结果挂一个节点，EndRendering 发完片元作业后刷缓存再逐个置可用位
 * （csf/panvk_vX_cmd_draw.c 的 issue_fragment_jobs）。链在子队列上下文里，次级
 * 命令缓冲结束的查询也能由主命令缓冲收尾。
 */
static void
panvk_cmd_defer_stats_available(struct panvk_cmd_buffer *cmd,
                                struct panvk_query_pool *pool, uint32_t query)
{
   struct pan_ptr node = panvk_cmd_alloc_dev_mem(
      cmd, desc, sizeof(struct panvk_cs_stats_query), 8);

   if (node.gpu) {
      *(struct panvk_cs_stats_query *)node.cpu = (struct panvk_cs_stats_query){
         .node = {.next = 0},
         .syncobj = panvk_query_available_dev_addr(pool, query),
         .linked = 0,
      };

      panvk_per_arch(cmd_flush_pending_sync)(cmd, PANVK_SUBQUEUE_FRAGMENT);
      struct cs_builder *b =
         panvk_get_cs_builder(cmd, PANVK_SUBQUEUE_FRAGMENT);
      struct cs_index node_ptr = cs_scratch_reg64(b, 0);
      struct cs_index linked = cs_scratch_reg32(b, 2);

      cs_move64_to(b, node_ptr, node.gpu);
      cs_load32_to(b, linked, node_ptr,
                   offsetof(struct panvk_cs_stats_query, linked));

      /* rk3588gpu-win：同一个 RENDER_PASS_CONTINUE 次级命令缓冲在同一渲染通道内
       * 执行两次时，这条挂链指令也执行两次。节点里记一个"已挂链"标志，已在链上就
       * 跳过：同一次级执行两次时只挂一个节点、只置一次可用位。不跳过的话，第二次
       * 挂链会把节点的 next 指回自己，EndRendering 的消费遍历停不下来（GPU 超时）。
       * 消费时把这个标志清 0，下一条渲染通道再挂同一个节点时可以重新挂。 */
      cs_if(b, MALI_CS_CONDITION_EQUAL, linked) {
         cs_move32_to(b, linked, 1);
         cs_store32(b, linked, node_ptr,
                    offsetof(struct panvk_cs_stats_query, linked));
         cs_single_link_list_add_tail(
            b, cs_subqueue_ctx_reg(b),
            offsetof(struct panvk_cs_subqueue_context, render.stats_chain),
            node_ptr, offsetof(struct panvk_cs_stats_query, node),
            cs_scratch_reg_tuple(b, 10, 4));
      }
   }

   /* 分配失败时命令缓冲已经带上错误，照样记标志，收尾走空链。 */
   cmd->state.gfx.render.stats_chain = true;
}

/* rk3588gpu-win：流输出查询。poly 的 pre-GS 在顶点/分块命令流上把两个 32 位
 * 计数器加到报告地址上：报告 0 是写进缓冲的图元数，报告 1 是需要的图元数（见
 * panvk_query_pool.h 的 PANVK_XFB_QUERY_*_REPORT）。报告地址随流号记在图形状态
 * 里，绘制时填进 poly_geometry_params（照 hk 的 gfx->xfb_query）。
 *
 * Begin 清两个报告：poly 只写低 32 位，上半部分由这里清掉。上一次同流的查询在
 * End 里等过全部 iter 槽，所以这里直接清不会与还未完成的计算抢同一个地址。
 */
static void
panvk_cmd_begin_xfb_query(struct panvk_cmd_buffer *cmd,
                          struct panvk_query_pool *pool, uint32_t query,
                          uint32_t stream)
{
   cmd->state.gfx.xfb.query[stream] = panvk_query_report_dev_addr(pool, query);
   panvk_cmd_clear_vt_reports(cmd, cmd->state.gfx.xfb.query[stream], 4);
}

/* rk3588gpu-win：流输出查询与图元生成查询共用的收尾。报告由顶点/分块命令流上
 * 的计算（pre-GS 或计数内核）与命令流里的加法写。先等计算写完（屏障：
 * 等全部 iter 槽、清 LSC、失效只读缓存），再刷缓存并置可用位。
 */
static void
panvk_cmd_end_vt_counter_query(struct panvk_cmd_buffer *cmd,
                               struct panvk_query_pool *pool, uint32_t query)
{
   panvk_per_arch(cmd_flush_pending_sync)(cmd, PANVK_SUBQUEUE_VERTEX_TILER);
   panvk_per_arch(cmd_gs_compute_barrier)(cmd);
   panvk_cmd_signal_query_available(cmd, pool, query);
}

static void
panvk_cmd_end_xfb_query(struct panvk_cmd_buffer *cmd,
                        struct panvk_query_pool *pool, uint32_t query,
                        uint32_t stream)
{
   cmd->state.gfx.xfb.query[stream] = 0;
   panvk_cmd_end_vt_counter_query(cmd, pool, query);
}

static void
panvk_cmd_end_prims_generated_query(struct panvk_cmd_buffer *cmd,
                                    struct panvk_query_pool *pool,
                                    uint32_t query, uint32_t stream)
{
   cmd->state.gfx.prims_generated_query.report[stream] = 0;
   panvk_cmd_end_vt_counter_query(cmd, pool, query);
}

/* 一条查询在这个渲染通道里占的结果条数：规范要求数组化的渲染通道里一条查询占视图数
 * 个连续结果，结果的分布由实现决定，各条结果之和等于全部视图的总值（Vulkan 规范
 * queries.adoc 的 "Query Operation" 一节）。本驱动把总值写第一条、其余写 0，因此 N 条
 * 都要置可用位。视图数只在渲染通道里取：view_mask 只在 BeginRendering 赋值、
 * EndRendering 不清，不能拿它代替 in_render_pass。与 panvk_cmd_end_stats_query 的
 * 取法相同。
 */
static uint32_t
panvk_query_view_count(const struct panvk_cmd_buffer *cmd)
{
   return cmd->state.gfx.render.in_render_pass
             ? MAX2(1, util_bitcount(cmd->state.gfx.render.view_mask))
             : 1;
}

/* rk3588gpu-win：网格图元生成查询（VK_QUERY_TYPE_MESH_PRIMITIVES_GENERATED_EXT）。报告由
 * 网格主段的 0 号调用以 64 位原子加写：命令流把地址写进控制块的 mesh_prims_addr，
 * 着色器按"0 表示不计"判（见 csf/panvk_vX_cmd_mesh.c）。口径是网格段声明输出的图元
 * 数，含被剔除的图元，与 RADV 的 ms_prim_gen_query 相同。
 *
 * Begin 把报告地址记进图形状态的独立槽（见 panvk_cmd_draw.h 的
 * panvk_mesh_prims_query_state）并清零（规范要求查询开始时计数从 0 起），End 的收尾
 * 与图元生成查询相同（等全部 iter 槽、刷缓存、置可用位）。多视图渲染里每一遍绘制都
 * 写同一个地址，计数按视图累加，规范允许这样取。
 */
static void
panvk_cmd_begin_mesh_prims_query(struct panvk_cmd_buffer *cmd,
                                 struct panvk_query_pool *pool, uint32_t query)
{
   struct panvk_mesh_prims_query_state *q = &cmd->state.gfx.mesh_prims_query;
   const uint32_t n_views = panvk_query_view_count(cmd);

   assert(query + n_views <= pool->vk.query_count);
   assert(!q->active);

   q->report = panvk_query_report_dev_addr(pool, query);
   q->active = true;

   /* 多视图渲染通道里这条查询占视图数个连续结果，其余几条没有计数写，须在这里清 0：
    * 不写的话读到的是命令缓冲上一次提交留下的值。 */
   panvk_per_arch(cmd_flush_pending_sync)(cmd, PANVK_SUBQUEUE_VERTEX_TILER);
   struct cs_builder *b =
      panvk_get_cs_builder(cmd, PANVK_SUBQUEUE_VERTEX_TILER);

   reset_multi_report_queries(b, pool, query, n_views);
   cs_flush_stores(b);
}

static void
panvk_cmd_end_mesh_prims_query(struct panvk_cmd_buffer *cmd,
                               struct panvk_query_pool *pool, uint32_t query)
{
   struct panvk_mesh_prims_query_state *q = &cmd->state.gfx.mesh_prims_query;
   const uint32_t n_views = panvk_query_view_count(cmd);

   assert(q->active);

   q->report = 0;
   q->active = false;

   /* 顶点/分块流上的计数：等网格主段写完，并维护只读缓存（与
    * panvk_cmd_end_vt_counter_query 的屏障相同）。 */
   panvk_per_arch(cmd_flush_pending_sync)(cmd, PANVK_SUBQUEUE_VERTEX_TILER);
   panvk_per_arch(cmd_gs_compute_barrier)(cmd);

   /* 多视图渲染通道里只有第一条结果有计数：其余各条的报告写 0 并逐条置可用位。不置
    * 可用位时，带 VK_QUERY_RESULT_WAIT_BIT 读这几条会一直等下去。次序与
    * panvk_cmd_end_stats_query 的无片元调用一支相同。 */
   if (n_views > 1) {
      struct cs_builder *b =
         panvk_get_cs_builder(cmd, PANVK_SUBQUEUE_VERTEX_TILER);

      reset_multi_report_queries(b, pool, query + 1, n_views - 1);
      cs_flush_stores(b);

      for (uint32_t i = 1; i < n_views; i++)
         panvk_cmd_signal_query_available(cmd, pool, query + i);
   }

   panvk_cmd_signal_query_available(cmd, pool, query);
}

/* rk3588gpu-win：统计查询。计数器由顶点/分块命令流上的几处写：绘制时的输入
 * 装配与顶点调用（libpan 内核）、计算调用（cmd_dispatch 里的命令流加法或内核），
 * 有 GS 时的几何两项与裁剪两项由 pre-GS 写。细分两项也在这条流上：
 * 外壳补丁数是命令流里的读改写，域着色器调用数是细分器内核里的原子加，End 的
 * 计算屏障等全部 iter 槽，覆盖面与 pre-GS 相同。片元调用是片元流上的
 * 原子加，所以清零与复制仍在顶点/分块流上，含片元调用位的池子的刷缓存与可用位
 * 改在片元流上（panvk_cmd_end_stats_query）。
 *
 * Begin 清零全部报告。含片元调用位的池子先等片元流上已有的写完成：上一次同一条
 * 查询的结束链排在片元作业之后，清零抢在它前面会抹掉还未完成的计数。
 */
/* rk3588gpu-win：纯计算统计查询（只含 COMPUTE_SHADER_INVOCATIONS_BIT）在计算子队列
 * 上刷缓存并置可用位：计数内核就在这条流的派发里发，等全部迭代槽（含刚发的计数
 * 内核与计算作业）写完，再把 L2/LSC 写回，最后置可用位。 */
static void
panvk_cmd_signal_stats_available_on_compute(struct panvk_cmd_buffer *cmd,
                                            struct panvk_query_pool *pool,
                                            uint32_t query)
{
   struct panvk_device *dev = to_panvk_device(cmd->vk.base.device);
   panvk_per_arch(cmd_flush_pending_sync)(cmd, PANVK_SUBQUEUE_COMPUTE);
   struct cs_builder *b = panvk_get_cs_builder(cmd, PANVK_SUBQUEUE_COMPUTE);
   struct cs_index query_syncobj = cs_scratch_reg64(b, 0);
   struct cs_index val = cs_scratch_reg32(b, 2);

   cs_move32_to(b, val, 0);
   cs_flush_caches(b, MALI_CS_FLUSH_MODE_CLEAN, MALI_CS_FLUSH_MODE_CLEAN,
                   MALI_CS_OTHER_FLUSH_MODE_NONE, val,
                   cs_defer(dev->csf.sb.all_iters_mask, SB_ID(DEFERRED_FLUSH)));

   cs_move32_to(b, val, 1);
   cs_move64_to(b, query_syncobj, panvk_query_available_dev_addr(pool, query));
   cs_sync32_set(b, true, MALI_CS_SYNC_SCOPE_CSG, val, query_syncobj,
                 cs_defer(SB_MASK(DEFERRED_FLUSH), SB_ID(DEFERRED_SYNC)));
}

static void
panvk_cmd_begin_stats_query(struct panvk_cmd_buffer *cmd,
                            struct panvk_query_pool *pool, uint32_t query)
{
   const enum panvk_subqueue_id subqueue =
      panvk_subqueue_for_query_pool(pool);

   if (panvk_stats_pool_has_fs_invocations(pool))
      panvk_cmd_wait_fragment_stats_writes(cmd);

   panvk_per_arch(cmd_flush_pending_sync)(cmd, subqueue);
   struct cs_builder *b = panvk_get_cs_builder(cmd, subqueue);

   if (subqueue == PANVK_SUBQUEUE_COMPUTE)
      cs_wait_slot(b, SB_ID(DEFERRED_SYNC));

   cmd->state.pipeline_stats.base = panvk_query_report_dev_addr(pool, query);
   cmd->state.pipeline_stats.flags = pool->vk.pipeline_statistics;

   reset_multi_report_queries(b, pool, query, 1);
   cs_flush_stores(b);
}

static void
panvk_cmd_end_stats_query(struct panvk_cmd_buffer *cmd,
                          struct panvk_query_pool *pool, uint32_t query)
{
   cmd->state.pipeline_stats.base = 0;
   cmd->state.pipeline_stats.flags = 0;

   /* rk3588gpu-win：只含 COMPUTE_SHADER_INVOCATIONS_BIT 的池子整条闭环在计算子队列
    * 上，不碰 VT/FRAG 流。 */
   if (panvk_stats_query_is_compute_only(pool->vk.pipeline_statistics)) {
      const uint32_t n_views =
         cmd->state.gfx.render.in_render_pass
            ? MAX2(1, util_bitcount(cmd->state.gfx.render.view_mask))
            : 1;

      if (n_views > 1) {
         assert(query + n_views <= pool->vk.query_count);

         struct cs_builder *b =
            panvk_get_cs_builder(cmd, PANVK_SUBQUEUE_COMPUTE);

         reset_multi_report_queries(b, pool, query + 1, n_views - 1);
         cs_flush_stores(b);
      }

      for (uint32_t i = 0; i < n_views; i++)
         panvk_cmd_signal_stats_available_on_compute(cmd, pool, query + i);
      return;
   }

   /* 顶点/分块流上的计数：等内核与 pre-GS 写完，并维护只读缓存。 */
   panvk_per_arch(cmd_flush_pending_sync)(cmd, PANVK_SUBQUEUE_VERTEX_TILER);
   panvk_per_arch(cmd_gs_compute_barrier)(cmd);

   /* rk3588gpu-win：不含片元调用位的池子，计数全在顶点/分块流上，照旧在这条
    * 流上收尾。 */
   if (!panvk_stats_pool_has_fs_invocations(pool)) {
      /* 多视图渲染通道里，规范要求一条查询占视图数个连续结果，只有第一条有意义。
       * 照 hk：第一条仍然置可用位，其余各条的报告写 0 并置可用位。视图数只在
       * 渲染通道里取；view_mask 只在 BeginRendering 赋值、EndRendering 不清。 */
      const uint32_t n_views =
         cmd->state.gfx.render.in_render_pass
            ? MAX2(1, util_bitcount(cmd->state.gfx.render.view_mask))
            : 1;

      if (n_views > 1) {
         assert(query + n_views <= pool->vk.query_count);

         struct cs_builder *b =
            panvk_get_cs_builder(cmd, PANVK_SUBQUEUE_VERTEX_TILER);

         reset_multi_report_queries(b, pool, query + 1, n_views - 1);
         cs_flush_stores(b);

         for (uint32_t i = 1; i < n_views; i++)
            panvk_cmd_signal_query_available(cmd, pool, query + i);
      }

      panvk_cmd_signal_query_available(cmd, pool, query);
      return;
   }

   /* 含片元调用位：结束链发在片元子队列上，排在片元作业之后。
    *
    * 渲染通道内记录的 End 要等 EndRendering 发出片元作业，推迟到那里收尾；渲染
    * 通道外的 End 在片元作业已经发出之后，直接发在这条流上。判据取"EndRendering
    * 会不会发写统计计数的片元作业"：渲染通道里已经画过（fbds 已建），或者继承了
    * 渲染上下文（次级命令缓冲、恢复的渲染通道）。一次都没画过的渲染通道没有待发
    * 的片元作业，直接在这一段收尾；只有 LOAD_OP_CLEAR 的渲染通道在 EndRendering
    * 也发清零用的片元作业，但它不写统计计数，不推迟。
    *
    * 视图数另按"在不在渲染通道里"取：view_mask 只在 BeginRendering 赋值、
    * EndRendering 不清，不能拿它代替这个标志。
    */
   const bool defer_to_end_rendering = cmd->state.gfx.render.fbds.gpu ||
                                       inherits_render_ctx(cmd);
   const uint32_t n_views =
      cmd->state.gfx.render.in_render_pass
         ? MAX2(1, util_bitcount(cmd->state.gfx.render.view_mask))
         : 1;

   /* 第一个视图之外的报告写 0：这些报告没有计数写，写的次序不受片元作业影响，
    * 但要排在置可用位之前。 */
   if (n_views > 1) {
      assert(query + n_views <= pool->vk.query_count);

      struct cs_builder *b =
         panvk_get_cs_builder(cmd, PANVK_SUBQUEUE_FRAGMENT);

      reset_multi_report_queries(b, pool, query + 1, n_views - 1);
      cs_flush_stores(b);
   }

   for (uint32_t i = 0; i < n_views; i++) {
      if (defer_to_end_rendering)
         panvk_cmd_defer_stats_available(cmd, pool, query + i);
      else
         panvk_cmd_signal_stats_available_on_fragment(cmd, pool, query + i);
   }
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdResetQueryPool)(VkCommandBuffer commandBuffer,
                                  VkQueryPool queryPool, uint32_t firstQuery,
                                  uint32_t queryCount)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmd, commandBuffer);
   VK_FROM_HANDLE(panvk_query_pool, pool, queryPool);

   if (queryCount == 0)
      return;

   switch (pool->vk.query_type) {
   case VK_QUERY_TYPE_OCCLUSION:
   case VK_QUERY_TYPE_PRIMITIVES_GENERATED_EXT:
   case VK_QUERY_TYPE_MESH_PRIMITIVES_GENERATED_EXT:
   case VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT:
   case VK_QUERY_TYPE_PIPELINE_STATISTICS:
#if PAN_ARCH >= 10
   /* 加速结构的四种属性查询每条一个报告加一个可用标志，清零与遮挡查询同一模板
    * （报告与可用标志都清，报告随后由写属性的命令从结构头部搬入）。 */
   case VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR:
   case VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SERIALIZATION_SIZE_KHR:
   case VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SERIALIZATION_BOTTOM_LEVEL_POINTERS_KHR:
   case VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SIZE_KHR:
   /* 微贴图的两种属性查询与加速结构的属性查询同布局，走同一条路径。 */
   case VK_QUERY_TYPE_MICROMAP_COMPACTED_SIZE_EXT:
   case VK_QUERY_TYPE_MICROMAP_SERIALIZATION_SIZE_EXT:
#endif
#if defined(_WIN32)
   /* rk3588gpu-win：结果状态查询与遮挡查询同款，清零走同一条路径
    * （报告与可用标志都清，报告随后由视频队列的工作线程写）。 */
   case VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR:
   /* rk3588gpu-win：编码反馈查询同样按每条的报告个数清零（模板见
    * panvk_cmd_reset_queries）。 */
   case VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR:
#endif
   {
      panvk_cmd_reset_queries(cmd, pool, firstQuery, queryCount);
      break;
   }
   case VK_QUERY_TYPE_TIMESTAMP: {
      panvk_cmd_reset_timestamp_queries(cmd, pool, firstQuery, queryCount);
      break;
   }
   default:
      UNREACHABLE("Unsupported query type");
   }
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdBeginQueryIndexedEXT)(VkCommandBuffer commandBuffer,
                                        VkQueryPool queryPool, uint32_t query,
                                        VkQueryControlFlags flags,
                                        uint32_t index)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmd, commandBuffer);
   VK_FROM_HANDLE(panvk_query_pool, pool, queryPool);

   /* rk3588gpu-win：index 是流号，只有流输出查询与图元生成查询用；其它查询按
    * 规范必须是 0。 */
   if (pool->vk.query_type != VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT &&
       pool->vk.query_type != VK_QUERY_TYPE_PRIMITIVES_GENERATED_EXT)
      assert(index == 0);

   switch (pool->vk.query_type) {
   case VK_QUERY_TYPE_OCCLUSION: {
      panvk_cmd_begin_occlusion_query(cmd, pool, query, flags);
      break;
   }
   case VK_QUERY_TYPE_PRIMITIVES_GENERATED_EXT: {
      assert(index < PANVK_PRIMS_GENERATED_STREAMS);
      panvk_cmd_begin_prims_generated_query(cmd, pool, query, index);
      break;
   }
   case VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT: {
      assert(index < MAX_XFB_BUFFERS);
      panvk_cmd_begin_xfb_query(cmd, pool, query, index);
      break;
   }
   case VK_QUERY_TYPE_MESH_PRIMITIVES_GENERATED_EXT: {
      panvk_cmd_begin_mesh_prims_query(cmd, pool, query);
      break;
   }
   case VK_QUERY_TYPE_PIPELINE_STATISTICS: {
      panvk_cmd_begin_stats_query(cmd, pool, query);
      break;
   }
   default:
      UNREACHABLE("Unsupported query type");
   }
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdEndQueryIndexedEXT)(VkCommandBuffer commandBuffer,
                                      VkQueryPool queryPool, uint32_t query,
                                      uint32_t index)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmd, commandBuffer);
   VK_FROM_HANDLE(panvk_query_pool, pool, queryPool);

   /* rk3588gpu-win：index 是流号，只有流输出查询与图元生成查询用；其它查询按
    * 规范必须是 0。 */
   if (pool->vk.query_type != VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT &&
       pool->vk.query_type != VK_QUERY_TYPE_PRIMITIVES_GENERATED_EXT)
      assert(index == 0);

   switch (pool->vk.query_type) {
   case VK_QUERY_TYPE_OCCLUSION: {
      panvk_cmd_end_occlusion_query(cmd, pool, query);
      break;
   }
   case VK_QUERY_TYPE_PRIMITIVES_GENERATED_EXT: {
      assert(index < PANVK_PRIMS_GENERATED_STREAMS);
      panvk_cmd_end_prims_generated_query(cmd, pool, query, index);
      break;
   }
   case VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT: {
      assert(index < MAX_XFB_BUFFERS);
      panvk_cmd_end_xfb_query(cmd, pool, query, index);
      break;
   }
   case VK_QUERY_TYPE_MESH_PRIMITIVES_GENERATED_EXT: {
      panvk_cmd_end_mesh_prims_query(cmd, pool, query);
      break;
   }
   case VK_QUERY_TYPE_PIPELINE_STATISTICS: {
      panvk_cmd_end_stats_query(cmd, pool, query);
      break;
   }
   default:
      UNREACHABLE("Unsupported query type");
   }
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdWriteTimestamp2)(VkCommandBuffer commandBuffer,
                                   VkPipelineStageFlags2 stage,
                                   VkQueryPool queryPool, uint32_t query)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmd, commandBuffer);
   VK_FROM_HANDLE(panvk_query_pool, pool, queryPool);

   panvk_cmd_write_timestamp_query(cmd, stage, pool, query);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdCopyQueryPoolResults)(
   VkCommandBuffer commandBuffer, VkQueryPool queryPool, uint32_t firstQuery,
   uint32_t queryCount, VkBuffer dstBuffer, VkDeviceSize dstOffset,
   VkDeviceSize stride, VkQueryResultFlags flags)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmd, commandBuffer);
   VK_FROM_HANDLE(panvk_query_pool, pool, queryPool);
   VK_FROM_HANDLE(panvk_buffer, dst_buffer, dstBuffer);

   uint64_t dst_buffer_addr = panvk_buffer_gpu_ptr(dst_buffer, dstOffset);

   switch (pool->vk.query_type) {
   case VK_QUERY_TYPE_OCCLUSION:
   case VK_QUERY_TYPE_PRIMITIVES_GENERATED_EXT:
   case VK_QUERY_TYPE_MESH_PRIMITIVES_GENERATED_EXT:
   case VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT:
   case VK_QUERY_TYPE_PIPELINE_STATISTICS:
#if PAN_ARCH >= 10
   /* 加速结构的四种属性查询与遮挡查询同一布局（一条结果 = 一个 64 位报告加一个
    * 可用标志），走同一个复制路径；报告由写属性的命令在计算流上写。 */
   case VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR:
   case VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SERIALIZATION_SIZE_KHR:
   case VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SERIALIZATION_BOTTOM_LEVEL_POINTERS_KHR:
   case VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SIZE_KHR:
   /* 微贴图的两种属性查询与加速结构的属性查询同布局，走同一条路径。 */
   case VK_QUERY_TYPE_MICROMAP_COMPACTED_SIZE_EXT:
   case VK_QUERY_TYPE_MICROMAP_SERIALIZATION_SIZE_EXT:
#endif
#if defined(_WIN32)
   /* rk3588gpu-win：结果状态查询与遮挡查询同一布局（一条结果 = 一个
    * 64 位报告加一个可用标志），走同一个复制路径；报告由视频队列的工作线程写，
    * 3D 队列这里只按可用标志搬字。 */
   case VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR:
   /* rk3588gpu-win：编码反馈查询的值按 feedback_count 搬（启用的反馈
    * 位各一个值，与管线统计同一写法），逐条查询的寻址按 query_stride 步进；带
    * WITH_STATUS 时另从 status_mem 搬状态字，写在值之后。存储与布局见
    * panvk_query_pool.h 与 panvk_query_copy.h。 */
   case VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR:
#endif
   {
      panvk_copy_query_results(cmd, pool, firstQuery, queryCount,
                               dst_buffer_addr, stride, flags);
      break;
   }
#if PAN_ARCH >= 10
   case VK_QUERY_TYPE_TIMESTAMP: {
      panvk_copy_timestamp_query_results(cmd, pool, firstQuery, queryCount,
                                         dst_buffer_addr, stride, flags);
      break;
   }
#endif
   default:
      UNREACHABLE("Unsupported query type");
   }
}

#if PAN_ARCH >= 10
/* 加速结构写之后、命令流读取之前的屏障。本命令读取的头部由之前的构建或拷贝写
 * 成，两者都在计算子队列上，源侧两个阶段都落在计算子队列（见
 * csf/panvk_vX_cmd_buffer.c 的屏障换算）；目的侧的读取发生在计算命令流上
 * （panvk_cmd_reset_queries、copy_result_batch 一类），与 panvk_vX_acceleration-
 * structure.c 的拷贝同一写法。 */
static void
panvk_cmd_barrier_as_write_to_shader_read(VkCommandBuffer commandBuffer)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmd, commandBuffer);
   struct panvk_device *dev = to_panvk_device(cmd->vk.base.device);

   const VkMemoryBarrier2 barrier = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
      .srcStageMask =
         VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
         VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_COPY_BIT_KHR,
      .srcAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
      .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
      .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT,
   };
   const VkDependencyInfo info = {
      .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
      .memoryBarrierCount = 1,
      .pMemoryBarriers = &barrier,
   };

   dev->vk.dispatch_table.CmdPipelineBarrier2(commandBuffer, &info);
}

/* 四种加速结构属性查询的写入：从加速结构头部的四个字段各搬 8 字节进报告。
 * 照 RADV 的 radv_CmdWriteAccelerationStructuresPropertiesKHR（mesa:src/amd/
 * vulkan/radv_query.c，按加速结构四种类型查偏移的那一段）：压缩后大小、序列化
 * 大小、当前大小与实例个数（instance_count 即序列化头后的底层指针个数；底层
 * 结构没有实例结点，指针个数按头部就是 0，不用另写）。PanVK 没有命令处理器
 * 搬字的报文（RADV 用 CP 的 COPY_DATA），搬字用命令流上的 load/store：先等
 * 加速结构的写完成，再逐条把字段搬进报告，报告写完刷缓存，最后逐条置可用
 * 标志（次序照 panvk_cmd_signal_query_available：报告的缓存写回生效之后，
 * 读到非 0 可用标志的一侧才能读到最终报告值）。 */
VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdWriteAccelerationStructuresPropertiesKHR)(
   VkCommandBuffer commandBuffer, uint32_t accelerationStructureCount,
   const VkAccelerationStructureKHR *pAccelerationStructures,
   VkQueryType queryType, VkQueryPool queryPool, uint32_t firstQuery)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmd, commandBuffer);
   VK_FROM_HANDLE(panvk_query_pool, pool, queryPool);

   if (accelerationStructureCount == 0)
      return;

   uint64_t field_offset;
   switch (queryType) {
   case VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR:
      field_offset = offsetof(struct pan_accel_struct_header, compacted_size);
      break;
   case VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SERIALIZATION_SIZE_KHR:
      field_offset = offsetof(struct pan_accel_struct_header, serialization_size);
      break;
   case VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SERIALIZATION_BOTTOM_LEVEL_POINTERS_KHR:
      field_offset = offsetof(struct pan_accel_struct_header, instance_count);
      break;
   case VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SIZE_KHR:
      field_offset = offsetof(struct pan_accel_struct_header, size);
      break;
   default:
      UNREACHABLE("Unsupported acceleration structure query type");
   }

   panvk_cmd_barrier_as_write_to_shader_read(commandBuffer);

   struct cs_builder *b = panvk_get_cs_builder(cmd, PANVK_SUBQUEUE_COMPUTE);

   struct cs_index src = cs_scratch_reg64(b, 0);
   struct cs_index report = cs_scratch_reg64(b, 2);
   struct cs_index value = cs_scratch_reg64(b, 4);
   struct cs_index syncobj = cs_scratch_reg64(b, 6);
   struct cs_index flush_val = cs_scratch_reg32(b, 8);

   for (uint32_t i = 0; i < accelerationStructureCount; i++) {
      VK_FROM_HANDLE(vk_acceleration_structure, as, pAccelerationStructures[i]);

      cs_move64_to(b, src, vk_acceleration_structure_get_va(as) + field_offset);
      cs_move64_to(b, report, panvk_query_report_dev_addr(pool, firstQuery + i));
      cs_load64_to(b, value, src, 0);
      cs_store64(b, value, report, 0);
   }

   /* 报告先落内存再刷缓存，可用标志在缓存写回生效之后才置。 */
   cs_flush_stores(b);

   cs_move32_to(b, flush_val, 0);
   cs_flush_caches(b, MALI_CS_FLUSH_MODE_CLEAN, MALI_CS_FLUSH_MODE_CLEAN,
                   MALI_CS_OTHER_FLUSH_MODE_NONE, flush_val,
                   cs_defer(SB_IMM_MASK, SB_ID(DEFERRED_FLUSH)));
   cs_move32_to(b, flush_val, 1);

   for (uint32_t i = 0; i < accelerationStructureCount; i++) {
      cs_move64_to(b, syncobj, panvk_query_available_dev_addr(pool, firstQuery + i));
      cs_sync32_set(b, true, MALI_CS_SYNC_SCOPE_CSG, flush_val, syncobj,
                    cs_defer(SB_MASK(DEFERRED_FLUSH), SB_ID(DEFERRED_SYNC)));
   }
}
#endif
