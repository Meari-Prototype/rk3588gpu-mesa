/*
 * Copyright © 2024 Collabora Ltd.
 * Copyright © 2024 Arm Ltd.
 * SPDX-License-Identifier: MIT
 */

#include "panvk_buffer.h"
#include "panvk_cmd_alloc.h"
#include "panvk_clip_cull.h"
#include "panvk_cmd_buffer.h"
#include "panvk_device_memory.h"
#include "panvk_draw_vertex_sysvals.h"
#include "panvk_entrypoints.h"
#include "panvk_polygon_mode_gs.h"
#include "panvk_view_index.h"
#include "panvk_viewport_array.h"

#include "pan_desc.h"
#include "pan_util.h"

#include "util/log.h"
#include "util/u_atomic.h"
#include "vk_util.h"

/* 谓词覆盖 meta 时的加载方式换算只在有条件渲染的架构（v10 起）上有意义：JM
 * 架构的命令缓冲状态里没有这一位，恒为假。 */
static bool
att_cover_meta(const struct panvk_cmd_buffer *cmdbuf)
{
#if PAN_ARCH >= 10
   return cmdbuf->state.cond_render_cover_meta;
#else
   (void)cmdbuf;
   return false;
#endif
}

/* 谓词覆盖 meta 时附件加载方式的换算。谓词覆盖 meta 时图形 meta 的作业同样按
 * 谓词跳过，只跳过绘制时片元作业仍把未定义的瓦片内容写回目的，所以开通道时把
 * DONT_CARE 提为 LOAD（预载目的内容，跳过时内容原样写回）。CLEAR 仍然按清除录：
 * PanVK 的图形 meta 都以 DONT_CARE 开通道，不应出现 CLEAR；出现了写一行原因供
 * 排查。原因只写第一次，之后只计数。 */
static uint32_t att_clear_preload_logs;

static void
att_set_clear_preload(const VkRenderingAttachmentInfo *att, bool cover_meta,
                      bool *clear, bool *preload)
{
   switch (att->loadOp) {
   case VK_ATTACHMENT_LOAD_OP_CLEAR:
      if (cover_meta && p_atomic_inc_return(&att_clear_preload_logs) == 1)
         mesa_loge("panvk: attachment loadOp %d is CLEAR while the predicate "
                   "covers meta: the clear is executed as recorded and the "
                   "skipped draws still load the destination; the graphics meta "
                   "paths open the render pass with DONT_CARE",
                   (int)att->loadOp);
      *clear = true;
      break;
   case VK_ATTACHMENT_LOAD_OP_LOAD:
      *preload = true;
      break;
   case VK_ATTACHMENT_LOAD_OP_NONE:
   case VK_ATTACHMENT_LOAD_OP_DONT_CARE:
      /* This is a very frustrating corner case. From the spec:
       *
       *     VK_ATTACHMENT_STORE_OP_NONE specifies the contents within the
       *     render area are not accessed by the store operation as long as
       *     no values are written to the attachment during the render pass.
       *
       * With VK_ATTACHMENT_LOAD_OP_DONT_CARE + VK_ATTACHMENT_STORE_OP_NONE,
       * we need to preserve the contents throughout partial renders. The
       * easiest way to do that is forcing a preload, so that partial stores
       * for unused attachments will be no-op'd by writing existing contents.
       *
       * TODO: disable preload when we have clean_pixel_write_enable = false
       * as an optimization
       */
      *preload |= att->storeOp == VK_ATTACHMENT_STORE_OP_NONE;
      /* 谓词覆盖 meta：预载目的内容，被跳过的绘制因此把原内容写回。 */
      if (cover_meta)
         *preload = true;
      break;
   default:
      UNREACHABLE("Unsupported loadOp");
   }
}

static struct panvk_image_view *
get_ms2ss_image_view(struct panvk_image_view *iview, uint32_t nr_samples)
{
   assert(nr_samples >= 2 && nr_samples <= 16);
   assert(iview->pview.nr_samples == 1);
   assert(iview->vk.image->create_flags &
          VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT);

   /* sample count 2 is at index 0, 4 at 1, .. */
   uint32_t vidx = 0;
   switch (nr_samples) {
   case VK_SAMPLE_COUNT_2_BIT:
      vidx = 0;
      break;
   case VK_SAMPLE_COUNT_4_BIT:
      vidx = 1;
      break;
   case VK_SAMPLE_COUNT_8_BIT:
      vidx = 2;
      break;
   case VK_SAMPLE_COUNT_16_BIT:
      vidx = 3;
      break;
   default:
      UNREACHABLE("unhandled sample count");
   }
   assert(iview->ms_views[vidx] != VK_NULL_HANDLE);

   struct panvk_image_view *res =
      panvk_image_view_from_handle(iview->ms_views[vidx]);

   assert(res->pview.nr_samples == nr_samples);

   return res;
}

static void
render_state_set_color_attachment(struct panvk_cmd_buffer *cmdbuf,
                                  const VkRenderingAttachmentInfo *att,
                                  uint32_t index)
{
   struct panvk_physical_device *phys_dev =
         to_panvk_physical_device(cmdbuf->vk.base.device->physical);
   struct panvk_cmd_graphics_state *state = &cmdbuf->state.gfx;
   struct pan_fb_info *fbinfo = &state->render.fb.info;
   VK_FROM_HANDLE(panvk_image_view, iview, att->imageView);

   struct panvk_image_view *iview_ss = NULL;
   const bool ms2ss = cmdbuf->state.gfx.render.fb.nr_samples > 1 &&
                      iview->pview.nr_samples == 1;

   if (ms2ss) {
      iview_ss = iview;
      iview =
         get_ms2ss_image_view(iview, cmdbuf->state.gfx.render.fb.nr_samples);
   }

   struct panvk_image *img =
      container_of(iview->vk.image, struct panvk_image, vk);

   state->render.bound_attachments |= MESA_VK_RP_ATTACHMENT_COLOR_BIT(index);
   state->render.color_attachments.iviews[index] = iview;
   state->render.color_attachments.preload_iviews[index] =
      ms2ss ? iview_ss : NULL;
   state->render.color_attachments.fmts[index] = iview->vk.format;
   state->render.color_attachments.samples[index] = img->vk.samples;

#if PAN_ARCH < 9
   for (uint8_t p = 0; p < ARRAY_SIZE(iview->pview.planes); p++) {
      struct pan_image_plane_ref pref =
         pan_image_view_get_plane(&iview->pview, p);

      if (!pref.image)
         continue;

      assert(pref.plane_idx < ARRAY_SIZE(img->planes));
      assert(img->planes[pref.plane_idx].mem->bo != NULL);
      state->render.fb.bos[state->render.fb.bo_count++] =
         img->planes[pref.plane_idx].mem->bo;
   }
#endif

   fbinfo->rts[index].view = &iview->pview;
   fbinfo->rts[index].crc_valid = &state->render.fb.crc_valid[index];
   state->render.fb.nr_samples =
      MAX2(state->render.fb.nr_samples,
           pan_image_view_get_nr_samples(&iview->pview));

   if (att->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) {
      enum pipe_format fmt = vk_format_to_pipe_format(iview->vk.format);
      union pipe_color_union *col =
         (union pipe_color_union *)&att->clearValue.color;
      pan_pack_color(phys_dev->formats.blendable,
                     fbinfo->rts[index].clear_value, col, fmt, false);
   }

   att_set_clear_preload(att, att_cover_meta(cmdbuf),
                         &fbinfo->rts[index].clear,
                         &fbinfo->rts[index].preload);

   if (att->resolveMode != VK_RESOLVE_MODE_NONE) {
      struct panvk_resolve_attachment *resolve_info =
         &state->render.color_attachments.resolve[index];
      VK_FROM_HANDLE(panvk_image_view, resolve_iview, att->resolveImageView);

      /* VUID-VkRenderingAttachmentInfo-imageView-06862 and
       * VUID-VkRenderingAttachmentInfo-imageView-06863:
       * If resolveMode != NONE, then
       * resolveView == NULL iff. multisampledRenderToSingleSampledEnable */
      assert(ms2ss == (resolve_iview == NULL));

      resolve_info->mode = att->resolveMode;
      if (!ms2ss) {
         resolve_info->dst_iview = resolve_iview;
      } else {
         assert(iview_ss);
         resolve_info->dst_iview = iview_ss;
         assert(resolve_info->dst_iview->pview.nr_samples == 1);
      }
   }
}

static void
render_state_set_z_attachment(struct panvk_cmd_buffer *cmdbuf,
                              const VkRenderingAttachmentInfo *att)
{
   struct panvk_cmd_graphics_state *state = &cmdbuf->state.gfx;
   struct pan_fb_info *fbinfo = &state->render.fb.info;
   VK_FROM_HANDLE(panvk_image_view, iview, att->imageView);

   struct panvk_image_view *iview_ss = NULL;
   const bool ms2ss = cmdbuf->state.gfx.render.fb.nr_samples > 1 &&
                      iview->pview.nr_samples == 1;

   if (ms2ss) {
      iview_ss = iview;
      iview =
         get_ms2ss_image_view(iview, cmdbuf->state.gfx.render.fb.nr_samples);
   }

   struct panvk_image *img =
      container_of(iview->vk.image, struct panvk_image, vk);

#if PAN_ARCH < 9
   /* Depth plane always comes first. */
   state->render.fb.bos[state->render.fb.bo_count++] = img->planes[0].mem->bo;
#endif

   state->render.z_attachment.fmt = iview->vk.format;
   state->render.bound_attachments |= MESA_VK_RP_ATTACHMENT_DEPTH_BIT;

   state->render.zs_pview = iview->pview;
   fbinfo->zs.view.zs = &state->render.zs_pview;

   /* Fixup view format when the image is multiplanar. */
   if (panvk_image_is_planar_depth_stencil(img))
      state->render.zs_pview.format = panvk_image_depth_only_pfmt(img);

   state->render.zs_pview.planes[0] = (struct pan_image_plane_ref){
      .image = &img->planes[0].image,
      .plane_idx = 0,
   };
   state->render.zs_pview.planes[1] = (struct pan_image_plane_ref){0};
   state->render.fb.nr_samples =
      MAX2(state->render.fb.nr_samples,
           pan_image_view_get_nr_samples(&iview->pview));
   state->render.z_attachment.iview = iview;
   state->render.z_attachment.preload_iview = ms2ss ? iview_ss : NULL;

   /* D24S8 is a single plane format where the depth/stencil are interleaved.
    * If we touch the depth component, we need to make sure the stencil
    * component is preserved, hence the preload, and the view format adjusment.
    */
   if (panvk_image_is_interleaved_depth_stencil(img)) {
      fbinfo->zs.preload.s = true;
      cmdbuf->state.gfx.render.zs_pview.format =
         img->planes[0].image.props.format;
   } else {
      state->render.zs_pview.format = panvk_image_depth_only_pfmt(img);
   }

   if (att->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR)
      fbinfo->zs.clear_value.depth = att->clearValue.depthStencil.depth;

   att_set_clear_preload(att, att_cover_meta(cmdbuf),
                         &fbinfo->zs.clear.z, &fbinfo->zs.preload.z);

   if (att->resolveMode != VK_RESOLVE_MODE_NONE) {
      struct panvk_resolve_attachment *resolve_info =
         &state->render.z_attachment.resolve;
      VK_FROM_HANDLE(panvk_image_view, resolve_iview, att->resolveImageView);

      resolve_info->mode = att->resolveMode;
      if (!ms2ss) {
         resolve_info->dst_iview = resolve_iview;
      } else {
         assert(iview_ss);
         resolve_info->dst_iview = iview_ss;
         assert(resolve_info->dst_iview->pview.nr_samples == 1);
      }
   }
}

static void
render_state_set_s_attachment(struct panvk_cmd_buffer *cmdbuf,
                              const VkRenderingAttachmentInfo *att)
{
   struct panvk_cmd_graphics_state *state = &cmdbuf->state.gfx;
   struct pan_fb_info *fbinfo = &state->render.fb.info;
   VK_FROM_HANDLE(panvk_image_view, iview, att->imageView);

   struct panvk_image_view *iview_ss = NULL;
   const bool ms2ss = cmdbuf->state.gfx.render.fb.nr_samples > 1 &&
                      iview->pview.nr_samples == 1;

   if (ms2ss) {
      iview_ss = iview;
      iview =
         get_ms2ss_image_view(iview, cmdbuf->state.gfx.render.fb.nr_samples);
   }

   struct panvk_image *img =
      container_of(iview->vk.image, struct panvk_image, vk);

#if PAN_ARCH < 9
   /* The stencil plane is always last. */
   state->render.fb.bos[state->render.fb.bo_count++] =
      img->planes[img->plane_count - 1].mem->bo;
#endif

   state->render.s_attachment.fmt = iview->vk.format;
   state->render.bound_attachments |= MESA_VK_RP_ATTACHMENT_STENCIL_BIT;

   state->render.s_pview = iview->pview;
   fbinfo->zs.view.s = &state->render.s_pview;

   if (panvk_image_is_planar_depth_stencil(img)) {
      state->render.s_pview.format = panvk_image_stencil_only_pfmt(img);
      state->render.s_pview.planes[0] = (struct pan_image_plane_ref){0};
      state->render.s_pview.planes[1] = (struct pan_image_plane_ref){
         .image = &img->planes[1].image,
         .plane_idx = 0,
      };
   } else {
      state->render.s_pview.format = panvk_image_stencil_only_pfmt(img);
      state->render.s_pview.planes[0] = (struct pan_image_plane_ref){
         .image = &img->planes[0].image,
         .plane_idx = 0,
      };
      state->render.s_pview.planes[1] = (struct pan_image_plane_ref){0};
   }

   state->render.fb.nr_samples =
      MAX2(state->render.fb.nr_samples,
           pan_image_view_get_nr_samples(&iview->pview));
   state->render.s_attachment.iview = iview;
   state->render.s_attachment.preload_iview = ms2ss ? iview_ss : NULL;

   /* If the depth and stencil attachments point to the same image,
    * and the format is D24S8, we can combine them in a single view
    * addressing both components.
    */
   if (state->render.s_pview.format == PIPE_FORMAT_X24S8_UINT &&
       state->render.z_attachment.iview &&
       state->render.z_attachment.iview->vk.image == iview->vk.image) {
      state->render.zs_pview.format = PIPE_FORMAT_Z24_UNORM_S8_UINT;
      fbinfo->zs.preload.s = false;
      fbinfo->zs.view.s = NULL;

   /* If there was no depth attachment, and the image format is D24S8,
    * we use the depth+stencil slot, so we can benefit from AFBC, which
    * is not supported on the stencil-only slot on Bifrost.
    */
   } else if (img->vk.format == VK_FORMAT_D24_UNORM_S8_UINT &&
              state->render.s_pview.format == PIPE_FORMAT_X24S8_UINT &&
              fbinfo->zs.view.zs == NULL) {
      fbinfo->zs.view.zs = &state->render.s_pview;
      state->render.s_pview.format = PIPE_FORMAT_Z24_UNORM_S8_UINT;
      fbinfo->zs.preload.z = true;
      fbinfo->zs.view.s = NULL;
   }

   if (att->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR)
      fbinfo->zs.clear_value.stencil = att->clearValue.depthStencil.stencil;

   att_set_clear_preload(att, att_cover_meta(cmdbuf),
                         &fbinfo->zs.clear.s, &fbinfo->zs.preload.s);

   if (att->resolveMode != VK_RESOLVE_MODE_NONE) {
      struct panvk_resolve_attachment *resolve_info =
         &state->render.s_attachment.resolve;
      VK_FROM_HANDLE(panvk_image_view, resolve_iview, att->resolveImageView);

      resolve_info->mode = att->resolveMode;
      if (!ms2ss) {
         resolve_info->dst_iview = resolve_iview;
      } else {
         assert(iview_ss);
         resolve_info->dst_iview = iview_ss;
         assert(resolve_info->dst_iview->pview.nr_samples == 1);
      }
   }
}

void
panvk_per_arch(cmd_init_render_state)(struct panvk_cmd_buffer *cmdbuf,
                                      const VkRenderingInfo *pRenderingInfo)
{
   struct panvk_physical_device *phys_dev =
         to_panvk_physical_device(cmdbuf->vk.base.device->physical);
   struct panvk_cmd_graphics_state *state = &cmdbuf->state.gfx;
   struct pan_fb_info *fbinfo = &state->render.fb.info;
   uint32_t att_width = UINT32_MAX, att_height = UINT32_MAX;

   state->render.flags = pRenderingInfo->flags;
   state->render.in_render_pass = true;

   BITSET_SET(state->dirty, PANVK_CMD_GRAPHICS_DIRTY_RENDER_STATE);

#if PAN_ARCH < 9
   state->render.fb.bo_count = 0;
   memset(state->render.fb.bos, 0, sizeof(state->render.fb.bos));
#endif

   state->render.first_provoking_vertex = U_TRISTATE_UNSET;
#if PAN_ARCH >= 10
   state->render.maybe_set_tds_provoking_vertex = NULL;
   state->render.maybe_set_fbds_provoking_vertex = NULL;
#endif
   memset(state->render.fb.crc_valid, 0, sizeof(state->render.fb.crc_valid));
   memset(&state->render.color_attachments, 0,
          sizeof(state->render.color_attachments));
   memset(&state->render.z_attachment, 0, sizeof(state->render.z_attachment));
   memset(&state->render.s_attachment, 0, sizeof(state->render.s_attachment));
   state->render.bound_attachments = 0;

   const VkMultisampledRenderToSingleSampledInfoEXT *ms2ss_info =
      vk_find_struct_const(pRenderingInfo,
                           MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_INFO_EXT);
   const bool ms2ss = ms2ss_info
                         ? ms2ss_info->multisampledRenderToSingleSampledEnable
                         : VK_FALSE;

   cmdbuf->state.gfx.render.layer_count = pRenderingInfo->viewMask ?
      util_last_bit(pRenderingInfo->viewMask) :
      pRenderingInfo->layerCount;
   cmdbuf->state.gfx.render.view_mask = pRenderingInfo->viewMask;
   *fbinfo = (struct pan_fb_info){
      .tile_buf_budget = pan_query_optimal_tib_size(PAN_ARCH, phys_dev->model),
      .z_tile_buf_budget = pan_query_optimal_z_tib_size(PAN_ARCH, phys_dev->model),
      .nr_samples = 0,
      .rt_count = pRenderingInfo->colorAttachmentCount,
   };
   /* In case ms2ss is enabled, use the provided sample count.
    * All attachments need to have sample count == 1 or the provided value.
    * But, if all attachments have 1, we would end up choosing the wrong value
    * if we don't set it here already. */
   cmdbuf->state.gfx.render.fb.nr_samples =
      ms2ss ? ms2ss_info->rasterizationSamples : 1;

   assert(pRenderingInfo->colorAttachmentCount <= ARRAY_SIZE(fbinfo->rts));

   for (uint32_t i = 0; i < pRenderingInfo->colorAttachmentCount; i++) {
      const VkRenderingAttachmentInfo *att =
         &pRenderingInfo->pColorAttachments[i];
      VK_FROM_HANDLE(panvk_image_view, iview, att->imageView);

      if (!iview)
         continue;

      render_state_set_color_attachment(cmdbuf, att, i);
      att_width = MIN2(iview->vk.extent.width, att_width);
      att_height = MIN2(iview->vk.extent.height, att_height);
   }

   if (pRenderingInfo->pDepthAttachment &&
       pRenderingInfo->pDepthAttachment->imageView != VK_NULL_HANDLE) {
      const VkRenderingAttachmentInfo *att = pRenderingInfo->pDepthAttachment;
      VK_FROM_HANDLE(panvk_image_view, iview, att->imageView);

      if (iview) {
         assert(iview->vk.image->aspects & VK_IMAGE_ASPECT_DEPTH_BIT);
         render_state_set_z_attachment(cmdbuf, att);
         att_width = MIN2(iview->vk.extent.width, att_width);
         att_height = MIN2(iview->vk.extent.height, att_height);
      }
   }

   if (pRenderingInfo->pStencilAttachment &&
       pRenderingInfo->pStencilAttachment->imageView != VK_NULL_HANDLE) {
      const VkRenderingAttachmentInfo *att = pRenderingInfo->pStencilAttachment;
      VK_FROM_HANDLE(panvk_image_view, iview, att->imageView);

      if (iview) {
         assert(iview->vk.image->aspects & VK_IMAGE_ASPECT_STENCIL_BIT);
         render_state_set_s_attachment(cmdbuf, att);
         att_width = MIN2(iview->vk.extent.width, att_width);
         att_height = MIN2(iview->vk.extent.height, att_height);
      }
   }

   fbinfo->draw_extent.minx = pRenderingInfo->renderArea.offset.x;
   fbinfo->draw_extent.maxx = pRenderingInfo->renderArea.offset.x +
                              pRenderingInfo->renderArea.extent.width - 1;
   fbinfo->draw_extent.miny = pRenderingInfo->renderArea.offset.y;
   fbinfo->draw_extent.maxy = pRenderingInfo->renderArea.offset.y +
                              pRenderingInfo->renderArea.extent.height - 1;

   fbinfo->frame_bounding_box = fbinfo->draw_extent;

   if (state->render.bound_attachments) {
      fbinfo->width = att_width;
      fbinfo->height = att_height;
   } else {
      fbinfo->width = fbinfo->draw_extent.maxx + 1;
      fbinfo->height = fbinfo->draw_extent.maxy + 1;
   }

   assert(fbinfo->width && fbinfo->height);
}

void
panvk_per_arch(cmd_select_tile_size)(struct panvk_cmd_buffer *cmdbuf)
{
   struct pan_fb_info *fbinfo = &cmdbuf->state.gfx.render.fb.info;

   /* In case we never emitted tiler/framebuffer descriptors, we emit the
    * current sample count and compute tile size */
   if (fbinfo->nr_samples == 0) {
      fbinfo->nr_samples = cmdbuf->state.gfx.render.fb.nr_samples;
      GENX(pan_select_tile_size)(fbinfo);

#if PAN_ARCH != 6
      if (fbinfo->cbuf_allocation > fbinfo->tile_buf_budget) {
         vk_perf(VK_LOG_OBJS(&cmdbuf->vk.base),
                 "Using too much tile-memory, disabling pipelining");
      }
#endif
   } else {
      /* In case we already emitted tiler/framebuffer descriptors, we ensure
       * that the sample count didn't change (this should never happen) */
      assert(fbinfo->nr_samples == cmdbuf->state.gfx.render.fb.nr_samples);
   }
}

void
panvk_per_arch(cmd_force_fb_preload)(struct panvk_cmd_buffer *cmdbuf,
                                     const VkRenderingInfo *render_info)
{
   /* We force preloading for all active attachments when the render area is
    * unaligned or when a barrier flushes prior draw calls in the middle of a
    * render pass.  The two cases can be distinguished by whether a
    * render_info is provided.
    *
    * When the render area is unaligned, we force preloading to preserve
    * contents falling outside of the render area.  We also make sure the
    * initial attachment clears are performed.
    */
   struct panvk_cmd_graphics_state *state = &cmdbuf->state.gfx;
   struct pan_fb_info *fbinfo = &state->render.fb.info;
   VkClearAttachment clear_atts[MAX_RTS + 2];
   uint32_t clear_att_count = 0;

   if (!state->render.bound_attachments)
      return;

   for (unsigned i = 0; i < fbinfo->rt_count; i++) {
      if (!fbinfo->rts[i].view)
         continue;

      fbinfo->rts[i].preload = true;

      if (fbinfo->rts[i].clear) {
         if (render_info) {
            const VkRenderingAttachmentInfo *att =
               &render_info->pColorAttachments[i];

            clear_atts[clear_att_count++] = (VkClearAttachment){
               .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
               .colorAttachment = i,
               .clearValue = att->clearValue,
            };
         }
         fbinfo->rts[i].clear = false;
      }
   }

   if (fbinfo->zs.view.zs) {
      fbinfo->zs.preload.z = true;

      if (fbinfo->zs.clear.z) {
         if (render_info) {
            const VkRenderingAttachmentInfo *att =
               render_info->pDepthAttachment;

            clear_atts[clear_att_count++] = (VkClearAttachment){
               .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
               .clearValue = att->clearValue,
            };
         }
         fbinfo->zs.clear.z = false;
      }
   }

   if (fbinfo->zs.view.s ||
       (fbinfo->zs.view.zs &&
        util_format_is_depth_and_stencil(fbinfo->zs.view.zs->format))) {
      fbinfo->zs.preload.s = true;

      if (fbinfo->zs.clear.s) {
         if (render_info) {
            const VkRenderingAttachmentInfo *att =
               render_info->pStencilAttachment;

            clear_atts[clear_att_count++] = (VkClearAttachment){
               .aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT,
               .clearValue = att->clearValue,
            };
         }

         fbinfo->zs.clear.s = false;
      }
   }

#if PAN_ARCH >= 10
   /* insert a barrier for preload */
   const VkMemoryBarrier2 mem_barrier = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
      .srcStageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                      VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT |
                      VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
      .srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
                       VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
      .dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
      .dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
   };
   const VkDependencyInfo dep_info = {
      .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
      .memoryBarrierCount = 1,
      .pMemoryBarriers = &mem_barrier,
   };
   panvk_per_arch(CmdPipelineBarrier2)(panvk_cmd_buffer_to_handle(cmdbuf),
                                       &dep_info);
#endif

   if (clear_att_count && render_info) {
      VkClearRect clear_rect = {
         .rect = render_info->renderArea,
         .baseArrayLayer = 0,
         .layerCount = render_info->viewMask ? 1 : render_info->layerCount,
      };

      panvk_per_arch(CmdClearAttachments)(panvk_cmd_buffer_to_handle(cmdbuf),
                                          clear_att_count, clear_atts, 1,
                                          &clear_rect);
   }
}

void
panvk_per_arch(cmd_preload_render_area_border)(
   struct panvk_cmd_buffer *cmdbuf, const VkRenderingInfo *render_info)
{
   const unsigned meta_tile_size = pan_meta_tile_size(PAN_ARCH);
   struct panvk_cmd_graphics_state *state = &cmdbuf->state.gfx;
   struct pan_fb_info *fbinfo = &state->render.fb.info;

   bool render_area_is_aligned =
      ((fbinfo->draw_extent.minx | fbinfo->draw_extent.miny) %
       meta_tile_size) == 0 &&
      (fbinfo->draw_extent.maxx + 1 == fbinfo->width ||
       (fbinfo->draw_extent.maxx % meta_tile_size) == (meta_tile_size - 1)) &&
      (fbinfo->draw_extent.maxy + 1 == fbinfo->height ||
       (fbinfo->draw_extent.maxy % meta_tile_size) == (meta_tile_size - 1));

   /* If the render area is aligned on the meta tile size, we're good. */
   if (!render_area_is_aligned)
      panvk_per_arch(cmd_force_fb_preload)(cmdbuf, render_info);
}

static void
prepare_iam_sysvals(struct panvk_cmd_buffer *cmdbuf, BITSET_WORD *dirty_sysvals)
{
   const struct vk_input_attachment_location_state *ial =
      &cmdbuf->vk.dynamic_graphics_state.ial;
   struct panvk_input_attachment_info iam[INPUT_ATTACHMENT_MAP_SIZE];
   uint32_t catt_count =
      ial->color_attachment_count == MESA_VK_COLOR_ATTACHMENT_COUNT_UNKNOWN
         ? MAX_RTS
         : ial->color_attachment_count;

   memset(iam, ~0, sizeof(iam));

   assert(catt_count <= MAX_RTS);

   for (uint32_t i = 0; i < catt_count; i++) {
      if (ial->color_map[i] == MESA_VK_ATTACHMENT_UNUSED ||
          !(cmdbuf->state.gfx.render.bound_attachments &
            MESA_VK_RP_ATTACHMENT_COLOR_BIT(i)))
         continue;

      VkFormat fmt = cmdbuf->state.gfx.render.color_attachments.fmts[i];
      enum pipe_format pfmt = vk_format_to_pipe_format(fmt);
      struct mali_internal_conversion_packed conv;
      uint32_t ia_idx = ial->color_map[i] + 1;
      assert(ia_idx < ARRAY_SIZE(iam));

      iam[ia_idx].target = PANVK_COLOR_ATTACHMENT(i);

      pan_pack(&conv, INTERNAL_CONVERSION, cfg) {
         cfg.memory_format =
            GENX(pan_dithered_format_from_pipe_format)(pfmt, false);
#if PAN_ARCH < 9
         cfg.register_format =
            vk_format_is_uint(fmt)   ? MALI_REGISTER_FILE_FORMAT_U32
            : vk_format_is_sint(fmt) ? MALI_REGISTER_FILE_FORMAT_I32
                                     : MALI_REGISTER_FILE_FORMAT_F32;
#endif
      }

      iam[ia_idx].conversion = conv.opaque[0];
   }

   if (ial->depth_att != MESA_VK_ATTACHMENT_UNUSED) {
      uint32_t ia_idx =
         ial->depth_att == MESA_VK_ATTACHMENT_NO_INDEX ? 0 : ial->depth_att + 1;

      assert(ia_idx < ARRAY_SIZE(iam));
      iam[ia_idx].target = PANVK_ZS_ATTACHMENT;

#if PAN_ARCH < 9
      /* On v7, we need to pass the depth format around. If we use a conversion
       * of zero, like we do on v9+, the GPU reports an INVALID_INSTR_ENC. */
      VkFormat fmt = cmdbuf->state.gfx.render.z_attachment.fmt;
      enum pipe_format pfmt = vk_format_to_pipe_format(fmt);
      struct mali_internal_conversion_packed conv;

      pan_pack(&conv, INTERNAL_CONVERSION, cfg) {
         cfg.register_format = MALI_REGISTER_FILE_FORMAT_F32;
         cfg.memory_format =
            GENX(pan_dithered_format_from_pipe_format)(pfmt, false);
      }
      iam[ia_idx].conversion = conv.opaque[0];
#endif
   }

   if (ial->stencil_att != MESA_VK_ATTACHMENT_UNUSED) {
      uint32_t ia_idx =
         ial->stencil_att == MESA_VK_ATTACHMENT_NO_INDEX ? 0 : ial->stencil_att + 1;

      assert(ia_idx < ARRAY_SIZE(iam));
      iam[ia_idx].target = PANVK_ZS_ATTACHMENT;
   }

   for (uint32_t i = 0; i < ARRAY_SIZE(iam); i++)
      set_gfx_sysval(cmdbuf, dirty_sysvals, iam[i], iam[i]);
}

/* rk3588gpu-win：视口数组的一条记录，格式见 panvk_viewport_array.h。四个分量
 * 一组，着色器按 16 字节读一次再取前 3 个，所以第 4 个分量留在记录里。
 */
struct panvk_viewport_record {
   float scale[4];
   float offset[4];
};

static_assert(sizeof(struct panvk_viewport_record) ==
              PANVK_VIEWPORT_ARRAY_ENTRY_SIZE,
              "one viewport record per array entry");
static_assert(offsetof(struct panvk_viewport_record, offset) ==
              PANVK_VIEWPORT_ARRAY_OFFSET_OFFSET,
              "the offset half follows the scale half");

/* rk3588gpu-win：逐视口的两个数组在命令缓冲内存里分配，分配不到时静默退化成"不做
 * 逐视口的事"：视口数组的地址不写（着色器仍按 0 号视口那组 sysval 算），逐视口裁剪框
 * 的个数写 0（片元着色器整段跳过，只按硬件并集画）。都出画面问题而不出错，所以留一条
 * 日志写下对象、哪个字段与活动视口个数；两个字段各写第一次，之后只计数。
 */

#if PAN_ARCH >= 9
static void
viewport_array_alloc_failed(const struct panvk_cmd_buffer *cmdbuf,
                            const char *field, unsigned viewport_count)
{
   /* 'v' 是 viewports，其余是 scissors */
   static unsigned logged[2];
   unsigned *count = &logged[field[0] != 'v'];

   if ((*count)++ > 0)
      return;

   mesa_logw("panvk: %p: per-viewport %s array for %u active viewport(s) could "
             "not be allocated; falling back to the viewport 0 sysvals / the "
             "hardware scissor union",
             (void *)cmdbuf, field, viewport_count);
}

/* 这次绘制要不要视口数组（判定见 panvk_viewport_array_needed）。读者按每个绑着的
 * 着色器的每个变体用到的 sysval 位图查，不按绘制路径的形状推断"哪个变体是硬件顶点
 * 阶段"：有细分时硬件顶点阶段是域着色器的硬件变体，有几何着色器时读者分在它的
 * 各段，绑了网格着色器时是网格的光栅段，逐种路径列举会漏。漏掉读者时地址留 0，着色器按 0 地址读全局内存，GPU
 * 页错误。视口数组与片元着色器的逐视口裁剪框两处用同一个结果。 */
static bool
gfx_uses_viewport_array(const struct panvk_cmd_buffer *cmdbuf)
{
   const struct panvk_shader *vp_bound[] = {
      cmdbuf->state.gfx.vs.shader,  cmdbuf->state.gfx.tcs.shader,
      cmdbuf->state.gfx.tes.shader, cmdbuf->state.gfx.gs.shader,
      cmdbuf->state.gfx.ms.shader,  cmdbuf->state.gfx.fs.shader,
   };
   uint32_t vp_readers = 0;

   for (unsigned i = 0; i < ARRAY_SIZE(vp_bound); i++) {
      const struct panvk_shader *bound = vp_bound[i];

      if (bound == NULL)
         continue;

      /* 没编的变体（例如静态数量的 count 段）位图是全 0 */
      for (unsigned v = 0; v < panvk_shader_num_variants(bound->vk.stage);
           v++) {
         const struct panvk_shader_variant *variant =
            bound->vk.stage == MESA_SHADER_GEOMETRY
               ? panvk_shader_gs_variant(bound, v)
               : &bound->variants[v];

         if (shader_uses_sysval(variant, graphics, viewport_array.addr))
            vp_readers |= BITFIELD_BIT(bound->vk.stage);
      }
   }

   return panvk_viewport_array_needed(
      cmdbuf->vk.dynamic_graphics_state.vp.viewport_count, vp_readers,
      cmdbuf->state.gfx.vk_meta);
}
#endif

#if PAN_ARCH >= 10
/* rk3588gpu-win：这次绘制的裁剪距离个数取自哪一份着色器：绑了网格着色器时取它，
 * 否则是最后一个几何前端阶段，按几何、域、顶点着色器的次序取第一个绑定了的
 * （panvk_clip_cull_count_stage）。绑了网格着色器时硬件顶点阶段运行的是网格光栅段，
 * 个数是网格着色器声明的；网格、几何、细分不会同时绑定，因此网格优先。有几何着色器
 * 时硬件顶点阶段运行的是 rast 段（逐个输出顶点重运行几何着色器），个数是
 * 几何着色器声明的；有细分、没有几何着色器时是域着色器的硬件变体，个数是域着色器
 * 声明的；其余是顶点着色器。元操作内部绑的图形管线没有网格、几何与细分阶段，三者都按
 * 没有绑定处理（同 csf/panvk_vX_cmd_draw.c 的 get_ms、get_gs、get_tes）。个数在
 * panvk_shader 上（编译与反序列化时填，见 panvk_vX_shader.c），与变体无关。剔除
 * 距离的个数取自同一份着色器。
 */
static const struct panvk_shader *
get_clip_cull_count_shader(const struct panvk_cmd_buffer *cmdbuf)
{
   const bool meta = cmdbuf->state.gfx.vk_meta;
   const struct panvk_shader *ms = meta ? NULL : cmdbuf->state.gfx.ms.shader;
   const struct panvk_shader *gs = meta ? NULL : cmdbuf->state.gfx.gs.shader;
   const struct panvk_shader *tes = meta ? NULL : cmdbuf->state.gfx.tes.shader;

   if (ms != NULL)
      return ms;

   switch (panvk_clip_cull_count_stage(gs != NULL, tes != NULL)) {
   case MESA_SHADER_GEOMETRY:
      return gs;
   case MESA_SHADER_TESS_EVAL:
      return tes;
   default:
      return cmdbuf->state.gfx.vs.shader;
   }
}

static uint32_t
get_clip_distance_count(const struct panvk_cmd_buffer *cmdbuf)
{
   const struct panvk_shader *prerast = get_clip_cull_count_shader(cmdbuf);

   return prerast ? prerast->clip_distance_array_size : 0;
}

static uint32_t
get_cull_distance_count(const struct panvk_cmd_buffer *cmdbuf)
{
   const struct panvk_shader *prerast = get_clip_cull_count_shader(cmdbuf);

   return prerast ? prerast->cull_distance_array_size : 0;
}
#endif

void
panvk_per_arch(cmd_prepare_draw_sysvals)(struct panvk_cmd_buffer *cmdbuf,
                                         const struct panvk_draw_info *info)
{
   struct vk_color_blend_state *cb = &cmdbuf->vk.dynamic_graphics_state.cb;
   const struct panvk_shader_variant *fs =
      panvk_shader_only_variant(get_fs(cmdbuf));
   uint32_t noperspective_varyings = fs ? fs->info.varyings.noperspective : 0;
   BITSET_DECLARE(dirty_sysvals, MAX_SYSVAL_FAUS) = {0};

   set_gfx_sysval(cmdbuf, dirty_sysvals, vs.noperspective_varyings,
                  noperspective_varyings);
   set_gfx_sysval(cmdbuf, dirty_sysvals, vs.first_vertex, info->vertex.base);
   set_gfx_sysval(cmdbuf, dirty_sysvals, vs.base_instance, info->instance.base);

#if PAN_ARCH >= 9
   /* rk3588gpu-win：哪些顶点属性取自按实例前进的绑定。软件顶点着色器按这个掩码把逐实例
    * 属性的顶点号操作数换成实例号（panvk_nir_lower_vs_sw_instance_attribs），硬件
    * 顶点阶段不读这个字，按下标掩码不会因此多写推常量。 */
   {
      const struct vk_vertex_input_state *vi =
         cmdbuf->vk.dynamic_graphics_state.vi;
      uint32_t instance_attribs = 0;

      u_foreach_bit(i, vi->attributes_valid) {
         if (vi->bindings[vi->attributes[i].binding].input_rate ==
             VK_VERTEX_INPUT_RATE_INSTANCE)
            instance_attribs |= BITFIELD_BIT(i);
      }

      set_gfx_sysval(cmdbuf, dirty_sysvals, vs.instance_attribs,
                     instance_attribs);
   }
#endif

   /* rk3588gpu-win：poly 的 rast 段按这两个值取输入的 provoking vertex 与送光栅化
    * 的流号。流输出的位置按 provoking vertex 的次序算，所以每个绘制都要与动态状态
    * 一致；多流时 rast 只保留选中流的顶点，其余把位置分量写成 NaN 丢掉。
    * 不用这两项的程序不读这两个字，按下标掩码后不会因此多写推常量。
    */
   set_gfx_sysval(cmdbuf, dirty_sysvals, rast.provoking_last,
                  cmdbuf->vk.dynamic_graphics_state.rs.provoking_vertex ==
                     VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT);
   set_gfx_sysval(cmdbuf, dirty_sysvals, rast.rasterization_stream,
                  cmdbuf->vk.dynamic_graphics_state.rs.rasterization_stream);

#if PAN_ARCH >= 10
   /* rk3588gpu-win：管线统计的结果地址、启用位与"有没有应用的几何着色器"。
    * 片元着色器的片元调用计数与几何路径的 pre-GS 都读这三个字；没有活动的统计
    * 查询时前两个是 0，着色器把地址换成只读汇点。api_gs 为 0 时几何两项也指汇点
    * （内部直通几何着色器不算应用 GS）。统计查询只在 CSF（v10 起）实现。
    */
   set_gfx_sysval(cmdbuf, dirty_sysvals, stat_query.base,
                  cmdbuf->state.pipeline_stats.base);
   set_gfx_sysval(cmdbuf, dirty_sysvals, stat_query.flags,
                  cmdbuf->state.pipeline_stats.flags);

   const struct panvk_shader *stat_gs =
      cmdbuf->state.gfx.vk_meta ? NULL : cmdbuf->state.gfx.gs.shader;

   set_gfx_sysval(cmdbuf, dirty_sysvals, stat_query.api_gs,
                  stat_gs != NULL && !stat_gs->is_passthrough);

   /* rk3588gpu-win：裁剪距离的个数。片元着色器按这个个数逐个判插值后的裁剪
    * 距离（规则见 panvk_clip_cull.h），个数取硬件顶点阶段实际运行的那一段声明的个数。
    * 换绑顶点着色器、域着色器或几何着色器都可能变，所以每次绘制都算一遍：值不变时
    * set_gfx_sysval 不置脏位，命令流不多出指令；没编进裁剪判断的片元着色器不读这个
    * 字，按下标掩码后不会因此多写推常量。个数为 0 时片元着色器整段跳过。
    *
    * rk3588gpu-win：剔除距离的个数同一份来源，判法也见 panvk_clip_cull.h。
    */
   set_gfx_sysval(cmdbuf, dirty_sysvals, fs_clip_cull.clip_count,
                  get_clip_distance_count(cmdbuf));
   set_gfx_sysval(cmdbuf, dirty_sysvals, fs_clip_cull.cull_count,
                  get_cull_distance_count(cmdbuf));

   /* rk3588gpu-win：多边形模式的三个 sysval。cull_mode 与 front_ccw 只在绑了
    * 多边形模式几何着色器的绘制上填（只有它读这两个字）；朝向开关每次绘制都算
    * 一遍——绑了取 1、没绑取 0，应用打开 fillModeNonSolid 时片元着色器读它判断
    * gl_FrontFacing 取哪一边。值没变时 set_gfx_sysval 不置脏位；没编进判断的程序
    * 不读这些字，按下标掩码不会因此多写推常量。
    */
   const struct panvk_shader *pm_gs =
      cmdbuf->state.gfx.vk_meta ? NULL : cmdbuf->state.gfx.gs.shader;
   const bool polygon_gs_bound = pm_gs != NULL && pm_gs->is_polygon_mode;

   if (polygon_gs_bound) {
      const struct vk_rasterization_state *rs =
         &cmdbuf->vk.dynamic_graphics_state.rs;

      /* 对照变体 far_edge（panvk_polygon_mode_gs.h 的"对照变体"）：线模式的绘制
       * 不剔除，原本被剔除的三角形也画出来。只在 PANVK_DEBUG 选中这个变体时生效，
       * 作用于进程内所有线模式的绘制。 */
      const bool far_edge =
         panvk_polygon_mode_debug_variant() ==
            PANVK_POLYGON_MODE_VARIANT_FAR_EDGE &&
         rs->polygon_mode == VK_POLYGON_MODE_LINE;

      set_gfx_sysval(cmdbuf, dirty_sysvals, polygon_mode.cull_mode,
                     far_edge ? VK_CULL_MODE_NONE : rs->cull_mode);
      set_gfx_sysval(cmdbuf, dirty_sysvals, polygon_mode.front_ccw,
                     rs->front_face == VK_FRONT_FACE_COUNTER_CLOCKWISE);

      /* 深度偏移：硬件只对三角形图元加，这次绘制送去光栅化的是线或点，由多边形
       * 模式几何着色器按原三角形算（参数的含义见 panvk_polygon_mode_gs.h）。
       * 最小可分辨差按这次渲染的深度附件格式取；没有深度附件时格式是
       * VK_FORMAT_UNDEFINED，四个字全 0。 */
      const struct panvk_polygon_mode_depth_bias bias =
         panvk_polygon_mode_depth_bias_init(
            rs->depth_bias.enable, rs->depth_bias.constant_factor,
            rs->depth_bias.slope_factor, rs->depth_bias.clamp,
            vk_format_to_pipe_format(
               cmdbuf->state.gfx.render.z_attachment.fmt));

      set_gfx_sysval(cmdbuf, dirty_sysvals, polygon_mode_depth_bias.constant,
                     bias.constant);
      set_gfx_sysval(cmdbuf, dirty_sysvals, polygon_mode_depth_bias.slope,
                     bias.slope);
      set_gfx_sysval(cmdbuf, dirty_sysvals, polygon_mode_depth_bias.clamp,
                     bias.clamp);
      set_gfx_sysval(cmdbuf, dirty_sysvals, polygon_mode_depth_bias.float_r,
                     bias.float_r);
      set_gfx_sysval(
         cmdbuf, dirty_sysvals, polygon_mode_depth_bias.ndc_min,
         cmdbuf->vk.dynamic_graphics_state.vp.depth_clip_negative_one_to_one
            ? -1.0f
            : 0.0f);

      /* 图元重启的索引带：展开内核另存了对调标志时，线模式的几何着色器按它把
       * 线带换回应用的顶点序。条件与发展开内核的一方（csf/panvk_vX_cmd_gs.c 的
       * cmd_gs_launch_chain）是同一个函数、同一组输入；细分绘制的拓扑是补丁，
       * 不是三角形带，取 0。只有内部多边形模式几何着色器读这些标志，应用几何
       * 着色器的多边形模式变体（is_passthrough 为假）取 0。 */
      const struct vk_input_assembly_state *ia =
         &cmdbuf->vk.dynamic_graphics_state.ia;

      set_gfx_sysval(
         cmdbuf, dirty_sysvals, polygon_mode_restart.swapped_flags,
         panvk_polygon_mode_swapped_flags(
            pm_gs->is_passthrough, rs->polygon_mode == VK_POLYGON_MODE_LINE,
            info->index.size && ia->primitive_restart_enable,
            vk_topology_to_mesa(ia->primitive_topology)));
   }

   set_gfx_sysval(cmdbuf, dirty_sysvals, fs_polygon_mode.facing,
                  polygon_gs_bound);

   /* 多视图渲染里绑了几何着色器的绘制拆成每个视图一遍，软件变体从这个字读这一遍
    * 的视图号（见 panvk_view_index.h）。没有拆的绘制填 0，值没变时不置脏位。 */
   set_gfx_sysval(cmdbuf, dirty_sysvals, vs_sw.view_index,
                  panvk_view_pass_index(info->view.mask));
#endif

#if PAN_ARCH < 9
   set_gfx_sysval(cmdbuf, dirty_sysvals, vs.raw_vertex_offset,
                  info->vertex.raw_offset);
   set_gfx_sysval(cmdbuf, dirty_sysvals, layer_id, info->layer_id);
#endif

   if (dyn_gfx_state_dirty(cmdbuf, CB_BLEND_CONSTANTS)) {
      for (unsigned i = 0; i < ARRAY_SIZE(cb->blend_constants); i++) {
         set_gfx_sysval(cmdbuf, dirty_sysvals, blend.constants[i],
                        cb->blend_constants[i]);
      }
   }

   /* rk3588gpu-win：深度范围测试的两个界限。D3D12 前端在绘制前经
    * vkCmdSetDepthBoundsTest 写进动态状态；这里只在它变脏时跟着重填，片元着色器
    * 的序言按这两个值判当前深度。没有深度范围测试的绘制（Vulkan 驱动那一档与
    * 不带序言的程序）不读这两个字，按下标掩码不会因此多写推常量。 */
   if (dyn_gfx_state_dirty(cmdbuf, DS_DEPTH_BOUNDS_TEST_BOUNDS)) {
      const struct vk_depth_stencil_state *ds =
         &cmdbuf->vk.dynamic_graphics_state.ds;

      set_gfx_sysval(cmdbuf, dirty_sysvals, depth_bounds.min,
                     ds->depth.bounds_test.min);
      set_gfx_sysval(cmdbuf, dirty_sysvals, depth_bounds.max,
                     ds->depth.bounds_test.max);
   }

   for (unsigned i = 0; i < MAX_RTS; i++) {
      set_gfx_sysval(cmdbuf, dirty_sysvals, fs.blend_descs[i],
                     cmdbuf->state.gfx.fs.blend_descs[i]);
   }

   /* rk3588gpu-win：换绑顶点着色器时也要走这一段。视口数组的地址在下面分配，
    * 而"新绑的着色器写视口号"只有 VS 脏位能反映；只按视口脏位判断时，同一命令缓冲
    * 里先画一次不写视口号的、再换绑写视口号的，addr 留 0，着色器按 0 地址读全局内存。
    */
   if (gfx_viewports_dirty(cmdbuf) ||
       dyn_gfx_state_dirty(cmdbuf, VP_DEPTH_CLIP_NEGATIVE_ONE_TO_ONE) ||
       dyn_gfx_state_dirty(cmdbuf, RS_DEPTH_CLIP_ENABLE) ||
       dyn_gfx_state_dirty(cmdbuf, RS_DEPTH_CLAMP_ENABLE) ||
       gfx_state_dirty(cmdbuf, VS)) {
      const struct vk_rasterization_state *rs =
         &cmdbuf->vk.dynamic_graphics_state.rs;
      const struct vk_viewport_state *vp =
         &cmdbuf->vk.dynamic_graphics_state.vp;
      const VkViewport *viewport = &vp->viewports[0];

      /* Doing the viewport transform in the vertex shader and then depth
       * clipping with the viewport depth range gets a similar result to
       * clipping in clip-space, but loses precision when the viewport depth
       * range is very small. When minDepth == maxDepth, this completely
       * flattens the clip-space depth and results in never clipping.
       *
       * To work around this, set a lower limit on depth range when clipping is
       * enabled. This results in slightly incorrect fragment depth values, and
       * doesn't help with the precision loss, but at least clipping isn't
       * completely broken. The limit is the same one the depth clamp register
       * and the viewport array get (panvk_viewport_depth_range).
       */
      const bool depth_clip_enable = vk_rasterization_state_depth_clip_enable(rs);
      float z_min, z_max;

      panvk_viewport_depth_range(depth_clip_enable, viewport->minDepth,
                                 viewport->maxDepth, &z_min, &z_max);

      /* Upload the viewport scale. Defined as (px/2, py/2, pz) at the start of
       * section 24.5 ("Controlling the Viewport") of the Vulkan spec. At the
       * end of the section, the spec defines:
       *
       * px = width
       * py = height
       * pz = maxDepth - minDepth         if negativeOneToOne is false
       * pz = (maxDepth - minDepth) / 2   if negativeOneToOne is true
       */
      set_gfx_sysval(cmdbuf, dirty_sysvals, viewport.scale.x,
                     0.5f * viewport->width);
      set_gfx_sysval(cmdbuf, dirty_sysvals, viewport.scale.y,
                     0.5f * viewport->height);
      set_gfx_sysval(cmdbuf, dirty_sysvals, viewport.scale.z,
                     vp->depth_clip_negative_one_to_one ?
                        0.5f * (z_max - z_min) : z_max - z_min);

      /* Upload the viewport offset. Defined as (ox, oy, oz) at the start of
       * section 24.5 ("Controlling the Viewport") of the Vulkan spec. At the
       * end of the section, the spec defines:
       *
       * ox = x + width/2
       * oy = y + height/2
       * oz = minDepth                    if negativeOneToOne is false
       * oz = (maxDepth + minDepth) / 2   if negativeOneToOne is true
       */
      set_gfx_sysval(cmdbuf, dirty_sysvals, viewport.offset.x,
                     (0.5f * viewport->width) + viewport->x);
      set_gfx_sysval(cmdbuf, dirty_sysvals, viewport.offset.y,
                     (0.5f * viewport->height) + viewport->y);
      set_gfx_sysval(cmdbuf, dirty_sysvals, viewport.offset.z,
                     vp->depth_clip_negative_one_to_one ?
                        0.5f * (z_min + z_max) : z_min);

#if PAN_ARCH >= 9
      /* rk3588gpu-win：多视口，v9 起才有，v6 与 v7 只有一个视口。上面的
       * scale/offset 是 0 号视口的，写了视口号的顶点着色器不用它们，按号从这边的
       * 数组取。只有用到数组的绘制才分配并写 addr：视口多于一个，或这次绘制的
       * 某个阶段有变体读数组地址（判定见 gfx_uses_viewport_array）。
       * 整段在活动视口或深度相关状态变脏的那次绘制执行，换绑着色器的绘制也执行
       * （原因见上面的 VS 脏位；绑定外壳、域、几何着色器与内部几何着色器都置
       * VS 脏位）。其余绘制的命令流不变：值没变时 set_gfx_sysval 不置脏位，没有
       * 着色器读这两个字时后面按下标掩码也不会多写推常量。
       */
      const uint32_t viewport_count = vp->viewport_count;
      const bool needs_viewport_array = gfx_uses_viewport_array(cmdbuf);

      set_gfx_sysval(cmdbuf, dirty_sysvals, viewport_array.count, viewport_count);

      if (needs_viewport_array) {
         const unsigned count = MAX2(viewport_count, 1);
         struct pan_ptr mem = panvk_cmd_alloc_dev_mem(
            cmdbuf, desc, count * PANVK_VIEWPORT_ARRAY_ENTRY_SIZE, 16);

         if (mem.gpu) {
            struct panvk_viewport_record *recs = mem.cpu;

            /* 每条记录与 0 号视口那组 sysval 同一个算式，深度范围同一个下限处理 */
            for (unsigned i = 0; i < count; i++) {
               const VkViewport *v = &vp->viewports[i];
               float z0, z1;

               panvk_viewport_depth_range(depth_clip_enable, v->minDepth,
                                          v->maxDepth, &z0, &z1);

               recs[i].scale[0] = 0.5f * v->width;
               recs[i].scale[1] = 0.5f * v->height;
               recs[i].scale[2] = vp->depth_clip_negative_one_to_one ?
                                     0.5f * (z1 - z0) : z1 - z0;
               recs[i].scale[3] = 0.0f;

               recs[i].offset[0] = (0.5f * v->width) + v->x;
               recs[i].offset[1] = (0.5f * v->height) + v->y;
               recs[i].offset[2] = vp->depth_clip_negative_one_to_one ?
                                     0.5f * (z0 + z1) : z0;
               recs[i].offset[3] = 0.0f;
            }

            set_gfx_sysval(cmdbuf, dirty_sysvals, viewport_array.addr, mem.gpu);
         } else {
            /* 有读者的绘制分配不到地址不能再画：按地址 0 读全局内存是页错误，
             * 这里让命令缓冲进错误（提交时报给应用），日志已写对象与字段。 */
            viewport_array_alloc_failed(cmdbuf, "viewports", count);
            vk_command_buffer_set_error(&cmdbuf->vk,
                                        VK_ERROR_OUT_OF_DEVICE_MEMORY);
         }
      }
#endif
   }

#if PAN_ARCH >= 10
   /* 片元着色器按视口号丢弃用的逐视口裁剪框。硬件写的是各视口"视口 ∩ 裁剪框"里有
    * 像素的那些框的并集，片元着色器要按自己那个视口的框再判一次，所以这里把每一条
    * 框单独写进另一块命令缓冲内存，地址与活动视口个数走两个 sysval。
    *
    * 这一段自己判脏，不放在上面视口变换的那一段里：框还取决于裁剪框，应用只改
    * 裁剪框、不改视口时也要重写，否则片元着色器按上一次绘制的框丢弃。换绑顶点或
    * 片元着色器时也重判：要不要视口数组、片元着色器读不读这个 sysval 都随着色器变。
    *
    * 写不写由 panvk_fs_viewport_scissor_needed 与"绑的片元着色器读这个 sysval"
    * （应用打开 multiViewport 时它才被编进）一起定。个数写 0 时片元着色器整段跳过：
    * 视口只有一个、没有阶段写视口号、框里有像素时，硬件框就是那一个视口的框，不
    * 需要再判一次。没编进这段代码的片元着色器不读这两个字，按下标掩码后不会因此
    * 多写推常量，也不分配这块内存。
    */
   if (gfx_viewport_scissors_dirty(cmdbuf) || gfx_state_dirty(cmdbuf, VS) ||
       gfx_state_dirty(cmdbuf, FS)) {
      const struct vk_viewport_state *vp =
         &cmdbuf->vk.dynamic_graphics_state.vp;
      const unsigned count = MAX2(vp->viewport_count, 1);
      struct panvk_viewport_scissor_state boxes;
      uint32_t fs_scissor_count = 0;

      panvk_viewport_scissor_state_init(&boxes, vp->viewports, vp->scissors,
                                        count);

      if (fs != NULL &&
          shader_uses_sysval(fs, graphics, fs_viewport_scissor.addr) &&
          panvk_fs_viewport_scissor_needed(&boxes, count,
                                           gfx_uses_viewport_array(cmdbuf))) {
         struct pan_ptr mem = panvk_cmd_alloc_dev_mem(
            cmdbuf, desc, count * PANVK_FS_VIEWPORT_SCISSOR_ENTRY_SIZE, 16);

         if (mem.gpu) {
            memcpy(mem.cpu, boxes.boxes,
                   count * PANVK_FS_VIEWPORT_SCISSOR_ENTRY_SIZE);
            set_gfx_sysval(cmdbuf, dirty_sysvals, fs_viewport_scissor.addr,
                           mem.gpu);
            fs_scissor_count = count;
         } else {
            /* 分配不到时个数留 0：片元着色器整段跳过，只按硬件并集画，图元会落到别的
             * 视口的框里（见"限制"一节）。这里只在第一次写日志，不改设计。
             */
            viewport_array_alloc_failed(cmdbuf, "scissors", count);
         }
      }

      set_gfx_sysval(cmdbuf, dirty_sysvals, fs_viewport_scissor.count,
                     fs_scissor_count);
   }

   /* 片元着色器按视口号判深度用的逐视口深度范围。硬件那组夹取寄存器写的是所有活动
    * 视口深度范围的并集，并集不比任何一个视口自己的范围更紧：开深度夹取时它不会把
    * 深度夹进本视口的范围，开深度裁剪时它不会把范围外的图元裁掉。所以各视口范围不同
    * 时，片元着色器要按所属视口的范围再判一次（规范 "Primitive Clipping" 与 "Depth
    * Clamping and Range Adjustment" 两节用的是片元所属视口的 minDepth/maxDepth）。
    * 这里把每个视口的 [lo, hi] 单独写进另一块命令缓冲内存，地址、活动视口个数与
    * 模式字（夹取还是丢弃）走三个 sysval。
    *
    * 写不写由 panvk_fs_viewport_depth_mode 与"绑的片元着色器读这个 sysval"（应用打开
    * multiViewport 时它才被编进）一起定。个数写 0 时片元着色器整段跳过：视口只有一个、
    * 或各视口范围相同时硬件寄存器就是答案，不需要第二道。
    */
   if (gfx_viewports_dirty(cmdbuf) ||
       dyn_gfx_state_dirty(cmdbuf, RS_DEPTH_CLAMP_ENABLE) ||
       dyn_gfx_state_dirty(cmdbuf, RS_DEPTH_CLIP_ENABLE) ||
       gfx_state_dirty(cmdbuf, FS)) {
      const struct vk_viewport_state *vp =
         &cmdbuf->vk.dynamic_graphics_state.vp;
      const bool depth_clip_enable = vk_rasterization_state_depth_clip_enable(
         &cmdbuf->vk.dynamic_graphics_state.rs);
      const unsigned count = MAX2(vp->viewport_count, 1);
      struct panvk_viewport_depth_state ranges;
      uint32_t fs_depth_count = 0;
      uint32_t fs_depth_clip_mode = 0;

      panvk_viewport_depth_state_init(&ranges, depth_clip_enable, vp->viewports,
                                      count);

      const enum panvk_fs_viewport_depth_mode depth_mode =
         panvk_fs_viewport_depth_mode(&ranges, count, depth_clip_enable);

      if (fs != NULL &&
          shader_uses_sysval(fs, graphics, fs_viewport_depth_clamp.addr) &&
          depth_mode != PANVK_FS_VIEWPORT_DEPTH_MODE_NONE) {
         struct pan_ptr mem = panvk_cmd_alloc_dev_mem(
            cmdbuf, desc, count * PANVK_FS_VIEWPORT_DEPTH_ENTRY_SIZE, 8);

         if (mem.gpu) {
            float *recs = mem.cpu;

            for (unsigned i = 0; i < count; i++) {
               recs[2 * i + 0] = ranges.lo[i];
               recs[2 * i + 1] = ranges.hi[i];
            }

            set_gfx_sysval(cmdbuf, dirty_sysvals, fs_viewport_depth_clamp.addr,
                           mem.gpu);
            fs_depth_count = count;
            fs_depth_clip_mode =
               depth_mode == PANVK_FS_VIEWPORT_DEPTH_MODE_DISCARD ? 1 : 0;
         } else {
            /* 分配不到时个数留 0：片元着色器整段跳过，深度只按硬件并集判，图元落在
             * 别的视口深度范围里（见"限制"一节）。只在第一次写日志，不改设计。 */
            viewport_array_alloc_failed(cmdbuf, "depth ranges", count);
         }
      }

      set_gfx_sysval(cmdbuf, dirty_sysvals, fs_viewport_depth_clamp.count,
                     fs_depth_count);
      set_gfx_sysval(cmdbuf, dirty_sysvals, fs_viewport_depth_clamp.clip_mode,
                     fs_depth_clip_mode);
   }
#endif

   if (dyn_gfx_state_dirty(cmdbuf, INPUT_ATTACHMENT_MAP))
      prepare_iam_sysvals(cmdbuf, dirty_sysvals);

   const struct panvk_shader_variant *vs =
      panvk_shader_hw_variant(cmdbuf->state.gfx.vs.shader);

#if PAN_ARCH < 9
   struct panvk_descriptor_state *desc_state = &cmdbuf->state.gfx.desc_state;
   struct panvk_shader_desc_state *vs_desc_state = &cmdbuf->state.gfx.vs.desc;
   struct panvk_shader_desc_state *fs_desc_state = &cmdbuf->state.gfx.fs.desc;

   if (gfx_state_dirty(cmdbuf, DESC_STATE) || gfx_state_dirty(cmdbuf, VS)) {
      set_gfx_sysval(cmdbuf, dirty_sysvals,
                     desc.sets[PANVK_DESC_TABLE_VS_DYN_SSBOS],
                     vs_desc_state->dyn_ssbos);
   }

   if (gfx_state_dirty(cmdbuf, DESC_STATE) || gfx_state_dirty(cmdbuf, FS)) {
      set_gfx_sysval(cmdbuf, dirty_sysvals,
                     desc.sets[PANVK_DESC_TABLE_FS_DYN_SSBOS],
                     fs_desc_state->dyn_ssbos);
   }

   for (uint32_t i = 0; i < MAX_SETS; i++) {
      uint32_t used_set_mask =
         vs->desc_info.used_set_mask | (fs ? fs->desc_info.used_set_mask : 0);

      if (used_set_mask & BITFIELD_BIT(i)) {
         set_gfx_sysval(cmdbuf, dirty_sysvals, desc.sets[i],
                        desc_state->sets[i]->descs.dev);
      }
   }
#endif

   /* We mask the dirty sysvals by the shader usage, and only flag
    * the push uniforms dirty if those intersect.
    *
    * rk3588gpu-win：硬件顶点阶段读的位图按 panvk_draw_vertex_used_sysvals 取。绑了网格
    * 着色器时是网格的光栅段，网格管线没有顶点着色器，vs 是空指针。元操作内部的
    * 图形管线没有网格阶段，绑定处不改应用的指针，这里遇到 vk_meta 按没有网格
    * 着色器处理（同 csf/panvk_vX_cmd_draw.c 的 get_ms）。 */
   const struct panvk_shader *ms =
      cmdbuf->state.gfx.vk_meta ? NULL : cmdbuf->state.gfx.ms.shader;
   const BITSET_WORD *hw_vertex_used = panvk_draw_vertex_used_sysvals(
      ms ? panvk_shader_ms_variant(ms, PANVK_MS_VARIANT_RAST)->fau.used_sysvals
         : NULL,
      vs ? vs->fau.used_sysvals : NULL);

   if (panvk_draw_vertex_push_dirty(hw_vertex_used, dirty_sysvals,
                                    BITSET_WORDS(MAX_SYSVAL_FAUS)))
      gfx_state_set_dirty(cmdbuf, VS_PUSH_UNIFORMS);

   BITSET_DECLARE(dirty_shader_sysvals, MAX_SYSVAL_FAUS);

   if (fs) {
      BITSET_AND(dirty_shader_sysvals, dirty_sysvals, fs->fau.used_sysvals);

      /* If blend constants are not read by the blend shader, we can consider
       * they are not read at all, so clear the dirty bits to avoid re-emitting
       * FAUs when we can. */
      if (!cmdbuf->state.gfx.cb.info.shader_loads_blend_const)
         BITSET_CLEAR_COUNT(dirty_shader_sysvals, 0, 4);

      if (!BITSET_IS_EMPTY(dirty_shader_sysvals))
         gfx_state_set_dirty(cmdbuf, FS_PUSH_UNIFORMS);
   }
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdBindVertexBuffers2)(VkCommandBuffer commandBuffer,
                                      uint32_t firstBinding,
                                      uint32_t bindingCount,
                                      const VkBuffer *pBuffers,
                                      const VkDeviceSize *pOffsets,
                                      const VkDeviceSize *pSizes,
                                      const VkDeviceSize *pStrides)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);

   assert(firstBinding + bindingCount <= MAX_VBS);

   if (pStrides) {
      vk_cmd_set_vertex_binding_strides(&cmdbuf->vk, firstBinding,
                                        bindingCount, pStrides);
   }

   for (uint32_t i = 0; i < bindingCount; i++) {
      VK_FROM_HANDLE(panvk_buffer, buffer, pBuffers[i]);

      if (buffer) {
         cmdbuf->state.gfx.vb.bufs[firstBinding + i].address =
            panvk_buffer_gpu_ptr(buffer, pOffsets[i]);
         cmdbuf->state.gfx.vb.bufs[firstBinding + i].size = panvk_buffer_range(
            buffer, pOffsets[i], pSizes ? pSizes[i] : VK_WHOLE_SIZE);
      } else {
         cmdbuf->state.gfx.vb.bufs[firstBinding + i].address = 0;
         cmdbuf->state.gfx.vb.bufs[firstBinding + i].size = 0;
      }
   }

   cmdbuf->state.gfx.vb.count =
      MAX2(cmdbuf->state.gfx.vb.count, firstBinding + bindingCount);
   gfx_state_set_dirty(cmdbuf, VB);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdBindIndexBuffer2)(VkCommandBuffer commandBuffer,
                                    VkBuffer buffer, VkDeviceSize offset,
                                    VkDeviceSize size, VkIndexType indexType)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   VK_FROM_HANDLE(panvk_buffer, buf, buffer);

   if (buf) {
      cmdbuf->state.gfx.ib.size = panvk_buffer_range(buf, offset, size);
      assert(cmdbuf->state.gfx.ib.size <= UINT32_MAX);
      cmdbuf->state.gfx.ib.dev_addr = panvk_buffer_gpu_ptr(buf, offset);
   } else {
      cmdbuf->state.gfx.ib.size = 0;
      /* In case of NullDescriptors, we need to set a non-NULL address and rely
       * on out-of-bounds behavior against the zero size of the buffer. Note
       * that this only works for v10+, as v9 does not have a way to specify the
       * index buffer size. */
      cmdbuf->state.gfx.ib.dev_addr = PAN_ARCH >= 10 ? 0x1000 : 0;
   }
   cmdbuf->state.gfx.ib.index_size = vk_index_type_to_bytes(indexType);

   gfx_state_set_dirty(cmdbuf, IB);
}
