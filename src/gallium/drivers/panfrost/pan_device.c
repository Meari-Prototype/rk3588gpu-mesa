/*
 * Copyright (C) 2019 Collabora, Ltd.
 * SPDX-License-Identifier: MIT
 */

#include <xf86drm.h>

#include "drm-uapi/panfrost_drm.h"
#include "util/hash_table.h"
#include "util/macros.h"
#include "util/u_math.h"
#include "util/u_thread.h"
#include "pan_bo.h"
#include "pan_device.h"
#include "pan_encoder.h"
#include "pan_samples.h"
#include "pan_util.h"
#include "wrap.h"

/* DRM_PANFROST_PARAM_TEXTURE_FEATURES0 will return a bitmask of supported
 * compressed formats, so we offer a helper to test if a format is supported */

bool
panfrost_supports_compressed_format(struct panfrost_device *dev,
                                    unsigned texfeat_bit)
{
   assert(texfeat_bit < 32);
   return dev->compressed_formats & BITFIELD_BIT(texfeat_bit);
}

int
#ifdef _WIN32
panfrost_open_device(void *memctx, struct pan_kmod_dev *kmod_dev,
                     struct panfrost_device *dev)
#else
panfrost_open_device(void *memctx, int fd, struct panfrost_device *dev)
#endif
{
   dev->memctx = memctx;

#ifdef _WIN32
   /* kmod dev 的所有权在调用时即转入本函数，此后无论成败都由下面
    * err_free_kmod_dev 起的回滚或 panfrost_close_device 毁掉。WDDM dev 的
    * base.fd 恒 -1（pan_wddm_kmod.c），OWNS_FD 对它没有意义；而
    * pan_kmod_dev_cleanup 见到它会 close(-1)，所以在这里清掉。 */
   dev->kmod.dev = kmod_dev;
   if (!dev->kmod.dev)
      return -1;
   dev->kmod.dev->flags &= ~(uint32_t)PAN_KMOD_DEV_FLAG_OWNS_FD;
#else
   dev->kmod.dev = pan_kmod_dev_create(fd, PAN_KMOD_DEV_FLAG_OWNS_FD, NULL);
   if (!dev->kmod.dev) {
      close(fd);
      return -1;
   }
#endif

   dev->arch = pan_arch(dev->kmod.dev->props.gpu_id);
   dev->model = pan_get_model(dev->kmod.dev->props.gpu_id,
                              dev->kmod.dev->props.gpu_variant);

   /* If we don't recognize the model, bail early */
   if (!dev->model)
      goto err_free_kmod_dev;

   /* 48bit address space max, with the lower 32MB reserved. We clamp
    * things so it matches kmod VA range limitations.
    */
   uint64_t user_va_start =
      pan_clamp_to_usable_va_range(dev->kmod.dev, PAN_VA_USER_START);
   uint64_t user_va_end =
      pan_clamp_to_usable_va_range(dev->kmod.dev, PAN_VA_USER_END);

   dev->kmod.vm = pan_kmod_vm_create(
      dev->kmod.dev, PAN_KMOD_VM_FLAG_AUTO_VA | PAN_KMOD_VM_FLAG_TRACK_ACTIVITY,
      user_va_start, user_va_end - user_va_start);
   if (!dev->kmod.vm)
      goto err_free_kmod_dev;

   dev->core_count =
      pan_query_core_count(&dev->kmod.dev->props, &dev->core_id_range);
   dev->thread_tls_alloc = pan_query_thread_tls_alloc(&dev->kmod.dev->props);
   dev->optimal_tib_size = pan_query_optimal_tib_size(dev->arch, dev->model);
   dev->optimal_z_tib_size =
      pan_query_optimal_z_tib_size(dev->arch, dev->model);
   dev->compressed_formats =
      pan_query_compressed_formats(&dev->kmod.dev->props);
   dev->tiler_features = pan_query_tiler_features(&dev->kmod.dev->props);
   dev->has_afbc = pan_query_afbc(&dev->kmod.dev->props);
   dev->has_afrc = pan_query_afrc(&dev->kmod.dev->props);
   dev->formats = pan_format_table(dev->arch);
   dev->blendable_formats = pan_blendable_format_table(dev->arch);

   util_sparse_array_init(&dev->bo_map, sizeof(struct panfrost_bo), 512);
#ifdef _WIN32
   /* 从这一行起到 return 0 之间失败的，由 err_free_all_state 起的两段回滚拆掉；
    * 成功之后只在 panfrost_close_device 中拆 */
   util_idalloc_mt_init(&dev->bo_slots, 256, true);
   util_sparse_array_init(&dev->bo_slot_map, sizeof(struct panfrost_bo *), 512);
   simple_mtx_init(&dev->gpu_va_sync_lock, mtx_plain);
#endif

   simple_mtx_init(&dev->bo_cache.lock, mtx_plain);
   list_inithead(&dev->bo_cache.lru);

   for (unsigned i = 0; i < ARRAY_SIZE(dev->bo_cache.buckets); ++i)
      list_inithead(&dev->bo_cache.buckets[i]);

   /* Initialize pandecode before we start allocating */
   if (dev->debug & (PAN_DBG_TRACE | PAN_DBG_SYNC))
      dev->decode_ctx = pandecode_create_context(!(dev->debug & PAN_DBG_TRACE));

   /* Tiler heap is internally required by the tiler, which can only be
    * active for a single job chain at once, so a single heap can be
    * shared across batches/contextes.
    *
    * Heap management is completely different on CSF HW, don't allocate the
    * heap BO in that case.
    */

   if (dev->arch < 10) {
      dev->tiler_heap = panfrost_bo_create(
         dev, 128 * 1024 * 1024, PAN_BO_INVISIBLE | PAN_BO_GROWABLE, "Tiler heap");
      if (!dev->tiler_heap)
         goto err_free_device_state;   /* submit_lock 还没初始化 */
   }

   simple_mtx_init(&dev->submit_lock, mtx_plain);

   /* Done once on init */
   dev->sample_positions = panfrost_bo_create(
      dev, pan_sample_positions_buffer_size(), 0, "Sample positions");
   if (!dev->sample_positions)
      goto err_free_all_state;

   pan_upload_sample_positions(dev->sample_positions->ptr.cpu);
   return 0;

/* 稀疏数组、槽位分配器、BO 缓存与锁都初始化之后失败的拆法：次序与
 * panfrost_close_device 相同，每样只拆一次。跳到这里的有 tiler heap（只有
 * submit_lock 还没初始化，它紧随其后、失败时不拆）与 sample positions（全部都已
 * 初始化）。调用方 pan_screen.c 在建屏失败后只 ralloc_free 屏，不调
 * panfrost_close_device，所以回滚必须在这里做完：放掉的两个 BO 会进 BO 缓存，缓存
 * 要全部淘汰，否则块与它们的 kmod BO 随设备指针一起丢掉 */
err_free_all_state:
   simple_mtx_destroy(&dev->submit_lock);
err_free_device_state:
   panfrost_bo_unreference(dev->tiler_heap);
   panfrost_bo_unreference(dev->sample_positions);
   panfrost_bo_cache_evict_all(dev);
#ifdef _WIN32
   /* 放掉访问记录持有的栅栏引用：销毁同步对象要用 kmod 设备，在它之前放 */
   panfrost_device_gpu_va_sync_fini(dev);
   simple_mtx_destroy(&dev->gpu_va_sync_lock);
#endif
   simple_mtx_destroy(&dev->bo_cache.lock);
   util_sparse_array_finish(&dev->bo_map);
#ifdef _WIN32
   util_sparse_array_finish(&dev->bo_slot_map);
   util_idalloc_mt_fini(&dev->bo_slots);
#endif

/* 更早的失败（认不出型号、建 VM 失败）：上面那些对象还没初始化，只拆已经有
 * 的东西。kmod 设备的所有权在进入本函数时即转入，成败都由这里销毁 */
err_free_kmod_dev:
   if (dev->decode_ctx)
      pandecode_destroy_context(dev->decode_ctx);

   if (dev->kmod.vm)
      pan_kmod_vm_destroy(dev->kmod.vm);

   pan_kmod_dev_destroy(dev->kmod.dev);
   dev->kmod.dev = NULL;
   return -1;
}

void
panfrost_close_device(struct panfrost_device *dev)
{
   /* If we don't recognize the model, the rest of the device won't exist,
    * we will have early-exited the device open.
    */
   if (dev->model) {
      simple_mtx_destroy(&dev->submit_lock);
      panfrost_bo_unreference(dev->tiler_heap);
      panfrost_bo_unreference(dev->sample_positions);
      panfrost_bo_cache_evict_all(dev);
#ifdef _WIN32
      /* 放掉访问记录持有的栅栏引用：销毁同步对象要用 kmod 设备，在它之前放 */
      panfrost_device_gpu_va_sync_fini(dev);
      simple_mtx_destroy(&dev->gpu_va_sync_lock);
#endif
      /* 设备销毁时写一行 BO 缓存的总数。逐次行只在前几条
       * 露头，有这一行才能按整个生命期判"稳态还新建多少块"。只读计数器、
       * 写一行 info，不改下面的释放顺序。 */
      panfrost_bo_cache_log_stats("device destroy");
      simple_mtx_destroy(&dev->bo_cache.lock);
      util_sparse_array_finish(&dev->bo_map);
#ifdef _WIN32
      util_sparse_array_finish(&dev->bo_slot_map);
      util_idalloc_mt_fini(&dev->bo_slots);
#endif
   }

   if (dev->kmod.vm)
      pan_kmod_vm_destroy(dev->kmod.vm);

   if (dev->kmod.dev)
      pan_kmod_dev_destroy(dev->kmod.dev);
}
