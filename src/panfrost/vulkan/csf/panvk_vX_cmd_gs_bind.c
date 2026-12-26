/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：VK-GTS-GEOM、VK-GTS-TESS
 */

/* 内部直通几何着色器与多边形模式几何着色器的按需绑定。原在 panvk_vX_cmd_gs.c。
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
 * 照 cmd_gs.c 的 gs_skip：每种原因前 4 次、之后每 1024 次记一次，写对象（命令缓冲）、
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
 * （编制时算出，见 panvk_vX_shader_variants.c 的片元一支）。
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
      tes ? panvk_per_arch(tess_gs_input_prim)(cmdbuf, tes)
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
            "tess eval, barycentric", panvk_per_arch(tess_gs_input_prim)(cmdbuf, tes), fs);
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
                                      panvk_per_arch(tess_gs_input_prim)(cmdbuf, tes), NULL);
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
