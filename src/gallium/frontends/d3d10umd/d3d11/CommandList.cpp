/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * CommandList.cpp --
 *    立即上下文一侧的两项命令列表入口：报私有区大小，以及在立即上下文上执行命令
 *    列表（清空状态、重放、清空状态）。
 *
 *    锁：执行入口在运行时表里是加锁的转发（Device.cpp 填表之后由单线程标志与开关
 *    决定装不装，见 DeviceLock.h），进到这里时设备锁已经取好，这里不再取；重放调
 *    设备里的原实现副本（Device::inner_funcs），不经转发。设备没有原实现副本时
 *    （开关关或带单线程标志，此时运行时不建延迟上下文、没有命令列表）写一行原因
 *    并按空列表执行，不会读到没有填过的表。
 *
 *    表版本：原实现副本按建设备时的接口填。各版接口的表都是 2.6 表的前缀，重放与
 *    清空按这一版的成员逐个调用，所以按 ddi_interface 选表，取同一块内存的不同类型。
 *
 *    日志：执行入口的失败（不认识的句柄、重放不出来的记录）经 DriverAccess::Log 写
 *    一行原因；CommandListExecute 只允许 E_OUTOFMEMORY 与 D3DDDIERR_DEVICEREMOVED，
 *    其它错误被运行时当作致命错误，所以这些情况不报错、按空列表执行。
 * 文档：D11-OPT-THRD
 */

#include "State.h"

#include "CommandList.h"
#include "UavBindPolicy.h"

namespace {

/* 两项立即上下文入口的签名与 WDK 的 PFN 类型逐项相同（Device.cpp 与 DeviceFuncsWddm.cpp
 * 直接把它们赋给槽）。 */
static_assert(
   std::is_same<decltype(&d3d10umd_cl::CalcPrivateCommandListSize),
                PFND3D11DDI_CALCPRIVATECOMMANDLISTSIZE>::value,
   "CalcPrivateCommandListSize signature drift");
static_assert(
   std::is_same<decltype(&d3d10umd_cl::ImmediateCommandListExecute),
                PFND3D11DDI_COMMANDLISTEXECUTE>::value,
   "ImmediateCommandListExecute signature drift");

/* 各版接口的表都是 2.6 表的前缀：清空状态用到的成员在较短的表里偏移相同。 */
static_assert(offsetof(D3DWDDM2_6DDI_DEVICEFUNCS, pfnSetRenderTargets) ==
              offsetof(D3D11_1DDI_DEVICEFUNCS, pfnSetRenderTargets),
              "command list state members are a prefix of the 2.6 table");
static_assert(offsetof(D3DWDDM2_6DDI_DEVICEFUNCS, pfnCsSetUnorderedAccessViews) ==
              offsetof(D3D11_1DDI_DEVICEFUNCS, pfnCsSetUnorderedAccessViews),
              "command list state members are a prefix of the 2.6 table");

/* 清空状态时可读写资源的槽数按设备的功能等级取（11_0 及以下 8、11_1 为 64），
 * 与两个 UAV 绑定入口的上限相同，11_1 设备上 8～63 号槽也被清掉。 */
template <class Table>
void
RunImmediate(Device *pDevice, D3D10DDI_HDEVICE hDevice,
             D3D11DDI_HCOMMANDLIST hCommandList)
{
   d3d10umd_cl::ExecuteList<d3d10umd_record::DriverAccess, Table>(
      (Table *)pDevice->inner_funcs, hDevice, hCommandList,
      d3d10umd_uavbind::SlotsForPipelineLevel(pDevice->pipeline_level));
}

} /* namespace */

namespace d3d10umd_cl {

SIZE_T APIENTRY
CalcPrivateCommandListSize(
   D3D10DDI_HDEVICE hDevice,
   const D3D11DDIARG_CREATECOMMANDLIST *pArgs)
{
   LOG_ENTRYPOINT_RATELIMITED();

   static unsigned log_count = 0;

   /* 私有区只放命令列表对象（共享体与录制流在堆上）；运行时给的内存大小按这个值，
    * 运行时不重新分配它。 */
   if (d3d10umd_log_slot(&log_count))
      DebugPrintf("%s: device=%p deferred-context=%p: %u bytes (the command list "
                  "object; the recorded stream lives on the heap) (#%u)\n",
                  __func__, (void *)CastDevice(hDevice),
                  pArgs != NULL ? pArgs->hDeferredContext.pDrvPrivate : NULL,
                  (unsigned)sizeof(CommandList), log_count);
   return (SIZE_T)sizeof(CommandList);
}

void APIENTRY
ImmediateCommandListExecute(
   D3D10DDI_HDEVICE hDevice, D3D11DDI_HCOMMANDLIST hCommandList)
{
   LOG_ENTRYPOINT();

   static unsigned log_count = 0;
   Device *pDevice = CastDevice(hDevice);

   if (pDevice == NULL) {
      if (d3d10umd_log_slot(&log_count))
         DebugPrintf("%s: REJECT (command list=%p, reason=hDevice has no device); "
                     "nothing is executed (#%u)\n", __func__,
                     hCommandList.pDrvPrivate, log_count);
      return;
   }

   /* 没有原实现副本时运行时不建延迟上下文、也没有命令列表；写一行原因之后只执行
    * 两次清空是不行的（没有表可清），因此整条跳过。 */
   if (!pDevice->locks_installed) {
      if (d3d10umd_log_slot(&log_count))
         DebugPrintf("%s: REJECT (device=%p command list=%p, reason=this device has "
                     "no original function table copy (locks are not installed, "
                     "so no deferred context exists)); nothing is executed "
                     "(#%u)\n", __func__, (void *)pDevice, hCommandList.pDrvPrivate,
                     log_count);
      return;
   }

   switch (pDevice->ddi_interface) {
   case D3D11_1_DDI_INTERFACE_VERSION:
      RunImmediate<D3D11_1DDI_DEVICEFUNCS>(pDevice, hDevice, hCommandList);
      return;
   case D3DWDDM1_3_DDI_INTERFACE_VERSION:
      RunImmediate<D3DWDDM1_3DDI_DEVICEFUNCS>(pDevice, hDevice, hCommandList);
      return;
   case D3DWDDM2_0_DDI_INTERFACE_VERSION:
      RunImmediate<D3DWDDM2_0DDI_DEVICEFUNCS>(pDevice, hDevice, hCommandList);
      return;
   case D3DWDDM2_1_DDI_INTERFACE_VERSION:
      RunImmediate<D3DWDDM2_1DDI_DEVICEFUNCS>(pDevice, hDevice, hCommandList);
      return;
   case D3DWDDM2_2_DDI_INTERFACE_VERSION:
      RunImmediate<D3DWDDM2_2DDI_DEVICEFUNCS>(pDevice, hDevice, hCommandList);
      return;
   case D3DWDDM2_6_DDI_INTERFACE_VERSION:
      RunImmediate<D3DWDDM2_6DDI_DEVICEFUNCS>(pDevice, hDevice, hCommandList);
      return;
   default:
      if (d3d10umd_log_slot(&log_count))
         DebugPrintf("%s: REJECT (device=%p Interface=0x%08x command list=%p, "
                     "reason=D3D10 devices and interfaces before 11.1 do not "
                     "create command lists); nothing is executed (#%u)\n",
                     __func__, (void *)pDevice, pDevice->ddi_interface,
                     hCommandList.pDrvPrivate, log_count);
      return;
   }
}

} /* namespace d3d10umd_cl */
