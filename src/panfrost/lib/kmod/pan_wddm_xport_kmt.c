/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD

/*
 * rk3588gpu-win：KMT 传输——pan_wddm_kmod.c / pan_wddm_kmod_submit.c
 * 里的 D3DKMT 调用原样搬入本文件（结构填法留在调用方，逐字节同  前；
 * 错误码 / 日志行 / 重试逻辑也都在调用方，不动）。lib/kmod 目录里只有本文件
 * 直接调 D3DKMT*。范本仍是 tools/kmtsmoke.c 开发板验过的序列（/）。
 */

#ifdef _WIN32

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "pan_wddm_xport.h"
#include "pan_wddm_kmod.h"   /* enum pan_wddm_kmod_xport_kind：表的 kind 项 */
#include "pan_wddm_nt_name.h"

/* 纯透传入口：参数结构在调用方已填好，这里只有转发 */
#define PAN_WDDM_XPORT_PASSTHRU(name, arg_type, kmt_fn)                        \
   static NTSTATUS                                                             \
   kmt_##name(void *ctx, arg_type *args)                                       \
   {                                                                           \
      (void)ctx;                                                               \
      return kmt_fn(args);                                                     \
   }

PAN_WDDM_XPORT_PASSTHRU(open_adapter_from_luid, D3DKMT_OPENADAPTERFROMLUID, D3DKMTOpenAdapterFromLuid)
PAN_WDDM_XPORT_PASSTHRU(create_device, D3DKMT_CREATEDEVICE, D3DKMTCreateDevice)
PAN_WDDM_XPORT_PASSTHRU(destroy_device, D3DKMT_DESTROYDEVICE, D3DKMTDestroyDevice)
/* 关闭适配器与查询适配器信息按名字从 gdi32.dll 取，不经导入库：D3D 用户态驱动的
 * DLL 链进了软件档的 D3DKMT 桩（d3d10umd 的 D3DKMT.cpp，整份链入），桩与这两个
 * 导出同名，静态引用在那个 DLL 里落到桩上，适配器识别（类型查询与 'QKGR' 私有
 * 应答）就认不出本驱动的适配器。按名字取到的是系统的同一个入口，Vulkan 与
 * D3D12 驱动里的行为与静态引用相同。取不到导出时回 STATUS_PROCEDURE_NOT_FOUND，
 * 原因由调用方按返回码写。指针取一次后缓存；并发初次取得的是同一个值。 */
#define KMT_STATUS_PROCEDURE_NOT_FOUND ((NTSTATUS)0xC000007AL)

static void *
kmt_gdi32_proc(void **cache, const char *name)
{
   void *fn = *(void *volatile *)cache;

   if (fn == NULL) {
      HMODULE gdi32 = GetModuleHandleA("gdi32.dll");

      if (gdi32 == NULL)
         gdi32 = LoadLibraryA("gdi32.dll");
      fn = gdi32 != NULL ? (void *)GetProcAddress(gdi32, name) : NULL;
      *(void *volatile *)cache = fn;
   }
   return fn;
}

static NTSTATUS
kmt_close_adapter(void *ctx, D3DKMT_CLOSEADAPTER *args)
{
   static void *fn;
   PFND3DKMT_CLOSEADAPTER close_adapter =
      (PFND3DKMT_CLOSEADAPTER)kmt_gdi32_proc(&fn, "D3DKMTCloseAdapter");

   (void)ctx;
   return close_adapter != NULL ? close_adapter(args)
                                : KMT_STATUS_PROCEDURE_NOT_FOUND;
}

static NTSTATUS
kmt_query_adapter_info(void *ctx, D3DKMT_QUERYADAPTERINFO *args)
{
   static void *fn;
   PFND3DKMT_QUERYADAPTERINFO query =
      (PFND3DKMT_QUERYADAPTERINFO)kmt_gdi32_proc(&fn, "D3DKMTQueryAdapterInfo");

   (void)ctx;
   return query != NULL ? query(args) : KMT_STATUS_PROCEDURE_NOT_FOUND;
}
PAN_WDDM_XPORT_PASSTHRU(create_allocation2, D3DKMT_CREATEALLOCATION, D3DKMTCreateAllocation2)
/* 带 h_rt_resource 三参（pan_wddm_xport.h 的 destroy_allocation2 注），
 * 宏装不下，手写。KMT 侧无运行时句柄——忽略；KMT 版要按资源销毁走的是
 * args->hResource（D3DKMT 资源句柄，32 位，shared/d3dkmthk.h，由
 * 调用方填——kmtsmoke 的关法， 验收）。按共享归属建的分配（可导出的
 * 分配）在最后一次放时填它，按资源销毁；其余归属仍按句柄表销毁，该字段为 0 */
static NTSTATUS
kmt_destroy_allocation2(void *ctx, D3DKMT_DESTROYALLOCATION2 *args,
                        uint64_t h_rt_resource)
{
   (void)ctx;
   (void)h_rt_resource;
   return D3DKMTDestroyAllocation2(args);
}
PAN_WDDM_XPORT_PASSTHRU(lock2, D3DKMT_LOCK2, D3DKMTLock2)
PAN_WDDM_XPORT_PASSTHRU(unlock2, D3DKMT_UNLOCK2, D3DKMTUnlock2)
/* 让出与收回直通（PanVK 不用这两入口，结构由调用方填；KMT 侧本来
 * 就只有按句柄表的版本，pResources 与 HandleList 的取舍在调用方） */
PAN_WDDM_XPORT_PASSTHRU(offer_allocations, D3DKMT_OFFERALLOCATIONS, D3DKMTOfferAllocations)
PAN_WDDM_XPORT_PASSTHRU(reclaim_allocations, D3DKMT_RECLAIMALLOCATIONS2, D3DKMTReclaimAllocations2)
PAN_WDDM_XPORT_PASSTHRU(create_paging_queue, D3DKMT_CREATEPAGINGQUEUE, D3DKMTCreatePagingQueue)
PAN_WDDM_XPORT_PASSTHRU(destroy_paging_queue, D3DDDI_DESTROYPAGINGQUEUE, D3DKMTDestroyPagingQueue)
PAN_WDDM_XPORT_PASSTHRU(map_gpu_virtual_address, D3DDDI_MAPGPUVIRTUALADDRESS, D3DKMTMapGpuVirtualAddress)
PAN_WDDM_XPORT_PASSTHRU(free_gpu_virtual_address, D3DKMT_FREEGPUVIRTUALADDRESS, D3DKMTFreeGpuVirtualAddress)
PAN_WDDM_XPORT_PASSTHRU(make_resident, D3DDDI_MAKERESIDENT, D3DKMTMakeResident)
/* 驻留的逐出与本地段组的预算查询。两者都是直接调用的
 * D3DKMT*（D3D10 UMD 的 D3DKMT.cpp 桩里有 CloseAdapter / QueryAdapterInfo，
 * 没有这两个入口），与上面的 make_resident 同一写法。 */
static NTSTATUS
kmt_evict(void *ctx, struct pan_wddm_evict_args *args)
{
   D3DKMT_EVICT e;
   NTSTATUS nt;

   (void)ctx;
   memset(&e, 0, sizeof(e));
   e.hDevice = (D3DKMT_HANDLE)args->hdevice;
   e.NumAllocations = args->allocation_count;
   e.AllocationList = (const D3DKMT_HANDLE *)args->allocation_list;
   e.Flags.Value = args->flags;
   nt = D3DKMTEvict(&e);
   args->num_bytes_to_trim = e.NumBytesToTrim;
   return nt;
}

NTSTATUS
pan_wddm_xport_kmt_query_video_memory_info_with_fn(
   struct pan_wddm_memory_info_args *args,
   PFND3DKMT_QUERYVIDEOMEMORYINFO query)
{
   D3DKMT_QUERYVIDEOMEMORYINFO q;
   NTSTATUS nt;

   memset(&q, 0, sizeof(q));
   q.hAdapter = (D3DKMT_HANDLE)args->hadapter;
   q.MemorySegmentGroup = D3DKMT_MEMORY_SEGMENT_GROUP_LOCAL;
   q.PhysicalAdapterIndex = 0;
   nt = query(&q);
   if (nt == 0) {
      args->budget = q.Budget;
      args->current_usage = q.CurrentUsage;
   }
   return nt;
}

static NTSTATUS
kmt_query_video_memory_info(void *ctx, struct pan_wddm_memory_info_args *args)
{
   (void)ctx;
   return pan_wddm_xport_kmt_query_video_memory_info_with_fn(
      args, D3DKMTQueryVideoMemoryInfo);
}

/* 按 NT 句柄打开共享资源的两步（Query 问长度与分配个数 → Open 拿本进程
 * 分配句柄、资源句柄与两级私有数据）。结构全由调用方填，这里只有转发 */
PAN_WDDM_XPORT_PASSTHRU(query_resource_info_from_nt_handle,
                        D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE,
                        D3DKMTQueryResourceInfoFromNtHandle)
PAN_WDDM_XPORT_PASSTHRU(open_resource_from_nt_handle,
                        D3DKMT_OPENRESOURCEFROMNTHANDLE,
                        D3DKMTOpenResourceFromNtHandle)

/* 按全局句柄打开共享资源的两个入口与按名字取 NT 句柄的入口。
 * 三者按名字从 gdi32.dll 取：D3D 用户态驱动 DLL 链进来的软件档 D3DKMT 桩里有
 * D3DKMTQueryResourceInfo 与 D3DKMTOpenResource2 的同名桩（d3d10umd 的
 * D3DKMT.cpp），静态引用在那个 DLL 里会落到桩上、回 STATUS_NOT_IMPLEMENTED；
 * 按名字取到的是系统的同一个入口，Vulkan 与 D3D12 驱动里的行为相同。取不到
 * 导出时回 STATUS_PROCEDURE_NOT_FOUND，原因由调用方按返回码写。中立形状的参数
 * 在这里换成 D3DKMT 结构。 */
static NTSTATUS
kmt_query_resource_info(void *ctx, struct pan_wddm_global_resource_info *args)
{
   static void *fn;
   PFND3DKMT_QUERYRESOURCEINFO query =
      (PFND3DKMT_QUERYRESOURCEINFO)kmt_gdi32_proc(&fn, "D3DKMTQueryResourceInfo");
   D3DKMT_QUERYRESOURCEINFO q;
   NTSTATUS nt;

   (void)ctx;
   if (query == NULL)
      return KMT_STATUS_PROCEDURE_NOT_FOUND;

   /* pPrivateRuntimeData 空、PrivateRuntimeDataSize 0：回运行时私有数据要多大
    * [SDK: shared/d3dkmthk.h] */
   memset(&q, 0, sizeof(q));
   q.hDevice = (D3DKMT_HANDLE)args->hdevice;
   q.hGlobalShare = (D3DKMT_HANDLE)args->hglobal_share;
   nt = query(&q);
   if (nt == 0) {
      args->runtime_priv_size = q.PrivateRuntimeDataSize;
      args->total_priv_size = q.TotalPrivateDriverDataSize;
      args->res_priv_size = q.ResourcePrivateDriverDataSize;
      args->num_allocations = q.NumAllocations;
   }
   return nt;
}

static NTSTATUS
kmt_open_resource2(void *ctx, struct pan_wddm_global_open_args *args)
{
   static void *fn;
   PFND3DKMT_OPENRESOURCE open =
      (PFND3DKMT_OPENRESOURCE)kmt_gdi32_proc(&fn, "D3DKMTOpenResource2");
   D3DKMT_OPENRESOURCE o;
   NTSTATUS nt;

   (void)ctx;
   if (open == NULL)
      return KMT_STATUS_PROCEDURE_NOT_FOUND;

   /* 单分配：pOpenAllocationInfo2 指向调用方的一个元素，内核回填 hAllocation
    * [SDK: shared/d3dkmthk.h] */
   memset(&o, 0, sizeof(o));
   o.hDevice = (D3DKMT_HANDLE)args->hdevice;
   o.hGlobalShare = (D3DKMT_HANDLE)args->hglobal_share;
   o.NumAllocations = 1;
   o.pOpenAllocationInfo2 = args->alloc_info;
   o.PrivateRuntimeDataSize = args->runtime_priv_size;
   o.pPrivateRuntimeData = args->runtime_priv;
   o.ResourcePrivateDriverDataSize = args->res_priv_size;
   o.pResourcePrivateDriverData = args->res_priv;
   o.TotalPrivateDriverDataBufferSize = args->total_priv_size;
   o.pTotalPrivateDriverDataBuffer = args->total_priv;
   nt = open(&o);
   args->total_priv_size = o.TotalPrivateDriverDataBufferSize;
   args->h_resource = o.hResource;
   return nt;
}

/* 名字无效（空、过长、取不到会话号）时回的状态 */
#define KMT_STATUS_OBJECT_NAME_INVALID ((NTSTATUS)0xC0000033L)

/* 按本进程的会话号把 Win32 名字换成对象管理器的完整路径，写进 path（容量
 * PAN_WDDM_NT_NAME_CHARS）。返回路径字符数，失败返回 0。会话号写进
 * *session_id，取不到时为 UINT32_MAX */
static size_t
kmt_nt_object_name(const uint16_t *name, uint16_t *path, uint32_t *session_id)
{
   DWORD session = 0;

   if (!ProcessIdToSessionId(GetCurrentProcessId(), &session)) {
      *session_id = UINT32_MAX;
      return 0;
   }
   *session_id = (uint32_t)session;
   return pan_wddm_nt_name_build(name, (uint32_t)session, path,
                                 PAN_WDDM_NT_NAME_CHARS);
}

static NTSTATUS
kmt_open_nt_handle_from_name(void *ctx,
                             struct pan_wddm_open_nt_name_args *args)
{
   static void *fn;
   PFND3DKMT_OPENNTHANDLEFROMNAME open =
      (PFND3DKMT_OPENNTHANDLEFROMNAME)kmt_gdi32_proc(
         &fn, "D3DKMTOpenNtHandleFromName");
   D3DKMT_OPENNTHANDLEFROMNAME o;
   OBJECT_ATTRIBUTES attrs;
   UNICODE_STRING name;
   uint16_t path[PAN_WDDM_NT_NAME_CHARS];
   size_t len;
   NTSTATUS nt;

   (void)ctx;
   if (open == NULL)
      return KMT_STATUS_PROCEDURE_NOT_FOUND;
   if (args->name == NULL)
      return STATUS_INVALID_PARAMETER;

   /* Win32 名字换成本会话命名对象目录下的完整路径（pan_wddm_nt_name.h）不置
    * OBJ_CASE_INSENSITIVE（名字由建侧给出，按原样匹配） */
   len = kmt_nt_object_name(args->name, path, &args->session_id);
   if (len == 0)
      return KMT_STATUS_OBJECT_NAME_INVALID;
   memset(&name, 0, sizeof(name));
   name.Length = (USHORT)(len * sizeof(wchar_t));
   name.MaximumLength = (USHORT)(name.Length + sizeof(wchar_t));
   name.Buffer = (PWSTR)path;
   memset(&attrs, 0, sizeof(attrs));
   attrs.Length = sizeof(attrs);
   attrs.ObjectName = &name;

   memset(&o, 0, sizeof(o));
   o.dwDesiredAccess = args->desired_access;
   o.pObjAttrib = &attrs;
   nt = open(&o);
   args->nt_handle = o.hNtHandle;
   return nt;
}
/* 自管 VA 区间的预留（pan_wddm_xport.h 的 reserve_gpu_virtual_address 注）。
 * kmtprobe 在开发板上用 hAdapter 调过同一个入口 */
PAN_WDDM_XPORT_PASSTHRU(reserve_gpu_virtual_address,
                        D3DDDI_RESERVEGPUVIRTUALADDRESS,
                        D3DKMTReserveGpuVirtualAddress)
/* 关掉按 NT 句柄打开时另外回的键控互斥句柄（结构由调用方填，透传） */
PAN_WDDM_XPORT_PASSTHRU(destroy_keyed_mutex, D3DKMT_DESTROYKEYEDMUTEX,
                        D3DKMTDestroyKeyedMutex)

/* 导出共享对象与键控互斥的三项（中立形状见 pan_wddm_xport.h）。
 * 对象名先换成本会话命名对象目录下的完整路径（kmt_nt_object_name），由
 * UNICODE_STRING 带（字节数为路径字符数 * sizeof(wchar_t)，MaximumLength 多留
 * 一个结束符的位置），SecurityDescriptor 取自
 * SECURITY_ATTRIBUTES->lpSecurityDescriptor，Attributes 取调用方给的值（本驱动
 * 导出恒为 0；对象名按原样匹配，不置 OBJ_CASE_INSENSITIVE）。两个句柄
 * 与访问位原样交给系统。
 * D3DKMTShareObjects 的第三参必填（SAL 标 _In_）[SDK: shared/d3dkmthk.h] */
static NTSTATUS
kmt_share_objects(void *ctx, struct pan_wddm_share_objects_args *args)
{
   OBJECT_ATTRIBUTES attrs = { .Length = sizeof(attrs) };
   UNICODE_STRING object_name;
   uint16_t path[PAN_WDDM_NT_NAME_CHARS];
   const SECURITY_ATTRIBUTES *sa = args->security_attributes;
   HANDLE nt_handle = NULL;
   NTSTATUS nt;

   (void)ctx;

   if (args->count == 0 || args->count > D3DKMT_MAX_OBJECTS_PER_HANDLE ||
       args->objects == NULL)
      return STATUS_INVALID_PARAMETER;

   if (args->name != NULL) {
      size_t len = kmt_nt_object_name(args->name, path, &args->session_id);

      if (len == 0)
         return KMT_STATUS_OBJECT_NAME_INVALID;
      object_name.Length = (USHORT)(len * sizeof(wchar_t));
      object_name.MaximumLength = (USHORT)(object_name.Length + sizeof(wchar_t));
      object_name.Buffer = (PWSTR)path;
      attrs.ObjectName = &object_name;
   }
   if (sa != NULL && sa->lpSecurityDescriptor != NULL)
      attrs.SecurityDescriptor = sa->lpSecurityDescriptor;
   attrs.Attributes = args->attributes;

   /* 中立形状的对象数组就是 D3DKMT_HANDLE 数组（两者都是 4 字节无符号） */
   nt = D3DKMTShareObjects(args->count, (const D3DKMT_HANDLE *)args->objects,
                           &attrs, (DWORD)args->desired_access, &nt_handle);
   if (nt == 0)
      args->nt_handle = nt_handle;
   return nt;
}

/* 取得键控互斥。timeout_100ns 为空时 pTimeout 传 NULL（无限等待），否则把
 * 调用方算好的 NT 相对时间交进去。内核回的 GPU 同步对象当前值写回
 * fence_value（失败时这个值不参与判读）[SDK: shared/d3dkmthk.h] */
static NTSTATUS
kmt_acquire_keyed_mutex2(void *ctx, struct pan_wddm_keyed_mutex_args *args)
{
   D3DKMT_ACQUIREKEYEDMUTEX2 a;
   LARGE_INTEGER timeout;
   NTSTATUS nt;

   (void)ctx;

   memset(&a, 0, sizeof(a));
   a.hKeyedMutex = (D3DKMT_HANDLE)args->h_keyed_mutex;
   a.Key = args->key;
   if (args->timeout_100ns != NULL) {
      timeout.QuadPart = (LONGLONG)args->timeout_100ns[0];
      a.pTimeout = &timeout;
   }
   nt = D3DKMTAcquireKeyedMutex2(&a);
   args->fence_value = a.FenceValue;
   return nt;
}

/* 释放键控互斥到给定的键，并把 GPU 同步对象抬到给定的值
 * [SDK: shared/d3dkmthk.h] */
static NTSTATUS
kmt_release_keyed_mutex2(void *ctx, struct pan_wddm_keyed_mutex_args *args)
{
   D3DKMT_RELEASEKEYEDMUTEX2 a;

   (void)ctx;

   memset(&a, 0, sizeof(a));
   a.hKeyedMutex = (D3DKMT_HANDLE)args->h_keyed_mutex;
   a.Key = args->key;
   a.FenceValue = args->fence_value;
   return D3DKMTReleaseKeyedMutex2(&a);
}

/* 按全局句柄打开键控互斥与同步对象（中立形状见 pan_wddm_xport.h）。键控互斥的
 * 私有数据照 D3D12 运行时的打法给 4 字节、清零的缓冲
 * （CDevice::QueryAndOpenSharedResource 以 PrivateRuntimeDataSize 4 调
 * D3DKMTOpenKeyedMutex2；D3D11 建的键控互斥带 4 字节私有数据，开发板 km_fact2 实测
 * v2_priv_size=4）。两个入口按名字从 gdi32.dll 取（理由同 kmt_close_adapter：
 * D3D 用户态驱动的 DLL 链进的 D3DKMT 桩里有同名的 D3DKMTOpenSynchronizationObject） */
static NTSTATUS
kmt_open_keyed_mutex2(void *ctx, struct pan_wddm_open_shared_sync_args *args)
{
   static void *fn;
   PFND3DKMT_OPENKEYEDMUTEX2 open =
      (PFND3DKMT_OPENKEYEDMUTEX2)kmt_gdi32_proc(&fn, "D3DKMTOpenKeyedMutex2");
   D3DKMT_OPENKEYEDMUTEX2 o;
   uint32_t priv = 0;
   NTSTATUS nt;

   (void)ctx;

   args->h_local = 0;
   if (open == NULL)
      return KMT_STATUS_PROCEDURE_NOT_FOUND;
   memset(&o, 0, sizeof(o));
   o.hSharedHandle = (D3DKMT_HANDLE)args->h_shared;
   o.pPrivateRuntimeData = &priv;
   o.PrivateRuntimeDataSize = (UINT)sizeof(priv);
   nt = open(&o);
   if (nt == 0)
      args->h_local = (uint32_t)o.hKeyedMutex;
   return nt;
}

static NTSTATUS
kmt_open_synchronization_object(void *ctx,
                                struct pan_wddm_open_shared_sync_args *args)
{
   static void *fn;
   PFND3DKMT_OPENSYNCHRONIZATIONOBJECT open =
      (PFND3DKMT_OPENSYNCHRONIZATIONOBJECT)kmt_gdi32_proc(
         &fn, "D3DKMTOpenSynchronizationObject");
   D3DKMT_OPENSYNCHRONIZATIONOBJECT o;
   NTSTATUS nt;

   (void)ctx;

   args->h_local = 0;
   if (open == NULL)
      return KMT_STATUS_PROCEDURE_NOT_FOUND;
   memset(&o, 0, sizeof(o));
   o.hSharedHandle = (D3DKMT_HANDLE)args->h_shared;
   nt = open(&o);
   if (nt == 0)
      args->h_local = (uint32_t)o.hSyncObject;
   return nt;
}

/* 同步对象：建/毁/CPU 信号 3 个透传在此；CPU 等在下一行（既有，
 * 分页 fence 与 fence 原语共用）GPU 等/信号带 hContext，在 kmt_submit_command 后 */
PAN_WDDM_XPORT_PASSTHRU(create_synchronization_object2, D3DKMT_CREATESYNCHRONIZATIONOBJECT2, D3DKMTCreateSynchronizationObject2)
PAN_WDDM_XPORT_PASSTHRU(destroy_synchronization_object, D3DKMT_DESTROYSYNCHRONIZATIONOBJECT, D3DKMTDestroySynchronizationObject)
PAN_WDDM_XPORT_PASSTHRU(signal_synchronization_object_from_cpu, D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU, D3DKMTSignalSynchronizationObjectFromCpu)
PAN_WDDM_XPORT_PASSTHRU(wait_for_synchronization_object_from_cpu, D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU, D3DKMTWaitForSynchronizationObjectFromCpu)

/* 适配器枚举：两段式流程与失败日志在 pan_wddm_xport_enum.c，这里只取函数指针。
 * D3DKMTEnumAdapters3 按名字从 gdi32.dll 取，取不到（旧系统）时为 NULL，共用
 * 函数改用 D3DKMTEnumAdapters2；D3DKMTEnumAdapters2 经导入库直接链接。 */
static int
kmt_enum_adapters(void *ctx, D3DKMT_ADAPTERINFO **out_adapters, ULONG *out_count)
{
   pan_wddm_enum_adapters3_fn enum3 =
      (pan_wddm_enum_adapters3_fn)(void *)GetProcAddress(
         GetModuleHandleA("gdi32.dll"), "D3DKMTEnumAdapters3");

   (void)ctx;
   return pan_wddm_xport_enum_adapters("kmt", enum3, D3DKMTEnumAdapters2,
                                       out_adapters, out_count);
}

/* ---- hContext 中立化（uint64_t）的 4 个入口：KMT 侧句柄本就 32 位，截断 /
 *      零扩展无损；回调传输这里原样传指针宽 HANDLE ---- */

static NTSTATUS
kmt_escape(void *ctx, D3DKMT_ESCAPE *args, uint64_t hcontext)
{
   (void)ctx;
   args->hContext = (D3DKMT_HANDLE)hcontext;
   return D3DKMTEscape(args);
}

static NTSTATUS
kmt_create_context_virtual(void *ctx, D3DKMT_CREATECONTEXTVIRTUAL *args,
                           uint64_t *out_hcontext)
{
   NTSTATUS nt;

   (void)ctx;
   nt = D3DKMTCreateContextVirtual(args);
   *out_hcontext = args->hContext;   /* 失败时调用方不看（它每轮先 memset 过 args） */
   return nt;
}

static NTSTATUS
kmt_destroy_context(void *ctx, uint64_t hcontext)
{
   D3DKMT_DESTROYCONTEXT dc = { .hContext = (D3DKMT_HANDLE)hcontext };

   (void)ctx;
   return D3DKMTDestroyContext(&dc);
}

static NTSTATUS
kmt_submit_command(void *ctx, D3DKMT_SUBMITCOMMAND *args, uint64_t hcontext)
{
   (void)ctx;
   /* dxgkrnl 不解释 Commands 内容（KMD 用 RKG_SUB_QUEUE.StreamAddr，kmtsmoke
    * 注）单上下文广播，句柄由传输填 */
   args->BroadcastContextCount = 1;
   args->BroadcastContext[0] = (D3DKMT_HANDLE)hcontext;
   return D3DKMTSubmitCommand(args);
}

/* ---- 硬件队列（UMC-KMOD-HWQ）hHwContext 与 hHwQueue 同样由传输按参数填
 *      （KMT 侧截断到 32 位无损，回调侧是指针宽 HANDLE）。create 回填的队列
 *      句柄按 64 位交出，destroy 自己拼结构（同 kmt_destroy_context） ---- */

static NTSTATUS
kmt_create_hw_queue(void *ctx, D3DKMT_CREATEHWQUEUE *args, uint64_t hhwcontext,
                    uint64_t *out_hhwqueue)
{
   NTSTATUS nt;

   (void)ctx;
   args->hHwContext = (D3DKMT_HANDLE)hhwcontext;
   nt = D3DKMTCreateHwQueue(args);
   *out_hhwqueue = args->hHwQueue;   /* 失败时调用方不看 */
   return nt;
}

static NTSTATUS
kmt_destroy_hw_queue(void *ctx, uint64_t hhwqueue)
{
   D3DKMT_DESTROYHWQUEUE dq = { .hHwQueue = (D3DKMT_HANDLE)hhwqueue };

   (void)ctx;
   return D3DKMTDestroyHwQueue(&dq);
}

static NTSTATUS
kmt_submit_command_to_hw_queue(void *ctx, D3DKMT_SUBMITCOMMANDTOHWQUEUE *args,
                               uint64_t hhwqueue)
{
   (void)ctx;
   args->hHwQueue = (D3DKMT_HANDLE)hhwqueue;
   return D3DKMTSubmitCommandToHwQueue(args);
}

/* 打开时 GPU 侧的等与信号：把队列句柄填进结构后直通系统入口。等待结构的
 * 队列字段是单个 hHwQueue；信号结构用"广播数组"，调用方给一个元素并把个数
 * 定为 1，这里只填第 0 项（数组元素是 32 位，句柄按参数截断） */
static NTSTATUS
kmt_submit_wait_for_sync_objects_to_hw_queue(
   void *ctx, D3DKMT_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE *args, uint64_t hhwqueue)
{
   (void)ctx;
   args->hHwQueue = (D3DKMT_HANDLE)hhwqueue;
   return D3DKMTSubmitWaitForSyncObjectsToHwQueue(args);
}

static NTSTATUS
kmt_submit_signal_sync_objects_to_hw_queue(
   void *ctx, D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE *args, uint64_t hhwqueue)
{
   (void)ctx;
   /* BroadcastHwQueueArray 的元素是 D3DKMT_HANDLE（32 位）调用方恒把个数定为
    * 1，填第 0 项即"排到这个队列" */
   if (args->BroadcastHwQueueArray != NULL && args->BroadcastHwQueueCount > 0)
      ((D3DKMT_HANDLE *)(uintptr_t)args->BroadcastHwQueueArray)[0] =
         (D3DKMT_HANDLE)hhwqueue;
   return D3DKMTSubmitSignalSyncObjectsToHwQueue(args);
}

/* ---- GPU 等 / 信号同步对象：hContext 同样由传输按参数填（KMT 侧
 *      截断到 32 位无损，回调侧是指针宽 HANDLE）。信号是二版结构：
 *      没有 hContext 字段，上下文经广播数组携带，调用方把个数定为 1 并指向自己
 *      一个元素，这里只填第 0 项（同硬件队列信号的约定） ---- */

static NTSTATUS
kmt_wait_for_synchronization_object_from_gpu(
   void *ctx, D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU *args, uint64_t hcontext)
{
   (void)ctx;
   args->hContext = (D3DKMT_HANDLE)hcontext;
   return D3DKMTWaitForSynchronizationObjectFromGpu(args);
}

static NTSTATUS
kmt_signal_synchronization_object_from_gpu(
   void *ctx, D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *args, uint64_t hcontext)
{
   (void)ctx;
   if (args->BroadcastContextArray != NULL && args->BroadcastContextCount > 0)
      ((D3DKMT_HANDLE *)(uintptr_t)args->BroadcastContextArray)[0] =
         (D3DKMT_HANDLE)hcontext;
   return D3DKMTSignalSynchronizationObjectFromGpu2(args);
}

/* 页表更新：KMT 侧的 D3DKMTUpdateGpuVirtualAddress。中立操作按 SDK 结构
 * 逐字段填好，hContext 截成 32 位（KMT 上下文句柄本来就是 D3DKMT_HANDLE）。
 * 每次调用最多 PAN_WDDM_UPDATE_VA_MAX_OPS 项（分块由共享代码做）。 */
static NTSTATUS
kmt_update_gpu_virtual_address(void *ctx,
                               const struct pan_wddm_update_va_args *args)
{
   D3DKMT_UPDATEGPUVIRTUALADDRESS up;
   D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION ops[PAN_WDDM_UPDATE_VA_MAX_OPS];

   (void)ctx;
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
   return D3DKMTUpdateGpuVirtualAddress(&up);
}

const struct pan_wddm_xport pan_wddm_xport_kmt = {
   .enum_adapters = kmt_enum_adapters,
   .open_adapter_from_luid = kmt_open_adapter_from_luid,
   .create_device = kmt_create_device,
   .destroy_device = kmt_destroy_device,
   .close_adapter = kmt_close_adapter,
   .query_adapter_info = kmt_query_adapter_info,
   .create_allocation2 = kmt_create_allocation2,
   .destroy_allocation2 = kmt_destroy_allocation2,
   .lock2 = kmt_lock2,
   .unlock2 = kmt_unlock2,
   .offer_allocations = kmt_offer_allocations,
   .reclaim_allocations = kmt_reclaim_allocations,
   .create_paging_queue = kmt_create_paging_queue,
   .destroy_paging_queue = kmt_destroy_paging_queue,
   .map_gpu_virtual_address = kmt_map_gpu_virtual_address,
   .free_gpu_virtual_address = kmt_free_gpu_virtual_address,
   .make_resident = kmt_make_resident,
   .evict = kmt_evict,
   .query_video_memory_info = kmt_query_video_memory_info,
   .query_resource_info_from_nt_handle = kmt_query_resource_info_from_nt_handle,
   .open_resource_from_nt_handle = kmt_open_resource_from_nt_handle,
   .reserve_gpu_virtual_address = kmt_reserve_gpu_virtual_address,
   .destroy_keyed_mutex = kmt_destroy_keyed_mutex,
   .create_synchronization_object2 = kmt_create_synchronization_object2,
   .destroy_synchronization_object = kmt_destroy_synchronization_object,
   .signal_synchronization_object_from_cpu = kmt_signal_synchronization_object_from_cpu,
   .wait_for_synchronization_object_from_cpu =
      kmt_wait_for_synchronization_object_from_cpu,
   .wait_for_synchronization_object_from_gpu =
      kmt_wait_for_synchronization_object_from_gpu,
   .signal_synchronization_object_from_gpu =
      kmt_signal_synchronization_object_from_gpu,
   .escape = kmt_escape,
   .create_context_virtual = kmt_create_context_virtual,
   .destroy_context = kmt_destroy_context,
   .submit_command = kmt_submit_command,
   .create_hw_queue = kmt_create_hw_queue,
   .destroy_hw_queue = kmt_destroy_hw_queue,
   .submit_command_to_hw_queue = kmt_submit_command_to_hw_queue,
   .submit_wait_for_sync_objects_to_hw_queue =
      kmt_submit_wait_for_sync_objects_to_hw_queue,
   .submit_signal_sync_objects_to_hw_queue =
      kmt_submit_signal_sync_objects_to_hw_queue,
   .update_gpu_virtual_address = kmt_update_gpu_virtual_address,
   .query_resource_info = kmt_query_resource_info,
   .open_resource2 = kmt_open_resource2,
   .open_nt_handle_from_name = kmt_open_nt_handle_from_name,
   .share_objects = kmt_share_objects,
   .acquire_keyed_mutex2 = kmt_acquire_keyed_mutex2,
   .release_keyed_mutex2 = kmt_release_keyed_mutex2,
   .open_keyed_mutex2 = kmt_open_keyed_mutex2,
   .open_synchronization_object = kmt_open_synchronization_object,
   /* caps 为 0、两个槽不填：没有运行时这一层 */
   .kind = PAN_WDDM_KMOD_XPORT_KMT,
};

#endif /* _WIN32 */
