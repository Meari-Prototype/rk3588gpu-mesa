/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 一次提交的等待判定（pan_fence_wait.h），主机单测。
 *
 * 判定是 pan_fence_wait.h 的纯函数，pan_fence.c 的 panfrost_fence_finish 用同一份。
 * 每组输入先按改前的写法算一遍（legacy_verdict，逐条照 pan_fence.c 改前的分支：
 * point == 0 → 完成；wait 回 0 或 -ENODEV → 完成；其余 → 未完成），再按判定算一遍。
 * lost_cases 的 7 组都必须"改前报成功、改后 LOST"，测试逐组断言并数出总数——少
 * 一组就说明这条输入不再能证明提前报成功。
 *
 * 另外两组：相对时限换绝对时限（test_abs_timeout_sat，改前的和会回绕）与等待那一路
 * 一轮之后要不要再等一轮（test_fence_finish_retry，改前只等一次）。
 *
 * 输入取自开发板日志（开发板实测）：
 *   - 起点一遍 Math：内核判组不可用时的肇事栅栏 460161（
 *     11-klog-math.txt 的 retire 行），同进程的组号 4139～4147；建组回 0xC0000017、
 *     提交回 0xC01E0200（4-crashlogs.txt 的 039-Math.err）。
 *   - 另一次运行：肇事栅栏 792923、组号 4186/4188，
 *     提交计数 fence submitted 806368 completed 806368。
 *   - TDR 饱和值 UINT64_MAX 取自 pan_wddm_fence.h 的 PAN_WDDM_FENCE_TDR_VALUE 说明。
 *   没用到的数值（例如等待点 1384）是按"同一栅栏的前一个点"造的，用来看未到点。
 * 文档：D3D-GAL-FLUSH
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "pan_fence_wait.h"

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

/* pan_fence.c 改前的判定（zink 同款）：point == 0 恒满足，CPU 等待回 0 或
 * -ENODEV 都算完成。只在本测试里用来证明这些输入在改前会当成功 */
static bool
legacy_verdict(const struct pan_fence_wait_input *in)
{
   if (in->point == 0)
      return true;
   return in->ret == 0 || in->ret == -ENODEV;
}

struct wait_case {
   const char *what;
   struct pan_fence_wait_input in;
   enum pan_fence_wait_verdict want;
};

static void
run_cases(const struct wait_case *cases, unsigned count, unsigned *fixed)
{
   for (unsigned i = 0; i < count; i++) {
      const struct pan_fence_wait_input *in = &cases[i].in;
      enum pan_fence_wait_verdict got = pan_fence_wait_verdict(in);

      CHECK(got == cases[i].want,
            "%s: error %d point %" PRIu64 " current %" PRIu64 " ret %d -> %d,"
            " want %d",
            cases[i].what, (int)in->fence_error, in->point, in->current,
            in->ret, (int)got, (int)cases[i].want);

      if (cases[i].want == PAN_FENCE_WAIT_LOST) {
         /* 这几组就是改前"GPU 没完成却报成功"的现场：改前的判定必须为真，
          * 否则这组输入证明不了任何事 */
         CHECK(legacy_verdict(in),
               "%s: the pre-fix verdict was expected to report success",
               cases[i].what);
         if (legacy_verdict(in) && got == PAN_FENCE_WAIT_LOST) {
            printf("fixed: %s (pre-fix code reported success)\n", cases[i].what);
            (*fixed)++;
         }
      }
   }
}

/* 上下文栅栏的等待（pan_context.c 的 panfrost_wait_context_fence）
 * 拿到一次等待结果之后该做什么。只信 CPU 等待的返回码（回 0 = 完成）时，
 * 读数落后于点也往下走，读回路径会在作业写完之前读。这里逐组断言判定，
 * 并数出"只信返回码时会当完成"的组数 */
struct context_wait_case {
   const char *what;
   struct pan_fence_wait_input in;
   enum pan_context_fence_wait_action want;
};

static void
test_context_fence_actions(void)
{
   static const struct context_wait_case cases[] = {
      /* 开发板的现场：CPU 等待回 0，读数还差一个点。改前直接当完成 */
      {
         .what = "wait returned 0, reading behind the point",
         .in = {false, 460161, 460160, 0},
         .want = PAN_CONTEXT_FENCE_WAIT_RETRY,
      },
      {
         .what = "wait returned 0, reading far behind the point",
         .in = {false, 806368, 792923, 0},
         .want = PAN_CONTEXT_FENCE_WAIT_RETRY,
      },
      {
         .what = "reading reached the point",
         .in = {false, 460161, 460161, 0},
         .want = PAN_CONTEXT_FENCE_WAIT_DONE,
      },
      {
         .what = "reading passed the point",
         .in = {false, 460161, 460162, 0},
         .want = PAN_CONTEXT_FENCE_WAIT_DONE,
      },
      {
         .what = "nothing submitted on this context",
         .in = {false, 0, 0, 0},
         .want = PAN_CONTEXT_FENCE_WAIT_DONE,
      },
      {
         .what = "wait timed out",
         .in = {false, 460161, 460100, -ETIMEDOUT},
         .want = PAN_CONTEXT_FENCE_WAIT_FAIL,
      },
      {
         .what = "wait reports the device lost",
         .in = {false, 460161, 460100, -ENODEV},
         .want = PAN_CONTEXT_FENCE_WAIT_FAIL,
      },
      {
         .what = "TDR saturation seen by a successful-looking wait",
         .in = {false, 460161, PAN_FENCE_WAIT_TDR_VALUE, 0},
         .want = PAN_CONTEXT_FENCE_WAIT_FAIL,
      },
   };

   unsigned retried = 0;

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      enum pan_context_fence_wait_action got =
         pan_context_fence_wait_action(&cases[i].in);

      CHECK(got == cases[i].want,
            "%s: point %" PRIu64 " current %" PRIu64 " ret %d -> %d, want %d",
            cases[i].what, cases[i].in.point, cases[i].in.current,
            cases[i].in.ret, (int)got, (int)cases[i].want);

      /* 改前只看返回码：回 0 就当完成 */
      const bool legacy_complete = cases[i].in.point == 0 || cases[i].in.ret == 0;

      if (cases[i].want == PAN_CONTEXT_FENCE_WAIT_RETRY) {
         CHECK(legacy_complete,
               "%s: the pre-fix code was expected to treat it as complete",
               cases[i].what);
         retried += legacy_complete;
      }
   }

   /* 改前当完成、改后要再等的组数写死：少一组就说明这条输入不再能证明提前读回 */
   CHECK(retried == 2, "expected 2 cases where the pre-fix code proceeded, got %u",
         retried);
}

/* 提交失败之后重建上下文的整条路径，按 pan_csf.c 与 pan_context.c 的调用次序
 * 走一遍判定：
 *   1. 提交失败，panfrost_context_note_failed_submit 置标记；
 *   2. 重建的 cleanup 等最后一次成功提交的点（SUBMITTED_WORK），init 批的等待
 *      同样只看读数——改前这两处见标记当场回 -ENODEV，init 批的等待失败，重建
 *      必定失败，上下文永久丢失；
 *   3. 前端此时的等待仍报设备丢失（失败那一批从未执行）；
 *   4. 重建成功之后的第一份快照带走 error，再下一份干净。
 * 栅栏取值用开发板实测：起点一遍 Math 的肇事栅栏 460161；init 批的信号点按
 * "下一个点"造（460162）。 */
static void
test_reinit_after_failed_submit(void)
{
   bool submit_failed = false;
   bool context_is_init = true;

   /* 1：提交失败 */
   submit_failed = true;

   /* 2：cleanup 等在途批：点 460161 已到点 */
   CHECK(!pan_context_fence_wait_fails_early(
            submit_failed, PAN_CONTEXT_FENCE_WAITER_SUBMITTED_WORK),
         "teardown must wait for submitted work despite the failure flag");
   struct pan_fence_wait_input teardown = {false, 460161, 460161, 0};
   CHECK(pan_context_fence_wait_action(&teardown) == PAN_CONTEXT_FENCE_WAIT_DONE,
         "teardown wait on the last successful point completes");
   context_is_init = false;

   /* 2：init 批交出，点 460162。等待回 0、读数先落后一个点再到点 */
   CHECK(!pan_context_fence_wait_fails_early(
            submit_failed, PAN_CONTEXT_FENCE_WAITER_SUBMITTED_WORK),
         "the init batch wait must not fail on the old failure flag");
   struct pan_fence_wait_input init_behind = {false, 460162, 460161, 0};
   struct pan_fence_wait_input init_done = {false, 460162, 460162, 0};
   CHECK(pan_context_fence_wait_action(&init_behind) ==
            PAN_CONTEXT_FENCE_WAIT_RETRY,
         "init batch: reading behind its point retries");
   CHECK(pan_context_fence_wait_action(&init_done) == PAN_CONTEXT_FENCE_WAIT_DONE,
         "init batch: reading at its point completes");
   context_is_init = true;

   /* 3：前端的等待仍报失败（改前 init 批也走这一口径，因而失败） */
   CHECK(pan_context_fence_wait_fails_early(submit_failed,
                                            PAN_CONTEXT_FENCE_WAITER_CALLER),
         "front-end waits still report the unreported failure");

   /* 4：快照交付 */
   CHECK(pan_fence_snapshot_take_failure(&submit_failed, context_is_init),
         "the first snapshot after a successful reinit carries the error");
   CHECK(!pan_fence_snapshot_take_failure(&submit_failed, context_is_init),
         "the next snapshot is clean");
   CHECK(!pan_context_fence_wait_fails_early(submit_failed,
                                             PAN_CONTEXT_FENCE_WAITER_CALLER),
         "after delivery, front-end waits look at the fence again");

   /* 健康上下文上两类等待都不提前失败 */
   CHECK(!pan_context_fence_wait_fails_early(false,
                                             PAN_CONTEXT_FENCE_WAITER_CALLER),
         "healthy context, caller waiter");
   CHECK(!pan_context_fence_wait_fails_early(
            false, PAN_CONTEXT_FENCE_WAITER_SUBMITTED_WORK),
         "healthy context, submitted-work waiter");
}

/* 相对时限换绝对时限（pan_fence_wait.h 的 pan_abs_timeout_sat），
 * panfrost_wddm_context_sync 用它。改前的写法是 t0 + timeout：时限为无限
 *（OS_TIMEOUT_INFINITE，与 PAN_FENCE_WAIT_INFINITE 同值）时和回绕成 t0 - 1，
 * 等待当场超时。数值取 t0 = 1 秒（0x3b9aca00）、时限 2 秒（0x77359400），
 * 以及 INT64_MAX 两侧的取值。 */
static uint64_t
legacy_abs_timeout(uint64_t t0, uint64_t timeout)
{
   return t0 + timeout;
}

struct abs_timeout_case {
   const char *what;
   uint64_t t0;
   uint64_t timeout;
   uint64_t want;
};

static void
test_abs_timeout_sat(void)
{
   static const struct abs_timeout_case cases[] = {
      { "timeout 0 keeps t0", 0x3b9aca00, 0, 0x3b9aca00 },
      { "1 s + 2 s", 0x3b9aca00, 0x77359400, 0xb2d05e00 },
      { "OS_TIMEOUT_INFINITE stays infinite", 0x3b9aca00, UINT64_MAX,
        PAN_FENCE_WAIT_INFINITE },
      { "INT64_MAX as a relative timeout is infinite", 0x3b9aca00,
        0x7fffffffffffffff, PAN_FENCE_WAIT_INFINITE },
      { "a timeout above INT64_MAX is infinite", 0x3b9aca00,
        0x8000000000000000, PAN_FENCE_WAIT_INFINITE },
      { "the largest sum that fits", 0x7ffffffffffffffa, 5,
        0x7fffffffffffffff },
      { "one more than fits", 0x7ffffffffffffffa, 6, PAN_FENCE_WAIT_INFINITE },
      { "INT64_MAX from t0 = 0", 0, 0x7fffffffffffffff, 0x7fffffffffffffff },
   };

   unsigned wrapped = 0;

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const uint64_t got = pan_abs_timeout_sat(cases[i].t0, cases[i].timeout);

      CHECK(got == cases[i].want,
            "%s: t0 %" PRIu64 " timeout 0x%" PRIx64 " -> 0x%" PRIx64
            ", want 0x%" PRIx64,
            cases[i].what, cases[i].t0, cases[i].timeout, got, cases[i].want);

      /* 这几组就是改前回绕的现场：改前算出的和与期望不同，否则这组输入证明不了
       * 任何事 */
      if (legacy_abs_timeout(cases[i].t0, cases[i].timeout) != cases[i].want) {
         printf("fixed: %s (pre-fix sum was 0x%" PRIx64 ")\n", cases[i].what,
                legacy_abs_timeout(cases[i].t0, cases[i].timeout));
         wrapped++;
      }
   }

   /* 回绕的组数写死：少一组就说明有一条输入不再能证明改前的相加回绕 */
   CHECK(wrapped == 4, "expected 4 cases where the pre-fix sum wrapped, got %u",
         wrapped);
}

/* 等待那一路一轮之后要不要再等一轮（pan_fence_wait.h 的
 * pan_fence_wait_should_retry），panfrost_fence_finish 用它。读数取起点已有的
 * 开发板实测值：点 460161 读数 460160，点 806368 读数 792923。改前只等一次就按
 * 判定收尾，读数落后那两组回"未完成"。 */
struct retry_case {
   const char *what;
   struct pan_fence_wait_input in;
   uint64_t now_ns;
   uint64_t abs_timeout_ns;
   bool want;
};

static void
test_fence_finish_retry(void)
{
   static const struct retry_case cases[] = {
      { "wait returned 0, reading behind the point, no deadline",
        { false, 460161, 460160, 0 }, 1, PAN_FENCE_WAIT_INFINITE, true },
      { "wait returned 0, reading far behind the point, deadline ahead",
        { false, 806368, 792923, 0 }, 1, 1000, true },
      { "wait returned 0, reading behind the point, deadline reached",
        { false, 460161, 460160, 0 }, 1000, 1000, false },
      { "the wait timed out", { false, 806368, 792923, -ETIMEDOUT }, 1,
        PAN_FENCE_WAIT_INFINITE, false },
      { "the fence reads TDR saturation",
        { false, 460161, PAN_FENCE_WAIT_TDR_VALUE, 0 }, 1,
        PAN_FENCE_WAIT_INFINITE, false },
      { "the reading reached the point", { false, 460161, 460161, 0 }, 1,
        PAN_FENCE_WAIT_INFINITE, false },
      { "nothing submitted on this context", { false, 0, 0, 0 }, 1,
        PAN_FENCE_WAIT_INFINITE, false },
      { "the wait reports the device lost",
        { false, 460161, 460100, -ENODEV }, 1, PAN_FENCE_WAIT_INFINITE, false },
   };

   unsigned retried = 0;

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const bool got = pan_fence_wait_should_retry(
         &cases[i].in, cases[i].now_ns, cases[i].abs_timeout_ns);

      CHECK(got == cases[i].want,
            "%s: point %" PRIu64 " current %" PRIu64 " ret %d now %" PRIu64
            " deadline 0x%" PRIx64 " -> %d, want %d",
            cases[i].what, cases[i].in.point, cases[i].in.current,
            cases[i].in.ret, cases[i].now_ns, cases[i].abs_timeout_ns,
            (int)got, (int)cases[i].want);

      if (got)
         retried++;
   }

   /* 再等的两组写死：少一组就说明有一条输入不再能证明改前提前回"未完成" */
   CHECK(retried == 2, "expected 2 cases that wait again, got %u", retried);
}

int
main(void)
{
   /* 另一次运行：fence 792923 没到点时 CPU 等待遇到设备丢失。若当作成功，调用方
    * 读回的是 CTS 预填的 0xffffdead 或缓冲中此前的内容（-nan） */
   static const struct wait_case lost_cases[] = {
      { "board 11-04: fence 792923 wait hits device loss",
        { false, 792923, 792000, -ENODEV }, PAN_FENCE_WAIT_LOST },
      { "board 11-03: fence 460161 wait hits device loss",
        { false, 460161, 460100, -ENODEV }, PAN_FENCE_WAIT_LOST },
      { "TDR saturation while polling (timeout 0)",
        { false, 792923, PAN_FENCE_WAIT_TDR_VALUE, -ENODEV },
        PAN_FENCE_WAIT_LOST },
      { "TDR saturation seen by a successful-looking wait",
        { false, 792923, PAN_FENCE_WAIT_TDR_VALUE, 0 }, PAN_FENCE_WAIT_LOST },
      /* 提交失败后建的快照：point 还是上一次已到点的值（起点一遍：建组回
       * 0xC0000017、提交回 0xC01E0200，随后 device lost during fence wait） */
      { "snapshot after a failed submit (point 0)",
        { true, 0, 0, 0 }, PAN_FENCE_WAIT_LOST },
      { "snapshot after a failed submit (old completed point)",
        { true, 460161, 460161, 0 }, PAN_FENCE_WAIT_LOST },
      /* reinit 失败后上下文丢失、建批早退，刷新时点还是上一次的 */
      { "snapshot from a lost context (reinit failed)",
        { true, 792923, 806368, 0 }, PAN_FENCE_WAIT_LOST },
   };

   /* 未完成：等待返回 0 但读数没到点（旧快照 / 别的读法），以及超时 */
   static const struct wait_case pending_cases[] = {
      { "poll before the point (no wait)",
        { false, 792923, 792000, 0 }, PAN_FENCE_WAIT_PENDING },
      { "bounded wait timed out",
        { false, 792923, 792000, -ETIMEDOUT }, PAN_FENCE_WAIT_PENDING },
      { "wait returned 0 but the reading is behind the point",
        { false, 460161, 460160, 0 }, PAN_FENCE_WAIT_PENDING },
   };

   /* 完成：读数到点、或本上下文从未成功提交（空刷新） */
   static const struct wait_case complete_cases[] = {
      { "point reached exactly",
        { false, 460161, 460161, 0 }, PAN_FENCE_WAIT_COMPLETE },
      { "point passed by a later signal on the same context fence",
        { false, 460161, 460162, 0 }, PAN_FENCE_WAIT_COMPLETE },
      { "board 11-04: completed counter 806368 at point 806368",
        { false, 806368, 806368, 0 }, PAN_FENCE_WAIT_COMPLETE },
      { "nothing submitted on this context",
        { false, 0, 0, 0 }, PAN_FENCE_WAIT_COMPLETE },
   };

   unsigned fixed = 0;

   run_cases(lost_cases, sizeof(lost_cases) / sizeof(lost_cases[0]), &fixed);
   run_cases(pending_cases, sizeof(pending_cases) / sizeof(pending_cases[0]),
             &fixed);
   run_cases(complete_cases, sizeof(complete_cases) / sizeof(complete_cases[0]),
             &fixed);

   test_context_fence_actions();
   test_reinit_after_failed_submit();
   test_abs_timeout_sat();
   test_fence_finish_retry();

   /* 改前判定报成功、改后判 LOST 的用例一共 7 个（lost_cases 全表）。数字写死：
    * 少一个就说明有一组输入不再能证明"改前会提前报成功" */
   printf("pre-fix code reported success on %u case(s)\n", fixed);
   CHECK(fixed == 7, "expected 7 cases where the pre-fix verdict succeeded, got %u",
         fixed);
   CHECK(fixed >= 1, "at least one case must prove the pre-fix verdict succeeded");

   /* 快照的 error 标记：提交失败过、或上下文已丢失时都要打 */
   CHECK(!pan_fence_snapshot_has_error(false, true), "healthy context");
   CHECK(pan_fence_snapshot_has_error(true, true), "context with a failed submit");
   CHECK(pan_fence_snapshot_has_error(false, false), "lost context");
   CHECK(pan_fence_snapshot_has_error(true, false), "lost context after failures");

   /* 失败标记的交付（返工条）：重建成功（is_init 真）也不清标记；快照带走
    * error 时才清，之后新快照干净。同一 Flush 里先失败、后重建成功，交出的
    * 快照必须带 error */
   bool failed = true;
   CHECK(pan_fence_snapshot_take_failure(&failed, true),
         "reinit success must not drop the unreported failure");
   CHECK(!failed, "handing the failure to the snapshot clears the flag");

   bool clean = false;
   CHECK(!pan_fence_snapshot_take_failure(&clean, true),
         "a healthy context's snapshot carries no error");
   CHECK(!clean, "a healthy snapshot leaves the flag clear");

   bool lost = false;
   CHECK(pan_fence_snapshot_take_failure(&lost, false),
         "a lost context's snapshot always carries error");
   CHECK(!lost, "lost state is not stored in the failure flag");

   /* 丢失的上下文上还留着未上报的失败：快照照样带 error，标记保持原样——
    * 丢失是持续状态，不由快照的交付清掉 */
   bool lost_failed = true;
   CHECK(pan_fence_snapshot_take_failure(&lost_failed, false),
         "a lost context's snapshot carries error after a failed submit");
   CHECK(lost_failed, "a lost context does not clear the failure flag");

   if (failures) {
      printf("pan_fence_wait_test: %d failure(s)\n", failures);
      return 1;
   }

   printf("pan_fence_wait_test: all checks passed\n");
   return 0;
}
