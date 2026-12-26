/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-CMD-COMP

/*
 * 私有 BO 延迟释放表的实现，接口与语义见 panvk_priv_bo_retire.h。只依赖
 * util/list.h 与 util/simple_mtx.h，不含 panvk 的结构，单测可直接 include 本文件
 * 并给假回调。
 */

#include "panvk_priv_bo_retire.h"

#include <assert.h>
#include <string.h>

#include "util/macros.h"

/* 交给调用方的 reclaim 回调：先把回收原因写进条目（调用方据此写关键日志），
 * 再回收。 */
static void
panvk_retire_reclaim_one(const struct panvk_retire_ops *ops,
                         struct panvk_retire_entry *e,
                         enum panvk_retire_reason reason)
{
   e->reason = (unsigned)reason;
   ops->reclaim(ops->ctx, e);
}

static bool
panvk_retire_entry_ready(const struct panvk_retire_entry *e,
                         const struct panvk_retire_ops *ops)
{
   return panvk_retire_entry_done(e, ops->done, ops->ctx);
}

void
panvk_retire_init(struct panvk_retire *r)
{
   memset(r, 0, sizeof(*r));
   list_inithead(&r->entries);
   simple_mtx_init(&r->lock, mtx_plain);
}

void
panvk_retire_fini(struct panvk_retire *r, const struct panvk_retire_ops *ops)
{
   /* 锁内摘光，锁外逐个回收（回收会发 VM UNMAP / D3DKMT 调用） */
   struct list_head left;

   list_inithead(&left);

   simple_mtx_lock(&r->lock);
   while (!list_is_empty(&r->entries)) {
      struct panvk_retire_entry *e =
         list_first_entry(&r->entries, struct panvk_retire_entry, node);

      list_del(&e->node);
      list_addtail(&e->node, &left);
      r->count--;
      r->stats.freed_on_fini++;
   }
   simple_mtx_unlock(&r->lock);

   while (!list_is_empty(&left)) {
      struct panvk_retire_entry *e =
         list_first_entry(&left, struct panvk_retire_entry, node);

      list_del(&e->node);
      panvk_retire_reclaim_one(ops, e, PANVK_RETIRE_REASON_DEVICE);
   }

   simple_mtx_destroy(&r->lock);
}

bool
panvk_retire_add(struct panvk_retire *r, struct panvk_retire_entry *e, void *obj,
                 const struct panvk_retire_point *points, unsigned n_points,
                 const struct panvk_retire_ops *ops, uint64_t now_ms)
{
   unsigned kept = 0;

   assert(e != NULL && obj != NULL);

   memset(&e->points, 0, sizeof(e->points));
   e->obj = obj;
   e->added_ms = now_ms;
   e->reason = (unsigned)PANVK_RETIRE_REASON_IMMEDIATE;

   /* 只留有效点：key 非空且 point 非 0（point 为 0 = 这条队列没有提交过） */
   for (unsigned i = 0; i < n_points && kept < PANVK_RETIRE_MAX_POINTS; i++) {
      if (points[i].key == NULL || points[i].point == 0)
         continue;
      e->points[kept++] = points[i];
   }
   e->n_points = kept;

   /* 没有要等的点，或所有点此刻都已完成：当场回收，不进表（这是稳态路径：
    * 池释放的 BO 多数在归零时 GPU 已经跑完了） */
   if (kept == 0 || panvk_retire_entry_ready(e, ops)) {
      simple_mtx_lock(&r->lock);
      r->stats.added++;
      r->stats.reclaimed_immediate++;
      simple_mtx_unlock(&r->lock);
      panvk_retire_reclaim_one(ops, e, PANVK_RETIRE_REASON_IMMEDIATE);
      return false;
   }

   simple_mtx_lock(&r->lock);
   r->stats.added++;
   list_addtail(&e->node, &r->entries);
   r->count++;
   simple_mtx_unlock(&r->lock);
   return true;
}

unsigned
panvk_retire_reclaim_all(struct panvk_retire *r,
                         const struct panvk_retire_ops *ops)
{
   struct list_head done;
   unsigned n = 0;

   list_inithead(&done);

   simple_mtx_lock(&r->lock);
   list_for_each_entry_safe(struct panvk_retire_entry, e, &r->entries, node) {
      list_del(&e->node);
      r->count--;
      list_addtail(&e->node, &done);
      r->stats.reclaimed_device++;
      n++;
   }
   simple_mtx_unlock(&r->lock);

   while (!list_is_empty(&done)) {
      struct panvk_retire_entry *e =
         list_first_entry(&done, struct panvk_retire_entry, node);

      list_del(&e->node);
      panvk_retire_reclaim_one(ops, e, PANVK_RETIRE_REASON_DEVICE);
   }

   return n;
}

unsigned
panvk_retire_reclaim(struct panvk_retire *r, const struct panvk_retire_ops *ops,
                     uint64_t now_ms)
{
   struct list_head done;
   unsigned n = 0;

   list_inithead(&done);

   simple_mtx_lock(&r->lock);
   list_for_each_entry_safe(struct panvk_retire_entry, e, &r->entries, node) {
      bool ready = panvk_retire_entry_ready(e, ops);
      bool aged = panvk_retire_entry_aged(e, now_ms);

      if (!ready && !aged)
         continue;

      list_del(&e->node);
      r->count--;
      list_addtail(&e->node, &done);
      if (aged) {
         r->stats.aged++;
         e->reason = (unsigned)PANVK_RETIRE_REASON_AGED;
      } else {
         r->stats.reclaimed_later++;
         e->reason = (unsigned)PANVK_RETIRE_REASON_LATER;
      }
      n++;
   }
   simple_mtx_unlock(&r->lock);

   while (!list_is_empty(&done)) {
      struct panvk_retire_entry *e =
         list_first_entry(&done, struct panvk_retire_entry, node);

      list_del(&e->node);
      panvk_retire_reclaim_one(ops, e, (enum panvk_retire_reason)e->reason);
   }

   return n;
}
