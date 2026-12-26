/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DeviceLock.cpp --
 *    设备锁的驱动一侧：按接口版本给运行时的表装加锁的转发、运行时搬表时重填、
 *    以及自由线程与命令列表的开关的读取。
 *
 *    转发的模板与锁在 DeviceLock.h；本文件给出设备一侧的三件事（从 hDevice 取
 *    Device、Device 的锁、Device 里的原表副本），并按 D3D10DDIARG_CREATEDEVICE 的
 *    接口版本选出该版本的表类型。各版接口的表共用同一块内存（结构体里的 union），
 *    类型只决定大小与成员签名。
 *
 *    建设备时还记下分摊处理回调（pfnPerformAmortizedProcessingCb）与核心层句柄，
 *    放在锁结构里：提交类入口（Flush 与呈现）的转发放锁之后调它，回调里运行时
 *    可能处理延迟销毁并回调进驱动的销毁入口，不能在锁内调。
 *
 *     DXGI 表与视频表不在 Device 的内嵌副本里：DXGI 表每次建设备由运行时给一块
 *    内存，视频表每次调 RetrieveSubObject 由运行时给，二者都可能换位置，而转发
 *    要调的原实现必须稳定。实现本身与设备无关，所以两张表各按版本留一份进程内
 *    副本（放在各自的 .cpp），第一个取表的线程在 InitLock 内填副本、拷贝到运行时
 *    的表、装转发。两份副本都只读，多个设备共用。
 *
 *    开关每进程只写一行日志，取值每次调用都重算：读环境变量与两处文件的开销只在
 *    建设备时发生，重算避免并发建设备时共享缓存的竞争。
 * 文档：D11-OPT-THRD
 */

#include "State.h"

#include "DeviceLock.h"

extern "C" IMAGE_DOS_HEADER __ImageBase;   /* 本 DLL 自己的 HMODULE（DxgiFns.cpp 同用法） */

namespace {

struct DriverDeviceAccess
{
   typedef Device Dev;

   static Device *
   FromHandle(D3D10DDI_HDEVICE hDevice)
   {
      return CastDevice(hDevice);
   }

   static d3d10umd_lock::DeviceLock *
   LockOf(Device *pDevice)
   {
      return &pDevice->lock;
   }

   template <class Funcs>
   static Funcs *
   InnerOf(Device *pDevice)
   {
      return reinterpret_cast<Funcs *>(pDevice->inner_funcs);
   }

   /* 提交类入口的转发在放锁之后调一次分摊处理回调（实现见下）。 */
   static void
   CallAmortized(Device *pDevice)
   {
      d3d10umd_lock::CallAmortizedProcessing(pDevice);
   }
};

/* 原表副本的大小按最长的 2.6 表定（178 项）。各版接口的表都是它的前缀，逐档
 * 核对一次，加新的、更长的表版本时这里先报错。 */
static_assert(sizeof(D3D10DDI_DEVICEFUNCS) <= sizeof(D3DWDDM2_6DDI_DEVICEFUNCS),
              "inner_funcs holds the longest device funcs table (WDDM 2.6)");
static_assert(sizeof(D3D10_1DDI_DEVICEFUNCS) <= sizeof(D3DWDDM2_6DDI_DEVICEFUNCS),
              "inner_funcs holds the longest device funcs table (WDDM 2.6)");
static_assert(sizeof(D3D11_1DDI_DEVICEFUNCS) <= sizeof(D3DWDDM2_6DDI_DEVICEFUNCS),
              "inner_funcs holds the longest device funcs table (WDDM 2.6)");
static_assert(sizeof(D3DWDDM1_3DDI_DEVICEFUNCS) <= sizeof(D3DWDDM2_6DDI_DEVICEFUNCS),
              "inner_funcs holds the longest device funcs table (WDDM 2.6)");
static_assert(sizeof(D3DWDDM2_0DDI_DEVICEFUNCS) <= sizeof(D3DWDDM2_6DDI_DEVICEFUNCS),
              "inner_funcs holds the longest device funcs table (WDDM 2.6)");
static_assert(sizeof(D3DWDDM2_1DDI_DEVICEFUNCS) <= sizeof(D3DWDDM2_6DDI_DEVICEFUNCS),
              "inner_funcs holds the longest device funcs table (WDDM 2.6)");
static_assert(sizeof(D3DWDDM2_2DDI_DEVICEFUNCS) <= sizeof(D3DWDDM2_6DDI_DEVICEFUNCS),
              "inner_funcs holds the longest device funcs table (WDDM 2.6)");

/* 按 pCreateData->Interface 选表类型装转发。接口档与 CreateDevice 的填表选择
 * 相同；回调给出的接口必是 CreateDevice 收下的那一个。 */
template <class Funcs>
static bool
InstallTable(D3D10DDIARG_CREATEDEVICE *pCreateData, Device *pDevice, Funcs *table,
             bool switch_on)
{
   return d3d10umd_lock::InstallLockedTableIfWanted<DriverDeviceAccess, Funcs>(
      table, pDevice, switch_on, pCreateData->Flags);
}

} /* namespace */

bool
d3d10umd_device_locks_install(D3D10DDIARG_CREATEDEVICE *pCreateData, Device *pDevice)
{
   const bool switch_on = d3d10umd_lock::ThreadingEnabled(__func__);
   bool installed = false;

   switch (pCreateData->Interface) {
   case D3D10_0_DDI_INTERFACE_VERSION:
   case D3D10_0_x_DDI_INTERFACE_VERSION:
   case D3D10_0_7_DDI_INTERFACE_VERSION:
      installed = InstallTable(pCreateData, pDevice, pCreateData->pDeviceFuncs,
                               switch_on);
      break;
   case D3D10_1_DDI_INTERFACE_VERSION:
   case D3D10_1_x_DDI_INTERFACE_VERSION:
   case D3D10_1_7_DDI_INTERFACE_VERSION:
      installed = InstallTable(pCreateData, pDevice, pCreateData->p10_1DeviceFuncs,
                               switch_on);
      break;
   case D3D11_1_DDI_INTERFACE_VERSION:
      installed = InstallTable(pCreateData, pDevice, pCreateData->p11_1DeviceFuncs,
                               switch_on);
      break;
   case D3DWDDM1_3_DDI_INTERFACE_VERSION:
      installed = InstallTable(pCreateData, pDevice, pCreateData->pWDDM1_3DeviceFuncs,
                               switch_on);
      break;
   case D3DWDDM2_0_DDI_INTERFACE_VERSION:
      installed = InstallTable(pCreateData, pDevice, pCreateData->pWDDM2_0DeviceFuncs,
                               switch_on);
      break;
   case D3DWDDM2_1_DDI_INTERFACE_VERSION:
      installed = InstallTable(pCreateData, pDevice, pCreateData->pWDDM2_1DeviceFuncs,
                               switch_on);
      break;
   case D3DWDDM2_2_DDI_INTERFACE_VERSION:
      installed = InstallTable(pCreateData, pDevice, pCreateData->pWDDM2_2DeviceFuncs,
                               switch_on);
      break;
   case D3DWDDM2_6_DDI_INTERFACE_VERSION:
      installed = InstallTable(pCreateData, pDevice, pCreateData->pWDDM2_6DeviceFuncs,
                               switch_on);
      break;
   default:
      DebugPrintf("%s: no device funcs table for device=%p Interface=0x%08x; "
                  "the device lock is not installed\n", __func__,
                  (void *)pDevice, pCreateData->Interface);
      return false;
   }

   if (!installed) {
      /* 原因写全：开关的取值与单线程标志（两者都会让表保持原实现）。 */
      DebugPrintf("%s: device lock not installed (device=%p Interface=0x%08x "
                  "Flags=0x%08x, threading switch %s, single-threaded flag %s); "
                  "the runtime table keeps the plain implementations\n", __func__,
                  (void *)pDevice, pCreateData->Interface, pCreateData->Flags,
                  switch_on ? "on" : "off",
                  (pCreateData->Flags &
                   d3d10umd_thread::CREATEDEVICE_FLAG_SINGLETHREADED)
                      ? "set" : "clear");
      return false;
   }

   /* 分摊处理回调（pfnPerformAmortizedProcessingCb）：只有 11.x 的核心层回调
    * 结构有这一项，10.x 没有。各版 11.x 结构的前部同序（Device.cpp 的
    * static_assert 核对 2.0 起是 11 的前缀），按 11 结构读这一项在 11.1、1.3 与
    * 2.x 接口上都成立。提交类入口的转发在放锁之后用它。 */
   if (pCreateData->Interface >= D3D11_1_DDI_INTERFACE_VERSION &&
       pCreateData->p11UMCallbacks != NULL &&
       pCreateData->p11UMCallbacks->pfnPerformAmortizedProcessingCb != NULL) {
      pDevice->lock.amortized_cb =
         reinterpret_cast<void *>(
            pCreateData->p11UMCallbacks->pfnPerformAmortizedProcessingCb);
      pDevice->lock.amortized_core_layer = pCreateData->hRTCoreLayer.handle;
   }

   DebugPrintf("%s: device lock installed (device=%p Interface=0x%08x) with "
               "threading switch on and no single-threaded flag; the immediate "
               "context entry points take the lock, CalcPrivate/Check and "
               "DestroyDevice do not; amortized processing callback %s\n",
               __func__, (void *)pDevice, pCreateData->Interface,
               pDevice->lock.amortized_cb != NULL ? "available" : "not provided");
   return true;
}

void
d3d10umd_device_locks_relocate(Device *pDevice, void *table)
{
   if (!pDevice->locks_installed || table == nullptr)
      return;

   switch (pDevice->ddi_interface) {
   case D3D10_0_DDI_INTERFACE_VERSION:
   case D3D10_0_x_DDI_INTERFACE_VERSION:
   case D3D10_0_7_DDI_INTERFACE_VERSION:
      d3d10umd_lock::RelocateLockedTable<DriverDeviceAccess, D3D10DDI_DEVICEFUNCS>(
         reinterpret_cast<D3D10DDI_DEVICEFUNCS *>(table), pDevice);
      break;
   case D3D10_1_DDI_INTERFACE_VERSION:
   case D3D10_1_x_DDI_INTERFACE_VERSION:
   case D3D10_1_7_DDI_INTERFACE_VERSION:
      d3d10umd_lock::RelocateLockedTable<DriverDeviceAccess, D3D10_1DDI_DEVICEFUNCS>(
         reinterpret_cast<D3D10_1DDI_DEVICEFUNCS *>(table), pDevice);
      break;
   case D3D11_1_DDI_INTERFACE_VERSION:
      d3d10umd_lock::RelocateLockedTable<DriverDeviceAccess, D3D11_1DDI_DEVICEFUNCS>(
         reinterpret_cast<D3D11_1DDI_DEVICEFUNCS *>(table), pDevice);
      break;
   case D3DWDDM1_3_DDI_INTERFACE_VERSION:
      d3d10umd_lock::RelocateLockedTable<DriverDeviceAccess, D3DWDDM1_3DDI_DEVICEFUNCS>(
         reinterpret_cast<D3DWDDM1_3DDI_DEVICEFUNCS *>(table), pDevice);
      break;
   case D3DWDDM2_0_DDI_INTERFACE_VERSION:
      d3d10umd_lock::RelocateLockedTable<DriverDeviceAccess, D3DWDDM2_0DDI_DEVICEFUNCS>(
         reinterpret_cast<D3DWDDM2_0DDI_DEVICEFUNCS *>(table), pDevice);
      break;
   case D3DWDDM2_1_DDI_INTERFACE_VERSION:
      d3d10umd_lock::RelocateLockedTable<DriverDeviceAccess, D3DWDDM2_1DDI_DEVICEFUNCS>(
         reinterpret_cast<D3DWDDM2_1DDI_DEVICEFUNCS *>(table), pDevice);
      break;
   case D3DWDDM2_2_DDI_INTERFACE_VERSION:
      d3d10umd_lock::RelocateLockedTable<DriverDeviceAccess, D3DWDDM2_2DDI_DEVICEFUNCS>(
         reinterpret_cast<D3DWDDM2_2DDI_DEVICEFUNCS *>(table), pDevice);
      break;
   case D3DWDDM2_6_DDI_INTERFACE_VERSION:
      d3d10umd_lock::RelocateLockedTable<DriverDeviceAccess, D3DWDDM2_6DDI_DEVICEFUNCS>(
         reinterpret_cast<D3DWDDM2_6DDI_DEVICEFUNCS *>(table), pDevice);
      break;
   default:
      break;
   }
}

void
d3d10umd_lock::CallAmortizedProcessing(void *device)
{
   Device *pDevice = static_cast<Device *>(device);
   PFND3D11DDI_PERFORM_AMORTIZED_PROCESSING_CB callback;

   if (pDevice == NULL || pDevice->lock.amortized_cb == NULL)
      return;

   callback = reinterpret_cast<PFND3D11DDI_PERFORM_AMORTIZED_PROCESSING_CB>(
      pDevice->lock.amortized_cb);
   callback(D3D10DDI_HRTCORELAYER{ pDevice->lock.amortized_core_layer });
}

bool
d3d10umd_lock::ThreadingEnabled(const char *where)
{
   const d3d10umd_thread::ThreadingSwitchSpec &spec = d3d10umd_thread::THREADING_SWITCH;
   char env_read_value[8];
   char path[MAX_PATH + 32];
   char why[256];
   DWORD len = GetEnvironmentVariableA(spec.env, env_read_value, sizeof env_read_value);
   const char *env_read = (len > 0 && len < sizeof env_read_value) ? env_read_value : NULL;
   const bool fixed_exists = d3d10umd_policy::SwitchAttrsEnabled(
      GetFileAttributesA(spec.fixed_path));
   bool dll_exists = false;
   bool dll_path_ok = false;

   if (GetModuleFileNameA((HMODULE)&__ImageBase, path, MAX_PATH)) {
      char *slash = strrchr(path, '\\');
      if (slash != NULL && strlen(spec.dll_name) < sizeof path - (size_t)(slash + 1 - path)) {
         memcpy(slash + 1, spec.dll_name, strlen(spec.dll_name) + 1);
         dll_path_ok = true;
         dll_exists = d3d10umd_policy::SwitchAttrsEnabled(GetFileAttributesA(path));
      }
   }

   const d3d10umd_thread::ThreadingSwitchSource source =
      d3d10umd_thread::EvaluateThreadingSwitch(spec, env_read, fixed_exists, dll_exists);
   switch (source) {
   case d3d10umd_thread::THREADING_SWITCH_ENV:
      snprintf(why, sizeof why, "env %s=%c", spec.env, spec.env_value);
      break;
   case d3d10umd_thread::THREADING_SWITCH_FIXED_FILE:
      snprintf(why, sizeof why, "file %s", spec.fixed_path);
      break;
   case d3d10umd_thread::THREADING_SWITCH_DLL_FILE:
      snprintf(why, sizeof why, "file %s", dll_path_ok ? path : spec.dll_name);
      break;
   default:
      snprintf(why, sizeof why, "default (no %s=%c, %s or %s next to the dll)",
               spec.env, spec.env_value, spec.fixed_path, spec.dll_name);
      break;
   }

   const bool on = d3d10umd_thread::ThreadingSwitchIsOn(spec, source);
   static volatile LONG logged;
   if (InterlockedExchange(&logged, 1) == 0) {
      DebugPrintf("%s switch: %s (%s, read at %s): %s\n", spec.name, on ? "ON" : "off",
                  why, where ? where : "?",
                  on ? "the runtime may call the immediate context and the create / open / "
                       "destroy entry points from several threads; the device table is "
                       "filled with locking thunks"
                     : "the runtime serializes calls and emulates command lists itself; the "
                       "device table keeps the plain implementations");
   }
   return on;
}
