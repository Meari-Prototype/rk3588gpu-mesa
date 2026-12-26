/*
 * Copyright © 2024 Collabora Ltd.
 * Copyright © 2025 Arm Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_CMD_BUFFER_H
#define PANVK_CMD_BUFFER_H

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

#include <stddef.h>
#include <stdint.h>

#include "genxml/cs_builder.h"

#include "poly/geometry.h"

#include "panvk_cond_render.h"
#include "panvk_cmd_desc_state.h"
#include "panvk_cmd_dispatch.h"
#include "panvk_cmd_draw.h"
#include "panvk_cmd_gs_params.h"
#include "panvk_cmd_push_constant.h"
#include "panvk_instance.h"
#include "panvk_istat.h"
#include "panvk_polygon_mode_gs.h"
#include "panvk_queue.h"
#include "panvk_tess_dump.h"
#include "panvk_va_budget.h"

#include "vk_command_buffer.h"
#include "vk_synchronization.h"

#include "util/list.h"
#include "util/perf/u_trace.h"

struct panvk_sync_scope {
   VkPipelineStageFlags2 stages;
   VkAccessFlags2 access;
};

/* rk3588gpu-win：顶点缓冲槽的上限。v9 起（Valhall）顶点属性与顶点缓冲都按资源表
 * 的描述符索引，D3D12 要求 32 个输入槽（D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT），
 * gallium panfrost 对 arch >= 9 同样报 32 个顶点输入（pan_screen.c 的
 * max_inputs）；v9 以前保持 16。panvk_cmd_draw.h 与 csf/panvk_cmd_buffer.h 各定义
 * 一次，两处必须相同。 */
#if PAN_ARCH >= 9
#define MAX_VBS 32
#else
#define MAX_VBS 16
#endif
#define MAX_RTS 8
#define MAX_LAYERS_PER_TILER_DESC 8

struct panvk_cs_sync32 {
   uint32_t seqno;
   uint32_t error;
};

struct panvk_cs_sync64 {
   uint64_t seqno;
   uint32_t error;
   uint32_t pad;
};

struct panvk_cs_desc_ringbuf {
   uint64_t syncobj;
   uint64_t ptr;
   uint32_t pos;
   uint32_t pad;
};

enum panvk_incremental_rendering_pass {
   PANVK_IR_FIRST_PASS,
   PANVK_IR_MIDDLE_PASS,
   PANVK_IR_LAST_PASS,
   PANVK_IR_PASS_COUNT
};

static inline uint32_t
get_tiler_oom_handler_idx(bool has_zs_ext, uint32_t rt_count)
{
   assert(rt_count >= 1 && rt_count <= MAX_RTS);
   uint32_t idx = has_zs_ext * MAX_RTS + (rt_count - 1);
   assert(idx < 2 * MAX_RTS);
   return idx;
}

static inline uint32_t
get_fbd_size(bool has_zs_ext, uint32_t rt_count)
{
   assert(rt_count >= 1 && rt_count <= MAX_RTS);
   uint32_t fbd_size = pan_size(FRAMEBUFFER);
   if (has_zs_ext)
      fbd_size += pan_size(ZS_CRC_EXTENSION);
   fbd_size += pan_size(RENDER_TARGET) * rt_count;
   return fbd_size;
}

/* 片元子队列的 FBD_POINTER 是帧缓冲描述符地址与指针标记（Framebuffer Pointer 的
 * Type、ZS CRC Extension present、Render target count 三项，占低 6 位）之和，取值
 * 与 pan_emit_fbd 的返回值相同。命令流以描述符为基址读写之前减去它，交给
 * RUN_FRAGMENT 时再加上：读写地址不依赖硬件是否忽略地址的低位。做法同上游
 * panvk_vX_cmd_draw.c 的 setup_tiler_oom_ctx 与 panvk_vX_exception_handler.c 的
 * generate_tiler_oom_handler（fb_tag）。 */
static inline uint32_t
panvk_fbd_pointer_tag(bool has_zs_ext, uint32_t rt_count)
{
   struct mali_framebuffer_pointer_packed tag;

   pan_pack(&tag, FRAMEBUFFER_POINTER, cfg) {
      cfg.zs_crc_extension_present = has_zs_ext;
      cfg.render_target_count = rt_count;
   }

   return tag.opaque[0];
}

/* 帧缓冲描述符里 Tiler（平铺器描述符地址）一项的字节偏移，与 genxml 的
 * Framebuffer Parameters 中 Tiler 的 start="14:0" 相同。 */
#define PANVK_FBD_TILER_OFFSET (14 * 4)

/* 帧缓冲描述符里含 First provoking vertex 的一个字的字节偏移（genxml 的
 * start="11:14"）。首发顶点在录制时还不确定的通道，这一位在运行期补到普通描述符
 * 上（fn_set_fbds_provoking_vertex，或并发使用的命令缓冲在复制描述符时补），
 * 增量渲染用的描述符不补，所以这个字从本层的普通描述符取。 */
#define PANVK_FBD_PROVOKING_VERTEX_WORD_OFFSET (11 * 4)

/* 选分块层级掩码时给"每层的分块指针表"的预算（字节，按 pan_desc.c 的
 * pan_calc_bins_pointer_size 的口径，即 v12 之前每个分块 8 字节）。
 *
 * 硬件在一个平铺器描述符第一次分块时，为它管的全部层一次分出分块指针表：一段
 * 连续的空间，不跨堆块。因此"描述符的层数 × 每层的表"要放得进一个堆块去掉 64
 * 字节块头之后的空间；放不进时这个描述符建不起多边形列表，堆被取到上限、增量
 * 渲染每轮都回到原处，提交超时。v12 之前硬件的表按每个分块 16 字节计才与实测
 * 相符，是算式的 2 倍。
 *
 * 依据是开发板（Mali-G610，v10，堆块 2 MiB）上无附件多层通道的实测，无参考：
 * genxml 与上游都没有写这两条。有效瓦片 32×32、每层一个全屏三角形时：
 *   - 16384×16384（算式每层 174784 字节）：5 层通过，6 层失败。按 16 字节算，
 *     5 层 1747840 ≤ 2097088，6 层 2097408 > 2097088，只超出 320 字节。
 *   - 8 层：2048×2048（算式每层 43712 字节）通过，8 层共 699392 ≤ 2097088；
 *     4096×4096（174784 字节）失败，8 层共 2796544 > 2097088。
 *   - 256 层（32 个描述符，各 8 层）：1024×1024 每个描述符 175104 字节，一块
 *     放 11 个，堆增长到 3 块；2048×2048 每个描述符 699392 字节，一块只放得下
 *     2 个（3 个 2098176 > 2097088），堆增长到 16 块。实测正是 3 块与 16 块。
 * 这些读数只定出"表的大小与一块可用空间之比"：读成"每个分块 8 字节、一块里
 * 只有一半可以放表"时各组的推算完全相同，现有读数不能区分两种读法。两种读法
 * 给出的预算是同一个式子。
 * 上游按整个堆块给一层的表做预算，不计层数也不计 2 倍
 * （panvk_vX_cmd_draw.c 的 get_tiler_desc）。
 *
 * layers_in_td 是一个描述符管的层数（至多 MAX_LAYERS_PER_TILER_DESC）。v12 起
 * 算式已按每个分块 16 字节，不再乘 2。v11 没有实测，按 v10 取。 */
static inline uint32_t
panvk_csf_tiler_bin_ptr_budget(uint32_t chunk_size, uint32_t layers_in_td)
{
   /* 堆块以 64 字节的块头开始。 */
   const uint32_t usable = chunk_size - 64;
   const uint32_t hw_bytes_per_calc_byte = PAN_ARCH >= 12 ? 1 : 2;

   assert(layers_in_td >= 1 && layers_in_td <= MAX_LAYERS_PER_TILER_DESC);
   return usable / (layers_in_td * hw_bytes_per_calc_byte);
}

/* 每个 tiler OOM 异常处理程序占的字节数。各变体按这个大小排列，程序之后填 NOP，
 * 片元子队列按整格执行。取值同上游 panvk_vX_exception_handler.c 的
 * TILER_OOM_HANDLER_MAX_SIZE，带命令流追踪的变体也放得下。 */
#define PANVK_TILER_OOM_HANDLER_MAX_SIZE 2048

/* 512k of render descriptors that can be used when
 * VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT is set on the command buffer. */
#define RENDER_DESC_RINGBUF_SIZE (512 * 1024)

/* Helper defines to get specific fields in the tiler_oom_ctx. */
#define TILER_OOM_CTX_FIELD_OFFSET(_name)                                      \
   offsetof(struct panvk_cs_subqueue_context, tiler_oom_ctx._name)

struct panvk_cs_timestamp_query {
   struct cs_single_link_list_node node;
   uint64_t reports;
   uint64_t avail;
};

struct panvk_cs_occlusion_query {
   struct cs_single_link_list_node node;
   uint64_t syncobj;
};

/* rk3588gpu-win：渲染通道内结束的管线统计查询要在片元作业之后置可用位。每个
 * 结果一个节点（多视图时一条查询占视图数个结果），链头在子队列上下文的
 * render.stats_chain。链在子队列上下文里而不在命令缓冲的状态里，是因为次级命令
 * 缓冲可能在自己的记录里结束查询、由主命令缓冲的 EndRendering 收尾。
 */
struct panvk_cs_stats_query {
   struct cs_single_link_list_node node;
   uint64_t syncobj;
   /* rk3588gpu-win：节点已挂进 render.stats_chain。同一次级命令缓冲在同一渲染
    * 通道里执行两次时，挂链前查这个标志，已挂就跳过，只置一次可用位。消费时清 0。 */
   uint32_t linked;
};

struct panvk_cs_subqueue_context {
   uint64_t syncobjs;
#if PAN_ARCH == 10
   /* must follow syncobjs immediately for cs_load_to */
   uint32_t iter_sb;
#else
   uint32_t pad;
#endif
   uint32_t last_error;
   uint64_t reg_dump_addr;
   struct {
      struct panvk_cs_desc_ringbuf desc_ringbuf;
      uint64_t tiler_heap;
      uint64_t geom_buf;
      struct cs_single_link_list oq_chain;
      /* 需要在当前渲染通道之后置可用位的统计查询结果。 */
      struct cs_single_link_list stats_chain;
      /* Timestamp queries that need to happen after the current rp. */
      struct cs_single_link_list ts_chain;
      struct cs_single_link_list ts_done_chain;
      /* 当前渲染通道的分层信息，只在顶点与 tiler 子队列的上下文里有效。主命令缓冲
       * 建 tiler 描述符时写；继承渲染通道、却不知道帧缓冲层数的次级命令缓冲（继承
       * 信息不带帧缓冲，或动态渲染的继承）在运行期读，按它循环 tiler 描述符。
       *   td_count：tiler 描述符个数；
       *   last_td_fullscreen_flags：最后一个描述符上全屏绘制（RUN_FULLSCREEN）用的
       *   图元标志，View mask 只含这个描述符实际有的层。
       * 两个字连着放，主命令缓冲一次存两个字。 */
      struct {
         uint32_t td_count;
         uint32_t last_td_fullscreen_flags;
      } layered;
   } render;
   struct {
      uint32_t counter;
      /* Base pointer to regular FBD for layer 0 */
      uint64_t layer_fbd_ptr;
      /* Pointer to scratch FBD used in the event of IR */
      uint64_t ir_scratch_fbd_ptr;
      /* 三轮增量渲染各自的帧缓冲描述符数组的地址（不带指针标记）。每个数组与普通
       * 描述符数组同样排列：每个启用的层一份完整的描述符（帧缓冲、深度模板扩展、
       * 各渲染目标），由 get_fb_descs 在录制时生成。做法同上游
       * panvk_vX_cmd_draw.c 的 get_fb_descs 与 tiler_oom_ctx.ir_descs。 */
      uint64_t ir_descs[PANVK_IR_PASS_COUNT];
      uint32_t td_count;
      /* 描述符数组里的层数：多视图时是启用的视图个数，不是最高视图号加一。 */
      uint32_t layer_count;
      /* 增量渲染的诊断记录（PANVK_DEBUG=tiler_oom_diag，布局见
       * panvk_tiler_oom_diag.h，64 轮的环）。只在片元子队列的上下文里有效；开关
       * 关闭时五项都是 0，处理程序与发片元作业的命令流不读写它们。五项合计 32 字节，
       * 与改成环之前相同：其后 debug、cond_render_flag、poly_heap_* 的偏移由普通命令流
       * 按 offsetof 读，不许变（下面的 static_assert）。
       *   diag_slots_left：到回绕还剩几格，处理程序每记一轮减一，为 0 时下一轮写回
       *   diag_base；
       *   diag_seq：下一轮的轮序号（从 1 起，单调递增）；
       *   diag_next：下一轮记录的地址；
       *   diag_release：本轮第二段（交还之前的完成块指针）的写入位置，处理程序
       *   入口写；时间戳按它的负偏移写（PANVK_TILER_OOM_DIAG_REL）；
       *   diag_base：诊断缓冲的起点（环的第 0 格；通道末尾小环在它之后固定偏移）。 */
      uint32_t diag_slots_left;
      uint32_t diag_seq;
      uint64_t diag_next;
      uint64_t diag_release;
      uint64_t diag_base;
   } tiler_oom_ctx;
   struct {
      struct {
         uint64_t cs;
      } tracebuf;
   } debug;
   /* 条件渲染的执行标志：1 表示作业执行，0 表示跳过。继承谓词的次级命令缓冲在
    * 自己的每次发作业之前读这一格；主命令缓冲在 CmdExecuteCommands 里按自己的
    * 谓词把它写进共享的子队列上下文，次级命令缓冲的记录里只有读取。 */
   uint32_t cond_render_flag;

   /* rk3588gpu-win：本队列的 poly heap 两个地址。state 是队列一侧的
    * struct poly_heap 描述符（base/bottom/size），buffer 是 64 MiB 堆本体的起点。
    * 每条 GPU 队列各持一块堆（csf/panvk_vX_gpu_queue.c 建队列时分配、拆队列时
    * 释放），两个地址写进该队列每条子队列的上下文；命令流在执行时用
    * cs_load64 到 cs_subqueue_ctx_reg 的偏移取值，录制期不再写死任何一条队列的
    * 堆地址。堆描述符单元（各命令缓冲自己的 struct poly_heap，内核读的那个）
    * 的 base 字段由清零命令流从 buffer 补写。 */
   uint64_t poly_heap_state;
   uint64_t poly_heap_buffer;
} __attribute__((aligned(64)));

/* 两个堆地址按 8 字节对齐、排在条件渲染标志之后，执行期的取值命令流按字段偏移
 * 装载。整体 64 字节对齐是子队列上下文的既有要求。 */
static_assert(offsetof(struct panvk_cs_subqueue_context, poly_heap_state) %
                 sizeof(uint64_t) == 0,
              "poly_heap_state must be 8-byte aligned");
static_assert(offsetof(struct panvk_cs_subqueue_context, poly_heap_buffer) %
                 sizeof(uint64_t) == 0,
              "poly_heap_buffer must be 8-byte aligned");
static_assert(offsetof(struct panvk_cs_subqueue_context, poly_heap_state) >
                 offsetof(struct panvk_cs_subqueue_context, cond_render_flag),
              "poly heap addresses must follow cond_render_flag");
static_assert(sizeof(struct panvk_cs_subqueue_context) % 64 == 0,
              "subqueue context must stay 64-byte aligned");
/* tiler_oom_ctx 的诊断字段改成环时总大小不变（ISS-VK-CMD-GFX-T560）：其后各字段的
 * 偏移与整个结构的大小锁在改之前的值上，不带诊断的普通命令流逐字节不变。 */
static_assert(offsetof(struct panvk_cs_subqueue_context, tiler_oom_ctx.diag_base) +
                 sizeof(uint64_t) ==
              offsetof(struct panvk_cs_subqueue_context, debug),
              "the tiler OOM diag fields must end where debug starts");
static_assert(offsetof(struct panvk_cs_subqueue_context, debug) == 0xe0,
              "debug must stay at +0xe0");
static_assert(offsetof(struct panvk_cs_subqueue_context, cond_render_flag) == 0xe8,
              "cond_render_flag must stay at +0xe8");
static_assert(offsetof(struct panvk_cs_subqueue_context, poly_heap_state) == 0xf0 &&
                 offsetof(struct panvk_cs_subqueue_context, poly_heap_buffer) == 0xf8,
              "poly_heap_state / poly_heap_buffer must stay at +0xf0 / +0xf8");
static_assert(sizeof(struct panvk_cs_subqueue_context) == 0x100,
              "the subqueue context must stay 256 bytes");

/* 堆描述符单元（各命令缓冲自己的 struct poly_heap，内核经它的 base/bottom/size
 * 分块）的 CPU 侧初值：base 录制期填 0，执行时由清零命令流从子队列上下文的
 * poly_heap_buffer 补写成本队列堆的起点；bottom 从零起；size 是整块堆。 */
static inline void
panvk_poly_heap_cell_init(struct poly_heap *cell, uint64_t size_B)
{
   cell->base = 0;
   cell->bottom = 0;
   cell->size = (uint32_t)size_B;
}

struct panvk_cache_flush_info {
   enum mali_cs_flush_mode l2;
   enum mali_cs_flush_mode lsc;
   enum mali_cs_other_flush_mode others;
};

struct panvk_cs_deps {
   bool needs_fb_barrier;

   struct {
      uint32_t wait_sb_mask;
      struct panvk_cache_flush_info cache_flush;
   } src[PANVK_SUBQUEUE_COUNT];

   struct {
      uint32_t wait_subqueue_mask;
      bool conditional;
      enum mali_cs_condition cond;
      struct cs_index cond_value;
   } dst[PANVK_SUBQUEUE_COUNT];
   bool needs_layout_transitions;

   /* rk3588gpu-win：emit_barrier 不把空着的 VT/FRAG 当成休眠（不推迟、不从源侧
    * 去掉）。事件复位用：要等的 WaitEvents 可能在更早的命令缓冲里，空流上的
    * 进度号加法排在那条流之前的工作之后，仍是有效的等待对象。 */
   bool keep_all_streams;
};

enum panvk_sb_ids {
   PANVK_SB_LS = 0,
   PANVK_SB_IMM_FLUSH = 0,
   PANVK_SB_DEFERRED_SYNC = 1,
   PANVK_SB_DEFERRED_FLUSH = 2,
   PANVK_SB_ITER_START = 3,
   PANVK_SB_ITER_COUNT = 5,
};

#define SB_IMM_MASK     0
#define SB_MASK(nm)     BITFIELD_BIT(PANVK_SB_##nm)
#define SB_ID(nm)       PANVK_SB_##nm
#define SB_ITER(x)      (PANVK_SB_ITER_START + (x))
#define SB_WAIT_ITER(x) BITFIELD_BIT(PANVK_SB_ITER_START + (x))

enum panvk_cs_regs {
   /* RUN_IDVS staging regs. */
   PANVK_CS_REG_RUN_IDVS_SR_START = 0,

#if PAN_ARCH >= 12
   PANVK_CS_REG_RUN_IDVS_SR_END = 65,
#elif PAN_ARCH == 11
   PANVK_CS_REG_RUN_IDVS_SR_END = 63,
#else
   PANVK_CS_REG_RUN_IDVS_SR_END = 60,
#endif

   /* RUN_FRAGMENT staging regs.
    * SW ABI:
    * - r38:39 contain the pointer to the first tiler descriptor. This is
    *   needed to gather completed heap chunks after a run_fragment.
    */
   PANVK_CS_REG_RUN_FRAGMENT_SR_START = 38,
   PANVK_CS_REG_RUN_FRAGMENT_SR_END = 46,

   /* RUN_COMPUTE staging regs. */
   PANVK_CS_REG_RUN_COMPUTE_SR_START = 0,
   PANVK_CS_REG_RUN_COMPUTE_SR_END = 39,

   /* Range of registers that can be used to store temporary data on
    * all queues. Note that some queues have extra space they can use
    * as scratch space.*/
   PANVK_CS_REG_SCRATCH_START = 66,

   /* On v12+, we have 128 registers so that gives us way more space to work with */
#if PAN_ARCH >= 12
   PANVK_CS_REG_SCRATCH_END = 115,

   /* Driver context. */
   PANVK_CS_REG_PROGRESS_SEQNO_START = 116,
   PANVK_CS_REG_PROGRESS_SEQNO_END = 121,
   PANVK_CS_REG_SUBQUEUE_CTX_START = 122,
   PANVK_CS_REG_SUBQUEUE_CTX_END = 123,
#else
   PANVK_CS_REG_SCRATCH_END = 83,

   /* Driver context. */
   PANVK_CS_REG_PROGRESS_SEQNO_START = 84,
   PANVK_CS_REG_PROGRESS_SEQNO_END = 89,
   PANVK_CS_REG_SUBQUEUE_CTX_START = 90,
   PANVK_CS_REG_SUBQUEUE_CTX_END = 91,
#endif
};

#define CS_REG_SCRATCH_COUNT                                                   \
   (PANVK_CS_REG_SCRATCH_END - PANVK_CS_REG_SCRATCH_START + 1)

static inline struct cs_index
cs_scratch_reg_tuple(struct cs_builder *b, unsigned start, unsigned count)
{
   assert(start + count <= CS_REG_SCRATCH_COUNT);
   return cs_reg_tuple(b, PANVK_CS_REG_SCRATCH_START + start, count);
}

static inline struct cs_index
cs_scratch_reg32(struct cs_builder *b, unsigned reg)
{
   return cs_scratch_reg_tuple(b, reg, 1);
}

static inline struct cs_index
cs_scratch_reg64(struct cs_builder *b, unsigned reg)
{
   assert(reg % 2 == 0);
   return cs_scratch_reg_tuple(b, reg, 2);
}

static inline struct cs_index
cs_subqueue_ctx_reg(struct cs_builder *b)
{
   return cs_reg64(b, PANVK_CS_REG_SUBQUEUE_CTX_START);
}

static inline struct cs_index
cs_progress_seqno_reg(struct cs_builder *b, enum panvk_subqueue_id subqueue)
{
   assert(PANVK_CS_REG_PROGRESS_SEQNO_START + (subqueue * 2) <
          PANVK_CS_REG_PROGRESS_SEQNO_END);
   return cs_reg64(b, PANVK_CS_REG_PROGRESS_SEQNO_START + (subqueue * 2));
}

struct panvk_cs_reg_upd_context {
   reg_perm_cb_t reg_perm;
   struct panvk_cs_reg_upd_context *next;
};

struct panvk_cs_state {
   struct cs_builder builder;

   /* Used to debug register writes in invalid contexts. */
   struct {
      struct panvk_cs_reg_upd_context *upd_ctx_stack;
      reg_perm_cb_t base_perm;
   } reg_access;

   /* Sync point relative to the beginning of the command buffer.
    * Needs to be offset with the subqueue sync point. */
   int32_t relative_sync_point;

   /* rk3588gpu-win：这条命令流上发过计算（几何各段、软件 VS、预编译内核），
    * 写还没同步给后面的计算或 IDVS 读。下一次读之前由 cmd_gs_compute_barrier
    * 补等待与缓存维护后清掉。 */
   bool gs_compute_unsynced;

   /* rk3588gpu-win：本命令缓冲里只对着这条（当时还空着的）子队列的屏障依赖与
    * 缓存刷新，暂存在这里，等这条子队列第一次录真实工作时由
    * cmd_flush_pending_sync 冲刷成 sync64_wait 与 cs_flush_caches。命令缓冲结束时
    * 仍未被冲刷的项直接作废：那条流从头到尾 0 指令、不提交。 */
   uint32_t pending_wait_subqueue_mask;
   struct panvk_cache_flush_info pending_cache_flush;

   /* rk3588gpu-win：已经在别的活跃流上写进进度号寄存器、但这截流当时还空着没写
    * 的源侧同步增量。这条流后来启用时在 flush_sync_points 里补上（见那里）。 */
   int32_t pending_progress_sync[PANVK_SUBQUEUE_COUNT];

   struct cs_tracing_ctx tracing;
};

static inline struct panvk_cs_reg_upd_context *
panvk_cs_reg_ctx_push(struct cs_builder *b,
                      struct panvk_cs_reg_upd_context *ctx,
                      reg_perm_cb_t reg_perm)
{
   struct panvk_cs_state *cs_state =
      container_of(b, struct panvk_cs_state, builder);

   ctx->reg_perm = reg_perm;
   ctx->next = cs_state->reg_access.upd_ctx_stack;
   cs_state->reg_access.upd_ctx_stack = ctx;
   return ctx;
}

static inline void
panvk_cs_reg_ctx_pop(struct cs_builder *b, struct panvk_cs_reg_upd_context *ctx)
{
   struct panvk_cs_state *cs_state =
      container_of(b, struct panvk_cs_state, builder);

   assert(cs_state->reg_access.upd_ctx_stack == ctx);

   cs_state->reg_access.upd_ctx_stack = ctx->next;
}

struct panvk_cs_reg_range {
   unsigned start;
   unsigned end;
};

#define PANVK_CS_REG_RANGE(__name)                                             \
   {                                                                           \
      .start = PANVK_CS_REG_##__name##_START,                                  \
      .end = PANVK_CS_REG_##__name##_END,                                      \
   }

#define panvk_cs_reg_blacklist(__name, ...)                                    \
   static inline enum cs_reg_perm panvk_cs_##__name##_reg_perm(                \
      struct cs_builder *b, unsigned reg)                                      \
   {                                                                           \
      const struct panvk_cs_reg_range ranges[] = {                             \
         __VA_ARGS__,                                                          \
      };                                                                       \
                                                                               \
      for (unsigned i = 0; i < ARRAY_SIZE(ranges); i++) {                      \
         if (reg >= ranges[i].start && reg <= ranges[i].end)                   \
            return CS_REG_RD;                                                  \
      }                                                                        \
                                                                               \
      return CS_REG_RW;                                                        \
   }

panvk_cs_reg_blacklist(vt, PANVK_CS_REG_RANGE(RUN_IDVS_SR),
                       PANVK_CS_REG_RANGE(PROGRESS_SEQNO),
                       PANVK_CS_REG_RANGE(SUBQUEUE_CTX));
panvk_cs_reg_blacklist(frag, PANVK_CS_REG_RANGE(RUN_FRAGMENT_SR),
                       PANVK_CS_REG_RANGE(PROGRESS_SEQNO),
                       PANVK_CS_REG_RANGE(SUBQUEUE_CTX));
panvk_cs_reg_blacklist(compute, PANVK_CS_REG_RANGE(RUN_COMPUTE_SR),
                       PANVK_CS_REG_RANGE(PROGRESS_SEQNO),
                       PANVK_CS_REG_RANGE(SUBQUEUE_CTX));

#define panvk_cs_reg_whitelist(__name, ...)                                    \
   static inline enum cs_reg_perm panvk_cs_##__name##_reg_perm(                \
      struct cs_builder *b, unsigned reg)                                      \
   {                                                                           \
      const struct panvk_cs_reg_range ranges[] = {                             \
         __VA_ARGS__,                                                          \
      };                                                                       \
                                                                               \
      for (unsigned i = 0; i < ARRAY_SIZE(ranges); i++) {                      \
         if (reg >= ranges[i].start && reg <= ranges[i].end)                   \
            return CS_REG_RW;                                                  \
      }                                                                        \
                                                                               \
      return CS_REG_RD;                                                        \
   }

#define panvk_cs_reg_upd_ctx(__b, __name)                                      \
   for (struct panvk_cs_reg_upd_context __reg_upd_ctx,                         \
        *reg_upd_ctxp = panvk_cs_reg_ctx_push(__b, &__reg_upd_ctx,             \
                                              panvk_cs_##__name##_reg_perm);   \
        reg_upd_ctxp;                                                          \
        panvk_cs_reg_ctx_pop(__b, &__reg_upd_ctx), reg_upd_ctxp = NULL)

panvk_cs_reg_whitelist(progress_seqno, PANVK_CS_REG_RANGE(PROGRESS_SEQNO));
#define cs_update_progress_seqno(__b) panvk_cs_reg_upd_ctx(__b, progress_seqno)

panvk_cs_reg_whitelist(compute_ctx, PANVK_CS_REG_RANGE(RUN_COMPUTE_SR));
#define cs_update_compute_ctx(__b) panvk_cs_reg_upd_ctx(__b, compute_ctx)

panvk_cs_reg_whitelist(frag_ctx, PANVK_CS_REG_RANGE(RUN_FRAGMENT_SR));
#define cs_update_frag_ctx(__b) panvk_cs_reg_upd_ctx(__b, frag_ctx)

panvk_cs_reg_whitelist(vt_ctx, PANVK_CS_REG_RANGE(RUN_IDVS_SR));
#define cs_update_vt_ctx(__b) panvk_cs_reg_upd_ctx(__b, vt_ctx)

panvk_cs_reg_whitelist(cmdbuf_regs, {PANVK_CS_REG_RUN_IDVS_SR_START,
                                     PANVK_CS_REG_SCRATCH_END});
#define cs_update_cmdbuf_regs(__b) panvk_cs_reg_upd_ctx(__b, cmdbuf_regs)

struct panvk_tls_state {
   struct pan_ptr desc;
   struct pan_tls_info info;
   unsigned max_wg_count;
};

/* rk3588gpu-win：一条命令流切成的一段。段是提交包的边界：每段单独装一个提交包，段里的
 * GPU 工作完成时系统才推进节点的进展，长派发因此不会把整个包拖过系统的 2 秒超时。
 * 段由 panvk_per_arch(cmd_split_cut) 切出，提交时按段放流（见
 * panvk_queue_submit_init_cmdbufs）。 */
struct panvk_cs_segment {
   /* 第几段。同一次切的三个子队列各一条，段号相同 */
   uint32_t index;
   /* 子队列号（enum panvk_subqueue_id） */
   uint32_t subqueue;
   /* 段根块的 GPU 地址与字节数。构建器另接的块由根块末尾的 JUMP 串上 */
   uint64_t addr;
   uint32_t size;
};

/* rk3588gpu-win：一次实测的记录。GPU 时间戳写在 desc 池的 16 字节里，录制时由 CPU 记下
 * 它的位置与这一次的键；命令缓冲重置或销毁、内存池回收之前才读回这两个值。
 *
 * 开始为 0 表示这一段命令流没运行过（命令缓冲没有提交过），结束不大于开始表示设备
 * 已丢失或计时器回绕，两种记录都跳过。命令缓冲重复提交时这块内存被最后一次提交
 * 覆盖，读到的是最后一次的值。 */
struct panvk_split_measure_rec {
   /* desc 池里的两个 64 位字：偏移 0 是开始，偏移 8 是结束 */
   const uint64_t *cpu;
   /* 同一个地址的 GPU 侧取值，写结束时间戳时用 */
   uint64_t gpu;
   /* 键：着色器二进制散列、推送常量散列 */
   uint64_t bin_hash;
   uint64_t pc_hash;
   /* 调用数 = 这一片（或这一次）的工作组数 × 每组线程数 */
   uint64_t invocations;
   /* 这一条是这次派发的第一片（不拆的派发恒为 true）：按着色器累计耗时前 10 名时，
    * 据此把拆成多片的派发只记一次派发次数 */
   bool first_piece;
};

/* RK_GS_XFB_TRACE 的一份记录：一次带流输出的绘制。trace 指写记录缓冲（布局见
 * poly_nir.h 的 POLY_XFB_TRACE_*），gp 指这次绘制的几何参数缓冲：pre-GS 把截断后的
 * 顶点上限与加了偏移的基址写回这里，读回后与记录一起写出。两者都在命令缓冲内存
 * 里，只在内存池回收之前有效。 */
struct panvk_xfb_trace_rec {
   const uint32_t *trace;
   const struct poly_geometry_params *gp;

   /* 进程内第几次带流输出的绘制，同时写在记录缓冲的头里。 */
   uint32_t serial;

   /* 记录缓冲能放的记录条数。 */
   uint32_t records;

   /* 输入图元数；数量在 GPU 上算的绘制（间接、图元重启、细分输入）填 0。 */
   uint32_t input_primitives;

   /* 数量在 GPU 上算。 */
   bool dynamic;
};

/* 每个命令缓冲最多留几次绘制的记录。 */
#define PANVK_XFB_TRACE_MAX_RECS 8

/* PANVK_DEBUG=polygon_mode_positions 的一份记录：一次绑了多边形模式几何着色器的
 * 直接绘制。三个指针都指命令缓冲内存，只在内存池回收之前有效：trace 是光栅化段
 * 写的位置记录（布局见 panvk_polygon_mode_gs.h 的"位置记录"），vs_out 是软件顶点
 * 着色器写的顶点输出缓冲（每个顶点 vs_out_slots 格 vec4，第 0 格是位置），indices
 * 是主几何段写的索引缓冲（每个输入图元 max_indices 个 32 位索引）。 */
struct panvk_polygon_mode_trace_rec {
   /* 只打开 polygon_mode_draw 或对照变体、没打开 polygon_mode_positions 时为 NULL：
    * 着色器不写记录，日志不写光栅化段的位置。 */
   const uint32_t *trace;
   const uint32_t *vs_out;
   const uint32_t *indices;

   /* PANVK_DEBUG=polygon_mode_draw：光栅化段那次 RUN_IDVS 之后命令流存下的寄存器
    * 与 tiler 描述符（布局见 panvk_polygon_mode_draw.h），CPU 与 GPU 地址；没打开时
    * 都为 0。flags_override 与两组视口 sysval 由发 RUN_IDVS 的一方填。 */
   const uint32_t *draw_dump;
   uint64_t draw_dump_gpu;
   uint32_t flags_override;
   float viewport_scale[3];
   float viewport_offset[3];

   /* 对照变体（panvk_polygon_mode_gs.h 的"对照变体"）与索引缓冲的 GPU 地址。
    * 变体不适用于这次绘制时 variant 为 NONE，variant_reject 写原因。 */
   enum panvk_polygon_mode_variant variant;
   const char *variant_reject;
   uint64_t indices_gpu;

   /* KEEP_SET 的保留集合（第 i 位是图元 i）；重排变体（LAST_FIRST、FAR_EDGE）
    * 先把原索引拷到的暂存内存的 GPU 地址，不重排时为 0。variant_desc 是变体的
    * 说明（panvk_polygon_mode_variant_describe），写进日志与绘制转储。 */
   uint32_t keep_mask;
   uint64_t variant_tmp_gpu;

   /* INDICES 的索引值（环境变量 PANVK_POLYGON_MODE_INDICES 解析出的）与个数，其余
    * 变体个数为 0。 */
   uint32_t override_indices[PANVK_POLYGON_MODE_VARIANT_MAX_WORDS];
   uint32_t override_count;

   /* INDICES 的说明列出全部槽值，最多 96 个，每个 9 个字符。 */
   char variant_desc[1024];

   /* PANVK_DEBUG=polygon_mode_readback：绘制完成后命令流拷下的位置 FIFO
    * （头部 PANVK_POLYGON_MODE_FIFO_HEADER_WORDS 个字，其后是整块几何缓冲），
    * CPU 与 GPU 地址；没打开时都为 0。 */
   const uint32_t *readback;
   uint64_t readback_gpu;

   /* 进程内第几次记录的绘制。 */
   uint32_t serial;

   /* 应用的输入拓扑。 */
   enum mesa_prim topology;
   bool point_mode;

   /* 几何着色器的输出图元（点、线段列表或线带）：决定每个图元占几个顶点号、
    * 输出几个顶点（panvk_polygon_mode_gs.h）。 */
   enum mesa_prim output_prim;

   uint32_t vertex_count;
   uint32_t instance_count;
   uint32_t vs_out_slots;
   uint32_t input_primitives;
   uint32_t primitives_log2;
   uint32_t max_indices;
};

/* 每个命令缓冲最多留几次绘制的位置记录。 */
#define PANVK_POLYGON_MODE_TRACE_MAX_RECS 4

/* tiler 描述符的几何缓冲（位置 FIFO）的大小。缓冲紧接在 tiler heap 描述符之后
 * 4 KB 处（panvk_vX_gpu_queue.c 的 init_tiler），tiler 描述符与子队列上下文里的
 * 字段把大小右移 12 位编在地址的低 12 位。 */
#define PANVK_CSF_GEOM_BUF_SIZE (64 * 1024)

/* 线框的对照变体按打开的 PANVK_DEBUG 开关取（次序见 panvk_polygon_mode_gs.h 的
 * "对照变体"）。记录绘制与填剔除 sysval 两处用同一个结果。 */
static inline enum panvk_polygon_mode_variant
panvk_polygon_mode_debug_variant(void)
{
   return panvk_polygon_mode_variant_pick(
      PANVK_DEBUG(POLYGON_MODE_INDICES), PANVK_DEBUG(POLYGON_MODE_SHIFT_LAST),
      PANVK_DEBUG(POLYGON_MODE_KEEP_LAST),
      PANVK_DEBUG(POLYGON_MODE_KEEP), PANVK_DEBUG(POLYGON_MODE_FAR_EDGE),
      PANVK_DEBUG(POLYGON_MODE_LAST_FIRST));
}

struct panvk_cmd_buffer {
   struct vk_command_buffer vk;
   VkCommandBufferUsageFlags flags;
   struct panvk_pool cs_pool;
   struct panvk_pool desc_pool;
   struct panvk_pool tls_pool;
   struct list_head push_sets;

   /* rk3588gpu-win：本命令缓冲用的 TLS（线程栈）块，取自命令池共享的那块并
    * 持有一个引用，重置或销毁时释放 */
   struct panvk_priv_bo *shared_tls;

   /* rk3588gpu-win：RK_VK_TESS_DIAG=2 时细分器输出快照在命令缓冲内存里的位置，重置或
    * 销毁时解读并写日志（panvk_tess_dump.h）。不放在 state 里：重置时 state 先被
    * 清零，快照所在的内存池随后才回收。 */
   struct {
      struct panvk_tess_dump_rec recs[PANVK_TESS_DUMP_MAX_RECS];
      unsigned count;
   } tess_dump;

   /* rk3588gpu-win：RK_GS_XFB_TRACE 打开时，带流输出的绘制的写记录缓冲与几何参数缓冲在
    * 命令缓冲内存里的位置，重置或销毁时读回并写日志（csf/panvk_vX_cmd_gs.c 的
    * cmd_xfb_trace_flush）。不放在 state 里，理由同 tess_dump。 */
   struct {
      struct panvk_xfb_trace_rec recs[PANVK_XFB_TRACE_MAX_RECS];
      unsigned count;
   } xfb_trace;

   /* rk3588gpu-win：PANVK_DEBUG 含 polygon_mode_positions 时，线框与点填充绘制的位置
    * 记录，重置或销毁时读回并写日志（csf/panvk_vX_cmd_gs.c 的
    * cmd_polygon_mode_trace_flush）。不放在 state 里，理由同 tess_dump。 */
   struct {
      struct panvk_polygon_mode_trace_rec recs[PANVK_POLYGON_MODE_TRACE_MAX_RECS];
      unsigned count;
   } polygon_mode_trace;

   /* rk3588gpu-win：切出的各段的流，按录制顺序（段号升序，段内子队列号升序）。不放在
    * state 里，理由同 tess_dump：提交时读它，重置时 state 先被清零。元素是
    * struct panvk_cs_segment，没有段时为空。 */
   struct util_dynarray segments;

   /* rk3588gpu-win：速率实测的记录，元素是 struct panvk_split_measure_rec。不放在
    * state 里，理由同上：重置与销毁时要在内存池回收之前读回时间戳，而 state 先被
    * 清零。拆分不生效或时间戳频率为 0 时恒为空。 */
   struct util_dynarray split_measure_recs;

   struct {
      struct u_trace uts[PANVK_SUBQUEUE_COUNT];
   } utrace;

   struct {
      struct panvk_cmd_graphics_state gfx;

      /* rk3588gpu-win: D3D12 图形管线状态的强制采样数（ForcedSampleCount）。入口
       * panvk_d3d12_internal_cmd_set_forced_sample_count 只收 0、1、4、8、16，
       * 其余按 0 记。填帧缓冲描述符时经 panvk_d3d12_forced_samples_descriptor
       * 归一后写进 pan_fb_info::force_samples，帧缓冲描述符、采样位置表与绘制
       * 描述符按它取。Vulkan 驱动那一档没有入口设它，恒为 0，各处按
       * 不带强制采样数的取法。
       * panvk_cmd_graphics_state 定义在 panvk_cmd_draw.h，本字段随 state 一起
       * 由命令缓冲的复位清零。 */
      unsigned forced_sample_count;

      struct panvk_cmd_compute_state compute;

      /* rk3588gpu-win：光追绑定点的状态。描述符集与着色器按绑定点各存一份
       * （规范：每个绑定点各有一份描述符绑定，绑定一份不扰动另一份），因此光追
       * 一组与计算一组同构、互不影响。计算着色器是光追管线编出的那一个，派发时
       * 整份状态与 state.compute 互换，现有的计算派发路径因此不必知道光追
       * （csf/panvk_vX_cmd_trace_rays.c）。
       *
       * 推常量不分绑定点：规范规定推常量是命令缓冲级的状态，两份引用同一份
       * state.push_constants。 */
      struct panvk_cmd_compute_state rt;

      /* rk3588gpu-win：光追管线的栈大小。栈编在着色器的暂存区里，容量在建管线时定下
       * （panvk_rt_stack.h 的 panvk_rt_stack_capacity），不随这里的值变；派发时本次
       * 用的栈大小超过栈容量只写一次警告（csf/panvk_vX_cmd_trace_rays.c）。
       *
       *   - rt_pipeline：绑定的管线的句柄，写进警告行；
       *   - rt_default_stack_size：绑定的管线的缺省栈大小，按规范公式在建管线时算
       *     好（单体路径为 0）；
       *   - rt_stack_capacity：绑定的管线编进着色器的栈容量（单体路径为 0）；
       *   - rt_stack_size：本次派发用的值。管线不带动态状态时绑定时写成缺省值；
       *   - rt_stack_size_dynamic：绑定的管线要求在命令缓冲里设置栈大小
       *     （VK_DYNAMIC_STATE_RAY_TRACING_PIPELINE_STACK_SIZE_KHR）；
       *   - rt_stack_size_set：这条命令缓冲调用过
       *     vkCmdSetRayTracingPipelineStackSizeKHR。动态状态跨绑定保留，因此这一位
       *     只在命令缓冲复位时清零。
       *
       * 六项随 state 一起由命令缓冲的复位与开始清零。 */
      VkPipeline rt_pipeline;
      uint32_t rt_default_stack_size;
      uint32_t rt_stack_capacity;
      uint32_t rt_stack_size;
      bool rt_stack_size_dynamic;
      bool rt_stack_size_set;
      /* 仅在 panvk_rt_dispatch 调 CmdDispatchBase 期间非 0：深递归光追管线的
       * 强制拆分片数，调完立即清零。 */
      uint32_t rt_dispatch_force_pieces;

      struct panvk_push_constant_state push_constants;
      struct panvk_cs_state cs[PANVK_SUBQUEUE_COUNT];
      struct panvk_tls_state tls;
      /* rk3588gpu-win：带 WLS 的派发按槽复用共享内存，见 panvk_va_budget.h */
      struct panvk_wls_ring wls_ring;
      bool contains_timestamp_queries;

      /* rk3588gpu-win：本命令缓冲（或它执行的次级命令缓冲）执行过
       * CopyQueryPoolResults(TIMESTAMP) 的报告槽复制。次级带此标记被主命令缓冲
       * 执行时，主命令缓冲要在调用次级 COMPUTE 流前按自己已活跃的 VT/FRAG 源
       * 流补一次跨流屏障，保证次级纯计算复制能读到此前图形流写入的时间戳槽。 */
      bool contains_ts_report_copy;

      /* rk3588gpu-win：本命令缓冲录过真正的图形工作（绘制、渲染通道、blit/clear/
       * 图形 copy，或执行过含图形工作的次级命令缓冲）。纯计算派发、查询清零与
       * TRANSFER→COMPUTE 之类的屏障都不置这一位。时间戳查询据此决定要不要把时间戳
       * 写进两条图形子队列（见 csf/panvk_vX_cmd_query.c 的
       * panvk_cmd_timestamp_gfx_streams），凭空写进空流的读数是跨子队列的偏斜来源。
       * 只增不减：一旦判定为真就一直保持，切段之后图形构建器一时为空也照旧走三条
       * 流。随 state 一起由命令缓冲的复位与开始清零。 */
      bool has_gfx_work;

      /* rk3588gpu-win：三流模式。置上之后这张命令缓冲回到"每个命令缓冲固定三条
       * 流"的录法：屏障源侧不收窄、不把空的 VT/FRAG 当成可推迟的目标或排除出等待
       * 源、结尾三条流都写进度号并发结束指令（见 panvk_cmd_query_ts.h 三个判据的
       * force 参数）。置上的那一刻 VT/FRAG 上已推迟的等待当场落地。D3D12 的 Blt
       * 呈现置它（panvk_d3d12_internal_cmd_present_order）：内核把 Blt 挂在子队列 0
       * 的环上、排在这次提交的 VT 流之后，关闭时的全屏障必须真正落到 VT 上，让它等齐
       * 计算与片元两条子队列。只增不减，随 state 一起由复位与开始清零。 */
      bool force_all_streams;

      /* rk3588gpu-win：本命令缓冲（含它执行的次级命令缓冲）实际写过时间戳的子队列
       * 掩码（bit = enum panvk_subqueue_id）。收尾的等待（finish_queries）只对这个
       * 掩码里非信息子队列的那些子队列发同步：没写过时间戳的子队列上等它的进度号
       * 只会凭空造出一条空流。次级命令缓冲的值在执行时并进主命令缓冲。 */
      uint32_t ts_written_sq_mask;

      /* rk3588gpu-win：报告槽是在计算流上清的（纯计算命令缓冲的清零，
       * panvk_cmd_reset_timestamp_queries），而之后又在图形流上写了时间戳的那些
       * 图形子队列。它们的写之前要先等计算流把清零落地：两条子队列同在一个提交的
       * 不同包里跑，图形流的存可能被计算流的清零盖掉。等待发过之后这一位清掉。 */
      uint32_t ts_reset_fence_sq_mask;

      /* rk3588gpu-win：正在进行的管线统计查询。base 是这条查询结果缓冲的
       * 地址，flags 是池子创建时的启用位；base 为 0 表示没有活动查询。计数与
       * 清零都发在顶点/分块命令流上，所以绘制与派发共用这一份状态（见
       * rk3588gpu-win/docs/vulkan/gs-tess-so/pipeline-stats/design.md）。 */
      struct {
         uint64_t base;
         VkQueryPipelineStatisticFlags flags;
      } pipeline_stats;

      /* rk3588gpu-win：本段已累计的估计（纳秒）。长派发拆分按它判断"这个派发要不要先
       * 切段"，切段后清零（panvk_cmdbuf_split_cut），重置时随 state 一起清零。
       * 开关关闭时恒为 0。 */
      uint64_t split_carry_ns;

      /* rk3588gpu-win：上一段在计算子队列的根块里实际写下的字节数，0 表示还没切过段。
       * 下一切段按它定新根块的大小（panvk_split_root_bytes）：一段超过根块时构建器
       * 按 alloc_cs_buffer 接一块 64 KiB，每段都接一块时一张图要多占几十 MiB。 */
      uint64_t split_root_used;

      /* rk3588gpu-win：这个命令缓冲用过 poly heap。主命令缓冲第一次用之前由
       * 命令流把堆描述符单元的 bottom 清零、base 补写成执行队列堆的起点；次级
       * 命令缓冲只记标志，执行时由主命令缓冲按次级的单元补。 */
      bool uses_poly_heap;

      /* rk3588gpu-win：本命令缓冲的堆描述符单元（struct poly_heap，
       * 命令缓冲内存里），内核经它分块；录制期第一次用到时分配，重置随 state
       * 清零、下一次用到时重新分配。0 表示还没分。 */
      uint64_t poly_heap_cell;

      /* 条件渲染（VK_EXT_conditional_rendering）的状态。重置与开始命令缓冲时
       * 清零；direct 列表每次 SetPredication 重新设置，Bundle 随调用方。 */
      struct panvk_cond_render_state cond_render;

      /* 间接执行（D3D12 的 ExecuteIndirect 改状态签名）的状态：前端对每条命令
       * 设一次，打包推常量、驱动集、索引缓冲与内核参数的地方按它把本条命令的
       * 参数补进刚打包的那一份（csf/panvk_istat.h）。开始命令缓冲时清零；一条
       * 命令录完清掉。 */
      struct panvk_istat_state istat;

      /* 谓词覆盖 meta：为真时 meta 的作业同样按谓词跳过，图形 meta 开通道时把
       * DONT_CARE 提为 LOAD（见 panvk_vX_cmd_meta.c 与 panvk_vX_cmd_draw.c 的
       * att_set_clear_preload）。D3D12 的设谓词入口按调用方的要求置位，清除谓词
       * 时一并清掉；Vulkan 的条件渲染两个入口不置这一位。 */
      bool cond_render_cover_meta;

      /* rk3588gpu-win：write_buffer_cp 自上次 flush_buffer_write_cp 以来有没有走
       * 拷贝着色器（计算作业）。只走小块直写时 flush_buffer_write_cp 不必再发
       * COMPUTE->COMPUTE 的 all_iters_mask 屏障；小块的存都在命令流里按序执行。 */
      bool write_buffer_cp_used_shader;

      /* rk3588gpu-win：本命令缓冲对每个源子队列实际发过的 sync64_add 条数，以及
       * 每条子队列流里真正写进进度号寄存器的增量（含它 cs_call 的次级流带来的）。
       * 队列提交层据此把缺席子队列落后的进度在它下次出流前补进一条 prelude 流；
       * 见 csf/panvk_cmd_query_ts.h 的 panvk_queue_progress。 */
      uint64_t sync_adds_total[PANVK_SUBQUEUE_COUNT];
      uint64_t progress_emitted[PANVK_SUBQUEUE_COUNT][PANVK_SUBQUEUE_COUNT];

      /* 每条子队列在 EndCommandBuffer 预留的进度补偿流缓冲区（主机可写、GPU 地址
       * 已知）。队列提交时把当时落后的增量写成 ADD_IMM64 并作为该子队列的首条流
       * 提交；提交层和录制层共用同一个缓冲区对象，不额外申请 BO。 */


      /* 录制绘制或派发期间为真：这期间发出的预编译内核同样受条件渲染控制。
       * 查询的复制与复位不置这一位，它们的作业不受谓词控制。 */
      bool cond_render_cover_precomp;
   } state;
};

VK_DEFINE_HANDLE_CASTS(panvk_cmd_buffer, vk.base, VkCommandBuffer,
                       VK_OBJECT_TYPE_COMMAND_BUFFER)

/* 条件跳过缺省的一对暂存寄存器：16 号存 32 位谓词值、14 号存谓词地址。作业用到
 * 这一对时调用处改用 panvk_cond_render_regs 指定别的号。 */
#define PANVK_COND_RENDER_VAL_SR 16u
#define PANVK_COND_RENDER_ADDR_SR 14u

static inline struct panvk_cond_render_ctx *
panvk_cmd_cond_render_begin(struct panvk_cmd_buffer *cmdbuf,
                            struct cs_builder *b,
                            struct panvk_cond_render_ctx *ctx,
                            unsigned val_sr, unsigned addr_sr)
{
   return panvk_cond_render_begin(
      b, &cmdbuf->state.cond_render, ctx, cs_scratch_reg32(b, val_sr),
      cs_scratch_reg64(b, addr_sr), cs_subqueue_ctx_reg(b),
      offsetof(struct panvk_cs_subqueue_context, cond_render_flag));
}

/* 包住受条件渲染控制的一段作业。谓词不开时不录任何多出的指令。 */
#define panvk_cond_render(__cmdbuf, __b)                                       \
   panvk_cond_render_regs(__cmdbuf, __b, PANVK_COND_RENDER_VAL_SR,             \
                          PANVK_COND_RENDER_ADDR_SR)

#define panvk_cond_render_regs(__cmdbuf, __b, __val_sr, __addr_sr)              \
   panvk_cond_render_wrap(__b, &(__cmdbuf)->state.cond_render,                 \
                          cs_scratch_reg32(__b, __val_sr),                     \
                          cs_scratch_reg64(__b, __addr_sr),                    \
                          cs_subqueue_ctx_reg(__b),                            \
                          offsetof(struct panvk_cs_subqueue_context,           \
                                   cond_render_flag))

/* 录制一次绘制或派发期间置 cover_precomp：这期间发出的预编译内核由
 * dispatch_precomp 各自包上条件跳过。保存并返回原值，退出时用它恢复。 */
static inline bool
panvk_cond_render_cover_precomp_begin(struct panvk_cmd_buffer *cmdbuf)
{
   bool prev = cmdbuf->state.cond_render_cover_precomp;

   cmdbuf->state.cond_render_cover_precomp = true;
   return prev;
}

static inline void
panvk_cond_render_cover_precomp_end(struct panvk_cmd_buffer *cmdbuf, bool prev)
{
   cmdbuf->state.cond_render_cover_precomp = prev;
}

/* 让本次内部发作业不套条件跳过。光追命令借道计算派发落地，而三条
 * vkCmdTraceRays*（含两种间接）不在 VK_EXT_conditional_rendering 的受控命令
 * 清单里：派发期间置这一位，cmd_dispatch_job 与 dispatch_precomp 的包装因此都不
 * 录指令，谓词为零时这次作业照常发出。保存并返回原值，调用处退出时用它恢复。 */
static inline bool
panvk_cond_render_suppress_begin(struct panvk_cmd_buffer *cmdbuf)
{
   bool prev = cmdbuf->state.cond_render.suppressed;

   cmdbuf->state.cond_render.suppressed = true;
   return prev;
}

static inline void
panvk_cond_render_suppress_end(struct panvk_cmd_buffer *cmdbuf, bool prev)
{
   cmdbuf->state.cond_render.suppressed = prev;
}

/* rk3588gpu-win：段表里有几条流（每个元素是一条流） */
static inline unsigned
panvk_cmdbuf_segment_stream_count(const struct panvk_cmd_buffer *cmdbuf)
{
   return util_dynarray_num_elements(&cmdbuf->segments,
                                     struct panvk_cs_segment);
}

static bool
inherits_render_ctx(struct panvk_cmd_buffer *cmdbuf)
{
   return (cmdbuf->vk.level == VK_COMMAND_BUFFER_LEVEL_SECONDARY &&
           (cmdbuf->flags &
            VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT)) ||
          (cmdbuf->state.gfx.render.flags & VK_RENDERING_RESUMING_BIT);
}

/* 继承了渲染通道、记录时却不知道帧缓冲层数：次级命令缓冲的继承信息不带帧缓冲
 * （VkCommandBufferInheritanceInfo::framebuffer 为空），或按动态渲染继承
 * （VkCommandBufferInheritanceRenderingInfo 没有层数）。这时 layer_count 是 0，
 * 要按 tiler 描述符循环的地方改读子队列上下文的 render.layered。多视图时层数取自
 * viewMask，记录时已知。 */
static inline bool
layer_count_unknown(struct panvk_cmd_buffer *cmdbuf)
{
   return inherits_render_ctx(cmdbuf) &&
          cmdbuf->state.gfx.render.layer_count == 0;
}

static inline struct cs_builder *
panvk_get_cs_builder(struct panvk_cmd_buffer *cmdbuf, uint32_t subqueue)
{
   return &cmdbuf->state.cs[subqueue].builder;
}

/* 光追阶段的阶段位。光追管线不占计算与图形两组，绑定描述符集时按这些位落到
 * state.rt（见 panvk_vX_cmd_desc_state.c 的三个绑定入口）。 */
#define PANVK_RT_SHADER_STAGE_BITS                                             \
   (VK_SHADER_STAGE_RAYGEN_BIT_KHR | VK_SHADER_STAGE_ANY_HIT_BIT_KHR |         \
    VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR | VK_SHADER_STAGE_MISS_BIT_KHR |       \
    VK_SHADER_STAGE_INTERSECTION_BIT_KHR | VK_SHADER_STAGE_CALLABLE_BIT_KHR)

/* 把一份计算状态（计算绑定点或光追绑定点）的脏位置上。compute_state_set_dirty 一类
 * 的宏只对 state.compute 生效（panvk_cmd_dispatch.h），光追一组按同一份脏位语义置
 * 位，因此另写一个按状态指针操作的函数。 */
static inline void
panvk_cmd_compute_state_set_dirty(struct panvk_cmd_compute_state *state,
                                  unsigned bit)
{
   BITSET_SET(state->dirty, bit);
}

/* 把一份计算状态的全部脏位标上：两份状态互换之后，GPU 上的状态与两份记录都不再
 * 对应，各自下一次派发都要重建（资源表、着色器代码、推常量）。 */
static inline void
panvk_cmd_compute_state_set_all_dirty(struct panvk_cmd_compute_state *state)
{
   BITSET_SET_RANGE(state->dirty, 0, PANVK_CMD_COMPUTE_DIRTY_STATE_COUNT);
}

/* 按绑定点把描述符状态标脏。三组各自一份，绑定一份不扰动另一份。表外值不置位：
 * 公共运行时在绑定时已按 pipelineBindPoint 断言过取值。 */
static inline void
panvk_cmd_desc_state_set_dirty(struct panvk_cmd_buffer *cmdbuf,
                               VkPipelineBindPoint bindpoint)
{
   switch (bindpoint) {
   case VK_PIPELINE_BIND_POINT_GRAPHICS:
      gfx_state_set_dirty(cmdbuf, DESC_STATE);
      break;
   case VK_PIPELINE_BIND_POINT_COMPUTE:
      compute_state_set_dirty(cmdbuf, DESC_STATE);
      break;
   case VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR:
      panvk_cmd_compute_state_set_dirty(&cmdbuf->state.rt,
                                        PANVK_CMD_COMPUTE_DIRTY_DESC_STATE);
      break;
   default:
      break;
   }
}

static inline struct panvk_descriptor_state *
panvk_cmd_get_desc_state(struct panvk_cmd_buffer *cmdbuf,
                         VkPipelineBindPoint bindpoint)
{
   switch (bindpoint) {
   case VK_PIPELINE_BIND_POINT_GRAPHICS:
      return &cmdbuf->state.gfx.desc_state;

   case VK_PIPELINE_BIND_POINT_COMPUTE:
      return &cmdbuf->state.compute.desc_state;

   case VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR:
      return &cmdbuf->state.rt.desc_state;

   default:
      assert(!"Unsupported bind point");
      return NULL;
   }
}

static bool
panvk_cache_flush_is_nop(const struct panvk_cache_flush_info *cache_flush)
{
   return cache_flush->l2 == MALI_CS_FLUSH_MODE_NONE &&
          cache_flush->lsc == MALI_CS_FLUSH_MODE_NONE &&
          cache_flush->others == MALI_CS_OTHER_FLUSH_MODE_NONE;
}

extern const struct vk_command_buffer_ops panvk_per_arch(cmd_buffer_ops);

void panvk_per_arch(cmd_fb_barrier)(struct panvk_cmd_buffer *cmdbuf);

/* rk3588gpu-win：往这条子队列录真实工作之前，把该子队列在还空着时暂存的屏障等待
 * 与缓存刷新冲刷进它自己的命令流（waits 在刷缓存之前）。没有暂存项时什么都不发，
 * 表仍为空；空流因此一直是 0 指令。 */
void panvk_per_arch(cmd_flush_pending_sync)(struct panvk_cmd_buffer *cmdbuf,
                                            enum panvk_subqueue_id subqueue);

/* rk3588gpu-win：emit_barrier 与 cmd_flush_pending_sync 共用的两个发射助手，实现在 panvk_vX_cmd_sync.c。 */
void panvk_per_arch(emit_pending_progress_sync)(struct panvk_cmd_buffer *cmdbuf,
                                                uint32_t subqueue);
void panvk_per_arch(emit_cache_flush)(struct panvk_cmd_buffer *cmdbuf,
                                      uint32_t subqueue, struct cs_builder *b,
                                      struct panvk_cache_flush_info cache_flush);

/* rk3588gpu-win：flush_sync_points 的导出入口（命令缓冲末尾、执行次级命令缓冲前
 * 以及主机单测直接调用）：把相对的进度号增量写进各条活跃流的进度号寄存器，空流
 * 的增量攒到 pending_progress_sync。 */
void panvk_per_arch(cmd_flush_sync_points)(struct panvk_cmd_buffer *cmdbuf);

/* rk3588gpu-win：这个命令缓冲要用 poly heap。堆本身每条 GPU
 * 队列一块（csf/panvk_queue.h 的 poly_heap），命令缓冲在第一次用到时分一个堆
 * 描述符单元（struct poly_heap，内核经它的 base/bottom/size 分块）；主命令缓冲
 * 第一次用时在本命令流的顶点/分块子队列上把单元的 bottom 清零、并从子队列上下文
 * 把 base 补写成执行队列堆的起点，次级命令缓冲的这一次不发（执行时由主命令缓冲
 * 按次级的单元补）。
 *
 * force 为真表示这次绘制在 GPU 上从 heap 分块（间接绘制、图元重启），要在绘制
 * 前再清一次：即使本命令缓冲已经用过了也发，次级命令缓冲里也发。单元分配失败时
 * 返回错误，调用方按原因丢弃这次绘制。 */
VkResult panvk_per_arch(cmd_init_poly_heap)(struct panvk_cmd_buffer *cmdbuf,
                                            bool force);

/* rk3588gpu-win：这个命令缓冲的堆描述符单元地址，第一次调用时在命令
 * 缓冲内存里分一个并按 panvk_poly_heap_cell_init 填初值（base 执行时补写）。
 * 分配失败返回 0，调用方按原因丢弃这次绘制；地址为 0 之后不会再用，下一次调用
 * 重新分配。 */
uint64_t panvk_per_arch(cmd_poly_heap_cell)(struct panvk_cmd_buffer *cmdbuf);

/* rk3588gpu-win：把一个堆描述符单元的 base 补写成执行队列堆的起点、bottom 清零，
 * 录在顶点/分块子队列上（说明见定义处）。cmd_init_poly_heap 第一次用单元时调，
 * CmdExecuteCommands 为次级命令缓冲补发清零时也调。这三个函数定义在
 * csf/panvk_vX_cmd_poly_heap.c。 */
void panvk_per_arch(cmd_reset_poly_heap_cell)(struct panvk_cmd_buffer *cmdbuf,
                                              uint64_t cell);

/* rk3588gpu-win：在当前录制点切段——三个子队列同时结束当前命令流、换上新的根块，结束
 * 的部分记进段表，提交时每段单独一个包。只能在主命令缓冲的顶层录制点调用，且不在
 * 任何 cs_if 或寄存器更新块里。三个子队列都为空时什么都不做。切段失败（分配失败）
 * 时把错误记在命令缓冲上。 */
void panvk_per_arch(cmd_split_cut)(struct panvk_cmd_buffer *cmdbuf);

/* rk3588gpu-win：切段并把本段已累计的估计清零。切出的部分属于上一段，新的一段从零开始
 * 累计。切段失败（命令缓冲已记错误）时不清零：调用方照原路径录完，不再切。 */
static inline void
panvk_cmdbuf_split_cut(struct panvk_cmd_buffer *cmdbuf)
{
   panvk_per_arch(cmd_split_cut)(cmdbuf);

   if (!vk_command_buffer_has_error(&cmdbuf->vk))
      cmdbuf->state.split_carry_ns = 0;
}

/* rk3588gpu-win：读回速率实测的时间戳，算成每次调用的皮秒数并更新设备的速率表。在
 * panvk_reset_cmdbuf 与 panvk_destroy_cmdbuf 里、内存池回收之前调用：时间戳写在
 * desc 池的内存里，池一回收就没了。没有记录时什么都不做。 */
void panvk_per_arch(cmd_split_harvest)(struct panvk_cmd_buffer *cmdbuf);

#if PAN_ARCH == 10
/* Match against all possible iter_sb values. The constant iter_sb value for
 * the current match arm is in '__val'. */
#define cs_match_iter_sb(__b, __val, __iter_sb, __scratch)                     \
   cs_match(__b, __iter_sb, __scratch)                                         \
      for (unsigned __val = 0; __val < PANVK_SB_ITER_COUNT; __val++)           \
         cs_case(__b, SB_ITER(__val))
#endif

#if PAN_ARCH >= 11
struct cs_iter_sb_update_ctx {
   struct cs_builder *b;
   uint16_t all_iters_mask;

   struct {
      struct cs_index next_sb;
      struct cs_index sb_mask;
   } regs;
};

static inline struct cs_iter_sb_update_ctx
cs_iter_sb_update_start(struct panvk_cmd_buffer *cmdbuf,
                        enum panvk_subqueue_id subqueue,
                        struct cs_index scratch_regs)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   struct cs_builder *b = panvk_get_cs_builder(cmdbuf, subqueue);
   struct cs_index next_sb = cs_extract32(b, scratch_regs, 0);
   struct cs_iter_sb_update_ctx ctx = {
      .b = b,
      .all_iters_mask = dev->csf.sb.all_iters_mask,
      .regs = {
         .next_sb = next_sb,
         .sb_mask = cs_extract32(b, scratch_regs, 1),
      },
   };

   cs_next_sb_entry(b, next_sb, MALI_CS_SCOREBOARD_TYPE_ENDPOINT,
                    MALI_CS_NEXT_SB_ENTRY_FORMAT_INDEX);

   return ctx;
}

static inline void
cs_iter_sb_update_end(struct cs_iter_sb_update_ctx *ctx)
{
   struct cs_builder *b = ctx->b;
   struct cs_index next_sb = ctx->regs.next_sb;
   struct cs_index sb_mask = ctx->regs.sb_mask;
   uint16_t all_iters_mask = ctx->all_iters_mask;

   /* Setup indirect scoreboard wait mask now for indirect defer */
   cs_move32_to(b, sb_mask, 0);
   cs_bit_set32(b, sb_mask, sb_mask, next_sb);
   cs_set_state(b, MALI_CS_SET_STATE_TYPE_SB_MASK_WAIT, sb_mask);

   /* Prevent direct re-use of the current SB to avoid conflict between
    * wait(current),signal(next) (can't wait on an SB we signal).
    */
   cs_move32_to(b, sb_mask, all_iters_mask);
   cs_bit_clear32(b, sb_mask, sb_mask, next_sb);
   cs_set_state(b, MALI_CS_SET_STATE_TYPE_SB_MASK_STREAM, sb_mask);

   ctx->b = NULL;
}

#define cs_iter_sb_update(__cmdbuf, __subq, __scratch_regs, __upd_ctx)         \
   for (struct cs_iter_sb_update_ctx __upd_ctx =                               \
           cs_iter_sb_update_start(__cmdbuf, __subq, __scratch_regs);          \
        __upd_ctx.b; cs_iter_sb_update_end(&__upd_ctx))

#else
struct cs_iter_sb_update_ctx {
   struct cs_builder *b;
   uint8_t cur_sb;
   uint8_t next_sb;

   struct {
      struct cs_index next_sb;
      struct cs_index cmp_scratch;
   } regs;
};

static inline struct cs_iter_sb_update_ctx
cs_iter_sb_update_start(struct panvk_cmd_buffer *cmdbuf,
                        enum panvk_subqueue_id subqueue,
                        struct cs_index scratch_regs)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   struct cs_builder *b = panvk_get_cs_builder(cmdbuf, subqueue);
   struct cs_index next_sb = cs_extract32(b, scratch_regs, 0);
   struct cs_index cmp_scratch = cs_extract32(b, scratch_regs, 1);
   struct cs_iter_sb_update_ctx ctx = {
      .b = b,
      .regs = {
         .next_sb = next_sb,
         .cmp_scratch = cmp_scratch,
      },
   };

   cs_load32_to(b, next_sb, cs_subqueue_ctx_reg(b),
                offsetof(struct panvk_cs_subqueue_context, iter_sb));

   /* Select next scoreboard entry and wrap around if we get past the limit */
   cs_add32(b, next_sb, next_sb, 1);
   cs_add32(b, cmp_scratch, next_sb, -SB_ITER(dev->csf.sb.iter_count));

   cs_if(b, MALI_CS_CONDITION_GEQUAL, cmp_scratch) {
      cs_move32_to(b, next_sb, SB_ITER(0));
   }

   cs_store32(b, next_sb, cs_subqueue_ctx_reg(b),
              offsetof(struct panvk_cs_subqueue_context, iter_sb));
   cs_flush_stores(b);

   return ctx;
}

static inline void
cs_iter_sb_update_end(struct cs_iter_sb_update_ctx *ctx)
{
   ctx->b = NULL;
}

static void
cs_iter_sb_update_first_case(struct cs_iter_sb_update_ctx *ctx)
{
   ctx->cur_sb = PANVK_SB_ITER_COUNT - 1;
   ctx->next_sb = 0;
}

static void
cs_iter_sb_update_next_case(struct cs_iter_sb_update_ctx *ctx)
{
   ctx->cur_sb = (ctx->cur_sb + 1) % PANVK_SB_ITER_COUNT;
   ctx->next_sb++;
}

static inline bool
cs_iter_sb_update_case_preamble(struct cs_iter_sb_update_ctx *ctx)
{
   struct cs_builder *b = ctx->b;

   cs_wait_slot(b, SB_ITER(ctx->next_sb));
   cs_select_endpoint_sb(b, SB_ITER(ctx->next_sb));
   return false;
}

#define cs_iter_sb_update_case(__upd_ctx)                                      \
   cs_case(__upd_ctx.b, SB_ITER(__upd_ctx.next_sb))                            \
      for (bool __done = cs_iter_sb_update_case_preamble(&__upd_ctx); !__done; \
           __done = true)

#define cs_iter_sb_update(__cmdbuf, __subq, __scratch_regs, __upd_ctx)         \
   for (struct cs_iter_sb_update_ctx __upd_ctx =                               \
           cs_iter_sb_update_start(__cmdbuf, __subq, __scratch_regs);          \
        __upd_ctx.b; cs_iter_sb_update_end(&__upd_ctx))                        \
      cs_match((__upd_ctx).b, __upd_ctx.regs.next_sb,                          \
               __upd_ctx.regs.cmp_scratch)                                     \
         for (cs_iter_sb_update_first_case(&__upd_ctx);                        \
              __upd_ctx.next_sb < PANVK_SB_ITER_COUNT;                         \
              cs_iter_sb_update_next_case(&__upd_ctx))                         \
            cs_iter_sb_update_case(__upd_ctx)

#endif

static inline void
cs_next_iter_sb(struct panvk_cmd_buffer *cmdbuf,
                enum panvk_subqueue_id subqueue, struct cs_index scratch_regs)
{
   /* Scoreboard transitions on the fragment subqueue is more complex than just
    * updating the scoreboard slot, so make sure we never hit that path on a
    * fragment subqueue. See issue_fragment_jobs() for more details.
    */
   assert(subqueue != PANVK_SUBQUEUE_FRAGMENT);

   cs_iter_sb_update(cmdbuf, subqueue, scratch_regs, _) {
      /* We only want to move to the new scoreboard, so nothing to do here. */
   }
}

enum panvk_barrier_stage {
   PANVK_BARRIER_STAGE_FIRST,
   PANVK_BARRIER_STAGE_AFTER_LAYOUT_TRANSITION,
};

void panvk_per_arch(add_cs_deps)(
   struct panvk_cmd_buffer *cmdbuf,
   enum panvk_barrier_stage barrier_stage,
   const VkDependencyInfo *in,
   struct panvk_cs_deps *out,
   bool is_set_event, bool is_event_wait);

VkResult panvk_per_arch(cmd_prepare_exec_cmd_for_draws)(
   struct panvk_cmd_buffer *primary, struct panvk_cmd_buffer *secondary);

void panvk_per_arch(cmd_inherit_render_state)(
   struct panvk_cmd_buffer *cmdbuf, const VkCommandBufferBeginInfo *pBeginInfo);

static inline void
panvk_per_arch(calculate_task_axis_and_increment)(
   const struct panvk_shader_variant *shader,
   struct panvk_physical_device *phys_dev, const struct pan_compute_dim *wg_dim,
   unsigned *task_axis, unsigned *task_increment)
{
   /* Pick the task_axis and task_increment to maximize thread
    * utilization. */
   const struct pan_kmod_dev_props *props = &phys_dev->kmod.dev->props;
   const unsigned max_thread_cnt =
      pan_compute_max_thread_count(props, shader->info.work_reg_count);
   const unsigned threads_per_wg = shader->cs.local_size.x *
                                   shader->cs.local_size.y *
                                   shader->cs.local_size.z;
   const unsigned wg_count[3] = {wg_dim->x, wg_dim->y, wg_dim->z};
   const unsigned total_wgs = wg_dim->x * wg_dim->y * wg_dim->z;
   const unsigned total_cores = util_bitcount64(phys_dev->compute_core_mask);
   /* Split workgroups among cores evenly. */
   const unsigned wgs_per_core = DIV_ROUND_UP(total_wgs, total_cores);
   unsigned threads_per_task;
   unsigned wgs_per_task;

   if (!total_wgs) {
      *task_axis = MALI_TASK_AXIS_X;
      *task_increment = 1;
      return;
   }

   /* We used to maximize threads_per_task, but that is ideal when the system
    * has a single gpu client. When there are multiple gpu clients, we want
    * smaller threads_per_task such that cores can be more fairly shared among
    * the clients.
    */
   threads_per_task = DIV_ROUND_UP(max_thread_cnt, props->max_tasks_per_core);

   wgs_per_task = threads_per_task / threads_per_wg;
   wgs_per_task = CLAMP(wgs_per_task, 1, wgs_per_core);

   *task_axis = MALI_TASK_AXIS_X;
   *task_increment = wgs_per_task;
   for (unsigned i = 0; i < 2; i++) {
      if (*task_increment <= wg_count[i])
         break;

      (*task_axis)++;
      *task_increment /= wg_count[i];
   }

   assert(*task_axis <= MALI_TASK_AXIS_Z);
   assert(*task_increment > 0);
}

static VkPipelineStageFlags2
panvk_get_subqueue_stages(enum panvk_subqueue_id subqueue)
{
   switch (subqueue) {
   case PANVK_SUBQUEUE_VERTEX_TILER:
      /* rk3588gpu-win：几何着色器、细分着色器与变换反馈都在这条子队列上执行，
       * 带这几个阶段的屏障才会生成等待。掩码与理由见 panvk_cmd_gs_params.h
       * 的 panvk_vertex_tiler_stages。 */
      return panvk_vertex_tiler_stages();
   case PANVK_SUBQUEUE_FRAGMENT:
      return VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
             VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
             VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT |
             VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT |
             VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_RESOLVE_BIT |
             VK_PIPELINE_STAGE_2_BLIT_BIT | VK_PIPELINE_STAGE_2_CLEAR_BIT |
             VK_PIPELINE_STAGE_2_CONDITIONAL_RENDERING_BIT_EXT;
   case PANVK_SUBQUEUE_COMPUTE:
      /* 间接内存拷贝的组数与内核都在计算子队列上：命令里的 64 位大小由命令流读，
       * 拷贝由 libpan 内核做。COPY_INDIRECT 的屏障因此要换算到这条子队列；读
       * 命令数据的 access（INDIRECT_COMMAND_READ）按该阶段的读 access 过滤
       * （csf/panvk_vX_cmd_buffer.c 的 collect_cache_flush_info）。 */
      return VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
             VK_PIPELINE_STAGE_2_COPY_BIT |
             VK_PIPELINE_STAGE_2_COPY_INDIRECT_BIT_KHR |
             VK_PIPELINE_STAGE_2_CONDITIONAL_RENDERING_BIT_EXT;
   default:
      UNREACHABLE("Invalid subqueue id");
   }
}

/* 子队列覆盖的 Vulkan 阶段。按架构的那一份在 csf/panvk_vX_cmd_buffer.c，除子队列
 * 自己的阶段外，把加速结构的构建与拷贝、光追着色器、间接读与微贴图构建补进计算
 * 子队列；屏障换算与缓存刷新的阶段过滤都用它。 */
VkPipelineStageFlags2 panvk_per_arch(barrier_subqueue_stages)(
   enum panvk_subqueue_id subqueue);

/* Hint for vk_stages_to_subqueue_mask if stages refer to first or second
 * synchronization scope
 */
enum sync_scope {
   /* First scope (sometimes called 'source' in Vulkan)
    * is the first stage(s) of an execution dependency chain.
    */
   SYNC_SCOPE_FIRST,
   /* Second scope (sometimes called 'destination' in Vulkan)
    * is the second stage(s) of an execution dependency chain.
    */
   SYNC_SCOPE_SECOND,
};

static uint32_t
vk_stages_to_subqueue_mask(VkPipelineStageFlags2 vk_stages,
                           enum sync_scope scope)
{
   /* Handle other compound stages by expanding. */
   switch (scope) {
   case SYNC_SCOPE_FIRST:
      vk_stages = vk_expand_src_stage_flags2(vk_stages);
      break;
   case SYNC_SCOPE_SECOND:
      vk_stages = vk_expand_dst_stage_flags2(vk_stages);
      break;
   default:
      UNREACHABLE("Invalid sync_scope");
   }

   VkPipelineStageFlags2 flags[PANVK_SUBQUEUE_COUNT];
   for (uint32_t sq = 0; sq < PANVK_SUBQUEUE_COUNT; ++sq)
      flags[sq] = panvk_get_subqueue_stages(sq);

   uint32_t result = 0;
   if (flags[PANVK_SUBQUEUE_VERTEX_TILER] & vk_stages)
      result |= BITFIELD_BIT(PANVK_SUBQUEUE_VERTEX_TILER);

   if (flags[PANVK_SUBQUEUE_FRAGMENT] & vk_stages)
      result |= BITFIELD_BIT(PANVK_SUBQUEUE_FRAGMENT);

   if (flags[PANVK_SUBQUEUE_COMPUTE] & vk_stages)
      result |= BITFIELD_BIT(PANVK_SUBQUEUE_COMPUTE);

   return result;
}

void panvk_per_arch(emit_barrier)(struct panvk_cmd_buffer *cmdbuf,
                                  struct panvk_cs_deps deps);

/* rk3588gpu-win：时间戳结果复制第 1 步的图形源依赖：只对本命令缓冲上实际有
 * 工作/段/待处理同步的 VT/FRAG 子队列向 COMPUTE 发等待（空 VT/FRAG 不建流）。
 * 复制点与执行含副本次级命令缓冲的主命令缓冲共用。 */
void panvk_per_arch(cmd_emit_timestamp_copy_dependency)(
   struct panvk_cmd_buffer *cmdbuf);
#if PAN_ARCH >= 10

/* 把一层的增量渲染描述符整份复制到暂存描述符，再从本层的普通描述符取两项：含首发
 * 顶点的一个字，与 Tiler（平铺器描述符地址）。三个地址寄存器都指向各自描述符的
 * 起点、不带指针标记，返回时不变；scratch_registers_5 是五个可以改写的暂存寄存器。
 * 异常处理程序与通道末尾的片元作业共用。 */
void panvk_per_arch(cs_copy_ir_fbd)(
   struct cs_builder *b, bool has_zs_ext, uint32_t rt_count,
   struct cs_index layer_fbd_ptr_reg, struct cs_index ir_fbd_ptr_reg,
   struct cs_index scratch_fbd_ptr_reg, struct cs_index scratch_registers_5);

struct drm_panthor_csif_info;

/* tiler OOM 异常处理程序交接时的次序（ISS-VK-CMD-GFX-T560；各自防什么见
 * cs_emit_tiler_oom_handler 里交接循环上方的注释）。B 是缺省；A 与 OLD 只供开发板
 * 对照，由 PAN_WDDM_COHERENCY_DIAG 的 oom_order_a、oom_order_old 选
 * （lib/kmod/pan_wddm_kmod.h，取值与那里的 PAN_WDDM_COHERENCY_DIAG_OOM_ORDER_IS_*
 * 相同）。 */
enum panvk_tiler_oom_order {
   PANVK_TILER_OOM_ORDER_B = 0,
   PANVK_TILER_OOM_ORDER_A = 1,
   PANVK_TILER_OOM_ORDER_OLD = 2,
};

static inline const char *
panvk_tiler_oom_order_name(enum panvk_tiler_oom_order order)
{
   switch (order) {
   case PANVK_TILER_OOM_ORDER_A:
      return "a";
   case PANVK_TILER_OOM_ORDER_OLD:
      return "old";
   default:
      return "b";
   }
}

/* 生成一个 tiler OOM 异常处理程序（片元子队列在平铺器堆用满时执行的增量渲染）。
 * 只用命令流接口的寄存器数与迭代记分板掩码，不读设备的其余状态，单测可以在主机
 * 内存里生成同一份程序。返回程序的字节数；超出 handler_mem 的容量时构造器无效，
 * 由调用方判定。diag_enabled 为真时程序多出两段写诊断记录的指令
 * （panvk_tiler_oom_diag.h），为假时程序里没有它们。order 选交接时的次序。 */
size_t panvk_per_arch(cs_emit_tiler_oom_handler)(
   const struct drm_panthor_csif_info *csif_info, uint16_t all_iters_mask,
   struct cs_buffer handler_mem, bool has_zs_ext, uint32_t rt_count,
   bool tracing_enabled, bool diag_enabled, enum panvk_tiler_oom_order order,
   bool *valid, uint32_t *dump_region_size);
#endif /* PAN_ARCH >= 10 */

#endif /* PANVK_CMD_BUFFER_H */
