/*
 * Copyright © 2014 Broadcom
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE.
 */

#ifndef TGSI_TO_NIR_H
#define TGSI_TO_NIR_H

#include "compiler/nir/nir_defines.h"
#include "pipe/p_screen.h"

#ifdef __cplusplus
extern "C" {
#endif

struct nir_shader *
tgsi_to_nir(const void *tgsi_tokens,
            struct pipe_screen *screen,
            bool allow_disk_cache);

/* tgsi_to_nir() 与 tgsi_to_nir_noscreen() 对翻不了的 TGSI 返回 NULL，不中止
 * 进程。本函数返回本线程最近一次调用的失败原因（写明操作码、寄存器、语义或
 * 取值）；那一次成功时返回 NULL。指针在本线程下一次调用之前有效。
 */
const char *
tgsi_to_nir_last_error(void);

/* 与 tgsi_to_nir() 相同；另把失败原因写进调用方的缓冲区 reason（reason_size
 * 字节，以 0 结尾，超长时截断），成功时写空串。原因由调用方保存，不经共享
 * 的状态。reason 可以为 NULL。
 */
struct nir_shader *
tgsi_to_nir_reason(const void *tgsi_tokens,
                   struct pipe_screen *screen,
                   bool allow_disk_cache,
                   char *reason, size_t reason_size);

struct nir_shader *
tgsi_to_nir_noscreen(const void *tgsi_tokens,
                     const nir_shader_compiler_options *options);

#ifdef __cplusplus
}
#endif

#endif
