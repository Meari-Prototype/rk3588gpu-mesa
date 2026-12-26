/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 日志模块的纯函数（模块文档 rk3588gpu-win/docs/d3d12/loading/logging/）。
 *
 * 详细开关、大小上限、写盘时机与"打开时追加还是截断"的判定不含系统调用、不读
 * 模块状态，只用参数算出结果，全收在本头文件（header-only，static inline）。
 * 上限之上的余量（错误行、"只写一次"首行等另有 256 KiB）、写满时"写、写说明、
 * 丢"的三分判定与"前 N 条写关键行、之后计数"的判定也在这里。
 * 使用者是 d3d12_log.c 与编译器插件自己的日志（plugin/d3d12_plugin.c），
 * 单测直接 include 本文件逐个输入边界取值。不引 windows.h，电脑上可单独编译；
 * 两个文件属性常量在这里自持一份取值（winnt.h 的同名值）。
 *
 * 文档：D12-LOAD-LOG
 */

#ifndef D3D12_LOG_RULES_H
#define D3D12_LOG_RULES_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* 详细开关关闭时的日志大小上限：1 MiB（README"文件与开关"表）。 */
#define D3D12_LOG_CAP_DEFAULT ((size_t)1024 * 1024)

/* 详细开关打开时的日志大小上限：64 MiB（README"文件与开关"表）。 */
#define D3D12_LOG_CAP_VERBOSE ((size_t)64 * 1024 * 1024)

/* 单行（含时间戳前缀与行尾换行）的最大字节数。超出时正文截断并在行末写"..."
 * （reference.md"接口"一节）。前缀最长约 27 字节，正文预算扣掉后仍有余量。 */
#define D3D12_LOG_LINE_MAX 1024

/* 正文（级别字母之后的部分）的最大字节数：整行上限扣去前缀的余量。 */
#define D3D12_LOG_BODY_MAX (D3D12_LOG_LINE_MAX - 32)

/* 日志文件打不开时，说明行末尾写的"之后各级日志行的去处"（umd_log_open_fail_text
 * 的 fallback 参数）：关键行与错误行改走 OutputDebugStringA，详细行丢弃。 */
#define D3D12_LOG_OPEN_FAIL_FALLBACK                                          \
   "key and error lines go to OutputDebugStringA only, verbose lines are "    \
   "dropped"

/* 详细开关的复核间隔：进程内每 5 s 复核一次（README"文件与开关"表）。 */
#define D3D12_LOG_RECHECK_MS 5000ul

/* 关键行的写盘间隔：距上次写盘不足 250 ms 的关键行只写进系统缓存，不调
 * FlushFileBuffers（README"文件与开关"表）。开发板上一次 FlushFileBuffers 约
 * 5～6 ms，一台 D3D12 设备从打开适配器到拆设备要写二三十行关键行，逐行写盘时
 * 写盘本身就占了大半用时；按间隔合并后每秒至多写盘 4 次。 */
#define D3D12_LOG_FLUSH_INTERVAL_MS 250ul

/* GetFileAttributesA 取不到属性（文件或目录不存在）时的返回值。 */
#define D3D12_LOG_FILEATTR_INVALID 0xFFFFFFFFul

/* FILE_ATTRIBUTE_DIRECTORY（winnt.h）：属性里带它的是目录，不是详细开关文件。 */
#define D3D12_LOG_FILEATTR_DIRECTORY 0x00000010ul

/* 环境变量 RK_D3D12_VERBOSE 的判定：取值恰为"1"算开，其它值（0、空串、true、
 * 更长的串）都不算（reference.md"开关"表）。指针为空按关算。 */
static inline int
d3d12_log_verbose_from_env(const char *value)
{
   return value != NULL && value[0] == '1' && value[1] == '\0';
}

/* 详细开关文件 rk_d3d12_verbose.txt 的判定：文件存在且不是目录即开；取不到
 * 属性（不存在）按关算。attrs 是 GetFileAttributesA 的返回值。 */
static inline int
d3d12_log_verbose_from_file(unsigned long attrs)
{
   return attrs != D3D12_LOG_FILEATTR_INVALID &&
          (attrs & D3D12_LOG_FILEATTR_DIRECTORY) == 0;
}

/* 详细开关决定的大小上限。 */
static inline size_t
d3d12_log_cap_bytes(int verbose)
{
   return verbose ? D3D12_LOG_CAP_VERBOSE : D3D12_LOG_CAP_DEFAULT;
}

/* 一行（含行尾换行）写下去会不会超过上限：cur 是当前已写字节数、len 是本行
 * 字节数、cap 是上限。写法先减后比，cur 加 len 不会溢出。达到上限后 cur 不再
 * 增长，后面的行都由本判定拦下。 */
static inline int
d3d12_log_line_fits(size_t cur, size_t len, size_t cap)
{
   return cur <= cap && len <= cap - cur;
}

/* 上限之上的余量：256 KiB（README"文件与开关"表）。open 行、详细开关变化行、
 * 登记表分配失败的说明行、错误行（E）与"只写一次"（d3d12_log_once）的首行走
 * "上限 + 余量"；汇总行、详细行、d3d12_log_first 的首行与普通关键行只走上限。
 * 游戏负载下 1 MiB 缺省上限一分钟就写满，以前写满之后错误行与建堆、导入失败的
 * 首行一行都留不下（ISS-D12-LOAD-LOG-T557）。 */
#define D3D12_LOG_RESERVE_BYTES ((size_t)256 * 1024)

/* 一行可用的上限：走余量的行（reserve_line 非 0）是 cap + reserve，加法按
 * SIZE_MAX 饱和；其余行是 cap。 */
static inline size_t
d3d12_log_line_limit(int reserve_line, size_t cap, size_t reserve)
{
   if (!reserve_line)
      return cap;
   return reserve > SIZE_MAX - cap ? SIZE_MAX : cap + reserve;
}

/* 两种说明行的正文（reference.md"日志行"表），参数是写说明行时的上限值
 * （d3d12_log_line_limit 的结果）。用户态驱动与编译器插件的日志共用。 */
#define D3D12_LOG_CAP_NOTE                                                    \
   "log cap reached (%llu bytes), further key and verbose lines dropped"
#define D3D12_LOG_RESERVE_NOTE                                                \
   "log reserve reached (%llu bytes), further lines dropped"

/* 一行到了上限附近时的三种去处（d3d12_log_cap_decide）。 */
enum d3d12_log_cap_action {
   D3D12_LOG_CAP_WRITE, /* 照写，记字节 */
   D3D12_LOG_CAP_MARK,  /* 本行放不下：不写本行，改写一行说明（不计字节） */
   D3D12_LOG_CAP_DROP,  /* 这个上限下已写过说明：丢弃 */
};

/* 一行的去留。cur 是已写字节数，len 是本行字节数（含行尾换行），limit 是本行
 * 可用的上限（d3d12_log_line_limit），marked 是这一类行（走不走余量各一个标记）
 * 上次写说明行时的上限值，0 表示还没写过（上限不会是 0：单测上限 0 表示没设）。
 * marked 等于 limit 时说明行就是这个上限下的最后一行，回 DROP；否则放得下回
 * WRITE，放不下回 MARK，调用方写说明行并把 marked 记成 limit。上限一变（运行中
 * 打开或关闭详细开关）marked 就不等于新上限，按新上限重新判定：抬高后恢复写入；
 * 放回写说明时的那个值时仍丢弃，不再写说明。写法照
 * win32_umd_common/UmdDeny.h 的 CapDecide，区别在标记：这里记"写说明行时的上限
 * 值"，CapDecide 记"写过"。 */
static inline enum d3d12_log_cap_action
d3d12_log_cap_decide(size_t cur, size_t len, size_t limit, size_t marked)
{
   if (marked == limit)
      return D3D12_LOG_CAP_DROP;
   return d3d12_log_line_fits(cur, len, limit) ? D3D12_LOG_CAP_WRITE
                                               : D3D12_LOG_CAP_MARK;
}

/* "前 N 条写关键行"的 N（d3d12_log_first_n）：同一调用点、同一键的前 8 次写
 * 关键行，之后详细开关打开时写详细行、关闭时只计数。 */
#define D3D12_LOG_FIRST_N 8u

/* 累计次数 count（登记返回值，含本次）这一次写不写关键行：前 N 次写；count 为
 * 0（登记失败，没有计数）时照写。 */
static inline int
d3d12_log_first_n_key(unsigned long count)
{
   return count == 0 || count <= D3D12_LOG_FIRST_N;
}

/* 累计次数 count 这一次要不要先写一行计数行：过了前 N 次之后，count 是 2 的幂
 * （16、32、64……）时写。没有汇总时（游戏进程的主设备一直不拆）也能从计数行读出
 * 已经建了多少个。 */
static inline int
d3d12_log_first_n_count_line(unsigned long count)
{
   return count > D3D12_LOG_FIRST_N && (count & (count - 1)) == 0;
}

/* 详细开关是否到了复核时间：now、last 都是 GetTickCount 式的毫秒计数，减法
 * 按无符号计算，跨越回绕（约 49.7 天）也正确。 */
static inline int
d3d12_log_recheck_due(unsigned long now, unsigned long last)
{
   return now - last >= D3D12_LOG_RECHECK_MS;
}

/* 写完一行之后要不要调 FlushFileBuffers。level 是行的级别字母：错误行（'E'）
 * 每行都写盘；详细行（'V'）从不写盘；关键行（'K'）在本进程还没写过盘
 * （flushed 为 0）或距上次写盘 last 已满 D3D12_LOG_FLUSH_INTERVAL_MS 时写盘。
 * now、last 是 GetTickCount 式的毫秒计数，减法按无符号计算，跨越回绕也正确。
 * 一次写盘把文件里此前未写盘的行一并写下去，因此错误行之前积下的关键行也随它
 * 落盘。 */
static inline int
d3d12_log_flush_due(char level, int flushed, unsigned long now,
                    unsigned long last)
{
   if (level == 'E')
      return 1;
   if (level != 'K')
      return 0;
   return !flushed || now - last >= D3D12_LOG_FLUSH_INTERVAL_MS;
}

/* open 行正文的开头，其后依次是进程号与 " start=<进程创建时刻>"（reference.md
 * "日志行"表）。 */
#define D3D12_LOG_OPEN_PREFIX "d3d12umd log open pid="

/* 从 p 起读一个十进制数（至多 20 位）写进 *out，返回数字之后的位置；p 处不是
 * 数字时返回 NULL。 */
static inline const char *
d3d12_log_scan_u64(const char *p, unsigned long long *out)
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

/* 打开按进程号命名的日志文件时，文件里已有的第一行 head（以 '\0' 结尾，不含
 * 行尾换行）是不是本进程写下的 open 行：含 prefix（open 行正文开头到 "pid="
 * 为止），进程号等于 pid，紧跟 " start=<n>" 且 n 等于 start（本进程的创建时刻，
 * GetProcessTimes 的 FILETIME 值）。是本进程（同一进程里 DLL 卸载后重新装载）
 * 时接着追加；不是时截断重写：进程号被复用，旧进程可能是几次开机以前的，或是
 * 旧版驱动写的、open 行没有 start=。数字整段比较，6580 与 65800 不同。head 或
 * prefix 为空指针、prefix 为空串按不是算。用户态驱动的日志走
 * d3d12_log_head_is_self，编译器插件的日志（plugin/d3d12_plugin.c，open 行开头
 * 是 D3D12_PLUGIN_LOG_OPEN_PREFIX）直接调用本函数。 */
static inline int
d3d12_log_head_is_open_of(const char *head, const char *prefix,
                          unsigned long pid, unsigned long long start)
{
   const char *p;
   unsigned long long v;

   if (head == NULL || prefix == NULL || prefix[0] == '\0' ||
       (p = strstr(head, prefix)) == NULL)
      return 0;
   p = d3d12_log_scan_u64(p + strlen(prefix), &v);
   if (p == NULL || v != pid || strncmp(p, " start=", 7) != 0)
      return 0;
   p = d3d12_log_scan_u64(p + 7, &v);
   return p != NULL && v == start && (*p == ' ' || *p == '\0');
}

/* 用户态驱动的日志 d3d12umd-<进程号>.log 的第一行是不是本进程的 open 行
 * （D3D12_LOG_OPEN_PREFIX，口径见 d3d12_log_head_is_open_of）。 */
static inline int
d3d12_log_head_is_self(const char *head, unsigned long pid,
                       unsigned long long start)
{
   return d3d12_log_head_is_open_of(head, D3D12_LOG_OPEN_PREFIX, pid, start);
}

#endif /* D3D12_LOG_RULES_H */
