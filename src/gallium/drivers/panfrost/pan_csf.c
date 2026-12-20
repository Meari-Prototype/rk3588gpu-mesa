/*
 * Copyright (C) 2023 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#include "decode.h"
#include "bifrost/bifrost_compile.h"

#include "drm-uapi/panthor_drm.h"

#include "genxml/cs_builder.h"

#include "gen_macros.h"
#include "pan_cmdstream.h"
#include "pan_context.h"
#include "pan_csf.h"
#include "pan_csf_layers.h"
#include "pan_csf_lost_plan.h"
#include "pan_encoder.h"
#include "pan_fb_preload.h"
#include "pan_fs_coverage.h"
#include "pan_index_range.h"
#include "pan_ir_fbd.h"
#include "pan_job.h"
#include "pan_precomp.h"
#include "pan_so_stats.h"
#include "pan_tess.h"
#include "pan_tess_chain.h"
#include "pan_tess_cull.h"
#include "pan_tess_plan.h"
#include "pan_viewport_array.h"
#include "util/log.h"

/* 细分器内核派发段（panfrost_tess_launch_*）的限频计数用；下面 _WIN32 块里的另一份
 * 是重建失败的故障注入（PAN_WDDM_TEST_FAIL_REINIT）用的，重复包含无害 */
#include "util/u_atomic.h"

#ifdef _WIN32
/* 组 / tiler heap 的建毁与组状态走 WDDM 后端（pan_wddm_kmod.h 的提交层一节）。
 * 提交路径也接 WDDM——GROUP_SUBMIT 走下方包装，等待/信号走上下文级
 * Wait/SignalFromGpu（GPU 等 → 提交 → GPU 信号；GPU 等只走 VidSch 层）。
 * ctx fence 等待走 panfrost_wait_context_fence；cleanup 的 -ENODEV 判定要 errno。 */
#include <errno.h>
#include "util/os_time.h"   /* OS_TIMEOUT_INFINITE（原语的"无限"） */
#include "util/u_atomic.h"  /* 故障注入只触发一次 */
#include "util/u_debug.h"   /* debug_get_option */
#include "lib/kmod/pan_wddm_kmod.h"
/* 提交之后两次 GPU 信号各种成败下的记账 */
#include "pan_sync_account.h"
#endif

#if PAN_ARCH < 10
#error "CSF helpers are only used for gen >= 10"
#endif

#ifdef _WIN32
/*
 * 组 / tiler heap 的 static 小包装。所有调用点（含错误路径）
 * 只经这组函数，不直调 pan_wddm_kmod_*；以后要加宽组句柄
 *（映射表 / 宽接口）时只改这里。句柄照现有 API 用 uint32_t。
 * 返回码照 WDDM 约定：0 = 成功，负值 = -errno 或 -1（pan_wddm_kmod.h 提交层一节的返回值约定）。
 */
static int
csf_wddm_group_create(struct panfrost_device *dev,
                      const struct pan_wddm_group_params *params,
                      uint32_t *group_handle)
{
   return pan_wddm_kmod_group_create(dev->kmod.dev, params, group_handle);
}

/* 组号 0 = 没有组（组级失败已经销毁，或重建失败已清零），不再销毁 */
static void
csf_wddm_group_destroy(struct panfrost_device *dev, uint32_t group_handle)
{
   if (group_handle == 0)
      return;
   pan_wddm_kmod_group_destroy(dev->kmod.dev, group_handle);
}

static int
csf_wddm_group_get_state(struct panfrost_device *dev, uint32_t group_handle,
                         uint32_t *state, uint32_t *fatal_queues)
{
   return pan_wddm_kmod_group_get_state(dev->kmod.dev, group_handle, state,
                                        fatal_queues);
}

/* GROUP_SUBMIT——qsubmit 数组换成 pan_wddm_queue_stream（syncs 无
 * 对应：等待/信号走上下文级 Wait/SignalFromGpu；latest_flush 传 0，由内核驱动
 * 在收下提交时读 LATEST_FLUSH 寄存器代取） */
static int
csf_wddm_group_submit(struct panfrost_device *dev, uint32_t group_handle,
                      uint32_t qsubmit_count,
                      const struct drm_panthor_queue_submit *qsubmits,
                      const uint32_t *primaries, uint32_t primary_count)
{
   struct pan_wddm_queue_stream streams[PAN_WDDM_MAX_GROUP_QUEUES];

   assert(qsubmit_count <= PAN_WDDM_MAX_GROUP_QUEUES);
   for (uint32_t i = 0; i < qsubmit_count; i++) {
      streams[i] = (struct pan_wddm_queue_stream){
         .queue_index = qsubmits[i].queue_index,
         .stream_addr = qsubmits[i].stream_addr,
         .stream_size = qsubmits[i].stream_size,
      };
   }

   return pan_wddm_kmod_group_submit_primaries(dev->kmod.dev, group_handle,
                                               qsubmit_count, streams, NULL,
                                               primaries, primary_count);
}

static void csf_log_submit_failure(const struct panfrost_context *ctx,
                                   const char *what, int ret);

/* 同一原因的失败行只写第一次，之后计数，次数到 2 的幂时写一行累计次数。返回真时
 * 调用方写这一次的全行 */
static bool
csf_log_first(uint32_t *count, const char *what)
{
   const uint32_t n = p_atomic_inc_return(count);

   if (n == 1)
      return true;
   if (util_is_power_of_two_nonzero(n))
      mesa_loge("panfrost: %s, %u times (same reason, only counted)", what, n);
   return false;
}

/* VM 信号失败、上下文信号成功之后的补救：CPU 等上下文栅栏到本批的上下文点（它的信号
 * 排在本批之后，只由本上下文的组推进，到点说明本批已执行完），再把 VM 栅栏推到本批的
 * VM 点。等待走 panfrost_wait_context_submitted（只看栅栏读数，不看失败标记），时限
 * PAN_SYNC_FALLBACK_WAIT_NS；返回等待的返回值，超时由调用方按组级失败处理。设备已丢时
 * 不推：饱和值已经让等待方放行。在 VM 锁之外调，等待期间别的上下文仍然提交 */
static int
csf_signal_fallback(struct panfrost_context *ctx,
                    const struct pan_wddm_fence *vm_fence, uint64_t vm_point)
{
   static uint32_t waited, failed;
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   int wait_ret, ret = 0;

   if (csf_log_first(&waited, "submit signal fallback waits on the CPU"))
      mesa_loge("panfrost: VM fence GPU signal refused after a successful "
                "submit (group %u); waiting on the CPU for context fence 0x%x "
                "point %llu (at most %llu ms), then pushing VM fence 0x%x to "
                "%llu",
                ctx->csf.group_handle, ctx->fence.handle,
                (unsigned long long)ctx->point,
                (unsigned long long)(PAN_SYNC_FALLBACK_WAIT_NS / 1000000),
                vm_fence->handle, (unsigned long long)vm_point);

   wait_ret = panfrost_wait_context_submitted(
      ctx, os_time_get_absolute_timeout(PAN_SYNC_FALLBACK_WAIT_NS));
   if (wait_ret == 0 && pan_wddm_fence_read(vm_fence) < vm_point)
      ret = pan_wddm_fence_signal_from_cpu(dev->kmod.dev, vm_fence, vm_point);
   if ((wait_ret || ret) &&
       csf_log_first(&failed, "submit signal fallback failed"))
      mesa_loge("panfrost: VM fence CPU fallback failed (wait ret=%d, push "
                "ret=%d, group %u, context fence 0x%x point %llu value %llu, "
                "VM fence 0x%x point %llu value %llu); a wait timeout stops "
                "the group, a lost device ends the waits by saturation",
                wait_ret, ret, ctx->csf.group_handle, ctx->fence.handle,
                (unsigned long long)ctx->point,
                (unsigned long long)pan_wddm_fence_read(&ctx->fence),
                vm_fence->handle, (unsigned long long)vm_point,
                (unsigned long long)pan_wddm_fence_read(vm_fence));
   return wait_ret;
}

/* 提交后的收尾——GPU 信号（先提交后信号）、unlock
 * 记点、上下文 fence 写新点（= Linux 的 Transfer / init 批 signal op）。noop 跳过。
 * 调用方持 VM 同步锁进来（取点之后一直持着），本函数在两次信号排进之后按记账
 * 结果解锁：同一 VM 上别的上下文在这之前取不到点，拿到的点也不会小于已排进的
 * VM 信号值（照 Linux 分支：提交与信号都在锁内，unlock 写本批的信号点）。
 * 信号发两处、点也分两条：
 *  - VM 时间线（vm_fence，点 vm_sync_signal_point）：BO 驻留的同步点，
 *    csf_attach_sync_points 挂在它上面；
 *  - 本上下文 fence（ctx->fence，点 ctx->point + 1）：本上下文等待用的是它。
 *    不能借 VM 时间线的点——同进程每个 cl 命令队列一个上下文，值大的组先执行
 *    就会把值小的等待"推"到点（pan_context.h 的 barrier_fence 同一条理由）。
 * 作业交出之后，不论信号成败都按已提交记账（pan_sync_account.h 的
 * pan_submit_account）：*acc 告诉调用方本批是否挂点、VM 点与上下文点记到哪里。两次
 * 信号都发（VM 信号失败时上下文信号照发，它是本批唯一确切的完成标志）；只有 VM 信号
 * 失败时 CPU 等上下文点（有时限）再补推 VM 栅栏，上下文信号失败或等待超时时按组级失败
 * 处理（panfrost_context_fail_group：先停组，再推两条栅栏），返回时 acc->fallback 为
 * PAN_SUBMIT_FALLBACK_STOP_GROUP、组号已清零，调用方挂完点后重建或按建上下文失败收尾。
 * 返回值：0 = 提交与两次信号都成功；否则是提交或信号的失败码，上下文已记失败 */
static int
csf_wddm_submit_finish(struct panfrost_context *ctx, int submit_ret,
                       const struct pan_wddm_fence *vm_fence,
                       uint64_t vm_sync_cur_point,
                       uint64_t vm_sync_signal_point,
                       struct pan_submit_account *acc)
{
   static uint32_t vm_refused, ctx_refused;
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   const uint64_t ctx_point = ctx->point + 1;
   int vm_ret = 0, ctx_ret = 0;

   if (!submit_ret && !ctx->is_noop) {
      vm_ret = pan_wddm_fence_signal_from_gpu(dev->kmod.dev,
                                              ctx->csf.group_handle, vm_fence,
                                              vm_sync_signal_point);
      if (vm_ret && csf_log_first(&vm_refused, "VM fence GPU signal refused"))
         mesa_loge("panfrost: VM fence GPU signal refused after a successful "
                   "submit (ret=%d, group %u, fence 0x%x point %llu value "
                   "%llu); the context fence signal is still sent",
                   vm_ret, ctx->csf.group_handle, vm_fence->handle,
                   (unsigned long long)vm_sync_signal_point,
                   (unsigned long long)pan_wddm_fence_read(vm_fence));

      /* VM 信号失败时上下文信号照发：它是本批唯一确切的完成标志 */
      ctx_ret = pan_wddm_fence_signal_from_gpu(dev->kmod.dev,
                                               ctx->csf.group_handle,
                                               &ctx->fence, ctx_point);
      if (pan_submit_retry_ctx_signal(vm_ret, ctx_ret))
         ctx_ret = pan_wddm_fence_signal_from_gpu(dev->kmod.dev,
                                                  ctx->csf.group_handle,
                                                  &ctx->fence, ctx_point);
      if (ctx_ret &&
          csf_log_first(&ctx_refused, "context fence GPU signal refused"))
         mesa_loge("panfrost: context fence GPU signal refused after a "
                   "successful submit (ret=%d, VM signal ret=%d, group %u, "
                   "fence 0x%x point %llu value %llu); the batch is accounted "
                   "as submitted and the group is stopped",
                   ctx_ret, vm_ret, ctx->csf.group_handle, ctx->fence.handle,
                   (unsigned long long)ctx_point,
                   (unsigned long long)pan_wddm_fence_read(&ctx->fence));
   }

   *acc = pan_submit_account(ctx->is_noop, submit_ret, vm_ret, ctx_ret,
                             vm_sync_cur_point, ctx->point);
   /* 两次信号已排进（或确定不发）：解锁并写下一批的起点。作业交出时是本批的信号点
    * （VM 信号被拒也一样，下面的 CPU 补推会推到它），没交出时是原点 */
   panthor_kmod_vm_sync_unlock(dev->kmod.vm, acc->vm_unlock_point);
   ctx->point = acc->ctx_point;

   if (acc->fallback == PAN_SUBMIT_FALLBACK_VM_AFTER_CTX)
      *acc = pan_submit_after_ctx_wait(
         *acc, csf_signal_fallback(ctx, vm_fence, vm_sync_signal_point));
   /* 没有确切的完成标志（上下文信号没排进），或等它超时：先停组，再推上下文栅栏与
    * VM 栅栏。重建由调用方在为本批的 BO 挂完点之后做 */
   if (acc->fallback == PAN_SUBMIT_FALLBACK_STOP_GROUP)
      panfrost_context_fail_group(ctx, "submit signal failed, group stopped",
                                  vm_fence, vm_sync_signal_point);

   if (acc->note_failed) {
      /* 让本上下文随后交出的快照带 error：结果不可信，事件报失败 */
      const int ret = submit_ret ? submit_ret : ctx_ret ? ctx_ret : vm_ret;

      csf_log_submit_failure(ctx, "submit finish", ret);
      return ret;
   }
   return submit_ret;
}

static int
csf_wddm_tiler_heap_create(struct panfrost_device *dev,
                           const struct pan_wddm_tiler_heap_params *params,
                           struct pan_wddm_tiler_heap_info *info)
{
   return pan_wddm_kmod_tiler_heap_create(dev->kmod.dev, params, info);
}

static int
csf_wddm_tiler_heap_destroy(struct panfrost_device *dev, uint32_t heap_handle)
{
   return pan_wddm_kmod_tiler_heap_destroy(dev->kmod.dev, heap_handle);
}

#ifdef _WIN32
/* 拆上下文时销毁组与 tiler heap 的两步。pan_sync_account.h 的 pan_csf_teardown_run
 * 按次序调它们：先组、后 tiler heap（理由见该文件头的"拆解次序"） */
struct csf_teardown {
   struct panfrost_device *dev;
   uint32_t group_handle;
   uint32_t heap_handle;
};

static void
csf_teardown_destroy_group(void *cookie)
{
   const struct csf_teardown *t = cookie;

   csf_wddm_group_destroy(t->dev, t->group_handle);
}

static void
csf_teardown_destroy_tiler_heap(void *cookie)
{
   const struct csf_teardown *t = cookie;
   int ret = csf_wddm_tiler_heap_destroy(t->dev, t->heap_handle);

   if (ret)
      mesa_logd("csf_wddm_tiler_heap_destroy failed (ret=%d), ignored", ret);
}

static const struct pan_csf_teardown_ops csf_teardown_ops = {
   .destroy_group = csf_teardown_destroy_group,
   .destroy_tiler_heap = csf_teardown_destroy_tiler_heap,
};
#endif

/* 记过提交失败的上下文在拆之前等在途批的上限（纳秒）。组故障而栅栏不再前进时
 * 不至于永远挂住；取值大于 dxgkrnl 缺省的 TDR 判定时间（TdrDelay 2 秒），让 TDR
 * 来得及把栅栏置成饱和值 [网页: https://learn.microsoft.com/windows-hardware/drivers/display/tdr-registry-keys] */
#define CSF_CLEANUP_FAILED_WAIT_NS (5ull * 1000 * 1000 * 1000)

/* 上下文是否已丢失：重建（panfrost_context_reinit）失败之后为真。
 * 拆上下文（csf_cleanup_context）置 is_init 为假；重建失败时 csf_init_context 的失败
 * 路径不再置真，is_init 保持假，作为"已丢失"标记。拆上下文与建上下文的失败路径都经
 * csf_release_context_objects 放掉 BO（heap.desc_bo、tmp_geom_bo、OOM 处理程序的
 * cs_bo 与 save_bo）并把指针与组、tiler heap 句柄清零。
 * 建批与交批入口（csf_init_batch、csf_prepare_tiler、csf_emit_draw_state、
 * csf_submit_batch）据此早退：不读已释放的 BO，不向已销毁的组提交，不断言。设备
 * 丢失由前端的检查点上报（调用方在重建之前已置 reset_status），这里不另报。
 * 正常路径 is_init 恒为真（初建失败走 panfrost_context_create 的销毁路径），只有
 * 同一线程在拆与重建之间短暂为假。 */
static bool
csf_ctx_is_lost(const struct panfrost_context *ctx)
{
   return !ctx->csf.is_init;
}

/* 故障注入的触发点。开发板正常流程进不了重建：重建只在"提交失败 + 查组状态的
 * Escape 成功且报 FATAL_FAULT / TIMEDOUT"时发生；TDR 与页错误之后 dxgkrnl
 * 已判设备移除，查组状态的 Escape 失败，走 UNKNOWN 早退。所以开关
 * PAN_WDDM_TEST_FAIL_REINIT 为 1 或 2 时，进程内第一次提交成功之后按真实的
 * 提交失败走一遍：经 panfrost_context_note_failed_submit 记失败（与
 * csf_log_submit_failure 同一入口），置 GUILTY，再重建。取值 1 另让重建按失败
 * 处理（panfrost_context_reinit），复现"上下文丢失"；取值 2 的重建仍然进行，
 * 复现"提交失败之后重建成功"。环境变量只读一次（缓存）。 */
static bool
csf_test_fail_reinit_fire(void)
{
   static int armed = -1;   /* -1 = 未读（并发首读结果相同，无害） */
   static uint32_t fired;

   if (armed < 0) {
      const char *v = debug_get_option("PAN_WDDM_TEST_FAIL_REINIT", NULL);
      armed = v && (v[0] == '1' || v[0] == '2') && v[1] == '\0';
   }
   return armed && p_atomic_cmpxchg(&fired, 0u, 1u) == 0u;
}

/* 提交失败的取证行。写出对象与取值——组号、上下文等待点、这条 fence 的当前
 * 值、失败的调用或返回值。按原因分别记：每种原因第一次写全一行，之后只计数，
 * 每 64 次再写一行短行（process.md 第 4 节的"同一原因只写第一次"）。原因串是
 * 编译期字面量，按指针区分即可。
 *
 * 多个上下文会并发提交失败：查表与占格在 submit_fail_lock 之内，否则两处插入
 * 可能选中同一格，互相覆盖对方的首次全行，计数行也会归到别的原因。表满（8 种
 * 原因）后不动已有的格，已有的首次行与计数行保持；多出的原因另计，首次仍写全
 * 一行。只用于日志，失败标记照旧在末尾交付 */
static void
csf_log_submit_failure(const struct panfrost_context *ctx, const char *what,
                       int ret)
{
   static simple_mtx_t submit_fail_lock = SIMPLE_MTX_INITIALIZER;
   static struct {
      const char *what;
      uint32_t count;
   } seen[8];
   static uint32_t reasons;
   static uint32_t untracked;
   uint32_t i;

   simple_mtx_lock(&submit_fail_lock);
   for (i = 0; i < reasons; i++) {
      if (seen[i].what == what)
         break;
   }
   if (i == reasons) {
      if (reasons < ARRAY_SIZE(seen)) {
         seen[reasons].what = what;
         seen[reasons].count = 0;
         reasons = i + 1;
      } else {
         i = ARRAY_SIZE(seen);   /* 表满：不占格，下面的 untracked 单独计数 */
      }
   }
   simple_mtx_unlock(&submit_fail_lock);

   if (i == ARRAY_SIZE(seen)) {
      const uint32_t nth = p_atomic_inc_return(&untracked);

      if (nth == 1) {
         mesa_loge("panfrost: submit failure: %s (ret=%d), group %u, context "
                   "point %llu, fence value %llu; reason table full (8 "
                   "entries), further untracked reasons only counted",
                   what, ret, ctx->csf.group_handle,
                   (unsigned long long)ctx->point,
                   (unsigned long long)pan_wddm_fence_read(&ctx->fence));
      } else if ((nth % 64) == 0) {
         mesa_loge("panfrost: submit failure: reason table full, %u failures "
                   "from untracked reasons (only counted)", nth);
      }
   } else {
      const uint32_t nth = p_atomic_inc_return(&seen[i].count);

      if (nth == 1) {
         mesa_loge("panfrost: submit failure: %s (ret=%d), group %u, context "
                   "point %llu, fence value %llu",
                   what, ret, ctx->csf.group_handle,
                   (unsigned long long)ctx->point,
                   (unsigned long long)pan_wddm_fence_read(&ctx->fence));
      } else if ((nth % 64) == 0) {
         mesa_loge("panfrost: submit failure: %s, total %u (same reason, only "
                   "counted)", what, nth);
      }
   }
   /* 记进上下文：之后建的 fence 带 error 标记，等待返回 false 而不是"成功" */
   panfrost_context_note_failed_submit((struct panfrost_context *)ctx, what);
}

/* 逐批日志（`RK_UMD_BATCHLOG=1`，缺省关）。
 *
 * KMD 的作业超时恢复只写 "fence submitted N completed N-1" 和这条提交的 CS
 * 字节数（sched: ... stream X+size）。本文件把同一批的组号、CS 字节数、绘制数、
 * 帧缓冲尺寸 / 绘制范围以及提交前的 GPU 等待点写进本进程日志。开发板按
 * "组号 + CS 字节数"对照，就能把停住的作业落到具体一类绘制与等待点上；
 * 多批尺寸相同时再用它与 KMD 行的先后顺序对照。 */
static bool
csf_batch_log_enabled(void)
{
   static int enabled = -1;

   if (enabled < 0)
      enabled = debug_get_bool_option("RK_UMD_BATCHLOG", false) ? 1 : 0;
   return enabled != 0;
}

static void
csf_log_batch(const struct panfrost_batch *batch, uint32_t cs_size,
              uint64_t ctx_waits, uint64_t paging_wait, uint64_t paging_cur)
{
   const struct pipe_framebuffer_state *fb = &batch->key;
   const struct pipe_resource *rt0 =
      fb->nr_cbufs > 0 ? fb->cbufs[0].texture : NULL;

   mesa_logi("panfrost: batch group %u cs %u B draws %u compute %u fb %ux%u "
             "range [%u,%u) x [%u,%u) rt0 %ux%u context waits %llu paging wait %llu "
             "(paging current %llu)",
             batch->ctx->csf.group_handle, cs_size, batch->draw_count,
             batch->compute_count, batch->fb_size.width, batch->fb_size.height,
             batch->minx, batch->miny, batch->maxx, batch->maxy,
             rt0 ? rt0->width0 : 0, rt0 ? rt0->height0 : 0,
             (unsigned long long)ctx_waits, (unsigned long long)paging_wait,
             (unsigned long long)paging_cur);
}
#endif /* _WIN32 */

/* 本批的一次池分配失败（显存不足）。写原因与对象（批号、层数、字节数），按
 * 提交失败记进上下文，之后建的 fence 带 error；批上的标记让帧缓冲描述符、
 * 片元作业与提交不再碰没有分配出来的内存。同一批只写第一次 */
static void
csf_batch_note_alloc_failure(struct panfrost_batch *batch, const char *what,
                             size_t bytes)
{
   if (!batch->csf.alloc_failure) {
      batch->csf.alloc_failure = what;
      mesa_loge("panfrost: batch %llu: %s allocation failed (%zu bytes, %u "
                "layer(s)); the batch is dropped",
                (unsigned long long)batch->seqnum, what, bytes,
                batch->layer_count);
   }
   panfrost_context_note_failed_submit(batch->ctx, what);
}

/* 本批还能不能继续写描述符与提交：上下文已丢失，或本批有分配失败时不能 */
static bool
csf_batch_unusable(const struct panfrost_batch *batch)
{
#ifdef _WIN32
   if (csf_ctx_is_lost(batch->ctx))
      return true;
#endif
   return batch->csf.alloc_failure != NULL;
}

static struct cs_buffer
csf_alloc_cs_buffer(void *cookie)
{
   assert(cookie && "Self-contained queues can't be extended.");

   struct panfrost_batch *batch = cookie;
   unsigned capacity = 4096;

   struct pan_ptr ptr =
      pan_pool_alloc_aligned(&batch->csf.cs_chunk_pool.base, capacity * 8, 64);

   return (struct cs_buffer){
      .cpu = ptr.cpu,
      .gpu = ptr.gpu,
      .capacity = capacity,
   };
}

/*
 * Register is reserved to pass the batch tiler OOM context
 */
#define TILER_OOM_CTX_REG 76

static enum cs_reg_perm
csf_reg_perm_cb(struct cs_builder *b, unsigned reg)
{
   if (reg == TILER_OOM_CTX_REG)
      return CS_REG_RD;
   return CS_REG_RW;
}

static void
csf_update_tiler_oom_ctx(struct cs_builder *b, uint64_t addr)
{
   reg_perm_cb_t orig_cb;

   if (likely(!b->conf.reg_perm)) {
      cs_move64_to(b, cs_reg64(b, TILER_OOM_CTX_REG), addr);
      return;
   }

   orig_cb = b->conf.reg_perm;
   b->conf.reg_perm = NULL;
   cs_move64_to(b, cs_reg64(b, TILER_OOM_CTX_REG), addr);
   b->conf.reg_perm = orig_cb;
}

#define FIELD_OFFSET(_name) offsetof(struct pan_csf_tiler_oom_ctx, _name)

#define FBD_OFFSET(_pass)                                                      \
   (FIELD_OFFSET(fbds) +                                                       \
    (PAN_INCREMENTAL_RENDERING_##_pass##_PASS * sizeof(struct pan_ptr)) +      \
    offsetof(struct pan_ptr, gpu))

static int
csf_oom_handler_init(struct panfrost_context *ctx)
{
   struct panfrost_bo *cs_bo = NULL, *reg_save_bo = NULL;
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   const struct drm_panthor_csif_info *csif_info =
      panthor_kmod_get_csif_props(dev->kmod.dev);

   cs_bo =
      panfrost_bo_create(dev, 4096, 0, "Temporary CS buffer");
   reg_save_bo =
      panfrost_bo_create(dev, 4096, 0, "reg save bo");

   if (!cs_bo || !reg_save_bo)
      goto fail;

   struct cs_buffer queue = {
      .cpu = cs_bo->ptr.cpu,
      .gpu = cs_bo->ptr.gpu,
      .capacity = panfrost_bo_size(cs_bo) / sizeof(uint64_t),
   };
   struct cs_builder b;
   const struct cs_builder_conf conf = {
      .nr_registers = csif_info->cs_reg_count,
      .nr_kernel_registers = MAX2(csif_info->unpreserved_cs_reg_count, 4),
      .reg_perm = (dev->debug & PAN_DBG_CS) ? csf_reg_perm_cb : NULL,
      .ls_sb_slot = 0,
   };
   cs_builder_init(&b, &conf, queue);

   struct cs_function_ctx handler_ctx = {
      .ctx_reg = cs_reg64(&b, TILER_OOM_CTX_REG),
      .dump_addr_offset = offsetof(struct pan_csf_tiler_oom_ctx, dump_addr),
   };
   struct cs_function handler;

   cs_function_def(&b, &handler, handler_ctx) {
      struct cs_index tiler_oom_ctx = cs_reg64(&b, TILER_OOM_CTX_REG);
      struct cs_index counter = cs_reg32(&b, 47);
      struct cs_index zero = cs_reg64(&b, 48);
      struct cs_index flush_id = cs_reg32(&b, 48);
      struct cs_index tiler_ctx = cs_reg64(&b, 50);
      struct cs_index completed_chunks = cs_reg_tuple(&b, 52, 4);

      struct cs_index loop_counter = cs_reg32(&b, 56);
      struct cs_index fbd_table = cs_reg64(&b, 58);

      /* Ensure that the OTHER endpoint is valid */
#if PAN_ARCH >= 11
      cs_set_state_imm32(&b, MALI_CS_SET_STATE_TYPE_SB_SEL_OTHER, 0);
#else
      cs_set_scoreboard_entry(&b, 0, 0);
#endif

      /* 按是否已经触发增量渲染选用不同的帧缓冲描述符表 */
      cs_load32_to(&b, counter, tiler_oom_ctx, FIELD_OFFSET(counter));
      cs_wait_slot(&b, 0);
      pan_csf_oom_select_fbd_table(&b, tiler_oom_ctx, counter, fbd_table,
                                   FIELD_OFFSET(fbd_table_first),
                                   FIELD_OFFSET(fbd_table_middle));

      cs_load32_to(&b, cs_sr_reg32(&b, FRAGMENT, BBOX_MIN), tiler_oom_ctx,
                   FIELD_OFFSET(bbox_min));
      cs_load32_to(&b, cs_sr_reg32(&b, FRAGMENT, BBOX_MAX), tiler_oom_ctx,
                   FIELD_OFFSET(bbox_max));
      cs_move64_to(&b, cs_sr_reg64(&b, FRAGMENT, TEM_POINTER), 0);
      cs_move32_to(&b, cs_sr_reg32(&b, FRAGMENT, TEM_ROW_STRIDE), 0);
      cs_load32_to(&b, loop_counter, tiler_oom_ctx, FIELD_OFFSET(layer_count));
      cs_wait_slot(&b, 0);

      /* 逐层执行片元作业并等待 */
      pan_csf_oom_run_fragment_per_layer(&b, loop_counter, fbd_table);

      /* Increment counter */
      cs_add32(&b, counter, counter, 1);
      cs_store32(&b, counter, tiler_oom_ctx, FIELD_OFFSET(counter));

      /* 对每个 tiler 描述符结束片元并清理 */
      cs_load64_to(&b, tiler_ctx, tiler_oom_ctx, FIELD_OFFSET(tiler_desc));
      cs_load32_to(&b, loop_counter, tiler_oom_ctx, FIELD_OFFSET(td_count));
      cs_move64_to(&b, zero, 0);
      cs_wait_slot(&b, 0);

      pan_csf_oom_finish_fragment_per_td(&b, loop_counter, tiler_ctx,
                                         completed_chunks, zero);

      /* We need to flush the texture caches so future preloads see the new
       * content. */
      cs_flush_caches(&b, MALI_CS_FLUSH_MODE_NONE, MALI_CS_FLUSH_MODE_NONE,
                      MALI_CS_OTHER_FLUSH_MODE_INVALIDATE, flush_id,
                      cs_defer(0, 0));

      cs_wait_slot(&b, 0);

      cs_select_endpoint_sb(&b, 2);
   }

   assert(cs_is_valid(&b));
   cs_end(&b);
   cs_builder_fini(&b);
   ctx->csf.tiler_oom_handler.cs_bo = cs_bo;
   ctx->csf.tiler_oom_handler.length = handler.length * sizeof(uint64_t);
   ctx->csf.tiler_oom_handler.save_bo = reg_save_bo;

   return 0;

fail:
   if (cs_bo)
      panfrost_bo_unreference(cs_bo);

   if (reg_save_bo)
      panfrost_bo_unreference(reg_save_bo);

   return -1;
}

#undef FBD_OFFSET
#undef FIELD_OFFSET

void
GENX(csf_cleanup_batch)(struct panfrost_batch *batch)
{
   if (batch->csf.cs.builder) {
      cs_builder_fini(batch->csf.cs.builder);
      free(batch->csf.cs.builder);
   }

   /* 分层渲染：第 1 层起的描述符数组是 CPU 侧的表，描述符本身在批内存池里，
    * 随池释放。 */
   free(batch->framebuffers);
   batch->framebuffers = NULL;

   panfrost_pool_cleanup(&batch->csf.cs_chunk_pool);
}

static inline struct pan_ptr
alloc_fbd(struct panfrost_batch *batch)
{
   return pan_pool_alloc_desc_aggregate(
      &batch->pool.base, PAN_DESC(FRAMEBUFFER), PAN_DESC(ZS_CRC_EXTENSION),
      PAN_DESC_ARRAY(MAX2(batch->key.nr_cbufs, 1), RENDER_TARGET));
}

/* 第 layer 层的帧缓冲描述符。层数为 1 时只有 batch->framebuffer，保持不变；
 * 层数大于 1 时第 0 层仍是它，第 1 层起在 framebuffers 里。 */
static struct pan_ptr *
csf_batch_fbd(struct panfrost_batch *batch, unsigned layer)
{
   assert(layer < batch->layer_count);

   return layer == 0 ? &batch->framebuffer : &batch->framebuffers[layer - 1];
}

/* 一个帧缓冲描述符（含 ZS CRC 扩展与渲染目标数组）的字节数。备用描述符按层
 * 连续排，每份都按 64 字节对齐：帧缓冲指针的低 6 位被硬件忽略。 */
static size_t
csf_fbd_size(const struct panfrost_batch *batch)
{
   return pan_size(FRAMEBUFFER) + pan_size(ZS_CRC_EXTENSION) +
          MAX2(batch->key.nr_cbufs, 1) * pan_size(RENDER_TARGET);
}

/* 按层连续排的描述符里第 layer 层那一份。 */
static struct pan_ptr
csf_fbd_at(struct pan_ptr base, unsigned layer, size_t size)
{
   return (struct pan_ptr){
      .cpu = (uint8_t *)base.cpu + layer * size,
      .gpu = base.gpu + layer * size,
   };
}

/* 第 layer 层的 tiler 描述符与层偏移。层数为 1 时是第 0 个描述符、偏移 0，
 * 保持不变。没有绘制（描述符还没分配）时地址留 0。 */
static struct pan_tiler_context
csf_layer_tiler_ctx(const struct panfrost_batch *batch, unsigned layer)
{
   unsigned td = pan_layer_td_index(layer);
   uint64_t base = batch->tiler_ctx.valhall.desc;

   return (struct pan_tiler_context){
      .valhall = {
         .desc = base ? base + td * pan_size(TILER_CONTEXT) : 0,
         .layer_offset = pan_layer_td_first_layer(td),
      },
   };
}

int
GENX(csf_init_batch)(struct panfrost_batch *batch)
{
   struct panfrost_device *dev = pan_device(batch->ctx->base.screen);
#ifdef _WIN32
   /* 上下文已丢失（reinit 失败）不建批；panfrost_get_batch 走
    * 既有失败路（"panfrost_batch_init failed"、返回 NULL），不碰 ctx->csf。
    * 无法创建批 = 这一次绘制/派发没有进任何批次，记进上下文，之后
    * 的等待报错而不是拿上一次的点当场成功 */
   if (csf_ctx_is_lost(batch->ctx)) {
      panfrost_context_note_failed_submit(batch->ctx, "context lost");
      return -1;
   }
#endif

   /* Initialize the CS chunk pool. */
   if (panfrost_pool_init(&batch->csf.cs_chunk_pool, NULL, dev, 0, 32768,
                          "CS chunk pool", false, true)) {
      panfrost_context_note_failed_submit(batch->ctx, "CS chunk pool init");
      return -1;
   }

   /* Allocate and bind the command queue */
   struct cs_buffer queue = csf_alloc_cs_buffer(batch);
   if (!queue.gpu) {
      panfrost_context_note_failed_submit(batch->ctx, "CS chunk alloc");
      return -1;
   }

   const struct drm_panthor_csif_info *csif_info =
      panthor_kmod_get_csif_props(dev->kmod.dev);

   const struct cs_builder_conf conf = {
      .nr_registers = csif_info->cs_reg_count,
      .nr_kernel_registers = MAX2(csif_info->unpreserved_cs_reg_count, 4),
      .alloc_buffer = csf_alloc_cs_buffer,
      .cookie = batch,
      .reg_perm = (dev->debug & PAN_DBG_CS) ? csf_reg_perm_cb : NULL,
      .ls_sb_slot = 0,
   };

   /* Setup the queue builder */
   batch->csf.cs.builder = malloc(sizeof(struct cs_builder));
   if (!batch->csf.cs.builder) {
      csf_batch_note_alloc_failure(batch, "CS builder",
                                   sizeof(struct cs_builder));
      return -1;
   }
   cs_builder_init(batch->csf.cs.builder, &conf, queue);
   cs_req_res(batch->csf.cs.builder,
              CS_COMPUTE_RES | CS_TILER_RES | CS_IDVS_RES | CS_FRAG_RES);

   /* Set up entries */
   struct cs_builder *b = batch->csf.cs.builder;
   cs_select_endpoint_sb(b, 2);

   batch->framebuffer = alloc_fbd(batch);
   if (!batch->framebuffer.gpu) {
      csf_batch_note_alloc_failure(batch, "framebuffer descriptor",
                                   csf_fbd_size(batch));
      return -1;
   }

   /* 分层渲染：第 1 层起每层一个描述符。层数为 1 时这里不分配，描述符与命令流
    * 都保持不变。 */
   if (batch->layer_count > 1) {
      unsigned extra = batch->layer_count - 1;

      batch->framebuffers = calloc(extra, sizeof(*batch->framebuffers));
      if (!batch->framebuffers) {
         csf_batch_note_alloc_failure(batch, "per-layer descriptor table",
                                      extra * sizeof(*batch->framebuffers));
         return -1;
      }

      for (unsigned i = 0; i < extra; i++) {
         batch->framebuffers[i] = alloc_fbd(batch);
         if (!batch->framebuffers[i].gpu) {
            csf_batch_note_alloc_failure(batch, "per-layer framebuffer "
                                         "descriptor", csf_fbd_size(batch));
            return -1;
         }
      }
   }

   batch->tls = pan_pool_alloc_desc(&batch->pool.base, LOCAL_STORAGE);
   if (!batch->tls.cpu) {
      csf_batch_note_alloc_failure(batch, "local storage descriptor",
                                   pan_size(LOCAL_STORAGE));
      return -1;
   }

   return 0;
}

static void
csf_prepare_qsubmit(struct panfrost_context *ctx,
                    struct drm_panthor_queue_submit *submit, uint8_t queue,
                    uint64_t cs_start, uint32_t cs_size,
                    struct drm_panthor_sync_op *syncs, uint32_t sync_count)
{
   struct panfrost_device *dev = pan_device(ctx->base.screen);

   *submit = (struct drm_panthor_queue_submit){
      .queue_index = queue,
      .stream_addr = cs_start,
      .stream_size = cs_size,
      .latest_flush = panthor_kmod_get_flush_id(dev->kmod.dev),
      .syncs = DRM_PANTHOR_OBJ_ARRAY(sync_count, syncs),
   };
}

static void
csf_prepare_gsubmit(struct panfrost_context *ctx,
                    struct drm_panthor_group_submit *gsubmit,
                    struct drm_panthor_queue_submit *qsubmits,
                    uint32_t qsubmit_count)
{
   *gsubmit = (struct drm_panthor_group_submit){
      .group_handle = ctx->csf.group_handle,
      .queue_submits = DRM_PANTHOR_OBJ_ARRAY(qsubmit_count, qsubmits),
   };
}

/* primaries / primary_count：本批写到的可显示分配的句柄（csf_collect_written_primaries），
 * 只在 Windows 下进 WrittenPrimaries；没有时传 NULL、0 */
static int
csf_submit_gsubmit(struct panfrost_context *ctx,
                   struct drm_panthor_group_submit *gsubmit,
                   const uint32_t *primaries, uint32_t primary_count)
{
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   int ret = 0;

   if (!ctx->is_noop) {
#ifdef _WIN32
      /* rk3588gpu-win：返回 WDDM 的 ret，不再翻 errno */
      const struct drm_panthor_queue_submit *qsubmits =
         (void *)(uintptr_t)gsubmit->queue_submits.array;
      return csf_wddm_group_submit(dev, gsubmit->group_handle,
                                   gsubmit->queue_submits.count, qsubmits,
                                   primaries, primary_count);
#else
      (void)primaries;
      (void)primary_count;
      ret = pan_kmod_ioctl(panfrost_device_fd(dev),
                           DRM_IOCTL_PANTHOR_GROUP_SUBMIT, gsubmit);
#endif
   }

   if (ret)
      return errno;

   return 0;
}

static int
csf_emit_batch_end(struct panfrost_batch *batch)
{
   struct panfrost_device *dev = pan_device(batch->ctx->base.screen);
   struct cs_builder *b = batch->csf.cs.builder;

   /* Barrier to let everything finish */
   cs_wait_slots(b, BITFIELD_MASK(8));

   if (dev->debug & PAN_DBG_SYNC) {
      /* Get the CS state */
      batch->csf.cs.state = pan_pool_alloc_aligned(&batch->pool.base, 8, 8);
      if (!batch->csf.cs.state.cpu)
         return -1;

      memset(batch->csf.cs.state.cpu, ~0, 8);
      cs_move64_to(b, cs_reg64(b, 90), batch->csf.cs.state.gpu);
      cs_store_state(b, cs_reg64(b, 90), 0, MALI_CS_STATE_ERROR_STATUS,
                     cs_now());
   }

   /* Flush caches now that we're done (synchronous) */
   struct cs_index flush_id = cs_reg32(b, 74);
   cs_move32_to(b, flush_id, 0);
   cs_flush_caches(b, MALI_CS_FLUSH_MODE_CLEAN, MALI_CS_FLUSH_MODE_CLEAN,
                   MALI_CS_OTHER_FLUSH_MODE_INVALIDATE, flush_id,
                   cs_defer(0, 0));
   cs_wait_slot(b, 0);

   /* Finish the command stream */
   if (cs_is_valid(batch->csf.cs.builder))
      cs_end(batch->csf.cs.builder);

   return 0;
}

static int
#ifdef _WIN32
   /* 提交之前 GPU 一侧的等待集合：批内每块 BO 上别的上下文尚未到点的读写点，按
    * 上下文合并成一项（pan_bo_sync.h）。本上下文自己的访问不等：同一条队列按
    * 提交顺序执行。每块进批次的 BO 同时过一遍"已让出"检查
    * （pan_wddm_kmod_note_offered_ref），让出过的 BO 进了批次时这次提交被拒。
    * waits 的元素是 struct pan_bo_sync_wait_item，各持栅栏持有者的一个引用，
    * 调用方用完放（panfrost_bo_wait_set_release）。 */
csf_submit_collect_wait_ops(struct panfrost_batch *batch,
                            struct util_dynarray *waits)
{
   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_device *dev = pan_device(ctx->base.screen);

   util_dynarray_foreach(&batch->bos, pan_bo_access, ptr) {
      unsigned i = ptr - util_dynarray_element(&batch->bos, pan_bo_access, 0);
      pan_bo_access flags = *ptr;

      if (!flags)
         continue;

      /* Windows 下 batch->bos 按 BO 的槽号索引（pan_device.h） */
      struct panfrost_bo *bo = pan_lookup_bo_by_slot(dev, i);

      pan_wddm_kmod_note_offered_ref(bo->kmod_bo);
      if (!panfrost_bo_collect_gpu_waits(bo, ctx->fence_holder,
                                         flags & PAN_BO_ACCESS_WRITE, waits))
         return -ENOMEM;
   }
   return 0;
}

/* 本批写到的可显示分配（翻页模型交换链的后备缓冲与主表面，前端建资源时按
 * MISC_DISPLAYABLE_SURFACE 标过）的句柄，写进 handles（至多
 * PAN_WDDM_MAX_WRITTEN_PRIMARIES 项），返回个数。提交把它们填进
 * WrittenPrimaries：GPU 虚拟地址的提交不带分配列表，系统靠这张小表让写入排在
 * dwm 合成或翻页用完这块缓冲之后；D3D11 由用户态驱动填
 * [SDK: um/d3dumddi.h 的 D3DDDICB_SUBMITCOMMAND.WrittenPrimaries]。没填时应用往
 * 后备缓冲的拷贝可以越过 dwm 对同一张缓冲的读（开发板 ETW：
 * vkswap 的 D3D11 上下文 900 帧没有一个等待包）。超过上限的部分不填，原因行
 * 首次写、之后计数。 */
static uint32_t
csf_collect_written_primaries(struct panfrost_batch *batch, uint32_t *handles)
{
   struct panfrost_device *dev = pan_device(batch->ctx->base.screen);
   static uint32_t over_log, first_log;
   uint32_t n = 0, over = 0;

   util_dynarray_foreach(&batch->bos, pan_bo_access, ptr) {
      if (!(*ptr & PAN_BO_ACCESS_WRITE))
         continue;

      unsigned i = ptr - util_dynarray_element(&batch->bos, pan_bo_access, 0);
      struct panfrost_bo *bo = pan_lookup_bo_by_slot(dev, i);
      const uint32_t h = pan_wddm_kmod_bo_written_primary(bo->kmod_bo);

      if (h == 0)
         continue;
      if (n < PAN_WDDM_MAX_WRITTEN_PRIMARIES)
         handles[n++] = h;
      else
         over++;
   }

   if (over != 0 && csf_log_first(&over_log, "a batch writes more displayable "
                                  "allocations than WrittenPrimaries holds")) {
      mesa_loge("panfrost: a batch writes %u displayable allocations, %u more "
                "than WrittenPrimaries holds (D3DDDI_MAX_WRITTEN_PRIMARIES %u); "
                "the rest are not synchronized with the display",
                n + over, over, (unsigned)PAN_WDDM_MAX_WRITTEN_PRIMARIES);
   }
   if (n != 0 && p_atomic_inc_return(&first_log) == 1) {
      mesa_logi("panfrost: a batch writes %u displayable allocation(s) "
                "(first hAllocation=0x%x); they are passed as WrittenPrimaries "
                "so the write waits for the display side (logged once)",
                n, handles[0]);
   }
   return n;
}

/* 本批的实际信号点取得之后（VM 同步锁之内），对批次引用的每块 BO 记一次驻留
 * 引用：只更新记录点、时刻与 LRU 位置，不在驻留名单上或正在逐出的对象只标
 * resident_pending。这里不调内核，也不加对象引用；重新驻留由随后的
 * csf_submit_resolve_resid_refs 落实。
 * 返回 -ENOMEM 表示参数不合法，本批不能提交（原因已写）。 */
static int
csf_submit_record_resid_refs(struct panfrost_batch *batch, uint64_t signal_point)
{
   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_device *dev = pan_device(ctx->base.screen);

   util_dynarray_foreach(&batch->bos, pan_bo_access, ptr) {
      unsigned i = ptr - util_dynarray_element(&batch->bos, pan_bo_access, 0);

      if (!*ptr)
         continue;

      struct panfrost_bo *bo = pan_lookup_bo_by_slot(dev, i);

      if (!pan_wddm_kmod_note_resid_ref(dev->kmod.dev, bo->kmod_bo,
                                        signal_point))
         return -ENOMEM;
   }

   return 0;
}

/* 落实上一段记下的驻留引用：调用时仍持 VM 同步锁（本批的点要到两次信号排进之后
 * 才放出去）。对带 resident_pending 或已逐出的受管 BO 做 MakeResident，分页栅栏值由
 * 回调并进该 BO 所在 VM 的分页点；效果由随后的 pan_wddm_kmod_vm_paging_point 与 GPU
 * 等待覆盖。内核调用在驻留管理的 ops_lock 内、状态锁外。返回 -ENOMEM 表示某块 BO 的
 * 重新驻留失败，本批不能提交（原因已写）。 */
static int
csf_submit_resolve_resid_refs(struct panfrost_batch *batch)
{
   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_device *dev = pan_device(ctx->base.screen);

   util_dynarray_foreach(&batch->bos, pan_bo_access, ptr) {
      unsigned i = ptr - util_dynarray_element(&batch->bos, pan_bo_access, 0);

      if (!*ptr)
         continue;

      struct panfrost_bo *bo = pan_lookup_bo_by_slot(dev, i);

      if (!pan_wddm_kmod_resid_resolve_ref(dev->kmod.dev, bo->kmod_bo))
         return -ENOMEM;
   }

   return 0;
}
#else
csf_submit_collect_wait_ops(struct panfrost_batch *batch,
                            struct util_dynarray *syncops,
                            uint32_t vm_sync_handle)
{
   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   uint64_t vm_sync_wait_point = 0, bo_sync_point;
   uint32_t bo_sync_handle;
   int ret;

   /* We don't wait on BOs attached to the various batch pools, because those
    * are private to the batch, and are guaranteed to be idle at allocation
    * time. We need to iterate over other BOs accessed by the batch though,
    * to add the corresponding wait operations.
    */
   util_dynarray_foreach(&batch->bos, pan_bo_access, ptr) {
      unsigned i = ptr - util_dynarray_element(&batch->bos, pan_bo_access, 0);
      pan_bo_access flags = *ptr;

      if (!flags)
         continue;

      /* Update the BO access flags so that panfrost_bo_wait() knows
       * about all pending accesses.
       * We only keep the READ/WRITE info since this is all the BO
       * wait logic cares about.
       * We also preserve existing flags as this batch might not
       * be the first one to access the BO.
       */
      struct panfrost_bo *bo = pan_lookup_bo(dev, i);

      ret = panthor_kmod_bo_get_sync_point(bo->kmod_bo, &bo_sync_handle,
                                           &bo_sync_point,
                                           !(flags & PAN_BO_ACCESS_WRITE));
      if (ret)
         return ret;

      if (bo_sync_handle == vm_sync_handle) {
         vm_sync_wait_point = MAX2(vm_sync_wait_point, bo_sync_point);
         continue;
      }

      assert(bo_sync_point == 0 || !bo->kmod_bo->exclusive_vm);

      struct drm_panthor_sync_op waitop = {
         .flags =
            DRM_PANTHOR_SYNC_OP_WAIT |
            (bo_sync_point ? DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_TIMELINE_SYNCOBJ
                           : DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_SYNCOBJ),
         .handle = bo_sync_handle,
         .timeline_value = bo_sync_point,
      };

      util_dynarray_append(syncops, waitop);
   }

   if (vm_sync_wait_point > 0) {
      struct drm_panthor_sync_op waitop = {
         .flags = DRM_PANTHOR_SYNC_OP_WAIT |
                  DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_TIMELINE_SYNCOBJ,
         .handle = vm_sync_handle,
         .timeline_value = vm_sync_wait_point,
      };

      util_dynarray_append(syncops, waitop);
   }

   if (ctx->in_sync_fd >= 0) {
      ret = drmSyncobjImportSyncFile(panfrost_device_fd(dev), ctx->in_sync_obj,
                                     ctx->in_sync_fd);
      if (ret)
         return ret;

      struct drm_panthor_sync_op waitop = {
         .flags =
            DRM_PANTHOR_SYNC_OP_WAIT | DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_SYNCOBJ,
         .handle = ctx->in_sync_obj,
      };

      util_dynarray_append(syncops, waitop);

      close(ctx->in_sync_fd);
      ctx->in_sync_fd = -1;
   }

   return 0;
}
#endif

#ifdef _WIN32
/* 提交成功之后给批次用到的每块 BO 记一次访问：本上下文在 ctx->point（刚由
 * csf_wddm_submit_finish 写好的本批完成点）读或写了它（pan_bo_sync.h）。批次池与
 * 命令流块池的 BO 按写记：GPU 读它们，CPU 在本批完成之前不能复用它们。VM 时间线
 * 的点不记进 BO：那条时间线的读数按各组的完成顺序前进，不能用来判空闲。 */
static int
csf_attach_sync_points(struct panfrost_batch *batch, uint32_t vm_sync_handle,
                       uint64_t vm_sync_signal_point)
{
   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   struct panfrost_fence_holder *holder = ctx->fence_holder;
   const uint64_t point = ctx->point;

   (void)vm_sync_handle;
   (void)vm_sync_signal_point;

   /* There should be no invisble allocation on CSF. */
   assert(batch->invisible_pool.bos.size == 0);

   /* 不执行的上下文没有推进完成点，不记 */
   if (ctx->is_noop)
      return 0;

   /* 平铺资源（只有 GPU 地址）不在 BO 表里，本批可能用过任何一个：记进设备的
    * 记录，panfrost_wddm_tile_wait_idle 按它逐个上下文等（pan_device.h） */
   panfrost_device_note_gpu_va_access(dev, holder, point);

   util_dynarray_foreach(&batch->pool.bos, struct panfrost_bo *, bo) {
      (*bo)->gpu_access |= PAN_BO_ACCESS_RW;
      panfrost_bo_note_access(*bo, holder, point, true);
   }

   util_dynarray_foreach(&batch->csf.cs_chunk_pool.bos, struct panfrost_bo *,
                         bo) {
      (*bo)->gpu_access |= PAN_BO_ACCESS_RW;
      panfrost_bo_note_access(*bo, holder, point, true);
   }

   util_dynarray_foreach(&batch->bos, pan_bo_access, ptr) {
      unsigned i = ptr - util_dynarray_element(&batch->bos, pan_bo_access, 0);
      pan_bo_access flags = *ptr;

      if (!flags)
         continue;

      struct panfrost_bo *bo = pan_lookup_bo_by_slot(dev, i);

      bo->gpu_access |= flags & (PAN_BO_ACCESS_RW);
      panfrost_bo_note_access(bo, holder, point, flags & PAN_BO_ACCESS_WRITE);
   }

   return 0;
}
#else
static int
csf_attach_sync_points(struct panfrost_batch *batch, uint32_t vm_sync_handle,
                       uint64_t vm_sync_signal_point)
{
   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   int ret;

   /* There should be no invisble allocation on CSF. */
   assert(batch->invisible_pool.bos.size == 0);

   /* Attach sync points to batch-private BOs first. We assume BOs can
    * be written by the GPU to keep things simple.
    */
   util_dynarray_foreach(&batch->pool.bos, struct panfrost_bo *, bo) {
      (*bo)->gpu_access |= PAN_BO_ACCESS_RW;
      ret = panthor_kmod_bo_attach_sync_point((*bo)->kmod_bo, vm_sync_handle,
                                              vm_sync_signal_point, true);
      if (ret)
         return ret;
   }

   util_dynarray_foreach(&batch->csf.cs_chunk_pool.bos, struct panfrost_bo *,
                         bo) {
      (*bo)->gpu_access |= PAN_BO_ACCESS_RW;
      ret = panthor_kmod_bo_attach_sync_point((*bo)->kmod_bo, vm_sync_handle,
                                              vm_sync_signal_point, true);
      if (ret)
         return ret;
   }

   /* Attach the VM sync point to all resources accessed by the batch. */
   util_dynarray_foreach(&batch->bos, pan_bo_access, ptr) {
      unsigned i = ptr - util_dynarray_element(&batch->bos, pan_bo_access, 0);
      pan_bo_access flags = *ptr;

      if (!flags)
         continue;

      struct panfrost_bo *bo = pan_lookup_bo(dev, i);

      bo->gpu_access |= flags & (PAN_BO_ACCESS_RW);
      ret = panthor_kmod_bo_attach_sync_point(bo->kmod_bo, vm_sync_handle,
                                              vm_sync_signal_point,
                                              flags & PAN_BO_ACCESS_WRITE);
      if (ret)
         return ret;
   }

   /* And finally transfer the VM sync point to the context syncobj. */
   return drmSyncobjTransfer(panfrost_device_fd(dev), ctx->syncobj, 0,
                             vm_sync_handle, vm_sync_signal_point, 0);
}
#endif

/* rk3588gpu-win：source 是这次状态的来源（英文短串，日志用），只在状态真的被改写时
 * 记进 ctx->csf.reset_source；状态没变（被更高级别保留）时来源也保留。优先级与
 * 读走即清的规则在 pan_sync_account.h 的 pan_csf_reset_note */
static void
update_reset_status(struct panfrost_context *ctx,
                    enum pipe_reset_status new_status, const char *source)
{
   pan_csf_reset_note(&ctx->csf.reset_status, &ctx->csf.reset_source, new_status,
                      source);
}

static void
csf_check_ctx_state_and_reinit(struct panfrost_context *ctx)
{
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   struct drm_panthor_group_get_state state = {
      .group_handle = ctx->csf.group_handle,
   };
   enum pan_csf_lost_plan plan;
   bool vm_usable;
   int ret;

#ifdef _WIN32
   /* rk3588gpu-win：Escape 0xC0A；RKGPU_PANTHOR_GROUP_STATE_* 与
    * DRM_PANTHOR_GROUP_STATE_* 同值（PanVK 范本 panvk_vX_gpu_queue.c）。
    * 出参写回 state 容器，后面 state.state 的判断两平台共用 */
   ret = csf_wddm_group_get_state(dev, state.group_handle, &state.state,
                                  &state.fatal_queues);
#else
   ret = pan_kmod_ioctl(panfrost_device_fd(dev),
                        DRM_IOCTL_PANTHOR_GROUP_GET_STATE, &state);
#endif
   if (ret) {
      update_reset_status(ctx, PIPE_UNKNOWN_CONTEXT_RESET,
                          "group-state-query-failed");
#ifdef _WIN32
      mesa_loge("csf_wddm_group_get_state failed (ret=%d)", ret);
#else
      mesa_loge("DRM_IOCTL_PANTHOR_GROUP_GET_STATE failed (err=%d)", errno);
#endif
      return;
   }

   /* Context is still usable. This was a transient error. 组状态 0 最先判：
    * 设备状态的查询只在组真故障时发生 */
   if (!(state.state & (DRM_PANTHOR_GROUP_STATE_FATAL_FAULT |
                        DRM_PANTHOR_GROUP_STATE_TIMEDOUT))) {
      update_reset_status(ctx, PIPE_NO_RESET, NULL);
      return;
   }

   /* If the VM is unusable, we can't do much, as this is shared between all
    * contexts, and restoring the VM state is non-trivial.
    */
   vm_usable = pan_kmod_vm_query_state(dev->kmod.vm) == PAN_KMOD_VM_USABLE;

   /* 组故障之后的处置计划（重建还是按设备丢失上报）与各支的系统约定见
    * pan_csf_lost_plan.h。设备已被系统置成错误态（Windows 的页错误上报把
    * D3DKMT 设备置错）时重建建不进去，按丢失上报，应用重建 */
   plan = pan_csf_lost_plan_judge(state.state, vm_usable,
                                  pan_kmod_dev_query_removed(dev->kmod.dev));

   if (plan == PAN_CSF_LOST_PLAN_NONE) {
      update_reset_status(ctx, pan_csf_lost_plan_reset_status(plan, state.state),
                          pan_csf_lost_plan_source(plan, state.state));
      return;
   }

   if (plan == PAN_CSF_LOST_PLAN_REPORT_REMOVED) {
      /* 内核设备已移除时 VM 状态查询本身失败，后端按不可用报告。这不是 VM
       * 损坏：按设备丢失上报，不重建上下文（新建的组同样失败），也不断言 */
      update_reset_status(ctx, pan_csf_lost_plan_reset_status(plan, state.state),
                          pan_csf_lost_plan_source(plan, state.state));
      return;
   }

   if (plan == PAN_CSF_LOST_PLAN_REPORT_ERROR) {
      /* 系统已把 D3DKMT 设备置成错误态，它的全部上下文都不再执行，重建里的
       * 建组返回 0xC0000017：不重建，按设备丢失上报 */
      update_reset_status(ctx, pan_csf_lost_plan_reset_status(plan, state.state),
                          pan_csf_lost_plan_source(plan, state.state));
      mesa_loge("Group became unusable and the system put the kernel device "
                "in the error state: the context is not re-initialized "
                "(the device is lost)");
      return;
   }

   if (!vm_usable) {
      mesa_loge("VM became unusable, we can't reset the context");
      assert(!"VM became unusable, we can't reset the context");
   }

   /* DRM_PANTHOR_GROUP_STATE_INNOCENT only exists since panthor 1.3, which
    * means we consider all resets as guilty until that point, but that
    * should be fine.
    */
   update_reset_status(ctx, pan_csf_lost_plan_reset_status(plan, state.state),
                       pan_csf_lost_plan_source(plan, state.state));

   mesa_loge("Group became unusable, re-initializing context");
   panfrost_context_reinit(ctx);
}

/* 报告一个已经执行完的批的 tiler OOM 处理程序调用情况。计数只在处理程序里由
 * GPU 递增，调用方保证本批的完成点已经到达。每进程前 8 个发生增量渲染的批各
 * 写一行，此后每 256 个写一行。 */
static void
csf_log_tiler_oom(uint64_t seqnum, const struct pan_csf_tiler_oom_ctx *oom_ctx)
{
   static unsigned n;

   if (!oom_ctx || oom_ctx->counter == 0)
      return;

   const unsigned nth = p_atomic_inc_return(&n);
   if (nth > 8 && (nth & 255))
      return;

   mesa_logi("panfrost: tiler OOM: batch %u ran the incremental-rendering "
             "handler %u time(s), %u layer(s), %u tiler descriptor(s)",
             (unsigned)seqnum, oom_ctx->counter, oom_ctx->layer_count,
             oom_ctx->td_count);
}

/* 本上下文提交完成点的当前值：记录的完成点不大于它时，那一批已经执行完。
 * 只读一个值，不等待。 */
static uint64_t
csf_completed_point(struct panfrost_context *ctx)
{
#ifdef _WIN32
   return pan_wddm_fence_read(&ctx->fence);
#else
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   uint32_t handle = panthor_kmod_vm_sync_handle(dev->kmod.vm);
   uint64_t point = 0;

   if (drmSyncobjQuery(panfrost_device_fd(dev), &handle, &point, 1))
      return 0;

   return point;
#endif
}

/* 一条待读记录出队后的收尾：read 为真时读计数并报告，然后放掉保住 OOM 上下文
 * 的那份 BO 引用。read 为假用于完成点没有到达的记录（设备丢失、队列已满）。 */
static void
csf_oom_report_finish(const struct pan_ir_oom_report *rec, bool read)
{
   if (read)
      csf_log_tiler_oom(rec->seqnum, rec->oom_ctx);

   panfrost_bo_unreference(rec->owner);
}

/* 读出完成点已经到达的批的增量渲染计数。每次提交之后调用，不等待。 */
static void
csf_oom_reports_reap(struct panfrost_context *ctx)
{
   struct pan_ir_oom_report_queue *q = &ctx->csf.oom_reports;
   struct pan_ir_oom_report rec;

   if (q->count == 0)
      return;

   const uint64_t completed = csf_completed_point(ctx);

   while (pan_ir_oom_report_pop_completed(q, completed, &rec))
      csf_oom_report_finish(&rec, true);
}

/* 清空队列。销毁组之前调用：completed 为真表示调用方已经等到上下文的全部
 * 提交执行完，仍然读计数；为假时只放引用。 */
static void
csf_oom_reports_drain(struct panfrost_context *ctx, bool completed)
{
   struct pan_ir_oom_report rec;

   while (pan_ir_oom_report_pop(&ctx->csf.oom_reports, &rec))
      csf_oom_report_finish(&rec, completed);
}

/* 提交成功后把本批记进待读队列，point 是本批的完成点。OOM 上下文在批内存池
 * 里，批收尾时池的 BO 会放回缓存，因此另拿一份所在 BO 的引用，到读完计数才
 * 放。没有绘制的批没有 OOM 上下文，不记。 */
static void
csf_oom_report_defer(struct panfrost_batch *batch, uint64_t point)
{
   struct panfrost_context *ctx = batch->ctx;
   const uint8_t *oom_ctx = batch->csf.tiler_oom_ctx.cpu;
   struct panfrost_bo *owner = NULL;

   if (!oom_ctx || ctx->is_noop)
      return;

   util_dynarray_foreach(&batch->pool.bos, struct panfrost_bo *, bo) {
      const uint8_t *base = (*bo)->ptr.cpu;

      if (oom_ctx >= base && oom_ctx < base + panfrost_bo_size(*bo)) {
         owner = *bo;
         break;
      }
   }

   /* 池的每次分配都落在它登记的 BO 里；找不到时不记，不读没有引用保住的内存。 */
   assert(owner);
   if (!owner)
      return;

   const struct pan_ir_oom_report rec = {
      .point = point,
      .seqnum = batch->seqnum,
      .oom_ctx = oom_ctx,
      .owner = owner,
   };
   struct pan_ir_oom_report evicted;

   panfrost_bo_reference(owner);
   if (pan_ir_oom_report_push(&ctx->csf.oom_reports, &rec, &evicted)) {
      static unsigned dropped;
      const unsigned nth = p_atomic_inc_return(&dropped);

      /* GPU 落后提交超过队列容量：最旧一批的计数不再读。第一次与此后每 256 次
       * 写一行。 */
      if (nth == 1 || !(nth & 255)) {
         mesa_logi("panfrost: tiler OOM: batch %u left the report queue unread "
                   "(%u batches submitted after it, completion point %llu not "
                   "reached, current %llu); %u dropped so far",
                   (unsigned)evicted.seqnum, PAN_IR_OOM_REPORT_SLOTS,
                   (unsigned long long)evicted.point,
                   (unsigned long long)csf_completed_point(ctx), nth);
      }
      csf_oom_report_finish(&evicted, false);
   }
}

static void
csf_submit_wait_and_dump(struct panfrost_batch *batch,
                         const struct drm_panthor_group_submit *gsubmit,
                         uint32_t vm_sync_handle, uint64_t vm_sync_signal_point)
{
   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   bool wait = (dev->debug & (PAN_DBG_TRACE | PAN_DBG_SYNC)) && !ctx->is_noop;
   bool dump = (dev->debug & PAN_DBG_TRACE);
   bool crash = false;

   if (!wait && !dump)
      return;

   /* Wait so we can get errors reported back */
   if (wait) {
#ifdef _WIN32
      /* 等上下文 fence（= 本批信号点，helper 刚写）；-ENODEV 不
       * assert（TDR/设备丢，与 cleanup 同口径） */
      const uint64_t timing_wait = pan_batch_timing_begin();
      int ret = panfrost_wait_context_fence(ctx, OS_TIMEOUT_INFINITE);
      pan_batch_timing_add(&batch->timing.ns[PAN_BATCH_TIMING_WAIT],
                           timing_wait);
      assert(ret == 0 || ret == -ENODEV);
#else
      int ret =
         drmSyncobjTimelineWait(panfrost_device_fd(dev), &vm_sync_handle,
                                &vm_sync_signal_point, 1, INT64_MAX, 0, NULL);
      assert(ret >= 0);
#endif
   }

   /* Jobs won't be complete if blackhole rendering, that's ok */
   if (!ctx->is_noop && (dev->debug & PAN_DBG_SYNC) &&
       *((uint64_t *)batch->csf.cs.state.cpu) != 0)
      crash = true;

   if (dump) {
      const struct drm_panthor_queue_submit *qsubmits =
         (void *)(uintptr_t)gsubmit->queue_submits.array;

      for (unsigned i = 0; i < gsubmit->queue_submits.count; i++) {
         uint32_t regs[256] = {0};
         pandecode_interpret_cs(dev->decode_ctx, qsubmits[i].stream_addr,
                                qsubmits[i].stream_size,
                                panfrost_device_gpu_id(dev), regs);
      }

      if (dev->debug & PAN_DBG_DUMP)
         pandecode_dump_mappings(dev->decode_ctx);
   }

   if (crash) {
      mesa_loge("Incomplete job or timeout\n");
      abort();
   }
}

#ifdef _WIN32
/* 一次 GPU 等待的对象：0 号是分页点（有时），其后是等待集合的各项，依次编号。
 * 分批由 pan_bo_sync.h 的 pan_bo_sync_gpu_wait_batches 定（每次至多
 * PAN_BO_SYNC_GPU_WAIT_MAX_OBJECTS 个），这里按编号取对象、排一次 GPU 等待。 */
struct csf_gpu_wait_objects {
   struct panfrost_context *ctx;
   const struct util_dynarray *waits;
   const struct pan_wddm_fence *paging_fence;
   uint64_t paging_point; /* 0 = 没有分页点 */
};

static int
csf_gpu_wait_flush(void *cb, uint32_t first, uint32_t n)
{
   const struct csf_gpu_wait_objects *o = cb;
   struct panfrost_context *ctx = o->ctx;
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   struct pan_wddm_fence fences[PAN_BO_SYNC_GPU_WAIT_MAX_OBJECTS];
   uint64_t points[PAN_BO_SYNC_GPU_WAIT_MAX_OBJECTS];
   const uint32_t paging = o->paging_point ? 1 : 0;

   assert(n <= PAN_BO_SYNC_GPU_WAIT_MAX_OBJECTS);
   for (uint32_t k = 0; k < n; k++) {
      const uint32_t idx = first + k;

      if (idx < paging) {
         fences[k] = *o->paging_fence;
         points[k] = o->paging_point;
         continue;
      }

      const struct pan_bo_sync_wait_item *item = util_dynarray_element(
         o->waits, struct pan_bo_sync_wait_item, idx - paging);
      const struct panfrost_fence_holder *holder = item->owner;

      fences[k] = holder->fence;
      points[k] = item->point;
   }

   int ret = pan_wddm_fence_wait_from_gpu(dev->kmod.dev, ctx->csf.group_handle,
                                          n, fences, points);
   if (ret) {
      mesa_loge("pan_wddm_fence_wait_from_gpu failed (ret=%d, group %u, "
                "objects %u..%u of this submit, %zu other contexts, paging "
                "point %llu)", ret, ctx->csf.group_handle, first,
                first + n - 1,
                util_dynarray_num_elements(o->waits,
                                           struct pan_bo_sync_wait_item),
                (unsigned long long)o->paging_point);
   }
   return ret;
}

/* 提交之前在本上下文的组上排 GPU 等待：waits 里每个别的上下文一项，再加分页点
 * （paging_point 为 0 时没有）。失败时写一行带组号、对象范围与返回码的原因。 */
static int
csf_submit_gpu_wait(struct panfrost_context *ctx,
                    const struct util_dynarray *waits,
                    const struct pan_wddm_fence *paging_fence,
                    uint64_t paging_point)
{
   struct csf_gpu_wait_objects o = {
      .ctx = ctx,
      .waits = waits,
      .paging_fence = paging_fence,
      .paging_point = paging_point,
   };
   const uint32_t total =
      util_dynarray_num_elements(waits, struct pan_bo_sync_wait_item) +
      (paging_point ? 1 : 0);

   return pan_bo_sync_gpu_wait_batches(total, PAN_BO_SYNC_GPU_WAIT_MAX_OBJECTS,
                                       csf_gpu_wait_flush, &o);
}
#endif

int
GENX(csf_submit_batch)(struct panfrost_batch *batch)
{
   int ret;
#ifdef _WIN32
   /* 已丢失不提交——组已毁（group_handle 已清零，等 / 提交 /
    * 信号都会用到它）；调用方按既有失败路记日志并收尾批，不 assert */
   if (csf_ctx_is_lost(batch->ctx)) {
      csf_log_submit_failure(batch->ctx, "context lost (reinit failed)", -1);
      return -1;
   }
#endif
   /* 本批有分配失败：命令流引用了没分配出来的描述符，不能交给 GPU。失败已在
    * csf_batch_note_alloc_failure 记过原因与对象 */
   if (batch->csf.alloc_failure)
      return -1;

   /* Close the batch before submitting. */
   ret = csf_emit_batch_end(batch);
   if (ret)
      return ret;

   uint64_t cs_start = cs_root_chunk_gpu_addr(batch->csf.cs.builder);
   uint32_t cs_size = cs_root_chunk_size(batch->csf.cs.builder);
   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_device *dev = pan_device(ctx->base.screen);
#ifdef _WIN32
   /* 顺序照 PanVK：GPU 等 → 提交 → GPU 信号（GPU 等只走 VidSch 层，CS 不等 CPU 写的
    * fence 页）。等待集合在取 VM 锁之前收好（收集只取各 BO 的 sync_lock）。VM
    * 时间线照旧每批推进一个点（csf_wddm_submit_finish 信号），但不进等待集合：它
    * 的读数按各组的完成顺序前进，不代表别的上下文的写已经完成。快照建失败则本次
    * 提交失败，不拿 0 句柄去信号。 */
   struct pan_wddm_fence vm_fence;
   struct util_dynarray waits = UTIL_DYNARRAY_INIT;

   if (!pan_wddm_kmod_vm_sync_snapshot(dev->kmod.vm, &vm_fence)) {
      mesa_loge("vm timeline fence snapshot failed, batch dropped (group %u, "
                "context point %llu)", ctx->csf.group_handle,
                (unsigned long long)ctx->point);
      csf_log_submit_failure(ctx, "VM fence snapshot", -1);
      return -1;
   }
   ret = csf_submit_collect_wait_ops(batch, &waits);
   if (ret) {
      panfrost_bo_wait_set_release(&waits);
      util_dynarray_fini(&waits);
      csf_log_submit_failure(ctx, "collect wait ops", ret);
      return ret;
   }
   uint64_t vm_sync_cur_point = panthor_kmod_vm_sync_lock(dev->kmod.vm);
   uint64_t vm_sync_signal_point = vm_sync_cur_point + 1;

   /* VM 同步锁从取点一直持到本批的两次信号排进（csf_wddm_submit_finish 解锁），
    * 照 Linux 分支。锁内提前解锁并写回原点时，同一 VM 上另一个上下文会取到同一个
    * 信号点：两批的驻留引用记在同一个点上，先完成的一批把 VM 时间线推到这个点，老化
    * 就可能逐出另一批仍在用的导入分配；预占点也不行，较晚取点的批先排进较大的值
    * 之后，较早的批再发较小的值会被系统拒绝（不带 AllowFenceRewind 的
    * 监视栅栏不收比已排队值小的值）。
    *
    * 本批的实际信号点已取得：对批次引用的每块 BO 记一次驻留引用（记录点就是这个
    * 信号点）。这里只记账，不在驻留名单上或正在逐出的对象只标 resident_pending，
    * 不调内核。 */
   if (!ctx->is_noop &&
       csf_submit_record_resid_refs(batch, vm_sync_signal_point)) {
      panfrost_bo_wait_set_release(&waits);
      util_dynarray_fini(&waits);
      panthor_kmod_vm_sync_unlock(dev->kmod.vm, vm_sync_cur_point);
      csf_log_submit_failure(ctx, "residency reference", -ENOMEM);
      return -ENOMEM;
   }

   /* 落实重新驻留：只有已被逐出的导入分配才调 MakeResident，并把分页栅栏值并进 VM
    * 分页点；下面的分页取点与 GPU 等待覆盖它。这次内核调用在 VM 同步锁内，同 VM 的
    * 其他提交在取点处等它（锁序 VM 同步锁 → 驻留管理的 ops_lock → 状态锁不变）。 */
   if (!ctx->is_noop && csf_submit_resolve_resid_refs(batch)) {
      panfrost_bo_wait_set_release(&waits);
      util_dynarray_fini(&waits);
      panthor_kmod_vm_sync_unlock(dev->kmod.vm, vm_sync_cur_point);
      csf_log_submit_failure(ctx, "residency resolve", -ENOMEM);
      return -ENOMEM;
   }

   /* GPU 等：等待集合 = 别的上下文的读写点 + 分页点（vm_bind 不 CPU 等分页
    * fence，本批 CS 流引用的 BO 映射在这里等生效——WDK d3dukmdt.h 的
    * D3DDDI_MAKERESIDENT::PagingFenceValue，
    * 分页 fence 是"提交使用这些资源的命令之前"要同步的点；查询已完成/没有点时
    * 返回 false，值保持 0 由原语跳过）；noop 不进内核 */
   if (!ctx->is_noop) {
      struct pan_wddm_fence paging_fence;
      uint64_t paging_point = 0;

      pan_wddm_kmod_vm_paging_point(dev->kmod.vm, &paging_fence, &paging_point);
      /* 记下本批排在前面的 GPU 等待，映射要等 GPU 时的诊断行带上
       * （pan_resource_map_fail.h） */
      ctx->last_submit_gpu_waits =
         util_dynarray_num_elements(&waits, struct pan_bo_sync_wait_item);
      ctx->last_submit_paging_point = paging_point;
      ctx->last_submit_paging_fence = paging_fence;
      if (csf_batch_log_enabled()) {
         csf_log_batch(batch, cs_size,
                       util_dynarray_num_elements(&waits,
                                                  struct pan_bo_sync_wait_item),
                       paging_point, pan_wddm_fence_read(&paging_fence));
      }
      ret = csf_submit_gpu_wait(ctx, &waits, &paging_fence, paging_point);
   }
   panfrost_bo_wait_set_release(&waits);
   util_dynarray_fini(&waits);
   if (ret)
      goto err_wait;

   struct drm_panthor_queue_submit qsubmit;
   struct drm_panthor_group_submit gsubmit;
   csf_prepare_qsubmit(ctx, &qsubmit, 0, cs_start, cs_size, NULL, 0);
   csf_prepare_gsubmit(ctx, &gsubmit, &qsubmit, 1);
   struct pan_submit_account acc;
   uint32_t primaries[PAN_WDDM_MAX_WRITTEN_PRIMARIES];
   const uint32_t primary_count = csf_collect_written_primaries(batch, primaries);

   ret = csf_wddm_submit_finish(ctx,
                                csf_submit_gsubmit(ctx, &gsubmit, primaries,
                                                   primary_count),
                                &vm_fence, vm_sync_cur_point,
                                vm_sync_signal_point, &acc);

   /* 老化逐出放在 VM 同步锁之外（csf_wddm_submit_finish 已解锁）。次序理由：本批
    * 引用与重新驻留已在锁内落实，老化只读时间线已完成值（CPU 直读栅栏页）并在锁外
    * 调 Evict；放在提交之后，成功的批与失败的批都只在本批的记录完成之后执行一次。
    * 锁序不变：VM 同步锁 → ops_lock（内核动作）→ 状态锁。 */
   if (!ctx->is_noop)
      pan_wddm_kmod_resid_age_batch(dev->kmod.dev);

   if (acc.submitted) {
      /* 作业已交给 GPU：信号失败也仍然挂点（点由 csf_wddm_submit_finish 记好，需要时
       * 已由 CPU 补推），否则本批的 BO 留着更早的记录，回共用缓存后在本批执行完之前
       * 就被判空闲 */
      if (!ret)
         csf_submit_wait_and_dump(batch, &gsubmit, vm_fence.handle,
                                  vm_sync_signal_point);
      /* 本批的完成点是 csf_wddm_submit_finish 刚写的上下文点。先记本批，再读
       * 已经到点的批：调试开关让上面等过本批时，本批的计数当场读出。 */
      csf_oom_report_defer(batch, ctx->point);
      csf_oom_reports_reap(ctx);
      int attach_ret =
         csf_attach_sync_points(batch, vm_fence.handle, vm_sync_signal_point);
      if (!ret) {
         /* 故障注入（csf_test_fail_reinit_fire 的注释）。本批已交出、点已挂好，
          * 本函数仍然返回成功；失败按真实提交失败记账后重建。cleanup 见失败标记
          * 不等本批，只在注入时发生 */
         if (!attach_ret && csf_test_fail_reinit_fire()) {
            mesa_loge("csf_submit_batch: simulating group loss "
                      "(PAN_WDDM_TEST_FAIL_REINIT)");
            panfrost_context_note_failed_submit(ctx, "injected group loss");
            update_reset_status(ctx, PIPE_GUILTY_CONTEXT_RESET,
                                "injected-group-loss");
            panfrost_context_reinit(ctx);
         }
         return attach_ret;
      }
   }
   csf_log_submit_failure(ctx, "group submit / signal", ret);
   if (acc.fallback == PAN_SUBMIT_FALLBACK_STOP_GROUP) {
      /* 组已在 csf_wddm_submit_finish 里停下、复位状态已置，本批的 BO 已挂好点：
       * 重建。查组状态没有意义（组号已清零）；重建失败时按上下文丢失处理 */
      panfrost_context_reinit(ctx);
   } else {
      /* 同 Linux：提交（或信号）失败的复位状态上报 / 重初始化 */
      csf_check_ctx_state_and_reinit(batch->ctx);
   }
   return ret;

err_wait:
   /* 没有交出作业：VM 点不动 */
   panthor_kmod_vm_sync_unlock(dev->kmod.vm, vm_sync_cur_point);
   csf_log_submit_failure(ctx, "GPU wait before submit", ret);
   csf_check_ctx_state_and_reinit(batch->ctx);
   return ret;
#else
   uint32_t vm_sync_handle = panthor_kmod_vm_sync_handle(dev->kmod.vm);
   struct util_dynarray syncops;

   syncops = UTIL_DYNARRAY_INIT;

   ret = csf_submit_collect_wait_ops(batch, &syncops, vm_sync_handle);
   if (ret)
      goto out_free_syncops;

   uint64_t vm_sync_cur_point = panthor_kmod_vm_sync_lock(dev->kmod.vm);
   uint64_t vm_sync_signal_point = vm_sync_cur_point + 1;

   struct drm_panthor_sync_op signalop = {
      .flags = DRM_PANTHOR_SYNC_OP_SIGNAL |
               DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_TIMELINE_SYNCOBJ,
      .handle = vm_sync_handle,
      .timeline_value = vm_sync_signal_point,
   };

   util_dynarray_append(&syncops, signalop);

   struct drm_panthor_queue_submit qsubmit;
   struct drm_panthor_group_submit gsubmit;

   csf_prepare_qsubmit(
      ctx, &qsubmit, 0, cs_start, cs_size, util_dynarray_begin(&syncops),
      util_dynarray_num_elements(&syncops, struct drm_panthor_sync_op));
   csf_prepare_gsubmit(ctx, &gsubmit, &qsubmit, 1);
   ret = csf_submit_gsubmit(ctx, &gsubmit, NULL, 0);
   panthor_kmod_vm_sync_unlock(dev->kmod.vm,
                               ret ? vm_sync_cur_point : vm_sync_signal_point);

   if (!ret) {
      csf_submit_wait_and_dump(batch, &gsubmit, vm_sync_handle,
                               vm_sync_signal_point);
      csf_oom_report_defer(batch, vm_sync_signal_point);
      csf_oom_reports_reap(ctx);
      ret = csf_attach_sync_points(batch, vm_sync_handle, vm_sync_signal_point);
   } else {
      csf_check_ctx_state_and_reinit(batch->ctx);
   }

out_free_syncops:
   util_dynarray_fini(&syncops);
   return ret;
#endif
}

static uint64_t
csf_get_tiler_desc(struct panfrost_batch *batch)
{
   if (batch->tiler_ctx.valhall.desc)
      return batch->tiler_ctx.valhall.desc;

   /* 分层渲染：每 8 层一个 tiler 描述符，一次分配整个数组。层数为 1 时只分配
    * 一个，保持不变。 */
   struct pan_ptr t = pan_pool_alloc_desc_array(
      &batch->pool.base, pan_layer_td_count(batch->layer_count), TILER_CONTEXT);
   if (!t.cpu) {
      csf_batch_note_alloc_failure(batch, "tiler descriptors",
                                   pan_layer_td_count(batch->layer_count) *
                                      pan_size(TILER_CONTEXT));
      return 0;
   }

   batch->csf.pending_tiler_desc = t.cpu;
   batch->tiler_ctx.valhall.desc = t.gpu;
   return batch->tiler_ctx.valhall.desc;
}

static void
csf_emit_tiler_desc(struct panfrost_batch *batch, const struct pan_fb_info *fb)
{
   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   struct panfrost_screen *screen = pan_screen(ctx->base.screen);

   if (!batch->csf.pending_tiler_desc)
      return;

   /* 分块器描述符的宽高下限是 1，取 pan_fb_info 的宽高：panfrost_batch_to_fb_info
    * 已按批的尺寸（批次建立时计算一次，见 pan_fb_size.h）填好，与帧缓冲描述符同一
    * 口径。只有流输出、没有渲染目标的绘制（几何着色器模拟的 rast 侧负责写流输出，
    * 见 panfrost_gs_draw_vbo）同样走这条路径：IDVS 一定要执行 tiler 一级（这次画的
    * 是真图元），TILER_CTX 不能省。 */

   /* The tiler chunk start with a header of 64 bytes. 分层渲染时每 8 层一个描述符，
    * 逐个填层数与层偏移；Layer offset 是负的起始层（tiler 用"着色器层号 + offset"
    * 选本描述符里的多边形列表），Layer count 存层数减一（见 genxml 的 TILER_CONTEXT
    * 与 PanVK 的 get_tiler_desc）。层数为 1 时只有一个描述符，层数 1、偏移 0，与
    * 逐值不变。 */
   unsigned td_count = pan_layer_td_count(batch->layer_count);

   for (unsigned td = 0; td < td_count; td++) {
      struct mali_tiler_context_packed *desc =
         (void *)((uint8_t *)batch->csf.pending_tiler_desc +
                  td * pan_size(TILER_CONTEXT));

      pan_pack(desc, TILER_CONTEXT, tiler) {
         tiler.hierarchy_mask = GENX(pan_select_tiler_hierarchy_mask)(
            fb->width, fb->height, dev->tiler_features.max_levels, fb->tile_size,
            screen->csf_tiler_heap.chunk_size - 64);

#if PAN_ARCH >= 12
         tiler.effective_tile_size = fb->tile_size;
#endif

         tiler.fb_width = fb->width;
         tiler.fb_height = fb->height;
         tiler.heap = batch->ctx->csf.heap.desc_bo->ptr.gpu;
         tiler.sample_pattern =
            pan_sample_pattern(util_framebuffer_get_num_samples(&batch->key));
         tiler.first_provoking_vertex =
            batch->first_provoking_vertex == U_TRISTATE_YES;
         tiler.geometry_buffer = ctx->csf.tmp_geom_bo->ptr.gpu;
         tiler.geometry_buffer_size = ctx->csf.tmp_geom_bo->kmod_bo->size;

         tiler.layer_count =
            pan_layer_td_layer_count(batch->layer_count, td);
         tiler.layer_offset = -(int)pan_layer_td_first_layer(td);
      }
   }

   batch->csf.pending_tiler_desc = NULL;
}

void
GENX(csf_prepare_tiler)(struct panfrost_batch *batch, struct pan_fb_info *fb)
{
   /* 上下文已丢失时 csf_emit_tiler_desc 要读的 heap.desc_bo、tmp_geom_bo 已放掉；
    * 本批有分配失败时不会提交 */
   if (csf_batch_unusable(batch))
      return;
   csf_emit_tiler_desc(batch, fb);
}

void
GENX(csf_preload_fb)(struct panfrost_batch *batch, struct pan_fb_info *fb)
{
   struct panfrost_device *dev = pan_device(batch->ctx->base.screen);

   GENX(pan_preload_fb)
   (&dev->fb_preload_cache, &batch->pool.base, fb, batch->tls.gpu, NULL);
}

#define GET_FBD(_ctx, _pass)                                                   \
   (_ctx)->fbds[PAN_INCREMENTAL_RENDERING_##_pass##_PASS]

struct csf_alt_fbd_emit {
   struct panfrost_batch *batch;
   const struct pan_fb_info *fb;
   const struct pan_tls_info *tls;
};

static uint64_t
csf_alt_fbd_emit_layer(void *data, unsigned layer, void *cpu)
{
   const struct csf_alt_fbd_emit *e = data;
   struct pan_tiler_context tiler_ctx = csf_layer_tiler_ctx(e->batch, layer);

   return GENX(pan_emit_fbd)(e->fb, layer, e->tls, &tiler_ctx, cpu);
}

/* 增量渲染的备用描述符按层填：每层一份，层数为 1 时只有第 0 层。返回值存回
 * OOM 上下文 fbds[] 的那一格：基址带上帧缓冲指针标记，OOM 处理程序与批尾的
 * 片元作业按它取各层描述符，见 pan_ir_fbd.h。 */
static uint64_t
csf_emit_alt_fbds(struct panfrost_batch *batch, struct pan_ptr base,
                  struct pan_fb_info *fb, struct pan_tls_info *tls)
{
   struct csf_alt_fbd_emit e = {.batch = batch, .fb = fb, .tls = tls};

   return pan_ir_fbd_emit_layers(base.cpu, base.gpu, batch->layer_count,
                                 csf_fbd_size(batch), csf_alt_fbd_emit_layer,
                                 &e);
}

void
GENX(csf_emit_fbds)(struct panfrost_batch *batch, struct pan_fb_info *fb,
                    struct pan_tls_info *tls)
{
   struct panfrost_device *dev = pan_device(batch->ctx->base.screen);
   /* 已丢失或有分配失败的批不打 FBD：丢失后才画进来的绘制没有建 tiler OOM
    * 上下文，OOM 上下文或备用描述符分配失败时同样为空，下面 draw_count > 0 的
    * 分支会解引用它们；这种批不会提交（csf_submit_batch 同判早退） */
   if (csf_batch_unusable(batch))
      return;

   /* pan_emit_fbd 会改写渲染目标的 crc_valid。正常描述符假设批尾走普通路径，
    * 备用描述符假设中间至少走过一次增量渲染；两者不能读对方改写后的状态。
    * 先保存批开始的状态，正常描述符生成后保存其结果，再恢复到批开始的状态
    * 生成三份备用描述符。 */
   bool *crc_valid[PAN_IR_MAX_RTS] = {0};
   bool crc_initial[PAN_IR_MAX_RTS];
   bool crc_normal[PAN_IR_MAX_RTS];
   bool crc_alt[PAN_IR_MAX_RTS];

   assert(fb->rt_count <= PAN_IR_MAX_RTS);
   for (unsigned i = 0; i < MIN2(fb->rt_count, PAN_IR_MAX_RTS); i++)
      crc_valid[i] = fb->rts[i].view ? fb->rts[i].crc_valid : NULL;

   const unsigned crc_count = MIN2(fb->rt_count, PAN_IR_MAX_RTS);
   pan_ir_crc_snapshot(crc_valid, crc_count, crc_initial);

   /* Default framebuffer descriptor. 分层渲染时每层一个：层数为 1 时只发 0 号，
    * 逐条不变。 */

   for (unsigned layer = 0; layer < batch->layer_count; layer++) {
      struct pan_ptr *fbd = csf_batch_fbd(batch, layer);
      struct pan_tiler_context tiler_ctx = csf_layer_tiler_ctx(batch, layer);

      fbd->gpu |= GENX(pan_emit_fbd)(fb, layer, tls, &tiler_ctx, fbd->cpu);
   }

   if (batch->draw_count == 0)
      return;

   pan_ir_crc_snapshot(crc_valid, crc_count, crc_normal);
   pan_ir_crc_restore(crc_initial, crc_valid, crc_count);

   struct pan_csf_tiler_oom_ctx *tiler_oom_ctx = batch->csf.tiler_oom_ctx.cpu;
   struct pan_fb_info alt_fb;
   bool changed = false;

   /* First incremental rendering pass: don't discard result */

   memcpy(&alt_fb, fb, sizeof(alt_fb));
   for (unsigned i = 0; i < fb->rt_count; i++)
      alt_fb.rts[i].discard = false;
   alt_fb.zs.discard.z = false;
   alt_fb.zs.discard.s = false;

   GET_FBD(tiler_oom_ctx, FIRST).gpu =
      csf_emit_alt_fbds(batch, GET_FBD(tiler_oom_ctx, FIRST), &alt_fb, tls);
   pan_ir_fbd_fill_table(batch->csf.oom_fbd_tables[0].cpu,
                         GET_FBD(tiler_oom_ctx, FIRST).gpu,
                         batch->layer_count, csf_fbd_size(batch));

   /* Subsequent incremental rendering passes: preload old content and don't
    * discard result */

   for (unsigned i = 0; i < fb->rt_count; i++) {
      if (fb->rts[i].view && !fb->rts[i].preload) {
         alt_fb.rts[i].preload = true;
         changed = true;
      }

      if (alt_fb.rts[i].clear) {
         alt_fb.rts[i].clear = false;
         changed = true;
      }
   }
   if (fb->zs.view.zs && !fb->zs.preload.z && !fb->zs.preload.s) {
      alt_fb.zs.preload.z = true;
      alt_fb.zs.preload.s = true;
      changed = true;
   } else if (fb->zs.view.s && !fb->zs.preload.s) {
      alt_fb.zs.preload.s = true;
      changed = true;
   }

   if (alt_fb.zs.clear.z || alt_fb.zs.clear.s) {
      alt_fb.zs.clear.z = false;
      alt_fb.zs.clear.s = false;
      changed = true;
   }

   if (changed) {
      alt_fb.bifrost.pre_post.dcds.gpu = 0;
      GENX(pan_preload_fb)
      (&dev->fb_preload_cache, &batch->pool.base, &alt_fb, batch->tls.gpu, NULL);
   }

   GET_FBD(tiler_oom_ctx, MIDDLE).gpu =
      csf_emit_alt_fbds(batch, GET_FBD(tiler_oom_ctx, MIDDLE), &alt_fb, tls);
   pan_ir_fbd_fill_table(batch->csf.oom_fbd_tables[1].cpu,
                         GET_FBD(tiler_oom_ctx, MIDDLE).gpu,
                         batch->layer_count, csf_fbd_size(batch));

   /* Last incremental rendering pass: preload previous content and deal with
    * results as specified by user */

   for (unsigned i = 0; i < fb->rt_count; i++)
      alt_fb.rts[i].discard = fb->rts[i].discard;
   alt_fb.zs.discard.z = fb->zs.discard.z;
   alt_fb.zs.discard.s = fb->zs.discard.s;

   GET_FBD(tiler_oom_ctx, LAST).gpu =
      csf_emit_alt_fbds(batch, GET_FBD(tiler_oom_ctx, LAST), &alt_fb, tls);

   /* 批尾走普通描述符还是 LAST 要到 GPU 执行时才知道，最终 CRC 状态取两条
    * 路径的交集：只有两边都有效才保留，避免下一次读到未生成的 CRC。 */
   pan_ir_crc_snapshot(crc_valid, crc_count, crc_alt);
   pan_ir_crc_merge_conservative(crc_normal, crc_alt, crc_valid, crc_count);
}

/* 流输出的计算派发（csf_launch_xfb）之后，同一批次里的下一个作业
 *（绘制的 IDVS、间接绘制、下一次流输出、计算、片元）之前等它写完并清 / 失效缓存。
 *  - 若 XFB 派发前只 cs_wait_slot(b, 2) 等前面的作业、派发后不等：计算与 IDVS 都由
 *    端点记分板槽 2 记（csf_init_batch 的 cs_select_endpoint_sb(b, 2)），后面的 IDVS
 *    读同一缓冲（当顶点缓冲 / SRV）可能读到旧数据。批尾才等全部槽并清缓存
 *   （csf_emit_batch_end），跨批次没有这个问题（读者会先把写者批次提交掉，
 *    panfrost_batch_update_access）。
 *  - 等：cs_wait_slot(b, 2)，等槽 2 上所有未完成的作业（含这次 XFB）。
 *  - 缓存：panvk 的屏障规则（panvk_vX_cmd_buffer.c add_memory_dependency）：L2 统一、
 *    LS 缓存彼此及与 L2 一致，GPU 内部的写后读只需失效其它只读 L1（纹理等，SRV 读
 *    缓冲走这里）。这里 other = INVALIDATE；LSC 另做一次 CLEAN（保守，代价小），L2 不动。
 *    写法同 csf_emit_batch_end 的 cs_flush_caches（flush_id = 0 即无条件，信号槽 0 再等）。
 *  - 只在本批次真有 XFB 派发、且之后还没补过时发（xfb_unsynced），没有流输出的批次
 *    命令流不变。
 *  - 几何着色器的各级计算派发（csf_launch_gs_compute）同样记 xfb_unsynced，
 *    下一级（下一次计算派发、rast 的 IDVS）之前由这里补，是同一类"GPU 内计算写 → 后面的
 *    作业读"的依赖；没有 GS 的批次不受影响。 */
static void
csf_xfb_barrier(struct panfrost_batch *batch)
{
   if (!batch->csf.xfb_unsynced)
      return;

   struct cs_builder *b = batch->csf.cs.builder;
   struct cs_index flush_id = cs_reg32(b, 74);

   cs_wait_slot(b, 2);
   cs_move32_to(b, flush_id, 0);
   cs_flush_caches(b, MALI_CS_FLUSH_MODE_NONE, MALI_CS_FLUSH_MODE_CLEAN,
                   MALI_CS_OTHER_FLUSH_MODE_INVALIDATE, flush_id,
                   cs_defer(0, 0));
   cs_wait_slot(b, 0);

   batch->csf.xfb_unsynced = false;
}

void
GENX(csf_emit_fragment_job)(struct panfrost_batch *batch,
                            const struct pan_fb_info *pfb)
{
   struct cs_builder *b = batch->csf.cs.builder;
   struct pan_csf_tiler_oom_ctx *oom_ctx = batch->csf.tiler_oom_ctx.cpu;
   /* 同 csf_emit_fbds：这种批的 oom_ctx 可能为空、tiler 描述符可能没取
    * （下面 GET_FBD(oom_ctx, LAST) 与 assert 会撞上） */
   if (csf_batch_unusable(batch))
      return;

   if (batch->draw_count > 0) {
      /* OOM 处理程序交增量渲染的片元任务时从 OOM 上下文读包围框，这里写成与
       * 下面批尾片元作业同一个框。emit_tiler_oom_context 在批的第一笔绘制时按
       * 当时的范围填，之后的绘制还会扩大批的范围，emit_fragment_job 又把范围
       * 截到帧缓冲尺寸；到这里范围已定，命令流还没交出。框小了，处理程序画不到
       * 框外的分块，随后回收堆块时这些分块的多边形列表一并清掉，画面缺块。 */
      oom_ctx->bbox_min = (batch->miny << 16) | batch->minx;
      oom_ctx->bbox_max = ((batch->maxy - 1) << 16) | (batch->maxx - 1);

      /* Finish tiling and wait for IDVS and tiling */
      cs_finish_tiling(b);
      cs_wait_slot(b, 2);
      cs_vt_end(b, cs_now());
   }

   /* 片元着色器读流输出写的缓冲（SRV）之前 */
   csf_xfb_barrier(batch);

   /* Set up the fragment job. 分层渲染时每层发一个片元任务：层数为 1 时只发 0 号，
    * 命令流逐条不变。 */
   for (unsigned layer = 0; layer < batch->layer_count; layer++) {
      struct pan_ptr *fbd = csf_batch_fbd(batch, layer);

      /* Use different framebuffer descriptor if incremental rendering was
       * triggered while tiling. 备用描述符按层分配，每层判一次 OOM 计数、取本层
       * 那份；层数为 1 时只有第 0 层的一份。 */
      if (batch->draw_count > 0) {
         struct cs_index counter = cs_reg32(b, 78);
         pan_csf_select_fragment_fbd(
            b, fbd->gpu, cs_reg64(b, TILER_OOM_CTX_REG), counter,
            csf_fbd_at(GET_FBD(oom_ctx, LAST), layer, csf_fbd_size(batch)).gpu);
      } else {
         cs_move64_to(b, cs_sr_reg64(b, FRAGMENT, FBD_POINTER), fbd->gpu);
      }
      cs_move32_to(b, cs_sr_reg32(b, FRAGMENT, BBOX_MIN),
                   (batch->miny << 16) | batch->minx);
      cs_move32_to(b, cs_sr_reg32(b, FRAGMENT, BBOX_MAX),
                   ((batch->maxy - 1) << 16) | (batch->maxx - 1));
      cs_move64_to(b, cs_sr_reg64(b, FRAGMENT, TEM_POINTER), 0);
      cs_move32_to(b, cs_sr_reg32(b, FRAGMENT, TEM_ROW_STRIDE), 0);

      /* Run the fragment job and wait */
      cs_run_fragment(b, false, MALI_TILE_RENDER_ORDER_Z_ORDER);
      cs_wait_slot(b, 2);
   }

   /* Gather freed heap chunks and add them to the heap context free list
    * so they can be re-used next time the tiler heap runs out of chunks.
    * That's what cs_finish_fragment() is all about. The list of freed
    * chunks is in the tiler context descriptor
    * (completed_{top,bottom fields}). 分层渲染时每个 tiler 描述符各有一份已完成
    * 的堆块链，逐个交还（pan_csf_layers.h）。 */
   if (batch->draw_count > 0) {
      assert(batch->tiler_ctx.valhall.desc);

      pan_csf_finish_fragment_per_td(b, pan_layer_td_count(batch->layer_count),
                                     batch->tiler_ctx.valhall.desc);
   }
}

/* res_stage = 资源表与 FAU 取哪一级的（batch->uniform_buffers[] 等）。
 * 平常与 stage 相同；几何着色器拆出的程序以 COMPUTE（主 GS、pre-GS）或 VERTEX（rast）的
 * 身份派发，资源却是 GEOMETRY 阶段绑定的（UBO、纹理、采样器），见 panfrost_gs_draw_vbo */
static void
csf_emit_shader_regs_res(struct panfrost_batch *batch, mesa_shader_stage stage,
                         mesa_shader_stage res_stage, uint64_t shader)
{
   uint64_t resources = panfrost_emit_resources(batch, res_stage);

   assert(stage == MESA_SHADER_VERTEX || stage == MESA_SHADER_FRAGMENT ||
          stage == MESA_SHADER_COMPUTE);

#if PAN_ARCH >= 12
   unsigned offset = (stage == MESA_SHADER_FRAGMENT) ? 2 : 0;
#else
   unsigned offset = (stage == MESA_SHADER_FRAGMENT) ? 4 : 0;
#endif

   unsigned fau_count = DIV_ROUND_UP(batch->nr_push_uniforms[res_stage], 2);

   struct cs_builder *b = batch->csf.cs.builder;
   cs_move64_to(b, cs_reg64(b, 0 + offset), resources);
   cs_move64_to(b, cs_reg64(b, 8 + offset),
                batch->push_uniforms[res_stage] | ((uint64_t)fau_count << 56));
   cs_move64_to(b, cs_reg64(b, 16 + offset), shader);
}

static void
csf_emit_shader_regs(struct panfrost_batch *batch, mesa_shader_stage stage,
                     uint64_t shader)
{
   csf_emit_shader_regs_res(batch, stage, stage, shader);
}

/* 计算作业的工作组尺寸与起点。三处计算派发（csf_launch_grid、
 * csf_launch_gs_compute、csf_launch_xfb）共用 */
static void
csf_emit_compute_wg(struct cs_builder *b, const unsigned wg[3],
                    bool allow_merging)
{
   struct mali_compute_size_workgroup_packed wg_size;
   pan_pack(&wg_size, COMPUTE_SIZE_WORKGROUP, cfg) {
      cfg.workgroup_size_x = wg[0];
      cfg.workgroup_size_y = wg[1];
      cfg.workgroup_size_z = wg[2];
      cfg.allow_merging_workgroups = allow_merging;
   }
   cs_move32_to(b, cs_sr_reg32(b, COMPUTE, WG_SIZE), wg_size.opaque[0]);

   cs_move32_to(b, cs_sr_reg32(b, COMPUTE, JOB_OFFSET_X), 0);
   cs_move32_to(b, cs_sr_reg32(b, COMPUTE, JOB_OFFSET_Y), 0);
   cs_move32_to(b, cs_sr_reg32(b, COMPUTE, JOB_OFFSET_Z), 0);
}

/* 按每核线程上限选 task 的轴与步长（上游 csf_launch_grid 的取法）：从 X 轴起
 * 累乘工作组数，到达上限的那一轴停下，步长取不超过上限的工作组数；三轴都没到
 * 上限时停在 Z 轴、步长取 Z 轴的工作组数。grid 三维都不为 0 */
static void
csf_pick_task_axis(const struct panfrost_device *dev, unsigned work_reg_count,
                   const unsigned wg[3], const unsigned grid[3],
                   unsigned *task_axis, unsigned *task_increment)
{
   const unsigned threads_per_wg = wg[0] * wg[1] * wg[2];
   const unsigned max_thread_cnt =
      pan_compute_max_thread_count(&dev->kmod.dev->props, work_reg_count);
   unsigned threads_per_task = threads_per_wg;

   *task_axis = MALI_TASK_AXIS_X;
   *task_increment = 0;

   for (unsigned i = 0; i < 3; i++) {
      if (threads_per_task * grid[i] >= max_thread_cnt) {
         /* We reached out thread limit, stop at the current axis and
          * calculate the increment so it doesn't exceed the per-core
          * thread capacity.
          */
         *task_increment = max_thread_cnt / threads_per_task;
         break;
      } else if (*task_axis == MALI_TASK_AXIS_Z) {
         /* We reached the Z axis, and there's still room to stuff more
          * threads. Pick the current axis grid size as our increment
          * as there's no point using something bigger.
          */
         *task_increment = grid[i];
         break;
      }

      threads_per_task *= grid[i];
      (*task_axis)++;
   }

   assert(*task_axis <= MALI_TASK_AXIS_Z);
   assert(*task_increment > 0);
}

/* 计算作业的任务划分 */
enum csf_compute_tasks {
   /* 按每核线程上限选轴与步长（csf_pick_task_axis），计算着色器用 */
   CSF_COMPUTE_TASKS_BY_THREAD_LIMIT,
   /* Z 轴、步长 1：VERTEX 阶段的程序（XFB 程序、几何链与细分链的软件顶点
    * 变体）用，即上游 csf_launch_xfb 的取法 */
   CSF_COMPUTE_TASKS_ONE_PER_Z,
};

/* 按直接给出的网格发一次计算作业：工作组尺寸、起点、网格与 RUN_COMPUTE。
 * 调用方先发好着色器寄存器、TSD_0、GLOBAL_ATTRIBUTE_OFFSET 与需要的等待 */
static void
csf_run_compute_grid(struct panfrost_batch *batch, const unsigned wg[3],
                     bool allow_merging, const unsigned grid[3],
                     enum csf_compute_tasks tasks, unsigned work_reg_count)
{
   struct panfrost_device *dev = pan_device(batch->ctx->base.screen);
   struct cs_builder *b = batch->csf.cs.builder;
   unsigned task_axis = MALI_TASK_AXIS_Z;
   unsigned task_increment = 1;

   csf_emit_compute_wg(b, wg, allow_merging);

   cs_move32_to(b, cs_sr_reg32(b, COMPUTE, JOB_SIZE_X), grid[0]);
   cs_move32_to(b, cs_sr_reg32(b, COMPUTE, JOB_SIZE_Y), grid[1]);
   cs_move32_to(b, cs_sr_reg32(b, COMPUTE, JOB_SIZE_Z), grid[2]);

   if (tasks == CSF_COMPUTE_TASKS_BY_THREAD_LIMIT) {
      csf_pick_task_axis(dev, work_reg_count, wg, grid, &task_axis,
                         &task_increment);
   }

   cs_run_compute(b, task_increment, task_axis, cs_shader_res_sel(0, 0, 0, 0));
}

void
GENX(csf_launch_grid)(struct panfrost_batch *batch,
                      const struct pipe_grid_info *info)
{
   /* Empty compute programs are invalid and don't make sense */
   if (batch->rsd[MESA_SHADER_COMPUTE] == 0)
      return;

   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   struct panfrost_compiled_shader *cs = ctx->prog[MESA_SHADER_COMPUTE];
   struct cs_builder *b = batch->csf.cs.builder;

   /* TLS / 工作组共享内存块没建出来时 panfrost_emit_shared_memory
    * 返回 0，调用方（pan_cmdstream.c 的 panfrost_launch_grid_on_batch）已挡下。
    * 这里再挡一次：TSD_0 = 0 时着色器对 TLS / 共享内存的访问会落到地址 0 加
    * 偏移（开发板页错误 va 0x5540 / 0x5580）。不派发，记本批失败，等待报错 */
   if (!batch->tls.gpu) {
      static unsigned n;

      if (p_atomic_inc_return(&n) <= 8)
         mesa_loge("panfrost: compute dispatch skipped: no TLS/shared memory "
                   "block (group %u, tls %u bytes per thread, wls %u + %u "
                   "bytes, grid %ux%ux%u); TSD_0 would be 0",
                   ctx->csf.group_handle, cs->info.tls_size,
                   cs->info.wls_size, info->variable_shared_mem, info->grid[0],
                   info->grid[1], info->grid[2]);
      panfrost_context_note_failed_submit(ctx, "compute TLS block missing");
      return;
   }

   /* 见 csf_xfb_barrier（panfrost_launch_grid 前后整批提交，这里
    * 一般不会有未同步的 XFB，留着防别的入口） */
   csf_xfb_barrier(batch);

   csf_emit_shader_regs(batch, MESA_SHADER_COMPUTE,
                        batch->rsd[MESA_SHADER_COMPUTE]);

   cs_move64_to(b, cs_sr_reg64(b, COMPUTE, TSD_0), batch->tls.gpu);

   /* Global attribute offset */
   cs_move32_to(b, cs_sr_reg32(b, COMPUTE, GLOBAL_ATTRIBUTE_OFFSET), 0);

   /* Workgroups may be merged if the shader does not use barriers
    * or shared memory. This condition is checked against the
    * static shared_size at compile-time. We need to check the
    * variable shared size at launch_grid time, because the
    * compiler doesn't know about that.
    */
   const bool allow_merging = cs->info.cs.allow_merging_workgroups &&
                              (info->variable_shared_mem == 0);

   if (info->indirect) {
      csf_emit_compute_wg(b, info->block, allow_merging);

      unsigned threads_per_wg = info->block[0] * info->block[1] * info->block[2];
      unsigned max_thread_cnt = pan_compute_max_thread_count(
         &dev->kmod.dev->props, cs->info.work_reg_count);

      /* Load size in workgroups per dimension from memory */
      struct cs_index address = cs_reg64(b, 64);
      cs_move64_to(
         b, address,
         pan_resource(info->indirect)->plane.base + info->indirect_offset);

      struct cs_index grid_xyz = cs_sr_reg_tuple(b, COMPUTE, JOB_SIZE_X, 3);
      cs_load_to(b, grid_xyz, address, BITFIELD_MASK(3), 0);

      /* Wait for the load */
      cs_wait_slot(b, 0);

      /* Copy to FAU */
      for (unsigned i = 0; i < 3; ++i) {
         if (batch->num_wg_sysval[i]) {
            cs_move64_to(b, address, batch->num_wg_sysval[i]);
            cs_store(b, cs_extract32(b, grid_xyz, i), address, BITFIELD_MASK(1),
                     0);
         }
      }

      /* Wait for the stores */
      cs_wait_slot(b, 0);

      /* Use run_compute with a set task axis instead of run_compute_indirect as
       * run_compute_indirect has been found to cause intermittent hangs. This
       * is safe, as the task increment will be clamped by the job size along
       * the specified axis.
       * The chosen task axis is potentially suboptimal, as choosing good
       * increment/axis parameters requires knowledge of job dimensions, but
       * this is somewhat offset by run_compute being a native instruction. */
      unsigned task_axis = MALI_TASK_AXIS_X;
      cs_run_compute(b, DIV_ROUND_UP(max_thread_cnt, threads_per_wg), task_axis,
                     cs_shader_res_sel(0, 0, 0, 0));
   } else {
      /* 各维的工作组数直接写入，并选取 task_axis 与 task_increment，
       * 使线程利用率最高。 */
      csf_run_compute_grid(batch, info->block, allow_merging, info->grid,
                           CSF_COMPUTE_TASKS_BY_THREAD_LIMIT,
                           cs->info.work_reg_count);
   }
}

void
GENX(csf_launch_xfb)(struct panfrost_batch *batch,
                     const struct pipe_draw_info *info, unsigned count)
{
   struct cs_builder *b = batch->csf.cs.builder;

   /* 只在几何着色器模拟关着时用（上游 panfrost 的硬件 XFB 程序）。上一次 XFB 写的
    * 缓冲这次当输入读（流输出交替读写）时先等它写完 */
   csf_xfb_barrier(batch);

   cs_move64_to(b, cs_sr_reg64(b, COMPUTE, TSD_0), batch->tls.gpu);

   /* TODO（上游）：带索引的绘制。属性偏移是上游的旧写法 */
   cs_move32_to(b, cs_sr_reg32(b, COMPUTE, GLOBAL_ATTRIBUTE_OFFSET),
                batch->ctx->offset_start);

   csf_emit_shader_regs(batch, MESA_SHADER_VERTEX,
                        batch->rsd[MESA_SHADER_VERTEX]);
   /* force a barrier to avoid read/write sync issues with buffers */
   cs_wait_slot(b, 2);

   /* 流输出着色器不用屏障与共享内存，因此可以合并工作组。 */
   const unsigned wg[3] = {1, 1, 1};
   const unsigned grid[3] = {count, info->instance_count, 1};
   csf_run_compute_grid(batch, wg, true, grid, CSF_COMPUTE_TASKS_ONE_PER_Z, 0);

   /* 派发后不等；下一个作业之前补等待与缓存失效（csf_xfb_barrier） */
   batch->csf.xfb_unsynced = true;
}

/* 批的第一笔绘制时建 tiler OOM 上下文与增量渲染的两张表、三组备用描述符。
 * 任何一块分配失败时返回 false：已记进批与上下文（csf_batch_note_alloc_failure），
 * OOM 上下文指针清零，命令流不装 OOM 上下文的地址 */
static bool
emit_tiler_oom_context(struct cs_builder *b, struct panfrost_batch *batch)
{
   struct pan_csf_tiler_oom_ctx *ctx;

   batch->csf.tiler_oom_ctx =
      pan_pool_alloc_aligned(&batch->pool.base, sizeof(*ctx), 8);
   ctx = batch->csf.tiler_oom_ctx.cpu;
   if (!ctx) {
      csf_batch_note_alloc_failure(batch, "tiler OOM context", sizeof(*ctx));
      return false;
   }

   ctx->tiler_desc = csf_get_tiler_desc(batch);
   ctx->counter = 0;
   ctx->bbox_min = (batch->miny << 16) | batch->minx;
   ctx->bbox_max = ((batch->maxy - 1) << 16) | (batch->maxx - 1);
   ctx->dump_addr = batch->ctx->csf.tiler_oom_handler.save_bo->ptr.gpu;

   /* 为增量渲染分配 FIRST、MIDDLE 两张表（每层一项带标记的描述符指针） */
   size_t table_size = batch->layer_count * sizeof(uint64_t);
   for (unsigned i = 0; i < 2; ++i) {
      batch->csf.oom_fbd_tables[i] =
         pan_pool_alloc_aligned(&batch->pool.base, table_size, 8);
      if (!batch->csf.oom_fbd_tables[i].cpu) {
         csf_batch_note_alloc_failure(batch, "incremental rendering FBD table",
                                      table_size);
         goto fail;
      }
   }

   ctx->fbd_table_first = batch->csf.oom_fbd_tables[0].gpu;
   ctx->fbd_table_middle = batch->csf.oom_fbd_tables[1].gpu;
   ctx->layer_count = batch->layer_count;
   ctx->td_count = pan_layer_td_count(batch->layer_count);

   /* 增量渲染的备用描述符按层分配：每层一份，FIRST、MIDDLE 与 LAST 各一张表/数组。 */
   const size_t fbds_size = batch->layer_count * csf_fbd_size(batch);
   for (unsigned i = 0; i < PAN_INCREMENTAL_RENDERING_PASS_COUNT; ++i) {
      ctx->fbds[i] = pan_pool_alloc_aligned(
         &batch->pool.base, fbds_size, pan_alignment(FRAMEBUFFER));
      if (!ctx->fbds[i].cpu) {
         csf_batch_note_alloc_failure(
            batch, "incremental rendering framebuffer descriptors", fbds_size);
         goto fail;
      }
   }

   csf_update_tiler_oom_ctx(b, batch->csf.tiler_oom_ctx.gpu);
   return true;

fail:
   /* OOM 上下文的内存在池里随批释放；清零指针，提交后的计数读取
    * （csf_oom_report_defer）与描述符生成都不再看它 */
   batch->csf.tiler_oom_ctx = (struct pan_ptr){0};
   return false;
}

/* vs_res_stage 见 csf_emit_shader_regs_res（rast 的 IDVS 绘制用 GEOMETRY，
 * 其余 VERTEX） */
static uint32_t
csf_emit_draw_state(struct panfrost_batch *batch,
                    const struct pipe_draw_info *info, unsigned drawid_offset,
                    mesa_shader_stage vs_res_stage)
{
   struct panfrost_context *ctx = batch->ctx;
#ifdef _WIN32
   /* 已丢失不发射绘制状态——draw_count==0 时 emit_tiler_oom_
    * context 要读 tiler_oom_handler.save_bo（cleanup 已放、失败分支已清零）；
    * 后续 CS 只写批自己的 BO，交不出去（csf_submit_batch 同判早退） */
   if (csf_ctx_is_lost(ctx))
      return 0;
#endif
   struct panfrost_compiled_shader *vs = ctx->prog[MESA_SHADER_VERTEX];
   struct panfrost_compiled_shader *fs = ctx->prog[MESA_SHADER_FRAGMENT];

   /* 剪空的批里还走到这里的只有结论为 PAN_TESS_CULL_RAST 的那一笔的 IDVS（写流输出，
    * 或光栅化之前各级写外部内存、管线统计查询正在计数；pan_tess_cull.h 的
    * pan_tess_cull_decide）：位置段仍然执行，光栅化不应产生像素，所以不运行
    * 像素着色器，并按 pan_tess_cull_idvs_cull_all 剔除全部图元。 */
   /* 几何链的 rast 段在 RasterizedStream 不在程序写到的流中时同样按丢弃光栅化发
    *（ctx->gs_rast_discard，只在那一次 IDVS 时为真） */
   const bool discard =
      ctx->rasterizer->base.rasterizer_discard || ctx->gs_rast_discard;
   const bool culled = discard || batch->scissor_culls_everything;
   const bool cull_all = pan_tess_cull_idvs_cull_all(
      discard, batch->scissor_culls_everything,
      pan_screen(ctx->base.screen)->gs_debug);

   bool idvs = vs->info.vs.idvs;
   bool fs_required = !culled && panfrost_fs_required(
      fs, ctx->blend, &ctx->pipe_framebuffer, ctx->depth_stencil);
   bool secondary_shader = vs->info.vs.secondary_enable && fs_required;

   assert(idvs && "IDVS required for CSF");

   struct cs_builder *b = batch->csf.cs.builder;

   /* OOM 上下文分配失败时本批已记失败、不会提交（csf_batch_unusable），这里
    * 仍然写完本笔的命令流，不再分支 */
   if (batch->draw_count == 0) {
      emit_tiler_oom_context(b, batch);
      cs_vt_start(batch->csf.cs.builder, cs_now());
   }

   csf_emit_shader_regs_res(batch, MESA_SHADER_VERTEX, vs_res_stage,
      panfrost_get_position_shader(batch, info));

   if (fs_required) {
      csf_emit_shader_regs(batch, MESA_SHADER_FRAGMENT,
                           batch->rsd[MESA_SHADER_FRAGMENT]);
   } else {
      cs_move64_to(b, cs_sr_reg64(b, IDVS, FRAGMENT_SRT), 0);
      cs_move64_to(b, cs_sr_reg64(b, IDVS, FRAGMENT_FAU), 0);
      cs_move64_to(b, cs_sr_reg64(b, IDVS, FRAGMENT_SPD), 0);
   }

#if PAN_ARCH >= 12
   cs_move64_to(b, cs_reg64(b, MALI_IDVS_SR_VERTEX_TSD), batch->tls.gpu);
   cs_move64_to(b, cs_reg64(b, MALI_IDVS_SR_FRAGMENT_TSD), batch->tls.gpu);
#else
   if (secondary_shader) {
      cs_move64_to(b, cs_sr_reg64(b, IDVS, VERTEX_VARY_SPD),
                   panfrost_get_varying_shader(batch));
   }

   cs_move64_to(b, cs_sr_reg64(b, IDVS, TSD_0), batch->tls.gpu);
#endif

   cs_move32_to(b, cs_sr_reg32(b, IDVS, GLOBAL_ATTRIBUTE_OFFSET), 0);
   cs_move32_to(b, cs_sr_reg32(b, IDVS, INSTANCE_OFFSET), 0);
   cs_move32_to(b, cs_sr_reg32(b, IDVS, DCD2), 0);

   cs_move64_to(b, cs_sr_reg64(b, IDVS, TILER_CTX), csf_get_tiler_desc(batch));

   STATIC_ASSERT(sizeof(batch->scissor) == pan_size(SCISSOR));
   STATIC_ASSERT(sizeof(uint64_t) == pan_size(SCISSOR));
   uint64_t *sbd = (uint64_t *)&batch->scissor[0];
   cs_move64_to(b, cs_sr_reg64(b, IDVS, SCISSOR_BOX), *sbd);

   /* 剪空的批里派发 IDVS 时记一行（前 16 次，之后每 64 次），开发板上据此确认写流
    * 输出的绘制走了这一支、剪刀框与剔除是什么。 */
   if (culled) {
      static unsigned culled_draws;
      const unsigned n = p_atomic_inc_return(&culled_draws);

      if (n <= 16 || n % 64 == 0)
         mesa_logi("panfrost: IDVS draw #%u in a culled batch "
                   "(rasterizer_discard %u, scissor culls everything %u): "
                   "scissor box 0x%016" PRIx64 ", fragment shader off, %s",
                   n, (unsigned)ctx->rasterizer->base.rasterizer_discard,
                   (unsigned)batch->scissor_culls_everything, *sbd,
                   cull_all ? "front and back faces culled"
                            : "faces as in the rasterizer state (RK_GS_DEBUG 8)");
   }

#if PAN_ARCH >= 12
   uint64_t *fifthgen_viewport = (uint64_t *)batch->fifthgen_viewport;
   cs_move64_to(b, cs_sr_reg64(b, IDVS, VIEWPORT_HIGH), fifthgen_viewport[0]);
   cs_move64_to(b, cs_sr_reg64(b, IDVS, VIEWPORT_LOW), fifthgen_viewport[1]);
#else
   cs_move32_to(b, cs_sr_reg32(b, IDVS, LOW_DEPTH_CLAMP),
                fui(batch->minimum_z));
   cs_move32_to(b, cs_sr_reg32(b, IDVS, HIGH_DEPTH_CLAMP),
                fui(batch->maximum_z));
#endif

   if (panfrost_occlusion_query_active(ctx)) {
      struct panfrost_resource *rsrc =
         pan_resource(panfrost_oq_query(ctx)->rsrc);
      cs_move64_to(b, cs_sr_reg64(b, IDVS, OQ), rsrc->plane.base);
      panfrost_batch_write_rsrc(ctx->batch, rsrc, MESA_SHADER_FRAGMENT);
   }

   cs_move32_to(b, cs_sr_reg32(b, IDVS, VARY_SIZE),
                panfrost_vertex_attribute_stride(vs, fs));
   cs_move64_to(b, cs_sr_reg64(b, IDVS, BLEND_DESC),
                batch->blend | MAX2(batch->key.nr_cbufs, 1));
   cs_move64_to(b, cs_sr_reg64(b, IDVS, ZSD), batch->depth_stencil);

   if (info->index_size)
      cs_move64_to(b, cs_sr_reg64(b, IDVS, INDEX_BUFFER), batch->indices);

   struct pipe_rasterizer_state *rast = &ctx->rasterizer->base;

   struct mali_primitive_flags_packed primitive_flags;
   pan_pack(&primitive_flags, PRIMITIVE_FLAGS, cfg) {
#if PAN_ARCH < 13
      if (panfrost_writes_point_size(ctx))
         cfg.point_size_array_format = MALI_POINT_SIZE_ARRAY_FORMAT_FP16;
#endif

      cfg.allow_rotating_primitives = allow_rotating_primitives(fs, info);

      cfg.low_depth_cull = rast->depth_clip_near;
      cfg.high_depth_cull = rast->depth_clip_far;

      /* Non-fixed restart indices should have been lowered */
      assert(!cfg.primitive_restart || panfrost_is_implicit_prim_restart(info));
      cfg.primitive_restart = info->primitive_restart;

      /* 图元编号：像素着色器读 SV_PrimitiveID（TGSI 系统值，bifrost 落成 57 号
       * 预载寄存器）时由 tiler 装值。Enable 打开供应；顶点着色器把
       * VARYING_SLOT_PRIMITIVE_ID 写进位置流时 Override 让 tiler 取这个写而
       * 不取自己的图元计数——细分输出的图元计数不是补丁号，域硬件变体的
       * 补丁号输出（图元编号的落法见 rk3588gpu-win/docs/d3d11/tessellation/ds-draw/design.md）
       * 与几何链 rast 段透传几何着色器的编号都靠它到达像素着色器；两个位都不
       * 涉及的绘制（着色器没声明图元编号）打包出的值保持不变。判定与
       * Vulkan 侧 set_tiler_idvs_flags 同型。 */
      const bool fs_reads_prim_id =
         fs ? fs->info.fs.reads_primitive_id : false;
      cfg.primitive_index_enable = fs_reads_prim_id;
      cfg.primitive_index_override =
         fs_reads_prim_id &&
         ((vs->info.outputs_written & VARYING_BIT_PRIMITIVE_ID) != 0);

      /* 位置流的图元编号槽（与点大小、渲染目标数组索引一样）只在扩展格式里
       * 有：顶点着色器写这几项时取扩展，编译产物 needs_extended_fifo 按输出
       * 掩码置位（VALHAL_EX_FIFO_VARYING_BITS 含 PRIMITIVE_ID）。不写的绘制
       * 取值保持不变。 */
      cfg.position_fifo_format =
         (panfrost_writes_point_size(ctx) || vs->info.vs.needs_extended_fifo)
            ? MALI_FIFO_FORMAT_EXTENDED
            : MALI_FIFO_FORMAT_BASIC;

      /* 分层渲染：位置着色器写层号（D3D 的 SV_RenderTargetArrayIndex）时让
       * tiler 按层号选多边形列表。不写层号的绘制这一位为 0，打包出的值与
       * 不变。有几何链时 vs 是 rast 程序、细分时是域硬件变体，都由
       * 调用方换进 ctx->prog[MESA_SHADER_VERTEX]（见 csf_launch_gs_rast /
       * csf_launch_tess_rast）。 */
      cfg.layer_index_enable =
         (vs->info.outputs_written & VARYING_BIT_LAYER) != 0;
   }

   cs_move32_to(b, cs_sr_reg32(b, IDVS, TILER_FLAGS),
                primitive_flags.opaque[0]);

   struct mali_dcd_flags_0_packed dcd_flags0;
   struct mali_dcd_flags_1_packed dcd_flags1;

   pan_pack(&dcd_flags0, DCD_FLAGS_0, cfg) {
      enum mesa_prim reduced_mode = u_reduced_prim(info->mode);
      bool polygon = reduced_mode == MESA_PRIM_TRIANGLES;
      bool lines = reduced_mode == MESA_PRIM_LINES;

      /*
       * From the Gallium documentation,
       * pipe_rasterizer_state::cull_face "indicates which faces of
       * polygons to cull". Points and lines are not considered
       * polygons and should be drawn even if all faces are culled.
       * The hardware does not take primitive type into account when
       * culling, so we need to do that check ourselves.
       */
      cfg.cull_front_face =
         cull_all || (polygon && (rast->cull_face & PIPE_FACE_FRONT));
      cfg.cull_back_face =
         cull_all || (polygon && (rast->cull_face & PIPE_FACE_BACK));
      cfg.front_face_ccw = rast->front_ccw;

      cfg.multisample_enable = rast->multisample;

      /* Use per-sample shading if required by API Also use it when a
       * blend shader is used with multisampling, as this is handled
       * by a single ST_TILE in the blend shader with the current
       * sample ID, requiring per-sample shading.
       */
      cfg.evaluate_per_sample =
         (rast->multisample &&
          ((ctx->min_samples > 1) || ctx->valhall_has_blend_shader));

      cfg.aligned_line_ends = !rast->line_rectangular;

      if (lines && rast->line_smooth)
         cfg.multisample_enable = true;

      bool has_oq = panfrost_occlusion_query_active(ctx);
      if (has_oq) {
         /* 管线统计的 PS 计数借这条通道，也要 COUNT 模式（不是谓词） */
         if (panfrost_occlusion_query_counts(ctx))
            cfg.occlusion_query = MALI_OCCLUSION_MODE_COUNTER;
         else
            cfg.occlusion_query = MALI_OCCLUSION_MODE_PREDICATE;
      }

      if (fs_required) {
         struct pan_earlyzs_state earlyzs = pan_earlyzs_get(
            fs->earlyzs, ctx->depth_stencil->writes_zs || has_oq,
            ctx->blend->base.alpha_to_coverage,
            ctx->depth_stencil->zs_always_passes,
            PAN_EARLYZS_ZS_TILEBUF_NOT_READ);

         cfg.pixel_kill_operation = (enum mali_pixel_kill)earlyzs.kill;
         cfg.zs_update_operation = (enum mali_pixel_kill)earlyzs.update;

         cfg.allow_forward_pixel_to_kill =
            pan_allow_forward_pixel_to_kill(ctx, fs);
         cfg.allow_forward_pixel_to_be_killed = !fs->info.writes_global;

         cfg.overdraw_alpha0 = panfrost_overdraw_alpha(ctx, 0);
         cfg.overdraw_alpha1 = panfrost_overdraw_alpha(ctx, 1);

         /* Also use per-sample shading if required by the shader
          */
         cfg.evaluate_per_sample |=
            (fs->info.fs.sample_shading && rast->multisample);

         /* Unlike Bifrost, alpha-to-coverage must be included in
          * this identically-named flag. Confusing, isn't it?
          */
         cfg.shader_modifies_coverage = fs->info.fs.writes_coverage ||
                                        fs->info.fs.can_discard ||
                                        ctx->blend->base.alpha_to_coverage;

         cfg.alpha_to_coverage = ctx->blend->base.alpha_to_coverage;
      } else {
         /* These operations need to be FORCE to benefit from the
          * depth-only pass optimizations.
          */
         cfg.pixel_kill_operation = MALI_PIXEL_KILL_FORCE_EARLY;
         cfg.zs_update_operation = MALI_PIXEL_KILL_FORCE_EARLY;

         /* No shader and no blend => no shader or blend
          * reasons to disable FPK. The only FPK-related state
          * not covered is alpha-to-coverage which we don't set
          * without blend.
          */
         cfg.allow_forward_pixel_to_kill = true;

         /* No shader => no shader side effects */
         cfg.allow_forward_pixel_to_be_killed = true;

         /* Alpha isn't written so these are vacuous */
         cfg.overdraw_alpha0 = true;
         cfg.overdraw_alpha1 = true;
      }
   }

   pan_pack(&dcd_flags1, DCD_FLAGS_1, cfg) {
      /* 强制采样数下 SampleMask 照样生效，取法见 pan_fs_dcd_sample_mask */
      cfg.sample_mask = pan_fs_dcd_sample_mask(
         rast->multisample, ctx->rasterizer_force_samples,
         ctx->fb_rt_mask != 0, ctx->sample_mask);

      if (fs_required) {
         /* See JM Valhall equivalent code */
         cfg.render_target_mask =
            (fs->info.outputs_written >> FRAG_RESULT_DATA0) & ctx->fb_rt_mask;
      }
   }

   cs_move32_to(b, cs_sr_reg32(b, IDVS, DCD0), dcd_flags0.opaque[0]);
   cs_move32_to(b, cs_sr_reg32(b, IDVS, DCD1), dcd_flags1.opaque[0]);

#if PAN_ARCH >= 13
   cs_move32_to(b, cs_reg32(b, MALI_IDVS_SR_LINE_WIDTH),
                fui(ctx->rasterizer->base.line_width));
#else
   struct mali_primitive_size_packed primsize;
   panfrost_emit_primitive_size(ctx, info->mode == MESA_PRIM_POINTS, 0,
                                &primsize);
   struct mali_primitive_size_packed *primsize_ptr = &primsize;
   cs_move64_to(b, cs_sr_reg64(b, IDVS, PRIMITIVE_SIZE),
                *((uint64_t *)primsize_ptr));
#endif

   struct mali_primitive_flags_packed flags_override;
   /* Pack with nodefaults so only explicitly set override fields affect the
    * previously set register values */
   pan_pack_nodefaults(&flags_override, PRIMITIVE_FLAGS, cfg) {
      cfg.draw_mode = pan_draw_mode(info->mode);
      cfg.index_type = panfrost_translate_index_size(info->index_size);
      cfg.secondary_shader = secondary_shader;
   };

   return flags_override.opaque[0];
}

static struct cs_index
csf_emit_draw_id_register(struct panfrost_batch *batch, unsigned offset)
{
   struct cs_builder *b = batch->csf.cs.builder;
   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_uncompiled_shader *vs = ctx->uncompiled[MESA_SHADER_VERTEX];

   if (!BITSET_TEST(vs->nir->info.system_values_read, SYSTEM_VALUE_DRAW_ID))
      return cs_undef();

   struct cs_index drawid = cs_reg32(b, 67);
   cs_move32_to(b, drawid, offset);

   return drawid;
}

/* 分层渲染：一次绘制按 tiler 描述符循环发 RUN_IDVS。层数不超过 8 时只发一次，
 * 命令流与不分层时逐条相同；超过 8 时每发一次把 TILER_CTX 拨到下一个描述符，发完
 * 拨回第一个。直接绘制、间接绘制、几何链 rast 与细分 rast 四处都经这里；循环计数
 * 用哪个寄存器、为什么，见 pan_csf_layers.h 的 PAN_CSF_LAYER_LOOP_REG。 */
static void
csf_run_idvs_for_tds(struct panfrost_batch *batch, uint32_t flags_override,
                     struct cs_index drawid)
{
   pan_csf_run_idvs_per_td(batch->csf.cs.builder,
                           pan_layer_td_count(batch->layer_count),
                           flags_override, drawid);
}

void
GENX(csf_launch_draw)(struct panfrost_batch *batch,
                      const struct pipe_draw_info *info, unsigned drawid_offset,
                      const struct pipe_draw_start_count_bias *draw,
                      unsigned vertex_count)
{
   struct cs_builder *b = batch->csf.cs.builder;

   /* 读流输出刚写的缓冲（当顶点缓冲 / SRV）之前。保守：同一次绘制的
    * 光栅化也会等这次的 XFB */
   csf_xfb_barrier(batch);

   uint32_t flags_override =
      csf_emit_draw_state(batch, info, drawid_offset, MESA_SHADER_VERTEX);
   struct cs_index drawid = csf_emit_draw_id_register(batch, drawid_offset);

   cs_move32_to(b, cs_sr_reg32(b, IDVS, INDEX_COUNT), draw->count);
   cs_move32_to(b, cs_sr_reg32(b, IDVS, INSTANCE_COUNT), info->instance_count);
   cs_move32_to(b, cs_sr_reg32(b, IDVS, INDEX_OFFSET), 0);
   /* 着色器读到的实例号从 0 起；起始实例已加在每实例属性的偏移上
    * （pan_cmdstream.c 的 panfrost_emit_vertex_data），同 PanVK */
   cs_move32_to(b, cs_sr_reg32(b, IDVS, INSTANCE_OFFSET), 0);

   /* Base vertex offset on Valhall is used for both indexed and
    * non-indexed draws, in a simple way for either. Handle both cases.
    */
   if (info->index_size) {
      /* 索引从 start 起读：用户索引按 count 项上传到批内存池；应用的缓冲夹到缓冲
       * 末尾，越过末尾的索引由硬件读成 0（pan_index_range.h） */
      const uint32_t ib_bytes =
         info->has_user_indices
            ? info->index_size * draw->count
            : pan_index_draw_bytes(info->index.resource->width0, draw->start,
                                   draw->count, info->index_size);

      cs_move32_to(b, cs_sr_reg32(b, IDVS, VERTEX_OFFSET), draw->index_bias);
      cs_move32_to(b, cs_sr_reg32(b, IDVS, INDEX_BUFFER_SIZE), ib_bytes);
   } else {
      cs_move32_to(b, cs_sr_reg32(b, IDVS, VERTEX_OFFSET), draw->start);
      cs_move32_to(b, cs_sr_reg32(b, IDVS, INDEX_BUFFER_SIZE), 0);
   }

   csf_run_idvs_for_tds(batch, flags_override, drawid);
}

/* 间接绘制的起始实例由 GPU 写在参数里（已装进 IDVS 的 INSTANCE_OFFSET）。照
 * PanVK 的间接绘制（panvk_vX_cmd_draw.c 的 panvk_cmd_draw_indirect）：起始实例不
 * 为 0 时，在命令流里把它乘每实例属性的步长，加到本次绘制属性描述符表
 * （batch->attribs[MESA_SHADER_VERTEX]，panfrost_draw_indirect 为本次绘制新发的
 * 一份）里这些属性的 Offset 字（描述符第 2 个 32 位字）上，再把 INSTANCE_OFFSET
 * 清 0，着色器读到的实例号从 0 起。
 *  - 命令流没有乘法，按位累加：起始实例 < 2^31，从第 30 位到第 0 位逐位减去
 *    2^i，不够减就加回，够减就把 步长 << i 加到偏移上。偏移的初值取 CPU 上已知
 *    的元素偏移（表按起始实例 0 打包），多次绘制不会累加。
 *  - 一次间接调用有多笔绘制时，改写之前先等上一笔的 IDVS 作业（端点记分板槽 2）
 *    读完这份表；D3D10/11 的间接绘制只有一笔，不付这次等待。
 *  - 寄存器：r70～r71 表地址、r72 偏移、r73 被乘数。不与 IDVS 的 staging 寄存器
 *    （到 r65）、间接循环的 r64～r67、分层循环的 r68（pan_csf_layers.h）重叠。 */
static void
csf_patch_instance_attribs(struct panfrost_batch *batch, bool wait_previous)
{
   struct panfrost_context *ctx = batch->ctx;
   const struct panfrost_vertex_state *vtx = ctx->vertex;
   struct cs_builder *b = batch->csf.cs.builder;
   struct cs_index start = cs_sr_reg32(b, IDVS, INSTANCE_OFFSET);

   if (vtx && vtx->per_instance_mask && batch->attribs[MESA_SHADER_VERTEX]) {
      struct cs_index table = cs_reg64(b, 70);
      struct cs_index offset = cs_reg32(b, 72);
      struct cs_index multiplicand = cs_reg32(b, 73);

      cs_if(b, MALI_CS_CONDITION_NEQUAL, start) {
         if (wait_previous)
            cs_wait_slot(b, 2);

         cs_move64_to(b, table, batch->attribs[MESA_SHADER_VERTEX]);

         u_foreach_bit(i, vtx->per_instance_mask) {
            const unsigned stride = vtx->pipe[i].src_stride;

            cs_move32_to(b, offset, vtx->pipe[i].src_offset);
            cs_move_reg32(b, multiplicand, start);

            for (int bit = 30; bit >= 0; bit--) {
               cs_add32(b, multiplicand, multiplicand, -(1 << bit));
               cs_if(b, MALI_CS_CONDITION_LESS, multiplicand)
                  cs_add32(b, multiplicand, multiplicand, 1 << bit);
               cs_else(b)
                  cs_add32(b, offset, offset, stride << bit);
            }

            cs_store32(b, offset, table,
                       pan_size(ATTRIBUTE) * i + 2 * sizeof(uint32_t));
         }
         cs_flush_stores(b);
      }
   }

   cs_move32_to(b, start, 0);
}

/* 间接 IDVS 绘制：参数缓冲在 GPU 地址 args（draw_count 笔、相邻两笔间隔 stride 字节，
 * 每笔按 VkDraw[Indexed]IndirectCommand 排），index_buffer_size 是带索引时索引缓冲的
 * 字节数。DrawAuto 的参数由命令流算好写在批内存池里（csf_emit_drawauto_args），也经
 * 这里画。 */
void
GENX(csf_launch_draw_indirect_args)(struct panfrost_batch *batch,
                                    const struct pipe_draw_info *info,
                                    unsigned drawid_offset, uint64_t args,
                                    unsigned draw_count, unsigned stride,
                                    unsigned index_buffer_size)
{
   struct cs_builder *b = batch->csf.cs.builder;

   /* 同 csf_launch_draw */
   csf_xfb_barrier(batch);

   uint32_t flags_override =
      csf_emit_draw_state(batch, info, drawid_offset, MESA_SHADER_VERTEX);
   struct cs_index drawid = csf_emit_draw_id_register(batch, drawid_offset);

   struct cs_index address = cs_reg64(b, 64);
   struct cs_index counter = cs_reg32(b, 66);
   cs_move64_to(b, address, args);
   cs_move32_to(b, counter, draw_count);

   cs_while(b, MALI_CS_CONDITION_GREATER, counter) {
      /* 参数结构与 IDVS 寄存器逐字对应，最后一字是起始实例：先装进
       * INSTANCE_OFFSET 当作暂存，补到每实例属性的偏移上之后清 0
       * （csf_patch_instance_attribs） */
      if (info->index_size) {
         /* index count, instance count, index offset, vertex offset,
          * instance offset —— 与 VkDrawIndexedIndirectCommand 同排布 */
         cs_load_to(b, cs_sr_reg_tuple(b, IDVS, INDEX_COUNT, 5), address,
                    BITFIELD_MASK(5), 0);
         cs_move32_to(b, cs_sr_reg32(b, IDVS, INDEX_BUFFER_SIZE),
                      index_buffer_size);
      } else {
         /* vertex count, instance count */
         cs_load_to(b, cs_sr_reg_tuple(b, IDVS, INDEX_COUNT, 2), address,
                    BITFIELD_MASK(2), 0);
         cs_move32_to(b, cs_sr_reg32(b, IDVS, INDEX_OFFSET), 0);
         /* vertex offset（起始顶点） */
         cs_load_to(b, cs_sr_reg_tuple(b, IDVS, VERTEX_OFFSET, 1), address,
                    BITFIELD_MASK(1),
                    2 * sizeof(uint32_t));
         /* instance offset（起始实例） */
         cs_load_to(b, cs_sr_reg_tuple(b, IDVS, INSTANCE_OFFSET, 1), address,
                    BITFIELD_MASK(1),
                    3 * sizeof(uint32_t));
         cs_move32_to(b, cs_sr_reg32(b, IDVS, INDEX_BUFFER_SIZE), 0);
      }

      cs_wait_slot(b, 0);
      csf_patch_instance_attribs(batch, draw_count > 1);
      csf_run_idvs_for_tds(batch, flags_override, drawid);

      cs_add64(b, address, address, stride);
      cs_add32(b, counter, counter, (unsigned int)-1);
      if (drawid.type != CS_INDEX_UNDEF)
         cs_add32(b, drawid, drawid, 1);
   }
}

/* DrawAuto 的绘制命令：顶点数 = (目标已写到的字节位置 − 0 号顶点缓冲的偏移) ÷ 步长，
 * 已写到的位置先按目标末尾夹住，不足一个顶点时为 0（pan_so_stats.h 的
 * pan_so_drawauto_vertices；本段的逐位写法照抄成 C 是同一头文件的
 * pan_so_drawauto_vertices_cs，单测核对两者逐值相同）。偏移在 GPU 上
 *（流输出目标的 offset_buf，pre-GS 推进），所以在命令流里算，CPU 不读回：
 *  - n = buffer_offset + *offset_buf；n > end 时取 end；
 *  - n −= vb_offset，n ≤ 0 时顶点数为 0；
 *  - 命令流没有除法：按位长除，从 stride << k 不超过 2^31 − 1 的最高位 k 起，逐位
 *    试减，够减就把商的这一位置 1。
 * 全部取值要小于 2^31（调用方核 buffer_offset + buffer_size），比较按有符号 32 位。
 * 结果写进 args 处的四个字 {顶点数, instances, 0, 0}（VkDrawIndirectCommand，起始顶点
 * 与起始实例为 0）。读 offset_buf 之前补本批之前的流输出写（csf_xfb_barrier）。
 * 寄存器：r64～r65 地址，r80～r83 暂存。 */
void
GENX(csf_emit_drawauto_args)(struct panfrost_batch *batch, uint64_t offset_buf,
                             uint32_t buffer_offset, uint32_t buffer_size,
                             uint32_t vb_offset, uint32_t stride,
                             uint32_t instances, uint64_t args)
{
   struct cs_builder *b = batch->csf.cs.builder;
   struct cs_index address = cs_reg64(b, 64);
   struct cs_index n = cs_reg32(b, 80);
   struct cs_index q = cs_reg32(b, 81);
   struct cs_index t = cs_reg32(b, 82);
   struct cs_index w = cs_reg32(b, 83);
   const uint32_t end = buffer_offset + buffer_size;

   assert((uint64_t)buffer_offset + buffer_size <= INT32_MAX);

   csf_xfb_barrier(batch);

   cs_move32_to(b, q, 0);

   if (stride) {
      cs_move64_to(b, address, offset_buf);
      cs_load32_to(b, n, address, 0);
      cs_wait_slot(b, 0);
      cs_add32(b, n, n, buffer_offset);

      /* n > end 时取 end */
      cs_add32(b, t, n, -(int32_t)end);
      cs_if(b, MALI_CS_CONDITION_GREATER, t)
         cs_move32_to(b, n, end);

      cs_add32(b, n, n, -(int32_t)vb_offset);

      cs_if(b, MALI_CS_CONDITION_GREATER, n) {
         for (int bit = pan_so_drawauto_top_bit(stride); bit >= 0; bit--) {
            const int32_t step = (int32_t)(stride << bit);

            cs_add32(b, n, n, -step);
            cs_if(b, MALI_CS_CONDITION_LESS, n)
               cs_add32(b, n, n, step);
            cs_else(b)
               cs_add32(b, q, q, 1 << bit);
         }
      }
   }

   cs_move64_to(b, address, args);
   cs_store32(b, q, address, 0);
   cs_move32_to(b, w, instances);
   cs_store32(b, w, address, 4);
   cs_move32_to(b, w, 0);
   cs_store32(b, w, address, 8);
   cs_store32(b, w, address, 12);
   cs_flush_stores(b);
}

/* 查询的 Begin / End：把 src 处的 words 个 32 位计数拷到 dst（查询的结果缓冲）。
 * 计数由本批之前的计算派发（pre-GS、细分器、前缀和）用原子加写，拷之前等它们写完
 * 并清掉 LS 缓存（照 csf_xfb_barrier，无条件发一次）。别的批写的部分由批次依赖排在
 * 前面（调用方记读写访问）。寄存器：r64～r65、r82～r83 地址，r84～r91 数据。 */
void
GENX(csf_emit_copy_words)(struct panfrost_batch *batch, uint64_t dst,
                          uint64_t src, unsigned words)
{
   struct cs_builder *b = batch->csf.cs.builder;
   struct cs_index src_addr = cs_reg64(b, 64);
   struct cs_index dst_addr = cs_reg64(b, 82);

   batch->csf.xfb_unsynced = true;
   csf_xfb_barrier(batch);

   cs_move64_to(b, src_addr, src);
   cs_move64_to(b, dst_addr, dst);

   for (unsigned i = 0; i < words; i += 8) {
      const unsigned n = MIN2(words - i, 8);
      struct cs_index data = cs_reg_tuple(b, 84, n);

      cs_load_to(b, data, src_addr, BITFIELD_MASK(n), i * 4);
      cs_wait_slot(b, 0);
      cs_store(b, data, dst_addr, BITFIELD_MASK(n), i * 4);
   }
   cs_flush_stores(b);
}

/* 几何着色器各级的计算派发（VS 软件变体、count、pre-GS、主 GS）与细分链的软件顶点
 * 与外壳两段，由绘制接线（pan_cmdstream.c）按级调用。
 *  - stage：程序的身份。VS 软件变体是 VERTEX 阶段的程序（顶点属性靠 LD_ATTR，只有 VERTEX
 *    有），工作组 1×1×1、task 沿 Z 轴步进 1（上游 csf_launch_xfb 的取法）；GS 拆出的
 *    程序与外壳是 COMPUTE，task 取法照 csf_launch_grid。
 *  - res_stage：资源表与 FAU 取哪一级（VS 软件变体 VERTEX，GS 各程序 GEOMETRY）。
 *  - grid_addr 为 0 时 grid[] 是工作组数，调用方保证三维都不为 0（零工作组不发给硬件，
 *    在 CPU 侧跳过）。grid_addr 非 0 时工作组数在 GPU 内存里（setup 内核写的
 *    VkDispatchIndirectCommand，三个 32 位字），在等完上一级之后装进 JOB_SIZE_*，
 *    grid[] 不读。不用 RUN_COMPUTE_INDIRECT（上游 csf_launch_grid 的间接一支写明它会
 *    间歇挂住）：照那一支，COMPUTE 程序沿 X 轴、每 task 放一个核能同时运行的工作组数，
 *    多出来的由 JOB_SIZE 截住。工作组数为 0 时硬件不派发任何线程（setup 内核丢弃
 *    一笔绘制时写 0）。
 *  - 屏障：派发前 csf_xfb_barrier 补上一级的等待与缓存维护；派发后不等，记
 *    xfb_unsynced，由下一个作业之前补。这一级只写本次绘制新分的区域与 scratch，不会与
 *    前面未完成的作业冲突（写后读才要等）。 */
void
GENX(csf_launch_gs_compute)(struct panfrost_batch *batch,
                            mesa_shader_stage stage,
                            mesa_shader_stage res_stage, uint64_t shader,
                            unsigned work_reg_count, bool allow_merging,
                            const unsigned wg[3], const unsigned grid[3],
                            unsigned attribute_offset, uint64_t grid_addr)
{
   struct cs_builder *b = batch->csf.cs.builder;

   assert(grid_addr || (grid[0] && grid[1] && grid[2]));

   csf_xfb_barrier(batch);

   csf_emit_shader_regs_res(batch, stage, res_stage, shader);
   cs_move64_to(b, cs_sr_reg64(b, COMPUTE, TSD_0), batch->tls.gpu);
   cs_move32_to(b, cs_sr_reg32(b, COMPUTE, GLOBAL_ATTRIBUTE_OFFSET),
                attribute_offset);

   if (!grid_addr) {
      /* VERTEX 阶段的程序（VS 软件变体）照 csf_launch_xfb 取任务，GS 拆出的
       * COMPUTE 程序照 csf_launch_grid 取 */
      csf_run_compute_grid(batch, wg, allow_merging, grid,
                           stage == MESA_SHADER_VERTEX
                              ? CSF_COMPUTE_TASKS_ONE_PER_Z
                              : CSF_COMPUTE_TASKS_BY_THREAD_LIMIT,
                           work_reg_count);
   } else {
      struct panfrost_device *dev = pan_device(batch->ctx->base.screen);
      struct cs_index address = cs_reg64(b, 64);

      csf_emit_compute_wg(b, wg, allow_merging);
      cs_move64_to(b, address, grid_addr);
      cs_load_to(b, cs_sr_reg_tuple(b, COMPUTE, JOB_SIZE_X, 3), address,
                 BITFIELD_MASK(3), 0);
      cs_wait_slot(b, 0);

      if (stage == MESA_SHADER_VERTEX) {
         cs_run_compute(b, 1, MALI_TASK_AXIS_Z, cs_shader_res_sel(0, 0, 0, 0));
      } else {
         const unsigned threads_per_wg = wg[0] * wg[1] * wg[2];
         const unsigned max_thread_cnt = pan_compute_max_thread_count(
            &dev->kmod.dev->props, work_reg_count);

         cs_run_compute(b, MAX2(max_thread_cnt / threads_per_wg, 1),
                        MALI_TASK_AXIS_X, cs_shader_res_sel(0, 0, 0, 0));
      }
   }

   batch->csf.xfb_unsynced = true;
}

/* 软件顶点着色器读的两个绘制参数在 GPU 内存里（间接绘制命令）时，在派发之前用命令流
 * 把它们补进这一次派发读的状态，照 PanVK 的 cmd_gs_launch_chain 与
 * cmd_tess_launch_chain_indirect：
 *  - 起始顶点（带索引时是基准顶点）：软件变体的顶点号 = 索引（或线程号）+
 *    load_first_vertex，CPU 按 0 上传了这个 sysval（PAN_SYSVAL_VERTEX_INSTANCE_OFFSETS
 *    的第 4 个分量）；把命令里的那一字写进 sysval 的各个落点（batch 的
 *    first_vertex_sysval，最近一次发 VERTEX 阶段常量时记下，见 pan_cmdstream.c 的
 *    panfrost_emit_const_buf，所以调用方在发完软件变体的常量之后、发别的 VERTEX 常量
 *    之前调）；
 *  - 起始实例：加到每实例属性的偏移上，与间接 IDVS 绘制同一做法
 *    （csf_patch_instance_attribs），属性表是软件变体与 IDVS 共用的那一份。
 * 字的序号取 -1 表示命令里没有这一项，不补。r64～r65 是命令地址，r80～r81 暂存。 */
void
GENX(csf_patch_sw_vs_draw_params)(struct panfrost_batch *batch, uint64_t draw,
                                  int vertex_base_word, int instance_word)
{
   struct cs_builder *b = batch->csf.cs.builder;
   struct cs_index address = cs_reg64(b, 64);
   const unsigned nr_first_vertex_sysval = batch->nr_first_vertex_sysval;

   if (vertex_base_word >= 0 && nr_first_vertex_sysval) {
      struct cs_index value = cs_reg32(b, 80);
      struct cs_index dst = cs_reg64(b, 82);

      cs_move64_to(b, address, draw);
      cs_load32_to(b, value, address, vertex_base_word * 4);
      cs_wait_slot(b, 0);

      for (unsigned i = 0; i < nr_first_vertex_sysval; i++) {
         cs_move64_to(b, dst, batch->first_vertex_sysval[i]);
         cs_store32(b, value, dst, 0);
      }
      cs_flush_stores(b);
   }

   if (instance_word >= 0) {
      cs_move64_to(b, address, draw);
      cs_load_to(b, cs_sr_reg_tuple(b, IDVS, INSTANCE_OFFSET, 1), address,
                 BITFIELD_MASK(1), instance_word * 4);
      cs_wait_slot(b, 0);
      csf_patch_instance_attribs(batch, false);
   }
}

/* 细分链的顶点与外壳两段，由绘制接线在 panfrost_tess_chain_vs_hull（pan_tess.c）备好
 * 缓冲与两份参数之后调。
 *  - 参数：两个程序的着色器描述符与常量由调用方发好，资源表在这里发——软件顶点着色器
 *    取 VERTEX（顶点属性只有 VERTEX 有），外壳取 TESS_CTRL。
 *  - 第一段软件顶点着色器：工作组 1×1×1、网格（顶点数，实例数，1），每（顶点，实例）
 *    一个线程，把控制点写进 poly_vertex_params::output_buffer。程序为 0（顶点着色器
 *    没有输出、二进制为空）时跳过。
 *  - 第二段外壳：每补丁一个工作组、组宽 = 外壳声明的输出控制点数，网格（每实例补丁
 *    数，实例数，1）。
 *  - 间接补丁绘制（chain->indirect_draw 非 0）照 PanVK 的
 *    cmd_tess_launch_chain_indirect：先派发 setup 内核（libpan 的
 *    panlib_tess_setup_indirect），它按命令里的顶点数与实例数算补丁数、从细分 heap
 *    分外壳输出缓冲、坐标分配表、计数与软件顶点输出缓冲，写三段的工作组数。setup
 *    内核按 64 宽算软件顶点段的工作组数，这里的派发是 1×1×1 的组，所以照 PanVK 用命令
 *    流把命令的前两个字（顶点数、实例数）写进 vs 段的工作组数与
 *    poly_vertex_params::grid（越界保护读它）。起始顶点与起始实例按
 *    csf_patch_sw_vs_draw_params 补。
 *  - 段间等待与缓存维护照 csf_xfb_barrier：每次派发入口等上一段写完并失效缓存、出口
 *    记 xfb_unsynced。 */
void
GENX(csf_launch_tess_vs_hull)(struct panfrost_batch *batch,
                              const struct pan_tess_draw_plan *plan,
                              const struct pan_tess_chain *chain,
                              uint64_t vs_shader, unsigned vs_regs,
                              uint64_t hull_shader, unsigned hull_regs,
                              bool hull_merging, unsigned attribute_offset)
{
   const unsigned vs_wg[3] = {1, 1, 1};
   uint64_t vs_grid_addr = 0, hull_grid_addr = 0;

   if (chain->indirect_draw) {
      struct cs_builder *b = batch->csf.cs.builder;
      const uint64_t vs_wg_count = chain->wg_counts;

      hull_grid_addr = chain->wg_counts + PAN_TESS_WG_COUNT_STRIDE;
      vs_grid_addr = vs_wg_count;

      csf_xfb_barrier(batch);
      panlib_tess_setup_indirect(
         batch, panlib_1d(1), PANLIB_BARRIER_NONE, chain->index_buffer,
         chain->indirect_draw, chain->params, chain->vertex_params, vs_wg_count,
         hull_grid_addr, chain->wg_counts + 2 * PAN_TESS_WG_COUNT_STRIDE,
         chain->vs_outputs, chain->index_size, chain->index_range_el, 0);
      batch->csf.xfb_unsynced = true;
      csf_xfb_barrier(batch);

      /* 软件顶点段 1×1×1 的组：工作组数 = 命令里的（顶点数，实例数，1） */
      struct cs_index address = cs_reg64(b, 64);
      struct cs_index count = cs_reg_tuple(b, 80, 2);
      struct cs_index dst = cs_reg64(b, 82);
      struct cs_index one = cs_reg32(b, 84);

      cs_move64_to(b, address, chain->indirect_draw);
      cs_load_to(b, count, address, BITFIELD_MASK(2), 0);
      cs_wait_slot(b, 0);
      cs_move64_to(b, dst, vs_wg_count);
      cs_store(b, count, dst, BITFIELD_MASK(2), 0);
      cs_move32_to(b, one, 1);
      cs_store32(b, one, dst, 2 * sizeof(uint32_t));
      cs_move64_to(b, dst, chain->vertex_params);
      cs_store(b, count, dst, BITFIELD_MASK(2),
               offsetof(struct poly_vertex_params, grid));
      cs_flush_stores(b);

      GENX(csf_patch_sw_vs_draw_params)(batch, chain->indirect_draw,
                                        chain->vertex_base_word,
                                        chain->instance_word);
   }

   if (vs_shader) {
      GENX(csf_launch_gs_compute)(batch, MESA_SHADER_VERTEX,
                                  MESA_SHADER_VERTEX, vs_shader, vs_regs, true,
                                  vs_wg, plan->vs_grid, attribute_offset,
                                  vs_grid_addr);
   }

   GENX(csf_launch_gs_compute)(batch, MESA_SHADER_COMPUTE,
                               MESA_SHADER_TESS_CTRL, hull_shader, hull_regs,
                               hull_merging, plan->hull_wg, plan->hull_grid, 0,
                               hull_grid_addr);
}

/* ---- 细分器内核的派发 ---- */

/* 细分器内核的两个派发包装。放在本文件而不是 pan_tess.c：本文件按架构编译、已
 * include pan_precomp.h；pan_tess.c 在 meson 的 files_panfrost 里按中性编译（不带
 * -DPAN_ARCH），#if PAN_ARCH >= 10 的段放在那里会被整段排除，产物里查不到符号。
 * 包装名带 GENX（展开成带架构后缀的符号）：本文件按
 * v10 / v12 / v13 编三份，普通名字会在最终链接时撞成重复符号；声明在 pan_tess.h 的
 * 按架构守卫段里。 */

/* 内核名只用于日志：参数换算选出的三个域各对应一个预编译程序 */
static const char *
pan_tess_kernel_name(enum pan_tess_kernel kernel)
{
   switch (kernel) {
   case PAN_TESS_KERNEL_ISOLINE:
      return "panlib_tess_isoline";
   case PAN_TESS_KERNEL_TRI:
      return "panlib_tess_tri";
   case PAN_TESS_KERNEL_QUAD:
      return "panlib_tess_quad";
   default:
      return "unknown";
   }
}

/* 预编译程序自己的线程栈（预编译产物里的 tls_size，每线程字节数）。取自预编译表而
 * 不是已上传的缓存项：本批第一次派发才上传，取块时缓存项可能还是空的。 */
static unsigned
pan_precomp_own_tls(const struct panfrost_device *dev,
                    enum libpan_shaders_program prog)
{
   const struct bifrost_precompiled_kernel_info *info =
      (const void *)dev->precomp_cache->programs[prog];

   return info->info.tls_size;
}

bool
GENX(csf_tess_take_stack)(struct panfrost_batch *batch,
                          const struct pan_tess_chain *chain,
                          unsigned draw_tls)
{
   static const enum libpan_shaders_program kernel_prog[] = {
      [PAN_TESS_KERNEL_ISOLINE] = PANLIB_TESS_ISOLINE,
      [PAN_TESS_KERNEL_TRI] = PANLIB_TESS_TRI,
      [PAN_TESS_KERNEL_QUAD] = PANLIB_TESS_QUAD,
   };
   struct panfrost_device *dev = pan_device(batch->ctx->base.screen);

   /* 细分链的两种预编译内核：本笔域的细分器（计数与写域点两段是同一个程序）与
    * 前缀和。枚举之外的内核没有程序，派发处按没有预编译程序拒绝，这里不计。 */
   unsigned kernels = pan_precomp_own_tls(dev, PANLIB_TESS_PREFIX_SUM);

   if ((unsigned)chain->kernel < ARRAY_SIZE(kernel_prog))
      kernels =
         MAX2(kernels, pan_precomp_own_tls(dev, kernel_prog[chain->kernel]));

   const unsigned need = MAX2(kernels, draw_tls);

   if (need == 0)
      return true;

   /* 先计入 stack_size 再取块：panfrost_batch_get_scratchpad 按请求与 stack_size 中
    * 大的一个建块，之后各内核派发（emit_tls）与批提交按不大于它的请求取，都沿用这
    * 一块。已有块小于这次所需时按 pan_batch_mem.h 另建一块换上，已派发的作业留用
    * 旧块。 */
   const unsigned stack_before = batch->stack_size;

   batch->stack_size = MAX2(batch->stack_size, need);

   if (panfrost_batch_get_scratchpad(batch, need, dev->thread_tls_alloc,
                                     dev->core_id_range))
      return true;

   /* 取不到（显存不足）：这一笔没有作业进批次，stack_size 退回，批提交不必再按本笔
    * 的大块取。拒绝写原因：对象（批次的线程栈块）、字段与取值（细分内核与派发程序
    * 各自的每线程字节数、批次栈、整块字节数）。建分配失败的返回码在
    * panfrost_batch_get_temp_mem 写的那一行。 */
   batch->stack_size = stack_before;

   static unsigned fail_counter;
   const unsigned nfail = p_atomic_inc_return(&fail_counter);
   if (nfail <= 16 || (nfail % 64) == 0) {
      mesa_loge("panfrost: tessellation draw skipped: batch #%llu thread local"
                " storage block NOT allocated (tessellation kernels %u bytes"
                " per thread, dispatch programs %u bytes per thread, batch"
                " stack %u bytes per thread, %u bytes in all); the draw is"
                " dropped as out of video memory (failure %u)",
                (unsigned long long)batch->seqnum, kernels, draw_tls,
                stack_before,
                pan_get_total_stack_size(MAX2(need, stack_before),
                                         dev->thread_tls_alloc,
                                         dev->core_id_range),
                nfail);
   }
   return false;
}

/* 派发失败与参数越界写原因：对象（哪个内核）、字段与取值（模式、补丁数、参数地址）。
 * 同一原因只在头 16 次与之后每 64 次写一行，避免日志被重复行占满 */
void
GENX(panfrost_tess_launch_kernel)(struct panfrost_batch *batch,
                                  enum pan_tess_kernel kernel,
                                  enum poly_tess_mode mode, unsigned nr_patches,
                                  uint64_t params, uint64_t grid_addr)
{
   /* 0 个补丁没有可细分的输入，派生多少工作组都是空转。这不是拒绝：绘制本身没有
    * 输出，调用方按补丁总数算出来的就是 0。补丁数在 GPU 内存里（grid_addr 非 0）
    * 时由 setup 内核写的工作组数决定，CPU 不判 */
   if (nr_patches == 0 && !grid_addr)
      return;

   const char *name = pan_tess_kernel_name(kernel);

   /* 模式只有两个取值：只数索引，或按前缀和写索引。别的值在核心里落到"非 0 即按
    * 计数写"的分支上，会把一次计数的段变成写段，排序一错就是读空缓冲 */
   if ((unsigned)mode > POLY_TESS_MODE_WITH_COUNTS) {
      static unsigned bad_counter;
      const unsigned nbad = p_atomic_inc_return(&bad_counter);
      if (nbad <= 16 || (nbad % 64) == 0) {
         mesa_loge("panfrost: tess %s NOT dispatched (failure %u): mode %u"
                   " is not a poly_tess_mode (0 counts, %u with counts),"
                   " %u patches",
                   name, nbad, (unsigned)mode,
                   (unsigned)POLY_TESS_MODE_WITH_COUNTS, nr_patches);
      }
      return;
   }

   if (params == 0) {
      static unsigned fail_counter;
      const unsigned nfail = p_atomic_inc_return(&fail_counter);
      if (nfail <= 16 || (nfail % 64) == 0) {
         mesa_loge("panfrost: tess kernel %s NOT dispatched (failure %u): no"
                   " poly_tess_params address (mode %u, %u patches)",
                   name, nfail, (unsigned)mode, nr_patches);
      }
      return;
   }

   /* 线程栈块已在本笔第一个作业派发之前按内核自己的 tls_size 取好
    *（GENX(csf_tess_take_stack)），这里经 emit_tls 按同一个请求取到的就是那一块。
    *
    * 每补丁一个线程，工作组宽度编在内核里（PAN_TESS_KERNEL_WG_SIZE），最后一个
    * 工作组多出来的线程由内核按 p->nr_patches 挡掉。工作组数在 GPU 内存里时先装进
    * JOB_SIZE_*（照 PanVK 的 tess_launch_tessellator_indirect），派发入口见到
    * dynamic_count 不再写它 */
   struct panlib_precomp_grid grid;

   if (grid_addr) {
      struct cs_builder *b = batch->csf.cs.builder;
      struct cs_index address = cs_reg64(b, 64);

      cs_move64_to(b, address, grid_addr);
      cs_load_to(b, cs_sr_reg_tuple(b, COMPUTE, JOB_SIZE_X, 3), address,
                 BITFIELD_MASK(3), 0);
      cs_wait_slot(b, 0);
      grid = panlib_dynamic_csf();
   } else {
      grid = panlib_1d(DIV_ROUND_UP(nr_patches, PAN_TESS_KERNEL_WG_SIZE));
   }

   /* 参数与模式的排布由预编译产物那一侧给出（mesa/pregen/libpan_shaders_v10.h），
    * 这里不另写一份：宏把两个字段按产物布局打包，再交给 panfrost_launch_precomp */
   switch (kernel) {
   case PAN_TESS_KERNEL_ISOLINE:
      panlib_tess_isoline(batch, grid, PANLIB_BARRIER_NONE, params, mode);
      break;
   case PAN_TESS_KERNEL_TRI:
      panlib_tess_tri(batch, grid, PANLIB_BARRIER_NONE, params, mode);
      break;
   case PAN_TESS_KERNEL_QUAD:
      panlib_tess_quad(batch, grid, PANLIB_BARRIER_NONE, params, mode);
      break;
   default: {
      /* 选内核的是参数换算，越界在那里已经拒绝；这里再挡一次，避免把一次绘制
       * 静默地变成另一种域的输出 */
      static unsigned bad_counter;
      const unsigned nbad = p_atomic_inc_return(&bad_counter);
      if (nbad <= 16 || (nbad % 64) == 0) {
         mesa_loge("panfrost: tess kernel NOT dispatched (failure %u):"
                   " kernel %u has no precompiled program (mode %u, %u"
                   " patches)",
                   nbad, (unsigned)kernel, (unsigned)mode, nr_patches);
      }
      break;
   }
   }
}

void
GENX(panfrost_tess_launch_prefix_sum)(struct panfrost_batch *batch,
                                      uint64_t params, uint64_t c_prims,
                                      uint64_t c_invs,
                                      uint32_t increment_stats)
{
   if (params == 0) {
      /* 与派发内核同一口径：写对象、字段与取值，限频 */
      static unsigned fail_counter;
      const unsigned nfail = p_atomic_inc_return(&fail_counter);
      if (nfail <= 16 || (nfail % 64) == 0) {
         mesa_loge("panfrost: tess prefix sum NOT dispatched (failure %u): no"
                   " poly_tess_params address",
                   nfail);
      }
      return;
   }

   /* 一次一个工作组：内核自己按 p->nr_patches 扫完计数，再由 0 号线程按总数从
    * heap 分索引缓冲、写输出绘制参数的五个字 */
   panlib_tess_prefix_sum(batch, panlib_1d(1), PANLIB_BARRIER_NONE, params,
                          c_prims, c_invs, increment_stats);
}

/* 细分三段——细分器计数 → 前缀和 → 细分器写域点，由绘制接线
 * 在 GENX(csf_launch_tess_vs_hull) 派发完顶点与外壳两段之后调。
 *  - 第 3、5 段都是细分器内核，程序由 chain->kernel 选，第 3 段只数每个补丁的索引数
 *   （POLY_TESS_MODE_COUNT），第 5 段按前缀和写下的位置生成域点与 u32 索引
 *   （POLY_TESS_MODE_WITH_COUNTS），网格每补丁一个线程；第 4 段前缀和一次一个工作组，
 *    把计数就地改写为包含式前缀和、从 heap 分 u32 索引缓冲并写输出绘制参数（五个字按
 *    VkDrawIndexedIndirectCommand 排：索引数、实例数 1、首个索引、0、0）。后面的
 *    rast 段或几何链按这五个字在 GPU 上接着画，CPU 不读回。
 *  - 间接补丁绘制时两段细分器的工作组数取 setup 内核写的那一份
 *   （chain->wg_counts 的第 3 项）。
 *  - 段间等待与缓存维护照 csf_launch_gs_compute 的口径：每段派发前 csf_xfb_barrier，
 *    派发后记 xfb_unsynced。
 *  - 统计取自链上的三格（查询进行中才有，没有查询时都是 0，内核不进累加分支）。
 *  - 直接绘制时 0 个补丁连前缀和一起跳过（计划为 OK 时补丁总数至少 1，这里再挡一次）；
 *    间接绘制时补丁数在 GPU 上，三段照发，setup 内核写的 0 工作组让细分器不派发线程、
 *    前缀和写出 0 个索引。 */
void
GENX(csf_launch_tess_tessellator)(struct panfrost_batch *batch,
                                  const struct pan_tess_draw_plan *plan,
                                  const struct pan_tess_chain *chain)
{
   const uint64_t grid_addr =
      chain->indirect_draw ? chain->wg_counts + 2 * PAN_TESS_WG_COUNT_STRIDE
                           : 0;

   if (plan->patch_count == 0 && !grid_addr)
      return;

   csf_xfb_barrier(batch);
   GENX(panfrost_tess_launch_kernel)(batch, chain->kernel, POLY_TESS_MODE_COUNT,
                                     plan->patch_count, chain->params,
                                     grid_addr);
   batch->csf.xfb_unsynced = true;

   csf_xfb_barrier(batch);
   GENX(panfrost_tess_launch_prefix_sum)(batch, chain->params,
                                         chain->c_primitives,
                                         chain->c_invocations,
                                         chain->increment_stats);
   batch->csf.xfb_unsynced = true;

   csf_xfb_barrier(batch);
   GENX(panfrost_tess_launch_kernel)(batch, chain->kernel,
                                     POLY_TESS_MODE_WITH_COUNTS,
                                     plan->patch_count, chain->params,
                                     grid_addr);
   batch->csf.xfb_unsynced = true;
}

/* 细分链的 rast 段（第 6 段，域着色器绘制），由绘制接线在
 * GENX(csf_launch_tess_tessellator) 之后调。域着色器的硬件变体（pan_tess.c 的
 * panfrost_tes_compile，按编译键、点模式与像素着色器读不读图元编号缓存）已由调用方
 * 换进 VERTEX 的程序槽，程序描述符与常量也发好；本段与 csf_launch_draw /
 * csf_launch_gs_rast 同一分工：状态发射在 csf_emit_draw_state，这里只装本段自己的
 * 寄存器并发 RUN_IDVS。
 *  - 资源表取 MESA_SHADER_TESS_EVAL 阶段（csf_emit_draw_state 的 vs_res_stage）：
 *    域着色器的 UBO / 纹理 / 采样器绑在 TESS_EVAL（d3d10umd 按阶段绑），与几何链
 *    的 rast 取 GEOMETRY 同型；程序本身走 batch->rsd[VERTEX]，位置 / varying 两个
 *    程序与 point size 的选择都由 csf_emit_draw_state 按 info->mode 与编译产物取。
 *  - 索引缓冲是细分 heap 里的 u32 索引：基址取 chain->heap_base（pan_tess.c 的
 *    panfrost_tess_batch_heap 返回、chain 组装处填进 pan_tess_chain::heap_base），
 *    经 batch->indices 由 csf_emit_draw_state 装进 INDEX_BUFFER；大小取 heap 整块
 *    （PANFROST_TESS_HEAP_SIZE，pan_tess.h）：索引缓冲在 heap 里的偏移由首个索引
 *    （输出绘制参数第三个字，按 u32 元素计）给出，从 heap 起点起算不会越过末尾
 *    （与 Vulkan 细分 README 的"直接绘制的细分链"同口径）。图元重启关由调用方的
 *    info->primitive_restart 为假落进 TILER_FLAGS：细分器写的索引里没有分隔值，
 *    全 1 会被当成顶点号。
 *  - 计数从输出绘制参数读（chain->out_draws，前缀和 GPU 写、CPU 不读回）：头三个
 *    字是索引数、实例数、首个索引，第四个字是顶点偏移（前缀和写 0），照
 *    csf_launch_gs_rast 的 draw_params 一支四个字一起装进 INDEX_COUNT 起的四个
 *    寄存器，cs_wait_slot 等装完再发 RUN_IDVS；INSTANCE_OFFSET 恒 0。
 *
 *    索引数那一格已经含全部实例：细分器把每个实例的每个补丁都写进同一份索引缓冲
 *    （索引值是全局补丁号 × 每补丁上限 + 补丁内顶点号），前缀和填 nr_patches 用的
 *    也是展开后的补丁总数。实例数因此必须是 1——增量绘制按实例重复消费整段索引，
 *    填 N 会把同一批图元画成 N 倍（像素值不变，tiler 看到的图元、遮挡查询与顶点
 *    调用都翻倍，接上流输出后记录数直接 N 倍）。实例化与起始实例在细分链上只剩两
 *    个消费点：软件顶点与外壳的网格按计划展开（pan_tess_plan.h 的 hull_grid[1]）、
 *    逐实例数据的取数从起始实例起（加在属性描述符的偏移上，panfrost_emit_vertex_data），
 *    两处都在本段之外；IDVS 的实例计数与起始实例没有别的消费者，取前缀和写下的
 *    1 与 0 就是细分要的口径。
 *  - 入口先 csf_xfb_barrier：第 5 段出口记了 xfb_unsynced，域点与 u32 索引刚由
 *    细分器写完，读之前等它写完并失效缓存。本段的 IDVS 不写流输出（细分带流输出
 *    的形态整次不画），派发后不记 xfb_unsynced，与 csf_launch_draw 相同。 */
void
GENX(csf_launch_tess_rast)(struct panfrost_batch *batch,
                           const struct pipe_draw_info *info,
                           unsigned drawid_offset,
                           const struct pan_tess_chain *chain)
{
   struct cs_builder *b = batch->csf.cs.builder;

   csf_xfb_barrier(batch);

   /* csf_emit_draw_state 按 info->index_size 发 INDEX_BUFFER 寄存器 */
   batch->indices = chain->heap_base;

   uint32_t flags_override =
      csf_emit_draw_state(batch, info, drawid_offset, MESA_SHADER_TESS_EVAL);
   struct cs_index drawid = csf_emit_draw_id_register(batch, drawid_offset);

   /* 输出绘制参数读四个字（索引数、实例数、首个索引、顶点偏移），装进 INDEX_COUNT
    * 起的四个寄存器：实例数那一格是 1，索引数那一格已含全部实例（见上一条）。 */
   struct cs_index address = cs_reg64(b, 64);
   cs_move64_to(b, address, chain->out_draws);
   cs_load_to(b, cs_sr_reg_tuple(b, IDVS, INDEX_COUNT, 4), address,
              BITFIELD_MASK(4), 0);
   cs_wait_slot(b, 0);

   /* 起始实例这一格没有消费者：逐实例数据的取数偏移只有软件顶点着色器读
    *（属性描述符的偏移，panfrost_emit_vertex_data），本段写 0 与前缀和一致 */
   cs_move32_to(b, cs_sr_reg32(b, IDVS, INSTANCE_OFFSET), 0);
   cs_move32_to(b, cs_sr_reg32(b, IDVS, INDEX_BUFFER_SIZE),
                PANFROST_TESS_HEAP_SIZE);

   csf_run_idvs_for_tds(batch, flags_override, drawid);
}

/* count 缓冲的前缀和。用 libpan 的预生成程序 panlib_gs_prefix_sum
 *（geometry.cl，工作组 PAN_GS_WG_SIZE），每个工作组扫一列：网格 x = count_words，
 * 按 geometry params 里的 count_buffer / input_primitives / count_buffer_stride 就地把
 * count 着色器写的每图元输出数换算成包含式前缀和，poly 的 poly_previous_xfb_primitives
 * 读它得到每个图元的起始位置。
 *  - 屏障：上一级 count 着色器刚在 GPU 上写过同一块缓冲（csf_launch_gs_compute 派发后
 *    记 xfb_unsynced），派发前由 csf_xfb_barrier 等它写完并清 / 失效缓存；派发后不等，
 *    记 xfb_unsynced，由 pre-GS（读总数）、主 GS（读每个图元的基址）与 rast（读 xfb_verts）
 *    之前补。这是本次实现的派发链里唯一一处由非 csf_launch_gs_* 的派发点负责的边界。
 *  - 这个程序不读资源表（SRT_0 = 0），参数走 FAU，TLS / WLS 由 launch_precomp 按程序
 *    自己的大小取，所以不占 ctx->prog[]，也不需要 GEOMETRY 阶段的资源。 */
void
GENX(csf_gs_prefix_sum)(struct panfrost_batch *batch, unsigned words,
                        uint64_t geometry_params)
{
   assert(words > 0 && geometry_params);

   csf_xfb_barrier(batch);

   panlib_gs_prefix_sum(batch, panlib_1d(words), PANLIB_BARRIER_NONE,
                        geometry_params);

   batch->csf.xfb_unsynced = true;
}

/* 输入装配统计内核，照 PanVK 的 emit_ia_stats（csf/panvk_vX_cmd_draw.c）：带图元
 * 重启时 panlib_increment_ia_restart 只处理一个工作组，按一个工作组派发；不带重启时
 * panlib_increment_ia 只要一个线程。
 *  - 屏障：内核对计数缓冲做读改写，不是原子操作，不能与同批里还在运行的另一个写者
 *   （上一笔的输入装配统计、pre-GS、细分器与细分前缀和）重叠；它还读 draw，间接
 *    绘制的 draw 可能由同批之前的计算或命令流刚写。派发前 csf_xfb_barrier 补上一级
 *    的等待与缓存维护，派发后记 xfb_unsynced，由下一个读写者补（查询快照的拷贝
 *    csf_emit_copy_words 总是先等）。
 *  - 内核不读资源表，参数走 FAU，线程栈与共享内存由 launch_precomp 按程序自己的
 *    大小取，不占 ctx->prog[]。 */
void
GENX(csf_launch_ia_stats)(struct panfrost_batch *batch,
                          const struct pan_ia_stats_addrs *a,
                          const struct pan_ia_stats_draw *d)
{
   csf_xfb_barrier(batch);

   if (d->restart) {
      panlib_increment_ia_restart(
         batch, panlib_1d(1), PANLIB_BARRIER_NONE, a->ia_vertices,
         a->ia_primitives, a->vs_invocations, a->prims_a, a->prims_b, d->draw,
         d->index_buffer, d->index_buffer_range_el, d->restart_index,
         d->index_size_B, d->prim, d->verts_per_patch);
   } else {
      panlib_increment_ia(batch, panlib_1d(1), PANLIB_BARRIER_NONE,
                          a->ia_vertices, a->ia_primitives, a->vs_invocations,
                          a->prims_a, a->prims_b, d->draw, d->prim,
                          d->verts_per_patch);
   }

   batch->csf.xfb_unsynced = true;
}

/* 几何链在 GPU 上定数量的两段，照 PanVK 的 cmd_gs_launch_chain（csf/panvk_vX_cmd_gs.c）：
 *  - 图元重启时先发展开内核（一个工作组）：读 unroll_in_draw（索引数、实例数、首个
 *    索引、基准顶点、起始实例），按切断值切段、按原拓扑取窗，展开成分解后的列表写进
 *    heap，写 unroll_out_draw（展开后的索引数、实例数、首个索引的偏移、基准顶点）。
 *    D3D 恒首顶点为激发顶点（flatshade_first = 1，与
 *    panfrost_nir_lower_poly_intrinsics 把 load_provoking_last 换成 0 一致）。直接绘制
 *    时 CPU 填的命令里首个索引是 0（索引缓冲地址已含起始索引）；间接绘制时命令就是
 *    应用的参数缓冲，索引缓冲地址是缓冲起点；
 *  - setup 内核（一个工作组）按绘制命令填 poly_vertex_params（网格、索引缓冲、输出
 *    缓冲）与 poly_geometry_params（网格、input_primitives、rast 的绘制参数、count
 *    缓冲与输出索引缓冲），缓冲从 unroll_heap_desc 指的 heap 分，两份工作组数写进
 *    unroll_wg（+0 软件顶点段，+16 几何段）。直接绘制带重启时 heap 是每批 heap 上
 *    CPU 按上界切的一段，派发按 CPU 的上界、越界线程由程序丢掉；数量在 GPU 内存里时
 *   （plan->dynamic）heap 是本批的细分 heap，各级按 unroll_wg 派发。
 * 索引缓冲的可用项数：展开内核按应用缓冲从起点起的项数，setup 内核读展开后的索引时按
 * 整段 heap 的项数（展开后的索引落在 heap 内）。 */
void
GENX(csf_gs_setup)(struct panfrost_batch *batch,
                   const struct panfrost_gs_plan *p)
{
   const uint32_t size_B = p->index_size;

   assert((p->restart || p->dynamic) && p->unroll_heap_desc);

   if (p->restart) {
      csf_xfb_barrier(batch);
      panlib_gs_unroll_restart(batch, panlib_1d(1), PANLIB_BARRIER_NONE,
                               p->unroll_heap_desc, p->ib_gpu, p->unroll_in_draw,
                               p->unroll_out_draw, p->restart_index,
                               p->ib_range_el, util_logbase2(size_B), 1,
                               (uint32_t)p->draw_mode, 0);
      batch->csf.xfb_unsynced = true;
   }

   const uint64_t ib = p->restart ? p->unroll_heap : p->ib_gpu;
   const uint32_t ib_range =
      p->restart ? (size_B ? p->unroll_heap_size / size_B : 0) : p->ib_range_el;

   csf_xfb_barrier(batch);
   panlib_gs_setup_indirect(batch, panlib_1d(1), PANLIB_BARRIER_NONE, ib,
                            p->restart ? p->unroll_out_draw : p->unroll_in_draw,
                            p->vertex_params, p->geometry_params,
                            p->unroll_heap_desc, p->unroll_wg,
                            p->unroll_wg + 16, p->outputs, size_B, ib_range,
                            (uint32_t)p->in_mode, (int)p->gs_prefix_sum,
                            p->gs_max_indices, p->gs_shape,
                            /* 每个补丁的控制点数：gallium 的几何路径没有未细分
                             * 的补丁输入（补丁由细分链消费，in_mode 不是补丁），
                             * 填 0。 */
                            0);
   batch->csf.xfb_unsynced = true;
}

/* 几何着色器的 rast 绘制（IDVS，rast VS 逐个输出顶点重新运行 GS）。
 *  - 顶点着色器寄存器（资源表 / FAU）取 GEOMETRY 阶段（csf_emit_draw_state 的 vs_res_stage）；
 *    程序本身是 batch->rsd[VERTEX]，调用方已换成 rast。
 *  - draw_params != 0：参数从 poly_geometry_params.draw 读（poly_indirect_draw，与
 *    VkDraw[Indexed]IndirectCommand 同排布），读法同 csf_launch_draw_indirect_args：
 *    cs_load_to → cs_wait_slot(b, 0) → RUN_IDVS。数量在 CPU 上已知的绘制由 CPU 写好
 *    这一处（poly_geometry_params_set_draw），间接绘制与图元重启由 setup 内核在 GPU 上
 *    写（pan_gs.c 的 panlib_gs_setup_indirect 一路）。
 *  - draw_params == 0：用 CPU 算的 count / instances 直接画（RK_GS_DEBUG 的
 *    PANFROST_GS_DEBUG_DIRECT 位，排障用）。
 *  - 派发前 csf_xfb_barrier：等主 GS / VS 软件变体写完索引缓冲与顶点输出缓冲。
 *  - rast 的 XFB 写发生在这次 IDVS 里。带流输出，或数量在 GPU 上且转交原子
 *    返回值时，派发后记 xfb_unsynced（wait_after），由下一个作业之前补等待与
 *    缓存维护（见 csf_xfb_barrier）；后者防止下一次 setup / 细分分配覆盖转交区。 */
void
GENX(csf_launch_gs_rast)(struct panfrost_batch *batch,
                         const struct pipe_draw_info *info,
                         unsigned drawid_offset, uint64_t draw_params,
                         uint64_t index_buffer, unsigned index_buffer_size,
                         unsigned count, unsigned instances, bool wait_after)
{
   struct cs_builder *b = batch->csf.cs.builder;

   csf_xfb_barrier(batch);

   batch->indices = info->index_size ? index_buffer : 0;

   uint32_t flags_override =
      csf_emit_draw_state(batch, info, drawid_offset, MESA_SHADER_GEOMETRY);
   struct cs_index drawid = csf_emit_draw_id_register(batch, drawid_offset);

   if (draw_params) {
      struct cs_index address = cs_reg64(b, 64);
      cs_move64_to(b, address, draw_params);

      if (info->index_size) {
         /* index count, instance count, first index, vertex offset (0) */
         cs_load_to(b, cs_sr_reg_tuple(b, IDVS, INDEX_COUNT, 4), address,
                    BITFIELD_MASK(4), 0);
      } else {
         /* vertex count, instance count; first vertex → VERTEX_OFFSET */
         cs_load_to(b, cs_sr_reg_tuple(b, IDVS, INDEX_COUNT, 2), address,
                    BITFIELD_MASK(2), 0);
         cs_move32_to(b, cs_sr_reg32(b, IDVS, INDEX_OFFSET), 0);
         cs_load_to(b, cs_sr_reg_tuple(b, IDVS, VERTEX_OFFSET, 1), address,
                    BITFIELD_MASK(1), 2 * sizeof(uint32_t));
      }

      cs_wait_slot(b, 0);
   } else {
      cs_move32_to(b, cs_sr_reg32(b, IDVS, INDEX_COUNT), count);
      cs_move32_to(b, cs_sr_reg32(b, IDVS, INSTANCE_COUNT), instances);
      cs_move32_to(b, cs_sr_reg32(b, IDVS, INDEX_OFFSET), 0);
      cs_move32_to(b, cs_sr_reg32(b, IDVS, VERTEX_OFFSET), 0);
   }

   cs_move32_to(b, cs_sr_reg32(b, IDVS, INSTANCE_OFFSET), 0);
   cs_move32_to(b, cs_sr_reg32(b, IDVS, INDEX_BUFFER_SIZE),
                info->index_size ? index_buffer_size : 0);

   csf_run_idvs_for_tds(batch, flags_override, drawid);

   /* rast VS 写流输出，或动态绘制的
    * 主 GS → rast 原子转交区可能被下一笔 heap 分配覆盖时，片元作业 /
    * 下一次绘制之前要等 IDVS 写完并失效缓存。 */
   if (wait_after)
      batch->csf.xfb_unsynced = true;
}

#define POSITION_FIFO_SIZE (64 * 1024)

static enum drm_panthor_group_priority
get_panthor_group_priority(struct panfrost_context *ctx)
{
   if (ctx->flags & PIPE_CONTEXT_REALTIME_PRIORITY)
      return PANTHOR_GROUP_PRIORITY_REALTIME;
   else if (ctx->flags & PIPE_CONTEXT_HIGH_PRIORITY)
      return PANTHOR_GROUP_PRIORITY_HIGH;
   else if (ctx->flags & PIPE_CONTEXT_LOW_PRIORITY)
      return PANTHOR_GROUP_PRIORITY_LOW;

   return PANTHOR_GROUP_PRIORITY_MEDIUM;
}

#ifdef _WIN32
/* drm 枚举（LOW=0..REALTIME=3）与 WDDM 单值位一一对应
 *（pan_kmod.h 的 pan_kmod_group_allow_priority_flags；HIGH/RT 原值透传，被拒回
 * -EACCES，见 pan_wddm_kmod.h 提交层一节的返回值约定） */
static enum pan_kmod_group_allow_priority_flags
csf_wddm_group_priority(enum drm_panthor_group_priority priority)
{
   STATIC_ASSERT(PAN_KMOD_GROUP_ALLOW_PRIORITY_LOW ==
                 (1u << PANTHOR_GROUP_PRIORITY_LOW) &&
                 PAN_KMOD_GROUP_ALLOW_PRIORITY_REALTIME ==
                 (1u << PANTHOR_GROUP_PRIORITY_REALTIME));

   return (enum pan_kmod_group_allow_priority_flags)(1u << priority);
}
#endif

static enum pipe_reset_status
get_device_reset_status(struct pipe_context *pctx)
{
   struct panfrost_context *ctx = pan_context(pctx);

#ifdef _WIN32
   /* 本设备的内核调用回过 STATUS_DEVICE_REMOVED（例如停设备后
    * 建分配）就按丢失报，不等提交失败：静止的画面可能不再提交，而栅栏在停设备后
    * 可能既不到点也不饱和，前端的检查点只能从这里知道 */
   if (pan_wddm_kmod_dev_is_removed(pan_device(pctx->screen)->kmod.dev))
      update_reset_status(ctx, PIPE_UNKNOWN_CONTEXT_RESET,
                          "kernel-device-removed");
#endif

   /* 读走即清（pan_sync_account.h 的 pan_csf_reset_take）：同一次复位只报一次 */
   return pan_csf_reset_take(&ctx->csf.reset_status);
}

/* 放掉上下文持有的 BO 并把指针与句柄清零。组与 tiler heap 由调用方先销毁。
 * 拆上下文与建上下文的失败路径共用：清零之后重建失败的上下文不留悬空指针，
 * 再次拆也不会重复释放 */
static void
csf_release_context_objects(struct panfrost_context *ctx)
{
   panfrost_bo_unreference(ctx->csf.tmp_geom_bo);
   panfrost_bo_unreference(ctx->csf.heap.desc_bo);
   panfrost_bo_unreference(ctx->csf.tiler_oom_handler.cs_bo);
   panfrost_bo_unreference(ctx->csf.tiler_oom_handler.save_bo);
   ctx->csf.tmp_geom_bo = NULL;
   ctx->csf.heap.desc_bo = NULL;
   ctx->csf.tiler_oom_handler.cs_bo = NULL;
   ctx->csf.tiler_oom_handler.save_bo = NULL;
   ctx->csf.tiler_oom_handler.length = 0;
   ctx->csf.group_handle = 0;
   ctx->csf.heap.handle = 0;
}

int
GENX(csf_init_context)(struct panfrost_context *ctx)
{
   struct panfrost_screen *screen = pan_screen(ctx->base.screen);
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   struct drm_panthor_queue_create qc[] = {{
      .priority = 1,
      .ringbuf_size = 64 * 1024,
   }};
   /* init 批已经交到 GPU：之后的失败不能当场放 init 命令流的 BO */
   bool init_submitted = false;

#ifdef _WIN32
   /* 本上下文自己的一条 monitored fence（提交完成点等它）。首次
    * 建上下文时建（holder 带引用计数，快照可持住它），重建时沿用（点是这条
    * fence 上的值，与组无关）；设备丢失时等待由 pan_fence.c 判成失败。无法创建
    * 就不能报完成，直接失败 */
   if (!ctx->fence_holder) {
      ctx->fence_holder = panfrost_fence_holder_create(dev);

      if (!ctx->fence_holder) {
         mesa_loge("panfrost: context fence create failed; the context cannot "
                   "report submission completion");
         return -1;
      }
      ctx->fence = ctx->fence_holder->fence;
      ctx->point = 0;
   }
#endif

   struct drm_panthor_group_create gc = {
      .compute_core_mask = screen->compute_core_mask,
      .fragment_core_mask = screen->fragment_core_mask,
      .tiler_core_mask = 1,
      .max_compute_cores = util_bitcount64(screen->compute_core_mask),
      .max_fragment_cores = util_bitcount64(screen->fragment_core_mask),
      .max_tiler_cores = 1,
      .priority = get_panthor_group_priority(ctx),
      .queues = DRM_PANTHOR_OBJ_ARRAY(ARRAY_SIZE(qc), qc),
      .vm_id = pan_kmod_vm_handle(dev->kmod.vm),
   };

#ifdef _WIN32
   /* 组 = 一个 WDDM 上下文（CreateContextVirtual）。字段取自
    * gc/qc：三个 mask 与 max_*_cores 原样复制、qc[0] → queues[0]、priority
    * 0..3 换单值位；vm_id 无对应（hDevice 隐含进程 VM，见 pan_wddm_kmod.h 的
    * pan_wddm_group_params）。
    * HIGH/RT 被拒返回 -EACCES 时不降级重试（Linux 无特权同样失败，行为对齐） */
   struct pan_wddm_group_params wgp = {
      .group_priority = csf_wddm_group_priority(gc.priority),
      .queue_count = ARRAY_SIZE(qc),
      .queues[0].priority = qc[0].priority,
      .queues[0].ringbuf_size = qc[0].ringbuf_size,
      .compute_mask = gc.compute_core_mask,
      .fragment_mask = gc.fragment_core_mask,
      .tiler_mask = gc.tiler_core_mask,
      .max_compute_cores = gc.max_compute_cores,
      .max_fragment_cores = gc.max_fragment_cores,
      .max_tiler_cores = gc.max_tiler_cores,
   };

   int ret = csf_wddm_group_create(dev, &wgp, &gc.group_handle);
   if (ret)
      mesa_loge("csf_wddm_group_create failed (ret=%d)", ret);
#else
   int ret =
      pan_kmod_ioctl(panfrost_device_fd(dev), DRM_IOCTL_PANTHOR_GROUP_CREATE,
                     &gc);
#endif

   if (ret)
      goto err_group_create;

   ctx->csf.group_handle = gc.group_handle;

   struct drm_panthor_group_destroy gd = {
      .group_handle = ctx->csf.group_handle,
   };

   /* Get tiler heap */
   struct drm_panthor_tiler_heap_create thc = {
      .vm_id = pan_kmod_vm_handle(dev->kmod.vm),
      .chunk_size = pan_screen(ctx->base.screen)->csf_tiler_heap.chunk_size,
      .initial_chunk_count =
         pan_screen(ctx->base.screen)->csf_tiler_heap.initial_chunks,
      .max_chunks = pan_screen(ctx->base.screen)->csf_tiler_heap.max_chunks,
      .target_in_flight = 65535,
   };
#ifdef _WIN32
   /* Escape 0xC0B；vm_id 无对应（kmod 层保留字段填 0，见
    * pan_wddm_kmod.h 的 pan_wddm_tiler_heap_params）。出参写回 thc，后面 TILER_HEAP 描述符与
    * cs_heap_set 两处照 Linux 共用 */
   struct pan_wddm_tiler_heap_params wthp = {
      .chunk_size = thc.chunk_size,
      .initial_chunks = thc.initial_chunk_count,
      .max_chunks = thc.max_chunks,
      .target_in_flight = thc.target_in_flight,
   };
   struct pan_wddm_tiler_heap_info wthi = {0};

   ret = csf_wddm_tiler_heap_create(dev, &wthp, &wthi);
   if (ret) {
      mesa_loge("csf_wddm_tiler_heap_create failed (ret=%d)", ret);
      goto err_tiler_heap;
   }

   thc.handle = wthi.handle;
   thc.tiler_heap_ctx_gpu_va = wthi.tiler_heap_ctx_gpu_va;
   thc.first_heap_chunk_gpu_va = wthi.first_heap_chunk_gpu_va;
#else
   ret = pan_kmod_ioctl(panfrost_device_fd(dev),
                        DRM_IOCTL_PANTHOR_TILER_HEAP_CREATE, &thc);
#endif

   if (ret)
      goto err_tiler_heap;

   ctx->csf.heap.handle = thc.handle;

   struct drm_panthor_tiler_heap_destroy thd = {
      .handle = ctx->csf.heap.handle,
   };

   ctx->csf.heap.desc_bo =
      panfrost_bo_create(dev, pan_size(TILER_HEAP), 0, "Tiler Heap");

   if (ctx->csf.heap.desc_bo == NULL)
      goto err_tiler_heap_desc_bo;

   pan_cast_and_pack(ctx->csf.heap.desc_bo->ptr.cpu, TILER_HEAP, heap) {
      heap.size = pan_screen(ctx->base.screen)->csf_tiler_heap.chunk_size;
      heap.base = thc.first_heap_chunk_gpu_va;
      heap.bottom = heap.base + 64;
      heap.top = heap.base + heap.size;
   }

   ctx->csf.tmp_geom_bo = panfrost_bo_create(
      dev, POSITION_FIFO_SIZE, PAN_BO_INVISIBLE, "Temporary Geometry buffer");

   if (ctx->csf.tmp_geom_bo == NULL)
      goto err_tiler_heap_tmp_geom_bo;

   /* Setup the tiler heap */
   struct panfrost_bo *cs_bo =
      panfrost_bo_create(dev, 4096, 0, "Temporary CS buffer");

   if (cs_bo == NULL)
      goto err_tiler_heap_cs_bo;

   if (csf_oom_handler_init(ctx))
      goto err_g_submit;

   struct cs_buffer init_buffer = {
      .cpu = cs_bo->ptr.cpu,
      .gpu = cs_bo->ptr.gpu,
      .capacity = panfrost_bo_size(cs_bo) / sizeof(uint64_t),
   };
   const struct drm_panthor_csif_info *csif_info =
      panthor_kmod_get_csif_props(dev->kmod.dev);
   const struct cs_builder_conf bconf = {
      .nr_registers = csif_info->cs_reg_count,
      .nr_kernel_registers = MAX2(csif_info->unpreserved_cs_reg_count, 4),
      .ls_sb_slot = 0,
   };
   struct cs_builder b;
   cs_builder_init(&b, &bconf, init_buffer);
   struct cs_index heap = cs_reg64(&b, 72);
   cs_move64_to(&b, heap, thc.tiler_heap_ctx_gpu_va);
   cs_heap_set(&b, heap);

   struct cs_index addr_reg = cs_reg64(&b, 86);
   struct cs_index length_reg = cs_reg32(&b, 88);
   cs_move64_to(&b, addr_reg, ctx->csf.tiler_oom_handler.cs_bo->ptr.gpu);
   cs_move32_to(&b, length_reg, ctx->csf.tiler_oom_handler.length);
   cs_set_exception_handler(&b, MALI_CS_EXCEPTION_TYPE_TILER_OOM,
                            addr_reg, length_reg);

   struct drm_panthor_queue_submit qsubmit;
   struct drm_panthor_group_submit gsubmit;
#ifndef _WIN32
   struct drm_panthor_sync_op sync = {
      .flags =
         DRM_PANTHOR_SYNC_OP_SIGNAL | DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_SYNCOBJ,
      .handle = ctx->syncobj,
   };
#endif

   assert(cs_is_valid(&b));
   cs_end(&b);

   uint64_t cs_start = cs_root_chunk_gpu_addr(&b);
   uint32_t cs_size = cs_root_chunk_size(&b);

   cs_builder_fini(&b);

#ifdef _WIN32
   /* rk3588gpu-win：init 批同一套顺序（新组无等待集）：提交 → helper 收尾（GPU 信号
    * + unlock + 写上下文 fence，= Linux init 批 signal op）。快照失败走错误路径 */
   struct pan_wddm_fence vm_fence;
   if (!pan_wddm_kmod_vm_sync_snapshot(dev->kmod.vm, &vm_fence)) {
      mesa_loge("vm timeline fence snapshot failed, init batch dropped");
      goto err_g_submit;
   }
   /* init 流在上面刚建的 "Temporary CS buffer" 里（连同
    * tiler heap 描述符 / oom handler 等新 BO，都刚经 vm_bind，分页可能未完成）——
    * 这也是一次 GROUP_SUBMIT，提交前同样要在 GPU 侧等分页点（与 csf_submit_batch
    * 同口径，WDK d3dukmdt.h 的 D3DDDI_MAKERESIDENT::PagingFenceValue）。建上下文路径，不在提交 / Flush 热路径；
    * 没有点 / 已完成时零内核调用。放在 vm_sync_lock 之前，失败不用回滚锁 */
   if (!ctx->is_noop) {
      struct pan_wddm_fence paging_fence;
      uint64_t paging_point = 0;

      if (pan_wddm_kmod_vm_paging_point(dev->kmod.vm, &paging_fence,
                                        &paging_point)) {
         ret = pan_wddm_fence_wait_from_gpu(dev->kmod.dev, ctx->csf.group_handle,
                                            1, &paging_fence, &paging_point);
         if (ret) {
            mesa_loge("pan_wddm_fence_wait_from_gpu(paging) failed (ret=%d), "
                      "init batch dropped", ret);
            goto err_g_submit;
         }
      }
   }
   uint64_t vm_sync_cur_point = panthor_kmod_vm_sync_lock(dev->kmod.vm);
   uint64_t vm_sync_signal_point = vm_sync_cur_point + 1;
   csf_prepare_qsubmit(ctx, &qsubmit, 0, cs_start, cs_size, NULL, 0);
   csf_prepare_gsubmit(ctx, &gsubmit, &qsubmit, 1);
   struct pan_submit_account acc;

   ret = csf_wddm_submit_finish(ctx, csf_submit_gsubmit(ctx, &gsubmit, NULL, 0),
                                &vm_fence, vm_sync_cur_point,
                                vm_sync_signal_point, &acc);
#else
   csf_prepare_qsubmit(ctx, &qsubmit, 0, cs_start, cs_size, &sync, 1);
   csf_prepare_gsubmit(ctx, &gsubmit, &qsubmit, 1);
   ret = csf_submit_gsubmit(ctx, &gsubmit, NULL, 0);
#endif

   if (dev->debug & PAN_DBG_TRACE) {
      uint32_t regs[256] = {0};
      pandecode_interpret_cs(dev->decode_ctx, qsubmit.stream_addr,
                             qsubmit.stream_size, panfrost_device_gpu_id(dev),
                             regs);
   }

#ifdef _WIN32
   if (ret) {
      /* init 批已经交给 GPU 而信号失败：先等本批到点，再按建上下文失败收尾。
       * VM 信号失败时上下文信号已排进，等到本批执行完。组级失败时组已销毁、组号已清零
       * （panfrost_context_fail_group），那条路径由 CPU 推上下文栅栏可能失败，等它会永远
       * 等，所以组号为零时不等。命令流的 BO 留到销毁上下文时放 */
      if (acc.submitted && ctx->csf.group_handle != 0)
         panfrost_wait_context_submitted(ctx, OS_TIMEOUT_INFINITE);
      init_submitted = acc.submitted;
      goto err_g_submit;
   }
#else
   if (ret)
      goto err_g_submit;
#endif
   init_submitted = true;

   /* Wait before freeing the buffer. */
#ifdef _WIN32
   /* 等 init 批的信号点（上面刚写进 ctx->fence/point）。只看栅栏读数，不看
    * 失败标记：提交失败之后的重建正是在标记置位时进来的
    * （panfrost_wait_context_submitted）。等待失败时按建上下文失败返回，不断言：
    * init 批提交之后设备被移除（整卡复位）时等待返回 -ENODEV，进程仍在运行，
    * 前端按设备丢失处理这次失败 */
   ret = panfrost_wait_context_submitted(ctx, OS_TIMEOUT_INFINITE);
   if (ret) {
      mesa_loge("csf_init_context: init batch fence wait failed (ret=%d "
                "device_removed=%d, group %u, point %llu, fence value %llu), "
                "context not created",
                ret, pan_kmod_dev_query_removed(dev->kmod.dev) ? 1 : 0,
                ctx->csf.group_handle, (unsigned long long)ctx->point,
                (unsigned long long)pan_wddm_fence_read(&ctx->fence));
      goto err_g_submit;
   }
#else
   ret = drmSyncobjWait(panfrost_device_fd(dev), &ctx->syncobj, 1, INT64_MAX, 0,
                        NULL);
   assert(!ret);
#endif

   panfrost_bo_unreference(cs_bo);

   ctx->csf.reset_status = PIPE_NO_RESET;
   ctx->base.get_device_reset_status = get_device_reset_status;
   ctx->csf.is_init = true;
   return 0;
err_g_submit:
   /* init 批已交出而没有等到完成：GPU 可能仍在读 init 命令流，BO 留到销毁
    * 上下文时放（panfrost_csf_context::init_cs_bo）。OOM 处理程序的两块缓冲
    * 与其余 BO 由下面的 csf_release_context_objects 放掉 */
   if (init_submitted) {
      assert(!ctx->csf.init_cs_bo);
      ctx->csf.init_cs_bo = cs_bo;
   } else {
      panfrost_bo_unreference(cs_bo);
   }
err_tiler_heap_cs_bo:
err_tiler_heap_tmp_geom_bo:
err_tiler_heap_desc_bo:
#ifdef _WIN32
   {
      /* 组与 tiler heap 都已建：照拆上下文的次序先销毁组、再销毁 tiler heap
       *（pan_sync_account.h 的 pan_csf_teardown_run）。init 批交出之后等待失败时
       * 组可能仍在用 tiler heap；组可能已按组级失败销毁（panfrost_context_fail_group
       * 清零了组号），组号为 0 时销毁组一步不调内核 */
      struct csf_teardown teardown = {
         .dev = dev,
         .group_handle = ctx->csf.group_handle,
         .heap_handle = thd.handle,
      };

      pan_csf_teardown_run(&csf_teardown_ops, &teardown);
      goto err_group_create;
   }
#else
   pan_kmod_ioctl(panfrost_device_fd(dev),
                  DRM_IOCTL_PANTHOR_TILER_HEAP_DESTROY, &thd);
#endif
err_tiler_heap:
#ifdef _WIN32
   /* 组可能已按组级失败销毁（panfrost_context_fail_group 清零了组号），不再拿旧句柄
    * 销毁一次 */
   gd.group_handle = ctx->csf.group_handle;
   csf_wddm_group_destroy(dev, gd.group_handle);
#else
   pan_kmod_ioctl(panfrost_device_fd(dev), DRM_IOCTL_PANTHOR_GROUP_DESTROY,
                  &gd);
#endif
err_group_create:
   csf_release_context_objects(ctx);
   return -1;
}

void
GENX(csf_cleanup_context)(struct panfrost_context *ctx)
{
   /* 建上下文时 init 批已交出、等它失败而留下的命令流 BO：上下文已丢失，不再
    * 有提交，销毁上下文时放掉（csf_init_context 的 init_cs_bo 注释） */
   if (ctx->csf.init_cs_bo) {
      panfrost_bo_unreference(ctx->csf.init_cs_bo);
      ctx->csf.init_cs_bo = NULL;
   }

   if (!ctx->csf.is_init)
      return;

   struct panfrost_device *dev = pan_device(ctx->base.screen);
   struct drm_panthor_tiler_heap_destroy thd = {
      .handle = ctx->csf.heap.handle,
   };
   int ret;

   /* Make sure all jobs are done before destroying the heap. */
#ifdef _WIN32
   /* 等最后一次成功提交的点：在途批还在用 tiler heap 与组。只看栅栏读数，
    * 不看失败标记（panfrost_wait_context_submitted）。
    * 上下文记过提交失败时，组可能已经故障，它的栅栏可能要等 TDR 把值置成饱和
    * 值才动 [推断]（本机没有 dxgkrnl 对"组故障而无 TDR"时栅栏取值的说明），
    * 所以只等有限的时间，到时间仍不到点就写一行并继续拆。
    * -ENODEV（设备已判丢失）与超时都继续拆，等不到也要放掉组与 heap */
   uint64_t abs_timeout_ns = OS_TIMEOUT_INFINITE;
   if (ctx->csf.submit_failed)
      abs_timeout_ns = os_time_get_nano() + CSF_CLEANUP_FAILED_WAIT_NS;
   ret = panfrost_wait_context_submitted(ctx, abs_timeout_ns);
   if (ret)
      mesa_loge("csf_cleanup_context: ctx fence wait failed (ret=%d, group "
                "%u, point %llu, fence value %llu, submit_failed %d); "
                "tearing down anyway",
                ret, ctx->csf.group_handle, (unsigned long long)ctx->point,
                (unsigned long long)pan_wddm_fence_read(&ctx->fence),
                (int)ctx->csf.submit_failed);
#else
   ret = drmSyncobjWait(panfrost_device_fd(dev), &ctx->syncobj, 1, INT64_MAX, 0,
                        NULL);
   assert(!ret);
#endif

   /* 上面等到了本上下文的全部提交：读出还没读的增量渲染计数并放掉 BO 引用。
    * 等待失败（设备丢失）时计数不是最终值，只放引用。 */
   csf_oom_reports_drain(ctx, ret == 0);

   struct drm_panthor_group_destroy gd = {
      .group_handle = ctx->csf.group_handle,
   };

#ifdef _WIN32
   /* 先销毁组、再销毁 tiler heap（pan_sync_account.h 的 pan_csf_teardown_run，
    * 理由见该文件头的"拆解次序"）：上面的等待有上限，超时之后在途作业可能仍在用
    * tiler heap。内核销毁在槽的组时发 TERMINATE 并等固件应答，应答之后这个组不再
    * 访问 tiler heap（应答超时时组留在槽里等复位）；内核销毁 tiler heap 时立即释放
    * 全部块，不查是否仍在使用。
    * 销毁 tiler heap 失败不 assert：TDR 后同进程 hDevice 全判 REMOVED，清理必失败
    * （PanVK 在开发板上遇到同样的情况，见 panvk_vX_gpu_queue.c 的 cleanup_tiler）；kmod 层已
    * mesa_loge */
   struct csf_teardown teardown = {
      .dev = dev,
      .group_handle = gd.group_handle,
      .heap_handle = thd.handle,
   };

   pan_csf_teardown_run(&csf_teardown_ops, &teardown);
#else
   /* 上游次序：先销毁 tiler heap、再销毁组。上面的等待没有时限且断言成功，GPU 已
    * 空闲，两者次序无关 */
   ret = pan_kmod_ioctl(panfrost_device_fd(dev),
                        DRM_IOCTL_PANTHOR_TILER_HEAP_DESTROY, &thd);
   assert(!ret);

   ret =
      pan_kmod_ioctl(panfrost_device_fd(dev), DRM_IOCTL_PANTHOR_GROUP_DESTROY,
                     &gd);
   assert(!ret);
#endif

   csf_release_context_objects(ctx);
   ctx->csf.is_init = false;
}

void
GENX(csf_emit_write_timestamp)(struct panfrost_batch *batch,
                               struct panfrost_resource *dst, unsigned offset)
{
   struct cs_builder *b = batch->csf.cs.builder;

   struct cs_index address = cs_reg64(b, 40);
   cs_move64_to(b, address, dst->plane.base + offset);
   cs_store_state(b, address, 0, MALI_CS_STATE_TIMESTAMP, cs_now());

   panfrost_batch_write_rsrc(batch, dst, MESA_SHADER_VERTEX);
}
