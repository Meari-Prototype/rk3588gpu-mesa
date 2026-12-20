/*
 * Copyright © 2021 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_PRIV_BO_H
#define PANVK_PRIV_BO_H

#include <vulkan/vulkan_core.h>

#include "util/list.h"
#include "util/u_atomic.h"

struct panvk_kmod_bo;

/* Used for internal object allocation. */
struct panvk_priv_bo {
   struct list_head node;
   uint64_t refcnt;
   struct panvk_device *dev;
   struct pan_kmod_bo *bo;
   struct {
      uint64_t dev;
      void *host;
   } addr;
};

VkResult panvk_priv_bo_create(struct panvk_device *dev, uint64_t size,
                              uint32_t flags, VkSystemAllocationScope scope,
                              struct panvk_priv_bo **out);

/* rk3588gpu-win：同 panvk_priv_bo_create，失败时的诊断行用 label 说明是哪个
 * 池或对象（例如 "TLS pool"） */
VkResult panvk_priv_bo_create_labeled(struct panvk_device *dev, uint64_t size,
                                      uint32_t flags,
                                      VkSystemAllocationScope scope,
                                      const char *label,
                                      struct panvk_priv_bo **out);

static inline struct panvk_priv_bo *
panvk_priv_bo_ref(struct panvk_priv_bo *bo)
{
   assert(p_atomic_read(&bo->refcnt) > 0);
   p_atomic_inc(&bo->refcnt);
   return bo;
}

void panvk_priv_bo_flush(struct panvk_priv_bo *bo, size_t offset, size_t size);
void panvk_priv_bo_invalidate(struct panvk_priv_bo *bo, size_t offset, size_t size);

/* rk3588gpu-win：驱动自己的 GPU VA 堆里最大一块连续空闲的字节数。分配要连续的
 * 一块，所以这是"还要得下多大"的判据；可用总量分成几段时它比总量小。堆没建好时
 * 返回 0 */
uint64_t panvk_va_largest_free(struct panvk_device *dev);

void panvk_priv_bo_unref(struct panvk_priv_bo *bo);

#endif
