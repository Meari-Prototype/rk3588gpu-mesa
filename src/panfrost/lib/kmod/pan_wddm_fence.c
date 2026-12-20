/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD-SYNC

/*
 * rk3588gpu-win：monitored fence 原语实现。vk_wddm_sync.c 里 7 个 D3DKMT
 * 同步对象调用点原样搬入本文件、改走传输表——结构填法、错误分类、日志串、
 * 超时换算逐字节不变（PanVK 行为不变）。D3DKMT 填法取自开发板验证过的
 * tools/kmtsmoke.c；超时换算范本 dzn_sync.c。设备结构经 pan_wddm_kmod_priv.h
 * （to_wddm_dev 取 xport/xctx/hDevice——KMT 传输下 hDevice 即 vk_wddm_sync 旧
 * get_hdevice 回调的返回值；回调传输下 wdev->hDevice 恒 0、运行时句柄在 xctx）。
 */

#include "pan_wddm_abi.h"

#ifdef PAN_WDDM

#ifdef _WIN32
#include <windows.h>
#else
/* Linux 来宾档：类型由 ABI 头提供，不包含 Windows SDK 头 */
#include "pan_wddm_abi_dev.h"
#include "pan_wddm_abi_alloc.h"
#include "pan_wddm_abi_sync.h"
#endif

#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/macros.h"    /* ATTRIBUTE_NOINLINE */
#include "util/os_time.h"
#include "util/stack_array.h"
#include "util/u_atomic.h"   /* ：停等计数 */

#include "pan_wddm_fence.h"
#include "pan_wddm_kmod_priv.h"   /* pan_kmod.h（mesa_loge/MIN2）+ to_wddm_dev */
#include "pan_wddm_nt_name.h"     /* Win32 名字换成对象管理器的完整路径 */
#include "pan_wddm_xport.h"

/*
 * 等待路径的诊断日志（缺省关）。
 *
 * 开关 = 环境变量 PAN_WDDM_SYNC_TRACE=1，只开日志，不改提交与等待的行为。
 * 不用 PANVK_DEBUG=sync：sync 是 PanVK 原有的类别，打开后每笔提交都 force_sync
 * （提交后在 CPU 上等它做完），时序全变了。包  上那组用例不开日志
 * 停止响应、开 sync 就过，就是这个原因。kmod 原语库不链 panvk，这里自己读
 * 环境变量。
 *
 * 行格式：
 *   wddm_sync: gpu_wait ctx=0x%llX fence=0x%X value=%llu current=%llu
 *   wddm_sync: cpu_wait fence=0x%X value=%llu current=%llu
 *   wddm_sync: gpu_signal ctx=0x%llX fence=0x%X value=%llu current=%llu
 *   wddm_sync: cpu_signal fence=0x%X value=%llu current=%llu
 * 等超过 5 s 仍未满足时，把同样的内容再写一行，末尾多一个 wait_ms 字段
 * （写的是已经等掉的毫秒数）。
 *
 * 为什么要 GPU 等待的"还在等"行：GPU 等待是挂上去就返回的（不阻塞调用线程），
 * 真正卡住的是上下文被系统扣住。挂等待时把 (对象, 点, 挂上的时刻) 记在一张
 * 小表里，之后每次有信号或 CPU 等进来就查一遍：超过 5 s 还没到点就补写一行。
 * 这样"卡在哪一步"从开发板日志一眼能看出来。
 */
#define FENCE_TRACE_SLICE_MS       5000u   /* 等一片的长度，也是补写诊断的门槛 */
#define FENCE_TRACE_PENDING_MAX    8

#ifdef _WIN32
/* 诊断表用 SRWLOCK；Linux 来宾没有该锁，整段诊断在来宾里关掉（见下面的空实现） */

static bool
fence_trace_on(void)
{
   static int enabled = -1;

   if (enabled < 0) {
      const char *opt = getenv("PAN_WDDM_SYNC_TRACE");
      enabled = (opt != NULL && strcmp(opt, "1") == 0) ? 1 : 0;
   }
   return enabled == 1;
}

struct fence_trace_pending {
   D3DKMT_HANDLE handle;
   uint64_t value;
   uint64_t start_ns;
   bool used;
};

static SRWLOCK fence_trace_lock = SRWLOCK_INIT;
static struct fence_trace_pending fence_trace_pending[FENCE_TRACE_PENDING_MAX];

static void
fence_trace_gpu(const char *what, uint64_t hcontext, const struct pan_wddm_fence *fence,
                 uint64_t value, uint64_t current, uint64_t wait_ms)
{
   if (!fence_trace_on())
      return;

   if (wait_ms == 0)
      mesa_logi("wddm_sync: %s ctx=0x%llX fence=0x%X value=%llu current=%llu", what,
                (unsigned long long)hcontext, (unsigned)fence->handle,
                (unsigned long long)value, (unsigned long long)current);
   else
      mesa_logi("wddm_sync: %s ctx=0x%llX fence=0x%X value=%llu current=%llu wait_ms=%llu",
                what, (unsigned long long)hcontext, (unsigned)fence->handle,
                (unsigned long long)value, (unsigned long long)current,
                (unsigned long long)wait_ms);
}

static void
fence_trace_cpu(const char *what, const struct pan_wddm_fence *fence, uint64_t value,
                uint64_t current, uint64_t wait_ms)
{
   if (!fence_trace_on())
      return;

   if (wait_ms == 0)
      mesa_logi("wddm_sync: %s fence=0x%X value=%llu current=%llu", what,
                (unsigned)fence->handle, (unsigned long long)value,
                (unsigned long long)current);
   else
      mesa_logi("wddm_sync: %s fence=0x%X value=%llu current=%llu wait_ms=%llu", what,
                (unsigned)fence->handle, (unsigned long long)value,
                (unsigned long long)current, (unsigned long long)wait_ms);
}

/* 挂一个 GPU 等待（记下挂上的时刻，供"还在等"的补写用） */
static void
fence_trace_pending_add(D3DKMT_HANDLE handle, uint64_t value)
{
   uint32_t i, victim = 0;

   if (!fence_trace_on())
      return;

   AcquireSRWLockExclusive(&fence_trace_lock);
   for (i = 0; i < FENCE_TRACE_PENDING_MAX; i++) {
      if (!fence_trace_pending[i].used) {
         victim = i;
         goto fill;
      }
      if (fence_trace_pending[i].handle == handle) {
         victim = i;
         goto fill;
      }
   }
fill:
   fence_trace_pending[victim].handle = handle;
   fence_trace_pending[victim].value = value;
   fence_trace_pending[victim].start_ns = os_time_get_nano();
   fence_trace_pending[victim].used = true;
   ReleaseSRWLockExclusive(&fence_trace_lock);
}

/*
 * 查一遍挂着的 GPU 等待：超过 5 s 还没到点的，补写一行"还在等"。
 * 触发点 = 有信号进来、或 CPU 在等（主机线程卡住时正是这条 CPU 等在刷）。
 */
static void
fence_trace_pending_check(const struct pan_wddm_fence *fence)
{
   uint32_t i;

   if (!fence_trace_on() || fence == NULL)
      return;

   AcquireSRWLockExclusive(&fence_trace_lock);
   for (i = 0; i < FENCE_TRACE_PENDING_MAX; i++) {
      struct fence_trace_pending *p = &fence_trace_pending[i];
      uint64_t elapsed_ns, current;

      if (!p->used || p->handle != fence->handle)
         continue;

      elapsed_ns = os_time_get_nano() - p->start_ns;
      if (elapsed_ns < (uint64_t)FENCE_TRACE_SLICE_MS * 1000000ull)
         continue;

      current = pan_wddm_fence_read(fence);
      if (current >= p->value)
         continue;   /* 已到点，不必再写 */

      fence_trace_gpu("gpu_wait", 0, fence, p->value, current,
                      elapsed_ns / 1000000ull);
   }
   ReleaseSRWLockExclusive(&fence_trace_lock);
}

#else /* !_WIN32 */

/* Linux 来宾档没有 SRWLOCK：诊断日志关掉（缺省本来就是关的，开 PAN_WDDM_SYNC_TRACE
 * 在来宾里不产生任何行）。其余等待逻辑不受影响。 */
static inline bool
fence_trace_on(void)
{
   return false;
}

static inline void
fence_trace_gpu(const char *what, uint64_t hcontext,
                const struct pan_wddm_fence *fence, uint64_t value,
                uint64_t current, uint64_t wait_ms)
{
   (void)what;
   (void)hcontext;
   (void)fence;
   (void)value;
   (void)current;
   (void)wait_ms;
}

static inline void
fence_trace_cpu(const char *what, const struct pan_wddm_fence *fence,
                uint64_t value, uint64_t current, uint64_t wait_ms)
{
   (void)what;
   (void)fence;
   (void)value;
   (void)current;
   (void)wait_ms;
}

static inline void
fence_trace_pending_add(D3DKMT_HANDLE handle, uint64_t value)
{
   (void)handle;
   (void)value;
}

static inline void
fence_trace_pending_check(const struct pan_wddm_fence *fence)
{
   (void)fence;
}

#endif /* _WIN32 */

/*  ①：TDR 后旧 hDevice 全被判 REMOVED：TDR 饱和值 = 设备丢失 */
#define PAN_WDDM_NT_DEVICE_REMOVED   ((NTSTATUS)0xC00002B6L)

/* STATUS_TIMEOUT 在各 SDK 里都是这个值；来宾的 ABI 头不声明它，自己定一份，
 * 两档用同一个常量，生成的代码相同。 */
#define PAN_WDDM_NT_TIMEOUT          ((NTSTATUS)0x00000102L)

/* STATUS_INVALID_PARAMETER：打开共享栅栏时 NoGPUAccess 与建侧不符的返回值
 * （电脑上的图形内核实测；同一值的陷阱不带 Shared、导出时对象属性为 NULL 也用它） */
#define PAN_WDDM_NT_INVALID_PARAMETER ((NTSTATUS)0xC000000DL)

/* NTSTATUS → 返回值（pan_wddm_fence.h 头注的分类）0xC00002B6 → -ENODEV；
 * STATUS_TIMEOUT（0x102，= WAIT_TIMEOUT）→ -ETIMEDOUT；其余回 -1。失败行由各
 * 调用点写（调用名与传入结构的字段），这里不写 */
static int
fence_nt_ret(NTSTATUS nt)
{
   switch ((uint32_t)nt) {
   case (uint32_t)PAN_WDDM_NT_DEVICE_REMOVED:
   case (uint32_t)PAN_WDDM_NT_GPU_EXCEPTION_ON_DEVICE:
      /* 设备已移除，或系统已把设备置成错误态：栅栏不会再到点 */
      return -ENODEV;
   case (uint32_t)PAN_WDDM_NT_TIMEOUT:
      return -ETIMEDOUT;
   default:
      return -1;
   }
}

/* 失败行写对象数组的前几项 */
#define FENCE_FAIL_SHOW 4

/* 状态码在槽里存成 (1 << 32) | 状态码：状态码 0（调用回 0 但出参无效）也能占槽，
 * 槽值 0 只表示空槽 */
bool
pan_wddm_fence_fail_first(struct pan_wddm_fence_fail_site *site, const char *call,
                          int32_t nt)
{
   const uint64_t key = (1ull << 32) | (uint32_t)nt;

   for (uint32_t i = 0; i < PAN_WDDM_FENCE_FAIL_CODES; i++) {
      uint64_t cur = p_atomic_read(&site->code[i]);

      if (cur == 0) {
         cur = p_atomic_cmpxchg(&site->code[i], 0ull, key);
         if (cur == 0)
            cur = key;
      }
      if (cur == key) {
         uint32_t n = p_atomic_inc_return(&site->count[i]);

         if (n > 1 && (n & (n - 1)) == 0)
            mesa_loge("%s failed again: nt=0x%08lX, %u times so far", call,
                      (unsigned long)(uint32_t)nt, n);
         return n == 1;
      }
   }
   return true;   /* 这个调用点的状态码种类超过槽数：照写 */
}

/* 往 buf 末尾追加，写满即截断 */
static void
fence_fmt_append(char *buf, size_t size, size_t *len, const char *fmt, ...)
{
   va_list ap;
   int n;

   if (*len + 1 >= size)
      return;
   va_start(ap, fmt);
   n = vsnprintf(buf + *len, size - *len, fmt, ap);
   va_end(ap);
   if (n > 0)
      *len = MIN2(*len + (size_t)n, size - 1);
}

/* 失败行里的对象数组："ObjectCount=2 ObjectHandleArray=[0x40002BC0,0x40004A80]
 * <val_name>=[7527,228] current=[7525,141]"。只写前 FENCE_FAIL_SHOW 项，多出的
 * 写成 " (+N more)"。current 是写日志时从 CPU 映射读到的值，不是结构的字段；
 * fences 与 hs 一一对应 */
static void
fence_fmt_objs(char *buf, size_t size, uint32_t n, const D3DKMT_HANDLE *hs,
               const char *val_name, const uint64_t *vals,
               const struct pan_wddm_fence *fences)
{
   uint32_t shown = MIN2(n, (uint32_t)FENCE_FAIL_SHOW);
   size_t len = 0;

   buf[0] = 0;
   fence_fmt_append(buf, size, &len, "ObjectCount=%u ObjectHandleArray=[", n);
   for (uint32_t i = 0; i < shown; i++)
      fence_fmt_append(buf, size, &len, "%s0x%X", i ? "," : "", (unsigned)hs[i]);
   fence_fmt_append(buf, size, &len, "] %s=[", val_name);
   for (uint32_t i = 0; i < shown; i++)
      fence_fmt_append(buf, size, &len, "%s%llu", i ? "," : "",
                       (unsigned long long)vals[i]);
   fence_fmt_append(buf, size, &len, "] current=[");
   for (uint32_t i = 0; i < shown; i++)
      fence_fmt_append(buf, size, &len, "%s%llu", i ? "," : "",
                       (unsigned long long)pan_wddm_fence_read(&fences[i]));
   fence_fmt_append(buf, size, &len, "]");
   if (n > shown)
      fence_fmt_append(buf, size, &len, " (+%u more)", n - shown);
}

/* 打开时 GPU 侧等与信号的两类失败：各写第一次全文，之后只计数 */
static uint32_t fence_hwq_wait_fails;
static uint32_t fence_hwq_signal_fails;
/* 取到记录之后、真正排包之前组被拆掉（记录没了），以及信号前"等其余队列的
 * 进度栅栏"失败：各自一个计数，同样只写第一次 */
static uint32_t fence_hwq_wait_gone;
static uint32_t fence_hwq_signal_gone;
static uint32_t fence_hwq_join_fails;

/*
 * 已排队的信号值记在对象上。
 *
 * 系统按"已排队的信号值"核对信号：同一根栅栏上排着更大的信号值时，不带
 * AllowFenceRewind 发一个更小的值回 0xC000000D，即使它大于已执行的值（电脑与
 * 开发板实测）。系统认定的排队值用户态读不到，本驱动经 CPU 与 GPU 两个信号入口
 * 排进去的最大值记在 fence->queued_max 指向的 64 位字里：
 *
 *   - 由 create、create_shared、open_shared 分配，destroy 释放；按值拷贝的副本
 *     共用这一份（Gallium 的上下文与快照、PanVK 的载荷、VM 的分页栅栏快照都是
 *     副本），句柄移交时记账跟着句柄走，不同对象互不影响。
 *   - 在进内核之前记（并发的另一条信号路径与缓存查询都看得到）用原子比较交换
 *     只增不减，不取锁。调用失败时值没有排队，账面偏大：CPU 信号因此多带一次
 *     标志（与"读到的值小于要发的值"的前进信号相同，无害），缓存查询照旧等待。
 *   - 别的进程或 D3D 一侧排进共享、导入对象的值看不到；CPU 信号对此按系统的
 *     拒绝重试一次（见 pan_wddm_fence_signal_from_cpu）。
 */
static uint64_t *
fence_queued_alloc(void)
{
   return calloc(1, sizeof(uint64_t));
}

/* 记一笔：对象 fence 上要把 value 排进去（进内核之前记）。原子取最大值 */
static void
fence_queued_record(const struct pan_wddm_fence *fence, uint64_t value)
{
   uint64_t cur;

   if (fence == NULL || fence->queued_max == NULL)
      return;

   cur = p_atomic_read(fence->queued_max);
   while (value > cur) {
      uint64_t seen = p_atomic_cmpxchg(fence->queued_max, cur, value);

      if (seen == cur)
         break;
      cur = seen;
   }
}

/* 这个对象已经排进去的最大信号值（没记过或不记账 = 0） */
static uint64_t
fence_queued_max(const struct pan_wddm_fence *fence)
{
   if (fence == NULL || fence->queued_max == NULL)
      return 0;
   return p_atomic_read(fence->queued_max);
}

/* 该时间线已提交给内核的最大点：两个信号入口都在进内核之前记账，因此它是
 * "已排进信号包的最大值"的只读快照。调用方（pan_bo.c 的缓存有界等待）用它判
 * 一个完成点是否已经提交：点大于它时这个点还没排进任何信号包，在下次提交刷新
 * 之前栅栏不会到它。信号调用失败时值没有排队而账面偏大，调用方照旧等待，与不
 * 查询时行为相同。 */
uint64_t
pan_wddm_fence_submitted_max(const struct pan_wddm_fence *fence)
{
   return fence_queued_max(fence);
}

/* CPU 与 GPU 两个信号入口共用的标志规则（pan_wddm_fence_signal_from_cpu 前的说明
* 读到的当前值小于要发的值、且要发的值不大于已排队最大值 */
static bool
fence_rewind_needed(uint64_t current, uint64_t value, uint64_t queued)
{
   return current < value && value <= queued;
}

/* 同一说明：不带标志被拒（0xC000000D）、重读的当前值仍小于要发的值时，
 * 带标志重发一次 */
static bool
fence_rewind_retry(int32_t nt, bool flagged, const struct pan_wddm_fence *fence,
                   uint64_t value)
{
   return nt == PAN_WDDM_NT_INVALID_PARAMETER && !flagged &&
          pan_wddm_fence_read(fence) < value;
}

/* 批量版：任一对象重读的当前值仍小于要发的值就带标志重发整批（标志只影响
 * "已排队的值先执行"的那一种倒回，见上下文路径的说明） */
static bool
fence_rewind_retry_objects(int32_t nt, bool flagged, uint32_t count,
                           const struct pan_wddm_fence *fences,
                           const uint64_t *values)
{
   if (nt != PAN_WDDM_NT_INVALID_PARAMETER || flagged)
      return false;

   for (uint32_t i = 0; i < count; i++) {
      if (pan_wddm_fence_read(&fences[i]) < values[i])
         return true;
   }

   return false;
}

/* 打开时 GPU 侧的等待：同一次等待（同一组对象与值）广播到组里的每一条硬件
 * 队列，任何一条流的执行都被它挡住。对象与值的数组由调用方填好，结构与 N=1
 * 时相同。返回 0 或负 errno。 */
static int
fence_hwq_wait_broadcast(struct pan_wddm_kmod_dev *wdev, uint32_t hcontext,
                         uint32_t n, const D3DKMT_HANDLE *hs,
                         const uint64_t *vals)
{
   D3DKMT_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE args = {0};
   struct pan_wddm_hwq_rec *rec;
   int ret = 0;

   args.ObjectCount = n;
   args.ObjectHandleArray = hs;
   args.FenceValueArray = vals;

   simple_mtx_lock(&wdev->hwq_lock);
   rec = pan_wddm_kmod_hwq_find_locked(wdev, hcontext);
   if (rec == NULL || !rec->created || rec->queue_count == 0) {
      if (p_atomic_inc_return(&fence_hwq_wait_gone) == 1)
         mesa_loge("pan_wddm_fence: wait on hw queue failed: the group lost its "
                   "hardware queues (hcontext=0x%llX, objects=%u); the wait is "
                   "refused", (unsigned long long)hcontext, n);
      simple_mtx_unlock(&wdev->hwq_lock);
      return -1;
   }

   for (uint32_t q = 0; q < rec->queue_count; q++) {
      NTSTATUS nt = PAN_WDDM_CALL(wdev, submit_wait_for_sync_objects_to_hw_queue,
                                  &args, rec->queues[q].hwqueue);

      if (nt != 0) {
         if (p_atomic_inc_return(&fence_hwq_wait_fails) == 1)
            mesa_loge("pan_wddm_fence: wait on hw queue failed "
                      "(nt=0x%08lX, hcontext=0x%llX, queue index=%u of %u, "
                      "queue=0x%llX, objects=%u, "
                      "handles=[0x%x,0x%x,0x%x,0x%x]%s, "
                      "values=[%llu,%llu,%llu,%llu]%s)",
                      (unsigned long)(uint32_t)nt,
                      (unsigned long long)hcontext, q, rec->queue_count,
                      (unsigned long long)rec->queues[q].hwqueue, n,
                      (unsigned)hs[0],
                      (unsigned)(n > 1 ? hs[1] : 0),
                      (unsigned)(n > 2 ? hs[2] : 0),
                      (unsigned)(n > 3 ? hs[3] : 0),
                      n > 4 ? ",..." : "",
                      (unsigned long long)vals[0],
                      (unsigned long long)(n > 1 ? vals[1] : 0),
                      (unsigned long long)(n > 2 ? vals[2] : 0),
                      (unsigned long long)(n > 3 ? vals[3] : 0),
                      n > 4 ? ",..." : "");
         ret = fence_nt_ret(nt);
         break;
      }
   }
   simple_mtx_unlock(&wdev->hwq_lock);
   return ret;
}

/* 打开时 GPU 侧的信号：N > 1 时选最后一条队列做信号队列，先在该队列上等其余
 * 每条队列的进度栅栏到它最近一次提交的进度值（进度值为 0 的队列没有提交过，
 * 不等），再发用户栅栏的信号。这样信号在"本次提交的所有流都完成"之后才发生，
 * 与 N=1 时"信号排在同一队列的提交之后"的语义相同。N=1 时只有一次信号包。
 * allow_rewind 按上下文路径同一条规则算出（见 pan_wddm_fence_signal_many_from_gpu），
 * 填进信号包的 Flags——队列信号的结构同样带 D3DDDICB_SIGNALFLAGS；不带标志被拒时
 * 按同一条重试规则带标志重发一次。
 *
 * count > 1：一次提交里要发的多个对象合并成一次信号包（结构带 ObjectCount + 两个
 * 数组，[SDK: shared/d3dkmthk.h] D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE 的
 * ObjectCount/ObjectHandleArray/FenceValueArray；D3DDDICB_ 同名结构同样按
 * ObjectCount 拷贝，KMT 传输原样交给 D3DKMTSubmitSignalSyncObjectsToHwQueue）。
 * join 等待本来就与对象无关，只做一次；N=1 与 N>1 的 join+signal 输出相同。 */
static int
fence_hwq_signal_objects(struct pan_wddm_kmod_dev *wdev, uint32_t hcontext,
                         uint32_t count, const struct pan_wddm_fence *fences,
                         const uint64_t *values, bool allow_rewind)
{
   struct pan_wddm_hwq_rec *rec;
   uint32_t last;
   int ret = 0;
   STACK_ARRAY(D3DKMT_HANDLE, handles, count);

   for (uint32_t i = 0; i < count; i++)
      handles[i] = fences[i].handle;

   simple_mtx_lock(&wdev->hwq_lock);
   rec = pan_wddm_kmod_hwq_find_locked(wdev, hcontext);
   if (rec == NULL || !rec->created || rec->queue_count == 0) {
      if (p_atomic_inc_return(&fence_hwq_signal_gone) == 1)
         mesa_loge("pan_wddm_fence: signal on hw queue failed: the group lost "
                   "its hardware queues (hcontext=0x%llX, objects=%u, "
                   "object=0x%x, value=%llu); the signal is refused",
                   (unsigned long long)hcontext, count,
                   (unsigned)handles[0], (unsigned long long)values[0]);
      ret = -1;
      goto out;
   }
   last = rec->queue_count - 1;

   if (last > 0) {
      D3DKMT_HANDLE join_handles[PAN_WDDM_MAX_GROUP_QUEUES];
      uint64_t join_values[PAN_WDDM_MAX_GROUP_QUEUES];
      uint32_t join_count = 0;

      for (uint32_t q = 0; q < last; q++) {
         if (rec->queues[q].progress == 0)
            continue;
         join_handles[join_count] =
            (D3DKMT_HANDLE)rec->queues[q].progress_fence;
         join_values[join_count] = rec->queues[q].progress;
         join_count++;
      }

      if (join_count > 0) {
         D3DKMT_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE args = {0};
         NTSTATUS nt;

         args.ObjectCount = join_count;
         args.ObjectHandleArray = join_handles;
         args.FenceValueArray = join_values;
         nt = PAN_WDDM_CALL(wdev, submit_wait_for_sync_objects_to_hw_queue,
                            &args, rec->queues[last].hwqueue);
         if (nt != 0) {
            if (p_atomic_inc_return(&fence_hwq_join_fails) == 1)
               mesa_loge("pan_wddm_fence: join on hw queue failed "
                         "(nt=0x%08lX, hcontext=0x%llX, queue index=%u of %u, "
                         "queue=0x%llX, objects=%u, handles=[0x%llX,0x%llX,"
                         "0x%llX,0x%llX]%s, values=[%llu,%llu,%llu,%llu]%s)",
                         (unsigned long)(uint32_t)nt,
                         (unsigned long long)hcontext, last,
                         rec->queue_count,
                         (unsigned long long)rec->queues[last].hwqueue,
                         join_count,
                         (unsigned long long)join_handles[0],
                         (unsigned long long)(join_count > 1 ?
                                              join_handles[1] : 0),
                         (unsigned long long)(join_count > 2 ?
                                              join_handles[2] : 0),
                         (unsigned long long)(join_count > 3 ?
                                              join_handles[3] : 0),
                         join_count > 4 ? ",..." : "",
                         (unsigned long long)join_values[0],
                         (unsigned long long)(join_count > 1 ?
                                              join_values[1] : 0),
                         (unsigned long long)(join_count > 2 ?
                                              join_values[2] : 0),
                         (unsigned long long)(join_count > 3 ?
                                              join_values[3] : 0),
                         join_count > 4 ? ",..." : "");
            ret = fence_nt_ret(nt);
            goto out;
         }
      }
   }

   {
      D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE args = {0};
      D3DKMT_HANDLE queue = 0;
      NTSTATUS nt;

      args.Flags.AllowFenceRewind = allow_rewind;
      args.BroadcastHwQueueCount = 1;
      args.BroadcastHwQueueArray = &queue;
      args.ObjectCount = count;
      args.ObjectHandleArray = handles;
      args.FenceValueArray = values;
      nt = PAN_WDDM_CALL(wdev, submit_signal_sync_objects_to_hw_queue, &args,
                         rec->queues[last].hwqueue);
      if (fence_rewind_retry_objects(nt, args.Flags.AllowFenceRewind, count,
                                     fences, values)) {
         args.Flags.AllowFenceRewind = 1;
         nt = PAN_WDDM_CALL(wdev, submit_signal_sync_objects_to_hw_queue, &args,
                            rec->queues[last].hwqueue);
      }
      if (nt != 0) {
         if (p_atomic_inc_return(&fence_hwq_signal_fails) == 1)
            mesa_loge("pan_wddm_fence: signal on hw queue failed "
                      "(nt=0x%08lX, hcontext=0x%llX, queue index=%u of %u, "
                      "queue=0x%llX, objects=%u, object=0x%x, value=%llu, "
                      "handles=[0x%x,0x%x,0x%x,0x%x]%s, "
                      "values=[%llu,%llu,%llu,%llu]%s, Flags=0x%X)",
                      (unsigned long)(uint32_t)nt,
                      (unsigned long long)hcontext, last, rec->queue_count,
                      (unsigned long long)rec->queues[last].hwqueue, count,
                      (unsigned)handles[0], (unsigned long long)values[0],
                      (unsigned)handles[0],
                      (unsigned)(count > 1 ? handles[1] : 0),
                      (unsigned)(count > 2 ? handles[2] : 0),
                      (unsigned)(count > 3 ? handles[3] : 0),
                      count > 4 ? ",..." : "",
                      (unsigned long long)values[0],
                      (unsigned long long)(count > 1 ? values[1] : 0),
                      (unsigned long long)(count > 2 ? values[2] : 0),
                      (unsigned long long)(count > 3 ? values[3] : 0),
                      count > 4 ? ",..." : "",
                      (unsigned)args.Flags.Value);
         ret = fence_nt_ret(nt);
      }
   }

out:
   simple_mtx_unlock(&wdev->hwq_lock);
   STACK_ARRAY_FINISH(handles);
   return ret;
}

/* 打开时 GPU 侧等与信号排在组的硬件队列上：记录在、且传输有队列入口时才用
 * 队列。没有记录（未打开、组已拆）或传输没有入口时回 NULL，调用方在上下文上
 * 做，与改动前相同。hcontext 在两条路径上都是 32 位组号（回调侧是映射序号） */
static struct pan_wddm_hwq_rec *
fence_hwq_rec(struct pan_wddm_kmod_dev *wdev, uint64_t hcontext, bool signal)
{
   struct pan_wddm_hwq_rec *rec;

   if (hcontext == 0 || hcontext > UINT32_MAX)
      return NULL;
   /* 未打开的设备不查记录表：热路径只多一次原子读 */
   if (!pan_wddm_kmod_hw_sch_enabled(wdev))
      return NULL;
   if (signal ? wdev->xport->submit_signal_sync_objects_to_hw_queue == NULL
              : wdev->xport->submit_wait_for_sync_objects_to_hw_queue == NULL)
      return NULL;

   rec = pan_wddm_kmod_hwq_lookup(wdev, (uint32_t)hcontext);
   return (rec != NULL && rec->created) ? rec : NULL;
}

/* 本 TU 由 meson.build 单独成库并以 /EHa 编译——clang-cl 缺 /EHa 时
 * __try 体内只有 volatile load（无调用）的 SEH 作用域整个不生成，__except 不
 * 存在，fence 页异常直接杀进程（0xC0000005 / 0x80000001）。MSVC（kmtsmoke 的
 * ReadU64 出处）无此差异。实验矩阵见。
 * 不许内联：内联进调用方的表达式后，映射页异常经 __except 恢复时调用方在同一
 * 表达式里的其余取值会被弄乱（主机单测用不可读的映射地址实测：同一组输入算出的
 * AllowFenceRewind 逐次运行不同）独立的栈帧里异常只影响本函数。 */
ATTRIBUTE_NOINLINE uint64_t
pan_wddm_fence_read(const struct pan_wddm_fence *fence)
{
   uint64_t v = 0;

   if (fence != NULL && fence->cpu_va != NULL) {
#ifdef _WIN32
      __try {
         v = *fence->cpu_va;
      } __except (EXCEPTION_EXECUTE_HANDLER) {
         v = 0;
      }
#else
      /* Linux 来宾没有 SEH。驱动给的 cpu_va 越界时，Windows 档由 __except
       * 捕获异常并回 0；来宾只能先按边界判断，再直读：
       *   - 必须 8 字节对齐（aarch64 的对齐检查会让未对齐的 64 位读也触发异常）
       *   - 必须落在用户地址段 [0x10000, user_va_limit) 内（低页留给 NULL）。
       *     上界按架构取：x86_64 的用户段止于 2^47（TASK_SIZE_MAX =
       *     0x00007fffffffffff）aarch64 在 48 位 VA 下用户段可到 2^48，来宾的
       *     mmap 地址常在 2^47 以上，按 2^47 判断会一直读到 0、等待永不满足
       *     [推断]；其余架构未核实，沿用保守的 2^47 [推断]。
       * 越界时按 0 处理，与 Windows 档读到异常时的取舍一致（0 低于任何正常的
       * 时间线点，调用方按"没满足"继续等）。边界内的野指针仍会触发 SIGSEGV，
       * 因为没有异常处理可用；这一档的保证比 Windows 弱，已知并接受。 */
#if defined(__x86_64__)
      const uintptr_t user_va_limit = (uintptr_t)(1ULL << 47);
#elif defined(__aarch64__)
      const uintptr_t user_va_limit = (uintptr_t)(1ULL << 48);
#else
      const uintptr_t user_va_limit = (uintptr_t)(1ULL << 47);
#endif
      const uintptr_t p = (uintptr_t)fence->cpu_va;

      if ((p & (sizeof(uint64_t) - 1)) == 0 && p >= 0x10000u &&
          p < user_va_limit)
         v = *(volatile uint64_t *)p;
      else
         v = 0;
#endif
   }
   return v;
}

/* CreateSynchronizationObject2：MonitoredFence + Flags.NoGPUAccess（做法 A，不要
 * GPU VA；tools/kmtsmoke.c 的填法）。hSyncObject==0 而通道返回 0 也按
 * 失败（同款判据） */
int
pan_wddm_fence_create(struct pan_kmod_dev *dev, uint64_t initial_value,
                      struct pan_wddm_fence *out)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   D3DKMT_CREATESYNCHRONIZATIONOBJECT2 args = {0};
   uint64_t *queued = fence_queued_alloc();
   NTSTATUS nt;

   if (queued == NULL)
      return -ENOMEM;

   args.hDevice = wdev->hDevice;
   args.Info.Type = D3DDDI_MONITORED_FENCE;
   args.Info.Flags.NoGPUAccess = 1;
   args.Info.MonitoredFence.InitialFenceValue = initial_value;
   nt = PAN_WDDM_CALL(wdev, create_synchronization_object2, &args);
   if (nt != 0 || args.hSyncObject == 0) {
      static struct pan_wddm_fence_fail_site site;

      if (pan_wddm_fence_fail_first(&site, "D3DKMTCreateSynchronizationObject2", nt))
         mesa_loge("D3DKMTCreateSynchronizationObject2 failed: nt=0x%08lX "
                   "hDevice=0x%X Type=%u Flags=0x%X InitialFenceValue=%llu "
                   "hSyncObject=0x%X",
                   (unsigned long)(uint32_t)nt, (unsigned)args.hDevice,
                   (unsigned)args.Info.Type, (unsigned)args.Info.Flags.Value,
                   (unsigned long long)initial_value, (unsigned)args.hSyncObject);
      free(queued);
      return fence_nt_ret(nt);
   }
   out->handle = args.hSyncObject;
   out->cpu_va = (volatile uint64_t *)args.Info.MonitoredFence.FenceValueCPUVirtualAddress;
   out->gpu_va = args.Info.MonitoredFence.FenceValueGPUVirtualAddress;
   out->queued_max = queued;
   return 0;
}

/* 共享栅栏的三个入口不在传输表里（pan_wddm_xport.h 的改动范围之外），只在 KMT
 * 传输下可用。回调传输是 D3D 用户态驱动的路，运行时没有导出/打开同步对象的回调，
 * 拒绝了写一行原因；同一条原因只写第一次，之后只计数，避免每个信号量刷一行。
 * 按"不是回调传输"判，不按"等于 KMT 表"判：单测的假表走的是 KMT 那条直调路 */
static bool
fence_share_supported(struct pan_wddm_kmod_dev *wdev, const char *what)
{
#ifdef _WIN32
   static uint32_t refused;

   if (wdev->xport != &pan_wddm_xport_d3dddi)
      return true;

   /* 多个线程可以同时建、开、导出：计数用原子加，"只写第一次"才不重不漏 */
   if (p_atomic_inc_return(&refused) == 1)
      mesa_loge("%s refused: shared fences need the KMT transport "
                "(the callback transport has no sync-object export/open "
                "callback); count follows", what);
   return false;
#else
   /* Linux 来宾档不编回调传输，也没有 D3D 运行时；共享栅栏的打开与导出
    * （D3D 互操作）不在这里用。创建共享栅栏仍可走传输表。 */
   (void)wdev;
   (void)what;
   return true;
#endif
}

/* CreateSynchronizationObject2：与 pan_wddm_fence_create 同填法，多两位：
 *   - Flags.Shared：对象可共享。NtSecuritySharing 只是在可共享的前提下选"按 NT
 *     句柄共享、不发全局句柄"，单独置 NtSecuritySharing 是无效组合
 *     [SDK: shared/d3dkmthk.h 分配一侧同一对标志的说明]；
 *   - Flags.NtSecuritySharing：=1 才能用 D3DKMTShareObjects 导出 NT 句柄。
 * 电脑上的图形内核实测（同一个 Windows 内核组件，与显卡无关）Flags=0x82
 * （NtSecuritySharing + NoGPUAccess，不带 Shared）回 STATUS_INVALID_PARAMETER，
 * 与开发板的失败相同；Flags=0x83 建成，能导出、能按 NT 句柄打开。
 * Shared 不带 NtSecuritySharing（0x81）在电脑上同样被拒，所以两位都要置
 * [SDK: shared/d3dukmdt.h、1790-1793] */
int
pan_wddm_fence_create_shared(struct pan_kmod_dev *dev, uint64_t initial_value,
                             struct pan_wddm_fence *out)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   D3DKMT_CREATESYNCHRONIZATIONOBJECT2 args = {0};
   uint64_t *queued;
   NTSTATUS nt;

   if (!fence_share_supported(wdev, "pan_wddm_fence_create_shared"))
      return -1;
   queued = fence_queued_alloc();
   if (queued == NULL)
      return -ENOMEM;

   args.hDevice = wdev->hDevice;
   args.Info.Type = D3DDDI_MONITORED_FENCE;
   args.Info.Flags.Shared = 1;
   args.Info.Flags.NtSecuritySharing = 1;
   args.Info.Flags.NoGPUAccess = 1;
   args.Info.MonitoredFence.InitialFenceValue = initial_value;
   nt = PAN_WDDM_CALL(wdev, create_synchronization_object2, &args);
   if (nt != 0 || args.hSyncObject == 0) {
      mesa_loge("pan_wddm_fence_create_shared failed: nt=0x%08lX "
                "hDevice=0x%X Type=%u Flags=0x%X InitialFenceValue=%llu "
                "hSyncObject=0x%X",
                (unsigned long)(uint32_t)nt, (unsigned)args.hDevice,
                (unsigned)args.Info.Type, (unsigned)args.Info.Flags.Value,
                (unsigned long long)initial_value, (unsigned)args.hSyncObject);
      free(queued);
      return nt != 0 ? fence_nt_ret(nt) : -1;
   }
   out->handle = args.hSyncObject;
   out->cpu_va = (volatile uint64_t *)args.Info.MonitoredFence.FenceValueCPUVirtualAddress;
   out->gpu_va = args.Info.MonitoredFence.FenceValueGPUVirtualAddress;
   out->queued_max = queued;
   return 0;
}

/* OpenSyncObjectFromNtHandle2：二版结构才回 CPU 映射（读当前值用）
 * [SDK: shared/d3dkmthk.h]。先按 NoGPUAccess=1 打开——与本驱动的建法
 * 一致，我们的等/信号一律走上下文的包式调用，不要 fence 页的 GPU VA
 * [SDK: shared/d3dukmdt.h]。图形内核回 STATUS_INVALID_PARAMETER 时
 * 说明建侧带了 GPU 地址（D3D11 与 D3D12 运行时的共享栅栏可能这样建），再按
 * NoGPUAccess=0 打开一次。开发板实测 D3D12 建的共享栅栏按 =1 就能打开；第二次
 * 是给按 =0 建的栅栏留的退路，两次都失败才写一行原因。句柄归调用方，关它之前
 * 打开的同步对象一直有效（D3DKMTDestroySynchronizationObject 关本地句柄） */
int
pan_wddm_fence_open_shared(struct pan_kmod_dev *dev, void *nt_handle,
                           struct pan_wddm_fence *out)
{
#ifdef _WIN32
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   D3DKMT_OPENSYNCOBJECTFROMNTHANDLE2 args = {0};
   uint64_t *queued;
   NTSTATUS nt;

   if (!fence_share_supported(wdev, "pan_wddm_fence_open_shared"))
      return -1;
   if (nt_handle == NULL) {
      mesa_loge("pan_wddm_fence_open_shared: nt_handle is NULL");
      return -1;
   }
   /* 打开得到的是本进程的新句柄：记账从 0，别处排进去的值看不到 */
   queued = fence_queued_alloc();
   if (queued == NULL)
      return -ENOMEM;

   args.hNtHandle = nt_handle;
   args.hDevice = wdev->hDevice;
   args.Flags.NoGPUAccess = 1;
   nt = D3DKMTOpenSyncObjectFromNtHandle2(&args);
   if (nt == PAN_WDDM_NT_INVALID_PARAMETER) {
      D3DKMT_OPENSYNCOBJECTFROMNTHANDLE2 args_gpu = {0};
      NTSTATUS nt_gpu;

      args_gpu.hNtHandle = nt_handle;
      args_gpu.hDevice = wdev->hDevice;
      nt_gpu = D3DKMTOpenSyncObjectFromNtHandle2(&args_gpu);
      if (nt_gpu != 0 || args_gpu.hSyncObject == 0) {
         static struct pan_wddm_fence_fail_site both_site;

         if (pan_wddm_fence_fail_first(&both_site,
                                       "D3DKMT_OpenSyncObjectFromNtHandle2 (both flags)",
                                       nt_gpu))
            mesa_loge("D3DKMT_OpenSyncObjectFromNtHandle2 failed: handle=%p "
                      "nt_nogpu(Flags=0x80)=0x%08lX nt_gpuaccess(Flags=0x0)=0x%08lX "
                      "hDevice=0x%X hSyncObject=%u (NoGPUAccess must match the "
                      "creator's flags)", nt_handle, (unsigned long)(uint32_t)nt,
                      (unsigned long)(uint32_t)nt_gpu, (unsigned)args_gpu.hDevice,
                      (unsigned)args_gpu.hSyncObject);
         free(queued);
         return nt_gpu != 0 ? fence_nt_ret(nt_gpu) : -1;
      }
      /* 打开成功：这次的建侧带了 GPU 地址，out 记下它的映射与打开方式 */
      out->handle = args_gpu.hSyncObject;
      out->cpu_va = (volatile uint64_t *)args_gpu.MonitoredFence.FenceValueCPUVirtualAddress;
      out->gpu_va = args_gpu.MonitoredFence.FenceValueGPUVirtualAddress;
      out->queued_max = queued;
      return 0;
   }
   if (nt != 0 || args.hSyncObject == 0) {
      mesa_loge("D3DKMT_OpenSyncObjectFromNtHandle2 failed: handle=%p "
                "nt=0x%08lX hDevice=0x%X Flags=0x%X hSyncObject=%u "
                "(NoGPUAccess must match the creator's flags)", nt_handle,
                (unsigned long)(uint32_t)nt, (unsigned)args.hDevice,
                (unsigned)args.Flags.Value, (unsigned)args.hSyncObject);
      free(queued);
      return nt != 0 ? fence_nt_ret(nt) : -1;
   }
   out->handle = args.hSyncObject;
   out->cpu_va = (volatile uint64_t *)args.MonitoredFence.FenceValueCPUVirtualAddress;
   out->gpu_va = args.MonitoredFence.FenceValueGPUVirtualAddress;
   out->queued_max = queued;
   return 0;
#else
   /* 打开共享栅栏要 D3DKMTOpenSyncObjectFromNtHandle2，它不在传输表里，
    * 是 D3D 共享纹理/共享栅栏的 Windows 互操作路径；Linux 来宾的 PanVK 不用。
    * 不编译这段直调，避免来宾引用 SDK 符号。 */
   static uint32_t refused;

   (void)out;
   if (p_atomic_inc_return(&refused) == 1)
      mesa_loge("pan_wddm_fence_open_shared refused: dev=%p nt_handle=%p "
                "D3DKMTOpenSyncObjectFromNtHandle2 is a Windows D3D interop path "
                "and is not built in the Linux guest; count follows",
                (void *)dev, nt_handle);
   return -1;
#endif
}

#ifdef _WIN32
/* 按本进程的会话号把 Win32 名字换成对象管理器的完整路径（pan_wddm_nt_name.h），
 * 填进 object_name（Buffer 指向 path，容量 PAN_WDDM_NT_NAME_CHARS）。会话号写进
 * *session_id，取不到时为 UINT32_MAX。名字为空、过长或取不到会话号时返回 false */
static bool
fence_nt_object_name(const wchar_t *name, uint16_t *path,
                     UNICODE_STRING *object_name, uint32_t *session_id)
{
   DWORD session = 0;
   size_t len;

   *session_id = UINT32_MAX;
   if (!ProcessIdToSessionId(GetCurrentProcessId(), &session))
      return false;
   *session_id = (uint32_t)session;
   len = pan_wddm_nt_name_build((const uint16_t *)name, (uint32_t)session,
                                path, PAN_WDDM_NT_NAME_CHARS);
   if (len == 0)
      return false;
   object_name->Length = (USHORT)(len * sizeof(wchar_t));
   object_name->MaximumLength = (USHORT)(object_name->Length + sizeof(wchar_t));
   object_name->Buffer = (PWSTR)path;
   return true;
}
#endif

/* 按名字打开：D3DKMTOpenSyncObjectNtHandleFromName 只按名字回本进程的 NT 句柄
 * [SDK: shared/d3dkmthk.h、6034；nf-d3dkmthk-d3dkmtopensyncobjectnthandlefromname.md]，
 * 后面的打开与标志规则同 pan_wddm_fence_open_shared。name 是 Win32 名字，先按本
 * 会话换成对象管理器的完整路径（fence_nt_object_name），由 OBJECT_ATTRIBUTES 带；
 * Attributes 取 0（Win32 的对象名区分大小写，不置 OBJ_CASE_INSENSITIVE）。
 * dwDesiredAccess 取 GENERIC_ALL（与导出侧的默认值相同）。
 * 这次得到的 NT 句柄是打开动作的临时产物：成功与失败都在返回前关掉。 */
int
pan_wddm_fence_open_shared_by_name(struct pan_kmod_dev *dev,
                                   const wchar_t *name,
                                   struct pan_wddm_fence *out)
{
#ifdef _WIN32
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   D3DKMT_OPENSYNCOBJECTNTHANDLEFROMNAME args = {0};
   OBJECT_ATTRIBUTES attrs = { .Length = sizeof(attrs) };
   UNICODE_STRING object_name;
   uint16_t path[PAN_WDDM_NT_NAME_CHARS];
   uint32_t session_id;
   NTSTATUS nt;
   int ret;

   if (!fence_share_supported(wdev, "pan_wddm_fence_open_shared_by_name"))
      return -1;
   if (name == NULL || name[0] == L'\0') {
      mesa_loge("pan_wddm_fence_open_shared_by_name: name is empty");
      return -1;
   }
   if (!fence_nt_object_name(name, path, &object_name, &session_id)) {
      mesa_loge("pan_wddm_fence_open_shared_by_name: name=%ls session=%u cannot "
                "be turned into an object path (longer than %u characters, or "
                "ProcessIdToSessionId failed, GetLastError=%lu)",
                name, (unsigned)session_id, (unsigned)PAN_WDDM_NT_NAME_WIN32_MAX,
                (unsigned long)GetLastError());
      return -1;
   }
   attrs.ObjectName = &object_name;
   args.dwDesiredAccess = GENERIC_ALL;
   args.pObjAttrib = &attrs;

   nt = D3DKMTOpenSyncObjectNtHandleFromName(&args);
   if (nt != 0 || args.hNtHandle == NULL) {
      static struct pan_wddm_fence_fail_site site;

      if (pan_wddm_fence_fail_first(&site, "D3DKMTOpenSyncObjectNtHandleFromName", nt))
         mesa_loge("D3DKMTOpenSyncObjectNtHandleFromName failed: name=%ls "
                   "ObjectName=%ls nt=0x%08lX dwDesiredAccess=0x%lX "
                   "ObjectAttributes.Length=%lu ObjectName.Length=%u hNtHandle=%p",
                   name, (const wchar_t *)path, (unsigned long)(uint32_t)nt,
                   (unsigned long)GENERIC_ALL,
                   (unsigned long)attrs.Length, (unsigned)object_name.Length,
                   args.hNtHandle);
      return nt != 0 ? fence_nt_ret(nt) : -1;
   }

   ret = pan_wddm_fence_open_shared(dev, args.hNtHandle, out);
   CloseHandle(args.hNtHandle);
   return ret;
#else
   /* 同打开函数：名字路径是 D3D 共享栅栏的 Windows 互操作，来宾不编译直调 */
   static uint32_t refused;

   (void)out;
   if (p_atomic_inc_return(&refused) == 1)
      mesa_loge("pan_wddm_fence_open_shared_by_name refused: dev=%p name=%ls "
                "D3DKMTOpenSyncObjectNtHandleFromName is a Windows D3D interop path "
                "and is not built in the Linux guest; count follows",
                (void *)dev, name);
   return -1;
#endif
}

/* 带安全属性、access 与名字的导出。第三个参数是 D3DKMTShareObjects 必填的
 * OBJECT_ATTRIBUTES：ObjectName 指向由 name（Win32 名字）按本会话换成的完整对象
 * 路径（fence_nt_object_name），安全描述符取 SECURITY_ATTRIBUTES->lpSecurityDescriptor，
 * Attributes 恒为 0（继承位只给交给应用的副本，见函数内的说明）[SDK: shared/ntdef.h 的
 * OBJECT_ATTRIBUTES；D3DKMTShareObjects 的 _In_ 第三参见 shared/d3dkmthk.h]。
 * access 为 0 时取 GENERIC_ALL（VkExportSemaphoreWin32HandleInfoKHR::dwAccess
 * 允许为 0）。匿名、全权的旧调用留为 pan_wddm_fence_export_nt_handle，日志与
 * 返回值一字不变（现有单测按旧行的字段核对）。 */
int
pan_wddm_fence_export_nt_handle_ex(struct pan_kmod_dev *dev,
                                   const struct pan_wddm_fence *fence,
                                   const void *security_attributes,
                                   uint32_t access,
                                   const wchar_t *name,
                                   void **out_nt_handle)
{
#ifdef _WIN32
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   D3DKMT_HANDLE handle = fence->handle;
   OBJECT_ATTRIBUTES attrs = { .Length = sizeof(attrs) };
   UNICODE_STRING object_name;
   uint16_t path[PAN_WDDM_NT_NAME_CHARS] = {0};
   const SECURITY_ATTRIBUTES *sa = security_attributes;
   DWORD desired_access = access != 0 ? (DWORD)access : (DWORD)GENERIC_ALL;
   HANDLE nt_handle = NULL;
   NTSTATUS nt;

   if (!fence_share_supported(wdev, "pan_wddm_fence_export_nt_handle_ex"))
      return -1;
   if (handle == 0) {
      mesa_loge("pan_wddm_fence_export_nt_handle_ex: fence handle is 0 "
                "(never created or already destroyed), name=%ls", name);
      return -1;
   }

   if (name != NULL) {
      uint32_t session_id;

      if (!fence_nt_object_name(name, path, &object_name, &session_id)) {
         mesa_loge("pan_wddm_fence_export_nt_handle_ex: hSyncObject=%u name=%ls "
                   "session=%u cannot be turned into an object path (empty, "
                   "longer than %u characters, or ProcessIdToSessionId failed, "
                   "GetLastError=%lu)",
                   (unsigned)handle, name, (unsigned)session_id,
                   (unsigned)PAN_WDDM_NT_NAME_WIN32_MAX,
                   (unsigned long)GetLastError());
         return -1;
      }
      attrs.ObjectName = &object_name;
   }
   if (sa != NULL && sa->lpSecurityDescriptor != NULL)
      attrs.SecurityDescriptor = sa->lpSecurityDescriptor;
   /* 不置 OBJ_INHERIT，即使 bInheritHandle 为真：这里导出的句柄由调用方留存到
    * 对象销毁，应用拿到的是 DuplicateHandle 出的副本，副本的继承位按
    * bInheritHandle 置（vk_wddm_sync_export_win32_handle）。留存的句柄若可继承，
    * 应用建任何继承句柄的子进程都会多带走一份，延长共享对象的寿命 */

   nt = D3DKMTShareObjects(1, &handle, &attrs, desired_access, &nt_handle);
   if (nt != 0 || nt_handle == NULL) {
      mesa_loge("D3DKMTShareObjects failed: hSyncObject=%u nt=0x%08lX "
                "cObjects=1 ObjectAttributes.Length=%lu Attributes=0x%lX "
                "name=%ls ObjectName=%ls SecurityDescriptor=%p "
                "dwDesiredAccess=0x%lX "
                "nt_handle=%p (a fence created without Shared+NtSecuritySharing "
                "cannot be exported)",
                (unsigned)handle, (unsigned long)(uint32_t)nt,
                (unsigned long)attrs.Length, (unsigned long)attrs.Attributes,
                name, (const wchar_t *)path, attrs.SecurityDescriptor,
                (unsigned long)desired_access,
                nt_handle);
      return nt != 0 ? fence_nt_ret(nt) : -1;
   }
   *out_nt_handle = nt_handle;
   return 0;
#else
   static uint32_t refused;

   (void)out_nt_handle;
   (void)security_attributes;
   (void)access;
   (void)name;
   if (p_atomic_inc_return(&refused) == 1)
      mesa_loge("pan_wddm_fence_export_nt_handle_ex refused: dev=%p hSyncObject=%u "
                "D3DKMTShareObjects is a Windows D3D interop path and is not "
                "built in the Linux guest; count follows",
                (void *)dev, (unsigned)fence->handle);
   return -1;
#endif
}

/* ShareObjects：第三参是必填的 OBJECT_ATTRIBUTES（SAL 标 _In_，不是 _In_opt_
 * [SDK: shared/d3dkmthk.h]）。电脑上的图形内核实测：传 NULL 回
 * STATUS_INVALID_PARAMETER；传只填 Length、其余为 0 的结构（匿名对象，不带对象名、
 * 安全描述符与属性位，句柄只经进程间传递）则导出成功。dwDesiredAccess 取
 * GENERIC_ALL = 读写全权。注：SHARED_ALLOCATION_ALL_ACCESS 只给分配用
 * [SDK: shared/d3dkmthk.h、5890-5896] */
int
pan_wddm_fence_export_nt_handle(struct pan_kmod_dev *dev,
                                const struct pan_wddm_fence *fence,
                                void **out_nt_handle)
{
#ifdef _WIN32
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   D3DKMT_HANDLE handle = fence->handle;
   OBJECT_ATTRIBUTES attrs = { .Length = sizeof(attrs) };
   HANDLE nt_handle = NULL;
   NTSTATUS nt;

   if (!fence_share_supported(wdev, "pan_wddm_fence_export_nt_handle"))
      return -1;
   if (handle == 0) {
      mesa_loge("pan_wddm_fence_export_nt_handle: fence handle is 0 "
                "(never created or already destroyed)");
      return -1;
   }

   nt = D3DKMTShareObjects(1, &handle, &attrs, GENERIC_ALL, &nt_handle);
   if (nt != 0 || nt_handle == NULL) {
      mesa_loge("D3DKMTShareObjects failed: hSyncObject=%u nt=0x%08lX "
                "cObjects=1 ObjectAttributes.Length=%lu Attributes=0x%lX "
                "dwDesiredAccess=0x%lX nt_handle=%p (a fence created without "
                "Shared+NtSecuritySharing cannot be exported)",
                (unsigned)handle, (unsigned long)(uint32_t)nt,
                (unsigned long)attrs.Length, (unsigned long)attrs.Attributes,
                (unsigned long)GENERIC_ALL, nt_handle);
      return nt != 0 ? fence_nt_ret(nt) : -1;
   }
   *out_nt_handle = nt_handle;
   return 0;
#else
   /* 导出要 D3DKMTShareObjects，同打开一样是 D3D 共享栅栏的 Windows 互操作
    * 路径，不在传输表里；来宾不编译这段直调。 */
   static uint32_t refused;

   (void)out_nt_handle;
   if (p_atomic_inc_return(&refused) == 1)
      mesa_loge("pan_wddm_fence_export_nt_handle refused: dev=%p hSyncObject=%u "
                "D3DKMTShareObjects is a Windows D3D interop path and is not "
                "built in the Linux guest; count follows",
                (void *)dev, (unsigned)fence->handle);
   return -1;
#endif
}

int32_t
pan_wddm_fence_destroy(struct pan_kmod_dev *dev, const struct pan_wddm_fence *fence)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   D3DKMT_DESTROYSYNCHRONIZATIONOBJECT args = { .hSyncObject = fence->handle };
   int32_t nt = PAN_WDDM_CALL(wdev, destroy_synchronization_object, &args);

   /* 调用失败时句柄留在内核里，调用方同样不再使用这个对象：记账仍然释放 */
   free(fence->queued_max);
   return nt;
}

/*
 * CPU 信号与 AllowFenceRewind。
 *
 * 系统按"已排队的信号值"核对 CPU 信号：同一根栅栏上排着更大的信号值时，不带标志
 * 发一个更小的值回 STATUS_INVALID_PARAMETER（0xC000000D），即使它大于已执行的值。
 * Vulkan 的时间线允许这种用法：主机发的值只要求大于当前值、小于所有未执行的信号值
 * （VkSemaphoreSignalInfo 的 VUID-03258、03259）。一致性测试
 * timeline_semaphore.device_host 一次提交排好"等 228、发 274"，主机线程随后发 228：
 * 不带标志时被拒，等 228 的上下文从此不再前进（开发板实测：已执行到 141 时发 228 回
 * 0xC000000D）。
 *
 * 带 AllowFenceRewind 时系统无条件把栅栏置成要发的值，已执行的值也会被倒回（电脑
 * 实测：栅栏已执行到 274，带标志发 228 后读到 228）。D3D12 运行时的
 * ID3D12Fence::Signal 每次都带这一位（D3D12Core.dll 的 CFence::Signal 把 Flags 置
 * 为 0x4，不读当前值），D3D12 的栅栏允许 CPU 把值改小；Vulkan 的时间线只进不退，
 * 本函数因此只在需要时带：
 *
 *   1. 读到的当前值小于要发的值、且要发的值不大于对象记账的已排队最大值时带——
 *      更大的值已排进去而尚未执行（执行了当前值就不小于它），不带必被拒。当前值
 *      不小于要发的值（含 TDR 与超时恢复的饱和值）时不带，系统按原规则处理（小于
 *      时拒绝，等于且没有更大的排队值时接受、栅栏不变）。
 *   2. 不带标志被拒（0xC000000D）、而重读的当前值仍小于要发的值时，带标志再发一次：
 *      共享与导入的对象上别处排进去的值本驱动看不到，系统的拒绝说明有更大的值在
 *      排队。被拒也可能是本进程另一条路径在第一次读记账之后排进了更大的值：重发
 *      之前重读记账，记账里有大于要发的值时按登记观察、受理后检查并补发。
 *   3. 带标志时，读值与系统受理之间那个已排队的值若先执行，会被这次信号倒回，而它
 *      不会再执行一次，等它的人从此等不到。用户态读当前值看不到这个窗口（受理前读
 *      到的值总小于要发的值）系统的等待登记能看到：带标志之前先登记一个"栅栏到
 *      已排队最大值"的 CPU 等待（异步事件），受理之后事件已置位、而当前值小于已排队最大值，说明
 *      该值在这次信号生效之前已经执行过又被倒回——立即不带标志补发一次已排队最大值
 *      （它已执行过，补发不会提前放行任何等待），并写一行原因。已排队最大值之下的
 *      中间值被倒回时不补发：栅栏在已排队最大值执行时回到正确的值。登记失败时仍然
 *      信号、写一行原因；Linux 来宾没有事件，不登记。
 *      不带标志的补发被系统拒绝（0xC000000D），说明此后又有更大的值排了进去；那个
 *      值的提交可能正等着被倒回的值（例如"等 274、发 300"），不带标志永远补不上，
 *      两边互等。重读的当前值仍小于已排队最大值时带标志再补发一次（它已执行过，
 *      带标志补发只把栅栏推回它执行后的值），写一行原因。
 *
 * GPU 信号（pan_wddm_fence_signal_from_gpu）按第 1、2 条带标志。带标志的 GPU 信号在
 * 执行时同样把栅栏置成要发的值，不带标志时系统保留较大的值（电脑实测：上下文 A 先排
 * "等闸门、发 10"，上下文 B 的"发 11"先执行完，再打开闸门：A 的 10 不带标志时最终读到
 * 11，带标志时读到 10）。GPU 信号因此同样不能每次都带；Vulkan 要求信号值在执行时
 * 大于当前值，合法的提交不会让带标志的 GPU 信号倒回。GPU 信号的倒回发生在执行时，
 * 调用返回时还没有发生，不做。
 *
 * 限制：回调传输的 D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMCPU 没有 Flags 字段，这一位
 * 只在 KMT 传输下生效。
 */
#ifdef _WIN32
/* 登记"fence 到 queued"的 CPU 等待，回事件句柄；失败回 NULL 并写一行原因（只写
 * 第一次）。事件句柄由调用方关；内核里的等待在栅栏到点或对象销毁时撤销 */
static HANDLE
fence_rewind_watch_begin(struct pan_wddm_kmod_dev *wdev,
                         const struct pan_wddm_fence *fence, uint64_t queued)
{
   static uint32_t watch_fails;
   D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU args = {0};
   HANDLE event = CreateEventA(NULL, TRUE, FALSE, NULL);
   NTSTATUS nt = 0;

   if (event != NULL) {
      args.hDevice = wdev->hDevice;
      args.ObjectCount = 1;
      args.ObjectHandleArray = &fence->handle;
      args.FenceValueArray = &queued;
      args.hAsyncEvent = event;
      nt = PAN_WDDM_CALL(wdev, wait_for_synchronization_object_from_cpu, &args);
      if (nt == 0)
         return event;
      CloseHandle(event);
   }
   if (p_atomic_inc_return(&watch_fails) == 1)
      mesa_loge("pan_wddm_fence: host signal on fence 0x%X: cannot watch the "
                "queued value %llu (event=%s, nt=0x%08lX); a queued value that "
                "executes before the signal takes effect is not detected; "
                "count follows", (unsigned)fence->handle,
                (unsigned long long)queued, event != NULL ? "ok" : "failed",
                (unsigned long)(uint32_t)nt);
   return NULL;
}

/* 带标志的信号受理之后：已排队最大值执行过又被倒回时补发它（见上面） */
static void
fence_rewind_watch_end(struct pan_wddm_kmod_dev *wdev,
                       const struct pan_wddm_fence *fence, HANDLE watch,
                       uint64_t value, uint64_t before, uint64_t queued)
{
   static uint32_t repairs, flagged_repairs;
   /* 先看事件、再读当前值：事件若是在这次信号之后才置位，栅栏此后只进不退，
    * 读到的值不会小于已排队最大值 */
   const bool reached = WaitForSingleObject(watch, 0) == WAIT_OBJECT_0;
   const uint64_t after = pan_wddm_fence_read(fence);
   D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU args = {0};
   uint64_t again = 0;
   uint32_t n;
   NTSTATUS nt, nt2 = 0;

   CloseHandle(watch);
   if (!reached || after >= queued)
      return;

   /* 先不带标志：此后若又有更大的值排进去，系统拒绝这次补发；带标志则可能把
    * 更新的已执行值再倒回一次 */
   args.hDevice = wdev->hDevice;
   args.ObjectCount = 1;
   args.ObjectHandleArray = &fence->handle;
   args.FenceValueArray = &queued;
   nt = PAN_WDDM_CALL(wdev, signal_synchronization_object_from_cpu, &args);

   n = p_atomic_inc_return(&repairs);
   if (n == 1)
      mesa_loge("pan_wddm_fence: host signal %llu on fence 0x%X rewound an "
                "executed value: current before=%llu after=%llu, the queued "
                "value %llu executed before the signal took effect; signaled "
                "%llu again (nt=0x%08lX Flags=0x0); count follows",
                (unsigned long long)value, (unsigned)fence->handle,
                (unsigned long long)before, (unsigned long long)after,
                (unsigned long long)queued, (unsigned long long)queued,
                (unsigned long)(uint32_t)nt);
   else if ((n & (n - 1)) == 0)
      mesa_loge("pan_wddm_fence: host signal rewound an executed value, %u "
                "times so far (last: fence 0x%X queued %llu nt=0x%08lX)", n,
                (unsigned)fence->handle, (unsigned long long)queued,
                (unsigned long)(uint32_t)nt);

   if (nt != PAN_WDDM_NT_INVALID_PARAMETER)
      return;

   /* 补发被拒：更大的值在这之后排了进去，它的提交可能正等着 queued，不带标志
    * 补不上就两边互等（说明见 pan_wddm_fence_signal_from_cpu 前）。重读
    * 当前值仍小于 queued 时带标志再发一次 */
   again = pan_wddm_fence_read(fence);
   if (again < queued) {
      args.Flags.AllowFenceRewind = 1;
      nt2 = PAN_WDDM_CALL(wdev, signal_synchronization_object_from_cpu, &args);
   }

   n = p_atomic_inc_return(&flagged_repairs);
   if (n == 1 || (n & (n - 1)) == 0)
      mesa_loge("pan_wddm_fence: repair signal %llu on fence 0x%X was refused "
                "without AllowFenceRewind (nt=0x%08lX): a larger value was "
                "queued after it and may wait for %llu; current=%llu, %s "
                "(nt=0x%08lX Flags=0x%X) (%u times)",
                (unsigned long long)queued, (unsigned)fence->handle,
                (unsigned long)(uint32_t)nt, (unsigned long long)queued,
                (unsigned long long)again,
                again < queued ? "signaled it again with AllowFenceRewind"
                               : "not signaled again (the fence has reached it)",
                (unsigned long)(uint32_t)nt2, (unsigned)args.Flags.Value, n);
}
#endif

int
pan_wddm_fence_signal_from_cpu(struct pan_kmod_dev *dev,
                               const struct pan_wddm_fence *fence, uint64_t value)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU args = {
      .hDevice = wdev->hDevice,
      .ObjectCount = 1,
      .ObjectHandleArray = &fence->handle,
      .FenceValueArray = &value,
   };
   const uint64_t before = pan_wddm_fence_read(fence);
   const uint64_t queued = fence_queued_max(fence);
#ifdef _WIN32
   HANDLE watch = NULL;
   /* 登记观察时的受理前读数与登记的已排队值（日志与补发用） */
   uint64_t before_watch = before, queued_watch = queued;
#endif
   NTSTATUS nt;

   args.Flags.AllowFenceRewind = fence_rewind_needed(before, value, queued);
   fence_queued_record(fence, value);

   /* 信号前写一行诊断（缺省关） */
   fence_trace_cpu("cpu_signal", fence, value, before, 0);
   fence_trace_pending_check(fence);

#ifdef _WIN32
   if (args.Flags.AllowFenceRewind)
      watch = fence_rewind_watch_begin(wdev, fence, queued);
#endif

   nt = PAN_WDDM_CALL(wdev, signal_synchronization_object_from_cpu, &args);
   if (fence_rewind_retry(nt, args.Flags.AllowFenceRewind, fence, value)) {
      /* 系统按一个更大的排队值拒绝。重读记账：本进程另一条路径在第一次
       * 读记账之后排进了更大的值时，它与第一次就带标志的情形相同，按登记
       * 观察、受理后检查并补发。记账里没有更大的值（别的进程或 D3D 一侧排的）
       * 时没有可登记的值，不做 */
      const uint64_t queued2 = fence_queued_max(fence);
      const uint64_t before2 = pan_wddm_fence_read(fence);

      args.Flags.AllowFenceRewind = 1;
#ifdef _WIN32
      if (queued2 > value) {
         watch = fence_rewind_watch_begin(wdev, fence, queued2);
         before_watch = before2;
         queued_watch = queued2;
      }
#else
      (void)queued2;
      (void)before2;
#endif
      nt = PAN_WDDM_CALL(wdev, signal_synchronization_object_from_cpu, &args);
   }

#ifdef _WIN32
   if (watch != NULL) {
      if (nt == 0)
         fence_rewind_watch_end(wdev, fence, watch, value, before_watch,
                                queued_watch);
      else
         CloseHandle(watch);
   }
#endif

   if (nt != 0) {
      static struct pan_wddm_fence_fail_site site;
      char objs[384];

      if (pan_wddm_fence_fail_first(&site, "D3DKMTSignalSynchronizationObjectFromCpu",
                                    nt)) {
         fence_fmt_objs(objs, sizeof(objs), args.ObjectCount, args.ObjectHandleArray,
                        "FenceValueArray", args.FenceValueArray, fence);
         mesa_loge("D3DKMTSignalSynchronizationObjectFromCpu failed: nt=0x%08lX "
                   "hDevice=0x%X %s Flags=0x%X", (unsigned long)(uint32_t)nt,
                   (unsigned)args.hDevice, objs, (unsigned)args.Flags.Value);
      }
   }

   return nt != 0 ? fence_nt_ret(nt) : 0;
}

/* abs_timeout_ns → WaitForSingleObject 的相对毫秒（dzn_sync.c 的换算 + 钳制） */
#ifdef _WIN32
static DWORD
abs_ns_to_ms(uint64_t abs_timeout_ns)
{
   if (abs_timeout_ns == OS_TIMEOUT_INFINITE)
      return INFINITE;
   uint64_t cur = os_time_get_nano();
   uint64_t rel = abs_timeout_ns > cur ? abs_timeout_ns - cur : 0;
   uint64_t ms = rel / 1000000 + (rel % 1000000 ? 1 : 0);

   return (DWORD)MIN2(ms, (uint64_t)INFINITE - 1);
}
#endif

/* CPU 等待分段，每段最长这么久，段到点时复查栅栏与设备。
 * 设备停掉（原地升级换映像、重启设备）时在途的栅栏信号可能永远不执行：栅栏
 * 停在差几个点的值上，不置饱和值；等待登记照样回成功，事件再也不置位。探针停在
 * 点 0x4f8 前（栅栏 0x4f7），dwm 的合成线程停在点 0x272d 前（栅栏 0x272a）
 *
 * 一段 100 ms：设备没了时约 0.1 秒
 * 内返回；GPU 正常地忙时每 0.1 秒多一次只读 Escape。 */
#define PAN_WDDM_FENCE_WAIT_SLICE_MS 100u

/* 因设备移除而不等或停等的次数：前几次写全，之后只计数 */
#define PAN_WDDM_FENCE_STOP_LOG_FIRST 3u
static uint32_t fence_wait_stops;

static void
fence_log_stopped(const struct pan_wddm_fence *f, uint64_t want, uint64_t t0_ns)
{
   uint32_t n = p_atomic_inc_return(&fence_wait_stops);

   if (n > PAN_WDDM_FENCE_STOP_LOG_FIRST)
      return;
   mesa_loge("pan_wddm_fence: CPU wait stopped, device removed: fence 0x%x "
             "at %llu, waiting for %llu, after %llu ms (stop %u)",
             (unsigned)f->handle,
             (unsigned long long)pan_wddm_fence_read(f),
             (unsigned long long)want,
             (unsigned long long)((os_time_get_nano() - t0_ns) / 1000000),
             (unsigned)n);
}

/* 段到点后读一遍栅栏：有饱和值回 -ENODEV，满足了回 0，否则回 1（接着等）。
 * ss/vals 只含值大于 0 的点（值 0 恒满足，快路径已算过） */
static int
fence_recheck(uint32_t n, const struct pan_wddm_fence *ss,
              const uint64_t *vals, bool wait_any)
{
   bool any_sat = false, all_sat = true;

   for (uint32_t i = 0; i < n; i++) {
      uint64_t cur = pan_wddm_fence_read(&ss[i]);
      bool sat = cur >= vals[i];

      if (cur == PAN_WDDM_FENCE_TDR_VALUE)
         return -ENODEV;
      any_sat |= sat;
      all_sat &= sat;
   }
   return (wait_any ? any_sat : all_sat) ? 0 : 1;
}

#ifdef _WIN32
/* 等登记过的事件：按段等到截止时间，每段到点先读栅栏、再问一次设备在不在 */
static int
fence_wait_event(struct pan_kmod_dev *dev, HANDLE event, uint32_t n,
                 const struct pan_wddm_fence *ss, const uint64_t *vals,
                 bool wait_any, uint64_t abs_timeout_ns)
{
   const uint64_t t0 = os_time_get_nano();
   uint64_t trace_next_ms = FENCE_TRACE_SLICE_MS;

   for (;;) {
      DWORD left = abs_ns_to_ms(abs_timeout_ns);
      DWORD slice = MIN2(left, (DWORD)PAN_WDDM_FENCE_WAIT_SLICE_MS);
      DWORD wr = WaitForSingleObject(event, slice);
      int st;

      if (wr == WAIT_OBJECT_0)
         return 0;
      if (wr != WAIT_TIMEOUT) {
         mesa_loge("WaitForSingleObject failed: gle=%lu", (unsigned long)GetLastError());
         return -1;
      }

      st = fence_recheck(n, ss, vals, wait_any);
      if (st <= 0)
         return st;

      /* 开诊断时每等满 5 s 把同一批对象再写一行（多一个
       * wait_ms 字段），并查一遍挂着的 GPU 等待 */
      if (fence_trace_on()) {
         uint64_t waited_ms = (os_time_get_nano() - t0) / 1000000ull;

         if (waited_ms >= trace_next_ms) {
            for (uint32_t i = 0; i < n; i++) {
               fence_trace_cpu("cpu_wait", &ss[i], vals[i],
                               pan_wddm_fence_read(&ss[i]), waited_ms);
               fence_trace_pending_check(&ss[i]);
            }
            trace_next_ms = waited_ms + FENCE_TRACE_SLICE_MS;
         }
      }
      if (pan_wddm_kmod_dev_probe_removed(dev)) {
         fence_log_stopped(&ss[0], vals[0], t0);
         return -ENODEV;
      }
      if (left <= slice)
         return -ETIMEDOUT;
   }
}

#else /* !_WIN32 */

/*
 * Linux 来宾档的 CPU 等待：没有 Windows 事件，也没有 SEH，改为每 1 ms 直读
 * CPU 映射的栅栏值。约定与 Windows 档相同：返回 0 = 满足，-ETIMEDOUT = 到点，
 * -ENODEV = 读到 TDR 饱和值或设备已移除。每 PAN_WDDM_FENCE_WAIT_SLICE_MS
 * 问一次设备还在不在，避免设备停掉后无限等下去。
 */
static int
fence_wait_poll(struct pan_kmod_dev *dev, uint32_t n,
                const struct pan_wddm_fence *ss, const uint64_t *vals,
                bool wait_any, uint64_t abs_timeout_ns)
{
   const uint64_t t0 = os_time_get_nano();
   uint64_t probe_next_ms = PAN_WDDM_FENCE_WAIT_SLICE_MS;

   for (;;) {
      int st = fence_recheck(n, ss, vals, wait_any);
      uint64_t elapsed_ms;

      if (st <= 0)
         return st;

      elapsed_ms = (os_time_get_nano() - t0) / 1000000ull;
      if (abs_timeout_ns != OS_TIMEOUT_INFINITE &&
          (uint64_t)os_time_get_nano() >= abs_timeout_ns)
         return -ETIMEDOUT;

      if (elapsed_ms >= probe_next_ms) {
         if (pan_wddm_kmod_dev_probe_removed(dev)) {
            fence_log_stopped(&ss[0], vals[0], t0);
            return -ENODEV;
         }
         probe_next_ms = elapsed_ms + PAN_WDDM_FENCE_WAIT_SLICE_MS;
      }

      os_time_sleep(1000);   /* 1 ms */
   }
}

#endif /* _WIN32 */

/*
 * CPU 等一组 (fence, value) 点。控制流逐行对应 vk_wddm_sync_wait_many：
 * 快路径（已满足就不进内核；等 0 视为恒满足——vk_drm_syncobj.c 同款：
 * ALL 无影响、ANY 立即成功）任一对象读到 TDR 饱和值 = 设备丢失（等 0 的点
 * 也一样报——设备已死，别再装作恒满足）不满足时 WaitFromCpu + 异步
 * 事件 + WaitForSingleObject（kmtsmoke.c WaitFence 形态；Flags.WaitAny：
 * d3dukmdt.h）事件到了也要复核——等待期间 TDR 饱和 fence 会把等待
 * 立即"满足"（20c），WAIT_OBJECT_0 不代表真信号（复核只查进过内核等待的对象）。
 * 设备已移除就不进内核等，回 -ENODEV；等待分段，段到点复查
 * 栅栏与设备（fence_wait_event），无限等待也会在设备移除后返回。
 */
int
pan_wddm_fence_wait_from_cpu(struct pan_kmod_dev *dev, uint32_t count,
                             const struct pan_wddm_fence *fences,
                             const uint64_t *values, bool wait_any,
                             uint64_t abs_timeout_ns)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   bool any_sat = false, all_sat = true;
   int ret = 0;
   uint32_t n = 0;

   if (count == 0)
      return 0;
   STACK_ARRAY(D3DKMT_HANDLE, hs, count);
   STACK_ARRAY(uint64_t, vals, count);
   STACK_ARRAY(struct pan_wddm_fence, ss, count);

   for (uint32_t i = 0; i < count; i++) {
      uint64_t cur = pan_wddm_fence_read(&fences[i]);

      if (cur == PAN_WDDM_FENCE_TDR_VALUE) {
         ret = -ENODEV;
         goto out;
      }
      if (values[i] > 0) {
         hs[n] = fences[i].handle;
         vals[n] = values[i];
         ss[n] = fences[i];
         n++;
      }
      bool sat = values[i] == 0 || cur >= values[i];

      any_sat |= sat;
      all_sat &= sat;
   }

   if (!((wait_any) ? any_sat : all_sat)) {
      /* rk3588gpu-win （定 2 顺带）超时点已过（含 0）——上面的快路径已经
       * 读过 fence、没满足，直接回 -ETIMEDOUT，不进内核。bo_wait(…, 0) 的缓存
       * 查找由此变纯读（pan_bo.c cache_fetch 的判忙路径不再有内核往返） */
      if (abs_timeout_ns != OS_TIMEOUT_INFINITE &&
          abs_timeout_ns <= (uint64_t)os_time_get_nano()) {
         ret = -ETIMEDOUT;
         goto out;
      }

      /* 要阻塞的等待先看设备。已移除时等不到点，不进内核 */
      if (pan_wddm_kmod_dev_is_removed(dev)) {
         fence_log_stopped(&ss[0], vals[0], os_time_get_nano());
         ret = -ENODEV;
         goto out;
      }

#ifdef _WIN32
      HANDLE event = CreateEventA(NULL, FALSE, FALSE, NULL);

      if (event == NULL) {
         ret = -ENOMEM;
      } else {
         D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU args = {0};
         NTSTATUS nt;

         args.hDevice = wdev->hDevice;
         args.ObjectCount = n;
         args.ObjectHandleArray = hs;
         args.FenceValueArray = vals;
         args.hAsyncEvent = event;
         if (wait_any)
            args.Flags.WaitAny = 1;

         /* 进内核等待前逐个写一行诊断（对象/要等的点/
          * 当前值），并查一遍挂着的 GPU 等待（补"还在等"的行）。 */
         for (uint32_t i = 0; i < n; i++) {
            fence_trace_cpu("cpu_wait", &ss[i], vals[i],
                            pan_wddm_fence_read(&ss[i]), 0);
            fence_trace_pending_check(&ss[i]);
         }

         nt = PAN_WDDM_CALL(wdev, wait_for_synchronization_object_from_cpu,
                            &args);
         if (nt != 0) {
            static struct pan_wddm_fence_fail_site site;
            char objs[384];

            if (pan_wddm_fence_fail_first(&site,
                                          "D3DKMTWaitForSynchronizationObjectFromCpu",
                                          nt)) {
               fence_fmt_objs(objs, sizeof(objs), args.ObjectCount,
                              args.ObjectHandleArray, "FenceValueArray",
                              args.FenceValueArray, ss);
               mesa_loge("D3DKMTWaitForSynchronizationObjectFromCpu failed: "
                         "nt=0x%08lX hDevice=0x%X %s hAsyncEvent=%p Flags=0x%X",
                         (unsigned long)(uint32_t)nt, (unsigned)args.hDevice, objs,
                         (void *)args.hAsyncEvent, (unsigned)args.Flags.Value);
            }
            ret = fence_nt_ret(nt);
         } else {
            ret = fence_wait_event(dev, event, n, ss, vals, wait_any,
                                   abs_timeout_ns);
         }
         CloseHandle(event);   /* 内核等待持有事件对象引用，句柄随时可关（dzn_sync.c） */
      }
#else
      /* Linux 来宾档没有 Windows 事件：直读 CPU 映射的栅栏值轮询等。不用
       * wdev，也不要 hDevice。 */
      (void)wdev;
      ret = fence_wait_poll(dev, n, ss, vals, wait_any, abs_timeout_ns);
#endif

      if (ret == 0) {
         for (uint32_t i = 0; i < n; i++) {
            if (pan_wddm_fence_read(&ss[i]) == PAN_WDDM_FENCE_TDR_VALUE) {
               ret = -ENODEV;
               break;
            }
         }
      }
   }

out:
   STACK_ARRAY_FINISH(hs);
   STACK_ARRAY_FINISH(vals);
   STACK_ARRAY_FINISH(ss);
   return ret;
}

int
pan_wddm_fence_wait_from_gpu(struct pan_kmod_dev *dev, uint64_t hcontext,
                             uint32_t count, const struct pan_wddm_fence *fences,
                             const uint64_t *values)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   int ret = 0;
   uint32_t n = 0;

   if (count == 0)
      return 0;
   STACK_ARRAY(D3DKMT_HANDLE, hs, count);
   STACK_ARRAY(uint64_t, vals, count);
   STACK_ARRAY(struct pan_wddm_fence, ss, count);   /* 与 hs 一一对应，日志读当前值用 */

   for (uint32_t i = 0; i < count; i++) {
      if (values[i] == 0)
         continue;   /* 等 0 = no-op（vk_drm_syncobj.c 同款） */
      hs[n] = fences[i].handle;
      vals[n] = values[i];
      ss[n] = fences[i];
      n++;
   }

   if (n > 0) {
      struct pan_wddm_hwq_rec *rec =
         fence_hwq_rec(wdev, hcontext, false);

      /* 挂等待前逐个写一行诊断（对象/要等的点/当前值），
       * 并把 (对象, 点, 挂上的时刻) 记进小表，等超过 5 s 还没到点时补写一行。
       * 排在硬件队列上与排在上下文上都写：开关只开日志，不改选路与调用。 */
      for (uint32_t i = 0; i < n; i++) {
         fence_trace_gpu("gpu_wait", hcontext, &ss[i], vals[i],
                         pan_wddm_fence_read(&ss[i]), 0);
         fence_trace_pending_add(ss[i].handle, vals[i]);
      }

      if (rec != NULL) {
         /* 打开时：同一个等待广播到组里的每一条硬件队列，任何一条流都被它挡住
          * [SDK: shared/d3dkmthk.h]。队列内的顺序让后面的提交与信号
          * 都排在这些等待之后 */
         ret = fence_hwq_wait_broadcast(wdev, (uint32_t)hcontext, n, hs, vals);
      } else {
         /* 未打开：一次 WaitFromGpu 带多对象（d3dkmthk.h； -Wbs
          * 开发板验过）hContext 由传输按参数填（xport 文件头注），结构逐字节
          * 与改动前相同 */
         D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU args = {0};
         NTSTATUS nt;

         args.ObjectCount = n;
         args.ObjectHandleArray = hs;
         args.MonitoredFenceValueArray = vals;
         nt = PAN_WDDM_CALL(wdev, wait_for_synchronization_object_from_gpu, &args,
                            hcontext);
         if (nt != 0) {
            static struct pan_wddm_fence_fail_site site;
            char objs[384];

            if (pan_wddm_fence_fail_first(&site,
                                          "D3DKMTWaitForSynchronizationObjectFromGpu",
                                          nt)) {
               fence_fmt_objs(objs, sizeof(objs), args.ObjectCount,
                              args.ObjectHandleArray, "MonitoredFenceValueArray",
                              args.MonitoredFenceValueArray, ss);
               mesa_loge("D3DKMTWaitForSynchronizationObjectFromGpu failed: "
                         "nt=0x%08lX hContext=0x%llX %s",
                         (unsigned long)(uint32_t)nt, (unsigned long long)hcontext,
                         objs);
            }
            ret = fence_nt_ret(nt);
         }
      }
   }

   STACK_ARRAY_FINISH(hs);
   STACK_ARRAY_FINISH(vals);
   STACK_ARRAY_FINISH(ss);
   return ret;
}

/* 未打开硬件调度时的 GPU 信号：带 Flags 的二版结构（一版
 * D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU 没有 Flags 字段，排队值抬高当前值
 * 时只能被拒）。上下文句柄经广播数组携带：个数恒 1、数组指向本函数的一个元素，
 * 第 0 项由传输按参数填 [SDK: shared/d3dkmthk.h]。对象与值的数组由调用方填好，
 * 结构与 count == 1 时逐字节相同；count > 1 时一次带上全部对象（v2 结构的
 * ObjectCount/ObjectHandleArray/MonitoredFenceValueArray 就是数组，
 * [SDK: shared/d3dkmthk.h]）。 */
static int
fence_ctx_signal_objects(struct pan_wddm_kmod_dev *wdev, uint64_t hcontext,
                         uint32_t count, const struct pan_wddm_fence *fences,
                         const uint64_t *values, bool allow_rewind)
{
   D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 args = {0};
   D3DKMT_HANDLE ctx32 = 0;
   NTSTATUS nt;
   int ret = 0;
   STACK_ARRAY(D3DKMT_HANDLE, handles, count);
   STACK_ARRAY(struct pan_wddm_fence, ss, count);

   for (uint32_t i = 0; i < count; i++) {
      handles[i] = fences[i].handle;
      ss[i] = fences[i];
   }

   args.Flags.AllowFenceRewind = allow_rewind;
   args.BroadcastContextCount = 1;
   args.BroadcastContextArray = &ctx32;
   args.ObjectCount = count;
   args.ObjectHandleArray = handles;
   args.MonitoredFenceValueArray = values;
   nt = PAN_WDDM_CALL(wdev, signal_synchronization_object_from_gpu, &args,
                      hcontext);
   if (fence_rewind_retry_objects(nt, args.Flags.AllowFenceRewind, count,
                                  fences, values)) {
      args.Flags.AllowFenceRewind = 1;
      nt = PAN_WDDM_CALL(wdev, signal_synchronization_object_from_gpu, &args,
                         hcontext);
   }
   if (nt != 0) {
      static struct pan_wddm_fence_fail_site site;
      char objs[384];

      if (pan_wddm_fence_fail_first(&site,
                                    "D3DKMTSignalSynchronizationObjectFromGpu2", nt)) {
         fence_fmt_objs(objs, sizeof(objs), args.ObjectCount,
                        args.ObjectHandleArray, "MonitoredFenceValueArray",
                        args.MonitoredFenceValueArray, ss);
         mesa_loge("D3DKMTSignalSynchronizationObjectFromGpu2 failed: "
                   "nt=0x%08lX hContext=0x%llX BroadcastContextCount=%lu %s "
                   "Flags=0x%X",
                   (unsigned long)(uint32_t)nt, (unsigned long long)hcontext,
                   (unsigned long)args.BroadcastContextCount, objs,
                   (unsigned)args.Flags.Value);
      }
      ret = fence_nt_ret(nt);
   }

   STACK_ARRAY_FINISH(handles);
   STACK_ARRAY_FINISH(ss);
   return ret;
}

/* 同一提交里的多个 GPU 信号合并成一次 syscall（信号队列上的 join 等待本来与
 * 对象无关，只做一次；上下文路径一次带全部对象）。对象、值数组由调用方填好，
 * 所有对象属于同一个 hcontext（组）。返回值与日志同单对象路径：第一个失败的状态
 * 码换算结果。
 *
 * 同一次提交里同一个对象出现两次时退回逐个发：一次信号包带同一对象的两个值，
 * 系统对"批量里重复对象"的处理没有实测，逐个发的语义与改动前逐字相同。 */
int
pan_wddm_fence_signal_many_from_gpu(struct pan_kmod_dev *dev, uint64_t hcontext,
                                    uint32_t count,
                                    const struct pan_wddm_fence *fences,
                                    const uint64_t *values)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   bool allow_rewind = false;

   if (count == 0)
      return 0;

   for (uint32_t i = 0; i < count; i++) {
      for (uint32_t j = 0; j < i; j++) {
         if (fences[i].handle == fences[j].handle) {
            int ret = 0;

            for (uint32_t k = 0; k < count; k++) {
               int one = pan_wddm_fence_signal_from_gpu(dev, hcontext,
                                                        &fences[k], values[k]);

               if (one)
                  ret = one;
            }
            return ret;
         }
      }
   }

   /* 标志规则与 CPU 信号相同（pan_wddm_fence_signal_from_cpu 前的说明第 1、2 条），
    * 先算标志再记账（本次的值也算进后续调用的排队值）。整批共用一个
    * AllowFenceRewind：任一对象需要带就带（标志只影响"已排队的值先执行"的那一种
    * 倒回，带上对别的对象没有害处，见上下文路径的说明） */
   for (uint32_t i = 0; i < count; i++)
      allow_rewind |= fence_rewind_needed(pan_wddm_fence_read(&fences[i]),
                                          values[i],
                                          fence_queued_max(&fences[i]));

   for (uint32_t i = 0; i < count; i++)
      fence_queued_record(&fences[i], values[i]);

   /* 信号前逐个写一行诊断（缺省关），并查一遍挂着的 GPU
    * 等待（超过 5 s 还没到点的补写一行"还在等"）。排在硬件队列上与排在上下文
    * 上都写：开关只开日志，不改选路与调用。 */
   for (uint32_t i = 0; i < count; i++) {
      fence_trace_gpu("gpu_signal", hcontext, &fences[i], values[i],
                      pan_wddm_fence_read(&fences[i]), 0);
      fence_trace_pending_check(&fences[i]);
   }

   if (fence_hwq_rec(wdev, hcontext, true) != NULL) {
      /* 打开时：一次信号包排在组的最后一条硬件队列上；N > 1 时先在该队列上等
       * 其余队列的进度栅栏到点，见 fence_hwq_signal_objects。结构用广播数组，
       * 本后端恒一个队列，第 0 项由传输按参数填；Flags 按上面同一条规则带
       * AllowFenceRewind [SDK: shared/d3dkmthk.h] */
      return fence_hwq_signal_objects(wdev, (uint32_t)hcontext, count, fences,
                                      values, allow_rewind);
   }

   return fence_ctx_signal_objects(wdev, hcontext, count, fences, values,
                                   allow_rewind);
}

int
pan_wddm_fence_signal_from_gpu(struct pan_kmod_dev *dev, uint64_t hcontext,
                               const struct pan_wddm_fence *fence, uint64_t value)
{
   return pan_wddm_fence_signal_many_from_gpu(dev, hcontext, 1, fence, &value);
}

/* rk3588gpu-win：先排信号包、再 CPU 等同一点（头文件注释）。不先查当前值：
 * 屏障的意义是"本上下文此前排进的等待都已满足"，只有这次排进去的信号包到点
 * 才说明这一点，fence 先前的值说明不了。打开硬件调度时信号包经
 * pan_wddm_fence_signal_from_gpu 排在组的硬件队列上，队列内的顺序保证先排进
 * 等待先满足 */
int
pan_wddm_fence_context_barrier(struct pan_kmod_dev *dev, uint64_t hcontext,
                               const struct pan_wddm_fence *fence, uint64_t value,
                               uint64_t abs_timeout_ns)
{
   int ret = pan_wddm_fence_signal_from_gpu(dev, hcontext, fence, value);

   if (ret)
      return ret;
   return pan_wddm_fence_wait_from_cpu(dev, 1, fence, &value, false,
                                       abs_timeout_ns);
}

bool
pan_wddm_fence_hw_sch_enabled(struct pan_kmod_dev *dev)
{
   return pan_wddm_kmod_hw_sch_enabled(to_wddm_dev(dev));
}

/* 旧式栅栏的 GPU 等：union 填标量 FenceValue，不填 MonitoredFenceValueArray。
 * hContext 由传输按参数填（xport 文件头注）。硬件调度打开时不调内核：旧式栅栏
 * 排不进硬件队列 */
int
pan_wddm_fence_wait_legacy_from_gpu(struct pan_kmod_dev *dev, uint64_t hcontext,
                                    uint32_t handle, uint64_t value)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU args = {0};
   D3DKMT_HANDLE h = (D3DKMT_HANDLE)handle;
   NTSTATUS nt;

   if (value == 0)
      return 0;   /* 等 0 = no-op，与 wait_from_gpu 同一口径 */

   if (pan_wddm_kmod_hw_sch_enabled(wdev)) {
      static uint32_t refused;

      if (p_atomic_inc_return(&refused) == 1)
         mesa_loge("pan_wddm_fence: legacy fence wait refused: the device uses "
                   "hardware queues (hcontext=0x%llX handle=0x%X "
                   "FenceValue=%llu)",
                   (unsigned long long)hcontext, (unsigned)handle,
                   (unsigned long long)value);
      return -1;
   }

   args.ObjectCount = 1;
   args.ObjectHandleArray = &h;
   args.FenceValue = value;
   nt = PAN_WDDM_CALL(wdev, wait_for_synchronization_object_from_gpu, &args,
                      hcontext);
   if (nt != 0) {
      static struct pan_wddm_fence_fail_site site;

      if (pan_wddm_fence_fail_first(&site,
                                    "D3DKMTWaitForSynchronizationObjectFromGpu",
                                    nt))
         mesa_loge("D3DKMTWaitForSynchronizationObjectFromGpu failed: "
                   "nt=0x%08lX hContext=0x%llX ObjectCount=%u "
                   "ObjectHandleArray=[0x%X] FenceValue=%llu",
                   (unsigned long)(uint32_t)nt,
                   (unsigned long long)hcontext, (unsigned)args.ObjectCount,
                   (unsigned)h, (unsigned long long)value);
      return fence_nt_ret(nt);
   }

   return 0;
}

/* 旧式栅栏的 GPU 信号：二版结构（带 Flags），union 填标量 FenceValue。
 * 上下文经广播数组携带，个数恒 1、第 0 项由传输按参数填。Flags 取 0：旧式
 * 栅栏没有 CPU 映射，不参与排队值的记账（AllowFenceRewind 只用于监视栅栏） */
int
pan_wddm_fence_signal_legacy_from_gpu(struct pan_kmod_dev *dev,
                                     uint64_t hcontext, uint32_t handle,
                                     uint64_t value)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 args = {0};
   D3DKMT_HANDLE h = (D3DKMT_HANDLE)handle;
   D3DKMT_HANDLE ctx32 = 0;
   NTSTATUS nt;

   if (pan_wddm_kmod_hw_sch_enabled(wdev)) {
      static uint32_t refused;

      if (p_atomic_inc_return(&refused) == 1)
         mesa_loge("pan_wddm_fence: legacy fence signal refused: the device "
                   "uses hardware queues (hcontext=0x%llX handle=0x%X "
                   "FenceValue=%llu)",
                   (unsigned long long)hcontext, (unsigned)handle,
                   (unsigned long long)value);
      return -1;
   }

   args.Flags.Value = 0;
   args.BroadcastContextCount = 1;
   args.BroadcastContextArray = &ctx32;
   args.ObjectCount = 1;
   args.ObjectHandleArray = &h;
   args.FenceValue = value;
   nt = PAN_WDDM_CALL(wdev, signal_synchronization_object_from_gpu, &args,
                      hcontext);
   if (nt != 0) {
      static struct pan_wddm_fence_fail_site site;

      if (pan_wddm_fence_fail_first(&site,
                                    "D3DKMTSignalSynchronizationObjectFromGpu2",
                                    nt))
         mesa_loge("D3DKMTSignalSynchronizationObjectFromGpu2 failed: "
                   "nt=0x%08lX hContext=0x%llX BroadcastContextCount=%lu "
                   "ObjectCount=%u ObjectHandleArray=[0x%X] "
                   "FenceValue=%llu Flags=0x%X",
                   (unsigned long)(uint32_t)nt,
                   (unsigned long long)hcontext,
                   (unsigned long)args.BroadcastContextCount,
                   (unsigned)args.ObjectCount, (unsigned)h,
                   (unsigned long long)value, (unsigned)args.Flags.Value);
      return fence_nt_ret(nt);
   }

   return 0;
}

#endif /* PAN_WDDM */
