/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 日志模块的对外接口（模块文档 rk3588gpu-win/docs/d3d12/loading/logging/）。
 *
 * 行格式、详细开关、大小上限与"只写一次再计数"的口径都在模块文档，本头文件
 * 只列函数与宏。三条约定（README）：
 * - 日志写入失败不改变驱动的返回值：本模块不返回错误，调用方只管调用。
 * - 不在 DllMain 里调用本模块：DllMain 持有加载器锁，打开日志文件可能死锁。
 *   唯一的例外是 d3d12_log_detach：它不取锁、不开文件，只关句柄。
 * - D3D12_LOG_ONCE 的 key 按内容比较，可以是运行时拼出的串（例如带取值的原
 *   因）：计数器登记时复制内容，调用返回后调用方的串即可失效。
 *
 * 文档：D12-LOAD-LOG
 */

#ifndef D3D12_LOG_H
#define D3D12_LOG_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 写一行关键行（级别 K）：距上次写盘满 D3D12_LOG_FLUSH_INTERVAL_MS 时写盘，
 * 不满时只进系统缓存（d3d12_log_rules.h 的 d3d12_log_flush_due）。 */
void d3d12_log(const char *fmt, ...);

/* 写一行错误行（级别 E），立即写盘。走余量：关键行写满上限之后，错误行仍可
 * 再写 256 KiB（d3d12_log_rules.h 的 D3D12_LOG_RESERVE_BYTES）。 */
void d3d12_log_error(const char *fmt, ...);

/* 写一行详细行（级别 V）：详细开关打开时写出，关闭时整行丢弃，不写盘。 */
void d3d12_log_verbose(const char *fmt, ...);

/* 详细开关的当前值，供调用方决定是否组织详细行的参数。 */
int d3d12_log_verbose_enabled(void);

/* 写计数汇总：列出计数大于 1 的调用点与次数；没有这样的调用点时不写。where
 * 是汇总的名字，不是写出的位置：适配器一侧固定传 "CloseAdapter"，由放掉适配器
 * 最后一个引用、且进程里没有存活设备的一方调用（d3d12_adapter_release），可能是
 * pfnCloseAdapter，也可能是 pfnDestroyDevice。一行装不下时拆成多行：第一行以
 * "summary <where>:" 开头，其后各行以 "summary <where> (continued):" 开头，每条
 * 只出现在一行里，不截断。汇总行只走上限，不走余量。 */
void d3d12_log_summary(const char *where);

/* 只登记、不写行：同一调用点（func）与同一原因（key）的触发次数加一，返回含
 * 本次在内的累计次数，汇总行仍然列出。登记表没有上限；登记失败（内存分配
 * 失败）时返回 0（调用方按"未计数"处理，照写）。调用方据返回值决定是否写行，
 * 例如"前 N 次写全文，之后只计数"。
 * func 与 key 按内容比较，登记时复制，可以是运行时的串。 */
unsigned long d3d12_log_count(const char *func, const char *key);

/* 本进程 exe 的文件名（basename），驱动里只有这一种取法：日志 open 行的 exe=
 * 字段与开关放行门的名单比对都用它。路径取自 GetModuleFileNameW 并换成 ANSI
 * 代码页，'\' 与 '/' 都算分隔符。成功时写进 out 并返回 1；路径取不到、超过
 * MAX_PATH 或换不成 ANSI 时 out 写 "unknown"，返回 0，out_error 不为空时写出
 * 错误码（GetLastError 的值，超长为 ERROR_INSUFFICIENT_BUFFER）。不写日志，
 * 可以在日志模块初始化之前调用。 */
int d3d12_process_basename(char *out, size_t out_size,
                           unsigned long *out_error);

/* 与日志文件同目录、文件名带进程号的旁路文件的完整路径：
 * <日志目录>\d3d12umd-<进程号>-<suffix>。返回路径长度；out 装不下时返回 0 并
 * 置空串。只算路径，不创建文件。 */
size_t d3d12_log_side_path(char *out, size_t out_size, const char *suffix);

/* 本进程的创建时刻（GetProcessTimes 的 FILETIME 值，100 ns 为单位），取不到时
 * 为 0。按进程号命名的日志（本模块的 d3d12umd-<进程号>.log 与编译器插件的
 * d3d12plugin-<进程号>.log）把它写进 open 行的 start=，下一次打开同名文件时据此
 * 认出是不是本进程写的（d3d12_log_rules.h 的 d3d12_log_head_is_open_of）。不写
 * 日志、不取锁。 */
unsigned long long d3d12_log_process_start(void);

/* "只写一次再计数"的入口：同一调用点（func，计数器以它加 key 的内容为键）与
 * 同一原因只写第一次，之后只计数。两个串登记时复制，可以是运行时的串（入口名、
 * 带取值的原因）。登记失败（内存分配失败）时这个键每次都写出整行，日志里另
 * 写一次说明行。调用点名是运行时的串时直接调用本函数，否则走下面的宏。首行走
 * 余量（与 d3d12_log_error 相同）：建堆、导入失败一类的首行在上限写满之后仍能
 * 留下。 */
void d3d12_log_once(const char *func, const char *key, const char *fmt, ...);

/* "第一次写关键行，之后只在详细开关下写"的入口：建成行、销毁行一类的常规行
 * 用它（应用会建大量同类对象）。计数与 d3d12_log_once 共用一张登记表（同一
 * func 加 key 的内容为键，登记时复制），第一次触发写关键行，之后详细开关打开
 * 时写详细行、关闭时只计数，汇总行仍然列出次数。登记失败（内存分配失败）时
 * 这个键每次都写关键行。首行不走余量（常规行）。 */
void d3d12_log_first(const char *func, const char *key, const char *fmt, ...);

/* d3d12_log_first 的"先判、再格式化"形式，供组织参数代价大的行（例如把整份描述
 * 写成文本）：登记一次（同一张登记表、同一套键的规则），返回这次要不要写；要写时
 * *key_line 为真表示写关键行（d3d12_log），为假表示写详细行（d3d12_log_verbose）。
 * 返回 0 时调用方不组织参数。 */
int d3d12_log_first_wanted(const char *func, const char *key, int *key_line);

/* "前 N 条写关键行，之后计数"的入口（N 为 d3d12_log_rules.h 的
 * D3D12_LOG_FIRST_N，即 8）：管线状态、根签名、静态采样器集合、blend 状态的建成
 * 行与着色器缓存的逐阶段命中行一类（游戏一局建几百上千个）用它。与
 * d3d12_log_once 共用一张登记表（同一 func 加 key 的内容为键，登记时复制），汇总
 * 行照样列出次数。同一键的前 N 次写关键行；之后累计次数到 16、32、64……时先写
 * 一行计数行 "<func>:<key> x<次数> so far, only the first 8 are written as key
 * lines (the verbose switch writes each one)"；再按详细开关写详细行（打开）或只
 * 计数（关闭）。登记失败时这个键每次都写关键行。关键行、计数行与详细行都不走
 * 余量。key 不要含判据与单测按子串匹配的建成行原文（例如 "created:"）：计数行
 * 会把它多带一次。 */
void d3d12_log_first_n(const char *func, const char *key, const char *fmt, ...);

/* d3d12_log_first_n 的"先判、再格式化"形式，写法同 d3d12_log_first_wanted：登记
 * 与计数行在本模块里做，返回这次要不要组织全文；要时 *key_line 为真表示写关键行
 * （d3d12_log），为假表示写详细行（d3d12_log_verbose）。返回 0 时调用方不组织
 * 参数。一组几行（例如 blend 状态的建成行与逐个渲染目标行）只判一次，整组按
 * *key_line 写成同一级别。 */
int d3d12_log_first_n_wanted(const char *func, const char *key, int *key_line);

/* 同一调用点、同一原因（key）只写第一次，之后计数；调用点取展开处的函数名，
 * 汇总行里写成 <函数名>:<key>。 */
#define D3D12_LOG_ONCE(key, ...) d3d12_log_once(__func__, (key), __VA_ARGS__)

/* 本 DLL 被 FreeLibrary 卸载时（DllMain 的 DLL_PROCESS_DETACH、reserved 为 NULL）
 * 关掉日志文件句柄，模块回到"还没写过日志"的状态。运行时在一个进程里关掉最后
 * 一个适配器后可能卸载本 DLL，之后为下一个适配器重新装载：旧实例的句柄不关时，
 * 新实例打开同一个按进程号命名的文件会因共享冲突失败，此后整段没有日志（新实例
 * 认出文件第一行是本进程的 open 行，接在末尾写）。只在加载器锁下、本 DLL 不再有
 * 线程运行时调用：不取锁、不开文件、不写行。
 * 进程退出（reserved 不为 NULL）时不调用，句柄由系统回收。 */
void d3d12_log_detach(void);

/* 以下八项只供单测（模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md），
 * 驱动代码不使用。 */

/* 单测用的日志目录：设了之后日志文件 d3d12umd-<进程号>.log 在这个目录打开（不设
 * 输出钩子时才真写文件），旁路文件不受影响；传 NULL 恢复。只存指针，
 * d3d12_log_reset_for_test 不清它。 */
void d3d12_log_set_test_dir(const char *dir);

/* 单测用：fail 非 0 时"只写一次"登记表的内存分配一律失败（登记表增长与复制
 * 键都失败），用来验证分配失败时的行为；0 恢复。d3d12_log_reset_for_test
 * 清它。 */
void d3d12_log_set_test_alloc_fail(int fail);

/* 单测用的旁路文件目录：设了之后 d3d12_log_side_path 用这个目录代替日志目录；
 * 传 NULL 恢复。只存指针，d3d12_log_reset_for_test 不清它。 */
void d3d12_log_set_test_side_dir(const char *dir);

/* 单测的输出钩子：设了钩子之后每行（含前缀与行尾换行、以 '\0' 结尾）都交给
 * 它，不再写日志文件与 OutputDebugStringA；传 NULL 恢复默认输出。 */
typedef void (*d3d12_log_sink_fn)(const char *line, void *user);
void d3d12_log_set_sink(d3d12_log_sink_fn sink, void *user);

/* 单测用的大小上限（字节），只在详细开关关闭时生效（打开时仍是 64 MiB，单测
 * 据此验证"运行中打开开关、上限抬高后恢复写入"）；0 恢复按详细开关取的真实
 * 上限。 */
void d3d12_log_set_test_cap(size_t bytes);

/* 单测用的余量（字节）：错误行等走余量的行在上限之上可用的字节数；0 恢复缺省
 * 的 256 KiB。d3d12_log_reset_for_test 清它。 */
void d3d12_log_set_test_reserve(size_t bytes);

/* 单测用：把详细开关的复核时刻拨到已到期，下一次写日志立即重读开关。第一次
 * 写日志时会把复核时刻重置成当前，单靠 d3d12_log_reset_for_test 测不到运行中
 * 的开关变化。 */
void d3d12_log_expire_recheck_for_test(void);

/* 清空模块状态（文件句柄、详细开关、计数器、两个上限标记、单测上限与单测
 * 余量），并把详细开关的复核时间拨到已到期：下一个用例从"第一次写日志"开始，
 * 开关读取立即生效。 */
void d3d12_log_reset_for_test(void);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_LOG_H */
