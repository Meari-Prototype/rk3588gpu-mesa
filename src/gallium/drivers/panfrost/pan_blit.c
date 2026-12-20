/*
 * Copyright (C) 2014 Broadcom
 * Copyright (C) 2019 Collabora, Ltd.
 * SPDX-License-Identifier: MIT
 */

#include "util/format/u_format.h"
#include "util/perf/cpu_trace.h"
#include "pan_blit_save.h"
#include "pan_context.h"
#include "pan_resource.h"
#include "pan_util.h"

void
panfrost_blitter_save(struct panfrost_context *ctx,
                      const enum panfrost_blitter_op blitter_op)
{
   panfrost_blitter_save_to(ctx, ctx->blitter, blitter_op);
}

void
panfrost_blitter_save_to(struct panfrost_context *ctx,
                         struct blitter_context *blitter,
                         const enum panfrost_blitter_op blitter_op)
{

   util_blitter_save_vertex_buffers(blitter, ctx->vertex_buffers,
                                    util_last_bit(ctx->vb_mask));
   util_blitter_save_vertex_elements(blitter, ctx->vertex);
   /* 顶点、外壳、域与几何四个阶段一起保存：屏幕报告外壳与域（或几何）阶段时，
    * u_blitter 绘制矩形之前解绑这些阶段、绘制之后按这里保存的值恢复，没有保存会断言。
    * 保存哪几个阶段与为什么不按屏幕能力分支见 pan_blit_save.h */
   pan_blitter_save_shader_stages(blitter,
                                  ctx->uncompiled[MESA_SHADER_VERTEX],
                                  ctx->uncompiled[MESA_SHADER_TESS_CTRL],
                                  ctx->uncompiled[MESA_SHADER_TESS_EVAL],
                                  ctx->uncompiled[MESA_SHADER_GEOMETRY]);
   util_blitter_save_rasterizer(blitter, ctx->rasterizer);
   util_blitter_save_viewport(blitter, &ctx->pipe_viewport);
   /* 存下当前的流输出目标。blitter 收尾时按存下的目标恢复；存 0 个就等于全部解绑，
    * D3D 在 SOSetTargets 与 Draw 之间清一次渲染目标，流输出就会丢失。
    * 恢复时偏移传 -1（接着写）；没绑目标时存 0 个 */
   util_blitter_save_so_targets(blitter, ctx->streamout.num_targets,
                                ctx->streamout.targets, MESA_PRIM_UNKNOWN);

   if (blitter_op & PAN_SAVE_FRAGMENT_STATE) {
      if (blitter_op & PAN_SAVE_FRAGMENT_CONSTANT)
         util_blitter_save_fragment_constant_buffer_slot(
            blitter, ctx->constant_buffer[MESA_SHADER_FRAGMENT].cb);

      util_blitter_save_blend(blitter, ctx->blend);
      util_blitter_save_depth_stencil_alpha(blitter, ctx->depth_stencil);
      util_blitter_save_stencil_ref(blitter, &ctx->stencil_ref);
      util_blitter_save_fragment_shader(blitter,
                                        ctx->uncompiled[MESA_SHADER_FRAGMENT]);
      util_blitter_save_sample_mask(blitter, ctx->sample_mask,
                                    ctx->min_samples);
      util_blitter_save_scissor(blitter, &ctx->scissor);
   }

   if (blitter_op & PAN_SAVE_FRAMEBUFFER)
      util_blitter_save_framebuffer(blitter, &ctx->pipe_framebuffer);

   if (blitter_op & PAN_SAVE_TEXTURES) {
      util_blitter_save_fragment_sampler_states(
         blitter, ctx->sampler_count[MESA_SHADER_FRAGMENT],
         (void **)(&ctx->samplers[MESA_SHADER_FRAGMENT]));
      util_blitter_save_fragment_sampler_views(
         blitter, ctx->sampler_view_count[MESA_SHADER_FRAGMENT],
         (struct pipe_sampler_view **)&ctx->sampler_views[MESA_SHADER_FRAGMENT]);
   }

   if (!(blitter_op & PAN_DISABLE_RENDER_COND)) {
      util_blitter_save_render_condition(blitter,
                                         (struct pipe_query *)ctx->cond_query,
                                         ctx->cond_cond, ctx->cond_mode);
   }
}

void
panfrost_blit_no_afbc_legalization(struct pipe_context *pipe,
                                   const struct pipe_blit_info *info)
{
   MESA_TRACE_FUNC();

   struct panfrost_context *ctx = pan_context(pipe);

   panfrost_blitter_save(ctx, info->render_condition_enable
                                 ? PAN_RENDER_BLIT_COND
                                 : PAN_RENDER_BLIT);
   /* blitter 的拷贝 / 缩放是内部绘制，不进管线统计 */
   panfrost_internal_draw_begin(ctx);
   util_blitter_blit(ctx->blitter, info, NULL);
   panfrost_internal_draw_end(ctx);
}

void
panfrost_blit(struct pipe_context *pipe, const struct pipe_blit_info *info)
{
   MESA_TRACE_FUNC();

   struct panfrost_context *ctx = pan_context(pipe);

   if (info->render_condition_enable && !panfrost_render_condition_check(ctx))
      return;

   if (!util_blitter_is_blit_supported(ctx->blitter, info))
      UNREACHABLE("Unsupported blit\n");

   /* Legalize here because it could trigger a recursive blit otherwise */
   struct panfrost_resource *src = pan_resource(info->src.resource);
   enum pipe_format src_view_format = util_format_linear(info->src.format);

   /* blit（含格式合法化触发的 blit）不是应用发出的绘制，
    * 管线统计不记；真正的 blitter 绘制在 panfrost_blit_no_afbc_legalization
    * 里另有一次 begin / end（计数可嵌套）。 */
   panfrost_internal_draw_begin(ctx);

   pan_legalize_format(ctx, src, src_view_format, false, false);

   struct panfrost_resource *dst = pan_resource(info->dst.resource);
   enum pipe_format dst_view_format = util_format_linear(info->dst.format);
   pan_legalize_format(ctx, dst, dst_view_format, true, false);

   panfrost_flush_all_batches(ctx, "Blit");
   panfrost_blit_no_afbc_legalization(pipe, info);
   panfrost_flush_all_batches(ctx, "Blit");

   panfrost_internal_draw_end(ctx);
}
