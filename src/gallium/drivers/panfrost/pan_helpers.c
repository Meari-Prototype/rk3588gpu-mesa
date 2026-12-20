/*
 * Copyright (C) 2020 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#include "util/log.h"
#include "util/u_vbuf.h"
#include "pan_context.h"
#include "pan_index_range.h"

/* 哪些状态变化会使某个 sysval 过期。表里没有的 sysval 类型返回 false。
 *
 * 本函数与 panfrost_analyze_sysvals 分开，是为了让 d3d10umd 的 PC 单测拿着色器降低出的
 * 每个 sysval 与同一张表核对。降低与上传支持的类型都必须列在这里：缺一项时，
 * 在 Texture2DMS 上使用 SM 4.1 sampleinfo / samplepos 的第一次绘制会命中下面的
 * 未知类型分支。
 */
bool
panfrost_sysval_dirty_flags(unsigned sysval, unsigned *dirty_3d,
                            unsigned *dirty_shader)
{
   switch (PAN_SYSVAL_TYPE(sysval)) {
   case PAN_SYSVAL_VIEWPORT_SCALE:
   case PAN_SYSVAL_VIEWPORT_OFFSET:
   case PAN_SYSVAL_VIEWPORT_ARRAY_ADDR:
   case PAN_SYSVAL_VIEWPORT_ARRAY_COUNT:
      *dirty_3d |= PAN_DIRTY_VIEWPORT;
      break;

   case PAN_SYSVAL_FS_VIEWPORT_SCISSOR_ADDR:
   case PAN_SYSVAL_FS_VIEWPORT_SCISSOR_COUNT:
      *dirty_3d |= PAN_DIRTY_VIEWPORT | PAN_DIRTY_SCISSOR;
      break;

   case PAN_SYSVAL_TEXTURE_SIZE:
   case PAN_SYSVAL_TEXTURE_SAMPLES: /* 绑定视图的采样数 */
   case PAN_SYSVAL_TEXTURE_SIZE_TABLE:
   case PAN_SYSVAL_TEXTURE_SAMPLES_TABLE:
      *dirty_shader |= PAN_DIRTY_STAGE_TEXTURE;
      break;

   case PAN_SYSVAL_SSBO:
      *dirty_shader |= PAN_DIRTY_STAGE_SSBO;
      break;

   case PAN_SYSVAL_XFB:
      *dirty_3d |= PAN_DIRTY_SO;
      break;

   case PAN_SYSVAL_SAMPLER:
      *dirty_shader |= PAN_DIRTY_STAGE_SAMPLER;
      break;

   case PAN_SYSVAL_IMAGE_SIZE:
      *dirty_shader |= PAN_DIRTY_STAGE_IMAGE;
      break;

   case PAN_SYSVAL_NUM_WORK_GROUPS:
   case PAN_SYSVAL_LOCAL_GROUP_SIZE:
   case PAN_SYSVAL_WORK_DIM:
   case PAN_SYSVAL_VERTEX_INSTANCE_OFFSETS:
   case PAN_SYSVAL_NUM_VERTICES:
   case PAN_SYSVAL_PRINTF_BUFFER:
   case PAN_SYSVAL_POLY_VERTEX_PARAMS:   /* 每次绘制 */
   case PAN_SYSVAL_POLY_GEOMETRY_PARAMS:
   case PAN_SYSVAL_POLY_TESS_PARAMS:     /* per draw */
   case PAN_SYSVAL_POLY_STAT_QUERY:      /* 每次绘制 */
      *dirty_3d |= PAN_DIRTY_PARAMS;
      break;

   case PAN_SYSVAL_DRAWID:
      *dirty_3d |= PAN_DIRTY_DRAWID;
      break;

   case PAN_SYSVAL_BLEND_CONSTANTS:
      *dirty_3d |= PAN_DIRTY_BLEND;
      break;

   case PAN_SYSVAL_SAMPLE_POSITIONS:
   case PAN_SYSVAL_MULTISAMPLED:
   case PAN_SYSVAL_RT_CONVERSION:
   case PAN_SYSVAL_LAYER_COUNT:
      /* Nothing beyond the batch itself */
      break;

   default:
      return false;
   }

   return true;
}

void
panfrost_analyze_sysvals(struct panfrost_compiled_shader *ss)
{
   unsigned dirty = 0;
   unsigned dirty_shader = PAN_DIRTY_STAGE_SHADER | PAN_DIRTY_STAGE_CONST;

   for (unsigned i = 0; i < ss->sysvals.sysval_count; ++i) {
      if (!panfrost_sysval_dirty_flags(ss->sysvals.sysvals[i], &dirty,
                                       &dirty_shader)) {
         /* 这里不用 UNREACHABLE：d3d10umd 构建保留断言，着色器在绘制时编译，
          * 此时无法返回错误，表里缺一个类型也不能终止进程（dwm 运行在本驱动上）。
          * panfrost_nir_lower_sysvals 产生的类型都在表里；万一遗漏，任何状态
          * 变化都重新上传 sysval，由上传写零（panfrost_upload_sysvals）。 */
         mesa_loge("panfrost: sysval type %u unknown to the dirty table",
                   PAN_SYSVAL_TYPE(ss->sysvals.sysvals[i]));
         dirty = ~0u;
         dirty_shader = ~0u;
      }
   }

   ss->dirty_3d = dirty;
   ss->dirty_shader = dirty_shader;
}

/*
 * Gets a GPU address for the associated index buffer. Only gauranteed to be
 * good for the duration of the draw (transient), could last longer. Bounds are
 * not calculated.
 */
uint64_t
panfrost_get_index_buffer(struct panfrost_batch *batch,
                          const struct pipe_draw_info *info,
                          const struct pipe_draw_start_count_bias *draw)
{
   struct panfrost_resource *rsrc = pan_resource(info->index.resource);
   off_t offset = draw->start * info->index_size;

   if (!info->has_user_indices) {
      /* Only resources can be directly mapped */
      panfrost_batch_read_rsrc(batch, rsrc, MESA_SHADER_VERTEX);
      return rsrc->plane.base + offset;
   } else {
      /* Otherwise, we need to upload to transient memory */
      const uint8_t *ibuf8 = (const uint8_t *)info->index.user;
      struct pan_ptr T = pan_pool_alloc_aligned(
         &batch->pool.base, draw->count * info->index_size, info->index_size);

      memcpy(T.cpu, ibuf8 + offset, draw->count * info->index_size);
      return T.gpu;
   }
}

/* Gets a GPU address for the associated index buffer. Only gauranteed to be
 * good for the duration of the draw (transient), could last longer. Also get
 * the bounds on the index buffer for the range accessed by the draw. We do
 * these operations together because there are natural optimizations which
 * require them to be together. */

uint64_t
panfrost_get_index_buffer_bounded(struct panfrost_batch *batch,
                                  const struct pipe_draw_info *info,
                                  const struct pipe_draw_start_count_bias *draw,
                                  unsigned *min_index, unsigned *max_index)
{
   struct panfrost_resource *rsrc = pan_resource(info->index.resource);
   struct panfrost_context *ctx = batch->ctx;
   bool needs_indices = true;

   /* Note: if index_bounds_valid is set but the bounds are wrong, page faults
    * (at least on Mali-G52) can be triggered an underflow reading varyings.
    * Providing invalid index bounds in GLES is implementation-defined
    * behaviour. This should be fine for now but this needs to be revisited when
    * wiring up robustness later.
    */
   if (info->index_bounds_valid) {
      *min_index = info->min_index;
      *max_index = info->max_index;
      needs_indices = false;
   } else if (!info->has_user_indices) {
      /* Check the cache */
      needs_indices =
         !pan_minmax_cache_get(rsrc->index_cache, info->index_size, draw->start,
                               draw->count, min_index, max_index);
   }

   if (needs_indices) {
      /* 在 CPU 上读索引：应用的缓冲只读到缓冲末尾（越过末尾的索引按 0，
       * pan_index_range.h），不映射缓冲之外的范围 */
      struct pipe_draw_start_count_bias in_buffer = *draw;

      if (!info->has_user_indices) {
         in_buffer.count =
            pan_index_draw_bytes(info->index.resource->width0, draw->start,
                                 draw->count, info->index_size) /
            info->index_size;
      }

      if (in_buffer.count == 0) {
         *min_index = 0;
         *max_index = 0;
      } else {
         u_vbuf_get_minmax_index(&ctx->base, info, &in_buffer, min_index,
                                 max_index);
         /* 越过末尾的索引读成 0，最小值含 0 */
         if (in_buffer.count < draw->count)
            *min_index = 0;
      }

      if (!info->has_user_indices)
         pan_minmax_cache_add(rsrc->index_cache, info->index_size, draw->start,
                              draw->count, *min_index, *max_index);
   }

   return panfrost_get_index_buffer(batch, info, draw);
}

/**
 * Given an (index, divisor) tuple, assign a vertex buffer. Midgard and
 * Bifrost put divisor information on the attribute buffer descriptor, so this
 * is the most we can compact in general. Crucially, this runs at vertex
 * elements CSO create time, not at draw time.
 */
unsigned
pan_assign_vertex_buffer(struct pan_vertex_buffer *buffers, unsigned *nr_bufs,
                         unsigned vbi, unsigned divisor)
{
   /* Look up the buffer */
   for (unsigned i = 0; i < (*nr_bufs); ++i) {
      if (buffers[i].vbi == vbi && buffers[i].divisor == divisor)
         return i;
   }

   /* Else, create a new buffer */
   unsigned idx = (*nr_bufs)++;

   buffers[idx] = (struct pan_vertex_buffer){
      .vbi = vbi,
      .divisor = divisor,
   };

   return idx;
}

/*
 * Helper to add a PIPE_CLEAR_* to batch->draws and batch->resolve together,
 * meaning that we draw to a given target. Adding to only one mask does not
 * generally make sense, except for clears which add to batch->clear and
 * batch->resolve together.
 */
static void
panfrost_draw_target(struct panfrost_batch *batch, unsigned target)
{
   batch->draws |= target;
   batch->resolve |= target;
}

/*
 * Draw time helper to set batch->{read, draws, resolve} based on current blend
 * and depth-stencil state. To be called when blend or depth/stencil dirty state
 * respectively changes.
 */
void
panfrost_set_batch_masks_blend(struct panfrost_batch *batch)
{
   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_blend_state *blend = ctx->blend;

   for (unsigned i = 0; i < batch->key.nr_cbufs; ++i) {
      if (blend->info[i].enabled && batch->key.cbufs[i].texture)
         panfrost_draw_target(batch, PIPE_CLEAR_COLOR0 << i);
   }
}

void
panfrost_set_batch_masks_zs(struct panfrost_batch *batch)
{
   struct panfrost_context *ctx = batch->ctx;
   struct pipe_depth_stencil_alpha_state *zsa = (void *)ctx->depth_stencil;

   /* Assume depth is read (TODO: perf) */
   if (zsa->depth_enabled)
      batch->read |= PIPE_CLEAR_DEPTH;

   if (zsa->depth_writemask)
      panfrost_draw_target(batch, PIPE_CLEAR_DEPTH);

   if (zsa->stencil[0].enabled) {
      panfrost_draw_target(batch, PIPE_CLEAR_STENCIL);

      /* Assume stencil is read (TODO: perf) */
      batch->read |= PIPE_CLEAR_STENCIL;
   }
}

void
panfrost_track_image_access(struct panfrost_batch *batch,
                            mesa_shader_stage stage,
                            struct pipe_image_view *image)
{
   struct panfrost_resource *rsrc = pan_resource(image->resource);

   if (image->shader_access & PIPE_IMAGE_ACCESS_WRITE) {
      panfrost_batch_write_rsrc(batch, rsrc, stage);

      bool is_buffer = rsrc->base.target == PIPE_BUFFER;
      unsigned level = is_buffer ? 0 : image->u.tex.level;
      BITSET_SET(rsrc->valid.data, level);

      if (is_buffer) {
         util_range_add(&rsrc->base, &rsrc->valid_buffer_range, 0,
                        rsrc->base.width0);
      }
   } else {
      panfrost_batch_read_rsrc(batch, rsrc, stage);
   }
}
