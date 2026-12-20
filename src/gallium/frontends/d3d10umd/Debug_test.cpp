/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * Debug_test.cpp --
 *    Debug.cpp 里 assert 文本落进程日志的两个纯函数：是否另写一行、行格式。
 *    导入表替换（x1hook_wassert）与写文件要在真实进程里运行，由开发板的
 *    RK_UMD_TESTABORT=2 验证。另有进程号复用（用例 5）：打开日志之前认文件头
 *    （d3d10umd_log_prepare，在 %TEMP% 下真写一份临时文件，用完删掉）与
 *    UmdLogOpen.h 的 d3d10umd_log_head_is_self。
 *
 *    输入取开发板实际收到的 assert 文本（探针 RK_UMD_TESTABORT=2 那一行）：
 *    "Assertion failed: 0, file ../../src/mesa-b/src/gallium/frontends/d3d10umd/
 *    Debug.cpp, line 563"（开发板实测）。
 *
 *    构建：src/gallium/frontends/d3d10umd/meson.build，只在 with_tests 与
 *    with_gallium_panfrost 打开时注册（与同目录的着色器单测同一条件）。
 * 文档：D3D-LOAD-D111
 */

#include <windows.h>

#include <stdio.h>
#include <string.h>

#include "UmdLogOpen.h"

extern "C" int
d3d10umd_assert_text_to_x1(unsigned stderr_file_type, int stderr_redirected);

extern "C" int
d3d10umd_log_prepare(const char *path, unsigned long pid, unsigned long long start);

extern "C" unsigned
d3d10umd_assert_log_line(char *buf, unsigned size, const wchar_t *expression,
                         const wchar_t *file, unsigned line);

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

/* 新建（或覆盖）文件并写入 text，成功返回 true。 */
static bool
file_write_all(const char *path, const char *text)
{
   HANDLE h = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                          FILE_ATTRIBUTE_NORMAL, NULL);
   DWORD put = 0;
   BOOL ok;

   if (h == INVALID_HANDLE_VALUE) {
      return false;
   }
   ok = WriteFile(h, text, (DWORD)strlen(text), &put, NULL);
   CloseHandle(h);
   return ok && put == strlen(text);
}

/* 读出整个文件（以 '\0' 结尾），返回字节数；打不开时为 -1。 */
static long
file_read_all(const char *path, char *buf, size_t size)
{
   HANDLE h = CreateFileA(path, GENERIC_READ,
                          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
   DWORD got = 0;

   buf[0] = '\0';
   if (h == INVALID_HANDLE_VALUE) {
      return -1;
   }
   if (!ReadFile(h, buf, (DWORD)(size - 1), &got, NULL)) {
      got = 0;
   }
   CloseHandle(h);
   buf[got] = '\0';
   return (long)got;
}

/* 一段文件头，格式与 Debug.cpp 的 x1log_open 相同（片段取 UmdLogOpen.h 的同一组
 * 宏）。start 为 NULL 时第三行没有 process start=（旧版驱动）；app 是第三行末尾的
 * 追加说明。exe 与开段时间取开发板上同 pid 复用的一份日志（pid 6016，
 * d3d11probe.exe 接在旧段后面那一份）的写法。 */
static void
make_head(char *out, size_t size, unsigned long pid, const unsigned long long *start,
          const char *app)
{
   char st[64] = "";

   if (start != NULL) {
      snprintf(st, sizeof st, D3D10UMD_LOG_PROCESS_START "%llu", *start);
   }
   snprintf(out, size,
            D3D10UMD_LOG_HEAD_PREFIX "%lu, process C:\\rock5t\\tmp\\pkgab\\arm64\\"
            "d3d11probe.exe\n"
            "=== log mode: key lines only, 1048576 B cap (verbose: file "
            "C:\\rock5t\\tmp\\rk_umd_verbose.txt or RK_UMD_VERBOSE=1, 67108864 B cap); "
            "key lines flushed to disk every 1000 ms (each key line: "
            "RK_UMD_LOG_FLUSH=each or file C:\\rock5t\\tmp\\rk_umd_log_flush_each.txt)\n"
            D3D10UMD_LOG_START_LINE "2026-11-02 21:34:40 local, tick 3480203 "
            "(uptime 3480 s)%s%s\n",
            pid, st, app);
}

/* 5. 进程号复用（d3d10umd_log_prepare 真写临时目录，d3d10umd_log_head_is_self
 *    的边界）：
 *    - 同进程号的旧进程留下的文件（旧版驱动、没有 process start=；新版驱动、
 *      start 差 1；第一行不是文件头）都截断到 0，返回 0。
 *    - 本进程的文件（同一进程里本 DLL 重新装载）不动，返回 1。
 *    - 空文件与不存在的文件：返回 0，文件在、长度 0（随后以追加句柄从头写）。
 *    - 规则：进程号与 start 都整段相同才算本进程（6580 与 65800、658，start 差
 *      1、start 后多一位数字），process start= 必须在第三行，空串与空指针不算。 */
static void
case_pid_reuse(void)
{
   const char *body = "CreateDevice: hr=0x00000000\n";
   unsigned long pid = (unsigned long)GetCurrentProcessId();
   unsigned long long start = 0, older;
   FILETIME created, exited, kernel, user;
   char dir[MAX_PATH];
   char path[MAX_PATH];
   static char head[4096];
   static char old[8192];
   static char text[8192];
   DWORD n;

   if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) {
      start = ((unsigned long long)created.dwHighDateTime << 32) | created.dwLowDateTime;
   }
   CHECK(start != 0);
   older = start - 1;
   n = GetTempPathA(sizeof dir, dir);
   CHECK(n > 0 && n < sizeof dir - 40);
   if (n == 0 || n >= sizeof dir - 40) {
      return;
   }
   snprintf(path, sizeof path, "%sd3d10umd_debug_test-%lu.log", dir, pid);

   /* 旧版驱动的旧进程：同一进程号，文件头没有 process start=。 */
   make_head(head, sizeof head, pid, NULL, "");
   snprintf(old, sizeof old, "%s%s", head, body);
   CHECK(file_write_all(path, old));
   CHECK(d3d10umd_log_prepare(path, pid, start) == 0);
   CHECK(file_read_all(path, text, sizeof text) == 0);

   /* 本进程的文件（含一段追加说明）：不动。 */
   make_head(head, sizeof head, pid, &start,
             "; appended to an existing file of 512 B: sections above are earlier "
             "loads of this driver in this process");
   snprintf(old, sizeof old, "%s%s", head, body);
   CHECK(file_write_all(path, old));
   CHECK(d3d10umd_log_prepare(path, pid, start) == 1);
   CHECK(file_read_all(path, text, sizeof text) == (long)strlen(old));
   CHECK(strcmp(text, old) == 0);

   /* 新版驱动的旧进程：同一进程号，start 早 1。 */
   make_head(head, sizeof head, pid, &older, "");
   snprintf(old, sizeof old, "%s%s", head, body);
   CHECK(file_write_all(path, old));
   CHECK(d3d10umd_log_prepare(path, pid, start) == 0);
   CHECK(file_read_all(path, text, sizeof text) == 0);

   /* 第一行不是文件头（本进程的文件头在后面也不算）：截断。 */
   make_head(head, sizeof head, pid, &start, "");
   snprintf(old, sizeof old, "%s%s", body, head);
   CHECK(file_write_all(path, old));
   CHECK(d3d10umd_log_prepare(path, pid, start) == 0);
   CHECK(file_read_all(path, text, sizeof text) == 0);

   /* 空文件：返回 0，仍是空的。 */
   CHECK(file_write_all(path, ""));
   CHECK(d3d10umd_log_prepare(path, pid, start) == 0);
   CHECK(file_read_all(path, text, sizeof text) == 0);

   /* 不存在的文件：新建、空的。 */
   CHECK(DeleteFileA(path));
   CHECK(d3d10umd_log_prepare(path, pid, start) == 0);
   CHECK(file_read_all(path, text, sizeof text) == 0);
   CHECK(DeleteFileA(path));

   /* 规则的边界。 */
   make_head(head, sizeof head, 6580ul, &start, "");
   CHECK(d3d10umd_log_head_is_self(head, 6580ul, start));
   CHECK(!d3d10umd_log_head_is_self(head, 6580ul, start + 1));
   CHECK(!d3d10umd_log_head_is_self(head, 6580ul, older));
   CHECK(!d3d10umd_log_head_is_self(head, 65800ul, start));
   CHECK(!d3d10umd_log_head_is_self(head, 658ul, start));
   CHECK(!d3d10umd_log_head_is_self(head, 6580ul, 0));
   {
      /* start 之后多一位数字：整段比较，不算。 */
      char *nl = strrchr(head, '\n');

      *nl = '\0';
      snprintf(old, sizeof old, "%s0\n", head);
      CHECK(!d3d10umd_log_head_is_self(old, 6580ul, start));
   }
   /* 没有 process start= 的文件头，正文里出现同样的片段：不算。 */
   make_head(head, sizeof head, 6580ul, NULL, "");
   snprintf(old, sizeof old, "%s" D3D10UMD_LOG_PROCESS_START "%llu\n", head, start);
   CHECK(!d3d10umd_log_head_is_self(old, 6580ul, start));
   /* 只有第一行（读到的内容不够三行）：不算。 */
   snprintf(old, sizeof old, D3D10UMD_LOG_HEAD_PREFIX "6580, process x.exe");
   CHECK(!d3d10umd_log_head_is_self(old, 6580ul, start));
   CHECK(!d3d10umd_log_head_is_self("", 6580ul, start));
   CHECK(!d3d10umd_log_head_is_self(NULL, 6580ul, start));
}

int
main(void)
{
   /* 1. 是否另写一行：没有 stderr（FILE_TYPE_UNKNOWN）与普通文件
    *    （FILE_TYPE_DISK，脚本的 `2>&1`）要写；控制台（FILE_TYPE_CHAR）与
    *    管道（FILE_TYPE_PIPE，probe 经 ssh）不写；stderr 已重定向进本日志时
    *    原函数自己会写，也不再另写。 */
   CHECK(d3d10umd_assert_text_to_x1(FILE_TYPE_UNKNOWN, 0) == 1);
   CHECK(d3d10umd_assert_text_to_x1(FILE_TYPE_DISK, 0) == 1);
   CHECK(d3d10umd_assert_text_to_x1(FILE_TYPE_CHAR, 0) == 0);
   CHECK(d3d10umd_assert_text_to_x1(FILE_TYPE_PIPE, 0) == 0);
   CHECK(d3d10umd_assert_text_to_x1(FILE_TYPE_REMOTE, 0) == 1);
   CHECK(d3d10umd_assert_text_to_x1(FILE_TYPE_UNKNOWN, 1) == 0);
   CHECK(d3d10umd_assert_text_to_x1(FILE_TYPE_DISK, 1) == 0);
   CHECK(d3d10umd_assert_text_to_x1(FILE_TYPE_CHAR, 1) == 0);

   /* 2. 行格式：字段与 ucrtbase 的 "Assertion failed: ..., file ..., line ..."
    *    同一组；前面留一个换行，接在上一行之后单独成行。 */
   {
      char buf[512];
      unsigned n = d3d10umd_assert_log_line(
         buf, (unsigned)sizeof buf, L"0",
         L"../../src/mesa-b/src/gallium/frontends/d3d10umd/Debug.cpp", 563);
      const char *want =
         "\n=== d3d10umd assert: expr '0' file "
         "'../../src/mesa-b/src/gallium/frontends/d3d10umd/Debug.cpp' line 563\n";

      CHECK(n == (unsigned)strlen(want));
      CHECK(strcmp(buf, want) == 0);
   }

   /* 3. 非 ASCII 的表达式与文件换成 '?'；NULL 当空串。 */
   {
      char buf[256];
      unsigned n = d3d10umd_assert_log_line(buf, (unsigned)sizeof buf,
                                            L"\x4e2d", NULL, 7);
      const char *want =
         "\n=== d3d10umd assert: expr '?' file '' line 7\n";

      CHECK(n == (unsigned)strlen(want));
      CHECK(strcmp(buf, want) == 0);
   }

   /* 4. 缓冲区太小时不越界、仍以 '\0' 结尾；size 小于 2 返回 0。 */
   {
      char buf[16];
      unsigned n;

      memset(buf, 'X', sizeof buf);
      n = d3d10umd_assert_log_line(buf, 8, L"0", L"f.cpp", 1);
      CHECK(n > 0);
      CHECK(n <= 7);
      CHECK(buf[n] == '\0');
      CHECK(d3d10umd_assert_log_line(buf, 1, L"0", L"f.cpp", 1) == 0);
      CHECK(d3d10umd_assert_log_line(NULL, 8, L"0", L"f.cpp", 1) == 0);
   }

   /* 5. 进程号复用：打开日志之前认文件头，旧进程的文件截断、本进程的追加。 */
   case_pid_reuse();

   if (g_failures) {
      fprintf(stderr, "Debug_test: %d failure(s)\n", g_failures);
      return 1;
   }
   puts("Debug_test: ok");
   return 0;
}
