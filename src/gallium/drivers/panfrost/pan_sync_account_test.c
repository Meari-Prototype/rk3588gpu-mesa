/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 跨进程同步在 GPU 等待或信号失败时的记账，以及上下文记过失败之后的收尾
 * （pan_sync_account.h），主机单测。
 *
 * 四部分，每部分用一个栅栏与上下文队列的小模型重放一种序列，逐组断言：
 *   1. fence_server_sync：等待之前入队、还没交出的批次（图像拷贝走 blitter，不在派发
 *      时冲刷）不能被扣在等待之后；栅栏饱和或排等待失败时记上下文失败。
 *   2. fence_server_signal：GPU 信号被拒时等待方不挂住，本上下文记失败；本上下文的
 *      作业被扣住时 CPU 等待有时限、超时按组级失败处理，栅栏在组停下之后才推（销毁组
 *      本身是否返回不在这份模型里，见 pan_sync_account.h 文件头注的限制）。
 *   3. 提交收尾（csf_wddm_submit_finish）：提交成功而一次信号失败时本批仍按已提交记账，
 *      本批的 BO 记上本批的完成点，且这个点会到（组停下或 CPU 等到本批执行完之后推到），
 *      不会在本批执行完之前被判空闲；已经排进 GPU 的 VM 点不分给下一批。
 *   4. 上下文记过失败之后的收尾：重建成功之后前端仍能读到这次复位（改前的写法在
 *      csf_init_context 成功时把它抹掉）；拆上下文先销毁组、再销毁 tiler heap（改前的
 *      次序在有限等待超时之后释放仍在使用的 tiler heap 块）。
 *
 * 前三部分每组按三份记账各算一遍：最初的记账（legacy_*，照改动前的代码复写）、上一版
 * 记账（prev_*：信号失败时 CPU 无限期等本上下文）与现在的判定。标为某一版出错的组，
 * 那一版必须违反至少一条条件，否则这组输入证明不了任何事。以
 * -DPAN_SYNC_ACCOUNT_TEST_PRE_FIX 或 -DPAN_SYNC_ACCOUNT_TEST_PREV 编译时，被测的记账
 * 换成对应的那一版，用来看哪些组在那一版上失败；第四部分只分改前与现在两版。
 *
 * 输入：
 *   - 信号被拒的返回码：系统按已排队值拒绝时回 0xC000000D（STATUS_INVALID_PARAMETER），
 *     pan_wddm_fence.c 的 fence_nt_ret 把它归为 -1；设备被移除回 0xC00002B6，归为
 *     -ENODEV。组已失去硬件队列时信号直接回 -1。CPU 等待超时回 -ETIMEDOUT。
 *   - 开发板实测值（rk3588gpu-win/docs/umd-common/kmod-win/sync/platform.md）：栅栏已执行到 141、
 *     排着 274 时主机发 228，回 0xC000000D；带 AllowFenceRewind 时接受。提交收尾的
 *     各组取 141 作提交前的 VM 点、274 作提交前的上下文点。
 *   - 拆上下文之前的有限等待取 pan_csf_wddm.h 的 CSF_CLEANUP_FAILED_WAIT_NS（5 秒，
 *     大于 TdrDelay 2 秒）。
 *   - TDR 饱和值 UINT64_MAX 取自 pan_wddm_fence.h 的 PAN_WDDM_FENCE_TDR_VALUE 说明。
 * 文档：CMP-FEAT-EXTM
 */

#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pan_sync_account.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 0xC000000D（STATUS_INVALID_PARAMETER）经 fence_nt_ret 的返回值 */
#define RET_REFUSED (-1)
/* 0xC00002B6（STATUS_DEVICE_REMOVED）经 fence_nt_ret 的返回值 */
#define RET_REMOVED (-ENODEV)

/* ---------------------------------------------------------------------------
 * 1. fence_server_sync
 * ------------------------------------------------------------------------- */

/* 改动前 pan_context.c 的 panfrost_fence_server_sync：不冲刷、不读当前值；等待失败只写
 * 一行就返回（不记失败，信号量不推进） */
static struct pan_server_sync_account
legacy_sync_plan(uint64_t current)
{
   (void)current;
   return (struct pan_server_sync_account){.queue_wait = true};
}

static struct pan_server_sync_account
legacy_sync_done(struct pan_server_sync_account a, int wait_ret)
{
   a.waited = wait_ret == 0;
   return a;
}

#ifdef PAN_SYNC_ACCOUNT_TEST_PRE_FIX
#define sync_plan_under_test legacy_sync_plan
#define sync_done_under_test legacy_sync_done
#else
#define sync_plan_under_test pan_server_sync_plan
#define sync_done_under_test pan_server_sync_done
#endif

enum gpu_op { OP_BATCH, OP_WAIT };

/* 报告所述死锁序列：应用入队图像拷贝（事件 e0，批次留在上下文里没交出），再入队对
 * 导入信号量的等待，clFlush 后在主机上等 e0；对方在主机看到 e0 完成之后才发信号。
 * 返回 e0 是否完成（没完成 = 主机与对方互相等待） */
static bool
sync_flush_sequence(struct pan_server_sync_account (*plan)(uint64_t),
                    uint64_t fence, uint64_t wait_point)
{
   enum gpu_op queue[3];
   unsigned n = 0, head = 0;
   bool e0_pending = true, e0_done = false;
   struct pan_server_sync_account a = plan(fence);

   if (a.flush_first) {
      queue[n++] = OP_BATCH;
      e0_pending = false;
   }
   if (a.queue_wait)
      queue[n++] = OP_WAIT;
   /* clFlush：交出剩下的批次 */
   if (e0_pending)
      queue[n++] = OP_BATCH;

   for (unsigned round = 0; round < 2; round++) {
      while (head < n) {
         if (queue[head] == OP_WAIT && fence < wait_point)
            break;   /* VidSch 扣住本上下文后面的提交 */
         if (queue[head] == OP_BATCH)
            e0_done = true;
         head++;
      }
      /* 主机在等 e0：e0 完成后应用才通知对方发信号 */
      if (!e0_done)
         return false;
      fence = wait_point;
   }
   return e0_done && head == n;
}

struct sync_case {
   const char *what;
   uint64_t current;
   int wait_ret;
   bool want_note, want_waited;
   bool legacy_broken;
};

static unsigned
sync_violations(const struct sync_case *c,
                struct pan_server_sync_account (*plan)(uint64_t),
                struct pan_server_sync_account (*done)(
                   struct pan_server_sync_account, int),
                bool log)
{
   struct pan_server_sync_account a = done(plan(c->current), c->wait_ret);
   unsigned bad = 0;

   if (a.note_failed != c->want_note) {
      bad++;
      if (log)
         printf("  %s: note_failed %d, want %d\n", c->what, (int)a.note_failed,
                (int)c->want_note);
   }
   if (a.waited != c->want_waited) {
      bad++;
      if (log)
         printf("  %s: waited %d, want %d\n", c->what, (int)a.waited,
                (int)c->want_waited);
   }
   /* 饱和时排进去的等待当场满足，后面的作业读到对方没写完的数据 */
   if (c->current == PAN_SYNC_VALUE_LOST && a.queue_wait && !a.note_failed) {
      bad++;
      if (log)
         printf("  %s: a wait on a saturated fence passes silently\n",
                c->what);
   }
   return bad;
}

static void
test_server_sync(void)
{
   /* 导入的信号量：栅栏 141（开发板实测值），等对方的下一次信号 142 */
   CHECK(sync_flush_sequence(sync_plan_under_test, 141, 142),
         "copy enqueued before the semaphore wait is held behind the wait "
         "(host waits for the copy, the peer waits for the host)");
   CHECK(!sync_flush_sequence(legacy_sync_plan, 141, 142),
         "the pre-fix sequence was expected to deadlock");
   /* 读到饱和值时等待不会排进，交出本上下文未提交的批次只会把留在队列里的命令提前
    * 放走（设备已丢，交出去也没有意义） */
   CHECK(!pan_server_sync_plan(PAN_SYNC_VALUE_LOST).flush_first,
         "a saturated fence must not flush the context's pending batches");

   static const struct sync_case cases[] = {
      {"wait queued", 141, 0, false, true, false},
      {"GPU wait refused 0xC000000D", 141, RET_REFUSED, true, false, true},
      {"GPU wait, device removed", 141, RET_REMOVED, true, false, true},
      {"fence saturated by TDR", PAN_SYNC_VALUE_LOST, 0, true, false, true},
   };
   unsigned legacy_hits = 0;

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const struct sync_case *c = &cases[i];
      unsigned bad = sync_violations(c, sync_plan_under_test,
                                     sync_done_under_test, true);
      CHECK(bad == 0, "fence_server_sync '%s': %u violations", c->what, bad);

      unsigned old_bad =
         sync_violations(c, legacy_sync_plan, legacy_sync_done, false);
      if (c->legacy_broken) {
         CHECK(old_bad > 0, "fence_server_sync '%s': pre-fix expected to break",
               c->what);
         legacy_hits++;
      } else {
         CHECK(old_bad == 0, "fence_server_sync '%s': pre-fix %u violations",
               c->what, old_bad);
      }
   }
   printf("fence_server_sync: %u cases + flush sequence, %u broken before the "
          "fix\n", (unsigned)(sizeof(cases) / sizeof(cases[0])),
          legacy_hits + 1);
}

/* ---------------------------------------------------------------------------
 * 2. fence_server_signal
 * ------------------------------------------------------------------------- */

/* 改动前 pan_context.c 的 panfrost_fence_server_signal：GPU 信号失败只写一行就返回 */
static struct pan_server_signal_account
legacy_signal_after_gpu(int gpu_ret)
{
   return (struct pan_server_signal_account){.advance = gpu_ret == 0};
}

static struct pan_server_signal_account
legacy_signal_after_cpu(struct pan_server_signal_account a, int cpu_ret)
{
   (void)cpu_ret;
   return a;
}

/* 一版记账。after_wait 为 NULL 时 CPU 等本上下文不限时（上一版） */
struct signal_version {
   struct pan_server_signal_account (*after_gpu)(int);
   struct pan_server_signal_account (*after_wait)(
      struct pan_server_signal_account, int);
   struct pan_server_signal_account (*after_cpu)(
      struct pan_server_signal_account, int);
};

static const struct signal_version signal_legacy = {
   legacy_signal_after_gpu, NULL, legacy_signal_after_cpu};
static const struct signal_version signal_prev = {
   pan_server_signal_after_gpu, NULL, pan_server_signal_after_cpu};
static const struct signal_version signal_fixed = {
   pan_server_signal_after_gpu, pan_server_signal_after_wait,
   pan_server_signal_after_cpu};

#if defined(PAN_SYNC_ACCOUNT_TEST_PRE_FIX)
#define signal_under_test signal_legacy
#elif defined(PAN_SYNC_ACCOUNT_TEST_PREV)
#define signal_under_test signal_prev
#else
#define signal_under_test signal_fixed
#endif

struct signal_case {
   const char *what;
   uint64_t fence, point;
   int gpu_ret, cpu_ret;
   /* 本上下文已交出的作业被一个不会到点的等待扣住（运行时排在本上下文上、要由同一
    * 线程之后的调用满足），不停组就永远执行不完 */
   bool stuck;
   /* 等这个点的一方（另一条队列、D3D11 的 Wait）能结束 */
   bool want_waiter_ends;
   bool want_note, want_advance;
   /* 最初的记账、上一版记账在这组上出错 */
   bool legacy_broken, prev_broken;
};

/* 按模型重放：GPU 信号排进去就会到点；CPU 推成功时栅栏到点。设备移除时等待方由饱和值
 * 放行，这里用 cpu_ret == RET_REMOVED 表示 */
static unsigned
signal_violations(const struct signal_case *c, const struct signal_version *v,
                  bool log)
{
   struct pan_server_signal_account a = v->after_gpu(c->gpu_ret);
   uint64_t fence = c->fence;
   /* 本上下文的作业：没被扣住时 CPU 等待期间执行完 */
   bool running = c->stuck;
   unsigned bad = 0;

#define VIOLATE(...)                                                           \
   do {                                                                        \
      bad++;                                                                   \
      if (log) {                                                               \
         printf("  %s: ", c->what);                                            \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
      }                                                                        \
   } while (0)

   if (c->gpu_ret == 0)
      fence = c->point;
   if (a.cpu_push) {
      if (v->after_wait == NULL) {
         if (running) {
            VIOLATE("the caller waits forever on the CPU for its own context");
            return bad;
         }
      } else {
         a = v->after_wait(a, running ? -ETIMEDOUT : 0);
         if (a.stop_group)
            running = false;   /* 组停下，作业不再执行 */
         else if (c->stuck)
            VIOLATE("the wait timed out but the group was not stopped");
      }
      if (a.stop_group && !c->stuck)
         VIOLATE("stopped a group whose work completes");
      /* 推栅栏会放行等待方：本上下文的作业此时必须已经不在执行 */
      if (running)
         VIOLATE("the fence is pushed while the context's work still runs");
      a = v->after_cpu(a, c->cpu_ret);
      if (c->cpu_ret == 0 && fence < c->point)
         fence = c->point;   /* 带 AllowFenceRewind，开发板实测接受 */
      if (c->cpu_ret == RET_REMOVED)
         fence = PAN_SYNC_VALUE_LOST;
   }

   const bool ends = fence >= c->point;
   if (ends != c->want_waiter_ends)
      VIOLATE("waiter on %" PRIu64 " ends %d (fence %" PRIu64 ")", c->point,
              (int)ends, fence);
   if (a.note_failed != c->want_note)
      VIOLATE("note_failed %d, want %d", (int)a.note_failed, (int)c->want_note);
   if (a.advance != c->want_advance)
      VIOLATE("advance %d, want %d", (int)a.advance, (int)c->want_advance);
#undef VIOLATE
   return bad;
}

static void
check_signal_version(const char *version, const struct signal_case *c,
                     const struct signal_version *v, bool broken,
                     unsigned *hits)
{
   unsigned b = signal_violations(c, v, false);

   if (broken) {
      CHECK(b > 0, "fence_server_signal '%s': the %s accounting was expected "
            "to break", c->what, version);
      (*hits)++;
   } else {
      CHECK(b == 0, "fence_server_signal '%s': %s accounting %u violations",
            c->what, version, b);
   }
}

static void
test_server_signal(void)
{
   /* 开发板实测：栅栏已执行到 141、排着 274 时发 228，GPU 与不带 AllowFenceRewind 的
    * CPU 信号都回 0xC000000D */
   static const struct signal_case cases[] = {
      {"GPU signal queued", 141, 228, 0, 0, false, true, false, true, false,
       false},
      {"GPU signal refused 0xC000000D, CPU push accepted", 141, 228,
       RET_REFUSED, 0, false, true, true, true, true, false},
      {"GPU signal refused, group lost its hardware queues, CPU push "
       "accepted", 141, 228, RET_REFUSED, 0, false, true, true, true, true,
       false},
      {"GPU signal refused, CPU push: device removed", 141, 228, RET_REFUSED,
       RET_REMOVED, false, true, true, false, true, false},
      {"GPU and CPU signal both refused 0xC000000D", 141, 228, RET_REFUSED,
       RET_REFUSED, false, false, true, false, true, false},
      /* 上一版：CPU 无限期等本上下文，调用线程永远阻塞。现在：超时后停组再推 */
      {"GPU signal refused 0xC000000D, the context's work is held by a wait "
       "that never resolves", 141, 228, RET_REFUSED, 0, true, true, true, true,
       true, true},
   };
   unsigned legacy_hits = 0, prev_hits = 0;

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const struct signal_case *c = &cases[i];
      unsigned bad = signal_violations(c, &signal_under_test, true);
      CHECK(bad == 0, "fence_server_signal '%s': %u violations", c->what, bad);

      check_signal_version("initial", c, &signal_legacy, c->legacy_broken,
                           &legacy_hits);
      check_signal_version("previous", c, &signal_prev, c->prev_broken,
                           &prev_hits);
   }
   printf("fence_server_signal: %u cases, %u broken in the initial accounting, "
          "%u broken in the previous accounting\n",
          (unsigned)(sizeof(cases) / sizeof(cases[0])), legacy_hits, prev_hits);

#if !defined(PAN_SYNC_ACCOUNT_TEST_PRE_FIX) && !defined(PAN_SYNC_ACCOUNT_TEST_PREV)
   /* CPU 等本上下文：到点与设备已丢直接推，超时与其余失败先停组 */
   struct pan_server_signal_account g = pan_server_signal_after_gpu(RET_REFUSED);
   CHECK(!pan_server_signal_after_wait(g, 0).stop_group, "reached: no stop");
   CHECK(!pan_server_signal_after_wait(g, -ENODEV).stop_group,
         "device lost: no stop");
   CHECK(pan_server_signal_after_wait(g, -ETIMEDOUT).stop_group,
         "timed out: stop the group");
   CHECK(!pan_server_signal_after_wait(pan_server_signal_after_gpu(0),
                                       -ETIMEDOUT).stop_group,
         "no CPU push after a queued GPU signal");
#endif
}

/* ---------------------------------------------------------------------------
 * 3. 提交收尾（csf_wddm_submit_finish）
 * ------------------------------------------------------------------------- */

/* 改动前 pan_csf.c 的 csf_wddm_submit_finish：两次信号按返回码串联（VM 信号失败时上下文
 * 信号不发），任一失败时 VM 点回退、上下文点不前进、本批不挂点 */
static struct pan_submit_account
legacy_submit_account(bool noop, int submit_ret, int vm_ret, int ctx_ret,
                      uint64_t vm_cur, uint64_t ctx_cur)
{
   struct pan_submit_account a = {
      .vm_unlock_point = vm_cur,
      .ctx_point = ctx_cur,
   };
   int ret = submit_ret;

   if (!ret && !noop) {
      if (vm_ret)
         ret = vm_ret;   /* 上下文信号没有发，ctx_ret 不看 */
      else if (ctx_ret)
         ret = ctx_ret;
   }
   if (ret) {
      a.note_failed = !noop;
      return a;
   }
   a.submitted = true;
   /* 放 VM 锁时记回新点与 noop 无关（改动前的代码按 ret 判）；上下文点只在真的
    * 发过信号时前进 */
   a.vm_unlock_point = vm_cur + 1;
   if (!noop)
      a.ctx_point = ctx_cur + 1;
   return a;
}

#ifdef PAN_SYNC_ACCOUNT_TEST_PRE_FIX
#define submit_under_test legacy_submit_account
#else
#define submit_under_test pan_submit_account
#endif

struct submit_case {
   const char *what;
   bool noop;
   int submit_ret, vm_ret, ctx_ret;
   /* 提交前的 VM 点与上下文点（开发板实测的栅栏值 141 与 274） */
   uint64_t vm_cur, ctx_cur;
   /* 本批真的在 GPU 上执行：提交成功，且设备没有在这一批期间被移除 */
   bool runs;
   /* 组停下之后 CPU 推两条栅栏都被拒（0xC000000D）：两个点都到不了 */
   bool cpu_push_fails;
   bool want_submitted, want_note;
   enum pan_submit_fallback want_fallback;
   uint64_t want_vm_unlock, want_ctx_point;
   /* 改动前的记账在这组上出错 */
   bool legacy_broken;
   /* 改动前 init 失败路径不看组号、提交过就无限等：这组上会永远等下去 */
   bool old_wait_hangs;
};

/* 按模型重放一次提交：两次信号排在本批之后，排进就会到点；组级失败时组先停下（作业
 * 不再执行），再由 CPU 推两条栅栏，推被拒时点不到；设备移除时栅栏被置成饱和值。
 * pre_fix_wait 为真时按改动前的 init 失败路径等本批：提交过就无限等，不看组号 */
static unsigned
submit_violations(const struct submit_case *c,
                  struct pan_submit_account (*account)(
                     bool, int, int, int, uint64_t, uint64_t),
                  bool pre_fix_wait, bool log)
{
   struct pan_submit_account a =
      account(c->noop, c->submit_ret, c->vm_ret, c->ctx_ret, c->vm_cur,
              c->ctx_cur);
   bool runs = c->runs && c->submit_ret == 0;
   const bool vm_queued = c->submit_ret == 0 && !c->noop && c->vm_ret == 0;
   const bool ctx_queued = c->submit_ret == 0 && !c->noop && c->ctx_ret == 0;
   bool ctx_reached = false, vm_reached = false;
   unsigned bad = 0;

#define VIOLATE(...)                                                           \
   do {                                                                        \
      bad++;                                                                   \
      if (log) {                                                               \
         printf("  %s: ", c->what);                                            \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
      }                                                                        \
   } while (0)

   if (a.submitted != c->want_submitted)
      VIOLATE("submitted %d, want %d", (int)a.submitted,
              (int)c->want_submitted);
   if (a.note_failed != c->want_note)
      VIOLATE("note_failed %d, want %d", (int)a.note_failed,
              (int)c->want_note);
   if (a.fallback != c->want_fallback)
      VIOLATE("fallback %d, want %d", (int)a.fallback, (int)c->want_fallback);
   if (a.vm_unlock_point != c->want_vm_unlock)
      VIOLATE("VM unlock point %" PRIu64 ", want %" PRIu64, a.vm_unlock_point,
              c->want_vm_unlock);
   if (a.ctx_point != c->want_ctx_point)
      VIOLATE("context point %" PRIu64 ", want %" PRIu64, a.ctx_point,
              c->want_ctx_point);

   /* 排在本批之后的 GPU 信号：到点说明本批执行完 */
   if (ctx_queued) {
      runs = false;
      ctx_reached = true;
   }
   if (vm_queued)
      vm_reached = true;
   /* no-op 上下文不发信号，上下文点不动：栅栏已在当前点 */
   if (c->noop)
      ctx_reached = true;

   /* 补救：VM 信号失败时 CPU 等上下文点到，再推 VM 栅栏；组级失败时组先停下，再推
    * 两条栅栏 */
   if (a.fallback == PAN_SUBMIT_FALLBACK_VM_AFTER_CTX) {
      if (!ctx_queued)
         VIOLATE("the fallback waits for a context point that is not signaled");
      runs = false;
      ctx_reached = true;
      vm_reached = true;
   } else if (a.fallback == PAN_SUBMIT_FALLBACK_STOP_GROUP) {
      runs = false;
      ctx_reached = !c->cpu_push_fails;
      vm_reached = !c->cpu_push_fails;
   }

   /* 组已停下：组号为零。init 失败路径在组号为零时不等本批（那条路径推上下文栅栏可能
    * 失败，等它会永远等），改动前不看组号、提交过就无限等 */
   const bool group_stopped = a.fallback == PAN_SUBMIT_FALLBACK_STOP_GROUP;
   const bool waits = a.submitted && !(group_stopped && !pre_fix_wait);

   /* 设备已丢：栅栏被置成饱和值，等待方放行，作业不再执行 */
   if (c->vm_ret == RET_REMOVED || c->ctx_ret == RET_REMOVED) {
      runs = false;
      ctx_reached = true;
      vm_reached = true;
   }

   /* 在 GPU 上执行过的批必须挂点：不挂点时 BO 回共用缓存就按更早的记录判空闲 */
   if (c->runs && !a.submitted)
      VIOLATE("the batch ran but its BOs keep an older record");

   /* 挂上的点必须会到：只记一个没有信号的点，等它的调用方永远等。组停下而 CPU 推被拒时
    * 点确实到不了，调用方不等它（下一条），这里不重复计 */
   if (a.submitted && !c->noop && !ctx_reached &&
       !(group_stopped && c->cpu_push_fails))
      VIOLATE("context point %" PRIu64 " is recorded but never arrives",
              a.ctx_point);

   /* 等本批的调用方不能无限等一个到不了的点 */
   if (waits && !ctx_reached)
      VIOLATE("the init failure path waits forever for context point %" PRIu64
              " that never arrives", a.ctx_point);

   /* 点到达时本批必须已经不在执行：否则 BO 在作业用完之前被判空闲 */
   if (ctx_reached && runs)
      VIOLATE("the BOs are judged idle while the batch still runs");

   /* 已经排进 GPU 的 VM 点不能分给下一批（下一批再发同一个值会被系统拒绝） */
   if (vm_queued && a.vm_unlock_point != c->vm_cur + 1)
      VIOLATE("VM point %" PRIu64 " already queued is handed to the next batch",
              c->vm_cur + 1);

   /* VM 栅栏最终要到点；组停下而 CPU 推被拒时同样到不了 */
   if (a.submitted && !c->noop && !vm_reached &&
       !(group_stopped && c->cpu_push_fails))
      VIOLATE("VM point %" PRIu64 " never arrives", c->vm_cur + 1);
#undef VIOLATE
   return bad;
}

static void
test_submit_finish(void)
{
   /* 提交前的点取开发板实测的栅栏值 141（VM 时间线）与 274（上下文栅栏） */
   static const struct submit_case cases[] = {
      {"both signals queued", false, 0, 0, 0, 141, 274, true, false, true,
       false, PAN_SUBMIT_FALLBACK_NONE, 142, 275, false, false},
      {"VM signal refused 0xC000000D, context signal queued", false, 0,
       RET_REFUSED, 0, 141, 274, true, false, true, true,
       PAN_SUBMIT_FALLBACK_VM_AFTER_CTX, 142, 275, true, false},
      {"context signal refused 0xC000000D, VM signal queued", false, 0, 0,
       RET_REFUSED, 141, 274, true, false, true, true,
       PAN_SUBMIT_FALLBACK_STOP_GROUP, 142, 275, true, false},
      {"both signals refused 0xC000000D", false, 0, RET_REFUSED, RET_REFUSED,
       141, 274, true, false, true, true, PAN_SUBMIT_FALLBACK_STOP_GROUP, 142,
       275, true, false},
      {"context signal refused, device removed", false, 0, 0, RET_REMOVED, 141,
       274, false, false, true, true, PAN_SUBMIT_FALLBACK_STOP_GROUP, 142, 275,
       true, false},
      /* 组停下之后 CPU 推上下文栅栏也被拒（0xC000000D）：本批的点到不了。改动前
       * init 失败路径提交过就无限等，这组上会永远等下去 */
      {"context signal refused, the CPU push refused too", false, 0, 0,
       RET_REFUSED, 141, 274, true, true, true, true,
       PAN_SUBMIT_FALLBACK_STOP_GROUP, 142, 275, true, true},
      {"submit refused 0xC000000D", false, RET_REFUSED, 0, 0, 141, 274, false,
       false, false, true, PAN_SUBMIT_FALLBACK_NONE, 141, 274, false, false},
      {"frontend no-op context", true, 0, 0, 0, 141, 274, false, false, true,
       false, PAN_SUBMIT_FALLBACK_NONE, 142, 274, false, false},
   };
   unsigned legacy_hits = 0, old_wait_hits = 0;

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const struct submit_case *c = &cases[i];
      unsigned bad = submit_violations(c, submit_under_test, false, true);

      CHECK(bad == 0, "submit finish '%s': %u violations", c->what, bad);

      unsigned old_bad = submit_violations(c, legacy_submit_account, false, false);

      if (c->legacy_broken) {
         CHECK(old_bad > 0, "submit finish '%s': pre-fix expected to break",
               c->what);
         legacy_hits++;
      } else {
         CHECK(old_bad == 0, "submit finish '%s': pre-fix %u violations",
               c->what, old_bad);
      }

      if (c->old_wait_hangs) {
         unsigned old_wait_bad =
            submit_violations(c, submit_under_test, true, false);

         CHECK(old_wait_bad > 0, "submit finish '%s': the pre-fix init wait was "
               "expected to hang", c->what);
         old_wait_hits++;
      }
   }
   printf("submit finish: %u cases, %u broken before the fix, %u hang in the "
          "pre-fix init wait\n",
          (unsigned)(sizeof(cases) / sizeof(cases[0])), legacy_hits,
          old_wait_hits);

#if !defined(PAN_SYNC_ACCOUNT_TEST_PRE_FIX) && !defined(PAN_SYNC_ACCOUNT_TEST_PREV)
   /* 上下文信号失败、VM 信号成功时在 GPU 上再发一次；设备已移除时不发 */
   CHECK(pan_submit_retry_ctx_signal(0, RET_REFUSED), "refused: retry once");
   CHECK(!pan_submit_retry_ctx_signal(0, RET_REMOVED), "device lost: no retry");
   CHECK(!pan_submit_retry_ctx_signal(RET_REFUSED, RET_REFUSED),
         "VM signal refused too: no retry");

   /* CPU 等上下文点：到点直接推 VM 栅栏，设备已丢不推，超时按组级失败处理 */
   struct pan_submit_account a =
      pan_submit_account(false, 0, RET_REFUSED, 0, 141, 274);

   CHECK(a.fallback == PAN_SUBMIT_FALLBACK_VM_AFTER_CTX, "VM fallback planned");
   CHECK(pan_submit_after_ctx_wait(a, 0).fallback ==
            PAN_SUBMIT_FALLBACK_VM_AFTER_CTX,
         "reached: push the VM fence");
   CHECK(pan_submit_after_ctx_wait(a, -ENODEV).fallback ==
            PAN_SUBMIT_FALLBACK_NONE,
         "device lost: no push");
   CHECK(pan_submit_after_ctx_wait(a, -ETIMEDOUT).fallback ==
            PAN_SUBMIT_FALLBACK_STOP_GROUP,
         "timed out: stop the group");
   CHECK(pan_submit_after_ctx_wait(
            pan_submit_account(false, 0, 0, 0, 141, 274), -ETIMEDOUT)
               .fallback == PAN_SUBMIT_FALLBACK_NONE,
         "no CPU wait after two queued signals");
#endif
}

/* ---------------------------------------------------------------------------
 * 4. 上下文记过失败之后的收尾
 * ------------------------------------------------------------------------- */

/*
 * 复位状态：组故障之后 csf_check_ctx_state_and_reinit 记下这次复位再重建上下文，
 * 前端在检查点读 get_device_reset_status。组状态 FATAL_FAULT 记 GUILTY；INNOCENT
 * 只在 DRM_PANTHOR_GROUP_STATE_INNOCENT 位置位时给出，单独 TIMEDOUT 仍是 GUILTY，
 * 来源串为 kernel-group-timedout（pan_csf.c 的 update_reset_status 调用）；组停下
 * （pan_context.c 的 "group-stopped"）记 UNKNOWN。
 */
struct reset_case {
   const char *what;
   enum pipe_reset_status recorded;
   const char *recorded_source;
};

/* 改前的写法：csf_init_context 成功时无条件把复位状态写回 PIPE_NO_RESET，重建成功
 * 之后不补记 */
static void
legacy_reinit(enum pipe_reset_status *status, const char **source,
              enum pipe_reset_status recorded, const char *recorded_source)
{
   (void)source;
   (void)recorded;
   (void)recorded_source;
   *status = PIPE_NO_RESET;
}

/* 现在的写法：csf_init_context 成功时仍按上游写法写回 PIPE_NO_RESET，
 * panfrost_context_reinit 随后把重建之前记下的状态重新记一遍 */
static void
reinit_success(enum pipe_reset_status *status, const char **source,
               enum pipe_reset_status recorded, const char *recorded_source)
{
   *status = PIPE_NO_RESET;
   pan_csf_reset_note(status, source, recorded, recorded_source);
}

#ifdef PAN_SYNC_ACCOUNT_TEST_PRE_FIX
#define reinit_under_test legacy_reinit
#else
#define reinit_under_test reinit_success
#endif

static void
test_reset_status_after_reinit(void)
{
   static const struct reset_case cases[] = {
      {"group fatal fault", PIPE_GUILTY_CONTEXT_RESET,
       "kernel-group-fatal-fault"},
      {"group timed out", PIPE_GUILTY_CONTEXT_RESET, "kernel-group-timedout"},
      {"group timed out, innocent bit set", PIPE_INNOCENT_CONTEXT_RESET,
       "kernel-group-timedout"},
      {"group stopped", PIPE_UNKNOWN_CONTEXT_RESET, "group-stopped"},
      {"no reset", PIPE_NO_RESET, NULL},
   };
   const unsigned n = sizeof(cases) / sizeof(cases[0]);
   unsigned legacy_lost = 0;

   for (unsigned i = 0; i < n; i++) {
      const struct reset_case *c = &cases[i];
      enum pipe_reset_status status = PIPE_NO_RESET;
      const char *source = NULL;

      /* 组故障：记下这次复位 */
      pan_csf_reset_note(&status, &source, c->recorded, c->recorded_source);
      CHECK(status == c->recorded, "reset '%s': recorded", c->what);

      /* 重建成功 */
      reinit_under_test(&status, &source, c->recorded, c->recorded_source);

      /* 前端在检查点读走：这次复位仍要读得到（改前的写法在这一步读不到） */
      CHECK(pan_csf_reset_take(&status) == c->recorded,
            "reset '%s': the frontend reads the reset after the reinit",
            c->what);
      CHECK(status == PIPE_NO_RESET, "reset '%s': read once", c->what);

      /* 来源串：记过复位时保留 */
      if (c->recorded != PIPE_NO_RESET)
         CHECK(source != NULL && strcmp(source, c->recorded_source) == 0,
               "reset '%s': source kept", c->what);
   }

   /* 改前的写法：重建成功之后前端读不到这次复位 */
   for (unsigned i = 0; i < n; i++) {
      const struct reset_case *c = &cases[i];
      enum pipe_reset_status status = PIPE_NO_RESET;
      const char *source = NULL;

      pan_csf_reset_note(&status, &source, c->recorded, c->recorded_source);
      legacy_reinit(&status, &source, c->recorded, c->recorded_source);
      if (c->recorded != PIPE_NO_RESET) {
         CHECK(pan_csf_reset_take(&status) == PIPE_NO_RESET,
               "reset '%s': the pre-fix reinit loses the reset", c->what);
         legacy_lost++;
      }
   }
   printf("reset status: %u cases, %u lost before the fix\n", n, legacy_lost);

   /* 优先级：GUILTY 覆盖一切，UNKNOWN 覆盖 INNOCENT，INNOCENT 只覆盖"没有复位" */
   enum pipe_reset_status status = PIPE_NO_RESET;
   const char *source = NULL;

   pan_csf_reset_note(&status, &source, PIPE_INNOCENT_CONTEXT_RESET, "innocent");
   pan_csf_reset_note(&status, &source, PIPE_UNKNOWN_CONTEXT_RESET, "unknown");
   CHECK(status == PIPE_UNKNOWN_CONTEXT_RESET && strcmp(source, "unknown") == 0,
         "precedence: unknown overrides innocent");
   pan_csf_reset_note(&status, &source, PIPE_INNOCENT_CONTEXT_RESET, "innocent");
   CHECK(status == PIPE_UNKNOWN_CONTEXT_RESET && strcmp(source, "unknown") == 0,
         "precedence: innocent does not override unknown");
   pan_csf_reset_note(&status, &source, PIPE_GUILTY_CONTEXT_RESET, "guilty");
   CHECK(status == PIPE_GUILTY_CONTEXT_RESET && strcmp(source, "guilty") == 0,
         "precedence: guilty overrides everything");
   pan_csf_reset_note(&status, &source, PIPE_UNKNOWN_CONTEXT_RESET, "unknown");
   CHECK(status == PIPE_GUILTY_CONTEXT_RESET && strcmp(source, "guilty") == 0,
         "precedence: unknown does not override guilty");
   pan_csf_reset_note(&status, &source, PIPE_NO_RESET, NULL);
   CHECK(status == PIPE_GUILTY_CONTEXT_RESET, "PIPE_NO_RESET does not clear");
   CHECK(pan_csf_reset_take(&status) == PIPE_GUILTY_CONTEXT_RESET,
         "take returns the status");
   CHECK(status == PIPE_NO_RESET, "take clears the status");
   CHECK(pan_csf_reset_take(&status) == PIPE_NO_RESET, "second take sees nothing");
}

/*
 * 拆上下文的次序。上下文记过提交失败时，清理只等有限的时间（pan_csf_wddm.h 的
 * CSF_CLEANUP_FAILED_WAIT_NS，5 秒），超时之后在途批可能仍在执行。内核销毁 tiler
 * heap 时立即释放全部块（driver/heap.c 的 RkgHeapDestroyLocked），不查是否仍在使用；
 * 销毁在槽的组时发 TERMINATE 并等固件应答（driver/group.c 的 RkgGroupDestroyWddm），
 * 之后组不再访问 tiler heap。
 */
enum teardown_step {
   STEP_NONE = 0,
   STEP_GROUP,
   STEP_HEAP,
};

struct teardown_trace {
   enum teardown_step first;
   enum teardown_step second;
   unsigned calls;
};

static void
trace_group(void *cookie)
{
   struct teardown_trace *t = cookie;

   if (t->calls++ == 0)
      t->first = STEP_GROUP;
   else
      t->second = STEP_GROUP;
}

static void
trace_heap(void *cookie)
{
   struct teardown_trace *t = cookie;

   if (t->calls++ == 0)
      t->first = STEP_HEAP;
   else
      t->second = STEP_HEAP;
}

static const struct pan_csf_teardown_ops trace_ops = {
   .destroy_group = trace_group,
   .destroy_tiler_heap = trace_heap,
};

/* 改前的次序：先销毁 tiler heap、再销毁组。上游 panthor 的清理这样写，因为那里等
 * 上下文栅栏没有时限且断言成功，GPU 已空闲 */
static void
legacy_teardown_run(const struct pan_csf_teardown_ops *ops, void *cookie)
{
   ops->destroy_tiler_heap(cookie);
   ops->destroy_group(cookie);
}

#ifdef PAN_SYNC_ACCOUNT_TEST_PRE_FIX
#define teardown_under_test legacy_teardown_run
#else
#define teardown_under_test pan_csf_teardown_run
#endif

/* 内核侧的小模型：销毁 tiler heap 时组若仍在执行，块在作业用完之前就被释放 */
struct teardown_model {
   bool group_running;
   bool use_after_free;
};

static void
model_destroy_group(void *cookie)
{
   ((struct teardown_model *)cookie)->group_running = false;
}

static void
model_destroy_heap(void *cookie)
{
   struct teardown_model *m = cookie;

   if (m->group_running)
      m->use_after_free = true;
}

static const struct pan_csf_teardown_ops model_ops = {
   .destroy_group = model_destroy_group,
   .destroy_tiler_heap = model_destroy_heap,
};

static void
test_teardown_order(void)
{
   struct teardown_trace trace = {0};

   teardown_under_test(&trace_ops, &trace);
   CHECK(trace.calls == 2, "teardown: two steps, %u called", trace.calls);
   CHECK(trace.first == STEP_GROUP, "teardown: the group is destroyed first");
   CHECK(trace.second == STEP_HEAP,
         "teardown: the tiler heap is destroyed second");

   /* 有限等待超时：组仍在执行 */
   struct teardown_model m = {.group_running = true};

   teardown_under_test(&model_ops, &m);
   CHECK(!m.use_after_free,
         "teardown: the tiler heap is not freed under a running group");

   /* 改前的次序在同一组输入上释放仍在使用的块 */
   struct teardown_model old = {.group_running = true};

   legacy_teardown_run(&model_ops, &old);
   CHECK(old.use_after_free,
         "teardown: the pre-fix order frees the heap under a running group");

   /* 等待到点（GPU 空闲）时两种次序都安全 */
   struct teardown_model idle = {.group_running = false};

   legacy_teardown_run(&model_ops, &idle);
   CHECK(!idle.use_after_free, "teardown: idle GPU, the pre-fix order is safe");
}

int
main(void)
{
#if defined(PAN_SYNC_ACCOUNT_TEST_PRE_FIX)
   printf("pan_sync_account_test: testing the initial accounting\n");
#elif defined(PAN_SYNC_ACCOUNT_TEST_PREV)
   printf("pan_sync_account_test: testing the previous accounting\n");
#endif
   test_server_sync();
   test_server_signal();
   test_submit_finish();
   test_reset_status_after_reinit();
   test_teardown_order();

   if (failures) {
      printf("pan_sync_account_test: %d failures\n", failures);
      return 1;
   }
   printf("pan_sync_account_test: all passed\n");
   return 0;
}
