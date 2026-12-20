/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * GLsync 等待结果的处理，主机单测。
 *
 * 覆盖 rusticl_wgl.h 的 rusticl_wgl_wait_action：glClientWaitSync 的四个返回值各一遍，
 * 再加表外的三个值。取值直接对照 GL 头（GL/gl.h 与 GL/glext.h）的原宏，抄错时测试失败。
 * 只算一个整数，不建 GL 上下文，也不访问 opengl32.dll。
 * 文档：CMP-FEAT-GLSH
 */

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

/* gl.h 自己包含 windows.h 与 glext.h；GLsync 与等待结果的原宏都在里面 */
#include <GL/gl.h>

#include "rusticl_wgl.h"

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

int
main(void)
{
   /* 本头抄的 GL 返回值与 GL 头逐个对照，写错一位就让测试失败 */
   CHECK(RUSTICL_WGL_GL_ALREADY_SIGNALED == GL_ALREADY_SIGNALED,
         "GL_ALREADY_SIGNALED mismatch: 0x%x", GL_ALREADY_SIGNALED);
   CHECK(RUSTICL_WGL_GL_TIMEOUT_EXPIRED == GL_TIMEOUT_EXPIRED,
         "GL_TIMEOUT_EXPIRED mismatch: 0x%x", GL_TIMEOUT_EXPIRED);
   CHECK(RUSTICL_WGL_GL_CONDITION_SATISFIED == GL_CONDITION_SATISFIED,
         "GL_CONDITION_SATISFIED mismatch: 0x%x", GL_CONDITION_SATISFIED);
   CHECK(RUSTICL_WGL_GL_WAIT_FAILED == GL_WAIT_FAILED,
         "GL_WAIT_FAILED mismatch: 0x%x", GL_WAIT_FAILED);
   CHECK(RUSTICL_WGL_SYNC_FLUSH_COMMANDS_BIT == GL_SYNC_FLUSH_COMMANDS_BIT,
         "GL_SYNC_FLUSH_COMMANDS_BIT mismatch: 0x%x", GL_SYNC_FLUSH_COMMANDS_BIT);
   CHECK(RUSTICL_WGL_TIMEOUT_IGNORED == GL_TIMEOUT_IGNORED,
         "GL_TIMEOUT_IGNORED mismatch: 0x%llx",
         (unsigned long long)RUSTICL_WGL_TIMEOUT_IGNORED);

   /* 三个动作各不相同：调用方按它们决定等完、再等或失败 */
   CHECK(RUSTICL_WGL_WAIT_DONE != RUSTICL_WGL_WAIT_RETRY,
         "WAIT_DONE and WAIT_RETRY share a value");
   CHECK(RUSTICL_WGL_WAIT_DONE != RUSTICL_WGL_WAIT_FAILED,
         "WAIT_DONE and WAIT_FAILED share a value");
   CHECK(RUSTICL_WGL_WAIT_RETRY != RUSTICL_WGL_WAIT_FAILED,
         "WAIT_RETRY and WAIT_FAILED share a value");

   /* 两个成功值都表示等完 */
   CHECK(rusticl_wgl_wait_action(GL_ALREADY_SIGNALED) == RUSTICL_WGL_WAIT_DONE,
         "GL_ALREADY_SIGNALED was not treated as done");
   CHECK(rusticl_wgl_wait_action(GL_CONDITION_SATISFIED) == RUSTICL_WGL_WAIT_DONE,
         "GL_CONDITION_SATISFIED was not treated as done");

   /* 不限时不会超时；出现时再等一次，不当失败 */
   CHECK(rusticl_wgl_wait_action(GL_TIMEOUT_EXPIRED) == RUSTICL_WGL_WAIT_RETRY,
         "GL_TIMEOUT_EXPIRED was not treated as retry");

   /* 失败 */
   CHECK(rusticl_wgl_wait_action(GL_WAIT_FAILED) == RUSTICL_WGL_WAIT_FAILED,
         "GL_WAIT_FAILED was not treated as failed");

   /* 表外的值按失败处理，不再循环等待 */
   CHECK(rusticl_wgl_wait_action(0) == RUSTICL_WGL_WAIT_FAILED,
         "zero was not treated as failed");
   CHECK(rusticl_wgl_wait_action(GL_WAIT_FAILED + 1) == RUSTICL_WGL_WAIT_FAILED,
         "a value past GL_WAIT_FAILED was not treated as failed");
   CHECK(rusticl_wgl_wait_action(UINT_MAX) == RUSTICL_WGL_WAIT_FAILED,
         "UINT_MAX was not treated as failed");

   if (failures) {
      printf("rusticl_wgl_sync: %d failure(s)\n", failures);
      return 1;
   }
   printf("rusticl_wgl_sync: all checks passed\n");
   return 0;
}
