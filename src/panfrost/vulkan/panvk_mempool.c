/*
 * Copyright © 2018 Alyssa Rosenzweig
 * Copyright (C) 2019 Collabora, Ltd.
 * SPDX-License-Identifier: MIT
 */

#include "panvk_device.h"
#include "panvk_mempool.h"
#include "panvk_priv_bo.h"

#include "kmod/pan_kmod.h"

#ifdef PAN_WDDM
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
panvk_pool_alloc_backing(struct panvk_pool *pool, size_t sz)
{
   size_t bo_sz = ALIGN_POT(MAX2(pool->base.slab_size, sz),
                            panvk_get_gpu_page_size(pool->dev));
   struct panvk_priv_bo *bo = NULL;

   /* If there's a free BO in our BO pool, let's pick it. */
   if (pool->bo_pool && bo_sz == pool->base.slab_size &&
       !list_is_empty(&pool->bo_pool->free_bos)) {
      bo =
         list_first_entry(&pool->bo_pool->free_bos, struct panvk_priv_bo, node);
      list_del(&bo->node);
   } else {
      if (pool->big_bo_pool) {
         list_for_each_entry_safe(struct panvk_priv_bo, pooled_bo,
                                  &pool->big_bo_pool->free_bos, node) {
            const size_t picked_bo_sz = pan_kmod_bo_size(pooled_bo->bo);
            /* check if we have any sufficient match */
            if (picked_bo_sz >= bo_sz) {
               bo = pooled_bo;
               list_del(&bo->node);
               break;
            }
         }
      }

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
   }

   if (bo == NULL)
      return NULL;

#ifdef PAN_WDDM
   panvk_pool_poison_backing(pool, bo);
#endif

   if (pool->props.owns_bos) {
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
       (pool->props.owns_bos || bo_sz <= pool->base.slab_size)) {
      if (!pool->props.owns_bos)
         panvk_priv_bo_unref(pool->transient_bo);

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

   if (pool->props.needs_locking)
      simple_mtx_lock(&pool->lock);

   /* Find or create a suitable BO */
   struct panvk_priv_bo *bo = pool->transient_bo;
   unsigned offset = ALIGN_POT(pool->transient_offset, info.alignment);

   /* If we don't fit, allocate a new backing */
   if (unlikely(bo == NULL || offset + info.size > pan_kmod_bo_size(bo->bo))) {
      bo = panvk_pool_alloc_backing(pool, info.size);
      offset = 0;
   }

   if (bo != NULL && pool->transient_bo == bo) {
      pool->transient_offset = offset + info.size;
      if (!pool->props.owns_bos)
         panvk_priv_bo_ref(bo);
   }

   uint32_t flags = 0;

   if (pool->props.owns_bos)
      flags |= PANVK_PRIV_MEM_OWNED_BY_POOL;

   assert(!((uintptr_t)bo & 7));
   assert(!(flags & ~7));

   struct panvk_priv_mem ret = {
      .bo = (uintptr_t)bo | flags,
      .offset = offset,
   };

   if (pool->props.needs_locking)
      simple_mtx_unlock(&pool->lock);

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

   if (props->prealloc)
      panvk_pool_alloc_backing(pool, pool->base.slab_size);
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
         list_addtail(&bo->node, &bo_pool->free_bos);
         cached_bos++;
         cached_bytes += sz;
      } else {
         panvk_priv_bo_unref(bo);
      }
   }
}

void
panvk_pool_reset(struct panvk_pool *pool)
{
   if (pool->bo_pool) {
      list_splicetail(&pool->bos, &pool->bo_pool->free_bos);
      list_inithead(&pool->bos);
   } else {
      list_for_each_entry_safe(struct panvk_priv_bo, bo, &pool->bos, node) {
         list_del(&bo->node);
         panvk_priv_bo_unref(bo);
      }
   }

   if (pool->big_bo_pool) {
      panvk_big_bo_pool_return(pool->big_bo_pool, &pool->big_bos);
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
}

void
panvk_pool_cleanup(struct panvk_pool *pool)
{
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
