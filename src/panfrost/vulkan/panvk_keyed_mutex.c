/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-DEV-W32X

/*
 * VK_KHR_win32_keyed_mutex 的提交包装（说明见 panvk_keyed_mutex.h）。
 *
 * 一次调用分三步：
 *
 * 1. 核对。逐项核结构与对象，再按项序模拟持有状态：取得的对象此前不能已被
 *    持有，释放的对象此前必须已被持有（此前的提交取得，或本次调用里更早的项
 *    取得）。本次调用里前一项按键 K 释放、后一项又按同一键 K 取得同一对象时，
 *    两步合成"继续持有"，不调内核：后一项的取得要等前一项的释放，不能提前到
 *    提交之前做。键不同时，后一项的取得要等别的持有方在
 *    中间按 K1 取得、按 K2 释放，同样不能提前：调用在后一项之前切成一个新的
 *    阶段，前一项的释放在前一个阶段里做完，后一项的取得在新阶段开始时做。规范
 *    不禁止这种用法 [参考: ext-src/vulkan-docs/chapters/cmdbuffers.adoc:
 *    2873-2925]。任何一条不合格都不调内核原语。
 * 2. 取得。每个阶段开始时按项序、项内按 pAcquireSyncs 的次序取得这个阶段的全部
 *    键，期间不持锁（取得可能等到超时，持锁会挡住另一个线程的释放）。任何一把
 *    取得失败，这个阶段已取得的按原键、原值释放，这个阶段一项都不提交。
 * 3. 逐项提交。连续不带结构的项合成一段；带结构的项单独一段，次序为：在本
 *    队列的上下文上按取得时的值排 GPU 等待 -> 提交 -> 对每个释放对象排 GPU
 *    信号到取得值加一 -> CPU 释放。释放必须在 GPU 信号排进之后：释放早于信号
 *    时，下一个取得方在本次工作完成之前就能访问，而且它等的那个值没有信号能
 *    推到。取得在另一个队列上的对象，信号之前先在本队列上 GPU 等待取得队列
 *    记下的提交点：旧式栅栏的信号只排在本上下文已提交的工作之后，管不到另一个
 *    上下文上的工作。调用结束时仍持有的对象记下本队列与本次提交之后的内部
 *    时间线点，供之后在别的队列上释放时等待。
 *
 * 失败的收尾：
 * - 核对失败，或第一个阶段的取得失败：什么都没提交，返回 VK_ERROR_UNKNOWN
 *   （设备移除为 VK_ERROR_DEVICE_LOST）。取得超时不回 VK_TIMEOUT：它不是
 *   vkQueueSubmit 的返回码，应用会把它当作提交成功。
 * - 互斥已被前一个持有方遗弃（kmod 回 -EOWNERDEAD）按取得失败处理，走上一条或
 *   下面"已经提交了一段之后的失败"一条，不另设收尾：被遗弃的那一把不排 GPU
 *   等待、不排 GPU 信号、不调内核释放、不置持有，也不按交回的值伪造等待值或
 *   信号值。理由：遗弃之后内核交回的 FenceValue 恒为 0，不是同步对象的当前值，
 *   而且之后每一次取得都回遗弃状态，另一个句柄同时也能"取得"，互斥已不成立；
 *   D3D11 运行时在 AcquireSync 回 WAIT_ABANDONED 之后同样不等待、不发信号、不
 *   释放（ReleaseSync 回 DXGI_ERROR_INVALID_CALL）。DXGI 文档要求应用重建：
 *   "The shared surface and keyed mutex are no longer in a consistent state.
 *   If AcquireSync returns this value, you should release and recreate both
 *   the keyed mutex and the shared surface." [参考: ext-src/ms-keyed-mutex-
 *   docs/nf-dxgi-idxgikeyedmutex-acquiresync.md:84-85]。VK_KHR_win32_keyed_mutex
 *   没有为取得失败另定返回码；遗弃不是内存不足，也不是应用的错误用法，设备仍
 *   可用，因此第一个阶段回 VK_ERROR_UNKNOWN（"an unexpected error occurs that
 *   cannot be attributed to valid behavior of the application and
 *   implementation" [参考: ext-src/vulkan-docs/chapters/fundamentals.adoc:
 *   1524-1528]）。
 * - 第一段的 GPU 等待或提交失败：同样什么都没提交，已取得的全部释放，返回
 *   等待失败的映射或提交自己的返回码。提交失败的那一项的 GPU 等待已排在上下文
 *   上，它取得的对象先排 GPU 信号到取得值加一、再按原键与这个值释放，让下一个
 *   取得方等的值有信号推到。
 * - 已经提交了一段之后的失败（含后面阶段的取得失败）：已提交的段不能撤回。其后
 *   的项不再提交，它们取得的键释放；已提交的项里合成"继续持有"而接手的项没有
 *   提交的，补做那次释放；返回 VK_ERROR_DEVICE_LOST，原因行写已提交的段数。
 *   提交之后的信号、释放或跨队列等待失败同样返回 VK_ERROR_DEVICE_LOST：工作已经
 *   排进，状态无法恢复。
 * - 返回 VK_ERROR_DEVICE_LOST 之前都把队列置为设备丢失（ops->set_lost）。应用
 *   的 VkFence 挂在最后一段上，那一段可能没有提交；vkWaitForFences 只在设备
 *   已丢失时提前返回（vk_common_WaitForFences 先查 vk_device_is_lost），不置
 *   丢失时应用按 UINT64_MAX 等待会一直等下去。规范：返回 VK_ERROR_DEVICE_LOST
 *   之后逻辑设备即视为丢失；设备丢失时 vkWaitForFences 等无限等待的命令必须在
 *   有限时间内返回 [参考: ext-src/vulkan-docs/chapters/devsandqueues.adoc:
 *   3449-3450、3496-3504]。
 *
 * 持有状态与内核取得、释放的次序：释放时先在锁内清掉持有状态，再调内核释放；
 * 内核释放失败时把清掉的状态写回（期间没有别的线程能按内核取得它）。反过来先
 * 释放再清状态时，另一个线程可能在两步之间取得并写下自己的持有，随即被清掉。
 * 内核释放回遗弃一段的状态 0x80～0xBF（持有方遗弃过的互斥回 STATUS_ABANDONED）
 * 时互斥已经放开，按已释放处理，不写回，写一行警告；其余非 0 状态（失败类，以及
 * STATUS_TIMEOUT、STATUS_PENDING 等其余成功类状态）都算释放失败（状态归类见
 * pan_wddm_keyed_mutex_status.h）。
 *
 * 拒绝与失败都写原因（对象、键、取值与返回码），同一原因只写第一次，之后计数；
 * 取得遇到遗弃同样按这一条写。释放回遗弃状态的警告行例外：前 10 次每次都写，
 * 并写出累计次数。
 */

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <vulkan/vulkan_core.h>
#include <vulkan/vulkan_win32.h>

#include <errno.h>
#include <inttypes.h>
#include <string.h>

#include "vk_common_entrypoints.h"
#include "vk_queue.h"
#include "vk_semaphore.h"
#include "vk_util.h"

#include "util/log.h"
#include "util/macros.h"
#include "util/simple_mtx.h"
#include "util/stack_array.h"
#include "util/u_atomic.h"

#include "kmod/pan_wddm_fence.h"
#include "kmod/pan_wddm_xport.h"

#include "panvk_device_memory.h"
#include "panvk_keyed_mutex.h"
#include "vk_wddm_sync.h"

/* 拒绝与失败的原因分类。计数按类别，第一次写全文，之后在第 10 次与每第 100
 * 次再写，避免串行上板时同一原因把日志占满。不同队列的提交在不同线程上，计数
 * 用原子加一。 */
enum panvk_keyed_mutex_reason {
   PANVK_KEYED_MUTEX_REASON_NOT_IMPORT = 0,
   PANVK_KEYED_MUTEX_REASON_NOT_D3D11,
   PANVK_KEYED_MUTEX_REASON_NO_HANDLE,
   PANVK_KEYED_MUTEX_REASON_NO_HANDLE_RUNTIME,
   PANVK_KEYED_MUTEX_REASON_NO_HANDLE_MALFORMED,
   PANVK_KEYED_MUTEX_REASON_ARRAY,
   PANVK_KEYED_MUTEX_REASON_DUPLICATE,
   PANVK_KEYED_MUTEX_REASON_NOT_HELD,
   PANVK_KEYED_MUTEX_REASON_ALREADY_HELD,
   PANVK_KEYED_MUTEX_REASON_NO_CONTEXT,
   PANVK_KEYED_MUTEX_REASON_SUBMIT_MODE,
   PANVK_KEYED_MUTEX_REASON_HW_SCH,
   PANVK_KEYED_MUTEX_REASON_HOST_MEMORY,
   PANVK_KEYED_MUTEX_REASON_TIMEOUT,
   PANVK_KEYED_MUTEX_REASON_ACQUIRE,
   PANVK_KEYED_MUTEX_REASON_ABANDONED,
   PANVK_KEYED_MUTEX_REASON_WAIT,
   PANVK_KEYED_MUTEX_REASON_SUBMIT,
   PANVK_KEYED_MUTEX_REASON_PARTIAL,
   PANVK_KEYED_MUTEX_REASON_CROSS_QUEUE,
   PANVK_KEYED_MUTEX_REASON_MARK,
   PANVK_KEYED_MUTEX_REASON_SIGNAL,
   PANVK_KEYED_MUTEX_REASON_RELEASE,
   PANVK_KEYED_MUTEX_REASON_RELEASE_ABANDONED,
   PANVK_KEYED_MUTEX_REASON_PHASE,
   PANVK_KEYED_MUTEX_REASON_PHASE_ACQUIRE,
   PANVK_KEYED_MUTEX_REASON_COUNT,
};

static uint32_t panvk_keyed_mutex_reason_counts[PANVK_KEYED_MUTEX_REASON_COUNT];

static bool
panvk_keyed_mutex_log_due(uint32_t n)
{
   return n == 1 || n == 10 || (n % 100) == 0;
}

/* 释放回遗弃状态的警告行：前 10 次每次都写，之后每 100 次写一次 */
static bool
panvk_keyed_mutex_warn_due(uint32_t n)
{
   return n <= 10 || (n % 100) == 0;
}

#define LOG_REASON(reason, ...)                                            \
   do {                                                                    \
      uint32_t n_ =                                                        \
         p_atomic_inc_return(&panvk_keyed_mutex_reason_counts[reason]);    \
      if (panvk_keyed_mutex_log_due(n_))                                   \
         mesa_loge("panvk: VK_KHR_win32_keyed_mutex: " __VA_ARGS__);       \
   } while (0)

/* 操作已完成、但系统回了要留意的状态的一行（释放回遗弃状态）。行末写
 * 本原因的累计次数（count=），写出的次数按 panvk_keyed_mutex_warn_due */
#define LOG_WARN(reason, fmt, ...)                                         \
   do {                                                                    \
      uint32_t n_ =                                                        \
         p_atomic_inc_return(&panvk_keyed_mutex_reason_counts[reason]);    \
      if (panvk_keyed_mutex_warn_due(n_))                                  \
         mesa_logw("panvk: VK_KHR_win32_keyed_mutex: " fmt " count=%u",    \
                   __VA_ARGS__, n_);                                       \
   } while (0)

/* 不是拒绝、只说明本驱动怎样处理的一行（例如调用切成几个阶段），计数同上 */
#define LOG_NOTE(reason, ...)                                              \
   do {                                                                    \
      uint32_t n_ =                                                        \
         p_atomic_inc_return(&panvk_keyed_mutex_reason_counts[reason]);    \
      if (panvk_keyed_mutex_log_due(n_))                                   \
         mesa_logi("panvk: VK_KHR_win32_keyed_mutex: " __VA_ARGS__);       \
   } while (0)

/* 调试级的逐个取得与释放（键与排队的值）。只在 PANVK_DEBUG 打开时输出 */
#define LOG_DEBUG(...)                                                     \
   do {                                                                    \
      mesa_logd("panvk: VK_KHR_win32_keyed_mutex: " __VA_ARGS__);          \
   } while (0)

#define MEM_U64(mem) ((uint64_t)(uintptr_t)(mem))

/* 还没有提交任何一段时，原语的返回码转成 Vulkan 的结果：设备移除回设备丢失，
 * 其余（超时、互斥已被遗弃 -EOWNERDEAD、-1）回 VK_ERROR_UNKNOWN */
static VkResult
panvk_keyed_mutex_unsubmitted_result(int ret)
{
   return ret == -ENODEV ? VK_ERROR_DEVICE_LOST : VK_ERROR_UNKNOWN;
}

/* ---- 持有状态 ------------------------------------------------------------ */

/* 持有状态在锁外的一份拷贝 */
struct panvk_keyed_mutex_hold {
   bool held;
   uint64_t fence;
   uint64_t hcontext;
   struct vk_sync *queue_sync;
   uint64_t queue_point;
};

/* 锁内读一次持有状态；读完即放锁。取得与释放原语可能在锁外阻塞到超时 */
static bool
panvk_keyed_mutex_state_read(struct panvk_keyed_mutex_state *state,
                             struct panvk_keyed_mutex_hold *out)
{
   struct panvk_keyed_mutex_hold hold = { 0 };

   if (state != NULL && state->initialized) {
      simple_mtx_lock(&state->lock);
      if (state->held) {
         hold.held = true;
         hold.fence = state->fence;
         hold.hcontext = state->hcontext;
         hold.queue_sync = state->queue_sync;
         hold.queue_point = state->queue_point;
      }
      simple_mtx_unlock(&state->lock);
   }

   if (out != NULL)
      *out = hold;
   return hold.held;
}

static void
panvk_keyed_mutex_state_set_held(struct panvk_keyed_mutex_state *state,
                                 uint64_t fence,
                                 const struct panvk_keyed_mutex_ctx *ctx)
{
   if (state == NULL || !state->initialized)
      return;

   simple_mtx_lock(&state->lock);
   state->held = true;
   state->fence = fence;
   state->hcontext = ctx->hcontext;
   state->queue_sync = ctx->queue_sync;
   state->queue_point = 0;
   simple_mtx_unlock(&state->lock);
}

/* 持有改记到本队列与本队列上的点（点为 0 表示还没有信号） */
static void
panvk_keyed_mutex_state_set_queue(struct panvk_keyed_mutex_state *state,
                                  const struct panvk_keyed_mutex_ctx *ctx,
                                  uint64_t point)
{
   if (state == NULL || !state->initialized)
      return;

   simple_mtx_lock(&state->lock);
   if (state->held) {
      state->hcontext = ctx->hcontext;
      state->queue_sync = ctx->queue_sync;
      state->queue_point = point;
   }
   simple_mtx_unlock(&state->lock);
}

/* 内核释放之前调：锁内把持有状态清掉，清之前的一份写进 *prev（释放失败时按它
 * 写回） */
static void
panvk_keyed_mutex_state_take(struct panvk_keyed_mutex_state *state,
                             struct panvk_keyed_mutex_hold *prev)
{
   *prev = (struct panvk_keyed_mutex_hold){ 0 };
   if (state == NULL || !state->initialized)
      return;

   simple_mtx_lock(&state->lock);
   prev->held = state->held;
   prev->fence = state->fence;
   prev->hcontext = state->hcontext;
   prev->queue_sync = state->queue_sync;
   prev->queue_point = state->queue_point;
   state->held = false;
   state->fence = 0;
   state->hcontext = 0;
   state->queue_sync = NULL;
   state->queue_point = 0;
   simple_mtx_unlock(&state->lock);
}

/* 内核释放失败之后调：本进程在内核里仍持有它，把 take 清掉的状态写回，之后的
 * 提交仍能按持有释放它。期间别的线程不能按内核取得它，状态不会被别人写过；
 * 这里仍只在未持有时写回 */
static void
panvk_keyed_mutex_state_restore(struct panvk_keyed_mutex_state *state,
                                const struct panvk_keyed_mutex_hold *prev)
{
   if (state == NULL || !state->initialized || !prev->held)
      return;

   simple_mtx_lock(&state->lock);
   if (!state->held) {
      state->held = true;
      state->fence = prev->fence;
      state->hcontext = prev->hcontext;
      state->queue_sync = prev->queue_sync;
      state->queue_point = prev->queue_point;
   }
   simple_mtx_unlock(&state->lock);
}

/* 先清持有状态再按 key、fence 调内核释放；失败时写回。返回 0（已释放）或内核
 * 原语的负返回码（没有释放）。原语回正数（系统回遗弃一段的状态，例如持有方
 * 遗弃过的互斥回 STATUS_ABANDONED）时内核已经释放：不写回持有状态，写一行警告
 * （状态原值、取得与释放用的值、累计次数），返回 0 */
static int
panvk_keyed_mutex_release_kernel(const struct panvk_keyed_mutex_ctx *ctx,
                                 const struct panvk_keyed_mutex_ops *ops,
                                 VkDeviceMemory mem, uint32_t h_keyed_mutex,
                                 uint64_t key, uint64_t fence)
{
   struct panvk_keyed_mutex_state *state = ops->get_state(ctx, mem);
   struct panvk_keyed_mutex_hold prev;

   panvk_keyed_mutex_state_take(state, &prev);
   int ret = ops->release(ctx, h_keyed_mutex, key, fence);
   if (ret > 0) {
      LOG_WARN(PANVK_KEYED_MUTEX_REASON_RELEASE_ABANDONED,
               "memory 0x%" PRIx64 " key=0x%" PRIx64 " released with status "
               "0x%08x (the keyed mutex was abandoned by a previous owner; it "
               "is released), acquired FenceValue=%" PRIu64 " released "
               "FenceValue=%" PRIu64, MEM_U64(mem), key, (unsigned)ret,
               prev.fence, fence);
      return 0;
   }
   if (ret != 0)
      panvk_keyed_mutex_state_restore(state, &prev);
   return ret;
}

/* pNext 链上找 VkWin32KeyedMutexAcquireReleaseInfoKHR。同一链上出现两次时按
 * 规范是使用错误，这里取第一个 */
static const VkWin32KeyedMutexAcquireReleaseInfoKHR *
panvk_keyed_mutex_find_info(const void *pnext)
{
   for (const VkBaseInStructure *s = pnext; s != NULL; s = s->pNext) {
      if (s->sType ==
          VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR)
         return (const VkWin32KeyedMutexAcquireReleaseInfoKHR *)s;
   }
   return NULL;
}

/* ---- 一次调用的计划 ------------------------------------------------------ */

/* 一次取得。item 是它所在提交项的下标 */
struct panvk_keyed_mutex_acq {
   VkDeviceMemory mem;
   uint32_t h_keyed_mutex;
   uint32_t h_sync_object;
   uint64_t key;
   uint32_t timeout_ms;
   uint32_t item;
   /* 本次调用里更早的一项按同一键释放了它：持有延续，不调内核取得 */
   bool handoff;
   /* 内核取得已成功，fence 有效 */
   bool acquired;
   uint64_t fence;
};

/* 一次释放 */
struct panvk_keyed_mutex_rel {
   VkDeviceMemory mem;
   uint32_t h_keyed_mutex;
   uint32_t h_sync_object;
   uint64_t key;
   uint32_t item;
   /* 交给本次调用里后一项按同一键的取得（下标 handoff_to）：不信号、不释放 */
   bool handoff;
   uint32_t handoff_to;
};

/* 阶段：phase_first[p] 是第 p 个阶段的第一项，第 0 个阶段从第 0 项开始；每个
 * 阶段开始时取得本阶段的键（见文件开头第 1、2 步）。容量不小于提交项数 */
struct panvk_keyed_mutex_plan {
   struct panvk_keyed_mutex_acq *acq;
   uint32_t acq_count;
   struct panvk_keyed_mutex_rel *rel;
   uint32_t rel_count;
   uint32_t *phase_first;
   uint32_t phase_count;
};

/* 核对时模拟的持有状态，每个出现过的内存对象一条 */
#define PANVK_KEYED_MUTEX_NO_REL UINT32_MAX

struct panvk_keyed_mutex_sim {
   VkDeviceMemory mem;
   bool held;
   /* 本次调用里最近一次把它放掉的释放下标 */
   uint32_t last_rel;
};

/* 导入记录里没有键控互斥句柄时的拒绝行。原因按 kmod 在导入时记下的分三种：
 * 资源本来不带键控互斥；系统运行时版本不在运行时私有数据的版本表内，导入时
 * 没有按它取句柄；运行时私有数据的块不合格 */
static void
panvk_keyed_mutex_log_no_handle(const struct panvk_keyed_mutex_ctx *ctx,
                                const struct panvk_keyed_mutex_ops *ops,
                                VkDeviceMemory mem, const char *array,
                                const struct panvk_ext_mem_win32_import *import)
{
   enum panvk_keyed_mutex_reason reason;
   const char *why;

   switch (ops->get_keyed_mutex_skip(ctx, mem)) {
   case PAN_WDDM_KM_SKIP_RUNTIME_UNVERIFIED:
      reason = PANVK_KEYED_MUTEX_REASON_NO_HANDLE_RUNTIME;
      why = "the shared resource has a keyed mutex, but the import did not "
            "open it because the version of the system D3D12 runtime is not "
            "in the verified table of the runtime private data format (the "
            "import log line gives the version)";
      break;
   case PAN_WDDM_KM_SKIP_MALFORMED:
      reason = PANVK_KEYED_MUTEX_REASON_NO_HANDLE_MALFORMED;
      why = "the shared resource marks a keyed mutex, but the import did not "
            "open it because the runtime private data that carries its "
            "handles is malformed (the import log line gives the offset)";
      break;
   default:
      reason = PANVK_KEYED_MUTEX_REASON_NO_HANDLE;
      why = "the shared resource was not created with a keyed mutex";
      break;
   }

   LOG_REASON(reason,
              "memory 0x%" PRIx64 " in %s has no keyed mutex handle: %s "
              "(handleType 0x%x, h_keyed_mutex=0x%x h_sync_object=0x%x)",
              MEM_U64(mem), array, why,
              (unsigned)ops->get_handle_type(ctx, mem),
              (unsigned)import->h_keyed_mutex,
              (unsigned)import->h_sync_object);
}

/* 核对一项提交里带的结构本身：数组、每个内存对象的导入记录与句柄、同一数组
 * 内的重复。持有状态在 panvk_keyed_mutex_plan_build 里按全部项一起核 */
static VkResult
panvk_keyed_mutex_check_info(const struct panvk_keyed_mutex_ctx *ctx,
                             const struct panvk_keyed_mutex_ops *ops,
                             const VkWin32KeyedMutexAcquireReleaseInfoKHR *info)
{
   if (info->acquireCount != 0) {
      if (info->pAcquireSyncs == NULL || info->pAcquireKeys == NULL ||
          info->pAcquireTimeouts == NULL) {
         LOG_REASON(PANVK_KEYED_MUTEX_REASON_ARRAY,
                    "pAcquireSyncs, pAcquireKeys or pAcquireTimeouts is NULL "
                    "while acquireCount=%u", info->acquireCount);
         return VK_ERROR_UNKNOWN;
      }
   }

   if (info->releaseCount != 0) {
      if (info->pReleaseSyncs == NULL || info->pReleaseKeys == NULL) {
         LOG_REASON(PANVK_KEYED_MUTEX_REASON_ARRAY,
                    "pReleaseSyncs or pReleaseKeys is NULL while "
                    "releaseCount=%u", info->releaseCount);
         return VK_ERROR_UNKNOWN;
      }
   }

   for (uint32_t i = 0; i < info->acquireCount; i++) {
      VkDeviceMemory mem = info->pAcquireSyncs[i];
      const struct panvk_ext_mem_win32_import *import =
         ops->get_import(ctx, mem);

      for (uint32_t j = 0; j < i; j++) {
         if (info->pAcquireSyncs[j] == mem) {
            LOG_REASON(PANVK_KEYED_MUTEX_REASON_DUPLICATE,
                       "memory 0x%" PRIx64 " appears twice in pAcquireSyncs "
                       "(indices %u and %u)", MEM_U64(mem), j, i);
            return VK_ERROR_UNKNOWN;
         }
      }

      if (import == NULL || !import->valid) {
         LOG_REASON(PANVK_KEYED_MUTEX_REASON_NOT_IMPORT,
                    "memory 0x%" PRIx64 " is not a Win32 import, so it has no "
                    "keyed mutex", MEM_U64(mem));
         return VK_ERROR_UNKNOWN;
      }

      if (import->source != PANVK_EXT_MEM_WIN32_SOURCE_D3D_UMD) {
         LOG_REASON(PANVK_KEYED_MUTEX_REASON_NOT_D3D11,
                    "memory 0x%" PRIx64 " is not a D3D11 texture import "
                    "(source %u), which is the only source with a keyed "
                    "mutex", MEM_U64(mem), (unsigned)import->source);
         return VK_ERROR_UNKNOWN;
      }

      if (import->h_keyed_mutex == 0 || import->h_sync_object == 0) {
         panvk_keyed_mutex_log_no_handle(ctx, ops, mem, "pAcquireSyncs",
                                         import);
         return VK_ERROR_UNKNOWN;
      }
   }

   for (uint32_t j = 0; j < info->releaseCount; j++) {
      VkDeviceMemory mem = info->pReleaseSyncs[j];
      const struct panvk_ext_mem_win32_import *import =
         ops->get_import(ctx, mem);

      for (uint32_t k = 0; k < j; k++) {
         if (info->pReleaseSyncs[k] == mem) {
            LOG_REASON(PANVK_KEYED_MUTEX_REASON_DUPLICATE,
                       "memory 0x%" PRIx64 " appears twice in pReleaseSyncs "
                       "(indices %u and %u)", MEM_U64(mem), k, j);
            return VK_ERROR_UNKNOWN;
         }
      }

      if (import == NULL || !import->valid ||
          import->source != PANVK_EXT_MEM_WIN32_SOURCE_D3D_UMD) {
         LOG_REASON(PANVK_KEYED_MUTEX_REASON_NOT_D3D11,
                    "memory 0x%" PRIx64 " in pReleaseSyncs is not a D3D11 "
                    "texture import (valid=%d source=%u), so it has no keyed "
                    "mutex", MEM_U64(mem),
                    import != NULL ? (int)import->valid : 0,
                    import != NULL ? (unsigned)import->source : 0);
         return VK_ERROR_UNKNOWN;
      }

      if (import->h_keyed_mutex == 0 || import->h_sync_object == 0) {
         panvk_keyed_mutex_log_no_handle(ctx, ops, mem, "pReleaseSyncs",
                                         import);
         return VK_ERROR_UNKNOWN;
      }
   }

   return VK_SUCCESS;
}

/* 与提交项无关的核对：队列的组号、提交模式与硬件调度 */
static VkResult
panvk_keyed_mutex_check_ctx(const struct panvk_keyed_mutex_ctx *ctx,
                            const struct panvk_keyed_mutex_ops *ops)
{
   if (ctx->hcontext == 0) {
      LOG_REASON(PANVK_KEYED_MUTEX_REASON_NO_CONTEXT,
                 "the queue has no WDDM group handle, so a keyed mutex wait "
                 "cannot be queued on its context");
      return VK_ERROR_UNKNOWN;
   }

   if (ctx->queue != NULL &&
       ctx->queue->submit.mode != VK_QUEUE_SUBMIT_MODE_IMMEDIATE) {
      LOG_REASON(PANVK_KEYED_MUTEX_REASON_SUBMIT_MODE,
                 "queue submit mode is %u, not VK_QUEUE_SUBMIT_MODE_IMMEDIATE",
                 (unsigned)ctx->queue->submit.mode);
      return VK_ERROR_UNKNOWN;
   }

   /* 硬件调度打开时物理设备不报这个扩展（panvk_vX_physical_device.c）。这里
    * 只拦两种情形：应用没有启用扩展就传结构；以及建物理设备时硬件调度状态还
    * 没有确定的传输（回调传输按建上下文的结果才确定） */
   if (ops->hw_sch_enabled(ctx)) {
      LOG_REASON(PANVK_KEYED_MUTEX_REASON_HW_SCH,
                 "keyed mutex sync object is a legacy fence; hardware queues "
                 "accept monitored fences only (hcontext=0x%" PRIx64 ")",
                 ctx->hcontext);
      return VK_ERROR_UNKNOWN;
   }

   return VK_SUCCESS;
}

static struct panvk_keyed_mutex_sim *
panvk_keyed_mutex_sim_get(const struct panvk_keyed_mutex_ctx *ctx,
                          const struct panvk_keyed_mutex_ops *ops,
                          struct panvk_keyed_mutex_sim *sim,
                          uint32_t *sim_count, VkDeviceMemory mem)
{
   for (uint32_t i = 0; i < *sim_count; i++) {
      if (sim[i].mem == mem)
         return &sim[i];
   }

   struct panvk_keyed_mutex_sim *s = &sim[(*sim_count)++];

   s->mem = mem;
   s->held = panvk_keyed_mutex_state_read(ops->get_state(ctx, mem), NULL);
   s->last_rel = PANVK_KEYED_MUTEX_NO_REL;
   return s;
}

/* 第 1 步：核对全部项，按项序模拟持有状态，填出全部取得与释放。sim 的容量
 * 不小于取得与释放的总数 */
static VkResult
panvk_keyed_mutex_plan_build(const struct panvk_keyed_mutex_ctx *ctx,
                             const struct panvk_keyed_mutex_ops *ops,
                             uint32_t submitCount,
                             const VkSubmitInfo2 *pSubmits,
                             struct panvk_keyed_mutex_plan *plan,
                             struct panvk_keyed_mutex_sim *sim)
{
   for (uint32_t i = 0; i < submitCount; i++) {
      const VkWin32KeyedMutexAcquireReleaseInfoKHR *info =
         panvk_keyed_mutex_find_info(pSubmits[i].pNext);

      if (info != NULL) {
         VkResult result = panvk_keyed_mutex_check_info(ctx, ops, info);
         if (result != VK_SUCCESS)
            return result;
      }
   }

   VkResult result = panvk_keyed_mutex_check_ctx(ctx, ops);
   if (result != VK_SUCCESS)
      return result;

   uint32_t sim_count = 0;

   plan->phase_first[0] = 0;
   plan->phase_count = 1;

   for (uint32_t i = 0; i < submitCount; i++) {
      const VkWin32KeyedMutexAcquireReleaseInfoKHR *info =
         panvk_keyed_mutex_find_info(pSubmits[i].pNext);

      if (info == NULL)
         continue;

      for (uint32_t a = 0; a < info->acquireCount; a++) {
         VkDeviceMemory mem = info->pAcquireSyncs[a];
         const struct panvk_ext_mem_win32_import *import =
            ops->get_import(ctx, mem);
         struct panvk_keyed_mutex_sim *s =
            panvk_keyed_mutex_sim_get(ctx, ops, sim, &sim_count, mem);

         if (s->held) {
            LOG_REASON(PANVK_KEYED_MUTEX_REASON_ALREADY_HELD,
                       "memory 0x%" PRIx64 " is already held, so submit %u "
                       "cannot acquire it again (key=0x%" PRIx64 ")",
                       MEM_U64(mem), i, info->pAcquireKeys[a]);
            return VK_ERROR_UNKNOWN;
         }

         struct panvk_keyed_mutex_acq *e = &plan->acq[plan->acq_count];

         *e = (struct panvk_keyed_mutex_acq){
            .mem = mem,
            .h_keyed_mutex = import->h_keyed_mutex,
            .h_sync_object = import->h_sync_object,
            .key = info->pAcquireKeys[a],
            .timeout_ms = info->pAcquireTimeouts[a],
            .item = i,
         };

         if (s->last_rel != PANVK_KEYED_MUTEX_NO_REL) {
            struct panvk_keyed_mutex_rel *r = &plan->rel[s->last_rel];
            const uint32_t cur_first =
               plan->phase_first[plan->phase_count - 1];

            if (r->key == e->key) {
               r->handoff = true;
               r->handoff_to = plan->acq_count;
               e->handoff = true;
            } else if (r->item >= cur_first) {
               /* 释放在当前阶段里：取得要等别的持有方在中间接手，本项开始一个
                * 新阶段（r->item < i，本项之前的项都留在前一个阶段）。释放已在
                * 更早的阶段里做完时不用再切 */
               plan->phase_first[plan->phase_count++] = i;
               LOG_NOTE(PANVK_KEYED_MUTEX_REASON_PHASE,
                        "memory 0x%" PRIx64 " is released with key=0x%" PRIx64
                        " by submit %u and acquired with key=0x%" PRIx64
                        " by submit %u of the same call; the acquire waits for "
                        "another owner, so the call is split before submit %u "
                        "(phase %u): earlier submits are made first, and a "
                        "failure from here on returns VK_ERROR_DEVICE_LOST",
                        MEM_U64(mem), r->key, r->item, e->key, i, i,
                        plan->phase_count - 1);
            }
         }

         plan->acq_count++;
         s->held = true;
         s->last_rel = PANVK_KEYED_MUTEX_NO_REL;
      }

      for (uint32_t j = 0; j < info->releaseCount; j++) {
         VkDeviceMemory mem = info->pReleaseSyncs[j];
         const struct panvk_ext_mem_win32_import *import =
            ops->get_import(ctx, mem);
         struct panvk_keyed_mutex_sim *s =
            panvk_keyed_mutex_sim_get(ctx, ops, sim, &sim_count, mem);

         /* 规范要求释放前必须已取得 */
         if (!s->held) {
            LOG_REASON(PANVK_KEYED_MUTEX_REASON_NOT_HELD,
                       "memory 0x%" PRIx64 " is not held, so submit %u cannot "
                       "release it (key=0x%" PRIx64 ")", MEM_U64(mem), i,
                       info->pReleaseKeys[j]);
            return VK_ERROR_UNKNOWN;
         }

         plan->rel[plan->rel_count] = (struct panvk_keyed_mutex_rel){
            .mem = mem,
            .h_keyed_mutex = import->h_keyed_mutex,
            .h_sync_object = import->h_sync_object,
            .key = info->pReleaseKeys[j],
            .item = i,
         };
         s->held = false;
         s->last_rel = plan->rel_count++;
      }
   }

   return VK_SUCCESS;
}

/* ---- 第 2 步：取得 ------------------------------------------------------- */

/*
 * 放掉 item 不小于 from_item 的项里内核已取得的键（这些项没有提交）。
 * waited_item 那一项的 GPU 等待已经排在上下文上而提交失败：先排 GPU 信号到
 * 取得值加一，再按原键与这个值释放，让下一个取得方等的值有信号推到。其余按
 * 原键、原值释放（没有排等待，或排的等待会被前一个持有方的信号满足）。
 */
static void
panvk_keyed_mutex_unwind_acquired(const struct panvk_keyed_mutex_ctx *ctx,
                                  const struct panvk_keyed_mutex_ops *ops,
                                  struct panvk_keyed_mutex_plan *plan,
                                  uint32_t from_item, uint32_t waited_item)
{
   for (uint32_t k = plan->acq_count; k > 0; k--) {
      struct panvk_keyed_mutex_acq *e = &plan->acq[k - 1];

      if (!e->acquired || e->item < from_item)
         continue;

      uint64_t value = e->fence;

      if (e->item == waited_item) {
         int sret = ops->signal_legacy(ctx, e->h_sync_object, e->fence + 1);

         if (sret == 0) {
            value = e->fence + 1;
         } else {
            LOG_REASON(PANVK_KEYED_MUTEX_REASON_SIGNAL,
                       "GPU signal failed while unwinding a failed submit: "
                       "memory 0x%" PRIx64 " FenceValue=%" PRIu64 " ret=%d",
                       MEM_U64(e->mem), e->fence + 1, sret);
         }
      }

      int ret = panvk_keyed_mutex_release_kernel(ctx, ops, e->mem,
                                                 e->h_keyed_mutex, e->key,
                                                 value);

      if (ret != 0)
         LOG_REASON(PANVK_KEYED_MUTEX_REASON_RELEASE,
                    "release of a keyed mutex whose submit was not made failed: "
                    "memory 0x%" PRIx64 " key=0x%" PRIx64 " fence=%" PRIu64
                    " ret=%d", MEM_U64(e->mem), e->key, value, ret);
      e->acquired = false;
   }
}

/* 第 2 步：按项序取得 item 在 [begin, end) 里的全部键（一个阶段）。失败时这个
 * 阶段已取得的按原键、原值释放 */
static VkResult
panvk_keyed_mutex_acquire_range(const struct panvk_keyed_mutex_ctx *ctx,
                                const struct panvk_keyed_mutex_ops *ops,
                                struct panvk_keyed_mutex_plan *plan,
                                uint32_t begin, uint32_t end)
{
   for (uint32_t k = 0; k < plan->acq_count; k++) {
      struct panvk_keyed_mutex_acq *e = &plan->acq[k];
      uint64_t value = 0;

      if (e->handoff || e->item < begin || e->item >= end)
         continue;

      int ret = ops->acquire(ctx, e->h_keyed_mutex, e->key, e->timeout_ms,
                             &value);

      if (ret != 0) {
         /* 互斥已被遗弃：按取得失败处理（规则与理由见文件头"失败的收尾"）。
          * 这一把没有标为已取得，下面的收尾不释放它 */
         if (ret == -EOWNERDEAD)
            LOG_REASON(PANVK_KEYED_MUTEX_REASON_ABANDONED,
                       "memory 0x%" PRIx64 " key=0x%" PRIx64 ": keyed mutex "
                       "was abandoned by its previous owner and is no longer "
                       "consistent; the application should recreate the "
                       "shared resource and keyed mutex; submit %u and the "
                       "rest of the call are not submitted",
                       MEM_U64(e->mem), e->key, e->item);
         else if (ret == -ETIMEDOUT)
            LOG_REASON(PANVK_KEYED_MUTEX_REASON_TIMEOUT,
                       "keyed mutex acquire timed out on memory 0x%" PRIx64
                       ": key=0x%" PRIx64 " timeout=%u ms; submit %u and the "
                       "rest of the call are not submitted", MEM_U64(e->mem),
                       e->key, e->timeout_ms, e->item);
         else
            LOG_REASON(PANVK_KEYED_MUTEX_REASON_ACQUIRE,
                       "acquire failed on memory 0x%" PRIx64 ": key=0x%" PRIx64
                       " timeout=%u ms ret=%d; submit %u and the rest of the "
                       "call are not submitted", MEM_U64(e->mem), e->key,
                       e->timeout_ms, ret, e->item);
         /* 只放本阶段的：更早阶段取得的已经提交，归后面的收尾处理 */
         panvk_keyed_mutex_unwind_acquired(ctx, ops, plan, begin, UINT32_MAX);
         return panvk_keyed_mutex_unsubmitted_result(ret);
      }

      e->acquired = true;
      e->fence = value;
      LOG_DEBUG("acquire memory 0x%" PRIx64 " key=0x%" PRIx64 " fence=%" PRIu64,
                MEM_U64(e->mem), e->key, value);
   }

   /* 全部取得之后才置持有：中途失败时上面的收尾只放已取得的 */
   for (uint32_t k = 0; k < plan->acq_count; k++) {
      const struct panvk_keyed_mutex_acq *e = &plan->acq[k];

      if (e->acquired && e->item >= begin && e->item < end)
         panvk_keyed_mutex_state_set_held(ops->get_state(ctx, e->mem),
                                          e->fence, ctx);
   }

   return VK_SUCCESS;
}

/* ---- 第 3 步：逐项提交 --------------------------------------------------- */

/*
 * 一次释放：取得在另一个队列上时先 GPU 等取得队列的点；合成"继续持有"的只做
 * 这一步；其余排 GPU 信号到取得值加一，再 CPU 释放。返回 false 表示失败（已
 * 写原因），调用方按设备丢失处理。
 */
static bool
panvk_keyed_mutex_release_one(const struct panvk_keyed_mutex_ctx *ctx,
                              const struct panvk_keyed_mutex_ops *ops,
                              const struct panvk_keyed_mutex_rel *r)
{
   struct panvk_keyed_mutex_state *state = ops->get_state(ctx, r->mem);
   struct panvk_keyed_mutex_hold hold;

   if (!panvk_keyed_mutex_state_read(state, &hold)) {
      /* 核对时持有；并发下被别处改了时按未持有处理，不再调内核 */
      LOG_REASON(PANVK_KEYED_MUTEX_REASON_NOT_HELD,
                 "memory 0x%" PRIx64 " is not held when submit %u releases it "
                 "(key=0x%" PRIx64 ")", MEM_U64(r->mem), r->item, r->key);
      return false;
   }

   if (hold.hcontext != ctx->hcontext) {
      if (hold.queue_sync == NULL || hold.queue_point == 0) {
         LOG_REASON(PANVK_KEYED_MUTEX_REASON_CROSS_QUEUE,
                    "memory 0x%" PRIx64 " was acquired on context 0x%" PRIx64
                    " which recorded no submit point; the release on context "
                    "0x%" PRIx64 " does not wait for that queue",
                    MEM_U64(r->mem), hold.hcontext, ctx->hcontext);
      } else {
         int wret = ops->wait_queue(ctx, hold.queue_sync, hold.queue_point);

         if (wret != 0) {
            LOG_REASON(PANVK_KEYED_MUTEX_REASON_CROSS_QUEUE,
                       "GPU wait for the acquiring queue failed: memory 0x%"
                       PRIx64 " acquired on context 0x%" PRIx64 " point=%"
                       PRIu64 ", released on context 0x%" PRIx64 " ret=%d",
                       MEM_U64(r->mem), hold.hcontext, hold.queue_point,
                       ctx->hcontext, wret);
            /* 与信号失败同样收尾：按取得时的值释放，对方不必等一个不会到的值 */
            int ret = panvk_keyed_mutex_release_kernel(
               ctx, ops, r->mem, r->h_keyed_mutex, r->key, hold.fence);
            if (ret != 0)
               LOG_REASON(PANVK_KEYED_MUTEX_REASON_RELEASE,
                          "release after a failed cross-queue wait failed: "
                          "memory 0x%" PRIx64 " key=0x%" PRIx64
                          " fence=%" PRIu64 " ret=%d", MEM_U64(r->mem),
                          r->key, hold.fence, ret);
            return false;
         }
      }
      /* 之后本队列上的工作已排在取得队列的那个点之后 */
      panvk_keyed_mutex_state_set_queue(state, ctx, 0);
   }

   if (r->handoff) {
      LOG_DEBUG("memory 0x%" PRIx64 " key=0x%" PRIx64 " stays held for a later "
                "submit of the same call", MEM_U64(r->mem), r->key);
      return true;
   }

   uint64_t value = hold.fence + 1;
   int ret = ops->signal_legacy(ctx, r->h_sync_object, value);

   if (ret != 0) {
      LOG_REASON(PANVK_KEYED_MUTEX_REASON_SIGNAL,
                 "GPU signal failed on the legacy fence of memory 0x%" PRIx64
                 ": h_sync_object=0x%x FenceValue=%" PRIu64 " ret=%d",
                 MEM_U64(r->mem), (unsigned)r->h_sync_object, value, ret);
      /* 工作已经排进，状态无法恢复。按取得时的值释放，让对方不必等一个不会
       * 到的值 */
      ret = panvk_keyed_mutex_release_kernel(ctx, ops, r->mem, r->h_keyed_mutex,
                                             r->key, hold.fence);
      if (ret != 0)
         LOG_REASON(PANVK_KEYED_MUTEX_REASON_RELEASE,
                    "release after a failed signal failed: memory 0x%" PRIx64
                    " key=0x%" PRIx64 " fence=%" PRIu64 " ret=%d",
                    MEM_U64(r->mem), r->key, hold.fence, ret);
      return false;
   }

   ret = panvk_keyed_mutex_release_kernel(ctx, ops, r->mem, r->h_keyed_mutex,
                                          r->key, value);
   if (ret != 0) {
      LOG_REASON(PANVK_KEYED_MUTEX_REASON_RELEASE,
                 "release failed on memory 0x%" PRIx64 ": key=0x%" PRIx64
                 " fence=%" PRIu64 " ret=%d", MEM_U64(r->mem), r->key, value,
                 ret);
      return false;
   }

   LOG_DEBUG("release memory 0x%" PRIx64 " key=0x%" PRIx64 " fence=%" PRIu64,
             MEM_U64(r->mem), r->key, value);
   return true;
}

/*
 * item 小于 end_item 的项（已提交）取得、调用结束时仍持有的对象：在本队列的
 * 上下文上把内部时间线信号到下一个点，记进持有状态，之后在别的队列上释放时
 * 先等这个点。返回 false 表示信号失败（已写原因）。
 */
static bool
panvk_keyed_mutex_finish_holds(const struct panvk_keyed_mutex_ctx *ctx,
                               const struct panvk_keyed_mutex_ops *ops,
                               const struct panvk_keyed_mutex_plan *plan,
                               uint32_t end_item)
{
   bool need = false;

   for (uint32_t k = 0; k < plan->acq_count; k++) {
      const struct panvk_keyed_mutex_acq *e = &plan->acq[k];
      struct panvk_keyed_mutex_hold hold;

      if (e->item >= end_item || (!e->acquired && !e->handoff))
         continue;
      if (panvk_keyed_mutex_state_read(ops->get_state(ctx, e->mem), &hold) &&
          hold.hcontext == ctx->hcontext && hold.queue_point == 0)
         need = true;
   }

   if (!need)
      return true;

   uint64_t point = 0;
   int ret = ops->mark_queue(ctx, &point);

   if (ret != 0) {
      LOG_REASON(PANVK_KEYED_MUTEX_REASON_MARK,
                 "cannot signal the internal timeline of context 0x%" PRIx64
                 " after a submit that keeps keyed mutexes held (ret=%d); a "
                 "later release on another queue cannot wait for this work",
                 ctx->hcontext, ret);
      return false;
   }

   for (uint32_t k = 0; k < plan->acq_count; k++) {
      const struct panvk_keyed_mutex_acq *e = &plan->acq[k];
      struct panvk_keyed_mutex_state *state = ops->get_state(ctx, e->mem);
      struct panvk_keyed_mutex_hold hold;

      if (e->item >= end_item || (!e->acquired && !e->handoff))
         continue;
      if (panvk_keyed_mutex_state_read(state, &hold) &&
          hold.hcontext == ctx->hcontext && hold.queue_point == 0)
         panvk_keyed_mutex_state_set_queue(state, ctx, point);
   }

   return true;
}

/*
 * 第 s 项（或从第 s 项开始的一段）失败之后的收尾，见文件开头"失败的收尾"。
 * submitted 表示此前已经提交过一段；segments 是已提交的段数。
 */
static VkResult
panvk_keyed_mutex_abort_from(const struct panvk_keyed_mutex_ctx *ctx,
                             const struct panvk_keyed_mutex_ops *ops,
                             struct panvk_keyed_mutex_plan *plan, uint32_t s,
                             uint32_t waited_item, bool submitted,
                             uint32_t segments, VkResult result)
{
   panvk_keyed_mutex_unwind_acquired(ctx, ops, plan, s, waited_item);
   if (!submitted)
      return result;

   /* 已提交的项里合成"继续持有"、接手的项没有提交的释放补做 */
   for (uint32_t j = 0; j < plan->rel_count; j++) {
      struct panvk_keyed_mutex_rel *r = &plan->rel[j];

      if (r->item < s && r->handoff && plan->acq[r->handoff_to].item >= s) {
         r->handoff = false;
         panvk_keyed_mutex_release_one(ctx, ops, r);
      }
   }
   panvk_keyed_mutex_finish_holds(ctx, ops, plan, s);

   LOG_REASON(PANVK_KEYED_MUTEX_REASON_PARTIAL,
              "a submit failed (%d) after %u segment(s) of this call were "
              "submitted; they cannot be withdrawn, so submits from %u on are "
              "not made, their keyed mutexes are released and the call returns "
              "VK_ERROR_DEVICE_LOST", (int)result, segments, s);
   return VK_ERROR_DEVICE_LOST;
}

/* 第 i 项是不是一个新阶段的第一项（第 0 个阶段除外：它在 execute 之前取得）。
 * 是时 *phase 加一 */
static bool
panvk_keyed_mutex_phase_starts(const struct panvk_keyed_mutex_plan *plan,
                               uint32_t i, uint32_t *phase)
{
   if (*phase + 1 < plan->phase_count && plan->phase_first[*phase + 1] == i) {
      (*phase)++;
      return true;
   }
   return false;
}

/* 第 phase 个阶段的项范围的末尾（不含） */
static uint32_t
panvk_keyed_mutex_phase_end(const struct panvk_keyed_mutex_plan *plan,
                            uint32_t phase, uint32_t submitCount)
{
   return phase + 1 < plan->phase_count ? plan->phase_first[phase + 1]
                                        : submitCount;
}

/* 第 2、3 步：第 0 个阶段已取得；逐项提交，到新阶段的第一项时先取得该阶段的键 */
static VkResult
panvk_keyed_mutex_execute(const struct panvk_keyed_mutex_ctx *ctx,
                          const struct panvk_keyed_mutex_ops *ops,
                          uint32_t submitCount, const VkSubmitInfo2 *pSubmits,
                          VkFence fence, struct panvk_keyed_mutex_plan *plan)
{
   VkResult post_error = VK_SUCCESS;
   bool submitted = false;
   uint32_t segments = 0;
   uint32_t first = 0;
   uint32_t phase = 0;

   for (uint32_t i = 0; i < submitCount; i++) {
      if (panvk_keyed_mutex_find_info(pSubmits[i].pNext) == NULL)
         continue;

      VkResult result;

      if (i > first) {
         /* 这一段后面还有带结构的项，因此不带 fence */
         result = ops->submit(ctx, pSubmits, first, i - first, VK_NULL_HANDLE);
         if (result != VK_SUCCESS) {
            LOG_REASON(PANVK_KEYED_MUTEX_REASON_SUBMIT,
                       "submit of items %u..%u failed (%d)", first, i - 1,
                       (int)result);
            return panvk_keyed_mutex_abort_from(ctx, ops, plan, i, UINT32_MAX,
                                                submitted, segments, result);
         }
         submitted = true;
         segments++;
      }

      /* 新阶段：前一个阶段的项都已提交、释放都已做完，现在取得这个阶段的键。
       * 新阶段一定在一个带结构的项上开始（取得出自本项），本项之前的项都已
       * 提交，失败时按"已提交一段之后的失败"收尾 */
      if (panvk_keyed_mutex_phase_starts(plan, i, &phase)) {
         result = panvk_keyed_mutex_acquire_range(
            ctx, ops, plan, i,
            panvk_keyed_mutex_phase_end(plan, phase, submitCount));
         if (result != VK_SUCCESS) {
            LOG_REASON(PANVK_KEYED_MUTEX_REASON_PHASE_ACQUIRE,
                       "acquire for phase %u (submits %u..%u) failed (%d) "
                       "after %u segment(s) were submitted", phase, i,
                       panvk_keyed_mutex_phase_end(plan, phase, submitCount) -
                          1,
                       (int)result, segments);
            return panvk_keyed_mutex_abort_from(ctx, ops, plan, i, UINT32_MAX,
                                                submitted, segments, result);
         }
      }

      /* GPU 等：排在上下文上，按取得时交回的值。等 0 的值不需要排（与现有
       * 原语同一口径）。合成"继续持有"的取得不排：前一项在同一队列上 */
      for (uint32_t k = 0; k < plan->acq_count; k++) {
         const struct panvk_keyed_mutex_acq *e = &plan->acq[k];

         if (e->item != i || !e->acquired || e->fence == 0)
            continue;

         int ret = ops->wait_legacy(ctx, e->h_sync_object, e->fence);
         if (ret != 0) {
            LOG_REASON(PANVK_KEYED_MUTEX_REASON_WAIT,
                       "GPU wait failed on the legacy fence of memory 0x%"
                       PRIx64 ": h_sync_object=0x%x FenceValue=%" PRIu64
                       " ret=%d", MEM_U64(e->mem), (unsigned)e->h_sync_object,
                       e->fence, ret);
            /* 已排的等待留在上下文上：它们等的是取得时交回的值，会被前一个
             * 持有方的信号满足。本项不提交，按原键、原值释放 */
            return panvk_keyed_mutex_abort_from(
               ctx, ops, plan, i, UINT32_MAX, submitted, segments,
               panvk_keyed_mutex_unsubmitted_result(ret));
         }
      }

      result = ops->submit(ctx, pSubmits, i, 1,
                           i == submitCount - 1 ? fence : VK_NULL_HANDLE);
      if (result != VK_SUCCESS) {
         LOG_REASON(PANVK_KEYED_MUTEX_REASON_SUBMIT,
                    "submit %u failed (%d) after its keyed mutexes were "
                    "acquired", i, (int)result);
         return panvk_keyed_mutex_abort_from(ctx, ops, plan, i, i, submitted,
                                             segments, result);
      }
      submitted = true;
      segments++;

      /* 信号与释放按 pReleaseSyncs 的次序逐个来。取得了但不在本项释放清单
       * 里的对象保持持有，等后续提交释放 */
      for (uint32_t j = 0; j < plan->rel_count; j++) {
         if (plan->rel[j].item == i &&
             !panvk_keyed_mutex_release_one(ctx, ops, &plan->rel[j]))
            post_error = VK_ERROR_DEVICE_LOST;
      }

      first = i + 1;
   }

   if (first < submitCount) {
      VkResult result =
         ops->submit(ctx, pSubmits, first, submitCount - first, fence);
      if (result != VK_SUCCESS) {
         LOG_REASON(PANVK_KEYED_MUTEX_REASON_SUBMIT,
                    "submit of items %u..%u failed (%d)", first,
                    submitCount - 1, (int)result);
         return panvk_keyed_mutex_abort_from(ctx, ops, plan, submitCount,
                                             UINT32_MAX, submitted, segments,
                                             result);
      }
   }

   if (!panvk_keyed_mutex_finish_holds(ctx, ops, plan, submitCount))
      post_error = VK_ERROR_DEVICE_LOST;

   return post_error;
}

VkResult
panvk_keyed_mutex_submit2(const struct panvk_keyed_mutex_ctx *ctx,
                          uint32_t submitCount,
                          const VkSubmitInfo2 *pSubmits, VkFence fence,
                          const struct panvk_keyed_mutex_ops *ops)
{
   if (submitCount == 0)
      return ops->submit(ctx, pSubmits, 0, 0, fence);

   bool any = false;
   uint32_t acq_total = 0, rel_total = 0;

   for (uint32_t i = 0; i < submitCount; i++) {
      const VkWin32KeyedMutexAcquireReleaseInfoKHR *info =
         panvk_keyed_mutex_find_info(pSubmits[i].pNext);

      if (info != NULL) {
         any = true;
         acq_total += info->acquireCount;
         rel_total += info->releaseCount;
      }
   }

   /* 没有一项带结构：整批原样交给 vk_common_QueueSubmit2，行为与不支持这个
    * 扩展时相同 */
   if (!any)
      return ops->submit(ctx, pSubmits, 0, submitCount, fence);

   STACK_ARRAY(struct panvk_keyed_mutex_acq, acq, MAX2(acq_total, 1u));
   STACK_ARRAY(struct panvk_keyed_mutex_rel, rel, MAX2(rel_total, 1u));
   STACK_ARRAY(struct panvk_keyed_mutex_sim, sim,
               MAX2(acq_total + rel_total, 1u));
   STACK_ARRAY(uint32_t, phase_first, submitCount);
   VkResult result;

   if (acq == NULL || rel == NULL || sim == NULL || phase_first == NULL) {
      LOG_REASON(PANVK_KEYED_MUTEX_REASON_HOST_MEMORY,
                 "cannot allocate the plan for %u acquire(s), %u "
                 "release(s) and %u submit(s)", acq_total, rel_total,
                 submitCount);
      result = VK_ERROR_OUT_OF_HOST_MEMORY;
   } else {
      struct panvk_keyed_mutex_plan plan = {
         .acq = acq,
         .rel = rel,
         .phase_first = phase_first,
      };

      result = panvk_keyed_mutex_plan_build(ctx, ops, submitCount, pSubmits,
                                            &plan, sim);
      if (result == VK_SUCCESS)
         result = panvk_keyed_mutex_acquire_range(
            ctx, ops, &plan, 0,
            panvk_keyed_mutex_phase_end(&plan, 0, submitCount));
      if (result == VK_SUCCESS)
         result = panvk_keyed_mutex_execute(ctx, ops, submitCount, pSubmits,
                                            fence, &plan);
   }

   STACK_ARRAY_FINISH(acq);
   STACK_ARRAY_FINISH(rel);
   STACK_ARRAY_FINISH(sim);
   STACK_ARRAY_FINISH(phase_first);

   /* 设备丢失的每一条路径（设备移除、已提交一段之后的失败、提交之后的信号与
    * 释放失败）都在这里把队列置为丢失；提交自己回的设备丢失运行时已置过，再置
    * 一次不改变状态 */
   if (result == VK_ERROR_DEVICE_LOST)
      ops->set_lost(ctx, "VK_KHR_win32_keyed_mutex: the submit could not be "
                         "completed (see the keyed mutex log line before it)");
   return result;
}

/*
 * v1 入口：按 vk_common_QueueSubmit 的字段口径把 VkSubmitInfo 转成
 * VkSubmitInfo2，再把 pNext 链上的 VkWin32KeyedMutexAcquireReleaseInfoKHR
 * 复制到 v2 的 pNext。上游 vk_common_QueueSubmit 不复制 pNext（只复制
 * VkPerformanceQuerySubmitInfoKHR），v1 提交的键控互斥到不了 QueueSubmit2。
 */
VkResult
panvk_keyed_mutex_submit_v1(const struct panvk_keyed_mutex_ctx *ctx,
                            uint32_t submitCount,
                            const VkSubmitInfo *pSubmits, VkFence fence,
                            const struct panvk_keyed_mutex_ops *ops)
{
   STACK_ARRAY(VkSubmitInfo2, submits2, MAX2(submitCount, 1u));
   uint32_t n_wait = 0, n_cmd = 0, n_signal = 0;

   for (uint32_t s = 0; s < submitCount; s++) {
      n_wait += pSubmits[s].waitSemaphoreCount;
      n_cmd += pSubmits[s].commandBufferCount;
      n_signal += pSubmits[s].signalSemaphoreCount;
   }

   STACK_ARRAY(VkSemaphoreSubmitInfo, waits, MAX2(n_wait, 1u));
   STACK_ARRAY(VkCommandBufferSubmitInfo, cmds, MAX2(n_cmd, 1u));
   STACK_ARRAY(VkSemaphoreSubmitInfo, signals, MAX2(n_signal, 1u));
   STACK_ARRAY(VkPerformanceQuerySubmitInfoKHR, perf, MAX2(submitCount, 1u));
   STACK_ARRAY(VkWin32KeyedMutexAcquireReleaseInfoKHR, keyed,
               MAX2(submitCount, 1u));

   n_wait = 0;
   n_cmd = 0;
   n_signal = 0;

   for (uint32_t s = 0; s < submitCount; s++) {
      const VkTimelineSemaphoreSubmitInfo *timeline_info =
         vk_find_struct_const(pSubmits[s].pNext, TIMELINE_SEMAPHORE_SUBMIT_INFO);
      const VkDeviceGroupSubmitInfo *group_info =
         vk_find_struct_const(pSubmits[s].pNext, DEVICE_GROUP_SUBMIT_INFO);

      for (uint32_t i = 0; i < pSubmits[s].waitSemaphoreCount; i++) {
         VK_FROM_HANDLE(vk_semaphore, semaphore,
                        pSubmits[s].pWaitSemaphores[i]);
         uint64_t wait_value = 0;

         if (semaphore->type == VK_SEMAPHORE_TYPE_TIMELINE && timeline_info) {
            assert(timeline_info->waitSemaphoreValueCount ==
                   pSubmits[s].waitSemaphoreCount);
            wait_value = timeline_info->pWaitSemaphoreValues[i];
         }

         waits[n_wait + i] = (VkSemaphoreSubmitInfo){
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
            .semaphore = pSubmits[s].pWaitSemaphores[i],
            .value = wait_value,
            .stageMask = pSubmits[s].pWaitDstStageMask[i],
            .deviceIndex =
               group_info ? group_info->pWaitSemaphoreDeviceIndices[i] : 0,
         };
      }

      for (uint32_t i = 0; i < pSubmits[s].commandBufferCount; i++) {
         cmds[n_cmd + i] = (VkCommandBufferSubmitInfo){
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
            .commandBuffer = pSubmits[s].pCommandBuffers[i],
            .deviceMask =
               group_info ? group_info->pCommandBufferDeviceMasks[i] : 0,
         };
      }

      for (uint32_t i = 0; i < pSubmits[s].signalSemaphoreCount; i++) {
         VK_FROM_HANDLE(vk_semaphore, semaphore,
                        pSubmits[s].pSignalSemaphores[i]);
         uint64_t signal_value = 0;

         if (semaphore->type == VK_SEMAPHORE_TYPE_TIMELINE && timeline_info) {
            assert(timeline_info->signalSemaphoreValueCount ==
                   pSubmits[s].signalSemaphoreCount);
            signal_value = timeline_info->pSignalSemaphoreValues[i];
         }

         signals[n_signal + i] = (VkSemaphoreSubmitInfo){
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
            .semaphore = pSubmits[s].pSignalSemaphores[i],
            .value = signal_value,
            .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            .deviceIndex =
               group_info ? group_info->pSignalSemaphoreDeviceIndices[i] : 0,
         };
      }

      const VkProtectedSubmitInfo *protected_info =
         vk_find_struct_const(pSubmits[s].pNext, PROTECTED_SUBMIT_INFO);

      submits2[s] = (VkSubmitInfo2){
         .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
         .flags = ((protected_info && protected_info->protectedSubmit)
                      ? VK_SUBMIT_PROTECTED_BIT
                      : 0),
         .waitSemaphoreInfoCount = pSubmits[s].waitSemaphoreCount,
         .pWaitSemaphoreInfos = &waits[n_wait],
         .commandBufferInfoCount = pSubmits[s].commandBufferCount,
         .pCommandBufferInfos = &cmds[n_cmd],
         .signalSemaphoreInfoCount = pSubmits[s].signalSemaphoreCount,
         .pSignalSemaphoreInfos = &signals[n_signal],
      };

      const VkPerformanceQuerySubmitInfoKHR *query_info =
         vk_find_struct_const(pSubmits[s].pNext,
                              PERFORMANCE_QUERY_SUBMIT_INFO_KHR);
      if (query_info != NULL) {
         perf[s] = *query_info;
         perf[s].pNext = NULL;
         __vk_append_struct(&submits2[s], &perf[s]);
      }

      const VkWin32KeyedMutexAcquireReleaseInfoKHR *info =
         panvk_keyed_mutex_find_info(pSubmits[s].pNext);
      if (info != NULL) {
         /* 复制一份：v2 的链上只挂 v2 认得的结构，v1 的其余结构在上面的
          * 字段转换里已消费掉 */
         keyed[s] = *info;
         keyed[s].pNext = NULL;
         __vk_append_struct(&submits2[s], &keyed[s]);
      }

      n_wait += pSubmits[s].waitSemaphoreCount;
      n_cmd += pSubmits[s].commandBufferCount;
      n_signal += pSubmits[s].signalSemaphoreCount;
   }

   VkResult result =
      panvk_keyed_mutex_submit2(ctx, submitCount, submits2, fence, ops);

   STACK_ARRAY_FINISH(waits);
   STACK_ARRAY_FINISH(cmds);
   STACK_ARRAY_FINISH(signals);
   STACK_ARRAY_FINISH(perf);
   STACK_ARRAY_FINISH(keyed);
   STACK_ARRAY_FINISH(submits2);
   return result;
}

/* ---- 生产路径的原语表 ---------------------------------------------------- */

static const struct panvk_ext_mem_win32_import *
panvk_keyed_mutex_get_import(const struct panvk_keyed_mutex_ctx *ctx,
                            VkDeviceMemory handle)
{
   (void)ctx;
   VK_FROM_HANDLE(panvk_device_memory, mem, handle);
   return mem != NULL ? panvk_device_memory_win32_import(mem) : NULL;
}

static struct panvk_keyed_mutex_state *
panvk_keyed_mutex_get_state(const struct panvk_keyed_mutex_ctx *ctx,
                            VkDeviceMemory handle)
{
   (void)ctx;
   VK_FROM_HANDLE(panvk_device_memory, mem, handle);
   return mem != NULL ? panvk_device_memory_keyed_mutex_state(mem) : NULL;
}

static uint32_t
panvk_keyed_mutex_get_handle_type(const struct panvk_keyed_mutex_ctx *ctx,
                                  VkDeviceMemory handle)
{
   (void)ctx;
   VK_FROM_HANDLE(panvk_device_memory, mem, handle);
   return mem != NULL ? mem->vk.import_handle_type : 0;
}

static int
panvk_keyed_mutex_acquire_op(const struct panvk_keyed_mutex_ctx *ctx,
                             uint32_t h_keyed_mutex, uint64_t key,
                             uint32_t timeout_ms, uint64_t *out_fence)
{
   return pan_wddm_kmod_keyed_mutex_acquire(ctx->kmod_dev, h_keyed_mutex, key,
                                            timeout_ms, out_fence);
}

static int
panvk_keyed_mutex_release_op(const struct panvk_keyed_mutex_ctx *ctx,
                             uint32_t h_keyed_mutex, uint64_t key,
                             uint64_t fence)
{
   return pan_wddm_kmod_keyed_mutex_release(ctx->kmod_dev, h_keyed_mutex, key,
                                            fence);
}

static int
panvk_keyed_mutex_wait_op(const struct panvk_keyed_mutex_ctx *ctx,
                          uint32_t h_sync_object, uint64_t value)
{
   return pan_wddm_fence_wait_legacy_from_gpu(ctx->kmod_dev, ctx->hcontext,
                                              h_sync_object, value);
}

static int
panvk_keyed_mutex_signal_op(const struct panvk_keyed_mutex_ctx *ctx,
                            uint32_t h_sync_object, uint64_t value)
{
   return pan_wddm_fence_signal_legacy_from_gpu(ctx->kmod_dev, ctx->hcontext,
                                                h_sync_object, value);
}

static int
panvk_keyed_mutex_mark_queue_op(const struct panvk_keyed_mutex_ctx *ctx,
                                uint64_t *out_point)
{
   if (ctx->queue_sync == NULL || ctx->queue_point == NULL)
      return -1;

   uint64_t point = ++*ctx->queue_point;
   VkResult result = vk_wddm_sync_gpu_signal((D3DKMT_HANDLE)ctx->hcontext,
                                             ctx->queue_sync, point);

   if (result != VK_SUCCESS)
      return result == VK_ERROR_DEVICE_LOST ? -ENODEV : -1;

   *out_point = point;
   return 0;
}

static int
panvk_keyed_mutex_wait_queue_op(const struct panvk_keyed_mutex_ctx *ctx,
                                struct vk_sync *sync, uint64_t point)
{
   VkResult result =
      vk_wddm_sync_gpu_wait((D3DKMT_HANDLE)ctx->hcontext, 1, &sync, &point);

   if (result != VK_SUCCESS)
      return result == VK_ERROR_DEVICE_LOST ? -ENODEV : -1;
   return 0;
}

static bool
panvk_keyed_mutex_hw_sch_op(const struct panvk_keyed_mutex_ctx *ctx)
{
   return pan_wddm_fence_hw_sch_enabled(ctx->kmod_dev);
}

static VkResult
panvk_keyed_mutex_submit_op(const struct panvk_keyed_mutex_ctx *ctx,
                            const VkSubmitInfo2 *submits, uint32_t first,
                            uint32_t count, VkFence fence)
{
   return vk_common_QueueSubmit2(vk_queue_to_handle(ctx->queue), count,
                                 submits != NULL ? &submits[first] : NULL,
                                 fence);
}

static enum pan_wddm_keyed_mutex_skip
panvk_keyed_mutex_get_skip_op(const struct panvk_keyed_mutex_ctx *ctx,
                              VkDeviceMemory handle)
{
   VK_FROM_HANDLE(panvk_device_memory, mem, handle);

   if (mem == NULL || mem->bo == NULL)
      return PAN_WDDM_KM_SKIP_NONE;
   return (enum pan_wddm_keyed_mutex_skip)pan_wddm_kmod_bo_keyed_mutex_skip(
      ctx->kmod_dev, mem->bo);
}

static void
panvk_keyed_mutex_set_lost_op(const struct panvk_keyed_mutex_ctx *ctx,
                              const char *why)
{
   if (ctx->queue != NULL)
      vk_queue_set_lost(ctx->queue, "%s", why);
}

const struct panvk_keyed_mutex_ops panvk_keyed_mutex_kmod_ops = {
   .get_import = panvk_keyed_mutex_get_import,
   .get_state = panvk_keyed_mutex_get_state,
   .get_handle_type = panvk_keyed_mutex_get_handle_type,
   .acquire = panvk_keyed_mutex_acquire_op,
   .release = panvk_keyed_mutex_release_op,
   .wait_legacy = panvk_keyed_mutex_wait_op,
   .signal_legacy = panvk_keyed_mutex_signal_op,
   .mark_queue = panvk_keyed_mutex_mark_queue_op,
   .wait_queue = panvk_keyed_mutex_wait_queue_op,
   .hw_sch_enabled = panvk_keyed_mutex_hw_sch_op,
   .submit = panvk_keyed_mutex_submit_op,
   .get_keyed_mutex_skip = panvk_keyed_mutex_get_skip_op,
   .set_lost = panvk_keyed_mutex_set_lost_op,
};

#endif /* _WIN32 */
