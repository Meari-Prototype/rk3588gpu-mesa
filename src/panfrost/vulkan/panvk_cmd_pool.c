/*
 * Copyright © 2021 Collabora Ltd.
 *
 * Derived from tu_cmd_buffer.c which is:
 * Copyright © 2016 Red Hat.
 * Copyright © 2016 Bas Nieuwenhuizen
 * Copyright © 2015 Intel Corporation
 *
 * SPDX-License-Identifier: MIT
 */

#include "panvk_cmd_pool.h"
#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_priv_bo.h"
#include "vk_common_entrypoints.h"

#include "vk_alloc.h"
#include "vk_log.h"

#ifdef _WIN32
/* 视频命令缓冲是独立类型，它的 ops 与 3D 不同：视频队列族的池在 vk_command_pool_init
 * 之后换成它（下列一处）。视频代码只在 Windows 档编，别的目标上这个头不存在。 */
#include "panvk_video_cmd.h"
#endif

VKAPI_ATTR VkResult VKAPI_CALL
panvk_CreateCommandPool(VkDevice _device,
                        const VkCommandPoolCreateInfo *pCreateInfo,
                        const VkAllocationCallbacks *pAllocator,
                        VkCommandPool *pCmdPool)
{
   VK_FROM_HANDLE(panvk_device, device, _device);
   struct panvk_cmd_pool *pool;

   pool = vk_alloc2(&device->vk.alloc, pAllocator, sizeof(*pool), 8,
                    VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
   if (pool == NULL)
      return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);

   VkResult result =
      vk_command_pool_init(&device->vk, &pool->vk, pCreateInfo, pAllocator);
   if (result != VK_SUCCESS) {
      vk_free2(&device->vk.alloc, pAllocator, pool);
      return result;
   }

#ifdef _WIN32
   /* 视频的两个族（解码与编码）的池分出的命令缓冲都是视频的一份。
    * vk_command_pool_init 已按设备的 ops 填过一次，这里按族换掉。视频命令缓冲不建
    * panvk 命令缓冲的资源（cs_bo_pool 等对它是空的），复位与裁剪走运行时与视频 ops
    * 的路径。
    *
    * 两族共用同一个视频命令缓冲类型与同一张 ops 表：两种族的命令缓冲装的是同一张
    * 记录链表，执行一侧按记录种类分（解码的记录由解码的一段执行，编码的记录由编码
    * 的一段执行）。因此这里只需判"是不是视频族"，不分成两份。
    *
    * 应用给的是族号，先经换算取种类再判断。 */
   const struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(device->vk.physical);
   const enum panvk_queue_family kind =
      panvk_queue_family_kind(phys_dev, pCreateInfo->queueFamilyIndex);

   if (kind == PANVK_QUEUE_FAMILY_VIDEO_DECODE ||
       kind == PANVK_QUEUE_FAMILY_VIDEO_ENCODE)
      pool->vk.command_buffer_ops = &panvk_video_cmd_buffer_ops;
#endif

   panvk_bo_pool_init(&pool->cs_bo_pool);
   panvk_bo_pool_init(&pool->desc_bo_pool);
   panvk_bo_pool_init(&pool->varying_bo_pool);
   panvk_bo_pool_init(&pool->tls_bo_pool);
   panvk_bo_pool_init(&pool->tls_big_bo_pool);
   panvk_bo_pool_init(&pool->cs_big_bo_pool);
   panvk_bo_pool_init(&pool->desc_big_bo_pool);
#ifdef PAN_WDDM
   /* rk3588gpu-win：带栅栏判定的缓存在高水位就逐出（unref 经延迟释放表，不会
    * 早于 GPU），免得复位快于 GPU 完成时缓存无限涨。64 块 / 64 MiB 每池。 */
   struct panvk_bo_pool *slab_pools[] = {
      &pool->cs_bo_pool,    &pool->desc_bo_pool,    &pool->varying_bo_pool,
      &pool->tls_bo_pool,   &pool->tls_big_bo_pool, &pool->cs_big_bo_pool,
      &pool->desc_big_bo_pool,
   };
   for (unsigned i = 0; i < ARRAY_SIZE(slab_pools); i++) {
      slab_pools[i]->max_bos = 64;
      slab_pools[i]->max_bytes = 64ull * 1024 * 1024;
   }
#endif
   list_inithead(&pool->push_sets);
   pool->shared_tls = NULL;
   *pCmdPool = panvk_cmd_pool_to_handle(pool);
   return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL
panvk_DestroyCommandPool(VkDevice _device, VkCommandPool commandPool,
                         const VkAllocationCallbacks *pAllocator)
{
   VK_FROM_HANDLE(panvk_device, device, _device);
   VK_FROM_HANDLE(panvk_cmd_pool, pool, commandPool);

   if (!pool)
      return;

   vk_command_pool_finish(&pool->vk);

   /* 命令缓冲已在上一步销毁并放掉各自的引用 */
   panvk_priv_bo_unref(pool->shared_tls);

   panvk_bo_pool_cleanup(&pool->cs_bo_pool);
   panvk_bo_pool_cleanup(&pool->desc_bo_pool);
   panvk_bo_pool_cleanup(&pool->varying_bo_pool);
   panvk_bo_pool_cleanup(&pool->tls_bo_pool);
   panvk_bo_pool_cleanup(&pool->tls_big_bo_pool);
   panvk_bo_pool_cleanup(&pool->cs_big_bo_pool);
   panvk_bo_pool_cleanup(&pool->desc_big_bo_pool);

   list_for_each_entry_safe(struct panvk_cmd_pool_obj, obj, &pool->push_sets,
                            node) {
      list_del(&obj->node);
      vk_free(&pool->vk.alloc, obj);
   }

   vk_free2(&device->vk.alloc, pAllocator, pool);
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_ResetCommandPool(VkDevice _device, VkCommandPool commandPool,
                       VkCommandPoolResetFlags flags)
{
   VK_FROM_HANDLE(panvk_cmd_pool, pool, commandPool);

   const bool release_resources =
      (flags & VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT) != 0;
   if (release_resources) {
      panvk_bo_pool_cleanup(&pool->tls_big_bo_pool);

      /* 还在引用旧块的命令缓冲接下来被重置时放掉引用，块随之释放 */
      panvk_priv_bo_unref(pool->shared_tls);
      pool->shared_tls = NULL;
   }

   return vk_common_ResetCommandPool(_device, commandPool, flags);
}
