/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DXGI 表项的实现（模块文档 rk3588gpu-win/docs/d3d12/present/dxgi-ddi/）。
 *
 * 本文件实现呈现区装上的十三项：纯回答的 pfnGetGammaCaps、
 * pfnCheckPresentDurationSupport、pfnTrimResidencySet 与
 * pfnCheckMultiplaneOverlayColorSpaceSupport，把资源所在的分配交给运行时的
 * pfnSetDisplayMode、pfnSetResourcePriority 与 pfnQueryResourceResidency，把资源
 * 数组换成各资源所在的堆后转交设备核心表 pfnOfferResources 与
 * pfnReclaimResources 的四个让出与收回入口，以及问内核的
 * pfnGetMultiplaneOverlayCaps 与同一次内核查询回答组 0 的
 * pfnGetMultiplaneOverlayGroupCaps。
 * 另有八个 D3D12 不经过的入口，写原因回"不支持"。纯回答的几项只读入参、写输出
 * 参数；其余解引用设备对象取回调表或转交核心表，多平面能力按名字从 gdi32 取内核
 * 入口。取值、判定与回答的换算都在纯函数头 d3d12_present_rules.h，本文件只做参数
 * 检查、调回调与日志。
 *
 * 句柄按本驱动设备与资源对象的指针解释（模块文档 design.md 的"句柄"）：资源管理
 * 四项必须解引用设备对象，因此设备句柄为空时返回 E_INVALIDARG，不猜一个对象去读。
 *
 * 本表不另判设备是否已移除：本驱动没有锁存的设备移除标志（提交失败经
 * pfnSetErrorCb 上报，见 d3d12_queue.c），设备建成之后后端一直在。设备移除之后
 * 运行时的回调自己回失败码，各入口原样返回，不会掩盖移除。
 *
 * 日志按"只写一次再计数"：拒绝行每个原因每台进程写第一次，之后只计数；成功行与
 * 回调失败行前 8 次写全文，之后只计数（不同的回调返回值都要在开发板上看得到）。计数
 * 汇总行由 CloseAdapter 写出。拒绝写出对象、字段与取值，同一原因仅写第一次。
 *
 * 文档：D12-PRES-DXGI
 */

#include "d3d12_dxgi.h"

#include <errno.h>
#include <string.h>

#include "lib/kmod/pan_wddm_kmod.h"

#include "d3d12_device.h"
#include "d3d12_heap.h"
#include "d3d12_log.h"
#include "d3d12_present_backend.h"
#include "d3d12_present_rules.h"
#include "d3d12_residency.h"
#include "d3d12_resource.h"

/* 成功行与回调失败行前 8 次写全文，之后只计数。 */
#define D3D12_DXGI_LOG_FIRST 8

/* 本次调用是否在前 8 次之内。登记失败时 d3d12_log_count 返回 0，按"未计数"
 * 处理照写。func 与 key 必须是字符串常量。 */
#define D3D12_DXGI_LOG_SLOT(func, key) \
   (d3d12_log_count((func), (key)) <= D3D12_DXGI_LOG_FIRST)

/* 系统的控制点数组固定 1025 项：点位表按 DXGI_GAMMA_CONTROL_CAPABILITIES 的
 * 数组容量填，点数与容量不一致时这里编不过，避免越界写运行时给的数组。 */
_Static_assert(D3D12_PRESENT_GAMMA_CONTROL_POINTS ==
               sizeof(((DXGI_GAMMA_CONTROL_CAPABILITIES *)0)->ControlPointPositions) /
                  sizeof(((DXGI_GAMMA_CONTROL_CAPABILITIES *)0)->ControlPointPositions[0]),
               "gamma control point count does not fit the DXGI array");

HRESULT APIENTRY
d3d12_dxgi_get_gamma_caps(DXGI_DDI_ARG_GET_GAMMA_CONTROL_CAPS *pArgs)
{
   struct d3d12_present_gamma_caps caps;
   DXGI_GAMMA_CONTROL_CAPABILITIES *pCaps;
   unsigned capacity;
   unsigned written;

   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null args",
                     "pfnGetGammaCaps: invalid argument: pArgs is NULL, return "
                     "E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   pCaps = pArgs->pGammaCapabilities;
   if (pCaps == NULL) {
      D3D12_LOG_ONCE("null caps",
                     "pfnGetGammaCaps: invalid argument: pGammaCapabilities "
                     "is NULL, hDevice=%p (field pGammaCapabilities), return "
                     "E_INVALIDARG (0x80070057)",
                     (void *)pArgs->hDevice);
      return E_INVALIDARG;
   }

   caps = d3d12_present_gamma_caps();
   pCaps->ScaleAndOffsetSupported =
      caps.scale_and_offset_supported ? TRUE : FALSE;
   pCaps->MinConvertedValue = caps.min_converted_value;
   pCaps->MaxConvertedValue = caps.max_converted_value;
   capacity = (unsigned)(sizeof(pCaps->ControlPointPositions) /
                         sizeof(pCaps->ControlPointPositions[0]));
   written = d3d12_present_gamma_fill_positions(pCaps->ControlPointPositions,
                                                capacity);
   if (written == 0) {
      /* 系统的数组按上一条编译期核对正好 1025 项；这里只在容量意外偏小时写出
       * 原因，报 0 个控制点，让运行时不用读没写过的位置。 */
      pCaps->NumGammaControlPoints = 0;
      D3D12_LOG_ONCE("short positions",
                     "pfnGetGammaCaps: invalid argument: "
                     "pGammaCapabilities->ControlPointPositions holds %u "
                     "entries (needs %u), NumGammaControlPoints is written 0, "
                     "return E_INVALIDARG (0x80070057)",
                     capacity, (unsigned)D3D12_PRESENT_GAMMA_CONTROL_POINTS);
      return E_INVALIDARG;
   }
   pCaps->NumGammaControlPoints = caps.num_control_points;

   D3D12_LOG_ONCE("answered",
                  "pfnGetGammaCaps: ScaleAndOffsetSupported=%u "
                  "MinConvertedValue=%g MaxConvertedValue=%g "
                  "NumGammaControlPoints=%u ControlPointPositions=%u at "
                  "i/%u, hDevice=%p",
                  caps.scale_and_offset_supported ? 1u : 0u,
                  (double)caps.min_converted_value,
                  (double)caps.max_converted_value,
                  caps.num_control_points, written,
                  (unsigned)D3D12_PRESENT_GAMMA_POSITION_INTERVALS,
                  (void *)pArgs->hDevice);
   return S_OK;
}

HRESULT APIENTRY
d3d12_dxgi_check_present_duration_support(
   DXGI_DDI_ARG_CHECKPRESENTDURATIONSUPPORT *pArgs)
{
   struct d3d12_present_duration_reply reply = {0};
   struct d3d12_present_duration_answer answer;
   struct d3d12_device *dev;
   struct pan_kmod_dev *kdev;
   uint32_t smaller = 0, larger = 0, reason = 0, status = 0, nt = 0;
   unsigned long nth;
   int ret = -1;

   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null args",
                     "pfnCheckPresentDurationSupport: invalid argument: pArgs "
                     "is NULL, return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }

   /* 设备句柄按本驱动对象的指针解释（与文件后面 dxgi_device 一条规则）：本入口
    * 在它之前，直接按同一写法转换。 */
   dev = (struct d3d12_device *)(UINT_PTR)pArgs->hDevice;
   /* 内核设备经后端表的 kmod_device_get 取（d3d12_device.h）；表项为空与取不到
    * 同样走"没有 kmod 设备"一支。 */
   kdev = dev != NULL && dev->backend != NULL &&
                dev->backend->kmod_device_get != NULL
             ? dev->backend->kmod_device_get(dev)
             : NULL;
   if (kdev == NULL) {
      reply.channel_reason = "no wddm kmod device";
   } else {
      ret = pan_wddm_present_duration_query(
         kdev, (uint32_t)pArgs->VidPnSourceId,
         (uint32_t)pArgs->DesiredPresentDuration, &smaller, &larger, &reason,
         &status, &nt);
      if (ret == 0) {
         reply.ok = true;
         reply.closest_smaller = smaller;
         reply.closest_larger = larger;
         reply.reason = reason;
      } else if (ret == -ENODEV) {
         /* 设备已移除或处于错误态：置位移除状态，答案照旧是 0/0。 */
         d3d12_device_mark_removed(dev, "pfnCheckPresentDurationSupport",
                                   DXGI_ERROR_DEVICE_REMOVED);
         reply.channel_reason = "device removed";
      } else {
         /* 通道失败与信封拒绝分开写：前者是运行时回调的返回码，后者是内核在信封
          * 里回的状态（版本、源号越界、没有显示上下文）。 */
         reply.channel_reason = nt != 0 ? "escape send failed" : "escape refused";
      }
   }

   answer = d3d12_present_duration_support(&reply);
   pArgs->ClosestSmallerDuration = answer.closest_smaller;
   pArgs->ClosestLargerDuration = answer.closest_larger;

   /* 前 3 次全写，之后每 256 次一行：运行时在每次换帧节奏时都可能问一次。两个
    * 回答都为 0 时原因串与通道的返回码、信封状态写在同一行里。 */
   nth = d3d12_log_count("pfnCheckPresentDurationSupport", "answered");
   if (nth == 0 || nth <= 3 || (nth % 256) == 0) {
      d3d12_log("pfnCheckPresentDurationSupport #%lu: VidPnSourceId=%u "
                "DesiredPresentDuration=%u -> ClosestSmallerDuration=%u "
                "ClosestLargerDuration=%u reason=%s nt=0x%08x status=0x%08x "
                "hDevice=%p",
                nth, (unsigned)pArgs->VidPnSourceId,
                (unsigned)pArgs->DesiredPresentDuration,
                (unsigned)answer.closest_smaller, (unsigned)answer.closest_larger,
                answer.reason_name, (unsigned)nt, (unsigned)status,
                (void *)pArgs->hDevice);
   }
   return S_OK;
}

HRESULT APIENTRY
d3d12_dxgi_trim_residency_set(DXGI_DDI_ARG_TRIMRESIDENCYSET *pArgs)
{
   struct d3d12_present_trim_flags flags;

   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null args",
                     "pfnTrimResidencySet: invalid argument: pArgs is NULL, "
                     "return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }

   flags = d3d12_present_trim_flags(pArgs->TrimFlags.Value);

   /* 收下但不做事：D3D12 的驻留由应用经 MakeResident 与 Evict 管理，驱动没有
    * 驻留集，内核按预算分页。回"不支持"会让运行时以为这条路径坏了。 */
   D3D12_LOG_ONCE("accepted",
                  "pfnTrimResidencySet: accepted, no residency set is tracked "
                  "by the driver and nothing is evicted; TrimFlags=0x%x "
                  "PeriodicTrim=%u RestartPeriodicTrim=%u TrimToBudget=%u "
                  "Reserved=0x%x NumBytesToTrim=%llu hDevice=%p",
                  (unsigned)pArgs->TrimFlags.Value,
                  flags.periodic_trim ? 1u : 0u,
                  flags.restart_periodic_trim ? 1u : 0u,
                  flags.trim_to_budget ? 1u : 0u, flags.reserved_bits,
                  (unsigned long long)pArgs->NumBytesToTrim,
                  (void *)pArgs->hDevice);
   return S_OK;
}

/* ---- 显示模式、优先级与驻留 --------------------------------------------- */

/* DXGI 的句柄按本驱动对象的指针解释（模块文档 design.md 的"句柄"）：hDevice 是
 * struct d3d12_device *，hResource 是 struct d3d12_resource *。三项都要解引用
 * 设备对象取回调表，句柄为空时由各入口写原因返回 E_INVALIDARG，不猜一个对象去读。 */
static struct d3d12_device *
dxgi_device(DXGI_DDI_HDEVICE hDevice)
{
   return (struct d3d12_device *)(UINT_PTR)hDevice;
}

/* 资源句柄为 0 时由调用方判过；这里只做指针解释。 */
static struct d3d12_resource *
dxgi_resource(DXGI_DDI_HRESOURCE hResource)
{
   return (struct d3d12_resource *)(UINT_PTR)hResource;
}

/* 资源所在堆的描述里的堆标志，供拒绝行写出对象与取值。资源没有建出或堆没有
 * 建出时返回 0。 */
static unsigned
dxgi_heap_flags(const struct d3d12_resource *resource)
{
   const D3D12DDIARG_CREATEHEAP_0001 *desc;

   if (resource == NULL || resource->heap == NULL)
      return 0;
   desc = d3d12_heap_desc(resource->heap);
   return desc != NULL ? (unsigned)desc->Flags : 0;
}

HRESULT APIENTRY
d3d12_dxgi_set_display_mode(DXGI_DDI_ARG_SETDISPLAYMODE *pArgs)
{
   struct d3d12_present_display_mode_check check;
   const struct d3d12_displayable_plan *plan;
   struct d3d12_device *dev;
   struct d3d12_resource *resource;
   D3DDDICB_SETDISPLAYMODE cb;
   HRESULT hr;

   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null args",
                     "pfnSetDisplayMode: invalid argument: pArgs is NULL, "
                     "return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   dev = dxgi_device(pArgs->hDevice);
   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnSetDisplayMode: invalid argument: hDevice is NULL, "
                     "SubResourceIndex=%u, return E_INVALIDARG (0x80070057)",
                     (unsigned)pArgs->SubResourceIndex);
      return E_INVALIDARG;
   }

   resource = pArgs->hResource != 0 ? dxgi_resource(pArgs->hResource) : NULL;
   plan = d3d12_texture_displayable_plan(resource);
   check = d3d12_present_display_mode_check(
      pArgs->SubResourceIndex, resource != NULL,
      d3d12_resource_is_created(resource), plan != NULL,
      d3d12_resource_allocation(resource));
   if (check.hr != S_OK) {
      /* 拒绝的对象、字段与取值按原因分开写；每条原因只写第一次。 */
      switch (check.reason) {
      case D3D12_PRESENT_DISPLAY_MODE_REJECT_NULL_RESOURCE:
         D3D12_LOG_ONCE("null resource",
                        "pfnSetDisplayMode: invalid argument: hResource is "
                        "NULL (field hResource), SubResourceIndex=%u, return "
                        "E_INVALIDARG (0x80070057)",
                        (unsigned)pArgs->SubResourceIndex);
         break;
      case D3D12_PRESENT_DISPLAY_MODE_REJECT_NOT_CREATED:
         D3D12_LOG_ONCE("resource not created",
                        "pfnSetDisplayMode: invalid argument: resource %p is "
                        "not a created resource (field ResourceType=0), "
                        "SubResourceIndex=%u, return E_INVALIDARG (0x80070057)",
                        (void *)resource, (unsigned)pArgs->SubResourceIndex);
         break;
      case D3D12_PRESENT_DISPLAY_MODE_REJECT_NOT_DISPLAYABLE:
         D3D12_LOG_ONCE("not displayable",
                        "pfnSetDisplayMode: unsupported: resource %p "
                        "(ResourceType=%u, heap Flags=0x%x) is not a "
                        "displayable resource, no allocation can be scanned "
                        "(field HeapFlags), SubResourceIndex=%u, return "
                        "DXGI_DDI_ERR_UNSUPPORTED (0x%08lx)",
                        (void *)resource, (unsigned)resource->type,
                        dxgi_heap_flags(resource),
                        (unsigned)pArgs->SubResourceIndex,
                        (unsigned long)DXGI_DDI_ERR_UNSUPPORTED);
         break;
      case D3D12_PRESENT_DISPLAY_MODE_REJECT_NO_ALLOCATION:
         D3D12_LOG_ONCE("no allocation",
                        "pfnSetDisplayMode: unsupported: displayable resource "
                        "%p (heap Flags=0x%x) has no allocation handle (field "
                        "hAllocation=0), SubResourceIndex=%u, return "
                        "DXGI_DDI_ERR_UNSUPPORTED (0x%08lx)",
                        (void *)resource, dxgi_heap_flags(resource),
                        (unsigned)pArgs->SubResourceIndex,
                        (unsigned long)DXGI_DDI_ERR_UNSUPPORTED);
         break;
      case D3D12_PRESENT_DISPLAY_MODE_REJECT_SUBRESOURCE:
         D3D12_LOG_ONCE("sub-resource",
                        "pfnSetDisplayMode: unsupported: resource %p: "
                        "SubResourceIndex=%u (field SubResourceIndex), one "
                        "allocation per resource so only 0 can be scanned, "
                        "return DXGI_DDI_ERR_UNSUPPORTED (0x%08lx)",
                        (void *)resource, (unsigned)pArgs->SubResourceIndex,
                        (unsigned long)DXGI_DDI_ERR_UNSUPPORTED);
         break;
      case D3D12_PRESENT_DISPLAY_MODE_OK:
         break;
      }
      return check.hr;
   }

   if (dev->kt_callbacks.pfnSetDisplayModeCb == NULL) {
      D3D12_LOG_ONCE("no pfnSetDisplayModeCb",
                     "pfnSetDisplayMode: the runtime provides no "
                     "pfnSetDisplayModeCb: device %p resource %p "
                     "hAllocation=0x%08x, the display mode is not set, return "
                     "DXGI_DDI_ERR_UNSUPPORTED (0x%08lx)",
                     (void *)dev, (void *)resource, (unsigned)check.allocation,
                     (unsigned long)DXGI_DDI_ERR_UNSUPPORTED);
      return DXGI_DDI_ERR_UNSUPPORTED;
   }

   /* 出参每次先清零：PrivateDriverFormatAttribute 由回调与内核写，上一次调用
    * 留下的值不能带进这一次。 */
   memset(&cb, 0, sizeof(cb));
   cb.hPrimaryAllocation = check.allocation;

   hr = dev->kt_callbacks.pfnSetDisplayModeCb(dev->hRTDevice.handle, &cb);
   if (FAILED(hr)) {
      if (D3D12_DXGI_LOG_SLOT("pfnSetDisplayMode", "callback failed")) {
         d3d12_log_error("pfnSetDisplayMode: pfnSetDisplayModeCb failed: device "
                         "%p resource %p hPrimaryAllocation=0x%08x "
                         "PrivateDriverFormatAttribute=0x%x, callback HRESULT "
                         "0x%08lx is returned as is",
                         (void *)dev, (void *)resource,
                         (unsigned)cb.hPrimaryAllocation,
                         (unsigned)cb.PrivateDriverFormatAttribute,
                         (unsigned long)hr);
      }
      return hr;
   }

   if (D3D12_DXGI_LOG_SLOT("pfnSetDisplayMode", "ok")) {
      d3d12_log("pfnSetDisplayMode: resource %p is set for scanning: "
                "hPrimaryAllocation=0x%08x PrivateDriverFormatAttribute=0x%x "
                "SubResourceIndex=%u hRTDevice=%p",
                (void *)resource, (unsigned)cb.hPrimaryAllocation,
                (unsigned)cb.PrivateDriverFormatAttribute,
                (unsigned)pArgs->SubResourceIndex,
                (void *)dev->hRTDevice.handle);
   }
   return hr;
}

HRESULT APIENTRY
d3d12_dxgi_set_resource_priority(DXGI_DDI_ARG_SETRESOURCEPRIORITY *pArgs)
{
   struct d3d12_device *dev;
   struct d3d12_resource *resource;
   D3DKMT_HANDLE allocation;
   D3DDDICB_SETPRIORITY cb;
   UINT priority;
   HRESULT hr;

   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null args",
                     "pfnSetResourcePriority: invalid argument: pArgs is NULL, "
                     "return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   dev = dxgi_device(pArgs->hDevice);
   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnSetResourcePriority: invalid argument: hDevice is "
                     "NULL, Priority=%u, return E_INVALIDARG (0x80070057)",
                     (unsigned)pArgs->Priority);
      return E_INVALIDARG;
   }

   resource = pArgs->hResource != 0 ? dxgi_resource(pArgs->hResource) : NULL;
   if (resource == NULL) {
      D3D12_LOG_ONCE("null resource",
                     "pfnSetResourcePriority: invalid argument: hResource is "
                     "NULL (field hResource), Priority=%u, return E_INVALIDARG "
                     "(0x80070057)", (unsigned)pArgs->Priority);
      return E_INVALIDARG;
   }
   allocation = d3d12_resource_allocation(resource);
   if (allocation == 0) {
      D3D12_LOG_ONCE("no allocation",
                     "pfnSetResourcePriority: unsupported: resource %p "
                     "(ResourceType=%u, heap Flags=0x%x) has no allocation "
                     "handle (field hAllocation=0), Priority=%u, return "
                     "DXGI_DDI_ERR_UNSUPPORTED (0x%08lx)",
                     (void *)resource, (unsigned)resource->type,
                     dxgi_heap_flags(resource), (unsigned)pArgs->Priority,
                     (unsigned long)DXGI_DDI_ERR_UNSUPPORTED);
      return DXGI_DDI_ERR_UNSUPPORTED;
   }
   if (dev->kt_callbacks.pfnSetPriorityCb == NULL) {
      D3D12_LOG_ONCE("no pfnSetPriorityCb",
                     "pfnSetResourcePriority: the runtime provides no "
                     "pfnSetPriorityCb: device %p resource %p "
                     "hAllocation=0x%08x, no priority is set, return "
                     "DXGI_DDI_ERR_UNSUPPORTED (0x%08lx)",
                     (void *)dev, (void *)resource, (unsigned)allocation,
                     (unsigned long)DXGI_DDI_ERR_UNSUPPORTED);
      return DXGI_DDI_ERR_UNSUPPORTED;
   }

   /* 一个资源只有一个分配（所在堆的那一个），按分配句柄交下去：hResource 为空
    * 时回调才看 HandleList。优先级不加改写，取值原样交给内核。 */
   priority = pArgs->Priority;
   memset(&cb, 0, sizeof(cb));
   cb.hResource = NULL;
   cb.NumAllocations = 1;
   cb.HandleList = &allocation;
   cb.pPriorities = &priority;

   hr = dev->kt_callbacks.pfnSetPriorityCb(dev->hRTDevice.handle, &cb);
   if (FAILED(hr)) {
      if (D3D12_DXGI_LOG_SLOT("pfnSetResourcePriority", "callback failed")) {
         d3d12_log_error("pfnSetResourcePriority: pfnSetPriorityCb failed: "
                         "device %p resource %p hAllocation=0x%08x Priority=%u, "
                         "callback HRESULT 0x%08lx is returned as is",
                         (void *)dev, (void *)resource, (unsigned)allocation,
                         (unsigned)priority, (unsigned long)hr);
      }
      return hr;
   }

   if (D3D12_DXGI_LOG_SLOT("pfnSetResourcePriority", "ok")) {
      d3d12_log("pfnSetResourcePriority: resource %p: hAllocation=0x%08x "
                "Priority=%u, hRTDevice=%p", (void *)resource,
                (unsigned)allocation, (unsigned)priority,
                (void *)dev->hRTDevice.handle);
   }
   return hr;
}

HRESULT APIENTRY
d3d12_dxgi_query_resource_residency(
   DXGI_DDI_ARG_QUERYRESOURCERESIDENCY *pArgs)
{
   struct d3d12_device *dev;
   SIZE_T i;

   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null args",
                     "pfnQueryResourceResidency: invalid argument: pArgs is "
                     "NULL, return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   dev = dxgi_device(pArgs->hDevice);
   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnQueryResourceResidency: invalid argument: hDevice is "
                     "NULL, Resources=%llu, return E_INVALIDARG (0x80070057)",
                     (unsigned long long)pArgs->Resources);
      return E_INVALIDARG;
   }

   /* 出参每次先清零：只写查到的项，回调失败时其后的项留 0（返回码已经说明这次
    * 查询没有做完，运行时不按剩下的项判定驻留）。 */
   if (pArgs->pStatus != NULL) {
      for (i = 0; i < pArgs->Resources; i++)
         pArgs->pStatus[i] = (DXGI_DDI_RESIDENCY)0;
   }

   if (pArgs->Resources == 0) {
      D3D12_LOG_ONCE("nothing to query",
                     "pfnQueryResourceResidency: Resources=0, no allocation is "
                     "queried");
      return S_OK;
   }
   if (pArgs->pResources == NULL) {
      D3D12_LOG_ONCE("null pResources",
                     "pfnQueryResourceResidency: invalid argument: Resources="
                     "%llu but pResources is NULL (field pResources), no "
                     "residency is queried, return E_INVALIDARG (0x80070057)",
                     (unsigned long long)pArgs->Resources);
      return E_INVALIDARG;
   }
   if (pArgs->pStatus == NULL) {
      D3D12_LOG_ONCE("null pStatus",
                     "pfnQueryResourceResidency: invalid argument: Resources="
                     "%llu but pStatus is NULL (field pStatus), no residency is "
                     "queried, return E_INVALIDARG (0x80070057)",
                     (unsigned long long)pArgs->Resources);
      return E_INVALIDARG;
   }
   if (dev->kt_callbacks.pfnQueryResidencyCb == NULL) {
      D3D12_LOG_ONCE("no pfnQueryResidencyCb",
                     "pfnQueryResourceResidency: the runtime provides no "
                     "pfnQueryResidencyCb: device %p Resources=%llu, no "
                     "residency is queried, return DXGI_DDI_ERR_UNSUPPORTED "
                     "(0x%08lx)", (void *)dev,
                     (unsigned long long)pArgs->Resources,
                     (unsigned long)DXGI_DDI_ERR_UNSUPPORTED);
      return DXGI_DDI_ERR_UNSUPPORTED;
   }

   for (i = 0; i < pArgs->Resources; i++) {
      struct d3d12_resource *resource =
         pArgs->pResources[i] != 0 ? dxgi_resource(pArgs->pResources[i]) : NULL;
      D3DKMT_HANDLE allocation = d3d12_resource_allocation(resource);
      struct d3d12_present_residency_answer answer;
      D3DDDI_RESIDENCYSTATUS status = D3DDDI_RESIDENCYSTATUS_NOTRESIDENT;
      D3DDDICB_QUERYRESIDENCY cb;
      HRESULT hr;

      if (allocation == 0) {
         /* 没有分配可查（资源为空、没有建出或所在堆没有分配）：写一次原因，
          * 这一项按"不在"回答，运行时会把它重新变成驻留。 */
         D3D12_LOG_ONCE("no allocation",
                        "pfnQueryResourceResidency: resource %u (%p) has no "
                        "allocation handle (ResourceType=%u, heap Flags=0x%x), "
                        "it is answered as not resident",
                        (unsigned)i, (void *)resource,
                        resource != NULL ? (unsigned)resource->type : 0u,
                        dxgi_heap_flags(resource));
         pArgs->pStatus[i] = DXGI_DDI_RESIDENCY_EVICTED_TO_DISK;
         continue;
      }

      memset(&cb, 0, sizeof(cb));
      cb.hResource = NULL;
      cb.NumAllocations = 1;
      cb.HandleList = &allocation;
      cb.pResidencyStatus = &status;

      hr = dev->kt_callbacks.pfnQueryResidencyCb(dev->hRTDevice.handle, &cb);
      if (FAILED(hr)) {
         if (D3D12_DXGI_LOG_SLOT("pfnQueryResourceResidency",
                                 "callback failed")) {
            d3d12_log_error("pfnQueryResourceResidency: pfnQueryResidencyCb "
                            "failed on resource %u: device %p "
                            "hAllocation=0x%08x, callback HRESULT 0x%08lx is "
                            "returned as is, the remaining %llu resource(s) are "
                            "not queried",
                            (unsigned)i, (void *)dev, (unsigned)allocation,
                            (unsigned long)hr,
                            (unsigned long long)(pArgs->Resources - i - 1));
         }
         return hr;
      }

      answer = d3d12_present_residency_answer(status);
      if (!answer.known) {
         D3D12_LOG_ONCE("unknown status",
                        "pfnQueryResourceResidency: pfnQueryResidencyCb "
                        "answered D3DDDI_RESIDENCYSTATUS %u for resource %u "
                        "(hAllocation=0x%08x), which is not one of the three "
                        "values; it is answered as not resident (field "
                        "pResidencyStatus)",
                        (unsigned)status, (unsigned)i, (unsigned)allocation);
      }
      pArgs->pStatus[i] = answer.status;
   }

   if (D3D12_DXGI_LOG_SLOT("pfnQueryResourceResidency", "ok")) {
      d3d12_log("pfnQueryResourceResidency: %llu resource(s) queried: "
                "status[0]=%u status[%llu]=%u hRTDevice=%p",
                (unsigned long long)pArgs->Resources,
                (unsigned)pArgs->pStatus[0],
                (unsigned long long)(pArgs->Resources - 1),
                (unsigned)pArgs->pStatus[pArgs->Resources - 1],
                (void *)dev->hRTDevice.handle);
   }
   return S_OK;
}

/* ---- 让出与收回 ---------------------------------------------------------- */

/* 设备核心表的入口收 D3D12DDI_HDEVICE（结构体，pDrvPrivate 指向本驱动的设备
 * 对象），DXGI 表收的是 UINT_PTR。转交时按同一个设备对象填回 pDrvPrivate。 */
static D3D12DDI_HDEVICE
dxgi_rt_device(struct d3d12_device *dev)
{
   D3D12DDI_HDEVICE hDevice;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = dev;
   return hDevice;
}

static void
dxgi_free_objects(D3D12DDI_HANDLE_AND_TYPE *objects)
{
   if (objects != NULL)
      HeapFree(GetProcessHeap(), 0, objects);
}

/* DXGI 的资源数组照原样换成设备核心表的对象数组：每一项是
 * {资源, D3D12DDI_HT_0012_RESOURCE}，第 i 个对象就是第 i 个资源。资源到所在堆的
 * 分配、去重、句柄为空与没有建出的拒绝、优先级的核对都只在 d3d12_residency.c 做
 * 一份，原因行署名 DXGI 的入口名、写出的对象序号即资源序号。成功时 *out_objects
 * 是一块 HeapAlloc 申请的数组（资源数为 0 时为 NULL），调用方用 dxgi_free_objects
 * 释放。 */
static HRESULT
dxgi_resource_objects(const char *entry, const DXGI_DDI_HRESOURCE *pResources,
                      UINT resources, D3D12DDI_HANDLE_AND_TYPE **out_objects)
{
   D3D12DDI_HANDLE_AND_TYPE *objects;
   UINT i;

   *out_objects = NULL;
   if (resources == 0)
      return S_OK;

   if ((size_t)resources > SIZE_MAX / sizeof(*objects)) {
      d3d12_log_once(entry, "object count overflows",
                     "%s: invalid argument: Resources=%u does not fit the "
                     "object array, return E_OUTOFMEMORY (0x8007000e)",
                     entry, resources);
      return E_OUTOFMEMORY;
   }
   objects = HeapAlloc(GetProcessHeap(), 0,
                       sizeof(*objects) * (size_t)resources);
   if (objects == NULL) {
      d3d12_log_once(entry, "object array",
                     "%s: cannot allocate the object array for %u resources "
                     "(%llu bytes), return E_OUTOFMEMORY (0x8007000e)",
                     entry, resources,
                     (unsigned long long)(sizeof(*objects) * (size_t)resources));
      return E_OUTOFMEMORY;
   }

   for (i = 0; i < resources; i++) {
      objects[i].Handle = (void *)(UINT_PTR)pResources[i];
      objects[i].Type = D3D12DDI_HT_0012_RESOURCE;
   }
   *out_objects = objects;
   return S_OK;
}

/* 两个让出入口的共同部分：设备、资源数组与换算，然后转交设备核心表
 * 的让出实现。entry 是 DXGI 表的入口名，拒绝行按入口分开计数（同一入口只写第一
 * 次）。 */
static HRESULT
dxgi_offer(const char *entry, DXGI_DDI_HDEVICE hDevice,
           const DXGI_DDI_HRESOURCE *pResources, UINT resources,
           D3DDDI_OFFER_PRIORITY priority)
{
   struct d3d12_device *dev = dxgi_device(hDevice);
   D3D12DDI_HANDLE_AND_TYPE *objects;
   D3D12DDIARG_OFFERRESOURCES desc;
   HRESULT hr;

   if (dev == NULL) {
      d3d12_log_once(entry, "null device",
                     "%s: invalid argument: hDevice is NULL, Resources=%u "
                     "Priority=%u, no allocation is offered, return "
                     "E_INVALIDARG (0x80070057)",
                     entry, resources, (unsigned)priority);
      return E_INVALIDARG;
   }
   if (resources != 0 && pResources == NULL) {
      d3d12_log_once(entry, "null resources",
                     "%s: invalid argument: Resources=%u but pResources is NULL "
                     "(field pResources), no allocation is offered, return "
                     "E_INVALIDARG (0x80070057)", entry, resources);
      return E_INVALIDARG;
   }

   hr = dxgi_resource_objects(entry, pResources, resources, &objects);
   if (FAILED(hr))
      return hr;

   desc = d3d12_present_offer_desc(resources, objects, priority);
   hr = d3d12_residency_offer_as(entry, dxgi_rt_device(dev), &desc);
   dxgi_free_objects(objects);
   return hr;
}

HRESULT APIENTRY
d3d12_dxgi_offer_resources(DXGI_DDI_ARG_OFFERRESOURCES *pArgs)
{
   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null args",
                     "pfnOfferResources: invalid argument: pArgs is NULL, "
                     "return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   return dxgi_offer("pfnOfferResources", pArgs->hDevice, pArgs->pResources,
                     pArgs->Resources, pArgs->Priority);
}

HRESULT APIENTRY
d3d12_dxgi_offer_resources1(DXGI_DDI_ARG_OFFERRESOURCES1 *pArgs)
{
   struct d3d12_present_offer_flags flags;

   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null args",
                     "pfnOfferResources1: invalid argument: pArgs is NULL, "
                     "return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }

   /* AllowDecommit 与保留位只进日志：本驱动的让出经运行时的核心层回调，没有把
    * 提交退回未提交状态这一步。 */
   flags = d3d12_present_offer_flags(pArgs->Flags.Value);
   D3D12_LOG_ONCE("flags",
                  "pfnOfferResources1: Flags=0x%x (field Flags) "
                  "AllowDecommit=%u Reserved=0x%x: the offer runs through the "
                  "runtime core layer without the decommit step, the flags do "
                  "not change it; Resources=%u Priority=%u hDevice=%p",
                  (unsigned)pArgs->Flags.Value, flags.allow_decommit ? 1u : 0u,
                  flags.reserved_bits, (unsigned)pArgs->Resources,
                  (unsigned)pArgs->Priority, (void *)(UINT_PTR)pArgs->hDevice);
   return dxgi_offer("pfnOfferResources1", pArgs->hDevice, pArgs->pResources,
                     pArgs->Resources, pArgs->Priority);
}

/* 两个收回入口的共同部分：设备、资源数组、换算与临时结果数组，然后
 * 转交设备核心表一侧的同步收回（d3d12_residency_reclaim_sync）。DXGI 的收回参数
 * 只有资源数组、结果数组与资源数，没有分页队列与分页栅栏值，调用方无从等待分页，
 * 因此走没有分页队列、同步返回的 pfnReclaimAllocationsCb。结果只在收回成功时写出
 * （失败时不改输出，理由见 d3d12_residency_reclaim_sync）。out_discarded 与
 * out_results 至多一个非空，为空的数组不写。 */
static HRESULT
dxgi_reclaim(const char *entry, DXGI_DDI_HDEVICE hDevice,
             const DXGI_DDI_HRESOURCE *pResources, UINT resources,
             BOOL *out_discarded, D3DDDI_RECLAIM_RESULT *out_results)
{
   struct d3d12_device *dev = dxgi_device(hDevice);
   D3D12DDI_HANDLE_AND_TYPE *objects = NULL;
   BOOL *discarded = NULL;
   HRESULT hr;
   UINT i;

   if (dev == NULL) {
      d3d12_log_once(entry, "null device",
                     "%s: invalid argument: hDevice is NULL, Resources=%u, no "
                     "allocation is reclaimed, return E_INVALIDARG "
                     "(0x80070057)", entry, resources);
      return E_INVALIDARG;
   }
   if (resources != 0 && pResources == NULL) {
      d3d12_log_once(entry, "null resources",
                     "%s: invalid argument: Resources=%u but pResources is NULL "
                     "(field pResources), no allocation is reclaimed, return "
                     "E_INVALIDARG (0x80070057)", entry, resources);
      return E_INVALIDARG;
   }

   hr = dxgi_resource_objects(entry, pResources, resources, &objects);
   if (FAILED(hr))
      return hr;
   if (resources != 0) {
      /* 核心层的收回要求逐对象的结果数组非空；DXGI 的结果数组是可选的，为空的
       * 时候用一块临时数组接住，收回照样做。 */
      discarded = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                            sizeof(*discarded) * (size_t)resources);
      if (discarded == NULL) {
         d3d12_log_once(entry, "result array",
                        "%s: cannot allocate the result array for %u "
                        "resources (%llu bytes), no allocation is reclaimed, "
                        "return E_OUTOFMEMORY (0x8007000e)", entry, resources,
                        (unsigned long long)(sizeof(*discarded) *
                                             (size_t)resources));
         dxgi_free_objects(objects);
         return E_OUTOFMEMORY;
      }
   }

   hr = d3d12_residency_reclaim_sync(entry, dxgi_rt_device(dev), resources,
                                     objects, discarded);
   if (SUCCEEDED(hr)) {
      unsigned discarded_count = 0;

      for (i = 0; i < resources; i++) {
         if (out_discarded != NULL)
            out_discarded[i] = discarded[i];
         if (out_results != NULL)
            out_results[i] = d3d12_present_reclaim_result(discarded[i]);
         if (discarded[i])
            discarded_count++;
      }
      d3d12_log_once(entry, "reclaimed",
                     "%s: %u resource(s) reclaimed as their heaps through "
                     "pfnReclaimAllocationsCb (synchronous, no paging fence), "
                     "discarded=%u, hDevice=%p",
                     entry, resources, discarded_count,
                     (void *)(UINT_PTR)hDevice);
   }
   if (discarded != NULL)
      HeapFree(GetProcessHeap(), 0, discarded);
   dxgi_free_objects(objects);
   return hr;
}

HRESULT APIENTRY
d3d12_dxgi_reclaim_resources(DXGI_DDI_ARG_RECLAIMRESOURCES *pArgs)
{
   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null args",
                     "pfnReclaimResources: invalid argument: pArgs is NULL, "
                     "return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   return dxgi_reclaim("pfnReclaimResources", pArgs->hDevice, pArgs->pResources,
                       pArgs->Resources, pArgs->pDiscarded, NULL);
}

HRESULT APIENTRY
d3d12_dxgi_reclaim_resources1(DXGI_DDI_ARG_RECLAIMRESOURCES1 *pArgs)
{
   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null args",
                     "pfnReclaimResources1: invalid argument: pArgs is NULL, "
                     "return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   return dxgi_reclaim("pfnReclaimResources1", pArgs->hDevice,
                       pArgs->pResources, pArgs->Resources, NULL,
                       pArgs->pResults);
}

/* ---- 多平面能力 ---------------------------------------------------------- */

/* 多平面叠加的能力与组能力都来自内核（模块文档 direct-flip/design.md 的"多平面
 * 能力"）：两个入口经同一个函数 dxgi_mpo_kernel_caps 做同一次内核查询，再按与
 * D3D 用户态驱动共用的规则（pan_wddm_display.h）折算。要问的适配器由后端表的
 * display_adapter 一项给出：kmod 的 pan_wddm_kmod_find_display_adapter 按本驱动
 * 的识别（类型查询与私有应答头）取带显示源的那一台，与 D3D 用户态驱动同一个入口
 * （"适配器与显示源"）。打开适配器、关闭与能力查询三个 D3DKMT 入口按名字从 gdi32
 * 取、不静态链接：没有这些导出的系统也要能退回"0 个平面"。 */

static SRWLOCK dxgi_mpo_lock = SRWLOCK_INIT;
static struct d3d12_dxgi_mpo_kmt dxgi_mpo_kmt;
static HMODULE dxgi_mpo_gdi32;   /* 取导出用的 gdi32 句柄，只进日志 */
static bool dxgi_mpo_resolved;   /* 已按名字取过（或单测换过） */

void
d3d12_dxgi_set_mpo_kmt_for_test(const struct d3d12_dxgi_mpo_kmt *kmt)
{
   AcquireSRWLockExclusive(&dxgi_mpo_lock);
   if (kmt != NULL) {
      dxgi_mpo_kmt = *kmt;
      dxgi_mpo_resolved = true;
   } else {
      memset(&dxgi_mpo_kmt, 0, sizeof(dxgi_mpo_kmt));
      dxgi_mpo_gdi32 = NULL;
      dxgi_mpo_resolved = false;
   }
   ReleaseSRWLockExclusive(&dxgi_mpo_lock);
}

/* 表里缺的第一个导出名；三个都在时返回 NULL。 */
static const char *
dxgi_mpo_missing_export(const struct d3d12_dxgi_mpo_kmt *kmt)
{
   if (kmt->open_adapter == NULL)
      return "D3DKMTOpenAdapterFromLuid";
   if (kmt->close_adapter == NULL)
      return "D3DKMTCloseAdapter";
   if (kmt->get_caps == NULL)
      return "D3DKMTGetMultiPlaneOverlayCaps";
   return NULL;
}

/* 取一次三个入口：进程内第一次调用时按名字从 gdi32 取，此后照抄。返回假表示缺
 * 导出，*missing 是缺的那个名字；*gdi32 只供日志。单测换过的表不再按名字取。 */
static bool
dxgi_mpo_kmt_get(struct d3d12_dxgi_mpo_kmt *kmt, HMODULE *gdi32,
                 const char **missing)
{
   bool ok;

   AcquireSRWLockExclusive(&dxgi_mpo_lock);
   if (!dxgi_mpo_resolved) {
      dxgi_mpo_gdi32 = GetModuleHandleA("gdi32.dll");
      memset(&dxgi_mpo_kmt, 0, sizeof(dxgi_mpo_kmt));
      if (dxgi_mpo_gdi32 != NULL) {
         dxgi_mpo_kmt.open_adapter = (PFND3DKMT_OPENADAPTERFROMLUID)(void *)
            GetProcAddress(dxgi_mpo_gdi32, "D3DKMTOpenAdapterFromLuid");
         dxgi_mpo_kmt.close_adapter = (PFND3DKMT_CLOSEADAPTER)(void *)
            GetProcAddress(dxgi_mpo_gdi32, "D3DKMTCloseAdapter");
         dxgi_mpo_kmt.get_caps = (PFND3DKMT_GETMULTIPLANEOVERLAYCAPS)(void *)
            GetProcAddress(dxgi_mpo_gdi32, "D3DKMTGetMultiPlaneOverlayCaps");
      }
      dxgi_mpo_resolved = true;
   }
   *kmt = dxgi_mpo_kmt;
   *gdi32 = dxgi_mpo_gdi32;
   *missing = dxgi_mpo_missing_export(&dxgi_mpo_kmt);
   ok = *missing == NULL;
   ReleaseSRWLockExclusive(&dxgi_mpo_lock);
   return ok;
}

/* 一次内核查询的结果：能力折算的输入（call_ok 为假表示没有问到）、问到的适配器
 * 的显示源个数与内核的 MaxYUVPlanes（只进日志）。 */
struct dxgi_mpo_answer {
   struct pan_wddm_mpo_kernel_caps kernel;
   unsigned max_yuv_planes;
   unsigned num_sources;
   D3DKMT_HANDLE adapter;
   NTSTATUS nt;
};

/* 能力与组能力共用的内核查询：取导出、取显示适配器、核源号、按 LUID 打开、查询、
 * 关闭。entry 是入口名，取不到回答的每一种情形写一行原因（入口名、源号、hDevice、
 * 缺的导出名或 NTSTATUS），同一入口的同一原因只写第一次；这时 answer->kernel 的
 * call_ok 为假，折算出 0 个平面。 */
static void
dxgi_mpo_kernel_caps(const char *entry, DXGI_DDI_HDEVICE hDevice,
                     D3DDDI_VIDEO_PRESENT_SOURCE_ID source,
                     struct dxgi_mpo_answer *answer)
{
   struct d3d12_device *dev = dxgi_device(hDevice);
   struct d3d12_dxgi_mpo_kmt kmt;
   const char *missing = NULL;
   D3DKMT_OPENADAPTERFROMLUID open;
   D3DKMT_CLOSEADAPTER close;
   D3DKMT_GET_MULTIPLANE_OVERLAY_CAPS query;
   HMODULE gdi32 = NULL;
   LUID luid;
   HRESULT hr;

   memset(answer, 0, sizeof(*answer));
   if (!dxgi_mpo_kmt_get(&kmt, &gdi32, &missing)) {
      d3d12_log_once(entry, "mpo exports",
                     "%s: reporting 0 planes: gdi32 export %s is missing (%s), "
                     "no kernel overlay caps are queried (nt=0x00000000, no "
                     "kernel call; VidPnSourceId=%u hDevice=%p)",
                     entry, missing,
                     gdi32 != NULL ? "gdi32.dll is loaded"
                                   : "gdi32.dll is not loaded",
                     (unsigned)source, (void *)(UINT_PTR)hDevice);
      return;
   }
   if (dev == NULL || dev->backend == NULL ||
       dev->backend->present->display_adapter == NULL) {
      d3d12_log_once(entry, "mpo device",
                     "%s: reporting 0 planes: hDevice=%p has no device backend "
                     "with a display_adapter item, the display adapter cannot be "
                     "found (VidPnSourceId=%u, no kernel call)",
                     entry, (void *)(UINT_PTR)hDevice, (unsigned)source);
      return;
   }
   hr = dev->backend->present->display_adapter(dev, &luid, &answer->num_sources);
   if (FAILED(hr)) {
      d3d12_log_once(entry, "mpo adapter",
                     "%s: reporting 0 planes: no display adapter of this driver "
                     "(display_adapter returned 0x%08lx; the kmod log names each "
                     "adapter and why it is not taken) VidPnSourceId=%u "
                     "hDevice=%p",
                     entry, (unsigned long)hr, (unsigned)source,
                     (void *)(UINT_PTR)hDevice);
      return;
   }
   if (!d3d12_present_mpo_source_ok((unsigned)source, answer->num_sources)) {
      d3d12_log_once(entry, "mpo source",
                     "%s: reporting 0 planes: VidPnSourceId=%u (field "
                     "VidPnSourceId) is outside 0 to %u, the adapter has %u "
                     "display source(s); no kernel overlay caps are queried "
                     "(nt=0x00000000, no kernel call; hDevice=%p)",
                     entry, (unsigned)source, answer->num_sources - 1,
                     answer->num_sources, (void *)(UINT_PTR)hDevice);
      return;
   }

   memset(&open, 0, sizeof(open));
   open.AdapterLuid = luid;
   answer->nt = kmt.open_adapter(&open);
   if (answer->nt != 0) {
      d3d12_log_once(entry, "mpo open adapter",
                     "%s: reporting 0 planes: D3DKMTOpenAdapterFromLuid failed "
                     "(nt=0x%08lx luid=%08lx:%08lx VidPnSourceId=%u hDevice=%p)",
                     entry, (unsigned long)answer->nt,
                     (unsigned long)(uint32_t)luid.HighPart,
                     (unsigned long)luid.LowPart, (unsigned)source,
                     (void *)(UINT_PTR)hDevice);
      return;
   }
   memset(&query, 0, sizeof(query));
   query.hAdapter = open.hAdapter;
   query.VidPnSourceId = source;
   answer->nt = kmt.get_caps(&query);
   answer->adapter = open.hAdapter;
   memset(&close, 0, sizeof(close));
   close.hAdapter = open.hAdapter;
   (void)kmt.close_adapter(&close);
   if (answer->nt != 0) {
      d3d12_log_once(entry, "mpo kernel caps",
                     "%s: reporting 0 planes: D3DKMTGetMultiPlaneOverlayCaps "
                     "failed (nt=0x%08lx hAdapter=0x%08x VidPnSourceId=%u "
                     "hDevice=%p)",
                     entry, (unsigned long)answer->nt, (unsigned)open.hAdapter,
                     (unsigned)source, (void *)(UINT_PTR)hDevice);
      return;
   }

   answer->kernel.call_ok = true;
   answer->kernel.max_planes = query.MaxPlanes;
   answer->kernel.max_rgb_planes = query.MaxRGBPlanes;
   answer->kernel.overlay_caps = query.OverlayCaps.Value;
   answer->kernel.max_stretch_factor = query.MaxStretchFactor;
   answer->kernel.max_shrink_factor = query.MaxShrinkFactor;
   answer->max_yuv_planes = query.MaxYUVPlanes;
}

HRESULT APIENTRY
d3d12_dxgi_get_multiplane_overlay_caps(
   DXGI_DDI_ARG_GETMULTIPLANEOVERLAYCAPS *pArgs)
{
   struct dxgi_mpo_answer answer;
   struct pan_wddm_mpo_caps caps;

   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null args",
                     "pfnGetMultiplaneOverlayCaps: invalid argument: pArgs is "
                     "NULL, return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   /* 出参先清零：取不到内核回答时报 0 个平面与 0 个能力组。 */
   pArgs->MultiplaneOverlayCaps.MaxPlanes = 0;
   pArgs->MultiplaneOverlayCaps.NumCapabilityGroups = 0;

   dxgi_mpo_kernel_caps("pfnGetMultiplaneOverlayCaps", pArgs->hDevice,
                        pArgs->VidPnSourceId, &answer);
   if (!answer.kernel.call_ok)
      return S_OK;

   caps = pan_wddm_mpo_caps_for(&answer.kernel);
   pArgs->MultiplaneOverlayCaps.MaxPlanes = caps.max_planes;
   pArgs->MultiplaneOverlayCaps.NumCapabilityGroups =
      caps.num_capability_groups;
   if (D3D12_DXGI_LOG_SLOT("pfnGetMultiplaneOverlayCaps", "answer")) {
      d3d12_log("pfnGetMultiplaneOverlayCaps: kernel max_planes=%u max_rgb=%u "
                "max_yuv=%u overlay_caps=0x%x stretch=%g shrink=%g -> "
                "MaxPlanes=%u NumCapabilityGroups=%u adapter sources=%u "
                "VidPnSourceId=%u hDevice=%p (nt=0x%08lx)",
                answer.kernel.max_planes, answer.kernel.max_rgb_planes,
                answer.max_yuv_planes, answer.kernel.overlay_caps,
                (double)answer.kernel.max_stretch_factor,
                (double)answer.kernel.max_shrink_factor, caps.max_planes,
                caps.num_capability_groups, answer.num_sources,
                (unsigned)pArgs->VidPnSourceId,
                (void *)(UINT_PTR)pArgs->hDevice, (unsigned long)answer.nt);
   }
   return S_OK;
}

HRESULT APIENTRY
d3d12_dxgi_get_multiplane_overlay_group_caps(
   DXGI_DDI_ARG_GETMULTIPLANEOVERLAYGROUPCAPS *pArgs)
{
   struct dxgi_mpo_answer answer;
   struct pan_wddm_mpo_group_caps group;
   enum pan_wddm_mpo_group_result result;
   DXGI_DDI_MULTIPLANE_OVERLAY_GROUP_CAPS *out;

   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null args",
                     "pfnGetMultiplaneOverlayGroupCaps: invalid argument: pArgs "
                     "is NULL, return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   out = &pArgs->MultiplaneOverlayGroupCaps;
   memset(out, 0, sizeof(*out));

   /* 与能力查询同一次内核查询、同一份折算：组 0 是那一组 RGB 平面，能力查询报
    * 0 个能力组时这里也没有组可答。 */
   dxgi_mpo_kernel_caps("pfnGetMultiplaneOverlayGroupCaps", pArgs->hDevice,
                        pArgs->VidPnSourceId, &answer);
   result = pan_wddm_mpo_group_caps_for(&answer.kernel, pArgs->GroupIndex,
                                        &group);
   if (result == PAN_WDDM_MPO_GROUP_INDEX) {
      D3D12_LOG_ONCE("group index",
                     "pfnGetMultiplaneOverlayGroupCaps: 0 planes: GroupIndex=%u "
                     "(field GroupIndex) is not below NumCapabilityGroups=1, "
                     "this driver reports one RGB capability group "
                     "(VidPnSourceId=%u hDevice=%p)",
                     (unsigned)pArgs->GroupIndex,
                     (unsigned)pArgs->VidPnSourceId,
                     (void *)(UINT_PTR)pArgs->hDevice);
      return S_OK;
   }
   if (result == PAN_WDDM_MPO_GROUP_NONE) {
      /* 内核没有答成时原因已由 dxgi_mpo_kernel_caps 写出；答成而平面数为 0 时
       * 写这一行。 */
      if (answer.kernel.call_ok)
         D3D12_LOG_ONCE("group none",
                        "pfnGetMultiplaneOverlayGroupCaps: 0 planes: the kernel "
                        "reports max_planes=%u max_rgb=%u, so there is no "
                        "capability group (GroupIndex=%u VidPnSourceId=%u "
                        "hDevice=%p)",
                        answer.kernel.max_planes, answer.kernel.max_rgb_planes,
                        (unsigned)pArgs->GroupIndex,
                        (unsigned)pArgs->VidPnSourceId,
                        (void *)(UINT_PTR)pArgs->hDevice);
      return S_OK;
   }

   out->NumPlanes = group.num_planes;
   out->MaxStretchFactor = group.max_stretch_factor;
   out->MaxShrinkFactor = group.max_shrink_factor;
   out->OverlayCaps = group.overlay_caps;
   out->StereoCaps = group.stereo_caps;
   if (D3D12_DXGI_LOG_SLOT("pfnGetMultiplaneOverlayGroupCaps", "answer")) {
      d3d12_log("pfnGetMultiplaneOverlayGroupCaps: kernel overlay_caps=0x%x "
                "stretch=%g shrink=%g -> GroupIndex=%u NumPlanes=%u "
                "OverlayCaps=0x%x StereoCaps=0x%x VidPnSourceId=%u hDevice=%p",
                answer.kernel.overlay_caps,
                (double)answer.kernel.max_stretch_factor,
                (double)answer.kernel.max_shrink_factor,
                (unsigned)pArgs->GroupIndex, group.num_planes,
                group.overlay_caps, group.stereo_caps,
                (unsigned)pArgs->VidPnSourceId,
                (void *)(UINT_PTR)pArgs->hDevice);
   }
   return S_OK;
}

HRESULT APIENTRY
d3d12_dxgi_check_multiplane_overlay_color_space_support(
   DXGI_DDI_ARG_CHECKMULTIPLANEOVERLAYCOLORSPACESUPPORT *pArgs)
{
   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null args",
                     "pfnCheckMultiplaneOverlayColorSpaceSupport: invalid "
                     "argument: pArgs is NULL, return E_INVALIDARG "
                     "(0x80070057)");
      return E_INVALIDARG;
   }
   pArgs->Supported = FALSE;
   /* 内核的叠加路径没有颜色空间查询，本驱动也没有颜色空间转换，一律回不支持。
    * 拒绝要写原因：写出格式化与颜色空间两个取值。 */
   D3D12_LOG_ONCE("color space",
                  "pfnCheckMultiplaneOverlayColorSpaceSupport: unsupported: "
                  "Format=%u ColorSpace=%u (field ColorSpace): the kernel "
                  "overlay path has no color space query and this driver has no "
                  "color space conversion, Supported is written FALSE "
                  "(VidPnSourceId=%u hDevice=%p)",
                  (unsigned)pArgs->Format, (unsigned)pArgs->ColorSpace,
                  (unsigned)pArgs->VidPnSourceId,
                  (void *)(UINT_PTR)pArgs->hDevice);
   return S_OK;
}

/* ---- D3D12 不经过的入口 --------------------------------------------------- */

/* 八个入口写同一个原因返回 DXGI_DDI_ERR_UNSUPPORTED：D3D12 的呈现与 Blt 走命令列表
 * 表的 pfnPresent 与 pfnBlt，DXGI 表的这些入口没有命令队列可以决定上下文；D3D12
 * 的交换链只有翻页模型、按下标取缓冲，不轮换资源身份。入口名传入 entry，计数也按
 * 入口分开（同一入口只写第一次），hDevice 的原值写进行里，上板据此核对运行时确实
 * 没有调用它们。 */
static HRESULT
dxgi_unsupported(const char *entry, DXGI_DDI_HDEVICE hDevice)
{
   d3d12_log_once(entry, "unsupported",
                  "%s: unsupported: hDevice=%p, D3D12 presents through the "
                  "command list pfnPresent, return DXGI_DDI_ERR_UNSUPPORTED "
                  "(0x%08lx)", entry, (void *)(UINT_PTR)hDevice,
                  (unsigned long)DXGI_DDI_ERR_UNSUPPORTED);
   return DXGI_DDI_ERR_UNSUPPORTED;
}

HRESULT APIENTRY
d3d12_dxgi_present(DXGI_DDI_ARG_PRESENT *pArgs)
{
   return dxgi_unsupported("pfnPresent",
                           pArgs != NULL ? pArgs->hDevice
                                         : (DXGI_DDI_HDEVICE)0);
}

HRESULT APIENTRY
d3d12_dxgi_present1(DXGI_DDI_ARG_PRESENT1 *pArgs)
{
   return dxgi_unsupported("pfnPresent1",
                           pArgs != NULL ? pArgs->hDevice
                                         : (DXGI_DDI_HDEVICE)0);
}

HRESULT APIENTRY
d3d12_dxgi_present1_1_6_1(DXGI1_6_1_DDI_ARG_PRESENT *pArgs)
{
   return dxgi_unsupported("pfnPresent1",
                           pArgs != NULL ? pArgs->hDevice
                                         : (DXGI_DDI_HDEVICE)0);
}

HRESULT APIENTRY
d3d12_dxgi_present_multiplane_overlay(
   DXGI_DDI_ARG_PRESENTMULTIPLANEOVERLAY *pArgs)
{
   return dxgi_unsupported("pfnPresentMultiplaneOverlay",
                           pArgs != NULL ? pArgs->hDevice
                                         : (DXGI_DDI_HDEVICE)0);
}

HRESULT APIENTRY
d3d12_dxgi_present_multiplane_overlay1(
   DXGI_DDI_ARG_PRESENTMULTIPLANEOVERLAY1 *pArgs)
{
   return dxgi_unsupported("pfnPresentMultiplaneOverlay1",
                           pArgs != NULL ? pArgs->hDevice
                                         : (DXGI_DDI_HDEVICE)0);
}

HRESULT APIENTRY
d3d12_dxgi_present_multiplane_overlay1_1_6_1(
   DXGI1_6_1_DDI_ARG_PRESENTMULTIPLANEOVERLAY *pArgs)
{
   return dxgi_unsupported("pfnPresentMultiplaneOverlay1",
                           pArgs != NULL ? pArgs->hDevice
                                         : (DXGI_DDI_HDEVICE)0);
}

HRESULT APIENTRY
d3d12_dxgi_blt(DXGI_DDI_ARG_BLT *pArgs)
{
   return dxgi_unsupported("pfnBlt",
                           pArgs != NULL ? pArgs->hDevice
                                         : (DXGI_DDI_HDEVICE)0);
}

HRESULT APIENTRY
d3d12_dxgi_blt1(DXGI_DDI_ARG_BLT1 *pArgs)
{
   return dxgi_unsupported("pfnBlt1",
                           pArgs != NULL ? pArgs->hDevice
                                         : (DXGI_DDI_HDEVICE)0);
}

HRESULT APIENTRY
d3d12_dxgi_resolve_shared_resource(DXGI_DDI_ARG_RESOLVESHAREDRESOURCE *pArgs)
{
   return dxgi_unsupported("pfnResolveSharedResource",
                           pArgs != NULL ? pArgs->hDevice
                                         : (DXGI_DDI_HDEVICE)0);
}

HRESULT APIENTRY
d3d12_dxgi_rotate_resource_identities(
   DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES *pArgs)
{
   return dxgi_unsupported("pfnRotateResourceIdentities",
                           pArgs != NULL ? pArgs->hDevice
                                         : (DXGI_DDI_HDEVICE)0);
}
