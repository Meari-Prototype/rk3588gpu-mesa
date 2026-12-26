/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * pan_cmdstream.c 里几何着色器一路的绘制接线（拆分方案 v2 #24，原样搬出）：几何链各级的计算派发
 * 与整条链的接线、绑着几何着色器的绘制与选路、DrawAuto 在 CPU 上的顶点数、管线统计的输入装配
 * 统计、间接绘制在 panfrost_draw_vbo 开头的回退。
 *
 * 与 pan_cmdstream.c 同在 files_panfrost_vx 里按架构编，每个架构都编；v10 起才有的部分照原文包在
 * #if PAN_ARCH >= 10 里。代码原样搬来，只去掉了跨文件被调的七个函数的 static；跨文件的原型与
 * 带架构后缀的别名在 pan_cmdstream_priv.h，调用点照写原名。include 段照抄 pan_cmdstream.c，让搬来
 * 的代码与原处的编译上下文（宏与内联函数）相同，只去掉 pan_precomp.h 一条：搬来的代码不用它，留着
 * 会引出 libpan_dgc.h 里 static 函数未用的告警。
 */
// 文档：D3D-GSSO、D3D-PIPE-QRY、D11-PIPE-INDIR

#include <inttypes.h>

#include "gallium/auxiliary/util/u_blend.h"
#include "pipe/p_defines.h"
#include "pipe/p_state.h"
#include "util/macros.h"
#include "util/u_draw.h"
#include "util/u_helpers.h"
#include "util/u_memory.h"
#include "util/u_prim.h"
#include "util/u_sample_positions.h"
#include "util/u_vbuf.h"
#include "util/u_viewport.h"
#include "util/perf/cpu_trace.h"

#include "decode.h"

#include "genxml/gen_macros.h"

#include "pan_afbc.h"
#include "pan_mod_conv_cso.h"
#include "pan_blend.h"
#include "pan_bo.h"
#include "pan_cmdstream.h"
#include "pan_cmdstream_priv.h"
#include "pan_context.h"
#include "pan_csf.h"
#include "pan_depth_bias.h"
#include "pan_fb_preload.h"
#include "pan_fb_size.h"
#include "pan_format.h"
#include "pan_gpu_va_only.h"
#include "pan_gs.h"
#include "pan_index_range.h"
#include "pan_vb_range.h"
#include "pan_jm.h"
#include "pan_job.h"
#include "pan_launch_guard.h"
#include "pan_min_lod.h"
#include "PanDrawState.h"
#include "pan_pool.h"
#include "pan_push_const.h"
#include "pan_resource.h"
#include "pan_samples.h"
#include "pan_screen.h"
#include "pan_shader.h"
#include "pan_sidefx.h"
#include "pan_so_stats.h"
#include "pan_tess.h"
#include "pan_tess_chain.h"
#include "pan_tess_cull.h"
#include "pan_tess_plan.h"
#include "pan_tess_stats.h"
#include "pan_tex2d_from_buf.h"
#include "pan_texture.h"
#include "pan_util.h"
#include "pan_desc.h"

/* 上游 static 的垫片：搬来的代码照写原名，由下面的别名换成 pan_cmdstream.c 末尾的 <名字>_shim
 *（垫片再经 pan_cmdstream_priv.h 的别名带架构后缀）。只在 .c 里写：pan_cmdstream_priv.h 也被
 * pan_cmdstream.c 包含，写进头会把上游函数本身改名。 */
#define panfrost_emit_compute_shader_meta panfrost_emit_compute_shader_meta_shim
#define panfrost_emit_images panfrost_emit_images_shim
#define panfrost_emit_ssbos panfrost_emit_ssbos_shim
#define panfrost_emit_const_buf panfrost_emit_const_buf_shim
#define panfrost_emit_texture_descriptors panfrost_emit_texture_descriptors_shim
#define panfrost_emit_sampler_descriptors panfrost_emit_sampler_descriptors_shim
#define panfrost_update_shader_state panfrost_update_shader_state_shim
#define panfrost_update_state_3d panfrost_update_state_3d_shim
#define panfrost_increase_vertex_count panfrost_increase_vertex_count_shim
#define panfrost_update_active_prim panfrost_update_active_prim_shim
#define prepare_draw prepare_draw_shim

#if PAN_ARCH >= 10
/* 几何着色器某一级（count、pre-GS、主 GS）的计算派发。程序以 COMPUTE 的身份运行，
 * sysval / UBO / 纹理 / 采样器取 GEOMETRY 阶段（d3d10umd 把 GS 的常量缓冲、资源绑到
 * GEOMETRY），所以描述符发到 batch->*[GEOMETRY]，ctx->prog[GEOMETRY] 临时指向这个程序。
 * instances 是网格 y（主 GS 按（图元，实例）派发）。grid_addr 非 0 时工作组数在 GPU
 * 内存里（setup 内核写的），groups_x 与 instances 不读 */
static void
panfrost_gs_dispatch(struct panfrost_batch *batch,
                     struct panfrost_compiled_shader *cs, unsigned wg_x,
                     unsigned groups_x, unsigned instances, uint64_t grid_addr)
{
   struct panfrost_context *ctx = batch->ctx;
   const unsigned wg[3] = {wg_x, 1, 1};
   const unsigned grid[3] = {groups_x, instances, 1};

   /* 计算类 sysval（工作组数 / 工作组大小 / 维数）从 ctx->compute_grid 取，只在
    * launch_grid 里有值；这里按本次派发临时给一份，避免程序用到时读空指针。poly 拆出
    * 的程序按参数缓冲里的网格判越界，不读工作组数 */
   const struct pipe_grid_info grid_info = {
      .work_dim = 2,
      .block = {wg_x, 1, 1},
      .grid = {groups_x, instances, 1},
   };
   const struct pipe_grid_info *saved_grid = ctx->compute_grid;

   ctx->prog[MESA_SHADER_GEOMETRY] = cs;
   ctx->compute_grid = &grid_info;
   uint64_t spd = panfrost_emit_compute_shader_meta(batch, MESA_SHADER_GEOMETRY);
   batch->uniform_buffers[MESA_SHADER_GEOMETRY] = panfrost_emit_const_buf(
      batch, MESA_SHADER_GEOMETRY,
      &batch->nr_uniform_buffers[MESA_SHADER_GEOMETRY],
      &batch->push_uniforms[MESA_SHADER_GEOMETRY],
      &batch->nr_push_uniforms[MESA_SHADER_GEOMETRY]);
   ctx->compute_grid = saved_grid;

   GENX(csf_launch_gs_compute)(batch, MESA_SHADER_COMPUTE, MESA_SHADER_GEOMETRY,
                               spd, cs->info.work_reg_count,
                               cs->info.cs.allow_merging_workgroups, wg, grid,
                               0, grid_addr);
   batch->compute_count++;
}

/* 几何链的派发本体：参数上传、各级程序的描述符与常量、setup 内核、count 着色器、
 * 前缀和、pre-GS、主 GS，最后是 rast 段。批次由调用方取好——普通几何绘制在
 * panfrost_gs_single_draw 里取；细分接几何着色器时用细分链的批次，整链在同一批里
 * 运行完（几何链的输入是细分链刚写的索引与输出绘制参数）。直接绘制的 heap 装不装得下
 * 由调用方核（panfrost_gs_heap_fits）。
 *
 * 各段做什么、什么条件下存在，见 panfrost_gs_single_draw 的注释与
 * rk3588gpu-win/docs/d3d-umd/gs-so/gs-compile/design.md。 */
void
panfrost_gs_dispatch_chain(struct pipe_context *pipe,
                           struct panfrost_batch *batch, unsigned drawid,
                           struct panfrost_gs_plan *plan)
{
   struct panfrost_context *ctx = pan_context(pipe);

   if (!panfrost_gs_plan_upload(batch, plan))
      return;

   /* TLS：几个程序都用本批次的线程本地存储。前缀和与 setup、展开内核是 libpan 的
    * 预生成程序，TLS / WLS 由 panfrost_launch_precomp 自己按它的大小取 */
   struct panfrost_compiled_shader *progs[] = {plan->vs_sw, plan->count_shader,
                                               plan->pre_gs, plan->main, plan->rast};
   for (unsigned i = 0; i < ARRAY_SIZE(progs); ++i) {
      if (progs[i])
         batch->stack_size = MAX2(batch->stack_size, progs[i]->info.tls_size);
   }

   /* 光栅化的是 GS 的输出图元：FS 变体（点精灵坐标、线平滑）、tiler 状态按它取。FS 的
    * varying 描述符跟着 VS 的输出布局走（panfrost_emit_varying_descriptors），rast 的与
    * 原 VS 不同，要重发 */
   panfrost_update_active_prim(ctx, &plan->rast_info);
   ctx->dirty_shader[MESA_SHADER_FRAGMENT] |= PAN_DIRTY_STAGE_SHADER;

   /* 0. 图元重启与数量在 GPU 内存里的绘制：展开内核（带重启时）与 setup 内核按绘制
    * 命令改写两个参数缓冲（pan_csf.c 的 csf_gs_setup），之后各级按 GPU 上的网格丢掉
    * 多出来的线程，或直接按 setup 内核写的工作组数派发。 */
   if (plan->restart || plan->dynamic) {
      GENX(csf_gs_setup)(batch, plan);
      batch->compute_count += plan->restart ? 2 : 1;
   }

   /* 1. VS 软件变体：sysval 的绘制参数按原绘制填。软件变体的顶点号 = 索引（或线程
    * 号）+ load_first_vertex（pan_gs.c 的 panfrost_gs_vs_sw_nir）：带索引时
    * first_vertex 是基准顶点，不带索引时是起始顶点，GLOBAL_ATTRIBUTE_OFFSET 恒 0。
    * 起始实例经 panfrost_set_base_instance 进属性描述符的偏移
    * （panfrost_emit_vertex_data），软件变体与 IDVS 绘制读同一份表；SV_InstanceID
    * 是 0 起的派发线程 y。间接绘制的起始顶点与起始实例在命令里：两项按 0 上传，派发
    * 之前由命令流从命令里补（csf_patch_sw_vs_draw_params）。
    *
    * 输入是细分输出时都是 0：索引在 heap 里从 0 起、属性一个也不读（域软件变体按
    * 索引取域点，控制点来自外壳输出缓冲），顶点输出缓冲按位置号排。 */
   const bool indirect_vs = plan->dynamic && !plan->from_tess;
   const unsigned base_offset =
      plan->from_tess || indirect_vs ? 0
      : plan->index_size             ? (unsigned)plan->index_bias
                                     : plan->start;
   const unsigned attr_offset = 0;

   ctx->vertex_count = plan->vs_count;
   ctx->instance_count = plan->instances;
   ctx->base_vertex = 0;
   panfrost_set_base_instance(ctx, indirect_vs ? 0 : plan->start_instance);
   ctx->first_vertex = base_offset;
   ctx->offset_start = attr_offset;
   ctx->padded_count = plan->vs_count;
   ctx->drawid = drawid;

   /* 间接绘制要在命令流里改写这一份属性表：新发一份，不改动前面绘制还在读的那份 */
   if (indirect_vs && ctx->vertex && ctx->vertex->per_instance_mask)
      ctx->dirty |= PAN_DIRTY_VERTEX;

   panfrost_update_state_3d(batch);
   panfrost_update_shader_state(batch, MESA_SHADER_VERTEX);

   struct panfrost_compiled_shader *vs = ctx->prog[MESA_SHADER_VERTEX];
   uint64_t saved_rsd = batch->rsd[MESA_SHADER_VERTEX];
   uint64_t saved_ubo = batch->uniform_buffers[MESA_SHADER_VERTEX];
   uint64_t saved_push = batch->push_uniforms[MESA_SHADER_VERTEX];
   unsigned saved_nr_push = batch->nr_push_uniforms[MESA_SHADER_VERTEX];
   unsigned saved_nr_ubos = batch->nr_uniform_buffers[MESA_SHADER_VERTEX];

   if (plan->vs_sw) {
      const unsigned wg[3] = {1, 1, 1};
      const unsigned grid[3] = {plan->vs_count, plan->instances, 1};

      /* 第一段的资源取哪一阶段：输入是细分输出时是域的软件变体，常量、纹理、
       * 采样器、图像与 SSBO 都取 TESS_EVAL 的绑定（前端按域阶段绑）；其余是应用
       * 顶点着色器的软件变体，取 VERTEX。程序身份两路都是顶点阶段（软件变体按
       * 非 IDVS 的顶点程序编、按计算作业派发），只有 res_stage 不同。 */
      const mesa_shader_stage res_stage =
         plan->from_tess ? MESA_SHADER_TESS_EVAL : MESA_SHADER_VERTEX;

      ctx->prog[MESA_SHADER_VERTEX] = plan->vs_sw;
      ctx->prog[res_stage] = plan->vs_sw;
      batch->rsd[MESA_SHADER_VERTEX] =
         panfrost_emit_compute_shader_meta(batch, MESA_SHADER_VERTEX);
      batch->uniform_buffers[res_stage] = panfrost_emit_const_buf(
         batch, res_stage, &batch->nr_uniform_buffers[res_stage],
         &batch->push_uniforms[res_stage],
         &batch->nr_push_uniforms[res_stage]);

      if (indirect_vs) {
         GENX(csf_patch_sw_vs_draw_params)(batch, plan->unroll_in_draw,
                                           plan->vertex_base_word,
                                           plan->instance_word);
      }

      GENX(csf_launch_gs_compute)(batch, MESA_SHADER_VERTEX, res_stage,
                                  batch->rsd[MESA_SHADER_VERTEX],
                                  plan->vs_sw->info.work_reg_count, true, wg,
                                  grid, attr_offset,
                                  plan->dynamic ? plan->unroll_wg : 0);
      batch->compute_count++;
   }

   /* 之后都是 GS 拆出的程序：sysval 的绘制参数按 rast 绘制填（顶点号从 0 起） */
   ctx->vertex_count = plan->rast_count;
   ctx->instance_count = plan->rast_instances;
   ctx->first_vertex = 0;
   ctx->offset_start = 0;
   ctx->padded_count = plan->rast_count;

   /* GEOMETRY 阶段的纹理 / 采样器 / 图像 / SSBO，各程序共用（纹理表按 rast 的纹理数分配） */
   ctx->prog[MESA_SHADER_GEOMETRY] = plan->rast;
   batch->textures[MESA_SHADER_GEOMETRY] =
      panfrost_emit_texture_descriptors(batch, MESA_SHADER_GEOMETRY);
   batch->samplers[MESA_SHADER_GEOMETRY] =
      panfrost_emit_sampler_descriptors(batch, MESA_SHADER_GEOMETRY);
   batch->images[MESA_SHADER_GEOMETRY] =
      ctx->image_mask[MESA_SHADER_GEOMETRY]
         ? panfrost_emit_images(batch, MESA_SHADER_GEOMETRY)
         : 0;
   batch->ssbos[MESA_SHADER_GEOMETRY] =
      panfrost_emit_ssbos(batch, MESA_SHADER_GEOMETRY);

   /* 2. count 着色器、3. 前缀和、4. pre-GS、5. 主 GS。输出数量可变 + 流输出时两级都
    * 派发：count 着色器写 count 缓冲，前缀和就地换算成包含式前缀和，pre-GS 读最后一项
    * 当总数（算还能写几个整图元）、rast 按 xfb_verts 截断。每一级派发前都补上一级的
    * 等待与缓存维护（pan_csf.c 的 csf_xfb_barrier），顺序不能换 */
   const uint64_t gs_grid = plan->dynamic ? plan->unroll_wg + 16 : 0;

   if (plan->count_shader)
      panfrost_gs_dispatch(batch, plan->count_shader, plan->count_wg_size,
                           plan->count_groups, plan->instances, gs_grid);
   if (plan->prefix_sum_words) {
      GENX(csf_gs_prefix_sum)(batch, plan->prefix_sum_words,
                              plan->geometry_params);
      batch->compute_count++;
   }
   if (plan->pre_gs)
      panfrost_gs_dispatch(batch, plan->pre_gs, 1, 1, 1, 0);
   if (plan->main)
      panfrost_gs_dispatch(batch, plan->main, plan->main_wg_size,
                           plan->main_groups, plan->instances, gs_grid);

   /* 6. rast VS：顶点着色器换成 rast（程序描述符、VS 输出布局），资源仍取 GEOMETRY */
   ctx->prog[MESA_SHADER_GEOMETRY] = plan->rast;
   batch->uniform_buffers[MESA_SHADER_GEOMETRY] = panfrost_emit_const_buf(
      batch, MESA_SHADER_GEOMETRY,
      &batch->nr_uniform_buffers[MESA_SHADER_GEOMETRY],
      &batch->push_uniforms[MESA_SHADER_GEOMETRY],
      &batch->nr_push_uniforms[MESA_SHADER_GEOMETRY]);
   ctx->prog[MESA_SHADER_VERTEX] = plan->rast;
   batch->rsd[MESA_SHADER_VERTEX] =
      panfrost_emit_compute_shader_meta(batch, MESA_SHADER_VERTEX);
   panfrost_update_shader_state(batch, MESA_SHADER_FRAGMENT);
   panfrost_clean_state_3d(ctx);

   panfrost_increase_vertex_count(batch, plan->rast_count);

   /* 绘制范围为空的这一笔（探针不绑渲染目标、不设视口的那几项）光栅化与片元都没有
    * 产物：范围收成 [0, 1) 让片元作业发得出去，见
    * panfrost_batch_empty_fb_rast_range */
   panfrost_batch_empty_fb_rast_range(batch);

   /* RasterizedStream 不在程序写到的流中：这一次 IDVS 按丢弃光栅化发（流输出的写在
    * 位置段里仍然执行） */
   ctx->gs_rast_discard = plan->rast_stream_off;
   GENX(csf_launch_gs_rast)(batch, &plan->rast_info, drawid, plan->draw_params,
                            plan->index_buffer, plan->index_buffer_size,
                            plan->rast_count, plan->rast_instances,
                            plan->so_used != 0 ||
                               (plan->dynamic &&
                                ctx->uncompiled[MESA_SHADER_GEOMETRY]
                                   ->gs->info.atomic_result_words != 0));
   ctx->gs_rast_discard = false;
   batch->draw_count++;

   /* 换回原 VS。下一次普通绘制要按原 VS 重发 FS 的 varying 描述符与 VS 程序描述符；
    * 间接绘制改写过的属性表也要重发 */
   ctx->prog[MESA_SHADER_VERTEX] = vs;
   ctx->prog[MESA_SHADER_GEOMETRY] = NULL;
   batch->rsd[MESA_SHADER_VERTEX] = saved_rsd;
   batch->uniform_buffers[MESA_SHADER_VERTEX] = saved_ubo;
   batch->push_uniforms[MESA_SHADER_VERTEX] = saved_push;
   batch->nr_push_uniforms[MESA_SHADER_VERTEX] = saved_nr_push;
   batch->nr_uniform_buffers[MESA_SHADER_VERTEX] = saved_nr_ubos;
   ctx->dirty_shader[MESA_SHADER_VERTEX] |= PAN_DIRTY_STAGE_SHADER;
   ctx->dirty_shader[MESA_SHADER_FRAGMENT] |= PAN_DIRTY_STAGE_SHADER;
   if (indirect_vs && ctx->vertex && ctx->vertex->per_instance_mask)
      ctx->dirty |= PAN_DIRTY_VERTEX;

   panfrost_gs_log_draw(batch, plan);
}

/* 剪空时这一笔在光栅化之前还有没有应用可见的结果（pan_tess_cull.h 的
 * pan_tess_cull_decide 的 stage_side_effects）：管线统计查询正在计数，或参与这一笔的
 * 顶点、几何（tess 为真时再加外壳、域）槽里的着色器写外部内存。内部直通几何着色器
 * 不写外部内存，写的是改路之前的顶点着色器，按顶点槽判。 */
bool
panfrost_prerast_side_effects(const struct panfrost_context *ctx, bool tess)
{
   static const mesa_shader_stage stages[] = {
      MESA_SHADER_VERTEX,
      MESA_SHADER_GEOMETRY,
      MESA_SHADER_TESS_CTRL,
      MESA_SHADER_TESS_EVAL,
   };
   const unsigned count = tess ? 4 : 2;

   if (ctx->pipeline_stats_query)
      return true;

   for (unsigned i = 0; i < count; i++) {
      const struct panfrost_uncompiled_shader *so = ctx->uncompiled[stages[i]];

      if (so && so->writes_external_memory)
         return true;
   }

   return false;
}

/* 几何着色器的一次绘制（GS 默认打开，RK_GS=0 关闭），直接绘制（带索引、实例化）与
 * 间接绘制（含 DrawAuto）都走这里。照 Asahi（agx_state.c agx_batch_geometry_params、
 * agx_launch_gs_prerast 与之后的光栅化段）与 PanVK（csf/panvk_vX_cmd_gs.c）：
 *   0. 带图元重启或数量在 GPU 内存里时先发展开内核与 setup 内核（pan_csf.c 的
 *      csf_gs_setup）；
 *   1. VS 软件变体：VERTEX 阶段程序走 RUN_COMPUTE，每索引 / 顶点位置一个线程、每实例
 *      一行，输出写顶点输出缓冲；带索引时从应用的索引缓冲（或展开后的那一块）在 GPU
 *      上取索引（panfrost_gs_vs_sw_nir），GLOBAL_ATTRIBUTE_OFFSET = 0；
 *   2. count 着色器（只在输出数量可变且带流输出时）：网格同主 GS，写 count 缓冲；
 *   3. 前缀和：每个 count 字一个工作组，把 count 缓冲就地换算成前缀和；
 *   4. pre-GS：1×1×1（推进流输出偏移、累加计数）；
 *   5. 主 GS：只有动态拓扑才有，工作组 64，网格（⌈图元数 / 64⌉，实例数）；
 *   6. rast VS：IDVS 绘制，数量从 poly_geometry_params.draw 读。
 * 直接绘制的工作组数在 CPU 上定，为 0 的级不派发（panfrost_gs_plan_init）；间接绘制的
 * 工作组数由 setup 内核写。indirect 非空时这是间接调用的第 index 笔（命令地址 =
 * 参数缓冲 + offset + index × stride，DrawAuto 的命令由命令流在本批里算好）。 */
static void
panfrost_gs_single_draw(struct pipe_context *pipe,
                        const struct pipe_draw_info *info, unsigned drawid,
                        const struct pipe_draw_start_count_bias *draw,
                        const struct pipe_draw_indirect_info *indirect,
                        unsigned index)
{
   struct panfrost_context *ctx = pan_context(pipe);
   const struct panfrost_gs_input in = {.draw = draw};
   struct panfrost_gs_plan plan;

   if (!panfrost_gs_plan_init(ctx, info, &in, &plan))
      return;

   struct panfrost_batch *batch = prepare_draw(pipe, &plan.rast_info);
   if (!batch) {
      mesa_loge("prepare_draw failed");
      return;
   }

   /* 不带流输出、顶点与几何着色器不写外部内存、没有管线统计查询时这一笔没有应用可见
    * 的结果，画面全被剪掉时整条链都不用运行。有其中之一时必须运行：rast VS 的光栅化可以丢，
    * 流输出、内存写与统计不能丢（D3D 的 RasterizedStream 与光栅化无关）。
    * 判据与细分接几何着色器是同一条（pan_tess_cull.h 的 pan_tess_cull_decide）：写得
    * 出去的槽是声明用到且绑着目标的那些（pan_tess_cull_written_so_slots）；结论为
    * PAN_TESS_CULL_RAST 时各段（含写流输出的那一次 IDVS）仍然派发。RasterizedStream
    * 不在程序写到的流中时同样算丢弃光栅化。线框的捕获遍（ctx->wireframe_capture）
    * 不跳过：它要执行流输出、内存写与统计，光栅化由命令流丢弃。不能用
    * panfrost_batch_skip_rasterization：
    * 它还判 batch->rsd[VERTEX] 为 0，那要到下面 panfrost_update_shader_state 之后才有，
    * 新批次在这里恒为 0。 */
   if (!ctx->wireframe_capture &&
       pan_tess_cull_decide(ctx->rasterizer->base.rasterizer_discard ||
                               plan.rast_stream_off,
                            batch->scissor_culls_everything,
                            pan_tess_cull_written_so_slots(plan.so_used,
                                                           plan.so_bound),
                            panfrost_prerast_side_effects(ctx, false)) ==
          PAN_TESS_CULL_DRAW)
      return;

   /* 直接绘制时每批 heap 装不下这次的缓冲：交掉当前批次换新的（新批次 heap 为空；
    * prepare_draw 重新取批次、重发视口）。间接绘制的缓冲在细分 heap 里由 GPU 分 */
   if (!plan.dynamic &&
       !panfrost_gs_heap_fits(batch, plan.heap_bytes +
                                      ALIGN_POT(plan.atomic_bytes, 16))) {
      panfrost_get_fresh_batch_for_fbo(ctx, "Geometry shader heap full");
      batch = prepare_draw(pipe, &plan.rast_info);
      if (!batch) {
         mesa_loge("prepare_draw failed");
         return;
      }
   }

   if (indirect) {
      plan.unroll_in_draw = panfrost_indirect_command(batch, info, indirect);
      if (!plan.unroll_in_draw)
         return;
      plan.unroll_in_draw += (uint64_t)index * indirect->stride;
   }

   panfrost_gs_dispatch_chain(pipe, batch, drawid, &plan);
}

#endif

/* 绑着几何着色器（GS 默认打开，RK_GS=0 关闭）的绘制：带索引（GPU 取索引，图元重启
 * 在 GPU 上展开）、实例化、间接绘制与 DrawAuto（数量在 GPU 内存里）、邻接图元、
 * 流输出与输出数量可变的 GS（count 着色器 + 前缀和）都走几何链。GS 只在 v10+ 打开
 *（panfrost_screen::gs_enabled），旧架构走不到这里。一次间接调用的多笔绘制在 CPU 上
 * 逐笔接链（笔数在 CPU 上；笔数在 GPU 缓冲里的已在 panfrost_draw_vbo 开头回退）。 */
static void
panfrost_gs_draw_vbo(struct pipe_context *pipe,
                     const struct pipe_draw_info *info, unsigned drawid_offset,
                     const struct pipe_draw_indirect_info *indirect,
                     const struct pipe_draw_start_count_bias *draws,
                     unsigned num_draws)
{
   struct panfrost_context *ctx = pan_context(pipe);

   /* 跳过日志里的顶点数取第一个 draw 的；间接绘制的 draws 是占位，写 0 */
   if (!panfrost_gs_draw_supported(ctx, info,
                                   !indirect && num_draws ? draws[0].count : 0))
      return;

#if PAN_ARCH >= 10
   if (indirect) {
      const unsigned n = indirect->buffer ? indirect->draw_count : 1;

      for (unsigned i = 0; i < n; i++)
         panfrost_gs_single_draw(pipe, info, drawid_offset + i, NULL, indirect,
                                 i);
      return;
   }

   unsigned drawid = drawid_offset;

   for (unsigned i = 0; i < num_draws; i++) {
      if (draws[i].count)
         panfrost_gs_single_draw(pipe, info, drawid, &draws[i], NULL, 0);

      if (info->increment_draw_id)
         drawid++;
   }
#endif
}

/* 要经几何链、几何槽临时换一份内部几何着色器的非补丁绘制：没有应用几何着色器时的
 * 内部直通几何着色器（选路见 pan_sidefx.h 的 pan_draw_gs_route），以及线框光栅遍的
 * 多边形模式或线框几何着色器（pan_wireframe_passes）。绑 gs，照应用绑了几何着色器时
 * 的路径发一次绘制，再换回调用前几何槽里的状态（没有应用几何着色器时是 NULL）。顶点
 * 着色器由几何链第一步的软件顶点着色器执行，写每个顶点每个实例（带索引时每个索引）
 * 一次；rast 重新运行的是这份几何着色器本身。
 *
 * 绑定与换回都会置几何阶段的着色器脏位。换回后脏位恢复成绑之前的取值：之后的普通
 * 绘制不因为这一次绑定多发几何阶段的命令，命令流逐条不变。
 *
 * gs 为 NULL 时（无法创建内部几何着色器，原因已按几何着色器的口径限次写出）丢弃这笔
 * 绘制，不改回硬件顶点着色器。 */
void
panfrost_gs_bound_draw(struct pipe_context *pipe,
                       struct panfrost_uncompiled_shader *gs,
                       bool polygon_mode,
                       const struct pipe_draw_info *info,
                       unsigned drawid_offset,
                       const struct pipe_draw_indirect_info *indirect,
                       const struct pipe_draw_start_count_bias *draws,
                       unsigned num_draws)
{
   struct panfrost_context *ctx = pan_context(pipe);
   struct panfrost_uncompiled_shader *saved_gs;
   unsigned saved_dirty;

   if (!gs)
      return;

   saved_gs = ctx->uncompiled[MESA_SHADER_GEOMETRY];
   saved_dirty = ctx->dirty_shader[MESA_SHADER_GEOMETRY];
   ctx->base.bind_gs_state(&ctx->base, gs);
   /* 多边形模式几何着色器展开的线或点：读正反面的片段着色器换成读原三角形朝向的
    * 变体（片元键的 polygon_facing，panfrost_update_active_prim 重选）。深度偏移已在
    * 着色器里加过，光栅化的是线或点，硬件偏移按图元关掉（pan_depth_bias.h）；前后
    * 各重发一次深度模板描述符，不依赖几何链内部对图元类别的记账 */
   if (polygon_mode) {
      ctx->polygon_mode_gs = true;
      ctx->dirty |= PAN_DIRTY_ZS;
   }
   panfrost_gs_draw_vbo(pipe, info, drawid_offset, indirect, draws, num_draws);
   if (polygon_mode) {
      ctx->polygon_mode_gs = false;
      ctx->dirty |= PAN_DIRTY_ZS;
   }
   ctx->base.bind_gs_state(&ctx->base, saved_gs);
   ctx->dirty_shader[MESA_SHADER_GEOMETRY] = saved_dirty;
}

/* 经几何链的非补丁绘制按选路发：改路的绑内部直通几何着色器，其余是应用几何着色器 */
void
panfrost_gs_route_draw(struct pipe_context *pipe, enum pan_draw_gs_route route,
                       const struct pipe_draw_info *info,
                       unsigned drawid_offset,
                       const struct pipe_draw_indirect_info *indirect,
                       const struct pipe_draw_start_count_bias *draws,
                       unsigned num_draws)
{
   struct panfrost_context *ctx = pan_context(pipe);

   if (route == PAN_DRAW_GS_PASSTHROUGH) {
      const unsigned count = !indirect && num_draws ? draws[0].count : 0;

      panfrost_gs_bound_draw(pipe,
                             panfrost_gs_passthrough_state(ctx, info, count),
                             false, info, drawid_offset, indirect, draws,
                             num_draws);
   } else {
      panfrost_gs_draw_vbo(pipe, info, drawid_offset, indirect, draws,
                           num_draws);
   }
}

/* DrawAuto 在 CPU 上算顶点数的两种情形（pan_so_stats.h 的 pan_so_drawauto_vertices，
 * D3D 的 DrawAuto 只用 0 号槽的目标）：
 *  - 几何着色器模拟关着：偏移只在 CPU 上（硬件 XFB 程序一路，上游的做法），直接算；
 *  - 开着而这一笔要在 CPU 上回退（panfrost_draw_indirect_fallback）：偏移在 GPU 上，
 *    读回一次（照 asahi 的 agx_draw_vbo_from_xfb）。 */
static unsigned
panfrost_drawauto_cpu_count(struct panfrost_context *ctx,
                            struct pipe_stream_output_target *t)
{
   uint32_t offset = pan_so_target(t)->offset;

   if (pan_screen(ctx->base.screen)->gs_enabled)
      pipe_buffer_read(&ctx->base, pan_so_target(t)->offset_buf, 0,
                       sizeof(offset), &offset);

   const uint64_t filled = (uint64_t)t->buffer_offset + offset;
   const uint64_t end = (uint64_t)t->buffer_offset + t->buffer_size;
   const uint64_t off =
      (ctx->vb_mask & 1) ? ctx->vertex_buffers[0].buffer_offset : 0;
   const unsigned stride = ctx->vertex ? ctx->vertex->strides[0] : 0;

   return pan_so_drawauto_vertices(filled, end, off, stride);
}

/* 管线统计的输入装配统计计数（IAVertices、IAPrimitives、VSInvocations，以及按路径写
 * 的两格 C 或 HSInvocations，见 pan_tess_stats.h 的 pan_ia_stats_addrs）。Mali 没有
 * 这些硬件计数器；照 asahi 的 agx_ia_update 与 PanVK 的 update_ia_stats_query，每笔
 * 绘制发一次 libpan 的统计内核，在 GPU 上读这一笔的数量并累加进计数缓冲
 *（ctx->gs_stats），CPU 不读间接绘制的参数。直接绘制的三个字（数量、实例数、首个
 * 索引）由 CPU 写进批内存池；间接绘制的 draw 就是参数缓冲里这一笔的命令，DrawAuto 的
 * 命令由命令流算好（panfrost_indirect_command）。笔数在 GPU 缓冲里的间接绘制在
 * panfrost_draw_indirect_fallback 里换成直接绘制后再进来，在那时记。
 *
 * 带图元重启时内核在 GPU 上读索引，只数不是切断值的索引，图元按切断值分段算。索引
 * 缓冲取整个缓冲（首个索引在 draw 里），用户索引按这一笔的范围上传。
 *
 * 照 asahi 记在细分之前：补丁绘制记的是补丁，不是细分出来的图元。PSInvocations 不在
 * 这里：借遮挡计数通道，见 pan_context.c 的 get_query_result。分配失败时这一笔不记，
 * 限次写原因。 */
#if PAN_ARCH >= 10
static void
panfrost_ia_stats_fail(const struct pipe_draw_info *info, const char *why)
{
   static unsigned fail_cnt;
   const unsigned n = p_atomic_inc_return(&fail_cnt);

   if (n <= 4 || (n % 1024) == 0)
      mesa_loge("panfrost: pipeline statistics: draw (mode %s, %u instances) NOT"
                " counted for IAVertices / IAPrimitives / VSInvocations: %s"
                " (#%u of this kind)",
                u_prim_name(info->mode), info->instance_count, why, n);
}

void
panfrost_ia_stats(struct panfrost_context *ctx, const struct pipe_draw_info *info,
                  const struct pipe_draw_indirect_info *indirect,
                  const struct pipe_draw_start_count_bias *draws,
                  unsigned num_draws, enum pan_ia_stats_path path)
{
   const bool patches = info->mode == MESA_PRIM_PATCHES;

   /* 内核按 顶点数 ÷ 每补丁控制点数 算补丁数；控制点数为 0 的补丁绘制在细分链里
    * 不画（pan_tess_plan.h），这里也不记 */
   if (patches && !ctx->patch_vertices)
      return;

   if (!pan_gs_ensure_stats(ctx)) {
      panfrost_ia_stats_fail(info, "the counter buffer could not be created");
      return;
   }

   struct panfrost_batch *batch = panfrost_get_batch_for_fbo(ctx);
   if (!batch)
      return;

   struct panfrost_resource *stats = pan_resource(ctx->gs_stats);

   util_range_add(&stats->base, &stats->valid_buffer_range, 0,
                  sizeof(struct panfrost_gs_stats));
   panfrost_batch_write_rsrc(batch, stats, MESA_SHADER_VERTEX);

   const struct pan_ia_stats_addrs addrs =
      pan_ia_stats_addrs(stats->plane.base, path);
   struct pan_ia_stats_draw d = {
      .restart = info->index_size && info->primitive_restart,
      .restart_index = info->restart_index,
      .index_size_B = info->index_size,
      .prim = info->mode,
      .verts_per_patch = patches ? ctx->patch_vertices : 0,
   };

   /* 应用的索引缓冲：起点与整个缓冲的项数，越界的索引读 0（pan_index_range.h）。
    * BO 至少一页，项数为 0 时内核读第 0 项也不越过分配 */
   if (d.restart && !info->has_user_indices) {
      struct panfrost_resource *ib = pan_resource(info->index.resource);

      panfrost_batch_read_rsrc(batch, ib, MESA_SHADER_VERTEX);
      d.index_buffer = ib->plane.base;
      d.index_buffer_range_el =
         pan_index_range_el(info->index.resource->width0, 0, info->index_size);
   }

   if (indirect) {
      const uint64_t cmd = panfrost_indirect_command(batch, info, indirect);
      const unsigned n = indirect->buffer ? indirect->draw_count : 1;

      if (!cmd) {
         panfrost_ia_stats_fail(info, "the indirect draw command is unavailable");
         return;
      }

      for (unsigned i = 0; i < n; i++) {
         d.draw = cmd + (uint64_t)i * indirect->stride;
         GENX(csf_launch_ia_stats)(batch, &addrs, &d);
         batch->compute_count++;
      }
      return;
   }

   for (unsigned i = 0; i < num_draws; i++) {
      if (!draws[i].count || !info->instance_count)
         continue;

      uint32_t words[3] = {draws[i].count, info->instance_count, draws[i].start};

      /* 用户索引没有 GPU 地址：把这一笔读的索引上传到批内存池，首个索引设为 0 */
      if (d.restart && info->has_user_indices) {
         d.index_buffer = pan_pool_upload_aligned(
            &batch->pool.base,
            (const uint8_t *)info->index.user +
               (size_t)draws[i].start * info->index_size,
            (size_t)draws[i].count * info->index_size, 4);
         d.index_buffer_range_el = draws[i].count;
         words[2] = 0;

         if (!d.index_buffer) {
            panfrost_ia_stats_fail(info, "the user indices could not be uploaded");
            return;
         }
      }

      d.draw = pan_pool_upload_aligned(&batch->pool.base, words, sizeof(words), 4);
      if (!d.draw) {
         panfrost_ia_stats_fail(info, "the batch has no room for the draw words");
         return;
      }

      GENX(csf_launch_ia_stats)(batch, &addrs, &d);
      batch->compute_count++;
   }
}

/* 这一次绘制要不要记输入装配统计：管线统计查询进行中，且不是驱动内部的绘制
 *（u_blitter 的清除、拷贝等不是应用发出的绘制） */
bool
panfrost_ia_stats_active(const struct panfrost_context *ctx)
{
   return ctx->pipeline_stats_query && !ctx->internal_draws;
}
#endif

/* 间接绘制（含 DrawAuto）在 draw_vbo 开头的唯一回退：GPU 间接已覆盖的形态（普通
 * IDVS 间接绘制、几何链与细分链的 GPU 间接输入）仍然进入，下面几种在 CPU 上读参数后
 * 换成直接绘制（util_draw_indirect；DrawAuto 读一次偏移，panfrost_drawauto_cpu_count）：
 *  - 架构没有 GPU 间接绘制（PAN_GPU_SUPPORTS_DRAW_INDIRECT，v10 以下）；
 *  - 笔数在 GPU 缓冲里（indirect_draw_count）；
 *  - DrawAuto 的目标末尾越过 2^31（命令流的逐位除法按有符号 32 位比较）；
 *  - 几何着色器模拟关着（RK_GS=0），顶点着色器带流输出声明并绑着目标：流输出由硬件
 *    XFB 程序写（panfrost_launch_xfb），它按 CPU 上的顶点数派发，只在直接绘制一路发。
 * 几何着色器模拟关着时 DrawAuto 的偏移只在 CPU 上（硬件 XFB 程序一路），按 CPU 偏移
 * 算顶点数，不读回。返回真表示这一笔已经处理完。回退写原因（对象、形态与原因），同一
 * 原因头 4 次之后每 1024 次一行。 */
bool
panfrost_draw_indirect_fallback(struct pipe_context *pipe,
                                const struct pipe_draw_info *info,
                                unsigned drawid_offset,
                                const struct pipe_draw_indirect_info *indirect)
{
   struct panfrost_context *ctx = pan_context(pipe);
   struct pipe_stream_output_target *t = indirect->count_from_stream_output;
   const bool gs_on = pan_screen(pipe->screen)->gs_enabled;
   const struct panfrost_uncompiled_shader *vs_cso =
      ctx->uncompiled[MESA_SHADER_VERTEX];
   const char *why = NULL;

   if (!PAN_GPU_SUPPORTS_DRAW_INDIRECT)
      why = "this architecture has no GPU indirect draw";
   else if (indirect->indirect_draw_count)
      why = "the draw count is in a GPU buffer";
   else if (t && !indirect->buffer &&
            (uint64_t)t->buffer_offset + t->buffer_size > INT32_MAX)
      why = "the DrawAuto stream output target ends beyond 2^31 bytes";
   else if (!gs_on && vs_cso && vs_cso->xfb &&
            panfrost_gs_so_bound_slots(ctx) != 0)
      why = "the vertex shader stream output is written by the XFB program, "
            "which is launched with a CPU vertex count (RK_GS=0)";

   const bool drawauto = t && !indirect->buffer;

   if (!why && !(drawauto && !gs_on))
      return false;

   if (why) {
      static unsigned counter;
      const unsigned n = p_atomic_inc_return(&counter);

      if (n <= 4 || (n % 1024) == 0)
         mesa_logw("panfrost: indirect draw (mode %s, %s, args buffer %p +"
                   " offset %u, %u draws) read on the CPU: %s (#%u of this"
                   " kind)",
                   u_prim_name(info->mode),
                   drawauto ? "DrawAuto" : "argument buffer",
                   (void *)indirect->buffer, indirect->offset,
                   indirect->draw_count, why, n);
   }

   if (drawauto) {
      const struct pipe_draw_start_count_bias draw = {
         .start = 0,
         .count = panfrost_drawauto_cpu_count(ctx, t),
      };

      if (draw.count)
         pipe->draw_vbo(pipe, info, drawid_offset, NULL, &draw, 1);
   } else {
      util_draw_indirect(pipe, info, drawid_offset, indirect);
   }

   return true;
}
