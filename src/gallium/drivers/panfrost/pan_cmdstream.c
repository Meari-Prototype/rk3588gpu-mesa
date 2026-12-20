/*
 * Copyright (C) 2025 Arm Ltd.
 * Copyright (C) 2023 Amazon.com, Inc. or its affiliates.
 * Copyright (C) 2018 Alyssa Rosenzweig
 * Copyright (C) 2020 Collabora Ltd.
 * Copyright © 2017 Intel Corporation
 * SPDX-License-Identifier: MIT
 */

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
#include "pan_precomp.h"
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

/* JOBX() is used to select the job backend helpers to call from generic
 * functions. */
#if PAN_ARCH <= 9
#define JOBX(__suffix) GENX(jm_##__suffix)
#elif PAN_ARCH <= 13
#define JOBX(__suffix) GENX(csf_##__suffix)
#else
#error "Unsupported arch"
#endif

struct panfrost_sampler_state {
   struct pipe_sampler_state base;
   struct mali_sampler_packed hw;
};

/* Misnomer: Sampler view corresponds to textures, not samplers */
struct mali_buffer_packed;
struct panfrost_sampler_view {
   struct pipe_sampler_view base;
   struct panfrost_pool_ref state;
#if PAN_ARCH >= 9
   union {
      struct mali_buffer_packed bifrost_buf_descriptor;
      struct mali_texture_packed bifrost_tex_descriptor;
   };
#else
   union {
      uint64_t texel_buffer_base_ptr;
      struct mali_texture_packed bifrost_tex_descriptor;
   };
#endif
   uint64_t texture_bo;
   uint64_t texture_size;
   uint64_t modifier;

   /* 建描述符时写进 Minimum LOD 的资源采样下限
    *（pan_resource 的 min_lod，资源 mip 空间原值）。描述符里写的换到视图
    * 空间并夹过编码域（pan_min_lod_view_space / pan_min_lod_descriptor），
    * 这个缓存存原值——panfrost_update_sampler_view 靠它与资源的当前值
    * 比，SetResourceMinLOD 改了值就从这里看出来并重建描述符。 */
   float min_lod;

   /* Pool used to allocate the descriptor. If NULL, defaults to the global
    * descriptor pool. Can be set for short lived descriptors, useful for
    * shader images on Valhall.
    */
   struct panfrost_pool *pool;
};

/* Statically assert that PIPE_* enums match the hardware enums.
 * (As long as they match, we don't need to translate them.)
 */
static_assert((int)PIPE_FUNC_NEVER == MALI_FUNC_NEVER, "must match");
static_assert((int)PIPE_FUNC_LESS == MALI_FUNC_LESS, "must match");
static_assert((int)PIPE_FUNC_EQUAL == MALI_FUNC_EQUAL, "must match");
static_assert((int)PIPE_FUNC_LEQUAL == MALI_FUNC_LEQUAL, "must match");
static_assert((int)PIPE_FUNC_GREATER == MALI_FUNC_GREATER, "must match");
static_assert((int)PIPE_FUNC_NOTEQUAL == MALI_FUNC_NOT_EQUAL, "must match");
static_assert((int)PIPE_FUNC_GEQUAL == MALI_FUNC_GEQUAL, "must match");
static_assert((int)PIPE_FUNC_ALWAYS == MALI_FUNC_ALWAYS, "must match");

static unsigned
translate_tex_wrap(enum pipe_tex_wrap w, bool using_nearest)
{
   /* CLAMP is only supported on Midgard, where it is broken for nearest
    * filtering. Use CLAMP_TO_EDGE in that case.
    */

   switch (w) {
   case PIPE_TEX_WRAP_REPEAT:
      return MALI_WRAP_MODE_REPEAT;
   case PIPE_TEX_WRAP_CLAMP_TO_EDGE:
      return MALI_WRAP_MODE_CLAMP_TO_EDGE;
   case PIPE_TEX_WRAP_CLAMP_TO_BORDER:
      return MALI_WRAP_MODE_CLAMP_TO_BORDER;
   case PIPE_TEX_WRAP_MIRROR_REPEAT:
      return MALI_WRAP_MODE_MIRRORED_REPEAT;
   case PIPE_TEX_WRAP_MIRROR_CLAMP_TO_EDGE:
      return MALI_WRAP_MODE_MIRRORED_CLAMP_TO_EDGE;
   case PIPE_TEX_WRAP_MIRROR_CLAMP_TO_BORDER:
      return MALI_WRAP_MODE_MIRRORED_CLAMP_TO_BORDER;

#if PAN_ARCH <= 5
   case PIPE_TEX_WRAP_CLAMP:
      return using_nearest ? MALI_WRAP_MODE_CLAMP_TO_EDGE
                           : MALI_WRAP_MODE_CLAMP;
   case PIPE_TEX_WRAP_MIRROR_CLAMP:
      return using_nearest ? MALI_WRAP_MODE_MIRRORED_CLAMP_TO_EDGE
                           : MALI_WRAP_MODE_MIRRORED_CLAMP;
#endif

   default:
      UNREACHABLE("Invalid wrap");
   }
}

/* The hardware compares in the wrong order order, so we have to flip before
 * encoding. Yes, really. */

static enum mali_func
panfrost_sampler_compare_func(const struct pipe_sampler_state *cso)
{
   return !cso->compare_mode
             ? MALI_FUNC_NEVER
             : pan_flip_compare_func((enum mali_func)cso->compare_func);
}

static enum mali_mipmap_mode
pan_pipe_to_mipmode(enum pipe_tex_mipfilter f)
{
   switch (f) {
   case PIPE_TEX_MIPFILTER_NEAREST:
      return MALI_MIPMAP_MODE_NEAREST;
   case PIPE_TEX_MIPFILTER_LINEAR:
      return MALI_MIPMAP_MODE_TRILINEAR;
#if PAN_ARCH >= 6
   case PIPE_TEX_MIPFILTER_NONE:
      return MALI_MIPMAP_MODE_NONE;
#else
   case PIPE_TEX_MIPFILTER_NONE:
      return MALI_MIPMAP_MODE_NEAREST;
#endif
   default:
      UNREACHABLE("Invalid");
   }
}

#if PAN_ARCH == 7
static void
pan_afbc_reswizzle_border_color(const struct pipe_sampler_state *cso,
                                struct panfrost_sampler_state *so)
{
   if (!pan_afbc_supports_format(PAN_ARCH, cso->border_color_format))
      return;

   /* On v7, pan_texture.c composes the API swizzle with a bijective
    * swizzle derived from the format, to allow more formats than the
    * hardware otherwise supports. When packing border colours, we need to
    * undo this bijection, by swizzling with its inverse.
    */
   unsigned mali_format =
      GENX(pan_format_from_pipe_format)(cso->border_color_format)->hw;
   enum mali_rgb_component_order order = mali_format & BITFIELD_MASK(12);

   unsigned char inverted_swizzle[4];
   pan_invert_swizzle(GENX(pan_decompose_swizzle)(order).post,
                      inverted_swizzle);

   util_format_apply_color_swizzle(&so->base.border_color, &cso->border_color,
                                   inverted_swizzle,
                                   false /* is_integer (irrelevant) */);
}
#endif

static void *
panfrost_create_sampler_state(struct pipe_context *pctx,
                              const struct pipe_sampler_state *cso)
{
   struct panfrost_sampler_state *so = CALLOC_STRUCT(panfrost_sampler_state);
   so->base = *cso;

#if PAN_ARCH == 7
   pan_afbc_reswizzle_border_color(cso, so);
#endif

   bool using_nearest = cso->min_img_filter == PIPE_TEX_MIPFILTER_NEAREST;

   pan_pack(&so->hw, SAMPLER, cfg) {
      cfg.magnify_nearest = cso->mag_img_filter == PIPE_TEX_FILTER_NEAREST;
      cfg.minify_nearest = cso->min_img_filter == PIPE_TEX_FILTER_NEAREST;

      cfg.normalized_coordinates = !cso->unnormalized_coords;
      cfg.lod_bias = cso->lod_bias;
      cfg.minimum_lod = cso->min_lod;
      cfg.maximum_lod = cso->max_lod;

      cfg.wrap_mode_s = translate_tex_wrap(cso->wrap_s, using_nearest);
      cfg.wrap_mode_t = translate_tex_wrap(cso->wrap_t, using_nearest);
      cfg.wrap_mode_r = translate_tex_wrap(cso->wrap_r, using_nearest);

      cfg.mipmap_mode = pan_pipe_to_mipmode(cso->min_mip_filter);
      cfg.compare_function = panfrost_sampler_compare_func(cso);
      cfg.seamless_cube_map = cso->seamless_cube_map;

      cfg.border_color_r = so->base.border_color.ui[0];
      cfg.border_color_g = so->base.border_color.ui[1];
      cfg.border_color_b = so->base.border_color.ui[2];
      cfg.border_color_a = so->base.border_color.ui[3];

#if PAN_ARCH >= 6
      /*
       * Disabling round_to_nearest_even for NEAREST filters ensures proper
       * floor() behavior as required by OpenCL_C spec section 8.2.
       */
      if (cso->mag_img_filter == PIPE_TEX_FILTER_NEAREST &&
          cso->min_img_filter == PIPE_TEX_FILTER_NEAREST)
         cfg.round_to_nearest_even = false;

      if (cso->max_anisotropy > 1) {
         cfg.maximum_anisotropy = cso->max_anisotropy;
         cfg.lod_algorithm = MALI_LOD_ALGORITHM_ANISOTROPIC;
      }
#else
      /* Emulate disabled mipmapping by clamping the LOD as tight as
       * possible (from 0 to epsilon = 1/256) */
      if (cso->min_mip_filter == PIPE_TEX_MIPFILTER_NONE)
         cfg.maximum_lod = cfg.minimum_lod + (1.0 / 256.0);
#endif
   }

   return so;
}

/* Get pointers to the blend shaders bound to each active render target. Used
 * to emit the blend descriptors, as well as the fragment renderer state
 * descriptor.
 */
static void
panfrost_get_blend_shaders(struct panfrost_batch *batch,
                           uint64_t *blend_shaders)
{
   bool used = false;

   for (unsigned c = 0; c < batch->key.nr_cbufs; ++c) {
      if (batch->key.cbufs[c].texture) {
         blend_shaders[c] = panfrost_get_blend(batch, c);
         if (blend_shaders[c])
            used = true;
      }
   }

   if (used)
      perf_debug(batch->ctx, "Blend shader use");
}

#if PAN_ARCH >= 5
static void
panfrost_emit_blend(struct panfrost_batch *batch, void *rts,
                    uint64_t *blend_shaders)
{
   unsigned rt_count = batch->key.nr_cbufs;
   struct panfrost_context *ctx = batch->ctx;
   const struct panfrost_blend_state *so = ctx->blend;
   bool dithered = so->base.dither;

   /* Always have at least one render target for depth-only passes */
   for (unsigned i = 0; i < MAX2(rt_count, 1); ++i) {
      struct mali_blend_packed *packed = rts + (i * pan_size(BLEND));

      /* Disable blending for unbacked render targets */
      if (rt_count == 0 || !batch->key.cbufs[i].texture || !so->info[i].enabled) {
         pan_pack(packed, BLEND, cfg) {
            cfg.enable = false;
#if PAN_ARCH >= 6
            cfg.internal.mode = MALI_BLEND_MODE_OFF;
#endif
         }

         continue;
      }

      struct pan_blend_info info = so->info[i];
      enum pipe_format format = batch->key.cbufs[i].format;
      float cons =
         pan_blend_get_constant(info.constant_mask, ctx->blend_color.color);

      /* Word 0: Flags and constant */
      pan_pack(packed, BLEND, cfg) {
         cfg.srgb = util_format_is_srgb(format);
         cfg.load_destination = info.load_dest;
         cfg.round_to_fb_precision = !dithered;
         cfg.alpha_to_one = ctx->blend->base.alpha_to_one;
#if PAN_ARCH >= 6
         if (info.constant_mask && !blend_shaders[i])
            cfg.blend_constant = pan_pack_blend_constant(format, cons);
#else
         cfg.blend_shader = (blend_shaders[i] != 0);

         if (blend_shaders[i])
            cfg.shader_pc = blend_shaders[i];
         else
            cfg.blend_constant = cons;
#endif
      }

      if (!blend_shaders[i]) {
         /* Word 1: Blend Equation */
         STATIC_ASSERT(pan_size(BLEND_EQUATION) == 4);
         packed->opaque[PAN_ARCH >= 6 ? 1 : 2] =
            util_format_is_float(format) ? so->float_equation[i]
                                         : so->equation[i];
      }

#if PAN_ARCH >= 6
      struct panfrost_compiled_shader *fs = ctx->prog[MESA_SHADER_FRAGMENT];
      struct mali_internal_blend_packed *internal_blend_packed =
         (struct mali_internal_blend_packed *)&packed->opaque[2];

      /* Words 2 and 3: Internal blend */
      if (blend_shaders[i]) {
         /* The blend shader's address needs to be at
          * the same top 32 bit as the fragment shader.
          * TODO: Ensure that's always the case.
          */
         assert(!fs->bin.bo || (blend_shaders[i] & (0xffffffffull << 32)) ==
                                  (fs->bin.gpu & (0xffffffffull << 32)));

         pan_pack(internal_blend_packed, INTERNAL_BLEND, cfg) {
            cfg.mode = MALI_BLEND_MODE_SHADER;
            cfg.shader.pc = (uint32_t)blend_shaders[i];

#if PAN_ARCH <= 7
            unsigned ret_offset = fs->info.bifrost.blend[i].return_offset;
            assert(!(ret_offset & 0x7));

            cfg.shader.return_value = ret_offset ? fs->bin.gpu + ret_offset : 0;
#endif
         }
      } else {
         pan_pack(internal_blend_packed, INTERNAL_BLEND, cfg) {
            cfg.mode = info.opaque ? MALI_BLEND_MODE_OPAQUE
                                   : MALI_BLEND_MODE_FIXED_FUNCTION;

            /* If we want the conversion to work properly,
             * num_comps must be set to 4
             */
            cfg.fixed_function.num_comps = 4;
            cfg.fixed_function.conversion.memory_format =
               GENX(pan_dithered_format_from_pipe_format)(format, dithered);
            cfg.fixed_function.rt = i;

#if PAN_ARCH >= 7
            if (cfg.mode == MALI_BLEND_MODE_FIXED_FUNCTION &&
                (cfg.fixed_function.conversion.memory_format & 0xff) ==
                   MALI_RGB_COMPONENT_ORDER_RGB1) {
               /* fixed function does not like RGB1 as the component order */
               /* force this field to be the default 0 (RGBA) */
               cfg.fixed_function.conversion.memory_format &= ~0xff;
               cfg.fixed_function.conversion.memory_format |=
                  MALI_RGB_COMPONENT_ORDER_RGBA;
            }
#endif
#if PAN_ARCH <= 7
            if (!info.opaque) {
               cfg.fixed_function.alpha_zero_nop = info.alpha_zero_nop;
               cfg.fixed_function.alpha_one_store = info.alpha_one_store;
            }

            if (fs->info.fs.untyped_color_outputs) {
               cfg.fixed_function.conversion.register_format = GENX(
                  pan_fixup_blend_type)(fs->info.bifrost.blend[i].type, format);
            } else {
               cfg.fixed_function.conversion.register_format =
                  pan_blend_type_from_nir(fs->info.bifrost.blend[i].type);
            }
#endif
         }
      }
#endif
   }
}
#endif

static uint64_t
panfrost_emit_compute_shader_meta(struct panfrost_batch *batch,
                                  mesa_shader_stage stage)
{
   struct panfrost_compiled_shader *ss = batch->ctx->prog[stage];

   panfrost_batch_add_bo(batch, ss->bin.bo, MESA_SHADER_VERTEX);
   panfrost_batch_add_bo(batch, ss->state.bo, MESA_SHADER_VERTEX);

   return ss->state.gpu;
}

static float
panfrost_z_depth_offset(struct panfrost_context *ctx, float offset_units)
{
   if (ctx->pipe_framebuffer.zsbuf.texture) {
      if (util_format_is_float(ctx->pipe_framebuffer.zsbuf.format)) {
         /* no scaling necessary, hw will do this at run time */
         return offset_units;
      }
   }
   /* if fixed point, apply the minimum resolvable difference scaling here */
   return 2.0f * offset_units;
}

#if PAN_ARCH <= 7
/* Construct a partial RSD corresponding to no executed fragment shader, and
 * merge with the existing partial RSD. */

static void
pan_merge_empty_fs(struct mali_renderer_state_packed *rsd)
{
   struct mali_renderer_state_packed empty_rsd;

   pan_pack(&empty_rsd, RENDERER_STATE, cfg) {
#if PAN_ARCH >= 6
      cfg.properties.shader_modifies_coverage = true;
      cfg.properties.allow_forward_pixel_to_kill = true;
      cfg.properties.allow_forward_pixel_to_be_killed = true;
      cfg.properties.zs_update_operation = MALI_PIXEL_KILL_FORCE_EARLY;

      /* Alpha isn't written so these are vacuous */
      cfg.multisample_misc.overdraw_alpha0 = true;
      cfg.multisample_misc.overdraw_alpha1 = true;
#else
      cfg.shader.shader = 0x1;
      cfg.properties.work_register_count = 1;
      cfg.properties.depth_source = MALI_DEPTH_SOURCE_FIXED_FUNCTION;
      cfg.properties.force_early_z = true;
#endif
   }

   pan_merge(rsd, &empty_rsd, RENDERER_STATE);
}

static void
panfrost_prepare_fs_state(struct panfrost_context *ctx, uint64_t *blend_shaders,
                          struct mali_renderer_state_packed *rsd)
{
   struct pipe_rasterizer_state *rast = &ctx->rasterizer->base;
   const struct panfrost_zsa_state *zsa = ctx->depth_stencil;
   struct panfrost_compiled_shader *fs = ctx->prog[MESA_SHADER_FRAGMENT];
   struct panfrost_blend_state *so = ctx->blend;
   bool alpha_to_coverage = ctx->blend->base.alpha_to_coverage;
   bool msaa = rast->multisample;

   unsigned rt_count = ctx->pipe_framebuffer.nr_cbufs;

   bool has_blend_shader = false;

   for (unsigned c = 0; c < rt_count; ++c)
      has_blend_shader |= (blend_shaders[c] != 0);

   bool has_oq = panfrost_occlusion_query_active(ctx);

   pan_pack(rsd, RENDERER_STATE, cfg) {
      if (panfrost_fs_required(fs, so, &ctx->pipe_framebuffer, zsa)) {
#if PAN_ARCH >= 6
         struct pan_earlyzs_state earlyzs = pan_earlyzs_get(
            fs->earlyzs, ctx->depth_stencil->writes_zs || has_oq,
            ctx->blend->base.alpha_to_coverage,
            ctx->depth_stencil->zs_always_passes,
            PAN_EARLYZS_ZS_TILEBUF_NOT_READ);

         cfg.properties.pixel_kill_operation = earlyzs.kill;
         cfg.properties.zs_update_operation = earlyzs.update;

         cfg.properties.allow_forward_pixel_to_kill =
            pan_allow_forward_pixel_to_kill(ctx, fs);
#else
         cfg.properties.force_early_z =
            fs->info.fs.can_early_z && !alpha_to_coverage &&
            ((enum mali_func)zsa->base.alpha_func == MALI_FUNC_ALWAYS);

         /* TODO: Reduce this limit? */
         if (has_blend_shader)
            cfg.properties.work_register_count =
               MAX2(fs->info.work_reg_count, 8);
         else
            cfg.properties.work_register_count = fs->info.work_reg_count;

         /* Hardware quirks around early-zs forcing without a
          * depth buffer. Note this breaks occlusion queries. */
         bool force_ez_with_discard = !zsa->enabled && !has_oq;

         cfg.properties.shader_reads_tilebuffer =
            force_ez_with_discard && fs->info.fs.can_discard;
         cfg.properties.shader_contains_discard =
            !force_ez_with_discard && fs->info.fs.can_discard;
#endif
      }

#if PAN_ARCH == 4
      if (rt_count > 0) {
         cfg.multisample_misc.load_destination = so->info[0].load_dest;
         cfg.multisample_misc.blend_shader = (blend_shaders[0] != 0);
         cfg.stencil_mask_misc.write_enable = so->info[0].enabled;
         cfg.stencil_mask_misc.srgb =
            util_format_is_srgb(ctx->pipe_framebuffer.cbufs[0].format);
         cfg.stencil_mask_misc.dither_disable = !so->base.dither;
         cfg.stencil_mask_misc.alpha_to_one = so->base.alpha_to_one;

         if (blend_shaders[0]) {
            cfg.blend_shader = blend_shaders[0];
         } else {
            cfg.blend_constant = pan_blend_get_constant(
               so->info[0].constant_mask, ctx->blend_color.color);
         }
      } else {
         /* If there is no colour buffer, leaving fields default is
          * fine, except for blending which is nonnullable */
         cfg.blend_equation.color_mask = 0xf;
         cfg.blend_equation.rgb.a = MALI_BLEND_OPERAND_A_SRC;
         cfg.blend_equation.rgb.b = MALI_BLEND_OPERAND_B_SRC;
         cfg.blend_equation.rgb.c = MALI_BLEND_OPERAND_C_ZERO;
         cfg.blend_equation.alpha.a = MALI_BLEND_OPERAND_A_SRC;
         cfg.blend_equation.alpha.b = MALI_BLEND_OPERAND_B_SRC;
         cfg.blend_equation.alpha.c = MALI_BLEND_OPERAND_C_ZERO;
      }
#elif PAN_ARCH == 5
      /* Workaround */
      cfg.legacy_blend_shader = pan_last_nonnull(blend_shaders, rt_count);
#endif

      cfg.multisample_misc.sample_mask = msaa ? ctx->sample_mask : 0xFFFF;

      cfg.multisample_misc.evaluate_per_sample = msaa && (ctx->min_samples > 1);

#if PAN_ARCH >= 6
      /* MSAA blend shaders need to pass their sample ID to
       * LD_TILE/ST_TILE, so we must preload it. Additionally, we
       * need per-sample shading for the blend shader, accomplished
       * by forcing per-sample shading for the whole program. */

      if (msaa && has_blend_shader) {
         cfg.multisample_misc.evaluate_per_sample = true;
         cfg.preload.fragment.sample_mask_id = true;
      }

      /* Bifrost does not have native point sprites. Point sprites are
       * lowered in the driver to gl_PointCoord reads. This field
       * actually controls the orientation of gl_PointCoord. Both
       * orientations are controlled with sprite_coord_mode in
       * Gallium.
       */
      cfg.properties.point_sprite_coord_origin_max_y =
         (rast->sprite_coord_mode == PIPE_SPRITE_COORD_LOWER_LEFT);

      cfg.multisample_misc.overdraw_alpha0 = panfrost_overdraw_alpha(ctx, 0);
      cfg.multisample_misc.overdraw_alpha1 = panfrost_overdraw_alpha(ctx, 1);
#endif

      cfg.stencil_mask_misc.alpha_to_coverage = alpha_to_coverage;
      cfg.depth_units = panfrost_z_depth_offset(ctx, rast->offset_units);
      cfg.depth_factor = rast->offset_scale;
      cfg.depth_bias_clamp = rast->offset_clamp;

      bool back_enab = zsa->base.stencil[1].enabled;
      cfg.stencil_front.reference_value = ctx->stencil_ref.ref_value[0];
      cfg.stencil_back.reference_value =
         ctx->stencil_ref.ref_value[back_enab ? 1 : 0];

#if PAN_ARCH <= 5
      /* v6+ fits register preload here, no alpha testing */
      cfg.alpha_reference = zsa->base.alpha_ref_value;
#endif
   }
}

static void
panfrost_emit_frag_shader(struct panfrost_context *ctx,
                          struct mali_renderer_state_packed *fragmeta,
                          uint64_t *blend_shaders)
{
   const struct panfrost_zsa_state *zsa = ctx->depth_stencil;
   const struct panfrost_rasterizer *rast = ctx->rasterizer;
   struct panfrost_compiled_shader *fs = ctx->prog[MESA_SHADER_FRAGMENT];

   /* We need to merge several several partial renderer state descriptors,
    * so stage to temporary storage rather than reading back write-combine
    * memory, which will trash performance. */
   struct mali_renderer_state_packed rsd;
   panfrost_prepare_fs_state(ctx, blend_shaders, &rsd);

#if PAN_ARCH == 4
   if (ctx->pipe_framebuffer.nr_cbufs > 0 && !blend_shaders[0]) {
      /* Word 14: SFBD Blend Equation */
      STATIC_ASSERT(pan_size(BLEND_EQUATION) == 4);
      rsd.opaque[14] = ctx->blend->equation[0];
   }
#endif

   /* Merge with CSO state and upload */
   if (panfrost_fs_required(fs, ctx->blend, &ctx->pipe_framebuffer, zsa)) {
      struct mali_renderer_state_packed *partial_rsd =
         (struct mali_renderer_state_packed *)&fs->partial_rsd;
      STATIC_ASSERT(sizeof(fs->partial_rsd) == sizeof(*partial_rsd));
      pan_merge(&rsd, partial_rsd, RENDERER_STATE);
   } else {
      pan_merge_empty_fs(&rsd);
   }

   /* Word 8, 9 Misc state */
   rsd.opaque[8] |= zsa->rsd_depth.opaque[0] | rast->multisample.opaque[0];

   rsd.opaque[9] |= zsa->rsd_stencil.opaque[0] | rast->stencil_misc.opaque[0];

   /* late patching of the merged RSD in case of line-smoothing */
   if (u_reduced_prim(ctx->active_prim) == MESA_PRIM_LINES &&
       rast->base.line_smooth) {
      rsd.opaque[8] |= (1u << 16); // multisample_enable = 1
   }

   /* Word 10, 11 Stencil Front and Back */
   rsd.opaque[10] |= zsa->stencil_front.opaque[0];
   rsd.opaque[11] |= zsa->stencil_back.opaque[0];

   memcpy(fragmeta, &rsd, sizeof(rsd));
}

static uint64_t
panfrost_emit_frag_shader_meta(struct panfrost_batch *batch)
{
   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_compiled_shader *ss = ctx->prog[MESA_SHADER_FRAGMENT];

   panfrost_batch_add_bo(batch, ss->bin.bo, MESA_SHADER_FRAGMENT);
   panfrost_batch_add_bo(batch, ss->state.bo, MESA_SHADER_FRAGMENT);

   struct pan_ptr xfer;

#if PAN_ARCH == 4
   xfer = pan_pool_alloc_desc(&batch->pool.base, RENDERER_STATE);
#else
   unsigned rt_count = MAX2(ctx->pipe_framebuffer.nr_cbufs, 1);

   xfer =
      pan_pool_alloc_desc_aggregate(&batch->pool.base, PAN_DESC(RENDERER_STATE),
                                    PAN_DESC_ARRAY(rt_count, BLEND));
#endif

   if (!xfer.cpu)
      return 0;

   uint64_t blend_shaders[PIPE_MAX_COLOR_BUFS] = {0};
   panfrost_get_blend_shaders(batch, blend_shaders);

   panfrost_emit_frag_shader(ctx, (struct mali_renderer_state_packed *)xfer.cpu,
                             blend_shaders);

#if PAN_ARCH >= 5
   panfrost_emit_blend(batch, xfer.cpu + pan_size(RENDERER_STATE),
                       blend_shaders);
#endif

   return xfer.gpu;
}
#endif

/* 一个槽的绘制范围与深度范围：视口矩形与该槽的裁剪框求交，截到批的帧缓冲。
 * 范围的上界不含，与 pan_fb_clip_range 相同；所有槽都空时是 {1, 1, 1, 1}。
 *
 * 硬件裁剪框的并集与片元阶段逐视口裁剪的数组都取这一个函数，两处的框逐值相同。
 * 每个槽的视口与裁剪框取各自那一套的同号槽（pan_viewport_slot_state）：没设过的槽是
 * D3D 的缺省值，视口各项为 0、裁剪框为空，框为空；一套都没设过时取 0 号槽。 */
static void
panfrost_viewport_slot(struct panfrost_batch *batch, unsigned slot,
                       struct pan_fb_range *box,
                       struct pan_viewport_depth *depth)
{
   struct panfrost_context *ctx = batch->ctx;
   const struct pipe_rasterizer_state *rast = &ctx->rasterizer->base;
   const struct pipe_viewport_state *vp = pan_viewport_state(
      ctx, pan_viewport_slot_state(slot, ctx->viewport_count));
   const struct pipe_scissor_state *ss =
      pan_scissor_state(ctx, pan_viewport_slot_state(slot, ctx->scissor_count));

   /* Derive min/max from translate/scale. Note since |x| >= 0 by
    * definition, we have that -|x| <= |x| hence translate - |scale| <=
    * translate + |scale|, so the ordering is correct here. */
   float vp_minx = vp->translate[0] - fabsf(vp->scale[0]);
   float vp_maxx = vp->translate[0] + fabsf(vp->scale[0]);
   float vp_miny = vp->translate[1] - fabsf(vp->scale[1]);
   float vp_maxy = vp->translate[1] + fabsf(vp->scale[1]);

   float minz, maxz;
   util_viewport_zmin_zmax(vp, rast->clip_halfz, &minz, &maxz);

   struct pan_fb_range scissor = {0};
   const struct pan_fb_range *scissor_ptr = NULL;

   if (ss && rast->scissor) {
      scissor = (struct pan_fb_range){.minx = ss->minx,
                                      .miny = ss->miny,
                                      .maxx = ss->maxx,
                                      .maxy = ss->maxy};
      scissor_ptr = &scissor;
   }

   *box = pan_fb_clip_range(batch->fb_size, vp_minx, vp_miny, vp_maxx, vp_maxy,
                            scissor_ptr);
   *depth = (struct pan_viewport_depth){.min = minz, .max = maxz};
}

/* 硬件裁剪框与深度夹取的并集。所有活动视口各算"视口矩形 ∩ 该视口的裁剪框"并截到
 * 批的帧缓冲，再取所有视口的并；深度范围同样取并。只有一个视口时，并集就是那一个
 * 视口的取值，写出的寄存器保持不变。并集是外包络，各视口自己的框由片元着色器按
 * 视口号再判一次（见 pan_viewport_array.h 与
 * panfrost_upload_fs_viewport_scissor_array）。
 */
static void
panfrost_viewport_hw_union(struct panfrost_batch *batch,
                           struct pan_fb_range *box,
                           struct pan_viewport_depth *depth)
{
   struct panfrost_context *ctx = batch->ctx;
   const unsigned slot_count =
      pan_viewport_array_slot_count(ctx->viewport_count, ctx->scissor_count);
   struct pan_viewport_box_union boxes = pan_viewport_box_union_begin();
   struct pan_viewport_depth_union depths = pan_viewport_depth_union_begin();

   for (unsigned slot = 0; slot < slot_count; slot++) {
      struct pan_fb_range slot_box;
      struct pan_viewport_depth slot_depth;

      panfrost_viewport_slot(batch, slot, &slot_box, &slot_depth);

      pan_viewport_box_union_add(&boxes, slot_box);

      /* 没有像素的槽不参与深度并集：清过的槽（前端按 ClearViewports 清零）视口宽高
       * 为 0，框为空；它的深度范围也全是 0，参与进来会把并集的下界压到 0。整块落在
       * 帧缓冲外的视口同样没有像素，深度范围不影响画面。 */
      if (!pan_fb_range_empty(slot_box))
         pan_viewport_depth_union_add(&depths, slot_depth.min, slot_depth.max);
   }

   *box = pan_viewport_box_union_result(&boxes);
   *depth = pan_viewport_depth_union_result(&depths);
}

#if PAN_ARCH >= 12
static uint64_t
panfrost_emit_viewport(struct panfrost_batch *batch)
{
   struct pan_fb_range box;
   struct pan_viewport_depth depth;

   panfrost_viewport_hw_union(batch, &box, &depth);

   unsigned minx = box.minx, miny = box.miny;
   unsigned maxx = box.maxx, maxy = box.maxy;

   panfrost_batch_union_scissor(batch, minx, miny, maxx, maxy);
   /* 绘制范围为空时整次绘制按剪刀剪掉全部处理（带流输出的绘制另按
    * pan_tess_cull.h 处置，流输出必须写）。没有附件的帧缓冲不另作判断：前端交来
    * 非零宽高，按视口与剪刀仍然光栅化（pan_fb_size.h） */
   batch->scissor_culls_everything = pan_fb_range_empty(box);

   pan_cast_and_pack(&batch->fifthgen_viewport, VIEWPORT, cfg) {
      /* Clamp viewport to valid range */
      cfg.min_x = CLAMP(minx, 0, UINT16_MAX);
      cfg.min_y = CLAMP(miny, 0, UINT16_MAX);
      cfg.max_x = CLAMP(maxx, 0, UINT16_MAX);
      cfg.max_y = CLAMP(maxy, 0, UINT16_MAX);

      cfg.min_depth = CLAMP(depth.min, 0.0f, 1.0f);
      cfg.max_depth = CLAMP(depth.max, 0.0f, 1.0f);
   }

   /* 硬件剪刀框的上界是包含的；空范围不打成反向框，见 pan_fb_scissor_box */
   const struct pan_fb_range scissor_box = pan_fb_scissor_box(box);

   pan_cast_and_pack(&batch->scissor, SCISSOR, cfg) {
      cfg.scissor_minimum_x = scissor_box.minx;
      cfg.scissor_minimum_y = scissor_box.miny;
      cfg.scissor_maximum_x = scissor_box.maxx;
      cfg.scissor_maximum_y = scissor_box.maxy;
   }

   return 0;
}
#else
static uint64_t
panfrost_emit_viewport(struct panfrost_batch *batch)
{
   struct pan_fb_range box;
   struct pan_viewport_depth depth;

   panfrost_viewport_hw_union(batch, &box, &depth);

   unsigned minx = box.minx, miny = box.miny;
   unsigned maxx = box.maxx, maxy = box.maxy;

   /* Hardware requires a clamped depth ranges, but util_viewport_zmin_zmax
    * may return bounds outside [0,1] when the translate/scale fields are set
    * directly instead of through _mesa_set_depth_range. This occurs in
    * u_blitter. */
   float minz = SATURATE(depth.min);
   float maxz = SATURATE(depth.max);

   panfrost_batch_union_scissor(batch, minx, miny, maxx, maxy);
   /* 绘制范围为空时整次绘制按剪刀剪掉全部处理（带流输出的绘制另按
    * pan_tess_cull.h 处置，流输出必须写）。没有附件的帧缓冲不另作判断：前端交来
    * 非零宽高，按视口与剪刀仍然光栅化（pan_fb_size.h） */
   batch->scissor_culls_everything = pan_fb_range_empty(box);

   /* 硬件剪刀框的上界是包含的；空范围不打成反向框，见 pan_fb_scissor_box */
   const struct pan_fb_range scissor_box = pan_fb_scissor_box(box);

   batch->minimum_z = minz;
   batch->maximum_z = maxz;

#if PAN_ARCH <= 7
   struct pan_ptr T = pan_pool_alloc_desc(&batch->pool.base, VIEWPORT);

   if (!T.cpu)
      return 0;

   pan_cast_and_pack(T.cpu, VIEWPORT, cfg) {
      cfg.scissor_minimum_x = scissor_box.minx;
      cfg.scissor_minimum_y = scissor_box.miny;
      cfg.scissor_maximum_x = scissor_box.maxx;
      cfg.scissor_maximum_y = scissor_box.maxy;

      cfg.minimum_z = batch->minimum_z;
      cfg.maximum_z = batch->maximum_z;
   }

   return T.gpu;
#else
   pan_cast_and_pack(&batch->scissor, SCISSOR, cfg) {
      cfg.scissor_minimum_x = scissor_box.minx;
      cfg.scissor_minimum_y = scissor_box.miny;
      cfg.scissor_maximum_x = scissor_box.maxx;
      cfg.scissor_maximum_y = scissor_box.maxy;
   }

   return 0;
#endif
}
#endif

#if PAN_ARCH >= 9
/**
 * Emit a Valhall depth/stencil descriptor at draw-time. The bulk of the
 * descriptor corresponds to a pipe_depth_stencil_alpha CSO and is packed at
 * CSO create time. However, the stencil reference values and shader
 * interactions are dynamic state. Pack only the dynamic state here and OR
 * together.
 */
static uint64_t
panfrost_emit_depth_stencil(struct panfrost_batch *batch)
{
   struct panfrost_context *ctx = batch->ctx;
   const struct panfrost_zsa_state *zsa = ctx->depth_stencil;
   struct panfrost_rasterizer *rast = ctx->rasterizer;
   struct panfrost_compiled_shader *fs = ctx->prog[MESA_SHADER_FRAGMENT];
   bool back_enab = zsa->base.stencil[1].enabled;

   struct pan_ptr T = pan_pool_alloc_desc(&batch->pool.base, DEPTH_STENCIL);

   if (!T.cpu)
      return 0;

   struct mali_depth_stencil_packed dynamic;
   pan_pack(&dynamic, DEPTH_STENCIL, cfg) {
      cfg.front_reference_value = ctx->stencil_ref.ref_value[0];
      cfg.back_reference_value = ctx->stencil_ref.ref_value[back_enab ? 1 : 0];

      cfg.stencil_from_shader = fs->info.fs.writes_stencil;
      cfg.depth_source = pan_depth_source(&fs->info);

      /* 按这次光栅化的图元给出（pan_depth_bias.h）：只有三角形加，线与点图元不加
       *（多边形模式几何着色器展开的线与点已在着色器里加过）。图元类别变了时
       * panfrost_update_active_prim 置 PAN_DIRTY_ZS，使本描述符重发。 */
      cfg.depth_bias_enable =
         pan_depth_bias_enable(&rast->base, u_reduced_prim(ctx->active_prim));
      cfg.depth_units = panfrost_z_depth_offset(ctx, rast->base.offset_units);
      cfg.depth_factor = rast->base.offset_scale;
      cfg.depth_bias_clamp = rast->base.offset_clamp;

      assert(rast->base.depth_clip_near == rast->base.depth_clip_far);
      cfg.depth_cull_enable = rast->base.depth_clip_near;
      cfg.depth_clamp_mode = rast->base.depth_clamp
                                ? MALI_DEPTH_CLAMP_MODE_BOUNDS
                                : MALI_DEPTH_CLAMP_MODE_0_1;
   }

   pan_merge(&dynamic, &zsa->desc, DEPTH_STENCIL);
   memcpy(T.cpu, &dynamic, pan_size(DEPTH_STENCIL));

   return T.gpu;
}

/**
 * Emit Valhall blend descriptor at draw-time. The descriptor itself is shared
 * with Bifrost, but the container data structure is simplified.
 */
static uint64_t
panfrost_emit_blend_valhall(struct panfrost_batch *batch)
{
   unsigned rt_count = MAX2(batch->key.nr_cbufs, 1);

   struct pan_ptr T =
      pan_pool_alloc_desc_array(&batch->pool.base, rt_count, BLEND);

   if (!T.cpu)
      return 0;

   uint64_t blend_shaders[PIPE_MAX_COLOR_BUFS] = {0};
   panfrost_get_blend_shaders(batch, blend_shaders);

   panfrost_emit_blend(batch, T.cpu, blend_shaders);

   /* Precalculate for the per-draw path */
   bool has_blend_shader = false;

   for (unsigned i = 0; i < rt_count; ++i)
      has_blend_shader |= !!blend_shaders[i];

   batch->ctx->valhall_has_blend_shader = has_blend_shader;

   return T.gpu;
}

/**
 * Emit Valhall buffer descriptors for bound vertex buffers at draw-time.
 */
static uint64_t
panfrost_emit_vertex_buffers(struct panfrost_batch *batch)
{
   struct panfrost_context *ctx = batch->ctx;
   unsigned buffer_count = util_last_bit(ctx->vb_mask);
   struct pan_ptr T =
      pan_pool_alloc_desc_array(&batch->pool.base, buffer_count, BUFFER);

   if (!T.cpu)
      return 0;

   struct mali_buffer_packed *buffers = T.cpu;

   memset(buffers, 0, sizeof(*buffers) * buffer_count);

   u_foreach_bit(i, ctx->vb_mask) {
      struct pipe_vertex_buffer vb = ctx->vertex_buffers[i];
      struct pipe_resource *prsrc = vb.buffer.resource;
      struct panfrost_resource *rsrc = pan_resource(prsrc);
      assert(!vb.is_user_buffer);

      panfrost_batch_read_rsrc(batch, rsrc, MESA_SHADER_VERTEX);

      pan_pack(buffers + i, BUFFER, cfg) {
         cfg.address = rsrc->plane.base + vb.buffer_offset;

         /* 绑定偏移可以比资源本身还大（D3D11 的 IASetVertexBuffers 只在下一次
          * 绘制时按缓冲大小判越界，不拦偏移），按 unsigned 直接减会回绕成一个
          * 接近 4 GiB 的大小，硬件据此认为整段可取——越界取数就打到缓冲之外，
          * 落在未映射页上就是页错误。夹到 0，见 pan_vb_range.h。 */
         cfg.size = pan_vb_desc_size(prsrc->width0, vb.buffer_offset);
      }
   }

   return T.gpu;
}

static void panfrost_pack_attribute(struct panfrost_device *dev,
                                    const struct pipe_vertex_element el,
                                    unsigned base_instance,
                                    struct mali_attribute_packed *out);
#endif

/* 记本次绘制的起始实例。v9 起每实例属性的描述符按它打包
 * （panfrost_emit_vertex_data），取值变了要重发顶点状态 */
static void
panfrost_set_base_instance(struct panfrost_context *ctx, unsigned base_instance)
{
#if PAN_ARCH >= 9
   if (ctx->base_instance != base_instance && ctx->vertex &&
       ctx->vertex->per_instance_mask)
      ctx->dirty |= PAN_DIRTY_VERTEX;
#endif
   ctx->base_instance = base_instance;
}

#if PAN_ARCH >= 9

/* 本次绘制的属性描述符表。起始实例（StartInstanceLocation）不进硬件的
 * INSTANCE_OFFSET（着色器读到的实例号从 0 起，Mali 在起始实例非 0 且有除数时
 * 先加后除，与 D3D 不符），改为加到每实例属性的偏移上：元素地址 = 缓冲偏移 +
 * 步长 × 起始实例 + 元素偏移，之后按 实例号 / 步进率 前进 [参考:
 * D3D11.3 功能规范
 * 8.4.1 节伪代码]；PanVK 同样把起始实例乘步长加在属性偏移上、INSTANCE_OFFSET
 * 恒 0（panvk_vX_cmd_draw.c 的 emit_vs_attrib）。起始实例为 0 或没有每实例属性时
 * 原样上传 CSO 里打好的描述符。间接绘制的起始实例由 GPU 写，在命令流里补
 * （pan_csf.c 的 csf_launch_draw_indirect_args）。 */
static uint64_t
panfrost_emit_vertex_data(struct panfrost_batch *batch)
{
   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   struct panfrost_vertex_state *vtx = ctx->vertex;

   if (!ctx->base_instance || !vtx->per_instance_mask) {
      return pan_pool_upload_aligned(&batch->pool.base, vtx->attributes,
                                     vtx->num_elements * pan_size(ATTRIBUTE),
                                     pan_alignment(ATTRIBUTE));
   }

   struct pan_ptr T = pan_pool_alloc_desc_array(&batch->pool.base,
                                                vtx->num_elements, ATTRIBUTE);
   if (!T.cpu)
      return 0;

   struct mali_attribute_packed *out = T.cpu;

   memcpy(out, vtx->attributes, vtx->num_elements * pan_size(ATTRIBUTE));
   u_foreach_bit(i, vtx->per_instance_mask) {
      panfrost_pack_attribute(dev, vtx->pipe[i], ctx->base_instance, &out[i]);
   }

   return T.gpu;
}

static void panfrost_update_sampler_view(struct panfrost_sampler_view *view,
                                         struct pipe_context *pctx);

static uint64_t
panfrost_emit_images(struct panfrost_batch *batch, mesa_shader_stage stage)
{
   struct panfrost_context *ctx = batch->ctx;
   /* 表长按 64 位掩码的最高槽。32 位的 util_last_bit 会把槽 32 及以上截掉。 */
   unsigned last_bit = pan_image_desc_count(ctx->image_mask[stage]);

   struct pan_ptr T =
      pan_pool_alloc_desc_array(&batch->pool.base, last_bit, TEXTURE);

   struct mali_texture_packed *out = (struct mali_texture_packed *)T.cpu;

   for (int i = 0; i < last_bit; ++i) {
      struct pipe_image_view *image = &ctx->images[stage][i];

      if (!pan_image_slot_bound(ctx->image_mask[stage], i)) {
         memset(&out[i], 0, sizeof(out[i]));
         continue;
      }

      /* Construct a synthetic sampler view so we can use our usual
       * sampler view code for the actual descriptor packing.
       *
       * Use the batch pool for a transient allocation, rather than
       * allocating a long-lived descriptor.
       */
      struct panfrost_sampler_view view = {
         .base = util_image_to_sampler_view(image),
         .pool = &batch->pool,
      };

      /* util_image_to_sampler_view 对缓冲资源只拷 u.buf 的两个成员，缓冲上的
       * 二维图像排在其后的高没有带过来，这里按整个成员补齐。 */
      if (view.base.is_tex2d_from_buf)
         view.base.u.tex2d_from_buf = image->u.tex2d_from_buf;

      panfrost_update_sampler_view(&view, &ctx->base);
      out[i] = view.bifrost_tex_descriptor;

      panfrost_track_image_access(batch, stage, image);
   }

   return T.gpu;
}
#endif

static uint64_t
panfrost_map_constant_buffer_gpu(struct panfrost_batch *batch,
                                 mesa_shader_stage st,
                                 struct panfrost_constant_buffer *buf,
                                 unsigned index)
{
   struct pipe_constant_buffer *cb = &buf->cb[index];
   struct panfrost_resource *rsrc = pan_resource(cb->buffer);

   if (rsrc) {
      panfrost_batch_read_rsrc(batch, rsrc, st);

      /* Alignment gauranteed by
       * pipe_caps.constant_buffer_offset_alignment */
      return rsrc->plane.base + cb->buffer_offset;
   } else if (cb->user_buffer) {
      return pan_pool_upload_aligned(&batch->pool.base,
                                     cb->user_buffer + cb->buffer_offset,
                                     cb->buffer_size, 16);
   } else {
      UNREACHABLE("No constant buffer");
   }
}

struct sysval_uniform {
   union {
      float f[4];
      int32_t i[4];
      uint32_t u[4];
      uint64_t du[2];
   };
};

static void
panfrost_upload_viewport_scale_sysval(struct panfrost_batch *batch,
                                      struct sysval_uniform *uniform)
{
   struct panfrost_context *ctx = batch->ctx;
   const struct pipe_viewport_state *vp = &ctx->pipe_viewport;

   uniform->f[0] = vp->scale[0];
   uniform->f[1] = vp->scale[1];
   uniform->f[2] = vp->scale[2];
}

static void
panfrost_upload_viewport_offset_sysval(struct panfrost_batch *batch,
                                       struct sysval_uniform *uniform)
{
   struct panfrost_context *ctx = batch->ctx;
   const struct pipe_viewport_state *vp = &ctx->pipe_viewport;

   uniform->f[0] = vp->translate[0];
   uniform->f[1] = vp->translate[1];
   uniform->f[2] = vp->translate[2];
}

/* 本批次给写了视口号的顶点程序建的视口数组。16 个槽各一条 32 字节记录
 *（pan_viewport_array.h），每个槽取视口状态的同号槽（pan_viewport_slot_state），与
 * 硬件并集那一套取值相同：视口号 0～15 选到的都是自己的槽，没设过的槽是全 0 的视口，
 * 顶点全落在一点上，图元没有面积；片元阶段的逐视口裁剪同时把它的片元全部丢掉。
 *
 * 只有写了视口号的顶点程序读它（pan_shader.c 的按号取值后处理），其余绘制的系统值
 * 里没有数组地址，不分配。 */
static uint64_t
panfrost_upload_viewport_array(struct panfrost_batch *batch)
{
   struct panfrost_context *ctx = batch->ctx;
   const unsigned slots = PAN_VIEWPORT_ARRAY_SLOTS;
   const size_t size = slots * PAN_VIEWPORT_ARRAY_ENTRY_SIZE;
   struct pan_ptr array = pan_pool_alloc_aligned(&batch->pool.base, size,
                                                 PAN_VIEWPORT_ARRAY_ENTRY_SIZE);

   if (!array.cpu) {
      /* 批次池分配不到时的唯一办法是让这次绘制没有可用的数组：地址留 0 再交给着色器
       * 会读越界。原因限次写出（对象、槽数、字节数），绘制随后按 GPU 访问越界失败，
       * 与其它描述符分配失败的处置相同。 */
      static unsigned log_cnt;

      unsigned n = ++log_cnt;
      if (n <= 8 || (n % 64) == 0)
         mesa_loge("panfrost: viewport array not allocated (%u slots, %u bytes, "
                   "#%u): batch pool is out of memory",
                   slots, (unsigned)size, n);
      return 0;
   }

   for (unsigned slot = 0; slot < slots; slot++) {
      const struct pipe_viewport_state *vp = pan_viewport_state(
         ctx, pan_viewport_slot_state(slot, ctx->viewport_count));

      pan_viewport_array_record(
         vp->scale, vp->translate,
         (float *)((uint8_t *)array.cpu + slot * PAN_VIEWPORT_ARRAY_ENTRY_SIZE));
   }

   return array.gpu;
}

static void
panfrost_upload_viewport_array_addr_sysval(struct panfrost_batch *batch,
                                           struct sysval_uniform *uniform)
{
   uniform->du[0] = panfrost_upload_viewport_array(batch);
}

static void
panfrost_upload_viewport_array_count_sysval(struct panfrost_batch *batch,
                                            struct sysval_uniform *uniform)
{
   (void)batch;
   uniform->u[0] = pan_viewport_array_shader_count();
}

/* 本批次给片元阶段逐视口裁剪建的裁剪框数组。16 个槽各一条 16 字节记录（pan_context.h
 * 的 PAN_FS_VIEWPORT_SCISSOR_ENTRY_SIZE），与顶点阶段的视口数组同样按视口号 0～15 取。
 * 框与并集用的是同一个函数（panfrost_viewport_slot），两处逐值相同；没设过的槽框为空，
 * 选到它的片元全部丢掉。
 *
 * 只有编进了逐视口裁剪的片元着色器读它，其余绘制的系统值里没有数组地址，不分配。 */
static uint64_t
panfrost_upload_fs_viewport_scissor_array(struct panfrost_batch *batch)
{
   const unsigned slots = PAN_VIEWPORT_ARRAY_SLOTS;
   const size_t size = slots * PAN_FS_VIEWPORT_SCISSOR_ENTRY_SIZE;
   struct pan_ptr array = pan_pool_alloc_aligned(&batch->pool.base, size,
                                                 PAN_FS_VIEWPORT_SCISSOR_ENTRY_SIZE);

   if (!array.cpu) {
      /* 分配不到时地址留 0 再交给着色器会读越界：原因限次写出（对象、槽数、字节数），
       * 绘制随后按 GPU 访问越界失败，与视口数组的处置相同。 */
      static unsigned log_cnt;

      unsigned n = ++log_cnt;
      if (n <= 8 || (n % 64) == 0)
         mesa_loge("panfrost: per-viewport scissor array not allocated (%u slots, "
                   "%u bytes, #%u): batch pool is out of memory",
                   slots, (unsigned)size, n);
      return 0;
   }

   for (unsigned slot = 0; slot < slots; slot++) {
      struct pan_fb_range box;
      struct pan_viewport_depth depth;
      int32_t *out = (int32_t *)((uint8_t *)array.cpu +
                                 slot * PAN_FS_VIEWPORT_SCISSOR_ENTRY_SIZE);

      panfrost_viewport_slot(batch, slot, &box, &depth);

      /* 闭区间：上界是框内最后一个像素，与写 SCISSOR_BOX 时相同。空范围
       * {1, 1, 1, 1} 在这里成为下界 1、上界 0，任何像素都在框外，与硬件并集判定
       * "整次绘制不产生片元"一致。写进内存前按 16 位无符号范围夹一次。 */
      out[0] = CLAMP((int32_t)box.minx, 0, UINT16_MAX);
      out[1] = CLAMP((int32_t)box.miny, 0, UINT16_MAX);
      out[2] = CLAMP((int32_t)box.maxx - 1, 0, UINT16_MAX);
      out[3] = CLAMP((int32_t)box.maxy - 1, 0, UINT16_MAX);
   }

   return array.gpu;
}

static void
panfrost_upload_fs_viewport_scissor_addr_sysval(struct panfrost_batch *batch,
                                                struct sysval_uniform *uniform)
{
   uniform->du[0] = panfrost_upload_fs_viewport_scissor_array(batch);
}

static void
panfrost_upload_fs_viewport_scissor_count_sysval(struct panfrost_batch *batch,
                                                 struct sysval_uniform *uniform)
{
   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_compiled_shader *vs = ctx->prog[MESA_SHADER_VERTEX];

   /* 生产者没写视口号时不做逐视口判断（pan_viewport_array.h 的
    * pan_fs_viewport_scissor_slots）。多视口的绘制里光栅化的程序（顶点着色器、几何链
    * 的 rast 段、域的硬件变体）都按多视口的键编，应用没写视口号的也补了常量 0。 */
   uniform->u[0] = pan_fs_viewport_scissor_slots(
      vs && (vs->info.outputs_written & BITFIELD64_BIT(VARYING_SLOT_VIEWPORT)));
}

static void
panfrost_upload_txs_sysval(struct panfrost_batch *batch,
                           mesa_shader_stage st, unsigned int sysvalid,
                           struct sysval_uniform *uniform)
{
   struct panfrost_context *ctx = batch->ctx;
   unsigned texidx = PAN_SYSVAL_ID_TO_TXS_TEX_IDX(sysvalid);
   unsigned dim = PAN_SYSVAL_ID_TO_TXS_DIM(sysvalid);
   bool is_array = PAN_SYSVAL_ID_TO_TXS_IS_ARRAY(sysvalid);
   struct panfrost_sampler_view *view = ctx->sampler_views[st][texidx];

   assert(dim);
   pan_txs_entry(view ? &view->base : NULL, dim, is_array,
                 pan_get_max_texel_buffer_elements(PAN_ARCH), uniform->u);
}

/* 相对下标查询的逐槽表（PAN_SYSVAL_TEXTURE_SIZE_TABLE 与
 * PAN_SYSVAL_TEXTURE_SAMPLES_TABLE，格式见 pan_context.h）。条数、每条的取值与
 * 分配不到时交给着色器的两项都是 pan_txs_table.h 的纯函数；这里只分配、取本
 * 阶段的视图并在分配不到时限次写出原因。 */
static void
panfrost_upload_texture_table_sysval(struct panfrost_batch *batch,
                                     mesa_shader_stage st, unsigned sysval,
                                     struct sysval_uniform *uniform)
{
   struct panfrost_context *ctx = batch->ctx;
   const bool sizes = PAN_SYSVAL_TYPE(sysval) == PAN_SYSVAL_TEXTURE_SIZE_TABLE;
   const unsigned entry_size = sizes ? PAN_TEXTURE_SIZE_TABLE_ENTRY_SIZE
                                     : PAN_TEXTURE_SAMPLES_TABLE_ENTRY_SIZE;
   const unsigned view_count = ctx->sampler_view_count[st];
   const unsigned count = pan_texture_table_entries(view_count);
   const unsigned id = PAN_SYSVAL_ID(sysval);
   struct pan_ptr table = pan_pool_alloc_aligned(&batch->pool.base,
                                                 (size_t)count * entry_size, 16);

   memset(uniform, 0, sizeof(*uniform));
   if (!table.cpu) {
      static unsigned log_cnt;
      const unsigned n = ++log_cnt;

      if (n <= 8 || (n % 64) == 0)
         mesa_loge("panfrost: %s table for indexed texture queries not "
                   "allocated (stage %u, %u entries of %u bytes, #%u): batch "
                   "pool is out of memory; the queries read 0",
                   sizes ? "size" : "sample count", (unsigned)st, count,
                   entry_size, n);
   } else {
      const struct pipe_sampler_view *views[PIPE_MAX_SHADER_SAMPLER_VIEWS];

      for (unsigned i = 0; i < view_count; i++) {
         struct panfrost_sampler_view *view = ctx->sampler_views[st][i];

         views[i] = view ? &view->base : NULL;
      }
      pan_texture_table_fill(table.cpu, sizes, views, view_count,
                             PAN_SYSVAL_ID_TO_TXS_DIM(id),
                             PAN_SYSVAL_ID_TO_TXS_IS_ARRAY(id),
                             pan_get_max_texel_buffer_elements(PAN_ARCH));
   }

   const struct pan_texture_table_ref ref =
      pan_texture_table_ref_for(table.cpu != NULL, table.gpu, view_count);

   uniform->du[0] = ref.address;
   uniform->u[2] = ref.entries;
}

static void
panfrost_upload_image_size_sysval(struct panfrost_batch *batch,
                                  mesa_shader_stage st,
                                  unsigned int sysvalid,
                                  struct sysval_uniform *uniform)
{
   struct panfrost_context *ctx = batch->ctx;
   unsigned idx = PAN_SYSVAL_ID_TO_TXS_TEX_IDX(sysvalid);
   unsigned dim = PAN_SYSVAL_ID_TO_TXS_DIM(sysvalid);
   unsigned is_array = PAN_SYSVAL_ID_TO_TXS_IS_ARRAY(sysvalid);

   assert(dim && dim < 4);

   struct pipe_image_view *image = &ctx->images[st][idx];
   const enum pan_view_kind kind =
      pan_view_kind(image->resource->target,
                    image->access & PIPE_IMAGE_ACCESS_TEX2D_FROM_BUFFER);

   if (kind == PAN_VIEW_KIND_TEX2D_FROM_BUF) {
      assert(dim == pan_view_kind_size_dims(kind) && !is_array);
      uniform->i[0] = image->u.tex2d_from_buf.width;
      uniform->i[1] = image->u.tex2d_from_buf.height;
      return;
   }

   if (kind == PAN_VIEW_KIND_BUFFER) {
      unsigned blocksize = util_format_get_blocksize(image->format);
      uniform->i[0] = image->u.buf.size / blocksize;
      return;
   }

   uniform->i[0] = u_minify(image->resource->width0, image->u.tex.level);

   if (dim > 1)
      uniform->i[1] = u_minify(image->resource->height0, image->u.tex.level);

   if (dim > 2)
      uniform->i[2] = u_minify(image->resource->depth0, image->u.tex.level);

   /* 层数取视图的层范围：RWTexture1DArray、RWTexture2DArray 的 GetDimensions
    * 回视图的 ArraySize。立方体（数组）资源上的二维数组视图按面数报，不换算成
    * 立方体数：D3D 的 UAV 没有立方体维度，这类资源只能按二维数组绑定。 */
   if (is_array && dim < 3)
      uniform->i[dim] = image->u.tex.last_layer - image->u.tex.first_layer + 1;
}

static void
panfrost_upload_ssbo_sysval(struct panfrost_batch *batch,
                            mesa_shader_stage st, unsigned ssbo_id,
                            struct sysval_uniform *uniform)
{
   struct panfrost_context *ctx = batch->ctx;

   assert(ctx->ssbo_mask[st] & (1 << ssbo_id));
   struct pipe_shader_buffer sb = ctx->ssbo[st][ssbo_id];

   /* Compute address */
   struct panfrost_resource *rsrc = pan_resource(sb.buffer);

   panfrost_batch_write_rsrc(batch, rsrc, st);

   util_range_add(&rsrc->base, &rsrc->valid_buffer_range, sb.buffer_offset,
                  sb.buffer_size);

   /* Upload address and size as sysval。地址取 plane.base，平铺缓冲没有 BO
    * （pan_gpu_va_only.h） */
   uniform->du[0] = rsrc->plane.base + sb.buffer_offset;
   uniform->u[2] = sb.buffer_size;
}

static void
panfrost_upload_sampler_sysval(struct panfrost_batch *batch,
                               mesa_shader_stage st, unsigned samp_idx,
                               struct sysval_uniform *uniform)
{
   struct panfrost_context *ctx = batch->ctx;
   struct pipe_sampler_state *sampl = &ctx->samplers[st][samp_idx]->base;

   uniform->f[0] = sampl->min_lod;
   uniform->f[1] = sampl->max_lod;
   uniform->f[2] = sampl->lod_bias;

   /* Even without any errata, Midgard represents "no mipmapping" as
    * fixing the LOD with the clamps; keep behaviour consistent. c.f.
    * panfrost_create_sampler_state which also explains our choice of
    * epsilon value (again to keep behaviour consistent) */

   if (sampl->min_mip_filter == PIPE_TEX_MIPFILTER_NONE)
      uniform->f[1] = uniform->f[0] + (1.0 / 256.0);
}

static void
panfrost_upload_num_work_groups_sysval(struct panfrost_batch *batch,
                                       struct sysval_uniform *uniform)
{
   struct panfrost_context *ctx = batch->ctx;

   uniform->u[0] = ctx->compute_grid->grid[0];
   uniform->u[1] = ctx->compute_grid->grid[1];
   uniform->u[2] = ctx->compute_grid->grid[2];
}

static void
panfrost_upload_local_group_size_sysval(struct panfrost_batch *batch,
                                        struct sysval_uniform *uniform)
{
   struct panfrost_context *ctx = batch->ctx;

   uniform->u[0] = ctx->compute_grid->block[0];
   uniform->u[1] = ctx->compute_grid->block[1];
   uniform->u[2] = ctx->compute_grid->block[2];
}

static void
panfrost_upload_work_dim_sysval(struct panfrost_batch *batch,
                                struct sysval_uniform *uniform)
{
   struct panfrost_context *ctx = batch->ctx;

   uniform->u[0] = ctx->compute_grid->work_dim;
}

/* Sample positions are pushed in a Bifrost specific format on Bifrost. On
 * Midgard, we emulate the Bifrost path with some extra arithmetic in the
 * shader, to keep the code as unified as possible. */

static void
panfrost_upload_sample_positions_sysval(struct panfrost_batch *batch,
                                        struct sysval_uniform *uniform)
{
   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_device *dev = pan_device(ctx->base.screen);

   unsigned samples = util_framebuffer_get_num_samples(&batch->key);
   uniform->du[0] =
      dev->sample_positions->ptr.gpu +
      pan_sample_positions_offset(pan_sample_pattern(samples));
}

static void
panfrost_upload_multisampled_sysval(struct panfrost_batch *batch,
                                    struct sysval_uniform *uniform)
{
   unsigned samples = util_framebuffer_get_num_samples(&batch->key);
   uniform->u[0] = (samples > 1) ? ~0 : 0;
}

static void
panfrost_upload_blend_constants_sysval(struct panfrost_batch *batch,
                                       struct sysval_uniform *uniform)
{
   struct panfrost_context *ctx = batch->ctx;
   for (unsigned i = 0; i < 4; i++)
      uniform->f[i] = ctx->blend_color.color[i];
}

#if PAN_ARCH >= 6
static void
panfrost_upload_rt_conversion_sysval(struct panfrost_batch *batch,
                                     unsigned size_and_rt,
                                     struct sysval_uniform *uniform)
{
   unsigned rt = size_and_rt & 0xF;
   unsigned size = size_and_rt >> 4;

   if (rt < batch->key.nr_cbufs && batch->key.cbufs[rt].texture) {
      enum pipe_format format = batch->key.cbufs[rt].format;
      uniform->u[0] =
         GENX(pan_blend_get_internal_desc)(format, rt, size, false) >> 32;
   } else {
      pan_cast_and_pack(&uniform->u[0], INTERNAL_CONVERSION, cfg)
         cfg.memory_format =
            GENX(pan_format_from_pipe_format)(PIPE_FORMAT_NONE)->hw;
   }
}
#endif

/* panfrost_streamout_target.offset 以字节计（见 pan_context.h） */
static unsigned
panfrost_xfb_offset(struct pipe_stream_output_target *target)
{
   return target->buffer_offset + pan_so_target(target)->offset;
}

static void
panfrost_upload_sysvals(struct panfrost_batch *batch, void *ptr_cpu,
                        uint64_t ptr_gpu, struct panfrost_compiled_shader *ss,
                        mesa_shader_stage st)
{
   struct sysval_uniform *uniforms = ptr_cpu;

   for (unsigned i = 0; i < ss->sysvals.sysval_count; ++i) {
      int sysval = ss->sysvals.sysvals[i];

      switch (PAN_SYSVAL_TYPE(sysval)) {
      case PAN_SYSVAL_VIEWPORT_SCALE:
         panfrost_upload_viewport_scale_sysval(batch, &uniforms[i]);
         break;
      case PAN_SYSVAL_VIEWPORT_OFFSET:
         panfrost_upload_viewport_offset_sysval(batch, &uniforms[i]);
         break;
      case PAN_SYSVAL_VIEWPORT_ARRAY_ADDR:
         panfrost_upload_viewport_array_addr_sysval(batch, &uniforms[i]);
         break;
      case PAN_SYSVAL_VIEWPORT_ARRAY_COUNT:
         panfrost_upload_viewport_array_count_sysval(batch, &uniforms[i]);
         break;
      case PAN_SYSVAL_FS_VIEWPORT_SCISSOR_ADDR:
         panfrost_upload_fs_viewport_scissor_addr_sysval(batch, &uniforms[i]);
         break;
      case PAN_SYSVAL_FS_VIEWPORT_SCISSOR_COUNT:
         panfrost_upload_fs_viewport_scissor_count_sysval(batch, &uniforms[i]);
         break;
      case PAN_SYSVAL_TEXTURE_SIZE:
         panfrost_upload_txs_sysval(batch, st, PAN_SYSVAL_ID(sysval),
                                    &uniforms[i]);
         break;
      case PAN_SYSVAL_TEXTURE_SAMPLES:
         /* D3D10.1 的 sampleinfo；没有绑定的槽读 0 */
         {
            struct panfrost_sampler_view *view =
               batch->ctx->sampler_views[st][PAN_SYSVAL_ID(sysval)];

            uniforms[i].u[0] = pan_view_samples_entry(view ? &view->base : NULL);
         }
         break;
      case PAN_SYSVAL_TEXTURE_SIZE_TABLE:
      case PAN_SYSVAL_TEXTURE_SAMPLES_TABLE:
         panfrost_upload_texture_table_sysval(batch, st, sysval, &uniforms[i]);
         break;
      case PAN_SYSVAL_SSBO:
         panfrost_upload_ssbo_sysval(batch, st, PAN_SYSVAL_ID(sysval),
                                     &uniforms[i]);
         break;

      case PAN_SYSVAL_XFB: {
         /* 只有硬件 XFB 程序读（几何着色器模拟关着时），偏移取 CPU 那一份 */
         unsigned buf = PAN_SYSVAL_ID(sysval);
         struct pipe_stream_output_target *target = NULL;
         if (buf < batch->ctx->streamout.num_targets)
            target = batch->ctx->streamout.targets[buf];

         if (!target) {
            /* Memory sink */
            uniforms[i].du[0] = 0x8ull << 60;
            break;
         }

         struct panfrost_resource *rsrc = pan_resource(target->buffer);
         unsigned offset = panfrost_xfb_offset(target);

         /* 第四个参数是区间终点（u_range.h），不是长度；传长度时，
          * 偏移非 0 时有效区间会记短 */
         util_range_add(&rsrc->base, &rsrc->valid_buffer_range, offset,
                        target->buffer_offset + target->buffer_size);

         panfrost_batch_write_rsrc(batch, rsrc, MESA_SHADER_VERTEX);

         uniforms[i].du[0] = rsrc->plane.base + offset;
         break;
      }

      case PAN_SYSVAL_NUM_VERTICES:
         uniforms[i].u[0] = batch->ctx->vertex_count;
         break;

      case PAN_SYSVAL_NUM_WORK_GROUPS:
         for (unsigned j = 0; j < 3; j++) {
            batch->num_wg_sysval[j] =
               ptr_gpu + (i * sizeof(*uniforms)) + (j * 4);
         }
         panfrost_upload_num_work_groups_sysval(batch, &uniforms[i]);
         break;
      case PAN_SYSVAL_LOCAL_GROUP_SIZE:
         panfrost_upload_local_group_size_sysval(batch, &uniforms[i]);
         break;
      case PAN_SYSVAL_WORK_DIM:
         panfrost_upload_work_dim_sysval(batch, &uniforms[i]);
         break;
      case PAN_SYSVAL_SAMPLER:
         panfrost_upload_sampler_sysval(batch, st, PAN_SYSVAL_ID(sysval),
                                        &uniforms[i]);
         break;
      case PAN_SYSVAL_IMAGE_SIZE:
         panfrost_upload_image_size_sysval(batch, st, PAN_SYSVAL_ID(sysval),
                                           &uniforms[i]);
         break;
      case PAN_SYSVAL_SAMPLE_POSITIONS:
         panfrost_upload_sample_positions_sysval(batch, &uniforms[i]);
         break;
      case PAN_SYSVAL_MULTISAMPLED:
         panfrost_upload_multisampled_sysval(batch, &uniforms[i]);
         break;
      case PAN_SYSVAL_LAYER_COUNT:
         uniforms[i].u[0] = batch->layer_count;
         break;
      case PAN_SYSVAL_BLEND_CONSTANTS:
         panfrost_upload_blend_constants_sysval(batch, &uniforms[i]);
         break;
#if PAN_ARCH >= 6
      case PAN_SYSVAL_RT_CONVERSION:
         panfrost_upload_rt_conversion_sysval(batch, PAN_SYSVAL_ID(sysval),
                                              &uniforms[i]);
         break;
#endif
      case PAN_SYSVAL_VERTEX_INSTANCE_OFFSETS:
         /* 第 4 个分量（起始顶点）在间接绘制里由命令流补（pan_csf.c 的
          * csf_patch_sw_vs_draw_params），这里记下它在系统值缓冲里的落点 */
         if (st == MESA_SHADER_VERTEX &&
             batch->nr_first_vertex_sysval <
                ARRAY_SIZE(batch->first_vertex_sysval)) {
            batch->first_vertex_sysval[batch->nr_first_vertex_sysval++] =
               ptr_gpu + i * sizeof(*uniforms) + 3 * sizeof(uint32_t);
         }
         uniforms[i].u[0] = batch->ctx->offset_start;
         uniforms[i].u[1] = batch->ctx->base_vertex;
         uniforms[i].u[2] = batch->ctx->base_instance;
         uniforms[i].u[3] = batch->ctx->first_vertex;
         break;
      case PAN_SYSVAL_DRAWID:
         uniforms[i].u[0] = batch->ctx->drawid;
         break;
      case PAN_SYSVAL_PRINTF_BUFFER:
         uniforms[i].du[0] = batch->ctx->printf.bo->ptr.gpu;
         break;
      /* 几何着色器各程序的参数缓冲，几何着色器的绘制在派发前填 ctx->poly */
      case PAN_SYSVAL_POLY_VERTEX_PARAMS:
         uniforms[i].du[0] = batch->ctx->poly.vertex_params;
         break;
      case PAN_SYSVAL_POLY_GEOMETRY_PARAMS:
         uniforms[i].du[0] = batch->ctx->poly.geometry_params;
         break;
      /* 外壳与域的参数缓冲（poly_tess_params），细分链
       * 的两段入口派发前填 ctx->poly.tess_params */
      case PAN_SYSVAL_POLY_TESS_PARAMS:
         uniforms[i].du[0] = batch->ctx->poly.tess_params;
         break;
      /* 管线统计的四个计数器（GS / C）。id 是 PIPE_STAT_QUERY_*，
       * 低 2 位选 4 字节一格；没有查询时 ctx->poly.stat_query 指本批次的汇点 */
      case PAN_SYSVAL_POLY_STAT_QUERY:
         uniforms[i].du[0] = batch->ctx->poly.stat_query +
                             4 * (PAN_SYSVAL_ID(sysval) & 3);
         break;
      default:
         /* panfrost_nir_lower_sysvals 生成的类型都不会走到这里；未知类型读到 0
          * （见 panfrost_analyze_sysvals）。不用 assert(0)：d3d10umd 的构建保留
          * 断言，会中止进程；定义 NDEBUG 时读到的是无效值。 */
         memset(&uniforms[i], 0, sizeof(uniforms[i]));
         break;
      }
   }
}

/* Emit a single UBO record. On Valhall, UBOs are dumb buffers and are
 * implemented with buffer descriptors in the resource table, sized in terms of
 * bytes. On Bifrost and older, UBOs have special uniform buffer data
 * structure, sized in terms of entries.
 */
static void
panfrost_emit_ubo(void *base, unsigned index, uint64_t address, size_t size)
{
#if PAN_ARCH >= 9
   struct mali_buffer_packed *out = base;

   pan_pack(out + index, BUFFER, cfg) {
      cfg.size = size;
      cfg.address = address;
   }
#else
   struct mali_uniform_buffer_packed *out = base;

   /* Issue (57) for the ARB_uniform_buffer_object spec says that
    * the buffer can be larger than the uniform data inside it,
    * so clamp ubo size to what hardware supports. */

   pan_pack(out + index, UNIFORM_BUFFER, cfg) {
      cfg.entries = MIN2(DIV_ROUND_UP(size, 16), 1 << 12);
      cfg.pointer = address;
   }
#endif
}

#if PAN_ARCH >= 9
static uint64_t
panfrost_emit_ssbos(struct panfrost_batch *batch, mesa_shader_stage st)
{
   struct panfrost_context *ctx = batch->ctx;
   unsigned ssbo_count = util_last_bit(ctx->ssbo_mask[st]);

   if (!ssbo_count)
      return 0;

   struct pan_ptr ssbos =
      pan_pool_alloc_desc_array(&batch->pool.base, ssbo_count, BUFFER);
   struct mali_buffer_packed *bufs = ssbos.cpu;

   memset(bufs, 0, sizeof(bufs[0]) * ssbo_count);

   u_foreach_bit(ssbo_id, ctx->ssbo_mask[st]) {
      struct pipe_shader_buffer sb = ctx->ssbo[st][ssbo_id];
      struct panfrost_resource *rsrc = pan_resource(sb.buffer);

      panfrost_batch_write_rsrc(batch, rsrc, st);

      util_range_add(&rsrc->base, &rsrc->valid_buffer_range, sb.buffer_offset,
                     sb.buffer_size);
      /* 地址取 plane.base：平铺缓冲没有 BO，plane.base 是预留段起点；普通缓冲的
       * plane.base 等于 bo->ptr.gpu（pan_gpu_va_only.h） */
      pan_pack(&bufs[ssbo_id], BUFFER, cfg) {
         cfg.size = sb.buffer_size;
         cfg.address = rsrc->plane.base + sb.buffer_offset;
      }
   }

   return ssbos.gpu;
}
#endif

/* 推送常量要从真缓冲 rsrc 的 CPU 映射里取数之前调用：返回 true 时映射可读，
 * 且 GPU 对它的写已经完成。
 *  - 上游只从系统值与用户内存推送；真缓冲在 GPU 上可能被写（缓冲拷贝走 GPU 时，
 *    拷贝的目标可以是常量缓冲），读映射之前要等写完。D3D11 的常量缓冲不能与
 *    流输出、UAV、渲染目标的绑定标志同用，GPU 写只来自拷贝一类的操作，这些操作
 *    记在别的批里（blit、计算派发各自换批），所以这里先登记读（写者是别的批时
 *    panfrost_batch_read_rsrc 提交它），再等 BO 上的写点。没有待完成的写时等待
 *    不进内核。
 *  - 写者就是本批时等不到（本批还没提交），按读到旧内容处理并写一行原因。
 *  - 缓冲没有 CPU 映射（只有 GPU 地址、或导入时标了不可映射，
 *    pan_push_const_source_of）或 BO 映射失败时返回 false，调用方按 0 推送；
 *    编好的程序从推送区读这些字，发绘制时不能改回 UBO 读取（pan_push_const.h）。 */
static bool
panfrost_push_const_source(struct panfrost_batch *batch, mesa_shader_stage stage,
                           struct panfrost_resource *rsrc)
{
   struct panfrost_context *ctx = batch->ctx;
   const enum pan_push_const_source kind = pan_push_const_source_of(
      rsrc->bo != NULL, rsrc->gpu_va_only, pan_bo_is_unmappable_import(rsrc->bo));

   if (kind != PAN_PUSH_CONST_SOURCE_MAPPED) {
      if (panfrost_bo_stats_note(PANFROST_BO_STAT_PUSH_CONST_UNMAPPED) == 1)
         mesa_loge("panfrost: push constants: buffer %p (%u bytes, stage %d) "
                   "bound as constant buffer 0 has no CPU mapping: %s; the "
                   "shader reads these words from the push area, pushing "
                   "zeros; later occurrences are counted in the BO cache "
                   "stats line (push_const_unmapped)",
                   (void *)rsrc, rsrc->base.width0, (int)stage,
                   pan_push_const_source_name(kind));
      return false;
   }

   if (panfrost_bo_mmap(rsrc->bo)) {
      if (panfrost_bo_stats_note(PANFROST_BO_STAT_PUSH_CONST_MAP_FAILED) == 1)
         mesa_loge("panfrost: push constants: mapping buffer %p (%u bytes, "
                   "stage %d, BO %p) failed; pushing zeros; later occurrences "
                   "are counted in the BO cache stats line "
                   "(push_const_map_failed)",
                   (void *)rsrc, rsrc->base.width0, (int)stage,
                   (void *)rsrc->bo);
      return false;
   }

   panfrost_batch_read_rsrc(batch, rsrc, stage);

   struct hash_entry *writer = _mesa_hash_table_search(ctx->writers, rsrc);
   if (writer && writer->data == batch) {
      if (panfrost_bo_stats_note(PANFROST_BO_STAT_PUSH_CONST_SAME_BATCH) == 1)
         mesa_loge("panfrost: push constants read buffer %p (%u bytes, stage %d) "
                   "that the current batch %llu writes; the pushed words are the "
                   "contents before that write; later occurrences are counted "
                   "in the BO cache stats line (push_const_same_batch)",
                   (void *)rsrc, rsrc->base.width0, (int)stage,
                   (unsigned long long)batch->seqnum);
      return true;
   }

   if (!panfrost_bo_wait(rsrc->bo, INT64_MAX, false)) {
      if (panfrost_bo_stats_note(PANFROST_BO_STAT_PUSH_CONST_WAIT_FAILED) == 1)
         mesa_loge("panfrost: push constants: waiting for GPU writes to buffer "
                   "%p (%u bytes, stage %d) failed; pushing zeros; later "
                   "occurrences are counted in the BO cache stats line "
                   "(push_const_wait_failed)",
                   (void *)rsrc, rsrc->base.width0, (int)stage);
      return false;
   }

   return true;
}

static uint64_t
panfrost_emit_const_buf(struct panfrost_batch *batch,
                        mesa_shader_stage stage, unsigned *buffer_count,
                        uint64_t *push_constants, unsigned *pushed_words)
{
   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_constant_buffer *buf = &ctx->constant_buffer[stage];
   struct panfrost_compiled_shader *ss = ctx->prog[stage];

   if (!ss)
      return 0;

   /* 起始顶点系统值的落点只记最近一次发的 VERTEX 阶段常量 */
   if (stage == MESA_SHADER_VERTEX)
      batch->nr_first_vertex_sysval = 0;

   /* Allocate room for the sysval and the uniforms */
   size_t sys_size = sizeof(float) * 4 * ss->sysvals.sysval_count;
   struct pan_ptr transfer =
      pan_pool_alloc_aligned(&batch->pool.base, sys_size, 16);

   if (!transfer.cpu)
      return 0;

   /* Upload sysvals requested by the shader */
   uint8_t *sysvals = alloca(sys_size);
   panfrost_upload_sysvals(batch, sysvals, transfer.gpu, ss, stage);
   memcpy(transfer.cpu, sysvals, sys_size);

   /* Next up, attach UBOs. UBO count includes gaps but no sysval UBO */
   struct panfrost_compiled_shader *shader = ctx->prog[stage];
   unsigned ubo_count = shader->info.ubo_count - (sys_size ? 1 : 0);
   unsigned sysval_ubo = sys_size ? PAN_UBO_SYSVALS : ~0;
   unsigned desc_size;
   struct pan_ptr ubos = {0};

#if PAN_ARCH >= 9
   desc_size = sizeof(struct mali_buffer_packed);
   ubos = pan_pool_alloc_desc_array(&batch->pool.base, ubo_count + 1, BUFFER);
#else
   desc_size = sizeof(struct mali_uniform_buffer_packed);
   ubos = pan_pool_alloc_desc_array(&batch->pool.base, ubo_count + 1,
                                    UNIFORM_BUFFER);
#endif

   if (!ubos.cpu)
      return 0;

   memset(ubos.cpu, 0, desc_size * (ubo_count + 1));

   assert(buffer_count);
   *buffer_count = ubo_count + (sys_size ? 1 : 0);

   /* If sysvals are present, panfrost_nir_lower_sysvals assigns UBO1 to
    * sysvals and remaps UBOs from the original shader up by one to make
    * space. Applications use the original UBO indices, which we call
    * "adjusted" UBOs here to distinguish them from the actual indices we are
    * using on the hardware. */

   /* Upload sysvals to UBO1 */
   if (sys_size)
      panfrost_emit_ubo(ubos.cpu, PAN_UBO_SYSVALS, transfer.gpu, sys_size);

   /* The rest are honest-to-goodness UBOs */

   unsigned user_ubo_mask =
      ss->info.ubo_mask & BITFIELD_MASK(shader->info.ubo_count);

   unsigned user_ubo_mask_adj = user_ubo_mask;
   /* Shift remapped bits to convert to a mask of adjusted indices */
   if (sys_size)
      user_ubo_mask_adj = (user_ubo_mask & BITFIELD_MASK(PAN_UBO_SYSVALS)) |
         ((user_ubo_mask & ~BITFIELD_MASK(PAN_UBO_SYSVALS + 1)) >> 1);

   u_foreach_bit(ubo_adj, user_ubo_mask_adj & buf->enabled_mask) {
      unsigned ubo = ubo_adj + (ubo_adj >= sysval_ubo ? 1 : 0);

      size_t usz = buf->cb[ubo_adj].buffer_size;
      uint64_t address = 0;

      if (usz > 0) {
         address =
            panfrost_map_constant_buffer_gpu(batch, stage, buf, ubo_adj);
      }

      panfrost_emit_ubo(ubos.cpu, ubo, address, usz);
   }

   /* 着色器常量数据（pan_nir_lower_constant_data.c）：接在程序二进制后面，绑在
    * PAN_UBO_CONSTANT_DATA 上；有系统值时与应用的 UBO 一样后移一位。应用的槽在
    * PAN_MAX_CONST_BUFFERS 以内，上面的循环不会写到这一格。 */
   if (ss->constant_data.size) {
      unsigned ubo = PAN_UBO_CONSTANT_DATA + (sys_size ? 1 : 0);

      assert(ubo < *buffer_count);
      panfrost_emit_ubo(ubos.cpu, ubo, ss->bin.gpu + ss->constant_data.offset,
                        ss->constant_data.size);
   }

   assert(pushed_words);
   *pushed_words = ss->info.push.count;

   if (ss->info.push.count == 0)
      return ubos.gpu;

   /* Copy push constants required by the shader */
   struct pan_ptr push_transfer =
      pan_pool_alloc_aligned(&batch->pool.base, ss->info.push.count * 4, 16);

   if (!push_transfer.cpu)
      return 0;

   uint32_t *push_cpu = (uint32_t *)push_transfer.cpu;
   *push_constants = push_transfer.gpu;

   /* 真缓冲的来源每个槽只判一次（登记读、等 GPU 写点都在 panfrost_push_const_source
    * 里），之后的推送字复用同一结论：bound_src_done 置位的槽，bound_src 是映射的
    * 起点或 NULL（按 0 推送） */
   uint32_t bound_src_done = 0;
   const void *bound_src[ARRAY_SIZE(buf->cb)];
   STATIC_ASSERT(ARRAY_SIZE(buf->cb) <= 32);

   for (unsigned i = 0; i < ss->info.push.count; ++i) {
      struct pan_ubo_word src = ss->info.push.words[i];

      if (src.ubo == sysval_ubo) {
         unsigned sysval_idx = src.offset / 16;
         unsigned sysval_comp = (src.offset % 16) / 4;
         unsigned sysval_type =
            PAN_SYSVAL_TYPE(ss->sysvals.sysvals[sysval_idx]);
         uint64_t ptr = push_transfer.gpu + (4 * i);

         if (sysval_type == PAN_SYSVAL_NUM_WORK_GROUPS &&
             sysval_comp < ARRAY_SIZE(batch->num_wg_sysval))
            batch->num_wg_sysval[sysval_comp] = ptr;

         /* 起始顶点推进推送常量的那一份同样要补 */
         if (sysval_type == PAN_SYSVAL_VERTEX_INSTANCE_OFFSETS &&
             sysval_comp == 3 && stage == MESA_SHADER_VERTEX &&
             batch->nr_first_vertex_sysval <
                ARRAY_SIZE(batch->first_vertex_sysval))
            batch->first_vertex_sysval[batch->nr_first_vertex_sysval++] = ptr;
      }

      /* 推送字在 CPU 上取：系统值取本函数刚算出的副本，用户内存取 user_buffer，
       * 真缓冲取 BO 的 CPU 映射（下面一支）。真缓冲可能被 GPU 写过（缓冲拷贝走
       * GPU），panfrost_push_const_source 先登记读并等写点；没有 CPU 映射的缓冲
       * 按 0 推送。上游的注释写的"在设备上推送"（发绘制前用计算内核或 CS 指令把
       * 这些字搬进推送区）没有实现。 */
      const void *mapped_ubo;
      if (src.ubo == sysval_ubo) {
         mapped_ubo = sysvals;
      } else {
         unsigned ubo_adj = src.ubo - (src.ubo > sysval_ubo ? 1 : 0);

         struct pipe_constant_buffer *cb = &buf->cb[ubo_adj];

         if (cb->buffer) {
            /* 真缓冲：GL 只在可推送的 0 号槽绑用户内存，d3d10umd 把 D3D 的
             * cb0 作为资源绑在 0 号槽。推送字在 CPU 上从 BO 的映射里取，取的
             * 是绘制发出时的内容，由 panfrost_push_const_source 先保证 GPU 对它的
             * 写已经完成。窗口外（含 BO 末尾之外）的字按 0 推送（pan_push_const.h）。 */
            struct panfrost_resource *rsrc = pan_resource(cb->buffer);
            const uint64_t window = pan_push_const_window(
               cb->buffer_offset, cb->buffer_size, cb->buffer->width0);

            if (!pan_push_const_word_in_window(src.offset, window)) {
               push_cpu[i] = 0;
               continue;
            }

            if (!(bound_src_done & BITFIELD_BIT(ubo_adj))) {
               bound_src[ubo_adj] =
                  panfrost_push_const_source(batch, stage, rsrc)
                     ? (uint8_t *)rsrc->bo->ptr.cpu + cb->buffer_offset
                     : NULL;
               bound_src_done |= BITFIELD_BIT(ubo_adj);
            }
            mapped_ubo = bound_src[ubo_adj];
         } else {
            mapped_ubo = cb->user_buffer
                            ? (uint8_t *)cb->user_buffer + cb->buffer_offset
                            : NULL;
         }
      }

      /* 没绑的槽读作 0（D3D 语义），不丢弃整张 UBO 表：丢弃整张表时
       * 系统值也会一起丢失。 */
      if (!mapped_ubo) {
         push_cpu[i] = 0;
         continue;
      }

      /* TODO: Is there any benefit to combining ranges */
      memcpy(push_cpu + i, (uint8_t *)mapped_ubo + src.offset, 4);
   }

   return ubos.gpu;
}

static uint64_t
panfrost_emit_shared_memory(struct panfrost_batch *batch,
                            const struct pipe_grid_info *grid)
{
   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   struct panfrost_compiled_shader *ss = ctx->prog[MESA_SHADER_COMPUTE];
   struct pan_ptr t = pan_pool_alloc_desc(&batch->pool.base, LOCAL_STORAGE);

   struct pan_compute_dim local_size = {grid->block[0], grid->block[1],
                                        grid->block[2]};
   struct pan_compute_dim dim = {grid->grid[0], grid->grid[1], grid->grid[2]};

   struct pan_tls_info info = {
      .tls.size = ss->info.tls_size,
      .wls.size = ss->info.wls_size + grid->variable_shared_mem,
      .wls.instances = pan_calc_wls_instances(
         &local_size, &dev->kmod.dev->props, grid->indirect ? NULL : &dim),
   };

   if (ss->info.tls_size) {
      struct panfrost_bo *bo = panfrost_batch_get_scratchpad(
         batch, ss->info.tls_size, dev->thread_tls_alloc, dev->core_id_range);

      if (!bo)
         return 0;

      info.tls.ptr = bo->ptr.gpu;
   }

   if (info.wls.size) {
      unsigned size = pan_calc_total_wls_size(info.wls.size, info.wls.instances,
                                              dev->core_id_range);

      struct panfrost_bo *bo = panfrost_batch_get_shared_memory(batch, size, 1);

      if (!bo)
         return 0;

      info.wls.ptr = bo->ptr.gpu;
   }

   GENX(pan_emit_tls)(&info, t.cpu);
   return t.gpu;
}

#if PAN_ARCH <= 5
static uint64_t
panfrost_get_tex_desc(struct panfrost_batch *batch, mesa_shader_stage st,
                      struct panfrost_sampler_view *view)
{
   if (!view)
      return (uint64_t)0;

   struct pipe_sampler_view *pview = &view->base;
   struct panfrost_resource *rsrc = pan_resource(pview->texture);

   panfrost_batch_read_rsrc(batch, rsrc, st);
   panfrost_batch_add_bo(batch, view->state.bo, st);

   return view->state.gpu;
}
#endif

#if PAN_ARCH >= 6
static void panfrost_emit_null_texture(struct mali_texture_packed *out);
#endif

/* 把视图给出的缓冲上的二维图像换成字节布局。不能写进描述符时写一行原因并回
 * false：拒绝的前 8 条全写，之后每 256 条写一条。 */
static bool
panfrost_tex2d_from_buf_layout(const struct pipe_tex2d_from_buf *t,
                               const struct pipe_resource *buffer,
                               enum pipe_format format,
                               struct pan_tex2d_from_buf_layout *layout)
{
   const char *why = pan_tex2d_from_buf_layout_init(
      util_format_get_blocksize(format),
      pan_linear_or_tiled_row_align_req(PAN_ARCH, format, 0), buffer->width0,
      t->offset, t->row_stride, t->width, t->height, layout);

   if (!why)
      return true;

   static unsigned log_cnt = 0;

   if (++log_cnt <= 8 || (log_cnt % 256) == 0) {
      mesa_loge("panfrost: 2D image from buffer rejected (%s): buffer %p "
                "size %u B, format %s, offset %u px, row_stride %u px, "
                "width %u, height %u (line %u)",
                why, (void *)buffer, buffer->width0,
                util_format_short_name(format), t->offset, t->row_stride,
                t->width, t->height, log_cnt);
   }

   return false;
}

/* 为缓冲上的二维图像建一份线性、单级、单层的图像，供发射纹理描述符时当作普通
 * 二维纹理使用。image 与 plane 由调用方提供存储，只在发射期间有效。 */
static bool
panfrost_tex2d_from_buf_image(const struct pipe_tex2d_from_buf *t,
                              const struct panfrost_resource *buffer,
                              enum pipe_format format, struct pan_image *image,
                              struct pan_image_plane *plane)
{
   struct pan_tex2d_from_buf_layout layout;

   if (!panfrost_tex2d_from_buf_layout(t, &buffer->base, format, &layout))
      return false;

   *image = (struct pan_image){
      .props = {
         .modifier = DRM_FORMAT_MOD_LINEAR,
         .format = format,
         .extent_px = {
            .width = layout.width_px,
            .height = layout.height_px,
            .depth = 1,
         },
         .nr_samples = 1,
         .dim = MALI_TEXTURE_DIMENSION_2D,
         .nr_slices = 1,
         .array_size = 1,
      },
      .mod_handler = pan_mod_get_handler(PAN_ARCH, DRM_FORMAT_MOD_LINEAR),
   };
   memset(plane, 0, sizeof(*plane));
   image->planes[0] = plane;

   /* 行距取应用给的值，不按宽度重算：缓冲里的行就是按它排的。 */
   const struct pan_image_layout_constraints constraints = {
      .wsi_row_pitch_B = layout.row_stride_B,
   };

   if (!pan_image_layout_init(PAN_ARCH, image, 0, &constraints)) {
      mesa_loge("panfrost: 2D image from buffer rejected (layout init): "
                "buffer %p, format %s, row_stride %u B, width %u, height %u",
                (void *)&buffer->base, util_format_short_name(format),
                layout.row_stride_B, layout.width_px, layout.height_px);
      return false;
   }

   plane->base = buffer->plane.base + layout.offset_B;
   return true;
}

static void
panfrost_create_sampler_view_bo(struct panfrost_sampler_view *so,
                                struct pipe_context *pctx,
                                struct pipe_resource *texture)
{
   struct panfrost_device *device = pan_device(pctx->screen);
   struct panfrost_context *ctx = pan_context(pctx);
   struct panfrost_resource *prsrc = (struct panfrost_resource *)texture;
   enum pipe_format format = so->base.format;
   /* 描述符的地址取 plane.base（下面 texture_bo、缓冲视图的 base 与
    * panfrost_set_image_view_planes 的平面都从它来）。平铺资源没有普通 BO，
    * plane.base 是预留段起点，见 pan_gpu_va_only.h。 */
   assert(pan_rsrc_view_address_ok(prsrc->bo != NULL, prsrc->gpu_va_only,
                                   prsrc->plane.base));

   /* 资源采样下限取调用方传进来的资源（D3D 前端设
    * 的那个对象）。深度模板视图会在下面把 prsrc 换成单独模板或阴影资源，
    * 那两个镜像资源的 min_lod 是 0，下限在这里先取好——镜像与本体同一
    * 条 mip 链，视图空间的换算一致。 */
   float min_lod = prsrc->min_lod;

   bool is_shadow = false;
   /* Format to access the stencil/depth portion of a Z32_S8 texture */
   if (format == PIPE_FORMAT_X32_S8X24_UINT) {
      assert(prsrc->separate_stencil);
      texture = &prsrc->separate_stencil->base;
      prsrc = (struct panfrost_resource *)texture;
      format = texture->format;
   } else if (format == PIPE_FORMAT_Z32_FLOAT_S8X24_UINT) {
      format = PIPE_FORMAT_Z32_FLOAT;
   } else if (prsrc->shadow_image) {
      prsrc = prsrc->shadow_image;
      texture = &prsrc->base;
      format = texture->format;
      is_shadow = true;
   }

   so->texture_bo = prsrc->plane.base;
   so->texture_size = prsrc->plane.layout.data_size_B;
   so->modifier = prsrc->modifier;
   so->min_lod = min_lod;

   /* MSAA only supported for 2D textures */

   assert(texture->nr_samples <= 1 || so->base.target == PIPE_TEXTURE_2D ||
          so->base.target == PIPE_TEXTURE_2D_ARRAY);

   const enum pan_view_kind kind =
      pan_view_kind(so->base.target, so->base.is_tex2d_from_buf);

   /* 缓冲上的二维图像按二维纹理发射，资源目标给出的一维只属于纹素缓冲。 */
   enum mali_texture_dimension type =
      kind == PAN_VIEW_KIND_TEX2D_FROM_BUF
         ? MALI_TEXTURE_DIMENSION_2D
         : panfrost_translate_texture_dimension(so->base.target);

   if (kind == PAN_VIEW_KIND_BUFFER) {
#if PAN_ARCH >= 9
      struct pan_buffer_view bview = {
         .format = format,
         .width_el =
            MIN2(so->base.u.buf.size / util_format_get_blocksize(format),
                 pan_get_max_texel_buffer_elements(PAN_ARCH)),
         .base = prsrc->plane.base + so->base.u.buf.offset,
      };

      void *tex = &so->bifrost_buf_descriptor;
      GENX(pan_buffer_texture_emit)(&bview, tex);
#elif PAN_ARCH >= 6
      /* For Bifrost, we'll generate the Attribute Buffer Descriptor when
       * setting up attributes, so only store the base pointer at this point. */
      so->texel_buffer_base_ptr = prsrc->plane.base;
#else
      struct pan_buffer_view bview = {
         .format = format,
         .width_el =
            MIN2(so->base.u.buf.size / util_format_get_blocksize(format),
                 pan_get_max_texel_buffer_elements(PAN_ARCH)),
         .base = prsrc->plane.base + so->base.u.buf.offset,
      };

      const struct util_format_description *desc =
         util_format_description(format);
      if (desc->layout == UTIL_FORMAT_LAYOUT_ASTC) {
         bview.astc.narrow =
            so->base.astc_decode_format == PIPE_ASTC_DECODE_FORMAT_UNORM8;
         bview.astc.hdr = util_format_is_astc_hdr(format);
      }

      unsigned payload_size = pan_size(TEXTURE) + pan_size(SURFACE_WITH_STRIDE);

      struct panfrost_pool *pool = so->pool ?: &ctx->descs;
      struct pan_ptr payload =
         pan_pool_alloc_aligned(&pool->base, payload_size, 64);

      if (!payload.cpu) {
         mesa_loge("panfrost_create_sampler_view_bo failed");
         return;
      }

      so->state = panfrost_pool_take_ref(pool, payload.gpu);

      void *tex = payload.cpu;
      payload.cpu += pan_size(TEXTURE);
      payload.gpu += pan_size(TEXTURE);

      GENX(pan_buffer_texture_emit)(&bview, tex, &payload);
#endif
      return;
   }

   /* 缓冲上的二维图像只有一级一层，联合体里放的不是 u.tex，四个值都取 0。 */
   unsigned first_level = 0, last_level = 0;
   unsigned first_layer = 0, last_layer = 0;
   struct pan_image buf_image;
   struct pan_image_plane buf_plane;

   if (kind == PAN_VIEW_KIND_TEX2D_FROM_BUF) {
      if (!panfrost_tex2d_from_buf_image(&so->base.u.tex2d_from_buf, prsrc,
                                         format, &buf_image, &buf_plane)) {
         /* 不留上一份描述符的引用：重建时旧的那份已经放掉。 */
         memset(&so->state, 0, sizeof(so->state));
#if PAN_ARCH >= 6
         panfrost_emit_null_texture(&so->bifrost_tex_descriptor);
#endif
         return;
      }
   } else {
      first_level = so->base.u.tex.first_level;
      last_level = so->base.u.tex.last_level;
      first_layer = so->base.u.tex.first_layer;
      last_layer = so->base.u.tex.last_layer;
   }

   if (so->base.target == PIPE_TEXTURE_3D) {
      first_layer /= prsrc->image.props.extent_px.depth;
      last_layer /= prsrc->image.props.extent_px.depth;
      assert(!first_layer && !last_layer);
   }

   struct pan_image_view iview = {
      .format = format,
      .dim = type,
      .first_level = first_level,
      .last_level = last_level,
      .first_layer = first_layer,
      .last_layer = last_layer,
      .swizzle =
         {
            so->base.swizzle_r,
            so->base.swizzle_g,
            so->base.swizzle_b,
            so->base.swizzle_a,
         },
   };

   /* 资源的 MinLOD 是资源 mip 空间的绝对值，描述符
    * 的 Minimum LOD 是视图 mip 空间的——差掉视图第一级（pan_image_view
    * 的 min_lod）。负值（下限在本视图之外，视图不受影响）在换算里归 0，
    * 编码域的夹（越视图最后一级夹回）在 pan_sampled_texture_emit。 */
   iview.min_lod = pan_min_lod_view_space(min_lod, first_level);

#if PAN_ARCH >= 7
   /* v7+ doesn't have an _RRRR component order. */
   if (util_format_is_depth_or_stencil(format))
      GENX(pan_texture_swizzle_replicate_x)(&iview);
#endif
#if PAN_ARCH == 7
   /* v7 requires AFBC reswizzle */
   if (!util_format_is_depth_or_stencil(format) && !pan_format_is_yuv(format) &&
       pan_afbc_supports_format(PAN_ARCH, format))
      GENX(pan_texture_afbc_reswizzle)(&iview);
#endif

   if (kind == PAN_VIEW_KIND_TEX2D_FROM_BUF) {
      iview.planes[0] = (struct pan_image_plane_ref){
         .image = &buf_image,
         .plane_idx = 0,
      };
   } else {
      panfrost_set_image_view_planes(&iview, texture);
   }

   unsigned size = (PAN_ARCH <= 5 ? pan_size(TEXTURE) : 0) +
                   GENX(pan_texture_estimate_payload_size)(&iview);

   struct panfrost_pool *pool = so->pool ?: &ctx->descs;
   struct pan_ptr payload = pan_pool_alloc_aligned(&pool->base, size, 64);

   if (!payload.cpu) {
      mesa_loge("panfrost_create_sampler_view_bo failed");
      return;
   }

   so->state = panfrost_pool_take_ref(pool, payload.gpu);

   void *tex = (PAN_ARCH >= 6) ? &so->bifrost_tex_descriptor : payload.cpu;

   if (PAN_ARCH <= 5) {
      payload.cpu += pan_size(TEXTURE);
      payload.gpu += pan_size(TEXTURE);
   }

   const struct util_format_description *desc =
      util_format_description(format);

   if ((device->debug & PAN_DBG_YUV) && pan_format_is_yuv(format) &&
       !(is_shadow && panfrost_format_supports_mtk_tiled(format))) {
      if (desc->layout == UTIL_FORMAT_LAYOUT_SUBSAMPLED) {
         iview.swizzle[1] = PIPE_SWIZZLE_0;
         iview.swizzle[2] = PIPE_SWIZZLE_1;
      } else if (desc->layout == UTIL_FORMAT_LAYOUT_PLANAR2) {
         iview.swizzle[1] = PIPE_SWIZZLE_0;
         iview.swizzle[2] = PIPE_SWIZZLE_0;
      }
   }

   if (desc->layout == UTIL_FORMAT_LAYOUT_ASTC) {
      iview.astc.narrow =
         so->base.astc_decode_format == PIPE_ASTC_DECODE_FORMAT_UNORM8;
      iview.astc.hdr = util_format_is_astc_hdr(format);
   }

   GENX(pan_sampled_texture_emit)(&iview, tex, &payload);

#if PAN_ARCH >= 6
   /* 描述符写进了非零的 Minimum LOD 时记一行，供上板
    * 判断"入口调到了、描述符也写了"这一段走通。值与 pan_texture.c 写进描述符
    * 的是同一个纯函数的同一个入参（视图 mip 空间的视图级数取夹子域），13 位
    * 整数、8 位小数，按定点数的整数形式写出。资源写视图上的 pipe_resource
    * 指针（D3D 前端那边是同一个 panfrost 资源）。前 8 条全写，之后每 256 条
    * 一条：应用可以每帧改资源 MinLOD，重建的次数与改值次数同阶。 */
   {
      const unsigned levels = iview.last_level - iview.first_level + 1;
      const float desc_min_lod = pan_min_lod_descriptor(iview.min_lod, levels);

      if (desc_min_lod > 0.0f) {
         static unsigned log_cnt = 0;

         if (++log_cnt <= 8 || (log_cnt % 256) == 0) {
            mesa_logi("panfrost: texture descriptor Minimum LOD %g written as "
                      "%u (8 fractional bits) for resource %p, view first "
                      "level %u (line %u)",
                      desc_min_lod, (unsigned)(desc_min_lod * 256.0f + 0.5f),
                      (void *)so->base.texture, iview.first_level, log_cnt);
         }
      }
   }
#endif
}

static void
panfrost_update_sampler_view(struct panfrost_sampler_view *view,
                             struct pipe_context *pctx)
{
   struct panfrost_resource *rsrc = pan_resource(view->base.texture);
   if (view->texture_bo != rsrc->plane.base ||
       view->texture_size != rsrc->plane.layout.data_size_B ||
       view->modifier != rsrc->modifier ||
       view->min_lod != rsrc->min_lod) {
      /* min_lod 一档——D3D11 的 SetResourceMinLOD
       * 只改资源上的值，视图描述符是建时缓存的；这里比对原值（资源 mip
       * 空间，panfrost_create_sampler_view_bo 存进 so->min_lod），变了就
       * 重建描述符，让下一次绘制按新下限采样。 */
      panfrost_bo_unreference(view->state.bo);
      panfrost_create_sampler_view_bo(view, pctx, &rsrc->base);
   }
}

#if PAN_ARCH >= 6
static void
panfrost_emit_null_texture(struct mali_texture_packed *out)

{
   /* Annoyingly, an all zero texture descriptor is not valid and will raise
    * a DATA_INVALID_FAULT if you try to texture it, instead of returning
    * 0000s! Fill in with sometthing that will behave robustly.
    */
   pan_pack(out, TEXTURE, cfg) {
      cfg.dimension = MALI_TEXTURE_DIMENSION_2D;
      cfg.width = 1;
      cfg.height = 1;
      cfg.depth = 1;
      cfg.array_size = 1;
      cfg.format = MALI_PACK_FMT(CONSTANT, 0000, L);
#if PAN_ARCH <= 7
      cfg.texel_ordering = MALI_TEXTURE_LAYOUT_LINEAR;
#endif
   }
}
#endif

static uint64_t
panfrost_emit_texture_descriptors(struct panfrost_batch *batch,
                                  mesa_shader_stage stage)
{
   struct panfrost_context *ctx = batch->ctx;

   unsigned actual_count = ctx->sampler_view_count[stage];
   unsigned needed_count = ctx->prog[stage]->info.texture_count;
   unsigned alloc_count = MAX2(actual_count, needed_count);

   if (!alloc_count)
      return 0;

#if PAN_ARCH >= 6
   struct pan_ptr T =
      pan_pool_alloc_desc_array(&batch->pool.base, alloc_count, TEXTURE);

   if (!T.cpu)
      return 0;

   struct mali_texture_packed *out = (struct mali_texture_packed *)T.cpu;

   for (int i = 0; i < actual_count; ++i) {
      struct panfrost_sampler_view *view = ctx->sampler_views[stage][i];

      if (!view) {
         panfrost_emit_null_texture(&out[i]);
         continue;
      }

      struct pipe_sampler_view *pview = &view->base;
      struct panfrost_resource *rsrc = pan_resource(pview->texture);

      panfrost_update_sampler_view(view, &ctx->base);

#if PAN_ARCH < 9
      if (pan_view_kind(pview->target, pview->is_tex2d_from_buf) ==
          PAN_VIEW_KIND_BUFFER)
         /* Texel buffers will be emitted as attributes */
         panfrost_emit_null_texture(&out[i]);
      else
         out[i] = view->bifrost_tex_descriptor;
#else
      out[i] = view->bifrost_tex_descriptor;
#endif

      panfrost_batch_read_rsrc(batch, rsrc, stage);
      panfrost_batch_add_bo(batch, view->state.bo, stage);
   }

   for (int i = actual_count; i < needed_count; ++i)
      panfrost_emit_null_texture(&out[i]);

   return T.gpu;
#else
   uint64_t trampolines[PIPE_MAX_SHADER_SAMPLER_VIEWS];

   for (int i = 0; i < actual_count; ++i) {
      struct panfrost_sampler_view *view = ctx->sampler_views[stage][i];

      if (!view) {
         trampolines[i] = 0;
         continue;
      }

      panfrost_update_sampler_view(view, &ctx->base);

      trampolines[i] = panfrost_get_tex_desc(batch, stage, view);
   }

   for (int i = actual_count; i < needed_count; ++i)
      trampolines[i] = 0;

   return pan_pool_upload_aligned(&batch->pool.base, trampolines,
                                  sizeof(uint64_t) * alloc_count,
                                  sizeof(uint64_t));
#endif
}

static uint64_t
panfrost_upload_wa_sampler(struct panfrost_batch *batch)
{
   struct pan_ptr T = pan_pool_alloc_desc(&batch->pool.base, SAMPLER);
   pan_cast_and_pack(T.cpu, SAMPLER, cfg)
      ;
   return T.gpu;
}

static uint64_t
panfrost_emit_sampler_descriptors(struct panfrost_batch *batch,
                                  mesa_shader_stage stage)
{
   struct panfrost_context *ctx = batch->ctx;

   /* We always need at least 1 sampler for txf to work */
   if (!ctx->sampler_count[stage])
      return panfrost_upload_wa_sampler(batch);

   struct pan_ptr T = pan_pool_alloc_desc_array(
      &batch->pool.base, ctx->sampler_count[stage], SAMPLER);

   if (!T.cpu)
      return 0;

   struct mali_sampler_packed *out = (struct mali_sampler_packed *)T.cpu;

   for (unsigned i = 0; i < ctx->sampler_count[stage]; ++i) {
      struct panfrost_sampler_state *st = ctx->samplers[stage][i];

      out[i] = st ? st->hw : (struct mali_sampler_packed){0};
   }

   return T.gpu;
}

#if PAN_ARCH <= 7
/* Packs all image attribute descs and attribute buffer descs.
 * `first_image_buf_index` must be the index of the first image attribute buffer
 * descriptor.
 */
static void
emit_image_attribs(struct panfrost_context *ctx, mesa_shader_stage shader,
                   struct mali_attribute_packed *attribs, uint64_t image_mask,
                   unsigned first_image_buf_index)
{
   unsigned last_bit = pan_image_desc_count(image_mask);

   for (unsigned i = 0; i < last_bit; ++i) {
      enum pipe_format format = ctx->images[shader][i].format;

      pan_pack(attribs + i, ATTRIBUTE, cfg) {
         /* Continuation record means 2 buffers per image */
         cfg.buffer_index = first_image_buf_index + (i * 2);
         cfg.offset_enable = (PAN_ARCH <= 5);
         cfg.format = GENX(pan_format_from_pipe_format)(format)->hw;
      }
   }
}

#if PAN_ARCH >= 6
static void
emit_texbuf_attribs(struct panfrost_context *ctx, mesa_shader_stage shader,
                    struct mali_attribute_packed *attribs,
                    unsigned first_texel_buf_index)
{
   unsigned last_bit = BITSET_LAST_BIT(ctx->texture_buffer[shader].mask);

   for (unsigned i = 0; i < last_bit; ++i) {
      if (BITSET_TEST(ctx->texture_buffer[shader].mask, i)) {
         struct panfrost_sampler_view *view = ctx->sampler_views[shader][i];
         assert(view);

         enum pipe_format format = view->base.format;
         pan_pack(attribs + i, ATTRIBUTE, cfg) {
            cfg.buffer_index = first_texel_buf_index + i;
            cfg.offset_enable = false;
            cfg.format = GENX(pan_format_from_pipe_format)(format)->hw;
         }
      } else {
         pan_pack(attribs + i, ATTRIBUTE, cfg)
            cfg.format = MALI_PACK_FMT(CONSTANT, 0000, L);
      }
   }
}
#endif

static enum mali_attribute_type
pan_modifier_to_attr_type(uint64_t modifier)
{
   switch (modifier) {
   case DRM_FORMAT_MOD_LINEAR:
      return MALI_ATTRIBUTE_TYPE_3D_LINEAR;
   case DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED:
      return MALI_ATTRIBUTE_TYPE_3D_INTERLEAVED;
   default:
      UNREACHABLE("Invalid modifier for attribute record");
   }
}

static void
emit_image_bufs(struct panfrost_batch *batch, mesa_shader_stage shader,
                struct mali_attribute_buffer_packed *bufs, uint64_t image_mask)
{
   struct panfrost_context *ctx = batch->ctx;
   unsigned last_bit = pan_image_desc_count(image_mask);

   for (unsigned i = 0; i < last_bit; ++i) {
      struct pipe_image_view *image = &ctx->images[shader][i];

      /* 槽号按 64 位测试。大于等于 32 的槽在 32 位左移里没有对应的位。 */
      if (!pan_image_slot_bound(ctx->image_mask[shader], i) ||
          !(image->shader_access & PIPE_IMAGE_ACCESS_READ_WRITE)) {
         /* Unused image bindings */
         pan_pack(bufs + (i * 2), ATTRIBUTE_BUFFER, cfg)
            ;
         pan_pack(bufs + (i * 2) + 1, ATTRIBUTE_BUFFER, cfg)
            ;
         continue;
      }

      struct panfrost_resource *rsrc = pan_resource(image->resource);

      bool is_msaa = image->resource->nr_samples > 1;

      bool is_3d = rsrc->base.target == PIPE_TEXTURE_3D;
      const enum pan_view_kind kind =
         pan_view_kind(rsrc->base.target,
                       image->access & PIPE_IMAGE_ACCESS_TEX2D_FROM_BUFFER);
      bool is_buffer = kind == PAN_VIEW_KIND_BUFFER;

      if (kind == PAN_VIEW_KIND_TEX2D_FROM_BUF) {
         /* 缓冲上的二维图像：按线性的单层二维图像写两条记录，位置与行距取视图
          * 给的值。不能写时留空记录，与没绑图像的槽相同。 */
         struct pan_tex2d_from_buf_layout layout;

         if (!panfrost_tex2d_from_buf_layout(&image->u.tex2d_from_buf,
                                             &rsrc->base, image->format,
                                             &layout)) {
            pan_pack(bufs + (i * 2), ATTRIBUTE_BUFFER, cfg)
               ;
            pan_pack(bufs + (i * 2) + 1, ATTRIBUTE_BUFFER, cfg)
               ;
            continue;
         }

         panfrost_track_image_access(batch, shader, image);

         pan_pack(bufs + (i * 2), ATTRIBUTE_BUFFER, cfg) {
            cfg.type = pan_modifier_to_attr_type(DRM_FORMAT_MOD_LINEAR);
            cfg.pointer = rsrc->plane.base + layout.offset_B;
            cfg.stride = util_format_get_blocksize(image->format);
            cfg.size = layout.size_B;
         }

         pan_cast_and_pack(&bufs[(i * 2) + 1],
                           ATTRIBUTE_BUFFER_CONTINUATION_3D, cfg) {
            cfg.s_dimension = layout.width_px;
            cfg.t_dimension = layout.height_px;
            cfg.r_dimension = 1;
            cfg.row_stride = layout.row_stride_B;
         }
         continue;
      }

      unsigned offset;

      if (is_buffer) {
         offset = image->u.buf.offset;
      } else {
         const struct pan_image_layout *layout = &rsrc->plane.layout;
         const struct pan_image_slice_layout *slayout =
            &layout->slices[image->u.tex.level];

         offset = slayout->offset_B +
                  (image->u.tex.first_layer *
                   (is_3d || is_msaa ? slayout->tiled_or_linear.surface_stride_B
                                     : layout->array_stride_B));
      }

      panfrost_track_image_access(batch, shader, image);

#if PAN_ARCH >= 6
      if (is_buffer) {
         pan_pack(bufs + (i * 2), ATTRIBUTE_BUFFER, cfg) {
            cfg.type = MALI_ATTRIBUTE_TYPE_1D;
            cfg.pointer = rsrc->plane.base + offset;
            cfg.stride = util_format_get_blocksize(image->format);
            cfg.size = rsrc->base.width0;
         }
         continue;
      }
#endif

      pan_pack(bufs + (i * 2), ATTRIBUTE_BUFFER, cfg) {
         cfg.type = pan_modifier_to_attr_type(rsrc->image.props.modifier);
         cfg.pointer = rsrc->plane.base + offset;
         cfg.stride = util_format_get_blocksize(image->format);
         cfg.size = pan_image_mip_level_size(
            &rsrc->image, pan_resource_plane_index(rsrc),
            is_buffer ? 0 : image->u.tex.level);
      }

#if PAN_ARCH <= 5
      if (is_buffer) {
         pan_cast_and_pack(&bufs[(i * 2) + 1], ATTRIBUTE_BUFFER_CONTINUATION_3D,
                           cfg) {
            cfg.s_dimension =
               rsrc->base.width0 / util_format_get_blocksize(image->format);
            cfg.t_dimension = cfg.r_dimension = 1;
         }

         continue;
      }
#endif

      pan_cast_and_pack(&bufs[(i * 2) + 1], ATTRIBUTE_BUFFER_CONTINUATION_3D,
                        cfg) {
         unsigned level = image->u.tex.level;
         unsigned samples = rsrc->image.props.nr_samples;
         unsigned slice_stride = is_3d ? rsrc->plane.layout.slices[level]
                                            .tiled_or_linear.surface_stride_B
                                       : rsrc->plane.layout.array_stride_B;

         cfg.s_dimension = u_minify(rsrc->base.width0, level);
         cfg.t_dimension = u_minify(rsrc->base.height0, level);
         cfg.r_dimension =
            is_3d ? u_minify(rsrc->image.props.extent_px.depth, level)
                  : (image->u.tex.last_layer - image->u.tex.first_layer + 1);

         cfg.row_stride =
            rsrc->plane.layout.slices[level].tiled_or_linear.row_stride_B;
         if (cfg.r_dimension > 1)
            cfg.slice_stride = slice_stride;

         if (is_msaa) {
            if (cfg.r_dimension == 1) {
               /* regular multisampled images get the sample index in
                  the R dimension */
               cfg.r_dimension = samples;
               cfg.slice_stride = slice_stride / samples;
            } else {
               /* multisampled image arrays are emulated by making the
                  image "samples" times higher than the original image,
                  and fixing up the T coordinate by the sample number
                  to address the correct sample (on bifrost) */
               cfg.t_dimension *= samples;
            }
         }
      }
   }
}

#if PAN_ARCH >= 6
static void
emit_texbuf_bufs(struct panfrost_context *ctx, mesa_shader_stage shader,
                 struct mali_attribute_buffer_packed *bufs)
{
   unsigned i;
   BITSET_FOREACH_SET(i, ctx->texture_buffer[shader].mask,
                      PIPE_MAX_SHADER_SAMPLER_VIEWS) {
      struct panfrost_sampler_view *view = ctx->sampler_views[shader][i];
      assert(view);
      struct pipe_sampler_view *pview = &view->base;

      pan_pack(bufs + i, ATTRIBUTE_BUFFER, cfg) {
         cfg.type = MALI_ATTRIBUTE_TYPE_1D;
         cfg.pointer = view->texel_buffer_base_ptr + pview->u.buf.offset;
         cfg.stride = util_format_get_blocksize(pview->format);
         cfg.size = pview->u.buf.size;
      }
   }
}
#endif

static uint64_t
panfrost_emit_image_texbuf_attribs(struct panfrost_batch *batch,
                                   uint64_t *buffers, mesa_shader_stage type)
{
   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_compiled_shader *shader = ctx->prog[type];

   if (!shader->info.attribute_count) {
      *buffers = 0;
      return 0;
   }

#if PAN_ARCH >= 6
   /* For Bifrost, we can only output images if they are used in the shader to
    * ensure the offset for texel buffers is correct. Therefore, we check the
    * mask here and ensure we emit attribs if the shader changes. */
   uint64_t image_mask = ctx->image_mask[type] & shader->info.images_used;
   unsigned texbuf_count = BITSET_LAST_BIT(ctx->texture_buffer[type].mask);
#else
   uint64_t image_mask = ctx->image_mask[type];
   unsigned texbuf_count = 0;
#endif
   unsigned image_count = pan_image_desc_count(image_mask);
   /* Images always need a MALI_ATTRIBUTE_BUFFER_CONTINUATION_3D, so we need to
    * use two buffers per image. */
   unsigned buf_count =
      (image_count * 2) + texbuf_count + (PAN_ARCH >= 6 ? 1 : 0);
   unsigned bound_attrib_count = image_count + texbuf_count;
   unsigned attrib_array_size =
      MAX2(shader->info.attribute_count, bound_attrib_count);

   struct pan_ptr bufs =
      pan_pool_alloc_desc_array(&batch->pool.base, buf_count, ATTRIBUTE_BUFFER);

   struct pan_ptr attribs = pan_pool_alloc_desc_array(
      &batch->pool.base, attrib_array_size, ATTRIBUTE);

   emit_image_attribs(ctx, type, attribs.cpu, image_mask, 0);
   emit_image_bufs(batch, type, bufs.cpu, image_mask);

#if PAN_ARCH >= 6
   struct mali_attribute_packed *attr_array = attribs.cpu;
   struct mali_attribute_buffer_packed *attrib_bufs = bufs.cpu;
   /* Texel buffers come after the images, which require two buffers per image. */
   unsigned image_buf_offset = image_count * 2;
   emit_texbuf_attribs(ctx, type, attr_array + image_count, image_buf_offset);
   emit_texbuf_bufs(ctx, type, attrib_bufs + image_buf_offset);

   /* We need an empty attrib buf to stop the prefetching on Bifrost */
   pan_pack(&attrib_bufs[buf_count - 1], ATTRIBUTE_BUFFER, cfg)
      ;

   /* Ensure any shader read attributes that are not bound behave properly */
   for (unsigned i = bound_attrib_count; i < attrib_array_size; ++i) {
      pan_pack(&attr_array[i], ATTRIBUTE, cfg)
         cfg.format = MALI_PACK_FMT(CONSTANT, 0000, L);
   }
#endif

   *buffers = bufs.gpu;
   return attribs.gpu;
}

static uint64_t
panfrost_emit_vertex_data(struct panfrost_batch *batch, uint64_t *buffers)
{
   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_vertex_state *so = ctx->vertex;
   struct panfrost_compiled_shader *vs = ctx->prog[MESA_SHADER_VERTEX];
   bool instanced = ctx->instance_count > 1;

   unsigned nr_texbuf;
#if PAN_ARCH >= 6
   /* For Bifrost, we can only output images if they are used in the shader to
    * ensure the offset for texel buffers is correct. Therefore, we check the
    * mask here and ensure we emit attribs if the shader changes. */
   uint64_t image_mask =
      ctx->image_mask[MESA_SHADER_VERTEX] & vs->info.images_used;
   nr_texbuf = BITSET_LAST_BIT(ctx->texture_buffer[MESA_SHADER_VERTEX].mask);
#else
   uint64_t image_mask = ctx->image_mask[MESA_SHADER_VERTEX];
   nr_texbuf = 0;
#endif
   unsigned nr_images = pan_image_desc_count(image_mask);

   /* Worst case: everything is NPOT, which is only possible if instancing
    * is enabled. Otherwise single record is guaranteed. */
   unsigned attrib_bufs =
      instanced ? so->nr_bufs * 2 : ALIGN_POT(so->nr_bufs, 2);
   /* Images always use two buffer descriptors. */
   unsigned nr_bufs =
      attrib_bufs + (nr_images * 2) + nr_texbuf + (PAN_ARCH >= 6 ? 1 : 0);

   unsigned bound_attrib_count = so->num_elements + nr_images + nr_texbuf;
   unsigned attrib_array_size =
      MAX2(vs->info.attribute_count, bound_attrib_count);

   struct panfrost_compiled_shader *xfb =
      ctx->uncompiled[MESA_SHADER_VERTEX]->xfb;

   if (xfb)
      attrib_array_size = MAX2(attrib_array_size, xfb->info.attribute_count);

#if PAN_ARCH <= 5
   /* Midgard needs vertexid/instanceid handled specially */
   bool special_vbufs = attrib_array_size >= PAN_VERTEX_ID;

   if (special_vbufs)
      nr_bufs += 2;
#endif

   if (!nr_bufs) {
      *buffers = 0;
      return 0;
   }

   struct pan_ptr S =
      pan_pool_alloc_desc_array(&batch->pool.base, nr_bufs, ATTRIBUTE_BUFFER);
   struct pan_ptr T = pan_pool_alloc_desc_array(&batch->pool.base,
                                                attrib_array_size, ATTRIBUTE);

   struct mali_attribute_buffer_packed *bufs =
      (struct mali_attribute_buffer_packed *)S.cpu;

   struct mali_attribute_packed *out = (struct mali_attribute_packed *)T.cpu;

   unsigned attrib_to_buffer[PIPE_MAX_ATTRIBS] = {0};
   unsigned k = 0;

   for (unsigned i = 0; i < so->nr_bufs; ++i) {
      unsigned vbi = so->buffers[i].vbi;
      unsigned divisor = so->buffers[i].divisor;
      attrib_to_buffer[i] = k;

      if (!(ctx->vb_mask & (1 << vbi)))
         continue;

      struct pipe_vertex_buffer *buf = &ctx->vertex_buffers[vbi];
      struct panfrost_resource *rsrc;

      rsrc = pan_resource(buf->buffer.resource);
      if (!rsrc)
         continue;

      panfrost_batch_read_rsrc(batch, rsrc, MESA_SHADER_VERTEX);

      /* Mask off lower bits, see offset fixup below */
      uint64_t raw_addr = rsrc->plane.base + buf->buffer_offset;
      uint64_t addr = raw_addr & ~63;

      /* Since we advanced the base pointer, we shrink the buffer
       * size, but add the offset we subtracted. 绑定偏移越界时夹到 0（道理同
       * panfrost_emit_vertex_buffers，见 pan_vb_range.h）：按 unsigned 直接减
       * 会回绕成接近 4 GiB 的大小，越界取数就落到缓冲之外。 */
      unsigned size = pan_vb_desc_size(
         (uint64_t)rsrc->base.width0 + (raw_addr - addr), buf->buffer_offset);

      /* When there is a divisor, the hardware-level divisor is
       * the product of the instance divisor and the padded count */
      unsigned stride = so->strides[vbi];
      unsigned hw_divisor = ctx->padded_count * divisor;

      if (ctx->instance_count <= 1) {
         /* Per-instance would be every attribute equal */
         if (divisor)
            stride = 0;

         pan_pack(bufs + k, ATTRIBUTE_BUFFER, cfg) {
            cfg.pointer = addr;
            cfg.stride = stride;
            cfg.size = size;
         }
      } else if (!divisor) {
         pan_pack(bufs + k, ATTRIBUTE_BUFFER, cfg) {
            cfg.type = MALI_ATTRIBUTE_TYPE_1D_MODULUS;
            cfg.pointer = addr;
            cfg.stride = stride;
            cfg.size = size;
            cfg.divisor = ctx->padded_count;
         }
      } else if (util_is_power_of_two_or_zero(hw_divisor)) {
         pan_pack(bufs + k, ATTRIBUTE_BUFFER, cfg) {
            cfg.type = MALI_ATTRIBUTE_TYPE_1D_POT_DIVISOR;
            cfg.pointer = addr;
            cfg.stride = stride;
            cfg.size = size;
            cfg.divisor_r = __builtin_ctz(hw_divisor);
         }

      } else {
         unsigned divisor_r = 0, divisor_e = 0;

         unsigned divisor_d =
            pan_compute_npot_divisor(hw_divisor, &divisor_r, &divisor_e);

         /* Records with continuations must be aligned */
         k = ALIGN_POT(k, 2);
         attrib_to_buffer[i] = k;

         pan_pack(bufs + k, ATTRIBUTE_BUFFER, cfg) {
            cfg.type = MALI_ATTRIBUTE_TYPE_1D_NPOT_DIVISOR;
            cfg.pointer = addr;
            cfg.stride = stride;
            cfg.size = size;

            cfg.divisor_r = divisor_r;
            cfg.divisor_e = divisor_e;
         }

         pan_cast_and_pack(&bufs[k + 1], ATTRIBUTE_BUFFER_CONTINUATION_NPOT,
                           cfg) {
            cfg.divisor_numerator = divisor_d;
            cfg.divisor = divisor;
         }

         ++k;
      }

      ++k;
   }

#if PAN_ARCH <= 5
   /* Add special gl_VertexID/gl_InstanceID buffers */
   if (special_vbufs) {
      pan_vertex_id(ctx->padded_count,
                    (struct mali_attribute_vertex_id_packed *)&bufs[k],
                    ctx->instance_count > 1);

      pan_pack(out + PAN_VERTEX_ID, ATTRIBUTE, cfg) {
         cfg.buffer_index = k++;
         cfg.format = so->formats[PAN_VERTEX_ID];
      }

      pan_instance_id(ctx->padded_count,
                      (struct mali_attribute_instance_id_packed *)&bufs[k],
                      ctx->instance_count > 1);

      pan_pack(out + PAN_INSTANCE_ID, ATTRIBUTE, cfg) {
         cfg.buffer_index = k++;
         cfg.format = so->formats[PAN_INSTANCE_ID];
      }
   }
#endif

   if (nr_images) {
      k = ALIGN_POT(k, 2);
      emit_image_attribs(ctx, MESA_SHADER_VERTEX, out + so->num_elements,
                         image_mask, k);
      emit_image_bufs(batch, MESA_SHADER_VERTEX, bufs + k, image_mask);
      k += (nr_images * 2);
   }

#if PAN_ARCH >= 6
   if (nr_texbuf) {
      emit_texbuf_attribs(ctx, MESA_SHADER_VERTEX,
                          out + so->num_elements + nr_images, k);
      emit_texbuf_bufs(ctx, MESA_SHADER_VERTEX, bufs + k);
      k += nr_texbuf;
   }

   /* We need an empty attrib buf to stop the prefetching on Bifrost */
   pan_pack(&bufs[k], ATTRIBUTE_BUFFER, cfg)
      ;

   /* Ensure any shader read attributes that are not bound behave properly */
   for (unsigned i = bound_attrib_count; i < attrib_array_size; ++i) {
      pan_pack(out + i, ATTRIBUTE, cfg)
         cfg.format = MALI_PACK_FMT(CONSTANT, 0000, L);
   }
#endif

   /* Attribute addresses require 64-byte alignment, so let:
    *
    *      base' = base & ~63 = base - (base & 63)
    *      offset' = offset + (base & 63)
    *
    * Since base' + offset' = base + offset, these are equivalent
    * addressing modes and now base is 64 aligned.
    */

   /* While these are usually equal, they are not required to be. In some
    * cases, u_blitter passes too high a value for num_elements.
    */
   assert(vs->info.attributes_read_count <= so->num_elements);

   for (unsigned i = 0; i < vs->info.attributes_read_count; ++i) {
      unsigned vbi = so->pipe[i].vertex_buffer_index;
      struct pipe_vertex_buffer *buf = &ctx->vertex_buffers[vbi];

      /* BOs are aligned; just fixup for buffer_offset */
      signed src_offset = so->pipe[i].src_offset;
      src_offset += (buf->buffer_offset & 63);

      /* Base instance offset */
      if (ctx->base_instance && so->pipe[i].instance_divisor) {
         src_offset += (ctx->base_instance * so->pipe[i].src_stride) /
                       so->pipe[i].instance_divisor;
      }

      /* Also, somewhat obscurely per-instance data needs to be
       * offset in response to a delayed start in an indexed draw */

      if (so->pipe[i].instance_divisor && ctx->instance_count > 1)
         src_offset -= so->pipe[i].src_stride * ctx->offset_start;

      pan_pack(out + i, ATTRIBUTE, cfg) {
         cfg.buffer_index = attrib_to_buffer[so->element_buffer[i]];
         cfg.format = so->formats[i];
         cfg.offset = src_offset;
      }
   }

   *buffers = S.gpu;
   return T.gpu;
}

static uint64_t
panfrost_emit_varyings(struct panfrost_batch *batch,
                       struct mali_attribute_buffer_packed *slot,
                       unsigned stride, unsigned count)
{
   unsigned size = stride * count;
   uint64_t ptr =
      pan_pool_alloc_aligned(&batch->invisible_pool.base, size, 64).gpu;

   pan_pack(slot, ATTRIBUTE_BUFFER, cfg) {
      cfg.stride = stride;
      cfg.size = size;
      cfg.pointer = ptr;
   }

   return ptr;
}

/* Given a varying, figure out which index it corresponds to */

static inline unsigned
pan_varying_index(unsigned present, enum pan_special_varying v)
{
   return util_bitcount(present & BITFIELD_MASK(v));
}

/* Determines which varying buffers are required */

static inline unsigned
pan_varying_present(const struct panfrost_device *dev,
                    struct pan_shader_info *producer,
                    struct pan_shader_info *consumer, uint16_t point_coord_mask)
{
   /* At the moment we always emit general and position buffers. Not
    * strictly necessary but usually harmless */

   unsigned present =
      BITFIELD_BIT(PAN_VARY_GENERAL) | BITFIELD_BIT(PAN_VARY_POSITION);

   /* Enable special buffers by the shader info */

   if (producer->vs.writes_point_size)
      present |= BITFIELD_BIT(PAN_VARY_PSIZ);

#if PAN_ARCH <= 5
   /* On Midgard, these exist as real varyings. Later architectures use
    * LD_VAR_SPECIAL reads instead. */

   if (consumer->fs.reads_point_coord)
      present |= BITFIELD_BIT(PAN_VARY_PNTCOORD);

   if (consumer->fs.reads_face)
      present |= BITFIELD_BIT(PAN_VARY_FACE);

   if (consumer->fs.reads_frag_coord)
      present |= BITFIELD_BIT(PAN_VARY_FRAGCOORD);

   /* Also, if we have a point sprite, we need a point coord buffer */

   for (unsigned i = 0; i < consumer->varyings.input_count; i++) {
      gl_varying_slot loc = consumer->varyings.input[i].location;

      if (util_varying_is_point_coord(loc, point_coord_mask))
         present |= BITFIELD_BIT(PAN_VARY_PNTCOORD);
   }
#endif

   return present;
}

/* Emitters for varying records */

static void
pan_emit_vary(const struct panfrost_device *dev,
              struct mali_attribute_packed *out, unsigned buffer_index,
              mali_pixel_format format, unsigned offset)
{
   pan_pack(out, ATTRIBUTE, cfg) {
      cfg.buffer_index = buffer_index;
      cfg.offset_enable = (PAN_ARCH <= 5);
      cfg.format = format;
      cfg.offset = offset;
   }
}

/* Special records */

/* clang-format off */
static const struct {
   unsigned components;
   enum mali_format format;
} pan_varying_formats[PAN_VARY_MAX] = {
   [PAN_VARY_POSITION]  = { 4, MALI_SNAP_4   },
   [PAN_VARY_PSIZ]      = { 1, MALI_R16F     },
   [PAN_VARY_PNTCOORD]  = { 4, MALI_RGBA32F  },
   [PAN_VARY_FACE]      = { 1, MALI_R32I     },
   [PAN_VARY_FRAGCOORD] = { 4, MALI_RGBA32F  },
};
/* clang-format on */

static mali_pixel_format
pan_special_format(const struct panfrost_device *dev,
                   enum pan_special_varying buf)
{
   assert(buf < PAN_VARY_MAX);
   mali_pixel_format format = (pan_varying_formats[buf].format << 12);

#if PAN_ARCH <= 6
   unsigned nr = pan_varying_formats[buf].components;
   format |= pan_get_default_swizzle(nr);
#endif

   return format;
}

static void
pan_emit_vary_special(const struct panfrost_device *dev,
                      struct mali_attribute_packed *out, unsigned present,
                      enum pan_special_varying buf)
{
   pan_emit_vary(dev, out, pan_varying_index(present, buf),
                 pan_special_format(dev, buf), 0);
}

/* Negative indicates a varying is not found */

static signed
pan_find_vary(const struct pan_shader_varying *vary, unsigned vary_count,
              unsigned loc)
{
   for (unsigned i = 0; i < vary_count; ++i) {
      if (vary[i].location == loc)
         return i;
   }

   return -1;
}

/* Assign varying locations for the general buffer. Returns the calculated
 * per-vertex stride, and outputs offsets into the passed array. Negative
 * offset indicates a varying is not used. */

static unsigned
pan_assign_varyings(const struct panfrost_device *dev,
                    struct pan_shader_info *producer,
                    struct pan_shader_info *consumer, signed *offsets)
{
   unsigned producer_count = producer->varyings.output_count;
   unsigned consumer_count = consumer->varyings.input_count;

   const struct pan_shader_varying *producer_vars = producer->varyings.output;
   const struct pan_shader_varying *consumer_vars = consumer->varyings.input;

   unsigned stride = 0;

   for (unsigned i = 0; i < producer_count; ++i) {
      signed loc = pan_find_vary(consumer_vars, consumer_count,
                                 producer_vars[i].location);
      enum pipe_format format =
         loc >= 0 ? consumer_vars[loc].format : PIPE_FORMAT_NONE;

      if (format != PIPE_FORMAT_NONE) {
         offsets[i] = stride;
         stride += util_format_get_blocksize(format);
      } else {
         offsets[i] = -1;
      }
   }

   return stride;
}

/* Emitter for a single varying (attribute) descriptor */

static void
panfrost_emit_varying(const struct panfrost_device *dev,
                      struct mali_attribute_packed *out,
                      const struct pan_shader_varying varying,
                      enum pipe_format pipe_format, unsigned present,
                      uint16_t point_sprite_mask, signed offset,
                      enum pan_special_varying pos_varying)
{
   /* Note: varying.format != pipe_format in some obscure cases due to a
    * limitation of the NIR linker. This should be fixed in the future to
    * eliminate the additional lookups. See:
    * dEQP-GLES3.functional.shaders.conditionals.if.sequence_statements_vertex
    */
   gl_varying_slot loc = varying.location;
   mali_pixel_format format =
      GENX(pan_format_from_pipe_format)(pipe_format)->hw;

   if (util_varying_is_point_coord(loc, point_sprite_mask)) {
      pan_emit_vary_special(dev, out, present, PAN_VARY_PNTCOORD);
   } else if (loc == VARYING_SLOT_POS) {
      pan_emit_vary_special(dev, out, present, pos_varying);
   } else if (loc == VARYING_SLOT_PSIZ) {
      pan_emit_vary_special(dev, out, present, PAN_VARY_PSIZ);
   } else if (loc == VARYING_SLOT_FACE) {
      pan_emit_vary_special(dev, out, present, PAN_VARY_FACE);
   } else if (offset < 0) {
      pan_emit_vary(dev, out, 0, (MALI_CONSTANT << 12), 0);
   } else {
      STATIC_ASSERT(PAN_VARY_GENERAL == 0);
      pan_emit_vary(dev, out, 0, format, offset);
   }
}

/* Links varyings and uploads ATTRIBUTE descriptors. Can execute at link time,
 * rather than draw time (under good conditions). */

static void
panfrost_emit_varying_descs(struct panfrost_pool *pool,
                            struct panfrost_compiled_shader *producer,
                            struct panfrost_compiled_shader *consumer,
                            uint16_t point_coord_mask, struct pan_linkage *out)
{
   struct panfrost_device *dev = pool->dev;
   unsigned producer_count = producer->info.varyings.output_count;
   unsigned consumer_count = consumer->info.varyings.input_count;

   /* Offsets within the general varying buffer, indexed by location */
   signed offsets[PAN_MAX_VARYINGS];
   assert(producer_count <= ARRAY_SIZE(offsets));
   assert(consumer_count <= ARRAY_SIZE(offsets));

   /* Allocate enough descriptors for both shader stages */
   struct pan_ptr T = pan_pool_alloc_desc_array(
      &pool->base, producer_count + consumer_count, ATTRIBUTE);

   /* Take a reference if we're being put on the CSO */
   if (!pool->owned) {
      out->bo = pool->transient_bo;
      panfrost_bo_reference(out->bo);
   }

   struct mali_attribute_packed *descs = T.cpu;
   out->producer = producer_count ? T.gpu : 0;
   out->consumer =
      consumer_count ? T.gpu + (pan_size(ATTRIBUTE) * producer_count) : 0;

   /* Lay out the varyings. Must use producer to lay out, in order to
    * respect transform feedback precisions. */
   out->present = pan_varying_present(dev, &producer->info, &consumer->info,
                                      point_coord_mask);

   out->stride =
      pan_assign_varyings(dev, &producer->info, &consumer->info, offsets);

   for (unsigned i = 0; i < producer_count; ++i) {
      signed j = pan_find_vary(consumer->info.varyings.input,
                               consumer->info.varyings.input_count,
                               producer->info.varyings.output[i].location);

      enum pipe_format format = (j >= 0)
                                   ? consumer->info.varyings.input[j].format
                                   : producer->info.varyings.output[i].format;

      panfrost_emit_varying(dev, descs + i, producer->info.varyings.output[i],
                            format, out->present, 0, offsets[i],
                            PAN_VARY_POSITION);
   }

   for (unsigned i = 0; i < consumer_count; ++i) {
      signed j = pan_find_vary(producer->info.varyings.output,
                               producer->info.varyings.output_count,
                               consumer->info.varyings.input[i].location);

      signed offset = (j >= 0) ? offsets[j] : -1;

      panfrost_emit_varying(
         dev, descs + producer_count + i, consumer->info.varyings.input[i],
         consumer->info.varyings.input[i].format, out->present,
         point_coord_mask, offset, PAN_VARY_FRAGCOORD);
   }
}

#if PAN_ARCH <= 5
static void
pan_emit_special_input(struct mali_attribute_buffer_packed *out,
                       unsigned present, enum pan_special_varying v,
                       unsigned special)
{
   if (present & BITFIELD_BIT(v)) {
      unsigned idx = pan_varying_index(present, v);

      pan_pack(out + idx, ATTRIBUTE_BUFFER, cfg) {
         cfg.special = special;
         cfg.type = 0;
      }
   }
}
#endif

static void
panfrost_emit_varying_descriptor(struct panfrost_batch *batch,
                                 unsigned vertex_count,
                                 bool point_coord_replace)
{
   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_compiled_shader *vs = ctx->prog[MESA_SHADER_VERTEX];
   struct panfrost_compiled_shader *fs = ctx->prog[MESA_SHADER_FRAGMENT];

   uint16_t point_coord_mask = 0;

   memset(&batch->varyings, 0, sizeof(batch->varyings));

#if PAN_ARCH <= 5
   struct pipe_rasterizer_state *rast = &ctx->rasterizer->base;

   /* Point sprites are lowered on Bifrost and newer */
   if (point_coord_replace)
      point_coord_mask = ctx->rasterizer->base.sprite_coord_enable;
#endif

   /* In good conditions, we only need to link varyings once */
   bool prelink =
      (point_coord_mask == 0) && !vs->info.separable && !fs->info.separable;

   /* Try to reduce copies */
   struct pan_linkage _linkage;
   struct pan_linkage *linkage = prelink ? &vs->linkage : &_linkage;

   /* Emit ATTRIBUTE descriptors if needed */
   if (!prelink || vs->linkage.bo == NULL) {
      struct panfrost_pool *pool = prelink ? &ctx->descs : &batch->pool;

      panfrost_emit_varying_descs(pool, vs, fs, point_coord_mask, linkage);
   }

   unsigned present = linkage->present, stride = linkage->stride;
   unsigned count = util_bitcount(present);
   struct pan_ptr T =
      pan_pool_alloc_desc_array(&batch->pool.base, count + 1, ATTRIBUTE_BUFFER);

   if (!T.cpu) {
      mesa_loge("panfrost_emit_varying_descriptor failed");
      return;
   }

   struct mali_attribute_buffer_packed *varyings =
      (struct mali_attribute_buffer_packed *)T.cpu;

   batch->varyings.nr_bufs = count;

#if PAN_ARCH >= 6
   /* Suppress prefetch on Bifrost */
   memset(varyings + count, 0, sizeof(*varyings));
#endif

   if (stride) {
      panfrost_emit_varyings(
         batch, &varyings[pan_varying_index(present, PAN_VARY_GENERAL)], stride,
         vertex_count);
   } else {
      /* The indirect draw code reads the stride field, make sure
       * that it is initialised */
      memset(varyings + pan_varying_index(present, PAN_VARY_GENERAL), 0,
             sizeof(*varyings));
   }

   /* fp32 vec4 gl_Position */
   batch->varyings.pos = panfrost_emit_varyings(
      batch, &varyings[pan_varying_index(present, PAN_VARY_POSITION)],
      sizeof(float) * 4, vertex_count);

   if (present & BITFIELD_BIT(PAN_VARY_PSIZ)) {
      batch->varyings.psiz = panfrost_emit_varyings(
         batch, &varyings[pan_varying_index(present, PAN_VARY_PSIZ)], 2,
         vertex_count);
   }

#if PAN_ARCH <= 5
   pan_emit_special_input(
      varyings, present, PAN_VARY_PNTCOORD,
      (rast->sprite_coord_mode == PIPE_SPRITE_COORD_LOWER_LEFT)
         ? MALI_ATTRIBUTE_SPECIAL_POINT_COORD_MAX_Y
         : MALI_ATTRIBUTE_SPECIAL_POINT_COORD_MIN_Y);
   pan_emit_special_input(varyings, present, PAN_VARY_FACE,
                          MALI_ATTRIBUTE_SPECIAL_FRONT_FACING);
   pan_emit_special_input(varyings, present, PAN_VARY_FRAGCOORD,
                          MALI_ATTRIBUTE_SPECIAL_FRAG_COORD);
#endif

   batch->varyings.bufs = T.gpu;
   batch->varyings.vs = linkage->producer;
   batch->varyings.fs = linkage->consumer;
}
#endif

static struct pan_tls_info
get_tls_info(struct panfrost_device *dev, struct panfrost_batch *batch)
{
   struct panfrost_bo *tls_bo = NULL;
   if (batch->stack_size) {
      tls_bo = panfrost_batch_get_scratchpad(
         batch, batch->stack_size, dev->thread_tls_alloc, dev->core_id_range);
      if (!tls_bo) {
         mesa_loge("failed to allocate scratch-pad memory for stack");
         /* 线程栈描述符会带地址 0、大小非 0，着色器的栈访问落在地址 0 附近（页错误）。
          * 本批不提交（CSF 的批失败标记让描述符、片元作业与提交都跳过），按提交失败
          * 记进上下文，随后的等待报错（同计算派发缺线程栈块时的口径） */
#if PAN_ARCH >= 10
         if (!batch->csf.alloc_failure)
            batch->csf.alloc_failure = "thread local storage block";
#endif
         panfrost_context_note_failed_submit(batch->ctx,
                                             "thread local storage block");
      }
   }

   return (struct pan_tls_info){
      .tls =
         {
            .ptr = tls_bo ? tls_bo->ptr.gpu : 0,
            .size = batch->stack_size,
         },
   };
}

static void
emit_tls(struct panfrost_batch *batch)
{
   struct panfrost_device *dev = pan_device(batch->ctx->base.screen);

   /* Emitted with the FB descriptor on Midgard. */
   if (PAN_ARCH <= 5 && batch->framebuffer.gpu)
      return;

   struct pan_tls_info tls = get_tls_info(dev, batch);

   assert(batch->tls.cpu);
   GENX(pan_emit_tls)(&tls, batch->tls.cpu);
}

/* 颜色附件里真正绑了纹理的个数，加上深度模板（有才算）。空槽不计入。 */
static unsigned
panfrost_fb_attachment_count(const struct panfrost_batch *batch)
{
   unsigned n = 0;

   for (unsigned i = 0; i < batch->key.nr_cbufs; i++) {
      if (batch->key.cbufs[i].texture)
         n++;
   }
   if (batch->key.zsbuf.texture)
      n++;
   return n;
}

/* 几何链（含细分接几何着色器）rast 段的绘制范围。
 *
 * 绘制范围为空的这一笔没有像素：视口或剪刀把它整个剪掉，包括不设视口的无附件绘制
 * （探针不绑渲染目标、不设视口的那几项）。这类批的 rast 段仍要发出去——
 * 流输出记录在 IDVS 的顶点段里写——而片元作业同样要发（分块的收尾与分块堆空闲块的
 * 回收在片元作业里），它的绘制范围不能为空，否则 emit_fragment_job 直接断言。
 *
 * 判定见 pan_fb_size.h 的 pan_fb_raster_decide：范围为空时结论是 PAN_FB_NO_PIXELS，
 * 把范围收成 [0, 1)，帧缓冲至少 1×1（pan_fb_batch_size），这一格总在帧缓冲之内。
 * 硬件剪刀框在
 * panfrost_emit_viewport 里收成一格（pan_fb_size.h 的 pan_fb_scissor_box，不打反向框，
 * 反向框会让位置段里的流输出写不出来），这一笔的 IDVS 由 pan_csf.c 的
 * csf_emit_draw_state 剔除全部图元并关掉像素着色器，只有流输出的写仍然执行；片元作业
 * 照发，分块的收尾与分块堆的回收因此不缺。
 */
#if PAN_ARCH >= 10
static void
panfrost_batch_empty_fb_rast_range(struct panfrost_batch *batch)
{
   const struct pan_fb_range draw = pan_fb_job_range(
      batch->fb_size, (struct pan_fb_range){.minx = batch->minx,
                                            .miny = batch->miny,
                                            .maxx = batch->maxx,
                                            .maxy = batch->maxy});
   const bool empty = pan_fb_range_empty(draw);
   const enum pan_fb_raster_action action = pan_fb_raster_decide(
      empty ? 0 : draw.maxx - draw.minx, empty ? 0 : draw.maxy - draw.miny);

   if (action == PAN_FB_NO_PIXELS)
      panfrost_batch_union_scissor(batch, 0, 0, 1, 1);
}
#endif

/* 采样位置表必须和帧缓冲描述符里的 sample_pattern 是同一种图样。
 * pan_desc.c 按 force_samples 选图样：0 用目标采样数，1 用单采样，大于 1
 * 用强制采样数。位置表如果仍按目标采样数取，强制采样数大于 1、目标却是
 * 单采样时会指到单采样表，等于 1 且目标是多重采样时会指到 N 采样表，
 * 光栅化仍按那张表上的点测覆盖。 */
static unsigned
panfrost_fb_position_samples(const struct pan_fb_info *fb)
{
   if (fb->force_samples > 1)
      return fb->force_samples;
   if (fb->force_samples == 1)
      return 1;
   return MAX2(fb->nr_samples, 1u);
}

/* 每进程、每种（批次取值，描述符取值，帧缓冲采样数，附件数）记一行。
 * 批次原值与写进描述符的值可能不同：1 配单采样目标会在填描述符前归 0，
 * 线平滑可能把空的强制采样数设为 16。采样数或附件数不同时仍各记一行。
 * 下一次上板用这一行看取值有没有到达发射处。 */
static void
panfrost_log_fb_force_samples(const struct panfrost_batch *batch,
                              const struct pan_fb_info *fb)
{
   const unsigned batch_fsc = batch->force_samples;
   const unsigned desc_fsc = fb->force_samples;
   const unsigned fb_samples = fb->nr_samples;
   const unsigned attachments = panfrost_fb_attachment_count(batch);
   /* 采样数 0..16。附件数 0..9：最多 8 个颜色再加上深度模板。 */
   static bool seen[17][17][17][10];
   static bool seen_other;

   if (batch_fsc <= 16 && desc_fsc <= 16 && fb_samples <= 16 &&
       attachments <= 9) {
      if (seen[batch_fsc][desc_fsc][fb_samples][attachments])
         return;
      seen[batch_fsc][desc_fsc][fb_samples][attachments] = true;
   } else if (seen_other) {
      return;
   } else {
      seen_other = true;
   }

   mesa_logi("panfrost: framebuffer descriptor ForcedSampleCount "
             "batch=%u descriptor=%u fb_samples=%u attachments=%u "
             "(logged once per value)",
             batch_fsc, desc_fsc, fb_samples, attachments);
}

/* 分层渲染的 256 层上限：帧缓冲描述符的层号字段（Internal layer index 与
 * frame_argument）与 tiler 描述符的 Layer count 都只有 8 位，一个批最多 256 层。
 * 绑定的视图超过这个数时批次层数与视图的层范围都已夹到前 256 层（pan_job.c），
 * 这里每进程写一行原因：写出视图的层范围与实际层数。 */
static void
panfrost_log_layer_limit(const struct panfrost_batch *batch)
{
   static unsigned log_cnt;

   const struct pipe_framebuffer_state *fb = &batch->key;
   const struct pipe_surface *surf = NULL;

   for (unsigned i = 0; i < fb->nr_cbufs && !surf; i++) {
      if (fb->cbufs[i].texture &&
          pan_layer_range_count(fb->cbufs[i].first_layer,
                                fb->cbufs[i].last_layer) > PAN_MAX_LAYERS)
         surf = &fb->cbufs[i];
   }

   if (!surf && fb->zsbuf.texture &&
       pan_layer_range_count(fb->zsbuf.first_layer, fb->zsbuf.last_layer) >
          PAN_MAX_LAYERS)
      surf = &fb->zsbuf;

   if (!surf)
      return;

   unsigned n = ++log_cnt;

   if (n > 1)
      return;

   mesa_logw("panfrost: render target layers [%u, %u] (%u layers) exceed the "
             "%u-layer limit of the tiler descriptor layer fields; only the "
             "first %u layers are bound (logged once per process)",
             surf->first_layer, surf->last_layer,
             pan_layer_range_count(surf->first_layer, surf->last_layer),
             PAN_MAX_LAYERS, PAN_MAX_LAYERS);
}

static void
emit_fbd(struct panfrost_batch *batch, struct pan_fb_info *fb)
{
   struct panfrost_device *dev = pan_device(batch->ctx->base.screen);

   struct pan_tls_info tls = get_tls_info(dev, batch);

   panfrost_log_fb_force_samples(batch, fb);
   panfrost_log_layer_limit(batch);

#if PAN_ARCH >= 6
   fb->sample_positions =
      dev->sample_positions->ptr.gpu +
      pan_sample_positions_offset(
         pan_sample_pattern(panfrost_fb_position_samples(fb)));
#endif

   JOBX(emit_fbds)(batch, fb, &tls);
}

/* Mark a surface as written */

static void
panfrost_initialize_surface(struct panfrost_batch *batch,
                            struct pipe_surface *surf)
{
   if (surf->texture) {
      struct panfrost_resource *rsrc = pan_resource(surf->texture);
      BITSET_SET(rsrc->valid.data, surf->level);
      if (rsrc->separate_stencil)
         BITSET_SET(rsrc->separate_stencil->valid.data, surf->level);
      if (rsrc->shadow_image)
         BITSET_SET(rsrc->shadow_image->valid.data, surf->level);
   }
}

/* Generate a fragment job. This should be called once per frame. (Usually,
 * this corresponds to eglSwapBuffers or one of glFlush, glFinish)
 */
static void
emit_fragment_job(struct panfrost_batch *batch, const struct pan_fb_info *pfb)
{
   /* Mark the affected buffers as initialized, since we're writing to it.
    * Also, add the surfaces we're writing to to the batch */

   struct pipe_framebuffer_state *fb = &batch->key;

   for (unsigned i = 0; i < fb->nr_cbufs; ++i)
      panfrost_initialize_surface(batch, &fb->cbufs[i]);

   panfrost_initialize_surface(batch, &fb->zsbuf);

   /* The passed tile coords can be out of range in some cases, so we need
    * to clamp them to the framebuffer size to avoid a TILE_RANGE_FAULT.
    * Theoretically we also need to clamp the coordinates positive, but we
    * avoid that edge case as all four values are unsigned. Also,
    * theoretically we could clamp the minima, but if that has to happen
    * the asserts would fail anyway (since the maxima would get clamped
    * and then be smaller than the minima). An edge case of sorts occurs
    * when no scissors are added to draw, so by default min=~0 and max=0.
    * But that can't happen if any actual drawing occurs (beyond a
    * wallpaper reload), so this is again irrelevant in practice.
    *
    * 截到本批的帧缓冲尺寸（batch->fb_size，宽高至少为 1，见 pan_fb_size.h），不截到
    * key 的原值。 */

   struct pan_fb_range draw = pan_fb_job_range(
      batch->fb_size, (struct pan_fb_range){.minx = batch->minx,
                                            .miny = batch->miny,
                                            .maxx = batch->maxx,
                                            .maxy = batch->maxy});
   batch->maxx = draw.maxx;
   batch->maxy = draw.maxy;

   /* Rendering region must be at least 1x1; otherwise, there is nothing
    * to do and the whole job chain should have been discarded. */

   assert(!pan_fb_range_empty(draw));

   JOBX(emit_fragment_job)(batch, pfb);
}

/* Count generated primitives (when there is no geom/tess shaders) for
 * transform feedback */

static void
panfrost_statistics_record(struct panfrost_context *ctx,
                           const struct pipe_draw_info *info,
                           const struct pipe_draw_start_count_bias *draw)
{
   if (!ctx->active_queries)
      return;

   uint32_t prims = u_prims_for_vertices(info->mode, draw->count);
   ctx->prims_generated += prims;

   if (!ctx->streamout.num_targets)
      return;

   ctx->tf_prims_generated += prims;
   ctx->dirty |= PAN_DIRTY_SO;
}

/* On Bifrost and older, the Renderer State Descriptor aggregates many pieces of
 * 3D state. In particular, it groups the fragment shader descriptor with
 * depth/stencil, blend, polygon offset, and multisampling state. These pieces
 * of state are dirty tracked independently for the benefit of newer GPUs that
 * separate the descriptors. FRAGMENT_RSD_DIRTY_MASK contains the list of 3D
 * dirty flags that trigger re-emits of the fragment RSD.
 *
 * Obscurely, occlusion queries are included. Occlusion query state is nominally
 * specified in the draw call descriptor, but must be considered when determing
 * early-Z state which is part of the RSD.
 */
#define FRAGMENT_RSD_DIRTY_MASK                                                \
   (PAN_DIRTY_ZS | PAN_DIRTY_BLEND | PAN_DIRTY_MSAA | PAN_DIRTY_RASTERIZER |   \
    PAN_DIRTY_OQ)

#if PAN_ARCH >= 9
static uint64_t
panfrost_emit_varying_descriptors(struct panfrost_batch *batch)
{
   struct panfrost_compiled_shader *vs =
      batch->ctx->prog[MESA_SHADER_VERTEX];
   struct panfrost_compiled_shader *fs =
      batch->ctx->prog[MESA_SHADER_FRAGMENT];

   /* 固定槽掩码扣掉 PRIMITIVE_ID 与 LAYER（pan_tess.h 的
    * pan_tess_varying_fixed_mask）：两项的输出写落进位置流，不占 vary 缓冲的
    * 槽——带补丁号或层号输出的顶点程序（域硬件变体、几何链 rast 段、写
    * SV_RenderTargetArrayIndex 的顶点着色器）的普通 varying 描述符索引要跟编译器
    * 排的写偏移一致，也要跟不经描述符、用 LD_VAR_BUF 读的片段着色器一致。 */
   const uint32_t vs_out_mask =
      pan_tess_varying_fixed_mask(vs->info.varyings.fixed_varyings);
   const uint32_t fs_in_mask = fs->info.varyings.fixed_varyings;
   uint32_t fs_in_slots = fs->info.varyings.input_count +
                          util_bitcount(fs_in_mask);

   struct pan_ptr bufs =
      pan_pool_alloc_desc_array(&batch->pool.base, fs_in_slots, ATTRIBUTE);
   struct mali_attribute_packed *descs = bufs.cpu;

   batch->nr_varying_attribs[MESA_SHADER_FRAGMENT] = fs_in_slots;

   const uint32_t varying_size = panfrost_vertex_attribute_stride(vs, fs);

   for (uint32_t i = 0; i < fs_in_slots; i++) {
      const struct pan_shader_varying *var = &fs->info.varyings.input[i];

      const uint32_t index =
         pan_varying_buffer_slot(vs_out_mask, var->location);

      pan_pack(&descs[i], ATTRIBUTE, cfg) {
         cfg.attribute_type = MALI_ATTRIBUTE_TYPE_VERTEX_PACKET;
         cfg.offset_enable = false;
         cfg.format = GENX(pan_format_from_pipe_format)(var->format)->hw;
         cfg.table = 61;
         cfg.frequency = MALI_ATTRIBUTE_FREQUENCY_VERTEX;
         cfg.offset = 1024 + (index * 16);
         /* On v12+, the hardware-controlled buffer is at index 1 for varyings */
         cfg.buffer_index = PAN_ARCH >= 12 ? 1 : 0;
         cfg.attribute_stride = varying_size;
         cfg.packet_stride = varying_size + 16;
      }
   }

   return bufs.gpu;
}
#endif

static inline void
panfrost_update_shader_state(struct panfrost_batch *batch,
                             mesa_shader_stage st)
{
   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_compiled_shader *ss = ctx->prog[st];

   bool frag = (st == MESA_SHADER_FRAGMENT);
   unsigned dirty_3d = ctx->dirty;
   unsigned dirty = ctx->dirty_shader[st];

   if (ss->info.has_shader_clk_instr)
      batch->need_job_req_cycle_count = true;

   if (dirty & (PAN_DIRTY_STAGE_TEXTURE | PAN_DIRTY_STAGE_SHADER)) {
      batch->textures[st] = panfrost_emit_texture_descriptors(batch, st);
   }

   if (dirty & PAN_DIRTY_STAGE_SAMPLER) {
      batch->samplers[st] = panfrost_emit_sampler_descriptors(batch, st);
   }

   /* On Bifrost and older, the fragment shader descriptor is fused
    * together with the renderer state; the combined renderer state
    * descriptor is emitted below. Otherwise, the shader descriptor is
    * standalone and is emitted here.
    */
   if ((dirty & PAN_DIRTY_STAGE_SHADER) && !((PAN_ARCH <= 7) && frag)) {
      batch->rsd[st] = panfrost_emit_compute_shader_meta(batch, st);
   }

#if PAN_ARCH >= 9
   if ((dirty & PAN_DIRTY_STAGE_SHADER) && frag)
      batch->attribs[st] = panfrost_emit_varying_descriptors(batch);

   if (dirty & PAN_DIRTY_STAGE_IMAGE) {
      batch->images[st] =
         ctx->image_mask[st] ? panfrost_emit_images(batch, st) : 0;
   }

   if (dirty & PAN_DIRTY_STAGE_SSBO)
      batch->ssbos[st] = panfrost_emit_ssbos(batch, st);
#endif

   if ((dirty & ss->dirty_shader) || (dirty_3d & ss->dirty_3d)) {
      batch->uniform_buffers[st] = panfrost_emit_const_buf(
         batch, st, &batch->nr_uniform_buffers[st], &batch->push_uniforms[st],
         &batch->nr_push_uniforms[st]);
   }

#if PAN_ARCH <= 7
   /* On Bifrost and older, if the fragment shader changes OR any renderer
    * state specified with the fragment shader, the whole renderer state
    * descriptor is dirtied and must be reemited.
    */
   if (frag && ((dirty & PAN_DIRTY_STAGE_SHADER) ||
                (dirty_3d & FRAGMENT_RSD_DIRTY_MASK))) {

      batch->rsd[st] = panfrost_emit_frag_shader_meta(batch);
   }

#if PAN_ARCH >= 6
   /* Bifrost needs to place texel buffers after the image attributes, so we
    * need to emit them if textures or the shader is dirty. */
   unsigned attribs_dirty_mask =
      PAN_DIRTY_STAGE_IMAGE | PAN_DIRTY_STAGE_TEXTURE | PAN_DIRTY_STAGE_SHADER;
#else
   unsigned attribs_dirty_mask = PAN_DIRTY_STAGE_IMAGE;
#endif
   /* Vertex shaders need to mix vertex data and image descriptors in the
    * attribute array. This is taken care of in panfrost_update_state_3d().
    */
   if (st != MESA_SHADER_VERTEX && (dirty & attribs_dirty_mask)) {
      batch->attribs[st] =
         panfrost_emit_image_texbuf_attribs(batch, &batch->attrib_bufs[st], st);
   }
#endif
}

static inline void
panfrost_update_state_3d(struct panfrost_batch *batch)
{
   struct panfrost_context *ctx = batch->ctx;
   unsigned dirty = ctx->dirty;

   if (dirty & PAN_DIRTY_TLS_SIZE)
      panfrost_batch_adjust_stack_size(batch);

   if (dirty & PAN_DIRTY_BLEND)
      panfrost_set_batch_masks_blend(batch);

   if (dirty & PAN_DIRTY_ZS)
      panfrost_set_batch_masks_zs(batch);

#if PAN_ARCH >= 9
   if ((dirty & (PAN_DIRTY_ZS | PAN_DIRTY_RASTERIZER)) ||
       (ctx->dirty_shader[MESA_SHADER_FRAGMENT] & PAN_DIRTY_STAGE_SHADER))
      batch->depth_stencil = panfrost_emit_depth_stencil(batch);

   if (dirty & PAN_DIRTY_BLEND)
      batch->blend = panfrost_emit_blend_valhall(batch);

   if (dirty & PAN_DIRTY_VERTEX) {
      batch->attribs[MESA_SHADER_VERTEX] = panfrost_emit_vertex_data(batch);

      batch->attrib_bufs[MESA_SHADER_VERTEX] =
         panfrost_emit_vertex_buffers(batch);
   }
#else
   unsigned vt_shader_dirty = ctx->dirty_shader[MESA_SHADER_VERTEX];
   struct panfrost_compiled_shader *vs = ctx->prog[MESA_SHADER_VERTEX];
   struct panfrost_vertex_state *vstate = ctx->vertex;
   bool attr_offsetted_by_instance_base =
      vstate->attr_depends_on_base_instance_mask &
      BITFIELD_MASK(vs->info.attributes_read_count);
#if PAN_ARCH >= 6
   /* Bifrost needs to place texel buffers after the image attributes, so we
    * need to emit them if textures or the shader is dirty. */
   unsigned attribs_dirty_mask =
      PAN_DIRTY_STAGE_IMAGE | PAN_DIRTY_STAGE_TEXTURE | PAN_DIRTY_STAGE_SHADER;
#else
   unsigned attribs_dirty_mask = PAN_DIRTY_STAGE_IMAGE | PAN_DIRTY_STAGE_SHADER;
#endif

   /* Vertex data, vertex shader and images accessed by the vertex shader have
    * an impact on the attributes array, we need to re-emit anytime one of these
    * parameters changes. */
   if ((dirty & PAN_DIRTY_VERTEX) || (vt_shader_dirty & attribs_dirty_mask) ||
       attr_offsetted_by_instance_base) {
      batch->attribs[MESA_SHADER_VERTEX] = panfrost_emit_vertex_data(
         batch, &batch->attrib_bufs[MESA_SHADER_VERTEX]);
   }
#endif
}

/* 顶点着色器的硬件 XFB 程序（上游 panfrost 的做法），只在几何着色器模拟关着时用：
 * 开着时顶点着色器的流输出一律经几何链（内部直通几何着色器，见 panfrost_draw_vbo）。
 * XFB 程序按（顶点，实例）派发，第 x 个线程写第 x 个顶点，不支持带索引与条带拓扑
 *（上游同样不支持）；写到的位置按 CPU 的偏移（panfrost_streamout_target::offset）。 */
static void
panfrost_launch_xfb(struct panfrost_batch *batch,
                    const struct pipe_draw_info *info, unsigned count)
{
   struct panfrost_context *ctx = batch->ctx;

   /* Nothing to do */
   if (batch->ctx->streamout.num_targets == 0)
      return;

   if (!u_trim_pipe_prim(info->mode, &count))
      return;

   perf_debug(batch->ctx, "Emulating transform feedback");

   struct panfrost_uncompiled_shader *vs_uncompiled =
      ctx->uncompiled[MESA_SHADER_VERTEX];
   struct panfrost_compiled_shader *vs = ctx->prog[MESA_SHADER_VERTEX];

   vs_uncompiled->xfb->stream_output = vs->stream_output;

   uint64_t saved_rsd = batch->rsd[MESA_SHADER_VERTEX];
   uint64_t saved_ubo = batch->uniform_buffers[MESA_SHADER_VERTEX];
   uint64_t saved_push = batch->push_uniforms[MESA_SHADER_VERTEX];
   unsigned saved_nr_push_uniforms =
      batch->nr_push_uniforms[MESA_SHADER_VERTEX];
   unsigned saved_nr_ubos =
      batch->nr_uniform_buffers[MESA_SHADER_VERTEX];

   ctx->uncompiled[MESA_SHADER_VERTEX] = NULL; /* should not be read */
   ctx->prog[MESA_SHADER_VERTEX] = vs_uncompiled->xfb;
   batch->rsd[MESA_SHADER_VERTEX] =
      panfrost_emit_compute_shader_meta(batch, MESA_SHADER_VERTEX);

   batch->uniform_buffers[MESA_SHADER_VERTEX] =
      panfrost_emit_const_buf(batch, MESA_SHADER_VERTEX,
                              &batch->nr_uniform_buffers[MESA_SHADER_VERTEX],
                              &batch->push_uniforms[MESA_SHADER_VERTEX],
                              &batch->nr_push_uniforms[MESA_SHADER_VERTEX]);

   JOBX(launch_xfb)(batch, info, count);
   batch->compute_count++;

   ctx->uncompiled[MESA_SHADER_VERTEX] = vs_uncompiled;
   ctx->prog[MESA_SHADER_VERTEX] = vs;
   batch->rsd[MESA_SHADER_VERTEX] = saved_rsd;
   batch->uniform_buffers[MESA_SHADER_VERTEX] = saved_ubo;
   batch->push_uniforms[MESA_SHADER_VERTEX] = saved_push;
   batch->nr_push_uniforms[MESA_SHADER_VERTEX] = saved_nr_push_uniforms;
   batch->nr_uniform_buffers[MESA_SHADER_VERTEX] = saved_nr_ubos;
}

/* 硬件 XFB 程序写完之后推进 CPU 偏移（上游 panfrost_update_streamout_offsets）。
 * 偏移按字节记（D3D 的 SOSetTargets 偏移是字节，各缓冲步长不同），推进量 = 写出的
 * 顶点数 × 该缓冲的步长。 */
static void
panfrost_update_streamout_offsets(struct panfrost_context *ctx)
{
   const struct panfrost_uncompiled_shader *vs =
      ctx->uncompiled[MESA_SHADER_VERTEX];
   unsigned count =
      u_stream_outputs_for_vertices(ctx->active_prim, ctx->vertex_count);

   for (unsigned i = 0; i < ctx->streamout.num_targets; ++i) {
      if (!ctx->streamout.targets[i])
         continue;

      pan_so_target(ctx->streamout.targets[i])->offset +=
         count * vs->stream_output.stride[i] * 4;
   }
}

/*
 * Increase the vertex count on the batch using a saturating add, and hope the
 * compiler can use the machine instruction here...
 */
static inline void
panfrost_increase_vertex_count(struct panfrost_batch *batch, uint32_t increment)
{
   uint32_t sum = batch->vertex_count + increment;

   if (sum >= batch->vertex_count)
      batch->vertex_count = sum;
   else
      batch->vertex_count = UINT32_MAX;

#if PAN_ARCH <= 5
   batch->tiler_ctx.midgard.vertex_count = batch->vertex_count;
#endif
}

/*
 * If we change whether we're drawing points, or whether point sprites are
 * enabled (specified in the rasterizer), we may need to rebind shaders
 * accordingly. This implicitly covers the case of rebinding framebuffers,
 * because all dirty flags are set there.
 */
static void
panfrost_update_active_prim(struct panfrost_context *ctx,
                            const struct pipe_draw_info *info)
{
   const enum mesa_prim prev_prim = u_reduced_prim(ctx->active_prim);
   const enum mesa_prim new_prim = u_reduced_prim(info->mode);

   ctx->active_prim = info->mode;

   if ((ctx->dirty & PAN_DIRTY_RASTERIZER) ||
       (prev_prim != new_prim)) {
      panfrost_update_shader_variant(ctx, MESA_SHADER_FRAGMENT);
   }

#if PAN_ARCH >= 9
   /* 深度偏移的开关随图元类别变化（pan_depth_bias.h），光栅状态不变时也可能从开变关或
    * 从关变开。深度模板描述符只在 PAN_DIRTY_ZS、PAN_DIRTY_RASTERIZER 或片元着色器变化时
    * 重发，所以开关有变化时补置 PAN_DIRTY_ZS。v7 及以前的偏移位在光栅 CSO 里打包
    * （stencil_misc），不按图元区分。 */
   if (prev_prim != new_prim && ctx->rasterizer &&
       pan_depth_bias_enable(&ctx->rasterizer->base, prev_prim) !=
          pan_depth_bias_enable(&ctx->rasterizer->base, new_prim)) {
      ctx->dirty |= PAN_DIRTY_ZS;
   }
#endif

   /* 多视口与单视口是两个变体（固定槽与逐视口裁剪只在多视口时编进）：视口或
    * 裁剪框的个数跨过 1、或光栅化前最后一个阶段换成写（或不写）视口号的着色器
    * 时（panfrost_multi_viewport），按缓存的键重选。没变时不重选，单视口的绘制
    * 保持不变。重选之后要重发这一阶段的状态与 vary 描述符：两个变体的输入、
    * 输出布局不同。 */
   const bool multi = panfrost_multi_viewport(ctx);

   /* 片段着色器按裁剪距离丢弃的半空间、按剔除距离丢弃时要判的个数都取自光栅化前的
    * 最后一个阶段（pan_context.h 的 panfrost_fs_clip_plane_enable 与
    * panfrost_fs_cull_distance_count）：换绑写（或不写）这两种距离的顶点、几何、域
    * 着色器时光栅状态不变，也在这里重选。重选之后片段着色器多读或少读裁剪距离、剔除
    * 插值量的固定槽，vary 描述符要重发。 */
   if (ctx->prog[MESA_SHADER_FRAGMENT] &&
       (ctx->prog[MESA_SHADER_FRAGMENT]->key.fs.multi_viewport != multi ||
        ctx->prog[MESA_SHADER_FRAGMENT]->key.fs.clip_plane_enable !=
           panfrost_fs_clip_plane_enable(ctx) ||
        ctx->prog[MESA_SHADER_FRAGMENT]->key.fs.cull_distance_count !=
           panfrost_fs_cull_distance_count(ctx) ||
        /* 经多边形模式几何着色器画线框的那一笔前后，读正反面的片段着色器在两个
         * 变体之间换（片元键的 polygon_facing） */
        ctx->prog[MESA_SHADER_FRAGMENT]->key.fs.polygon_facing !=
           panfrost_fs_polygon_facing(ctx,
                                      ctx->uncompiled[MESA_SHADER_FRAGMENT]) ||
        /* 最后一个阶段写不写占 vary 缓冲固定槽的输出，决定片段着色器用 LD_VAR_BUF
         * 还是经描述符读（pan_tess.h 的 pan_fs_vs_fixed_varyings）；换绑几何、域
         * 着色器不经过片段着色器的重选，在这里补。 */
        ctx->prog[MESA_SHADER_FRAGMENT]->key.fs.vs_fixed_varyings !=
           pan_fs_vs_fixed_varyings(PAN_ARCH,
                                    panfrost_last_vertex_stage_outputs(ctx)))) {
      panfrost_update_shader_variant(ctx, MESA_SHADER_FRAGMENT);
      ctx->dirty_shader[MESA_SHADER_FRAGMENT] |= PAN_DIRTY_STAGE_SHADER;
   }

   if (ctx->prog[MESA_SHADER_VERTEX] &&
       ctx->prog[MESA_SHADER_VERTEX]->key.vs.multi_viewport != multi) {
      panfrost_update_shader_variant(ctx, MESA_SHADER_VERTEX);
      ctx->dirty_shader[MESA_SHADER_VERTEX] |= PAN_DIRTY_STAGE_SHADER;
   }
}

static unsigned
panfrost_draw_get_vertex_count(struct panfrost_batch *batch,
                               const struct pipe_draw_info *info,
                               const struct pipe_draw_start_count_bias *draw,
                               bool idvs)
{
   struct panfrost_context *ctx = batch->ctx;
   unsigned vertex_count = ctx->vertex_count;
   unsigned min_index = 0, max_index = 0;

   batch->indices = 0;
   if (info->index_size && PAN_ARCH >= 9) {
      batch->indices = panfrost_get_index_buffer(batch, info, draw);

      /* Use index count to estimate vertex count */
      panfrost_increase_vertex_count(batch, draw->count);
   } else if (info->index_size) {
      batch->indices = panfrost_get_index_buffer_bounded(
         batch, info, draw, &min_index, &max_index);

      /* Use the corresponding values */
      vertex_count = max_index - min_index + 1;
      ctx->offset_start = min_index + draw->index_bias;
      panfrost_increase_vertex_count(batch, vertex_count);
   } else {
      ctx->offset_start = draw->start;
      panfrost_increase_vertex_count(batch, vertex_count);
   }

   if (PAN_ARCH <= 9 && info->instance_count > 1) {
      unsigned count = vertex_count;

      /* Index-Driven Vertex Shading requires different instances to
       * have different cache lines for position results. Each vertex
       * position is 16 bytes and the Mali cache line is 64 bytes, so
       * the instance count must be aligned to 4 vertices.
       */
      if (idvs)
         count = ALIGN_POT(count, 4);

      ctx->padded_count = pan_padded_vertex_count(count);
   } else {
      ctx->padded_count = vertex_count;
   }

   return vertex_count;
}

static void
panfrost_single_draw_direct(struct panfrost_batch *batch,
                            const struct pipe_draw_info *info,
                            unsigned drawid_offset,
                            const struct pipe_draw_start_count_bias *draw)
{
   if (!draw->count || !info->instance_count)
      return;

   struct panfrost_context *ctx = batch->ctx;

   panfrost_update_active_prim(ctx, info);

   /* Take into account a negative bias */
   ctx->vertex_count =
      draw->count + (info->index_size ? abs(draw->index_bias) : 0);
   ctx->instance_count = info->instance_count;
   ctx->base_vertex = info->index_size ? draw->index_bias : 0;
   panfrost_set_base_instance(ctx, info->start_instance);
   ctx->first_vertex = info->index_size ? draw->index_bias : draw->start;
   ctx->drawid = drawid_offset;

   struct panfrost_compiled_shader *vs = ctx->prog[MESA_SHADER_VERTEX];
   bool idvs = vs->info.vs.idvs;

   UNUSED unsigned vertex_count =
      panfrost_draw_get_vertex_count(batch, info, draw, idvs);

   panfrost_statistics_record(ctx, info, draw);

   panfrost_update_state_3d(batch);
   panfrost_update_shader_state(batch, MESA_SHADER_VERTEX);
   panfrost_update_shader_state(batch, MESA_SHADER_FRAGMENT);
   panfrost_clean_state_3d(ctx);

   /* 几何着色器模拟关着时顶点着色器的流输出由硬件 XFB 程序写（上游的做法）；开着时
    * 带流输出的绘制在 panfrost_draw_vbo 里已改走几何链，到不了这里 */
   struct panfrost_uncompiled_shader *vs_cso = ctx->uncompiled[MESA_SHADER_VERTEX];

   if (vs_cso && vs_cso->xfb) {
      panfrost_launch_xfb(batch, info, draw->count);

      /* Increment transform feedback offsets */
      panfrost_update_streamout_offsets(ctx);

      /* RasterizedStream（panfrost_gs_set_rasterized_stream）：顶点着色器只写流 0，
       * 取值不是 0（含 D3D11_SO_NO_RASTERIZED_STREAM）时这一笔不光栅化 */
      if (vs_cso->rasterized_stream != 0 && ctx->streamout.num_targets)
         return;
   }

   /* Any side effects must be handled by the XFB shader, so we only need
    * to run vertex shaders if we need rasterization.
    */
   if (panfrost_batch_skip_rasterization(batch))
      return;

#if PAN_ARCH <= 7
   /* Emit all sort of descriptors. */
   panfrost_emit_varying_descriptor(batch,
                                    ctx->padded_count * ctx->instance_count,
                                    info->mode == MESA_PRIM_POINTS);
#endif

   JOBX(launch_draw)(batch, info, drawid_offset, draw, vertex_count);
   batch->draw_count++;
}

static bool
panfrost_compatible_batch_state(struct panfrost_batch *batch,
                                enum mesa_prim reduced_prim)
{
   struct panfrost_context *ctx = batch->ctx;
   struct pipe_rasterizer_state *rast = &ctx->rasterizer->base;

   if (reduced_prim == MESA_PRIM_LINES &&
       !u_tristate_set(&batch->line_smoothing, rast->line_smooth))
      return false;

   /* 强制采样数（D3D11_1 的 ForcedSampleCount）进帧缓冲
    * 描述符，同批只能有一个值，遇到不同的值就换批（同上面 line_smoothing 的
    * 做法）。批次里还没有绘制或计算任务时，上一次被跳过的绘制留下的取值没有
    * 被任何任务消费，可以复位：换批可能仍返回同一个空批次（PanDrawState.h
    * 对三态值也是这么处理的），不复位会让下面的 assert 误判。 */
   if ((batch->draw_count | batch->compute_count) == 0)
      batch->force_samples_set = false;

   if (batch->force_samples_set &&
       batch->force_samples != ctx->rasterizer_force_samples)
      return false;

   batch->force_samples = ctx->rasterizer_force_samples;
   batch->force_samples_set = true;

   /* Only applies on Valhall */
   if (PAN_ARCH < 9)
      return true;

   bool coord = (rast->sprite_coord_mode == PIPE_SPRITE_COORD_LOWER_LEFT);
   bool first = rast->flatshade_first;

   /* gl_PointCoord orientation only matters when drawing points, but
    * provoking vertex doesn't matter for points.
    */
   if (reduced_prim == MESA_PRIM_POINTS)
      return u_tristate_set(&batch->sprite_coord_origin, coord);
   else
      return u_tristate_set(&batch->first_provoking_vertex, first);
}

static struct panfrost_batch *
prepare_draw(struct pipe_context *pipe, const struct pipe_draw_info *info)
{
   struct panfrost_context *ctx = pan_context(pipe);
   struct panfrost_device *dev = pan_device(pipe->screen);

   /* Do some common setup */
   struct panfrost_batch *batch = panfrost_get_batch_for_fbo(ctx);
   if (!batch)
      return NULL;

   /* Don't add too many jobs to a single batch. Job manager hardware has a
    * hard limit of 65536 jobs per job chain. Given a draw issues a maximum
    * of 3 jobs (a vertex, a tiler and a compute job is XFB is enabled), we
    * could use 65536 / 3 as a limit, but we choose a smaller soft limit
    * (arbitrary) to avoid the risk of timeouts. This might not be a good
    * idea. */
   if (unlikely(batch->draw_count > 10000)) {
      batch = panfrost_get_fresh_batch_for_fbo(ctx, "Too many draws");
      if (!batch)
         return NULL;
   }

   enum mesa_prim reduced_prim = u_reduced_prim(info->mode);

   if (unlikely(!panfrost_compatible_batch_state(batch, reduced_prim))) {
      batch = panfrost_get_fresh_batch_for_fbo(ctx, "State change");
      if (!batch)
         return NULL;

      /* 被跳过的绘制（光栅化丢弃 / 剪裁全空 / 无 VS，见
       * panfrost_batch_skip_rasterization 与 panfrost_gs_single_draw 的提前返回）在
       * prepare_draw 探过 tristate 后不增 draw_count 就返回；同 FBO 键的
       * 空批次在 get_fresh_batch 里不会被重置，三个 tristate 还是旧值，
       * 下面的 assert 把这种可复位批次误判成"换不出干净批次"（开发板
       * Explorer.EXE 在 D3D11.1 接口下开新窗口时按这条路径 abort，
       * 0xc0000409）。没有任务的批次可复位，已有任务的批次不能动。 */
      panfrost_reset_empty_batch_draw_state(batch);

      ASSERTED bool succ = panfrost_compatible_batch_state(batch, reduced_prim);
      assert(succ && "must be able to set state for a fresh batch");
   }

   /* panfrost_batch_skip_rasterization reads
    * batch->scissor_culls_everything, which is set by
    * panfrost_emit_viewport, so call that first.
    */
   if (ctx->dirty & (PAN_DIRTY_VIEWPORT | PAN_DIRTY_SCISSOR))
      batch->viewport = panfrost_emit_viewport(batch);

   /* Mark everything dirty when debugging */
   if (unlikely(dev->debug & PAN_DBG_DIRTY))
      panfrost_dirty_state_all(ctx);

   /* Conservatively assume draw parameters always change */
   ctx->dirty |= PAN_DIRTY_PARAMS | PAN_DIRTY_DRAWID;

   return batch;
}

/* 一次间接调用的第一笔绘制命令在 GPU 上的地址（之后各笔按 indirect->stride 往后），
 * 记参数缓冲的读访问（写它的批次由依赖跟踪排在前面，CPU 不读）。DrawAuto 没有参数
 * 缓冲：顶点数由命令流按流输出目标的 GPU 偏移算好，写进本批内存池里的一条
 * VkDrawIndirectCommand（pan_csf.c 的 csf_emit_drawauto_args），返回它的地址。分配
 * 失败时写原因并返回 0，调用方不画这一笔。 */
static uint64_t
panfrost_indirect_command(struct panfrost_batch *batch,
                          const struct pipe_draw_info *info,
                          const struct pipe_draw_indirect_info *indirect)
{
   if (indirect->buffer) {
      struct panfrost_resource *rsrc = pan_resource(indirect->buffer);

      panfrost_batch_read_rsrc(batch, rsrc, MESA_SHADER_VERTEX);
      return rsrc->plane.base + indirect->offset;
   }

#if PAN_ARCH >= 10
   struct panfrost_context *ctx = batch->ctx;
   struct pipe_stream_output_target *t = indirect->count_from_stream_output;
   struct panfrost_resource *offs = pan_resource(pan_so_target(t)->offset_buf);
   struct pan_ptr cmd =
      pan_pool_alloc_aligned(&batch->pool.base, 4 * sizeof(uint32_t), 16);

   if (!cmd.cpu) {
      static unsigned fail_cnt;
      if (p_atomic_inc_return(&fail_cnt) <= 8)
         mesa_loge("panfrost: DrawAuto skipped: batch #%llu has no room for"
                   " the 16-byte draw command",
                   (unsigned long long)batch->seqnum);
      return 0;
   }

   panfrost_batch_read_rsrc(batch, offs, MESA_SHADER_VERTEX);
   GENX(csf_emit_drawauto_args)(
      batch, offs->plane.base, t->buffer_offset, t->buffer_size,
      (ctx->vb_mask & 1) ? ctx->vertex_buffers[0].buffer_offset : 0,
      ctx->vertex ? ctx->vertex->strides[0] : 0, info->instance_count,
      cmd.gpu);
   return cmd.gpu;
#else
   return 0;
#endif
}

static void
panfrost_draw_indirect(struct pipe_context *pipe,
                       const struct pipe_draw_info *info,
                       unsigned drawid_offset,
                       const struct pipe_draw_indirect_info *indirect)
{
   struct panfrost_context *ctx = pan_context(pipe);

   /* 在 GPU 上读不了参数的形态已在 panfrost_draw_vbo 开头一处回退 */
   assert(PAN_GPU_SUPPORTS_DRAW_INDIRECT);

   struct panfrost_batch *batch = prepare_draw(pipe, info);
   if (!batch) {
      mesa_loge("prepare_draw failed");
      return;
   }

   struct pipe_draw_info tmp_info = *info;

   /* DrawAuto 的命令由命令流算好写在批内存池里（panfrost_indirect_command） */
   const uint64_t args = panfrost_indirect_command(batch, info, indirect);
   if (!args)
      return;

   panfrost_update_active_prim(ctx, &tmp_info);

   ctx->drawid = drawid_offset;

   /* 起始实例在 GPU 写的参数里，命令流把它补到本次绘制的属性描述符表上
    * （pan_csf.c 的 csf_patch_instance_attribs）：表按起始实例 0 打包，并且新发
    * 一份，不改写前面绘制还在读的那份 */
   panfrost_set_base_instance(ctx, 0);
#if PAN_ARCH >= 9
   if (ctx->vertex->per_instance_mask)
      ctx->dirty |= PAN_DIRTY_VERTEX;
#endif

   batch->indices = 0;
   if (info->index_size) {
      struct panfrost_resource *index_buffer =
         pan_resource(info->index.resource);
      panfrost_batch_read_rsrc(batch, index_buffer, MESA_SHADER_VERTEX);
      batch->indices = index_buffer->plane.base;
   }

   panfrost_update_state_3d(batch);
   panfrost_update_shader_state(batch, MESA_SHADER_VERTEX);
   panfrost_update_shader_state(batch, MESA_SHADER_FRAGMENT);
   panfrost_clean_state_3d(ctx);

   /* 流输出目标绑着而顶点着色器带声明的绘制到不了这里，这里不写流输出：几何着色器
    * 模拟开着时在 panfrost_draw_vbo 里改走几何链，关着时在
    * panfrost_draw_indirect_fallback 里回退成直接绘制（硬件 XFB 程序） */
   if (panfrost_batch_skip_rasterization(batch))
      return;

#if PAN_ARCH >= 10
   GENX(csf_launch_draw_indirect_args)(
      batch, &tmp_info, drawid_offset, args,
      indirect->buffer ? indirect->draw_count : 1,
      indirect->buffer ? indirect->stride : 0,
      /* 首个索引在参数里，GPU 从缓冲起点算；越过缓冲末尾的索引读成 0
       * （pan_index_range.h） */
      info->index_size ? pan_index_range_el(info->index.resource->width0, 0,
                                            info->index_size) *
                            info->index_size
                       : 0);
#else
   JOBX(launch_draw_indirect)(batch, &tmp_info, drawid_offset, indirect);
#endif
   batch->draw_count++;

#if PAN_ARCH >= 9
   /* 这份属性描述符表已被命令流改写，之后的绘制另发一份 */
   if (ctx->vertex->per_instance_mask)
      ctx->dirty |= PAN_DIRTY_VERTEX;
#endif
}

static void
panfrost_multi_draw_direct(struct pipe_context *pipe,
                           const struct pipe_draw_info *info,
                           unsigned drawid_offset,
                           const struct pipe_draw_start_count_bias *draws,
                           unsigned num_draws)
{
   struct panfrost_context *ctx = pan_context(pipe);
   struct panfrost_batch *batch = prepare_draw(pipe, info);
   if (!batch) {
      mesa_loge("prepare_draw failed");
      return;
   }

   struct pipe_draw_info tmp_info = *info;
   unsigned drawid = drawid_offset;

   for (unsigned i = 0; i < num_draws; i++) {
      panfrost_single_draw_direct(batch, &tmp_info, drawid, &draws[i]);

      if (tmp_info.increment_draw_id) {
         ctx->dirty |= PAN_DIRTY_DRAWID;
         drawid++;
      }
   }
}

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
static void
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
static bool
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
static void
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
static void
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

/* 这一笔送光栅化的三角形是否按非实心填充画（线框或点，pan_sidefx.h 的
 * pan_polygon_fill_mode 不是 FILL）。下文的"线框"一词同时指这两种填充模式。
 * reduced 是送光栅化的图元（u_reduced_prim）：功能规范 15.13 节 "Only triangles
 * reaching the rasterizer are affected by fill mode"，点与线不受填充模式影响。 */
static bool
panfrost_wireframe_triangles(const struct panfrost_context *ctx,
                             enum mesa_prim reduced)
{
   return ctx->rasterizer && reduced == MESA_PRIM_TRIANGLES &&
          pan_polygon_fill_mode(ctx->rasterizer->base.fill_front,
                                ctx->rasterizer->base.fill_back) !=
             PIPE_POLYGON_MODE_FILL;
}

/* 原因行里的填充模式名 */
static const char *
panfrost_fill_mode_name(const struct panfrost_context *ctx)
{
   if (!ctx->rasterizer)
      return "FILL";

   switch (pan_polygon_fill_mode(ctx->rasterizer->base.fill_front,
                                 ctx->rasterizer->base.fill_back)) {
   case PIPE_POLYGON_MODE_LINE:
      return "LINE";
   case PIPE_POLYGON_MODE_POINT:
      return "POINT";
   default:
      return "FILL";
   }
}

/* 几何槽里的应用几何着色器送光栅化的是不是三角形：输出三角形带，且 RasterizedStream
 * 是它写的一条流（不光栅化时没有要按线框画的三角形） */
static bool
panfrost_app_gs_rasterizes_triangles(const struct panfrost_context *ctx)
{
   const struct panfrost_uncompiled_shader *gs =
      ctx->uncompiled[MESA_SHADER_GEOMETRY];

   return gs && gs->nir->info.stage == MESA_SHADER_GEOMETRY &&
          u_reduced_prim(gs->nir->info.gs.output_primitive) ==
             MESA_PRIM_TRIANGLES &&
          !panfrost_gs_rasterized_stream_off(ctx);
}

/* 几何着色器模拟关着（RK_GS=0）时线框与点填充按实心画，限次写原因：头 4 次之后每
 * 1024 次一行。 */
static void
panfrost_wireframe_drawn_filled(const struct panfrost_context *ctx,
                                const struct pipe_draw_info *info,
                                unsigned count)
{
   static unsigned log_cnt;
   const unsigned n = p_atomic_inc_return(&log_cnt);

   if (n <= 4 || (n % 1024) == 0)
      mesa_logw("panfrost: fill mode %s not applied, triangles drawn solid: "
                "geometry shader emulation is off (RK_GS=0) (mode %s, %u "
                "vertices x %u instances; #%u of this kind)",
                panfrost_fill_mode_name(ctx), u_prim_name(info->mode), count,
                info->instance_count, n);
}

/* 线框两遍画（pan_sidefx.h 的 pan_wireframe_passes）时，几何链之前的阶段在捕获遍与
 * 光栅遍各执行一次。它们写外部内存时写会多一次，限次写一行原因（阶段与次数）。
 * stages 是写外部内存的阶段名，NULL 表示没有。 */
static void
panfrost_wireframe_rerun(const struct pipe_draw_info *info, unsigned count,
                         const char *stages)
{
   static unsigned log_cnt;

   if (!stages)
      return;

   const unsigned n = p_atomic_inc_return(&log_cnt);

   if (n <= 4 || (n % 1024) == 0)
      mesa_logw("panfrost: wireframe draw with stream output, side effects or a"
                " statistics query drawn in two passes: the %s memory writes"
                " run once in each pass (mode %s, %u vertices x %u instances;"
                " #%u of this kind)",
                stages, u_prim_name(info->mode), count, info->instance_count, n);
}

/* 线框光栅遍：管线统计查询先摘下（统计由捕获遍记，两遍画时才摘；一遍画时照记），
 * 画完挂回 */
struct panfrost_wireframe_raster {
   struct panfrost_query *stats;
   bool muted;
};

static struct panfrost_wireframe_raster
panfrost_wireframe_raster_begin(struct panfrost_context *ctx,
                                enum pan_wireframe_passes passes)
{
   struct panfrost_wireframe_raster r = {
      .stats = ctx->pipeline_stats_query,
      .muted = passes == PAN_WIREFRAME_TWO_PASSES,
   };

   if (r.muted)
      ctx->pipeline_stats_query = NULL;
   return r;
}

static void
panfrost_wireframe_raster_end(struct panfrost_context *ctx,
                              const struct panfrost_wireframe_raster *r)
{
   if (r->muted)
      ctx->pipeline_stats_query = r->stats;
}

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
static void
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

static void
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
static bool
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
static bool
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

static void
panfrost_draw_vbo(struct pipe_context *pipe, const struct pipe_draw_info *info,
                  unsigned drawid_offset,
                  const struct pipe_draw_indirect_info *indirect,
                  const struct pipe_draw_start_count_bias *draws,
                  unsigned num_draws)
{
   MESA_TRACE_FUNC();

   struct panfrost_context *ctx = pan_context(pipe);

   if (!panfrost_render_condition_check(ctx))
      return;

   /* 间接绘制的唯一回退点：GPU 读不了参数的形态在这里换成直接绘制再进来 */
   if (indirect &&
       panfrost_draw_indirect_fallback(pipe, info, drawid_offset, indirect))
      return;

   /* 补丁拓扑整类在这里分流，其余绘制的路径不受影响：pan_draw_mode 没有补丁
    * 拓扑的硬件图元分支（pan_cmdstream.h，只列了点、线、三角形几族），普通
    * 绘制路径走到派发会撞 UNREACHABLE。细分开关没开时在 panfrost_tess_draw_vbo 里
    * 不画并限次写原因。 */
   /* 管线统计的输入装配统计在细分与几何链之前记（被谓词跳过的绘制不算，所以放在
    * 条件渲染检查之后）：补丁绘制记补丁数与外壳调用数，两格 C 由链上的内核写 */
   if (info->mode == MESA_PRIM_PATCHES) {
#if PAN_ARCH >= 10
      if (panfrost_ia_stats_active(ctx))
         panfrost_ia_stats(ctx, info, indirect, draws, num_draws,
                           PAN_IA_STATS_PATCHES);
#endif
      ctx->draw_calls++;
      panfrost_tess_draw_vbo(pipe, info, drawid_offset, indirect, draws,
                             num_draws);
      return;
   }

   struct panfrost_uncompiled_shader *gs_slot =
      ctx->uncompiled[MESA_SHADER_GEOMETRY];
   const bool app_gs = gs_slot != NULL;
   const bool gs_on = pan_screen(pipe->screen)->gs_enabled;
   const unsigned count = !indirect && num_draws ? draws[0].count : 0;

   /* 没有应用几何着色器时要不要绑内部直通几何着色器（选路见 pan_sidefx.h 的
    * pan_draw_gs_route）：写外部内存的顶点着色器、不带几何着色器的邻接拓扑与带流输出
    * 的顶点着色器（照 asahi 的 agx_needs_passthrough_gs 与 PanVK）。 */
   struct panfrost_uncompiled_shader *vs_cso =
      ctx->uncompiled[MESA_SHADER_VERTEX];
   const bool vs_so = vs_cso && vs_cso->stream_output.num_outputs &&
                      panfrost_gs_so_bound_slots(ctx) != 0;
   const enum pan_draw_gs_route route = pan_draw_gs_route(
      app_gs, vs_cso ? vs_cso->writes_external_memory : false,
      mesa_prim_has_adjacency(info->mode), vs_so, gs_on);

   /* 线框：送光栅化的是三角形（没有应用几何着色器时看绘制拓扑，有时看它的输出）且
    * 填充模式为 LINE 或 POINT 时，按 pan_wireframe_passes 一遍或两遍画。光栅遍的
    * 几何着色器来源是顶点着色器（多边形模式几何着色器，输入取绘制拓扑分解后的三角形或带邻接的
    * 三角形）或应用几何着色器（线框几何着色器）。 */
   const bool wireframe =
      app_gs ? panfrost_app_gs_rasterizes_triangles(ctx) &&
                  panfrost_wireframe_triangles(ctx, MESA_PRIM_TRIANGLES)
             : panfrost_wireframe_triangles(ctx, u_reduced_prim(info->mode));
   enum pan_wireframe_passes passes = pan_wireframe_passes(
      wireframe, gs_on, app_gs ? gs_slot->stream_output.num_outputs != 0 : vs_so,
      app_gs, app_gs && gs_slot->writes_external_memory,
      ctx->pipeline_stats_query != NULL);
   struct panfrost_uncompiled_shader *raster_gs = NULL;

   if (passes == PAN_WIREFRAME_FILLED) {
      panfrost_wireframe_drawn_filled(ctx, info, count);
   } else if (passes != PAN_WIREFRAME_NONE) {
      raster_gs = panfrost_gs_polygon_mode_state(
         ctx, app_gs ? gs_slot : vs_cso,
         app_gs || !vs_cso ? 0 : vs_cso->vs_sw_outputs,
         u_decomposed_prim(info->mode), info, count);
      /* 无法创建：原因已写，按实心画 */
      if (!raster_gs)
         passes = PAN_WIREFRAME_NONE;
   }

   /* 经几何链执行的绘制（应用几何着色器、改路的内部直通、线框的光栅遍）：C 由 pre-GS
    * 的 GPU 计数给 */
   const bool gs = app_gs || route != PAN_DRAW_GS_NONE || raster_gs;

   /* 输入装配统计：经几何链的绘制两格 C 由 pre-GS 写，其余由统计内核按输入装配的
    * 图元数写。内部绘制（u_blitter 的清除 / 拷贝等）不记（PS 走遮挡查询，内部绘制
    * 期间由 panfrost_occlusion_query_active 摘掉）。 */
#if PAN_ARCH >= 10
   if (panfrost_ia_stats_active(ctx))
      panfrost_ia_stats(ctx, info, indirect, draws, num_draws,
                        gs ? PAN_IA_STATS_GS_CHAIN : PAN_IA_STATS_DIRECT);
#endif

   /* 线框：两遍画时先仍然走一遍几何链只丢弃光栅化（捕获遍：流输出、内存写与统计），
    * 再绑光栅遍的几何着色器画线。两遍画只在有流输出（没有应用几何着色器时就是改路的
    * 直通）或应用几何着色器时发生，捕获遍因此总在几何链上 */
   if (raster_gs) {
      ctx->draw_calls++;

      if (passes == PAN_WIREFRAME_TWO_PASSES) {
         assert(app_gs || route == PAN_DRAW_GS_PASSTHROUGH);
         panfrost_wireframe_rerun(
            info, count,
            vs_cso && vs_cso->writes_external_memory ? "vertex shader" : NULL);

         ctx->wireframe_capture = true;
         panfrost_gs_route_draw(pipe, route, info, drawid_offset, indirect,
                                draws, num_draws);
         ctx->wireframe_capture = false;
      }

      const struct panfrost_wireframe_raster r =
         panfrost_wireframe_raster_begin(ctx, passes);

      panfrost_gs_bound_draw(pipe, raster_gs, true, info, drawid_offset,
                             indirect, draws, num_draws);
      panfrost_wireframe_raster_end(ctx, &r);
      return;
   }

   /* 绑着几何着色器（GS 默认打开，RK_GS=0 关闭）：几何着色器的派发链，见
    * panfrost_gs_draw_vbo。改路的绘制先绑内部几何着色器，再走同一条派发链 */
   if (gs) {
      ctx->draw_calls++;
      panfrost_gs_route_draw(pipe, route, info, drawid_offset, indirect, draws,
                             num_draws);
      return;
   }

   /* 不带几何着色器的邻接拓扑走到这里只有一种情形：几何着色器模拟关着（RK_GS=0），
    * 没有内部直通几何着色器可绑，硬件没有邻接图元。不画并写原因 */
   if (mesa_prim_has_adjacency(info->mode)) {
      static unsigned log_cnt;
      if (p_atomic_inc_return(&log_cnt) <= 4 || (log_cnt % 1024) == 0)
         mesa_logw("panfrost: draw with adjacency topology %s and no geometry "
                   "shader skipped: geometry shader emulation is off (RK_GS=0), "
                   "%u vertices x %u instances (#%u of this kind)",
                   u_prim_name(info->mode),
                   !indirect && num_draws ? draws[0].count : 0,
                   info->instance_count, log_cnt);
      return;
   }

   /* 顶点或片元槽没有可用的变体：删掉仍绑着的着色器时 panfrost_delete_shader_state
    * 把它所在那一级的槽清空，前端没有重绑就画。直接绘制按 ctx->prog[] 取 info，
    * 不画并写原因（几何链在 pan_gs.c 的绘制形态判定里同样挡下） */
   if (!ctx->prog[MESA_SHADER_VERTEX] || !ctx->prog[MESA_SHADER_FRAGMENT]) {
      static unsigned log_cnt;
      if (p_atomic_inc_return(&log_cnt) <= 4 || (log_cnt % 1024) == 0)
         mesa_logw("panfrost: draw skipped: no compiled %s shader bound "
                   "(vertex %p, fragment %p), mode %s, %u vertices x %u "
                   "instances (#%u of this kind)",
                   !ctx->prog[MESA_SHADER_VERTEX] ? "vertex" : "fragment",
                   (void *)ctx->prog[MESA_SHADER_VERTEX],
                   (void *)ctx->prog[MESA_SHADER_FRAGMENT],
                   u_prim_name(info->mode),
                   !indirect && num_draws ? draws[0].count : 0,
                   info->instance_count, log_cnt);
      return;
   }

   ctx->draw_calls++;

   if (indirect) {
      assert(num_draws == 1);
      panfrost_draw_indirect(pipe, info, drawid_offset, indirect);
   } else {
      panfrost_multi_draw_direct(pipe, info, drawid_offset, draws, num_draws);
   }
}

/* Launch grid is the compute equivalent of draw_vbo, so in this routine, we
 * construct the COMPUTE job and some of its payload.
 */

static void
panfrost_launch_grid_on_batch(struct pipe_context *pipe,
                              struct panfrost_batch *batch,
                              const struct pipe_grid_info *info)
{
   struct panfrost_context *ctx = pan_context(pipe);

   util_dynarray_foreach(&ctx->global_buffers, struct pipe_resource *, res) {
      if (!*res)
         continue;

      struct panfrost_resource *buffer = pan_resource(*res);
      panfrost_batch_write_rsrc(batch, buffer, MESA_SHADER_COMPUTE);
   }

   if (info->indirect && !PAN_GPU_SUPPORTS_DISPATCH_INDIRECT) {
      struct pipe_transfer *transfer;
      uint32_t *params =
         pipe_buffer_map_range(pipe, info->indirect, info->indirect_offset,
                               3 * sizeof(uint32_t), PIPE_MAP_READ, &transfer);

      struct pipe_grid_info direct = *info;
      direct.indirect = NULL;
      direct.grid[0] = params[0];
      direct.grid[1] = params[1];
      direct.grid[2] = params[2];
      pipe_buffer_unmap(pipe, transfer);

      if (params[0] && params[1] && params[2])
         panfrost_launch_grid_on_batch(pipe, batch, &direct);

      return;
   }

   ctx->compute_grid = info;

   /* Conservatively assume workgroup size changes every launch */
   ctx->dirty |= PAN_DIRTY_PARAMS;

   panfrost_update_shader_state(batch, MESA_SHADER_COMPUTE);

   /* We want our compute thread descriptor to be per job.
    * Save the global one, and restore it when we're done emitting
    * the job.
    */
   uint64_t saved_tls = batch->tls.gpu;
   batch->tls.gpu = panfrost_emit_shared_memory(batch, info);

   /* 0 = 线程栈块或工作组共享内存块没建出来（panfrost_emit_shared_memory
    * 两条失败路都回它；原因行由 pan_job.c 的 panfrost_batch_get_temp_mem 写）。
    * 这时 TSD_0 会是 0，着色器对 TLS / 共享内存的访问落在地址 0 加偏移。开发板
    * 页错误的 va 0x5540 / 0x5580 与之相符 [推断]：工作组共享内存的实例步长是
    * pan_wls_adjust_size(wls_size)，wls_size 0x540 调成 0x800，地址正是
    * 0x540 + 10 × 0x800（第 10 个实例、着色器访问的 0x540 偏移）。开发板日志里没有
    * "block NOT allocated" 那一行，成因按候选处理，这一行日志用来确认。
    * 不派发并恢复本批原有的 TLS 描述符：不恢复的话，同一批后面的绘制/派发还会
    * 拿 0 当 TSD_0（正是要防的页错误），也会被 csf_launch_grid 的挡板误判 */
   if (batch->tls.gpu == 0) {
      static unsigned n;

      if (p_atomic_inc_return(&n) <= 8) {
         struct panfrost_compiled_shader *ss =
            batch->ctx->prog[MESA_SHADER_COMPUTE];

         mesa_loge("panfrost: compute launch skipped: no TLS/shared memory "
                   "block (group %u, tls %u bytes per thread, wls %u + %u bytes, "
                   "grid %ux%ux%u, workgroup %ux%ux%u, failure %u)",
                   batch->ctx->csf.group_handle, ss->info.tls_size,
                   ss->info.wls_size, info->variable_shared_mem, info->grid[0],
                   info->grid[1], info->grid[2], info->block[0], info->block[1],
                   info->block[2], n);
      }
      batch->tls.gpu = saved_tls;
      panfrost_context_note_failed_submit(batch->ctx,
                                          "compute TLS block not allocated");
      return;
   }

   /* if indirect, mark the indirect buffer as being read */
   if (info->indirect)
      panfrost_batch_read_rsrc(batch, pan_resource(info->indirect), MESA_SHADER_COMPUTE);

   /* launch it */
   JOBX(launch_grid)(batch, info);
   batch->compute_count++;
   batch->tls.gpu = saved_tls;
}

static void
panfrost_launch_grid(struct pipe_context *pipe,
                     const struct pipe_grid_info *info)
{
   struct panfrost_context *ctx = pan_context(pipe);

   /* XXX - shouldn't be necessary with working memory barriers. Affected
    * test: KHR-GLES31.core.compute_shader.pipeline-post-xfb */
   panfrost_flush_all_batches(ctx, "Launch grid pre-barrier");

   struct panfrost_batch *batch = panfrost_get_batch_for_fbo(ctx);
   const struct pan_launch_guard_input guard = {
      .batch = batch,
      .is_init = ctx->csf.is_init,
      .group_handle = ctx->csf.group_handle,
   };

   /* 重建失败后的上下文没有可提交的组，建批返回空指针。用空批次登记全局
    * 缓冲会读到无效的批次；按提交失败收尾，由随后的栅栏快照报错。 */
   if (pan_launch_guard_action(&guard) == PAN_LAUNCH_GUARD_REFUSE) {
      static uint32_t refused;
      if (p_atomic_inc_return(&refused) <= 8)
         mesa_loge("panfrost: compute launch skipped (%s): group %u, "
                   "context point %llu, is_init %d",
                   pan_launch_guard_refusal_reason(&guard),
                   guard.group_handle, (unsigned long long)ctx->point,
                   (int)guard.is_init);
      panfrost_context_note_failed_submit(ctx,
                                          pan_launch_guard_refusal_reason(&guard));
      panfrost_flush_all_batches(ctx, "Launch grid refused");
      return;
   }

   panfrost_launch_grid_on_batch(pipe, batch, info);

   panfrost_flush_all_batches(ctx, "Launch grid post-barrier");
}

#define AFBC_BLOCK_ALIGN 16

static void
panfrost_launch_afbc_conv_shader(struct panfrost_batch *batch, void *cso,
                                 struct pipe_constant_buffer *cbuf,
                                 unsigned nr_blocks)
{
   struct pipe_context *pctx = &batch->ctx->base;
   void *saved_cso = NULL;
   struct pipe_constant_buffer saved_const = {};
   struct pipe_grid_info grid = {
      .block[0] = 1,
      .block[1] = 1,
      .block[2] = 1,
      .grid[0] = nr_blocks,
      .grid[1] = 1,
      .grid[2] = 1,
   };

   struct panfrost_constant_buffer *pbuf =
      &batch->ctx->constant_buffer[MESA_SHADER_COMPUTE];
   saved_cso = batch->ctx->uncompiled[MESA_SHADER_COMPUTE];
   util_copy_constant_buffer(&pbuf->cb[0], &saved_const);

   pctx->bind_compute_state(pctx, cso);
   pctx->set_constant_buffer(pctx, MESA_SHADER_COMPUTE, 0, cbuf);

   panfrost_launch_grid_on_batch(pctx, batch, &grid);

   pctx->bind_compute_state(pctx, saved_cso);
   pctx->set_constant_buffer(pctx, MESA_SHADER_COMPUTE, 0, &saved_const);
}

#define LAUNCH_AFBC_CONV_SHADER(name, batch, rsrc, consts, nr_blocks)          \
   struct pan_mod_convert_shader_data *shaders =                               \
      panfrost_get_afbc_pack_shaders(batch->ctx, rsrc, AFBC_BLOCK_ALIGN);      \
   struct pipe_constant_buffer constant_buffer = {                             \
      .buffer_size = sizeof(consts),                                           \
      .user_buffer = &consts,                                                  \
   };                                                                          \
   panfrost_launch_afbc_conv_shader(batch, shaders->afbc.name##_cso,           \
                                    &constant_buffer, nr_blocks);

static void
panfrost_afbc_size(struct panfrost_batch *batch, struct panfrost_resource *src,
                   struct panfrost_bo *layout, unsigned offset,
                   unsigned level)
{
   MESA_TRACE_FUNC();

   struct pan_image_slice_layout *slice = &src->plane.layout.slices[level];
   struct panfrost_afbc_size_info consts = {
      .src = src->plane.base + slice->offset_B,
      .layout = layout->ptr.gpu + offset,
   };
   unsigned stride_sb = pan_afbc_stride_blocks(src->image.props.format,
                                               src->image.props.modifier,
                                               slice->afbc.header.row_stride_B);
   unsigned nr_sblocks =
      stride_sb * pan_afbc_height_blocks(src->image.props.format,
                     src->image.props.modifier,
                     u_minify(src->image.props.extent_px.height, level));

   panfrost_batch_read_rsrc(batch, src, MESA_SHADER_COMPUTE);
   panfrost_batch_write_bo(batch, layout, MESA_SHADER_COMPUTE);

   LAUNCH_AFBC_CONV_SHADER(size, batch, src, consts, nr_sblocks);
}

static void
panfrost_afbc_pack(struct panfrost_batch *batch, struct panfrost_resource *src,
                   struct panfrost_bo *dst,
                   struct pan_image_slice_layout *dst_slice,
                   struct panfrost_bo *layout, unsigned layout_offset_B,
                   unsigned level)
{
   MESA_TRACE_FUNC();

   struct panfrost_device *dev = pan_device(src->base.screen);
   struct pan_image_slice_layout *src_slice = &src->plane.layout.slices[level];
   unsigned src_stride_sb = pan_afbc_stride_blocks(src->image.props.format,
      src->image.props.modifier, src_slice->afbc.header.row_stride_B);
   unsigned dst_stride_sb = pan_afbc_stride_blocks(src->image.props.format,
      src->image.props.modifier, dst_slice->afbc.header.row_stride_B);
   unsigned nr_sblocks =
      src_stride_sb * pan_afbc_height_blocks(src->image.props.format,
                         src->image.props.modifier,
                         u_minify(src->image.props.extent_px.height, level));
   struct panfrost_afbc_pack_info consts = {
      .src = src->plane.base + src_slice->offset_B,
      .dst = dst->ptr.gpu + dst_slice->offset_B,
      .layout = layout->ptr.gpu + layout_offset_B,
      .header_size =
         pan_afbc_body_offset(dev->arch, src->image.props.modifier,
                              src_slice->afbc.header.surface_size_B),
      .src_stride = src_stride_sb,
      .dst_stride = dst_stride_sb,
   };

   panfrost_batch_read_rsrc(batch, src, MESA_SHADER_COMPUTE);
   panfrost_batch_write_bo(batch, dst, MESA_SHADER_COMPUTE);
   panfrost_batch_add_bo(batch, layout, MESA_SHADER_COMPUTE);

   LAUNCH_AFBC_CONV_SHADER(pack, batch, src, consts, nr_sblocks);
}

static void
panfrost_mtk_detile_compute(struct panfrost_context *ctx, struct pipe_blit_info *info)
{
   MESA_TRACE_FUNC();

   struct pipe_context *pipe = &ctx->base;
   struct pipe_resource *y_src = info->src.resource;
   struct pipe_resource *uv_src = y_src->next;
   struct pipe_resource *y_dst = info->dst.resource;
   struct pipe_resource *uv_dst = y_dst->next;

   unsigned width = info->src.box.width;
   unsigned height = info->src.box.height;

   /* 4 images: y_src, uv_src, y_dst, uv_dst */
   struct pipe_image_view image[4] = { 0 };

   if (!uv_src) {
      /* single plane conversion; this must be R8 or R8G8 */
      assert(!uv_dst);
      if (y_src->format == PIPE_FORMAT_R8G8_UNORM) {
         /* R8G8 would be the single chroma plane of an image */
         /* adjust for dimensions of original luma plane */
         width *= 2;
         height *= 2;
         uv_src = y_src;
         uv_dst = y_dst;
         y_src = y_dst = NULL;
      }
   }

   /* We're not supposed to create views with a format whose size doesn't match
    * the image format. */
   struct panfrost_resource y_src_save;
   struct panfrost_resource uv_src_save;
   struct panfrost_resource y_dst_save;
   struct panfrost_resource uv_dst_save;

   panfrost_resource_change_format(pan_resource(y_src),
                                   PIPE_FORMAT_R8G8B8A8_UINT, &y_src_save);
   panfrost_resource_change_format(pan_resource(uv_src),
                                   PIPE_FORMAT_R8G8B8A8_UINT, &uv_src_save);
   panfrost_resource_change_format(pan_resource(y_dst),
                                   PIPE_FORMAT_R8G8B8A8_UINT, &y_dst_save);
   panfrost_resource_change_format(pan_resource(uv_dst),
                                   PIPE_FORMAT_R8G8B8A8_UINT, &uv_dst_save);

   struct panfrost_mtk_detile_info consts = {
      .height = height,
      /* The copy width is expressed for an R8_UNORM resource, but we
       * changed the format into RGBA8_UINT, so we need to adjust the width if
       * we want the shader-side bound check to do its job. */
      .width = width / 4,
   };

   if (y_src) {
      consts.src_y_row_stride_tl =
         pan_resource(y_src)->image.props.extent_px.height /
         DIV_ROUND_UP(y_src->height0, 32);
   }

   if (uv_src) {
      consts.src_uv_row_stride_tl =
         pan_resource(uv_src)->image.props.extent_px.height /
         DIV_ROUND_UP(uv_src->height0, 16);
   }

   image[0].resource = y_src;
   image[0].format = PIPE_FORMAT_R8G8B8A8_UINT;
   image[0].shader_access = image[0].access = PIPE_IMAGE_ACCESS_READ;
   image[0].u.tex.level = info->src.level;
   image[0].u.tex.first_layer = 0;
   image[0].u.tex.last_layer = y_src ? (unsigned)(y_src->array_size - 1) : 0;

   image[1].resource = uv_src;
   image[1].format = PIPE_FORMAT_R8G8B8A8_UINT;
   image[1].shader_access = image[1].access = PIPE_IMAGE_ACCESS_READ;
   image[1].u.tex.level = info->src.level;
   image[1].u.tex.first_layer = 0;
   image[1].u.tex.last_layer = uv_src ? (unsigned)(uv_src->array_size - 1) : 0;

   image[2].resource = y_dst;
   image[2].format = PIPE_FORMAT_R8G8B8A8_UINT;
   image[2].shader_access = image[2].access = PIPE_IMAGE_ACCESS_WRITE;
   image[2].u.tex.level = info->dst.level;
   image[2].u.tex.first_layer = 0;
   image[2].u.tex.last_layer = y_dst ? (unsigned)(y_dst->array_size - 1) : 0;

   image[3].resource = uv_dst;
   image[3].format = PIPE_FORMAT_R8G8B8A8_UINT;
   image[3].shader_access = image[3].access = PIPE_IMAGE_ACCESS_WRITE;
   image[3].u.tex.level = info->dst.level;
   image[3].u.tex.first_layer = 0;
   image[3].u.tex.last_layer = uv_dst ? (unsigned)(uv_dst->array_size - 1) : 0;

   panfrost_flush_all_batches(ctx, "mtk_detile pre-barrier");

   struct panfrost_batch *batch = panfrost_get_batch_for_fbo(ctx);
   pipe->set_shader_images(pipe, MESA_SHADER_COMPUTE, 0, 4, 0, image);

   /* launch the compute shader */
   struct pan_mod_convert_shader_data *shader =
      panfrost_get_mtk_detile_shader(ctx, y_src != NULL, uv_src != NULL);
   struct pipe_constant_buffer cbuf = {
      .buffer_size = sizeof(consts),
      .user_buffer = &consts};

   struct pipe_grid_info grid_info = {
      .block[0] = 4,
      .last_block[0] = (width / 4) % 4,
      .block[1] = 16,
      .last_block[1] = (height / 2) % 16,
      .block[2] = 1,
      .last_block[2] = 0,
      .grid[0] = DIV_ROUND_UP(width / 4, 4),
      .grid[1] = DIV_ROUND_UP(height / 2, 16),
      .grid[2] = 1,
   };

   struct pipe_constant_buffer saved_const = {};
   struct panfrost_constant_buffer *pbuf =
      &batch->ctx->constant_buffer[MESA_SHADER_COMPUTE];
   void *saved_cso = batch->ctx->uncompiled[MESA_SHADER_COMPUTE];
   void *cso = shader->mtk_tiled.detile_cso;
   util_copy_constant_buffer(&pbuf->cb[0], &saved_const);

   pipe->bind_compute_state(pipe, cso);
   pipe->set_constant_buffer(pipe, MESA_SHADER_COMPUTE, 0, &cbuf);

   panfrost_launch_grid_on_batch(pipe, batch, &grid_info);

   pipe->bind_compute_state(pipe, saved_cso);
   pipe->set_constant_buffer(pipe, MESA_SHADER_COMPUTE, 0, &saved_const);

   panfrost_resource_restore_format(pan_resource(y_src), &y_src_save);
   panfrost_resource_restore_format(pan_resource(uv_src), &uv_src_save);
   panfrost_resource_restore_format(pan_resource(y_dst), &y_dst_save);
   panfrost_resource_restore_format(pan_resource(uv_dst), &uv_dst_save);
}

static void *
panfrost_create_rasterizer_state(struct pipe_context *pctx,
                                 const struct pipe_rasterizer_state *cso)
{
   struct panfrost_rasterizer *so = CALLOC_STRUCT(panfrost_rasterizer);

   so->base = *cso;

#if PAN_ARCH <= 7
   pan_pack(&so->multisample, MULTISAMPLE_MISC, cfg) {
      cfg.multisample_enable = cso->multisample;
      cfg.fixed_function_near_discard = cso->depth_clip_near;
      cfg.fixed_function_far_discard = cso->depth_clip_far;
      cfg.fixed_function_depth_range_fixed = !cso->depth_clamp;
      cfg.shader_depth_range_fixed = true;
   }

   pan_pack(&so->stencil_misc, STENCIL_MASK_MISC, cfg) {
      cfg.front_facing_depth_bias = cso->offset_tri;
      cfg.back_facing_depth_bias = cso->offset_tri;
      cfg.aligned_line_ends = !cso->line_rectangular;
   }
#endif

   return so;
}

#if PAN_ARCH >= 9
/*
 * Given a pipe_vertex_element, pack the corresponding Valhall attribute
 * descriptor. This function is called at CSO create time.
 */
static void
panfrost_pack_attribute(struct panfrost_device *dev,
                        const struct pipe_vertex_element el,
                        unsigned base_instance,
                        struct mali_attribute_packed *out)
{
   pan_pack(out, ATTRIBUTE, cfg) {
      cfg.table = PAN_TABLE_ATTRIBUTE_BUFFER;
      cfg.frequency = (el.instance_divisor > 0)
                         ? MALI_ATTRIBUTE_FREQUENCY_INSTANCE
                         : MALI_ATTRIBUTE_FREQUENCY_VERTEX;
      cfg.format = GENX(pan_format_from_pipe_format)(el.src_format)->hw;
      /* 起始实例只作用在每实例属性上（panfrost_emit_vertex_data） */
      cfg.offset = el.src_offset +
                   (el.instance_divisor ? base_instance * el.src_stride : 0);
      cfg.buffer_index = el.vertex_buffer_index;
      cfg.stride = el.src_stride;

      if (el.instance_divisor == 0) {
         /* Per-vertex */
         cfg.attribute_type = MALI_ATTRIBUTE_TYPE_1D;
         cfg.frequency = MALI_ATTRIBUTE_FREQUENCY_VERTEX;
         cfg.offset_enable = true;
      } else if (util_is_power_of_two_or_zero(el.instance_divisor)) {
         /* Per-instance, POT divisor */
         cfg.attribute_type = MALI_ATTRIBUTE_TYPE_1D_POT_DIVISOR;
         cfg.frequency = MALI_ATTRIBUTE_FREQUENCY_INSTANCE;
         cfg.divisor_r = __builtin_ctz(el.instance_divisor);
      } else {
         /* Per-instance, NPOT divisor */
         cfg.attribute_type = MALI_ATTRIBUTE_TYPE_1D_NPOT_DIVISOR;
         cfg.frequency = MALI_ATTRIBUTE_FREQUENCY_INSTANCE;

         cfg.divisor_d = pan_compute_npot_divisor(
            el.instance_divisor, &cfg.divisor_r, &cfg.divisor_e);
      }
   }
}
#endif

static void *
panfrost_create_vertex_elements_state(struct pipe_context *pctx,
                                      unsigned num_elements,
                                      const struct pipe_vertex_element *elements)
{
   struct panfrost_vertex_state *so = CALLOC_STRUCT(panfrost_vertex_state);
   UNUSED struct panfrost_device *dev = pan_device(pctx->screen);

   so->num_elements = num_elements;
   memcpy(so->pipe, elements, sizeof(*elements) * num_elements);

   for (unsigned i = 0; i < num_elements; ++i)
      so->strides[elements[i].vertex_buffer_index] = elements[i].src_stride;
#if PAN_ARCH >= 9
   for (unsigned i = 0; i < num_elements; ++i) {
      panfrost_pack_attribute(dev, elements[i], 0, &so->attributes[i]);
      if (elements[i].instance_divisor)
         so->per_instance_mask |= BITFIELD_BIT(i);
   }
#else
   /* Assign attribute buffers corresponding to the vertex buffers, keyed
    * for a particular divisor since that's how instancing works on Mali */
   for (unsigned i = 0; i < num_elements; ++i) {
      so->element_buffer[i] = pan_assign_vertex_buffer(
         so->buffers, &so->nr_bufs, elements[i].vertex_buffer_index,
         elements[i].instance_divisor);
      if (elements[i].instance_divisor)
         so->attr_depends_on_base_instance_mask |= BITFIELD_BIT(i);
   }

   for (int i = 0; i < num_elements; ++i) {
      enum pipe_format fmt = elements[i].src_format;
      so->formats[i] = GENX(pan_format_from_pipe_format)(fmt)->hw;

      assert(MALI_EXTRACT_INDEX(so->formats[i]) && "format must be supported");
   }

   /* Let's also prepare vertex builtins */
   so->formats[PAN_VERTEX_ID] =
      GENX(pan_format_from_pipe_format)(PIPE_FORMAT_R32_UINT)->hw;
   so->formats[PAN_INSTANCE_ID] =
      GENX(pan_format_from_pipe_format)(PIPE_FORMAT_R32_UINT)->hw;
#endif

   return so;
}

static inline unsigned
pan_pipe_to_stencil_op(enum pipe_stencil_op in)
{
   switch (in) {
   case PIPE_STENCIL_OP_KEEP:
      return MALI_STENCIL_OP_KEEP;
   case PIPE_STENCIL_OP_ZERO:
      return MALI_STENCIL_OP_ZERO;
   case PIPE_STENCIL_OP_REPLACE:
      return MALI_STENCIL_OP_REPLACE;
   case PIPE_STENCIL_OP_INCR:
      return MALI_STENCIL_OP_INCR_SAT;
   case PIPE_STENCIL_OP_DECR:
      return MALI_STENCIL_OP_DECR_SAT;
   case PIPE_STENCIL_OP_INCR_WRAP:
      return MALI_STENCIL_OP_INCR_WRAP;
   case PIPE_STENCIL_OP_DECR_WRAP:
      return MALI_STENCIL_OP_DECR_WRAP;
   case PIPE_STENCIL_OP_INVERT:
      return MALI_STENCIL_OP_INVERT;
   default:
      UNREACHABLE("Invalid stencil op");
   }
}

#if PAN_ARCH <= 7
static inline void
pan_pipe_to_stencil(const struct pipe_stencil_state *in,
                    struct mali_stencil_packed *out)
{
   pan_pack(out, STENCIL, s) {
      s.mask = in->valuemask;
      s.compare_function = (enum mali_func)in->func;
      s.stencil_fail = pan_pipe_to_stencil_op(in->fail_op);
      s.depth_fail = pan_pipe_to_stencil_op(in->zfail_op);
      s.depth_pass = pan_pipe_to_stencil_op(in->zpass_op);
   }
}
#endif

static bool
pipe_zs_always_passes(const struct pipe_depth_stencil_alpha_state *zsa)
{
   if (zsa->depth_enabled && zsa->depth_func != PIPE_FUNC_ALWAYS)
      return false;

   if (zsa->stencil[0].enabled && zsa->stencil[0].func != PIPE_FUNC_ALWAYS)
      return false;

   if (zsa->stencil[1].enabled && zsa->stencil[1].func != PIPE_FUNC_ALWAYS)
      return false;

   return true;
}

static void *
panfrost_create_depth_stencil_state(
   struct pipe_context *pipe, const struct pipe_depth_stencil_alpha_state *zsa)
{
   struct panfrost_zsa_state *so = CALLOC_STRUCT(panfrost_zsa_state);
   so->base = *zsa;

   const struct pipe_stencil_state front = zsa->stencil[0];
   const struct pipe_stencil_state back =
      zsa->stencil[1].enabled ? zsa->stencil[1] : front;

   enum mali_func depth_func =
      zsa->depth_enabled ? (enum mali_func)zsa->depth_func : MALI_FUNC_ALWAYS;

   /* Normalize (there's no separate enable) */
   if (PAN_ARCH <= 5 && !zsa->alpha_enabled)
      so->base.alpha_func = MALI_FUNC_ALWAYS;

#if PAN_ARCH <= 7
   /* Prepack relevant parts of the Renderer State Descriptor. They will
    * be ORed in at draw-time */
   pan_pack(&so->rsd_depth, MULTISAMPLE_MISC, cfg) {
      cfg.depth_function = depth_func;
      cfg.depth_write_mask = zsa->depth_writemask;
   }

   pan_pack(&so->rsd_stencil, STENCIL_MASK_MISC, cfg) {
      cfg.stencil_enable = front.enabled;
      cfg.stencil_mask_front = front.writemask;
      cfg.stencil_mask_back = back.writemask;

#if PAN_ARCH <= 5
      cfg.alpha_test_compare_function = (enum mali_func)so->base.alpha_func;
#endif
   }

   /* Stencil tests have their own words in the RSD */
   pan_pipe_to_stencil(&front, &so->stencil_front);
   pan_pipe_to_stencil(&back, &so->stencil_back);
#else
   /* Pack with nodefaults so only explicitly set fields affect pan_merge() when
    * emitting depth stencil descriptor */
   pan_cast_and_pack_nodefaults(&so->desc, DEPTH_STENCIL, cfg) {
      cfg.front_compare_function = (enum mali_func)front.func;
      cfg.front_stencil_fail = pan_pipe_to_stencil_op(front.fail_op);
      cfg.front_depth_fail = pan_pipe_to_stencil_op(front.zfail_op);
      cfg.front_depth_pass = pan_pipe_to_stencil_op(front.zpass_op);

      cfg.back_compare_function = (enum mali_func)back.func;
      cfg.back_stencil_fail = pan_pipe_to_stencil_op(back.fail_op);
      cfg.back_depth_fail = pan_pipe_to_stencil_op(back.zfail_op);
      cfg.back_depth_pass = pan_pipe_to_stencil_op(back.zpass_op);

      cfg.stencil_test_enable = front.enabled;
      cfg.front_write_mask = front.writemask;
      cfg.back_write_mask = back.writemask;
      cfg.front_value_mask = front.valuemask;
      cfg.back_value_mask = back.valuemask;

      cfg.depth_write_enable = zsa->depth_writemask;
      cfg.depth_function = depth_func;
   }
#endif

   so->enabled = zsa->stencil[0].enabled ||
                 (zsa->depth_enabled && zsa->depth_func != PIPE_FUNC_ALWAYS);

   so->zs_always_passes = pipe_zs_always_passes(zsa);
   so->writes_zs = util_writes_depth_stencil(zsa);

   /* TODO: Bounds test should be easy */
   assert(!zsa->depth_bounds_test);

   return so;
}

static struct pipe_sampler_view *
panfrost_create_sampler_view(struct pipe_context *pctx,
                             struct pipe_resource *texture,
                             const struct pipe_sampler_view *template)
{
   struct panfrost_context *ctx = pan_context(pctx);
   struct panfrost_sampler_view *so =
      rzalloc(pctx, struct panfrost_sampler_view);
   struct panfrost_resource *ptexture = pan_resource(texture);

   pan_legalize_format(ctx, ptexture, template->format, false, false);
   pipe_reference(NULL, &texture->reference);

   so->base = *template;
   so->base.texture = texture;
   so->base.reference.count = 1;
   so->base.context = pctx;

   panfrost_create_sampler_view_bo(so, pctx, texture);

   return (struct pipe_sampler_view *)so;
}

/* A given Gallium blend state can be encoded to the hardware in numerous,
 * dramatically divergent ways due to the interactions of blending with
 * framebuffer formats. Conceptually, there are two modes:
 *
 * - Fixed-function blending (for suitable framebuffer formats, suitable blend
 *   state, and suitable blend constant)
 *
 * - Blend shaders (for everything else)
 *
 * A given Gallium blend configuration will compile to exactly one
 * fixed-function blend state, if it compiles to any, although the constant
 * will vary across runs as that is tracked outside of the Gallium CSO.
 *
 * However, that same blend configuration will compile to many different blend
 * shaders, depending on the framebuffer formats active. The rationale is that
 * blend shaders override not just fixed-function blending but also
 * fixed-function format conversion, so blend shaders are keyed to a particular
 * framebuffer format. As an example, the tilebuffer format is identical for
 * RG16F and RG16UI -- both are simply 32-bit raw pixels -- so both require
 * blend shaders.
 *
 * All of this state is encapsulated in the panfrost_blend_state struct
 * (our subclass of pipe_blend_state).
 */

/* Create a blend CSO. Essentially, try to compile a fixed-function
 * expression and initialize blend shaders */

static void *
panfrost_create_blend_state(struct pipe_context *pipe,
                            const struct pipe_blend_state *blend)
{
   struct panfrost_blend_state *so = CALLOC_STRUCT(panfrost_blend_state);
   so->base = *blend;

   so->pan.logicop_enable = blend->logicop_enable;
   so->pan.logicop_func = blend->logicop_func;
   so->pan.rt_count = blend->max_rt + 1;
   so->pan.alpha_to_one = blend->alpha_to_one;

   for (unsigned c = 0; c < so->pan.rt_count; ++c) {
      unsigned g = blend->independent_blend_enable ? c : 0;
      const struct pipe_rt_blend_state pipe = blend->rt[g];
      struct pan_blend_equation equation = {0};

      equation.color_mask = pipe.colormask;
      equation.blend_enable = pipe.blend_enable;

      if (pipe.blend_enable) {
         equation.rgb_func = pipe.rgb_func;
         equation.rgb_src_factor = pipe.rgb_src_factor;
         equation.rgb_dst_factor = pipe.rgb_dst_factor;
         equation.alpha_func = pipe.alpha_func;
         equation.alpha_src_factor = pipe.alpha_src_factor;
         equation.alpha_dst_factor = pipe.alpha_dst_factor;
      }

      struct pan_blend_equation float_equation = equation;
      float_equation.is_float = true;

      /* Determine some common properties */
      unsigned constant_mask = pan_blend_constant_mask(equation);
      const bool supports_2src = pan_blend_supports_2src(PAN_ARCH);
      so->info[c] = (struct pan_blend_info){
         .enabled = (equation.color_mask != 0) &&
                    !(blend->logicop_enable &&
                      blend->logicop_func == PIPE_LOGICOP_NOOP),
         .opaque = !blend->logicop_enable && pan_blend_is_opaque(equation),
         .constant_mask = constant_mask,

         /* TODO: check the dest for the logicop */
         .load_dest = blend->logicop_enable || pan_blend_reads_dest(equation),

         /* Could this possibly be fixed-function? */
         .fixed_function =
            !blend->logicop_enable &&
            pan_blend_can_fixed_function(equation, supports_2src) &&
            (!constant_mask || pan_blend_supports_constant(PAN_ARCH, c)),

         .fixed_function_float =
            !blend->logicop_enable &&
            pan_blend_can_fixed_function(float_equation, supports_2src) &&
            (!constant_mask || pan_blend_supports_constant(PAN_ARCH, c)),

         .alpha_zero_nop = pan_blend_alpha_zero_nop(equation),
         .alpha_one_store = pan_blend_alpha_one_store(equation),
      };

      so->pan.rts[c].equation = equation;

      /* Bifrost needs to know if any render target loads its
       * destination in the hot draw path, so precompute this */
      if (so->info[c].load_dest)
         so->load_dest_mask |= BITFIELD_BIT(c);

      /* Bifrost needs to know if any render target loads its
       * destination in the hot draw path, so precompute this */
      if (so->info[c].enabled)
         so->enabled_mask |= BITFIELD_BIT(c);

      /* Converting equations to Mali style is expensive, do it at
       * CSO create time instead of draw-time */
      if (so->info[c].fixed_function)
         so->equation[c] = pan_pack_blend(equation);
      if (so->info[c].fixed_function_float)
         so->float_equation[c] = pan_pack_blend(float_equation);
   }

   return so;
}

#if PAN_ARCH >= 9
static enum mali_flush_to_zero_mode
panfrost_ftz_mode(struct pan_shader_info *info)
{
   if (info->ftz_fp32) {
      if (info->ftz_fp16)
         return MALI_FLUSH_TO_ZERO_MODE_ALWAYS;
      else
         return MALI_FLUSH_TO_ZERO_MODE_DX11;
   } else {
      /* We don't have a "flush FP16, preserve FP32" mode, but APIs
       * should not be able to generate that.
       */
      assert(!info->ftz_fp16 && !info->ftz_fp32);
      return MALI_FLUSH_TO_ZERO_MODE_PRESERVE_SUBNORMALS;
   }
}
#endif

static void
prepare_shader(struct panfrost_compiled_shader *state,
               struct panfrost_pool *pool, bool upload)
{
#if PAN_ARCH <= 7
   struct mali_renderer_state_packed *out =
      (struct mali_renderer_state_packed *)&state->partial_rsd;

   if (upload) {
      struct pan_ptr ptr = pan_pool_alloc_desc(&pool->base, RENDERER_STATE);

      state->state = panfrost_pool_take_ref(pool, ptr.gpu);
      out = ptr.cpu;
   }

   pan_pack(out, RENDERER_STATE, cfg) {
      pan_shader_prepare_rsd(&state->info, state->bin.gpu, &cfg);
   }
#else
   assert(upload);

   /* The address in the shader program descriptor must be non-null, but
    * the entire shader program descriptor may be omitted.
    *
    * See dEQP-GLES31.functional.compute.basic.empty
    */
   if (!state->bin.gpu)
      return;

   bool vs = (state->info.stage == MESA_SHADER_VERTEX);

#if PAN_ARCH >= 12
   unsigned nr_variants = vs ? 2 : 1;
#else
   bool secondary_enable = (vs && state->info.vs.secondary_enable);
   unsigned nr_variants = secondary_enable ? 3 : vs ? 2 : 1;
#endif

   struct pan_ptr ptr =
      pan_pool_alloc_desc_array(&pool->base, nr_variants, SHADER_PROGRAM);

   state->state = panfrost_pool_take_ref(pool, ptr.gpu);

   struct mali_shader_program_packed *programs = ptr.cpu;

   /* Generic, or IDVS/points */
   pan_cast_and_pack(&programs[0], SHADER_PROGRAM, cfg) {
      cfg.stage = pan_shader_stage(&state->info);

      if (cfg.stage == MALI_SHADER_STAGE_FRAGMENT)
         cfg.fragment_coverage_bitmask_type = MALI_COVERAGE_BITMASK_TYPE_GL;
#if PAN_ARCH < 12
      else if (vs)
         cfg.vertex_warp_limit = MALI_WARP_LIMIT_HALF;
#endif

      cfg.register_allocation =
         pan_register_allocation(state->info.work_reg_count);
      cfg.binary = state->bin.gpu;
      cfg.preload.r48_r63 = (state->info.preload >> 48);
      cfg.flush_to_zero_mode = panfrost_ftz_mode(&state->info);

      if (cfg.stage == MALI_SHADER_STAGE_FRAGMENT)
         cfg.requires_helper_threads = state->info.contains_barrier;
   }

   if (!vs)
      return;

   /* IDVS/triangles */
   pan_pack(&programs[1], SHADER_PROGRAM, cfg) {
      cfg.stage = pan_shader_stage(&state->info);
#if PAN_ARCH < 12
      cfg.vertex_warp_limit = MALI_WARP_LIMIT_HALF;
#endif
      cfg.register_allocation =
         pan_register_allocation(state->info.work_reg_count);
      cfg.binary = state->bin.gpu + state->info.vs.no_psiz_offset;
      cfg.preload.r48_r63 = (state->info.preload >> 48);
      cfg.flush_to_zero_mode = panfrost_ftz_mode(&state->info);
   }

#if PAN_ARCH < 12
   if (!secondary_enable)
      return;

   pan_pack(&programs[2], SHADER_PROGRAM, cfg) {
      unsigned work_count = state->info.vs.secondary_work_reg_count;

      cfg.stage = pan_shader_stage(&state->info);
      cfg.vertex_warp_limit = MALI_WARP_LIMIT_FULL;
      cfg.register_allocation = pan_register_allocation(work_count);
      cfg.binary = state->bin.gpu + state->info.vs.secondary_offset;
      cfg.preload.r48_r63 = (state->info.vs.secondary_preload >> 48);
      cfg.flush_to_zero_mode = panfrost_ftz_mode(&state->info);
   }
#endif
#endif
}

static void
screen_destroy(struct pipe_screen *pscreen)
{
   struct panfrost_device *dev = pan_device(pscreen);
   GENX(pan_fb_preload_cache_cleanup)(&dev->fb_preload_cache);
   pan_blend_shader_cache_cleanup(&dev->blend_shaders);
   if (dev->precomp_cache)
      GENX(panfrost_precomp_cache_cleanup)(dev->precomp_cache);
}

static void
panfrost_sampler_view_destroy(struct pipe_context *pctx,
                              struct pipe_sampler_view *pview)
{
   struct panfrost_sampler_view *view = (struct panfrost_sampler_view *)pview;

   pipe_resource_reference(&pview->texture, NULL);
   panfrost_bo_unreference(view->state.bo);
   ralloc_free(view);
}

static void
context_populate_vtbl(struct pipe_context *pipe)
{
   pipe->draw_vbo = panfrost_draw_vbo;
   pipe->launch_grid = panfrost_launch_grid;

   pipe->create_vertex_elements_state = panfrost_create_vertex_elements_state;
   pipe->create_rasterizer_state = panfrost_create_rasterizer_state;
   pipe->create_depth_stencil_alpha_state = panfrost_create_depth_stencil_state;
   pipe->create_sampler_view = panfrost_create_sampler_view;
   pipe->sampler_view_destroy = panfrost_sampler_view_destroy;
   pipe->sampler_view_release = u_default_sampler_view_release;
   pipe->resource_release = u_default_resource_release;
   pipe->create_sampler_state = panfrost_create_sampler_state;
   pipe->create_blend_state = panfrost_create_blend_state;

   pipe->get_sample_position = u_default_get_sample_position;
}

#if PAN_ARCH <= 5

/* Returns the polygon list's GPU address if available, or otherwise allocates
 * the polygon list.  It's perfectly fast to use allocate/free BO directly,
 * since we'll hit the BO cache and this is one-per-batch anyway. */

static uint64_t
batch_get_polygon_list(struct panfrost_batch *batch)
{
   struct panfrost_device *dev = pan_device(batch->ctx->base.screen);

   if (!batch->tiler_ctx.midgard.polygon_list) {
      bool has_draws = batch->draw_count > 0;
      unsigned size = pan_tiler_get_polygon_list_size(
         batch->fb_size.width, batch->fb_size.height, batch->vertex_count,
         !dev->model->quirks.no_hierarchical_tiling);

      /* Create the BO as invisible if we can. If there are no draws,
       * we need to write the polygon list manually because there's
       * no WRITE_VALUE job in the chain
       */
      bool init_polygon_list = !has_draws;
      batch->polygon_list_bo = panfrost_batch_create_bo(
         batch, size, init_polygon_list ? 0 : PAN_BO_INVISIBLE,
         MESA_SHADER_VERTEX, "Polygon list");

      if (!batch->polygon_list_bo) {
         mesa_loge("failed to allocate memory for polygon-list");
         return 0;
      }

      batch->tiler_ctx.midgard.polygon_list = batch->polygon_list_bo->ptr.gpu;
      panfrost_batch_add_bo(batch, batch->polygon_list_bo,
                            MESA_SHADER_FRAGMENT);

      if (init_polygon_list && dev->model->quirks.no_hierarchical_tiling) {
         assert(batch->polygon_list_bo->ptr.cpu);
         uint32_t *polygon_list_body =
            batch->polygon_list_bo->ptr.cpu +
            MALI_MIDGARD_TILER_MINIMUM_HEADER_SIZE;

         /* Magic for Mali T720 */
         polygon_list_body[0] = 0xa0000000;
      } else if (init_polygon_list) {
         assert(batch->polygon_list_bo->ptr.cpu);
         uint32_t *header = batch->polygon_list_bo->ptr.cpu;
         memset(header, 0, size);
      }

      batch->tiler_ctx.midgard.disable = !has_draws;
      batch->tiler_ctx.midgard.no_hierarchical_tiling =
         dev->model->quirks.no_hierarchical_tiling;
      batch->tiler_ctx.midgard.heap.start = dev->tiler_heap->ptr.gpu;
      batch->tiler_ctx.midgard.heap.size = panfrost_bo_size(dev->tiler_heap);
   }

   return batch->tiler_ctx.midgard.polygon_list;
}
#endif

static void
init_polygon_list(struct panfrost_batch *batch)
{
#if PAN_ARCH <= 5
   uint64_t polygon_list = batch_get_polygon_list(batch);
   if (polygon_list)
      pan_jc_initialize_tiler(&batch->pool.base, &batch->jm.jobs.vtc_jc,
                              polygon_list);
#endif
}

static int
submit_batch(struct panfrost_batch *batch, struct pan_fb_info *fb)
{
   JOBX(prepare_tiler)(batch, fb);
   JOBX(preload_fb)(batch, fb);
   init_polygon_list(batch);

   /* Now that all draws are in, we can finally prepare the
    * FBD for the batch (if there is one). */

   emit_tls(batch);

   if (panfrost_has_fragment_job(batch)) {
      emit_fbd(batch, fb);
      emit_fragment_job(batch, fb);
   }

   return JOBX(submit_batch)(batch);
}

#if PAN_ARCH >= 10
/* 查询快照的拷贝（panfrost_vtable::emit_copy_words）：源资源记读、目标记写，拷贝在
 * 命令流里做（pan_csf.c 的 csf_emit_copy_words） */
static void
emit_copy_words(struct panfrost_batch *batch, struct panfrost_resource *dst,
                unsigned dst_offset, struct panfrost_resource *src,
                unsigned src_offset, unsigned words)
{
   panfrost_batch_read_rsrc(batch, src, MESA_SHADER_VERTEX);
   panfrost_batch_write_rsrc(batch, dst, MESA_SHADER_VERTEX);
   GENX(csf_emit_copy_words)(batch, dst->plane.base + dst_offset,
                             src->plane.base + src_offset, words);
}
#endif

static void
emit_write_timestamp(struct panfrost_batch *batch,
                     struct panfrost_resource *dst, unsigned offset)
{
   batch->need_job_req_cycle_count = true;
   batch->has_time_query = true;

   JOBX(emit_write_timestamp)(batch, dst, offset);
}

static uint64_t
get_conv_desc(enum pipe_format fmt, unsigned rt,
              unsigned force_size, bool dithered)
{
#if PAN_ARCH >= 6
   return GENX(pan_blend_get_internal_desc)(fmt, rt, force_size, dithered) >> 32;
#else
   return 0;
#endif
}

void
GENX(panfrost_cmdstream_screen_init)(struct panfrost_screen *screen)
{
   struct panfrost_device *dev = &screen->dev;

   screen->vtbl.prepare_shader = prepare_shader;
   screen->vtbl.screen_destroy = screen_destroy;
   screen->vtbl.context_populate_vtbl = context_populate_vtbl;
   screen->vtbl.context_init = JOBX(init_context);
   screen->vtbl.context_cleanup = JOBX(cleanup_context);
   screen->vtbl.init_batch = JOBX(init_batch);
   screen->vtbl.cleanup_batch = JOBX(cleanup_batch);
   screen->vtbl.submit_batch = submit_batch;
   screen->vtbl.get_blend_shader = GENX(pan_blend_get_shader_locked);
   screen->vtbl.compile_shader = pan_shader_compile;
   screen->vtbl.afbc_size = panfrost_afbc_size;
   screen->vtbl.afbc_pack = panfrost_afbc_pack;
   screen->vtbl.mtk_detile = panfrost_mtk_detile_compute;
   screen->vtbl.emit_write_timestamp = emit_write_timestamp;
#if PAN_ARCH >= 10
   screen->vtbl.emit_copy_words = emit_copy_words;
#endif
   screen->vtbl.select_tile_size = GENX(pan_select_tile_size);
   screen->vtbl.get_conv_desc = get_conv_desc;

   pan_blend_shader_cache_init(&dev->blend_shaders, panfrost_device_gpu_id(dev),
                               dev->kmod.dev->props.gpu_variant,
                               &screen->mempools.bin.base);

   GENX(pan_fb_preload_cache_init)
   (&dev->fb_preload_cache, panfrost_device_gpu_id(dev),
    dev->kmod.dev->props.gpu_variant, &dev->blend_shaders,
    &screen->mempools.bin.base, &screen->mempools.desc.base);

   dev->precomp_cache = GENX(panfrost_precomp_cache_init)(screen);
}
