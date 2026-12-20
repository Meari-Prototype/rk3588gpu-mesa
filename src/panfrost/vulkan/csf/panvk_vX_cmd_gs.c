/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 顶点/分块命令流上的计算派发：几何着色器的各段与软件顶点着色器都在这条流上
 * 先运行计算、再由 rast 的 IDVS 取结果画。要点有四条。
 *
 * 1. 暂存寄存器重叠。v10 的 COMPUTE SR 与 IDVS SR 都是 0～39 号：资源表、
 *    推常量、SPD、TSD、GLOBAL_ATTRIBUTE_OFFSET，再往上是计算的工作组数与
 *    绘制的索引与实例参数。PanVK 只在图形状态变脏时重写 IDVS 寄存器，所以每发
 *    一次计算都要把对应的图形状态置脏（cmd_gs_compute_reset_idvs）。
 * 2. 写后读。计算写的缓冲由后面的计算或 IDVS 读，中间要等计算完成并失效只读
 *    缓存。派发前与下一次绘制前各补一次（cmd_gs_compute_barrier），照 gallium 的
 *    csf_xfb_barrier。
 * 3. 计算资源。这条子队列平时只申请 IDVS 与分块；发过计算后提交前改运行带计算资源
 *    的 REQ_RESOURCE 流（panvk_vX_gpu_queue.c 的 get_optional_resource_mask）。
 * 4. 参数缓冲。直接绘制由 CPU 填；间接绘制与图元重启由 libpan 的 setup 内核在
 *    GPU 上填，图元重启的索引由 unroll 内核先展开到 heap。
 *
 * 寄存器写法照 gallium 的 GENX(csf_launch_gs_compute)（pan_csf.c）。
 * 本文件发各段计算与预编译内核，不发 IDVS：派发链接在本文件末尾，rast 的绘制在
 * panvk_vX_cmd_draw.c。
 */
// 文档：VK-GTS-GEOM、VK-GTS-TESS、VK-GTS-MESH、VK-GTS-STATS

#include "genxml/gen_macros.h"

/* rk3588gpu-win：setup 内核在本文件手工派发，FAU 块（sysvals + 内核
 * 入参）的排布用这份头。 */
#include "bifrost/bifrost_compile.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "panvk_bary_route.h"
#include "panvk_buffer.h"
#include "panvk_cmd_alloc.h"
#include "panvk_cmd_buffer.h"
#include "panvk_cmd_desc_state.h"
#include "panvk_cmd_dispatch.h"
#include "panvk_cmd_gs.h"
#include "panvk_cmd_gs_indirect.h"
#include "panvk_cmd_gs_params.h"
#include "panvk_cmd_precomp.h"
#include "panvk_cmd_tess.h"
#include "panvk_cmd_tess_chain.h"
#include "panvk_cmd_tess_indirect.h"
#include "panvk_cmd_tess_params.h"
#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_macros.h"
#include "panvk_mempool.h"
#include "panvk_nir_lower_gs.h"
#include "panvk_nir_lower_poly.h"
#include "panvk_passthrough_gs.h"
#include "panvk_physical_device.h"
#include "panvk_polygon_mode_draw.h"
#include "panvk_polygon_mode_gs.h"
#include "panvk_precomp_cache.h"
#include "panvk_query_pool.h"
#include "panvk_shader.h"
#include "panvk_tess.h"
#include "panvk_tls_layout.h"
#include "panvk_vs_sidefx.h"

#include "pan_desc.h"
#include "pan_encoder.h"
#include "pan_props.h"

#include "util/os_misc.h"
#include "util/u_atomic.h"

#include "compiler/shader_enums.h"
#include "util/u_math.h"
#include "vk_util.h"

static struct cs_builder *
get_vt_builder(struct panvk_cmd_buffer *cmdbuf)
{
   return panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
}

/* 计算写与后续读之间：先等这条命令流全部 iter 槽上未完成的作业完成（含刚发的
 * 计算），再清 LSC、失效其它只读 L1。缓存规则见 panvk_vX_cmd_buffer.c 的
 * add_memory_dependency：L2 统一、LS 与 L2 一致，GPU 内的写后读只需失效只读缓存，
 * 所以 L2 不刷、LSC 只清。
 *
 * 等全部 iter 槽，不读当前槽号：iter 槽是移动目标，prepare_draw 换渲染通道时把
 * 槽 +1，派发链在它之前发出时计算信号的是旧槽，读当前槽会等错。v10、v11 用同
 * 一条写法，不另开专属槽；代价是计算前面未完成的 IDVS 都要等完，以后换独立槽。
 */
void
panvk_per_arch(cmd_gs_compute_barrier)(struct panvk_cmd_buffer *cmdbuf)
{
   struct panvk_cs_state *cs_state =
      &cmdbuf->state.cs[PANVK_SUBQUEUE_VERTEX_TILER];

   if (!cs_state->gs_compute_unsynced)
      return;

   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf,
                                          PANVK_SUBQUEUE_VERTEX_TILER);
   struct cs_builder *b = &cs_state->builder;
   struct cs_index flush_id = cs_scratch_reg32(b, 0);
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);

   cs_wait_slots(b, dev->csf.sb.all_iters_mask);

   cs_move32_to(b, flush_id, 0);
   cs_flush_caches(b, MALI_CS_FLUSH_MODE_NONE, MALI_CS_FLUSH_MODE_CLEAN,
                   MALI_CS_OTHER_FLUSH_MODE_INVALIDATE, flush_id,
                   cs_defer(SB_IMM_MASK, SB_ID(IMM_FLUSH)));
   cs_wait_slot(b, SB_ID(IMM_FLUSH));

   cs_state->gs_compute_unsynced = false;
}

/* 计算派发占用了 IDVS 的 0～39 号暂存寄存器。这里把 PanVK 用来填这些寄存器的
 * 图形状态置脏，下一次绘制按新状态重写；逐项对应关系见
 * rk3588gpu-win/docs/vulkan/gs-tess-so/geometry/platform.md。
 *
 * 不在这里置的：
 * - 32～37 号（GLOBAL_ATTRIBUTE_OFFSET、索引与实例的四个参数）每次绘制都写。
 * - 2～3、6～7、10～11、14～15、22～23、26～31 号 PanVK 不使用，计算写坏了不影响
 *   绘制。
 *
 * state.gfx.tsd 只在命令缓冲里第一次绘制、或每次计算之后为 0，计算写坏 TSD_0 后
 * 必须清掉它，update_tls 才会重写：TSD 没有脏位。
 */
void
panvk_per_arch(cmd_gs_compute_reset_idvs)(struct panvk_cmd_buffer *cmdbuf)
{
   /* 0～7 号 SRT：VS 的是 SRT_0，FS 的是 SRT_2；DESC_STATE 决定要不要重建资源
    * 表，置了它下一次 prepare_vs/prepare_fs 会重写资源表并重发 SRT。 */
   gfx_state_set_dirty(cmdbuf, VS);
   gfx_state_set_dirty(cmdbuf, FS);
   gfx_state_set_dirty(cmdbuf, DESC_STATE);

   /* 8～15 号 FAU：VS 的推常量在 FAU_0，FS 的在 FAU_2。 */
   gfx_state_set_dirty(cmdbuf, VS_PUSH_UNIFORMS);
   gfx_state_set_dirty(cmdbuf, FS_PUSH_UNIFORMS);

   /* 16～23 号 SPD：VS 的位置段与 varying 段跟 VS 脏位走，FS 的跟 FS 脏位走
    * （经 fs_user_dirty）。38 号 DCD2 也由 fs_user_dirty 带出。 */

   /* 39 号 INDEX_BUFFER_SIZE 与 54～55 号 INDEX_BUFFER 跟索引缓冲的脏位走。 */
   gfx_state_set_dirty(cmdbuf, IB);

   /* 24～25 号 TSD_0：update_tls 只在没有缓存值时写。 */
   cmdbuf->state.gfx.tsd = 0;
}

static void
get_task_axis_and_increment(const struct panvk_shader_variant *shader,
                            struct panvk_physical_device *phys_dev,
                            const unsigned grid[3], bool dynamic_grid,
                            unsigned *task_axis, unsigned *task_increment)
{
   /* 软件顶点着色器按 VERTEX 阶段编，本地大小不在 cs.local_size 里（那里是 0），
    * 1×1×1 的组按 gallium 的做法固定在 Z 轴上步进 1。 */
   if (shader->info.stage == MESA_SHADER_VERTEX) {
      *task_axis = MALI_TASK_AXIS_Z;
      *task_increment = 1;
      return;
   }

   if (dynamic_grid) {
      /* 网格数在 GPU 内存里，CPU 不知道。照 panvk_vX_cmd_precomp.c 的动态网格
       * 取法：X 轴，一个 task 放一个核能同时放的组数，多出来的由 JOB_SIZE 截住。 */
      *task_axis = MALI_TASK_AXIS_X;
      *task_increment = pan_calc_workgroups_per_task(&shader->cs.local_size,
                                                     &phys_dev->kmod.dev->props);
      return;
   }

   struct pan_compute_dim dim = {.x = grid[0], .y = grid[1], .z = grid[2]};

   panvk_per_arch(calculate_task_axis_and_increment)(
      shader, phys_dev, &dim, task_axis, task_increment);
}

void
panvk_per_arch(cmd_gs_launch_compute)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_shader_variant *shader,
   uint64_t spd, uint64_t res_table, uint64_t push_uniforms,
   unsigned push_uniforms_count, bool allow_merging, unsigned attribute_offset,
   const unsigned wg[3], const unsigned grid[3], uint64_t grid_addr)
{
   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf,
                                          PANVK_SUBQUEUE_VERTEX_TILER);

   assert(shader);
   assert(wg[0] && wg[1] && wg[2]);
   assert(grid_addr || (grid[0] && grid[1] && grid[2]));

   /* 静态数量的 count 段编出空二进制，没有描述符，不派发。 */
   if (!spd)
      return;

   struct panvk_physical_device *phys_dev = to_panvk_physical_device(
      cmdbuf->vk.base.device->physical);
   struct cs_builder *b = get_vt_builder(cmdbuf);
   const struct cs_tracing_ctx *tracing_ctx =
      &cmdbuf->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].tracing;
   const bool dynamic_grid = grid_addr != 0;

   /* 上一级计算（或这次绘制之前那次计算）写的数据这次要读：先等它写完。 */
   panvk_per_arch(cmd_gs_compute_barrier)(cmdbuf);

   /* 每段自己的 TSD：栈大小取这一段自己的，同时把命令缓冲的共享 TLS 抬到所有
    * 发过的段与软件 VS 里的最大值（EndCommandBuffer 的 emit_tls 按它分块）。 */
   struct pan_compute_dim dim = {
      .x = dynamic_grid ? 0 : grid[0],
      .y = dynamic_grid ? 0 : grid[1],
      .z = dynamic_grid ? 0 : grid[2],
   };
   uint64_t tsd = panvk_per_arch(cmd_dispatch_prepare_tls)(cmdbuf, shader, &dim,
                                                           dynamic_grid, false);
   if (!tsd)
      return;

   /* 把共享 TLS 的基址拷进这次的 TSD，写法同 panvk_vX_cmd_dispatch.c。 */
   if (shader->info.tls_size) {
      cs_move64_to(b, cs_scratch_reg64(b, 0), cmdbuf->state.tls.desc.gpu);
      cs_load64_to(b, cs_scratch_reg64(b, 2), cs_scratch_reg64(b, 0), 8);
      cs_move64_to(b, cs_scratch_reg64(b, 0), tsd);
      cs_store64(b, cs_scratch_reg64(b, 2), cs_scratch_reg64(b, 0), 8);
      cs_flush_stores(b);
   }

   cs_update_compute_ctx(b) {
      cs_move64_to(b, cs_sr_reg64(b, COMPUTE, SRT_0), res_table);

      cs_move64_to(b, cs_sr_reg64(b, COMPUTE, FAU_0),
                   push_uniforms | ((uint64_t)push_uniforms_count << 56));

      cs_move64_to(b, cs_sr_reg64(b, COMPUTE, SPD_0), spd);

      cs_move64_to(b, cs_sr_reg64(b, COMPUTE, TSD_0), tsd);

      cs_move32_to(b, cs_sr_reg32(b, COMPUTE, GLOBAL_ATTRIBUTE_OFFSET),
                   attribute_offset);

      struct mali_compute_size_workgroup_packed wg_size;
      pan_pack(&wg_size, COMPUTE_SIZE_WORKGROUP, cfg) {
         cfg.workgroup_size_x = wg[0];
         cfg.workgroup_size_y = wg[1];
         cfg.workgroup_size_z = wg[2];
         cfg.allow_merging_workgroups = allow_merging;
      }
      cs_move32_to(b, cs_sr_reg32(b, COMPUTE, WG_SIZE), wg_size.opaque[0]);

      /* base_workgroup_id 在 Mali 上不影响 wg_id，偏移固定写 0。 */
      cs_move32_to(b, cs_sr_reg32(b, COMPUTE, JOB_OFFSET_X), 0);
      cs_move32_to(b, cs_sr_reg32(b, COMPUTE, JOB_OFFSET_Y), 0);
      cs_move32_to(b, cs_sr_reg32(b, COMPUTE, JOB_OFFSET_Z), 0);

      if (dynamic_grid) {
         /* 网格数是 setup 内核刚写进内存的三个工作组数。放在屏障之后装，读到
          * 的才是这次绘制的值。 */
         cs_move64_to(b, cs_scratch_reg64(b, 0), grid_addr);
         cs_load_to(b, cs_sr_reg_tuple(b, COMPUTE, JOB_SIZE_X, 3),
                    cs_scratch_reg64(b, 0), BITFIELD_MASK(3), 0);
      } else {
         cs_move32_to(b, cs_sr_reg32(b, COMPUTE, JOB_SIZE_X), grid[0]);
         cs_move32_to(b, cs_sr_reg32(b, COMPUTE, JOB_SIZE_Y), grid[1]);
         cs_move32_to(b, cs_sr_reg32(b, COMPUTE, JOB_SIZE_Z), grid[2]);
      }
   }

   /* 不用 RUN_COMPUTE_INDIRECT：它在开发板会间歇性挂住，见
    * panvk_vX_cmd_dispatch.c 的说明。动态网格由调用方先装进 JOB_SIZE_*，这里仍然
    * 发 RUN_COMPUTE，沿轴每 task 发一批，多出来的由 JOB_SIZE 截住。 */
   unsigned task_axis, task_increment;

   get_task_axis_and_increment(shader, phys_dev, grid, dynamic_grid, &task_axis,
                               &task_increment);

   /* 条件渲染：包住这次计算作业。前面的屏障与后面的状态置脏不包。13、14 号暂存
    * 寄存器在这一处不被使用：追踪暂存用 0～3 号，而外层几何与细分的间接绘制循环
    * 把 16 号当循环计数。 */
   panvk_cond_render_regs(cmdbuf, b, 13, 14)
      cs_trace_run_compute(b, tracing_ctx, cs_scratch_reg_tuple(b, 0, 4),
                           task_increment, task_axis,
                           cs_shader_res_sel(0, 0, 0, 0));

   /* 计算刚写过这条流的 0～39 号寄存器：图形状态置脏，下次绘制重写；同时记下
    * 写还没同步，下一次计算或 IDVS 之前补等待与缓存维护。 */
   panvk_per_arch(cmd_gs_compute_reset_idvs)(cmdbuf);
   cmdbuf->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].gs_compute_unsynced = true;
}

/* rk3588gpu-win：直接绘制的尺寸超 32 位时丢弃这次绘制。每种原因前 4 次记，
 * 之后每 1024 次记一次，写法照 gallium 的 pan_gs_skip。日志写对象（命令缓冲）、
 * 字段（哪一项超限）、取值与绘制计数。
 */
static void
direct_params_skip(struct panvk_cmd_buffer *cmdbuf,
                   enum panvk_gs_direct_status status, uint64_t value,
                   const struct panvk_draw_info *draw)
{
   static unsigned counter[PANVK_GS_DIRECT_STATUS_COUNT];
   unsigned n = p_atomic_inc_return(&counter[status]);

   if (n > 4 && (n % 1024) != 0)
      return;

   mesa_logw("panvk: geometry draw on command buffer %p skipped: %s "
             "(vertices %u, instances %u, value %" PRIu64
             "; #%u of this kind)",
             (void *)cmdbuf, panvk_gs_direct_status_str(status),
             draw->vertex.count, draw->instance.count, value, n);
}

/* rk3588gpu-win：几何路径丢弃这次绘制的原因。每种原因前 4 次记，之后每
 * 1024 次记一次，写法照本文件的 direct_params_skip 与 gallium 的 pan_gs_skip。
 */
enum panvk_gs_skip_reason {
   /* 本命令缓冲的堆描述符单元分不出来（命令缓冲内存不足；堆本身每条 GPU 队列
    * 一块，建队列时已分配）。 */
   PANVK_GS_SKIP_HEAP_INIT,

   /* CPU 算出的用量上界超过 heap（只对数量在 CPU 上的直接绘制）。 */
   PANVK_GS_SKIP_HEAP_BOUND,

   /* 动态形状的主 GS 编出空二进制。 */
   PANVK_GS_SKIP_MAIN,

   PANVK_GS_SKIP_REASON_COUNT,
};

static const char *
gs_skip_reason_str(enum panvk_gs_skip_reason reason)
{
   switch (reason) {
   case PANVK_GS_SKIP_HEAP_INIT:
      return "no command buffer memory for the poly heap descriptor";
   case PANVK_GS_SKIP_HEAP_BOUND:
      return "the worst-case poly heap usage exceeds the heap";
   case PANVK_GS_SKIP_MAIN:
      return "main geometry shader has no binary for a dynamic shape";
   default:
      return "unknown reason";
   }
}

static void
gs_skip(struct panvk_cmd_buffer *cmdbuf, const struct panvk_draw_info *draw,
        enum panvk_gs_skip_reason reason, const struct panvk_shader *gs,
        uint64_t value)
{
   static unsigned counter[PANVK_GS_SKIP_REASON_COUNT];
   unsigned n = p_atomic_inc_return(&counter[reason]);

   if (n > 4 && (n % 1024) != 0)
      return;

   switch (reason) {
   case PANVK_GS_SKIP_HEAP_INIT:
      mesa_logw("panvk: geometry draw on command buffer %p skipped: %s "
                "(poly heap %u bytes, init result %" PRIi32
                "; #%u of this kind)",
                (void *)cmdbuf, gs_skip_reason_str(reason),
                (unsigned)PANVK_POLY_HEAP_SIZE, (int32_t)value, n);
      break;
   case PANVK_GS_SKIP_HEAP_BOUND:
      mesa_logw("panvk: geometry draw on command buffer %p skipped: %s "
                "(poly heap %u bytes, worst case %" PRIu64
                " bytes, vertex count %u, instances %u; #%u of this kind)",
                (void *)cmdbuf, gs_skip_reason_str(reason),
                (unsigned)PANVK_POLY_HEAP_SIZE, value, draw->vertex.count,
                draw->instance.count, n);
      break;
   case PANVK_GS_SKIP_MAIN:
      mesa_logw("panvk: geometry draw on command buffer %p skipped: %s "
                "(geometry shader %p, shape %u; vertex count %u, instances %u; "
                "#%u of this kind)",
                (void *)cmdbuf, gs_skip_reason_str(reason), (const void *)gs,
                gs ? gs->gs_info.shape : 0, draw->vertex.count,
                draw->instance.count, n);
      break;
   default:
      mesa_logw("panvk: geometry draw on command buffer %p skipped: %s "
                "(vertex count %u, instances %u; #%u of this kind)",
                (void *)cmdbuf, gs_skip_reason_str(reason), draw->vertex.count,
                draw->instance.count, n);
      break;
   }
}

/* 两个参数缓冲的常数部分：两段的汇点都是设备级那一页（写丢弃、谁也不读）；只读
 * 的地基址用 PAN_SHADER_OOB_ADDRESS。数量与各缓冲地址由调用方填。 */
static void
gs_params_set_sinks(struct panvk_gs_direct_params *params, uint64_t sink)
{
   for (unsigned i = 0; i < POLY_MAX_VERTEX_STREAMS; i++) {
      params->gp.prims_generated_counter[i] = sink;
      params->gp.xfb_prims_generated_counter[i] = sink;
      params->gp.xfb_overflow[i] = sink;
   }
   params->gp.xfb_any_overflow = sink;

   for (unsigned i = 0; i < POLY_MAX_SO_BUFFERS; i++) {
      params->gp.xfb_offs_ptrs[i] = sink;
      params->gp.xfb_base_original[i] = PAN_SHADER_OOB_ADDRESS;
      params->gp.xfb_base[i] = sink;
      params->gp.xfb_size[i] = 0;
   }

   /* 流输出的写记录：缺省不记。RK_GS_XFB_TRACE 打开时 rast 段无条件读记录缓冲
    * 头里的绘制序号，地址必须可读，所以填只读汇点而不是 0；关着时 rast 段不读
    * 这两个字段。要记录的绘制由 gs_params_set_xfb_trace 改写。 */
   params->gp.xfb_trace = PAN_SHADER_OOB_ADDRESS;
   params->gp.xfb_trace_records = 0;
}

/* RK_GS_XFB_TRACE：给这次绘制分一块写记录缓冲，把地址填进几何参数，并在命令缓冲上
 * 记下它与几何参数缓冲的 CPU 地址，命令缓冲重置或销毁时读回（cmd_xfb_trace_flush）。
 *
 * 只记"几何着色器带流输出信息、变换反馈活动"的绘制。每个命令缓冲最多
 * PANVK_XFB_TRACE_MAX_RECS 次；进程内前 16 次、之后每 1024 次记一次。不记的绘制
 * 保持 gs_params_set_sinks 填的只读汇点。
 *
 * 记录缓冲放 XFB_TRACE_RECORDS 条：记录下标是
 * ((rast 顶点号 * 槽数 + 槽) * 份数 + 份)，这个大小覆盖 rast 顶点号 0～15。
 *
 * gp_cpu 是几何参数缓冲的 CPU 地址。调用方随后把 params->gp 拷进去；pre-GS 在 GPU
 * 上把 xfb_verts 与 xfb_base 写回同一块内存。input_primitives 填 0、dynamic 填真
 * 表示数量在 GPU 上算。
 */
#define XFB_TRACE_RECORDS                                                      \
   (16u * POLY_XFB_TRACE_SLOTS * POLY_XFB_TRACE_COPIES)

static void
gs_params_set_xfb_trace(struct panvk_gs_direct_params *params,
                        struct panvk_cmd_buffer *cmdbuf,
                        const struct poly_gs_info *gsi, const void *gp_cpu,
                        uint32_t input_primitives, bool dynamic)
{
   static unsigned counter;

   if (!panvk_gs_xfb_trace_enabled() || !gsi->xfb ||
       !cmdbuf->state.gfx.xfb.active ||
       cmdbuf->xfb_trace.count >= ARRAY_SIZE(cmdbuf->xfb_trace.recs))
      return;

   const unsigned n = p_atomic_inc_return(&counter);
   if (n > 16 && (n % 1024) != 0)
      return;

   const uint32_t words =
      POLY_XFB_TRACE_HEADER_WORDS + XFB_TRACE_RECORDS * POLY_XFB_TRACE_WORDS;
   struct pan_ptr mem = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, words * sizeof(uint32_t), 16);
   if (!mem.gpu) {
      mesa_logw("panvk: xfb trace #%u on command buffer %p skipped: no "
                "command buffer memory for %u bytes",
                n, (void *)cmdbuf, (unsigned)(words * sizeof(uint32_t)));
      return;
   }

   uint32_t *cpu = mem.cpu;
   memset(cpu, 0, words * sizeof(uint32_t));
   cpu[0] = POLY_XFB_TRACE_MAGIC;
   cpu[1] = n;
   cpu[2] = XFB_TRACE_RECORDS;

   params->gp.xfb_trace = mem.gpu;
   params->gp.xfb_trace_records = XFB_TRACE_RECORDS;

   cmdbuf->xfb_trace.recs[cmdbuf->xfb_trace.count++] =
      (struct panvk_xfb_trace_rec){
         .trace = cpu,
         .gp = gp_cpu,
         .serial = n,
         .records = XFB_TRACE_RECORDS,
         .input_primitives = input_primitives,
         .dynamic = dynamic,
      };
}

/* 一次绘制的记录写成几行。头一行是汇总：这次绘制给 pre-GS 的缓冲地址与大小、pre-GS
 * 写回的顶点上限与加了偏移的基址、记录条数与其中被挡、被截断的条数。之后每条记录
 * 一行（最多 XFB_TRACE_PRINT_RECORDS 行）：写到第几个顶点、输出槽、缓冲号、是否
 * 在上限内（accepted）、是否被 live 条件挡掉（blocked），与要写的四个字。
 *
 * 读回的三种结果分别说明：
 * - 记录 0 条：rast 段没有为这次绘制执行流输出写。命令缓冲没有提交、rast 段没有
 *   发、或派发链在 rast 之前失败。
 * - 有记录但全部 blocked 或 accepted 为 0：写被 live 条件挡掉，或被 pre-GS 算出的
 *   顶点上限截断（看汇总行的 xfb_verts 与 xfb_size）。
 * - 有记录、accepted 为 1、blocked 为 0：这个值已经写进 xfb_base 加偏移的地址。
 */
#define XFB_TRACE_PRINT_RECORDS 16u

static void
xfb_trace_print(const struct panvk_cmd_buffer *cmdbuf,
                const struct panvk_xfb_trace_rec *rec)
{
   const uint32_t *w = rec->trace;
   const struct poly_geometry_params *gp = rec->gp;
   unsigned total = 0, blocked = 0, truncated = 0;

   for (uint32_t i = 0; i < rec->records; i++) {
      const uint32_t *r =
         w + POLY_XFB_TRACE_HEADER_WORDS + i * POLY_XFB_TRACE_WORDS;

      if (r[0] != POLY_XFB_TRACE_MAGIC || r[17] != rec->serial)
         continue;

      total++;
      blocked += r[19] != 0;
      truncated += r[9] == 0;
   }

   mesa_logi("panvk: xfb trace #%u: command buffer %p, %u input primitive(s)%s"
             ", xfb_base_original 0x%" PRIx64 "/0x%" PRIx64 "/0x%" PRIx64
             "/0x%" PRIx64 ", xfb_size 0x%x/0x%x/0x%x/0x%x, after pre-GS: "
             "xfb_verts 0x%x/0x%x/0x%x/0x%x, xfb_base 0x%" PRIx64 "/0x%" PRIx64
             "/0x%" PRIx64 "/0x%" PRIx64 "; %u record(s), %u blocked by the "
             "live-vertex check, %u beyond xfb_verts%s",
             rec->serial, (const void *)cmdbuf, rec->input_primitives,
             rec->dynamic ? " (count computed on the GPU)" : "",
             (uint64_t)gp->xfb_base_original[0],
             (uint64_t)gp->xfb_base_original[1],
             (uint64_t)gp->xfb_base_original[2],
             (uint64_t)gp->xfb_base_original[3], gp->xfb_size[0],
             gp->xfb_size[1], gp->xfb_size[2], gp->xfb_size[3],
             gp->xfb_verts[0], gp->xfb_verts[1], gp->xfb_verts[2],
             gp->xfb_verts[3], (uint64_t)gp->xfb_base[0],
             (uint64_t)gp->xfb_base[1], (uint64_t)gp->xfb_base[2],
             (uint64_t)gp->xfb_base[3], total, blocked, truncated,
             total == 0 ? ": the rast segment ran no transform feedback write "
                          "for this draw (the command buffer was not "
                          "submitted, the rast segment was not emitted, or "
                          "the dispatch chain stopped before it)"
                        : "");

   unsigned shown = 0;

   for (uint32_t i = 0;
        i < rec->records && shown < XFB_TRACE_PRINT_RECORDS; i++) {
      const uint32_t *r =
         w + POLY_XFB_TRACE_HEADER_WORDS + i * POLY_XFB_TRACE_WORDS;

      if (r[0] != POLY_XFB_TRACE_MAGIC || r[17] != rec->serial)
         continue;

      shown++;
      mesa_logi("panvk: xfb trace #%u: xfb vertex %u, output slot %u, copy "
                "%u, rast index 0x%x (output vertex %u, primitive %u, "
                "instance %u, call %u), strip base %u length %u position %u, "
                "buffer %u, accepted %u, blocked %u, value 0x%08x 0x%08x "
                "0x%08x 0x%08x",
                rec->serial, r[7], r[8], r[3], r[1], r[2], r[16], r[11],
                r[18], r[6], r[5], r[4], r[10], r[9], r[19], r[12], r[13],
                r[14], r[15]);
   }

   if (total > shown) {
      mesa_logi("panvk: xfb trace #%u: %u more record(s) not listed",
                rec->serial, total - shown);
   }
}

void
panvk_per_arch(cmd_xfb_trace_flush)(struct panvk_cmd_buffer *cmdbuf)
{
   for (unsigned r = 0; r < cmdbuf->xfb_trace.count; r++)
      xfb_trace_print(cmdbuf, &cmdbuf->xfb_trace.recs[r]);

   cmdbuf->xfb_trace.count = 0;
}

/* 线框与点填充的调试记录。PANVK_DEBUG 含下列任一项时，给绑了多边形模式几何着色器
 * 的直接绘制建一份记录，记下顶点输出缓冲与索引缓冲的 CPU 地址，命令缓冲重置或
 * 销毁时读回（cmd_polygon_mode_trace_flush）：
 *
 * - polygon_mode_positions：再分一块位置记录缓冲，把地址与槽数填进几何参数
 *   （xfb_trace、xfb_trace_records，见 panvk_polygon_mode_gs.h 的"位置记录"）。
 *   这两个字段另一个用处是流输出的写记录（RK_GS_XFB_TRACE）：多边形模式几何着色器
 *   带流输出、写记录开关又打开时，这次不记位置，写一行原因。
 * - polygon_mode_draw：再分一块绘制转储缓冲，光栅化段那次 RUN_IDVS 之后由命令流
 *   写入（panvk_polygon_mode_draw.h）。
 * - polygon_mode_keep_last、polygon_mode_shift_last、polygon_mode_keep、
 *   polygon_mode_last_first、polygon_mode_far_edge、polygon_mode_indices：记下
 *   对照变体与索引缓冲的 GPU 地址，光栅化段那次绘制之前由命令流改写索引
 *   （panvk_polygon_mode_gs.h 的"对照变体"）。用上时写一行说明，不适用时写一行原因，绘制仍然。
 * - polygon_mode_readback：再分一块读回缓冲，光栅化段那次绘制完成之后由命令流
 *   把位置 FIFO 拷进去（panvk_polygon_mode_gs.h 的"读回位置 FIFO"）。
 *
 * 只记进程内前 16 次，每个命令缓冲最多 PANVK_POLYGON_MODE_TRACE_MAX_RECS 次；对照
 * 变体也只作用于这些绘制。不记的绘制保持 gs_params_set_sinks 填的槽数 0，光栅化段
 * 不写。开关都关着时编出的着色器不读这两个字段，这里也不分配。
 *
 * vs_out_cpu 与 indices_cpu 是顶点输出缓冲与索引缓冲的 CPU 地址，indices_gpu 是
 * 索引缓冲的 GPU 地址，没有分配时为 NULL 或 0。返回记录的下标加 1，不记时为 0。 */
static uint32_t
gs_params_set_polygon_mode_trace(struct panvk_gs_direct_params *params,
                                 struct panvk_cmd_buffer *cmdbuf,
                                 const struct panvk_gs_direct_draw *in,
                                 const struct poly_gs_info *gsi,
                                 const void *vs_out_cpu, const void *indices_cpu,
                                 uint64_t indices_gpu)
{
   static unsigned counter;

   const bool positions = PANVK_DEBUG(POLYGON_MODE_POSITIONS);
   const bool draw_dump = PANVK_DEBUG(POLYGON_MODE_DRAW);
   const bool readback = PANVK_DEBUG(POLYGON_MODE_READBACK);
   const enum panvk_polygon_mode_variant variant =
      panvk_polygon_mode_debug_variant();

   if (!positions && !draw_dump && !readback &&
       variant == PANVK_POLYGON_MODE_VARIANT_NONE)
      return 0;

   const struct panvk_shader *gs =
      cmdbuf->state.gfx.vk_meta ? NULL : cmdbuf->state.gfx.gs.shader;

   /* 记录与对照变体按内部多边形模式几何着色器的索引布局写，应用几何着色器的
    * 多边形模式变体（is_passthrough 为假）不记。 */
   if (gs == NULL || !gs->is_polygon_mode || !gs->is_passthrough ||
       cmdbuf->polygon_mode_trace.count >=
          ARRAY_SIZE(cmdbuf->polygon_mode_trace.recs))
      return 0;

   const unsigned n = p_atomic_inc_return(&counter);
   if (n > 16)
      return 0;

   struct panvk_polygon_mode_trace_rec rec = {
      .vs_out = vs_out_cpu,
      .indices = indices_cpu,
      .indices_gpu = indices_gpu,
      .serial = n,
      .topology = in->input_prim,
      .point_mode = gsi->mode == MESA_PRIM_POINTS,
      .output_prim = gsi->mode,
      .vertex_count = in->vertex_count,
      .instance_count = in->instance_count,
      .vs_out_slots = util_bitcount64(in->vertex_outputs),
      .input_primitives = params->input_primitives,
      .primitives_log2 = params->gp.primitives_log2,
      .max_indices = in->max_indices,
   };

   if (positions && gsi->xfb && panvk_gs_xfb_trace_enabled()) {
      mesa_logw("panvk: polygon mode positions #%u on command buffer %p "
                "skipped: the polygon mode geometry shader captures transform "
                "feedback and RK_GS_XFB_TRACE uses the same geometry parameter "
                "fields (xfb_trace, xfb_trace_records)",
                n, (void *)cmdbuf);
   } else if (positions) {
      const uint32_t bytes = PANVK_POLYGON_MODE_TRACE_SLOTS *
                             PANVK_POLYGON_MODE_TRACE_SLOT_WORDS *
                             sizeof(uint32_t);
      struct pan_ptr mem = panvk_cmd_alloc_dev_mem(cmdbuf, desc, bytes, 16);
      if (!mem.gpu) {
         mesa_logw("panvk: polygon mode positions #%u on command buffer %p "
                   "skipped: no command buffer memory for %u bytes",
                   n, (void *)cmdbuf, bytes);
         return 0;
      }

      memset(mem.cpu, 0, bytes);
      params->gp.xfb_trace = mem.gpu;
      params->gp.xfb_trace_records = PANVK_POLYGON_MODE_TRACE_SLOTS;
      rec.trace = mem.cpu;
   }

   if (draw_dump) {
      const uint32_t bytes = PANVK_POLYGON_MODE_DRAW_WORDS * sizeof(uint32_t);
      struct pan_ptr mem = panvk_cmd_alloc_dev_mem(cmdbuf, desc, bytes, 64);
      if (!mem.gpu) {
         mesa_logw("panvk: polygon mode draw #%u on command buffer %p "
                   "skipped: no command buffer memory for %u bytes",
                   n, (void *)cmdbuf, bytes);
      } else {
         memset(mem.cpu, 0, bytes);
         rec.draw_dump = mem.cpu;
         rec.draw_dump_gpu = mem.gpu;
      }
   }

   if (readback) {
      const uint32_t bytes =
         PANVK_POLYGON_MODE_FIFO_HEADER_WORDS * sizeof(uint32_t) +
         PANVK_CSF_GEOM_BUF_SIZE;
      struct pan_ptr mem = panvk_cmd_alloc_dev_mem(cmdbuf, desc, bytes, 64);
      if (!mem.gpu) {
         mesa_logw("panvk: polygon mode readback #%u on command buffer %p "
                   "skipped: no command buffer memory for %u bytes",
                   n, (void *)cmdbuf, bytes);
      } else {
         memset(mem.cpu, 0, bytes);
         rec.readback = mem.cpu;
         rec.readback_gpu = mem.gpu;
      }
   }

   if (variant != PANVK_POLYGON_MODE_VARIANT_NONE) {
      const uint32_t prims_per_instance =
         in->instance_count ? params->input_primitives / in->instance_count : 0;
      const char *keep_why = NULL;

      if (variant == PANVK_POLYGON_MODE_VARIANT_KEEP_SET)
         keep_why = panvk_polygon_mode_keep_parse(
            os_get_option(PANVK_POLYGON_MODE_KEEP_ENV), &rec.keep_mask);
      else if (variant == PANVK_POLYGON_MODE_VARIANT_INDICES)
         keep_why = panvk_polygon_mode_indices_parse(
            os_get_option(PANVK_POLYGON_MODE_INDICES_ENV), rec.override_indices,
            ARRAY_SIZE(rec.override_indices), &rec.override_count);

      rec.variant_reject = keep_why ? keep_why
                                    : panvk_polygon_mode_variant_reject(
                                         variant, rec.output_prim, rec.keep_mask,
                                         in->instance_count, prims_per_instance,
                                         in->max_indices,
                                         gsi->shape ==
                                               POLY_GS_SHAPE_DYNAMIC_INDEXED &&
                                            indices_gpu != 0);
      if (rec.variant_reject == NULL &&
          variant == PANVK_POLYGON_MODE_VARIANT_INDICES)
         rec.variant_reject = panvk_polygon_mode_indices_reject(
            rec.override_indices, rec.override_count, rec.output_prim,
            prims_per_instance, in->max_indices);

      if (rec.variant_reject == NULL &&
          panvk_polygon_mode_variant_copies(variant)) {
         const uint32_t bytes =
            prims_per_instance * in->max_indices * sizeof(uint32_t);
         struct pan_ptr mem = panvk_cmd_alloc_dev_mem(cmdbuf, desc, bytes, 16);

         if (!mem.gpu)
            rec.variant_reject = "no command buffer memory for the index copy";
         else
            rec.variant_tmp_gpu = mem.gpu;
      }

      rec.variant =
         rec.variant_reject ? PANVK_POLYGON_MODE_VARIANT_NONE : variant;

      if (rec.variant_reject) {
         mesa_logw("panvk: polygon mode variant %s not applied to draw #%u on "
                   "command buffer %p: %s (topology mesa_prim %u, %u "
                   "instance(s), %u primitive(s) per instance, %u index "
                   "slot(s) per primitive)",
                   panvk_polygon_mode_variant_name(variant), n,
                   (void *)cmdbuf, rec.variant_reject,
                   (unsigned)in->input_prim, in->instance_count,
                   prims_per_instance, in->max_indices);
      } else {
         if (rec.variant == PANVK_POLYGON_MODE_VARIANT_INDICES)
            panvk_polygon_mode_indices_describe(
               rec.variant_desc, sizeof(rec.variant_desc), rec.override_indices,
               rec.override_count, prims_per_instance * in->max_indices);
         else
            panvk_polygon_mode_variant_describe(
               rec.variant_desc, sizeof(rec.variant_desc), rec.variant,
               rec.keep_mask, prims_per_instance);
         mesa_logi("panvk: polygon mode variant applied to draw #%u on command "
                   "buffer %p: %s, output %s, %u index slot(s) per primitive",
                   n, (void *)cmdbuf, rec.variant_desc,
                   rec.output_prim == MESA_PRIM_LINES ? "line list"
                                                      : "line strip",
                   in->max_indices);
      }
   }

   if (rec.variant_desc[0] == '\0')
      panvk_polygon_mode_variant_describe(rec.variant_desc,
                                          sizeof(rec.variant_desc),
                                          rec.variant, 0, 0);

   cmdbuf->polygon_mode_trace.recs[cmdbuf->polygon_mode_trace.count++] = rec;
   return cmdbuf->polygon_mode_trace.count;
}

/* 一次绘制的位置记录写成几行，都以 "panvk: polygon mode positions #序号" 开头：
 * - 汇总一行：拓扑、模式与数量。
 * - 顶点着色器的输出：每个顶点一行，位置的 x、y、z、w 位形（实例 0 的前 16 个
 *   顶点）。
 * - 每个输入图元两行（前 16 个图元）：主几何段写进索引缓冲的索引；光栅化段为
 *   这个图元的各个顶点号交给硬件的位置（panvk_polygon_mode_positions_format）。
 *   位置一行只在打开 polygon_mode_positions 时写。
 *
 * 读法：光栅化段的位置应与对应顶点的顶点着色器输出逐位相同（没开深度偏移时）。
 * 被剔除的图元索引全是 ffffffff，位置写 "not shaded"。索引是读回时缓冲里的值，
 * 打开对照变体时就是变体改写之后、硬件读到的索引。 */
static void
polygon_mode_trace_print(const struct panvk_cmd_buffer *cmdbuf,
                         const struct panvk_polygon_mode_trace_rec *rec)
{
   char line[512];

   mesa_logi("panvk: polygon mode positions #%u: command buffer %p, input "
             "topology mesa_prim %u, polygonMode %s, %u vertex(es), %u "
             "instance(s), %u input primitive(s), primitives_log2 %u, %u rast "
             "index slot(s) per primitive",
             rec->serial, (const void *)cmdbuf, (unsigned)rec->topology,
             rec->point_mode ? "POINT" : "LINE", rec->vertex_count,
             rec->instance_count, rec->input_primitives, rec->primitives_log2,
             rec->max_indices);

   if (rec->vs_out != NULL && rec->vs_out_slots != 0) {
      for (uint32_t v = 0; v < MIN2(rec->vertex_count, 16u); v++) {
         const uint32_t *p = rec->vs_out + (size_t)v * rec->vs_out_slots * 4;

         mesa_logi("panvk: polygon mode positions #%u: vertex shader output "
                   "v%u xyzw: %08x %08x %08x %08x",
                   rec->serial, v, p[0], p[1], p[2], p[3]);
      }
   }

   const uint32_t prims_per_instance =
      rec->instance_count ? rec->input_primitives / rec->instance_count : 0;
   const unsigned stride = panvk_polygon_mode_gs_vertex_stride(rec->output_prim);
   const uint32_t prims =
      MIN2(prims_per_instance, PANVK_POLYGON_MODE_TRACE_SLOTS / stride);

   for (uint32_t p = 0; p < prims; p++) {
      if (rec->indices != NULL && rec->max_indices != 0) {
         int len = snprintf(line, sizeof(line),
                            "panvk: polygon mode positions #%u: primitive %u, "
                            "rast indices:",
                            rec->serial, p);

         for (uint32_t i = 0;
              i < rec->max_indices && len > 0 && (size_t)len < sizeof(line);
              i++) {
            len += snprintf(line + len, sizeof(line) - len, " %08x",
                            rec->indices[(size_t)p * rec->max_indices + i]);
         }

         mesa_logi("%s", line);
      }

      if (rec->trace == NULL)
         continue;

      panvk_polygon_mode_positions_format(
         line, sizeof(line), rec->serial, rec->topology, p,
         rec->trace + (size_t)p * stride * PANVK_POLYGON_MODE_TRACE_SLOT_WORDS,
         panvk_polygon_mode_gs_vertices_out(rec->output_prim));
      mesa_logi("%s", line);
   }

   if (prims_per_instance > prims) {
      mesa_logi("panvk: polygon mode positions #%u: %u more primitive(s) per "
                "instance not listed",
                rec->serial, prims_per_instance - prims);
   }
}

/* 位置 FIFO 的一组查找结果写成一行：顶点、要找的值、找到的个数与前几处的字号，
 * 每处带其后 4 个字。 */
static void
polygon_mode_readback_hits(const struct panvk_polygon_mode_trace_rec *rec,
                           const uint32_t *fifo, unsigned fifo_words,
                           uint32_t v, const char *what, float x, float y,
                           bool exact)
{
   unsigned hits[PANVK_POLYGON_MODE_FIFO_MAX_HITS];
   const unsigned found = panvk_polygon_mode_fifo_find(
      fifo, fifo_words, x, y, PANVK_POLYGON_MODE_FIFO_TOLERANCE, exact, hits,
      ARRAY_SIZE(hits));
   char line[1024];
   int len = snprintf(line, sizeof(line),
                      "panvk: polygon mode readback #%u: v%u %s %08x %08x "
                      "(%.4f %.4f): %u hit(s)",
                      rec->serial, v, what, fui(x), fui(y), x, y, found);

   for (unsigned h = 0; h < MIN2(found, ARRAY_SIZE(hits)); h++) {
      const unsigned i = hits[h];

      if (len <= 0 || (size_t)len >= sizeof(line))
         break;
      len += snprintf(line + len, sizeof(line) - len, "; word %u:", i);
      for (unsigned k = 0; k < 4 && i + k < fifo_words; k++) {
         if (len <= 0 || (size_t)len >= sizeof(line))
            break;
         len += snprintf(line + len, sizeof(line) - len, " %08x",
                         fifo[i + k]);
      }
      if (!exact && len > 0 && (size_t)len < sizeof(line)) {
         len += snprintf(line + len, sizeof(line) - len, " (dx %+.4f dy %+.4f)",
                         uif(fifo[i]) - x, uif(fifo[i + 1]) - y);
      }
   }

   mesa_logi("%s", line);
}

/* PANVK_DEBUG=polygon_mode_readback：命令流在绘制完成后拷下的位置 FIFO 写成几行，
 * 都以 "panvk: polygon mode readback #序号" 开头：
 * - 头部：几何缓冲字段与 heap 描述符的原值、非零字的个数与范围。
 * - 每个顶点着色器输出的顶点两行（实例 0 的前 16 个顶点）：按窗口坐标近似查找、
 *   按裁剪坐标位形精确查找的结果（polygon_mode_readback_hits）。
 * - 非零的原始字，每行 8 个，最多 PANVK_POLYGON_MODE_READBACK_ROWS 行。
 *
 * 窗口坐标按驱动的视口 sysval 算：x / w × 缩放 + 偏移。读法见 testing.md 的
 * "读回位置 FIFO"。 */
#define PANVK_POLYGON_MODE_READBACK_ROWS 64u

static void
polygon_mode_readback_print(const struct panvk_polygon_mode_trace_rec *rec)
{
   const uint32_t *hdr = rec->readback;
   const uint32_t *fifo = rec->readback + PANVK_POLYGON_MODE_FIFO_HEADER_WORDS;
   const unsigned fifo_words = PANVK_CSF_GEOM_BUF_SIZE / sizeof(uint32_t);
   const uint32_t *heap = hdr + PANVK_POLYGON_MODE_FIFO_HEAP_DESC_WORD;
   unsigned nonzero = 0, first = fifo_words, last = 0;

   for (unsigned i = 0; i < fifo_words; i++) {
      if (fifo[i] == 0)
         continue;
      nonzero++;
      first = MIN2(first, i);
      last = i;
   }

   mesa_logi("panvk: polygon mode readback #%u: geometry buffer field "
             "%08x%08x, heap descriptor @0x%08x%08x: %08x %08x %08x %08x "
             "%08x %08x %08x %08x; %u of %u word(s) non-zero",
             rec->serial, hdr[1], hdr[0], hdr[3], hdr[2], heap[0], heap[1],
             heap[2], heap[3], heap[4], heap[5], heap[6], heap[7], nonzero,
             fifo_words);

   if (nonzero == 0) {
      mesa_logi("panvk: polygon mode readback #%u: the copy is all zero (the "
                "command stream did not reach the copy, or the hardware did "
                "not write the geometry buffer)",
                rec->serial);
      return;
   }

   mesa_logi("panvk: polygon mode readback #%u: non-zero words %u..%u, "
             "viewport scale %.4f %.4f offset %.4f %.4f",
             rec->serial, first, last, rec->viewport_scale[0],
             rec->viewport_scale[1], rec->viewport_offset[0],
             rec->viewport_offset[1]);

   if (rec->vs_out != NULL && rec->vs_out_slots != 0) {
      for (uint32_t v = 0; v < MIN2(rec->vertex_count, 16u); v++) {
         const uint32_t *p = rec->vs_out + (size_t)v * rec->vs_out_slots * 4;
         const float w = uif(p[3]);

         if (w != 0.0f) {
            const float wx = uif(p[0]) / w * rec->viewport_scale[0] +
                             rec->viewport_offset[0];
            const float wy = uif(p[1]) / w * rec->viewport_scale[1] +
                             rec->viewport_offset[1];

            polygon_mode_readback_hits(rec, fifo, fifo_words, v, "window xy",
                                       wx, wy, false);
         }
         polygon_mode_readback_hits(rec, fifo, fifo_words, v, "clip xy bits",
                                    uif(p[0]), uif(p[1]), true);
      }
   }

   unsigned rows = 0;
   for (unsigned base = 0; base < fifo_words; base += 8) {
      bool any = false;

      for (unsigned k = 0; k < 8; k++)
         any |= fifo[base + k] != 0;
      if (!any)
         continue;

      if (rows == PANVK_POLYGON_MODE_READBACK_ROWS) {
         mesa_logi("panvk: polygon mode readback #%u: more non-zero rows not "
                   "listed",
                   rec->serial);
         break;
      }

      mesa_logi("panvk: polygon mode readback #%u: word %u: %08x %08x %08x "
                "%08x %08x %08x %08x %08x",
                rec->serial, base, fifo[base], fifo[base + 1], fifo[base + 2],
                fifo[base + 3], fifo[base + 4], fifo[base + 5], fifo[base + 6],
                fifo[base + 7]);
      rows++;
   }
}

static void
polygon_mode_draw_emit(UNUSED void *ctx, const char *line)
{
   mesa_logi("%s", line);
}

void
panvk_per_arch(cmd_polygon_mode_trace_flush)(struct panvk_cmd_buffer *cmdbuf)
{
   for (unsigned r = 0; r < cmdbuf->polygon_mode_trace.count; r++) {
      const struct panvk_polygon_mode_trace_rec *rec =
         &cmdbuf->polygon_mode_trace.recs[r];

      polygon_mode_trace_print(cmdbuf, rec);

      if (rec->readback != NULL)
         polygon_mode_readback_print(rec);

      if (rec->draw_dump != NULL) {
         const struct panvk_polygon_mode_draw_dump dump = {
            .serial = rec->serial,
            .words = rec->draw_dump,
            .flags_override = rec->flags_override,
            .viewport_scale = {rec->viewport_scale[0], rec->viewport_scale[1],
                               rec->viewport_scale[2]},
            .viewport_offset = {rec->viewport_offset[0],
                                rec->viewport_offset[1],
                                rec->viewport_offset[2]},
            .variant = rec->variant_desc,
         };

         panvk_per_arch(polygon_mode_draw_format)(&dump, polygon_mode_draw_emit,
                                                  NULL);
      }
   }

   cmdbuf->polygon_mode_trace.count = 0;
}

/* rk3588gpu-win：变换反馈活动时，把绑定的流输出缓冲与偏移槽填进几何参数。照
 * hk 的 hk_upload_geometry_params：四个缓冲都填，不看这次着色器写哪几路——poly
 * 只按着色器编译期定下的 buffers_written 遍历，多填的项不读。
 *
 * 槽地址填的是命令缓冲里的四个 u32；pre-GS 每次绘制读它算基址、再往里加这次绘制
 * 写掉的字节数，Begin 与 End 负责把它与应用的计数缓冲对齐。
 *
 * 没绑的缓冲（地址 0，或绑定时范围是 0）按"写丢弃"处理：基址填只读汇点，大小 0，
 * 槽仍指向真槽——pre-GS 往里加 0，不影响别的流。
 */
static void
gs_params_set_xfb(struct panvk_gs_direct_params *params,
                  const struct panvk_cmd_buffer *cmdbuf)
{
   const struct panvk_cmd_graphics_state *gfx = &cmdbuf->state.gfx;

   if (!gfx->xfb.active)
      return;

   for (unsigned i = 0; i < POLY_MAX_SO_BUFFERS; i++) {
      const bool bound = gfx->xfb.bufs[i].addr != 0 && gfx->xfb.bufs[i].size;

      params->gp.xfb_base_original[i] =
         bound ? gfx->xfb.bufs[i].addr : PAN_SHADER_OOB_ADDRESS;
      params->gp.xfb_size[i] = bound ? gfx->xfb.bufs[i].size : 0;
      params->gp.xfb_offs_ptrs[i] = gfx->xfb.offsets + i * sizeof(uint32_t);
   }
}

/* rk3588gpu-win：流输出查询的两个计数器。Begin 把报告地址记在流号下，这里把
 * poly 的两个计数器指过去：写入的图元数指报告 0，需要的图元数指报告 1（照 hk 的
 * hk_upload_geometry_params）。没开查询的流保持 gs_params_set_sinks 填的汇点。
 *
 * 查询可以在变换反馈没活动时开：pre-GS 只在 buffers_written 非 0 时累加"写入的
 * 图元数"，"需要的图元数"仍然累加。所以这一项不能跟 gs_params_set_xfb 一起在
 * xfb.active 为假时提前返回。
 */
static_assert(PANVK_PRIMS_GENERATED_STREAMS == POLY_MAX_VERTEX_STREAMS,
              "图元生成查询的流数与 poly 的流数相同");

/* 图元生成查询这次绘制的计数来源，判据见 panvk_cmd_gs_params.h 的
 * panvk_prims_generated_source。绑着的几何着色器是驱动内部的（直通、多边形模式）
 * 时按没有几何着色器算；元操作的内部管线没有细分与几何阶段。 */
enum panvk_prims_generated_source
panvk_per_arch(cmd_prims_generated_source)(
   const struct panvk_cmd_buffer *cmdbuf)
{
   const struct panvk_cmd_graphics_state *gfx = &cmdbuf->state.gfx;
   const struct panvk_shader *gs = gfx->vk_meta ? NULL : gfx->gs.shader;
   const struct panvk_shader *tes = gfx->vk_meta ? NULL : gfx->tes.shader;

   return panvk_prims_generated_source(
      panvk_prims_generated_active_streams(&gfx->prims_generated_query),
      tes != NULL, gs != NULL && !gs->is_passthrough);
}

/* 一个流的"生成的图元数"计数器怎么接，见 panvk_gs_prims_counter_plan。slots 是
 * gs_alloc_prims_slots 分的计数槽，没分时为 0。 */
static struct panvk_gs_prims_counter_plan
gs_prims_counter_plan(const struct panvk_cmd_buffer *cmdbuf, unsigned stream,
                      uint64_t slots)
{
   const struct panvk_cmd_graphics_state *gfx = &cmdbuf->state.gfx;
   const struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   const uint64_t xfb_report = gfx->xfb.query[stream];
   const bool from_counter =
      panvk_per_arch(cmd_prims_generated_source)(cmdbuf) ==
      PANVK_PRIMS_GENERATED_GS_COUNTER;

   return panvk_gs_prims_counter_plan(
      dev->poly_sink->addr.dev,
      xfb_report
         ? xfb_report + PANVK_XFB_QUERY_NEEDED_REPORT * sizeof(uint64_t)
         : 0,
      from_counter ? gfx->prims_generated_query.report[stream] : 0,
      slots + stream * PANVK_GS_PRIMS_SLOT_SIZE);
}

/* 直接绘制的转交区（poly_geometry_params::atomic_results_heap）：几何着色器有结果
 * 被用到的原子、或结果取决于通道组成的子组运算时，主 GS 把这些结果写进这里，rast
 * 段读回，见 src/poly/nir/poly_nir_lower_gs.c 的 forward_results_main 与
 * forward_results_rast。在命令缓冲内存里分一块，开头 16 字节是 bottom 为 0 的
 * poly_heap，之后是 size 字节的转交区。区内不用清零：rast 只读主 GS 这次写过的
 * 位置。没有要转交的结果（poly_gs_info::atomic_result_words 为 0）时不分配，字段留 0
 * （poly 不读它）。分配失败时返回 false，调用方丢弃这次绘制，与其余几块相同。 */
static bool
gs_alloc_atomic_results(struct panvk_cmd_buffer *cmdbuf,
                        const struct poly_gs_info *gsi, uint32_t size,
                        struct poly_geometry_params *gp)
{
   if (!gsi->atomic_result_words)
      return true;

   struct pan_ptr mem = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, sizeof(struct poly_heap) + (uint64_t)size, 16);
   if (!mem.gpu)
      return false;

   struct poly_heap *heap = mem.cpu;

   heap->base = mem.gpu + sizeof(struct poly_heap);
   heap->bottom = 0;
   heap->size = size;
   gp->atomic_results_heap = mem.gpu;

   return true;
}

/* 数量在 GPU 上的绘制（间接、图元重启、细分接几何着色器）：转交区紧接在堆里
 * setup 内核的分配之后，主 GS 与 rast 按堆的 base、bottom、size 现算地址，不推进
 * bottom。这次绘制之后没有别的分配；下一次从堆分块的绘制先等这次的 rast 执行完
 * 再清 bottom（见 cmd_gs_launch_chain），转交区不会被提前改写。堆剩余空间放不下
 * 时 poly 不转交，rast 读到 0。地址是本命令缓冲的堆描述符单元（单元的 base 由
 * 清零命令流从子队列上下文补写成执行队列堆的起点，内核读单元），
 * 调用方在它之前已确认单元分到了。 */
static void
gs_set_atomic_results_heap(struct panvk_cmd_buffer *cmdbuf,
                           const struct poly_gs_info *gsi,
                           struct poly_geometry_params *gp)
{
   if (gsi->atomic_result_words)
      gp->atomic_results_heap = cmdbuf->state.poly_heap_cell;
}

/* 同一个流上流输出查询与图元生成查询都开着、且图元生成查询从 poly 的计数器取数
 * 时，分四个流的计数槽。每个槽两个字：pre-GS 累加的图元数与常数 1，形状与绘制
 * 命令的头两个字（数量、实例数）相同，派发链之后由计数内核按点图元读它。用不到
 * 槽时 *slots 为 0。分配失败时返回 false，调用方丢弃这次绘制。 */
static bool
gs_alloc_prims_slots(struct panvk_cmd_buffer *cmdbuf, uint64_t *slots)
{
   bool needed = false;

   *slots = 0;

   for (unsigned i = 0; i < POLY_MAX_VERTEX_STREAMS; i++)
      needed |= gs_prims_counter_plan(cmdbuf, i, 0).fanout_count != 0;

   if (!needed)
      return true;

   struct pan_ptr mem = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, POLY_MAX_VERTEX_STREAMS * PANVK_GS_PRIMS_SLOT_SIZE, 4);
   if (!mem.gpu)
      return false;

   uint32_t *words = mem.cpu;

   for (unsigned i = 0; i < POLY_MAX_VERTEX_STREAMS; i++) {
      words[i * 2 + 0] = 0;
      words[i * 2 + 1] = 1;
   }

   *slots = mem.gpu;
   return true;
}

static void
gs_params_set_xfb_queries(struct panvk_gs_direct_params *params,
                          const struct panvk_cmd_buffer *cmdbuf, uint64_t slots)
{
   for (unsigned i = 0; i < POLY_MAX_VERTEX_STREAMS; i++) {
      const uint64_t report = cmdbuf->state.gfx.xfb.query[i];

      if (report) {
         params->gp.xfb_prims_generated_counter[i] =
            report + PANVK_XFB_QUERY_WRITTEN_REPORT * sizeof(uint64_t);
      }

      params->gp.prims_generated_counter[i] =
         gs_prims_counter_plan(cmdbuf, i, slots).counter;
   }
}

/* 把一条"数量、实例数"形状的记录按 prim 换算成图元数，加到一份查询报告的低 32
 * 位上。v10 的命令流只有立即数加法，两个内存里的数相加要用内核。内核发在顶点/
 * 分块命令流上，派发前自己等这条流上之前的计算写完（record 是刚由计算写的）。 */
static void
prims_report_add_record(struct panvk_cmd_buffer *cmdbuf, uint64_t report,
                        uint64_t record, enum mesa_prim prim)
{
   struct panvk_precomp_ctx precomp = panvk_per_arch(precomp_vt)(cmdbuf);
   const struct panlib_update_prims_generated_query_indirect_args args = {
      .prims_generated = report,
      .draw_count_buffer = 0,
      .max_draw_count = 1,
      .cmd_stride = 0,
      .cmd = record,
      .view_count = 1,
   };

   panlib_update_prims_generated_query_indirect_struct(
      &precomp, panlib_1d(1), PANLIB_BARRIER_NONE, args,
      poly_compact_prim(prim));
}

/* 有细分、没有应用的几何着色器时的图元生成查询：细分前缀和写的输出绘制参数头两
 * 个字是索引数与实例数，按细分器的输出图元（点、线或三角形列表）换算。细分链的
 * 两个入口在各段发完之后调用。 */
static void
tess_prims_generated_query(struct panvk_cmd_buffer *cmdbuf,
                           const struct panvk_shader *tcs,
                           const struct panvk_shader *tes, uint64_t out_draws)
{
   if (panvk_per_arch(cmd_prims_generated_source)(cmdbuf) !=
       PANVK_PRIMS_GENERATED_TESS_OUT_DRAWS)
      return;

   prims_report_add_record(cmdbuf,
                           cmdbuf->state.gfx.prims_generated_query.report[0],
                           out_draws,
                           panvk_per_arch(cmd_tess_output_prim)(tcs, tes));
}

/* 计数槽的收尾：pre-GS 把这次绘制各个流生成的图元数加进了槽，这里按槽把它加到
 * 流输出查询与图元生成查询两份报告上，再把槽清零。清零用命令流写，写之前等内核
 * 读完。 */
static void
gs_prims_slots_fanout(struct panvk_cmd_buffer *cmdbuf, uint64_t slots)
{
   if (!slots)
      return;

   bool used = false;

   for (unsigned i = 0; i < POLY_MAX_VERTEX_STREAMS; i++) {
      const struct panvk_gs_prims_counter_plan plan =
         gs_prims_counter_plan(cmdbuf, i, slots);

      for (unsigned j = 0; j < plan.fanout_count; j++) {
         prims_report_add_record(cmdbuf, plan.fanout[j], plan.counter,
                                 MESA_PRIM_POINTS);
         used = true;
      }
   }

   if (!used)
      return;

   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf,
                                          PANVK_SUBQUEUE_VERTEX_TILER);
   struct cs_builder *b = get_vt_builder(cmdbuf);
   struct cs_index addr = cs_scratch_reg64(b, 0);
   struct cs_index zero = cs_scratch_reg32(b, 2);

   panvk_per_arch(cmd_gs_compute_barrier)(cmdbuf);

   cs_move32_to(b, zero, 0);
   for (unsigned i = 0; i < POLY_MAX_VERTEX_STREAMS; i++) {
      cs_move64_to(b, addr, slots + i * PANVK_GS_PRIMS_SLOT_SIZE);
      cs_store32(b, zero, addr, 0);
   }
   cs_flush_stores(b);
}

/* 有细分时硬件绘制的是细分器给出的图元，与应用的输入拓扑（补丁列表）无关：
 * 点模式画点，等值线域画线，其余画三角形。外壳与域着色器各存一份静态信息，
 * 合并后按域与点模式判。取值照 Asahi 的 hk_gs_in_prim
 * （src/asahi/vulkan/hk_cmd_draw.c:1097-1109）。
 *
 * 细分链的 rast 与细分接几何着色器时的几何链输入图元都取这一处，绘制入口不再
 * 另写一份判据。 */
enum mesa_prim
panvk_per_arch(cmd_tess_output_prim)(const struct panvk_shader *tcs,
                                     const struct panvk_shader *tes)
{
   const struct panvk_tess_info info = panvk_tess_info_merge(
      tcs ? tcs->tess_info : (struct panvk_tess_info){0}, tes->tess_info);

   if (info.points)
      return MESA_PRIM_POINTS;

   if (info.mode == TESS_PRIMITIVE_ISOLINES)
      return MESA_PRIM_LINES;

   return MESA_PRIM_TRIANGLES;
}

/* 细分接几何着色器时几何链的输入图元。应用绑的拓扑是补丁列表，但几何链吃的是
 * 细分器生成的图元。元操作的内部管线没有细分阶段，外壳着色器按没有处理。 */
static enum mesa_prim
tess_gs_input_prim(const struct panvk_cmd_buffer *cmdbuf,
                   const struct panvk_shader *tes)
{
   return panvk_per_arch(cmd_tess_output_prim)(
      cmdbuf->state.gfx.vk_meta ? NULL : cmdbuf->state.gfx.tcs.shader, tes);
}

/* 这次绘制是否走"细分接几何链"：绑了域着色器，且不是元操作的绘制。直接绘制与
 * 间接绘制都走这条：间接细分链的输出绘制参数由几何链的 setup 内核读，接法与
 * 直接绘制相同。
 */
static const struct panvk_shader *
tess_gs_shader(const struct panvk_cmd_buffer *cmdbuf)
{
   if (cmdbuf->state.gfx.vk_meta)
      return NULL;

   return cmdbuf->state.gfx.tes.shader;
}

bool
panvk_per_arch(cmd_gs_upload_direct_params)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_draw_info *draw,
   const struct panvk_shader *sw_vs, const struct poly_gs_info *gsi,
   enum mesa_prim input_prim, uint64_t flat_outputs,
   struct panvk_gs_draw_addrs *out)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);

   /* 细分接几何着色器：GS 的输入是细分器生成的域点索引，数量在 GPU 上，走与
    * 间接绘制相同的 setup 内核路径。两个参数缓冲、细分参数与共享的
    * poly_vertex_params 在 cmd_gs_prepare_gpu_params 里一起备好。 */
   if (tess_gs_shader(cmdbuf) != NULL)
      return panvk_per_arch(cmd_gs_prepare_gpu_params)(
         cmdbuf, draw, sw_vs, gsi, input_prim, flat_outputs, false, out);

   const uint32_t index_size_B = draw->index.size;
   const uint32_t first_index = draw->index.offset;
   const uint32_t bound_el =
      index_size_B ? cmdbuf->state.gfx.ib.size / index_size_B : 0;
   const uint32_t index_range_el =
      index_size_B && first_index < bound_el ? bound_el - first_index : 0;

   /* hk 的 hk_index_buffer：索引地址已经加上 firstIndex；超出绑定范围时改指
    * 只读汇点，不读地址 0。 */
   const uint64_t index_buffer =
      index_range_el
         ? cmdbuf->state.gfx.ib.dev_addr + (uint64_t)first_index * index_size_B
         : 0;

   const uint64_t vertex_outputs =
      sw_vs ? sw_vs->variants[PANVK_VS_VARIANT_SW].info.outputs_written : 0;

   struct panvk_gs_direct_draw in = {
      .input_prim = input_prim,
      .shape = gsi->shape,
      /* 未细分的补丁：控制点数取动态状态（D3D12 按拓扑设）。 */
      .patch_vertices =
         cmdbuf->vk.dynamic_graphics_state.ts.patch_control_points,
      .gs_patch_vertices = gsi->patch_vertices,
      .max_indices = gsi->max_indices,
      .index_value_stride = gsi->index_value_stride,
      .count_words = gsi->count_words,
      .prefix_sum = gsi->prefix_sum,
      .vertex_count = draw->vertex.count,
      .instance_count = draw->instance.count,
      .index_size_B = index_size_B,
      .index_range_el = index_range_el,
      .index_buffer = index_buffer,
      .flat_outputs = flat_outputs,
      .vertex_outputs = vertex_outputs,
      .atomic_result_words = gsi->atomic_result_words,
   };
   struct panvk_gs_direct_params params;

   if (!panvk_gs_fill_direct_params(&params, &in)) {
      direct_params_skip(cmdbuf, params.status, params.fail_value, draw);
      return false;
   }

   struct pan_ptr vertex_params = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, sizeof(params.vp), 8);
   struct pan_ptr geometry_params = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, sizeof(params.gp), 8);
   if (!vertex_params.gpu || !geometry_params.gpu)
      return false;

   uint64_t count_buffer = 0;
   if (params.count_buffer_size) {
      struct pan_ptr mem = panvk_cmd_alloc_dev_mem(
         cmdbuf, desc, params.count_buffer_size, 4);
      if (!mem.gpu)
         return false;

      /* 没有前缀和时 count 段用原子加，全部写同一个计数；分出来的 16 字节
       * 要在 CPU 清零。有前缀和时 count 段写满每个输入图元，不用清。 */
      if (!gsi->prefix_sum)
         memset(mem.cpu, 0, params.count_buffer_size);

      count_buffer = mem.gpu;
   }

   uint64_t output_index_buffer = 0;
   const void *output_index_cpu = NULL;
   if (params.output_index_buffer_size) {
      struct pan_ptr mem = panvk_cmd_alloc_dev_mem(
         cmdbuf, desc, params.output_index_buffer_size, 4);
      if (!mem.gpu)
         return false;

      output_index_buffer = mem.gpu;
      output_index_cpu = mem.cpu;
   }

   uint64_t static_index_buffer = 0;
   if (params.static_index_buffer_size) {
      struct pan_ptr mem = panvk_cmd_alloc_dev_mem(
         cmdbuf, desc, params.static_index_buffer_size, 4);
      if (!mem.gpu)
         return false;

      /* 静态索引是 U8，只拷 max_indices 个。多分的空间留 0。 */
      memset(mem.cpu, 0, params.static_index_buffer_size);
      memcpy(mem.cpu, gsi->topology,
             MIN2(gsi->max_indices, sizeof(gsi->topology)));
      static_index_buffer = mem.gpu;
   }

   uint64_t vertex_output_buffer = 0;
   const void *vertex_output_cpu = NULL;
   if (params.vertex_output_buffer_size) {
      struct pan_ptr mem = panvk_cmd_alloc_dev_mem(
         cmdbuf, desc, params.vertex_output_buffer_size, 16);
      if (!mem.gpu)
         return false;

      vertex_output_buffer = mem.gpu;
      vertex_output_cpu = mem.cpu;
   }

   if (!gs_alloc_atomic_results(cmdbuf, gsi, params.atomic_results_size,
                                &params.gp))
      return false;

   /* 可写汇点：统计与流输出的计数都写这里，谁也不读。只读的地址用
    * PAN_SHADER_OOB_ADDRESS。 */
   const uint64_t sink = dev->poly_sink->addr.dev;

   params.vp.output_buffer =
      params.vertex_output_buffer_size ? vertex_output_buffer : sink;

   uint64_t prims_slots;
   if (!gs_alloc_prims_slots(cmdbuf, &prims_slots))
      return false;

   params.gp.count_buffer = count_buffer;
   params.gp.output_index_buffer = output_index_buffer;
   gs_params_set_sinks(&params, sink);
   gs_params_set_xfb(&params, cmdbuf);
   gs_params_set_xfb_queries(&params, cmdbuf, prims_slots);
   gs_params_set_xfb_trace(&params, cmdbuf, gsi, geometry_params.cpu,
                           params.input_primitives, false);
   const uint32_t polygon_mode_rec = gs_params_set_polygon_mode_trace(
      &params, cmdbuf, &in, gsi, vertex_output_cpu, output_index_cpu,
      output_index_buffer);

   memcpy(vertex_params.cpu, &params.vp, sizeof(params.vp));
   memcpy(geometry_params.cpu, &params.gp, sizeof(params.gp));

   *out = (struct panvk_gs_draw_addrs){
      .vertex_params = vertex_params.gpu,
      .geometry_params = geometry_params.gpu,
      .count_buffer = count_buffer,
      .output_index_buffer = output_index_buffer,
      .raster_index_buffer =
         gsi->shape == POLY_GS_SHAPE_DYNAMIC_INDEXED
            ? output_index_buffer
            : (gsi->shape == POLY_GS_SHAPE_STATIC_INDEXED
                  ? static_index_buffer
                  : 0),
      .rast_index_count = params.gp.draw.index_count,
      .rast_instance_count = params.gp.draw.instance_count,
      .input_primitives = params.input_primitives,
      .prims_slots = prims_slots,
      .polygon_mode_rec = polygon_mode_rec,
      .dynamic = false,
   };

   return true;
}

/* 细分的参数超过 32 位或补丁数为 0 时丢弃这次绘制。每种原因前 4 次记，之后每
 * 1024 次记一次，写法照本文件的 direct_params_skip。日志写对象（命令缓冲）、
 * 字段（哪一项出问题）、取值与绘制计数。
 */
static void
tess_direct_skip(struct panvk_cmd_buffer *cmdbuf,
                 enum panvk_tess_direct_status status, uint64_t value,
                 const struct panvk_draw_info *draw)
{
   static unsigned counter[PANVK_TESS_DIRECT_STATUS_COUNT];
   unsigned n = p_atomic_inc_return(&counter[status]);

   if (n > 4 && (n % 1024) != 0)
      return;

   mesa_logw("panvk: tessellation draw on command buffer %p skipped: %s "
             "(vertices %u, instances %u, value %" PRIu64
             "; #%u of this kind)",
             (void *)cmdbuf, panvk_tess_direct_status_str(status),
             draw->vertex.count, draw->instance.count, value, n);
}

/* poly heap 无法创建时丢弃这次绘制，限次写日志。 */
static void
tess_heap_skip(struct panvk_cmd_buffer *cmdbuf, const struct panvk_draw_info *draw,
               VkResult result)
{
   static unsigned counter;
   unsigned n = p_atomic_inc_return(&counter);

   if (n > 4 && (n % 1024) != 0)
      return;

   mesa_logw("panvk: tessellation draw on command buffer %p skipped: no "
             "command buffer memory for the poly heap descriptor (poly heap "
             "%u bytes per queue, result %" PRIi32
             "; vertices %u, instances %u; #%u of this kind)",
             (void *)cmdbuf, (unsigned)PANVK_POLY_HEAP_SIZE,
             (int32_t)result, draw->vertex.count, draw->instance.count, n);
}

/* 命令缓冲内存分不出来时丢弃这次绘制，限次写日志。日志写对象（命令缓冲）、
 * 哪一块与请求的字节数。
 */
enum tess_alloc_block {
   PANVK_TESS_ALLOC_BUFFERS,
   PANVK_TESS_ALLOC_PARAMS,
   PANVK_TESS_ALLOC_VS_OUTPUT,
   PANVK_TESS_ALLOC_BLOCK_COUNT,
};

static void
tess_alloc_skip(struct panvk_cmd_buffer *cmdbuf, enum tess_alloc_block block,
                uint32_t size)
{
   static const char *const names[PANVK_TESS_ALLOC_BLOCK_COUNT] = {
      [PANVK_TESS_ALLOC_BUFFERS] = "tessellation buffers",
      [PANVK_TESS_ALLOC_PARAMS] = "poly_tess_params",
      [PANVK_TESS_ALLOC_VS_OUTPUT] = "software vertex output buffer",
   };
   static unsigned counter[PANVK_TESS_ALLOC_BLOCK_COUNT];
   unsigned n = p_atomic_inc_return(&counter[block]);

   if (n > 4 && (n % 1024) != 0)
      return;

   mesa_logw("panvk: tessellation draw on command buffer %p skipped: command "
             "buffer memory allocation failed (block %s, %u bytes; #%u of "
             "this kind)",
             (void *)cmdbuf, names[block], size, n);
}

/* 软件顶点着色器的资源表或推常量准备不出来时丢弃这次绘制，限次写日志。日志
 * 写对象（命令缓冲）、哪一块与返回码。
 */
enum tess_prepare_block {
   PANVK_TESS_PREPARE_RES_TABLE,
   PANVK_TESS_PREPARE_PUSH_UNIFORMS,
   PANVK_TESS_PREPARE_BLOCK_COUNT,
};

static void
tess_prepare_skip(struct panvk_cmd_buffer *cmdbuf,
                  enum tess_prepare_block block, VkResult result)
{
   static const char *const names[PANVK_TESS_PREPARE_BLOCK_COUNT] = {
      [PANVK_TESS_PREPARE_RES_TABLE] = "software vertex resource table",
      [PANVK_TESS_PREPARE_PUSH_UNIFORMS] = "software vertex push uniforms",
   };
   static unsigned counter[PANVK_TESS_PREPARE_BLOCK_COUNT];
   unsigned n = p_atomic_inc_return(&counter[block]);

   if (n > 4 && (n % 1024) != 0)
      return;

   mesa_logw("panvk: tessellation draw on command buffer %p skipped: "
             "shader state preparation failed (block %s, result %" PRIi32
             "; #%u of this kind)",
             (void *)cmdbuf, names[block], (int32_t)result, n);
}

/* rk3588gpu-win：RK_VK_TESS_DIAG=1 时，每笔细分直接绘制写一行参数缓冲、四块命令
 * 缓冲内存与 poly heap 的地址和大小，以及这次要发的细分器内核的栈大小，供与
 * 内核驱动日志里的页错误地址对照。前 16 次与之后每 1024 次写一行。 */
static void
tess_diag_direct(const struct panvk_cmd_buffer *cmdbuf,
                 const struct panvk_draw_info *draw,
                 const struct panvk_tess_direct_params *params,
                 const struct panvk_tess_draw_addrs *addrs,
                 enum tess_primitive_mode mode)
{
   static unsigned counter;
   unsigned n = p_atomic_inc_return(&counter);

   if (n > 16 && (n % 1024) != 0)
      return;

   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   unsigned program;
   const char *name;

   switch (mode) {
   case TESS_PRIMITIVE_ISOLINES:
      program = PANLIB_TESS_ISOLINE;
      name = "panlib_tess_isoline";
      break;
   case TESS_PRIMITIVE_QUADS:
      program = PANLIB_TESS_QUAD;
      name = "panlib_tess_quad";
      break;
   case TESS_PRIMITIVE_TRIANGLES:
   default:
      program = PANLIB_TESS_TRI;
      name = "panlib_tess_tri";
      break;
   }

   const struct panvk_shader_variant *tess =
      panvk_per_arch(precomp_cache_get)(dev->precomp_cache, program);
   const uint32_t tls_size = tess ? tess->info.tls_size : 0;

   mesa_logi("panvk: tess diag: command buffer %p draw (vertices %u, "
             "instances %u, %u patches): poly_tess_params 0x%" PRIx64
             " (%zu bytes), TCS output 0x%" PRIx64 " (%u bytes), coordinate "
             "allocations 0x%" PRIx64 " (%u bytes), counts 0x%" PRIx64
             " (%u bytes), output draw 0x%" PRIx64 " (%u bytes), poly heap "
             "descriptor 0x%" PRIx64 " (base resolved per executing queue, "
             "%u bytes); %s tls_size %u (%u bytes per thread) (#%u)",
             (void *)cmdbuf, draw->vertex.count, draw->instance.count,
             addrs->nr_patches, addrs->params, sizeof(params->tp),
             addrs->tcs_buffer, params->tcs_buffer_size, addrs->coord_allocs,
             params->coord_allocs_size, addrs->counts, params->counts_size,
             addrs->out_draws, params->out_draws_size, addrs->heap,
             (unsigned)PANVK_POLY_HEAP_SIZE, name,
             tls_size, panvk_tls_stack_bytes(tls_size), n);
}

/* rk3588gpu-win：直接绘制的 poly_tess_params 与四块命令缓冲内存。填法与 hk 的
 * hk_upload_tess_params 相同：外壳输出缓冲、坐标分配表、计数与输出绘制参数按
 * 每实例补丁数与实例数算好，排在同一段命令缓冲内存里；补丁坐标仍由细分器在
 * 绘制时从 poly heap 分，所以参数里只给堆的起点与描述符。
 *
 * 补丁控制点数是动态状态，CPU 从动态图形状态取，写进参数缓冲的
 * input_patch_size；分段域、间隔、绕向与点模式取外壳与域着色器合并后的静态
 * 信息。统计地址只填细分输出调用数（域着色器调用）那一项；外壳补丁数由调用方
 * 另行累加。
 */
bool
panvk_per_arch(cmd_tess_upload_direct_params)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_draw_info *draw,
   const struct panvk_shader *tcs, const struct panvk_shader *tes,
   struct panvk_tess_draw_addrs *out)
{
   const struct vk_dynamic_graphics_state *dyns =
      &cmdbuf->vk.dynamic_graphics_state;

   /* rk3588gpu-win：堆本身每条 GPU 队列一块，命令缓冲引用自己的堆
    * 描述符单元；单元的 base 由清零命令流从子队列上下文补写。单元分不到（命令
    * 缓冲内存分尽）时按建不起堆的原因丢弃这次绘制。 */
   const uint64_t cell = panvk_per_arch(cmd_poly_heap_cell)(cmdbuf);
   if (!cell) {
      tess_heap_skip(cmdbuf, draw, VK_ERROR_OUT_OF_DEVICE_MEMORY);
      return false;
   }

   /* Vulkan 允许管线里只有域着色器，外壳着色器是可选的。没有外壳着色器时它的
    * 信息与输出布局都取零值：output_patch_size 为 0，由
    * panvk_tess_fill_direct_params 以 PANVK_TESS_DIRECT_OUTPUT_PATCH_SIZE 丢弃
    * 这次绘制，并写一条原因日志。
    */
   const struct panvk_tess_info tcs_info =
      tcs ? tcs->tess_info : (struct panvk_tess_info){0};
   const struct panvk_tess_layout tcs_layout =
      tcs ? tcs->tess_layout : (struct panvk_tess_layout){0};
   const struct panvk_tess_info info =
      panvk_tess_info_merge(tcs_info, tes->tess_info);

   const struct panvk_tess_direct_draw in = {
      .vertex_count = draw->vertex.count,
      .instance_count = draw->instance.count,
      .input_patch_size = dyns->ts.patch_control_points,
      .output_patch_size = tcs_layout.output_patch_size,
      .tcs_stride_el = tcs_layout.output_stride / sizeof(uint32_t),
      .tcs_patch_constants = tcs_layout.nr_patch_outputs,
      .tcs_per_vertex_outputs = tcs_layout.per_vertex_outputs,
      .mode = info.mode,
      .spacing = info.spacing,
      .points = info.points,
      .ccw = info.ccw,
      .domain_origin_lower_left =
         dyns->ts.domain_origin == VK_TESSELLATION_DOMAIN_ORIGIN_LOWER_LEFT,
      /* rk3588gpu-win：heap 是本命令缓冲的堆描述符单元（base 执行时
       * 补写）；补丁坐标缓冲的基址是执行队列堆的起点，录制期不知道在哪条队列上
       * 执行，先烤 0，派发链在派发内核之前从子队列上下文补写。 */
      .heap = cell,
      .patch_coord_buffer = 0,
      .statistic = panvk_pipeline_stat_addr(
         cmdbuf->state.pipeline_stats.base, cmdbuf->state.pipeline_stats.flags,
         VK_QUERY_PIPELINE_STATISTIC_TESSELLATION_EVALUATION_SHADER_INVOCATIONS_BIT),
   };
   struct panvk_tess_direct_params params;

   if (!panvk_tess_fill_direct_params(&params, &in)) {
      tess_direct_skip(cmdbuf, params.status, params.fail_value, draw);
      return false;
   }

   /* 四块排在同一段命令缓冲内存里：外壳输出缓冲、坐标分配表、计数、输出绘制
    * 参数。输出绘制参数由细分前缀和写，其余由外壳与细分器写。
    */
   const uint32_t total_size =
      params.tcs_buffer_size + params.coord_allocs_size + params.counts_size +
      params.out_draws_size;
   struct pan_ptr blob = panvk_cmd_alloc_dev_mem(cmdbuf, desc, total_size, 4);
   if (!blob.gpu) {
      tess_alloc_skip(cmdbuf, PANVK_TESS_ALLOC_BUFFERS, total_size);
      return false;
   }

   uint64_t addr = blob.gpu;
   params.tp.tcs_buffer = addr;
   addr += params.tcs_buffer_size;
   params.tp.coord_allocs = addr;
   addr += params.coord_allocs_size;
   params.tp.counts = addr;
   addr += params.counts_size;
   params.tp.out_draws = addr;
   addr += params.out_draws_size;

   struct pan_ptr params_mem =
      panvk_cmd_alloc_dev_mem(cmdbuf, desc, sizeof(params.tp), 8);
   if (!params_mem.gpu) {
      tess_alloc_skip(cmdbuf, PANVK_TESS_ALLOC_PARAMS, sizeof(params.tp));
      return false;
   }

   memcpy(params_mem.cpu, &params.tp, sizeof(params.tp));

   /* 三段都从这里取参数缓冲：外壳与域着色器读补丁控制点数与外壳输出缓冲，
    * 细分器读补丁数与分配表。推常量每绘制重打包，直接改 sysval 的值即可。
    */
   cmdbuf->state.gfx.sysvals.poly.tess_params = params_mem.gpu;

   *out = (struct panvk_tess_draw_addrs){
      .params = params_mem.gpu,
      .tcs_buffer = params.tp.tcs_buffer,
      .coord_allocs = params.tp.coord_allocs,
      .counts = params.tp.counts,
      .out_draws = params.tp.out_draws,
      .heap = in.heap,
      .heap_base = in.patch_coord_buffer,
      .in_patches = params.in_patches,
      .nr_patches = params.nr_patches,
   };

   if (panvk_tls_env()->tess_diag)
      tess_diag_direct(cmdbuf, draw, &params, out, info.mode);

   return true;
}

/* 软件顶点着色器的输出缓冲尺寸超过 32 位时丢弃这次绘制。每种原因前 4 次记，
 * 之后每 1024 次记一次。日志写对象（命令缓冲）、字段与取值。
 */
static void
tess_vertex_skip(struct panvk_cmd_buffer *cmdbuf,
                 const struct panvk_draw_info *draw, uint64_t value)
{
   static unsigned counter;
   unsigned n = p_atomic_inc_return(&counter);

   if (n > 4 && (n % 1024) != 0)
      return;

   mesa_logw("panvk: tessellation draw on command buffer %p skipped: software "
             "vertex output buffer size exceeds 32 bits (vertices %u, "
             "instances %u, value %" PRIu64 "; #%u of this kind)",
             (void *)cmdbuf, draw->vertex.count, draw->instance.count, value,
             n);
}

/* rk3588gpu-win：软件顶点着色器、外壳与域着色器共用的 poly_vertex_params。控制点从应用
 * 的顶点/索引缓冲取，软件顶点着色器写到命令缓冲内存里的顶点输出缓冲；外壳着色器
 * 从那里读控制点，域着色器的软件变体（细分接几何着色器时）也从那里接着用。
 *
 * 填法与几何链的 cmd_gs_upload_direct_params 相同：输出位取软件顶点变体，索引地址
 * 加上首个索引、超出绑定范围时指向只读汇点，输出缓冲按顶点数 × 实例数 × 输出
 * 个数 × 16 字节分。尺寸超过 32 位或分不出来时丢弃这次绘制并限次写原因。
 */
bool
panvk_per_arch(cmd_tess_upload_vertex_params)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_draw_info *draw,
   const struct panvk_shader *sw_vs)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   const uint64_t outputs =
      sw_vs ? panvk_shader_vs_variant(sw_vs, PANVK_VS_VARIANT_SW)
                 ->info.outputs_written
            : 0;
   const uint32_t index_size_B = draw->index.size;
   const uint32_t first_index = draw->index.offset;
   const uint32_t bound_el =
      index_size_B ? cmdbuf->state.gfx.ib.size / index_size_B : 0;
   const uint32_t index_range_el =
      index_size_B && first_index < bound_el ? bound_el - first_index : 0;
   uint64_t vb_size = (uint64_t)draw->vertex.count * draw->instance.count;

   if (vb_size > UINT32_MAX ||
       !panvk_gs_mul32_checked(&vb_size, util_bitcount64(outputs)) ||
       !panvk_gs_mul32_checked(&vb_size, 16)) {
      tess_vertex_skip(cmdbuf, draw, vb_size);
      return false;
   }

   uint64_t vb_addr = 0;

   if (vb_size) {
      struct pan_ptr mem = panvk_cmd_alloc_dev_mem(cmdbuf, desc, vb_size, 4);

      if (!mem.gpu) {
         tess_alloc_skip(cmdbuf, PANVK_TESS_ALLOC_VS_OUTPUT, vb_size);
         return false;
      }

      vb_addr = mem.gpu;
   }

   const uint32_t vs_wg_size[3] = {1, 1, 1};
   struct poly_vertex_params vp;

   poly_vertex_params_init(&vp, outputs, vs_wg_size);
   vp.index_size_B = index_size_B;
   vp.index_buffer_range_el = index_range_el;
   vp.index_buffer =
      index_range_el
         ? cmdbuf->state.gfx.ib.dev_addr +
              (uint64_t)first_index * index_size_B
         : PAN_SHADER_OOB_ADDRESS;
   poly_vertex_params_set_draw(&vp, draw->vertex.count, draw->instance.count);

   /* 没有输出（顶点着色器什么都不写）时指向可写汇点：读到的是数据，不会页错误。 */
   vp.output_buffer = vb_addr ? vb_addr : dev->poly_sink->addr.dev;

   struct pan_ptr params =
      panvk_cmd_alloc_dev_mem(cmdbuf, desc, sizeof(vp), 8);
   if (!params.gpu) {
      tess_alloc_skip(cmdbuf, PANVK_TESS_ALLOC_PARAMS, sizeof(vp));
      return false;
   }

   memcpy(params.cpu, &vp, sizeof(vp));
   cmdbuf->state.gfx.sysvals.poly.vertex_params = params.gpu;
   return true;
}

/* 间接细分的常数部分。数量在 GPU 上，所以四块命令缓冲内存里只分输出绘制参数；
 * 外壳输出缓冲、坐标分配表、计数与软件顶点输出缓冲都由 setup 内核从 poly heap
 * 分。poly_tess_params 的静态字段按直接绘制同样的取值填：补丁控制点数取动态
 * 状态，域、间隔、绕向与点模式取外壳与域着色器合并后的信息。
 *
 * 两项统计的地址也在这里填：外壳补丁数的地址交给 setup 内核，由它按补丁数 ×
 * 实例数累加；域着色器调用数的地址放进 poly_tess_params，由细分器分配域点时
 * 原子累加。地址为 0 表示这一位没启用，两处都不写。
 */
bool
panvk_per_arch(cmd_tess_upload_indirect_params)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_draw_info *draw,
   const struct panvk_shader *tcs, const struct panvk_shader *tes,
   const struct panvk_shader *sw_vs, struct panvk_tess_indirect_addrs *out)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   const struct vk_dynamic_graphics_state *dyns =
      &cmdbuf->vk.dynamic_graphics_state;

   /* rk3588gpu-win：堆本身每条 GPU 队列一块，命令缓冲引用自己的堆
    * 描述符单元；单元的 base 由清零命令流从子队列上下文补写。单元分不到（命令
    * 缓冲内存分尽）时按建不起堆的原因丢弃这次绘制。 */
   const uint64_t cell = panvk_per_arch(cmd_poly_heap_cell)(cmdbuf);
   if (!cell) {
      tess_heap_skip(cmdbuf, draw, VK_ERROR_OUT_OF_DEVICE_MEMORY);
      return false;
   }

   const struct panvk_tess_info tcs_info =
      tcs ? tcs->tess_info : (struct panvk_tess_info){0};
   const struct panvk_tess_layout tcs_layout =
      tcs ? tcs->tess_layout : (struct panvk_tess_layout){0};
   const struct panvk_tess_info info =
      panvk_tess_info_merge(tcs_info, tes->tess_info);

   const uint64_t outputs =
      sw_vs ? panvk_shader_vs_variant(sw_vs, PANVK_VS_VARIANT_SW)
                 ->info.outputs_written
            : 0;
   const uint32_t index_size_B = draw->index.size;
   const uint32_t bound_el =
      index_size_B ? cmdbuf->state.gfx.ib.size / index_size_B : 0;

   /* 数量按 0 填：只是借 fill_direct_params 算出静态字段与输出绘制参数的尺寸，
    * 补丁数与各缓冲地址由 setup 内核写。 */
   const struct panvk_tess_direct_draw in = {
      .vertex_count = 0,
      .instance_count = 0,
      .input_patch_size = dyns->ts.patch_control_points,
      .output_patch_size = tcs_layout.output_patch_size,
      .tcs_stride_el = tcs_layout.output_stride / sizeof(uint32_t),
      .tcs_patch_constants = tcs_layout.nr_patch_outputs,
      .tcs_per_vertex_outputs = tcs_layout.per_vertex_outputs,
      .mode = info.mode,
      .spacing = info.spacing,
      .points = info.points,
      .ccw = info.ccw,
      .domain_origin_lower_left =
         dyns->ts.domain_origin == VK_TESSELLATION_DOMAIN_ORIGIN_LOWER_LEFT,
      /* rk3588gpu-win：heap 是本命令缓冲的堆描述符单元（base 执行时
       * 补写）；补丁坐标缓冲的基址是执行队列堆的起点，录制期不知道在哪条队列上
       * 执行，先烤 0，派发链在派发内核之前从子队列上下文补写。 */
      .heap = cell,
      .patch_coord_buffer = 0,
      /* 域着色器调用数由细分器分配域点时原子累加：地址随 poly_tess_params 交给
       * 内核，补丁数与各缓冲地址在 GPU 上算不影响这一项。0 表示这一位没启用。 */
      .statistic = panvk_pipeline_stat_addr(
         cmdbuf->state.pipeline_stats.base, cmdbuf->state.pipeline_stats.flags,
         VK_QUERY_PIPELINE_STATISTIC_TESSELLATION_EVALUATION_SHADER_INVOCATIONS_BIT),
   };
   struct panvk_tess_direct_params params;

   if (!panvk_tess_fill_direct_params(&params, &in)) {
      tess_direct_skip(cmdbuf, params.status, params.fail_value, draw);
      return false;
   }

   /* 输出绘制参数（五个字）、三段的工作组数与这次绘制的命令副本都放在命令
    * 缓冲内存里：setup 内核与前缀和写，各段与 rast 读。 */
   struct pan_ptr out_draws =
      panvk_cmd_alloc_dev_mem(cmdbuf, desc, params.out_draws_size, 4);
   struct pan_ptr wg_counts = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc,
      (PANVK_TESS_WG_COUNT_COUNT + 1) * PANVK_TESS_WG_COUNT_STRIDE, 4);
   struct pan_ptr draw_cmd =
      panvk_cmd_alloc_dev_mem(cmdbuf, desc, 5 * sizeof(uint32_t), 4);

   if (!out_draws.gpu || !wg_counts.gpu || !draw_cmd.gpu) {
      tess_alloc_skip(cmdbuf, PANVK_TESS_ALLOC_BUFFERS,
                      params.out_draws_size +
                         (PANVK_TESS_WG_COUNT_COUNT + 1) *
                            PANVK_TESS_WG_COUNT_STRIDE +
                         5 * sizeof(uint32_t));
      return false;
   }

   struct pan_ptr params_mem =
      panvk_cmd_alloc_dev_mem(cmdbuf, desc, sizeof(params.tp), 8);
   struct pan_ptr vp_mem = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, sizeof(struct poly_vertex_params), 8);

   if (!params_mem.gpu || !vp_mem.gpu) {
      tess_alloc_skip(cmdbuf, PANVK_TESS_ALLOC_PARAMS,
                      sizeof(params.tp) + sizeof(struct poly_vertex_params));
      return false;
   }

   memset(out_draws.cpu, 0, params.out_draws_size);
   memset(wg_counts.cpu, 0,
          (PANVK_TESS_WG_COUNT_COUNT + 1) * PANVK_TESS_WG_COUNT_STRIDE);
   memset(draw_cmd.cpu, 0, 5 * sizeof(uint32_t));

   params.tp.out_draws = out_draws.gpu;

   /* 外壳输出缓冲、坐标分配表与计数由 setup 内核从 heap 分。先置 0：绘制被
    * 丢弃时各段读到的是空值，细分器按 nr_patches 为 0 直接返回。 */
   params.tp.tcs_buffer = 0;
   params.tp.coord_allocs = 0;
   params.tp.counts = 0;
   params.tp.index_buffer = 0;
   memcpy(params_mem.cpu, &params.tp, sizeof(params.tp));

   const uint32_t vs_wg_size[3] = {1, 1, 1};
   struct poly_vertex_params vp;

   poly_vertex_params_init(&vp, outputs, vs_wg_size);
   vp.index_size_B = index_size_B;
   vp.index_buffer_range_el = index_size_B ? bound_el : 0;
   vp.index_buffer =
      index_size_B ? cmdbuf->state.gfx.ib.dev_addr : PAN_SHADER_OOB_ADDRESS;

   /* 顶点数与输出缓冲由 setup 内核写。先指可写汇点：丢弃时写进去的是数据，
    * 不读地址 0。 */
   vp.output_buffer = dev->poly_sink->addr.dev;
   memcpy(vp_mem.cpu, &vp, sizeof(vp));

   /* 四个地址写进图形 sysval：三段程序的推常量在 prepare_draw 里按这份打包。 */
   cmdbuf->state.gfx.sysvals.poly.tess_params = params_mem.gpu;
   cmdbuf->state.gfx.sysvals.poly.vertex_params = vp_mem.gpu;

   *out = (struct panvk_tess_indirect_addrs){
      .tess = {
         .params = params_mem.gpu,
         .out_draws = out_draws.gpu,
         .heap = in.heap,
         .heap_base = in.patch_coord_buffer,
      },
      .vertex_params = vp_mem.gpu,
      .wg_counts = wg_counts.gpu,
      .vs_grid = wg_counts.gpu +
                 PANVK_TESS_VS_GRID_INDEX * PANVK_TESS_WG_COUNT_STRIDE,
      .draw_cmd = draw_cmd.gpu,
      .index_size_B = index_size_B,
      .index_buffer_range_el = index_size_B ? bound_el : 0,
   };

   return true;
}

/* 几何链参数准备的核心，cmd_gs_prepare_gpu_params 与
 * cmd_tess_gs_prepare_indirect_params 两个入口共用。CPU 只填常数部分；数量、各
 * 缓冲地址与网格由 setup 内核从绘制命令里算（panlib_gs_setup_indirect）。图元
 * 重启还要先把应用的索引展开到 heap，展开后的绘制命令是 setup 内核的输入。
 *
 * 直接绘制时绘制命令由 CPU 写进命令缓冲内存；间接绘制时命令流每次绘制把五个字
 * 拷进同一块内存（见 panvk_vX_cmd_draw.c 的间接绘制循环）。
 *
 * 细分接几何着色器时也走这条路（直接与间接都是）：绘制命令是细分前缀和写的输出
 * 绘制参数，索引缓冲是 heap 里的 u32 索引，setup 内核把两个参数缓冲改成几何链的
 * 取法并写两个工作组数。数量在 GPU 上，CPU 的 32 位与 heap 用量检查都不做，由
 * 内核在分配失败时丢弃这次绘制。间接绘制时细分的那一份参数由
 * cmd_tess_upload_indirect_params 上传（各段网格与缓冲地址由细分 setup 内核在
 * GPU 上填），直接绘制时由 CPU 算好。
 *
 * tess_indirect_in 非 NULL 表示细分接几何链的间接绘制，细分侧的参数缓冲与命令
 * 副本已由调用方的 cmd_tess_upload_indirect_params 备好（地址在绘制循环里复用），
 * 这里只补几何链的一侧；为 NULL 时细分侧也在这里备：直接绘制由 CPU 算，间接
 * 绘制由细分 setup 内核在 GPU 上填。
 */
static bool
gs_prepare_gpu_params(struct panvk_cmd_buffer *cmdbuf,
                      const struct panvk_draw_info *draw,
                      const struct panvk_shader *sw_vs,
                      const struct poly_gs_info *gsi,
                      enum mesa_prim input_prim, uint64_t flat_outputs,
                      bool indirect,
                      const struct panvk_tess_indirect_addrs *tess_indirect_in,
                      struct panvk_gs_draw_addrs *out)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   const struct panvk_shader *tes = tess_gs_shader(cmdbuf);
   const bool tess_input = tes != NULL;
   struct panvk_tess_draw_addrs tess_addrs = {0};

   /* 细分接几何着色器：先备好细分三段的参数缓冲与软件顶点着色器共用的
    * poly_vertex_params。控制点先写进这份参数缓冲的输出缓冲，外壳与细分器读它；
    * 之后的 setup 内核把同一份参数缓冲改成几何链的取法（网格是细分器写的索引数，
    * 输出缓冲是 GS 的输入顶点），所以两条链只共用一份顶点参数缓冲。
    *
    * 直接绘制的补丁数与四块缓冲由 CPU 算好；间接绘制只备常数部分，各段网格与
    * 各块地址由细分 setup 内核在绘制时从命令里算。
    */
   if (tess_input) {
      const struct panvk_shader *tcs = cmdbuf->state.gfx.tcs.shader;

      if (tess_indirect_in != NULL) {
         tess_addrs = tess_indirect_in->tess;
      } else if (indirect) {
         struct panvk_tess_indirect_addrs tess_indirect;

         if (!panvk_per_arch(cmd_tess_upload_indirect_params)(
                cmdbuf, draw, tcs, tes, sw_vs, &tess_indirect))
            return false;

         tess_addrs = tess_indirect.tess;
      } else if (!panvk_per_arch(cmd_tess_upload_direct_params)(
                    cmdbuf, draw, tcs, tes, &tess_addrs) ||
                 !panvk_per_arch(cmd_tess_upload_vertex_params)(
                    cmdbuf, draw, cmdbuf->state.gfx.vs.shader)) {
         return false;
      }

      input_prim = tess_gs_input_prim(cmdbuf, tes);
   }

   /* 未细分的补丁作几何段输入（或直送流输出）：setup 内核按每个补丁的控制点数
    * 算图元数，控制点数取动态状态（D3D12 按拓扑设），与直接绘制相同。细分接
    * 几何链时输入是细分输出的图元，不是补丁。 */
   const bool patches = !tess_input && input_prim == MESA_PRIM_PATCHES;
   const uint32_t patch_vertices =
      patches ? cmdbuf->vk.dynamic_graphics_state.ts.patch_control_points : 0;

   /* 细分器的索引固定 32 位、从 heap 起点起算，图元重启与应用的索引缓冲都不参与：
   * 五个字的绘制命令由细分前缀和写，索引数在 GPU 上。补丁列表不开图元重启：
   * PanVK 报 primitiveTopologyPatchListRestart 为假，展开内核也不认补丁。 */
   const uint32_t index_size_B =
      tess_input ? sizeof(uint32_t) : draw->index.size;
   const uint32_t bound_el =
      tess_input ? PANVK_POLY_HEAP_SIZE / sizeof(uint32_t)
                 : (index_size_B ? cmdbuf->state.gfx.ib.size / index_size_B : 0);
   const bool restart =
      !tess_input && !patches && index_size_B &&
      cmdbuf->vk.dynamic_graphics_state.ia.primitive_restart_enable;
   const uint64_t vertex_outputs =
      tess_input
         ? panvk_shader_tes_variant(tes, PANVK_TES_VARIANT_SW)
              ->info.outputs_written
         : (sw_vs ? sw_vs->variants[PANVK_VS_VARIANT_SW].info.outputs_written
                  : 0);

   /* 图元重启展开后是列表图元：setup 内核与各段按分解后的拓扑算图元数。 */
   const enum mesa_prim setup_prim =
      restart ? u_decomposed_prim(input_prim) : input_prim;

   /* 数量填 0：只是借 fill_direct_params 把两个参数缓冲的常数部分按直接绘制的
    * 写法填好（含工作组大小、stride 与实时拓扑）。数量与地址由 setup 内核写。 */
   struct panvk_gs_direct_draw in = {
      .input_prim = setup_prim,
      .shape = gsi->shape,
      /* 补丁：绘制的控制点数与几何着色器编译时的输入补丁大小不同时，
       * panvk_gs_fill_direct_params 丢弃并写原因，与直接绘制相同。 */
      .patch_vertices = patch_vertices,
      .gs_patch_vertices = gsi->patch_vertices,
      .max_indices = gsi->max_indices,
      .index_value_stride = gsi->index_value_stride,
      .count_words = gsi->count_words,
      .prefix_sum = gsi->prefix_sum,
      .vertex_count = 0,
      .instance_count = 0,
      .index_size_B = index_size_B,
      .index_range_el = bound_el,
      /* rk3588gpu-win：细分接几何链时读的是细分器写在堆里的 u32 索引，
       * 起点（执行队列堆的起点）录制期不知道，这里烤 0；setup 内核的入参在派发前
       * 从子队列上下文补写成本队列堆的起点（见 gs_launch_chain_segments），它把
       * vp 的索引地址定为起点加首个索引。不细分时是应用的索引缓冲。 */
      .index_buffer =
         tess_input ? 0 : cmdbuf->state.gfx.ib.dev_addr,
      .flat_outputs = flat_outputs,
      .vertex_outputs = vertex_outputs,
   };
   struct panvk_gs_direct_params params;

   if (!panvk_gs_fill_direct_params(&params, &in)) {
      direct_params_skip(cmdbuf, params.status, params.fail_value, draw);
      return false;
   }

   /* 参数缓冲与展开后的索引都在堆里，地址要在这里取，所以先分好本命令缓冲的堆
    * 描述符单元（单元的 base 由清零命令流从子队列上下文补写）。
    * 命令缓冲级的清零在 cmd_gs_launch_chain 里发（带计数的间接绘制发在循环体里，
    * 每次绘制清零）。 */
   const uint64_t cell = panvk_per_arch(cmd_poly_heap_cell)(cmdbuf);
   if (!cell) {
      gs_skip(cmdbuf, draw, PANVK_GS_SKIP_HEAP_INIT, NULL,
              (uint32_t)VK_ERROR_OUT_OF_DEVICE_MEMORY);
      return false;
   }

   /* 细分接几何着色器时顶点参数缓冲用的是细分链那一份（含控制点输出缓冲），
    * 由细分器的 setup 内核就地改写，这里不再分第二份。 */
   struct pan_ptr vertex_params = {0};
   if (!tess_input) {
      vertex_params =
         panvk_cmd_alloc_dev_mem(cmdbuf, desc, sizeof(params.vp), 8);
   }

   struct pan_ptr geometry_params = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, sizeof(params.gp), 8);
   struct pan_ptr vs_wg_count = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, 3 * sizeof(uint32_t), 4);
   struct pan_ptr gs_wg_count = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, 3 * sizeof(uint32_t), 4);
   struct pan_ptr draw_cmd = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, 5 * sizeof(uint32_t), 4);
   struct pan_ptr out_draw = {0};

   if ((!tess_input && !vertex_params.gpu) || !geometry_params.gpu ||
       !vs_wg_count.gpu || !gs_wg_count.gpu || !draw_cmd.gpu)
      return false;

   if (restart) {
      out_draw = panvk_cmd_alloc_dev_mem(cmdbuf, desc, 5 * sizeof(uint32_t), 4);
      if (!out_draw.gpu)
         return false;
   }

   /* 可写汇点：统计、流输出计数与溢出标志写这里，谁也不读。 */
   const uint64_t sink = dev->poly_sink->addr.dev;

   uint64_t prims_slots;
   if (!gs_alloc_prims_slots(cmdbuf, &prims_slots))
      return false;

   if (!tess_input)
      params.vp.output_buffer = sink;
   gs_params_set_sinks(&params, sink);
   gs_params_set_xfb(&params, cmdbuf);
   gs_params_set_xfb_queries(&params, cmdbuf, prims_slots);
   gs_params_set_xfb_trace(&params, cmdbuf, gsi, geometry_params.cpu, 0, true);
   gs_set_atomic_results_heap(cmdbuf, gsi, &params.gp);

   /* 没有前缀和时 count 段用原子加，全部写同一个计数。间接绘制也要在 CPU 上
    * 分这 16 字节（hk 的做法），有前缀和时由 setup 内核从 heap 分。
    *
    * rk3588gpu-win：这块不能给流输出用。poly 只在"数量未知且带流输出"时要求
    * 前缀和（`prefix_sum = count_words > 0 && xfb`，见
    * src/poly/nir/poly_nir_lower_gs.c 的 poly_nir_lower_gs），所以带流输出时
    * count 缓冲一定是每绘制单独分：直接绘制在命令缓冲内存里分，间接绘制从 heap
    * 分、循环里每次绘制前 heap 清零。这里的 16 字节只在没有流输出时才用（几何
    * 统计或图元生成查询）：count 段往同一个计数上原子累加，pre-GS 读它。带计数的
    * 间接绘制在循环里复用这一块，派发链在 pre-GS 之后用命令流把它清零（见
    * cmd_gs_launch_chain）。流输出偏移不经过它。 */
   uint64_t count_buffer = 0;
   if (gsi->count_words && !gsi->prefix_sum) {
      struct pan_ptr mem =
         panvk_cmd_alloc_dev_mem(cmdbuf, desc, 16, 4);
      if (!mem.gpu)
         return false;

      memset(mem.cpu, 0, 16);
      count_buffer = mem.gpu;
   }
   params.gp.count_buffer = count_buffer;

   uint64_t static_index_buffer = 0;
   if (gsi->shape == POLY_GS_SHAPE_STATIC_INDEXED) {
      struct pan_ptr mem = panvk_cmd_alloc_dev_mem(
         cmdbuf, desc, gsi->max_indices * 4, 4);
      if (!mem.gpu)
         return false;

      memset(mem.cpu, 0, gsi->max_indices * 4);
      memcpy(mem.cpu, gsi->topology,
             MIN2(gsi->max_indices, sizeof(gsi->topology)));
      static_index_buffer = mem.gpu;
   }

   /* 直接绘制的绘制命令由 CPU 写。间接绘制的五个字由命令流拷进来；细分接
    * 几何着色器时 setup 内核读的是细分前缀和写的输出绘制参数。 */
   if (!indirect && !tess_input) {
      uint32_t *cmd = draw_cmd.cpu;

      cmd[0] = draw->vertex.count;
      cmd[1] = draw->instance.count;
      cmd[2] = index_size_B ? draw->index.offset : draw->vertex.base;
      cmd[3] = 0;
      cmd[4] = 0;
   }

   if (!tess_input)
      memcpy(vertex_params.cpu, &params.vp, sizeof(params.vp));
   memcpy(geometry_params.cpu, &params.gp, sizeof(params.gp));
   memset(vs_wg_count.cpu, 0, 3 * sizeof(uint32_t));
   memset(gs_wg_count.cpu, 0, 3 * sizeof(uint32_t));

   uint32_t restart_index = 0;
   if (index_size_B == 4)
      restart_index = 0xffffffffu;
   else if (index_size_B == 2)
      restart_index = 0xffffu;
   else if (index_size_B == 1)
      restart_index = 0xffu;

   *out = (struct panvk_gs_draw_addrs){
      .vertex_params = tess_input ? cmdbuf->state.gfx.sysvals.poly.vertex_params
                                  : vertex_params.gpu,
      .geometry_params = geometry_params.gpu,
      .count_buffer = count_buffer,
      .output_index_buffer = 0,
      .raster_index_buffer = static_index_buffer,
      .rast_index_count = gsi->shape == POLY_GS_SHAPE_STATIC_INDEXED
                             ? gsi->max_indices
                             : 0,
      .rast_instance_count = 0,
      .input_primitives = 0,
      .prims_slots = prims_slots,
      .dynamic = true,
      .indirect = indirect,
      .restart = restart,
      .vs_wg_count = vs_wg_count.gpu,
      .gs_wg_count = gs_wg_count.gpu,
      .unroll_in_draw = tess_input ? tess_addrs.out_draws : draw_cmd.gpu,
      .unroll_out_draw = out_draw.gpu,
      .indirect_draw = draw->indirect.buffer_dev_addr,
      .draw_stride = draw->indirect.stride,
      /* rk3588gpu-win：heap 是本命令缓冲的堆描述符单元（unroll 与
       * setup 内核经它分块，base 由清零命令流从子队列上下文补写）。heap_base 是
       * 执行队列堆的起点，录制期不知道在哪条队列上执行，恒为 0：命令流要用的
       * 地方（setup 内核的索引缓冲入参、rast 的 IDVS INDEX_BUFFER、细分转储的
       * heap 段拷贝）都在执行时从子队列上下文装载。不细分时 index_buffer 是
       * 应用的索引缓冲；细分接几何链时的起点由 setup 内核入参的补写带出。 */
      .heap = cell,
      .heap_base = 0,
      .index_buffer =
         tess_input ? 0 : cmdbuf->state.gfx.ib.dev_addr,
      .index_buffer_range_el = bound_el,
      .index_size_B = index_size_B,
      .restart_index = restart_index,
      .input_prim = setup_prim,
      .unroll_prim = input_prim,
      .verts_per_patch = patch_vertices,
      .tess = tess_addrs,
   };

   return true;
}

bool
panvk_per_arch(cmd_gs_prepare_gpu_params)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_draw_info *draw,
   const struct panvk_shader *sw_vs, const struct poly_gs_info *gsi,
   enum mesa_prim input_prim, uint64_t flat_outputs, bool indirect,
   struct panvk_gs_draw_addrs *out)
{
   return gs_prepare_gpu_params(cmdbuf, draw, sw_vs, gsi, input_prim,
                                flat_outputs, indirect, NULL, out);
}

/* 间接细分接几何链的参数准备。细分侧的参数缓冲、共用的顶点参数缓冲、输出绘制
 * 参数与命令副本已由调用方的 cmd_tess_upload_indirect_params 备好（地址在绘制
 * 循环里复用，见 panvk_cmd_draw_tess_indirect），这里补几何链的两个参数缓冲、
 * 两个工作组数与计数槽。细分接几何链的绘制 dynamic 恒为真，数量检查都不做，
 * 由 setup 内核在 GPU 上丢弃空的绘制。
 */
bool
panvk_per_arch(cmd_tess_gs_prepare_indirect_params)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_draw_info *draw,
   const struct panvk_shader *sw_vs, const struct poly_gs_info *gsi,
   enum mesa_prim input_prim,
   const struct panvk_tess_indirect_addrs *tess_indirect,
   struct panvk_gs_draw_addrs *out)
{
   return gs_prepare_gpu_params(cmdbuf, draw, sw_vs, gsi, input_prim,
                                panvk_cmd_fs_flat_inputs(cmdbuf), true,
                                tess_indirect, out);
}

/* rk3588gpu-win：CPU 能算出用量的只有带图元重启的直接绘制：顶点数、实例数与
 * 索引数都在 CPU 上。数量按展开后的索引数算：unroll 内核按
 * max_prims = u_decomposed_prims_for_vertices(unroll_prim, 索引数) 乘
 * mesa_vertices_per_prim(unroll_prim) 分配展开缓冲，重启只会让实际数量变小
 * （src/panfrost/libpan/geometry.cl）；setup 内核按展开后的索引数算图元、
 * 顶点输出缓冲与输出索引缓冲（同文件:195-226）。这里用同一个数量填
 * gs_direct_params，再单独累加展开用的索引缓冲，最后按每次分配 16 字节的对齐
 * 余量求和。gs_heap_bound_ok 是 static，这个公式只能在注释里与内核对照。
 * swapped_flags 为真时展开内核在索引缓冲之前另存每个图元一个字节的对调标志
 * （按 16 字节取整，与索引缓冲是同一次分配），一并计入。
 *
 * 顺便补 32 位检查：重启路径的 cmd_gs_prepare_gpu_params 用 0 当数量，判不出
 * 真实索引数超 32 位的那种，这里按展开后的数量再填一遍。
 *
 * 间接绘制的数量在 GPU 上，CPU 算不出上界；内核在分配失败时把这次绘制的网格与
 * 数量清零，并在 heap->bottom 置溢出位（最高位）。这条路的绘制由内核丢弃，
 * 查法见 rk3588gpu-win/docs/vulkan/gs-tess-so/geometry/troubleshooting.md。
 *
 * 数量在 GPU 上的几条路（间接、细分接几何链）不判索引值放不放得下 32 位
 * （panvk_gs_index_value_end64），由 heap 的大小保证：输出索引缓冲从 heap 里分，
 * 索引数 R 不超过 heap / 4；索引值上界不超过 实例数 × 2^primitives_log2 × 2 的幂
 * 取整的输出顶点数 × 流号乘数 < 实例数 × 2 × 每实例图元数 × 2 × max_indices × 4
 * = 16R（max_indices 不小于输出顶点数，流号乘数不超过 POLY_MAX_VERTEX_STREAMS 即 4）。
 */
static_assert(4ull * POLY_MAX_VERTEX_STREAMS * (PANVK_POLY_HEAP_SIZE / 4) <=
                 UINT32_MAX,
              "GPU-counted geometry draws rely on the poly heap size to keep "
              "rasterization index values below the restart index");
static bool
gs_heap_bound_ok(struct panvk_cmd_buffer *cmdbuf,
                 const struct panvk_draw_info *draw,
                 const struct poly_gs_info *gsi, enum mesa_prim setup_prim,
                 enum mesa_prim unroll_prim, uint32_t index_size_B,
                 bool swapped_flags, uint64_t vertex_outputs)
{
   if (draw->indirect.buffer_dev_addr)
      return true;

   /* u_decomposed_prims_for_vertices 的顶点参数是 int。 */
   if (draw->vertex.count > INT32_MAX) {
      direct_params_skip(cmdbuf, PANVK_GS_DIRECT_VERTEX_COUNT,
                         draw->vertex.count, draw);
      return false;
   }

   const uint64_t unrolled_count =
      (uint64_t)u_decomposed_prims_for_vertices(unroll_prim,
                                                draw->vertex.count) *
      mesa_vertices_per_prim(unroll_prim);

   if (unrolled_count > INT32_MAX) {
      direct_params_skip(cmdbuf, PANVK_GS_DIRECT_VERTEX_COUNT, unrolled_count,
                         draw);
      return false;
   }

   struct panvk_gs_direct_draw in = {
      .input_prim = setup_prim,
      .shape = gsi->shape,
      .max_indices = gsi->max_indices,
      .index_value_stride = gsi->index_value_stride,
      .count_words = gsi->count_words,
      .prefix_sum = gsi->prefix_sum,
      .vertex_count = (uint32_t)unrolled_count,
      .instance_count = draw->instance.count,
      .index_size_B = index_size_B,
      .index_range_el = 0,
      .index_buffer = 0,
      .flat_outputs = 0,
      .vertex_outputs = vertex_outputs,
      .atomic_result_words = gsi->atomic_result_words,
   };
   struct panvk_gs_direct_params p;

   /* 数量在 CPU 上，32 位与 heap 用量都在这里判：算不出来就丢弃这次绘制并写
    * 原因。间接绘制在函数开头就返回了，数量在 GPU 上，由内核判。 */
   if (!panvk_gs_fill_direct_params(&p, &in)) {
      direct_params_skip(cmdbuf, p.status, p.fail_value, draw);
      return false;
   }

   const uint64_t unrolled_size = unrolled_count * index_size_B;
   const uint64_t flags_size =
      swapped_flags ? unrolled_count / mesa_vertices_per_prim(unroll_prim) : 0;

   /* 内核每次分配按 16 字节对齐，这里也按 16 字节累加。原子返回值转交区不经内核
    * 分配，接在最后一块之后（见 gs_set_atomic_results_heap），一并计入。 */
   const uint64_t need = (p.count_buffer_size + 15ull) / 16 * 16 +
                         (p.output_index_buffer_size + 15ull) / 16 * 16 +
                         (p.vertex_output_buffer_size + 15ull) / 16 * 16 +
                         (flags_size + 15ull) / 16 * 16 +
                         (unrolled_size + 15ull) / 16 * 16 +
                         p.atomic_results_size;

   if (need <= PANVK_POLY_HEAP_SIZE)
      return true;

   gs_skip(cmdbuf, draw, PANVK_GS_SKIP_HEAP_BOUND, NULL, need);
   return false;
}

/* 软件变体分次派发时，后面某一次的推常量打包不出来：丢弃这次绘制，限次写日志。
 * 日志写对象（命令缓冲）、第几次派发、这一次的实例范围与返回码。 */
static void
sw_vs_chunk_skip(struct panvk_cmd_buffer *cmdbuf,
                 const struct panvk_draw_info *draw, uint32_t index,
                 uint32_t chunks, struct panvk_sw_vs_chunk chunk,
                 VkResult result)
{
   static unsigned counter;
   unsigned n = p_atomic_inc_return(&counter);

   if (n > 4 && (n % 1024) != 0)
      return;

   mesa_logw("panvk: draw on command buffer %p skipped: push uniforms for "
             "software vertex shader dispatch %u of %u could not be packed "
             "(instances [%u, %u) of %u, vertices %u, result %" PRIi32
             "; #%u of this kind)",
             (void *)cmdbuf, index + 1, chunks, chunk.base,
             chunk.base + chunk.count, draw->instance.count,
             draw->vertex.count, (int32_t)result, n);
}

/* RK_VK_TESS_DIAG=1 时，软件变体分成多次派发的绘制写一行：顶点数、实例数与派发
 * 次数。前 16 次与之后每 1024 次写一行。只派发一次的绘制不写。 */
static void
sw_vs_chunk_diag(const struct panvk_cmd_buffer *cmdbuf,
                 const struct panvk_draw_info *draw, uint32_t chunks)
{
   static unsigned counter;
   unsigned n = p_atomic_inc_return(&counter);

   if (n > 16 && (n % 1024) != 0)
      return;

   mesa_logi("panvk: sw vs diag: command buffer %p draw (vertices %u, "
             "instances %u) dispatches the software vertex shader %u times, "
             "up to %u instances each (#%u)",
             (void *)cmdbuf, draw->vertex.count, draw->instance.count, chunks,
             POLY_WG_COUNT_MAX, n);
}

/* 发直接绘制的顶点着色器软件变体。派发网格是（每实例顶点数，实例数，1）；实例数
 * 超过网格一维的上限时按实例分成几次派发，每次的实例基数写在各自那份推常量里
 * （见 panvk_cmd_gs_params.h 的 panvk_sw_vs_chunk）。
 *
 * 调用方在调这里之前已经为 sw 打包过推常量（基数为 0），第一次派发就用那一份；
 * 实例数不超过上限的绘制因此只有这一次派发，命令流与不分次时相同。之后每一次换
 * 基数重新打包一份。各次派发写顶点输出缓冲里不同的行。
 *
 * 返回 false 表示某一次的推常量打包失败，调用方丢弃这次绘制。
 */
static bool
cmd_launch_sw_vs(struct panvk_cmd_buffer *cmdbuf,
                 const struct panvk_shader_variant *sw, uint64_t res_table,
                 const struct panvk_draw_info *draw)
{
   const unsigned one_wg[3] = {1, 1, 1};
   const uint32_t chunks = panvk_sw_vs_chunk_count(draw->instance.count);
   bool ok = true;

   if (chunks > 1 && panvk_tls_env()->tess_diag)
      sw_vs_chunk_diag(cmdbuf, draw, chunks);

   for (uint32_t i = 0; i < chunks; i++) {
      const struct panvk_sw_vs_chunk chunk =
         panvk_sw_vs_chunk(draw->instance.count, i);

      if (i > 0) {
         cmdbuf->state.gfx.sysvals.vs_sw.instance_base = chunk.base;
         gfx_state_set_dirty(cmdbuf, VS_PUSH_UNIFORMS);

         VkResult result =
            panvk_per_arch(cmd_prepare_push_uniforms)(cmdbuf, sw, 1);
         if (result != VK_SUCCESS) {
            sw_vs_chunk_skip(cmdbuf, draw, i, chunks, chunk, result);
            ok = false;
            break;
         }
      }

      const unsigned grid[3] = {draw->vertex.count, chunk.count, 1};

      panvk_per_arch(cmd_gs_launch_compute)(
         cmdbuf, sw, panvk_priv_mem_dev_addr(sw->spd), res_table,
         cmdbuf->state.gfx.vs.push_uniforms, sw->fau.total_count, true, 0,
         one_wg, grid, 0);
   }

   /* 基数只在本函数里不为 0。推常量的脏位已由 cmd_gs_launch_compute 置上，下一次
    * 打包按 0 写。 */
   if (chunks > 1) {
      cmdbuf->state.gfx.sysvals.vs_sw.instance_base = 0;
      gfx_state_set_dirty(cmdbuf, VS_PUSH_UNIFORMS);
   }

   return ok;
}

static bool
gs_launch_chain_segments(struct panvk_cmd_buffer *cmdbuf,
                         const struct panvk_shader *gs,
                         const struct panvk_shader *sw_vs,
                         const struct panvk_draw_info *draw,
                         const struct panvk_gs_draw_addrs *addrs,
                         const struct panvk_shader *tes);

/* rk3588gpu-win：几何路径的派发链。网格与工作组大小由 CPU 算：
 *  - 软件 VS 按 1×1×1 派发（gallium 的 XFB 程序在开发板验过），网格
 *    （顶点数，实例数，1）；带索引时线程数就是索引数。
 *  - 主 GS 与 count 的工作组 64×1×1，网格（每实例输入图元数，实例数，1）。
 *  - pre-GS 只运行一个线程。
 * 各级之间的等待与缓存维护由 cmd_gs_launch_compute 在派发前补。
 *
 * rk3588gpu-win：间接绘制与图元重启的网格在 GPU 内存里（setup 内核写的
 * VkDispatchIndirectCommand），三段都改成动态网格；重启先发 unroll 内核。
 */
bool
panvk_per_arch(cmd_gs_launch_chain)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_shader *gs,
   const struct panvk_shader *sw_vs, const struct panvk_draw_info *draw,
   const struct panvk_gs_draw_addrs *addrs)
{
   const struct poly_gs_info *gsi = &gs->gs_info;
   const struct panvk_shader *tes = tess_gs_shader(cmdbuf);
   const bool tess_input = tes != NULL;
   const struct panvk_shader_variant *main =
      panvk_shader_gs_variant(gs, PANVK_GS_VARIANT_MAIN);
   const bool dynamic = addrs->dynamic;
   VkResult result;

   /* 一个输入图元都没有（例如三角形的索引数不足 3）：整条链与 rast 都不发。
    * 间接绘制与图元重启的数量在 GPU 上，这里不判；内核会把空的绘制清零。 */
   if (panvk_gs_direct_draw_is_empty(dynamic, addrs->input_primitives,
                                     draw->instance.count))
      return false;

   /* 没有内存写的静态形状，主 GS 会被 poly 整个折掉，空二进制是正常的；写内存的
    * 几何着色器的写在主 GS 里执行，静态形状的主 GS 也不为空，仍然派发。动态形状要
    * 写输出索引缓冲，编不出就是内部程序缺失，丢弃这次绘制。 */
   if (!panvk_priv_mem_check_alloc(main->spd) &&
       gsi->shape == POLY_GS_SHAPE_DYNAMIC_INDEXED) {
      gs_skip(cmdbuf, draw, PANVK_GS_SKIP_MAIN, gs, 0);
      return false;
   }

   if (tess_input) {
      /* 先运行细分链到生成索引那一步：软件顶点着色器写控制点、外壳着色器、细分器
       * 计数、前缀和、细分器带计数生成索引。这一段自己等过上一次绘制、清过一次
       * heap；这里不能再清，否则会抹掉刚生成的索引与输出绘制参数。
       *
       * 地址整份用上传阶段填的那一份：细分器生成的索引与域点都在那一段命令缓冲
       * 内存与 poly heap 里，细分链与它后面的细分转储都按同一份地址读写。 */
      if (!panvk_per_arch(cmd_tess_launch_chain)(
             cmdbuf, cmdbuf->state.gfx.tcs.shader, tes, sw_vs, draw,
             &addrs->tess))
         return false;
   } else {
      /* 间接绘制与图元重启的参数缓冲、展开后的索引都在 device 级 heap 里。每次
       * 绘制都从 heap 的起点分块：带计数的间接绘制把这条派发链录在循环里，循环每
       * 转一次就是一次绘制，所以每次都要清 bottom。清零前先等这条命令流上的上一次
       * 绘制运行完（含 rast 的 IDVS 还在读 heap 上的索引缓冲），否则会抹掉上一次的块。
       * 直接绘制的块在命令缓冲内存里，用不到这次清零。 */
      if (dynamic) {
         struct panvk_cs_state *cs_state =
            &cmdbuf->state.cs[PANVK_SUBQUEUE_VERTEX_TILER];

         cs_state->gs_compute_unsynced = true;
         panvk_per_arch(cmd_gs_compute_barrier)(cmdbuf);
      }

      result = panvk_per_arch(cmd_init_poly_heap)(cmdbuf, dynamic);
      if (result != VK_SUCCESS) {
         gs_skip(cmdbuf, draw, PANVK_GS_SKIP_HEAP_INIT, gs, (uint32_t)result);
         return false;
      }
   }

   return gs_launch_chain_segments(cmdbuf, gs, sw_vs, draw, addrs, tes);
}

/* 几何链从动态 setup 起的各段：setup 内核从绘制命令（细分接几何着色器时是细分
 * 前缀和写的输出绘制参数，间接绘制是命令副本或展开结果）取数量，把两个参数缓冲
 * 改成几何链的取法并写两个工作组数；随后发软件顶点着色器（细分接几何着色器时是
 * 域着色器的软件变体）、count、前缀和、pre-GS 与主 GS。细分链在这里之前已经发完
 * （直接绘制在 cmd_gs_launch_chain 里、间接绘制在细分派发链里），heap 不再清。
 * tes 非 NULL 表示几何链吃细分器的输出。
 */
static bool
gs_launch_chain_segments(struct panvk_cmd_buffer *cmdbuf,
                         const struct panvk_shader *gs,
                         const struct panvk_shader *sw_vs,
                         const struct panvk_draw_info *draw,
                         const struct panvk_gs_draw_addrs *addrs,
                         const struct panvk_shader *tes)
{
   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf,
                                          PANVK_SUBQUEUE_VERTEX_TILER);
   const struct poly_gs_info *gsi = &gs->gs_info;
   const bool tess_input = tes != NULL;
   const struct panvk_shader_variant *main =
      panvk_shader_gs_variant(gs, PANVK_GS_VARIANT_MAIN);
   const struct panvk_shader_variant *count =
      panvk_shader_gs_variant(gs, PANVK_GS_VARIANT_COUNT);
   const struct panvk_shader_variant *pre =
      panvk_shader_gs_variant(gs, PANVK_GS_VARIANT_PRE);
   /* 细分接几何着色器时几何链的第一段是域着色器的软件变体：它读细分器写的
    * u32 索引与补丁坐标，把每个域点的输出写进 GS 的输入缓冲。 */
   const struct panvk_shader_variant *sw =
      tess_input ? panvk_shader_tes_variant(tes, PANVK_TES_VARIANT_SW)
                 : panvk_shader_vs_variant(sw_vs, PANVK_VS_VARIANT_SW);
   const uint64_t res_table = cmdbuf->state.gfx.gs.desc.res_table;
   const bool dynamic = addrs->dynamic;
   const unsigned one_wg[3] = {1, 1, 1};
   const unsigned gs_wg[3] = {PANVK_POLY_WG_SIZE, 1, 1};
   const unsigned one_grid[3] = {1, 1, 1};
   VkResult result;

   if (dynamic) {
      /* 线框画图元重启的索引带：展开内核另存每个图元的对调标志，多边形模式
       * 几何着色器按它把线带换回应用的顶点序。条件与填图形 sysval 的一方
       * （panvk_vX_cmd_draw.c 的 polygon_mode_restart.swapped_flags）是同一个
       * 函数、同一组输入。只有内部多边形模式几何着色器读这些标志，应用几何
       * 着色器的变体（is_passthrough 为假）的输入是应用的几何着色器读的。 */
      const bool swapped_flags = panvk_polygon_mode_swapped_flags(
         gs->is_polygon_mode && gs->is_passthrough,
         cmdbuf->vk.dynamic_graphics_state.rs.polygon_mode ==
            VK_POLYGON_MODE_LINE,
         addrs->restart, addrs->unroll_prim);

      /* 细分接几何着色器时输入量在 GPU 上（索引数由细分前缀和写），CPU 算不出
       * 上界；setup 内核分配失败时把这次绘制的网格与数量清零，不 abort。 */
      if (!tess_input &&
          !gs_heap_bound_ok(cmdbuf, draw, gsi, addrs->input_prim,
                            addrs->unroll_prim, addrs->index_size_B,
                            swapped_flags, sw->info.outputs_written))
         return false;

      struct panvk_precomp_ctx precomp = panvk_per_arch(precomp_vt)(cmdbuf);

      /* 图元重启：先把索引展开成不带重启的列表。展开后的绘制命令是 setup 内核
       * 的输入，索引缓冲在 heap 里，偏移由展开内核写在绘制命令里。 */
      if (addrs->restart) {
         struct panlib_gs_unroll_restart_args unroll = {
            .heap = addrs->heap,
            .index_buffer = addrs->index_buffer,
            .in_draw = addrs->unroll_in_draw,
            .out_draw = addrs->unroll_out_draw,
            .restart_index = addrs->restart_index,
            .index_buffer_size_el = addrs->index_buffer_range_el,
            .index_size_log2 = util_logbase2(addrs->index_size_B),
            .flatshade_first =
               cmdbuf->vk.dynamic_graphics_state.rs.provoking_vertex ==
               VK_PROVOKING_VERTEX_MODE_FIRST_VERTEX_EXT,
            .mode = addrs->unroll_prim,
            .swapped_flags = swapped_flags,
         };

         /* 图元重启前先把应用的索引展开：间接执行改索引缓冲时，这一条命令的地址与
          * 元素数按本条命令补，登记见 csf/panvk_istat.h。 */
         panvk_istat_precomp_ib_begin(
            &precomp.cmdbuf->state.istat,
            offsetof(struct panlib_gs_unroll_restart_args, index_buffer),
            offsetof(struct panlib_gs_unroll_restart_args,
                     index_buffer_size_el));

         panlib_gs_unroll_restart_struct(&precomp, panlib_1d(1),
                                         PANLIB_BARRIER_NONE, unroll);
      }

      struct panvk_gs_setup_args args;
      struct panvk_gs_indirect_setup setup = {
         .index_buffer =
            addrs->restart ? addrs->heap_base : addrs->index_buffer,
         .draw = addrs->restart ? addrs->unroll_out_draw
                                : addrs->unroll_in_draw,
         .vp = addrs->vertex_params,
         .p = addrs->geometry_params,
         .heap = addrs->heap,
         .vs_wg_count = addrs->vs_wg_count,
         .gs_wg_count = addrs->gs_wg_count,
         .vs_outputs = sw->info.outputs_written,
         .index_size_B = addrs->index_size_B,
         .index_buffer_range_el =
            addrs->restart
               ? PANVK_POLY_HEAP_SIZE / addrs->index_size_B
               : addrs->index_buffer_range_el,
         .prim = addrs->input_prim,
         .is_prefix_summing = gsi->prefix_sum,
         .max_indices = gsi->max_indices,
         .shape = gsi->shape,
         .verts_per_patch = addrs->verts_per_patch,
      };

      panvk_gs_fill_setup_args(&args, &setup);

      /* 驱动这一侧的结构与预编译头里的内核入参逐字段相同，复制后按内核对齐。
       * 大小相同还不够：字段次序换了大小可以不变，偏移却全错。预编译头的结构是
       * PACKED，驱动这一侧末尾有 4 字节对齐填充，所以比的是
       * PANVK_GS_SETUP_ARGS_SIZE，推常量也只拷这么多。 */
      static_assert(PANVK_GS_SETUP_ARGS_SIZE ==
                       sizeof(struct panlib_gs_setup_indirect_args),
                    "setup 内核入参大小不同");
#define PANVK_GS_CHECK_SETUP_FIELD(field)                                     \
   static_assert(offsetof(struct panvk_gs_setup_args, field) ==               \
                    offsetof(struct panlib_gs_setup_indirect_args, field),    \
                 "setup 内核入参的字段偏移不同：" #field)
      PANVK_GS_CHECK_SETUP_FIELD(index_buffer);
      PANVK_GS_CHECK_SETUP_FIELD(draw);
      PANVK_GS_CHECK_SETUP_FIELD(vp);
      PANVK_GS_CHECK_SETUP_FIELD(p);
      PANVK_GS_CHECK_SETUP_FIELD(heap);
      PANVK_GS_CHECK_SETUP_FIELD(vs_wg_count);
      PANVK_GS_CHECK_SETUP_FIELD(gs_wg_count);
      PANVK_GS_CHECK_SETUP_FIELD(vs_outputs);
      PANVK_GS_CHECK_SETUP_FIELD(index_size_B);
      PANVK_GS_CHECK_SETUP_FIELD(index_buffer_range_el);
      PANVK_GS_CHECK_SETUP_FIELD(prim);
      PANVK_GS_CHECK_SETUP_FIELD(is_prefix_summing);
      PANVK_GS_CHECK_SETUP_FIELD(max_indices);
      PANVK_GS_CHECK_SETUP_FIELD(shape);
      PANVK_GS_CHECK_SETUP_FIELD(verts_per_patch);
#undef PANVK_GS_CHECK_SETUP_FIELD

      /* rk3588gpu-win：setup 内核在本文件里手工派发，不再走 precomp
       * 宏：入参的 index_buffer 在图元重启与细分接几何链时是执行队列堆的起点，
       * 录制期不知道命令缓冲会在哪条队列上执行，派发前由命令流从子队列上下文
       * 补写（写法与本函数后面软件顶点着色器推常量的起始顶点补丁、
       * csf/panvk_vX_cmd_precomp.c 的 num_workgroups 补丁相同）。其余入参都在
       * 录制期定死：heap 是本命令缓冲的堆描述符单元（base 由清零命令流从上下文
       * 补写），draw/vp/p 与两个工作组数是命令缓冲内存。FAU 块的排布（sysvals
       * 在前、内核入参随后）与派发链路照 precomp 的 dispatch_precomp，派发本身
       * 用本文件的 cmd_gs_launch_compute（它先补计算屏障，条件渲染与追踪的包装
       * 也在里面）。 */
      struct panvk_device *setup_dev = to_panvk_device(cmdbuf->vk.base.device);
      const struct panvk_shader_variant *setup_var =
         panvk_per_arch(precomp_cache_get)(setup_dev->precomp_cache,
                                           PANLIB_GS_SETUP_INDIRECT);
      assert(setup_var);

      const uint32_t setup_fau_size =
         BIFROST_PRECOMPILED_KERNEL_SYSVALS_SIZE + PANVK_GS_SETUP_ARGS_SIZE;
      struct pan_ptr setup_fau =
         panvk_cmd_alloc_dev_mem(cmdbuf, desc, setup_fau_size, 16);
      assert(setup_fau.gpu);

      const struct bifrost_precompiled_kernel_sysvals setup_sysvals = {
         .num_workgroups = {1, 1, 1},
         .printf_buffer_address = setup_dev->printf.bo->addr.dev,
      };

      bifrost_precompiled_kernel_prepare_push_uniforms(
         setup_fau.cpu, &args, PANVK_GS_SETUP_ARGS_SIZE, &setup_sysvals);

      if (addrs->restart || tess_input) {
         struct cs_builder *b = get_vt_builder(cmdbuf);
         struct cs_index fau_addr = cs_scratch_reg64(b, 0);
         struct cs_index heap_base = cs_scratch_reg64(b, 2);

         cs_move64_to(b, fau_addr,
                      setup_fau.gpu + BIFROST_PRECOMPILED_KERNEL_SYSVALS_SIZE);
         cs_load64_to(b, heap_base, cs_subqueue_ctx_reg(b),
                      offsetof(struct panvk_cs_subqueue_context,
                               poly_heap_buffer));
         cs_store64(b, heap_base, fau_addr,
                    offsetof(struct panvk_gs_setup_args, index_buffer));
         cs_flush_stores(b);
      } else if (panvk_istat_ib_patch_needed(&cmdbuf->state.istat)) {
         /* 间接执行改索引缓冲时，setup 内核的入参里索引缓冲的地址与元素数取自本条
          * 命令：块地址用 0 号（64 位，命令地址读过之后这个寄存器改存块地址），
          * 载入的缓冲地址用 2 号（64 位），字节数与商用 4 号、右移的暂存用 5 号。
          * 四个寄存器在这一处不承载别的值。 */
         struct cs_builder *b = get_vt_builder(cmdbuf);

         panvk_istat_emit_ib_block(
            b, &cmdbuf->state.istat,
            setup_fau.gpu + BIFROST_PRECOMPILED_KERNEL_SYSVALS_SIZE,
            offsetof(struct panvk_gs_setup_args, index_buffer),
            offsetof(struct panvk_gs_setup_args, index_buffer_range_el),
            cs_scratch_reg64(b, 0), cs_scratch_reg64(b, 2),
            cs_scratch_reg32(b, 4), cs_scratch_reg32(b, 5));
      }

      const unsigned setup_wg[3] = {
         setup_var->cs.local_size.x,
         setup_var->cs.local_size.y,
         setup_var->cs.local_size.z,
      };

      panvk_per_arch(cmd_gs_launch_compute)(
         cmdbuf, setup_var, panvk_priv_mem_dev_addr(setup_var->spd), 0,
         setup_fau.gpu,
         DIV_ROUND_UP(setup_fau_size, 8), false, 0, setup_wg, one_grid, 0);
   }

   /* 1. 软件顶点着色器。有几何着色器时顶点资源表给了 rast 用四段共用的那张，
    * 软件变体按自己的集合掩码另建一份；驱动集用 prepare_vs 为它备的那份（逐实例
    * 属性按顶点号取，见 panvk_cmd_gs_params.h 的 panvk_instance_attrib_get）。
    * 推常量里有本绘制的参数缓冲地址，每绘制重打一次，地址存在 vs.push_uniforms。
    * GLOBAL_ATTRIBUTE_OFFSET 填 0：顶点号已经在 NIR 里加过起始顶点。
    *
    * 细分接几何着色器时这一段是域着色器的软件变体：驱动集与推常量取细分那条路
    * 备的那一份（prepare_tess 每绘制重打包），资源表按域着色器的集合掩码另建。
    * 它读 poly_tess_params，写与细分软件顶点着色器共用的 poly_vertex_params。
    */
   struct panvk_shader_desc_state sw_desc =
      tess_input ? cmdbuf->state.gfx.tes.desc : cmdbuf->state.gfx.vs.sw_desc;

   /* 绑了几何着色器的绘制在 prepare_draw 里一定生成过这一份；万一没有，退回硬件
    * 顶点阶段那一份（逐实例属性的取法不变）。 */
   if (sw_desc.driver_set.dev_addr == 0) {
      const struct panvk_shader_desc_state *fallback =
         tess_input ? &cmdbuf->state.gfx.tes.desc
                    : &cmdbuf->state.gfx.vs.desc;

      sw_desc.driver_set.dev_addr = fallback->driver_set.dev_addr;
      sw_desc.driver_set.size = fallback->driver_set.size;
   }

   result = panvk_per_arch(cmd_prepare_shader_res_table)(
      cmdbuf, &cmdbuf->state.gfx.desc_state, sw, &sw_desc, 1);
   if (result != VK_SUCCESS)
      return false;

   gfx_state_set_dirty(cmdbuf, VS_PUSH_UNIFORMS);
   result = panvk_per_arch(cmd_prepare_push_uniforms)(cmdbuf, sw, 1);
   if (result != VK_SUCCESS)
      return false;

   const uint64_t sw_push_uniforms =
      tess_input
         ? cmdbuf->state.gfx.tes.push_uniforms[PANVK_TES_VARIANT_SW]
         : cmdbuf->state.gfx.vs.push_uniforms;

   /* rk3588gpu-win：间接绘制把起始顶点补进软件顶点着色器的推常量：带
    * 索引时是 vertexOffset，不带索引时是 firstVertex。软件顶点着色器的顶点号 =
    * 索引缓冲第 x 项（不带索引时是 x）+ 起始顶点，起始顶点是推常量
    * vs.first_vertex，间接绘制时 CPU 不知道、按 0 打包；setup 内核又不读命令的
    * 这个字（poly 的约定见 panvk_cmd_gs_params.h）。在发软件顶点着色器之前从命令
    * 缓冲内存里的命令副本把那一字装出来、写进推常量：副本由命令流在进派发链之前
    * 拷好，这条 store 也在同一条命令流里先于读它的 RUN_COMPUTE。写法照非几何路径
    * （用 IDVS 的 VERTEX_OFFSET 补 FAU，见 csf/panvk_vX_cmd_draw.c 的间接绘制
    * 循环）。直接绘制不补，理由见纯函数的注释。 */
   const int vertex_base_word =
      panvk_gs_sw_vs_vertex_base_word(addrs->indirect, addrs->index_size_B);

   /* rk3588gpu-win：间接绘制把 firstInstance 补进各段推常量里的 vs.base_instance。
    * 实例号（gl_InstanceIndex）是「从 0 数的实例号 + vs.base_instance」（见
    * nir_lower_system_values 与 panvk_vX_shader.c 的 sysval 表）；从 0 数的实例号
    * 在软件顶点着色器里是网格 y + vs_sw.instance_base，在几何各段里是 poly 的全局
    * 调用号 y，rast 段是硬件 IDVS 的实例号，四段都由 nir_lower_system_values 另加
    * vs.base_instance。直接绘制由 CPU 按 draw->instance.base 打包，间接绘制 CPU
    * 不知道、按 0 打包，于是同一次间接绘制里 firstInstance 不为 0 的命令整条链都按 0
    * 取。与上面的起始顶点一样，从命令缓冲内存里的命令副本把这一字装出来、写进各段
    * 的推常量；命令副本由命令流在进派发链之前拷好，这条 store 也在同一条命令流里
    * 先于读它的各次 RUN_COMPUTE。只有读到这个 sysval 的段才写。
    *
    * 细分接几何着色器时命令副本是细分前缀和写的输出绘制参数，后两个字固定写 0，
    * 这条路径仍按 0 取（见 design.md 的限制一节）。 */
   const int first_instance_word =
      panvk_gs_indirect_first_instance_word(addrs->indirect, addrs->index_size_B);

   if (first_instance_word >= 0) {
      const struct panvk_shader_variant *rast =
         panvk_shader_gs_variant(gs, PANVK_GS_VARIANT_RAST);
      const struct panvk_shader_variant *segs[] = {sw, count, pre, main, rast};
      const uint64_t push_addrs[] = {
         sw_push_uniforms,
         cmdbuf->state.gfx.gs.push_uniforms[PANVK_GS_VARIANT_COUNT],
         cmdbuf->state.gfx.gs.push_uniforms[PANVK_GS_VARIANT_PRE],
         cmdbuf->state.gfx.gs.push_uniforms[PANVK_GS_VARIANT_MAIN],
         cmdbuf->state.gfx.gs.push_uniforms[PANVK_GS_VARIANT_RAST],
      };
      unsigned nseg = 0;

      for (unsigned i = 0; i < ARRAY_SIZE(segs); i++) {
         if (shader_uses_sysval(segs[i], graphics, vs.base_instance))
            nseg++;
      }

      if (nseg != 0) {
         struct cs_builder *b = get_vt_builder(cmdbuf);
         struct cs_index cmd_addr = cs_scratch_reg64(b, 0);
         struct cs_index first_instance = cs_scratch_reg32(b, 2);
         struct cs_index fau_addr = cs_scratch_reg64(b, 4);

         cs_move64_to(b, cmd_addr, addrs->unroll_in_draw);
         cs_load32_to(b, first_instance, cmd_addr, first_instance_word * 4);
         cs_flush_loads(b);

         for (unsigned i = 0; i < ARRAY_SIZE(segs); i++) {
            if (!shader_uses_sysval(segs[i], graphics, vs.base_instance))
               continue;

            cs_move64_to(b, fau_addr, push_addrs[i]);
            cs_store32(b, first_instance, fau_addr,
                       shader_remapped_sysval_offset(
                          segs[i], sysval_offset(graphics, vs.base_instance)));
         }

         cs_flush_stores(b);
      }
   }

   if (vertex_base_word >= 0 &&
       shader_uses_sysval(sw, graphics, vs.first_vertex)) {
      struct cs_builder *b = get_vt_builder(cmdbuf);
      struct cs_index cmd_addr = cs_scratch_reg64(b, 0);
      struct cs_index vertex_base = cs_scratch_reg32(b, 2);
      struct cs_index fau_addr = cs_scratch_reg64(b, 4);

      cs_move64_to(b, cmd_addr, addrs->unroll_in_draw);
      cs_load32_to(b, vertex_base, cmd_addr, vertex_base_word * 4);
      cs_flush_loads(b);
      cs_move64_to(b, fau_addr, sw_push_uniforms);
      cs_store32(b, vertex_base, fau_addr,
                 shader_remapped_sysval_offset(
                    sw, sysval_offset(graphics, vs.first_vertex)));
      cs_flush_stores(b);
   }

   if (dynamic) {
      /* 网格由 setup 内核写在 GPU 内存里（细分接几何着色器时是域着色器软件变体
       * 的网格），只派发一次。 */
      panvk_per_arch(cmd_gs_launch_compute)(
         cmdbuf, sw, panvk_priv_mem_dev_addr(sw->spd), sw_desc.res_table,
         sw_push_uniforms, sw->fau.total_count, true, 0, one_wg, one_grid,
         addrs->vs_wg_count);
   } else if (!cmd_launch_sw_vs(cmdbuf, sw, sw_desc.res_table, draw)) {
      return false;
   }

   /* 2. 流输出要 count 与前缀和；几何统计与有几何着色器时的裁剪统计由 pre-GS
    * 累加。两个都不用时不发这三段，主 GS 直接运行。
    *
    * rk3588gpu-win：内部直通几何着色器不算应用 GS，几何统计不累加（照
    * hk 的 api_gs）：只打开了几何两项时不发 count 与 pre-GS。带流输出时仍要发，
    * 为的是截断与推进流输出偏移。直通 GS 下启用裁剪两项时也要发：有 GS 时输入装配
    * 的内核不再数裁剪两项，它们只能由 pre-GS 按输出图元数写。这时 sysval 的 api_gs
    * 为 0，pre-GS 里几何两项的地址是汇点，裁剪两项仍然写。
    */
   const uint32_t gs_stat_bits =
      VK_QUERY_PIPELINE_STATISTIC_GEOMETRY_SHADER_INVOCATIONS_BIT |
      VK_QUERY_PIPELINE_STATISTIC_GEOMETRY_SHADER_PRIMITIVES_BIT |
      VK_QUERY_PIPELINE_STATISTIC_CLIPPING_INVOCATIONS_BIT |
      VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT;
   const uint32_t clip_stat_bits =
      VK_QUERY_PIPELINE_STATISTIC_CLIPPING_INVOCATIONS_BIT |
      VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT;
   const VkQueryPipelineStatisticFlags stat_bits =
      cmdbuf->state.gfx.sysvals.stat_query.flags;
   const bool gs_stats = !gs->is_passthrough && (stat_bits & gs_stat_bits);
   const bool clip_stats = gs->is_passthrough && (stat_bits & clip_stat_bits);
   const unsigned prims_per_instance =
      dynamic ? 0 : addrs->input_primitives / draw->instance.count;
   /* 与软件顶点着色器同一折法：实例数超过 65535 时放到 y、z 两维。计数段与主段
    * 按同一算式还原实例号，并挡掉最后一层多出来的工作组。 */
   unsigned gs_grid[3] = {0, 0, 0};
   if (!dynamic) {
      poly_wg_fold_y(DIV_ROUND_UP(prims_per_instance, PANVK_POLY_WG_SIZE),
                     draw->instance.count, gs_grid);
   }

   if (panvk_gs_count_needed(
          gsi->xfb, gs_stats, clip_stats,
          panvk_per_arch(cmd_prims_generated_source)(cmdbuf))) {
      /* count：数量固定时 poly 编出空二进制，cmd_gs_launch_compute 不派发。 */
      panvk_per_arch(cmd_gs_launch_compute)(
         cmdbuf, count, panvk_priv_mem_dev_addr(count->spd), res_table,
         cmdbuf->state.gfx.gs.push_uniforms[PANVK_GS_VARIANT_COUNT],
         count->fau.total_count, false, 0, gs_wg, gs_grid,
         dynamic ? addrs->gs_wg_count : 0);

      /* 前缀和：预编译程序，每个 count 字一个工作组，就地把数量改成前缀和。 */
      if (gsi->prefix_sum) {
         struct panvk_precomp_ctx precomp = panvk_per_arch(precomp_vt)(cmdbuf);

         panlib_gs_prefix_sum(&precomp, panlib_1d(gsi->count_words),
                              PANLIB_BARRIER_NONE, addrs->geometry_params);
      }

      /* pre-GS：推进流输出偏移、累加统计。只运行一个线程，网格是常数。 */
      panvk_per_arch(cmd_gs_launch_compute)(
         cmdbuf, pre, panvk_priv_mem_dev_addr(pre->spd), res_table,
         cmdbuf->state.gfx.gs.push_uniforms[PANVK_GS_VARIANT_PRE],
         pre->fau.total_count, false, 0, one_wg, one_grid, 0);

      /* 没有前缀和的 count 段往命令缓冲内存里的同一个计数上原子累加。带计数的
       * 间接绘制把这条链录在循环里、每次绘制都执行一遍：pre-GS 读完之后把计数清
       * 零，下一次绘制才从 0 数起，否则几何图元数与生成的图元数都会带上前面各次
       * 绘制的和。 */
      if (dynamic && addrs->count_buffer && !gsi->prefix_sum) {
         struct cs_builder *b = get_vt_builder(cmdbuf);
         struct cs_index addr = cs_scratch_reg64(b, 0);
         struct cs_index zeros = cs_scratch_reg_tuple(b, 2, 4);

         panvk_per_arch(cmd_gs_compute_barrier)(cmdbuf);

         for (unsigned i = 0; i < zeros.size; i++)
            cs_move32_to(b, cs_scratch_reg32(b, 2 + i), 0);

         cs_move64_to(b, addr, addrs->count_buffer);
         cs_store(b, zeros, addr, BITFIELD_MASK(zeros.size), 0);
         cs_flush_stores(b);
      }
   }

   /* 3. 主 GS：动态形状写输出索引缓冲；几何着色器自己的内存写在这一段执行，每次
    * 调用一遍。静态形状且不写内存时是空二进制，不派发。 */
   panvk_per_arch(cmd_gs_launch_compute)(
      cmdbuf, main, panvk_priv_mem_dev_addr(main->spd), res_table,
      cmdbuf->state.gfx.gs.push_uniforms[PANVK_GS_VARIANT_MAIN],
      main->fau.total_count, false, 0, gs_wg, gs_grid,
      dynamic ? addrs->gs_wg_count : 0);

   /* 同一个流上两种查询都开着时，把计数槽里的图元数分到两份报告上。 */
   gs_prims_slots_fanout(cmdbuf, addrs->prims_slots);

   return true;
}

/* 间接细分之后的几何链：细分派发链（cmd_tess_launch_chain_indirect）已由调用方
 * 发完，输出绘制参数（五个字）写在 addrs->tess.out_draws，索引缓冲是 heap 里的
 * u32 索引。几何链的 setup 内核按间接路径从输出绘制参数取数量，第一段是域着色器
 * 的软件变体；次序与直接绘制的细分接几何链相同（照 Asahi 的 hk_draw：细分链的
 * 输出是一笔间接带索引绘制，几何链的 setup 从它取数量）。addrs 由
 * cmd_gs_prepare_gpu_params 的间接分支备好（dynamic 为真、细分的那份地址在
 * addrs->tess）。
 *
 * 返回 false 表示这次绘制到此为止：动态形状的主 GS 编不出二进制（内部程序缺失，
 * 已限次写日志）。
 */
bool
panvk_per_arch(cmd_tess_gs_launch_chain_indirect)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_shader *gs,
   const struct panvk_draw_info *draw, const struct panvk_gs_draw_addrs *addrs)
{
   const struct poly_gs_info *gsi = &gs->gs_info;
   const struct panvk_shader_variant *main =
      panvk_shader_gs_variant(gs, PANVK_GS_VARIANT_MAIN);

   /* 数量在 GPU 上，空绘制由内核把网格清零，这里不判。 */
   if (!panvk_priv_mem_check_alloc(main->spd) &&
       gsi->shape == POLY_GS_SHAPE_DYNAMIC_INDEXED) {
      gs_skip(cmdbuf, draw, PANVK_GS_SKIP_MAIN, gs, 0);
      return false;
   }

   return gs_launch_chain_segments(cmdbuf, gs, NULL, draw, addrs,
                                   cmdbuf->state.gfx.tes.shader);
}

/* 细分器内核的工作组宽度，与 src/panfrost/libpan/tessellation.cl 的
 * PAN_TESS_PATCH_WG_SIZE 相同：一个线程处理一个补丁。按工作组数派发，最后一个
 * 工作组里超过 nr_patches 的线程由内核自己挡掉。
 */
#define PANVK_TESS_PATCH_WG_SIZE 64

/* 发一次细分器。三个域各有一个内核，内部包装 src/poly 的同一个细分器：
 * COUNT 只数每个补丁的索引数，WITH_COUNTS 按前缀和分好的位置生成索引。
 */
static void
tess_launch_tessellator(struct panvk_precomp_ctx *precomp,
                        const struct panvk_tess_draw_addrs *addrs,
                        enum tess_primitive_mode domain,
                        enum poly_tess_mode mode)
{
   const struct panlib_precomp_grid grid =
      panlib_1d(DIV_ROUND_UP(addrs->nr_patches, PANVK_TESS_PATCH_WG_SIZE));

   switch (domain) {
   case TESS_PRIMITIVE_ISOLINES:
      panlib_tess_isoline(precomp, grid, PANLIB_BARRIER_NONE, addrs->params,
                          mode);
      break;
   case TESS_PRIMITIVE_QUADS:
      panlib_tess_quad(precomp, grid, PANLIB_BARRIER_NONE, addrs->params, mode);
      break;
   case TESS_PRIMITIVE_TRIANGLES:
   default:
      panlib_tess_tri(precomp, grid, PANLIB_BARRIER_NONE, addrs->params, mode);
      break;
   }
}

/* 直接绘制的外壳补丁数：补丁数 × 实例数在 CPU 上已经算好（addrs->nr_patches），
 * 命令流里对统计报告做一次 32 位读改写即可，不值得为它加一个内核。地址为 0
 * 表示这一位没启用（或没有活动的统计查询），不发任何指令。
 *
 * 与输入装配的计数同一个做法：写在顶点/分块命令流上，End 的计算屏障等它写完。
 */
static void
tess_increment_tcs_patches(struct panvk_cmd_buffer *cmdbuf, uint64_t addr,
                           uint32_t patches)
{
   if (!addr)
      return;

   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf,
                                          PANVK_SUBQUEUE_VERTEX_TILER);
   struct cs_builder *b = get_vt_builder(cmdbuf);
   struct cs_index addr_reg = cs_scratch_reg64(b, 0);
   struct cs_index value = cs_scratch_reg32(b, 2);

   cs_move64_to(b, addr_reg, addr);
   cs_load32_to(b, value, addr_reg, 0);
   cs_flush_loads(b);
   cs_add32(b, value, value, patches);
   cs_store32(b, value, addr_reg, 0);
   cs_flush_stores(b);
}

/* rk3588gpu-win：RK_VK_TESS_DIAG=2 的细分器输出快照（布局见 panvk_tess_dump.h）。
 * 命令流一次拷 12 个字，用暂存寄存器 4～15；0～1 放源地址，2～3 放快照地址。
 * 只用暂存寄存器，不碰 IDVS 的 0～65 号，后面的 rast 不用重发状态。
 */
#define TESS_DUMP_CHUNK_WORDS 12

static void
tess_dump_copy(struct cs_builder *b, uint64_t src, uint32_t dst_word,
               uint32_t words)
{
   struct cs_index src_reg = cs_scratch_reg64(b, 0);
   struct cs_index dst_reg = cs_scratch_reg64(b, 2);

   cs_move64_to(b, src_reg, src);

   for (uint32_t w = 0; w < words; w += TESS_DUMP_CHUNK_WORDS) {
      uint32_t n = MIN2(TESS_DUMP_CHUNK_WORDS, words - w);
      struct cs_index data = cs_scratch_reg_tuple(b, 4, n);

      cs_load_to(b, data, src_reg, BITFIELD_MASK(n), w * 4);
      cs_store(b, data, dst_reg, BITFIELD_MASK(n), (dst_word + w) * 4);
   }
}

/* rk3588gpu-win：heap 段的快照从执行队列堆的起点拷。每条 GPU 队列各
 * 一块堆，起点录制期不知道，从子队列上下文装载；chunk 的偏移都是立即数。 */
static void
tess_dump_copy_from_ctx(struct cs_builder *b, uint32_t dst_word, uint32_t words)
{
   struct cs_index src_reg = cs_scratch_reg64(b, 0);
   struct cs_index dst_reg = cs_scratch_reg64(b, 2);

   cs_load64_to(b, src_reg, cs_subqueue_ctx_reg(b),
                offsetof(struct panvk_cs_subqueue_context, poly_heap_buffer));

   for (uint32_t w = 0; w < words; w += TESS_DUMP_CHUNK_WORDS) {
      uint32_t n = MIN2(TESS_DUMP_CHUNK_WORDS, words - w);
      struct cs_index data = cs_scratch_reg_tuple(b, 4, n);

      cs_load_to(b, data, src_reg, BITFIELD_MASK(n), w * 4);
      cs_store(b, data, dst_reg, BITFIELD_MASK(n), (dst_word + w) * 4);
   }
}

/* 细分器 WITH_COUNTS 之后、rast 之前拷一份快照。先等计算写完并清缓存（与段间
 * 屏障相同），拷完再清一次 L2，命令缓冲重置时 CPU 能从命令缓冲内存里读到。每个
 * 命令缓冲最多留 PANVK_TESS_DUMP_MAX_RECS 份；进程内前 16 次、之后每 1024 次拷
 * 一次，与 tess diag 行同一规则。
 *
 * 六段来源由 panvk_tess_dump_copy_plan 按地址算出。缺任何一段（地址为 0）时一段
 * 拷贝都不发，只写一行跳过的原因：细分接几何着色器时调用方要整份带过来，漏带时
 * 按 0 去拷会让 GPU 在地址 0 缺页，连画面一起丢掉。
 */
static void
tess_dump_emit(struct panvk_cmd_buffer *cmdbuf,
               const struct panvk_tess_draw_addrs *addrs,
               enum tess_primitive_mode mode)
{
   static unsigned counter;

   if (panvk_tls_env()->tess_diag < 2 ||
       cmdbuf->tess_dump.count >= ARRAY_SIZE(cmdbuf->tess_dump.recs))
      return;

   unsigned n = p_atomic_inc_return(&counter);
   if (n > 16 && (n % 1024) != 0)
      return;

   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf,
                                          PANVK_SUBQUEUE_VERTEX_TILER);
   const struct panvk_tess_dump_sources sources = {
      .heap_desc = addrs->heap,
      .out_draws = addrs->out_draws,
      .counts = addrs->counts,
      .coord_allocs = addrs->coord_allocs,
      .params = addrs->params,
      /* rk3588gpu-win：heap 起点在执行时从子队列上下文装载（每条
       * GPU 队列各一块堆），录制期不知道；给非零哨兵让齐全性检查通过，heap 段
       * 那一份拷贝的源地址在发的时候替换成上下文装载的值。 */
      .heap_base = 1,
      .nr_patches = addrs->nr_patches,
   };
   struct panvk_tess_dump_copy copies[PANVK_TESS_DUMP_COPY_KIND_COUNT];
   const char *missing;

   if (!panvk_tess_dump_copy_plan(&sources, copies, &missing)) {
      mesa_logw("panvk: tess dump #%u on command buffer %p skipped: the %s "
                "address is 0, so this draw has nothing to copy (the tess "
                "chain addresses were not all passed to the chain)",
                n, (void *)cmdbuf, missing);
      return;
   }

   const uint32_t bytes = PANVK_TESS_DUMP_WORDS * sizeof(uint32_t);
   struct pan_ptr snap = panvk_cmd_alloc_dev_mem(cmdbuf, desc, bytes, 16);
   if (!snap.gpu) {
      mesa_logw("panvk: tess dump #%u on command buffer %p skipped: no "
                "command buffer memory for %u bytes",
                n, (void *)cmdbuf, bytes);
      return;
   }

   uint32_t *cpu = snap.cpu;
   for (uint32_t i = 0; i < PANVK_TESS_DUMP_WORDS; i++)
      cpu[i] = PANVK_TESS_DUMP_UNWRITTEN;

   struct cs_builder *b = get_vt_builder(cmdbuf);

   cmdbuf->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].gs_compute_unsynced = true;
   panvk_per_arch(cmd_gs_compute_barrier)(cmdbuf);

   cs_move64_to(b, cs_scratch_reg64(b, 2), snap.gpu);

   for (unsigned k = 0; k < PANVK_TESS_DUMP_COPY_KIND_COUNT; k++) {
      if (k == PANVK_TESS_DUMP_COPY_HEAP)
         tess_dump_copy_from_ctx(b, copies[k].dst_word, copies[k].words);
      else
         tess_dump_copy(b, copies[k].src, copies[k].dst_word, copies[k].words);
   }

   cs_flush_stores(b);

   struct cs_index flush_id = cs_scratch_reg32(b, 0);
   cs_move32_to(b, flush_id, 0);
   cs_flush_caches(b, MALI_CS_FLUSH_MODE_CLEAN, MALI_CS_FLUSH_MODE_CLEAN,
                   MALI_CS_OTHER_FLUSH_MODE_NONE, flush_id,
                   cs_defer(SB_IMM_MASK, SB_ID(IMM_FLUSH)));
   cs_wait_slot(b, SB_ID(IMM_FLUSH));

   cmdbuf->tess_dump.recs[cmdbuf->tess_dump.count++] =
      (struct panvk_tess_dump_rec){
         .cpu = cpu,
         .coord_allocs = addrs->coord_allocs,
         .params = addrs->params,
         .coord_words = copies[PANVK_TESS_DUMP_COPY_COORD_ALLOCS].words,
         .seq = n,
         .nr_patches = addrs->nr_patches,
         .domain = mode,
      };
}

static const char *
tess_dump_domain_name(uint32_t domain)
{
   switch (domain) {
   case TESS_PRIMITIVE_TRIANGLES:
      return "triangle";
   case TESS_PRIMITIVE_QUADS:
      return "quad";
   case TESS_PRIMITIVE_ISOLINES:
      return "isoline";
   default:
      return "unknown";
   }
}

/* 往 line 里追加一段，满了就截断，不越界 */
static void
tess_dump_append(char *line, size_t size, size_t *len, const char *fmt, ...)
   PRINTFLIKE(4, 5);

static void
tess_dump_append(char *line, size_t size, size_t *len, const char *fmt, ...)
{
   if (*len >= size)
      return;

   va_list ap;
   va_start(ap, fmt);
   int w = vsnprintf(line + *len, size - *len, fmt, ap);
   va_end(ap);

   if (w > 0)
      *len = MIN2(*len + (size_t)w, size);
}

/* 一份快照写成几行：头一行是 heap 描述符、输出绘制参数、计数、坐标分配表与
 * poly_tess_params 的 heap 字段；之后是索引（每行 16 个）、0 号补丁的域点（每行
 * 8 个，按 1/65536 换成小数），以及第一个索引对应的读坐标地址（域着色器读坐标的
 * 地址，页错误时与内核日志对照）。索引指向快照以外的补丁或域点时另写一行，最多
 * 4 行。
 */
static void
tess_dump_print(const struct panvk_cmd_buffer *cmdbuf,
                const struct panvk_tess_dump_rec *rec)
{
   const uint32_t *s = rec->cpu;
   const uint32_t count_words = MIN2(rec->nr_patches, PANVK_TESS_DUMP_PATCHES);
   char line[768];
   size_t len = 0;

   if (panvk_tess_dump_unwritten(s, PANVK_TESS_DUMP_HEAP_DESC, 9) == 9) {
      mesa_logi("panvk: tess dump #%u: command buffer %p: the snapshot was "
                "never written; the command stream stopped before the copy",
                rec->seq, (const void *)cmdbuf);
      return;
   }

   const uint64_t heap_base =
      ((uint64_t)s[PANVK_TESS_DUMP_HEAP_DESC + 1] << 32) |
      s[PANVK_TESS_DUMP_HEAP_DESC];
   const uint32_t *draw = s + PANVK_TESS_DUMP_OUT_DRAW;
   const uint32_t *params = s + PANVK_TESS_DUMP_PARAMS;

   tess_dump_append(line, sizeof(line), &len,
                    "panvk: tess dump #%u: command buffer %p, %s domain, %u "
                    "patch(es), poly_tess_params 0x%" PRIx64 " (heap field 0x%08x"
                    "%08x): heap base 0x%" PRIx64 " bottom %u size %u; output "
                    "draw {%u, %u, %u, %u, %u}; counts {",
                    rec->seq, (const void *)cmdbuf,
                    tess_dump_domain_name(rec->domain), rec->nr_patches,
                    rec->params, params[1], params[0], heap_base,
                    s[PANVK_TESS_DUMP_HEAP_DESC + 2],
                    s[PANVK_TESS_DUMP_HEAP_DESC + 3], draw[0], draw[1],
                    draw[2], draw[3], draw[4]);
   for (uint32_t p = 0; p < count_words; p++)
      tess_dump_append(line, sizeof(line), &len, "%s%u", p ? ", " : "",
                       s[PANVK_TESS_DUMP_COUNTS + p]);
   tess_dump_append(line, sizeof(line), &len,
                    "}; coordinate allocations (%u word(s) from the table "
                    "head) {",
                    rec->coord_words);
   for (uint32_t p = 0; p < rec->coord_words; p++)
      tess_dump_append(line, sizeof(line), &len, "%s0x%x", p ? ", " : "",
                       s[PANVK_TESS_DUMP_COORD_ALLOCS + p]);
   tess_dump_append(line, sizeof(line), &len, "}");
   mesa_logi("%s", line);

   /* 索引数是 GPU 写的，可能是坏值：只列快照里有的、最多 256 个 */
   const uint32_t count = draw[0];
   const uint32_t start = draw[2];
   const uint32_t available =
      start < PANVK_TESS_DUMP_HEAP_WORDS ? PANVK_TESS_DUMP_HEAP_WORDS - start
                                         : 0;
   const uint32_t listed = MIN3(count, available, 256u);
   uint32_t outside = 0, max_vertex = 0;
   bool any_patch0 = false;

   if (listed < count) {
      mesa_logi("panvk: tess dump #%u: listing %u of %u indices (first index "
                "%u, the snapshot holds heap words 0-%u)",
                rec->seq, listed, count, start,
                PANVK_TESS_DUMP_HEAP_WORDS - 1);
   }

   for (uint32_t i = 0; i < listed; i += 16) {
      len = 0;
      uint32_t end = MIN2(i + 16, listed);

      tess_dump_append(line, sizeof(line), &len,
                       "panvk: tess dump #%u: indices %u-%u of %u:", rec->seq,
                       i, end - 1, count);
      for (uint32_t k = i; k < end; k++) {
         struct panvk_tess_dump_vertex v;

         panvk_tess_dump_vertex(rec, k, &v);
         tess_dump_append(line, sizeof(line), &len, " %u", v.index);

         if (v.has_alloc && v.patch == 0) {
            any_patch0 = true;
            max_vertex = MAX2(max_vertex, v.vertex);
         }

         if (v.has_point || outside >= 4)
            continue;

         outside++;
         if (v.has_alloc) {
            mesa_logi("panvk: tess dump #%u: index %u = 0x%x (patch %u, "
                      "vertex %u) reads its domain point at 0x%" PRIx64
                      " (coordinate allocation 0x%x), outside the snapshot",
                      rec->seq, k, v.index, v.patch, v.vertex,
                      panvk_tess_coord_addr(heap_base, v.coord_el - v.vertex,
                                            v.vertex),
                      v.coord_el - v.vertex);
         } else {
            mesa_logi("panvk: tess dump #%u: index %u = 0x%x (patch %u, "
                      "vertex %u) reads its coordinate allocation at 0x%" PRIx64
                      ", outside the snapshot",
                      rec->seq, k, v.index, v.patch, v.vertex,
                      rec->coord_allocs + (uint64_t)v.patch * 4);
         }
      }
      mesa_logi("%s", line);
   }

   if (listed > 0) {
      struct panvk_tess_dump_vertex v;

      if (panvk_tess_dump_vertex(rec, 0, &v) && v.has_alloc) {
         mesa_logi("panvk: tess dump #%u: index 0 reads its domain point at "
                   "0x%" PRIx64,
                   rec->seq,
                   panvk_tess_coord_addr(heap_base, v.coord_el - v.vertex,
                                         v.vertex));
      }
   }

   if (!any_patch0)
      return;

   /* 0 号补丁被索引引用到的域点，最多 64 个（级别 6 的四边形域是 49 个） */
   uint32_t first = 0;
   panvk_tess_dump_coord_alloc(rec, 0, &first);
   const uint32_t points = MIN2(max_vertex + 1, 64u);
   for (uint32_t i = 0; i < points; i += 8) {
      len = 0;
      uint32_t end = MIN2(i + 8, points);

      tess_dump_append(line, sizeof(line), &len,
                       "panvk: tess dump #%u: patch 0 domain points %u-%u "
                       "(heap element %u + vertex):",
                       rec->seq, i, end - 1, first);
      for (uint32_t k = i; k < end; k++) {
         uint64_t w = ((uint64_t)first + k) * 2;

         if (w + 1 >= PANVK_TESS_DUMP_HEAP_WORDS) {
            tess_dump_append(line, sizeof(line), &len, " (outside)");
            continue;
         }

         const uint32_t *heap = s + PANVK_TESS_DUMP_HEAP;
         tess_dump_append(line, sizeof(line), &len, " (%.4f,%.4f)",
                          heap[w] / 65536.0, heap[w + 1] / 65536.0);
      }
      mesa_logi("%s", line);
   }
}

void
panvk_per_arch(cmd_tess_dump_flush)(struct panvk_cmd_buffer *cmdbuf)
{
   for (unsigned r = 0; r < cmdbuf->tess_dump.count; r++)
      tess_dump_print(cmdbuf, &cmdbuf->tess_dump.recs[r]);

   cmdbuf->tess_dump.count = 0;
}

/* rk3588gpu-win：把 poly_tess_params 的补丁坐标缓冲基址补写成执行
 * 队列堆的起点。录制期不知道命令缓冲会在哪条 GPU 队列上执行，上传时烤 0；域
 * 着色器与细分转储按这个基址加分配表的偏移读域点。在派发链的第一个内核之前
 * 发：参数缓冲是命令缓冲内存，基址从子队列上下文装载。 */
static void
tess_patch_coord_buffer(struct panvk_cmd_buffer *cmdbuf, uint64_t params)
{
   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf,
                                          PANVK_SUBQUEUE_VERTEX_TILER);
   struct cs_builder *b = get_vt_builder(cmdbuf);
   struct cs_index params_addr = cs_scratch_reg64(b, 0);
   struct cs_index heap_base = cs_scratch_reg64(b, 2);

   cs_move64_to(b, params_addr, params);
   cs_load64_to(b, heap_base, cs_subqueue_ctx_reg(b),
                offsetof(struct panvk_cs_subqueue_context, poly_heap_buffer));
   cs_store64(b, heap_base, params_addr,
              offsetof(struct poly_tess_params, patch_coord_buffer));
   cs_flush_stores(b);
}

/* 直接绘制的细分派发链，次序照 Asahi 的 hk_launch_tess（hk_cmd_draw.c:1586-1674）
 * 与几何链：
 *   1. 软件顶点着色器：网格（顶点数，实例数，1）× 工作组 1×1×1，把控制点写进
 *      顶点输出缓冲，外壳着色器从这里读。
 *   2. 外壳着色器：工作组宽度取输出补丁顶点数（poly 用组内线程号当调用号），
 *      网格（每实例补丁数，实例数，1）。
 *   3. 细分器 COUNT：每个线程一个补丁，工作组 64。
 *   4. 前缀和：一个工作组，就地把每个补丁的索引数改成包含式前缀和，从 heap 分
 *      u32 索引缓冲，写输出绘制参数（数量、实例数、首个索引）。
 *   5. 细分器 WITH_COUNTS：同 3，按前缀和写下的位置生成索引。
 * 之后的 rast 由绘制入口发 RUN_IDVS，按 u32 索引间接画。
 *
 * heap：前缀和与 WITH_COUNTS 都从 poly heap 的起点分块（索引缓冲、每个补丁的域
 * 点），而每个命令缓冲只在第一次用到时清一次 bottom。同一命令缓冲里有多笔细分
 * 绘制时，后一笔会接着前一笔的用量往下分，最后把溢出位置上、整条链失效。因此每
 * 笔细分绘制前强制清一次；清零前先等这条命令流上的上一次绘制运行完（含 rast 还在
 * 读 heap 上的索引缓冲），否则会抹掉上一次还在读的块。
 *
 * 前缀和同时累加裁剪两项统计：没有几何着色器时裁剪图元只能按细分器生成的索引数
 * 算，有几何着色器时由几何链的 pre-GS 写，那时 increment_stats 为 0。
 */
bool
panvk_per_arch(cmd_tess_launch_chain)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_shader *tcs,
   const struct panvk_shader *tes, const struct panvk_shader *sw_vs,
   const struct panvk_draw_info *draw,
   const struct panvk_tess_draw_addrs *addrs)
{
   const struct panvk_tess_info info = panvk_tess_info_merge(
      tcs ? tcs->tess_info : (struct panvk_tess_info){0}, tes->tess_info);
   const struct panvk_tess_layout layout =
      tcs ? tcs->tess_layout : (struct panvk_tess_layout){0};
   const struct panvk_shader_variant *tcs_var =
      tcs ? panvk_shader_only_variant(tcs) : NULL;
   const struct panvk_shader_variant *sw =
      sw_vs ? panvk_shader_vs_variant(sw_vs, PANVK_VS_VARIANT_SW) : NULL;
   const uint64_t stat_base = cmdbuf->state.pipeline_stats.base;
   const VkQueryPipelineStatisticFlags stat_flags =
      cmdbuf->state.pipeline_stats.flags;
   VkResult result;

   /* 一个补丁都没有、或实例数为 0：整条链与 rast 都不发。这是合法的空绘制，
    * 调用方按 panvk_tess_direct_draw_is_empty 区分它与失败。 */
   if (panvk_tess_direct_draw_is_empty(addrs->in_patches, draw->instance.count))
      return false;

   struct panvk_cs_state *cs_state =
      &cmdbuf->state.cs[PANVK_SUBQUEUE_VERTEX_TILER];

   cs_state->gs_compute_unsynced = true;
   panvk_per_arch(cmd_gs_compute_barrier)(cmdbuf);

   result = panvk_per_arch(cmd_init_poly_heap)(cmdbuf, true);
   if (result != VK_SUCCESS) {
      tess_heap_skip(cmdbuf, draw, result);
      return false;
   }

   /* 清零的同时把补丁坐标缓冲的基址补写成执行队列堆的起点（上传时烤 0）。 */
   tess_patch_coord_buffer(cmdbuf, addrs->params);

   /* 1. 软件顶点着色器。有细分时它一定编了软件变体：外壳着色器的输入就是它写的
    * 控制点。资源表与推常量按这一变体单独备一份，写法与几何链的同一段相同。 */
   if (sw) {
      struct panvk_shader_desc_state sw_desc = cmdbuf->state.gfx.vs.sw_desc;

      /* prepare_draw 里一定生成过这一份；万一没有，退回硬件顶点阶段那一份。 */
      if (sw_desc.driver_set.dev_addr == 0) {
         sw_desc.driver_set.dev_addr =
            cmdbuf->state.gfx.vs.desc.driver_set.dev_addr;
         sw_desc.driver_set.size = cmdbuf->state.gfx.vs.desc.driver_set.size;
      }

      result = panvk_per_arch(cmd_prepare_shader_res_table)(
         cmdbuf, &cmdbuf->state.gfx.desc_state, sw, &sw_desc, 1);
      if (result != VK_SUCCESS) {
         tess_prepare_skip(cmdbuf, PANVK_TESS_PREPARE_RES_TABLE, result);
         return false;
      }

      gfx_state_set_dirty(cmdbuf, VS_PUSH_UNIFORMS);
      result = panvk_per_arch(cmd_prepare_push_uniforms)(cmdbuf, sw, 1);
      if (result != VK_SUCCESS) {
         tess_prepare_skip(cmdbuf, PANVK_TESS_PREPARE_PUSH_UNIFORMS, result);
         return false;
      }

      /* 失败时 cmd_launch_sw_vs 已写原因（sw_vs_chunk_skip） */
      if (!cmd_launch_sw_vs(cmdbuf, sw, sw_desc.res_table, draw))
         return false;
   }

   /* 2. 外壳着色器：一个工作组处理一个补丁，宽度必须是输出补丁顶点数，poly 用
    * 组内的线程号当调用号。网格按补丁数与实例数算，没有多出来的线程。 */
   if (tcs_var && layout.output_patch_size) {
      const unsigned tcs_wg[3] = {layout.output_patch_size, 1, 1};
      /* 外壳着色器一个工作组处理一个补丁，网格是（每实例补丁数，实例数，1）；
       * 实例数超过 65535 时折成 y、z 两维。poly 按同一算式还原实例号与补丁号，
       * 最后一层多出来的工作组由 poly_nir_guard_tcs_patches 挡掉。 */
      unsigned tcs_grid[3];
      poly_wg_fold_y(addrs->in_patches, draw->instance.count, tcs_grid);
      const uint64_t tcs_patches = panvk_pipeline_stat_addr(
         stat_base, stat_flags,
         VK_QUERY_PIPELINE_STATISTIC_TESSELLATION_CONTROL_SHADER_PATCHES_BIT);

      /* 外壳补丁数 = 每实例补丁数 × 实例数，CPU 已经算在 nr_patches 里；没有
       * 外壳着色器时这一项按规范是 0，不加。 */
      tess_increment_tcs_patches(cmdbuf, tcs_patches, addrs->nr_patches);

      panvk_per_arch(cmd_gs_launch_compute)(
         cmdbuf, tcs_var, panvk_priv_mem_dev_addr(tcs_var->spd),
         cmdbuf->state.gfx.tcs.desc.res_table,
         cmdbuf->state.gfx.tcs.push_uniforms, tcs_var->fau.total_count, false,
         0, tcs_wg, tcs_grid, 0);
   }

   /* 3～5. 细分器与前缀和。前缀和只派一个工作组：核心里整组扫描完每个补丁的
    * 计数，再由 0 号线程分配索引缓冲、写输出绘制参数。 */
   struct panvk_precomp_ctx precomp = panvk_per_arch(precomp_vt)(cmdbuf);
   const uint64_t c_prims = panvk_pipeline_stat_addr(
      stat_base, stat_flags,
      VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT);
   const uint64_t c_invs = panvk_pipeline_stat_addr(
      stat_base, stat_flags,
      VK_QUERY_PIPELINE_STATISTIC_CLIPPING_INVOCATIONS_BIT);

   tess_launch_tessellator(&precomp, addrs, info.mode, POLY_TESS_MODE_COUNT);

   /* 有几何着色器时裁剪两项由几何链的 pre-GS 按 GS 输出图元数写，这里不再按细分
    * 生成的索引数累加，否则会重复计数。 */
   const bool has_gs =
      cmdbuf->state.gfx.gs.shader != NULL && !cmdbuf->state.gfx.vk_meta;

   panlib_tess_prefix_sum(
      &precomp, panlib_1d(1), PANLIB_BARRIER_NONE, addrs->params, c_prims,
      c_invs, (uint32_t)(!has_gs && (c_prims != 0 || c_invs != 0)));

   tess_launch_tessellator(&precomp, addrs, info.mode,
                           POLY_TESS_MODE_WITH_COUNTS);

   tess_prims_generated_query(cmdbuf, tcs, tes, addrs->out_draws);

   tess_dump_emit(cmdbuf, addrs, info.mode);

   return true;
}

/* 发一次动态网格的细分器。网格数由 setup 内核写在 wg_counts 里：先补等待与
 * 只读缓存失效，再把三个字装进 COMPUTE 的 JOB_SIZE_*，随后按动态网格派发。
 * dispatch_precomp 见到 dynamic_count 不再写 JOB_SIZE，只在打包推常量时读它。
 */
static void
tess_launch_tessellator_indirect(struct panvk_cmd_buffer *cmdbuf,
                                 struct panvk_precomp_ctx *precomp,
                                 const struct panvk_tess_indirect_addrs *addrs,
                                 enum tess_primitive_mode domain,
                                 enum poly_tess_mode mode)
{
   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf,
                                          PANVK_SUBQUEUE_VERTEX_TILER);
   struct cs_builder *b = get_vt_builder(cmdbuf);

   panvk_per_arch(cmd_gs_compute_barrier)(cmdbuf);

   cs_update_compute_ctx(b) {
      cs_move64_to(b, cs_scratch_reg64(b, 0), addrs->wg_counts +
                    2 * PANVK_TESS_WG_COUNT_STRIDE);
      cs_load_to(b, cs_sr_reg_tuple(b, COMPUTE, JOB_SIZE_X, 3),
                 cs_scratch_reg64(b, 0), BITFIELD_MASK(3), 0);
   }

   const struct panlib_precomp_grid grid = panlib_dynamic_csf();

   switch (domain) {
   case TESS_PRIMITIVE_ISOLINES:
      panlib_tess_isoline(precomp, grid, PANLIB_BARRIER_NONE, addrs->tess.params,
                          mode);
      break;
   case TESS_PRIMITIVE_QUADS:
      panlib_tess_quad(precomp, grid, PANLIB_BARRIER_NONE, addrs->tess.params,
                       mode);
      break;
   case TESS_PRIMITIVE_TRIANGLES:
   default:
      panlib_tess_tri(precomp, grid, PANLIB_BARRIER_NONE, addrs->tess.params,
                      mode);
      break;
   }
}

/* 间接绘制的细分派发链，次序与直接绘制相同，只是第一段多一个 setup 内核：
 *   0. setup：从 heap 分外壳输出缓冲、坐标分配表、计数与软件顶点输出缓冲，
 *      按命令里的数量写 VS、TCS、细分器三段的工作组数。
 *   1～5. 软件顶点着色器、外壳着色器、细分器 COUNT、前缀和、细分器
 *      WITH_COUNTS。外壳着色器与细分器的网格从 setup 内核写的工作组数装；
 *      软件顶点着色器的网格从 poly_vertex_params 的 grid 拷来，与它的越界保护
 *      取同一份数，setup 内核丢弃这次绘制时为 0。
 * 之后没有几何着色器时由绘制入口发 rast 的 RUN_IDVS，按前缀和写的输出绘制参数
 * 间接画；绑了几何着色器时由 cmd_tess_gs_launch_chain_indirect 接几何链：几何链
 * 的 setup 内核从这份输出绘制参数取数量，索引缓冲是 heap 里的 u32 索引。
 *
 * 每次调用对应一次间接绘制：调用方已把这一笔的五个字拷进 addrs->draw_cmd。
 * heap 在链首清零，与直接绘制相同；调用前这条命令流上未完成的 rast 要先等完，
 * 否则会抹掉上一次还在读的索引缓冲与输出绘制参数。
 */
bool
panvk_per_arch(cmd_tess_launch_chain_indirect)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_shader *tcs,
   const struct panvk_shader *tes, const struct panvk_shader *sw_vs,
   const struct panvk_draw_info *draw,
   const struct panvk_tess_indirect_addrs *addrs)
{
   const struct panvk_tess_info info = panvk_tess_info_merge(
      tcs ? tcs->tess_info : (struct panvk_tess_info){0}, tes->tess_info);
   const struct panvk_tess_layout layout =
      tcs ? tcs->tess_layout : (struct panvk_tess_layout){0};
   const struct panvk_shader_variant *tcs_var =
      tcs ? panvk_shader_only_variant(tcs) : NULL;
   const struct panvk_shader_variant *sw =
      sw_vs ? panvk_shader_vs_variant(sw_vs, PANVK_VS_VARIANT_SW) : NULL;
   const unsigned one_wg[3] = {1, 1, 1};
   const unsigned zero_grid[3] = {0, 0, 0};
   const uint64_t vs_wg_count = addrs->wg_counts;
   const uint64_t tcs_wg_count =
      addrs->wg_counts + 1 * PANVK_TESS_WG_COUNT_STRIDE;
   const uint64_t tess_wg_count =
      addrs->wg_counts + 2 * PANVK_TESS_WG_COUNT_STRIDE;
   const uint64_t stat_base = cmdbuf->state.pipeline_stats.base;
   const VkQueryPipelineStatisticFlags stat_flags =
      cmdbuf->state.pipeline_stats.flags;
   struct panvk_cs_state *cs_state =
      &cmdbuf->state.cs[PANVK_SUBQUEUE_VERTEX_TILER];
   VkResult result;

   cs_state->gs_compute_unsynced = true;
   panvk_per_arch(cmd_gs_compute_barrier)(cmdbuf);

   result = panvk_per_arch(cmd_init_poly_heap)(cmdbuf, true);
   if (result != VK_SUCCESS) {
      tess_heap_skip(cmdbuf, draw, result);
      return false;
   }

   /* 清零的同时把补丁坐标缓冲的基址补写成执行队列堆的起点（上传时烤 0）。 */
   tess_patch_coord_buffer(cmdbuf, addrs->tess.params);

   struct panvk_precomp_ctx precomp = panvk_per_arch(precomp_vt)(cmdbuf);

   /* 0. setup 内核：入参镜像与预编译头的结构逐字段相同。大小相同不够，字段
    * 次序换了大小可以不变，偏移却全错。 */
   struct panvk_tess_indirect_setup setup = {
      .index_buffer = cmdbuf->state.gfx.ib.dev_addr,
      .draw = addrs->draw_cmd,
      .p = addrs->tess.params,
      .vp = addrs->vertex_params,
      .vs_wg_count = vs_wg_count,
      .tcs_wg_count = tcs_wg_count,
      .tess_wg_count = tess_wg_count,
      .vs_outputs = sw ? sw->info.outputs_written : 0,
      .index_size_B = addrs->index_size_B,
      .index_buffer_range_el = addrs->index_buffer_range_el,
      /* 外壳补丁数由 setup 内核累加：补丁数 × 实例数在 GPU 上算出来
       * （unrolled_patches）。地址为 0 表示这一位没启用，内核不写。 */
      .tcs_statistic = panvk_pipeline_stat_addr(
         stat_base, stat_flags,
         VK_QUERY_PIPELINE_STATISTIC_TESSELLATION_CONTROL_SHADER_PATCHES_BIT),
   };
   struct panvk_tess_setup_args args;

   panvk_tess_fill_setup_args(&args, &setup);

   static_assert(sizeof(struct panvk_tess_setup_args) ==
                    sizeof(struct panlib_tess_setup_indirect_args),
                 "setup 内核入参大小不同");
#define PANVK_TESS_CHECK_SETUP_FIELD(field)                                   \
   static_assert(offsetof(struct panvk_tess_setup_args, field) ==             \
                    offsetof(struct panlib_tess_setup_indirect_args, field),  \
                 "setup 内核入参的字段偏移不同：" #field)
   PANVK_TESS_CHECK_SETUP_FIELD(index_buffer);
   PANVK_TESS_CHECK_SETUP_FIELD(draw);
   PANVK_TESS_CHECK_SETUP_FIELD(p);
   PANVK_TESS_CHECK_SETUP_FIELD(vp);
   PANVK_TESS_CHECK_SETUP_FIELD(vs_wg_count);
   PANVK_TESS_CHECK_SETUP_FIELD(tcs_wg_count);
   PANVK_TESS_CHECK_SETUP_FIELD(tess_wg_count);
   PANVK_TESS_CHECK_SETUP_FIELD(vs_outputs);
   PANVK_TESS_CHECK_SETUP_FIELD(index_size_B);
   PANVK_TESS_CHECK_SETUP_FIELD(index_buffer_range_el);
   PANVK_TESS_CHECK_SETUP_FIELD(tcs_statistic);
#undef PANVK_TESS_CHECK_SETUP_FIELD

   /* 软件顶点着色器的越界保护读 poly_vertex_params 的 grid。这里先把命令副本的
    * 前两个字（数量、实例数）写进去，再派发 setup 内核：RUN_COMPUTE 不挡住命令
    * 流，派发之后的存储与内核的写没有先后。内核丢弃这次绘制时把 grid 清零、
    * 输出缓冲指向 heap 基址；存储若排在内核之后，grid 又回到原数量，软件顶点
    * 着色器按原数量往 heap 基址写，写出 heap 之外。存储在派发之前完成，内核的
    * 清零就一定在它之后。 */
   if (sw) {
      struct cs_builder *b = get_vt_builder(cmdbuf);
      struct cs_index cmd_addr = cs_scratch_reg64(b, 0);
      struct cs_index count = cs_scratch_reg_tuple(b, 2, 2);
      struct cs_index vp_addr = cs_scratch_reg64(b, 4);

      cs_move64_to(b, cmd_addr, addrs->draw_cmd);
      cs_load_to(b, count, cmd_addr, BITFIELD_MASK(2), 0);
      cs_move64_to(b, vp_addr, addrs->vertex_params);
      cs_store64(b, count, vp_addr, offsetof(struct poly_vertex_params, grid));
      cs_flush_stores(b);
   }

   struct panlib_tess_setup_indirect_args kernel_args;

   memcpy(&kernel_args, &args, sizeof(kernel_args));

   /* 间接执行改索引缓冲时，setup 内核的入参里应用索引缓冲的地址与元素数按本条命令
    * 补，登记见 csf/panvk_istat.h。 */
   panvk_istat_precomp_ib_begin(
      &precomp.cmdbuf->state.istat,
      offsetof(struct panlib_tess_setup_indirect_args, index_buffer),
      offsetof(struct panlib_tess_setup_indirect_args,
               index_buffer_range_el));

   panlib_tess_setup_indirect_struct(&precomp, panlib_1d(1),
                                     PANLIB_BARRIER_NONE, kernel_args);

   /* 1. 软件顶点着色器，工作组 1×1×1。网格取 vs_grid，由下面一段在 setup 内核
    *    写完之后从 poly_vertex_params 的 grid 拷来。 */
   if (sw) {
      struct panvk_shader_desc_state sw_desc = cmdbuf->state.gfx.vs.sw_desc;

      if (sw_desc.driver_set.dev_addr == 0) {
         sw_desc.driver_set.dev_addr =
            cmdbuf->state.gfx.vs.desc.driver_set.dev_addr;
         sw_desc.driver_set.size = cmdbuf->state.gfx.vs.desc.driver_set.size;
      }

      result = panvk_per_arch(cmd_prepare_shader_res_table)(
         cmdbuf, &cmdbuf->state.gfx.desc_state, sw, &sw_desc, 1);
      if (result != VK_SUCCESS) {
         tess_prepare_skip(cmdbuf, PANVK_TESS_PREPARE_RES_TABLE, result);
         return false;
      }

      gfx_state_set_dirty(cmdbuf, VS_PUSH_UNIFORMS);
      result = panvk_per_arch(cmd_prepare_push_uniforms)(cmdbuf, sw, 1);
      if (result != VK_SUCCESS) {
         tess_prepare_skip(cmdbuf, PANVK_TESS_PREPARE_PUSH_UNIFORMS, result);
         return false;
      }

      /* 软件顶点着色器的顶点号 = 索引值（不带索引时是线程号）+ 起始顶点。起始
       * 顶点在间接命令里（带索引时是 vertexOffset，否则是 firstVertex），CPU
       * 按 0 打包了推常量；这里从命令副本里装出来补进推常量。 */
      const int vertex_base_word =
         panvk_gs_sw_vs_vertex_base_word(true, addrs->index_size_B);

      if (vertex_base_word >= 0 &&
          shader_uses_sysval(sw, graphics, vs.first_vertex)) {
         struct cs_builder *b = get_vt_builder(cmdbuf);
         struct cs_index cmd_addr = cs_scratch_reg64(b, 0);
         struct cs_index vertex_base = cs_scratch_reg32(b, 2);
         struct cs_index fau_addr = cs_scratch_reg64(b, 4);

         cs_move64_to(b, cmd_addr, addrs->draw_cmd);
         cs_load32_to(b, vertex_base, cmd_addr, vertex_base_word * 4);
         cs_flush_loads(b);
         cs_move64_to(b, fau_addr, cmdbuf->state.gfx.vs.push_uniforms);
         cs_store32(b, vertex_base, fau_addr,
                    shader_remapped_sysval_offset(
                       sw, sysval_offset(graphics, vs.first_vertex)));
         cs_flush_stores(b);
      }

      /* 软件顶点着色器一个线程一个工作组。setup 内核按 64 宽工作组算的
       * vs_wg_count 只能配 64 宽派发，网格另放在 vs_grid：先等 setup 内核写完，
       * 再把 poly_vertex_params 的 grid 拷进 vs_grid（z 维 1）。没丢弃时 grid
       * 是上面写的数量与实例数；丢弃时内核已把它清零，派发的网格也是 0，软件
       * 顶点着色器一个线程都不运行。网格与越界保护因此取同一份数。 */
      {
         struct cs_builder *b = get_vt_builder(cmdbuf);
         struct cs_index vp_addr = cs_scratch_reg64(b, 0);
         struct cs_index grid = cs_scratch_reg_tuple(b, 2, 2);
         struct cs_index grid_addr = cs_scratch_reg64(b, 4);

         panvk_per_arch(cmd_gs_compute_barrier)(cmdbuf);
         cs_move64_to(b, vp_addr, addrs->vertex_params);
         cs_load_to(b, grid, vp_addr, BITFIELD_MASK(2),
                    offsetof(struct poly_vertex_params, grid));
         cs_flush_loads(b);
         cs_move64_to(b, grid_addr, addrs->vs_grid);
         cs_store64(b, grid, grid_addr, 0);
         cs_move32_to(b, cs_scratch_reg32(b, 2), 1);
         cs_store32(b, cs_scratch_reg32(b, 2), grid_addr,
                    2 * sizeof(uint32_t));
         cs_flush_stores(b);
      }

      panvk_per_arch(cmd_gs_launch_compute)(
         cmdbuf, sw, panvk_priv_mem_dev_addr(sw->spd), sw_desc.res_table,
         cmdbuf->state.gfx.vs.push_uniforms, sw->fau.total_count, true, 0,
         one_wg, zero_grid, addrs->vs_grid);
   }

   /* 2. 外壳着色器：工作组宽度是输出补丁顶点数，网格取 setup 内核写的 TCS
    * 工作组数。 */
   if (tcs_var && layout.output_patch_size) {
      const unsigned tcs_wg[3] = {layout.output_patch_size, 1, 1};

      panvk_per_arch(cmd_gs_launch_compute)(
         cmdbuf, tcs_var, panvk_priv_mem_dev_addr(tcs_var->spd),
         cmdbuf->state.gfx.tcs.desc.res_table,
         cmdbuf->state.gfx.tcs.push_uniforms, tcs_var->fau.total_count, false,
         0, tcs_wg, zero_grid, tcs_wg_count);
   }

   /* 3～5. 细分器与前缀和。前两项的网格取 setup 内核写的细分器工作组数；
    * 前缀和仍只派一个工作组。有几何着色器时裁剪两项由几何链的 pre-GS 按 GS 输出
    * 图元数写，前缀和不再按细分器生成的索引数累加，否则会重复计数；没有几何
    * 着色器时由前缀和累加。 */
   const bool has_gs =
      cmdbuf->state.gfx.gs.shader != NULL && !cmdbuf->state.gfx.vk_meta;
   const uint64_t c_prims = panvk_pipeline_stat_addr(
      stat_base, stat_flags,
      VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT);
   const uint64_t c_invs = panvk_pipeline_stat_addr(
      stat_base, stat_flags,
      VK_QUERY_PIPELINE_STATISTIC_CLIPPING_INVOCATIONS_BIT);

   tess_launch_tessellator_indirect(cmdbuf, &precomp, addrs, info.mode,
                                    POLY_TESS_MODE_COUNT);

   panlib_tess_prefix_sum(
      &precomp, panlib_1d(1), PANLIB_BARRIER_NONE, addrs->tess.params, c_prims,
      c_invs,
      (uint32_t)(!has_gs && (c_prims != 0 || c_invs != 0)));

   tess_launch_tessellator_indirect(cmdbuf, &precomp, addrs, info.mode,
                                    POLY_TESS_MODE_WITH_COUNTS);

   tess_prims_generated_query(cmdbuf, tcs, tes, addrs->tess.out_draws);

   return true;
}

/* rk3588gpu-win：换绑几何着色器。与 panvk_vX_shader.c 的 panvk_cmd_bind_shader
 * 的 GEOMETRY 分支相同：有 GS 时 rast 的资源表、SPD 与推常量都换成 GS 的。 */
static void
bind_passthrough_gs(struct panvk_cmd_buffer *cmdbuf,
                    const struct panvk_shader *gs)
{
   if (cmdbuf->state.gfx.gs.shader == gs)
      return;

   cmdbuf->state.gfx.gs.shader = gs;
   gfx_state_set_dirty(cmdbuf, GS);
   gfx_state_set_dirty(cmdbuf, VS);
   gfx_state_set_dirty(cmdbuf, VS_PUSH_UNIFORMS);
}

/* rk3588gpu-win：内部直通几何着色器编不出来时丢弃这次绘制。限次写日志，写法
 * 照本文件的 gs_skip：每种原因前 4 次、之后每 1024 次记一次，写对象（命令缓冲）、
 * 字段与取值。 */
static void
passthrough_gs_skip(struct panvk_cmd_buffer *cmdbuf, enum mesa_prim prim,
                    unsigned patch_vertices, unsigned outputs,
                    unsigned xfb_outputs, unsigned clip_distances,
                    unsigned cull_distances)
{
   static unsigned counter;
   unsigned n = p_atomic_inc_return(&counter);

   if (n > 4 && (n % 1024) != 0)
      return;

   mesa_logw("panvk: draw on command buffer %p skipped: the internal "
             "passthrough geometry shader could not be created "
             "(input primitive %u, patch control points %u (1 to 32 for a "
             "patch list), input stage outputs %u, transform feedback "
             "outputs %u, clip distances %u, cull distances %u; #%u of this "
             "kind)",
             (void *)cmdbuf, (unsigned)prim, patch_vertices, outputs,
             xfb_outputs,
             clip_distances, cull_distances, n);
}

/* 线模式是否改画线段列表（PANVK_DEBUG 含 polygon_mode_line_list，对照用）。缺省画
 * 线带加图元重启，见 panvk_polygon_mode_gs.h 的 panvk_polygon_mode_gs_output_prim。
 * 点模式恒为 false，键与没有这个开关时相同。 */
static bool
polygon_mode_line_list(VkPolygonMode mode)
{
   return mode == VK_POLYGON_MODE_LINE && PANVK_DEBUG(POLYGON_MODE_LINE_LIST);
}

/* rk3588gpu-win：多边形模式几何着色器编不出来（内存或编译失败）时丢弃这次
 * 绘制。限次写日志，写法照本文件的 passthrough_gs_skip：每种原因前 4 次、之后每
 * 1024 次记一次，写对象（命令缓冲）、字段与取值。 */
static void
polygon_mode_gs_skip(struct panvk_cmd_buffer *cmdbuf, VkPolygonMode mode,
                     VkPrimitiveTopology topology)
{
   static unsigned counter;
   unsigned n = p_atomic_inc_return(&counter);

   if (n > 4 && (n % 1024) != 0)
      return;

   mesa_logw("panvk: draw on command buffer %p with polygon mode %u and "
             "topology %u skipped: the internal polygon mode geometry shader "
             "could not be created; #%u of this kind",
             (void *)cmdbuf, (unsigned)mode, (unsigned)topology, n);
}

/* rk3588gpu-win：多边形模式选不了路、这次绘制按填充画的原因。每类原因前
 * 4 次、之后每 1024 次记一次，写原因、模式与拓扑。细分输出是三角形时仍然选路，
 * 键取域着色器（见 panvk_polygon_mode_route）。 */
enum panvk_polygon_mode_skip_reason {
   /* 应用绑了输出三角形带的几何着色器，但它没有多边形模式变体：写多条顶点流，
    * 或换法并不进去（见 panvk_nir_lower_gs_polygon_mode，编译时写过一行原因）。 */
   PANVK_PM_SKIP_APP_GS,

   /* 多视图渲染通道：软件顶点着色器的多视图降低与几何链的配合未核对。 */
   PANVK_PM_SKIP_MULTIVIEW,

   PANVK_PM_SKIP_REASON_COUNT,
};

static const char *
polygon_mode_skip_reason_str(enum panvk_polygon_mode_skip_reason reason)
{
   switch (reason) {
   case PANVK_PM_SKIP_APP_GS:
      return "the bound application geometry shader has no polygon mode "
             "variant (it writes more than one vertex stream, or the variant "
             "could not be built when the shader was compiled)";
   case PANVK_PM_SKIP_MULTIVIEW:
      return "the render pass is multiview";
   default:
      return "unknown";
   }
}

static void
polygon_mode_filled(struct panvk_cmd_buffer *cmdbuf, VkPolygonMode mode,
                    VkPrimitiveTopology topology, enum mesa_prim prim,
                    enum panvk_polygon_mode_skip_reason reason)
{
   static unsigned counter[PANVK_PM_SKIP_REASON_COUNT];
   unsigned n = p_atomic_inc_return(&counter[reason]);

   if (n > 4 && (n % 1024) != 0)
      return;

   mesa_logw("panvk: draw on command buffer %p with polygon mode %u, topology "
             "%u and primitive %u drawn filled: %s; #%u of this kind",
             (void *)cmdbuf, (unsigned)mode, (unsigned)topology, (unsigned)prim,
             polygon_mode_skip_reason_str(reason), n);
}

/* 16 位槽掩码只有在绘制时才算得出来（取自顶点或域着色器硬件变体的 varying 输出表），
 * 所以这一行写在取掩码处。受既有的 RK_VK_TESS_DIAG 控制（与细分诊断同一个开关，不另
 * 加环境变量）：前 16 次与之后每 1024 次各写一行。
 *
 * 一行就能把"掩码为空"与"rast 段没收到收窄"分开：
 * - 掩码非空（slots 里含该槽）：生成器按 16 位搬、rast 段收窄，输出槽 8 字节；
 * - 掩码为空：两种着色器把每个槽按 32 位搬，rast 段按 32 位写 16 字节，片元按 F16 读
 *   前四个半字只对得上分量 0，正是 vkgfx io16poly/io16store 的 (255,0,0,0) 读回。
 * masks 里带 float16 表：由 varying 表算出的这一路只会写 float16，两张图相同。
 */
static void
io16_slots_diag(const struct panvk_cmd_buffer *cmdbuf, const char *which,
                const char *stage, const struct panvk_shader_variant *hw,
                struct panvk_io16_slots io16, uint32_t key_hash)
{
   static unsigned counter;
   const unsigned n = p_atomic_inc_return(&counter);

   if (n > 16 && (n % 1024) != 0)
      return;

   unsigned attachments = 0;

   for (unsigned i = 0; i < MAX_RTS; i++)
      attachments += cmdbuf->state.gfx.render.color_attachments.iviews[i] != NULL;

   mesa_logi("panvk: io16 slots diag: command buffer %p, %s geometry shader "
             "(key hash 0x%08x) from the %s variant: 16-bit slot mask 0x%"
             PRIx64 " (float16 0x%" PRIx64 ") out of %u varying outputs written "
             "by that variant; %u colour attachment(s) bound in this draw; an "
             "empty mask means every slot is moved as 32 bits and the rast "
             "segment writes 16 bytes per slot (the io16poly/io16store "
             "readback), a non-empty mask means the 16-bit slots reach the rast "
             "output fixup (#%u)",
             (void *)cmdbuf, which, key_hash, stage, io16.slots,
             io16.float_slots, hw ? hw->info.varyings.output_count : 0,
             attachments, n);
}

/* 内部几何着色器（直通与多边形模式）搬的输出位。sw 与 hw 是源阶段（顶点着色器，
 * 有细分时是域着色器）的软件变体与硬件变体；取法与理由见
 * panvk_internal_gs_source_outputs。 */
static uint64_t
internal_gs_source_outputs(const struct panvk_shader_variant *sw,
                           const struct panvk_shader_variant *hw)
{
   return panvk_internal_gs_source_outputs(sw->info.outputs_written,
                                           sw->bin_size != 0,
                                           hw->info.outputs_written);
}

/* 按源阶段生成并绑定内部直通几何着色器。src 是源阶段的着色器（顶点着色器，有细分
 * 时是域着色器），sw 与 hw 是它的软件变体与硬件变体，prim 是分解后的输入图元。
 * 两种源阶段只在这几个参数上不同，键的各项同一个取法：
 * - 输出位取软件变体写进顶点输出缓冲的那一份（internal_gs_source_outputs）；
 * - 16 位槽掩码取硬件变体的 varying 输出表，只有它记着每个槽的位宽；
 * - 裁剪与剔除距离个数、流输出信息与步长取着色器上存的那一份。
 *
 * bary_fs 不为 NULL 时（片元段读重心坐标或按顶点输入的绘制）键另带两项与片元段的
 * 输入掩码：rast 段据此重建与片元段同一份槽表，写重心坐标与副本（见
 * poly_gs_debug 的 barycentric、per_vertex_slots）。三项都取片元着色器上存的那一份
 * （编制时算出，见 panvk_vX_shader.c 的片元一支）。
 *
 * 返回 false 表示编不出来（已限次写日志），调用方丢弃这次绘制。 */
static bool
bind_passthrough_gs_from(struct panvk_cmd_buffer *cmdbuf,
                         const struct panvk_shader *src,
                         const struct panvk_shader_variant *sw,
                         const struct panvk_shader_variant *hw,
                         const char *stage, enum mesa_prim prim,
                         const struct panvk_shader *bary_fs)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   const uint64_t outputs = internal_gs_source_outputs(sw, hw);
   const unsigned xfb_outputs =
      src->xfb_info != NULL ? src->xfb_info->output_count : 0;

   /* 键随流输出的个数变长。这里用堆分配，MSVC 没有变长数组与 alloca 头。 */
   struct panvk_passthrough_gs_key *key =
      malloc(panvk_passthrough_gs_key_alloc_size(xfb_outputs));
   struct panvk_shader *gs = NULL;
   VkResult result = VK_ERROR_OUT_OF_HOST_MEMORY;
   /* 没有细分的补丁列表直送流输出：每个补丁的控制点数取动态状态，不在 1～32
    * 之内时编不出（按编译失败丢弃这次绘制）。其余图元不用它。 */
   const uint32_t patch_vertices =
      prim == MESA_PRIM_PATCHES
         ? cmdbuf->vk.dynamic_graphics_state.ts.patch_control_points
         : 0;

   if (key != NULL) {
      /* 源阶段写 gl_PointSize 时，硬件变体的 varying 表把它记成 16 位（后端把点
       * 大小收窄成 f16），而软件变体写进顶点输出缓冲的是 32 位浮点：内部几何
       * 着色器与 rast 段要按 32 位搬，否则后端 nir_lower_point_size 用 32 位常量
       * 夹取时触发 nir_builder 的位宽断言。panvk_poly_buffer_io16_slots 去掉这
       * 一位，见 panvk_tess.h。 */
      const struct panvk_io16_slots io16 =
         panvk_poly_buffer_io16_slots(hw->info.varyings.output);

      panvk_passthrough_gs_key_init(
         key, prim, outputs, io16, src->clip_distance_array_size,
         src->cull_distance_array_size, src->xfb_info, src->xfb_stride);
      if (prim == MESA_PRIM_PATCHES)
         key->patch_vertices = patch_vertices;

      /* rk3588gpu-win：片元段读重心坐标或按顶点输入时，键带两项与片元段的输入掩码，
       * rast 段据此重建与片元段同一份槽表。 */
      if (bary_fs != NULL) {
         panvk_passthrough_gs_key_set_bary(
            key, bary_fs->reads_barycentric, bary_fs->bary_per_vertex_slots,
            bary_fs->bary_varying_mask);
      }

      if (panvk_tls_env()->tess_diag)
         io16_slots_diag(cmdbuf, "passthrough", stage, hw, io16,
                         panvk_passthrough_gs_key_hash(key));

      if (prim != MESA_PRIM_PATCHES ||
          (patch_vertices >= 1 && patch_vertices <= 32))
         result = panvk_per_arch(get_passthrough_gs)(dev, key, &gs);
      else
         result = VK_ERROR_INITIALIZATION_FAILED;
      free(key);
   }

   if (result != VK_SUCCESS) {
      passthrough_gs_skip(cmdbuf, prim, patch_vertices,
                          util_bitcount64(outputs), xfb_outputs,
                          src->clip_distance_array_size,
                          src->cull_distance_array_size);
      return false;
   }

   bind_passthrough_gs(cmdbuf, gs);
   return true;
}

/* 选路的诊断行：环境变量 PANVK_DEBUG 含 polygon_mode 时，绘制绑上多边形模式几何
 * 着色器就按这次绘制的状态写一行；每台设备每种状态组合只写一次。缺省不写。 */
static void
polygon_mode_route_diag(struct panvk_cmd_buffer *cmdbuf, enum mesa_prim topology,
                        bool point_mode, bool from_tes)
{
   if (!PANVK_DEBUG(POLYGON_MODE))
      return;

   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   const struct vk_dynamic_graphics_state *dyns =
      &cmdbuf->vk.dynamic_graphics_state;
   const struct panvk_polygon_mode_diag diag = {
      .topology = topology,
      .point_mode = point_mode,
      .provoking_last = dyns->rs.provoking_vertex ==
                        VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT,
      .from_tes = from_tes,
      .primitive_restart = dyns->ia.primitive_restart_enable,
   };
   const uint64_t bit = BITFIELD64_BIT(panvk_polygon_mode_diag_slot(&diag));

   simple_mtx_lock(&dev->polygon_mode_gs.lock);
   const bool logged = (dev->polygon_mode_gs.diag_logged & bit) != 0;
   dev->polygon_mode_gs.diag_logged |= bit;
   simple_mtx_unlock(&dev->polygon_mode_gs.lock);

   if (logged)
      return;

   char line[512];

   panvk_polygon_mode_diag_format(line, sizeof(line), &diag);
   mesa_logi("%s", line);
}

/* 这次绘制不用多边形模式的换法：绑定槽里是内部的多边形模式几何着色器时解绑，
 * 是应用几何着色器的多边形模式变体时换回应用绑的那一个。 */
static void
polygon_mode_unbind(struct panvk_cmd_buffer *cmdbuf,
                    const struct panvk_shader *bound)
{
   if (bound == NULL || !bound->is_polygon_mode)
      return;

   bind_passthrough_gs(cmdbuf, bound->polygon_mode_parent);
}

/* 数量在 CPU 上的直接绘制换成几何着色器 gs（应用几何着色器的多边形模式变体或
 * 内部多边形模式几何着色器）时，光栅化段的索引放不放得下 32 位，判法见
 * panvk_gs_direct_draw_rast_fits。放不下时返回 false，调用方按填充画。限次写日志
 * （每种原因前 4 次、之后每 1024 次）：对象是命令缓冲与几何着色器，字段是超限的
 * 那一项（索引数或索引值）与它的 64 位取值，另写形状、每图元索引槽数、索引值
 * 跨度与绘制的顶点数、实例数。 */
static bool
polygon_mode_gs_fits(struct panvk_cmd_buffer *cmdbuf,
                     const struct panvk_draw_info *draw,
                     const struct panvk_shader *gs, VkPolygonMode mode,
                     VkPrimitiveTopology topology)
{
   static unsigned counter[PANVK_GS_DIRECT_STATUS_COUNT];
   uint64_t value;
   const enum panvk_gs_direct_status status = panvk_gs_direct_draw_rast_fits(
      gs->gs_info.shape, gs->gs_info.max_indices,
      gs->gs_info.index_value_stride, vk_topology_to_mesa(topology),
      draw->vertex.count,
      cmdbuf->vk.dynamic_graphics_state.ts.patch_control_points,
      draw->instance.count, &value);

   if (status == PANVK_GS_DIRECT_OK)
      return true;

   const unsigned n = p_atomic_inc_return(&counter[status]);

   if (n <= 4 || (n % 1024) == 0) {
      mesa_logw("panvk: draw on command buffer %p with polygon mode %u and "
                "topology %u drawn filled: with the %s geometry shader %p the "
                "%s (value %" PRIu64 "; shape %u, %u index slot(s) per input "
                "primitive, index value stride %u, vertices %u, instances %u; "
                "#%u of this kind)",
                (void *)cmdbuf, (unsigned)mode, (unsigned)topology,
                gs->is_passthrough ? "internal polygon mode"
                                   : "application polygon mode variant",
                (const void *)gs, panvk_gs_direct_status_str(status), value,
                (unsigned)gs->gs_info.shape, gs->gs_info.max_indices,
                gs->gs_info.index_value_stride, draw->vertex.count,
                draw->instance.count, n);
   }

   return false;
}

/* 绑上应用几何着色器的多边形模式变体时的诊断行：PANVK_DEBUG 含 polygon_mode 时
 * 前 4 次与之后每 1024 次各写一行。缺省不写。 */
static void
polygon_mode_app_gs_diag(const struct panvk_cmd_buffer *cmdbuf,
                         const struct panvk_shader *variant, bool from_tes)
{
   static unsigned counter;

   if (!PANVK_DEBUG(POLYGON_MODE))
      return;

   const unsigned n = p_atomic_inc_return(&counter);

   if (n > 4 && (n % 1024) != 0)
      return;

   mesa_logi("panvk: polygon mode route: command buffer %p binds the polygon "
             "mode %s variant of the application geometry shader (output "
             "primitive %u, %u index slot(s) per invocation), geometry chain "
             "input from the %s shader (#%u)",
             (void *)cmdbuf,
             variant->gs_info.mode == MESA_PRIM_POINTS ? "POINT" : "LINE",
             (unsigned)variant->gs_info.mode, variant->gs_info.max_indices,
             from_tes ? "tess eval" : "vertex", n);
}

/* 按源阶段生成并绑定内部多边形模式几何着色器。src 是源阶段的着色器（顶点着色器，
 * 有细分时是域着色器），sw 与 hw 是它的软件变体与硬件变体，prim 是几何链的输入
 * 图元（分解后的拓扑，或细分输出图元）。键的各项取法与 bind_passthrough_gs_from
 * 相同：输出位取软件变体那一份，16 位槽掩码取硬件变体的 varying 输出表，裁剪与
 * 剔除距离个数、流输出信息与步长取着色器上存的那一份。源阶段带流输出时这个
 * 几何着色器按原三角形捕获（panvk_polygon_mode_gs.h 第 6 项），线模式不用线段列表
 * 的对照做法（poly 按每条线带的前 3 个顶点认三角形）。
 *
 * cpu_counts 为真时（数量在 CPU 上的直接绘制）先判换法之后的索引放不放得下
 * （polygon_mode_gs_fits），放不下时换回 bound 指的那一个、按填充画。返回 false
 * 表示编不出来（已限次写日志），调用方丢弃这次绘制。 */
static bool
bind_polygon_mode_gs_from(struct panvk_cmd_buffer *cmdbuf,
                          const struct panvk_draw_info *draw,
                          const struct panvk_shader *bound,
                          const struct panvk_shader *src,
                          const struct panvk_shader_variant *sw,
                          const struct panvk_shader_variant *hw,
                          enum mesa_prim prim, VkPolygonMode mode,
                          VkPrimitiveTopology topology, bool cpu_counts)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   const bool from_tes = src->vk.stage == MESA_SHADER_TESS_EVAL;
   const bool point_mode = mode == VK_POLYGON_MODE_POINT;
   const uint16_t xfb_outputs =
      src->xfb_info != NULL ? src->xfb_info->output_count : 0;

   /* 键随流输出的个数变长。这里用堆分配，MSVC 没有变长数组与 alloca 头。 */
   struct panvk_polygon_mode_gs_key *key =
      malloc(panvk_polygon_mode_gs_key_alloc_size(xfb_outputs));
   struct panvk_shader *gs = NULL;
   VkResult result = VK_ERROR_OUT_OF_HOST_MEMORY;

   if (key != NULL) {
      /* 源阶段写 gl_PointSize 时，硬件变体的 varying 表把它记成 16 位（后端把点
       * 大小收窄成 f16），而软件变体写进顶点输出缓冲的是 32 位浮点：内部几何
       * 着色器与 rast 段要按 32 位搬，否则后端 nir_lower_point_size 用 32 位常量
       * 夹取时触发 nir_builder 的位宽断言。panvk_poly_buffer_io16_slots 去掉这
       * 一位，见 panvk_tess.h。 */
      const struct panvk_io16_slots io16 =
         panvk_poly_buffer_io16_slots(hw->info.varyings.output);

      panvk_polygon_mode_gs_key_init(key, prim,
                                     internal_gs_source_outputs(sw, hw), io16,
                                     src->clip_distance_array_size,
                                     src->cull_distance_array_size, point_mode);
      key->line_list = polygon_mode_line_list(mode) && xfb_outputs == 0;
      panvk_polygon_mode_gs_key_set_xfb(key, src->xfb_info, src->xfb_stride);

      if (panvk_tls_env()->tess_diag)
         io16_slots_diag(cmdbuf, "polygon mode",
                         from_tes ? "tess eval" : "vertex", hw, io16,
                         panvk_polygon_mode_gs_key_hash(key));

      result = panvk_per_arch(get_polygon_mode_gs)(dev, key, &gs);
      free(key);
   }

   if (result != VK_SUCCESS) {
      polygon_mode_gs_skip(cmdbuf, mode, topology);
      return false;
   }

   if (cpu_counts && !polygon_mode_gs_fits(cmdbuf, draw, gs, mode, topology)) {
      polygon_mode_unbind(cmdbuf, bound);
      return true;
   }

   bind_passthrough_gs(cmdbuf, gs);
   polygon_mode_route_diag(cmdbuf, from_tes ? prim : vk_topology_to_mesa(topology),
                           point_mode, from_tes);
   return true;
}

/* rk3588gpu-win：多边形模式 LINE/POINT 的绘制选路。应用把 polygonMode 设成
 * LINE 或 POINT 且设备打开 fillModeNonSolid 时，生成并绑定多边形模式几何着色器，
 * 硬件画它输出的线与点；剔除与正面方向由几何着色器读 sysval（多边形模式组）。
 * FILL 与点、线拓扑不进这段。管线里有
 * 域着色器且细分输出是三角形时也进这段（键取域着色器，绘制走细分接几何链）；
 * 细分输出是点或线时不进（多边形模式对它们不起作用）。
 *
 * 应用绑了输出三角形带的几何着色器时，绑定换成它的多边形模式变体（编译时一起编
 * 出，做法见 panvk_polygon_mode_gs.h），有无细分相同；模式回到 FILL 或这次绘制
 * 不选路时换回应用的那一个（polygon_mode_unbind）。
 *
 * 要排在 cmd_gs_bind_passthrough 之前：两套内部几何着色器共用一个绑定槽，这一边
 * 把"要不要多边形模式几何着色器"完全定下来（含解绑），那一边见到绑着的就跳过。
 * 选不了路的情形（没有变体的应用几何着色器、多视图）按填充画并限次写日志
 * （polygon_mode_filled），不丢弃绘制。没有应用几何着色器、顶点或域着色器带流
 * 输出时，内部多边形模式几何着色器的键带上流输出信息，由它按原三角形捕获，不再
 * 绑直通几何着色器。间接与带计数的间接绘制不再单独一类：
 * 细分接几何链同样由间接路径运行（间接细分的输出绘制参数是几何链的输入绘制命令），
 * 选路与直接绘制相同。
 *
 * 换法让几何着色器每个输入图元写的索引变多（应用几何着色器的变体每个三角形写
 * 一条线带或三个点，内部多边形模式几何着色器每个三角形写一条线带），光栅化段的
 * 索引数与索引值可能超出 32 位而应用的几何着色器或没有几何着色器时不超。数量在
 * CPU 上的直接绘制（indirect 为假、没有细分）在绑之前按 draw 判
 * （polygon_mode_gs_fits），放不下时按填充画并写原因；数量在 GPU 上的绘制由 heap
 * 的大小保证（见 gs_heap_bound_ok 之前的说明）。
 *
 * 返回 false 表示要选路但几何着色器编不出来（已限次写日志），调用方丢弃这次绘制。
 * 能力没报、模式是 FILL、元操作的绘制，只判几个标志就返回，命令流不变。
 */
bool
panvk_per_arch(cmd_gs_bind_polygon_mode)(struct panvk_cmd_buffer *cmdbuf,
                                         const struct panvk_draw_info *draw,
                                         bool indirect)
{
   const struct panvk_shader *bound = cmdbuf->state.gfx.gs.shader;

   /* 元命令自己管着色器。 */
   if (cmdbuf->state.gfx.vk_meta)
      return true;

   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   const VkPolygonMode mode = cmdbuf->vk.dynamic_graphics_state.rs.polygon_mode;

   /* 能力没报（v6/v7、RK_VK_GS=0 或应用没打开）：不选路。绑着的只能是应用
    * 几何着色器或直通几何着色器，绑定状态不变。 */
   if (!dev->vk.enabled_features.fillModeNonSolid)
      return true;

   const VkPrimitiveTopology topology =
      cmdbuf->vk.dynamic_graphics_state.ia.primitive_topology;
   const struct panvk_shader *tes = cmdbuf->state.gfx.tes.shader;

   /* 有细分时按细分器生成的图元判三角形：应用绑的是补丁列表，u_reduced_prim
    * 会把它归成三角形，但等值线域实际画的是线。 */
   const enum mesa_prim prim =
      tes ? tess_gs_input_prim(cmdbuf, tes)
          : u_decomposed_prim(vk_topology_to_mesa(topology));

   const struct panvk_shader *vs = cmdbuf->state.gfx.vs.shader;

   /* 选路抽成纯函数（panvk_polygon_mode_route），离线单测按开发板 vkgeom 的各笔
    * 绘制核对。有细分时 prim 已是细分输出图元（上面算好），
    * 四边形域与三角形域是三角形：多边形模式几何着色器沿细分接几何链运行，输入
    * 是细分器生成的三角形，屏幕朝向在着色器里按域着色器写出的位置现算——
    * 原有的"细分生成图元的屏幕朝向要等细分器算完才知道"选不了路不再成立，
    * 撤回按填充画的那一类。等值线域与点模式细分是线与点，在 route 里返回
    * NONE（多边形模式对点与线不起作用），仍然画。 */
   /* 应用绑的几何着色器：上一次绘制换成了它的多边形模式变体时，绑定槽里是变体，
    * 按变体指回的那一个算。光栅化的是它的输出，选路看它的输出图元与流输出。 */
   const struct panvk_shader *app_gs =
      bound == NULL || bound->is_passthrough
         ? NULL
         : (bound->polygon_mode_parent != NULL ? bound->polygon_mode_parent
                                               : bound);
   const bool point_mode = mode == VK_POLYGON_MODE_POINT;
   const struct panvk_shader *app_gs_variant =
      app_gs != NULL
         ? app_gs->polygon_mode_variants[point_mode
                                            ? PANVK_POLYGON_MODE_APP_GS_POINT
                                            : PANVK_POLYGON_MODE_APP_GS_LINE]
         : NULL;
   enum panvk_polygon_mode_app_gs app_gs_state = PANVK_PM_APP_GS_NONE;

   if (app_gs != NULL) {
      app_gs_state = app_gs->gs_info.mode != MESA_PRIM_TRIANGLE_STRIP
                        ? PANVK_PM_APP_GS_NOT_TRIANGLES
                     : app_gs_variant != NULL ? PANVK_PM_APP_GS_VARIANT
                                              : PANVK_PM_APP_GS_NO_VARIANT;
   }

   const enum panvk_polygon_mode_source source = panvk_polygon_mode_route(
      mode == VK_POLYGON_MODE_LINE || point_mode, prim, tes != NULL,
      app_gs_state, cmdbuf->state.gfx.render.view_mask != 0);

   /* 数量在 CPU 上才能判换法之后的索引放不放得下（polygon_mode_gs_fits）。 */
   const bool cpu_counts =
      !indirect && draw->indirect.buffer_dev_addr == 0 && tes == NULL;

   switch (source) {
   case PANVK_PM_SOURCE_NONE:
      /* 多边形模式只对三角形起作用：点与线仍然画（规范说填充模式不影响它们），
       * 不选路、不写日志，与 FILL 同一路。上次绑了多边形模式几何着色器或应用
       * 几何着色器的变体的在这里换回。 */
      polygon_mode_unbind(cmdbuf, bound);
      return true;

   case PANVK_PM_SOURCE_APP_GS:
      if (cpu_counts && !polygon_mode_gs_fits(cmdbuf, draw, app_gs_variant,
                                              mode, topology)) {
         polygon_mode_unbind(cmdbuf, bound);
         return true;
      }

      bind_passthrough_gs(cmdbuf, app_gs_variant);
      polygon_mode_app_gs_diag(cmdbuf, app_gs_variant, tes != NULL);
      return true;

   case PANVK_PM_SOURCE_SKIP_APP_GS:
   case PANVK_PM_SOURCE_SKIP_MULTIVIEW: {
      const enum panvk_polygon_mode_skip_reason reason =
         source == PANVK_PM_SOURCE_SKIP_APP_GS ? PANVK_PM_SKIP_APP_GS
                                               : PANVK_PM_SKIP_MULTIVIEW;

      polygon_mode_filled(cmdbuf, mode, topology, prim, reason);

      /* 换回上一次的多边形模式几何着色器或变体：这次按填充画，应用几何着色器、
       * 别的内部着色器（流输出）或硬件顶点着色器接手。 */
      polygon_mode_unbind(cmdbuf, bound);
      return true;
   }

   case PANVK_PM_SOURCE_TES:
      return bind_polygon_mode_gs_from(
         cmdbuf, draw, bound, tes,
         panvk_shader_tes_variant(tes, PANVK_TES_VARIANT_SW),
         panvk_shader_tes_variant(tes, PANVK_TES_VARIANT_HW), prim, mode,
         topology, cpu_counts);

   case PANVK_PM_SOURCE_VS:
      break;
   }

   if (vs == NULL)
      return true;

   return bind_polygon_mode_gs_from(
      cmdbuf, draw, bound, vs, panvk_shader_vs_variant(vs, PANVK_VS_VARIANT_SW),
      panvk_shader_hw_variant(vs), prim, mode, topology, cpu_counts);
}

/* rk3588gpu-win：没有应用的几何着色器时，按需生成并绑定内部直通几何着色器。
 *
 * 直通几何着色器用在五处：顶点着色器带流输出信息；输入是邻接拓扑；顶点着色器写内存
 * 域着色器带流输出信息（输入图元取细分
 * 输出图元）；域着色器写内存（与顶点着色器同一规则，输入图元同样取细分输出图元）。
 * 有应用的几何着色器时什么都不做。上一次绑了直通几何着色器、这次又不需要时解绑，
 * 否则后续绘制会多运行一条派发链。键照 hk_handle_passthrough_gs：
 * 输入图元、顶点（域）着色器的输出位、裁剪与剔除距离个数、流输出信息；第一次
 * 遇到某个键时编译（设备级缓存加锁）。
 *
 * 邻接拓扑由 translate_prim_topology 按去掉邻接后的模式画（见下面的用途判据）。
 *
 * 多视图渲染通道里照绑：绑了几何着色器的多视图绘制由绘制入口拆成每个视图一遍
 * （见 panvk_view_index.h），软件变体按视图、按顶点各执行一次，rast 段每一遍写
 * 一份位置。
 *
 * 返回 false 表示需要直通几何着色器但编不出来（已写日志），调用方丢弃这次绘制。
 */
bool
panvk_per_arch(cmd_gs_bind_passthrough)(struct panvk_cmd_buffer *cmdbuf)
{
   const struct panvk_shader *bound = cmdbuf->state.gfx.gs.shader;
   const struct panvk_shader *vs = cmdbuf->state.gfx.vs.shader;
   const struct panvk_shader *tes = cmdbuf->state.gfx.tes.shader;

   /* 元命令自己管着色器。 */
   if (cmdbuf->state.gfx.vk_meta)
      return true;

   /* 应用绑了几何着色器：不换。片元段读重心坐标或按顶点输入时，它的 rast 应当带
    * 两项（图形管线一次编全部阶段时片元段先编，传得下来）。图形管线库把各段分开编
    * 时传不到，rast 不含两项；这时限次写一行原因，绘制仍然发（本驱动不支持
    * VK_EXT_shader_object，只有整条管线一起编这一条路，见回执）。 */
   if (bound != NULL && !bound->is_passthrough) {
      const struct panvk_shader *fs = cmdbuf->state.gfx.fs.shader;

      if (fs != NULL && !bound->is_polygon_mode &&
          (fs->reads_barycentric || fs->bary_per_vertex_slots != 0) &&
          bound->gs_info.rast_expand_vertices == 0) {
         static unsigned counter;
         const unsigned n = p_atomic_inc_return(&counter);

         if (n <= 4 || (n % 1024) == 0) {
            mesa_logw("panvk: draw on command buffer %p uses the application "
                      "geometry shader %p whose rast segment was compiled "
                      "without the barycentric items (the fragment shader reads "
                      "barycentric inputs: BaryCoordKHR %d, per-vertex slots "
                      "0x%" PRIx64 "); the stages were compiled separately "
                      "(graphics pipeline library); #%u of this kind",
                      (void *)cmdbuf, (const void *)bound,
                      (int)fs->reads_barycentric, fs->bary_per_vertex_slots, n);
         }
      }

      return true;
   }

   /* rk3588gpu-win：绑着多边形模式几何着色器时也不换。选路在
    * cmd_gs_bind_polygon_mode 里做完了，它自己管绑定与解绑；顶点或域着色器带
    * 流输出时绑的多边形模式几何着色器自己带流输出，按原三角形捕获。 */
   if (bound != NULL && bound->is_polygon_mode)
      return true;

   /* rk3588gpu-win：重心坐标与按顶点输入的绘制选路（见 panvk_bary_route.h）。片元段
    * 读这两类输入时，这一笔绘制要经 rast 段：没有应用几何着色器时绑内部直通几何
    * 着色器（有细分时接在细分链之后），键另带两项与片元段的输入掩码，rast 段据
    * 此重建与片元段同一份槽表。应用几何着色器的情形在编译时已按同一份编出它的
    * rast，这里不换绑（上面两条早返回已保留它）；多边形模式不是 FILL 时规范说
    * 重心坐标未定义，照多边形模式原有的走法，也不换绑。 */
   const struct panvk_shader *fs = cmdbuf->state.gfx.fs.shader;
   const struct panvk_device *bary_dev =
      to_panvk_device(cmdbuf->vk.base.device);
   const bool fs_reads_bary =
      fs != NULL && bary_dev->vk.enabled_features.fragmentShaderBarycentric &&
      (fs->reads_barycentric || fs->bary_per_vertex_slots != 0);

   const enum panvk_bary_source bary = panvk_bary_route(
      fs_reads_bary, false, tes != NULL,
      cmdbuf->vk.dynamic_graphics_state.rs.polygon_mode != VK_POLYGON_MODE_FILL);

   if (bary == PANVK_BARY_PASSTHROUGH || bary == PANVK_BARY_TES) {
      if (bary == PANVK_BARY_TES) {
         if (tes == NULL)
            return true;

         return bind_passthrough_gs_from(
            cmdbuf, tes,
            panvk_shader_tes_variant(tes, PANVK_TES_VARIANT_SW),
            panvk_shader_tes_variant(tes, PANVK_TES_VARIANT_HW),
            "tess eval, barycentric", tess_gs_input_prim(cmdbuf, tes), fs);
      }

      if (vs == NULL)
         return true;

      const enum mesa_prim prim = u_decomposed_prim(vk_topology_to_mesa(
         cmdbuf->vk.dynamic_graphics_state.ia.primitive_topology));

      return bind_passthrough_gs_from(
         cmdbuf, vs, panvk_shader_vs_variant(vs, PANVK_VS_VARIANT_SW),
         panvk_shader_hw_variant(vs), "vertex, barycentric", prim, fs);
   }

   /* 管线里有域着色器时，几何链的输入图元是细分器生成的图元，不是应用的补丁
    * 列表；没有应用的几何着色器、域着色器又带流输出或写内存时，同样绑直通几何
    * 着色器。键里的输入图元取细分输出图元（三角形、线或点），其余各项的取法
    * 与顶点着色器一支相同，见 bind_passthrough_gs_from。
    *
    * 应用顶点着色器自己写内存时也由本分支接手：细分链的第一步本来就是软件顶点
    * 着色器（外壳着色器的输入是它写的控制点），副作用已经在计算路径上；这里不按
    * vs->writes_memory 另绑直通几何着色器，否则会把细分分支绕开。
    */
   if (tes != NULL) {
      struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
      const struct panvk_shader_variant *tes_sw =
         panvk_shader_tes_variant(tes, PANVK_TES_VARIANT_SW);
      const struct panvk_shader_variant *tes_hw =
         panvk_shader_tes_variant(tes, PANVK_TES_VARIANT_HW);
      /* 域着色器写内存或用了结果取决于通道组成的子组运算时改走计算，判据与编不编
       * 软件变体的是同一个（panvk_vs_sidefx.h），阶段位取物理设备报告的同一组。 */
      const bool sidefx = panvk_vs_compute_route_needed(
         dev->vk.enabled_features.vertexPipelineStoresAndAtomics,
         tes->writes_memory,
         (dev->vk.physical->properties.subgroupSupportedStages &
          VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT) != 0,
         tes->uses_lane_ops);

      /* 既不带流输出、也不需要为副作用改路：解绑上一次的直通几何着色器。 */
      if (tes->xfb_info == NULL && !sidefx) {
         if (bound != NULL)
            bind_passthrough_gs(cmdbuf, NULL);

         return true;
      }

      return bind_passthrough_gs_from(cmdbuf, tes, tes_sw, tes_hw, "tess eval",
                                      tess_gs_input_prim(cmdbuf, tes), NULL);
   }

   if (vs == NULL)
      return true;

   const enum mesa_prim prim = u_decomposed_prim(vk_topology_to_mesa(
      cmdbuf->vk.dynamic_graphics_state.ia.primitive_topology));
   const unsigned xfb_outputs =
      vs->xfb_info != NULL ? vs->xfb_info->output_count : 0;

   /* 顶点着色器写内存时为副作用改路：应用打开 vertexPipelineStoresAndAtomics 才
    * 生效，判据与编不编软件变体的是同一个（panvk_vs_sidefx.h）。单视图与多视图、
    * 写不写位置都走这一条。用了结果取决于通道组成的子组运算、且阶段位含顶点阶段
    * 时同样改路，阶段位取物理设备报告的、编译时用的同一组。 */
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   const bool sidefx = panvk_vs_compute_route_needed(
      dev->vk.enabled_features.vertexPipelineStoresAndAtomics,
      vs->writes_memory,
      (dev->vk.physical->properties.subgroupSupportedStages &
       VK_SHADER_STAGE_VERTEX_BIT) != 0,
      vs->uses_lane_ops);

   /* 直通几何着色器的三种用途：流输出；邻接拓扑；顶点着色器写内存。三种都不要时
    * 解绑。
    *
    * 判据与编译时编不编软件变体的判据是同一个算式（panvk_tess.h 的
    * panvk_vs_passthrough_needed 与 panvk_vs_sw_variant_needed）：这里要绑的，
    * 软件变体一定编了。邻接拓扑只在应用打开 geometryShader 时算一种用途；能力
    * 没开时邻接拓扑不可用，不绑，由 translate_prim_topology 按去掉邻接后的
    * 模式画。
    */
   if (!panvk_vs_passthrough_needed(
          xfb_outputs != 0, sidefx, dev->vk.enabled_features.geometryShader,
          mesa_prim_has_adjacency(prim))) {
      if (bound != NULL)
         bind_passthrough_gs(cmdbuf, NULL);

      return true;
   }

   return bind_passthrough_gs_from(
      cmdbuf, vs, panvk_shader_vs_variant(vs, PANVK_VS_VARIANT_SW),
      panvk_shader_hw_variant(vs), "vertex", prim, NULL);
}

/* rk3588gpu-win：绑定缓冲或计数缓冲没有设备地址的两类原因。每类各记一个计数器，
 * 前 4 次写一行，之后每 1024 次写一次，写法照本文件的 gs_skip：写对象（命令缓冲）、
 * 字段（哪一类、哪个绑定、地址、大小）与取值。 */
enum panvk_xfb_bad_buffer_reason {
   /* 绑定的流输出缓冲没有设备地址。 */
   PANVK_XFB_BAD_BINDING_BUFFER,

   /* 计数缓冲没有设备地址。 */
   PANVK_XFB_BAD_COUNTER_BUFFER,

   PANVK_XFB_BAD_BUFFER_REASON_COUNT,
};

static const char *
xfb_bad_buffer_reason_str(enum panvk_xfb_bad_buffer_reason reason)
{
   switch (reason) {
   case PANVK_XFB_BAD_BINDING_BUFFER:
      return "buffer";
   case PANVK_XFB_BAD_COUNTER_BUFFER:
      return "counter buffer";
   default:
      return "unknown";
   }
}

/* rk3588gpu-win：范围非 0 但没有设备地址：这一路写不出去。范围是 0 是应用合法的
 * "不捕获"，调用方不调用本函数。 */
static void
xfb_skip_bad_buffer(struct panvk_cmd_buffer *cmdbuf,
                    enum panvk_xfb_bad_buffer_reason reason, unsigned binding,
                    uint64_t addr, uint64_t size)
{
   static unsigned counter[PANVK_XFB_BAD_BUFFER_REASON_COUNT];
   unsigned n = p_atomic_inc_return(&counter[reason]);

   if (n > 4 && (n % 1024) != 0)
      return;

   mesa_logw("panvk: transform feedback %s %u on command buffer %p cannot be "
             "accessed (device address 0x%" PRIx64 ", size %" PRIu64
             " bytes); writes to this stream are discarded; #%u of this kind",
             xfb_bad_buffer_reason_str(reason), binding, (void *)cmdbuf, addr,
             size, n);
}

/* rk3588gpu-win：绑定流输出缓冲。四个绑定各记设备地址与字节数，绘制时填进
 * poly_geometry_params 的 xfb_base_original 与 xfb_size。
 *
 * 地址加上绑定时给的偏移，范围按 VkBuffer 的大小截断；pSizes 为空或给
 * VK_WHOLE_SIZE 时取剩余的全部。poly 的 xfb_size 是 32 位，容量上限报的就是
 * UINT32_MAX，超出部分截掉。 */
VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdBindTransformFeedbackBuffersEXT)(
   VkCommandBuffer commandBuffer, uint32_t firstBinding, uint32_t bindingCount,
   const VkBuffer *pBuffers, const VkDeviceSize *pOffsets,
   const VkDeviceSize *pSizes)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);

   for (uint32_t i = 0; i < bindingCount; i++) {
      VK_FROM_HANDLE(panvk_buffer, buffer, pBuffers[i]);
      const unsigned binding = firstBinding + i;
      const uint64_t offset = pOffsets ? pOffsets[i] : 0;
      const uint64_t buf_size = buffer->vk.size;
      uint64_t size = 0;

      if (offset < buf_size) {
         size = pSizes && pSizes[i] != VK_WHOLE_SIZE ? pSizes[i]
                                                     : buf_size - offset;
         size = MIN2(size, buf_size - offset);
      }

      uint64_t addr = size ? panvk_buffer_gpu_ptr(buffer, offset) : 0;

      if (size && !addr) {
         xfb_skip_bad_buffer(cmdbuf, PANVK_XFB_BAD_BINDING_BUFFER, binding,
                             addr, size);
         size = 0;
      }

      cmdbuf->state.gfx.xfb.bufs[binding] = (struct panvk_xfb_binding){
         .addr = addr,
         .size = (uint32_t)MIN2(size, (uint64_t)UINT32_MAX),
      };
   }
}

/* rk3588gpu-win：Begin 与 End 用到的偏移槽，第一次用时在命令缓冲内存里分。
 * 四个流各一个 u32，放一起便于 End 一次拷回。 */
static bool
xfb_get_offsets(struct panvk_cmd_buffer *cmdbuf)
{
   if (cmdbuf->state.gfx.xfb.offsets)
      return true;

   struct pan_ptr mem = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, MAX_XFB_BUFFERS * sizeof(uint32_t), sizeof(uint32_t));

   if (!mem.gpu)
      return false;

   cmdbuf->state.gfx.xfb.offsets = mem.gpu;
   return true;
}

/* rk3588gpu-win：一次 32 位拷贝，源与目的都是设备地址。装载后等 LS 记分板，
 * 才能改写地址寄存器与数据寄存器；存储后再等一次，下一次循环才敢重用它们。 */
static void
xfb_copy_word(struct cs_builder *b, struct cs_index addr, struct cs_index value,
              uint64_t src, uint64_t dst)
{
   cs_move64_to(b, addr, src);
   cs_load32_to(b, value, addr, 0);
   cs_flush_loads(b);

   cs_move64_to(b, addr, dst);
   cs_store32(b, value, addr, 0);
   cs_flush_stores(b);
}

/* rk3588gpu-win：计数缓冲与偏移槽之间的拷贝，写在顶点/分块命令流上。
 *
 * begin 为真时从这一路给的计数缓冲读进槽，没给的槽填 0（Vulkan 规定没给计数
 * 缓冲时按 0 字节偏移算）；否则把槽写回给了的计数缓冲，没给的不管。hk 用
 * libagx_copy_xfb_counters 内核做这件事，libpan 没有这个内核。这里用命令流的装载
 * 与存储指令代它：每个槽一到两次，次数固定为四个，不值得为它加一个内核。
 *
 * 次序要求：Begin 的写在 pre-GS 读之前要失效只读缓存，所以拷贝之后置
 * gs_compute_unsynced，下一次派发前的屏障补等待与缓存维护；End 的读在 pre-GS 写
 * 之后，由调用方先补一次计算屏障。
 */
static void
xfb_copy_counters(struct panvk_cmd_buffer *cmdbuf, uint32_t first,
                  uint32_t count, const VkBuffer *pCounterBuffers,
                  const VkDeviceSize *pCounterBufferOffsets, bool begin)
{
   struct panvk_cmd_graphics_state *gfx = &cmdbuf->state.gfx;

   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf,
                                          PANVK_SUBQUEUE_VERTEX_TILER);
   struct cs_builder *b = get_vt_builder(cmdbuf);
   struct cs_index addr = cs_scratch_reg64(b, 0);
   struct cs_index value = cs_scratch_reg32(b, 2);

   for (unsigned i = 0; i < MAX_XFB_BUFFERS; i++) {
      const uint64_t slot = gfx->xfb.offsets + i * sizeof(uint32_t);
      /* pCounterBuffers 可以为空：规范只要求它不为空时数组有效。为空时所有槽按
       * 没有计数缓冲处理，Begin 填 0，End 不拷。 */
      const bool given = pCounterBuffers != NULL && i >= first &&
                         i - first < count &&
                         pCounterBuffers[i - first] != VK_NULL_HANDLE;
      uint64_t counter = 0; /* 0 表示这一路没有可用的计数缓冲 */

      if (given) {
         VK_FROM_HANDLE(panvk_buffer, buffer, pCounterBuffers[i - first]);
         const uint64_t offset =
            pCounterBufferOffsets ? pCounterBufferOffsets[i - first] : 0;

         counter = panvk_buffer_gpu_ptr(buffer, offset);

         if (!counter) {
            const uint64_t buf_size = buffer->vk.size;
            xfb_skip_bad_buffer(cmdbuf, PANVK_XFB_BAD_COUNTER_BUFFER, i,
                                counter,
                                offset < buf_size ? buf_size - offset : 0);
         }
      }

      if (counter) {
         if (begin)
            xfb_copy_word(b, addr, value, counter, slot);
         else
            xfb_copy_word(b, addr, value, slot, counter);
      } else if (begin) {
         /* 没给计数缓冲：这一路从 0 字节开始。 */
         cs_move32_to(b, value, 0);
         cs_move64_to(b, addr, slot);
         cs_store32(b, value, addr, 0);
         cs_flush_stores(b);
      }
   }
}

/* rk3588gpu-win：vkCmdBeginTransformFeedbackEXT 与 vkCmdEndTransformFeedbackEXT
 * 的公共部分。次序与 hk 的 hk_begin_end_xfb 相同，只是拷贝用命令流做。
 *
 * End 之前先补一次计算屏障：上一次绘制的 pre-GS 写的是同一个偏移槽，不等就会
 * 读到旧值。Begin 之后的一次派发由 gs_compute_unsynced 带出屏障。
 *
 * 状态按命令缓冲记：执行次级命令缓冲时不继承主命令缓冲的变换反馈状态，所以应用
 * 要在需要写流输出的命令缓冲里自己 Begin 与 End。这里只改录制的命令缓冲自己的
 * 状态，执行次级命令缓冲时不清。
 */
static void
panvk_cmd_begin_end_xfb(VkCommandBuffer commandBuffer,
                        uint32_t firstCounterBuffer, uint32_t counterBufferCount,
                        const VkBuffer *pCounterBuffers,
                        const VkDeviceSize *pCounterBufferOffsets, bool begin)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   struct panvk_cmd_graphics_state *gfx = &cmdbuf->state.gfx;

   if (!begin && !gfx->xfb.active)
      return;

   if (!xfb_get_offsets(cmdbuf))
      return;

   if (!begin)
      panvk_per_arch(cmd_gs_compute_barrier)(cmdbuf);

   xfb_copy_counters(cmdbuf, firstCounterBuffer, counterBufferCount,
                     pCounterBuffers, pCounterBufferOffsets, begin);

   gfx->xfb.active = begin;

   /* 偏移槽刚被命令流写过：后面的计算读它之前要失效只读缓存。End 也置上，
    * 下一次绘制读到的是拷回去之后的值，与应用的计数缓冲一致。 */
   cmdbuf->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].gs_compute_unsynced = true;
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdBeginTransformFeedbackEXT)(
   VkCommandBuffer commandBuffer, uint32_t firstCounterBuffer,
   uint32_t counterBufferCount, const VkBuffer *pCounterBuffers,
   const VkDeviceSize *pCounterBufferOffsets)
{
   panvk_cmd_begin_end_xfb(commandBuffer, firstCounterBuffer, counterBufferCount,
                           pCounterBuffers, pCounterBufferOffsets, true);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdEndTransformFeedbackEXT)(
   VkCommandBuffer commandBuffer, uint32_t firstCounterBuffer,
   uint32_t counterBufferCount, const VkBuffer *pCounterBuffers,
   const VkDeviceSize *pCounterBufferOffsets)
{
   panvk_cmd_begin_end_xfb(commandBuffer, firstCounterBuffer, counterBufferCount,
                           pCounterBuffers, pCounterBufferOffsets, false);
}
