/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 回调传输的 PC 单测（meson test，仅 x64 host）。假设备回调表与假核心层
 * 回调表记录收到的首参与参数、按用例返回可编程的 HRESULT；直接 #include 两份传输
 * 的 .c——假表与真表共用同一份誊写布局（偏移一致由同一编译单元保证）。覆盖：
 * - 建设备：0022、0050、0062 三个协商版本各输入一遍，该版本没有的项不读；0003 版
 *   拒绝并写出版本与缺的两项；核心层必备的四项任一为 NULL 时写原因并拒绝；版本
 *   非法、指针为 NULL 时拒绝；设备回调表的 15 个必备项逐项置 NULL 各拒绝一次，
 *   原因行写表名、版本与字段。开发板实测的两张表（核心层 0062 表的建拆分页队列为
 *   NULL、设备回调表的建分配与拆分配为 NULL）照样建成。
 * - 路由表：每个入口走哪张表、首参是什么逐项核对（建拆上下文与建硬件队列走核心层、
 *   首参是区段登记的运行时命令队列句柄；建拆分配走核心层、首参是运行时设备句柄；
 *   分页队列、驻留、让出、收回、经硬件队列提交、Escape、映射走设备回调表，
 *   分页队列取调用方结构里的内核分页队列）。
 * - 拆硬件队列：核心层 pfnCreateHwQueueCb 建出的队列不转给 pfnDestroyHwQueueCb
 *   （生命周期归运行时）——返回成功、失败计数为 0、说明只写第一次；旧式回落路径
 *   （pfnCreateHwQueueCb 缺失）建出的队列仍经设备回调表真拆。
 * - 建硬件队列：0022 版与 0062 表这一项为 NULL 时经设备回调表并写原因；上下文
 *   未登记时拒绝。
 * - 区段：区段外与别的线程建上下文返回 STATUS_INVALID_PARAMETER 并写原因、不调
 *   运行时；区段登记 NULL 句柄同样拒绝；两个区段先后各建一个、拆除各用各的；
 *   区段不可嵌套；表满时拆掉的新上下文用区段句柄；两个线程各开区段建 20 个，记录
 *   不串；xctx 为 NULL 时两个函数什么都不做。
 * - 回调返回八种 HRESULT 时两侧各自的折算结果；未映射的 HRESULT 按码值去重，两个
 *   线程同时折算 12 种码不越过 8 项的去重表。
 * - GPU VA 预留与页表更新转发到回调传输；两个运行时适配器各得一份地址池；硬件
 *   队列回调缺项时设备按未打开处理。
 * 文档：D12-PVK-XPORT
 */

/* 直接编入被测的两份传输：D3D12 的表把设备回调表一侧的入口转发给回调传输，因此
 * 两份在同一个编译单元里，转发函数引用的表与假回调表看到的是同一份布局 */
#include "pan_wddm_xport_d3dddi.c"
#include "pan_wddm_xport_d3d12.c"

#include <stddef.h>
#include <stdio.h>
#include <io.h>

#include "pan_wddm_kmod_priv.h"
#include "pan_wddm_kmod.h"   /* 组句柄的两项查询：呈现取运行时上下文与队列句柄 */

#define FAKE_RT_ADAPTER   ((HANDLE)(uintptr_t)0x1111222233330001ull)
#define FAKE_RT_ADAPTER_2 ((HANDLE)(uintptr_t)0x1111222233330011ull)
#define FAKE_RT_DEVICE    ((HANDLE)(uintptr_t)0x1111222233330002ull)
#define FAKE_RT_CMDQ      ((HANDLE)(uintptr_t)0x1111222233330003ull)
#define FAKE_RT_CMDQ_2    ((HANDLE)(uintptr_t)0x1111222233330005ull)
#define FAKE_RT_CONTEXT   0x0000baadf00dcafeull      /* > 32 位：截断必现差异 */
#define FAKE_RT_HWQUEUE   0x0000beefcafe0001ull      /* > 32 位：截断必现差异 */
#define FAKE_HWQ_FENCE    0x61u
#define FAKE_ALLOCATION   0x1234u
#define FAKE_PAGING_QUEUE 0x51u
#define FAKE_PAGING_SYNC  0x52u
#define FAKE_FENCE_VALUE  0x77ull
#define FAKE_ENGINE_AFFINITY 0x1u
#define FAKE_CTX_PRIV_SIZE   64u
#define FAKE_HWQ_PRIV_SIZE   16u
/* GPU VA 预留的整窗（与开发板实测的第一窗相同） */
#define WIN_BASE_FOR_TEST    0x100000000ull
#define WIN_SIZE_FOR_TEST    0x100000000ull
/* 低版本的表里没有的成员：给一个非 0 的值，读到了就能看出来 */
#define FAKE_ABSENT_CB    ((void *)(uintptr_t)0xdead0000beef0001ull)

/* ---- 核心层回调：记录收到的首参与参数结构，写回出参，返回可编程的 HRESULT。
 *      本传输不调的项（分页队列、驻留、逐出、让出、收回）给一个计数桩，计数
 *      一旦非 0 就说明走错了表 ---- */
static struct {
   HRESULT hr;
   bool no_ctx_handle;   /* S_OK 却不填 hContext：按失败回滚 */
   bool no_hwq_handle;   /* S_OK 却不填 hHwQueue：按失败回滚 */
   unsigned create_ctx, destroy_ctx, allocate, deallocate, create_hwq;
   unsigned unused_calls;
   HANDLE first;      /* 最近一次收到的首参 */
   const void *param; /* 最近一次收到的参数结构 */
   bool param_ok;     /* 参数结构的抽查结果 */
   /* 拆上下文与拆分配的参数结构在被测函数的栈上，返回后即失效；回调里复制
    * 一份，用例在调用返回之后读这两份副本 */
   D12_D3DDDICB_DESTROYCONTEXT last_destroy_ctx;
   D12_D3D12DDICB_DEALLOCATE_0022 last_deallocate;
} core;

static void
core_expect(const void *param, HANDLE first)
{
   core.first = first;
   core.param = param;
   core.param_ok = true;
}

static HRESULT APIENTRY CALLBACK core_create_context_virtual(
   HANDLE h, D12_D3DDDICB_CREATECONTEXTVIRTUAL *cc)
{
   core.create_ctx++;
   core_expect(cc, h);
   core.param_ok = core.param_ok && cc->NodeOrdinal == 0 &&
                   cc->EngineAffinity == FAKE_ENGINE_AFFINITY &&
                   cc->PrivateDriverDataSize == FAKE_CTX_PRIV_SIZE;
   if (!core.no_ctx_handle)
      cc->hContext = (HANDLE)(uintptr_t)FAKE_RT_CONTEXT;
   return core.hr;
}

static HRESULT APIENTRY CALLBACK core_destroy_context(
   HANDLE h, const D12_D3DDDICB_DESTROYCONTEXT *d)
{
   core.destroy_ctx++;
   core_expect(d, h);
   core.last_destroy_ctx = *d;
   core.param_ok = core.param_ok &&
                   (uintptr_t)d->hContext == FAKE_RT_CONTEXT;
   return core.hr;
}

static HRESULT APIENTRY CALLBACK core_allocate(
   HANDLE hd, D12_D3D12DDICB_ALLOCATE_0022 *a)
{
   core.allocate++;
   core_expect(a, hd);
   core.param_ok = core.param_ok && a->NumAllocations == 1 &&
                   a->pAllocationInfo != NULL;
   if (a->NumAllocations)
      a->pAllocationInfo[0].hAllocation = FAKE_ALLOCATION;
   return core.hr;
}

static HRESULT APIENTRY CALLBACK core_deallocate(
   HANDLE hd, const D12_D3D12DDICB_DEALLOCATE_0022 *d)
{
   core.deallocate++;
   core_expect(d, hd);
   core.last_deallocate = *d;
   core.param_ok = core.param_ok &&
                   (d->hResource != NULL ||
                    (d->NumAllocations == 1 && d->HandleList != NULL &&
                     d->Flags == D12_DEALLOCATE_FLAGS_0022_SYNCHRONOUS_DESTROY));
   return core.hr;
}

static HRESULT APIENTRY CALLBACK core_create_hw_queue(
   HANDLE h, D12_D3DDDICB_CREATEHWQUEUE *q)
{
   core.create_hwq++;
   core_expect(q, h);
   core.param_ok = core.param_ok &&
                   (uintptr_t)q->hHwContext == FAKE_RT_CONTEXT &&
                   q->PrivateDriverDataSize == FAKE_HWQ_PRIV_SIZE &&
                   q->pPrivateDriverData != NULL;
   if (core.hr >= 0 && !core.no_hwq_handle) {
      q->hHwQueue = (HANDLE)(uintptr_t)FAKE_RT_HWQUEUE;
      q->hHwQueueProgressFence = FAKE_HWQ_FENCE;
   }
   return core.hr;
}

static HRESULT APIENTRY CALLBACK core_unused(HANDLE h, void *p)
{
   (void)h; (void)p;
   core.unused_calls++;
   return S_OK;
}

/* 并发用例：两个线程同时建上下文，按调用次序记下每次收到的首参。
 * 用 InterlockedIncrement 取槽位，两个线程不写同一个计数 */
static volatile LONG conc_creates;
static HANDLE conc_handles[64];

static HRESULT APIENTRY CALLBACK core_create_context_concurrent(
   HANDLE h, D12_D3DDDICB_CREATECONTEXTVIRTUAL *cc)
{
   LONG slot = InterlockedIncrement(&conc_creates) - 1;

   if (slot >= 0 && slot < (LONG)ARRAY_SIZE(conc_handles))
      conc_handles[slot] = h;
   cc->hContext = (HANDLE)(uintptr_t)FAKE_RT_CONTEXT;
   return S_OK;
}

static D12_CORELAYER_DEVICECALLBACKS_PREFIX core_cb;

static void
core_fill(void)
{
   memset(&core_cb, 0, sizeof(core_cb));
   core_cb.pfnCreateContextVirtualCb = core_create_context_virtual;
   core_cb.pfnDestroyContextCb = core_destroy_context;
   core_cb.pfnCreatePagingQueueCb = (void *)core_unused;
   core_cb.pfnDestroyPagingQueueCb = (void *)core_unused;
   core_cb.pfnMakeResidentCb = (void *)core_unused;
   core_cb.pfnEvictCb = (void *)core_unused;
   core_cb.pfnReclaimAllocations2Cb = (void *)core_unused;
   core_cb.pfnOfferAllocationsCb = (void *)core_unused;
   core_cb.pfnAllocateCb = core_allocate;
   core_cb.pfnDeallocateCb = core_deallocate;
   core_cb.pfnCreateSchedulingGroupContextCb = (void *)core_unused;
   core_cb.pfnCreateSchedulingGroupContextVirtualCb = (void *)core_unused;
   core_cb.pfnCreateHwQueueCb = core_create_hw_queue;
}

static void
core_reset(void)
{
   memset(&core, 0, sizeof(core));
   core.hr = S_OK;
   core.param_ok = true;
}

/* ---- 运行时设备回调表：记录收到的首参与参数，返回可编程的 HRESULT ---- */
static struct {
   HRESULT hr;
   unsigned esc_calls, alloc_calls, dealloc_calls, pq_calls, destroy_pq_calls;
   unsigned ctx_calls, destroy_ctx_calls, map_calls;
   unsigned offer_calls, reclaim_calls, resident_calls, reserve_calls;
   unsigned create_hwq_calls, destroy_hwq_calls, submit_hwq_calls;
   HANDLE pq_first, destroy_pq_first, offer_first, reclaim_first;
   HANDLE create_hwq_first, destroy_hwq_first, submit_hwq_first, map_first;
   HANDLE create_hwq_context, destroy_hwq_queue, submit_hwq_queue;
   /* 收回结构里的分页队列（kmod 的内核分页队列） */
   D3DKMT_HANDLE reclaim_paging_queue;
   /* GPU VA 预留：首参（运行时设备句柄）与结构里的取值 */
   HANDLE reserve_first;
   uint64_t reserve_hadapter;
   uint64_t reserve_base, reserve_size;
   /* 驻留：首参（运行时设备句柄）与调用方结构里的分页队列，以及参数抽查结果 */
   HANDLE resident_first;
   D3DKMT_HANDLE resident_paging_queue;
   bool resident_param_ok;
   bool esc_param_ok;
   /* 带标记的提交收到的整个结构 */
   unsigned submit_calls;
   D3DDDICB_SUBMITCOMMAND submit_sc;
} fake;

/* 记下带标记的提交收到的整个 D3DDDICB_SUBMITCOMMAND */
static HRESULT APIENTRY CALLBACK fake_submit(
   HANDLE hd, const D3DDDICB_SUBMITCOMMAND *sc)
{
   (void)hd;
   fake.submit_calls++;
   fake.submit_sc = *sc;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK fake_escape(HANDLE ha, const D3DDDICB_ESCAPE *e)
{
   fake.esc_calls++;
   fake.esc_param_ok = fake.esc_param_ok && ha == FAKE_RT_ADAPTER &&
                       e->hDevice == FAKE_RT_DEVICE;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK fake_allocate(HANDLE hd, D3DDDICB_ALLOCATE *a)
{
   (void)hd;
   fake.alloc_calls++;
   a->pAllocationInfo2[0].hAllocation = FAKE_ALLOCATION;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK fake_deallocate2(HANDLE hd,
                                                  const D3DDDICB_DEALLOCATE2 *d)
{
   (void)hd; (void)d;
   fake.dealloc_calls++;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK fake_create_pq(HANDLE hd,
                                                D3DDDICB_CREATEPAGINGQUEUE *pq)
{
   fake.pq_calls++;
   fake.pq_first = hd;
   pq->hPagingQueue = FAKE_PAGING_QUEUE;
   pq->hSyncObject = FAKE_PAGING_SYNC;
   pq->FenceValueCPUVirtualAddress = NULL;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK fake_destroy_pq(
   HANDLE hd, const D3DDDI_DESTROYPAGINGQUEUE *pq)
{
   fake.destroy_pq_calls++;
   fake.destroy_pq_first = hd;
   (void)pq;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK fake_offer(HANDLE hd,
                                            const D3DDDICB_OFFERALLOCATIONS2 *o)
{
   (void)o;
   fake.offer_calls++;
   fake.offer_first = hd;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK fake_reclaim(HANDLE hd,
                                              D3DDDICB_RECLAIMALLOCATIONS3 *r)
{
   fake.reclaim_calls++;
   fake.reclaim_first = hd;
   fake.reclaim_paging_queue = r->PagingQueue;
   if (r->NumAllocations)
      r->pResults[0] = D3DDDI_RECLAIM_RESULT_DISCARDED;
   r->PagingFenceValue = FAKE_FENCE_VALUE;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK fake_make_resident(HANDLE hd,
                                                    D3DDDI_MAKERESIDENT *mr)
{
   fake.resident_calls++;
   fake.resident_first = hd;
   fake.resident_paging_queue = mr->hPagingQueue;
   fake.resident_param_ok = fake.resident_param_ok && mr->NumAllocations == 1 &&
                            mr->AllocationList != NULL;
   mr->PagingFenceValue = FAKE_FENCE_VALUE;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK fake_reserve(HANDLE hd,
                                              D3DDDI_RESERVEGPUVIRTUALADDRESS *r)
{
   fake.reserve_calls++;
   fake.reserve_first = hd;
   fake.reserve_hadapter = r->hAdapter;
   fake.reserve_base = r->BaseAddress;
   fake.reserve_size = r->Size;
   r->VirtualAddress = r->BaseAddress;   /* 给 BaseAddress 时 VidMm 照原位回填 */
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK fake_create_ctx(HANDLE hd,
                                                 D3DDDICB_CREATECONTEXTVIRTUAL *cc)
{
   (void)hd;
   fake.ctx_calls++;
   cc->hContext = (HANDLE)(uintptr_t)FAKE_RT_CONTEXT;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK fake_destroy_ctx(
   HANDLE hd, const D3DDDICB_DESTROYCONTEXT *d)
{
   (void)hd; (void)d;
   fake.destroy_ctx_calls++;
   return S_OK;
}

static HRESULT APIENTRY CALLBACK fake_map(HANDLE hd,
                                          D3DDDI_MAPGPUVIRTUALADDRESS *m)
{
   fake.map_calls++;
   fake.map_first = hd;
   m->VirtualAddress = m->BaseAddress;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK fake_create_hwq(HANDLE hd,
                                                 D3DDDICB_CREATEHWQUEUE *q)
{
   fake.create_hwq_calls++;
   fake.create_hwq_first = hd;
   fake.create_hwq_context = q->hHwContext;
   q->hHwQueue = (HANDLE)(uintptr_t)FAKE_RT_HWQUEUE;
   q->hHwQueueProgressFence = FAKE_HWQ_FENCE;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK fake_destroy_hwq(
   HANDLE hd, const D3DDDICB_DESTROYHWQUEUE *d)
{
   fake.destroy_hwq_calls++;
   fake.destroy_hwq_first = hd;
   fake.destroy_hwq_queue = d->hHwQueue;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK fake_submit_hwq(
   HANDLE hd, const D3DDDICB_SUBMITCOMMANDTOHWQUEUE *q)
{
   fake.submit_hwq_calls++;
   fake.submit_hwq_first = hd;
   fake.submit_hwq_queue = q->hHwQueue;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK fake_ok2(HANDLE hd, const void *p)
{
   (void)hd; (void)p;
   return S_OK;
}

static D3DDDI_DEVICECALLBACKS kt_fake;

/* GPU VA 预留回调在镜像表里的位置：Unlock2 之后隔 InvalidateCache 一项
 * （d3dumddi.h 的 _D3DDDI_DEVICECALLBACKS 成员次序：InvalidateCache 之后、
 * Map 之前） */
static_assert(offsetof(D3DDDI_DEVICECALLBACKS, pfnReserveGpuVirtualAddressCb) ==
              offsetof(D3DDDI_DEVICECALLBACKS, pfnUnlock2Cb) +
                 2 * sizeof(void *),
              "pfnReserveGpuVirtualAddressCb 在回调表里的位置不对");

/* 全部回调都给：本用例会调的几项给真实签名，其余用同一个通用桩。建分配、拆分配
 * 与建拆上下文也给（计数），用来核对它们不被调用 */
static void
kt_fill(void)
{
   memset(&kt_fake, 0, sizeof(kt_fake));
   kt_fake.pfnAllocateCb = fake_allocate;
   kt_fake.pfnDeallocate2Cb = fake_deallocate2;
   kt_fake.pfnLock2Cb = (rt_pfn_lock2_cb)fake_ok2;
   kt_fake.pfnUnlock2Cb = (rt_pfn_unlock2_cb)fake_ok2;
   kt_fake.pfnEscapeCb = fake_escape;
   kt_fake.pfnDestroyContextCb = fake_destroy_ctx;
   kt_fake.pfnCreateSynchronizationObject2Cb = (rt_pfn_create_sync2_cb)fake_ok2;
   kt_fake.pfnDestroySynchronizationObjectCb = (rt_pfn_destroy_sync_cb)fake_ok2;
   kt_fake.pfnWaitForSynchronizationObjectFromCpuCb = (rt_pfn_wait_sync_cpu_cb)fake_ok2;
   kt_fake.pfnSignalSynchronizationObjectFromCpuCb = (rt_pfn_signal_sync_cpu_cb)fake_ok2;
   kt_fake.pfnWaitForSynchronizationObjectFromGpuCb = (rt_pfn_wait_sync_gpu_cb)fake_ok2;
   kt_fake.pfnSignalSynchronizationObjectFromGpu2Cb = (rt_pfn_signal_sync_gpu2_cb)fake_ok2;
   kt_fake.pfnCreatePagingQueueCb = fake_create_pq;
   kt_fake.pfnDestroyPagingQueueCb = fake_destroy_pq;
   kt_fake.pfnMapGpuVirtualAddressCb = fake_map;
   kt_fake.pfnFreeGpuVirtualAddressCb = (rt_pfn_free_gpuva_cb)fake_ok2;
   kt_fake.pfnReserveGpuVirtualAddressCb = fake_reserve;
   kt_fake.pfnMakeResidentCb = fake_make_resident;
   kt_fake.pfnCreateContextVirtualCb = fake_create_ctx;
   kt_fake.pfnSubmitCommandCb = fake_submit;
   /* 让出与收回的三档回调：收回优先用第三版（带分页 fence 与三态结果） */
   kt_fake.pfnOfferAllocationsCb = (rt_pfn_offer_allocations_cb)fake_ok2;
   kt_fake.pfnOfferAllocations2Cb = fake_offer;
   kt_fake.pfnReclaimAllocationsCb = (rt_pfn_reclaim_allocations_cb)fake_ok2;
   kt_fake.pfnReclaimAllocations2Cb = (rt_pfn_reclaim_allocations2_cb)fake_ok2;
   kt_fake.pfnReclaimAllocations3Cb = fake_reclaim;
   /* 硬件队列五项 */
   kt_fake.pfnCreateHwQueueCb = fake_create_hwq;
   kt_fake.pfnDestroyHwQueueCb = fake_destroy_hwq;
   kt_fake.pfnSubmitCommandToHwQueueCb = fake_submit_hwq;
   kt_fake.pfnSubmitWaitForSyncObjectsToHwQueueCb =
      (rt_pfn_submit_wait_sync_hwq_cb)fake_ok2;
   kt_fake.pfnSubmitSignalSyncObjectsToHwQueueCb =
      (rt_pfn_submit_signal_sync_hwq_cb)fake_ok2;
}

static void
fake_reset(void)
{
   memset(&fake, 0, sizeof(fake));
   fake.hr = S_OK;
   fake.esc_param_ok = true;
   fake.resident_param_ok = true;
}

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 捕获 stderr 上的原因行：mesa_loge 的记录器写到 stderr（util/log.c 的 file
 * 记录器）。建设备之前把文件描述符 2 接到临时文件，读回后恢复原描述符。只在本
 * 文件用，避免为取日志改动被测代码。 */
static int capture_saved_fd = -1;
static FILE *capture_file;

static void
capture_begin(void)
{
   fflush(stderr);
   capture_file = tmpfile();
   capture_saved_fd = _dup(2);
   if (capture_file && capture_saved_fd >= 0)
      _dup2(_fileno(capture_file), 2);
}

static void
capture_end(char *out, size_t size)
{
   size_t n = 0;

   fflush(stderr);
   if (capture_saved_fd >= 0) {
      _dup2(capture_saved_fd, 2);
      _close(capture_saved_fd);
      capture_saved_fd = -1;
   }
   if (capture_file) {
      rewind(capture_file);
      n = fread(out, 1, size - 1, capture_file);
      fclose(capture_file);
      capture_file = NULL;
   }
   out[n] = '\0';
}

/* 建一个 D3D12 回调传输的设备；失败时 *out_xctx 保持 NULL */
static struct pan_kmod_dev *
d12_create(uint32_t version, void **out_xctx)
{
   return pan_wddm_kmod_dev_create_from_d3d12(FAKE_RT_ADAPTER, FAKE_RT_DEVICE,
                                              &kt_fake, NULL, &core_cb, version,
                                              out_xctx, 0, NULL);
}

/* 各入口的参数结构（用例共用，每次调用前重新初始化） */
static D3DKMT_CREATEALLOCATION ca;
static D3DDDI_ALLOCATIONINFO2 alloc_info[1];
static D3DKMT_DESTROYALLOCATION2 da;
static D3DKMT_OFFERALLOCATIONS offer;
static D3DKMT_RECLAIMALLOCATIONS2 reclaim;
static D3DDDI_RECLAIM_RESULT reclaim_result[1];
static D3DKMT_CREATEPAGINGQUEUE pq;
static D3DDDI_DESTROYPAGINGQUEUE dpq;
static D3DDDI_MAKERESIDENT mr;
static D3DKMT_CREATECONTEXTVIRTUAL cc;
static D3DKMT_CREATEHWQUEUE chq;
static D3DKMT_SUBMITCOMMANDTOHWQUEUE shq;
static uint8_t hwq_priv[FAKE_HWQ_PRIV_SIZE];
static D3DKMT_HANDLE fake_allocation = FAKE_ALLOCATION;

static void
items_reset(void)
{
   memset(&ca, 0, sizeof(ca));
   memset(alloc_info, 0, sizeof(alloc_info));
   ca.NumAllocations = 1;
   ca.pAllocationInfo2 = alloc_info;

   memset(&da, 0, sizeof(da));
   da.AllocationCount = 1;
   da.phAllocationList = &fake_allocation;
   da.Flags.SynchronousDestroy = 1;   /* 0x2：D3D12 侧同名标志同值 */

   memset(&offer, 0, sizeof(offer));
   offer.NumAllocations = 1;
   offer.HandleList = &fake_allocation;
   offer.Priority = D3DKMT_OFFER_PRIORITY_LOW;

   memset(&reclaim, 0, sizeof(reclaim));
   reclaim.hPagingQueue = FAKE_PAGING_QUEUE;   /* kmod 的内核分页队列 */
   reclaim.NumAllocations = 1;
   reclaim.HandleList = &fake_allocation;
   reclaim.pResults = reclaim_result;

   memset(&pq, 0, sizeof(pq));
   pq.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
   pq.PhysicalAdapterIndex = 0;

   memset(&dpq, 0, sizeof(dpq));
   dpq.hPagingQueue = FAKE_PAGING_QUEUE;

   memset(&mr, 0, sizeof(mr));
   mr.hPagingQueue = FAKE_PAGING_QUEUE;   /* kmod 的内核分页队列 */
   mr.NumAllocations = 1;
   mr.AllocationList = &fake_allocation;

   memset(&cc, 0, sizeof(cc));
   cc.NodeOrdinal = 0;
   cc.EngineAffinity = FAKE_ENGINE_AFFINITY;
   cc.PrivateDriverDataSize = FAKE_CTX_PRIV_SIZE;
   memset(reclaim_result, 0, sizeof(reclaim_result));

   memset(&chq, 0, sizeof(chq));
   chq.pPrivateDriverData = hwq_priv;
   chq.PrivateDriverDataSize = FAKE_HWQ_PRIV_SIZE;

   memset(&shq, 0, sizeof(shq));
   shq.HwQueueProgressFenceId = 1;
}

/* core 与 kt 两套的记录都清零 */
static void
both_reset(void)
{
   fake_reset();
   core_reset();
}

/* 区段内建一个上下文，返回组 id（失败回 0） */
static uint64_t
create_in_section(void *xctx, HANDLE h_cmdq)
{
   uint64_t id = 0;

   pan_wddm_xport_d3d12_queue_begin(xctx, h_cmdq);
   if (pan_wddm_xport_d3d12.create_context_virtual(xctx, &cc, &id) != 0)
      id = 0;
   pan_wddm_xport_d3d12_queue_end(xctx);
   return id;
}

/* 两个线程各开自己的区段建 20 个上下文：记下每次拿到的组 id 与失败次数 */
#define CONC_CONTEXTS 20

struct conc_thread_arg {
   void *xctx;
   HANDLE h_cmdq;
   uint64_t ids[CONC_CONTEXTS];
   int fails;
};

static DWORD WINAPI
conc_thread(LPVOID p)
{
   struct conc_thread_arg *a = p;

   for (unsigned i = 0; i < CONC_CONTEXTS; i++) {
      D3DKMT_CREATECONTEXTVIRTUAL c;
      uint64_t id = 0;

      memset(&c, 0, sizeof(c));
      c.EngineAffinity = FAKE_ENGINE_AFFINITY;
      c.PrivateDriverDataSize = FAKE_CTX_PRIV_SIZE;
      pan_wddm_xport_d3d12_queue_begin(a->xctx, a->h_cmdq);
      if (pan_wddm_xport_d3d12.create_context_virtual(a->xctx, &c, &id) != 0 ||
          id == 0)
         a->fails++;
      pan_wddm_xport_d3d12_queue_end(a->xctx);
      a->ids[i] = id;
   }
   return 0;
}

/* 主线程持有区段时，另一个线程建上下文：不在它自己的区段内，应被拒绝 */
struct other_thread_arg {
   void *xctx;
   NTSTATUS nt;
   uint64_t id;
};

static DWORD WINAPI
other_thread(LPVOID p)
{
   struct other_thread_arg *a = p;
   D3DKMT_CREATECONTEXTVIRTUAL c;

   memset(&c, 0, sizeof(c));
   c.EngineAffinity = FAKE_ENGINE_AFFINITY;
   c.PrivateDriverDataSize = FAKE_CTX_PRIV_SIZE;
   a->id = 0xdead;
   a->nt = pan_wddm_xport_d3d12.create_context_virtual(a->xctx, &c, &a->id);
   return 0;
}

/* 两个线程同时折算 12 种未映射的 HRESULT，每种重复多次：去重表只有 8 项，判定与
 * 追加在锁外时会写过数组末尾 */
#define HR_RACE_CODES 12
#define HR_RACE_ROUNDS 2000

static DWORD WINAPI
hr_race_thread(LPVOID p)
{
   unsigned base = (unsigned)(uintptr_t)p;

   for (unsigned r = 0; r < HR_RACE_ROUNDS; r++) {
      for (unsigned i = 0; i < HR_RACE_CODES; i++) {
         unsigned k = (i + base) % HR_RACE_CODES;

         (void)d12_hr_to_nt((HRESULT)(ULONG)(0x80071000u + k));
      }
   }
   return 0;
}

int
main(void)
{
   static const uint32_t versions[] = {
      PAN_WDDM_D3D12_CORE_CB_0022, PAN_WDDM_D3D12_CORE_CB_0050,
      PAN_WDDM_D3D12_CORE_CB_0062,
   };
   /* 四个协商版本以外的取值：版本号之间的空档与越界值 */
   static const uint32_t bad_versions[] = {
      0x0000, 0x0002, 0x0004, 0x0023, 0x0040, 0x0051, 0x0061, 0x0063,
      0x0070, 0x0100, 0xFFFF,
   };
   /* 核心层回调里建设备时要求的四项，逐项置 NULL 各拒绝一次 */
   static const struct {
      size_t offset;
      const char *name;
   } items[] = {
      { offsetof(D12_CORELAYER_DEVICECALLBACKS_PREFIX, pfnCreateContextVirtualCb),
        "pfnCreateContextVirtualCb" },
      { offsetof(D12_CORELAYER_DEVICECALLBACKS_PREFIX, pfnDestroyContextCb),
        "pfnDestroyContextCb" },
      { offsetof(D12_CORELAYER_DEVICECALLBACKS_PREFIX, pfnAllocateCb),
        "pfnAllocateCb" },
      { offsetof(D12_CORELAYER_DEVICECALLBACKS_PREFIX, pfnDeallocateCb),
        "pfnDeallocateCb" },
   };
   struct pan_kmod_dev *dev;
   struct pan_wddm_xport_d3d12 *d12 = NULL;
   void *xctx = NULL;
   uint64_t hctx;
   char log[4096];

   /* 前缀与头文件的成员次序：0003 版 12 项、0022 版 14 项、0050 版起 17 项
    * [SDK: um/d3d12umddi.h、4874-4905、7178-7218] */
   static_assert(offsetof(D12_CORELAYER_DEVICECALLBACKS_PREFIX, pfnAllocateCb) ==
                    12 * sizeof(void *),
                 "pfnAllocateCb 在核心层回调表里的位置不对");
   static_assert(offsetof(D12_CORELAYER_DEVICECALLBACKS_PREFIX,
                          pfnCreateHwQueueCb) == 16 * sizeof(void *),
                 "pfnCreateHwQueueCb 在核心层回调表里的位置不对");

   /* ---- 0. 传输表尾四项：kind 是 D3D12，caps 为 0（不开驻留、共享栅栏允许），
    *    拆设备时没有要摘的登记（dev_destroyed 不填），组号经本传输的入口查 ---- */
   CHECK(pan_wddm_xport_d3d12.kind == PAN_WDDM_KMOD_XPORT_D3D12);
   CHECK(pan_wddm_xport_d3d12.caps == 0);
   CHECK(pan_wddm_xport_d3d12.dev_destroyed == NULL);
   CHECK(pan_wddm_xport_d3d12.ctx_lookup == pan_wddm_xport_d3d12_ctx_lookup);

   /* ---- 1. 三个可用的协商版本各输入一遍：设备建成、版本记下、必备四项逐个对上；
    *    0022 版没有建硬件队列一项，表里给 FAKE_ABSENT_CB 也不读 ---- */
   for (unsigned i = 0; i < ARRAY_SIZE(versions); i++) {
      uint32_t version = versions[i];
      bool has_hwq = version != PAN_WDDM_D3D12_CORE_CB_0022;

      both_reset();
      kt_fill();
      core_fill();
      if (!has_hwq)
         core_cb.pfnCreateHwQueueCb = (d12_pfn_create_hw_queue)FAKE_ABSENT_CB;
      xctx = NULL;
      capture_begin();
      dev = d12_create(version, &xctx);
      capture_end(log, sizeof(log));
      CHECK(dev && xctx);
      if (!dev || !xctx)
         continue;
      d12 = xctx;
      CHECK(d12->core_version == version);
      CHECK(d12->pfnCreateContextVirtualCb == core_create_context_virtual);
      CHECK(d12->pfnDestroyContextCb == core_destroy_context);
      CHECK(d12->pfnAllocateCb == core_allocate);
      CHECK(d12->pfnDeallocateCb == core_deallocate);
      CHECK((d12->pfnCreateHwQueueCb == core_create_hw_queue) == has_hwq);
      if (!has_hwq)
         CHECK(d12->pfnCreateHwQueueCb == NULL);
      /* 建设备时 0xC00 DEV_QUERY × 4 与 0xC40 VERSION × 1 经 pfnEscapeCb，首参是运行时
       * 适配器句柄。VERSION 问内核有没有 RKGPU_CAP_BO_WB_MMAP（可缓存的 CPU 映射），
       * 假的回调回全 0 的信封参数区，按没有这项能力处理 */
      CHECK(fake.esc_calls == 5 && fake.esc_param_ok);
      CHECK(d12->kt == &kt_fake);
      /* 建设备那行写出建硬件队列走哪一套 */
      CHECK(strstr(log, has_hwq ? "hw queue create uses the core-layer callbacks"
                                : "hw queue create uses the runtime device "
                                  "callbacks") != NULL);
      CHECK(core.unused_calls == 0);

      pan_kmod_dev_destroy(dev);
      pan_wddm_xport_d3d12_ctx_free(xctx);
   }

   /* ---- 2. 必备四项任一为 NULL：写原因并拒绝建设备，一次回调都不发 ---- */
   for (unsigned i = 0; i < ARRAY_SIZE(items); i++) {
      both_reset();
      kt_fill();
      core_fill();
      *(void **)((char *)&core_cb + items[i].offset) = NULL;
      xctx = NULL;
      capture_begin();
      dev = d12_create(PAN_WDDM_D3D12_CORE_CB_0062, &xctx);
      capture_end(log, sizeof(log));
      CHECK(!dev && !xctx);
      CHECK(fake.esc_calls == 0);
      CHECK(strstr(log, "D3D12DDI_CORELAYER_DEVICECALLBACKS_0062") != NULL);
      CHECK(strstr(log, items[i].name) != NULL);
   }

   /* 0062 表的建硬件队列一项为 NULL：不拒绝，建硬件队列经设备回调表（见 6） */
   both_reset();
   kt_fill();
   core_fill();
   core_cb.pfnCreateHwQueueCb = NULL;
   xctx = NULL;
   dev = d12_create(PAN_WDDM_D3D12_CORE_CB_0062, &xctx);
   CHECK(dev && xctx);
   if (dev && xctx) {
      CHECK(((struct pan_wddm_xport_d3d12 *)xctx)->pfnCreateHwQueueCb == NULL);
      pan_kmod_dev_destroy(dev);
      pan_wddm_xport_d3d12_ctx_free(xctx);
   }

   /* ---- 2a. 0003 版：核心层没有建分配与拆分配，拒绝建设备，原因行写版本与缺的
    *    两项。表里给的值即使非 NULL 也不读（0003 版的结构到让出为止） ---- */
   both_reset();
   kt_fill();
   core_fill();
   core_cb.pfnAllocateCb = (d12_pfn_allocate)FAKE_ABSENT_CB;
   core_cb.pfnDeallocateCb = (d12_pfn_deallocate)FAKE_ABSENT_CB;
   xctx = NULL;
   capture_begin();
   dev = d12_create(PAN_WDDM_D3D12_CORE_CB_0003, &xctx);
   capture_end(log, sizeof(log));
   CHECK(!dev && !xctx);
   CHECK(fake.esc_calls == 0);
   CHECK(strstr(log, "D3D12DDI_CORELAYER_DEVICECALLBACKS_0003") != NULL);
   CHECK(strstr(log, "version 0x0003") != NULL);
   CHECK(strstr(log, "pfnAllocateCb") != NULL);
   CHECK(strstr(log, "pfnDeallocateCb") != NULL);

   /* ---- 2b. 开发板实测的两张表：核心层回调表版本 0x0062，pfnCreatePagingQueueCb
    *    与 pfnDestroyPagingQueueCb 为 NULL；设备回调表的 pfnAllocateCb 与
    *    pfnDeallocate2Cb 为 NULL，其余非 NULL。本传输不读前两项、不调后两项，设备
    *    照样建成；核心层其余不调的项（驻留、逐出、让出、收回）也置 NULL ---- */
   both_reset();
   kt_fill();
   core_fill();
   core_cb.pfnCreatePagingQueueCb = NULL;
   core_cb.pfnDestroyPagingQueueCb = NULL;
   core_cb.pfnMakeResidentCb = NULL;
   core_cb.pfnEvictCb = NULL;
   core_cb.pfnReclaimAllocations2Cb = NULL;
   core_cb.pfnOfferAllocationsCb = NULL;
   kt_fake.pfnAllocateCb = NULL;
   kt_fake.pfnDeallocate2Cb = NULL;
   items_reset();
   xctx = NULL;
   dev = d12_create(PAN_WDDM_D3D12_CORE_CB_0062, &xctx);
   CHECK(dev && xctx);
   if (dev && xctx) {
      CHECK(pan_wddm_xport_d3d12.create_allocation2(xctx, &ca) == 0);
      CHECK(core.allocate == 1 && fake.alloc_calls == 0);
      CHECK(pan_wddm_xport_d3d12.destroy_allocation2(xctx, &da, 0) == 0);
      CHECK(core.deallocate == 1 && fake.dealloc_calls == 0);
      CHECK(pan_wddm_xport_d3d12.create_paging_queue(xctx, &pq) == 0);
      CHECK(fake.pq_calls == 1 && fake.pq_first == FAKE_RT_DEVICE);
      CHECK(pan_wddm_xport_d3d12.destroy_paging_queue(xctx, &dpq) == 0);
      CHECK(fake.destroy_pq_calls == 1 &&
            fake.destroy_pq_first == FAKE_RT_DEVICE);
      CHECK(pan_wddm_xport_d3d12.make_resident(xctx, &mr) == 0);
      CHECK(fake.resident_calls == 1 &&
            fake.resident_paging_queue == FAKE_PAGING_QUEUE);
      pan_kmod_dev_destroy(dev);
      pan_wddm_xport_d3d12_ctx_free(xctx);
   }

   /* ---- 3. 版本非法、核心层回调指针为 NULL、输出参数为 NULL、设备回调表为
    *    NULL 或不全：各自拒绝，且不发回调 ---- */
   for (unsigned i = 0; i < ARRAY_SIZE(bad_versions); i++) {
      both_reset();
      kt_fill();
      core_fill();
      xctx = NULL;
      CHECK(!d12_create(bad_versions[i], &xctx) && !xctx);
      CHECK(fake.esc_calls == 0);
   }

   both_reset();
   kt_fill();
   core_fill();
   xctx = NULL;
   CHECK(!pan_wddm_kmod_dev_create_from_d3d12(
            FAKE_RT_ADAPTER, FAKE_RT_DEVICE, &kt_fake, NULL, NULL,
            PAN_WDDM_D3D12_CORE_CB_0062, &xctx, 0, NULL) && !xctx);
   CHECK(!pan_wddm_kmod_dev_create_from_d3d12(
            FAKE_RT_ADAPTER, FAKE_RT_DEVICE, &kt_fake, NULL, &core_cb,
            PAN_WDDM_D3D12_CORE_CB_0062, NULL, 0, NULL));
   CHECK(!pan_wddm_kmod_dev_create_from_d3d12(
            FAKE_RT_ADAPTER, FAKE_RT_DEVICE, NULL, NULL, &core_cb,
            PAN_WDDM_D3D12_CORE_CB_0062, &xctx, 0, NULL) && !xctx);
   CHECK(d12_kt_missing(NULL, PAN_WDDM_D3D12_CORE_CB_0062) ==
         ARRAY_SIZE(d12_kt_required));
   CHECK(fake.esc_calls == 0);

   /* 设备回调表的 15 个必备入口：缺项日志要写出缺的是哪一项，所以先按真表
    * 核对每项的名字与序号，再逐项置 NULL，各拒绝一次并报出恰好缺一项。序号
    * 是成员在表里的下标，按指针宽度换算成偏移 */
   static const struct {
      size_t offset;
      const char *name;
   } kt_items[] = {
      { offsetof(D3DDDI_DEVICECALLBACKS, pfnLock2Cb), "pfnLock2Cb" },
      { offsetof(D3DDDI_DEVICECALLBACKS, pfnUnlock2Cb), "pfnUnlock2Cb" },
      { offsetof(D3DDDI_DEVICECALLBACKS, pfnEscapeCb), "pfnEscapeCb" },
      { offsetof(D3DDDI_DEVICECALLBACKS, pfnCreateSynchronizationObject2Cb),
        "pfnCreateSynchronizationObject2Cb" },
      { offsetof(D3DDDI_DEVICECALLBACKS, pfnDestroySynchronizationObjectCb),
        "pfnDestroySynchronizationObjectCb" },
      { offsetof(D3DDDI_DEVICECALLBACKS,
                 pfnWaitForSynchronizationObjectFromCpuCb),
        "pfnWaitForSynchronizationObjectFromCpuCb" },
      { offsetof(D3DDDI_DEVICECALLBACKS,
                 pfnSignalSynchronizationObjectFromCpuCb),
        "pfnSignalSynchronizationObjectFromCpuCb" },
      { offsetof(D3DDDI_DEVICECALLBACKS,
                 pfnWaitForSynchronizationObjectFromGpuCb),
        "pfnWaitForSynchronizationObjectFromGpuCb" },
      { offsetof(D3DDDI_DEVICECALLBACKS,
                 pfnSignalSynchronizationObjectFromGpu2Cb),
        "pfnSignalSynchronizationObjectFromGpu2Cb" },
      { offsetof(D3DDDI_DEVICECALLBACKS, pfnCreatePagingQueueCb),
        "pfnCreatePagingQueueCb" },
      { offsetof(D3DDDI_DEVICECALLBACKS, pfnDestroyPagingQueueCb),
        "pfnDestroyPagingQueueCb" },
      { offsetof(D3DDDI_DEVICECALLBACKS, pfnMapGpuVirtualAddressCb),
        "pfnMapGpuVirtualAddressCb" },
      { offsetof(D3DDDI_DEVICECALLBACKS, pfnFreeGpuVirtualAddressCb),
        "pfnFreeGpuVirtualAddressCb" },
      { offsetof(D3DDDI_DEVICECALLBACKS, pfnMakeResidentCb),
        "pfnMakeResidentCb" },
      { offsetof(D3DDDI_DEVICECALLBACKS, pfnSubmitCommandCb),
        "pfnSubmitCommandCb" },
   };

   CHECK(ARRAY_SIZE(kt_items) == ARRAY_SIZE(d12_kt_required));
   for (unsigned i = 0; i < ARRAY_SIZE(d12_kt_required); i++) {
      CHECK(d12_kt_required[i].index * sizeof(void *) == kt_items[i].offset);
      CHECK(strcmp(d12_kt_required[i].name, kt_items[i].name) == 0);
   }

   for (unsigned i = 0; i < ARRAY_SIZE(kt_items); i++) {
      both_reset();
      kt_fill();
      core_fill();
      *(void **)((char *)&kt_fake + kt_items[i].offset) = NULL;
      CHECK(d12_kt_missing(&kt_fake, PAN_WDDM_D3D12_CORE_CB_0062) == 1u);
      xctx = NULL;
      CHECK(!d12_create(PAN_WDDM_D3D12_CORE_CB_0062, &xctx) && !xctx);
      CHECK(fake.esc_calls == 0);
   }

   /* ---- 3a. 设备回调表缺项时拒绝的原因行写出表名、版本与字段；同一项第一次写
    *    全文，之后只计数 ---- */
   {
      unsigned pq_item = 0;

      for (unsigned i = 0; i < ARRAY_SIZE(d12_kt_required); i++) {
         if (strcmp(d12_kt_required[i].name, "pfnCreatePagingQueueCb") == 0)
            pq_item = i;
      }

      both_reset();
      kt_fill();
      core_fill();
      kt_fake.pfnCreatePagingQueueCb = NULL;
      memset(d12_kt_missing_logs, 0, sizeof(d12_kt_missing_logs));
      d12_kt_missing_total = 0;
      xctx = NULL;
      capture_begin();
      CHECK(!d12_create(PAN_WDDM_D3D12_CORE_CB_0062, &xctx) && !xctx);
      CHECK(!d12_create(PAN_WDDM_D3D12_CORE_CB_0062, &xctx) && !xctx);
      capture_end(log, sizeof(log));
      CHECK(strstr(log, "D3DDDI_DEVICECALLBACKS") != NULL);
      CHECK(strstr(log, "core-layer callbacks version 0x0062") != NULL);
      CHECK(strstr(log, "pfnCreatePagingQueueCb") != NULL);
      CHECK(strstr(strstr(log, "pfnCreatePagingQueueCb") + 1,
                   "pfnCreatePagingQueueCb") == NULL);   /* 只写一行 */
      CHECK(d12_kt_missing_logs[pq_item + 1] == 2);
      CHECK(d12_kt_missing_total == 2);
   }

   /* ---- 4. 路由表逐入口：每个入口调一次，核对走哪张表、首参是什么 ---- */
   both_reset();
   kt_fill();
   core_fill();
   items_reset();
   xctx = NULL;
   dev = d12_create(PAN_WDDM_D3D12_CORE_CB_0062, &xctx);
   CHECK(dev && xctx);
   if (dev && xctx) {
      D3DKMT_ESCAPE esc;
      D3DDDI_MAPGPUVIRTUALADDRESS map;
      uint64_t hwq = 0;

      d12 = xctx;

      /* 建分配：核心层，首参是运行时设备句柄，出参写回调用方的数组 */
      both_reset();
      CHECK(pan_wddm_xport_d3d12.create_allocation2(xctx, &ca) == 0);
      CHECK(core.allocate == 1 && core.param_ok);
      CHECK(core.first == FAKE_RT_DEVICE);
      CHECK(alloc_info[0].hAllocation == FAKE_ALLOCATION);
      CHECK(fake.alloc_calls == 0);

      /* 拆分配：核心层，标志位按位搬（0x2 对应 SYNCHRONOUS_DESTROY） */
      both_reset();
      CHECK(pan_wddm_xport_d3d12.destroy_allocation2(xctx, &da, 0) == 0);
      CHECK(core.deallocate == 1 && core.param_ok);
      CHECK(core.first == FAKE_RT_DEVICE && fake.dealloc_calls == 0);

      /* 拆分配按资源销毁：hResource 非 0 时只填它 */
      both_reset();
      CHECK(pan_wddm_xport_d3d12.destroy_allocation2(
               xctx, &da, (uint64_t)(uintptr_t)FAKE_RT_DEVICE) == 0);
      CHECK(core.deallocate == 1);
      CHECK(core.last_deallocate.hResource == FAKE_RT_DEVICE);
      CHECK(core.last_deallocate.NumAllocations == 0);

      /* 让出：设备回调表，首参是运行时设备句柄 */
      both_reset();
      CHECK(pan_wddm_xport_d3d12.offer_allocations(xctx, &offer) == 0);
      CHECK(fake.offer_calls == 1 && fake.offer_first == FAKE_RT_DEVICE);
      CHECK(core.unused_calls == 0);

      /* 收回：设备回调表，分页队列取调用方结构里的内核分页队列，三态结果与分页
       * 点拷回 */
      both_reset();
      CHECK(pan_wddm_xport_d3d12.reclaim_allocations(xctx, &reclaim) == 0);
      CHECK(fake.reclaim_calls == 1 && fake.reclaim_first == FAKE_RT_DEVICE);
      CHECK(fake.reclaim_paging_queue == FAKE_PAGING_QUEUE);
      CHECK(reclaim_result[0] == D3DDDI_RECLAIM_RESULT_DISCARDED);
      CHECK(reclaim.PagingFenceValue == FAKE_FENCE_VALUE);
      CHECK(core.unused_calls == 0);

      /* 建分页队列与拆分页队列：设备回调表，首参是运行时设备句柄 */
      both_reset();
      CHECK(pan_wddm_xport_d3d12.create_paging_queue(xctx, &pq) == 0);
      CHECK(fake.pq_calls == 1 && fake.pq_first == FAKE_RT_DEVICE);
      CHECK(pq.hPagingQueue == FAKE_PAGING_QUEUE &&
            pq.hSyncObject == FAKE_PAGING_SYNC);
      both_reset();
      CHECK(pan_wddm_xport_d3d12.destroy_paging_queue(xctx, &dpq) == 0);
      CHECK(fake.destroy_pq_calls == 1 &&
            fake.destroy_pq_first == FAKE_RT_DEVICE);

      /* 驻留：设备回调表，分页队列取调用方结构里的内核分页队列 */
      both_reset();
      items_reset();
      CHECK(pan_wddm_xport_d3d12.make_resident(xctx, &mr) == 0);
      CHECK(fake.resident_calls == 1 && fake.resident_first == FAKE_RT_DEVICE);
      CHECK(fake.resident_paging_queue == FAKE_PAGING_QUEUE);
      CHECK(fake.resident_param_ok);
      CHECK(mr.PagingFenceValue == FAKE_FENCE_VALUE);
      CHECK(core.unused_calls == 0);

      /* Escape：设备回调表，首参是运行时适配器句柄 */
      both_reset();
      memset(&esc, 0, sizeof(esc));
      CHECK(pan_wddm_xport_d3d12.escape(xctx, &esc, 0) == 0);
      CHECK(fake.esc_calls == 1 && fake.esc_param_ok);

      /* GPU 地址映射：设备回调表 */
      both_reset();
      memset(&map, 0, sizeof(map));
      map.BaseAddress = 0x40000000;
      CHECK(pan_wddm_xport_d3d12.map_gpu_virtual_address(xctx, &map) == 0);
      CHECK(fake.map_calls == 1 && fake.map_first == FAKE_RT_DEVICE &&
            map.VirtualAddress == 0x40000000);

      /* 建上下文：区段内，核心层，首参是区段登记的运行时命令队列句柄；出参登记
       * 成 32 位组 id */
      both_reset();
      items_reset();
      capture_begin();
      hctx = create_in_section(xctx, FAKE_RT_CMDQ);
      capture_end(log, sizeof(log));
      CHECK(hctx != 0 && hctx != FAKE_RT_CONTEXT);
      CHECK(core.create_ctx == 1 && core.param_ok);
      CHECK(core.first == FAKE_RT_CMDQ);
      CHECK(fake.ctx_calls == 0);
      CHECK(strstr(log, "created on runtime command queue") != NULL);
      CHECK((uintptr_t)pan_wddm_xport_d3dddi_ctx_lookup(d12->rt,
                                                        (uint32_t)hctx) ==
            FAKE_RT_CONTEXT);

      /* 按组号查运行时上下文（D3D12 传输自己的入口，与上面那一次是同一张表）：
       * 登记过的组 id 取回回调交下的 HANDLE 原值；组号 0、越界与空上下文各回空 */
      CHECK((uintptr_t)pan_wddm_xport_d3d12_ctx_lookup(xctx, (uint32_t)hctx) ==
            FAKE_RT_CONTEXT);
      CHECK(pan_wddm_xport_d3d12_ctx_lookup(xctx, 0) == NULL);
      CHECK(pan_wddm_xport_d3d12_ctx_lookup(
               xctx, (uint32_t)hctx + PAN_WDDM_RT_MAX_CONTEXTS) == NULL);
      CHECK(pan_wddm_xport_d3d12_ctx_lookup(NULL, (uint32_t)hctx) == NULL);

      /* kmod 的组句柄查询对 D3D12 传输取同一个值（经表的 ctx_lookup 槽）；硬件
       * 队列没有记录（kmod 的组记录只在建组路径里写）时查询回假 */
      CHECK((uintptr_t)pan_wddm_kmod_group_runtime_handle(dev, (uint32_t)hctx) ==
            FAKE_RT_CONTEXT);
      /* 设备的传输种类按表的 kind 报 D3D12；caps 为 0，不开驻留管理 */
      CHECK(pan_wddm_kmod_dev_xport_kind(dev) == PAN_WDDM_KMOD_XPORT_D3D12);
      CHECK(!to_wddm_dev(dev)->resid_enabled);
      {
         uint64_t hwqueue = 0xdeadbeefull;

         CHECK(!pan_wddm_kmod_group_hw_queue(dev, (uint32_t)hctx, &hwqueue));
         CHECK(hwqueue == 0xdeadbeefull);
      }

      /* 建硬件队列：区段已结束，核心层 pfnCreateHwQueueCb 的首参仍是该上下文
       * 记下的命令队列句柄，hHwContext 是运行时上下文句柄；指针宽的队列句柄经
       * 出参交回，建成行写出命令队列句柄 */
      both_reset();
      capture_begin();
      CHECK(pan_wddm_xport_d3d12.create_hw_queue(xctx, &chq, hctx, &hwq) == 0);
      capture_end(log, sizeof(log));
      CHECK(core.create_hwq == 1 && core.param_ok);
      CHECK(core.first == FAKE_RT_CMDQ);
      CHECK(fake.create_hwq_calls == 0);
      CHECK(hwq == FAKE_RT_HWQUEUE);
      CHECK(chq.hHwQueue == 0 && chq.hHwQueueProgressFence == FAKE_HWQ_FENCE);
      CHECK(strstr(log, "created on context") != NULL);
      CHECK(strstr(log, "runtime command queue") != NULL);

      /* 经硬件队列提交：设备回调表，首参是运行时设备句柄，队列句柄按原值传 */
      both_reset();
      CHECK(pan_wddm_xport_d3d12.submit_command_to_hw_queue(xctx, &shq, hwq) ==
            0);
      CHECK(fake.submit_hwq_calls == 1 &&
            fake.submit_hwq_first == FAKE_RT_DEVICE &&
            (uintptr_t)fake.submit_hwq_queue == FAKE_RT_HWQUEUE);

      /* 拆硬件队列：核心层 pfnCreateHwQueueCb 建出的队列生命周期归运行时，核心层
       * 没有拆回调，不转给设备回调表的 pfnDestroyHwQueueCb（那样只会拿到
       * E_INVALIDARG）；直接返回成功，失败计数不增加，说明只写第一次 */
      both_reset();
      fake.hr = E_INVALIDARG;   /* 运行时对运行时自有的队列回的就是这个码 */
      capture_begin();
      CHECK(pan_wddm_xport_d3d12.destroy_hw_queue(xctx, hwq) == 0);
      CHECK(pan_wddm_xport_d3d12.destroy_hw_queue(xctx, hwq) == 0);
      capture_end(log, sizeof(log));
      CHECK(fake.destroy_hwq_calls == 0);
      CHECK(to_wddm_dev(dev)->hwq_destroy_fail_calls == 0);
      CHECK(strstr(log, "is not destroyed here") != NULL);
      CHECK(strstr(log, "managed by the runtime") != NULL);
      if (strstr(log, "is not destroyed here") != NULL)
         CHECK(strstr(strstr(log, "is not destroyed here") + 1,
                      "is not destroyed here") == NULL);   /* 只写一次 */
      CHECK(core.create_hwq == 0 && core.unused_calls == 0);

      /* 建硬件队列：上下文未登记（组 id 0 与已拆的 id）时拒绝，不调回调 */
      both_reset();
      memset(d12_log_counts, 0, sizeof(d12_log_counts));
      hwq = 0x1;
      capture_begin();
      CHECK(pan_wddm_xport_d3d12.create_hw_queue(xctx, &chq, 0, &hwq) ==
            (NTSTATUS)0xC000000DL);
      capture_end(log, sizeof(log));
      CHECK(hwq == 0);
      CHECK(core.create_hwq == 0 && fake.create_hwq_calls == 0);
      CHECK(strstr(log, "hw queue create refused, hcontext=0") != NULL);

      /* 拆上下文：核心层，首参是建它时记下的命令队列句柄，不需要区段 */
      both_reset();
      capture_begin();
      CHECK(pan_wddm_xport_d3d12.destroy_context(xctx, hctx) == 0);
      capture_end(log, sizeof(log));
      CHECK(core.destroy_ctx == 1 && core.param_ok);
      CHECK(core.first == FAKE_RT_CMDQ);
      CHECK(fake.destroy_ctx_calls == 0);
      CHECK(strstr(log, "destroyed on runtime command queue") != NULL);
      CHECK(pan_wddm_xport_d3dddi_ctx_lookup(d12->rt, (uint32_t)hctx) == NULL);
      CHECK(pan_wddm_xport_d3d12_ctx_lookup(xctx, (uint32_t)hctx) == NULL);
      CHECK(!pan_wddm_kmod_group_runtime_handle(dev, (uint32_t)hctx));

      /* 已拆的上下文上建硬件队列：拒绝 */
      both_reset();
      CHECK(pan_wddm_xport_d3d12.create_hw_queue(xctx, &chq, hctx, &hwq) ==
            (NTSTATUS)0xC000000DL);
      CHECK(core.create_hwq == 0 && fake.create_hwq_calls == 0);

      /* 建拆适配器与设备的五入口、按 NT 句柄打开共享资源、键控互斥：与回调
       * 传输一样没有入口。GPU VA 预留有入口，记账键是运行时适配器句柄 */
      CHECK(!pan_wddm_xport_d3d12.enum_adapters);
      CHECK(!pan_wddm_xport_d3d12.create_device);
      CHECK(!pan_wddm_xport_d3d12.destroy_device);
      CHECK(!pan_wddm_xport_d3d12.close_adapter);
      CHECK(!pan_wddm_xport_d3d12.open_resource_from_nt_handle);
      CHECK(pan_wddm_xport_d3d12.reserve_gpu_virtual_address ==
            d12_reserve_gpu_virtual_address);
      CHECK(pan_wddm_xport_d3d12.va_share_key(xctx) ==
            (uint64_t)(uintptr_t)FAKE_RT_ADAPTER);
      CHECK(!pan_wddm_xport_d3d12.destroy_keyed_mutex);

      /* GPU VA 预留：经回调传输的 pfnReserveGpuVirtualAddressCb，首参是运行时
       * 设备句柄。hAdapter 一栏填 0（网页：0 由运行时换成内核 D3DKMT_HANDLE），
       * 日志第一次调用时写出取值。回调传输自己的表项指向同一个实现 */
      {
         D3DDDI_RESERVEGPUVIRTUALADDRESS r;

         CHECK(pan_wddm_xport_d3dddi.reserve_gpu_virtual_address ==
               rt_reserve_gpu_virtual_address);

         both_reset();
         memset(&r, 0, sizeof(r));
         r.hAdapter = 0;   /* 开发板上运行时的设备没有 LADAPTER：照网页的约定 */
         r.BaseAddress = WIN_BASE_FOR_TEST;
         r.Size = WIN_SIZE_FOR_TEST;
         r.ReservationType = D3DDDIGPUVIRTUALADDRESS_RESERVE_NO_ACCESS;
         capture_begin();
         CHECK(pan_wddm_xport_d3d12.reserve_gpu_virtual_address(xctx, &r) == 0);
         capture_end(log, sizeof(log));
         CHECK(fake.reserve_calls == 1 && fake.reserve_first == FAKE_RT_DEVICE);
         CHECK(fake.reserve_hadapter == 0 && r.hAdapter == 0);
         CHECK(fake.reserve_base == WIN_BASE_FOR_TEST &&
               fake.reserve_size == WIN_SIZE_FOR_TEST);
         CHECK(r.VirtualAddress == WIN_BASE_FOR_TEST);
         CHECK(strstr(log, "D3DDDI_RESERVEGPUVIRTUALADDRESS.hAdapter=0") != NULL);

         /* 回调为 NULL：写一行原因、回 PAN_WDDM_NT_ENTRY_ABSENT，一个回调都
          * 不发；调用方按"传输没有预留入口"处理 */
         kt_fake.pfnReserveGpuVirtualAddressCb = NULL;
         both_reset();
         memset(&r, 0, sizeof(r));
         r.BaseAddress = WIN_BASE_FOR_TEST;
         r.Size = WIN_SIZE_FOR_TEST;
         capture_begin();
         CHECK(pan_wddm_xport_d3d12.reserve_gpu_virtual_address(xctx, &r) ==
               PAN_WDDM_NT_ENTRY_ABSENT);
         capture_end(log, sizeof(log));
         CHECK(fake.reserve_calls == 0);
         CHECK(strstr(log, "pfnReserveGpuVirtualAddressCb is NULL") != NULL);
         kt_fake.pfnReserveGpuVirtualAddressCb = fake_reserve;

         /* 回调返回的 HRESULT 按回调传输的折算表（rt_hr_to_nt）折算 */
         both_reset();
         memset(&r, 0, sizeof(r));
         fake.hr = E_INVALIDARG;
         CHECK(pan_wddm_xport_d3d12.reserve_gpu_virtual_address(xctx, &r) ==
               (NTSTATUS)0xC000000DL);
         fake.hr = E_OUTOFMEMORY;
         CHECK(pan_wddm_xport_d3d12.reserve_gpu_virtual_address(xctx, &r) ==
               (NTSTATUS)0xC0000017L);
         fake.hr = S_OK;
      }

      /* 页表更新：转发到回调传输的实现。假回调表不给
       * pfnUpdateGpuVirtualAddressCb，回调传输写一行原因并拒绝；读到这一行说明
       * 调用走到了回调传输 */
      {
         struct pan_kmod_va_update_op op;
         struct pan_wddm_update_va_args up;

         CHECK(pan_wddm_xport_d3d12.update_gpu_virtual_address ==
               d12_update_gpu_virtual_address);
         CHECK(!kt_fake.pfnUpdateGpuVirtualAddressCb);
         memset(&op, 0, sizeof(op));
         memset(&up, 0, sizeof(up));
         up.ops = &op;
         up.op_count = 1;
         both_reset();
         capture_begin();
         CHECK(pan_wddm_xport_d3d12.update_gpu_virtual_address(xctx, &up) ==
               (NTSTATUS)0xC0000002L);
         capture_end(log, sizeof(log));
         CHECK(strstr(log, "pfnUpdateGpuVirtualAddressCb is NULL") != NULL);
      }

      /* ---- 5. 拒绝分支：写出对象、字段与取值后返回 STATUS_INVALID_PARAMETER
       *    （组句柄表满回 STATUS_INSUFFICIENT_RESOURCES），且不调回调 ---- */

      /* 建分配：NumAllocations 与分配数组对不上时拒 */
      both_reset();
      items_reset();
      ca.pAllocationInfo2 = NULL;
      CHECK(pan_wddm_xport_d3d12.create_allocation2(xctx, &ca) ==
            (NTSTATUS)0xC000000DL);
      CHECK(core.allocate == 0);

      /* 区段外建上下文：不调运行时，原因行写设备、NodeOrdinal、EngineAffinity 与
       * "不在区段内" */
      both_reset();
      items_reset();
      memset(d12_log_counts, 0, sizeof(d12_log_counts));
      hctx = 0x1;
      capture_begin();
      CHECK(pan_wddm_xport_d3d12.create_context_virtual(xctx, &cc, &hctx) ==
            (NTSTATUS)0xC000000DL);
      capture_end(log, sizeof(log));
      CHECK(hctx == 0);
      CHECK(core.create_ctx == 0 && fake.ctx_calls == 0);
      CHECK(strstr(log, "create context refused") != NULL);
      CHECK(strstr(log, "NodeOrdinal=0, EngineAffinity=0x1") != NULL);
      CHECK(strstr(log, "not in a queue section on this thread") != NULL);

      /* 区段登记的句柄为 NULL：同样拒绝 */
      both_reset();
      memset(d12_log_counts, 0, sizeof(d12_log_counts));
      capture_begin();
      CHECK(create_in_section(xctx, NULL) == 0);
      capture_end(log, sizeof(log));
      CHECK(core.create_ctx == 0);
      CHECK(strstr(log, "registered a NULL hRTCommandQueue") != NULL);

      /* 主线程持有区段时，另一个线程建上下文：它不是登记线程，拒绝 */
      {
         struct other_thread_arg oa = { .xctx = xctx };
         HANDLE t;

         both_reset();
         pan_wddm_xport_d3d12_queue_begin(xctx, FAKE_RT_CMDQ);
         t = CreateThread(NULL, 0, other_thread, &oa, 0, NULL);
         CHECK(t != NULL);
         if (t) {
            WaitForSingleObject(t, INFINITE);
            CloseHandle(t);
         }
         pan_wddm_xport_d3d12_queue_end(xctx);
         CHECK(oa.nt == (NTSTATUS)0xC000000DL && oa.id == 0);
         CHECK(core.create_ctx == 0);
      }

      /* 让出的优先级：0 与 5 越界，1～4 放行（判据在回调传输） */
      {
         static const struct {
            D3DKMT_OFFER_PRIORITY prio;
            NTSTATUS nt;
         } prios[] = {
            { (D3DKMT_OFFER_PRIORITY)0, (NTSTATUS)0xC000000DL },
            { D3DKMT_OFFER_PRIORITY_LOW, 0 },
            { D3DKMT_OFFER_PRIORITY_NORMAL, 0 },
            { D3DKMT_OFFER_PRIORITY_HIGH, 0 },
            { D3DKMT_OFFER_PRIORITY_AUTO, 0 },
            { (D3DKMT_OFFER_PRIORITY)5, (NTSTATUS)0xC000000DL },
         };

         for (unsigned i = 0; i < ARRAY_SIZE(prios); i++) {
            both_reset();
            items_reset();
            offer.Priority = prios[i].prio;
            CHECK(pan_wddm_xport_d3d12.offer_allocations(xctx, &offer) ==
                  prios[i].nt);
            CHECK(fake.offer_calls == (prios[i].nt == 0 ? 1u : 0u));
         }
      }

      /* 组句柄表满：表里最多 PAN_WDDM_RT_MAX_CONTEXTS 项，区段内的下一个上下文
       * 建完立即用区段句柄拆掉，回 STATUS_INSUFFICIENT_RESOURCES，不留半个 */
      {
         uint64_t ids[PAN_WDDM_RT_MAX_CONTEXTS];

         both_reset();
         items_reset();
         for (unsigned i = 0; i < PAN_WDDM_RT_MAX_CONTEXTS; i++) {
            ids[i] = create_in_section(xctx, FAKE_RT_CMDQ);
            CHECK(ids[i] != 0);
         }
         CHECK(core.create_ctx == PAN_WDDM_RT_MAX_CONTEXTS);

         both_reset();
         pan_wddm_xport_d3d12_queue_begin(xctx, FAKE_RT_CMDQ_2);
         hctx = 0;
         CHECK(pan_wddm_xport_d3d12.create_context_virtual(xctx, &cc, &hctx) ==
               (NTSTATUS)0xC000009AL);
         pan_wddm_xport_d3d12_queue_end(xctx);
         CHECK(hctx == 0);
         CHECK(core.create_ctx == 1);
         CHECK(core.destroy_ctx == 1 && core.first == FAKE_RT_CMDQ_2);
         CHECK(core.last_destroy_ctx.hContext ==
               (HANDLE)(uintptr_t)FAKE_RT_CONTEXT);

         /* 腾空表：后面的用例还要建上下文 */
         both_reset();
         for (unsigned i = 0; i < PAN_WDDM_RT_MAX_CONTEXTS; i++)
            CHECK(pan_wddm_xport_d3d12.destroy_context(xctx, ids[i]) == 0);
         CHECK(core.destroy_ctx == PAN_WDDM_RT_MAX_CONTEXTS);
         CHECK(core.first == FAKE_RT_CMDQ);
      }

      /* 拆未登记的上下文：id 0 与表外的 id 都不在表里，拒且不调回调 */
      both_reset();
      CHECK(pan_wddm_xport_d3d12.destroy_context(xctx, 0) ==
            (NTSTATUS)0xC000000DL);
      CHECK(pan_wddm_xport_d3d12.destroy_context(
               xctx, PAN_WDDM_RT_MAX_CONTEXTS + 1) == (NTSTATUS)0xC000000DL);
      CHECK(core.destroy_ctx == 0);

      /* 组句柄映射里有、记录表里没有（不经本传输登记的组）：拒绝拆，不以 NULL
       * 命令队列句柄调运行时 */
      {
         uint32_t foreign = pan_wddm_xport_d3dddi_ctx_insert(
            d12->rt, (void *)(uintptr_t)FAKE_RT_CONTEXT);

         CHECK(foreign != 0);
         both_reset();
         CHECK(pan_wddm_xport_d3d12.destroy_context(xctx, foreign) ==
               (NTSTATUS)0xC000000DL);
         CHECK(core.destroy_ctx == 0);
         pan_wddm_xport_d3dddi_ctx_remove(d12->rt, foreign);
      }

      /* ---- 6. 回调返回八种 HRESULT 时的折算结果。核心层一侧（建拆分配、建拆
       *    上下文、建硬件队列）按本传输的折算（d12_hr_to_nt，nt 一列），设备回调
       *    表一侧（分页队列、驻留、让出、收回）按回调传输的折算（rt_hr_to_nt，
       *    nt_rt 一列），两侧对这八种码折成同样的值：E_OUTOFMEMORY 折成
       *    STATUS_NO_MEMORY，D3DDDIERR_OUTOFVIDEOMEMORY 折成
       *    STATUS_GRAPHICS_NO_VIDEO_MEMORY，DXGI 的四个移除码折成
       *    STATUS_DEVICE_REMOVED。0x8007000E 与 0x887A0005 是开发板日志里出现过的
       *    原始码 ---- */
      static const struct {
         HRESULT hr;
         NTSTATUS nt;
         NTSTATUS nt_rt;
      } convert[] = {
         { E_OUTOFMEMORY,             (NTSTATUS)0xC0000017L, (NTSTATUS)0xC0000017L },
         { (HRESULT)(ULONG)0x8876017C /* D3DDDIERR_OUTOFVIDEOMEMORY */,
                                      (NTSTATUS)0xC01E0100L, (NTSTATUS)0xC01E0100L },
         { E_INVALIDARG,              (NTSTATUS)0xC000000DL, (NTSTATUS)0xC000000DL },
         { E_ACCESSDENIED,            (NTSTATUS)0xC0000022L, (NTSTATUS)0xC0000022L },
         { (HRESULT)(ULONG)0x88760870 /* D3DDDIERR_DEVICEREMOVED */,
                                      (NTSTATUS)0xC00002B6L, (NTSTATUS)0xC00002B6L },
         { (HRESULT)(ULONG)0x887A0005 /* DXGI_ERROR_DEVICE_REMOVED */,
                                      (NTSTATUS)0xC00002B6L, (NTSTATUS)0xC00002B6L },
         { (HRESULT)(ULONG)0x887A0006 /* DXGI_ERROR_DEVICE_HUNG */,
                                      (NTSTATUS)0xC00002B6L, (NTSTATUS)0xC00002B6L },
         { (HRESULT)(ULONG)0x887A0007 /* DXGI_ERROR_DEVICE_RESET */,
                                      (NTSTATUS)0xC00002B6L, (NTSTATUS)0xC00002B6L },
         { (HRESULT)(ULONG)0x887A0020 /* DXGI_ERROR_DRIVER_INTERNAL_ERROR */,
                                      (NTSTATUS)0xC00002B6L, (NTSTATUS)0xC00002B6L },
         { E_PENDING,                 (NTSTATUS)0x00000103L, (NTSTATUS)0x00000103L },
      };

      for (unsigned i = 0; i < ARRAY_SIZE(convert); i++) {
         uint64_t q = 0;

         both_reset();
         items_reset();
         core.hr = convert[i].hr;
         fake.hr = convert[i].hr;
         CHECK(pan_wddm_xport_d3d12.create_allocation2(xctx, &ca) ==
               convert[i].nt);
         CHECK(pan_wddm_xport_d3d12.destroy_allocation2(xctx, &da, 0) ==
               convert[i].nt);
         CHECK(pan_wddm_xport_d3d12.offer_allocations(xctx, &offer) ==
               convert[i].nt_rt);
         CHECK(pan_wddm_xport_d3d12.reclaim_allocations(xctx, &reclaim) ==
               convert[i].nt_rt);
         CHECK(pan_wddm_xport_d3d12.create_paging_queue(xctx, &pq) ==
               convert[i].nt_rt);
         CHECK(pan_wddm_xport_d3d12.destroy_paging_queue(xctx, &dpq) ==
               convert[i].nt_rt);
         CHECK(pan_wddm_xport_d3d12.make_resident(xctx, &mr) ==
               convert[i].nt_rt);
         /* 建上下文失败时不给组 id；拆上下文与建硬件队列要先建成功一个 */
         pan_wddm_xport_d3d12_queue_begin(xctx, FAKE_RT_CMDQ);
         hctx = 0;
         CHECK(pan_wddm_xport_d3d12.create_context_virtual(xctx, &cc, &hctx) ==
               convert[i].nt);
         CHECK(hctx == 0);
         core.hr = S_OK;
         CHECK(pan_wddm_xport_d3d12.create_context_virtual(xctx, &cc, &hctx) == 0);
         pan_wddm_xport_d3d12_queue_end(xctx);
         core.hr = convert[i].hr;
         CHECK(pan_wddm_xport_d3d12.create_hw_queue(xctx, &chq, hctx, &q) ==
               convert[i].nt);
         CHECK(q == 0);
         CHECK(pan_wddm_xport_d3d12.destroy_context(xctx, hctx) ==
               convert[i].nt);
         core.hr = S_OK;
         fake.hr = S_OK;
      }

      pan_kmod_dev_destroy(dev);
      pan_wddm_xport_d3d12_ctx_free(xctx);
   }

   /* ---- 7. 建硬件队列经设备回调表的两种情形：0022 版没有这一项、0062 表这一项
    *    为 NULL。首参是运行时设备句柄，hHwContext 仍是运行时上下文句柄；原因行
    *    写出版本与"has no"或"has NULL"，每种情形写第一次 ---- */
   {
      static const struct {
         uint32_t version;
         const char *why;
      } fallbacks[] = {
         { PAN_WDDM_D3D12_CORE_CB_0022, "_0022 (version 0x0022) has no "
                                        "pfnCreateHwQueueCb" },
         { PAN_WDDM_D3D12_CORE_CB_0062, "_0062 (version 0x0062) has NULL "
                                        "pfnCreateHwQueueCb" },
      };

      for (unsigned i = 0; i < ARRAY_SIZE(fallbacks); i++) {
         uint64_t q = 0;

         both_reset();
         kt_fill();
         core_fill();
         if (fallbacks[i].version == PAN_WDDM_D3D12_CORE_CB_0062)
            core_cb.pfnCreateHwQueueCb = NULL;
         items_reset();
         xctx = NULL;
         dev = d12_create(fallbacks[i].version, &xctx);
         CHECK(dev && xctx);
         if (!dev || !xctx)
            continue;
         hctx = create_in_section(xctx, FAKE_RT_CMDQ);
         CHECK(hctx != 0);
         both_reset();
         memset(d12_log_counts, 0, sizeof(d12_log_counts));
         capture_begin();
         CHECK(pan_wddm_xport_d3d12.create_hw_queue(xctx, &chq, hctx, &q) == 0);
         capture_end(log, sizeof(log));
         CHECK(fake.create_hwq_calls == 1 &&
               fake.create_hwq_first == FAKE_RT_DEVICE &&
               (uintptr_t)fake.create_hwq_context == FAKE_RT_CONTEXT);
         CHECK(core.create_hwq == 0);
         CHECK(q == FAKE_RT_HWQUEUE);
         CHECK(strstr(log, "uses the runtime device callbacks") != NULL);
         CHECK(strstr(log, fallbacks[i].why) != NULL);
         /* 旧式回落路径建出的队列不属于运行时，仍真拆：走设备回调表，首参是
          * 运行时设备句柄，队列句柄按原值传 */
         CHECK(pan_wddm_xport_d3d12.destroy_hw_queue(xctx, q) == 0);
         CHECK(fake.destroy_hwq_calls == 1 &&
               fake.destroy_hwq_first == FAKE_RT_DEVICE &&
               (uintptr_t)fake.destroy_hwq_queue == FAKE_RT_HWQUEUE);
         CHECK(to_wddm_dev(dev)->hwq_destroy_fail_calls == 0);
         CHECK(pan_wddm_xport_d3d12.destroy_context(xctx, hctx) == 0);
         pan_kmod_dev_destroy(dev);
         pan_wddm_xport_d3d12_ctx_free(xctx);
      }
   }

   /* ---- 8. 硬件队列回调：设备回调表五项齐全时设备仍是未确定，缺一项时按未打开
    *    处理（与回调传输同一判据，由建设备那一步写下结论） ---- */
   both_reset();
   kt_fill();
   core_fill();
   xctx = NULL;
   dev = d12_create(PAN_WDDM_D3D12_CORE_CB_0022, &xctx);
   CHECK(dev && xctx);
   if (dev && xctx) {
      CHECK(pan_wddm_kmod_hw_sch_state(to_wddm_dev(dev)) ==
            PAN_WDDM_HW_SCH_UNDETERMINED);
      pan_kmod_dev_destroy(dev);
      pan_wddm_xport_d3d12_ctx_free(xctx);
   }

   both_reset();
   kt_fill();
   core_fill();
   kt_fake.pfnSubmitSignalSyncObjectsToHwQueueCb = NULL;
   xctx = NULL;
   dev = d12_create(PAN_WDDM_D3D12_CORE_CB_0062, &xctx);
   CHECK(dev && xctx);
   if (dev && xctx) {
      CHECK(pan_wddm_kmod_hw_sch_state(to_wddm_dev(dev)) ==
            PAN_WDDM_HW_SCH_DISABLED);
      pan_kmod_dev_destroy(dev);
      pan_wddm_xport_d3d12_ctx_free(xctx);
   }

   /* ---- 9. 两个 D3D12 设备挂在两个运行时适配器句柄上：LUID 都是 0，地址池
    *    与退路记录用句柄作键，因此各得一份池，两个设备的第一次预留都从第一窗
    *    （[4 GiB, 8 GiB)）起；若仍按 LUID 0 分池，第二个设备会取第二窗 ---- */
   {
      struct pan_kmod_dev *dev2;
      struct pan_kmod_vm *vm1, *vm2;
      void *x2 = NULL;
      const uint64_t va_start = WIN_BASE_FOR_TEST;
      const uint64_t va_size = WIN_SIZE_FOR_TEST;

      both_reset();
      kt_fill();
      core_fill();
      xctx = NULL;
      dev = d12_create(PAN_WDDM_D3D12_CORE_CB_0062, &xctx);
      CHECK(dev && xctx);
      dev2 = pan_wddm_kmod_dev_create_from_d3d12(
         FAKE_RT_ADAPTER_2, FAKE_RT_DEVICE, &kt_fake, NULL, &core_cb,
         PAN_WDDM_D3D12_CORE_CB_0062, &x2, 0, NULL);
      CHECK(dev2 && x2);
      if (dev && xctx && dev2 && x2) {
         vm1 = pan_kmod_vm_create(dev, 0, va_start, va_size);
         CHECK(vm1 != NULL);
         CHECK(fake.reserve_calls == 1 &&
               fake.reserve_base == WIN_BASE_FOR_TEST);
         vm2 = pan_kmod_vm_create(dev2, 0, va_start, va_size);
         CHECK(vm2 != NULL);
         /* 换了运行时适配器句柄：另一份池，仍从第一窗起 */
         CHECK(fake.reserve_calls == 2 &&
               fake.reserve_base == WIN_BASE_FOR_TEST);
         CHECK(pan_wddm_xport_d3d12_rt_adapter_key(xctx) ==
               (uint64_t)(uintptr_t)FAKE_RT_ADAPTER);
         CHECK(pan_wddm_xport_d3d12_rt_adapter_key(x2) ==
               (uint64_t)(uintptr_t)FAKE_RT_ADAPTER_2);
         if (vm1)
            pan_kmod_vm_destroy(vm1);
         if (vm2)
            pan_kmod_vm_destroy(vm2);
      }
      if (dev2)
         pan_kmod_dev_destroy(dev2);
      if (x2)
         pan_wddm_xport_d3d12_ctx_free(x2);
      if (dev)
         pan_kmod_dev_destroy(dev);
      if (xctx)
         pan_wddm_xport_d3d12_ctx_free(xctx);
   }

   /* 10. 传输上下文的释放：NULL 不崩 */
   pan_wddm_xport_d3d12_ctx_free(NULL);

   /* 11. 未映射的 HRESULT 按码值去重：同一个码写第一次，不同的码各写第一次。
    *    判定与 d12_hr_to_nt 写原始码的那两处同源，因此先经它输入几个码，再核对判定 */
   {
      /* E_FAIL（0x80004005）不在本传输的表里，折成 STATUS_UNSUCCESSFUL；
       * 0x887A0005（DXGI_ERROR_DEVICE_REMOVED，开发板日志里出现过）是移除码，
       * 折成 STATUS_DEVICE_REMOVED。两者各写一次原始码 */
      CHECK(d12_hr_to_nt(E_FAIL) == (NTSTATUS)0xC0000001L);
      CHECK(d12_hr_to_nt(E_FAIL) == (NTSTATUS)0xC0000001L);
      CHECK(!d12_hr_code_once(E_FAIL));
      CHECK(d12_hr_to_nt((HRESULT)(ULONG)0x887A0005) == (NTSTATUS)0xC00002B6L);
      CHECK(!d12_hr_code_once((HRESULT)(ULONG)0x887A0005));
      /* 另外三个移除码也是同一个折算与同一张去重表 */
      CHECK(d12_hr_to_nt((HRESULT)(ULONG)0x887A0006) == (NTSTATUS)0xC00002B6L);
      CHECK(!d12_hr_code_once((HRESULT)(ULONG)0x887A0006));
      CHECK(d12_hr_to_nt((HRESULT)(ULONG)0x887A0007) == (NTSTATUS)0xC00002B6L);
      CHECK(!d12_hr_code_once((HRESULT)(ULONG)0x887A0007));
      CHECK(d12_hr_to_nt((HRESULT)(ULONG)0x887A0020) == (NTSTATUS)0xC00002B6L);
      CHECK(!d12_hr_code_once((HRESULT)(ULONG)0x887A0020));
      /* 后一个码不占前一个码的名额 */
      CHECK(!d12_hr_code_once(E_FAIL));
      /* 0x8007000E（E_OUTOFMEMORY，开发板日志里出现过）在表里，折成
       * STATUS_NO_MEMORY，不写原始码 */
      CHECK(d12_hr_to_nt(E_OUTOFMEMORY) == (NTSTATUS)0xC0000017L);
   }

   /* 11b. 两个线程同时折算 12 种没出现过的码：去重表记满 8 项为止，表里的码
    *    互不相同，计数不超过容量 */
   {
      HANDLE t1, t2;

      capture_begin();
      t1 = CreateThread(NULL, 0, hr_race_thread, (LPVOID)(uintptr_t)0, 0, NULL);
      t2 = CreateThread(NULL, 0, hr_race_thread, (LPVOID)(uintptr_t)5, 0, NULL);
      CHECK(t1 && t2);
      if (t1)
         WaitForSingleObject(t1, INFINITE);
      if (t2)
         WaitForSingleObject(t2, INFINITE);
      if (t1)
         CloseHandle(t1);
      if (t2)
         CloseHandle(t2);
      capture_end(log, sizeof(log));
      CHECK(d12_hr_code_count == D12_LOG_HR_CODES);
      for (unsigned i = 0; i < d12_hr_code_count; i++) {
         for (unsigned j = i + 1; j < d12_hr_code_count; j++)
            CHECK(d12_hr_codes[i] != d12_hr_codes[j]);
      }
      /* 表满之后新码每次都判为要写（不登记），已登记的码仍只写第一次 */
      CHECK(d12_hr_code_once((HRESULT)(ULONG)0x80072000));
      CHECK(d12_hr_code_once((HRESULT)(ULONG)0x80072000));
      CHECK(d12_hr_code_count == D12_LOG_HR_CODES);
      CHECK(!d12_hr_code_once((HRESULT)d12_hr_codes[0]));
   }

   /* ---- 12. 区段：两个区段先后各建一个，拆除各用各的；区段不可嵌套；没有区段
    *    时调 end 写一行原因后忽略；两个线程各开区段建 20 个，记录不串 ---- */
   {
      struct pan_kmod_dev *cdev;
      void *cxctx = NULL;

      both_reset();
      kt_fill();
      core_fill();
      items_reset();
      cdev = d12_create(PAN_WDDM_D3D12_CORE_CB_0062, &cxctx);
      CHECK(cdev && cxctx);
      if (cdev && cxctx) {
         uint64_t id1, id2;

         both_reset();
         id1 = create_in_section(cxctx, FAKE_RT_CMDQ);
         CHECK(id1 != 0 && core.first == FAKE_RT_CMDQ);
         id2 = create_in_section(cxctx, FAKE_RT_CMDQ_2);
         CHECK(id2 != 0 && core.first == FAKE_RT_CMDQ_2);

         both_reset();
         CHECK(pan_wddm_xport_d3d12.destroy_context(cxctx, id1) == 0);
         CHECK(core.first == FAKE_RT_CMDQ);
         both_reset();
         CHECK(pan_wddm_xport_d3d12.destroy_context(cxctx, id2) == 0);
         CHECK(core.first == FAKE_RT_CMDQ_2);

         /* 区段不可嵌套：同一线程重入只写一行原因，外层句柄仍生效 */
         both_reset();
         memset(d12_log_counts, 0, sizeof(d12_log_counts));
         capture_begin();
         pan_wddm_xport_d3d12_queue_begin(cxctx, FAKE_RT_CMDQ);
         pan_wddm_xport_d3d12_queue_begin(cxctx, FAKE_RT_CMDQ_2);
         id1 = 0;
         CHECK(pan_wddm_xport_d3d12.create_context_virtual(cxctx, &cc, &id1) == 0);
         capture_end(log, sizeof(log));
         CHECK(core.first == FAKE_RT_CMDQ);
         CHECK(strstr(log, "sections are not nestable") != NULL);
         pan_wddm_xport_d3d12_queue_end(cxctx);
         pan_wddm_xport_d3d12_queue_end(cxctx);
         CHECK(pan_wddm_xport_d3d12.destroy_context(cxctx, id1) == 0);

         /* 没有区段时调 end：写一行原因后忽略，不放锁 */
         memset(d12_log_counts, 0, sizeof(d12_log_counts));
         capture_begin();
         pan_wddm_xport_d3d12_queue_end(cxctx);
         capture_end(log, sizeof(log));
         CHECK(strstr(log, "without a section") != NULL);

         /* 两个线程各开区段建 20 个：每次建上下文收到的首参是各自区段的句柄，
          * 组 id 记下的句柄也不串 */
         {
            struct conc_thread_arg a1, a2;
            struct pan_kmod_dev *tdev;
            void *txctx = NULL;
            struct pan_wddm_xport_d3d12 *td12;
            HANDLE t1, t2;
            unsigned i, n1 = 0, n2 = 0;

            both_reset();
            kt_fill();
            core_fill();
            core_cb.pfnCreateContextVirtualCb = core_create_context_concurrent;
            conc_creates = 0;
            memset(conc_handles, 0, sizeof(conc_handles));
            tdev = d12_create(PAN_WDDM_D3D12_CORE_CB_0062, &txctx);
            CHECK(tdev && txctx);
            if (tdev && txctx) {
               td12 = txctx;
               memset(&a1, 0, sizeof(a1));
               memset(&a2, 0, sizeof(a2));
               a1.xctx = txctx; a1.h_cmdq = FAKE_RT_CMDQ;
               a2.xctx = txctx; a2.h_cmdq = FAKE_RT_CMDQ_2;
               t1 = CreateThread(NULL, 0, conc_thread, &a1, 0, NULL);
               t2 = CreateThread(NULL, 0, conc_thread, &a2, 0, NULL);
               CHECK(t1 && t2);
               if (t1 && t2) {
                  WaitForSingleObject(t1, INFINITE);
                  WaitForSingleObject(t2, INFINITE);
               }
               if (t1) CloseHandle(t1);
               if (t2) CloseHandle(t2);
               CHECK(a1.fails == 0 && a2.fails == 0);
               CHECK(conc_creates == 2 * CONC_CONTEXTS);
               for (i = 0; i < 2 * CONC_CONTEXTS; i++) {
                  if (conc_handles[i] == FAKE_RT_CMDQ) n1++;
                  if (conc_handles[i] == FAKE_RT_CMDQ_2) n2++;
               }
               CHECK(n1 == CONC_CONTEXTS && n2 == CONC_CONTEXTS);
               for (i = 0; i < CONC_CONTEXTS; i++) {
                  CHECK(a1.ids[i] != 0 &&
                        td12->ctx_cmdq_filled[a1.ids[i] - 1] &&
                        td12->ctx_cmdq[a1.ids[i] - 1] == FAKE_RT_CMDQ);
                  CHECK(a2.ids[i] != 0 &&
                        td12->ctx_cmdq_filled[a2.ids[i] - 1] &&
                        td12->ctx_cmdq[a2.ids[i] - 1] == FAKE_RT_CMDQ_2);
               }
               both_reset();
               for (i = 0; i < CONC_CONTEXTS; i++) {
                  CHECK(pan_wddm_xport_d3d12.destroy_context(txctx, a1.ids[i]) == 0);
                  CHECK(pan_wddm_xport_d3d12.destroy_context(txctx, a2.ids[i]) == 0);
               }
               pan_kmod_dev_destroy(tdev);
               pan_wddm_xport_d3d12_ctx_free(txctx);
            }
            core_fill();
         }

         pan_kmod_dev_destroy(cdev);
         pan_wddm_xport_d3d12_ctx_free(cxctx);
      }
   }

   /* ---- 13. 带标记的提交：D3D12 传输表的 submit_command_markers
    *    非空，经它的一次提交到达假的 pfnSubmitCommandCb，尾部与回调传输的同一份
    *    填法相同 ---- */
   {
      struct pan_kmod_dev *mdev;
      void *mxctx = NULL;
      unsigned submit_before;
      static const uint32_t low0[3] = { 1, 2, 3 };
      static const uint32_t low1[1] = { 7 };
      /* 开发板实测的分配句柄与一个设想值（同回调传输的单测） */
      static const uint32_t hist[2] = { 0x40000740u, 0x40000780u };
      struct pan_wddm_batched_marker batches[2] = {
         { .rt_command_list = (void *)(uintptr_t)0x1111, .apiseq_high = 1,
           .apiseq_low_count = 3, .apiseq_low = low0 },
         { .rt_command_list = (void *)(uintptr_t)0x2222, .apiseq_high = 1,
           .apiseq_low_count = 1, .apiseq_low = low1 },
      };
      struct pan_wddm_submit_markers markers = {
         .log_type = PAN_WDDM_MARKER_LOG_BATCHED,
         .render_cb_sequence = 1,
         .batch_count = 2,
         .batches = batches,
         .history_buffer_count = 2,
         .history_buffers = hist,
      };
      struct pan_wddm_queue_stream mstream = {
         .stream_addr = 0x40000000, .queue_index = 0, .stream_size = 24,
      };
      uint64_t id;

      CHECK(pan_wddm_xport_d3d12.submit_command_markers != NULL);
      both_reset();
      kt_fill();
      core_fill();
      items_reset();
      mdev = d12_create(PAN_WDDM_D3D12_CORE_CB_0062, &mxctx);
      CHECK(mdev && mxctx);
      if (mdev && mxctx) {
         id = create_in_section(mxctx, FAKE_RT_CMDQ);
         CHECK(id != 0);
         if (id != 0) {
            submit_before = fake.submit_calls;
            CHECK(pan_wddm_kmod_group_submit_markers(
                     mdev, (uint32_t)id, 1, &mstream, &markers) == 0);
            CHECK(fake.submit_calls == submit_before + 1);
            CHECK(fake.submit_sc.BroadcastContextCount == 1 &&
                  (uintptr_t)fake.submit_sc.BroadcastContext[0] ==
                     FAKE_RT_CONTEXT);
            CHECK(fake.submit_sc.MarkerLogType == D3DDDIMLT_BATCHED);
            CHECK(fake.submit_sc.RenderCBSequence == 1);
            CHECK(fake.submit_sc.BatchedMarkerDataCount == 2);
            CHECK(fake.submit_sc.pBatchedMarkerData ==
                  (const D3DDDI_BATCHEDMARKERDATA *)batches);
            CHECK(fake.submit_sc.NumHistoryBuffers == 2);
            CHECK(fake.submit_sc.HistoryBufferArray ==
                  (D3DKMT_HANDLE *)(void *)hist);
            CHECK(fake.submit_sc.Reserved == 0 &&
                  fake.submit_sc.pReserved == NULL);
         }
         pan_kmod_dev_destroy(mdev);
         pan_wddm_xport_d3d12_ctx_free(mxctx);
      }
   }

   /* ---- 14. 上下文与硬件队列创建失败回滚、销毁计数 ---- */
   {
      struct pan_kmod_dev *sdev;
      void *sxctx = NULL;
      struct pan_wddm_xport_d3d12 *sd12;
      uint64_t id = 0, q = 0;

      both_reset();
      kt_fill();
      core_fill();
      items_reset();
      sdev = d12_create(PAN_WDDM_D3D12_CORE_CB_0062, &sxctx);
      CHECK(sdev && sxctx);
      if (sdev && sxctx) {
         sd12 = sxctx;

         /* 尚未经核心层建过队列：即使核心层回调非空，拆队列仍走设备回调表 */
         both_reset();
         fake.hr = E_INVALIDARG;
         CHECK(pan_wddm_xport_d3d12.destroy_hw_queue(sxctx, 0x1234u) ==
               (NTSTATUS)0xC000000DL);
         CHECK(fake.destroy_hwq_calls == 1 &&
               (uintptr_t)fake.destroy_hwq_queue == 0x1234u);
         CHECK(sd12->hwq_core_create_calls == 0 &&
               sd12->hwq_core_destroy_calls == 0);

         pan_wddm_xport_d3d12_queue_begin(sxctx, FAKE_RT_CMDQ);

         /* 建上下文回调失败：错误码映射，不登记、不拆 */
         both_reset();
         items_reset();
         core.hr = E_OUTOFMEMORY;
         id = 0xdead;
         CHECK(pan_wddm_xport_d3d12.create_context_virtual(sxctx, &cc, &id) ==
               (NTSTATUS)0xC0000017L);
         CHECK(id == 0 && core.create_ctx == 1 && core.destroy_ctx == 0);
         CHECK(pan_wddm_xport_d3dddi_ctx_lookup(sd12->rt, 1) == NULL);

         /* S_OK 却不给 hContext：按失败（0xC0000001），不占槽、不拆 */
         both_reset();
         items_reset();
         core.no_ctx_handle = true;
         id = 0xdead;
         CHECK(pan_wddm_xport_d3d12.create_context_virtual(sxctx, &cc, &id) ==
               (NTSTATUS)0xC0000001L);
         CHECK(id == 0 && core.create_ctx == 1 && core.destroy_ctx == 0);
         CHECK(pan_wddm_xport_d3dddi_ctx_lookup(sd12->rt, 1) == NULL);

         /* 第一次成功拿到组 id 1（失败没有占槽），记录命令队列句柄 */
         both_reset();
         items_reset();
         id = 0;
         CHECK(pan_wddm_xport_d3d12.create_context_virtual(sxctx, &cc, &id) == 0);
         CHECK(id == 1);
         CHECK(sd12->ctx_cmdq_filled[0] && sd12->ctx_cmdq[0] == FAKE_RT_CMDQ);

         /* 建硬件队列回调失败：错误码映射，不产生 out 句柄、不增加建队列计数 */
         both_reset();
         items_reset();
         core.hr = E_FAIL;
         q = 0xdead;
         CHECK(pan_wddm_xport_d3d12.create_hw_queue(sxctx, &chq, id, &q) ==
               (NTSTATUS)0xC0000001L);
         CHECK(q == 0 && core.create_hwq == 1);
         CHECK(sd12->hwq_core_create_calls == 0 &&
               sd12->hwq_core_destroy_calls == 0);

         /* S_OK 却不给队列句柄：按失败（0xC0000001），计数不增加 */
         both_reset();
         items_reset();
         core.no_hwq_handle = true;
         q = 0xdead;
         CHECK(pan_wddm_xport_d3d12.create_hw_queue(sxctx, &chq, id, &q) ==
               (NTSTATUS)0xC0000001L);
         CHECK(q == 0 && core.create_hwq == 1);
         CHECK(sd12->hwq_core_create_calls == 0);

         /* 建硬件队列成功：核心层计数加一；拆两次都直接成功并计数，不调设备回调 */
         both_reset();
         items_reset();
         q = 0;
         CHECK(pan_wddm_xport_d3d12.create_hw_queue(sxctx, &chq, id, &q) == 0);
         CHECK(q == FAKE_RT_HWQUEUE && core.create_hwq == 1);
         CHECK(sd12->hwq_core_create_calls == 1);
         both_reset();
         CHECK(pan_wddm_xport_d3d12.destroy_hw_queue(sxctx, q) == 0);
         CHECK(pan_wddm_xport_d3d12.destroy_hw_queue(sxctx, q) == 0);
         CHECK(fake.destroy_hwq_calls == 0 &&
               sd12->hwq_core_destroy_calls == 2);

         /* 拆上下文回调失败：映射错误码，仍先注销；再拆同 id 被拒且不再调回调 */
         both_reset();
         core.hr = E_ACCESSDENIED;
         CHECK(pan_wddm_xport_d3d12.destroy_context(sxctx, id) ==
               (NTSTATUS)0xC0000022L);
         CHECK(core.destroy_ctx == 1);
         CHECK(pan_wddm_xport_d3dddi_ctx_lookup(sd12->rt, 1) == NULL);
         CHECK(!sd12->ctx_cmdq_filled[0]);
         CHECK(pan_wddm_xport_d3d12.destroy_context(sxctx, id) ==
               (NTSTATUS)0xC000000DL);
         CHECK(core.destroy_ctx == 1);

         pan_wddm_xport_d3d12_queue_end(sxctx);
         pan_kmod_dev_destroy(sdev);
         pan_wddm_xport_d3d12_ctx_free(sxctx);
      }
   }

   /* xctx 为 NULL：两个函数什么都不做 */
   pan_wddm_xport_d3d12_queue_begin(NULL, FAKE_RT_CMDQ);
   pan_wddm_xport_d3d12_queue_end(NULL);

   printf("pan_wddm_xport_d3d12_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
