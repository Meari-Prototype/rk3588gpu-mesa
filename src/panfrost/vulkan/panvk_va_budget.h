/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-DEV-MEM

/*
 * rk3588gpu-win：GPU 虚拟地址（VA）预算的两件事——
 *   1. 命令缓冲里 WLS（工作组共享内存）的复用环；
 *   2. 显存分配失败时写到标准错误的诊断行。
 * 只依赖标准头、vulkan_core.h、kmod 的失败原因头（它也只依赖标准头）与 util/vma，
 * 主机单测直接包含本文件。
 */

#ifndef PANVK_VA_BUDGET_H
#define PANVK_VA_BUDGET_H

#include <assert.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include <vulkan/vulkan_core.h>

/* 相对路径：panvk_va_replay_test 等不带 panfrost 内部 include 路径的 host 单测
 * 也要能直接包含本头 */
#include "../lib/kmod/pan_kmod_alloc_failure.h"
#include "util/vma.h"

/* 环的槽数上限，等于 v10 迭代器计分板的格数上限（PANVK_SB_ITER_COUNT） */
#define PANVK_WLS_RING_MAX_SLOTS 5

/* rk3588gpu-win：独立数据 VA 堆（device->as.data_heap）最多按需申请几个 4 GiB
 * 整窗。4 个窗 = 16 GiB，覆盖本机 12 GiB 物理内存 3/4 报出的 9169 MiB 显存堆
 * 加上碎片；共享窗口池有 64 个窗（PAN_WDDM_VA_WINDOW_MAX），单设备上限取 4 个
 * 不会把整池撑爆（同进程 9 个逻辑设备最多 36 个数据窗，且按需才申请）。 */
#define PANVK_AS_DATA_WINDOW_MAX 4u

/* 数据窗申请回调：成功回 0 并写出新窗 [*out_start, *out_start + *out_size)；
 * 后端不支持（退路 [1 GiB, 4 GiB) 单窗、非 WDDM）回 PANVK_DATA_WINDOW_UNSUPPORTED；
 * 其它失败回别的负值。 */
#define PANVK_DATA_WINDOW_UNSUPPORTED (-1)
typedef int (*panvk_va_window_grow_fn)(void *data, uint64_t *out_start,
                                       uint64_t *out_size);

/*
 * 独立数据 VA 堆的纯策略（panvk_device.h 的 panvk_as_alloc_data、
 * panvk_as_free 用同一份状态与函数，主机单测直接驱动它）：
 *   - heap 是 util_vma_heap，初始为空；首次分配时 alloc 返回 0，向 grow 申请
 *     第 1 个 4 GiB 窗并灌进 heap 后重试；heap 装不下时同样按需再申请下一个窗；
 *   - 窗数封顶 PANVK_AS_DATA_WINDOW_MAX；kmod 回 UNSUPPORTED 时记下
 *     unsupported，此后不再尝试扩窗，由调用方回退走原 as.heap（同窗内部堆）；
 *   - 分配出来的每个窗起始与大小记在 window_start/window_size 里，释放时按
 *     地址判定回 data_heap（panvk_data_va_contains），不依赖调用方记来源。
 */
struct panvk_data_heap {
   uint64_t window_start[PANVK_AS_DATA_WINDOW_MAX];
   uint64_t window_size[PANVK_AS_DATA_WINDOW_MAX];
   uint32_t windows;
   uint64_t size;      /* 灌入数据堆的总字节数（= 全部窗口大小之和） */
   uint64_t peak;      /* 数据堆已用量峰值（= size - heap.free_size 的最大值） */
   bool unsupported;   /* grow 回过 UNSUPPORTED：回退 as.heap，不再申请数据窗 */
   /* 扩窗失败退避：EXHAUSTED 等非 UNSUPPORTED 失败可能随别的设备释放窗而恢复，
    * 不能永久放弃，但也不能每次 vkAllocateMemory 都去 kmod 扫一遍 64 槽窗口表
    * 并刷日志。grow_failures 记连续失败次数，grow_skip 是还要跳过的可扩窗
    * 分配次数（1、3、7、… 递增封顶 255），成功一次即清零 */
   uint32_t grow_failures;
   uint32_t grow_skip;
};

static inline bool
panvk_data_va_contains(const struct panvk_data_heap *st, uint64_t address,
                       uint64_t size)
{
   for (uint32_t i = 0; i < st->windows; i++) {
      const uint64_t ws = st->window_start[i];
      const uint64_t wz = st->window_size[i];

      if (ws && address >= ws && size <= wz &&
          address - ws <= wz - size)
         return true;
   }
   return false;
}

/* 从数据堆（heap 是 device->as.data_heap）分配一段；装不下或首次分配时向 grow
 * 要新 4 GiB 窗灌进来再试。*out_windows_grown（可为 NULL）回本次新申请到的窗数。
 * 返回 0 表示数据堆不可用或窗用尽/装不下，调用方回退走 as.heap。 */
static inline uint64_t
panvk_data_va_alloc(struct util_vma_heap *heap, struct panvk_data_heap *st,
                    uint64_t size, uint64_t alignment,
                    panvk_va_window_grow_fn grow, void *grow_data,
                    uint32_t *out_windows_grown)
{
   if (out_windows_grown)
      *out_windows_grown = 0;

   uint64_t address = util_vma_heap_alloc(heap, size, alignment);

   while (!address && !st->unsupported &&
          st->windows < PANVK_AS_DATA_WINDOW_MAX) {
      if (st->grow_skip) {
         st->grow_skip--;
         break;
      }

      uint64_t ws = 0, wz = 0;
      int ret = grow ? grow(grow_data, &ws, &wz)
                     : PANVK_DATA_WINDOW_UNSUPPORTED;

      if (ret == PANVK_DATA_WINDOW_UNSUPPORTED) {
         st->unsupported = true;
         st->grow_skip = 0;
         break;
      }
      if (ret != 0 || !ws || !wz) {
         /* 非 UNSUPPORTED 失败（EXHAUSTED / 暂时失败）：退避，后面的分配先
          * 回退 as.heap，过 grow_skip 次才再向 kmod 试一次 */
         st->grow_failures++;
         const uint32_t shift = st->grow_failures < 8 ? st->grow_failures : 8;

         st->grow_skip = (1u << shift) - 1u;
         break;
      }
      st->grow_failures = 0;
      st->grow_skip = 0;
      /* 把 kmod 给的新整窗灌进数据堆，重试本次分配 */
      util_vma_heap_free(heap, ws, wz);
      st->window_start[st->windows] = ws;
      st->window_size[st->windows] = wz;
      st->windows++;
      st->size += wz;
      if (out_windows_grown)
         (*out_windows_grown)++;
      address = util_vma_heap_alloc(heap, size, alignment);
   }

   if (address) {
      const uint64_t used = st->size - heap->free_size;

      if (used > st->peak)
         st->peak = used;
   }
   return address;
}

/* rk3588gpu-win：physical device 报的 memoryHeaps[0].size 上限 = 单设备实际最大
 * 可达 GPU VA 容量，can_grow 来自 kmod 的扩窗能力判断
 * （pan_kmod_dev_can_add_va_windows）：
 *   - 退路/单窗模式（user_va_size < 一整窗）：query_user_va_range 报的那一整段
 *     （退路 [1 GiB, 4 GiB) = 3 GiB），不能扩窗；
 *   - 整窗模式、无扩窗能力（没有预留入口/回调缺失）：只有首窗的可用部分
 *     （user_va_size 减底部 32 MiB 保留区，4 GiB 窗即 0xfe000000 = 4064 MiB）；
 *   - 整窗模式且有扩窗能力：首窗可用部分 + 数据堆最多 data_window_max 个整窗。 */
static inline uint64_t
panvk_va_heap_cap(uint64_t user_va_size, uint32_t data_window_max,
                  bool can_grow)
{
   const uint64_t window = 4ull * 1024 * 1024 * 1024;
   const uint64_t bottom = 32ull * 1024 * 1024;

   if (user_va_size < window)
      return user_va_size;
   const uint64_t first = user_va_size - bottom;

   if (!can_grow)
      return first;
   return first + (uint64_t)data_window_max * window;
}

/*
 * 判断一个子队列上带 WLS 的派发是否使用 WLS 复用环。
 * subqueue 取 CSF 的 panvk_subqueue_id：0 = 顶点/分块，1 = 片元，2 = 计算。
 * 返回 true 表示使用环；其他子队列与未知编号返回 false，每次单独分配。
 * 调用方：dispatch_precomp 直接调用；panvk_wls_alloc_for_subqueue() 用它选路。
 * 主机单测调用同一函数，无需复制选路逻辑。
 *
 * 约束：PANVK_SUBQUEUE_COMPUTE 必须等于 2。本头文件供主机单测使用，不包含
 * csf/panvk_queue.h，因此直接写编号 2。csf/panvk_vX_cmd_dispatch.c 的
 * cmd_dispatch_prepare_tls() 中有 STATIC_ASSERT(PANVK_SUBQUEUE_COMPUTE == 2)，
 * 枚举值改变时编译失败。
 */
static inline bool
panvk_wls_subqueue_uses_ring(unsigned subqueue)
{
   return subqueue == 2; /* PANVK_SUBQUEUE_COMPUTE */
}

struct panvk_wls_ring {
   /* 下一次带 WLS 的派发用的槽 */
   uint32_t next;
   struct {
      uint64_t dev_addr;
      uint64_t size;
   } slots[PANVK_WLS_RING_MAX_SLOTS];
};

typedef uint64_t (*panvk_wls_alloc_fn)(void *data, uint64_t size);

/*
 * 为一次带 WLS 的派发选槽，返回槽号。*need_alloc 为 true 时，调用者要为该槽
 * 新分配 size 字节，再用 panvk_wls_ring_set() 记回槽里。
 *
 * 为什么同一个槽可以复用：v10 上计算子队列的每个作业运行前都把迭代器计分板
 * 推进一格，并先等这一格上的旧作业结束（cs_iter_sb_update 里的 cs_wait_slot）。
 * 格数为 ring_len 时，第 i 个作业开始前，第 i - ring_len 个及更早的作业都已
 * 结束。本环按录制顺序轮转、槽数等于格数，所以同一个槽的上一个用户与本次之间
 * 至少隔 ring_len 个作业，必然已经结束。不带 WLS 的作业也推进计分板，只会让间隔
 * 更大。命令缓冲结束时 finish_cs 等全部计分板，环不跨命令缓冲。
 */
static inline unsigned
panvk_wls_ring_pick(struct panvk_wls_ring *ring, unsigned ring_len,
                    uint64_t size, bool *need_alloc)
{
   /* 槽数少于计分板格数会缩短间隔，复用就不安全了，所以这里断言而不是截断 */
   assert(ring_len > 0 && ring_len <= PANVK_WLS_RING_MAX_SLOTS);

   unsigned slot = ring->next % ring_len;

   ring->next = (slot + 1) % ring_len;
   *need_alloc = ring->slots[slot].size < size;
   return slot;
}

static inline void
panvk_wls_ring_set(struct panvk_wls_ring *ring, unsigned slot,
                   uint64_t dev_addr, uint64_t size)
{
   ring->slots[slot].dev_addr = dev_addr;
   ring->slots[slot].size = size;
}

/*
 * 为一次带 WLS 的派发取得 WLS 的 GPU 地址，分配失败时返回 0。
 * 这是 CSF 派发使用的完整分配分支：subqueue 使用环时从环中选槽，槽的大小不足时
 * 调用 alloc 换块；其他子队列每次调用 alloc 单独分配。
 * 分配函数以回调传入。生产路径传入 panvk_alloc_wls()（csf/panvk_vX_cmd_dispatch.c），
 * 从命令缓冲的 tls_pool 分配；主机单测传入自己的分配函数，无需创建命令缓冲与设备，
 * 即可执行同一分支。
 *
 * *out_size 交回这块的字节数，不是本次要的 size：环里已有的槽只增不减，复用时交回
 * 的旧槽比 size 大，而硬件按描述符排的布局是固定的。调用方拿它核覆盖与写诊断行
 * （TLS 一侧按实际 BO 大小核，见 csf/panvk_vX_cmd_buffer.c 的 get_shared_tls），
 * 两个口径要一致。*out_size 可以为 NULL。
 *
 * 它报的数是「环槽里记下的分配字节数」（或单独分配时的请求字节数），不是从 BO 头里
 * 读回来的真实大小。「记录值 ≤ 真实可用字节数」这条由下面三处保证，改任何一处都要
 * 重新核这条前提，否则覆盖核对会把装不下的块当成装得下：
 *   - panvk_alloc_wls()（csf/panvk_vX_cmd_dispatch.c 的 WLS 环分配回调）调
 *     panvk_cmd_alloc_from_pool()（panvk_cmd_alloc.h），后者把 size 原样交给
 *     pan_pool_alloc_aligned(pool, size, alignment)；
 *   - 池的那一份实现在 panvk_mempool.c 的 panvk_pool_alloc_mem()：当前 BO 装不下
 *     （offset + size > pan_kmod_bo_size(bo->bo)）就 panvk_pool_alloc_backing(pool,
 *     size) 换一块，新 BO 的大小是 ALIGN_POT(MAX2(slab_size, size), page)，从池里
 *     复用的空闲 BO 也要 picked_bo_sz >= bo_sz 才会被选中——所以子分配 [offset,
 *     offset + size) 一定落在一块至少装得下它的 BO 里；
 *   - 分不到时 panvk_cmd_alloc_from_pool() 在命令缓冲上记 VK_ERROR_OUT_OF_DEVICE_MEMORY，
 *     panvk_alloc_wls() 交 0，派发路径拿到 0 就 return——不会用一个比请求更小的块发作业。
 * 于是用记录值核覆盖是保守的一侧：最坏是多拒绝一次，不会漏。将来若换到会返回更小块的
 * 分配器（池按桶切分、或走别的后端），这里必须回传真实大小。
 */
static inline uint64_t
panvk_wls_alloc_for_subqueue(struct panvk_wls_ring *ring, unsigned ring_len,
                             unsigned subqueue, uint64_t size,
                             panvk_wls_alloc_fn alloc, void *alloc_data,
                             uint64_t *out_size)
{
   if (panvk_wls_subqueue_uses_ring(subqueue)) {
      bool need_alloc;
      unsigned slot = panvk_wls_ring_pick(ring, ring_len, size, &need_alloc);

      if (need_alloc) {
         uint64_t addr = alloc(alloc_data, size);
         if (!addr)
            return 0;
         panvk_wls_ring_set(ring, slot, addr, size);
      }

      if (out_size)
         *out_size = ring->slots[slot].size;

      return ring->slots[slot].dev_addr;
   }

   uint64_t addr = alloc(alloc_data, size);

   /* 单独分配：池里的子分配不小于请求（panvk_cmd_alloc_from_pool 按 4096 取整），
    * 所以请求的字节数就是这块的下界，按它核覆盖是保守的一侧 */
   if (addr && out_size)
      *out_size = size;

   return addr;
}

/* 显存分配失败的种类：每类在一个逻辑设备上只写第一次的原因行，之后只计数 */
enum panvk_alloc_fail_kind {
   /* 驱动自己的 GPU VA 堆（panvk_as_alloc）没有够大的空洞 */
   PANVK_ALLOC_FAIL_VA_HEAP,
   /* 建 BO 被内核拒绝（Windows 上是 D3DKMTCreateAllocation2 返回失败），或后端
    * 不支持请求的参数、没有给出原因 */
   PANVK_ALLOC_FAIL_BO_ALLOC,
   /* pan_kmod_vm_bind 失败（Windows 上是 MapGpuVirtualAddress / MakeResident） */
   PANVK_ALLOC_FAIL_VM_BIND,
   /* pan_kmod_bo_mmap 失败（Windows 上是 Lock2） */
   PANVK_ALLOC_FAIL_CPU_MAP,
   /* 建 BO 时 kmod 后端自己的对象从主机分配器分不出来；GPU 内存没有不足。与
    * 内核拒绝分开计数：先出现的一种不能让另一种的原因行不写 */
   PANVK_ALLOC_FAIL_BO_ALLOC_HOST,
   PANVK_ALLOC_FAIL_KIND_COUNT,
};

/* 出错时刻的 VA 堆状态。start/size/used/largest_free 是 as.heap——同窗内部
 * 堆（首 4 GiB 窗，内部对象与 WLS/TLS 都从它分配）；data_* 是 as.data_heap——
 * 独立数据堆（普通应用 vkAllocateMemory 用，按需扩窗），data_windows 是已申请
 * 的数据窗数。data_windows 与 data_size 都为 0 时诊断行不追加数据堆一段。 */
struct panvk_va_stats {
   uint64_t start;
   uint64_t size;
   uint64_t used;
   uint64_t largest_free;
   uint64_t data_used;
   uint64_t data_size;
   uint64_t data_largest_free;
   uint32_t data_windows;
};

/* 把独立数据堆的统计写进 *va（生产 path panvk_priv_bo.c 的 panvk_va_stats_now 与
 * 单测用同一份填法，四个 data_* 字段始终被赋值、不依赖调用方清零）。调用方持
 * as.lock。data_heap 为 NULL 时按空堆（已用量/空洞 0） */
static inline void
panvk_va_stats_fill_data(struct panvk_va_stats *va,
                         const struct panvk_data_heap *data,
                         struct util_vma_heap *data_heap)
{
   uint64_t free_size = 0;
   uint64_t largest = 0;

   if (data && data_heap) {
      free_size = data_heap->free_size;
      largest = free_size
                   ? util_vma_heap_get_max_free_continuous_size(data_heap)
                   : 0;
   }
   va->data_windows = data ? data->windows : 0;
   va->data_size = data ? data->size : 0;
   va->data_used = va->data_size >= free_size ? va->data_size - free_size : 0;
   va->data_largest_free = largest;
}

static inline const char *
panvk_alloc_fail_kind_name(enum panvk_alloc_fail_kind kind)
{
   switch (kind) {
   case PANVK_ALLOC_FAIL_VA_HEAP:
      return "va_heap";
   case PANVK_ALLOC_FAIL_BO_ALLOC:
      return "bo_alloc";
   case PANVK_ALLOC_FAIL_VM_BIND:
      return "vm_bind";
   case PANVK_ALLOC_FAIL_CPU_MAP:
      return "cpu_map";
   case PANVK_ALLOC_FAIL_BO_ALLOC_HOST:
      return "bo_alloc_host";
   default:
      return "unknown";
   }
}

/* 设备内存不足一类的诊断行：reason 是"哪一步失败与底层返回值"的文字 */
static inline int
panvk_format_device_alloc_failure(char *buf, size_t buf_size,
                                  enum panvk_alloc_fail_kind kind,
                                  const char *what, uint64_t size,
                                  uint64_t align, const char *reason,
                                  const struct panvk_va_stats *va)
{
   int n = snprintf(buf, buf_size,
                    "panvk: out of device memory: %s needs 0x%" PRIx64
                    " bytes (align 0x%" PRIx64 "): %s; GPU VA used 0x%" PRIx64
                    " of 0x%" PRIx64 " [0x%" PRIx64 ", 0x%" PRIx64
                    "), largest free block 0x%" PRIx64
                    "; first %s failure on this device, later ones are counted",
                    what ? what : "unnamed allocation", size, align, reason,
                    va->used, va->size, va->start, va->start + va->size,
                    va->largest_free, panvk_alloc_fail_kind_name(kind));

   /* 有数据堆（as.data_heap）信息时追加一段，与上面 as.heap（同窗内部堆）的
    * 用量分开写，读日志的人一眼看出 OOM 卡在哪个堆、数据窗申请了几个 */
   if ((va->data_windows || va->data_size) && n > 0 &&
       (size_t)n < buf_size) {
      n += snprintf(buf + n, buf_size - (size_t)n,
                    "; data VA heap used 0x%" PRIx64 " of 0x%" PRIx64
                    " (%" PRIu32 " window(s)), largest free 0x%" PRIx64,
                    va->data_used, va->data_size, va->data_windows,
                    va->data_largest_free);
   }
   return n;
}

/*
 * 拼诊断行（建 BO 以外的三种；建 BO 失败用 panvk_format_bo_alloc_failure）。
 * 一行写全：哪个池或对象、请求的大小与对齐、哪一步失败与底层返回值、VA 已用量
 * 与上限、最大空洞。输出经 ssh 取回，只用英文。
 */
static inline int
panvk_format_alloc_failure(char *buf, size_t buf_size,
                           enum panvk_alloc_fail_kind kind, const char *what,
                           uint64_t size, uint64_t align, int ret,
                           const struct panvk_va_stats *va)
{
   char reason[160];

   switch (kind) {
   case PANVK_ALLOC_FAIL_VA_HEAP:
      snprintf(reason, sizeof(reason),
               "GPU VA heap has no free block that large "
               "(util_vma_heap_alloc returned 0)");
      break;
   case PANVK_ALLOC_FAIL_VM_BIND:
      snprintf(reason, sizeof(reason),
               "pan_kmod_vm_bind returned %d "
               "(the kmod backend line above has the OS status)", ret);
      break;
   case PANVK_ALLOC_FAIL_CPU_MAP:
      snprintf(reason, sizeof(reason),
               "pan_kmod_bo_mmap failed "
               "(the kmod backend line above has the OS status)");
      break;
   default:
      snprintf(reason, sizeof(reason), "unknown failure %d", ret);
      break;
   }

   return panvk_format_device_alloc_failure(buf, buf_size, kind, what, size,
                                            align, reason, va);
}

/* 建 BO 失败按 kmod 后端给出的原因归到哪个计数种类 */
static inline enum panvk_alloc_fail_kind
panvk_bo_alloc_fail_kind(const struct pan_kmod_alloc_failure *why)
{
   return why->reason == PAN_KMOD_ALLOC_FAIL_HOST_MEMORY
             ? PANVK_ALLOC_FAIL_BO_ALLOC_HOST
             : PANVK_ALLOC_FAIL_BO_ALLOC;
}

/* 建 BO 失败按原因应当返回的错误码。内核设备已移除的判断不在这里：调用方把
 * 这个值交给 panvk_kmod_error，由它先查设备是否已移除。 */
static inline VkResult
panvk_bo_alloc_fail_result(const struct pan_kmod_alloc_failure *why)
{
   return why->reason == PAN_KMOD_ALLOC_FAIL_HOST_MEMORY
             ? VK_ERROR_OUT_OF_HOST_MEMORY
             : VK_ERROR_OUT_OF_DEVICE_MEMORY;
}

/*
 * 拼建 BO 失败的诊断行。原因取自 kmod 后端交来的 *why，一行里写出对象、字节数
 * 与取值，读者不必再去找后端的那一行：
 *   - 主机分配失败：写主机内存不足、分不出的对象与它的字节数。GPU 内存与 VA
 *     都没有不足，所以不写 VA 用量，也不提 OS 状态（没有调用内核）。
 *   - 内核拒绝：写设备内存不足、失败的内核调用与它返回的 OS 状态。
 *   - 后端不支持请求的参数、后端没有给出原因：各自如实写。
 */
static inline int
panvk_format_bo_alloc_failure(char *buf, size_t buf_size, const char *what,
                              uint64_t size,
                              const struct pan_kmod_alloc_failure *why,
                              const struct panvk_va_stats *va)
{
   const enum panvk_alloc_fail_kind kind = panvk_bo_alloc_fail_kind(why);
   const char *obj = why->what ? why->what : "unnamed";
   char reason[160];

   switch (why->reason) {
   case PAN_KMOD_ALLOC_FAIL_HOST_MEMORY:
      return snprintf(buf, buf_size,
                      "panvk: out of host memory: %s needs 0x%" PRIx64
                      " bytes of GPU memory, but the host allocator returned "
                      "NULL for the %" PRIu64 "-byte %s object that "
                      "pan_kmod_bo_alloc needs; first %s failure on this "
                      "device, later ones are counted",
                      what ? what : "unnamed allocation", size,
                      why->host_size, obj, panvk_alloc_fail_kind_name(kind));
   case PAN_KMOD_ALLOC_FAIL_OS_STATUS:
      snprintf(reason, sizeof(reason),
               "pan_kmod_bo_alloc failed: %s returned OS status 0x%08" PRIX32,
               obj, why->os_status);
      break;
   case PAN_KMOD_ALLOC_FAIL_UNSUPPORTED:
      snprintf(reason, sizeof(reason),
               "pan_kmod_bo_alloc refused the request: the kmod backend does "
               "not support %s", obj);
      break;
   default:
      snprintf(reason, sizeof(reason),
               "pan_kmod_bo_alloc returned NULL (the kmod backend gave no "
               "reason)");
      break;
   }

   return panvk_format_device_alloc_failure(buf, buf_size, kind, what, size,
                                            0, reason, va);
}

#endif
