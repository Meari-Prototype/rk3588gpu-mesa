/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 崩溃诊断（panvk_win32_crash_diag.c）的主机单测，只在 Windows x64 host 运行。
 *
 * 输入是系统真的产生的异常：往地址 0x10 写、从地址 0x20 读各触发一次访问违例，
 * 用结构化异常处理接住，进程不退出。标准错误的句柄先指到临时文件，处理器写的
 * 行从文件里读回来核对：
 *   1. 不设 RK_VK_CRASH_DIAG 时不登记，访问违例不写任何行。
 *   2. 登记后每次访问违例写一行：异常码 0xC0000005、读写与目标地址、出错指令
 *      所在的模块名（本测试程序）与调用栈。
 *   3. C++ 异常的异常码（0xE06D7363）不写。
 *   4. 只写前 4 次。
 */
// 文档：VK

#include <windows.h>

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "panvk_win32_crash_diag.h"

static int fails;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         fflush(stdout);                                                       \
         fails++;                                                              \
      }                                                                        \
   } while (0)

static char capture_path[MAX_PATH];
static HANDLE capture_file = INVALID_HANDLE_VALUE;
static HANDLE saved_stderr;

static bool
capture_begin(void)
{
   char dir[MAX_PATH];

   if (!GetTempPathA(sizeof(dir), dir))
      return false;
   snprintf(capture_path, sizeof(capture_path),
            "%spanvk_win32_crash_diag_test_%lu.log", dir,
            (unsigned long)GetCurrentProcessId());
   capture_file = CreateFileA(capture_path, GENERIC_READ | GENERIC_WRITE,
                              FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, NULL);
   if (capture_file == INVALID_HANDLE_VALUE)
      return false;
   saved_stderr = GetStdHandle(STD_ERROR_HANDLE);
   SetStdHandle(STD_ERROR_HANDLE, capture_file);
   return true;
}

/* 结束捕获，把写进去的内容读进 out（以 0 结尾），并原样打印到标准输出 */
static void
capture_end(char *out, size_t size)
{
   DWORD got = 0;

   SetStdHandle(STD_ERROR_HANDLE, saved_stderr);
   SetFilePointer(capture_file, 0, NULL, FILE_BEGIN);
   if (!ReadFile(capture_file, out, (DWORD)size - 1, &got, NULL))
      got = 0;
   out[got] = '\0';
   CloseHandle(capture_file);
   capture_file = INVALID_HANDLE_VALUE;
   DeleteFileA(capture_path);

   printf("%s", out);
   fflush(stdout);
}

static unsigned
count_lines_with(const char *text, const char *needle)
{
   unsigned n = 0;

   for (const char *p = strstr(text, needle); p != NULL;
        p = strstr(p + 1, needle))
      n++;
   return n;
}

/* 不内联：调用栈里要有这一帧 */
__declspec(noinline) static void
write_to(volatile int *p)
{
   *p = 1;
}

__declspec(noinline) static int
read_from(volatile int *p)
{
   return *p;
}

static void
fault_write(void)
{
   __try {
      write_to((volatile int *)(uintptr_t)0x10);
   } __except (EXCEPTION_EXECUTE_HANDLER) {
   }
}

static void
fault_read(void)
{
   __try {
      (void)read_from((volatile int *)(uintptr_t)0x20);
   } __except (EXCEPTION_EXECUTE_HANDLER) {
   }
}

static void
raise_cxx(void)
{
   __try {
      RaiseException(0xE06D7363ul, 0, 0, NULL);
   } __except (EXCEPTION_EXECUTE_HANDLER) {
   }
}

int
main(void)
{
   static char text[16384];

   /* 1. 不设环境变量：不登记，访问违例不写行 */
   SetEnvironmentVariableA("RK_VK_CRASH_DIAG", NULL);
   CHECK(capture_begin(), "cannot redirect the standard error handle");
   CHECK(!panvk_win32_crash_diag_init(),
         "the diagnostic was installed without RK_VK_CRASH_DIAG");
   fault_write();
   capture_end(text, sizeof(text));
   CHECK(text[0] == '\0', "a line was written without RK_VK_CRASH_DIAG: %s",
         text);

   /* 取值不是 1 也不登记 */
   SetEnvironmentVariableA("RK_VK_CRASH_DIAG", "0");
   CHECK(!panvk_win32_crash_diag_init(),
         "the diagnostic was installed with RK_VK_CRASH_DIAG=0");

   /* 2. 登记：写一行说明；再调一次不重复登记 */
   SetEnvironmentVariableA("RK_VK_CRASH_DIAG", "1");
   CHECK(capture_begin(), "cannot redirect the standard error handle");
   CHECK(panvk_win32_crash_diag_init(), "the diagnostic was not installed");
   CHECK(panvk_win32_crash_diag_init(), "the second init reported failure");
   capture_end(text, sizeof(text));
   CHECK(count_lines_with(text, "crash diag: enabled by RK_VK_CRASH_DIAG=1") ==
            1,
         "the enable line was written %u time(s), want 1",
         count_lines_with(text, "crash diag: enabled by RK_VK_CRASH_DIAG=1"));

   /* 写地址 0x10 */
   CHECK(capture_begin(), "cannot redirect the standard error handle");
   fault_write();
   capture_end(text, sizeof(text));
   CHECK(count_lines_with(text, "crash diag: exception 0xC0000005 (write of "
                                "address 0x0000000000000010)") == 1,
         "no line for the write to 0x10: %s", text);
   CHECK(strstr(text, " at panvk_win32_crash_diag_test.exe+0x") != NULL,
         "the faulting module is not named: %s", text);
   CHECK(strstr(text, "; stack: panvk_win32_crash_diag_test.exe+0x") != NULL &&
            strstr(text, " <- panvk_win32_crash_diag_test.exe+0x") != NULL,
         "the stack does not name this program for two frames: %s", text);
   CHECK(count_lines_with(text, "\n") == 1, "more than one line: %s", text);

   /* 3. C++ 异常的异常码不写 */
   CHECK(capture_begin(), "cannot redirect the standard error handle");
   raise_cxx();
   capture_end(text, sizeof(text));
   CHECK(text[0] == '\0', "a C++ exception code wrote a line: %s", text);

   /* 读地址 0x20：第 2 行 */
   CHECK(capture_begin(), "cannot redirect the standard error handle");
   fault_read();
   capture_end(text, sizeof(text));
   CHECK(count_lines_with(text, "crash diag: exception 0xC0000005 (read of "
                                "address 0x0000000000000020)") == 1,
         "no line for the read from 0x20: %s", text);

   /* 4. 只写前 4 次：再触发 4 次，只多出 2 行 */
   CHECK(capture_begin(), "cannot redirect the standard error handle");
   for (unsigned i = 0; i < 4; i++)
      fault_write();
   capture_end(text, sizeof(text));
   CHECK(count_lines_with(text, "crash diag: exception") == 2,
         "%u line(s) for faults 3 to 6, want 2",
         count_lines_with(text, "crash diag: exception"));

   printf("RESULT %s (%d failure(s))\n", fails ? "fail" : "pass", fails);
   return fails ? 1 : 0;
}
