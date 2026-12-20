/*
 * © Copyright 2018 Alyssa Rosenzweig
 * SPDX-License-Identifier: MIT
 */

#ifndef __BUILDER_H__
#define __BUILDER_H__

#define _LARGEFILE64_SOURCE 1
#include <assert.h>
#include <sys/mman.h>
#include "pan_mod_conv_cso.h"
#include "pan_blend_cso.h"
#include "pan_earlyzs.h"
#include "pan_encoder.h"
#include "pan_fence.h"
#include "pan_job.h"
#include "pan_resource.h"
#include "pan_shader_bind.h"
#include "pan_shader_cache.h"

#include "pipe/p_context.h"
#include "pipe/p_defines.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"
#include "util/compiler.h"
#include "util/detect.h"
#include "util/format/u_formats.h"
#include "util/hash_table.h"
#include "util/simple_mtx.h"
#include "util/u_blitter.h"
#include "util/u_printf.h"

#include "compiler/shader_enums.h"
#include "midgard/midgard_compile.h"

/* pan_tess_plan.h 只带 pan_tess_draw_plan 的定义（纯逻辑，不带 nir）：上面
 * panfrost_tess_plan_draw 按值返回它，链的两段入口（pan_tess.h 一族）的原型
 * 声明在这里而不引 pan_tess.h（后者带进 nir 的头文件）。 */
#include "pan_tess_plan.h"
/* 管线统计的 GPU 计数缓冲 struct panfrost_gs_stats（纯逻辑，只带标准头） */
#include "pan_tess_stats.h"
/* 遮挡计数通道的归属（纯逻辑，只带标准头） */
#include "pan_oq_owner.h"

#include "pan_viewport_array.h"

#include "pan_txs_table.h"

#include "pan_csf.h"

#ifdef _WIN32
/* 上下文 fence 快照（pan_wddm_fence.h 提供的原语） */
#include "lib/kmod/pan_wddm_fence.h"
/* 上下文保留表 struct pan_fence_keep：排进本上下文的 GPU 等待与信号所用的快照 */
#include "pan_fence_life.h"
/* 上下文的还没到点的服务器等待表 struct pan_server_wait_table：fence_server_sync
 * 排进 GPU 的等待，映射入口在 CPU 上等（pan_resource.c 的 panfrost_ptr_map） */
#include "pan_server_wait.h"
/* 映射要等 GPU 时的报忙说明 struct pan_map_wait_note（上下文的 map_busy） */
#include "pan_resource_map_fail.h"
#endif

#define SET_BIT(lval, bit, cond)                                               \
   if (cond)                                                                   \
      lval |= (bit);                                                           \
   else                                                                        \
      lval &= ~(bit);

/* resource_copy_region 的两组拷贝着色器的变体数（panfrost_context 的
 * copy_buffer_cso、copy_blocks_cso） */
#define PANFROST_COPY_BUFFER_VARIANTS 3
#define PANFROST_COPY_BLOCKS_VARIANTS 8

/* Dirty tracking flags. 3D is for general 3D state. Shader flags are
 * per-stage. Renderer refers to Renderer State Descriptors. Vertex refers to
 * vertex attributes/elements. */

enum pan_dirty_3d {
   PAN_DIRTY_VIEWPORT = BITFIELD_BIT(0),
   PAN_DIRTY_SCISSOR = BITFIELD_BIT(1),
   PAN_DIRTY_VERTEX = BITFIELD_BIT(2),
   PAN_DIRTY_PARAMS = BITFIELD_BIT(3),
   PAN_DIRTY_DRAWID = BITFIELD_BIT(4),
   PAN_DIRTY_TLS_SIZE = BITFIELD_BIT(5),
   PAN_DIRTY_ZS = BITFIELD_BIT(6),
   PAN_DIRTY_BLEND = BITFIELD_BIT(7),
   PAN_DIRTY_MSAA = BITFIELD_BIT(8),
   PAN_DIRTY_OQ = BITFIELD_BIT(9),
   PAN_DIRTY_RASTERIZER = BITFIELD_BIT(10),
   PAN_DIRTY_POINTS = BITFIELD_BIT(11),
   PAN_DIRTY_SO = BITFIELD_BIT(12),
};

enum pan_dirty_shader {
   PAN_DIRTY_STAGE_SHADER = BITFIELD_BIT(0),
   PAN_DIRTY_STAGE_TEXTURE = BITFIELD_BIT(1),
   PAN_DIRTY_STAGE_SAMPLER = BITFIELD_BIT(2),
   PAN_DIRTY_STAGE_IMAGE = BITFIELD_BIT(3),
   PAN_DIRTY_STAGE_CONST = BITFIELD_BIT(4),
   PAN_DIRTY_STAGE_SSBO = BITFIELD_BIT(5),
};

struct panfrost_constant_buffer {
   struct pipe_constant_buffer cb[PIPE_MAX_CONSTANT_BUFFERS];
   uint32_t enabled_mask;
};

/* 流输出的 GPU 计数。pre-GS 往这里累加，查询的 Begin / End 由命令流把它拷进结果缓冲
 *（pan_context.c 的 panfrost_query_gpu_snapshot）。generated 是写之前的输出图元数
 *（needed），written 是放得下、实际写出的，
 * overflow 是某个缓冲放不下的次数。32 位：单次查询内的差值足够 */
struct panfrost_so_counters {
   uint32_t generated[PIPE_MAX_VERTEX_STREAMS];
   uint32_t written[PIPE_MAX_VERTEX_STREAMS];
   uint32_t overflow[PIPE_MAX_VERTEX_STREAMS];
   uint32_t any_overflow;
};

struct panfrost_query {
   /* Passthrough from Gallium */
   unsigned type;
   unsigned index;

   /* For computed queries. 64-bit to prevent overflow */
   struct {
      uint64_t start;
      uint64_t end;
   };
   /* GPU 累加的计数（管线统计 ctx->gs_stats、流输出 ctx->so_counters）不在 CPU 上取
    * 快照：Begin / End 由命令流把计数拷进 rsrc（偏移见 gpu_snapshot_offset），读结果
    * 时等 rsrc 写完再读。
    *
    * rsrc 里开始快照的字节偏移（结束快照紧跟其后，长度 gpu_snapshot_size）。0 长度
    * 表示这种查询没有 GPU 快照。 */
   unsigned gpu_snapshot_offset;
   unsigned gpu_snapshot_size;

   /* Memory for the GPU to writeback the value of the query */
   struct pipe_resource *rsrc;

   /* Whether an occlusion query is for a MSAA framebuffer */
   bool msaa;
};

struct panfrost_streamout_target {
   struct pipe_stream_output_target base;
   /* 当前写到的位置（相对 base.buffer_offset 的字节数）只有一份，放在哪里取决于
    * 几何着色器模拟开没开（panfrost_screen::gs_enabled），两份不会同时使用：
    *  - 开着（缺省）：全部流输出经几何链，偏移在 GPU 上的 offset_buf（4 字节），由
    *    pre-GS 推进；SOSetTargets 给显式偏移时 CPU 写它，-1（接着写）保留原值；
    *    DrawAuto 由命令流读它算顶点数（pan_csf.c 的 csf_emit_drawauto_args）；
    *  - 关着（RK_GS=0）：顶点着色器的硬件 XFB 程序写流输出（上游 panfrost 的做法），
    *    偏移是下面的 offset，由 CPU 按绘制的顶点数推进。 */
   uint32_t offset;
   struct pipe_resource *offset_buf;
};

struct panfrost_streamout {
   struct pipe_stream_output_target *targets[PIPE_MAX_SO_BUFFERS];
   unsigned num_targets;
};

struct panfrost_rasterizer;

/* 光栅 CSO（struct panfrost_rasterizer，按架构定义在 pan_cmdstream.h）开头两个
 * 成员的布局，pan_cmdstream.h 有静态断言保证一致。只编一次的 pan_context.c 经它
 * 读写强制采样数，不需要按架构的成员。
 *  - force_samples：强制采样数（D3D11.1 的 ForcedSampleCount），0 = 按目标采样数
 *    光栅化。gallium 的 pipe_rasterizer_state 没有这一项，d3d10umd 建完 CSO 后经
 *    panfrost_rasterizer_set_force_samples 写进来；建 CSO 时为 0。 */
struct panfrost_rasterizer_head {
   struct pipe_rasterizer_state base;
   unsigned force_samples;
};

/* 细分 heap 的诊断登记：开关打开时每批一条。描述符在批内存池里，批次提交时随池
 * 释放，这里另持一份池 BO 的引用，使 flush 交出批次之后仍能读描述符的溢出位。
 * batch_seqnum、draws、patches、bound 与 heap_size 供用量行与原因行用：patches 与
 * bound 是本批细分绘制的补丁总数与累计上界（pan_job.h 的
 * struct panfrost_batch::tess），heap_size 是整块大小。 */
struct pan_tess_heap_diag {
   struct panfrost_bo *bo;
   void *desc;
   uint64_t batch_seqnum;
   unsigned draws;
   unsigned patches;
   uint64_t bound;
   uint32_t heap_size;
};

/* RK_TESS_FACTORS=1 时每笔补丁绘制的一条登记：外壳输出缓冲在批内存池里，同上一条
 * 另持一份池 BO 的引用，flush 交出批次之后仍能读。cpu 是外壳输出缓冲的 CPU 地址，
 * gpu 是它的 GPU 地址（日志用），patches 与 stride 是补丁数与每补丁字节步长。 */
struct pan_tess_factor_diag {
   struct panfrost_bo *bo;
   const void *cpu;
   uint64_t gpu;
   unsigned patches;
   unsigned stride;
};

struct panfrost_context {
   /* Gallium context */
   struct pipe_context base;

   /* Context flags */
   unsigned flags;

   /* Dirty global state */
   enum pan_dirty_3d dirty;

   /* Per shader stage dirty state */
   enum pan_dirty_shader dirty_shader[MESA_SHADER_STAGES];

   /* Unowned pools, so manage yourself. */
   struct panfrost_pool descs, shaders;

   /* Sync obj used to keep track of in-flight jobs. */
#ifdef _WIN32
   /* 提交成功后由 pan_csf.c 写 {fence, 新点值}（= Linux 提交
    * 后 Transfer 到 syncobj）。这条 fence 归本上下文（首次建上下文
    * 时建、panfrost_destroy 毁），**不借 VM 时间线**——同进程每个 cl 命令队列一个
    * 上下文，各自从 VM 时间线取点，值大的先执行就让值小的等待提前满足（与下面
    * barrier_fence 同一条理由） */
   struct pan_wddm_fence fence;
   uint64_t point;
   /* 这条栅栏的句柄持有者：上下文持一个引用，每个快照再持一个；最后一个引用
    * 释放时才销毁同步对象（快照可以比上下文活得久，pan_fence.h 的 holder 注释） */
   struct panfrost_fence_holder *fence_holder;
   /* 排进本上下文的 GPU 等待与信号所用的快照，各持一个引用直到上下文栅栏越过登记的
    * 点（pan_fence_life.h；pan_fence.c 的 panfrost_fence_keep_for_context）。应用一侧
    * 可能在操作执行之前就放掉快照，关掉它的同步对象会让排着的操作失去对象 */
   struct pan_fence_keep fence_keep;
   /* fence_server_sync 排进 GPU 的等待只挡本上下文后面的提交，CPU 路径的命令
    * （clear_buffer 的 CPU 填充、读映射、写映射）不经过它们：这里记下还没到点的
    * (同步对象句柄, 点)，映射入口（pan_resource.c 的 panfrost_ptr_map）在 CPU 上
    * 等完再交映射（pan_server_wait.h 的判定）。refs 与 entries 平行，ADDED 的项占
    * count-1 槽。只在上下文自己的线程上读写：rusticl 每条命令队列一个上下文，
    * fence_server_sync 与命令执行里的映射都在该队列的线程上；D3D 前端不调
    * fence_server_sync，表恒空。不加锁，表空时映射只多一次 count 判断 */
   struct pan_server_wait_table server_wait;
   void *server_wait_refs[PAN_SERVER_WAIT_CAPACITY];
   /* 最近一次 PIPE_MAP_DONTBLOCK 的映射返回 NULL 时的报忙说明（pan_resource_map_fail.h
    * 的 struct pan_map_wait_note，pan_resource.c 的 panfrost_map_would_block 写）。
    * 前端在映射返回 NULL 之后立刻经 panfrost_map_busy_describe 取文字写进"还在画"
    * 行；只在上下文自己的线程上读写（D3D 前端的入口都在设备锁内），不加锁 */
   struct pan_map_wait_note map_busy;
   /* 本上下文最近一次提交在 GPU 上排在它前面的等待（pan_csf.c 的 csf_submit_batch
    * 写）：别的上下文的点数、分页点（0 = 没等）与分页栅栏的快照。报忙说明与读回
    * 等待的诊断行带上，已交出的点不走时看得出是不是排在一个没到点的 GPU 等待后面 */
   uint32_t last_submit_gpu_waits;
   uint64_t last_submit_paging_point;
   struct pan_wddm_fence last_submit_paging_fence;
   /* 上下文时间线屏障专用的 monitored fence（首次屏障时建、
    * panfrost_destroy 毁；不进 VM 时间线——同进程别的上下文也在推 VM fence，
    * 屏障若借它的点会和别人的点乱序）与上一次信号的值 */
   struct pan_wddm_fence barrier_fence;
   uint64_t barrier_value;
   /* D11-OPT-TGVA：平铺资源的 NULL 映射落点。第一次用到时建一块 64 KiB 的
    * 占位分配，panfrost_destroy 放。每上下文一块：设备结构不在本次改动
    * 范围，D3D11 的立即上下文只有一个，效果与每设备一块相同。 */
   struct panfrost_bo *tiled_placeholder;
#else
   uint32_t syncobj;
#endif

   /* Set of 32 batches. When the set is full, the LRU entry (the batch
    * with the smallest seqnum) is flushed to free a slot.
    */
   struct {
      uint64_t seqnum;
      struct panfrost_batch slots[PAN_MAX_BATCHES];

      /** Set of active batches for faster traversal */
      BITSET_DECLARE(active, PAN_MAX_BATCHES);
   } batches;

   /* Map from resources to panfrost_batches */
   struct hash_table *writers;

   /* Bound job batch */
   struct panfrost_batch *batch;

   /* Within a launch_grid call.. */
   const struct pipe_grid_info *compute_grid;

   struct pipe_framebuffer_state pipe_framebuffer;
   struct panfrost_streamout streamout;
   /* 流输出的 GPU 计数（SO_STATISTICS / 溢出谓词）。带流输出的每次几何链绘制由
    * pre-GS 累加；只增不清，查询的 Begin / End 由命令流把它拷进查询的结果缓冲 */
   struct pipe_resource *so_counters;

   /* 管线统计。gs_stats 是 GPU 累加的计数（同 so_counters：只增不清，Begin / End
    * 由命令流拷快照），写者是输入装配统计内核、pre-GS、细分器与细分前缀和（各格与
    * 写者见 pan_tess_stats.h）；pipeline_stats_query 非 NULL 时绘制才记账 */
   struct pipe_resource *gs_stats;
   struct panfrost_query *pipeline_stats_query;

   /* 几何链的 rast 段这一笔不光栅化：RasterizedStream 不在程序写到的流中
    *（pan_gs.c 的 panfrost_gs_rasterized_stream_off）。只在派发 rast 的那一次 IDVS 时
    * 为真，命令流按丢弃光栅化处理（pan_csf.c 的 csf_emit_draw_state） */
   bool gs_rast_discard;

   /* 线框绘制的捕获遍（pan_sidefx.h 的 pan_wireframe_passes）：这一遍仍然执行几何链
    * 与流输出，只丢弃光栅化（panfrost_gs_rasterized_stream_off 返回真），像素由随后
    * 展开成线的光栅遍画 */
   bool wireframe_capture;

   bool active_queries;
   uint64_t prims_generated;
   uint64_t tf_prims_generated;
   uint64_t draw_calls;
   /* 遮挡 / 遮挡谓词查询（可能不在通道上，见下面的 oq） */
   struct panfrost_query *occlusion_query;
   /* 遮挡计数通道的归属（pan_oq_owner.h）：遮挡与管线统计共用一条硬件通道，
    * 两个同时活动时后开始的接管、结束时还给另一方，各记自己拥有的段 */
   struct pan_oq_owner oq;

   /* 正在进行的内部绘制（u_blitter 的清除 / 拷贝）层数。非 0 时
    * 管线统计不记 IA / VS / C，遮挡查询（PS 计数）也不接到这次绘制上。 */
   unsigned internal_draws;

   unsigned drawid;
   unsigned vertex_count;
   unsigned instance_count;
   unsigned offset_start;
   unsigned base_vertex;
   unsigned base_instance;
   unsigned first_vertex; /* index_bias if indexed, else start */
   enum mesa_prim active_prim;

   /* 这一笔经多边形模式几何着色器（pan_polygon_mode_gs.c）把三角形展开成线或点：
    * 片段着色器读的正反面取自原三角形（片元键的 polygon_facing）。深度偏移已在着色器
    * 里加过，光栅化的是线或点，硬件偏移按图元关掉（pan_depth_bias.h）。只在
    * pan_cmdstream.c 的 panfrost_gs_bound_draw 与 panfrost_tess_draw_pass 的光栅遍
    * 期间为真。 */
   bool polygon_mode_gs;

   /* If instancing is enabled, vertex count padded for instance; if
    * it is disabled, just equal to plain vertex count */
   unsigned padded_count;

   struct panfrost_constant_buffer constant_buffer[MESA_SHADER_STAGES];
   struct panfrost_rasterizer *rasterizer;
   /* 当前绑定的光栅 CSO 上的强制采样数（struct panfrost_rasterizer_head），绑定
    * 与写入时更新。绘制时由批次核对：同批遇到不同的值就换批，批次的值填进帧缓冲
    * 描述符的 force_samples（pan_cmdstream.c 的 panfrost_compatible_batch_state、
    * pan_job.c 的 panfrost_batch_to_fb_info）。 */
   unsigned rasterizer_force_samples;
   struct panfrost_vertex_state *vertex;

   struct panfrost_uncompiled_shader *uncompiled[MESA_SHADER_STAGES];
   struct panfrost_compiled_shader *prog[MESA_SHADER_STAGES];

   struct pipe_vertex_buffer vertex_buffers[PIPE_MAX_ATTRIBS];
   uint32_t vb_mask;

   /* Bound CL global buffers */
   struct util_dynarray global_buffers;

   struct pipe_shader_buffer ssbo[MESA_SHADER_STAGES][PIPE_MAX_SHADER_BUFFERS];
   uint32_t ssbo_mask[MESA_SHADER_STAGES];

   struct pipe_image_view images[MESA_SHADER_STAGES][PIPE_MAX_SHADER_IMAGES];
   /* 64 位。32 位装不下槽 32～63：置位写回时高 32 位被丢掉，描述符表也就到不了这些槽。
    * 表长与逐槽测试见 pan_image_slots.h。 */
   uint64_t image_mask[MESA_SHADER_STAGES];

   struct panfrost_sampler_state *samplers[MESA_SHADER_STAGES][PIPE_MAX_SAMPLERS];
   unsigned sampler_count[MESA_SHADER_STAGES];
   uint32_t valid_samplers[MESA_SHADER_STAGES];

   struct panfrost_sampler_view
      *sampler_views[MESA_SHADER_STAGES][PIPE_MAX_SHADER_SAMPLER_VIEWS];
   unsigned sampler_view_count[MESA_SHADER_STAGES];
   struct {
      BITSET_DECLARE(mask, PIPE_MAX_SHADER_SAMPLER_VIEWS);
   } texture_buffer[MESA_SHADER_STAGES];

   struct blitter_context *blitter;

   /* rk3588gpu-win：d3d10umd 的视频处理与 10 位转换保存应用绑定用的另一份快照。只用
    * 它的保存槽与还原入口，不用它绘制；与上面 blitter 的保存槽分开，绘制窗口内
    * 的清除与 blit 不会覆盖它。第一次保存时建（pan_wddm_video.c），销毁上下文时
    * 放。 */
   struct blitter_context *video_saver;

   struct pan_mod_convert_shaders mod_convert_shaders;

   /* resource_copy_region 的计算着色器（pan_resource.c），第一次用到时建，
    * panfrost_destroy 中经 panfrost_resource_context_destroy 删除。
    * copy_buffer_cso 按每个线程拷的单元（16、4、1 字节）分变体，copy_blocks_cso
    * 按块字节数（1、2、3、4、6、8、12、16）分变体；变体的次序由 pan_resource.c
    * 的两张表定，表长与这里的数组长度由静态断言对齐。 */
   void *copy_buffer_cso[PANFROST_COPY_BUFFER_VARIANTS];
   void *copy_blocks_cso[PANFROST_COPY_BLOCKS_VARIANTS];

   struct panfrost_blend_state *blend;

   /* On Valhall, does the current blend state use a blend shader for any
    * output? We need this information in a hot path to decide if
    * per-sample shading should be enabled.
    */
   bool valhall_has_blend_shader;

   /* 视口与裁剪框各 16 组。0 号槽是下面两个单组字段（pan_blit.c 的 blitter 存/取
    * 直接用它们），1～15 号槽在各自的数组里。按槽取用 pan_viewport_state 与
    * pan_scissor_state，存储的排布只在那里解释一次。 */
   struct pipe_viewport_state pipe_viewport;
   struct pipe_scissor_state scissor;
   struct pipe_viewport_state viewports[PIPE_MAX_VIEWPORTS - 1];
   struct pipe_scissor_state scissors[PIPE_MAX_VIEWPORTS - 1];

   /* set_viewport_states / set_scissor_states 记下的活动个数。0 表示从没设过，
    * 绘制时按 0 号槽的一组值算，与只有一组状态时相同。 */
   unsigned viewport_count;
   unsigned scissor_count;
   struct pipe_blend_color blend_color;
   struct panfrost_zsa_state *depth_stencil;
   struct pipe_stencil_ref stencil_ref;
   uint16_t sample_mask;
   unsigned min_samples;

   struct panfrost_query *cond_query;
   bool cond_cond;
   enum pipe_render_cond_flag cond_mode;

   bool is_noop;

   /* Mask of active render targets */
   uint8_t fb_rt_mask;

   int in_sync_fd;
#ifdef _WIN32
   /* Windows 下没有 in_sync_obj：WDDM 没有与 NATIVE_FENCE_FD 对应的对象 */
#else
   uint32_t in_sync_obj;
#endif

   union {
      struct panfrost_csf_context csf;
      struct panfrost_jm_context jm;
   };

   struct {
      struct u_printf_ctx ctx;
      struct panfrost_bo *bo;
   } printf;

   /* 几何着色器各程序读的参数缓冲（poly_vertex_params /
    * poly_geometry_params 的 GPU 地址），sysval PAN_SYSVAL_POLY_*_PARAMS 取这里。
    * 由几何着色器的绘制在派发前填（pan_gs.c） */
   struct {
      uint64_t vertex_params;
      uint64_t geometry_params;
      /* 外壳与域读的参数缓冲（poly_tess_params 的 GPU 地址），
       * 与上面两个同一路（pan_nir_lower_sysvals.c 的 PAN_SYSVAL_POLY_TESS_PARAMS）。
       * 细分的绘制链在派发前填，其余绘制恒为 0 */
      uint64_t tess_params;
      /* 管线统计四个计数器的基址（pre-GS 读改写）。有查询时指向上下文
       * 里的计数缓冲，否则指向本批次 scratch 上的汇点（sysval
       * PAN_SYSVAL_POLY_STAT_QUERY，按 BASE 加 4 × (BASE & 3) 字节） */
      uint64_t stat_query;
   } poly;

   /* 每个补丁的控制点数，pipe 的 set_patch_vertices 记下
    *（对照 asahi 的 agx_set_patch_vertices，agx_state.c，同样只是记在上下文上）。
    * 0 = 非补丁拓扑或非补丁拓扑下没设过；补丁绘制按它算每实例补丁数（pan_tess_plan.h），
    * 越界的取值已被 panfrost_set_patch_vertices 判掉并存 0（pan_tess.c） */
   uint8_t patch_vertices;

   /* 细分 heap。heap 是上下文一块只给 GPU 用的缓冲，细分内核在 GPU 上从它分域点与
    * u32 索引；各批共用，先后由批次的写访问记录串起来（pan_tess.c 的
    * panfrost_tess_batch_heap）。debug 是排障开关 RK_TESS_DEBUG 的位，diag 是开关
    * 打开时登记、flush 交出批次后要读回的各批描述符。 */
   struct {
      struct pipe_resource *heap;
      unsigned debug;
      struct util_dynarray diag;

      /* RK_TESS_FACTORS=1 的取数（缺省关）：每笔直接补丁绘制登记一条
       *（struct pan_tess_factor_diag），持外壳输出缓冲所在池 BO 的引用；flush 交出
       * 批次之后与 heap 诊断同一处（panfrost_tess_heap_diag_check）等 GPU 写完，读每个
       * 补丁的前 6 个 float（外壳写的因子）打进日志，再放引用。取数的读法与判据见
       * rk3588gpu-win/docs/d3d11/tessellation/tess-gs-so/reference.md 的"开关"与"每补丁因子" */
      struct util_dynarray factor_diag;
   } tess;
};

/* 第 slot 组视口与裁剪框的存储位置。0 号槽是上下文里的单组字段（pan_blit.c 的
 * blitter 存/取直接用它们），1～15 号槽在 viewports / scissors 数组里，槽号与存储
 * 位置的换算只在这里解释一次。调用方保证 slot 小于 PAN_MAX_VIEWPORTS。 */
static inline struct pipe_viewport_state *
pan_viewport_state(struct panfrost_context *ctx, unsigned slot)
{
   assert(slot < PAN_MAX_VIEWPORTS);
   return slot ? &ctx->viewports[slot - 1] : &ctx->pipe_viewport;
}

static inline struct pipe_scissor_state *
pan_scissor_state(struct panfrost_context *ctx, unsigned slot)
{
   assert(slot < PAN_MAX_VIEWPORTS);
   return slot ? &ctx->scissors[slot - 1] : &ctx->scissor;
}

/* 片元阶段逐视口裁剪框的一条记录：min_x、min_y、max_x、max_y，四个 32 位整数，
 * 闭区间，16 字节（与 PanVK 的 panvk_viewport_array.h 同格式）。框由
 * panfrost_viewport_slot 按与硬件并集相同的算式算出，写进内存前按 16 位无符号
 * 范围夹一次，与写 SCISSOR_BOX 时相同。 */
#define PAN_FS_VIEWPORT_SCISSOR_ENTRY_SIZE 16

/* 细分 heap 的排障开关位（panfrost_context::tess.debug）：在每次 flush 交出批次
 * 之后等 GPU 用完 heap，读各批描述符：每批写一行用量，并按溢出位写原因。取值与
 * 理由见 rk3588gpu-win/docs/d3d11/tessellation/dispatch-chain/reference.md */
#define PANFROST_TESS_DEBUG_OVERFLOW (1u << 0)

/* 细分 heap 的四个入口（pan_tess.c）。声明放在这里而不引 pan_tess.h：后者带进 nir
 * 的头文件，上下文的建、flush 与销毁用不到那些类型。 */
bool panfrost_tess_enabled(struct pipe_screen *pscreen);
bool panfrost_tess_batch_heap(struct panfrost_batch *batch, uint64_t *desc,
                              uint64_t *base);
void panfrost_tess_context_cleanup(struct panfrost_context *ctx);
void panfrost_tess_heap_diag_check(struct panfrost_context *ctx);

/* 细分链顶点与外壳两段的入口（pan_tess.c）。struct
 * pan_tess_draw_plan / struct pan_tess_chain 定义在 pan_tess_plan.h 与
 * pan_tess_chain.h（pan_tess.h 一族），这里只作指针用。 */
struct pan_tess_draw_plan;
struct pan_tess_chain;

/* 外壳的计算变体（pan_tess.c）：按（外壳，每补丁控制点数）缓存，命中复用、
 * 未命中现编。绘制接线在算计划与派发外壳前调——计划的输出步长取编译时记下的
 * 布局；编译产物是返回值的 variants 里第一个（panfrost_compile_one_variant 只编
 * 一份）。每补丁控制点数越界返回 NULL 并写原因。 */
struct panfrost_uncompiled_shader *
panfrost_tcs_compile(struct panfrost_context *ctx,
                     struct panfrost_uncompiled_shader *hull,
                     uint8_t input_cp_count);

/* 域的硬件变体（pan_tess.c）：变体表按编出的先后追加，键是整份顶点程序键
 *（panfrost_build_vs_key 填，含寄存器另写份的去留）加点模式与像素着色器读不读图元编号，命中
 * 复用、未命中现编；rast 段（csf_launch_tess_rast）把它换进 VERTEX 的程序槽当
 * IDVS 的顶点着色器。点模式由调用方传（取外壳声明的输出拓扑，ds_5_0 只声明域）；
 * fs_reads_primid 取绑定的像素着色器读不读 SV_PrimitiveID，读时这一份多写一条
 * 补丁号的 flat 输出（图元编号的落法见 rk3588gpu-win/docs/d3d11/tessellation/ds-draw/design.md）。
 * 编译产物是返回值的 variants 里第一个，二进制可能为空（域一个输出都没有），
 * 绘制接线按空二进制整笔不画。原型与 panfrost_tcs_compile 同放这里，不引
 * pan_tess.h。 */
struct panfrost_uncompiled_shader *
panfrost_tes_compile(struct panfrost_context *ctx,
                     struct panfrost_uncompiled_shader *domain,
                     bool point_mode, bool fs_reads_primid);

/* 每笔补丁绘制的计划（pan_tess.c）：补丁数、五块缓冲的字节数与三段网格。hull
 * 取绑定的外壳状态，输出控制点数与输出步长取编译外壳的计算变体时记下的那组
 *（调用方先经 panfrost_tcs_compile 取到变体）；vertex_outputs 是软件顶点变体
 * 记下的输出掩码（panfrost_uncompiled_shader::vs_sw_outputs）。status 为
 * PAN_TESS_PLAN_OK 时其余字段已填好；NO_PATCHES 是合法空绘制、不写日志；其余
 * 拒绝已写限频的原因行，且其余字段全为 0。 */
struct pan_tess_draw_plan
panfrost_tess_plan_draw(struct panfrost_context *ctx,
                        struct panfrost_uncompiled_shader *hull,
                        uint64_t vertex_outputs, uint32_t vertex_count,
                        uint32_t instance_count);

/* 顶点与外壳两段的准备：分配五块缓冲、填并上传 poly_vertex_params 与
 * poly_tess_params、把地址记进上下文，返回真后调用方发两个程序的着色器描述符
 * 与常量、再经 pan_csf.h 的 csf_launch_tess_vs_hull 派发两段、csf_launch_tess_rast
 * 派发 rast 段。vs_sw 是顶点着色器接外壳的软件变体（panfrost_gs_compile_vs_sw 按
 * MESA_SHADER_TESS_CTRL 取，可以为 NULL：RK_GS=0 时没有）。hull_cs 是
 * panfrost_tcs_compile 编好的计算变体（计划的输出步长取它），tes_prog 是域那一段的编译产物：没有几何着色器时是 panfrost_tes_compile
 * 编好的硬件变体（rast 段的 IDVS 顶点着色器），后面接几何着色器时是
 * panfrost_tes_compile_sw 编好的软件变体（几何链的第一段）。本函数不碰线程栈，
 * 调用方随后经 pan_csf.c 的 csf_tess_take_stack 取块。decl 的拼法与各段失败的原因见 pan_tess.c。info 与 draw 是
 * 这次绘制的参数：带索引时软件顶点着色器在 GPU 上从应用的索引缓冲取索引。
 *
 * indirect_draw 非 0 时这是一笔间接补丁绘制，值是参数缓冲里这一笔绘制命令的 GPU
 * 地址（VkDraw[Indexed]IndirectCommand 排布）：plan 只取由声明定死的部分（外壳工作
 * 组宽度），补丁数与外壳输出缓冲、坐标分配表、计数、软件顶点输出缓冲由 setup 内核
 * （libpan 的 panlib_tess_setup_indirect）在 GPU 上从细分 heap 分，三段网格写进
 * chain->wg_counts。 */
bool panfrost_tess_chain_vs_hull(struct panfrost_batch *batch,
                                 const struct pan_tess_draw_plan *plan,
                                 struct panfrost_uncompiled_shader *vs,
                                 struct panfrost_compiled_shader *vs_sw,
                                 struct panfrost_uncompiled_shader *hull,
                                 struct panfrost_compiled_shader *hull_cs,
                                 struct panfrost_compiled_shader *tes_prog,
                                 struct panfrost_uncompiled_shader *domain,
                                 const struct pipe_draw_info *info,
                                 const struct pipe_draw_start_count_bias *draw,
                                 uint64_t indirect_draw,
                                 struct pan_tess_chain *chain);

/* Corresponds to the CSO */

struct panfrost_rasterizer;
struct panfrost_gs_programs; /* pan_gs.h */
struct panfrost_tess_programs; /* pan_tess.h */

/* Linked varyings */
struct pan_linkage {
   /* If the upload is owned by the CSO instead
    * of the pool, the referenced BO. Else,
    * NULL. */
   struct panfrost_bo *bo;

   /* Uploaded attribute descriptors */
   uint64_t producer, consumer;

   /* Varyings buffers required */
   uint32_t present;

   /* Per-vertex stride for general varying buffer */
   uint32_t stride;
};

/* System value infrastructure */
#define MAX_SYSVAL_COUNT 32

/* Allow 2D of sysval IDs, while allowing nonparametric sysvals to equal
 * their class for equal comparison */

#define PAN_SYSVAL(type, no)    (((no) << 16) | PAN_SYSVAL_##type)
#define PAN_SYSVAL_TYPE(sysval) ((sysval)&0xffff)
#define PAN_SYSVAL_ID(sysval)   ((sysval) >> 16)

/* Define some common types. We start at one for easy indexing of hash
 * tables internal to the compiler */

enum {
   PAN_SYSVAL_VIEWPORT_SCALE = 1,
   PAN_SYSVAL_VIEWPORT_OFFSET = 2,
   PAN_SYSVAL_TEXTURE_SIZE = 3,
   PAN_SYSVAL_SSBO = 4,
   PAN_SYSVAL_NUM_WORK_GROUPS = 5,
   PAN_SYSVAL_SAMPLER = 7,
   PAN_SYSVAL_LOCAL_GROUP_SIZE = 8,
   PAN_SYSVAL_WORK_DIM = 9,
   PAN_SYSVAL_IMAGE_SIZE = 10,
   PAN_SYSVAL_SAMPLE_POSITIONS = 11,
   PAN_SYSVAL_MULTISAMPLED = 12,
   PAN_SYSVAL_RT_CONVERSION = 13,
   PAN_SYSVAL_VERTEX_INSTANCE_OFFSETS = 14,
   PAN_SYSVAL_DRAWID = 15,
   PAN_SYSVAL_BLEND_CONSTANTS = 16,
   PAN_SYSVAL_XFB = 17,
   PAN_SYSVAL_NUM_VERTICES = 18,
   PAN_SYSVAL_PRINTF_BUFFER = 19,
   /* 采样器视图 <id> 的采样数（nir_texop_texture_samples；d3d10umd 对 Texture2DMS
    * 的 SM 4.1 sampleinfo / samplepos 用它。GL 不会查询：screen 没有开放
    * texture_query_samples） */
   PAN_SYSVAL_TEXTURE_SAMPLES = 20,
   /* 当前几何着色器绘制的 poly_vertex_params / poly_geometry_params 的 GPU 地址
    * （poly 把 GS 拆成的各程序与 VS 软件变体中的 load_vertex_param_buffer_poly /
    * load_geometry_param_buffer_poly 读它）；值取自 panfrost_context::poly */
   PAN_SYSVAL_POLY_VERTEX_PARAMS = 21,
   PAN_SYSVAL_POLY_GEOMETRY_PARAMS = 22,
   /* poly 的 pre-GS 更新的四个管线统计计数器的基址
    * （nir_intrinsic_load_stat_query_address_poly）。id 就是 PIPE_STAT_QUERY_*
    * 枚举值；值取自 panfrost_context::poly.stat_query */
   PAN_SYSVAL_POLY_STAT_QUERY = 23,
   /* 外壳与域读的参数缓冲（poly_tess_params 的 GPU 地址，
    * load_tess_param_buffer_poly：poly 把外壳改写成计算程序、把域改写成顶点程序后
    * 留下的那一条）。与上面 vertex / geometry 两个同一取法，值取
    * panfrost_context::poly.tess_params，细分派发链在派发读它的各段之前填 */
   PAN_SYSVAL_POLY_TESS_PARAMS = 24,
   /* 顶点程序按视口号从批次里的视口数组取一条记录时读的两个值：数组的设备地址与
    * 活动视口个数（pan_viewport_array.h 的格式与取法）。随视口状态失效
    * （pan_helpers.c 的 panfrost_sysval_dirty_flags）。 */
   PAN_SYSVAL_VIEWPORT_ARRAY_ADDR = 25,
   PAN_SYSVAL_VIEWPORT_ARRAY_COUNT = 26,
   /* 片元阶段按视口号从数组取自己的裁剪框时读的两个值：数组的设备地址与槽数。
    * 数组由视口与裁剪框两份状态算出，两者任一变化都失效 */
   PAN_SYSVAL_FS_VIEWPORT_SCISSOR_ADDR = 27,
   PAN_SYSVAL_FS_VIEWPORT_SCISSOR_COUNT = 28,
   /* 写层号的顶点程序把越界的层号换成 0 时比较的上界：本批帧缓冲的层数
    * （panfrost_batch::layer_count）。层数只随帧缓冲变，帧缓冲一变就换新批次，
    * 与 MULTISAMPLED 同属"只随批次变"的一类 */
   PAN_SYSVAL_LAYER_COUNT = 29,
   /* 相对下标的尺寸与采样数查询（txs、query_levels、texture_samples 带
    * nir_tex_src_texture_offset，D3D 的 resinfo、sampleinfo、samplepos 作用于
    * t[r + n]）：本阶段全部采样视图逐槽一条的表，du[0] 是表的设备地址，u[2] 是
    * 表的条数（sampler_view_count，至少 1）。尺寸表每条 16 字节，内容与
    * PAN_SYSVAL_TEXTURE_SIZE 的那一格相同，id 取 PAN_TXS_SYSVAL_ID(0, dim,
    * is_array)；采样数表每条 4 字节，id 为 0。着色器按"基址槽 + 动态偏移"取一条，
    * 越过条数时取 0（没有绑定的资源，resinfo 返回 0）。表放在本批次的内存池里，
    * 随采样视图失效（pan_helpers.c 的 panfrost_sysval_dirty_flags）。 */
   PAN_SYSVAL_TEXTURE_SIZE_TABLE = 30,
   PAN_SYSVAL_TEXTURE_SAMPLES_TABLE = 31,
};

/* 相对下标查询表每条的字节数（PAN_TEXTURE_SIZE_TABLE_ENTRY_SIZE、
 * PAN_TEXTURE_SAMPLES_TABLE_ENTRY_SIZE）与表的填法在 pan_txs_table.h。 */

#define PAN_TXS_SYSVAL_ID(texidx, dim, is_array)                               \
   ((texidx) | ((dim) << 7) | ((is_array) ? (1 << 9) : 0))

#define PAN_SYSVAL_ID_TO_TXS_TEX_IDX(id)  ((id)&0x7f)
#define PAN_SYSVAL_ID_TO_TXS_DIM(id)      (((id) >> 7) & 0x3)
#define PAN_SYSVAL_ID_TO_TXS_IS_ARRAY(id) !!((id) & (1 << 9))

/* Sysvals are always mapped to UBO1 */
#define PAN_UBO_SYSVALS 1

/* 着色器常量数据（nir_opt_large_constants 挪出的大常量表）所在的 UBO。编号排在
 * 应用能绑的 PAN_MAX_CONST_BUFFERS 个槽之后，不会与应用的槽重号；有系统值时它和
 * 应用的 UBO 一样后移一位（pan_nir_lower_sysvals.c 的 remap_load_ubo）。数据接在
 * 程序二进制后面，位置记在 struct panfrost_constant_data。 */
#define PAN_UBO_CONSTANT_DATA PAN_MAX_CONST_BUFFERS

/* 着色器常量数据在程序二进制里的位置（字节），size 为 0 表示没有常量数据。只有
 * gallium panfrost 用，不放进编译器公共的 pan_shader_info：PanVK 的预编译内核把
 * pan_shader_info 按字节存进生成的源码（-Dpan-precomp-dir 给的预生成产物），改
 * 那个结构的布局要重新生成这些产物。 */
struct panfrost_constant_data {
   uint32_t offset;
   uint32_t size;
};

struct panfrost_sysvals {
   /* The mapping of sysvals to uniforms, the count, and the off-by-one inverse */
   unsigned sysvals[MAX_SYSVAL_COUNT];
   unsigned sysval_count;
};

/* On Valhall, the driver gives the hardware a table of resource tables.
 * Resources are addressed as the index of the table together with the index of
 * the resource within the table. For simplicity, we put one type of resource
 * in each table and fix the numbering of the tables.
 *
 * This numbering is arbitrary.
 */
enum panfrost_resource_table {
   PAN_TABLE_UBO = 0,
   PAN_TABLE_ATTRIBUTE,
   PAN_TABLE_ATTRIBUTE_BUFFER,
   PAN_TABLE_SAMPLER,
   PAN_TABLE_TEXTURE,
   PAN_TABLE_IMAGE,
   PAN_TABLE_SSBO,

   PAN_NUM_RESOURCE_TABLES
};

#define RSD_WORDS 16

/* Variants bundle together to form the backing CSO, bundling multiple
 * shaders with varying emulated features baked in
 */
struct panfrost_fs_key {
   /* Number of colour buffers if gl_FragColor is written */
   unsigned nr_cbufs_for_fragcolor;

   /* Midgard shaders that read the tilebuffer must be keyed for
    * non-blendable formats
    */
   enum pipe_format rt_formats[8];

   /* From rasterize state, to lower point sprites */
   uint16_t sprite_coord_enable;

   /* User clip plane lowering */
   uint8_t clip_plane_enable;

   /* 按剔除距离丢弃整个图元的片元时要判的剔除距离个数（0～8，
    * panfrost_fs_cull_distance_count）。不为 0 时片元着色器读剔除距离插值量的固定槽
    *（pan_tess.h 的 PAN_CULL_INSIDE_SLOT0 起），编进 panfrost_nir_lower_fs_cull；为 0 时
    * 一段都不编。 */
   uint8_t cull_distance_count;

   bool line_smooth;

   /* TGSI 来的 FS（tgsi_color1）且绑定的混合态 rt0 读 SRC1 因子
    * （panfrost_blend_reads_src1）：第二个颜色输出 COLOR[1]（FRAG_RESULT_DATA1）
    * 就是 rt0 双源混合的 src1（gallium 约定，同 softpipe / llvmpipe），编译时
    * 降为 DATA0 + dual_source_blend_index = 1（panfrost_nir_lower_tgsi_dual_src）。 */
   bool dual_src_blend;

   /* 强制采样数大于 1 且绑了颜色渲染目标。为真时编译的
    * 变体把写渲染目标用的覆盖掩码设为"非零则全 1"：帧缓冲描述符这时
    * sample_count 为 1、sample_pattern 为 N 采样图样，硬件写单采样目标只看第 0
    * 号采样位，而 D3D 要求任一采样被覆盖就写这个像素。判定见 pan_fs_coverage.h。 */
   bool force_any_sample_coverage;

   /* 这次绘制按多视口的变体编（panfrost_multi_viewport：用到多于一个视口或裁剪框
    * 槽，或者光栅化前的最后一个阶段写视口号）。为真时片元着色器编进"按视口号取
    * 自己的裁剪框、框外丢弃"一段（pan_shader.c 的
    * panfrost_lower_fs_viewport_scissor），视口号占 vary 缓冲的固定槽。为假时
    * 一段都不编，二进制保持不变。 */
   bool multi_viewport;

   /* 光栅化前的最后一个阶段写了占 vary 缓冲固定槽的输出（pan_tess.h 的
    * pan_fs_vs_fixed_varyings）。为真时这个变体不用 LD_VAR_BUF、经描述符读 varying：
    * 顶点程序把普通 varying 排在自己写的固定槽之后，只读普通 varying 的片段着色器
    * 按自己的输入算不出这个偏移。为假时二进制与没有这一位时相同。 */
   bool vs_fixed_varyings;

   /* 这一笔经多边形模式几何着色器画线框，且片段着色器读正反面（SV_IsFrontFace，
    * panfrost_fs_polygon_facing）。为真时片段着色器的正反面改读几何着色器写的原
    * 三角形朝向（pan_gs.h 的 PAN_POLYGON_FACING_SLOT，pan_tess.h 的
    * panfrost_nir_lower_fs_polygon_facing）：
    * 线框画的线按原三角形实心光栅化时的朝向给正反面，硬件对线图元恒给正面
    * （D3D11.3 功能规范 15.12 节）。为假时一条指令都不加。 */
   bool polygon_facing;
};

struct panfrost_vs_key {
   /* We have a special "transform feedback" vertex program derived from a
    * vertex shader. If is_xfb is set on a vertex shader, this is a transform
    * feedback shader, else it is a regular vertex shader. */
   bool is_xfb;

   /* 软件变体（上一阶段的输出写全局缓冲、按计算程序运行，不用 IDVS）。
    * 两个键值互斥：
    * - sw_before_gs：下一阶段是几何着色器（poly_nir_lower_vs_before_gs 之后的
    *   前置 VS），也是域着色器软件变体用的值——两者都是"输出进顶点输出缓冲、
    *   由计算派发运行"的同一形态；
    * - sw_before_tcs：下一阶段是外壳，顶点着色器按控制点写顶点输出缓冲，供外壳的
    *   计算程序读控制点输入。 */
   bool sw_before_gs;
   bool sw_before_tcs;

   /* Bit mask of varyings in the linked FS that use noperspective
    * interpolation, starting at VARYING_SLOT_VAR0 */
   uint32_t noperspective_varyings;

   /* 光栅化变体里删掉的寄存器另写份（位 r = VARYING_SLOT_VAR0 + r）：着色器的
    * register_mirrors 里、片段着色器不读的那几份（panfrost_build_vs_key）。
    * 被读的那份留下，像素着色器的 v<r> 读到上一阶段 o<r> 的系统值分量。不光栅化
    * 的变体（软件变体、流输出程序）不删，下一阶段是外壳或几何着色器，按寄存器
    * 号读控制点输入。 */
   uint32_t mirror_strip;

   /* 这次绘制按多视口的变体编（panfrost_multi_viewport）。为真且这个
    * 顶点程序没写视口号（SV_ViewportArrayIndex）时，编译时补一条常量 0 的输出，
    * 视口号占 vary 缓冲的固定槽，片元阶段的逐视口裁剪按 0 号槽判。为假时一条
    * 指令都不加。 */
   bool multi_viewport;

   /* 绑定的片段着色器读层号（SV_RenderTargetArrayIndex，panfrost_fs_reads_layer）。
    * 为真时这个顶点程序把层号的原值另写一份到 vary 缓冲的固定槽
    *（pan_tess.h 的 PAN_LAYER_COPY_SLOT，没写层号时写 0），片段着色器读这一份：越界的
    * 层号画到第 0 层，片段着色器仍要读到原值。为假时一条指令都不加。 */
   bool fs_reads_layer;
};

struct panfrost_shader_key {
   union {
      struct panfrost_vs_key vs;
      struct panfrost_fs_key fs;
   };
};

struct panfrost_compiled_shader {
   /* Respectively, shader binary and Renderer State Descriptor */
   struct panfrost_pool_ref bin, state;

   /* For fragment shaders, a prepared (but not uploaded RSD) */
   uint32_t partial_rsd[RSD_WORDS];

   struct pan_shader_info info;
   struct panfrost_sysvals sysvals;
   struct panfrost_constant_data constant_data;

   struct pan_earlyzs_lut earlyzs;

   /* Linked varyings, for non-separable programs */
   struct pan_linkage linkage;

   struct pipe_stream_output_info stream_output;

   struct panfrost_shader_key key;

   /* Mask of state that dirties the sysvals */
   unsigned dirty_3d, dirty_shader;
};

/* Shader CSO */
struct panfrost_uncompiled_shader {
   /* NIR for the shader. For graphics, this will be non-NULL even for
    * TGSI. For compute, this will be NULL after the shader is compiled,
    * as we don't need any compute variants.
    */
   const nir_shader *nir;

   /* A SHA1 of the serialized NIR for the disk cache. */
   unsigned char nir_sha1[SHA1_DIGEST_LENGTH];

   /* Stream output information */
   struct pipe_stream_output_info stream_output;

   /** Lock for the variants array */
   simple_mtx_t lock;

   /* Array of panfrost_compiled_shader */
   struct util_dynarray variants;

   /* Compiled transform feedback program, if one is required */
   struct panfrost_compiled_shader *xfb;

   /* 顶点着色器的两份软件变体（GS 默认打开，v10+；RK_GS=0 时没有）：vs_sw 接几何链
    *（键 panfrost_vs_key::sw_before_gs，建 CSO 时编），vs_sw_tcs 给外壳供控制点（键
    * sw_before_tcs，第一次细分绘制时编）。两份都从 vs_sw_nir 克隆编出，NIR 相同、只差
    * 键，各占一个槽，同一个顶点着色器先接细分、再接几何着色器时互不替换。
    * GS 的 CSO 上是 poly 拆出的各程序（pan_gs.h），其余阶段为 NULL */
   struct panfrost_compiled_shader *vs_sw;
   struct panfrost_compiled_shader *vs_sw_tcs;
   struct panfrost_gs_programs *gs;

   /* 按输入图元缓存的内部直通几何着色器（写外部内存的顶点或域着色器、域字节码建的
    * 只做流输出的对象，见 pan_gs.c 的 pan_gs_passthrough_get）。挂在本 CSO 的
    * ralloc 树上，第一次需要时建，随本 CSO 释放；其余 CSO 为 NULL */
   struct pan_gs_passthrough_cache *passthrough_gs;

   /* 软件变体的源 NIR：建 CSO 时在 pan_postprocess_nir 之前克隆，已做过
    * poly_nir_lower_vs_before_gs 与取顶点的降低（pan_gs.c 的 panfrost_gs_vs_sw_nir），
    * 挂在本 CSO 下随它释放。位置必须是裁剪空间的原值：后处理里的视口变换、点大小
    * 转 16 位与 noperspective 输出乘 w 只属于硬件变体，软件变体写进顶点输出缓冲的
    * 值由后面的阶段（外壳、几何链）再读。两份软件变体都从这里克隆，不从 nir（已
    * 后处理）重做。 */
   nir_shader *vs_sw_nir;

   /* 外壳 / 域状态的声明与编译产物（编译推迟到首次绘制时按各自的键做），
    * 见 pan_tess.h；其余阶段与几何着色器的 gs 一样为 NULL */
   struct panfrost_tess_programs *tess;

   /* VS 软件变体按这组输出写顶点输出缓冲（poly_nir_lower_vs_before_gs
    * 取的 outputs_written，取自 vs_sw_nir，两份软件变体同值），绘制时原样填进
    * poly_vertex_params.outputs，GS 与外壳按它找输入 */
   uint64_t vs_sw_outputs;

   /* D3D11 的 RasterizedStream（CreateGeometryShaderWithStreamOutput11_1
    * 的声明：0..3 = 这条流送去光栅化，0xFFFFFFFF = D3D11_SO_NO_RASTERIZED_STREAM，
    * 都不光栅化）。gallium 的 pipe_shader_state 没有这个字段，d3d10umd 在建完 GS
    * 状态后经 panfrost_gs_set_rasterized_stream 记上（pan_gs.c），绘制时填进顶点
    * 参数缓冲的保留字（poly_vertex_params::_pad），多流的 rast 程序从那里读、只留
    * 这条流的顶点（其余把位置置成 NaN；~0u 与任何流号都不等，全部丢掉）。单流
    * （只有流 0）的 rast 程序没有这条读（poly 只在多流下发），这个值用不上。
    * 缺省 0 = 光栅化流 0（D3D10 的唯一写法）。只对带代码的 GS 有意义。 */
   unsigned rasterized_stream;

   /* On fragments shaders, bit mask of varyings using noprespective
    * interpolation, starting at VARYING_SLOT_VAR0 */
   uint32_t noperspective_varyings;

   /* 阶段之间按寄存器号对接（D3D11 功能规范 4.4.3：o<r> 总是进 v<r>）。
    * register_mirrors：顶点、几何与域着色器上，前端把寄存器 r 的系统值分量
    * （位置、裁剪距离等）另写了一份到 VARYING_SLOT_VAR0 + r（d3d10umd 的
    * ShaderTGSI.c output_mirror_value），位 r 置 1；由前端经
    * panfrost_shader_set_register_mirrors 记上，缺省 0（全部留下）。
    * generic_inputs_read：片段着色器读的通用输入 VAR0..VAR31（位 r）。两者
    * 在 panfrost_build_vs_key 里配成 panfrost_vs_key::mirror_strip。 */
   uint32_t register_mirrors;
   uint32_t generic_inputs_read;

   /* If gl_FragColor was lowered, we need to optimize the stores later */
   bool fragcolor_lowered;

   /* TGSI 来的 FS 且写了 COLOR[1]（FRAG_RESULT_DATA1）；只有这种
    * FS 才按混合态取 dual_src_blend 变体 */
   bool tgsi_color1;

   /* rk3588gpu-win：这个着色器有没有写外部内存的指令（图像与着色器缓冲的存储、
    * 原子、追加与消耗计数器；局部与共享内存不算）。顶点阶段按它选路：有则改走
    * 几何链，让软件顶点着色器写（pan_gs.c），硬件顶点着色器没有图像写。按指令
    * 扫描，不能用 nir_shader_info::writes_memory：带流输出的着色器它也为真，
    * 而流输出的写是 panfrost 自己加的。建 CSO 时算一次 */
   bool writes_external_memory;

   /* 建状态时是否从 TGSI 翻来（cso->type == PIPE_SHADER_IR_TGSI）。接外壳的那份
    * 软件变体在绘制时才编（panfrost_gs_compile_vs_sw），输入类型的改型只对 TGSI
    * 来的 VS 做，建时的取值记在这里给绘制时用。 */
   bool from_tgsi;
};

/* 光栅化前的最后一个阶段：绑了几何着色器时取几何着色器，否则绑了域着色器时取域
 * 着色器，再否则取顶点着色器。驱动临时换进几何槽的内部直通几何着色器（域带流输出、
 * 顶点着色器写外部内存时）也按几何槽算：它把前一阶段的输出原样搬过去。 */
static inline const struct panfrost_uncompiled_shader *
panfrost_last_vertex_stage(const struct panfrost_context *ctx)
{
   const struct panfrost_uncompiled_shader *so =
      ctx->uncompiled[MESA_SHADER_GEOMETRY];

   if (!so)
      so = ctx->uncompiled[MESA_SHADER_TESS_EVAL];
   if (!so)
      so = ctx->uncompiled[MESA_SHADER_VERTEX];

   return so && so->nir ? so : NULL;
}

/* 光栅化前的最后一个阶段的输出掩码（CSO 的 NIR 的 outputs_written），没有时为 0。
 * 片元键的 vs_fixed_varyings 按它取（pan_tess.h 的 pan_fs_vs_fixed_varyings）。 */
static inline uint64_t
panfrost_last_vertex_stage_outputs(const struct panfrost_context *ctx)
{
   const struct panfrost_uncompiled_shader *so = panfrost_last_vertex_stage(ctx);

   return so ? so->nir->info.outputs_written : 0;
}

/* 光栅化前的最后一个阶段写不写视口号（SV_ViewportArrayIndex）。 */
static inline bool
panfrost_last_vertex_stage_writes_viewport(const struct panfrost_context *ctx)
{
   const struct panfrost_uncompiled_shader *so = panfrost_last_vertex_stage(ctx);

   return so && (so->nir->info.outputs_written & VARYING_BIT_VIEWPORT);
}

/* 片段着色器按插值后的裁剪距离丢弃片元的半空间（片元键的 clip_plane_enable，
 * pan_shader.c 用 nir_lower_clip_fs 编进去；Mali 没有裁剪距离的硬件裁剪）。
 *
 * rast_enable 是光栅状态的 clip_plane_enable，written 是光栅化前最后一个阶段写的
 * 裁剪距离个数（nir 的 clip_distance_array_size）。规则与 gallium 的 draw 模块
 *（draw_cliptest_tmp.h、draw_llvm.c）相同：光栅状态打开了半空间时只按打开的位裁；
 * 一位都没打开而着色器写了裁剪距离时，写了的全部参与裁剪。后一条是 D3D10 起的规则：
 * 着色器声明的 SV_ClipDistance 都生效，D3D10/11 的光栅状态没有打开位，d3d10umd 填 0。
 * GL 经 st/mesa 按打开位给出（panfrost 不报 clip_planes，st 把用户裁剪面降成顶点着色器
 * 的裁剪距离写，关掉的位由 nir_lower_clip_disable 写 0），D3D9 按 D3DRS_CLIPPLANEENABLE
 * 给出，两者都走第一条。
 *
 * 不读没写的裁剪距离：写了的片元一侧才读，读到的槽在顶点程序的固定槽里，片段着色器
 * 因此不用 LD_VAR_BUF，经描述符按顶点程序的掩码读普通 varying，两侧对齐。 */
static inline unsigned
pan_fs_clip_plane_enable(unsigned rast_enable, unsigned written)
{
   if (rast_enable)
      return rast_enable;

   return BITFIELD_MASK(MIN2(written, PIPE_MAX_CLIP_PLANES));
}

static inline unsigned
panfrost_fs_clip_plane_enable(const struct panfrost_context *ctx)
{
   const struct pipe_rasterizer_state *rast = (const void *)ctx->rasterizer;
   const struct panfrost_uncompiled_shader *so = panfrost_last_vertex_stage(ctx);

   if (!rast)
      return 0;

   return pan_fs_clip_plane_enable(rast->clip_plane_enable,
                                   so ? so->nir->info.clip_distance_array_size
                                      : 0);
}

/* 要判的剔除距离个数（SV_CullDistance）。clip 与 cull 是光栅化前的最后一个阶段的
 * clip_distance_array_size 与 cull_distance_array_size（gallium 的合并编号：裁剪距离
 * 在前、剔除距离接在后，两者合计至多 8 个分量，D3D11_CLIP_OR_CULL_DISTANCE_COUNT）；
 * 超出 8 个分量的部分不算。光栅化的程序按它写剔除距离的插值量（pan_tess.h 的
 * panfrost_nir_store_cull_inside），片元键的 cull_distance_count 也取它，两侧同时多出
 * 或都没有插值量的固定槽。剔除距离与光栅状态无关：D3D 没有打开位，声明了就生效
 *（D3D11.3 功能规范第 24.2 节）。 */
static inline unsigned
pan_cull_inside_count(unsigned clip, unsigned cull)
{
   return clip >= PIPE_MAX_CLIP_PLANES ? 0 : MIN2(cull, PIPE_MAX_CLIP_PLANES - clip);
}

static inline unsigned
panfrost_fs_cull_distance_count(const struct panfrost_context *ctx)
{
   const struct panfrost_uncompiled_shader *so = panfrost_last_vertex_stage(ctx);

   return so ? pan_cull_inside_count(so->nir->info.clip_distance_array_size,
                                     so->nir->info.cull_distance_array_size)
             : 0;
}

/* 片段着色器读不读层号（SV_RenderTargetArrayIndex）。按 CSO 的 NIR 判断：层号读在编
 * 变体时才改写（pan_tess.h 的 panfrost_nir_lower_fs_layer_input）。光栅化前的最后一个
 * 阶段（顶点着色器、几何链的 rast 段、域的硬件变体）按它取键的 fs_reads_layer。 */
static inline bool
panfrost_fs_reads_layer(const struct panfrost_uncompiled_shader *fs)
{
   return fs && fs->nir && (fs->nir->info.inputs_read & VARYING_BIT_LAYER);
}

/* 片段着色器读正反面（系统值 SV_IsFrontFace）。多边形模式几何着色器按它决定写不写
 * 原三角形的朝向（panfrost_polygon_mode_key 的 facing）。 */
static inline bool
panfrost_fs_reads_front_face(const struct panfrost_uncompiled_shader *fs)
{
   return fs && fs->nir &&
          BITSET_TEST(fs->nir->info.system_values_read, SYSTEM_VALUE_FRONT_FACE);
}

/* 片元键的 polygon_facing：这一笔经多边形模式几何着色器，且片段着色器读正反面 */
static inline bool
panfrost_fs_polygon_facing(const struct panfrost_context *ctx,
                           const struct panfrost_uncompiled_shader *fs)
{
   return ctx->polygon_mode_gs && panfrost_fs_reads_front_face(fs);
}

/* 光栅化前最后一个阶段的顶点程序键里随绑定的片段着色器与视口个数变化的三项：片段
 * 着色器的 noperspective 输入掩码（编译时内联进 load_noperspective_varyings_pan，两侧
 * 按同一个掩码乘除 w）、多视口变体、片段着色器读层号时写层号副本。普通顶点着色器
 *（panfrost_build_vs_key）与域的硬件变体（pan_tess.c 的 panfrost_tes_compile）都经这里
 * 填，两处不再各抄一份字段。其余各项不动，调用方先把键清零。 */
static inline void
panfrost_vs_key_link(struct panfrost_vs_key *key,
                     uint32_t noperspective_varyings, bool multi_viewport,
                     bool fs_reads_layer)
{
   key->noperspective_varyings = noperspective_varyings;
   key->multi_viewport = multi_viewport;
   key->fs_reads_layer = fs_reads_layer;
}

/* 光栅化前最后一个阶段 producer 的寄存器另写份里，片段着色器 fs 不读的那几份
 *（panfrost_vs_key::mirror_strip）。没有绑定片段着色器时都不读。 */
static inline uint32_t
panfrost_vs_key_mirror_strip(const struct panfrost_uncompiled_shader *producer,
                             const struct panfrost_uncompiled_shader *fs)
{
   if (!producer)
      return 0;
   return producer->register_mirrors & ~(fs ? fs->generic_inputs_read : 0u);
}

/* 寄存器另写份的掩码：位 r 表示这个着色器把寄存器 r 的系统值分量另写到了
 * VARYING_SLOT_VAR0 + r（d3d10umd 的翻译，panfrost_uncompiled_shader::register_mirrors）。
 *  - panfrost_create_shader_state_mirrored：前端（d3d10umd 的 Shader.cpp）建顶点、几何或
 *    域着色器的 CSO 用的私有入口，掩码在预编之前记上，预编的变体（顶点着色器与几何
 *    着色器的 rast 程序）按它取另写份的去留，与绘制时的键相同（pan_shader.c）。其余
 *    阶段返回 NULL 并写原因；几何着色器模拟关着时几何着色器返回 NULL。
 *  - panfrost_shader_set_register_mirrors：给已经建好的 CSO 补记（前端的流输出对象
 *    一路）；预编的变体不变。 */
void *panfrost_create_shader_state_mirrored(struct pipe_context *pctx,
                                            mesa_shader_stage stage,
                                            const struct pipe_shader_state *cso,
                                            uint32_t register_mirrors);
void panfrost_shader_set_register_mirrors(struct panfrost_uncompiled_shader *so,
                                          uint32_t mask);
/* 几何着色器一侧的实现（pan_gs.c）：同 create_gs_state，rast 程序预编前记上掩码 */
void *panfrost_gs_create_state_mirrored(struct pipe_context *pctx,
                                        const struct pipe_shader_state *cso,
                                        uint32_t register_mirrors);

/* 这次绘制按多视口还是单视口的着色器变体编（pan_viewport_array.h 的
 * pan_viewport_multi_variant）：视口与裁剪框两套状态里设过的槽多于一个，或者光栅化
 * 前的最后一个阶段写视口号。只有一个槽、也没有阶段写视口号时，硬件的裁剪框并集
 * 就是那一个槽的框，视口变换也只读 0 号槽，顶点与片元两个阶段都不多走一步。 */
static inline bool
panfrost_multi_viewport(const struct panfrost_context *ctx)
{
   return pan_viewport_multi_variant(
      pan_viewport_array_slot_count(ctx->viewport_count, ctx->scissor_count),
      panfrost_last_vertex_stage_writes_viewport(ctx));
}

/* The binary artefacts of compiling a shader. This differs from
 * panfrost_compiled_shader, which adds extra metadata beyond compiling but
 * throws away information not needed after the initial compile.
 *
 * This structure is serialized for the shader disk cache.
 */
struct panfrost_shader_binary {
   /* Collected information about the compiled shader */
   struct pan_shader_info info;
   struct panfrost_sysvals sysvals;
   struct panfrost_constant_data constant_data;

   /* The binary itself */
   struct util_dynarray binary;
};

void
panfrost_disk_cache_store(struct disk_cache *cache,
                          const struct panfrost_uncompiled_shader *uncompiled,
                          const struct panfrost_shader_key *key,
                          const struct panfrost_shader_binary *binary);

bool panfrost_disk_cache_retrieve(
   struct disk_cache *cache,
   const struct panfrost_uncompiled_shader *uncompiled,
   const struct panfrost_shader_key *key,
   struct panfrost_shader_binary *binary);

void panfrost_disk_cache_init(struct panfrost_screen *screen);

/* 打开盘上缓存的入口 panfrost_screen_open_disk_cache 声明在 pan_public.h：
 * 调它的是驱动以外的前端与 pipe-loader。 */

/* 运行时着色器缓存（WDDM 2.2）的钩子与纯逻辑在 pan_shader_cache.h。这里只放
 * 与屏、编译结果有关的入口。 */

void panfrost_screen_set_shader_cache_hooks(
   struct pipe_screen *pscreen, void *context,
   bool (*get)(void *context, const uint8_t *key, size_t key_len, void **data,
               size_t *size),
   bool (*put)(void *context, const uint8_t *key, size_t key_len,
               const void *data, size_t size));

bool panfrost_screen_get_shader_cache_hooks(
   struct pipe_screen *pscreen, struct panfrost_shader_cache_hooks *out);

/* 编译结果的序列化，盘上缓存与运行时缓存共用。反序列化在值的长度不够或字段
 * 越界时返回 false，binary 保持调用方给的样子。 */
struct blob;

void panfrost_shader_cache_serialize(const struct panfrost_shader_binary *binary,
                                     struct blob *blob);

bool panfrost_shader_cache_deserialize(const void *data, size_t size,
                                       struct panfrost_shader_binary *binary);

/* 取与存：钩子非空时走运行时缓存，否则走盘上缓存（本构建没有打开盘上缓存，
 * 等于不缓存）。 */
void panfrost_shader_cache_store(
   struct pipe_screen *pscreen,
   const struct panfrost_uncompiled_shader *uncompiled,
   const struct panfrost_shader_key *key,
   const struct panfrost_shader_binary *binary);

bool panfrost_shader_cache_retrieve(
   struct pipe_screen *pscreen,
   const struct panfrost_uncompiled_shader *uncompiled,
   const struct panfrost_shader_key *key,
   struct panfrost_shader_binary *binary);

bool panfrost_nir_remove_fragcolor_stores(nir_shader *s, unsigned nr_cbufs);

bool panfrost_nir_lower_sysvals(nir_shader *s, unsigned arch,
                                struct panfrost_sysvals *sysvals);

/* 写视口号的光栅化顶点程序分两步降（pan_nir_lower_sysvals.c）：先降除视口变换
 * 两条读（load_viewport_scale/offset）以外的全部系统值；编译器把这两条换成按视口号
 * 取数组之后（pan_nir_lower_viewport_index），再在同一张表上补降剩下的。补降不改
 * UBO 编号，表里已有的项不变 */
bool panfrost_nir_lower_sysvals_keep_viewport(nir_shader *s, unsigned arch,
                                              struct panfrost_sysvals *sysvals);
bool panfrost_nir_lower_sysvals_late(nir_shader *s, unsigned arch,
                                     struct panfrost_sysvals *sysvals);

/* 写视口号的光栅化顶点程序的整套系统值降低（pan_shader.c）：上面两步之间插入编译器的
 * pan_nir_lower_viewport_index。返回视口变换是否已降为按视口号从数组取；表里放不下
 * 数组的两项时返回 false，整组按 0 号视口降并写一行原因。panfrost_shader_compile 的顶点
 * 分支与单测走同一个入口。 */
bool panfrost_nir_lower_vs_viewport_sysvals(nir_shader *s, unsigned arch,
                                            struct panfrost_sysvals *sysvals);

/* 系统值 sysval 在表里的格号：已有就返回原格，没有就在表尾加一格。表满时返回
 * UINT_MAX，表不变 */
unsigned panfrost_sysval_slot(struct panfrost_sysvals *sysvals,
                              unsigned sysval);

/* poly 留下的内部指令的驱动侧降低（poly_nir_lower_sysvals、
 * 只读汇点、provoking_last、rasterization_stream、ro_to_rw_poly）。几何着色器的
 * 各段与外壳、域两个阶段改写后都调它；定义在 pan_nir_lower_sysvals.c */
void panfrost_nir_lower_poly_intrinsics(nir_shader *s);

bool panfrost_nir_lower_res_indices(nir_shader *shader,
                                    struct pan_compile_inputs *inputs);

/* 着色器常量数据（pan_nir_lower_constant_data.c）：建状态时在 pan_preprocess_nir
 * 之前挪大常量表、之后把剩下的读换成 PAN_UBO_CONSTANT_DATA 上的 load_ubo；编译出
 * 二进制后把常量数据接在程序后面，位置填进 *out。has_sysvals 与
 * panfrost_emit_const_buf 判系统值 UBO 的口径相同（系统值个数不为 0）；info 是
 * 编译器填好的着色器信息，按其中的 UBO 个数判断这份程序有没有读常量数据。 */
bool panfrost_nir_move_large_constants(nir_shader *nir);
bool panfrost_nir_lower_load_constant(nir_shader *nir);
void panfrost_place_constant_data(const nir_shader *nir, bool has_sysvals,
                                  const struct pan_shader_info *info,
                                  struct util_dynarray *binary,
                                  struct panfrost_constant_data *out);

/* 把 TGSI 来的 VS 输入降为无类型读（LD_ATTR.auto），见 pan_shader.c */
bool panfrost_nir_retype_tgsi_vs_inputs(nir_shader *nir);

/* TGSI 交来的着色器转 NIR（建状态的三个入口都用它）。与 tgsi_to_nir 相同，另把
 * TGSI_PROPERTY_NUM_CULLDIST_ENABLED 声明的剔除距离带进 NIR（cull_distance_array_size
 * 与 CLIP_DIST0/1 的剔除分量），见 pan_shader.c。 */
struct tgsi_token;
nir_shader *panfrost_tgsi_to_nir(const struct tgsi_token *tokens,
                                 struct pipe_screen *screen);


/* 双源混合（TGSI FS 的 COLOR[1] 当 rt0 的 src1），见 pan_shader.c */
bool panfrost_nir_lower_tgsi_dual_src(nir_shader *nir);
bool panfrost_blend_reads_src1(const struct pipe_blend_state *b);

/* TGSI 的 pipe_stream_output_info → nir->xfb_info（步长上限 2048 字节）；
 * 硬件 XFB 程序（只在几何着色器模拟关着时编）在 pan_postprocess_nir 之前另克隆一份
 * 先降成 store_global。见 pan_shader.c */
bool panfrost_nir_xfb_from_stream_output(nir_shader *nir,
                                         const struct pipe_stream_output_info *so);
nir_shader *panfrost_nir_clone_for_xfb(const nir_shader *nir, void *mem_ctx,
                                       unsigned arch);

bool panfrost_nir_lower_pls(nir_shader *shader,
                            struct panfrost_screen *screen);

/** (Vertex buffer index, divisor) tuple that will become an Attribute Buffer
 * Descriptor at draw-time on Midgard
 */
struct pan_vertex_buffer {
   unsigned vbi;
   unsigned divisor;
};

unsigned pan_assign_vertex_buffer(struct pan_vertex_buffer *buffers,
                                  unsigned *nr_bufs, unsigned vbi,
                                  unsigned divisor);

struct panfrost_zsa_state;
struct panfrost_sampler_state;
struct panfrost_sampler_view;
struct panfrost_vertex_state;

static inline struct panfrost_context *
pan_context(struct pipe_context *pcontext)
{
   return (struct panfrost_context *)pcontext;
}

static inline struct panfrost_streamout_target *
pan_so_target(struct pipe_stream_output_target *target)
{
   return (struct panfrost_streamout_target *)target;
}

struct pipe_context *panfrost_create_context(struct pipe_screen *screen,
                                             void *priv, unsigned flags);

bool panfrost_writes_point_size(struct panfrost_context *ctx);

struct pan_ptr panfrost_vertex_tiler_job(struct panfrost_context *ctx,
                                         bool is_tiler);

void panfrost_flush(struct pipe_context *pipe, struct pipe_fence_handle **fence,
                    unsigned flags);

bool panfrost_render_condition_check(struct panfrost_context *ctx);

void panfrost_update_shader_variant(struct panfrost_context *ctx,
                                    mesa_shader_stage type);

void panfrost_analyze_sysvals(struct panfrost_compiled_shader *ss);
/* analyze 用的系统值脏标志查表（pan_helpers.c），单测也调 */
bool panfrost_sysval_dirty_flags(unsigned sysval, unsigned *dirty_3d,
                                 unsigned *dirty_shader);

uint64_t
panfrost_get_index_buffer(struct panfrost_batch *batch,
                          const struct pipe_draw_info *info,
                          const struct pipe_draw_start_count_bias *draw);

uint64_t
panfrost_get_index_buffer_bounded(struct panfrost_batch *batch,
                                  const struct pipe_draw_info *info,
                                  const struct pipe_draw_start_count_bias *draw,
                                  unsigned *min_index, unsigned *max_index);

/* Instancing */

uint64_t panfrost_vertex_buffer_address(struct panfrost_context *ctx,
                                        unsigned i);

void panfrost_shader_context_init(struct pipe_context *pctx);

/* pan_shader.c 中的编译辅助函数，几何着色器（pan_gs.c）编各程序时复用 */
struct util_debug_callback;
struct panfrost_uncompiled_shader *panfrost_alloc_shader(const nir_shader *nir);
void panfrost_shader_get(struct pipe_screen *pscreen,
                         struct panfrost_pool *shader_pool,
                         struct panfrost_pool *desc_pool,
                         struct panfrost_uncompiled_shader *uncompiled,
                         struct util_debug_callback *dbg,
                         struct panfrost_compiled_shader *state,
                         unsigned req_local_mem);
struct panfrost_compiled_shader *
panfrost_new_variant_locked(struct panfrost_context *ctx,
                            struct panfrost_uncompiled_shader *uncompiled,
                            struct panfrost_shader_key *key);
void panfrost_delete_shader_state(struct pipe_context *pctx, void *so);

/* 按当前绑定的片段着色器与视口状态填顶点程序键（pan_shader.c，经
 * panfrost_vs_key_link）。片段着色器必须已绑定。 */
void panfrost_build_vs_key(struct panfrost_context *ctx,
                           struct panfrost_vs_key *key,
                           struct panfrost_uncompiled_shader *uncompiled);

/* 几何着色器（pan_gs.c）。GS 默认打开（v10+），RK_GS=0 时不挂 create / bind / delete。
 * 不带 GS 的邻接图元绑内部直通几何着色器，经几何链丢掉邻接顶点后仍然画（选路见
 * pan_sidefx.h 的 pan_draw_gs_route）；RK_GS=0 时没有几何链，这类绘制不画并写原因
 *（pan_cmdstream.c 的 panfrost_draw_vbo）。
 *
 * panfrost_gs_compile_vs_sw 取顶点着色器的一份软件变体：next_stage 为
 * MESA_SHADER_GEOMETRY 时取接几何链的那一份（槽 vs_sw，键 sw_before_gs），为
 * MESA_SHADER_TESS_CTRL 时取给外壳供控制点的那一份（槽 vs_sw_tcs，键
 * sw_before_tcs）。两份从建 CSO 时保存的同一份未后处理的 NIR（vs_sw_nir）各自克隆
 * 编出，各占一个槽，互不替换；已编过时直接返回。没有保存的 NIR（RK_GS=0 或不是顶点
 * 着色器）或下一阶段是别的阶段时返回 NULL 并写原因。 */
void panfrost_gs_context_init(struct pipe_context *pctx);
struct panfrost_compiled_shader *
panfrost_gs_compile_vs_sw(struct panfrost_context *ctx,
                          struct panfrost_uncompiled_shader *so,
                          mesa_shader_stage next_stage);

/* 带几何着色器的一次绘制怎么派发（pan_gs.c 算并上传参数，pan_cmdstream.c 的
 * panfrost_gs_dispatch_chain 照着发命令）。程序为 NULL 的那一级不派发。数量是 CPU 上的
 * 上界：带图元重启时实际数量由 GPU 上的展开与 setup 内核写进参数缓冲。 */
struct panfrost_gs_plan {
   unsigned serial;      /* 第几次带 GS 的绘制（日志） */
   unsigned gs_serial;   /* 几何着色器的序号（同建成日志） */

   /* 输入。直接绘制时 count/start/index_bias 是原始绘制的值；数量在 GPU 内存里时
    *（dynamic）这几项与下面的 vs_count、prims、instances 都是 0 或 1，不参与派发 */
   enum mesa_prim draw_mode; /* 绘制的拓扑 */
   enum mesa_prim in_mode;   /* 几何链的输入拓扑：展开图元重启时是分解后的列表拓扑 */
   unsigned start, count;
   unsigned instances, start_instance;
   unsigned index_size;      /* 0 = 非索引 */
   int index_bias;
   unsigned vs_count;        /* VS 软件变体的派发数（每实例），展开时是上界 */
   unsigned prims;           /* 每实例的输入图元数，展开时是上界 */
   uint64_t input_primitives; /* 图元数 × 实例数：count 缓冲的项数（与 poly 同公式） */
   uint32_t so_used;         /* 流输出声明用到的缓冲槽位图（0 = 不带流输出） */
   uint32_t so_bound;        /* 其中绑着目标的槽；其余按已满的缓冲处理 */
   bool rast_stream_off;     /* RasterizedStream 不在程序写到的流中，rast 段不光栅化 */

   /* 带索引：应用的索引缓冲（或用户索引），GPU 取索引。ib_gpu 是起始索引处的地址，
    * ib_range_el 是从那里起的可用项数（plan_upload 填） */
   struct pipe_resource *ib_resource;
   const void *ib_user;
   uint64_t ib_gpu;
   unsigned ib_range_el;

   /* 数量在 GPU 内存里（dynamic）：间接绘制（参数缓冲里的绘制命令）与细分接几何
    * 着色器（细分前缀和写的输出绘制参数）。CPU 不知道顶点数、图元数与实例数：
    * setup 内核从 unroll_in_draw 读命令，从本批的细分 heap（unroll_heap_desc 指的
    * poly_heap，GPU 端分配）分各块缓冲、改写两份参数缓冲，并写软件顶点段与几何段的
    * 工作组数（unroll_wg 处的两份 VkDispatchIndirectCommand，各级按它派发）。
    * vertex_base_word / instance_word 是命令里起始顶点（带索引时是基准顶点）与起始
    * 实例那两个字的序号，-1 表示命令里没有（细分输入）。 */
   bool dynamic;
   int vertex_base_word, instance_word;

   /* 图元重启在 GPU 上展开（pan_sidefx.h 的 pan_gs_input_assembly）。直接绘制时本笔
    * 的四块缓冲由展开内核与 setup 内核在每批 heap 的 unroll_heap 一段里分
    *（unroll_heap_desc 是这一段的 poly_heap 描述符，大小按 CPU 的上界）；间接绘制时
    * 从细分 heap 分。unroll_in_draw / unroll_out_draw 是展开内核读写的绘制命令，
    * unroll_wg 是 setup 内核写的两份工作组数（直接绘制时不读，派发按 CPU 的上界）。
    * setup 内核在 restart 或 dynamic 时派发（pan_csf.c 的 csf_gs_setup）。 */
   bool restart;
   uint32_t restart_index;
   uint64_t unroll_bytes;
   uint64_t unroll_heap, unroll_heap_desc;
   uint32_t unroll_heap_size;
   uint64_t unroll_in_draw, unroll_out_draw, unroll_wg;

   /* setup 内核要的几何着色器信息（poly_gs_info 的三项） */
   unsigned gs_shape, gs_max_indices;
   bool gs_prefix_sum;

   /* 各级程序 */
   struct panfrost_compiled_shader *vs_sw;  /* NULL：VS 没有输出（empty_vs） */
   struct panfrost_compiled_shader *pre_gs; /* NULL：RK_GS_DEBUG 关掉了 */
   struct panfrost_compiled_shader *main;   /* NULL：静态拓扑，主 GS 是空的 */
   struct panfrost_compiled_shader *count_shader; /* NULL：输出数量固定，或流输出没人读计数 */
   struct panfrost_compiled_shader *rast;
   unsigned main_groups, main_wg_size;      /* 主 GS 工作组数 / 每组线程数 */
   unsigned count_groups, count_wg_size;    /* count 着色器：同主 GS 的网格（图元，实例） */
   unsigned prefix_sum_words;               /* 前缀和的工作组数（= count_words）；0 = 不派发 */

   /* rast 绘制：模式 / 索引宽度 / 图元重启来自 poly_gs_info，数量 CPU 算（上界） */
   struct pipe_draw_info rast_info;
   unsigned rast_count, rast_instances;
   uint64_t draw_params;  /* poly_geometry_params.draw 的 GPU 地址；0 = 用上面两个数直接画 */
   uint64_t index_buffer;
   unsigned index_buffer_size;

   /* 每批 heap 上的分配与参数缓冲。atomic_bytes 是主 GS → rast 的原子返回值
    * 转交区大小（dynamic 时由 GPU 决定，CPU 上为 0）；atomic_results 是直接绘制
    * 转交区的 GPU 地址，仅用于诊断。 */
   uint64_t outputs;      /* poly_vertex_params.outputs */
   uint64_t vb_bytes, ib_bytes, count_bytes, heap_bytes;
   uint64_t atomic_bytes, atomic_results;
   uint64_t vertex_out, vertex_params, geometry_params;

   /* 输入是细分输出（panfrost_gs_input 的 from_tess）：索引是细分器写在 heap 里的
    * u32 索引，域软件变体按调用号自己取（index_size 为 0）。 */
   bool from_tess;
};

bool panfrost_gs_draw_supported(struct panfrost_context *ctx,
                                const struct pipe_draw_info *info,
                                unsigned count);

/* 两个 GPU 计数缓冲（pan_gs.c）：流输出计数（panfrost_so_counters，pre-GS 累加）与
 * 管线统计计数（panfrost_gs_stats，pre-GS、细分器与前缀和累加）。缓冲随上下文建
 * 一次、只增不清，查询的 Begin / End 由命令流拷快照。分配失败返回 false：绘制一方跳过
 * 整次绘制，查询一方按 0 记。 */
bool pan_gs_ensure_so_counters(struct panfrost_context *ctx);
bool pan_gs_ensure_stats(struct panfrost_context *ctx);
/* 几何链一笔绘制的输入。三种来源：
 *  - 直接绘制：draw 非空，数量在 CPU 上（带图元重启时由 GPU 展开，CPU 给上界）；
 *  - 间接绘制：indirect_draw 是参数缓冲里这一笔命令的 GPU 地址
 *    （VkDraw[Indexed]IndirectCommand 排布，DrawAuto 的命令由命令流算好写在批内存池
 *    里），draw 为空；
 *  - 细分输出：from_tess 为真，indirect_draw 是细分前缀和写的输出绘制参数（u32
 *    索引数、实例数 1、首个索引），tess_prim 是细分输出的图元，tess_outputs 是域软件
 *    变体写进顶点输出缓冲的输出掩码。
 * 后两种的数量在 GPU 内存里，计划按 dynamic 填（见 panfrost_gs_plan）。 */
struct panfrost_gs_input {
   const struct pipe_draw_start_count_bias *draw;
   uint64_t indirect_draw;
   bool from_tess;
   enum mesa_prim tess_prim;
   uint64_t tess_outputs;
};

bool panfrost_gs_plan_init(struct panfrost_context *ctx,
                           const struct pipe_draw_info *info,
                           const struct panfrost_gs_input *in,
                           struct panfrost_gs_plan *plan);

/* 几何着色器声明的输入图元（`nir->info.gs.input_primitive`）与细分输出的图元是否
 * 相符（`pan_tess_chain.h` 的 `pan_tess_gs_input_matches`）。两边的取值在 CPU 上都
 * 已定，接细分的绘制在派发细分链之前判一次：不符时整笔不画并写原因（两个图元、
 * 头 4 次之后每 1024 次）。 */
bool panfrost_gs_tess_input_agrees(struct panfrost_context *ctx,
                                   const struct pipe_draw_info *info,
                                   unsigned count,
                                   enum mesa_prim tess_output);

/* 域着色器直接写流输出（几何槽里是由 ds_5_0 字节码建的流输出对象）：取这个对象按
 * 细分输出的图元建的内部直通几何着色器（带对象的流输出声明与 RasterizedStream），
 * 调用方在这一笔里把它换进几何槽，之后的计划与派发链与应用的几何着色器相同
 *（pre-GS 在 GPU 上截断并推进偏移，rast 段写流输出）。编不出来时写原因并返回 NULL，
 * 调用方整笔不画。 */
struct panfrost_uncompiled_shader *
panfrost_gs_tess_passthrough(struct panfrost_context *ctx,
                             enum mesa_prim in_prim);

/* 域着色器写外部内存（应用没有几何着色器）：按细分输出的图元给域建一份内部直通
 * 几何着色器，进两遍之前绑进几何槽。域的输出原样搬成几何着色器的输出，域的软件
 * 变体作几何链第一步，写每个域点一次。缓存在域 CSO 上（流输出对象那一份在对象
 * 自己的 CSO 上）。编不出来时写原因并返回 NULL，调用方整笔不画。 */
struct panfrost_uncompiled_shader *
panfrost_gs_tess_domain_passthrough(struct panfrost_context *ctx,
                                    enum mesa_prim in_prim);

/* RasterizedStream（几何槽 CSO 上的 rasterized_stream）不在程序写到的流中时为真：
 * 这一笔按丢弃光栅化处理，流输出照写（D3D11 功能规范 14.3 节）。几何槽为空时为假。 */
bool panfrost_gs_rasterized_stream_off(const struct panfrost_context *ctx);

bool panfrost_gs_heap_fits(struct panfrost_batch *batch, uint64_t bytes);
bool panfrost_gs_plan_upload(struct panfrost_batch *batch,
                             struct panfrost_gs_plan *plan);
void panfrost_gs_log_draw(struct panfrost_batch *batch,
                          const struct panfrost_gs_plan *plan);

static inline void
panfrost_dirty_state_all(struct panfrost_context *ctx)
{
   ctx->dirty = ~0;

   for (unsigned i = 0; i < MESA_SHADER_STAGES; ++i)
      ctx->dirty_shader[i] = ~0;
}

static inline void
panfrost_clean_state_3d(struct panfrost_context *ctx)
{
   ctx->dirty = 0;

   for (unsigned i = 0; i < MESA_SHADER_STAGES; ++i) {
      if (i != MESA_SHADER_COMPUTE)
         ctx->dirty_shader[i] = 0;
   }
}

/* 当前占着遮挡计数通道的查询（遮挡 / 谓词，或管线统计）；没有活动查询时
 * NULL。两个查询同时活动时只有一个在通道上，见 pan_oq_owner.h。 */
static inline struct panfrost_query *
panfrost_oq_query(struct panfrost_context *ctx)
{
   if (!pan_oq_owner_active(&ctx->oq))
      return NULL;
   return pan_oq_owner_is_stats(&ctx->oq) ? ctx->pipeline_stats_query
                                          : ctx->occlusion_query;
}

static inline bool
panfrost_occlusion_query_active(struct panfrost_context *ctx)
{
   /* 内部绘制（u_blitter 的清除 / 拷贝）不能把 PS 采样数记进
    * 管线统计（PS 借遮挡计数通道），所以内部绘制期间当作没有查询。 */
   return panfrost_oq_query(ctx) && ctx->active_queries &&
          !ctx->internal_draws;
}

/* 包住 panfrost 里调 util_blitter_* 的地方，让 panfrost_draw_vbo
 * 认出这些内部绘制（不计入管线统计的 IA / VS / C，也不接遮挡查询）。 */
static inline void
panfrost_internal_draw_begin(struct panfrost_context *ctx)
{
   ctx->internal_draws++;
   /* 让这次绘制按"没有遮挡查询"重新发一遍依赖它的状态（early-Z / RSD） */
   ctx->dirty |= PAN_DIRTY_OQ;
}

static inline void
panfrost_internal_draw_end(struct panfrost_context *ctx)
{
   assert(ctx->internal_draws > 0);
   ctx->internal_draws--;
   /* 下一次应用绘制要把查询重新接上 */
   ctx->dirty |= PAN_DIRTY_OQ;
}

/* 占着遮挡计数通道的查询要不要把通过的采样数记下来（而不只是判
 * 有没有通过）。遮挡计数查询与管线统计都要记：Mali 上能拿到"通过深度/模板的采样数"
 * 的只有这条通道，管线统计的 PSInvocations 借它当最接近的值（见 pan_context.c 的
 * get_query_result） */
static inline bool
panfrost_occlusion_query_counts(struct panfrost_context *ctx)
{
   struct panfrost_query *q = panfrost_oq_query(ctx);

   return panfrost_occlusion_query_active(ctx) &&
          (q->type == PIPE_QUERY_OCCLUSION_COUNTER ||
           q->type == PIPE_QUERY_PIPELINE_STATISTICS);
}

void panfrost_set_batch_masks_blend(struct panfrost_batch *batch);

void panfrost_set_batch_masks_zs(struct panfrost_batch *batch);

void panfrost_track_image_access(struct panfrost_batch *batch,
                                 mesa_shader_stage stage,
                                 struct pipe_image_view *image);

void panfrost_context_reinit(struct panfrost_context *ctx);

/* 本上下文的一次提交（或计算派发）失败，工作没有交到 GPU。置
 * csf.submit_failed 并写一行原因（同一上下文只写第一次）。之后建的 fence 带
 * error 标记，等待返回 false；rusticl 因此把事件置 CL_OUT_OF_RESOURCES，不读回
 * 从未写入的输出缓冲。标记由下一份快照带走时清掉（pan_fence.c），重建上下文
 * 不清它。 */
void panfrost_context_note_failed_submit(struct panfrost_context *ctx,
                                         const char *what);

/* 把 D3D11.1 的 ForcedSampleCount 写进光栅 CSO（struct panfrost_rasterizer_head）。
 * 入口给 d3d10umd 用（前端 Rasterizer.cpp 在 D3D10UMD_HAVE_PANFROST_OFFER 下按
 * extern "C" 声明）：建完 CSO 后对每个变体调一次，之后绑定该状态时
 * panfrost_bind_rasterizer_state 取值，绘制时进批次。只收功能规范 3.5.6.1 节的
 * 合法值 0、1、4、8、16，其余值（含 2）按 0 写并写一行原因；前端在建状态时已拒绝
 * 这些值。 */
void panfrost_rasterizer_set_force_samples(struct pipe_context *pctx,
                                           struct panfrost_rasterizer *rast,
                                           unsigned force_samples);

#ifdef _WIN32
/* 组级失败（规则见 pan_sync_account.h 文件头注）：先销毁组（组号清零），再由 CPU 把
 * 上下文栅栏推到 ctx->point、extra 不为空时把它推到 extra_point，记上下文失败并置未知
 * 复位（来源 "group-stopped"）。调用方随后重建（panfrost_context_reinit）。用于本上下文
 * 已交出的作业没有确切的完成标志、或 CPU 等它超时的场合（fence_server_signal 与提交
 * 收尾）。销毁组是否一定返回见定义处的限制。 */
void panfrost_context_fail_group(struct panfrost_context *ctx, const char *why,
                                 const struct pan_wddm_fence *extra,
                                 uint64_t extra_point);

/* 等上下文 fence 到当前点（abs ns，OS_TIMEOUT_INFINITE = 无限）；
 * 返回码 0 / -ENODEV（设备丢失）/ -ETIMEDOUT / -ENOMEM / -1（pan_wddm_fence.h 约定） */
int panfrost_wait_context_fence(struct panfrost_context *ctx,
                                uint64_t abs_timeout_ns);

/* 驱动等本上下文已经交到 GPU 的工作（建上下文时的 init 批、拆上下文之前的在途
 * 批）。返回码同上；与上一个函数的区别只在不看 csf.submit_failed，只看栅栏读数
 * （pan_fence_wait.h 的 pan_context_fence_waiter）。标记照旧由下一份快照带走 */
int panfrost_wait_context_submitted(struct panfrost_context *ctx,
                                    uint64_t abs_timeout_ns);

/* 该 pipe 上下文提交所用的 D3D 运行时上下文 HANDLE（前端 d3d10umd
 * 填 DXGIDDICB_PRESENT.hContext 用）。没有就返回 NULL：非 CSF 架构、组未建 / 已
 * 丢失（group_handle 0）、dev 不是回调传输建的。 */
void *panfrost_wddm_context_runtime_hcontext(struct pipe_context *pctx);

/* 该 pipe 上下文最近一次复位状态的来源（英文短串，例如 "read-back-refused"、
 * "kernel-device-removed"），前端在 get_device_reset_status 回非零之后调，用来
 * 写清设备移除的真实来源。*last_submit_failure 写最近一次提交失败的原因（没有
 * 时为 NULL）。非 CSF 架构或从没置过复位状态时返回 NULL。 */
const char *
panfrost_wddm_context_reset_source(struct pipe_context *pctx,
                                   const char **last_submit_failure);

/* D11-OPT-TGVA：平铺资源的一次块级页表更新。前端（Tiled.cpp）把每个块的
 * 地址段换算好，这里按 128 项分块、排在渲染上下文之后执行。
 *
 * `va` 是绝对 GPU 地址，`size` 是段长（4 KiB 对齐），`alloc_size` 为 0 表示与
 * `size` 相同、否则是重复映射的分配范围；`alloc_offset` 是分配内偏移。
 * `mapped` 为假时映到本上下文的 64 KiB 占位分配。
 *
 * `no_overwrite` 对应 D3D 的 NO_OVERWRITE：为真时不先提交待执行批次。
 * 返回 0 时 `*out_done` 是已经处理到的栅栏点，下一批的信号值从它加一。 */
struct panfrost_tile_va_op {
   uint64_t va;
   uint64_t size;
   uint64_t alloc_size;
   uint64_t alloc_offset;
   uint32_t mapped;
};

int panfrost_wddm_tile_update_va(struct pipe_context *pctx,
                                 struct pipe_resource *tiled_res,
                                 struct pipe_resource *pool_res,
                                 const struct panfrost_tile_va_op *ops,
                                 uint32_t op_count, bool no_overwrite,
                                 uint64_t *out_done);

/* 销毁平铺资源前的空闲等待：提交待执行批次，等本上下文栅栏、VM 时间线与
 * 分页队列都到点。之后调用方才可以放掉预留段。 */
int panfrost_wddm_tile_wait_idle(struct pipe_context *pctx);

/* 平铺资源身份分配的预留段长（panfrost 布局字节数向上取整到 64 KiB）。预留
 * 长度只由 panfrost_resource_create_gpu_va 定，前端建立占位覆盖与核对布局都取
 * 这个值。 */
uint64_t panfrost_wddm_tile_reservation_size(struct pipe_resource *tiled_res);
#endif

#endif
