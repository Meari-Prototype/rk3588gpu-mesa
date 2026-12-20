/*
 * Copyright (c) 2022 Amazon.com, Inc. or its affiliates.
 * Copyright 2018-2019 Alyssa Rosenzweig
 * Copyright 2018-2019 Collabora, Ltd.
 * SPDX-License-Identifier: MIT
 */

/* 这个头被 pan_context.h 直接包含（panfrost_fence_holder），会与
 * pan_context.h 自己的包含链重复出现 */
#pragma once

#include "pipe/p_state.h"

#ifdef _WIN32
/* pipe_fence = 上下文提交栅栏的值快照。
 * 栅栏由上下文所有（每上下文一条），而快照可能比上下文活得久
 * （rusticl 的队列工作线程与信号线程、D3D 的延迟等待），所以快照持一个引用，
 * 同步对象在引用归零时才销毁。生死约束见 rk3588gpu-win/docs/d3d-umd/gallium/flush-wait/design.md。 */
#include "lib/kmod/pan_wddm_fence.h"

struct panfrost_device;

/* 提交栅栏的句柄持有者：上下文持一个引用，每个快照再持一个。最后一个引用
 * 释放时销毁 monitored fence 并 free */
struct panfrost_fence_holder {
   struct pan_wddm_fence fence;
   struct panfrost_device *dev;   /* 只在销毁同步对象时用；屏幕比所有 fence 活得久 */
   volatile uint32_t refs;
};

void panfrost_fence_holder_ref(struct panfrost_fence_holder *holder);
void panfrost_fence_holder_unref(struct panfrost_fence_holder *holder);
struct panfrost_fence_holder *
panfrost_fence_holder_create(struct panfrost_device *dev);
#endif

struct panfrost_context;

struct pipe_fence_handle {
   struct pipe_reference reference;
#ifdef _WIN32
   /* {fence, point} = 完整等待点；point == 0 = 从未提交（恒满足） */
   struct pan_wddm_fence fence;
   uint64_t point;
   /* 句柄持有者的引用；信号量 / 导入的栅栏为 NULL（句柄不归本上下文） */
   struct panfrost_fence_holder *holder;
   /* 同步对象的本地句柄只属于这份快照：信号量与按 NT 句柄导入的栅栏为真，引用归零时
    * 关掉句柄（pan_fence_life.h）。普通提交快照为假，句柄由 holder 管 */
   bool owns_sync;
   /* 信号量的计数值记账（二值信号量落到 monitored fence 上的做法，见
    * rk3588gpu-win/docs/compute/opencl-features/external/design.md 的"二值信号量怎么落到计数值上"）：
    * 这里只记 next = 下一次信号要推到的点。0 = 不是信号量（普通提交快照）。
    * 建时 next = 初值 + 1；信号推到 next，之后 next = 点 + 1。等待点由
    * pan_fence_sem.h 定：等最近一次信号（next - 1），等待排进 GPU 时 next 已越过它。
    * 按 NT 句柄导入的信号量也置这个字段（导入时读到的当前值加一）。调用方给了取值时，
    * 等待与信号的点用调用方的取值（fence_server_sync 与 fence_server_signal 的
    * value）；调用方没给取值时，按这个值取点，与本进程建的信号量同一份规则
    * （pan_fence_sem.h：信号推到 next，等待等 next - 1，next <= 1 时等 next）。因此这个
    * 字段非 0 不只是"这是一块信号量的栅栏"的标记，也参与取点。导入的快照由前端拒绝导出：
    * rusticl 在 api/semaphore.rs 挡住导入后导出；驱动不另判，
    * panfrost_fence_get_win32_handle 只拒 sem_next 为 0，而导入的快照 sem_next 为 cur + 1 */
   uint64_t sem_next;
#else
   uint32_t syncobj;
#endif
   bool signaled;
   /* 这份快照不代表完成了的工作（建快照时上下文已记过提交失败，
    * 或上下文已丢失）。等待一律返回 false，调用方据此报错（rusticl 转
    * CL_OUT_OF_RESOURCES），不能读回从未写入的输出缓冲 */
   bool error;
};

void panfrost_fence_reference(struct pipe_screen *pscreen,
                              struct pipe_fence_handle **ptr,
                              struct pipe_fence_handle *fence);

bool panfrost_fence_finish(struct pipe_screen *pscreen,
                           struct pipe_context *ctx,
                           struct pipe_fence_handle *fence, uint64_t timeout);

int panfrost_fence_get_fd(struct pipe_screen *screen,
                          struct pipe_fence_handle *f);

struct pipe_fence_handle *panfrost_fence_from_fd(struct panfrost_context *ctx,
                                                 int fd,
                                                 enum pipe_fd_type type);

struct pipe_fence_handle *panfrost_fence_create(struct panfrost_context *ctx);

#ifdef _WIN32
/* 跨进程共享的同步对象。建出来的信号量 = 可导出的 monitored fence
 * （NtSecuritySharing），导出与导入都走 NT 句柄 */
struct pipe_fence_handle *panfrost_semaphore_create(struct pipe_screen *pscreen);

void panfrost_create_fence_win32(struct pipe_screen *pscreen,
                                 struct pipe_fence_handle **fence,
                                 void *handle, const void *name,
                                 enum pipe_fd_type type);

void *panfrost_fence_get_win32_handle(struct pipe_screen *pscreen,
                                      struct pipe_fence_handle *fence,
                                      uint64_t *fence_value);

/* 一次 GPU 等待或 GPU 信号排进本上下文之后调用：上下文另持快照的一个引用，直到上下文
 * 栅栏越过下一次提交的点（或上下文销毁），系统执行这项操作时同步对象仍打开着
 * （pan_fence_life.h）。顺带放掉已经到点的项 */
void panfrost_fence_keep_for_context(struct panfrost_context *ctx,
                                     struct pipe_fence_handle *fence);

/* 放掉本上下文保留表里已经到点的项；all 为真时全部放掉（上下文销毁，组已销毁之后） */
void panfrost_fence_keep_drop(struct panfrost_context *ctx, bool all);

/* fence_server_sync 排进 GPU 的等待记进上下文的等待表（pan_server_wait.h）：
 * ADDED 时为快照加一个引用；表满时先在 CPU 上等已记的各项（有时限），清表放引用
 * 之后再加入。与保留表（panfrost_fence_keep_for_context）独立：那张表管同步对象的
 * 生存期，这张表管映射入口（panfrost_ptr_map）的 CPU 等待。GPU 等待仍排在上下文上，
 * 清表不撤它 */
void panfrost_server_wait_record(struct panfrost_context *ctx,
                                 struct pipe_fence_handle *fence, uint64_t point);

/* 等待表去掉已到点的项并放掉引用：current 按表的下标给各项当前值。读到 TDR 饱和值
 * UINT64_MAX 的项按已到点去掉，*saturated 置真（设备已丢，映射入口按 -ENODEV 失败
 * 返回，不再 CPU 等） */
void panfrost_server_wait_prune(struct panfrost_context *ctx,
                                const uint64_t *current, bool *saturated);

/* 清空等待表并放掉全部引用（上下文清理：排着 GPU 等待的组已销毁或不再执行，
 * 映射入口不用再等；CPU 等待全部到点之后同样清） */
void panfrost_server_wait_clear(struct panfrost_context *ctx);
#endif

