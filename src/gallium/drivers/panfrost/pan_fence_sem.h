/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * OpenCL 二值信号量落到监视栅栏计数值上的记账。pan_context.c 的
 * panfrost_fence_server_signal 与 panfrost_fence_server_sync 调这一份，x64 主机单测
 * pan_fence_sem_test 按 OpenCL CTS cl_khr_semaphore 的调用序列逐组断言。
 *
 * 本进程建的信号量（panfrost_semaphore_create 建的，建来导出的也在内）按这里的规则取点。
 * 按句柄导入的信号量（CL_SEMAPHORE_HANDLE_D3D12_FENCE_KHR）由调用方给点：等待与信号的
 * 取值经 fence_server_sync 与 fence_server_signal 的 value 传下来，驱动在 value 非 0 时
 * 照用；调用方没给取值时 rusticl 一侧不排等待与信号，驱动一侧的最后处理按这里的规则算（导入的
 * 快照 next = 导入时读到的值 + 1，见 pan_fence.c 的 panfrost_create_fence_win32）。
 *
 * 记账只有一个数 next：下一次信号要推到的点，建时 next = 初值 + 1。
 *   - 信号：把栅栏推到 next，然后 next 加一。
 *   - 等待：等最近一次信号推到的点，即 next - 1。rusticl 在队列线程上先等信号量处于
 *     "已发信号"状态才执行等待（core/semaphore.rs 的 SemaphoreState::do_action），所以
 *     执行等待时与它配对的那次信号已经排进了 GPU，next 已经越过了它。等 next 就是等下一
 *     轮还没排的信号：同一上下文里排在等待之后的作业被扣住，而下一轮信号又依赖这些作业，
 *     形成死锁。
 *   - 从未发过信号（next 仍为 1）时等 next，即等第一次信号。
 *
 * 与 Windows 头无关：x64 主机单测在 linux 口径的编译选项下也能编。
 */
// 文档：CMP-FEAT-EXTM、UMC-KMOD-SYNC

#ifndef PAN_FENCE_SEM_H
#define PAN_FENCE_SEM_H

#include <stdint.h>

/* 一次信号要推到的点。next == 0 表示不是信号量，调用方不应调用 */
static inline uint64_t
pan_fence_sem_signal_point(uint64_t next)
{
   return next;
}

/* 信号成功排进 GPU 之后的 next */
static inline uint64_t
pan_fence_sem_next_after_signal(uint64_t point)
{
   return point + 1;
}

/* 一次等待要等的点 */
static inline uint64_t
pan_fence_sem_wait_point(uint64_t next)
{
   if (next <= 1)
      return next;
   return next - 1;
}

#endif /* PAN_FENCE_SEM_H */
