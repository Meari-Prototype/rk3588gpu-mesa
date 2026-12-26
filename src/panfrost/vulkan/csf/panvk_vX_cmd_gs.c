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

#include "panvk_cmd_gs_priv.h"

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
void
panvk_per_arch(tess_prims_generated_query)(struct panvk_cmd_buffer *cmdbuf,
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
enum mesa_prim
panvk_per_arch(tess_gs_input_prim)(const struct panvk_cmd_buffer *cmdbuf,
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
   panvk_per_arch(gs_params_set_xfb_trace)(&params, cmdbuf, gsi, geometry_params.cpu,
                           params.input_primitives, false);
   const uint32_t polygon_mode_rec = panvk_per_arch(gs_params_set_polygon_mode_trace)(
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

      input_prim = panvk_per_arch(tess_gs_input_prim)(cmdbuf, tes);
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
   panvk_per_arch(gs_params_set_xfb_trace)(&params, cmdbuf, gsi, geometry_params.cpu, 0, true);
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
 * （pan_gs_draw.h 的 pan_gs_index_value_end64），由 heap 的大小保证：输出索引缓冲从 heap 里分，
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
bool
panvk_per_arch(cmd_launch_sw_vs)(struct panvk_cmd_buffer *cmdbuf,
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
   } else if (!panvk_per_arch(cmd_launch_sw_vs)(cmdbuf, sw, sw_desc.res_table, draw)) {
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
