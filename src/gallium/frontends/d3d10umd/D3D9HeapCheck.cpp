/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9HeapCheck.cpp --
 *   开关 RK_UMD_HEAPCHECK=1 时的 D3D9 进程堆校验：校验函数、调用序号、上一次
 *   通过的 DDI、失败时写进程日志（`d3d10umd-<pid>.log`）并 abort，以及单测
 *   用的注入点。包装函数本身
 *   在 D3D9HeapCheck.h（按设备函数表成员的签名生成），填表点见 D3D9State.cpp
 *   的 D3D9FillDeviceFuncs，开关的读取点见 D3D9Adapter.cpp 的 OpenAdapter。
 *
 *   失败行只写一次：进程随后 abort，SIGABRT 钩子把栈写进同一份进程日志。
 *   上一次通过项按"入口 / 出口"区分，同一 DDI 的出口失败时上一项通常是它的
 *   入口（说明写坏堆的就是这次实现）。
 * 文档：D9-DEV-CREAT
 */
#include "D3D9HeapCheck.h"

#include "Debug.h"

#include <stdio.h>
#include <string.h>

namespace d3d10umd_d9heap {

/* 开关与读过的标记。InitFromEnv 每进程只生效一次；之后 Enabled 是普通读。 */
static bool g_enabled;
static volatile LONG g_initialized;

/* 单测用的堆；NULL 时校验进程堆（生产路径）。 */
static HANDLE g_test_heap;

/* 调用序号（入口递增，出口沿用）、校验次数、是否已报过失败。 */
static volatile LONG g_seq;
static volatile LONG g_checks;
static volatile LONG g_reported;

/* 上一次校验通过的 DDI 名、序号与阶段（0 入口，1 出口）。 */
static PVOID volatile g_last_name;
static volatile LONG g_last_seq;
static volatile LONG g_last_phase;

/* 填表时装上的包装数。 */
static volatile LONG g_installed;

/* 单测注入的日志去处与 abort；生产路径两者都是空。 */
static ReportHook g_report_hook;
static AbortHook g_abort_hook;
static void *g_hook_user;

static const char *
PhaseName(LONG phase)
{
   return phase == 1 ? "exit" : "entry";
}

static bool
HeapValid(void)
{
   HANDLE heap = g_test_heap ? g_test_heap : GetProcessHeap();
   return HeapValidate(heap, 0, NULL) != FALSE;
}

static void
RecordPassed(const char *ddi, unsigned seq, LONG phase)
{
   InterlockedExchangePointer(&g_last_name, (PVOID)ddi);
   InterlockedExchange(&g_last_seq, (LONG)seq);
   InterlockedExchange(&g_last_phase, phase);
}

/* 第一次失败：写一行进程日志（不受日志上限以外的处理），随后 abort。同一进程
 * 里后续失败不再写、也不再 abort（进程本来已经结束）。 */
static void
HeapCheckFail(const char *ddi, unsigned seq, const char *phase)
{
   char line[512];
   const char *last_name = (const char *)g_last_name;

   if (InterlockedCompareExchange(&g_reported, 1, 0) != 0)
      return;

   if (last_name) {
      _snprintf(line, sizeof line,
                "=== d3d10umd heapcheck: FAILED ddi=%s call#%u (%s) HeapValidate "
                "FALSE; last passed ddi=%s call#%u (%s); aborting\n",
                ddi, seq, phase, last_name, (unsigned)g_last_seq,
                PhaseName(g_last_phase));
   } else {
      _snprintf(line, sizeof line,
                "=== d3d10umd heapcheck: FAILED ddi=%s call#%u (%s) HeapValidate "
                "FALSE; no check has passed yet; aborting\n",
                ddi, seq, phase);
   }
   line[sizeof line - 1] = '\0';

   if (g_report_hook)
      g_report_hook(line, g_hook_user);
   else
      DebugPrintf("%s", line);

   if (g_abort_hook)
      g_abort_hook(g_hook_user);
   else
      abort();
}

void
InitFromEnv(void)
{
   char value[8];
   DWORD len;

   if (InterlockedCompareExchange(&g_initialized, 1, 0) != 0)
      return;

   len = GetEnvironmentVariableA("RK_UMD_HEAPCHECK", value, sizeof value);
   g_enabled = len > 0 && len < sizeof value && strcmp(value, "1") == 0;
}

bool
Enabled(void)
{
   return g_enabled;
}

bool
CheckEntry(const char *ddi, CallState *state)
{
   state->seq = (unsigned)InterlockedIncrement(&g_seq);
   InterlockedIncrement(&g_checks);

   if (!HeapValid()) {
      HeapCheckFail(ddi, state->seq, "entry");
      return false;
   }

   RecordPassed(ddi, state->seq, 0);
   return true;
}

void
CheckExit(const char *ddi, const CallState &state)
{
   InterlockedIncrement(&g_checks);

   if (!HeapValid()) {
      HeapCheckFail(ddi, state.seq, "exit");
      return;
   }

   RecordPassed(ddi, state.seq, 1);
}

unsigned
ChecksDone(void)
{
   return (unsigned)g_checks;
}

void
ResetThunkInstalled(void)
{
   InterlockedExchange(&g_installed, 0);
}

void
RecordThunkInstalled(void)
{
   InterlockedIncrement(&g_installed);
}

unsigned
InstalledThunks(void)
{
   return (unsigned)g_installed;
}

void
SetTestHooks(ReportHook report, AbortHook abort_hook, void *user)
{
   g_report_hook = report;
   g_abort_hook = abort_hook;
   g_hook_user = user;
}

void
SetHeapForTest(HANDLE heap)
{
   g_test_heap = heap;
}

void
SetEnabledForTest(bool enabled)
{
   g_enabled = enabled;
}

void
ResetForTest(void)
{
   g_enabled = false;
   g_test_heap = NULL;
   g_report_hook = NULL;
   g_abort_hook = NULL;
   g_hook_user = NULL;
   InterlockedExchange(&g_initialized, 0);
   InterlockedExchange(&g_seq, 0);
   InterlockedExchange(&g_checks, 0);
   InterlockedExchange(&g_reported, 0);
   InterlockedExchange(&g_last_seq, 0);
   InterlockedExchange(&g_last_phase, 0);
   InterlockedExchangePointer(&g_last_name, NULL);
   InterlockedExchange(&g_installed, 0);
}

} /* namespace d3d10umd_d9heap */
