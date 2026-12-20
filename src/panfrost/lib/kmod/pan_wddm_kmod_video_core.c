/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-D11V-CORE

/*
 * kmod 的视频一层。见 pan_wddm_kmod_video_core.h 的文件头。
 *
 * 次序与日志按前端抽出之前的 VideoCore.cpp 逐字搬来：三步的建与逆序回退、映射
 * 结果为 0 也按失败、接力的值接在已提交最高值之后、提交失败按 NT 码分两路、CPU
 * 等待按调用点限频。格式串一个字都不改；写一行与限频经调用方给的回调。
 */

#include <errno.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>

#include "util/os_time.h"    /* os_time_get_nano：CPU 等栅栏每段的截止时刻与已等时长 */
#include "util/u_atomic.h"   /* 调用点计数：p_atomic_read / p_atomic_cmpxchg_ptr */

#include "pan_wddm_kmod_video_core.h"

#ifdef PAN_WDDM

/* 一行日志的缓冲长度：最长的一行（提交失败）约 200 字节，留足余量。超过时按
 * vsnprintf 截断，与前端写日志的同一口径。 */
enum { CORE_LOG_LINE_MAX = 1024 };

/* 写一行：格式串按调用点给，格式化的文字交给回调。调用方没有给日志口时不写
 * （单测与 D3D12 前端各接各的）。 */
static void
core_log(const struct pan_wddm_kmod_video_core_log *log, const char *fmt, ...)
{
   char text[CORE_LOG_LINE_MAX];
   va_list ap;

   if (!log || !log->line)
      return;
   va_start(ap, fmt);
   vsnprintf(text, sizeof text, fmt, ap);
   va_end(ap);
   log->line(log->ctx, text);
}

/* 写一行详细行：同 core_log，交给 verbose 回调；调用方没有给详细档时不写。 */
static void
core_log_verbose(const struct pan_wddm_kmod_video_core_log *log, const char *fmt, ...)
{
   char text[CORE_LOG_LINE_MAX];
   va_list ap;

   if (!log || !log->verbose)
      return;
   va_start(ap, fmt);
   vsnprintf(text, sizeof text, fmt, ap);
   va_end(ap);
   log->verbose(log->ctx, text);
}

/* 问一次限频口：回 true 表示这一次写。没有给限频口时不写（调用方自己去写日志，
 * 本层不猜）。 */
static bool
core_log_slot(const struct pan_wddm_kmod_video_core_log *log, unsigned *counter)
{
   return log != NULL && log->slot != NULL && log->slot(log->ctx, counter) != 0;
}

/* 上报一次设备丢失；调用方没有给上报口时什么都不做（与回调内判"已上报"同一
 * 口径）。 */
static void
core_lost_report(const struct pan_wddm_kmod_video_core_log *log,
                 uint64_t fence_value, uint32_t nt, const char *reason)
{
   if (log && log->lost)
      log->lost(log->lost_ctx, fence_value, nt, reason);
}

/* ---- 视频节点的上下文：建与拆 ---- */

int
pan_wddm_kmod_video_core_ctx_create(struct pan_kmod_dev *dev,
                                    uint32_t node_ordinal, uint32_t unit,
                                    struct pan_wddm_kmod_video_core_ctx *ctx,
                                    const struct pan_wddm_kmod_video_core_log *log)
{
   ctx->dev = dev;
   ctx->hcontext = 0;
   ctx->fence_value = 0;
   if (pan_wddm_kmod_video_create_context_node(dev, node_ordinal, unit,
                                               &ctx->hcontext) != 0) {
      core_log(log, "video: CreateVideoDecoder build video context failed "
               "(object=video context field=NodeOrdinal value=%u unit=%u "
               "ret=nonzero)\n", (unsigned)node_ordinal, (unsigned)unit);
      ctx->hcontext = 0;
      return -1;
   }

   if (pan_wddm_kmod_video_cmdbuf_create(dev, &ctx->cmdbuf) != 0) {
      core_log(log, "video: CreateVideoDecoder build command buffer failed "
               "(object=video cmdbuf field=create ret=nonzero node=%u "
               "hcontext=0x%llX)\n", (unsigned)node_ordinal,
               (unsigned long long)ctx->hcontext);
      pan_wddm_kmod_video_destroy_context(dev, ctx->hcontext);
      ctx->hcontext = 0;
      return -1;
   }

   if (pan_wddm_kmod_video_fence_create(dev, &ctx->fence) != 0) {
      core_log(log, "video: CreateVideoDecoder build video fence failed "
               "(object=video fence field=create ret=nonzero node=%u)\n",
               (unsigned)node_ordinal);
      pan_wddm_kmod_video_cmdbuf_destroy(dev, &ctx->cmdbuf);
      pan_wddm_kmod_video_destroy_context(dev, ctx->hcontext);
      ctx->hcontext = 0;
      return -1;
   }
   return 0;
}

void
pan_wddm_kmod_video_core_ctx_destroy(struct pan_wddm_kmod_video_core_ctx *ctx)
{
   if (!ctx)
      return;
   pan_wddm_kmod_video_fence_destroy(ctx->dev, &ctx->fence);
   pan_wddm_kmod_video_cmdbuf_destroy(ctx->dev, &ctx->cmdbuf);
   pan_wddm_kmod_video_destroy_context(ctx->dev, ctx->hcontext);
   ctx->hcontext = 0;
}

/* ---- 分配的 32 位映射 ---- */

int
pan_wddm_kmod_video_core_map32(struct pan_kmod_dev *dev,
                               const struct pan_wddm_kmod_video_cmdbuf *cmdbuf,
                               uint32_t alloc_handle, uint64_t size_in_bytes,
                               uint64_t *out_va)
{
   struct pan_wddm_kmod_video_map_result mr = { 0 };
   /* 分配是 panfrost 的 BO，驻留由 3D 一侧在第一次映射时发起，可能还排在进程 VM
    * 分页队列里；映射自己的分页栅栏值也只记进待等表。两者都由此后的视频提交
    * 在视频上下文上等（pan_wddm_kmod_video_paging.h），这里不假定已经完成。 */
   int r = pan_wddm_kmod_video_map(dev, alloc_handle, size_in_bytes,
                                   cmdbuf->paging_queue, cmdbuf->sync_object,
                                   &mr);
   if (r != 0 || mr.gpu_va == 0)
      return -1;
   *out_va = mr.gpu_va;
   return 0;
}

/* ---- 两个视频节点之间的栅栏接力 ---- */

uint64_t
pan_wddm_kmod_video_core_chain_fence(struct pan_kmod_dev *dev, uint64_t hcontext,
                                     const struct pan_wddm_fence *wait_fence,
                                     uint64_t wait_value,
                                     const struct pan_wddm_fence *signal_fence,
                                     uint64_t *last_submitted, uint32_t *log_mask,
                                     uint32_t log_bit, uint32_t frame,
                                     const char *tag, int *out_lost,
                                     const struct pan_wddm_kmod_video_core_log *log)
{
   *out_lost = 0;
   int r = pan_wddm_fence_wait_from_gpu(dev, hcontext, 1, wait_fence, &wait_value);
   uint64_t next = 0u;
   if (r == 0) {
      const uint64_t base = pan_wddm_kmod_video_core_fence_base(
         signal_fence ? pan_wddm_fence_read(signal_fence) : 0u,
         last_submitted ? *last_submitted : 0u);
      if (base == UINT64_MAX) {
         *out_lost = 1;
         return 0u;
      }
      next = base + 1u;
      r = pan_wddm_fence_signal_from_gpu(dev, hcontext, signal_fence, next);
   }
   if (r != 0) {
      if (r == -ENODEV)
         *out_lost = 1;
      if (pan_wddm_kmod_video_core_log_once(log_mask, log_bit)) {
         core_log(log, "video: EndFrame %s node 2 -> node 1 fence chain failed "
                  "(object=video decoder field=chain value=%llu ret=%d frame=%u; "
                  "falls back to a CPU wait)\n", tag,
                  (unsigned long long)wait_value, r, frame);
      }
      return 0u;
   }
   if (last_submitted)
      *last_submitted = next;
   return next;
}

/* ---- 写表提交 ---- */

enum pan_wddm_kmod_video_core_outcome
pan_wddm_kmod_video_core_submit(struct pan_kmod_dev *dev, uint64_t hcontext,
                                uint64_t cmd_buf_va, uint32_t cmd_buf_len,
                                const RKG_VID_SUB_PRIV *table,
                                uint32_t table_bytes,
                                const struct pan_wddm_fence *fence,
                                uint64_t *last_submitted, uint32_t *log_mask,
                                uint32_t log_bit, uint32_t frame, uint32_t slot,
                                const char *tag, uint64_t *out_fence,
                                const struct pan_wddm_kmod_video_core_log *log)
{
   /* 栅栏已经饱和表示设备在上一次作业里丢失了；这时不再提交。 */
   const uint64_t current_fence =
      fence ? pan_wddm_fence_read(fence) : 0u;
   if (current_fence == (uint64_t)UINT64_MAX) {
      core_lost_report(log, current_fence, 0u, "video-fence");
      return PAN_WDDM_VIDEO_CORE_DEVICE_LOST;
   }

   /* 本帧的栅栏值接在已提交作业的最高值之后，不接在栅栏的已完成值之后：
    * 前一帧还在解码时两者不同，每个在途作业要有自己的值，作业槽回收、CPU
    * 读回与缓冲释放前的等待才等得到各自的那一帧。 */
   const uint64_t fence_base = pan_wddm_kmod_video_core_fence_base(
      current_fence, last_submitted ? *last_submitted : 0u);

   uint64_t next_fence = 0u;
   int32_t submit_nt = 0;
   const int submit_ret = pan_wddm_kmod_video_submit(
      dev, hcontext, cmd_buf_va, cmd_buf_len, table, table_bytes, fence,
      fence_base, &next_fence, &submit_nt);
   if (submit_ret != 0) {
      const uint64_t after = fence ? pan_wddm_fence_read(fence) : 0u;
      /* 提交可能正是因为表为空或不足 16 字节头而被拒绝，这时条目数写 0 */
      const unsigned entries =
         table != NULL &&
         table_bytes >= (uint32_t)offsetof(RKG_VID_SUB_PRIV, Entry) ?
         (unsigned)table->Count : 0u;
      if (pan_wddm_kmod_video_core_log_once(log_mask, log_bit)) {
         core_log(log, "video: EndFrame FAIL object=video decoder field=Submit "
                  "value=%d nt=0x%08lX fence=%llu now=%llu frame=%u slot=%u "
                  "entries=%u%s\n",
                  submit_ret, (unsigned long)(uint32_t)submit_nt,
                  (unsigned long long)current_fence,
                  (unsigned long long)after, frame, slot,
                  entries, tag);
      }
      /* 设备丢失两路：提交返回 STATUS_GRAPHICS_GPU_EXCEPTION_
       * ON_DEVICE（0xC01E0200）或 STATUS_DEVICE_REMOVED（0xC00002B6），或视频
       * 栅栏读到饱和值。提交之后的信号回 -ENODEV 也按设备丢失。其余失败只回
       * E_FAIL。 */
      const uint32_t nt = (uint32_t)submit_nt;
      if (nt == 0xC01E0200u || nt == 0xC00002B6u || submit_ret == -ENODEV ||
          after == (uint64_t)UINT64_MAX) {
         core_lost_report(log, after, nt, "submit");
         return PAN_WDDM_VIDEO_CORE_DEVICE_LOST;
      }
      return PAN_WDDM_VIDEO_CORE_FAILED;
   }

   if (last_submitted)
      *last_submitted = next_fence;

   *out_fence = next_fence;
   return PAN_WDDM_VIDEO_CORE_OK;
}

/* ---- CPU 等栅栏 ---- */

/* CPU 等待失败的日志按调用点限频：每个 where 一组计数（拒绝与等待失败各一个），
 * 一处先失败不会吞掉别处第一次失败的原因行。where 是调用点的字符串常量，按指针
 * 区分；调用点十几个，表留 32 格，表满之后的调用点共用最后一组计数。 */
enum { CPU_WAIT_LOG_REFUSED = 0, CPU_WAIT_LOG_FAILED = 1 };

static unsigned *
cpu_wait_log_counter(const char *where, unsigned kind)
{
   enum { SLOTS = 32 };
   static const char *keys[SLOTS];
   static unsigned counts[SLOTS + 1][2];
   for (unsigned i = 0; i < SLOTS; ++i) {
      const char *k = (const char *)p_atomic_read(&keys[i]);
      if (k == NULL) {
         k = (const char *)p_atomic_cmpxchg_ptr(&keys[i], (const char *)NULL, where);
         if (k == NULL)
            return &counts[i][kind];
      }
      if (k == where)
         return &counts[i][kind];
   }
   return &counts[SLOTS][kind];
}

int
pan_wddm_kmod_video_core_cpu_wait(struct pan_kmod_dev *dev,
                                  const struct pan_wddm_fence *fence,
                                  uint64_t point,
                                  const struct pan_wddm_kmod_video_core_log *log,
                                  const char *where)
{
   if (point == 0u)
      return 0;
   const char *w = where ? where : "cpu-wait";
   const uint64_t current = fence ? pan_wddm_fence_read(fence) : 0u;
   if (point == (uint64_t)UINT64_MAX || current == (uint64_t)UINT64_MAX) {
      core_lost_report(log, current, 0u, w);
      return -ENODEV;
   }
   if (current >= point)
      return 0;
   if (!dev || !fence) {
      if (core_log_slot(log, cpu_wait_log_counter(w, CPU_WAIT_LOG_REFUSED))) {
         core_log(log, "video: CPU wait refused (object=fence field=%s value=%llu "
                  "dev=%p fence=%p where=%s)\n", dev ? "fence" : "kmod_dev",
                  (unsigned long long)point, (void *)dev, (const void *)fence, w);
      }
      return -EINVAL;
   }

   /* 分段等（见头文件本函数前的说明）一段等满回 -ETIMEDOUT 只表示这一段到了，
    * 接着等下一段，语义仍是不设上限。每段的截止时刻按发起这一段时的时钟往后
    * 推一段，保证在将来；已等时长按进入等待时的时钟算。日志行里 field 写调用点，
    * handle 写栅栏句柄，与"failed"一行同一口径。 */
   const uint64_t t0 = os_time_get_nano();
   const uint64_t segment_ns =
      (uint64_t)PAN_WDDM_VIDEO_CORE_CPU_WAIT_SEGMENT_MS * 1000000ull;
   uint32_t segments = 0u;
   int r;

   core_log_verbose(log, "video: CPU wait begin (object=fence field=%s "
                    "handle=0x%X value=%llu current=%llu)\n", w,
                    (unsigned)fence->handle, (unsigned long long)point,
                    (unsigned long long)current);
   for (;;) {
      r = pan_wddm_kmod_video_wait_fence(dev, fence, point,
                                         os_time_get_nano() + segment_ns);
      if (r != -ETIMEDOUT)
         break;
      segments++;
      if (pan_wddm_kmod_video_core_wait_log_due(segments)) {
         core_log(log, "video: CPU wait still pending (object=fence field=%s "
                  "handle=0x%X value=%llu current=%llu segment=%u "
                  "waited_ms=%llu)\n", w, (unsigned)fence->handle,
                  (unsigned long long)point,
                  (unsigned long long)pan_wddm_fence_read(fence),
                  (unsigned)segments,
                  (unsigned long long)((os_time_get_nano() - t0) / 1000000ull));
      }
   }
   if (r == 0) {
      if (segments != 0u) {
         core_log(log, "video: CPU wait reached (object=fence field=%s "
                  "handle=0x%X value=%llu current=%llu segments=%u "
                  "waited_ms=%llu)\n", w, (unsigned)fence->handle,
                  (unsigned long long)point,
                  (unsigned long long)pan_wddm_fence_read(fence),
                  (unsigned)segments,
                  (unsigned long long)((os_time_get_nano() - t0) / 1000000ull));
      }
      return 0;
   }
   if (r == -ENODEV) {
      core_lost_report(log, pan_wddm_fence_read(fence), 0u, w);
      return -ENODEV;
   }
   if (core_log_slot(log, cpu_wait_log_counter(w, CPU_WAIT_LOG_FAILED))) {
      core_log(log, "video: CPU wait failed (object=fence field=%s value=%llu "
               "current=%llu ret=%d)\n", w, (unsigned long long)point,
               (unsigned long long)current, r);
   }
   return r;
}

#endif /* PAN_WDDM */
