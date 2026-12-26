/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * BO 访问记录（pan_bo_sync.h）的主机单测（meson test，仅 x64 host）。
 *
 * 记录与等待的判定与驱动共用一份：pan_bo_wddm.c 的 panfrost_bo_note_access、
 * panfrost_bo_collect_gpu_waits 与 pan_bo.c 的 panfrost_bo_wait 调 pan_bo_sync.h 的驱动循环一层，
 * pan_csf_wddm.c 的 csf_submit_gpu_wait 调其中的分批函数。第 1～7 节测判定，栅栏持有者
 * 用几个静态变量的地址代替，只比较指针；第 8～12 节用假栅栏与假持有者驱动循环
 * 一层（锁、引用计数、等待与重试、记录已满、分批）。
 *
 * 输入：
 *   - 开发板实测（OpenCL Math 组多线程）：
 *       取证库阻塞等待：本上下文点 68、栅栏读数 67，VM 时间线点 557 已到；
 *       修复库超时 0： 点 2、读数 2；
 *       修复库阻塞等待：点 2、读数 1，VM 时间线点 12 已到。
 *     这几组里 VM 时间线都已越过 BO 的点，而写这块 BO 的上下文还没完成；按每上下文
 *     记账，BO 都判忙（第一、三组）或空闲（第二组）。
 *   - 栅栏饱和值 UINT64_MAX（TDR，dxgkrnl 把被复位上下文的监视栅栏置成全 1）。
 *   - 点 0（上下文从未成功提交）。
 * 文档：D3D-GAL-FLUSH
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pan_bo_sync.h"

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

/* 几个上下文的栅栏持有者 */
static int ctx_a, ctx_b, ctx_c;
static int ctx_many[PAN_BO_SYNC_SLOTS + 1];

/* ---- 1. 记录：每上下文一项，点只增不减 ---- */
static void
test_record(void)
{
   struct pan_bo_sync s;

   memset(&s, 0, sizeof(s));

   /* A 写（开发板点 68），B 读（点 2） */
   CHECK(pan_bo_sync_record(&s, &ctx_a, 68, true) == PAN_BO_SYNC_RECORD_ADDED);
   CHECK(pan_bo_sync_record(&s, &ctx_b, 2, false) == PAN_BO_SYNC_RECORD_ADDED);
   CHECK(s.count == 2);
   CHECK(s.entries[0].read_point == 68 && s.entries[0].write_point == 68);
   CHECK(s.entries[1].read_point == 2 && s.entries[1].write_point == 0);

   /* 同一上下文再记：更新同一项，读点取最大，写点只在写时更新 */
   CHECK(pan_bo_sync_record(&s, &ctx_b, 12, false) == PAN_BO_SYNC_RECORD_UPDATED);
   CHECK(s.count == 2);
   CHECK(s.entries[1].read_point == 12 && s.entries[1].write_point == 0);
   CHECK(pan_bo_sync_record(&s, &ctx_b, 13, true) == PAN_BO_SYNC_RECORD_UPDATED);
   CHECK(s.entries[1].read_point == 13 && s.entries[1].write_point == 13);

   /* 旧点不覆盖新点 */
   CHECK(pan_bo_sync_record(&s, &ctx_a, 67, true) == PAN_BO_SYNC_RECORD_UPDATED);
   CHECK(s.entries[0].read_point == 68 && s.entries[0].write_point == 68);

   /* 记满之后的新上下文：不放，调用方先等一项完成 */
   memset(&s, 0, sizeof(s));
   for (unsigned i = 0; i < PAN_BO_SYNC_SLOTS; i++)
      CHECK(pan_bo_sync_record(&s, &ctx_many[i], 100 + i, true) ==
            PAN_BO_SYNC_RECORD_ADDED);
   CHECK(pan_bo_sync_record(&s, &ctx_many[PAN_BO_SYNC_SLOTS], 1, false) ==
         PAN_BO_SYNC_RECORD_FULL);
   CHECK(s.count == PAN_BO_SYNC_SLOTS);
   /* 已在记录里的上下文正常更新 */
   CHECK(pan_bo_sync_record(&s, &ctx_many[3], 200, false) ==
         PAN_BO_SYNC_RECORD_UPDATED);
}

/* ---- 2. 到点判定与要等的点 ---- */
static void
test_points(void)
{
   const struct pan_bo_sync_entry w = {&ctx_a, 68, 68};
   const struct pan_bo_sync_entry r = {&ctx_b, 2, 0};

   /* 写访问等读点（含写点），只读访问等写点 */
   CHECK(pan_bo_sync_entry_point(&w, true) == 68);
   CHECK(pan_bo_sync_entry_point(&w, false) == 68);
   CHECK(pan_bo_sync_entry_point(&r, true) == 2);
   CHECK(pan_bo_sync_entry_point(&r, false) == 0);

   /* 开发板三组读数 */
   CHECK(!pan_bo_sync_point_reached(68, 67));
   CHECK(pan_bo_sync_point_reached(2, 2));
   CHECK(!pan_bo_sync_point_reached(2, 1));

   /* 点 0 恒满足；饱和值不算到点（设备丢失） */
   CHECK(pan_bo_sync_point_reached(0, 0));
   CHECK(pan_bo_sync_point_reached(0, UINT64_MAX));
   CHECK(!pan_bo_sync_point_reached(68, UINT64_MAX));

   CHECK(!pan_bo_sync_entry_done(&w, 67));
   CHECK(pan_bo_sync_entry_done(&w, 68));
   CHECK(!pan_bo_sync_entry_done(&w, UINT64_MAX));
}

/* ---- 3. 去掉已完成的项 ---- */
static void
test_prune(void)
{
   struct pan_bo_sync s;
   const void *removed[PAN_BO_SYNC_SLOTS];

   memset(&s, 0, sizeof(s));
   pan_bo_sync_record(&s, &ctx_a, 68, true);
   pan_bo_sync_record(&s, &ctx_b, 2, false);
   pan_bo_sync_record(&s, &ctx_c, 5, true);

   /* A 读数 67 没到、B 读数 2 到了、C 饱和（设备丢失，不去掉） */
   const uint64_t current[] = {67, 2, UINT64_MAX};
   uint32_t n = pan_bo_sync_prune(&s, current, removed);

   CHECK(n == 1 && removed[0] == &ctx_b);
   CHECK(s.count == 2);
   CHECK(s.entries[0].owner == &ctx_a && s.entries[1].owner == &ctx_c);

   /* A 到点后去掉，只剩 C */
   const uint64_t current2[] = {68, UINT64_MAX};
   n = pan_bo_sync_prune(&s, current2, removed);
   CHECK(n == 1 && removed[0] == &ctx_a);
   CHECK(s.count == 1 && s.entries[0].owner == &ctx_c);
}

/* ---- 4. GPU 一侧提交前要等的点 ---- */
static void
test_gpu_wait(void)
{
   const struct pan_bo_sync_entry a_write = {&ctx_a, 68, 68};
   const struct pan_bo_sync_entry b_read = {&ctx_b, 12, 0};

   /* 自己的那一项不等：同一条队列按提交顺序执行 */
   CHECK(pan_bo_sync_gpu_wait_point(&a_write, &ctx_a, true, 67) == 0);

   /* B 写这块 BO 之前等 A 的读写（读数 67 没到） */
   CHECK(pan_bo_sync_gpu_wait_point(&a_write, &ctx_b, true, 67) == 68);
   /* B 只读也要等 A 的写 */
   CHECK(pan_bo_sync_gpu_wait_point(&a_write, &ctx_b, false, 67) == 68);
   /* A 已到点：不进等待集合 */
   CHECK(pan_bo_sync_gpu_wait_point(&a_write, &ctx_b, true, 68) == 0);

   /* A 只读这块 BO 时不等 B 的读；A 写时等 B 的读 */
   CHECK(pan_bo_sync_gpu_wait_point(&b_read, &ctx_a, false, 1) == 0);
   CHECK(pan_bo_sync_gpu_wait_point(&b_read, &ctx_a, true, 1) == 12);

   /* 饱和值：照样进等待集合，GPU 等一个已饱和的栅栏立即满足 */
   CHECK(pan_bo_sync_gpu_wait_point(&a_write, &ctx_b, true, UINT64_MAX) == 68);
}

/* ---- 5. 等待集合按上下文合并 ---- */
static void
test_wait_set(void)
{
   struct pan_bo_sync_wait_item items[4];
   uint32_t count = 0;

   /* 一批引用三块 BO：两块被 A 写过（点 66、68），一块被 B 写过（点 2） */
   const struct {
      const void *owner;
      uint64_t point;
   } in[] = {{&ctx_a, 66}, {&ctx_b, 2}, {&ctx_a, 68}};

   for (unsigned i = 0; i < 3; i++) {
      if (pan_bo_sync_wait_set_merge(items, count, in[i].owner, in[i].point))
         items[count++] = (struct pan_bo_sync_wait_item){in[i].owner,
                                                         in[i].point};
   }

   CHECK(count == 2);
   CHECK(items[0].owner == &ctx_a && items[0].point == 68);
   CHECK(items[1].owner == &ctx_b && items[1].point == 2);
}

/* ---- 6. CPU 等待之后怎么办 ---- */
static void
test_wait_action(void)
{
   const uint64_t points[] = {68, 2};

   /* 两项都到点 */
   const uint64_t done[] = {68, 2};
   CHECK(pan_bo_sync_wait_action(2, points, done, 0) == PAN_BO_SYNC_WAIT_DONE);

   /* 等待回 0、A 的读数还差一（开发板第一组）：再等一轮 */
   const uint64_t lag[] = {67, 2};
   CHECK(pan_bo_sync_wait_action(2, points, lag, 0) == PAN_BO_SYNC_WAIT_RETRY);

   /* 等待回了非 0（超时一类）且读数没到点：按没等到 */
   CHECK(pan_bo_sync_wait_action(2, points, lag, -ETIMEDOUT) ==
         PAN_BO_SYNC_WAIT_FAIL);

   /* 读数饱和：设备丢失，即使返回 0 也按失败 */
   const uint64_t tdr[] = {UINT64_MAX, 2};
   CHECK(pan_bo_sync_wait_action(2, points, tdr, 0) == PAN_BO_SYNC_WAIT_FAIL);

   /* 没有要等的项 */
   CHECK(pan_bo_sync_wait_action(0, points, done, 0) == PAN_BO_SYNC_WAIT_DONE);
}

/* ---- 7. 共享 VM 时间线下的错判不再出现 ----
 * 开发板第一组：VM 时间线点 557 已到（别的上下文先完成），A 的点 68 没到。旧做法
 * 只看 VM 时间线，把 BO 判成空闲；按每上下文记账判忙。 */
static void
test_overtaken_vm_timeline(void)
{
   struct pan_bo_sync s;
   const bool vm_timeline_says_idle = true; /* 557 >= 557 */

   memset(&s, 0, sizeof(s));
   pan_bo_sync_record(&s, &ctx_a, 68, true);
   pan_bo_sync_record(&s, &ctx_b, 600, false); /* 别的上下文的读 */

   const uint64_t current[] = {67, 600};
   bool idle = true;

   for (uint32_t i = 0; i < s.count; i++) {
      if (!pan_bo_sync_point_reached(pan_bo_sync_entry_point(&s.entries[i],
                                                             true),
                                     current[i]))
         idle = false;
   }

   CHECK(vm_timeline_says_idle);
   CHECK(!idle);
}

/* ------------------------------------------------------------------------
 * 驱动循环一层（pan_bo_sync_wait_records、pan_bo_sync_note、
 * pan_bo_sync_collect_gpu_waits、pan_bo_sync_gpu_wait_batches）的集成用例。
 * pan_bo.c 与 pan_csf.c 调同一份，这里用假栅栏与假持有者驱动：
 *   - 假持有者 fake_owner：栅栏当前值 value、引用数 refs；等待之后 value 变成
 *     after_wait（0 = 不变），读数落地前还要再等 lag 次（模拟"信号已排进去、读数
 *     稍后落地"）。
 *   - 假等待：返回 wait_ret，按上面的规则推进各持有者的值，并核对调用时不持
 *     sync_lock。
 * 栅栏读数取开发板 Math 组的实测值（文件头）：点 68 读数 67、点 2 读数 2、点 2
 * 读数 1；几十个上下文的用例以这几组为底构造。
 * ------------------------------------------------------------------------ */

struct fake_owner {
   uint64_t value;
   uint64_t after_wait; /* 等待之后的值，0 = 不变 */
   unsigned lag;        /* 再等几次之后 after_wait 才落地 */
   int refs;
};

struct fake_bo {
   struct pan_bo_sync sync;
   bool locked;
   int lock_errors; /* 在锁内调了 wait 或 unref、重复取锁、没取就放 */
   int wait_calls;
   int wait_ret;
   bool last_wait_any;
   uint32_t last_wait_n;
   int sleeps;
   int full_calls;
   int dropped_calls;
   /* 第几号（0 起）持有者在"记录已满"的等待中完成；-1 = 都不完成 */
   int complete_on_full_wait;
   struct fake_owner *owners_for_full; /* complete_on_full_wait 的下标所指的数组 */
};

static struct fake_bo *g_cur_bo;

static void
fake_lock(void *bo)
{
   struct fake_bo *b = bo;

   if (b->locked)
      b->lock_errors++;
   b->locked = true;
}

static void
fake_unlock(void *bo)
{
   struct fake_bo *b = bo;

   if (!b->locked)
      b->lock_errors++;
   b->locked = false;
}

static uint64_t
fake_read(const void *owner)
{
   return ((const struct fake_owner *)owner)->value;
}

static void
fake_ref(const void *owner)
{
   ((struct fake_owner *)owner)->refs++;
}

static void
fake_unref(const void *owner)
{
   if (g_cur_bo && g_cur_bo->locked)
      g_cur_bo->lock_errors++;
   ((struct fake_owner *)owner)->refs--;
}

static int
fake_wait(void *bo, uint32_t n, const void *const *owners,
          const uint64_t *points, bool wait_any, uint64_t deadline)
{
   struct fake_bo *b = bo;

   (void)points;
   (void)deadline;
   if (b->locked)
      b->lock_errors++;
   b->wait_calls++;
   b->last_wait_any = wait_any;
   b->last_wait_n = n;

   if (wait_any && b->complete_on_full_wait >= 0) {
      struct fake_owner *o = &b->owners_for_full[b->complete_on_full_wait];

      o->value = o->after_wait ? o->after_wait : o->value;
      return b->wait_ret;
   }

   for (uint32_t i = 0; i < n; i++) {
      struct fake_owner *o = (struct fake_owner *)owners[i];

      if (o->lag) {
         o->lag--;
         continue;
      }
      if (o->after_wait)
         o->value = o->after_wait;
   }
   return b->wait_ret;
}

static bool
fake_deadline_passed(uint64_t deadline)
{
   (void)deadline;
   return false;
}

static void
fake_sleep_us(unsigned us)
{
   (void)us;
   if (g_cur_bo)
      g_cur_bo->sleeps++;
}

static void
fake_note_full(void *bo, uint32_t in_flight, uint64_t point)
{
   (void)in_flight;
   (void)point;
   ((struct fake_bo *)bo)->full_calls++;
}

static void
fake_note_dropped(void *bo, uint64_t point, bool write, int ret)
{
   (void)point;
   (void)write;
   (void)ret;
   ((struct fake_bo *)bo)->dropped_calls++;
}

static const struct pan_bo_sync_ops fake_ops = {
   .lock = fake_lock,
   .unlock = fake_unlock,
   .read = fake_read,
   .ref = fake_ref,
   .unref = fake_unref,
   .wait = fake_wait,
   .deadline_passed = fake_deadline_passed,
   .sleep_us = fake_sleep_us,
   .note_full = fake_note_full,
   .note_dropped = fake_note_dropped,
};

static void
fake_bo_init(struct fake_bo *b)
{
   memset(b, 0, sizeof(*b));
   b->complete_on_full_wait = -1;
   g_cur_bo = b;
}

/* ---- 8. CPU 等待：开发板 Math 组的三组读数 ---- */
static void
test_wait_records_board(void)
{
   struct fake_bo b;
   struct fake_owner a = {0}, c = {0};

   /* 第一组：上下文 A 写了这块 BO，点 68，读数 67 */
   fake_bo_init(&b);
   a.value = 67;
   a.after_wait = 68;
   CHECK(pan_bo_sync_note(&b.sync, &fake_ops, &b, &a, 68, true, NULL) ==
         PAN_BO_SYNC_NOTE_RECORDED);
   CHECK(a.refs == 1 && b.sync.count == 1);

   /* 超时 0：只读值，判忙，不调 wait、不加引用 */
   CHECK(!pan_bo_sync_wait_records(&b.sync, &fake_ops, &b, true, 0, true));
   CHECK(b.wait_calls == 0 && a.refs == 1);
   /* CPU 读（只等写点）同样判忙 */
   CHECK(!pan_bo_sync_wait_records(&b.sync, &fake_ops, &b, true, 0, false));

   /* 阻塞：等到 68，去掉这一项、放掉记录的引用 */
   CHECK(pan_bo_sync_wait_records(&b.sync, &fake_ops, &b, false, UINT64_MAX,
                                  true));
   CHECK(b.wait_calls == 1 && !b.last_wait_any && b.last_wait_n == 1);
   CHECK(b.sync.count == 0 && a.refs == 0);
   CHECK(b.lock_errors == 0 && !b.locked);

   /* 第二组：点 2、读数 2，已到点，不进等待 */
   fake_bo_init(&b);
   memset(&a, 0, sizeof(a));
   a.value = 2;
   pan_bo_sync_note(&b.sync, &fake_ops, &b, &a, 2, true, NULL);
   CHECK(pan_bo_sync_wait_records(&b.sync, &fake_ops, &b, true, 0, true));
   CHECK(pan_bo_sync_wait_records(&b.sync, &fake_ops, &b, false, UINT64_MAX,
                                  true));
   CHECK(b.wait_calls == 0);

   /* 第三组：点 2、读数 1；等待回 0 但读数晚一轮才落地：让出 CPU 一次再等 */
   fake_bo_init(&b);
   memset(&a, 0, sizeof(a));
   a.value = 1;
   a.after_wait = 2;
   a.lag = 1;
   pan_bo_sync_note(&b.sync, &fake_ops, &b, &a, 2, true, NULL);
   CHECK(pan_bo_sync_wait_records(&b.sync, &fake_ops, &b, false, UINT64_MAX,
                                  false));
   CHECK(b.wait_calls == 2 && b.sleeps == 1);
   CHECK(b.sync.count == 0 && a.refs == 0 && b.lock_errors == 0);

   /* 两个上下文：A 写（点 68 读数 67），C 只读（点 2 读数 1）。CPU 读只等 A 的
    * 写点，C 的读不拦 */
   fake_bo_init(&b);
   memset(&a, 0, sizeof(a));
   memset(&c, 0, sizeof(c));
   a.value = 67;
   a.after_wait = 68;
   c.value = 1;
   pan_bo_sync_note(&b.sync, &fake_ops, &b, &a, 68, true, NULL);
   pan_bo_sync_note(&b.sync, &fake_ops, &b, &c, 2, false, NULL);
   CHECK(pan_bo_sync_wait_records(&b.sync, &fake_ops, &b, false, UINT64_MAX,
                                  false));
   CHECK(b.last_wait_n == 1);
   /* A 已完成并去掉；C 的读还在途，留着 */
   CHECK(b.sync.count == 1 && b.sync.entries[0].owner == &c);
   CHECK(a.refs == 0 && c.refs == 1);
   /* 写访问（释放、复用）要等 C 的读：超时 0 判忙 */
   CHECK(!pan_bo_sync_wait_records(&b.sync, &fake_ops, &b, true, 0, true));
}

/* ---- 9. CPU 等待失败：超时、设备丢失 ---- */
static void
test_wait_records_fail(void)
{
   struct fake_bo b;
   struct fake_owner a = {0};

   /* 超时：wait 回非 0、读数没动 */
   fake_bo_init(&b);
   a.value = 67;
   pan_bo_sync_note(&b.sync, &fake_ops, &b, &a, 68, true, NULL);
   b.wait_ret = -ETIMEDOUT;
   CHECK(!pan_bo_sync_wait_records(&b.sync, &fake_ops, &b, false, 1000, true));
   CHECK(b.wait_calls == 1 && b.sleeps == 0);
   /* 等待时加的引用已放，记录的引用还在 */
   CHECK(a.refs == 1 && b.sync.count == 1);

   /* 设备丢失：读数饱和，wait 回 0 也按失败，不重试 */
   fake_bo_init(&b);
   memset(&a, 0, sizeof(a));
   a.value = 67;
   a.after_wait = PAN_BO_SYNC_TDR_VALUE;
   pan_bo_sync_note(&b.sync, &fake_ops, &b, &a, 68, true, NULL);
   CHECK(!pan_bo_sync_wait_records(&b.sync, &fake_ops, &b, false, UINT64_MAX,
                                   true));
   CHECK(b.wait_calls == 1 && b.sleeps == 0 && a.refs == 1);
   /* 饱和的项去不掉：之后的非阻塞判定仍判忙 */
   CHECK(!pan_bo_sync_wait_records(&b.sync, &fake_ops, &b, true, 0, true));
   CHECK(b.lock_errors == 0);
}

/* ---- 10. 记一次访问：记录已满时先等一项；设备丢失时不记 ---- */
static void
test_note_full(void)
{
   struct fake_bo b;
   struct fake_owner many[PAN_BO_SYNC_SLOTS + 1];
   uint32_t full_waits = 0;

   /* 8 个上下文都还在途（点 68 + i，读数 67），第 9 个来记 */
   fake_bo_init(&b);
   memset(many, 0, sizeof(many));
   for (unsigned i = 0; i < PAN_BO_SYNC_SLOTS; i++) {
      many[i].value = 67;
      CHECK(pan_bo_sync_note(&b.sync, &fake_ops, &b, &many[i], 68 + i, true,
                             NULL) == PAN_BO_SYNC_NOTE_RECORDED);
   }
   CHECK(b.sync.count == PAN_BO_SYNC_SLOTS);

   /* 第 3 号在等待中完成（读数到 71），去掉它之后记下第 9 个 */
   b.owners_for_full = many;
   b.complete_on_full_wait = 3;
   many[3].after_wait = 71;
   many[PAN_BO_SYNC_SLOTS].value = 1;
   CHECK(pan_bo_sync_note(&b.sync, &fake_ops, &b, &many[PAN_BO_SYNC_SLOTS], 2,
                          false, &full_waits) == PAN_BO_SYNC_NOTE_RECORDED);
   CHECK(full_waits == 1 && b.full_calls == 1 && b.last_wait_any);
   CHECK(b.last_wait_n == PAN_BO_SYNC_SLOTS);
   CHECK(b.sleeps == 1);
   CHECK(b.sync.count == PAN_BO_SYNC_SLOTS);
   CHECK(many[3].refs == 0 && many[PAN_BO_SYNC_SLOTS].refs == 1);
   for (unsigned i = 0; i < PAN_BO_SYNC_SLOTS; i++) {
      if (i != 3)
         CHECK(many[i].refs == 1);
   }

   /* 设备丢失：等空位回非 0，这一次不记、写一行原因，引用都放回 */
   struct fake_owner late = {0};

   b.complete_on_full_wait = -1;
   b.wait_ret = -1;
   CHECK(pan_bo_sync_note(&b.sync, &fake_ops, &b, &late, 5, true,
                          &full_waits) == PAN_BO_SYNC_NOTE_DROPPED);
   CHECK(b.dropped_calls == 1 && late.refs == 0 && full_waits == 1);
   for (unsigned i = 0; i <= PAN_BO_SYNC_SLOTS; i++) {
      if (i != 3)
         CHECK(many[i].refs == 1);
   }

   /* 点 0 与空持有者：没有可记的工作 */
   CHECK(pan_bo_sync_note(&b.sync, &fake_ops, &b, &late, 0, true, NULL) ==
         PAN_BO_SYNC_NOTE_NOTHING);
   CHECK(pan_bo_sync_note(&b.sync, &fake_ops, &b, NULL, 5, true, NULL) ==
         PAN_BO_SYNC_NOTE_NOTHING);
   CHECK(b.lock_errors == 0);
}

/* 假等待集合：定长数组，cap 之后 grow 回 NULL（模拟内存不足） */
struct fake_set {
   struct pan_bo_sync_wait_item items[128];
   uint32_t count, cap;
};

static struct pan_bo_sync_wait_item *
fake_set_items(void *set, uint32_t *count)
{
   struct fake_set *s = set;

   *count = s->count;
   return s->items;
}

static struct pan_bo_sync_wait_item *
fake_set_grow(void *set)
{
   struct fake_set *s = set;

   if (s->count >= s->cap)
      return NULL;
   return &s->items[s->count++];
}

static const struct pan_bo_sync_wait_set_ops fake_set_ops = {
   .items = fake_set_items,
   .grow = fake_set_grow,
};

/* 假 GPU 等待：记下每一批的起点与对象数 */
struct fake_batches {
   uint32_t first[8], n[8];
   uint32_t calls;
   int fail_at; /* 第几批回失败，-1 = 都成功 */
};

static int
fake_flush(void *cb, uint32_t first, uint32_t n)
{
   struct fake_batches *f = cb;

   if (f->calls < 8) {
      f->first[f->calls] = first;
      f->n[f->calls] = n;
   }
   return (int)f->calls++ == f->fail_at ? -5 : 0;
}

/* 一批 BO 被 nctx 个别的上下文写过（每个上下文写一块，每块 BO 至多
 * PAN_BO_SYNC_SLOTS 项），提交方 self 也写过其中几块。收集之后按 GPU 等待的上限
 * 分批，分页点排在 0 号。 */
static void
run_gpu_wait_case(unsigned nctx, bool paging, unsigned want_batches,
                  const uint32_t *want_n)
{
   enum { MAX_BOS = 16 };
   struct fake_bo bos[MAX_BOS];
   struct fake_owner ctxs[64];
   struct fake_owner self = {0};
   struct fake_set set;
   struct fake_batches f;
   const unsigned nbos = (nctx + PAN_BO_SYNC_SLOTS - 1) / PAN_BO_SYNC_SLOTS;

   memset(ctxs, 0, sizeof(ctxs));
   memset(&set, 0, sizeof(set));
   set.cap = 128;
   self.value = 1;

   for (unsigned k = 0; k < nbos; k++)
      fake_bo_init(&bos[k]);
   g_cur_bo = NULL;

   /* 第 i 个上下文写第 i / 8 块 BO：点 68 + i，读数 67（都还在途） */
   for (unsigned i = 0; i < nctx; i++) {
      ctxs[i].value = 67;
      pan_bo_sync_note(&bos[i / PAN_BO_SYNC_SLOTS].sync, &fake_ops,
                       &bos[i / PAN_BO_SYNC_SLOTS], &ctxs[i], 68 + i, true,
                       NULL);
   }

   /* 第 0 号上下文又读了第 1 块 BO（点更大）：合并成一项，取较大的点 */
   if (nbos > 1) {
      /* 第 1 块已满：先让第 8 号完成，腾出位置 */
      ctxs[PAN_BO_SYNC_SLOTS].value = 68 + PAN_BO_SYNC_SLOTS;
      pan_bo_sync_note(&bos[1].sync, &fake_ops, &bos[1], &ctxs[0], 200, false,
                       NULL);
      ctxs[PAN_BO_SYNC_SLOTS].value = 67; /* 之后照旧在途 */
   }

   int self_refs_before = self.refs;

   for (unsigned k = 0; k < nbos; k++) {
      CHECK(pan_bo_sync_collect_gpu_waits(&bos[k].sync, &fake_ops, &bos[k],
                                          &self, true, &fake_set_ops, &set));
      CHECK(bos[k].lock_errors == 0 && !bos[k].locked);
   }

   /* 第 8 号上下文已经完成并被去掉（第 1 块腾位时），其余每个上下文一项 */
   const unsigned want_items = nbos > 1 ? nctx - 1 : nctx;

   CHECK(set.count == want_items);
   CHECK(self.refs == self_refs_before);
   for (uint32_t j = 0; j < set.count; j++) {
      const struct fake_owner *o = set.items[j].owner;

      if (o == &ctxs[0])
         CHECK(set.items[j].point == (nbos > 1 ? 200 : 68));
   }

   /* 每一项给持有者加了一个引用：记录的引用 1 + 集合的引用 1 */
   for (unsigned i = 0; i < nctx; i++) {
      if (nbos > 1 && i == PAN_BO_SYNC_SLOTS)
         CHECK(ctxs[i].refs == 0);
      else if (nbos > 1 && i == 0)
         CHECK(ctxs[i].refs == 3); /* 两块 BO 各记一项 + 集合一项 */
      else
         CHECK(ctxs[i].refs == 2);
   }

   memset(&f, 0, sizeof(f));
   f.fail_at = -1;
   const uint32_t total = set.count + (paging ? 1 : 0);

   CHECK(pan_bo_sync_gpu_wait_batches(total, PAN_BO_SYNC_GPU_WAIT_MAX_OBJECTS,
                                      fake_flush, &f) == 0);
   CHECK(f.calls == want_batches);

   uint32_t next = 0;

   for (unsigned j = 0; j < want_batches && j < 8; j++) {
      CHECK(f.first[j] == next && f.n[j] == want_n[j]);
      CHECK(f.n[j] <= PAN_BO_SYNC_GPU_WAIT_MAX_OBJECTS);
      next += f.n[j];
   }
   CHECK(next == total);

   /* 第二批失败：返回它的结果，不再排后面的批 */
   if (want_batches > 1) {
      memset(&f, 0, sizeof(f));
      f.fail_at = 1;
      CHECK(pan_bo_sync_gpu_wait_batches(total,
                                         PAN_BO_SYNC_GPU_WAIT_MAX_OBJECTS,
                                         fake_flush, &f) == -5);
      CHECK(f.calls == 2);
   }

   /* 调用方用完放集合的引用（panfrost_bo_wait_set_release 的做法） */
   for (uint32_t j = 0; j < set.count; j++)
      fake_unref(set.items[j].owner);
   for (unsigned i = 0; i < nctx; i++) {
      if (nbos > 1 && i == PAN_BO_SYNC_SLOTS)
         CHECK(ctxs[i].refs == 0);
      else if (nbos > 1 && i == 0)
         CHECK(ctxs[i].refs == 2);
      else
         CHECK(ctxs[i].refs == 1);
   }
}

/* ---- 11. GPU 等待集合与分批：33 与 64 个对象 ---- */
static void
test_gpu_wait_batches(void)
{
   /* 33 个别的上下文（第 8 号已完成，余 32 项）+ 分页点 = 33 个对象：32 + 1 */
   static const uint32_t b33[] = {32, 1};
   run_gpu_wait_case(33, true, 2, b33);

   /* 64 个别的上下文（余 63 项）+ 分页点 = 64 个对象：32 + 32 */
   static const uint32_t b64[] = {32, 32};
   run_gpu_wait_case(64, true, 2, b64);

   /* 33 个上下文、没有分页点：32 个对象，一批 */
   static const uint32_t b32[] = {32};
   run_gpu_wait_case(33, false, 1, b32);

   /* 只有一块 BO（8 个上下文）+ 分页点 = 9 个对象：一批 */
   static const uint32_t b8[] = {9};
   run_gpu_wait_case(8, true, 1, b8);

   /* 没有对象：不排等待 */
   struct fake_batches f;

   memset(&f, 0, sizeof(f));
   f.fail_at = -1;
   CHECK(pan_bo_sync_gpu_wait_batches(0, PAN_BO_SYNC_GPU_WAIT_MAX_OBJECTS,
                                      fake_flush, &f) == 0);
   CHECK(f.calls == 0);
}

/* ---- 12. 收集：自己的项、已到点的项不进集合；集合内存不足 ---- */
static void
test_collect_skip_and_oom(void)
{
   struct fake_bo b;
   struct fake_owner self = {0}, a = {0}, c = {0};
   struct fake_set set;

   fake_bo_init(&b);
   self.value = 67; /* 自己的写还在途：同一队列按序执行，不等 */
   a.value = 2;     /* 开发板第二组：点 2 读数 2，已到点 */
   c.value = 1;     /* 开发板第三组：点 2 读数 1，在途 */
   pan_bo_sync_note(&b.sync, &fake_ops, &b, &self, 68, true, NULL);
   pan_bo_sync_note(&b.sync, &fake_ops, &b, &c, 2, false, NULL);
   /* a 的项在记 c 之前被去掉（已到点）；直接放进记录以覆盖"已到点不进集合" */
   b.sync.entries[b.sync.count++] =
      (struct pan_bo_sync_entry){.owner = &a, .read_point = 2,
                                 .write_point = 2};
   a.refs++;

   memset(&set, 0, sizeof(set));
   set.cap = 128;
   /* 提交方只读：只等别人的写。c 只读过，不进集合 */
   CHECK(pan_bo_sync_collect_gpu_waits(&b.sync, &fake_ops, &b, &self, false,
                                       &fake_set_ops, &set));
   CHECK(set.count == 0);

   /* 提交方写：要等 c 的读 */
   CHECK(pan_bo_sync_collect_gpu_waits(&b.sync, &fake_ops, &b, &self, true,
                                       &fake_set_ops, &set));
   CHECK(set.count == 1 && set.items[0].owner == &c &&
         set.items[0].point == 2);
   CHECK(c.refs == 2 && self.refs == 1 && a.refs == 1);

   /* 集合内存不足：回 false，已加进集合的项正常持引用、由调用方放 */
   struct fake_owner d = {0};

   d.value = 1;
   pan_bo_sync_note(&b.sync, &fake_ops, &b, &d, 3, true, NULL);
   memset(&set, 0, sizeof(set));
   set.cap = 1;
   CHECK(!pan_bo_sync_collect_gpu_waits(&b.sync, &fake_ops, &b, &self, true,
                                        &fake_set_ops, &set));
   CHECK(set.count == 1);
   CHECK(b.lock_errors == 0 && !b.locked);
}

/* ---- 13. 平铺资源的空闲等待跨上下文（panfrost_device 的 gpu_va_sync） ----
 * 有平铺资源活着时，每个上下文的每次提交都按写记进设备的记录；
 * panfrost_wddm_tile_wait_idle 用 pan_bo_sync_wait_records 逐个上下文等。开发板
 * Math 组第一组：VM 时间线点 557 已到，而另一上下文 B 的点 68 读数 67。本上下文
 * A 的点 2 已到。等待只等 B，等到 68 之后记录清空。 */
static void
test_tiled_wait_across_contexts(void)
{
   struct fake_bo dev;
   struct fake_owner a = {0}, b = {0};

   fake_bo_init(&dev);
   a.value = 2;
   b.value = 67;
   b.after_wait = 68;
   CHECK(pan_bo_sync_note(&dev.sync, &fake_ops, &dev, &b, 68, true, NULL) ==
         PAN_BO_SYNC_NOTE_RECORDED);
   CHECK(pan_bo_sync_note(&dev.sync, &fake_ops, &dev, &a, 2, true, NULL) ==
         PAN_BO_SYNC_NOTE_RECORDED);

   CHECK(pan_bo_sync_wait_records(&dev.sync, &fake_ops, &dev, false,
                                  UINT64_MAX, true));
   CHECK(dev.wait_calls == 1 && dev.last_wait_n == 1);
   CHECK(dev.sync.count == 0 && a.refs == 0 && b.refs == 0);

   /* B 的上下文被复位（读数饱和）：等待失败。这时 GPU 上已没有在运行的工作，调用方
    * 正常放存储 */
   fake_bo_init(&dev);
   memset(&b, 0, sizeof(b));
   b.value = 67;
   b.after_wait = PAN_BO_SYNC_TDR_VALUE;
   pan_bo_sync_note(&dev.sync, &fake_ops, &dev, &b, 68, true, NULL);
   CHECK(!pan_bo_sync_wait_records(&dev.sync, &fake_ops, &dev, false,
                                   UINT64_MAX, true));
   CHECK(dev.lock_errors == 0);
}

int
main(void)
{
   test_record();
   test_points();
   test_prune();
   test_gpu_wait();
   test_wait_set();
   test_wait_action();
   test_overtaken_vm_timeline();
   test_wait_records_board();
   test_wait_records_fail();
   test_note_full();
   test_gpu_wait_batches();
   test_collect_skip_and_oom();
   test_tiled_wait_across_contexts();

   printf("pan_bo_sync_test: %s (%d checks failed)\n",
          g_failures ? "FAIL" : "PASS", g_failures);
   return g_failures ? 1 : 0;
}
