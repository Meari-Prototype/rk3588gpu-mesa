/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-INTG-ETW
 */

/*
 * ETW 标记（命令列表一侧）的实现（模块文档
 * rk3588gpu-win/docs/d3d12/integration/etw-markers/）。
 *
 * 纯函数（标记的状态记录、重试时刻的判定、历史缓冲头）在 d3d12_marker.h。本文件
 * 管资源与计数：
 *   - 带 ENABLE_MARKERS 的列表在第一次进入录制时按需建资源——自己的时间戳查询池
 *     （1024 个下标）、一块 8208 字节的历史缓冲（内嵌堆带
 *     RKG_ALLOC_PRIV_F_HISTORY_BUFFER，缓冲建在这块内存的偏移 0 上，映射留着写
 *     头）与一次运行时驻留；
 *   - pfnSetMarker 记下低 32 位，并在这张列表当前的命令缓冲上写时间戳；
 *   - 关闭时写结束时间戳、一次复制进历史缓冲并录一条屏障；
 *   - 销毁时按相反次序驱逐、拆缓冲、拆内嵌堆、拆查询池。
 *
 * 驻留两次：内嵌堆按 runtime_residency 为假建，kmod 第一次映射时驻留一次；建成
 * 之后这里再经核心层的 D3DDDI 驻留回调驻留一次。dxgmms2 的
 * VidMmValidateHistoryBuffers 要求驻留计数不小于 2，不满足时提交回
 * 0xC0000001 并把设备判错 0x11（开发板实测）。
 * 用户态驱动要为内部资源取驻留引用时没有运行时的分页队列，因此照参考实现自己
 * 经核心层建一个分页队列、用它驻留
 * [参考: ext-src/graphics-driver-samples/compute-only-sample/cosumd12/CosUmd12Device.cpp:42-50、
 * CosUmd12Heap.cpp:91-104]。驻留用 MustSucceed，语义是"驻留成功之前不提交"，与
 * 设计要求一致：不是驻留两次的提交不许交出去。驱逐不从分页队列走：核心层的
 * 驱逐回调不收分页队列，同一块分配的驻留计数由两条路共同增减。
 *
 * 建失败的处理：没有 ETW 会话打开 DxgKrnl 的 0x4000 关键字时系统在建分配之后回
 * 滚并返回 0xC0000001；失败一次之后设备进入"不可用"，1000 ms 内不再尝试建，
 * 期间录制的列表只计数标记、不写时间戳，提交时不带历史缓冲。第一次失败写一行
 * 原因（哪一步、返回码），之后只计数。
 *
 * 日志行都以 "markers: " 开头（英文）：历史缓冲建成行、设备不可用行（第一次，
 * 之后计数）与两条丢弃行（每张列表第一次）。
 */

#include "d3d12_marker.h"

#include <windows.h>

#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_rules.h"
#include "d3d12_device.h"
#include "d3d12_heap.h"
#include "d3d12_heap_rules.h"
#include "d3d12_log.h"

/* 单测可换的时钟：NULL 时取 GetTickCount64。 */
static UINT64 (*marker_clock)(void) = NULL;

UINT64
d3d12_marker_now_ms(void)
{
   if (marker_clock != NULL)
      return marker_clock();
   return (UINT64)GetTickCount64();
}

void
d3d12_marker_set_clock_for_test(UINT64 (*fn)(void))
{
   marker_clock = fn;
}

/* 下一个 RenderCBSequence。字段存的是"下一个要发出的值"，0 按 1 起（设备对象刚
 * 建出时是 0）：一次带标记的提交取到 0xFFFFFFFF 之后把字段写成 1，下次从 1 起。
 * 两个队列同时提交时用比较交换：只有读到同一个值的一方改写成功，另一方重读。 */
UINT32
d3d12_marker_next_render_cb_sequence(struct d3d12_device *dev)
{
   struct d3d12_marker_device *m = &dev->markers;
   LONG raw = InterlockedCompareExchange(&m->render_cb_sequence, 0, 0);

   for (;;) {
      uint32_t next = raw == 0 ? 1u : (uint32_t)raw;
      uint32_t after = next + 1u;

      if (after == 0u)
         after = 1u;
      if (InterlockedCompareExchange(&m->render_cb_sequence, (LONG)after,
                                     raw) == raw)
         return next;
      raw = InterlockedCompareExchange(&m->render_cb_sequence, 0, 0);
   }
}

/* 把列表对象指针换成回调用的命令列表句柄（只用于错误回报）。 */
static void
marker_backend_failed(void *list, HRESULT hr)
{
   D3D12DDI_HCOMMANDLIST handle;

   memset(&handle, 0, sizeof(handle));
   handle.pDrvPrivate = list;
   d3d12_cmd_list_backend_failed(handle, hr);
}

/* 设备是否可以尝试建历史缓冲：从未失败过，或已到重试时刻。 */
static bool
marker_device_available(struct d3d12_device *dev)
{
   struct d3d12_marker_device *m = &dev->markers;

   if (InterlockedCompareExchange(&m->unavailable, 0, 0) == 0)
      return true;
   return d3d12_marker_retry_due(d3d12_marker_now_ms(), m->retry_at_ms);
}

/* 记下"不可用"与重试时刻，并写第一行原因（之后只计数）。 */
static void
marker_device_unavailable(struct d3d12_device *dev, const char *step, HRESULT hr)
{
   struct d3d12_marker_device *m = &dev->markers;

   m->retry_at_ms = d3d12_marker_now_ms() + D3D12_MARKER_RETRY_MS;
   InterlockedExchange(&m->unavailable, 1);
   d3d12_log_once("markers", "history buffer unavailable",
                  "markers: device %p: history buffer unavailable: %s failed "
                  "0x%08x, retry after %u ms",
                  (void *)dev, step, (unsigned)hr,
                  (unsigned)D3D12_MARKER_RETRY_MS);
}

/* 设备可用时清掉"不可用"位（一次成功的建之后不再节流）。 */
static void
marker_device_available_again(struct d3d12_device *dev)
{
   InterlockedExchange(&dev->markers.unavailable, 0);
}

/* 驱逐这块历史缓冲的分配一次（对称于建时的驻留）。失败只写一行原因：列表已经
 * 在拆，没有可回退的动作。 */
static void
marker_evict(struct d3d12_device *dev, void *list, D3DKMT_HANDLE allocation)
{
   D3DDDICB_EVICT evict;
   HRESULT hr;

   if (dev->um_callbacks.pfnEvictCb == NULL) {
      d3d12_log_once("markers", "no pfnEvictCb",
                     "markers: command list %p: the core layer callbacks have "
                     "no pfnEvictCb, hAllocation=0x%08x keeps its residency "
                     "count",
                     list, (unsigned)allocation);
      return;
   }
   memset(&evict, 0, sizeof(evict));
   evict.NumAllocations = 1;
   evict.AllocationList = &allocation;
   evict.Flags.Value = 0;
   hr = dev->um_callbacks.pfnEvictCb(dev->hRTDevice, &evict);
   if (FAILED(hr))
      d3d12_log_once("markers", "history buffer evict failed",
                     "markers: command list %p: pfnEvictCb for the history "
                     "buffer hAllocation=0x%08x failed (HRESULT 0x%08x)",
                     list, (unsigned)allocation, (unsigned)hr);
}

/* 驱动自有的分页队列：第一次要驻留时建，拆设备时销毁。核心层回调缺失或无法创建来
 * 时返回 E_FAIL，原因由调用方的那一行写出。 */
static HRESULT
marker_paging_queue(struct d3d12_device *dev, D3DKMT_HANDLE *out_queue)
{
   struct d3d12_marker_device *m = &dev->markers;
   D3DDDICB_CREATEPAGINGQUEUE create;
   HRESULT hr = S_OK;

   AcquireSRWLockExclusive(&m->queue_lock);
   if (m->paging_queue != 0) {
      *out_queue = m->paging_queue;
      ReleaseSRWLockExclusive(&m->queue_lock);
      return S_OK;
   }
   if (dev->kt_callbacks.pfnCreatePagingQueueCb == NULL) {
      ReleaseSRWLockExclusive(&m->queue_lock);
      return E_FAIL;
   }
   memset(&create, 0, sizeof(create));
   create.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
   create.PhysicalAdapterIndex = 0;
   hr = dev->kt_callbacks.pfnCreatePagingQueueCb(dev->hRTDevice.handle,
                                                 &create);
   if (SUCCEEDED(hr) && create.hPagingQueue == 0)
      hr = E_FAIL;
   if (SUCCEEDED(hr))
      m->paging_queue = create.hPagingQueue;
   ReleaseSRWLockExclusive(&m->queue_lock);
   if (FAILED(hr)) {
      d3d12_log_once("markers", "no paging queue",
                     "markers: device %p: the paging queue for making the "
                     "history buffers resident is not created (HRESULT 0x%08x)",
                     (void *)dev, (unsigned)hr);
      return hr;
   }
   *out_queue = m->paging_queue;
   return S_OK;
}

/* 经核心层驻留这块分配一次，要求调用成功（MustSucceed）。E_PENDING 按失败处理：
 * 不能保证提交时驻留计数已经到 2，宁可不带历史缓冲也不让内核把设备判错。 */
static HRESULT
marker_make_resident(struct d3d12_device *dev, void *list,
                     D3DKMT_HANDLE allocation)
{
   static const char step[] = "pfnMakeResidentCb";
   D3DDDI_MAKERESIDENT resident;
   D3DKMT_HANDLE queue = 0;
   HRESULT hr;

   hr = marker_paging_queue(dev, &queue);
   if (FAILED(hr))
      return hr;
   if (dev->kt_callbacks.pfnMakeResidentCb == NULL)
      return E_FAIL;

   memset(&resident, 0, sizeof(resident));
   resident.hPagingQueue = queue;
   resident.NumAllocations = 1;
   resident.AllocationList = &allocation;
   resident.PriorityList = NULL;
   resident.Flags.MustSucceed = 1;
   hr = dev->kt_callbacks.pfnMakeResidentCb(dev->hRTDevice.handle, &resident);
   if (hr != S_OK) {
      d3d12_log_once("markers", "history buffer not resident",
                     "markers: command list %p: %s for the history buffer "
                     "hAllocation=0x%08x returned HRESULT 0x%08x, the history "
                     "buffer is not used for this device until the retry time",
                     list, step, (unsigned)allocation, (unsigned)hr);
      return hr != S_OK && FAILED(hr) ? hr : E_FAIL;
   }
   return S_OK;
}

/* 按相反次序拆掉已建的部分。evict 为真时先驱逐（驻留过的分配才驱逐）。 */
static void
marker_release_resources(struct d3d12_device *dev, void *list,
                         struct d3d12_marker_list_state *state, bool evict)
{
   D3D12DDI_HDEVICE hDevice;
   D3D12DDI_HHEAP hHeap;

   if (state->resident && evict)
      marker_evict(dev, list, state->allocation);
   state->resident = false;
   if (state->buffer != NULL) {
      if (dev->backend != NULL && dev->backend->buffer_destroy != NULL)
         dev->backend->buffer_destroy(dev, state->buffer);
      state->buffer = NULL;
   }
   if (state->heap_mem != NULL) {
      memset(&hDevice, 0, sizeof(hDevice));
      hDevice.pDrvPrivate = dev;
      memset(&hHeap, 0, sizeof(hHeap));
      hHeap.pDrvPrivate = state->heap_mem;
      d3d12_heap_destroy_embedded(hDevice, hHeap);
      HeapFree(GetProcessHeap(), 0, state->heap_mem);
      state->heap_mem = NULL;
   }
   state->map = NULL;
   state->allocation = 0;
   if (state->query_pool != NULL) {
      if (dev->backend != NULL && dev->backend->query_pool_destroy != NULL)
         dev->backend->query_pool_destroy(dev, state->query_pool);
      state->query_pool = NULL;
   }
}

/* 建查询池、内嵌堆、缓冲并驻留一次。任一步失败时按相反次序拆掉已建的部分，
 * 经 out_step 交出失败的那一步。 */
static HRESULT
marker_build_resources(struct d3d12_device *dev, void *list,
                       struct d3d12_marker_list_state *state, const char *entry,
                       const char **out_step)
{
   struct d3d12_heap_alloc_extras extras;
   D3D12DDI_HDEVICE hDevice;
   D3D12DDI_HHEAP hHeap;
   struct d3d12_heap *heap;
   uint64_t address = 0;
   HRESULT hr;

   *out_step = "the query pool create";
   if (dev->backend == NULL || dev->backend->query_pool_create == NULL) {
      hr = E_FAIL;
      goto failed;
   }
   hr = dev->backend->query_pool_create(dev, D3D12_QUERY_KIND_TIMESTAMP,
                                        D3D12_MARKER_TIMESTAMP_SLOTS, 0,
                                        &state->query_pool);
   if (FAILED(hr))
      goto failed;

   *out_step = "the embedded heap create";
   state->heap_mem = HeapAlloc(GetProcessHeap(), 0, d3d12_heap_private_size());
   if (state->heap_mem == NULL) {
      hr = E_OUTOFMEMORY;
      goto failed;
   }
   /* 内嵌堆带历史缓冲的私有标志：内核据此把这块分配报成 WDDM 历史缓冲
    * （RKG_ALLOC_PRIV_F_HISTORY_BUFFER），段集合与 F_UNCACHED 由内核按标志补上。
    * NO_CPU_VISIBLE 按 CPU 页属性为写合并而不置：缓冲要由 CPU 写头。驻留归
    * kmod，建成之后另驻留一次（见文件头）。 */
   memset(&extras, 0, sizeof(extras));
   extras.priv_flags = RKG_ALLOC_PRIV_F_HISTORY_BUFFER;
   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = dev;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = state->heap_mem;
   hr = d3d12_heap_create_embedded_with_extras(
      hDevice, hHeap, D3D12_MARKER_BUFFER_BYTES, &extras, entry, "command list",
      list, false, &state->map);
   if (FAILED(hr))
      goto failed;

   heap = (struct d3d12_heap *)state->heap_mem;
   state->allocation = d3d12_heap_allocation(heap);

   *out_step = "the buffer create";
   if (dev->backend->buffer_create == NULL) {
      hr = E_FAIL;
      goto failed;
   }
   hr = dev->backend->buffer_create(dev, d3d12_heap_memory(heap), 0,
                                    D3D12_MARKER_BUFFER_BYTES, &state->buffer,
                                    &address);
   if (FAILED(hr) || state->buffer == NULL) {
      if (SUCCEEDED(hr))
         hr = E_FAIL;
      goto failed;
   }

   *out_step = "the pfnMakeResidentCb";
   hr = marker_make_resident(dev, list, state->allocation);
   if (FAILED(hr)) {
      *out_step = "the pfnMakeResidentCb";
      goto failed;
   }
   state->resident = true;

   d3d12_log_first("markers", "history buffer created",
                   "markers: command list %p: history buffer created: "
                   "allocation 0x%x, %u timestamp slots",
                   list, (unsigned)state->allocation,
                   (unsigned)D3D12_MARKER_TIMESTAMP_SLOTS);
   return S_OK;

failed:
   marker_release_resources(dev, list, state, true);
   return hr;
}

/* 在当前的命令缓冲上写开始时间戳。失败按后端失败处理（经回调报一次）。 */
static void
marker_write_start(struct d3d12_device *dev, void *list,
                   struct d3d12_marker_list_state *state, void *cmdbuf)
{
   HRESULT hr;

   if (cmdbuf == NULL || state->query_pool == NULL)
      return;
   if (dev->backend == NULL || dev->backend->cmd->cmd_write_timestamp == NULL) {
      d3d12_log_once("markers", "no write timestamp",
                     "markers: command list %p: this build has no "
                     "cmd_write_timestamp backend, the start timestamp of the "
                     "history buffer is not recorded, report E_FAIL "
                     "(0x80004005)",
                     list);
      marker_backend_failed(list, E_FAIL);
      return;
   }
   hr = dev->backend->cmd->cmd_write_timestamp(dev, cmdbuf, state->query_pool,
                                          D3D12_MARKER_START_INDEX);
   if (FAILED(hr)) {
      d3d12_log_once("markers", "start timestamp failed",
                     "markers: command list %p: backend cmd_write_timestamp "
                     "returned HRESULT 0x%08lx for the start timestamp (pool %p, "
                     "index %u)",
                     list, (unsigned long)hr, state->query_pool,
                     (unsigned)D3D12_MARKER_START_INDEX);
      marker_backend_failed(list, hr);
   }
}

bool
d3d12_marker_begin(struct d3d12_marker_list_state **statep,
                   struct d3d12_device *dev, void *list, const char *entry,
                   D3D12DDI_COMMAND_LIST_FLAGS flags, void *cmdbuf)
{
   struct d3d12_marker_list_state *state = *statep;
   const char *step = NULL;
   HRESULT hr;

   /* 不带 ENABLE_MARKERS（只有 0x2 也算不带）：本次录制不记标记，已有资源保留
    * 不用。 */
   if ((flags & D3D12DDI_COMMAND_LIST_FLAG_ENABLE_MARKERS) == 0) {
      if (state != NULL) {
         state->active = false;
         state->history = false;
         memset(&state->record, 0, sizeof(state->record));
      }
      return false;
   }

   /* 判定为关（适配器快照的开关与内核能力位合成）：不建任何资源，写一行原因。 */
   if (dev == NULL || !d3d12_adapter_batched_markers(dev->adapter)) {
      d3d12_log_once("markers", "disabled",
                     "markers: command list %p: ENABLE_MARKERS is set but the "
                     "adapter reports the markers off (RK_D3D12_MARKERS=0 or the "
                     "kernel has no history buffer capability), no timestamp pool "
                     "or history buffer is created",
                     list);
      if (state != NULL) {
         state->active = false;
         state->history = false;
         memset(&state->record, 0, sizeof(state->record));
      }
      return false;
   }

   /* 第一次带 ENABLE_MARKERS 进入录制：分配状态本身。失败时本次录制不记标记，
    * 写一行原因，pfnSetMarker 只写那一行后忽略。 */
   if (state == NULL) {
      state = (struct d3d12_marker_list_state *)
         HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*state));
      if (state == NULL) {
         d3d12_log_once("markers", "no host memory for the marker state",
                        "markers: command list %p: no host memory for the "
                        "marker state (%llu bytes), markers are not recorded",
                        list,
                        (unsigned long long)sizeof(
                           struct d3d12_marker_list_state));
         return false;
      }
      *statep = state;
   }

   /* 每次进入录制都清计数与高位；资源跟着列表，不重建。 */
   state->active = true;
   state->history = false;
   memset(&state->record, 0, sizeof(state->record));

   if (state->query_pool != NULL) {
      state->history = true;
      marker_write_start(dev, list, state, cmdbuf);
      return true;
   }

   /* 设备"不可用"且未到重试时刻：本次录制只计数标记，不写时间戳。 */
   if (!marker_device_available(dev))
      return true;

   hr = marker_build_resources(dev, list, state, entry, &step);
   if (FAILED(hr)) {
      marker_device_unavailable(dev, step, hr);
      return true;
   }
   marker_device_available_again(dev);
   state->history = true;
   marker_write_start(dev, list, state, cmdbuf);
   return true;
}

void
d3d12_marker_list_marker(struct d3d12_device *dev, void *list,
                         struct d3d12_marker_list_state *state, void *cmdbuf,
                         UINT64 marker)
{
   uint32_t index = 0;
   HRESULT hr;

   switch (d3d12_marker_record(&state->record, marker, &index)) {
   case D3D12_MARKER_RECORD_FULL:
      /* 容量满：每张列表第一次写一行原因（列表、已记个数、容量），之后只计数。
       * 这一行按列表各写一次，因此走不去重的入口（"只写第一次"的登记按进程
       * 去重，第二张列表的第一次会被吞掉）；每张列表的第一次由 full_logged 挡住。 */
      if (!state->full_logged) {
         state->full_logged = true;
         d3d12_log("markers: command list %p: marker 0x%llx dropped: %u "
                   "markers already recorded, capacity %u",
                   list, (unsigned long long)marker,
                   (unsigned)state->record.count,
                   (unsigned)D3D12_MARKER_CAPACITY);
      }
      return;
   case D3D12_MARKER_RECORD_HIGH_CHANGED:
      /* 高位变化：之后的标记只计数，每张列表第一次写两个高位的值；同样走不去重
       * 的入口，由 high_logged 挡住同一张列表的重复行。 */
      if (!state->high_logged) {
         state->high_logged = true;
         d3d12_log("markers: command list %p: marker 0x%llx dropped: its "
                   "high 0x%08x differs from 0x%08x recorded first",
                   list, (unsigned long long)marker,
                   (unsigned)(marker >> 32),
                   (unsigned)(state->record.high));
      }
      return;
   case D3D12_MARKER_RECORDED:
      break;
   }

   /* 没有历史缓冲（设备不可用）或没有命令缓冲：只计数，不写时间戳。 */
   if (!state->history || cmdbuf == NULL)
      return;
   if (dev->backend == NULL || dev->backend->cmd->cmd_write_timestamp == NULL) {
      d3d12_log_once("markers", "no write timestamp",
                     "markers: command list %p: this build has no "
                     "cmd_write_timestamp backend, the marker timestamp is not "
                     "recorded, report E_FAIL (0x80004005)",
                     list);
      marker_backend_failed(list, E_FAIL);
      return;
   }
   hr = dev->backend->cmd->cmd_write_timestamp(dev, cmdbuf, state->query_pool, index);
   if (FAILED(hr)) {
      d3d12_log_once("markers", "marker timestamp failed",
                     "markers: command list %p: backend cmd_write_timestamp "
                     "returned HRESULT 0x%08lx for marker 0x%llx (pool %p, index "
                     "%u)",
                     list, (unsigned long)hr, (unsigned long long)marker,
                     state->query_pool, (unsigned)index);
      marker_backend_failed(list, hr);
   }
}

HRESULT
d3d12_marker_list_end(struct d3d12_device *dev, void *list,
                      struct d3d12_marker_list_state *state, void *cmdbuf)
{
   uint32_t count;
   HRESULT hr;

   if (state == NULL || !state->active || !state->history || cmdbuf == NULL)
      return S_OK;
   if (dev->backend == NULL || dev->backend->cmd->cmd_write_timestamp == NULL ||
       dev->backend->cmd->cmd_copy_query_results == NULL ||
       dev->backend->cmd->cmd_barrier == NULL) {
      d3d12_log_once("markers", "no history buffer end backend",
                     "markers: command list %p: this build has no "
                     "cmd_write_timestamp, cmd_copy_query_results or "
                     "cmd_barrier backend, the history buffer is not filled, "
                     "return E_FAIL (0x80004005)",
                     list);
      return E_FAIL;
   }

   /* 结束时间戳。 */
   hr = dev->backend->cmd->cmd_write_timestamp(dev, cmdbuf, state->query_pool,
                                          D3D12_MARKER_END_INDEX);
   if (FAILED(hr)) {
      d3d12_log_once("markers", "end timestamp failed",
                     "markers: command list %p: backend cmd_write_timestamp "
                     "returned HRESULT 0x%08lx for the end timestamp (pool %p, "
                     "index %u)",
                     list, (unsigned long)hr, state->query_pool,
                     (unsigned)D3D12_MARKER_END_INDEX);
      return hr;
   }

   /* 一次复制本次录制写过的全部下标：0 是开始、1 是结束、2 起是标记。目的
    * 偏移 16（头之后）、步长 8；带等待的复制等到时间戳可用才写。 */
   count = 2u + state->record.count;
   hr = dev->backend->cmd->cmd_copy_query_results(
      dev, cmdbuf, state->query_pool, D3D12_MARKER_START_INDEX, count,
      state->buffer, D3D12_MARKER_HEADER_BYTES, D3D12_MARKER_TIMESTAMP_BYTES);
   if (FAILED(hr)) {
      d3d12_log_once("markers", "history buffer copy failed",
                     "markers: command list %p: backend cmd_copy_query_results "
                     "returned HRESULT 0x%08lx (pool %p, first %u, count %u, "
                     "buffer %p, offset %u, stride %u)",
                     list, (unsigned long)hr, state->query_pool,
                     (unsigned)D3D12_MARKER_START_INDEX, (unsigned)count,
                     state->buffer, (unsigned)D3D12_MARKER_HEADER_BYTES,
                     (unsigned)D3D12_MARKER_TIMESTAMP_BYTES);
      return hr;
   }

   /* 把这次复制的写接到之后的读（照 D3D12 时间戳查询结束的先例）。 */
   hr = dev->backend->cmd->cmd_barrier(dev, cmdbuf,
                                  D3D12_CMD_STAGE_ALL_TRANSFER,
                                  D3D12_CMD_ACCESS_TRANSFER_WRITE,
                                  D3D12_CMD_STAGE_ALL_TRANSFER,
                                  D3D12_CMD_ACCESS_TRANSFER_READ |
                                     D3D12_CMD_ACCESS_TRANSFER_WRITE);
   if (FAILED(hr)) {
      d3d12_log_once("markers", "history buffer barrier failed",
                     "markers: command list %p: backend cmd_barrier returned "
                     "HRESULT 0x%08lx after the history buffer copy",
                     list, (unsigned long)hr);
      return hr;
   }
   return S_OK;
}

void
d3d12_marker_list_destroy(struct d3d12_device *dev, void *list,
                          struct d3d12_marker_list_state *state)
{
   if (state == NULL)
      return;
   marker_release_resources(dev, list, state, true);
   HeapFree(GetProcessHeap(), 0, state);
}

void
d3d12_marker_device_finish(struct d3d12_device *dev)
{
   struct d3d12_marker_device *m = &dev->markers;
   D3DDDI_DESTROYPAGINGQUEUE destroy;
   HRESULT hr;

   AcquireSRWLockExclusive(&m->queue_lock);
   if (m->paging_queue == 0 || dev->kt_callbacks.pfnDestroyPagingQueueCb == NULL) {
      ReleaseSRWLockExclusive(&m->queue_lock);
      return;
   }
   memset(&destroy, 0, sizeof(destroy));
   destroy.hPagingQueue = m->paging_queue;
   hr = dev->kt_callbacks.pfnDestroyPagingQueueCb(dev->hRTDevice.handle,
                                                  &destroy);
   ReleaseSRWLockExclusive(&m->queue_lock);
   if (FAILED(hr))
      d3d12_log_once("markers", "paging queue destroy failed",
                     "markers: device %p: pfnDestroyPagingQueueCb for the "
                     "paging queue 0x%08x failed (HRESULT 0x%08x)",
                     (void *)dev, (unsigned)m->paging_queue, (unsigned)hr);
   m->paging_queue = 0;
}
