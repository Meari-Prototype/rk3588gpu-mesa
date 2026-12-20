/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-CC-DISK

/*
 * 数据库后端在 Windows 上的文件操作。
 *
 * 打开时按二进制方式创建文件：文本方式会改写 0x0D、0x0A 与 0x1A 这三个字节。
 * 句柄不继承给子进程，与 POSIX 一层的 O_CLOEXEC 对应。共享方式取默认值，
 * 即其他进程可以读写，互斥由建议锁负责。
 *
 * 建议锁锁在数据之外的一个字节上：压缩时持有锁的进程还要另开句柄读写数据区，
 * 锁在数据区内会挡住这些访问。
 *
 * 打开、加锁、截断与建目录失败时各写一行原因，写对象（路径或函数名）、操作与
 * GetLastError 或 errno。同一原因只写第一次，之后只计数：开发板上日志被重复
 * 行占满后难以找到第一条。
 */

#include "detect_os.h"

#if DETECT_OS_WINDOWS

#include <windows.h>

#include <direct.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <io.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "log.h"
#include "mesa_cache_db_win32.h"

static unsigned long open_failure_count;
static unsigned long lock_failure_count;
static unsigned long truncate_failure_count;
static unsigned long mkdir_failure_count;
static unsigned long clamp_count;
static unsigned long clamp_reason_count;

static void
mesa_db_win32_log_failure(const char *operation, const char *path,
                          unsigned long win_error, int crt_error,
                          unsigned long *counter)
{
   if (*counter == 0) {
      if (path) {
         if (win_error) {
            mesa_logw("shader cache database: %s failed for \"%s\": "
                      "GetLastError = %lu", operation, path, win_error);
         } else {
            mesa_logw("shader cache database: %s failed for \"%s\": errno = %d",
                      operation, path, crt_error);
         }
      } else {
         if (win_error) {
            mesa_logw("shader cache database: %s failed: GetLastError = %lu",
                      operation, win_error);
         } else {
            mesa_logw("shader cache database: %s failed: errno = %d",
                      operation, crt_error);
         }
      }
   }

   *counter += 1;
}

/* 把 UTF-8 路径换成 UTF-16，失败时返回 NULL 并保留 GetLastError 或 errno。 */
wchar_t *
mesa_cache_db_win32_path_from_utf8(const char *path)
{
   errno = 0;

   int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1,
                                    NULL, 0);
   if (length == 0)
      return NULL;

   wchar_t *wide_path = malloc((size_t)length * sizeof(wchar_t));
   if (!wide_path) {
      errno = ENOMEM;
      return NULL;
   }

   if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1,
                           wide_path, length) == 0) {
      free(wide_path);
      return NULL;
   }

   return wide_path;
}

FILE *
mesa_cache_db_win32_fopen(const char *path)
{
   wchar_t *wide_path = mesa_cache_db_win32_path_from_utf8(path);
   if (!wide_path) {
      mesa_db_win32_log_failure("UTF-8 to UTF-16 path conversion", path,
                                errno ? 0 : GetLastError(), errno,
                                &open_failure_count);
      return NULL;
   }

   int fd = _wopen(wide_path, _O_CREAT | _O_RDWR | _O_BINARY | _O_NOINHERIT,
                   _S_IREAD | _S_IWRITE);
   int crt_error = errno;

   free(wide_path);

   if (fd < 0) {
      mesa_db_win32_log_failure("open", path, 0, crt_error,
                                &open_failure_count);
      return NULL;
   }

   FILE *file = _fdopen(fd, "r+b");
   if (!file) {
      crt_error = errno;
      _close(fd);
      mesa_db_win32_log_failure("_fdopen", path, 0, crt_error,
                                &open_failure_count);
      return NULL;
   }

   return file;
}

int
mesa_cache_db_win32_flock(FILE *file, int op)
{
   intptr_t handle = _get_osfhandle(_fileno(file));
   if (handle == -1) {
      mesa_db_win32_log_failure("get file handle", NULL, 0, EBADF,
                                &lock_failure_count);
      return -1;
   }

   OVERLAPPED overlapped = { 0 };
   overlapped.Offset = MESA_CACHE_DB_WIN32_LOCK_OFFSET_LOW;
   overlapped.OffsetHigh = MESA_CACHE_DB_WIN32_LOCK_OFFSET_HIGH;

   BOOL success;

   if (op == LOCK_EX) {
      success = LockFileEx((HANDLE)handle, LOCKFILE_EXCLUSIVE_LOCK, 0,
                           MESA_CACHE_DB_WIN32_LOCK_LENGTH, 0, &overlapped);
   } else if (op == LOCK_UN) {
      success = UnlockFileEx((HANDLE)handle, 0,
                             MESA_CACHE_DB_WIN32_LOCK_LENGTH, 0, &overlapped);
   } else {
      mesa_db_win32_log_failure("lock with unsupported operation", NULL, 0,
                                EINVAL, &lock_failure_count);
      return -1;
   }

   if (!success) {
      mesa_db_win32_log_failure(op == LOCK_EX ? "LockFileEx" : "UnlockFileEx",
                                NULL, GetLastError(), 0, &lock_failure_count);
      return -1;
   }

   return 0;
}

bool
mesa_cache_db_win32_truncate(FILE *file, long pos)
{
   fflush(file);

   errno_t result = _chsize_s(_fileno(file), (__int64)pos);
   if (result != 0) {
      mesa_db_win32_log_failure("truncate", NULL, 0, result,
                                &truncate_failure_count);
      return false;
   }

   return true;
}

bool
mesa_cache_db_win32_unlink(const char *path)
{
   wchar_t *wide_path = mesa_cache_db_win32_path_from_utf8(path);
   if (!wide_path)
      return false;

   int result = _wunlink(wide_path);

   free(wide_path);

   return result == 0;
}

bool
mesa_cache_db_win32_mkdir(const char *path)
{
   wchar_t *wide_path = mesa_cache_db_win32_path_from_utf8(path);
   if (!wide_path) {
      mesa_db_win32_log_failure("UTF-8 to UTF-16 path conversion", path,
                                errno ? 0 : GetLastError(), errno,
                                &mkdir_failure_count);
      return false;
   }

   int result = _wmkdir(wide_path);
   int crt_error = errno;

   free(wide_path);

   if (result != 0 && crt_error != EEXIST) {
      mesa_db_win32_log_failure("create directory", path, 0, crt_error,
                                &mkdir_failure_count);
      return false;
   }

   return true;
}

uint64_t
mesa_cache_db_win32_clamp_part_size(uint64_t requested)
{
   if (requested > MESA_CACHE_DB_WIN32_MAX_PART_SIZE) {
      if (clamp_reason_count == 0) {
         mesa_logw("shader cache database: requested part size %" PRIu64
                   " bytes, using %u bytes: Windows file offsets are 32-bit",
                   requested, MESA_CACHE_DB_WIN32_MAX_PART_SIZE);
         clamp_reason_count = 1;
      }
      clamp_count += 1;
      return MESA_CACHE_DB_WIN32_MAX_PART_SIZE;
   }

   return requested;
}

unsigned long
mesa_cache_db_win32_clamp_part_size_count(void)
{
   return clamp_count;
}

unsigned long
mesa_cache_db_win32_clamp_reason_count(void)
{
   return clamp_reason_count;
}

#endif /* DETECT_OS_WINDOWS */
