/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-DEV-W32X

/*
 * VK_KHR_win32_keyed_mutex：提交时对按 D3D11 纹理导入的内存按键取得与释放
 * keyed mutex，并在本队列的上下文上按同步对象的标量值排 GPU 等与信号。
 *
 * 一次 vkQueueSubmit 先核对全部提交项，再按阶段取得与提交。通常整次调用是一个
 * 阶段，全成或全不成：取得全部键，任何一把取得失败就把已取得的按原键释放、一项
 * 都不提交；全部取得之后才逐项提交。同一次调用里前一项按键 K1 释放、后一项按另一
 * 个键 K2 取得同一内存对象时，后一项
 * 的取得只能在前一项的释放之后做：调用在后一项之前切成新的阶段。后面的阶段失败时
 * 前面的阶段已经提交，按设备丢失处理。
 * 每一项的次序与 D3D11 运行时相同：GPU 等 -> 提交 -> GPU 信号 -> CPU 释放。
 * GPU 等与信号排在上下文上，不排在硬件队列上：导入的同步对象是旧式栅栏
 * （D3DDDI_FENCE），系统只允许监视栅栏进硬件队列。
 *
 * 取得与释放、GPU 等与信号都经一张原语表调用，主机单测换成假原语，核对调用
 * 次序与参数；生产路径的表在本文件的 .c 里。
 *
 * 本头不引 Windows 头，Linux 档也能编：ops 里的参数都是 32 位整数与 Vulkan
 * 类型。需要 Win32 结构（VkWin32KeyedMutexAcquireReleaseInfoKHR）的解析只在
 * 实现文件的 Windows 一档里。
 */

#ifndef PANVK_KEYED_MUTEX_H
#define PANVK_KEYED_MUTEX_H

#include <stdbool.h>
#include <stdint.h>

#include "util/simple_mtx.h"

#include "kmod/pan_wddm_keyed_mutex_status.h"

#include "vk_device_memory.h"
#include "vk_queue.h"

#include "panvk_ext_mem_win32.h"

struct pan_kmod_dev;
struct vk_sync;

/* 一块导入内存上的持有状态。旧式栅栏没有 CPU 映射，读不到同步对象的当前值，
 * 因此"取得时的值"必须记下来，释放时按它加一；规范允许一次提交取得、后一次
 * 提交才释放，而且释放可以在另一个队列上，状态因此跨提交保留，并记下取得
 * 所在的队列与该队列上的一个提交点。锁只在读写字段时持有，取得与释放期间
 * （可能阻塞到超时）不持锁。 */
struct panvk_keyed_mutex_state {
   simple_mtx_t lock;
   /* lock 已经 simple_mtx_init 过。只有 vkAllocateMemory 建的分配会置位；
    * D3D12 内部内存对象等其他路径建的对象没有初始化过锁，读写与销毁都跳
    * 过它们 */
   bool initialized;
   /* 本进程持有这把互斥时为 true。同一内存对象一次只允许一个持有者 */
   bool held;
   /* 取得时内核交回的 GPU 同步对象当前值。释放时排到 fence + 1 */
   uint64_t fence;
   /* 取得所在队列的 WDDM 组号（hContext）。释放所在队列的组号不同时，释放
    * 之前先在释放队列上 GPU 等待 queue_sync 到 queue_point */
   uint64_t hcontext;
   /* 取得所在队列的内部时间线与取得那次提交之后信号的点。点为 0 表示没有
    * 可等的点（信号失败），跨队列释放时写原因、不排等待 */
   struct vk_sync *queue_sync;
   uint64_t queue_point;
};

/* 一次提交的上下文。kmod_dev 与 hcontext 只由生产原语使用；queue 供取提交
 * 模式与把切出来的段交给 vk_common_QueueSubmit2。单测可只填 hcontext */
struct panvk_keyed_mutex_ctx {
   struct pan_kmod_dev *kmod_dev;
   struct vk_queue *queue;
   /* 本队列的 WDDM 组号（D3DKMT hContext） */
   uint64_t hcontext;
   /* 本队列的内部时间线（每队列一个监视栅栏）与它最近信号的点。提交在调用方
    * 线程上同步进行（只收立即提交模式），队列由应用外部同步，因此在提交
    * 期间读写 *queue_point 不需要另加锁 */
   struct vk_sync *queue_sync;
   uint64_t *queue_point;
};

/* 原语表。返回值与 kmod 的约定相同：0 = 成功、-ETIMEDOUT = 超时、
 * -ENODEV = 设备移除、-1 = 其余失败；acquire 另有 -EOWNERDEAD = 互斥已被前一个
 * 持有方遗弃（系统回 0x80～0xBF），没有取得，*out_fence 无效；release 另有正数 =
 * 已释放、系统回的是成功类的非 0 状态，返回值即该状态。submit 交回
 * vk_common_QueueSubmit2 的 VkResult，参数 submits 与 first 选出这一段的
 * 提交项 */
struct panvk_keyed_mutex_ops {
   const struct panvk_ext_mem_win32_import *(*get_import)(
      const struct panvk_keyed_mutex_ctx *ctx, VkDeviceMemory mem);
   struct panvk_keyed_mutex_state *(*get_state)(
      const struct panvk_keyed_mutex_ctx *ctx, VkDeviceMemory mem);
   /* 内存对象导入时的句柄类型（拒绝行写出它，与导入记录一起看） */
   uint32_t (*get_handle_type)(const struct panvk_keyed_mutex_ctx *ctx,
                               VkDeviceMemory mem);
   int (*acquire)(const struct panvk_keyed_mutex_ctx *ctx,
                  uint32_t h_keyed_mutex, uint64_t key, uint32_t timeout_ms,
                  uint64_t *out_fence);
   int (*release)(const struct panvk_keyed_mutex_ctx *ctx,
                  uint32_t h_keyed_mutex, uint64_t key, uint64_t fence);
   int (*wait_legacy)(const struct panvk_keyed_mutex_ctx *ctx,
                      uint32_t h_sync_object, uint64_t value);
   int (*signal_legacy)(const struct panvk_keyed_mutex_ctx *ctx,
                        uint32_t h_sync_object, uint64_t value);
   /* 在本队列的上下文上把内部时间线信号到下一个点（排在已提交的工作之后），
    * 点写进 *out_point */
   int (*mark_queue)(const struct panvk_keyed_mutex_ctx *ctx,
                     uint64_t *out_point);
   /* 在本队列的上下文上排 GPU 等待：等另一个队列的内部时间线 sync 到 point */
   int (*wait_queue)(const struct panvk_keyed_mutex_ctx *ctx,
                     struct vk_sync *sync, uint64_t point);
   bool (*hw_sch_enabled)(const struct panvk_keyed_mutex_ctx *ctx);
   VkResult (*submit)(const struct panvk_keyed_mutex_ctx *ctx,
                      const VkSubmitInfo2 *submits, uint32_t first,
                      uint32_t count, VkFence fence);
   /* 导入时资源带键控互斥而 kmod 没有打开它的原因（导入记录里两个句柄为 0 时
    * 拒绝行用它写准确的原因） */
   enum pan_wddm_keyed_mutex_skip (*get_keyed_mutex_skip)(
      const struct panvk_keyed_mutex_ctx *ctx, VkDeviceMemory mem);
   /* 把队列置为设备丢失（vk_queue_set_lost），why 是原因短语。返回
    * VK_ERROR_DEVICE_LOST 之前调用：之后 vkWaitForFences 等入口按设备丢失立即
    * 返回，不会等一个没有提交的 VkFence */
   void (*set_lost)(const struct panvk_keyed_mutex_ctx *ctx, const char *why);
};

/* 生产路径的原语表（实现在 panvk_keyed_mutex.c） */
extern const struct panvk_keyed_mutex_ops panvk_keyed_mutex_kmod_ops;

/*
 * 入口的包装：按 pSubmits 里的 VkWin32KeyedMutexAcquireReleaseInfoKHR 切段，
 * 没有这个结构的一批原样交给 ops->submit。返回值都在 vkQueueSubmit 的返回码
 * 之内：没有提交任何一段时的失败回 VK_ERROR_UNKNOWN（核对不过、取得超时与
 * 其余取得失败）或第一段提交自己的返回码，设备移除回 VK_ERROR_DEVICE_LOST；
 * 已经提交了一段之后的失败（含后面阶段的取得失败）回 VK_ERROR_DEVICE_LOST。
 * 回 VK_ERROR_DEVICE_LOST 时都先经 ops->set_lost 把队列置为设备丢失。
 */
VkResult
panvk_keyed_mutex_submit2(const struct panvk_keyed_mutex_ctx *ctx,
                          uint32_t submitCount,
                          const VkSubmitInfo2 *pSubmits, VkFence fence,
                          const struct panvk_keyed_mutex_ops *ops);

/*
 * v1 入口的转换：VkSubmitInfo 与 VkSubmitInfo2 的字段口径照
 * vk_common_QueueSubmit，并把 pNext 链上的
 * VkWin32KeyedMutexAcquireReleaseInfoKHR 复制到转换出的 VkSubmitInfo2 的
 * pNext。上游 vk_common_QueueSubmit 不复制这一条，v1 提交的键控互斥因此到
 * 不了 QueueSubmit2；v1 入口必须自己转。
 *
 * VkTimelineSemaphoreSubmitInfo、VkDeviceGroupSubmitInfo 与
 * VkProtectedSubmitInfo 在这一步消费掉（value 与 flags 已写进 v2 的字段），
 * VkPerformanceQuerySubmitInfoKHR 与键控互斥结构按值复制到 v2 的 pNext。
 */
VkResult
panvk_keyed_mutex_submit_v1(const struct panvk_keyed_mutex_ctx *ctx,
                            uint32_t submitCount,
                            const VkSubmitInfo *pSubmits, VkFence fence,
                            const struct panvk_keyed_mutex_ops *ops);

#endif /* PANVK_KEYED_MUTEX_H */
