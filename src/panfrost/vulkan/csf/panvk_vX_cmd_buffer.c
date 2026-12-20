/*
 * Copyright © 2021 Collabora Ltd.
 *
 * Derived from tu_cmd_buffer.c which is:
 * Copyright © 2016 Red Hat.
 * Copyright © 2016 Bas Nieuwenhuizen
 * Copyright © 2015 Intel Corporation
 *
 * SPDX-License-Identifier: MIT
 */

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

#ifdef PAN_WDDM
#include "lib/kmod/pan_wddm_kmod.h"   /* 一致性判别实验的开关查询 */
#endif
#include "pan_props.h"
#include "pan_samples.h"
#include "poly/geometry.h"

#include "util/bitscan.h"
#include "util/log.h"
#include "util/u_atomic.h"
#include "vk_descriptor_update_template.h"
#include "vk_format.h"
#include "vk_synchronization.h"

/*
 * rk3588gpu-win：TLS（线程栈）按命令池共享一块，只增不减，返回它的 GPU 地址。
 *
 * 为什么要共享：TLS 按核号范围乘每核 TLS 实例数分配，本板 core_id_range 为
 * 19、每核 2048 个实例（每核最大线程数，见 panvk_tls_layout.h），每线程 4 KiB
 * 栈时一块就是 152 MiB。各命令缓冲各分一块时，llama.cpp 一张计算图约 10 个
 * 命令缓冲同时存活，合计超过 GPU VA 堆。
 *
 * 为什么可以共享：上游同一命令缓冲里，各子队列的作业与各派发本来就并发共用
 * 同一块 TLS（派发的 TSD 只换栈大小，基址取自命令缓冲的 TLS 描述符），跨命令
 * 缓冲共用是同一种用法。块按本池见过的最大需求分配，换大块时旧块由仍引用它的
 * 命令缓冲保活。命令池由应用外部同步，这里不加锁。
 *
 * 退路：每核实例数与核号范围都由硬件定，栈就是整块的
 * 大小，一块要得比自己所在 VA 堆的最大空洞还大时，分配必然失败——而开发板上
 * 一次就要了 0x98000000 字节（每线程 64 KiB 栈 × 2048 × 19），通用分配失败行只
 * 写总字节数，读不出这个数是哪几项乘出来的。所以先拿最大空洞比一次：放不下就
 * 不再把整块交给分配器，写一行带每核实例数、核号范围、每线程栈与最大着色器
 * tls_size 的诊断，这一次按可恢复的错误返回——只有这一个命令缓冲以
 * VK_ERROR_OUT_OF_DEVICE_MEMORY 结束，池里已有的块与之后更小的需求不受影响。
 * 能不能缩，看文件头：实例数不能调小，栈由着色器的暂存区与溢出定（编译侧的
 * 修法见 pan_scratch_layout.h）。
 *
 * 交给硬件的基址必须配同一套布局：描述符的 TLS Size 字段按 16 << shift 编码每线程
 * 栈，硬件拿它乘每核实例数排各核号的分区；分配也必须按这个数（panvk_tls_layout.h
 * 的 panvk_tls_stack_shift／panvk_tls_decode_stack_bytes，emit_tls 里断言两处相等）。
 * 两处不一致时末尾的核号分区整个落在块外，那一侧的第一个线程栈访存就是一次页错误
 * （本板报在 18 号核）。所以交出块之前再按编码核一次覆盖（panvk_tls_layout_covers）：
 * 覆盖不了与租不到块同样处理——只有这一个命令缓冲以 VK_ERROR_OUT_OF_DEVICE_MEMORY
 * 结束，不把作业发到一个装不下它的块上。
 */
static uint64_t
get_shared_tls(struct panvk_cmd_buffer *cmdbuf, uint64_t size,
               uint32_t stack_bytes, unsigned stack_shift, uint32_t instances,
               unsigned core_id_range)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   struct panvk_cmd_pool *pool =
      container_of(cmdbuf->vk.pool, struct panvk_cmd_pool, vk);

   /* 池里的块只增不减：够大就直接用 */
   if (!pool->shared_tls || pan_kmod_bo_size(pool->shared_tls->bo) < size) {
      const uint64_t largest_free = panvk_va_largest_free(dev);

      /* 放不下时不再把整块交给分配器（它必然失败），这一次按可恢复的错误返回 */
      if (!panvk_tls_fits(size, largest_free)) {
         /* 同一个进程里只写第一次的原因行，之后只按这个错误结束命令缓冲 */
         static unsigned reported;
         char line[PANVK_REFUSAL_LINE_MAX];

         if (p_atomic_inc_return(&reported) == 1) {
            panvk_tls_format_refusal(line, sizeof(line), stack_bytes, instances,
                                     core_id_range,
                                     cmdbuf->state.tls.info.tls.size, size,
                                     largest_free);
            mesa_loge("%s", line);
         }

         vk_command_buffer_set_error(&cmdbuf->vk, VK_ERROR_OUT_OF_DEVICE_MEMORY);
         return 0;
      }

      /* 要得比池里那块大：换新块，池与这个命令缓冲都指到新块（旧块由仍引用它的
       * 命令缓冲保活，这里只放掉池那一份引用） */
      struct panvk_priv_bo *bo;
      VkResult result = panvk_priv_bo_create_labeled(
         dev, size,
         panvk_device_adjust_internal_bo_flags(dev, PAN_KMOD_BO_FLAG_NO_MMAP),
         VK_SYSTEM_ALLOCATION_SCOPE_OBJECT, "Command pool shared TLS", &bo);

      if (result != VK_SUCCESS) {
         vk_command_buffer_set_error(&cmdbuf->vk, result);
         return 0;
      }

      panvk_priv_bo_unref(pool->shared_tls);
      pool->shared_tls = bo;
   }

   if (cmdbuf->shared_tls != pool->shared_tls) {
      panvk_priv_bo_unref(cmdbuf->shared_tls);
      cmdbuf->shared_tls = panvk_priv_bo_ref(pool->shared_tls);
   }

   /* 描述符里写的是块基址，硬件按描述符的栈大小编码排分区：交出去的块必须覆盖按
    * 同一编码算出的布局，否则末尾的核号落在块外（见 panvk_tls_layout.h 文件头）。
    * 池里的块按本池见过的最大需求分配，正常路径必然覆盖；这一支是防止将来某处
    * 只抬了编码、没抬分配，或者分配按别的公式算 */
   if (!panvk_tls_layout_covers(pan_kmod_bo_size(cmdbuf->shared_tls->bo),
                                stack_shift, instances, core_id_range)) {
      static unsigned reported_layout;
      char line[PANVK_REFUSAL_LINE_MAX];

      if (p_atomic_inc_return(&reported_layout) == 1) {
         panvk_tls_format_refusal(line, sizeof(line), stack_bytes, instances,
                                  core_id_range,
                                  cmdbuf->state.tls.info.tls.size, size,
                                  pan_kmod_bo_size(cmdbuf->shared_tls->bo));
         mesa_loge("%s", line);
      }

      vk_command_buffer_set_error(&cmdbuf->vk, VK_ERROR_OUT_OF_DEVICE_MEMORY);
      return 0;
   }

   return cmdbuf->shared_tls->addr.dev;
}

/* rk3588gpu-win：RK_VK_TESS_DIAG=1 时写一行这块 TLS 的地址、大小、每线程栈、每核实例
 * 数与各核分区，供与内核驱动日志里的页错误地址对照（换算见
 * panvk_tls_layout.h）。前 16 次与之后每 1024 次写一行。 */
static void
tls_diag(const struct panvk_cmd_buffer *cmdbuf,
         const struct pan_kmod_dev_props *props, uint64_t base, uint64_t size,
         uint32_t stack_bytes, uint32_t instances, unsigned core_id_range)
{
   static unsigned counter;
   unsigned n = p_atomic_inc_return(&counter);

   /* RK_VK_TLS_DIAG_ALL=1 时不采样：页错误落在第 16 次之后就没法按地址回查 */
   if (!panvk_tls_env()->diag_all && n > 16 && (n % 1024) != 0)
      return;

   /* 每个有核的核号一段：固定上界的缓冲（不用 VLA，MSVC cl 编不过），核数超过上界
    * 时断言；真的写满时补省略标记，不静默截断 */
   const uint64_t present = props->shader_present;
   char regions[PANVK_DIAG_MAX_CORES * PANVK_DIAG_REGION_CHARS + 8];
   size_t len = 0;
   unsigned cores = util_bitcount64(present);

   assert(cores <= PANVK_DIAG_MAX_CORES);
   (void)cores;
   uint64_t mask = present;
   bool truncated = false;

   regions[0] = '\0';
   while (mask) {
      unsigned core = u_bit_scan64(&mask);
      uint64_t start, end;

      panvk_tls_core_region(base, stack_bytes, instances, core, &start, &end);
      int w = snprintf(regions + len, sizeof(regions) - len,
                       "%score %u [0x%" PRIx64 ", 0x%" PRIx64 ")",
                       len ? ", " : "", core, start, end);
      if (w < 0)
         break;
      if ((size_t)w >= sizeof(regions) - len) {
         truncated = true;
         break;
      }
      len += (size_t)w;
   }

   if (truncated)
      snprintf(regions + len, sizeof(regions) - len, ", ...");

   mesa_logi("panvk: TLS diag: command buffer %p shared TLS [0x%" PRIx64
             ", 0x%" PRIx64 ") %" PRIu64 " bytes; largest shader tls_size %u, "
             "%u bytes per thread, %u instances per core (max threads per "
             "core %u), core_id_range %u, shader_present 0x%" PRIx64
             "; %s (#%u)",
             (void *)cmdbuf, base, base + size, size,
             cmdbuf->state.tls.info.tls.size, stack_bytes, instances,
             props->max_threads_per_core, core_id_range, present, regions, n);
}

static void
emit_tls(struct panvk_cmd_buffer *cmdbuf)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(dev->vk.physical);
   const struct pan_kmod_dev_props *props = &phys_dev->kmod.dev->props;
   unsigned core_id_range;
   pan_query_core_count(props, &core_id_range);

   if (cmdbuf->state.tls.info.tls.size) {
      /* rk3588gpu-win：每核实例数与上游相同，取 pan_query_thread_tls_alloc；
       * RK_VK_TLS_INSTANCES_PER_CORE 只供开发板上对照。理由见
       * panvk_tls_layout.h 的文件头。 */
      const struct panvk_tls_env *env = panvk_tls_env();
      uint32_t instances = panvk_tls_instances_per_core(
         env->instances_override, pan_query_thread_tls_alloc(props));
      const uint32_t tls_size = cmdbuf->state.tls.info.tls.size;

      /* 每线程栈只有这一个数：分配按它，描述符的 TLS Size 字段（16 << shift）按它，
       * 硬件按它给每个核号排分区。两处各写一份公式就会在某个 tls_size 上差一档，
       * 末尾的核号（core_id_range - 1）分区落到块外（见 panvk_tls_layout.h） */
      const unsigned stack_shift = panvk_tls_stack_shift(tls_size);
      const uint32_t stack_bytes = panvk_tls_decode_stack_bytes(stack_shift);

      assert(stack_bytes == panvk_tls_stack_bytes(tls_size));

      /* 与 libpanfrost 的编码逐值相同。编译器不会产出超过 BI_VALHALL_TL_MAX_SIZE
       * （2 GiB）的 tls_size；超过时 pan_get_stack_shift 里 32 位的
       * DIV_ROUND_UP 会绕回成 16 字节，而这里的 shift 按 64 位算并饱和到 2 GiB
       * （少分配才是危险的一侧），两处因此只在 2 GiB 以内相等 */
      assert(tls_size > (1u << 31) || stack_bytes == 16u << stack_shift);
      assert(tls_size > (1u << 31) ||
             stack_shift == pan_get_stack_shift(tls_size));

      uint64_t size =
         panvk_tls_total_size(stack_bytes, instances, core_id_range);

      cmdbuf->state.tls.info.tls.ptr = get_shared_tls(
         cmdbuf, size, stack_bytes, stack_shift, instances, core_id_range);

      /* 整块放不下时命令缓冲已经置成错误：写一份「没有 TLS」的本地存储描述符，
       * 不留在描述符池里那份（可能是上一次录制留下的基址——发作业时命令流会把
       * 描述符的基址拷进每条作业的 TSD，留着就等于让着色器用一个没租到的块） */
      if (!cmdbuf->state.tls.info.tls.ptr) {
         cmdbuf->state.tls.info.tls.size = 0;
         if (cmdbuf->state.tls.desc.cpu)
            GENX(pan_emit_tls)(&cmdbuf->state.tls.info,
                               cmdbuf->state.tls.desc.cpu);
         return;
      }

      if (env->tess_diag)
         tls_diag(cmdbuf, props, cmdbuf->state.tls.info.tls.ptr, size,
                  stack_bytes, instances, core_id_range);
   }

   assert(!cmdbuf->state.tls.info.wls.size);

   if (cmdbuf->state.tls.desc.cpu) {
      GENX(pan_emit_tls)(&cmdbuf->state.tls.info, cmdbuf->state.tls.desc.cpu);
   }
}

/* rk3588gpu-win：段表里各条流落在哪些子队列 */
static uint32_t
cmdbuf_segmented_subqueues(const struct panvk_cmd_buffer *cmdbuf)
{
   uint32_t mask = 0;
   const unsigned nsegs = panvk_cmdbuf_segment_stream_count(cmdbuf);
   const struct panvk_cs_segment *segs = cmdbuf->segments.data;

   for (unsigned s = 0; s < nsegs; s++)
      mask |= BITFIELD_BIT(segs[s].subqueue);

   return mask;
}

/* rk3588gpu-win：把这条流此前缺席的进度号增量补进它的进度号寄存器。空流在
 * flush_sync_points 里被跳过、增量记在 pending_progress_sync 中；这条流第一次要
 * 发等待或真实工作时先补上，之后等待的目标点才算得对。 */
static void
emit_pending_progress_sync(struct panvk_cmd_buffer *cmdbuf, uint32_t subqueue)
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

/**
 * Write all sync point updates to seqno registers and reset the relative sync
 * points to 0.
 */
void
panvk_per_arch(cmd_flush_sync_points)(struct panvk_cmd_buffer *cmdbuf)
{
   const uint32_t seg_subqueues = cmdbuf_segmented_subqueues(cmdbuf);
   int32_t rel[PANVK_SUBQUEUE_COUNT];

   for (uint32_t j = 0; j < PANVK_SUBQUEUE_COUNT; j++)
      rel[j] = cmdbuf->state.cs[j].relative_sync_point;

   for (uint32_t i = 0; i < ARRAY_SIZE(cmdbuf->state.cs); i++) {
      struct cs_builder *b = panvk_get_cs_builder(cmdbuf, i);
      struct panvk_cs_state *cs_state = &cmdbuf->state.cs[i];

      if (!cs_is_valid(b)) {
         vk_command_buffer_set_error(&cmdbuf->vk,
                                     VK_ERROR_OUT_OF_DEVICE_MEMORY);
         return;
      }

      /* rk3588gpu-win：空且没有段的流不写进度号增量——写了这条流就不再是空的，
       * 会被 finish_cs 与提交路径当成一条要运行的流。增量攒进这条流的
       * pending_progress_sync，等它第一次启用时在 emit_pending_progress_sync 里补。
       * 命令缓冲结尾仍空着的子队列，其欠账由提交层的队列账本在下次出流前补成一条
       * prelude 流（见 panvk_queue_progress）。 */
      if (i != PANVK_SUBQUEUE_COMPUTE &&
          !panvk_sync_point_stream_needs_flush(
             cs_is_empty(b), (seg_subqueues & BITFIELD_BIT(i)) != 0)) {
         for (uint32_t j = 0; j < PANVK_SUBQUEUE_COUNT; j++)
            cs_state->pending_progress_sync[j] += rel[j];
         continue;
      }

      cs_update_progress_seqno(b) {
         for (uint32_t j = 0; j < PANVK_SUBQUEUE_COUNT; j++) {
            const int32_t rel_sync_point =
               rel[j] + cs_state->pending_progress_sync[j];

            if (!rel_sync_point)
               continue;

            cs_add64(b, cs_progress_seqno_reg(b, j), cs_progress_seqno_reg(b, j),
                     rel_sync_point);
            cmdbuf->state.progress_emitted[i][j] += (uint64_t)rel_sync_point;
            cs_state->pending_progress_sync[j] = 0;
         }
      }
   }

   for (uint32_t i = 0; i < ARRAY_SIZE(cmdbuf->state.cs); i++)
      cmdbuf->state.cs[i].relative_sync_point = 0;
}

static void
finish_cs(struct panvk_cmd_buffer *cmdbuf, uint32_t subqueue,
          uint32_t seg_subqueues)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   struct cs_builder *b = panvk_get_cs_builder(cmdbuf, subqueue);

   /* rk3588gpu-win：这条子队列本次没录任何命令、也没有切到它上面的段时不发结束
    * 指令：finish_cs 自己的等待、错误检查与刷缓存会把一条什么也不做的流送进提交，
    * 每次提交平白多一条流与一次信号（纯计算命令缓冲原来固定三条流）。提交路径按
    * cs_is_empty 判是否出流，cs_end 之后仍为空表示这条流从来没录过命令。
    *
    * 等待别的子队列的地方只对录过命令的子队列发同步，不会留下等不到的信号：
    * 屏障的源侧等待限定在本命令缓冲录过命令的子队列上（add_execution_dependency），
    * 查询收尾按 ts_written_sq_mask（finish_queries），时间戳清零只在要写的子队列上
    * （csf/panvk_vX_cmd_query.c）。含图形工作的命令缓冲三条流都有命令，行为与
    * 改动前相同。cs_root_chunk_size 与提交路径都要求 cs_end 已经调用过，这里照调。 */
   if (!panvk_cs_stream_needs_end(cs_is_empty(b),
                                  (seg_subqueues & BITFIELD_BIT(subqueue)) !=
                                     0)) {
      cs_end(&cmdbuf->state.cs[subqueue].builder);
      return;
   }

   cs_wait_slots(b, dev->csf.sb.all_mask);

   /* save CS error if non-zero */
   if (cmdbuf->vk.level == VK_COMMAND_BUFFER_LEVEL_PRIMARY) {
      struct cs_index sync_addr = cs_scratch_reg64(b, 0);
      struct cs_index error = cs_scratch_reg32(b, 2);

      cs_load64_to(b, sync_addr, cs_subqueue_ctx_reg(b),
                   offsetof(struct panvk_cs_subqueue_context, syncobjs));
      cs_load32_to(b, error, sync_addr,
                   sizeof(struct panvk_cs_sync64) * subqueue +
                      offsetof(struct panvk_cs_sync64, error));
      cs_flush_loads(b);

      cs_if(b, MALI_CS_CONDITION_NEQUAL, error) {
         cs_store32(b, error, cs_subqueue_ctx_reg(b),
                    offsetof(struct panvk_cs_subqueue_context, last_error));
         cs_flush_stores(b);
      }
   }

   /* We need a clean because descriptor/CS memory can be returned to the
    * command pool where they get recycled. If we don't clean dirty cache lines,
    * those cache lines might get evicted asynchronously and their content
    * pushed back to main memory after the CPU has written new stuff there. */
   struct cs_index flush_id = cs_scratch_reg32(b, 0);

   panvk_per_arch(panvk_instr_begin_work)(subqueue, cmdbuf,
                                          PANVK_INSTR_WORK_TYPE_FLUSH_CACHE);
   cs_move32_to(b, flush_id, 0);
   cs_flush_caches(b, MALI_CS_FLUSH_MODE_CLEAN, MALI_CS_FLUSH_MODE_CLEAN,
                   MALI_CS_OTHER_FLUSH_MODE_NONE, flush_id,
                   cs_defer(SB_IMM_MASK, SB_ID(IMM_FLUSH)));
   cs_wait_slot(b, SB_ID(IMM_FLUSH));
   struct panvk_instr_end_args instr_info_flush = {
      .flush_cache = {
         .l2 = MALI_CS_FLUSH_MODE_CLEAN,
         .lsc = MALI_CS_FLUSH_MODE_CLEAN,
         .other = MALI_CS_OTHER_FLUSH_MODE_NONE,
      }};
   panvk_per_arch(panvk_instr_end_work)(
      subqueue, cmdbuf, PANVK_INSTR_WORK_TYPE_FLUSH_CACHE, &instr_info_flush);

   /* If this is a secondary command buffer, we don't poison the reg file to
    * preserve the render pass context. We also don't poison the reg file if the
    * last render pass was suspended. In practice we could preserve only the
    * registers that matter, but this is a debug feature so let's keep things
    * simple with this all-or-nothing approach. */
   if (PANVK_DEBUG(CS) &&
       cmdbuf->vk.level != VK_COMMAND_BUFFER_LEVEL_SECONDARY &&
       !cmdbuf->state.gfx.render.suspended) {
      cs_update_cmdbuf_regs(b) {
         /* Poison all cmdbuf registers to make sure we don't inherit state from
          * a previously executed cmdbuf. */
         for (uint32_t i = 0; i <= PANVK_CS_REG_SCRATCH_END; i++)
            cs_move32_to(b, cs_reg32(b, i), 0xdead | i << 24);
      }
   }

   struct panvk_instr_end_args instr_info_cmdbuf = {.cmdbuf = {
                                                       .flags = cmdbuf->flags,
                                                    }};
   panvk_per_arch(panvk_instr_end_work)(
      subqueue, cmdbuf, PANVK_INSTR_WORK_TYPE_CMDBUF, &instr_info_cmdbuf);

   cs_end(&cmdbuf->state.cs[subqueue].builder);
}

/* rk3588gpu-win：把一个堆描述符单元的 base 补写成执行队列堆的起点、
 * bottom 清零。内核与参数块引用的都是这个单元（录制期地址已知），执行队列的堆
 * 录制期不知道，base 因此在执行时从子队列上下文取。清零写在使用 heap 的子队列
 * 上（顶点/分块）：几何与细分的计算都在它上面。清零之前不等前面的作业：它只写
 * 单元的 base 与 bottom、不写堆的内容，从堆分块的绘制各自先等再清（调用方的
 * force 语义）。
 */
static void
cmd_reset_poly_heap_cell(struct panvk_cmd_buffer *cmdbuf, uint64_t cell)
{
   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf,
                                          PANVK_SUBQUEUE_VERTEX_TILER);
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   struct cs_index cell_addr = cs_scratch_reg64(b, 0);
   struct cs_index heap_base = cs_scratch_reg64(b, 2);
   struct cs_index zero = cs_scratch_reg32(b, 4);

   cs_move64_to(b, cell_addr, cell);
   cs_load64_to(b, heap_base, cs_subqueue_ctx_reg(b),
                offsetof(struct panvk_cs_subqueue_context, poly_heap_buffer));
   cs_store64(b, heap_base, cell_addr, offsetof(struct poly_heap, base));
   cs_move32_to(b, zero, 0);
   cs_store32(b, zero, cell_addr, offsetof(struct poly_heap, bottom));
   cs_flush_stores(b);
}

uint64_t
panvk_per_arch(cmd_poly_heap_cell)(struct panvk_cmd_buffer *cmdbuf)
{
   if (cmdbuf->state.poly_heap_cell)
      return cmdbuf->state.poly_heap_cell;

   struct pan_ptr mem = panvk_cmd_alloc_dev_mem(cmdbuf, desc,
                                                sizeof(struct poly_heap), 16);
   if (!mem.gpu)
      return 0;

   panvk_poly_heap_cell_init(mem.cpu, PANVK_POLY_HEAP_SIZE);

   cmdbuf->state.poly_heap_cell = mem.gpu;
   return mem.gpu;
}

/* rk3588gpu-win：第一次用到本命令缓冲的堆描述符单元。堆本身
 * 每条 GPU 队列一块（csf/panvk_vX_gpu_queue.c 建队列时分配），命令缓冲引用的是
 * 自己的单元；每个主命令缓冲第一次用到时把单元的 bottom 清零、base 从子队列
 * 上下文补写成执行队列堆的起点，前一次提交的分配不累积到这一次。
 *
 * 次级命令缓冲记录时不发这第一次清零：它可能先于主命令缓冲的其他绘制执行，
 * 清零会抹掉前面已经分出去的块。单元本身照分（内核与参数块引用它的地址，执行期
 * 才填 base），清零由主命令缓冲在执行它之前按这条单元补（CmdExecuteCommands）。
 *
 * force 为真时不管本命令缓冲是否用过都发清零：间接绘制与图元重启的每次绘制
 * 都从堆的起点分块，不清会一次一次累积到 64 MiB。次级命令缓冲里也发；调用方在
 * 它之前已经等过这条命令流上的上一次绘制，清零不会抹掉还在读的块。
 */
VkResult
panvk_per_arch(cmd_init_poly_heap)(struct panvk_cmd_buffer *cmdbuf, bool force)
{
   const bool secondary =
      cmdbuf->vk.level == VK_COMMAND_BUFFER_LEVEL_SECONDARY;
   const struct panvk_poly_heap_init plan = panvk_poly_heap_init_plan(
      cmdbuf->state.uses_poly_heap, force, secondary);

   /* 已经用过 heap，也不必每次清 */
   if (!plan.alloc_cell)
      return VK_SUCCESS;

   /* 次级命令缓冲记录期只推迟清零，单元照分：执行它的主命令缓冲要按这条单元清零与
    * 补写 base，没有单元就无法执行（见 panvk_poly_heap.h） */
   const uint64_t cell = panvk_per_arch(cmd_poly_heap_cell)(cmdbuf);
   if (!cell)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   if (plan.reset_here)
      cmd_reset_poly_heap_cell(cmdbuf, cell);

   cmdbuf->state.uses_poly_heap = true;

   return VK_SUCCESS;
}

static void
finish_queries(struct panvk_cmd_buffer *cmdbuf)
{
   enum panvk_subqueue_id signal_queue = PANVK_QUERY_TS_INFO_SUBQUEUE;

   /* rk3588gpu-win：只等确实写过时间戳的子队列。原来无条件等另外两条子队列，
    * 纯计算命令缓冲因此在自己的片元/顶点流上凭空多出自等与进度号加法——两条空流
    * 每次提交各拆一次提交与一次信号，时间戳也被迫落进它们。本命令缓冲（含执行的
    * 次级命令缓冲）没写过的子队列上没有要等的存。 */
   const uint32_t wait_subqueue_mask =
      panvk_query_ts_finish_wait_subqueue_mask(
         cmdbuf->state.ts_written_sq_mask);

   struct cs_builder *b = panvk_get_cs_builder(cmdbuf, signal_queue);
   struct cs_index next = cs_scratch_reg64(b, 6);
   struct cs_index syncobj = cs_scratch_reg64(b, 2);
   struct cs_index signal_val = cs_scratch_reg32(b, 4);

   cs_load64_to(
      b, next, cs_subqueue_ctx_reg(b),
      offsetof(struct panvk_cs_subqueue_context, render.ts_done_chain.head));

   /* If there are queries to signal, wait for other subqueues before
    * signalling the syncobjs. */
   if (wait_subqueue_mask) {
      struct panvk_cs_deps deps = {0};
      deps.dst[signal_queue].wait_subqueue_mask = wait_subqueue_mask;
      deps.dst[signal_queue].conditional = true;
      deps.dst[signal_queue].cond_value = next;
      deps.dst[signal_queue].cond = MALI_CS_CONDITION_NEQUAL;
      /* Wait for DEFERRED_SYNC in addition to LS so that we don't overtake the
       * deferred SYNC_ADDs added after frag jobs. */
      u_foreach_bit(i, wait_subqueue_mask)
         deps.src[i].wait_sb_mask = SB_MASK(LS) | SB_MASK(DEFERRED_SYNC);
      panvk_per_arch(emit_barrier)(cmdbuf, deps);
   }

   cs_single_link_list_for_each_from(b, next, struct panvk_cs_timestamp_query,
                                     node) {
      cs_load64_to(b, syncobj, next,
                   offsetof(struct panvk_cs_timestamp_query, avail));

      cs_move32_to(b, signal_val, 1);
      cs_sync32_set(b, true, MALI_CS_SYNC_SCOPE_CSG, signal_val, syncobj,
                    cs_defer(SB_IMM_MASK, SB_ID(DEFERRED_SYNC)));
   }

   cs_move64_to(b, next, 0);
   cs_store64(
      b, next, cs_subqueue_ctx_reg(b),
      offsetof(struct panvk_cs_subqueue_context, render.ts_done_chain.head));
   cs_flush_stores(b);
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_per_arch(EndCommandBuffer)(VkCommandBuffer commandBuffer)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);

   /* Finishing queries requires a barrier. We don't want to do that more
    * often than necessary. At the end of a primary is usually enough.
    * Additionally, simultaneous use secondaries also need to flush if they
    * contain timestamp query writes to avoid adding the same node more than
    * once into panvk_cs_subqueue_context::render.ts_chain. */
   const bool sim_use_sec_with_ts =
      cmdbuf->vk.level == VK_COMMAND_BUFFER_LEVEL_SECONDARY &&
      (cmdbuf->flags & VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT) &&
      cmdbuf->state.contains_timestamp_queries;
   if (cmdbuf->vk.level == VK_COMMAND_BUFFER_LEVEL_PRIMARY ||
       unlikely(sim_use_sec_with_ts))
      finish_queries(cmdbuf);

   /* 注意：从未启用、也没有段的 VT/FRAG 上残留的 pending_wait/cache 到这里直接
    * 丢弃是正确的——它们只是对空目标子队列的等待/缓存刷新，没有任何本命令缓冲
    * 的工作会消费它们；有真实工作或事件命令时它们早已在 cmd_flush_pending_sync
    * 里按顺序发出，不会静默丢失。 */
   emit_tls(cmdbuf);
   panvk_per_arch(cmd_flush_sync_points)(cmdbuf);

   /* 切出的段各占一条流：这些子队列即使根块为空也要发结束指令（提交路径按同一
    * 判据出流）。 */
   const uint32_t seg_subqueues = cmdbuf_segmented_subqueues(cmdbuf);

   for (uint32_t i = 0; i < ARRAY_SIZE(cmdbuf->state.cs); i++) {
      struct cs_builder *b = &cmdbuf->state.cs[i].builder;

      if (!cs_is_valid(b)) {
         vk_command_buffer_set_error(&cmdbuf->vk,
                                     VK_ERROR_OUT_OF_DEVICE_MEMORY);
      } else {
         finish_cs(cmdbuf, i, seg_subqueues);
      }
   }

   /* 进度补偿 prelude 流的内存不再预留/复用于命令缓冲：由队列提交层按每次提交
    * 独立分配临时缓冲承载，避免同 cmdbuf 重复或并发提交时相互覆盖。 */
   panvk_pool_flush_maps(&cmdbuf->cs_pool);
   panvk_pool_flush_maps(&cmdbuf->desc_pool);

   return vk_command_buffer_end(&cmdbuf->vk);
}

/* 加速结构的构建与拷贝都在计算子队列上执行。panvk_get_subqueue_stages 只列了
 * 计算、传输与条件渲染，这里把这两个阶段补进计算子队列的掩码；屏障的源、目的
 * 阶段换算与缓存刷新的阶段过滤都经这个函数。
 *
 * 光追着色器同样在计算子队列上执行（派发就是一次计算派发，见
 * csf/panvk_vX_cmd_trace_rays.c），它的阶段位一并补进来。
 *
 * 微贴图的构建（vkCmdBuildMicromapsEXT）与拷贝也落在计算子队列上（构建与拷贝都是
 * 计算派发，见 panvk_micromap.c），MICROMAP_BUILD 阶段一并补进来。微贴图的读写在
 * 访问换算里有对应项（MICROMAP_READ/WRITE，vk_synchronization_helpers.c 里与
 * 加速结构的读同样按着色器存储访问处理，不需要额外的缓存操作）。
 *
 * 间接命令的读也在这条子队列上：光追的两种间接派发先由计算子队列读应用的三个
 * 维度（换算着色器），再由命令流读驱动写好的组数。这些读发生在 DRAW_INDIRECT
 * 阶段（VKS chapters/synchronization.adoc
 * 第 994～1001 行：INDIRECT_COMMAND_READ 的读 access 在处理间接绘制、派发或光追
 * 命令时出现，落在 DRAW_INDIRECT 阶段）。不补这一位时，应用以 DRAW_INDIRECT 为
 * 目的阶段的屏障换算不到计算子队列：先写三个维度的计算着色器不会先执行完，驱动
 * 的换算着色器因此读到旧值；驱动自己在换算着色器与间接读之间补的那条屏障也会少
 * 等一条子队列。 */
VkPipelineStageFlags2
panvk_per_arch(barrier_subqueue_stages)(enum panvk_subqueue_id subqueue)
{
   VkPipelineStageFlags2 stages = panvk_get_subqueue_stages(subqueue);

   if (subqueue == PANVK_SUBQUEUE_COMPUTE) {
      stages |= VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT |
                VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
                VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_COPY_BIT_KHR |
                VK_PIPELINE_STAGE_2_MICROMAP_BUILD_BIT_EXT |
                VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR;
   }

   return stages;
}

static void
add_execution_dependency(uint32_t wait_masks[static PANVK_SUBQUEUE_COUNT],
                         VkPipelineStageFlags2 src_stages,
                         VkPipelineStageFlags2 dst_stages, uint32_t src_gate,
                         bool is_event_wait)
{
   /* convert stages to subqueues */
   uint32_t src_subqueues = 0;
   uint32_t dst_subqueues = 0;
   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      const VkPipelineStageFlags2 subqueue_stages =
         panvk_per_arch(barrier_subqueue_stages)(i);
      if (src_stages & subqueue_stages)
         src_subqueues |= BITFIELD_BIT(i);
      if (dst_stages & subqueue_stages)
         dst_subqueues |= BITFIELD_BIT(i);
   }

   /* rk3588gpu-win：源侧只留本命令缓冲确实录过命令的子队列（见 collect_cs_deps）。
    * TRANSFER 一类阶段同时被片元与计算子队列认领，纯计算命令缓冲里那条片元边
    * 只会在一条空的片元流上发自等与进度号加法，凭空造出第二条流；它上面没有
    * 本命令缓冲的任何命令，等它是空操作。 */
   src_subqueues &= src_gate;

   const bool dst_host = dst_stages & VK_PIPELINE_STAGE_2_HOST_BIT;

   /* nothing to wait */
   if (!src_subqueues || (!dst_subqueues && !dst_host))
      return;

   u_foreach_bit(i, dst_subqueues) {
      /* each dst subqueue should wait for all src subqueues */
      uint32_t wait_mask = src_subqueues;

      /* rk3588gpu-win：事件等待只依赖 event 槽（sync32 wait），与同流计分板
       * 快捷裁剪无关；按源阶段全量等待，不能丢掉 VT/FRAG 源位。 */
      if (!is_event_wait) {
         switch (i) {
         case PANVK_SUBQUEUE_VERTEX_TILER:
            /* Indirect draw buffers are read from the command stream, and
             * load/store operations are synchronized with the LS scoreboard
             * immediately after the read, so no need to wait in that case.
             */
            if ((src_stages & panvk_per_arch(barrier_subqueue_stages)(i)) ==
                VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT)
               wait_mask &= ~BITFIELD_BIT(i);
            break;
         case PANVK_SUBQUEUE_FRAGMENT:
            /* The fragment subqueue always waits for the tiler subqueue
             * already. Explicit waits can be skipped.
             */
            wait_mask &= ~BITFIELD_BIT(PANVK_SUBQUEUE_VERTEX_TILER);
            break;
         default:
            break;
         }
      }

      wait_masks[i] |= wait_mask;
   }

   /* The host does not wait for src subqueues.  All src subqueues should
    * self-wait instead.
    *
    * Also, our callers currently expect src subqueues to self-wait when there
    * are dst subqueues.  Until that changes, make all src subqueues self-wait.
    */
   if (dst_host || dst_subqueues) {
      u_foreach_bit(i, src_subqueues)
         wait_masks[i] |= BITFIELD_BIT(i);
   }
}

static void
add_memory_dependency(struct panvk_cache_flush_info *cache_flush,
                      VkAccessFlags2 src_access, VkAccessFlags2 dst_access)
{
   /* Note on the cache organization:
    *
    * - L2 cache is unified, so all changes to this cache are automatically
    *   visible to all GPU sub-components (shader cores, tiler, ...). This
    *   means we only need to flush when the host (AKA CPU) is involved.
    * - LS caches (which are basically just read-write L1 caches) are coherent
    *   with each other and with the L2 cache, so again, we only need to flush
    *   when the host is involved.
    * - Other read-only L1 caches (like the ones in front of the texture unit)
    *   are not coherent with the LS or L2 caches, and thus need to be
    *   invalidated any time a write happens.
    *
    * Translating to the Vulkan memory model:
    *
    * - The device domain is the L2 cache.
    * - An availability operation from device writes to the device domain is
    *   nop.
    * - A visibility operation from the device domain to device accesses that
    *   are coherent with L2/LS is nop.
    * - A visibility operation from the device domain to device accesses that
    *   are incoherent with L2/LS invalidates the other RO L1 caches.
    * - A host-to-device domain operation invalidates all caches.
    * - A device-to-host domain operation flushes L2/LS.
    */
   const VkAccessFlags2 ro_l1_access =
      VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT |
      VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
      VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_SHADER_SAMPLED_READ_BIT |
      VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT;

   /* 加速结构的读与写按着色器存储读写处理：遍历在着色器里经 LS 访问 L2，与
    * 存储读写同一组缓存操作（都不需要）。因此两个加速结构访问不进 ro_l1_access
    * （那里是走只读 L1 的纹理与附件读），也不触发其它缓存操作。 */

   /* visibility op */
   if (dst_access & ro_l1_access)
      cache_flush->others |= MALI_CS_OTHER_FLUSH_MODE_INVALIDATE;

   /* host-to-device domain op */
   if (src_access & VK_ACCESS_2_HOST_WRITE_BIT) {
      cache_flush->l2 |= MALI_CS_FLUSH_MODE_CLEAN_AND_INVALIDATE;
      cache_flush->lsc |= MALI_CS_FLUSH_MODE_CLEAN_AND_INVALIDATE;
      cache_flush->others |= MALI_CS_OTHER_FLUSH_MODE_INVALIDATE;
   }

   /* device-to-host domain op */
   if (dst_access & (VK_ACCESS_2_HOST_READ_BIT | VK_ACCESS_2_HOST_WRITE_BIT)) {
      cache_flush->l2 |= MALI_CS_FLUSH_MODE_CLEAN;
      cache_flush->lsc |= MALI_CS_FLUSH_MODE_CLEAN;
   }
}

static void
collect_cache_flush_info(enum panvk_subqueue_id subqueue,
                         struct panvk_cache_flush_info *cache_flush,
                         VkAccessFlags2 src_access, VkAccessFlags2 dst_access)
{
   /* limit access to the subqueue and host */
   const VkPipelineStageFlags2 subqueue_stages =
      panvk_per_arch(barrier_subqueue_stages)(subqueue) | VK_PIPELINE_STAGE_2_HOST_BIT;
   src_access = vk_filter_src_access_flags2(subqueue_stages, src_access);
   dst_access = vk_filter_dst_access_flags2(subqueue_stages, dst_access);

   add_memory_dependency(cache_flush, src_access, dst_access);
}

/* rk3588gpu-win：本命令缓冲录过命令的子队列（根块非空，或段表里有落在它上面的
 * 段）。屏障的源侧等待只对这些子队列有意义：别的子队列上没有本命令缓冲的命令，
 * 在它们上面发自等与进度号加法只会凭空造出一条空流。 */
static uint32_t
cmdbuf_live_subqueues(struct panvk_cmd_buffer *cmdbuf)
{
   uint32_t mask = cmdbuf_segmented_subqueues(cmdbuf);

   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      if (!cs_is_empty(&cmdbuf->state.cs[i].builder))
         mask |= BITFIELD_BIT(i);
   }

   return mask;
}

static void
collect_cs_deps(struct panvk_cmd_buffer *cmdbuf, const VkDependencyInfo *info,
                struct panvk_sync_scope src, struct panvk_sync_scope dst,
                struct panvk_cs_deps *deps, bool is_event_wait)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   uint32_t wait_masks[PANVK_SUBQUEUE_COUNT] = {0};

   /* rk3588gpu-win：只有"整条命令缓冲没有图形工作"时收窄源侧等待（判据与
    * panvk_cmd_timestamp_gfx_streams 同源）。纯 buffer TRANSFER→COMPUTE 之类屏障的
    * TRANSFER 阶段同时被片元与计算子队列认领，收窄后片元那条边不再凭空造出空流；
    * 拷贝本身在计算子队列上执行，真正要等的那条边留着。含图形工作（或在渲染通道
    * 里、继承了渲染上下文）时一律不收窄：跨命令缓冲的图像与渲染通道 TRANSFER
    * 同步照上游原样发。 */
   const bool compute_only = !cmdbuf->state.has_gfx_work &&
                             !cmdbuf->state.gfx.render.tiler &&
                             !cmdbuf->state.gfx.render.in_render_pass &&
                             !inherits_render_ctx(cmdbuf);
   const uint32_t src_gate = is_event_wait
      ? BITFIELD_MASK(PANVK_SUBQUEUE_COUNT)
      : panvk_barrier_src_subqueue_gate(
           compute_only, compute_only ? cmdbuf_live_subqueues(cmdbuf) : 0);

   add_execution_dependency(wait_masks, src.stages, dst.stages, src_gate,
                            is_event_wait);

   if (!is_event_wait &&
       (cmdbuf->state.gfx.render.tiler || inherits_render_ctx(cmdbuf))) {
      if (info->dependencyFlags & VK_DEPENDENCY_BY_REGION_BIT) {
         /* Instead of doing an actual fragment job dependency, use a FB
          * barrier instead.
          */
         deps->needs_fb_barrier = true;
         wait_masks[PANVK_SUBQUEUE_FRAGMENT] &=
            ~BITFIELD_BIT(PANVK_SUBQUEUE_FRAGMENT);
      }

      /* From the Vulkan 1.4.335 spec:
       *
       *    VUID-vkCmdPipelineBarrier-dependencyFlags-07891
       *
       *    "If vkCmdPipelineBarrier is called within a render pass
       *    instance, and the source stage masks of any memory barriers
       *    include framebuffer-space stages, then dependencyFlags must
       *    include VK_DEPENDENCY_BY_REGION_BIT"
       */
      for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++)
         assert(!(wait_masks[i] & BITFIELD_BIT(PANVK_SUBQUEUE_FRAGMENT)));

      /* skip the tiler subqueue self-wait because we use the same
       * scoreboard slot for the idvs jobs
       */
      wait_masks[PANVK_SUBQUEUE_VERTEX_TILER] &=
         ~BITFIELD_BIT(PANVK_SUBQUEUE_VERTEX_TILER);
   }

   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      if (wait_masks[i] & BITFIELD_BIT(i)) {
         /* We need to self-wait for all previously submitted jobs, and given
          * the iterator scoreboard is a moving target, we just wait for the
          * whole dynamic scoreboard range.
          */
         deps->src[i].wait_sb_mask |= dev->csf.sb.all_iters_mask;
      }

      collect_cache_flush_info(i, &deps->src[i].cache_flush, src.access,
                               dst.access);

      deps->dst[i].wait_subqueue_mask |= wait_masks[i];
   }
}

static void
normalize_dependency(struct panvk_sync_scope *src,
                     struct panvk_sync_scope *dst,
                     struct panvk_sync_scope transition,
                     uint32_t src_qfi, uint32_t dst_qfi,
                     enum panvk_barrier_stage barrier_stage)
{
   switch (barrier_stage) {
   case PANVK_BARRIER_STAGE_FIRST:
      if (transition.stages) {
         /* We need to do layout transition, so we want to sync src with layout
          * transition, and then later layout transition with dst.
          */
         *dst = transition;
      }
      break;
   case PANVK_BARRIER_STAGE_AFTER_LAYOUT_TRANSITION:
      /* If transition.stages is empty, there was no layout transition and so we
       * won't be waiting for anything.
       */
      *src = transition;
      break;
   }

   /* Perform queue family ownership transfer if src and dst are unequal. */
   if (src_qfi != dst_qfi) {
      /* Only normalize if we're actually syncing acquire, and not layout
       * transition, with dst.
       */
      if (barrier_stage == PANVK_BARRIER_STAGE_FIRST) {
         /* queue family acquire operation */
         switch (src_qfi) {
         case VK_QUEUE_FAMILY_EXTERNAL:
            /* no execution dependency and no availability operation */
            *src = (struct panvk_sync_scope){VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE};
            break;
         case VK_QUEUE_FAMILY_FOREIGN_EXT:
            /* treat the foreign queue as the host */
            *src = (struct panvk_sync_scope){VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_WRITE_BIT};
            break;
         default:
            break;
         }
      }

      /* Only normalize if we're actually syncing the latest of either src or
       * layout transition, with release.
       */
      if ((barrier_stage == PANVK_BARRIER_STAGE_FIRST && !transition.stages) ||
          (barrier_stage == PANVK_BARRIER_STAGE_AFTER_LAYOUT_TRANSITION && transition.stages)) {
         /* queue family release operation */
         switch (dst_qfi) {
         case VK_QUEUE_FAMILY_EXTERNAL:
            /* no execution dependency and no visibility operation */
            *dst = (struct panvk_sync_scope){VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE};
            break;
         case VK_QUEUE_FAMILY_FOREIGN_EXT:
            /* treat the foreign queue as the host */
            *dst = (struct panvk_sync_scope){VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_WRITE_BIT};
            break;
         default:
            break;
         }
      }
   }

   src->stages = vk_expand_src_stage_flags2(src->stages);
   src->access = vk_filter_src_access_flags2(src->stages, src->access);
   dst->stages = vk_expand_dst_stage_flags2(dst->stages);
   dst->access = vk_filter_dst_access_flags2(dst->stages, dst->access);
}

void
panvk_per_arch(add_cs_deps)(struct panvk_cmd_buffer *cmdbuf,
                            enum panvk_barrier_stage barrier_stage,
                            const VkDependencyInfo *in,
                            struct panvk_cs_deps *out,
                            bool is_set_event, bool is_event_wait)
{
   bool is_asymmetric_event =
      is_set_event &&
      in->dependencyFlags & VK_DEPENDENCY_ASYMMETRIC_EVENT_BIT_KHR;

   /* As per Vulkan spec, this should look like a vkCmdSetEvent */
   assert(!is_asymmetric_event ||
          (in->memoryBarrierCount == 1 && in->bufferMemoryBarrierCount == 0 &&
           in->imageMemoryBarrierCount == 0));

   for (uint32_t i = 0; i < in->memoryBarrierCount; i++) {
      const VkMemoryBarrier2 *barrier = &in->pMemoryBarriers[i];
      struct panvk_sync_scope src = {barrier->srcStageMask, barrier->srcAccessMask};
      struct panvk_sync_scope dst = {barrier->dstStageMask, barrier->dstAccessMask};

      /* In case of asymmetric event, we need to use the src stages mask just
       * like vkCmdSetEvent */
      if (is_asymmetric_event)
         dst.stages = src.stages;

      normalize_dependency(&src, &dst, (struct panvk_sync_scope){0},
                           VK_QUEUE_FAMILY_IGNORED,
                           VK_QUEUE_FAMILY_IGNORED,
                           barrier_stage);

      collect_cs_deps(cmdbuf, in, src, dst, out, is_event_wait);
   }

   for (uint32_t i = 0; i < in->bufferMemoryBarrierCount; i++) {
      const VkBufferMemoryBarrier2 *barrier = &in->pBufferMemoryBarriers[i];
      struct panvk_sync_scope src = {barrier->srcStageMask, barrier->srcAccessMask};
      struct panvk_sync_scope dst = {barrier->dstStageMask, barrier->dstAccessMask};
      normalize_dependency(&src, &dst, (struct panvk_sync_scope){0},
                           barrier->srcQueueFamilyIndex,
                           barrier->dstQueueFamilyIndex,
                           barrier_stage);

      collect_cs_deps(cmdbuf, in, src, dst, out, is_event_wait);
   }

   for (uint32_t i = 0; i < in->imageMemoryBarrierCount; i++) {
      const VkImageMemoryBarrier2 *barrier = &in->pImageMemoryBarriers[i];
      struct panvk_sync_scope src = {barrier->srcStageMask, barrier->srcAccessMask};
      struct panvk_sync_scope dst = {barrier->dstStageMask, barrier->dstAccessMask};
      struct panvk_sync_scope transition;
      panvk_per_arch(transition_image_layout_sync_scope)(barrier,
         &transition.stages, &transition.access);
      normalize_dependency(&src, &dst, transition,
                           barrier->srcQueueFamilyIndex,
                           barrier->dstQueueFamilyIndex,
                           barrier_stage);

      collect_cs_deps(cmdbuf, in, src, dst, out, is_event_wait);

      if (barrier_stage == PANVK_BARRIER_STAGE_FIRST && transition.stages)
         out->needs_layout_transitions = true;
   }
}

static void
emit_barrier_insert_waits(struct cs_builder *b, struct panvk_cmd_buffer *cmdbuf,
                          struct panvk_cs_deps *deps, enum panvk_subqueue_id i,
                          struct cs_index tmp_regs)
{
   assert(tmp_regs.size == 4);
   u_foreach_bit(j, deps->dst[i].wait_subqueue_mask) {
      struct panvk_cs_state *cs_state = &cmdbuf->state.cs[j];
      struct cs_index sync_addr = cs_reg64(b, tmp_regs.reg);
      struct cs_index wait_val = cs_reg64(b, tmp_regs.reg + 2);

      cs_load64_to(b, sync_addr, cs_subqueue_ctx_reg(b),
                   offsetof(struct panvk_cs_subqueue_context, syncobjs));
      cs_add64(b, sync_addr, sync_addr, sizeof(struct panvk_cs_sync64) * j);

      cs_add64(b, wait_val, cs_progress_seqno_reg(b, j),
               cs_state->relative_sync_point);

      panvk_instr_sync64_wait(cmdbuf, i, false, MALI_CS_CONDITION_GREATER,
                              wait_val, sync_addr);
   }
}

static void
emit_cache_flush(struct panvk_cmd_buffer *cmdbuf, uint32_t subqueue,
                 struct cs_builder *b,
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
panvk_per_arch(emit_barrier)(struct panvk_cmd_buffer *cmdbuf,
                             struct panvk_cs_deps deps)
{
   const uint32_t seg_subqueues = cmdbuf_segmented_subqueues(cmdbuf);
   const bool is_secondary =
      cmdbuf->vk.level == VK_COMMAND_BUFFER_LEVEL_SECONDARY;
   uint32_t dormant_subqueue_mask = 0;
   uint32_t deferred_wait_mask = 0;
   uint32_t wait_subqueue_mask = 0;
   uint32_t utrace_subqueue_mask = 0;

   /* 先找出当前还空着、且没有段的子队列。只对着它们的等待与刷缓存都不往它们的流
    * 里写，合并进 pending_*，等第一次录真实工作时再冲刷；整条命令缓冲都不用时
    * 它们保持 0 指令（见 panvk_cmd_query_ts.h 的 panvk_barrier_dst_can_defer）。 */
   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      struct cs_builder *b = panvk_get_cs_builder(cmdbuf, i);

      /* 只推迟两条图形子队列：计算子队列在图形命令缓冲里仍是三条流之一，旧行为
       * 不动；纯计算时 VT/FRAG 空着，推迟才能单流提交。 */
      if (i != PANVK_SUBQUEUE_COMPUTE &&
          panvk_barrier_dst_can_defer(
             cs_is_empty(b), (seg_subqueues & BITFIELD_BIT(i)) != 0,
             is_secondary))
         dormant_subqueue_mask |= BITFIELD_BIT(i);
   }

   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      /* 空着的源子队列上没有本命令缓冲的工作，不能成为等待对象（也没有 sync_add
       * 可等）。 */
      deps.dst[i].wait_subqueue_mask &= ~dormant_subqueue_mask;
      deps.dst[i].wait_subqueue_mask &= BITFIELD_MASK(PANVK_SUBQUEUE_COUNT);

      if (dormant_subqueue_mask & BITFIELD_BIT(i)) {
         /* 目标子队列空着：等待并入 pending，自己等自己的位去掉；源侧刷缓存也
          * 并入 pending，这里什么都不发。 */
         deferred_wait_mask |=
            deps.dst[i].wait_subqueue_mask & ~BITFIELD_BIT(i);
         cmdbuf->state.cs[i].pending_wait_subqueue_mask =
            panvk_pending_wait_merge(
               cmdbuf->state.cs[i].pending_wait_subqueue_mask,
               deps.dst[i].wait_subqueue_mask, i);
         cmdbuf->state.cs[i].pending_cache_flush =
            panvk_cache_flush_merge(cmdbuf->state.cs[i].pending_cache_flush,
                                    deps.src[i].cache_flush);
         deps.dst[i].wait_subqueue_mask = 0;
         deps.src[i].wait_sb_mask = 0;
         deps.src[i].cache_flush = (struct panvk_cache_flush_info){0};
         continue;
      }

      /* no need to perform both types of waits on the same subqueue */
      if (deps.src[i].wait_sb_mask)
         deps.dst[i].wait_subqueue_mask &= ~BITFIELD_BIT(i);
      assert(!(deps.dst[i].wait_subqueue_mask & BITFIELD_BIT(i)));

      wait_subqueue_mask |= deps.dst[i].wait_subqueue_mask;

      if (deps.src[i].wait_sb_mask || deps.dst[i].wait_subqueue_mask ||
          !panvk_cache_flush_is_nop(&deps.src[i].cache_flush))
         utrace_subqueue_mask |= BITFIELD_BIT(i);
   }

   /* 被推迟的等待也要让源侧发 sync64_add，pending 冲刷时的目标点才有对应的进度。 */
   wait_subqueue_mask |=
      deferred_wait_mask & ~dormant_subqueue_mask &
      BITFIELD_MASK(PANVK_SUBQUEUE_COUNT);

   u_foreach_bit(i, utrace_subqueue_mask)
      panvk_per_arch(panvk_instr_begin_work)(i, cmdbuf,
                                             PANVK_INSTR_WORK_TYPE_BARRIER);

   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      if (dormant_subqueue_mask & BITFIELD_BIT(i))
         continue;

      struct cs_builder *b = panvk_get_cs_builder(cmdbuf, i);
      struct panvk_cs_state *cs_state = &cmdbuf->state.cs[i];

      /* 先补这条流此前缺席的进度号增量，后面等待的目标点才对准。 */
      emit_pending_progress_sync(cmdbuf, i);

      if (deps.src[i].wait_sb_mask)
         cs_wait_slots(b, deps.src[i].wait_sb_mask);

      struct panvk_cache_flush_info cache_flush = deps.src[i].cache_flush;
      if (!panvk_cache_flush_is_nop(&cache_flush))
         emit_cache_flush(cmdbuf, i, b, cache_flush);

      /* If no one waits on us, there's no point signaling the sync object. */
      if (wait_subqueue_mask & BITFIELD_BIT(i)) {
         struct cs_index sync_addr = cs_scratch_reg64(b, 0);
         struct cs_index add_val = cs_scratch_reg64(b, 2);

         assert(deps.src[i].wait_sb_mask);

         cs_load64_to(b, sync_addr, cs_subqueue_ctx_reg(b),
                      offsetof(struct panvk_cs_subqueue_context, syncobjs));
         cs_add64(b, sync_addr, sync_addr, sizeof(struct panvk_cs_sync64) * i);
         cs_move64_to(b, add_val, 1);
         panvk_instr_sync64_add(cmdbuf, i, true, MALI_CS_SYNC_SCOPE_CSG,
                                add_val, sync_addr, cs_now());
         cmdbuf->state.sync_adds_total[i]++;
         ++cs_state->relative_sync_point;
      }
   }

   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      if (dormant_subqueue_mask & BITFIELD_BIT(i))
         continue;

      struct cs_builder *b = panvk_get_cs_builder(cmdbuf, i);
      struct cs_index tmp_regs = cs_scratch_reg_tuple(b, 0, 4);

      if (deps.dst[i].conditional) {
         assert(deps.dst[i].cond_value.reg >= tmp_regs.reg + tmp_regs.size ||
                deps.dst[i].cond_value.reg + deps.dst[i].cond_value.size <=
                   tmp_regs.reg);
         cs_if(b, deps.dst[i].cond, deps.dst[i].cond_value)
            emit_barrier_insert_waits(b, cmdbuf, &deps, i, tmp_regs);
      } else {
         emit_barrier_insert_waits(b, cmdbuf, &deps, i, tmp_regs);
      }
   }

   u_foreach_bit(i, utrace_subqueue_mask) {
      struct panvk_instr_end_args info = {
         .barrier = {
            .wait_sb_mask = deps.src[i].wait_sb_mask,
            .wait_subqueue_mask = deps.dst[i].wait_subqueue_mask,
         }};
      panvk_per_arch(panvk_instr_end_work)(
         i, cmdbuf, PANVK_INSTR_WORK_TYPE_BARRIER, &info);
   }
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

   emit_pending_progress_sync(cmdbuf, subqueue);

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
      emit_cache_flush(cmdbuf, subqueue, b, pending_flush);

   cs_state->pending_wait_subqueue_mask = 0;
   cs_state->pending_cache_flush = (struct panvk_cache_flush_info){0};
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdPipelineBarrier2)(VkCommandBuffer commandBuffer,
                                    const VkDependencyInfo *pDependencyInfo)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   struct panvk_cs_deps deps = {0};

   panvk_per_arch(add_cs_deps)(cmdbuf, PANVK_BARRIER_STAGE_FIRST, pDependencyInfo, &deps, false, false);

   if (deps.needs_fb_barrier)
      panvk_per_arch(cmd_fb_barrier)(cmdbuf);

   panvk_per_arch(emit_barrier)(cmdbuf, deps);

   if (deps.needs_layout_transitions) {
      for (uint32_t i = 0; i < pDependencyInfo->imageMemoryBarrierCount; i++) {
         const VkImageMemoryBarrier2 *barrier = &pDependencyInfo->pImageMemoryBarriers[i];

         panvk_per_arch(cmd_transition_image_layout)(commandBuffer, barrier);
      }

      struct panvk_cs_deps trans_deps = {0};

      panvk_per_arch(add_cs_deps)(
         cmdbuf, PANVK_BARRIER_STAGE_AFTER_LAYOUT_TRANSITION,
         pDependencyInfo, &trans_deps, false, false);

      assert(!trans_deps.needs_fb_barrier);

      panvk_per_arch(emit_barrier)(cmdbuf, trans_deps);
   }
}

static struct cs_buffer
alloc_cs_buffer(void *cookie)
{
   struct panvk_cmd_buffer *cmdbuf = cookie;
   const unsigned capacity = 64 * 1024 / sizeof(uint64_t);

   struct pan_ptr ptr = panvk_cmd_alloc_dev_mem(cmdbuf, cs, capacity * 8, 64);

   return (struct cs_buffer){
      .cpu = ptr.cpu,
      .gpu = ptr.gpu,
      .capacity = capacity,
   };
}

static enum cs_reg_perm
cs_reg_perm(struct cs_builder *b, unsigned reg)
{
   struct panvk_cs_state *cs_state =
      container_of(b, struct panvk_cs_state, builder);
   struct panvk_cs_reg_upd_context *upd_ctx;

   for (upd_ctx = cs_state->reg_access.upd_ctx_stack; upd_ctx;
        upd_ctx = upd_ctx->next) {
      if (upd_ctx->reg_perm(b, reg) == CS_REG_RW)
         return CS_REG_RW;
   }

   return cs_state->reg_access.base_perm(b, reg);
}

static void
init_cs_builders(struct panvk_cmd_buffer *cmdbuf)
{
   struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(cmdbuf->vk.base.device->physical);
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   const reg_perm_cb_t base_reg_perms[PANVK_SUBQUEUE_COUNT] = {
      [PANVK_SUBQUEUE_VERTEX_TILER] = panvk_cs_vt_reg_perm,
      [PANVK_SUBQUEUE_FRAGMENT] = panvk_cs_frag_reg_perm,
      [PANVK_SUBQUEUE_COMPUTE] = panvk_cs_compute_reg_perm,
   };

   const struct drm_panthor_csif_info *csif_info =
      panthor_kmod_get_csif_props(dev->kmod.dev);

   for (uint32_t i = 0; i < ARRAY_SIZE(cmdbuf->state.cs); i++) {
      struct cs_builder *b = &cmdbuf->state.cs[i].builder;
      /* Lazy allocation of the root CS. */
      struct cs_buffer root_cs = {0};

      struct cs_builder_conf conf = {
         .nr_registers = csif_info->cs_reg_count,
         .nr_kernel_registers = MAX2(csif_info->unpreserved_cs_reg_count, 4),
         .compute_ep_limit =
            PAN_ARCH >= 12 ? phys_dev->kmod.dev->props.max_tasks_per_core : 0,
         .alloc_buffer = alloc_cs_buffer,
         .cookie = cmdbuf,
         .ls_sb_slot = SB_ID(LS),
      };

      if (PANVK_DEBUG(CS)) {
         cmdbuf->state.cs[i].reg_access.upd_ctx_stack = NULL;
         cmdbuf->state.cs[i].reg_access.base_perm = base_reg_perms[i];
         conf.reg_perm = cs_reg_perm;
      }

      cs_builder_init(b, &conf, root_cs);

      if (PANVK_DEBUG(TRACE)) {
         cmdbuf->state.cs[i].tracing = (struct cs_tracing_ctx){
            .enabled = true,
            .ctx_reg = cs_subqueue_ctx_reg(b),
            .tracebuf_addr_offset =
               offsetof(struct panvk_cs_subqueue_context, debug.tracebuf.cs),
         };
      }
   }
}

/* rk3588gpu-win：在当前录制点切段。
 *
 * 长派发超过系统的 2 秒超时会被复位，而系统按提交包推进进展：一个包里拆成多个派发
 * 不算进展。所以把命令缓冲切成多段，提交时每段单独一个包。三个子队列必须在同一个
 * 录制点一起切：一个派发之后跨子队列的等待只指向更早录制的工作，各段按录制顺序
 * 提交就没有向后的等待。
 *
 * 新段不加序言：CS 寄存器在同一队列的相邻作业之间保留，子队列上下文寄存器在队列
 * 建立时设过一次，跨子队列的进度寄存器只在 flush_sync_points 里更新（命令缓冲
 * 末尾与执行次级命令缓冲之前）。段之间也不加等待：内核驱动给每个作业的收尾是等
 * 全部计分板、清缓存，强于任何应用屏障。
 *
 * 新根块换掉之后构建器要从头开始，所以 conf、maybe_ctx 与 req_resource_mask 先存
 * 下来再放回：maybe_ctx 是构建器内嵌块用的 ralloc 上下文，由最后的
 * cs_builder_fini 统一释放；req_resource_mask 是各段的并集，提交时请求资源的流
 * 按它选。 */
void
panvk_per_arch(cmd_split_cut)(struct panvk_cmd_buffer *cmdbuf)
{
   /* 次级命令缓冲的流由主命令缓冲的 cs_call 执行，切不开 */
   assert(cmdbuf->vk.level == VK_COMMAND_BUFFER_LEVEL_PRIMARY);

   bool any_content = false;

   for (uint32_t i = 0; i < ARRAY_SIZE(cmdbuf->state.cs); i++) {
      struct cs_builder *b = panvk_get_cs_builder(cmdbuf, i);

      if (!cs_is_valid(b)) {
         vk_command_buffer_set_error(&cmdbuf->vk,
                                     VK_ERROR_OUT_OF_DEVICE_MEMORY);
         return;
      }

      /* 换根块之后，内嵌块与寄存器更新块里的内容就没有落脚处了：它们的指令还
       * 在临时数组里、没有写进命令流。因此切段只能发生在顶层录制点 */
      assert(!b->blocks.stack);
      assert(!cmdbuf->state.cs[i].reg_access.upd_ctx_stack);

      if (!cs_is_empty(b))
         any_content = true;
   }

   /* 都为空时不切：没有可记的段，换根块只是白占地址 */
   if (!any_content)
      return;

   /* 计算子队列的新根块先分好：没有实测速率时一张图可能切出上千段，每段都靠构建器
    * 延迟分配 64 KiB 的块会占几百 MiB 的 GPU 地址。装满后构建器按 alloc_cs_buffer
    * 接 64 KiB 的块，由根块末尾的 JUMP 串上。另两条子队列切完通常没有工作，仍延迟
    * 分配。
    *
    * 根块的大小按上一段实际用了多少定（panvk_split_root_bytes）：一段一片计算，
    * 一片最多 5 个长方体、每个长方体要重发一遍计算状态，固定 1 KiB 装不下时构建器
    * 立刻接一块 64 KiB，每段因此占掉 64 KiB。根块本身从 cs 池的 64 KiB 块里切，
    * 小根块一段只占几 KiB。
    *
    * 分不到时 panvk_cmd_alloc_from_pool 已在命令缓冲上记
    * VK_ERROR_OUT_OF_DEVICE_MEMORY，此刻未切出任何段，直接返回即可，此后不再切段。 */
   const uint32_t root_bytes =
      panvk_split_root_bytes(cmdbuf->state.split_root_used);
   const struct pan_ptr compute_root_ptr =
      panvk_cmd_alloc_dev_mem(cmdbuf, cs, root_bytes, 64);

   if (!compute_root_ptr.cpu)
      return;

   const struct cs_buffer compute_root_cs = {
      .cpu = compute_root_ptr.cpu,
      .gpu = compute_root_ptr.gpu,
      .capacity = root_bytes / sizeof(uint64_t),
   };

   const unsigned nsegs = panvk_cmdbuf_segment_stream_count(cmdbuf);
   const struct panvk_cs_segment *segs = cmdbuf->segments.data;
   const uint32_t index = nsegs ? segs[nsegs - 1].index + 1 : 0;

   for (uint32_t i = 0; i < ARRAY_SIZE(cmdbuf->state.cs); i++) {
      struct cs_builder *b = panvk_get_cs_builder(cmdbuf, i);
      const struct cs_builder_conf conf = b->conf;
      const uint32_t req_resource_mask = b->req_resource_mask;
      void *const maybe_ctx = b->maybe_ctx;
      const bool has_instrs = !cs_is_empty(b);
      /* 这一段的根块装不下、构建器另接了块。cs_end 之后构建器的当前块被清零，
       * 要在之前问；判法与 cs_is_empty 相同 */
      const bool extended =
         b->root_chunk.buffer.gpu != b->cur_chunk.buffer.gpu;

      cs_end(b);

      if (!cs_is_valid(b)) {
         /* 错误路径：cs_end 触到分配失败或流超长，命令缓冲在这里已经记上了
          * VK_ERROR_OUT_OF_DEVICE_MEMORY。此前已切的子队列已记段、此后未切的没有，
          * 留下的是半切状态；命令缓冲带着错误，不会被提交，也不再切段 */
         vk_command_buffer_set_error(&cmdbuf->vk,
                                     VK_ERROR_OUT_OF_DEVICE_MEMORY);
         return;
      }

      if (has_instrs) {
         const struct panvk_cs_segment seg = {
            .index = index,
            .subqueue = i,
            .addr = cs_root_chunk_gpu_addr(b),
            .size = cs_root_chunk_size(b),
         };

         util_dynarray_append(&cmdbuf->segments, seg);

         /* 下一切段的根块按这一段的根块用量定。接块的那一段直接按上限算：
          * 它需要的远大于根块，再按根块用量算只会一段接一块 */
         if (i == PANVK_SUBQUEUE_COMPUTE) {
            cmdbuf->state.split_root_used =
               extended ? PANVK_SPLIT_ROOT_MAX : seg.size;
         }
      }

      /* 内嵌块的临时数组由下一个构建器重新分配，先把这一份还给分配器，否则每次
       * 切段漏一份 */
      util_dynarray_fini(&b->blocks.instrs);

      /* 计算子队列用上面分好的新根块，另两条子队列延迟分配 */
      const struct cs_buffer root_cs =
         i == PANVK_SUBQUEUE_COMPUTE ? compute_root_cs : (struct cs_buffer){0};

      cs_builder_init(b, &conf, root_cs);
      b->maybe_ctx = maybe_ctx;
      b->req_resource_mask |= req_resource_mask;
   }
}

static void
panvk_reset_cmdbuf(struct vk_command_buffer *vk_cmdbuf,
                   VkCommandBufferResetFlags flags)
{
   struct panvk_cmd_buffer *cmdbuf =
      container_of(vk_cmdbuf, struct panvk_cmd_buffer, vk);
   struct panvk_cmd_pool *pool =
      container_of(vk_cmdbuf->pool, struct panvk_cmd_pool, vk);
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);

   /* 速率实测的时间戳在 desc_pool 里，回收之前读回。放在
    * vk_command_buffer_reset() 之前：回收要按命令缓冲记录的错误状态决定学不学，那次
    * 重置会把它清掉 */
   panvk_per_arch(cmd_split_harvest)(cmdbuf);

   vk_command_buffer_reset(&cmdbuf->vk);

   /* 细分器输出快照在 desc_pool 里，回收之前写出 */
   panvk_per_arch(cmd_tess_dump_flush)(cmdbuf);

   /* 流输出的写记录也在 desc_pool 里，同样在回收之前写出 */
   panvk_per_arch(cmd_xfb_trace_flush)(cmdbuf);

   /* 线框与点填充的位置记录同样在 desc_pool 里 */
   panvk_per_arch(cmd_polygon_mode_trace_flush)(cmdbuf);

   /* 上一次录制切出的段随这次重置作废 */
   util_dynarray_clear(&cmdbuf->segments);
   util_dynarray_clear(&cmdbuf->split_measure_recs);

   panvk_pool_reset(&cmdbuf->cs_pool);
   panvk_pool_reset(&cmdbuf->desc_pool);
   panvk_pool_reset(&cmdbuf->tls_pool);
   panvk_priv_bo_unref(cmdbuf->shared_tls);
   cmdbuf->shared_tls = NULL;
   list_splicetail(&cmdbuf->push_sets, &pool->push_sets);
   list_inithead(&cmdbuf->push_sets);

   for (uint32_t i = 0; i < ARRAY_SIZE(cmdbuf->utrace.uts); i++) {
      struct u_trace *ut = &cmdbuf->utrace.uts[i];
      u_trace_fini(ut);
      u_trace_init(ut, &dev->utrace.utctx);
   }

   for (uint32_t i = 0; i < ARRAY_SIZE(cmdbuf->state.cs); i++) {
      cs_builder_fini(&cmdbuf->state.cs[i].builder);
   }

   memset(&cmdbuf->state, 0, sizeof(cmdbuf->state));
   init_cs_builders(cmdbuf);
}

static void
panvk_destroy_cmdbuf(struct vk_command_buffer *vk_cmdbuf)
{
   struct panvk_cmd_buffer *cmdbuf =
      container_of(vk_cmdbuf, struct panvk_cmd_buffer, vk);
   struct panvk_cmd_pool *pool =
      container_of(vk_cmdbuf->pool, struct panvk_cmd_pool, vk);
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);

   for (uint32_t i = 0; i < ARRAY_SIZE(cmdbuf->utrace.uts); i++)
      u_trace_fini(&cmdbuf->utrace.uts[i]);

   for (uint32_t i = 0; i < ARRAY_SIZE(cmdbuf->state.cs); i++) {
      cs_builder_fini(&cmdbuf->state.cs[i].builder);
   }

   /* 细分器输出快照在 desc_pool 里，回收之前写出 */
   panvk_per_arch(cmd_tess_dump_flush)(cmdbuf);

   /* 流输出的写记录也在 desc_pool 里，同样在回收之前写出 */
   panvk_per_arch(cmd_xfb_trace_flush)(cmdbuf);

   /* 线框与点填充的位置记录同样在 desc_pool 里 */
   panvk_per_arch(cmd_polygon_mode_trace_flush)(cmdbuf);

   /* 速率实测的时间戳也在 desc_pool 里，同样在回收之前读回 */
   panvk_per_arch(cmd_split_harvest)(cmdbuf);

   panvk_pool_cleanup(&cmdbuf->cs_pool);
   panvk_pool_cleanup(&cmdbuf->desc_pool);
   panvk_pool_cleanup(&cmdbuf->tls_pool);
   panvk_priv_bo_unref(cmdbuf->shared_tls);
   list_splicetail(&cmdbuf->push_sets, &pool->push_sets);
   util_dynarray_fini(&cmdbuf->segments);
   util_dynarray_fini(&cmdbuf->split_measure_recs);
   vk_command_buffer_finish(&cmdbuf->vk);
   vk_free(&dev->vk.alloc, cmdbuf);
}

static VkResult
panvk_create_cmdbuf(struct vk_command_pool *vk_pool, VkCommandBufferLevel level,
                    struct vk_command_buffer **cmdbuf_out)
{
   struct panvk_device *device =
      container_of(vk_pool->base.device, struct panvk_device, vk);
   struct panvk_cmd_pool *pool =
      container_of(vk_pool, struct panvk_cmd_pool, vk);
   struct panvk_cmd_buffer *cmdbuf;

   cmdbuf = vk_zalloc(&device->vk.alloc, sizeof(*cmdbuf), 8,
                      VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
   if (!cmdbuf)
      return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);

   VkResult result = vk_command_buffer_init(
      &pool->vk, &cmdbuf->vk, &panvk_per_arch(cmd_buffer_ops), level);
   if (result != VK_SUCCESS) {
      vk_free(&device->vk.alloc, cmdbuf);
      return result;
   }

   list_inithead(&cmdbuf->push_sets);
   util_dynarray_init(&cmdbuf->segments, NULL);
   util_dynarray_init(&cmdbuf->split_measure_recs, NULL);
   cmdbuf->vk.dynamic_graphics_state.vi = &cmdbuf->state.gfx.dynamic.vi;
   cmdbuf->vk.dynamic_graphics_state.ms.sample_locations =
      &cmdbuf->state.gfx.dynamic.sl;

   struct panvk_pool_properties cs_pool_props = {
      .create_flags =
         panvk_device_adjust_internal_bo_flags(device, PAN_KMOD_BO_FLAG_WB_MMAP),
      .slab_size = 64 * 1024,
      .label = "Command buffer CS pool",
      .prealloc = false,
      .owns_bos = true,
      .needs_locking = false,
   };
   panvk_pool_init(&cmdbuf->cs_pool, device, &pool->cs_bo_pool, NULL, &cs_pool_props);

   /* 一致性判别实验 desc_uncached（kmod 的 PAN_WDDM_COHERENCY_DIAG，见
    * pan_wddm_kmod.h）：描述符池的块改为 GPU 侧不经缓存，区分"GPU L2 里的旧脏行
    * 写回覆盖了 CPU 的写入"。只改描述符池、不改 CS 池：读错的节点在描述符池里，
    * 只改一处才能把复现率的变化归到它上。开关关时与上游相同。 */
   uint32_t desc_pool_bo_flags = PAN_KMOD_BO_FLAG_WB_MMAP;
#ifdef PAN_WDDM
   if (pan_wddm_kmod_coherency_diag(device->kmod.dev) &
       PAN_WDDM_COHERENCY_DIAG_DESC_UNCACHED)
      desc_pool_bo_flags |= PAN_KMOD_BO_FLAG_GPU_UNCACHED;
#endif

   struct panvk_pool_properties desc_pool_props = {
      .create_flags =
         panvk_device_adjust_internal_bo_flags(device, desc_pool_bo_flags),
      .slab_size = 64 * 1024,
      .label = "Command buffer descriptor pool",
      .prealloc = false,
      .owns_bos = true,
      .needs_locking = false,
   };
   panvk_pool_init(&cmdbuf->desc_pool, device, &pool->desc_bo_pool, NULL,
                   &desc_pool_props);

   struct panvk_pool_properties tls_pool_props = {
      .create_flags =
         panvk_device_adjust_internal_bo_flags(device, PAN_KMOD_BO_FLAG_NO_MMAP),
      .slab_size = 64 * 1024,
      .label = "TLS pool",
      .prealloc = false,
      .owns_bos = true,
      .needs_locking = false,
   };
   panvk_pool_init(&cmdbuf->tls_pool, device, &pool->tls_bo_pool, &pool->tls_big_bo_pool,
                   &tls_pool_props);

   for (uint32_t i = 0; i < ARRAY_SIZE(cmdbuf->utrace.uts); i++)
      u_trace_init(&cmdbuf->utrace.uts[i], &device->utrace.utctx);

   init_cs_builders(cmdbuf);
   *cmdbuf_out = &cmdbuf->vk;
   return VK_SUCCESS;
}

const struct vk_command_buffer_ops panvk_per_arch(cmd_buffer_ops) = {
   .create = panvk_create_cmdbuf,
   .reset = panvk_reset_cmdbuf,
   .destroy = panvk_destroy_cmdbuf,
};

VKAPI_ATTR VkResult VKAPI_CALL
panvk_per_arch(BeginCommandBuffer)(VkCommandBuffer commandBuffer,
                                   const VkCommandBufferBeginInfo *pBeginInfo)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);

   vk_command_buffer_begin(&cmdbuf->vk, pBeginInfo);
   cmdbuf->flags = pBeginInfo->flags;

   if (PANVK_DEBUG(FORCE_SIMULTANEOUS)) {
      cmdbuf->flags |= VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
      cmdbuf->flags &= ~VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
   }

   panvk_per_arch(cmd_inherit_render_state)(cmdbuf, pBeginInfo);

   /* 每次开始命令缓冲都从没有谓词开始。直接列表不继承谓词；次级命令缓冲只有在
    * 继承信息要求它按调用方的谓词执行时才置 inherited，执行时从子队列上下文的
    * 标志读。 */
   cmdbuf->state.cond_render = (struct panvk_cond_render_state){0};

   /* 间接执行的状态同样从"不生效"开始：录制期由前端对每条命令设一次，一条命令
    * 录完清掉；上一条命令缓冲留下的状态不能带到这一条。 */
   cmdbuf->state.istat = (struct panvk_istat_state){0};

   cmdbuf->state.write_buffer_cp_used_shader = false;

   /* rk3588gpu-win：暂存的屏障等待与缓存刷新、进度号账本也从空开始。 */
   for (uint32_t j = 0; j < PANVK_SUBQUEUE_COUNT; j++) {
      cmdbuf->state.sync_adds_total[j] = 0;
      for (uint32_t k = 0; k < PANVK_SUBQUEUE_COUNT; k++)
         cmdbuf->state.progress_emitted[j][k] = 0;
   }
   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      cmdbuf->state.cs[i].pending_wait_subqueue_mask = 0;
      cmdbuf->state.cs[i].pending_cache_flush =
         (struct panvk_cache_flush_info){0};
      for (uint32_t j = 0; j < PANVK_SUBQUEUE_COUNT; j++)
         cmdbuf->state.cs[i].pending_progress_sync[j] = 0;
   }

   if (cmdbuf->vk.level == VK_COMMAND_BUFFER_LEVEL_SECONDARY) {
      const VkCommandBufferInheritanceConditionalRenderingInfoEXT *cond_info =
         vk_find_struct_const(
            pBeginInfo->pInheritanceInfo->pNext,
            COMMAND_BUFFER_INHERITANCE_CONDITIONAL_RENDERING_INFO_EXT);

      if (cond_info && cond_info->conditionalRenderingEnable)
         cmdbuf->state.cond_render.inherited = true;
   }

   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++)
      panvk_per_arch(panvk_instr_begin_work)(i, cmdbuf,
                                             PANVK_INSTR_WORK_TYPE_CMDBUF);

   return VK_SUCCESS;
}

static void
panvk_cmd_invalidate_state(struct panvk_cmd_buffer *cmdbuf)
{
   /* From the Vulkan 1.3.275 spec:
    *
    *    "...There is one exception to this rule - if the primary command
    *    buffer is inside a render pass instance, then the render pass and
    *    subpass state is not disturbed by executing secondary command
    *    buffers."
    *
    * We need to reset everything EXCEPT the render pass state.
    */
   struct panvk_rendering_state render_save = cmdbuf->state.gfx.render;
   memset(&cmdbuf->state.gfx, 0, sizeof(cmdbuf->state.gfx));
   cmdbuf->state.gfx.render = render_save;

   vk_dynamic_graphics_state_dirty_all(&cmdbuf->vk.dynamic_graphics_state);
   gfx_state_set_all_dirty(cmdbuf);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdExecuteCommands)(VkCommandBuffer commandBuffer,
                                   uint32_t commandBufferCount,
                                   const VkCommandBuffer *pCommandBuffers)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, primary, commandBuffer);

   if (commandBufferCount == 0)
      return;

   /* Write out any pending seqno changes to registers before calling
    * secondary command buffers. */
   panvk_per_arch(cmd_flush_sync_points)(primary);

   for (uint32_t i = 0; i < commandBufferCount; i++) {
      VK_FROM_HANDLE(panvk_cmd_buffer, secondary, pCommandBuffers[i]);

      /* rk3588gpu-win：次级命令缓冲用过 heap 时，主命令缓冲
       * 要在执行它之前补一次清零与 base 补写（次级记录时不发）。每条次级有自己
       * 的堆描述符单元，逐条补；单元地址在次级录制期已定，主命令缓冲按它发。
       *
       * 次级没留下单元时用主命令缓冲自己的单元补（分配失败即命令缓冲内存分尽，
       * 那一处已经记过 VK_ERROR_OUT_OF_DEVICE_MEMORY）。这里不能把它当成又一次
       * 分配失败：次级里的直接绘制只让这一处发清零、自己的命令流不引用单元地址，
       * 补一条就够，否则一条次级就把整个主命令缓冲的录制废掉。 */
      const enum panvk_poly_heap_exec heap_exec = panvk_poly_heap_exec_plan(
         secondary->state.uses_poly_heap, secondary->state.poly_heap_cell);
      uint64_t heap_cell = secondary->state.poly_heap_cell;

      if (heap_exec == PANVK_POLY_HEAP_EXEC_PRIMARY_CELL)
         heap_cell = panvk_per_arch(cmd_poly_heap_cell)(primary);

      /* 分不到时 panvk_cmd_alloc_from_pool 已在主命令缓冲上记了
       * VK_ERROR_OUT_OF_DEVICE_MEMORY，这一次执行不再发清零，后续命令也不录 */
      if (heap_exec != PANVK_POLY_HEAP_EXEC_SKIP && !heap_cell)
         break;

      if (heap_exec != PANVK_POLY_HEAP_EXEC_SKIP)
         cmd_reset_poly_heap_cell(primary, heap_cell);

      /* make sure the CS context is setup properly
       * to inherit the primary command buffer state
       */
      primary->state.tls.info.tls.size =
         MAX2(primary->state.tls.info.tls.size,
              secondary->state.tls.info.tls.size);
      panvk_per_arch(cmd_prepare_exec_cmd_for_draws)(primary, secondary);

      /* 次级命令缓冲继承谓词时，把"执行 / 不执行"写进子队列上下文的配置
       * 格：次级命令缓冲的每次发作业之前从这一格读。调用方自己也在继承时，
       * 这一格已经由更外层写进主命令缓冲的上下文，不重写。 */
      if (secondary->state.cond_render.inherited) {
         for (uint32_t j = 0; j < ARRAY_SIZE(primary->state.cs); j++) {
            struct cs_builder *sec_b = panvk_get_cs_builder(secondary, j);
            if (cs_is_empty(sec_b))
               continue;

            panvk_per_arch(cmd_flush_pending_sync)(
               primary, (enum panvk_subqueue_id)j);
            struct cs_builder *prim_b = panvk_get_cs_builder(primary, j);
            struct cs_index flag_val = cs_scratch_reg32(prim_b, 0);

            if (primary->state.cond_render.inherited)
               continue;

            if (primary->state.cond_render.enabled) {
               /* 调用方有直接谓词：解析成 0 / 1（1 为执行），与继承一侧的
                * NEQUAL 判断对齐。 */
               struct cs_index pred_addr = cs_scratch_reg64(prim_b, 2);

               cs_move64_to(prim_b, pred_addr,
                            primary->state.cond_render.addr);
               cs_load32_to(prim_b, flag_val, pred_addr, 0);

               if (primary->state.cond_render.exec_cond ==
                   MALI_CS_CONDITION_EQUAL) {
                  /* 反转：谓词为 0 时执行，翻成非零。 */
                  cs_if(prim_b, MALI_CS_CONDITION_NEQUAL, flag_val)
                     cs_move32_to(prim_b, flag_val, 0);
                  cs_else(prim_b)
                     cs_move32_to(prim_b, flag_val, 1);
               }
            } else {
               /* 没有谓词：总是执行。 */
               cs_move32_to(prim_b, flag_val, 1);
            }

            cs_store32(prim_b, flag_val, cs_subqueue_ctx_reg(prim_b),
                       offsetof(struct panvk_cs_subqueue_context,
                                cond_render_flag));
            cs_flush_stores(prim_b);
         }
      }

      /* 次级 COMPUTE 流里有时间戳报告槽复制时，复制会读取主命令缓冲此前
       * 在 VT/FRAG 上写入的报告槽；必须在把当前次级的任何 VT/FRAG 流追加进
       * 主命令缓冲之前、按主命令缓冲此刻已有的图形源流补一次 VT/FRAG→COMPUTE
       * 依赖（空源不建流）。放在子队列循环之后会把当前次级自己的 VT/FRAG 流
       * 也当成“此前活跃源”，与次级内部 COMPUTE→VT/FRAG 等待形成循环死锁。 */
      if (secondary->state.contains_ts_report_copy &&
          !cs_is_empty(panvk_get_cs_builder(secondary,
                                            PANVK_SUBQUEUE_COMPUTE))) {
         panvk_per_arch(cmd_flush_pending_sync)(primary,
                                                PANVK_SUBQUEUE_COMPUTE);
         panvk_per_arch(cmd_emit_timestamp_copy_dependency)(primary);
      }

      for (uint32_t j = 0; j < ARRAY_SIZE(primary->state.cs); j++) {
         struct cs_builder *sec_b = panvk_get_cs_builder(secondary, j);
         assert(cs_is_valid(sec_b));
         if (!cs_is_empty(sec_b)) {
            struct cs_builder *prim_b = panvk_get_cs_builder(primary, j);

            /* 次级要在这一子队列上干活：主命令缓冲此前只针对空子队列暂存的等待
             * 与缓存刷新先冲刷进主命令缓冲这条流。 */
            panvk_per_arch(cmd_flush_pending_sync)(
               primary, (enum panvk_subqueue_id)j);

            struct cs_index addr = cs_scratch_reg64(prim_b, 0);
            struct cs_index size = cs_scratch_reg32(prim_b, 2);
            cs_move64_to(prim_b, addr, cs_root_chunk_gpu_addr(sec_b));
            cs_move32_to(prim_b, size, cs_root_chunk_size(sec_b));
            cs_call(prim_b, addr, size);
            prim_b->req_resource_mask |= sec_b->req_resource_mask;
            /* 次级命令缓冲发完计算就结束时，主命令缓冲的下一次绘制要补等待。 */
            primary->state.cs[j].gs_compute_unsynced |=
               secondary->state.cs[j].gs_compute_unsynced;

            struct u_trace *prim_ut = &primary->utrace.uts[j];
            struct u_trace *sec_ut = &secondary->utrace.uts[j];
            u_trace_clone_append(u_trace_begin_iterator(sec_ut),
                                 u_trace_end_iterator(sec_ut), prim_ut, prim_b,
                                 panvk_per_arch(utrace_copy_buffer));
         }
      }

      /* rk3588gpu-win：次级发出的 sync64_add 与它各条流里写进进度号寄存器的增量
       * 都要算进主命令缓冲的账本。次级某条流空着没被 cs_call 时，它那些源的增量
       * 没进主命令缓冲该硬件子队列的寄存器，记进 pending_progress_sync 由主命令缓
       * 冲自己的冲刷或提交层的 prelude 补上。 */
      for (uint32_t k = 0; k < PANVK_SUBQUEUE_COUNT; k++)
         primary->state.sync_adds_total[k] +=
            secondary->state.sync_adds_total[k];

      for (uint32_t j = 0; j < PANVK_SUBQUEUE_COUNT; j++) {
         const bool sec_has_stream =
            !cs_is_empty(panvk_get_cs_builder(secondary, j));

         for (uint32_t k = 0; k < PANVK_SUBQUEUE_COUNT; k++) {
            if (sec_has_stream) {
               primary->state.progress_emitted[j][k] +=
                  secondary->state.progress_emitted[j][k];
            } else {
               primary->state.cs[j].pending_progress_sync[k] +=
                  secondary->state.sync_adds_total[k];
            }
         }
      }

      /* We need to propagate the suspending state of the secondary command
       * buffer if we want to avoid poisoning the reg file when the secondary
       * command buffer suspended the render pass. */
      primary->state.gfx.render.suspended =
         secondary->state.gfx.render.suspended;

      /* Inherit the occlusion query state so that if the secondary contains
       * begin/end, but the renderpass ends in the primary, the primary can
       * correctly detect that an oq has ended in EndRendering. */
      primary->state.gfx.render.oq = secondary->state.gfx.render.oq;

      /* rk3588gpu-win：统计查询的置可用位节点挂在子队列上下文里（执行次级命令
       * 缓冲时用的是主命令缓冲的上下文），这里只要把"有节点要收尾"的标志带过来，
       * 主命令缓冲的 EndRendering 就会收尾。 */
      primary->state.gfx.render.stats_chain |=
         secondary->state.gfx.render.stats_chain;

      /* rk3588gpu-win：次级命令缓冲写过时间戳的子队列要算在主命令缓冲上（收尾按它
       * 发等待），录过图形工作与"清零发了计算流、图形流还要补一道等待"两个标记
       * 同样带过来。次级自己的收尾（同时使用的次级命令缓冲）照旧按它自己的掩码。 */
      primary->state.ts_written_sq_mask |= secondary->state.ts_written_sq_mask;
      primary->state.contains_ts_report_copy |=
         secondary->state.contains_ts_report_copy;
      primary->state.has_gfx_work |= secondary->state.has_gfx_work;
      primary->state.ts_reset_fence_sq_mask |=
         secondary->state.ts_reset_fence_sq_mask;

      /* If the render context we passed to the secondary command buffer got
       * invalidated, reset the FB/tiler descs and treat things as if we
       * suspended the render pass, since those descriptors have been
       * re-emitted by the secondary command buffer already. */
      if (secondary->state.gfx.render.invalidate_inherited_ctx) {
         memset(&primary->state.gfx.render.fbds, 0,
                sizeof(primary->state.gfx.render.fbds));
         primary->state.gfx.render.tiler = 0;
         primary->state.gfx.render.flags |= VK_RENDERING_RESUMING_BIT;
      }
   }

   /* From the Vulkan 1.3.275 spec:
    *
    *    "When secondary command buffer(s) are recorded to execute on a
    *    primary command buffer, the secondary command buffer inherits no
    *    state from the primary command buffer, and all state of the primary
    *    command buffer is undefined after an execute secondary command buffer
    *    command is recorded. There is one exception to this rule - if the
    *    primary command buffer is inside a render pass instance, then the
    *    render pass and subpass state is not disturbed by executing secondary
    *    command buffers. For state dependent commands (such as draws and
    *    dispatches), any state consumed by those commands must not be
    *    undefined."
    *
    * Therefore, it's the client's job to reset all the state in the primary
    * after the secondary executes.  However, if we're doing any internal
    * dirty tracking, we may miss the fact that a secondary has messed with
    * GPU state if we don't invalidate all our internal tracking.
    */
   panvk_cmd_invalidate_state(primary);
}

/* rk3588gpu-win：VK_EXT_sample_locations 的两个动态命令。
 *
 * 报出扩展后应用按规范可以调这两个命令。原来两个入口落到 vk_entrypoint_stub，
 * 一调就 UNREACHABLE。两个命令只写命令缓冲的动态状态：一个写
 * ms.sample_locations_enable，一个写 ms.sample_locations 指向的
 * vk_sample_locations_state；csf/panvk_vX_cmd_draw.c 的 get_fb_descs 读的正是
 * 这两项，所以转发到公共实现即可，不必另写一份。
 *
 * vk_graphics_state.c 定义了这两个函数，但这个 mesa 版本的公共头没有给它们声明
 * （vk_common_Cmd* 一族都没有），所以在调用处补声明。签名与生成的
 * panvk_entrypoints.h 一致。 */
VKAPI_ATTR void VKAPI_CALL
vk_common_CmdSetSampleLocationsEXT(
   VkCommandBuffer commandBuffer,
   const VkSampleLocationsInfoEXT *pSampleLocationsInfo);

VKAPI_ATTR void VKAPI_CALL
vk_common_CmdSetSampleLocationsEnableEXT(VkCommandBuffer commandBuffer,
                                         VkBool32 sampleLocationsEnable);

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdSetSampleLocationsEXT)(
   VkCommandBuffer commandBuffer,
   const VkSampleLocationsInfoEXT *pSampleLocationsInfo)
{
   vk_common_CmdSetSampleLocationsEXT(commandBuffer, pSampleLocationsInfo);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdSetSampleLocationsEnableEXT)(VkCommandBuffer commandBuffer,
                                               VkBool32 sampleLocationsEnable)
{
   vk_common_CmdSetSampleLocationsEnableEXT(commandBuffer, sampleLocationsEnable);
}
