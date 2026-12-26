/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VRT-LNX-DXG

/*
 * Linux 来宾档的传输：经 libdxcore.so 把 pan_wddm kmod 后端的调用转发给
 * 宿主的 D3DKMT* 入口。
 *
 * 打开顺序：先 /usr/lib/wsl/lib/libdxcore.so，失败再试 libdxcore.so。首次
 * 调用任一入口时完成 dlopen 与全部 dlsym，由 util_call_once 保证整个进程只做
 * 一次，多个线程同时首次进入时其余线程等它做完；缺任一必需导出则整个传输
 * 不可用，此后不再重试。
 *
 * 传输表 struct pan_wddm_xport 共 49 个入口，本文件填 37 个：32 个转发入口与 5 个
 * 显式置 NULL 的硬件队列入口。32 个转发入口对应 33 个导出：30 个必需导出，另有
 * 3 个可选导出。enum_adapters 对应 D3DKMTEnumAdapters3（可选，缺它时用
 * D3DKMTEnumAdapters2）与 D3DKMTEnumAdapters2 两个名字，两段式流程在
 * pan_wddm_xport_enum.c，与 KMT 传输共用。
 * signal_synchronization_object_from_gpu 对应可选导出
 * D3DKMTSignalSynchronizationObjectFromGpu2，缺它时这一项按不可用拒绝。
 * update_gpu_virtual_address 对应可选导出 D3DKMTUpdateGpuVirtualAddress，缺它时
 * 这一项按不支持拒绝，共享代码退回立即映射。
 * 未填的 12 个入口按 NULL：evict、query_video_memory_info、query_resource_info、
 * open_resource2、open_nt_handle_from_name、share_objects、acquire_keyed_mutex2、
 * release_keyed_mutex2、open_keyed_mutex2、open_synchronization_object、
 * submit_command_markers 与 va_share_key（LUID 恒非 0，不需要）。硬件队列的 5 个
 * 见下面传输表处的注释。
 * 纯透传的入口只有一行转发；带 hContext 的 6 个入口与 KMT 传输对齐：escape、
 * GPU 等/信号把句柄截断到 32 位填进结构，create_context_virtual 调用后把结构里
 * hContext 交给调用方，destroy_context 现场组装 D3DKMT_DESTROYCONTEXT，
 * submit_command 填 BroadcastContextCount = 1 与 BroadcastContext[0]。
 *
 * 错误码、日志行与重试都在调用方（与 pan_wddm_xport_kmt.c 同约定），本文件
 * 只转发。例外有两处：query_adapter_info 对 KMTQAITYPE_WDDM_2_7_CAPS 的拒绝
 * 不转发到宿主，本文件写一行原因；适配器枚举的失败原因由共用的
 * pan_wddm_xport_enum_adapters 写出。传输不可用后各入口返回失败；失败原因只在
 * 第一个入口写出一次（对象、字段与取值），其后仅计数，避免日志被重复行占满。
 * 日志计数器都用原子操作递增：多个线程同时失败时只有一个线程写首行。
 */

#include "pan_wddm_abi.h"

#if defined(PAN_WDDM) && !defined(_WIN32)

#include <assert.h>
#include <dlfcn.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "c11/threads.h"
#include "util/u_atomic.h"
#include "util/u_call_once.h"

#include "pan_wddm_xport.h"
#include "pan_wddm_kmod.h"   /* enum pan_wddm_kmod_xport_kind：表的 kind 项 */

/* 传输不可用时的返回码：STATUS_INVALID_PARAMETER，与调用方处理失败参数的
 * 既有取值一致（0xC000000D，开发板 Escape 与结构校验失败都用它）。
 * 硬件队列的五个入口不用它：那五项恒为 NULL，调用方先判表项再调。 */
#define DXPORT_STATUS_UNAVAILABLE ((NTSTATUS)0xC000000D)

/* 本传输不实现的查询的返回码：STATUS_NOT_SUPPORTED（0xC00000BB）。
 * 收到它的 wddm_dev_query_hw_sch（pan_wddm_kmod.c）把本设备的硬件调度定为
 * 未打开，此后建组不带 HwQueueSupported、不建队列。 */
#define DXPORT_STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BB)

/* 导出的函数指针。dlsym 的返回值先放进 void *，再按同宽度复制进来；
 * Linux 的 x86_64 与 aarch64 上函数指针与 void * 同宽，下面的断言兜住
 * 其它架构。
 *
 * 形参的 const 照 SDK 原型写：SDK 把结构按只读传入的加 const（共 18 项），
 * 需要由入口回填结果的不加（共 14 项，例如 EnumAdapters3 的 pAdapters）。
 * 调用处传非 const 指针给 const 形参是隐式允许的。 */
struct dxcore_api {
   pan_wddm_enum_adapters3_fn EnumAdapters3;
   pan_wddm_enum_adapters2_fn EnumAdapters2;
   NTSTATUS (*OpenAdapterFromLuid)(const D3DKMT_OPENADAPTERFROMLUID *);
   NTSTATUS (*CreateDevice)(D3DKMT_CREATEDEVICE *);
   NTSTATUS (*DestroyDevice)(const D3DKMT_DESTROYDEVICE *);
   NTSTATUS (*CloseAdapter)(const D3DKMT_CLOSEADAPTER *);
   NTSTATUS (*QueryAdapterInfo)(const D3DKMT_QUERYADAPTERINFO *);
   NTSTATUS (*CreateAllocation2)(D3DKMT_CREATEALLOCATION *);
   NTSTATUS (*DestroyAllocation2)(const D3DKMT_DESTROYALLOCATION2 *);
   NTSTATUS (*Lock2)(D3DKMT_LOCK2 *);
   NTSTATUS (*Unlock2)(const D3DKMT_UNLOCK2 *);
   NTSTATUS (*OfferAllocations)(const D3DKMT_OFFERALLOCATIONS *);
   NTSTATUS (*ReclaimAllocations2)(D3DKMT_RECLAIMALLOCATIONS2 *);
   NTSTATUS (*CreatePagingQueue)(D3DKMT_CREATEPAGINGQUEUE *);
   NTSTATUS (*DestroyPagingQueue)(D3DDDI_DESTROYPAGINGQUEUE *);
   NTSTATUS (*MapGpuVirtualAddress)(D3DDDI_MAPGPUVIRTUALADDRESS *);
   NTSTATUS (*FreeGpuVirtualAddress)(const D3DKMT_FREEGPUVIRTUALADDRESS *);
   NTSTATUS (*MakeResident)(D3DDDI_MAKERESIDENT *);
   NTSTATUS (*QueryResourceInfoFromNtHandle)(
      D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE *);
   NTSTATUS (*OpenResourceFromNtHandle)(D3DKMT_OPENRESOURCEFROMNTHANDLE *);
   NTSTATUS (*ReserveGpuVirtualAddress)(D3DDDI_RESERVEGPUVIRTUALADDRESS *);
   NTSTATUS (*DestroyKeyedMutex)(const D3DKMT_DESTROYKEYEDMUTEX *);
   NTSTATUS (*CreateSynchronizationObject2)(
      D3DKMT_CREATESYNCHRONIZATIONOBJECT2 *);
   NTSTATUS (*DestroySynchronizationObject)(
      const D3DKMT_DESTROYSYNCHRONIZATIONOBJECT *);
   NTSTATUS (*SignalSynchronizationObjectFromCpu)(
      const D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU *);
   NTSTATUS (*WaitForSynchronizationObjectFromCpu)(
      const D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *);
   NTSTATUS (*WaitForSynchronizationObjectFromGpu)(
      const D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU *);
   /* 二版入口（带 Flags）。libdxcore 不一定导出，按可选解析，缺它时信号一项
    * 按不可用拒绝，其余入口仍然 */
   NTSTATUS (*SignalSynchronizationObjectFromGpu2)(
      const D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *);
   /* 页表更新（平铺资源的映射）。按可选解析：缺它时这一项按不支持拒绝，共享代码
    * 退回立即映射 */
   NTSTATUS (*UpdateGpuVirtualAddress)(const D3DKMT_UPDATEGPUVIRTUALADDRESS *);
   NTSTATUS (*Escape)(const D3DKMT_ESCAPE *);
   NTSTATUS (*CreateContextVirtual)(D3DKMT_CREATECONTEXTVIRTUAL *);
   NTSTATUS (*DestroyContext)(const D3DKMT_DESTROYCONTEXT *);
   NTSTATUS (*SubmitCommand)(const D3DKMT_SUBMITCOMMAND *);
};

static struct dxcore_api dxcore;

_Static_assert(sizeof(void *) == sizeof(dxcore.EnumAdapters2),
               "dlsym 的结果要能按同宽度复制进函数指针");

/*
 * 一次性初始化的结果。dxcore（函数指针表）、dxcore_loaded_path 与
 * dxcore_state 只由 dxcore_load_once 写，且只写一次；其余代码只在
 * dxcore_load 返回之后读。dxcore_state 最后以 release 语义写入，dxcore_load
 * 以 acquire 语义读它：读到非 0 的线程也能看到函数指针表与库路径的写入。
 */
static util_once_flag dxcore_once = UTIL_ONCE_FLAG_INIT;

/* 初始化状态：0 = 初始化未完成，1 = 可用，-1 = 不可用。 */
static int dxcore_state;

/* 成功打开的库路径，只用于失败日志。 */
static const char *dxcore_loaded_path;

/* 日志计数器：第一次写全文，其后只累加。递增用原子操作，多个线程同时失败时
 * 只有取得 1 的线程写首行，计数不丢。 */

/* 传输不可用后各入口的拒绝次数。 */
static unsigned dxcore_unavailable_logs;

/* 硬件调度能力查询被本传输拒绝的次数。 */
static unsigned dxcore_hw_sch_caps_refusals;

/* 二版 GPU 信号入口在 libdxcore 里缺失的拒绝次数。 */
static unsigned dxcore_gpu_signal2_refusals;

/* 页表更新入口在 libdxcore 里缺失的拒绝次数。 */
static unsigned dxcore_update_va_refusals;

/*
 * 打开库并解析全部导出，只经 util_call_once 调用一次。
 *
 * 库句柄只在本函数里用：成功时库在进程内一直保持打开，函数指针一直有效；
 * 缺必需导出时写出对象（libdxcore.so）、字段（导出名）与取值（NULL），关闭
 * 库并标记不可用。两个可选导出缺失不算失败。
 */
static void
dxcore_load_once(void)
{
   static const char *const paths[] = {
      "/usr/lib/wsl/lib/libdxcore.so",
      "libdxcore.so",
   };
   void *handle = NULL;
   const char *err = NULL;
   unsigned i;

   for (i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
      handle = dlopen(paths[i], RTLD_NOW | RTLD_LOCAL);
      if (handle != NULL) {
         dxcore_loaded_path = paths[i];
         break;
      }
      err = dlerror();
   }
   if (handle == NULL) {
      mesa_loge("pan_wddm_xport_dxcore unavailable: object=libdxcore.so "
                "field=dlopen value=NULL path1=%s path2=%s error=%s",
                paths[0], paths[1], err ? err : "(no dlerror)");
      p_atomic_set(&dxcore_state, -1);
      return;
   }

   /* 必需导出。用 goto 而不是把每个判断串成 ||，缺哪个就写哪个名字。 */
#define DXPORT_LOAD(field, name)                                             \
   do {                                                                      \
      void *sym = dlsym(handle, name);                                       \
      if (sym == NULL) {                                                     \
         mesa_loge("pan_wddm_xport_dxcore unavailable: object=%s "           \
                   "field=%s value=NULL path=%s",                           \
                   "libdxcore.so", name, dxcore_loaded_path);                \
         goto unavailable;                                                   \
      }                                                                      \
      memcpy(&dxcore.field, &sym, sizeof(sym));                              \
   } while (0)

   DXPORT_LOAD(EnumAdapters2, "D3DKMTEnumAdapters2");
   DXPORT_LOAD(OpenAdapterFromLuid, "D3DKMTOpenAdapterFromLuid");
   DXPORT_LOAD(CreateDevice, "D3DKMTCreateDevice");
   DXPORT_LOAD(DestroyDevice, "D3DKMTDestroyDevice");
   DXPORT_LOAD(CloseAdapter, "D3DKMTCloseAdapter");
   DXPORT_LOAD(QueryAdapterInfo, "D3DKMTQueryAdapterInfo");
   DXPORT_LOAD(CreateAllocation2, "D3DKMTCreateAllocation2");
   DXPORT_LOAD(DestroyAllocation2, "D3DKMTDestroyAllocation2");
   DXPORT_LOAD(Lock2, "D3DKMTLock2");
   DXPORT_LOAD(Unlock2, "D3DKMTUnlock2");
   DXPORT_LOAD(OfferAllocations, "D3DKMTOfferAllocations");
   DXPORT_LOAD(ReclaimAllocations2, "D3DKMTReclaimAllocations2");
   DXPORT_LOAD(CreatePagingQueue, "D3DKMTCreatePagingQueue");
   DXPORT_LOAD(DestroyPagingQueue, "D3DKMTDestroyPagingQueue");
   DXPORT_LOAD(MapGpuVirtualAddress, "D3DKMTMapGpuVirtualAddress");
   DXPORT_LOAD(FreeGpuVirtualAddress, "D3DKMTFreeGpuVirtualAddress");
   DXPORT_LOAD(MakeResident, "D3DKMTMakeResident");
   DXPORT_LOAD(QueryResourceInfoFromNtHandle,
               "D3DKMTQueryResourceInfoFromNtHandle");
   DXPORT_LOAD(OpenResourceFromNtHandle, "D3DKMTOpenResourceFromNtHandle");
   DXPORT_LOAD(ReserveGpuVirtualAddress, "D3DKMTReserveGpuVirtualAddress");
   DXPORT_LOAD(DestroyKeyedMutex, "D3DKMTDestroyKeyedMutex");
   DXPORT_LOAD(CreateSynchronizationObject2,
               "D3DKMTCreateSynchronizationObject2");
   DXPORT_LOAD(DestroySynchronizationObject,
               "D3DKMTDestroySynchronizationObject");
   DXPORT_LOAD(SignalSynchronizationObjectFromCpu,
               "D3DKMTSignalSynchronizationObjectFromCpu");
   DXPORT_LOAD(WaitForSynchronizationObjectFromCpu,
               "D3DKMTWaitForSynchronizationObjectFromCpu");
   DXPORT_LOAD(WaitForSynchronizationObjectFromGpu,
               "D3DKMTWaitForSynchronizationObjectFromGpu");
   DXPORT_LOAD(Escape, "D3DKMTEscape");
   DXPORT_LOAD(CreateContextVirtual, "D3DKMTCreateContextVirtual");
   DXPORT_LOAD(DestroyContext, "D3DKMTDestroyContext");
   DXPORT_LOAD(SubmitCommand, "D3DKMTSubmitCommand");
#undef DXPORT_LOAD

   /* 可选导出：缺它时 enum_adapters 改用 EnumAdapters2，不算传输失败。 */
   {
      void *sym = dlsym(handle, "D3DKMTEnumAdapters3");

      if (sym != NULL)
         memcpy(&dxcore.EnumAdapters3, &sym, sizeof(sym));
      else
         dxcore.EnumAdapters3 = NULL;
   }

   /* 可选导出：二版 GPU 信号入口。缺它时信号一项按不可用拒绝（第一次写原因，
    * 其后只计数），不算传输失败 */
   {
      void *sym = dlsym(handle, "D3DKMTSignalSynchronizationObjectFromGpu2");

      if (sym != NULL)
         memcpy(&dxcore.SignalSynchronizationObjectFromGpu2, &sym, sizeof(sym));
      else
         dxcore.SignalSynchronizationObjectFromGpu2 = NULL;
   }

   /* 可选导出：页表更新。缺它时这一项按不支持拒绝（第一次写原因，其后只计数），
    * 不算传输失败 */
   {
      void *sym = dlsym(handle, "D3DKMTUpdateGpuVirtualAddress");

      if (sym != NULL)
         memcpy(&dxcore.UpdateGpuVirtualAddress, &sym, sizeof(sym));
      else
         dxcore.UpdateGpuVirtualAddress = NULL;
   }

   p_atomic_set(&dxcore_state, 1);
   return;

unavailable:
   /* 失败时没有任何入口用过这个库：别的线程都还在 dxcore_load 里等本函数
    * 返回，关闭库不会与 dlsym 或转发并发 */
   dlclose(handle);
   p_atomic_set(&dxcore_state, -1);
}

/*
 * 首次调用时完成初始化，返回 true 表示传输可用。各入口转发前都调它。
 *
 * util_call_once 的快速路径以 relaxed 语义读"已调用"标志，读到 true 的线程与
 * 做初始化的线程之间没有同步关系，按 C11 仍可能读到 dxcore_state 的初值 0。
 * 这时直接调 call_once：初始化已完成时它立即返回，并保证初始化里的写入对本
 * 线程可见，再读一次即得结果。
 */
static bool
dxcore_load(void)
{
   int state;

   util_call_once(&dxcore_once, dxcore_load_once);
   state = p_atomic_read(&dxcore_state);
   if (state == 0) {
      call_once(&dxcore_once.flag, dxcore_load_once);
      state = p_atomic_read(&dxcore_state);
   }
   return state > 0;
}

/* 不可用后的统一拒绝：第一次写对象、字段与取值，其后只计数。 */
static NTSTATUS
dxcore_refuse(const char *entry)
{
   if (p_atomic_inc_return(&dxcore_unavailable_logs) == 1) {
      mesa_loge("pan_wddm_xport_dxcore: object=entry field=%s "
                "value=transport-unavailable status=0x%08X",
                entry, (unsigned)DXPORT_STATUS_UNAVAILABLE);
   }
   return DXPORT_STATUS_UNAVAILABLE;
}

/* 纯透传入口：参数结构由调用方填好，这里只有 dlsym 表的一行转发。 */
#define DXPORT_PASSTHRU(entry, arg_type, field)                              \
   static NTSTATUS                                                           \
   dxcore_##entry(void *ctx, arg_type *args)                                 \
   {                                                                         \
      (void)ctx;                                                             \
      if (!dxcore_load())                                                    \
         return dxcore_refuse(#entry);                                       \
      return dxcore.field(args);                                             \
   }

DXPORT_PASSTHRU(open_adapter_from_luid, D3DKMT_OPENADAPTERFROMLUID,
                OpenAdapterFromLuid)
DXPORT_PASSTHRU(create_device, D3DKMT_CREATEDEVICE, CreateDevice)
DXPORT_PASSTHRU(destroy_device, D3DKMT_DESTROYDEVICE, DestroyDevice)
DXPORT_PASSTHRU(close_adapter, D3DKMT_CLOSEADAPTER, CloseAdapter)
DXPORT_PASSTHRU(create_allocation2, D3DKMT_CREATEALLOCATION, CreateAllocation2)
DXPORT_PASSTHRU(lock2, D3DKMT_LOCK2, Lock2)
DXPORT_PASSTHRU(unlock2, D3DKMT_UNLOCK2, Unlock2)
DXPORT_PASSTHRU(offer_allocations, D3DKMT_OFFERALLOCATIONS, OfferAllocations)
DXPORT_PASSTHRU(reclaim_allocations, D3DKMT_RECLAIMALLOCATIONS2,
                ReclaimAllocations2)
DXPORT_PASSTHRU(create_paging_queue, D3DKMT_CREATEPAGINGQUEUE,
                CreatePagingQueue)
DXPORT_PASSTHRU(destroy_paging_queue, D3DDDI_DESTROYPAGINGQUEUE,
                DestroyPagingQueue)
DXPORT_PASSTHRU(map_gpu_virtual_address, D3DDDI_MAPGPUVIRTUALADDRESS,
                MapGpuVirtualAddress)
DXPORT_PASSTHRU(free_gpu_virtual_address, D3DKMT_FREEGPUVIRTUALADDRESS,
                FreeGpuVirtualAddress)
DXPORT_PASSTHRU(make_resident, D3DDDI_MAKERESIDENT, MakeResident)
DXPORT_PASSTHRU(query_resource_info_from_nt_handle,
                D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE,
                QueryResourceInfoFromNtHandle)
DXPORT_PASSTHRU(open_resource_from_nt_handle,
                D3DKMT_OPENRESOURCEFROMNTHANDLE, OpenResourceFromNtHandle)
DXPORT_PASSTHRU(reserve_gpu_virtual_address, D3DDDI_RESERVEGPUVIRTUALADDRESS,
                ReserveGpuVirtualAddress)
DXPORT_PASSTHRU(destroy_keyed_mutex, D3DKMT_DESTROYKEYEDMUTEX,
                DestroyKeyedMutex)
DXPORT_PASSTHRU(create_synchronization_object2,
                D3DKMT_CREATESYNCHRONIZATIONOBJECT2,
                CreateSynchronizationObject2)
DXPORT_PASSTHRU(destroy_synchronization_object,
                D3DKMT_DESTROYSYNCHRONIZATIONOBJECT,
                DestroySynchronizationObject)
DXPORT_PASSTHRU(signal_synchronization_object_from_cpu,
                D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU,
                SignalSynchronizationObjectFromCpu)
DXPORT_PASSTHRU(wait_for_synchronization_object_from_cpu,
                D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU,
                WaitForSynchronizationObjectFromCpu)

/* ---- 查询适配器信息：除硬件调度能力外都透传 ----
 *
 * KMTQAITYPE_WDDM_2_7_CAPS 不转发给宿主。来宾不使用硬件队列（传输表尾的
 * 五个硬件队列入口恒为 NULL），宿主的 WDDM 2.7 能力无论报什么，来宾都要按
 * "硬件调度关闭"选路；把这一项直接拒绝，设备建设备时得到的结论就是
 * PAN_WDDM_HW_SCH_DISABLED，建组时不带 HwQueueSupported、不建队列，提交与
 * 栅栏都走上下文路径（判断在 pan_wddm_kmod_submit.c 的 group_uses_hw_queue
 * 与 pan_wddm_fence.c 的 fence_hwq_rec，两处都还要求表项非 NULL）。
 * 拒绝的原因第一次写全文，其后只计数。 */
static NTSTATUS
dxcore_query_adapter_info(void *ctx, D3DKMT_QUERYADAPTERINFO *args)
{
   (void)ctx;
   if (args->Type == KMTQAITYPE_WDDM_2_7_CAPS) {
      if (p_atomic_inc_return(&dxcore_hw_sch_caps_refusals) == 1) {
         mesa_loge("pan_wddm_xport_dxcore: object=query_adapter_info "
                   "field=Type value=KMTQAITYPE_WDDM_2_7_CAPS(70) "
                   "hAdapter=0x%x status=0x%08X "
                   "reason=linux-guest-does-not-use-hardware-queues",
                   (unsigned)args->hAdapter,
                   (unsigned)DXPORT_STATUS_NOT_SUPPORTED);
      }
      return DXPORT_STATUS_NOT_SUPPORTED;
   }

   if (!dxcore_load())
      return dxcore_refuse("query_adapter_info");
   return dxcore.QueryAdapterInfo(args);
}

/* 第三参 h_rt_resource 是回调侧的运行时资源句柄；libdxcore 侧按句柄表销毁，
 * 恒忽略，与 KMT 传输相同。 */
static NTSTATUS
dxcore_destroy_allocation2(void *ctx, D3DKMT_DESTROYALLOCATION2 *args,
                           uint64_t h_rt_resource)
{
   (void)ctx;
   (void)h_rt_resource;
   if (!dxcore_load())
      return dxcore_refuse("destroy_allocation2");
   return dxcore.DestroyAllocation2(args);
}

/* ---- hContext 中立化的 4 个入口：libdxcore 侧句柄是 32 位，截断无损 ---- */

static NTSTATUS
dxcore_escape(void *ctx, D3DKMT_ESCAPE *args, uint64_t hcontext)
{
   (void)ctx;
   if (!dxcore_load())
      return dxcore_refuse("escape");
   args->hContext = (D3DKMT_HANDLE)hcontext;
   return dxcore.Escape(args);
}

static NTSTATUS
dxcore_create_context_virtual(void *ctx, D3DKMT_CREATECONTEXTVIRTUAL *args,
                              uint64_t *out_hcontext)
{
   NTSTATUS nt;

   (void)ctx;
   if (!dxcore_load())
      return dxcore_refuse("create_context_virtual");
   nt = dxcore.CreateContextVirtual(args);
   *out_hcontext = args->hContext;   /* 失败时调用方不看（它每轮先 memset 过 args） */
   return nt;
}

static NTSTATUS
dxcore_destroy_context(void *ctx, uint64_t hcontext)
{
   D3DKMT_DESTROYCONTEXT dc = { .hContext = (D3DKMT_HANDLE)hcontext };

   (void)ctx;
   if (!dxcore_load())
      return dxcore_refuse("destroy_context");
   return dxcore.DestroyContext(&dc);
}

static NTSTATUS
dxcore_submit_command(void *ctx, D3DKMT_SUBMITCOMMAND *args, uint64_t hcontext)
{
   (void)ctx;
   if (!dxcore_load())
      return dxcore_refuse("submit_command");
   /* dxgkrnl 不解释 Commands 内容；单上下文广播，句柄由传输填 */
   args->BroadcastContextCount = 1;
   args->BroadcastContext[0] = (D3DKMT_HANDLE)hcontext;
   return dxcore.SubmitCommand(args);
}

/* ---- GPU 等/信号同步对象：hContext 同样由传输按参数填 ---- */

static NTSTATUS
dxcore_wait_for_synchronization_object_from_gpu(
   void *ctx, D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU *args,
   uint64_t hcontext)
{
   (void)ctx;
   if (!dxcore_load())
      return dxcore_refuse("wait_for_synchronization_object_from_gpu");
   args->hContext = (D3DKMT_HANDLE)hcontext;
   return dxcore.WaitForSynchronizationObjectFromGpu(args);
}

static NTSTATUS
dxcore_signal_synchronization_object_from_gpu(
   void *ctx, D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *args,
   uint64_t hcontext)
{
   (void)ctx;
   if (!dxcore_load())
      return dxcore_refuse("signal_synchronization_object_from_gpu");
   if (dxcore.SignalSynchronizationObjectFromGpu2 == NULL) {
      /* 一版 D3DKMTSignalSynchronizationObjectFromGpu 没有 Flags 字段，带不了
       * AllowFenceRewind，缺二版入口时不退回一版 */
      if (p_atomic_inc_return(&dxcore_gpu_signal2_refusals) == 1)
         mesa_loge("pan_wddm_xport_dxcore: signal_synchronization_object_from_gpu "
                   "refused: object=libdxcore.so "
                   "field=D3DKMTSignalSynchronizationObjectFromGpu2 value=NULL "
                   "path=%s; count follows", dxcore_loaded_path);
      return DXPORT_STATUS_UNAVAILABLE;
   }
   /* 二版结构没有 hContext 字段：上下文经广播数组携带，调用方把个数定为 1 并
    * 指向自己的一个元素，这里只填第 0 项（同硬件队列信号的约定） */
   if (args->BroadcastContextArray != NULL && args->BroadcastContextCount > 0)
      ((D3DKMT_HANDLE *)(uintptr_t)args->BroadcastContextArray)[0] =
         (D3DKMT_HANDLE)hcontext;
   return dxcore.SignalSynchronizationObjectFromGpu2(args);
}

/* 页表更新：照 KMT 传输的 kmt_update_gpu_virtual_address，中立操作按 SDK 结构
 * 逐字段填好，hContext 截成 32 位（libdxcore 侧上下文句柄是 D3DKMT_HANDLE）。每次
 * 调用最多 PAN_WDDM_UPDATE_VA_MAX_OPS 项（分块由共享代码做）。libdxcore 缺这个
 * 导出时回 STATUS_NOT_SUPPORTED：共享代码（pan_wddm_kmod.c）把失败的更新退回立即
 * 映射，DoNotWait 的更新按失败处理。 */
static NTSTATUS
dxcore_update_gpu_virtual_address(void *ctx,
                                  const struct pan_wddm_update_va_args *args)
{
   D3DKMT_UPDATEGPUVIRTUALADDRESS up;
   D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION ops[PAN_WDDM_UPDATE_VA_MAX_OPS];

   (void)ctx;
   if (!dxcore_load())
      return dxcore_refuse("update_gpu_virtual_address");
   if (dxcore.UpdateGpuVirtualAddress == NULL) {
      if (p_atomic_inc_return(&dxcore_update_va_refusals) == 1)
         mesa_loge("pan_wddm_xport_dxcore: update_gpu_virtual_address "
                   "refused: object=libdxcore.so "
                   "field=D3DKMTUpdateGpuVirtualAddress value=NULL path=%s "
                   "status=0x%08X; count follows",
                   dxcore_loaded_path, (unsigned)DXPORT_STATUS_NOT_SUPPORTED);
      return DXPORT_STATUS_NOT_SUPPORTED;
   }

   assert(args->op_count <= PAN_WDDM_UPDATE_VA_MAX_OPS);
   for (uint32_t i = 0; i < args->op_count; i++)
      pan_wddm_update_va_op_to_ddi(&args->ops[i], &ops[i]);

   memset(&up, 0, sizeof(up));
   up.hDevice = args->hdevice;
   up.hContext = (D3DKMT_HANDLE)args->hcontext;
   up.hFenceObject = args->fence_handle;
   up.NumOperations = args->op_count;
   up.Operations = ops;
   up.FenceValue = args->fence_value;
   up.Flags.DoNotWait = args->do_not_wait ? 1 : 0;
   return dxcore.UpdateGpuVirtualAddress(&up);
}

/* 适配器枚举：两段式流程与失败日志在 pan_wddm_xport_enum.c，与 KMT 传输共用；
 * 这里只交出 dlsym 取得的两个函数指针（EnumAdapters3 可为 NULL）。传输不可用时
 * 按其余入口的约定拒绝并回 -1。 */
static int
dxcore_enum_adapters(void *ctx, D3DKMT_ADAPTERINFO **out_adapters,
                     ULONG *out_count)
{
   (void)ctx;
   *out_adapters = NULL;
   *out_count = 0;

   if (!dxcore_load()) {
      (void)dxcore_refuse("enum_adapters");
      return -1;
   }
   return pan_wddm_xport_enum_adapters("dxcore", dxcore.EnumAdapters3,
                                       dxcore.EnumAdapters2, out_adapters,
                                       out_count);
}

const struct pan_wddm_xport pan_wddm_xport_dxcore = {
   .enum_adapters = dxcore_enum_adapters,
   .open_adapter_from_luid = dxcore_open_adapter_from_luid,
   .create_device = dxcore_create_device,
   .destroy_device = dxcore_destroy_device,
   .close_adapter = dxcore_close_adapter,
   .query_adapter_info = dxcore_query_adapter_info,
   .create_allocation2 = dxcore_create_allocation2,
   .destroy_allocation2 = dxcore_destroy_allocation2,
   .lock2 = dxcore_lock2,
   .unlock2 = dxcore_unlock2,
   .offer_allocations = dxcore_offer_allocations,
   .reclaim_allocations = dxcore_reclaim_allocations,
   .create_paging_queue = dxcore_create_paging_queue,
   .destroy_paging_queue = dxcore_destroy_paging_queue,
   .map_gpu_virtual_address = dxcore_map_gpu_virtual_address,
   .free_gpu_virtual_address = dxcore_free_gpu_virtual_address,
   .make_resident = dxcore_make_resident,
   .query_resource_info_from_nt_handle =
      dxcore_query_resource_info_from_nt_handle,
   .open_resource_from_nt_handle = dxcore_open_resource_from_nt_handle,
   .reserve_gpu_virtual_address = dxcore_reserve_gpu_virtual_address,
   .destroy_keyed_mutex = dxcore_destroy_keyed_mutex,
   .create_synchronization_object2 = dxcore_create_synchronization_object2,
   .destroy_synchronization_object = dxcore_destroy_synchronization_object,
   .signal_synchronization_object_from_cpu =
      dxcore_signal_synchronization_object_from_cpu,
   .wait_for_synchronization_object_from_cpu =
      dxcore_wait_for_synchronization_object_from_cpu,
   .wait_for_synchronization_object_from_gpu =
      dxcore_wait_for_synchronization_object_from_gpu,
   .signal_synchronization_object_from_gpu =
      dxcore_signal_synchronization_object_from_gpu,
   .escape = dxcore_escape,
   .create_context_virtual = dxcore_create_context_virtual,
   .destroy_context = dxcore_destroy_context,
   .submit_command = dxcore_submit_command,

   /* ---- 硬件队列的五个入口恒为 NULL：来宾不使用硬件队列 ----
    *
    * libdxcore 导出 D3DKMTCreateHwQueue 等五个名字，本传输不取：来宾里这条
    * 路径上的队列记录、进度取号与栅栏信号都还没在 WSL 上验证过，要单独立项做。
    *
    * 留 NULL 而不是写返回失败的桩：共享代码把"表项为 NULL"读作"本传输没有
    * 这条路径"（pan_wddm_kmod_submit.c 的 group_uses_hw_queue），建组时不带
    * HwQueueSupported、不建队列，提交继续走 submit_command，GPU 侧的等与信号
    * 继续排在上下文上，与加硬件队列之前的调用逐处相同。这五个入口也就不会
    * 被调用，不会经 PAN_WDDM_CALL 解引用空指针。能力查询另在
    * dxcore_query_adapter_info 里拒绝，两处合起来保证选路不依赖宿主的报告。 */
   .create_hw_queue = NULL,
   .destroy_hw_queue = NULL,
   .submit_command_to_hw_queue = NULL,
   .submit_wait_for_sync_objects_to_hw_queue = NULL,
   .submit_signal_sync_objects_to_hw_queue = NULL,
   /* libdxcore.so 导出 D3DKMTUpdateGpuVirtualAddress（电脑 WSL 实测，
    * nm -D --defined-only），透传同 KMT 传输 */
   .update_gpu_virtual_address = dxcore_update_gpu_virtual_address,
   /* caps 为 0、两个槽不填：来宾里没有 D3D 运行时这一层 */
   .kind = PAN_WDDM_KMOD_XPORT_DXCORE,
};

#endif /* PAN_WDDM && !_WIN32 */
