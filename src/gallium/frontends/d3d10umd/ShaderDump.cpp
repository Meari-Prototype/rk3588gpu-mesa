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
 * ShaderDump.c --
 *    Functions for printing out shaders.
 */

#include "DriverIncludes.h"

#include "ShaderDump.h"
#include "Debug.h"
#include "util/mesa-sha1.h"
#include "util/u_debug.h"

/*
 * 着色器字节码的转储。
 *
 * 开关只有一个：DX10_SHADER_DUMP_SWITCH_PATH 这个文件。文件不存在时（缺省）
 * 不写任何文件，翻译失败只写日志行（行里 dump=off）；文件存在时转储翻译失败
 * 的着色器；文件内容以 "all" 开头时另外转储每一个建出的着色器。开关在进程内
 * 第一次建着色器时读一次。转储目录与开关文件都在 DX10_SHADER_DUMP_ROOT 之下，
 * 路径只在 ShaderDump.h 定义一处。
 *
 * 文件名是字节码的 SHA1，同内容只写一次；单个字节码超过 64 KiB 不写；每个
 * 进程最多新写 512 个文件，写满后记 count-limit。上限按本进程新写的个数计，
 * 写之前不枚举目录。
 */

#define DX10_SHADER_DUMP_MAX_FILES 512u
#define DX10_SHADER_DUMP_MAX_BYTES (64u * 1024u)

struct dx10_shader_dump_context {
   const unsigned *code;
   unsigned dwords;
   const char *stage;
};

static thread_local struct dx10_shader_dump_context g_shader_context;
static thread_local char g_abort_line[512];

static INIT_ONCE g_mode_once = INIT_ONCE_STATIC_INIT;
static INIT_ONCE g_mutex_once = INIT_ONCE_STATIC_INIT;
static enum dx10_shader_dump_mode g_dump_mode = DX10_SHADER_DUMP_OFF;
static HANDLE g_dump_mutex;
static volatile LONG g_dump_created;

static char *
dx10_shader_dump_append(char *p, char *end, const char *text);

enum dx10_shader_dump_result {
   DX10_SHADER_DUMP_CREATED,
   DX10_SHADER_DUMP_DUPLICATE,
   DX10_SHADER_DUMP_BAD_SIZE,
   DX10_SHADER_DUMP_FILE_LIMIT,
   DX10_SHADER_DUMP_IO_ERROR,
   DX10_SHADER_DUMP_MUTEX_ERROR,
   DX10_SHADER_DUMP_SWITCHED_OFF,
};

/* 读开关文件：不存在或是目录为关；存在时按内容的前三个字节分"全部"与"只转储
 * 失败"。只用 Win32 调用：abort 钩子的路径里也会走到这里。 */
static BOOL CALLBACK
dx10_shader_dump_mode_open(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
   DWORD attrs, got = 0;
   char head[3] = {0, 0, 0};
   HANDLE file;

   (void)once; (void)param; (void)ctx;
   attrs = GetFileAttributesA(DX10_SHADER_DUMP_SWITCH_PATH);
   if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY))
      return TRUE;

   g_dump_mode = DX10_SHADER_DUMP_FAILURES;
   file = CreateFileA(DX10_SHADER_DUMP_SWITCH_PATH, GENERIC_READ,
                      FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                      FILE_ATTRIBUTE_NORMAL, NULL);
   if (file != INVALID_HANDLE_VALUE) {
      if (ReadFile(file, head, sizeof head, &got, NULL) && got == sizeof head &&
          head[0] == 'a' && head[1] == 'l' && head[2] == 'l')
         g_dump_mode = DX10_SHADER_DUMP_ALL;
      CloseHandle(file);
   }
   return TRUE;
}

enum dx10_shader_dump_mode
dx10_shader_dump_mode(void)
{
   InitOnceExecuteOnce(&g_mode_once, dx10_shader_dump_mode_open, NULL, NULL);
   return g_dump_mode;
}

static BOOL CALLBACK
dx10_shader_dump_mutex_open(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
   (void)once; (void)param; (void)ctx;
   g_dump_mutex = CreateMutexA(NULL, FALSE,
                               "Local\\D3D10UMD-S8-37-ShaderDump");
   return TRUE;
}

static bool
dx10_shader_dump_create_dirs(void)
{
   static const char *const dirs[] = {
      DX10_SHADER_DUMP_PARENT,
      DX10_SHADER_DUMP_ROOT,
      DX10_SHADER_DUMP_DIR,
   };

   for (unsigned i = 0; i < ARRAY_SIZE(dirs); ++i) {
      if (!CreateDirectoryA(dirs[i], NULL) &&
          GetLastError() != ERROR_ALREADY_EXISTS)
         return false;
   }
   return true;
}

static const char *
dx10_shader_dump_result_name(enum dx10_shader_dump_result result)
{
   switch (result) {
   case DX10_SHADER_DUMP_CREATED: return "created";
   case DX10_SHADER_DUMP_DUPLICATE: return "duplicate";
   case DX10_SHADER_DUMP_BAD_SIZE: return "size-limit";
   case DX10_SHADER_DUMP_FILE_LIMIT: return "count-limit";
   case DX10_SHADER_DUMP_IO_ERROR: return "io-error";
   case DX10_SHADER_DUMP_MUTEX_ERROR: return "mutex-error";
   case DX10_SHADER_DUMP_SWITCHED_OFF: return "off";
   default: return "unknown";
   }
}

/* 把本线程当前建着色器的字节码写进转储目录。开关关着时不建目录、不写文件，
 * 返回 DX10_SHADER_DUMP_SWITCHED_OFF。 */
static enum dx10_shader_dump_result
dx10_shader_dump_save(char path[MAX_PATH])
{
   static const char digits[] = "0123456789abcdef";
   unsigned char digest[SHA1_DIGEST_LENGTH];
   char hash[SHA1_DIGEST_LENGTH * 2 + 1];
   char *p;
   unsigned bytes;
   DWORD wait, written;
   HANDLE file;
   enum dx10_shader_dump_result result = DX10_SHADER_DUMP_IO_ERROR;

   path[0] = '\0';
   if (dx10_shader_dump_mode() == DX10_SHADER_DUMP_OFF)
      return DX10_SHADER_DUMP_SWITCHED_OFF;
   if (!g_shader_context.code || g_shader_context.dwords < 2 ||
       g_shader_context.dwords > DX10_SHADER_DUMP_MAX_BYTES / sizeof(unsigned))
      return DX10_SHADER_DUMP_BAD_SIZE;
   bytes = g_shader_context.dwords * sizeof(unsigned);

   if (!dx10_shader_dump_create_dirs())
      return DX10_SHADER_DUMP_IO_ERROR;

   InitOnceExecuteOnce(&g_mutex_once, dx10_shader_dump_mutex_open, NULL, NULL);
   if (!g_dump_mutex)
      return DX10_SHADER_DUMP_MUTEX_ERROR;
   wait = WaitForSingleObject(g_dump_mutex, 1000);
   if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED)
      return DX10_SHADER_DUMP_MUTEX_ERROR;

   _mesa_sha1_compute(g_shader_context.code, bytes, digest);
   for (unsigned i = 0; i < sizeof digest; ++i) {
      hash[i * 2] = digits[digest[i] >> 4];
      hash[i * 2 + 1] = digits[digest[i] & 0xf];
   }
   hash[sizeof hash - 1] = '\0';
   p = dx10_shader_dump_append(path, path + MAX_PATH, DX10_SHADER_DUMP_DIR "\\");
   p = dx10_shader_dump_append(p, path + MAX_PATH, hash);
   p = dx10_shader_dump_append(p, path + MAX_PATH, ".dxbc");
   *p = '\0';

   DWORD attrs = GetFileAttributesA(path);
   if (attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
      result = DX10_SHADER_DUMP_DUPLICATE;
      goto done;
   }

   if ((unsigned)g_dump_created >= DX10_SHADER_DUMP_MAX_FILES) {
      result = DX10_SHADER_DUMP_FILE_LIMIT;
      goto done;
   }

   file = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_NEW,
                      FILE_ATTRIBUTE_NORMAL, NULL);
   if (file == INVALID_HANDLE_VALUE) {
      if (GetLastError() == ERROR_FILE_EXISTS ||
          GetLastError() == ERROR_ALREADY_EXISTS)
         result = DX10_SHADER_DUMP_DUPLICATE;
      goto done;
   }

   if (WriteFile(file, g_shader_context.code, bytes, &written, NULL) &&
       written == bytes) {
      result = DX10_SHADER_DUMP_CREATED;
   }
   CloseHandle(file);
   if (result == DX10_SHADER_DUMP_CREATED)
      InterlockedIncrement(&g_dump_created);
   else
      DeleteFileA(path);

done:
   ReleaseMutex(g_dump_mutex);
   return result;
}

static char *
dx10_shader_dump_append(char *p, char *end, const char *text)
{
   while (p < end - 1 && *text)
      *p++ = *text++;
   return p;
}

static void
dump_uints(const unsigned *data,
           unsigned count)
{
   unsigned i;

   for (i = 0; i < count; i++) {
      if (i % 8 == 7) {
         debug_printf("0x%08x,\n", data[i]);
      } else {
         debug_printf("0x%08x, ", data[i]);
      }
   }
   if (i % 8) {
      debug_printf("\n");
   }
}

void
dx10_shader_dump_binary(const unsigned *code)
{
   /* code[1] 是字节码自报的 DWORD 个数。坏字节码可以报到 0xffffffff，照它打印
    * 会读到缓冲之外直至进程崩溃；与落盘同一上限，超出时只打印上限内的部分。 */
   const unsigned limit = DX10_SHADER_DUMP_MAX_BYTES / sizeof(unsigned);

   if (!code)
      return;
   dump_uints(code, code[1] <= limit ? code[1] : limit);
}


void
dx10_shader_dump_tokens(const unsigned *code)
{
   /*
    * TODO: Dump SM4/5 disassembly via D3DDisassemble.  However this requires
    * rebuilding DXBC container.
    */
   dx10_shader_dump_binary(code);
}

void
dx10_shader_dump_begin(const unsigned *code, const char *stage)
{
   g_shader_context.code = code;
   g_shader_context.dwords = code ? code[1] : 0;
   g_shader_context.stage = stage;

   if (code && dx10_shader_dump_mode() == DX10_SHADER_DUMP_ALL) {
      char path[MAX_PATH];
      enum dx10_shader_dump_result result = dx10_shader_dump_save(path);
      if (result == DX10_SHADER_DUMP_CREATED)
         DebugPrintf("shader dump: stage=%s path=%s\n", stage, path);
   }
}

void
dx10_shader_dump_end(void)
{
   g_shader_context.code = NULL;
   g_shader_context.dwords = 0;
   g_shader_context.stage = NULL;
}

/* dx10_shader_failure_count 的计数；dx10_shader_fatal_reset 清零。 */
static thread_local unsigned g_failure_count;

void
dx10_shader_dump_failure(const char *function, unsigned line,
                         const char *reason)
{
   char path[MAX_PATH];
   enum dx10_shader_dump_result result;

   g_failure_count++;

   if (!g_shader_context.code)
      return;

   result = dx10_shader_dump_save(path);
   DebugPrintf("shader translation failure: stage=%s at %s:%u (%s); "
               "dump=%s%s%s\n",
               g_shader_context.stage ? g_shader_context.stage : "unknown",
               function, line, reason,
               dx10_shader_dump_result_name(result),
               path[0] ? " path=" : "", path);
}
/* 翻译遇到做不了的输入：记下本线程的第一个原因（翻译入口开头清空），同时写
 * 失败日志并落盘字节码。原因存一份拷贝，调用方可以传栈上拼好的文字；翻译
 * 返回之后建着色器入口仍按 dx10_shader_fatal_reason 读它。 */
static thread_local char g_fatal_reason_text[384];
static thread_local bool g_fatal_reason_set;

void
dx10_shader_fatal(const char *function, unsigned line, const char *reason)
{
   if (!g_fatal_reason_set) {
      snprintf(g_fatal_reason_text, sizeof g_fatal_reason_text, "%s",
               reason ? reason : "unknown");
      g_fatal_reason_set = true;
   }
   dx10_shader_dump_failure(function, line, reason);
   DebugPrintf("%s:%u XXX %s\n", function, line, reason);
}

void
dx10_shader_fatal_reset(void)
{
   g_fatal_reason_set = false;
   g_fatal_reason_text[0] = '\0';
   g_failure_count = 0;
}

unsigned
dx10_shader_failure_count(void)
{
   return g_failure_count;
}

const char *
dx10_shader_fatal_reason(void)
{
   return g_fatal_reason_set ? g_fatal_reason_text : NULL;
}

const char *
dx10_shader_dump_abort(void)
{
   char path[MAX_PATH];
   enum dx10_shader_dump_result result;
   char *p = g_abort_line;
   char *end = g_abort_line + sizeof g_abort_line;

   if (!g_shader_context.code)
      return NULL;

   result = dx10_shader_dump_save(path);
   p = dx10_shader_dump_append(p, end, "shader dump: stage=");
   p = dx10_shader_dump_append(p, end,
                               g_shader_context.stage ?
                               g_shader_context.stage : "unknown");
   p = dx10_shader_dump_append(p, end, " dump=");
   p = dx10_shader_dump_append(p, end,
                               dx10_shader_dump_result_name(result));
   if (path[0]) {
      p = dx10_shader_dump_append(p, end, " path=");
      p = dx10_shader_dump_append(p, end, path);
   }
   *p = '\0';
   return g_abort_line;
}
