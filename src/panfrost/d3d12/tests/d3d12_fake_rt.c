/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 模拟的 D3D12 运行时的实现（接口见 d3d12_fake_rt.h；模块文档
 * rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * pfnQueryAdapterInfoCb 按用例预设的应答填写输出缓冲并返回预设的值，每次调用
 * 记一条；设备回调（D3DDDI_DEVICECALLBACKS 的分配与释放、0062 版核心层回调的
 * pfnSetErrorCb、pfnAllocateCb 与 pfnDeallocateCb）同样每次调用记一条，有返回值的
 * 返回预设的 dev_hr 或核心层各自的预设值。核心层两个分配回调另按结构把关键字段
 * 与交回的分配句柄记进 allocs，供建堆与拆堆的用例核对；pfnAllocateCb 还照内核
 * 驱动建分配的规则核对每条分配的私有数据，不合格回 E_INVALIDARG。命令列表的两个回调
 * （pfnSetCommandListDDITableCb 选表与 pfnSetCommandListErrorCb 错误回报）按结构
 * 记进 cmdlists：运行时命令列表句柄与表句柄按原值记，错误码记 hr。驱动传给回调
 * 的首参是运行时句柄，这里把 rt 自己借放给该句柄，回调经它取回预设（与真实 UMD
 * 把运行时句柄交给回调的写法一致，不用全局状态）。应答内容一律先拷进 rt，回调里
 * 只做内存拷贝，不改预设。
 *
 * 设备回调的记录与适配器回调共用 recs；dev_calls 只数设备回调，用于核对建设备
 * 期间没有调用运行时回调。
 */
// 文档：D12-TEST-UNIT

#include "d3d12_fake_rt.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_device.h"

/* ---- 设备回调 -------------------------------------------------------------- */

/* 记一条设备回调：调用方已持有 rt->lock。有返回值的记返回值，无返回值的记收到的 HRESULT。 */
static void
fake_rt_record_device_cb_locked(struct d3d12_fake_rt *rt, const char *name,
                                HRESULT hr)
{
   rt->dev_calls++;
   if (rt->n_recs < (int)(sizeof(rt->recs) / sizeof(rt->recs[0]))) {
      struct d3d12_fake_rt_record *rec = &rt->recs[rt->n_recs++];

      rec->name = name;
      rec->hr = hr;
      rec->size = 0;
   }
}

/* 记一条设备回调的线程安全入口：在短暂加锁后转调内部版本。 */
static void
fake_rt_record_device_cb(struct d3d12_fake_rt *rt, const char *name,
                         HRESULT hr)
{
   AcquireSRWLockExclusive(&rt->lock);
   fake_rt_record_device_cb_locked(rt, name, hr);
   ReleaseSRWLockExclusive(&rt->lock);
}

static HRESULT APIENTRY
fake_rt_allocate_cb(HANDLE hDevice, D3DDDICB_ALLOCATE *pAllocate)
{
   struct d3d12_fake_rt *rt = (struct d3d12_fake_rt *)hDevice;

   (void)pAllocate;
   fake_rt_record_device_cb(rt, "pfnAllocateCb", rt->dev_hr);
   return rt->dev_hr;
}

static HRESULT APIENTRY
fake_rt_deallocate_cb(HANDLE hDevice, CONST D3DDDICB_DEALLOCATE *pDeallocate)
{
   struct d3d12_fake_rt *rt = (struct d3d12_fake_rt *)hDevice;

   (void)pDeallocate;
   fake_rt_record_device_cb(rt, "pfnDeallocateCb", rt->dev_hr);
   return rt->dev_hr;
}

static VOID APIENTRY CALLBACK
fake_rt_set_error_cb(D3D10DDI_HRTDEVICE hRTDevice, HRESULT hr)
{
   struct d3d12_fake_rt *rt = (struct d3d12_fake_rt *)hRTDevice.handle;

   if (rt->n_errors < D3D12_FAKE_RT_ERRORS)
      rt->errors[rt->n_errors] = hr;
   rt->n_errors++;
   fake_rt_record_device_cb(rt, "pfnSetErrorCb", hr);
}

/* ---- 命令列表的两个回调 ----------------------------------------------------- */

/* 运行时句柄按原值记录，rt 从回调的运行时命令列表句柄取回：用例借放 rt 自己
 * （与 hRTDevice 的同一写法）。 */
static VOID APIENTRY CALLBACK
fake_rt_set_command_list_ddi_table_cb(D3D12DDI_HRTCOMMANDLIST hRTCommandList,
                                      D3D12DDI_HRTTABLE hRTTable)
{
   struct d3d12_fake_rt *rt = (struct d3d12_fake_rt *)hRTCommandList.handle;

   if (rt == NULL)
      return;
   if (rt->n_cmdlists < D3D12_FAKE_RT_CMDLIST_CBS) {
      struct d3d12_fake_rt_cmdlist_cb *rec = &rt->cmdlists[rt->n_cmdlists];

      memset(rec, 0, sizeof(*rec));
      rec->command_list = hRTCommandList.handle;
      rec->table = hRTTable.handle;
      rec->hr = S_OK;
   }
   rt->n_cmdlists++;
   fake_rt_record_device_cb(rt, "pfnSetCommandListDDITableCb", S_OK);
}

static VOID APIENTRY CALLBACK
fake_rt_set_command_list_error_cb(D3D12DDI_HRTCOMMANDLIST hRTCommandList,
                                  HRESULT hr)
{
   struct d3d12_fake_rt *rt = (struct d3d12_fake_rt *)hRTCommandList.handle;

   if (rt == NULL)
      return;
   if (rt->n_cmdlists < D3D12_FAKE_RT_CMDLIST_CBS) {
      struct d3d12_fake_rt_cmdlist_cb *rec = &rt->cmdlists[rt->n_cmdlists];

      memset(rec, 0, sizeof(*rec));
      rec->command_list = hRTCommandList.handle;
      rec->table = NULL;
      rec->hr = hr;
   }
   rt->n_cmdlists++;
   fake_rt_record_device_cb(rt, "pfnSetCommandListErrorCb", hr);
}

/* ---- 核心层分配回调 --------------------------------------------------------- */

/* 运行时交回的句柄取值：分配句柄按开发板实测的 D3DKMT 句柄形状取
 * 0x40000740（D3D 用户态驱动打出的 hAllocation=0x40000740，见
 * rk3588gpu-win/docs/umd-common/kmod-win/device-memory/README.md）；资源句柄由运行时另给，取
 * 相邻的值。多条分配按调用次序递增，同一个进程里第二次建堆因此拿到下一个句柄，
 * 用例可据此区分两个堆；reset_records 把它拨回第一个值，只建一个对象的用例仍
 * 拿到开发板实测的形状。 */
#define FAKE_RT_HALLOCATION 0x40000740u
#define FAKE_RT_HKM_RESOURCE 0x40000741u

/* 记一条核心层分配记录；上限之外的调用只把条数加一。 */
static struct d3d12_fake_rt_allocation *
fake_rt_record_allocation(struct d3d12_fake_rt *rt, const char *name, HRESULT hr)
{
   struct d3d12_fake_rt_allocation *rec = NULL;

   if (rt->n_allocs < D3D12_FAKE_RT_ALLOCATIONS) {
      rec = &rt->allocs[rt->n_allocs];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
      rec->hr = hr;
   }
   rt->n_allocs++;
   return rec;
}

/* 内核驱动的分配粒度：Size 按它取整，Alignment 不为 0 时不得小于它（主仓库
 * driver/alloc.c 的 RKG_ALLOC_PAGE）。 */
#define FAKE_RT_ALLOC_PAGE 4096u

/* 一条分配的私有数据照内核驱动 RkgAllocParsePriv 的规则核对，次序与原因短语
 * 都与它相同。合格回 NULL，不合格回原因。真实系统里运行时把这份私有数据原样
 * 交给内核驱动，内核驱动拒绝时回调回 E_INVALIDARG；假运行时把核对放在回调里，
 * 私有数据放错位置或填错字段的调用在电脑上就失败。 */
static const char *
fake_rt_alloc_priv_reject(const D3D12DDI_ALLOCATION_INFO_0022 *info)
{
   RKG_ALLOC_PRIV base;
   RKG_ALLOC_PRIV2 priv;

   if (info->pPrivateDriverData == NULL ||
       info->PrivateDriverDataSize < sizeof(RKG_ALLOC_PRIV))
      return "no RKG_ALLOC_PRIV private data";
   memcpy(&base, info->pPrivateDriverData, sizeof(base));
   if (base.Magic != RKG_ALLOC_PRIV_MAGIC)
      return "bad magic";
   if (base.Version == RKG_ALLOC_PRIV_VERSION)
      return "version 1 carries no size (use RKG_ALLOC_PRIV2, shared header "
             "section 13)";
   if (base.Version != RKG_ALLOC_PRIV_VERSION_2 ||
       info->PrivateDriverDataSize < sizeof(RKG_ALLOC_PRIV2))
      return "unknown version or short version-2 data";
   memcpy(&priv, info->pPrivateDriverData, sizeof(priv));
   if (priv.Size == 0 || priv.Size > ~(uint64_t)0 - (FAKE_RT_ALLOC_PAGE - 1))
      return "size 0 or too large";
   if (priv.Alignment != 0 &&
       (priv.Alignment < FAKE_RT_ALLOC_PAGE ||
        (priv.Alignment & (priv.Alignment - 1)) != 0))
      return "alignment not 0 or a power of two >= 4 KiB";
   if (priv.Reserved != 0)
      return "reserved field not 0";
   return NULL;
}

/* 整次建分配照内核驱动 RkgDxgkCreateAllocation 的规则核对：分配信息数组不得
 * 为空，每条分配的私有数据逐条核对，第一条不合格的就停。合格回 NULL；不合格回
 * 原因并写出是第几条。 */
static const char *
fake_rt_allocate_reject(const D3D12DDICB_ALLOCATE_0022 *allocate, UINT *index)
{
   UINT i;

   *index = 0;
   if (allocate->NumAllocations != 0 && allocate->pAllocationInfo == NULL)
      return "NumAllocations is not 0 but pAllocationInfo is NULL";
   for (i = 0; i < allocate->NumAllocations; i++) {
      const char *why = fake_rt_alloc_priv_reject(&allocate->pAllocationInfo[i]);

      if (why != NULL) {
         *index = i;
         return why;
      }
   }
   return NULL;
}

/* 核心层 pfnAllocateCb：预设值为失败时原样返回；预设值为成功时先照内核驱动的
 * 规则核对参数，不合格回 E_INVALIDARG。成功时按运行时的做法回填 hKMResource 与
 * 每条分配信息的句柄，失败时不写输出。 */
static HRESULT APIENTRY
fake_rt_core_allocate_cb(D3D12DDI_HRTDEVICE hRTDevice,
                         D3D12DDICB_ALLOCATE_0022 *pAllocate)
{
   struct d3d12_fake_rt *rt = (struct d3d12_fake_rt *)hRTDevice.handle;
   struct d3d12_fake_rt_allocation *rec;
   HRESULT hr = rt->um_alloc_hr;
   const char *why = NULL;
   UINT why_index = 0;
   UINT i;

   if (pAllocate != NULL && SUCCEEDED(hr)) {
      why = fake_rt_allocate_reject(pAllocate, &why_index);
      if (why != NULL)
         hr = E_INVALIDARG;
   }

   rec = fake_rt_record_allocation(rt, "pfnAllocateCb", hr);
   fake_rt_record_device_cb(rt, "pfnAllocateCb", hr);

   if (pAllocate == NULL)
      return hr;

   if (rec != NULL) {
      rec->resource = pAllocate->hResource;
      rec->num_allocations = pAllocate->NumAllocations;
      rec->private_size = pAllocate->PrivateDriverDataSize;
      rec->reject_reason = why;
      rec->reject_index = why_index;
      if (pAllocate->NumAllocations > 0 && pAllocate->pAllocationInfo != NULL) {
         const D3D12DDI_ALLOCATION_INFO_0022 *info =
            &pAllocate->pAllocationInfo[0];

         rec->info_private_size = info->PrivateDriverDataSize;
         if (info->pPrivateDriverData != NULL &&
             info->PrivateDriverDataSize >= sizeof(RKG_ALLOC_PRIV2)) {
            RKG_ALLOC_PRIV2 priv;

            memcpy(&priv, info->pPrivateDriverData, sizeof(priv));
            rec->info_size = priv.Size;
            rec->info_priv_flags = priv.Base.Flags;
         }
      }
   }

   if (FAILED(hr))
      return hr;

   pAllocate->hKMResource = FAKE_RT_HKM_RESOURCE;
   for (i = 0; i < pAllocate->NumAllocations; i++) {
      if (pAllocate->pAllocationInfo == NULL)
         break;
      if (rt->increment_allocations)
         pAllocate->pAllocationInfo[i].hAllocation = rt->next_allocation++;
      else
         pAllocate->pAllocationInfo[i].hAllocation = FAKE_RT_HALLOCATION;
      pAllocate->pAllocationInfo[i].pSystemMem = NULL;
      pAllocate->pAllocationInfo[i].VidPnSourceId = 0;
      pAllocate->pAllocationInfo[i].Flags = 0;
      pAllocate->pAllocationInfo[i].GpuVirtualAddress = 0;
      pAllocate->pAllocationInfo[i].Priority = 0;
   }

   if (rec != NULL && pAllocate->NumAllocations > 0 &&
       pAllocate->pAllocationInfo != NULL) {
      rec->allocation = pAllocate->pAllocationInfo[0].hAllocation;
      rec->info_flags = pAllocate->pAllocationInfo[0].Flags;
      rec->priority = pAllocate->pAllocationInfo[0].Priority;
   }
   return hr;
}

/* 核心层 pfnDeallocateCb：返回预设值，记录被释放的资源句柄、分配句柄与旗标。照
 * 开发板上运行时的口径核一条规则：给了资源句柄就不能再给分配表
 * （D3DKMT_DESTROYALLOCATION2 的规则），两项都给时回 E_INVALIDARG 并记下原因。 */
static HRESULT APIENTRY
fake_rt_core_deallocate_cb(D3D12DDI_HRTDEVICE hRTDevice,
                           const D3D12DDICB_DEALLOCATE_0022 *pDeallocate)
{
   struct d3d12_fake_rt *rt = (struct d3d12_fake_rt *)hRTDevice.handle;
   struct d3d12_fake_rt_allocation *rec;
   HRESULT hr = rt->um_deallocate_hr;
   const char *why = NULL;

   if (pDeallocate != NULL && pDeallocate->hResource != NULL &&
       (pDeallocate->NumAllocations != 0 || pDeallocate->HandleList != NULL)) {
      why = "hResource is set together with an allocation list";
      hr = E_INVALIDARG;
   }

   rec = fake_rt_record_allocation(rt, "pfnDeallocateCb", hr);
   fake_rt_record_device_cb(rt, "pfnDeallocateCb", hr);

   if (pDeallocate == NULL || rec == NULL)
      return hr;

   rec->reject_reason = why;
   rec->resource = pDeallocate->hResource;
   rec->num_allocations = pDeallocate->NumAllocations;
   rec->deallocate_flags = pDeallocate->Flags;
   if (pDeallocate->NumAllocations > 0 && pDeallocate->HandleList != NULL)
      rec->allocation = pDeallocate->HandleList[0];
   return hr;
}

/* ---- 核心层驻留与逐出回调 ----------------------------------------------------- */

/* 记一条驻留或逐出记录；上限之外的调用只把条数加一。 */
static struct d3d12_fake_rt_residency *
fake_rt_record_residency(struct d3d12_fake_rt *rt, const char *name, HRESULT hr)
{
   struct d3d12_fake_rt_residency *rec = NULL;

   if (rt->n_residency < D3D12_FAKE_RT_RESIDENCY_CALLS) {
      UINT i;

      rec = &rt->residency[rt->n_residency];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
      rec->hr = hr;
      for (i = 0; i < D3D12_FAKE_RT_RESIDENT_ALLOCATIONS; i++)
         rec->allocations[i] = 0;
   }
   rt->n_residency++;
   return rec;
}

/* 核心层 pfnMakeResidentCb：返回预设值；成功或 E_PENDING 时把预设的分页栅栏值
 * 写进驱动传入的结构，与运行时的做法一致，失败时不写。记录分页队列、分配句柄
 * 数组与旗标。 */
static HRESULT APIENTRY
fake_rt_core_make_resident_cb(D3D12DDI_HRTDEVICE hRTDevice,
                              D3D12DDI_HRTPAGINGQUEUE hRTPagingQueue,
                              D3DDDI_MAKERESIDENT *pMakeResident)
{
   struct d3d12_fake_rt *rt = (struct d3d12_fake_rt *)hRTDevice.handle;
   struct d3d12_fake_rt_residency *rec;
   HRESULT hr = rt->um_make_resident_hr;
   UINT i;

   rec = fake_rt_record_residency(rt, "pfnMakeResidentCb", hr);
   fake_rt_record_device_cb(rt, "pfnMakeResidentCb", hr);

   if (pMakeResident == NULL)
      return hr;

   if (rec != NULL) {
      rec->paging_queue = hRTPagingQueue.handle;
      rec->num_allocations = pMakeResident->NumAllocations;
      for (i = 0; i < pMakeResident->NumAllocations &&
                  i < D3D12_FAKE_RT_RESIDENT_ALLOCATIONS; i++) {
         if (pMakeResident->AllocationList != NULL)
            rec->allocations[i] = pMakeResident->AllocationList[i];
      }
      rec->flags = pMakeResident->Flags.Value;
      rec->h_paging_queue = pMakeResident->hPagingQueue;
      rec->priority_list_null = pMakeResident->PriorityList == NULL;
      rec->num_bytes_to_trim = rt->um_num_bytes_to_trim;
   }

   pMakeResident->NumBytesToTrim = rt->um_num_bytes_to_trim;
   if (hr == E_PENDING || SUCCEEDED(hr))
      pMakeResident->PagingFenceValue = rt->um_paging_fence_value;
   if (rec != NULL)
      rec->paging_fence_value = pMakeResident->PagingFenceValue;
   return hr;
}

/* 核心层 pfnEvictCb：返回预设值，记录分配句柄数组与旗标，写出预设的
 * NumBytesToTrim。 */
static HRESULT APIENTRY
fake_rt_core_evict_cb(D3D12DDI_HRTDEVICE hRTDevice,
                      const D3DDDICB_EVICT *pEvict)
{
   struct d3d12_fake_rt *rt = (struct d3d12_fake_rt *)hRTDevice.handle;
   struct d3d12_fake_rt_residency *rec;
   HRESULT hr = rt->um_evict_hr;
   UINT i;

   rec = fake_rt_record_residency(rt, "pfnEvictCb", hr);
   fake_rt_record_device_cb(rt, "pfnEvictCb", hr);

   if (pEvict == NULL || rec == NULL)
      return hr;

   rec->num_allocations = pEvict->NumAllocations;
   for (i = 0; i < pEvict->NumAllocations &&
               i < D3D12_FAKE_RT_RESIDENT_ALLOCATIONS; i++) {
      if (pEvict->AllocationList != NULL)
         rec->allocations[i] = pEvict->AllocationList[i];
   }
   rec->flags = pEvict->Flags.Value;
   rec->num_bytes_to_trim = rt->um_num_bytes_to_trim;
   return hr;
}

/* ---- 内核回调表的分页队列与驻留三项 ------------------------------------------- */

/* 记一条内核回调表的调用；上限之外的调用只把条数加一。 */
static struct d3d12_fake_rt_kt_call *
fake_rt_record_kt(struct d3d12_fake_rt *rt, const char *name, HRESULT hr)
{
   struct d3d12_fake_rt_kt_call *rec = NULL;

   if (rt->n_kt_calls < D3D12_FAKE_RT_KT_CALLS) {
      rec = &rt->kt_calls[rt->n_kt_calls];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
      rec->hr = hr;
   }
   rt->n_kt_calls++;
   return rec;
}

/* 内核回调 pfnCreatePagingQueueCb：返回预设值；成功时交回两个哨兵句柄与空的
 * 监视栅栏地址（驱动不等分页），记录优先级。 */
static HRESULT APIENTRY
fake_rt_kt_create_paging_queue_cb(HANDLE hDevice,
                                  D3DDDICB_CREATEPAGINGQUEUE *pCreate)
{
   struct d3d12_fake_rt *rt = (struct d3d12_fake_rt *)hDevice;
   struct d3d12_fake_rt_kt_call *rec;
   HRESULT hr = rt->kt_paging_queue_hr;

   rec = fake_rt_record_kt(rt, "pfnCreatePagingQueueCb", hr);
   if (pCreate == NULL)
      return hr;
   if (rec != NULL)
      rec->priority = (UINT)pCreate->Priority;
   pCreate->hPagingQueue = 0;
   pCreate->hSyncObject = 0;
   pCreate->FenceValueCPUVirtualAddress = NULL;
   if (FAILED(hr))
      return hr;
   pCreate->hPagingQueue = D3D12_FAKE_RT_PAGING_QUEUE;
   pCreate->hSyncObject = D3D12_FAKE_RT_PAGING_QUEUE_SYNC;
   if (rec != NULL)
      rec->paging_queue = pCreate->hPagingQueue;
   return hr;
}

/* 内核回调 pfnDestroyPagingQueueCb：返回预设值，记录收到的分页队列句柄。 */
static HRESULT APIENTRY
fake_rt_kt_destroy_paging_queue_cb(HANDLE hDevice,
                                   const D3DDDI_DESTROYPAGINGQUEUE *pDestroy)
{
   struct d3d12_fake_rt *rt = (struct d3d12_fake_rt *)hDevice;
   struct d3d12_fake_rt_kt_call *rec;

   rec = fake_rt_record_kt(rt, "pfnDestroyPagingQueueCb", S_OK);
   if (pDestroy != NULL && rec != NULL)
      rec->paging_queue = pDestroy->hPagingQueue;
   return S_OK;
}

/* 内核回调 pfnMakeResidentCb：返回预设值，记录分页队列、分配句柄数组与旗标；
 * 成功或 E_PENDING 时把预设的分页栅栏值写进结构。 */
static HRESULT APIENTRY
fake_rt_kt_make_resident_cb(HANDLE hDevice, D3DDDI_MAKERESIDENT *pMakeResident)
{
   struct d3d12_fake_rt *rt = (struct d3d12_fake_rt *)hDevice;
   struct d3d12_fake_rt_kt_call *rec;
   HRESULT hr = rt->kt_make_resident_hr;
   UINT i;

   rec = fake_rt_record_kt(rt, "pfnMakeResidentCb", hr);
   if (pMakeResident == NULL)
      return hr;
   if (rec != NULL) {
      rec->paging_queue = pMakeResident->hPagingQueue;
      rec->num_allocations = pMakeResident->NumAllocations;
      rec->flags = pMakeResident->Flags.Value;
      for (i = 0; i < pMakeResident->NumAllocations &&
                  i < D3D12_FAKE_RT_KT_ALLOCATIONS; i++) {
         if (pMakeResident->AllocationList != NULL)
            rec->allocations[i] = pMakeResident->AllocationList[i];
      }
   }
   if (hr == E_PENDING || SUCCEEDED(hr))
      pMakeResident->PagingFenceValue = rt->um_paging_fence_value;
   return hr;
}

/* 核心层 pfnOfferAllocationsCb：返回预设值，记录分配句柄数组与优先级。让出没有
 * 分页队列与输出。 */
static HRESULT APIENTRY
fake_rt_core_offer_cb(D3D12DDI_HRTDEVICE hRTDevice,
                      const D3D12DDICB_OFFERALLOCATIONS *pOffer)
{
   struct d3d12_fake_rt *rt = (struct d3d12_fake_rt *)hRTDevice.handle;
   struct d3d12_fake_rt_residency *rec;
   HRESULT hr = rt->um_offer_hr;
   UINT i;

   rec = fake_rt_record_residency(rt, "pfnOfferAllocationsCb", hr);
   fake_rt_record_device_cb(rt, "pfnOfferAllocationsCb", hr);

   if (pOffer == NULL || rec == NULL)
      return hr;

   rec->num_allocations = pOffer->NumAllocations;
   for (i = 0; i < pOffer->NumAllocations &&
               i < D3D12_FAKE_RT_RESIDENT_ALLOCATIONS; i++) {
      if (pOffer->HandleList != NULL)
         rec->allocations[i] = pOffer->HandleList[i];
   }
   rec->priority = (UINT)pOffer->Priority;
   return hr;
}

/* 核心层 pfnReclaimAllocations2Cb：返回预设值。成功或 E_PENDING 时按预设数组写
 * 每个分配的丢弃结果与分页栅栏值，失败时不写；记录分页队列、分配句柄数组与
 * pDiscarded 是否为空。 */
static HRESULT APIENTRY
fake_rt_core_reclaim_cb(D3D12DDI_HRTDEVICE hRTDevice,
                        D3D12DDI_HRTPAGINGQUEUE hRTPagingQueue,
                        D3D12DDICB_RECLAIMALLOCATIONS2 *pReclaim)
{
   struct d3d12_fake_rt *rt = (struct d3d12_fake_rt *)hRTDevice.handle;
   struct d3d12_fake_rt_residency *rec;
   HRESULT hr = rt->um_reclaim_hr;
   UINT i;

   rec = fake_rt_record_residency(rt, "pfnReclaimAllocations2Cb", hr);
   fake_rt_record_device_cb(rt, "pfnReclaimAllocations2Cb", hr);

   if (pReclaim == NULL)
      return hr;

   if (rec != NULL) {
      rec->paging_queue = hRTPagingQueue.handle;
      rec->num_allocations = pReclaim->NumAllocations;
      rec->discarded_null = pReclaim->pDiscarded == NULL;
      for (i = 0; i < pReclaim->NumAllocations &&
                  i < D3D12_FAKE_RT_RESIDENT_ALLOCATIONS; i++) {
         if (pReclaim->HandleList != NULL)
            rec->allocations[i] = pReclaim->HandleList[i];
      }
   }

   if (hr == E_PENDING || SUCCEEDED(hr)) {
      for (i = 0; i < pReclaim->NumAllocations &&
                  i < D3D12_FAKE_RT_RESIDENT_ALLOCATIONS; i++) {
         if (pReclaim->pDiscarded != NULL)
            pReclaim->pDiscarded[i] = rt->um_reclaim_discarded[i];
      }
      pReclaim->PagingFenceValue = rt->um_reclaim_fence_value;
   }
   if (rec != NULL)
      rec->paging_fence_value = pReclaim->PagingFenceValue;
   return hr;
}

/* ---- 着色器缓存的回调 -------------------------------------------------------- */

static int
fake_rt_cache_ensure_entries_locked(struct d3d12_fake_rt *rt, unsigned min_cap)
{
   struct d3d12_fake_rt_cache_entry *grown;
   unsigned new_cap;

   if (rt->cache_entries_cap >= min_cap)
      return 1;
   new_cap = rt->cache_entries_cap ? rt->cache_entries_cap * 2u
                                   : D3D12_FAKE_RT_CACHE_ENTRIES;
   while (new_cap < min_cap)
      new_cap *= 2u;
   grown = (struct d3d12_fake_rt_cache_entry *)realloc(
      rt->cache_entries, (size_t)new_cap * sizeof(*grown));
   if (!grown)
      return 0;
   memset(grown + rt->cache_entries_cap, 0,
          (size_t)(new_cap - rt->cache_entries_cap) * sizeof(*grown));
   rt->cache_entries = grown;
   rt->cache_entries_cap = new_cap;
   return 1;
}

static int
fake_rt_cache_ensure_calls_locked(struct d3d12_fake_rt *rt, int min_cap)
{
   struct d3d12_fake_rt_cache_call *grown;
   int new_cap;

   if (rt->cache_calls_cap >= min_cap)
      return 1;
   new_cap = rt->cache_calls_cap ? rt->cache_calls_cap * 2
                                 : D3D12_FAKE_RT_CACHE_CALLS;
   while (new_cap < min_cap)
      new_cap *= 2;
   grown = (struct d3d12_fake_rt_cache_call *)realloc(
      rt->cache_calls, (size_t)new_cap * sizeof(*grown));
   if (!grown)
      return 0;
   memset(grown + rt->cache_calls_cap, 0,
          (size_t)(new_cap - rt->cache_calls_cap) * sizeof(*grown));
   rt->cache_calls = grown;
   rt->cache_calls_cap = new_cap;
   return 1;
}

/* 一条缓存回调记录（调用方已持有 rt->lock）；slot 记命中的存储项下标，未命中记 -1。 */
static struct d3d12_fake_rt_cache_call *
fake_rt_cache_record_locked(struct d3d12_fake_rt *rt, const char *name)
{
   struct d3d12_fake_rt_cache_call *rec = NULL;

   if (fake_rt_cache_ensure_calls_locked(rt, rt->n_cache_calls + 1)) {
      rec = &rt->cache_calls[rt->n_cache_calls];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
      rec->slot = -1;
      rec->found = 0;
   }
   rt->n_cache_calls++;
   return rec;
}

/* 按键的字节查找存储项（调用方已持有 rt->lock）：键长与字节都相同才算命中。 */
static int
fake_rt_cache_find_locked(const struct d3d12_fake_rt *rt, const void *pKey,
                          SIZE_T key_len)
{
   const unsigned char *key = (const unsigned char *)pKey;
   unsigned i;

   if (key == NULL || key_len == 0 || rt->cache_entries == NULL)
      return -1;
   for (i = 0; i < rt->cache_entries_cap; i++) {
      const struct d3d12_fake_rt_cache_entry *entry = &rt->cache_entries[i];

      if (!entry->used || entry->key_len != key_len)
         continue;
      if (memcmp(entry->key, key, (size_t)key_len) == 0)
         return (int)i;
   }
   return -1;
}

/* 记一条回调记录并同时记进设备回调的通用记录（调用方已持有 rt->lock）。 */
static void
fake_rt_cache_record_call_locked(struct d3d12_fake_rt *rt,
                                 struct d3d12_fake_rt_cache_call *rec,
                                 const char *name, HRESULT hr,
                                 const D3D12DDI_SHADERCACHE_HASH *hash,
                                 const void *pKey, SIZE_T key_len)
{
   if (rec != NULL) {
      rec->hr = hr;
      if (hash != NULL)
         rec->hash = *hash;
      rec->key_len = key_len;
      if (pKey != NULL && key_len > 0 && key_len <= D3D12_FAKE_RT_CACHE_KEY_BYTES)
         memcpy(rec->key, pKey, (size_t)key_len);
   }
   (void)pKey;
   fake_rt_record_device_cb_locked(rt, name, hr);
}

static HRESULT APIENTRY
fake_rt_cache_get_cb(D3D12DDI_HRTDEVICE hRTDevice,
                     D3D12DDI_HRTPIPELINESTATE hRTPSO,
                     const D3D12DDI_SHADERCACHE_HASH *pPrecomputedHash,
                     const void *pKey, SIZE_T KeyLen, void *pValue,
                     SIZE_T *pValueLen)
{
   struct d3d12_fake_rt *rt = (struct d3d12_fake_rt *)hRTDevice.handle;
   struct d3d12_fake_rt_cache_call *rec;
   const struct d3d12_fake_rt_cache_entry *entry;
   SIZE_T capacity;
   SIZE_T copy;
   SIZE_T out_len;
   int slot;

   AcquireSRWLockExclusive(&rt->lock);
   rec = fake_rt_cache_record_locked(rt, "pfnShaderCacheGetValueCb");
   if (rec != NULL) {
      rec->rt_object = hRTPSO.handle;
      rec->capacity = pValueLen != NULL ? *pValueLen : 0;
      rec->probe_only = pValue == NULL;
   }
   if (rt->cache_get_hr != S_OK) {
      HRESULT ret = rt->cache_get_hr;

      fake_rt_cache_record_call_locked(rt, rec, "pfnShaderCacheGetValueCb",
                                       ret, pPrecomputedHash, pKey, KeyLen);
      ReleaseSRWLockExclusive(&rt->lock);
      return ret;
   }
   if (pKey == NULL || pValueLen == NULL) {
      fake_rt_cache_record_call_locked(rt, rec, "pfnShaderCacheGetValueCb",
                                       E_INVALIDARG, pPrecomputedHash, pKey,
                                       KeyLen);
      ReleaseSRWLockExclusive(&rt->lock);
      return E_INVALIDARG;
   }

   slot = fake_rt_cache_find_locked(rt, pKey, KeyLen);
   if (rec != NULL) {
      rec->slot = slot;
      rec->found = slot >= 0;
   }
   if (slot < 0) {
      /* 没有这个键：运行时的回答是 DXGI_ERROR_NOT_FOUND（开发板实测
       * 0x887A0002），长度不动。 */
      fake_rt_cache_record_call_locked(rt, rec, "pfnShaderCacheGetValueCb",
                                       DXGI_ERROR_NOT_FOUND, pPrecomputedHash,
                                       pKey, KeyLen);
      ReleaseSRWLockExclusive(&rt->lock);
      return DXGI_ERROR_NOT_FOUND;
   }

   entry = &rt->cache_entries[slot];
   if (pValue == NULL) {
      *pValueLen = entry->value_len;
      fake_rt_cache_record_call_locked(rt, rec, "pfnShaderCacheGetValueCb",
                                       S_OK, pPrecomputedHash, pKey, KeyLen);
      ReleaseSRWLockExclusive(&rt->lock);
      return S_OK;
   }
   if (rt->cache_get_fetch_hr != S_OK) {
      HRESULT ret = rt->cache_get_fetch_hr;

      fake_rt_cache_record_call_locked(rt, rec, "pfnShaderCacheGetValueCb",
                                       ret, pPrecomputedHash, pKey, KeyLen);
      ReleaseSRWLockExclusive(&rt->lock);
      return ret;
   }

   /* 第二次调用：容量是入参 *pValueLen，复制不超过容量的字节；报出的长度加上
    * 预设的偏移（模拟两次之间大小变了）。 */
   capacity = *pValueLen;
   copy = entry->value_len < capacity ? entry->value_len : capacity;
   memcpy(pValue, entry->value, (size_t)copy);
   {
      int64_t changed =
         (int64_t)entry->value_len + (int64_t)rt->cache_len_shift;

      out_len = changed > 0 ? (SIZE_T)changed : 0;
   }
   *pValueLen = out_len;
   if (rec != NULL)
      rec->value_len = out_len;
   fake_rt_cache_record_call_locked(rt, rec, "pfnShaderCacheGetValueCb", S_OK,
                                    pPrecomputedHash, pKey, KeyLen);
   ReleaseSRWLockExclusive(&rt->lock);
   return S_OK;
}

static HRESULT APIENTRY
fake_rt_cache_store_cb(D3D12DDI_HRTDEVICE hRTDevice,
                       D3D12DDI_HRTPIPELINESTATE hRTPSO,
                       const D3D12DDI_SHADERCACHE_HASH *pPrecomputedHash,
                       const void *pKey, SIZE_T KeyLen, const void *pValue,
                       SIZE_T ValueLen)
{
   struct d3d12_fake_rt *rt = (struct d3d12_fake_rt *)hRTDevice.handle;
   struct d3d12_fake_rt_cache_call *rec;
   struct d3d12_fake_rt_cache_entry *entry;
   int slot;

   AcquireSRWLockExclusive(&rt->lock);
   rec = fake_rt_cache_record_locked(rt, "pfnShaderCacheStoreValueCb");
   rt->n_cache_stores++;
   if (rec != NULL) {
      rec->rt_object = hRTPSO.handle;
      rec->capacity = ValueLen;
      rec->value_len = ValueLen;
   }
   if (rt->cache_store_hr != S_OK) {
      HRESULT ret = rt->cache_store_hr;

      fake_rt_cache_record_call_locked(rt, rec, "pfnShaderCacheStoreValueCb",
                                       ret, pPrecomputedHash, pKey, KeyLen);
      ReleaseSRWLockExclusive(&rt->lock);
      return ret;
   }
   if (pKey == NULL || pValue == NULL || KeyLen == 0 ||
       KeyLen > D3D12_FAKE_RT_CACHE_KEY_BYTES ||
       ValueLen > D3D12_FAKE_RT_CACHE_VALUE_BYTES) {
      /* 槽放不下：与真实运行时拒绝一次坏存值相同，驱动按存失败处理。 */
      fake_rt_cache_record_call_locked(rt, rec, "pfnShaderCacheStoreValueCb",
                                       E_INVALIDARG, pPrecomputedHash, pKey,
                                       KeyLen);
      ReleaseSRWLockExclusive(&rt->lock);
      return E_INVALIDARG;
   }

   /* 同一个键覆盖原值；否则用第一个空槽；表满时按需扩容（失败才覆盖旧槽）。 */
   slot = fake_rt_cache_find_locked(rt, pKey, KeyLen);
   if (slot < 0) {
      unsigned i;

      for (i = 0; i < rt->cache_entries_cap; i++) {
         if (!rt->cache_entries[i].used) {
            slot = (int)i;
            break;
         }
      }
      if (slot < 0) {
         unsigned old_cap = rt->cache_entries_cap;

         if (fake_rt_cache_ensure_entries_locked(rt, old_cap + 1u)) {
            slot = (int)old_cap;
         } else if (rt->cache_entries_cap > 0) {
            slot = (int)(rt->cache_entries_next % rt->cache_entries_cap);
            rt->cache_entries_next++;
         }
      }
   }
   if (slot < 0) {
      fake_rt_cache_record_call_locked(rt, rec, "pfnShaderCacheStoreValueCb",
                                       E_OUTOFMEMORY, pPrecomputedHash, pKey,
                                       KeyLen);
      ReleaseSRWLockExclusive(&rt->lock);
      return E_OUTOFMEMORY;
   }
   entry = &rt->cache_entries[slot];
   memset(entry, 0, sizeof(*entry));
   entry->used = 1;
   entry->key_len = KeyLen;
   memcpy(entry->key, pKey, (size_t)KeyLen);
   entry->value_len = ValueLen;
   memcpy(entry->value, pValue, (size_t)ValueLen);

   if (rec != NULL)
      rec->slot = slot;
   fake_rt_cache_record_call_locked(rt, rec, "pfnShaderCacheStoreValueCb",
                                    S_OK, pPrecomputedHash, pKey, KeyLen);
   ReleaseSRWLockExclusive(&rt->lock);
   return S_OK;
}

void
d3d12_fake_rt_get_shader_cache_callbacks(
   struct d3d12_fake_rt *rt, D3D12DDI_SHADERCACHE_CALLBACKS_0021 *out)
{
   (void)rt;
   if (out == NULL)
      return;
   memset(out, 0, sizeof(*out));
   out->pfnShaderCacheGetValueCb = fake_rt_cache_get_cb;
   out->pfnShaderCacheStoreValueCb = fake_rt_cache_store_cb;
}

/* ---- 0118 版的三项回调 ------------------------------------------------------ */

static HRESULT APIENTRY
fake_rt_cache_get_0118_cb(D3D12DDI_HRTDEVICE hRTDevice,
                          D3D12DDI_HANDLE_AND_TYPE hRTObject, const void *pKey,
                          SIZE_T KeyLen,
                          D3D12DDI_SHADER_CACHE_GET_VALUE_FLAGS Flags,
                          D3D12DDI_SHADER_CACHE_VALUE *pObjectCode,
                          D3D12DDI_SHADER_CACHE_VALUE *pCompilerMetadata,
                          PFND3D12DDI_SHADERCACHEALLOCATIONFUNC pCallbackFunc,
                          void *pContext)
{
   struct d3d12_fake_rt *rt = (struct d3d12_fake_rt *)hRTDevice.handle;
   struct d3d12_fake_rt_cache_call *rec;
   const struct d3d12_fake_rt_cache_entry *entry;
   SIZE_T copy;
   int slot;

   (void)Flags;
   (void)pCallbackFunc;
   (void)pContext;
   AcquireSRWLockExclusive(&rt->lock);
   rec = fake_rt_cache_record_locked(rt, "pfnShaderCacheGetValueCb");
   if (rec != NULL) {
      rec->rt_object = hRTObject.Handle;
      rec->rt_object_type = hRTObject.Type;
      rec->capacity = pObjectCode != NULL ? pObjectCode->ValueSize : 0;
      rec->probe_only = pObjectCode != NULL && pObjectCode->pValue == NULL;
   }
   if (rt->cache_get_hr != S_OK) {
      HRESULT ret = rt->cache_get_hr;

      fake_rt_cache_record_call_locked(rt, rec, "pfnShaderCacheGetValueCb",
                                       ret, NULL, pKey, KeyLen);
      ReleaseSRWLockExclusive(&rt->lock);
      return ret;
   }
   if (pKey == NULL || KeyLen == 0 || pObjectCode == NULL ||
       pCompilerMetadata == NULL) {
      fake_rt_cache_record_call_locked(rt, rec, "pfnShaderCacheGetValueCb",
                                       E_INVALIDARG, NULL, pKey, KeyLen);
      ReleaseSRWLockExclusive(&rt->lock);
      return E_INVALIDARG;
   }

   slot = fake_rt_cache_find_locked(rt, pKey, KeyLen);
   if (rec != NULL) {
      rec->slot = slot;
      rec->found = slot >= 0;
   }
   if (slot < 0) {
      /* 没有这个键：DXGI_ERROR_NOT_FOUND（开发板实测 0x887A0002），长度不动。 */
      fake_rt_cache_record_call_locked(rt, rec, "pfnShaderCacheGetValueCb",
                                       DXGI_ERROR_NOT_FOUND, NULL, pKey,
                                       KeyLen);
      ReleaseSRWLockExclusive(&rt->lock);
      return DXGI_ERROR_NOT_FOUND;
   }

   entry = &rt->cache_entries[slot];
   if (pObjectCode->pValue == NULL || pCompilerMetadata->pValue == NULL) {
      /* 空指针：两份值都只报长度。 */
      pObjectCode->ValueSize = entry->value_len;
      pCompilerMetadata->ValueSize = entry->value2_len;
      if (rec != NULL) {
         rec->value_len = entry->value_len;
         rec->metadata_len = entry->value2_len;
      }
      fake_rt_cache_record_call_locked(rt, rec, "pfnShaderCacheGetValueCb",
                                       S_OK, NULL, pKey, KeyLen);
      ReleaseSRWLockExclusive(&rt->lock);
      return S_OK;
   }
   if (rt->cache_get_fetch_hr != S_OK) {
      HRESULT ret = rt->cache_get_fetch_hr;

      fake_rt_cache_record_call_locked(rt, rec, "pfnShaderCacheGetValueCb",
                                       ret, NULL, pKey, KeyLen);
      ReleaseSRWLockExclusive(&rt->lock);
      return ret;
   }

   /* 第二次调用：容量是入参 ValueSize，复制不超过容量的字节，报出的长度是存储项
    * 的实际长度（容量不够时调用方按长度变了处理）。 */
   copy = entry->value_len < pObjectCode->ValueSize ? entry->value_len
                                                    : pObjectCode->ValueSize;
   memcpy(pObjectCode->pValue, entry->value, (size_t)copy);
   copy = entry->value2_len < pCompilerMetadata->ValueSize
             ? entry->value2_len
             : pCompilerMetadata->ValueSize;
   memcpy(pCompilerMetadata->pValue, entry->value2, (size_t)copy);
   pObjectCode->ValueSize = entry->value_len;
   pCompilerMetadata->ValueSize = entry->value2_len;
   if (rec != NULL) {
      rec->value_len = entry->value_len;
      rec->metadata_len = entry->value2_len;
   }
   fake_rt_cache_record_call_locked(rt, rec, "pfnShaderCacheGetValueCb", S_OK,
                                    NULL, pKey, KeyLen);
   ReleaseSRWLockExclusive(&rt->lock);
   return S_OK;
}

static HRESULT APIENTRY
fake_rt_cache_store_0118_cb(
   D3D12DDI_HRTDEVICE hRTDevice, D3D12DDI_HANDLE_AND_TYPE hRTObject,
   const void *pKey, SIZE_T KeyLen,
   const D3D12DDI_SHADER_CACHE_VALUE *pObjectCode,
   const D3D12DDI_SHADER_CACHE_VALUE *pCompilerMetadata)
{
   struct d3d12_fake_rt *rt = (struct d3d12_fake_rt *)hRTDevice.handle;
   struct d3d12_fake_rt_cache_call *rec;
   struct d3d12_fake_rt_cache_entry *entry;
   int slot;

   (void)hRTObject;
   AcquireSRWLockExclusive(&rt->lock);
   rec = fake_rt_cache_record_locked(rt, "pfnShaderCacheStoreValueCb");
   rt->n_cache_stores++;
   if (rec != NULL) {
      rec->rt_object = hRTObject.Handle;
      rec->rt_object_type = hRTObject.Type;
      rec->capacity = pObjectCode != NULL ? pObjectCode->ValueSize : 0;
      rec->value_len = pObjectCode != NULL ? pObjectCode->ValueSize : 0;
      rec->metadata_len =
         pCompilerMetadata != NULL ? pCompilerMetadata->ValueSize : 0;
   }
   if (rt->cache_store_hr != S_OK) {
      HRESULT ret = rt->cache_store_hr;

      fake_rt_cache_record_call_locked(rt, rec, "pfnShaderCacheStoreValueCb",
                                       ret, NULL, pKey, KeyLen);
      ReleaseSRWLockExclusive(&rt->lock);
      return ret;
   }
   if (pKey == NULL || KeyLen == 0 || pObjectCode == NULL ||
       pObjectCode->pValue == NULL || pCompilerMetadata == NULL ||
       pCompilerMetadata->pValue == NULL ||
       KeyLen > D3D12_FAKE_RT_CACHE_KEY_BYTES ||
       pObjectCode->ValueSize > D3D12_FAKE_RT_CACHE_VALUE_BYTES ||
       pCompilerMetadata->ValueSize > D3D12_FAKE_RT_CACHE_VALUE_BYTES) {
      fake_rt_cache_record_call_locked(rt, rec, "pfnShaderCacheStoreValueCb",
                                       E_INVALIDARG, NULL, pKey, KeyLen);
      ReleaseSRWLockExclusive(&rt->lock);
      return E_INVALIDARG;
   }

   slot = fake_rt_cache_find_locked(rt, pKey, KeyLen);
   if (slot < 0) {
      unsigned i;

      for (i = 0; i < rt->cache_entries_cap; i++) {
         if (!rt->cache_entries[i].used) {
            slot = (int)i;
            break;
         }
      }
      if (slot < 0) {
         unsigned old_cap = rt->cache_entries_cap;

         if (fake_rt_cache_ensure_entries_locked(rt, old_cap + 1u))
            slot = (int)old_cap;
      }
   }
   if (slot < 0) {
      fake_rt_cache_record_call_locked(rt, rec, "pfnShaderCacheStoreValueCb",
                                       E_OUTOFMEMORY, NULL, pKey, KeyLen);
      ReleaseSRWLockExclusive(&rt->lock);
      return E_OUTOFMEMORY;
   }
   entry = &rt->cache_entries[slot];
   memset(entry, 0, sizeof(*entry));
   entry->used = 1;
   entry->key_len = KeyLen;
   memcpy(entry->key, pKey, (size_t)KeyLen);
   entry->value_len = pObjectCode->ValueSize;
   memcpy(entry->value, pObjectCode->pValue, (size_t)pObjectCode->ValueSize);
   entry->value2_len = pCompilerMetadata->ValueSize;
   memcpy(entry->value2, pCompilerMetadata->pValue,
          (size_t)pCompilerMetadata->ValueSize);

   if (rec != NULL)
      rec->slot = slot;
   fake_rt_cache_record_call_locked(rt, rec, "pfnShaderCacheStoreValueCb",
                                    S_OK, NULL, pKey, KeyLen);
   ReleaseSRWLockExclusive(&rt->lock);
   return S_OK;
}

static HRESULT APIENTRY
fake_rt_cache_unused_0118_cb(D3D12DDI_HRTDEVICE hRTDevice,
                             D3D12DDI_HANDLE_AND_TYPE hRTObject,
                             const void *pKey, SIZE_T KeySize,
                             D3D12DDI_SHADER_CACHE_UNUSED_VALUE_FLAGS Flags)
{
   struct d3d12_fake_rt *rt = (struct d3d12_fake_rt *)hRTDevice.handle;
   struct d3d12_fake_rt_cache_call *rec;

   (void)Flags;
   AcquireSRWLockExclusive(&rt->lock);
   rec = fake_rt_cache_record_locked(rt, "pfnShaderCacheUnusedValueCb");
   if (rec != NULL) {
      rec->rt_object = hRTObject.Handle;
      rec->rt_object_type = hRTObject.Type;
   }
   rt->n_cache_unused++;
   fake_rt_cache_record_call_locked(rt, rec, "pfnShaderCacheUnusedValueCb",
                                    S_OK, NULL, pKey, KeySize);
   ReleaseSRWLockExclusive(&rt->lock);
   return S_OK;
}

void
d3d12_fake_rt_get_shader_cache_callbacks_0118(
   struct d3d12_fake_rt *rt, D3D12DDI_SHADERCACHE_CALLBACKS_0118 *out)
{
   (void)rt;
   if (out == NULL)
      return;
   memset(out, 0, sizeof(*out));
   out->pfnShaderCacheGetValueCb = fake_rt_cache_get_0118_cb;
   out->pfnShaderCacheStoreValueCb = fake_rt_cache_store_0118_cb;
   out->pfnShaderCacheUnusedValueCb = fake_rt_cache_unused_0118_cb;
}

int
d3d12_fake_rt_cache_unused_count(const struct d3d12_fake_rt *rt)
{
   return rt->n_cache_unused;
}

const struct d3d12_fake_rt_cache_call *
d3d12_fake_rt_cache_unused_call(const struct d3d12_fake_rt *rt, int i)
{
   int seen = 0, k;

   if (i < 0)
      return NULL;
   for (k = 0; k < rt->n_cache_calls; k++) {
      if (k >= rt->cache_calls_cap)
         break;
      if (strcmp(rt->cache_calls[k].name, "pfnShaderCacheUnusedValueCb") != 0)
         continue;
      if (seen == i)
         return &rt->cache_calls[k];
      seen++;
   }
   return NULL;
}

void
d3d12_fake_rt_cache_flip_metadata_byte(struct d3d12_fake_rt *rt, unsigned slot,
                                       size_t offset)
{
   AcquireSRWLockExclusive(&rt->lock);
   if (slot < rt->cache_entries_cap && rt->cache_entries[slot].used &&
       offset < rt->cache_entries[slot].value2_len)
      rt->cache_entries[slot].value2[offset] ^= 0xffu;
   ReleaseSRWLockExclusive(&rt->lock);
}

void
d3d12_fake_rt_set_cache_get_hr(struct d3d12_fake_rt *rt, HRESULT hr)
{
   AcquireSRWLockExclusive(&rt->lock);
   rt->cache_get_hr = hr;
   ReleaseSRWLockExclusive(&rt->lock);
}

void
d3d12_fake_rt_set_cache_store_hr(struct d3d12_fake_rt *rt, HRESULT hr)
{
   AcquireSRWLockExclusive(&rt->lock);
   rt->cache_store_hr = hr;
   ReleaseSRWLockExclusive(&rt->lock);
}

void
d3d12_fake_rt_set_cache_get_fetch_hr(struct d3d12_fake_rt *rt, HRESULT hr)
{
   AcquireSRWLockExclusive(&rt->lock);
   rt->cache_get_fetch_hr = hr;
   ReleaseSRWLockExclusive(&rt->lock);
}

void
d3d12_fake_rt_set_cache_len_shift(struct d3d12_fake_rt *rt, int shift)
{
   AcquireSRWLockExclusive(&rt->lock);
   rt->cache_len_shift = shift;
   ReleaseSRWLockExclusive(&rt->lock);
}

void
d3d12_fake_rt_cache_flip_value_byte(struct d3d12_fake_rt *rt, unsigned slot,
                                    size_t offset)
{
   struct d3d12_fake_rt_cache_entry *entry;

   AcquireSRWLockExclusive(&rt->lock);
   if (slot < rt->cache_entries_cap && rt->cache_entries != NULL) {
      entry = &rt->cache_entries[slot];
      if (entry->used && offset < entry->value_len)
         entry->value[offset] ^= 0x01u;
   }
   ReleaseSRWLockExclusive(&rt->lock);
}

void
d3d12_fake_rt_cache_truncate_value(struct d3d12_fake_rt *rt, unsigned slot,
                                   size_t bytes)
{
   struct d3d12_fake_rt_cache_entry *entry;

   AcquireSRWLockExclusive(&rt->lock);
   if (slot < rt->cache_entries_cap && rt->cache_entries != NULL) {
      entry = &rt->cache_entries[slot];
      if (entry->used && bytes < entry->value_len)
         entry->value_len -= bytes;
   }
   ReleaseSRWLockExclusive(&rt->lock);
}

void
d3d12_fake_rt_cache_clear(struct d3d12_fake_rt *rt)
{
   AcquireSRWLockExclusive(&rt->lock);
   if (rt->cache_entries && rt->cache_entries_cap > 0) {
      memset(rt->cache_entries, 0,
             (size_t)rt->cache_entries_cap * sizeof(*rt->cache_entries));
   }
   if (rt->cache_calls && rt->cache_calls_cap > 0) {
      memset(rt->cache_calls, 0,
             (size_t)rt->cache_calls_cap * sizeof(*rt->cache_calls));
   }
   rt->cache_entries_next = 0;
   rt->n_cache_calls = 0;
   rt->n_cache_stores = 0;
   rt->n_cache_unused = 0;
   ReleaseSRWLockExclusive(&rt->lock);
}

int
d3d12_fake_rt_cache_call_count(const struct d3d12_fake_rt *rt)
{
   int n;

   AcquireSRWLockShared((SRWLOCK *)(uintptr_t)&rt->lock);
   n = rt->n_cache_calls;
   ReleaseSRWLockShared((SRWLOCK *)(uintptr_t)&rt->lock);
   return n;
}

const struct d3d12_fake_rt_cache_call *
d3d12_fake_rt_cache_call(const struct d3d12_fake_rt *rt, int i)
{
   const struct d3d12_fake_rt_cache_call *res = NULL;

   AcquireSRWLockShared((SRWLOCK *)(uintptr_t)&rt->lock);
   if (i >= 0 && i < rt->n_cache_calls && i < rt->cache_calls_cap &&
       rt->cache_calls != NULL) {
      res = &rt->cache_calls[i];
   }
   ReleaseSRWLockShared((SRWLOCK *)(uintptr_t)&rt->lock);
   return res;
}

int
d3d12_fake_rt_cache_entry_count(const struct d3d12_fake_rt *rt)
{
   unsigned i, n = 0;

   AcquireSRWLockShared((SRWLOCK *)(uintptr_t)&rt->lock);
   if (rt->cache_entries != NULL) {
      for (i = 0; i < rt->cache_entries_cap; i++) {
         if (rt->cache_entries[i].used)
            n++;
      }
   }
   ReleaseSRWLockShared((SRWLOCK *)(uintptr_t)&rt->lock);
   return (int)n;
}

const struct d3d12_fake_rt_cache_entry *
d3d12_fake_rt_cache_entry(const struct d3d12_fake_rt *rt, unsigned slot)
{
   const struct d3d12_fake_rt_cache_entry *res = NULL;

   AcquireSRWLockShared((SRWLOCK *)(uintptr_t)&rt->lock);
   if (slot < rt->cache_entries_cap && rt->cache_entries != NULL &&
       rt->cache_entries[slot].used) {
      res = &rt->cache_entries[slot];
   }
   ReleaseSRWLockShared((SRWLOCK *)(uintptr_t)&rt->lock);
   return res;
}

/* ---- 后台编译排队回调 ------------------------------------------------------ */

static int
fake_rt_bgp_ensure_locked(struct d3d12_fake_rt *rt, unsigned min_cap)
{
   struct d3d12_fake_rt_bgp_item *grown;
   unsigned new_cap;
   unsigned first;
   unsigned second;

   if (rt->bgp_cap >= min_cap)
      return 1;
   new_cap = rt->bgp_cap ? rt->bgp_cap * 2u : D3D12_FAKE_RT_BGP_QUEUE_INIT;
   while (new_cap < min_cap)
      new_cap *= 2u;
   grown = (struct d3d12_fake_rt_bgp_item *)malloc((size_t)new_cap *
                                                   sizeof(*grown));
   if (!grown)
      return 0;

   if (rt->bgp_count > 0 && rt->bgp_queue != NULL) {
      first = rt->bgp_cap - rt->bgp_head;
      if (first > rt->bgp_count)
         first = rt->bgp_count;
      memcpy(grown, rt->bgp_queue + rt->bgp_head, first * sizeof(*grown));
      second = rt->bgp_count - first;
      if (second > 0)
         memcpy(grown + first, rt->bgp_queue, second * sizeof(*grown));
   }
   free(rt->bgp_queue);
   rt->bgp_queue = grown;
   rt->bgp_cap = new_cap;
   rt->bgp_head = 0;
   return 1;
}

static int
fake_rt_bgp_enqueue_locked(struct d3d12_fake_rt *rt,
                           PFND3D12DDI_UMD_CALLBACK_METHOD pfnCallback,
                           PFND3D12DDI_UMD_CALLBACK_METHOD pfnCancel,
                           void *pContext)
{
   unsigned tail;

   if (!fake_rt_bgp_ensure_locked(rt, rt->bgp_count + 1u))
      return 0;
   tail = (rt->bgp_head + rt->bgp_count) % rt->bgp_cap;
   rt->bgp_queue[tail].callback = pfnCallback;
   rt->bgp_queue[tail].cancel = pfnCancel;
   rt->bgp_queue[tail].context = pContext;
   rt->bgp_count++;
   return 1;
}

static int
fake_rt_bgp_pop_locked(struct d3d12_fake_rt *rt,
                       struct d3d12_fake_rt_bgp_item *out)
{
   if (rt->bgp_count == 0 || rt->bgp_queue == NULL)
      return 0;
   *out = rt->bgp_queue[rt->bgp_head];
   rt->bgp_head = (rt->bgp_head + 1u) % rt->bgp_cap;
   rt->bgp_count--;
   return 1;
}

static DWORD WINAPI
fake_rt_bgp_thread_proc(void *param)
{
   struct d3d12_fake_rt *rt = (struct d3d12_fake_rt *)param;

   AcquireSRWLockExclusive(&rt->lock);
   for (;;) {
      struct d3d12_fake_rt_bgp_item item;

      while (rt->bgp_count == 0 && !rt->bgp_stop)
         SleepConditionVariableSRW(&rt->bgp_cv, &rt->lock, INFINITE, 0);

      if (rt->bgp_count == 0 && rt->bgp_stop)
         break;

      if (!fake_rt_bgp_pop_locked(rt, &item))
         continue;
      rt->bgp_in_flight++;
      ReleaseSRWLockExclusive(&rt->lock);

      if (item.callback != NULL)
         item.callback(item.context);

      AcquireSRWLockExclusive(&rt->lock);
      rt->bgp_in_flight--;
      if (rt->bgp_count == 0 && rt->bgp_in_flight == 0)
         WakeAllConditionVariable(&rt->bgp_idle_cv);
   }
   ReleaseSRWLockExclusive(&rt->lock);
   return 0;
}

static int
fake_rt_bgp_ensure_queue_calls_locked(struct d3d12_fake_rt *rt, int min_cap)
{
   struct d3d12_fake_rt_bgp_queue_call *grown;
   int new_cap;

   if (rt->bgp_queue_calls_cap >= min_cap)
      return 1;
   new_cap = rt->bgp_queue_calls_cap ? rt->bgp_queue_calls_cap * 2
                                     : (int)D3D12_FAKE_RT_BGP_QUEUE_INIT;
   while (new_cap < min_cap)
      new_cap *= 2;
   grown = (struct d3d12_fake_rt_bgp_queue_call *)realloc(
      rt->bgp_queue_calls, (size_t)new_cap * sizeof(*grown));
   if (!grown)
      return 0;
   memset(grown + rt->bgp_queue_calls_cap, 0,
          (size_t)(new_cap - rt->bgp_queue_calls_cap) * sizeof(*grown));
   rt->bgp_queue_calls = grown;
   rt->bgp_queue_calls_cap = new_cap;
   return 1;
}

/* 记录一次后台排队回调的入参摘要与返回值（调用方已持有 rt->lock）。 */
static void
fake_rt_record_bgp_queue_locked(struct d3d12_fake_rt *rt,
                                D3D12DDI_HRTDEVICE hRTDevice,
                                PFND3D12DDI_UMD_CALLBACK_METHOD pfnCancel,
                                HRESULT hr)
{
   if (fake_rt_bgp_ensure_queue_calls_locked(rt, rt->n_bgp_queue_calls + 1)) {
      struct d3d12_fake_rt_bgp_queue_call *rec =
         &rt->bgp_queue_calls[rt->n_bgp_queue_calls];

      rec->h_rt_device = hRTDevice.handle;
      rec->has_cancel = pfnCancel != NULL;
      rec->hr = hr;
   }
   rt->n_bgp_queue_calls++;
   fake_rt_record_device_cb_locked(rt, "pfnQueueBackgroundProcessingWorkCb",
                                   hr);
}

static HRESULT APIENTRY
fake_rt_queue_bgp_cb(D3D12DDI_HRTDEVICE hRTDevice,
                     PFND3D12DDI_UMD_CALLBACK_METHOD pfnCallback,
                     PFND3D12DDI_UMD_CALLBACK_METHOD pfnCancel, void *pContext)
{
   struct d3d12_fake_rt *rt = (struct d3d12_fake_rt *)hRTDevice.handle;
   enum d3d12_fake_rt_bgp_mode mode;
   HRESULT hr;

   if (rt == NULL)
      return E_INVALIDARG;

   AcquireSRWLockExclusive(&rt->lock);
   mode = rt->bgp_mode;
   if (mode == D3D12_FAKE_RT_BGP_FAIL) {
      hr = rt->bgp_fail_hr;
      fake_rt_record_bgp_queue_locked(rt, hRTDevice, pfnCancel, hr);
      ReleaseSRWLockExclusive(&rt->lock);
      return hr;
   }

   if (mode == D3D12_FAKE_RT_BGP_DEFER || mode == D3D12_FAKE_RT_BGP_THREAD) {
      if (mode == D3D12_FAKE_RT_BGP_THREAD && rt->bgp_thread == NULL) {
         rt->bgp_stop = 0;
         rt->bgp_thread =
            CreateThread(NULL, 0, fake_rt_bgp_thread_proc, rt, 0, NULL);
         if (rt->bgp_thread == NULL) {
            fake_rt_record_bgp_queue_locked(rt, hRTDevice, pfnCancel,
                                            E_OUTOFMEMORY);
            ReleaseSRWLockExclusive(&rt->lock);
            return E_OUTOFMEMORY;
         }
      }
      if (!fake_rt_bgp_enqueue_locked(rt, pfnCallback, pfnCancel, pContext)) {
         fake_rt_record_bgp_queue_locked(rt, hRTDevice, pfnCancel,
                                         E_OUTOFMEMORY);
         ReleaseSRWLockExclusive(&rt->lock);
         return E_OUTOFMEMORY;
      }
      fake_rt_record_bgp_queue_locked(rt, hRTDevice, pfnCancel, S_OK);
      if (mode == D3D12_FAKE_RT_BGP_THREAD)
         WakeConditionVariable(&rt->bgp_cv);
      ReleaseSRWLockExclusive(&rt->lock);
      return S_OK;
   }

   fake_rt_record_bgp_queue_locked(rt, hRTDevice, pfnCancel, S_OK);
   ReleaseSRWLockExclusive(&rt->lock);

   if (mode == D3D12_FAKE_RT_BGP_CANCEL_NOW) {
      if (pfnCancel != NULL)
         pfnCancel(pContext);
   } else {
      if (pfnCallback != NULL)
         pfnCallback(pContext);
   }
   return S_OK;
}

void
d3d12_fake_rt_set_bgp_cb_enabled(struct d3d12_fake_rt *rt, int enabled)
{
   if (rt == NULL)
      return;
   AcquireSRWLockExclusive(&rt->lock);
   rt->um_cbs.pfnQueueBackgroundProcessingWorkCb =
      enabled ? fake_rt_queue_bgp_cb : NULL;
   ReleaseSRWLockExclusive(&rt->lock);
}

void
d3d12_fake_rt_set_bgp_mode(struct d3d12_fake_rt *rt,
                           enum d3d12_fake_rt_bgp_mode mode)
{
   if (rt == NULL)
      return;
   if (mode != D3D12_FAKE_RT_BGP_THREAD)
      d3d12_fake_rt_bgp_drain(rt);
   AcquireSRWLockExclusive(&rt->lock);
   rt->bgp_mode = mode;
   ReleaseSRWLockExclusive(&rt->lock);
}

void
d3d12_fake_rt_set_bgp_fail_hr(struct d3d12_fake_rt *rt, HRESULT hr)
{
   if (rt == NULL)
      return;
   AcquireSRWLockExclusive(&rt->lock);
   rt->bgp_fail_hr = hr;
   ReleaseSRWLockExclusive(&rt->lock);
}

int
d3d12_fake_rt_bgp_pending_count(const struct d3d12_fake_rt *rt)
{
   int n;

   if (rt == NULL)
      return 0;
   AcquireSRWLockShared((SRWLOCK *)(uintptr_t)&rt->lock);
   n = (int)rt->bgp_count;
   ReleaseSRWLockShared((SRWLOCK *)(uintptr_t)&rt->lock);
   return n;
}

int
d3d12_fake_rt_bgp_queue_count(const struct d3d12_fake_rt *rt)
{
   int n;

   if (rt == NULL)
      return 0;
   AcquireSRWLockShared((SRWLOCK *)(uintptr_t)&rt->lock);
   n = rt->n_bgp_queue_calls;
   ReleaseSRWLockShared((SRWLOCK *)(uintptr_t)&rt->lock);
   return n;
}

const struct d3d12_fake_rt_bgp_queue_call *
d3d12_fake_rt_bgp_queue_call(const struct d3d12_fake_rt *rt, int i)
{
   const struct d3d12_fake_rt_bgp_queue_call *res = NULL;

   if (rt == NULL)
      return NULL;
   AcquireSRWLockShared((SRWLOCK *)(uintptr_t)&rt->lock);
   if (i >= 0 && i < rt->n_bgp_queue_calls &&
       i < rt->bgp_queue_calls_cap && rt->bgp_queue_calls != NULL) {
      res = &rt->bgp_queue_calls[i];
   }
   ReleaseSRWLockShared((SRWLOCK *)(uintptr_t)&rt->lock);
   return res;
}

void
d3d12_fake_rt_bgp_run_next(struct d3d12_fake_rt *rt)
{
   struct d3d12_fake_rt_bgp_item item;
   int has;

   if (rt == NULL)
      return;
   AcquireSRWLockExclusive(&rt->lock);
   has = fake_rt_bgp_pop_locked(rt, &item);
   ReleaseSRWLockExclusive(&rt->lock);
   if (has && item.callback != NULL)
      item.callback(item.context);
}

void
d3d12_fake_rt_bgp_run_all(struct d3d12_fake_rt *rt)
{
   for (;;) {
      struct d3d12_fake_rt_bgp_item item;
      int has;

      if (rt == NULL)
         return;
      AcquireSRWLockExclusive(&rt->lock);
      has = fake_rt_bgp_pop_locked(rt, &item);
      ReleaseSRWLockExclusive(&rt->lock);
      if (!has)
         break;
      if (item.callback != NULL)
         item.callback(item.context);
   }
}

void
d3d12_fake_rt_bgp_cancel_all(struct d3d12_fake_rt *rt)
{
   for (;;) {
      struct d3d12_fake_rt_bgp_item item;
      int has;

      if (rt == NULL)
         return;
      AcquireSRWLockExclusive(&rt->lock);
      has = fake_rt_bgp_pop_locked(rt, &item);
      ReleaseSRWLockExclusive(&rt->lock);
      if (!has)
         break;
      if (item.cancel != NULL)
         item.cancel(item.context);
   }
}

void
d3d12_fake_rt_bgp_drain(struct d3d12_fake_rt *rt)
{
   if (rt == NULL)
      return;
   AcquireSRWLockExclusive(&rt->lock);
   while (rt->bgp_count > 0 || rt->bgp_in_flight > 0)
      SleepConditionVariableSRW(&rt->bgp_idle_cv, &rt->lock, INFINITE, 0);
   ReleaseSRWLockExclusive(&rt->lock);
}

void
d3d12_fake_rt_bgp_shutdown(struct d3d12_fake_rt *rt)
{
   HANDLE th;

   if (rt == NULL)
      return;
   AcquireSRWLockExclusive(&rt->lock);
   rt->bgp_stop = 1;
   WakeAllConditionVariable(&rt->bgp_cv);
   th = rt->bgp_thread;
   rt->bgp_thread = NULL;
   ReleaseSRWLockExclusive(&rt->lock);

   if (th != NULL) {
      WaitForSingleObject(th, INFINITE);
      CloseHandle(th);
   }

   AcquireSRWLockExclusive(&rt->lock);
   free(rt->bgp_queue);
   rt->bgp_queue = NULL;
   rt->bgp_cap = 0;
   rt->bgp_head = 0;
   rt->bgp_count = 0;
   rt->bgp_in_flight = 0;
   rt->bgp_stop = 0;
   ReleaseSRWLockExclusive(&rt->lock);
}

void
d3d12_fake_rt_cleanup(struct d3d12_fake_rt *rt)
{
   if (rt == NULL)
      return;
   d3d12_fake_rt_bgp_shutdown(rt);
   AcquireSRWLockExclusive(&rt->lock);
   free(rt->bgp_queue_calls);
   rt->bgp_queue_calls = NULL;
   rt->bgp_queue_calls_cap = 0;
   rt->n_bgp_queue_calls = 0;
   free(rt->cache_entries);
   rt->cache_entries = NULL;
   rt->cache_entries_cap = 0;
   rt->cache_entries_next = 0;
   free(rt->cache_calls);
   rt->cache_calls = NULL;
   rt->cache_calls_cap = 0;
   rt->n_cache_calls = 0;
   rt->n_cache_stores = 0;
   ReleaseSRWLockExclusive(&rt->lock);
}

/* ---- 适配器回调 ------------------------------------------------------------ */

static HRESULT APIENTRY
fake_rt_query_adapter_info_cb(HANDLE hAdapter,
                              CONST D3DDDICB_QUERYADAPTERINFO *pInfo)
{
   struct d3d12_fake_rt *rt = (struct d3d12_fake_rt *)hAdapter;

   if (rt->n_recs < (int)(sizeof(rt->recs) / sizeof(rt->recs[0]))) {
      struct d3d12_fake_rt_record *rec = &rt->recs[rt->n_recs++];

      rec->name = "pfnQueryAdapterInfoCb";
      rec->hr = rt->qai_hr;
      rec->size = pInfo ? pInfo->PrivateDriverDataSize : 0;
   }
   if (rt->qai_hr == S_OK && pInfo && pInfo->pPrivateDriverData) {
      unsigned int n = rt->qai_size;

      if (n > pInfo->PrivateDriverDataSize)
         n = pInfo->PrivateDriverDataSize;
      memcpy(pInfo->pPrivateDriverData, rt->qai_data, n);
   }
   return rt->qai_hr;
}

void
d3d12_fake_rt_init(struct d3d12_fake_rt *rt)
{
   memset(rt, 0, sizeof(*rt));
   InitializeSRWLock(&rt->lock);
   InitializeConditionVariable(&rt->bgp_cv);
   InitializeConditionVariable(&rt->bgp_idle_cv);
   rt->cbs.pfnQueryAdapterInfoCb = fake_rt_query_adapter_info_cb;
   rt->kt_cbs.pfnAllocateCb = fake_rt_allocate_cb;
   rt->kt_cbs.pfnDeallocateCb = fake_rt_deallocate_cb;
   rt->kt_cbs.pfnCreatePagingQueueCb = fake_rt_kt_create_paging_queue_cb;
   rt->kt_cbs.pfnDestroyPagingQueueCb = fake_rt_kt_destroy_paging_queue_cb;
   rt->kt_cbs.pfnMakeResidentCb = fake_rt_kt_make_resident_cb;
   rt->um_cbs.pfnSetErrorCb = fake_rt_set_error_cb;
   rt->um_cbs.pfnSetCommandListDDITableCb = fake_rt_set_command_list_ddi_table_cb;
   rt->um_cbs.pfnSetCommandListErrorCb = fake_rt_set_command_list_error_cb;
   rt->um_cbs.pfnAllocateCb = fake_rt_core_allocate_cb;
   rt->um_cbs.pfnDeallocateCb = fake_rt_core_deallocate_cb;
   rt->um_cbs.pfnMakeResidentCb = fake_rt_core_make_resident_cb;
   rt->um_cbs.pfnEvictCb = fake_rt_core_evict_cb;
   rt->um_cbs.pfnOfferAllocationsCb = fake_rt_core_offer_cb;
   rt->um_cbs.pfnReclaimAllocations2Cb = fake_rt_core_reclaim_cb;
   rt->um_cbs.pfnQueueBackgroundProcessingWorkCb = fake_rt_queue_bgp_cb;
   rt->bgp_mode = D3D12_FAKE_RT_BGP_RUN_NOW;
   rt->bgp_fail_hr = E_OUTOFMEMORY;
   rt->qai_hr = S_OK;
   rt->dev_hr = S_OK;
   rt->um_alloc_hr = S_OK;
   rt->um_deallocate_hr = S_OK;
   rt->um_make_resident_hr = S_OK;
   rt->um_evict_hr = S_OK;
   rt->kt_paging_queue_hr = S_OK;
   rt->kt_make_resident_hr = S_OK;
   rt->um_offer_hr = S_OK;
   rt->um_reclaim_hr = S_OK;
   rt->next_allocation = FAKE_RT_HALLOCATION;
   rt->increment_allocations = 1;
   rt->cache_get_hr = S_OK;
   rt->cache_get_fetch_hr = S_OK;
   rt->cache_store_hr = S_OK;
   rt->cache_len_shift = 0;
   d3d12_fake_rt_set_qai_board(rt);
}

void
d3d12_fake_rt_set_device_hr(struct d3d12_fake_rt *rt, HRESULT hr)
{
   rt->dev_hr = hr;
}

void
d3d12_fake_rt_set_core_alloc_hr(struct d3d12_fake_rt *rt, HRESULT hr)
{
   rt->um_alloc_hr = hr;
}

void
d3d12_fake_rt_set_increment_allocation_handles(struct d3d12_fake_rt *rt, int on)
{
   if (rt != NULL)
      rt->increment_allocations = on ? 1 : 0;
}

void
d3d12_fake_rt_set_core_deallocate_hr(struct d3d12_fake_rt *rt, HRESULT hr)
{
   rt->um_deallocate_hr = hr;
}

void
d3d12_fake_rt_set_core_make_resident_hr(struct d3d12_fake_rt *rt, HRESULT hr)
{
   rt->um_make_resident_hr = hr;
}

void
d3d12_fake_rt_set_core_evict_hr(struct d3d12_fake_rt *rt, HRESULT hr)
{
   rt->um_evict_hr = hr;
}

void
d3d12_fake_rt_set_kt_paging_queue_hr(struct d3d12_fake_rt *rt, HRESULT hr)
{
   rt->kt_paging_queue_hr = hr;
}

void
d3d12_fake_rt_set_kt_make_resident_hr(struct d3d12_fake_rt *rt, HRESULT hr)
{
   rt->kt_make_resident_hr = hr;
}

void
d3d12_fake_rt_set_core_offer_hr(struct d3d12_fake_rt *rt, HRESULT hr)
{
   rt->um_offer_hr = hr;
}

void
d3d12_fake_rt_set_core_reclaim_hr(struct d3d12_fake_rt *rt, HRESULT hr)
{
   rt->um_reclaim_hr = hr;
}

void
d3d12_fake_rt_set_core_reclaim_fence(struct d3d12_fake_rt *rt, UINT64 value)
{
   rt->um_reclaim_fence_value = value;
}

void
d3d12_fake_rt_set_reclaim_discarded(struct d3d12_fake_rt *rt, UINT index,
                                    BOOL discarded)
{
   if (index < D3D12_FAKE_RT_RESIDENT_ALLOCATIONS)
      rt->um_reclaim_discarded[index] = discarded;
}

void
d3d12_fake_rt_set_core_paging_fence(struct d3d12_fake_rt *rt, UINT64 value)
{
   rt->um_paging_fence_value = value;
}

void
d3d12_fake_rt_set_core_num_bytes_to_trim(struct d3d12_fake_rt *rt, UINT64 value)
{
   rt->um_num_bytes_to_trim = value;
}

int
d3d12_fake_rt_allocation_count(const struct d3d12_fake_rt *rt)
{
   return rt->n_allocs;
}

const struct d3d12_fake_rt_allocation *
d3d12_fake_rt_allocation(const struct d3d12_fake_rt *rt, int i)
{
   if (i < 0 || i >= rt->n_allocs || i >= D3D12_FAKE_RT_ALLOCATIONS)
      return NULL;
   return &rt->allocs[i];
}

int
d3d12_fake_rt_device_calls(const struct d3d12_fake_rt *rt)
{
   int n;

   AcquireSRWLockShared((SRWLOCK *)(uintptr_t)&rt->lock);
   n = rt->dev_calls;
   ReleaseSRWLockShared((SRWLOCK *)(uintptr_t)&rt->lock);
   return n;
}

void
d3d12_fake_rt_reset_records(struct d3d12_fake_rt *rt)
{
   AcquireSRWLockExclusive(&rt->lock);
   rt->n_recs = 0;
   rt->n_allocs = 0;
   rt->n_residency = 0;
   rt->n_kt_calls = 0;
   rt->n_errors = 0;
   rt->n_cmdlists = 0;
   rt->n_cache_calls = 0;
   if (rt->bgp_queue_calls != NULL && rt->bgp_queue_calls_cap > 0) {
      memset(rt->bgp_queue_calls, 0,
             (size_t)rt->bgp_queue_calls_cap * sizeof(*rt->bgp_queue_calls));
   }
   rt->n_bgp_queue_calls = 0;
   rt->next_allocation = FAKE_RT_HALLOCATION;
   rt->dev_calls = 0;
   ReleaseSRWLockExclusive(&rt->lock);
}

int
d3d12_fake_rt_error_count(const struct d3d12_fake_rt *rt)
{
   return rt->n_errors;
}

HRESULT
d3d12_fake_rt_error(const struct d3d12_fake_rt *rt, int i)
{
   if (i < 0 || i >= rt->n_errors || i >= D3D12_FAKE_RT_ERRORS)
      return 0;
   return rt->errors[i];
}

int
d3d12_fake_rt_cmdlist_count(const struct d3d12_fake_rt *rt)
{
   return rt->n_cmdlists;
}

const struct d3d12_fake_rt_cmdlist_cb *
d3d12_fake_rt_cmdlist(const struct d3d12_fake_rt *rt, int i)
{
   if (i < 0 || i >= rt->n_cmdlists || i >= D3D12_FAKE_RT_CMDLIST_CBS)
      return NULL;
   return &rt->cmdlists[i];
}

int
d3d12_fake_rt_residency_count(const struct d3d12_fake_rt *rt)
{
   return rt->n_residency;
}

const struct d3d12_fake_rt_residency *
d3d12_fake_rt_residency(const struct d3d12_fake_rt *rt, int i)
{
   if (i < 0 || i >= rt->n_residency || i >= D3D12_FAKE_RT_RESIDENCY_CALLS)
      return NULL;
   return &rt->residency[i];
}

int
d3d12_fake_rt_kt_call_count(const struct d3d12_fake_rt *rt)
{
   return rt->n_kt_calls;
}

const struct d3d12_fake_rt_kt_call *
d3d12_fake_rt_kt_call(const struct d3d12_fake_rt *rt, int i)
{
   if (i < 0 || i >= rt->n_kt_calls || i >= D3D12_FAKE_RT_KT_CALLS)
      return NULL;
   return &rt->kt_calls[i];
}

unsigned int
d3d12_fake_rt_build_qai_v1(void *out)
{
   RKG_QAI_PRIV_HDR hdr;
   struct rkgpu_version ver;
   unsigned char *bytes = (unsigned char *)out;

   /* 应答头：开发板实测 magic=0x514B4752 version=1 type=1 payload=152。 */
   memset(&hdr, 0, sizeof(hdr));
   hdr.Magic = RKG_QAI_PRIV_MAGIC;
   hdr.Version = RKG_QAI_PRIV_VERSION;
   hdr.Type = RKG_QAI_VERSION;
   hdr.PayloadSize = (uint32_t)sizeof(ver);

   /* 载荷：共享契约头与内核实现 driver/engine.c 的 RkgIo_VERSION 写出的取值
    * （panthor 1.6、uapi abi 1、syncobj 两个能力位、name/date/desc）；
    * driver_version 取现行驱动包的版本串。 */
   memset(&ver, 0, sizeof(ver));
   ver.version_major = RKGPU_PANTHOR_MAJOR;
   ver.version_minor = RKGPU_PANTHOR_MINOR;
   ver.version_patchlevel = 0;
   ver.uapi_abi = RKGPU_UAPI_ABI_VERSION;
   ver.caps = RKGPU_CAP_SYNCOBJ | RKGPU_CAP_SYNCOBJ_TIMELINE;
   snprintf(ver.name, sizeof(ver.name), "%s", RKGPU_PANTHOR_NAME);
   snprintf(ver.date, sizeof(ver.date), "20261008");
   snprintf(ver.desc, sizeof(ver.desc), "RK3588 Mali-G610, rk3588gpu.sys (WDDM 2.6)");
   snprintf(ver.driver_version, sizeof(ver.driver_version), "0.0.1102.1229");

   memcpy(bytes, &hdr, sizeof(hdr));
   memcpy(bytes + RKG_QAI_PRIV_PAYLOAD_OFFSET, &ver, sizeof(ver));
   return (unsigned int)(RKG_QAI_PRIV_PAYLOAD_OFFSET + sizeof(ver));
}

unsigned int
d3d12_fake_rt_build_qai_board(void *out)
{
   unsigned char *bytes = (unsigned char *)out;
   struct rkgpu_adapter_hw hw;
   struct rkgpu_version ver;
   uint32_t payload = RKG_QAI_VERSION_BYTES_HW;

   (void)d3d12_fake_rt_build_qai_v1(out);
   /* 现行内核的 RkgIo_VERSION 只置历史缓冲能力位（开发板实测 0x20，
    * driver/engine.c）；只带 struct rkgpu_version 的旧内核应答（build_qai_v1）
    * 没有这一位，那一位就是用户态判断内核接没接上历史缓冲的依据。 */
   memcpy(&ver, bytes + RKG_QAI_PRIV_PAYLOAD_OFFSET, sizeof(ver));
   ver.caps = RKGPU_CAP_HISTORY_BUFFER;
   memcpy(bytes + RKG_QAI_PRIV_PAYLOAD_OFFSET, &ver, sizeof(ver));
   memcpy(bytes + offsetof(RKG_QAI_PRIV_HDR, PayloadSize), &payload,
          sizeof(payload));
   memset(&hw, 0, sizeof(hw));
   hw.gpu_id = 0xa8670005u;
   hw.flags = RKGPU_ADAPTER_HW_F_VALID | RKGPU_ADAPTER_HW_F_LUID;
   hw.shader_present = 0x50005u;
   memcpy(bytes + RKG_QAI_PRIV_PAYLOAD_OFFSET + RKG_QAI_VERSION_HW_OFFSET, &hw,
          sizeof(hw));
   return (unsigned int)(RKG_QAI_PRIV_PAYLOAD_OFFSET + RKG_QAI_VERSION_BYTES_HW);
}

void
d3d12_fake_rt_set_qai(struct d3d12_fake_rt *rt, HRESULT hr, const void *data,
                      unsigned int size)
{
   rt->qai_hr = hr;
   memset(rt->qai_data, 0, sizeof(rt->qai_data));
   rt->qai_size = size > sizeof(rt->qai_data) ? (unsigned)sizeof(rt->qai_data)
                                              : size;
   if (data && rt->qai_size)
      memcpy(rt->qai_data, data, rt->qai_size);
}

void
d3d12_fake_rt_set_qai_board(struct d3d12_fake_rt *rt)
{
   unsigned int n = d3d12_fake_rt_build_qai_board(rt->qai_data);

   rt->qai_hr = S_OK;
   rt->qai_size = n;
}

HRESULT
d3d12_fake_rt_open(struct d3d12_fake_rt *rt, D3D12DDIARG_OPENADAPTER *args)
{
   memset(args, 0, sizeof(*args));
   args->hRTAdapter.handle = rt;
   args->pAdapterCallbacks = &rt->cbs;
   args->pAdapterFuncs = &rt->funcs;
   return OpenAdapter12(args);
}

int
d3d12_fake_rt_record_count(const struct d3d12_fake_rt *rt)
{
   int n;

   AcquireSRWLockShared((SRWLOCK *)(uintptr_t)&rt->lock);
   n = rt->n_recs;
   ReleaseSRWLockShared((SRWLOCK *)(uintptr_t)&rt->lock);
   return n;
}

const struct d3d12_fake_rt_record *
d3d12_fake_rt_record(const struct d3d12_fake_rt *rt, int i)
{
   const struct d3d12_fake_rt_record *rec = NULL;

   AcquireSRWLockShared((SRWLOCK *)(uintptr_t)&rt->lock);
   if (i >= 0 && i < rt->n_recs)
      rec = &rt->recs[i];
   ReleaseSRWLockShared((SRWLOCK *)(uintptr_t)&rt->lock);
   return rec;
}

/* ---- 按次序走全程 ---------------------------------------------------------- */

/* 建一个设备：私有内存按 pfnCalcPrivateDeviceSize 的返回值分配，与运行时给驱
 * 动私有内存的做法一致；建出后由调用方保存 priv。失败时释放内存并返回驱动的
 * 返回值。入参取开发板实测的 Interface、Version 与 Flags。 */
static HRESULT
fake_rt_create_device(struct d3d12_fake_rt *rt, D3D12DDI_HADAPTER hAdapter,
                      SIZE_T priv_size, void **priv_out)
{
   D3D12DDIARG_CREATEDEVICE_0109 args;
   void *priv;
   HRESULT hr;

   priv = HeapAlloc(GetProcessHeap(), 0, priv_size);
   if (!priv)
      return E_OUTOFMEMORY;
   memset(priv, 0, priv_size);

   memset(&args, 0, sizeof(args));
   args.hRTDevice.handle = rt;             /* 运行时设备句柄借放 rt */
   args.Interface = rt->create_interface != 0 ? rt->create_interface
                                              : 0x000C0050; /* 缺省开发板实测 */
   args.Version = rt->create_version != 0 ? rt->create_version
                                          : 0x006E0000; /* 缺省开发板实测 */
   args.pKTCallbacks = &rt->kt_cbs;
   args.hDrvDevice.pDrvPrivate = priv;
   args.p12UMCallbacks_0062 = &rt->um_cbs;
   args.Flags = 0;                         /* 开发板实测 */
   args.pReserveRanges = NULL;
   args.NumReserveRanges = 0;

   hr = rt->funcs.pfnCreateDevice(
      hAdapter, (const D3D12DDIARG_CREATEDEVICE_0003 *)&args);
   if (FAILED(hr)) {
      HeapFree(GetProcessHeap(), 0, priv);
      return hr;
   }
   *priv_out = priv;
   return S_OK;
}

/* 销毁一个设备并释放运行时的私有内存。设备销毁不经过适配器对象，因此适配器
 * 已经关闭时同样可用。 */
static void
fake_rt_destroy_device(struct d3d12_fake_rt *rt, void *priv)
{
   D3D12DDI_HDEVICE hdevice;

   memset(&hdevice, 0, sizeof(hdevice));
   hdevice.pDrvPrivate = priv;
   rt->funcs.pfnDestroyDevice(hdevice);
   HeapFree(GetProcessHeap(), 0, priv);
}

/* 一次能力查询的实参：类型、大小与 pInfo 的形状。 */
struct fake_rt_caps_step {
   D3D12DDICAPS_TYPE type;
   UINT size;
   int info_node;       /* pInfo 是节点号（1002、1059 等带 NodeIndex 的类） */
   int info_layout_set; /* pInfo 是 {D3D12DDI_TL_ROW_MAJOR, 功能单元}（1003） */
   int shader_models;   /* 1012：先问个数再取数组，各调一次 */
};

/* 建设备之后的 11 类能力查询：类型与大小取开发板实测值。 */
static const struct fake_rt_caps_step fake_rt_core_caps[] = {
   { D3D12DDICAPS_TYPE_D3D12_OPTIONS, 124, 0, 0, 0 },
   { D3D12DDICAPS_TYPE_OPTIONS_0090, 4, 0, 0, 0 },
   { D3D12DDICAPS_TYPE_OPTIONS_0091, 16, 0, 0, 0 },
   { D3D12DDICAPS_TYPE_OPTIONS_0093, 8, 0, 0, 0 },
   { D3D12DDICAPS_TYPE_OPTIONS_0098, 4, 0, 0, 0 },
   { D3D12DDICAPS_TYPE_OPTIONS_0101, 4, 0, 0, 0 },
   { D3D12DDICAPS_TYPE_OPTIONS1_0103, 4, 0, 0, 0 },
   { D3D12DDICAPS_TYPE_OPTIONS_0109, 4, 0, 0, 0 },
   { D3D12DDICAPS_TYPE_OPTIONS_0110, 4, 0, 0, 0 },
   { D3D12DDICAPS_TYPE_SHADER, 64, 0, 0, 0 },
   { D3D12DDICAPS_TYPE_0011_SHADER_MODELS,
     (UINT)sizeof(D3D12DDI_D3D12_SHADER_MODELS_DATA_0011), 0, 0, 1 },
};

/* 取表之后的 7 类能力查询：类型与大小取开发板实测值（通用级多一项 1005）。
 * pfnQueryNodeMap 在 1067 与 1002 之间，不在这张表里。 */
static const struct fake_rt_caps_step fake_rt_post_caps[] = {
   { D3D12DDICAPS_TYPE_ARCHITECTURE_INFO, 4, 0, 0, 0 },
   { D3D12DDICAPS_TYPE_0023_UMD_BASED_COMMAND_QUEUE_PRIORITY, 4, 0, 0, 0 },
   { D3D12DDICAPS_TYPE_0050_HARDWARE_SCHEDULING_CAPS, 4, 0, 0, 0 },
   { D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE, 20, 1, 0, 0 },
   { D3D12DDICAPS_TYPE_TEXTURE_LAYOUT_SETS, 20, 0, 1, 0 },
   { D3D12DDICAPS_TYPE_0022_CPU_PAGE_TABLE_FALSE_POSITIVES, 4, 1, 0, 0 },
   { D3D12DDICAPS_TYPE_OPTIONS_0102, 16, 0, 0, 0 },
};

/* 按一步的类型与大小查一次能力，pInfo 按头文件的说明给。 */
static HRESULT
fake_rt_query_caps(struct d3d12_fake_rt *rt, D3D12DDI_HADAPTER hAdapter,
                   const struct fake_rt_caps_step *step, unsigned char *buf)
{
   D3D12DDIARG_GETCAPS caps;
   UINT node = 0;
   UINT layout_set[2];
   UINT count;
   D3D12DDI_SHADER_MODEL models[2];

   memset(buf, 0, step->size);
   memset(&caps, 0, sizeof(caps));
   caps.Type = step->type;
   caps.pData = buf;
   caps.DataSize = step->size;
   if (step->info_node) {
      caps.pInfo = &node;
   } else if (step->info_layout_set) {
      layout_set[0] = (UINT)D3D12DDI_TL_ROW_MAJOR;
      layout_set[1] = (UINT)D3D12DDI_FUNCUNIT_COMBINED;
      caps.pInfo = layout_set;
   } else if (step->shader_models) {
      /* 1012 的两次：先问个数（容量 0、无数组），再取数组。 */
      D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 *data =
         (D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 *)buf;
      HRESULT hr;

      count = 0;
      data->pNumShaderModelsSupported = &count;
      data->pShaderModelsSupported = NULL;
      hr = rt->funcs.pfnGetCaps(hAdapter, &caps);
      if (FAILED(hr))
         return hr;
      memset(buf, 0, step->size);
      memset(&caps, 0, sizeof(caps));
      caps.Type = step->type;
      caps.pData = buf;
      caps.DataSize = step->size;
      count = (UINT)(sizeof(models) / sizeof(models[0]));
      data->pNumShaderModelsSupported = &count;
      data->pShaderModelsSupported = models;
   }
   return rt->funcs.pfnGetCaps(hAdapter, &caps);
}

/* 填四张必需的 DDI 表（开发板实测的表类型与大小：设备核心 992、命令列表 600、
 * 命令队列 56、扩展特性 32）。 */
static void
fake_rt_fill_tables(struct d3d12_fake_rt *rt, D3D12DDI_HADAPTER hAdapter,
                    D3D12DDI_DEVICE_FUNCS_CORE_0109 *device_table,
                    D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 *command_list_table,
                    D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 *command_queue_table,
                    D3D12DDI_EXTENDED_FEATURES_FUNCS_0096 *extended_features,
                    HRESULT *fill_device_core, HRESULT *fill_command_list,
                    HRESULT *fill_command_queue,
                    HRESULT *fill_extended_features)
{
   D3D12DDI_HRTTABLE hrt;

   memset(&hrt, 0, sizeof(hrt));
   memset(device_table, 0, sizeof(*device_table));
   hrt.handle = device_table;
   *fill_device_core = rt->funcs.pfnFillDDITable(
      hAdapter, D3D12DDI_TABLE_TYPE_DEVICE_CORE, device_table,
      sizeof(*device_table), 0, hrt);

   memset(&hrt, 0, sizeof(hrt));
   memset(command_list_table, 0, sizeof(*command_list_table));
   hrt.handle = command_list_table;
   *fill_command_list = rt->funcs.pfnFillDDITable(
      hAdapter, D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D, command_list_table,
      sizeof(*command_list_table), 0, hrt);

   memset(&hrt, 0, sizeof(hrt));
   memset(command_queue_table, 0, sizeof(*command_queue_table));
   hrt.handle = command_queue_table;
   *fill_command_queue = rt->funcs.pfnFillDDITable(
      hAdapter, D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D, command_queue_table,
      sizeof(*command_queue_table), 0, hrt);

   memset(&hrt, 0, sizeof(hrt));
   memset(extended_features, 0, sizeof(*extended_features));
   hrt.handle = extended_features;
   *fill_extended_features = rt->funcs.pfnFillDDITable(
      hAdapter, D3D12DDI_TABLE_TYPE_0096_EXTENDED_FEATURES, extended_features,
      sizeof(*extended_features), 0, hrt);
}

void
d3d12_fake_rt_walk(struct d3d12_fake_rt *rt, UINT create_loops,
                   int close_before_destroy, struct d3d12_fake_rt_walk *out)
{
   D3D12DDIARG_OPENADAPTER open_args;
   D3D12DDIARG_GETCAPS caps;
   D3D12DDI_3DPIPELINESUPPORT1_DATA_0081 pipeline;
   D3D12DDI_DEVICE_FUNCS_CORE_0109 device_table;
   D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 command_list_table;
   D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 command_queue_table;
   D3D12DDI_EXTENDED_FEATURES_FUNCS_0096 extended_features_table;
   D3D12DDI_TABLE_REQUEST request;
   D3D12DDIARG_CALCPRIVATEDEVICESIZE calc;
   D3D12DDI_HDEVICE hdevice;
   UINT64 versions[16];
   UINT32 entries;
   UINT32 table_entries;
   UINT32 feature_count;
   UINT node_map[2];
   unsigned char caps_buf[128];
   void *priv = NULL;
   SIZE_T priv_size = 0;
   UINT i;
   size_t k;

   memset(out, 0, sizeof(*out));
   out->create_first_fail = S_OK;

   out->open_adapter = d3d12_fake_rt_open(rt, &open_args);
   if (out->open_adapter != S_OK || !open_args.hAdapter.pDrvPrivate) {
      out->get_versions_count = E_FAIL;
      out->get_versions_fetch = E_FAIL;
      out->get_optional_tables = E_FAIL;
      out->get_caps_pipeline = E_FAIL;
      out->create_device = E_FAIL;
      out->fill_device_core = E_FAIL;
      out->fill_command_list = E_FAIL;
      out->fill_command_queue = E_FAIL;
      out->fill_extended_features = E_FAIL;
      out->call_extended_features = E_FAIL;
      out->query_node_map = E_FAIL;
      out->create_first_fail = E_FAIL;
      out->close_adapter = E_FAIL;
      return;
   }

   /* 能力查询 1074：输入取运行时的最高等级 12_2，输出应不高于它。开发板上这
    * 一次在版本协商之前。 */
   memset(&pipeline, 0, sizeof(pipeline));
   pipeline.HighestRuntimeSupportedFeatureLevel =
      D3D12DDI_3DPIPELINELEVEL_12_2;
   memset(&caps, 0, sizeof(caps));
   caps.Type = D3D12DDICAPS_TYPE_0081_3DPIPELINESUPPORT1;
   caps.pData = &pipeline;
   caps.DataSize = sizeof(pipeline);
   out->get_caps_pipeline = rt->funcs.pfnGetCaps(open_args.hAdapter, &caps);
   out->pipeline_level =
      (UINT)pipeline.MaximumDriverSupportedFeatureLevel;

   /* 版本协商：先问个数，再取数组（长度 16，够报告表的九档）。 */
   out->version_count = 0;
   out->get_versions_count = rt->funcs.pfnGetSupportedVersions(
      open_args.hAdapter, &out->version_count, NULL);

   entries = (UINT32)(sizeof(versions) / sizeof(versions[0]));
   memset(versions, 0, sizeof(versions));
   out->get_versions_fetch = rt->funcs.pfnGetSupportedVersions(
      open_args.hAdapter, &entries, versions);
   /* 取回的版本值取报告表里最后一项：此处的 walk 模拟开发板上的运行时，后者
    * 只认得最低一档（0110），驱动多报时它仍选这一档。 */
   out->version_fetched =
      (out->get_versions_fetch == S_OK && entries >= 1)
         ? versions[entries - 1]
         : 0;

   /* 设备：大小问驱动（成功不写日志），私有内存由运行时分配。入参取开发板
    * 实测值。第一个设备走完整次序，其余设备只建拆。 */
   memset(&calc, 0, sizeof(calc));
   calc.Interface = 0x000C0050; /* 开发板实测 */
   calc.Version = 0x006E0000;   /* 开发板实测 */
   calc.Flags = 0;              /* 开发板实测 */
   out->calc_device_size =
      rt->funcs.pfnCalcPrivateDeviceSize(open_args.hAdapter, &calc);
   priv_size = out->calc_device_size;
   out->create_loops = create_loops;

   if (priv_size < sizeof(struct d3d12_device)) {
      /* 驱动回了 0 或小于设备对象的大小，按建设备失败记录，不做写入。 */
      out->create_device = E_FAIL;
      out->create_first_fail = E_FAIL;
      out->close_adapter = rt->funcs.pfnCloseAdapter(open_args.hAdapter);
      out->live_after = d3d12_device_live_count();
      return;
   }
   out->create_device =
      fake_rt_create_device(rt, open_args.hAdapter, priv_size, &priv);
   if (FAILED(out->create_device)) {
      out->create_first_fail = out->create_device;
      out->close_adapter = rt->funcs.pfnCloseAdapter(open_args.hAdapter);
      out->live_after = d3d12_device_live_count();
      return;
   }
   out->create_ok = 1;
   out->live_after_create = d3d12_device_live_count();

   /* 建设备之后的 11 类能力查询（1012 两次：先问个数再取数组）。 */
   for (k = 0; k < sizeof(fake_rt_core_caps) / sizeof(fake_rt_core_caps[0]);
        k++) {
      out->caps_type_after_create[k] = fake_rt_core_caps[k].type;
      out->get_caps_after_create[k] = fake_rt_query_caps(
         rt, open_args.hAdapter, &fake_rt_core_caps[k], caps_buf);
   }

   /* 可选表：运行时按需要问，本驱动回 0 张。 */
   table_entries = 0;
   memset(&request, 0, sizeof(request));
   out->get_optional_tables = rt->funcs.pfnGetOptionalDDITables(
      open_args.hAdapter, &table_entries, &request);

   /* 四张必需的 DDI 表：表类型与大小取开发板实测值。核心级这一路运行时没有
    * 要 DXGI 表（30a 第 35～38 行只有 0、1、2、27 四张）。 */
   fake_rt_fill_tables(rt, open_args.hAdapter, &device_table,
                       &command_list_table, &command_queue_table,
                       &extended_features_table, &out->fill_device_core,
                       &out->fill_command_list, &out->fill_command_queue,
                       &out->fill_extended_features);

   /* 运行时填完 27 号表立即调扩展特性 0096 的查询。 */
   feature_count = 7;
   memset(&hdevice, 0, sizeof(hdevice));
   hdevice.pDrvPrivate = priv;
   out->call_extended_features =
      extended_features_table.pfnGetSupportedExtendedFeatures(
         hdevice, (D3D12DDI_FEATURE_0020)0, &feature_count, NULL);

   /* 取表之后：1005、1062、1067，随后是节点映射，再是 1002、1003、1059、1082。 */
   for (k = 0; k < 3; k++) {
      out->caps_type_post_table[k] = fake_rt_post_caps[k].type;
      out->get_caps_post_table[k] = fake_rt_query_caps(
         rt, open_args.hAdapter, &fake_rt_post_caps[k], caps_buf);
   }

   /* 节点映射：1 个物理适配器，数组写满后 pMap[0] 是节点号 0（假运行时把节点号
    * 写进调用方的数组）。 */
   out->node_map_count = 1;
   node_map[0] = 0xdeadbeef;
   node_map[1] = 0xdeadbeef;
   device_table.pfnQueryNodeMap(hdevice, out->node_map_count, node_map);
   out->node_map_value = node_map[0];
   out->query_node_map = node_map[0] == 0 ? S_OK : E_FAIL;

   for (k = 3; k < sizeof(fake_rt_post_caps) / sizeof(fake_rt_post_caps[0]);
        k++) {
      out->caps_type_post_table[k] = fake_rt_post_caps[k].type;
      out->get_caps_post_table[k] = fake_rt_query_caps(
         rt, open_args.hAdapter, &fake_rt_post_caps[k], caps_buf);
   }

   /* 销毁第一个设备；其余设备只建拆。close_before_destroy 时先关适配器再销
    * 毁：设备对象不经过适配器，销毁同样完成，存活设备数回到 0。 */
   if (close_before_destroy) {
      out->close_adapter = rt->funcs.pfnCloseAdapter(open_args.hAdapter);
      fake_rt_destroy_device(rt, priv);
      priv = NULL;
   } else {
      fake_rt_destroy_device(rt, priv);
      priv = NULL;
      for (i = 1; i < create_loops; i++) {
         HRESULT hr = fake_rt_create_device(rt, open_args.hAdapter, priv_size,
                                            &priv);

         if (FAILED(hr)) {
            if (out->create_first_fail == S_OK)
               out->create_first_fail = hr;
            continue;
         }
         out->create_ok++;
         fake_rt_destroy_device(rt, priv);
         priv = NULL;
      }
      out->close_adapter = rt->funcs.pfnCloseAdapter(open_args.hAdapter);
   }

   out->live_after = d3d12_device_live_count();
}

/* ---- 通用级加只计算这一条路 ------------------------------------------------ */

/* 建设备之后的九次能力查询：类型与大小取开发板实测值。 */
static const struct {
   D3D12DDICAPS_TYPE type;
   UINT size;
} fake_rt_generic_caps[] = {
   { D3D12DDICAPS_TYPE_D3D12_OPTIONS, 124 },
   { D3D12DDICAPS_TYPE_OPTIONS_0090, 4 },
   { D3D12DDICAPS_TYPE_OPTIONS_0091, 16 },
   { D3D12DDICAPS_TYPE_OPTIONS_0093, 8 },
   { D3D12DDICAPS_TYPE_OPTIONS_0098, 4 },
   { D3D12DDICAPS_TYPE_OPTIONS_0101, 4 },
   { D3D12DDICAPS_TYPE_OPTIONS1_0103, 4 },
   { D3D12DDICAPS_TYPE_OPTIONS_0109, 4 },
   { D3D12DDICAPS_TYPE_OPTIONS_0110, 4 },
};

void
d3d12_fake_rt_walk_generic(struct d3d12_fake_rt *rt,
                           struct d3d12_fake_rt_walk_generic *out)
{
   D3D12DDIARG_OPENADAPTER open_args;
   D3D12DDIARG_GETCAPS caps;
   D3D12DDI_3DPIPELINESUPPORT1_DATA_0081 pipeline;
   D3D12DDI_DEVICE_FUNCS_CORE_0109 device_table;
   D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 command_list_table;
   D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 command_queue_table;
   D3D12DDI_EXTENDED_FEATURES_FUNCS_0096 extended_features_table;
   D3D12DDI_TABLE_REQUEST request;
   D3D12DDIARG_CALCPRIVATEDEVICESIZE calc;
   D3D12DDI_HDEVICE hdevice;
   UINT64 versions[16];
   UINT32 entries;
   UINT32 table_entries;
   UINT32 feature_count;
   UINT node_map[2];
   unsigned char caps_buf[128];
   void *priv = NULL;
   SIZE_T priv_size = 0;
   size_t i, k;

   memset(out, 0, sizeof(*out));

   out->open_adapter = d3d12_fake_rt_open(rt, &open_args);
   if (out->open_adapter != S_OK || !open_args.hAdapter.pDrvPrivate) {
      out->get_caps_pipeline = E_FAIL;
      out->get_versions_count = E_FAIL;
      out->get_versions_fetch = E_FAIL;
      out->create_device = E_FAIL;
      out->get_optional_tables = E_FAIL;
      out->fill_device_core = E_FAIL;
      out->fill_command_list = E_FAIL;
      out->fill_command_queue = E_FAIL;
      out->fill_extended_features = E_FAIL;
      out->call_extended_features = E_FAIL;
      out->check_format_support = E_FAIL;
      out->query_node_map = E_FAIL;
      out->close_adapter = E_FAIL;
      return;
   }

   /* 能力查询 1074：输入取运行时的最高等级 12_2。 */
   memset(&pipeline, 0, sizeof(pipeline));
   pipeline.HighestRuntimeSupportedFeatureLevel =
      D3D12DDI_3DPIPELINELEVEL_12_2;
   memset(&caps, 0, sizeof(caps));
   caps.Type = D3D12DDICAPS_TYPE_0081_3DPIPELINESUPPORT1;
   caps.pData = &pipeline;
   caps.DataSize = sizeof(pipeline);
   out->get_caps_pipeline = rt->funcs.pfnGetCaps(open_args.hAdapter, &caps);
   out->pipeline_level = (UINT)pipeline.MaximumDriverSupportedFeatureLevel;

   /* 版本协商：先问个数，再取数组（长度 16，够报告表的九档）。 */
   out->version_count = 0;
   out->get_versions_count = rt->funcs.pfnGetSupportedVersions(
      open_args.hAdapter, &out->version_count, NULL);

   entries = (UINT32)(sizeof(versions) / sizeof(versions[0]));
   memset(versions, 0, sizeof(versions));
   out->get_versions_fetch = rt->funcs.pfnGetSupportedVersions(
      open_args.hAdapter, &entries, versions);
   /* 取回的版本值取报告表里最后一项：此处的 walk 模拟开发板上的运行时，后者
    * 只认得最低一档（0110），驱动多报时它仍选这一档。 */
   out->version_fetched =
      (out->get_versions_fetch == S_OK && entries >= 1)
         ? versions[entries - 1]
         : 0;

   /* 建设备：大小问驱动，私有内存由运行时分配。 */
   memset(&calc, 0, sizeof(calc));
   calc.Interface = 0x000C0050; /* 开发板实测 */
   calc.Version = 0x006E0000;   /* 开发板实测 */
   calc.Flags = 0;              /* 开发板实测 */
   priv_size = rt->funcs.pfnCalcPrivateDeviceSize(open_args.hAdapter, &calc);
   if (priv_size < sizeof(struct d3d12_device)) {
      out->create_device = E_FAIL;
      out->close_adapter = rt->funcs.pfnCloseAdapter(open_args.hAdapter);
      out->live_after = d3d12_device_live_count();
      return;
   }
   out->create_device =
      fake_rt_create_device(rt, open_args.hAdapter, priv_size, &priv);
   if (FAILED(out->create_device)) {
      out->close_adapter = rt->funcs.pfnCloseAdapter(open_args.hAdapter);
      out->live_after = d3d12_device_live_count();
      return;
   }
   out->live_after_create = d3d12_device_live_count();

   /* 建设备之后的九次能力查询：到 1088 为止，不再查 1004。 */
   for (i = 0; i < sizeof(fake_rt_generic_caps) / sizeof(fake_rt_generic_caps[0]);
        i++) {
      memset(caps_buf, 0, sizeof(caps_buf));
      memset(&caps, 0, sizeof(caps));
      caps.Type = fake_rt_generic_caps[i].type;
      caps.pData = caps_buf;
      caps.DataSize = fake_rt_generic_caps[i].size;
      out->caps_type_after_create[i] = fake_rt_generic_caps[i].type;
      out->get_caps_after_create[i] =
         rt->funcs.pfnGetCaps(open_args.hAdapter, &caps);
   }

   /* 可选表：运行时按需要问，本驱动回 0 张。 */
   table_entries = 0;
   memset(&request, 0, sizeof(request));
   out->get_optional_tables = rt->funcs.pfnGetOptionalDDITables(
      open_args.hAdapter, &table_entries, &request);

   /* 四张表：设备核心、命令列表、命令队列与扩展特性；表大小取开发板实测值。 */
   fake_rt_fill_tables(rt, open_args.hAdapter, &device_table,
                       &command_list_table, &command_queue_table,
                       &extended_features_table, &out->fill_device_core,
                       &out->fill_command_list, &out->fill_command_queue,
                       &out->fill_extended_features);

   /* 运行时填完 27 号表立即调扩展特性 0096 的查询。 */
   feature_count = 7;
   memset(&hdevice, 0, sizeof(hdevice));
   hdevice.pDrvPrivate = priv;
   out->call_extended_features =
      extended_features_table.pfnGetSupportedExtendedFeatures(
         hdevice, (D3D12DDI_FEATURE_0020)0, &feature_count, NULL);

   /* 1005（40b 第 41 行），随后通用级多调一次格式支持（第 43 行）：输出按
    * "不支持"写出 0。 */
   memset(caps_buf, 0, sizeof(caps_buf));
   memset(&caps, 0, sizeof(caps));
   caps.Type = D3D12DDICAPS_TYPE_ARCHITECTURE_INFO;
   caps.pData = caps_buf;
   caps.DataSize = 4;
   out->get_caps_after_1005 = rt->funcs.pfnGetCaps(open_args.hAdapter, &caps);

   out->check_format_flags = 0xdeadbeef;
   device_table.pfnCheckFormatSupport(hdevice, DXGI_FORMAT_R8G8B8A8_UNORM,
                                      &out->check_format_flags);
   out->check_format_support =
      out->check_format_flags == 0 ? S_OK : E_FAIL;

   /* 1062、1067（40b 第 44～47 行），随后是节点映射（第 48 行）。 */
   for (k = 1; k < 3; k++) {
      out->caps_type_post_table[k - 1] = fake_rt_post_caps[k].type;
      out->get_caps_post_table[k - 1] = fake_rt_query_caps(
         rt, open_args.hAdapter, &fake_rt_post_caps[k], caps_buf);
   }

   /* 节点映射：1 个物理适配器，数组写满后 pMap[0] 是节点号 0。 */
   out->node_map_count = 1;
   node_map[0] = 0xdeadbeef;
   node_map[1] = 0xdeadbeef;
   device_table.pfnQueryNodeMap(hdevice, out->node_map_count, node_map);
   out->node_map_value = node_map[0];
   out->query_node_map = node_map[0] == 0 ? S_OK : E_FAIL;

   /* 1002、1003、1059、1082（40b 第 49～56 行）。 */
   for (k = 3; k < sizeof(fake_rt_post_caps) / sizeof(fake_rt_post_caps[0]);
        k++) {
      out->caps_type_post_table[k - 1] = fake_rt_post_caps[k].type;
      out->get_caps_post_table[k - 1] = fake_rt_query_caps(
         rt, open_args.hAdapter, &fake_rt_post_caps[k], caps_buf);
   }

   /* 销毁设备并关闭适配器。 */
   fake_rt_destroy_device(rt, priv);
   out->close_adapter = rt->funcs.pfnCloseAdapter(open_args.hAdapter);
   out->live_after = d3d12_device_live_count();
}

/* ---- 供根签名等用例建出的设备 ------------------------------------------------
 * 静态采样器集合要经设备的按架构函数表编码，并经后端表建外部集合：PC 上没有本
 * 驱动的适配器，这里用假运行时与调用方装好的后端表（d3d12_fake_backend_install
 * 先装）把五步建全。设备对象与假运行时就地放在这里，进程内只有一台，重复调用
 * 返回同一台。映射的可写开关由调用方按用例需要设置。 */

static struct d3d12_fake_rt d3d12_fake_rt_test_rt;
static struct d3d12_device d3d12_fake_rt_test_dev;
static int d3d12_fake_rt_test_live;

struct d3d12_device *
d3d12_fake_rt_test_device(void)
{
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HADAPTER hAdapter;
   D3D12DDI_HDEVICE hDevice;

   if (d3d12_fake_rt_test_live)
      return &d3d12_fake_rt_test_dev;

   d3d12_fake_rt_init(&d3d12_fake_rt_test_rt);
   memset(&d3d12_fake_rt_test_dev, 0, sizeof(d3d12_fake_rt_test_dev));
   memset(&hAdapter, 0, sizeof(hAdapter));
   hAdapter.pDrvPrivate = (void *)0x55667788;

   memset(&args, 0, sizeof(args));
   args.hRTDevice.handle = &d3d12_fake_rt_test_rt;
   args.Interface = 0x000C0050;
   args.Version = 0x006E0000;
   args.pKTCallbacks = &d3d12_fake_rt_test_rt.kt_cbs;
   args.hDrvDevice.pDrvPrivate = &d3d12_fake_rt_test_dev;
   args.p12UMCallbacks_0062 = &d3d12_fake_rt_test_rt.um_cbs;
   args.Flags = D3D12DDI_CREATE_DEVICE_FLAG_NONE;
   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = &d3d12_fake_rt_test_dev;
   if (FAILED(d3d12_device_create(hAdapter, &args))) {
      fprintf(stderr, "FAIL: cannot create the fake rt test device\n");
      return NULL;
   }
   d3d12_fake_rt_test_live = 1;
   return &d3d12_fake_rt_test_dev;
}

void
d3d12_fake_rt_test_device_release(void)
{
   D3D12DDI_HDEVICE hDevice;

   if (!d3d12_fake_rt_test_live)
      return;
   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = &d3d12_fake_rt_test_dev;
   d3d12_device_destroy(hDevice);
   d3d12_fake_rt_test_live = 0;
}
