/*
 * Copyright (c) 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 带栅栏判定的 BO 缓存（panvk_bo_pool_gate.h）的主机单测。
 *
 * 核对：
 *   - 块够不够：大小 >= 请求、GPU 地址与大小都按页对齐；不够/不对齐的跳过；
 *   - 快照点到没到：point 为 0 不等；完成值 >= 点才到；多点要全部到；
 *   - 时序（本单核心）：块归还时记下各队列的栅栏点，点没到之前请求同尺寸
 *     拿不到它（不借出，返回 -1 或去拿别的已到点块）；完成值推进到点后下一
 *     次才选中它——与私有 BO 延迟释放表相反的一侧，如果少了这层判定，第一次
 *     请求就会把还在被 GPU 读的块交出去；
 *   - 挑块取最小合适的（不拿大块浪费在小请求上），未到点的小块跳过、仍留在
 *     缓存里（到点后仍可被选中）。
 * 不建设备、不进内核：完成值来自假的 get_value，只喂纯判定。
 */
// 文档：VK-CMD-COMP

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "panvk_bo_pool_gate.h"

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

/* 假提交点判据：key 是指针，值放在测试上下文里。 */
static const void *const FAKE_KEY = (const void *)0x1000;

struct fake {
   uint64_t value;
};

static bool
fake_done(void *ctx, const void *key, uint64_t point)
{
   struct fake *f = ctx;

   if (key != FAKE_KEY || point == 0)
      return true;
   return f->value >= point;
}

/* 把一个缓存条目的快照点判是否已到点（与 mempool.c 同一做法：逐条调 done）。 */
static bool
entry_ready(struct fake *f, const struct panvk_retire_point *points,
            unsigned n_points)
{
   return panvk_bo_pool_points_done(points, n_points, fake_done, f);
}

static void
test_block_fits(void)
{
   /* 恰好够、更大都行；小一点都不行 */
   CHECK(panvk_bo_pool_block_fits(0x17000, 0x10000000, 0x17000, 0x1000),
         "exact size fits");
   CHECK(panvk_bo_pool_block_fits(0x17000, 0x10000000, 0x5000, 0x1000),
         "larger block serves a smaller request");
   CHECK(!panvk_bo_pool_block_fits(0x4000, 0x10000000, 0x5000, 0x1000),
         "smaller block does not fit");

   /* 地址按页对齐、大小是页的整数倍 */
   CHECK(!panvk_bo_pool_block_fits(0x17000, 0x10000100, 0x17000, 0x1000),
         "unaligned GPU address rejected");
   CHECK(!panvk_bo_pool_block_fits(0x17000, 0x10000000, 0x17000, 0x10000),
         "size not a multiple of alignment rejected");
   CHECK(panvk_bo_pool_block_fits(0x17000, 0x10000001, 0x17000, 0),
         "align 0 means no alignment requirement");
}

static void
test_points_done(void)
{
   struct panvk_retire_point p[2] = {
      {.key = FAKE_KEY, .point = 7},
      {.key = FAKE_KEY, .point = 0},
   };
   struct fake f = {.value = 6};

   CHECK(!panvk_bo_pool_points_done(p, 2, fake_done, &f),
         "point 7 not reached at 6");

   f.value = 7;
   CHECK(panvk_bo_pool_points_done(p, 2, fake_done, &f),
         "point 7 reached at 7; point 0 never waits");

   f.value = 8;
   CHECK(panvk_bo_pool_points_done(p, 2, fake_done, &f),
         "value past the point is done");

   /* 一条到点、一条没到：整体未到 */
   p[1].point = 3;
   f.value = 2;
   CHECK(!panvk_bo_pool_points_done(p, 2, fake_done, &f),
         "all points must be reached");

   /* 0 条点（没有提供者 / 没有提交过）：恒已到点 */
   CHECK(panvk_bo_pool_points_done(p, 0, fake_done, &f),
         "no points means ready (legacy reuse)");
   CHECK(panvk_bo_pool_points_done(p, 2, NULL, NULL),
         "no done callback means ready");
}

static void
test_return_then_not_ready(void)
{
   struct fake f = {.value = 4};
   /* 块在归还时刻各 GPU 队列已提交的最大点是 5 */
   struct panvk_retire_point snap[1] = {{.key = FAKE_KEY, .point = 5}};
   struct panvk_bo_pool_candidate cands[2] = {
      {.size = 0x17000, .addr = 0x10000000, .ready = false},
      {.size = 0x4000, .addr = 0x10010000, .ready = false},
   };

   cands[0].ready = entry_ready(&f, snap, 1);
   /* 第二个块归还时已到点（没有要等的时间线） */
   cands[1].ready = entry_ready(&f, snap, 0);

   CHECK(!cands[0].ready, "0x17000 snapshot point 5 not reached at 4");
   CHECK(cands[1].ready, "0x4000 block with no snapshot point is ready");

   /* 请求 0x17000：唯一够大的块还没到点，不能借出 -> -1（调用方新建） */
   CHECK(panvk_bo_pool_pick(cands, 2, 0x17000, 0x1000) == -1,
         "unfinished block is not lent out; request misses and allocates new");

   /* 请求 0x4000：跳过未到点的 0x17000（即使它够大），拿已到点的 0x4000 */
   CHECK(panvk_bo_pool_pick(cands, 2, 0x4000, 0x1000) == 1,
         "ready block is picked while the bigger unfinished block is skipped");

   /* 完成值推进到点 5：下一次请求才借出 0x17000，且它仍在缓存里 */
   f.value = 5;
   cands[0].ready = entry_ready(&f, snap, 1);
   CHECK(panvk_bo_pool_pick(cands, 2, 0x17000, 0x1000) == 0,
         "after the fence point is reached the block is lent out");
   CHECK(panvk_bo_pool_pick(cands, 2, 0x4000, 0x1000) == 1,
         "best fit still picks the smaller block when both are ready");
}

static void
test_pick_size_and_alignment(void)
{
   const struct panvk_bo_pool_candidate cands[4] = {
      {.size = 0x5000, .addr = 0x20000000, .ready = true},
      {.size = 0x17000, .addr = 0x20010000, .ready = true},
      {.size = 0x1d000, .addr = 0x20030000, .ready = true},
      {.size = 0x4000, .addr = 0x20000200, .ready = true}, /* 不对齐 */
   };

   CHECK(panvk_bo_pool_pick(cands, 4, 0x4000, 0x1000) == 0,
         "smallest aligned block that fits");
   CHECK(panvk_bo_pool_pick(cands, 4, 0x5000, 0x1000) == 0, "exact fit wins");
   CHECK(panvk_bo_pool_pick(cands, 4, 0x17000, 0x1000) == 1, "0x17000 picked");
   CHECK(panvk_bo_pool_pick(cands, 4, 0x1d000, 0x1000) == 2, "0x1d000 picked");
   CHECK(panvk_bo_pool_pick(cands, 4, 0x20000, 0x1000) == -1,
         "nothing big enough");
   CHECK(panvk_bo_pool_pick(cands, 0, 0x4000, 0x1000) == -1, "empty cache");
}

int
main(void)
{
   test_block_fits();
   test_points_done();
   test_return_then_not_ready();
   test_pick_size_and_alignment();

   if (failures != 0) {
      printf("panvk_bo_pool_gate: %d check(s) failed\n", failures);
      return 1;
   }

   printf("panvk_bo_pool_gate: all checks ok\n");
   return 0;
}
