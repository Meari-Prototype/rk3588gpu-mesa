/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * pan_cmdstream.c 里补丁拓扑（细分）一路的绘制接线（拆分方案 v2 #24，原样搬出）：补丁绘制的跳过
 * 原因、细分链的单笔绘制（软件顶点与外壳、细分器、rast 段）、改路后几何槽的恢复、按形态与线框
 * 遍数分流的一遍与入口 panfrost_tess_draw_vbo。线框的几个判定与光栅遍的统计摘挂留在
 * pan_cmdstream.c（panfrost_draw_vbo 也用），经 pan_cmdstream_priv.h 调。
 *
 * 与 pan_cmdstream.c 同在 files_panfrost_vx 里按架构编，每个架构都编；v10 起才有的部分照原文包在
 * #if PAN_ARCH >= 10 里。代码原样搬来，只去掉了 panfrost_tess_draw_vbo 的 static（panfrost_draw_vbo
 * 跨文件调它）；跨文件的原型与带架构后缀的别名在 pan_cmdstream_priv.h，调用点照写原名。include
 * 段照抄 pan_cmdstream.c，让搬来的代码与原处的编译上下文（宏与内联函数）相同，只去掉 pan_precomp.h
 * 一条：搬来的代码不用它，留着会引出 libpan_dgc.h 里 static 函数未用的告警。
 */
// 文档：D11-TESS-CHAIN、D11-TESS-TGSO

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
#define panfrost_update_active_prim panfrost_update_active_prim_shim
#define prepare_draw prepare_draw_shim

/* ---- 细分（补丁拓扑）绘制的接线 ---- */

/* 补丁绘制不画的形态：细分开关没开（v10 以下或 RK_GS 为 0）——pan_draw_mode 没有补丁
 * 拓扑的硬件图元分支，普通绘制路径走到派发会撞 UNREACHABLE，不能让补丁绘制落进去；
 * 三个阶段之一没有绑。直接、间接（含 DrawAuto）、带流输出与接几何着色器的形态都接上了。 */
enum pan_tess_draw_skip {
   PAN_TESS_DRAW_SKIP_TESS_OFF,   /* 细分两阶段没开（v10+ 且 RK_GS 才有） */
   PAN_TESS_DRAW_SKIP_NO_VS,      /* 没有绑顶点着色器 */
   PAN_TESS_DRAW_SKIP_NO_HULL,    /* 没有绑外壳着色器 */
   PAN_TESS_DRAW_SKIP_NO_DOMAIN,  /* 没有绑域着色器 */
   PAN_TESS_DRAW_SKIP_COUNT
};

static const char *const pan_tess_draw_skip_names[PAN_TESS_DRAW_SKIP_COUNT] = {
   "the tessellation stages are not enabled (v10+ with RK_GS only)",
   "no vertex shader is bound",
   "no hull shader is bound",
   "no domain shader is bound",
};

/* 跳过写原因：对象（拓扑取值、数量的来源）、原因。同一原因只在头 4 次与之后每
 * 1024 次写一行，与几何着色器路径的跳过日志同一口径。间接绘制的数量在参数缓冲里，
 * 这一支写出数量在哪一边（count_from_stream_output 是否非空，即这一笔是不是
 * DrawAuto）与参数缓冲、偏移。 */
static void
pan_tess_draw_skip(enum pan_tess_draw_skip why,
                   const struct pipe_draw_info *info, unsigned count,
                   const struct pipe_draw_indirect_info *indirect)
{
   static unsigned counter[PAN_TESS_DRAW_SKIP_COUNT];
   const unsigned n = p_atomic_inc_return(&counter[why]);

   if (n <= 4 || (n % 1024) == 0) {
      if (indirect) {
         mesa_logw("panfrost: draw with patch topology (MESA_PRIM_PATCHES = %u)"
                   " skipped: %s (indirect draw, count_from_stream_output %s,"
                   " args buffer %p + offset %u bytes; #%u of this kind)",
                   (unsigned)info->mode, pan_tess_draw_skip_names[why],
                   indirect->count_from_stream_output ? "set" : "NULL",
                   (void *)indirect->buffer, indirect->offset, n);
      } else {
         mesa_logw("panfrost: draw with patch topology (MESA_PRIM_PATCHES = %u)"
                   " skipped: %s (%u vertices x %u instances; #%u of this"
                   " kind)",
                   (unsigned)info->mode, pan_tess_draw_skip_names[why], count,
                   info->instance_count, n);
      }
   }
}

#if PAN_ARCH >= 10
/* 一笔补丁绘制的收尾：换回原 VS 与空的 TESS_CTRL / TESS_EVAL 程序槽，重发标记照
 * 几何着色器链——下一次普通绘制按原 VS 重发程序描述符，FS 按原 VS 重发 varying
 * 描述符。发过的 TESS_CTRL / TESS_EVAL 资源没有别的读者，留在批次里即可。 */
static void
panfrost_tess_restore_vs(struct panfrost_batch *batch,
                         struct panfrost_compiled_shader *vs_hw,
                         uint64_t saved_rsd, uint64_t saved_ubo,
                         uint64_t saved_push, unsigned saved_nr_push,
                         unsigned saved_nr_ubos)
{
   struct panfrost_context *ctx = batch->ctx;

   ctx->prog[MESA_SHADER_VERTEX] = vs_hw;
   ctx->prog[MESA_SHADER_TESS_CTRL] = NULL;
   ctx->prog[MESA_SHADER_TESS_EVAL] = NULL;
   batch->rsd[MESA_SHADER_VERTEX] = saved_rsd;
   batch->uniform_buffers[MESA_SHADER_VERTEX] = saved_ubo;
   batch->push_uniforms[MESA_SHADER_VERTEX] = saved_push;
   batch->nr_push_uniforms[MESA_SHADER_VERTEX] = saved_nr_push;
   batch->nr_uniform_buffers[MESA_SHADER_VERTEX] = saved_nr_ubos;
   ctx->dirty_shader[MESA_SHADER_VERTEX] |= PAN_DIRTY_STAGE_SHADER;
   ctx->dirty_shader[MESA_SHADER_FRAGMENT] |= PAN_DIRTY_STAGE_SHADER;
}

/* 发 TESS_EVAL 阶段的常量与资源表（域那一段：rast 段的硬件变体，或几何链第一段的
 * 软件变体）。11_1 上输出合并侧的同一批 u# 由前端绑给域阶段，计数槽按域的映射表也
 * 绑在这里。 */
static void
panfrost_tess_emit_domain_resources(struct panfrost_batch *batch,
                                    struct panfrost_compiled_shader *tes_prog)
{
   struct panfrost_context *ctx = batch->ctx;

   ctx->prog[MESA_SHADER_TESS_EVAL] = tes_prog;
   batch->uniform_buffers[MESA_SHADER_TESS_EVAL] = panfrost_emit_const_buf(
      batch, MESA_SHADER_TESS_EVAL,
      &batch->nr_uniform_buffers[MESA_SHADER_TESS_EVAL],
      &batch->push_uniforms[MESA_SHADER_TESS_EVAL],
      &batch->nr_push_uniforms[MESA_SHADER_TESS_EVAL]);
   batch->textures[MESA_SHADER_TESS_EVAL] =
      panfrost_emit_texture_descriptors(batch, MESA_SHADER_TESS_EVAL);
   batch->samplers[MESA_SHADER_TESS_EVAL] =
      panfrost_emit_sampler_descriptors(batch, MESA_SHADER_TESS_EVAL);
   batch->images[MESA_SHADER_TESS_EVAL] =
      ctx->image_mask[MESA_SHADER_TESS_EVAL]
         ? panfrost_emit_images(batch, MESA_SHADER_TESS_EVAL)
         : 0;
   batch->ssbos[MESA_SHADER_TESS_EVAL] =
      panfrost_emit_ssbos(batch, MESA_SHADER_TESS_EVAL);
}

/* 一笔补丁绘制的细分链：软件顶点、外壳、细分器计数、前缀和、细分器写域点五段计算
 * 派发，前缀和把输出绘制参数（索引数、实例数 1、首个索引）写在 GPU 内存里，之后：
 *  - 没有几何着色器：rast 段——域着色器的硬件变体（panfrost_tes_compile，按编译键、
 *    点模式与像素着色器读不读图元编号缓存）作 IDVS 的顶点着色器，按细分器写出的 u32
 *    索引与输出绘制参数画（csf_launch_tess_rast）；
 *  - 后面接几何着色器：几何链在本批里继续运行，输入是细分输出（panfrost_gs_input 的
 *    from_tess），第一段换成域的软件变体（panfrost_tes_compile_sw），setup 内核按
 *    输出绘制参数在 GPU 上算网格与缓冲（照 asahi 的 agx_draw_patches 与 PanVK：数量
 *    不回到 CPU，不交批等待，外壳与软件顶点只执行一遍）。
 * 间接补丁绘制（indirect 非空，间接调用的第 index 笔）的补丁数与五块缓冲由 setup
 * 内核在 GPU 上算（panfrost_tess_chain_vs_hull 与 csf_launch_tess_vs_hull）。
 *
 * 调用次序（批次先后的依据见 dispatch-chain/design.md 的"线程栈"一节）：
 *  1. prepare_draw 取批次；剔除判定之后按本笔的上界判本批还放不放得下
 *     （pan_tess_plan.h 的 pan_tess_heap_decide）：放不下时先交出本批、重取
 *     prepare_draw，上界超过整块的一笔独占新批次；
 *  2. panfrost_tess_chain_vs_hull 建细分 heap 并分配缓冲；随后 csf_tess_take_stack 把
 *     细分内核与派发程序（后面接几何着色器时含几何链各级程序）的线程栈计入
 *     stack_size 并取一次块，都在本笔第一个作业派发之前；
 *  3. 发两段程序的着色器描述符与常量，派发两段与细分器三段；
 *  4. 没有几何着色器时派发 rast 段；后面接几何着色器时由 panfrost_gs_dispatch_chain
 *     继续运行几何链。两条路之后都换回原 VS、清两个细分阶段程序槽并标重发位。
 *
 * 返回假表示这一笔不画（计划拒绝、批次取不到、线程栈不够、分配失败、域那一段没有
 * 二进制、画面全被剪掉且这一笔不写流输出），原因已按各自的口径写过。 */
static bool
panfrost_tess_single_draw(struct pipe_context *pipe,
                          const struct pipe_draw_info *info, unsigned drawid,
                          const struct pipe_draw_start_count_bias *draw,
                          const struct pipe_draw_indirect_info *indirect,
                          unsigned index)
{
   struct panfrost_context *ctx = pan_context(pipe);
   struct panfrost_uncompiled_shader *vs = ctx->uncompiled[MESA_SHADER_VERTEX];
   struct panfrost_uncompiled_shader *hull =
      ctx->uncompiled[MESA_SHADER_TESS_CTRL];
   struct panfrost_uncompiled_shader *domain =
      ctx->uncompiled[MESA_SHADER_TESS_EVAL];
   const bool with_gs = ctx->uncompiled[MESA_SHADER_GEOMETRY] != NULL;

   /* rast 段的输出拓扑：图元取细分输出拓扑（点模式输出点、等值线域输出线、
    * 其余输出三角形，pan_tess_chain.h 的 pan_tess_rast_prim），另算面朝向位与
    * 点大小（pan_tess_rast_state）：声明的输出拓扑是逆时针三角时，细分器仍按
    * 它自己的顺时针次序写索引，硬件看到的一面与声明相反，面朝向位要取反一次；
    * 点输出的点大小固定 1。声明的点模式与绕向取外壳的 NIR（真实 ds_5_0 只声明
    * 域），域取域自己的声明；FrontCounterClockwise 取当前光栅化状态。
    *
    * 绘制参数：索引缓冲是细分 heap 里的 u32 索引、图元重启关（细分器写的索引
    * 里没有分隔值）；实例数只进计划（软件顶点与外壳的网格按它展开），IDVS 的
    * 实例计数从输出绘制参数读——那一格是 1，因为细分器把每个实例的每个补丁都
    * 写进同一份索引缓冲。起始实例也不进 rast 段：它只改软件顶点着色器的逐实例取数
    * 偏移（panfrost_set_base_instance → 属性描述符的偏移）。 */
   const struct pan_tess_rast_state rast_state =
      pan_tess_rast_state(hull->tess->point_mode, hull->tess->ccw,
                          domain->tess->domain,
                          ctx->rasterizer->base.front_ccw);

   /* rast 段的面朝向来源逐外壳着色器记一行（同一个外壳的重复绘制不再记）：
    * tess_raster 与 tess_winding 只判像素，错像素时先要分清是声明的输出拓扑、
    * 外壳记下的绕向、光栅化状态的 FrontCounterClockwise 哪一个与前一步算出的
    * 面朝向位不一致（这个位再往下进 DCD_FLAGS_0 的 front_face_ccw）。 */
   {
      static uint32_t last_hull_serial, last_domain_serial;
      const bool new_pair = last_hull_serial != hull->tess->serial ||
                            last_domain_serial != domain->tess->serial;

      if (new_pair) {
         last_hull_serial = hull->tess->serial;
         last_domain_serial = domain->tess->serial;
         mesa_logi("panfrost: tess rast state: hull #%u, domain #%u,"
                   " point mode %u, declared ccw %u, domain %u -> %s,"
                   " front face %s (rasterizer FrontCounterClockwise %u),"
                   " point size %g",
                   hull->tess->serial, domain->tess->serial,
                   hull->tess->point_mode, hull->tess->ccw,
                   domain->tess->domain, u_prim_name(rast_state.prim),
                   rast_state.front_ccw ? "ccw" : "cw",
                   ctx->rasterizer->base.front_ccw,
                   (double)rast_state.point_size);
      }
   }

   struct pipe_draw_info rast_info = {
      .mode = rast_state.prim,
      .index_size = sizeof(uint32_t),
      .instance_count = info->instance_count,
   };

   /* FS 变体按输出图元重选之后要重发：FS 的 varying 描述符跟着 rast 的 VS 输出
    * 布局走（域硬件变体）。后面接几何着色器时 rast 的是几何链的输出图元：变体与
    * 重发位由 panfrost_gs_dispatch_chain 按计划里的 rast_info 自己选。 */
   if (!with_gs) {
      panfrost_update_active_prim(ctx, &rast_info);
      ctx->dirty_shader[MESA_SHADER_FRAGMENT] |= PAN_DIRTY_STAGE_SHADER;
   }

   /* 外壳的计算变体按（外壳，每补丁控制点数）缓存；计划的输出步长取编译时
    * 记下的布局，所以先编再算计划。编不出（每补丁控制点数越界）已写原因。 */
   struct panfrost_uncompiled_shader *hull_var =
      panfrost_tcs_compile(ctx, hull, ctx->patch_vertices);
   if (!hull_var)
      return false;

   struct panfrost_compiled_shader *hull_cs =
      util_dynarray_num_elements(&hull_var->variants,
                                 struct panfrost_compiled_shader)
         ? util_dynarray_begin(&hull_var->variants)
         : NULL;
   if (!hull_cs)
      return false;

   /* 顶点着色器接外壳的软件变体（槽 vs_sw_tcs）。取不到时已写原因。 */
   struct panfrost_compiled_shader *vs_sw =
      panfrost_gs_compile_vs_sw(ctx, vs, MESA_SHADER_TESS_CTRL);
   if (!vs_sw)
      return false;

   /* 计划：补丁数、五块缓冲的字节数与三段网格。NO_PATCHES 是合法空绘制（顶点数不足
    * 一个补丁或实例数为 0），不写日志；其余拒绝已写原因与取值。间接绘制的数量在 GPU
    * 上，计划按一个补丁算，只取由声明定死的部分（外壳工作组宽度、参数换算）。 */
   struct pan_tess_draw_plan plan = panfrost_tess_plan_draw(
      ctx, hull, vs->vs_sw_outputs,
      indirect ? ctx->patch_vertices : draw->count,
      indirect ? 1 : info->instance_count);
   if (plan.status != PAN_TESS_PLAN_OK)
      return false;

   /* 域那一段的编译产物（tes_prog）：没有几何着色器时是硬件变体（按编译键、点模式与
    * 像素着色器读不读图元编号缓存），作 rast 段的 IDVS 顶点着色器；后面接几何着色器
    * 时是软件变体，作几何链的第一段。点模式取外壳声明的输出拓扑（ds_5_0 的字节码只
    * 声明域）；fs_reads_primid 取绑定的像素着色器读不读 SV_PrimitiveID，读时这一份把
    * 补丁号作 flat 输出交给像素着色器（判定取编译产物的 info.fs.reads_primitive_id，与
    * csf_emit_draw_state 装 tiler 那两位同一份判据）。在栈核对之前编：线程栈要连它
    * 一起核。
    *
    * 两条路对空二进制的口径不同：硬件变体为空时 IDVS 没有程序可发，整笔不画；软件
    * 变体为空时不派发第一段（几何链按 vs_sw 为空跳过，GS 读到的输入是安全页上的 0），
    * 它的输出掩码是几何链排顶点输出缓冲的布局依据。 */
   struct panfrost_uncompiled_shader *dom_var = NULL;
   struct panfrost_compiled_shader *tes_prog;

   if (with_gs) {
      dom_var = panfrost_tes_compile_sw(ctx, domain);
      tes_prog = util_dynarray_num_elements(&dom_var->variants,
                                            struct panfrost_compiled_shader)
                    ? util_dynarray_begin(&dom_var->variants)
                    : NULL;
      if (!tes_prog) {
         static unsigned no_var_cnt;
         const unsigned nnovar = p_atomic_inc_return(&no_var_cnt);

         if (nnovar <= 4 || (nnovar % 1024) == 0) {
            mesa_loge("panfrost: tessellation draw skipped: domain shader #%u has"
                      " no variant at all for the following geometry shader"
                      " (%u control points per patch; #%u of this kind)",
                      domain->tess->serial, ctx->patch_vertices, nnovar);
         }
         return false;
      }
   } else {
      const struct panfrost_compiled_shader *fs_prog =
         ctx->prog[MESA_SHADER_FRAGMENT];
      const bool fs_reads_primid = fs_prog && fs_prog->info.fs.reads_primitive_id;

      struct panfrost_uncompiled_shader *tes_var =
         panfrost_tes_compile(ctx, domain, hull->tess->point_mode,
                              fs_reads_primid);
      tes_prog = util_dynarray_num_elements(&tes_var->variants,
                                            struct panfrost_compiled_shader)
                    ? util_dynarray_begin(&tes_var->variants)
                    : NULL;
      if (!tes_prog || !tes_prog->bin.gpu) {
         static unsigned empty_cnt;
         const unsigned nempty = p_atomic_inc_return(&empty_cnt);
         if (nempty <= 16 || (nempty % 64) == 0) {
            mesa_logw("panfrost: tessellation draw skipped: domain shader #%u"
                      " has no hardware variant binary (nothing to draw)",
                      domain->tess->serial);
         }
         return false;
      }
   }

   /* 几何链的计划：输入是细分输出，数量在 GPU 内存里（输出绘制参数的地址在细分链
    * 分好缓冲之后填）。计划不碰批次，所以在 prepare_draw 之前算：光栅化的是几何链的
    * 输出图元，prepare_draw 收它的 rast_info（批次的三态按 rast 图元探）。 */
   struct panfrost_gs_plan gs_plan;

   if (with_gs) {
      const struct panfrost_gs_input gs_in = {
         .from_tess = true,
         .tess_prim = rast_state.prim,
         .tess_outputs = dom_var->vs_sw_outputs,
      };

      if (!panfrost_gs_plan_init(ctx, info, &gs_in, &gs_plan))
         return false;

      /* 几何链的第一段是域的软件变体（pan_gs.c 按前置 VS 取，这里换掉；空二进制
       * 时按不派发处理，同 empty_vs） */
      gs_plan.vs_sw = tes_prog->bin.gpu ? tes_prog : NULL;

      rast_info = gs_plan.rast_info;
   }

   struct panfrost_batch *batch = prepare_draw(pipe, &rast_info);
   if (!batch) {
      mesa_loge("prepare_draw failed");
      return false;
   }

   /* 这一笔派发程序的线程栈（每线程字节数，取各自编译产物的 tls_size）：软件顶点
    * 变体、外壳计算变体与域那一段；后面接几何着色器时还有几何链自己的各级程序，
    * 它们在同一批里、在细分链各段之后派发。连同细分内核自己的线程栈，在第一个作业
    * 派发之前由 csf_tess_take_stack 一次取块。 */
   unsigned draw_tls =
      MAX2(MAX2(vs_sw->info.tls_size, hull_cs->info.tls_size),
           tes_prog->info.tls_size);

   if (with_gs) {
      struct panfrost_compiled_shader *gs_progs[] = {
         gs_plan.vs_sw, gs_plan.count_shader, gs_plan.pre_gs, gs_plan.main,
         gs_plan.rast};

      for (unsigned i = 0; i < ARRAY_SIZE(gs_progs); i++) {
         if (gs_progs[i])
            draw_tls = MAX2(draw_tls, gs_progs[i]->info.tls_size);
      }
   }

   /* 光栅化被丢弃（rasterizer_discard 或这一批剪掉了整个目标）时这一笔怎么处置，用
    * 驱动与单测共用的那一个判据（pan_tess_cull.h 的 pan_tess_cull_decide），与几何
    * 着色器那一路的 panfrost_gs_single_draw 不分叉：
    *  - PAN_TESS_CULL_DRAW（剪空、这一笔不写流输出，各级不写外部内存，也没有管线统计
    *    查询）：整笔不派发；
    *  - PAN_TESS_CULL_RAST（剪空、这一笔要写流输出或有上面那两样结果）：计算段仍然
    *    派发，几何链写流输出的那一次 IDVS 仍然在批次里发；
    *  - PAN_TESS_CULL_RUN：画面没被剪掉，各段仍然。
    * 写得出去的槽：几何槽里的程序声明用到且绑着目标的那些；没有几何着色器时声明
    * 位图为 0，绑着的流输出目标没有写入口，按功能规范 14.6 节忽略它们仍然画。线框的
    * 捕获遍（ctx->wireframe_capture）不跳过，同 panfrost_gs_single_draw。 */
   const uint32_t so_written =
      pan_tess_cull_written_so_slots(panfrost_gs_so_declared_slots(ctx),
                                     panfrost_gs_so_bound_slots(ctx));

   if (!ctx->wireframe_capture &&
       pan_tess_cull_decide(ctx->rasterizer->base.rasterizer_discard ||
                               panfrost_gs_rasterized_stream_off(ctx),
                            batch->scissor_culls_everything, so_written,
                            panfrost_prerast_side_effects(ctx, true)) ==
          PAN_TESS_CULL_DRAW)
      return false;

   /* 这一笔的上界与换批：本批剩余空间不够容纳这一笔的上界时先交出本批，照几何
    * 着色器的先例（panfrost_gs_single_draw 里 panfrost_get_fresh_batch_for_fbo 之后
    * 重取 prepare_draw，重新取批次、重发视口）。位置在取到批次、剔除判定之后、建
    * 细分链之前：交出本批之后这一笔的缓冲要重新分配在新批次里。
    *
    * 上界：直接绘制且不接几何着色器时按域、输出拓扑与补丁数算
    * （pan_tess_plan.h 的 pan_tess_heap_draw_bound，按细分因子的上限）。间接绘制与
    * 接几何着色器的细分绘制连外壳输出、坐标分配表、计数与顶点输出也从这块 heap 分
    * （pan_gs.c 的几何链），补丁数在 GPU 上，CPU 算不出用量，按"上界未知"处理成
    * 整块：这一笔因此先交出本批、再独占新批次。 */
   const uint64_t tess_heap_size = PANFROST_TESS_HEAP_SIZE;
   const uint64_t tess_draw_bound =
      (indirect || with_gs)
         ? tess_heap_size
         : pan_tess_heap_draw_bound(domain->tess->domain,
                                    hull->tess->point_mode, plan.patch_count);

   if (pan_tess_heap_decide(batch->tess.bound_used, tess_draw_bound,
                            tess_heap_size) == PAN_TESS_HEAP_HANDOVER) {
      panfrost_get_fresh_batch_for_fbo(ctx, "Tessellation heap full");
      batch = prepare_draw(pipe, &rast_info);
      if (!batch) {
         mesa_loge("prepare_draw failed");
         return false;
      }
   }

   /* 记上这一笔的上界；超过整块的一笔记满整块，本批之后不再放细分绘制。补丁总数只
    * 在直接绘制时累计：间接绘制的数量在 GPU 上，计划里的 patch_count 是占位值。 */
   batch->tess.bound_used = pan_tess_heap_account(
      batch->tess.bound_used, tess_draw_bound, tess_heap_size);

   if (!indirect)
      batch->tess.patches += plan.patch_count;

   /* 上界超过整块的一笔放进新批次独占，不拆、不跳过（拆笔或跳过会丢掉本可画出的
    * 绘制；整块是上限，独占最坏也只丢这一笔）。写一行 W：批次序号、补丁数、域与
    * 输出拓扑、上界与整块大小；前 16 次各一行，之后每 64 次一行。 */
   if (tess_draw_bound > tess_heap_size) {
      static unsigned over_counter;
      const unsigned nover = p_atomic_inc_return(&over_counter);

      if (nover <= 16 || (nover % 64) == 0) {
         if (indirect) {
            mesa_logw("panfrost: tessellation heap draw bound exceeds the whole"
                      " heap (warning %u): batch #%llu, patch count unknown"
                      " (indirect draw), domain %u, output %s, bound %llu bytes,"
                      " %u-byte heap - the draw takes this batch on its own and no"
                      " further tessellation draw goes into it",
                      nover, (unsigned long long)batch->seqnum,
                      domain->tess->domain, u_prim_name(rast_state.prim),
                      (unsigned long long)tess_draw_bound,
                      PANFROST_TESS_HEAP_SIZE);
         } else {
            mesa_logw("panfrost: tessellation heap draw bound exceeds the whole"
                      " heap (warning %u): batch #%llu, %u patches, domain %u,"
                      " output %s, bound %llu bytes, %u-byte heap - the draw takes"
                      " this batch on its own and no further tessellation draw"
                      " goes into it",
                      nover, (unsigned long long)batch->seqnum, plan.patch_count,
                      domain->tess->domain, u_prim_name(rast_state.prim),
                      (unsigned long long)tess_draw_bound,
                      PANFROST_TESS_HEAP_SIZE);
         }
      }
   }

   /* 间接绘制的命令：参数缓冲里第 index 笔，或 DrawAuto 由命令流在本批里算好的命令 */
   uint64_t indirect_draw = 0;

   if (indirect) {
      indirect_draw = panfrost_indirect_command(batch, info, indirect);
      if (!indirect_draw)
         return false;
      indirect_draw += (uint64_t)index * indirect->stride;
   }

   /* 准备：细分 heap（记 heap 写访问）→ 声明拼装 → 分配缓冲 → 填并上传两份参数。
    * 返回假整笔不画，原因已按各自的口径写过。 */
   struct pan_tess_chain chain;
   if (!panfrost_tess_chain_vs_hull(batch, &plan, vs, vs_sw, hull, hull_cs,
                                    tes_prog, domain, info, draw,
                                    indirect_draw, &chain))
      return false;

   /* 线程栈块在第一个作业派发之前按本笔所需取一次。取不到（显存不足）时整笔不画，
    * 原因已写，stack_size 已退回本笔之前的值。 */
   if (!GENX(csf_tess_take_stack)(batch, &chain, draw_tls))
      return false;

   /* 绘制参数按原绘制填（同几何着色器链的软件顶点段）：软件变体的顶点号 = 索引
    *（GPU 从应用的索引缓冲取）或线程号，再加 first_vertex——带索引时是基准顶点，不带
    * 索引时是起始顶点；属性偏移（GLOBAL_ATTRIBUTE_OFFSET）恒 0。间接绘制的这两项与
    * 起始实例按 0 上传，由 csf_launch_tess_vs_hull 从命令里补。 */
   const unsigned attr_offset = 0;

   ctx->vertex_count = indirect ? 0 : draw->count;
   ctx->instance_count = indirect ? 0 : info->instance_count;
   ctx->base_vertex = 0;
   panfrost_set_base_instance(ctx, indirect ? 0 : info->start_instance);
   ctx->first_vertex = indirect           ? 0
                       : info->index_size ? (unsigned)draw->index_bias
                                          : draw->start;
   ctx->offset_start = attr_offset;
   ctx->padded_count = ctx->vertex_count;
   ctx->drawid = drawid;

   /* 间接绘制在命令流里改写属性表：新发一份，不改动前面绘制还在读的那份 */
   if (indirect && ctx->vertex && ctx->vertex->per_instance_mask)
      ctx->dirty |= PAN_DIRTY_VERTEX;

   panfrost_update_state_3d(batch);
   panfrost_update_shader_state(batch, MESA_SHADER_VERTEX);

   struct panfrost_compiled_shader *vs_hw = ctx->prog[MESA_SHADER_VERTEX];
   uint64_t saved_rsd = batch->rsd[MESA_SHADER_VERTEX];
   uint64_t saved_ubo = batch->uniform_buffers[MESA_SHADER_VERTEX];
   uint64_t saved_push = batch->push_uniforms[MESA_SHADER_VERTEX];
   unsigned saved_nr_push = batch->nr_push_uniforms[MESA_SHADER_VERTEX];
   unsigned saved_nr_ubos = batch->nr_uniform_buffers[MESA_SHADER_VERTEX];

   /* 两段程序的着色器描述符与常量每次绘制重发（sysval 里的参数缓冲地址每笔都变），
    * 资源表在派发入口里发：软件顶点取 VERTEX 的绑定、外壳取 TESS_CTRL 的绑定。软件
    * 顶点程序为空（顶点着色器没有输出）时第一段在派发入口里跳过。 */
   uint64_t vs_shader = 0;
   unsigned vs_regs = 0;

   if (vs_sw->bin.gpu) {
      ctx->prog[MESA_SHADER_VERTEX] = vs_sw;
      batch->rsd[MESA_SHADER_VERTEX] =
         panfrost_emit_compute_shader_meta(batch, MESA_SHADER_VERTEX);
      batch->uniform_buffers[MESA_SHADER_VERTEX] = panfrost_emit_const_buf(
         batch, MESA_SHADER_VERTEX,
         &batch->nr_uniform_buffers[MESA_SHADER_VERTEX],
         &batch->push_uniforms[MESA_SHADER_VERTEX],
         &batch->nr_push_uniforms[MESA_SHADER_VERTEX]);
      vs_shader = batch->rsd[MESA_SHADER_VERTEX];
      vs_regs = vs_sw->info.work_reg_count;
   }

   /* 外壳：COMPUTE 身份的计算程序、TESS_CTRL 阶段的资源与常量。计算类 sysval 发常量
    * 时从 ctx->compute_grid 取，临时给一份，避免程序用到时读空指针。 */
   ctx->prog[MESA_SHADER_TESS_CTRL] = hull_cs;

   const struct pipe_grid_info hull_grid_info = {
      .work_dim = 2,
      .block = {plan.hull_wg[0], plan.hull_wg[1], plan.hull_wg[2]},
      .grid = {plan.hull_grid[0], plan.hull_grid[1], plan.hull_grid[2]},
   };
   const struct pipe_grid_info *saved_grid = ctx->compute_grid;

   ctx->compute_grid = &hull_grid_info;
   const uint64_t hull_shader =
      panfrost_emit_compute_shader_meta(batch, MESA_SHADER_TESS_CTRL);
   batch->rsd[MESA_SHADER_TESS_CTRL] = hull_shader;
   batch->uniform_buffers[MESA_SHADER_TESS_CTRL] = panfrost_emit_const_buf(
      batch, MESA_SHADER_TESS_CTRL,
      &batch->nr_uniform_buffers[MESA_SHADER_TESS_CTRL],
      &batch->push_uniforms[MESA_SHADER_TESS_CTRL],
      &batch->nr_push_uniforms[MESA_SHADER_TESS_CTRL]);
   ctx->compute_grid = saved_grid;

   batch->textures[MESA_SHADER_TESS_CTRL] =
      panfrost_emit_texture_descriptors(batch, MESA_SHADER_TESS_CTRL);
   batch->samplers[MESA_SHADER_TESS_CTRL] =
      panfrost_emit_sampler_descriptors(batch, MESA_SHADER_TESS_CTRL);
   batch->images[MESA_SHADER_TESS_CTRL] =
      ctx->image_mask[MESA_SHADER_TESS_CTRL]
         ? panfrost_emit_images(batch, MESA_SHADER_TESS_CTRL)
         : 0;
   batch->ssbos[MESA_SHADER_TESS_CTRL] =
      panfrost_emit_ssbos(batch, MESA_SHADER_TESS_CTRL);

   /* 1/2 两段：软件顶点（VERTEX 身份、VERTEX 资源表）与外壳（COMPUTE 身份、
    * TESS_CTRL 资源表）；间接绘制时先派发 setup 内核。合并位取外壳编译产物（D3D 的
    * 外壳没有屏障）。 */
   GENX(csf_launch_tess_vs_hull)(batch, &plan, &chain, vs_shader, vs_regs,
                                 hull_shader, hull_cs->info.work_reg_count,
                                 hull_cs->info.cs.allow_merging_workgroups,
                                 attr_offset);
   batch->compute_count += (vs_shader ? 1 : 0) + 1 + (indirect ? 1 : 0);

   /* 3/4/5 三段：细分器计数 → 前缀和 → 细分器写域点 */
   GENX(csf_launch_tess_tessellator)(batch, &plan, &chain);
   batch->compute_count += 3;

   /* 管线统计：外壳调用数与补丁拓扑的图元数由 panfrost_draw_vbo 开头的输入装配统计
    * 内核记（pan_tess_stats.h 的 PAN_IA_STATS_PATCHES）；DSInvocations 与 C 由细分器、
    * 细分前缀和或 pre-GS 在 GPU 上累加。 */
   if (with_gs) {
      /* 后面接几何着色器：先换回本笔之前的程序槽（几何链自己换程序、发描述符与资源
       * 表、发 rast 段），再让几何链在本批里继续运行。段间的等待与缓存维护在派发入口里：
       * 细分器第 5 段派发后记了 xfb_unsynced，几何链第一段（setup 内核）之前补齐。 */
      panfrost_tess_restore_vs(batch, vs_hw, saved_rsd, saved_ubo, saved_push,
                               saved_nr_push, saved_nr_ubos);

      /* 几何链第一段是域的软件变体：常量、纹理、采样器、图像与 SSBO 取 TESS_EVAL
       * 阶段的绑定（panfrost_gs_dispatch_chain 按计划里的 from_tess 选资源阶段），
       * 几何链其余各段取 GEOMETRY。 */
      panfrost_tess_emit_domain_resources(batch, tes_prog);

      gs_plan.unroll_in_draw = chain.out_draws;
      panfrost_gs_dispatch_chain(pipe, batch, drawid, &gs_plan);

      /* 第一段的程序槽清回本笔之前的样子 */
      ctx->prog[MESA_SHADER_TESS_EVAL] = NULL;
      if (indirect && ctx->vertex && ctx->vertex->per_instance_mask)
         ctx->dirty |= PAN_DIRTY_VERTEX;
      return true;
   }

   /* 6. rast 段：域着色器的硬件变体作 IDVS 的顶点着色器，索引缓冲是细分 heap
    * 里的 u32 索引，计数从 GPU 写的输出绘制参数读（csf_launch_tess_rast）。 */
   ctx->prog[MESA_SHADER_VERTEX] = tes_prog;
   batch->rsd[MESA_SHADER_VERTEX] =
      panfrost_emit_compute_shader_meta(batch, MESA_SHADER_VERTEX);
   panfrost_tess_emit_domain_resources(batch, tes_prog);

   /* FS 的程序描述符（按输出图元选的变体）与 varying 描述符（跟着 rast 的 VS
    * 输出布局走）重发，之后清脏位——同几何着色器链 rast 段之前的两行。 */
   panfrost_update_shader_state(batch, MESA_SHADER_FRAGMENT);
   panfrost_clean_state_3d(ctx);

   /* 面朝向与点大小按细分输出的绕向换算（rast_state）：派发期间换一份光栅化状态
    * 的副本，之后换回。CSO 本身不改——同一份状态可能正被别的绘制用着。副本在栈上，
    * 前提是下面的派发入口不触发重入绘制、也不提交批次。 */
   struct panfrost_rasterizer rast_override = *ctx->rasterizer;
   struct panfrost_rasterizer *const saved_rasterizer = ctx->rasterizer;

   rast_override.base.front_ccw = rast_state.front_ccw;
   rast_override.base.point_size = rast_state.point_size;
   ctx->rasterizer = &rast_override;

   GENX(csf_launch_tess_rast)(batch, &rast_info, drawid, &chain);

   ctx->rasterizer = saved_rasterizer;

   panfrost_tess_restore_vs(batch, vs_hw, saved_rsd, saved_ubo, saved_push,
                            saved_nr_push, saved_nr_ubos);
   if (indirect && ctx->vertex && ctx->vertex->per_instance_mask)
      ctx->dirty |= PAN_DIRTY_VERTEX;

   /* 记账一笔 IDVS 绘制：批次的第一笔在 csf_emit_draw_state 里发 tiler 的
    * OOM 上下文并起 VT 上下文，批尾的 fragment 作业按 draw_count > 0 收尾，
    * 批次轮换（draw_count 上限）也按它计。 */
   batch->draw_count++;
   return true;
}
#endif

/* 改路的补丁绘制结束后恢复几何槽与脏位：这一笔临时绑上的内部直通几何着色器不能
 * 留给下一次绘制。恢复之后几何槽里是应用（或前端）绑的状态，内部拷贝保存到的是
 * 它，不是内部直通程序（pan_blit_save.h 的 pan_blitter_save_shader_stages 每次保存
 * 顶点、外壳、域、几何四个阶段）。没有改路时不碰这两格（纯函数返回当前值）。 */
static void
panfrost_tess_restore_geometry_slot(struct panfrost_context *ctx, bool routed,
                                    struct panfrost_uncompiled_shader *saved,
                                    unsigned saved_dirty)
{
   const struct pan_sidefx_saved_slot current = {
      .slot = ctx->uncompiled[MESA_SHADER_GEOMETRY],
      .dirty = ctx->dirty_shader[MESA_SHADER_GEOMETRY],
   };
   const struct pan_sidefx_saved_slot keep = {
      .slot = saved,
      .dirty = saved_dirty,
   };
   const struct pan_sidefx_saved_slot out =
      pan_sidefx_restore_after_tes_routing(routed, keep, current);

   ctx->uncompiled[MESA_SHADER_GEOMETRY] = out.slot;
   ctx->dirty_shader[MESA_SHADER_GEOMETRY] = out.dirty;

   /* 与 panfrost_bind_gs_state 解绑一支同口径：几何阶段没有可派的单个程序，
    * prog[] 恒为空。改路时几何链最后把 prog[GEOMETRY] 指到 rast，下一次普通绘制
    * 从这里重发描述符，不能留下那一份。 */
   if (routed)
      ctx->prog[MESA_SHADER_GEOMETRY] = NULL;
}

#if PAN_ARCH >= 10
/* 补丁绘制的一遍：几何槽按形态换好之后发细分链。raster_gs 非空时是线框的光栅遍，几何
 * 槽临时换成它（多边形模式几何着色器，或由应用几何着色器改写的线框几何着色器），域的
 * 软件变体作几何链第一步（照 PanVK cmd_gs_bind_polygon_mode 的 PANVK_PM_SOURCE_TES）；
 * 域写外部内存时同一条链也执行它的副作用，不再另绑直通。raster_gs 为空时仍然：
 *  - 域着色器写外部内存、几何槽为空：绑一份内部直通几何着色器，域的软件变体作几何链
 *    第一步（pan_sidefx.h 的 pan_sidefx_route_tes_bound）。几何槽里是应用绑的几何
 *    着色器或前端按域字节码建的只做流输出对象时不再套一层直通；
 *  - 几何槽里是由 ds_5_0 字节码建的流输出对象：取这个对象按图元建的内部直通几何着色器
 *    换进几何槽，之后计划与派发链与应用的几何着色器完全相同。
 * 绑定前记下几何槽与原脏位，这一遍结束时恢复：下一次内部拷贝保存的是应用绑的状态，
 * 不是内部程序。内部程序编不出来时这一遍不画（原因已写）。 */
static void
panfrost_tess_draw_pass(struct pipe_context *pipe,
                        const struct pipe_draw_info *info,
                        unsigned drawid_offset,
                        const struct pipe_draw_indirect_info *indirect,
                        const struct pipe_draw_start_count_bias *draws,
                        unsigned num_draws, enum mesa_prim rast_prim,
                        struct panfrost_uncompiled_shader *raster_gs)
{
   struct panfrost_context *ctx = pan_context(pipe);
   const unsigned count = !indirect && num_draws ? draws[0].count : 0;
   struct panfrost_uncompiled_shader *saved_gs =
      ctx->uncompiled[MESA_SHADER_GEOMETRY];
   const unsigned saved_gs_dirty = ctx->dirty_shader[MESA_SHADER_GEOMETRY];
   bool with_gs = saved_gs != NULL;
   bool routed_tes = false;

   if (raster_gs) {
      ctx->base.bind_gs_state(&ctx->base, raster_gs);
      with_gs = true;
      routed_tes = true;
   } else {
      if (pan_sidefx_route_tes_bound(
             with_gs,
             ctx->uncompiled[MESA_SHADER_TESS_EVAL]->writes_external_memory,
             pan_screen(pipe->screen)->gs_enabled) ==
          PAN_SIDEFX_ROUTE_PASSTHROUGH_GS) {
         struct panfrost_uncompiled_shader *gs =
            panfrost_gs_tess_domain_passthrough(ctx, rast_prim);

         if (!gs)
            return;

         ctx->base.bind_gs_state(&ctx->base, gs);
         with_gs = true;
         routed_tes = true;
      }

      if (with_gs &&
          ctx->uncompiled[MESA_SHADER_GEOMETRY]->nir->info.stage !=
             MESA_SHADER_GEOMETRY) {
         struct panfrost_uncompiled_shader *so_gs =
            panfrost_gs_tess_passthrough(ctx, rast_prim);

         if (!so_gs) {
            panfrost_tess_restore_geometry_slot(ctx, routed_tes, saved_gs,
                                                saved_gs_dirty);
            return;
         }

         ctx->base.bind_gs_state(&ctx->base, so_gs);
         routed_tes = true;
      }
   }

   /* 几何着色器声明的输入图元与细分输出的图元在 CPU 上都已定：不符时整笔不画，原因
    * 与取值由 panfrost_gs_tess_input_agrees 写。 */
   if (with_gs && !panfrost_gs_tess_input_agrees(ctx, info, count, rast_prim)) {
      panfrost_tess_restore_geometry_slot(ctx, routed_tes, saved_gs,
                                          saved_gs_dirty);
      return;
   }

   /* 线框光栅遍展开的线或点：同 panfrost_gs_bound_draw，读正反面的片段着色器换成读
    * 原三角形朝向的变体；深度偏移已在着色器里加过，硬件偏移按图元关掉，前后各重发
    * 一次深度模板描述符 */
   if (raster_gs) {
      ctx->polygon_mode_gs = true;
      ctx->dirty |= PAN_DIRTY_ZS;
   }

   if (indirect) {
      const unsigned n = indirect->buffer ? indirect->draw_count : 1;

      for (unsigned i = 0; i < n; i++)
         panfrost_tess_single_draw(pipe, info, drawid_offset + i, NULL,
                                   indirect, i);
   } else {
      unsigned drawid = drawid_offset;

      for (unsigned i = 0; i < num_draws; i++) {
         if (draws[i].count)
            panfrost_tess_single_draw(pipe, info, drawid, &draws[i], NULL, 0);

         if (info->increment_draw_id)
            drawid++;
      }
   }

   if (raster_gs) {
      ctx->polygon_mode_gs = false;
      ctx->dirty |= PAN_DIRTY_ZS;
   }

   /* 改路的补丁绘制结束：几何槽恢复成绑之前的状态（几何槽为空时是 NULL）。纯函数在
    * 没改路时保持当前值。 */
   panfrost_tess_restore_geometry_slot(ctx, routed_tes, saved_gs,
                                       saved_gs_dirty);
}
#endif

/* 补丁拓扑绘制的分流：形态检查后转细分链。直接绘制（带索引与不带索引、实例化）、
 * 间接绘制与 DrawAuto（数量在 GPU 内存里），后面接几何着色器与不接几何着色器两条路
 * 都接上了。两条路都可以带流输出——写入口是几何链（应用的几何着色器，或只做流输出
 * 的域对象，它的内部直通几何着色器由 panfrost_gs_tess_passthrough 按细分输出的图元
 * 编译），截断与偏移在 GPU 上推进。绑着流输出目标而几何槽里没有含声明的对象时这条
 * 链没有写入口，按功能规范 14.6 节忽略那些目标仍然画。细分开关没开时不画并写原因。
 *
 * 线框：送光栅化的是三角形（几何槽为空或是只做流输出的对象时看细分输出的图元，是
 * 应用几何着色器时看它的输出）且填充模式为 LINE 或 POINT 时，按 pan_wireframe_passes
 * 一遍或两遍画，光栅遍的几何着色器来源是域着色器或应用几何着色器。
 *
 * 管线统计的 IAVertices、VSInvocations、IAPrimitives 与 HSInvocations 在进入这里之前
 * 已由输入装配统计内核记（panfrost_draw_vbo 的 panfrost_ia_stats）。 */
void
panfrost_tess_draw_vbo(struct pipe_context *pipe,
                       const struct pipe_draw_info *info,
                       unsigned drawid_offset,
                       const struct pipe_draw_indirect_info *indirect,
                       const struct pipe_draw_start_count_bias *draws,
                       unsigned num_draws)
{
   struct panfrost_context *ctx = pan_context(pipe);
   unsigned count = !indirect && num_draws ? draws[0].count : 0;

   if (!panfrost_tess_enabled(pipe->screen)) {
      pan_tess_draw_skip(PAN_TESS_DRAW_SKIP_TESS_OFF, info, count, indirect);
      return;
   }

   /* 三个阶段的绑定由前端的绘制前检查保证（补丁拓扑缺外壳或缺域整次不画），
    * 这里再挡一次：三个准备与计划入口都直接解引用它们。 */
   if (!ctx->uncompiled[MESA_SHADER_VERTEX]) {
      pan_tess_draw_skip(PAN_TESS_DRAW_SKIP_NO_VS, info, count, indirect);
      return;
   }

   if (!ctx->uncompiled[MESA_SHADER_TESS_CTRL]) {
      pan_tess_draw_skip(PAN_TESS_DRAW_SKIP_NO_HULL, info, count, indirect);
      return;
   }

   if (!ctx->uncompiled[MESA_SHADER_TESS_EVAL]) {
      pan_tess_draw_skip(PAN_TESS_DRAW_SKIP_NO_DOMAIN, info, count, indirect);
      return;
   }

#if PAN_ARCH >= 10
   /* 细分输出的图元（点、线、三角形三者之一）：取外壳的 point_mode 与域的 domain，
    * 后面三处都用它——内部直通几何着色器按它编、几何着色器的声明与它比对、几何链的
    * 输入装配按它取顶点。 */
   const enum mesa_prim rast_prim =
      pan_tess_rast_prim(
         ctx->uncompiled[MESA_SHADER_TESS_CTRL]->tess->point_mode,
         ctx->uncompiled[MESA_SHADER_TESS_EVAL]->tess->domain);

   struct panfrost_uncompiled_shader *slot =
      ctx->uncompiled[MESA_SHADER_GEOMETRY];
   struct panfrost_uncompiled_shader *domain =
      ctx->uncompiled[MESA_SHADER_TESS_EVAL];
   const bool app_gs = slot && slot->nir->info.stage == MESA_SHADER_GEOMETRY;

   /* 送光栅化的三角形：应用几何着色器的输出，或细分输出（几何槽为空，或是只做流输出
    * 的对象且 RasterizedStream 指它写的流） */
   const bool wireframe =
      app_gs ? panfrost_app_gs_rasterizes_triangles(ctx) &&
                  panfrost_wireframe_triangles(ctx, MESA_PRIM_TRIANGLES)
             : panfrost_wireframe_triangles(ctx, rast_prim) &&
                  !(slot && panfrost_gs_rasterized_stream_off(ctx));
   enum pan_wireframe_passes passes = pan_wireframe_passes(
      wireframe, pan_screen(pipe->screen)->gs_enabled,
      slot && (!app_gs || slot->stream_output.num_outputs), app_gs,
      app_gs && slot->writes_external_memory,
      ctx->pipeline_stats_query != NULL);
   struct panfrost_uncompiled_shader *raster_gs = NULL;

   if (passes == PAN_WIREFRAME_FILLED) {
      panfrost_wireframe_drawn_filled(ctx, info, count);
   } else if (passes != PAN_WIREFRAME_NONE) {
      raster_gs = panfrost_gs_polygon_mode_state(
         ctx, app_gs ? slot : domain,
         app_gs ? 0 : domain->nir->info.outputs_written, MESA_PRIM_TRIANGLES,
         info, count);
      /* 无法创建：原因已写，按实心画 */
      if (!raster_gs)
         passes = PAN_WIREFRAME_NONE;
   }

   if (passes == PAN_WIREFRAME_TWO_PASSES) {
      const bool rerun =
         ctx->uncompiled[MESA_SHADER_VERTEX]->writes_external_memory ||
         ctx->uncompiled[MESA_SHADER_TESS_CTRL]->writes_external_memory ||
         domain->writes_external_memory;

      panfrost_wireframe_rerun(info, count,
                               rerun ? "vertex, hull or domain shader" : NULL);

      ctx->wireframe_capture = true;
      panfrost_tess_draw_pass(pipe, info, drawid_offset, indirect, draws,
                              num_draws, rast_prim, NULL);
      ctx->wireframe_capture = false;
   }

   if (raster_gs) {
      const struct panfrost_wireframe_raster r =
         panfrost_wireframe_raster_begin(ctx, passes);

      panfrost_tess_draw_pass(pipe, info, drawid_offset, indirect, draws,
                              num_draws, rast_prim, raster_gs);
      panfrost_wireframe_raster_end(ctx, &r);
      return;
   }

   panfrost_tess_draw_pass(pipe, info, drawid_offset, indirect, draws,
                           num_draws, rast_prim, NULL);
#endif
}
