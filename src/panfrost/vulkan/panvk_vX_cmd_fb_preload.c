/*
 * Copyright © 2021 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#include "panvk_cmd_alloc.h"
#include "panvk_cmd_fb_preload.h"
#include "panvk_image_view.h"
#include "panvk_lvout.h"
#include "panvk_meta.h"
#include "panvk_shader.h"

#include "nir_builder.h"

#include "pan_shader.h"
#include "pan_nir.h"

/* 每个附件按自己的视图类型取像素（panvk_lvout_preload_fetch 规范化后的值，
 * CUBE/CUBE_ARRAY 记为 2D_ARRAY）。整个结构体按字节做缓存键，装配前必须先清零
 * 以清掉填充字节。 */
struct panvk_fb_preload_shader_key {
   enum panvk_meta_object_key_type type;
   VkSampleCountFlagBits samples;
   VkImageAspectFlags aspects;
   bool needs_layer_id;
   uint8_t z_view_type;
   uint8_t s_view_type;
   struct {
      nir_alu_type type;
      uint8_t view_type;
   } color[8];
   struct {
      bool color[8];
      bool z, s;
   } read_sample_0;
};

static void
fb_preload_key_init(struct panvk_fb_preload_shader_key *key,
                    VkSampleCountFlagBits samples, bool needs_layer_id,
                    VkImageAspectFlags aspects)
{
   memset(key, 0, sizeof(*key));
   key->type = PANVK_META_OBJECT_KEY_FB_PRELOAD_SHADER;
   key->samples = samples;
   key->needs_layer_id = needs_layer_id;
   key->aspects = aspects;
}

static uint8_t
fb_preload_normalized_view_type(VkImageViewType view_type)
{
   return (uint8_t)panvk_lvout_preload_fetch(view_type).view_type;
}

static void
fb_preload_key_set_color(struct panvk_fb_preload_shader_key *key, uint32_t i,
                         const struct panvk_image_view *iview,
                         enum pipe_format pfmt)
{
   key->read_sample_0.color[i] =
      iview->pview.nr_samples == 1 && key->samples > 1;
   key->color[i].type = util_format_is_pure_uint(pfmt)   ? nir_type_uint32
                        : util_format_is_pure_sint(pfmt) ? nir_type_int32
                                                         : nir_type_float32;
   key->color[i].view_type =
      fb_preload_normalized_view_type(iview->vk.view_type);
}

static void
fb_preload_key_set_z(struct panvk_fb_preload_shader_key *key,
                     const struct panvk_image_view *iview)
{
   key->z_view_type =
      fb_preload_normalized_view_type(iview->vk.view_type);
   key->read_sample_0.z = iview->pview.nr_samples == 1 && key->samples > 1;
}

static void
fb_preload_key_set_s(struct panvk_fb_preload_shader_key *key,
                     const struct panvk_image_view *iview)
{
   key->s_view_type =
      fb_preload_normalized_view_type(iview->vk.view_type);
   key->read_sample_0.s = iview->pview.nr_samples == 1 && key->samples > 1;
}

static void
fb_preload_build_zs_key(struct panvk_fb_preload_shader_key *key,
                        VkSampleCountFlagBits samples, bool needs_layer_id,
                        const struct panvk_image_view *z_iview,
                        const struct panvk_image_view *s_iview)
{
   fb_preload_key_init(key, samples, needs_layer_id, 0);

   if (z_iview) {
      key->aspects = VK_IMAGE_ASPECT_DEPTH_BIT;
      fb_preload_key_set_z(key, z_iview);
   }

   if (s_iview) {
      key->aspects |= VK_IMAGE_ASPECT_STENCIL_BIT;
      fb_preload_key_set_s(key, s_iview);
   }
}

static nir_def *
texel_fetch(nir_builder *b, VkImageViewType view_type,
            nir_alu_type reg_type, unsigned tex_idx,
            nir_def *sample_id, nir_def *coords)
{
   nir_tex_instr *tex = nir_tex_instr_create(b->shader, sample_id ? 3 : 2);

   tex->op = sample_id ? nir_texop_txf_ms : nir_texop_txf;
   tex->dest_type = reg_type;
   tex->is_array = vk_image_view_type_is_array(view_type);
   tex->sampler_dim = sample_id ? GLSL_SAMPLER_DIM_MS
                                : vk_image_view_type_to_sampler_dim(view_type);
   tex->coord_components = coords->num_components;
   tex->src[0] = nir_tex_src_for_ssa(nir_tex_src_coord, coords);
   tex->src[1] = nir_tex_src_for_ssa(nir_tex_src_lod, nir_imm_int(b, 0));

   if (sample_id)
      tex->src[2] = nir_tex_src_for_ssa(nir_tex_src_ms_index, sample_id);

#if PAN_ARCH < 9
   tex->sampler_index = 0;
   tex->texture_index = tex_idx;
#else
   tex->sampler_index = pan_res_handle(0, 0);
   tex->texture_index = pan_res_handle(0, tex_idx + 1);
#endif

   nir_def_init(&tex->instr, &tex->def, 4, 32);
   nir_builder_instr_insert(b, &tex->instr);

   return &tex->def;
}

static nir_def *
get_layer_id(nir_builder *b)
{
#if PAN_ARCH < 9
   return nir_load_push_constant(b, 1, 32, nir_imm_int(b, 0));
#else
   return nir_load_layer_id(b);
#endif
}

static nir_def *
build_preload_coords(nir_builder *b, nir_def *pixel, nir_def **layer_id,
                     const struct panvk_lvout_preload_fetch *fetch,
                     bool needs_layer_id)
{
   nir_def *coord_comps[3];
   unsigned coord_count = 0;

   for (unsigned c = 0; c < fetch->pos_comps; c++)
      coord_comps[coord_count++] = nir_channel(b, pixel, c);

   if (fetch->has_layer) {
      if (needs_layer_id) {
         if (*layer_id == NULL)
            *layer_id = get_layer_id(b);
         coord_comps[coord_count++] = *layer_id;
      } else {
         coord_comps[coord_count++] = nir_imm_int(b, 0);
      }
   }

   return nir_vec(b, coord_comps, coord_count);
}

static nir_shader *
get_preload_nir_shader(const struct panvk_fb_preload_shader_key *key)
{
   nir_builder builder = nir_builder_init_simple_shader(
      MESA_SHADER_FRAGMENT, pan_get_nir_shader_compiler_options(PAN_ARCH),
      "panvk-meta-preload");
   nir_builder *b = &builder;
   nir_def *sample_id =
      key->samples != VK_SAMPLE_COUNT_1_BIT ? nir_load_sample_id(b) : NULL;
   nir_def *pixel = nir_u2u32(b, nir_load_pixel_coord(b));
   nir_def *layer_id = NULL;

   if (key->aspects == VK_IMAGE_ASPECT_COLOR_BIT) {
      for (uint32_t i = 0; i < ARRAY_SIZE(key->color); i++) {
         if (key->color[i].type == nir_type_invalid)
            continue;

         /* 一维数组的层号在第 2 个分量，立方体按二维数组取，取法见
          * panvk_lvout_preload_fetch。每个附件按自己的视图类型取像素。 */
         const struct panvk_lvout_preload_fetch fetch =
            panvk_lvout_preload_fetch((VkImageViewType)key->color[i].view_type);
         nir_def *coords = build_preload_coords(b, pixel, &layer_id, &fetch,
                                                key->needs_layer_id);
         nir_def *texel =
            texel_fetch(b, fetch.view_type, key->color[i].type, i,
                        key->read_sample_0.color[i] ? NULL : sample_id, coords);

         nir_store_output(
            b, texel, nir_imm_int(b, 0), .base = i,
            .src_type = key->color[i].type,
            .io_semantics.location = FRAG_RESULT_DATA0 + i,
            .io_semantics.num_slots = 1,
            .write_mask = nir_component_mask(texel->num_components));
      }
   }

   if (key->aspects & VK_IMAGE_ASPECT_DEPTH_BIT) {
      const struct panvk_lvout_preload_fetch fetch =
         panvk_lvout_preload_fetch((VkImageViewType)key->z_view_type);
      nir_def *coords = build_preload_coords(b, pixel, &layer_id, &fetch,
                                             key->needs_layer_id);
      nir_def *texel =
         texel_fetch(b, fetch.view_type, nir_type_float32, 0,
                     key->read_sample_0.z ? NULL : sample_id, coords);

      nir_store_output(b, nir_channel(b, texel, 0), nir_imm_int(b, 0),
                       .base = 0, .src_type = nir_type_float32,
                       .io_semantics.location = FRAG_RESULT_DEPTH,
                       .io_semantics.num_slots = 1,
                       .write_mask = nir_component_mask(1));
   }

   if (key->aspects & VK_IMAGE_ASPECT_STENCIL_BIT) {
      const struct panvk_lvout_preload_fetch fetch =
         panvk_lvout_preload_fetch((VkImageViewType)key->s_view_type);
      nir_def *coords = build_preload_coords(b, pixel, &layer_id, &fetch,
                                             key->needs_layer_id);
      nir_def *texel =
         texel_fetch(b, fetch.view_type, nir_type_uint32,
                     key->aspects & VK_IMAGE_ASPECT_DEPTH_BIT ? 1 : 0,
                     key->read_sample_0.s ? NULL : sample_id, coords);

      nir_store_output(b, nir_channel(b, texel, 0), nir_imm_int(b, 0),
                       .base = 0, .src_type = nir_type_uint32,
                       .io_semantics.location = FRAG_RESULT_STENCIL,
                       .io_semantics.num_slots = 1,
                       .write_mask = nir_component_mask(1));
   }

   return b->shader;
}

static VkResult
get_preload_shader(struct panvk_device *dev,
                   const struct panvk_fb_preload_shader_key *key,
                   struct panvk_internal_shader **shader_out)
{
   struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(dev->vk.physical);
   struct panvk_internal_shader *shader;
   VkShaderEXT shader_handle = (VkShaderEXT)vk_meta_lookup_object(
      &dev->meta, VK_OBJECT_TYPE_SHADER_EXT, key, sizeof(*key));
   if (shader_handle != VK_NULL_HANDLE)
      goto out;

   nir_shader *nir = get_preload_nir_shader(key);

   nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));

   struct pan_compile_inputs inputs = {
      .gpu_id = phys_dev->kmod.dev->props.gpu_id,
      .gpu_variant = phys_dev->kmod.dev->props.gpu_variant,
      .is_blit = true,
   };

   pan_preprocess_nir(nir, inputs.gpu_id);
   pan_nir_lower_texture_early(nir, inputs.gpu_id);
   pan_postprocess_nir(nir, inputs.gpu_id);
   pan_nir_lower_texture_late(nir, inputs.gpu_id);

   VkResult result = panvk_per_arch(create_internal_shader)(
      dev, nir, &inputs, &shader);
   ralloc_free(nir);

   if (result != VK_SUCCESS)
      return result;

#if PAN_ARCH >= 9
   shader->spd = panvk_pool_alloc_desc(&dev->mempools.rw, SHADER_PROGRAM);
   if (!panvk_priv_mem_check_alloc(shader->spd)) {
      vk_shader_destroy(&dev->vk, &shader->vk, NULL);
      return panvk_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);
   }

   panvk_priv_mem_write_desc(shader->spd, 0, SHADER_PROGRAM, cfg) {
      cfg.stage = MALI_SHADER_STAGE_FRAGMENT;
      cfg.fragment_coverage_bitmask_type = MALI_COVERAGE_BITMASK_TYPE_GL;
      cfg.register_allocation =
         pan_register_allocation(shader->info.work_reg_count);
      cfg.binary = panvk_priv_mem_dev_addr(shader->code_mem);
      cfg.preload.r48_r63 = shader->info.preload >> 48;
   }
#endif

   shader_handle = (VkShaderEXT)vk_meta_cache_object(
      &dev->vk, &dev->meta, key, sizeof(*key), VK_OBJECT_TYPE_SHADER_EXT,
      (uint64_t)panvk_internal_shader_to_handle(shader));

out:
   shader = panvk_internal_shader_from_handle(shader_handle);
   *shader_out = shader;
   return VK_SUCCESS;
}

static VkResult
alloc_pre_post_dcds(struct panvk_cmd_buffer *cmdbuf, struct pan_fb_info *fbinfo)
{
   if (fbinfo->bifrost.pre_post.dcds.gpu)
      return VK_SUCCESS;

   uint32_t dcd_count =
      3 * (PAN_ARCH < 9 ? cmdbuf->state.gfx.render.layer_count : 1);

   fbinfo->bifrost.pre_post.dcds = panvk_cmd_alloc_desc_array(cmdbuf, dcd_count, DRAW);
   if (!fbinfo->bifrost.pre_post.dcds.cpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   return VK_SUCCESS;
}

#if PAN_ARCH < 9
static enum mali_register_file_format
get_reg_fmt(nir_alu_type type)
{
   switch (type) {
   case nir_type_float32:
      return MALI_REGISTER_FILE_FORMAT_F32;
   case nir_type_uint32:
      return MALI_REGISTER_FILE_FORMAT_U32;
   case nir_type_int32:
      return MALI_REGISTER_FILE_FORMAT_I32;
   default:
      assert(!"Invalid reg type");
      return MALI_REGISTER_FILE_FORMAT_F32;
   }
}
#endif

static struct panvk_image_view *
get_color_attachment_view(struct panvk_cmd_buffer *cmdbuf, uint32_t i)
{
   return cmdbuf->state.gfx.render.color_attachments.preload_iviews[i] != NULL
             ? cmdbuf->state.gfx.render.color_attachments.preload_iviews[i]
             : cmdbuf->state.gfx.render.color_attachments.iviews[i];
}

static struct panvk_image_view *
get_z_attachment_view(struct panvk_cmd_buffer *cmdbuf)
{
   return cmdbuf->state.gfx.render.z_attachment.preload_iview
             ? cmdbuf->state.gfx.render.z_attachment.preload_iview
             : cmdbuf->state.gfx.render.z_attachment.iview;
}

static struct panvk_image_view *
get_s_attachment_view(struct panvk_cmd_buffer *cmdbuf)
{
   return cmdbuf->state.gfx.render.s_attachment.preload_iview
             ? cmdbuf->state.gfx.render.s_attachment.preload_iview
             : cmdbuf->state.gfx.render.s_attachment.iview;
}

/* 把附件视图的纹理描述符交给预载着色器。立方体与立方体数组的视图按二维数组取
 * （panvk_lvout_preload_fetch），描述符跟着改：维数改成二维，数组长度从立方体个数
 * 改成面数。载荷（各层的地址与步长）不变。 */
static struct mali_texture_packed
preload_texture(const struct panvk_image_view *iview,
                const struct mali_texture_packed *tex)
{
   if (!panvk_lvout_preload_fetch(iview->vk.view_type).tex_as_2d_array)
      return *tex;

   /* 帧缓冲附件只有一级，载荷逐层连续，见 panvk_lvout_preload_fetch。 */
   assert(iview->vk.level_count == 1);

   return panvk_lvout_cube_tex_as_2d_array(tex);
}

static void
fill_textures(struct panvk_cmd_buffer *cmdbuf, struct pan_fb_info *fbinfo,
              const struct panvk_fb_preload_shader_key *key,
              struct mali_texture_packed *textures)
{
   if (key->aspects == VK_IMAGE_ASPECT_COLOR_BIT) {
      for (unsigned i = 0; i < fbinfo->rt_count; i++) {
         struct panvk_image_view *iview = get_color_attachment_view(cmdbuf, i);

         if (iview)
            textures[i] = preload_texture(iview, &iview->descs.tex[0]);
         else
            textures[i] = (struct mali_texture_packed){0};
      }
      return;
   }

   uint32_t idx = 0;
   if (key->aspects & VK_IMAGE_ASPECT_DEPTH_BIT) {
      struct panvk_image_view *iview = NULL;
      if (cmdbuf->state.gfx.render.z_attachment.iview)
         iview = get_z_attachment_view(cmdbuf);
      else
         iview = get_s_attachment_view(cmdbuf);

      textures[idx++] = preload_texture(
         iview, vk_format_has_depth(iview->vk.view_format)
                   ? &iview->descs.zs.tex
                   : &iview->descs.zs.other_aspect_tex);
   }

   if (key->aspects & VK_IMAGE_ASPECT_STENCIL_BIT) {
      struct panvk_image_view *iview = NULL;
      if (cmdbuf->state.gfx.render.s_attachment.iview)
         iview = get_s_attachment_view(cmdbuf);
      else
         iview = get_z_attachment_view(cmdbuf);

      textures[idx++] = preload_texture(
         iview, vk_format_has_depth(iview->vk.view_format)
                   ? &iview->descs.zs.other_aspect_tex
                   : &iview->descs.zs.tex);
   }
}

static void
fill_bds(struct pan_fb_info *fbinfo,
         const struct panvk_fb_preload_shader_key *key,
         struct mali_blend_packed *bds)
{
   uint32_t bd_count = MAX2(fbinfo->rt_count, 1);

   for (unsigned i = 0; i < bd_count; i++) {
      const struct pan_image_view *pview =
         fbinfo->rts[i].preload ? fbinfo->rts[i].view : NULL;

      pan_pack(&bds[i], BLEND, cfg) {
         if (key->aspects != VK_IMAGE_ASPECT_COLOR_BIT || !pview) {
            cfg.enable = false;
            cfg.internal.mode = MALI_BLEND_MODE_OFF;
            continue;
         }

         cfg.round_to_fb_precision = true;
         cfg.srgb = util_format_is_srgb(pview->format);
         cfg.internal.mode = MALI_BLEND_MODE_OPAQUE;
         cfg.equation.rgb.a = MALI_BLEND_OPERAND_A_SRC;
         cfg.equation.rgb.b = MALI_BLEND_OPERAND_B_SRC;
         cfg.equation.rgb.c = MALI_BLEND_OPERAND_C_ZERO;
         cfg.equation.alpha.a = MALI_BLEND_OPERAND_A_SRC;
         cfg.equation.alpha.b = MALI_BLEND_OPERAND_B_SRC;
         cfg.equation.alpha.c = MALI_BLEND_OPERAND_C_ZERO;
         cfg.equation.color_mask = 0xf;

         cfg.internal.fixed_function.num_comps = 4;
         cfg.internal.fixed_function.conversion.memory_format =
            GENX(pan_dithered_format_from_pipe_format)(pview->format, false);
         cfg.internal.fixed_function.rt = i;
#if PAN_ARCH < 9
         cfg.internal.fixed_function.conversion.register_format =
            get_reg_fmt(key->color[i].type);
#endif
      }
   }
}

#if PAN_ARCH < 9
static VkResult
cmd_emit_dcd(struct panvk_cmd_buffer *cmdbuf, struct pan_fb_info *fbinfo,
             const struct panvk_fb_preload_shader_key *key)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   struct panvk_internal_shader *shader = NULL;

   VkResult result = get_preload_shader(dev, key, &shader);
   if (result != VK_SUCCESS)
      return result;

   uint32_t tex_count = key->aspects == VK_IMAGE_ASPECT_COLOR_BIT
                           ? fbinfo->rt_count
                           : util_bitcount(key->aspects);
   uint32_t bd_count = MAX2(fbinfo->rt_count, 1);

   struct pan_ptr rsd = panvk_cmd_alloc_desc_aggregate(
      cmdbuf, PAN_DESC(RENDERER_STATE),
      PAN_DESC_ARRAY(bd_count, BLEND));
   if (!rsd.cpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   pan_cast_and_pack(rsd.cpu, RENDERER_STATE, cfg) {
      pan_shader_prepare_rsd(&shader->info,
                             panvk_priv_mem_dev_addr(shader->code_mem), &cfg);

      cfg.shader.texture_count = tex_count;
      cfg.shader.sampler_count = 1;

      cfg.multisample_misc.sample_mask = 0xFFFF;
      cfg.multisample_misc.multisample_enable = key->samples > 1;
      cfg.multisample_misc.evaluate_per_sample = key->samples > 1;

      cfg.multisample_misc.depth_function = MALI_FUNC_ALWAYS;
      cfg.multisample_misc.depth_write_mask =
         (key->aspects & VK_IMAGE_ASPECT_DEPTH_BIT) != 0;

      cfg.stencil_mask_misc.stencil_enable =
         (key->aspects & VK_IMAGE_ASPECT_STENCIL_BIT) != 0;
      cfg.stencil_mask_misc.stencil_mask_front = 0xFF;
      cfg.stencil_mask_misc.stencil_mask_back = 0xFF;
      cfg.stencil_front.compare_function = MALI_FUNC_ALWAYS;
      cfg.stencil_front.stencil_fail = MALI_STENCIL_OP_REPLACE;
      cfg.stencil_front.depth_fail = MALI_STENCIL_OP_REPLACE;
      cfg.stencil_front.depth_pass = MALI_STENCIL_OP_REPLACE;
      cfg.stencil_front.mask = 0xFF;

      cfg.stencil_back = cfg.stencil_front;

      if (key->aspects == VK_IMAGE_ASPECT_COLOR_BIT) {
         /* Skipping ATEST requires forcing Z/S */
         cfg.properties.zs_update_operation = MALI_PIXEL_KILL_FORCE_EARLY;
         cfg.properties.pixel_kill_operation = MALI_PIXEL_KILL_FORCE_EARLY;
      } else {
         /* Writing Z/S requires late updates */
         cfg.properties.zs_update_operation = MALI_PIXEL_KILL_FORCE_LATE;
         cfg.properties.pixel_kill_operation = MALI_PIXEL_KILL_FORCE_LATE;
      }

      /* However, while shaders writing Z/S can normally be killed, on v6
       * for frame shaders it can cause GPU timeouts, so only allow colour
       * blit shaders to be killed. */
      cfg.properties.allow_forward_pixel_to_kill =
         key->aspects == VK_IMAGE_ASPECT_COLOR_BIT;

      if (PAN_ARCH == 6)
         cfg.properties.allow_forward_pixel_to_be_killed =
            key->aspects == VK_IMAGE_ASPECT_COLOR_BIT;
   }

   fill_bds(fbinfo, key, rsd.cpu + pan_size(RENDERER_STATE));

   struct panvk_batch *batch = cmdbuf->cur_batch;
   uint16_t minx = 0, miny = 0, maxx, maxy;
 
   /* Align on 32x32 tiles */
   minx = fbinfo->draw_extent.minx & ~31;
   miny = fbinfo->draw_extent.miny & ~31;
   maxx = MIN2(ALIGN_POT(fbinfo->draw_extent.maxx + 1, 32), fbinfo->width) - 1;
   maxy = MIN2(ALIGN_POT(fbinfo->draw_extent.maxy + 1, 32), fbinfo->height) - 1;

   struct pan_ptr vpd = panvk_cmd_alloc_desc(cmdbuf, VIEWPORT);
   if (!vpd.cpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   pan_cast_and_pack(vpd.cpu, VIEWPORT, cfg) {
      cfg.scissor_minimum_x = minx;
      cfg.scissor_minimum_y = miny;
      cfg.scissor_maximum_x = maxx;
      cfg.scissor_maximum_y = maxy;
   }

   struct pan_ptr sampler = panvk_cmd_alloc_desc(cmdbuf, SAMPLER);
   if (!sampler.cpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   pan_cast_and_pack(sampler.cpu, SAMPLER, cfg) {
      cfg.seamless_cube_map = false;
      cfg.normalized_coordinates = false;
      cfg.clamp_integer_array_indices = false;
      cfg.minify_nearest = true;
      cfg.magnify_nearest = true;
   }

   struct pan_ptr textures =
      panvk_cmd_alloc_desc_array(cmdbuf, tex_count, TEXTURE);
   if (!textures.cpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   fill_textures(cmdbuf, fbinfo, key, textures.cpu);

   result = alloc_pre_post_dcds(cmdbuf, fbinfo);
   if (result != VK_SUCCESS)
      return result;

   struct mali_draw_packed dcd_base;

   /* If we got a preload without any draw, we end up with a NULL TLS
    * descriptor. Allocate a dummy one (no TLS, no WLS) to get things working. */
   if (!batch->tls.cpu) {
      panvk_per_arch(cmd_alloc_tls_desc)(cmdbuf, true);
      GENX(pan_emit_tls)(&batch->tlsinfo, batch->tls.cpu);
   }

   pan_pack(&dcd_base, DRAW, cfg) {
      cfg.thread_storage = batch->tls.gpu;
      cfg.state = rsd.gpu;

      cfg.viewport = vpd.gpu;

      cfg.textures = textures.gpu;
      cfg.samplers = sampler.gpu;

#if PAN_ARCH >= 6
      /* Until we decide to support FB CRC, we can consider that untouched tiles
       * should never be written back. */
      cfg.clean_fragment_write = true;
#endif
   }

   struct mali_draw_packed *dcds = fbinfo->bifrost.pre_post.dcds.cpu;
   uint32_t dcd_idx = key->aspects == VK_IMAGE_ASPECT_COLOR_BIT ? 0 : 1;

   if (key->needs_layer_id) {
      struct pan_ptr layer_ids = panvk_cmd_alloc_dev_mem(
         cmdbuf, desc,
         cmdbuf->state.gfx.render.layer_count * sizeof(uint64_t),
         sizeof(uint64_t));
      uint32_t *layer_id = layer_ids.cpu;

      for (uint32_t l = 0; l < cmdbuf->state.gfx.render.layer_count; l++) {
         struct mali_draw_packed dcd_layer;

         /* Push uniform pointer has to be 8-byte aligned, so we have to skip
          * odd layer_id entries. */
         layer_id[2 * l] = l;
         pan_pack(&dcd_layer, DRAW, cfg) {
            cfg.push_uniforms = layer_ids.gpu + (sizeof(uint64_t) * l);
         };

         pan_merge(&dcd_layer, &dcd_base, DRAW);
         dcds[(l * 3) + dcd_idx] = dcd_layer;
      }
   } else {
      dcds[dcd_idx] = dcd_base;
   }

   if (key->aspects == VK_IMAGE_ASPECT_COLOR_BIT) {
      fbinfo->bifrost.pre_post.modes[dcd_idx] =
         MALI_PRE_POST_FRAME_SHADER_MODE_INTERSECT;
   } else {
      const struct pan_image_plane_ref pref =
         fbinfo->zs.view.zs ? pan_image_view_get_zs_plane(fbinfo->zs.view.zs)
                            : pan_image_view_get_s_plane(fbinfo->zs.view.s);
      enum pipe_format fmt = pref.image->props.format;
      /* On some GPUs (e.g. G31), we must use SHADER_MODE_ALWAYS rather than
       * SHADER_MODE_INTERSECT for full screen operations. Since the full
       * screen rectangle will always intersect, this won't affect
       * performance.
       */
      bool always = !fbinfo->draw_extent.minx && !fbinfo->draw_extent.miny &&
                    fbinfo->draw_extent.maxx == (fbinfo->width - 1) &&
                    fbinfo->draw_extent.maxy == (fbinfo->height - 1);

      /* If we're dealing with a combined ZS resource and only one
       * component is cleared, we need to reload the whole surface
       * because the zs_clean_pixel_write_enable flag is set in that
       * case.
       */
      if (util_format_is_depth_and_stencil(fmt) &&
          fbinfo->zs.clear.z != fbinfo->zs.clear.s)
         always = true;

      /* We could use INTERSECT on Bifrost v7 too, but
       * EARLY_ZS_ALWAYS has the advantage of reloading the ZS tile
       * buffer one or more tiles ahead, making ZS data immediately
       * available for any ZS tests taking place in other shaders.
       * Thing's haven't been benchmarked to determine what's
       * preferable (saving bandwidth vs having ZS preloaded
       * earlier), so let's leave it like that for now.
       * HOWEVER, EARLY_ZS_ALWAYS doesn't exist on 7.0, only on
       * 7.2 and later, so check for that!
       */
      struct panvk_physical_device *pdev =
         to_panvk_physical_device(dev->vk.physical);
      unsigned gpu_prod_id = pdev->kmod.dev->props.gpu_id >> 16;

      /* the PAN_ARCH check is redundant but allows compiler optimization
         when PAN_ARCH <= 6 */
      if (PAN_ARCH > 6 && gpu_prod_id >= 0x7200)
         fbinfo->bifrost.pre_post.modes[dcd_idx] =
            MALI_PRE_POST_FRAME_SHADER_MODE_EARLY_ZS_ALWAYS;
      else
         fbinfo->bifrost.pre_post.modes[dcd_idx] = always
                  ? MALI_PRE_POST_FRAME_SHADER_MODE_ALWAYS
                  : MALI_PRE_POST_FRAME_SHADER_MODE_INTERSECT;
   }

   return VK_SUCCESS;
}
#else
static VkResult
cmd_emit_dcd(struct panvk_cmd_buffer *cmdbuf, struct pan_fb_info *fbinfo,
             struct panvk_fb_preload_shader_key *key)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   struct panvk_internal_shader *shader = NULL;

   VkResult result = get_preload_shader(dev, key, &shader);
   if (result != VK_SUCCESS)
      return result;

   uint32_t bd_count =
      key->aspects == VK_IMAGE_ASPECT_COLOR_BIT ? fbinfo->rt_count : 0;
   struct pan_ptr bds = panvk_cmd_alloc_desc_array(cmdbuf, bd_count, BLEND);
   if (bd_count > 0 && !bds.cpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   uint32_t tex_count = key->aspects == VK_IMAGE_ASPECT_COLOR_BIT
                           ? fbinfo->rt_count
                           : util_bitcount(key->aspects);
   uint32_t desc_count = tex_count + 1;

   struct pan_ptr descs = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, desc_count * PANVK_DESCRIPTOR_SIZE, PANVK_DESCRIPTOR_SIZE);
   if (!descs.cpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   struct mali_sampler_packed *sampler = descs.cpu;

   pan_pack(sampler, SAMPLER, cfg) {
      cfg.seamless_cube_map = false;
      cfg.normalized_coordinates = false;
      cfg.clamp_integer_array_indices = false;
      cfg.minify_nearest = true;
      cfg.magnify_nearest = true;
   }

   fill_textures(cmdbuf, fbinfo, key, descs.cpu + PANVK_DESCRIPTOR_SIZE);

   uint32_t rt_written = 0;
   if (key->aspects == VK_IMAGE_ASPECT_COLOR_BIT) {
      for (unsigned i = 0; i < fbinfo->rt_count; i++) {
         if (fbinfo->rts[i].preload)
            rt_written |= BITFIELD_BIT(i);
      }
   }

   if (key->aspects == VK_IMAGE_ASPECT_COLOR_BIT)
      fill_bds(fbinfo, key, bds.cpu);

   /* Resource table sizes need to be multiples of 4. We use only one
    * element here though.
    */
   const uint32_t res_table_size = MALI_RESOURCE_TABLE_SIZE_ALIGNMENT;
   struct pan_ptr res_table =
      panvk_cmd_alloc_desc_array(cmdbuf, res_table_size, RESOURCE);
   if (!res_table.cpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   memset(res_table.cpu, 0, pan_size(RESOURCE) * res_table_size);

   pan_cast_and_pack(res_table.cpu, RESOURCE, cfg) {
      cfg.address = descs.gpu;
      cfg.size = desc_count * PANVK_DESCRIPTOR_SIZE;
   }

   struct pan_ptr zsd = panvk_cmd_alloc_desc(cmdbuf, DEPTH_STENCIL);
   if (!zsd.cpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   bool preload_z =
      key->aspects != VK_IMAGE_ASPECT_COLOR_BIT && fbinfo->zs.preload.z;
   bool preload_s =
      key->aspects != VK_IMAGE_ASPECT_COLOR_BIT && fbinfo->zs.preload.s;

   pan_cast_and_pack(zsd.cpu, DEPTH_STENCIL, cfg) {
      cfg.depth_function = MALI_FUNC_ALWAYS;
      cfg.depth_write_enable = preload_z;

      if (preload_z)
         cfg.depth_source = MALI_DEPTH_SOURCE_SHADER;

      cfg.stencil_test_enable = preload_s;
      cfg.stencil_from_shader = preload_s;

      cfg.front_compare_function = MALI_FUNC_ALWAYS;
      cfg.front_stencil_fail = MALI_STENCIL_OP_REPLACE;
      cfg.front_depth_fail = MALI_STENCIL_OP_REPLACE;
      cfg.front_depth_pass = MALI_STENCIL_OP_REPLACE;
      cfg.front_write_mask = 0xFF;
      cfg.front_value_mask = 0xFF;

      cfg.back_compare_function = MALI_FUNC_ALWAYS;
      cfg.back_stencil_fail = MALI_STENCIL_OP_REPLACE;
      cfg.back_depth_fail = MALI_STENCIL_OP_REPLACE;
      cfg.back_depth_pass = MALI_STENCIL_OP_REPLACE;
      cfg.back_write_mask = 0xFF;
      cfg.back_value_mask = 0xFF;

      cfg.depth_cull_enable = false;
   }

   result = alloc_pre_post_dcds(cmdbuf, fbinfo);
   if (result != VK_SUCCESS)
      return result;

   struct mali_draw_packed *dcds = fbinfo->bifrost.pre_post.dcds.cpu;
   uint32_t dcd_idx = key->aspects == VK_IMAGE_ASPECT_COLOR_BIT ? 0 : 1;

   pan_pack(&dcds[dcd_idx], DRAW, cfg) {
      if (key->aspects == VK_IMAGE_ASPECT_COLOR_BIT) {
         /* Skipping ATEST requires forcing Z/S */
         cfg.flags_0.zs_update_operation = MALI_PIXEL_KILL_FORCE_EARLY;
         cfg.flags_0.pixel_kill_operation = MALI_PIXEL_KILL_FORCE_EARLY;

         cfg.blend = bds.gpu;
         cfg.blend_count = bd_count;
         cfg.flags_1.render_target_mask =
            cmdbuf->state.gfx.render.bound_attachments &
            MESA_VK_RP_ATTACHMENT_ANY_COLOR_BITS;
      } else {
         /* ZS_EMIT requires late update/kill */
         cfg.flags_0.zs_update_operation = MALI_PIXEL_KILL_FORCE_LATE;
         cfg.flags_0.pixel_kill_operation = MALI_PIXEL_KILL_FORCE_LATE;
         cfg.blend_count = 0;
      }

      cfg.flags_0.allow_forward_pixel_to_kill =
         key->aspects == VK_IMAGE_ASPECT_COLOR_BIT;
      cfg.flags_0.allow_forward_pixel_to_be_killed = true;
      cfg.depth_stencil = zsd.gpu;
      cfg.flags_1.sample_mask = 0xFFFF;
      cfg.flags_0.multisample_enable = key->samples > 1;
      cfg.flags_0.evaluate_per_sample = key->samples > 1;
      cfg.flags_0.clean_fragment_write = true;

#if PAN_ARCH >= 12
      cfg.fragment_resources = res_table.gpu | res_table_size;
      cfg.fragment_shader = panvk_priv_mem_dev_addr(shader->spd);
      cfg.thread_storage = cmdbuf->state.gfx.tsd;
#else
      cfg.maximum_z = 1.0;
      cfg.shader.resources = res_table.gpu | res_table_size;
      cfg.shader.shader = panvk_priv_mem_dev_addr(shader->spd);
      cfg.shader.thread_storage = cmdbuf->state.gfx.tsd;
#endif
      cfg.flags_2.write_mask = rt_written;
   }

   if (key->aspects == VK_IMAGE_ASPECT_COLOR_BIT) {
      fbinfo->bifrost.pre_post.modes[dcd_idx] =
         MALI_PRE_POST_FRAME_SHADER_MODE_INTERSECT;
   } else {
      /* We could use INTERSECT on Valhall too, but
       * EARLY_ZS_ALWAYS has the advantage of reloading the ZS tile
       * buffer one or more tiles ahead, making ZS data immediately
       * available for any ZS tests taking place in other shaders.
       * Thing's haven't been benchmarked to determine what's
       * preferable (saving bandwidth vs having ZS preloaded
       * earlier), so let's leave it like that for now.
       *
       * On v13+, we don't have EARLY_ZS_ALWAYS instead we use
       * PREPASS_ALWAYS.
       */
#if PAN_ARCH >= 13
      fbinfo->bifrost.pre_post.modes[dcd_idx] =
         MALI_PRE_POST_FRAME_SHADER_MODE_PREPASS_ALWAYS;
#else
      fbinfo->bifrost.pre_post.modes[dcd_idx] =
         MALI_PRE_POST_FRAME_SHADER_MODE_EARLY_ZS_ALWAYS;
#endif
   }

   return VK_SUCCESS;
}
#endif

static VkResult
cmd_preload_zs_attachments(struct panvk_cmd_buffer *cmdbuf,
                           struct pan_fb_info *fbinfo)
{
   if (!fbinfo->zs.preload.s && !fbinfo->zs.preload.z)
      return VK_SUCCESS;

   struct panvk_image_view *z_iview = NULL;
   struct panvk_image_view *s_iview = NULL;

   if (fbinfo->zs.preload.z) {
      z_iview = get_z_attachment_view(cmdbuf)
                   ? get_z_attachment_view(cmdbuf)
                   : get_s_attachment_view(cmdbuf);
   }

   if (fbinfo->zs.preload.s) {
      s_iview = get_s_attachment_view(cmdbuf)
                   ? get_s_attachment_view(cmdbuf)
                   : get_z_attachment_view(cmdbuf);
   }

   struct panvk_fb_preload_shader_key key;

   fb_preload_build_zs_key(&key, fbinfo->nr_samples,
                           cmdbuf->state.gfx.render.layer_count > 1,
                           z_iview, s_iview);

   return cmd_emit_dcd(cmdbuf, fbinfo, &key);
}

static VkResult
cmd_preload_color_attachments(struct panvk_cmd_buffer *cmdbuf,
                              struct pan_fb_info *fbinfo)
{
   struct panvk_fb_preload_shader_key key;

   fb_preload_key_init(&key, fbinfo->nr_samples,
                       cmdbuf->state.gfx.render.layer_count > 1,
                       VK_IMAGE_ASPECT_COLOR_BIT);
   bool needs_preload = false;

   for (uint32_t i = 0; i < fbinfo->rt_count; i++) {
      if (!fbinfo->rts[i].preload)
         continue;

      enum pipe_format pfmt = fbinfo->rts[i].view->format;
      struct panvk_image_view *iview = get_color_attachment_view(cmdbuf, i);

      fb_preload_key_set_color(&key, i, iview, pfmt);
      needs_preload = true;
   }

   if (!needs_preload)
      return VK_SUCCESS;

   return cmd_emit_dcd(cmdbuf, fbinfo, &key);
}

/* 主机单测（tests/panvk_fb_preload_test.c）用的入口：键结构不对外公开，按字节
 * 交给单测比较与回传。按 PAN_ARCH 展开成 panvk_vX_...，多架构下各自一份。 */
size_t
panvk_per_arch(fb_preload_test_key_size)(void)
{
   return sizeof(struct panvk_fb_preload_shader_key);
}

void
panvk_per_arch(fb_preload_test_color_key)(
   void *key_buf, size_t key_size, VkSampleCountFlagBits samples,
   bool needs_layer_id, uint32_t rt_count,
   const struct panvk_image_view *const *iviews,
   const enum pipe_format *formats, const bool *preload)
{
   struct panvk_fb_preload_shader_key *key = key_buf;

   assert(key_size == sizeof(*key));
   assert(rt_count <= ARRAY_SIZE(key->color));

   fb_preload_key_init(key, samples, needs_layer_id,
                       VK_IMAGE_ASPECT_COLOR_BIT);
   for (uint32_t i = 0; i < rt_count; i++) {
      if (preload[i])
         fb_preload_key_set_color(key, i, iviews[i], formats[i]);
   }
}

void
panvk_per_arch(fb_preload_test_zs_key)(
   void *key_buf, size_t key_size, VkSampleCountFlagBits samples,
   bool needs_layer_id, const struct panvk_image_view *z_iview,
   const struct panvk_image_view *s_iview)
{
   struct panvk_fb_preload_shader_key *key = key_buf;

   assert(key_size == sizeof(*key));
   fb_preload_build_zs_key(key, samples, needs_layer_id, z_iview, s_iview);
}

nir_shader *
panvk_per_arch(fb_preload_test_nir_shader)(const void *key_buf,
                                           size_t key_size)
{
   assert(key_size == sizeof(struct panvk_fb_preload_shader_key));
   return get_preload_nir_shader(key_buf);
}

VkResult
panvk_per_arch(cmd_fb_preload)(struct panvk_cmd_buffer *cmdbuf,
                               struct pan_fb_info *fbinfo)
{
   VkResult result = cmd_preload_color_attachments(cmdbuf, fbinfo);
   if (result != VK_SUCCESS)
      return result;

   return cmd_preload_zs_attachments(cmdbuf, fbinfo);
}
