/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * panfrost 计算工作组上限的 PC 单测（meson test，仅 x64 host）。
 *
 * 被核对的是 pan_compute_limits_for_arch（gallium/drivers/panfrost/pan_compute_caps.h），
 * panfrost 屏的 panfrost_init_compute_caps 用它填 pipe_compute_caps。对照值是开发板
 * Vulkan 驱动（panvk）在同一块 Mali-G610 上报的三个数，原样写进本文件：
 *
 *   maxComputeWorkGroupInvocations   1024
 *   maxComputeWorkGroupSize          1024 x 1024 x 1024
 *   maxComputeSharedMemorySize       32768
 *
 * 设备 Mali-G610、gpu_id 0xa8670005（arch 10）
 * 文档：CMP-RCL-PCAPS
 */

#include <stdio.h>

#include "pan_compute_caps.h"

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

/* 开发板 panvk 的报值，照日志行原样 */
static const unsigned board_max_invocations = 1024;
static const unsigned board_max_size[3] = { 1024, 1024, 1024 };
static const unsigned board_max_shared = 32768;

/* 开发板设备的架构：gpu_id 0xa8670005 → arch 10（Mali-G610） */
static const unsigned board_arch = 10;

/* ---- 1. 开发板报值：三个数与 Vulkan 驱动一致 ---- */

static void
test_board_values(void)
{
   const struct pan_compute_limits l =
      pan_compute_limits_for_arch(board_arch);

   /* 每个方向的工作组上限 = maxComputeWorkGroupSize */
   for (unsigned i = 0; i < 3; i++)
      CHECK(l.max_block_size[i] == board_max_size[i]);

   /* 一组的总线程上限 = maxComputeWorkGroupInvocations */
   CHECK(l.max_threads_per_block == board_max_invocations);

   /* 共享内存上限 = maxComputeSharedMemorySize */
   CHECK(l.max_local_size == board_max_shared);

   /* Vulkan 要求每个方向的上限不低于一组的总线程数：否则一维工作组声明成
    * 上限大小就过不了校验，而硬件按 1024 个线程派发 */
   for (unsigned i = 0; i < 3; i++)
      CHECK(l.max_block_size[i] >= l.max_threads_per_block);

   /* 同一架构多次调用给同一份取值（上限不随设备实例变化） */
   const struct pan_compute_limits again =
      pan_compute_limits_for_arch(board_arch);

   CHECK(again.max_block_size[0] == l.max_block_size[0]);
   CHECK(again.max_block_size[1] == l.max_block_size[1]);
   CHECK(again.max_block_size[2] == l.max_block_size[2]);
   CHECK(again.max_threads_per_block == l.max_threads_per_block);
   CHECK(again.max_local_size == l.max_local_size);
}

/* ---- 2. arch >= 6（Bifrost 及更新）报 1024 ---- */

static void
test_bifrost_and_newer(void)
{
   static const unsigned arch_list[] = { 6, 7, 9, 10, 12, 13 };

   for (unsigned i = 0; i < sizeof(arch_list) / sizeof(arch_list[0]); i++) {
      const struct pan_compute_limits l =
         pan_compute_limits_for_arch(arch_list[i]);

      for (unsigned d = 0; d < 3; d++)
         CHECK(l.max_block_size[d] == board_max_size[d]);

      CHECK(l.max_threads_per_block == board_max_invocations);
      CHECK(l.max_local_size == board_max_shared);
   }
}

/* ---- 3. Midgard（arch < 6）保持 128 ---- */

static void
test_midgard(void)
{
   static const unsigned arch_list[] = { 4, 5 };

   for (unsigned i = 0; i < sizeof(arch_list) / sizeof(arch_list[0]); i++) {
      const struct pan_compute_limits l =
         pan_compute_limits_for_arch(arch_list[i]);

      /* 寄存器用满时硬件只支持 64 个线程；管线规范的最小值是 128，所以报 128。
       * 每个方向都按 128 报，与一组的总线程数相等。 */
      for (unsigned d = 0; d < 3; d++)
         CHECK(l.max_block_size[d] == 128);

      CHECK(l.max_threads_per_block == 128);

      for (unsigned d = 0; d < 3; d++)
         CHECK(l.max_block_size[d] == l.max_threads_per_block);

      /* 共享内存与架构无关，Midgard 也是 32 KiB */
      CHECK(l.max_local_size == board_max_shared);
   }
}

/* ---- 4. arch 5 与 6 是两种取值的分界 ---- */

static void
test_arch_boundary(void)
{
   const struct pan_compute_limits midgard = pan_compute_limits_for_arch(5);
   const struct pan_compute_limits bifrost = pan_compute_limits_for_arch(6);

   CHECK(midgard.max_threads_per_block == 128);
   CHECK(bifrost.max_threads_per_block == 1024);
   CHECK(midgard.max_block_size[0] != bifrost.max_block_size[0]);
   CHECK(midgard.max_local_size == bifrost.max_local_size);
}

/* ---- 5. 全部架构的共享内存上限都是 32768 ---- */

static void
test_local_size_all_arch(void)
{
   /* 4～13 是 pan_arch 的取值域 */
   for (unsigned arch = 4; arch <= 13; arch++)
      CHECK(pan_compute_limits_for_arch(arch).max_local_size ==
            board_max_shared);
}

int
main(void)
{
   test_board_values();
   test_bifrost_and_newer();
   test_midgard();
   test_arch_boundary();
   test_local_size_all_arch();

   printf("pan_compute_caps_test: %s (%d checks failed)\n",
          g_failures ? "FAIL" : "PASS", g_failures);
   return g_failures ? 1 : 0;
}
