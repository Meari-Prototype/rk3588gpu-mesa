/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：VID-D12V
 */

/*
 * 视频命令队列执行器的实现（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 本文件实现解码与编码两张视频队列表的 pfnExecuteCommandLists，以及执行器对后续
 * 包提供的四个入口：写表提交、接力、伴随段与延后段。执行器只经后端表的视频子表
 * （d3d12_video_backend.h）与执行器表（d3d12_video_exec_table.c）工作：
 *
 * - 一批之内先逐张校验列表（视频列表的魔数、已关闭、队列类型与队列相同），任一
 *   张不合格时整批不交、写一行第几张与字段取值，并把设备置为已移除；
 * - 校验过后在队列的提交锁内按列表次序、记录次序调执行器表那一行。锁内只做提交
 *   与 GPU 等、信号，不调运行时的回调，也不做 CPU 等待；
 * - 一条记录失败即停（已交给内核的作业不撤回），整批结束后在锁外把设备置为已
 *   移除，按"每台设备只报一次"报 D3DDDIERR_DEVICEREMOVED；
 * - 设备已移除时整批丢弃，与 3D 队列同一规则与日志，前缀写视频队列类型。
 *
 * 段号：一条队列的上下文组每开一段取下一个段号，跨批递增（计数器在队列对象上）。
 * 主上下文信号段起点 P = k；从属上下文先等 P ≥ k 再提交；伴随段由伴随队列等 P ≥ k
 * （或等延后段的 X），提交之后信号完成 Q = k，主上下文再等 Q ≥ k。延后段由主上下文
 * 信号 P = k、等 X ≥ k，任务交给工作线程（d3d12_video_deferred.c）。
 *
 * 诊断开关打开时，一批执行完之后追加一段空伴随段与一段空延后段（不交任何作业），
 * 用来在开发板上读回段之间的延迟；空延后段的任务另在前 8 对读回"伴随段的 Q 是否在
 * 本段的 P 之前"。
 *
 * 保留资源的初始化点：零页的整份绑定由 3D、计算或复制队列执行，视频队列开段之前
 * 在 GPU 上等那些队列的初始化点（d3d12_video_exec_init_wait，判定次序见
 * d3d12_video_exec.h 的同名声明）。等待只排在上下文上，锁内不做 CPU 等待。
 *
 * 队列对象对外不透明，本文件要读它的设备、在它的提交锁内执行、取下一个段号、记
 * 一次视频提交，以及取各上下文已等到的初始化点记录序号；这六项由 d3d12_queue.c
 * 实现，只由本文件调用，声明因此放在本文件（与 d3d12_video_area.c 把三张列表表的
 * 成员声明放在自己的文件里同一做法）。
 */

#include "d3d12_video_exec.h"

#include <stdio.h>
#include <string.h>

#include "util/os_time.h"

#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_queue.h"
#include "d3d12_queue_rules.h"
#include "d3d12_removed_rules.h"
#include "d3d12_reserved.h"
#include "d3d12_video_deferred.h"
#include "d3d12_video_list.h"

/* 队列模块交出的六项（d3d12_queue.c 实现，理由见文件头）。 */
struct d3d12_device *
d3d12_queue_device(const struct d3d12_queue *queue);

uint64_t *
d3d12_queue_video_init_seen(struct d3d12_queue *queue,
                            enum d3d12_video_role role);

void
d3d12_queue_lock_submit(struct d3d12_queue *queue);

void
d3d12_queue_unlock_submit(struct d3d12_queue *queue);

uint32_t
d3d12_queue_next_video_segment(struct d3d12_queue *queue);

void
d3d12_queue_note_video_submission(struct d3d12_queue *queue, uint64_t point);

/* 延后段的一份入口（d3d12_video_deferred.c 实现）：入队失败时先读 X 的当前值，再
 * 决定是否信号到段号，与工作线程同一套做法，X 不会倒退。 */
HRESULT
d3d12_video_exec_signal_deferred_done(struct d3d12_video_exec *ex,
                                      uint64_t segment);

/* 一批之内可用的后端视频子表；设备、后端表或视频子表不在时返回 NULL。 */
static const struct d3d12_video_backend *
video_exec_backend(const struct d3d12_device *dev)
{
   if (dev == NULL || dev->backend == NULL)
      return NULL;
   return dev->backend->video;
}

/* 诊断开关追加的探针段（实现在文件末尾）。 */
static void
video_exec_segment_probe(struct d3d12_video_exec *ex,
                         const struct d3d12_video_backend *backend);

/* 执行器要用的五项都在。缺一项时这一批交不出去（正常的构建里都由 PanVK 一侧
 * 填齐；单测的假子表也填齐）。 */
static bool
video_exec_backend_ready(const struct d3d12_video_backend *backend)
{
   return backend != NULL && backend->group_submit != NULL &&
          backend->group_gpu_wait != NULL &&
          backend->group_gpu_signal != NULL &&
          backend->companion_submit != NULL;
}

/* 延后段要用到的项里缺了哪几项：把 "名字=missing" 依次拼进 out（以空格分隔），
 * 回写了几个。缺项行据此逐项点名，少装一项时日志里一眼看出是哪一项。 */
static unsigned
video_exec_missing_items(const struct d3d12_video_backend *backend, char *out,
                         size_t bytes)
{
   static const char *const names[] = {
      "group_submit",     "group_gpu_wait",   "group_gpu_signal",
      "companion_submit", "group_cpu_signal", "group_cpu_wait",
      "scratch_create",   "scratch_destroy",
   };
   const bool present[] = {
      backend->group_submit != NULL,     backend->group_gpu_wait != NULL,
      backend->group_gpu_signal != NULL, backend->companion_submit != NULL,
      backend->group_cpu_signal != NULL, backend->group_cpu_wait != NULL,
      backend->scratch_create != NULL,   backend->scratch_destroy != NULL,
   };
   unsigned i, missing = 0;
   size_t used = 0;

   if (bytes == 0)
      return 0;
   out[0] = '\0';
   for (i = 0; i < (unsigned)(sizeof(names) / sizeof(names[0])); i++) {
      int written;

      if (present[i])
         continue;
      written = snprintf(out + used, bytes - used, "%s%s=missing",
                         missing != 0 ? " " : "", names[i]);
      if (written < 0 || (size_t)written >= bytes - used)
         break;
      used += (size_t)written;
      missing++;
   }
   return missing;
}

/* 经核心层回调把错误交给运行时。回调缺失时只写一行原因（本档没有核心层回调表，
 * 运行时也收不到错误）。只报 E_OUTOFMEMORY 与 D3DDDIERR_DEVICEREMOVED 两种，与
 * d3d12_queue.c 的 report_error 同一口径。 */
static void
report_error(struct d3d12_device *dev, HRESULT hr)
{
   if (dev->um_callbacks.pfnSetErrorCb != NULL)
      dev->um_callbacks.pfnSetErrorCb(dev->hRTDevice, hr);
   else
      D3D12_LOG_ONCE("no pfnSetErrorCb",
                     "pfnExecuteCommandLists: cannot report HRESULT 0x%08lx: "
                     "the core layer callback table has no pfnSetErrorCb",
                     (unsigned long)hr);
}

/* 报一次设备移除：认领成功的这一次经 pfnSetErrorCb 报 D3DDDIERR_DEVICEREMOVED，
 * 其余什么都不写。调用方保证在队列锁外调用。 */
static void
report_removed(struct d3d12_device *dev)
{
   if (d3d12_device_claim_removed_report(dev))
      report_error(dev, D3DDDIERR_DEVICEREMOVED);
}

/* 记录种类对应的执行器表那一行；种类越出表的范围时返回 NULL。 */
static struct d3d12_video_exec_ops *
video_exec_ops_for(enum d3d12_video_cmd_kind kind)
{
   unsigned index = (unsigned)kind;

   if (index == 0 || index >= D3D12_VIDEO_EXEC_TABLE_ROWS)
      return NULL;
   return &d3d12_video_exec_table[index];
}

/* 执行一张视频列表的全部记录。执行器回失败时停在这一条并返回它的 HRESULT；后面的
 * 记录不再执行。 */
static HRESULT
video_exec_run_list(struct d3d12_video_exec *ex,
                    const struct d3d12_video_list *list)
{
   const struct d3d12_video_cmd_record *record =
      d3d12_video_list_first_record(list);

   while (record != NULL) {
      struct d3d12_video_exec_ops *ops = video_exec_ops_for(record->kind);
      HRESULT hr;

      if (ops == NULL || ops->name == NULL || ops->execute == NULL) {
         D3D12_LOG_ONCE("no executor row",
                        "pfnExecuteCommandLists: %s queue %p: a record of kind "
                        "%d has no executor row, the record is not executed, "
                        "the rest of the batch is not executed",
                        d3d12_queue_type_name(ex->queue_type), (void *)ex->queue,
                        (int)record->kind);
         return E_FAIL;
      }

      hr = ops->execute(ex, d3d12_video_cmd_payload(record));
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("executor failed",
                        "pfnExecuteCommandLists: %s queue %p: the executor for "
                        "%s failed: HRESULT 0x%08lx, the record and the rest of "
                        "the batch are not executed",
                        d3d12_queue_type_name(ex->queue_type), (void *)ex->queue,
                        ops->name, (unsigned long)hr);
         return hr;
      }
      record = record->next;
   }
   return S_OK;
}

/* 逐张校验：句柄非空、是视频列表、已关闭、队列类型与队列相同。收下返回 1；拒绝回
 * 0，并写出字段、原值与原因。 */
static int
video_exec_list_valid(D3D12DDI_HCOMMANDLIST hCommandList,
                      D3D12DDI_COMMAND_QUEUE_FLAGS queue_type,
                      struct d3d12_queue_rules_error *err)
{
   const struct d3d12_video_list *list;
   const struct d3d12_queue_submittable *submit;

   if (hCommandList.pDrvPrivate == NULL) {
      d3d12_queue_rules_reject(err, "hCommandList", 0, "is NULL");
      return 0;
   }
   if (!d3d12_video_list_handle_is_video(hCommandList)) {
      d3d12_queue_rules_reject(err, "magic", 0,
                               "is not the magic of a video command list");
      return 0;
   }

   list = (const struct d3d12_video_list *)hCommandList.pDrvPrivate;
   submit = (const struct d3d12_queue_submittable *)list;
   if (!submit->closed) {
      d3d12_queue_rules_reject(err, "closed", 0, "is false");
      return 0;
   }
   if (d3d12_video_list_queue_type(list) != queue_type) {
      d3d12_queue_rules_reject(err, "QueueFlags",
                               (unsigned)d3d12_video_list_queue_type(list),
                               "does not match the queue's queue type");
      return 0;
   }
   return 1;
}

void APIENTRY
d3d12_video_exec_execute(D3D12DDI_HCOMMANDQUEUE hCommandQueue, UINT Count,
                         const D3D12DDI_HCOMMANDLIST *pCommandLists)
{
   struct d3d12_queue *queue;
   struct d3d12_device *dev;
   const struct d3d12_video_backend *backend;
   D3D12DDI_COMMAND_QUEUE_FLAGS type;
   struct d3d12_video_exec ex;
   uint32_t i;
   bool probe_on;
   HRESULT hr = S_OK;

   if (hCommandQueue.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null queue",
                     "pfnExecuteCommandLists: video: invalid argument: "
                     "hCommandQueue.pDrvPrivate is NULL, the batch is not "
                     "submitted");
      return;
   }
   queue = (struct d3d12_queue *)hCommandQueue.pDrvPrivate;
   if (!d3d12_queue_is_created(queue)) {
      D3D12_LOG_ONCE("queue not created",
                     "pfnExecuteCommandLists: video: queue %p was not created, "
                     "the batch is not submitted", (void *)queue);
      return;
   }
   type = d3d12_queue_flags_type(d3d12_queue_flags(queue));

   /* 0 张列表什么都不做：不提交、不信号、不推进段号。 */
   if (Count == 0)
      return;

   dev = d3d12_queue_device(queue);
   if (dev == NULL) {
      D3D12_LOG_ONCE("queue has no device",
                     "pfnExecuteCommandLists: %s queue %p has no device, the "
                     "batch is not submitted",
                     d3d12_queue_type_name(type), (void *)queue);
      return;
   }

   /* 设备已移除：整批丢弃，不再校验列表。丢弃的批数加一；"第一次丢弃"的一行由
    * 设备上的标志认领。回报在队列锁外，每台设备只报一次。 */
   if (d3d12_device_is_removed(dev)) {
      d3d12_device_note_removed_drop(dev);
      if (d3d12_device_claim_removed_drop_log(dev))
         d3d12_log("pfnExecuteCommandLists: %s queue %p: device %p is removed, "
                   "%u command list(s) dropped",
                   d3d12_queue_type_name(type), (void *)queue, (void *)dev,
                   Count);
      report_removed(dev);
      return;
   }

   if (pCommandLists == NULL) {
      D3D12_LOG_ONCE("null command list array",
                     "pfnExecuteCommandLists: %s queue %p: invalid argument: "
                     "Count=%u but pCommandLists is NULL, the batch is not "
                     "submitted, reported D3DDDIERR_DEVICEREMOVED (0x%08lx) via "
                     "pfnSetErrorCb",
                     d3d12_queue_type_name(type), (void *)queue, Count,
                     (unsigned long)D3DDDIERR_DEVICEREMOVED);
      d3d12_device_mark_removed(
         dev, "pfnExecuteCommandLists: pCommandLists is NULL",
         D3DDDIERR_DEVICEREMOVED);
      report_removed(dev);
      return;
   }

   /* 先逐张校验，任一张不合格时整批不交。 */
   for (i = 0; i < Count; i++) {
      struct d3d12_queue_rules_error err;

      if (!video_exec_list_valid(pCommandLists[i], type, &err)) {
         D3D12_LOG_ONCE(err.reason,
                        "pfnExecuteCommandLists: %s queue %p: command list %u "
                        "rejected: %s=%llu (%s), queue QueueFlags=0x%x, the "
                        "batch is not submitted, reported "
                        "D3DDDIERR_DEVICEREMOVED (0x%08lx) via pfnSetErrorCb",
                        d3d12_queue_type_name(type), (void *)queue, i + 1u,
                        err.field, err.value, err.reason,
                        (unsigned)d3d12_queue_flags(queue),
                        (unsigned long)D3DDDIERR_DEVICEREMOVED);
         d3d12_device_mark_removed(
            dev, "pfnExecuteCommandLists: command list rejected",
            D3DDDIERR_DEVICEREMOVED);
         report_removed(dev);
         return;
      }
   }

   backend = video_exec_backend(dev);
   if (!video_exec_backend_ready(backend)) {
      D3D12_LOG_ONCE("no video backend",
                     "pfnExecuteCommandLists: %s queue %p: this build has no "
                     "video group backend (video table is %s, group_submit %s, "
                     "group_gpu_wait %s, group_gpu_signal %s, companion_submit "
                     "%s), %u command list(s) are not submitted, reported "
                     "D3DDDIERR_DEVICEREMOVED (0x%08lx) via pfnSetErrorCb",
                     d3d12_queue_type_name(type), (void *)queue,
                     backend == NULL ? "NULL" : "present",
                     backend != NULL && backend->group_submit != NULL
                        ? "present"
                        : "NULL",
                     backend != NULL && backend->group_gpu_wait != NULL
                        ? "present"
                        : "NULL",
                     backend != NULL && backend->group_gpu_signal != NULL
                        ? "present"
                        : "NULL",
                     backend != NULL && backend->companion_submit != NULL
                        ? "present"
                        : "NULL",
                     Count, (unsigned long)D3DDDIERR_DEVICEREMOVED);
      d3d12_device_mark_removed(dev, "pfnExecuteCommandLists: no video backend",
                                D3DDDIERR_DEVICEREMOVED);
      report_removed(dev);
      return;
   }

   d3d12_video_exec_init(&ex, dev, queue, type, D3D12_VIDEO_ROLE_MAIN);

   if (ex.group == NULL) {
      D3D12_LOG_ONCE("no video group",
                     "pfnExecuteCommandLists: %s queue %p has no video context "
                     "group, %u command list(s) are not submitted",
                     d3d12_queue_type_name(type), (void *)queue, Count);
      return;
   }

   /* 同一条队列的提交在锁内串行化：执行、提交与取段号都在锁内。锁内不调运行时
    * 的回调，也不做 CPU 等待。诊断开关在锁外读一次（第一次读可能写一行原因）。 */
   probe_on = d3d12_video_segment_probe_enabled();
   d3d12_queue_lock_submit(queue);
   for (i = 0; i < Count && !ex.failed; i++) {
      const struct d3d12_video_list *list =
         (const struct d3d12_video_list *)pCommandLists[i].pDrvPrivate;

      hr = video_exec_run_list(&ex, list);
      if (FAILED(hr)) {
         ex.failed = true;
         ex.hr = hr;
      }
   }
   /* 诊断开关：一批成功之后追加一段空伴随段与一段空延后段。探针失败只写一行，
    * 不改这一批的结果。 */
   if (!ex.failed && probe_on)
      video_exec_segment_probe(&ex, backend);
   /* 只有整批成功才记一次提交，与 3D 路径（queue_submit 成功时记）一致：失败批
    * 不推进提交次数与最后一点。 */
   if (SUCCEEDED(hr) && ex.jobs != 0)
      d3d12_queue_note_video_submission(queue, ex.segment);
   d3d12_queue_unlock_submit(queue);

   /* 回报放在锁外：pfnSetErrorCb 是运行时的回调。执行器失败按 3D 的折算置位并
    * 报一次；内存不足只报 E_OUTOFMEMORY、不置位。 */
   if (ex.failed) {
      bool mark;
      HRESULT reported = d3d12_removed_submit_report(ex.hr, &mark);

      D3D12_LOG_ONCE("submit failed",
                     "pfnExecuteCommandLists: %s queue %p submit of %u command "
                     "list(s) failed: the executor returned HRESULT 0x%08lx, "
                     "%s 0x%08lx via pfnSetErrorCb (a removal is reported at "
                     "most once per device)",
                     d3d12_queue_type_name(type), (void *)queue, Count,
                     (unsigned long)ex.hr, mark ? "reporting" : "reported",
                     (unsigned long)reported);
      if (mark) {
         d3d12_device_mark_removed(dev, "video executor", ex.hr);
         report_removed(dev);
      } else {
         report_error(dev, reported);
      }
   }
}

/* ---- 对后续包提供的接口 ---------------------------------------------------- */

void
d3d12_video_exec_init(struct d3d12_video_exec *ex, struct d3d12_device *dev,
                      struct d3d12_queue *queue,
                      D3D12DDI_COMMAND_QUEUE_FLAGS queue_type,
                      enum d3d12_video_role main_role)
{
   if (ex == NULL)
      return;
   memset(ex, 0, sizeof(*ex));
   ex->dev = dev;
   ex->queue = queue;
   ex->group = queue != NULL ? d3d12_queue_video_group(queue) : NULL;
   ex->queue_type = queue_type;
   ex->hr = S_OK;
   ex->main_role = main_role;
}

/* d3d12_reserved_take_init_points 对每条记录的回调：在 ctx 记下的角色的上下文上
 * GPU 等那条队列的点。 */
struct video_exec_init_wait_ctx {
   struct d3d12_video_exec *ex;
   const struct d3d12_video_backend *backend;
   enum d3d12_video_role role;
   const char *entry;
};

static HRESULT
video_exec_init_wait_one(void *ctx_ptr, void *backend_queue, uint64_t point)
{
   const struct video_exec_init_wait_ctx *ctx = ctx_ptr;
   struct d3d12_video_exec *ex = ctx->ex;
   HRESULT hr;

   if (ctx->backend == NULL || ctx->backend->group_gpu_wait_queue == NULL) {
      d3d12_log_once(ctx->entry, "video init wait backend",
                     "%s: %s queue %p: the zero-page binding point %llu of queue "
                     "%p cannot be waited on the %s context (group %p): the "
                     "video backend has no group_gpu_wait_queue, this batch is "
                     "not submitted, return E_FAIL (0x80004005)", ctx->entry,
                     d3d12_queue_type_name(ex->queue_type), (void *)ex->queue,
                     (unsigned long long)point, backend_queue,
                     d3d12_video_role_name(ctx->role), ex->group);
      return E_FAIL;
   }
   hr = ctx->backend->group_gpu_wait_queue(ex->group, ctx->role, backend_queue,
                                           point);
   if (FAILED(hr)) {
      d3d12_log_error("%s: %s queue %p: the GPU wait on the %s context (group "
                      "%p) for the zero-page binding point %llu of queue %p "
                      "could not be issued (HRESULT 0x%08lx), this batch is not "
                      "submitted", ctx->entry,
                      d3d12_queue_type_name(ex->queue_type), (void *)ex->queue,
                      d3d12_video_role_name(ctx->role), ex->group,
                      (unsigned long long)point, backend_queue,
                      (unsigned long)hr);
      return hr;
   }
   d3d12_log_first(ctx->entry, "video reserved init gpu wait",
                   "%s: %s queue %p waits on the GPU on the %s context for the "
                   "zero-page binding point %llu of queue %p",
                   ctx->entry, d3d12_queue_type_name(ex->queue_type),
                   (void *)ex->queue, d3d12_video_role_name(ctx->role),
                   (unsigned long long)point, backend_queue);
   return S_OK;
}

HRESULT
d3d12_video_exec_init_wait(struct d3d12_video_exec *ex,
                           enum d3d12_video_role role, const char *entry)
{
   struct video_exec_init_wait_ctx ctx;
   uint64_t *seen;
   uint32_t bit;
   HRESULT hr;

   if (entry == NULL)
      entry = "pfnExecuteCommandLists";
   if (ex == NULL || ex->dev == NULL || ex->queue == NULL ||
       (unsigned)role >= 32u) {
      D3D12_LOG_ONCE("init wait args",
                     "%s: video executor: cannot wait for the zero-page binding "
                     "points: executor is %s, device is %s, queue is %s, role "
                     "%d, return E_INVALIDARG (0x80070057)", entry,
                     ex == NULL ? "NULL" : "valid",
                     ex != NULL && ex->dev != NULL ? "valid" : "NULL",
                     ex != NULL && ex->queue != NULL ? "valid" : "NULL",
                     (int)role);
      return E_INVALIDARG;
   }
   bit = 1u << (unsigned)role;
   if ((ex->init_waited & bit) != 0u)
      return S_OK;
   seen = d3d12_queue_video_init_seen(ex->queue, role);
   ctx.ex = ex;
   ctx.backend = video_exec_backend(ex->dev);
   ctx.role = role;
   ctx.entry = entry;
   hr = d3d12_reserved_take_init_points(ex->dev, seen, video_exec_init_wait_one,
                                        &ctx, entry);
   if (SUCCEEDED(hr))
      ex->init_waited |= bit;
   return hr;
}

HRESULT
d3d12_video_exec_submit(struct d3d12_video_exec *ex,
                        enum d3d12_video_role role,
                        const RKG_VID_SUB_PRIV *table, uint32_t table_bytes,
                        uint32_t frame, const char *tag, uint64_t *out_fence)
{
   const struct d3d12_video_backend *backend;
   uint32_t k;
   uint64_t fence = 0;
   HRESULT hr;

   if (out_fence != NULL)
      *out_fence = 0;
   if (ex == NULL || ex->group == NULL || ex->queue == NULL) {
      D3D12_LOG_ONCE("submit without group",
                     "video executor: cannot submit: executor is %s, group is "
                     "%s, queue is %s",
                     ex == NULL ? "NULL" : "valid",
                     ex != NULL && ex->group != NULL ? "valid" : "NULL",
                     ex != NULL && ex->queue != NULL ? "valid" : "NULL");
      return E_FAIL;
   }
   backend = video_exec_backend(ex->dev);
   if (!video_exec_backend_ready(backend)) {
      D3D12_LOG_ONCE("submit without backend",
                     "video executor: cannot submit on the %s context: the "
                     "video group backend is not complete",
                     d3d12_video_role_name(role));
      return E_FAIL;
   }
   if (table == NULL || table_bytes == 0) {
      D3D12_LOG_ONCE("submit without table",
                     "video executor: cannot submit on the %s context: table "
                     "is %s, table bytes %u", d3d12_video_role_name(role),
                      table != NULL ? "valid" : "NULL",
                      (unsigned)table_bytes);
      return E_INVALIDARG;
   }

   /* 主上下文先等保留资源的初始化点，再信号段起点：从属上下文等 P，因此也排在
    * 这些等待之后（判定次序见 d3d12_video_exec.h 的 d3d12_video_exec_init_wait）。 */
   hr = d3d12_video_exec_init_wait(ex, ex->main_role, NULL);
   if (FAILED(hr))
      return hr;

   /* 从属上下文的提交先 GPU 等主上下文（ex->main_role）的段起点；调用方随后用 _join 把它接回主上下文。 */
   k = d3d12_queue_next_video_segment(ex->queue);
   ex->segment = k;
   hr = backend->group_gpu_signal(ex->group, ex->main_role,
                                  D3D12_VIDEO_FENCE_SEG_START, k);
   if (FAILED(hr))
      return hr;
   if (role != ex->main_role) {
      hr = backend->group_gpu_wait(ex->group, role, D3D12_VIDEO_FENCE_SEG_START,
                                   k);
      if (FAILED(hr))
         return hr;
   }

   hr = backend->group_submit(ex->group, role, table,
                              (uint32_t)table_bytes, frame, tag, &fence);
   if (FAILED(hr))
      return hr;
   ex->jobs++;
   if (out_fence != NULL)
      *out_fence = fence;
   return S_OK;
}

HRESULT
d3d12_video_exec_join(struct d3d12_video_exec *ex, enum d3d12_video_role role,
                      uint64_t fence_value)
{
   const struct d3d12_video_backend *backend;

   if (ex == NULL || ex->group == NULL) {
      D3D12_LOG_ONCE("join without group",
                     "video executor: cannot join the %s context: the executor "
                     "has no group", d3d12_video_role_name(role));
      return E_FAIL;
   }
   backend = video_exec_backend(ex->dev);
   if (!video_exec_backend_ready(backend)) {
      D3D12_LOG_ONCE("join without backend",
                     "video executor: cannot join the %s context: the video "
                     "group backend is not complete",
                     d3d12_video_role_name(role));
      return E_FAIL;
   }
   if (role == D3D12_VIDEO_ROLE_COMPANION) {
      D3D12_LOG_ONCE("join companion",
                     "video executor: cannot join the COMPANION queue: its "
                     "completion point is the companion_done group fence, "
                     "waited by the companion segment itself");
      return E_INVALIDARG;
   }

   /* 主上下文（ex->main_role）GPU 等该上下文的作业栅栏：从属上下文的作业在
    * 主上下文之后的作业之前完成。 */
   return backend->group_gpu_wait(ex->group, ex->main_role,
                                  d3d12_video_fence_job_of(role), fence_value);
}

HRESULT
d3d12_video_exec_companion(struct d3d12_video_exec *ex,
                           void *const *cmdbufs, uint32_t count,
                           enum d3d12_video_wait wait_on)
{
   const struct d3d12_video_backend *backend;
   enum d3d12_video_fence_select wait_fence;
   uint64_t wait_value;
   uint32_t k;
   HRESULT hr;

   if (ex == NULL || ex->group == NULL || ex->queue == NULL) {
      D3D12_LOG_ONCE("companion without group",
                     "video executor: cannot submit a companion segment: the "
                     "executor has no group");
      return E_FAIL;
   }
   if (cmdbufs == NULL || count == 0) {
      D3D12_LOG_ONCE("companion without cmdbufs",
                     "video executor: cannot submit a companion segment: %u "
                     "command buffer(s), cmdbufs is %s", count,
                     cmdbufs == NULL ? "NULL" : "valid");
      return E_INVALIDARG;
   }
   backend = video_exec_backend(ex->dev);
   if (!video_exec_backend_ready(backend)) {
      D3D12_LOG_ONCE("companion without backend",
                     "video executor: cannot submit a companion segment: the "
                     "video group backend is not complete");
      return E_FAIL;
   }

   /* 主上下文与伴随队列各先等保留资源的初始化点：伴随队列等 X 时（本批没有延后段
    * 则不等）不经 P 排在主上下文之后，要自己等。 */
   hr = d3d12_video_exec_init_wait(ex, D3D12_VIDEO_ROLE_MAIN, NULL);
   if (SUCCEEDED(hr))
      hr = d3d12_video_exec_init_wait(ex, D3D12_VIDEO_ROLE_COMPANION, NULL);
   if (FAILED(hr))
      return hr;

   k = d3d12_queue_next_video_segment(ex->queue);
   ex->segment = k;
   hr = backend->group_gpu_signal(ex->group, D3D12_VIDEO_ROLE_MAIN,
                                  D3D12_VIDEO_FENCE_SEG_START, k);
   if (FAILED(hr))
      return hr;

   /* 等 P 时等到本段的 k；等 X 时等到本批最近一段延后段的段号（本批没有延后段
    * 时为 0，等待是空操作）。 */
   if (wait_on == D3D12_VIDEO_WAIT_DEFERRED_DONE) {
      wait_fence = D3D12_VIDEO_FENCE_DEFERRED_DONE;
      wait_value = ex->deferred;
   } else {
      wait_fence = D3D12_VIDEO_FENCE_SEG_START;
      wait_value = k;
   }

   hr = backend->companion_submit(ex->group, cmdbufs, count, wait_fence,
                                  wait_value, k);
   if (FAILED(hr))
      return hr;
   ex->jobs++;

   /* 这一步必须是本函数的最后一步：主上下文此后开的段的信号 P 都排在"等 Q"之后，
    * 延后段的工作因此排在伴随段完成之后（见 d3d12_video_exec.h 两个入口的注释）。
    * 挪到批末或与别的等待合并会破坏这一条。 */
   return backend->group_gpu_wait(ex->group, D3D12_VIDEO_ROLE_MAIN,
                                  D3D12_VIDEO_FENCE_COMPANION_DONE, k);
}

HRESULT
d3d12_video_exec_defer(struct d3d12_video_exec *ex,
                       const struct d3d12_video_job *job)
{
   const struct d3d12_video_backend *backend;
   uint32_t k;
   HRESULT hr;

   if (ex == NULL || ex->group == NULL || ex->queue == NULL) {
      D3D12_LOG_ONCE("defer without group",
                     "video executor: cannot queue a deferred segment: the "
                     "executor has no group or queue");
      return E_FAIL;
   }
   if (job == NULL || job->run == NULL) {
      D3D12_LOG_ONCE("defer without job",
                     "video executor: cannot queue a deferred segment: job is "
                     "%s, run is %s",
                     job == NULL ? "NULL" : "valid",
                     job != NULL && job->run != NULL ? "valid" : "NULL");
      return E_INVALIDARG;
   }
   backend = video_exec_backend(ex->dev);
   if (!video_exec_backend_ready(backend) ||
       backend->group_cpu_signal == NULL) {
      char missing[256];

      /* 逐项点名缺了哪几项：延后段要的八项（执行器的四项、CPU 信号与等待、暂存块
       * 的两项）都在这一行里核对，少装一项时不必再猜是哪一项。 */
      if (backend == NULL)
         snprintf(missing, sizeof(missing), "the video table is NULL");
      else
         video_exec_missing_items(backend, missing, sizeof(missing));
      D3D12_LOG_ONCE("defer without backend",
                     "video executor: cannot queue a deferred segment: the "
                     "video group backend is missing %s",
                     missing);
      return E_FAIL;
   }

   /* 主上下文先等保留资源的初始化点：工作线程的影子上下文与 W 专用队列都在 P 之后
    * 才开始，因此也排在这些等待之后。 */
   hr = d3d12_video_exec_init_wait(ex, D3D12_VIDEO_ROLE_MAIN, NULL);
   if (FAILED(hr))
      return hr;

   /* 段号与 P、等 X 的次序固定：工作线程在 P 之后才提交，主上下文此后排的作业与
    * 运行时的信号都排在等 X 之后。 */
   k = d3d12_queue_next_video_segment(ex->queue);
   ex->segment = k;
   ex->deferred = k;
   hr = backend->group_gpu_signal(ex->group, D3D12_VIDEO_ROLE_MAIN,
                                  D3D12_VIDEO_FENCE_SEG_START, k);
   if (FAILED(hr))
      return hr;
   hr = backend->group_gpu_wait(ex->group, D3D12_VIDEO_ROLE_MAIN,
                                D3D12_VIDEO_FENCE_DEFERRED_DONE, k);
   if (FAILED(hr))
      return hr;

   hr = d3d12_video_worker_enqueue(ex, job, k);
   if (FAILED(hr)) {
      /* 没有工作线程接手时已排进主上下文的等 X 不会永远挂着：在这里 CPU 信号
       * X = k。走工作线程的同一套"读后决定"，X 不会倒退。段号仍然前进。 */
      HRESULT signal_hr = d3d12_video_exec_signal_deferred_done(ex, k);

      D3D12_LOG_ONCE("deferred segment not queued",
                     "video executor: %s queue %p: deferred segment %u (%s) is "
                     "not queued: HRESULT 0x%08lx; the deferred_done fence is "
                     "CPU signalled to %u (%s, HRESULT 0x%08lx)",
                     d3d12_queue_type_name(ex->queue_type), (void *)ex->queue, k,
                     job->name != NULL ? job->name : "(unnamed)",
                     (unsigned long)hr, k,
                     SUCCEEDED(signal_hr) ? "signalled" : "not signalled",
                     (unsigned long)signal_hr);
      return hr;
   }
   ex->jobs++;
   return S_OK;
}

/* ---- 诊断开关追加的探针段 -------------------------------------------------- */

/* 空延后段的任务载荷：读回"主上下文等 Q"是否挡住了其后的"信号 P"，即空伴随段完成
 * 的 Q 是否在空延后段的 P 之前。queue_name 取 d3d12_queue_type_name 的静态串，
 * companion_segment 是同批空伴随段的段号；write_line 为假时不等、不写。 */
struct video_exec_order_probe {
   const char *queue_name;
   uint32_t companion_segment;
   bool write_line;
};

/* 读回第一次等待的上限。与工作线程量延时用的 D3D12_VIDEO_PROBE_WAIT_MS 同值；那个
 * 宏在 d3d12_video_deferred.c 内，本文件另写一份。 */
#define D3D12_VIDEO_ORDER_PROBE_WAIT_MS 100u

/* 空延后段的任务：前 8 对在此读回 P 与 Q 的先后，其余什么都不做。两次 CPU 等都不等
 * X：P = k 在主上下文"等 X ≥ k"之前发出，X 要等本任务返回才信号；第二次等只看 Q 是否
 * 已到点，不等它到点。读回的失败只进日志，任务一律返回 S_OK，不计入任务失败。 */
static HRESULT
video_exec_probe_run(struct d3d12_video_worker *w, void *payload)
{
   const struct video_exec_order_probe *probe = payload;
   const char *queue_name, *p_wait, *order;
   char p_wait_code[16];
   bool p_ok;
   HRESULT hr;

   if (probe == NULL || !probe->write_line)
      return S_OK;

   queue_name = probe->queue_name != NULL ? probe->queue_name : "(none)";
   /* 空延后段的段号是空伴随段的下一段：两段在同一次提交锁内连续取号。 */
   hr = d3d12_video_worker_cpu_wait(w, D3D12_VIDEO_FENCE_SEG_START,
                                    probe->companion_segment + 1u,
                                    D3D12_VIDEO_ORDER_PROBE_WAIT_MS);
   p_ok = SUCCEEDED(hr);
   if (p_ok) {
      p_wait = "ok";
   } else if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
      p_wait = "timeout";
   } else {
      snprintf(p_wait_code, sizeof(p_wait_code), "0x%08lx", (unsigned long)hr);
      p_wait = p_wait_code;
   }

   /* P 到点说明主上下文走到了本段起点；按契约，伴随段的 Q 此时必须也已到点，否则
    * 主上下文没有按"等 Q 再信号 P"的次序执行。等 0 只看当前值，不等它到点。 */
   order = "unknown";
   if (p_ok) {
      hr = d3d12_video_worker_cpu_wait(w, D3D12_VIDEO_FENCE_COMPANION_DONE,
                                       probe->companion_segment, 0);
      if (SUCCEEDED(hr)) {
         order = "ok";
      } else {
         order = "violated";
         d3d12_log_error("video segment order probe: queue %s: companion segment "
                         "%u, deferred segment %u: CPU waiting the companion_done "
                         "fence to %u after the seg_start fence reached %u failed: "
                         "HRESULT 0x%08lx, the deferred segment started before the "
                         "companion segment completed",
                         queue_name, probe->companion_segment,
                         probe->companion_segment + 1u, probe->companion_segment,
                         probe->companion_segment + 1u, (unsigned long)hr);
      }
   }

   d3d12_log("video segment order probe queue=%s companion_k=%u deferred_k=%u "
             "p_wait=%s order=%s", queue_name, probe->companion_segment,
             probe->companion_segment + 1u, p_wait, order);
   return S_OK;
}

/* 一批执行完之后追加一段空伴随段与一段空延后段。空伴随段不交命令缓冲，只走
 * "主上下文信号 P、伴随队列等 P、伴随队列信号 Q、主上下文等 Q"；空延后段走
 * d3d12_video_exec_defer。前 8 对之后写一行 video segment probe，第 9 对起只计数。
 * 探针失败只写一行并跳过这一对，不影响这一批的结果。
 *
 * 前 8 对在空延后段之后再取一个段号 m 作量时段：主上下文紧跟"等 X"之后 GPU 信号
 * P = m，不交作业。工作线程 CPU 信号 X 之后 CPU 等 P >= m，量到的就是"X 放行主上
 * 下文、主上下文下一包完成"的延时，不再等应用下一次提交的批。量时段用段起点栅栏
 * 而不另建栅栏：P = m 仍表示"主上下文走到第 m 段的起点"，段号仍然递增，三条栅栏
 * 的含义不变，后端与组的结构也不用改。
 *
 * 空延后段的任务另在前 8 对读回次序：等本段的 P 到点后核伴随段的 Q 是否已到点，写
 * 一行 video segment order probe（见 video_exec_probe_run）。 */
static void
video_exec_segment_probe(struct d3d12_video_exec *ex,
                         const struct d3d12_video_backend *backend)
{
   struct d3d12_video_job job;
   struct video_exec_order_probe probe;
   uint64_t start, end;
   uint32_t k, m, ordinal;
   HRESULT hr;

   k = d3d12_queue_next_video_segment(ex->queue);
   ex->segment = k;
   start = (uint64_t)os_time_get_nano();
   hr = backend->group_gpu_signal(ex->group, D3D12_VIDEO_ROLE_MAIN,
                                  D3D12_VIDEO_FENCE_SEG_START, k);
   if (SUCCEEDED(hr))
      hr = backend->group_gpu_wait(ex->group, D3D12_VIDEO_ROLE_COMPANION,
                                   D3D12_VIDEO_FENCE_SEG_START, k);
   if (SUCCEEDED(hr))
      hr = backend->group_gpu_signal(ex->group, D3D12_VIDEO_ROLE_COMPANION,
                                     D3D12_VIDEO_FENCE_COMPANION_DONE, k);
   if (SUCCEEDED(hr))
      hr = backend->group_gpu_wait(ex->group, D3D12_VIDEO_ROLE_MAIN,
                                   D3D12_VIDEO_FENCE_COMPANION_DONE, k);
   end = (uint64_t)os_time_get_nano();
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("segment probe companion failed",
                     "pfnExecuteCommandLists: %s queue %p: the empty companion "
                     "segment of the video segment probe failed: HRESULT "
                     "0x%08lx, this pair of probe segments is skipped",
                     d3d12_queue_type_name(ex->queue_type), (void *)ex->queue,
                     (unsigned long)hr);
      return;
   }
   ex->jobs++;

   ordinal = d3d12_video_segment_probe_next();
   memset(&job, 0, sizeof(job));
   memset(&probe, 0, sizeof(probe));
   job.name = "segment probe";
   job.run = video_exec_probe_run;
   /* 空延后段的任务读回 P 与 Q 的先后：载荷带本段的队列类型与空伴随段的段号。 */
   probe.queue_name = d3d12_queue_type_name(ex->queue_type);
   probe.companion_segment = k;
   /* 第 9 对起不再写行，也不追加量时段：空段仍然信号 X，队列的次序不变。 */
   probe.write_line = ordinal <= 8u;
   job.payload = &probe;
   job.payload_bytes = sizeof(probe);
   job.probe_signal_latency = ordinal <= 8u;
   job.probe_companion_us = (uint32_t)((end - start) / 1000u);
   hr = d3d12_video_exec_defer(ex, &job);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("segment probe deferred failed",
                     "pfnExecuteCommandLists: %s queue %p: the empty deferred "
                     "segment of the video segment probe failed: HRESULT "
                     "0x%08lx, the probe pair is not appended",
                     d3d12_queue_type_name(ex->queue_type), (void *)ex->queue,
                     (unsigned long)hr);
      return;
   }
   if (!job.probe_signal_latency)
      return;

   /* 量时段：段号紧跟空延后段，工作线程等的就是 P >= 空延后段段号 + 1。 */
   m = d3d12_queue_next_video_segment(ex->queue);
   ex->segment = m;
   hr = backend->group_gpu_signal(ex->group, D3D12_VIDEO_ROLE_MAIN,
                                  D3D12_VIDEO_FENCE_SEG_START, m);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("segment probe timing signal failed",
                     "pfnExecuteCommandLists: %s queue %p: the GPU signal of "
                     "the seg_start fence to %u after the empty deferred segment "
                     "%u of the video segment probe failed: HRESULT 0x%08lx, the "
                     "probe line of this pair reports the wait timeout",
                     d3d12_queue_type_name(ex->queue_type), (void *)ex->queue,
                     m, m - 1u, (unsigned long)hr);
   }
}
