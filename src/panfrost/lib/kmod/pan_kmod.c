/*
 * Copyright © 2023 Collabora, Ltd.
 * SPDX-License-Identifier: MIT
 */

#include <string.h>

/* Linux 来宾档没有 libdrm；WDDM 后端不需要 libdrm 的符号，类型由
 * pan_kmod.h 在 PAN_WDDM && !_WIN32 下补齐。Windows 档用 winshim 的替身，
 * DRM 后端档用系统的 libdrm。 */
#if !defined(PAN_WDDM) || defined(_WIN32)
#include <xf86drm.h>
#endif

#include "util/cache_ops.h"
#include "util/u_memory.h"
#include "util/macros.h"
#include "pan_kmod.h"
#include "pan_kmod_backend.h"

#ifdef PAN_WDDM
#include "pan_wddm_kmod.h"
#else
extern const struct pan_kmod_ops panfrost_kmod_ops;
extern const struct pan_kmod_ops panthor_kmod_ops;

static const struct {
   const char *name;
   const struct pan_kmod_ops *ops;
} drivers[] = {
   {
      "panfrost",
      &panfrost_kmod_ops,
   },
   {
      "panthor",
      &panthor_kmod_ops,
   },
};
#endif

static void *
default_zalloc(const struct pan_kmod_allocator *allocator, size_t size,
               UNUSED bool transient)
{
   return os_calloc(1, size);
}

static void
default_free(const struct pan_kmod_allocator *allocator, void *data)
{
   os_free(data);
}

static const struct pan_kmod_allocator default_allocator = {
   .zalloc = default_zalloc,
   .free = default_free,
};

struct pan_kmod_dev *
pan_kmod_dev_create(int fd, uint32_t flags,
                    const struct pan_kmod_allocator *allocator)
{
#ifdef PAN_WDDM
   /* rk3588gpu-win （③，  底账）WDDM 后端没有 DRM fd 可问
    * 名字，直接选 wddm 后端。fd < 0（WDDM 下 pan_kmod_dev 没有 fd 对应物，物理
    * 设备由 pan_wddm_kmod_dev_create(luid) 直建、base.fd 恒 -1；panvk_vX_device.c
    * 逻辑设备创建把物理设备的 fd 原样传进来）→ 经 ops.dev_create 自枚举适配器、
    * 在本驱动适配器上另开一个 hDevice（一个 pan_kmod_dev = 一个 D3DKMT device，
    *  开发板多适配器时自枚举取第一个，见 pan_wddm_kmod.c）。
    * fd >= 0：兼容路径保留——但 Windows 只编 wddm 后端，没有可按名字匹配的
    * DRM 后端（W1 通道在 WDDM 开发板打不开， ⑧），报错返回 NULL。 */
   if (fd < 0) {
      drmVersion version = { .version_major = 1, .version_minor = 0 };

      if (!allocator)
         allocator = &default_allocator;

      return pan_wddm_kmod_ops.dev_create(fd, flags, &version, allocator);
   }

   mesa_loge("pan_kmod_dev_create(fd=%d): no DRM kmod backend on Windows "
             "(use pan_wddm_kmod_dev_create())", fd);
   return NULL;
#else
   drmVersionPtr version = drmGetVersion(fd);
   struct pan_kmod_dev *dev = NULL;

   if (!version)
      return NULL;

   if (!allocator)
      allocator = &default_allocator;

   for (unsigned i = 0; i < ARRAY_SIZE(drivers); i++) {
      if (!strcmp(drivers[i].name, version->name)) {
         const struct pan_kmod_ops *ops = drivers[i].ops;

         dev = ops->dev_create(fd, flags, version, allocator);
         break;
      }
   }

   drmFreeVersion(version);
   return dev;
#endif
}

void
pan_kmod_dev_destroy(struct pan_kmod_dev *dev)
{
   dev->ops->dev_destroy(dev);
}

struct pan_kmod_bo *
pan_kmod_bo_alloc(struct pan_kmod_dev *dev, struct pan_kmod_vm *exclusive_vm,
                  uint64_t size, uint32_t flags)
{
   return pan_kmod_bo_alloc_why(dev, exclusive_vm, size, flags, NULL);
}

struct pan_kmod_bo *
pan_kmod_bo_alloc_why(struct pan_kmod_dev *dev,
                      struct pan_kmod_vm *exclusive_vm, uint64_t size,
                      uint32_t flags, struct pan_kmod_alloc_failure *why)
{
   struct pan_kmod_alloc_failure unused;
   struct pan_kmod_bo *bo;

   /* 后端只在失败的出口写原因，所以先清零；调用方不要原因时写到局部变量 */
   if (!why)
      why = &unused;
   *why = (struct pan_kmod_alloc_failure){0};

   bo = dev->ops->bo_alloc(dev, exclusive_vm, size, flags, why);
   if (!bo)
      return NULL;

   /* We intentionally don't take the lock when filling the sparse array,
    * because we just created the BO, and haven't exported it yet, so
    * there's no risk of imports racing with our BO insertion.
    */
   struct pan_kmod_bo **slot =
      util_sparse_array_get(&dev->handle_to_bo.array, bo->handle);

   if (!slot) {
      mesa_loge("failed to allocate slot in the handle_to_bo array");
      bo->dev->ops->bo_free(bo);
      *why = (struct pan_kmod_alloc_failure){
         .reason = PAN_KMOD_ALLOC_FAIL_HOST_MEMORY,
         .what = "handle_to_bo array slot",
         .host_size = sizeof(*slot),
      };
      return NULL;
   }

   assert(*slot == NULL);
   *slot = bo;
   return bo;
}

void
pan_kmod_bo_put(struct pan_kmod_bo *bo)
{
   if (!bo)
      return;

   int32_t refcnt = p_atomic_dec_return(&bo->refcnt);

   assert(refcnt >= 0);

   if (refcnt)
      return;

   struct pan_kmod_dev *dev = bo->dev;

   simple_mtx_lock(&dev->handle_to_bo.lock);

   /* If some import took a ref on this BO while we were trying to acquire the
    * lock, skip the destruction.
    */
   if (!p_atomic_read(&bo->refcnt)) {
      struct pan_kmod_bo **slot = (struct pan_kmod_bo **)util_sparse_array_get(
         &dev->handle_to_bo.array, bo->handle);

      assert(slot);
      *slot = NULL;
      bo->dev->ops->bo_free(bo);
   }

   simple_mtx_unlock(&dev->handle_to_bo.lock);
}

struct pan_kmod_bo *
pan_kmod_bo_import(struct pan_kmod_dev *dev, int fd, uint32_t flags)
{
#ifndef PAN_WDDM
   struct pan_kmod_bo *bo = NULL;
   struct pan_kmod_bo **slot;

   simple_mtx_lock(&dev->handle_to_bo.lock);

   uint32_t handle;
   int ret = drmPrimeFDToHandle(dev->fd, fd, &handle);
   if (ret)
      goto err_unlock;

   slot = util_sparse_array_get(&dev->handle_to_bo.array, handle);
   if (!slot)
      goto err_close_handle;

   if (*slot) {
      bo = *slot;

      p_atomic_inc(&bo->refcnt);
   } else {
      size_t size = lseek(fd, 0, SEEK_END);
      if (size == 0 || size == (size_t)-1) {
         mesa_loge("invalid dmabuf size");
         goto err_close_handle;
      }

      bo = dev->ops->bo_import(dev, handle, size, flags);
      if (!bo)
         goto err_close_handle;

      *slot = bo;
   }

   assert(p_atomic_read(&bo->refcnt) > 0);

   simple_mtx_unlock(&dev->handle_to_bo.lock);

   return bo;

err_close_handle:
   drmCloseBufferHandle(dev->fd, handle);

err_unlock:
   simple_mtx_unlock(&dev->handle_to_bo.lock);

   return NULL;
#else
   /* rk3588gpu-win：dmabuf 导入（drmPrimeFDToHandle/drmCloseBufferHandle，
    *   #9/#10）在 Windows 无实现——WDDM 后端没有 PRIME fd 语义，
    * 调用点（panvk_device_memory.c 的 external memory 路径）已被 PAN_WDDM
    * 早退，这里返回 NULL 最后的处理。WDDM 的分配句柄导入不走本函数（句柄不是 fd、
    * 还要 size 与归属）入口是下方 pan_kmod_bo_import_wddm。 */
   return NULL;
#endif
}

#ifdef PAN_WDDM
/* rk3588gpu-win：WDDM 分配句柄导入——上方 DRM 版的 PAN_WDDM 变体（句柄空间不
 * 同：D3DKMT 分配句柄，不是 dmabuf fd；size 由调用方给；多一个归属参数）。
 * 语义与 DRM 分支逐条对齐：同一句柄重复导入必须拿到同一个 pan_kmod_bo 并加
 * 引用——不去重的话，gallium pan_bo.c 的 pan_kmod_bo_put 会对重复那份走
 * bo_free = 销毁还在用的共享分配（验收方案 2）。锁与"查到 → 加引用"的
 * 竞态照上方写法：全程持 handle_to_bo.lock，命中在锁内加引用、未命中在锁内
 * 构造并插槽；pan_kmod_bo_put 的销毁抢同一把锁并重读 refcnt（本文件）。
 * 表是同 DRM 分支那张稀疏数组（定 3：不许按 hAllocation 开
 * 稠密数组），插槽失败/构造失败都不留残余表项。
 *
 * 构造经后端导出 pan_wddm_kmod_bo_import（pan_wddm_kmod.h；PAN_WDDM 下唯一的
 * kmod 后端，与上方 dev_create 直选 wddm 后端同款）归属 / h_rt_resource 是
 * WDDM 专有参数，generic 的 ops->bo_import 签名带不过来，故不走 ops 槽。
 * 该函数的入参约定（调用示例见报告）
 *   h_allocation  = D3DKMT 分配句柄（前端 pfnAllocateCb / OpenResource 拿到）
 *   size          = 分配字节数（前端已知，经 winsys_handle.size 带下来）
 *   owned         = true 创建方（自有）/ false 打开方（借来）
 *   h_rt_resource = owned 时 pfnCreateResource 第 4 参 D3D10DDI_HRTRESOURCE 的
 *                   .handle（与建分配时 D3DDDICB_ALLOCATE.hResource 同值），否则 NULL
 *                   （验收改：hRTResource 不是 D3D10DDIARG_CREATERESOURCE 的成员）
 *   flags         = BO 标志。打开方从分配私有数据判定"只能放在扫描段"时带
 *                   PAN_KMOD_BO_FLAG_SCANOUT_ONLY，没有这一信息的调用方传 0
 * 重复导入以首次的归属与标志为准（参数忽略）——同一进程对同一句柄混用两种归属是
 * 调用方错误（销毁口径会不确定），不做防。
 */
/* 持 handle_to_bo.lock 调用：查到已有 BO 时在锁内加引用，*created 为假；查不到
 * 时构造并插槽，*created 为真。失败回 NULL，不留残余表项。 */
static struct pan_kmod_bo *
bo_import_wddm_locked(struct pan_kmod_dev *dev, uint32_t h_allocation,
                      uint64_t size, bool owned, void *h_rt_resource,
                      uint32_t flags, bool *created)
{
   struct pan_kmod_bo *bo;
   struct pan_kmod_bo **slot;

   *created = false;
   slot = util_sparse_array_get(&dev->handle_to_bo.array, h_allocation);
   if (!slot) {
      mesa_loge("failed to allocate slot in the handle_to_bo array");
      return NULL;
   }

   if (*slot) {
      /* 查到 → 加引用在锁内完成：pan_kmod_bo_put 的销毁也抢这把锁并重读
       * refcnt，两侧不可能交错拆掉还在用的 BO */
      bo = *slot;
      p_atomic_inc(&bo->refcnt);
   } else {
      /* 无效句柄（0）与 size 0 在那里被拒；失败不写 *slot，不留残余表项 */
      bo = pan_wddm_kmod_bo_import(dev, h_allocation, size, owned,
                                   h_rt_resource, flags);
      if (!bo)
         return NULL;

      *slot = bo;
      *created = true;
   }

   /* 记下这次导入是哪一侧（自有 / 打开来的）：同一进程打开自己建的分配时，
    * 运行时可能回同一个分配句柄，命中加引用时归属与销毁句柄仍是创建方的。两侧
    * 都导入过的 BO 在创建方销毁时要交还归属，最后一次放只 Unlock2（实现在
    * pan_wddm_kmod.c 的 pan_wddm_kmod_dev_forget_rt_resource）。 */
   pan_wddm_kmod_bo_note_import(bo, owned);

   assert(p_atomic_read(&bo->refcnt) > 0);
   return bo;
}

struct pan_kmod_bo *
pan_kmod_bo_import_wddm(struct pan_kmod_dev *dev, uint32_t h_allocation,
                        uint64_t size, bool owned, void *h_rt_resource,
                        uint32_t flags)
{
   struct pan_kmod_bo *bo;
   bool created;

   simple_mtx_lock(&dev->handle_to_bo.lock);
   bo = bo_import_wddm_locked(dev, h_allocation, size, owned, h_rt_resource,
                              flags, &created);
   simple_mtx_unlock(&dev->handle_to_bo.lock);

   return bo;
}

/* 按共享句柄打开之后的导入（声明处有说明）。是否新建与打开档的三个句柄都在同一
 * 段锁内决定与写入：两个线程同时导入同一分配时，只有构造 BO 的一方 *created 为
 * 真并把这次打开记到 BO 上，另一方关掉自己多余的打开；命中的一方在锁内取到的
 * BO 上，这三个句柄已经写好。 */
struct pan_kmod_bo *
pan_kmod_bo_import_wddm_opened(struct pan_kmod_dev *dev, uint32_t h_allocation,
                               uint64_t size, uint32_t h_resource,
                               uint32_t h_keyed_mutex, uint32_t h_sync_object,
                               bool *created)
{
   struct pan_kmod_bo *bo;

   simple_mtx_lock(&dev->handle_to_bo.lock);
   bo = bo_import_wddm_locked(dev, h_allocation, size, false, NULL, 0, created);
   if (bo && *created)
      pan_wddm_kmod_bo_mark_opened(bo, h_resource, h_keyed_mutex,
                                   h_sync_object);
   simple_mtx_unlock(&dev->handle_to_bo.lock);

   return bo;
}

bool
pan_kmod_bo_disown_wddm(struct pan_kmod_bo *bo)
{
   struct pan_kmod_dev *dev = bo->dev;
   bool disowned = false;

   simple_mtx_lock(&dev->handle_to_bo.lock);
   if (p_atomic_read(&bo->refcnt) == 1)
      disowned = pan_wddm_kmod_bo_disown(bo);
   simple_mtx_unlock(&dev->handle_to_bo.lock);

   return disowned;
}
#endif /* PAN_WDDM */

void
pan_kmod_flush_bo_map_syncs_locked(struct pan_kmod_dev *dev)
{
   ASSERTED int ret = dev->ops->flush_bo_map_syncs(dev);
   assert(!ret);

   util_dynarray_foreach(&dev->pending_bo_syncs.array,
                         struct pan_kmod_deferred_bo_sync, sync)
      sync->bo->has_pending_deferred_syncs = false;

   util_dynarray_clear(&dev->pending_bo_syncs.array);
}

void
pan_kmod_flush_bo_map_syncs(struct pan_kmod_dev *dev)
{
   if (dev->props.is_io_coherent)
      return;

   /* Barrier to make sure all flush/invalidate requests are effective. */
   if (p_atomic_xchg(&dev->pending_bo_syncs.user_cache_ops_pending, false))
      util_post_flush_inval_fence();

   /* This can be racy, but that's fine, because we expect a future call to
    * pan_kmod_flush_bo_map_syncs() if new ops are being added while we check
    * this value.
    */
   if (!util_dynarray_num_elements(&dev->pending_bo_syncs.array,
                                   struct pan_kmod_deferred_bo_sync))
      return;

   simple_mtx_lock(&dev->pending_bo_syncs.lock);
   pan_kmod_flush_bo_map_syncs_locked(dev);
   simple_mtx_unlock(&dev->pending_bo_syncs.lock);
}

/* Arbitrary limit for now. Pick something bigger or make it configurable if it
 * becomes problematic.
 */
#define MAX_PENDING_SYNC_OPS 4096

void
pan_kmod_queue_bo_map_sync(struct pan_kmod_bo *bo, uint64_t bo_offset,
                           void *cpu_ptr, uint64_t range,
                           enum pan_kmod_bo_sync_type type)
{
   struct pan_kmod_dev *dev = bo->dev;

   /* Nothing to do if the buffer is IO coherent or if the BO is not mapped
    * cacheable.
    */
   if (!(bo->flags & PAN_KMOD_BO_FLAG_WB_MMAP) ||
       (bo->flags & PAN_KMOD_BO_FLAG_IO_COHERENT))
      return;

   /* If we have userspace cache flushing ops, use them instead of trapping
    * through to the kernel.
    */
   if (pan_kmod_can_sync_bo_map_from_userland(dev)) {
      /* Pre-flush needs to be executed before each flush/inval operation, but
       * we can batch the post flush/inval fence. util_pre_flush_fence() being
       * a NOP on aarch64, it's effectively free there, but we keep it here for
       * clarity (not sure we care about Mali on x86 to be honest :D).
       */
      util_pre_flush_fence();

      if (type == PAN_KMOD_BO_SYNC_CPU_CACHE_FLUSH)
         util_flush_range_no_fence(cpu_ptr, range);
      else
         util_flush_inval_range_no_fence(cpu_ptr, range);

      /* The util_pre_flush_inval_fence() is inserted by
       * pan_kmod_flush_bo_map_syncs() to avoid unnecessary serialization when
       * flush/invalidate operations are batched.
       */
      p_atomic_set(&dev->pending_bo_syncs.user_cache_ops_pending, true);
      return;
   }

   simple_mtx_lock(&dev->pending_bo_syncs.lock);

   /* If we reach the limit, flush the pending ops before queuing new ones. */
   if (util_dynarray_num_elements(&dev->pending_bo_syncs.array,
                                  struct pan_kmod_deferred_bo_sync) >=
       MAX_PENDING_SYNC_OPS)
      pan_kmod_flush_bo_map_syncs_locked(dev);

   uint64_t start = bo_offset & ~((uint64_t)util_cache_granularity() - 1);
   uint64_t end = ALIGN_POT(bo_offset + range, util_cache_granularity());

   struct pan_kmod_deferred_bo_sync new_sync = {
      .bo = bo,
      .start = start,
      .size = end - start,
      .type = type,
      /* start 是 bo_offset 向下取整到缓存粒度的结果，cpu_ptr 对应 bo_offset，
       * 所以起点地址要往回减这一段（见 pan_wddm_kmod.c 的
       * wddm_flush_bo_map_syncs：内核按这个地址做维护） */
      .cpu_ptr = (uint8_t *)cpu_ptr - (bo_offset - start),
   };

   bo->has_pending_deferred_syncs = true;
   util_dynarray_append(&dev->pending_bo_syncs.array, new_sync);

   simple_mtx_unlock(&dev->pending_bo_syncs.lock);
}
