/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * pan_csf.c 里文件作用域的 _WIN32 代码（第一期）：组与 tiler heap 的包装、提交失败日志、
 * 上下文丢失判定与故障注入、拆解两步与批次日志、Windows 版的等待集合与访问点、GPU 等待、
 * 组优先级换算；GENX(csf_init_context) 函数体内的 8 个钩子（W3-10 第二期，一个钩子一个
 * 函数，在文件末尾）。csf_init_context 之外的函数体内钩子仍在 pan_csf.c 的 _WIN32 里。
 *
 * 与 pan_csf.c 同在 files_panfrost_vx 里按架构编（v10/v12/v13 进同一个 DLL）：导出名经
 * pan_csf_wddm.h 的别名宏带架构后缀，调用点照旧写原名。本文件只由 meson 在
 * with_panthor_win 档编入（本目录 meson.build），所以不写平台条件。代码原样搬来，只去掉
 * 了导出函数与 csf_teardown_ops 的 static；struct csf_teardown 与
 * CSF_CLEANUP_FAILED_WAIT_NS 在 pan_csf_wddm.h（pan_csf.c 的钩子也用）。include 段照抄
 * pan_csf.c，只去掉 pan_cmdstream.h 与 pan_precomp.h 两条：搬来的代码不用它们，留着会
 * 引出头里 static 函数未用的告警。钩子正文只按机械规则改写了按指针传的宿主局部与出口
 * （返回 true = 宿主照原出口走）；它调的 pan_csf.c 上游 static 经下面三个别名换成垫片。
 */
// 文档：D3D-GAL-PANF、D3D-GAL-LOST

#include "decode.h"
#include "bifrost/bifrost_compile.h"

#include "drm-uapi/panthor_drm.h"

#include "genxml/cs_builder.h"

#include "gen_macros.h"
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
#include "pan_so_stats.h"
#include "pan_tess.h"
#include "pan_tess_chain.h"
#include "pan_tess_cull.h"
#include "pan_tess_plan.h"
#include "pan_viewport_array.h"
#include "util/log.h"

/* 照抄 pan_csf.c 的 include 段：这一条（细分器限频计数）与下面那条 util/u_atomic.h
 * （故障注入）都在，重复包含无害 */
#include "util/u_atomic.h"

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

#if PAN_ARCH < 10
#error "CSF helpers are only used for gen >= 10"
#endif

#include "pan_csf_wddm.h"

/* 上游 static 的垫片：钩子正文照写原名，由这几个别名换成 pan_csf.c 末尾的 _shim（再经
 * pan_csf_wddm.h 的别名带架构后缀）。只在本文件里：头也被 pan_csf.c 包含，进了头会把上游
 * static 本身改名 */
#define csf_prepare_qsubmit csf_prepare_qsubmit_shim
#define csf_prepare_gsubmit csf_prepare_gsubmit_shim
#define csf_submit_gsubmit csf_submit_gsubmit_shim

/*
 * 组 / tiler heap 的小包装（经 pan_csf_wddm.h 的别名按架构导出）。所有调用点（含错误路径）
 * 只经这组函数，不直调 pan_wddm_kmod_*；以后要加宽组句柄
 *（映射表 / 宽接口）时只改这里。句柄照现有 API 用 uint32_t。
 * 返回码照 WDDM 约定：0 = 成功，负值 = -errno 或 -1（pan_wddm_kmod.h 提交层一节的返回值约定）。
 */
int
csf_wddm_group_create(struct panfrost_device *dev,
                      const struct pan_wddm_group_params *params,
                      uint32_t *group_handle)
{
   return pan_wddm_kmod_group_create(dev->kmod.dev, params, group_handle);
}

/* 组号 0 = 没有组（组级失败已经销毁，或重建失败已清零），不再销毁 */
void
csf_wddm_group_destroy(struct panfrost_device *dev, uint32_t group_handle)
{
   if (group_handle == 0)
      return;
   pan_wddm_kmod_group_destroy(dev->kmod.dev, group_handle);
}

int
csf_wddm_group_get_state(struct panfrost_device *dev, uint32_t group_handle,
                         uint32_t *state, uint32_t *fatal_queues)
{
   return pan_wddm_kmod_group_get_state(dev->kmod.dev, group_handle, state,
                                        fatal_queues);
}

/* GROUP_SUBMIT——qsubmit 数组换成 pan_wddm_queue_stream（syncs 无
 * 对应：等待/信号走上下文级 Wait/SignalFromGpu；latest_flush 传 0，由内核驱动
 * 在收下提交时读 LATEST_FLUSH 寄存器代取） */
int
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
int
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

int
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

/* 拆上下文时销毁组与 tiler heap 的两步。pan_sync_account.h 的 pan_csf_teardown_run
 * 按次序调它们：先组、后 tiler heap（理由见该文件头的"拆解次序"） */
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

const struct pan_csf_teardown_ops csf_teardown_ops = {
   .destroy_group = csf_teardown_destroy_group,
   .destroy_tiler_heap = csf_teardown_destroy_tiler_heap,
};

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
bool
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
bool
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
void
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
bool
csf_batch_log_enabled(void)
{
   static int enabled = -1;

   if (enabled < 0)
      enabled = debug_get_bool_option("RK_UMD_BATCHLOG", false) ? 1 : 0;
   return enabled != 0;
}

void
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

   /* 提交之前 GPU 一侧的等待集合：批内每块 BO 上别的上下文尚未到点的读写点，按
    * 上下文合并成一项（pan_bo_sync.h）。本上下文自己的访问不等：同一条队列按
    * 提交顺序执行。每块进批次的 BO 同时过一遍"已让出"检查
    * （pan_wddm_kmod_note_offered_ref），让出过的 BO 进了批次时这次提交被拒。
    * waits 的元素是 struct pan_bo_sync_wait_item，各持栅栏持有者的一个引用，
    * 调用方用完放（panfrost_bo_wait_set_release）。 */
int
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
uint32_t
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
int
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
int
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

/* 提交成功之后给批次用到的每块 BO 记一次访问：本上下文在 ctx->point（刚由
 * csf_wddm_submit_finish 写好的本批完成点）读或写了它（pan_bo_sync.h）。批次池与
 * 命令流块池的 BO 按写记：GPU 读它们，CPU 在本批完成之前不能复用它们。VM 时间线
 * 的点不记进 BO：那条时间线的读数按各组的完成顺序前进，不能用来判空闲。 */
int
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
int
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

/* drm 枚举（LOW=0..REALTIME=3）与 WDDM 单值位一一对应
 *（pan_kmod.h 的 pan_kmod_group_allow_priority_flags；HIGH/RT 原值透传，被拒回
 * -EACCES，见 pan_wddm_kmod.h 提交层一节的返回值约定） */
enum pan_kmod_group_allow_priority_flags
csf_wddm_group_priority(enum drm_panthor_group_priority priority)
{
   STATIC_ASSERT(PAN_KMOD_GROUP_ALLOW_PRIORITY_LOW ==
                 (1u << PANTHOR_GROUP_PRIORITY_LOW) &&
                 PAN_KMOD_GROUP_ALLOW_PRIORITY_REALTIME ==
                 (1u << PANTHOR_GROUP_PRIORITY_REALTIME));

   return (enum pan_kmod_group_allow_priority_flags)(1u << priority);
}

/* ---- GENX(csf_init_context) 的钩子（W3-10 第二期） ---- */

/* GENX(csf_init_context) 的第 1 个钩子（C1）：本上下文自己的一条 monitored fence，首次建上
 * 下文时建、重建时沿用。返回 true = 宿主照原出口走 */
bool
csf_init_context_wddm_fence(struct panfrost_context *ctx,
                            struct panfrost_device *dev)
{
   /* 本上下文自己的一条 monitored fence（提交完成点等它）。首次
    * 建上下文时建（holder 带引用计数，快照可持住它），重建时沿用（点是这条
    * fence 上的值，与组无关）；设备丢失时等待由 pan_fence.c 判成失败。无法创建
    * 就不能报完成，直接失败 */
   if (!ctx->fence_holder) {
      ctx->fence_holder = panfrost_fence_holder_create(dev);

      if (!ctx->fence_holder) {
         mesa_loge("panfrost: context fence create failed; the context cannot "
                   "report submission completion");
         return true;
      }
      ctx->fence = ctx->fence_holder->fence;
      ctx->point = 0;
   }
   return false;
}

/* GENX(csf_init_context) 的第 2 个钩子（C2）：建组（一个 WDDM 上下文），返回
 * csf_wddm_group_create 的返回码 */
int
csf_init_context_wddm_group_create(struct panfrost_device *dev,
                                   struct drm_panthor_group_create *gc,
                                   struct drm_panthor_queue_create (*qc)[1])
{
   /* 组 = 一个 WDDM 上下文（CreateContextVirtual）。字段取自
    * gc/qc：三个 mask 与 max_*_cores 原样复制、qc[0] → queues[0]、priority
    * 0..3 换单值位；vm_id 无对应（hDevice 隐含进程 VM，见 pan_wddm_kmod.h 的
    * pan_wddm_group_params）。
    * HIGH/RT 被拒返回 -EACCES 时不降级重试（Linux 无特权同样失败，行为对齐） */
   struct pan_wddm_group_params wgp = {
      .group_priority = csf_wddm_group_priority(gc->priority),
      .queue_count = ARRAY_SIZE((*qc)),
      .queues[0].priority = (*qc)[0].priority,
      .queues[0].ringbuf_size = (*qc)[0].ringbuf_size,
      .compute_mask = gc->compute_core_mask,
      .fragment_mask = gc->fragment_core_mask,
      .tiler_mask = gc->tiler_core_mask,
      .max_compute_cores = gc->max_compute_cores,
      .max_fragment_cores = gc->max_fragment_cores,
      .max_tiler_cores = gc->max_tiler_cores,
   };

   int ret = csf_wddm_group_create(dev, &wgp, &gc->group_handle);
   if (ret)
      mesa_loge("csf_wddm_group_create failed (ret=%d)", ret);
   return ret;
}

/* GENX(csf_init_context) 的第 3 个钩子（C3）：建 tiler heap（Escape 0xC0B），出参写回 thc。
 * 返回 true = 宿主照原出口走 */
bool
csf_init_context_wddm_tiler_heap(struct panfrost_device *dev,
                                 struct drm_panthor_tiler_heap_create *thc,
                                 int *ret)
{
   /* Escape 0xC0B；vm_id 无对应（kmod 层保留字段填 0，见
    * pan_wddm_kmod.h 的 pan_wddm_tiler_heap_params）。出参写回 thc，后面 TILER_HEAP 描述符与
    * cs_heap_set 两处照 Linux 共用 */
   struct pan_wddm_tiler_heap_params wthp = {
      .chunk_size = thc->chunk_size,
      .initial_chunks = thc->initial_chunk_count,
      .max_chunks = thc->max_chunks,
      .target_in_flight = thc->target_in_flight,
   };
   struct pan_wddm_tiler_heap_info wthi = {0};

   (*ret) = csf_wddm_tiler_heap_create(dev, &wthp, &wthi);
   if ((*ret)) {
      mesa_loge("csf_wddm_tiler_heap_create failed (ret=%d)", (*ret));
      return true;
   }

   thc->handle = wthi.handle;
   thc->tiler_heap_ctx_gpu_va = wthi.tiler_heap_ctx_gpu_va;
   thc->first_heap_chunk_gpu_va = wthi.first_heap_chunk_gpu_va;
   return false;
}

/* GENX(csf_init_context) 的第 4 个钩子（C4）：init 批的提交：GPU 侧等分页点、提交、helper
 * 收尾。返回 true = 宿主照原出口走 */
bool
csf_init_context_wddm_submit(struct panfrost_context *ctx,
                             struct panfrost_device *dev, uint64_t cs_start,
                             uint32_t cs_size,
                             struct drm_panthor_queue_submit *qsubmit,
                             struct drm_panthor_group_submit *gsubmit,
                             struct pan_submit_account *acc, int *ret)
{
   /* rk3588gpu-win：init 批同一套顺序（新组无等待集）：提交 → helper 收尾（GPU 信号
    * + unlock + 写上下文 fence，= Linux init 批 signal op）。快照失败走错误路径 */
   struct pan_wddm_fence vm_fence;
   if (!pan_wddm_kmod_vm_sync_snapshot(dev->kmod.vm, &vm_fence)) {
      mesa_loge("vm timeline fence snapshot failed, init batch dropped");
      return true;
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
         (*ret) = pan_wddm_fence_wait_from_gpu(dev->kmod.dev, ctx->csf.group_handle,
                                            1, &paging_fence, &paging_point);
         if ((*ret)) {
            mesa_loge("pan_wddm_fence_wait_from_gpu(paging) failed (ret=%d), "
                      "init batch dropped", (*ret));
            return true;
         }
      }
   }
   uint64_t vm_sync_cur_point = panthor_kmod_vm_sync_lock(dev->kmod.vm);
   uint64_t vm_sync_signal_point = vm_sync_cur_point + 1;
   csf_prepare_qsubmit(ctx, qsubmit, 0, cs_start, cs_size, NULL, 0);
   csf_prepare_gsubmit(ctx, gsubmit, qsubmit, 1);

   (*ret) = csf_wddm_submit_finish(ctx, csf_submit_gsubmit(ctx, gsubmit, NULL, 0),
                                &vm_fence, vm_sync_cur_point,
                                vm_sync_signal_point, acc);
   return false;
}

/* GENX(csf_init_context) 的第 5 个钩子（C5）：init 批已交出而信号失败时先等本批到点，再按建
 * 上下文失败收尾。返回 true = 宿主照原出口走 */
bool
csf_init_context_wddm_submit_failed(struct panfrost_context *ctx, int ret,
                                    const struct pan_submit_account *acc,
                                    bool *init_submitted)
{
   if (ret) {
      /* init 批已经交给 GPU 而信号失败：先等本批到点，再按建上下文失败收尾。
       * VM 信号失败时上下文信号已排进，等到本批执行完。组级失败时组已销毁、组号已清零
       * （panfrost_context_fail_group），那条路径由 CPU 推上下文栅栏可能失败，等它会永远
       * 等，所以组号为零时不等。命令流的 BO 留到销毁上下文时放 */
      if (acc->submitted && ctx->csf.group_handle != 0)
         panfrost_wait_context_submitted(ctx, OS_TIMEOUT_INFINITE);
      (*init_submitted) = acc->submitted;
      return true;
   }
   return false;
}

/* GENX(csf_init_context) 的第 6 个钩子（C6）：等 init 批的信号点，等待失败按建上下文失败返
 * 回。返回 true = 宿主照原出口走 */
bool
csf_init_context_wddm_wait_init(struct panfrost_context *ctx,
                                struct panfrost_device *dev, int *ret)
{
   /* 等 init 批的信号点（上面刚写进 ctx->fence/point）。只看栅栏读数，不看
    * 失败标记：提交失败之后的重建正是在标记置位时进来的
    * （panfrost_wait_context_submitted）。等待失败时按建上下文失败返回，不断言：
    * init 批提交之后设备被移除（整卡复位）时等待返回 -ENODEV，进程仍在运行，
    * 前端按设备丢失处理这次失败 */
   (*ret) = panfrost_wait_context_submitted(ctx, OS_TIMEOUT_INFINITE);
   if ((*ret)) {
      mesa_loge("csf_init_context: init batch fence wait failed (ret=%d "
                "device_removed=%d, group %u, point %llu, fence value %llu), "
                "context not created",
                (*ret), pan_kmod_dev_query_removed(dev->kmod.dev) ? 1 : 0,
                ctx->csf.group_handle, (unsigned long long)ctx->point,
                (unsigned long long)pan_wddm_fence_read(&ctx->fence));
      return true;
   }
   return false;
}

/* GENX(csf_init_context) 的第 7 个钩子（C7）：组与 tiler heap 都已建时照拆上下文的次序先销
 * 毁组、再销毁 tiler heap（恒返回 true）。返回 true = 宿主照原出口走 */
bool
csf_init_context_wddm_teardown(struct panfrost_context *ctx,
                               struct panfrost_device *dev,
                               const struct drm_panthor_tiler_heap_destroy *thd)
{
   /* 组与 tiler heap 都已建：照拆上下文的次序先销毁组、再销毁 tiler heap
    *（pan_sync_account.h 的 pan_csf_teardown_run）。init 批交出之后等待失败时
    * 组可能仍在用 tiler heap；组可能已按组级失败销毁（panfrost_context_fail_group
    * 清零了组号），组号为 0 时销毁组一步不调内核 */
   struct csf_teardown teardown = {
      .dev = dev,
      .group_handle = ctx->csf.group_handle,
      .heap_handle = thd->handle,
   };

   pan_csf_teardown_run(&csf_teardown_ops, &teardown);
   return true;
}

/* GENX(csf_init_context) 的第 8 个钩子（C8）：销毁组（组号已按组级失败清零时不再拿旧句柄销
 * 毁） */
void
csf_init_context_wddm_group_destroy(struct panfrost_context *ctx,
                                    struct panfrost_device *dev,
                                    struct drm_panthor_group_destroy *gd)
{
   /* 组可能已按组级失败销毁（panfrost_context_fail_group 清零了组号），不再拿旧句柄
    * 销毁一次 */
   gd->group_handle = ctx->csf.group_handle;
   csf_wddm_group_destroy(dev, gd->group_handle);
}
