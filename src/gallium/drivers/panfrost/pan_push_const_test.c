/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 推送常量从真缓冲取数时的绑定范围（pan_push_const.h），主机单测。
 *
 * 输入：
 *   - D3D11.1 的常量窗口：VSSetConstantBuffers1 的 FirstConstant 与 NumConstants
 *     以 16 字节的常量计，取 16 的倍数，NumConstants 最多 4096（65536 字节）
 *     [SDK: um/d3d11.h 的 D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT]。
 *     前端 d3d10umd 把窗口
 *     装进 pipe_constant_buffer 的 buffer_offset 与 buffer_size，越过缓冲末尾的部分
 *     截掉（UmdPolicy.h 的 CbWindowFor）。
 *   - 推送字的偏移上限：PAN_MAX_PUSH 为 128 个字（src/panfrost/compiler/pan_compiler.h），
 *     偏移最大 508 字节。
 *   - 尚未在开发板上取到这一路的实测值；下面的取值按上述规则构造，每组注明来源。
 * 文档：D3D-LOAD-D111
 */

#include <inttypes.h>
#include <stdio.h>

#include "pan_push_const.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

struct window_case {
   const char *what;
   uint64_t buffer_offset, buffer_size, resource_size;
   uint64_t want_window;
};

struct word_case {
   const char *what;
   uint32_t word_offset;
   uint64_t window;
   bool want_in;
};

int
main(void)
{
   static const struct window_case windows[] = {
      /* 整个缓冲作为 cb0（D3D11.0 的 VSSetConstantBuffers） */
      { "whole 16-byte buffer", 0, 16, 16, 16 },
      { "whole 64 KiB buffer (4096 constants)", 0, 65536, 65536, 65536 },
      /* 窗口落在缓冲尾部：4096 字节的缓冲，FirstConstant 240、NumConstants 16 */
      { "window at the buffer tail", 3840, 256, 4096, 256 },
      /* CbWindowFor 截掉之前的形态：窗口越过缓冲末尾，按资源末尾截 */
      { "window crossing the buffer end", 3840, 512, 4096, 256 },
      /* FirstConstant 在缓冲之外：前端给空窗口，缓冲仍绑着 */
      { "window starting past the end", 4096, 256, 4096, 0 },
      { "empty window on a bound buffer", 256, 0, 4096, 0 },
   };

   for (unsigned i = 0; i < sizeof(windows) / sizeof(windows[0]); i++) {
      const struct window_case *c = &windows[i];
      uint64_t got = pan_push_const_window(c->buffer_offset, c->buffer_size,
                                           c->resource_size);

      CHECK(got == c->want_window,
            "%s: offset %" PRIu64 " size %" PRIu64 " resource %" PRIu64
            " -> %" PRIu64 ", want %" PRIu64,
            c->what, c->buffer_offset, c->buffer_size, c->resource_size, got,
            c->want_window);
   }

   static const struct word_case words[] = {
      /* 16 字节的缓冲，着色器读 cb0[100]（偏移 1600）：越界，按 0 */
      { "cb0[100] on a 16-byte buffer", 1600, 16, false },
      { "cb0[0].w on a 16-byte buffer", 12, 16, true },
      { "first word past a 16-byte buffer", 16, 16, false },
      /* 窗口在尾部（256 字节）：最后一个字在内，下一个字越界 */
      { "last word of a tail window", 252, 256, true },
      { "first word past a tail window", 256, 256, false },
      /* 推送字偏移的上限 508：窗口 256 字节时越界，窗口 512 字节时在内 */
      { "highest pushable word, 256-byte window", 508, 256, false },
      { "highest pushable word, 512-byte window", 508, 512, true },
      /* 空窗口：任何字都按 0 */
      { "any word in an empty window", 0, 0, false },
      /* 字跨过窗口末尾（窗口长度不是 4 的倍数时） */
      { "word straddling the window end", 8, 10, false },
   };

   for (unsigned i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
      const struct word_case *c = &words[i];
      bool got = pan_push_const_word_in_window(c->word_offset, c->window);

      CHECK(got == c->want_in, "%s: offset %u window %" PRIu64 " -> %d, want %d",
            c->what, c->word_offset, c->window, (int)got, (int)c->want_in);
   }

   /* 来源缓冲能不能在 CPU 上读（pan_push_const_source_of）。三个输入是
    * panfrost_resource 的 bo 是否为空、gpu_va_only 与 pan_bo_is_unmappable_import
    * 的结果；只有 GPU 地址的平铺缓冲 bo 恒为 NULL（pan_resource.h），gpu_va_only
    * 为真而 bo 非空的组合不出现，仍按没有 BO 判。 */
   static const struct {
      const char *what;
      bool has_bo, gpu_va_only, unmappable;
      enum pan_push_const_source want;
   } sources[] = {
      { "ordinary buffer with a BO", true, false, false,
        PAN_PUSH_CONST_SOURCE_MAPPED },
      { "tiled buffer (gpu_va_only, no BO)", false, true, false,
        PAN_PUSH_CONST_SOURCE_GPU_VA_ONLY },
      { "no BO without gpu_va_only", false, false, false,
        PAN_PUSH_CONST_SOURCE_GPU_VA_ONLY },
      { "gpu_va_only with a BO", true, true, false,
        PAN_PUSH_CONST_SOURCE_GPU_VA_ONLY },
      /* 私有标志 0x21（F_DISPLAYABLE | F_NO_CPU_VISIBLE）的共享分配导入 */
      { "unmappable shared import", true, false, true,
        PAN_PUSH_CONST_SOURCE_UNMAPPABLE },
   };

   for (unsigned i = 0; i < sizeof(sources) / sizeof(sources[0]); i++) {
      enum pan_push_const_source got = pan_push_const_source_of(
         sources[i].has_bo, sources[i].gpu_va_only, sources[i].unmappable);

      CHECK(got == sources[i].want, "%s: -> %s, want %s", sources[i].what,
            pan_push_const_source_name(got),
            pan_push_const_source_name(sources[i].want));
   }

   if (failures) {
      printf("pan_push_const_test: %d failure(s)\n", failures);
      return 1;
   }

   printf("pan_push_const_test: all checks passed\n");
   return 0;
}
