/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：VID-D12V-QUE
 */

/*
 * 延后段的工作线程与暂存块（模块文档 rk3588gpu-win/docs/video/d3d12-video/queue/）。
 *
 * 一条解码或编码队列一个工作线程，第一次有延后段时经 CreateThread 建出。任务按
 * 段号入一个先进先出的链表，载荷在入队时拷贝（与命令列表的内存脱开）。工作线程
 * 逐个取任务：在影子上下文上 GPU 等 P ≥ k（由任务自己的提交带上）、执行任务，
 * 然后 CPU 信号 X = k。任务失败仍信号 X = k，第一次失败写完整行（段号、任务名、
 * 返回码），同一原因此后只计数，线程结束时写一行汇总（deferred task failures:
 * <n>），后面的段仍然。设备已移除时只按段号信号 X、不执行任务。
 *
 * 锁：worker_registry_lock 保护"队列对象到工作线程"的表，w->lock 保护任务表、
 * 停止位、已发出的最大段号与失败计数。持这两把锁做入队、出队与状态读写，另在
 * w->lock 内读一次 X 的当前值（内核的监视栅栏），据此决定要不要信号并更新已发出
 * 的最大段号；CPU 信号本身在锁外发出，不做 CPU 等待。任务里的 CPU 等、暂存块的
 * 建与拆、后端的提交都在释放锁之后做。先读当前值再信号，使拆队列的排空与工作线程
 * 的信号不会把栅栏倒退。拆队列时 d3d12_queue.c 在拆上下文组之前经
 * d3d12_video_exec_shutdown 调到本文件。
 *
 * 暂存块：每组一块 CPU 可见的内部缓冲（后端 scratch_create），按段号循环分格。
 * 第 k 段写格 k % 16 之前 CPU 等 Q ≥ k − 16，使该格上一次的伴随拷贝已经完成。
 *
 * 诊断开关：RK_D3D12_VIDEO_SEGMENT_PROBE 按进程读一次（第一次要 append 探针段时）。
 * 前 8 次 append 之后各写一行 video segment probe，第 9 次起只计数、不写行。写行的
 * 那一对，执行器在空延后段之后紧跟一个只有 P 信号的量时段；工作线程从 CPU 信号 X
 * 之前一刻量到 CPU 等到量时段的 P。
 *
 * W 专用队列：工作线程在任务里要往 Mali 上做的事经 d3d12_video_worker_cmdbuf_begin
 * / _submit_wait 录、交、等，走组里的 W 专用节点 0 PanVK 队列（不变式见
 * d3d12_video_deferred.h 的文件头）。命令池在第一次 _begin 时建，工作线程结束时拆；
 * 有"在途"的命令缓冲时留着不拆。诊断开关打开时，前 8 个空延后段的任务各在这条
 * 队列上交一张只有关闭屏障的命令缓冲并写一行 video worker queue probe。
 */

#include "d3d12_video_deferred.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#include "util/os_time.h"

#include "d3d12_device.h"
#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_rules.h"
#include "d3d12_log.h"
#include "d3d12_queue.h"
#include "d3d12_queue_rules.h"
#include "d3d12_video_exec.h"

/* 暂存块的一格上一次的拷贝最多等 10 秒（与拆队列等最后一个提交点同一量级）。
 * 探针段等量时段的段起点最多等 100 毫秒：量时段与空延后段在同一批里、紧跟主上下文
 * 的"等 X"，正常远小于它；等不到时按已过的时间写行，不把工作线程停在这里。 */
#define D3D12_VIDEO_SCRATCH_WAIT_MS 10000u
#define D3D12_VIDEO_PROBE_WAIT_MS 100u

/* 一条排队的延后段：任务副本、载荷副本与段号。载荷单独分配，入队之后不再引用
 * 调用方的内存。 */
struct d3d12_deferred_entry {
   struct d3d12_deferred_entry *next;
   struct d3d12_video_job job;
   void *payload;
   uint32_t segment;
};

/* 工作线程。thread 为空表示线程建失败或已经结束；scratch_* 第一次要格时填好，
 * 线程结束时拆。current_segment 只在工作线程内写、任务内读。
 *
 * W 专用队列一侧的状态（第 3 条到第 8 条）：cmdbuf_pool 第一次 _begin 时建，
 * 线程结束时拆；cmdbuf 是上一次交出的那一张，下一次 _begin 作为 reuse 交回，
 * 稳态只有一张；cmdbuf_open 为真表示它已取用、未交出；cmdbuf_in_flight 为真表示
 * 上一次提交可能仍在 GPU 上（等待超时或失败），此后 _begin 一律回设备移除，
 * 命令池也不拆。只有工作线程读写这几项。 */
struct d3d12_video_worker {
   struct d3d12_device *dev;
   struct d3d12_queue *queue;
   void *group;
   const struct d3d12_video_backend *backend;
   D3D12DDI_COMMAND_QUEUE_FLAGS queue_type;

   HANDLE thread;
   DWORD thread_id;
   SRWLOCK lock;
   CONDITION_VARIABLE work_cv;
   struct d3d12_deferred_entry *head;
   struct d3d12_deferred_entry *tail;
   bool stop;
   bool device_removed;

   uint32_t current_segment;

   /* 本队列影子上下文的用户序号（w->lock 保护）：从 1 起，每个影子上下文一个。
    * 挂在工作线程上而不是编码器堆上：堆重建时序号继续增长，旧堆留在结果环里的
    * 项不会被新堆的第一帧命中。 */
   uint64_t seq_next;

   /* 信号 X 用（w->lock 保护）：已发出的最大段号。锁内比较与更新，锁外只用局部值
    * 发信号，两次信号不会换成更小的值。 */
   uint64_t signalled_max;

   /* 失败计数（w->lock 保护）：同一原因只写第一次的完整行，其余只计数，线程结束时
    * 写一行汇总。任务失败与暂存块的等待失败分开计数。 */
   uint32_t task_failures;
   uint32_t scratch_wait_failures;

   void *scratch_handle;
   void *scratch_cpu;
   uint64_t scratch_gpu_va;

   /* W 专用队列的命令池与命令缓冲（只在工作线程内读写）。 */
   void *cmdbuf_pool;
   void *cmdbuf;
   bool cmdbuf_open;
   bool cmdbuf_in_flight;
   uint64_t in_flight_point;
   bool worker_queue_first_logged;
};

/* 队列对象到工作线程的表。队列对象拆掉时经 d3d12_video_exec_shutdown 摘掉一项，
 * 队列内存被复用时不会撞上旧的一项。 */
struct d3d12_worker_entry {
   struct d3d12_worker_entry *next;
   struct d3d12_queue *queue;
   struct d3d12_video_worker *worker;
};

static SRWLOCK worker_registry_lock = SRWLOCK_INIT;
static struct d3d12_worker_entry *worker_registry;

static DWORD WINAPI
video_worker_proc(void *param);

/* ---- 诊断开关 -------------------------------------------------------------- */

static SRWLOCK probe_lock = SRWLOCK_INIT;
static bool probe_read;
static bool probe_on;
static const char *probe_test_value;
static volatile LONG probe_batches;

/* 读一次开关：环境变量恰为 "1" 时打开；不存在或 "0" 时关闭；其它取值按关并把原值
 * 写进一行原因。单测可以经 d3d12_video_segment_probe_set_test_value 换掉取值。 */
bool
d3d12_video_segment_probe_enabled(void)
{
   char value[32];
   const char *text = NULL;
   bool on = false;

   AcquireSRWLockExclusive(&probe_lock);
   if (!probe_read) {
      DWORD n = 0;

      probe_read = true;
      if (probe_test_value != NULL) {
         text = probe_test_value;
      } else {
         n = GetEnvironmentVariableA("RK_D3D12_VIDEO_SEGMENT_PROBE", value,
                                     (DWORD)sizeof(value));
         if (n > 0 && n < sizeof(value))
            text = value;
      }

      if (text != NULL && strcmp(text, "1") == 0) {
         on = true;
      } else if (text != NULL && strcmp(text, "0") != 0) {
         d3d12_log("video segment probe switch: RK_D3D12_VIDEO_SEGMENT_PROBE=%s "
                   "is not 0 or 1, the probe stays off",
                   text);
      }
      probe_on = on;
   }
   on = probe_on;
   ReleaseSRWLockExclusive(&probe_lock);
   return on;
}

void
d3d12_video_segment_probe_set_test_value(const char *value)
{
   AcquireSRWLockExclusive(&probe_lock);
   probe_test_value = value;
   probe_read = false;
   probe_on = false;
   InterlockedExchange(&probe_batches, 0);
   ReleaseSRWLockExclusive(&probe_lock);
}

/* 一段探针段在本进程里是第几次：执行器每 append 一对探针段调一次。返回 1 起；
 * 前 8 次的那一对要写行。 */
uint32_t
d3d12_video_segment_probe_next(void)
{
   LONG n = InterlockedIncrement(&probe_batches);

   return n > 0 ? (uint32_t)n : 1u;
}

/* ---- 工作线程 -------------------------------------------------------------- */

/* 在 w->lock 内决定要不要把 X 信号到本段段号：先比已发出的最大段号，再读一次栅栏
 * 的当前值，已经到点或更大时不信号。返回真表示调用方要在锁外发出这一次信号。 */
static bool
video_worker_signal_needed_locked(struct d3d12_video_worker *w, uint32_t segment)
{
   const struct d3d12_video_backend *backend = w->backend;

   if (backend == NULL || backend->group_cpu_signal == NULL)
      return false;
   if (segment <= w->signalled_max)
      return false;
   if (backend->group_fence_read != NULL &&
       backend->group_fence_read(w->group, D3D12_VIDEO_FENCE_DEFERRED_DONE) >=
          segment)
      return false;
   w->signalled_max = segment;
   return true;
}

/* 把 X 信号到本段段号。锁内只读栅栏与已发出的最大段号，内核的 CPU 信号在锁外发出：
 * 拆队列的排空与工作线程可能同时想信号不同的段号，两者都先读后决定，栅栏不会倒退。
 * 已经是更大值时不再信号。原因行只写第一次，之后只计数。 */
static void
video_worker_signal_done(struct d3d12_video_worker *w, uint32_t segment,
                         const char *why)
{
   const struct d3d12_video_backend *backend = w->backend;
   bool need;
   HRESULT hr;

   if (backend == NULL || backend->group_cpu_signal == NULL)
      return;

   AcquireSRWLockExclusive(&w->lock);
   need = video_worker_signal_needed_locked(w, segment);
   ReleaseSRWLockExclusive(&w->lock);
   if (!need)
      return;

   hr = backend->group_cpu_signal(w->group, D3D12_VIDEO_FENCE_DEFERRED_DONE,
                                  segment);

   if (FAILED(hr)) {
      D3D12_LOG_ONCE("deferred done signal failed",
                     "video deferred worker: queue %p: CPU signalling the "
                     "deferred_done fence to segment %u failed: HRESULT "
                     "0x%08lx (%s)",
                     (void *)w->queue, segment, (unsigned long)hr,
                     why != NULL ? why : "the segment ran");
   }
}

/* 执行器的入队失败路径用：与工作线程同一套"读后决定"，把 X 信号到 segment。有工作
 * 线程时经同一把锁与同一个已发出的最大段号决定（先取 worker_registry_lock 再取
 * w->lock，没有反过来的路径）；没有工作线程（线程无法创建）时这条队列上没有别的信号
 * 者，只按栅栏的当前值决定。两种情况都保证 X 不换成更小的值，假后端同样成立。 */
HRESULT
d3d12_video_exec_signal_deferred_done(struct d3d12_video_exec *ex,
                                      uint64_t segment)
{
   const struct d3d12_video_backend *backend;
   struct d3d12_video_worker *w = NULL;
   struct d3d12_worker_entry *item;
   bool need = true;

   if (ex == NULL || ex->group == NULL || ex->dev == NULL ||
       ex->dev->backend == NULL)
      return E_INVALIDARG;
   backend = ex->dev->backend->video;
   if (backend == NULL || backend->group_cpu_signal == NULL)
      return E_FAIL;

   AcquireSRWLockExclusive(&worker_registry_lock);
   for (item = worker_registry; item != NULL; item = item->next) {
      if (item->queue == ex->queue) {
         w = item->worker;
         break;
      }
   }
   if (w != NULL) {
      AcquireSRWLockExclusive(&w->lock);
      need = video_worker_signal_needed_locked(w, (uint32_t)segment);
      ReleaseSRWLockExclusive(&w->lock);
   } else if (backend->group_fence_read != NULL) {
      need = backend->group_fence_read(ex->group,
                                       D3D12_VIDEO_FENCE_DEFERRED_DONE) <
             segment;
   }
   ReleaseSRWLockExclusive(&worker_registry_lock);

   if (!need)
      return S_OK;
   return backend->group_cpu_signal(ex->group, D3D12_VIDEO_FENCE_DEFERRED_DONE,
                                   segment);
}

/* 一段探针段量一次"CPU 信号 X 到主上下文下一包完成"的延时：signal_ns 是 CPU 信号
 * X 之前一刻，下一包是执行器紧跟"等 X"放的量时段 P = segment + 1。等不到时按已过
 * 的时间写行，原因行只写第一次。 */
static void
video_worker_probe_latency(struct d3d12_video_worker *w, uint32_t segment,
                           uint32_t companion_us, uint64_t signal_ns)
{
   uint64_t t1;
   HRESULT hr;

   hr = d3d12_video_worker_cpu_wait(w, D3D12_VIDEO_FENCE_SEG_START, segment + 1u,
                                    D3D12_VIDEO_PROBE_WAIT_MS);
   t1 = (uint64_t)os_time_get_nano();
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("segment probe wait",
                     "video segment probe: queue %p: CPU waiting the seg_start "
                     "fence for segment %u (the timing segment right after the "
                     "wait on deferred_done %u) failed: HRESULT 0x%08lx, the "
                     "line reports the elapsed time",
                     (void *)w->queue, segment + 1u, segment,
                     (unsigned long)hr);
   }
   d3d12_log("video segment probe queue=%s k=%u companion_us=%u "
             "deferred_signal_to_gpu_us=%llu",
             d3d12_queue_type_name(w->queue_type), segment,
             (unsigned)companion_us,
             (unsigned long long)((t1 - signal_ns) / 1000u));
}

/* 诊断开关的 W 专用队列一行：run 成功之后、取 signal_ns 与信号 X 之前，在 W 专用
 * 队列上取一张空命令缓冲（命令缓冲里只有关闭前的全局屏障）交出去并 CPU 等到完成，
 * 量这一段的总耗时。放在取 signal_ns 之前，deferred_signal_to_gpu_us 的量法不受
 * 影响；开关关闭时这段不会被调到（probe_signal_latency 只在开关打开时为真）。 */
static void
video_worker_queue_probe(struct d3d12_video_worker *w, uint32_t segment)
{
   void *cmdbuf = NULL;
   uint64_t start, end;
   HRESULT hr;

   start = (uint64_t)os_time_get_nano();
   hr = d3d12_video_worker_cmdbuf_begin(w, &cmdbuf);
   if (SUCCEEDED(hr))
      hr = d3d12_video_worker_cmdbuf_submit_wait(w, cmdbuf);
   end = (uint64_t)os_time_get_nano();
   d3d12_log("video worker queue probe queue=%s k=%u submit_wait_us=%llu "
             "hr=0x%08lx",
             d3d12_queue_type_name(w->queue_type), segment,
             (unsigned long long)((end - start) / 1000u), (unsigned long)hr);
}

/* 工作线程：先进先出取任务。任务执行与等栅栏都在表锁之外。 */
static DWORD WINAPI
video_worker_proc(void *param)
{
   struct d3d12_video_worker *w = param;

   for (;;) {
      struct d3d12_deferred_entry *entry;
      uint64_t signal_ns;
      uint32_t segment;
      bool removed;
      HRESULT hr;

      AcquireSRWLockExclusive(&w->lock);
      while (w->head == NULL && !w->stop)
         SleepConditionVariableSRW(&w->work_cv, &w->lock, INFINITE, 0);
      if (w->head == NULL && w->stop) {
         ReleaseSRWLockExclusive(&w->lock);
         break;
      }
      entry = w->head;
      w->head = entry->next;
      if (w->head == NULL)
         w->tail = NULL;
      segment = entry->segment;
      removed = w->device_removed;
      ReleaseSRWLockExclusive(&w->lock);

      if (removed || d3d12_device_is_removed(w->dev)) {
         /* 设备已移除：不执行，只信号 X，使已入队的 GPU 等待不永远挂着。 */
         video_worker_signal_done(w, segment, "device removed");
      } else {
         w->current_segment = segment;
         hr = entry->job.run != NULL ? entry->job.run(w, entry->payload)
                                     : E_INVALIDARG;
         if (FAILED(hr)) {
            bool first;

            /* 每段一行会刷满日志：第一次写完整行（段号、任务名、返回码），其后同
             * 一原因只计数，线程结束时写一行汇总。 */
            AcquireSRWLockExclusive(&w->lock);
            first = w->task_failures == 0;
            w->task_failures++;
            ReleaseSRWLockExclusive(&w->lock);
            if (first) {
               d3d12_log("video deferred worker: queue %p: segment %u (job %s) "
                         "failed: HRESULT 0x%08lx, the deferred_done fence is "
                         "signalled to %u and the following segments run (later "
                         "failures of this worker are counted, not written)",
                         (void *)w->queue, segment,
                         entry->job.name != NULL ? entry->job.name : "(unnamed)",
                         (unsigned long)hr, segment);
            }
         }
         /* 任务返回时仍有未交出的命令缓冲：替它结束录制，写一行原因（只写第一
          * 次），下一次 _begin 按 reuse 复用它。 */
         if (w->cmdbuf_open) {
            D3D12_LOG_ONCE("deferred command buffer open",
                           "video deferred worker: queue %p: segment %u (job %s) "
                           "returned with its worker command buffer unsubmitted: "
                           "the recording is ended and the next segment reuses "
                           "the command buffer (later cases are counted, not "
                           "written)",
                           (void *)w->queue, segment,
                           entry->job.name != NULL ? entry->job.name
                                                   : "(unnamed)");
            d3d12_video_worker_cmdbuf_cancel(w, w->cmdbuf);
         }
         /* 诊断开关：在 W 专用队列上量一次提交与完成，写在 X 之前。 */
         if (entry->job.probe_signal_latency && SUCCEEDED(hr))
            video_worker_queue_probe(w, segment);
         signal_ns = (uint64_t)os_time_get_nano();
         video_worker_signal_done(w, segment, NULL);
         if (entry->job.probe_signal_latency && SUCCEEDED(hr))
            video_worker_probe_latency(w, segment,
                                       entry->job.probe_companion_us,
                                       signal_ns);
      }

      if (entry->payload != NULL)
         free(entry->payload);
      free(entry);
   }
   return 0;
}

/* 取本队列的工作线程；没有时建一个（含 CreateThread）。返回 NULL 表示无法创建，
 * 原因已写。 */
static struct d3d12_video_worker *
video_worker_get(struct d3d12_video_exec *ex)
{
   struct d3d12_worker_entry *item;
   struct d3d12_video_worker *w;

   AcquireSRWLockExclusive(&worker_registry_lock);
   for (item = worker_registry; item != NULL; item = item->next) {
      if (item->queue == ex->queue) {
         w = item->worker;
         ReleaseSRWLockExclusive(&worker_registry_lock);
         return w;
      }
   }

   w = calloc(1, sizeof(*w));
   if (w == NULL) {
      ReleaseSRWLockExclusive(&worker_registry_lock);
      D3D12_LOG_ONCE("no worker memory",
                     "video deferred worker: queue %p: no host memory for %u "
                     "bytes, the deferred segment is not queued",
                     (void *)ex->queue, (unsigned)sizeof(*w));
      return NULL;
   }
   item = calloc(1, sizeof(*item));
   if (item == NULL) {
      free(w);
      ReleaseSRWLockExclusive(&worker_registry_lock);
      D3D12_LOG_ONCE("no registry memory",
                     "video deferred worker: queue %p: no host memory for %u "
                     "bytes, the deferred segment is not queued",
                     (void *)ex->queue, (unsigned)sizeof(*item));
      return NULL;
   }

   w->dev = ex->dev;
   w->queue = ex->queue;
   w->group = ex->group;
   w->backend = ex->dev != NULL && ex->dev->backend != NULL
                   ? ex->dev->backend->video
                   : NULL;
   w->queue_type = ex->queue_type;
   InitializeSRWLock(&w->lock);
   InitializeConditionVariable(&w->work_cv);
   w->thread = CreateThread(NULL, 0, video_worker_proc, w, 0, &w->thread_id);
   if (w->thread == NULL) {
      DWORD error = GetLastError();

      free(item);
      free(w);
      ReleaseSRWLockExclusive(&worker_registry_lock);
      D3D12_LOG_ONCE("worker thread create failed",
                     "video deferred worker: queue %p: CreateThread failed "
                     "(GetLastError %lu), the deferred segment is not queued",
                     (void *)ex->queue, (unsigned long)error);
      return NULL;
   }

   item->queue = ex->queue;
   item->worker = w;
   item->next = worker_registry;
   worker_registry = item;
   ReleaseSRWLockExclusive(&worker_registry_lock);

   d3d12_log("video deferred worker: queue %p started (type %s)", (void *)ex->queue,
             d3d12_queue_type_name(ex->queue_type));
   return w;
}

HRESULT
d3d12_video_worker_enqueue(struct d3d12_video_exec *ex,
                           const struct d3d12_video_job *job, uint32_t segment)
{
   struct d3d12_video_worker *w;
   struct d3d12_deferred_entry *entry;

   if (ex == NULL || ex->queue == NULL || job == NULL || job->run == NULL) {
      D3D12_LOG_ONCE("bad deferred job",
                     "video deferred worker: cannot queue a deferred segment: "
                     "executor is %s, queue is %s, job is %s, run is %s",
                     ex == NULL ? "NULL" : "valid",
                     ex != NULL && ex->queue != NULL ? "valid" : "NULL",
                     job == NULL ? "NULL" : "valid",
                     job != NULL && job->run != NULL ? "valid" : "NULL");
      return E_INVALIDARG;
   }

   /* 任务副本与载荷副本分开分配：载荷入队之后不再引用调用方的内存。 */
   entry = calloc(1, sizeof(*entry));
   if (entry == NULL) {
      D3D12_LOG_ONCE("no deferred entry memory",
                     "video deferred worker: queue %p: no host memory for %u "
                     "bytes, segment %u is not queued", (void *)ex->queue,
                     (unsigned)sizeof(*entry), segment);
      return E_OUTOFMEMORY;
   }
   entry->job = *job;
   entry->segment = segment;
   if (job->payload != NULL && job->payload_bytes != 0) {
      entry->payload = malloc(job->payload_bytes);
      if (entry->payload == NULL) {
         free(entry);
         D3D12_LOG_ONCE("no deferred payload memory",
                        "video deferred worker: queue %p: no host memory for "
                        "%u payload bytes, segment %u is not queued",
                        (void *)ex->queue, (unsigned)job->payload_bytes,
                        segment);
         return E_OUTOFMEMORY;
      }
      memcpy(entry->payload, job->payload, job->payload_bytes);
   }
   entry->job.payload = entry->payload;

   w = video_worker_get(ex);
   if (w == NULL) {
      free(entry->payload);
      free(entry);
      return E_FAIL;
   }

   AcquireSRWLockExclusive(&w->lock);
   if (w->stop) {
      ReleaseSRWLockExclusive(&w->lock);
      free(entry->payload);
      free(entry);
      D3D12_LOG_ONCE("worker stopped",
                     "video deferred worker: queue %p is no longer accepting "
                     "deferred segments (stop is set), segment %u is not queued",
                     (void *)ex->queue, segment);
      return E_FAIL;
   }
   if (w->tail != NULL)
      w->tail->next = entry;
   else
      w->head = entry;
   w->tail = entry;
   WakeAllConditionVariable(&w->work_cv);
   ReleaseSRWLockExclusive(&w->lock);
   return S_OK;
}

/* 只供单测：取一条队列的工作线程。表由 worker_registry_lock 保护，取到之后线程
 * 对象仍然有效（拆队列经同一张表摘掉它）。 */
struct d3d12_video_worker *
d3d12_video_worker_lookup_for_test(struct d3d12_queue *queue)
{
   struct d3d12_worker_entry *item;
   struct d3d12_video_worker *w = NULL;

   AcquireSRWLockExclusive(&worker_registry_lock);
   for (item = worker_registry; item != NULL; item = item->next) {
      if (item->queue == queue) {
         w = item->worker;
         break;
      }
   }
   ReleaseSRWLockExclusive(&worker_registry_lock);
   return w;
}

void
d3d12_video_worker_shutdown(struct d3d12_video_worker *w, bool device_removed)
{
   struct d3d12_deferred_entry *drain = NULL;
   uint32_t task_failures, scratch_wait_failures;

   if (w == NULL)
      return;

   AcquireSRWLockExclusive(&w->lock);
   w->stop = true;
   if (device_removed) {
      /* 设备已移除：不再执行排队的段，整条队列摘下来在锁外逐个信号 X。 */
      w->device_removed = true;
      drain = w->head;
      w->head = NULL;
      w->tail = NULL;
   }
   WakeAllConditionVariable(&w->work_cv);
   ReleaseSRWLockExclusive(&w->lock);

   while (drain != NULL) {
      struct d3d12_deferred_entry *entry = drain;

      drain = entry->next;
      video_worker_signal_done(w, entry->segment, "device removed");
      if (entry->payload != NULL)
         free(entry->payload);
      free(entry);
   }

   if (w->thread != NULL) {
      WaitForSingleObject(w->thread, INFINITE);
      CloseHandle(w->thread);
      w->thread = NULL;
   }

   /* 失败行的汇总：完整行只写了第一次，这里给出这个线程的总数。没有失败时不写，
    * 避免每次拆队列都多一行。 */
   AcquireSRWLockExclusive(&w->lock);
   task_failures = w->task_failures;
   scratch_wait_failures = w->scratch_wait_failures;
   ReleaseSRWLockExclusive(&w->lock);
   if (task_failures != 0 || scratch_wait_failures != 0)
      d3d12_log("video deferred worker: queue %p: deferred task failures: %u "
                "(scratch slot waits: %u)",
                (void *)w->queue, task_failures, scratch_wait_failures);

   if (w->scratch_handle != NULL && w->backend != NULL &&
       w->backend->scratch_destroy != NULL)
      w->backend->scratch_destroy(w->group, w->scratch_handle);
   w->scratch_handle = NULL;
   w->scratch_cpu = NULL;
   w->scratch_gpu_va = 0;

   /* 命令池在等工作线程结束之后才拆。有"在途"的命令缓冲时不拆：GPU 可能还在用
    * 它，泄漏这一次换取不在 GPU 仍访问时释放（与解码模块"keep_va 为 1 时留着块"
    * 同一后果）。 */
   if (w->cmdbuf_pool != NULL) {
      if (w->cmdbuf_in_flight) {
         d3d12_log("video deferred worker: queue %p: the command pool %p is left: "
                   "a command buffer may still run at point %llu",
                   (void *)w->queue, w->cmdbuf_pool,
                   (unsigned long long)w->in_flight_point);
      } else if (w->backend != NULL && w->dev != NULL && w->dev->backend != NULL &&
                 w->dev->backend->cmd->cmd_pool_destroy != NULL) {
         w->dev->backend->cmd->cmd_pool_destroy(w->dev, w->cmdbuf_pool);
      }
      w->cmdbuf_pool = NULL;
      w->cmdbuf = NULL;
      w->cmdbuf_open = false;
   }
}

/* 拆队列时调：把队列的工作线程从表里摘掉、排空并释放。必须在拆上下文组之前
 * 调用（工作线程的信号与提交都要用组）。 */
void
d3d12_video_exec_shutdown(struct d3d12_queue *queue, bool device_removed)
{
   struct d3d12_worker_entry **link;
   struct d3d12_worker_entry *found = NULL;

   if (queue == NULL)
      return;

   AcquireSRWLockExclusive(&worker_registry_lock);
   for (link = &worker_registry; *link != NULL; link = &(*link)->next) {
      if ((*link)->queue == queue) {
         found = *link;
         *link = found->next;
         break;
      }
   }
   ReleaseSRWLockExclusive(&worker_registry_lock);

   if (found == NULL)
      return;

   d3d12_log("video deferred worker: queue %p stopped (device_removed=%u)",
             (void *)queue, device_removed ? 1u : 0u);
   d3d12_video_worker_shutdown(found->worker, device_removed);
   free(found->worker);
   free(found);
}

/* ---- 工作线程一侧的入口 ---------------------------------------------------- */

HRESULT
d3d12_video_worker_submit(struct d3d12_video_worker *w,
                          enum d3d12_video_role role,
                          const RKG_VID_SUB_PRIV *table, uint32_t table_bytes,
                          uint32_t frame, const char *tag,
                          uint64_t *out_fence)
{
   const struct d3d12_video_backend *backend;
   HRESULT hr;

   if (out_fence != NULL)
      *out_fence = 0;
   if (w == NULL || w->group == NULL || w->backend == NULL) {
      D3D12_LOG_ONCE("worker submit without group",
                     "video deferred worker: cannot submit on the %s context: "
                     "worker is %s, group is %s, backend is %s",
                     d3d12_video_role_name(role),
                     w == NULL ? "NULL" : "valid",
                     w != NULL && w->group != NULL ? "valid" : "NULL",
                     w != NULL && w->backend != NULL ? "valid" : "NULL");
      return E_FAIL;
   }
   backend = w->backend;
   if (table == NULL || table_bytes == 0) {
      D3D12_LOG_ONCE("worker submit without table",
                     "video deferred worker: cannot submit on the %s context: "
                     "table is %s, table bytes %u",
                      d3d12_video_role_name(role),
                      table != NULL ? "valid" : "NULL",
                      (unsigned)table_bytes);
      return E_INVALIDARG;
   }
   /* 工作线程只往影子上下文提交：往执行器直接提交的上下文提交会使后一段的作业
    * 排在本段的等 X 之后，两者互等。四种格式各有自己的影子上下文。 */
   if (role != D3D12_VIDEO_ROLE_SHADOW_MAIN &&
       role != D3D12_VIDEO_ROLE_SHADOW_AUX &&
       role != D3D12_VIDEO_ROLE_SHADOW_LEG &&
       role != D3D12_VIDEO_ROLE_SHADOW_JPG) {
      D3D12_LOG_ONCE("worker submit role",
                     "video deferred worker: cannot submit on the %s context: a "
                     "deferred segment submits on SHADOW_MAIN, SHADOW_AUX, "
                     "SHADOW_LEG or SHADOW_JPG only",
                     d3d12_video_role_name(role));
      return E_INVALIDARG;
   }
   if (backend->group_gpu_wait == NULL || backend->group_submit == NULL) {
      D3D12_LOG_ONCE("worker submit without backend",
                     "video deferred worker: cannot submit on the %s context: "
                     "the video group backend has no GPU wait or submit",
                     d3d12_video_role_name(role));
      return E_FAIL;
   }

   /* 先把影子上下文接到本段的段起点上，再提交：执行器在主上下文排的等 X 之前，
    * 本段的 P 已经发出。 */
   hr = backend->group_gpu_wait(w->group, role, D3D12_VIDEO_FENCE_SEG_START,
                                w->current_segment);
   if (FAILED(hr))
      return hr;
   return backend->group_submit(w->group, role, table, table_bytes, frame, tag,
                                out_fence);
}

HRESULT
d3d12_video_worker_next_seq(struct d3d12_video_worker *w, uint64_t *out_seq)
{
   if (w == NULL || out_seq == NULL) {
      D3D12_LOG_ONCE("worker sequence without worker",
                     "video deferred worker: cannot take a user sequence: worker "
                     "is %p, output is %p", (void *)w, (void *)out_seq);
      return E_INVALIDARG;
   }
   AcquireSRWLockExclusive(&w->lock);
   *out_seq = ++w->seq_next;
   ReleaseSRWLockExclusive(&w->lock);
   return S_OK;
}

HRESULT
d3d12_video_worker_cpu_wait(struct d3d12_video_worker *w,
                            enum d3d12_video_fence_select which_fence,
                            uint64_t value, uint32_t timeout_ms)
{
   if (w == NULL || w->group == NULL || w->backend == NULL ||
       w->backend->group_cpu_wait == NULL) {
      D3D12_LOG_ONCE("worker cpu wait without backend",
                     "video deferred worker: cannot CPU wait fence %d to %llu: "
                     "worker is %s, group is %s, backend item is %s",
                     (int)which_fence, (unsigned long long)value,
                     w == NULL ? "NULL" : "valid",
                     w != NULL && w->group != NULL ? "valid" : "NULL",
                     w != NULL && w->backend != NULL &&
                            w->backend->group_cpu_wait != NULL
                        ? "present"
                        : "NULL");
      return E_FAIL;
   }
   /* 不持任务表锁：等栅栏期间另一线程仍可入队。 */
   return w->backend->group_cpu_wait(w->group, which_fence, value, timeout_ms);
}

HRESULT
d3d12_video_worker_scratch(struct d3d12_video_worker *w, void **out_cpu,
                           uint64_t *out_gpu_va)
{
   const struct d3d12_video_backend *backend;
   uint32_t segment, slot;
   HRESULT hr;

   if (out_cpu != NULL)
      *out_cpu = NULL;
   if (out_gpu_va != NULL)
      *out_gpu_va = 0;
   if (w == NULL || w->group == NULL || w->backend == NULL || out_cpu == NULL ||
       out_gpu_va == NULL) {
      D3D12_LOG_ONCE("worker scratch without group",
                     "video deferred worker: cannot take a scratch slot: worker "
                     "is %s, group is %s, out_cpu is %s, out_gpu_va is %s",
                     w == NULL ? "NULL" : "valid",
                     w != NULL && w->group != NULL ? "valid" : "NULL",
                     out_cpu != NULL ? "valid" : "NULL",
                     out_gpu_va != NULL ? "valid" : "NULL");
      return E_FAIL;
   }
   backend = w->backend;
   segment = w->current_segment;
   if (segment == 0) {
      D3D12_LOG_ONCE("worker scratch without segment",
                     "video deferred worker: cannot take a scratch slot: the "
                     "worker has no current segment (queue %p)",
                     (void *)w->queue);
      return E_FAIL;
   }

   /* 格 k % 16 上一次由第 k − 16 段写过，那一段的拷贝由伴随段的 Q 交出。等 Q 时
    * 不持任务表锁。 */
   slot = segment % D3D12_VIDEO_SCRATCH_SLOTS;
   if (segment > D3D12_VIDEO_SCRATCH_SLOTS) {
      uint64_t wait_value = segment - D3D12_VIDEO_SCRATCH_SLOTS;

      hr = d3d12_video_worker_cpu_wait(w, D3D12_VIDEO_FENCE_COMPANION_DONE,
                                       wait_value, D3D12_VIDEO_SCRATCH_WAIT_MS);
      if (FAILED(hr)) {
         bool first;

         /* 与任务失败同一做法：第一次写完整行，其后只计数，线程结束时汇总。 */
         AcquireSRWLockExclusive(&w->lock);
         first = w->scratch_wait_failures == 0;
         w->scratch_wait_failures++;
         ReleaseSRWLockExclusive(&w->lock);
         if (first) {
            d3d12_log_error("video deferred worker: queue %p: segment %u: CPU "
                            "waiting the companion_done fence to %llu for scratch "
                            "slot %u failed: HRESULT 0x%08lx, the slot is not "
                            "used (later failures of this worker are counted, "
                            "not written)",
                            (void *)w->queue, segment,
                            (unsigned long long)wait_value, slot,
                            (unsigned long)hr);
         }
         return hr;
      }
   }

   if (w->scratch_handle == NULL) {
      void *cpu = NULL, *handle = NULL;
      uint64_t gpu_va = 0;
      uint64_t bytes = (uint64_t)D3D12_VIDEO_SCRATCH_SLOTS *
                       D3D12_VIDEO_SCRATCH_SLOT_BYTES;

      if (backend->scratch_create == NULL ||
          backend->scratch_destroy == NULL) {
         D3D12_LOG_ONCE("worker scratch without backend",
                        "video deferred worker: queue %p: the video group "
                        "backend has no scratch allocation, segment %u cannot "
                        "take a slot", (void *)w->queue, segment);
         return E_FAIL;
      }
      hr = backend->scratch_create(w->group, bytes, &cpu, &gpu_va, &handle);
      if (FAILED(hr)) {
         d3d12_log_error("video deferred worker: queue %p: segment %u: the "
                         "scratch allocation of %llu bytes failed: HRESULT "
                         "0x%08lx, the segment has no slot",
                         (void *)w->queue, segment, (unsigned long long)bytes,
                         (unsigned long)hr);
         return hr;
      }
      w->scratch_handle = handle;
      w->scratch_cpu = cpu;
      w->scratch_gpu_va = gpu_va;
      d3d12_log("video deferred worker: queue %p: scratch block created: %u "
                "slots of %u bytes, GPU address 0x%llx", (void *)w->queue,
                D3D12_VIDEO_SCRATCH_SLOTS, D3D12_VIDEO_SCRATCH_SLOT_BYTES,
                (unsigned long long)gpu_va);
   }

   *out_cpu = (uint8_t *)w->scratch_cpu +
              (size_t)slot * D3D12_VIDEO_SCRATCH_SLOT_BYTES;
   *out_gpu_va = w->scratch_gpu_va +
                 (uint64_t)slot * D3D12_VIDEO_SCRATCH_SLOT_BYTES;
   return S_OK;
}

/* ---- W 专用队列的命令缓冲 -------------------------------------------------- */

/* 命令缓冲要的后端项：命令池的建与取用、命令缓冲的结束与关闭前的屏障（命令项四
 * 项），W 专用队列的提交与等待（子表两项），以及提交之前等段起点用的读栅栏与
 * CPU 等两项。缺项时把每一项的 present/NULL 写进 out，供失败行点名。 */
static size_t
worker_cmdbuf_missing(const struct d3d12_device *dev, char *out, size_t bytes)
{
   const struct d3d12_cmd_backend *cmd =
      dev != NULL && dev->backend != NULL ? dev->backend->cmd : NULL;
   const struct d3d12_video_backend *video =
      dev != NULL && dev->backend != NULL ? dev->backend->video : NULL;

   return (size_t)snprintf(
      out, bytes,
      "cmd_pool_create=%s, cmdbuf_acquire=%s, cmdbuf_end=%s, cmd_barrier=%s, "
      "worker_queue_submit=%s, worker_queue_wait=%s, group_fence_read=%s, "
      "group_cpu_wait=%s",
      cmd != NULL && cmd->cmd_pool_create != NULL ? "present" : "NULL",
      cmd != NULL && cmd->cmdbuf_acquire != NULL ? "present" : "NULL",
      cmd != NULL && cmd->cmdbuf_end != NULL ? "present" : "NULL",
      cmd != NULL && cmd->cmd_barrier != NULL ? "present" : "NULL",
      video != NULL && video->worker_queue_submit != NULL ? "present" : "NULL",
      video != NULL && video->worker_queue_wait != NULL ? "present" : "NULL",
      video != NULL && video->group_fence_read != NULL ? "present" : "NULL",
      video != NULL && video->group_cpu_wait != NULL ? "present" : "NULL");
}

static bool
worker_cmdbuf_items_ready(const struct d3d12_device *dev)
{
   const struct d3d12_cmd_backend *cmd =
      dev != NULL && dev->backend != NULL ? dev->backend->cmd : NULL;
   const struct d3d12_video_backend *video =
      dev != NULL && dev->backend != NULL ? dev->backend->video : NULL;

   return cmd != NULL && video != NULL && cmd->cmd_pool_create != NULL &&
          cmd->cmdbuf_acquire != NULL && cmd->cmdbuf_end != NULL &&
          cmd->cmd_barrier != NULL && video->worker_queue_submit != NULL &&
          video->worker_queue_wait != NULL &&
          video->group_fence_read != NULL && video->group_cpu_wait != NULL;
}

/* 调用者核对：这三个入口只在 job->run 之内、由这条队列的工作线程调用。 */
static bool
worker_cmdbuf_caller_ok(const struct d3d12_video_worker *w, const char *what)
{
   DWORD self = GetCurrentThreadId();

   if (w->thread_id != 0 && self == w->thread_id)
      return true;
   D3D12_LOG_ONCE("worker queue wrong thread",
                  "video worker queue: queue %p: cannot %s: the call runs on "
                  "thread %lu, the worker thread is %lu; these entries run "
                  "inside job->run on the worker thread only",
                  (void *)w->queue, what, (unsigned long)self,
                  (unsigned long)w->thread_id);
   return false;
}

/* CPU 等本段段起点 P ≥ w->current_segment。先读栅栏，已到点时不进等待：后端
 * group_cpu_wait 的分片超时会写一次 "video group CPU wait failed"（不表示失败，
 * 见模块文档的读法），能在不改后端现有项的前提下避免就避免。未到点时按
 * D3D12_VIDEO_WORKER_SEG_WAIT_SLICE_MS 分片等，每片之后核一次设备与工作线程的
 * 移除位：已移除时不再等，返回 DXGI_ERROR_DEVICE_REMOVED（拆队列在设备已移除时要等
 * 工作线程结束，无限等会让它挂住）。 */
static HRESULT
worker_wait_segment_start(struct d3d12_video_worker *w)
{
   const struct d3d12_video_backend *backend = w->backend;

   for (;;) {
      HRESULT hr;

      if (backend->group_fence_read(w->group, D3D12_VIDEO_FENCE_SEG_START) >=
          w->current_segment)
         return S_OK;
      if (d3d12_device_is_removed(w->dev) || w->device_removed)
         return DXGI_ERROR_DEVICE_REMOVED;

      hr = backend->group_cpu_wait(w->group, D3D12_VIDEO_FENCE_SEG_START,
                                   w->current_segment,
                                   D3D12_VIDEO_WORKER_SEG_WAIT_SLICE_MS);
      if (SUCCEEDED(hr))
         return S_OK;
      /* 分片超时不算失败，回到循环顶再核一次移除位与栅栏；其余码是等待本身的
       * 失败（设备丢失或后端失败），不再等。 */
      if (hr != DXGI_ERROR_WAIT_TIMEOUT)
         return DXGI_ERROR_DEVICE_REMOVED;
   }
}

HRESULT
d3d12_video_worker_cmdbuf_begin(struct d3d12_video_worker *w, void **out_cmdbuf)
{
   const struct d3d12_cmd_backend *cmd;
   char missing[256];
   HRESULT hr;

   if (out_cmdbuf != NULL)
      *out_cmdbuf = NULL;
   if (w == NULL || out_cmdbuf == NULL) {
      D3D12_LOG_ONCE("worker cmdbuf no worker",
                     "video worker queue: cannot take a command buffer: worker "
                     "is %s, out_cmdbuf is %s",
                     w == NULL ? "NULL" : "valid",
                     out_cmdbuf != NULL ? "valid" : "NULL");
      return E_INVALIDARG;
   }
   if (!worker_cmdbuf_caller_ok(w, "take a command buffer"))
      return E_INVALIDARG;
   if (w->current_segment == 0) {
      D3D12_LOG_ONCE("worker cmdbuf no segment",
                     "video worker queue: queue %p: cannot take a command "
                     "buffer: the worker has no current segment (the entry runs "
                     "outside job->run)",
                     (void *)w->queue);
      return E_INVALIDARG;
   }
   /* 上一次提交可能仍在这条队列上运行：此后一律不再取命令缓冲，避免复用一张仍在
    * 用的。设备已经移除时同样取不到。 */
   if (w->cmdbuf_in_flight) {
      D3D12_LOG_ONCE("worker cmdbuf in flight",
                     "video worker queue: queue %p: cannot take a command "
                     "buffer: one may still run at point %llu and the device is "
                     "treated as removed",
                     (void *)w->queue, (unsigned long long)w->in_flight_point);
      return DXGI_ERROR_DEVICE_REMOVED;
   }
   if (d3d12_device_is_removed(w->dev) || w->device_removed) {
      D3D12_LOG_ONCE("worker cmdbuf device removed",
                     "video worker queue: queue %p: cannot take a command "
                     "buffer: the device is removed",
                     (void *)w->queue);
      return DXGI_ERROR_DEVICE_REMOVED;
   }
   if (!worker_cmdbuf_items_ready(w->dev)) {
      worker_cmdbuf_missing(w->dev, missing, sizeof(missing));
      D3D12_LOG_ONCE("worker cmdbuf without backend",
                     "video worker queue: queue %p: cannot take a command "
                     "buffer: the backend is missing %s",
                     (void *)w->queue, missing);
      return E_FAIL;
   }
   if (w->cmdbuf_open) {
      D3D12_LOG_ONCE("worker cmdbuf already open",
                     "video worker queue: queue %p: cannot take a command "
                     "buffer: %p is open and not submitted yet, hand it out "
                     "before taking the next one",
                     (void *)w->queue, w->cmdbuf);
      return E_INVALIDARG;
   }

   cmd = w->dev->backend->cmd;
   if (w->cmdbuf_pool == NULL) {
      hr = cmd->cmd_pool_create(w->dev, &w->cmdbuf_pool);
      if (FAILED(hr)) {
         w->cmdbuf_pool = NULL;
         D3D12_LOG_ONCE("worker cmdbuf pool failed",
                        "video worker queue: queue %p: creating the command pool "
                        "failed: HRESULT 0x%08lx (memory exhausted or the pool "
                        "cannot be built), no command buffer is handed out",
                        (void *)w->queue, (unsigned long)hr);
         return hr;
      }
   }

   {
      void *cmdbuf = NULL;

      /* reuse 取上一次已经 CPU 等到完成的那一张：稳态只有一张命令缓冲。第一次
       * 没有可复用的，交空。 */
      hr = cmd->cmdbuf_acquire(w->dev, w->cmdbuf_pool, w->cmdbuf, &cmdbuf);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("worker cmdbuf acquire failed",
                        "video worker queue: queue %p: taking a command buffer "
                        "from pool %p (reuse %p) failed: HRESULT 0x%08lx, no "
                        "command buffer is handed out",
                        (void *)w->queue, w->cmdbuf_pool, w->cmdbuf,
                        (unsigned long)hr);
         return hr;
      }
      w->cmdbuf = cmdbuf;
      w->cmdbuf_open = true;
      *out_cmdbuf = cmdbuf;
   }
   return S_OK;
}

HRESULT
d3d12_video_worker_cmdbuf_submit_wait(struct d3d12_video_worker *w,
                                      void *cmdbuf)
{
   const struct d3d12_cmd_backend *cmd;
   char missing[256];
   uint64_t start, point = 0;
   HRESULT hr, end_hr;

   if (w == NULL) {
      D3D12_LOG_ONCE("worker cmdbuf submit no worker",
                     "video worker queue: cannot submit a command buffer: the "
                     "worker is NULL");
      return E_INVALIDARG;
   }
   if (!worker_cmdbuf_caller_ok(w, "submit a command buffer"))
      return E_INVALIDARG;
   if (w->current_segment == 0) {
      D3D12_LOG_ONCE("worker cmdbuf submit no segment",
                     "video worker queue: queue %p: cannot submit a command "
                     "buffer %p: the worker has no current segment (the entry "
                     "runs outside job->run)",
                     (void *)w->queue, cmdbuf);
      return E_INVALIDARG;
   }
   if (cmdbuf == NULL || !w->cmdbuf_open || cmdbuf != w->cmdbuf) {
      D3D12_LOG_ONCE("worker cmdbuf not open",
                     "video worker queue: queue %p: cannot submit a command "
                     "buffer %p: the open one is %p (open %u); only the one that "
                     "begin handed out can be submitted",
                     (void *)w->queue, cmdbuf, w->cmdbuf,
                     w->cmdbuf_open ? 1u : 0u);
      return E_INVALIDARG;
   }
   if (w->cmdbuf_in_flight) {
      D3D12_LOG_ONCE("worker cmdbuf submit in flight",
                     "video worker queue: queue %p: cannot submit a command "
                     "buffer %p: one may still run at point %llu and the device "
                     "is treated as removed",
                     (void *)w->queue, cmdbuf,
                     (unsigned long long)w->in_flight_point);
      return DXGI_ERROR_DEVICE_REMOVED;
   }
   if (d3d12_device_is_removed(w->dev) || w->device_removed) {
      D3D12_LOG_ONCE("worker cmdbuf submit device removed",
                     "video worker queue: queue %p: cannot submit a command "
                     "buffer %p: the device is removed, the command buffer is "
                     "not submitted and stays reusable",
                     (void *)w->queue, cmdbuf);
      return DXGI_ERROR_DEVICE_REMOVED;
   }
   if (!worker_cmdbuf_items_ready(w->dev)) {
      worker_cmdbuf_missing(w->dev, missing, sizeof(missing));
      D3D12_LOG_ONCE("worker cmdbuf submit without backend",
                     "video worker queue: queue %p: cannot submit a command "
                     "buffer %p: the backend is missing %s",
                     (void *)w->queue, cmdbuf, missing);
      return E_FAIL;
   }

   cmd = w->dev->backend->cmd;
   start = (uint64_t)os_time_get_nano();

   /* 关闭前先录全局屏障（与命令列表关闭时同一组掩码）：源的写对后续所有阶段与
    * 主机可见，目的地含主机读使 PanVK 在提交末尾清 Mali 的 L2，写入因此对 CPU 与
    * 视频单元可见。屏障失败仍结束录制，命令缓冲不交、可复用。 */
   hr = cmd->cmd_barrier(w->dev, cmdbuf, D3D12_CMD_STAGE_ALL_COMMANDS,
                         D3D12_CMD_ACCESS_MEMORY_WRITE,
                         D3D12_CMD_STAGE_ALL_COMMANDS | D3D12_CMD_STAGE_HOST,
                         D3D12_CMD_ACCESS_MEMORY_READ |
                            D3D12_CMD_ACCESS_MEMORY_WRITE |
                            D3D12_CMD_ACCESS_HOST_READ);
   end_hr = cmd->cmdbuf_end(w->dev, cmdbuf);
   w->cmdbuf_open = false;
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("worker cmdbuf barrier failed",
                     "video worker queue: queue %p: recording the closing "
                     "barrier of command buffer %p failed: HRESULT 0x%08lx, the "
                     "recording is ended and the command buffer is not "
                     "submitted (the next segment reuses it)",
                     (void *)w->queue, cmdbuf, (unsigned long)hr);
      return hr;
   }
   if (FAILED(end_hr)) {
      D3D12_LOG_ONCE("worker cmdbuf end failed",
                     "video worker queue: queue %p: ending command buffer %p "
                     "failed: HRESULT 0x%08lx, the command buffer is not "
                     "submitted (the next segment reuses it)",
                     (void *)w->queue, cmdbuf, (unsigned long)end_hr);
      return end_hr;
   }

   /* 应用的资源只在主上下文走到本段起点之后才有效（运行时插进主上下文的等待排
    * 在 P = k 之前）；不变式不许 GPU 等 P，因此在提交之前由 CPU 等。 */
   hr = worker_wait_segment_start(w);
   if (FAILED(hr)) {
      if (!d3d12_device_is_removed(w->dev))
         d3d12_device_mark_removed(w->dev, "video worker queue segment wait",
                                   hr);
      D3D12_LOG_ONCE("worker cmdbuf seg start wait",
                     "video worker queue: queue %p: command buffer %p is not "
                     "submitted: CPU waiting the seg_start fence to segment %u "
                     "failed: HRESULT 0x%08lx (the device is removed or the wait "
                     "itself failed; the command buffer stays reusable)",
                     (void *)w->queue, cmdbuf, w->current_segment,
                     (unsigned long)hr);
      return DXGI_ERROR_DEVICE_REMOVED;
   }

   hr = w->backend->worker_queue_submit(w->group, &cmdbuf, 1, &point);
   if (hr == E_OUTOFMEMORY) {
      D3D12_LOG_ONCE("worker cmdbuf submit out of memory",
                     "video worker queue: queue %p: submitting command buffer %p "
                     "failed: the backend is out of memory in the batch (HRESULT "
                     "0x%08lx), nothing is submitted and the point does not "
                     "advance",
                     (void *)w->queue, cmdbuf, (unsigned long)hr);
      return E_OUTOFMEMORY;
   }
   if (FAILED(hr)) {
      if (!d3d12_device_is_removed(w->dev))
         d3d12_device_mark_removed(w->dev, "video worker queue submit", hr);
      D3D12_LOG_ONCE("worker cmdbuf submit failed",
                     "video worker queue: queue %p: submitting command buffer %p "
                     "failed: HRESULT 0x%08lx, the point does not advance and the "
                     "device is marked removed",
                     (void *)w->queue, cmdbuf, (unsigned long)hr);
      return DXGI_ERROR_DEVICE_REMOVED;
   }

   hr = w->backend->worker_queue_wait(w->group, point,
                                      D3D12_VIDEO_WORKER_QUEUE_WAIT_MS);
   if (FAILED(hr)) {
      /* 可能仍在 GPU 上：记下提交点，此后一律按设备移除拒绝取用，命令池也不拆。 */
      w->cmdbuf_in_flight = true;
      w->in_flight_point = point;
      d3d12_device_mark_removed(w->dev, "video worker queue wait", hr);
      D3D12_LOG_ONCE("worker cmdbuf wait failed",
                     "video worker queue: queue %p: CPU waiting the completion "
                     "timeline of point %llu (timeout %u ms) failed: HRESULT "
                     "0x%08lx, the command buffer may still run and the device "
                     "is marked removed",
                     (void *)w->queue, (unsigned long long)point,
                     D3D12_VIDEO_WORKER_QUEUE_WAIT_MS, (unsigned long)hr);
      return DXGI_ERROR_DEVICE_REMOVED;
   }

   if (!w->worker_queue_first_logged) {
      w->worker_queue_first_logged = true;
      d3d12_log("video worker queue: queue %p: first command buffer completed at "
                "point %llu in %llu us",
                (void *)w->queue, (unsigned long long)point,
                (unsigned long long)(((uint64_t)os_time_get_nano() - start) /
                                     1000u));
   }
   return S_OK;
}

void
d3d12_video_worker_cmdbuf_cancel(struct d3d12_video_worker *w, void *cmdbuf)
{
   const struct d3d12_cmd_backend *cmd;
   HRESULT hr;

   if (w == NULL || cmdbuf == NULL || !w->cmdbuf_open || cmdbuf != w->cmdbuf) {
      D3D12_LOG_ONCE("worker cmdbuf cancel nothing",
                     "video worker queue: cannot cancel command buffer %p: the "
                     "worker is %s, the open command buffer is %s; nothing is "
                     "ended",
                     cmdbuf, w == NULL ? "NULL" : "valid",
                     w != NULL && w->cmdbuf_open ? "open" : "not open");
      return;
   }

   cmd = w->dev != NULL && w->dev->backend != NULL ? w->dev->backend->cmd
                                                 : NULL;
   w->cmdbuf_open = false;
   if (cmd == NULL || cmd->cmdbuf_end == NULL) {
      D3D12_LOG_ONCE("worker cmdbuf cancel without backend",
                     "video worker queue: queue %p: command buffer %p is "
                     "recorded but the backend has no cmdbuf_end: the recording "
                     "is not ended",
                     (void *)w->queue, cmdbuf);
      return;
   }

   hr = cmd->cmdbuf_end(w->dev, cmdbuf);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("worker cmdbuf cancel failed",
                     "video worker queue: queue %p: ending command buffer %p "
                     "during the cancel failed: HRESULT 0x%08lx",
                     (void *)w->queue, cmdbuf, (unsigned long)hr);
   }
}
