#pragma once

#ifdef __MINGW32__
#undef WIN32_LEAN_AND_MEAN /* for DEFINE_GUID macro */
#define _NO_OLDNAMES       /* avoid defining ssize_t */
#include <stdio.h>         /* for vsnprintf */
#undef fileno              /* we redefine this in vm_basic_defs.h */
#endif

#include <windows.h>
#include "util/u_debug.h"
#include "ShaderDump.h"

#ifdef __cplusplus
extern "C" {
#endif


#define ST_DEBUG_OLD_TEX_OPS   (1 <<  0)
#define ST_DEBUG_TGSI          (1 <<  1)


#if MESA_DEBUG
extern unsigned st_debug;
#else
#define st_debug 0
#endif


#if MESA_DEBUG
void st_debug_parse(void);
#else
#define st_debug_parse() ((void)0)
#endif


/* 关键行 / 错误行：缺省就写进进程日志（受文件大小上限约束，见 UmdPolicy.h）。
 * 显式调用点要么一次性、要么自己限频（d3d10umd_log_slot 或各处
 * 的 SharedLogSlot）；新增调用点不得在热路径上无限频地用它。 */
void
DebugPrintf(const char *format, ...);

/* 详细行——只在详细开关打开时写（开关文件 C:\rock5t\tmp\
 * rk_umd_verbose.txt 或环境变量 RK_UMD_VERBOSE=1，进程内每 5 s 复核）。关着时
 * 什么都不做。LOG_ENTRYPOINT 走它；热路径上的诊断行也该走它。 */
void
DebugPrintfV(const char *format, ...);

/* 详细开关现在是否打开（缓存值，快路径只有一次 tick 比较）。热路径里要为日志
 * 额外算东西时先问它。 */
int
d3d10umd_log_verbose(void);

/* 采样口：counter 是调用点的 static 计数器；前 3 次返回 1，之后详细每 60 次、
 * 缺省每 1024 次返回 1。用来给"每帧一行"的关键行限频。 */
int
d3d10umd_log_slot(unsigned *counter);

/* 关键行落盘的统计写一行关键行（距打开日志文件的毫秒数，本进程到现在为止的
 * 关键行数、落盘次数与口径、落盘用时，以及逐行落盘的估算毫秒数）。when 是英文
 * 短语，写进行里说明在哪个时刻统计。日志文件没开时不写。口径见 UmdPolicy.h 的
 * KeyLineFlushDue。 */
void
d3d10umd_log_flush_stats(const char *when);

/* abort / assert / CRT 失败钩子（SIGABRT、invalid parameter、
 * purecall；消息 + 模块偏移栈写进程日志后链给进程原有的 SIGABRT 处理或
 * __fastfail）。只在放行（ACCEPT）的进程里由 d3d10umd_process_allowed 调，
 * 装时钉住本 DLL；日志没开不装。RK_UMD_NOABORTHOOK=1 关、RK_UMD_TESTABORT=1
 * / =2 装完立刻 abort() / assert(0) 一次（自测）。实现在 Debug.cpp。
 * allow_stderr_redirect 非 0 才把无 stderr 进程的 stderr 重定向进日志
 * （点名放行的进程）；通配 `*` 放行的应用传 0——它们往 stderr 写的东西不经日志
 * 上限。 */
void
d3d10umd_abort_hooks_ensure(int allow_stderr_redirect);


void
CheckHResult(HRESULT hr, const char *function, unsigned line);


#define CHECK_NTSTATUS(status) \
   CheckNTStatus(status, __func__, __LINE__)


#define CHECK_HRESULT(hr) \
   CheckHResult(hr, __func__, __LINE__)


void
AssertFail(const char *expr, const char *file, unsigned line, const char *function);


#ifndef NDEBUG
#define ASSERT(expr) ((expr) ? (void)0 : AssertFail(#expr, __FILE__, __LINE__, __func__))
#else
#define ASSERT(expr) do { } while (0 && (expr))
#endif


/*
 * 入口日志在本项目的 UMD 构建里打开：编译进构建，运行期受详细开关控制
 * （Debug.cpp 头注），缺省不写，行由 DebugPrintfV 写文件与调试器。
 * 定义 D3D10UMD_NO_ENTRY_LOG 可关闭（上游缺省是 (void)0）。
 * 开发板 dwm 一份日志 17 分钟约 1 MB，其中 97% 是这类入口行。打开详细开关后
 * 与关键行口径一致。
 */
#if defined(D3D10UMD_NO_ENTRY_LOG)
#define LOG_ENTRYPOINT() (void)0
#else
#define LOG_ENTRYPOINT() DebugPrintfV("%s\n", __func__)
#endif

/* 未实现的入口 / 特性被调到：关键行，但按调用点限频（前 3 次全打，之后详细每 60、
 * 缺省每 1024 次一行，行里带序号）；热路径上反复撞同一个未实现点不会灌日志。 */
#define LOG_UNSUPPORTED_ENTRYPOINT() \
   do { \
      static unsigned log_ue_cnt_ = 0; \
      if (d3d10umd_log_slot(&log_ue_cnt_)) { \
         DebugPrintf("%s XXX (#%u)\n", __func__, log_ue_cnt_); \
      } \
   } while (0)

#define LOG_UNSUPPORTED(expr) \
   do { \
      if (expr) { \
         static unsigned log_un_cnt_ = 0; \
         dx10_shader_dump_failure(__func__, __LINE__, #expr); \
         if (d3d10umd_log_slot(&log_un_cnt_)) { \
            DebugPrintf("%s:%d XXX %s (#%u)\n", __func__, __LINE__, #expr, \
                        log_un_cnt_); \
         } \
      } \
   } while(0)

/* 给未记日志的 DDI 入口补名字。任何补日志的入口都要限频——dwm 两分钟
 * 5.1 万次建毁共享 RT，不限频会把 C:\rock5t\tmp 的 D3D 用户态驱动日志灌爆；
 * 口径同 Resource.cpp 的 SharedLogSlot
 * （前 8 次全打，之后每 256 次一行带序号）。计数器竞争无害（最多丢计数）。
 * 详细行（缺省不写），写时口径不变。 */
#define LOG_ENTRYPOINT_RATELIMITED() \
   do { \
      static unsigned log_rl_cnt_ = 0; \
      unsigned log_rl_n_ = ++log_rl_cnt_; \
      if (log_rl_n_ <= 8 || (log_rl_n_ % 256u) == 0) { \
         DebugPrintfV("%s #%u\n", __func__, log_rl_n_); \
      } \
   } while (0)

#ifdef __cplusplus
}
#endif

