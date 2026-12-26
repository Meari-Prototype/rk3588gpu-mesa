/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 内存区的实现（模块文档 rk3588gpu-win/docs/d3d12/memory/ 与
 * rk3588gpu-win/docs/d3d12/loading/ddi-tables/）。
 *
 * 本文件实现 memory 一区的设备核心表项：堆与资源的
 * pfnCalcPrivateHeapAndResourceSizes、pfnCreateHeapAndResource、
 * pfnDestroyHeapAndResource、pfnMapHeap 与 pfnUnmapHeap，以及应用级驻留与逐出的
 * pfnMakeResident 与 pfnEvict、让出与收回的 pfnOfferResources 与
 * pfnReclaimResources。堆对象与它的分配、导入、收尾与映射在
 * d3d12_heap.c；缓冲对象与它的建立、销毁在 d3d12_resource.c；驻留、逐出、让出与
 * 收回的对象换算与核心层回调在 d3d12_residency.c。本文件只做入口的参数核对、两种
 * 用法的分派与按区填表。
 *
 * pfnCreateHeapAndResource 有三种用法：堆描述与资源描述都非空（堆与资源一起
 * 建：应用建提交资源，或建 ID3D12Heap 时运行时连带建一块覆盖整个堆的缓冲）、
 * 只有堆描述（建堆）、只有资源描述（在已有堆上放置）。一起建时先建堆（放缓冲
 * 的堆同时在整块内存上建 VkBuffer，d3d12_heap_create_runtime），再在偏移 0 上建
 * 资源；放置时堆与偏移由资源模块从 hHeap 或
 * ReuseBufferGPUVA.BaseAddress.UMD 取（d3d12_resource_create）。任一步失败按
 * 相反次序收尾：资源失败时拆掉刚建的堆（放置不改变已有的堆），堆失败时没有
 * 可收的东西。
 *
 * 清除值只对纹理有意义，缓冲忽略它。受保护资源会话不支持，非空时不论只建堆
 * 还是建资源，都在建堆之前拒绝；资源模块不查这一项。
 *
 * 按给定 GPU 地址重建时，地址来自资源描述的 CreateAtVirtualAddress（堆描述没有
 * 地址字段）：资源类型不是缓冲时在这里拒绝；资源是缓冲且堆描述非空时把堆建在
 * 这个地址上（d3d12_heap_create_runtime_at）；堆描述为空（放置缓冲）时由资源入口
 * 在解析出堆与偏移之后核对地址。地址为 0 的调用与加入重建之前逐字节相同。
 *
 * 共享描述在建堆之前算一次（d3d12_shared.h）：运行时建的每个堆与提交资源都带
 * 资源级私有数据（头部 56 字节加描述块 152 字节），另一进程的 D3D12 用户态驱动
 * 或 D3D 用户态驱动据此打开。计划不算的调用（放置资源、驱动自建的堆、PRIMARY
 * 堆）照原样传空分配附加项，两级私有数据、私有标志与分配大小逐字节不变。算不出
 * 计划时在建分配之前写原因并拒绝，运行时的堆私有内存清成零值，运行时后续的拆
 * 除调用不动作。
 *
 * 打开的两个表项（pfnCalcPrivateOpenedHeapAndResourceSizes 与
 * pfnOpenHeapAndResource）在本文件只做两件事：入参行与受保护会话、堆私有内存的
 * 拒绝；按不可信的两级私有数据还原描述、由借来的分配建堆、在偏移 0 上建缓冲都在
 * d3d12_shared.c。打开的分配不归本进程，销毁只放内存对象。
 *
 * 文档：D12-MEM
 */

#include "d3d12_ddi_areas.h"

#include <stdio.h>
#include <string.h>

#include "d3d12_heap.h"
#include "d3d12_heap_rules.h"
#include "d3d12_log.h"
#include "d3d12_present_rules.h"
#include "d3d12_residency.h"
#include "d3d12_resource.h"
#include "d3d12_shared.h"
#include "kmod/pan_wddm_keylog.h" /* 建堆失败回滚的释放原因 */

/* ---- 两个入口的入参行 -------------------------------------------------------
 *
 * pfnCalcPrivateHeapAndResourceSizes 与 pfnCreateHeapAndResource 每次调用写一行
 * 全部入参：进程里第一次写成关键行，之后只在详细开关打开时写。拒绝行只写第一
 * 个不合格的字段；运行时这一次调用的用意（只建堆、提交资源还是放置资源，堆的
 * 大小从哪里来）要看两份描述的全部字段才判断得出。行的格式见模块文档
 * memory/heaps/reference.md 的"日志行"。 */

/* 一份描述的文本的容量：地址、七个字段、重建用的地址与分隔符。 */
#define D3D12_MEMORY_ARGS_TEXT_SIZE (D3D12_HEAP_DESC_TEXT_SIZE + 80)

/* 堆描述一段："<地址> ByteSize=… …"；描述为空时只写 "NULL"。 */
static const char *
d3d12_memory_heap_desc_text(const D3D12DDIARG_CREATEHEAP_0001 *desc, char *buf,
                            size_t size)
{
   char fields[D3D12_HEAP_DESC_TEXT_SIZE];

   if (desc == NULL)
      snprintf(buf, size, "NULL");
   else
      snprintf(buf, size, "%p %s", (const void *)desc,
               d3d12_heap_desc_text(desc, fields, sizeof(fields)));
   return buf;
}

/* 资源描述一段："<地址> ResourceType=<n> Width=<十进制> Flags=0x<x>
 * Layout=<n>"；描述为空时只写 "NULL"。重建（抓帧回放）时另写
 * " CreateAtVirtualAddress=0x<x>"：地址为 0 的普通调用不写这一段，日志行与加入
 * 重建之前逐字节相同。 */
static const char *
d3d12_memory_resource_desc_text(const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                                char *buf, size_t size)
{
   if (desc == NULL)
      snprintf(buf, size, "NULL");
   else if (desc->CreateAtVirtualAddress != 0)
      snprintf(buf, size,
               "%p ResourceType=%u Width=%llu Flags=0x%x Layout=%u "
               "CreateAtVirtualAddress=0x%llx",
               (const void *)desc, (unsigned)desc->ResourceType,
               (unsigned long long)desc->Width, (unsigned)desc->Flags,
               (unsigned)desc->Layout,
               (unsigned long long)desc->CreateAtVirtualAddress);
   else
      snprintf(buf, size, "%p ResourceType=%u Width=%llu Flags=0x%x Layout=%u",
               (const void *)desc, (unsigned)desc->ResourceType,
               (unsigned long long)desc->Width, (unsigned)desc->Flags,
               (unsigned)desc->Layout);
   return buf;
}

/* 受保护资源会话一段：地址，或 "NULL"。 */
static const char *
d3d12_memory_session_text(D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session,
                          char *buf, size_t size)
{
   if (session.pDrvPrivate == NULL)
      snprintf(buf, size, "NULL");
   else
      snprintf(buf, size, "%p", session.pDrvPrivate);
   return buf;
}

static void
d3d12_memory_log_calc_args(
   const D3D12DDIARG_CREATEHEAP_0001 *pHeapDesc,
   const D3D12DDIARG_CREATERESOURCE_0109 *pResourceDesc,
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 hProtectedResourceSession)
{
   static const char fmt[] =
      "pfnCalcPrivateHeapAndResourceSizes: args: heap desc %s; resource desc "
      "%s; protected session %s";
   char heap[D3D12_MEMORY_ARGS_TEXT_SIZE];
   char resource[D3D12_MEMORY_ARGS_TEXT_SIZE];
   char session[32];
   int key_line;

   /* 入参行按 d3d12_log_first 的规则写：第一次写关键行，之后只在详细开关下写；
    * 先判再组织参数，不写时不把两份描述写成文本。 */
   if (!d3d12_log_first_wanted("pfnCalcPrivateHeapAndResourceSizes", "args",
                               &key_line))
      return;

   d3d12_memory_heap_desc_text(pHeapDesc, heap, sizeof(heap));
   d3d12_memory_resource_desc_text(pResourceDesc, resource, sizeof(resource));
   d3d12_memory_session_text(hProtectedResourceSession, session,
                             sizeof(session));
   if (key_line)
      d3d12_log(fmt, heap, resource, session);
   else
      d3d12_log_verbose(fmt, heap, resource, session);
}

static void
d3d12_memory_log_create_args(
   const D3D12DDIARG_CREATEHEAP_0001 *pHeapDesc, D3D12DDI_HRTRESOURCE hRTHeap,
   const D3D12DDIARG_CREATERESOURCE_0109 *pResourceDesc,
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 hProtectedResourceSession,
   D3D12DDI_HRESOURCE hResource)
{
   static const char fmt[] =
      "pfnCreateHeapAndResource: args: heap desc %s; hRTHeap=%p; resource desc "
      "%s; hResource=%p; protected session %s";
   char heap[D3D12_MEMORY_ARGS_TEXT_SIZE];
   char resource[D3D12_MEMORY_ARGS_TEXT_SIZE];
   char session[32];
   int key_line;

   if (!d3d12_log_first_wanted("pfnCreateHeapAndResource", "args", &key_line))
      return;

   d3d12_memory_heap_desc_text(pHeapDesc, heap, sizeof(heap));
   d3d12_memory_resource_desc_text(pResourceDesc, resource, sizeof(resource));
   d3d12_memory_session_text(hProtectedResourceSession, session,
                             sizeof(session));
   if (key_line)
      d3d12_log(fmt, heap, hRTHeap.handle, resource, hResource.pDrvPrivate,
                session);
   else
      d3d12_log_verbose(fmt, heap, hRTHeap.handle, resource,
                        hResource.pDrvPrivate, session);
}

/* pfnCalcPrivateHeapAndResourceSizes：堆描述与资源描述各自非空时回答对应对象的
 * 大小。堆描述为空是在已有堆上放置资源，此时没有堆对象要建，堆部分返回 0；资源
 * 描述为空是只建堆，资源部分返回 0。 */
static D3D12DDI_HEAP_AND_RESOURCE_SIZES APIENTRY
d3d12_memory_calc_private_sizes(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATEHEAP_0001 *pHeapDesc,
   const D3D12DDIARG_CREATERESOURCE_0109 *pResourceDesc,
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 hProtectedResourceSession)
{
   D3D12DDI_HEAP_AND_RESOURCE_SIZES sizes;

   (void)hDevice;

   d3d12_memory_log_calc_args(pHeapDesc, pResourceDesc,
                              hProtectedResourceSession);

   sizes.Heap = pHeapDesc != NULL ? d3d12_heap_private_size() : 0;
   sizes.Resource = pResourceDesc != NULL ? d3d12_resource_private_size() : 0;
   return sizes;
}

/* pfnCreateHeapAndResource：有资源描述时先在入口处把资源的私有内存清零（资源
 * 对象只在这里清零一次），任一步失败（含受保护会话的拒绝与建堆失败）之后
 * 运行时再调 pfnDestroyHeapAndResource 时资源对象是零值，不会拿未初始化的字段
 * 去拆资源。只建堆的调用没有资源私有内存，不清零。 */
static HRESULT APIENTRY
d3d12_memory_create_heap_and_resource(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATEHEAP_0001 *pHeapDesc,
   D3D12DDI_HHEAP hHeap,
   D3D12DDI_HRTRESOURCE hRTHeap,
   const D3D12DDIARG_CREATERESOURCE_0109 *pResourceDesc,
   const D3D12DDI_CLEAR_VALUES *pClearValues,
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 hProtectedResourceSession,
   D3D12DDI_HRESOURCE hResource)
{
   HRESULT hr;
   struct d3d12_shared_plan shared_plan;

   (void)pClearValues;

   d3d12_memory_log_create_args(pHeapDesc, hRTHeap, pResourceDesc,
                                hProtectedResourceSession, hResource);

   if (pResourceDesc != NULL && hResource.pDrvPrivate != NULL)
      memset(hResource.pDrvPrivate, 0, d3d12_resource_private_size());

   if (hProtectedResourceSession.pDrvPrivate != NULL) {
      D3D12_LOG_ONCE("protected resource session",
                     "pfnCreateHeapAndResource: invalid argument: "
                     "hProtectedResourceSession=%p is not supported, return "
                     "E_INVALIDARG (0x80070057)",
                     hProtectedResourceSession.pDrvPrivate);
      return E_INVALIDARG;
   }

   if (pHeapDesc == NULL && pResourceDesc == NULL) {
      D3D12_LOG_ONCE("no heap and no resource",
                     "pfnCreateHeapAndResource: heap desc is NULL and resource "
                     "desc is NULL, there is nothing to create, return "
                     "E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }

   /* 按给定 GPU 地址重建（能力 1087 报 TIER_1 之后运行时开始交非 0 地址）：地址
    * 只在资源描述的 CreateAtVirtualAddress 里（堆描述没有地址字段）。判定次序
    * 固定，且都在建共享计划与建堆之前：资源类型不是缓冲时拒绝——纹理不能按给定
    * 地址建；是缓冲时，堆描述非空（提交缓冲，或应用建 ID3D12Heap 时连带建的覆盖
    * 整个堆的缓冲）就把堆建在这个地址上，堆描述为空（放置缓冲）则在资源入口解析
    * 出堆与偏移之后核对"堆的地址加偏移等于给定地址"。地址的对齐与地址堆范围由
    * 建堆入口的 d3d12_heap_create_at_check 判，这里只见得到资源描述。
    *
    * 拒绝时把运行时的堆私有内存清成零值：运行时随后若调
    * pfnDestroyHeapAndResource，零值让它不拿未初始化的字段去拆。 */
   if (pResourceDesc != NULL && pResourceDesc->CreateAtVirtualAddress != 0) {
      uint64_t create_at = pResourceDesc->CreateAtVirtualAddress;

      if (pResourceDesc->ResourceType != D3D12DDI_RT_BUFFER) {
         char heap_text[D3D12_MEMORY_ARGS_TEXT_SIZE];

         D3D12_LOG_ONCE(
            "create at a non-buffer resource",
            "pfnCreateHeapAndResource: invalid argument: "
            "CreateAtVirtualAddress=0x%016llx is set on a resource of type %u; "
            "only heaps and buffers can be created at a given GPU virtual "
            "address, heap desc %s, hResource=%p, return E_INVALIDARG "
            "(0x80070057)",
            create_at, (unsigned)pResourceDesc->ResourceType,
            d3d12_memory_heap_desc_text(pHeapDesc, heap_text,
                                        sizeof(heap_text)),
            hResource.pDrvPrivate);
         if (hHeap.pDrvPrivate != NULL)
            memset(hHeap.pDrvPrivate, 0, d3d12_heap_private_size());
         return E_INVALIDARG;
      }

      d3d12_log("pfnCreateHeapAndResource: create at GPU VA 0x%016llx size "
                "0x%016llx (%s), hRTHeap=%p, hResource=%p",
                (unsigned long long)create_at,
                (unsigned long long)(pHeapDesc != NULL
                                        ? d3d12_heap_size_rounded(
                                             pHeapDesc->ByteSize)
                                        : pResourceDesc->Width),
                pHeapDesc != NULL ? "heap" : "placed buffer", hRTHeap.handle,
                hResource.pDrvPrivate);
   }

   /* 共享描述在建堆之前算好：运行时的资源级私有数据要在建内核分配时交给它，
    * 建完再补是来不及的。只建堆、提交资源与一起建三种调用各算一份；放置资源、
    * 驱动自建的堆与 PRIMARY 堆不算（计划为假，后面照原样传空附加项）。 */
   memset(&shared_plan, 0, sizeof(shared_plan));
   if (pHeapDesc != NULL) {
      hr = d3d12_shared_plan_create((struct d3d12_device *)hDevice.pDrvPrivate,
                                    pHeapDesc, hRTHeap, pResourceDesc,
                                    &shared_plan);
      if (FAILED(hr)) {
         /* 这一步之前没有建出堆对象：把运行时的堆私有内存清成零值，运行时在这个
          * 失败之后再调 pfnDestroyHeapAndResource 时不会拿未初始化的字段去拆。 */
         if (hHeap.pDrvPrivate != NULL)
            memset(hHeap.pDrvPrivate, 0, d3d12_heap_private_size());
         return hr;
      }
   }

   if (pHeapDesc != NULL) {
      hr = d3d12_heap_create_runtime_at(
         hDevice, hHeap, hRTHeap, pHeapDesc,
         shared_plan.active ? &shared_plan.extras : NULL,
         pResourceDesc != NULL ? pResourceDesc->CreateAtVirtualAddress : 0);
      if (FAILED(hr))
         return hr;
      if (shared_plan.active)
         d3d12_heap_set_shared((struct d3d12_heap *)hHeap.pDrvPrivate,
                               &shared_plan);
   }

   /* 带 D3D12DDI_HEAP_FLAG_PRIMARY 的堆只放可显示资源，它的分配要带同一次调用
    * 交下的资源描述算出的表面描述（可显示计划），建堆入口因此只校验并记下描述、
    * 分配等资源入口建。没有资源描述时这份分配无法创建：按可显示判定的同一条原因
    * 写一行，拆掉只记了描述的堆（没有分配，不调内核与后端），返回 E_INVALIDARG。
    * 描述本身不合格的堆已在上面按字段拒绝。 */
   if (pHeapDesc != NULL && pResourceDesc == NULL &&
       d3d12_heap_allocation_pending(
          (const struct d3d12_heap *)hHeap.pDrvPrivate)) {
      struct d3d12_displayable_verdict verdict =
         d3d12_displayable_judge(pHeapDesc, NULL);

      D3D12_LOG_ONCE("heap-only PRIMARY",
                     "pfnCreateHeapAndResource: invalid argument: %s=%llu (%s): "
                     "heap Flags=0x%08x ByteSize=%llu, hRTHeap=%p; the heap is "
                     "not created, return E_INVALIDARG (0x80070057)",
                     verdict.error.field, verdict.error.value,
                     verdict.error.reason, (unsigned)pHeapDesc->Flags,
                     (unsigned long long)pHeapDesc->ByteSize, hRTHeap.handle);
      d3d12_heap_set_destroy_reason(hHeap,
                                    PAN_WDDM_KEYLOG_HEAP_DESTROY_ROLLBACK);
      d3d12_heap_destroy(hDevice, hHeap);
      return verdict.error.hr;
   }

   if (pResourceDesc != NULL) {
      hr = d3d12_resource_create(hDevice, hHeap, pResourceDesc,
                                 pHeapDesc != NULL, hResource);
      if (FAILED(hr)) {
         /* 相反次序：缓冲没建成，刚建的堆由这里拆掉。放置缓冲不改变已有的
          * 堆。堆的拆除行由 d3d12_heap_destroy 写出。 */
         if (pHeapDesc != NULL) {
            d3d12_heap_set_destroy_reason(hHeap,
                                          PAN_WDDM_KEYLOG_HEAP_DESTROY_ROLLBACK);
            d3d12_heap_destroy(hDevice, hHeap);
         }
         return hr;
      }
   }

   return S_OK;
}

/* pfnCalcPrivateOpenedHeapAndResourceSizes 的入参行：一次打开调用的全部入参。同
 * 一条分配的两级私有数据长度、内核资源句柄与分配个数决定运行时打开了什么、驱动
 * 拒绝时能不能只凭这一行定位。行按"第一次关键行、之后详细行"写。 */
static void
d3d12_memory_log_open_calc_args(
   const D3D12DDIARG_OPENHEAP_0003 *pOpenHeap,
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 hProtectedResourceSession)
{
   static const char fmt[] =
      "pfnCalcPrivateOpenedHeapAndResourceSizes: args: open heap desc %p; "
      "NumAllocations=%u; hKMResource=0x%08x; resource private data %s size=%u; "
      "allocation private data size=%u; protected session %s";
   unsigned allocation_priv_size = 0;
   const char *resource_text;
   const char *session_text;
   int key_line;

   if (!d3d12_log_first_wanted("pfnCalcPrivateOpenedHeapAndResourceSizes",
                               "args", &key_line))
      return;

   if (pOpenHeap != NULL && pOpenHeap->pOpenAllocationInfo != NULL &&
       pOpenHeap->NumAllocations != 0)
      allocation_priv_size =
         pOpenHeap->pOpenAllocationInfo[0].PrivateDriverDataSize;
   resource_text =
      (pOpenHeap != NULL && pOpenHeap->pPrivateDriverData != NULL) ? "valid"
                                                                   : "NULL";
   session_text = hProtectedResourceSession.pDrvPrivate != NULL ? "valid"
                                                               : "NULL";
   if (key_line)
      d3d12_log(fmt, (const void *)pOpenHeap,
                pOpenHeap != NULL ? pOpenHeap->NumAllocations : 0u,
                pOpenHeap != NULL ? (unsigned)pOpenHeap->hKMResource.handle : 0u,
                resource_text,
                pOpenHeap != NULL ? pOpenHeap->PrivateDriverDataSize : 0u,
                allocation_priv_size, session_text);
   else
      d3d12_log_verbose(
         fmt, (const void *)pOpenHeap,
         pOpenHeap != NULL ? pOpenHeap->NumAllocations : 0u,
         pOpenHeap != NULL ? (unsigned)pOpenHeap->hKMResource.handle : 0u,
         resource_text,
         pOpenHeap != NULL ? pOpenHeap->PrivateDriverDataSize : 0u,
         allocation_priv_size, session_text);
}

/* pfnCalcPrivateOpenedHeapAndResourceSizes：打开的两个对象各回自己的私有内存大
 * 小，与样板相同两项都给（堆部分与资源部分）。运行时打开一个堆时资源私有内存
 * 可能为空（只建堆），但回答大小与建时同一口径，运行时按它分配。 */
static D3D12DDI_HEAP_AND_RESOURCE_SIZES APIENTRY
d3d12_memory_calc_private_opened_sizes(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_OPENHEAP_0003 *pOpenHeap,
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 hProtectedResourceSession)
{
   D3D12DDI_HEAP_AND_RESOURCE_SIZES sizes;

   (void)hDevice;

   d3d12_memory_log_open_calc_args(pOpenHeap, hProtectedResourceSession);

   sizes.Heap = d3d12_heap_private_size();
   sizes.Resource = d3d12_resource_private_size();
   return sizes;
}

/* pfnOpenHeapAndResource：先清两级私有内存，再判受保护会话与本进程的堆私有内存，
 * 其余判定与建堆、建缓冲在 d3d12_shared_open。拒绝一律返回 E_OUTOFMEMORY（打开失败
 * 触发设备移除的条件比建对象宽），并写对象、字段与取值；失败时运行时的两级私有
 * 内存都为零值（入口先清零，d3d12_heap_open 入口另清一次），之后的拆除调用不动作。
 * 成功时把 hRTHeap 交给堆对象，堆销毁时按它关本进程的这次打开。 */
static HRESULT APIENTRY
d3d12_memory_open_heap_and_resource(
   D3D12DDI_HDEVICE hDevice, const D3D12DDIARG_OPENHEAP_0003 *pOpenHeap,
   D3D12DDI_HHEAP hHeap, D3D12DDI_HRTRESOURCE hRTHeap,
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 hProtectedResourceSession,
   D3D12DDI_HRESOURCE hResource)
{
   struct d3d12_device *dev =
      (struct d3d12_device *)hDevice.pDrvPrivate;
   D3DKMT_HANDLE h_allocation = 0;
   D3DKMT_HANDLE h_km = 0;
   HRESULT hr;

   if (pOpenHeap != NULL) {
      h_km = pOpenHeap->hKMResource.handle;
      if (pOpenHeap->pOpenAllocationInfo != NULL &&
          pOpenHeap->NumAllocations != 0)
         h_allocation = pOpenHeap->pOpenAllocationInfo[0].hAllocation;
   }

   /* 两级私有内存先清零：后面任何一条拒绝都在 d3d12_heap_open 之前返回，运行时
    * 若再调 pfnDestroyHeapAndResource，零值让它不拿未初始化的 h_allocation、
    * buffer、va_entry 与资源链头去拆。d3d12_heap_open 入口的 memset 保留。 */
   if (hHeap.pDrvPrivate != NULL)
      memset(hHeap.pDrvPrivate, 0, d3d12_heap_private_size());
   if (hResource.pDrvPrivate != NULL)
      memset(hResource.pDrvPrivate, 0, d3d12_resource_private_size());

   if (hProtectedResourceSession.pDrvPrivate != NULL) {
      D3D12_LOG_ONCE("open protected resource session",
                     "pfnOpenHeapAndResource: opened heap rejected: "
                     "hAllocation=0x%08x hKMResource=0x%08x: the protected "
                     "resource session %p is not supported, return "
                     "E_OUTOFMEMORY (0x8007000e)",
                     (unsigned)h_allocation, (unsigned)h_km,
                     hProtectedResourceSession.pDrvPrivate);
      return E_OUTOFMEMORY;
   }
   if (hHeap.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("open null heap private memory",
                     "pfnOpenHeapAndResource: opened heap rejected: "
                     "hAllocation=0x%08x hKMResource=0x%08x: the open heap "
                     "private memory is NULL, return E_OUTOFMEMORY "
                     "(0x8007000e)",
                     (unsigned)h_allocation, (unsigned)h_km);
      return E_OUTOFMEMORY;
   }

   /* 整个打开成功之后，这次打开归本进程：堆记下运行时堆资源句柄，销毁时按它关。
    * 失败时堆已拆成零值，这次打开仍归运行时，不记。 */
   hr = d3d12_shared_open(dev, pOpenHeap, hHeap, hResource);
   if (SUCCEEDED(hr))
      d3d12_heap_adopt_open((struct d3d12_heap *)hHeap.pDrvPrivate,
                            hRTHeap.handle);
   return hr;
}

/* pfnDestroyHeapAndResource：两者都非空时先拆资源，再拆堆。只给其中一个时只拆
 * 那一个（放置资源只给资源；运行时在建拆失败路径上也可能只给一个）。堆被拆时
 * 还有资源在它上面的，由堆的拆除入口先拆掉。 */
static void APIENTRY
d3d12_memory_destroy_heap_and_resource(D3D12DDI_HDEVICE hDevice,
                                       D3D12DDI_HHEAP hHeap,
                                       D3D12DDI_HRESOURCE hResource)
{
   if (hResource.pDrvPrivate != NULL)
      d3d12_resource_destroy(hDevice, hResource);
   if (hHeap.pDrvPrivate != NULL)
      d3d12_heap_destroy(hDevice, hHeap);
}

void
d3d12_ddi_area_memory(const struct d3d12_ddi_tables *tables)
{
   if (!tables->device_core)
      return;
   tables->device_core->pfnCalcPrivateHeapAndResourceSizes =
      d3d12_memory_calc_private_sizes;
   tables->device_core->pfnCreateHeapAndResource =
      d3d12_memory_create_heap_and_resource;
   tables->device_core->pfnDestroyHeapAndResource =
      d3d12_memory_destroy_heap_and_resource;
   /* 打开的两个表项：参数与 WDK 的 _0043 版相同（多一个受保护会话参数），
    * 原型在 DDI:6864-6866，装表处不做强制转换。 */
   tables->device_core->pfnCalcPrivateOpenedHeapAndResourceSizes =
      d3d12_memory_calc_private_opened_sizes;
   tables->device_core->pfnOpenHeapAndResource =
      d3d12_memory_open_heap_and_resource;
   tables->device_core->pfnMapHeap = d3d12_heap_map;
   tables->device_core->pfnUnmapHeap = d3d12_heap_unmap;
   /* 五个资源查询只读资源对象，按类型分派到缓冲与纹理：地址、分配信息、子资源
    * 信息、所在堆的分配句柄。 */
   tables->device_core->pfnCheckResourceVirtualAddress =
      d3d12_resource_check_virtual_address;
   tables->device_core->pfnCheckResourceAllocationInfo =
      d3d12_resource_check_allocation_info;
   tables->device_core->pfnCheckExistingResourceAllocationInfo =
      d3d12_resource_check_existing_allocation_info;
   tables->device_core->pfnCheckSubresourceInfo =
      d3d12_resource_check_subresource_info;
   tables->device_core->pfnCheckResourceAllocationHandle =
      d3d12_resource_check_allocation_handle;
   /* 应用级驻留与逐出：对象换成核心层分配句柄后直调运行时的分页回调。 */
   tables->device_core->pfnMakeResident = d3d12_residency_make_resident;
   tables->device_core->pfnEvict = d3d12_residency_evict;
   /* 让出与收回：同样换算，kmod 只改 BO 状态，让出与收回本身走运行时的核心层
    * 回调（模块文档 memory/offer-reclaim/）。 */
   tables->device_core->pfnOfferResources = d3d12_residency_offer;
   tables->device_core->pfnReclaimResources = d3d12_residency_reclaim;
}
