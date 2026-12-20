/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 快照同步对象生存期（pan_fence_life.h）的主机单测。
 *
 * 判定是 pan_fence_life.h 的纯函数，pan_fence.c 的 panfrost_fence_reference、
 * panfrost_create_fence_win32 与上下文保留表用同一份。测试用一个小模型复写
 * pan_fence.c 的引用与销毁步骤，对象换成假的：
 *   - 假的内核同步对象表：记哪些本地句柄打开着、每个句柄上还排着几项 GPU 等待或信号。
 *     关一个仍排着操作的句柄记为一次违例，关一个没打开的句柄也记为违例。
 *   - 假的上下文：一条上下文栅栏与当前点；排进 GPU 的等待与信号在栅栏到达
 *     "排进时的点 + 1"时执行完。
 *   - rusticl 一侧的持有方式（mesa/pipe/screen.rs 的 create_fence_win32 与
 *     PipeFence）：调用方传入空指针、只持一个引用、放的时候只减一次。
 * 定义 PAN_FENCE_LIFE_TEST_PRE_FIX 时模型换成改前的写法：引用归零只放持有者、导入时
 * 先置 1 再经 reference 加一、饱和拒绝时直接 free、上下文不持引用。改前的写法在其中
 * 几组上违反条件，测试把它们逐条列出来。
 *
 * 输入：
 *   - 开发板实测的同步对象句柄 0x40001500（共享资源的同步对象）与 1911（导出被拒的
 *     那一个栅栏），句柄值只用于核对关的是哪一个。
 *   - 开发板实测的导入时栅栏值 0、TDR 饱和值 UINT64_MAX。
 *   - 开发板实测的上下文点 141、228、274（timeline_semaphore.device_host 那一轮）。
 * 文档：D3D-GAL-FLUSH
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "pan_fence_life.h"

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

#define TDR_VALUE UINT64_MAX

/* ---- 假的内核同步对象表 ---- */

#define MAX_HANDLES 16

static struct {
   uint32_t handle;
   bool open;
   unsigned pending;   /* 排着的 GPU 等待与信号 */
} kobj[MAX_HANDLES];
static unsigned kobj_count;
static unsigned destroy_violations;   /* 关了仍排着操作的句柄，或关了没打开的句柄 */
static unsigned opens, destroys;      /* 打开与关掉的总次数 */
static uint32_t next_handle;          /* 下一次打开回的句柄 */

static void
kmod_reset(uint32_t first_handle)
{
   kobj_count = 0;
   destroy_violations = 0;
   opens = 0;
   destroys = 0;
   next_handle = first_handle;
}

static uint32_t
kmod_open(void)
{
   const uint32_t h = next_handle++;

   opens++;
   for (unsigned i = 0; i < kobj_count; i++) {
      if (kobj[i].handle == h) {
         kobj[i].open = true;
         kobj[i].pending = 0;
         return h;
      }
   }
   if (kobj_count < MAX_HANDLES) {
      kobj[kobj_count].handle = h;
      kobj[kobj_count].open = true;
      kobj[kobj_count].pending = 0;
      kobj_count++;
   }
   return h;
}

static int
kmod_find(uint32_t h)
{
   for (unsigned i = 0; i < kobj_count; i++) {
      if (kobj[i].handle == h)
         return (int)i;
   }
   return -1;
}

static void
kmod_destroy(uint32_t h)
{
   const int i = kmod_find(h);

   if (i < 0 || !kobj[i].open || kobj[i].pending != 0) {
      destroy_violations++;
      return;
   }
   kobj[i].open = false;
   destroys++;
}

static unsigned
kmod_open_count(void)
{
   unsigned n = 0;

   for (unsigned i = 0; i < kobj_count; i++)
      n += kobj[i].open;
   return n;
}

static bool
kmod_is_open(uint32_t h)
{
   const int i = kmod_find(h);

   return i >= 0 && kobj[i].open;
}

/* ---- 快照模型（pan_fence.c 的步骤） ---- */

struct holder {
   int refs;
};

struct fence {
   int refs;
   struct holder *holder;
   bool owns_sync;
   uint32_t handle;
};

static unsigned fences_live;

static struct fence *
fence_alloc(void)
{
   struct fence *f = calloc(1, sizeof(*f));

   fences_live++;
   return f;
}

/* 引用归零时（panfrost_fence_reference 与饱和拒绝路径共用的那一段） */
static void
fence_last_ref(struct fence *f)
{
#ifdef PAN_FENCE_LIFE_TEST_PRE_FIX
   if (f->holder)
      f->holder->refs--;
#else
   switch (pan_fence_last_ref_action(f->holder != NULL, f->owns_sync, f->handle)) {
   case PAN_FENCE_LAST_REF_UNREF_HOLDER:
      f->holder->refs--;
      break;
   case PAN_FENCE_LAST_REF_DESTROY:
      kmod_destroy(f->handle);
      break;
   case PAN_FENCE_LAST_REF_NOTHING:
      break;
   }
#endif
   free(f);
   fences_live--;
}

/* panfrost_fence_reference */
static void
fence_reference(struct fence **ptr, struct fence *f)
{
   struct fence *old = *ptr;

   if (f)
      f->refs++;
   if (old && --old->refs == 0)
      fence_last_ref(old);
   *ptr = f;
}

/* panfrost_semaphore_create */
static struct fence *
semaphore_create(void)
{
   struct fence *f = fence_alloc();

   f->handle = kmod_open();
#ifndef PAN_FENCE_LIFE_TEST_PRE_FIX
   f->owns_sync = true;
#endif
   f->refs = 1;
   return f;
}

/* panfrost_create_fence_win32；cur 是打开后读到的栅栏当前值 */
static void
create_fence_win32(struct fence **pfence, uint64_t cur)
{
#ifndef PAN_FENCE_LIFE_TEST_PRE_FIX
   /* p_screen.h：*pfence 非空时是要放掉的旧快照 */
   fence_reference(pfence, NULL);
#endif
   struct fence *f = fence_alloc();

   f->handle = kmod_open();
#ifndef PAN_FENCE_LIFE_TEST_PRE_FIX
   f->owns_sync = true;
#endif
   if (cur == TDR_VALUE) {
#ifdef PAN_FENCE_LIFE_TEST_PRE_FIX
      free(f);
      fences_live--;
#else
      fence_last_ref(f);
#endif
      return;
   }
   f->refs = 1;
#ifdef PAN_FENCE_LIFE_TEST_PRE_FIX
   fence_reference(pfence, f);
#else
   *pfence = f;
#endif
}

/* ---- 上下文模型 ---- */

struct pending_op {
   uint32_t handle;
   uint64_t done_at;   /* 上下文栅栏到这一点时执行完 */
};

struct context {
   uint64_t fence_value;
   uint64_t point;
   struct pan_fence_keep keep;
   struct pending_op ops[64];
   unsigned op_count;
};

static void
keep_release(void *data, void *fence)
{
   struct fence *f = fence;

   (void)data;
   fence_reference(&f, NULL);
}

/* panfrost_fence_keep_drop */
static void
ctx_keep_drop(struct context *ctx, bool all)
{
#ifndef PAN_FENCE_LIFE_TEST_PRE_FIX
   pan_fence_keep_drop(&ctx->keep, ctx->fence_value, all, keep_release, NULL);
#else
   (void)ctx;
   (void)all;
#endif
}

/* fence_server_sync 或 fence_server_signal 排进 GPU 一项（panfrost_fence_keep_for_context） */
static void
ctx_queue_op(struct context *ctx, struct fence *f)
{
   const int i = kmod_find(f->handle);

   ctx_keep_drop(ctx, false);
   if (i >= 0)
      kobj[i].pending++;
   ctx->ops[ctx->op_count].handle = f->handle;
   ctx->ops[ctx->op_count].done_at = ctx->point + 1;
   ctx->op_count++;
#ifndef PAN_FENCE_LIFE_TEST_PRE_FIX
   if (pan_fence_keep_add(&ctx->keep, f, ctx->point + 1) == PAN_FENCE_KEEP_ADDED)
      f->refs++;
#endif
}

/* 交出一批作业并让上下文栅栏执行到 value */
static void
ctx_submit(struct context *ctx)
{
   ctx->point++;
}

static void
ctx_advance(struct context *ctx, uint64_t value)
{
   ctx->fence_value = value;
   for (unsigned i = 0; i < ctx->op_count; i++) {
      if (ctx->ops[i].handle != 0 && ctx->ops[i].done_at <= value) {
         const int k = kmod_find(ctx->ops[i].handle);

         if (k >= 0 && kobj[k].pending > 0)
            kobj[k].pending--;
         ctx->ops[i].handle = 0;
      }
   }
}

/* 上下文销毁：context_cleanup 等上下文栅栏到当前点、销毁组，排着的操作不再执行 */
static void
ctx_destroy(struct context *ctx)
{
   ctx_advance(ctx, ctx->point);
   for (unsigned i = 0; i < ctx->op_count; i++) {
      const int k = kmod_find(ctx->ops[i].handle);

      if (ctx->ops[i].handle != 0 && k >= 0 && kobj[k].pending > 0)
         kobj[k].pending--;
      ctx->ops[i].handle = 0;
   }
   ctx_keep_drop(ctx, true);
}

/* ---- 各组 ---- */

/* 归零时的动作表 */
static void
test_last_ref_action(void)
{
   CHECK(pan_fence_last_ref_action(true, false, 1911) ==
            PAN_FENCE_LAST_REF_UNREF_HOLDER,
         "plain snapshot must only drop the holder reference");
   CHECK(pan_fence_last_ref_action(false, true, 0x40001500) ==
            PAN_FENCE_LAST_REF_DESTROY,
         "semaphore / imported fence must close its local handle");
   CHECK(pan_fence_last_ref_action(false, true, 0) == PAN_FENCE_LAST_REF_NOTHING,
         "no handle, nothing to close");
   CHECK(pan_fence_last_ref_action(false, false, 1911) ==
            PAN_FENCE_LAST_REF_NOTHING,
         "handle owned elsewhere must not be closed");
   CHECK(pan_fence_last_ref_action(true, true, 1911) ==
            PAN_FENCE_LAST_REF_UNREF_HOLDER,
         "holder wins: its handle is shared with the context");
}

/* 循环建、放 10000 个信号量（clCreateSemaphoreWithPropertiesKHR / clReleaseSemaphoreKHR） */
static void
test_semaphore_loop(void)
{
   kmod_reset(0x40001500);
   fences_live = 0;
   for (unsigned i = 0; i < 10000; i++) {
      struct fence *f = semaphore_create();

      next_handle = 0x40001500;   /* 句柄号复用，假表只占一格 */
      fence_reference(&f, NULL);
   }
   CHECK(opens - destroys == 0, "semaphore loop: %u of %u sync objects never "
         "destroyed", opens - destroys, opens);
   CHECK(fences_live == 0, "semaphore loop: %u snapshots leaked", fences_live);
   CHECK(destroy_violations == 0, "semaphore loop: %u bad destroys",
         destroy_violations);
}

/* 按 NT 句柄导入（导入时栅栏为 0），rusticl 只持一个引用 */
static void
test_import_release(void)
{
   struct fence *f = NULL;

   kmod_reset(1911);
   fences_live = 0;
   create_fence_win32(&f, 0);
   CHECK(f != NULL, "import: no fence returned");
   if (f == NULL)
      return;
   CHECK(f->refs == 1, "import: refcount %d after import, caller holds one",
         f->refs);
   fence_reference(&f, NULL);   /* PipeFence 的 drop */
   CHECK(!kmod_is_open(1911), "import: local handle 1911 still open after release");
   CHECK(fences_live == 0, "import: %u snapshots leaked", fences_live);
}

/* 读到 TDR 饱和值时拒绝导入：已打开的本地句柄要关掉 */
static void
test_import_saturated(void)
{
   struct fence *f = NULL;

   kmod_reset(1911);
   fences_live = 0;
   create_fence_win32(&f, TDR_VALUE);
   CHECK(f == NULL, "saturated import: a fence was returned");
   CHECK(!kmod_is_open(1911), "saturated import: local handle 1911 left open");
   CHECK(fences_live == 0, "saturated import: %u snapshots leaked", fences_live);
}

/* *pfence 非空时（p_screen.h 允许）旧快照被放掉 */
static void
test_import_replaces_old(void)
{
   struct fence *f = NULL;

   kmod_reset(1911);
   fences_live = 0;
   create_fence_win32(&f, 0);
   create_fence_win32(&f, 0);
   CHECK(!kmod_is_open(1911), "replace: old import 1911 left open");
   CHECK(kmod_is_open(1912), "replace: new import 1912 not open");
   fence_reference(&f, NULL);
   CHECK(kmod_open_count() == 0, "replace: %u handles left open",
         kmod_open_count());
   CHECK(fences_live == 0, "replace: %u snapshots leaked", fences_live);
}

/* 信号量排进 GPU 后应用立即放掉：句柄要等上下文过了下一次提交的点才关 */
static void
test_release_with_pending_op(void)
{
   struct context ctx = {.fence_value = 141, .point = 141};
   struct fence *sem;

   kmod_reset(0x40001500);
   fences_live = 0;
   sem = semaphore_create();
   ctx_queue_op(&ctx, sem);        /* fence_server_signal，排在点 141 之后 */
   fence_reference(&sem, NULL);    /* rusticl 放掉信号量 */
   CHECK(destroy_violations == 0,
         "pending op: handle closed while its GPU signal is still queued");
   CHECK(kmod_is_open(0x40001500),
         "pending op: handle closed before the queued signal executed");

   ctx_submit(&ctx);               /* 下一批，点 142 */
   ctx_advance(&ctx, 142);
   {
      struct fence *other = semaphore_create();

      ctx_queue_op(&ctx, other);   /* 下一次排进 GPU 时清掉已到点的项 */
      fence_reference(&other, NULL);
   }
   CHECK(!kmod_is_open(0x40001500),
         "pending op: handle still open after the context passed point 142");
   ctx_destroy(&ctx);
   CHECK(kmod_open_count() == 0, "pending op: %u handles open after context "
         "destroy", kmod_open_count());
   CHECK(fences_live == 0, "pending op: %u snapshots leaked", fences_live);
   CHECK(destroy_violations == 0, "pending op: %u bad destroys",
         destroy_violations);
}

/* 同一个导入的栅栏连续信号两次（D3D11 互操作的 release 栅栏，点 228、274）：表里一项，
 * 只持一个引用；上下文栅栏读到 TDR 饱和值时全部放掉 */
static void
test_same_fence_twice_and_tdr(void)
{
   struct context ctx = {.fence_value = 141, .point = 228};
   struct fence *f = NULL;

   kmod_reset(1911);
   fences_live = 0;
   create_fence_win32(&f, 0);
   if (f == NULL) {
      CHECK(false, "twice: import failed");
      return;
   }
   ctx_queue_op(&ctx, f);
   ctx.point = 274;
   ctx_queue_op(&ctx, f);
#ifndef PAN_FENCE_LIFE_TEST_PRE_FIX
   CHECK(ctx.keep.count == 1, "twice: %u keep entries for one fence",
         ctx.keep.count);
   CHECK(ctx.keep.count == 0 || ctx.keep.entries[0].point == 275,
         "twice: keep point %" PRIu64 ", want 275", ctx.keep.entries[0].point);
#endif
   CHECK(f->refs == 2, "twice: refcount %d, want 2 (caller + context)", f->refs);
   fence_reference(&f, NULL);
   CHECK(kmod_is_open(1911), "twice: closed while the context still holds it");

   /* 设备丢失：上下文栅栏读到饱和值，排着的操作不再执行 */
   ctx_advance(&ctx, TDR_VALUE);
   ctx_keep_drop(&ctx, false);
   CHECK(!kmod_is_open(1911), "tdr: handle 1911 still open");
   CHECK(fences_live == 0, "tdr: %u snapshots leaked", fences_live);
   CHECK(destroy_violations == 0, "tdr: %u bad destroys", destroy_violations);
   ctx_destroy(&ctx);
}

/* 普通提交快照经 fence_server_sync 排进别的上下文：只放持有者的引用，不关句柄 */
static void
test_plain_snapshot(void)
{
   struct context ctx = {.fence_value = 141, .point = 141};
   struct holder holder = {.refs = 2};   /* 原上下文一个、快照一个 */
   struct fence *f = fence_alloc();

   kmod_reset(1911);
   f->refs = 1;
   f->holder = &holder;
   f->handle = kmod_open();
   ctx_queue_op(&ctx, f);
   fence_reference(&f, NULL);
   ctx_destroy(&ctx);
   CHECK(holder.refs == 1, "plain: holder refs %d, want 1", holder.refs);
   CHECK(kmod_is_open(1911), "plain: the context fence handle was closed");
   CHECK(destroy_violations == 0, "plain: %u bad destroys", destroy_violations);
}

int
main(void)
{
   test_last_ref_action();
   test_semaphore_loop();
   test_import_release();
   test_import_saturated();
   test_import_replaces_old();
   test_release_with_pending_op();
   test_same_fence_twice_and_tdr();
   test_plain_snapshot();

   if (failures) {
      printf("pan_fence_life_test: %d failure(s)\n", failures);
      return 1;
   }
   printf("pan_fence_life_test: all passed\n");
   return 0;
}
