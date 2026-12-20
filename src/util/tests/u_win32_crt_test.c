/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * util_win32_crt_report_to_stderr 的单测：调用一次，再从本进程的 CRT 读回设置。
 *
 * 本程序与被测函数链接的是同一份 CRT（同一个构建档的 b_vscrt 与链接参数），所以
 * 读回的就是被测函数改的那一份：
 *   - 私有 UCRT 的构建（MESA_WIN32_PRIVATE_UCRT=1，x64 档）：返回 true；
 *     _set_error_mode(_REPORT_ERRMODE) 读回 _OUT_TO_STDERR；abort 行为里
 *     _WRITE_ABORT_MSG 已清、_CALL_REPORTFAULT 仍在（WER 转储不受影响）。
 *   - 共享 UCRT 的构建（x86、ARM64 的混合 CRT）：返回 false，错误模式与 abort 行为
 *     与调用前相同。
 * 调用前先把错误模式置回 _OUT_TO_DEFAULT，abort 行为置为两位都在，保证读回的变化
 * 只能来自被测函数。
 * 文档：D12-PVK-LINK
 */

#include <stdio.h>
#include <stdlib.h>

#include "u_win32_crt.h"

#ifndef MESA_WIN32_PRIVATE_UCRT
#error "MESA_WIN32_PRIVATE_UCRT must be defined by src/util/meson.build"
#endif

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

/* 只读当前 abort 行为：掩码为 0 时 _set_abort_behavior 不改任何位，返回原值。 */
static unsigned
abort_behavior(void)
{
   return _set_abort_behavior(0, 0);
}

int
main(void)
{
   const unsigned both = _WRITE_ABORT_MSG | _CALL_REPORTFAULT;
   bool set;
   int mode;
   unsigned behavior;

   _set_error_mode(_OUT_TO_DEFAULT);
   _set_abort_behavior(both, both);

   set = util_win32_crt_report_to_stderr();
   mode = _set_error_mode(_REPORT_ERRMODE);
   behavior = abort_behavior();

   printf("info: MESA_WIN32_PRIVATE_UCRT=%d returned %d error mode %d abort "
          "behavior 0x%x\n",
          MESA_WIN32_PRIVATE_UCRT, set ? 1 : 0, mode, behavior);

#if MESA_WIN32_PRIVATE_UCRT
   CHECK(set, "private UCRT: the function returned false");
   CHECK(mode == _OUT_TO_STDERR, "private UCRT: error mode %d, want %d "
         "(_OUT_TO_STDERR)", mode, _OUT_TO_STDERR);
   CHECK(!(behavior & _WRITE_ABORT_MSG),
         "private UCRT: abort behavior 0x%x still has _WRITE_ABORT_MSG",
         behavior);
   CHECK(behavior & _CALL_REPORTFAULT,
         "private UCRT: abort behavior 0x%x lost _CALL_REPORTFAULT", behavior);
#else
   CHECK(!set, "shared UCRT: the function returned true");
   CHECK(mode == _OUT_TO_DEFAULT, "shared UCRT: error mode %d changed, want %d "
         "(_OUT_TO_DEFAULT)", mode, _OUT_TO_DEFAULT);
   CHECK(behavior == both,
         "shared UCRT: abort behavior 0x%x changed, want 0x%x", behavior, both);
#endif

   /* 第二次调用结果相同（DLL 只在 DLL_PROCESS_ATTACH 调一次，这里核对重复调用无害）。 */
   CHECK(util_win32_crt_report_to_stderr() == set,
         "a second call returned a different result");
   CHECK(_set_error_mode(_REPORT_ERRMODE) == mode,
         "a second call changed the error mode");

   if (failures == 0)
      printf("u_win32_crt: all checks passed\n");
   else
      printf("u_win32_crt: %d failure(s)\n", failures);
   return failures ? 1 : 0;
}
