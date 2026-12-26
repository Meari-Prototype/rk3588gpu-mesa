/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * UmdLogOpenText.h --
 *    日志文件打不开时的说明行。D3D10/11 前端（Debug.cpp 的 x1log_open，经 d3d10umd
 *    的 UmdLogOpen.h）与 D3D12 前端（src/panfrost/d3d12/d3d12_log.c 的
 *    d3d12_log_open_file）共用这一份文本，两处只各自调用 OutputDebugStringA 写出。
 *
 *    两个前端的日志文件都在 C:\rock5t\tmp 下，按进程号命名。打不开时（目录
 *    不存在，或进程的令牌没有写这个目录的权限，例如浏览器的 GPU 沙箱）日志
 *    改走 OutputDebugStringA；说明行写出路径与 CreateFileA 之后的
 *    GetLastError，调试输出的接收程序据此区分"目录不在"（3）与"没有权限"（5）。
 *    每个进程只打开一次日志文件，说明行因此每进程只写一次。
 *
 *    纯头文件：C 与 C++ 都能包含，只依赖标准头，不依赖 windows.h，单测直接输入
 *    错误码核对文本。
 * 文档：D3D-LOAD
 */
#pragma once

#ifndef WIN32_UMD_COMMON_UMD_LOG_OPEN_TEXT_H
#define WIN32_UMD_COMMON_UMD_LOG_OPEN_TEXT_H


#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* 组出说明行（英文，以换行结尾）：module 是写日志的前端（"d3d10umd" 或
 * "d3d12umd"），path 是打开失败的日志文件，error 是 GetLastError 的取值，
 * fallback 写打开失败之后各级日志行的去处（两个前端不同）。
 * 返回写入的字节数（不含结尾 '\0'）；缓冲装不下时截断，仍以换行结尾；
 * out 为空或 out_size 小于 2 时返回 0。 */
static inline size_t
umd_log_open_fail_text(char *out, size_t out_size, const char *module,
                       const char *path, unsigned long error,
                       const char *fallback)
{
   int n;

   if (out == NULL || out_size < 2)
      return 0;
   n = snprintf(out, out_size,
                "%s: cannot open the log file %s (CreateFileA failed, "
                "GetLastError=%lu); %s\n",
                module ? module : "umd", path ? path : "(null)", error,
                fallback ? fallback : "");
   if (n < 0) {
      out[0] = '\0';
      return 0;
   }
   if ((size_t)n >= out_size) {
      /* 截断：最后一个字符改成换行，调试输出的接收程序仍按一行显示。 */
      out[out_size - 2] = '\n';
      out[out_size - 1] = '\0';
      return out_size - 1;
   }
   return (size_t)n;
}

#endif /* WIN32_UMD_COMMON_UMD_LOG_OPEN_TEXT_H */
