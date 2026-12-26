/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 假 kmod 设备的队列与同步部分（模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/）。
 * 只供单测：把建拆上下文、提交、监视栅栏、GPU/CPU 信号与等待、tiler heap 与组
 * 状态的 Escape 补进一张假传输表，并把分配与 Lock2 包一层，让每块分配有自己的
 * 内存。提交另把 RKG_SUB_PRIV 深拷贝进记录表，映射 GPU 虚拟地址也包一层记下
 * 分配句柄与起点，用例据此按地址读回各子队列的流。硬件队列五项不补：本模块只走
 * 关闭硬件调度的路径。
 *
 * 单线程用，不加锁。计数、复位与失败注入的入口见同名头文件。
 */
// 文档：D12-TEST-UNIT

#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/macros.h"

#include "lib/kmod/pan_wddm_xport.h"

#include "rk3588gpu_wddm.h"
#include "rk3588gpu_uapi.h"

#include "d3d12_fake_kmod_queue.h"

/* 与内核同值的两个返回码：等待未满足、记录表满 */
#define FAKE_STATUS_TIMEOUT ((NTSTATUS)0x00000102L)
#define FAKE_STATUS_INSUFFICIENT_RESOURCES ((NTSTATUS)0xC000009AL)

/* 原表项：补表时保存，包装函数仍然调用 */
static NTSTATUS (*orig_create_allocation2)(void *ctx,
                                           D3DKMT_CREATEALLOCATION *args);
static NTSTATUS (*orig_destroy_allocation2)(void *ctx,
                                            D3DKMT_DESTROYALLOCATION2 *args,
                                            uint64_t h_rt_resource);
static NTSTATUS (*orig_lock2)(void *ctx, D3DKMT_LOCK2 *args);
static NTSTATUS (*orig_map_gpu_va)(void *ctx,
                                   D3DDDI_MAPGPUVIRTUALADDRESS *args);

struct fake_alloc {
   uint32_t handle;
   uint64_t size;
   void *mem;
};

static struct fake_alloc allocs[D3D12_FAKE_KMOD_QUEUE_ALLOCS];
static uint32_t alloc_count;

/* 一次映射：分配句柄、映射起点（GPU 虚拟地址）、分配内的起始页与页数 */
struct fake_map {
   uint32_t handle;
   uint64_t va;
   uint64_t offset_pages;
   uint64_t size_pages;
};

static struct fake_map maps[D3D12_FAKE_KMOD_QUEUE_MAPS];
static uint32_t map_count;

/* 提交的 RKG_SUB_PRIV 记录 */
static struct d3d12_fake_kmod_queue_submit_rec
   submit_recs[D3D12_FAKE_KMOD_QUEUE_SUBMIT_RECS];
static uint32_t submit_rec_count;

struct fake_fence {
   bool used;
   uint64_t value;
};

static struct fake_fence fences[D3D12_FAKE_KMOD_QUEUE_FENCES];

static uint32_t next_context = 1;
static uint32_t next_tiler_heap = 1;

static struct d3d12_fake_kmod_queue_stats stats;

static struct d3d12_fake_kmod_queue_event events[D3D12_FAKE_KMOD_QUEUE_EVENTS];
static uint32_t event_count;

/* 带标记提交的记录：深拷贝标记数据，供用例核对。 */
static struct d3d12_fake_kmod_queue_marker_call
   marker_calls[D3D12_FAKE_KMOD_QUEUE_MARKER_CALLS];
static uint32_t marker_call_count;

static NTSTATUS fail_context;
static NTSTATUS fail_submit;
static NTSTATUS fail_tiler_heap;

static struct fake_alloc *
alloc_find(uint32_t handle)
{
   for (uint32_t i = 0; i < alloc_count; i++) {
      if (allocs[i].handle == handle)
         return &allocs[i];
   }
   return NULL;
}

static void
alloc_release(uint32_t handle)
{
   struct fake_alloc *a = alloc_find(handle);

   /* 这块分配的映射一并去掉（表满时没登记内存的分配也有映射记录）。删除时保持
    * 其余记录的先后：按地址查时新的映射优先。 */
   for (uint32_t i = 0; i < map_count;) {
      if (maps[i].handle == handle) {
         memmove(&maps[i], &maps[i + 1],
                 (map_count - i - 1) * sizeof(maps[0]));
         map_count--;
      } else {
         i++;
      }
   }

   if (a == NULL)
      return;
   _aligned_free(a->mem);
   *a = allocs[--alloc_count];
   stats.allocation_destroys++;
}

static struct fake_fence *
fence_find(uint32_t handle)
{
   if (handle == 0 || handle > D3D12_FAKE_KMOD_QUEUE_FENCES)
      return NULL;
   return fences[handle - 1].used ? &fences[handle - 1] : NULL;
}

/* 建上下文：回一个组 id，记下 RKG_CTX_PRIV 的优先级与队列数 */
static NTSTATUS
fake_create_context_virtual(void *ctx, D3DKMT_CREATECONTEXTVIRTUAL *args,
                            uint64_t *out_hcontext)
{
   (void)ctx;

   if (fail_context != 0)
      return fail_context;
   if (args == NULL || out_hcontext == NULL)
      return FAKE_STATUS_INSUFFICIENT_RESOURCES;

   if (args->pPrivateDriverData != NULL &&
       args->PrivateDriverDataSize >= sizeof(RKG_CTX_PRIV)) {
      const RKG_CTX_PRIV *priv = args->pPrivateDriverData;

      stats.last_group_priority = priv->GroupPriority;
      stats.last_queue_count = priv->QueueCount;
   }

   stats.last_context = next_context;
   *out_hcontext = next_context++;
   stats.context_creates++;
   stats.live_contexts++;
   return 0;
}

static NTSTATUS
fake_destroy_context(void *ctx, uint64_t hcontext)
{
   (void)ctx;
   (void)hcontext;

   stats.context_destroys++;
   if (stats.live_contexts > 0)
      stats.live_contexts--;
   return 0;
}

static void
event_add(uint8_t kind, uint64_t hcontext, uint32_t object, uint64_t value)
{
   if (event_count >= D3D12_FAKE_KMOD_QUEUE_EVENTS)
      return;
   events[event_count++] = (struct d3d12_fake_kmod_queue_event){
      .kind = kind,
      .hcontext = hcontext,
      .object = object,
      .value = value,
   };
}

/* 深拷贝一次提交的 RKG_SUB_PRIV（原结构在传输返回后失效）。私有数据不是
 * RKG_SUB_PRIV 时只记上下文，has_priv 为假。表满之后不记。 */
static void
submit_rec_add(const D3DKMT_SUBMITCOMMAND *args, uint64_t hcontext)
{
   struct d3d12_fake_kmod_queue_submit_rec *rec;

   if (submit_rec_count >= D3D12_FAKE_KMOD_QUEUE_SUBMIT_RECS)
      return;
   rec = &submit_recs[submit_rec_count++];
   memset(rec, 0, sizeof(*rec));
   rec->hcontext = hcontext;
   if (args == NULL || args->pPrivateDriverData == NULL ||
       args->PrivateDriverDataSize < sizeof(RKG_SUB_PRIV))
      return;

   const RKG_SUB_PRIV *priv = args->pPrivateDriverData;

   if (priv->Magic != RKG_SUB_PRIV_MAGIC)
      return;
   rec->has_priv = true;
   rec->flags = priv->Flags;
   rec->queue_count = priv->QueueCount;
   for (uint32_t i = 0;
        i < priv->QueueCount && i < D3D12_FAKE_KMOD_QUEUE_SUB_QUEUES; i++) {
      rec->queues[i].queue_index = priv->Queues[i].QueueIndex;
      rec->queues[i].stream_addr = priv->Queues[i].StreamAddr;
      rec->queues[i].stream_size = priv->Queues[i].StreamSize;
   }
}

/* 提交计数，另记一次提交事件（等待与提交的次序由用例核对）与 RKG_SUB_PRIV */
static NTSTATUS
fake_submit_command(void *ctx, D3DKMT_SUBMITCOMMAND *args, uint64_t hcontext)
{
   (void)ctx;

   if (fail_submit != 0)
      return fail_submit;
   submit_rec_add(args, hcontext);
   event_add(D3D12_FAKE_KMOD_QUEUE_EVENT_SUBMIT, hcontext, 0u, 0u);
   stats.submits++;
   return 0;
}

/* 带标记的提交：计数与事件照 submit_command 记，另加一条"带标记提交"的次序事件；
 * 标记数据深拷贝进记录表（原数组在传输返回后失效）。markers 为空时与
 * submit_command 相同。 */
static NTSTATUS
fake_submit_command_markers(void *ctx, D3DKMT_SUBMITCOMMAND *args,
                            uint64_t hcontext,
                            const struct pan_wddm_submit_markers *markers)
{
   (void)ctx;

   if (fail_submit != 0)
      return fail_submit;
   submit_rec_add(args, hcontext);

   if (markers != NULL) {
      if (marker_call_count < D3D12_FAKE_KMOD_QUEUE_MARKER_CALLS) {
         struct d3d12_fake_kmod_queue_marker_call *rec =
            &marker_calls[marker_call_count];
         uint32_t i;

         memset(rec, 0, sizeof(*rec));
         rec->sequence = stats.marker_submits + 1;
         rec->hcontext = hcontext;
         rec->log_type = markers->log_type;
         rec->render_cb_sequence = markers->render_cb_sequence;
         rec->batch_count = markers->batch_count;
         rec->history_buffer_count = markers->history_buffer_count;
         rec->batches_recorded =
            markers->batch_count < D3D12_FAKE_KMOD_QUEUE_MARKER_BATCHES
               ? markers->batch_count
               : D3D12_FAKE_KMOD_QUEUE_MARKER_BATCHES;
         for (i = 0; i < rec->batches_recorded; i++) {
            const struct pan_wddm_batched_marker *src = &markers->batches[i];
            struct d3d12_fake_kmod_queue_marker_batch *dst = &rec->batches[i];
            const uint32_t n =
               src->apiseq_low_count < D3D12_FAKE_KMOD_QUEUE_MARKER_LOWS
                  ? src->apiseq_low_count
                  : D3D12_FAKE_KMOD_QUEUE_MARKER_LOWS;
            uint32_t l;

            dst->rt_command_list = src->rt_command_list;
            dst->apiseq_high = src->apiseq_high;
            dst->apiseq_low_count = src->apiseq_low_count;
            if (src->apiseq_low != NULL) {
               for (l = 0; l < n; l++)
                  dst->apiseq_low[l] = src->apiseq_low[l];
            }
         }
         rec->history_buffers_recorded =
            markers->history_buffer_count < D3D12_FAKE_KMOD_QUEUE_MARKER_BATCHES
               ? markers->history_buffer_count
               : D3D12_FAKE_KMOD_QUEUE_MARKER_BATCHES;
         if (markers->history_buffers != NULL) {
            for (i = 0; i < rec->history_buffers_recorded; i++)
               rec->history_buffers[i] = markers->history_buffers[i];
         }
         marker_call_count++;
      }
      stats.marker_submits++;
   }

   event_add(markers != NULL ? D3D12_FAKE_KMOD_QUEUE_EVENT_SUBMIT_MARKERS
                             : D3D12_FAKE_KMOD_QUEUE_EVENT_SUBMIT,
             hcontext, 0u, 0u);
   stats.submits++;
   return 0;
}

/* 监视栅栏：每个一块自己的 64 位内存 */
static NTSTATUS
fake_create_sync_object2(void *ctx,
                         D3DKMT_CREATESYNCHRONIZATIONOBJECT2 *args)
{
   (void)ctx;

   if (args == NULL || args->Info.Type != D3DDDI_MONITORED_FENCE)
      return FAKE_STATUS_INSUFFICIENT_RESOURCES;

   for (uint32_t i = 0; i < D3D12_FAKE_KMOD_QUEUE_FENCES; i++) {
      struct fake_fence *f = &fences[i];

      if (f->used)
         continue;
      f->used = true;
      f->value = args->Info.MonitoredFence.InitialFenceValue;
      args->hSyncObject = i + 1;
      args->Info.MonitoredFence.FenceValueCPUVirtualAddress = &f->value;
      args->Info.MonitoredFence.FenceValueGPUVirtualAddress = 0;
      stats.fence_creates++;
      return 0;
   }

   return FAKE_STATUS_INSUFFICIENT_RESOURCES;
}

static NTSTATUS
fake_destroy_sync_object(void *ctx,
                         D3DKMT_DESTROYSYNCHRONIZATIONOBJECT *args)
{
   (void)ctx;

   if (args == NULL)
      return FAKE_STATUS_INSUFFICIENT_RESOURCES;

   struct fake_fence *f = fence_find(args->hSyncObject);

   if (f != NULL) {
      f->used = false;
      f->value = 0;
      stats.fence_destroys++;
   }
   return 0;
}

static NTSTATUS
fake_signal_sync_object_from_cpu(
   void *ctx, D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU *args)
{
   (void)ctx;

   if (args == NULL)
      return FAKE_STATUS_INSUFFICIENT_RESOURCES;

   for (uint32_t i = 0; i < args->ObjectCount; i++) {
      struct fake_fence *f = fence_find(args->ObjectHandleArray[i]);

      if (f != NULL)
         f->value = args->FenceValueArray[i];
   }
   stats.cpu_signals++;
   return 0;
}

static NTSTATUS
fake_wait_sync_object_from_cpu(
   void *ctx, D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *args)
{
   (void)ctx;

   if (args == NULL)
      return FAKE_STATUS_INSUFFICIENT_RESOURCES;

   bool any = false;
   bool all = true;

   for (uint32_t i = 0; i < args->ObjectCount; i++) {
      struct fake_fence *f = fence_find(args->ObjectHandleArray[i]);
      bool sat = f != NULL && f->value >= args->FenceValueArray[i];

      any |= sat;
      all &= sat;
   }
   stats.cpu_waits++;

   if (!(args->Flags.WaitAny ? any : all))
      return FAKE_STATUS_TIMEOUT;
   /* 等待已满足：与内核相同，置位调用方交下的异步事件。不置位时 kmod 的 CPU
    * 等要等满一个等待分段（100 ms）才复查栅栏。 */
   if (args->hAsyncEvent != NULL)
      SetEvent(args->hAsyncEvent);
   return 0;
}

/* GPU 等待只记录：假设备不模拟排队。等待的每个对象各记一条（含上下文、对象句柄
 * 与点），与提交一起按调用次序供用例核对。 */
static NTSTATUS
fake_wait_sync_object_from_gpu(
   void *ctx, D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU *args,
   uint64_t hcontext)
{
   (void)ctx;

   if (args != NULL) {
      for (uint32_t i = 0; i < args->ObjectCount; i++)
         event_add(D3D12_FAKE_KMOD_QUEUE_EVENT_GPU_WAIT, hcontext,
                   args->ObjectHandleArray[i], args->MonitoredFenceValueArray[i]);
   }
   stats.gpu_waits++;
   return 0;
}

/* GPU 信号立即写值：假设备同步执行 */
static NTSTATUS
fake_signal_sync_object_from_gpu(
   void *ctx, D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *args,
   uint64_t hcontext)
{
   (void)ctx;
   (void)hcontext;

   if (args == NULL)
      return FAKE_STATUS_INSUFFICIENT_RESOURCES;

   for (uint32_t i = 0; i < args->ObjectCount; i++) {
      struct fake_fence *f = fence_find(args->ObjectHandleArray[i]);

      if (f != NULL)
         f->value = args->MonitoredFenceValueArray[i];
   }
   stats.gpu_signals++;
   return 0;
}

/* 建分配：原表项仍然调用，再按 RKG_ALLOC_PRIV2.Size 给每块分配自己的内存 */
static NTSTATUS
fake_wrap_create_allocation2(void *ctx, D3DKMT_CREATEALLOCATION *args)
{
   NTSTATUS nt = orig_create_allocation2 != NULL
                    ? orig_create_allocation2(ctx, args)
                    : 0;

   if (nt != 0 || args == NULL || args->pAllocationInfo2 == NULL)
      return nt;

   for (uint32_t i = 0; i < args->NumAllocations; i++) {
      D3DDDI_ALLOCATIONINFO2 *ai = &args->pAllocationInfo2[i];
      uint64_t size = 0;

      if (ai->pPrivateDriverData != NULL &&
          ai->PrivateDriverDataSize >= sizeof(RKG_ALLOC_PRIV2)) {
         const RKG_ALLOC_PRIV2 *priv = ai->pPrivateDriverData;

         if (priv->Base.Magic == RKG_ALLOC_PRIV_MAGIC &&
             priv->Base.Version == RKG_ALLOC_PRIV_VERSION_2)
            size = priv->Size;
      }
      if (size == 0)
         size = 4096;
      size = (size + 4095) & ~(uint64_t)4095;

      if (alloc_count >= ARRAY_SIZE(allocs)) {
         /* 表满时这块分配没有自己的映射，Lock2 落回原表项的共享假映射区：两块
          * 分配会别名同一段内存。写一行原因，否则只有零散的崩溃可查。 */
         static unsigned table_full_logs;

         if (table_full_logs++ == 0)
            fprintf(stderr,
                    "d3d12_fake_kmod_queue: allocation handle=%u size=%llu has "
                    "no CPU mapping of its own, the table holds %u allocations "
                    "and is full; this and later allocations share the fallback "
                    "mapping, further occurrences are only counted\n",
                    ai->hAllocation, (unsigned long long)size,
                    (unsigned)ARRAY_SIZE(allocs));
         continue;
      }

      /* 句柄在进程内唯一（d3d12_fake_kmod.c 一侧发号）。重复说明两台假设备的
       * 句柄撞了，此时登记第二项会让释放按句柄找到错的映射，所以不登记并写一行
       * 原因。 */
      if (alloc_find(ai->hAllocation) != NULL) {
         static unsigned duplicate_logs;

         if (duplicate_logs++ == 0)
            fprintf(stderr,
                    "d3d12_fake_kmod_queue: allocation handle=%u size=%llu is "
                    "already in the CPU mapping table, the new allocation keeps "
                    "the fallback mapping; further occurrences are only counted\n",
                    ai->hAllocation, (unsigned long long)size);
         continue;
      }

      /* 这块内存是 BO 的 CPU 映射。真内核的映射按页对齐，PanVK 因此只把块内
       * 偏移按 64 字节取整，并对映射内的单元写 16 字节对齐的指令；32 位进程的
       * calloc 只保证 8 字节对齐，这种写会触发对齐异常，所以按 64 字节对齐。 */
      void *mem = _aligned_malloc((size_t)size, 64);

      if (mem != NULL)
         memset(mem, 0, (size_t)size);
      if (mem == NULL)
         continue;
      allocs[alloc_count++] = (struct fake_alloc){
         .handle = ai->hAllocation,
         .size = size,
         .mem = mem,
      };
      stats.allocation_creates++;
   }

   return nt;
}

/* 拆分配：原表项仍然调用，再释放这块分配的内存 */
static NTSTATUS
fake_wrap_destroy_allocation2(void *ctx, D3DKMT_DESTROYALLOCATION2 *args,
                              uint64_t h_rt_resource)
{
   NTSTATUS nt = orig_destroy_allocation2 != NULL
                    ? orig_destroy_allocation2(ctx, args, h_rt_resource)
                    : 0;

   if (nt == 0 && args != NULL && args->phAllocationList != NULL) {
      for (uint32_t i = 0; i < args->AllocationCount; i++)
         alloc_release(args->phAllocationList[i]);
   }
   return nt;
}

/* 映射 GPU 虚拟地址：原表项仍然调用（它定映射起点），成功后记下分配句柄、
 * 起点与页数。同一分配重复映射时各记一条；表满时丢最旧的一条。 */
static NTSTATUS
fake_wrap_map_gpu_va(void *ctx, D3DDDI_MAPGPUVIRTUALADDRESS *args)
{
   NTSTATUS nt = orig_map_gpu_va != NULL ? orig_map_gpu_va(ctx, args) : 0;

   if (nt == 0 && args != NULL) {
      /* 表满时丢最旧的一条：按地址查只关心最近的映射。 */
      if (map_count == ARRAY_SIZE(maps)) {
         memmove(&maps[0], &maps[1], (map_count - 1) * sizeof(maps[0]));
         map_count--;
      }
      maps[map_count++] = (struct fake_map){
         .handle = args->hAllocation,
         .va = args->VirtualAddress,
         .offset_pages = args->OffsetInPages,
         .size_pages = args->SizeInPages,
      };
   }
   return nt;
}

/* Lock2：原表项仍然调用，成功后把 pData 换成这块分配自己的内存 */
static NTSTATUS
fake_wrap_lock2(void *ctx, D3DKMT_LOCK2 *args)
{
   NTSTATUS nt = orig_lock2 != NULL ? orig_lock2(ctx, args) : 0;

   if (nt == 0 && args != NULL) {
      struct fake_alloc *a = alloc_find(args->hAllocation);

      if (a != NULL && a->mem != NULL)
         args->pData = a->mem;
   }
   return nt;
}

void
d3d12_fake_kmod_queue_fill(struct pan_wddm_xport *xport)
{
   if (xport == NULL)
      return;

   d3d12_fake_kmod_queue_reset();

   /* 只在还是原来的表项时保存，重复补表不会把包装函数当成原表项 */
   if (xport->create_allocation2 != fake_wrap_create_allocation2)
      orig_create_allocation2 = xport->create_allocation2;
   if (xport->destroy_allocation2 != fake_wrap_destroy_allocation2)
      orig_destroy_allocation2 = xport->destroy_allocation2;
   if (xport->lock2 != fake_wrap_lock2)
      orig_lock2 = xport->lock2;
   if (xport->map_gpu_virtual_address != fake_wrap_map_gpu_va)
      orig_map_gpu_va = xport->map_gpu_virtual_address;

   xport->create_context_virtual = fake_create_context_virtual;
   xport->destroy_context = fake_destroy_context;
   xport->submit_command = fake_submit_command;
   xport->submit_command_markers = fake_submit_command_markers;
   xport->create_synchronization_object2 = fake_create_sync_object2;
   xport->destroy_synchronization_object = fake_destroy_sync_object;
   xport->signal_synchronization_object_from_cpu =
      fake_signal_sync_object_from_cpu;
   xport->wait_for_synchronization_object_from_cpu =
      fake_wait_sync_object_from_cpu;
   xport->wait_for_synchronization_object_from_gpu =
      fake_wait_sync_object_from_gpu;
   xport->signal_synchronization_object_from_gpu =
      fake_signal_sync_object_from_gpu;
   xport->create_allocation2 = fake_wrap_create_allocation2;
   xport->destroy_allocation2 = fake_wrap_destroy_allocation2;
   xport->lock2 = fake_wrap_lock2;
   xport->map_gpu_virtual_address = fake_wrap_map_gpu_va;

   /* 硬件队列五项保持空：建、拆、提交、提交等待与提交信号，关闭硬件调度的路径 */
   xport->create_hw_queue = NULL;
   xport->destroy_hw_queue = NULL;
   xport->submit_command_to_hw_queue = NULL;
   xport->submit_wait_for_sync_objects_to_hw_queue = NULL;
   xport->submit_signal_sync_objects_to_hw_queue = NULL;
}

bool
d3d12_fake_kmod_queue_escape(void *ctx, D3DKMT_ESCAPE *args, uint64_t hcontext)
{
   (void)ctx;
   (void)hcontext;

   if (args == NULL || args->pPrivateDriverData == NULL ||
       args->PrivateDriverDataSize < RKGPU_ESC_ARGS_OFFSET)
      return false;

   rkgpu_esc_hdr *hdr = args->pPrivateDriverData;
   uint8_t *base = args->pPrivateDriverData;

   if (hdr->magic != RKGPU_ESC_MAGIC)
      return false;

   switch (hdr->code) {
   case RKGPU_ESC_GROUP_GET_STATE: {
      if (args->PrivateDriverDataSize <
          RKGPU_ESC_ARGS_OFFSET +
             sizeof(struct rkgpu_panthor_group_get_state))
         return false;

      struct rkgpu_panthor_group_get_state *gs =
         (void *)(base + RKGPU_ESC_ARGS_OFFSET);

      gs->state = 0;
      gs->fatal_queues = 0;
      return true;
   }
   case RKGPU_ESC_PANTHOR_TILER_HEAP_CREATE: {
      if (args->PrivateDriverDataSize <
          RKGPU_ESC_ARGS_OFFSET +
             sizeof(struct rkgpu_panthor_tiler_heap_create))
         return false;

      if (fail_tiler_heap != 0) {
         hdr->status = fail_tiler_heap;
         return true;
      }

      struct rkgpu_panthor_tiler_heap_create *thc =
         (void *)(base + RKGPU_ESC_ARGS_OFFSET);

      thc->handle = next_tiler_heap++;
      thc->tiler_heap_ctx_gpu_va = 0x10000000ull + (uint64_t)thc->handle * 4096;
      thc->first_heap_chunk_gpu_va =
         0x20000000ull + (uint64_t)thc->handle * 4096;
      stats.tiler_heap_creates++;
      return true;
   }
   case RKGPU_ESC_PANTHOR_TILER_HEAP_DESTROY: {
      if (args->PrivateDriverDataSize <
          RKGPU_ESC_ARGS_OFFSET +
             sizeof(struct rkgpu_panthor_tiler_heap_destroy))
         return false;

      stats.tiler_heap_destroys++;
      return true;
   }
   default:
      return false;
   }
}

void
d3d12_fake_kmod_queue_reset(void)
{
   while (alloc_count > 0)
      _aligned_free(allocs[--alloc_count].mem);

   memset(allocs, 0, sizeof(allocs));
   memset(fences, 0, sizeof(fences));
   memset(&stats, 0, sizeof(stats));
   memset(events, 0, sizeof(events));
   event_count = 0;
   memset(marker_calls, 0, sizeof(marker_calls));
   marker_call_count = 0;
   memset(maps, 0, sizeof(maps));
   map_count = 0;
   memset(submit_recs, 0, sizeof(submit_recs));
   submit_rec_count = 0;

   next_context = 1;
   next_tiler_heap = 1;
   fail_context = 0;
   fail_submit = 0;
   fail_tiler_heap = 0;
}

const struct d3d12_fake_kmod_queue_stats *
d3d12_fake_kmod_queue_stats(void)
{
   return &stats;
}

int
d3d12_fake_kmod_queue_event_count(void)
{
   return (int)event_count;
}

const struct d3d12_fake_kmod_queue_event *
d3d12_fake_kmod_queue_event(int i)
{
   return i >= 0 && (uint32_t)i < event_count ? &events[i] : NULL;
}

void
d3d12_fake_kmod_queue_events_reset(void)
{
   memset(events, 0, sizeof(events));
   event_count = 0;
}

void
d3d12_fake_kmod_queue_fail_context(NTSTATUS nt)
{
   fail_context = nt;
}

void
d3d12_fake_kmod_queue_fail_submit(NTSTATUS nt)
{
   fail_submit = nt;
}

void
d3d12_fake_kmod_queue_fail_tiler_heap(NTSTATUS nt)
{
   fail_tiler_heap = nt;
}

int
d3d12_fake_kmod_queue_marker_call_count(void)
{
   return (int)marker_call_count;
}

const struct d3d12_fake_kmod_queue_marker_call *
d3d12_fake_kmod_queue_marker_call(int i)
{
   return i >= 0 && (uint32_t)i < marker_call_count ? &marker_calls[i] : NULL;
}

int
d3d12_fake_kmod_queue_submit_rec_count(void)
{
   return (int)submit_rec_count;
}

const struct d3d12_fake_kmod_queue_submit_rec *
d3d12_fake_kmod_queue_submit_rec(int i)
{
   return i >= 0 && (uint32_t)i < submit_rec_count ? &submit_recs[i] : NULL;
}

void
d3d12_fake_kmod_queue_submit_recs_reset(void)
{
   memset(submit_recs, 0, sizeof(submit_recs));
   submit_rec_count = 0;
}

const void *
d3d12_fake_kmod_queue_va_to_host(uint64_t va, uint64_t *out_avail)
{
   if (out_avail != NULL)
      *out_avail = 0;

   /* 新的映射优先：同一段地址先后映射过不同的分配时（前一台设备拆掉之后地址
    * 窗口复用），取最后一次。映射的分配已经没有自己的内存时接着往前找。 */
   for (uint32_t k = map_count; k > 0; k--) {
      const struct fake_map *m = &maps[k - 1];
      const uint64_t span = m->size_pages * 4096ull;

      if (va < m->va || va - m->va >= span)
         continue;

      const struct fake_alloc *a = alloc_find(m->handle);
      const uint64_t offset = m->offset_pages * 4096ull + (va - m->va);

      if (a == NULL || a->mem == NULL || offset >= a->size)
         continue;
      if (out_avail != NULL) {
         const uint64_t to_map_end = span - (va - m->va);
         const uint64_t to_alloc_end = a->size - offset;

         *out_avail = to_map_end < to_alloc_end ? to_map_end : to_alloc_end;
      }
      return (const uint8_t *)a->mem + offset;
   }
   return NULL;
}
