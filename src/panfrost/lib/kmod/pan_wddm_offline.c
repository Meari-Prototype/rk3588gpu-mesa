/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：D12-CACH-PLUG

/*
 * 不连适配器的 pan_wddm 传输（编译插件用，见本目录 pan_wddm_offline.h）
 *
 *   - 设备查询按 pan_wddm_offline_props_g610() 的参数回答，取值与开发板实测值
 *     逐字段相同；
 *   - 分配是主机内存（64 字节对齐），Lock2 交出它的地址；GPU 虚拟地址从一个
 *     固定区间按页递增发放，不复用；
 *   - 驻留、让出、收回与页表更新一律成功；提交只计数，监视栅栏在 GPU 信号时
 *     立即写成提交的值；
 *   - 与适配器、显示、共享、视频相关的入口回 STATUS_NOT_SUPPORTED，同一入口只在
 *     第一次写一行原因。
 *
 * 这是编译器插件的产品代码：插件由编译运行时从多个线程调用（插件 DDI 没有写
 * 线程约束），句柄发放与计数都在 simple_mtx 里。
 *
 * 局限：提交不执行，GPU 读回的内容不可信；VM 与组状态的查询按"没有故障、队列
 * 空闲"回答，因为离线设备不执行任何东西。
 */

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/log.h"
#include "util/macros.h"
#include "util/os_memory.h"
#include "util/simple_mtx.h"
#include "util/u_atomic.h"

#include "rk3588gpu_wddm.h"
#include "rk3588gpu_uapi.h"

#include "pan_wddm_offline.h"

/* 与内核同值的返回码（头文件里没有 Windows 的 STATUS_* 宏，按值写） */
#define OFFLINE_STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BBL)
#define OFFLINE_STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000DL)
#define OFFLINE_STATUS_INSUFFICIENT_RESOURCES ((NTSTATUS)0xC000009AL)
#define OFFLINE_STATUS_TIMEOUT ((NTSTATUS)0x00000102L)

/* 分配的主机内存与 Lock2 映射的对齐要求：PanVK 按 64 字节取整并在映射内写
 * 16 字节对齐的单元，真内核的映射按页对齐，64 字节比页对齐更小但已够 */
#define OFFLINE_ALLOC_ALIGN 64u

/* GPU 虚拟地址的固定发放区间与页大小。自动选址（BaseAddress 为 0）从区间起点
 * 按页递增发放，不复用；显式地址原样回。页大小取 64 位：ALIGN_POT 的掩码按
 * 操作数宽度算，用 32 位常量会把 1 TiB 以上的地址截成低 32 位。 */
#define OFFLINE_PAGE_SIZE 4096ull
#define OFFLINE_VA_START 0x0000010000000000ull
#define OFFLINE_VA_END 0x0000020000000000ull

/* 进程级 GPU VA 记账的键：与真实 LUID 区分开，每个传输实例一份，避免同进程的
 * 两个离线设备共用一段预留、互相把窗口用尽 */
#define OFFLINE_VA_KEY_BASE 0x4f464c0000000000ull
static uint32_t offline_va_key_next;

struct offline_alloc {
   uint32_t handle;
   uint64_t size;
   void *mem;
   struct offline_alloc *next;
};

/* 监视栅栏：值为一块 8 字节主机内存，CPU 映射就是它的地址 */
struct offline_fence {
   uint32_t handle;
   uint64_t *value;
   struct offline_fence *next;
};

enum offline_unsupported {
   OFFLINE_UNSUP_ENUM_ADAPTERS,
   OFFLINE_UNSUP_OPEN_ADAPTER,
   OFFLINE_UNSUP_CREATE_DEVICE,
   OFFLINE_UNSUP_DESTROY_DEVICE,
   OFFLINE_UNSUP_CLOSE_ADAPTER,
   OFFLINE_UNSUP_QUERY_ADAPTER_INFO,
   OFFLINE_UNSUP_QUERY_VIDEO_MEMORY_INFO,
   OFFLINE_UNSUP_QUERY_RESOURCE_INFO,
   OFFLINE_UNSUP_OPEN_RESOURCE2,
   OFFLINE_UNSUP_OPEN_NT_HANDLE,
   OFFLINE_UNSUP_SHARE_OBJECTS,
   OFFLINE_UNSUP_ACQUIRE_KEYED_MUTEX,
   OFFLINE_UNSUP_RELEASE_KEYED_MUTEX,
   OFFLINE_UNSUP_QUERY_RESOURCE_INFO_NT,
   OFFLINE_UNSUP_OPEN_RESOURCE_NT,
   OFFLINE_UNSUP_DESTROY_KEYED_MUTEX,
   OFFLINE_UNSUP_COUNT,
};

struct offline_xport {
   /* 必须是第一个成员：xctx 就是本结构的地址（见 pan_wddm_offline.h） */
   struct pan_wddm_xport table;

   struct pan_wddm_offline_props props;

   simple_mtx_t lock;
   struct offline_alloc *allocs;
   struct offline_fence *fences;

   uint32_t next_allocation;
   uint32_t next_fence;
   uint32_t next_context;
   uint32_t next_hw_queue;
   uint64_t next_va;
   uint64_t va_key;

   uint64_t paging_fence;

   uint32_t submissions;
   uint32_t allocations;
   uint32_t outstanding;
   uint32_t reason_lines;
   uint32_t submission_reason_lines;
   uint32_t unsupported_logged[OFFLINE_UNSUP_COUNT];
   uint32_t submit_logged;
   uint32_t escape_logged;
   uint32_t priv_rejected_logged;
   uint32_t unknown_handle_logged;
   uint32_t va_exhausted_logged;
   uint32_t shared_create_logged;
   uint32_t fence_type_logged;
};

static void
offline_reason(struct offline_xport *xport, uint32_t *logged, const char *fmt, ...)
{
   if (p_atomic_inc_return(logged) != 1)
      return;

   va_list ap;

   va_start(ap, fmt);
   mesa_log_v(MESA_LOG_ERROR, "pan_wddm offline", fmt, ap);
   va_end(ap);
   p_atomic_inc(&xport->reason_lines);
}

static NTSTATUS
offline_unsupported(struct offline_xport *xport, enum offline_unsupported which,
                    const char *entry)
{
   offline_reason(xport, &xport->unsupported_logged[which],
                  "%s is not available: the offline transport has no adapter, "
                  "display, sharing or video; this and later calls are only "
                  "counted", entry);
   return OFFLINE_STATUS_NOT_SUPPORTED;
}

/* ---- 分配 ---- */

/* 调用方持 lock */
static struct offline_alloc *
offline_alloc_find(struct offline_xport *xport, uint32_t handle)
{
   for (struct offline_alloc *a = xport->allocs; a; a = a->next) {
      if (a->handle == handle)
         return a;
   }
   return NULL;
}

/* 调用方持 lock。摘链并释放，返回是否找到 */
static bool
offline_alloc_remove(struct offline_xport *xport, uint32_t handle)
{
   struct offline_alloc **pp = &xport->allocs;

   while (*pp) {
      struct offline_alloc *a = *pp;

      if (a->handle == handle) {
         *pp = a->next;
         os_free_aligned(a->mem);
         free(a);
         if (xport->outstanding > 0)
            xport->outstanding--;
         return true;
      }
      pp = &a->next;
   }
   return false;
}

static NTSTATUS
offline_create_allocation2(void *ctx, D3DKMT_CREATEALLOCATION *args)
{
   struct offline_xport *xport = ctx;

   if (args == NULL || args->pAllocationInfo2 == NULL ||
       args->NumAllocations == 0)
      return OFFLINE_STATUS_INVALID_PARAMETER;

   /* 可共享分配要内核回资源句柄与共享句柄，离线传输没有这些（打开与导出
    * 同样不支持），按不支持拒绝 */
   if (args->Flags.CreateResource || args->Flags.CreateShared ||
       args->Flags.NtSecuritySharing) {
      offline_reason(xport, &xport->shared_create_logged,
                     "CreateAllocation with CreateResource=%u CreateShared=%u "
                     "NtSecuritySharing=%u refused: the offline transport "
                     "cannot hand out resource or share handles (num=%u); later "
                     "attempts are only counted",
                     (unsigned)args->Flags.CreateResource,
                     (unsigned)args->Flags.CreateShared,
                     (unsigned)args->Flags.NtSecuritySharing,
                     (unsigned)args->NumAllocations);
      return OFFLINE_STATUS_NOT_SUPPORTED;
   }

   for (uint32_t i = 0; i < args->NumAllocations; i++) {
      D3DDDI_ALLOCATIONINFO2 *ai = &args->pAllocationInfo2[i];
      const RKG_ALLOC_PRIV2 *priv = ai->pPrivateDriverData;
      NTSTATUS fail = OFFLINE_STATUS_INVALID_PARAMETER;
      uint64_t size;
      void *mem;

      if (priv == NULL || ai->PrivateDriverDataSize < sizeof(*priv) ||
          priv->Base.Magic != RKG_ALLOC_PRIV_MAGIC ||
          priv->Base.Version != RKG_ALLOC_PRIV_VERSION_2 || priv->Size == 0) {
         offline_reason(xport, &xport->priv_rejected_logged,
                        "CreateAllocation allocation %u of %u refused: the "
                        "private data is not RKG_ALLOC_PRIV2 with a size "
                        "(magic=0x%08lx version=%u size=%llu, private %u bytes)",
                        i, args->NumAllocations,
                        priv ? (unsigned long)priv->Base.Magic : 0ul,
                        priv ? (unsigned)priv->Base.Version : 0u,
                        priv ? (unsigned long long)priv->Size : 0ull,
                        (unsigned)ai->PrivateDriverDataSize);
         goto rollback;
      }

      size = priv->Size;
      if (priv->Alignment != 0) {
         /* Alignment 是 2 的幂的页数；离线传输的分配是主机内存，64 字节已满足
          * PanVK 的对齐需要，其它取值不改变这块内存的用法，记一次即可 */
         static uint32_t align_logged;

         if (p_atomic_inc_return(&align_logged) == 1) {
            mesa_loge("pan_wddm offline: CreateAllocation alignment=%u is "
                      "ignored, offline allocations are %u-byte aligned "
                      "(size=%llu); later occurrences are only counted",
                      (unsigned)priv->Alignment, OFFLINE_ALLOC_ALIGN,
                      (unsigned long long)size);
         }
      }

      /* 32 位进程的 size_t 是 32 位：4 GiB 及以上的大小转成 size_t 会截断，分到
       * 内存比记下的大小小，之后按大小写会越界。这样的大小按主机内存不足拒绝 */
      if ((uint64_t)(size_t)size != size) {
         mesa_loge("pan_wddm offline: allocation of %llu bytes failed: larger "
                   "than this process can address (size_t is %u bytes)",
                   (unsigned long long)size, (unsigned)sizeof(size_t));
         fail = OFFLINE_STATUS_INSUFFICIENT_RESOURCES;
         goto rollback;
      }
      mem = os_malloc_aligned((size_t)size, OFFLINE_ALLOC_ALIGN);
      if (mem == NULL) {
         mesa_loge("pan_wddm offline: allocation of %llu bytes failed: no host "
                   "memory", (unsigned long long)size);
         fail = OFFLINE_STATUS_INSUFFICIENT_RESOURCES;
         goto rollback;
      }
      memset(mem, 0, (size_t)size);

      struct offline_alloc *a = calloc(1, sizeof(*a));

      if (a == NULL) {
         os_free_aligned(mem);
         mesa_loge("pan_wddm offline: allocation of %llu bytes failed: no host "
                   "memory for the record", (unsigned long long)size);
         fail = OFFLINE_STATUS_INSUFFICIENT_RESOURCES;
         goto rollback;
      }

      simple_mtx_lock(&xport->lock);
      a->handle = ++xport->next_allocation;
      a->size = size;
      a->mem = mem;
      a->next = xport->allocs;
      xport->allocs = a;
      xport->allocations++;
      xport->outstanding++;
      simple_mtx_unlock(&xport->lock);

      ai->hAllocation = a->handle;
      continue;

   rollback:
      /* 本次调用里已经建成的分配一并收回：调用失败时不留半份 */
      for (uint32_t j = 0; j < i; j++) {
         simple_mtx_lock(&xport->lock);
         offline_alloc_remove(xport, args->pAllocationInfo2[j].hAllocation);
         simple_mtx_unlock(&xport->lock);
         args->pAllocationInfo2[j].hAllocation = 0;
      }
      return fail;
   }

   return 0;
}

static NTSTATUS
offline_destroy_allocation2(void *ctx, D3DKMT_DESTROYALLOCATION2 *args,
                            uint64_t h_rt_resource)
{
   struct offline_xport *xport = ctx;

   (void)h_rt_resource;

   if (args == NULL)
      return OFFLINE_STATUS_INVALID_PARAMETER;

   /* 按资源关闭（hResource 非 0）离线传输不建资源，调用方走不到这里；当作
    * 成功，不动分配表 */
   if (args->hResource != 0)
      return 0;

   if (args->AllocationCount != 0 && args->phAllocationList == NULL)
      return OFFLINE_STATUS_INVALID_PARAMETER;

   for (uint32_t i = 0; i < args->AllocationCount; i++) {
      const uint32_t handle = args->phAllocationList[i];
      bool found;

      simple_mtx_lock(&xport->lock);
      found = offline_alloc_remove(xport, handle);
      simple_mtx_unlock(&xport->lock);

      if (!found) {
         offline_reason(xport, &xport->unknown_handle_logged,
                        "DestroyAllocation handle=0x%x is not an allocation of "
                        "this offline transport (count=%u); later unknown "
                        "handles are only counted", (unsigned)handle,
                        (unsigned)args->AllocationCount);
      }
   }

   return 0;
}

static NTSTATUS
offline_lock2(void *ctx, D3DKMT_LOCK2 *args)
{
   struct offline_xport *xport = ctx;
   struct offline_alloc *a;

   if (args == NULL)
      return OFFLINE_STATUS_INVALID_PARAMETER;

   simple_mtx_lock(&xport->lock);
   a = offline_alloc_find(xport, args->hAllocation);
   if (a != NULL)
      args->pData = a->mem;
   simple_mtx_unlock(&xport->lock);

   if (a == NULL) {
      offline_reason(xport, &xport->unknown_handle_logged,
                     "Lock2 allocation handle=0x%x is unknown to the offline "
                     "transport; later unknown handles are only counted",
                     (unsigned)args->hAllocation);
      return OFFLINE_STATUS_INVALID_PARAMETER;
   }

   return 0;
}

static NTSTATUS
offline_unlock2(void *ctx, D3DKMT_UNLOCK2 *args)
{
   (void)ctx;
   (void)args;
   return 0;
}

static NTSTATUS
offline_offer_allocations(void *ctx, D3DKMT_OFFERALLOCATIONS *args)
{
   (void)ctx;
   (void)args;
   /* 离线传输的分配没有显存可让：让出立即成功 */
   return 0;
}

static NTSTATUS
offline_reclaim_allocations(void *ctx, D3DKMT_RECLAIMALLOCATIONS2 *args)
{
   (void)ctx;

   if (args == NULL)
      return OFFLINE_STATUS_INVALID_PARAMETER;

   /* 没有被扔掉的页：每一项都回 OK，分页栅栏为 0（没有分页动作要等） */
   if (args->pResults != NULL) {
      for (uint32_t i = 0; i < args->NumAllocations; i++)
         args->pResults[i] = D3DDDI_RECLAIM_RESULT_OK;
   }
   args->PagingFenceValue = 0;
   return 0;
}

static NTSTATUS
offline_evict(void *ctx, struct pan_wddm_evict_args *args)
{
   (void)ctx;

   if (args != NULL)
      args->num_bytes_to_trim = 0;
   return 0;
}

static NTSTATUS
offline_make_resident(void *ctx, D3DDDI_MAKERESIDENT *args)
{
   (void)ctx;

   if (args != NULL)
      args->PagingFenceValue = 0;
   return 0;
}

/* ---- 分页队列与 GPU 虚拟地址 ---- */

static NTSTATUS
offline_create_paging_queue(void *ctx, D3DKMT_CREATEPAGINGQUEUE *args)
{
   struct offline_xport *xport = ctx;

   if (args == NULL)
      return OFFLINE_STATUS_INVALID_PARAMETER;

   args->hPagingQueue = 1;
   args->hSyncObject = 1;
   args->FenceValueCPUVirtualAddress = &xport->paging_fence;
   return 0;
}

static NTSTATUS
offline_destroy_paging_queue(void *ctx, D3DDDI_DESTROYPAGINGQUEUE *args)
{
   (void)ctx;
   (void)args;
   return 0;
}

/* 从固定区间取一段。调用方持 lock */
static bool
offline_va_take(struct offline_xport *xport, uint64_t bytes, uint64_t *out)
{
   uint64_t start = ALIGN_POT(xport->next_va, OFFLINE_PAGE_SIZE);

   bytes = ALIGN_POT(bytes, OFFLINE_PAGE_SIZE);
   if (bytes == 0 || start > OFFLINE_VA_END || bytes > OFFLINE_VA_END - start)
      return false;

   xport->next_va = start + bytes;
   *out = start;
   return true;
}

static NTSTATUS
offline_reserve_gpu_virtual_address(void *ctx,
                                    D3DDDI_RESERVEGPUVIRTUALADDRESS *args)
{
   struct offline_xport *xport = ctx;
   uint64_t va;

   if (args == NULL || args->Size == 0)
      return OFFLINE_STATUS_INVALID_PARAMETER;

   if (args->BaseAddress != 0) {
      /* 显式起点：与内核相同，预留就在这一段 */
      args->VirtualAddress = args->BaseAddress;
      return 0;
   }

   simple_mtx_lock(&xport->lock);
   const bool ok = offline_va_take(xport, args->Size, &va);

   simple_mtx_unlock(&xport->lock);

   if (!ok) {
      offline_reason(xport, &xport->va_exhausted_logged,
                     "ReserveGpuVirtualAddress size=%llu: the offline GPU VA "
                     "range [0x%llx, 0x%llx) is exhausted; later failures are "
                     "only counted", (unsigned long long)args->Size,
                     (unsigned long long)OFFLINE_VA_START,
                     (unsigned long long)OFFLINE_VA_END);
      return OFFLINE_STATUS_INSUFFICIENT_RESOURCES;
   }

   args->VirtualAddress = va;
   return 0;
}

static NTSTATUS
offline_map_gpu_virtual_address(void *ctx, D3DDDI_MAPGPUVIRTUALADDRESS *args)
{
   struct offline_xport *xport = ctx;
   uint64_t va;

   if (args == NULL || args->SizeInPages == 0)
      return OFFLINE_STATUS_INVALID_PARAMETER;

   args->PagingFenceValue = 0;

   if (args->BaseAddress != 0) {
      args->VirtualAddress = args->BaseAddress;
      return 0;
   }

   simple_mtx_lock(&xport->lock);
   const bool ok =
      offline_va_take(xport, (uint64_t)args->SizeInPages * OFFLINE_PAGE_SIZE, &va);

   simple_mtx_unlock(&xport->lock);

   if (!ok) {
      offline_reason(xport, &xport->va_exhausted_logged,
                     "MapGpuVirtualAddress pages=%llu: the offline GPU VA range "
                     "[0x%llx, 0x%llx) is exhausted; later failures are only "
                     "counted", (unsigned long long)args->SizeInPages,
                     (unsigned long long)OFFLINE_VA_START,
                     (unsigned long long)OFFLINE_VA_END);
      return OFFLINE_STATUS_INSUFFICIENT_RESOURCES;
   }

   args->VirtualAddress = va;
   return 0;
}

static NTSTATUS
offline_free_gpu_virtual_address(void *ctx, D3DKMT_FREEGPUVIRTUALADDRESS *args)
{
   (void)ctx;
   (void)args;
   /* 发放出去的地址不复用，释放只记账，不改发放计数器 */
   return 0;
}

static NTSTATUS
offline_update_gpu_virtual_address(void *ctx,
                                   const struct pan_wddm_update_va_args *args)
{
   (void)ctx;
   (void)args;
   /* 没有 GPU 的页表要改：页表更新按已完成处理 */
   return 0;
}

static uint64_t
offline_va_share_key(void *ctx)
{
   const struct offline_xport *xport = ctx;

   return xport->va_key;
}

/* ---- 监视栅栏 ---- */

/* 调用方持 lock */
static struct offline_fence *
offline_fence_find(struct offline_xport *xport, uint32_t handle)
{
   for (struct offline_fence *f = xport->fences; f; f = f->next) {
      if (f->handle == handle)
         return f;
   }
   return NULL;
}

/* 建一块值为 0 的栅栏，返回句柄与内存地址。调用方持 lock */
static uint32_t
offline_fence_add(struct offline_xport *xport, uint64_t initial,
                  uint64_t **out_value)
{
   struct offline_fence *f = calloc(1, sizeof(*f));
   uint64_t *value = calloc(1, sizeof(*value));

   if (f == NULL || value == NULL) {
      free(f);
      free(value);
      return 0;
   }

   *value = initial;
   f->handle = ++xport->next_fence;
   f->value = value;
   f->next = xport->fences;
   xport->fences = f;
   *out_value = value;
   return f->handle;
}

static NTSTATUS
offline_create_synchronization_object2(
   void *ctx, D3DKMT_CREATESYNCHRONIZATIONOBJECT2 *args)
{
   struct offline_xport *xport = ctx;
   uint64_t *value = NULL;
   uint32_t handle;

   if (args == NULL)
      return OFFLINE_STATUS_INVALID_PARAMETER;

   if (args->Info.Type != D3DDDI_MONITORED_FENCE) {
      offline_reason(xport, &xport->fence_type_logged,
                     "CreateSynchronizationObject type=%u is not supported: "
                     "the offline transport provides monitored fences only; "
                     "later unsupported types are only counted",
                     (unsigned)args->Info.Type);
      return OFFLINE_STATUS_NOT_SUPPORTED;
   }

   simple_mtx_lock(&xport->lock);
   handle = offline_fence_add(xport,
                              args->Info.MonitoredFence.InitialFenceValue,
                              &value);
   simple_mtx_unlock(&xport->lock);

   if (handle == 0)
      return OFFLINE_STATUS_INSUFFICIENT_RESOURCES;

   args->hSyncObject = handle;
   args->Info.MonitoredFence.FenceValueCPUVirtualAddress = value;
   args->Info.MonitoredFence.FenceValueGPUVirtualAddress = 0;
   return 0;
}

static NTSTATUS
offline_destroy_synchronization_object(
   void *ctx, D3DKMT_DESTROYSYNCHRONIZATIONOBJECT *args)
{
   struct offline_xport *xport = ctx;

   if (args == NULL)
      return OFFLINE_STATUS_INVALID_PARAMETER;

   simple_mtx_lock(&xport->lock);
   struct offline_fence **pp = &xport->fences;

   while (*pp) {
      struct offline_fence *f = *pp;

      if (f->handle == args->hSyncObject) {
         *pp = f->next;
         free(f->value);
         free(f);
         break;
      }
      pp = &f->next;
   }
   simple_mtx_unlock(&xport->lock);

   return 0;
}

/* 把一批对象写成给定的值（CPU 信号与 GPU 信号共用）。看返回值：有未知句柄时回
 * 参数无效，已找到的对象照样写成新值 */
static NTSTATUS
offline_fence_signal(struct offline_xport *xport, uint32_t count,
                     const D3DKMT_HANDLE *handles, const uint64_t *values)
{
   bool unknown = false;

   if (count != 0 && (handles == NULL || values == NULL))
      return OFFLINE_STATUS_INVALID_PARAMETER;

   simple_mtx_lock(&xport->lock);
   for (uint32_t i = 0; i < count; i++) {
      struct offline_fence *f = offline_fence_find(xport, handles[i]);

      if (f == NULL)
         unknown = true;
      else
         *f->value = values[i];
   }
   simple_mtx_unlock(&xport->lock);

   if (unknown) {
      offline_reason(xport, &xport->unknown_handle_logged,
                     "signal of %u synchronization object(s) names an unknown "
                     "handle; later unknown handles are only counted",
                     (unsigned)count);
      return OFFLINE_STATUS_INVALID_PARAMETER;
   }

   return 0;
}

static NTSTATUS
offline_signal_synchronization_object_from_cpu(
   void *ctx, D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU *args)
{
   struct offline_xport *xport = ctx;

   if (args == NULL)
      return OFFLINE_STATUS_INVALID_PARAMETER;

   return offline_fence_signal(xport, args->ObjectCount,
                               args->ObjectHandleArray, args->FenceValueArray);
}

static NTSTATUS
offline_wait_for_synchronization_object_from_cpu(
   void *ctx, D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *args)
{
   struct offline_xport *xport = ctx;
   bool any = false;
   bool all = true;

   if (args == NULL)
      return OFFLINE_STATUS_INVALID_PARAMETER;

   simple_mtx_lock(&xport->lock);
   for (uint32_t i = 0; i < args->ObjectCount; i++) {
      struct offline_fence *f = offline_fence_find(xport, args->ObjectHandleArray[i]);
      const bool sat = f != NULL && *f->value >= args->FenceValueArray[i];

      any |= sat;
      all &= sat;
   }
   simple_mtx_unlock(&xport->lock);

   if (!(args->Flags.WaitAny ? any : all))
      return OFFLINE_STATUS_TIMEOUT;

   /* 等已满足：与内核相同，置位调用方交下的异步事件 */
   if (args->hAsyncEvent != NULL)
      SetEvent(args->hAsyncEvent);
   return 0;
}

static NTSTATUS
offline_wait_for_synchronization_object_from_gpu(
   void *ctx, D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU *args,
   uint64_t hcontext)
{
   (void)ctx;
   (void)args;
   (void)hcontext;
   /* 排队等一个不执行的任务：等待本身立即满足（没有 GPU 会推进栅栏） */
   return 0;
}

static NTSTATUS
offline_signal_synchronization_object_from_gpu(
   void *ctx, D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *args,
   uint64_t hcontext)
{
   struct offline_xport *xport = ctx;

   (void)hcontext;

   if (args == NULL)
      return OFFLINE_STATUS_INVALID_PARAMETER;

   /* 提交不执行，信号立即写成提交的值：读回的栅栏就是提交的次序 */
   return offline_fence_signal(xport, args->ObjectCount,
                               args->ObjectHandleArray,
                               args->MonitoredFenceValueArray);
}

/* ---- Escape ---- */

/* 把一类设备查询的答案按请求长度写进输出区，超出答案的部分写 0（与内核的
 * "写 min(size, sizeof)" 相同） */
static void
offline_write_answer(uint8_t *out, uint32_t within, uint32_t want,
                     const void *answer, uint32_t answer_size)
{
   const uint32_t n = MIN3(want, within, answer_size);

   memset(out, 0, MIN2(want, within));
   memcpy(out, answer, n);
}

/* 返回 false = 查询类型不认识 */
static bool
offline_answer_dev_query(const struct pan_wddm_offline_props *p,
                         const struct rkgpu_panthor_dev_query *q,
                         uint8_t *base, uint32_t total)
{
   uint8_t *out = base + q->pointer;
   const uint32_t within = total - (uint32_t)q->pointer;

   switch (q->type) {
   case RKGPU_PANTHOR_DEV_QUERY_GPU_INFO: {
      const struct rkgpu_panthor_gpu_info a = {
         .gpu_id = p->gpu_id,
         .gpu_rev = p->gpu_rev,
         .tiler_features = p->tiler_features,
         .mem_features = p->mem_features,
         .mmu_features = p->mmu_features,
         .thread_features = p->thread_features,
         .max_threads = p->max_threads,
         .thread_max_workgroup_size = p->thread_max_workgroup_size,
         .thread_max_barrier_size = p->thread_max_barrier_size,
         .shader_present = p->shader_present,
         .l2_present = p->l2_present,
         .tiler_present = p->tiler_present,
         /* 与开发板的内核驱动相同：RK3588 的 GPU 不是 IO 一致，内核选 NONE。
          * 不填时为 0，即 ACE_LITE，离线设备会报 IO 一致，与开发板不符 */
         .selected_coherency = RKGPU_PANTHOR_GPU_COHERENCY_NONE,
      };

      offline_write_answer(out, within, q->size, &a, (uint32_t)sizeof(a));
      return true;
   }
   case RKGPU_PANTHOR_DEV_QUERY_CSIF_INFO: {
      const struct rkgpu_panthor_csif_info a = {
         .csg_slot_count = p->csg_slot_count,
         .cs_slot_count = p->cs_slot_count,
         .cs_reg_count = p->cs_reg_count,
         .scoreboard_slot_count = p->scoreboard_slot_count,
      };

      offline_write_answer(out, within, q->size, &a, (uint32_t)sizeof(a));
      return true;
   }
   case RKGPU_PANTHOR_DEV_QUERY_TIMESTAMP_INFO: {
      const struct rkgpu_panthor_timestamp_info a = {
         .timestamp_frequency = p->timestamp_frequency,
         .current_timestamp = p->current_timestamp,
      };

      offline_write_answer(out, within, q->size, &a, (uint32_t)sizeof(a));
      return true;
   }
   case RKGPU_PANTHOR_DEV_QUERY_GROUP_PRIORITIES_INFO: {
      const struct rkgpu_panthor_group_priorities_info a = {
         .allowed_mask = p->allowed_group_priorities,
      };

      offline_write_answer(out, within, q->size, &a, (uint32_t)sizeof(a));
      return true;
   }
   default:
      return false;
   }
}

static NTSTATUS
offline_escape(void *ctx, D3DKMT_ESCAPE *args, uint64_t hcontext)
{
   struct offline_xport *xport = ctx;
   rkgpu_esc_hdr *hdr;
   uint8_t *base;
   const uint32_t total = args ? args->PrivateDriverDataSize : 0;

   (void)hcontext;

   if (args == NULL || args->pPrivateDriverData == NULL ||
       total < RKGPU_ESC_ARGS_OFFSET)
      return OFFLINE_STATUS_INVALID_PARAMETER;

   hdr = args->pPrivateDriverData;
   base = args->pPrivateDriverData;

   if (hdr->magic != RKGPU_ESC_MAGIC || hdr->total_size != total)
      return OFFLINE_STATUS_INVALID_PARAMETER;

   if (hdr->code == RKGPU_ESC_PANTHOR_DEV_QUERY) {
      struct rkgpu_panthor_dev_query q;

      if (total < RKGPU_ESC_ARGS_OFFSET + sizeof(q))
         return OFFLINE_STATUS_INVALID_PARAMETER;

      memcpy(&q, base + RKGPU_ESC_ARGS_OFFSET, sizeof(q));

      /* pointer 是输出区在请求内的字节偏移（uapi.h 文件头），0 表示只问大小 */
      if (q.size == 0)
         return 0;

      if (q.pointer < RKGPU_ESC_ARGS_OFFSET || q.pointer > total ||
          q.size > total - q.pointer)
         return OFFLINE_STATUS_INVALID_PARAMETER;

      if (!offline_answer_dev_query(&xport->props, &q, base, total)) {
         offline_reason(xport, &xport->escape_logged,
                        "PANTHOR_DEV_QUERY type=%u is not known to the offline "
                        "transport; later unknown queries are only counted",
                        (unsigned)q.type);
         return OFFLINE_STATUS_NOT_SUPPORTED;
      }
      return 0;
   }

   if (hdr->code == RKGPU_ESC_VM_GET_STATE) {
      struct rkgpu_panthor_vm_get_state st = {
         .state = RKGPU_PANTHOR_VM_STATE_USABLE,
      };

      if (total < RKGPU_ESC_ARGS_OFFSET + sizeof(st))
         return OFFLINE_STATUS_INVALID_PARAMETER;
      memcpy(base + RKGPU_ESC_ARGS_OFFSET, &st, sizeof(st));
      return 0;
   }

   if (hdr->code == RKGPU_ESC_GROUP_GET_STATE) {
      struct rkgpu_panthor_group_get_state st = { .state = 0 };

      if (total < RKGPU_ESC_ARGS_OFFSET + sizeof(st))
         return OFFLINE_STATUS_INVALID_PARAMETER;
      memcpy(base + RKGPU_ESC_ARGS_OFFSET, &st, sizeof(st));
      return 0;
   }

   /* 其余 escape 都落在显示、视频、调试与渲染一侧：离线设备没有这些 */
   offline_reason(xport, &xport->escape_logged,
                  "escape code 0x%x is not supported by the offline transport "
                  "(no adapter, display, video or rendering); later unsupported "
                  "escapes are only counted", (unsigned)hdr->code);
   return OFFLINE_STATUS_NOT_SUPPORTED;
}

/* ---- 上下文、硬件队列与提交 ---- */

static NTSTATUS
offline_create_context_virtual(void *ctx, D3DKMT_CREATECONTEXTVIRTUAL *args,
                               uint64_t *out_hcontext)
{
   struct offline_xport *xport = ctx;

   if (args == NULL || out_hcontext == NULL)
      return OFFLINE_STATUS_INVALID_PARAMETER;

   simple_mtx_lock(&xport->lock);
   const uint32_t handle = ++xport->next_context;
   simple_mtx_unlock(&xport->lock);

   args->hContext = handle;
   *out_hcontext = handle;
   return 0;
}

static NTSTATUS
offline_destroy_context(void *ctx, uint64_t hcontext)
{
   (void)ctx;
   (void)hcontext;
   return 0;
}

/* 一次提交：只计数，第一次写一行原因（提交不执行） */
static void
offline_note_submission(struct offline_xport *xport)
{
   uint32_t n;

   simple_mtx_lock(&xport->lock);
   n = ++xport->submissions;
   simple_mtx_unlock(&xport->lock);

   if (p_atomic_inc_return(&xport->submit_logged) == 1) {
      mesa_logi("pan_wddm offline: submission %u is not executed (no GPU)",
                (unsigned)n);
      p_atomic_inc(&xport->submission_reason_lines);
   }
}

static NTSTATUS
offline_submit_command(void *ctx, D3DKMT_SUBMITCOMMAND *args, uint64_t hcontext)
{
   struct offline_xport *xport = ctx;

   (void)args;
   (void)hcontext;

   offline_note_submission(xport);
   return 0;
}

static NTSTATUS
offline_create_hw_queue(void *ctx, D3DKMT_CREATEHWQUEUE *args,
                        uint64_t hhwcontext, uint64_t *out_hhwqueue)
{
   struct offline_xport *xport = ctx;
   uint64_t *progress = NULL;
   uint32_t fence_handle;
   uint32_t queue_handle;

   (void)hhwcontext;

   if (args == NULL || out_hhwqueue == NULL)
      return OFFLINE_STATUS_INVALID_PARAMETER;

   simple_mtx_lock(&xport->lock);
   queue_handle = ++xport->next_hw_queue;
   fence_handle = offline_fence_add(xport, 0, &progress);
   simple_mtx_unlock(&xport->lock);

   if (fence_handle == 0)
      return OFFLINE_STATUS_INSUFFICIENT_RESOURCES;

   args->hHwQueue = queue_handle;
   args->hHwQueueProgressFence = fence_handle;
   args->HwQueueProgressFenceCPUVirtualAddress = progress;
   args->HwQueueProgressFenceGPUVirtualAddress = 0;
   *out_hhwqueue = queue_handle;
   return 0;
}

static NTSTATUS
offline_destroy_hw_queue(void *ctx, uint64_t hhwqueue)
{
   (void)ctx;
   (void)hhwqueue;
   /* 队列的进度栅栏随传输销毁释放：离线设备不建队列上的工作进行中记录 */
   return 0;
}

static NTSTATUS
offline_submit_command_to_hw_queue(void *ctx,
                                   D3DKMT_SUBMITCOMMANDTOHWQUEUE *args,
                                   uint64_t hhwqueue)
{
   struct offline_xport *xport = ctx;

   (void)args;
   (void)hhwqueue;

   offline_note_submission(xport);
   return 0;
}

static NTSTATUS
offline_submit_wait_for_sync_objects_to_hw_queue(
   void *ctx, D3DKMT_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE *args, uint64_t hhwqueue)
{
   (void)ctx;
   (void)args;
   (void)hhwqueue;
   return 0;
}

static NTSTATUS
offline_submit_signal_sync_objects_to_hw_queue(
   void *ctx, D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE *args, uint64_t hhwqueue)
{
   struct offline_xport *xport = ctx;

   (void)hhwqueue;

   if (args == NULL)
      return OFFLINE_STATUS_INVALID_PARAMETER;

   return offline_fence_signal(xport, args->ObjectCount,
                               args->ObjectHandleArray, args->FenceValueArray);
}

/* ---- 与适配器、显示、共享、视频相关的入口：不支持 ---- */

static int
offline_enum_adapters(void *ctx, D3DKMT_ADAPTERINFO **out_adapters,
                      ULONG *out_count)
{
   struct offline_xport *xport = ctx;

   offline_unsupported(xport, OFFLINE_UNSUP_ENUM_ADAPTERS, "enum_adapters");
   if (out_adapters != NULL)
      *out_adapters = NULL;
   if (out_count != NULL)
      *out_count = 0;
   return -1;
}

static NTSTATUS
offline_open_adapter_from_luid(void *ctx, D3DKMT_OPENADAPTERFROMLUID *args)
{
   return offline_unsupported(ctx, OFFLINE_UNSUP_OPEN_ADAPTER,
                              "open_adapter_from_luid");
}

static NTSTATUS
offline_create_device(void *ctx, D3DKMT_CREATEDEVICE *args)
{
   return offline_unsupported(ctx, OFFLINE_UNSUP_CREATE_DEVICE, "create_device");
}

static NTSTATUS
offline_destroy_device(void *ctx, D3DKMT_DESTROYDEVICE *args)
{
   return offline_unsupported(ctx, OFFLINE_UNSUP_DESTROY_DEVICE,
                              "destroy_device");
}

static NTSTATUS
offline_close_adapter(void *ctx, D3DKMT_CLOSEADAPTER *args)
{
   return offline_unsupported(ctx, OFFLINE_UNSUP_CLOSE_ADAPTER,
                              "close_adapter");
}

static NTSTATUS
offline_query_adapter_info(void *ctx, D3DKMT_QUERYADAPTERINFO *args)
{
   return offline_unsupported(ctx, OFFLINE_UNSUP_QUERY_ADAPTER_INFO,
                              "query_adapter_info");
}

static NTSTATUS
offline_query_video_memory_info(void *ctx,
                                struct pan_wddm_memory_info_args *args)
{
   if (args != NULL) {
      args->budget = 0;
      args->current_usage = 0;
   }
   return offline_unsupported(ctx, OFFLINE_UNSUP_QUERY_VIDEO_MEMORY_INFO,
                              "query_video_memory_info");
}

static NTSTATUS
offline_query_resource_info(void *ctx, struct pan_wddm_global_resource_info *args)
{
   return offline_unsupported(ctx, OFFLINE_UNSUP_QUERY_RESOURCE_INFO,
                              "query_resource_info");
}

static NTSTATUS
offline_open_resource2(void *ctx, struct pan_wddm_global_open_args *args)
{
   return offline_unsupported(ctx, OFFLINE_UNSUP_OPEN_RESOURCE2,
                              "open_resource2");
}

static NTSTATUS
offline_open_nt_handle_from_name(void *ctx,
                                 struct pan_wddm_open_nt_name_args *args)
{
   if (args != NULL) {
      args->nt_handle = NULL;
      args->session_id = UINT32_MAX;
   }
   return offline_unsupported(ctx, OFFLINE_UNSUP_OPEN_NT_HANDLE,
                              "open_nt_handle_from_name");
}

static NTSTATUS
offline_share_objects(void *ctx, struct pan_wddm_share_objects_args *args)
{
   return offline_unsupported(ctx, OFFLINE_UNSUP_SHARE_OBJECTS, "share_objects");
}

static NTSTATUS
offline_acquire_keyed_mutex2(void *ctx,
                             struct pan_wddm_keyed_mutex_args *args)
{
   return offline_unsupported(ctx, OFFLINE_UNSUP_ACQUIRE_KEYED_MUTEX,
                              "acquire_keyed_mutex2");
}

static NTSTATUS
offline_release_keyed_mutex2(void *ctx,
                             struct pan_wddm_keyed_mutex_args *args)
{
   return offline_unsupported(ctx, OFFLINE_UNSUP_RELEASE_KEYED_MUTEX,
                              "release_keyed_mutex2");
}

static NTSTATUS
offline_query_resource_info_from_nt_handle(
   void *ctx, D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE *args)
{
   return offline_unsupported(ctx, OFFLINE_UNSUP_QUERY_RESOURCE_INFO_NT,
                              "query_resource_info_from_nt_handle");
}

static NTSTATUS
offline_open_resource_from_nt_handle(void *ctx,
                                     D3DKMT_OPENRESOURCEFROMNTHANDLE *args)
{
   return offline_unsupported(ctx, OFFLINE_UNSUP_OPEN_RESOURCE_NT,
                              "open_resource_from_nt_handle");
}

static NTSTATUS
offline_destroy_keyed_mutex(void *ctx, D3DKMT_DESTROYKEYEDMUTEX *args)
{
   return offline_unsupported(ctx, OFFLINE_UNSUP_DESTROY_KEYED_MUTEX,
                              "destroy_keyed_mutex");
}

/* ---- 参数表与传输实例 ---- */

/* 参数取开发板实测值，与 tests/d3d12_fake_kmod.c 的 DEV_QUERY 应答逐字段相同：
 * GPU 号、核心掩码、MEM_FEATURES 与 MMU_FEATURES 为开发板实测；线程一组、CSIF
 * cs/cs_reg 槽与时间戳频率取模块文档记录的开发板实测值；gpu_rev、l2_present、
 * tiler_present、csg 与 scoreboard 槽数、current_timestamp 与允许的组优先级是
 * 同一张假表里的假设值（编译只需要它们前后一致）。 */
const struct pan_wddm_offline_props *
pan_wddm_offline_props_g610(void)
{
   static const struct pan_wddm_offline_props props = {
      .gpu_id = 0xa8670005u,
      .gpu_rev = 5,
      .tiler_features = 0x0809u,
      .mem_features = 0x301u,
      .mmu_features = 0x00002830u,
      .thread_features = 0x04010000u,
      .max_threads = 2048,
      .thread_max_workgroup_size = 1024,
      .thread_max_barrier_size = 256,
      .shader_present = 0x50005u,
      .l2_present = 0xfu,
      .tiler_present = 0x1u,
      .csg_slot_count = 8,
      .cs_slot_count = 8,
      .cs_reg_count = 96,
      .scoreboard_slot_count = 8,
      .timestamp_frequency = 24000000u,
      .current_timestamp = 1,
      .allowed_group_priorities = 0xfu,
   };

   return &props;
}

struct pan_wddm_xport *
pan_wddm_offline_xport_create(const struct pan_wddm_offline_props *props)
{
   struct offline_xport *xport = calloc(1, sizeof(*xport));

   if (xport == NULL)
      return NULL;

   xport->props = props != NULL ? *props : *pan_wddm_offline_props_g610();
   simple_mtx_init(&xport->lock, mtx_plain);
   xport->next_va = OFFLINE_VA_START;
   xport->va_key = OFFLINE_VA_KEY_BASE + p_atomic_inc_return(&offline_va_key_next);

   xport->table = (struct pan_wddm_xport){
      .enum_adapters = offline_enum_adapters,
      .open_adapter_from_luid = offline_open_adapter_from_luid,
      .create_device = offline_create_device,
      .destroy_device = offline_destroy_device,
      .close_adapter = offline_close_adapter,
      .query_adapter_info = offline_query_adapter_info,
      .create_allocation2 = offline_create_allocation2,
      .destroy_allocation2 = offline_destroy_allocation2,
      .lock2 = offline_lock2,
      .unlock2 = offline_unlock2,
      .offer_allocations = offline_offer_allocations,
      .reclaim_allocations = offline_reclaim_allocations,
      .create_paging_queue = offline_create_paging_queue,
      .destroy_paging_queue = offline_destroy_paging_queue,
      .map_gpu_virtual_address = offline_map_gpu_virtual_address,
      .free_gpu_virtual_address = offline_free_gpu_virtual_address,
      .make_resident = offline_make_resident,
      .evict = offline_evict,
      .query_video_memory_info = offline_query_video_memory_info,
      .create_synchronization_object2 =
         offline_create_synchronization_object2,
      .destroy_synchronization_object = offline_destroy_synchronization_object,
      .signal_synchronization_object_from_cpu =
         offline_signal_synchronization_object_from_cpu,
      .wait_for_synchronization_object_from_cpu =
         offline_wait_for_synchronization_object_from_cpu,
      .wait_for_synchronization_object_from_gpu =
         offline_wait_for_synchronization_object_from_gpu,
      .signal_synchronization_object_from_gpu =
         offline_signal_synchronization_object_from_gpu,
      .escape = offline_escape,
      .create_context_virtual = offline_create_context_virtual,
      .destroy_context = offline_destroy_context,
      .submit_command = offline_submit_command,
      .query_resource_info_from_nt_handle =
         offline_query_resource_info_from_nt_handle,
      .open_resource_from_nt_handle = offline_open_resource_from_nt_handle,
      .reserve_gpu_virtual_address = offline_reserve_gpu_virtual_address,
      .destroy_keyed_mutex = offline_destroy_keyed_mutex,
      .create_hw_queue = offline_create_hw_queue,
      .destroy_hw_queue = offline_destroy_hw_queue,
      .submit_command_to_hw_queue = offline_submit_command_to_hw_queue,
      .submit_wait_for_sync_objects_to_hw_queue =
         offline_submit_wait_for_sync_objects_to_hw_queue,
      .submit_signal_sync_objects_to_hw_queue =
         offline_submit_signal_sync_objects_to_hw_queue,
      .va_share_key = offline_va_share_key,
      .update_gpu_virtual_address = offline_update_gpu_virtual_address,
      .query_resource_info = offline_query_resource_info,
      .open_resource2 = offline_open_resource2,
      .open_nt_handle_from_name = offline_open_nt_handle_from_name,
      .share_objects = offline_share_objects,
      .acquire_keyed_mutex2 = offline_acquire_keyed_mutex2,
      .release_keyed_mutex2 = offline_release_keyed_mutex2,
   };

   return &xport->table;
}

/* 两个公开入口先核传输类型：只有本文件建的表的 enum_adapters 是
 * offline_enum_adapters。别的传输表（例如 KMT 传输的常量表）没有后面的私有状态，
 * 按 struct offline_xport 加锁或释放会写进只读数据或越界。不是离线传输时写一行
 * 原因、回假；同一原因只写第一行，此后只计数。 */
static bool
offline_xport_is_offline(const struct pan_wddm_xport *xport_ptr,
                         const char *entry)
{
   static uint32_t refused;
   uint32_t n;

   if (xport_ptr->enum_adapters == offline_enum_adapters)
      return true;
   n = p_atomic_inc_return(&refused);
   if (n == 1)
      mesa_loge("pan_wddm offline: %s refused (object=transport table %p "
                "field=enum_adapters reason=not the offline transport's "
                "entry): the table is not an offline transport, nothing is "
                "done; the same reason is only counted after this",
                entry, (const void *)xport_ptr);
   return false;
}

void
pan_wddm_offline_xport_destroy(struct pan_wddm_xport *xport_ptr)
{
   struct offline_xport *xport = (struct offline_xport *)xport_ptr;

   if (xport == NULL ||
       !offline_xport_is_offline(xport_ptr, "pan_wddm_offline_xport_destroy"))
      return;

   /* 设备应当已经销毁；仍留着的分配与栅栏一并收回，并写一行总数（漏放的
    * 分配在这里能看出来） */
   while (xport->allocs != NULL) {
      struct offline_alloc *a = xport->allocs;

      xport->allocs = a->next;
      os_free_aligned(a->mem);
      free(a);
   }
   while (xport->fences != NULL) {
      struct offline_fence *f = xport->fences;

      xport->fences = f->next;
      free(f->value);
      free(f);
   }

   if (xport->outstanding != 0)
      mesa_loge("pan_wddm offline: transport destroyed with %u allocation(s) "
                "never released (made %u, submissions %u)",
                (unsigned)xport->outstanding, (unsigned)xport->allocations,
                (unsigned)xport->submissions);

   simple_mtx_destroy(&xport->lock);
   free(xport);
}

void
pan_wddm_offline_counts(const struct pan_wddm_xport *xport_ptr,
                        struct pan_wddm_offline_stats *out)
{
   struct offline_xport *xport = (struct offline_xport *)xport_ptr;

   if (xport == NULL || out == NULL ||
       !offline_xport_is_offline(xport_ptr, "pan_wddm_offline_counts"))
      return;

   simple_mtx_lock(&xport->lock);
   *out = (struct pan_wddm_offline_stats){
      .submissions = xport->submissions,
      .allocations = xport->allocations,
      .outstanding_allocations = xport->outstanding,
      .reason_lines = p_atomic_read(&xport->reason_lines),
      .submission_reason_lines = p_atomic_read(&xport->submission_reason_lines),
   };
   simple_mtx_unlock(&xport->lock);
}
