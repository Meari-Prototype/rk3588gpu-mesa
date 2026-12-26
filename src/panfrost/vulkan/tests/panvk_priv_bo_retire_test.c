/*
 * Copyright (c) 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 私有 BO 延迟释放表的主机单测（panvk_priv_bo_retire.h）。
 *
 * 核对：
 *   - 纯判定：一条提交点的完成回调、条目"所有点都要到点"、超龄按毫秒算；
 *   - 管理器：没有要等的点、或点都已完成时当场回收；有点没到就挂表、不回收；
 *   - 时序（本单的核心）：引用计数归零时点还没到 → 条目留在表里，销毁不发生；
 *     完成值推进到点 → 下一次回收才销毁。如果表不存在，第一次归零就会销毁；
 *   - 多点：任何一条没到都不回收；已经到点的条目在建立时就被回收；
 *   - 超龄（PANVK_RETIRE_MAX_AGE_MS）与 reclaim_all（设备销毁前）的强制回收；
 *   - 统计计数与条目数（设备强制回收记 reclaimed_device，不是 aged）。
 * 不建设备、不进内核：完成值来自假的 done 回调，销毁来自假的 reclaim。
 */
// 文档：VK-CMD-COMP

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "panvk_priv_bo_retire.h"

#include "util/macros.h"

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

/* 假队列键：按指针区分。完成值放在测试上下文里。 */
static const void *const FAKE_KEY_A = (const void *)0x1000;
static const void *const FAKE_KEY_B = (const void *)0x2000;

struct fake {
   uint64_t value_a;
   uint64_t value_b;
   bool read_fails; /* 判读失败：按已完成 */
   unsigned reclaims;
   void *reclaimed[16];
   unsigned reclaimed_count;
};

static bool
fake_done(void *ctx, const void *key, uint64_t point)
{
   struct fake *f = ctx;

   if (f->read_fails)
      return true;
   if (key == FAKE_KEY_A)
      return f->value_a >= point;
   if (key == FAKE_KEY_B)
      return f->value_b >= point;
   return true;
}

static void
fake_reclaim(void *ctx, struct panvk_retire_entry *e)
{
   struct fake *f = ctx;

   f->reclaims++;
   if (f->reclaimed_count < sizeof(f->reclaimed) / sizeof(f->reclaimed[0]))
      f->reclaimed[f->reclaimed_count++] = e->obj;
}

static struct panvk_retire_ops
fake_ops(struct fake *f)
{
   struct panvk_retire_ops ops = {
      .ctx = f,
      .done = fake_done,
      .reclaim = fake_reclaim,
   };

   return ops;
}

/* 纯判定 */
static void
test_predicates(void)
{
   struct fake f = {.value_a = 7, .value_b = 8};
   struct panvk_retire_entry e = {
      .n_points = 2,
      .points = {
         {.key = FAKE_KEY_A, .point = 7},
         {.key = FAKE_KEY_B, .point = 9},
      },
   };

   CHECK(panvk_retire_entry_done(&e, fake_done, &f) == false,
         "second point not done");
   f.value_b = 9;
   CHECK(panvk_retire_entry_done(&e, fake_done, &f) == true, "both points done");
   CHECK(panvk_retire_entry_done(&e, NULL, NULL) == true,
         "no done callback means done");

   CHECK(panvk_retire_age_ms(1000, 400) == 600, "age 600 ms");
   CHECK(panvk_retire_age_ms(100, 400) == 0, "clock went backwards reads 0");

   struct panvk_retire_entry old = {
      .added_ms = 100,
      .n_points = 1,
      .points = {{.key = FAKE_KEY_A, .point = 1}},
   };
   CHECK(panvk_retire_entry_aged(&old, 100 + PANVK_RETIRE_MAX_AGE_MS),
         "entry at max age is aged");
   CHECK(!panvk_retire_entry_aged(&old, 100 + PANVK_RETIRE_MAX_AGE_MS - 1),
         "entry one ms short is not aged");
}

/* 没有要等的点 / 点已到达：当场回收，不进表 */
static void
test_immediate(void)
{
   struct panvk_retire r;
   struct fake f = {.value_a = 10};
   struct panvk_retire_ops ops = fake_ops(&f);
   struct panvk_retire_entry e1, e2;
   int obj1, obj2;

   panvk_retire_init(&r);

   /* 没有任何有效点（key 为空、point 为 0）：不需要等 */
   struct panvk_retire_point none = {.key = FAKE_KEY_A, .point = 0};
   CHECK(!panvk_retire_add(&r, &e1, &obj1, &none, 1, &ops, 0),
         "add with only point 0 reclaims immediately");
   CHECK(f.reclaims == 1 && f.reclaimed[0] == &obj1, "obj1 reclaimed at once");
   CHECK(panvk_retire_count(&r) == 0, "table stays empty");

   /* 点已到达：同样当场回收 */
   struct panvk_retire_point reached = {.key = FAKE_KEY_A, .point = 10};
   CHECK(!panvk_retire_add(&r, &e2, &obj2, &reached, 1, &ops, 0),
         "add with reached point reclaims immediately");
   CHECK(f.reclaims == 2 && f.reclaimed[1] == &obj2, "obj2 reclaimed at once");

   CHECK(r.stats.added == 2, "two adds counted");
   CHECK(r.stats.reclaimed_immediate == 2, "two immediate reclaims counted");
   CHECK(r.stats.reclaimed_later == 0, "nothing reclaimed later");

   panvk_retire_fini(&r, &ops);
   CHECK(f.reclaims == 2, "fini reclaimed nothing extra");
   CHECK(r.stats.freed_on_fini == 0, "nothing left at fini");
}

/* 核心时序：归零时点没到 → 不销毁；推进到点 → 才销毁 */
static void
test_release_before_completion(void)
{
   struct panvk_retire r;
   struct fake f = {.value_a = 3};
   struct panvk_retire_ops ops = fake_ops(&f);
   struct panvk_retire_entry e;
   int obj;

   panvk_retire_init(&r);

   struct panvk_retire_point p = {.key = FAKE_KEY_A, .point = 5};

   /* BO 归零：已提交到点 5，GPU 只到 3 —— 若当场销毁就是本单要防的事故 */
   CHECK(panvk_retire_add(&r, &e, &obj, &p, 1, &ops, 1000),
         "add with unfinished point keeps the entry");
   CHECK(f.reclaims == 0, "nothing destroyed while the GPU is still reading");
   CHECK(panvk_retire_count(&r) == 1, "one entry pending");

   /* 创建新 BO 时顺手回收：值还没到，仍然不动 */
   CHECK(panvk_retire_reclaim(&r, &ops, 1010) == 0, "not ready, nothing reclaimed");
   CHECK(f.reclaims == 0, "still nothing destroyed");

   /* GPU 完成到 4：还差一点 */
   f.value_a = 4;
   CHECK(panvk_retire_reclaim(&r, &ops, 1020) == 0, "value 4 < 5");
   CHECK(f.reclaims == 0, "still nothing destroyed");

   /* GPU 到 5：这一次才真正销毁，且销毁发生在完成之后 */
   f.value_a = 5;
   CHECK(panvk_retire_reclaim(&r, &ops, 1030) == 1, "value 5 reaches 5");
   CHECK(f.reclaims == 1 && f.reclaimed[0] == &obj,
         "the BO is destroyed only after the fence point");
   CHECK(panvk_retire_count(&r) == 0, "table empty again");
   CHECK(r.stats.reclaimed_later == 1, "reclaimed later counted");

   CHECK(r.stats.added == 1 && r.stats.reclaimed_immediate == 0,
         "stats: added 1, immediate 0");

   panvk_retire_fini(&r, &ops);
}

/* 多点：任何一条没到都不回收；两条都到才回收 */
static void
test_multiple_points(void)
{
   struct panvk_retire r;
   struct fake f = {.value_a = 9, .value_b = 2};
   struct panvk_retire_ops ops = fake_ops(&f);
   struct panvk_retire_entry e;
   int obj;

   panvk_retire_init(&r);

   struct panvk_retire_point points[2] = {
      {.key = FAKE_KEY_A, .point = 9},
      {.key = FAKE_KEY_B, .point = 4},
   };

   CHECK(panvk_retire_add(&r, &e, &obj, points, 2, &ops, 0),
         "one of two points unfinished keeps the entry");
   CHECK(panvk_retire_reclaim(&r, &ops, 10) == 0, "second point still short");

   f.value_b = 4;
   CHECK(panvk_retire_reclaim(&r, &ops, 20) == 1, "both points reached");
   CHECK(f.reclaims == 1, "reclaimed once both points passed");

   panvk_retire_fini(&r, &ops);
}

/* 超龄：时间线不再前进时按最大留存时间强制回收 */
static void
test_aged(void)
{
   struct panvk_retire r;
   struct fake f = {.value_a = 0};
   struct panvk_retire_ops ops = fake_ops(&f);
   struct panvk_retire_entry e;
   int obj;

   panvk_retire_init(&r);

   struct panvk_retire_point p = {.key = FAKE_KEY_A, .point = 100};
   CHECK(panvk_retire_add(&r, &e, &obj, &p, 1, &ops, 500),
         "unfinished point keeps the entry");
   CHECK(panvk_retire_reclaim(&r, &ops, 500 + PANVK_RETIRE_MAX_AGE_MS - 1) == 0,
         "not aged yet");
   CHECK(panvk_retire_reclaim(&r, &ops, 500 + PANVK_RETIRE_MAX_AGE_MS) == 1,
         "aged entry reclaimed");
   CHECK(r.stats.aged == 1, "aged counted");
   CHECK(f.reclaims == 1, "aged entry destroyed");

   panvk_retire_fini(&r, &ops);
}

/* 判读失败按已完成；reclaim_all 与 fini 的强制回收与统计分类 */
static void
test_failure_and_force(void)
{
   struct panvk_retire r;
   struct fake f = {.value_a = 0};
   struct panvk_retire_ops ops = fake_ops(&f);
   struct panvk_retire_entry e1, e2, e3;
   int o1, o2, o3;

   panvk_retire_init(&r);

   struct panvk_retire_point p = {.key = FAKE_KEY_A, .point = 7};

   CHECK(panvk_retire_add(&r, &e1, &o1, &p, 1, &ops, 0), "e1 pending");

   /* 判读失败（设备已移除）：按已完成回收，不永久滞留 */
   f.read_fails = true;
   CHECK(panvk_retire_reclaim(&r, &ops, 10) == 1, "read failure reclaims");
   CHECK(f.reclaims == 1 && f.reclaimed[0] == &o1,
         "e1 reclaimed on read failure");

   f.read_fails = false;
   f.value_a = 0;
   CHECK(panvk_retire_add(&r, &e2, &o2, &p, 1, &ops, 20), "e2 pending");
   CHECK(panvk_retire_add(&r, &e3, &o3, &p, 1, &ops, 30), "e3 pending");
   CHECK(panvk_retire_count(&r) == 2, "two entries pending");

   /* reclaim_all：不看提交点，全部回收（设备销毁/队列拆除前） */
   CHECK(panvk_retire_reclaim_all(&r, &ops) == 2, "reclaim_all takes both");
   CHECK(f.reclaims == 3, "three objects destroyed in total");
   CHECK(panvk_retire_count(&r) == 0, "table empty after reclaim_all");
   CHECK(r.stats.reclaimed_device == 2, "reclaim_all counted as device");
   CHECK(r.stats.aged == 0, "reclaim_all is not counted as aged");

   /* fini 清掉剩下的 */
   CHECK(panvk_retire_add(&r, &e2, &o2, &p, 1, &ops, 40), "e2 pending again");
   panvk_retire_fini(&r, &ops);
   CHECK(f.reclaims == 4 && f.reclaimed[3] == &o2, "fini reclaims what is left");
   CHECK(r.stats.freed_on_fini == 1, "fini counted");
}

/* 点数超过上限时截断：前面的留下，后面的丢掉 */
static void
test_point_cap(void)
{
   struct panvk_retire r;
   struct fake f = {.value_a = 0, .value_b = 0};
   struct panvk_retire_ops ops = fake_ops(&f);
   struct panvk_retire_entry e;
   struct panvk_retire_point points[PANVK_RETIRE_MAX_POINTS + 2];
   int obj;

   panvk_retire_init(&r);

   for (unsigned i = 0; i < ARRAY_SIZE(points); i++) {
      points[i].key = (i & 1) ? FAKE_KEY_B : FAKE_KEY_A;
      points[i].point = 50 + i;
   }

   CHECK(panvk_retire_add(&r, &e, &obj, points, ARRAY_SIZE(points), &ops, 0),
         "capped entry added");
   CHECK(e.n_points == PANVK_RETIRE_MAX_POINTS, "only the cap is kept");
   CHECK(e.points[PANVK_RETIRE_MAX_POINTS - 1].point ==
            50 + PANVK_RETIRE_MAX_POINTS - 1,
         "the kept points are the first ones in the snapshot order");

   /* 把留下的几条都推到点，条目该回收；被丢掉的几条不参与判定 */
   f.value_a = 1000;
   f.value_b = 1000;
   CHECK(panvk_retire_reclaim(&r, &ops, 10) == 1, "all kept points reached");

   panvk_retire_fini(&r, &ops);
}

int
main(void)
{
   test_predicates();
   test_immediate();
   test_release_before_completion();
   test_multiple_points();
   test_aged();
   test_failure_and_force();
   test_point_cap();

   if (failures != 0) {
      printf("panvk_priv_bo_retire: %d check(s) failed\n", failures);
      return 1;
   }

   printf("panvk_priv_bo_retire: all checks ok\n");
   return 0;
}
