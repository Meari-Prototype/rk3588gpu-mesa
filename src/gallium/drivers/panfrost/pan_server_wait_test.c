/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 上下文的服务器等待表（pan_server_wait.h）的主机单测。
 *
 * 判定是 pan_server_wait.h 的纯函数，pan_fence.c 的 panfrost_server_wait_record 与
 * pan_resource.c 的 panfrost_ptr_map 映射入口用同一份。开发板实测（extsema 那一遍的
 * 故障）：CL 等过 4（读数 4）之后等 5 排进 GPU，同一队列的 clEnqueueFillBuffer 由
 * CPU 写缓冲（映射用法 PIPE_MAP_WRITE | PIPE_MAP_DISCARD_WHOLE_RESOURCE），事件的
 * 栅栏早已到点，作业在 D3D11 信号 5 之前 300 ms 就报完成——映射不等排进 GPU 的等待。
 * fence_server_sync 排进 GPU 的等待点（4 与 5）是开发板日志里的取值；同步对象的本地
 * 句柄没有随日志取回，各组用互不相同的假句柄，只当表的键用。
 *
 * 每组一个新表；refs 与表平行，release 记下放掉的引用，核对压缩与清表不丢、
 * 不多放。表满之后的一轮（test_full_action、test_full_after_prune）另测：只在到点
 * 时移出项，放弃本次一项时不清表。
 * 文档：CMP-FEAT-EXTM
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <assert.h>
#include <stdio.h>

#include "pipe/p_defines.h"
#include "pan_server_wait.h"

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

/* ---- 假的快照与引用 ---- */

struct fence {
   uint32_t handle;
   uint64_t value;
};

static void *released[2 * PAN_SERVER_WAIT_CAPACITY];
static uint32_t released_count;

static void
release_ref(void *data, void *ref)
{
   (void)data;
   released[released_count++] = ref;
}

static void
released_reset(void)
{
   released_count = 0;
}

/* 按表的下标读各项当前值（pan_resource.c 的映射入口同一步） */
static void
read_current(const struct pan_server_wait_table *t, void **refs,
             uint64_t *current)
{
   for (uint32_t i = 0; i < t->count; i++) {
      const struct fence *f = refs[i];

      current[i] = f->value;
   }
}

static bool
map_must_wait(const struct pan_server_wait_table *t, unsigned usage)
{
   return pan_server_wait_map_must_wait(t,
                                        (usage & PIPE_MAP_UNSYNCHRONIZED) != 0);
}

static uint32_t
prune(struct pan_server_wait_table *t, void **refs, bool *saturated)
{
   uint64_t current[PAN_SERVER_WAIT_CAPACITY];

   read_current(t, refs, current);
   return pan_server_wait_prune(t, current, saturated, refs, release_ref,
                                NULL);
}

/* ---- 用例 ---- */

/* 开发板实测序列：等 4 已到点 → 清空；等 5 排进 GPU、读数 4 → 映射要等；
 * 读数 5 → 不等、表空 */
static void
test_board_sequence(void)
{
   struct fence f = { .handle = 0x21, .value = 4 };
   struct pan_server_wait_table t = {0};
   void *refs[PAN_SERVER_WAIT_CAPACITY] = {0};
   bool saturated = false;
   const unsigned fill_usage = PIPE_MAP_WRITE | PIPE_MAP_DISCARD_WHOLE_RESOURCE;

   /* CPU 填充之前的 GPU 等待已到点：读数 4，去掉已到点后表空，映射不等 */
   CHECK(pan_server_wait_add(&t, f.handle, 4) == PAN_SERVER_WAIT_ADDED,
         "add point 4");
   refs[t.count - 1] = &f;
   CHECK(prune(&t, refs, &saturated) == 1, "point 4 arrived at value 4");
   CHECK(t.count == 0, "table empty after prune, got %u", t.count);
   CHECK(!saturated, "no saturation");
   CHECK(released_count == 1 && released[0] == &f, "dropped ref released");
   CHECK(!map_must_wait(&t, fill_usage),
         "map with PIPE_MAP_WRITE|DISCARD_WHOLE_RESOURCE must not wait");

   /* 等 5 排进 GPU（fence_server_sync），读数还是 4：映射要等（开发板实测的
    * 故障就在这一步：改前 CPU 填充不等它） */
   released_reset();
   CHECK(pan_server_wait_add(&t, f.handle, 5) == PAN_SERVER_WAIT_ADDED,
         "add point 5");
   refs[t.count - 1] = &f;
   CHECK(t.count == 1 && t.entries[0].point == 5, "entry (5)");
   CHECK(map_must_wait(&t, fill_usage),
         "map must wait for the queued point 5");
   CHECK(pan_server_wait_map_would_block(&t),
         "DONTBLOCK map would block");

   /* D3D11 信号 5 之后：不等、表空 */
   f.value = 5;
   CHECK(prune(&t, refs, &saturated) == 1, "point 5 arrived at value 5");
   CHECK(t.count == 0, "table empty, got %u", t.count);
   CHECK(!saturated, "no saturation");
   CHECK(!map_must_wait(&t, fill_usage), "map must not wait");
}

/* 同一栅栏先加 5 再加 3：表里一项，点 5，不加引用 */
static void
test_same_fence_keeps_max(void)
{
   released_reset();
   struct fence f = { .handle = 0x22, .value = 0 };
   struct pan_server_wait_table t = {0};
   void *refs[PAN_SERVER_WAIT_CAPACITY] = {0};

   CHECK(pan_server_wait_add(&t, f.handle, 5) == PAN_SERVER_WAIT_ADDED,
         "first add");
   refs[t.count - 1] = &f;
   CHECK(pan_server_wait_add(&t, f.handle, 3) == PAN_SERVER_WAIT_UPDATED,
         "second add keeps the larger point");
   CHECK(t.count == 1, "one entry, got %u", t.count);
   CHECK(t.entries[0].point == 5, "point stays 5, got %llu",
         (unsigned long long)t.entries[0].point);
   CHECK(released_count == 0, "no refs released");
   CHECK(pan_server_wait_add(&t, f.handle, 5) == PAN_SERVER_WAIT_UPDATED,
         "equal point does not grow the table");
   CHECK(t.count == 1, "still one entry");
}

/* UNSYNCHRONIZED | WRITE、表里有未到点的项 → 不等 */
static void
test_unsynchronized(void)
{
   released_reset();
   struct fence f = { .handle = 0x23, .value = 4 };
   struct pan_server_wait_table t = {0};
   void *refs[PAN_SERVER_WAIT_CAPACITY] = {0};

   CHECK(pan_server_wait_add(&t, f.handle, 5) == PAN_SERVER_WAIT_ADDED,
         "add pending point 5");
   refs[t.count - 1] = &f;
   CHECK(!map_must_wait(&t, PIPE_MAP_UNSYNCHRONIZED | PIPE_MAP_WRITE),
         "UNSYNCHRONIZED map must not wait");
   CHECK(map_must_wait(&t, PIPE_MAP_WRITE),
         "same table without UNSYNCHRONIZED still waits");
}

/* DONTBLOCK | READ、有未到点的项 → 会阻塞；表空 → 不会 */
static void
test_dontblock(void)
{
   released_reset();
   struct fence f = { .handle = 0x24, .value = 4 };
   struct pan_server_wait_table t = {0};
   void *refs[PAN_SERVER_WAIT_CAPACITY] = {0};

   CHECK(pan_server_wait_add(&t, f.handle, 5) == PAN_SERVER_WAIT_ADDED,
         "add pending point 5");
   refs[t.count - 1] = &f;
   CHECK(pan_server_wait_map_would_block(&t),
         "DONTBLOCK|READ map would block with a pending point");
   CHECK(pan_server_wait_reset(&t, refs, release_ref, NULL) == 1,
         "reset drops the entry");
   CHECK(released_count == 1, "ref released on reset");
   CHECK(!pan_server_wait_map_would_block(&t),
         "empty table never blocks");
}

/* 读到 TDR 饱和值 UINT64_MAX：该项按已到点去掉，saturated 置真（映射入口交给
 * CPU 等待回 -ENODEV 的分支，按设备丢失失败返回，不再 CPU 等） */
static void
test_saturation(void)
{
   released_reset();
   struct fence sat = { .handle = 0x25, .value = UINT64_MAX };
   struct fence pend = { .handle = 0x26, .value = 4 };
   struct pan_server_wait_table t = {0};
   void *refs[PAN_SERVER_WAIT_CAPACITY] = {0};
   bool saturated = false;

   CHECK(pan_server_wait_add(&t, sat.handle, 5) == PAN_SERVER_WAIT_ADDED,
         "add point 5");
   refs[t.count - 1] = &sat;
   CHECK(prune(&t, refs, &saturated) == 1, "saturated entry dropped");
   CHECK(saturated, "saturation reported");
   CHECK(t.count == 0, "table empty, got %u", t.count);
   CHECK(released_count == 1 && released[0] == &sat, "dropped ref released");

   /* 饱和与未到点并存：saturated 照样置真，未到点留在表里 */
   released_reset();
   saturated = false;
   CHECK(pan_server_wait_add(&t, sat.handle, 5) == PAN_SERVER_WAIT_ADDED,
         "add saturated fence again");
   refs[t.count - 1] = &sat;
   CHECK(pan_server_wait_add(&t, pend.handle, 5) == PAN_SERVER_WAIT_ADDED,
         "add pending fence");
   refs[t.count - 1] = &pend;
   CHECK(prune(&t, refs, &saturated) == 1, "only the saturated entry drops");
   CHECK(saturated, "saturation reported with entries left");
   CHECK(t.count == 1 && t.entries[0].handle == pend.handle,
         "pending entry stays for the -ENODEV branch");
   CHECK(released_count == 1 && released[0] == &sat, "only sat released");
}

/* 表满：第 9 项回"满"，没有记下；已有句柄加大点不受满影响 */
static void
test_full(void)
{
   released_reset();
   struct fence f[PAN_SERVER_WAIT_CAPACITY + 1];

   struct pan_server_wait_table t = {0};
   void *refs[PAN_SERVER_WAIT_CAPACITY] = {0};

   for (uint32_t i = 0; i < PAN_SERVER_WAIT_CAPACITY; i++) {
      f[i] = (struct fence){ .handle = 0x30u + i, .value = 0 };
      CHECK(pan_server_wait_add(&t, f[i].handle, 5 + i) ==
               PAN_SERVER_WAIT_ADDED,
            "add %u of %u", i + 1, PAN_SERVER_WAIT_CAPACITY);
      refs[t.count - 1] = &f[i];
   }
   CHECK(t.count == PAN_SERVER_WAIT_CAPACITY, "table full, got %u", t.count);

   f[PAN_SERVER_WAIT_CAPACITY] =
      (struct fence){ .handle = 0x30u + PAN_SERVER_WAIT_CAPACITY, .value = 0 };
   CHECK(pan_server_wait_add(&t, f[PAN_SERVER_WAIT_CAPACITY].handle, 3) ==
            PAN_SERVER_WAIT_FULL,
         "the 9th add reports full");
   CHECK(t.count == PAN_SERVER_WAIT_CAPACITY, "still %u entries",
         PAN_SERVER_WAIT_CAPACITY);
   CHECK(pan_server_wait_add(&t, f[0].handle, 99) == PAN_SERVER_WAIT_UPDATED,
         "growing an existing point is not refused");
   CHECK(t.entries[0].point == 99, "point grew to 99");

   CHECK(pan_server_wait_reset(&t, refs, release_ref, NULL) ==
            PAN_SERVER_WAIT_CAPACITY,
         "reset releases every ref");
   CHECK(released_count == PAN_SERVER_WAIT_CAPACITY, "%u refs released",
         PAN_SERVER_WAIT_CAPACITY);
   for (uint32_t i = 0; i < PAN_SERVER_WAIT_CAPACITY; i++)
      CHECK(released[i] == &f[i], "ref %u released", i);
}

/* 压缩保序：已到点的项去掉之后，未到点的项与 refs 的次序不变 */
static void
test_prune_compaction(void)
{
   released_reset();
   struct fence a = { .handle = 0x40, .value = 4 };
   struct fence b = { .handle = 0x41, .value = 4 };
   struct fence c = { .handle = 0x42, .value = 4 };
   struct pan_server_wait_table t = {0};
   void *refs[PAN_SERVER_WAIT_CAPACITY] = {0};
   bool saturated = false;

   CHECK(pan_server_wait_add(&t, a.handle, 4) == PAN_SERVER_WAIT_ADDED,
         "add a");
   refs[t.count - 1] = &a;
   CHECK(pan_server_wait_add(&t, b.handle, 5) == PAN_SERVER_WAIT_ADDED,
         "add b");
   refs[t.count - 1] = &b;
   CHECK(pan_server_wait_add(&t, c.handle, 6) == PAN_SERVER_WAIT_ADDED,
         "add c");
   refs[t.count - 1] = &c;

   CHECK(prune(&t, refs, &saturated) == 1, "a arrived, b and c stay");
   CHECK(!saturated, "no saturation");
   CHECK(t.count == 2, "two entries, got %u", t.count);
   CHECK(t.entries[0].handle == b.handle && t.entries[1].handle == c.handle,
         "survivors keep their order");
   CHECK(refs[0] == &b && refs[1] == &c, "refs compacted the same way");
   CHECK(released_count == 1 && released[0] == &a, "only a released");
}

/* 表满之后的一轮判定（pan_server_wait.h 的 pan_server_wait_full_action），
 * panfrost_server_wait_record 用它。still_full 是移出已到点的项之后项数是否仍等于
 * 容量，waited 是本次是否已经等过一轮，wait_ret 是那一轮的等待返回值。
 * 改前不管到没到点、等没等到都清表再加，没到点的项被丢掉，映射入口不再等它们。 */
struct full_action_case {
   const char *what;
   bool still_full;
   bool saturated;
   int wait_ret;
   bool waited;
   enum pan_server_wait_full_action want;
};

static void
test_full_action(void)
{
   static const struct full_action_case cases[] = {
      { "a slot is free after pruning", false, false, 0, false,
        PAN_SERVER_WAIT_FULL_ADD },
      { "still full, no wait yet", true, false, 0, false,
        PAN_SERVER_WAIT_FULL_WAIT },
      { "waited, the wait returned 0 and a slot is free", false, false, 0, true,
        PAN_SERVER_WAIT_FULL_ADD },
      { "waited, still full, the wait timed out", true, false, -ETIMEDOUT, true,
        PAN_SERVER_WAIT_FULL_DROP_TIMEOUT },
      { "TDR saturation before waiting", true, true, 0, false,
        PAN_SERVER_WAIT_FULL_DROP_LOST },
      { "TDR saturation after waiting", true, true, 0, true,
        PAN_SERVER_WAIT_FULL_DROP_LOST },
      { "the wait reports the device lost", true, false, -ENODEV, true,
        PAN_SERVER_WAIT_FULL_DROP_LOST },
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const enum pan_server_wait_full_action got = pan_server_wait_full_action(
         cases[i].still_full, cases[i].saturated, cases[i].wait_ret,
         cases[i].waited);

      CHECK(got == cases[i].want,
            "%s: full %d saturated %d ret %d waited %d -> %d, want %d",
            cases[i].what, (int)cases[i].still_full, (int)cases[i].saturated,
            cases[i].wait_ret, (int)cases[i].waited, (int)got,
            (int)cases[i].want);
   }
}

/* 表满、其中 3 项已到点：移出之后空出位置，本次的点记得下。改前不清表、不看
 * 到没到点，7 个没到点的项一起被丢掉 */
static void
test_full_after_prune(void)
{
   released_reset();
   struct fence f[PAN_SERVER_WAIT_CAPACITY];
   struct fence fresh = { .handle = 0x58, .value = 0 };
   struct pan_server_wait_table t = {0};
   void *refs[PAN_SERVER_WAIT_CAPACITY] = {0};
   bool saturated = false;

   for (uint32_t i = 0; i < PAN_SERVER_WAIT_CAPACITY; i++) {
      f[i] = (struct fence){ .handle = 0x50u + i, .value = 4 };
      CHECK(pan_server_wait_add(&t, f[i].handle, 5) == PAN_SERVER_WAIT_ADDED,
            "add %u of %u", i + 1, PAN_SERVER_WAIT_CAPACITY);
      refs[t.count - 1] = &f[i];
   }
   CHECK(t.count == PAN_SERVER_WAIT_CAPACITY, "table full, got %u", t.count);
   CHECK(pan_server_wait_add(&t, fresh.handle, 7) == PAN_SERVER_WAIT_FULL,
         "the 9th add reports full");

   /* 第 0、3、7 项到点（点 5，读数 5），其余 5 项读数还是 4 */
   f[0].value = 5;
   f[3].value = 5;
   f[7].value = 5;
   CHECK(prune(&t, refs, &saturated) == 3, "three recorded points arrived");
   CHECK(t.count == PAN_SERVER_WAIT_CAPACITY - 3, "%u entries left, want %u",
         t.count, PAN_SERVER_WAIT_CAPACITY - 3);
   CHECK(!saturated, "no saturation");

   CHECK(pan_server_wait_full_action(t.count >= PAN_SERVER_WAIT_CAPACITY,
                                     saturated, 0, false) ==
            PAN_SERVER_WAIT_FULL_ADD,
         "a free slot must be used instead of waiting");
   CHECK(pan_server_wait_add(&t, fresh.handle, 7) == PAN_SERVER_WAIT_ADDED,
         "the new point fits after pruning");
   CHECK(t.count == PAN_SERVER_WAIT_CAPACITY - 2, "%u entries, want %u",
         t.count, PAN_SERVER_WAIT_CAPACITY - 2);
   CHECK(t.entries[t.count - 1].handle == fresh.handle &&
            t.entries[t.count - 1].point == 7,
         "the new point is in the last slot");

   /* 没到点的 5 项连同引用都还在 */
   static const uint32_t kept[] = { 1, 2, 4, 5, 6 };
   for (uint32_t i = 0; i < sizeof(kept) / sizeof(kept[0]); i++) {
      CHECK(t.entries[i].handle == f[kept[i]].handle, "survivor %u is 0x%x", i,
            (unsigned)f[kept[i]].handle);
      CHECK(refs[i] == &f[kept[i]], "survivor ref %u", i);
   }
   CHECK(released_count == 3, "%u refs released, want 3", released_count);
   CHECK(pan_server_wait_reset(&t, refs, release_ref, NULL) ==
            PAN_SERVER_WAIT_CAPACITY - 2,
         "reset releases the remaining points");
}

/* ---- 组失败收尾：先让排着的等待失效，再销毁组 ---------------------------
 *
 * 场景：应用排了一个永不置位的跨进程等待
 * （fence_server_sync，等点 5，对方进程再也不会信号），本上下文的作业被它扣住；
 * fence_server_signal 在 CPU 上等上下文点超时（PAN_SYNC_FALLBACK_WAIT_NS），按组级
 * 失败收尾（panfrost_context_fail_group）。收尾里销毁组（D3DKMTDestroyContext 里的
 * TERMINATE 要等这个上下文已交出的作业）之前，必须先把那个等待推到点：否则组里被它
 * 扣住的作业永远不完成。
 *
 * 这里把"排进组里的等待"做成一张小表：{句柄, 点, 当前值}。失效一轮之后断言每一
 * 项都已满足（当前值 >= 点），也就是收尾之后不留下永不满足的等待；推过的项按
 * (句柄, 点) 与推的顺序逐个核对，已到点的项不推。
 */
struct pushed_wait {
   uint32_t handle;
   uint64_t point;
   void *ref;
};

static struct pushed_wait pushes[PAN_SERVER_WAIT_CAPACITY];
static uint32_t push_count;

/* 假的 CPU 推点：记下推了哪一项，并把那一项的当前值推到点（排进组里的等待满足） */
static void
record_push(void *data, void *ref, uint32_t handle, uint64_t point)
{
   struct fence *f = ref;

   (void)data;
   assert(push_count < PAN_SERVER_WAIT_CAPACITY);
   pushes[push_count].handle = handle;
   pushes[push_count].point = point;
   pushes[push_count].ref = ref;
   push_count++;
   f->value = point;
}

static uint32_t
invalidate(struct pan_server_wait_table *t, void **refs)
{
   uint64_t current[PAN_SERVER_WAIT_CAPACITY];

   read_current(t, refs, current);
   return pan_server_wait_invalidate(t, current, refs, record_push,
                                     release_ref, NULL);
}

/* 一项永不置位的等待：收尾要推它到点，推完不留未满足的等待 */
static void
test_invalidate_unreached(void)
{
   struct fence f = { .handle = 0x51, .value = 4 };
   struct pan_server_wait_table t = {0};
   void *refs[PAN_SERVER_WAIT_CAPACITY] = {0};

   released_reset();
   push_count = 0;

   CHECK(pan_server_wait_add(&t, f.handle, 5) == PAN_SERVER_WAIT_ADDED,
         "the never-signalled wait is queued at point 5");
   refs[t.count - 1] = &f;

   /* 组要停下：先让没到点的等待失效 */
   CHECK(invalidate(&t, refs) == 1, "the unreached wait is invalidated");
   CHECK(push_count == 1, "%u pushes, want 1", push_count);
   CHECK(push_count == 1 && pushes[0].handle == f.handle &&
            pushes[0].point == 5 && pushes[0].ref == &f,
         "pushed hSyncObject=0x%x to point 5",
         push_count ? (unsigned)pushes[0].handle : 0u);
   /* 推过之后这一项已满足：收尾之后不留下永不满足的等待 */
   CHECK(f.value >= 5, "value %llu after invalidation, want >= 5",
         (unsigned long long)f.value);
   CHECK(t.count == 0, "table cleared, got %u", t.count);
   CHECK(released_count == 1 && released[0] == &f,
         "the context's ref is released once");
}

/* 已到点的项不推；多项时只推没到点的那几项，收尾后每项都满足 */
static void
test_invalidate_skips_reached(void)
{
   static const uint64_t points[] = { 5, 5, 9 };
   struct fence f[3] = {
      { .handle = 0x61, .value = 5 }, /* 已到点 */
      { .handle = 0x62, .value = 4 }, /* 没到点，要推 */
      { .handle = 0x63, .value = 9 }, /* 已到点 */
   };
   struct pan_server_wait_table t = {0};
   void *refs[PAN_SERVER_WAIT_CAPACITY] = {0};

   released_reset();
   push_count = 0;

   for (uint32_t i = 0; i < 3; i++) {
      CHECK(pan_server_wait_add(&t, f[i].handle, points[i]) ==
               PAN_SERVER_WAIT_ADDED,
            "queued wait %u", i);
      refs[t.count - 1] = &f[i];
   }

   CHECK(invalidate(&t, refs) == 1, "only the unreached wait is invalidated");
   CHECK(push_count == 1 && pushes[0].handle == 0x62 && pushes[0].point == 5,
         "pushed hSyncObject=0x62 to point 5");
   /* 收尾之后每一项都满足：没有永不满足的等待留下 */
   for (uint32_t i = 0; i < 3; i++) {
      CHECK(f[i].value >= points[i], "wait %u left unsatisfied (value %llu, point "
            "%llu)", i, (unsigned long long)f[i].value,
            (unsigned long long)points[i]);
   }
   CHECK(t.count == 0, "table cleared, got %u", t.count);
   CHECK(released_count == 3, "%u refs released, want 3", released_count);
}

/* 表空时什么都不推 */
static void
test_invalidate_empty(void)
{
   struct pan_server_wait_table t = {0};
   void *refs[PAN_SERVER_WAIT_CAPACITY] = {0};

   released_reset();
   push_count = 0;

   CHECK(invalidate(&t, refs) == 0, "an empty table pushes nothing");
   CHECK(push_count == 0, "%u pushes, want 0", push_count);
}

int
main(void)
{
   test_board_sequence();
   test_same_fence_keeps_max();
   test_unsynchronized();
   test_dontblock();
   test_saturation();
   test_full();
   test_prune_compaction();
   test_full_action();
   test_full_after_prune();
   test_invalidate_unreached();
   test_invalidate_skips_reached();
   test_invalidate_empty();

   if (failures) {
      printf("pan_server_wait: %d failure(s)\n", failures);
      return 1;
   }
   printf("pan_server_wait OK\n");
   return 0;
}
