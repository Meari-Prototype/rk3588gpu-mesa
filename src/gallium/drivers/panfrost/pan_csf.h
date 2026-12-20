/*
 * Copyright (C) 2023 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef __PAN_CSF_H__
#define __PAN_CSF_H__

#include "compiler/shader_enums.h"

#include "pan_bo.h"
#include "pan_desc.h"
#include "pan_ir_fbd.h"
#include "pan_mempool.h"

struct cs_builder;
struct cs_load_store_tracker;

enum pan_rendering_pass {
   PAN_INCREMENTAL_RENDERING_FIRST_PASS,
   PAN_INCREMENTAL_RENDERING_MIDDLE_PASS,
   PAN_INCREMENTAL_RENDERING_LAST_PASS,
   PAN_INCREMENTAL_RENDERING_PASS_COUNT
};

struct pan_csf_tiler_oom_ctx {
   /* Number of times the OOM exception handler was called */
   uint32_t counter;

   /* Alternative framebuffer descriptors for incremental rendering */
   struct pan_ptr fbds[PAN_INCREMENTAL_RENDERING_PASS_COUNT];

   /* Bounding Box (Register 42 and 43) */
   uint32_t bbox_min;
   uint32_t bbox_max;

   /* Tiler descriptor address */
   uint64_t tiler_desc;

   /* Address of the region reserved for saving registers. */
   uint64_t dump_addr;

   /* FIRST / MIDDLE 两张表的 GPU 地址（每层一项带标记的帧缓冲描述符指针） */
   uint64_t fbd_table_first;
   uint64_t fbd_table_middle;

   /* 层数与 tiler 描述符个数 */
   uint32_t layer_count;
   uint32_t td_count;
} PACKED;

#if defined(_WIN64) || defined(__LP64__) || defined(_M_ARM64) || defined(_M_X64)
static_assert(offsetof(struct pan_csf_tiler_oom_ctx, counter) == 0, "counter offset");
static_assert(offsetof(struct pan_csf_tiler_oom_ctx, fbds) == 4, "fbds offset");
static_assert(offsetof(struct pan_csf_tiler_oom_ctx, bbox_min) == 52, "bbox_min offset");
static_assert(offsetof(struct pan_csf_tiler_oom_ctx, bbox_max) == 56, "bbox_max offset");
static_assert(offsetof(struct pan_csf_tiler_oom_ctx, tiler_desc) == 60, "tiler_desc offset");
static_assert(offsetof(struct pan_csf_tiler_oom_ctx, dump_addr) == 68, "dump_addr offset");
static_assert(offsetof(struct pan_csf_tiler_oom_ctx, fbd_table_first) == 76, "fbd_table_first offset");
static_assert(offsetof(struct pan_csf_tiler_oom_ctx, fbd_table_middle) == 84, "fbd_table_middle offset");
static_assert(offsetof(struct pan_csf_tiler_oom_ctx, layer_count) == 92, "layer_count offset");
static_assert(offsetof(struct pan_csf_tiler_oom_ctx, td_count) == 96, "td_count offset");
static_assert(sizeof(struct pan_csf_tiler_oom_ctx) == 100, "pan_csf_tiler_oom_ctx size");
#endif
static_assert(offsetof(struct pan_csf_tiler_oom_ctx, fbd_table_first) % 4 == 0,
              "fbd_table_first must be 4-byte aligned");
static_assert(offsetof(struct pan_csf_tiler_oom_ctx, fbd_table_middle) % 4 == 0,
              "fbd_table_middle must be 4-byte aligned");
static_assert(offsetof(struct pan_csf_tiler_oom_ctx, layer_count) % 4 == 0,
              "layer_count must be 4-byte aligned");
static_assert(offsetof(struct pan_csf_tiler_oom_ctx, td_count) % 4 == 0,
              "td_count must be 4-byte aligned");

struct panfrost_csf_batch {
   /* CS related fields. */
   struct {
      /* CS builder. */
      struct cs_builder *builder;

      /* CS state, written through the CS, and checked when PAN_MESA_DEBUG=sync.
       */
      struct pan_ptr state;
   } cs;

   /* Pool used to allocate CS chunks. */
   struct panfrost_pool cs_chunk_pool;

   struct pan_ptr tiler_oom_ctx;

   /* 增量渲染 FIRST、MIDDLE 两张表的 CPU/GPU 指针（每层一项带标记的描述符指针） */
   struct pan_ptr oom_fbd_tables[2];

   struct mali_tiler_context_packed *pending_tiler_desc;

   /* 本批次发过流输出的计算派发（csf_launch_xfb），之后还没等它、
    * 没清缓存。下一个作业之前补一次（csf_xfb_barrier），见 pan_csf.c。
    * 几何着色器各级的计算派发（csf_launch_gs_compute）也记它 */
   bool xfb_unsynced;

   /* 本批在批内存池里的一次分配失败（取值是原因串，静态字符串；NULL = 没有
    * 失败）。置位见 pan_csf.c 的 csf_batch_note_alloc_failure：失败已按提交失败
    * 记进上下文；之后的帧缓冲描述符、片元作业不再写，批不提交 */
   const char *alloc_failure;
};

struct panfrost_csf_context {
   bool is_init;
   uint32_t group_handle;

   /* 本上下文有一次提交（或计算派发）失败，那次工作没有交到
    * GPU，且这份失败还没有交给调用方。建 fence 时据此打 error（pan_fence.c），
    * 等待返回失败而不是"成功"；**快照交出后**才清掉（panfrost_fence_create）。
    * 不在重建成功时清：重建的 init 批成功不改变"失败的那一批从未执行"这件事，
    * init 批之后紧接的 Flush 仍要交出带 error 的快照。置位与原因行见
    * panfrost_context_note_failed_submit */
   bool submit_failed;

   /* 最近一次提交失败的原因（panfrost_context_note_failed_submit 收到的原因串，
    * 静态字符串）。不随 submit_failed 清：上下文之后因为这次失败报设备复位时，
    * 前端据此写清复位的真实来源。NULL = 从没失败过 */
   const char *last_submit_failure;

   struct {
      uint32_t handle;
      struct panfrost_bo *desc_bo;
   } heap;

   enum pipe_reset_status reset_status;
   /* 最近一次把 reset_status 置成非 PIPE_NO_RESET 的来源（英文短串，编译期字面
    * 量，取值见 pan_csf.c 的 update_reset_status 调用处、pan_fence.c 与
    * pan_resource.c）。get_device_reset_status 读走 reset_status 时不清，前端
    * 读到非零状态后经 panfrost_wddm_context_reset_source 取它 */
   const char *reset_source;

   /* Temporary geometry buffer. Used as a FIFO by the tiler. */
   struct panfrost_bo *tmp_geom_bo;

   struct {
      struct panfrost_bo *cs_bo;
      struct panfrost_bo *save_bo;
      uint32_t length;
   } tiler_oom_handler;

   /* 建上下文时 init 批已经交到 GPU、而等它完成失败时，init 命令流所在的 BO。
    * GPU 可能仍在读它，不能当场还给 BO 缓存；上下文此时已丢失，不再提交，
    * 销毁上下文时（csf_cleanup_context）放掉。平时为 NULL */
   struct panfrost_bo *init_cs_bo;

   /* 已提交、还没读增量渲染计数的批（pan_ir_fbd.h）。每条的 owner 是 OOM
    * 上下文所在的批内存池 BO 的一份引用，记录出队时释放。 */
   struct pan_ir_oom_report_queue oom_reports;
};

#if defined(PAN_ARCH) && PAN_ARCH >= 10

#include "genxml/gen_macros.h"

struct panfrost_batch;
struct panfrost_context;
struct pan_fb_info;
struct pan_tls_info;
struct pan_tess_draw_plan;
struct pan_tess_chain;
struct pipe_draw_info;
struct pipe_grid_info;
struct pipe_draw_start_count_bias;

int GENX(csf_init_context)(struct panfrost_context *ctx);
void GENX(csf_cleanup_context)(struct panfrost_context *ctx);

int GENX(csf_init_batch)(struct panfrost_batch *batch);
void GENX(csf_cleanup_batch)(struct panfrost_batch *batch);
int GENX(csf_submit_batch)(struct panfrost_batch *batch);

void GENX(csf_prepare_tiler)(struct panfrost_batch *batch,
                             struct pan_fb_info *fb);
void GENX(csf_preload_fb)(struct panfrost_batch *batch, struct pan_fb_info *fb);
void GENX(csf_emit_fbds)(struct panfrost_batch *batch, struct pan_fb_info *fb,
                         struct pan_tls_info *tls);
void GENX(csf_emit_fragment_job)(struct panfrost_batch *batch,
                                 const struct pan_fb_info *pfb);
int GENX(csf_emit_batch_end)(struct panfrost_batch *batch);
void GENX(csf_launch_xfb)(struct panfrost_batch *batch,
                          const struct pipe_draw_info *info, unsigned count);
void GENX(csf_launch_grid)(struct panfrost_batch *batch,
                           const struct pipe_grid_info *info);
void GENX(csf_launch_draw)(struct panfrost_batch *batch,
                           const struct pipe_draw_info *info,
                           unsigned drawid_offset,
                           const struct pipe_draw_start_count_bias *draw,
                           unsigned vertex_count);
void GENX(csf_launch_draw_indirect_args)(struct panfrost_batch *batch,
                                         const struct pipe_draw_info *info,
                                         unsigned drawid_offset, uint64_t args,
                                         unsigned draw_count, unsigned stride,
                                         unsigned index_buffer_size);

/* DrawAuto 的绘制命令（四个字）由命令流按流输出目标的 GPU 偏移算好写到 args；
 * 查询快照按字拷贝。见 pan_csf.c 的实现。 */
void GENX(csf_emit_drawauto_args)(struct panfrost_batch *batch,
                                  uint64_t offset_buf, uint32_t buffer_offset,
                                  uint32_t buffer_size, uint32_t vb_offset,
                                  uint32_t stride, uint32_t instances,
                                  uint64_t args);
void GENX(csf_emit_copy_words)(struct panfrost_batch *batch, uint64_t dst,
                               uint64_t src, unsigned words);

/* 软件顶点着色器的起始顶点与起始实例在 GPU 的绘制命令 draw 里时，派发之前用命令流
 * 补进最近一次发的 VERTEX 阶段常量与属性表（字的序号取 -1 表示不补） */
void GENX(csf_patch_sw_vs_draw_params)(struct panfrost_batch *batch,
                                       uint64_t draw, int vertex_base_word,
                                       int instance_word);

/* 几何着色器的计算派发与 rast 绘制（pan_csf.c） */
void GENX(csf_launch_gs_compute)(struct panfrost_batch *batch,
                                 mesa_shader_stage stage,
                                 mesa_shader_stage res_stage, uint64_t shader,
                                 unsigned work_reg_count, bool allow_merging,
                                 const unsigned wg[3], const unsigned grid[3],
                                 unsigned attribute_offset, uint64_t grid_addr);
void GENX(csf_launch_gs_rast)(struct panfrost_batch *batch,
                              const struct pipe_draw_info *info,
                              unsigned drawid_offset, uint64_t draw_params,
                              uint64_t index_buffer, unsigned index_buffer_size,
                              unsigned count, unsigned instances,
                              bool wait_after);

/* count 缓冲的前缀和（libpan 的 panlib_gs_prefix_sum 预生成程序），
 * 派发前补上一级（count 着色器）的等待与缓存维护，见 csf_gs_prefix_sum */
void GENX(csf_gs_prefix_sum)(struct panfrost_batch *batch, unsigned words,
                             uint64_t geometry_params);

/* 管线统计查询进行中时一笔绘制的输入装配统计（libpan 的 panlib_increment_ia，带
 * 图元重启时 panlib_increment_ia_restart）。draw 是这一笔的数量在 GPU 上的地址：
 * 三个字依次是顶点（索引）数、实例数、首个索引（不带索引时是首个顶点），与
 * VkDraw[Indexed]IndirectCommand 的前三个字同排布。index_buffer 与
 * index_buffer_range_el 是应用索引缓冲的起点与整个缓冲的项数（首个索引在 draw 里），
 * 只在 restart 为真时读。prim 是 enum mesa_prim；verts_per_patch 在补丁拓扑时是
 * 每补丁控制点数，其余为 0。写哪几格由 addrs 给（pan_tess_stats.h 的
 * pan_ia_stats_addrs）。 */
struct pan_ia_stats_addrs;
struct pan_ia_stats_draw {
   uint64_t draw;
   bool restart;
   uint64_t index_buffer;
   uint32_t index_buffer_range_el;
   uint32_t restart_index;
   uint32_t index_size_B;
   uint32_t prim;
   uint32_t verts_per_patch;
};
void GENX(csf_launch_ia_stats)(struct panfrost_batch *batch,
                               const struct pan_ia_stats_addrs *addrs,
                               const struct pan_ia_stats_draw *d);

/* 几何链在 GPU 上定数量的两段：带图元重启时 libpan 的展开内核
 *（panlib_gs_unroll_restart）先把这一笔的索引展开成列表；setup 内核
 *（panlib_gs_setup_indirect）按绘制命令改写两个参数缓冲并写各级的工作组数。两段
 * 派发前各补上一段的等待与缓存维护，派发后记 xfb_unsynced，由下一级补。plan 的各个
 * 地址由 panfrost_gs_plan_upload 填（pan_gs.c）。 */
struct panfrost_gs_plan;
void GENX(csf_gs_setup)(struct panfrost_batch *batch,
                        const struct panfrost_gs_plan *plan);

/* 细分链的顶点与外壳两段。plan 的两个网格与外壳工作组
 * 宽度取自每笔绘制的计划；两个程序的着色器描述符（panfrost_emit_compute_shader_meta
 * 发的）与常量由调用方发好，资源表在这里发、各取本段的阶段绑定（软件顶点取
 * VERTEX，外壳取 TESS_CTRL）。段间等待与缓存维护照 csf_xfb_barrier，见
 * pan_csf.c 的实现。 */
void GENX(csf_launch_tess_vs_hull)(struct panfrost_batch *batch,
                                   const struct pan_tess_draw_plan *plan,
                                   const struct pan_tess_chain *chain,
                                   uint64_t vs_shader, unsigned vs_regs,
                                   uint64_t hull_shader, unsigned hull_regs,
                                   bool hull_merging,
                                   unsigned attribute_offset);

/* 细分链一笔绘制的线程栈块，在本笔第一个作业派发之前取一次。每线程字节数只有一个
 * 来源：各程序编译产物的 tls_size。细分内核（本笔域的细分器与前缀和，chain->kernel
 * 选）读预编译程序信息，draw_tls 是调用方给的派发程序（软件顶点变体、外壳计算变体、
 * 域那一段，后面接几何着色器时还有几何链各级程序）中最大的 tls_size。所需值先计入
 * batch->stack_size 再经 panfrost_batch_get_scratchpad 取块：之后内核派发与批提交都
 * 沿用这一块；已有块不够时按 pan_batch_mem.h 另建一块换上，不交批。取不到（显存不足）
 * 时 stack_size 退回、写原因并返回假，调用方整笔不画：内核在派发时才取块的话，取不到
 * 只能跳过那一段，链的后几段会读没写过的缓冲。所需为 0 时不取块、返回真。 */
bool GENX(csf_tess_take_stack)(struct panfrost_batch *batch,
                               const struct pan_tess_chain *chain,
                               unsigned draw_tls);

/* 细分三段——细分器计数 → 前缀和 → 细分器写域点，由绘制接线
 * 在 csf_launch_tess_vs_hull 之后调。细分器的程序由 chain->kernel
 * 选（参数换算按两阶段的声明选出）、参数缓冲是 chain->params 指的 poly_tess_params；
 * 段间等待与缓存维护照 csf_xfb_barrier 的口径，0 个补丁连前缀和一起跳过，见
 * pan_csf.c 的实现。 */
void GENX(csf_launch_tess_tessellator)(struct panfrost_batch *batch,
                                       const struct pan_tess_draw_plan *plan,
                                       const struct pan_tess_chain *chain);

/* 细分链的 rast 段（第 6 段，域着色器绘制），由绘制接线
 * 在 csf_launch_tess_tessellator 之后调。域着色器的硬件变体已由调用方换进
 * VERTEX 的程序槽（描述符与常量也发好），这里发 IDVS 的绘制状态、装计数寄存器
 * 并发 RUN_IDVS：资源表取 MESA_SHADER_TESS_EVAL 阶段（csf_emit_draw_state 的
 * vs_res_stage），info 是按细分输出图元与 u32 索引填的 rast 绘制（pan_tess_chain.h
 * 的 pan_tess_rast_prim）；索引数、实例数、首个索引与顶点偏移四个字从输出绘制参数
 * 读，实例数那一格是 1——细分器把全部实例的补丁展开进同一份索引缓冲，索引数已含
 * 全部实例，按实例数重复消费会把几何画成 N 倍。起始实例本段不装：逐实例数据的
 * 取数偏移只有软件顶点着色器读。段间等待照 csf_xfb_barrier 的口径，见 pan_csf.c。 */
void GENX(csf_launch_tess_rast)(struct panfrost_batch *batch,
                                const struct pipe_draw_info *info,
                                unsigned drawid_offset,
                                const struct pan_tess_chain *chain);

void GENX(csf_emit_write_timestamp)(struct panfrost_batch *batch,
                                    struct panfrost_resource *dst,
                                    unsigned offset);

#endif /* PAN_ARCH >= 10 */

#endif /* __PAN_CSF_H__ */
