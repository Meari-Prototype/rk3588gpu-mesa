/*
 * Copyright 2022 LingMan.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <sys/mman.h>

/* 内核 printf 的输出流：取进程当前的标准输出。每批输出开一次，写完交给
 * rusticl_printf_stream_close，它负责把内容写出去 */
FILE *rusticl_printf_stream_open(void);
void rusticl_printf_stream_close(FILE *stream);
FILE *stderr_ptr(void);

const char* mesa_version_string(void);
