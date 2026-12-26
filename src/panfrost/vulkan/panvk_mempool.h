/*
 * Copyright © 2017-2018 Alyssa Rosenzweig
 * SPDX-License-Identifier: MIT
 */

#ifndef __PANVK_POOL_H__
#define __PANVK_POOL_H__

#include "panvk_priv_bo.h"

#include "kmod/pan_kmod.h"
#include "pan_pool.h"

#include "util/list.h"
#include "util/simple_mtx.h"

#ifdef PAN_WDDM
/* rk3588gpu-win：带栅栏快照的缓存条目（每个缓存块一条，块从 free_bos 借出或
 * 缓存清理时摘除）。panvk_priv_bo 由别的任务在改，快照存在这里、不改它。 */
struct panvk_bo_pool_entry {
   struct list_head node;
   struct panvk_priv_bo *bo;
   unsigned n_points;
   struct panvk_retire_point points[PANVK_RETIRE_MAX_POINTS];
};
#endif

struct panvk_bo_pool {
   /* 空闲块链表（struct panvk_priv_bo 经自己的 node 挂在这里）。借出前按
    * panvk_bo_pool_entry 的快照判定栅栏点是否都已到（见 mempool.c）。 */
   struct list_head free_bos;
#ifdef PAN_WDDM
   struct list_head cached_meta;
#endif
   /* rk3588gpu-win：缓存高水位，0 表示不按该项限量（slab 池沿用原行为）。
    * 设备级无主池与 big_bo 池用它们防止把抖动换成显存/VA 只涨不落。 */
   uint32_t max_bos;
   uint64_t max_bytes;
};

static inline void
panvk_bo_pool_init(struct panvk_bo_pool *bo_pool)
{
   list_inithead(&bo_pool->free_bos);
#ifdef PAN_WDDM
   list_inithead(&bo_pool->cached_meta);
#endif
   bo_pool->max_bos = 0;
   bo_pool->max_bytes = 0;
}

void panvk_bo_pool_cleanup(struct panvk_bo_pool *bo_pool);

struct panvk_pool_properties {
   /* BO flags to use in the pool */
   unsigned create_flags;

   /* Allocation granularity. */
   size_t slab_size;

   /* Label for created BOs */
   const char *label;

   /* When false, BOs allocated by the pool are not retained by the pool
    * when they leave the transient_bo field. */
   bool owns_bos;

   /* If pool is shared and not externally protected, this should be true. */
   bool needs_locking;

   bool prealloc;

   /* rk3588gpu-win：设备级无主共享池（rw/rw_nc/exec）的缓存模式。池自己为每块
    * 持一份引用、活块挂 pool->live_bos；最后一个使用者 free 后（引用只剩池这
    * 一份）把块按栅栏快照收进 bo_pool，借出前判定到点才复用。为 false 时
    * owns_bos=false 的老语义不变（给单测替身池用）。 */
   bool cache_unowned;
};

/* Represents grow-only memory. It may be owned by the batch (OpenGL), or may
   be unowned for persistent uploads. */

struct panvk_pool {
   /* Inherit from pan_pool */
   struct pan_pool base;

   /* Parent device for allocation */
   struct panvk_device *dev;

   /* Pool properties. */
   struct panvk_pool_properties props;

   /* Before allocating a new BO, check if the BO pool has free BOs.
    * When returning BOs, if bo_pool != NULL, return them to this bo_pool.
    */
   struct panvk_bo_pool *bo_pool;

   /* Before allocating a new big BO, check if the BO pool has a sufficiently sized BO.
    * When returning big BOs, if big_bo_pool != NULL, return them to this big_bo_pool.
    */
   struct panvk_bo_pool *big_bo_pool;

   /* BOs allocated by this pool */
   struct list_head bos;
   struct list_head big_bos;
   /* rk3588gpu-win：cache_unowned 池持有的活块（每块含池自己的一份引用）。 */
   struct list_head live_bos;
   unsigned bo_count;

   /* Lock used to protect allocation when the pool is shared. */
   simple_mtx_t lock;

   /* Current transient BO */
   struct panvk_priv_bo *transient_bo;

   /* Within the topmost transient BO, how much has been used? */
   unsigned transient_offset;
};

static inline struct panvk_pool *
to_panvk_pool(struct pan_pool *pool)
{
   return container_of(pool, struct panvk_pool, base);
}

void panvk_pool_init(struct panvk_pool *pool, struct panvk_device *dev,
                     struct panvk_bo_pool *bo_pool,
                     struct panvk_bo_pool *big_bo_pool,
                     const struct panvk_pool_properties *props);

void panvk_pool_reset(struct panvk_pool *pool);

void panvk_pool_cleanup(struct panvk_pool *pool);

static inline unsigned
panvk_pool_num_bos(struct panvk_pool *pool)
{
   return pool->bo_count;
}

void panvk_pool_get_bo_handles(struct panvk_pool *pool, uint32_t *handles);

void panvk_pool_flush_maps(struct panvk_pool *pool);
void panvk_pool_invalidate_maps(struct panvk_pool *pool);

enum panvk_priv_mem_flags {
   PANVK_PRIV_MEM_OWNED_BY_POOL = BITFIELD_BIT(0),
   /* rk3588gpu-win：第 1~2 位存 cache_unowned 设备池的池号（见
    * enum panvk_priv_mem_pool_index），free_mem 据此把块还给该池。0 = 不是这类
    * 句柄（自有池或无主老语义池）。 */
   PANVK_PRIV_MEM_POOL_INDEX_SHIFT = 1,
   PANVK_PRIV_MEM_POOL_INDEX_MASK = 0x6,
};

enum panvk_priv_mem_pool_index {
   PANVK_DEV_MEMPOOL_NONE = 0,
   PANVK_DEV_MEMPOOL_RW = 1,
   PANVK_DEV_MEMPOOL_RW_NC = 2,
   PANVK_DEV_MEMPOOL_EXEC = 3,
};

/* rk3588gpu-win：cache_unowned 设备池的句柄释放：扣掉使用者引用，若只剩池那
 * 一份引用则按栅栏快照把块收回该池的 bo_pool 缓存。实现在 mempool.c。 */
void panvk_pool_free_cached_mem(struct panvk_priv_bo *bo, unsigned pool_index);

struct panvk_priv_mem {
   uintptr_t bo;
   unsigned offset;
};

#define PANVK_PRIV_MEM_FLAGS_MASK ((uintptr_t)7)

static struct panvk_priv_bo *
panvk_priv_mem_bo(struct panvk_priv_mem mem)
{
   return (struct panvk_priv_bo *)(mem.bo & ~PANVK_PRIV_MEM_FLAGS_MASK);
}

static uint32_t
panvk_priv_mem_flags(struct panvk_priv_mem mem)
{
   return mem.bo & PANVK_PRIV_MEM_FLAGS_MASK;
}

static inline bool
panvk_priv_mem_check_alloc(struct panvk_priv_mem mem)
{
   return panvk_priv_mem_bo(mem) != NULL;
}

static inline uint64_t
panvk_priv_mem_dev_addr(struct panvk_priv_mem mem)
{
   struct panvk_priv_bo *bo = panvk_priv_mem_bo(mem);

   return bo ? bo->addr.dev + mem.offset : 0;
}

static inline void *
panvk_priv_mem_host_addr(struct panvk_priv_mem mem)
{
   struct panvk_priv_bo *bo = panvk_priv_mem_bo(mem);

   return bo && bo->addr.host ? (uint8_t *)bo->addr.host + mem.offset : NULL;
}

static inline void
panvk_priv_mem_flush(struct panvk_priv_mem mem, uint64_t offset, size_t size)
{
   struct panvk_priv_bo *bo = panvk_priv_mem_bo(mem);

   pan_kmod_queue_bo_map_sync(bo->bo, mem.offset + offset,
                              (uint8_t *)panvk_priv_mem_host_addr(mem) + offset,
                              size, PAN_KMOD_BO_SYNC_CPU_CACHE_FLUSH);
}

static inline void
panvk_priv_mem_invalidate(struct panvk_priv_mem mem, uint64_t offset, size_t size)
{
   struct panvk_priv_bo *bo = panvk_priv_mem_bo(mem);

   pan_kmod_queue_bo_map_sync(bo->bo, mem.offset + offset,
                              (uint8_t *)panvk_priv_mem_host_addr(mem) + offset,
                              size,
                              PAN_KMOD_BO_SYNC_CPU_CACHE_FLUSH_AND_INVALIDATE);
}

static inline void *
panvk_priv_mem_write_start(struct panvk_priv_mem mem, uint64_t offset)
{
   return (uint8_t *)panvk_priv_mem_host_addr(mem) + offset;
}

static inline void *
panvk_priv_mem_write_end(struct panvk_priv_mem mem, uint64_t offset, size_t size)
{
   struct panvk_priv_bo *bo = panvk_priv_mem_bo(mem);

   if (bo->bo->flags & PAN_KMOD_BO_FLAG_WB_MMAP)
      panvk_priv_mem_flush(mem, offset, size);

   return NULL;
}

#define panvk_priv_mem_write_array(mem__, offset__, type__, count__, name__)   \
   for (type__ *name__ = panvk_priv_mem_write_start(mem__, offset__); name__;  \
        name__ = panvk_priv_mem_write_end(mem__, offset__,                     \
                                          sizeof(*name__) * count__))

#define panvk_priv_mem_write(mem__, offset__, type__, name__)                  \
   panvk_priv_mem_write_array(mem__, offset__, type__, 1, name__)

#define panvk_priv_mem_write_desc(mem__, offset__, type__, name__)             \
   panvk_priv_mem_write(mem__, offset__, MALI_##type__##_PACKED_T, pdesc__)    \
      pan_pack(pdesc__, type__, name__)

static inline const void *
panvk_priv_mem_readback_start(struct panvk_priv_mem mem, uint64_t offset,
                              size_t size)
{
   struct panvk_priv_bo *bo = panvk_priv_mem_bo(mem);

   assert(bo->bo && bo->addr.host);

   if (bo->bo->flags & PAN_KMOD_BO_FLAG_WB_MMAP) {
      /* We need to invalidate before we can read back. */
      panvk_priv_mem_invalidate(mem, offset, size);
      pan_kmod_flush_bo_map_syncs(bo->bo->dev);
   }

   return (uint8_t *)panvk_priv_mem_host_addr(mem) + offset;
}

#define panvk_priv_mem_readback_array(mem__, offset__, type__, count__,        \
                                      name__)                                  \
   for (const type__ *name__ = panvk_priv_mem_readback_start(                  \
           mem__, offset__, sizeof(*name__) * count__);                        \
        name__; name__ = NULL)

#define panvk_priv_mem_readback(mem__, offset__, type__, name__)               \
   panvk_priv_mem_readback_array(mem__, offset__, type__, 1, name__)

#define panvk_priv_mem_rmw_array(mem__, offset__, type__, count__, name__)     \
   for (type__ *name__ = (void *)panvk_priv_mem_readback_start(                \
           mem__, offset__, sizeof(*name__) * count__);                        \
        name__; name__ = panvk_priv_mem_write_end(mem__, offset__,             \
                                                  sizeof(*name__) * count__))

#define panvk_priv_mem_rmw(mem__, offset__, type__, name__)                    \
   panvk_priv_mem_rmw_array(mem__, offset__, type__, 1, name__)

struct panvk_pool_alloc_info {
   size_t size;
   unsigned alignment;
};

static inline struct panvk_pool_alloc_info
panvk_pool_descs_to_alloc_info(const struct pan_desc_alloc_info *descs)
{
   struct panvk_pool_alloc_info alloc_info = {
      .alignment = descs[0].align,
   };

   for (unsigned i = 0; descs[i].size; i++)
      alloc_info.size += descs[i].size * descs[i].nelems;

   return alloc_info;
}

struct panvk_priv_mem panvk_pool_alloc_mem(struct panvk_pool *pool,
                                           struct panvk_pool_alloc_info info);

static inline void
panvk_pool_free_mem(struct panvk_priv_mem *mem)
{
   struct panvk_priv_bo *bo = panvk_priv_mem_bo(*mem);
   uint32_t flags = panvk_priv_mem_flags(*mem);

   if (bo) {
      if (unlikely(flags & PANVK_PRIV_MEM_POOL_INDEX_MASK))
         panvk_pool_free_cached_mem(
            bo, (flags & PANVK_PRIV_MEM_POOL_INDEX_MASK) >>
                   PANVK_PRIV_MEM_POOL_INDEX_SHIFT);
      else if (likely(!(flags & PANVK_PRIV_MEM_OWNED_BY_POOL)))
         panvk_priv_bo_unref(bo);

      memset(mem, 0, sizeof(*mem));
   }
}

static inline struct panvk_priv_mem
panvk_pool_upload_aligned(struct panvk_pool *pool, const void *data, size_t sz,
                          unsigned alignment)
{
   struct panvk_pool_alloc_info info = {
      .size = sz,
      .alignment = alignment,
   };

   struct panvk_priv_mem mem = panvk_pool_alloc_mem(pool, info);
   void *host_addr = panvk_priv_mem_host_addr(mem);
   if (likely(host_addr != NULL)) {
      memcpy(host_addr, data, sz);
      panvk_priv_mem_flush(mem, 0, sz);
   }
   return mem;
}

#define panvk_pool_alloc_desc(pool, name)                                      \
   panvk_pool_alloc_mem(pool, panvk_pool_descs_to_alloc_info(                  \
                                 PAN_DESC_AGGREGATE(PAN_DESC(name))))

#define panvk_pool_alloc_desc_array(pool, count, name)                         \
   panvk_pool_alloc_mem(pool,                                                  \
                        panvk_pool_descs_to_alloc_info(                        \
                           PAN_DESC_AGGREGATE(PAN_DESC_ARRAY(count, name))))

#define panvk_pool_alloc_desc_aggregate(pool, ...)                             \
   panvk_pool_alloc_mem(                                                       \
      pool, panvk_pool_descs_to_alloc_info(PAN_DESC_AGGREGATE(__VA_ARGS__)))

#endif
