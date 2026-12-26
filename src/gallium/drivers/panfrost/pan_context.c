/*
 * Copyright (C) 2019-2020 Collabora, Ltd.
 * © Copyright 2018 Alyssa Rosenzweig
 * Copyright © 2014-2017 Broadcom
 * Copyright (C) 2017 Intel Corporation
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <poll.h>
#include <stdlib.h>

#include "pan_bo.h"
#include "pan_context.h"
#include "pan_image_slots.h"
#include "pan_minmax_cache.h"
#include "pan_so_stats.h"
#include "pan_tess_stats.h"
#include "pan_tex2d_from_buf.h"

#include "util/format/u_format.h"
#include "util/half_float.h"
#include "util/libsync.h"
#include "util/macros.h"
#include "util/os_misc.h"
#include "util/u_debug_cb.h"
#include "util/u_helpers.h"
#include "util/u_inlines.h"
#include "util/u_math.h"
#include "util/u_memory.h"
#include "util/u_prim.h"
#include "util/u_prim_restart.h"
#include "util/u_printf.h"
#include "util/u_surface.h"
#include "util/u_upload_mgr.h"
#include "util/u_vbuf.h"
#include "util/perf/cpu_trace.h"

#include "compiler/pan_compiler.h"
#include "compiler/nir/nir_serialize.h"
#include "decode.h"
#include "pan_device.h"
#include "pan_fence.h"
#include "pan_screen.h"
#include "pan_util.h"

#ifdef _WIN32
/* panfrost_wddm_context_runtime_hcontext 要组 id → 运行时 HANDLE */
#include "lib/kmod/pan_wddm_kmod.h"
/* panfrost_wddm_context_sync（前端同步口） */
#include <errno.h>
#include "util/os_time.h"
/* 上下文栅栏的等待按 pan_fence_wait.h 的判定收尾（与
 * panfrost_fence_finish 同一份），CPU 等待返回 0 但读数没到点不算完成 */
#include "pan_fence_sem.h"
#include "pan_fence_wait.h"
/* fence_server_sync 与 fence_server_signal 失败时的记账 */
#include "pan_sync_account.h"
#include "pan_wddm_sync.h"
#endif

/* 帧缓冲层数超过一个批能绑的层数时的整帧清除。批次只绑前 PAN_MAX_LAYERS 层，
 * 批次自带的清除与全屏四边形都写不到其后的层，所以改为逐个附件清：
 * clear_render_target 与 clear_depth_stencil 把层范围分段，每段清一次。每个附件
 * 只清帧缓冲的前 layers 层（各附件层数的最小值），与批次清除的范围相同。
 * 渲染条件已由调用方判过，这里不再判。 */
static void
panfrost_clear_attachments(struct pipe_context *pipe, unsigned buffers,
                           const union pipe_color_union *color, double depth,
                           unsigned stencil, unsigned layers)
{
   struct panfrost_context *ctx = pan_context(pipe);
   const unsigned width = ctx->pipe_framebuffer.width;
   const unsigned height = ctx->pipe_framebuffer.height;

   /* 每次清除由 u_blitter 换上自己的帧缓冲再恢复，所以每轮重新读绑定。 */
   for (unsigned i = 0; i < ctx->pipe_framebuffer.nr_cbufs; i++) {
      if (!(buffers & (PIPE_CLEAR_COLOR0 << i)) ||
          !ctx->pipe_framebuffer.cbufs[i].texture)
         continue;

      struct pipe_surface surf = ctx->pipe_framebuffer.cbufs[i];

      surf.last_layer = surf.first_layer + layers - 1;
      pipe->clear_render_target(pipe, &surf, color, 0, 0, width, height,
                                false);
   }

   if ((buffers & PIPE_CLEAR_DEPTHSTENCIL) &&
       ctx->pipe_framebuffer.zsbuf.texture) {
      struct pipe_surface surf = ctx->pipe_framebuffer.zsbuf;

      surf.last_layer = surf.first_layer + layers - 1;
      pipe->clear_depth_stencil(pipe, &surf, buffers & PIPE_CLEAR_DEPTHSTENCIL,
                                depth, stencil, 0, 0, width, height, false);
   }
}

static void
panfrost_clear(struct pipe_context *pipe, unsigned buffers,
               const struct pipe_scissor_state *scissor_state,
               const union pipe_color_union *color, double depth,
               unsigned stencil)
{
   MESA_TRACE_FUNC();

   if (!panfrost_render_condition_check(pan_context(pipe)))
      return;

   const unsigned fb_layers =
      panfrost_fb_layer_count(&pan_context(pipe)->pipe_framebuffer);

   if (fb_layers > PAN_MAX_LAYERS) {
      panfrost_clear_attachments(pipe, buffers, color, depth, stencil,
                                 fb_layers);
      return;
   }

   /* Only get batch after checking the render condition, since the check can
    * cause the batch to be flushed.
    */
   struct panfrost_context *ctx = pan_context(pipe);
   struct panfrost_batch *batch = panfrost_get_batch_for_fbo(ctx);
   if (!batch)
      return;

   /* At the start of the batch, we can clear for free */
   if (batch->draw_count == 0) {
      panfrost_batch_clear(batch, buffers, color, depth, stencil);
      return;
   }

   /* Once there is content, clear with a fullscreen quad */
   panfrost_blitter_save(ctx, PAN_RENDER_CLEAR);

   perf_debug(ctx, "Clearing with quad");
   /* blitter 的四边形是内部绘制，不进管线统计 */
   panfrost_internal_draw_begin(ctx);
   util_blitter_clear(
      ctx->blitter, ctx->pipe_framebuffer.width, ctx->pipe_framebuffer.height,
      util_framebuffer_get_num_layers(&ctx->pipe_framebuffer), buffers, color,
      depth, stencil,
      util_framebuffer_get_num_samples(&ctx->pipe_framebuffer) > 1);
   panfrost_internal_draw_end(ctx);
}

bool
panfrost_writes_point_size(struct panfrost_context *ctx)
{
   struct panfrost_compiled_shader *vs = ctx->prog[MESA_SHADER_VERTEX];
   assert(vs != NULL);

   return vs->info.vs.writes_point_size && ctx->active_prim == MESA_PRIM_POINTS;
}

/* The entire frame is in memory -- send it off to the kernel! */

void
panfrost_flush(struct pipe_context *pipe, struct pipe_fence_handle **fence,
               unsigned flags)
{
   MESA_TRACE_FUNC();

   struct panfrost_context *ctx = pan_context(pipe);
   struct panfrost_device *dev = pan_device(pipe->screen);

   /* Submit all pending jobs */
   panfrost_flush_all_batches(ctx, "Gallium flush");

   /* 诊断开关打开时，本帧的批次都已交出：等 GPU 用完细分 heap 之后读各批描述符的
    * 溢出位并写原因。开关关时这一步是空操作 */
   panfrost_tess_heap_diag_check(ctx);

   if (fence) {
      struct pipe_fence_handle *f = panfrost_fence_create(ctx);
      pipe->screen->fence_reference(pipe->screen, fence, NULL);
      *fence = f;
   }

   if (dev->debug & PAN_DBG_TRACE)
      pandecode_next_frame(dev->decode_ctx);
}

static void
panfrost_texture_barrier(struct pipe_context *pipe, unsigned flags)
{
   struct panfrost_context *ctx = pan_context(pipe);
   panfrost_flush_all_batches(ctx, "Texture barrier");
}

static void
panfrost_set_frontend_noop(struct pipe_context *pipe, bool enable)
{
   struct panfrost_context *ctx = pan_context(pipe);
   panfrost_flush_all_batches(ctx, "Frontend no-op change");
   ctx->is_noop = enable;
}

static void
panfrost_generic_cso_delete(struct pipe_context *pctx, void *hwcso)
{
   free(hwcso);
}

static void
panfrost_bind_blend_state(struct pipe_context *pipe, void *cso)
{
   struct panfrost_context *ctx = pan_context(pipe);
   ctx->blend = cso;
   ctx->dirty |= PAN_DIRTY_BLEND;

   /* 写 COLOR[1] 的 TGSI FS 的变体跟着"rt0 读不读 SRC1"走
    *（panfrost_build_fs_key）。只看当前变体的 key，不读旧的混合态 CSO；
    * 变体真换了才置脏位（着色器 + TLS：新变体的 tls_size 可能不同，同
    * panfrost_bind_shader_state），别的 FS / 混合态切换一步不多走。 */
   struct panfrost_uncompiled_shader *fs = ctx->uncompiled[MESA_SHADER_FRAGMENT];
   struct panfrost_compiled_shader *old = ctx->prog[MESA_SHADER_FRAGMENT];

   bool reads_src1 = ctx->blend && panfrost_blend_reads_src1(&ctx->blend->base);

   if (fs && fs->tgsi_color1 && old && old->key.fs.dual_src_blend != reads_src1) {
      panfrost_update_shader_variant(ctx, MESA_SHADER_FRAGMENT);
      if (ctx->prog[MESA_SHADER_FRAGMENT] != old) {
         ctx->dirty |= PAN_DIRTY_TLS_SIZE;
         ctx->dirty_shader[MESA_SHADER_FRAGMENT] |= PAN_DIRTY_STAGE_SHADER;
      }
   }
}

static void
panfrost_set_blend_color(struct pipe_context *pipe,
                         const struct pipe_blend_color *blend_color)
{
   struct panfrost_context *ctx = pan_context(pipe);
   ctx->dirty |= PAN_DIRTY_BLEND;

   if (blend_color)
      ctx->blend_color = *blend_color;
}

/* Create a final blend given the context */

uint64_t
panfrost_get_blend(struct panfrost_batch *batch, unsigned rti)
{
   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   struct panfrost_blend_state *blend = ctx->blend;
   struct pan_blend_info info = blend->info[rti];
   struct pipe_surface *surf = &batch->key.cbufs[rti];
   enum pipe_format fmt = surf->format;

   bool is_float = util_format_is_float(fmt);
   bool fixed_function = is_float ? info.fixed_function_float
                                  : info.fixed_function;

   /* Use fixed-function if the equation permits, the format is blendable,
    * and no more than one unique constant is accessed */
   if (fixed_function && dev->blendable_formats[fmt].internal &&
       !blend->base.alpha_to_one &&
       pan_blend_is_homogenous_constant(info.constant_mask,
                                        ctx->blend_color.color)) {
      return 0;
   }

   /* On all architectures, we can disable writes for a blend descriptor,
    * at which point the format doesn't matter.
    */
   if (!info.enabled)
      return 0;

   /* On Bifrost and newer, we can also use fixed-function for opaque
    * output regardless of the format by configuring the appropriate
    * conversion descriptor in the internal blend descriptor. (Midgard
    * requires a blend shader even for this case.)
    */
   if (dev->arch >= 6 && info.opaque && !blend->base.alpha_to_one)
      return 0;

   /* Otherwise, we need to grab a shader */
   struct pan_blend_state pan_blend = blend->pan;
   unsigned nr_samples = surf->nr_samples ?: surf->texture->nr_samples;

   pan_blend.rts[rti].format = fmt;
   pan_blend.rts[rti].nr_samples = nr_samples;
   pan_blend.rts[rti].equation.is_float = is_float;
   memcpy(pan_blend.constants, ctx->blend_color.color,
          sizeof(pan_blend.constants));

   struct panfrost_compiled_shader *ss = ctx->prog[MESA_SHADER_FRAGMENT];

   /* Default for Midgard */
   nir_alu_type col0_type = nir_type_float32;
   nir_alu_type col1_type = nir_type_float32;

   /* Bifrost has per-output types, respect them */
   if (dev->arch >= 6) {
      col0_type = ss->info.bifrost.blend[rti].type;
      col1_type = ss->info.bifrost.blend_src1_type;
   }

   simple_mtx_lock(&dev->blend_shaders.lock);
   struct pan_blend_shader *shader =
      pan_screen(ctx->base.screen)
         ->vtbl.get_blend_shader(&dev->blend_shaders, &pan_blend, col0_type,
                                 col1_type, rti);
   uint64_t address = shader->address;
   simple_mtx_unlock(&dev->blend_shaders.lock);

   return address;
}

/* 写光栅 CSO 上的强制采样数（入口说明见 pan_context.h）。CSO 已经绑定时同时
 * 更新上下文上的那一份 */
void
panfrost_rasterizer_set_force_samples(struct pipe_context *pctx,
                                      struct panfrost_rasterizer *rast,
                                      unsigned force_samples)
{
   struct panfrost_context *ctx = pan_context(pctx);
   struct panfrost_rasterizer_head *head =
      (struct panfrost_rasterizer_head *)rast;

   if (!rast)
      return;

   if (force_samples != 0 && force_samples != 1 && force_samples != 4 &&
       force_samples != 8 && force_samples != 16) {
      static unsigned log_cnt;
      if (++log_cnt <= 8) {
         mesa_logw("panfrost: rasterizer state %p force_samples=%u ignored, "
                   "accepted values are 0, 1, 4, 8 and 16 (#%u)",
                   (void *)rast, force_samples, log_cnt);
      }
      force_samples = 0;
   }

   head->force_samples = force_samples;

   if (ctx->rasterizer == rast) {
      const bool had_force_samples = ctx->rasterizer_force_samples > 1;

      ctx->rasterizer_force_samples = force_samples;
      if (had_force_samples != (force_samples > 1))
         panfrost_update_shader_variant(ctx, MESA_SHADER_FRAGMENT);
   }
}

static void
panfrost_bind_rasterizer_state(struct pipe_context *pctx, void *hwcso)
{
   struct panfrost_context *ctx = pan_context(pctx);
   const bool had_force_samples = ctx->rasterizer_force_samples > 1;

   ctx->rasterizer = hwcso;
   /* 绑定的这一份强制采样数。绘制时由批次核对（同批不同取值换批） */
   ctx->rasterizer_force_samples =
      hwcso ? ((const struct panfrost_rasterizer_head *)hwcso)->force_samples
            : 0;

   /* 片元变体按"强制采样数大于 1"选。取值跨过 1 时重选，
    * 其余情况不编译新变体。 */
   if (had_force_samples != (ctx->rasterizer_force_samples > 1))
      panfrost_update_shader_variant(ctx, MESA_SHADER_FRAGMENT);

   /* We can assume rasterizer is always dirty, the dependencies are
    * too intricate to bother tracking in detail. However we could
    * probably diff the renderers for viewport dirty tracking, that
    * just cares about the scissor enable and the depth clips. */
   ctx->dirty |= PAN_DIRTY_SCISSOR | PAN_DIRTY_RASTERIZER;
}

static void
panfrost_set_shader_images(struct pipe_context *pctx,
                           mesa_shader_stage shader, unsigned start_slot,
                           unsigned count, unsigned unbind_num_trailing_slots,
                           const struct pipe_image_view *iviews)
{
   struct panfrost_context *ctx = pan_context(pctx);
   ctx->dirty_shader[shader] |= PAN_DIRTY_STAGE_IMAGE;

   /* Unbind start_slot...start_slot+count+unbind_num_trailing_slots */
   if (!iviews) {
      for (int i = start_slot;
           i < start_slot + count + unbind_num_trailing_slots; i++) {
         pipe_resource_reference(&ctx->images[shader][i].resource, NULL);
      }

      /* 视图已经解开的槽，掩码位一并清掉。仅清 count 时，后面的槽仍标成已绑，
       * 发射会按已绑去填一个空视图。 */
      ctx->image_mask[shader] = pan_image_mask_clear_range(
         ctx->image_mask[shader], start_slot,
         count + unbind_num_trailing_slots);
      return;
   }

   /* fix up AFBC/AFRC; we do this before starting setup because it involves a
      blit, so we need a consistent image state */
   for (int i = 0; i < count; i++) {
      const struct pipe_image_view *image = &iviews[i];
      if (!image->resource)
         continue;

      struct panfrost_resource *rsrc = pan_resource(image->resource);

      /* Images don't work with AFBC/AFRC, since they require pixel-level
       * granularity */
      if (drm_is_afbc(rsrc->modifier) || drm_is_afrc(rsrc->modifier)) {
         pan_resource_modifier_convert(
            ctx, rsrc, DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED, true,
            "Shader image");
      }
   }

   /* Bind start_slot...start_slot+count */
   for (int i = 0; i < count; i++) {
      const struct pipe_image_view *image = &iviews[i];
      ctx->image_mask[shader] = pan_image_mask_set(
         ctx->image_mask[shader], start_slot + i, image->resource != NULL);
      if (!image->resource) {
         util_copy_image_view(&ctx->images[shader][start_slot + i], NULL);
         continue;
      }
      util_copy_image_view(&ctx->images[shader][start_slot + i], image);
   }

   /* Unbind start_slot+count...start_slot+count+unbind_num_trailing_slots */
   for (int i = 0; i < unbind_num_trailing_slots; i++) {
      ctx->image_mask[shader] = pan_image_mask_set(
         ctx->image_mask[shader], start_slot + count + i, false);
      util_copy_image_view(&ctx->images[shader][start_slot + count + i], NULL);
   }
}

static void
panfrost_bind_vertex_elements_state(struct pipe_context *pctx, void *hwcso)
{
   struct panfrost_context *ctx = pan_context(pctx);
   ctx->vertex = hwcso;
   ctx->dirty |= PAN_DIRTY_VERTEX;
}

static void
panfrost_bind_sampler_states(struct pipe_context *pctx,
                             mesa_shader_stage shader, unsigned start_slot,
                             unsigned num_sampler, void **sampler)
{
   struct panfrost_context *ctx = pan_context(pctx);
   ctx->dirty_shader[shader] |= PAN_DIRTY_STAGE_SAMPLER;

   for (unsigned i = 0; i < num_sampler; i++) {
      unsigned p = start_slot + i;
      ctx->samplers[shader][p] = sampler ? sampler[i] : NULL;
      if (ctx->samplers[shader][p])
         ctx->valid_samplers[shader] |= BITFIELD_BIT(p);
      else
         ctx->valid_samplers[shader] &= ~BITFIELD_BIT(p);
   }

   ctx->sampler_count[shader] = util_last_bit(ctx->valid_samplers[shader]);
}

static void
panfrost_set_vertex_buffers(struct pipe_context *pctx, unsigned num_buffers,
                            const struct pipe_vertex_buffer *buffers)
{
   struct panfrost_context *ctx = pan_context(pctx);

   util_set_vertex_buffers_mask(ctx->vertex_buffers, &ctx->vb_mask, buffers,
                                num_buffers);

   ctx->dirty |= PAN_DIRTY_VERTEX;
}

static void
panfrost_set_constant_buffer(struct pipe_context *pctx,
                             mesa_shader_stage shader, uint index,
                             const struct pipe_constant_buffer *buf)
{
   struct panfrost_context *ctx = pan_context(pctx);
   struct panfrost_constant_buffer *pbuf = &ctx->constant_buffer[shader];

   util_copy_constant_buffer(&pbuf->cb[index], buf);

   unsigned mask = (1 << index);

   if (unlikely(!buf)) {
      pbuf->enabled_mask &= ~mask;
      return;
   }

   pbuf->enabled_mask |= mask;
   ctx->dirty_shader[shader] |= PAN_DIRTY_STAGE_CONST;
}

static void
panfrost_set_stencil_ref(struct pipe_context *pctx,
                         const struct pipe_stencil_ref ref)
{
   struct panfrost_context *ctx = pan_context(pctx);
   ctx->stencil_ref = ref;
   ctx->dirty |= PAN_DIRTY_ZS;
}

/* 纹素缓冲的掩码只收一维纹素缓冲。缓冲上的二维图像按二维纹理发射，不进掩码。 */
static bool
panfrost_view_is_texel_buffer(const struct pipe_sampler_view *view)
{
   return view && pan_view_kind(view->target, view->is_tex2d_from_buf) ==
                     PAN_VIEW_KIND_BUFFER;
}

static void
panfrost_set_sampler_views(struct pipe_context *pctx,
                           mesa_shader_stage shader, unsigned start_slot,
                           unsigned num_views,
                           unsigned unbind_num_trailing_slots,
                           struct pipe_sampler_view **views)
{
   struct panfrost_context *ctx = pan_context(pctx);
   ctx->dirty_shader[shader] |= PAN_DIRTY_STAGE_TEXTURE;

   unsigned new_nr = 0;
   unsigned i;

   for (i = 0; i < num_views; ++i) {
      struct pipe_sampler_view *view = views ? views[i] : NULL;
      unsigned p = i + start_slot;

      if (view)
         new_nr = p + 1;

      if (panfrost_view_is_texel_buffer(view))
         BITSET_SET(ctx->texture_buffer[shader].mask, p);
      else
         BITSET_CLEAR(ctx->texture_buffer[shader].mask, p);

      pipe_sampler_view_reference(
         (struct pipe_sampler_view **)&ctx->sampler_views[shader][p], view);
   }

   for (; i < num_views + unbind_num_trailing_slots; i++) {
      unsigned p = i + start_slot;
      BITSET_CLEAR(ctx->texture_buffer[shader].mask, p);
      pipe_sampler_view_reference(
         (struct pipe_sampler_view **)&ctx->sampler_views[shader][p], NULL);
   }

   /* If the sampler view count is higher than the greatest sampler view
    * we touch, it can't change */
   if (ctx->sampler_view_count[shader] >
       start_slot + num_views + unbind_num_trailing_slots)
      return;

   /* If we haven't set any sampler views here, search lower numbers for
    * set sampler views */
   if (new_nr == 0) {
      for (i = 0; i < start_slot; ++i) {
         struct pipe_sampler_view *view =
            (struct pipe_sampler_view *)ctx->sampler_views[shader][i];
         if (view)
            new_nr = i + 1;
         if (panfrost_view_is_texel_buffer(view))
            BITSET_SET(ctx->texture_buffer[shader].mask, i);
         else
            BITSET_CLEAR(ctx->texture_buffer[shader].mask, i);
      }
   }

   ctx->sampler_view_count[shader] = new_nr;
}

static void
panfrost_set_shader_buffers(struct pipe_context *pctx,
                            mesa_shader_stage shader, unsigned start,
                            unsigned count,
                            const struct pipe_shader_buffer *buffers,
                            unsigned writable_bitmask)
{
   struct panfrost_context *ctx = pan_context(pctx);

   util_set_shader_buffers_mask(ctx->ssbo[shader], &ctx->ssbo_mask[shader],
                                buffers, start, count);

   ctx->dirty_shader[shader] |= PAN_DIRTY_STAGE_SSBO;
}

static void
panfrost_set_framebuffer_state(struct pipe_context *pctx,
                               const struct pipe_framebuffer_state *fb)
{
   struct panfrost_context *ctx = pan_context(pctx);
   struct panfrost_device *dev = pan_device(pctx->screen);
   struct pan_batch_timing *tm = &dev->timing;
   const bool had_color_attachment = ctx->fb_rt_mask != 0;
   const uint64_t timing_start = pan_batch_timing_begin();

   util_copy_framebuffer_state(&ctx->pipe_framebuffer, fb);
   ctx->batch = NULL;

   /* Hot draw call path needs the mask of active render targets */
   ctx->fb_rt_mask = 0;

   for (unsigned i = 0; i < ctx->pipe_framebuffer.nr_cbufs; ++i) {
      if (ctx->pipe_framebuffer.cbufs[i].texture)
         ctx->fb_rt_mask |= BITFIELD_BIT(i);
   }

   /* 片元变体按"绑没绑颜色渲染目标"选。有无跨过零时
    * 重选，其余情况不编译新变体。 */
   if (had_color_attachment != (ctx->fb_rt_mask != 0))
      panfrost_update_shader_variant(ctx, MESA_SHADER_FRAGMENT);

   /* 绑上一组渲染目标 = 一次批次切换：记下上一次绑定到这次之间前端做的工作
    * （含运行时自己的每绘制工作）与本次绑定的耗时，建批时转入批次。清空帧缓冲
    * 的那次绑定不算切换，只更新时刻。两次读数都只保留最近一次，建批时取走。 */
   if (timing_start) {
      const uint64_t timing_end = (uint64_t)os_time_get_nano();

      if (fb->nr_cbufs > 0 && fb->cbufs[0].texture) {
         if (tm->last_setfb_ns)
            tm->ns[PAN_BATCH_TIMING_FRONT] = timing_start - tm->last_setfb_ns;
         tm->ns[PAN_BATCH_TIMING_SETFB] = timing_end - timing_start;
      }

      tm->last_setfb_ns = timing_end;
   }
}

static void
panfrost_bind_depth_stencil_state(struct pipe_context *pipe, void *cso)
{
   struct panfrost_context *ctx = pan_context(pipe);
   ctx->depth_stencil = cso;
   ctx->dirty |= PAN_DIRTY_ZS;
}

static void
panfrost_set_sample_mask(struct pipe_context *pipe, unsigned sample_mask)
{
   struct panfrost_context *ctx = pan_context(pipe);
   ctx->sample_mask = sample_mask;
   ctx->dirty |= PAN_DIRTY_MSAA;
}

static void
panfrost_set_min_samples(struct pipe_context *pipe, unsigned min_samples)
{
   struct panfrost_context *ctx = pan_context(pipe);
   ctx->min_samples = min_samples;
   ctx->dirty |= PAN_DIRTY_MSAA;
}

/* 视口与裁剪框的槽数沿用了 gallium 的数组长度（PIPE_MAX_VIEWPORTS）。 */
static_assert(PAN_MAX_VIEWPORTS == PIPE_MAX_VIEWPORTS, "viewport slot count");

static void
panfrost_set_viewport_states(struct pipe_context *pipe, unsigned start_slot,
                             unsigned num_viewports,
                             const struct pipe_viewport_state *viewports)
{
   struct panfrost_context *ctx = pan_context(pipe);
   unsigned first;
   unsigned count = pan_viewport_array_clamp(start_slot, num_viewports, &first);

   if (!count)
      return;

   for (unsigned i = 0; i < count; i++)
      *pan_viewport_state(ctx, first + i) = viewports[i];

   ctx->viewport_count =
      pan_viewport_array_count_after_update(ctx->viewport_count, first, count);
   ctx->dirty |= PAN_DIRTY_VIEWPORT;
}

static void
panfrost_set_scissor_states(struct pipe_context *pipe, unsigned start_slot,
                            unsigned num_scissors,
                            const struct pipe_scissor_state *scissors)
{
   struct panfrost_context *ctx = pan_context(pipe);
   unsigned first;
   unsigned count = pan_viewport_array_clamp(start_slot, num_scissors, &first);

   if (!count)
      return;

   for (unsigned i = 0; i < count; i++)
      *pan_scissor_state(ctx, first + i) = scissors[i];

   ctx->scissor_count =
      pan_viewport_array_count_after_update(ctx->scissor_count, first, count);
   ctx->dirty |= PAN_DIRTY_SCISSOR;
}

static void
panfrost_set_polygon_stipple(struct pipe_context *pipe,
                             const struct pipe_poly_stipple *stipple)
{
   // struct panfrost_context *panfrost = pan_context(pipe);
}

static void
panfrost_set_active_query_state(struct pipe_context *pipe, bool enable)
{
   struct panfrost_context *ctx = pan_context(pipe);
   ctx->active_queries = enable;
   ctx->dirty |= PAN_DIRTY_OQ;
}

static void
panfrost_render_condition(struct pipe_context *pipe, struct pipe_query *query,
                          bool condition, enum pipe_render_cond_flag mode)
{
   struct panfrost_context *ctx = pan_context(pipe);

   ctx->cond_query = (struct panfrost_query *)query;
   ctx->cond_cond = condition;
   ctx->cond_mode = mode;
}

static void
panfrost_destroy(struct pipe_context *pipe)
{
   struct panfrost_context *panfrost = pan_context(pipe);
#ifdef _WIN32
   /* Windows 下 dev 只被 #else 里的 Destroy 用到，不声明 */
#else
   struct panfrost_device *dev = pan_device(pipe->screen);
#endif

   pan_screen(pipe->screen)->vtbl.context_cleanup(panfrost);

   u_printf_destroy(&panfrost->printf.ctx);
   panfrost_bo_unreference(panfrost->printf.bo);

   if (panfrost->writers)
      _mesa_hash_table_destroy(panfrost->writers, NULL);

   if (panfrost->video_saver)
      util_blitter_destroy(panfrost->video_saver);
   if (panfrost->blitter)
      util_blitter_destroy(panfrost->blitter);

   util_unreference_framebuffer_state(&panfrost->pipe_framebuffer);
   if (pipe->stream_uploader)
      u_upload_destroy(pipe->stream_uploader);

   /* 拷贝着色器的二进制在着色器池里，先删着色器再清池 */
   panfrost_resource_context_destroy(panfrost);

   panfrost_pool_cleanup(&panfrost->descs);
   panfrost_pool_cleanup(&panfrost->shaders);
   panfrost_afbc_context_destroy(panfrost);

   util_dynarray_foreach(&panfrost->global_buffers, struct pipe_resource *, res) {
      pipe_resource_reference(res, NULL);
   }

   util_dynarray_fini(&panfrost->global_buffers);

   if (panfrost->so_counters)
      pipe_resource_reference(&panfrost->so_counters, NULL);

   /* 管线统计的 GPU 计数缓冲 */
   if (panfrost->gs_stats)
      pipe_resource_reference(&panfrost->gs_stats, NULL);

   /* 细分 heap（上下文一块只给 GPU 用的缓冲）与诊断登记里持有的池 BO 引用 */
   panfrost_tess_context_cleanup(panfrost);

#ifdef _WIN32
   /* Windows 下没有 in_sync_obj / syncobj 字段（见 pan_context.h）。提交栅栏的
    * 句柄由 holder 的引用计数管，快照可能还活着，这里只放上下文自己那一个引用，
    * 不直接 Destroy。屏障 fence 归本上下文，建过就毁（尽力清理，失败不影响拆） */
   /* D11-OPT-TGVA：平铺资源的占位分配归本上下文，建过就放。占位块被尚未
    * 完成的页表更新引用（NULL 映射的 MAP 指向它），而 Deallocate2 的 Flags 0
    * 只等命令队列上已排队的命令（pan_wddm_kmod.c 的 wddm_bo_free 注：
    * "VidMm 等已排队命令运行完再毁"），不覆盖分页队列的引用。所以先等分页队列
    * 的待同步点（pan_wddm_kmod_vm_paging_point 取点、
    * pan_wddm_fence_wait_from_cpu 等），再放。依据：
    * pan_wddm_kmod.c 的 wddm_bo_free（Deallocate2 Flags 0）与
    * pan_wddm_kmod_vm_paging_point（paging_pending）。这里不调
    * panfrost_wddm_tile_wait_idle：它先 flush，而本函数已经拆了 blitter 与
    * 资源池，拆上下文时不再提交新批次。 */
   if (panfrost->tiled_placeholder) {
      struct panfrost_device *dev = pan_device(pipe->screen);
      struct pan_wddm_fence paging_fence;
      uint64_t paging_point = 0;

      if (pan_wddm_kmod_vm_paging_point(dev->kmod.vm, &paging_fence,
                                        &paging_point)) {
         const int wait_ret = pan_wddm_fence_wait_from_cpu(
            dev->kmod.dev, 1, &paging_fence, &paging_point, false,
            OS_TIMEOUT_INFINITE);
         if (wait_ret != 0) {
            static unsigned log_cnt = 0;
            if (log_cnt++ < 3)
               mesa_loge("panfrost: tiled placeholder paging wait failed "
                         "(object=paging queue field=value value=%llu "
                         "ret=%d); the placeholder is released anyway",
                         (unsigned long long)paging_point, wait_ret);
         }
      }
      panfrost_bo_unreference(panfrost->tiled_placeholder);
      panfrost->tiled_placeholder = NULL;
   }
   /* context_cleanup 已等完本上下文的作业并销毁组，排在组上的等待与信号不再执行：
    * 放掉为它们持住的快照（pan_fence_life.h 的保留表） */
   panfrost_fence_keep_drop(panfrost, true);
   /* 等待表同上：排着的 GPU 等待不再执行，映射入口不用再等它们，放掉记住的快照
    * 引用（pan_fence.c 的 panfrost_server_wait_clear） */
   panfrost_server_wait_clear(panfrost);
   panfrost_fence_holder_unref(panfrost->fence_holder);
   panfrost->fence_holder = NULL;
   panfrost->fence = (struct pan_wddm_fence){0};
   if (panfrost->barrier_fence.handle) {
      pan_wddm_fence_destroy(pan_device(pipe->screen)->kmod.dev,
                             &panfrost->barrier_fence);
      panfrost->barrier_fence = (struct pan_wddm_fence){0};
   }
#else
   drmSyncobjDestroy(panfrost_device_fd(dev), panfrost->in_sync_obj);
   if (panfrost->in_sync_fd != -1) {
      close(panfrost->in_sync_fd);
      panfrost->in_sync_fd = -1;
   }

   drmSyncobjDestroy(panfrost_device_fd(dev), panfrost->syncobj);
#endif
   ralloc_free(pipe);
}

static struct pipe_query *
panfrost_create_query(struct pipe_context *pipe, unsigned type, unsigned index)
{
   struct panfrost_context *ctx = pan_context(pipe);
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   struct panfrost_query *q = rzalloc(pipe, struct panfrost_query);

   q->type = type;
   q->index = index;

   unsigned size = 0;

   switch (q->type) {
   case PIPE_QUERY_OCCLUSION_COUNTER:
   case PIPE_QUERY_OCCLUSION_PREDICATE:
   case PIPE_QUERY_OCCLUSION_PREDICATE_CONSERVATIVE:
      size = sizeof(uint64_t) * dev->core_id_range;
      break;
   case PIPE_QUERY_TIMESTAMP:
      size = sizeof(uint64_t);
      break;
   case PIPE_QUERY_TIME_ELAPSED:
      size = sizeof(uint64_t) * 2;
      break;
   /* 管线统计的 PS 计数借遮挡计数通道（Mali 上没有"像素/片元着色器
    * 调用次数"的计数器，通过深度/模板测试的采样数是能拿到的最接近的值），结果缓冲
    * 同遮挡查询按核分开存 */
   case PIPE_QUERY_PIPELINE_STATISTICS:
      size = sizeof(uint64_t) * dev->core_id_range;
      /* 遮挡计数区之后是 GPU 计数（ctx->gs_stats）的开始与结束快照 */
      q->gpu_snapshot_offset = size;
      q->gpu_snapshot_size = sizeof(struct panfrost_gs_stats);
      size += 2 * q->gpu_snapshot_size;
      break;
   /* 流输出统计与溢出谓词：结果缓冲只放流输出计数（ctx->so_counters）的开始与结束
    * 快照，由命令流在 Begin / End 拷进来 */
   case PIPE_QUERY_SO_STATISTICS:
   case PIPE_QUERY_SO_OVERFLOW_PREDICATE:
   case PIPE_QUERY_SO_OVERFLOW_ANY_PREDICATE:
      q->gpu_snapshot_offset = 0;
      q->gpu_snapshot_size = sizeof(struct panfrost_so_counters);
      size = 2 * q->gpu_snapshot_size;
      break;
   default:
      break;
   }

   /* Allocate a resource for the query results to be stored */
   if (size > 0) {
      q->rsrc =
         pipe_buffer_create(ctx->base.screen, PIPE_BIND_QUERY_BUFFER, 0, size);

      if (!q->rsrc) {
         ralloc_free(q);
         return NULL;
      }

      /* Default to 0 if nothing at all drawn. */
      uint8_t *zeroes = alloca(size);
      memset(zeroes, 0, size);
      pipe_buffer_write(pipe, q->rsrc, 0, size, zeroes);
   }

   return (struct pipe_query *)q;
}

static void
panfrost_destroy_query(struct pipe_context *pipe, struct pipe_query *q)
{
   struct panfrost_query *query = (struct panfrost_query *)q;
   struct panfrost_context *ctx = pan_context(pipe);

   /* 活动中的查询被销毁（D3D 不允许，防御）：把它从通道归属里摘掉，
    * 通道还给另一方 */
   if (query == ctx->occlusion_query) {
      ctx->occlusion_query = NULL;
      pan_oq_end(&ctx->oq, false);
      ctx->dirty |= PAN_DIRTY_OQ;
   } else if (query == ctx->pipeline_stats_query) {
      ctx->pipeline_stats_query = NULL;
      pan_oq_end(&ctx->oq, true);
      ctx->dirty |= PAN_DIRTY_OQ;
   }

   if (query->rsrc)
      pipe_resource_reference(&query->rsrc, NULL);

   ralloc_free(q);
}

static void
panfrost_emit_write_timestamp(struct panfrost_context *ctx,
                              struct panfrost_resource *rsrc, unsigned offset,
                              const char *reason)
{
   struct panfrost_screen *screen = pan_screen(ctx->base.screen);
#ifdef _WIN32
   /* 上下文已丢失（reinit 失败）时 csf_init_batch 早退，panfrost_get_batch
    * 返回 NULL，因此这里先按 csf.is_init 返回。D3D10 的 TIMESTAMP
    * 查询会走到这里（Query.cpp 的 QueryEnd 对非 EVENT 不看 DeviceLost）。
    * 丢失后不写时间戳，查询结果不保证（前端 QueryGetData 检查点报丢失） */
   if (!ctx->csf.is_init)
      return;
#endif
   struct panfrost_batch *batch = panfrost_get_fresh_batch_for_fbo(ctx, reason);

   /* 设备已移除时无法创建批（取批返回 NULL），同样不写 */
   if (!batch)
      return;

   screen->vtbl.emit_write_timestamp(batch, rsrc, offset);
}

/* 查询的 GPU 计数快照（Begin 写开始那一份、End 写结束那一份）：在当前批次的命令流里
 * 把计数缓冲拷进查询的结果缓冲（panfrost_vtable::emit_copy_words），CPU 不等 GPU、不
 * 读回；读结果时等结果缓冲写完（panfrost_get_query_result）。计数由 pre-GS、细分器与
 * 前缀和在 GPU 上累加，同批之前的写由拷贝之前的等待排好，别的批的写由读访问的依赖
 * 排好。计数缓冲无法创建、或架构没有 GPU 计数（v10 以下没有几何着色器模拟）时不拷，
 * 结果缓冲保持建查询时的 0。 */
static void
panfrost_query_gpu_snapshot(struct panfrost_context *ctx,
                            struct panfrost_query *query, bool end)
{
   struct panfrost_screen *screen = pan_screen(ctx->base.screen);

   if (!query->gpu_snapshot_size || !screen->vtbl.emit_copy_words)
      return;

   const bool so = query->type != PIPE_QUERY_PIPELINE_STATISTICS;

   if (!(so ? pan_gs_ensure_so_counters(ctx) : pan_gs_ensure_stats(ctx))) {
      static unsigned fail_cnt;
      if (p_atomic_inc_return(&fail_cnt) <= 4)
         mesa_loge("panfrost: query %u %s snapshot NOT taken: the %s counter"
                   " buffer (%u bytes) could not be created; the result counts"
                   " 0",
                   query->type, end ? "end" : "begin",
                   so ? "stream output" : "pipeline statistics",
                   query->gpu_snapshot_size);
      return;
   }

   struct panfrost_batch *batch = panfrost_get_batch_for_fbo(ctx);
   if (!batch)
      return;

   screen->vtbl.emit_copy_words(
      batch, pan_resource(query->rsrc),
      query->gpu_snapshot_offset + (end ? query->gpu_snapshot_size : 0),
      pan_resource(so ? ctx->so_counters : ctx->gs_stats), 0,
      query->gpu_snapshot_size / sizeof(uint32_t));
}

static bool
panfrost_begin_query(struct pipe_context *pipe, struct pipe_query *q)
{
   struct panfrost_context *ctx = pan_context(pipe);
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   struct panfrost_query *query = (struct panfrost_query *)q;

   switch (query->type) {
   case PIPE_QUERY_OCCLUSION_COUNTER:
   case PIPE_QUERY_OCCLUSION_PREDICATE:
   case PIPE_QUERY_OCCLUSION_PREDICATE_CONSERVATIVE: {
      unsigned size = sizeof(uint64_t) * dev->core_id_range;

      /* Default to 0 if nothing at all drawn. */
      uint8_t *zeroes = alloca(size);
      memset(zeroes, 0, size);
      pipe_buffer_write(pipe, query->rsrc, 0, size, zeroes);

      query->msaa = (ctx->pipe_framebuffer.samples > 1);
      ctx->occlusion_query = query;
      pan_oq_begin(&ctx->oq, false);
      ctx->dirty |= PAN_DIRTY_OQ;
      break;
   }

   case PIPE_QUERY_TIMESTAMP:
   case PIPE_QUERY_TIMESTAMP_DISJOINT:
      /* This is a no op on query start */
      break;

   case PIPE_QUERY_TIME_ELAPSED: {
      struct panfrost_resource *rsrc = pan_resource(query->rsrc);
      panfrost_emit_write_timestamp(ctx, rsrc, 0, "TIME_ELAPSED begin_query");
      break;
   }

      /* Geometry statistics are computed in the driver. XXX: geom/tess
       * shaders.. */

   case PIPE_QUERY_PRIMITIVES_GENERATED:
      query->start = ctx->prims_generated;
      break;
   case PIPE_QUERY_PRIMITIVES_EMITTED:
      query->start = ctx->tf_prims_generated;
      break;

   /* 流输出统计与溢出谓词：pre-GS 写的 GPU 计数，开始快照由命令流拷进结果缓冲 */
   case PIPE_QUERY_SO_STATISTICS:
   case PIPE_QUERY_SO_OVERFLOW_PREDICATE:
   case PIPE_QUERY_SO_OVERFLOW_ANY_PREDICATE:
      panfrost_query_gpu_snapshot(ctx, query, false);
      break;

   case PAN_QUERY_DRAW_CALLS:
      query->start = ctx->draw_calls;
      break;

   /* 管线统计。PS 的计数借遮挡计数通道（pan_oq_begin 接管通道，结果缓冲清零）；
    * 其余九个字段记 GPU 计数缓冲（ctx->gs_stats）的开始快照 */
   case PIPE_QUERY_PIPELINE_STATISTICS: {
      unsigned size = sizeof(uint64_t) * dev->core_id_range;

      /* Default to 0 if nothing at all drawn. */
      uint8_t *zeroes = alloca(size);
      memset(zeroes, 0, size);
      pipe_buffer_write(pipe, query->rsrc, 0, size, zeroes);

      query->msaa = (ctx->pipe_framebuffer.samples > 1);
      ctx->pipeline_stats_query = query;
      pan_oq_begin(&ctx->oq, true);
      ctx->dirty |= PAN_DIRTY_OQ;

      panfrost_query_gpu_snapshot(ctx, query, false);
      break;
   }

   default:
      break;
   }

   return true;
}

static bool
panfrost_end_query(struct pipe_context *pipe, struct pipe_query *q)
{
   struct panfrost_context *ctx = pan_context(pipe);
   struct panfrost_query *query = (struct panfrost_query *)q;

   switch (query->type) {
   case PIPE_QUERY_OCCLUSION_COUNTER:
   case PIPE_QUERY_OCCLUSION_PREDICATE:
   case PIPE_QUERY_OCCLUSION_PREDICATE_CONSERVATIVE:
      ctx->occlusion_query = NULL;
      /* 它是通道的占有者时通道还给仍在活动的管线统计，否则归属不变 */
      pan_oq_end(&ctx->oq, false);
      ctx->dirty |= PAN_DIRTY_OQ;
      break;
   case PIPE_QUERY_TIMESTAMP: {
      struct panfrost_resource *rsrc = pan_resource(query->rsrc);
      panfrost_emit_write_timestamp(ctx, rsrc, 0, "TIMESTAMP end_query");
      break;
   }
   case PIPE_QUERY_TIMESTAMP_DISJOINT:
      /* This is a no op */
      break;
   case PIPE_QUERY_TIME_ELAPSED: {
      struct panfrost_resource *rsrc = pan_resource(query->rsrc);
      panfrost_emit_write_timestamp(ctx, rsrc, sizeof(uint64_t),
                                    "TIME_ELAPSED end_query");
      break;
   }
   case PIPE_QUERY_PRIMITIVES_GENERATED:
      query->end = ctx->prims_generated;
      break;
   case PIPE_QUERY_PRIMITIVES_EMITTED:
      query->end = ctx->tf_prims_generated;
      break;
   /* 流输出统计与溢出谓词：结束快照，同 Begin */
   case PIPE_QUERY_SO_STATISTICS:
   case PIPE_QUERY_SO_OVERFLOW_PREDICATE:
   case PIPE_QUERY_SO_OVERFLOW_ANY_PREDICATE:
      panfrost_query_gpu_snapshot(ctx, query, true);
      break;
   case PAN_QUERY_DRAW_CALLS:
      query->end = ctx->draw_calls;
      break;
   /* 管线统计的结束快照，并把通道还给仍在活动的遮挡查询 */
   case PIPE_QUERY_PIPELINE_STATISTICS:
      ctx->pipeline_stats_query = NULL;
      pan_oq_end(&ctx->oq, true);
      ctx->dirty |= PAN_DIRTY_OQ;

      panfrost_query_gpu_snapshot(ctx, query, true);
      break;
   }

   return true;
}

/* 等 / 查查询结果缓冲的写者，成功时写出开始快照的 CPU 地址（结束快照紧跟其后）。
 *  - wait 为真：提交写者所在的批并等缓冲写完。条件渲染（CHECKPREDICATE）与谓词
 *    要求等，只有这一条路径会提交与阻塞。
 *  - wait 为假：D3D 的 DDI 只轮询、不阻塞（QueryGetData 传 false），且带
 *    DONOTFLUSH 时不许提交。这里不提交、不等：写者还挂在没交的批上
 *    （ctx->writers 里有它），或 GPU 还没写完，都回 false，调用方按"仍在绘制"
 *    答（前端下一轮再来）。不带 DONOTFLUSH 的提交由前端调 pipe->flush 做，
 *    驱动不替它猜。 */
static bool
panfrost_query_read_snapshot(struct panfrost_context *ctx,
                             struct panfrost_query *query, bool wait,
                             const char *reason, const void **snapshot)
{
   struct panfrost_resource *rsrc = pan_resource(query->rsrc);

   if (wait) {
      panfrost_flush_writer(ctx, rsrc, reason);
      if (!panfrost_bo_wait(rsrc->bo, INT64_MAX, false))
         return false;
   } else {
      if (_mesa_hash_table_search(ctx->writers, rsrc))
         return false;
      if (!panfrost_bo_wait(rsrc->bo, 0, false))
         return false;
   }

   *snapshot = (const uint8_t *)rsrc->bo->ptr.cpu + query->gpu_snapshot_offset;
   return true;
}

/* 流输出计数快照里被查询的那条流的四个计数（pan_so_stats.h 换算）。 */
static struct pan_so_stats
panfrost_so_stats_snapshot(const struct panfrost_so_counters *c, unsigned stream)
{
   return (struct pan_so_stats){
      .gpu_written = c->written[stream],
      .gpu_needed = c->generated[stream],
      .gpu_overflow = c->overflow[stream],
      .gpu_any_overflow = c->any_overflow,
   };
}

static bool
panfrost_get_query_result(struct pipe_context *pipe, struct pipe_query *q,
                          bool wait, union pipe_query_result *vresult)
{
   struct panfrost_query *query = (struct panfrost_query *)q;
   struct panfrost_context *ctx = pan_context(pipe);
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   struct panfrost_resource *rsrc = pan_resource(query->rsrc);

   switch (query->type) {
   case PIPE_QUERY_OCCLUSION_COUNTER:
   case PIPE_QUERY_OCCLUSION_PREDICATE:
   case PIPE_QUERY_OCCLUSION_PREDICATE_CONSERVATIVE: {
      const void *snapshot;

      if (!panfrost_query_read_snapshot(ctx, query, wait, "Occlusion query",
                                        &snapshot))
         return false;

      /* Read back the query results */
      uint64_t *result = (uint64_t *)snapshot;

      /* 结果按核分开存（create_query 里 size = 8 × core_id_range），
       * 每个核只写自己那一格。只读 0 号核会把"像素落在别的核上"读成没通过：D3D 的
       * 遮挡谓词和 SetPredication 都要求有采样通过即算通过，故按全部核求和。
       * 计数与谓词共用这段 */
      uint64_t passed = 0;
      for (int i = 0; i < dev->core_id_range; ++i)
         passed += result[i];

      if (query->type == PIPE_QUERY_OCCLUSION_COUNTER) {
         if (dev->arch <= 5 && !query->msaa)
            passed /= 4;

         vresult->u64 = passed;
      } else {
         vresult->b = passed != 0;
      }

      break;
   }

   case PIPE_QUERY_TIMESTAMP: {
      const void *snapshot;

      if (!panfrost_query_read_snapshot(ctx, query, wait, "Timestamp query",
                                        &snapshot))
         return false;
      uint64_t *timestamp = (uint64_t *)snapshot;

      vresult->u64 = pan_gpu_time_to_ns(dev, *timestamp);
      break;
   }

   case PIPE_QUERY_TIMESTAMP_DISJOINT: {
      /* 报的必须是 TIMESTAMP 结果的单位，不是硬件计数器的频率。
       * TIMESTAMP 的结果是纳秒（下面的分支走 pan_gpu_time_to_ns），所以这里是每秒
       * 1e9 个计数。D3D 的用法是 TIMESTAMP / Frequency 得秒数；
       照 props.timestamp_frequency 报
       * 会让应用按硬件频率（开发板量级 10 MHz）去除纳秒值，算出的间隔大 100 倍。
       * 同 llvmpipe（lp_query.c）与 v3d（v3d_query_pipe.c）：时间戳换成
       * 纳秒后频率就报 1e9。Disjoint：没有检测计数器跳变的来源，恒为假 */
      vresult->timestamp_disjoint.frequency = NSEC_PER_SEC;
      vresult->timestamp_disjoint.disjoint = false;
      break;
   }

   case PIPE_QUERY_TIME_ELAPSED: {
      const void *snapshot;

      if (!panfrost_query_read_snapshot(ctx, query, wait, "Time elapsed query",
                                        &snapshot))
         return false;
      uint64_t *timestamp = (uint64_t *)snapshot;

      vresult->u64 = pan_gpu_time_to_ns(dev, timestamp[1] - timestamp[0]);
      break;
   }

   case PIPE_QUERY_PRIMITIVES_GENERATED:
   case PIPE_QUERY_PRIMITIVES_EMITTED:
      panfrost_flush_all_batches(ctx, "Primitive count query");
      vresult->u64 = query->end - query->start;
      break;

   case PAN_QUERY_DRAW_CALLS:
      vresult->u64 = query->end - query->start;
      break;

   /* 管线统计。每个字段的来源与精度：
    *  - IAVertices / IAPrimitives / VSInvocations：输入装配统计内核在 GPU 上按这一笔的
    *    数量累加（直接与间接绘制、DrawAuto 都一样；带图元重启时只数不是切断值的索引，
    *    图元按切断值分段算）。补丁拓扑的 IAPrimitives 按补丁数计；
    *  - GSInvocations / GSPrimitives：poly 的 pre-GS 在 GPU 上累加的（geometry.cl 的
    *    poly_pre_gs），只统计走几何链的绘制；
    *  - CInvocations / CPrimitives：每笔绘制由一个写者累加：经几何链的是 pre-GS，补丁
    *    绘制后面没有几何着色器的是细分前缀和，其余由输入装配统计内核按输入装配的
    *    图元数写（那些图元整份进光栅化器）；
    *  - HSInvocations：补丁总数，输入装配统计内核在补丁绘制时写（外壳每个补丁一次
    *    调用）；
    *  - DSInvocations：细分器在 GPU 上累加的域点数，一次域着色器调用一个域点；
    *  - PSInvocations：遮挡计数通道的采样通过数（下界）；CSInvocations 计算侧没有
    *    对应计数器，不产出（结果保持 0），Mali 也没有片元着色器调用次数的计数器。
    * 除 PS 与 CS 外的九个字段都是同一个计数缓冲开始与结束两份快照之差，换算是
    * pan_tess_stats.h 的纯函数 pan_pipeline_stats_convert，单测按字段核差值。没有
    * GPU 计数的架构（v10 以下）快照不拷，这九个字段为 0。
    * mesa/README.md 的限制一节写了同样的内容 */
   case PIPE_QUERY_PIPELINE_STATISTICS: {
      const void *snapshot;

      if (!panfrost_query_read_snapshot(ctx, query, wait,
                                        "Pipeline statistics query",
                                        &snapshot))
         return false;

      /* PS：结果按核分开存（结果缓冲的开头），按全部核求和（同遮挡计数查询） */
      uint64_t *samples = (uint64_t *)rsrc->bo->ptr.cpu;
      uint64_t ps_invocations = 0;
      for (int i = 0; i < dev->core_id_range; ++i)
         ps_invocations += samples[i];

      if (dev->arch <= 5 && !query->msaa)
         ps_invocations /= 4;

      /* GPU 计数的两份快照在遮挡计数区之后 */
      const struct panfrost_gs_stats *gs_start = (const void *)snapshot;
      const struct panfrost_gs_stats *gs_end = gs_start + 1;
      struct pan_pipeline_stats_result r;

      pan_pipeline_stats_convert(gs_start, gs_end, &r);

      vresult->pipeline_statistics.ia_vertices = r.ia_vertices;
      vresult->pipeline_statistics.ia_primitives = r.ia_primitives;
      vresult->pipeline_statistics.vs_invocations = r.vs_invocations;
      vresult->pipeline_statistics.gs_invocations = r.gs_invocations;
      vresult->pipeline_statistics.gs_primitives = r.gs_primitives;
      vresult->pipeline_statistics.c_invocations = r.c_invocations;
      vresult->pipeline_statistics.c_primitives = r.c_primitives;
      vresult->pipeline_statistics.ps_invocations = ps_invocations;
      vresult->pipeline_statistics.hs_invocations = r.hs_invocations;
      vresult->pipeline_statistics.ds_invocations = r.ds_invocations;
      break;
   }

   /* 流输出统计与溢出谓词：pre-GS 在 GPU 上按流累加的计数（全部流输出都经几何链，
    * 只有这一份来源），Begin / End 的快照在结果缓冲里。create_query 的 index 带流号
    *（d3d10umd 的 11.0 按流统计 / 溢出谓词带流号，与 softpipe、d3d12 同一约定）；越界
    * 夹到流 0：取值在前端核过 0..3，越界只会来自内部误用，夹住保证读不出数组外。换算
     * 在 pan_so_stats.h（纯逻辑，单测逐流核过）。
     * 不带流号的 SO_STATISTICS 取流 0 与规范一致：D3D11.3 功能规范 20.4.9 节写
     * "D3D10_QUERY_SO_STATISTICS is a synonym for D3D11_QUERY_SO_STATISTICS_STREAM0
     * (in D3D10 there was only a single stream, so going forward it is equivalent to
     * _STREAM0)" [参考: ext-src/d3d11-functional-spec/D3D11_3_FunctionalSpec.htm:18319-
     * 18323]；不带流号的溢出谓词按"任一流溢出"（同规范 20.4.10 节），走 ANY 谓词的
     * any_overflow。 */
   case PIPE_QUERY_SO_STATISTICS:
   case PIPE_QUERY_SO_OVERFLOW_PREDICATE:
   case PIPE_QUERY_SO_OVERFLOW_ANY_PREDICATE: {
      const void *snapshot;

      if (!panfrost_query_read_snapshot(ctx, query, wait, "Stream output query",
                                        &snapshot))
         return false;

      const struct panfrost_so_counters *c = snapshot;
      const unsigned s =
         query->type != PIPE_QUERY_SO_OVERFLOW_ANY_PREDICATE &&
               query->index < PIPE_MAX_VERTEX_STREAMS
            ? query->index
            : 0;
      const struct pan_so_stats start = panfrost_so_stats_snapshot(&c[0], s);
      const struct pan_so_stats end = panfrost_so_stats_snapshot(&c[1], s);

      if (query->type == PIPE_QUERY_SO_STATISTICS) {
         const struct pan_so_stats_result r = pan_so_stats_convert(&start, &end);

         vresult->so_statistics.num_primitives_written = r.written;
         vresult->so_statistics.primitives_storage_needed = r.needed;
      } else if (query->type == PIPE_QUERY_SO_OVERFLOW_PREDICATE) {
         /* 按流的溢出谓词：这条流的写出数追不上要写的数，或 pre-GS 记过这条流的
          * 截断（跨流的累计归下面的 ANY 谓词） */
         vresult->b = pan_so_stats_convert(&start, &end).overflow;
      } else {
         vresult->b = pan_so_stats_any_overflow(&start, &end);
      }
      break;
   }

   default:
      /* TODO: more queries */
      break;
   }

   return true;
}

/*
 * Check the render condition for software condition rendering.
 *
 * Note: this may invalidate the batch!
 */
bool
panfrost_render_condition_check(struct panfrost_context *ctx)
{
   if (!ctx->cond_query)
      return true;

   perf_debug(ctx, "Implementing conditional rendering on the CPU");

   union pipe_query_result res = {0};
   bool wait = ctx->cond_mode != PIPE_RENDER_COND_NO_WAIT &&
               ctx->cond_mode != PIPE_RENDER_COND_BY_REGION_NO_WAIT;

   struct pipe_query *pq = (struct pipe_query *)ctx->cond_query;

   /* gallium 的约定是"查询的布尔结果等于 condition 就跳过"
    * （docs/gallium/context.rst），非布尔查询按零 / 非零折成布尔。若直接用
    * `res.u64 != ctx->cond_cond` 拿像素数比 condition（true 即 1），计数不是 1
    * 时判反；D3D 的 SetPredication 也是按布尔比，故先归一 */
   if (panfrost_get_query_result(&ctx->base, pq, wait, &res))
      return !!(res.u64) != ctx->cond_cond;

   return true;
}

static struct pipe_stream_output_target *
panfrost_create_stream_output_target(struct pipe_context *pctx,
                                     struct pipe_resource *prsc,
                                     unsigned buffer_offset,
                                     unsigned buffer_size)
{
   struct panfrost_streamout_target *target;
   uint32_t zero = 0;

   target = rzalloc(pctx, struct panfrost_streamout_target);

   if (!target)
      return NULL;

   /* 带 GS 的流输出偏移由 GPU 推进，见 panfrost_streamout_target */
   target->offset_buf = pipe_buffer_create_with_data(
      pctx, PIPE_BIND_GLOBAL, PIPE_USAGE_DEFAULT, sizeof(zero), &zero);
   if (!target->offset_buf) {
      ralloc_free(target);
      return NULL;
   }

   pipe_reference_init(&target->base.reference, 1);
   pipe_resource_reference(&target->base.buffer, prsc);

   target->base.context = pctx;
   target->base.buffer_offset = buffer_offset;
   target->base.buffer_size = buffer_size;

   return &target->base;
}

static void
panfrost_stream_output_target_destroy(struct pipe_context *pctx,
                                      struct pipe_stream_output_target *target)
{
   struct panfrost_streamout_target *so = pan_so_target(target);

   pipe_resource_reference(&so->offset_buf, NULL);
   pipe_resource_reference(&target->buffer, NULL);
   ralloc_free(target);
}

static void
panfrost_set_stream_output_targets(struct pipe_context *pctx,
                                   unsigned num_targets,
                                   struct pipe_stream_output_target **targets,
                                   const unsigned *offsets,
                                   enum mesa_prim output_prim)
{
   struct panfrost_context *ctx = pan_context(pctx);
   struct panfrost_streamout *so = &ctx->streamout;

   assert(num_targets <= ARRAY_SIZE(so->targets));

   for (unsigned i = 0; i < num_targets; i++) {
      /* gallium 的约定：-1 表示接着写，其余值设置当前偏移（照 asahi 的
       * agx_set_stream_output_targets）。偏移只有一份：几何着色器模拟开着时在 GPU 的
       * 偏移槽里（pre-GS 推进），关着时在 CPU 上（硬件 XFB 程序一路） */
      if (targets[i] && offsets[i] != -1) {
         struct panfrost_streamout_target *st = pan_so_target(targets[i]);

         if (pan_screen(pctx->screen)->gs_enabled)
            pipe_buffer_write(pctx, st->offset_buf, 0, sizeof(uint32_t),
                              &offsets[i]);
         else
            st->offset = offsets[i];
      }

      pipe_so_target_reference(&so->targets[i], targets[i]);
   }

   for (unsigned i = num_targets; i < so->num_targets; i++)
      pipe_so_target_reference(&so->targets[i], NULL);

   so->num_targets = num_targets;
   ctx->dirty |= PAN_DIRTY_SO;
}

static void
panfrost_set_global_binding(struct pipe_context *pctx, unsigned first,
                            unsigned count, struct pipe_resource **resources,
                            uint32_t **handles)
{
   struct panfrost_context *ctx = pan_context(pctx);

   unsigned old_size =
      util_dynarray_num_elements(&ctx->global_buffers, *resources);

   if (old_size < first + count) {
      /* we are screwed no matter what */
      if (!util_dynarray_grow(&ctx->global_buffers, *resources,
                              (first + count) - old_size))
         UNREACHABLE("out of memory");

      for (unsigned i = old_size; i < first + count; i++)
         *util_dynarray_element(&ctx->global_buffers, struct pipe_resource *,
                                i) = NULL;
   }

   for (unsigned i = 0; i < count; ++i) {
      struct pipe_resource **res = util_dynarray_element(
         &ctx->global_buffers, struct pipe_resource *, first + i);
      if (resources && resources[i]) {
         pipe_resource_reference(res, resources[i]);

         /* The handle points to uint32_t, but space is allocated for 64
          * bits. We need to respect the offset passed in. This interface
          * is so bad.
          */
         uint64_t addr = 0;
         struct panfrost_resource *rsrc = pan_resource(resources[i]);

         memcpy(&addr, handles[i], sizeof(addr));
         addr += rsrc->bo->ptr.gpu;
         memcpy(handles[i], &addr, sizeof(addr));
      } else {
         pipe_resource_reference(res, NULL);
      }
   }
}

static void
panfrost_memory_barrier(struct pipe_context *pctx, unsigned flags)
{
   /* TODO: Be smart and only flush the minimum needed, maybe emitting a
    * cache flush job if that would help */
   panfrost_flush_all_batches(pan_context(pctx), "Memory barrier");
}

static void
panfrost_create_fence_fd(struct pipe_context *pctx,
                         struct pipe_fence_handle **pfence, int fd,
                         enum pipe_fd_type type)
{
   *pfence = panfrost_fence_from_fd(pan_context(pctx), fd, type);
}

#ifdef _WIN32
/* 一个快照的等待点。调用方给了取值（timeline_value 非 0）时用取值。没给取值时，信号量
 * 按 sem_next 取点，导入的信号量与本进程建的信号量同一份规则（pan_fence_sem.h 文件头
 * 注）：等最近一次信号，从未发过信号时等第一次信号。普通提交快照等自己的点 */
static uint64_t
panfrost_fence_wait_point(const struct pipe_fence_handle *f,
                          uint64_t timeline_value)
{
   if (timeline_value != 0)
      return timeline_value;
   if (f->sem_next != 0)
      return pan_fence_sem_wait_point(f->sem_next);
   return f->point;
}

/* fence_server_sync 与 fence_server_signal 的失败原因，每个原因一格，整个进程共用 */
enum pan_fence_server_failure {
   PAN_FENCE_SERVER_SYNC_SATURATED = 0,
   PAN_FENCE_SERVER_SYNC_WAIT,
   PAN_FENCE_SERVER_SIGNAL_GPU,
   PAN_FENCE_SERVER_SIGNAL_CPU,
   PAN_FENCE_SERVER_SIGNAL_TIMEOUT,
   PAN_FENCE_SERVER_FAILURE_COUNT,
};

static uint32_t pan_fence_server_failures[PAN_FENCE_SERVER_FAILURE_COUNT];

/* 每个原因第一次返回真，由调用方写全对象与取值；之后只计数，次数到 2 的幂时写一行
 * 累计次数 */
static bool
panfrost_fence_server_log_first(enum pan_fence_server_failure reason)
{
   static const char *const names[PAN_FENCE_SERVER_FAILURE_COUNT] = {
      [PAN_FENCE_SERVER_SYNC_SATURATED] = "fence_server_sync on a saturated fence",
      [PAN_FENCE_SERVER_SYNC_WAIT] = "fence_server_sync GPU wait failed",
      [PAN_FENCE_SERVER_SIGNAL_GPU] = "fence_server_signal GPU signal failed",
      [PAN_FENCE_SERVER_SIGNAL_CPU] = "fence_server_signal CPU push failed",
      [PAN_FENCE_SERVER_SIGNAL_TIMEOUT] =
         "fence_server_signal CPU wait for the context timed out",
   };
   const uint32_t n = p_atomic_inc_return(&pan_fence_server_failures[reason]);

   if (n == 1)
      return true;
   if (util_is_power_of_two_nonzero(n))
      mesa_loge("panfrost: %s, %u times (same reason, only counted)",
                names[reason], n);
   return false;
}

/* 等本上下文栅栏到指定点（定义见下面的 panfrost_wait_context_fence_as） */
static int panfrost_wait_context_fence_point(struct panfrost_context *ctx,
                                             uint64_t point,
                                             uint64_t abs_timeout_ns);

/* 组级失败的前两段（规则见 pan_sync_account.h 文件头注）：本上下文已交出的作业没有
 * 确切的完成标志，或 CPU 等它超时。
 *  0. 先让本上下文排着的跨进程等待失效：fence_server_sync 排进组里的 GPU 等待在对方
 *     进程不再信号时永不满足，组里被它扣住的作业永远不会执行完，销毁组要等的那段作业
 *     也就永远不完成。这一步把等待表（pan_server_wait.h）里还没到点的项由 CPU 推到点，
 *     再交引用、清表（pan_server_wait_invalidate）。排进组里的等待因此满足，这一步之后
 *     本上下文不再留下永不满足的等待。
 *  1. 再销毁组：D3DKMTDestroyContext 里 dxgkrnl 先等这个上下文已交出的作业做完，再
 *     调内核驱动在槽内发 TERMINATE 并等固件应答，之后这个组的作业不再执行
 *     （rk3588gpu-win/docs/kmd/scheduling/contexts/design.md 的"销毁与重建的次序"）。组号清零，
 *     随后的清理（csf_cleanup_context）与建上下文失败收尾据此不再销毁组，也不等一个
 *     不会再前进的点。
 *  2. CPU 把上下文栅栏推到 ctx->point，extra 不为空时再把它推到 extra_point。组已经
 *     停下，按这些点判空闲不会交出仍在执行的作业用的 BO；等它们的调用方随之结束。
 *  3. 记上下文失败并置复位状态（未知复位，已有的有责复位保留）：本批作业被终止，前端
 *     按设备移除上报，OpenCL 的事件报失败。
 * 重建（panfrost_context_reinit）由调用方在收尾之后做：重建走建上下文的 init 批，重建
 * 失败按上下文丢失收尾。
 * 限制：第 0 步只覆盖本上下文记着的等待（fence_server_sync 排的跨进程等待）。作业被
 * 另一类永不满足的等待扣住时——提交前排在组上的等别的上下文栅栏（pan_csf_wddm.c 的
 * csf_submit_gpu_wait，等待集合不在这里的表里）与分页点——没有可推的对象，销毁组是
 * 作废这些等待后返回还是一直等它们，仍未在开发板验证；若是一直等，调用线程在 CPU
 * 等待超时之后仍停在销毁组这一步 [推断]，上板判据见
 * docs/d3d-umd/gallium/panfrost-win/testing.md 的 "组失败收尾时不留下永不满足的等待"。
 */

/* 第 0 步的推点与释放：push 把一项等待由 CPU 推到点，release 放掉上下文的那个引用 */
struct pan_group_fail_waits {
   struct panfrost_context *ctx;
   uint32_t pushed;
   uint32_t failed;
};

static void
panfrost_group_fail_push_wait(void *data, void *ref, uint32_t handle,
                              uint64_t point)
{
   struct pan_group_fail_waits *w = data;
   struct panfrost_device *dev = pan_device(w->ctx->base.screen);
   struct pipe_fence_handle *f = ref;
   int ret;

   if (f == NULL) {
      w->failed++;
      return;
   }

   ret = pan_wddm_fence_signal_from_cpu(dev->kmod.dev, &f->fence, point);
   if (ret != 0) {
      w->failed++;
      return;
   }
   w->pushed++;
}

static void
panfrost_group_fail_release_wait(void *data, void *fence)
{
   struct pan_group_fail_waits *w = data;
   struct pipe_fence_handle *f = fence;

   panfrost_fence_reference(w->ctx->base.screen, &f, NULL);
}

void
panfrost_context_fail_group(struct panfrost_context *ctx, const char *why,
                            const struct pan_wddm_fence *extra,
                            uint64_t extra_point)
{
   static uint32_t stopped;
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   const uint32_t group = ctx->csf.group_handle;
   struct pan_group_fail_waits waits = { .ctx = ctx };
   const uint32_t n_waits = ctx->server_wait.count;
   uint64_t current[PAN_SERVER_WAIT_CAPACITY];
   int ctx_ret = 0, extra_ret = 0;

   /* 0. 先让排着的等待失效：读各项当前值，没到点的由 CPU 推到点（推的点由
    * pan_server_wait_invalidate 逐项给出），再交引用、清表 */
   for (uint32_t i = 0; i < n_waits; i++) {
      const struct pipe_fence_handle *f = ctx->server_wait_refs[i];

      current[i] = f ? pan_wddm_fence_read(&f->fence) : 0;
   }
   if (n_waits != 0)
      pan_server_wait_invalidate(&ctx->server_wait, current,
                                 ctx->server_wait_refs,
                                 panfrost_group_fail_push_wait,
                                 panfrost_group_fail_release_wait, &waits);

   /* 1. 再销毁组 */
   if (group != 0) {
      pan_wddm_kmod_group_destroy(dev->kmod.dev, group);
      ctx->csf.group_handle = 0;
   }

   if (ctx->point != 0 && pan_wddm_fence_read(&ctx->fence) < ctx->point)
      ctx_ret = pan_wddm_fence_signal_from_cpu(dev->kmod.dev, &ctx->fence,
                                               ctx->point);
   if (extra != NULL && extra->handle != 0 &&
       pan_wddm_fence_read(extra) < extra_point)
      extra_ret = pan_wddm_fence_signal_from_cpu(dev->kmod.dev, extra,
                                                 extra_point);

   const uint32_t n = p_atomic_inc_return(&stopped);
   if (n == 1)
      mesa_loge("panfrost: group %u stopped (%s): invalidated %u of %u queued "
                "waits (%u could not be pushed) and destroyed the group, then "
                "pushed context fence 0x%x to %llu from the CPU (ret=%d, value "
                "%llu) and fence 0x%x to %llu (ret=%d, value %llu); the context "
                "is marked failed and rebuilt",
                group, why, waits.pushed, n_waits, waits.failed,
                ctx->fence.handle, (unsigned long long)ctx->point,
                ctx_ret, (unsigned long long)pan_wddm_fence_read(&ctx->fence),
                extra ? extra->handle : 0u, (unsigned long long)extra_point,
                extra_ret,
                extra ? (unsigned long long)pan_wddm_fence_read(extra) : 0ull);
   else if (util_is_power_of_two_nonzero(n))
      mesa_loge("panfrost: group stopped after a signal failure, %u times "
                "(only counted)", n);

   if (ctx->csf.reset_status != PIPE_GUILTY_CONTEXT_RESET &&
       ctx->csf.reset_status != PIPE_UNKNOWN_CONTEXT_RESET) {
      ctx->csf.reset_status = PIPE_UNKNOWN_CONTEXT_RESET;
      ctx->csf.reset_source = "group-stopped";
   }
   panfrost_context_note_failed_submit(ctx, why);
}

/* 导入来的栅栏也要成立：GPU 等排在本上下文上（VidSch 扣住本上下文后面的提交
 * 直到满足，pan_wddm_fence.h 的 wait_from_gpu 约定），不阻塞 CPU——同一个机制给本
 * 进程提交出（普通快照）与共享栅栏（导入的信号量）。排等待之前先交出本上下文未提交
 * 的全部批次，读一次栅栏当前值；读到饱和值或排等待失败时记上下文失败
 * （pan_sync_account.h 的 pan_server_sync_plan）。句柄 0 的快照没有东西可等
 * （点 0 = 从未提交），只写一行原因，不进内核 */
static void
panfrost_fence_server_sync(struct pipe_context *pctx,
                           struct pipe_fence_handle *f, uint64_t value)
{
   struct panfrost_device *dev = pan_device(pctx->screen);
   struct panfrost_context *ctx = pan_context(pctx);
   struct pan_server_sync_account acc;
   uint64_t point, current;
   int ret = 0;

   if (f == NULL || f->fence.handle == 0) {
      mesa_loge("panfrost: fence_server_sync without a fence handle "
                "(fence=%p point=%llu), nothing to wait on", f,
                f ? (unsigned long long)f->point : 0ull);
      return;
   }

   point = panfrost_fence_wait_point(f, value);
   current = pan_wddm_fence_read(&f->fence);
   acc = pan_server_sync_plan(current);
   if (acc.flush_first)
      panfrost_flush_all_batches(ctx, "Semaphore wait");
   if (acc.queue_wait)
      ret = pan_wddm_fence_wait_from_gpu(dev->kmod.dev, ctx->csf.group_handle,
                                         1, &f->fence, &point);
   acc = pan_server_sync_done(acc, ret);
   /* 等待已排进 GPU：执行完之前上下文持住快照，应用一侧放掉它时同步对象不被关掉
    * （pan_fence_life.h 的保留表） */
   if (acc.waited) {
      panfrost_fence_keep_for_context(ctx, f);
      /* 排进 GPU 的等待只挡本上下文后面的提交；CPU 路径的命令（填充的 CPU 写、
       * 读写映射）不经过它，把点记进等待表，映射入口在 CPU 上补等
       * （pan_fence.c 的 panfrost_server_wait_record） */
      panfrost_server_wait_record(ctx, f, point);
   }

   if (!acc.queue_wait &&
       panfrost_fence_server_log_first(PAN_FENCE_SERVER_SYNC_SATURATED))
      mesa_loge("panfrost: fence_server_sync refused: fence hSyncObject=%u "
                "value %llu is the TDR saturation value (device lost), wait "
                "point %llu; the wait is not queued and the context is marked "
                "failed", (unsigned)f->fence.handle,
                (unsigned long long)current, (unsigned long long)point);
   if (acc.queue_wait && !acc.waited &&
       panfrost_fence_server_log_first(PAN_FENCE_SERVER_SYNC_WAIT))
      mesa_loge("panfrost: fence_server_sync GPU wait failed (ret=%d, group "
                "%u, hSyncObject=%u point=%llu value=%llu); the context is "
                "marked failed", ret, ctx->csf.group_handle,
                (unsigned)f->fence.handle, (unsigned long long)point,
                (unsigned long long)current);
   if (acc.note_failed)
      panfrost_context_note_failed_submit(ctx, "fence_server_sync failed");
}

/* GPU 信号一个快照：信号量推进 sem_next（二值语义，pan_fence_sem.h），普通快照
 * 落在调用方给的点上。顺序纪律 = 先提交、后信号（pan_wddm_fence.h 的
 * signal_from_gpu）：信号包直接排进上下文，本上下文里还没交出的批次会排到它
 * 后面，等待方就会在这些批次执行之前放行。rusticl 在信号之前不冲刷，所以这里先
 * 交出全部批次；没有批次时不做任何事。
 * GPU 信号失败时 CPU 先等本上下文已交出的作业做完（有时限），再把栅栏推到点，并记
 * 上下文失败（pan_sync_account.h 的 pan_server_signal_after_gpu）：等这个点的一方不
 * 再挂住，本侧的事件报失败。等待超时说明作业被一个不会到点的等待扣住，按组级失败
 * 处理（panfrost_context_fail_group）；销毁组是否一定返回见该函数头注的限制 */
static void
panfrost_fence_server_signal(struct pipe_context *pctx,
                             struct pipe_fence_handle *f, uint64_t value)
{
   struct panfrost_device *dev = pan_device(pctx->screen);
   struct panfrost_context *ctx = pan_context(pctx);
   struct pan_server_signal_account acc;
   uint64_t point;
   int ret;

   if (f == NULL || f->fence.handle == 0) {
      mesa_loge("panfrost: fence_server_signal without a fence handle "
                "(fence=%p), signal dropped", f);
      return;
   }

   point = (value != 0) ? value : pan_fence_sem_signal_point(f->sem_next);
   if (point == 0) {
      mesa_loge("panfrost: fence_server_signal refused, neither a timeline "
                "value nor a semaphore handle was given (hSyncObject=%u)",
                (unsigned)f->fence.handle);
      return;
   }

   panfrost_flush_all_batches(ctx, "Semaphore signal");

   ret = pan_wddm_fence_signal_from_gpu(dev->kmod.dev, ctx->csf.group_handle,
                                        &f->fence, point);
   /* 信号已排进 GPU：执行完之前上下文持住快照，应用一侧放掉它时同步对象不被关掉
    * （pan_fence_life.h 的保留表） */
   if (ret == 0)
      panfrost_fence_keep_for_context(ctx, f);
   acc = pan_server_signal_after_gpu(ret);
   if (acc.cpu_push) {
      /* 本上下文的点由排在作业之后的 GPU 信号推进，等待会结束；等待失败（设备已丢）
       * 时照样推。等待有时限：作业被一个要由本线程之后的调用才满足的 GPU 等待扣住
       * 时，无限等待会永远阻塞（pan_sync_account.h 的 PAN_SYNC_FALLBACK_WAIT_NS） */
      const uint64_t wait_point = ctx->point;
      int wait_ret = panfrost_wait_context_fence_point(
         ctx, wait_point,
         os_time_get_absolute_timeout(PAN_SYNC_FALLBACK_WAIT_NS));
      int cpu_ret = 0;

      acc = pan_server_signal_after_wait(acc, wait_ret);
      if (acc.stop_group) {
         if (panfrost_fence_server_log_first(PAN_FENCE_SERVER_SIGNAL_TIMEOUT))
            mesa_loge("panfrost: fence_server_signal: context point %llu not "
                      "reached within %llu ms on the CPU (ret=%d, group %u, "
                      "fence value %llu); stopping the group before pushing "
                      "hSyncObject=%u to %llu",
                      (unsigned long long)wait_point,
                      (unsigned long long)(PAN_SYNC_FALLBACK_WAIT_NS / 1000000),
                      wait_ret, ctx->csf.group_handle,
                      (unsigned long long)pan_wddm_fence_read(&ctx->fence),
                      (unsigned)f->fence.handle, (unsigned long long)point);
         /* 组级失败：先停组，再推上下文栅栏与这个栅栏 */
         panfrost_context_fail_group(ctx, "fence_server_signal wait timed out",
                                     &f->fence, point);
      }
      if (pan_wddm_fence_read(&f->fence) < point)
         cpu_ret = pan_wddm_fence_signal_from_cpu(dev->kmod.dev, &f->fence,
                                                  point);

      if (panfrost_fence_server_log_first(PAN_FENCE_SERVER_SIGNAL_GPU))
         mesa_loge("panfrost: fence_server_signal GPU signal failed (ret=%d, "
                   "group %u, hSyncObject=%u point=%llu value=%llu); waited "
                   "for context point %llu on the CPU (ret=%d) and pushed the "
                   "fence from the CPU (ret=%d); the context is marked failed",
                   ret, ctx->csf.group_handle, (unsigned)f->fence.handle,
                   (unsigned long long)point,
                   (unsigned long long)pan_wddm_fence_read(&f->fence),
                   (unsigned long long)wait_point, wait_ret, cpu_ret);
      if (cpu_ret &&
          panfrost_fence_server_log_first(PAN_FENCE_SERVER_SIGNAL_CPU))
         mesa_loge("panfrost: fence_server_signal CPU push failed too (ret=%d, "
                   "hSyncObject=%u point=%llu value=%llu); waiters on this "
                   "point end only when the device is reported lost",
                   cpu_ret, (unsigned)f->fence.handle,
                   (unsigned long long)point,
                   (unsigned long long)pan_wddm_fence_read(&f->fence));
      acc = pan_server_signal_after_cpu(acc, cpu_ret);
   }
   if (acc.note_failed)
      panfrost_context_note_failed_submit(ctx, "fence_server_signal failed");
   /* 组已停下：重建。重建失败时随后交出的快照带 error（panfrost_context_reinit） */
   if (acc.stop_group && ctx->csf.is_init)
      panfrost_context_reinit(ctx);
   if (!acc.advance)
      return;

   if (value == 0 && f->sem_next != 0)
      f->sem_next = pan_fence_sem_next_after_signal(point);
   f->point = point;
   f->signaled = false;
}
#else
static void
panfrost_fence_server_sync(struct pipe_context *pctx,
                           struct pipe_fence_handle *f,
                           uint64_t value)
{
   struct panfrost_device *dev = pan_device(pctx->screen);
   struct panfrost_context *ctx = pan_context(pctx);
   int fd = -1, ret;
   assert(!value);

   ret = drmSyncobjExportSyncFile(panfrost_device_fd(dev), f->syncobj, &fd);
   assert(!ret);

   sync_accumulate("panfrost", &ctx->in_sync_fd, fd);
   close(fd);
}
#endif

static const struct debug_named_value panfrost_prio_options[] = {
   {"low",        PIPE_CONTEXT_LOW_PRIORITY,       "low prio"},
   {"high",       PIPE_CONTEXT_HIGH_PRIORITY,      "high prio"},
   {"rt",         PIPE_CONTEXT_REALTIME_PRIORITY,  "real-time prio"},
   DEBUG_NAMED_VALUE_END
};

struct pipe_context *
panfrost_create_context(struct pipe_screen *screen, void *priv, unsigned flags)
{
   struct panfrost_context *ctx = rzalloc(NULL, struct panfrost_context);

   if (!ctx)
      return NULL;

   unsigned prio =
      debug_get_flags_option("PAN_MESA_PRIO", panfrost_prio_options, 0);

   if (prio) {
      /* 选项的语义是按选项给的那个优先级覆盖掉调用方要的优先级位，其余标志全部
       * 保留。因此先清掉三位优先级再或上选项；上游这里写成不带 ~ 的与，等于把
       * 其余标志清空、同时留下调用方传入的优先级位，选项反而不起作用 */
      flags &= ~(PIPE_CONTEXT_LOW_PRIORITY | PIPE_CONTEXT_HIGH_PRIORITY |
                 PIPE_CONTEXT_REALTIME_PRIORITY);
      flags |= prio;
   }

   ctx->flags = flags;

   struct pipe_context *gallium = (struct pipe_context *)ctx;
   struct panfrost_device *dev = pan_device(screen);

   int ret;

   /* 细分 heap 与每补丁因子的诊断登记表。rzalloc 已清零，显式初始化防换分配器 */
   util_dynarray_init(&ctx->tess.diag, NULL);
   util_dynarray_init(&ctx->tess.factor_diag, NULL);

   /* 细分 heap 的排障开关，只在外壳与域打开时读：bit 0（值 1）在每次 flush 交出
    * 批次之后等 GPU 用完 heap，读各批描述符的溢出位（pan_tess.c 的
    * panfrost_tess_heap_diag_check）。数值写法同 RK_GS_DEBUG */
   if (panfrost_tess_enabled(screen)) {
      const char *rk_tess_debug = os_get_option("RK_TESS_DEBUG");

      if (rk_tess_debug) {
         ctx->tess.debug = (unsigned)strtoul(rk_tess_debug, NULL, 0);
         mesa_logi("panfrost: RK_TESS_DEBUG=%u: %s", ctx->tess.debug,
                   (ctx->tess.debug & PANFROST_TESS_DEBUG_OVERFLOW)
                      ? "tessellation heap overflow is read back after each"
                        " flush"
                      : "no diagnostic enabled");
      }
   }

   /* Create a syncobj in a signaled state. Will be updated to point to the
    * last queued job out_sync every time we submit a new job.
    */
#ifdef _WIN32
   /* 初值 = 无效 fence + 点 0（等 0 恒满足 = SIGNALED；rzalloc 已
    * 清零，显式写防换分配器）。提交成功后写这两个字段 */
   ctx->fence = (struct pan_wddm_fence){0};
   ctx->point = 0;
   /* 屏障 fence 懒建（panfrost_wddm_context_sync） */
   ctx->barrier_fence = (struct pan_wddm_fence){0};
   ctx->barrier_value = 0;
#else
   ret = drmSyncobjCreate(panfrost_device_fd(dev), DRM_SYNCOBJ_CREATE_SIGNALED,
                          &ctx->syncobj);
   if (ret) {
      ralloc_free(ctx);
      return NULL;
   }
#endif

   gallium->screen = screen;

   gallium->destroy = panfrost_destroy;

   gallium->set_framebuffer_state = panfrost_set_framebuffer_state;
   gallium->set_debug_callback = u_default_set_debug_callback;

   gallium->create_fence_fd = panfrost_create_fence_fd;
   gallium->fence_server_sync = panfrost_fence_server_sync;
#ifdef _WIN32
   /* GPU 信号一个快照（信号量一侧）。rusticl 的 cl_khr_semaphore
    * 要 fence_signal 能力与这个回调同时存在才报
    * （src/gallium/frontends/rusticl/core/device.rs 的 are_semaphores_supported） */
   gallium->fence_server_signal = panfrost_fence_server_signal;
#endif

   gallium->flush = panfrost_flush;
   gallium->clear = panfrost_clear;
   gallium->clear_texture = u_default_clear_texture;
   gallium->texture_barrier = panfrost_texture_barrier;
   gallium->set_frontend_noop = panfrost_set_frontend_noop;

   gallium->set_vertex_buffers = panfrost_set_vertex_buffers;
   gallium->set_constant_buffer = panfrost_set_constant_buffer;
   gallium->set_shader_buffers = panfrost_set_shader_buffers;
   gallium->set_shader_images = panfrost_set_shader_images;

   gallium->set_stencil_ref = panfrost_set_stencil_ref;

   gallium->set_sampler_views = panfrost_set_sampler_views;

   gallium->bind_rasterizer_state = panfrost_bind_rasterizer_state;
   gallium->delete_rasterizer_state = panfrost_generic_cso_delete;

   gallium->bind_vertex_elements_state = panfrost_bind_vertex_elements_state;
   gallium->delete_vertex_elements_state = panfrost_generic_cso_delete;

   gallium->delete_sampler_state = panfrost_generic_cso_delete;
   gallium->bind_sampler_states = panfrost_bind_sampler_states;

   gallium->bind_depth_stencil_alpha_state = panfrost_bind_depth_stencil_state;
   gallium->delete_depth_stencil_alpha_state = panfrost_generic_cso_delete;

   gallium->set_sample_mask = panfrost_set_sample_mask;
   gallium->set_min_samples = panfrost_set_min_samples;

   gallium->set_viewport_states = panfrost_set_viewport_states;
   gallium->set_scissor_states = panfrost_set_scissor_states;
   gallium->set_polygon_stipple = panfrost_set_polygon_stipple;
   gallium->set_active_query_state = panfrost_set_active_query_state;
   gallium->render_condition = panfrost_render_condition;

   gallium->create_query = panfrost_create_query;
   gallium->destroy_query = panfrost_destroy_query;
   gallium->begin_query = panfrost_begin_query;
   gallium->end_query = panfrost_end_query;
   gallium->get_query_result = panfrost_get_query_result;

   gallium->create_stream_output_target = panfrost_create_stream_output_target;
   gallium->stream_output_target_destroy =
      panfrost_stream_output_target_destroy;
   gallium->set_stream_output_targets = panfrost_set_stream_output_targets;

   gallium->bind_blend_state = panfrost_bind_blend_state;
   gallium->delete_blend_state = panfrost_generic_cso_delete;

   gallium->set_blend_color = panfrost_set_blend_color;

   gallium->set_global_binding = panfrost_set_global_binding;
   gallium->memory_barrier = panfrost_memory_barrier;

   pan_screen(screen)->vtbl.context_populate_vtbl(gallium);

   panfrost_resource_context_init(gallium);
   panfrost_shader_context_init(gallium);
   /* 紧接着着色器钩子装几何着色器模拟（pan_gs.c）与细分（pan_tess.c）的钩子，次序
    * 不变。pan_shader.c 经 ctx->sw_geom_ops 调几何着色器一侧，不直接依赖这两个文件 */
   panfrost_gs_context_init(gallium); /* GS 默认打开（v10+），RK_GS=0 时不挂 GS 钩子 */

   /* 外壳与域两个阶段的钩子。与 GS 同一个开关（v10 且 RK_GS 不
    * 为 0），关时七个钩子都不挂，前端判空后拒绝建这两个阶段的着色器 */
   panfrost_tess_context_init(gallium);
   panfrost_afbc_context_init(ctx);

   gallium->stream_uploader = u_upload_create_default(gallium);
   gallium->const_uploader = gallium->stream_uploader;

   if (panfrost_pool_init(&ctx->descs, ctx, dev, 0, 4096, "Descriptors", true,
                          false) ||

       panfrost_pool_init(&ctx->shaders, ctx, dev, PAN_BO_EXECUTE, 4096,
                          "Shaders", true, false)) {
      goto failed;
   }

   ctx->blitter = util_blitter_create(gallium);

   ctx->writers = _mesa_hash_table_create(gallium, _mesa_hash_pointer,
                                          _mesa_key_pointer_equal);

   assert(ctx->blitter);

   /* Prepare for render! */

   /* By default mask everything on */
   ctx->sample_mask = ~0;
   ctx->active_queries = true;

   util_dynarray_init(&ctx->global_buffers, ctx);

   /* Sync object/FD used for NATIVE_FENCE_FD. */
   ctx->in_sync_fd = -1;
#ifdef _WIN32
   /* WDDM 没有与 NATIVE_FENCE_FD 对应的对象，Windows 下没有这个字段，不建 */
#else
   ret = drmSyncobjCreate(panfrost_device_fd(dev), 0, &ctx->in_sync_obj);
   assert(!ret);
#endif

   ctx->printf.bo =
      panfrost_bo_create(dev, PAN_PRINTF_BUFFER_SIZE, 0, "Printf Buffer");

   if (ctx->printf.bo == NULL)
      goto failed;

   u_printf_init(&ctx->printf.ctx, ctx->printf.bo, ctx->printf.bo->ptr.cpu);

   ret = pan_screen(screen)->vtbl.context_init(ctx);

   if (ret)
      goto failed;

   return gallium;

failed:
   gallium->destroy(gallium);
   return NULL;
}

#ifdef _WIN32
/* 等上下文 fence 到指定点（abs ns；点 0 = 尚无提交，恒满足）；
 * pan_csf.c 的 init / cleanup 与提交路径共用，返回码见 pan_context.h。
 * 只按读数等，不看 csf.submit_failed：fence_server_signal 要等的是"已经交到 GPU 的
 * 作业"，那时失败标记可能已经置位（等待方仍要放行） */
static int
panfrost_wait_context_fence_point(struct panfrost_context *ctx, uint64_t point,
                                  uint64_t abs_timeout_ns)
{
   struct panfrost_device *dev = pan_device(ctx->base.screen);

   if (point == 0)
      return 0;

   /* CPU 等待返回 0 不等于读数到点。pan_wddm_fence_wait_from_cpu 只复核
    * TDR 饱和值，不复核读数；pan_fence_wait_test 的 pending_cases 里就有"等待返回 0
    * 而读数落后于点"这一组。读回路径（pan_resource_wddm.c 的 panfrost_ptr_map_wait_readback）
    * 拿这里的返回值决定交不交出映射，只看返回码就会在作业写完之前读，读到 CTS 预填
    * 的 0xffffdead / 0xacdcacdc。因此按 pan_fence_wait.h 的判定收尾：到点才算完成，
    * 读数落后就再等一轮，设备丢失 / 提交失败 / 超时按失败返回。 */
   if (ctx->fence.cpu_va == NULL) {
      /* 读不到值就无从复核，只能信 CPU 等待的返回码。上下文栅栏由
       * panfrost_fence_holder_create 建、恒有 CPU 映射，这条只兜建栅栏失败后
       * 残留的空句柄 */
      return pan_wddm_fence_wait_from_cpu(dev->kmod.dev, 1, &ctx->fence,
                                          &point, false, abs_timeout_ns);
   }

   for (;;) {
      int ret = pan_wddm_fence_wait_from_cpu(dev->kmod.dev, 1, &ctx->fence,
                                             &point, false, abs_timeout_ns);
      struct pan_fence_wait_input in = {
         .fence_error = false,
         .point = point,
         .current = pan_wddm_fence_read(&ctx->fence),
         .ret = ret,
      };

      switch (pan_context_fence_wait_action(&in)) {
      case PAN_CONTEXT_FENCE_WAIT_DONE:
         return 0;
      case PAN_CONTEXT_FENCE_WAIT_FAIL:
         return ret == 0 ? -ENODEV : ret;
      case PAN_CONTEXT_FENCE_WAIT_RETRY:
         /* 读数落后于点：信号已经排进去，落地只差一点时间。让出 CPU 再等一轮 */
         if (abs_timeout_ns != OS_TIMEOUT_INFINITE &&
             abs_timeout_ns <= (uint64_t)os_time_get_nano())
            return -ETIMEDOUT;
         os_time_sleep(1000);
         break;
      }
   }
}

/* 等上下文 fence 到当前点。上下文记过提交失败时，当前点可能是上一次
 * 已到点的值，等它会当场返回 0；前端、读回与 cleanup 的等待按设备丢失上报，重建时
 * 等 init 批不看标记（pan_fence_wait.h 的 pan_context_fence_waiter） */
static int
panfrost_wait_context_fence_as(struct panfrost_context *ctx,
                               enum pan_context_fence_waiter waiter,
                               uint64_t abs_timeout_ns)
{
   if (pan_context_fence_wait_fails_early(ctx->csf.submit_failed, waiter))
      return -ENODEV;

   return panfrost_wait_context_fence_point(ctx, ctx->point, abs_timeout_ns);
}

int
panfrost_wait_context_fence(struct panfrost_context *ctx,
                            uint64_t abs_timeout_ns)
{
   return panfrost_wait_context_fence_as(ctx, PAN_CONTEXT_FENCE_WAITER_CALLER,
                                         abs_timeout_ns);
}

int
panfrost_wait_context_submitted(struct panfrost_context *ctx,
                                uint64_t abs_timeout_ns)
{
   return panfrost_wait_context_fence_as(
      ctx, PAN_CONTEXT_FENCE_WAITER_SUBMITTED_WORK, abs_timeout_ns);
}

/* d3d10umd 前端的 _Present(Flip) 调 pfnPresentCb 要填
 * hContext = 渲染所用的运行时上下文（呈现包排在它的队列里、跟在已提交的渲染
 * 之后）。组 id 在 ctx->csf.group_handle（联合体成员，仅 CSF 架构有效），id →
 * 运行时 HANDLE 的映射在 kmod 回调传输里（pan_wddm_kmod_group_runtime_handle）。
 * reinit 失败会把 group_handle 清零（panfrost_context_reinit），那种情况回
 * NULL，前端据此走旧路。 */
void *
panfrost_wddm_context_runtime_hcontext(struct pipe_context *pctx)
{
   struct panfrost_context *ctx = pan_context(pctx);
   struct panfrost_device *dev = pan_device(pctx->screen);

   if (dev->arch < 10 || !ctx->csf.group_handle)
      return NULL;

   return pan_wddm_kmod_group_runtime_handle(dev->kmod.dev,
                                             ctx->csf.group_handle);
}

/* 复位状态的来源（pan_context.h 的声明处写了取值与用法）。两个串都由写入方
 * 给静态字符串，这里只读字段，不改状态 */
const char *
panfrost_wddm_context_reset_source(struct pipe_context *pctx,
                                   const char **last_submit_failure)
{
   struct panfrost_context *ctx = pan_context(pctx);
   struct panfrost_device *dev = pan_device(pctx->screen);

   if (last_submit_failure)
      *last_submit_failure = NULL;
   if (dev->arch < 10)
      return NULL;
   if (last_submit_failure)
      *last_submit_failure = ctx->csf.last_submit_failure;
   return ctx->csf.reset_source;
}

/* 前端同步口（pan_wddm_sync.h 头注）。三种 op 共用"取组 + 读 VM
 * fence"，BARRIER 另用本上下文专用的屏障 fence。不 flush：屏障要越过的是本
 * 上下文"已经排进去"的等待（运行时 / OS 插的），本地还没交的批与之无关；
 * WAIT_IDLE 的调用方（前端 _Present）在调之前已 flush 过。 */
int
panfrost_wddm_context_sync(struct pipe_context *pctx,
                           enum panfrost_wddm_sync_op op, uint64_t timeout_ns,
                           struct panfrost_wddm_sync_info *info)
{
   struct panfrost_context *ctx = pan_context(pctx);
   struct panfrost_device *dev = pan_device(pctx->screen);
   struct panfrost_wddm_sync_info dummy;
   uint64_t t0, abs_timeout_ns;
   int ret = 0;

   if (!info)
      info = &dummy;
   memset(info, 0, sizeof(*info));

   if (dev->arch < 10 || !ctx->csf.group_handle)
      return -ENOSYS;

   info->group = ctx->csf.group_handle;
   info->fence_handle = ctx->fence.handle;
   info->submit_point = ctx->point;
   info->completed = pan_wddm_fence_read(&ctx->fence);
   if (op == PANFROST_WDDM_SYNC_QUERY)
      return 0;

   t0 = os_time_get_nano();
   /* 相对时限换绝对时限，饱和加（pan_fence_wait.h 的 pan_abs_timeout_sat）：
    * 调用方给 OS_TIMEOUT_INFINITE 要等空闲时，直接相加会回绕成 t0 - 1，等待当场
    * 超时 */
   abs_timeout_ns = pan_abs_timeout_sat(t0, timeout_ns);

   if (op == PANFROST_WDDM_SYNC_WAIT_IDLE) {
      ret = panfrost_wait_context_fence(ctx, abs_timeout_ns);
   } else if (op == PANFROST_WDDM_SYNC_BARRIER) {
      if (!ctx->barrier_fence.handle) {
         ret = pan_wddm_fence_create(dev->kmod.dev, 0, &ctx->barrier_fence);
         if (ret) {
            ctx->barrier_fence = (struct pan_wddm_fence){0};
            return ret == -1 ? -ENOMEM : ret;
         }
         ctx->barrier_value = 0;
      }
      info->fence_handle = ctx->barrier_fence.handle;
      info->barrier_value = ++ctx->barrier_value;
      ret = pan_wddm_fence_context_barrier(dev->kmod.dev, ctx->csf.group_handle,
                                           &ctx->barrier_fence,
                                           info->barrier_value, abs_timeout_ns);
   } else {
      return -1;
   }

   info->wait_ns = os_time_get_nano() - t0;
   info->completed = pan_wddm_fence_read(&ctx->fence);
   return ret;
}

/* D11-OPT-TGVA：平铺资源的 NULL 映射落点。每上下文一块 64 KiB 的占位分配，
 * 第一次用到时建；panfrost_destroy 放。占位块的内容不用（Tier 1 的未映射
 * 读写未定义），只要求地址可访问、不产生页错误。 */
static struct panfrost_bo *
panfrost_tile_placeholder(struct panfrost_context *ctx)
{
   if (!ctx->tiled_placeholder) {
      struct panfrost_device *dev = pan_device(ctx->base.screen);

      ctx->tiled_placeholder = panfrost_bo_create(
         dev, 64 * 1024, PAN_BO_INVISIBLE, "tiled placeholder");
   }
   return ctx->tiled_placeholder;
}

int
panfrost_wddm_tile_update_va(struct pipe_context *pctx,
                             struct pipe_resource *tiled_res,
                             struct pipe_resource *pool_res,
                             const struct panfrost_tile_va_op *ops,
                             uint32_t op_count, bool no_overwrite,
                             uint64_t *out_done)
{
   struct panfrost_context *ctx = pan_context(pctx);
   struct panfrost_device *dev = pan_device(pctx->screen);
   struct panfrost_resource *tres = (struct panfrost_resource *)tiled_res;
   struct panfrost_resource *pres = (struct panfrost_resource *)pool_res;
   struct pan_kmod_va_update_op *kops;
   struct pan_kmod_va_update update;
   struct panfrost_bo *placeholder;
   uint64_t done = 0;
   int ret;

   if (out_done)
      *out_done = 0;

   if (dev->arch < 10 || !ctx->csf.group_handle || !ctx->fence.handle)
      return -ENOSYS;
   if (!tres || !tres->gpu_va_only || !tres->gpu_va_bo)
      return -EINVAL;
   if (op_count && !ops)
      return -EINVAL;
   if (op_count == 0) {
      /* 没有页表操作也要按 NO_OVERWRITE 的约定处理：不带 NO_OVERWRITE 时先
       * 提交待执行批次，页表更新（这里是空批）排在它们之后；带 NO_OVERWRITE
       * 时调用方承诺本次覆盖的块没有被待执行批次使用，不提交。 */
      if (!no_overwrite)
         pctx->flush(pctx, NULL, 0);
      if (out_done)
         *out_done = ctx->point;
      return 0;
   }

   placeholder = panfrost_tile_placeholder(ctx);
   if (!placeholder)
      return -ENOMEM;

   kops = calloc(op_count, sizeof(*kops));
   if (!kops)
      return -ENOMEM;

   for (uint32_t i = 0; i < op_count; ++i) {
      kops[i].type = PAN_KMOD_VA_UPDATE_MAP;
      kops[i].va.start = ops[i].va;
      kops[i].va.size = ops[i].size;
      if (ops[i].mapped) {
         if (!pres || !pres->bo) {
            free(kops);
            return -EINVAL;
         }
         kops[i].map.bo = pres->bo->kmod_bo;
      } else {
         kops[i].map.bo = placeholder->kmod_bo;
      }
      kops[i].map.offset = ops[i].alloc_offset;
      kops[i].map.alloc_size = ops[i].alloc_size;
   }

   /* NO_OVERWRITE 时不提交待执行批次：调用方承诺本次覆盖的块没有被它们
    * 使用。其余情况先提交，页表更新排在它们之后。 */
   if (!no_overwrite)
      pctx->flush(pctx, NULL, 0);

   update = (struct pan_kmod_va_update){
      .ops = kops,
      .op_count = op_count,
      .segment =
         {
            .start = tres->gpu_va,
            .size = panfrost_bo_size(tres->gpu_va_bo),
         },
      .copy_source = { 0, 0 },
      .hcontext = ctx->csf.group_handle,
      .fence_handle = ctx->fence.handle,
      .fence_value = ctx->point,
      .fence_cpu_va = ctx->fence.cpu_va,
      .do_not_wait = false,
   };

   ret = pan_kmod_vm_update_va(dev->kmod.vm, &update, &done);
   free(kops);
   if (ret)
      return ret;

   /* 分页上下文把栅栏推到了完成点；下一批的信号值从这里加一，否则下一批
    * 的信号落在已经到达的点上，等它就看不到本批完成。 */
   ctx->point = done;
   if (out_done)
      *out_done = done;
   return 0;
}

/* 平铺资源的块重映射、平铺池的段释放与平铺资源销毁之前，等 GPU 不再用平铺
 * 资源与平铺池：
 *   1. 提交本上下文待执行的批次；
 *   2. 本上下文的提交栅栏到当前点（也覆盖本上下文经分页上下文推进的点）；
 *   3. 设备上各上下文的提交：平铺资源不在批次的 BO 表里，有平铺资源活着时每次
 *      提交都记进设备的 gpu_va_sync（pan_device.h），这里逐个上下文等各自记下的
 *      最后一点。每个上下文的栅栏到点即它此前的提交全部完成（pan_bo_sync.h）；
 *      同一 VM 上各上下文共用的 VM 时间线没有这个性质，读数随先完成的组前进，
 *      不用它；
 *   4. 分页队列上还没完成的页表更新。
 * 返回 0 = 空闲；非 0 = 等待失败。等待不设超时，只在设备丢失或栅栏读数饱和（TDR
 * 之后）时失败，这时 GPU 上已没有在运行的工作：销毁资源与放池段的调用方仍然放掉
 * 存储（d3d10umd 的 Tiled.cpp），拷贝平铺数据的调用方回错。 */
int
panfrost_wddm_tile_wait_idle(struct pipe_context *pctx)
{
   struct panfrost_context *ctx = pan_context(pctx);
   struct panfrost_device *dev = pan_device(pctx->screen);
   struct pan_wddm_fence paging_fence;
   uint64_t paging_point = 0;
   int ret;

   if (dev->arch < 10)
      return 0;

   pctx->flush(pctx, NULL, 0);

   ret = panfrost_wait_context_fence(ctx, OS_TIMEOUT_INFINITE);
   if (ret)
      return ret;

   if (!panfrost_device_wait_gpu_va_idle(dev)) {
      if (panfrost_bo_stats_note(PANFROST_BO_STAT_TILE_IDLE_WAIT_FAILED) == 1)
         mesa_loge("panfrost: tiled resources: waiting for the submissions of "
                   "%u context(s) recorded on the device failed (group %u, "
                   "device_removed=%u); no GPU work remains, the caller "
                   "frees the storage anyway; later occurrences are counted "
                   "in the BO cache stats line (tile_idle_wait_failed)",
                   dev->gpu_va_sync.count, ctx->csf.group_handle,
                   (unsigned)pan_wddm_kmod_dev_is_removed(dev->kmod.dev));
      return -EIO;
   }

   /* 没有待同步的分页点时不用等 */
   if (pan_wddm_kmod_vm_paging_point(dev->kmod.vm, &paging_fence,
                                     &paging_point)) {
      ret = pan_wddm_fence_wait_from_cpu(dev->kmod.dev, 1, &paging_fence,
                                         &paging_point, false,
                                         OS_TIMEOUT_INFINITE);
      if (ret)
         return ret;
   }

   return 0;
}

/* 平铺资源身份分配的预留段长：panfrost_resource_create_gpu_va 按自己排出的
 * 布局定下的 ALIGN_POT(data_size_B, 64 KiB)，即身份分配的大小。 */
uint64_t
panfrost_wddm_tile_reservation_size(struct pipe_resource *tiled_res)
{
   struct panfrost_resource *tres = (struct panfrost_resource *)tiled_res;

   if (!tres || !tres->gpu_va_only || !tres->gpu_va_bo)
      return 0;
   return panfrost_bo_size(tres->gpu_va_bo);
}
#endif

void
panfrost_context_note_failed_submit(struct panfrost_context *ctx,
                                    const char *what)
{
   if (ctx->csf.submit_failed)
      return;

   ctx->csf.submit_failed = true;
   ctx->csf.last_submit_failure = what;
   mesa_loge("panfrost: context marked failed (%s): group %u, context point "
             "%llu; waits on this context report an error instead of success",
             what, ctx->csf.group_handle, (unsigned long long)ctx->point);
}

void
panfrost_context_reinit(struct panfrost_context *ctx)
{
   /* 重建之前记下复位状态：重建正是由一次组故障（或提交失败）引起的，调用方
    * （csf_check_ctx_state_and_reinit、panfrost_context_fail_group 等）刚记下它。
    * csf_init_context 成功时按上游写法把状态写回 PIPE_NO_RESET，重建成功之后要
    * 补记回来（pan_sync_account.h 的 pan_csf_reset_note） */
   const enum pipe_reset_status recorded_status = ctx->csf.reset_status;
   const char *recorded_source = ctx->csf.reset_source;

#ifdef _WIN32
   /* 每次重建写一行（组号、原等待点、fence 当前值）。重建失败后
    * 这段日志是"上下文从哪一刻起不再有可提交的组"的唯一记录 */
   mesa_logi("panfrost_context_reinit: group %u, is_init %d, context point "
             "%llu, fence 0x%x value %llu",
             ctx->csf.group_handle, (int)ctx->csf.is_init,
             (unsigned long long)ctx->point, ctx->fence.handle,
             (unsigned long long)pan_wddm_fence_read(&ctx->fence));
#endif
   pan_screen(ctx->base.screen)->vtbl.context_cleanup(ctx);
#ifdef _WIN32
   /* 重建失败不断言：TDR 后查组状态的 Escape 意外成功（报 TIMEDOUT）也会走到
    * 这里，而重建（组、fence、BO）仍可能失败；记日志，由后续提交与前端检查点
    * 把设备丢失报上去（调用方已先置 reset_status）。
    * 失败后上下文"已丢失"：cleanup 与建上下文的失败路径已放掉 BO 并把指针与
    * 组、tiler heap 句柄清零（pan_csf.c 的 csf_release_context_objects），
    * is_init 保持 false，建批与交批入口见它早退。
    * 故障注入：PAN_WDDM_TEST_FAIL_REINIT=1 时重建第一步就按失败处理，复现
    * 上下文丢失；触发点见 pan_csf_wddm.c 的 csf_test_fail_reinit_fire。 */
   const char *inject = debug_get_option("PAN_WDDM_TEST_FAIL_REINIT", NULL);
   int ret;

   if (inject && inject[0] == '1' && inject[1] == '\0') {
      mesa_loge("panfrost_context_reinit: fail injected "
                "(PAN_WDDM_TEST_FAIL_REINIT=1)");
      ret = -1;
   } else {
      ret = pan_screen(ctx->base.screen)->vtbl.context_init(ctx);
   }

   if (ret)
      mesa_loge("panfrost_context_reinit failed (ret=%d), group %u, context "
                "point %llu; the context is lost",
                ret, ctx->csf.group_handle, (unsigned long long)ctx->point);
#else
   ASSERTED int ret = pan_screen(ctx->base.screen)->vtbl.context_init(ctx);
   assert(!ret);
#endif

   if (ret == 0) {
      /* 重建成功：把重建之前记下的复位状态重新记一遍。优先级由 pan_csf_reset_note
       * 保证（GUILTY 覆盖一切），没记过（PIPE_NO_RESET）时什么也不做。不补记的话
       * 前端 get_device_reset_status 读不到这次复位，被丢掉的工作按成功继续 */
      pan_csf_reset_note(&ctx->csf.reset_status, &ctx->csf.reset_source,
                         recorded_status, recorded_source);
   }
}
