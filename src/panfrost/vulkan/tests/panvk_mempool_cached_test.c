/*
 * Copyright (c) 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * cache_unowned 设备池（panvk_mempool.c 的接线）的主机单测。
 *
 * 核对（B4 的边界）：
 *   - 池持一份引用、每个使用者句柄各持一份：alloc 后 refcnt=2；同一块交两个
 *     句柄时为 3；第一个句柄释放只减引用、不回收，最后一个才移进 bo_pool 缓存；
 *   - 池 reset 后 live_bos 与池那一份引用保留：带未释放句柄 reset 再 free_mem
 *     时 remaining==1（只剩池）→ 块从 live_bos 摘下并入缓存（不是 0、不断言、
 *     不碰已摘链结点），bo_pool 的 free_bos/cached_meta 各一条；
 *   - reset 后再建块正常：transient 清空后下一次 alloc 新建一块，两块都在
 *     live_bos；
 *   - cleanup（真正拆池）撤掉池对 live_bos 的引用，但句柄还活着时块不销毁；
 *     此后句柄 free_mem 走 remaining==0 的异常拆除分支：计数放回 1 交 unref 销毁，
 *     不把零引用块塞进缓存、不碰链表结点；
 *   - 缓存借出看归还时的提交点快照（PAN_WDDM）：点没到不借出、新建一块；点到
 *     之后借出最早缓存的那块。
 *
 * 编译时直接带上 ../panvk_mempool.c，不建设备、不进内核：panvk_priv_bo 的
 * 创建/释放与 pan_kmod 的少量外部函数用本文件的桩（记录创建/销毁次数与指针），
 * 只保留池、引用计数、链表与缓存判定的真实代码。
 */
// 文档：VK-CMD-COMP

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "panvk_device.h"
#include "panvk_mempool.h"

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

/* ---- 假 panvk_priv_bo 与桩 ---- */

static unsigned created_bos;
static unsigned unref_calls;
static unsigned destroy_calls;
static struct panvk_priv_bo *destroyed[16];

/* 初始引用 1：池创建/借出后先算池自己那一份，alloc_mem 再给使用者加一份。 */
VkResult
panvk_priv_bo_create_labeled(struct panvk_device *dev, uint64_t size,
                             uint32_t flags, VkSystemAllocationScope scope,
                             const char *label,
                             struct panvk_priv_bo **out)
{
   struct panvk_priv_bo *bo = calloc(1, sizeof(*bo));
   struct pan_kmod_bo *kbo = calloc(1, sizeof(*kbo));

   (void)scope;
   if (bo == NULL || kbo == NULL) {
      free(bo);
      free(kbo);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }

   kbo->size = size;
   kbo->handle = 0x1000u + created_bos;
   kbo->flags = flags;

   bo->refcnt = 1;
   bo->dev = dev;
   bo->bo = kbo;
   bo->addr.dev = 0x10000000ull + (uint64_t)created_bos * 0x100000ull;
   bo->addr.host = NULL;
   bo->label = label;
   list_inithead(&bo->node);

   created_bos++;
   *out = bo;
   return VK_SUCCESS;
}

void
panvk_priv_bo_unref(struct panvk_priv_bo *bo)
{
   if (bo == NULL)
      return;

   unref_calls++;
   if (p_atomic_dec_return(&bo->refcnt) == 0) {
      if (destroy_calls < sizeof(destroyed) / sizeof(destroyed[0]))
         destroyed[destroy_calls] = bo;
      destroy_calls++;
      free(bo->bo);
      free(bo);
   }
}

/* panvk_priv_bo.c 不在本单测的链接里：提交点判读走 dev->gpu_points.done 的假回调
 * （与生产代码里 panvk_priv_bo_point_done 的对外语义一致）。 */
bool
panvk_priv_bo_point_done(struct panvk_device *dev, const void *key, uint64_t point)
{
   if (dev == NULL || dev->gpu_points.done == NULL)
      return true;
   return dev->gpu_points.done(dev->gpu_points.ctx, key, point);
}

void
panvk_priv_bo_flush(struct panvk_priv_bo *bo, size_t offset, size_t size)
{
   (void)bo;
   (void)offset;
   (void)size;
}

/* panvk_pool_alloc_mem 在池锁外调用它回收延迟释放表（panvk_priv_bo.c 不在本单测
 * 的链接里）；桩只计数。 */
static unsigned retire_flush_calls;

void
panvk_priv_bo_retire_flush(struct panvk_device *dev)
{
   (void)dev;
   retire_flush_calls++;
}

void
panvk_priv_bo_invalidate(struct panvk_priv_bo *bo, size_t offset, size_t size)
{
   (void)bo;
   (void)offset;
   (void)size;
}

#ifdef PAN_WDDM
uint32_t
pan_wddm_kmod_coherency_diag(const struct pan_kmod_dev *dev)
{
   (void)dev;
   return 0;
}
#endif

/* ---- 假设备与池搭建 ---- */

static struct panvk_physical_device fake_pdev;
static struct pan_kmod_vm fake_vm;

static struct panvk_device *
fake_dev_new(void)
{
   struct panvk_device *dev = calloc(1, sizeof(*dev));

   assert(dev != NULL);
   memset(&fake_pdev, 0, sizeof(fake_pdev));
   memset(&fake_vm, 0, sizeof(fake_vm));
   fake_vm.pgsize_bitmap = 1ull << 12; /* 4 KiB 页 */

   dev->vk.physical = &fake_pdev.vk;
   dev->kmod.vm = &fake_vm;

   panvk_bo_pool_init(&dev->mempools.rw_bo_pool);
   dev->mempools.rw_bo_pool.max_bos = 16;
   dev->mempools.rw_bo_pool.max_bytes = 64ull * 1024 * 1024;

   struct panvk_pool_properties props = {
      .create_flags = 0,
      .slab_size = 0x4000,
      .label = "Device RW cached memory pool",
      .owns_bos = false,
      .needs_locking = true,
      .prealloc = false,
      .cache_unowned = true,
   };

   panvk_pool_init(&dev->mempools.rw, dev, &dev->mempools.rw_bo_pool, NULL,
                   &props);
   return dev;
}

static void
fake_dev_free(struct panvk_device *dev)
{
   panvk_pool_cleanup(&dev->mempools.rw);
   panvk_bo_pool_cleanup(&dev->mempools.rw_bo_pool);
   free(dev);
}

static void
reset_counters(void)
{
   created_bos = 0;
   unref_calls = 0;
   destroy_calls = 0;
   retire_flush_calls = 0;
   memset(destroyed, 0, sizeof(destroyed));
}

static bool
live_has(struct panvk_pool *pool, struct panvk_priv_bo *want)
{
   list_for_each_entry(struct panvk_priv_bo, bo, &pool->live_bos, node)
      if (bo == want)
         return true;
   return false;
}

static unsigned
live_count(struct panvk_pool *pool)
{
   return list_length(&pool->live_bos);
}

#ifdef PAN_WDDM
static struct panvk_bo_pool_entry *
cache_entry_for(struct panvk_bo_pool *bo_pool, struct panvk_priv_bo *want)
{
   list_for_each_entry(struct panvk_bo_pool_entry, e, &bo_pool->cached_meta,
                       node)
      if (e->bo == want)
         return e;
   return NULL;
}
#endif

static struct panvk_priv_mem
alloc_mem(struct panvk_pool *pool, size_t size)
{
   struct panvk_pool_alloc_info info = {
      .size = size,
      .alignment = 64,
   };

   return panvk_pool_alloc_mem(pool, info);
}

/* ---- 用例 1：reset 后 free_mem 入缓存，借出复用；最后拆池销毁 ---- */
static void
test_reset_then_free_caches_and_reuses(void)
{
   struct panvk_device *dev;
   struct panvk_pool *pool;
   struct panvk_priv_bo *bo1, *bo2;
   struct panvk_priv_mem mem1, mem2;

   reset_counters();
   dev = fake_dev_new();
   pool = &dev->mempools.rw;

   mem1 = alloc_mem(pool, 0x100);
   bo1 = panvk_priv_mem_bo(mem1);
   CHECK(retire_flush_calls >= 1,
         "alloc flushes the retire table (moved out of the pool lock)");
   CHECK(bo1 != NULL, "alloc returns a BO");
   CHECK(panvk_priv_mem_flags(mem1) ==
            (PANVK_DEV_MEMPOOL_RW << PANVK_PRIV_MEM_POOL_INDEX_SHIFT),
         "handle carries the RW device pool index");
   CHECK(p_atomic_read(&bo1->refcnt) == 2, "pool + one handle = 2 refs (%" PRIu64
                                            ")",
         p_atomic_read(&bo1->refcnt));
   CHECK(live_count(pool) == 1 && live_has(pool, bo1),
         "live block is on live_bos");
   CHECK(created_bos == 1, "one BO created");

   /* 池复位：句柄还活着，不能撤池那份引用、不能摘 live_bos 的结点 */
   panvk_pool_reset(pool);
   CHECK(live_count(pool) == 1 && live_has(pool, bo1),
         "reset keeps the live block on live_bos while a handle is alive");
   CHECK(p_atomic_read(&bo1->refcnt) == 2,
         "reset keeps the pool reference");
   CHECK(pool->transient_bo == NULL, "reset clears the transient BO");

   /* 句柄释放：remaining==1（只剩池）→ 块摘下 live_bos 并入缓存 */
   panvk_pool_free_mem(&mem1);
   CHECK(panvk_priv_mem_bo(mem1) == NULL && mem1.bo == 0,
         "free_mem zeroes the handle");
   CHECK(p_atomic_read(&bo1->refcnt) == 1,
         "only the pool reference is left after both handles are gone");
   CHECK(destroy_calls == 0 && unref_calls == 0,
         "cached block is not unreffed or destroyed");
   CHECK(live_count(pool) == 0, "cached block left live_bos");
   CHECK(list_length(&pool->bo_pool->free_bos) == 1,
         "cached block is on bo_pool free_bos");
   CHECK(pool->bo_pool->free_bos.next->prev == &pool->bo_pool->free_bos,
         "free_bos list stays consistent");
#ifdef PAN_WDDM
   CHECK(cache_entry_for(pool->bo_pool, bo1) != NULL,
         "cache metadata entry recorded for the cached block");
#endif

   /* 下一次同尺寸请求从缓存借出同一块，引用回到 2，重新挂 live_bos */
   mem2 = alloc_mem(pool, 0x100);
   bo2 = panvk_priv_mem_bo(mem2);
   CHECK(bo2 == bo1, "cached block is reused by the next allocation");
   CHECK(created_bos == 1, "no new BO created on cache hit");
   CHECK(p_atomic_read(&bo1->refcnt) == 2, "reused block back to 2 refs");
   CHECK(list_length(&pool->bo_pool->free_bos) == 0,
         "free_bos empty after lending the block");
#ifdef PAN_WDDM
   CHECK(list_is_empty(&pool->bo_pool->cached_meta),
         "cached_meta empty after lending the block");
#endif
   CHECK(live_count(pool) == 1 && live_has(pool, bo1),
         "reused block added back to live_bos");

   panvk_pool_free_mem(&mem2);
   CHECK(list_length(&pool->bo_pool->free_bos) == 1,
         "second free returns the block to the cache again");

   /* 设备拆池：缓存里的块由 bo_pool cleanup 释放（池引用计数已为 1） */
   fake_dev_free(dev);
   CHECK(destroy_calls == 1 && destroyed[0] == bo1,
         "bo_pool cleanup destroys the cached block once");
   CHECK(unref_calls == 1, "one unref for the cached block");
}

/* ---- 用例 2：reset+cleanup 后句柄才释放 → 走销毁、不塞缓存 ---- */
static void
test_cleanup_with_live_handle_then_free_destroys(void)
{
   struct panvk_device *dev;
   struct panvk_pool *pool;
   struct panvk_priv_bo *bo1;
   struct panvk_priv_mem mem1;

   reset_counters();
   dev = fake_dev_new();
   pool = &dev->mempools.rw;

   mem1 = alloc_mem(pool, 0x100);
   bo1 = panvk_priv_mem_bo(mem1);
   CHECK(bo1 != NULL && p_atomic_read(&bo1->refcnt) == 2,
         "alloc gives pool + handle refs");

   panvk_pool_reset(pool);
   CHECK(live_count(pool) == 1, "reset keeps the live block");

   /* 异常顺序：池先 cleanup，撤掉池那份引用；句柄还活着 */
   panvk_pool_cleanup(pool);
   CHECK(live_count(pool) == 0, "cleanup empties live_bos");
   CHECK(p_atomic_read(&bo1->refcnt) == 1,
         "cleanup drops only the pool reference while the handle lives");
   CHECK(destroy_calls == 0 && unref_calls == 1,
         "cleanup unrefs only the pool reference, no destroy with a live handle");
   CHECK(list_is_empty(&pool->bo_pool->free_bos),
         "cleanup does not put a live block into the cache");

   /* 之后句柄 free_mem：remaining==0 → 把计数放回 1 交 unref 做最后销毁，
    * 不碰已摘链的结点、不把零引用块塞回缓存 */
   panvk_pool_free_mem(&mem1);
   CHECK(unref_calls == 2, "last handle releases via one more unref");
   CHECK(destroy_calls == 1 && destroyed[0] == bo1,
         "the block is destroyed through the unref path");
   CHECK(list_is_empty(&pool->bo_pool->free_bos),
         "zero-ref block is not pushed into the cache");
   CHECK(pool->bo_pool->free_bos.next == &pool->bo_pool->free_bos &&
            pool->bo_pool->free_bos.prev == &pool->bo_pool->free_bos,
         "free_bos list untouched and consistent");
#ifdef PAN_WDDM
   CHECK(list_is_empty(&pool->bo_pool->cached_meta),
         "no cache metadata entry for a destroyed block");
#endif

   /* bo_pool cleanup 时没有东西可再释放 */
   fake_dev_free(dev);
   CHECK(destroy_calls == 1 && unref_calls == 2,
         "pool cleanup at device destroy adds no extra release");
}

/* ---- 用例 3：reset 后再建块正常，活块都留在 live_bos ---- */
static void
test_reset_then_alloc_new_block(void)
{
   struct panvk_device *dev;
   struct panvk_pool *pool;
   struct panvk_priv_bo *bo1, *bo2;
   struct panvk_priv_mem mem1, mem2;

   reset_counters();
   dev = fake_dev_new();
   pool = &dev->mempools.rw;

   mem1 = alloc_mem(pool, 0x100);
   bo1 = panvk_priv_mem_bo(mem1);
   panvk_pool_reset(pool);

   mem2 = alloc_mem(pool, 0x200);
   bo2 = panvk_priv_mem_bo(mem2);
   CHECK(bo2 != NULL && bo2 != bo1,
         "allocation after reset creates a new block");
   CHECK(created_bos == 2, "two BOs created in total");
   CHECK(live_count(pool) == 2 && live_has(pool, bo1) && live_has(pool, bo2),
         "old live handle and new block both stay on live_bos");
   CHECK(p_atomic_read(&bo1->refcnt) == 2 &&
            p_atomic_read(&bo2->refcnt) == 2,
         "each block has pool + handle references");

   panvk_pool_free_mem(&mem1);
   panvk_pool_free_mem(&mem2);
   CHECK(list_length(&pool->bo_pool->free_bos) == 2,
         "both handles freed into the cache");
   CHECK(live_count(pool) == 0, "live_bos empty after both frees");

   fake_dev_free(dev);
   CHECK(destroy_calls == 2, "both cached blocks destroyed at device destroy");
}

/* ---- 用例 4：同一块两个句柄，先释放一个不回收 ---- */
static void
test_two_handles_one_block(void)
{
   struct panvk_device *dev;
   struct panvk_pool *pool;
   struct panvk_priv_bo *bo;
   struct panvk_priv_mem mem_a, mem_b;

   reset_counters();
   dev = fake_dev_new();
   pool = &dev->mempools.rw;

   mem_a = alloc_mem(pool, 0x100);
   mem_b = alloc_mem(pool, 0x100);
   bo = panvk_priv_mem_bo(mem_a);
   CHECK(panvk_priv_mem_bo(mem_b) == bo, "two small allocs share one block");
   CHECK(p_atomic_read(&bo->refcnt) == 3, "pool + two handles = 3 refs (%" PRIu64
                                           ")",
         p_atomic_read(&bo->refcnt));
   CHECK(live_count(pool) == 1, "shared block listed once on live_bos");

   panvk_pool_free_mem(&mem_a);
   CHECK(p_atomic_read(&bo->refcnt) == 2,
         "first handle release leaves pool + second handle");
   CHECK(list_is_empty(&pool->bo_pool->free_bos),
         "block is not cached while a handle still lives");
   CHECK(live_count(pool) == 1, "block stays on live_bos");

   panvk_pool_free_mem(&mem_b);
   CHECK(p_atomic_read(&bo->refcnt) == 1, "only pool reference remains");
   CHECK(list_length(&pool->bo_pool->free_bos) == 1,
         "last handle release caches the block");
   CHECK(live_count(pool) == 0, "block left live_bos");

   fake_dev_free(dev);
   CHECK(destroy_calls == 1, "cached block destroyed once at device destroy");
}

#ifdef PAN_WDDM
/* ---- 用例 5：缓存借出看归还时的提交点快照 ---- */
static uint64_t fake_gpu_value;
static const void *const FAKE_POINT_KEY = (const void *)0x1000;

static unsigned
fake_gpu_points(void *ctx, void *out, unsigned max)
{
   struct panvk_retire_point *points = out;

   (void)ctx;
   if (max < 1)
      return 0;
   points[0].key = FAKE_POINT_KEY;
   points[0].point = 5;
   return 1;
}

static bool
fake_gpu_done(void *ctx, const void *key, uint64_t point)
{
   (void)ctx;
   (void)key;
   return fake_gpu_value >= point;
}

static void
test_cache_snapshot_blocks_until_point_done(void)
{
   struct panvk_device *dev;
   struct panvk_pool *pool;
   struct panvk_priv_bo *bo1, *bo2, *bo3;
   struct panvk_priv_mem mem1, mem2, mem3;

   reset_counters();
   fake_gpu_value = 4; /* 点 5 还没到 */
   dev = fake_dev_new();
   pool = &dev->mempools.rw;
   dev->gpu_points.ctx = NULL;
   dev->gpu_points.points = fake_gpu_points;
   dev->gpu_points.done = fake_gpu_done;

   mem1 = alloc_mem(pool, 0x100);
   bo1 = panvk_priv_mem_bo(mem1);
   panvk_pool_reset(pool);
   panvk_pool_free_mem(&mem1);

   struct panvk_bo_pool_entry *e =
      cache_entry_for(pool->bo_pool, bo1);
   CHECK(e != NULL && e->n_points == 1 && e->points[0].point == 5,
         "cache entry snapshots the submitted point");

   /* 点没到：同尺寸请求不能把还在被 GPU 读的块借出去，新建一块 */
   mem2 = alloc_mem(pool, 0x100);
   bo2 = panvk_priv_mem_bo(mem2);
   CHECK(bo2 != NULL && bo2 != bo1, "unfinished block is not lent out");
   CHECK(created_bos == 2, "new block allocated while the cached one waits");
   CHECK(cache_entry_for(pool->bo_pool, bo1) != NULL,
         "unfinished block stays in the cache");
   panvk_pool_free_mem(&mem2);
   CHECK(list_length(&pool->bo_pool->free_bos) == 2,
         "both blocks now cached with snapshots");

   /* 点到了：下一次请求借出最早缓存的那块 */
   fake_gpu_value = 5;
   mem3 = alloc_mem(pool, 0x100);
   bo3 = panvk_priv_mem_bo(mem3);
   CHECK(bo3 == bo1, "finished cached block is lent out after the point");
   CHECK(created_bos == 2, "no new BO created after the point is reached");

   panvk_pool_free_mem(&mem3);
   fake_dev_free(dev);
   CHECK(destroy_calls == 2, "both cached blocks destroyed at device destroy");
}
#endif

int
main(void)
{
   test_reset_then_free_caches_and_reuses();
   test_cleanup_with_live_handle_then_free_destroys();
   test_reset_then_alloc_new_block();
   test_two_handles_one_block();
#ifdef PAN_WDDM
   test_cache_snapshot_blocks_until_point_done();
#endif

   if (failures != 0) {
      printf("panvk_mempool_cached: %d check(s) failed\n", failures);
      return 1;
   }

   printf("panvk_mempool_cached: all checks ok\n");
   return 0;
}
