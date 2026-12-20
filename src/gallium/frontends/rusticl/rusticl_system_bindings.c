/*
 * Copyright 2022 LingMan
 *
 * SPDX-License-Identifier: MIT
 */

#include "rusticl_system_bindings.h"

#include "git_sha1.h"

#ifdef _WIN32
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#endif

FILE *
rusticl_printf_stream_open(void)
{
#ifdef _WIN32
    /* 本库静态链接 C 运行库，库内的 stdout 只绑定库载入时的标准输出句柄。
     * 应用用 freopen 或 _dup2 重定向 stdout 时改的是进程的标准输出句柄，
     * 库内的 stdout 不跟着变。因此每次输出都按进程当前的标准输出句柄
     * 另开一个流，写完由 rusticl_printf_stream_close 关掉。
     * 复制出的句柄与原句柄共用文件位置，输出接在应用已写的内容之后。 */
    HANDLE cur = GetStdHandle(STD_OUTPUT_HANDLE);
    HANDLE dup = NULL;

    if (cur != NULL && cur != INVALID_HANDLE_VALUE &&
        DuplicateHandle(GetCurrentProcess(), cur, GetCurrentProcess(), &dup,
                        0, FALSE, DUPLICATE_SAME_ACCESS)) {
        int fd = _open_osfhandle((intptr_t)dup, _O_WRONLY | _O_TEXT);
        if (fd < 0) {
            CloseHandle(dup);
        } else {
            FILE *f = _fdopen(fd, "w");
            if (f != NULL)
                return f;
            /* _close 连同句柄一起关掉 */
            _close(fd);
        }
    }
    /* 进程没有标准输出（例如窗口程序）或复制失败时，退回库内的 stdout */
#endif
    return stdout;
}

void
rusticl_printf_stream_close(FILE *stream)
{
    if (stream == stdout)
        fflush(stream);
    else
        fclose(stream);
}

FILE *
stderr_ptr(void)
{
    return stderr;
}

const char*
mesa_version_string(void)
{
    return PACKAGE_VERSION MESA_GIT_SHA1;
}
