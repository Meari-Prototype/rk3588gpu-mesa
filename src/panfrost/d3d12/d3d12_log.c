/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 日志模块（模块文档 rk3588gpu-win/docs/d3d12/loading/logging/）：日志文件、
 * 详细开关、大小上限、行格式、锁与计数汇总。判定的算式在 d3d12_log_rules.h，
 * 本文件只管状态与输出。三条口径（README）：
 * - 文件 C:\rock5t\tmp\d3d12umd-<进程号>.log，第一次写入时打开。文件已在时只有
 *   第一行是本进程的 open 行（同一进程号与进程创建时刻，驱动 DLL 卸载后重新装载）
 *   才追加，否则（进程号复用）截断重写。目录
 *   不存在或没有写权限时打开失败，经 OutputDebugStringA 写一行路径与
 *   GetLastError，之后不再重试、也不创建目录；关键行与错误行退回
 *   OutputDebugStringA，详细行丢弃。
 * - 错误行写完立即 FlushFileBuffers（整机蓝屏时系统缓存里的行会丢）；关键行
 *   距上次写盘满 250 ms 才写盘，其间的关键行留在系统缓存，由下一次写盘或系统的
 *   延迟写回落盘；详细行不写盘（判定见 d3d12_log_flush_due）。
 * - 详细开关：环境变量 RK_D3D12_VERBOSE 恰为"1"，或 rk_d3d12_verbose.txt 存在
 *   且不是目录。第一次写日志时读，之后每 5 s 复核一次，变化时写一行说明。
 * - 大小上限与余量：关键行、详细行与汇总行写到上限（缺省 1 MiB，详细开关打开时
 *   64 MiB）为止，放不下时写一行说明，同一上限下其后的这几类行丢弃；open 行、
 *   开关变化行、登记表分配失败的说明行、错误行与"只写一次"的首行另有 256 KiB
 *   余量，余量用尽时再写一行说明。每行按当前上限重新判定：运行中打开详细开关
 *   抬高上限后恢复写入（以前写满即永久丢弃，ISS-D12-LOAD-LOG-T557）。
 * 写文件、计数器登记与汇总都在同一把 SRWLOCK 下；DllMain 不进本模块。
 *
 * 文档：D12-LOAD-LOG
 */

#include "d3d12_log.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>

#include "d3d12_log_rules.h"

/* 日志文件打不开时的说明行，与 D3D10/11 前端共用同一份文本（win32_umd_common 的
 * 纯头文件）。 */
#include "panfrost/win32_umd_common/UmdLogOpenText.h"

/* "只写一次再计数"的登记表没有固定上限，按键数增长：DDI 桩与能力回答的原因键
 * 之外，格式支持的答复行每个格式一个键、多重采样质量每个（格式、采样数、标志）
 * 一个键，开发板上一个进程两个适配器登记了两千多个键。条目数组按登记次序存放
 * （汇总行按这个次序列出），另有一张开放寻址的散列下标表按"调用点 + 原因"的
 * 内容查找。两者的初始大小如下，装满（散列表一半）时容量翻倍。 */
#define D3D12_LOG_ONCE_INITIAL_ENTRIES 256u
#define D3D12_LOG_ONCE_INITIAL_SLOTS 512u

/* 日志目录与日志文件名（进程号）。旁路文件（d3d12_log_side_path）放在同一
 * 目录。 */
#define D3D12_LOG_DIR "C:\\rock5t\\tmp"
#define D3D12_LOG_NAME "d3d12umd-%lu.log"
#define D3D12_LOG_SWITCH_FILE D3D12_LOG_DIR "\\rk_d3d12_verbose.txt"

/* 详细开关来源的内部编号：0 无、1 环境变量、2 文件。 */
#define D3D12_LOG_SRC_NONE 0
#define D3D12_LOG_SRC_ENV 1
#define D3D12_LOG_SRC_FILE 2

/* 计数器的一项：调用点函数名 + 原因串 + 触发总次数（含第一次）。两个串是登记
 * 时复制的副本（同一块堆内存，func 在前、key 紧跟其后），调用方可以传栈上或
 * 运行时拼出的串；副本由本模块持有，d3d12_log_reset_for_test 释放。 */
struct d3d12_log_once_entry {
   char *func;
   char *key;
   unsigned long count;
   unsigned hash; /* 两个串内容的散列值，查找时先比它 */
};

static SRWLOCK d3d12_log_lock = SRWLOCK_INIT;

/* 以下状态都在 d3d12_log_lock 下访问。 */
static int d3d12_log_started;               /* 第一次写入的初始化已做过 */
static HANDLE d3d12_log_file = INVALID_HANDLE_VALUE; /* 打不开时保持该值 */
static unsigned long long d3d12_log_bytes;  /* 已写入文件的字节数（含换行） */
static int d3d12_log_verbose_on;               /* 详细开关当前值 */
static int d3d12_log_verbose_source;        /* 开关来源（来源编号） */
static unsigned long d3d12_log_last_check;  /* 上次复核开关的时刻（毫秒计数） */
/* 两类行各自的上限说明行标记：写说明行时的上限值，0 表示还没写过
 * （d3d12_log_rules.h 的 d3d12_log_cap_decide）。 */
static size_t d3d12_log_cap_marked;         /* 只走上限的行 */
static size_t d3d12_log_reserve_marked;     /* 走"上限 + 余量"的行 */
static int d3d12_log_flushed;               /* 本次打开文件后写过盘 */
static unsigned long d3d12_log_last_flush;  /* 上次写盘的时刻（毫秒计数） */
static struct d3d12_log_once_entry *d3d12_log_once_tab; /* 按登记次序 */
static size_t d3d12_log_once_n;
static size_t d3d12_log_once_cap;    /* 条目数组的容量 */
static size_t *d3d12_log_once_slots; /* 散列下标表：条目下标 + 1，0 为空 */
static size_t d3d12_log_once_nslots; /* 2 的幂；不少于条目数的两倍 */
static int d3d12_log_once_oom_written; /* 登记失败的说明行已写过 */
static int d3d12_log_test_alloc_fail;  /* 单测：登记表的分配一律失败 */

/* 只供单测的五项：输出钩子、大小上限覆盖、余量覆盖、日志目录覆盖与旁路文件
 * 目录覆盖。 */
static d3d12_log_sink_fn d3d12_log_sink;
static void *d3d12_log_sink_user;
static size_t d3d12_log_test_cap;
static size_t d3d12_log_test_reserve;
static const char *d3d12_log_test_dir;
static const char *d3d12_log_test_side_dir;

/* 现在读一遍两个开关来源：环境变量优先于文件（reference.md"开关"表的行序）。
 * 返回来源编号。环境变量的值只有一个字符，读不全的按不存在算。 */
static int
d3d12_log_verbose_read(void)
{
   char value[16];
   DWORD n = GetEnvironmentVariableA("RK_D3D12_VERBOSE", value, sizeof(value));
   unsigned long attrs;

   if (n > 0 && n < sizeof(value) && d3d12_log_verbose_from_env(value))
      return D3D12_LOG_SRC_ENV;
   attrs = GetFileAttributesA(D3D12_LOG_SWITCH_FILE);
   if (d3d12_log_verbose_from_file(attrs))
      return D3D12_LOG_SRC_FILE;
   return D3D12_LOG_SRC_NONE;
}

/* 开关来源的名称，变化行的 (source ...) 字段用。 */
static const char *
d3d12_log_source_name(int source)
{
   switch (source) {
   case D3D12_LOG_SRC_ENV:
      return "env";
   case D3D12_LOG_SRC_FILE:
      return "file";
   default:
      return "none";
   }
}

/* 当前生效的大小上限：按详细开关取（README：缺省 1 MiB，详细开关打开 64 MiB）；
 * 单测上限只在详细开关关闭时覆盖缺省值，单测因此能验证"运行中打开开关、上限
 * 抬高后恢复写入"。 */
static size_t
d3d12_log_cap_active(void)
{
   if (d3d12_log_test_cap != 0 && !d3d12_log_verbose_on)
      return d3d12_log_test_cap;
   return d3d12_log_cap_bytes(d3d12_log_verbose_on);
}

/* 当前生效的余量：单测覆盖非 0 时用它，否则 D3D12_LOG_RESERVE_BYTES。 */
static size_t
d3d12_log_reserve_active(void)
{
   if (d3d12_log_test_reserve != 0)
      return d3d12_log_test_reserve;
   return D3D12_LOG_RESERVE_BYTES;
}

/* 本进程的创建时刻：GetProcessTimes 的 FILETIME（100 ns 为单位），取不到时为 0。
 * 与进程号一起写进 open 行，是本进程在日志文件里的标识（进程号会被复用，创建
 * 时刻不会）。编译器插件的日志（plugin/d3d12_plugin.c）用同一个值。 */
unsigned long long
d3d12_log_process_start(void)
{
   FILETIME created, exited, kernel, user;

   if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
      return 0;
   return ((unsigned long long)created.dwHighDateTime << 32) |
          created.dwLowDateTime;
}

/* 打开日志文件。打开失败（目录不存在，或进程没有写这个目录的权限，例如浏览器
 * GPU 沙箱里的进程）时保持标记，之后不再重试，并经 OutputDebugStringA 写一行
 * 说明：路径与 GetLastError。本函数每进程只在第一次写日志时调用一次（驱动 DLL
 * 卸载后重新装载时再调一次），说明行因此只写一次。设了单测钩子时不打开：钩子
 * 替代文件输出，单测不写真实日志文件。须持锁。
 *
 * 文件已在时先读第一行：是本进程的 open 行（d3d12_log_head_is_self，同一进程里
 * 驱动 DLL 重新装载）时接在末尾写，大小上限从现有大小起算；否则是进程号被复用、
 * 旧进程留下的文件，截断重写，上限从 0 起算。以前一律追加：新进程的行接在旧进程
 * 后面，读日志的一方把旧进程的汇总行当成本次读数（开发板实测，同为
 * 进程号 6580 的 glbench.exe 在前），旧文件接近上限时新进程只写得下上限说明行。
 * 句柄要读第一行、要截断，按读写打开；共享方式只放行读，写的只有本句柄，文件
 * 指针一直在末尾。 */
static void
d3d12_log_open_file(unsigned long pid, unsigned long long start)
{
   char path[MAX_PATH];
   char note[D3D12_LOG_LINE_MAX + 1];
   char head[D3D12_LOG_LINE_MAX + 1];
   char *nl;
   DWORD got = 0;
   LARGE_INTEGER zero, size;

   if (d3d12_log_sink)
      return;
   snprintf(path, sizeof(path), "%s\\" D3D12_LOG_NAME,
            d3d12_log_test_dir ? d3d12_log_test_dir : D3D12_LOG_DIR, pid);
   d3d12_log_file = CreateFileA(path, GENERIC_READ | GENERIC_WRITE,
                                FILE_SHARE_READ, NULL, OPEN_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, NULL);
   if (d3d12_log_file == INVALID_HANDLE_VALUE) {
      unsigned long error = (unsigned long)GetLastError();

      if (umd_log_open_fail_text(note, sizeof(note), "d3d12umd", path, error,
                                 D3D12_LOG_OPEN_FAIL_FALLBACK) != 0)
         OutputDebugStringA(note);
      return;
   }
   if (!ReadFile(d3d12_log_file, head, sizeof(head) - 1, &got, NULL))
      got = 0;
   head[got] = '\0';
   nl = strchr(head, '\n');
   if (nl != NULL)
      *nl = '\0';
   zero.QuadPart = 0;
   if (!d3d12_log_head_is_self(head, pid, start) &&
       SetFilePointerEx(d3d12_log_file, zero, NULL, FILE_BEGIN) &&
       SetEndOfFile(d3d12_log_file)) {
      d3d12_log_bytes = 0;
      return;
   }
   /* 本进程的文件，或截断失败（保持以前的追加，不覆盖旧行）。 */
   if (!SetFilePointerEx(d3d12_log_file, zero, &size, FILE_END) ||
       size.QuadPart < 0)
      size.QuadPart = 0;
   d3d12_log_bytes = (unsigned long long)size.QuadPart;
}

int
d3d12_process_basename(char *out, size_t out_size, unsigned long *out_error)
{
   WCHAR wpath[MAX_PATH];
   char path[MAX_PATH];
   const char *base;
   const char *p;
   DWORD n;

   if (out_error != NULL)
      *out_error = 0;
   if (out == NULL || out_size == 0)
      return 0;
   /* 返回值等于缓冲长度表示路径被截断，basename 不可信，按取不到处理。 */
   n = GetModuleFileNameW(NULL, wpath, MAX_PATH);
   if (n == 0 || n >= MAX_PATH ||
       WideCharToMultiByte(CP_ACP, 0, wpath, -1, path, sizeof(path), NULL,
                           NULL) == 0) {
      if (out_error != NULL)
         *out_error = n >= MAX_PATH ? ERROR_INSUFFICIENT_BUFFER
                                    : (unsigned long)GetLastError();
      snprintf(out, out_size, "unknown");
      return 0;
   }
   base = path;
   for (p = path; *p != '\0'; p++) {
      if (*p == '\\' || *p == '/')
         base = p + 1;
   }
   snprintf(out, out_size, "%s", base);
   return 1;
}

/* 正文格式化：按 printf 规则，超过正文预算截断并在行末写"..."（reference.md
 * "接口"一节：单行超过上限时截断）。out_size 是 D3D12_LOG_BODY_MAX + 1。 */
static void
d3d12_log_body(char *out, size_t out_size, const char *fmt, va_list ap)
{
   int n = vsnprintf(out, out_size, fmt, ap);

   if (n < 0) {
      out[0] = '\0';
      return;
   }
   if ((size_t)n >= out_size - 1) {
      /* vsnprintf 已截断：保留前 out_size-4 个字符，末尾改写"..."，改完的
       * 正文恰好用满预算（out_size-1 字节）。 */
      out[out_size - 4] = '.';
      out[out_size - 3] = '.';
      out[out_size - 2] = '.';
      out[out_size - 1] = '\0';
   }
}

/* 已格式化一行的物理写出：单测钩子优先；其次日志文件（E 立即写盘，K 按
 * d3d12_log_flush_due 的间隔写盘）；文件打不开时 K、E 退回 OutputDebugStringA，
 * V 丢弃（README：目录不存在时关键行仍写到 OutputDebugStringA）。text 以 '\0'
 * 结尾。须持锁。
 *
 * 关键行不逐行写盘：开发板上一次 FlushFileBuffers 约 5～6 ms，一台 D3D12 设备从
 * 打开适配器、建设备、建拆队列到拆设备要写二三十行关键行；装了 D3D 映射层的系统
 * 上，每个 Vulkan 进程里 Dozen 要在本适配器上这样建拆十几台设备，逐行写盘使枚举
 * 物理设备多出数秒。 */
static void
d3d12_log_write(char level, const char *text)
{
   size_t len = strlen(text);
   DWORD written;
   unsigned long now;

   if (d3d12_log_sink) {
      d3d12_log_sink(text, d3d12_log_sink_user);
      return;
   }
   if (d3d12_log_file != INVALID_HANDLE_VALUE) {
      WriteFile(d3d12_log_file, text, (DWORD)len, &written, NULL);
      now = GetTickCount();
      if (d3d12_log_flush_due(level, d3d12_log_flushed, now,
                              d3d12_log_last_flush)) {
         FlushFileBuffers(d3d12_log_file);
         d3d12_log_flushed = 1;
         d3d12_log_last_flush = now;
      }
      return;
   }
   if (level != 'V')
      OutputDebugStringA(text);
}

/* 组装一行：前缀 + 正文 + 行尾换行（README"行的格式"），格式只有这一处。 */
static void
d3d12_log_format_line(char *out, size_t out_size, char level, const char *body)
{
   SYSTEMTIME st;

   GetLocalTime(&st);
   snprintf(out, out_size, "%02u:%02u:%02u.%03u t%lu %c %s\n",
            (unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond,
            (unsigned)st.wMilliseconds, (unsigned long)GetCurrentThreadId(),
            level, body);
}

/* 把一行（前缀 + 正文 + 行尾换行）写出去。须持锁。reserve 非 0 的行（open 行、
 * 开关变化行、登记表分配失败的说明行、错误行与"只写一次"的首行）可用"上限 +
 * 余量"，其余行只到上限。每行按当前上限重新判定（d3d12_log_cap_decide）：放不下
 * 时写一行说明并记下这时的上限值，同一上限下这一类的后续行（含钩子路径与汇总
 * 行）丢弃；上限变了（详细开关打开或关闭）就按新上限重新判定，抬高后恢复写入。 */
static void
d3d12_log_line_out(char level, int reserve, const char *body)
{
   char line[D3D12_LOG_LINE_MAX + 1];
   char note[D3D12_LOG_BODY_MAX + 1];
   size_t *marked = reserve ? &d3d12_log_reserve_marked : &d3d12_log_cap_marked;
   size_t len, limit;
   int n;

   limit = d3d12_log_line_limit(reserve, d3d12_log_cap_active(),
                                d3d12_log_reserve_active());
   /* 快路径：这个上限下已写过说明，不再格式化。 */
   if (*marked == limit)
      return;

   d3d12_log_format_line(line, sizeof(line), level, body);
   len = strlen(line);

   switch (d3d12_log_cap_decide((size_t)d3d12_log_bytes, len, limit, *marked)) {
   case D3D12_LOG_CAP_WRITE:
      d3d12_log_write(level, line);
      /* 字节数不分路径记账：上限判定以行为单位，钩子路径同样要能触发上限。 */
      d3d12_log_bytes += len;
      return;
   case D3D12_LOG_CAP_MARK:
      /* 本行放不下：记下上限值再写说明行。说明行同样走常规前缀+行尾换行的
       * 格式（复用 line 缓冲，放不下的原行已丢弃），不计字节、可以超出上限，
       * 是这个上限下这一类最后放行的一行。 */
      *marked = limit;
      n = snprintf(note, sizeof(note),
                   reserve ? D3D12_LOG_RESERVE_NOTE : D3D12_LOG_CAP_NOTE,
                   (unsigned long long)limit);
      if (n >= 0) {
         d3d12_log_format_line(line, sizeof(line), 'K', note);
         d3d12_log_write('K', line);
      }
      return;
   case D3D12_LOG_CAP_DROP:
   default:
      return;
   }
}

/* 第一次写入的初始化：读开关、定上限、开文件、写 open 行。open 行带进程号与
 * 进程创建时刻（start=），下一次打开同名文件时据此认出是不是本进程写的
 * （d3d12_log_open_file）。须持锁。 */
static void
d3d12_log_start(void)
{
   char exe[MAX_PATH];
   char body[D3D12_LOG_BODY_MAX + 1];
   unsigned long pid = (unsigned long)GetCurrentProcessId();
   unsigned long long start = d3d12_log_process_start();

   d3d12_log_started = 1;
   d3d12_log_verbose_source = d3d12_log_verbose_read();
   d3d12_log_verbose_on = (d3d12_log_verbose_source != D3D12_LOG_SRC_NONE);
   d3d12_log_last_check = GetTickCount();
   d3d12_log_open_file(pid, start);

   d3d12_process_basename(exe, sizeof(exe), NULL);
   snprintf(body, sizeof(body),
            D3D12_LOG_OPEN_PREFIX "%lu start=%llu exe=%s verbose=%d cap=%llu",
            pid, start, exe, d3d12_log_verbose_on,
            (unsigned long long)d3d12_log_cap_active());
   d3d12_log_line_out('K', 1, body);
}

/* 详细开关每 5 s 复核一次（README"文件与开关"表）；变化时写一行说明并按新
 * 开关调整上限。须持锁。 */
static void
d3d12_log_recheck(void)
{
   unsigned long now = GetTickCount();
   int source;
   char body[D3D12_LOG_BODY_MAX + 1];

   if (!d3d12_log_recheck_due(now, d3d12_log_last_check))
      return;
   d3d12_log_last_check = now;
   source = d3d12_log_verbose_read();
   if (source == d3d12_log_verbose_source)
      return;
   d3d12_log_verbose_source = source;
   d3d12_log_verbose_on = (source != D3D12_LOG_SRC_NONE);
   snprintf(body, sizeof(body), "verbose switch %s (source %s), cap=%llu",
            d3d12_log_verbose_on ? "on" : "off", d3d12_log_source_name(source),
            (unsigned long long)d3d12_log_cap_active());
   d3d12_log_line_out('K', 1, body);
}

/* 公共写入口的公共部分：首次初始化、到期复核、写行。 */
static void
d3d12_log_emit(char level, const char *body)
{
   AcquireSRWLockExclusive(&d3d12_log_lock);
   if (!d3d12_log_started)
      d3d12_log_start();
   d3d12_log_recheck();
   d3d12_log_line_out(level, level == 'E', body);
   ReleaseSRWLockExclusive(&d3d12_log_lock);
}

void
d3d12_log(const char *fmt, ...)
{
   char body[D3D12_LOG_BODY_MAX + 1];
   va_list ap;

   va_start(ap, fmt);
   d3d12_log_body(body, sizeof(body), fmt, ap);
   va_end(ap);
   d3d12_log_emit('K', body);
}

void
d3d12_log_error(const char *fmt, ...)
{
   char body[D3D12_LOG_BODY_MAX + 1];
   va_list ap;

   va_start(ap, fmt);
   d3d12_log_body(body, sizeof(body), fmt, ap);
   va_end(ap);
   d3d12_log_emit('E', body);
}

int
d3d12_log_verbose_enabled(void)
{
   int on;

   AcquireSRWLockExclusive(&d3d12_log_lock);
   /* 没写过日志时只读开关：enable 查询不算"第一次写"，不开文件、不写行。 */
   if (d3d12_log_started)
      d3d12_log_recheck();
   else
      d3d12_log_verbose_on = (d3d12_log_verbose_read() != D3D12_LOG_SRC_NONE);
   on = d3d12_log_verbose_on;
   ReleaseSRWLockExclusive(&d3d12_log_lock);
   return on;
}

void
d3d12_log_verbose(const char *fmt, ...)
{
   char body[D3D12_LOG_BODY_MAX + 1];
   va_list ap;

   if (!d3d12_log_verbose_enabled())
      return;
   va_start(ap, fmt);
   d3d12_log_body(body, sizeof(body), fmt, ap);
   va_end(ap);
   d3d12_log_emit('V', body);
}

/* 登记表的堆分配。单测打开 d3d12_log_set_test_alloc_fail 时一律返回 NULL，用来
 * 验证分配失败时的行为。flags 照传 HeapAlloc。须持锁。 */
static void *
d3d12_log_once_alloc(size_t size, DWORD flags)
{
   if (d3d12_log_test_alloc_fail)
      return NULL;
   return HeapAlloc(GetProcessHeap(), flags, size);
}

/* "调用点 + 原因"两个串内容的散列值（FNV-1a，两个串之间按一个 0 字节分隔，
 * "ab"+"c" 与 "a"+"bc" 不同）。 */
static unsigned
d3d12_log_once_hash(const char *func, const char *key)
{
   unsigned h = 2166136261u;
   const unsigned char *p;

   for (p = (const unsigned char *)func; *p != '\0'; p++)
      h = (h ^ *p) * 16777619u;
   h = (h ^ 0u) * 16777619u;
   for (p = (const unsigned char *)key; *p != '\0'; p++)
      h = (h ^ *p) * 16777619u;
   return h;
}

/* 把条目 index 放进散列下标表 slots（nslots 是 2 的幂且有空位）：从散列值对应
 * 的位置起线性探查第一个空位。 */
static void
d3d12_log_once_slot_put(size_t *slots, size_t nslots, size_t index)
{
   size_t i = d3d12_log_once_tab[index].hash & (nslots - 1);

   while (slots[i] != 0)
      i = (i + 1) & (nslots - 1);
   slots[i] = index + 1;
}

/* 为再登记一项准备空间：条目数组装满时容量翻倍，散列下标表的已用位数达到一半
 * 时翻倍并重新放入全部条目。分配失败时原有的两张表保持不变、仍然可用，返回 0。
 * 须持锁。 */
static int
d3d12_log_once_reserve(void)
{
   if (d3d12_log_once_n + 1 > d3d12_log_once_cap) {
      size_t cap = d3d12_log_once_cap != 0 ? d3d12_log_once_cap * 2
                                           : D3D12_LOG_ONCE_INITIAL_ENTRIES;
      struct d3d12_log_once_entry *tab =
         (struct d3d12_log_once_entry *)d3d12_log_once_alloc(
            cap * sizeof(*tab), 0);

      if (tab == NULL)
         return 0;
      if (d3d12_log_once_n != 0)
         memcpy(tab, d3d12_log_once_tab, d3d12_log_once_n * sizeof(*tab));
      if (d3d12_log_once_tab != NULL)
         HeapFree(GetProcessHeap(), 0, d3d12_log_once_tab);
      d3d12_log_once_tab = tab;
      d3d12_log_once_cap = cap;
   }
   if ((d3d12_log_once_n + 1) * 2 > d3d12_log_once_nslots) {
      size_t nslots = d3d12_log_once_nslots != 0 ? d3d12_log_once_nslots * 2
                                                 : D3D12_LOG_ONCE_INITIAL_SLOTS;
      size_t *slots = (size_t *)d3d12_log_once_alloc(nslots * sizeof(*slots),
                                                     HEAP_ZERO_MEMORY);
      size_t i;

      if (slots == NULL)
         return 0;
      for (i = 0; i < d3d12_log_once_n; i++)
         d3d12_log_once_slot_put(slots, nslots, i);
      if (d3d12_log_once_slots != NULL)
         HeapFree(GetProcessHeap(), 0, d3d12_log_once_slots);
      d3d12_log_once_slots = slots;
      d3d12_log_once_nslots = nslots;
   }
   return 1;
}

/* 新键登记失败（内存分配失败）时写一次说明行：哪一个键、已登记多少个键，以及
 * 其后的行为。同一进程只写一次（d3d12_log_reset_for_test 清标记）。须持锁。 */
static void
d3d12_log_once_note_oom(const char *func, const char *key)
{
   char body[D3D12_LOG_BODY_MAX + 1];

   if (d3d12_log_once_oom_written)
      return;
   d3d12_log_once_oom_written = 1;
   snprintf(body, sizeof(body),
            "log once registry: out of memory registering %s:%s with %lu keys "
            "registered; lines with keys that are not registered are written "
            "every time and not counted",
            func, key, (unsigned long)d3d12_log_once_n);
   d3d12_log_line_out('K', 1, body);
}

/* 计数器登记一次：以"调用点 + 原因"的内容为键（不同原因各自计数，README），
 * 返回含本次在内的累计次数。新的一项复制两个串的内容，调用方的串在返回后即
 * 可失效。登记表没有上限；只有内存分配失败（登记表增长或复制两个串）时不登记，
 * 写一次说明行并返回 0（调用方照写整行，不同原因不会合并成一条）。已登记的键
 * 不受影响，仍然计数。func 或 key 为空指针时按空串处理。须持锁。 */
static unsigned long
d3d12_log_once_register(const char *func, const char *key)
{
   struct d3d12_log_once_entry *e;
   size_t func_len, key_len;
   unsigned hash;
   char *copy;
   size_t i;

   if (func == NULL)
      func = "";
   if (key == NULL)
      key = "";
   hash = d3d12_log_once_hash(func, key);
   if (d3d12_log_once_nslots != 0) {
      for (i = hash & (d3d12_log_once_nslots - 1);
           d3d12_log_once_slots[i] != 0;
           i = (i + 1) & (d3d12_log_once_nslots - 1)) {
         e = &d3d12_log_once_tab[d3d12_log_once_slots[i] - 1];
         if (e->hash == hash && strcmp(e->func, func) == 0 &&
             strcmp(e->key, key) == 0)
            return ++e->count;
      }
   }
   func_len = strlen(func);
   key_len = strlen(key);
   copy = NULL;
   if (d3d12_log_once_reserve())
      copy = (char *)d3d12_log_once_alloc(func_len + key_len + 2, 0);
   if (copy == NULL) {
      d3d12_log_once_note_oom(func, key);
      return 0;
   }
   memcpy(copy, func, func_len + 1);
   memcpy(copy + func_len + 1, key, key_len + 1);
   e = &d3d12_log_once_tab[d3d12_log_once_n];
   e->func = copy;
   e->key = copy + func_len + 1;
   e->count = 1;
   e->hash = hash;
   d3d12_log_once_slot_put(d3d12_log_once_slots, d3d12_log_once_nslots,
                           d3d12_log_once_n);
   d3d12_log_once_n++;
   return 1;
}

/* d3d12_log_once 与 d3d12_log_first 的共同实现：登记一次，第一次触发（或登记
 * 失败、只写不记）写关键行；之后 verbose_after 为真且详细开关打开时写详细行，否则只
 * 计数。d3d12_log_once（verbose_after 为 0）的首行走余量：建堆、导入失败一类的
 * 首行要在上限写满之后仍能留下；d3d12_log_first 的首行是建成行一类的常规行，不走。
 * 首行被余量也拦下时不补写（256 KiB 余量足够放下每个原因的首行）。 */
static void
d3d12_log_registered(const char *func, const char *key, int verbose_after,
                     const char *fmt, va_list ap)
{
   char body[D3D12_LOG_BODY_MAX + 1];
   unsigned long count;

   d3d12_log_body(body, sizeof(body), fmt, ap);

   AcquireSRWLockExclusive(&d3d12_log_lock);
   if (!d3d12_log_started)
      d3d12_log_start();
   d3d12_log_recheck();
   count = d3d12_log_once_register(func, key);
   if (count <= 1)
      d3d12_log_line_out('K', !verbose_after, body);
   else if (verbose_after && d3d12_log_verbose_on)
      d3d12_log_line_out('V', 0, body);
   ReleaseSRWLockExclusive(&d3d12_log_lock);
}

void
d3d12_log_once(const char *func, const char *key, const char *fmt, ...)
{
   va_list ap;

   va_start(ap, fmt);
   d3d12_log_registered(func, key, 0, fmt, ap);
   va_end(ap);
}

void
d3d12_log_first(const char *func, const char *key, const char *fmt, ...)
{
   va_list ap;

   va_start(ap, fmt);
   d3d12_log_registered(func, key, 1, fmt, ap);
   va_end(ap);
}

int
d3d12_log_first_wanted(const char *func, const char *key, int *key_line)
{
   unsigned long count;
   int verbose;

   AcquireSRWLockExclusive(&d3d12_log_lock);
   if (!d3d12_log_started)
      d3d12_log_start();
   d3d12_log_recheck();
   count = d3d12_log_once_register(func, key);
   verbose = d3d12_log_verbose_on;
   ReleaseSRWLockExclusive(&d3d12_log_lock);
   *key_line = count <= 1;
   return *key_line || verbose;
}

/* d3d12_log_first_n 的计数行正文（reference.md"日志行"表）：调用点、键、累计次数
 * 与 N。 */
#define D3D12_LOG_FIRST_N_COUNT_FMT                                           \
   "%s:%s x%lu so far, only the first %u are written as key lines (the "      \
   "verbose switch writes each one)"

/* d3d12_log_first_n 与 d3d12_log_first_n_wanted 的共同部分：登记一次（与
 * d3d12_log_once 同一张登记表），过了前 N 次、累计次数是 2 的幂时先写一行计数行
 * （关键行，不走余量）。返回累计次数。须持锁。 */
static unsigned long
d3d12_log_first_n_register(const char *func, const char *key)
{
   char body[D3D12_LOG_BODY_MAX + 1];
   unsigned long count = d3d12_log_once_register(func, key);

   if (d3d12_log_first_n_count_line(count)) {
      snprintf(body, sizeof(body), D3D12_LOG_FIRST_N_COUNT_FMT,
               func ? func : "", key ? key : "", count, D3D12_LOG_FIRST_N);
      d3d12_log_line_out('K', 0, body);
   }
   return count;
}

int
d3d12_log_first_n_wanted(const char *func, const char *key, int *key_line)
{
   unsigned long count;
   int verbose;

   AcquireSRWLockExclusive(&d3d12_log_lock);
   if (!d3d12_log_started)
      d3d12_log_start();
   d3d12_log_recheck();
   count = d3d12_log_first_n_register(func, key);
   verbose = d3d12_log_verbose_on;
   ReleaseSRWLockExclusive(&d3d12_log_lock);
   *key_line = d3d12_log_first_n_key(count);
   return *key_line || verbose;
}

void
d3d12_log_first_n(const char *func, const char *key, const char *fmt, ...)
{
   char body[D3D12_LOG_BODY_MAX + 1];
   va_list ap;
   int key_line;

   /* 先判、再格式化：过了前 N 次又没开详细开关时只计数，不组织正文。 */
   if (!d3d12_log_first_n_wanted(func, key, &key_line))
      return;
   va_start(ap, fmt);
   d3d12_log_body(body, sizeof(body), fmt, ap);
   va_end(ap);

   AcquireSRWLockExclusive(&d3d12_log_lock);
   if (!d3d12_log_started)
      d3d12_log_start();
   d3d12_log_recheck();
   /* 两次取锁之间开关可能刚被关掉：详细行照 d3d12_log_verbose 的口径再判一次。 */
   if (key_line || d3d12_log_verbose_on)
      d3d12_log_line_out(key_line ? 'K' : 'V', 0, body);
   ReleaseSRWLockExclusive(&d3d12_log_lock);
}

unsigned long
d3d12_log_count(const char *func, const char *key)
{
   unsigned long count;

   AcquireSRWLockExclusive(&d3d12_log_lock);
   /* 登记也算"第一次写日志"：汇总只在日志开过之后写，open 行先于后面的行。 */
   if (!d3d12_log_started)
      d3d12_log_start();
   d3d12_log_recheck();
   count = d3d12_log_once_register(func, key);
   ReleaseSRWLockExclusive(&d3d12_log_lock);
   return count;
}

/* 汇总行的开头：第一行 "summary <where>:"，续行 "summary <where> (continued):"。
 * 返回开头的长度。 */
static size_t
d3d12_log_summary_head(char *body, size_t size, const char *where, int cont)
{
   int n = snprintf(body, size,
                    cont ? "summary %s (continued):" : "summary %s:", where);

   if (n < 0) {
      body[0] = '\0';
      return 0;
   }
   return (size_t)n >= size ? size - 1 : (size_t)n;
}

/* 把一条 "<调用点>:<原因> x<次数>" 接到正文末尾（本行第一条前加空格，其后加
 * "; "）。装得下时 *used 前移并返回 1；装不下时正文恢复原样并返回 0。 */
static int
d3d12_log_summary_entry(char *body, size_t size, size_t *used, int first,
                        const struct d3d12_log_once_entry *e)
{
   int n = snprintf(body + *used, size - *used, "%s%s:%s x%lu",
                    first ? " " : "; ", e->func, e->key, e->count);

   if (n >= 0 && (size_t)n < size - *used) {
      *used += (size_t)n;
      return 1;
   }
   body[*used] = '\0';
   return 0;
}

void
d3d12_log_summary(const char *where)
{
   char body[D3D12_LOG_BODY_MAX + 1];
   size_t used, i;
   int in_line = 0; /* 本行已列出的条数 */

   AcquireSRWLockExclusive(&d3d12_log_lock);
   if (!d3d12_log_started || d3d12_log_once_n == 0) {
      /* 从没写过日志就没有计数，无事可汇总。 */
      ReleaseSRWLockExclusive(&d3d12_log_lock);
      return;
   }
   used = d3d12_log_summary_head(body, sizeof(body), where, 0);
   /* 只列计数大于 1 的调用点，条目间用"; "分隔（reference.md"日志行"表）。一行
    * 的正文预算装不下下一条时，先写出本行，再开一行续行接着列，条目不截断。 */
   for (i = 0; i < d3d12_log_once_n; i++) {
      const struct d3d12_log_once_entry *e = &d3d12_log_once_tab[i];

      if (e->count <= 1)
         continue;
      if (d3d12_log_summary_entry(body, sizeof(body), &used, in_line == 0, e)) {
         in_line++;
         continue;
      }
      if (in_line > 0) {
         d3d12_log_line_out('K', 0, body);
         used = d3d12_log_summary_head(body, sizeof(body), where, 1);
         in_line = 0;
         if (d3d12_log_summary_entry(body, sizeof(body), &used, 1, e)) {
            in_line++;
            continue;
         }
      }
      /* 一条在空的续行里也放不下（调用点加原因串超过一行的正文预算）：截断
       * 写出这一条，行末 "..."，再开下一行。 */
      snprintf(body + used, sizeof(body) - used, " %s:%s x%lu", e->func,
               e->key, e->count);
      memcpy(body + sizeof(body) - 4, "...", 4);
      d3d12_log_line_out('K', 0, body);
      used = d3d12_log_summary_head(body, sizeof(body), where, 1);
   }
   if (in_line > 0)
      d3d12_log_line_out('K', 0, body);
   ReleaseSRWLockExclusive(&d3d12_log_lock);
}

size_t
d3d12_log_side_path(char *out, size_t out_size, const char *suffix)
{
   const char *dir;
   int n;

   if (out == NULL || out_size == 0)
      return 0;
   AcquireSRWLockExclusive(&d3d12_log_lock);
   dir = d3d12_log_test_side_dir ? d3d12_log_test_side_dir : D3D12_LOG_DIR;
   n = snprintf(out, out_size, "%s\\d3d12umd-%lu-%s", dir,
                (unsigned long)GetCurrentProcessId(), suffix ? suffix : "");
   ReleaseSRWLockExclusive(&d3d12_log_lock);
   if (n < 0 || (size_t)n >= out_size) {
      out[0] = '\0';
      return 0;
   }
   return (size_t)n;
}

void
d3d12_log_set_test_dir(const char *dir)
{
   AcquireSRWLockExclusive(&d3d12_log_lock);
   d3d12_log_test_dir = dir;
   ReleaseSRWLockExclusive(&d3d12_log_lock);
}

void
d3d12_log_set_test_side_dir(const char *dir)
{
   AcquireSRWLockExclusive(&d3d12_log_lock);
   d3d12_log_test_side_dir = dir;
   ReleaseSRWLockExclusive(&d3d12_log_lock);
}

void
d3d12_log_set_sink(d3d12_log_sink_fn sink, void *user)
{
   AcquireSRWLockExclusive(&d3d12_log_lock);
   d3d12_log_sink = sink;
   d3d12_log_sink_user = user;
   ReleaseSRWLockExclusive(&d3d12_log_lock);
}

void
d3d12_log_set_test_cap(size_t bytes)
{
   AcquireSRWLockExclusive(&d3d12_log_lock);
   d3d12_log_test_cap = bytes;
   ReleaseSRWLockExclusive(&d3d12_log_lock);
}

void
d3d12_log_set_test_reserve(size_t bytes)
{
   AcquireSRWLockExclusive(&d3d12_log_lock);
   d3d12_log_test_reserve = bytes;
   ReleaseSRWLockExclusive(&d3d12_log_lock);
}

void
d3d12_log_expire_recheck_for_test(void)
{
   AcquireSRWLockExclusive(&d3d12_log_lock);
   d3d12_log_last_check = GetTickCount() - (D3D12_LOG_RECHECK_MS + 1000);
   ReleaseSRWLockExclusive(&d3d12_log_lock);
}

void
d3d12_log_set_test_alloc_fail(int fail)
{
   AcquireSRWLockExclusive(&d3d12_log_lock);
   d3d12_log_test_alloc_fail = fail != 0;
   ReleaseSRWLockExclusive(&d3d12_log_lock);
}

/* 释放登记表、关文件句柄，回到"还没写过日志"的状态。不取锁：调用方持锁，或在
 * DllMain 卸载时调用（那时本 DLL 不再有线程运行）。 */
static void
d3d12_log_release_state(void)
{
   size_t i;

   /* 每项的两个串在同一块内存里，从 func 释放。 */
   for (i = 0; i < d3d12_log_once_n; i++)
      HeapFree(GetProcessHeap(), 0, d3d12_log_once_tab[i].func);
   if (d3d12_log_once_tab != NULL)
      HeapFree(GetProcessHeap(), 0, d3d12_log_once_tab);
   if (d3d12_log_once_slots != NULL)
      HeapFree(GetProcessHeap(), 0, d3d12_log_once_slots);
   d3d12_log_once_tab = NULL;
   d3d12_log_once_slots = NULL;
   d3d12_log_once_cap = 0;
   d3d12_log_once_nslots = 0;
   d3d12_log_once_n = 0;
   d3d12_log_once_oom_written = 0;
   if (d3d12_log_file != INVALID_HANDLE_VALUE) {
      CloseHandle(d3d12_log_file);
      d3d12_log_file = INVALID_HANDLE_VALUE;
   }
   d3d12_log_started = 0;
   d3d12_log_bytes = 0;
   d3d12_log_cap_marked = 0;
   d3d12_log_reserve_marked = 0;
   d3d12_log_flushed = 0;
   d3d12_log_last_flush = 0;
}

void
d3d12_log_detach(void)
{
   d3d12_log_release_state();
}

void
d3d12_log_reset_for_test(void)
{
   AcquireSRWLockExclusive(&d3d12_log_lock);
   d3d12_log_release_state();
   d3d12_log_test_alloc_fail = 0;
   d3d12_log_verbose_on = 0;
   d3d12_log_verbose_source = D3D12_LOG_SRC_NONE;
   /* 复核时间拨到已到期（相差超过间隔；无符号减法，回绕安全）：下一个用例
    * 的第一次读取立即生效。 */
   d3d12_log_last_check = GetTickCount() - (D3D12_LOG_RECHECK_MS + 1000);
   d3d12_log_test_cap = 0;
   d3d12_log_test_reserve = 0;
   ReleaseSRWLockExclusive(&d3d12_log_lock);
}
