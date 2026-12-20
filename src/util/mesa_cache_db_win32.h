/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-CC-DISK

/*
 * 数据库后端在 Windows 上的文件操作：打开、建议锁、截断、删除与建目录。
 *
 * 路径在 mesa 内部一律是 UTF-8，这一层换成 UTF-16 后调用宽字符接口。理由：
 * 用户名可以含当前 ANSI 代码页以外的字符，窄字符接口无法表示这种路径。
 *
 * 这些函数只在 Windows 上编译，供 mesa_cache_db.c 与 mesa_cache_db_multipart.c
 * 调用。
 */

#ifndef MESA_CACHE_DB_WIN32_H
#define MESA_CACHE_DB_WIN32_H

#include "detect_os.h"

#if DETECT_OS_WINDOWS

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <wchar.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 与 POSIX flock 的操作码同名同义，使两个平台的调用处共用一段代码。 */
#ifndef LOCK_EX
#define LOCK_EX 2
#endif
#ifndef LOCK_UN
#define LOCK_UN 8
#endif

/*
 * 建议锁锁在文件偏移 2^62 处的一个字节。
 *
 * 数据库压缩时，持有锁的进程还要另开句柄读写数据区；而 LockFileEx 锁住的区间
 * 连同一进程另开的句柄也访问不了。锁在数据之外，互斥只发生在加锁之间，与
 * flock 相同。锁超出文件末尾不是错误。每个分片不超过
 * MESA_CACHE_DB_WIN32_MAX_PART_SIZE，文件不会长到这个偏移。
 */
#define MESA_CACHE_DB_WIN32_LOCK_OFFSET_HIGH 0x40000000u
#define MESA_CACHE_DB_WIN32_LOCK_OFFSET_LOW 0u
#define MESA_CACHE_DB_WIN32_LOCK_LENGTH 1u

/*
 * 每个分片的大小上限取 1 GiB。Windows 的 long 是 32 位，数据库的 ftell、fseek
 * 与截断在 2 GiB 以上出错；淘汰按上限的一半计算，1 GiB 留有余量。
 */
#define MESA_CACHE_DB_WIN32_MAX_PART_SIZE (1u << 30)

FILE *mesa_cache_db_win32_fopen(const char *path);

/*
 * 把 UTF-8 路径换成 UTF-16，按 MB_ERR_INVALID_CHARS 拒绝非法的 UTF-8。
 *
 * 返回的缓冲区由 malloc 分配，调用方负责 free。换算失败时返回 NULL。
 * 缓存目录与索引文件也要用宽字符接口打开，共用这一个换算。
 */
wchar_t *mesa_cache_db_win32_path_from_utf8(const char *path);

int mesa_cache_db_win32_flock(FILE *file, int op);

bool mesa_cache_db_win32_truncate(FILE *file, long pos);

bool mesa_cache_db_win32_unlink(const char *path);

bool mesa_cache_db_win32_mkdir(const char *path);

/*
 * 把分片上限降到 MESA_CACHE_DB_WIN32_MAX_PART_SIZE 以内并返回采用值。
 * 第一次下调时写一行原因，之后只计数。
 */
uint64_t mesa_cache_db_win32_clamp_part_size(uint64_t requested);

/* 已下调的次数，供单测核对每次超过上限的调用都下调了。 */
unsigned long mesa_cache_db_win32_clamp_part_size_count(void);

/* 已写出的原因行数（0 或 1），供单测核对同一原因只写第一次。 */
unsigned long mesa_cache_db_win32_clamp_reason_count(void);

#ifdef __cplusplus
}
#endif

#endif /* DETECT_OS_WINDOWS */

#endif /* MESA_CACHE_DB_WIN32_H */
