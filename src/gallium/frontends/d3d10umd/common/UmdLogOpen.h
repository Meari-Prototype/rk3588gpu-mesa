/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * UmdLogOpen.h --
 *    D3D10/11 前端"打开时追加还是截断"的判定（d3d10umd_log_head_is_self）：
 *    文件名里的进程号会被复用，文件已在时只有文件头是本进程写的（进程号与进程
 *    创建时刻都相同）才追加，否则截断重写。D3D12 前端的同一判定在
 *    src/panfrost/d3d12/d3d12_log_rules.h（open 行格式不同，各认各的）。
 *
 *    日志文件打不开时的说明行（umd_log_open_fail_text）与 D3D12 前端共用，在
 *    src/panfrost/win32_umd_common/UmdLogOpenText.h，本头包含它，Debug.cpp 与
 *    Debug_test.cpp 照旧只包含本头。
 *
 *    纯头文件：C 与 C++ 都能包含，不依赖 windows.h。
 * 文档：D3D-LOAD
 */

#ifndef D3D10UMD_UMD_LOG_OPEN_H
#define D3D10UMD_UMD_LOG_OPEN_H

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "../../../../panfrost/win32_umd_common/UmdLogOpenText.h"

/* D3D10/11 前端日志文件头（Debug.cpp 的 x1log_open）里本判定要认的片段。第一行
 * "=== d3d10umd X1 log, pid <进程号>, process <exe 路径>" 是开发板脚本认段落的
 * 格式（'^=== d3d10umd \S+ log, pid \d+, process (.+)$'，路径取到行尾），不能
 * 插字段；进程创建时刻因此写在第三行
 * "=== log start: <本地时间> local, tick <n> (uptime <n> s), process start=<n>"
 * 的末尾（其后可能还有追加说明）。 */
#define D3D10UMD_LOG_HEAD_PREFIX "=== d3d10umd X1 log, pid "
#define D3D10UMD_LOG_START_LINE "=== log start: "
#define D3D10UMD_LOG_PROCESS_START ", process start="

/* 从 p 起读一个十进制数（至多 20 位）写进 *out，返回数字之后的位置；p 处不是
 * 数字时返回 NULL。 */
static inline const char *
umd_log_scan_u64(const char *p, unsigned long long *out)
{
   const char *s = p;
   unsigned long long v = 0;

   while (*p >= '0' && *p <= '9' && p - s < 20) {
      v = v * 10u + (unsigned)(*p - '0');
      p++;
   }
   *out = v;
   return p == s ? NULL : p;
}

/* 打开 D3D10/11 前端的日志文件时，文件开头 head（以 '\0' 结尾，读够文件头三行）
 * 是不是本进程写下的文件头：第一行以 D3D10UMD_LOG_HEAD_PREFIX 开头、进程号等于
 * pid 且紧跟 ','；第三行以 D3D10UMD_LOG_START_LINE 开头，行内
 * D3D10UMD_LOG_PROCESS_START 之后的数等于 start（本进程的创建时刻，
 * GetProcessTimes 的 FILETIME 值），数之后不再是数字。是本进程（同一进程里本 DLL
 * 卸载后重新装载）时接着追加；不是时截断重写：进程号被复用，旧进程可能是几次开机
 * 以前的，或是旧版驱动写的、文件头没有 process start=。数字整段比较，6580 与
 * 65800 不同。head 为空指针、空串按不是算。 */
static inline int
d3d10umd_log_head_is_self(const char *head, unsigned long pid,
                          unsigned long long start)
{
   const char *p, *line, *end;
   unsigned long long v;
   int i;

   if (head == NULL || strncmp(head, D3D10UMD_LOG_HEAD_PREFIX,
                               sizeof(D3D10UMD_LOG_HEAD_PREFIX) - 1) != 0)
      return 0;
   p = umd_log_scan_u64(head + sizeof(D3D10UMD_LOG_HEAD_PREFIX) - 1, &v);
   if (p == NULL || v != pid || *p != ',')
      return 0;
   line = head;
   for (i = 0; i < 2; i++) {
      line = strchr(line, '\n');
      if (line == NULL)
         return 0;
      line++;
   }
   if (strncmp(line, D3D10UMD_LOG_START_LINE,
               sizeof(D3D10UMD_LOG_START_LINE) - 1) != 0)
      return 0;
   end = strchr(line, '\n');
   p = strstr(line, D3D10UMD_LOG_PROCESS_START);
   if (p == NULL || (end != NULL && p > end))
      return 0;
   p = umd_log_scan_u64(p + sizeof(D3D10UMD_LOG_PROCESS_START) - 1, &v);
   return p != NULL && v == start && !(*p >= '0' && *p <= '9');
}

#endif /* D3D10UMD_UMD_LOG_OPEN_H */
