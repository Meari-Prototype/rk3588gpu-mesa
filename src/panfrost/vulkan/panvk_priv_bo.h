/*
 * Copyright © 2021 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_PRIV_BO_H
#define PANVK_PRIV_BO_H

#include <vulkan/vulkan_core.h>

#include "util/list.h"
#include "util/u_atomic.h"

#include "panvk_priv_bo_retire.h"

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

   /* rk3588gpu-win：引用计数归零后，若引用它的已提交工作还没完成，这个条目挂进
    * 设备的延迟释放表，等各队列的已提交栅栏点全部完成才撤销映射并销毁（语义见
    * panvk_priv_bo_retire.h）。不在表里时不保证内容。 */
   struct panvk_retire_entry retire;

   /* rk3588gpu-win（UMC-KMOD.T564）：建 BO 时给的标签（create_labeled 的 label
    * 或 panvk_priv_bo_create 的缺省串，静态字符串），关键级独立通道的
    * bo-alloc/bo-free 行原样写出，用来分辨 0x1d000 一类大块是哪个池的。 */
   const char *label;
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

/* rk3588gpu-win：私有 BO 延迟释放表的接线（判据与语义见
 * panvk_priv_bo_retire.h）。边界仍是 PAN_WDDM：别的后端照旧当场销毁。 */
/* 回收已到点的延迟释放条目。在池分配入口（池锁外）与 BO 释放路径调用，表因此
 * 不会无限增长。 */
void panvk_priv_bo_retire_flush(struct panvk_device *dev);
/* 设备即将拆除（或建设备失败的收尾）时调用：此后 unref 的 BO 当场销毁，表里剩下
 * 的也全部当场销毁。单条队列拆除不清表，D3D12 的稳定队列键在队列拆掉后按已完成。 */
void panvk_priv_bo_retire_drain(struct panvk_device *dev);
/* 设备销毁的最后一步（所有 BO 已 unref、VM 拆除之前）：写汇总并销毁表锁。 */
void panvk_priv_bo_retire_fini(struct panvk_device *dev);

/* rk3588gpu-win：注册提交点提供者（语义见 panvk_device.h 的 gpu_points 字段）。
 * 由上层（D3D12 前端）在设备建好后调一次；ctx 由提供者自用；points 或 done 为
 * NULL 表示没有提供者（清空）。 */
void panvk_priv_bo_set_points_provider(
   struct panvk_device *dev, void *ctx,
   unsigned (*points)(void *ctx, void *out, unsigned max),
   bool (*done)(void *ctx, const void *key, uint64_t point));

/* 判一条提交点是否完成：key 是 D3D12 前端的稳定队列键（不随后端队列销毁失效），
 * 直读该队列完成时间线的 monitored fence 值（不进内核）。没有提供者/读失败/设备
 * 移除/队列已拆按已完成。 */
bool panvk_priv_bo_point_done(struct panvk_device *dev, const void *key,
                              uint64_t point);

/* 直读一个完成时间线句柄（VkSemaphore）的当前值是否已到点（CPU 直读 monitored
 * fence，不进内核）：D3D12 前端 done 回调经它判读。 */
bool panvk_priv_bo_semaphore_done(struct panvk_device *dev,
                                  const void *sem_handle, uint64_t point);

#endif
