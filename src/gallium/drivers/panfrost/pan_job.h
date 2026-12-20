/*
 * Copyright (C) 2019 Alyssa Rosenzweig
 * Copyright (C) 2014-2017 Broadcom
 * SPDX-License-Identifier: MIT
 */

#ifndef __PAN_JOB_H__
#define __PAN_JOB_H__

#include "pipe/p_state.h"
#include "util/u_dynarray.h"
#include "util/u_tristate.h"
#include "pan_csf.h"
#include "pan_desc.h"
#include "pan_fb_size.h"
#include "pan_jm.h"
#include "pan_mempool.h"
#include "pan_resource.h"

/* A panfrost_batch corresponds to a bound FBO we're rendering to,
 * collecting over multiple draws. */

struct panfrost_batch {
   struct panfrost_context *ctx;
   struct pipe_framebuffer_state key;

   /* 本批的帧缓冲尺寸，批次建立时计算一次：批的 key 的宽高，宽或高为 0 时按 1×1
    *（pan_fb_size.h）。描述符、绘制范围与片元作业的上下界都读它，不直接读 key
    * 的宽高。key 保留前端给的原值，供批的复用比较。 */
   struct pan_fb_batch_size fb_size;

   /* Sequence number used to implement LRU eviction when all batch slots are
    * used */
   uint64_t seqnum;

   /* Buffers cleared (PIPE_CLEAR_* bitmask) */
   unsigned clear;

   /* Buffers drawn */
   unsigned draws;

   /* Buffers read */
   unsigned read;

   /* Buffers needing resolve to memory */
   unsigned resolve;

   /* Packed clear values, indexed by both render target as well as word.
    * Essentially, a single pixel is packed, with some padding to bring it
    * up to a 32-bit interval; that pixel is then duplicated over to fill
    * all 16-bytes */

   uint32_t clear_color[PIPE_MAX_COLOR_BUFS][4];
   float clear_depth;
   unsigned clear_stencil;

   /* Amount of thread local storage required per thread */
   unsigned stack_size;

   /* Amount of shared memory needed per workgroup (for compute) */
   unsigned shared_size;

   /* The bounding box covered by this job, taking scissors into account.
    * Basically, the bounding box we have to run fragment shaders for */

   unsigned minx, miny;
   unsigned maxx, maxy;

   /* Acts as a rasterizer discard */
   bool scissor_culls_everything;

   /* BOs referenced not in the pool */
   unsigned num_bos;
   struct util_dynarray bos;

   /* Pool owned by this batch (released when the batch is released) used for
    * temporary descriptors */
   struct panfrost_pool pool;

   /* Pool also owned by this batch that is not CPU mapped (created as
    * INVISIBLE) used for private GPU-internal structures, particularly
    * varyings */
   struct panfrost_pool invisible_pool;

   /* Scratchpad BO bound to the batch, or NULL if none bound yet */
   /* 线程栈块与下面的共享内存块在同批需求变大时换成更大的一块（pan_batch_mem.h）：
    * 两个字段记最后换上的那一块，换下的旧块仍在 bos 表里、随批次释放，先派发的作业
    * 的描述符仍指向旧块。 */
   struct panfrost_bo *scratchpad;

   /* Shared memory BO bound to the batch, or NULL if none bound yet */
   struct panfrost_bo *shared_memory;

   /* Framebuffer descriptor. */
   struct pan_ptr framebuffer;

   /* 分层渲染：本批的帧缓冲层数，取绑定的颜色与深度/模板视图覆盖层数的最小值，
    * 至少 1（pan_viewport_array.h 的 pan_batch_layer_count_*）。层数为 1 时命令流
    * 逐条不变：只发一个描述符、一次片元任务。层数大于 1 时第 0 层仍用
    * framebuffer，第 1 层起每层一个描述符放在 framebuffers 里，片元任务逐层发。 */
   unsigned layer_count;

   /* 第 1 层起的帧缓冲描述符，只有 layer_count > 1 时非空。 */
   struct pan_ptr *framebuffers;

   /* Thread local storage descriptor. */
   struct pan_ptr tls;

   /* Vertex count */
   uint32_t vertex_count;

   /* Tiler context */
   struct pan_tiler_context tiler_ctx;

   /* Only used on midgard. */
   struct panfrost_bo *polygon_list_bo;

   /* Keep the num_work_groups sysval around for indirect dispatch */
   uint64_t num_wg_sysval[3];

   /* 最近一次发的 VERTEX 阶段常量里起始顶点系统值的落点（系统值缓冲里一处，推送
    * 常量里可能再有一处）。间接绘制的软件顶点着色器派发之前由命令流把参数缓冲里的
    * 起始顶点写进这些位置（pan_csf.c 的 csf_patch_sw_vs_draw_params） */
   uint64_t first_vertex_sysval[4];
   unsigned nr_first_vertex_sysval;

   /* Cached descriptors */
   uint64_t viewport;
   uint64_t rsd[MESA_SHADER_STAGES];
   uint64_t textures[MESA_SHADER_STAGES];
   uint64_t samplers[MESA_SHADER_STAGES];
   uint64_t attribs[MESA_SHADER_STAGES];
   uint64_t attrib_bufs[MESA_SHADER_STAGES];
   uint64_t uniform_buffers[MESA_SHADER_STAGES];
   uint64_t push_uniforms[MESA_SHADER_STAGES];
   uint64_t depth_stencil;
   uint64_t blend;

   unsigned nr_push_uniforms[MESA_SHADER_STAGES];
   unsigned nr_uniform_buffers[MESA_SHADER_STAGES];
   unsigned nr_varying_attribs[MESA_SHADER_STAGES];

   /* Varying related pointers */
   struct {
      uint64_t bufs;
      unsigned nr_bufs;
      uint64_t vs;
      uint64_t fs;
      uint64_t pos;
      uint64_t psiz;
   } varyings;

   /* Index array */
   uint64_t indices;

   /* Valhall: struct mali_scissor_packed */
   unsigned scissor[2];
   float minimum_z, maximum_z;

   /* 5th Gen: struct mali_viewport_packed */
   unsigned fifthgen_viewport[4];

   /* Used on Valhall only. Midgard includes attributes in-band with
    * attributes, wildly enough.
    */
   uint64_t images[MESA_SHADER_STAGES];

   /* SSBOs. */
   uint64_t ssbos[MESA_SHADER_STAGES];

   /* On Valhall, these are properties of the batch. On Bifrost, they are
    * per draw.
    */
   enum u_tristate sprite_coord_origin;
   enum u_tristate first_provoking_vertex;

   /** This one is always on the batch */
   enum u_tristate line_smoothing;

   /* 本批的强制采样数（D3D11_1 的 ForcedSampleCount，
    * 0 = 按目标采样数）。来自绑定的光栅 CSO，经 panfrost_compatible_batch_state
    * 记进批次：同批遇到不同的值就换批（同 line_smoothing），提交时填进帧缓冲
    * 描述符的 force_samples。批次建立时清零，force_samples_set 为 false 表示
    * 本批还没有绘制用过它。 */
   unsigned force_samples;
   bool force_samples_set;

   /* Number of effective draws in the batch. Draws with rasterization disabled
    * don't count as effective draws. It's basically the number of IDVS or
    * <vertex,tiler> jobs present in the batch.
    */
   uint32_t draw_count;

   /* Number of compute jobs in the batch. */
   uint32_t compute_count;

   /* Set when cycle count is required for this batch. */
   bool need_job_req_cycle_count;

   /* The batch contains a time query. */
   bool has_time_query;

   /* 几何着色器（GS 默认打开，RK_GS=0 关闭）的每批资源，第一次带 GS 的绘制时建（pan_gs.c）。
    *  - heap：只给 GPU 用的 BO（PANFROST_GS_HEAP_SIZE），由 CPU 按绘制顺序切给各次
    *    绘制的顶点输出缓冲与索引缓冲；heap_desc 是同一块的 struct poly_heap（批次内存池，
    *    bottom 随 CPU 切出的量更新），给以后 GPU 端分配（间接绘制等）接着用；
    *  - scratch：参数里不用的指针都指到这里（"安全页"，批次内存池里清零的一小块）。 */
   struct {
      struct panfrost_bo *heap;
      uint64_t heap_desc;
      void *heap_desc_cpu;
      uint32_t heap_used;
      uint64_t scratch;
   } gs;

   /* 细分 heap 的本批描述符。缓冲本身是上下文那一块（pan_context.h 的
    * tess.heap），跨批次共用，所以每批在批内存池里另建一个 struct poly_heap：
    * 基址指向同一块缓冲、bottom 归 0、size 取整块，本批的细分绘制共用它，GPU
    * 依次往后分。第一次细分绘制时建，之后命中。
    *
    * heap_desc 是描述符的 GPU 地址（填进 poly_tess_params::heap），
    * heap_desc_cpu 是同一处的 CPU 地址；draws 是本批细分绘制的笔数，诊断行用。
    * diag_slot 是上下文诊断表的下标加一，0 表示没有登记（开关关时）。 */
   struct {
      uint64_t heap_desc;
      void *heap_desc_cpu;
      unsigned draws;
      unsigned diag_slot;

      /* 本批细分绘制的累计上界（字节）：每笔加上 min(这一笔的上界, 整块)，见
       * pan_tess_plan.h 的 pan_tess_heap_account。下一笔的上界超过整块减它时先交出
       * 本批（panfrost_tess_single_draw）；记满整块的批次之后不再放细分绘制。新批次
       * 为 0：每批的描述符把 heap 的 bottom 归 0，用量不跨批累积。 */
      uint64_t bound_used;

      /* 本批细分绘制的补丁总数，heap 用量行用（间接绘制的补丁数在 GPU 上，不计入） */
      unsigned patches;
   } tess;

   /* Job frontend specific fields. */
   union {
      struct panfrost_jm_batch jm;
      struct panfrost_csf_batch csf;
   };

   /* 本批的分类计时（pan_batch_timing.h）。开关关闭时全为 0，不读时钟。 */
   struct pan_batch_timing timing;
};

/* Functions for managing the above */

struct panfrost_batch *panfrost_get_batch_for_fbo(struct panfrost_context *ctx);

unsigned panfrost_fb_layer_count(const struct pipe_framebuffer_state *fb);

struct panfrost_batch *
panfrost_get_fresh_batch_for_fbo(struct panfrost_context *ctx,
                                 const char *reason);

void panfrost_batch_add_bo(struct panfrost_batch *batch, struct panfrost_bo *bo,
                           mesa_shader_stage stage);

void panfrost_batch_write_bo(struct panfrost_batch *batch,
                             struct panfrost_bo *bo,
                             mesa_shader_stage stage);

void panfrost_batch_read_rsrc(struct panfrost_batch *batch,
                              struct panfrost_resource *rsrc,
                              mesa_shader_stage stage);

void panfrost_batch_write_rsrc(struct panfrost_batch *batch,
                               struct panfrost_resource *rsrc,
                               mesa_shader_stage stage);

bool panfrost_any_batch_reads_rsrc(struct panfrost_context *ctx,
                                   struct panfrost_resource *rsrc);

/* 有没有还没交出的批写这份分配（先按资源对象查写者表，再按同一块 BO 上的资源对象
 * 查，判定见 pan_resource_access.h 的 pan_writer_is_same_alloc）。视频格式资源按平面
 * 拆成几个资源对象共用一块 BO，任一个别名上的写批都算 */
bool panfrost_any_batch_writes_rsrc(struct panfrost_context *ctx,
                                    struct panfrost_resource *rsrc);

/* 本上下文里还没交出、用着这块 BO 的批数（读写都算；判法同
 * panfrost_batch_uses_resource，按 BO 而不按资源对象：同一块 BO 的别的资源对象，
 * 例如视频格式资源的另一个平面别名，也算在内）。只用于诊断 */
uint32_t panfrost_count_batches_using_bo(struct panfrost_context *ctx,
                                         const struct panfrost_bo *bo);

struct panfrost_bo *panfrost_batch_create_bo(struct panfrost_batch *batch,
                                             size_t size, uint32_t create_flags,
                                             mesa_shader_stage stage,
                                             const char *label);

void panfrost_flush_all_batches(struct panfrost_context *ctx,
                                const char *reason);

void panfrost_flush_batches_accessing_rsrc(struct panfrost_context *ctx,
                                           struct panfrost_resource *rsrc,
                                           const char *reason);

void panfrost_flush_writer(struct panfrost_context *ctx,
                           struct panfrost_resource *rsrc, const char *reason);

void panfrost_batch_adjust_stack_size(struct panfrost_batch *batch);

struct panfrost_bo *panfrost_batch_get_scratchpad(struct panfrost_batch *batch,
                                                  unsigned size,
                                                  unsigned thread_tls_alloc,
                                                  unsigned core_id_range);

struct panfrost_bo *
panfrost_batch_get_shared_memory(struct panfrost_batch *batch, unsigned size,
                                 unsigned workgroup_count);

void panfrost_batch_clear(struct panfrost_batch *batch, unsigned buffers,
                          const union pipe_color_union *color, double depth,
                          unsigned stencil);

void panfrost_batch_union_scissor(struct panfrost_batch *batch, unsigned minx,
                                  unsigned miny, unsigned maxx, unsigned maxy);

bool panfrost_batch_skip_rasterization(struct panfrost_batch *batch);

static inline bool
panfrost_has_fragment_job(struct panfrost_batch *batch)
{
   return batch->draw_count > 0 || batch->clear;
}

#endif
