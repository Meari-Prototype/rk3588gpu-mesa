/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * BO 缓存的取出与过期淘汰的 PC 单测（meson test，仅 x64 host）。
 *
 * 判定与驱动共用一份：pan_bo.h 的 panfrost_bo_cache_entry_action /
 * panfrost_bo_cache_miss_from_scan / panfrost_bo_cache_evict_action /
 * panfrost_bo_cache_all_evict_can_free，pan_bo.c 的遍历逐个调它们。取出的循环
 * 本身（panfrost_bo_cache_fetch_core）在第 8 节用假后端驱动，pan_bo.c 调同一份。
 *
 * "GPU 用完没有"的口径：Windows 上读 BO 访问记录里各上下文提交栅栏的 CPU 可读值
 * （pan_bo_sync.h），都到点才算空闲；Linux 后端走 WAIT_BO。测试里的假后端用一个
 * 可控的 fence 值：
 *
 *   完成点 completed >= 这块 BO 记录的写点 write_point  → 空闲
 *   否则 → 忙，不能交出去
 *
 * 批次序列按开发板取值建模：0x10000、0x8000、0x1000、0x22000 四种大小，提交后
 * 立刻放进缓存（GPU 还在用），下一批 0.5 ms 后就来取，GPU 约 1.6 ms 后才完成。
 * 修好前非阻塞取不中就新建；修好后在"仍有合适的块但忙"时做一次有界等待再取。
 * 开发板窗口：35 秒新建 13,591 块、提交 5,576 批
 * 文档：D3D-GAL-PANF
 */

#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "pan_batch_mem.h"
#include "pan_bo.h"

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

/* ---- 1. 取出判定：尺寸、标志、空闲三者 ---- */

static void
test_entry_action(void)
{
   static const size_t board_sizes[] = { 0x1000, 0x8000, 0x10000, 0x22000 };

   for (unsigned i = 0; i < sizeof(board_sizes) / sizeof(board_sizes[0]); i++) {
      size_t size = board_sizes[i];

      /* 同尺寸、同标志、空闲 → 取 */
      CHECK(panfrost_bo_cache_entry_action(size, 0x3, size, 0x3, true) ==
            PANFROST_BO_CACHE_ENTRY_TAKE);

      /* 同尺寸、同标志、仍忙 → 不能交出去 */
      CHECK(panfrost_bo_cache_entry_action(size, 0x3, size, 0x3, false) ==
            PANFROST_BO_CACHE_ENTRY_BUSY);

      /* 小一号的块不够用 */
      if (size > 0x1000)
         CHECK(panfrost_bo_cache_entry_action(size / 2, 0x3, size, 0x3,
                                              true) ==
               PANFROST_BO_CACHE_ENTRY_SKIP_SIZE);

      /* 大小够但标志不同 */
      CHECK(panfrost_bo_cache_entry_action(size, 0x1, size, 0x3, true) ==
            PANFROST_BO_CACHE_ENTRY_SKIP_FLAGS);

      /* 更大的块可以用 */
      if (size < 0x22000)
         CHECK(panfrost_bo_cache_entry_action(0x22000, 0x3, size, 0x3,
                                              true) ==
               PANFROST_BO_CACHE_ENTRY_TAKE);
   }
}

/* ---- 2. 未中原因的分类 ---- */

static void
test_miss_reason(void)
{
   struct panfrost_bo_cache_scan scan;

   memset(&scan, 0, sizeof(scan));
   CHECK(panfrost_bo_cache_miss_from_scan(&scan) ==
         PANFROST_BO_CACHE_MISS_BUCKET_EMPTY);

   /* 只有不够大的块 */
   scan.entries = 2;
   scan.too_small = 2;
   CHECK(panfrost_bo_cache_miss_from_scan(&scan) ==
         PANFROST_BO_CACHE_MISS_OTHER);

   /* 有够大的块但标志不符 */
   scan.wrong_flags = 1;
   CHECK(panfrost_bo_cache_miss_from_scan(&scan) ==
         PANFROST_BO_CACHE_MISS_FLAGS);

   /* 同时有合适但忙的块：忙优先，只有这一种值得等 */
   scan.busy = 1;
   CHECK(panfrost_bo_cache_miss_from_scan(&scan) ==
         PANFROST_BO_CACHE_MISS_BUSY);
   CHECK(panfrost_bo_cache_miss_can_wait(PANFROST_BO_CACHE_MISS_BUSY));
   CHECK(!panfrost_bo_cache_miss_can_wait(PANFROST_BO_CACHE_MISS_FLAGS));
   CHECK(!panfrost_bo_cache_miss_can_wait(
      PANFROST_BO_CACHE_MISS_BUCKET_EMPTY));
   CHECK(!panfrost_bo_cache_miss_can_wait(PANFROST_BO_CACHE_MISS_OTHER));
}

/* ---- 3. 过期淘汰：只释放空闲块 ---- */

static void
test_evict_stale(void)
{
   /* 最近 2 秒用过：留（含 1 秒 + 2 秒整秒余量的口径） */
   CHECK(!panfrost_bo_cache_is_stale(100, 99));
   CHECK(!panfrost_bo_cache_is_stale(100, 98));
   CHECK(panfrost_bo_cache_is_stale(100, 97));
   CHECK(panfrost_bo_cache_evict_action(100, 98, true) ==
         PANFROST_BO_CACHE_KEEP_RECENT);
   CHECK(panfrost_bo_cache_evict_action(100, 98, false) ==
         PANFROST_BO_CACHE_KEEP_RECENT);

   /* 过期且 GPU 还在用：留 */
   CHECK(panfrost_bo_cache_evict_action(100, 97, false) ==
         PANFROST_BO_CACHE_KEEP_BUSY);

   /* 过期且空闲：释放 */
   CHECK(panfrost_bo_cache_evict_action(100, 97, true) ==
         PANFROST_BO_CACHE_FREE);

   /* 按 LRU 顺序走一遍驱动里的循环：年轻的直接停，过期的忙的留下，空闲的放 */
   {
      struct {
         int64_t last_used;
         bool idle;
      } lru[] = {
         { 90, true },  /* 10 秒、空闲 → 释放 */
         { 95, false }, /* 5 秒、忙 → 留下 */
         { 96, true },  /* 4 秒、空闲 → 释放 */
         { 99, true },  /* 1 秒，年轻 → 停 */
      };
      unsigned freed = 0, kept_busy = 0;
      bool stopped = false;

      for (unsigned i = 0; i < sizeof(lru) / sizeof(lru[0]); i++) {
         enum panfrost_bo_cache_evict_action action =
            panfrost_bo_cache_evict_action(100, lru[i].last_used, lru[i].idle);

         if (action == PANFROST_BO_CACHE_KEEP_RECENT) {
            stopped = true;
            break;
         }

         if (action == PANFROST_BO_CACHE_KEEP_BUSY)
            kept_busy++;
         else
            freed++;
      }

      CHECK(stopped && freed == 2 && kept_busy == 1);
   }

   /* 全部淘汰：设备销毁时可以放忙的，分配失败时只放空闲的 */
   CHECK(panfrost_bo_cache_all_evict_can_free(true, false));
   CHECK(!panfrost_bo_cache_all_evict_can_free(false, false));
   CHECK(panfrost_bo_cache_all_evict_can_free(true, true));
   CHECK(panfrost_bo_cache_all_evict_can_free(false, true));
}

/* ---- 4. "提交后放入、下一批取出"的批次序列 ---- */

#define FAKE_MAX_BOS 256
#define FAKE_BATCHES 12

struct fake_bo {
   size_t size;
   uint32_t flags;
   uint64_t write_point; /* 提交时的 GPU 写点（监视栅栏值） */
   bool cached;
   bool offered; /* 让出过、取出时要先收回 */
   bool reclaim_fails;
   unsigned id;
};

struct fake_cache {
   struct fake_bo *bos[FAKE_MAX_BOS];
   unsigned count;
   unsigned next_id;
   unsigned frees;
   unsigned reclaims;
   unsigned reclaim_failures;
};

struct fake_gpu {
   uint64_t completed; /* 监视栅栏的 CPU 可读值：GPU 已完成到这一点 */
   uint64_t submitted; /* 已提交的最大点 */
   unsigned waits;     /* 有界等待的次数 */
};

static bool
fake_bo_idle(const struct fake_bo *bo, const struct fake_gpu *gpu)
{
   return gpu->completed >= bo->write_point;
}

static struct fake_bo *
fake_alloc(unsigned *new_count)
{
   static struct fake_bo pool[FAKE_MAX_BOS];
   static unsigned used;

   if (used >= FAKE_MAX_BOS)
      return NULL;

   struct fake_bo *bo = &pool[used];
   memset(bo, 0, sizeof(*bo));
   bo->id = used++;
   (*new_count)++;
   return bo;
}

static void
fake_put(struct fake_cache *cache, struct fake_bo *bo)
{
   bo->cached = true;
   cache->bos[cache->count++] = bo;
}

/* 与 pan_bo.c 的 panfrost_bo_cache_fetch 同一套判定；allow_wait 对应修好后的
 * 有界等待。返回取到的块，取不中回 NULL（调用方新建）。 */
static struct fake_bo *
fake_fetch(struct fake_cache *cache, struct fake_gpu *gpu, size_t size,
           uint32_t flags, bool allow_wait)
{
   struct panfrost_bo_cache_scan scan;
   struct fake_bo *busy = NULL;

   memset(&scan, 0, sizeof(scan));

   for (unsigned i = 0; i < cache->count; i++) {
      struct fake_bo *bo = cache->bos[i];
      enum panfrost_bo_cache_entry_action action =
         panfrost_bo_cache_entry_action(bo->size, bo->flags, size, flags,
                                        fake_bo_idle(bo, gpu));

      scan.entries++;

      if (action == PANFROST_BO_CACHE_ENTRY_SKIP_SIZE) {
         scan.too_small++;
         continue;
      }
      if (action == PANFROST_BO_CACHE_ENTRY_SKIP_FLAGS) {
         scan.wrong_flags++;
         continue;
      }
      if (action == PANFROST_BO_CACHE_ENTRY_BUSY) {
         scan.busy++;
         busy = bo;
         break;
      }

      /* 命中：取出前先收回让出过的块。收回失败就释放并继续找。 */
      if (bo->offered) {
         cache->reclaims++;
         if (bo->reclaim_fails) {
            cache->reclaim_failures++;
            cache->frees++;
            bo->cached = false;
            memmove(&cache->bos[i], &cache->bos[i + 1],
                    (cache->count - i - 1) * sizeof(cache->bos[0]));
            cache->count--;
            i--;
            continue;
         }
      }

      bo->cached = false;
      memmove(&cache->bos[i], &cache->bos[i + 1],
              (cache->count - i - 1) * sizeof(cache->bos[0]));
      cache->count--;
      return bo;
   }

   /* 未中。只有"有合适的块但忙"值得等：假后端把监视栅栏推到写点，模拟
    * GPU 在等待上限内完成。超时不推进，直接落到新建。 */
   if (allow_wait && busy &&
       panfrost_bo_cache_miss_can_wait(
          panfrost_bo_cache_miss_from_scan(&scan))) {
      gpu->waits++;
      gpu->completed = busy->write_point;

      for (unsigned i = 0; i < cache->count; i++) {
         struct fake_bo *bo = cache->bos[i];

         if (bo != busy)
            continue;

         if (bo->offered) {
            cache->reclaims++;
            if (bo->reclaim_fails) {
               cache->reclaim_failures++;
               cache->frees++;
               bo->cached = false;
               memmove(&cache->bos[i], &cache->bos[i + 1],
                       (cache->count - i - 1) * sizeof(cache->bos[0]));
               cache->count--;
               return NULL;
            }
         }

         bo->cached = false;
         memmove(&cache->bos[i], &cache->bos[i + 1],
                 (cache->count - i - 1) * sizeof(cache->bos[0]));
         cache->count--;
         return bo;
      }
   }

   return NULL;
}

static void
run_batch_sequence(bool allow_wait, unsigned *new_after_first,
                   unsigned *new_total, unsigned *waits)
{
   static const size_t sizes[] = { 0x10000, 0x8000, 0x1000, 0x22000 };
   static struct fake_cache cache;
   static struct fake_gpu gpu;
   static struct fake_bo *live[sizeof(sizes) / sizeof(sizes[0])];

   memset(&cache, 0, sizeof(cache));
   memset(&gpu, 0, sizeof(gpu));

   *new_after_first = 0;
   *new_total = 0;

   for (unsigned batch = 0; batch < FAKE_BATCHES; batch++) {
      unsigned new_this_batch = 0;

      for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
         struct fake_bo *bo =
            fake_fetch(&cache, &gpu, sizes[i], 0x3, allow_wait);

         if (!bo) {
            bo = fake_alloc(&new_this_batch);
            CHECK(bo != NULL);
            if (!bo)
               return;
            bo->size = sizes[i];
            bo->flags = 0x3;
         }
         live[i] = bo;
      }

      *new_total += new_this_batch;
      if (batch > 0)
         *new_after_first += new_this_batch;

      /* 提交：GPU 写点前进，但完成点还没到（开发板约 1.6 ms 后才完成）。
       * 批一结束就 cleanup → BO 放回缓存，此时 GPU 还在用。 */
      for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
         live[i]->write_point = ++gpu.submitted;
         fake_put(&cache, live[i]);
      }
   }

   *waits = gpu.waits;
}

static void
test_batch_sequence(void)
{
   unsigned new_after_first, new_total, waits;

   /* 修好前：非阻塞取不中就新建，稳态每批 3～4 块新建，缓存里的块永远
    * 等到过期淘汰。 */
   run_batch_sequence(false, &new_after_first, &new_total, &waits);
   CHECK(new_after_first == (FAKE_BATCHES - 1) * 4);
   CHECK(new_total == FAKE_BATCHES * 4);
   CHECK(waits == 0);

   /* 修好后：第一批新建 4 块，之后每批的每块都在"合适的块但忙"上等一次再取
    * （等的是上一批对应那块），稳态每批 0 新建，只用缓存。 */
   run_batch_sequence(true, &new_after_first, &new_total, &waits);
   CHECK(new_total == 4);
   CHECK(new_after_first == 0);
   CHECK(waits == (FAKE_BATCHES - 1) * 4);
}

/* ---- 5. 让出过的块取出先收回 ---- */

static void
test_reclaim_on_fetch(void)
{
   struct fake_cache cache;
   struct fake_gpu gpu;
   struct fake_bo first, second;

   memset(&cache, 0, sizeof(cache));
   memset(&gpu, 0, sizeof(gpu));
   memset(&first, 0, sizeof(first));
   memset(&second, 0, sizeof(second));

   first.size = second.size = 0x10000;
   first.flags = second.flags = 0x3;
   first.offered = second.offered = true;
   first.reclaim_fails = true; /* 收回失败 → 释放并继续找 */
   second.reclaim_fails = false;

   fake_put(&cache, &first);
   fake_put(&cache, &second);

   struct fake_bo *bo = fake_fetch(&cache, &gpu, 0x10000, 0x3, false);

   /* 第一块收回失败被释放，第二块收回成功可用 */
   CHECK(bo == &second);
   CHECK(cache.reclaims == 2 && cache.reclaim_failures == 1);
   CHECK(cache.frees == 1 && cache.count == 0);
   CHECK(!first.cached && !second.cached);

   /* make_unevictable 回 true 的那块可用；没让出过的块不调收回 */
   memset(&cache, 0, sizeof(cache));
   memset(&gpu, 0, sizeof(gpu));
   memset(&first, 0, sizeof(first));
   first.size = 0x1000;
   first.flags = 0x3;
   fake_put(&cache, &first);
   bo = fake_fetch(&cache, &gpu, 0x1000, 0x3, false);
   CHECK(bo == &first && cache.reclaims == 0);
}

/* ---- 6. 放入判定：超过上限的块不进缓存 ---- */

/* 与 pan_bo.c 的 panfrost_bo_cache_put 同一套判定：超过上限的块不进缓存，由
 * 调用方销毁（返回 false）；其余进缓存并让出。 */
static bool
fake_put_checked(struct fake_cache *cache, struct fake_bo *bo,
                 uint64_t max_bytes)
{
   if (panfrost_bo_cache_put_action(bo->size, max_bytes) ==
       PANFROST_BO_CACHE_PUT_FREE_LARGE) {
      cache->frees++;
      return false;
   }

   bo->offered = true;
   fake_put(cache, bo);
   return true;
}

static void
test_put_action(void)
{
   const uint64_t def = PANFROST_BO_CACHE_MAX_BYTES_DEFAULT;
   bool bad = false;

   CHECK(def == 256ull * 1024 * 1024);

   /* 开发板实测的大小：16383×16384 的 RGBA8 图像 BO 1073741824 字节（从缓存
    * 取出、收回为 DISCARDED 的两块）；缓存里留着的 536870912 字节的块。两者
    * 都超过上限，不进缓存。 */
   CHECK(panfrost_bo_cache_put_action(1073741824ull, def) ==
         PANFROST_BO_CACHE_PUT_FREE_LARGE);
   CHECK(panfrost_bo_cache_put_action(536870912ull, def) ==
         PANFROST_BO_CACHE_PUT_FREE_LARGE);

   /* 同一份日志里取不中的大小 8388608、16777216、33554432、67108864，以及
    * 批池的 4096、32768、65536：照旧进缓存 */
   static const uint64_t cached_sizes[] = {
      4096, 32768, 65536, 0x22000, 8323072, 8388608, 16777216, 33554432,
      67108864,
   };

   for (unsigned i = 0; i < sizeof(cached_sizes) / sizeof(cached_sizes[0]); i++)
      CHECK(panfrost_bo_cache_put_action(cached_sizes[i], def) ==
            PANFROST_BO_CACHE_PUT_CACHE);

   /* 边界：等于上限进缓存，多一页不进 */
   CHECK(panfrost_bo_cache_put_action(def, def) == PANFROST_BO_CACHE_PUT_CACHE);
   CHECK(panfrost_bo_cache_put_action(def + 4096, def) ==
         PANFROST_BO_CACHE_PUT_FREE_LARGE);

   /* 上限 0 = 不设上限 */
   CHECK(panfrost_bo_cache_put_action(1073741824ull, 0) ==
         PANFROST_BO_CACHE_PUT_CACHE);
   CHECK(panfrost_bo_cache_put_action(UINT64_MAX, 0) ==
         PANFROST_BO_CACHE_PUT_CACHE);

   /* 环境变量的取值：没设、空串用缺省值；十进制与 0x 十六进制；前导 0 按
    * 十进制；不是大小的取值用缺省值并报告 */
   CHECK(panfrost_bo_cache_parse_max_bytes(NULL, &bad) == def && !bad);
   CHECK(panfrost_bo_cache_parse_max_bytes("", &bad) == def && !bad);
   CHECK(panfrost_bo_cache_parse_max_bytes("0", &bad) == 0 && !bad);
   CHECK(panfrost_bo_cache_parse_max_bytes("1073741824", &bad) ==
         1073741824ull && !bad);
   CHECK(panfrost_bo_cache_parse_max_bytes("0x40000000", &bad) ==
         1073741824ull && !bad);
   CHECK(panfrost_bo_cache_parse_max_bytes("0100000", &bad) == 100000 && !bad);
   CHECK(panfrost_bo_cache_parse_max_bytes("-1", &bad) == def && bad);
   CHECK(panfrost_bo_cache_parse_max_bytes("256MiB", &bad) == def && bad);
   CHECK(panfrost_bo_cache_parse_max_bytes("0x", &bad) == def && bad);
   CHECK(panfrost_bo_cache_parse_max_bytes(" 1", &bad) == def && bad);
   CHECK(panfrost_bo_cache_parse_max_bytes("99999999999999999999999", &bad) ==
         def && bad);
   CHECK(panfrost_bo_cache_parse_max_bytes("18446744073709551615", &bad) ==
         UINT64_MAX && !bad);

   /* 开发板上的先后：上一个用例释放两块 1 GiB 的图像 BO，下一个用例再申请
    * 两块 1 GiB。不设上限时两块都从缓存取出并收回（开发板这两次收回返回
    * STATUS_PENDING 与 DISCARDED，之后设备进入错误态）；缺省上限下两块在
    * 释放时销毁，缓存里没有它们，申请走新建，一次收回都不发生。 */
   for (unsigned pass = 0; pass < 2; pass++) {
      const uint64_t max_bytes = pass == 0 ? 0 : def;
      static struct fake_cache cache;
      static struct fake_gpu gpu;
      struct fake_bo images[2];
      unsigned from_cache = 0;

      memset(&cache, 0, sizeof(cache));
      memset(&gpu, 0, sizeof(gpu));
      memset(images, 0, sizeof(images));

      for (unsigned i = 0; i < 2; i++) {
         images[i].size = 1073741824ull;
         images[i].flags = 0x8;
         fake_put_checked(&cache, &images[i], max_bytes);
      }

      for (unsigned i = 0; i < 2; i++) {
         if (fake_fetch(&cache, &gpu, 1073741824ull, 0x8, false))
            from_cache++;
      }

      if (pass == 0) {
         CHECK(from_cache == 2 && cache.reclaims == 2 && cache.frees == 0);
      } else {
         CHECK(from_cache == 0 && cache.reclaims == 0 && cache.frees == 2);
         CHECK(cache.count == 0);
      }
   }
}

/* ---- 锁外等待之后的处理（panfrost_bo_cache_after_wait） ----
 * 取出时要等的那一块先摘出缓存、放锁，再在锁外等。按开发板批次序列：下一批 0.5 ms
 * 后取，GPU 约 1.6 ms 后完成，等待上限缺省 1000 ms，于是等到并交出；等待上限
 * 设成 1 ms 时等不到，块放回缓存、调用方新建；设备已移除时同样等不到。等到了但
 * 收回让出过的分配失败，这块不能再用，释放。 */
static void
test_after_wait(void)
{
   const double gpu_done_ms = 1.6, fetch_at_ms = 0.5;
   const double limits_ms[] = {1000.0, 1.0};
   const enum panfrost_bo_cache_wait_outcome want[] = {
      PANFROST_BO_CACHE_WAIT_TAKE,
      PANFROST_BO_CACHE_WAIT_RETURN,
   };

   for (unsigned i = 0; i < 2; i++) {
      const bool idle = fetch_at_ms + limits_ms[i] >= gpu_done_ms;

      CHECK(panfrost_bo_cache_after_wait(idle, idle) == want[i]);
   }

   /* 设备已移除：等待回失败 */
   CHECK(panfrost_bo_cache_after_wait(false, false) ==
         PANFROST_BO_CACHE_WAIT_RETURN);
   /* 等到了但收回失败 */
   CHECK(panfrost_bo_cache_after_wait(true, false) ==
         PANFROST_BO_CACHE_WAIT_FREE);
}

/* ---- 8. 取出循环（pan_bo.h 的 panfrost_bo_cache_fetch_core） ----
 * pan_bo.c 的 panfrost_bo_cache_fetch 调同一份。这里用真的 struct panfrost_bo 与
 * 链表，kmod_bo 只填尺寸；判忙按假的栅栏读数：块记一个写点，读数到写点才空闲。
 * 读数取开发板 Math 组的实测值：写点 68、读数 67（忙），等待之后到 68。
 * 回调核对锁的约定：超时 0 的判忙在 bo_cache.lock 内，阻塞等待在锁外；等待期间
 * 另一线程放入同一桶的块（在等待回调里模拟）不受影响。 */

struct fetch_bo {
   struct panfrost_bo bo;
   struct pan_kmod_bo kmod;
   uint64_t write_point;
   bool reclaim_fails;
   bool freed;
};

struct fetch_env {
   struct list_head bucket, lru;
   bool locked;
   int lock_errors;
   uint64_t fence;           /* 栅栏当前读数 */
   uint64_t fence_after_wait; /* 阻塞等待之后的读数，0 = 不变（超时） */
   /* 不为 0 时：被等的那一批还要这么久才执行完。等待上限不小于它时读数在等待期间
    * 到被等块的写点，小于它时读数不变（超时） */
   int64_t job_ns;
   /* 不为 NULL 时按虚拟时钟判忙（第 11 节），不看上面的栅栏读数：done_ns[写点] 是
    * 那一批在 GPU 上完成的时刻，now_ns 是取块线程的时钟。块在 now_ns 到达它的写点
    * 那一批完成的时刻之前忙；阻塞等待在上限内等到时把 now_ns 拨到那一刻，等不到
    * 时拨过整个上限 */
   const int64_t *done_ns;
   int64_t now_ns;
   int blocking_waits;
   int reclaims;
   int frees;
   struct fetch_bo *put_during_wait; /* 阻塞等待期间放入同一桶的块 */
};

static void
fetch_lock(void *cb)
{
   struct fetch_env *e = cb;

   if (e->locked)
      e->lock_errors++;
   e->locked = true;
}

static void
fetch_unlock(void *cb)
{
   struct fetch_env *e = cb;

   if (!e->locked)
      e->lock_errors++;
   e->locked = false;
}

/* 块是否空闲：设了虚拟时钟时按它（fetch_env 的 done_ns），否则按栅栏读数 */
static bool
fetch_idle(const struct fetch_env *e, const struct fetch_bo *f)
{
   if (e->done_ns)
      return e->done_ns[f->write_point] <= e->now_ns;
   return e->fence >= f->write_point;
}

static bool
fetch_wait(void *cb, struct panfrost_bo *bo, int64_t timeout_ns)
{
   struct fetch_env *e = cb;
   struct fetch_bo *f = (struct fetch_bo *)bo;

   if (timeout_ns != 0) {
      /* 阻塞等待只在锁外 */
      if (e->locked)
         e->lock_errors++;
      e->blocking_waits++;

      /* 另一线程正常放入：取锁、挂到桶头与 LRU 头 */
      if (e->put_during_wait) {
         fetch_lock(e);
         list_add(&e->put_during_wait->bo.bucket_link, &e->bucket);
         list_add(&e->put_during_wait->bo.lru_link, &e->lru);
         fetch_unlock(e);
         e->put_during_wait = NULL;
      }
      if (e->fence_after_wait)
         e->fence = e->fence_after_wait;
      if (e->job_ns && timeout_ns >= e->job_ns && e->fence < f->write_point)
         e->fence = f->write_point;
      if (e->done_ns) {
         const int64_t done = e->done_ns[f->write_point];

         if (done <= e->now_ns + timeout_ns)
            e->now_ns = done > e->now_ns ? done : e->now_ns;
         else
            e->now_ns += timeout_ns;
      }
   } else if (!e->locked) {
      /* 扫桶时的判忙在锁内 */
      e->lock_errors++;
   }

   return fetch_idle(e, f);
}

static bool
fetch_reclaim(void *cb, struct panfrost_bo *bo)
{
   struct fetch_env *e = cb;

   e->reclaims++;
   return !((struct fetch_bo *)bo)->reclaim_fails;
}

static void
fetch_free(void *cb, struct panfrost_bo *bo)
{
   struct fetch_env *e = cb;

   e->frees++;
   ((struct fetch_bo *)bo)->freed = true;
}

static const struct panfrost_bo_cache_fetch_ops fetch_ops = {
   .lock = fetch_lock,
   .unlock = fetch_unlock,
   .wait = fetch_wait,
   .reclaim = fetch_reclaim,
   .free = fetch_free,
};

static void
fetch_env_init(struct fetch_env *e, uint64_t fence)
{
   memset(e, 0, sizeof(*e));
   list_inithead(&e->bucket);
   list_inithead(&e->lru);
   e->fence = fence;
}

static void
fetch_bo_init(struct fetch_bo *f, size_t size, uint32_t flags,
              uint64_t write_point)
{
   memset(f, 0, sizeof(*f));
   f->kmod.size = size;
   f->bo.kmod_bo = &f->kmod;
   f->bo.flags = flags;
   f->write_point = write_point;
}

/* 放进缓存：挂到桶尾与 LRU 尾（panfrost_bo_cache_put 的次序） */
static void
fetch_put(struct fetch_env *e, struct fetch_bo *f)
{
   list_addtail(&f->bo.bucket_link, &e->bucket);
   list_addtail(&f->bo.lru_link, &e->lru);
}

static struct fetch_bo *
fetch_first(struct list_head *head, bool lru)
{
   if (list_is_empty(head))
      return NULL;
   return lru ? (struct fetch_bo *)list_first_entry(head, struct panfrost_bo,
                                                    lru_link)
              : (struct fetch_bo *)list_first_entry(head, struct panfrost_bo,
                                                    bucket_link);
}

static void
test_fetch_core(void)
{
   struct fetch_env e;
   struct fetch_bo a, b, small, other_flags;
   struct panfrost_bo_cache_fetch_result r;

   /* 1. 非阻塞：合适的块忙（写点 68、读数 67）→ 未中，原因 busy，块留在桶里 */
   fetch_env_init(&e, 67);
   fetch_bo_init(&a, 0x10000, 0x3, 68);
   fetch_put(&e, &a);
   panfrost_bo_cache_fetch_core(&e.bucket, &e.lru, 0x10000, 0x3, 0,
                                &fetch_ops, &e, &r);
   CHECK(r.bo == NULL && !r.wait_hit && !r.waited_and_failed);
   CHECK(panfrost_bo_cache_miss_from_scan(&r.scan) ==
         PANFROST_BO_CACHE_MISS_BUSY);
   CHECK(e.blocking_waits == 0 && fetch_first(&e.bucket, false) == &a);
   CHECK(e.lock_errors == 0 && !e.locked);

   /* 2. 阻塞、等到（读数到 68）、收回成功 → 交出，桶与 LRU 都空 */
   e.fence_after_wait = 68;
   panfrost_bo_cache_fetch_core(&e.bucket, &e.lru, 0x10000, 0x3, 1000000,
                                &fetch_ops, &e, &r);
   CHECK(r.bo == &a.bo && r.wait_hit && !r.waited_and_failed);
   CHECK(e.blocking_waits == 1 && e.reclaims == 1);
   CHECK(list_is_empty(&e.bucket) && list_is_empty(&e.lru));
   CHECK(e.lock_errors == 0 && !e.locked);

   /* 3. 阻塞、超时：等待期间另一线程放入 b；a 放回桶头与 LRU 头，排在 b 前面 */
   fetch_env_init(&e, 67);
   fetch_bo_init(&a, 0x10000, 0x3, 68);
   fetch_bo_init(&b, 0x10000, 0x3, 2);
   fetch_put(&e, &a);
   e.put_during_wait = &b;
   panfrost_bo_cache_fetch_core(&e.bucket, &e.lru, 0x10000, 0x3, 1000000,
                                &fetch_ops, &e, &r);
   CHECK(r.bo == NULL && r.waited_and_failed && !r.wait_hit);
   CHECK(panfrost_bo_cache_miss_from_scan(&r.scan) ==
         PANFROST_BO_CACHE_MISS_BUSY);
   CHECK(fetch_first(&e.bucket, false) == &a && fetch_first(&e.lru, true) == &a);
   CHECK(list_length(&e.bucket) == 2 && list_length(&e.lru) == 2);
   CHECK(e.reclaims == 0 && e.frees == 0);
   CHECK(e.lock_errors == 0 && !e.locked);

   /* 下一次非阻塞取：a 仍忙排在前面 → 未中（不越过忙块去取 b） */
   panfrost_bo_cache_fetch_core(&e.bucket, &e.lru, 0x10000, 0x3, 0,
                                &fetch_ops, &e, &r);
   CHECK(r.bo == NULL && r.scan.busy == 1);

   /* 4. 阻塞、等到但收回失败 → 释放，原因不算 busy */
   fetch_env_init(&e, 67);
   fetch_bo_init(&a, 0x8000, 0x3, 68);
   a.reclaim_fails = true;
   fetch_put(&e, &a);
   e.fence_after_wait = 68;
   panfrost_bo_cache_fetch_core(&e.bucket, &e.lru, 0x8000, 0x3, 1000000,
                                &fetch_ops, &e, &r);
   CHECK(r.bo == NULL && !r.waited_and_failed && !r.wait_hit);
   CHECK(a.freed && e.frees == 1 && r.scan.busy == 0);
   CHECK(panfrost_bo_cache_miss_from_scan(&r.scan) ==
         PANFROST_BO_CACHE_MISS_OTHER);
   CHECK(list_is_empty(&e.bucket) && list_is_empty(&e.lru));

   /* 5. 扫桶：不够大、标志不符的跳过；空闲但收回失败的在锁内释放，取下一块 */
   fetch_env_init(&e, 68);
   fetch_bo_init(&small, 0x1000, 0x3, 2);
   fetch_bo_init(&other_flags, 0x22000, 0x1, 2);
   fetch_bo_init(&a, 0x22000, 0x3, 68);
   fetch_bo_init(&b, 0x22000, 0x3, 2);
   a.reclaim_fails = true;
   fetch_put(&e, &small);
   fetch_put(&e, &other_flags);
   fetch_put(&e, &a);
   fetch_put(&e, &b);
   panfrost_bo_cache_fetch_core(&e.bucket, &e.lru, 0x22000, 0x3, 0,
                                &fetch_ops, &e, &r);
   CHECK(r.bo == &b.bo && !r.wait_hit);
   CHECK(a.freed && e.frees == 1 && e.reclaims == 2);
   CHECK(r.scan.entries == 4 && r.scan.too_small == 1 &&
         r.scan.wrong_flags == 1);
   CHECK(list_length(&e.bucket) == 2 && list_length(&e.lru) == 2);
   CHECK(e.lock_errors == 0 && !e.locked);

   /* 6. 空桶 → bucket empty */
   fetch_env_init(&e, 67);
   panfrost_bo_cache_fetch_core(&e.bucket, &e.lru, 0x1000, 0x3, 1000000,
                                &fetch_ops, &e, &r);
   CHECK(r.bo == NULL && e.blocking_waits == 0);
   CHECK(panfrost_bo_cache_miss_from_scan(&r.scan) ==
         PANFROST_BO_CACHE_MISS_BUCKET_EMPTY);
}

/* ---- 9. 有界等待的前置判定（pan_bo.c 的 panfrost_bo_create 等待段） ----
 * 非阻塞取不中且原因是 busy 时，先读候选块的完成点（读写点取最大）与该时间线
 * 已提交给内核的最大点：点没提交（panfrost_bo_cache_point_submitted 回假）就
 * 不等——它的信号包还没排进内核，下次提交刷新之前栅栏不会到它，等到上限也
 * 只是白等；点已提交才做有界等待。等待上限由 PAN_BO_CACHE_WAIT_MS 覆盖，
 * 解析在 pan_bo.h 的 panfrost_bo_cache_parse_wait_ms，缺省 50 ms，0 = 不等。 */

/* 等待段的三个计数，对应 pan_bo.c 的 bo_cache_stats 三项 */
struct gate_stats {
   unsigned waits;     /* wait：做过的有界等待 */
   unsigned timeouts;  /* wait_timeout：等满上限没等到 */
   unsigned skips;     /* wait_skipped_unsubmitted：点未提交而跳过的等待 */
   unsigned new_bos;   /* 等待落空后的新建 */
};

/* panfrost_bo_create 有界等待一段的建模（进入时非阻塞那趟已取不中，原因是
 * busy）：timeout_ms 是 PAN_BO_CACHE_WAIT_MS 解析出的上限；点没提交就跳过
 * 等待（计数 skips，等待函数不被调用），点已提交才等（计数 waits）。wait_done
 * 建模等待结果：true = 栅栏在等待期间到点、块从缓存交出；false = 等满上限没
 * 等到（计数 timeouts），落到新建。设备已移除时调用方根本不进这一段，不在
 * 建模里。 */
static void
run_wait_gate(uint64_t write_point, uint64_t submitted, int64_t timeout_ms,
              bool wait_done, struct gate_stats *st, bool *from_cache)
{
   *from_cache = false;

   /* 环境变量 0：不等 */
   if (timeout_ms <= 0) {
      st->new_bos++;
      return;
   }

   /* 候选块的完成点没提交给内核：不等 */
   if (!panfrost_bo_cache_point_submitted(write_point, submitted)) {
      st->skips++;
      st->new_bos++;
      return;
   }

   st->waits++;
   if (wait_done) {
      *from_cache = true; /* 等待期间栅栏到点，取出这块 */
      return;
   }
   st->timeouts++;
   st->new_bos++;
}

static void
test_wait_gate(void)
{
   struct gate_stats st;
   bool from_cache;
   bool bad = false;

   /* 完成点判定。写点 68、读数 67 是开发板 Math 组的实测值（现有用例同一份）：
    * 写点 68、已提交最大 68 → 已提交；写点 68、已提交最大 67 → 没提交。
    * 点 0 = 没有可等的工作，恒已提交。 */
   CHECK(panfrost_bo_cache_point_submitted(0, 0));
   CHECK(panfrost_bo_cache_point_submitted(68, 68));
   CHECK(panfrost_bo_cache_point_submitted(68, 100));
   CHECK(!panfrost_bo_cache_point_submitted(69, 68));
   CHECK(!panfrost_bo_cache_point_submitted(68, 67));
   CHECK(!panfrost_bo_cache_point_submitted(1, 0));

   /* 等待上限的解析：没设、空串用缺省 50 ms；0 = 不等；数字照用；首字符
    * 不是数字、带尾巴或溢出用缺省值并报告 */
   CHECK(panfrost_bo_cache_parse_wait_ms(NULL, &bad) == 50 && !bad);
   CHECK(panfrost_bo_cache_parse_wait_ms("", &bad) == 50 && !bad);
   CHECK(panfrost_bo_cache_parse_wait_ms("0", &bad) == 0 && !bad);
   CHECK(panfrost_bo_cache_parse_wait_ms("50", &bad) == 50 && !bad);
   CHECK(panfrost_bo_cache_parse_wait_ms("1000", &bad) == 1000 && !bad);
   CHECK(panfrost_bo_cache_parse_wait_ms("x", &bad) == 50 && bad);
   CHECK(panfrost_bo_cache_parse_wait_ms("5x", &bad) == 50 && bad);
   CHECK(panfrost_bo_cache_parse_wait_ms("-1", &bad) == 50 && bad);
   CHECK(panfrost_bo_cache_parse_wait_ms(" 5", &bad) == 50 && bad);
   CHECK(panfrost_bo_cache_parse_wait_ms("18446744073709551616", &bad) == 50 &&
         bad); /* ULLONG_MAX + 1：strtoull 溢出 */
   /* 再大也不让纳秒换算溢出：钳到 INT64_MAX / 1000000 */
   CHECK(panfrost_bo_cache_parse_wait_ms("9999999999999999999", &bad) ==
         (int64_t)(INT64_MAX / 1000000) && !bad);

   /* 等待段的次序（pan_bo.c 的判定次序，见 run_wait_gate） */
   /* 1. 点已提交、等待期间完成：取出这个块，不新建 */
   memset(&st, 0, sizeof(st));
   run_wait_gate(68, 68, 50, true, &st, &from_cache);
   CHECK(from_cache && st.waits == 1 && st.timeouts == 0 && st.skips == 0 &&
         st.new_bos == 0);

   /* 2. 点已提交、超过上限未完成：新建，超时计数加 1 */
   run_wait_gate(68, 68, 50, false, &st, &from_cache);
   CHECK(!from_cache && st.waits == 2 && st.timeouts == 1 && st.skips == 0 &&
         st.new_bos == 1);

   /* 3. 点未提交：不等待（等待函数没被调），新建，跳过计数加 1 */
   memset(&st, 0, sizeof(st));
   run_wait_gate(68, 67, 50, true, &st, &from_cache);
   CHECK(!from_cache && st.waits == 0 && st.timeouts == 0 && st.skips == 1 &&
         st.new_bos == 1);

   /* 4. 环境变量 0：不等 */
   memset(&st, 0, sizeof(st));
   run_wait_gate(68, 68, 0, true, &st, &from_cache);
   CHECK(!from_cache && st.waits == 0 && st.timeouts == 0 && st.skips == 0 &&
         st.new_bos == 1);

   /* 取出循环层（pan_bo.h 的 panfrost_bo_cache_fetch_core，pan_bo.c 调同一份）。
    * 开发板实测（dwm.exe 超时的块）：size=32768 flags=0x0。 */
   {
      struct fetch_env e;
      struct fetch_bo a;
      struct panfrost_bo_cache_fetch_result r;

      /* 点已提交（写点 68、已提交最大 68）、等待期间完成：取出，不新建 */
      fetch_env_init(&e, 67);
      fetch_bo_init(&a, 0x8000, 0x0, 68);
      fetch_put(&e, &a);
      CHECK(panfrost_bo_cache_point_submitted(68, 68));
      e.fence_after_wait = 68;
      panfrost_bo_cache_fetch_core(&e.bucket, &e.lru, 0x8000, 0x0,
                                   50 * 1000000ll, &fetch_ops, &e, &r);
      CHECK(r.bo == &a.bo && r.wait_hit && !r.waited_and_failed);
      CHECK(list_is_empty(&e.bucket) && list_is_empty(&e.lru));

      /* 点未提交（写点 68、已提交最大 67）：调用方传超时 0，一次等待都不做，
       * 块留在桶里，落到新建 */
      fetch_env_init(&e, 67);
      fetch_bo_init(&a, 0x8000, 0x0, 68);
      fetch_put(&e, &a);
      CHECK(!panfrost_bo_cache_point_submitted(68, 67));
      panfrost_bo_cache_fetch_core(&e.bucket, &e.lru, 0x8000, 0x0, 0,
                                   &fetch_ops, &e, &r);
      CHECK(r.bo == NULL && e.blocking_waits == 0);
      CHECK(fetch_first(&e.bucket, false) == &a);
   }
}

/* ---- 10. 有上限的复用（PAN_BO_BOUNDED_REUSE） ----
 * 每批取一块、提交之后放回缓存的大线程栈块。开发板实测（投屏）：每块 0x4c00000
 * 字节；提交排队约 5 s，缓存里积到 28 块；这一组的作业执行时间中位 68 ms、最大
 * 266 ms，都大于 PAN_BO_CACHE_WAIT_MS 的缺省 50 ms。改动前每批等 50 ms、等不到就
 * 新建；改动后缓存里忙的同类块达到上限时等最早的一块空闲再复用。
 * 取出循环用真的 panfrost_bo_cache_fetch_core，判定用 panfrost_bo_cache_plan_busy，
 * 次序按 pan_bo.c 的 panfrost_bo_create 排（bounded_create）。 */

#define CAST_BLOCK_BYTES 0x4c00000
#define CAST_FLAGS       (PAN_BO_INVISIBLE | PAN_BO_BOUNDED_REUSE)
#define CAST_BATCHES     30
#define CAST_POOL        128 /* 新建块的池：第 11 节改动前的取法最多建 79 块 */
#define MS_NS            1000000ll

struct bounded_stats {
   unsigned new_blocks;  /* 新建的块 */
   unsigned short_waits; /* 没到上限时的有界等待 */
   unsigned limit_waits; /* 达到上限时的等待 */
   unsigned wait_hits;   /* 等到并复用 */
   unsigned skips;       /* 完成点没提交而没等 */
   unsigned at_limit;    /* 达到上限的次数 */
   unsigned over_limit;  /* 达到上限仍新建的次数 */
   unsigned max_cached;  /* 缓存里同时有过的最多块数 */
};

static struct fetch_bo cast_pool[CAST_POOL];
static unsigned cast_pool_used;

/* panfrost_bo_create 取缓存一段的建模：非阻塞取；未中且原因是忙时读第一块合适
 * 而忙的块的完成点（panfrost_bo_cache_probe_busy），按 panfrost_bo_cache_plan_busy
 * 决定不等或等多久；没取到就新建。submitted 是已提交给内核的最大点。 */
static struct fetch_bo *
bounded_create(struct fetch_env *e, uint32_t flags, uint64_t max_blocks,
               int64_t wait_ns, int64_t bounded_wait_ns, uint64_t submitted,
               struct bounded_stats *st)
{
   struct panfrost_bo_cache_fetch_result r;

   panfrost_bo_cache_fetch_core(&e->bucket, &e->lru, CAST_BLOCK_BYTES, flags, 0,
                                &fetch_ops, e, &r);

   if (!r.bo && panfrost_bo_cache_miss_can_wait(
                   panfrost_bo_cache_miss_from_scan(&r.scan))) {
      const unsigned busy_blocks = r.scan.busy;
      uint64_t point = 0;

      list_for_each_entry(struct panfrost_bo, entry, &e->bucket, bucket_link) {
         struct fetch_bo *f = (struct fetch_bo *)entry;

         if (entry->flags == flags && !fetch_idle(e, f)) {
            point = f->write_point;
            break;
         }
      }

      const struct panfrost_bo_cache_busy_plan plan =
         panfrost_bo_cache_plan_busy(flags, busy_blocks, max_blocks, wait_ns,
                                     bounded_wait_ns, point, submitted);

      if (plan.at_limit)
         st->at_limit++;

      switch (plan.action) {
      case PANFROST_BO_CACHE_BUSY_NEW_NO_WAIT:
         break;
      case PANFROST_BO_CACHE_BUSY_NEW_UNSUBMITTED:
         st->skips++;
         break;
      case PANFROST_BO_CACHE_BUSY_WAIT:
         if (plan.at_limit)
            st->limit_waits++;
         else
            st->short_waits++;
         panfrost_bo_cache_fetch_core(&e->bucket, &e->lru, CAST_BLOCK_BYTES,
                                      flags, plan.timeout_ns, &fetch_ops, e,
                                      &r);
         if (r.wait_hit)
            st->wait_hits++;
         break;
      }

      if (plan.at_limit && !r.bo)
         st->over_limit++;
   }

   if (r.bo)
      return (struct fetch_bo *)r.bo;

   if (cast_pool_used >= CAST_POOL)
      return NULL;

   struct fetch_bo *f = &cast_pool[cast_pool_used++];

   fetch_bo_init(f, CAST_BLOCK_BYTES, flags, 0);
   st->new_blocks++;
   return f;
}

/* 一段投屏：CAST_BATCHES 批，每批取一块线程栈块，提交（写点加 1）之后放回缓存。
 * backlog 为真时 GPU 积压：读数只在阻塞等待里前进（被等的那一批还要 job_ns 才
 * 执行完）；为假时每批取块之前 GPU 已做完此前的全部批。unsubmitted 为真时完成点
 * 一直没提交给内核（已提交的最大点停在 0）。 */
static void
run_cast(uint32_t flags, uint64_t max_blocks, int64_t job_ns, bool backlog,
         bool unsubmitted, struct bounded_stats *st)
{
   struct fetch_env e;
   uint64_t point = 0;

   memset(st, 0, sizeof(*st));
   cast_pool_used = 0;
   fetch_env_init(&e, 0);
   e.job_ns = job_ns;

   for (unsigned batch = 0; batch < CAST_BATCHES; batch++) {
      if (!backlog)
         e.fence = point;

      struct fetch_bo *f = bounded_create(
         &e, flags, max_blocks,
         PANFROST_BO_CACHE_WAIT_MS_DEFAULT * MS_NS,
         PANFROST_BO_CACHE_BOUNDED_WAIT_MS_DEFAULT * MS_NS,
         unsubmitted ? 0 : point, st);

      CHECK(f != NULL);
      if (!f)
         return;

      f->write_point = ++point;
      fetch_put(&e, f);

      if (list_length(&e.bucket) > st->max_cached)
         st->max_cached = list_length(&e.bucket);
   }

   CHECK(e.lock_errors == 0 && !e.locked);
}

static void
test_bounded_reuse(void)
{
   const int64_t wait_ns = PANFROST_BO_CACHE_WAIT_MS_DEFAULT * MS_NS;
   const int64_t bounded_ns = PANFROST_BO_CACHE_BOUNDED_WAIT_MS_DEFAULT * MS_NS;
   struct panfrost_bo_cache_busy_plan plan;
   struct panfrost_bo_cache_fetch_result r;
   struct bounded_stats st;
   struct fetch_env e;
   struct fetch_bo a, b, blk[4];
   bool bad = false;

   /* 缺省值与开关的解析：上限 4 块，等待 2000 ms；0 分别表示不设上限与不等 */
   CHECK(panfrost_bo_cache_parse_count(
            NULL, PANFROST_BO_CACHE_BOUNDED_MAX_DEFAULT, &bad) == 4 && !bad);
   CHECK(panfrost_bo_cache_parse_count(
            "", PANFROST_BO_CACHE_BOUNDED_WAIT_MS_DEFAULT, &bad) == 2000 && !bad);
   CHECK(panfrost_bo_cache_parse_count("0", 4, &bad) == 0 && !bad);
   CHECK(panfrost_bo_cache_parse_count("8", 4, &bad) == 8 && !bad);
   CHECK(panfrost_bo_cache_parse_count("4 blocks", 4, &bad) == 4 && bad);
   CHECK(panfrost_bo_cache_parse_count("-1", 2000, &bad) == 2000 && bad);

   /* 是否达到上限：只看带标志的块；上限 0 = 不设上限 */
   CHECK(!panfrost_bo_cache_bounded_at_limit(CAST_FLAGS, 3, 4));
   CHECK(panfrost_bo_cache_bounded_at_limit(CAST_FLAGS, 4, 4));
   CHECK(panfrost_bo_cache_bounded_at_limit(CAST_FLAGS, 28, 4));
   CHECK(!panfrost_bo_cache_bounded_at_limit(CAST_FLAGS, 28, 0));
   CHECK(!panfrost_bo_cache_bounded_at_limit(PAN_BO_INVISIBLE, 28, 4));

   /* 判定次序。普通块（不带标志）：只有原来的三种结果，上限不起作用 */
   plan = panfrost_bo_cache_plan_busy(PAN_BO_INVISIBLE, 1, 4, wait_ns,
                                      bounded_ns, 68, 68);
   CHECK(plan.action == PANFROST_BO_CACHE_BUSY_WAIT && !plan.at_limit &&
         plan.timeout_ns == wait_ns);
   plan = panfrost_bo_cache_plan_busy(PAN_BO_INVISIBLE, 1, 4, wait_ns,
                                      bounded_ns, 68, 67);
   CHECK(plan.action == PANFROST_BO_CACHE_BUSY_NEW_UNSUBMITTED &&
         !plan.at_limit);
   plan = panfrost_bo_cache_plan_busy(PAN_BO_INVISIBLE, 1, 4, 0, bounded_ns,
                                      68, 68);
   CHECK(plan.action == PANFROST_BO_CACHE_BUSY_NEW_NO_WAIT && !plan.at_limit);

   /* 带标志、少于上限：与普通块相同，等 50 ms */
   plan = panfrost_bo_cache_plan_busy(CAST_FLAGS, 3, 4, wait_ns, bounded_ns,
                                      68, 68);
   CHECK(plan.action == PANFROST_BO_CACHE_BUSY_WAIT && !plan.at_limit &&
         plan.timeout_ns == wait_ns);

   /* 带标志、达到上限：等待上限换成 2000 ms */
   plan = panfrost_bo_cache_plan_busy(CAST_FLAGS, 4, 4, wait_ns, bounded_ns,
                                      68, 68);
   CHECK(plan.action == PANFROST_BO_CACHE_BUSY_WAIT && plan.at_limit &&
         plan.timeout_ns == bounded_ns);
   /* 普通等待关掉（PAN_BO_CACHE_WAIT_MS=0）不影响达到上限时的等待 */
   plan = panfrost_bo_cache_plan_busy(CAST_FLAGS, 4, 4, 0, bounded_ns, 68, 68);
   CHECK(plan.action == PANFROST_BO_CACHE_BUSY_WAIT && plan.at_limit);
   /* 达到上限但完成点没提交、或上限等待关掉：不等，新建的一块超过上限 */
   plan = panfrost_bo_cache_plan_busy(CAST_FLAGS, 4, 4, wait_ns, bounded_ns,
                                      68, 67);
   CHECK(plan.action == PANFROST_BO_CACHE_BUSY_NEW_UNSUBMITTED && plan.at_limit);
   plan = panfrost_bo_cache_plan_busy(CAST_FLAGS, 4, 4, wait_ns, 0, 68, 68);
   CHECK(plan.action == PANFROST_BO_CACHE_BUSY_NEW_NO_WAIT && plan.at_limit);
   /* 上限 0 = 不设上限：28 块忙也按普通块等 50 ms */
   plan = panfrost_bo_cache_plan_busy(CAST_FLAGS, 28, 0, wait_ns, bounded_ns,
                                      68, 68);
   CHECK(plan.action == PANFROST_BO_CACHE_BUSY_WAIT && !plan.at_limit &&
         plan.timeout_ns == wait_ns);

   /* 取出循环：带标志的请求越过忙块取后面的空闲块（普通块在第 8 节第 3 步不越过） */
   fetch_env_init(&e, 67);
   fetch_bo_init(&a, CAST_BLOCK_BYTES, CAST_FLAGS, 68);
   fetch_bo_init(&b, CAST_BLOCK_BYTES, CAST_FLAGS, 2);
   fetch_put(&e, &a);
   fetch_put(&e, &b);
   panfrost_bo_cache_fetch_core(&e.bucket, &e.lru, CAST_BLOCK_BYTES, CAST_FLAGS,
                                0, &fetch_ops, &e, &r);
   CHECK(r.bo == &b.bo && r.scan.busy == 1 && e.blocking_waits == 0);
   CHECK(fetch_first(&e.bucket, false) == &a && list_length(&e.bucket) == 1);

   /* 带标志的块与同样大小的普通块互不复用：标志不同 */
   panfrost_bo_cache_fetch_core(&e.bucket, &e.lru, CAST_BLOCK_BYTES,
                                PAN_BO_INVISIBLE, 0, &fetch_ops, &e, &r);
   CHECK(r.bo == NULL && r.scan.wrong_flags == 1 && r.scan.busy == 0);
   fetch_env_init(&e, 67);
   fetch_bo_init(&b, CAST_BLOCK_BYTES, PAN_BO_INVISIBLE, 2);
   fetch_put(&e, &b);
   panfrost_bo_cache_fetch_core(&e.bucket, &e.lru, CAST_BLOCK_BYTES, CAST_FLAGS,
                                0, &fetch_ops, &e, &r);
   CHECK(r.bo == NULL && r.scan.wrong_flags == 1 && r.scan.busy == 0);

   /* 4 块都忙（写点 65～68，读数 64）：非阻塞未中，忙块数是 4，块都留在桶里 */
   fetch_env_init(&e, 64);
   for (unsigned i = 0; i < 4; i++) {
      fetch_bo_init(&blk[i], CAST_BLOCK_BYTES, CAST_FLAGS, 65 + i);
      fetch_put(&e, &blk[i]);
   }
   panfrost_bo_cache_fetch_core(&e.bucket, &e.lru, CAST_BLOCK_BYTES, CAST_FLAGS,
                                0, &fetch_ops, &e, &r);
   CHECK(r.bo == NULL && r.scan.busy == 4 && !r.waited_and_failed);
   CHECK(panfrost_bo_cache_miss_from_scan(&r.scan) ==
         PANFROST_BO_CACHE_MISS_BUSY);
   CHECK(list_length(&e.bucket) == 4 && fetch_first(&e.bucket, false) == &blk[0]);

   /* 阻塞：等的是最早放入的那一块；读数到 65 时交出它，另外 3 块留下 */
   e.fence_after_wait = 65;
   panfrost_bo_cache_fetch_core(&e.bucket, &e.lru, CAST_BLOCK_BYTES, CAST_FLAGS,
                                bounded_ns, &fetch_ops, &e, &r);
   CHECK(r.bo == &blk[0].bo && r.wait_hit && e.blocking_waits == 1);
   CHECK(list_length(&e.bucket) == 3 && list_length(&e.lru) == 3);

   /* 超时：被等的块放回桶头与 LRU 头，未中，忙块数 3 */
   e.fence_after_wait = 0;
   panfrost_bo_cache_fetch_core(&e.bucket, &e.lru, CAST_BLOCK_BYTES, CAST_FLAGS,
                                bounded_ns, &fetch_ops, &e, &r);
   CHECK(r.bo == NULL && r.waited_and_failed && r.scan.busy == 3);
   CHECK(fetch_first(&e.bucket, false) == &blk[1] &&
         fetch_first(&e.lru, true) == &blk[1]);
   CHECK(list_length(&e.bucket) == 3 && e.lock_errors == 0 && !e.locked);

   /* 积压的投屏，不设上限（改动前的行为）：每批等 50 ms 等不到，每批新建一块 */
   run_cast(CAST_FLAGS, 0, 68 * MS_NS, true, false, &st);
   CHECK(st.new_blocks == CAST_BATCHES && st.max_cached == CAST_BATCHES);
   CHECK(st.short_waits == CAST_BATCHES - 1 && st.wait_hits == 0);
   CHECK(st.at_limit == 0 && st.over_limit == 0);

   /* 积压的投屏，缺省上限 4：只建 4 块（第 2～4 块各先等过 50 ms），此后每批等
    * 最早的一块空闲再复用，缓存里不超过 4 块。作业 68 ms（中位）与 266 ms（最大）
    * 结果相同 */
   for (unsigned i = 0; i < 2; i++) {
      run_cast(CAST_FLAGS, 4, (i == 0 ? 68 : 266) * MS_NS, true, false, &st);
      CHECK(st.new_blocks == 4 && st.max_cached == 4);
      CHECK(st.short_waits == 3 && st.limit_waits == CAST_BATCHES - 4);
      CHECK(st.wait_hits == CAST_BATCHES - 4 && st.at_limit == CAST_BATCHES - 4);
      CHECK(st.over_limit == 0 && st.skips == 0);
   }

   /* 达到上限后等满 2000 ms 也没等到（被等的那一批 5000 ms 还没做完）：不再阻塞，
    * 新建一块并记超过上限；每一批都如此，申请不失败 */
   run_cast(CAST_FLAGS, 4, 5000 * MS_NS, true, false, &st);
   CHECK(st.new_blocks == CAST_BATCHES && st.limit_waits == CAST_BATCHES - 4);
   CHECK(st.wait_hits == 0 && st.over_limit == CAST_BATCHES - 4);

   /* 完成点一直没提交给内核：一次都不等，达到上限后每批记超过上限 */
   run_cast(CAST_FLAGS, 4, 68 * MS_NS, true, true, &st);
   CHECK(st.new_blocks == CAST_BATCHES && st.skips == CAST_BATCHES - 1);
   CHECK(st.short_waits == 0 && st.limit_waits == 0);
   CHECK(st.over_limit == CAST_BATCHES - 4);

   /* 不积压：只建 1 块，之后每批非阻塞命中，一次都不等 */
   run_cast(CAST_FLAGS, 4, 68 * MS_NS, false, false, &st);
   CHECK(st.new_blocks == 1 && st.max_cached == 1);
   CHECK(st.short_waits == 0 && st.limit_waits == 0 && st.at_limit == 0);

   /* 同样大小的普通块（不带标志）在积压时不受上限约束：照旧每批新建 */
   run_cast(PAN_BO_INVISIBLE, 4, 68 * MS_NS, true, false, &st);
   CHECK(st.new_blocks == CAST_BATCHES && st.at_limit == 0 &&
         st.short_waits == CAST_BATCHES - 1);
}

/* ---- 11. 投屏卡顿的回归：开发板实测的作业时长按虚拟时钟驱动 ----
 * 开发板实测（Miracast 投屏，开发板为源端，投屏进程 WUDFHost 的提交）：
 *   - 每批取一块 0x4c00000 字节的线程栈块；
 *   - 这一组 128 个作业在 GPU 上的执行时间：一成位 2.0 ms、中位 67.8 ms、九成位
 *     241.7 ms、最大 266 ms；
 *   - 取块线程的有界等待恰好 50 ms 超时后新建（PAN_BO_CACHE_WAIT_MS 的缺省）；
 *   - 取块线程的一段活动里连续取块 53 次：新建 27 块、等到并复用 26 次，没有销毁；
 *     录制结束时缓存里有 28 块。
 * 模型：GPU 按提交次序逐批执行，一批在"它提交的时刻"与"上一批完成的时刻"中较晚
 * 的那一刻开始，执行时间取上面的读数；提交线程两批之间不另耗时（设想值：它只在取块
 * 时停，即积压最重的情形）。判忙与阻塞等待按 fetch_env 的虚拟时钟。取出循环与判定
 * 用真的 panfrost_bo_cache_fetch_core 与 panfrost_bo_cache_plan_busy（bounded_create，
 * 次序同 pan_bo.c 的 panfrost_bo_create）。建块标志按 pan_job.c 的
 * panfrost_batch_get_scratchpad 的取法：不小于 PAN_BATCH_STACK_LARGE_BYTES 的块另带
 * PAN_BO_BOUNDED_REUSE；只带 PAN_BO_INVISIBLE 时同一份代码走的就是改动前的取法（遇忙
 * 等 50 ms，等不到新建，不设上限）。各项期望值另由脚本按同一模型算出。 */

#define CAST_SEGMENT_FETCHES 53  /* 开发板实测：一段活动里连续取块的次数 */
#define CAST_GROUP_JOBS      128 /* 开发板实测：这一组的作业数 */
#define CAST_JOB_MEDIAN_NS   (67800 * 1000ll)
#define CAST_JOB_MAX_NS      (266000 * 1000ll)

/* 这一组作业的四个分位值排成 10 批一轮：一成位 2.0 ms 一批、中位 67.8 ms 七批、
 * 九成位 241.7 ms 一批、最大 266 ms 一批 */
static const int64_t cast_job_mix_ns[] = {
   2000 * 1000ll,        CAST_JOB_MEDIAN_NS, CAST_JOB_MEDIAN_NS,
   CAST_JOB_MEDIAN_NS,   CAST_JOB_MEDIAN_NS, CAST_JOB_MEDIAN_NS,
   CAST_JOB_MEDIAN_NS,   CAST_JOB_MEDIAN_NS, 241700 * 1000ll,
   CAST_JOB_MAX_NS,
};

/* 同类错误在编译时拦下：投屏块要落在有上限的复用之内（下限不超过开发板实测的块），
 * 缺省要设上限，达到上限时的等待要长过开发板实测的单批最长执行时间，否则等不到
 * 就新建，又回到每批新建一块 */
static_assert(PAN_BATCH_STACK_LARGE_BYTES <= CAST_BLOCK_BYTES,
              "the cast stack block must be a large block");
static_assert(PANFROST_BO_CACHE_BOUNDED_MAX_DEFAULT > 0,
              "bounded reuse must have a default limit");
static_assert(PANFROST_BO_CACHE_BOUNDED_WAIT_MS_DEFAULT * MS_NS > CAST_JOB_MAX_NS,
              "the wait at the limit must outlast the longest board job");

struct cast_clock_result {
   struct bounded_stats st;
   int64_t longest_stall_ns; /* 一次取块里提交线程停得最久的时长 */
   int64_t gpu_end_ns;       /* 最后一批在 GPU 上完成的时刻 */
};

/* batches 批，第 k 批（写点 k）的执行时间取 job_ns[(k - 1) % jobs]；每批按 flags
 * 取一块，提交之后放回缓存。上限与两种等待取缺省值。 */
static void
run_cast_clock(uint32_t flags, const int64_t *job_ns, unsigned jobs,
               unsigned batches, struct cast_clock_result *out)
{
   static int64_t done_ns[CAST_POOL + 1];
   struct fetch_env e;

   memset(out, 0, sizeof(*out));
   CHECK(batches <= CAST_POOL);
   if (batches > CAST_POOL)
      return;

   cast_pool_used = 0;
   fetch_env_init(&e, 0);
   done_ns[0] = 0;
   e.done_ns = done_ns;

   for (unsigned k = 1; k <= batches; k++) {
      const int64_t before = e.now_ns;
      struct fetch_bo *f = bounded_create(
         &e, flags, PANFROST_BO_CACHE_BOUNDED_MAX_DEFAULT,
         PANFROST_BO_CACHE_WAIT_MS_DEFAULT * MS_NS,
         PANFROST_BO_CACHE_BOUNDED_WAIT_MS_DEFAULT * MS_NS, k - 1, &out->st);

      CHECK(f != NULL);
      if (!f)
         return;

      if (e.now_ns - before > out->longest_stall_ns)
         out->longest_stall_ns = e.now_ns - before;

      /* 提交：此前的写点都已交给内核（bounded_create 的 submitted 传 k - 1） */
      done_ns[k] = (done_ns[k - 1] > e.now_ns ? done_ns[k - 1] : e.now_ns) +
                   job_ns[(k - 1) % jobs];
      f->write_point = k;
      fetch_put(&e, f);

      if (list_length(&e.bucket) > out->st.max_cached)
         out->st.max_cached = list_length(&e.bucket);
   }

   out->gpu_end_ns = done_ns[batches];
   CHECK(e.lock_errors == 0 && !e.locked);
}

static void
test_cast_board_regress(void)
{
   const uint32_t scratch_flags =
      PAN_BO_INVISIBLE |
      (pan_batch_stack_block_is_large(CAST_BLOCK_BYTES) ? PAN_BO_BOUNDED_REUSE
                                                        : 0);
   const int64_t median[] = { CAST_JOB_MEDIAN_NS };
   struct cast_clock_result before, after;

   /* 投屏块按 pan_job.c 的取法带有上限复用的标志 */
   CHECK(scratch_flags == CAST_FLAGS);

   /* 改动前的取法，每批都按中位 67.8 ms，一段 53 次取块：新建 27 块、等到并复用
    * 26 次，与开发板实测相同；除第一次外每次都先等 50 ms，缓存里积到 27 块 */
   run_cast_clock(PAN_BO_INVISIBLE, median, 1, CAST_SEGMENT_FETCHES, &before);
   CHECK(before.st.new_blocks == 27 && before.st.wait_hits == 26);
   CHECK(before.st.short_waits == CAST_SEGMENT_FETCHES - 1 &&
         before.st.at_limit == 0 && before.st.max_cached == 27);

   /* 现在的取法，同一输入：只建缺省上限的 4 块，其余 49 次都等到并复用，没有一次
    * 超过上限，缓存里不超过 4 块；提交线程每次最多停一批的执行时间；GPU 做完这 53
    * 批的时刻与改动前相同，提交线程等块没有让 GPU 空等 */
   run_cast_clock(scratch_flags, median, 1, CAST_SEGMENT_FETCHES, &after);
   CHECK(after.st.new_blocks == PANFROST_BO_CACHE_BOUNDED_MAX_DEFAULT);
   CHECK(after.st.wait_hits ==
         CAST_SEGMENT_FETCHES - PANFROST_BO_CACHE_BOUNDED_MAX_DEFAULT);
   CHECK(after.st.limit_waits == 47 && after.st.over_limit == 0);
   CHECK(after.st.max_cached == PANFROST_BO_CACHE_BOUNDED_MAX_DEFAULT);
   CHECK(after.longest_stall_ns == CAST_JOB_MEDIAN_NS);
   CHECK(after.gpu_end_ns == before.gpu_end_ns);

   /* 四个分位值混排，这一组的 128 批：改动前新建 79 块；现在仍只建 4 块，其余 124
    * 次都等到并复用，没有一次超过上限；最长停在最大的一批 266 ms 上，远小于达到
    * 上限时的等待上限；GPU 做完的时刻与改动前相同 */
   run_cast_clock(PAN_BO_INVISIBLE, cast_job_mix_ns,
                  sizeof(cast_job_mix_ns) / sizeof(cast_job_mix_ns[0]),
                  CAST_GROUP_JOBS, &before);
   CHECK(before.st.new_blocks == 79 && before.st.wait_hits == 49 &&
         before.st.max_cached == 79);
   run_cast_clock(scratch_flags, cast_job_mix_ns,
                  sizeof(cast_job_mix_ns) / sizeof(cast_job_mix_ns[0]),
                  CAST_GROUP_JOBS, &after);
   CHECK(after.st.new_blocks == PANFROST_BO_CACHE_BOUNDED_MAX_DEFAULT);
   CHECK(after.st.wait_hits ==
         CAST_GROUP_JOBS - PANFROST_BO_CACHE_BOUNDED_MAX_DEFAULT);
   CHECK(after.st.over_limit == 0 &&
         after.st.max_cached == PANFROST_BO_CACHE_BOUNDED_MAX_DEFAULT);
   CHECK(after.longest_stall_ns == CAST_JOB_MAX_NS);
   CHECK(after.gpu_end_ns == before.gpu_end_ns);
}

int
main(void)
{
   test_entry_action();
   test_miss_reason();
   test_evict_stale();
   test_batch_sequence();
   test_reclaim_on_fetch();
   test_put_action();
   test_after_wait();
   test_fetch_core();
   test_wait_gate();
   test_bounded_reuse();
   test_cast_board_regress();

   printf("pan_bo_cache_test: %s (%d checks failed)\n",
          g_failures ? "FAIL" : "PASS", g_failures);
   return g_failures ? 1 : 0;
}
