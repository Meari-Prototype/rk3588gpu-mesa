/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * pipe-loader 的 WDDM 后端里能脱离 Windows 的那部分的单测
 * （meson test，仅 x64 host）。测 pipe_loader_wddm.h 的三样纯函数：驱动名过滤、
 * 步骤名、失败日志行的格式。
 *
 * 输入里有开发板的原值：本驱动适配器的 LUID 0x00000000004F78C2
，同一个日志里其它适配器
 * 的 LUID 0x0000000000009CBF。建屏失败还没上过板，三种步骤的
 * 返回值按 pipe_loader_wddm.c 的折算规则传入全（NULL 记 -1，driconf 记 0）。
 * 文档：CMP-RCL-PROBE
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pipe_loader_wddm.h"

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

/* 开发板的两个 LUID：本驱动的适配器与 Microsoft Basic Render Driver */
#define LUID_BOARD_OURS     UINT64_C(0x00000000004F78C2)
#define LUID_BOARD_FOREIGN  UINT64_C(0x0000000000009CBF)

static void
check_line(const char *what, uint64_t luid, enum pipe_loader_wddm_step step,
           int rc, const char *want)
{
   char got[224];
   int n = pipe_loader_wddm_format_failure(got, sizeof got, luid, step, rc);

   if (n <= 0 || (size_t)n >= sizeof got) {
      fprintf(stderr, "FAIL %s: format returned %d (buffer 224)\n", what, n);
      ++g_failures;
      return;
   }
   if (strcmp(got, want) != 0) {
      fprintf(stderr, "FAIL %s:\n  want \"%s\"\n  got  \"%s\"\n", what, want, got);
      ++g_failures;
      return;
   }
   printf("ok %s: \"%s\"\n", what, got);
}

/* 失败日志行：LUID、步骤、返回值都要在，格式对不上就判这个测试不通过 */
static void
test_failure_line_format(void)
{
   check_line("kmod_dev/board-luid", LUID_BOARD_OURS,
              PIPE_LOADER_WDDM_STEP_KMOD_DEV, -1,
              "pipe_loader_wddm: probe failed: luid=0x00000000004f78c2 "
              "step=kmod_dev rc=-1 (logged once per step; later ones are only "
              "counted)");

   check_line("driconf/foreign-luid", LUID_BOARD_FOREIGN,
              PIPE_LOADER_WDDM_STEP_DRICONF, 0,
              "pipe_loader_wddm: probe failed: luid=0x0000000000009cbf "
              "step=driconf rc=0 (logged once per step; later ones are only "
              "counted)");

   check_line("screen_create/board-luid", LUID_BOARD_OURS,
              PIPE_LOADER_WDDM_STEP_SCREEN_CREATE, -1,
              "pipe_loader_wddm: probe failed: luid=0x00000000004f78c2 "
              "step=screen_create rc=-1 (logged once per step; later ones are "
              "only counted)");

   /* LUID 打包成 uint64 的两个 32 位都要写出来（高 32 位不是 0 的取值见 design
    * 的 LUID 约定），漏一半的格式在这里失败 */
   check_line("screen_create/high-half", UINT64_C(0x1A2B3C4D5E6F7081),
              PIPE_LOADER_WDDM_STEP_SCREEN_CREATE, -11,
              "pipe_loader_wddm: probe failed: luid=0x1a2b3c4d5e6f7081 "
              "step=screen_create rc=-11 (logged once per step; later ones are "
              "only counted)");
}

/* 缓冲区不够时：返回 snprintf 的值（大于等于 size），缓冲区有 NUL 结尾、不越界 */
static void
test_failure_line_truncation(void)
{
   char small[32];
   int n;

   memset(small, 'x', sizeof small);
   n = pipe_loader_wddm_format_failure(small, sizeof small, LUID_BOARD_OURS,
                                       PIPE_LOADER_WDDM_STEP_SCREEN_CREATE, -1);
   CHECK(n >= (int)sizeof small);
   CHECK(small[sizeof small - 1] == '\0');
   CHECK(strlen(small) == sizeof small - 1);
}

/* 步骤名：三个步骤各一个，越界的取值回 unknown（日志里不会出现空指针） */
static void
test_step_names(void)
{
   CHECK(strcmp(pipe_loader_wddm_step_name(PIPE_LOADER_WDDM_STEP_KMOD_DEV),
                "kmod_dev") == 0);
   CHECK(strcmp(pipe_loader_wddm_step_name(PIPE_LOADER_WDDM_STEP_DRICONF),
                "driconf") == 0);
   CHECK(strcmp(pipe_loader_wddm_step_name(PIPE_LOADER_WDDM_STEP_SCREEN_CREATE),
                "screen_create") == 0);
   CHECK(strcmp(pipe_loader_wddm_step_name(PIPE_LOADER_WDDM_STEP_COUNT),
                "unknown") == 0);
   CHECK(strcmp(pipe_loader_wddm_step_name((enum pipe_loader_wddm_step)99),
                "unknown") == 0);
}

/* 驱动名过滤：本后端只认 panfrost。rusticl 那侧的名单键就是这个名字，
 * 名字写岔（panthor、swrast、空串）等于探测不到设备，所以要挡住。 */
static void
test_driver_name_filter(void)
{
   CHECK(pipe_loader_wddm_driver_supported("panfrost"));
   CHECK(pipe_loader_wddm_driver_supported(PIPE_LOADER_WDDM_DRIVER_NAME));
   CHECK(strcmp(PIPE_LOADER_WDDM_DRIVER_NAME, "panfrost") == 0);

   CHECK(!pipe_loader_wddm_driver_supported("panthor"));
   CHECK(!pipe_loader_wddm_driver_supported("swrast"));
   CHECK(!pipe_loader_wddm_driver_supported("llvmpipe"));
   CHECK(!pipe_loader_wddm_driver_supported("Panfrost"));
   CHECK(!pipe_loader_wddm_driver_supported(""));
   CHECK(!pipe_loader_wddm_driver_supported(NULL));
}

int
main(void)
{
   test_failure_line_format();
   test_failure_line_truncation();
   test_step_names();
   test_driver_name_filter();

   printf("pipe_loader_wddm: %s (%d failure(s))\n",
          g_failures ? "FAIL" : "PASS", g_failures);
   return g_failures ? 1 : 0;
}
