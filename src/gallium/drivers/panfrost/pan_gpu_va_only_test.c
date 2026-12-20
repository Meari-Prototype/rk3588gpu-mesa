/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 只有 GPU 地址的资源（平铺资源）在发射路径与批次跟踪上的两条判定的单测
 * （meson test，仅 x64 host）。判定在 pan_gpu_va_only.h 的静态函数里，
 * pan_cmdstream.c 建视图时的断言与 pan_job.c 的批次跟踪调用同一份。
 *
 * 输入取开发板实测（fl11probe -tile -fl 11_1，ARM64）：
 *  - 平铺纹理：二维纹理共 22 块（块形 128x128x1，3 级标准 mip 与 1 块打包 mip），
 *    建立时预留的段长 0x160000（22 × 64 KiB，日志原文
 *    "first reservation [0x0, +0x160000)"）；资源 bo 为 NULL，tile_map_tex2d 给它
 *    建 SRV 时触发 "Assertion failed: prsrc->bo"。
 *  - 平铺缓冲：131072 字节，2 块。
 *  - 普通资源：同一次运行的命令流 BO，GPU 地址 0x130000，长 32768（日志原文
 *    "va=0x130000 size=32768"）。
 * 预留段的起点日志里没有打印。下面用作段起点的 0x2000000 是一个按 64 KiB 对齐、
 * 高于普通 BO 地址的取值 [推断]，判定只看它是否为 0。
 * 文档：D11-OPT-TGVA
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "pan_gpu_va_only.h"

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

/* 开发板实测的块数与段长 */
#define TILE_BYTES             UINT64_C(0x10000)
#define BOARD_TEX2D_TILES      22u
#define BOARD_TEX2D_RESERVE    UINT64_C(0x160000)
#define BOARD_BUFFER_BYTES     UINT64_C(131072)
#define BOARD_BUFFER_TILES     2u
#define BOARD_PLAIN_BO_VA      UINT64_C(0x130000)

/* 预留段起点，见文件头 [推断] */
#define TILED_BASE             UINT64_C(0x2000000)

/* 实测的块数与段长自洽：段长是块数 × 64 KiB。 */
static void
test_board_layout(void)
{
   CHECK(BOARD_TEX2D_TILES * TILE_BYTES == BOARD_TEX2D_RESERVE);
   CHECK(BOARD_BUFFER_TILES * TILE_BYTES == BOARD_BUFFER_BYTES);
   CHECK(TILED_BASE % TILE_BYTES == 0);
}

/* 建视图：开发板上断言失败的那一个资源（bo 为 NULL、gpu_va_only）现在收下。 */
static void
test_view_tiled(void)
{
   CHECK(pan_rsrc_view_address_ok(false, true, TILED_BASE));
   /* 段的最后一块的起点同样可用（视图只取段起点，这里核判定与取值无关） */
   CHECK(pan_rsrc_view_address_ok(false, true,
                                  TILED_BASE + BOARD_TEX2D_RESERVE - TILE_BYTES));
}

/* 建视图：普通资源一律收下，与 plane.base 的取值无关。 */
static void
test_view_plain(void)
{
   CHECK(pan_rsrc_view_address_ok(true, false, BOARD_PLAIN_BO_VA));
   CHECK(pan_rsrc_view_address_ok(true, false, 0));
}

/* 建视图：其余组合是编程错误，判定回假（驱动里是断言）。 */
static void
test_view_rejects(void)
{
   /* 平铺资源但没有预留到段 */
   CHECK(!pan_rsrc_view_address_ok(false, true, 0));
   /* 既没有 BO 也不是平铺资源：原断言要抓的情形 */
   CHECK(!pan_rsrc_view_address_ok(false, false, BOARD_PLAIN_BO_VA));
   CHECK(!pan_rsrc_view_address_ok(false, false, 0));
}

/* 批次跟踪：平铺资源不在 BO 表里，访问位怎么填都按"可能用到"。 */
static void
test_batch_tiled(void)
{
   CHECK(pan_batch_may_use_rsrc(false, false));
   CHECK(pan_batch_may_use_rsrc(false, true));
}

/* 批次跟踪：普通资源照 BO 表的访问位。 */
static void
test_batch_plain(void)
{
   CHECK(pan_batch_may_use_rsrc(true, true));
   CHECK(!pan_batch_may_use_rsrc(true, false));
}

int
main(void)
{
   test_board_layout();
   test_view_tiled();
   test_view_plain();
   test_view_rejects();
   test_batch_tiled();
   test_batch_plain();

   if (g_failures) {
      fprintf(stderr, "pan_gpu_va_only_test: %d check(s) failed\n", g_failures);
      return 1;
   }

   printf("pan_gpu_va_only_test: all checks passed\n");
   return 0;
}
