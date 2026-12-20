/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD-DEV

/*
 * 导入的共享分配的驻留管理（判定与管理器）。本文件只做三件事：
 *   - 维护受管对象的 LRU 与一份带锁的状态；
 *   - 按 pan_wddm_kmod_resid.h 的判定次序选要逐出的对象；
 *   - 逐出与重新驻留经调用方给的回调在锁外执行，逐出成功才改状态。
 *
 * 两把锁：lock 只保护状态与选择；ops_lock 串行化 Evict 与 MakeResident 两个内核
 * 动作。选中的对象先标 evicting / resident_pending 并 retain 一次引用，出 lock
 * 做内核调用，回来再持 lock 落实结果；记录引用只标 resident_pending、不 retain
 * （记录点大于已完成值，修剪不会选中它），重新驻留由调用方经
 * pan_wddm_resid_resolve 落实（提交路径在 VM 同步锁内调它；回调不取 VM 同步锁，
 * 锁序是 VM 同步锁 → ops_lock → lock）。锁内不调 PAN_WDDM_CALL、D3DKMT*，也不调
 * Evict / MakeResident。retain / release 是调用方的原子引用操作（不加锁、不进
 * 内核），用来保证锁外回调期间对象与它的分配句柄不被释放、不被复用。
 *
 * 逐出失败时不改 resident 状态：VidMm 那边这块分配还在驻留名单上，下一次请求
 * 可以再试。逐出成功之后 resident 为假，下一次记录引用或钉住时先重新驻留。选中
 * 之后、调内核之前重读一次条件：对象在这期间被记录引用或被钉住时取消这次逐出，
 * 不留"已钉住却可被选中逐出"的状态。
 */

#include "pan_wddm_kmod_resid.h"

#include <assert.h>
#include <string.h>

/* 一次锁外处理最多几个对象：选一批、放锁、逐个做内核调用，再回锁继续扫。 */
#define RESID_BATCH 16u

/* 把对象挂到 LRU 最新一端 */
static void
resid_link_newest(struct pan_wddm_resid *r, struct pan_wddm_resid_entry *e)
{
   e->newer = NULL;
   e->older = r->newest;
   if (r->newest != NULL)
      r->newest->newer = e;
   else
      r->oldest = e;
   r->newest = e;
   e->linked = true;
   r->count++;
}

/* 从 LRU 摘下（不释放） */
static void
resid_unlink(struct pan_wddm_resid *r, struct pan_wddm_resid_entry *e)
{
   if (!e->linked)
      return;

   if (e->newer != NULL)
      e->newer->older = e->older;
   else
      r->newest = e->older;

   if (e->older != NULL)
      e->older->newer = e->newer;
   else
      r->oldest = e->newer;

   e->newer = NULL;
   e->older = NULL;
   e->linked = false;
   assert(r->count > 0);
   r->count--;
}

/* 移到最新一端（记录引用之后） */
static void
resid_make_newest(struct pan_wddm_resid *r, struct pan_wddm_resid_entry *e)
{
   if (r->newest == e)
      return;
   resid_unlink(r, e);
   resid_link_newest(r, e);
}

void
pan_wddm_resid_init(struct pan_wddm_resid *r)
{
   memset(r, 0, sizeof(*r));
   simple_mtx_init(&r->lock, mtx_plain);
   simple_mtx_init(&r->ops_lock, mtx_plain);
}

void
pan_wddm_resid_fini(struct pan_wddm_resid *r)
{
   simple_mtx_destroy(&r->ops_lock);
   simple_mtx_destroy(&r->lock);
}

bool
pan_wddm_resid_register(struct pan_wddm_resid *r, struct pan_wddm_resid_entry *e,
                        void *obj, uint64_t key, uint64_t size, uint64_t now_ms,
                        bool resident, bool scanout_only)
{
   bool ok;

   if (r == NULL || e == NULL || obj == NULL || size == 0)
      return false;

   simple_mtx_lock(&r->lock);
   if (e->linked) {
      ok = false;
   } else {
      memset(e, 0, sizeof(*e));
      e->obj = obj;
      e->key = key;
      e->size = size;
      e->ref_ms = now_ms;
      e->ref_trim = r->trim_gen;
      e->resident = resident;
      e->scanout_only = scanout_only;
      resid_link_newest(r, e);
      r->stats.registered++;
      if (r->count > r->stats.managed_peak)
         r->stats.managed_peak = r->count;
      ok = true;
   }
   simple_mtx_unlock(&r->lock);
   return ok;
}

void
pan_wddm_resid_unregister(struct pan_wddm_resid *r,
                          struct pan_wddm_resid_entry *e)
{
   if (r == NULL || e == NULL)
      return;

   simple_mtx_lock(&r->lock);
   if (e->linked) {
      resid_unlink(r, e);
      e->obj = NULL;
      e->vm = NULL;
      e->resident = false;
      r->stats.unregistered++;
   }
   simple_mtx_unlock(&r->lock);
}

void
pan_wddm_resid_note_resident(struct pan_wddm_resid *r,
                             struct pan_wddm_resid_entry *e)
{
   if (r == NULL || e == NULL)
      return;

   simple_mtx_lock(&r->lock);
   if (e->linked)
      e->resident = true;
   simple_mtx_unlock(&r->lock);
}

void
pan_wddm_resid_mark_not_resident(struct pan_wddm_resid *r,
                                 struct pan_wddm_resid_entry *e)
{
   if (r == NULL || e == NULL)
      return;

   simple_mtx_lock(&r->lock);
   if (e->linked)
      e->resident = false;
   simple_mtx_unlock(&r->lock);
}

/* 锁内：读该对象的 VM 时间线已完成值 */
static uint64_t
resid_completed_locked(const struct pan_wddm_resid_ops *ops,
                       const struct pan_wddm_resid_entry *e)
{
   if (ops == NULL || ops->completed_point == NULL || e->vm == NULL)
      return UINT64_MAX;
   return ops->completed_point(ops->ctx, e->vm);
}

/* 锁内：加一次对象引用。对象正在销毁（retain 回 false）时不选中它。 */
static bool
resid_retain_locked(const struct pan_wddm_resid_ops *ops,
                    struct pan_wddm_resid_entry *e)
{
   if (ops == NULL || ops->retain == NULL)
      return false;
   return ops->retain(ops->ctx, e->obj);
}

/* 锁外：放掉一次对象引用。两把锁都释放之后才调用 */
static void
resid_release(const struct pan_wddm_resid_ops *ops, void *obj)
{
   if (ops != NULL && ops->release != NULL)
      ops->release(ops->ctx, obj);
}

/* 已持 lock：记录引用或钉住之后对象需要重新驻留时只置 resident_pending。
 * 不 retain、不调内核：记录点大于已完成值，任何修剪都不会选中它，对象由调用方
 * 自己的引用保活。已置 pending 的对象在状态锁之外由 pan_wddm_resid_resolve 或
 * pan_wddm_resid_pin_key 落实。 */
static void
resid_mark_resident_pending_locked(struct pan_wddm_resid_entry *e)
{
   if (!e->resident || e->evicting)
      e->resident_pending = true;
}

/* 在 ops_lock 之内、lock 之外完成一次 MakeResident，并持 lock 落实结果。pin 为真
 * 时把钉住计数与"resident=true、resident_pending=false"放在同一个临界区里：不允许
 * 出现"已钉住但可被选中逐出"的状态。返回内核调用的结果；对象已注销时不调用、
 * 回 true（由调用方自己的引用保活）。 */
static bool
resid_do_make_resident(struct pan_wddm_resid *r,
                       struct pan_wddm_resid_entry *e,
                       const struct pan_wddm_resid_ops *ops, bool pin)
{
   bool do_it, ok = true;

   simple_mtx_lock(&r->ops_lock);
   simple_mtx_lock(&r->lock);
   do_it = e->linked && !e->resident;
   simple_mtx_unlock(&r->lock);

   if (do_it)
      ok = ops->make_resident(ops->ctx, e->obj);

   simple_mtx_lock(&r->lock);
   if (e->linked) {
      e->resident_pending = false;
      if (ok) {
         if (!e->resident) {
            e->resident = true;
            r->stats.re_resident++;
            r->stats.re_resident_bytes += e->size;
         }
         if (pin) {
            e->pins++;
            r->stats.pins++;
            e->pin_pending = false;
         }
      } else if (pin) {
         /* 钉住失败：不留 pin_pending，钉住计数也不加 */
         e->pin_pending = false;
      }
   }
   simple_mtx_unlock(&r->lock);

   simple_mtx_unlock(&r->ops_lock);
   return ok;
}

/* 锁内：在锁外做一次逐出所需的状态迁移。选中返回 true（已置 evicting 并 retain），
 * 此时 lock 仍被持有；随后调用方出锁、调 resid_do_evict。 */
static bool
resid_mark_evicting_locked(const struct pan_wddm_resid_ops *ops,
                           struct pan_wddm_resid_entry *e)
{
   if (!pan_wddm_resid_evictable(e))
      return false;
   if (!resid_retain_locked(ops, e))
      return false;
   e->evicting = true;
   return true;
}

/* 一次逐出的归类，统计按它分账 */
enum resid_evict_kind {
   RESID_EVICT_AGED = 0,
   RESID_EVICT_PERIODIC,
   RESID_EVICT_BUDGET,
};

/* 在 ops_lock 之内、lock 之外完成一次 Evict，并持 lock 落实结果（调用前已由
 * resid_mark_evicting_locked 置 evicting 并 retain）。调用返回时两把锁都已释放，
 * 对象的引用也已放掉。
 *
 * 选中之后、调内核之前重读一次条件：被记录引用（resident_pending）、被钉住
 * （pins 非 0 或 pin_pending）或引用点已不再不大于已完成值时取消这次逐出。取消
 * 不是失败，不计 evict_failed；对象留在驻留名单上。 */
static void
resid_do_evict(struct pan_wddm_resid *r, struct pan_wddm_resid_entry *e,
               const struct pan_wddm_resid_ops *ops,
               struct pan_wddm_resid_out *out, enum resid_evict_kind kind)
{
   bool linked, do_it;
   bool ok = false;

   simple_mtx_lock(&r->ops_lock);
   simple_mtx_lock(&r->lock);
   linked = e->linked;
   do_it = linked && e->resident && !e->resident_pending && !e->pin_pending &&
           e->pins == 0 && e->ref_point <= resid_completed_locked(ops, e);
   simple_mtx_unlock(&r->lock);

   if (do_it)
      ok = ops->evict(ops->ctx, e->obj);

   simple_mtx_lock(&r->lock);
   if (e->linked) {
      e->evicting = false;
      if (ok) {
         e->resident = false;
         r->stats.evicted++;
         r->stats.evicted_bytes += e->size;
         switch (kind) {
         case RESID_EVICT_AGED:
            r->stats.aged_evicted++;
            r->stats.aged_bytes += e->size;
            /* 只能放在扫描段的对象按固定宽限期逐出，单独计数 */
            if (e->scanout_only) {
               r->stats.aged_fixed_evicted++;
               r->stats.aged_fixed_bytes += e->size;
            }
            break;
         case RESID_EVICT_PERIODIC:
            r->stats.periodic_evicted++;
            break;
         case RESID_EVICT_BUDGET:
            r->stats.budget_evicted++;
            break;
         }
      } else if (do_it) {
         out->failed++;
         r->stats.evict_failed++;
      }
   }
   simple_mtx_unlock(&r->lock);
   simple_mtx_unlock(&r->ops_lock);

   if (ok) {
      out->evicted++;
      out->bytes += e->size;
   }
   resid_release(ops, e->obj);
}

bool
pan_wddm_resid_touch(struct pan_wddm_resid *r, struct pan_wddm_resid_entry *e,
                     const void *vm, uint64_t point, uint64_t now_ms)
{
   if (r == NULL || e == NULL)
      return false;

   simple_mtx_lock(&r->lock);
   if (!e->linked) {
      simple_mtx_unlock(&r->lock);
      return true;   /* 正在注销；调用方自己的引用保证对象还在用 */
   }

   e->vm = vm;
   e->ref_point = point;
   e->ref_ms = now_ms;
   e->ref_trim = r->trim_gen;
   resid_make_newest(r, e);
   r->stats.touches++;

   /* 记录点大于已完成值，修剪不会选中它；这里只标记，重新驻留在锁外落实 */
   resid_mark_resident_pending_locked(e);
   simple_mtx_unlock(&r->lock);
   return true;
}

bool
pan_wddm_resid_resolve(struct pan_wddm_resid *r, struct pan_wddm_resid_entry *e,
                       const struct pan_wddm_resid_ops *ops,
                       struct pan_wddm_resid_out *out)
{
   bool need, ok;
   /* 调用方不要计数时，把 out 指到本函数的清零结构。不能用复合字面量的地址：
    * 那个临时量的生命期到 if 的块结束为止，之后写 out 是悬空访问（gcc 报
    * -Wdangling-pointer=）。 */
   struct pan_wddm_resid_out discard = {0};

   if (r == NULL || e == NULL)
      return false;
   if (out == NULL)
      out = &discard;

   simple_mtx_lock(&r->lock);
   if (!e->linked) {
      simple_mtx_unlock(&r->lock);
      return true;   /* 正在注销；调用方自己的引用保证对象还在用 */
   }
   need = !e->resident || e->evicting || e->resident_pending;
   if (!need) {
      simple_mtx_unlock(&r->lock);
      return true;
   }
   if (!resid_retain_locked(ops, e)) {
      simple_mtx_unlock(&r->lock);
      out->failed++;
      return false;
   }
   e->resident_pending = true;
   simple_mtx_unlock(&r->lock);

   ok = resid_do_make_resident(r, e, ops, false);
   resid_release(ops, e->obj);
   if (!ok)
      out->failed++;
   return ok;
}

bool
pan_wddm_resid_pin_key(struct pan_wddm_resid *r, uint64_t key,
                       const struct pan_wddm_resid_ops *ops,
                       struct pan_wddm_resid_out *out)
{
   struct pan_wddm_resid_entry *e;
   bool ok;
   /* 同 pan_wddm_resid_resolve：不要计数时用本函数的清零结构，不取复合字面量的地址 */
   struct pan_wddm_resid_out discard = {0};

   if (r == NULL)
      return false;
   if (out == NULL)
      out = &discard;

   simple_mtx_lock(&r->lock);
   for (e = r->oldest; e != NULL; e = e->newer) {
      if (e->key == key)
         break;
   }
   if (e == NULL) {
      /* 不受管（本进程自建的分配、或该设备没启用驻留管理）没有要钉的东西 */
      simple_mtx_unlock(&r->lock);
      return true;
   }

   if (e->resident && !e->evicting && !e->resident_pending) {
      /* 已在驻留名单上：计数与状态在同一个临界区里加，之后 pins 非 0 ，
       * 任何修剪都不会选中它 */
      e->pins++;
      r->stats.pins++;
      e->pin_pending = false;
      simple_mtx_unlock(&r->lock);
      return true;
   }

   /* 不在名单上或正在逐出：先 retain，置 pin_pending 与 resident_pending，
    * 出锁等内核动作；钉住计数由 resid_do_make_resident 与 resident 一起落实 */
   if (!resid_retain_locked(ops, e)) {
      simple_mtx_unlock(&r->lock);
      out->failed++;
      return false;
   }
   e->pin_pending = true;
   e->resident_pending = true;
   simple_mtx_unlock(&r->lock);

   ok = resid_do_make_resident(r, e, ops, true);
   resid_release(ops, e->obj);
   if (!ok)
      out->failed++;
   return ok;
}

bool
pan_wddm_resid_unpin_key(struct pan_wddm_resid *r, uint64_t key)
{
   struct pan_wddm_resid_entry *e;
   bool found = false;

   if (r == NULL)
      return false;

   simple_mtx_lock(&r->lock);
   for (e = r->oldest; e != NULL; e = e->newer) {
      if (e->key == key)
         break;
   }
   if (e != NULL) {
      if (e->pins > 0)
         e->pins--;
      r->stats.unpins++;
      found = true;
   }
   simple_mtx_unlock(&r->lock);
   return found;
}

void
pan_wddm_resid_note_budget(struct pan_wddm_resid *r, uint64_t budget,
                           uint64_t usage, uint64_t now_ms)
{
   if (r == NULL)
      return;

   simple_mtx_lock(&r->lock);
   r->budget = budget;
   r->usage = usage;
   r->budget_ms = now_ms;
   simple_mtx_unlock(&r->lock);
}

/* 扫描模式 */
enum resid_scan_mode {
   RESID_SCAN_AGE = 0,
   RESID_SCAN_PERIODIC,
   RESID_SCAN_BUDGET,
};

/* 锁内：这一轮扫描中该对象能不能入选。返回 true 表示选中并已在锁内置 evicting。
 * STOP 表示这一轮按 LRU 的"遇到即停"条件结束扫描。 */
static bool
resid_scan_pick_locked(struct pan_wddm_resid *r,
                       const struct pan_wddm_resid_ops *ops,
                       struct pan_wddm_resid_entry *e,
                       enum resid_scan_mode mode, uint64_t now_ms,
                       uint64_t trim_gen, bool *stop)
{
   uint64_t completed = resid_completed_locked(ops, e);
   bool pick = false;

   switch (mode) {
   case RESID_SCAN_AGE:
      /* 宽限期按对象算，全体不小于固定值：最旧一端距最近引用不超过固定宽限期
       * 时，后面的只会更新，也都在各自的宽限期内，停 */
      if (pan_wddm_resid_age_ms(now_ms, e->ref_ms) <=
          PAN_WDDM_RESID_GRACE_SCANOUT_MS) {
         *stop = true;
         return false;
      }
      /* 超过该对象自己的宽限期才可能入选。普通对象还在自己的宽限期内时不停：
       * 后面的对象宽限期可能更短（只能放在扫描段的对象固定取下限），可能已
       * 超过 */
      if (pan_wddm_resid_age_ms(now_ms, e->ref_ms) >
          pan_wddm_resid_entry_grace_ms(e, r->usage, r->budget)) {
         /* GPU 还没完成对它最近一次引用：后面的引用点可能更小（多个提交
          * 上下文），停在最保守的位置 */
         if (e->ref_point > completed) {
            *stop = true;
            return false;
         }
         pick = true;
      }
      break;

   case RESID_SCAN_PERIODIC:
      if (e->ref_point > completed) {
         *stop = true;
         return false;
      }
      pick = pan_wddm_resid_should_evict_periodic(e, completed, trim_gen);
      break;

   case RESID_SCAN_BUDGET:
      pick = pan_wddm_resid_should_evict_budget(e, completed);
      break;
   }

   if (!pick)
      return false;
   return resid_mark_evicting_locked(ops, e);
}

/* 选一批对象（最多 RESID_BATCH 个）并放锁？不：本函数持 lock 返回，调用方负责
 * 解锁。返回选中个数；*stop 表示这一轮扫描因 LRU 有序而提前结束。
 * byte_target 非 0 时选到累计字节数达到它为止（按预算修剪）。 */
static uint32_t
resid_collect_locked(struct pan_wddm_resid *r,
                     const struct pan_wddm_resid_ops *ops,
                     enum resid_scan_mode mode, uint64_t now_ms,
                     uint64_t trim_gen,
                     struct pan_wddm_resid_entry *victims[RESID_BATCH],
                     uint64_t byte_target, bool *stop)
{
   uint32_t n = 0;
   uint64_t picked = 0;

   *stop = false;

   for (struct pan_wddm_resid_entry *e = r->oldest; e != NULL; e = e->newer) {
      if (resid_scan_pick_locked(r, ops, e, mode, now_ms, trim_gen, stop)) {
         victims[n++] = e;
         picked += e->size;
         if (n == RESID_BATCH)
            break;
         if (byte_target != 0 && picked >= byte_target)
            break;
      }
      if (*stop)
         break;
   }

   return n;
}

/* 处理一批已选中的对象：逐个在 ops_lock 内做 Evict。调用返回时 lock 未被持有。 */
static void
resid_process_batch(struct pan_wddm_resid *r,
                    const struct pan_wddm_resid_ops *ops,
                    struct pan_wddm_resid_entry *victims[RESID_BATCH],
                    uint32_t n, enum resid_evict_kind kind,
                    struct pan_wddm_resid_out *out)
{
   for (uint32_t i = 0; i < n; i++)
      resid_do_evict(r, victims[i], ops, out, kind);
}

void
pan_wddm_resid_age(struct pan_wddm_resid *r, uint64_t now_ms,
                   const struct pan_wddm_resid_ops *ops,
                   struct pan_wddm_resid_out *out)
{
   struct pan_wddm_resid_entry *victims[RESID_BATCH];
   uint32_t rounds = 0, max_rounds;
   /* 同 pan_wddm_resid_resolve：不要计数时用本函数的清零结构，不取复合字面量的地址 */
   struct pan_wddm_resid_out discard = {0};

   if (r == NULL)
      return;
   if (out == NULL)
      out = &discard;

   simple_mtx_lock(&r->lock);
   max_rounds = r->count * 2 + 1;
   simple_mtx_unlock(&r->lock);

   do {
      uint32_t n;
      bool stop = false;
      uint32_t before = out->evicted;

      simple_mtx_lock(&r->lock);
      n = resid_collect_locked(r, ops, RESID_SCAN_AGE, now_ms, 0,
                               victims, 0, &stop);
      simple_mtx_unlock(&r->lock);

      resid_process_batch(r, ops, victims, n, RESID_EVICT_AGED, out);

      /* 候选全部失败（或全被取消）时再选一批还是同一批对象：这一轮扫描没有
       * 成功逐出就停，避免每轮重复 16 次内核调用；总轮数按候选数封顶最后的处理 */
      if (n < RESID_BATCH || stop || out->evicted == before ||
          ++rounds >= max_rounds)
         break;
   } while (true);
}

/* 锁内：周期修剪。序号先加一，再按"上一个周期以来没有引用"选对象。 */
static void
resid_trim_periodic(struct pan_wddm_resid *r,
                    const struct pan_wddm_resid_ops *ops,
                    struct pan_wddm_resid_out *out)
{
   struct pan_wddm_resid_entry *victims[RESID_BATCH];
   uint32_t rounds = 0, max_rounds;

   simple_mtx_lock(&r->lock);
   r->trim_gen++;
   r->stats.periodic_trims++;
   max_rounds = r->count * 2 + 1;
   simple_mtx_unlock(&r->lock);

   do {
      uint32_t n;
      bool stop = false;
      uint32_t before = out->evicted;

      simple_mtx_lock(&r->lock);
      n = resid_collect_locked(r, ops, RESID_SCAN_PERIODIC, 0, r->trim_gen,
                               victims, 0, &stop);
      simple_mtx_unlock(&r->lock);

      resid_process_batch(r, ops, victims, n, RESID_EVICT_PERIODIC, out);
      if (n < RESID_BATCH || stop || out->evicted == before ||
          ++rounds >= max_rounds)
         break;
   } while (true);
}

/* 锁内：按预算修剪，直到本次让出的累计字节数不小于 byte_target。0 表示系统没有
 * 要求让出字节，什么都不做。 */
static void
resid_trim_budget(struct pan_wddm_resid *r,
                  const struct pan_wddm_resid_ops *ops,
                  uint64_t byte_target, struct pan_wddm_resid_out *out)
{
   struct pan_wddm_resid_entry *victims[RESID_BATCH];
   uint32_t rounds = 0, max_rounds;

   if (byte_target == 0)
      return;

   simple_mtx_lock(&r->lock);
   r->stats.budget_trims++;
   max_rounds = r->count * 2 + 1;
   simple_mtx_unlock(&r->lock);

   const uint64_t start_bytes = out->bytes;

   do {
      uint32_t n;
      bool stop = false;
      uint32_t before = out->evicted;

      /* 目标按本次请求剩余字节算：out->bytes 含周期修剪已经让出的字节 */
      uint64_t left = byte_target > out->bytes - start_bytes
                         ? byte_target - (out->bytes - start_bytes) : 0;

      if (left == 0)
         break;

      simple_mtx_lock(&r->lock);
      n = resid_collect_locked(r, ops, RESID_SCAN_BUDGET, 0, 0, victims,
                               left, &stop);
      simple_mtx_unlock(&r->lock);

      resid_process_batch(r, ops, victims, n, RESID_EVICT_BUDGET, out);
      if (n < RESID_BATCH || stop || out->evicted == before ||
          ++rounds >= max_rounds)
         break;
   } while (true);
}

/* 锁内：取最近一个被提交引用过的对象的 VM 的已完成值；没有时回 0 */
static uint64_t
resid_recent_completed_locked(const struct pan_wddm_resid *r,
                              const struct pan_wddm_resid_ops *ops)
{
   for (const struct pan_wddm_resid_entry *e = r->newest; e != NULL;
        e = e->older) {
      if (e->vm != NULL)
         return resid_completed_locked(ops, e);
   }
   return 0;
}

void
pan_wddm_resid_trim(struct pan_wddm_resid *r, uint32_t flags,
                    uint64_t num_bytes_to_trim, uint64_t now_ms,
                    const struct pan_wddm_resid_ops *ops,
                    struct pan_wddm_resid_out *out)
{
   struct pan_wddm_resid_out local = {0};

   (void)now_ms;
   if (r == NULL)
      return;
   if (out == NULL)
      out = &local;

   if ((flags & 0x1u) != 0) {
      resid_trim_periodic(r, ops, out);
      simple_mtx_lock(&r->lock);
      r->last_trim_completed = resid_recent_completed_locked(r, ops);
      simple_mtx_unlock(&r->lock);
   } else if ((flags & 0x2u) != 0) {
      /* RestartPeriodicTrim：只刷新序号与已完成点，不逐出。与 PeriodicTrim
       * 同时置时按 SDK"不得同时置"，周期修剪优先 */
      simple_mtx_lock(&r->lock);
      r->trim_gen++;
      r->last_trim_completed = resid_recent_completed_locked(r, ops);
      simple_mtx_unlock(&r->lock);
   }

   if ((flags & 0x4u) != 0) {
      uint64_t want = num_bytes_to_trim;
      uint64_t done = out->bytes;

      want = done >= want ? 0 : want - done;
      resid_trim_budget(r, ops, want, out);
   }
}

void
pan_wddm_resid_stats_get(struct pan_wddm_resid *r,
                         struct pan_wddm_resid_stats *out)
{
   if (r == NULL || out == NULL)
      return;

   simple_mtx_lock(&r->lock);
   *out = r->stats;
   out->managed = r->count;
   simple_mtx_unlock(&r->lock);
}
