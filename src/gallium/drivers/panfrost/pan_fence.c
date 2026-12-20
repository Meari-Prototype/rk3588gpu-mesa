/*
 * Copyright (c) 2022 Amazon.com, Inc. or its affiliates.
 * Copyright (C) 2008 VMware, Inc.
 * Copyright (C) 2014 Broadcom
 * Copyright (C) 2018 Alyssa Rosenzweig
 * Copyright (C) 2019 Collabora, Ltd.
 * Copyright (C) 2012 Rob Clark <robclark@freedesktop.org>
 * SPDX-License-Identifier: MIT
 */

#include "pan_fence.h"
#include "pan_fence_wait.h"
#include "pan_context.h"
#include "pan_screen.h"
#include "pan_sync_account.h"

#include "util/os_time.h"
#include "util/u_inlines.h"

#ifdef _WIN32
#include <errno.h>   /* fence_finish 的 -ENODEV 判定 */
#include "lib/kmod/pan_wddm_kmod.h"   /* 设备已移除的标志 */

void
panfrost_fence_holder_ref(struct panfrost_fence_holder *holder)
{
   if (holder)
      p_atomic_inc(&holder->refs);
}

/* 建本上下文的提交栅栏（初值 0）。失败返回 NULL 并写原因（原语内已写回码） */
struct panfrost_fence_holder *
panfrost_fence_holder_create(struct panfrost_device *dev)
{
   struct panfrost_fence_holder *holder = calloc(1, sizeof(*holder));

   if (!holder) {
      mesa_loge("panfrost: submit fence holder out of memory");
      return NULL;
   }

   holder->dev = dev;
   holder->refs = 1;
   if (pan_wddm_fence_create(dev->kmod.dev, 0, &holder->fence)) {
      free(holder);
      return NULL;
   }

   return holder;
}

/* 最后一个引用释放时才销毁同步对象。上下文销毁后仍有快照活着是合法用法
 * （rusticl 的队列工作线程/信号线程、D3D 的延迟等待），所以不能随上下文 Destroy */
void
panfrost_fence_holder_unref(struct panfrost_fence_holder *holder)
{
   if (!holder)
      return;

   if (p_atomic_dec_return(&holder->refs) != 0)
      return;

   if (holder->fence.handle)
      pan_wddm_fence_destroy(holder->dev->kmod.dev, &holder->fence);
   free(holder);
}

/* 快照不再有任何引用：按归属放掉同步对象（pan_fence_life.h），再 free。引用归零与
 * 导入被拒两条路径共用 */
static void
panfrost_fence_free(struct pipe_screen *pscreen, struct pipe_fence_handle *f)
{
   switch (pan_fence_last_ref_action(f->holder != NULL, f->owns_sync,
                                     f->fence.handle)) {
   case PAN_FENCE_LAST_REF_UNREF_HOLDER:
      panfrost_fence_holder_unref(f->holder);
      break;
   case PAN_FENCE_LAST_REF_DESTROY: {
      const int nt = pan_wddm_fence_destroy(pan_device(pscreen)->kmod.dev,
                                            &f->fence);

      if (nt != 0) {
         static uint32_t failed;
         const uint32_t n = p_atomic_inc_return(&failed);

         /* 关失败时句柄保持打开，只损失这一个句柄，不重试 */
         if (n == 1)
            mesa_loge("panfrost: closing the sync object of a semaphore or "
                      "imported fence failed (nt=0x%08x, hSyncObject=%u); the "
                      "handle stays open", (unsigned)nt,
                      (unsigned)f->fence.handle);
         else if (util_is_power_of_two_nonzero(n))
            mesa_loge("panfrost: closing a semaphore sync object failed, %u "
                      "times (same reason, only counted)", n);
      }
      break;
   }
   case PAN_FENCE_LAST_REF_NOTHING:
      break;
   }
   free(f);
}

static void
panfrost_fence_keep_release(void *data, void *fence)
{
   struct pipe_fence_handle *f = fence;

   panfrost_fence_reference(data, &f, NULL);
}

void
panfrost_fence_keep_drop(struct panfrost_context *ctx, bool all)
{
   if (ctx->fence_keep.count == 0)
      return;
   /* 上下文栅栏没有 CPU 映射时读回 0，只有销毁时才放 */
   pan_fence_keep_drop(&ctx->fence_keep, pan_wddm_fence_read(&ctx->fence), all,
                       panfrost_fence_keep_release, ctx->base.screen);
}

void
panfrost_fence_keep_for_context(struct panfrost_context *ctx,
                                struct pipe_fence_handle *fence)
{
   panfrost_fence_keep_drop(ctx, false);

   switch (pan_fence_keep_add(&ctx->fence_keep, fence, ctx->point + 1)) {
   case PAN_FENCE_KEEP_ADDED:
      p_atomic_inc(&fence->reference.count);
      break;
   case PAN_FENCE_KEEP_UPDATED:
      break;
   case PAN_FENCE_KEEP_NOMEM: {
      static uint32_t nomem;
      const uint32_t n = p_atomic_inc_return(&nomem);

      /* 记不下时不能保证关句柄时操作已执行完：这份快照的句柄改为永不关（泄漏一个
       * 句柄），不在操作执行之前关掉 */
      fence->owns_sync = false;
      if (n == 1)
         mesa_loge("panfrost: out of memory recording a queued wait or signal "
                   "(hSyncObject=%u, context point %llu, %u entries); the sync "
                   "object of this fence is never closed",
                   (unsigned)fence->fence.handle,
                   (unsigned long long)ctx->point, ctx->fence_keep.count);
      else if (util_is_power_of_two_nonzero(n))
         mesa_loge("panfrost: out of memory recording a queued wait or signal, "
                   "%u times (same reason, only counted); those sync objects "
                   "are never closed", n);
      break;
   }
   }
}

/* 等待表（pan_server_wait.h）的引用放掉：与保留表同一份写法 */
static void
panfrost_server_wait_release(void *data, void *fence)
{
   struct pipe_fence_handle *f = fence;

   panfrost_fence_reference(data, &f, NULL);
}

void
panfrost_server_wait_prune(struct panfrost_context *ctx,
                           const uint64_t *current, bool *saturated)
{
   pan_server_wait_prune(&ctx->server_wait, current, saturated,
                         ctx->server_wait_refs, panfrost_server_wait_release,
                         ctx->base.screen);
}

void
panfrost_server_wait_clear(struct panfrost_context *ctx)
{
   pan_server_wait_reset(&ctx->server_wait, ctx->server_wait_refs,
                         panfrost_server_wait_release, ctx->base.screen);
}

void
panfrost_server_wait_record(struct panfrost_context *ctx,
                            struct pipe_fence_handle *fence, uint64_t point)
{
   switch (pan_server_wait_add(&ctx->server_wait, fence->fence.handle, point)) {
   case PAN_SERVER_WAIT_ADDED:
      p_atomic_inc(&fence->reference.count);
      ctx->server_wait_refs[ctx->server_wait.count - 1] = fence;
      return;
   case PAN_SERVER_WAIT_UPDATED:
      return;
   case PAN_SERVER_WAIT_FULL: {
      /* 表满：只放弃本次一项，不清表。清掉还没到点的项之后，映射入口不再等它们，
       * CPU 读到 GPU 还没写完的数据而且没有记录。步骤：
       *   1. 读各项当前值、移出已到点的项（与 pan_resource.c 映射前同一做法）；
       *   2. 读到 TDR 饱和值 = 设备已丢：写原因，不记本次一项；
       *   3. 有空位：记下本次一项；
       *   4. 仍满：在 CPU 上等任意一项到点（有时限），再回到第 1 步；
       *   5. 等过仍满：写原因，不记本次一项。
       * 判定的次序在 pan_server_wait.h 的 pan_server_wait_full_action。时限取组级
       * 失败补救的同一份（pan_sync_account.h 的 PAN_SYNC_FALLBACK_WAIT_NS）：无限等
       * 会让排了一个永不满足的等待的上下文（-destroyhang 那一类）把命令线程挂住。
       * GPU 等待仍排在上下文上（保留表持着快照），这里不动它。 */
      struct panfrost_device *dev = pan_device(ctx->base.screen);
      uint64_t current[PAN_SERVER_WAIT_CAPACITY];
      uint32_t full_count = 0;
      bool waited = false;
      int ret = 0;

      for (;;) {
         bool saturated = false;

         for (uint32_t i = 0; i < ctx->server_wait.count; i++) {
            const struct pipe_fence_handle *e = ctx->server_wait_refs[i];

            current[i] = pan_wddm_fence_read(&e->fence);
         }
         panfrost_server_wait_prune(ctx, current, &saturated);

         switch (pan_server_wait_full_action(
                    ctx->server_wait.count >= PAN_SERVER_WAIT_CAPACITY,
                    saturated, ret, waited)) {
         case PAN_SERVER_WAIT_FULL_ADD:
            if (waited) {
               static uint32_t logged_waits;
               const uint32_t wn = p_atomic_inc_return(&logged_waits);

               if (wn == 1 || util_is_power_of_two_nonzero(wn))
                  mesa_logi("panfrost: server wait table full (%u point(s)), "
                            "waited on the CPU (ret=%d) until a recorded point "
                            "arrived, then recorded hSyncObject=%u point=%llu "
                            "(wait %u)",
                            full_count, ret, (unsigned)fence->fence.handle,
                            (unsigned long long)point, wn);
            }
            /* 表满时本次的句柄一定不在表里（同一句柄在第 1 步之前就返回 UPDATED），
             * 移出只减少项数，所以这里得到 ADDED */
            if (pan_server_wait_add(&ctx->server_wait, fence->fence.handle,
                                    point) == PAN_SERVER_WAIT_ADDED) {
               p_atomic_inc(&fence->reference.count);
               ctx->server_wait_refs[ctx->server_wait.count - 1] = fence;
            }
            return;
         case PAN_SERVER_WAIT_FULL_WAIT: {
            /* 在 CPU 上等任意一项到点：一项到点就说明服务端的进度在走，移出一项
             * 就有空位。等全部到点会把最慢的一项等成时限，而本次只需要一个位置 */
            struct pan_wddm_fence fences[PAN_SERVER_WAIT_CAPACITY];
            uint64_t values[PAN_SERVER_WAIT_CAPACITY];
            const uint32_t n = ctx->server_wait.count;

            full_count = n;
            for (uint32_t i = 0; i < n; i++) {
               const struct pipe_fence_handle *e = ctx->server_wait_refs[i];

               fences[i] = e->fence;
               values[i] = ctx->server_wait.entries[i].point;
            }
            ret = pan_wddm_fence_wait_from_cpu(
               dev->kmod.dev, n, fences, values, true,
               os_time_get_absolute_timeout(PAN_SYNC_FALLBACK_WAIT_NS));
            waited = true;
            break;
         }
         case PAN_SERVER_WAIT_FULL_DROP_TIMEOUT: {
            static uint32_t logged_timeouts;
            const uint32_t tn = p_atomic_inc_return(&logged_timeouts);

            /* 放弃本次一项：这一项没记下，映射入口不会为它等。表里留下的项照旧等。
             * 原因写项数、本次的句柄与点、等待的返回值 */
            if (tn == 1 || util_is_power_of_two_nonzero(tn))
               mesa_loge("panfrost: server wait not recorded, the table is "
                         "still full after waiting on any recorded point "
                         "(object=server wait table, %u point(s) recorded, "
                         "wait ret=%d, hSyncObject=%u point=%llu) (%u times)",
                         ctx->server_wait.count, ret,
                         (unsigned)fence->fence.handle,
                         (unsigned long long)point, tn);
            return;
         }
         case PAN_SERVER_WAIT_FULL_DROP_LOST: {
            static uint32_t logged_lost;
            const uint32_t ln = p_atomic_inc_return(&logged_lost);

            /* 设备已丢：表里留下的项也等不到了，映射入口读到同一个饱和值按 -ENODEV
             * 失败返回。本次一项同样不记，原因写饱和值与等待的返回值 */
            if (ln == 1 || util_is_power_of_two_nonzero(ln))
               mesa_loge("panfrost: server wait not recorded, the device is "
                         "lost (object=server wait table, %u point(s) recorded,"
                         " saturated=%u, wait ret=%d, hSyncObject=%u point=%llu)"
                         " (%u times)",
                         ctx->server_wait.count, (unsigned)saturated, ret,
                         (unsigned)fence->fence.handle,
                         (unsigned long long)point, ln);
            return;
         }
         }
      }
   }
   }
}
#endif

void
panfrost_fence_reference(struct pipe_screen *pscreen,
                         struct pipe_fence_handle **ptr,
                         struct pipe_fence_handle *fence)
{
#ifdef _WIN32
   /* 快照持栅栏句柄的一个引用（pan_fence.h），引用归零时放掉；普通快照的句柄由 holder 的最后一个引用销毁，信号量与导入的
    * 栅栏的句柄随快照关掉（panfrost_fence_free） */
   struct pipe_fence_handle *old = *ptr;

   if (pipe_reference(&old->reference, &fence->reference))
      panfrost_fence_free(pscreen, old);

   *ptr = fence;
#else
   struct panfrost_device *dev = pan_device(pscreen);
   struct pipe_fence_handle *old = *ptr;

   if (pipe_reference(&old->reference, &fence->reference)) {
      drmSyncobjDestroy(panfrost_device_fd(dev), old->syncobj);
      free(old);
   }

   *ptr = fence;
#endif
}

bool
panfrost_fence_finish(struct pipe_screen *pscreen, struct pipe_context *ctx,
                      struct pipe_fence_handle *fence, uint64_t timeout)
{
#ifdef _WIN32
   /* 等快照点到 point；点 0 = 从未提交，恒满足。timeout 是
    * 相对 ns，先换绝对时间再传；OS_TIMEOUT_INFINITE 原样传 = 无限
    *（原语约定，不像 drmSyncobjWait 那样折成 INT64_MAX）。
    * 判定交给 pan_fence_wait.h 的纯函数。以下三种情况不当完成：
    *  - 建快照时上下文已记提交失败 / 已丢失（fence->error）→ 返回 false；
    *  - -ENODEV（设备丢失、TDR 饱和）：当完成（zink 的做法）会让调用方
    *    读回从未写入的输出；返回 false，复位状态记进上下文；
    *  - CPU 等待返回 0 但栅栏读数没到点也不当完成（等待点可能来自别的上下文
    *    或旧快照）。这种情形在等待那一路再等一轮，不直接返回 false。
    * -ETIMEDOUT → false（原语内已打一行），复位状态走 get_device_reset_status */
   if (fence->signaled)
      return true;

   if (fence->error) {
      if (fence->point != 0)
         mesa_loge("panfrost: fence wait refused: this snapshot was created "
                   "after a failed submit (fence 0x%x point %llu current %llu); "
                   "the caller must not read the result buffers",
                   fence->fence.handle, (unsigned long long)fence->point,
                   (unsigned long long)pan_wddm_fence_read(&fence->fence));
      return false;
   }

   int ret;
   uint64_t cur;

   if (timeout == 0) {
      /* timeout 0 = 只查——纯读 fence 当前值（SEH
       * 直读 CPU VA，不进内核，不建事件）。TDR 饱和值 / 内核已判移除 →
       * -ENODEV，到点 → 0，未到 → -ETIMEDOUT（停设备后栅栏
       * 可能永远不到点，轮询的应用要能从移除标志结束等待）。 */
      cur = pan_wddm_fence_read(&fence->fence);

      ret = cur == PAN_WDDM_FENCE_TDR_VALUE ? -ENODEV
            : cur >= fence->point           ? 0
            : pan_wddm_kmod_dev_is_removed(pan_device(pscreen)->kmod.dev)
                                            ? -ENODEV
                                            : -ETIMEDOUT;
   } else {
      /* 时限只在进入时换一次绝对时间，之后每一轮都用它。等待返回 0 而读数还没到点
       * 时再等一轮（pan_fence_wait.h 的 pan_fence_wait_should_retry）：信号已排进
       * 去，落地只差一点时间，调用方给的是无限等待时更不能回"未完成"。有限时限
       * 已到时不再等，超时是正常结果 */
      const uint64_t abs_timeout = os_time_get_absolute_timeout(timeout);

      for (;;) {
         ret = pan_wddm_fence_wait_from_cpu(pan_device(pscreen)->kmod.dev, 1,
                                            &fence->fence, &fence->point, false,
                                            abs_timeout);
         cur = pan_wddm_fence_read(&fence->fence);

         const struct pan_fence_wait_input round = {
            .fence_error = false,
            .point = fence->point,
            .current = cur,
            .ret = ret,
         };

         if (!pan_fence_wait_should_retry(&round, os_time_get_nano(),
                                          abs_timeout))
            break;
         os_time_sleep(1000);
      }
   }

   /* 只查那一路读过一次读数，等待那一路每轮读完再判：判定用真实读数，
    * 不信 CPU 返回码单独 */
   struct pan_fence_wait_input in = {
      .fence_error = false,
      .point = fence->point,
      .current = cur,
      .ret = ret,
   };
   enum pan_fence_wait_verdict verdict = pan_fence_wait_verdict(&in);

   if (verdict == PAN_FENCE_WAIT_LOST) {
      mesa_loge("panfrost: fence wait reports the device lost (fence 0x%x point "
                "%llu current %llu, wait ret %d); the wait fails and the caller "
                "must not read the result buffers",
                fence->fence.handle, (unsigned long long)fence->point,
                (unsigned long long)cur, ret);
      /* fence_finish 只返回 bool，-ENODEV（TDR 饱和
       * /设备已判丢）否则到不了前端——记进上下文 reset_status（仅当前是
       * NO_RESET 才写，不覆盖 check_state 已记的更高级别），d3d10umd 的检查点
       * 经 get_device_reset_status 轮询看到并上报 D3DDDIERR_DEVICEREMOVED。 */
      if (ctx && pan_context(ctx)->csf.reset_status == PIPE_NO_RESET) {
         pan_context(ctx)->csf.reset_status = PIPE_UNKNOWN_CONTEXT_RESET;
         /* 这一判定只来自内核：等待返回 -ENODEV（内核报过设备移除）或栅栏读到
          * TDR 饱和值，所以来源记成内核侧 */
         pan_context(ctx)->csf.reset_source = "kernel-fence-device-lost";
      }
      fence->error = true;
   }

   fence->signaled = (verdict == PAN_FENCE_WAIT_COMPLETE);
   return fence->signaled;
#else
   struct panfrost_device *dev = pan_device(pscreen);
   int ret;

   if (fence->signaled)
      return true;

   uint64_t abs_timeout = os_time_get_absolute_timeout(timeout);
   if (abs_timeout == OS_TIMEOUT_INFINITE)
      abs_timeout = INT64_MAX;

   ret = drmSyncobjWait(panfrost_device_fd(dev), &fence->syncobj, 1,
                        abs_timeout, DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL, NULL);

   fence->signaled = (ret >= 0);
   return fence->signaled;
#endif
}

int
panfrost_fence_get_fd(struct pipe_screen *screen, struct pipe_fence_handle *f)
{
#ifdef _WIN32
   /* Windows 上 sync_file 无对应物，返回 -1 */
   return -1;
#else
   struct panfrost_device *dev = pan_device(screen);
   int fd = -1;

   drmSyncobjExportSyncFile(panfrost_device_fd(dev), f->syncobj, &fd);
   return fd;
#endif
}

struct pipe_fence_handle *
panfrost_fence_from_fd(struct panfrost_context *ctx, int fd,
                       enum pipe_fd_type type)
{
#ifdef _WIN32
   /* fd 导入无对应物（同上），返回 NULL（调用方 create_fence_fd） */
   return NULL;
#else
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   int ret;

   struct pipe_fence_handle *f = calloc(1, sizeof(*f));
   if (!f)
      return NULL;

   if (type == PIPE_FD_TYPE_NATIVE_SYNC) {
      ret = drmSyncobjCreate(panfrost_device_fd(dev), 0, &f->syncobj);
      if (ret) {
         mesa_loge("create syncobj failed\n");
         goto err_free_fence;
      }

      ret = drmSyncobjImportSyncFile(panfrost_device_fd(dev), f->syncobj, fd);
      if (ret) {
         mesa_loge("import syncfile failed\n");
         goto err_destroy_syncobj;
      }
   } else {
      assert(type == PIPE_FD_TYPE_SYNCOBJ);
      ret = drmSyncobjFDToHandle(panfrost_device_fd(dev), fd, &f->syncobj);
      if (ret) {
         mesa_loge("import syncobj FD failed\n");
         goto err_free_fence;
      }
   }

   pipe_reference_init(&f->reference, 1);

   return f;

err_destroy_syncobj:
   drmSyncobjDestroy(panfrost_device_fd(dev), f->syncobj);
err_free_fence:
   free(f);
   return NULL;
#endif
}

struct pipe_fence_handle *
panfrost_fence_create(struct panfrost_context *ctx)
{
#ifdef _WIN32
   /* flush 出 fence 的主路径——拷上下文
    * fence 当快照，不能返回 NULL（pan_context.c 的 panfrost_flush 不查空） */
   struct pipe_fence_handle *f = calloc(1, sizeof(*f));
   if (!f)
      return NULL;

   f->fence = ctx->fence;
   f->point = ctx->point;
   /* 快照持一个引用：它可能比上下文活得久（pan_fence.h 的 holder 注释） */
   f->holder = ctx->fence_holder;
   panfrost_fence_holder_ref(f->holder);
   /* 上下文的提交已经失败过（或已丢失）时，这一次刷新交出的
    * 快照不代表完成的工作——它的等待点可能还是上一次已到点的值，直接拿去等
    * 会当场"成功"。打上 error，等待一律返回 false，前端据此报错。
    * 这份 error 就是"未上报的失败"的交付：清掉 submit_failed，之后新交出的
    * 快照只代表此后新提交的工作（重建成功也不在 init 里清，见 pan_csf.h） */
   f->error = pan_fence_snapshot_take_failure(&ctx->csf.submit_failed,
                                              ctx->csf.is_init);
   if (f->error) {
      static unsigned n;

      if (f->point != 0 && p_atomic_inc_return(&n) <= 8)
         mesa_loge("panfrost: fence snapshot after a failed submit (group %u, "
                   "point %llu, current %llu, failure %u); waits on it fail",
                   ctx->csf.group_handle, (unsigned long long)f->point,
                   (unsigned long long)pan_wddm_fence_read(&f->fence), n);
   }
   pipe_reference_init(&f->reference, 1);
   return f;
#else
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   int fd = -1, ret;

   /* Snapshot the last rendering out fence. We'd rather have another
    * syncobj instead of a sync file, but this is all we get.
    * (HandleToFD/FDToHandle just gives you another syncobj ID for the
    * same syncobj).
    */
   ret = drmSyncobjExportSyncFile(panfrost_device_fd(dev), ctx->syncobj, &fd);
   if (ret || fd == -1) {
      mesa_loge("export failed\n");
      return NULL;
   }

   struct pipe_fence_handle *f =
      panfrost_fence_from_fd(ctx, fd, PIPE_FD_TYPE_NATIVE_SYNC);

   close(fd);

   return f;
#endif
}

#ifdef _WIN32
/*
 * 跨进程共享的同步对象（OpenCL 信号量一侧的 pipe_fence）。
 *
 * 建出来的是可导出的 monitored fence（pan_wddm_fence_create_shared），二值语义
 * 落在计数值上：sem_next 记"下一次信号要推到的点"，见 pan_fence.h。
 * 导出走 fence_get_win32_handle（NT 句柄），导入走 create_fence_win32。
 * 建失败返回 NULL 并写原因；driver 侧要求这里不冲刷、不等待任何东西（p_screen.h）。
 */
struct pipe_fence_handle *
panfrost_semaphore_create(struct pipe_screen *pscreen)
{
   struct panfrost_device *dev = pan_device(pscreen);
   struct pipe_fence_handle *f = calloc(1, sizeof(*f));
   int ret;

   if (!f) {
      mesa_loge("panfrost: semaphore_create out of memory");
      return NULL;
   }

   ret = pan_wddm_fence_create_shared(dev->kmod.dev, 0, &f->fence);
   if (ret) {
      /* 原因在 kmod （哪一次调用、返回码）；这里补对象与后果 */
      mesa_loge("panfrost: shareable fence create failed (ret=%d), "
                "semaphore not created", ret);
      free(f);
      return NULL;
   }

   f->owns_sync = true;
   f->point = 0;
   f->sem_next = 1;   /* 初值 0 + 1 */
   pipe_reference_init(&f->reference, 1);
   return f;
}

/*
 * 按 NT 句柄导入共享栅栏（D3D11 的 ID3D11Fence::CreateSharedHandle 或另一个
 * CL 进程导出给的那种）。导入的快照不是本进程建的信号量：调用方给了取值时，等待与信号
 * 的点用调用方的取值（fence_server_sync 与 fence_server_signal 的 value）；调用方没给
 * 取值时，按 sem_next 取点，与本进程建的信号量同一份规则（pan_fence_sem.h：信号推到
 * next，等待等 next - 1，next <= 1 时等 next）。sem_next 置成读到的当前值加一
 * （pan_fence.h）。
 *
 * 名字那条路（name != NULL）不收：本模块只报 NT 句柄一种句柄类型。type 只描述
 * 调用方的意图，四种取值在本后端都表示"NT 句柄到 monitored fence"。
 *
 * *pfence 非空时是要放掉的旧快照（p_screen.h）：先放掉它，失败时 *pfence 为空。
 * 成功时交出的快照只有一个引用，归调用方。
 */
void
panfrost_create_fence_win32(struct pipe_screen *pscreen,
                            struct pipe_fence_handle **pfence, void *handle,
                            const void *name, enum pipe_fd_type type)
{
   struct panfrost_device *dev = pan_device(pscreen);
   struct pipe_fence_handle *f;
   int ret;

   panfrost_fence_reference(pscreen, pfence, NULL);

   if (name != NULL) {
      mesa_loge("panfrost: fence import refused, named share handles are not "
                "supported (name=%p)", name);
      return;
   }
   if (handle == NULL) {
      mesa_loge("panfrost: fence import refused, handle is NULL (type=%d)",
                (int)type);
      return;
   }

   f = calloc(1, sizeof(*f));
   if (!f) {
      mesa_loge("panfrost: fence import out of memory (handle=%p, type=%d)",
                handle, (int)type);
      return;
   }

   ret = pan_wddm_fence_open_shared(dev->kmod.dev, handle, &f->fence);
   if (ret) {
      mesa_loge("panfrost: fence open failed (handle=%p, type=%d, ret=%d)",
                handle, (int)type, ret);
      free(f);
      return;
   }

   /* 本地句柄是这次打开的，只属于这份快照 */
   f->owns_sync = true;
   f->point = 0;
   /* 读到 TDR 饱和值 UINT64_MAX 时 +1 回绕成 0，信号量会静默降级成永不满足：
    * 写一行原因后拒绝导入（不交出 fence，关掉已打开的本地句柄），调用方退回无
    * 信号量路径 */
   const uint64_t cur = pan_wddm_fence_read(&f->fence);

   if (cur == PAN_WDDM_FENCE_TDR_VALUE) {
      mesa_loge("panfrost: fence import refused, fence reads TDR saturation "
                "(handle=%u value=0x%llx)", (unsigned)f->fence.handle,
                (unsigned long long)cur);
      panfrost_fence_free(pscreen, f);
      return;
   }
   f->sem_next = cur + 1;
   pipe_reference_init(&f->reference, 1);
   *pfence = f;
}

/*
 * 导出一个可共享栅栏的 NT 句柄。句柄归调用方，用完 CloseHandle。
 * fence_value 给"下一次信号将推到的点"，即本进程这一次的计数；按句柄导入的一方不照它
 * 取点：导入的快照按自己读到的当前值置 sem_next，调用方给了取值时用取值，没给时按
 * sem_next 取点（pan_fence_sem.h 文件头注）。
 * 不是信号量（普通提交快照，建时没带 NtSecuritySharing）时拒绝并写原因。
 */
void *
panfrost_fence_get_win32_handle(struct pipe_screen *pscreen,
                                struct pipe_fence_handle *fence,
                                uint64_t *fence_value)
{
   struct panfrost_device *dev = pan_device(pscreen);
   void *handle = NULL;

   if (fence == NULL) {
      mesa_loge("panfrost: fence export refused, fence is NULL");
      return NULL;
   }
   if (fence->sem_next == 0) {
      mesa_loge("panfrost: fence export refused, not a shareable semaphore "
                "(handle=%u point=%llu)", (unsigned)fence->fence.handle,
                (unsigned long long)fence->point);
      return NULL;
   }
   if (pan_wddm_fence_export_nt_handle(dev->kmod.dev, &fence->fence,
                                       &handle)) {
      mesa_loge("panfrost: fence export failed (hSyncObject=%u)",
                (unsigned)fence->fence.handle);
      return NULL;
   }

   if (fence_value != NULL)
      *fence_value = fence->sem_next;
   return handle;
}
#endif /* _WIN32 */

