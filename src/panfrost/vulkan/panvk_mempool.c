/*
 * Copyright © 2018 Alyssa Rosenzweig
 * Copyright (C) 2019 Collabora, Ltd.
 * SPDX-License-Identifier: MIT
 */

#include "panvk_device.h"
#include "panvk_bo_pool_gate.h"
#include "panvk_mempool.h"
#include "panvk_priv_bo.h"

#include "kmod/pan_kmod.h"

#include <stdlib.h>

#include "util/macros.h"

#ifdef PAN_WDDM
#include "vk_sync.h" /* 缓存块借出前读时间线的已完成值 */
#include "lib/kmod/pan_wddm_kmod.h" /* 上板实验开关 pool_poison 的查询 */
#include "panvk_pool_poison.h"
#include "util/log.h"

#include <inttypes.h>

/*
 * 上板实验 pool_poison（kmod 的 PAN_WDDM_COHERENCY_DIAG，见 pan_wddm_kmod.h 与
 * panvk_pool_poison.h）：池取得一个后备块、还没有交给调用者时，把整块填成哨兵值。
 * 新建的块、从 BO 池取回复用的块（池复位时归还的）与大块都经过这里，所以"新建"与
 * "复位后再用"两种情况都覆盖。
 *
 * 只填归所有者管理的池（owns_bos）：命令缓冲的命令流池、描述符池与 TLS 池
 * （csf/panvk_vX_cmd_buffer.c）都是这一类，块随命令缓冲复位回收再用；不归所有者管理
 * 的池（长期对象用的共享池）不填，它们不在这项实验要判别的范围里。没有 CPU 映射的
 * 块不填。
 * 开关关时只多读一次进程级的标志字。
 */
static void
panvk_pool_poison_backing(struct panvk_pool *pool, struct panvk_priv_bo *bo)
{
   /* 每个池号第一次出现时写一行，离线据此把池号对回池的标签 */
   static uint32_t logged[256 / 32];
   static simple_mtx_t logged_lock = SIMPLE_MTX_INITIALIZER;

   if (!pool->props.owns_bos || bo->addr.host == NULL)
      return;

   if (!(pan_wddm_kmod_coherency_diag(pool->dev->kmod.dev) &
         PAN_WDDM_COHERENCY_DIAG_POOL_POISON))
      return;

   const uint8_t id = panvk_pool_poison_id(pool->props.label);
   const size_t size = pan_kmod_bo_size(bo->bo);

   panvk_pool_poison_fill(bo->addr.host, size, id);

   const uint32_t bit = 1u << (id % 32);
   uint32_t seen;

   simple_mtx_lock(&logged_lock);
   seen = logged[id / 32];
   logged[id / 32] = seen | bit;
   simple_mtx_unlock(&logged_lock);

   if (!(seen & bit))
      mesa_logi("panvk: pool poison: id 0x%02x = pool \"%s\" (first block %zu "
                "bytes at gpu va 0x%" PRIx64 "); every 64-bit word of a block "
                "handed to this pool is 0x%" PRIx64 " + offset",
                (unsigned)id, pool->props.label ? pool->props.label : "",
                size, bo->addr.dev, panvk_pool_poison_word(id, 0));
}
#endif

void
panvk_bo_pool_cleanup(struct panvk_bo_pool *bo_pool)
{
   list_for_each_entry_safe(struct panvk_priv_bo, bo, &bo_pool->free_bos,
                            node) {
      list_del(&bo->node);
      panvk_priv_bo_unref(bo);
   }
#ifdef PAN_WDDM
   list_for_each_entry_safe(struct panvk_bo_pool_entry, e,
                            &bo_pool->cached_meta, node) {
      list_del(&e->node);
      free(e);
   }
#endif
   list_inithead(&bo_pool->free_bos);
}

/* rk3588gpu-win：设备级无主池号 ↔ 池对象（见 panvk_mempool.h 的池号枚举）。 */
static struct panvk_pool *
panvk_pool_from_cache_index(struct panvk_device *dev, unsigned index)
{
   switch (index) {
   case PANVK_DEV_MEMPOOL_RW:
      return &dev->mempools.rw;
   case PANVK_DEV_MEMPOOL_RW_NC:
      return &dev->mempools.rw_nc;
   case PANVK_DEV_MEMPOOL_EXEC:
      return &dev->mempools.exec;
   default:
      return NULL;
   }
}

static unsigned
panvk_pool_cache_index(struct panvk_pool *pool)
{
   struct panvk_device *dev = pool->dev;

   if (pool == &dev->mempools.rw)
      return PANVK_DEV_MEMPOOL_RW;
   if (pool == &dev->mempools.rw_nc)
      return PANVK_DEV_MEMPOOL_RW_NC;
   if (pool == &dev->mempools.exec)
      return PANVK_DEV_MEMPOOL_EXEC;
   UNREACHABLE("cache_unowned pool is not a device mempool");
}

#ifdef PAN_WDDM
static struct panvk_bo_pool_entry *
panvk_bo_pool_find_entry(struct panvk_bo_pool *bo_pool,
                         struct panvk_priv_bo *bo)
{
   list_for_each_entry(struct panvk_bo_pool_entry, e, &bo_pool->cached_meta,
                       node) {
      if (e->bo == bo)
         return e;
   }
   return NULL;
}

static void
panvk_bo_pool_drop_entry(struct panvk_bo_pool *bo_pool,
                         struct panvk_priv_bo *bo)
{
   struct panvk_bo_pool_entry *e = panvk_bo_pool_find_entry(bo_pool, bo);

   if (e != NULL) {
      list_del(&e->node);
      free(e);
   }
}

/* 一条提交点是否完成：直读该队列完成时间线的 monitored fence 值（panvk 层的
 * panvk_priv_bo_point_done，不进内核、不发 check_status/等待）。没有提供者/读失败
 * 按已完成（没有可等的时间线，照旧立即复用）。 */
static bool
panvk_bo_pool_point_done(struct panvk_device *dev, const void *key, uint64_t point)
{
   return panvk_priv_bo_point_done(dev, key, point);
}

/* 缓存块此刻是否已到归还时记下的全部提交点。没有条目（单测替身池直接挂进
 * free_bos 的块）或 0 条点按已到点，保持原来的立即复用行为。 */
static bool
panvk_bo_pool_bo_ready(struct panvk_device *dev,
                       struct panvk_bo_pool *bo_pool,
                       struct panvk_priv_bo *bo)
{
   struct panvk_bo_pool_entry *e = panvk_bo_pool_find_entry(bo_pool, bo);

   if (e == NULL || e->n_points == 0)
      return true;

   for (unsigned i = 0; i < e->n_points; i++) {
      if (!panvk_bo_pool_point_done(dev, e->points[i].key, e->points[i].point))
         return false;
   }

   return true;
}

/* 记下此刻各 GPU 队列已提交的最大提交点快照，只留有效点（key 非空且 point 非 0，
 * point 为 0 的队列没提交过、不用等）。 */
static void
panvk_bo_pool_snapshot(struct panvk_device *dev, struct panvk_bo_pool_entry *e)
{
   struct panvk_retire_point points[PANVK_RETIRE_MAX_POINTS];
   unsigned n = 0, kept = 0;

   if (dev->gpu_points.points != NULL)
      n = dev->gpu_points.points(dev->gpu_points.ctx, points,
                                 PANVK_RETIRE_MAX_POINTS);

   for (unsigned i = 0; i < n && kept < PANVK_RETIRE_MAX_POINTS; i++) {
      if (points[i].key == NULL || points[i].point == 0)
         continue;
      e->points[kept++] = points[i];
   }
   e->n_points = kept;
}
#endif

/* 把一块已无使用者的 BO 放进缓存（PAN_WDDM 下记栅栏快照）。条目分配失败时
 * 按原样 unref（WDDM 下 unref 会先挂延迟释放表，不会早于 GPU 销毁）。返回
 * true 表示已入缓存；false 表示已 unref。 */
static bool
panvk_bo_pool_push(struct panvk_bo_pool *bo_pool, struct panvk_device *dev,
                   struct panvk_priv_bo *bo)
{
#ifdef PAN_WDDM
   struct panvk_bo_pool_entry *e = calloc(1, sizeof(*e));

   if (e == NULL) {
      panvk_priv_bo_unref(bo);
      return false;
   }

   e->bo = bo;
   panvk_bo_pool_snapshot(dev, e);
   list_addtail(&e->node, &bo_pool->cached_meta);
   list_addtail(&bo->node, &bo_pool->free_bos);
   return true;
#else
   (void)dev;
   list_addtail(&bo->node, &bo_pool->free_bos);
   return true;
#endif
}

/* bo_pool 是否还有高水位余量（max_bos / max_bytes，0 不限）。调用方持
 * pool->lock 或独占该池的缓存链表。 */
static bool
panvk_bo_pool_has_room(struct panvk_bo_pool *bo_pool,
                       struct panvk_priv_bo *bo)
{
   if (bo_pool->max_bos == 0 && bo_pool->max_bytes == 0)
      return true;

   uint32_t cached_bos = 0;
   uint64_t cached_bytes = 0;

   list_for_each_entry(struct panvk_priv_bo, cached, &bo_pool->free_bos, node) {
      cached_bos++;
      cached_bytes += pan_kmod_bo_size(cached->bo);
   }

   const uint64_t sz = pan_kmod_bo_size(bo->bo);
   if ((bo_pool->max_bos != 0 && cached_bos >= bo_pool->max_bos) ||
       (bo_pool->max_bytes != 0 &&
        cached_bytes + sz > bo_pool->max_bytes))
      return false;
   return true;
}

/* 按 bo_pool 的高水位（max_bos / max_bytes，0 不限）归还缓存；超限直接 unref
 * （WDDM 下仍经延迟释放表，不会早于 GPU）。 */
static void
panvk_bo_pool_push_limited(struct panvk_bo_pool *bo_pool,
                           struct panvk_device *dev,
                           struct panvk_priv_bo *bo)
{
   if (!panvk_bo_pool_has_room(bo_pool, bo)) {
      panvk_priv_bo_unref(bo);
      return;
   }

   panvk_bo_pool_push(bo_pool, dev, bo);
}

/* 从缓存里挑一块：够大、地址与大小对齐、且归还时的栅栏点已全部到点。挑最小
 * 的合适块；未到点的留在缓存里跳过。找不到返回 NULL。 */
static struct panvk_priv_bo *
panvk_bo_pool_pick_cached(struct panvk_pool *pool,
                          struct panvk_bo_pool *bo_pool, size_t bo_sz,
                          uint64_t align)
{
   struct panvk_priv_bo *best = NULL;
   size_t best_sz = 0;

   list_for_each_entry(struct panvk_priv_bo, cand, &bo_pool->free_bos, node) {
      const size_t cand_sz = pan_kmod_bo_size(cand->bo);

      if (!panvk_bo_pool_block_fits(cand_sz, cand->addr.dev, bo_sz, align))
         continue;
#ifdef PAN_WDDM
      if (!panvk_bo_pool_bo_ready(pool->dev, bo_pool, cand))
         continue;
#else
      (void)pool;
#endif
      if (best == NULL || cand_sz < best_sz) {
         best = cand;
         best_sz = cand_sz;
      }
   }

   if (best != NULL) {
      list_del(&best->node);
#ifdef PAN_WDDM
      panvk_bo_pool_drop_entry(bo_pool, best);
#endif
   }

   return best;
}

void
panvk_pool_free_cached_mem(struct panvk_priv_bo *bo, unsigned pool_index)
{
   struct panvk_device *dev = bo->dev;
   struct panvk_pool *pool = panvk_pool_from_cache_index(dev, pool_index);

   assert(pool != NULL && pool->props.cache_unowned && pool->bo_pool != NULL);

   simple_mtx_lock(&pool->lock);

   const uint64_t remaining = p_atomic_dec_return(&bo->refcnt);

   if (remaining == 0) {
      /* 池已经在 panvk_pool_cleanup 撤掉了自己的引用（异常拆除顺序）：这一份就是
       * 全部。交回 unref 做最后一份的延迟销毁（把计数放回 1 让 unref 自己减到 0）。
       * 此时块已不在 live_bos 里，不能碰它的链表结点。 */
      p_atomic_set(&bo->refcnt, 1);
      simple_mtx_unlock(&pool->lock);
      panvk_priv_bo_unref(bo);
      return;
   }
   assert(remaining >= 1);
   if (remaining > 1) {
      simple_mtx_unlock(&pool->lock);
      return;
   }

   /* 池这一份引用是最后一份：把块收回缓存（到点前不会被借出）。提交点快照放到
    * pool->lock 外取：gpu_points.points() 会取 d3d12 队列链表锁，不能与
    * pool->lock 嵌套（提交线程持队列提交锁时可能取 pool->lock，见 N1/ABBA）。 */
   if (pool->transient_bo == bo) {
      pool->transient_bo = NULL;
      pool->transient_offset = 0;
   }
   list_del(&bo->node);
   simple_mtx_unlock(&pool->lock);
#ifdef PAN_WDDM
   {
      struct panvk_bo_pool_entry *e = calloc(1, sizeof(*e));
      bool cached = false;

      if (e != NULL) {
         e->bo = bo;
         panvk_bo_pool_snapshot(dev, e);
      }
      /* 快照完再回锁里判高水位并入缓存链表；超限或分配失败在锁外 unref
       * （unref 会取快照/回收，不能在 pool->lock 内做）。 */
      simple_mtx_lock(&pool->lock);
      if (e != NULL && panvk_bo_pool_has_room(pool->bo_pool, bo)) {
         list_addtail(&e->node, &pool->bo_pool->cached_meta);
         list_addtail(&bo->node, &pool->bo_pool->free_bos);
         cached = true;
      }
      simple_mtx_unlock(&pool->lock);
      if (!cached) {
         free(e);
         panvk_priv_bo_unref(bo);
      }
   }
#else
   simple_mtx_lock(&pool->lock);
   list_addtail(&bo->node, &pool->bo_pool->free_bos);
   simple_mtx_unlock(&pool->lock);
#endif
}

/* Knockoff u_upload_mgr. Uploads wherever we left off, allocating new entries
 * when needed.
 *
 * In "owned" mode, a single parent owns the entire pool, and the pool owns all
 * created BOs. All BOs are tracked and addable as
 * panvk_pool_get_bo_handles. Freeing occurs at the level of an entire pool.
 * This is useful for streaming uploads, where the batch owns the pool.
 *
 * In "unowned" mode, the pool is freestanding. It does not track created BOs
 * or hold references. Instead, the consumer must manage the created BOs. This
 * is more flexible, enabling non-transient CSO state or shader code to be
 * packed with conservative lifetime handling.
 */

static struct panvk_priv_bo *
panvk_pool_alloc_backing(struct panvk_pool *pool, size_t sz,
                         struct panvk_priv_bo **out_unref)
{
   const size_t page_size = panvk_get_gpu_page_size(pool->dev);
   size_t bo_sz = ALIGN_POT(MAX2(pool->base.slab_size, sz), page_size);
   struct panvk_priv_bo *bo = NULL;

   /* rk3588gpu-win：从缓存里取块，条件放宽为"够大且对齐"，不再只认恰等于
    * slab 的块（0x5000 这类 >slab 的请求也能复用）。借出前必须确认归还时刻
    * 记下的栅栏点已全部到点；未到点的块留在缓存里跳过。先试 slab 池再试
    * big_bo 池，取最小合适块。 */
   if (pool->bo_pool)
      bo = panvk_bo_pool_pick_cached(pool, pool->bo_pool, bo_sz, page_size);
   if (bo == NULL && pool->big_bo_pool)
      bo = panvk_bo_pool_pick_cached(pool, pool->big_bo_pool, bo_sz,
                                     page_size);

   if (bo == NULL) {
      /* We don't know what the BO will be used for, so let's flag it
       * RW and attach it to both the fragment and vertex/tiler jobs.
       * TODO: if we want fine grained BO assignment we should pass
       * flags to this function and keep the read/write,
       * fragment/vertex+tiler pools separate.
       */
      VkResult result = panvk_priv_bo_create_labeled(
         pool->dev, bo_sz, pool->props.create_flags,
         VK_SYSTEM_ALLOCATION_SCOPE_DEVICE, pool->props.label, &bo);

      /* Pool allocations are indirect, meaning there's no VkResult returned
       * and no way for the caller to know why the device memory allocation
       * failed. We want to propagate host allocation failures, so set
       * errno to -ENOMEM if panvk_priv_bo_create() returns
       * VK_ERROR_OUT_OF_HOST_MEMORY.
       * We expect the caller to check the returned pointer and catch the
       * host allocation failure with a call to panvk_error(). */
      if (result == VK_ERROR_OUT_OF_HOST_MEMORY) {
         assert(bo == NULL);
         errno = -ENOMEM;
      } else if (result == VK_ERROR_DEVICE_LOST) {
         /* 内核设备已移除（panvk_kmod_error）：同样经 errno 带给调用方，
          * 由 panvk_error() 换成 VK_ERROR_DEVICE_LOST。不带出去时调用方
          * 只看到空指针，会报 VK_ERROR_OUT_OF_DEVICE_MEMORY */
         assert(bo == NULL);
         errno = -ENODEV;
      }
   }

   if (bo == NULL)
      return NULL;

#ifdef PAN_WDDM
   panvk_pool_poison_backing(pool, bo);
#endif

   if (pool->props.cache_unowned) {
      /* rk3588gpu-win：设备级无主池。块带池自己的一份引用，活块挂 live_bos；
       * 最后一个使用者 free 后移进 bo_pool 缓存（见 free_cached_mem）。 */
      list_addtail(&bo->node, &pool->live_bos);
   } else if (pool->props.owns_bos) {
      if (pan_kmod_bo_size(bo->bo) == pool->base.slab_size)
         list_addtail(&bo->node, &pool->bos);
      else
         list_addtail(&bo->node, &pool->big_bos);
      pool->bo_count++;
   }

   size_t new_remaining_size = pan_kmod_bo_size(bo->bo) - sz;
   size_t prev_remaining_size =
      pool->transient_bo
         ? pan_kmod_bo_size(pool->transient_bo->bo) - pool->transient_offset
         : 0;

   /* If there's less room in the new BO after the allocation, we stick to the
    * previous one. We also don't hold on BOs that are bigger than the pool
    * allocation granularity, to avoid memory fragmentation (retaining a big
    * BO which has just one tiny allocation active is not great). */
   if (prev_remaining_size < new_remaining_size &&
       (pool->props.owns_bos || bo_sz <= pool->base.slab_size ||
        pool->props.cache_unowned)) {
      if (!pool->props.owns_bos && !pool->props.cache_unowned) {
         /* 老语义的无主池换掉 transient：unref 可能取提交点快照（d3d12 队列链表
          * 锁），交给调用方在放掉 pool->lock 之后做。 */
         if (out_unref != NULL)
            *out_unref = pool->transient_bo;
         else
            panvk_priv_bo_unref(pool->transient_bo);
      }

      pool->transient_bo = bo;
      pool->transient_offset = 0;
   }

   return bo;
}

struct panvk_priv_mem
panvk_pool_alloc_mem(struct panvk_pool *pool, struct panvk_pool_alloc_info info)
{
   struct panvk_physical_device *pdev =
      to_panvk_physical_device(pool->dev->vk.physical);

   /* Make sure objects allocated from shared BOs are aligned on a cacheline. */
   if (!pool->props.owns_bos &&
       (pool->props.create_flags & PAN_KMOD_BO_FLAG_WB_MMAP)) {
      info.alignment =
         MAX2(pdev->vk.properties.nonCoherentAtomSize, info.alignment);
   }

   assert(info.alignment == util_next_power_of_two(info.alignment));

   /* rk3588gpu-win（UMC-KMOD.T564）：建 BO 前顺手回收延迟释放表里已到点的条目。
    * 必须在 pool->lock 之外：回收会做 VM UNMAP / DestroyAllocation2（进内核），
    * 原先是 panvk_priv_bo_create_labeled 在持有池锁的分配路径里调它。 */
   panvk_priv_bo_retire_flush(pool->dev);

   if (pool->props.needs_locking)
      simple_mtx_lock(&pool->lock);

   /* Find or create a suitable BO */
   struct panvk_priv_bo *bo = pool->transient_bo;
   struct panvk_priv_bo *old_transient = NULL;
   unsigned offset = ALIGN_POT(pool->transient_offset, info.alignment);

   /* If we don't fit, allocate a new backing */
   if (unlikely(bo == NULL || offset + info.size > pan_kmod_bo_size(bo->bo))) {
      bo = panvk_pool_alloc_backing(pool, info.size, &old_transient);
      offset = 0;
   }

   if (bo != NULL) {
      if (pool->transient_bo == bo)
         pool->transient_offset = offset + info.size;

      /* rk3588gpu-win：cache_unowned 池自己持一份引用，每次交给使用者都由
       * 使用者再持一份（不论它是不是当前 transient），free_mem 扣完最后一份
       * 使用者引用才把块收回缓存。老的无主池照旧只在 transient 上补引用。 */
      if (!pool->props.owns_bos &&
          (pool->props.cache_unowned || pool->transient_bo == bo))
         panvk_priv_bo_ref(bo);
   }

   uint32_t flags = 0;

   if (pool->props.owns_bos)
      flags |= PANVK_PRIV_MEM_OWNED_BY_POOL;
   else if (pool->props.cache_unowned)
      flags |= panvk_pool_cache_index(pool)
               << PANVK_PRIV_MEM_POOL_INDEX_SHIFT;

   assert(!((uintptr_t)bo & 7));
   assert(!(flags & ~7));

   struct panvk_priv_mem ret = {
      .bo = (uintptr_t)bo | flags,
      .offset = offset,
   };

   if (pool->props.needs_locking)
      simple_mtx_unlock(&pool->lock);

   if (old_transient != NULL)
      panvk_priv_bo_unref(old_transient);

   return ret;
}

static struct pan_ptr
panvk_pool_alloc_aligned(struct panvk_pool *pool, size_t sz, unsigned alignment)
{
   /* We just return the host/dev address, so callers can't
    * release the BO ref they acquired. */
   assert(pool->props.owns_bos);

   struct panvk_pool_alloc_info info = {
      .size = sz,
      .alignment = alignment,
   };
   struct panvk_priv_mem mem = panvk_pool_alloc_mem(pool, info);

   return (struct pan_ptr){
      .cpu = panvk_priv_mem_host_addr(mem),
      .gpu = panvk_priv_mem_dev_addr(mem),
   };
}
PAN_POOL_ALLOCATOR(struct panvk_pool, panvk_pool_alloc_aligned)

void
panvk_pool_init(struct panvk_pool *pool, struct panvk_device *dev,
                struct panvk_bo_pool *bo_pool,
                struct panvk_bo_pool *big_bo_pool,
                const struct panvk_pool_properties *props)
{
   memset(pool, 0, sizeof(*pool));
   pool->props = *props;
   simple_mtx_init(&pool->lock, mtx_plain);
   pan_pool_init(&pool->base, pool->props.slab_size);
   pool->dev = dev;
   pool->bo_pool = bo_pool;
   pool->big_bo_pool = big_bo_pool;

   list_inithead(&pool->bos);
   list_inithead(&pool->big_bos);
   list_inithead(&pool->live_bos);

   if (props->prealloc)
      panvk_pool_alloc_backing(pool, pool->base.slab_size, NULL);
}

/* rk3588gpu-win：大块 BO 缓存的高水位。big_bo 是池子的后备块（超过 slab_size
 * 的块，比如 TLS 池的一次性大块与拆段后的命令流块）：复用能省下建/映射开销，
 * 但不能无限囤积在 big_bo_pool->free_bos 里把显存与地址空间吃光（T490 的
 * test-backend-ops 反复造不同大小的大块）。超过「块数上限」或「总字节上限」
 * 的归还直接 unref 释放。512 MiB 够留住一两块 TLS 级别（152 MiB 级）的大块，
 * 16 块覆盖常见大小的复用；首窗剩余 VA 与显存都远超这个数 */
#define PANVK_BIG_BO_POOL_MAX_BOS   16u
#define PANVK_BIG_BO_POOL_MAX_BYTES (512ull * 1024 * 1024)

static void
panvk_big_bo_pool_return(struct panvk_bo_pool *bo_pool,
                         struct panvk_device *dev,
                         struct list_head *big_bos)
{
   uint32_t cached_bos = 0;
   uint64_t cached_bytes = 0;

   list_for_each_entry(struct panvk_priv_bo, bo, &bo_pool->free_bos, node) {
      cached_bos++;
      cached_bytes += pan_kmod_bo_size(bo->bo);
   }

   list_for_each_entry_safe(struct panvk_priv_bo, bo, big_bos, node) {
      const uint64_t sz = pan_kmod_bo_size(bo->bo);

      list_del(&bo->node);
      if (cached_bos < PANVK_BIG_BO_POOL_MAX_BOS &&
          cached_bytes + sz <= PANVK_BIG_BO_POOL_MAX_BYTES) {
         if (panvk_bo_pool_push(bo_pool, dev, bo)) {
            cached_bos++;
            cached_bytes += sz;
         }
      } else {
         panvk_priv_bo_unref(bo);
      }
   }
}

void
panvk_pool_reset(struct panvk_pool *pool)
{
   if (pool->props.cache_unowned) {
      /* rk3588gpu-win：设备级无主池的活块由池持一份引用、每个使用者各持一份，
       * 最后一个使用者释放时才进缓存（panvk_pool_free_cached_mem）。池复位时
       * 使用者（句柄）可能还活着，不能撤掉池那一份引用：块留在 live_bos，等使用者
       * 释放后再回收。真正拆池（panvk_pool_cleanup）时才清 live_bos。 */
      pool->bo_count = 0;
      pool->transient_bo = NULL;
      pool->transient_offset = 0;
      return;
   }

   if (pool->bo_pool) {
      /* 逐块归还并记下归还时刻的栅栏点快照（原先是 list_splicetail）。 */
      list_for_each_entry_safe(struct panvk_priv_bo, bo, &pool->bos, node) {
         list_del(&bo->node);
         panvk_bo_pool_push_limited(pool->bo_pool, pool->dev, bo);
      }
      list_inithead(&pool->bos);
   } else {
      list_for_each_entry_safe(struct panvk_priv_bo, bo, &pool->bos, node) {
         list_del(&bo->node);
         panvk_priv_bo_unref(bo);
      }
   }

   if (pool->big_bo_pool) {
      panvk_big_bo_pool_return(pool->big_bo_pool, pool->dev, &pool->big_bos);
      list_inithead(&pool->big_bos);
   } else {
      list_for_each_entry_safe(struct panvk_priv_bo, bo, &pool->big_bos, node) {
         list_del(&bo->node);
         panvk_priv_bo_unref(bo);
      }
   }

   if (!pool->props.owns_bos)
      panvk_priv_bo_unref(pool->transient_bo);

   pool->bo_count = 0;
   pool->transient_bo = NULL;
   pool->transient_offset = 0;
}

void
panvk_pool_cleanup(struct panvk_pool *pool)
{
   if (pool->props.cache_unowned) {
      /* 真正拆池（设备销毁）：撤掉池对 live_bos 的引用（使用者按契约此时已释放；
       * 若违约还有使用者引用，块留给最后一个使用者释放时进缓存，设备缓存清理时
       * 再销毁）。缓存里的块由 panvk_bo_pool_cleanup 单独释放。 */
      list_for_each_entry_safe(struct panvk_priv_bo, bo, &pool->live_bos,
                               node) {
         list_del(&bo->node);
         panvk_priv_bo_unref(bo);
      }
      list_inithead(&pool->live_bos);
      pool->bo_count = 0;
      pool->transient_bo = NULL;
      pool->transient_offset = 0;
      return;
   }
   panvk_pool_reset(pool);
}

void
panvk_pool_get_bo_handles(struct panvk_pool *pool, uint32_t *handles)
{
   unsigned idx = 0;

   list_for_each_entry(struct panvk_priv_bo, bo, &pool->bos, node)
      handles[idx++] = pan_kmod_bo_handle(bo->bo);

   list_for_each_entry(struct panvk_priv_bo, bo, &pool->big_bos, node)
      handles[idx++] = pan_kmod_bo_handle(bo->bo);
}

void
panvk_pool_flush_maps(struct panvk_pool *pool)
{
   /* Don't walk the buffers if we know the synchronization is not needed. */
   if (!(pool->props.create_flags & PAN_KMOD_BO_FLAG_WB_MMAP))
      return;

   list_for_each_entry(struct panvk_priv_bo, bo, &pool->bos, node)
      panvk_priv_bo_flush(bo, 0, bo->bo->size);

   list_for_each_entry(struct panvk_priv_bo, bo, &pool->big_bos, node)
      panvk_priv_bo_flush(bo, 0, bo->bo->size);
}

void
panvk_pool_invalidate_maps(struct panvk_pool *pool)
{
   /* Don't walk the buffers if we know the synchronization is not needed. */
   if (!(pool->props.create_flags & PAN_KMOD_BO_FLAG_WB_MMAP))
      return;

   list_for_each_entry(struct panvk_priv_bo, bo, &pool->bos, node)
      panvk_priv_bo_invalidate(bo, 0, bo->bo->size);

   list_for_each_entry(struct panvk_priv_bo, bo, &pool->big_bos, node)
      panvk_priv_bo_invalidate(bo, 0, bo->bo->size);
}
