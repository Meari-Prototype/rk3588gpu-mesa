/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：VK-GTS-GEOM、VK-GTS-TESS
 */

/* 流输出写记录与多边形模式跟踪读回（RK_GS_XFB_TRACE 与
 * PANVK_DEBUG=polygon_mode_{positions,draw,readback}）。原在 panvk_vX_cmd_gs.c。
 * include 列表沿用 panvk_vX_cmd_gs.c，使编译上下文与原处一致。 */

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

void
panvk_per_arch(gs_params_set_xfb_trace)(struct panvk_gs_direct_params *params,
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
uint32_t
panvk_per_arch(gs_params_set_polygon_mode_trace)(struct panvk_gs_direct_params *params,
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
