/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：VK-GTS-TESS、VK-GTS-STATS
 */

/* 细分链的参数上传、细分器派发与调试转储。原在 panvk_vX_cmd_gs.c。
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

/* 细分的参数超过 32 位或补丁数为 0 时丢弃这次绘制。每种原因前 4 次记，之后每
 * 1024 次记一次，写法照 cmd_gs.c 的 direct_params_skip。日志写对象（命令缓冲）、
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
      if (!panvk_per_arch(cmd_launch_sw_vs)(cmdbuf, sw, sw_desc.res_table, draw))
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

   panvk_per_arch(tess_prims_generated_query)(cmdbuf, tcs, tes, addrs->out_draws);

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

   panvk_per_arch(tess_prims_generated_query)(cmdbuf, tcs, tes, addrs->tess.out_draws);

   return true;
}
