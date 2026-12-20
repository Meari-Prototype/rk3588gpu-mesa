/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 导入共享分配的驻留管理（pan_wddm_kmod_resid.h）的 PC 单测，仅 x64 host
 * （meson test）。本文件直接编 pan_wddm_kmod_resid.c（纯判定 + LRU + 状态机，
 * 不链 libpankmod，WDK 类型不进这个可执行文件），逐出、重新驻留、"已完成值"
 * 与对象引用用下面的假回调。
 *
 * 期望值：宽限期表与三种判定的输入按 pan_wddm_kmod_resid.h 的公式与判定次序
 * 构造；只能放在扫描段的对象的宽限期固定 1000 ms，预算未知也正常老化；场景的
 * 点值取小整数，重新驻留的分页栅栏值 7 由假实现记进 paging_point，与 kmod 侧
 * "回调自己并入 VM 分页点"的契约一致。
 *
 * 日志不写进这里：统计从管理器读，末行给出核对项数与失败数。
 * 文档：UMC-KMOD-DEV
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pan_wddm_kmod_resid.h"

#define MIB  (1024ull * 1024ull)
#define INF  PAN_WDDM_RESID_GRACE_INFINITE

static unsigned checks;
static unsigned failed;

static void
check_u64(const char *name, uint64_t got, uint64_t want)
{
   const bool ok = got == want;

   checks++;
   if (!ok)
      failed++;
   printf("%s  %-58s got=%" PRIu64 " want=%" PRIu64 "\n",
          ok ? "PASS" : "FAIL", name, got, want);
}

static void
check_bool(const char *name, bool got, bool want)
{
   const bool ok = got == want;

   checks++;
   if (!ok)
      failed++;
   printf("%s  %-58s got=%u want=%u\n", ok ? "PASS" : "FAIL", name,
          (unsigned)got, (unsigned)want);
}

/* ---- 假回调 ---- */

struct test_ctx {
   struct pan_wddm_resid *r;      /* 假回调里读统计，证明状态锁没有被持有 */
   struct pan_wddm_resid_entry *watch;   /* 假回调里核状态迁移 */
   void *evicted[8];
   unsigned evicted_n;
   void *residents[8];
   unsigned resident_n;
   bool evict_ok;
   bool resident_ok;
   bool retain_ok;
   uint64_t completed;      /* 假的时间线已完成值 */
   uint64_t resident_fence; /* 假 MakeResident 回的分页栅栏值 */
   uint64_t paging_point;   /* 假实现记下的分页点 */
   unsigned retain_n;
   unsigned release_n;
   unsigned evict_calls;       /* 假 Evict 被调用的次数（含失败） */
   bool callback_checked;      /* 回调里读统计的入口运行过（它要拿状态锁） */
   bool evict_state_ok;        /* 逐出回调看到 evicting 与 resident */
   bool resident_state_ok;     /* 重新驻留回调看到 resident=false、pins=0 */
};

static bool
fake_evict(void *ctx, void *obj)
{
   struct test_ctx *t = ctx;
   struct pan_wddm_resid_stats st;

   /* 状态锁必须没有被持有：这个入口自己要拿它（锁被持有时会自锁死） */
   pan_wddm_resid_stats_get(t->r, &st);
   t->callback_checked = true;
   t->evict_calls++;

   if (t->watch != NULL)
      t->evict_state_ok = t->watch->evicting && t->watch->resident;

   if (!t->evict_ok)
      return false;
   if (t->evicted_n < 8)
      t->evicted[t->evicted_n++] = obj;
   return true;
}

static bool
fake_resident(void *ctx, void *obj)
{
   struct test_ctx *t = ctx;
   struct pan_wddm_resid_stats st;

   pan_wddm_resid_stats_get(t->r, &st);
   t->callback_checked = true;

   /* 重新驻留的结果与钉住计数在同一临界区落实：回调期间两者都还没到位 */
   if (t->watch != NULL)
      t->resident_state_ok = !t->watch->resident && t->watch->pins == 0;

   if (!t->resident_ok)
      return false;
   if (t->resident_n < 8)
      t->residents[t->resident_n++] = obj;
   t->paging_point = t->resident_fence;
   return true;
}

static uint64_t
fake_completed(void *ctx, const void *vm)
{
   struct test_ctx *t = ctx;

   (void)vm;
   return t->completed;
}

static bool
fake_retain(void *ctx, void *obj)
{
   struct test_ctx *t = ctx;

   (void)obj;
   if (!t->retain_ok)
      return false;
   t->retain_n++;
   return true;
}

static void
fake_release(void *ctx, void *obj)
{
   struct test_ctx *t = ctx;

   (void)obj;
   t->release_n++;
}

static const struct pan_wddm_resid_ops *
test_ops(struct test_ctx *t)
{
   static struct pan_wddm_resid_ops ops;

   ops = (struct pan_wddm_resid_ops){
      .ctx = t,
      .evict = fake_evict,
      .make_resident = fake_resident,
      .completed_point = fake_completed,
      .retain = fake_retain,
      .release = fake_release,
   };
   return &ops;
}

/* ---- 1. 宽限期（budget = 256 MiB） ---- */

static void
test_grace(void)
{
   const uint64_t mb = MIB;

   check_u64("grace usage=256 (p=1.0)", pan_wddm_resid_grace_ms(256 * mb, 256 * mb), 1000);
   check_u64("grace usage=240 (p=0.9375)", pan_wddm_resid_grace_ms(240 * mb, 256 * mb), 13291);
   check_u64("grace usage=192 (p=0.75)", pan_wddm_resid_grace_ms(192 * mb, 256 * mb), 50166);
   check_u64("grace usage=179 (p=0.6992)", pan_wddm_resid_grace_ms(179 * mb, 256 * mb), INF);
   check_u64("grace usage=128 (p=0.5)", pan_wddm_resid_grace_ms(128 * mb, 256 * mb), INF);
   check_u64("grace usage=300 (p clamped to 1.0)", pan_wddm_resid_grace_ms(300 * mb, 256 * mb), 1000);
   check_u64("grace budget=0", pan_wddm_resid_grace_ms(256 * mb, 0), INF);
}

/* ---- 2. 老化逐出（已完成点 10、now 5000、grace 1000） ---- */

static struct pan_wddm_resid_entry
aged_entry(uint64_t point, uint64_t ms, uint32_t pins, bool resident)
{
   struct pan_wddm_resid_entry e;

   memset(&e, 0, sizeof(e));
   e.ref_point = point;
   e.ref_ms = ms;
   e.pins = pins;
   e.resident = resident;
   return e;
}

static void
test_aged(void)
{
   struct pan_wddm_resid_entry e;

   e = aged_entry(10, 3999, 0, true);
   check_bool("aged point 10 ms 3999 resident -> evict",
              pan_wddm_resid_evictable(&e) &&
                 pan_wddm_resid_should_evict_aged(&e, 10, 5000, 1000), true);
   e = aged_entry(10, 4000, 0, true);
   check_bool("aged point 10 ms 4000 -> keep",
              pan_wddm_resid_should_evict_aged(&e, 10, 5000, 1000), false);
   e = aged_entry(11, 0, 0, true);
   check_bool("aged point 11 (GPU not done) -> keep",
              pan_wddm_resid_should_evict_aged(&e, 10, 5000, 1000), false);
   e = aged_entry(5, 0, 1, true);
   check_bool("aged point 5 pinned -> not evictable",
              pan_wddm_resid_evictable(&e), false);
   e = aged_entry(5, 0, 0, false);
   check_bool("aged not resident -> not evictable",
              pan_wddm_resid_evictable(&e), false);
   e = aged_entry(8, 4001, 0, true);
   check_bool("aged exactly in grace -> keep",
              pan_wddm_resid_should_evict_aged(&e, 10, 5000, 1000), false);
   /* 最近引用晚于调用方取的时刻（别的线程在取时刻之后记了引用）：按距今 0 算 */
   e = aged_entry(8, 5001, 0, true);
   check_bool("aged ref_ms after now -> keep",
              pan_wddm_resid_should_evict_aged(&e, 10, 5000, 1000), false);
   check_u64("age of a reference after now", pan_wddm_resid_age_ms(5000, 5001), 0);
   check_u64("age of a reference before now", pan_wddm_resid_age_ms(5000, 3999), 1001);
}

/* ---- 3. 周期修剪（当前序号 3、已完成点 10） ---- */

static void
test_periodic(void)
{
   struct pan_wddm_resid_entry e;

   e = aged_entry(9, 0, 0, true);
   e.ref_trim = 1;
   check_bool("periodic ref_trim 1 point 9 -> evict",
              pan_wddm_resid_should_evict_periodic(&e, 10, 3), true);
   e.ref_trim = 2;
   check_bool("periodic ref_trim 2 -> keep",
              pan_wddm_resid_should_evict_periodic(&e, 10, 3), false);
   e.ref_trim = 1;
   e.ref_point = 11;
   check_bool("periodic ref_trim 1 point 11 -> keep",
              pan_wddm_resid_should_evict_periodic(&e, 10, 3), false);
   e.ref_point = 9;
   e.pins = 1;
   check_bool("periodic pinned -> not evictable",
              pan_wddm_resid_evictable(&e), false);
}

/* ---- 管理器：注册、记录引用、老化、重新驻留 ---- */

static struct pan_wddm_resid resid;
static struct pan_wddm_resid_entry entry_x, entry_y;
static int obj_x, obj_y;
static bool resid_ready;

static void
reset_manager(void)
{
   if (resid_ready)
      pan_wddm_resid_fini(&resid);
   pan_wddm_resid_init(&resid);
   resid_ready = true;
   memset(&entry_x, 0, sizeof(entry_x));
   memset(&entry_y, 0, sizeof(entry_y));
}

/* 场景：导入 X → 提交引用（点 1）→ 完成到 1 → 时刻超过宽限期后的提交只引用 Y →
 * X 被逐出（Evict 收到 X）→ 下一次提交引用 X → MakeResident 收到 X，分页栅栏值 7
 * 并入分页点（取值为 7）。 */
static void
test_scenario(void)
{
   struct test_ctx t;
   const struct pan_wddm_resid_ops *ops;
   struct pan_wddm_resid_out out = {0};

   memset(&t, 0, sizeof(t));
   t.r = &resid;
   t.evict_ok = true;
   t.resident_ok = true;
   t.retain_ok = true;
   t.resident_fence = 7;
   ops = test_ops(&t);

   reset_manager();
   pan_wddm_resid_note_budget(&resid, 256 * MIB, 256 * MIB, 0);   /* grace 1000 */

   check_bool("register X", pan_wddm_resid_register(&resid, &entry_x, &obj_x, 0x100,
                                                    8 * MIB, 0, false, false), true);
   check_bool("register Y", pan_wddm_resid_register(&resid, &entry_y, &obj_y, 0x200,
                                                    4 * MIB, 0, false, false), true);

   t.completed = 0;
   check_bool("touch X point 1 (marks resident_pending)",
              pan_wddm_resid_touch(&resid, &entry_x, (const void *)0x1, 1, 1000),
              true);
   check_bool("resolve X re-residents",
              pan_wddm_resid_resolve(&resid, &entry_x, ops, &out), true);
   check_u64("X first touch re-residents once", t.resident_n, 1);
   check_u64("X first touch makes it resident", entry_x.resident ? 1 : 0, 1);
   check_u64("X reference point is the signal point", entry_x.ref_point, 1);

   t.completed = 1;   /* GPU 完成到点 1 */

   /* 5000 毫秒后的提交只引用 Y：X 距最近引用 4000 毫秒，超过宽限期 */
   check_bool("touch Y point 2",
              pan_wddm_resid_touch(&resid, &entry_y, (const void *)0x1, 2, 5000),
              true);
   check_bool("resolve Y re-residents",
              pan_wddm_resid_resolve(&resid, &entry_y, ops, &out), true);

   /* 老化在 Y 之前停：最旧的是 X */
   pan_wddm_resid_age(&resid, 5000, ops, &out);
   check_u64("aged evictions", out.evicted, 1);
   check_bool("Evict received X", t.evicted_n == 1 && t.evicted[0] == &obj_x, true);
   check_u64("X is not resident", entry_x.resident ? 1 : 0, 0);
   check_bool("Y is still resident", entry_y.resident, true);

   /* 下一批引用 X：先重新驻留，分页栅栏值 7 记进分页点 */
   t.completed = 2;
   check_bool("touch X point 3 marks resident_pending",
              pan_wddm_resid_touch(&resid, &entry_x, (const void *)0x1, 3, 6000),
              true);
   check_bool("resolve X re-residents again",
              pan_wddm_resid_resolve(&resid, &entry_x, ops, &out), true);
   check_u64("MakeResident calls so far (X, Y, X again)", t.resident_n, 3);
   check_bool("MakeResident received X again", t.residents[2] == &obj_x, true);
   check_u64("paging point is 7", t.paging_point, 7);
   check_u64("X is resident again", entry_x.resident ? 1 : 0, 1);
   check_u64("X reference point is the new signal point", entry_x.ref_point, 3);

   /* 重新驻留失败时批次失败（返回 false，引用照旧记上） */
   reset_manager();
   out = (struct pan_wddm_resid_out){0};
   pan_wddm_resid_note_budget(&resid, 256 * MIB, 256 * MIB, 0);
   pan_wddm_resid_register(&resid, &entry_x, &obj_x, 0x100, 8 * MIB, 0, false,
                           false);
   t.resident_ok = false;
   check_bool("touch X records even when MakeResident will fail",
              pan_wddm_resid_touch(&resid, &entry_x, (const void *)0x1, 1, 1000),
              true);
   check_bool("resolve X fails when MakeResident fails",
              pan_wddm_resid_resolve(&resid, &entry_x, ops, &out), false);
   check_u64("failed re-resident keeps X out of the list", entry_x.resident ? 1 : 0, 0);
   check_u64("failed re-resident counted", out.failed, 1);
   t.resident_ok = true;

   /* 逐出失败：状态不变 */
   reset_manager();
   out = (struct pan_wddm_resid_out){0};
   t.evicted_n = 0;
   t.evict_ok = false;
   pan_wddm_resid_note_budget(&resid, 256 * MIB, 256 * MIB, 0);
   pan_wddm_resid_register(&resid, &entry_x, &obj_x, 0x100, 8 * MIB, 0, true,
                           false);
   entry_x.ref_point = 1;
   entry_x.ref_ms = 0;
   entry_x.vm = (const void *)0x1;
   t.completed = 2;
   pan_wddm_resid_age(&resid, 5000, ops, &out);
   check_u64("failed Evict leaves X resident", entry_x.resident ? 1 : 0, 1);
   check_u64("failed Evict counted", out.failed, 1);
   t.evict_ok = true;
}

/* ---- 4. 按预算修剪 ---- */

static struct pan_wddm_resid_entry bud[4];
static int bud_obj[4];

static void
budget_setup(struct test_ctx *t, uint64_t *completed)
{
   (void)t;
   reset_manager();
   for (unsigned i = 0; i < 4; i++) {
      memset(&bud[i], 0, sizeof(bud[i]));
      pan_wddm_resid_register(&resid, &bud[i], &bud_obj[i], 0x10 + i, 4 * MIB, 0,
                              true, false);
      bud[i].ref_point = 1;
      bud[i].ref_ms = 0;
      bud[i].vm = (const void *)0x1;   /* 假 VM：已完成值走假回调 */
   }
   /* 四块的尺寸：A 8 MiB、B 4 MiB、C 16 MiB、D 4 MiB */
   bud[0].size = 8 * MIB;
   bud[1].size = 4 * MIB;
   bud[2].size = 16 * MIB;
   bud[3].size = 4 * MIB;

   bud[1].pins = 1;               /* B 钉住 */
   bud[2].ref_point = 11;         /* C 未完成 */
   *completed = 10;
}

static void
test_budget(void)
{
   struct test_ctx t;
   struct pan_wddm_resid_out out = {0};
   uint64_t completed = 0;

   memset(&t, 0, sizeof(t));
   t.r = &resid;
   t.evict_ok = true;
   t.retain_ok = true;

   budget_setup(&t, &completed);
   t.completed = completed;
   pan_wddm_resid_trim(&resid, 0x4u, 10 * MIB, 0, test_ops(&t), &out);
   check_u64("budget 10 MiB evicted count", out.evicted, 2);
   check_u64("budget 10 MiB evicted bytes", out.bytes, 12 * MIB);
   check_bool("budget 10 MiB evicted A", t.evicted_n >= 1 && t.evicted[0] == &bud_obj[0], true);
   check_bool("budget 10 MiB evicted D", t.evicted_n >= 2 && t.evicted[1] == &bud_obj[3], true);
   check_bool("budget 10 MiB kept pinned B", bud[1].resident, true);
   check_bool("budget 10 MiB kept unfinished C", bud[2].resident, true);

   memset(&t, 0, sizeof(t));
   t.r = &resid;
   t.evict_ok = true;
   t.retain_ok = true;
   budget_setup(&t, &completed);
   t.completed = completed;
   out = (struct pan_wddm_resid_out){0};
   pan_wddm_resid_trim(&resid, 0x4u, 4 * MIB, 0, test_ops(&t), &out);
   check_u64("budget 4 MiB evicted count", out.evicted, 1);
   check_u64("budget 4 MiB evicted bytes", out.bytes, 8 * MIB);
   check_bool("budget 4 MiB evicted only A", t.evicted_n == 1 && t.evicted[0] == &bud_obj[0], true);

   /* 逐出失败的对象按未逐出算，字节数只计成功的 */
   memset(&t, 0, sizeof(t));
   t.r = &resid;
   t.evict_ok = false;
   t.retain_ok = true;
   budget_setup(&t, &completed);
   t.completed = completed;
   out = (struct pan_wddm_resid_out){0};
   pan_wddm_resid_trim(&resid, 0x4u, 4 * MIB, 0, test_ops(&t), &out);
   check_u64("budget all failed -> 0 evicted", out.evicted, 0);
   check_u64("budget all failed -> 0 bytes", out.bytes, 0);
}

/* ---- 5. 周期修剪管理器：RestartPeriodicTrim 只加序号 ---- */

static void
test_periodic_manager(void)
{
   struct test_ctx t;
   struct pan_wddm_resid_out out = {0};

   memset(&t, 0, sizeof(t));
   t.r = &resid;
   t.evict_ok = true;
   t.retain_ok = true;
   t.completed = 10;

   reset_manager();
   pan_wddm_resid_register(&resid, &entry_x, &obj_x, 0x100, 8 * MIB, 0, true,
                           false);
   entry_x.ref_point = 9;
   entry_x.ref_ms = 0;
   entry_x.ref_trim = 1;
   entry_x.vm = (const void *)0x1;   /* 假 VM：已完成值走假回调 */
   resid.trim_gen = 3;

   pan_wddm_resid_trim(&resid, 0x1u, 0, 0, test_ops(&t), &out);
   check_u64("PeriodicTrim evicted once", out.evicted, 1);
   check_u64("PeriodicTrim advanced the generation", resid.trim_gen, 4);
   check_u64("PeriodicTrim refreshed the completed point", resid.last_trim_completed, 10);

   /* RestartPeriodicTrim：不逐出，序号加一 */
   t.evicted_n = 0;
   out = (struct pan_wddm_resid_out){0};
   pan_wddm_resid_trim(&resid, 0x2u, 0, 0, test_ops(&t), &out);
   check_u64("RestartPeriodicTrim evicted nothing", out.evicted, 0);
   check_u64("RestartPeriodicTrim advanced the generation", resid.trim_gen, 5);

   /* 引用序号刚更新过的对象在下一个周期不逐出，隔一个周期才逐出 */
   reset_manager();
   t.evicted_n = 0;
   out = (struct pan_wddm_resid_out){0};
   pan_wddm_resid_register(&resid, &entry_x, &obj_x, 0x100, 8 * MIB, 0, true,
                           false);
   entry_x.ref_point = 9;
   entry_x.ref_ms = 0;
   entry_x.ref_trim = 2;   /* 上一个周期引用过 */
   entry_x.vm = (const void *)0x1;
   resid.trim_gen = 2;
   pan_wddm_resid_trim(&resid, 0x1u, 0, 0, test_ops(&t), &out);   /* gen 3 */
   check_u64("referenced in the previous period -> kept", out.evicted, 0);
   out = (struct pan_wddm_resid_out){0};
   pan_wddm_resid_trim(&resid, 0x1u, 0, 0, test_ops(&t), &out);   /* gen 4 */
   check_u64("referenced two periods ago -> evicted", out.evicted, 1);
}

/* ---- 6. 视频钉住 ---- */

static void
test_pinned(void)
{
   struct test_ctx t;
   const struct pan_wddm_resid_ops *ops;
   struct pan_wddm_resid_out out = {0};

   memset(&t, 0, sizeof(t));
   t.r = &resid;
   t.evict_ok = true;
   t.resident_ok = true;
   t.retain_ok = true;
   t.resident_fence = 7;
   t.completed = 10;
   ops = test_ops(&t);

   reset_manager();
   pan_wddm_resid_note_budget(&resid, 256 * MIB, 256 * MIB, 0);   /* grace 1000 */
   pan_wddm_resid_register(&resid, &entry_x, &obj_x, 0x100, 8 * MIB, 0, true,
                           false);
   entry_x.ref_point = 5;
   entry_x.ref_ms = 100;
   entry_x.ref_trim = 1;
   entry_x.vm = (const void *)0x1;
   resid.trim_gen = 3;

   check_bool("pin X", pan_wddm_resid_pin_key(&resid, 0x100, ops, &out), true);
   check_u64("pin count", entry_x.pins, 1);

   pan_wddm_resid_age(&resid, 5000, ops, &out);
   check_u64("pinned X survives aging", out.evicted, 0);

   out = (struct pan_wddm_resid_out){0};
   pan_wddm_resid_trim(&resid, 0x1u, 0, 0, ops, &out);
   check_u64("pinned X survives PeriodicTrim", out.evicted, 0);

   out = (struct pan_wddm_resid_out){0};
   pan_wddm_resid_trim(&resid, 0x4u, 64 * MIB, 0, ops, &out);
   check_u64("pinned X survives TrimToBudget", out.evicted, 0);

   check_bool("unpin X", pan_wddm_resid_unpin_key(&resid, 0x100), true);
   check_u64("pin count after unpin", entry_x.pins, 0);
   out = (struct pan_wddm_resid_out){0};
   pan_wddm_resid_age(&resid, 5000, ops, &out);
   check_u64("unpinned X is evicted by aging", out.evicted, 1);

   /* 钉住一个不在驻留名单上的对象：先重新驻留，把分页栅栏值交给调用方 */
   reset_manager();
   t.evicted_n = 0;
   t.resident_n = 0;
   t.paging_point = 0;
   pan_wddm_resid_register(&resid, &entry_x, &obj_x, 0x100, 8 * MIB, 0, false,
                           false);
   out = (struct pan_wddm_resid_out){0};
   check_bool("pin an evicted X re-residents",
              pan_wddm_resid_pin_key(&resid, 0x100, ops, &out), true);
   check_u64("pin re-resident once", t.resident_n, 1);
   check_u64("pin re-resident paging point 7", t.paging_point, 7);
   check_u64("pinned X is resident again", entry_x.resident ? 1 : 0, 1);
   check_u64("pin count after re-resident", entry_x.pins, 1);

   /* 不受管的 key：钉住回 true（没有要钉的），解除回 false */
   check_bool("pin unknown key is a no-op", pan_wddm_resid_pin_key(&resid, 0x999, ops, &out), true);
   check_bool("unpin unknown key", pan_wddm_resid_unpin_key(&resid, 0x999), false);
}

/* ---- 7. 状态迁移、锁外回调、本批信号点、对象生命周期 ---- */

static void
test_evict_protocol(void)
{
   struct test_ctx t;
   const struct pan_wddm_resid_ops *ops;
   struct pan_wddm_resid_out out = {0};

   memset(&t, 0, sizeof(t));
   t.r = &resid;
   t.evict_ok = true;
   t.resident_ok = true;
   t.retain_ok = true;
   t.completed = 10;
   ops = test_ops(&t);

   reset_manager();
   pan_wddm_resid_note_budget(&resid, 256 * MIB, 256 * MIB, 0);
   pan_wddm_resid_register(&resid, &entry_x, &obj_x, 0x100, 8 * MIB, 0, true,
                           false);
   entry_x.ref_point = 1;
   entry_x.ref_ms = 0;
   entry_x.vm = (const void *)0x1;
   t.watch = &entry_x;

   out = (struct pan_wddm_resid_out){0};
   pan_wddm_resid_age(&resid, 5000, ops, &out);

   /* 逐出回调看到的状态：evicting 已置、resident 还是真（结果还没落实） */
   check_bool("Evict saw evicting and resident", t.evict_state_ok, true);
   /* 回调里读统计能拿到锁：状态锁不在回调期间被持有 */
   check_bool("Evict ran outside the state lock", t.callback_checked, true);
   check_u64("Evict retained and released once", t.retain_n, 1);
   check_u64("Evict released the object once", t.release_n, 1);
   check_u64("X is not resident after Evict", entry_x.resident ? 1 : 0, 0);
   check_bool("X left evicting", entry_x.evicting, false);
   check_u64("age counted the eviction", out.evicted, 1);

   /* 记引用不在状态锁内，也不调内核；重新驻留由 resolve 在锁外落实 */
   reset_manager();
   t.resident_n = 0;
   t.retain_n = 0;
   t.release_n = 0;
   t.callback_checked = false;
   t.watch = &entry_x;
   pan_wddm_resid_register(&resid, &entry_x, &obj_x, 0x100, 8 * MIB, 0, false,
                           false);
   out = (struct pan_wddm_resid_out){0};
   check_bool("touch marks resident_pending without a kernel call",
              pan_wddm_resid_touch(&resid, &entry_x, (const void *)0x1, 7, 1000),
              true);
   check_bool("touch ran no MakeResident callback", t.callback_checked, false);
   check_bool("touch marked X resident_pending", entry_x.resident_pending, true);
   check_bool("resolve re-residents outside the state lock",
              pan_wddm_resid_resolve(&resid, &entry_x, ops, &out), true);
   check_bool("MakeResident ran outside the state lock", t.callback_checked, true);
   check_u64("MakeResident retained and released once", t.retain_n, 1);
   check_u64("MakeResident released the object once", t.release_n, 1);
   check_bool("X is resident", entry_x.resident, true);
   check_u64("X reference point is the batch signal point 7", entry_x.ref_point, 7);

   /* retain 失败（对象正在销毁）：管理器跳过它，不调内核回调 */
   reset_manager();
   t.retain_ok = false;
   t.evicted_n = 0;
   pan_wddm_resid_note_budget(&resid, 256 * MIB, 256 * MIB, 0);
   pan_wddm_resid_register(&resid, &entry_x, &obj_x, 0x100, 8 * MIB, 0, true,
                           false);
   entry_x.ref_point = 1;
   entry_x.ref_ms = 0;
   entry_x.vm = (const void *)0x1;
   out = (struct pan_wddm_resid_out){0};
   pan_wddm_resid_age(&resid, 5000, ops, &out);
   check_bool("dying object is not evicted", entry_x.resident, true);
   check_u64("dying object is not counted", out.evicted, 0);
   /* 把它当作已逐出，再试一次引用：retain 失败时 resolve 让批次失败 */
   entry_x.resident = false;
   check_bool("resolve on a dying object fails the batch",
              pan_wddm_resid_resolve(&resid, &entry_x, ops, &out), false);
   t.retain_ok = true;
}

/* 本批的实际信号点：完成值小于信号点时该对象不准逐出 */
static void
test_signal_point_guard(void)
{
   struct test_ctx t;
   const struct pan_wddm_resid_ops *ops;
   struct pan_wddm_resid_out out = {0};

   memset(&t, 0, sizeof(t));
   t.r = &resid;
   t.evict_ok = true;
   t.retain_ok = true;
   ops = test_ops(&t);

   reset_manager();
   pan_wddm_resid_note_budget(&resid, 256 * MIB, 256 * MIB, 0);
   pan_wddm_resid_register(&resid, &entry_x, &obj_x, 0x100, 8 * MIB, 0, true,
                           false);
   entry_x.ref_ms = 0;
   entry_x.vm = (const void *)0x1;

   check_bool("touch X at signal point 7",
              pan_wddm_resid_touch(&resid, &entry_x, (const void *)0x1, 7, 1000),
              true);
   check_u64("X reference point is 7", entry_x.ref_point, 7);

   /* 完成值只到 6：本批还在 GPU 上，不准逐出 */
   t.completed = 6;
   out = (struct pan_wddm_resid_out){0};
   pan_wddm_resid_age(&resid, 5000, ops, &out);
   check_u64("completed 6 < signal point 7 -> no eviction", out.evicted, 0);
   check_bool("X stays resident", entry_x.resident, true);

   /* 完成值到 7：可以逐出 */
   t.completed = 7;
   out = (struct pan_wddm_resid_out){0};
   pan_wddm_resid_age(&resid, 5000, ops, &out);
   check_u64("completed 7 >= signal point 7 -> eviction", out.evicted, 1);
}

/* 钉住与重新驻留的结果在同一个临界区落实：回调期间 resident 仍为假、pins 仍为
 * 0；返回后两者同时到位，不存在"已钉住、分配却已被逐出"的中间状态。 */
static void
test_pin_resident_atomic(void)
{
   struct test_ctx t;
   const struct pan_wddm_resid_ops *ops;
   struct pan_wddm_resid_out out = {0};

   memset(&t, 0, sizeof(t));
   t.r = &resid;
   t.evict_ok = true;
   t.resident_ok = true;
   t.retain_ok = true;
   t.resident_fence = 7;
   ops = test_ops(&t);

   reset_manager();
   pan_wddm_resid_register(&resid, &entry_x, &obj_x, 0x100, 8 * MIB, 0, false,
                           false);
   t.watch = &entry_x;

   check_bool("pin an evicted X re-residents",
              pan_wddm_resid_pin_key(&resid, 0x100, ops, &out), true);
   check_bool("MakeResident saw resident=false and pins=0", t.resident_state_ok,
              true);
   check_u64("pin count and resident settle together",
              entry_x.pins == 1 && entry_x.resident, 1);
   check_bool("pin pending cleared", entry_x.pin_pending, false);
}

/* 全部候选逐出失败时只走一轮就返回：每轮选一批（最多 16 个）后没有任何成功，
 * 再选还是同一批对象，所以必须停，不能每轮重复 16 次内核调用。 */
static struct pan_wddm_resid_entry many[17];
static int many_obj[17];

static void
test_evict_all_fail(void)
{
   struct test_ctx t;
   const struct pan_wddm_resid_ops *ops;
   struct pan_wddm_resid_out out = {0};

   memset(&t, 0, sizeof(t));
   t.r = &resid;
   t.evict_ok = false;
   t.retain_ok = true;
   t.completed = 10;
   ops = test_ops(&t);

   reset_manager();
   pan_wddm_resid_note_budget(&resid, 256 * MIB, 256 * MIB, 0);   /* grace 1000 */
   for (unsigned i = 0; i < 17; i++) {
      memset(&many[i], 0, sizeof(many[i]));
      pan_wddm_resid_register(&resid, &many[i], &many_obj[i], 0x200 + i,
                              4 * MIB, 0, true, false);
      many[i].ref_point = 1;
      many[i].ref_ms = 0;
      many[i].vm = (const void *)0x1;
   }

   pan_wddm_resid_age(&resid, 5000, ops, &out);
   check_u64("all-fail age calls Evict once per candidate in one round",
             t.evict_calls, 16);
   check_u64("all-fail age evicted nothing", out.evicted, 0);
   check_u64("all-fail age counted one round of failures", out.failed, 16);
   check_u64("all-fail objects stay resident", many[0].resident ? 1 : 0, 1);
   check_bool("all-fail objects left evicting", many[0].evicting, false);
}

/* 钉住一个正在逐出的对象：钉住等待这次驻留动作，计数与结果在同一临界区落实；
 * 之后 pins 非 0，任何修剪都不会再选中它。 */
static void
test_pin_during_evict(void)
{
   struct test_ctx t;
   const struct pan_wddm_resid_ops *ops;
   struct pan_wddm_resid_out out = {0};

   memset(&t, 0, sizeof(t));
   t.r = &resid;
   t.evict_ok = true;
   t.resident_ok = true;
   t.retain_ok = true;
   t.resident_fence = 7;
   ops = test_ops(&t);

   reset_manager();
   pan_wddm_resid_register(&resid, &entry_x, &obj_x, 0x100, 8 * MIB, 0, true,
                           false);
   entry_x.evicting = true;   /* 模拟已被选中、内核调用在锁外进行 */

   check_bool("pin during eviction succeeds",
              pan_wddm_resid_pin_key(&resid, 0x100, ops, &out), true);
   check_u64("pin during eviction marks pin_pending then settles",
              entry_x.pins == 1 && !entry_x.pin_pending, 1);
   check_bool("pinned object stays resident", entry_x.resident, true);
   check_bool("pinned object is not evictable", pan_wddm_resid_evictable(&entry_x),
              false);
   check_u64("pin during eviction called no MakeResident", t.resident_n, 0);

   entry_x.evicting = false;
   check_bool("pins still block eviction after the action settles",
              pan_wddm_resid_evictable(&entry_x), false);
   check_bool("unpin X", pan_wddm_resid_unpin_key(&resid, 0x100), true);
   check_bool("X is evictable after unpin", pan_wddm_resid_evictable(&entry_x),
              true);
}

/* ---- 8. 只能放在扫描段的对象：宽限期固定 1000 ms，不看压力 ---- */

static struct pan_wddm_resid_entry
scanout_entry_of(uint64_t point, uint64_t ms, uint32_t pins, bool resident)
{
   struct pan_wddm_resid_entry e = aged_entry(point, ms, pins, resident);

   e.scanout_only = true;
   return e;
}

static void
test_scanout_grace(void)
{
   const uint64_t mb = MIB;
   struct pan_wddm_resid_entry e;

   /* 预算未知（查询失败，budget=0）与压力 0.5 都固定取 1000 ms */
   e = scanout_entry_of(10, 0, 0, true);
   check_u64("scanout grace budget=0 (query failed)",
             pan_wddm_resid_entry_grace_ms(&e, 256 * mb, 0), 1000);
   e = scanout_entry_of(10, 0, 0, true);
   check_u64("scanout grace usage=128 (p=0.5)",
             pan_wddm_resid_entry_grace_ms(&e, 128 * mb, 256 * mb), 1000);
   /* 普通受管对象仍按压力规则：压力 0.5 不逐出（无限） */
   e = aged_entry(10, 0, 0, true);
   check_u64("normal grace usage=128 (p=0.5) stays infinite",
             pan_wddm_resid_entry_grace_ms(&e, 128 * mb, 256 * mb), INF);

   /* 注册时按传入的判定记 scanout_only：真、假各一次，字段与传入相同 */
   reset_manager();
   pan_wddm_resid_register(&resid, &entry_x, &obj_x, 0x100, 8 * MIB, 0, true,
                           true);
   check_bool("register keeps scanout_only=true", entry_x.scanout_only, true);
   pan_wddm_resid_unregister(&resid, &entry_x);
   pan_wddm_resid_register(&resid, &entry_x, &obj_x, 0x100, 8 * MIB, 0, true,
                           false);
   check_bool("register keeps scanout_only=false", entry_x.scanout_only, false);
   pan_wddm_resid_unregister(&resid, &entry_x);
}

/* 老化逐出对只能放在扫描段的对象：预算未知也按固定宽限期逐出；恰好到宽限期、
 * GPU 未完成、被钉住的都不逐出；逐出的按固定宽限期单独计数。 */
/* 老化扫描的时刻早于最近引用：只能放在扫描段的对象（固定宽限期 1000 ms）引用点
 * 已完成、最近引用在 5003 ms，扫描按 5000 ms 进行（取时刻之后别的线程记了引用）。
 * 距今按 0 算，不逐出；不按无符号减法回绕成"早已过了宽限期"。 */
static void
test_age_ref_after_now(void)
{
   struct test_ctx t;
   const struct pan_wddm_resid_ops *ops;
   struct pan_wddm_resid_out out = {0};

   memset(&t, 0, sizeof(t));
   t.r = &resid;
   t.evict_ok = true;
   t.retain_ok = true;
   t.completed = 10;
   ops = test_ops(&t);

   reset_manager();
   pan_wddm_resid_note_budget(&resid, 256 * MIB, 256 * MIB, 0);   /* grace 1000 */
   pan_wddm_resid_register(&resid, &entry_x, &obj_x, 0x100, 8 * MIB, 0, true,
                           true);
   entry_x.ref_point = 5;
   entry_x.ref_ms = 5003;
   entry_x.vm = (const void *)0x1;

   pan_wddm_resid_age(&resid, 5000, ops, &out);
   check_u64("reference after the scan time is not aged out", out.evicted, 0);
   check_bool("reference after the scan time stays resident", entry_x.resident,
              true);
   check_u64("reference after the scan time: no Evict", t.evicted_n, 0);
}

static void
test_scanout_age(void)
{
   struct test_ctx t;
   const struct pan_wddm_resid_ops *ops;
   struct pan_wddm_resid_out out = {0};
   struct pan_wddm_resid_stats st;

   memset(&t, 0, sizeof(t));
   t.r = &resid;
   t.evict_ok = true;
   t.retain_ok = true;
   t.completed = 10;
   ops = test_ops(&t);

   /* 引用点 10、时刻 0，已完成点 10：恰好宽限期不逐出，超过 1 ms 逐出 */
   reset_manager();
   pan_wddm_resid_note_budget(&resid, 0, 0, 0);   /* 预算未知 */
   pan_wddm_resid_register(&resid, &entry_x, &obj_x, 0x100, 8 * MIB, 0, true,
                           true);
   entry_x.ref_point = 10;
   entry_x.ref_ms = 0;
   entry_x.vm = (const void *)0x1;

   pan_wddm_resid_age(&resid, 1000, ops, &out);
   check_u64("scanout at exactly the grace period is kept", out.evicted, 0);
   check_bool("scanout at exactly the grace period stays resident",
              entry_x.resident, true);

   out = (struct pan_wddm_resid_out){0};
   pan_wddm_resid_age(&resid, 1001, ops, &out);
   check_u64("scanout past the fixed grace is evicted", out.evicted, 1);
   check_bool("Evict received the scanout X",
              t.evicted_n == 1 && t.evicted[0] == &obj_x, true);
   pan_wddm_resid_stats_get(&resid, &st);
   check_u64("fixed-grace aging counted", st.aged_fixed_evicted, 1);
   check_u64("fixed-grace aging bytes", st.aged_fixed_bytes, 8 * MIB);
   check_u64("fixed-grace aging counted in the aging total", st.aged_evicted, 1);

   /* 引用点 11（GPU 未完成）：不逐出 */
   reset_manager();
   pan_wddm_resid_register(&resid, &entry_x, &obj_x, 0x100, 8 * MIB, 0, true,
                           true);
   entry_x.ref_point = 11;
   entry_x.ref_ms = 0;
   entry_x.vm = (const void *)0x1;
   out = (struct pan_wddm_resid_out){0};
   pan_wddm_resid_age(&resid, 5000, ops, &out);
   check_u64("scanout with an unfinished point is kept", out.evicted, 0);
   check_bool("scanout with an unfinished point stays resident",
              entry_x.resident, true);

   /* 被钉住：不逐出 */
   reset_manager();
   pan_wddm_resid_register(&resid, &entry_x, &obj_x, 0x100, 8 * MIB, 0, true,
                           true);
   entry_x.ref_point = 10;
   entry_x.ref_ms = 0;
   entry_x.pins = 1;
   entry_x.vm = (const void *)0x1;
   out = (struct pan_wddm_resid_out){0};
   pan_wddm_resid_age(&resid, 5000, ops, &out);
   check_u64("pinned scanout is kept", out.evicted, 0);
   check_bool("pinned scanout stays resident", entry_x.resident, true);
}

/* 混合名单：最旧一端是宽限期无限的普通对象时，它还在宽限期内不让后面的停，
 * 排在它后面的扫描段对象照样按固定宽限期逐出。 */
static void
test_scanout_behind_normal(void)
{
   struct test_ctx t;
   const struct pan_wddm_resid_ops *ops;
   struct pan_wddm_resid_out out = {0};
   static struct pan_wddm_resid_entry e_norm, e_scan;
   static int norm_obj, scan_obj;

   memset(&t, 0, sizeof(t));
   t.r = &resid;
   t.evict_ok = true;
   t.retain_ok = true;
   t.completed = 10;
   ops = test_ops(&t);

   /* 预算未知：普通对象宽限期无限，扫描段对象固定 1000 ms */
   reset_manager();
   pan_wddm_resid_note_budget(&resid, 0, 0, 0);
   pan_wddm_resid_register(&resid, &e_norm, &norm_obj, 0x400, 4 * MIB, 0, true,
                           false);
   pan_wddm_resid_register(&resid, &e_scan, &scan_obj, 0x401, 8 * MIB, 0, true,
                           true);
   e_norm.ref_point = 10;
   e_norm.ref_ms = 0;
   e_norm.vm = (const void *)0x1;
   e_scan.ref_point = 10;
   e_scan.ref_ms = 3999;
   e_scan.vm = (const void *)0x1;

   pan_wddm_resid_age(&resid, 5000, ops, &out);
   check_u64("only the scanout object is evicted", out.evicted, 1);
   check_bool("the scanout object was evicted",
              t.evicted_n == 1 && t.evicted[0] == &scan_obj, true);
   check_bool("the normal object within its infinite grace stays resident",
              e_norm.resident, true);
}

/* 两次周期修剪各逐出 3 个与 2 个：汇总的周期修剪逐出数按逐次结果累加 */
static void
test_periodic_evicted_summary(void)
{
   struct test_ctx t;
   struct pan_wddm_resid_out out = {0};
   struct pan_wddm_resid_stats st;
   static struct pan_wddm_resid_entry five[5];
   static int five_obj[5];

   memset(&t, 0, sizeof(t));
   t.r = &resid;
   t.evict_ok = true;
   t.retain_ok = true;
   t.completed = 10;

   reset_manager();
   for (unsigned i = 0; i < 5; i++) {
      memset(&five[i], 0, sizeof(five[i]));
      pan_wddm_resid_register(&resid, &five[i], &five_obj[i], 0x300 + i,
                              4 * MIB, 0, true, false);
      five[i].ref_point = 9;
      five[i].ref_ms = 0;
      five[i].vm = (const void *)0x1;
      /* 前三个的最近引用早于上一个周期（要逐出），后两个刚在上一个周期引用 */
      five[i].ref_trim = i < 3 ? 0 : 2;
   }
   resid.trim_gen = 2;

   pan_wddm_resid_trim(&resid, 0x1u, 0, 0, test_ops(&t), &out);   /* 序号到 3 */
   check_u64("first periodic trim evicted three", out.evicted, 3);
   out = (struct pan_wddm_resid_out){0};
   pan_wddm_resid_trim(&resid, 0x1u, 0, 0, test_ops(&t), &out);   /* 序号到 4 */
   check_u64("second periodic trim evicted two", out.evicted, 2);
   pan_wddm_resid_stats_get(&resid, &st);
   check_u64("summary periodic evictions accumulate", st.periodic_evicted, 5);
}

/* 汇总行的写条件：受管对象数峰值大于 0 一律写，与有没有逐出或修剪无关 */
static void
test_summary_condition(void)
{
   struct pan_wddm_resid_stats st = {0};

   st.managed_peak = 1;
   check_bool("summary written for a device with managed objects only",
              pan_wddm_resid_stats_should_log_summary(&st), true);
   st = (struct pan_wddm_resid_stats){0};
   check_bool("no summary for a device without managed objects",
              pan_wddm_resid_stats_should_log_summary(&st), false);
}

/* 开发板实测的本地预算与零用量，以及按预算 0.8 构造的非零用量，按 64 位原值
 * 进入缓存与现有压力公式。 */
static void
test_board_budget(void)
{
   const uint64_t budget = 5565833319ull;
   char pressure[32];

   reset_manager();
   pan_wddm_resid_note_budget(&resid, budget, 0, 1000);
   check_u64("board local budget is stored without truncation", resid.budget,
             budget);
   check_u64("board local zero usage is stored", resid.usage, 0);
   snprintf(pressure, sizeof(pressure), "%.6f",
            pan_wddm_resid_pressure(resid.usage, resid.budget));
   check_bool("board zero-usage pressure is 0.000000",
              strcmp(pressure, "0.000000") == 0, true);
   check_u64("board zero-usage grace stays infinite",
             pan_wddm_resid_grace_ms(resid.usage, resid.budget), INF);

   pan_wddm_resid_note_budget(&resid, budget, 4452666655ull, 2000);
   check_u64("0.8-pressure budget remains 64-bit", resid.budget, budget);
   check_u64("0.8-pressure usage is stored without truncation", resid.usage,
             4452666655ull);
   snprintf(pressure, sizeof(pressure), "%.6f",
            pan_wddm_resid_pressure(resid.usage, resid.budget));
   check_bool("constructed local pressure is 0.800000",
              strcmp(pressure, "0.800000") == 0, true);
   check_u64("0.8-pressure sample uses the existing grace table",
             pan_wddm_resid_grace_ms(resid.usage, resid.budget), 40333);
}

int
main(void)
{
   test_grace();
   test_aged();
   test_periodic();
   test_scenario();
   test_budget();
   test_periodic_manager();
   test_pinned();
   test_evict_protocol();
   test_signal_point_guard();
   test_pin_resident_atomic();
   test_evict_all_fail();
   test_pin_during_evict();
   test_scanout_grace();
   test_scanout_age();
   test_age_ref_after_now();
   test_scanout_behind_normal();
   test_periodic_evicted_summary();
   test_summary_condition();
   test_board_budget();

   printf("pan_wddm_kmod_resid: %u checks, %u failed\n", checks, failed);
   printf("pan_wddm_kmod_resid: %s (%u checks failed)\n",
          failed ? "FAIL" : "PASS", failed);
   return failed ? 1 : 0;
}
