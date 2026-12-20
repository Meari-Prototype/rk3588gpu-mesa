/*
 * Copyright © 2024 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#include "bifrost/bifrost_compile.h"
#include "pan_desc.h"
#include "pan_encoder.h"
#ifdef PAN_WDDM
#include "lib/kmod/pan_wddm_kmod.h" /* 上板实验的开关查询 */
#endif
#include "util/log.h"
#include "panvk_cmd_alloc.h"
#include "panvk_cmd_buffer.h"
#include "panvk_cmd_gs.h"
#include "panvk_cmd_precomp.h"
#include "panvk_instr.h"
#include "panvk_macros.h"
#include "panvk_mempool.h"
#include "panvk_precomp_cache.h"
#include "panvk_precomp_num_wg.h"
#include "panvk_queue.h"

void
panvk_per_arch(dispatch_precomp)(struct panvk_precomp_ctx *ctx,
                                 struct panlib_precomp_grid grid,
                                 enum panlib_barrier barrier,
                                 enum libpan_shaders_program idx, void *data,
                                 size_t data_size)
{
   enum panlib_barrier supported_barriers =
      PANLIB_BARRIER_CSF_SYNC | PANLIB_BARRIER_CSF_WAIT;
   assert(!(barrier & ~supported_barriers) && "Unsupported barrier flags");
   assert(!(barrier & PANLIB_BARRIER_CSF_SYNC &&
            barrier & PANLIB_BARRIER_CSF_WAIT) &&
          "Cannot use both CSF_SYNC and CSF_WAIT barriers simultaneously");


   struct panvk_cmd_buffer *cmdbuf = ctx->cmdbuf;
   enum panvk_subqueue_id subqueue = ctx->use_vt_stream
                                        ? PANVK_SUBQUEUE_VERTEX_TILER
                                        : PANVK_SUBQUEUE_COMPUTE;
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(dev->vk.physical);
   const struct panvk_shader_variant *shader =
      panvk_per_arch(precomp_cache_get)(dev->precomp_cache, idx);
   assert(shader);

   struct pan_ptr push_uniforms = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, BIFROST_PRECOMPILED_KERNEL_SYSVALS_SIZE + data_size, 16);

   assert(push_uniforms.gpu);

   struct bifrost_precompiled_kernel_sysvals sysvals;
   sysvals.num_workgroups.x = grid.count[0];
   sysvals.num_workgroups.y = grid.count[1];
   sysvals.num_workgroups.z = grid.count[2];
   sysvals.printf_buffer_address = dev->printf.bo->addr.dev;

   bifrost_precompiled_kernel_prepare_push_uniforms(push_uniforms.cpu, data,
                                                    data_size, &sysvals);

   struct pan_compute_dim dim = {.x = grid.count[0],
                                 .y = grid.count[1],
                                 .z = grid.count[2]};

   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf, subqueue);

   uint64_t tsd = panvk_per_arch(cmd_dispatch_prepare_tls)(
      cmdbuf, shader, &dim, grid.csf.dynamic_count,
      panvk_wls_subqueue_uses_ring((unsigned)subqueue));
   assert(tsd);

   struct cs_builder *b = panvk_get_cs_builder(cmdbuf, subqueue);
   const struct cs_tracing_ctx *tracing_ctx = &cmdbuf->state.cs[subqueue].tracing;

   /* 间接执行按值传进来的索引缓冲：参数已经拷进这一块，把它从本条命令换成真实的
    * 地址与元素数，之后才发读这一块的作业（等待在补丁末尾）。四个暂存寄存器在这一
    * 处不承载别的值：4 号存命令地址、6 号存缓冲地址（都是 64 位），8 号存数据与商、
    * 9 号是右移的暂存。下面各段用的 0～3 号与屏障用的寄存器都在其之后重新写入。 */
   panvk_istat_precomp_ib_emit(
      b, &cmdbuf->state.istat,
      push_uniforms.gpu + BIFROST_PRECOMPILED_KERNEL_ARGS_OFFSET,
      cs_scratch_reg64(b, 4), cs_scratch_reg64(b, 6),
      cs_scratch_reg32(b, 8), cs_scratch_reg32(b, 9));

   /* rk3588gpu-win：发到顶点/分块命令流上时，先补这条流上之前的计算（几何
    * 各段之间的写后读）。计算子队列按原有的做法，行为不变。 */
   if (subqueue != PANVK_SUBQUEUE_COMPUTE)
      panvk_per_arch(cmd_gs_compute_barrier)(cmdbuf);

#ifdef PAN_WDDM
   /* 上板实验的读数：任何 PAN_WDDM_COHERENCY_DIAG 标志打开时，本进程第一次把
    * 预编译内核发到顶点/分块命令流上写一行。两个线程同时第一次走到时可能各写
    * 一行，不影响读数。 */
   if (subqueue != PANVK_SUBQUEUE_COMPUTE &&
       pan_wddm_kmod_coherency_diag(dev->kmod.dev) != 0) {
      static bool logged;

      if (!logged) {
         logged = true;
         mesa_logi("panvk: coherency diag: precompiled kernel %u dispatched on "
                   "the vertex/tiler stream (first time in this process; the "
                   "stream moves to the next iteration scoreboard slot)",
                   (unsigned)idx);
      }
   }
#endif

   /* Copy the global TLS pointer to the per-job TSD. */
   if (shader->info.tls_size) {
      cs_move64_to(b, cs_scratch_reg64(b, 0), cmdbuf->state.tls.desc.gpu);
      cs_load64_to(b, cs_scratch_reg64(b, 2), cs_scratch_reg64(b, 0), 8);
      cs_move64_to(b, cs_scratch_reg64(b, 0), tsd);
      cs_store64(b, cs_scratch_reg64(b, 2), cs_scratch_reg64(b, 0), 8);
      cs_flush_stores(b);
   }

   cs_update_compute_ctx(b) {
      /* No resource table */
      cs_move64_to(b, cs_sr_reg64(b, COMPUTE, SRT_0), 0);

      uint64_t fau_count =
         DIV_ROUND_UP(BIFROST_PRECOMPILED_KERNEL_SYSVALS_SIZE + data_size, 8);
      uint64_t fau_ptr = push_uniforms.gpu | (fau_count << 56);
      cs_move64_to(b, cs_sr_reg64(b, COMPUTE, FAU_0), fau_ptr);

      cs_move64_to(b, cs_sr_reg64(b, COMPUTE, SPD_0),
                   panvk_priv_mem_dev_addr(shader->spd));

      cs_move64_to(b, cs_sr_reg64(b, COMPUTE, TSD_0), tsd);

      /* Global attribute offset */
      cs_move32_to(b, cs_sr_reg32(b, COMPUTE, GLOBAL_ATTRIBUTE_OFFSET), 0);

      struct mali_compute_size_workgroup_packed wg_size;
      pan_pack(&wg_size, COMPUTE_SIZE_WORKGROUP, cfg) {
         cfg.workgroup_size_x = shader->cs.local_size.x;
         cfg.workgroup_size_y = shader->cs.local_size.y;
         cfg.workgroup_size_z = shader->cs.local_size.z;
         cfg.allow_merging_workgroups = false;
      }
      cs_move32_to(b, cs_sr_reg32(b, COMPUTE, WG_SIZE), wg_size.opaque[0]);

      /* Job offset */
      cs_move32_to(b, cs_sr_reg32(b, COMPUTE, JOB_OFFSET_X), 0);
      cs_move32_to(b, cs_sr_reg32(b, COMPUTE, JOB_OFFSET_Y), 0);
      cs_move32_to(b, cs_sr_reg32(b, COMPUTE, JOB_OFFSET_Z), 0);

      /* Job size */
      if (!grid.csf.dynamic_count) {
         cs_move32_to(b, cs_sr_reg32(b, COMPUTE, JOB_SIZE_X), grid.count[0]);
         cs_move32_to(b, cs_sr_reg32(b, COMPUTE, JOB_SIZE_Y), grid.count[1]);
         cs_move32_to(b, cs_sr_reg32(b, COMPUTE, JOB_SIZE_Z), grid.count[2]);
      } else {
         /* 动态组数：JOB_SIZE_* 已由调用方写好，这里把它们补写进推常量开头的
          * 组数三个字（预编译内核从那里读 cl_num_groups）。打包时那三个字是
          * grid.count 的 0，不补写时按组数算步长的内核步长为 0、作业不结束。
          * 做法与原因见 panvk_precomp_num_wg.h。 */
         panvk_precomp_emit_dyn_num_workgroups(b, push_uniforms.gpu,
                                               cs_scratch_reg64(b, 0));
      }
   }

   cs_next_iter_sb(cmdbuf, subqueue, cs_scratch_reg_tuple(b, 0, 2));

   unsigned task_axis = MALI_TASK_AXIS_X;
   unsigned task_increment = 0;
   if (grid.csf.dynamic_count) {
      /* Use run_compute with a set task axis instead of run_compute_indirect as
       * run_compute_indirect has been found to cause intermittent hangs. This
       * is safe, as the task increment will be clamped by the job size along
       * the specified axis.
       * The chosen task axis is potentially suboptimal, as choosing good
       * increment/axis parameters requires knowledge of job dimensions, but
       * this is somewhat offset by run_compute being a native instruction. */
      task_increment = pan_calc_workgroups_per_task(
         &shader->cs.local_size, &phys_dev->kmod.dev->props);
   } else {
      panvk_per_arch(calculate_task_axis_and_increment)(
         shader, phys_dev, &dim, &task_axis, &task_increment);
   }
   /* 条件渲染：绘制与派发录制期间发出的预编译内核受谓词控制；查询的复制与复位
    * 不置 cover_precomp，其作业仍然执行。同步与等待留在包装之外。13、14 号暂存
    * 寄存器在这一处不被使用：追踪暂存用 0～3 号。 */
   if (cmdbuf->state.cond_render_cover_precomp) {
      panvk_cond_render_regs(cmdbuf, b, 13, 14)
         cs_trace_run_compute(b, tracing_ctx, cs_scratch_reg_tuple(b, 0, 4),
                              task_increment, task_axis,
                              cs_shader_res_sel(0, 0, 0, 0));
   } else {
      cs_trace_run_compute(b, tracing_ctx, cs_scratch_reg_tuple(b, 0, 4),
                           task_increment, task_axis,
                           cs_shader_res_sel(0, 0, 0, 0));
   }

   if (barrier & PANLIB_BARRIER_CSF_SYNC) {
#if PAN_ARCH >= 11
      struct cs_index sync_addr = cs_scratch_reg64(b, 0);
      struct cs_index add_val = cs_scratch_reg64(b, 2);

      cs_load64_to(b, sync_addr, cs_subqueue_ctx_reg(b),
                   offsetof(struct panvk_cs_subqueue_context, syncobjs));
      cs_add64(b, sync_addr, sync_addr,
               subqueue * sizeof(struct panvk_cs_sync64));
      cs_move64_to(b, add_val, 1);
      panvk_instr_sync64_add(cmdbuf, subqueue, true, MALI_CS_SYNC_SCOPE_CSG,
                             add_val, sync_addr, cs_defer_indirect());
#else
      struct cs_index sync_addr = cs_scratch_reg64(b, 0);
      struct cs_index add_val = cs_scratch_reg64(b, 2);

      cs_load64_to(b, sync_addr, cs_subqueue_ctx_reg(b),
                   offsetof(struct panvk_cs_subqueue_context, syncobjs));

      cs_add64(b, sync_addr, sync_addr,
               subqueue * sizeof(struct panvk_cs_sync64));
      cs_move64_to(b, add_val, 1);

      /* rk3588gpu-win：同 flush_tiling / cmd_dispatch_job，v10 延迟 SYNC_ADD64
       * 等全部迭代槽，避免跨槽乱序推进子队列同步对象序号。 */
      panvk_instr_sync64_add(cmdbuf, subqueue, true, MALI_CS_SYNC_SCOPE_CSG,
                             add_val, sync_addr,
                             cs_defer(dev->csf.sb.all_iters_mask,
                                      SB_ID(DEFERRED_SYNC)));
#endif

      cmdbuf->state.sync_adds_total[subqueue]++;
      ++cmdbuf->state.cs[subqueue].relative_sync_point;
   } else if (barrier & PANLIB_BARRIER_CSF_WAIT) {
#if PAN_ARCH >= 11
      cs_wait_indirect(b);
#else
      struct cs_index iter_sb = cs_scratch_reg32(b, 0);
      struct cs_index cmp_scratch = cs_scratch_reg32(b, 1);

      cs_load32_to(b, iter_sb, cs_subqueue_ctx_reg(b),
                   offsetof(struct panvk_cs_subqueue_context, iter_sb));

      cs_match(b, iter_sb, cmp_scratch) {
#define CASE(x)                                                                \
      cs_case(b, SB_ITER(x)) {                                                 \
         cs_wait_slot(b, SB_ITER(x));                                          \
      }

         CASE(0)
         CASE(1)
         CASE(2)
         CASE(3)
         CASE(4)
#undef CASE
      }
#endif
   }

   if (subqueue == PANVK_SUBQUEUE_COMPUTE) {
      /* XXX: clobbers the registers instead to avoid recreating them when
       * calling a dispatch after? */
      compute_state_set_dirty(cmdbuf, CS);
      compute_state_set_dirty(cmdbuf, DESC_STATE);
      compute_state_set_dirty(cmdbuf, PUSH_UNIFORMS);
   } else {
      /* rk3588gpu-win：这条流上的预编译内核也占了 0～39 号暂存寄存器，图形
       * 状态置脏，并记下写还没同步。 */
      panvk_per_arch(cmd_gs_compute_reset_idvs)(cmdbuf);
      cmdbuf->state.cs[subqueue].gs_compute_unsynced = true;
   }
}
