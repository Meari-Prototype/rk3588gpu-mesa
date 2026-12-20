/*
 * Copyright © 2021 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_QUEUE_H
#define PANVK_QUEUE_H

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

#include "genxml/gen_macros.h"

#include <stdint.h>

#include "util/list.h"
#include "util/macros.h"

#include "panvk_device.h"

#include "vk_queue.h"

#ifdef PAN_WDDM
/* 一次提交的标记数据，定义在 lib/kmod/pan_wddm_markers.h。本头只前置声明它：
 * 队列对象存一个指针，本头不引 kmod 的头。 */
struct pan_wddm_submit_markers;
#endif

enum panvk_subqueue_id {
   PANVK_SUBQUEUE_VERTEX_TILER = 0,
   PANVK_SUBQUEUE_FRAGMENT,
   PANVK_SUBQUEUE_COMPUTE,
   PANVK_SUBQUEUE_COUNT,
};

/* rk3588gpu-win：队列级的进度号基准账本（见 csf/panvk_cmd_query_ts.h 的
 * panvk_queue_progress）。硬件子队列 i 的进度号寄存器落后于源子队列 j 的 syncobjs
 * 实际序号的条数记在 deficit[i][j]；该子队列下次出流前补一条 prelude 流。 */
struct panvk_queue_progress {
   uint64_t deficit[PANVK_SUBQUEUE_COUNT][PANVK_SUBQUEUE_COUNT];
};

/* 一次提交分配的进度补偿 prelude 缓冲（来自设备 mempool 的独立 slice/BO）。
 * 提交在 GPU 上用单独的 timeline fence 信号；主机只在该 fence 完成后才把
 * 这块内存还给 mempool，保证同 cmdbuf 重复/并发提交不会互相覆盖字节。
 *
 * WDDM 的 GPU 信号排在上下文/组队列上、天然覆盖本次提交所有子队列，只需
 * 一个 fence_point。非 WDDM 每个实际放了 prelude 流的子队列各自发一个
 * signal-only qsubmit，subqueue_mask 记下涉及的子队列，只有这些子队列的
 * fence_points 全部到点才算完成（见 panvk_queue_prelude_retire_ready）。 */
struct panvk_queue_prelude_retire {
   struct list_head node;
   struct panvk_priv_mem mem;
   uint64_t fence_point;
   uint32_t subqueue_mask;
   uint64_t fence_points[PANVK_SUBQUEUE_COUNT];
};

static inline bool
panvk_queue_prelude_retire_ready(
   uint32_t subqueue_mask, const uint64_t fence_points[PANVK_SUBQUEUE_COUNT],
   const uint64_t completed[PANVK_SUBQUEUE_COUNT])
{
   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      if (!(subqueue_mask & BITFIELD_BIT(i)))
         continue;
      if (completed[i] < fence_points[i])
         return false;
   }
   return true;
}

struct panvk_tiler_heap {
   uint32_t chunk_size;
   struct panvk_priv_mem desc;
   struct {
      uint32_t handle;
      uint64_t dev_addr;
   } context;
};

struct panvk_subqueue {
   struct panvk_priv_mem context;
   uint32_t *reg_file;

   /* Memory to save/restore CS registers in functions/exception handlers.
    * Because registers are dumped to a fixed address rather than a moving
    * stack pointer, nested function/exception handler calls are not supported.
    */
   struct panvk_priv_mem regs_save;

   /* 增量渲染的诊断缓冲（PANVK_DEBUG=tiler_oom_diag，布局见
    * panvk_tiler_oom_diag.h）。只有片元子队列在开关打开时分配，其余为 NULL。 */
   struct panvk_priv_bo *tiler_oom_diag;

   struct {
      /* Mask of resources requested by this subqueue. */
      uint32_t mask;
      /* Address and size of the linear buffer containing REQ_RESOURCE. */
      uint32_t cs_buffer_size;
      uint64_t cs_buffer_addr;
      /* Allocation */
      struct panvk_priv_mem buf;
   } req_resource;

   struct {
      struct pan_kmod_bo *bo;
      uint64_t size;
      struct {
         uint64_t dev;
         void *host;
      } addr;
   } tracebuf;
};

struct panvk_desc_ringbuf {
   struct panvk_priv_mem syncobj;
   struct pan_kmod_bo *bo;
   uint64_t size;
   struct {
      uint64_t dev;
      void *host;
   } addr;
};

struct panvk_gpu_queue {
   struct vk_queue vk;

   /* rk3588gpu-win：Win 下复用本字段存 WDDM 上下文句柄 hContext
    *（pan_wddm_kmod_group_create 的出参，组的身份：提交/get_state/destroy
    * 都用它，见 pan_wddm_kmod.h） */
   uint32_t group_handle;
#ifndef PAN_WDDM
   uint32_t syncobj_handle;
#else
   /* rk3588gpu-win：内部时间线（vk_wddm_sync = 每队列裸 monitored fence，
    * 时间线不经过 DRM），代替 Linux 的内部 syncobj。
    * internal_point = 下一个要信号的递增值（init CS 与 force_sync 用） */
   struct vk_sync *internal_sync;
   uint64_t internal_point;

   /* 组状态查询暂时失败（判定为 PANVK_GROUP_STATE_UNKNOWN）的次数。原因日志只在
    * 第一次写出，此后只计数，销毁队列时写出总数。check_status 可能在多个线程上
    * 同时调用，按原子操作递增。 */
   uint32_t group_state_unknown_count;

   /* 这次提交的标记数据（D3D12 的 ETW 标记，模块文档
    * rk3588gpu-win/docs/d3d12/integration/etw-markers/）：由 D3D12 一侧的带标记入口在调
    * QueueSubmit2 之前记进这里，gpu_queue_submit 分包时只把它挂到最后一个提交包
    * 上，用过即清空。同一条队列的提交由 D3D12 前端串行化，因此同一时刻只有一次
    * 提交用它。Vulkan 应用不走这条路径，字段一直是空。 */
   const struct pan_wddm_submit_markers *submit_markers;

   /* 这次提交一个包也没有（标记交不出去）的次数。原因日志只在计数为 1 时写出，
    * 之后只计数；单测经 accessor 核对这个计数。 */
   uint32_t submit_markers_dropped;
#endif

   struct panvk_tiler_heap tiler_heap;
   struct panvk_desc_ringbuf render_desc_ringbuf;
   struct panvk_priv_mem syncobjs;
   struct panvk_queue_progress progress;

   /* 提交层 prelude 缓冲的回收账本：每个带 prelude 的提交在 GPU 队列上信号
    * 递增点，retired 里的内存只在对应点完成后释放。
    * 非 WDDM 每个子队列各一条时间线/递增点：prelude 流放在哪个子队列，就在
    * 哪个子队列的 signal-only qsubmit 上发信号；只收到部分子队列完成不能回收。 */
   struct {
#ifdef PAN_WDDM
      struct vk_sync *sync;
      uint64_t point;
#else
      struct vk_sync *syncs[PANVK_SUBQUEUE_COUNT];
      uint64_t points[PANVK_SUBQUEUE_COUNT];
#endif
      struct list_head retired;
   } prelude;

   /* rk3588gpu-win：这条队列的 poly heap（64 MiB）。建队列时分配、
    * 拆队列时释放；描述符与本体的地址写进该队列每条子队列的上下文
    * （csf/panvk_cmd_buffer.h 的 poly_heap_state/poly_heap_buffer），命令流在
    * 执行时从上下文取。两块都是独立的 BO，建拆配平。D3D12 在同一台内部逻辑
    * 设备上为每条命令队列建一条这样的 GPU 队列（不经 queueCount），各持一块
    * 堆，并发画几何、细分或多边形模式时互不覆盖；设备级堆已删，原因见
    * rk3588gpu-win/docs/vulkan/gs-tess-so/geometry/design.md。 */
   struct {
      struct panvk_priv_bo *buffer;
      /* struct poly_heap 描述符页：base 指向 buffer，CPU 侧诊断与将来直接取用
       * 堆的路径用；GPU 上的内核读的是各命令缓冲自己的描述符单元，其 base 由
       * 命令流从上下文的 poly_heap_buffer 补写。不用设备内存池：池的块到拆设备
       * 才释放，会让按队列建拆配平的核对多出一条常驻分配。 */
      struct panvk_priv_bo *state;
   } poly_heap;

   struct {
      struct vk_sync *sync;
      uint64_t next_value;
   } utrace;

   struct panvk_subqueue subqueues[PANVK_SUBQUEUE_COUNT];
};

VK_DEFINE_HANDLE_CASTS(panvk_gpu_queue, vk.base, VkQueue, VK_OBJECT_TYPE_QUEUE)

VkResult panvk_per_arch(create_gpu_queue)(
   struct panvk_device *dev, const VkDeviceQueueCreateInfo *create_info,
   uint32_t queue_idx, struct vk_queue **out_queue);
void panvk_per_arch(destroy_gpu_queue)(struct vk_queue *vk_queue);
VkResult panvk_per_arch(gpu_queue_submit)(struct vk_queue *vk_queue,
                                          struct vk_queue_submit *vk_submit);
#ifdef PAN_WDDM
/* 记下（markers 非空）或清空（markers 为空）这次提交的标记数据。D3D12 一侧在
 * QueueSubmit2 之前与之后各调一次；gpu_queue_submit 只读它，用过即清空。 */
void panvk_per_arch(gpu_queue_set_submit_markers)(
   struct vk_queue *vk_queue, const struct pan_wddm_submit_markers *markers);
/* 只供单测：一个包也没有而被丢弃的标记次数。 */
uint32_t panvk_per_arch(gpu_queue_submit_markers_dropped_for_test)(
   struct vk_queue *vk_queue);
#endif
VkResult panvk_per_arch(gpu_queue_check_status)(struct vk_queue *vk_queue);

/* 主机单测入口：走真实 panvk_queue_submit_init_storage/init_cmdbufs 准备一次
 * 不发 ioctl 的提交，把生成的流元数据与每个流的前 64 字节抄给调用方；
 * 供 panvk_submit_batch_test 校验 prelude 插入/容量/地址独立。 */
struct panvk_queue_submit_test_stream {
   uint32_t queue_index;
   uint32_t stream_size;
   uint64_t stream_addr;
   bool is_prelude;
   uint8_t head[64];
};

struct panvk_queue_submit_test_result {
   uint32_t stream_count;
   uint32_t prelude_count;
   struct panvk_queue_submit_test_stream streams[64];

   /* 准备完成后（清理前）的队列进度账本快照，供单测核对动态补偿账。 */
   struct panvk_queue_progress progress_after;

   /* 本次提交的 prelude 槽位上限/实际占用，以及实际放了 prelude 流的子队列
    * 集合。非 WDDM 另给出为 prelude 发出的 signal-only qsubmit 的 queue_index
    * 集合（prelude_signal_queue_mask）与各子队列信号点。 */
   uint32_t prelude_max_slots;
   uint32_t prelude_slots_used;
   uint32_t prelude_subqueue_mask;
   uint32_t prelude_signal_queue_mask;
   uint64_t prelude_signal_values[PANVK_SUBQUEUE_COUNT];
};

VkResult panvk_per_arch(gpu_queue_submit_prepare_for_test)(
   struct vk_queue *vk_queue, struct vk_queue_submit *vk_submit,
   struct panvk_queue_submit_test_result *out);

/* 队列丢失/等待失败/销毁路径的单测入口：向队列的 prelude 退休表加一个不持有
 * 真实内存的占位项，跑真实 panvk_queue_prelude_prune，并返回剩余退休项数。 */
void panvk_per_arch(gpu_queue_prelude_add_retire_for_test)(
   struct vk_queue *vk_queue, uint32_t subqueue_mask, uint64_t fence_point,
   const uint64_t fence_points[PANVK_SUBQUEUE_COUNT]);
uint32_t panvk_per_arch(gpu_queue_prelude_prune_for_test)(
   struct vk_queue *vk_queue, bool wait_all);
/* 单测：模拟 destroy_gpu_queue 的收尾清理（有界 prune 后无条件释放剩余退休项），
 * 返回清理后剩余退休项数。 */
uint32_t panvk_per_arch(gpu_queue_prelude_destroy_cleanup_for_test)(
   struct vk_queue *vk_queue);

/* 单测：当前仍由提交准备层持有、尚未转交 utrace 或释放的 data_storage 数。 */
uint32_t panvk_per_arch(gpu_queue_submit_utrace_storage_live_for_test)(void);

/* rk3588gpu-win：读这条队列的 poly heap 两个地址（描述符与堆本体
 * 起点）。按架构各编一份，架构不明的调用方（内部设备单测）声明各架构原型后经
 * panvk_arch_dispatch 调；queue 不是 GPU 队列时两个出参都写 0。 */
void panvk_per_arch(gpu_queue_poly_heap_addrs)(const struct vk_queue *vk_queue,
                                               uint64_t *state,
                                               uint64_t *buffer);

struct panvk_bind_queue {
   struct vk_queue vk;

   uint32_t syncobj_handle;
};

VK_DEFINE_HANDLE_CASTS(panvk_bind_queue, vk.base, VkQueue, VK_OBJECT_TYPE_QUEUE)

VkResult panvk_per_arch(create_bind_queue)(
   struct panvk_device *dev, const VkDeviceQueueCreateInfo *create_info,
   uint32_t queue_idx,struct vk_queue **out_queue);
void panvk_per_arch(destroy_bind_queue)(struct vk_queue *vk_queue);
VkResult panvk_per_arch(bind_queue_submit)(struct vk_queue *vk_queue,
                                           struct vk_queue_submit *vk_submit);
VkResult panvk_per_arch(bind_queue_check_status)(struct vk_queue *vk_queue);

#endif
