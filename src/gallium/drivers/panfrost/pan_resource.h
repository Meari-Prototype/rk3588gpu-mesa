/*
 * © Copyright2018-2019 Alyssa Rosenzweig
 * SPDX-License-Identifier: MIT
 */

#ifndef PAN_RESOURCE_H
#define PAN_RESOURCE_H

#include "drm-uapi/drm.h"
#include "util/u_range.h"
#include "pan_minmax_cache.h"
#include "pan_screen.h"

#define LAYOUT_CONVERT_THRESHOLD 8
#define PAN_MAX_BATCHES          32

#define PAN_BIND_SHARED_MASK                                                   \
   (PIPE_BIND_DISPLAY_TARGET | PIPE_BIND_SCANOUT | PIPE_BIND_SHARED)

struct pan_afbcp {
   /* Layout BO */
   struct panfrost_bo *layout_bo;

   /* Packed BO */
   struct panfrost_bo *packed_bo;

   /* Size of the packed BO */
   unsigned size;

   /* Compression ratio */
   float ratio;

   /* Payload layout offsets of each mip levels */
   unsigned layout_offsets[PIPE_MAX_TEXTURE_LEVELS];

   /* Packed plane description */
   struct pan_image_plane plane;

   /* Number of consecutive reads without a write on the resource */
   uint32_t nr_consecutive_reads;

   /* Prevent recursion by skipping resource access updates */
   bool skip_access_updates;
};

struct panfrost_resource {
   struct pipe_resource base;
   struct {
      struct pipe_scissor_state extent;
      struct {
         bool enable;
         unsigned stride;
         unsigned size;
         BITSET_WORD *data;
      } tile_map;
   } damage;

   struct renderonly_scanout *scanout;

   struct panfrost_resource *separate_stencil;

   /* image created when detiling a resource whose
      constant modifier we cannot change */
   struct panfrost_resource *shadow_image;

   struct util_range valid_buffer_range;

   /* Description of the resource layout */
   struct pan_image image;
   struct pan_image_plane plane;

   /* In case of emulated modifiers, the image.props.modifier won't match this
    * modifier. */
   uint64_t modifier;

   struct panfrost_bo *bo;

   /* 平铺资源（Tier 1）的身份分配：只有 GPU 地址，没有 CPU 映射。
    * gpu_va_only 为真时 bo 恒 NULL，批次的 BO 表里没有它；描述符的地址取
    * plane.base，批次跟踪按"每个批次都可能用到"处理（pan_gpu_va_only.h）。
    * gpu_va 是 panfrost_bo_create_gpu_va 预留到的段起点。 */
   struct panfrost_bo *gpu_va_bo;
   uint64_t gpu_va;
   bool gpu_va_only;

   struct {
      /* Is the checksum for this image valid? Implicitly refers to
       * the first slice; we only checksum non-mipmapped 2D images */
      bool crc;

      /* Has anything been written to this slice? */
      BITSET_DECLARE(data, PAN_MAX_MIP_LEVELS);
   } valid;

   /* Whether the modifier can be changed */
   bool modifier_constant;

   /* Used to decide when to convert to another modifier */
   uint16_t modifier_updates;

   /* Do all pixels have the same stencil value? */
   bool constant_stencil;

   /* The stencil value if constant_stencil is set */
   uint8_t stencil_value;

   /* Cached min/max values for index buffers */
   struct pan_minmax_cache *index_cache;

   /* Whether the resource owns the backing BO's label */
   bool owns_label;

   /* AFBC-P state */
   struct pan_afbcp *afbcp;

   /* 资源的采样下限（D3D11 SetResourceMinLOD 传入
    * 的原值，资源 mip 空间的绝对值）。gallium 没有对应物，d3d10umd 前端
    * 经 panfrost_resource_set_min_lod 写进来；建纹理描述符时换到视图
    * mip 空间写进描述符的 Minimum LOD（pan_cmdstream.c 的
    * panfrost_create_sampler_view_bo / pan_texture.c 的
    * pan_sampled_texture_emit）。0 = 不额外夹下限。 */
   float min_lod;
};

static inline struct panfrost_resource *
pan_resource(struct pipe_resource *p)
{
   return (struct panfrost_resource *)p;
}

#include "pan_wddm_frontend.h"   /* d3d10umd 前端直接调用的入口 */

static inline unsigned
pan_resource_plane_index(const struct panfrost_resource *rsc)
{
   for (unsigned i = 0; i < ARRAY_SIZE(rsc->image.planes); i++) {
      if (rsc->image.planes[i] == &rsc->plane)
         return i;
   }

   assert(!"Invalid image props");
   return 0;
}

struct panfrost_transfer {
   struct pipe_transfer base;
   void *map;
   struct {
      struct pipe_resource *rsrc;
      struct pipe_box box;
   } staging;
};

static inline struct panfrost_transfer *
pan_transfer(struct pipe_transfer *p)
{
   return (struct panfrost_transfer *)p;
}

void panfrost_resource_screen_init(struct pipe_screen *screen);

void panfrost_resource_screen_destroy(struct pipe_screen *screen);

void panfrost_resource_context_init(struct pipe_context *pctx);

/* 删去上下文里按需建出的拷贝着色器（panfrost_context 的 copy_buffer_cso 与
 * copy_blocks_cso）。着色器的二进制在上下文的着色器池里，必须在
 * panfrost_pool_cleanup(&ctx->shaders) 之前调用。 */
void panfrost_resource_context_destroy(struct panfrost_context *ctx);

/* Blitting */

enum panfrost_blitter_op /* bitmask */
{
   PAN_SAVE_TEXTURES = 1,
   PAN_SAVE_FRAMEBUFFER = 2,
   PAN_SAVE_FRAGMENT_STATE = 4,
   PAN_SAVE_FRAGMENT_CONSTANT = 8,
   PAN_DISABLE_RENDER_COND = 16,
};

enum {
   PAN_RENDER_BLIT =
      PAN_SAVE_TEXTURES | PAN_SAVE_FRAMEBUFFER | PAN_SAVE_FRAGMENT_STATE,
   PAN_RENDER_BLIT_COND = PAN_SAVE_TEXTURES | PAN_SAVE_FRAMEBUFFER |
                          PAN_SAVE_FRAGMENT_STATE | PAN_DISABLE_RENDER_COND,
   PAN_RENDER_BASE = PAN_SAVE_FRAMEBUFFER | PAN_SAVE_FRAGMENT_STATE,
   PAN_RENDER_COND =
      PAN_SAVE_FRAMEBUFFER | PAN_SAVE_FRAGMENT_STATE | PAN_DISABLE_RENDER_COND,
   PAN_RENDER_CLEAR = PAN_SAVE_FRAGMENT_STATE | PAN_SAVE_FRAGMENT_CONSTANT,
};

/* Callers should ensure that all AFBC/AFRC resources that will be used in the
 * blit operation are legalized before calling blitter operations, otherwise
 * we may trigger a recursive blit */
void panfrost_blitter_save(struct panfrost_context *ctx,
                           const enum panfrost_blitter_op blitter_op);

/* rk3588gpu-win：同上，把绑定存进调用方给的 blitter 的保存槽（d3d10umd 视频绘制用
 * ctx->video_saver，见 pan_wddm_video.c）。 */
struct blitter_context;
void panfrost_blitter_save_to(struct panfrost_context *ctx,
                              struct blitter_context *blitter,
                              const enum panfrost_blitter_op blitter_op);

void panfrost_blit(struct pipe_context *pipe,
                   const struct pipe_blit_info *info);

void panfrost_resource_set_damage_region(struct pipe_screen *screen,
                                         struct pipe_resource *res,
                                         unsigned int nrects,
                                         const struct pipe_box *rects);

void panfrost_set_image_view_planes(struct pan_image_view *iview,
                                    struct pipe_resource *texture);

static inline enum mali_texture_dimension
panfrost_translate_texture_dimension(enum pipe_texture_target t)
{
   switch (t) {
   case PIPE_BUFFER:
   case PIPE_TEXTURE_1D:
   case PIPE_TEXTURE_1D_ARRAY:
      return MALI_TEXTURE_DIMENSION_1D;

   case PIPE_TEXTURE_2D:
   case PIPE_TEXTURE_2D_ARRAY:
   case PIPE_TEXTURE_RECT:
      return MALI_TEXTURE_DIMENSION_2D;

   case PIPE_TEXTURE_3D:
      return MALI_TEXTURE_DIMENSION_3D;

   case PIPE_TEXTURE_CUBE:
   case PIPE_TEXTURE_CUBE_ARRAY:
      return MALI_TEXTURE_DIMENSION_CUBE;

   default:
      UNREACHABLE("Unknown target");
   }
}

void
panfrost_resource_change_format(struct panfrost_resource *rsrc,
                                enum pipe_format new_format,
                                struct panfrost_resource *save);

void
panfrost_resource_restore_format(struct panfrost_resource *rsrc,
                                 const struct panfrost_resource *saved);

bool panfrost_should_pack_afbc(struct panfrost_device *dev,
                               const struct panfrost_resource *rsrc);

void pan_resource_afbcp_update(struct panfrost_context *ctx,
                               struct panfrost_resource *rsrc,
                               bool write);

/* Update the resource on each read or write access. */
static inline void
pan_resource_update_access(struct panfrost_context *ctx,
                           struct panfrost_resource *rsrc,
                           bool write)
{
   /* Currently only used to pack AFBC resources. */
   if (rsrc->afbcp)
      pan_resource_afbcp_update(ctx, rsrc, write);
}

void pan_resource_modifier_convert(struct panfrost_context *ctx,
                                   struct panfrost_resource *rsrc,
                                   uint64_t modifier, bool copy_resource,
                                   const char *reason);

void pan_legalize_format(struct panfrost_context *ctx,
                         struct panfrost_resource *rsrc,
                         enum pipe_format format, bool write,
                         bool discard);
void pan_dump_resource(struct panfrost_context *ctx,
                       struct panfrost_resource *rsc);

void panfrost_blit_no_afbc_legalization(struct pipe_context *pipe,
                                        const struct pipe_blit_info *info);

/* ------------------------------------------------------------------------
 * 资源级的让出与收回。
 *
 * 一个资源背后可能有几块 BO：主 BO、detile 用的 shadow_image、单独的模板资源
 * （separate_stencil）与它自己的 shadow_image、AFBC-P 的 layout_bo 与
 * packed_bo。让出与收回逐 BO 做；这里管公共顺序与判定，BO 级入口由调用方用
 * 一张操作表传进来，单测据此传入假实现（pan_resource_offer_test.c）。
 *
 * 顺序：先提交引用该资源的批次，再解除 CPU 映射，最后按运行时给的优先级让出。
 * 优先级只取 1～4；越界时整单拒绝，不提交、不解除映射、不调 BO 级入口。VidMm
 * 对越界值返回 0xC000000D，提前挡下可以不惊动内核。
 *
 * 收回：任一 BO 的结果不是 OK（DISCARDED、NOT_COMMITTED、收回失败）就把该
 * 资源报"内容已丢弃"，并清掉有效标记。收回失败按丢弃处理最安全：内容可能与
 * VidMm 的换入竞争。
 * ------------------------------------------------------------------------ */

#define PAN_RESOURCE_OFFER_MIN_PRIORITY 1u
#define PAN_RESOURCE_OFFER_MAX_PRIORITY 4u

/* 收回结果。取值与 D3DDDI_RECLAIM_RESULT 相同（BO 级入口原样回）：
 * 0 = 内容完好，1 = 已丢弃，2 = 未提交，3 = 收回失败（BO 级入口单列的一项）。 */
enum pan_resource_reclaim_result {
   PAN_RESOURCE_RECLAIM_OK = 0,
   PAN_RESOURCE_RECLAIM_DISCARDED = 1,
   PAN_RESOURCE_RECLAIM_NOT_COMMITTED = 2,
   PAN_RESOURCE_RECLAIM_FAILED = 3,
};

/* 资源的 BO 槽位。顺序也是让出与收回的顺序：主 BO 在前。 */
enum pan_resource_bo_slot {
   PAN_RESOURCE_BO_MAIN,
   PAN_RESOURCE_BO_SHADOW,
   PAN_RESOURCE_BO_STENCIL,
   PAN_RESOURCE_BO_STENCIL_SHADOW,
   PAN_RESOURCE_BO_AFBCP_LAYOUT,
   PAN_RESOURCE_BO_AFBCP_PACKED,
   PAN_RESOURCE_BO_SLOTS,
};

struct pan_resource_bo_set {
   /* NULL = 这个槽没有 BO（没有单独的模板、没有 AFBC-P 等） */
   struct panfrost_bo *bo[PAN_RESOURCE_BO_SLOTS];
};

/* BO 级入口。单测按这张表传入假实现，真实现见 pan_resource_wddm_offer.c。 */
struct pan_resource_offer_ops {
   /* 提交引用该资源的批次 */
   void (*flush)(void *opaque);
   /* 让出前解除这一层缓存的 CPU 映射 */
   void (*unmap)(void *opaque, struct panfrost_bo *bo);
   /* 按优先级让出一块 BO；返回 false = 这块没让出 */
   bool (*offer)(void *opaque, struct panfrost_bo *bo, unsigned priority);
   /* 收回一块 BO，回上面 enum pan_resource_reclaim_result 的值 */
   int (*reclaim)(void *opaque, struct panfrost_bo *bo);
};

static inline const char *
pan_resource_bo_slot_name(unsigned slot)
{
   static const char *names[PAN_RESOURCE_BO_SLOTS] = {
      "main", "shadow", "stencil", "stencil-shadow", "afbcp-layout",
      "afbcp-packed",
   };

   return slot < PAN_RESOURCE_BO_SLOTS ? names[slot] : "?";
}

/* 同一个 BO 只让出一次：几个槽可能指向同一块 BO（共享 BO 被两个资源导入、
 * shadow_image 借用主 BO 等）。槽号保持不变，便于日志判读。 */
static inline void
pan_resource_bo_set_set(struct pan_resource_bo_set *set, unsigned slot,
                        struct panfrost_bo *bo)
{
   for (unsigned i = 0; i < slot; i++) {
      if (set->bo[i] == bo)
         return;
   }

   set->bo[slot] = bo;
}

static inline void
pan_resource_collect_bos(struct panfrost_resource *rsrc,
                         struct pan_resource_bo_set *set)
{
   for (unsigned i = 0; i < PAN_RESOURCE_BO_SLOTS; i++)
      set->bo[i] = NULL;

   pan_resource_bo_set_set(set, PAN_RESOURCE_BO_MAIN, rsrc->bo);

   if (rsrc->shadow_image)
      pan_resource_bo_set_set(set, PAN_RESOURCE_BO_SHADOW,
                              rsrc->shadow_image->bo);

   if (rsrc->separate_stencil) {
      struct panfrost_resource *stencil = rsrc->separate_stencil;

      pan_resource_bo_set_set(set, PAN_RESOURCE_BO_STENCIL, stencil->bo);

      if (stencil->shadow_image)
         pan_resource_bo_set_set(set, PAN_RESOURCE_BO_STENCIL_SHADOW,
                                 stencil->shadow_image->bo);
   }

   if (rsrc->afbcp) {
      pan_resource_bo_set_set(set, PAN_RESOURCE_BO_AFBCP_LAYOUT,
                              rsrc->afbcp->layout_bo);
      pan_resource_bo_set_set(set, PAN_RESOURCE_BO_AFBCP_PACKED,
                              rsrc->afbcp->packed_bo);
   }
}

/* 内容已丢弃：清掉全部有效标记，下一次访问按没有内容处理。留着有效标记会回读
 * 垃圾 AFBC 头，可能页错误。 */
static inline void
pan_resource_discard_contents(struct panfrost_resource *rsrc)
{
   rsrc->valid.crc = false;
   BITSET_ZERO(rsrc->valid.data);
   util_range_set_empty(&rsrc->valid_buffer_range);
}

/* 模板与 shadow_image 各自有自己的有效标记，一起清。 */
static inline void
pan_resource_discard_contents_all(struct panfrost_resource *rsrc)
{
   pan_resource_discard_contents(rsrc);

   if (rsrc->separate_stencil) {
      pan_resource_discard_contents(rsrc->separate_stencil);

      if (rsrc->separate_stencil->shadow_image)
         pan_resource_discard_contents(rsrc->separate_stencil->shadow_image);
   }

   if (rsrc->shadow_image)
      pan_resource_discard_contents(rsrc->shadow_image);
}

struct pan_resource_offer_outcome {
   /* 让出请求被接受：优先级合法、引用它的批次已提交 */
   bool accepted;
   /* 让出成功、没让出的 BO 数 */
   unsigned offered;
   unsigned failed;
   /* 第一块没让出的 BO、它的槽位（failed 为 0 时无意义） */
   struct panfrost_bo *first_failed;
   unsigned first_failed_slot;
};

/* 让出一组 BO。调用方先用 pan_resource_collect_bos 收集，再按需要剔掉不该
 * 让出的（例如共享 BO）。 */
static inline struct pan_resource_offer_outcome
pan_resource_offer_bos(const struct pan_resource_bo_set *set,
                       const struct pan_resource_offer_ops *ops, void *opaque,
                       unsigned priority)
{
   struct pan_resource_offer_outcome out = { false, 0, 0, NULL, 0 };

   if (priority < PAN_RESOURCE_OFFER_MIN_PRIORITY ||
       priority > PAN_RESOURCE_OFFER_MAX_PRIORITY)
      return out;

   /* 先提交引用它的批次，再解除 CPU 映射，最后让出 */
   ops->flush(opaque);
   out.accepted = true;

   for (unsigned i = 0; i < PAN_RESOURCE_BO_SLOTS; i++) {
      struct panfrost_bo *bo = set->bo[i];

      if (!bo)
         continue;

      ops->unmap(opaque, bo);

      if (ops->offer(opaque, bo, priority)) {
         out.offered++;
      } else {
         out.failed++;

         if (!out.first_failed) {
            out.first_failed = bo;
            out.first_failed_slot = i;
         }
      }
   }

   return out;
}

struct pan_resource_reclaim_outcome {
   /* 资源要报"内容已丢弃"：任一 BO 的结果不是 OK */
   bool discarded;
   /* 内容完好的 BO 数、收回失败的 BO 数 */
   unsigned reclaimed;
   unsigned failed;
   /* 第一块收回失败的 BO、它的槽位（failed 为 0 时无意义） */
   struct panfrost_bo *first_failed;
   unsigned first_failed_slot;
};

/* 收回一个资源的全部 BO。任一 BO 被丢弃、未提交或收回失败时清掉有效标记。 */
static inline struct pan_resource_reclaim_outcome
pan_resource_reclaim_rsrc(struct panfrost_resource *rsrc,
                          const struct pan_resource_offer_ops *ops,
                          void *opaque)
{
   struct pan_resource_reclaim_outcome out = { false, 0, 0, NULL, 0 };
   struct pan_resource_bo_set set;

   pan_resource_collect_bos(rsrc, &set);

   for (unsigned i = 0; i < PAN_RESOURCE_BO_SLOTS; i++) {
      struct panfrost_bo *bo = set.bo[i];
      int result;

      if (!bo)
         continue;

      result = ops->reclaim(opaque, bo);

      if (result == PAN_RESOURCE_RECLAIM_OK) {
         out.reclaimed++;
         continue;
      }

      /* 丢弃、未提交、收回失败都按内容已丢弃处理 */
      out.discarded = true;

      if (result == PAN_RESOURCE_RECLAIM_FAILED) {
         out.failed++;

         if (!out.first_failed) {
            out.first_failed = bo;
            out.first_failed_slot = i;
         }
      }
   }

   if (out.discarded)
      pan_resource_discard_contents_all(rsrc);

   return out;
}

#endif /* PAN_RESOURCE_H */
