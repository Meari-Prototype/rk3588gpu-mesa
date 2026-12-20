/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 第三方库调用期间的 abort() 拦截。用途与约束见 d3d12_abort_guard.h。
 *
 * C 运行库的行为（Windows SDK 10.0.26100.0 的 UCRT 源码 ucrt/startup/abort.cpp、
 * ucrt/misc/signal.cpp、ucrt/startup/assert.cpp）：
 *   - 失败的 assert 调用 _wassert，按错误模式把文本写到标准错误（或弹消息框），
 *     随后调用 abort()，期间不持有运行库的锁。
 *   - abort() 读 SIGABRT 的处理函数：不是 SIG_DFL 时调用 raise(SIGABRT)；处理函数
 *     返回后，按 _CALL_REPORTFAULT 以 __fastfail 结束进程。
 *   - raise 在信号锁内读出处理函数并把它复位为 SIG_DFL（只生效一次），在 __finally
 *     里放开锁之后才调用它，处理函数因此可以 longjmp 离开。Windows 的 longjmp 按
 *     异常展开的方式逐帧退回 setjmp 所在的帧。
 *
 * 处理函数只在至少有一个线程处于保护区内时装着：第一个进入的线程装上并记下原来
 * 的处理函数，最后一个离开的线程放回原来的处理函数。x64 的驱动 DLL 用私有 UCRT，
 * ARM64 与 x86 用系统共享的 ucrtbase.dll（src/util/meson.build 的
 * MESA_WIN32_PRIVATE_UCRT 判定），后者的处理函数是全进程共用的，因此不在保护区
 * 之外留下本模块的处理函数；保护期间别的线程或应用调用 abort() 时，交给原来的
 * 处理函数（是函数时）后返回，结束进程的行为与没有本模块时相同。
 *
 * 文档：D12-DXIL-DXSPV
 */

#include "d3d12_abort_guard.h"

#include <setjmp.h>
#include <signal.h>
#include <stddef.h>
#include <windows.h>

typedef void (*signal_fn)(int);

/* 本线程当前的返回点；不在保护区内时为 NULL。 */
static __declspec(thread) jmp_buf *guard_return;

/* 下面三项由 guard_lock 保护。guard_depth 是各线程处于保护区的层数之和；
 * saved_handler 是装上本模块的处理函数之前的那个（没有时为 SIG_DFL）。 */
static SRWLOCK guard_lock = SRWLOCK_INIT;
static unsigned guard_depth;
static volatile signal_fn saved_handler = SIG_DFL;

static void (*volatile test_hook)(void);

static void
on_sigabrt(int sig)
{
   jmp_buf *target = guard_return;
   signal_fn previous;

   if (target != NULL) {
      /* raise 调用本函数之前已把处理函数复位为 SIG_DFL。先重新装上，再离开：
       * 本线程回到 d3d12_abort_guard_run、走到 guard_leave 之前，其余仍在
       * 保护区内的线程若也调用 abort()，仍由本函数拦下。本线程此刻仍计在
       * guard_depth 里，最后一个离开的线程放回原处理函数之前不会有人改它。 */
      signal(SIGABRT, on_sigabrt);
      guard_return = NULL;
      longjmp(*target, 1);
   }
   /* 不是保护区内的线程：交给原来的处理函数（是函数时），然后返回，abort()
    * 照原行为结束进程。 */
   previous = saved_handler;
   if (previous != SIG_DFL && previous != SIG_IGN && previous != SIG_ERR)
      previous(sig);
}

/* 装上本模块的处理函数（持锁调用）。signal 交回的不是本函数时，那是装上之前
 * 的（第一次）或保护期间别人另装的处理函数，记下它，离开时放回。raise 已把它
 * 复位为 SIG_DFL 时交回 SIG_DFL，不覆盖记下的那个。 */
static void
install_locked(int first)
{
   signal_fn old = signal(SIGABRT, on_sigabrt);

   if (old == SIG_ERR || old == on_sigabrt)
      return;
   if (first || old != SIG_DFL)
      saved_handler = old;
}

static void
guard_enter(void)
{
   AcquireSRWLockExclusive(&guard_lock);
   install_locked(guard_depth == 0);
   guard_depth++;
   ReleaseSRWLockExclusive(&guard_lock);
}

/* 离开保护区。最后一层放回原来的处理函数；否则再装一次本模块的处理函数
 * （on_sigabrt 离开前已重新装上，这里兜住其间被复位的情形）。 */
static void
guard_leave(void)
{
   AcquireSRWLockExclusive(&guard_lock);
   guard_depth--;
   if (guard_depth == 0) {
      signal_fn cur = signal(SIGABRT, saved_handler);

      /* 保护期间应用另装了处理函数（换掉了本模块的）时保留应用的那个。 */
      if (cur != on_sigabrt && cur != SIG_DFL && cur != SIG_ERR)
         signal(SIGABRT, cur);
      saved_handler = SIG_DFL;
   } else {
      install_locked(0);
   }
   ReleaseSRWLockExclusive(&guard_lock);
}

int
d3d12_abort_guard_run(d3d12_abort_guard_fn fn, void *arg)
{
   jmp_buf here;
   jmp_buf *outer = guard_return;
   void (*hook)(void) = test_hook;

   guard_enter();
   if (setjmp(here) != 0) {
      /* 从 on_sigabrt 回来：恢复外层的返回点。 */
      guard_return = outer;
      guard_leave();
      return 1;
   }
   guard_return = &here;
   if (hook != NULL)
      hook();
   fn(arg);
   guard_return = outer;
   guard_leave();
   return 0;
}

void
d3d12_abort_guard_set_test_hook(void (*hook)(void))
{
   test_hook = hook;
}
