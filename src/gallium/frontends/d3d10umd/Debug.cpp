#include "Debug.h"
#include "UmdPolicy.h"
#include "UmdLogOpen.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <signal.h>
#include <intrin.h>

using namespace d3d10umd_policy;


#if MESA_DEBUG

unsigned st_debug = 0;

static const
struct debug_named_value st_debug_flags[] = {
   {"oldtexops", ST_DEBUG_OLD_TEX_OPS, "oldtexops"},
   {"tgsi", ST_DEBUG_TGSI, "tgsi"},
   DEBUG_NAMED_VALUE_END
};
void
st_debug_parse(void)
{
   st_debug = debug_get_flags_option("ST_DEBUG", st_debug_flags, st_debug);
}

#endif


/*
 * 入口日志：DebugPrintf 另外追加到 C:\rock5t\tmp\d3d10umd-<pid>.log。该目录由
 * 开发板的测试程序创建；目录不存在（例如在 PC 上直接运行烟测程序）或进程
 * 没有写权限时文件日志关闭，只保留 OutputDebugStringA，并经它写一行打开失败的
 * 路径与 GetLastError（UmdLogOpen.h）。日志写入失败不得使 D3D 用户态驱动
 * 失败。
 *
 * 日志常驻口径：
 *   - DebugPrintf = 关键行 / 错误行，缺省就写（已有的显式调用都是一次性或
 *     已限频的；不限频的热路径调用——每个 DDI 入口一行——走下面的
 *     DebugPrintfV）。
 *   - DebugPrintfV = 详细行，只在详细开关打开时写：开关文件 C:\rock5t\tmp\
 *     rk_umd_verbose.txt 存在，或环境变量 RK_UMD_VERBOSE=1；进程内每 5 s 复核
 *     一次，所以对已在运行的 dwm 也能开关，不用重启。详细开关打开后，诊断行
 *     仍按上述口径写。
 *   - 每个日志文件有大小上限（UmdPolicy.h：缺省 1 MiB、详细 64 MiB）：到顶写
 *     一行说明，其后的行丢弃；崩溃现场（abort 钩子的报告）不受限。文件已存在
 *     时先认文件头（d3d10umd_log_prepare）：是本进程写的（同一进程里本 DLL
 *     重新装载）才追加，上限从现有大小起算；否则是进程号被复用、旧进程留下的
 *     文件，截断重写，上限从 0 起算。
 *   - 采样口径（d3d10umd_log_slot）：前 3 条全打，之后详细每 60 条、缺省每
 *     1024 条一条。
 *
 * WriteFile 没有用户态缓冲，进程崩溃不丢行，但整机蓝屏丢的是还没被惰性写回
 * 的系统缓存。因此关键行（DebugPrintf）、模式切换说明与到顶说明要落盘
 * （FlushFileBuffers），口径见 UmdPolicy.h 的 KeyLineFlushDue：缺省每 1000 ms
 * 最多落盘一次，零星的关键行仍是写完即落盘，成串的行合并成一次。逐行落盘在
 * 开发板太慢：D3D11 运行时建设备时的格式问答一个进程写几百行关键行，
 * vkCreateSwapchainKHR 第一条链开发板实测 7.47～15.2 s 的空档就落在这一段
 * （PC 实测 FILE_APPEND_DATA 句柄上 FlushFileBuffers 不被拒，200 次平均 0.25 ms，
 * 开发板没有这一读数）。逐行落盘留作排查整机蓝屏的开关：环境变量
 * RK_UMD_LOG_FLUSH=each 或文件 C:\rock5t\tmp\rk_umd_log_flush_each.txt，与详细
 * 开关一起每 5 s 复核。文件头写完即落盘；崩溃现场写完一律落盘（不按口径）。
 * 详细行（DebugPrintfV）不刷——开了详细开关是每个 DDI 入口一行，刷不起。落盘
 * 不改变口径、采样与上限。落盘的次数与用时按进程累计，由
 * d3d10umd_log_flush_stats 写一行（运行时认下第一台设备时写，Device.cpp）。
 */
static INIT_ONCE g_x1log_once = INIT_ONCE_STATIC_INIT;
static HANDLE g_x1log_file = INVALID_HANDLE_VALUE;
static char g_x1log_path[MAX_PATH];   /* stderr 重定向用（assert 消息，见下） */

static volatile LONG64 g_x1log_bytes;       /* 文件现有字节数（含追加前已有的） */
static volatile LONG g_x1log_marker;        /* "到顶说明"是否已写 */
static volatile LONG g_x1log_verbose;       /* 详细开关的缓存值 */
static volatile LONG64 g_x1log_vcheck;      /* 上次复核的 GetTickCount64（0 = 从未） */

/* 关键行落盘的口径与统计（文件头）。计数竞争只差一两次，只作诊断。 */
static volatile LONG g_x1log_flush_each;      /* 逐行落盘开关的缓存值（KeyFlushMode） */
static volatile LONG64 g_x1log_last_flush;    /* 上次落盘完成的 GetTickCount64（0 = 还没落盘过） */
static volatile LONG g_x1log_key_lines;       /* 写进文件的关键行数（不含文件头） */
static volatile LONG g_x1log_flushes;         /* 落盘次数（含文件头那一次） */
static volatile LONG64 g_x1log_flush_us;      /* 落盘合计微秒 */
static volatile LONG64 g_x1log_flush_max_us;  /* 最慢一次落盘的微秒数 */
static ULONGLONG g_x1log_open_tick;           /* 打开日志文件时的 GetTickCount64（统计行算经过的毫秒） */

/* 逐行落盘开关的现值：环境变量与开关文件两处都读（KeyFlushModeFor）。值超长时
 * GetEnvironmentVariableA 不填缓冲只回所需长度，按没设处理。 */
static KeyFlushMode
x1log_flush_mode_read(void)
{
   char v[8];
   DWORD n = GetEnvironmentVariableA(D3D10UMD_LOG_FLUSH_SWITCH_ENV, v, sizeof v);

   return KeyFlushModeFor((n > 0 && n < sizeof v) ? v : NULL,
                          GetFileAttributesA(D3D10UMD_LOG_FLUSH_EACH_PATH));
}

/* 落盘一次，把用时记进统计；调用方已判过要落盘。用时取 QueryPerformanceCounter，
 * 落盘完成的时刻记作下一次判间隔的起点。 */
static void
x1log_flush_timed(void)
{
   LARGE_INTEGER t0, t1, freq;
   LONG64 us = 0;

   QueryPerformanceCounter(&t0);
   FlushFileBuffers(g_x1log_file);
   QueryPerformanceCounter(&t1);
   if (QueryPerformanceFrequency(&freq) && freq.QuadPart > 0) {
      us = (LONG64)((t1.QuadPart - t0.QuadPart) * 1000000 / freq.QuadPart);
   }

   InterlockedIncrement(&g_x1log_flushes);
   InterlockedAdd64(&g_x1log_flush_us, us);
   for (LONG64 prev = g_x1log_flush_max_us; us > prev;) {
      LONG64 seen = InterlockedCompareExchange64(&g_x1log_flush_max_us, us, prev);
      if (seen == prev) {
         break;
      }
      prev = seen;
   }

   ULONGLONG now = GetTickCount64();
   InterlockedExchange64(&g_x1log_last_flush, (LONG64)(now ? now : 1));
}

/* 一行要落盘的行写进文件之后：计数，按口径决定这次落不落盘。 */
static void
x1log_key_written(void)
{
   const LONG64 last = g_x1log_last_flush;
   const KeyFlushMode mode = g_x1log_flush_each ? KEY_FLUSH_EACH : KEY_FLUSH_INTERVAL;

   InterlockedIncrement(&g_x1log_key_lines);
   if (KeyLineFlushDue(mode, last != 0, GetTickCount64(), (unsigned long long)last)) {
      x1log_flush_timed();
   }
}

/* 环境变量恰为 want（如 "1"）；值超长时 GetEnvironmentVariableA 不填缓冲
 * 只回所需长度，按"不等"处理。 */
static bool
x1env_is(const char *name, const char *want)
{
   char v[8];
   DWORD n = GetEnvironmentVariableA(name, v, sizeof v);
   return n > 0 && n < sizeof v && strcmp(v, want) == 0;
}

/* 本进程的创建时刻：GetProcessTimes 的 FILETIME（100 ns 为单位），取不到时为 0。
 * 与进程号一起写进文件头（第三行的 process start=），是本进程在日志文件里的标识
 * （进程号会被复用，创建时刻不会）。 */
static unsigned long long
x1log_process_start(void)
{
   FILETIME created, exited, kernel, user;

   if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) {
      return 0;
   }
   return ((unsigned long long)created.dwHighDateTime << 32) | created.dwLowDateTime;
}

/*
 * 打开日志文件之前认文件头：按读写短暂打开 path（不在时新建），读文件开头，
 * 是本进程写的文件头（UmdLogOpen.h 的 d3d10umd_log_head_is_self：进程号与
 * process start= 都相同，同一进程里本 DLL 卸载后重新装载）时不动；否则是进程号
 * 被复用、旧进程留下的文件，截断到 0。以前一律追加：新进程的段落接在同进程号旧
 * 进程的整段后面，按进程号读日志的判据会读到别的进程的行。
 * 判完关掉这个句柄，日志照旧以 FILE_APPEND_DATA 打开：stderr 重定向
 * （freopen "a"）也写这份文件，追加句柄的每次写都落在文件末尾，不会盖掉别的
 * 句柄刚写的行。共享方式与日志句柄相同。
 * 返回 1：接在本进程的旧段后面写；0：文件从空开始（新建、空文件，或旧进程的
 * 文件已截断）；-1：打不开读写句柄或截断失败，照以前追加。
 * x1log_open 与单测（Debug_test.cpp，真写临时目录）调用。
 */
extern "C" int
d3d10umd_log_prepare(const char *path, unsigned long pid, unsigned long long start)
{
   /* 文件头三行最长约 2 * MAX_PATH + 700 字节（见 x1log_open 的 hdr） */
   char head[2 * MAX_PATH + 1024];
   DWORD got = 0;
   LARGE_INTEGER zero;
   int ret;
   HANDLE h = CreateFileA(path,
                          GENERIC_READ | GENERIC_WRITE,
                          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          NULL,
                          OPEN_ALWAYS,
                          FILE_ATTRIBUTE_NORMAL,
                          NULL);

   if (h == INVALID_HANDLE_VALUE) {
      return -1;
   }
   if (!ReadFile(h, head, (DWORD)(sizeof head - 1), &got, NULL)) {
      got = 0;
   }
   head[got] = '\0';
   if (got > 0 && d3d10umd_log_head_is_self(head, pid, start)) {
      ret = 1;
   } else {
      zero.QuadPart = 0;
      ret = (SetFilePointerEx(h, zero, NULL, FILE_BEGIN) && SetEndOfFile(h)) ? 0 : -1;
   }
   CloseHandle(h);
   return ret;
}

static BOOL CALLBACK
x1log_open(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
   char path[MAX_PATH];
   char exe[MAX_PATH];
   /* 进程路径（MAX_PATH）、追加说明（app，192）与三行固定文字（含两条开关路径与
    * process start=，约 440）；放不下时 _snprintf 回负值，整个文件头就不写了，
    * 所以留足余量 */
   char hdr[2 * MAX_PATH + 700];
   DWORD written;
   int len;
   LARGE_INTEGER size;
   SYSTEMTIME now;
   ULONGLONG up_ms;
   char app[192];
   const unsigned long pid = (unsigned long)GetCurrentProcessId();
   const unsigned long long start = x1log_process_start();
   int prep;

   (void)once; (void)param; (void)ctx;

   _snprintf(path, sizeof path, "C:\\rock5t\\tmp\\d3d10umd-%lu.log", pid);
   path[sizeof path - 1] = '\0';
   memcpy(g_x1log_path, path, sizeof g_x1log_path);

   prep = d3d10umd_log_prepare(path, pid, start);
   g_x1log_file = CreateFileA(path,
                              FILE_APPEND_DATA,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              NULL,
                              OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL,
                              NULL);
   if (g_x1log_file == INVALID_HANDLE_VALUE) {
      /* 目录不存在或没有写权限（例如浏览器 GPU 沙箱里的进程）：日志只剩
       * OutputDebugStringA。写一行路径与 GetLastError，调试输出里能分清是
       * 哪一种；本函数经 InitOnce 每进程只运行一次，这一行也只写一次。 */
      char note[2 * MAX_PATH + 160];
      unsigned long error = (unsigned long)GetLastError();

      if (umd_log_open_fail_text(note, sizeof note, "d3d10umd", path, error,
                                 "all lines go to OutputDebugStringA only") != 0) {
         OutputDebugStringA(note);
      }
      return TRUE;
   }

   /* 接在已有文件后面写（本进程的旧段，或认不了文件头时照旧追加）时从现有大小
    * 起算上限；FILE_APPEND_DATA 句柄没有 FILE_READ_ATTRIBUTES 时 GetFileSizeEx
    * 可能被拒，那就按 0 起算。 */
   if (GetFileSizeEx(g_x1log_file, &size)) {
      g_x1log_bytes = size.QuadPart;
   }

   /* 落盘口径在写文件头之前读：头里写明本进程按哪一种落盘 */
   g_x1log_flush_each = x1log_flush_mode_read() == KEY_FLUSH_EACH ? 1 : 0;

   exe[0] = '\0';
   GetModuleFileNameA(NULL, exe, sizeof exe);
   exe[sizeof exe - 1] = '\0';
   /* 每段一个文件头：第一行进程号与 exe（开发板脚本按它认段落），第三行开段
    * 时间、tick（与 abort 钩子的 tick 同一时基）与进程创建时刻（process start=，
    * 下一次打开同名文件时据此认出是不是本进程写的，见 d3d10umd_log_prepare）。
    * 接在已有内容后面写时注明字节数与前面是谁的段落。 */
   GetLocalTime(&now);
   up_ms = GetTickCount64();
   g_x1log_open_tick = up_ms;
   app[0] = '\0';
   if (g_x1log_bytes > 0) {
      _snprintf(app, sizeof app,
                "; appended to an existing file of %lld B: sections above are %s",
                (long long)g_x1log_bytes,
                prep == 1 ? "earlier loads of this driver in this process"
                          : "maybe older processes with this pid (the file "
                            "could not be checked or truncated)");
      app[sizeof app - 1] = '\0';
   }
   len = _snprintf(hdr, sizeof hdr,
                   D3D10UMD_LOG_HEAD_PREFIX "%lu, process %s\n"
                   "=== log mode: key lines only, %llu B cap (verbose: file %s or "
                   "RK_UMD_VERBOSE=1, %llu B cap); key lines flushed to disk %s "
                   "(each key line: %s=each or file %s)\n"
                   D3D10UMD_LOG_START_LINE "%04u-%02u-%02u %02u:%02u:%02u local, tick %lu "
                   "(uptime %llu s)" D3D10UMD_LOG_PROCESS_START "%llu%s\n",
                   pid, exe,
                   (unsigned long long)LogCapBytes(false),
                   D3D10UMD_VERBOSE_SWITCH_PATH,
                   (unsigned long long)LogCapBytes(true),
                   KeyFlushModeName(g_x1log_flush_each ? KEY_FLUSH_EACH
                                                       : KEY_FLUSH_INTERVAL),
                   D3D10UMD_LOG_FLUSH_SWITCH_ENV, D3D10UMD_LOG_FLUSH_EACH_PATH,
                   now.wYear, now.wMonth, now.wDay,
                   now.wHour, now.wMinute, now.wSecond,
                   (unsigned long)(DWORD)up_ms, up_ms / 1000, start, app);
   if (len > 0) {
      hdr[sizeof hdr - 1] = '\0';
      len = (int)strlen(hdr);
      WriteFile(g_x1log_file, hdr, (DWORD)len, &written, NULL);
      InterlockedAdd64(&g_x1log_bytes, (LONG64)written);
      /* 文件头一律即时落盘，也是本进程按口径判间隔的起点 */
      x1log_flush_timed();
   }
   return TRUE;
}

/* 不查上限、不查开关的底层追加（模式切换说明、到顶说明、崩溃现场都走它）。
 * key = 要落盘的行（关键行、模式切换与到顶说明），按文件头的口径落盘；崩溃现场
 * 自己在写完后落盘。失败无所谓（日志不能拖垮 D3D 用户态驱动）。 */
static void
x1log_raw(const char *buf, bool key = false)
{
   InitOnceExecuteOnce(&g_x1log_once, x1log_open, NULL, NULL);
   if (g_x1log_file != INVALID_HANDLE_VALUE) {
      DWORD written = 0;
      WriteFile(g_x1log_file, buf, (DWORD)strlen(buf), &written, NULL);
      InterlockedAdd64(&g_x1log_bytes, (LONG64)written);
      if (key) {
         x1log_key_written();
      }
   }
}

/* 详细开关：缓存值，每 LOG_VERBOSE_RECHECK_MS 复核一次文件 / 环境变量。
 * 调用方在每个详细行前都会问，所以快路径只有一次 GetTickCount64 比较。 */
extern "C" int
d3d10umd_log_verbose(void)
{
   ULONGLONG now = GetTickCount64();
   LONG64 last = g_x1log_vcheck;

   if (last == 0 || now - (ULONGLONG)last >= LOG_VERBOSE_RECHECK_MS) {
      LONG on, prev;

      InterlockedExchange64(&g_x1log_vcheck, (LONG64)(now ? now : 1));
      on = (x1env_is("RK_UMD_VERBOSE", "1") ||
            SwitchAttrsEnabled(GetFileAttributesA(D3D10UMD_VERBOSE_SWITCH_PATH)))
              ? 1 : 0;
      prev = InterlockedExchange(&g_x1log_verbose, on);
      if (on != prev && (last != 0 || on)) {
         /* 第一次复核且为关：不记（缺省口径）；其余切换记一行 */
         x1log_raw(on ? "=== log mode: verbose ON\n" : "=== log mode: verbose off\n",
                   true);
      }

      /* 逐行落盘开关同一次复核：对已在运行的 dwm 也能开关。第一次复核不比较
       * （初值由打开日志文件时的 x1log_open 读定），之后变了记一行 */
      if (last != 0) {
         const LONG each = x1log_flush_mode_read() == KEY_FLUSH_EACH ? 1 : 0;
         if (InterlockedExchange(&g_x1log_flush_each, each) != each) {
            x1log_raw(each ? "=== key lines: flushed to disk after each key line\n"
                           : "=== key lines: flushed to disk at most once per 1000 ms\n",
                      true);
         }
      }
   }
   return g_x1log_verbose != 0;
}

extern "C" int
d3d10umd_log_slot(unsigned *counter)
{
   return SampleSlot(counter, d3d10umd_log_verbose() != 0) ? 1 : 0;
}

/* 带上限的追加（DebugPrintf / DebugPrintfV 用）。到顶：写一次说明，其后丢弃；
 * 打开详细开关使上限抬高后自动恢复写入。key = 关键行（DebugPrintf），写完
 * 即落盘；详细行不刷。 */
static void
x1log_write(const char *buf, bool key)
{
   InitOnceExecuteOnce(&g_x1log_once, x1log_open, NULL, NULL);
   if (g_x1log_file != INVALID_HANDLE_VALUE) {
      bool verbose = d3d10umd_log_verbose() != 0;
      unsigned long long cap = LogCapBytes(verbose);
      size_t len = strlen(buf);

      switch (CapDecide((unsigned long long)g_x1log_bytes, len, cap,
                        g_x1log_marker != 0)) {
      case CAP_WRITE:
         g_x1log_marker = 0;
         x1log_raw(buf, key);
         break;
      case CAP_WRITE_MARKER: {
         char m[160];
         g_x1log_marker = 1;
         _snprintf(m, sizeof m,
                   "=== log capped at %llu B; further lines dropped (verbose switch "
                   "raises the cap)\n", cap);
         m[sizeof m - 1] = '\0';
         x1log_raw(m, true);
         break;
      }
      case CAP_DROP:
         break;
      }
   }
}


/*
 * abort / assert 钩子：dwm 在本驱动上以 0xc0000409 在 ucrtbase 中崩溃（每
 * 8~9 秒一次，WER minidump 抓不到），让开发板直接看到现场。
 *
 * 链路：本构建 buildtype=debugoptimized、b_ndebug=if-release → NDEBUG 未
 * 定义，assert() / UNREACHABLE / assume（util/macros.h：后两者都展开 assert）
 * 全部活跃，失败走 _wassert → abort() → raise(SIGABRT) →
 * __fastfail(FAST_FAIL_FATAL_APP_EXIT) = 0xc0000409 [推断：异常码属 fail-fast
 * 家族]。CRT 无效参数（_invalid_parameter 默认处理）同样直接 __fastfail。
 * __fastfail 进程内拦不住，所以赶在它前面挂钩子：SIGABRT（signal）、invalid
 * parameter（_set_invalid_parameter_handler，ucrtbase 有导出）、纯虚调用
 * （_set_purecall_handler）。
 *
 * 作用域与生命周期：
 * - 混合 CRT（cross/aarch64-clangcl.txt：/MT + ucrt.lib）下 signal /
 *   _set_invalid_parameter_handler / _set_error_mode / stderr 都是 ucrtbase
 *   的进程级状态；_set_purecall_handler 在静态 vcruntime 里，只管本 DLL。
 *   std::set_terminate 在 _HAS_EXCEPTIONS=0 下是返回 nullptr 的空桩
 *   （MSVC <exception>），不生效。
 * - 只在放行（ACCEPT）的进程里装（X3Smoke.cpp d3d10umd_process_allowed 调
 *   d3d10umd_abort_hooks_ensure），REJECT 的进程不改任何进程级状态。
 * - 装的同时把本 DLL 钉住（GET_MODULE_HANDLE_EX_FLAG_PIN）：运行时会卸载
 *   重载 UMD（d3d10umd-1804.log:33-35，同一 pid 两个日志头），不钉的话
 *   ucrtbase 里的处理函数指针在卸载后悬空。
 * - 日志没开（C:\rock5t\tmp 不在）不装：写不出现场还会把崩溃事件吞掉。
 * - 进程已有的 invalid parameter 处理保留（不覆盖，那是它要"继续跑"的口径）；
 *   已有的 SIGABRT 处理（d3d11probe 的 on_abort → exit 10）写完栈后链过去。
 * - 收尾 __fastfail（与原崩溃同一终止方式：0xc0000409、WER 事件照有，出错
 *   模块变成本 DLL = 钩子跑过），不用 _exit(3)：_exit 走 ExitProcess，
 *   其它线程被杀在锁里时各模块的 DLL_PROCESS_DETACH 可能挂死。
 *
 * 触发时把消息 + RtlCaptureStackBackTrace 的模块 / 偏移栈写进进程日志
 * （`d3d10umd-<pid>.log`）。assert 的表达式 / 文件 / 行号没有用户回调可拿
 * （_CrtSetReportHookW2 不在 release ucrtbase 的导出表），_wassert 只写
 * stderr。装钩子时把本 DLL 导入表里的 `_wassert` 换成下面的
 * x1wassert_logged：断言发生时先按需写一行到进程日志，再原样调用 ucrtbase
 * 的 _wassert（stderr 有可见去处时文本仍走那里，abort / SIGABRT 的链路不变）。
 * 是否另写一行：
 *   - stderr 已经重定向进本日志（点名放行的无 stderr 进程，见下）→ 不另写，
 *     文本由 _wassert 自己落进日志；
 *   - stderr 是控制台（FILE_TYPE_CHAR）或管道（FILE_TYPE_PIPE，probe 经 ssh）
 *     → 不另写，文本仍进它自己的 stderr，行为与不截断言时相同；
 *   - 其余：没有 stderr 的进程（GetStdHandle 为空或 FILE_TYPE_UNKNOWN），以及
 *     按通配放行、stderr 被运行脚本的 `2>&1` 重定向成普通文件的 GUI 示例
 *     （FILE_TYPE_DISK）→ 另写一行，位置在 abort 钩子的 ABORT 段之前。后一
 *     种进程的 stderr 虽然有句柄，文本只落在脚本的程序输出文件里，进程日志
 *     的崩溃记录缺这一段；把它的 stderr 整个重定向会把不限量的应用 stderr
 *     带进日志上限之外，所以只截断言这一行。
 * 只换本 DLL 的导入表项，别的模块（d3d9.dll、应用）的 _wassert 不受影响；
 * 一次断言只写一行，ABORT 段不再重复表达式。点名放行、stderr 无效时仍把
 * stderr freopen 成进程日志（CRT "a" 模式是先定位到尾再写，和本日志的
 * FILE_APPEND_DATA 句柄并发写时极少数情况下会互相覆盖，可接受）。
 * _set_error_mode(_OUT_TO_STDERR) 则一律设（不限于重定向分支；详见
 * x1abort_hooks_open 的说明）。
 *
 * 缺省开；RK_UMD_NOABORTHOOK=1 关闭；RK_UMD_TESTABORT=1 装完立刻 abort()
 * 一次、=2 走 assert(0)（PC 自测钩子用，缺省关）。
 */

static volatile LONG g_x1abort_busy;

/* CRT-free 追加：钩子上下文里不再进 CRT（invalid parameter 可能就是 CRT
 * 报的，再调 CRT 格式化会递归）。 */
static char *
x1append_str(char *p, char *end, const char *s)
{
   while (p < end - 1 && *s) {
      *p++ = *s++;
   }
   return p;
}

static char *
x1append_hex(char *p, char *end, uintptr_t v)
{
   static const char digits[] = "0123456789abcdef";
   char tmp[2 * sizeof(uintptr_t)];
   unsigned n = 0;

   do {
      tmp[n++] = digits[v & 0xf];
      v >>= 4;
   } while (v);
   while (n > 0 && p < end - 1) {
      *p++ = tmp[--n];
   }
   return p;
}

static char *
x1append_u32(char *p, char *end, unsigned v)
{
   char tmp[10];
   unsigned n = 0;

   do {
      tmp[n++] = (char)('0' + v % 10);
      v /= 10;
   } while (v);
   while (n > 0 && p < end - 1) {
      *p++ = tmp[--n];
   }
   return p;
}

static char *
x1append_wstr(char *p, char *end, const wchar_t *s)
{
   /* invalid_parameter 的参数是宽字符；非 ASCII 换 '?'（表达式本来就是英文） */
   while (p < end - 1 && s && *s) {
      *p++ = (*s >= 32 && *s < 127) ? (char)*s : '?';
      s++;
   }
   return p;
}

/*
 * assert 文本进进程日志（没有可见 stderr 的进程）。
 *
 * release ucrtbase 没有 _CrtSetReportHook2 / _CrtSetReportW2 可拿（不在导出表），
 * assert 的表达式 / 文件 / 行号只经 _wassert 写 stderr。本 DLL 的断言都通过
 * 导入表里的 `_wassert` 进 ucrtbase，装钩子时把该导入表项换成
 * x1wassert_logged：先按需写一行到进程日志，再调用原函数（链路与判据见文件
 * 头的说明）。
 *
 * d3d10umd_assert_text_to_x1 决定是否另写一行；Debug_test.cpp 按这几个取值
 * 校验（没有 stderr / 普通文件 / 控制台 / 管道 / 已重定向进日志五种）。
 */
extern "C" int
d3d10umd_assert_text_to_x1(unsigned stderr_file_type, int stderr_redirected)
{
   if (stderr_redirected) {
      return 0;
   }
   if (stderr_file_type == FILE_TYPE_CHAR || stderr_file_type == FILE_TYPE_PIPE) {
      return 0;
   }
   return 1;
}

/* 断言行：字段与 ucrtbase 的 "Assertion failed: <表达式>, file <文件>, line <行>"
 * 同一组，便于与应用输出、事件日志对照。调用方给缓冲区，返回写入的字节数
 *（0 = 缓冲区太小）；表达式 / 文件里的非 ASCII 字符换成 '?'。 */
extern "C" unsigned
d3d10umd_assert_log_line(char *buf, unsigned size, const wchar_t *expression,
                         const wchar_t *file, unsigned line)
{
   char *p, *end;

   if (!buf || size < 2) {
      return 0;
   }
   p = buf;
   end = buf + size - 1;
   p = x1append_str(p, end, "\n=== d3d10umd assert: expr '");
   p = x1append_wstr(p, end, expression);
   p = x1append_str(p, end, "' file '");
   p = x1append_wstr(p, end, file);
   p = x1append_str(p, end, "' line ");
   p = x1append_u32(p, end, line);
   p = x1append_str(p, end, "\n");
   *p = '\0';
   return (unsigned)(p - buf);
}

typedef void (__cdecl *x1wassert_fn)(const wchar_t *expression,
                                     const wchar_t *file, unsigned line);
static x1wassert_fn g_x1wassert_orig;
static volatile LONG g_x1assert_extra;   /* 1 = 本进程要另写一行（见上） */

/* ucrtbase 的 _wassert 替身：按需写进程日志一行，再交给原函数（写 stderr 后
 * abort）。日志在装钩子时已经打开，这里不进 CRT 格式化。 */
static void __cdecl
x1wassert_logged(const wchar_t *expression, const wchar_t *file, unsigned line)
{
   if (g_x1assert_extra) {
      char buf[512];

      if (d3d10umd_assert_log_line(buf, (unsigned)sizeof buf,
                                   expression, file, line)) {
         x1log_raw(buf, true);
      }
   }
   if (g_x1wassert_orig) {
      g_x1wassert_orig(expression, file, line);
   }
   abort();   /* 原函数按契约不返回；真返回时与原终点相同 */
}

/* 把本 DLL 导入表里的 `_wassert` 换成 x1wassert_logged。导入描述符与 thunk
 * 数组在只读节里，改之前临时放开写权限。找不到该项（静态链接的 CRT）时
 * 返回 false，由调用处写日志。 */
static bool
x1hook_wassert(void)
{
   HMODULE self = NULL;
   BYTE *base;
   const IMAGE_DOS_HEADER *dos;
   const IMAGE_NT_HEADERS *nt;
   const IMAGE_IMPORT_DESCRIPTOR *desc;
   DWORD prot = 0, prot2 = 0;

   if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)(void *)&x1wassert_logged, &self) || !self) {
      return false;
   }
   base = (BYTE *)self;
   dos = (const IMAGE_DOS_HEADER *)base;
   if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
      return false;
   }
   nt = (const IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
   if (nt->Signature != IMAGE_NT_SIGNATURE ||
       nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress == 0) {
      return false;
   }
   desc = (const IMAGE_IMPORT_DESCRIPTOR *)(base +
      nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
   for (; desc->Name != 0; desc++) {
      const IMAGE_THUNK_DATA *oft;
      IMAGE_THUNK_DATA *ft;
      unsigned i;

      if (desc->OriginalFirstThunk == 0 || desc->FirstThunk == 0) {
         continue;
      }
      oft = (const IMAGE_THUNK_DATA *)(base + desc->OriginalFirstThunk);
      ft = (IMAGE_THUNK_DATA *)(base + desc->FirstThunk);
      for (i = 0; ft[i].u1.Function != 0; i++) {
         const IMAGE_IMPORT_BY_NAME *name;

         if (IMAGE_SNAP_BY_ORDINAL(oft[i].u1.Ordinal)) {
            continue;
         }
         name = (const IMAGE_IMPORT_BY_NAME *)(base + oft[i].u1.AddressOfData);
         if (strcmp((const char *)name->Name, "_wassert") != 0) {
            continue;
         }
         g_x1wassert_orig = (x1wassert_fn)(void *)ft[i].u1.Function;
         if (g_x1wassert_orig == NULL ||
             !VirtualProtect(&ft[i].u1.Function, sizeof ft[i].u1.Function,
                             PAGE_READWRITE, &prot)) {
            g_x1wassert_orig = NULL;
            return false;
         }
         ft[i].u1.Function = (ULONG_PTR)(void *)&x1wassert_logged;
         VirtualProtect(&ft[i].u1.Function, sizeof ft[i].u1.Function, prot,
                        &prot2);
         return true;
      }
   }
   return false;
}

/* 共用报告体：消息头 + 至多 48 帧模块 / 偏移栈，写完返回；调用方收尾
 *（链给进程原有的处理或 __fastfail）。 */
static void
x1abort_report(const char *kind, const char *detail, const wchar_t *wdetail)
{
   char buf[1024];
   const char *shader_dump;
   void *frames[48];
   USHORT n, i;

   if (InterlockedExchange((volatile LONG *)&g_x1abort_busy, 1) != 0) {
      /* 钩子路径里再触发（CRT 又报错）：不再展开，按原崩溃方式结束 */
      __fastfail(FAST_FAIL_FATAL_APP_EXIT);
   }

   shader_dump = dx10_shader_dump_abort();

   {
      char *p = buf, *end = buf + sizeof buf;
      p = x1append_str(p, end, "\n=== d3d10umd X1 ABORT hook: ");
      p = x1append_str(p, end, kind);
      if (detail) {
         p = x1append_str(p, end, ": ");
         p = x1append_str(p, end, detail);
      }
      if (wdetail) {
         p = x1append_str(p, end, ": ");
         p = x1append_wstr(p, end, wdetail);
      }
      p = x1append_str(p, end, " (pid ");
      p = x1append_u32(p, end, (unsigned)GetCurrentProcessId());
      p = x1append_str(p, end, ", tick ");
      p = x1append_u32(p, end, (unsigned)GetTickCount());
      p = x1append_str(p, end, ")\n");
      *p = '\0';
      x1log_raw(buf);   /* 崩溃现场不受日志上限 / 详细开关约束 */
   }

   if (shader_dump) {
      x1log_raw("  ");
      x1log_raw(shader_dump);
      x1log_raw("\n");
   }

   n = RtlCaptureStackBackTrace(0, ARRAYSIZE(frames), frames, NULL);
   for (i = 0; i < n; ++i) {
      HMODULE mod = NULL;
      char path[MAX_PATH];
      char *modname = path;
      char *p = buf, *end = buf + sizeof buf;

      p = x1append_str(p, end, "  [");
      p = x1append_u32(p, end, i);
      p = x1append_str(p, end, "] ");
      p = x1append_hex(p, end, (uintptr_t)frames[i]);
      if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                             GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                             (LPCSTR)frames[i], &mod) && mod) {
         p = x1append_str(p, end, " ");
         p = x1append_hex(p, end, (uintptr_t)mod);
         p = x1append_str(p, end, "+0x");
         p = x1append_hex(p, end,
                          (uintptr_t)frames[i] - (uintptr_t)mod);
         path[0] = '\0';
         if (GetModuleFileNameA(mod, path, sizeof path) && path[0]) {
            char *slash = path;
            for (char *s = path; *s; s++) {
               if (*s == '\\' || *s == '/') {
                  slash = s + 1;
               }
            }
            modname = slash;
            p = x1append_str(p, end, " ");
            p = x1append_str(p, end, modname);
         }
      } else {
         p = x1append_str(p, end, " (no module)");
      }
      p = x1append_str(p, end, "\n");
      *p = '\0';
      x1log_raw(buf);
   }

   /* WriteFile 无用户态缓冲，进程随后被 fastfail 掉内容也已在系统缓存里；
    * Flush 只管落盘（FILE_APPEND_DATA 句柄上不被拒，PC 实测）。 */
   if (g_x1log_file != INVALID_HANDLE_VALUE) {
      FlushFileBuffers(g_x1log_file);
   }
}

/* 装钩子前进程里已有的 SIGABRT 处理（d3d11probe 的 on_abort 之类），写完栈
 * 后交给它；没有（dwm）则 __fastfail。 */
typedef void (__cdecl *x1abort_sig_fn)(int);
static x1abort_sig_fn g_x1abort_prev_sigabrt;

static void __cdecl
x1abort_sigabrt(int sig)
{
   /* abort / assert 失败的默认终点；表达式 / 文件 / 行号抓到时是本日志里
    * 上面那行 assert 记录，否则经 stderr（没有 stderr 的进程已重定向进本
    * 日志），这里补栈。 */
   x1abort_report("abort/SIGABRT", "assert()/abort() path; assert text is the X1 "
                  "assert line above when it was captured, otherwise it "
                  "precedes via stderr", NULL);
   if (g_x1abort_prev_sigabrt) {
      g_x1abort_prev_sigabrt(sig);   /* 一般不返回（probe：_exit(10)） */
   }
   __fastfail(FAST_FAIL_FATAL_APP_EXIT);
}

static void __cdecl
x1abort_invalid_parameter(const wchar_t *expression,
                          const wchar_t *function,
                          const wchar_t *file,
                          unsigned int line,
                          uintptr_t reserved)
{
   (void)reserved;
   char detail[512];
   char *p = detail, *end = detail + sizeof detail;

   p = x1append_str(p, end, "expr '");
   p = x1append_wstr(p, end, expression);
   p = x1append_str(p, end, "' func '");
   p = x1append_wstr(p, end, function);
   p = x1append_str(p, end, "' file '");
   p = x1append_wstr(p, end, file);
   p = x1append_str(p, end, "' line ");
   p = x1append_u32(p, end, line);
   *p = '\0';
   x1abort_report("invalid_parameter", detail, NULL);
   __fastfail(FAST_FAIL_INVALID_ARG);   /* = 默认处理 _invoke_watson 的终点 */
}

static void __cdecl
x1abort_purecall(void)
{
   x1abort_report("purecall", "pure virtual function call", NULL);
   __fastfail(FAST_FAIL_FATAL_APP_EXIT);
}

static INIT_ONCE g_x1abort_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK
x1abort_hooks_open(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
   HMODULE self = NULL;
   HANDLE err;
   DWORD err_type = FILE_TYPE_UNKNOWN;
   x1abort_sig_fn prev;
   bool redirected = false, iph = false, wassert_hooked = false;
   /* param 非空 = 允许把无 stderr 进程的 stderr 重定向进本日志。通配 `*`
    * 放行的进程（不是点名的 dwm / WUDFHost / probe）不允许——应用往 stderr 写的
    * 东西不经日志上限，会撑爆日志文件。 */
   const bool allow_stderr_redirect = param != NULL;

   (void)once; (void)ctx;

   if (x1env_is("RK_UMD_NOABORTHOOK", "1")) {
      DebugPrintf("abort hooks: off (RK_UMD_NOABORTHOOK=1)\n");
      return TRUE;
   }
   /* 日志没开就不装：写不出现场，还会把原本的崩溃事件换成静默退出。 */
   if (g_x1log_file == INVALID_HANDLE_VALUE || !g_x1log_path[0]) {
      return TRUE;
   }
   /* 钉住本 DLL 到进程结束（运行时卸载重载 UMD 时 ucrtbase 里的处理函数
    * 指针不悬空）；钉不住就不装。 */
   if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_PIN,
                           (LPCSTR)(void *)&x1abort_report, &self)) {
      DebugPrintf("abort hooks: NOT installed (pin failed, gle=%lu)\n",
                  (unsigned long)GetLastError());
      return TRUE;
   }

   /* 进程没有 stderr（dwm）时：stderr → 本日志（_IONBF：assert 文本即时
    * 落盘，收尾的 __fastfail 不 flush CRT 缓冲）。freopen 失败会关掉原
    * stream（本来就无效），此时 stderr 保持关闭，断言文本没有去处。 */
   err = GetStdHandle(STD_ERROR_HANDLE);
   if (err != NULL && err != INVALID_HANDLE_VALUE) {
      err_type = GetFileType(err);
   }
   if (allow_stderr_redirect && err_type == FILE_TYPE_UNKNOWN) {
      if (freopen(g_x1log_path, "a", stderr)) {
         setvbuf(stderr, NULL, _IONBF, 0);
         redirected = true;
      }
   }
   /* assert 文本另写进程日志（见文件头的说明）：stderr 已进本日志或本身可见（控制台、
    * 管道）时不另写；没有 stderr 与 stderr 被 `2>&1` 重定向成普通文件时写一行。
    * 导入表里找不到 `_wassert`（静态链接的 CRT）时不换，日志写明没截到。 */
   g_x1assert_extra = d3d10umd_assert_text_to_x1(err_type, redirected ? 1 : 0);
   wassert_hooked = x1hook_wassert();
   /* _OUT_TO_STDERR 一律设，不限于重定向分支。缺省
    * _OUT_TO_DEFAULT 下无控制台的进程（GUI 子系统的 DXSDK 示例与 dwm）assert
    * 弹 MessageBox：开发板 dxut-Instancing x86、dxut-SkinnedMesh x64、
    * dxut-CustomUI x86 三个进程的 CPU 时间被弹窗冻结，编排脚本判成挂住杀掉
    *（exit=-1），维护者拍到的弹窗文本是 u_blitter.c。设了之后 assert 文本
    * 走 stderr——脚本采集的进程把它收进应用输出，其余进程经上面的重定向进本
    * 日志——随后 abort 经 SIGABRT 钩子留下模块 / 偏移栈再 fastfail，挂住的
    * 进程变成可定位的崩溃。控制台进程（probe）本来就写 stderr，行为不变。 */
   _set_error_mode(_OUT_TO_STDERR);

   prev = signal(SIGABRT, x1abort_sigabrt);
   g_x1abort_prev_sigabrt = (prev == SIG_ERR || prev == SIG_DFL ||
                             prev == SIG_IGN || prev == x1abort_sigabrt)
                            ? NULL : prev;
   if (_get_invalid_parameter_handler() == NULL) {
      _set_invalid_parameter_handler(x1abort_invalid_parameter);
      iph = true;
   }
   _set_purecall_handler(x1abort_purecall);   /* 静态 vcruntime：只管本 DLL */

   DebugPrintf("abort hooks: on (module pinned; SIGABRT%s; invalid_parameter %s; "
               "purecall; stderr %s, _OUT_TO_STDERR; assert text -> X1 %s)\n",
               g_x1abort_prev_sigabrt ? " -> chains to the process's own handler" : "",
               iph ? "hooked" : "left to the process's own handler",
               redirected ? "-> this log"
                          : (allow_stderr_redirect ? "kept (process has one)"
                                                   : "not touched (wildcard-admitted process)"),
               !wassert_hooked ? "NOT captured (_wassert import not found)"
                               : (g_x1assert_extra ? "captured (no visible stderr)"
                                                   : "not needed (stderr visible or redirected)"));

   if (x1env_is("RK_UMD_TESTABORT", "1")) {
      DebugPrintf("RK_UMD_TESTABORT=1: calling abort() for hook test\n");
      abort();
   }
   if (x1env_is("RK_UMD_TESTABORT", "2")) {
      /* 走真 assert 链（_wassert 写 stderr 后 abort），验证 assert 文本的
       * 去处（无 stderr 的进程 = 本日志）。 */
      DebugPrintf("RK_UMD_TESTABORT=2: calling assert(0) for hook test\n");
      assert(0);
   }
   return TRUE;
}

void
d3d10umd_abort_hooks_ensure(int allow_stderr_redirect)
{
   InitOnceExecuteOnce(&g_x1abort_once, x1abort_hooks_open,
                       allow_stderr_redirect ? (PVOID)1 : NULL, NULL);
}


/* 关键行 / 错误行：缺省就写（受文件大小上限约束）。 */
void
DebugPrintf(const char *format, ...)
{
    char buf[4096];

    va_list ap;
    va_start(ap, format);
    vsnprintf(buf, sizeof buf, format, ap);
    va_end(ap);

    x1log_write(buf, true);   /* 关键行写完即落盘 */
    OutputDebugStringA(buf);
}


/* 详细行（每个 DDI 入口一行等）：详细开关关着时什么都不做（连格式化都省）。 */
void
DebugPrintfV(const char *format, ...)
{
    char buf[4096];

    if (!d3d10umd_log_verbose()) {
       return;
    }

    va_list ap;
    va_start(ap, format);
    vsnprintf(buf, sizeof buf, format, ap);
    va_end(ap);

    x1log_write(buf, false);
    OutputDebugStringA(buf);
}


/* 关键行落盘的统计行（本进程到现在为止）：距打开日志文件的毫秒数、关键行数、
 * 落盘次数与口径、落盘合计与最慢一次的毫秒数，以及这些关键行逐行落盘按平均用时
 * 要花多少毫秒（KeyFlushEachEstimateMs）。日志文件没开时没有可统计的，不写。 */
extern "C" void
d3d10umd_log_flush_stats(const char *when)
{
   if (g_x1log_file == INVALID_HANDLE_VALUE) {
      return;
   }

   const LONG lines = g_x1log_key_lines;
   const LONG flushes = g_x1log_flushes;
   const LONG64 us = g_x1log_flush_us;
   const LONG64 max_us = g_x1log_flush_max_us;
   const KeyFlushMode mode = g_x1log_flush_each ? KEY_FLUSH_EACH : KEY_FLUSH_INTERVAL;

   DebugPrintf("log: key-line flushing %s, %llu ms after the log opened: %ld key lines, "
               "%ld flushes (%s), %lld.%03lld ms in FlushFileBuffers, slowest %lld.%03lld ms; "
               "flushing each key line would take about %llu ms\n",
               when, (unsigned long long)(GetTickCount64() - g_x1log_open_tick),
               (long)lines, (long)flushes, KeyFlushModeName(mode),
               (long long)(us / 1000), (long long)(us % 1000),
               (long long)(max_us / 1000), (long long)(max_us % 1000),
               KeyFlushEachEstimateMs((unsigned long long)lines,
                                      (unsigned long long)flushes,
                                      (unsigned long long)us));
}


/**
 * Produce a human readable message from HRESULT.
 *
 * @sa http://msdn.microsoft.com/en-us/library/ms679351(VS.85).aspx
 */
void
CheckHResult(HRESULT hr, const char *function, unsigned line)
{
   if (FAILED(hr)) {
      LPSTR lpMessageBuffer = NULL;

      FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER |
                     FORMAT_MESSAGE_FROM_SYSTEM,
                     NULL,
                     hr,
                     MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                     (LPSTR)&lpMessageBuffer,
                     0,
                     NULL);

      DebugPrintf("%s: %u: 0x%08lX: %s", function, line, hr, lpMessageBuffer);

      LocalFree(lpMessageBuffer);
   }
}


void
AssertFail(const char *expr,
           const char *file,
           unsigned line,
           const char *function)
{
   DebugPrintf("%s:%u:%s: Assertion `%s' failed.\n", file, line, function, expr);
#if defined(__GNUC__)
   __asm("int3");
#elif defined(_MSC_VER)
   __debugbreak();
#else
   DebugBreak();
#endif
}
