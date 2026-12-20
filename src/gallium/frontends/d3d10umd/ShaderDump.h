/**************************************************************************
 *
 * Copyright 2012-2021 VMware, Inc.
 * All Rights Reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sub license, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT. IN NO EVENT SHALL
 * THE COPYRIGHT HOLDERS, AUTHORS AND/OR ITS SUPPLIERS BE LIABLE FOR ANY CLAIM,
 * DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE
 * USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * The above copyright notice and this permission notice (including the
 * next paragraph) shall be included in all copies or substantial portions
 * of the Software.
 *
 **************************************************************************/

/*
 * ShaderDump.h --
 *    Functions for printing out shaders.
 */

#ifndef SHADER_DUMP_H
#define SHADER_DUMP_H

#ifdef __cplusplus
extern "C" {
#endif

/* 转储的路径只在这里定义：开发板的临时目录（与用户态日志同一处）之下的
 * 开关文件与转储目录。DX10_SHADER_DUMP_PARENT 是建目录时的上一级。 */
#define DX10_SHADER_DUMP_PARENT "C:\\rock5t"
#define DX10_SHADER_DUMP_ROOT DX10_SHADER_DUMP_PARENT "\\tmp"
#define DX10_SHADER_DUMP_DIR DX10_SHADER_DUMP_ROOT "\\shaders"
#define DX10_SHADER_DUMP_SWITCH_PATH DX10_SHADER_DUMP_ROOT "\\rk_umd_dump_shaders.txt"

/* 转储开关的三种取值：开关文件不存在为 OFF（缺省，只写日志行、不写文件）；
 * 存在为 FAILURES（转储翻译失败的着色器）；内容以 "all" 开头为 ALL（另外
 * 转储每一个建出的着色器）。进程内第一次查询时读一次。 */
enum dx10_shader_dump_mode {
   DX10_SHADER_DUMP_OFF = 0,
   DX10_SHADER_DUMP_FAILURES = 1,
   DX10_SHADER_DUMP_ALL = 2,
};

enum dx10_shader_dump_mode
dx10_shader_dump_mode(void);

void
dx10_shader_dump_binary(const unsigned *code);

void
dx10_shader_dump_tokens(const unsigned *code);

void
dx10_shader_dump_begin(const unsigned *code, const char *stage);

void
dx10_shader_dump_end(void);

void
dx10_shader_dump_failure(const char *function, unsigned line,
                         const char *reason);

/* 翻译遇到做不了的输入（调用方把它变成建着色器失败，不中止进程）。第一个
 * 原因按本线程存一份拷贝，reason 可以是调用方的临时缓冲；翻译入口开头清空。 */
void
dx10_shader_fatal(const char *function, unsigned line, const char *reason);

void
dx10_shader_fatal_reset(void);

const char *
dx10_shader_fatal_reason(void);

/* 本线程从上一次 dx10_shader_fatal_reset 起调用 dx10_shader_dump_failure 的
 * 次数，即应写出的 "shader translation failure" 行数（没有在 Create*Shader
 * 里、行没有真正写出时也计入）。翻译返回成功而次数不为 0，说明有指令被按
 * 不支持处理，单测据此把这种结果判为失败。 */
unsigned
dx10_shader_failure_count(void);

/* abort 钩子调用：回本线程的一行说明（不经 CRT），按转储开关写或不写字节码
 *（关着时行里 dump=off）；不在建着色器期间返回 NULL。 */
const char *
dx10_shader_dump_abort(void);

#ifdef __cplusplus
}

class Dx10ShaderDumpScope {
public:
   Dx10ShaderDumpScope(const unsigned *code, const char *stage)
   {
      dx10_shader_dump_begin(code, stage);
   }

   ~Dx10ShaderDumpScope()
   {
      dx10_shader_dump_end();
   }

   Dx10ShaderDumpScope(const Dx10ShaderDumpScope &) = delete;
   Dx10ShaderDumpScope &operator=(const Dx10ShaderDumpScope &) = delete;
};
#endif

#endif /* SHADER_DUMP_H */
