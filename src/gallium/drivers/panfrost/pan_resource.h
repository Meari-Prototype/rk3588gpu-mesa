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

/* D3D11 SetResourceMinLOD 的落点。声明照
 * panfrost_resource_set_owner 的口（panfrost 的 C 头没有 extern "C"，
 * d3d10umd 前端自写 extern 声明；纯软件构建靠 /alternatename 落到空
 * 实现）。pan_resource.c 有定义，不分平台。 */
void
panfrost_resource_set_min_lod(struct pipe_resource *pres, float min_lod);

/* 映射要等 GPU 时的诊断口（pan_resource_map_fail.h），声明口
 * 同上（d3d10umd 自写 extern 声明，纯软件构建落到空实现）。
 * panfrost_set_map_wait_sink：阻塞读映射的分段等待写"还在等 / 到点"行的去处（行不
 *   含换行；NULL = 走 mesa_loge），进程级。
 * panfrost_map_busy_describe：本上下文最近一次 PIPE_MAP_DONTBLOCK 映射报忙的说明
 *   写进 buf（不含换行，截断到 size - 1），回写入的字符数；这次映射没有报忙（例如
 *   映射失败）时返回 0、buf 为空串。在映射返回 NULL 之后、同一上下文的下一次映射之前
 *   调。 */
void
panfrost_set_map_wait_sink(void (*sink)(const char *line));
unsigned
panfrost_map_busy_describe(struct pipe_context *pctx, char *buf, unsigned size);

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

#ifdef _WIN32
/*
 * 设资源属主——分配日志（ETW，provider
 * Microsoft-Windows-D3DUmdLogging）负载里的 hD3DAllocation，由 D3D 用户态驱动
 * 前端在建设备、建 / 开 / 毁资源与轮换身份时给。属主非 0 时
 * Semantic 变 0（这条分配属于一个 D3D 资源），清 0 时回到标签对应的内部用途。
 * 资源换 BO（带丢弃的映射）时新 BO 自动继承属主并置 Renamed 位，不用再调。
 * 语义见 rk3588gpu-win/docs/kmd/diagnostics/etw/design.md"用户态驱动的分配日志"。
 */
void
panfrost_resource_set_owner(struct panfrost_resource *rsrc, uint64_t h_d3d);

/* 改资源 BO 销毁时交给 Deallocate2 的运行时资源句柄。D3D 用户态驱动前端在
 * 交换链缓冲轮换身份之后，按身份所在槽的 hRTResource 给；只对带运行时资源
 * 句柄的自有导入 BO 生效，其余返回 false。 */
bool
panfrost_resource_set_rt_resource(struct panfrost_resource *rsrc,
                                  void *h_rt_resource);

/* 运行时即将回收运行时资源句柄：仍以它为销毁句柄的自有 BO 改为按句柄表销毁。
 * D3D 用户态驱动前端在自有共享槽的 DestroyResource 返回之前调。回改了的块数。 */
unsigned
panfrost_wddm_forget_rt_resource(struct pipe_screen *pscreen, void *h_rt_resource);

/* 读资源 BO 当前的销毁句柄，不是带句柄的自有导入时返回 NULL。 */
void *
panfrost_resource_get_rt_resource(struct panfrost_resource *rsrc);

/* 把资源的 BO 标为可显示分配：写它的批在提交时把分配句柄填进 WrittenPrimaries。
 * D3D10/11 前端建带 MISC_DISPLAYABLE_SURFACE 的资源时调一次。 */
void
panfrost_wddm_mark_displayable(struct pipe_resource *pres);

/* 平铺资源（Tier 1）的身份与固定布局。前端（d3d10umd）把下面两项约束原样
 * 传进来；本入口按约束排出 panfrost 自己的布局，预留长度取布局字节数向上取整
 * 到 64 KiB（建立后经 panfrost_wddm_tile_reservation_size 回给前端），再预留
 * GPU 地址、建身份分配。块号空间（标准块数、打包块数）由前端在建立之后按
 * 实际布局定（resource_get_param 与 panfrost_resource_gpu_va_sample_stride）。
 *
 *   row_align_B    固定 4096（一个 D3D 块拆成 4～16 段不连续地址，每段按
 *                  4096 对齐，见 tiled-objects/design.md）。平铺缓冲按线性
 *                  布局，不用这两个值，传 0。
 *   array_align_B  固定 64 KiB（数组每个切片的步长）。平铺缓冲传 0。
 *
 * 资源支持二维纹理（含数组、立方，1 与 4 个采样）与缓冲。缓冲按线性布局，
 * 一个 64 KiB 块是一段连续地址；纹理按固定的 U 形交错布局。返回的资源
 * rsrc->gpu_va_only 为真、rsrc->bo 为 NULL：没有 CPU 映射、不进缓存、不让出、
 * 不进批次的 BO 表（发射与批次跟踪的规则见 pan_gpu_va_only.h）；
 * uvec->gpu_va 是预留段的起点，块的映射由后续的页表更新路径做。
 * 失败返回 NULL 并写原因（对象、字段与取值）。 */
struct panfrost_gpu_va_layout {
   uint32_t row_align_B;
   uint32_t array_align_B;
};

struct pipe_resource *
panfrost_resource_create_gpu_va(struct pipe_screen *screen,
                                const struct pipe_resource *template,
                                const struct panfrost_gpu_va_layout *layout,
                                uint64_t *out_va);

/* 平铺纹理第 level 级相邻两个采样平面的距离（pan_resource_level_layout 的
 * surface_stride_B）。gallium 的 resource_get_param 没有这一项；前端按它给
 * 4 个采样的块分段。不是平铺资源、级号越界或指针为空时返回 false。 */
bool panfrost_resource_gpu_va_sample_stride(struct pipe_resource *prsc,
                                            unsigned level,
                                            uint64_t *out_stride_B);
#endif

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

/* BO 级入口。单测按这张表传入假实现，真实现见 pan_resource.c。 */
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

#ifdef _WIN32
/* 资源级的让出与收回，真实现见 pan_resource.c。offer 按运行时给的优先级让出
 * 资源的全部 BO，返回 false = 有 BO 没让出，或者请求被拒（优先级越界、有共享
 * BO）。reclaim 回该资源要报给运行时的结果：true = 内容已丢弃。 */
bool
panfrost_resource_offer(struct pipe_context *pctx, struct panfrost_resource *rsrc,
                        unsigned priority);

bool
panfrost_resource_reclaim(struct panfrost_resource *rsrc);

/* DXGI 入口的让出日志按它报"让出了几块 BO"（六个槽位里非空的个数）。 */
unsigned
panfrost_resource_bo_count(struct panfrost_resource *rsrc);
#endif

#ifdef _WIN32
/* AFBC 主表面的布局量。四个量都由 panfrost 自己的布局初始化给出，
 * 前端 CreateSharedResource 只取值，不另算尺寸。修饰符只认
 * DRM_FORMAT_MOD_ARM_AFBC(16x16 | YTR | SPARSE) 一种；软件档没有这份实现，
 * 由调用方按 /alternatename 的空桩回失败。status 给出第一条不满足的条件，
 * 供调用方按"拒绝要写原因"写日志；只有 OK 时 out 才写四个量。 */
struct panfrost_afbc_primary_layout {
   uint32_t wsi_row_pitch_B;
   uint32_t header_size_B;
   uint32_t body_offset_B;
   uint64_t total_size_B;
};

enum panfrost_afbc_primary_status {
   PANFROST_AFBC_PRIMARY_OK = 0,
   PANFROST_AFBC_PRIMARY_REJECT_SCREEN,
   PANFROST_AFBC_PRIMARY_REJECT_SIZE,
   PANFROST_AFBC_PRIMARY_REJECT_MODIFIER,
   PANFROST_AFBC_PRIMARY_REJECT_FORMAT,
   PANFROST_AFBC_PRIMARY_REJECT_LAYOUT,
};

#ifdef __cplusplus
extern "C" {
#endif

const char *
panfrost_afbc_primary_status_name(enum panfrost_afbc_primary_status status);

enum panfrost_afbc_primary_status
panfrost_afbc_primary_layout(struct pipe_screen *screen,
                             enum pipe_format format,
                             unsigned width, unsigned height,
                             uint64_t modifier,
                             struct panfrost_afbc_primary_layout *out);

#ifdef __cplusplus
}
#endif
#endif /* _WIN32 */

#endif /* PAN_RESOURCE_H */
