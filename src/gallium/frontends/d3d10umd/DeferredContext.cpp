/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DeferredContext.cpp --
 *    延迟上下文的驱动一侧：立即上下文的五个入口，以及延迟上下文表的驱动侧策略
 *    （从 hDevice 取本上下文、写日志、经本上下文的回调报错）。
 *
 *    一、锁
 *    延迟上下文的对象与录制不取设备锁：一个延迟上下文同时只有一个线程进来
 *    [参考: ext-src/windows-driver-docs/windows-driver-docs-pr/display/
 *    threading-model-of-user-mode-display-driver.md]，录制不碰立即上下文的 pipe。
 *    立即上下文一侧的 pfnCalcPrivateDeferredContextSize、
 *    pfnCheckDeferredContextHandleSizes 与 pfnCalcDeferredContextHandleSize 只读
 *    不变的数据，规定为自由线程、不加锁；pfnCreateDeferredContext 与
 *    pfnRecycleCreateDeferredContext 在运行时给的转发里已持设备锁，这里不再取。
 *
 *    二、错误
 *    建上下文失败（参数或私有存储缺失、接口档没有对应的表）回报 E_OUTOFMEMORY：
 *    创建的入口只允许这个码与 D3DDDIERR_DEVICEREMOVED，别的码被运行时当作致命
 *    错误。此时还没有延迟上下文，报的是立即上下文的 pfnSetErrorCb。上下文建好
 *    之后的错误一律经它自己的回调（ReportContextError）。
 *
 *    三、日志
 *    每个入口与每个成员各有一个静态计数器，经 d3d10umd_log_slot 限频：前 3 次
 *    全打，之后按详细开关每 60 / 每 1024 次一行。拒绝与诊断行写对象（上下文或
 *    设备地址）、字段（成员名、句柄类型）与取值。
 * 文档：D11-OPT-THRD
 */

#include "State.h"

#include "CommandList.h"
#include "DeferredContext.h"
#include "DcRecord.h"

namespace {

/* 延迟上下文的私有区承载 DeferredContext 本身（CalcPrivateDeferredContextSize
 * 报这个大小），句柄区放指针（ThreadPolicy.h 的 HandleSizeTable）。下面几条核对
 * 用到 SDK 结构的两件事：回调 union 的各版结构前部同序（pfnSetErrorCb 在偏移 0），
 * 句柄类型表 20 项（0～19）。 */
static_assert(offsetof(D3DWDDM2_2DDI_CORELAYER_DEVICECALLBACKS, pfnSetErrorCb) ==
              offsetof(D3D11DDI_CORELAYER_DEVICECALLBACKS, pfnSetErrorCb),
              "2.2 core-layer callbacks start with pfnSetErrorCb at offset 0");
static_assert(offsetof(D3DWDDM2_6DDI_CORELAYER_DEVICECALLBACKS, pfnSetErrorCb) ==
              offsetof(D3D11DDI_CORELAYER_DEVICECALLBACKS, pfnSetErrorCb),
              "2.6 core-layer callbacks start with pfnSetErrorCb at offset 0");
static_assert(D3DWDDM2_2DDI_HT_CACHESESSION == 19,
              "20 deferred-context handle types (0 .. 19)");
static_assert(D3D11DDI_CREATEDEVICE_FLAG_SINGLETHREADED ==
              d3d10umd_thread::CREATEDEVICE_FLAG_SINGLETHREADED,
              "single-threaded device flag value drift");

/* 立即上下文的五个入口，签名与 WDK 的 PFN 类型逐项相同（填表处直接赋给槽，
 * 这里先核一次）。 */
static_assert(std::is_same<decltype(&d3d10umd_dc::DcCalcPrivateDeferredContextSize),
                           PFND3D11DDI_CALCPRIVATEDEFERREDCONTEXTSIZE>::value,
              "DcCalcPrivateDeferredContextSize signature drift");
static_assert(std::is_same<decltype(&d3d10umd_dc::DcCreateDeferredContext),
                           PFND3D11DDI_CREATEDEFERREDCONTEXT>::value,
              "DcCreateDeferredContext signature drift");
static_assert(std::is_same<decltype(&d3d10umd_dc::DcRecycleCreateDeferredContext),
                           PFND3D11DDI_RECYCLECREATEDEFERREDCONTEXT>::value,
              "DcRecycleCreateDeferredContext signature drift");
static_assert(std::is_same<decltype(&d3d10umd_dc::DcCheckDeferredContextHandleSizes),
                           PFND3D11DDI_CHECKDEFERREDCONTEXTHANDLESIZES>::value,
              "DcCheckDeferredContextHandleSizes signature drift");
static_assert(std::is_same<decltype(&d3d10umd_dc::DcCalcDeferredContextHandleSize),
                           PFND3D11DDI_CALCDEFERREDCONTEXTHANDLESIZE>::value,
              "DcCalcDeferredContextHandleSize signature drift");

/* 驱动一侧的策略：从 hDevice 取本上下文、写日志、报错。 */
struct DriverAccess
{
   static d3d10umd_dc::DeferredContext *
   FromHandle(D3D10DDI_HDEVICE hDevice)
   {
      return static_cast<d3d10umd_dc::DeferredContext *>(hDevice.pDrvPrivate);
   }

   static void
   Log(d3d10umd_dc::DeferredContext *pCtx, const char *member,
       const char *reason, unsigned *log_count)
   {
      if (!d3d10umd_log_slot(log_count))
         return;
      DebugPrintf("d3d10umd deferred context %p: member=%s (#%u): %s\n",
                  (void *)pCtx, member, *log_count, reason);
   }

   static void
   ReportError(d3d10umd_dc::DeferredContext *pCtx, HRESULT hr)
   {
      d3d10umd_dc::ReportContextError(pCtx, hr);
   }
};

HRESULT APIENTRY DcTableRecycleCreateDeferredContext(
   D3D10DDI_HDEVICE hDevice, const D3D11DDIARG_CREATEDEFERREDCONTEXT *pArgs);

/* 填一张表：先按分类填（排除类空槽、本地句柄、命令列表、设备级原因桩，录制类先填
 * 占位），再把本层已实现的录制入口覆盖上去（DcRecord.h），最后接资源映射一类
 * （返回值带映射指针的 Map/Unmap 由另一套切片与写回实现接入）与命令列表。
 * 命令列表放在最后：七项命令列表成员与 pfnDestroyDevice 由 CommandList.h 的
 * CommandListEntries 换掉（销毁连录制流一起放）；pfnRecycleCreateDeferredContext
 * 换成本文件重填整张表的 DcTableRecycleCreateDeferredContext——ContextControl 的
 * 版本只填分类占位，回收之后录制入口会退回"not recorded yet"。 */
template <class Access, class Funcs>
void
FillDeferredTable(d3d10umd_dc::DeferredContext *pCtx, Funcs *pTable)
{
   d3d10umd_dc::FillContextTable<Access, Funcs>(pTable, pCtx);
   d3d10umd_record::FillRecordTable<d3d10umd_record::DriverAccess, Funcs>(pTable);
   d3d10umd_record::FillMapTable<d3d10umd_record::DriverAccess, Funcs>(pTable);
   d3d10umd_cl::FillCommandListTable<d3d10umd_record::DriverAccess, Funcs>(pTable);
   if constexpr (d3d10umd_dc::Has_pfnRecycleCreateDeferredContext<Funcs>::value) {
      if (pTable != NULL)
         pTable->pfnRecycleCreateDeferredContext =
            &DcTableRecycleCreateDeferredContext;
   }
}

/* 按接口档选延迟上下文表的版本，与立即上下文的填表选择相同：本驱动只收 11.1
 * 及其后的接口，所以这里只有这六档。返回是否填上了。 */
template <class Access>
bool
FillTableForInterface(d3d10umd_dc::DeferredContext *pCtx, unsigned ddi_interface,
                      const D3D11DDIARG_CREATEDEFERREDCONTEXT *pArgs)
{
   using namespace d3d10umd_dc;

   switch (ddi_interface) {
   case D3D11_1_DDI_INTERFACE_VERSION:
      FillDeferredTable<Access>(
         pCtx, ContextTable((D3D11_1DDI_DEVICEFUNCS *)nullptr, pArgs));
      return true;
   case D3DWDDM1_3_DDI_INTERFACE_VERSION:
      FillDeferredTable<Access>(
         pCtx, ContextTable((D3DWDDM1_3DDI_DEVICEFUNCS *)nullptr, pArgs));
      return true;
   case D3DWDDM2_0_DDI_INTERFACE_VERSION:
      FillDeferredTable<Access>(
         pCtx, ContextTable((D3DWDDM2_0DDI_DEVICEFUNCS *)nullptr, pArgs));
      return true;
   case D3DWDDM2_1_DDI_INTERFACE_VERSION:
      FillDeferredTable<Access>(
         pCtx, ContextTable((D3DWDDM2_1DDI_DEVICEFUNCS *)nullptr, pArgs));
      return true;
   case D3DWDDM2_2_DDI_INTERFACE_VERSION:
      FillDeferredTable<Access>(
         pCtx, ContextTable((D3DWDDM2_2DDI_DEVICEFUNCS *)nullptr, pArgs));
      return true;
   case D3DWDDM2_6_DDI_INTERFACE_VERSION:
      FillDeferredTable<Access>(
         pCtx, ContextTable((D3DWDDM2_6DDI_DEVICEFUNCS *)nullptr, pArgs));
      return true;
   default:
      return false;
   }
}

/* 上下文建好之后的本上下文状态（三个入口共用）。 */
void
InitCommon(d3d10umd_dc::DeferredContext *pCtx, Device *pDevice,
           const D3D11DDIARG_CREATEDEFERREDCONTEXT *pArgs, unsigned ddi_interface)
{
   memset(pCtx, 0, sizeof *pCtx);
   pCtx->device = pDevice;
   pCtx->hSelf = pArgs->hDrvContext;
   pCtx->hRTCoreLayer = pArgs->hRTCoreLayer;
   /* 回调 union 的各版结构前部同序（上面的 static_assert 核对了偏移），取同一
    * 成员即可。 */
   pCtx->um_callbacks = pArgs->p11UMCallbacks;
   pCtx->ddi_interface = ddi_interface;
   pCtx->state = d3d10umd_thread::DC_STATE_RECORDING;
}

/* 回收重建（立即上下文的表与延迟上下文的表共用）。任何状态下都合法
 * ：放弃之后上下文已回到录制中，运行时接着回收。WDK 页
 * 要求它像 CreateDeferredContext 一样清空管线状态 [参考: ext-src/
 * windows-driver-docs/windows-driver-docs-pr/display/
 * introduction-to-deferred-contexts.md:38]：录制流与登记表清空、整张表重填。
 * 回收重建给的还是同一个上下文句柄的内存（驱动要回收的就是句柄指向的内存
 * [参考: 同目录 supporting-command-lists.md:65]），所以旧流可以就地放掉。 */
HRESULT
RecycleContext(const char *entry, d3d10umd_dc::DeferredContext *pCtx,
               Device *pDevice, const D3D11DDIARG_CREATEDEFERREDCONTEXT *pArgs)
{
   using namespace d3d10umd_thread;

   DcStateAnswer answer = DcStateTransition(
      pCtx->state, DC_EVENT_RECYCLE_CREATE_DEFERRED_CONTEXT);
   if (!answer.legal) {
      static unsigned log_count = 0;
      if (d3d10umd_log_slot(&log_count)) {
         DebugPrintf("%s: context=%p state=%d event=%s: %s; the context is reset "
                     "anyway (#%u)\n", entry, (void *)pCtx, (int)pCtx->state,
                     DcEventName(DC_EVENT_RECYCLE_CREATE_DEFERRED_CONTEXT),
                     answer.reason, log_count);
      }
   }

   const DcState before = pCtx->state;
   const unsigned dropped = d3d10umd_record::StreamOf(pCtx)->records;

   d3d10umd_dc::LocalResourceFreeAll(pCtx);
   d3d10umd_record::StreamClear(d3d10umd_record::StreamOf(pCtx));
   pCtx->state = DC_STATE_RECORDING;
   pCtx->device = pDevice;
   pCtx->hSelf = pArgs->hDrvContext;
   pCtx->hRTCoreLayer = pArgs->hRTCoreLayer;
   pCtx->um_callbacks = pArgs->p11UMCallbacks;
   pCtx->ddi_interface = pDevice->ddi_interface;

   if (!FillTableForInterface<DriverAccess>(pCtx, pCtx->ddi_interface, pArgs)) {
      static unsigned log_count = 0;
      if (d3d10umd_log_slot(&log_count)) {
         DebugPrintf("%s: REJECT (context=%p Interface=0x%08x, reason=no "
                     "deferred-context table for this interface) (#%u)\n",
                     entry, (void *)pCtx, pCtx->ddi_interface, log_count);
      }
      return E_OUTOFMEMORY;
   }

   static unsigned log_count = 0;
   if (d3d10umd_log_slot(&log_count)) {
      DebugPrintf("%s: context=%p state %s -> %s, %u recorded records dropped, "
                  "table refilled (#%u)\n", entry, (void *)pCtx,
                  DcStateName(before), DcStateName(pCtx->state), dropped,
                  log_count);
   }
   return S_OK;
}

/* 延迟上下文的表里的回收重建。上下文取 pArgs->hDrvContext（与立即上下文的表的
 * 版本相同）；hDevice 是哪一个上下文 WDK 页没有写明 [参考: ext-src/
 * windows-driver-docs-ddi/wdk-ddi-src/content/d3d10umddi/
 * nc-d3d10umddi-pfnd3d11ddi_recyclecreatedeferredcontext.md]，所以不用它。设备
 * 取上下文里记着的立即上下文。 */
HRESULT APIENTRY
DcTableRecycleCreateDeferredContext(
   D3D10DDI_HDEVICE hDevice, const D3D11DDIARG_CREATEDEFERREDCONTEXT *pArgs)
{
   d3d10umd_dc::DeferredContext *pCtx =
      pArgs != NULL
         ? static_cast<d3d10umd_dc::DeferredContext *>(pArgs->hDrvContext.pDrvPrivate)
         : NULL;
   Device *pDevice = pCtx != NULL ? pCtx->device : NULL;

   if (pCtx == NULL || pDevice == NULL) {
      static unsigned log_count = 0;
      if (d3d10umd_log_slot(&log_count)) {
         DebugPrintf("%s: REJECT (hDevice=%p args=%p context=%p device=%p, "
                     "reason=missing arguments, private storage, or the context "
                     "was destroyed and has no immediate context) (#%u)\n",
                     __func__, hDevice.pDrvPrivate, (const void *)pArgs,
                     (void *)pCtx, (void *)pDevice, log_count);
      }
      return E_OUTOFMEMORY;
   }
   return RecycleContext(__func__, pCtx, pDevice, pArgs);
}

} /* namespace */

namespace d3d10umd_dc {

using namespace d3d10umd_thread;

SIZE_T APIENTRY
DcCalcPrivateDeferredContextSize(
   D3D10DDI_HDEVICE hDevice,
   const D3D11DDIARG_CALCPRIVATEDEFERREDCONTEXTSIZE *pArgs)
{
   LOG_ENTRYPOINT_RATELIMITED();

   (void)hDevice;
   (void)pArgs;
   /* 私有区要放上下文对象与它后面的录制流（DcRecord.h 的第一节）：运行时不另给
    * 录制用的内存，pfnCreateDeferredContext 与 pfnRecycleCreateDeferredContext 在
    * 这一块内存上建对象。 */
   return (SIZE_T)d3d10umd_record::DeferredContextBytes();
}

void APIENTRY
DcCreateDeferredContext(
   D3D10DDI_HDEVICE hDevice,
   const D3D11DDIARG_CREATEDEFERREDCONTEXT *pArgs)
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   DeferredContext *pCtx =
      pArgs != NULL ? static_cast<DeferredContext *>(pArgs->hDrvContext.pDrvPrivate)
                    : NULL;

   if (pDevice == NULL || pArgs == NULL || pCtx == NULL) {
      static unsigned log_count = 0;
      if (d3d10umd_log_slot(&log_count)) {
         DebugPrintf("%s: REJECT (device=%p args=%p context=%p, reason=missing "
                     "device, arguments or private storage) (#%u)\n", __func__,
                     (void *)pDevice, (const void *)pArgs, (void *)pCtx,
                     log_count);
      }
      if (pDevice != NULL)
         pDevice->UMCallbacks.pfnSetErrorCb(pDevice->hRTCoreLayer, E_OUTOFMEMORY);
      return;
   }

   const unsigned ddi_interface = pDevice->ddi_interface;
   InitCommon(pCtx, pDevice, pArgs, ddi_interface);
   d3d10umd_record::StreamInit(d3d10umd_record::StreamOf(pCtx));

   if (!FillTableForInterface<DriverAccess>(pCtx, ddi_interface, pArgs)) {
      static unsigned log_count = 0;
      if (d3d10umd_log_slot(&log_count)) {
         DebugPrintf("%s: REJECT (context=%p Interface=0x%08x, reason=no "
                     "deferred-context table for this interface; D3D10 devices "
                     "do not create deferred contexts) (#%u)\n", __func__,
                     (void *)pCtx, ddi_interface, log_count);
      }
      ReportContextError(pCtx, E_OUTOFMEMORY);
      ResetContext(pCtx);
      return;
   }

   static unsigned log_count = 0;
   if (d3d10umd_log_slot(&log_count)) {
      DebugPrintf("%s: context=%p Interface=0x%08x state=%s, table filled (#%u)\n",
                  __func__, (void *)pCtx, ddi_interface,
                  d3d10umd_thread::DcStateName(pCtx->state), log_count);
   }
}

HRESULT APIENTRY
DcRecycleCreateDeferredContext(
   D3D10DDI_HDEVICE hDevice,
   const D3D11DDIARG_CREATEDEFERREDCONTEXT *pArgs)
{
   LOG_ENTRYPOINT_RATELIMITED();

   Device *pDevice = CastDevice(hDevice);
   DeferredContext *pCtx =
      pArgs != NULL ? static_cast<DeferredContext *>(pArgs->hDrvContext.pDrvPrivate)
                    : NULL;

   if (pDevice == NULL || pArgs == NULL || pCtx == NULL) {
      static unsigned log_count = 0;
      if (d3d10umd_log_slot(&log_count)) {
         DebugPrintf("%s: REJECT (device=%p args=%p context=%p, reason=missing "
                     "device, arguments or private storage) (#%u)\n", __func__,
                     (void *)pDevice, (const void *)pArgs, (void *)pCtx,
                     log_count);
      }
      return E_OUTOFMEMORY;
   }

   return RecycleContext(__func__, pCtx, pDevice, pArgs);
}

void APIENTRY
DcCheckDeferredContextHandleSizes(
   D3D10DDI_HDEVICE hDevice,
   UINT *pHSizes,
   D3D11DDI_HANDLESIZE *pHandleSizes)
{
   LOG_ENTRYPOINT_RATELIMITED();

   if (pHSizes == NULL) {
      static unsigned log_count = 0;
      if (d3d10umd_log_slot(&log_count)) {
         DebugPrintf("%s: REJECT (device=%p pHSizes=NULL, reason=no place for "
                     "the count); answer nothing (#%u)\n", __func__,
                     (void *)CastDevice(hDevice), log_count);
      }
      return;
   }

   const unsigned requested = pHandleSizes != NULL ? *pHSizes : 0u;
   const unsigned filled = CheckHandleSizes(pHSizes, pHandleSizes,
                                             (unsigned)sizeof(void *));

   if (pHandleSizes == NULL) {
      static unsigned log_count = 0;
      if (d3d10umd_log_slot(&log_count))
         DebugPrintf("%s: device=%p count poll: %u handle types (#%u)\n", __func__,
                     (void *)CastDevice(hDevice), filled, log_count);
   } else {
      if (requested < d3d10umd_thread::HANDLE_TYPE_COUNT) {
         static unsigned log_count = 0;
         if (d3d10umd_log_slot(&log_count)) {
            DebugPrintf("%s: REJECT (device=%p requested=%u of %u, reason=the "
                        "array is shorter than the handle type table); types "
                        "%u..%u are not reported (#%u)\n", __func__,
                        (void *)CastDevice(hDevice), requested,
                        d3d10umd_thread::HANDLE_TYPE_COUNT, filled,
                        d3d10umd_thread::HANDLE_TYPE_COUNT - 1u, log_count);
         }
      }
      static unsigned log_count = 0;
      if (d3d10umd_log_slot(&log_count))
         DebugPrintf("%s: device=%p array poll: filled %u handle types (#%u)\n",
                     __func__, (void *)CastDevice(hDevice), filled, log_count);
   }
}

SIZE_T APIENTRY
DcCalcDeferredContextHandleSize(
   D3D10DDI_HDEVICE hDevice,
   D3D11DDI_HANDLETYPE HandleType,
   void *pHandle)
{
   LOG_ENTRYPOINT_RATELIMITED();

   HandleSizeAnswer answer =
      CalcDcHandleSize((unsigned)HandleType, (unsigned)sizeof(void *));

   if (answer.size == 0) {
      static unsigned log_count = 0;
      if (d3d10umd_log_slot(&log_count)) {
         DebugPrintf("%s: REJECT (device=%p type=%u handle=%p, reason=%s); "
                     "answer 0 (#%u)\n", __func__, (void *)CastDevice(hDevice),
                     (unsigned)HandleType, pHandle, answer.reason, log_count);
      }
   }
   return (SIZE_T)answer.size;
}

} /* namespace d3d10umd_dc */
