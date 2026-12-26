/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 编译器插件的入口、版本协商与两张函数表（模块文档
 * rk3588gpu-win/docs/d3d12/cache/compiler-plugin/）。
 *
 * 导出的唯一入口是 D3D12OpenCompilerDDI：它建一个插件对象，交出
 * 五项函数。版本协商两步——先问个数，再给数组；
 * 本插件只报 D3D12DDI_COMPILER_SUPPORTED_0002。选定版本之前取表一律拒绝
 * 。表类型 0 是能力表（d3d12_plugin_caps.c 装七项），表类型 1 是编译表
 * （九项）；回调表类型 0 是缓存回调表，按值存进插件对象，建编译器对象之前必须已设
 * 。
 *
 * 插件必须能在没有适配器的机器上工作：打开插件不建 GPU 环境，编译
 * 设备在第一次查能力或格式时建。日志与原因行的口径见 d3d12_plugin.h。
 *
 * 拒绝一律写原因：对象（插件对象、句柄）、字段与取值。同一原因只写第一次，之后
 * 只计数，插件对象销毁时写汇总。
 *
 * 文档：D12-CACH-PLUG
 */

#include "plugin/d3d12_plugin.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#include "d3d12_asd.h"
#include "d3d12_compile_device.h"
#include "d3d12_log_rules.h"

/* 详细开关文件：与 d3d12_log.c 的开关文件同一路径（同一台机器上开一次开关，用户态
 * 驱动与插件一起打开详细行）。插件的日志目录另取 %TEMP%。 */
#define D3D12_PLUGIN_SWITCH_FILE "C:\\rock5t\\tmp\\rk_d3d12_verbose.txt"

/* 详细开关来源的内部编号：0 无、1 环境变量、2 文件。 */
#define D3D12_PLUGIN_SRC_NONE 0
#define D3D12_PLUGIN_SRC_ENV 1
#define D3D12_PLUGIN_SRC_FILE 2

/* 日志状态。全部在 plugin_log_lock 之下访问。 */
static SRWLOCK plugin_log_lock = SRWLOCK_INIT;
static int plugin_log_started;
static HANDLE plugin_log_file = INVALID_HANDLE_VALUE;
static size_t plugin_log_bytes;
static int plugin_log_verbose_on;
static int plugin_log_verbose_source;
static unsigned long plugin_log_last_check;
/* 两类行各自的上限说明行标记：写说明行时的上限值，0 表示还没写过
 * （d3d12_log_rules.h 的 d3d12_log_cap_decide）。 */
static size_t plugin_log_cap_marked;     /* 只走上限的行 */
static size_t plugin_log_reserve_marked; /* 走"上限 + 余量"的行 */
static unsigned long plugin_reason_counts[D3D12_PLUGIN_REASON_COUNT];

/* 只供单测的三项：输出钩子、大小上限覆盖与余量覆盖。 */
static d3d12_log_sink_fn plugin_log_sink;
static void *plugin_log_sink_user;
static size_t plugin_log_test_cap;
static size_t plugin_log_test_reserve;

/* 原因种类到名字：汇总行与文档的对照表。顺序与 enum d3d12_plugin_reason 逐项相同。 */
static const char *const plugin_reason_names[D3D12_PLUGIN_REASON_COUNT] = {
   "open arguments",        /* D3D12_PLUGIN_REASON_OPEN_ARGS */
   "open memory",           /* D3D12_PLUGIN_REASON_OPEN_MEMORY */
   "handle",                /* D3D12_PLUGIN_REASON_HANDLE */
   "unknown DDI version",   /* D3D12_PLUGIN_REASON_VERSION_UNKNOWN */
   "version not selected",  /* D3D12_PLUGIN_REASON_VERSION_NOT_SELECTED */
   "table null",            /* D3D12_PLUGIN_REASON_TABLE_NULL */
   "table type",            /* D3D12_PLUGIN_REASON_TABLE_TYPE */
   "table size",            /* D3D12_PLUGIN_REASON_TABLE_SIZE */
   "callback table null",   /* D3D12_PLUGIN_REASON_CALLBACK_NULL */
   "callback table type",   /* D3D12_PLUGIN_REASON_CALLBACK_TYPE */
   "callback table size",   /* D3D12_PLUGIN_REASON_CALLBACK_SIZE */
   "callback functions",    /* D3D12_PLUGIN_REASON_CALLBACK_FUNCS */
   "compile device",        /* D3D12_PLUGIN_REASON_DEVICE */
   "target null",           /* D3D12_PLUGIN_REASON_TARGET_NULL */
   "target family",         /* D3D12_PLUGIN_REASON_TARGET_FAMILY */
   "target ABI",            /* D3D12_PLUGIN_REASON_TARGET_ABI */
   "caps null",             /* D3D12_PLUGIN_REASON_CAPS_NULL */
   "caps type",             /* D3D12_PLUGIN_REASON_CAPS_TYPE */
   "family output null",    /* D3D12_PLUGIN_REASON_FAMILY_NULL */
   "family index",          /* D3D12_PLUGIN_REASON_FAMILY_INDEX */
   "ABI count null",        /* D3D12_PLUGIN_REASON_ABI_COUNT_NULL */
   "ABI buffer too small",  /* D3D12_PLUGIN_REASON_ABI_BUFFER_SMALL */
   "version output null",   /* D3D12_PLUGIN_REASON_VERSION_OUTPUT_NULL */
   "format output null",    /* D3D12_PLUGIN_REASON_FORMAT_OUTPUT_NULL */
   "compiler arguments",    /* D3D12_PLUGIN_REASON_COMPILER_ARGS */
   "compiler handle",       /* D3D12_PLUGIN_REASON_COMPILER_HANDLE */
   "compiler target",       /* D3D12_PLUGIN_REASON_COMPILER_FAMILY */
   "cache callbacks not set", /* D3D12_PLUGIN_REASON_CACHE_NOT_SET */
   "compiler compile device", /* D3D12_PLUGIN_REASON_COMPILER_DEVICE */
   "pipeline state arguments", /* D3D12_PLUGIN_REASON_COMPILE_ARGS */
   "pipeline state route",  /* D3D12_PLUGIN_REASON_COMPILE_ROUTE */
   "pipeline state build",  /* D3D12_PLUGIN_REASON_COMPILE_FAILED */
   "cache session",         /* D3D12_PLUGIN_REASON_COMPILE_SESSION */
   "value type flags",      /* D3D12_PLUGIN_REASON_COMPILE_FLAGS */
   "cache find value",      /* D3D12_PLUGIN_REASON_COMPILE_QUERY */
   "cache store value",     /* D3D12_PLUGIN_REASON_COMPILE_STORE */
   "cache set object keys", /* D3D12_PLUGIN_REASON_COMPILE_KEYS */
   "state object size",     /* D3D12_PLUGIN_REASON_STATE_OBJECT_SIZE */
   "state object create",   /* D3D12_PLUGIN_REASON_STATE_OBJECT_CREATE */
   "state object add size", /* D3D12_PLUGIN_REASON_STATE_OBJECT_ADD_SIZE */
   "state object add",      /* D3D12_PLUGIN_REASON_STATE_OBJECT_ADD */
};

/* ---- 日志 ----------------------------------------------------------------- */

/* 现在读一遍两个开关来源：环境变量优先于文件。返回来源编号。 */
static int
plugin_log_verbose_read(void)
{
   char value[16];
   DWORD n = GetEnvironmentVariableA("RK_D3D12_VERBOSE", value, sizeof(value));
   unsigned long attrs;

   if (n > 0 && n < sizeof(value) && d3d12_log_verbose_from_env(value))
      return D3D12_PLUGIN_SRC_ENV;
   attrs = GetFileAttributesA(D3D12_PLUGIN_SWITCH_FILE);
   if (d3d12_log_verbose_from_file(attrs))
      return D3D12_PLUGIN_SRC_FILE;
   return D3D12_PLUGIN_SRC_NONE;
}

static const char *
plugin_log_source_name(int source)
{
   switch (source) {
   case D3D12_PLUGIN_SRC_ENV:
      return "env";
   case D3D12_PLUGIN_SRC_FILE:
      return "file";
   default:
      return "none";
   }
}

/* 当前生效的大小上限：按详细开关取（缺省 1 MiB，详细开关打开 64 MiB）；单测
 * 上限只在详细开关关闭时覆盖缺省值，与 d3d12_log.c 同一口径。 */
static size_t
plugin_log_cap_active(void)
{
   if (plugin_log_test_cap != 0 && !plugin_log_verbose_on)
      return plugin_log_test_cap;
   return d3d12_log_cap_bytes(plugin_log_verbose_on);
}

/* 当前生效的余量：单测覆盖非 0 时用它，否则 D3D12_LOG_RESERVE_BYTES。 */
static size_t
plugin_log_reserve_active(void)
{
   if (plugin_log_test_reserve != 0)
      return plugin_log_test_reserve;
   return D3D12_LOG_RESERVE_BYTES;
}

/* %TEMP%\d3d12plugin-<进程号>.log：插件没有运行时的日志通道，日志放在进程的临时
 * 目录里；目录由系统给，编译用的机器上一定存在。打开失败（目录不可写）时之后不再
 * 重试，关键行与错误行退回 OutputDebugStringA。设了单测钩子时不打开文件。须持锁。
 *
 * 文件已在时先读第一行，与 d3d12_log.c 的 d3d12_log_open_file 同一口径：是本进程
 * 的 open 行（d3d12_log_head_is_open_of，进程号与 start= 都相同：同一进程里插件
 * DLL 重新装载）时接在末尾写，大小上限从现有大小起算；否则是进程号被复用、旧进程
 * 留下的文件，截断重写，上限从 0 起算；截断失败时仍追加。以前一律追加，新进程的
 * 行接在同进程号旧进程的整段后面。句柄要读第一行、要截断，按读写打开；共享方式
 * 只放行读，写的只有本句柄，文件指针一直在末尾。 */
static void
plugin_log_open_file(unsigned long pid, unsigned long long start)
{
   char dir[MAX_PATH];
   char path[MAX_PATH + 32];
   char head[D3D12_LOG_LINE_MAX + 1];
   char *nl;
   DWORD n, got = 0;
   LARGE_INTEGER zero, size;

   if (plugin_log_sink != NULL)
      return;
   n = GetTempPathA(sizeof(dir), dir);
   if (n == 0 || n >= sizeof(dir))
      return;
   snprintf(path, sizeof(path), "%sd3d12plugin-%lu.log", dir, pid);
   plugin_log_file = CreateFileA(path, GENERIC_READ | GENERIC_WRITE,
                                 FILE_SHARE_READ, NULL, OPEN_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL, NULL);
   if (plugin_log_file == INVALID_HANDLE_VALUE)
      return;
   if (!ReadFile(plugin_log_file, head, sizeof(head) - 1, &got, NULL))
      got = 0;
   head[got] = '\0';
   nl = strchr(head, '\n');
   if (nl != NULL)
      *nl = '\0';
   zero.QuadPart = 0;
   if (!d3d12_log_head_is_open_of(head, D3D12_PLUGIN_LOG_OPEN_PREFIX, pid,
                                  start) &&
       SetFilePointerEx(plugin_log_file, zero, NULL, FILE_BEGIN) &&
       SetEndOfFile(plugin_log_file)) {
      plugin_log_bytes = 0;
      return;
   }
   /* 本进程的文件，或截断失败（保持以前的追加，不覆盖旧行）。 */
   if (!SetFilePointerEx(plugin_log_file, zero, &size, FILE_END) ||
       size.QuadPart < 0)
      size.QuadPart = 0;
   plugin_log_bytes = (size_t)size.QuadPart;
}

/* 正文格式化：超过正文预算时截断并在行末写"..."，与 d3d12_log.c 同一写法。 */
static void
plugin_log_body(char *out, size_t out_size, const char *fmt, va_list ap)
{
   int n = vsnprintf(out, out_size, fmt, ap);

   if (n < 0) {
      out[0] = '\0';
      return;
   }
   if ((size_t)n >= out_size - 1) {
      out[out_size - 4] = '.';
      out[out_size - 3] = '.';
      out[out_size - 2] = '.';
      out[out_size - 1] = '\0';
   }
}

/* 行的前缀（时刻与线程号、级别字母）与行尾换行，格式只有这一处。 */
static void
plugin_log_format_line(char *out, size_t out_size, char level, const char *body)
{
   SYSTEMTIME st;

   GetLocalTime(&st);
   snprintf(out, out_size, "%02u:%02u:%02u.%03u t%lu %c %s\n",
            (unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond,
            (unsigned)st.wMilliseconds, (unsigned long)GetCurrentThreadId(),
            level, body);
}

/* 一行的物理写出：单测钩子优先，其次文件（K、E 立即写盘），打不开时 K、E 退回
 * OutputDebugStringA、V 丢弃。须持锁。 */
static void
plugin_log_write(char level, const char *text)
{
   size_t len = strlen(text);
   DWORD written;

   if (plugin_log_sink != NULL) {
      plugin_log_sink(text, plugin_log_sink_user);
      return;
   }
   if (plugin_log_file != INVALID_HANDLE_VALUE) {
      WriteFile(plugin_log_file, text, (DWORD)len, &written, NULL);
      if (level != 'V')
         FlushFileBuffers(plugin_log_file);
      return;
   }
   if (level != 'V')
      OutputDebugStringA(text);
}

/* 写一行并记字节数，与 d3d12_log.c 的 d3d12_log_line_out 同一口径。须持锁。
 * reserve 非 0 的行（open 行、开关变化行与原因行）可用"上限 + 余量"，其余行
 * （普通关键行、详细行与汇总行）只到上限。每行按当前上限重新判定
 * （d3d12_log_cap_decide）：放不下时写一行说明并记下这时的上限值，同一上限下
 * 这一类的后续行丢弃；上限变了（详细开关打开或关闭）就按新上限重新判定，抬高后
 * 恢复写入。以前写满即永久丢弃（ISS-D12-LOAD-LOG-T557）。 */
static void
plugin_log_line_out(char level, int reserve, const char *body)
{
   char line[D3D12_LOG_LINE_MAX + 1];
   char note[D3D12_LOG_BODY_MAX + 1];
   size_t *marked = reserve ? &plugin_log_reserve_marked : &plugin_log_cap_marked;
   size_t len, limit;

   limit = d3d12_log_line_limit(reserve, plugin_log_cap_active(),
                                plugin_log_reserve_active());
   if (*marked == limit)
      return;
   plugin_log_format_line(line, sizeof(line), level, body);
   len = strlen(line);
   switch (d3d12_log_cap_decide(plugin_log_bytes, len, limit, *marked)) {
   case D3D12_LOG_CAP_WRITE:
      plugin_log_write(level, line);
      plugin_log_bytes += len;
      return;
   case D3D12_LOG_CAP_MARK:
      /* 说明行不计字节、可以超出上限，是这个上限下这一类最后放行的一行。 */
      *marked = limit;
      snprintf(note, sizeof(note),
               reserve ? D3D12_LOG_RESERVE_NOTE : D3D12_LOG_CAP_NOTE,
               (unsigned long long)limit);
      plugin_log_format_line(line, sizeof(line), 'K', note);
      plugin_log_write('K', line);
      return;
   case D3D12_LOG_CAP_DROP:
   default:
      return;
   }
}

/* 第一次写入的初始化：读开关、开文件、写 open 行。open 行带进程号与进程创建时刻
 * （start=），下一次打开同名文件时据此认出是不是本进程写的
 * （plugin_log_open_file）。须持锁。 */
static void
plugin_log_start(void)
{
   char body[D3D12_LOG_BODY_MAX + 1];
   unsigned long pid = (unsigned long)GetCurrentProcessId();
   unsigned long long start = d3d12_log_process_start();

   plugin_log_started = 1;
   plugin_log_verbose_source = plugin_log_verbose_read();
   plugin_log_verbose_on = (plugin_log_verbose_source != D3D12_PLUGIN_SRC_NONE);
   plugin_log_last_check = GetTickCount();
   plugin_log_open_file(pid, start);
   snprintf(body, sizeof(body),
            D3D12_PLUGIN_LOG_OPEN_PREFIX
            "%lu start=%llu verbose=%d (source %s) cap=%llu",
            pid, start, plugin_log_verbose_on,
            plugin_log_source_name(plugin_log_verbose_source),
            (unsigned long long)plugin_log_cap_active());
   plugin_log_line_out('K', 1, body);
}

/* 详细开关每 5 s 复核一次；变化时写一行说明。须持锁。 */
static void
plugin_log_recheck(void)
{
   unsigned long now = GetTickCount();
   int source;
   char body[D3D12_LOG_BODY_MAX + 1];

   if (!d3d12_log_recheck_due(now, plugin_log_last_check))
      return;
   plugin_log_last_check = now;
   source = plugin_log_verbose_read();
   if (source == plugin_log_verbose_source)
      return;
   plugin_log_verbose_source = source;
   plugin_log_verbose_on = (source != D3D12_PLUGIN_SRC_NONE);
   snprintf(body, sizeof(body), "verbose switch %s (source %s), cap=%llu",
            plugin_log_verbose_on ? "on" : "off", plugin_log_source_name(source),
            (unsigned long long)plugin_log_cap_active());
   plugin_log_line_out('K', 1, body);
}

/* 公共写入口：首次初始化、到期复核、写行。原因行（E）与汇总行（K）共用：错误
 * 行走余量，汇总行不走。须持锁。 */
static void
plugin_log_emit(char level, const char *body)
{
   if (!plugin_log_started)
      plugin_log_start();
   plugin_log_recheck();
   plugin_log_line_out(level, level == 'E', body);
}

/* 组织一行正文并按级别写出。level 取 'K'、'E' 或 'V'；详细开关关着时 'V' 整行
 * 丢弃，与 d3d12_log.c 同一口径。 */
static void
plugin_log_v(char level, const char *fmt, va_list ap)
{
   char body[D3D12_LOG_BODY_MAX + 1];

   plugin_log_body(body, sizeof(body), fmt, ap);
   AcquireSRWLockExclusive(&plugin_log_lock);
   if (!plugin_log_started)
      plugin_log_start();
   plugin_log_recheck();
   if (level == 'V' && !plugin_log_verbose_on) {
      ReleaseSRWLockExclusive(&plugin_log_lock);
      return;
   }
   plugin_log_line_out(level, level == 'E', body);
   ReleaseSRWLockExclusive(&plugin_log_lock);
}

void
d3d12_plugin_log(const char *fmt, ...)
{
   va_list ap;

   va_start(ap, fmt);
   plugin_log_v('K', fmt, ap);
   va_end(ap);
}

void
d3d12_plugin_log_verbose(const char *fmt, ...)
{
   va_list ap;

   va_start(ap, fmt);
   plugin_log_v('V', fmt, ap);
   va_end(ap);
}

/* 同一原因只写第一次：计数在锁内加一，第一次之后只累计，不写行。 */
void
d3d12_plugin_log_reason(enum d3d12_plugin_reason id, const char *fmt, ...)
{
   char body[D3D12_LOG_BODY_MAX + 1];
   va_list ap;

   if ((unsigned)id >= D3D12_PLUGIN_REASON_COUNT)
      return;
   va_start(ap, fmt);
   plugin_log_body(body, sizeof(body), fmt, ap);
   va_end(ap);

   AcquireSRWLockExclusive(&plugin_log_lock);
   if (plugin_reason_counts[id]++ != 0) {
      ReleaseSRWLockExclusive(&plugin_log_lock);
      return;
   }
   plugin_log_emit('E', body);
   ReleaseSRWLockExclusive(&plugin_log_lock);
}

void
d3d12_plugin_log_summary(void)
{
   char body[D3D12_LOG_BODY_MAX + 1];
   unsigned i;

   AcquireSRWLockExclusive(&plugin_log_lock);
   for (i = 0; i < D3D12_PLUGIN_REASON_COUNT; i++) {
      if (plugin_reason_counts[i] <= 1)
         continue;
      snprintf(body, sizeof(body), "summary plugin: reason %s: %lu occurrence(s)",
               plugin_reason_names[i], plugin_reason_counts[i]);
      plugin_log_emit('K', body);
   }
   ReleaseSRWLockExclusive(&plugin_log_lock);
}

void
d3d12_plugin_log_set_sink_for_test(d3d12_log_sink_fn sink, void *user)
{
   AcquireSRWLockExclusive(&plugin_log_lock);
   plugin_log_sink = sink;
   plugin_log_sink_user = user;
   ReleaseSRWLockExclusive(&plugin_log_lock);
}

void
d3d12_plugin_log_reset_for_test(void)
{
   AcquireSRWLockExclusive(&plugin_log_lock);
   if (plugin_log_file != INVALID_HANDLE_VALUE) {
      CloseHandle(plugin_log_file);
      plugin_log_file = INVALID_HANDLE_VALUE;
   }
   plugin_log_started = 0;
   plugin_log_bytes = 0;
   plugin_log_verbose_on = 0;
   plugin_log_verbose_source = D3D12_PLUGIN_SRC_NONE;
   plugin_log_last_check = 0;
   plugin_log_cap_marked = 0;
   plugin_log_reserve_marked = 0;
   plugin_log_test_cap = 0;
   plugin_log_test_reserve = 0;
   memset(plugin_reason_counts, 0, sizeof(plugin_reason_counts));
   plugin_log_sink = NULL;
   plugin_log_sink_user = NULL;
   ReleaseSRWLockExclusive(&plugin_log_lock);
}

void
d3d12_plugin_log_set_test_cap_for_test(size_t cap, size_t reserve)
{
   AcquireSRWLockExclusive(&plugin_log_lock);
   plugin_log_test_cap = cap;
   plugin_log_test_reserve = reserve;
   ReleaseSRWLockExclusive(&plugin_log_lock);
}

void
d3d12_plugin_log_expire_recheck_for_test(void)
{
   AcquireSRWLockExclusive(&plugin_log_lock);
   plugin_log_last_check = GetTickCount() - (D3D12_LOG_RECHECK_MS + 1000);
   ReleaseSRWLockExclusive(&plugin_log_lock);
}

/* ---- 插件对象 -------------------------------------------------------------- */

/* 从 D3D12DDI_HCOMPILERDDI 取回插件对象并核魔数。不是本模块建的对象时写原因并
 * 返回 NULL。 */
struct d3d12_plugin *
d3d12_plugin_from_handle(D3D12DDI_HCOMPILERDDI hCompilerDDI, const char *entry)
{
   struct d3d12_plugin *p =
      (struct d3d12_plugin *)hCompilerDDI.pDrvPrivate;

   if (p == NULL || p->magic != D3D12_PLUGIN_MAGIC) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_HANDLE,
         "%s: invalid argument: hCompilerDDI %p does not point to a plugin object "
         "(plugin object %p, magic 0x%08x, expected 0x%08x), return E_INVALIDARG "
         "(0x80070057)",
         entry, (void *)p, (void *)p, p != NULL ? p->magic : 0u,
         D3D12_PLUGIN_MAGIC);
      return NULL;
   }
   return p;
}

HRESULT
d3d12_plugin_compile_device(struct d3d12_plugin *p,
                            struct d3d12_compile_device **out)
{
   HRESULT hr;

   if (p == NULL || out == NULL)
      return E_INVALIDARG;
   *out = NULL;
   if (p->compile_device != NULL) {
      *out = p->compile_device;
      return S_OK;
   }
   if (p->compile_device_tried)
      return p->compile_device_error;

   p->compile_device_tried = 1;
   hr = d3d12_compile_device_create(NULL, &p->compile_device);
   if (FAILED(hr)) {
      p->compile_device_error = hr;
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_DEVICE,
         "plugin object %p (runtime handle %p): cannot build the compile device "
         "on the offline transport, hr 0x%08lx, the capability and format "
         "queries answer this failure from now on",
         (void *)p, p->hRTCompilerDDI.handle, (unsigned long)hr);
      return hr;
   }
   *out = p->compile_device;
   d3d12_plugin_log("plugin object %p: compile device %p built on the offline "
                    "transport (no adapter present)",
                    (void *)p, (void *)p->compile_device);
   return S_OK;
}

/* ---- 版本协商与取表 -------------------------------------------------------- */

static HRESULT APIENTRY
plugin_get_supported_versions(D3D12DDI_HCOMPILERDDI hCompilerDDI,
                              UINT32 *puEntries,
                              UINT64 *pSupportedPluginDDIVersions)
{
   struct d3d12_plugin *p =
      d3d12_plugin_from_handle(hCompilerDDI, "pfnGetSupportedVersions");

   if (p == NULL)
      return E_INVALIDARG;
   if (puEntries == NULL) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_VERSION_OUTPUT_NULL,
         "pfnGetSupportedVersions: invalid argument: plugin object %p "
         "puEntries is NULL, pSupportedPluginDDIVersions is %p, return "
         "E_INVALIDARG (0x80070057)",
         (void *)p, (void *)pSupportedPluginDDIVersions);
      return E_INVALIDARG;
   }
   /* 容量 0：只回个数。容量不足 1 个时能写下的就是 0 个。 */
   if (*puEntries == 0) {
      *puEntries = 1;
      d3d12_plugin_log_verbose("pfnGetSupportedVersions: plugin object %p: count "
                               "query, 1 version (first 0x%016llx)",
                               (void *)p,
                               (unsigned long long)D3D12_PLUGIN_DDI_VERSION);
      return S_OK;
   }
   if (pSupportedPluginDDIVersions == NULL) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_VERSION_OUTPUT_NULL,
         "pfnGetSupportedVersions: invalid argument: plugin object %p "
         "pSupportedPluginDDIVersions is NULL but *puEntries is %u, return "
         "E_INVALIDARG (0x80070057)",
         (void *)p, (unsigned)*puEntries);
      return E_INVALIDARG;
   }
   pSupportedPluginDDIVersions[0] = D3D12_PLUGIN_DDI_VERSION;
   d3d12_plugin_log_verbose("pfnGetSupportedVersions: plugin object %p: wrote 1 "
                            "version 0x%016llx, capacity was %u",
                            (void *)p,
                            (unsigned long long)D3D12_PLUGIN_DDI_VERSION,
                            (unsigned)*puEntries);
   *puEntries = 1;
   return S_OK;
}

static HRESULT APIENTRY
plugin_set_selected_version(D3D12DDI_HCOMPILERDDI hCompilerDDI,
                            UINT64 PluginDDIVersion, UINT64 UsermodeDDIVersion)
{
   struct d3d12_plugin *p =
      d3d12_plugin_from_handle(hCompilerDDI, "pfnSetSelectedVersion");

   if (p == NULL)
      return E_INVALIDARG;
   if (PluginDDIVersion != D3D12_PLUGIN_DDI_VERSION) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_VERSION_UNKNOWN,
         "pfnSetSelectedVersion: invalid argument: plugin object %p: the runtime "
         "selected plugin DDI version 0x%016llx with usermode DDI version "
         "0x%016llx, this plugin reports only 0x%016llx, return E_INVALIDARG "
         "(0x80070057)",
         (void *)p, (unsigned long long)PluginDDIVersion,
         (unsigned long long)UsermodeDDIVersion,
         (unsigned long long)D3D12_PLUGIN_DDI_VERSION);
      return E_INVALIDARG;
   }
   if (p->plugin_ddi_version != 0 &&
       (p->plugin_ddi_version != PluginDDIVersion ||
        p->usermode_ddi_version != UsermodeDDIVersion)) {
      d3d12_plugin_log("pfnSetSelectedVersion: plugin object %p: the selected "
                       "version changed from 0x%016llx/0x%016llx to "
                       "0x%016llx/0x%016llx (plugin/usermode)",
                       (void *)p, (unsigned long long)p->plugin_ddi_version,
                       (unsigned long long)p->usermode_ddi_version,
                       (unsigned long long)PluginDDIVersion,
                       (unsigned long long)UsermodeDDIVersion);
   } else {
      d3d12_plugin_log("pfnSetSelectedVersion: plugin object %p: selected plugin "
                       "DDI version 0x%016llx, usermode DDI version 0x%016llx",
                       (void *)p, (unsigned long long)PluginDDIVersion,
                       (unsigned long long)UsermodeDDIVersion);
   }
   p->plugin_ddi_version = PluginDDIVersion;
   p->usermode_ddi_version = UsermodeDDIVersion;
   return S_OK;
}

/* ---- 取表与回调表 ---------------------------------------------------------- */

static HRESULT APIENTRY
plugin_fill_ddi_table(D3D12DDI_HCOMPILERDDI hCompilerDDI,
                      D3D12DDI_COMPILER_TABLE_TYPE TableType, void *pTable,
                      SIZE_T TableSize)
{
   struct d3d12_plugin *p = d3d12_plugin_from_handle(hCompilerDDI, "pfnFillDDITable");

   if (p == NULL)
      return E_INVALIDARG;
   if (p->plugin_ddi_version == 0) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_VERSION_NOT_SELECTED,
         "pfnFillDDITable: plugin object %p: no plugin DDI version is selected "
         "yet, table type %u, table %p, size %llu, return E_FAIL (0x80004005): "
         "pfnSetSelectedVersion must be called first",
         (void *)p, (unsigned)TableType, pTable,
         (unsigned long long)TableSize);
      return E_FAIL;
   }
   if (pTable == NULL) {
      d3d12_plugin_log_reason(D3D12_PLUGIN_REASON_TABLE_NULL,
                              "pfnFillDDITable: invalid argument: plugin object "
                              "%p, table type %u, pTable is NULL, size %llu, "
                              "return E_INVALIDARG (0x80070057)",
                              (void *)p, (unsigned)TableType,
                              (unsigned long long)TableSize);
      return E_INVALIDARG;
   }

   switch (TableType) {
   case D3D12DDI_COMPILER_TABLE_TYPE_CAPABILITIES:
      if (TableSize != sizeof(D3D12DDI_COMPILER_CAPABILITIES_FUNCS)) {
         d3d12_plugin_log_reason(
            D3D12_PLUGIN_REASON_TABLE_SIZE,
            "pfnFillDDITable: invalid argument: plugin object %p, table type %u "
            "(capabilities), table %p, size %llu, this table is %llu bytes, "
            "return E_INVALIDARG (0x80070057)",
            (void *)p, (unsigned)TableType, pTable,
            (unsigned long long)TableSize,
            (unsigned long long)sizeof(D3D12DDI_COMPILER_CAPABILITIES_FUNCS));
         return E_INVALIDARG;
      }
      memset(pTable, 0, TableSize);
      d3d12_plugin_caps_install(pTable);
      d3d12_plugin_log("pfnFillDDITable: plugin object %p: capability table "
                       "filled (%llu bytes, 7 functions)",
                       (void *)p, (unsigned long long)TableSize);
      return S_OK;
   case D3D12DDI_COMPILER_TABLE_TYPE_COMPILER:
      if (TableSize != sizeof(D3D12DDI_COMPILER_FUNCS)) {
         d3d12_plugin_log_reason(
            D3D12_PLUGIN_REASON_TABLE_SIZE,
            "pfnFillDDITable: invalid argument: plugin object %p, table type %u "
            "(compiler), table %p, size %llu, this table is %llu bytes, return "
            "E_INVALIDARG (0x80070057)",
            (void *)p, (unsigned)TableType, pTable,
            (unsigned long long)TableSize,
            (unsigned long long)sizeof(D3D12DDI_COMPILER_FUNCS));
         return E_INVALIDARG;
      }
      memset(pTable, 0, TableSize);
      d3d12_plugin_compiler_install(pTable);
      d3d12_plugin_log("pfnFillDDITable: plugin object %p: compiler table filled "
                       "(%llu bytes, 9 functions)",
                       (void *)p, (unsigned long long)TableSize);
      return S_OK;
   default:
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_TABLE_TYPE,
         "pfnFillDDITable: invalid argument: plugin object %p, table type %u is "
         "not one of the two tables this plugin fills (0 capabilities, 1 "
         "compiler), table %p, size %llu, return E_INVALIDARG (0x80070057)",
         (void *)p, (unsigned)TableType, pTable,
         (unsigned long long)TableSize);
      return E_INVALIDARG;
   }
}

static HRESULT APIENTRY
plugin_set_callback_ddi_table(D3D12DDI_HCOMPILERDDI hCompilerDDI,
                              D3D12DDI_COMPILER_CALLBACK_TABLE_TYPE TableType,
                              const void *pTable, SIZE_T TableSize)
{
   struct d3d12_plugin *p =
      d3d12_plugin_from_handle(hCompilerDDI, "pfnSetCallbackDDITable");

   if (p == NULL)
      return E_INVALIDARG;
   if (p->plugin_ddi_version == 0) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_VERSION_NOT_SELECTED,
         "pfnSetCallbackDDITable: plugin object %p: no plugin DDI version is "
         "selected yet, callback table type %u, table %p, size %llu, return "
         "E_FAIL (0x80004005): pfnSetSelectedVersion must be called first",
         (void *)p, (unsigned)TableType, pTable,
         (unsigned long long)TableSize);
      return E_FAIL;
   }
   if (pTable == NULL) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_CALLBACK_NULL,
         "pfnSetCallbackDDITable: invalid argument: plugin object %p, callback "
         "table type %u, pTable is NULL, size %llu, return E_INVALIDARG "
         "(0x80070057)",
         (void *)p, (unsigned)TableType, (unsigned long long)TableSize);
      return E_INVALIDARG;
   }
   if (TableType != D3D12DDI_COMPILER_CALLBACK_TABLE_TYPE_CACHE) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_CALLBACK_TYPE,
         "pfnSetCallbackDDITable: invalid argument: plugin object %p, callback "
         "table type %u is not the cache table (0), table %p, size %llu, return "
         "E_INVALIDARG (0x80070057)",
         (void *)p, (unsigned)TableType, pTable,
         (unsigned long long)TableSize);
      return E_INVALIDARG;
   }
   if (TableSize != sizeof(D3D12DDI_COMPILER_CACHE_CALLBACKS)) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_CALLBACK_SIZE,
         "pfnSetCallbackDDITable: invalid argument: plugin object %p, cache "
         "callback table %p, size %llu, this table is %llu bytes, return "
         "E_INVALIDARG (0x80070057)",
         (void *)p, pTable, (unsigned long long)TableSize,
         (unsigned long long)sizeof(D3D12DDI_COMPILER_CACHE_CALLBACKS));
      return E_INVALIDARG;
   }

   memcpy(&p->cache_callbacks, pTable, sizeof(p->cache_callbacks));
   if (p->cache_callbacks.pfnCompilerCacheFindValue == NULL ||
       p->cache_callbacks.pfnCompilerCacheStoreValue == NULL ||
       p->cache_callbacks.pfnCompilerCacheSetObjectValueKeys == NULL) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_CALLBACK_FUNCS,
         "pfnSetCallbackDDITable: invalid argument: plugin object %p, cache "
         "callback table has a null function: find %p, store %p, set object "
         "value keys %p (all three must be callable), size %llu, return "
         "E_INVALIDARG (0x80070057)",
         (void *)p, (void *)p->cache_callbacks.pfnCompilerCacheFindValue,
         (void *)p->cache_callbacks.pfnCompilerCacheStoreValue,
         (void *)p->cache_callbacks.pfnCompilerCacheSetObjectValueKeys,
         (unsigned long long)TableSize);
      memset(&p->cache_callbacks, 0, sizeof(p->cache_callbacks));
      return E_INVALIDARG;
   }
   p->cache_callbacks_set = 1;
   d3d12_plugin_log("pfnSetCallbackDDITable: plugin object %p: cache callback "
                    "table stored (%llu bytes): find %p, store %p, set object "
                    "value keys %p",
                    (void *)p, (unsigned long long)TableSize,
                    (void *)p->cache_callbacks.pfnCompilerCacheFindValue,
                    (void *)p->cache_callbacks.pfnCompilerCacheStoreValue,
                    (void *)p->cache_callbacks.pfnCompilerCacheSetObjectValueKeys);
   return S_OK;
}

/* ---- 打开与销毁 ------------------------------------------------------------ */

static VOID APIENTRY
plugin_destroy_ddi(D3D12DDI_HCOMPILERDDI hCompilerDDI)
{
   struct d3d12_plugin *p =
      (struct d3d12_plugin *)hCompilerDDI.pDrvPrivate;

   if (p == NULL || p->magic != D3D12_PLUGIN_MAGIC) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_HANDLE,
         "pfnDestroyCompilerDDI: invalid argument: hCompilerDDI %p does not point "
         "to a plugin object (plugin object %p, magic 0x%08x, expected 0x%08x), "
         "nothing is destroyed",
         (void *)p, (void *)p, p != NULL ? p->magic : 0u, D3D12_PLUGIN_MAGIC);
      return;
   }

   d3d12_plugin_log("pfnDestroyCompilerDDI: plugin object %p closing (runtime "
                    "handle %p, selected plugin DDI version 0x%016llx, usermode "
                    "DDI version 0x%016llx, cache callbacks %s, compile device "
                    "%p)",
                    (void *)p, p->hRTCompilerDDI.handle,
                    (unsigned long long)p->plugin_ddi_version,
                    (unsigned long long)p->usermode_ddi_version,
                    p->cache_callbacks_set ? "set" : "not set",
                    (void *)p->compile_device);
   if (p->compile_device != NULL) {
      d3d12_compile_device_destroy(p->compile_device);
      d3d12_plugin_log("pfnDestroyCompilerDDI: plugin object %p: compile device "
                       "%p torn down (the offline allocation count is in the "
                       "tear-down line)",
                       (void *)p, (void *)p->compile_device);
   }
   d3d12_plugin_log_summary();
   p->magic = 0;
   free(p);
}

/* 导出的唯一入口。ShaderCompilerPlugin.md：IHV 把本函数以 "D3D12OpenCompilerDDI" 的名字从插件
 * DLL 导出。APIENTRY 在 32 位上带修饰，导出表按 d3d12umd.def.in 的同一写法写。 */
HRESULT APIENTRY
D3D12OpenCompilerDDI(D3D12DDIARG_COMPILER_OPEN_DDI *pOpenDDIArg)
{
   struct d3d12_plugin *p;

   if (pOpenDDIArg == NULL) {
      d3d12_plugin_log_reason(D3D12_PLUGIN_REASON_OPEN_ARGS,
                              "D3D12OpenCompilerDDI: invalid argument: open "
                              "arguments are NULL, nothing is opened, return "
                              "E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   if (pOpenDDIArg->pDDIFuncs == NULL) {
      d3d12_plugin_log_reason(D3D12_PLUGIN_REASON_OPEN_ARGS,
                              "D3D12OpenCompilerDDI: invalid argument: open "
                              "arguments %p: pDDIFuncs is NULL (the runtime "
                              "handle is %p), nothing is opened, return "
                              "E_INVALIDARG (0x80070057)",
                              (void *)pOpenDDIArg,
                              pOpenDDIArg->hRTCompilerDDI.handle);
      return E_INVALIDARG;
   }

   p = calloc(1, sizeof(*p));
   if (p == NULL) {
      d3d12_plugin_log_reason(D3D12_PLUGIN_REASON_OPEN_MEMORY,
                              "D3D12OpenCompilerDDI: out of memory for the "
                              "%llu-byte plugin object (runtime handle %p), "
                              "return E_OUTOFMEMORY (0x8007000e)",
                              (unsigned long long)sizeof(*p),
                              pOpenDDIArg->hRTCompilerDDI.handle);
      return E_OUTOFMEMORY;
   }
   p->magic = D3D12_PLUGIN_MAGIC;
   p->hRTCompilerDDI = pOpenDDIArg->hRTCompilerDDI;

   pOpenDDIArg->hCompilerDDI.pDrvPrivate = p;
   pOpenDDIArg->pDDIFuncs->pfnDestroyCompilerDDI = plugin_destroy_ddi;
   pOpenDDIArg->pDDIFuncs->pfnGetSupportedVersions =
      plugin_get_supported_versions;
   pOpenDDIArg->pDDIFuncs->pfnSetSelectedVersion = plugin_set_selected_version;
   pOpenDDIArg->pDDIFuncs->pfnFillDDITable = plugin_fill_ddi_table;
   pOpenDDIArg->pDDIFuncs->pfnSetCallbackDDITable =
      plugin_set_callback_ddi_table;

   d3d12_plugin_log("D3D12OpenCompilerDDI: plugin object %p opened for runtime "
                    "handle %p, reports 1 plugin DDI version 0x%016llx, "
                    "compiler version 0x%016llx, adapter family ABI version %llu",
                    (void *)p, p->hRTCompilerDDI.handle,
                    (unsigned long long)D3D12_PLUGIN_DDI_VERSION,
                    (unsigned long long)d3d12_asd_compiler_version(),
                    (unsigned long long)d3d12_asd_abi_version());
   return S_OK;
}
