/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK

/*
 * 进程崩溃前往标准错误写一行原因的诊断，用途与开关见 panvk_win32_crash_diag.h。
 *
 * 单独成编译单元：要用 windows.h，驱动的共享头不引它（约定见
 * panvk_wddm_sync_glue.c）。
 *
 * 处理器里能用的东西很少：出错的线程可能正拿着堆锁或标准输出的锁。因此这里不
 * 分配内存、不用 stdio 的流，整行先用 snprintf 拼进栈上的缓冲，再用 WriteFile
 * 一次写到标准错误的句柄。
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "panvk_win32_crash_diag.h"

#define CRASH_DIAG_MAX_LINES  4
#define CRASH_DIAG_MAX_FRAMES 16

static LONG crash_diag_installed;
static LONG crash_diag_lines;
/* 处理器正在写：走调用栈时再出错会重新进来，那一次直接放过 */
static LONG crash_diag_busy;
static void (__cdecl *crash_diag_prev_abort)(int);

struct crash_line {
   char buf[2048];
   size_t len;
};

static void
line_append(struct crash_line *l, const char *fmt, ...)
{
   va_list ap;
   int w;

   if (l->len >= sizeof(l->buf) - 1)
      return;

   va_start(ap, fmt);
   w = vsnprintf(l->buf + l->len, sizeof(l->buf) - l->len, fmt, ap);
   va_end(ap);
   if (w < 0)
      return;
   l->len += (size_t)w;
   if (l->len > sizeof(l->buf) - 1)
      l->len = sizeof(l->buf) - 1;
}

static void
line_write(struct crash_line *l)
{
   HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
   DWORD written;

   /* 行尾的换行一定要有：被截断的行也要能与下一行分开 */
   if (l->len >= sizeof(l->buf) - 1)
      l->len = sizeof(l->buf) - 2;
   l->buf[l->len++] = '\n';

   if (h != NULL && h != INVALID_HANDLE_VALUE)
      WriteFile(h, l->buf, (DWORD)l->len, &written, NULL);
}

/* 把一个代码地址写成"模块名+偏移"；不在任何模块里时写地址本身 */
static void
line_append_addr(struct crash_line *l, DWORD64 addr)
{
   HMODULE mod = NULL;
   char path[MAX_PATH];

   if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                             GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          (LPCSTR)(uintptr_t)addr, &mod) &&
       mod != NULL) {
      DWORD n = GetModuleFileNameA(mod, path, sizeof(path));

      if (n > 0 && n < sizeof(path)) {
         const char *name = strrchr(path, '\\');

         line_append(l, "%s+0x%llx", name ? name + 1 : path,
                     (unsigned long long)(addr - (DWORD64)(uintptr_t)mod));
         return;
      }
   }

   line_append(l, "0x%016llx", (unsigned long long)addr);
}

#if defined(_M_ARM64) || defined(_M_X64)

#if defined(_M_ARM64)
#define CTX_PC(c) ((c)->Pc)
#else
#define CTX_PC(c) ((c)->Rip)
#endif

#if defined(_M_X64)
/* 这个地址起的 8 个字节读得到。只有 x64 要从栈顶读返回地址 */
static bool
readable_u64(DWORD64 addr)
{
   MEMORY_BASIC_INFORMATION mbi;

   if (!VirtualQuery((LPCVOID)(uintptr_t)addr, &mbi, sizeof(mbi)))
      return false;
   if (mbi.State != MEM_COMMIT ||
       (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
      return false;
   return addr + 8 <=
          (DWORD64)(uintptr_t)mbi.BaseAddress + (DWORD64)mbi.RegionSize;
}
#endif

/* 从出错时的寄存器现场按展开表往外走，每一帧写"模块名+偏移" */
static void
line_append_stack(struct crash_line *l, const CONTEXT *start)
{
   CONTEXT ctx = *start;

   line_append(l, "; stack:");
   for (unsigned i = 0; i < CRASH_DIAG_MAX_FRAMES; i++) {
      const DWORD64 pc = CTX_PC(&ctx);
      DWORD64 image_base = 0;
      PRUNTIME_FUNCTION fn;

      if (!pc)
         break;

      line_append(l, i ? " <- " : " ");
      line_append_addr(l, pc);

      fn = RtlLookupFunctionEntry(pc, &image_base, NULL);
      if (fn != NULL) {
         PVOID handler_data = NULL;
         DWORD64 establisher = 0;

         RtlVirtualUnwind(UNW_FLAG_NHANDLER, image_base, pc, fn, &ctx,
                          &handler_data, &establisher, NULL);
         continue;
      }

      /* 没有展开表：叶函数，或者跳到了不是代码的地址（例如调用空指针）。
       * 返回地址在链接寄存器里（ARM64）或栈顶（x64） */
#if defined(_M_ARM64)
      if (ctx.Lr == pc)
         break;
      ctx.Pc = ctx.Lr;
#else
      if (!readable_u64(ctx.Rsp))
         break;
      ctx.Rip = *(const DWORD64 *)(uintptr_t)ctx.Rsp;
      ctx.Rsp += 8;
#endif
   }
}

#else

static void
line_append_stack(struct crash_line *l, const CONTEXT *start)
{
   (void)l;
   (void)start;
}

#endif

/* 这些异常没有处理器接住时进程就退出；C++ 异常与调试用的异常不算 */
static bool
exception_is_fatal(DWORD code)
{
   switch (code) {
   case EXCEPTION_ACCESS_VIOLATION:
   case EXCEPTION_IN_PAGE_ERROR:
   case EXCEPTION_STACK_OVERFLOW:
   case EXCEPTION_ILLEGAL_INSTRUCTION:
   case EXCEPTION_PRIV_INSTRUCTION:
   case EXCEPTION_INT_DIVIDE_BY_ZERO:
   case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
   case EXCEPTION_DATATYPE_MISALIGNMENT:
   case 0xC0000374ul: /* STATUS_HEAP_CORRUPTION */
      return true;
   default:
      return false;
   }
}

static LONG CALLBACK
crash_diag_exception(EXCEPTION_POINTERS *ep)
{
   const EXCEPTION_RECORD *rec = ep->ExceptionRecord;
   const DWORD code = rec->ExceptionCode;

   if (!exception_is_fatal(code))
      return EXCEPTION_CONTINUE_SEARCH;
   if (InterlockedExchange(&crash_diag_busy, 1))
      return EXCEPTION_CONTINUE_SEARCH;

   if (InterlockedIncrement(&crash_diag_lines) <= CRASH_DIAG_MAX_LINES) {
      struct crash_line l;

      l.len = 0;
      line_append(&l, "MESA: error: panvk: crash diag: exception 0x%08lX",
                  (unsigned long)code);
      if ((code == EXCEPTION_ACCESS_VIOLATION ||
           code == EXCEPTION_IN_PAGE_ERROR) &&
          rec->NumberParameters >= 2) {
         const ULONG_PTR kind = rec->ExceptionInformation[0];

         line_append(&l, " (%s of address 0x%016llx)",
                     kind == 0 ? "read" : kind == 1 ? "write" : "execute",
                     (unsigned long long)rec->ExceptionInformation[1]);
      }
      line_append(&l, " in thread %lu at ",
                  (unsigned long)GetCurrentThreadId());
      line_append_addr(&l, (DWORD64)(uintptr_t)rec->ExceptionAddress);

      /* 栈溢出时剩下的栈只够写这一行，不走调用栈 */
      if (code != EXCEPTION_STACK_OVERFLOW)
         line_append_stack(&l, ep->ContextRecord);

      line_write(&l);
   }

   InterlockedExchange(&crash_diag_busy, 0);
   return EXCEPTION_CONTINUE_SEARCH;
}

/* abort()：运行库先发 SIGABRT，再结束进程。这里写一行调用栈，然后把原有的
 * 处理器装回去并交给它 */
static void __cdecl
crash_diag_abort(int sig)
{
   if (InterlockedIncrement(&crash_diag_lines) <= CRASH_DIAG_MAX_LINES) {
      struct crash_line l;
      void *frames[CRASH_DIAG_MAX_FRAMES];
      const USHORT n =
         CaptureStackBackTrace(1, CRASH_DIAG_MAX_FRAMES, frames, NULL);

      l.len = 0;
      line_append(&l, "MESA: error: panvk: crash diag: abort() in thread %lu"
                  "; stack:", (unsigned long)GetCurrentThreadId());
      for (USHORT i = 0; i < n; i++) {
         line_append(&l, i ? " <- " : " ");
         line_append_addr(&l, (DWORD64)(uintptr_t)frames[i]);
      }
      line_write(&l);
   }

   signal(SIGABRT, crash_diag_prev_abort);
   if (crash_diag_prev_abort != SIG_DFL && crash_diag_prev_abort != SIG_IGN &&
       crash_diag_prev_abort != SIG_ERR && crash_diag_prev_abort != NULL)
      crash_diag_prev_abort(sig);
}

bool
panvk_win32_crash_diag_init(void)
{
   char value[8];
   const DWORD n =
      GetEnvironmentVariableA("RK_VK_CRASH_DIAG", value, sizeof(value));

   if (n == 0 || n >= sizeof(value) || strcmp(value, "1") != 0)
      return false;

   if (InterlockedExchange(&crash_diag_installed, 1))
      return true;

   /* 排在处理器链的最后：调试器与应用自己的向量化处理器先看 */
   AddVectoredExceptionHandler(0, crash_diag_exception);
   crash_diag_prev_abort = signal(SIGABRT, crash_diag_abort);

   {
      struct crash_line l;

      l.len = 0;
      line_append(&l, "MESA: info: panvk: crash diag: enabled by "
                  "RK_VK_CRASH_DIAG=1; fatal exceptions and abort() write one "
                  "line each (first %d)", CRASH_DIAG_MAX_LINES);
      line_write(&l);
   }

   return true;
}
