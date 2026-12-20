/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 假 kmod 设备的队列与同步部分，只供单测（模块文档
 * rk3588gpu-win/docs/d3d12/testing/unit-harness/）。PC 上没有本驱动的适配器，
 * 建队列要的建拆上下文、提交、监视栅栏与 tiler heap 都到不了内核，这里用
 * 一张补全的传输表代替：
 *
 *   - 建拆上下文：回一个组 id，记下 RKG_CTX_PRIV 的优先级与队列数；
 *   - 提交：计数，并记一次提交事件；
 *   - 监视栅栏：每个一块自己的 64 位内存，FenceValueCPUVirtualAddress 指向它；
 *   - GPU 信号立即写值，GPU 等待只记录（每个对象记一条等待事件）；
 *   - CPU 信号写值，CPU 等待在值已到时返回 0、否则返回 STATUS_TIMEOUT；
 *   - Escape 应答 tiler heap 建毁与组状态（正常）；
 *   - Lock2 外面包一层，按 RKG_ALLOC_PRIV2.Size 给每块分配一块自己的内存，
 *     拆分配时释放；原表项仍然调用。
 *
 * 硬件队列五项保持空：本模块只走关闭硬件调度的路径。
 *
 * 单线程用，不加锁。
 */
// 文档：D12-TEST-UNIT

#ifndef D3D12_FAKE_KMOD_QUEUE_H
#define D3D12_FAKE_KMOD_QUEUE_H

#include <stdbool.h>
#include <stdint.h>

#include "lib/kmod/pan_wddm_xport.h"

/* 记录表的上限：栅栏最多 64 个，表满时建栅栏返回
 * FAKE_STATUS_INSUFFICIENT_RESOURCES；分配最多 128 块，表满时这一块不建记录，
 * 也不计入 allocation_creates。上下文只回递增的组 id，不建记录表，没有上限。 */
#define D3D12_FAKE_KMOD_QUEUE_FENCES 64
#define D3D12_FAKE_KMOD_QUEUE_ALLOCS 128

/* 等待与提交的次序记录：用例核对"提交之前先在同一个上下文上 GPU 等进程 VM 的
 * 分页栅栏"。每条记录一次 GPU 等待的一个对象，或一次提交；表满之后不再记。 */
#define D3D12_FAKE_KMOD_QUEUE_EVENTS 32

enum d3d12_fake_kmod_queue_event_kind {
   D3D12_FAKE_KMOD_QUEUE_EVENT_GPU_WAIT = 1,
   D3D12_FAKE_KMOD_QUEUE_EVENT_SUBMIT = 2,
   /* 经带标记的传输项交出的提交。次序用它核"标记挂在最后一个提交包上"。 */
   D3D12_FAKE_KMOD_QUEUE_EVENT_SUBMIT_MARKERS = 3,
};

struct d3d12_fake_kmod_queue_event {
   uint8_t kind;
   uint64_t hcontext;   /* 等待或提交所在的上下文 */
   uint32_t object;     /* GPU 等待的一个对象句柄；提交为 0 */
   uint64_t value;      /* GPU 等待的点；提交为 0 */
};

/* 假 kmod 的计数。用例在调用前后各取一份，按差值核对建毁是否配平。 */
struct d3d12_fake_kmod_queue_stats {
   uint32_t context_creates;
   uint32_t context_destroys;
   uint32_t submits;           /* 传输提交的总次数：submit_command 加带标记的那项 */
   uint32_t marker_submits;    /* 其中经 submit_command_markers 交出的次数 */
   uint32_t fence_creates;
   uint32_t fence_destroys;
   uint32_t allocation_creates;
   uint32_t allocation_destroys;
   uint32_t tiler_heap_creates;
   uint32_t tiler_heap_destroys;
   uint32_t gpu_signals;
   uint32_t gpu_waits;
   uint32_t cpu_signals;
   uint32_t cpu_waits;
   uint32_t live_contexts;      /* 建了还没拆的上下文个数 */
   uint8_t last_group_priority; /* 最近一次 RKG_CTX_PRIV.GroupPriority */
   uint8_t last_queue_count;    /* 最近一次 RKG_CTX_PRIV.QueueCount */
   uint32_t last_context;       /* 最近一次建上下文交出的组号（hContext） */
};

/* 一次带标记的传输提交：数组与结构由调用方持有，传输返回后失效，这里深拷贝记下
 * 供用例核对。超出容量的项与低位序号只记原个数。 */
#define D3D12_FAKE_KMOD_QUEUE_MARKER_CALLS 8
#define D3D12_FAKE_KMOD_QUEUE_MARKER_BATCHES 8
#define D3D12_FAKE_KMOD_QUEUE_MARKER_LOWS 16

struct d3d12_fake_kmod_queue_marker_batch {
   void *rt_command_list;
   uint32_t apiseq_high;
   uint32_t apiseq_low_count;
   uint32_t apiseq_low[D3D12_FAKE_KMOD_QUEUE_MARKER_LOWS];
};

struct d3d12_fake_kmod_queue_marker_call {
   uint32_t sequence;             /* 这次带标记提交的序号，从 1 起 */
   uint64_t hcontext;             /* 提交所在的上下文 */
   uint32_t log_type;
   uint32_t render_cb_sequence;
   uint32_t batch_count;
   uint32_t history_buffer_count;
   uint32_t batches_recorded;
   struct d3d12_fake_kmod_queue_marker_batch
      batches[D3D12_FAKE_KMOD_QUEUE_MARKER_BATCHES];
   uint32_t history_buffers_recorded;
   uint32_t history_buffers[D3D12_FAKE_KMOD_QUEUE_MARKER_BATCHES];
};

/* 把队列与同步的入口补进 xport，并把 create_allocation2、destroy_allocation2、
 * lock2 包一层。调用前 xport 里已有的这三项作为"原表项"保存下来仍然调用。
 * 同时清零计数、释放上一次留下的分配内存。 */
void
d3d12_fake_kmod_queue_fill(struct pan_wddm_xport *xport);

/* Escape 应答：tiler heap 建毁（0xC0B/0xC0C）与组状态（0xC0A）。是这三类时
 * 处理并返回 true；其余返回 false，交给调用方的 Escape 处理。 */
bool
d3d12_fake_kmod_queue_escape(void *ctx, D3DKMT_ESCAPE *args, uint64_t hcontext);

/* 清零计数、释放分配内存、清空栅栏与失败注入。 */
void
d3d12_fake_kmod_queue_reset(void);

/* 当前的计数；指针指向静态结构，下一次调用会覆盖。 */
const struct d3d12_fake_kmod_queue_stats *
d3d12_fake_kmod_queue_stats(void);

/* 等待与提交的次序记录：条数与第 i 条。表满之后新增的不记，条数停在表容量。
 * 指针指向静态结构，下一次补表（reset）之后覆盖。 */
int
d3d12_fake_kmod_queue_event_count(void);
const struct d3d12_fake_kmod_queue_event *
d3d12_fake_kmod_queue_event(int i);

/* 只清等待与提交的次序记录，不动计数、分配与栅栏：用例在核对一段次序之前调一次，
 * 前面各例的记录因此不占表。 */
void
d3d12_fake_kmod_queue_events_reset(void);

/* 失败注入：建上下文、提交、tiler heap 各一处。传 0 恢复成功路径。
 * tiler heap 的注入写进 Escape 信封的 status（内核侧拒绝的形态），另两处
 * 直接作为内核调用的返回码。建上下文注入 STATUS_INVALID_PARAMETER 时，
 * kmod 现有的 EngineAffinity 重试会再建一次。 */
void
d3d12_fake_kmod_queue_fail_context(NTSTATUS nt);
void
d3d12_fake_kmod_queue_fail_submit(NTSTATUS nt);
void
d3d12_fake_kmod_queue_fail_tiler_heap(NTSTATUS nt);

/* 带标记的传输提交：记录条数与第 i 条。条数只计成功记录的（容量之外的调用不
 * 进表），指针指向静态结构，下一次补表（reset）之后覆盖。 */
int
d3d12_fake_kmod_queue_marker_call_count(void);
const struct d3d12_fake_kmod_queue_marker_call *
d3d12_fake_kmod_queue_marker_call(int i);

#endif /* D3D12_FAKE_KMOD_QUEUE_H */
