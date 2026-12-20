/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 计算派发取批之后的判定（pan_launch_guard.h）的 x64 主机单测。
 *
 * 判定与 panfrost_launch_grid 共用一份。输入取开发板 Math 组崩溃前后的状态：
 * 原组号 2147483712（0x80000040）、上下文等待点 12831、提交失败后重建，建新组
 * 返回 0xC0000017，上下文记 is_init 0、组句柄清零，下一次建批失败。没有这项判定时，
 * 派发以这个空批次进入 panfrost_batch_add_bo，崩溃在 RusticlOpenCL 内。
 *
 * 空批的另一个来源是普通建批分配失败，此时 is_init 仍为真，两者都要拒绝。
 * 文档：CMP-CTS-CTS
 */

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "pan_launch_guard.h"

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

/* 开发板实测：提交失败时的组号与上下文等待点 */
#define BOARD_GROUP 2147483712u
#define BOARD_POINT 12831u

static void
test_reinit_failed_next_launch(void)
{
   /* 崩溃前：组可用，取批成功 */
   static const char batch_storage;
   struct pan_launch_guard_input before = {
      .batch = &batch_storage,
      .is_init = true,
      .group_handle = BOARD_GROUP,
   };

   CHECK(pan_launch_guard_action(&before) == PAN_LAUNCH_GUARD_PROCEED);

   /* 重建失败：组句柄清零、is_init 置假，下一次建批返回空指针 */
   struct pan_launch_guard_input after = {
      .batch = NULL,
      .is_init = false,
      .group_handle = 0,
   };

   CHECK(pan_launch_guard_action(&after) == PAN_LAUNCH_GUARD_REFUSE);
   CHECK(strcmp(pan_launch_guard_refusal_reason(&after),
                "context lost (reinit failed)") == 0);

   /* 重建成功后的下一次提交正常放行 */
   struct pan_launch_guard_input rebuilt = {
      .batch = &batch_storage,
      .is_init = true,
      .group_handle = BOARD_GROUP + 1,
   };

   CHECK(pan_launch_guard_action(&rebuilt) == PAN_LAUNCH_GUARD_PROCEED);
}

static void
test_batch_allocation_failed(void)
{
   /* 上下文仍可用，但建批时分配失败（OOM 一类） */
   struct pan_launch_guard_input in = {
      .batch = NULL,
      .is_init = true,
      .group_handle = BOARD_GROUP,
   };

   CHECK(pan_launch_guard_action(&in) == PAN_LAUNCH_GUARD_REFUSE);
   CHECK(strcmp(pan_launch_guard_refusal_reason(&in),
                "batch allocation failed") == 0);
}

static void
test_healthy_launch(void)
{
   static const char batch_storage;

   /* 无复位、正常取批：放行，原因串只在拒绝时使用 */
   struct pan_launch_guard_input in = {
      .batch = &batch_storage,
      .is_init = true,
      .group_handle = BOARD_GROUP,
   };

   CHECK(pan_launch_guard_action(&in) == PAN_LAUNCH_GUARD_PROCEED);
}

int
main(void)
{
   test_reinit_failed_next_launch();
   test_batch_allocation_failed();
   test_healthy_launch();

   if (g_failures) {
      fprintf(stderr, "%d failure(s)\n", g_failures);
      return 1;
   }

   printf("pan_launch_guard: all checks passed\n");
   return 0;
}
