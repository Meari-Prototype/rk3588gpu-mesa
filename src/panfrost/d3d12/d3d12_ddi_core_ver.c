/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 设备核心表按构建号换版（模块文档 rk3588gpu-win/docs/d3d12/loading/versions/）。
 *
 * 填表入口先在局部变量上按基表（0109 版）填桩、调用十一个区，再由本文件按建设备
 * 时记下的档写进运行时给的表：
 * - 0111 档：三项换型（第 59、60、75 项，三个建资源与分配信息入口收
 *   D3D12DDIARG_CREATERESOURCE_0111）、三项之外的同型项与一项新增（第 124 项
 *   pfnGetTextureLayouts）。
 *
 * 换型入口只做参数换算。0111 的资源描述到 CreateAtVirtualAddress 为止与 0109 相同
 * （下面的编译期断言逐字段核对偏移，并核 0109 的结构装得进 0111 的字段之前），
 * 因此把前缀复制进局部 0109 结构后转调基表同一槽位的现有函数。新版末尾的
 * LayoutGuid 不交给现有函数：Layout 为 D3D12DDI_TL_GUID 时按原因拒绝（能力 1090
 * 报 GUID 纹理布局的层级为 0，运行时不应交来）。
 *
 * 0112 档：0111 档的全部项照旧，另有两个建栅栏入口收
 * D3D12DDIARG_CREATE_FENCE_0112（0116 的同型入口一并写好）。两版的建栅栏参数
 * 在 FenceType 之后用联合体给出栅栏描述；本驱动只支持监视栅栏（能力 1093 报
 * NativeGpuFenceSupported=FALSE），其余类型写原因拒绝。
 *
 * 0113 档：0112 档的全部项照旧，表尾追加三项应用特定的驱动状态（第 125～127
 * 项，PIX 一类的抓帧工具用它保存驱动"应用检测"的状态）。能力 1094 报
 * Supported=TRUE，三个入口交出 d3d12_app_state.h 的固定数据块与建设备时定下的状态。
 *
 * 0116 档：0113 档的全部项照旧，第 39、40 项换成收 D3D12DDIARG_CREATE_FENCE_0116
 * 的两个建栅栏入口；0117 与 0118 档的核心表与这一版相同，装表也用它。
 *
 * 基表同一槽位的函数由填表时记进本文件的静态变量：区函数装的
 * pfnCalcPrivateHeapAndResourceSizes 与 pfnCreateHeapAndResource 在
 * d3d12_memory_area.c 里是 static，按名调用不到（与命令列表的应用句柄入口从基表
 * 快照取函数指针同一做法）。每次填 0111 档的表都写入一组相同的指针；指针还没有
 * 写入（未填表就被调用）时，入口按现有入口对空描述的口径拒绝并写一行原因。
 *
 * 文档：D12-LOAD-VER
 */

#include "d3d12_ddi_core_ver.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "d3d12_app_state.h"
#include "d3d12_ddi_members.h"
#include "d3d12_device.h"
#include "d3d12_fence.h"
#include "d3d12_log.h"
#include "d3d12_resource.h"
#include "d3d12_resource_rules.h"

/* 0111 的资源描述必须保留 0109 的全部字段及其偏移：换型入口按前缀复制，
 * 现有入口按 0109 结构逐字段读。加字段或改字段顺序时这里编译失败。 */
#define D3D12_DDI_0111_RESOURCE_FIELD(field)                                 \
   _Static_assert(                                                           \
      offsetof(D3D12DDIARG_CREATERESOURCE_0111, field) ==                    \
         offsetof(D3D12DDIARG_CREATERESOURCE_0109, field),                   \
      "the 0111 resource description must keep the 0109 prefix: " #field)

D3D12_DDI_0111_RESOURCE_FIELD(ReuseBufferGPUVA);
D3D12_DDI_0111_RESOURCE_FIELD(ResourceType);
D3D12_DDI_0111_RESOURCE_FIELD(Width);
D3D12_DDI_0111_RESOURCE_FIELD(Height);
D3D12_DDI_0111_RESOURCE_FIELD(DepthOrArraySize);
D3D12_DDI_0111_RESOURCE_FIELD(MipLevels);
D3D12_DDI_0111_RESOURCE_FIELD(Format);
D3D12_DDI_0111_RESOURCE_FIELD(SampleDesc);
D3D12_DDI_0111_RESOURCE_FIELD(Layout);
D3D12_DDI_0111_RESOURCE_FIELD(Flags);
D3D12_DDI_0111_RESOURCE_FIELD(InitialBarrierLayout);
D3D12_DDI_0111_RESOURCE_FIELD(pRowMajorLayout);
D3D12_DDI_0111_RESOURCE_FIELD(SamplerFeedbackMipRegion);
D3D12_DDI_0111_RESOURCE_FIELD(NumCastableFormats);
D3D12_DDI_0111_RESOURCE_FIELD(pCastableFormats);
D3D12_DDI_0111_RESOURCE_FIELD(CreateAtVirtualAddress);

/* 前缀装得进 LayoutGuid 之前：现有入口只读 0109 大小的前缀，0111 的 LayoutGuid
 * 必须落在它之后。 */
_Static_assert(sizeof(D3D12DDIARG_CREATERESOURCE_0109) <=
                  offsetof(D3D12DDIARG_CREATERESOURCE_0111, LayoutGuid),
               "the 0109 resource description must fit before LayoutGuid of "
               "the 0111 description");

#undef D3D12_DDI_0111_RESOURCE_FIELD

/* 基表同一槽位的三个函数：每次填 0111 档的表时写入。 */
static PFND3D12DDI_CALCPRIVATEHEAPANDRESOURCESIZES_0109
   d3d12_ddi_0111_base_calc_sizes;
static PFND3D12DDI_CREATEHEAPANDRESOURCE_0109 d3d12_ddi_0111_base_create;
static PFND3D12DDI_CHECKRESOURCEALLOCATIONINFO_0109
   d3d12_ddi_0111_base_check_info;

/* GUID 的文本：{xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx}，供原因行写出布局的标识。 */
static const char *
guid_text(const GUID *guid, char *buf, size_t size)
{
   snprintf(buf, size,
            "{%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x}",
            (unsigned long)guid->Data1, (unsigned)guid->Data2,
            (unsigned)guid->Data3, (unsigned)guid->Data4[0],
            (unsigned)guid->Data4[1], (unsigned)guid->Data4[2],
            (unsigned)guid->Data4[3], (unsigned)guid->Data4[4],
            (unsigned)guid->Data4[5], (unsigned)guid->Data4[6],
            (unsigned)guid->Data4[7]);
   return buf;
}

/* 前缀复制：0111 的资源描述到 CreateAtVirtualAddress 为止与 0109 相同，复制进
 * 局部结构后交给现有入口。新版多出的 LayoutGuid 不复制。 */
static void
d3d12_ddi_0111_resource_desc(const D3D12DDIARG_CREATERESOURCE_0111 *desc,
                             D3D12DDIARG_CREATERESOURCE_0109 *out)
{
   memcpy(out, desc, sizeof(*out));
}

/* 未填表就被调用的原因行：对象是入口名（日志的原因键也用它），同一入口的同一
 * 原因只写第一次。 */
static void
d3d12_ddi_0111_log_not_filled(const char *entry, const char *result)
{
   d3d12_log_once(entry, "core table not filled",
                  "%s: the 0111 device core table has not been filled (the "
                  "base entries are not recorded): %s",
                  entry, result);
}

/* D3D12DDI_TL_GUID 的原因行。三个入口各写一次自己的拒绝，取值写出描述与布局的
 * 标识；同一入口的同一原因只写第一次。 */
static void
d3d12_ddi_0111_log_guid(const char *entry,
                        const D3D12DDIARG_CREATERESOURCE_0111 *desc,
                        const char *result)
{
   char guid[64];

   d3d12_log_once(entry, "GUID texture layout",
                  "%s: resource desc Layout=%u (D3D12DDI_TL_GUID) with "
                  "LayoutGuid %s is not supported (GUID texture layout tier "
                  "is NOT_SUPPORTED), %s",
                  entry, (unsigned)desc->Layout,
                  guid_text(&desc->LayoutGuid, guid, sizeof(guid)), result);
}

/* pfnCalcPrivateHeapAndResourceSizes（0111 版）：两个描述各自决定对应对象的大小。
 * 现有入口不按描述内容拒绝，只按描述是否为空回答；GUID 布局的描述照现有入口的
 * 口径回答两个大小，另写一行原因。 */
D3D12DDI_HEAP_AND_RESOURCE_SIZES APIENTRY
d3d12_ddi_0111_pfnCalcPrivateHeapAndResourceSizes(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATEHEAP_0001 *pHeapDesc,
   const D3D12DDIARG_CREATERESOURCE_0111 *pResourceDesc,
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 hProtectedResourceSession)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   if (d3d12_ddi_0111_base_calc_sizes == NULL) {
      D3D12DDI_HEAP_AND_RESOURCE_SIZES sizes;

      sizes.Heap = 0;
      sizes.Resource = 0;
      d3d12_ddi_0111_log_not_filled("pfnCalcPrivateHeapAndResourceSizes",
                                    "Heap=0 Resource=0");
      return sizes;
   }
   if (pResourceDesc == NULL)
      return d3d12_ddi_0111_base_calc_sizes(
         hDevice, pHeapDesc, NULL, hProtectedResourceSession);

   d3d12_ddi_0111_resource_desc(pResourceDesc, &desc);
   if (pResourceDesc->Layout == D3D12DDI_TL_GUID)
      d3d12_ddi_0111_log_guid("pfnCalcPrivateHeapAndResourceSizes",
                              pResourceDesc,
                              "the private sizes of the description are "
                              "answered");
   return d3d12_ddi_0111_base_calc_sizes(hDevice, pHeapDesc, &desc,
                                        hProtectedResourceSession);
}

/* pfnCreateHeapAndResource（0111 版）：GUID 布局的描述按原因拒绝，其余把前缀交给
 * 现有入口。拒绝时资源的私有内存照现有入口的失败路径清零（运行时随后调
 * pfnDestroyHeapAndResource 时读到零值）。 */
HRESULT APIENTRY
d3d12_ddi_0111_pfnCreateHeapAndResource(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATEHEAP_0001 *pHeapDesc,
   D3D12DDI_HHEAP hHeap,
   D3D12DDI_HRTRESOURCE hRTHeap,
   const D3D12DDIARG_CREATERESOURCE_0111 *pResourceDesc,
   const D3D12DDI_CLEAR_VALUES *pClearValues,
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 hProtectedResourceSession,
   D3D12DDI_HRESOURCE hResource)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   if (d3d12_ddi_0111_base_create == NULL) {
      if (pResourceDesc != NULL && hResource.pDrvPrivate != NULL)
         memset(hResource.pDrvPrivate, 0, d3d12_resource_private_size());
      d3d12_ddi_0111_log_not_filled("pfnCreateHeapAndResource",
                                    "return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   if (pResourceDesc == NULL) {
      return d3d12_ddi_0111_base_create(hDevice, pHeapDesc, hHeap, hRTHeap,
                                        NULL, pClearValues,
                                        hProtectedResourceSession, hResource);
   }
   if (pResourceDesc->Layout == D3D12DDI_TL_GUID) {
      if (hResource.pDrvPrivate != NULL)
         memset(hResource.pDrvPrivate, 0, d3d12_resource_private_size());
      d3d12_ddi_0111_log_guid("pfnCreateHeapAndResource", pResourceDesc,
                              "return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }

   d3d12_ddi_0111_resource_desc(pResourceDesc, &desc);
   return d3d12_ddi_0111_base_create(hDevice, pHeapDesc, hHeap, hRTHeap, &desc,
                                     pClearValues, hProtectedResourceSession,
                                     hResource);
}

/* pfnCheckResourceAllocationInfo（0111 版）：GUID 布局的描述回"无法给出"，其余把
 * 前缀交给现有入口。输出指针为空与描述为空交给现有入口按它的口径写原因。 */
VOID APIENTRY
d3d12_ddi_0111_pfnCheckResourceAllocationInfo(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATERESOURCE_0111 *pResourceDesc,
   D3D12DDI_RESOURCE_OPTIMIZATION_FLAGS flags,
   UINT32 alignmentRestriction,
   UINT visibleNodeMask,
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   if (d3d12_ddi_0111_base_check_info == NULL) {
      if (info != NULL)
         d3d12_resource_allocation_info_unsupported(info);
      d3d12_ddi_0111_log_not_filled(
         "pfnCheckResourceAllocationInfo",
         "ResourceDataSize is written as UINT64_MAX (0xffffffffffffffff)");
      return;
   }
   if (pResourceDesc == NULL || info == NULL) {
      d3d12_ddi_0111_base_check_info(hDevice, NULL, flags,
                                     alignmentRestriction, visibleNodeMask,
                                     info);
      return;
   }
   if (pResourceDesc->Layout == D3D12DDI_TL_GUID) {
      d3d12_resource_allocation_info_unsupported(info);
      d3d12_ddi_0111_log_guid(
         "pfnCheckResourceAllocationInfo", pResourceDesc,
         "ResourceDataSize is written as UINT64_MAX (0xffffffffffffffff)");
      return;
   }

   d3d12_ddi_0111_resource_desc(pResourceDesc, &desc);
   d3d12_ddi_0111_base_check_info(hDevice, &desc, flags, alignmentRestriction,
                                  visibleNodeMask, info);
}

/* pfnGetTextureLayouts（0111 版新增项）：GUID 纹理布局的层级为 0，一种布局也不
 * 报。*pNumGuids 非空时写 0；pGuids 不读不写。 */
VOID APIENTRY
d3d12_ddi_0111_pfnGetTextureLayouts(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATERESOURCE_0111 *pResourceDesc,
   D3D12DDI_BARRIER_ACCESS allowedAccess,
   D3D12DDI_BARRIER_ACCESS optimizedAccess,
   UINT *pNumGuids,
   GUID *pGuids)
{
   (void)hDevice;
   (void)pGuids;

   if (pNumGuids == NULL) {
      D3D12_LOG_ONCE("pNumGuids is NULL",
                     "pfnGetTextureLayouts: invalid argument: pNumGuids is "
                     "NULL, nothing is written");
      return;
   }
   D3D12_LOG_ONCE("GUID texture layout",
                  "pfnGetTextureLayouts: resource desc %p Layout=%u "
                  "allowedAccess=%u optimizedAccess=%u: no GUID texture layout "
                  "is supported (GUID texture layout tier is NOT_SUPPORTED), "
                  "*pNumGuids=0",
                  (const void *)pResourceDesc,
                  pResourceDesc != NULL ? (unsigned)pResourceDesc->Layout : 0u,
                  (unsigned)allowedAccess, (unsigned)optimizedAccess);
   *pNumGuids = 0;
}

/* 同型项逐项赋值、换型项与新增项装本文件的入口。名单由生成脚本从两份结构算出
 * （d3d12_ddi_members.h）；名单的项数必须覆盖整张 0111 版表。 */
#define D3D12_DDI_CORE_0111_COUNT(name, index) + 1

_Static_assert(
   (size_t)0 D3D12_DDI_DEVICE_CORE_0111_SAME(D3D12_DDI_CORE_0111_COUNT)
      D3D12_DDI_DEVICE_CORE_0111_CHANGED(D3D12_DDI_CORE_0111_COUNT)
         D3D12_DDI_DEVICE_CORE_0111_NEW(D3D12_DDI_CORE_0111_COUNT) ==
      sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0111) / sizeof(void *),
   "the generated member lists must cover every item of the 0111 device core "
   "table");

void
d3d12_ddi_core_ver_fill_0111(D3D12DDI_DEVICE_FUNCS_CORE_0111 *target,
                             const D3D12DDI_DEVICE_FUNCS_CORE_0109 *base)
{
   /* 每次填 0111 档的表都写入基表的三个槽位：换型入口调用它们。 */
   d3d12_ddi_0111_base_calc_sizes =
      base->pfnCalcPrivateHeapAndResourceSizes;
   d3d12_ddi_0111_base_create = base->pfnCreateHeapAndResource;
   d3d12_ddi_0111_base_check_info = base->pfnCheckResourceAllocationInfo;

#define D3D12_DDI_CORE_0111_COPY(name, index) target->name = base->name;
   D3D12_DDI_DEVICE_CORE_0111_SAME(D3D12_DDI_CORE_0111_COPY)
#undef D3D12_DDI_CORE_0111_COPY

#define D3D12_DDI_CORE_0111_SET(name, index) target->name = d3d12_ddi_0111_##name;
   D3D12_DDI_DEVICE_CORE_0111_CHANGED(D3D12_DDI_CORE_0111_SET)
   D3D12_DDI_DEVICE_CORE_0111_NEW(D3D12_DDI_CORE_0111_SET)
#undef D3D12_DDI_CORE_0111_SET
}

#undef D3D12_DDI_CORE_0111_COUNT

/* ---- 0112、0116 档的建栅栏入口 ------------------------------------------- */

/* 两个档的建栅栏原型只换参数结构：0112 收 D3D12DDIARG_CREATE_FENCE_0112，0116
 * 收 D3D12DDIARG_CREATE_FENCE_0116。两者都在 FenceType 之后用联合体给出监视栅栏
 * 的描述（D3D12DDI_FENCE）、原生栅栏的建立参数，0116 起多一个打开共享原生栅栏
 * 的参数 [SDK: um/d3d12umddi.h]。
 *
 * 本驱动只支持监视栅栏：能力 1093 报 NativeGpuFenceSupported=FALSE，原生栅栏要
 * GPU 内核驱动支持硬件调度与原生栅栏，本驱动没有实现。FenceType 是监视栅栏时把
 * 联合体里的描述交给现有的建栅栏与私有大小函数（它们收的
 * D3D12DDIARG_CREATE_FENCE 只多一层"个数加数组"，这里按一个栅栏构造）；其余
 * 取值按取值各写一行原因，建立返回 E_INVALIDARG、私有大小回监视栅栏的大小
 * （SIZE_T 装不下错误码，与 pfnCalcPrivateDeviceSize 同一口径）。
 */

/* 原因行里的类型名。 */
static const char *
d3d12_ddi_fence_type_name(unsigned fence_type)
{
   switch (fence_type) {
   case D3D12DDI_FENCE_TYPE_MONITORED:
      return "MONITORED";
   case D3D12DDI_FENCE_TYPE_NATIVE:
      return "NATIVE";
   case D3D12DDI_FENCE_TYPE_OPENED_NATIVE:
      return "OPENED_NATIVE";
   default:
      return "unknown";
   }
}

/* 原生栅栏的拒绝行：对象是入口名，字段是 FenceType 与取值。按取值分开登记：
 * NATIVE、OPENED_NATIVE 与表外取值各写一次。 */
static void
d3d12_ddi_fence_log_type(const char *entry, unsigned fence_type,
                         const char *result)
{
   char key[64];

   snprintf(key, sizeof(key), "fence type %u", fence_type);
   d3d12_log_once(entry, key,
                  "%s: FenceType=%u (%s) is not supported "
                  "(NativeGpuFenceSupported is FALSE), %s",
                  entry, fence_type, d3d12_ddi_fence_type_name(fence_type),
                  result);
}

/* 私有大小入口共用：只收监视栅栏，其余类型写原因并回监视栅栏的大小。监视栅栏
 * 的描述复制进局部 0109 口径的参数（现有入口只判描述是否为空，内容不读）；描述
 * 为空时交给现有入口按空描述的口径写原因。 */
static SIZE_T
d3d12_ddi_fence_calc_private_size(const char *entry, D3D12DDI_HDEVICE hDevice,
                                  unsigned fence_type,
                                  const D3D12DDI_FENCE *fence)
{
   D3D12DDIARG_CREATE_FENCE args;
   D3D12DDI_FENCE monitored;

   if (fence_type != (unsigned)D3D12DDI_FENCE_TYPE_MONITORED) {
      d3d12_ddi_fence_log_type(entry, fence_type,
                               "the private size of a monitored fence is "
                               "answered");
      memset(&monitored, 0, sizeof(monitored));
   } else if (fence == NULL) {
      return d3d12_fence_calc_private_size(hDevice, NULL);
   } else {
      monitored = *fence;
   }
   args.FenceCount = 1;
   args.Fences = &monitored;
   return d3d12_fence_calc_private_size(hDevice, &args);
}

/* 建栅栏入口共用：只收监视栅栏，其余类型按原因拒绝，并把栅栏的私有内存清零
 * （失败路径上运行时可能仍会调 pfnDestroyFence，零值让它什么也不做）。 */
static HRESULT
d3d12_ddi_fence_create(const char *entry, D3D12DDI_HDEVICE hDevice,
                       D3D12DDI_HFENCE hFence, unsigned fence_type,
                       const D3D12DDI_FENCE *fence)
{
   D3D12DDIARG_CREATE_FENCE args;
   D3D12DDI_FENCE monitored;

   if (fence_type != (unsigned)D3D12DDI_FENCE_TYPE_MONITORED) {
      if (hFence.pDrvPrivate != NULL)
         memset(hFence.pDrvPrivate, 0, d3d12_fence_private_size());
      d3d12_ddi_fence_log_type(entry, fence_type,
                               "return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   if (fence == NULL)
      return d3d12_fence_create(hDevice, hFence, NULL);
   monitored = *fence;
   args.FenceCount = 1;
   args.Fences = &monitored;
   return d3d12_fence_create(hDevice, hFence, &args);
}

SIZE_T APIENTRY
d3d12_ddi_0112_pfnCalcPrivateFenceSize(
   D3D12DDI_HDEVICE hDevice, const D3D12DDIARG_CREATE_FENCE_0112 *pArgs)
{
   return d3d12_ddi_fence_calc_private_size(
      "pfnCalcPrivateFenceSize", hDevice,
      pArgs != NULL ? (unsigned)pArgs->FenceType
                    : (unsigned)D3D12DDI_FENCE_TYPE_MONITORED,
      pArgs != NULL ? &pArgs->MonitoredFenceArgs : NULL);
}

HRESULT APIENTRY
d3d12_ddi_0112_pfnCreateFence(D3D12DDI_HDEVICE hDevice,
                              D3D12DDI_HFENCE hFence,
                              D3D12DDI_HRTFENCE hRTFence,
                              const D3D12DDIARG_CREATE_FENCE_0112 *pArgs)
{
   (void)hRTFence;

   return d3d12_ddi_fence_create(
      "pfnCreateFence", hDevice, hFence,
      pArgs != NULL ? (unsigned)pArgs->FenceType
                    : (unsigned)D3D12DDI_FENCE_TYPE_MONITORED,
      pArgs != NULL ? &pArgs->MonitoredFenceArgs : NULL);
}

SIZE_T APIENTRY
d3d12_ddi_0116_pfnCalcPrivateFenceSize(
   D3D12DDI_HDEVICE hDevice, const D3D12DDIARG_CREATE_FENCE_0116 *pArgs)
{
   return d3d12_ddi_fence_calc_private_size(
      "pfnCalcPrivateFenceSize", hDevice,
      pArgs != NULL ? (unsigned)pArgs->FenceType
                    : (unsigned)D3D12DDI_FENCE_TYPE_MONITORED,
      pArgs != NULL ? &pArgs->MonitoredFenceArgs : NULL);
}

HRESULT APIENTRY
d3d12_ddi_0116_pfnCreateFence(D3D12DDI_HDEVICE hDevice,
                              D3D12DDI_HFENCE hFence,
                              D3D12DDI_HRTFENCE hRTFence,
                              const D3D12DDIARG_CREATE_FENCE_0116 *pArgs)
{
   (void)hRTFence;

   return d3d12_ddi_fence_create(
      "pfnCreateFence", hDevice, hFence,
      pArgs != NULL ? (unsigned)pArgs->FenceType
                    : (unsigned)D3D12DDI_FENCE_TYPE_MONITORED,
      pArgs != NULL ? &pArgs->MonitoredFenceArgs : NULL);
}

/* 同型项逐项赋值、换型项与新增项装本档的入口。名单由生成脚本从两份结构算出
 * （d3d12_ddi_members.h）；名单的项数必须覆盖整张 0112 版表。 */
#define D3D12_DDI_CORE_0112_COUNT(name, index) + 1

_Static_assert(
   (size_t)0 D3D12_DDI_DEVICE_CORE_0112_SAME(D3D12_DDI_CORE_0112_COUNT)
      D3D12_DDI_DEVICE_CORE_0112_CHANGED(D3D12_DDI_CORE_0112_COUNT)
         D3D12_DDI_DEVICE_CORE_0112_NEW(D3D12_DDI_CORE_0112_COUNT) ==
      sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0112) / sizeof(void *),
   "the generated member lists must cover every item of the 0112 device core "
   "table");

/* 0112 版的核心表里，三个建资源入口与 pfnGetTextureLayouts 的原型与 0111 版
 * 相同（都收 D3D12DDIARG_CREATERESOURCE_0111），装的是 0111 档写的入口；两个
 * 栅栏入口收本档的参数结构。名单里的入口名按本档取，下面四个别名让按名单展开
 * 的装表宏找到 0111 的入口。 */
#define d3d12_ddi_0112_pfnCalcPrivateHeapAndResourceSizes \
   d3d12_ddi_0111_pfnCalcPrivateHeapAndResourceSizes
#define d3d12_ddi_0112_pfnCreateHeapAndResource \
   d3d12_ddi_0111_pfnCreateHeapAndResource
#define d3d12_ddi_0112_pfnCheckResourceAllocationInfo \
   d3d12_ddi_0111_pfnCheckResourceAllocationInfo
#define d3d12_ddi_0112_pfnGetTextureLayouts d3d12_ddi_0111_pfnGetTextureLayouts

void
d3d12_ddi_core_ver_fill_0112(D3D12DDI_DEVICE_FUNCS_CORE_0112 *target,
                             const D3D12DDI_DEVICE_FUNCS_CORE_0109 *base)
{
   /* 0111 的三个建资源入口要用基表的三个槽位：每次填 0112 档的表都写入它们
    * （0112 档下这三个入口由本档的转换装上）。 */
   d3d12_ddi_0111_base_calc_sizes =
      base->pfnCalcPrivateHeapAndResourceSizes;
   d3d12_ddi_0111_base_create = base->pfnCreateHeapAndResource;
   d3d12_ddi_0111_base_check_info = base->pfnCheckResourceAllocationInfo;

#define D3D12_DDI_CORE_0112_COPY(name, index) target->name = base->name;
   D3D12_DDI_DEVICE_CORE_0112_SAME(D3D12_DDI_CORE_0112_COPY)
#undef D3D12_DDI_CORE_0112_COPY

#define D3D12_DDI_CORE_0112_SET(name, index) \
   target->name = d3d12_ddi_0112_##name;
   D3D12_DDI_DEVICE_CORE_0112_CHANGED(D3D12_DDI_CORE_0112_SET)
   D3D12_DDI_DEVICE_CORE_0112_NEW(D3D12_DDI_CORE_0112_SET)
#undef D3D12_DDI_CORE_0112_SET
}

#undef d3d12_ddi_0112_pfnCalcPrivateHeapAndResourceSizes
#undef d3d12_ddi_0112_pfnCreateHeapAndResource
#undef d3d12_ddi_0112_pfnCheckResourceAllocationInfo
#undef d3d12_ddi_0112_pfnGetTextureLayouts
#undef D3D12_DDI_CORE_0112_COUNT

/* ---- 0113 档的应用特定驱动状态三个入口 -------------------------------------- */

/* 0113 版的核心表在 0112 版的表尾追加三项（第 125～127 项）：取应用特定的驱动
 * 状态的大小、取状态本身、查交给驱动的状态被采用还是被忽略
 * [SDK: um/d3d12umddi.h]。抓帧工具在抓帧时取走这段
 * 状态，重放时再交回驱动，避免重放走了与抓帧不同的"应用检测"分支。
 *
 * 能力 1094 报 Supported=TRUE。数据块是 d3d12_app_state.h 的 48 字节（驱动匹配
 * 标识头加不透明部分）；本驱动不按应用改变行为，数据块的内容固定。交回的数据块在
 * 建设备时取回并定下状态（d3d12_device_fetch_app_state），第三项只读那个结果。
 * 运行时先取大小、再按大小取状态（取状态的原型没有输出大小的参数
 * [SDK: um/d3d12umddi.h]），缓冲不足 48 字节或为空时写原因拒绝。
 */

/* 状态的大小：固定 48 字节。 */
UINT APIENTRY
d3d12_ddi_0113_pfnGetApplicationSpecificDriverStateBlobSize(
   D3D12DDI_HDEVICE hDevice)
{
   D3D12_LOG_ONCE("application specific driver state size",
                  "pfnGetApplicationSpecificDriverStateBlobSize: device %p, "
                  "return %u",
                  hDevice.pDrvPrivate, D3D12_APP_STATE_BLOB_SIZE);
   return D3D12_APP_STATE_BLOB_SIZE;
}

/* 取状态本身：写出 48 字节，缓冲多出的部分不写。 */
HRESULT APIENTRY
d3d12_ddi_0113_pfnGetApplicationSpecificDriverState(
   D3D12DDI_HDEVICE hDevice,
   void *pApplicationSpecificDriverBlob,
   UINT ApplicationSpecificDriverBlobSizeInBytes)
{
   if (pApplicationSpecificDriverBlob == NULL ||
       ApplicationSpecificDriverBlobSizeInBytes < D3D12_APP_STATE_BLOB_SIZE) {
      D3D12_LOG_ONCE("application specific driver state invalid",
                     "pfnGetApplicationSpecificDriverState: invalid argument: "
                     "device %p pApplicationSpecificDriverBlob=%s "
                     "ApplicationSpecificDriverBlobSizeInBytes=%u, the blob "
                     "needs %u bytes, return E_INVALIDARG (0x80070057)",
                     hDevice.pDrvPrivate,
                     pApplicationSpecificDriverBlob ? "non-NULL" : "NULL",
                     (unsigned)ApplicationSpecificDriverBlobSizeInBytes,
                     D3D12_APP_STATE_BLOB_SIZE);
      return E_INVALIDARG;
   }
   memcpy(pApplicationSpecificDriverBlob, d3d12_app_state_blob,
          D3D12_APP_STATE_BLOB_SIZE);
   D3D12_LOG_ONCE("application specific driver state written",
                  "pfnGetApplicationSpecificDriverState: device %p, wrote %u "
                  "of %u bytes, return S_OK",
                  hDevice.pDrvPrivate, D3D12_APP_STATE_BLOB_SIZE,
                  (unsigned)ApplicationSpecificDriverBlobSizeInBytes);
   return S_OK;
}

/* 状态的状态：建设备时定下的取值。设备句柄为空时按"没有交来"回答并写原因：返回
 * 类型是枚举，装不下错误码。 */
D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_STATUS APIENTRY
d3d12_ddi_0113_pfnGetApplicationSpecificDriverBlobStatus(
   D3D12DDI_HDEVICE hDevice)
{
   const struct d3d12_device *dev =
      (const struct d3d12_device *)hDevice.pDrvPrivate;

   if (dev == NULL) {
      D3D12_LOG_ONCE("application specific driver blob status null",
                     "pfnGetApplicationSpecificDriverBlobStatus: invalid "
                     "argument: hDevice is NULL, return "
                     "D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_STATUS 4 "
                     "(NOT_SPECIFIED)");
      return D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_NOT_SPECIFIED;
   }
   D3D12_LOG_ONCE("application specific driver blob status",
                  "pfnGetApplicationSpecificDriverBlobStatus: device %p, "
                  "return D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_STATUS %u "
                  "(%s)",
                  (const void *)dev, (unsigned)dev->app_state_status,
                  d3d12_app_state_status_name(dev->app_state_status));
   return dev->app_state_status;
}

/* 同型项逐项赋值、换型项与新增项装本档的入口。名单由生成脚本从两份结构算出
 * （d3d12_ddi_members.h）；名单的项数必须覆盖整张 0113 版表。 */
#define D3D12_DDI_CORE_0113_COUNT(name, index) + 1

_Static_assert(
   (size_t)0 D3D12_DDI_DEVICE_CORE_0113_SAME(D3D12_DDI_CORE_0113_COUNT)
      D3D12_DDI_DEVICE_CORE_0113_CHANGED(D3D12_DDI_CORE_0113_COUNT)
         D3D12_DDI_DEVICE_CORE_0113_NEW(D3D12_DDI_CORE_0113_COUNT) ==
      sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0113) / sizeof(void *),
   "the generated member lists must cover every item of the 0113 device core "
   "table");

/* 0113 版里三个建资源入口与 pfnGetTextureLayouts 的原型与 0111 版相同，两个
 * 栅栏入口的原型与 0112 版相同（收 D3D12DDIARG_CREATE_FENCE_0112），装前面各档
 * 写好的入口。名单里的入口名按本档取，下面六个别名让按名单展开的装表宏找到它们。 */
#define d3d12_ddi_0113_pfnCalcPrivateHeapAndResourceSizes \
   d3d12_ddi_0111_pfnCalcPrivateHeapAndResourceSizes
#define d3d12_ddi_0113_pfnCreateHeapAndResource \
   d3d12_ddi_0111_pfnCreateHeapAndResource
#define d3d12_ddi_0113_pfnCheckResourceAllocationInfo \
   d3d12_ddi_0111_pfnCheckResourceAllocationInfo
#define d3d12_ddi_0113_pfnGetTextureLayouts d3d12_ddi_0111_pfnGetTextureLayouts
#define d3d12_ddi_0113_pfnCalcPrivateFenceSize \
   d3d12_ddi_0112_pfnCalcPrivateFenceSize
#define d3d12_ddi_0113_pfnCreateFence d3d12_ddi_0112_pfnCreateFence

void
d3d12_ddi_core_ver_fill_0113(D3D12DDI_DEVICE_FUNCS_CORE_0113 *target,
                             const D3D12DDI_DEVICE_FUNCS_CORE_0109 *base)
{
   /* 0111 的三个建资源入口要用基表的三个槽位：每次填 0113 档的表都写入它们。 */
   d3d12_ddi_0111_base_calc_sizes =
      base->pfnCalcPrivateHeapAndResourceSizes;
   d3d12_ddi_0111_base_create = base->pfnCreateHeapAndResource;
   d3d12_ddi_0111_base_check_info = base->pfnCheckResourceAllocationInfo;

#define D3D12_DDI_CORE_0113_COPY(name, index) target->name = base->name;
   D3D12_DDI_DEVICE_CORE_0113_SAME(D3D12_DDI_CORE_0113_COPY)
#undef D3D12_DDI_CORE_0113_COPY

#define D3D12_DDI_CORE_0113_SET(name, index) \
   target->name = d3d12_ddi_0113_##name;
   D3D12_DDI_DEVICE_CORE_0113_CHANGED(D3D12_DDI_CORE_0113_SET)
   D3D12_DDI_DEVICE_CORE_0113_NEW(D3D12_DDI_CORE_0113_SET)
#undef D3D12_DDI_CORE_0113_SET
}

#undef d3d12_ddi_0113_pfnCalcPrivateHeapAndResourceSizes
#undef d3d12_ddi_0113_pfnCreateHeapAndResource
#undef d3d12_ddi_0113_pfnCheckResourceAllocationInfo
#undef d3d12_ddi_0113_pfnGetTextureLayouts
#undef d3d12_ddi_0113_pfnCalcPrivateFenceSize
#undef d3d12_ddi_0113_pfnCreateFence
#undef D3D12_DDI_CORE_0113_COUNT

/* ---- 0116 档的核心表 --------------------------------------------------------- */

/* 0116 版的核心表与 0113 版同大小（128 项、1024 字节），第 39、40 项换成
 * _0116 的两个建栅栏入口 [SDK: um/d3d12umddi.h]。第 59、60、75 项
 * 与第 124～127 项的原型与 0113 版相同，装前面各档写好的入口。名单里的入口名
 * 按本档取，下面七个别名让按名单展开的装表宏找到它们。 */
#define D3D12_DDI_CORE_0116_COUNT(name, index) + 1

_Static_assert(
   (size_t)0 D3D12_DDI_DEVICE_CORE_0116_SAME(D3D12_DDI_CORE_0116_COUNT)
      D3D12_DDI_DEVICE_CORE_0116_CHANGED(D3D12_DDI_CORE_0116_COUNT)
         D3D12_DDI_DEVICE_CORE_0116_NEW(D3D12_DDI_CORE_0116_COUNT) ==
      sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0116) / sizeof(void *),
   "the generated member lists must cover every item of the 0116 device core "
   "table");

#define d3d12_ddi_0116_pfnCalcPrivateHeapAndResourceSizes \
   d3d12_ddi_0111_pfnCalcPrivateHeapAndResourceSizes
#define d3d12_ddi_0116_pfnCreateHeapAndResource \
   d3d12_ddi_0111_pfnCreateHeapAndResource
#define d3d12_ddi_0116_pfnCheckResourceAllocationInfo \
   d3d12_ddi_0111_pfnCheckResourceAllocationInfo
#define d3d12_ddi_0116_pfnGetTextureLayouts d3d12_ddi_0111_pfnGetTextureLayouts
#define d3d12_ddi_0116_pfnGetApplicationSpecificDriverState \
   d3d12_ddi_0113_pfnGetApplicationSpecificDriverState
#define d3d12_ddi_0116_pfnGetApplicationSpecificDriverBlobStatus \
   d3d12_ddi_0113_pfnGetApplicationSpecificDriverBlobStatus
#define d3d12_ddi_0116_pfnGetApplicationSpecificDriverStateBlobSize \
   d3d12_ddi_0113_pfnGetApplicationSpecificDriverStateBlobSize

void
d3d12_ddi_core_ver_fill_0116(D3D12DDI_DEVICE_FUNCS_CORE_0116 *target,
                             const D3D12DDI_DEVICE_FUNCS_CORE_0109 *base)
{
   /* 0111 的三个建资源入口要用基表的三个槽位：每次填 0116 档的表都写入它们。 */
   d3d12_ddi_0111_base_calc_sizes =
      base->pfnCalcPrivateHeapAndResourceSizes;
   d3d12_ddi_0111_base_create = base->pfnCreateHeapAndResource;
   d3d12_ddi_0111_base_check_info = base->pfnCheckResourceAllocationInfo;

#define D3D12_DDI_CORE_0116_COPY(name, index) target->name = base->name;
   D3D12_DDI_DEVICE_CORE_0116_SAME(D3D12_DDI_CORE_0116_COPY)
#undef D3D12_DDI_CORE_0116_COPY

#define D3D12_DDI_CORE_0116_SET(name, index) \
   target->name = d3d12_ddi_0116_##name;
   D3D12_DDI_DEVICE_CORE_0116_CHANGED(D3D12_DDI_CORE_0116_SET)
   D3D12_DDI_DEVICE_CORE_0116_NEW(D3D12_DDI_CORE_0116_SET)
#undef D3D12_DDI_CORE_0116_SET
}

#undef d3d12_ddi_0116_pfnCalcPrivateHeapAndResourceSizes
#undef d3d12_ddi_0116_pfnCreateHeapAndResource
#undef d3d12_ddi_0116_pfnCheckResourceAllocationInfo
#undef d3d12_ddi_0116_pfnGetTextureLayouts
#undef d3d12_ddi_0116_pfnGetApplicationSpecificDriverState
#undef d3d12_ddi_0116_pfnGetApplicationSpecificDriverBlobStatus
#undef d3d12_ddi_0116_pfnGetApplicationSpecificDriverStateBlobSize
#undef D3D12_DDI_CORE_0116_COUNT
