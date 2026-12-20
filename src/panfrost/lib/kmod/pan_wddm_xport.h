/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD

/*
 * rk3588gpu-win：pan_wddm kmod 后端的传输层。
 * struct pan_wddm_xport = 后端用到的全部内核调用的函数表；pan_wddm_kmod.c /
 * pan_wddm_kmod_submit.c 不再直接调 D3DKMT*，一律经 xport。Windows 档 KMT 传输
 * （pan_wddm_xport_kmt.c，现有 D3DKMT 调用原样搬入，PanVK 行为不变），Linux
 * 来宾档 dxcore 传输（pan_wddm_xport_dxcore.c，经 libdxcore.so 转发）
 * 再加"回调传输"（D3DDDI_DEVICECALLBACKS，入口一一对应，对照表见  报告）。
 *
 * 参数形式：能透传的入口一律带 D3DKMT 结构指针（调用方填法与  前逐字节
 * 相同，KMT 传输一行转发）携带上下文或队列句柄的入口（escape /
 * create_context_virtual / destroy_context / submit_command + GPU 等/信号同步
 * 对象，；硬件队列三项与队列上的等/信号，UMC-KMOD-HWQ）把句柄提成
 * uint64_t——回调侧的
 * 上下文与队列句柄都是 HANDLE（指针宽：pfnCreateContextVirtualCb 的 hContext
 * 在 d3dumddi.h，D3DDDICB_*_FROMGPU.hContext 在 ，
 * D3DDDICB_CREATEHWQUEUE.hHwQueue 在 ；运行时给的值按指针宽原样保存
 * 与回传，不能截断），而 D3DKMT_HANDLE 只有 32 位。KMT 传输零扩展读出 /
 * 截断写入，回调传输原样传。
 *
 * ctx：传输私有上下文。KMT 传输不用（句柄随结构走 / 在 pan_wddm_kmod_dev
 * 里），恒 NULL；回调传输 = 运行时句柄与回调表（hRTAdapter/hRTDevice/
 * KTCallbacks， 定义）。
 */

#pragma once

#include "pan_wddm_abi.h"

#ifdef PAN_WDDM

#include <stdint.h>

#ifdef _WIN32
/* 自含：NTSTATUS / D3DKMT_* / D3DDDI_* 类型（与 pan_wddm_kmod_priv.h 同三件套，
 * 重复包含由 SDK 头守卫吸收）。meson.build 在命令行已定义
 * WIN32_LEAN_AND_MEAN，加守卫避免宏重定义告警 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winternl.h>
#include <d3dkmthk.h>
#else
/* Linux 来宾档：类型由 ABI 头提供，不包含 Windows SDK 头 */
#include "pan_wddm_abi_dev.h"
#include "pan_wddm_abi_alloc.h"
#include "pan_wddm_abi_sync.h"
#endif

#include "pan_kmod.h"

/* 带标记的提交的参数（纯 C 头，不引 WDK 类型） */
#include "pan_wddm_markers.h"

/* 传输层"这个入口运行时没有给"的返回码（STATUS_NOT_SUPPORTED 的原值）。
 * 与真正的调用失败分开：失败要按返回码回报；入口缺席时调用方按"没有这个入口"
 * 处理，不当失败。回调传输用它表示 pfnReserveGpuVirtualAddressCb 为 NULL。 */
#define PAN_WDDM_NT_ENTRY_ABSENT ((NTSTATUS)0xC00000BBL)

/* 枚举两次调用后的个数：第二次（填表）调用后 NumAdapters 是实际写入的个数，
 * 第一次（sizing）调用可能多算一个；多出的尾部项是清零项（hAdapter=0、
 * LUID=0），不进入识别
 *
 * filled 大于 sizing 只可能是第二次调用回了 STATUS_BUFFER_TOO_SMALL，
 * 调用方按枚举失败处理；这里按分配个数截断。 */
static inline ULONG
pan_wddm_kmod_enum_size(ULONG sizing_count, ULONG filled_count)
{
   return filled_count < sizing_count ? filled_count : sizing_count;
}

/* 一次页表更新的参数（中立形状）。KMT 侧照它填
 * D3DKMT_UPDATEGPUVIRTUALADDRESS，回调侧填 D3DDDICB_UPDATEGPUVIRTUALADDRESS；
 * hcontext 的宽度差异按本文件头的约定提成 uint64_t，hdevice 只有 KMT 侧用。 */
struct pan_wddm_update_va_args {
   uint32_t hdevice;
   uint64_t hcontext;
   const struct pan_kmod_va_update_op *ops;
   uint32_t op_count;
   uint32_t fence_handle;
   uint64_t fence_value;
   bool do_not_wait;
};

/* 一次系统调用的操作上限。页表更新排队超过 128 项时调用线程被阻塞，这里按
 * 128 分块，每块一次调用。 */
#define PAN_WDDM_UPDATE_VA_MAX_OPS 128

/* ---- 驻留的逐出与显存预算（中立形状，两个传输各自换成
 *      D3DKMT / D3DDDICB 结构） ---- */

/* 从本设备的驻留名单逐出分配。flags 取 D3DDDI_EVICT_FLAGS 的位：bit0 =
 * EvictOnlyIfNecessary、bit1 = NotWrittenTo；本任务的逐出按"必须让出"发，
 * 两位都是 0。num_bytes_to_trim 是出参：系统认为还要让出多少字节才能满足新预算
 * （0 = 系统没有要求）。 */
struct pan_wddm_evict_args {
   uint32_t hdevice;                 /* KMT 侧用；回调侧不用 */
   uint32_t allocation_count;
   const uint32_t *allocation_list;  /* D3DKMT_HANDLE 数组 */
   uint32_t flags;
   uint64_t num_bytes_to_trim;
};

/* 本地段组的显存预算与用量（字节）。段组由 Windows 传输固定选
 * D3DKMT_MEMORY_SEGMENT_GROUP_LOCAL，调用方不传组号。 */
struct pan_wddm_memory_info_args {
   uint32_t hadapter;                /* KMT 侧用；回调侧没有这一入口 */
   uint64_t budget;                  /* out */
   uint64_t current_usage;           /* out */
};

#ifdef _WIN32
/* 组成实际交给 D3DKMTQueryVideoMemoryInfo 的结构并调用它。生产路径传系统入口，
 * 单测传假入口，以核对完整结构并按段组返回开发板实测值。 */
NTSTATUS
pan_wddm_xport_kmt_query_video_memory_info_with_fn(
   struct pan_wddm_memory_info_args *args,
   PFND3DKMT_QUERYVIDEOMEMORYINFO query);
#endif

/* ---- 按全局句柄打开共享资源（D3DKMTQueryResourceInfo → D3DKMTOpenResource2），
 *      以及按名字取 NT 句柄（D3DKMTOpenNtHandleFromName）。
 *      结构用中立形状，不引 D3DKMT_QUERYRESOURCEINFO / D3DKMT_OPENRESOURCE /
 *      D3DKMT_OPENNTHANDLEFROMNAME：Linux 来宾档的 ABI 头里没有这三个类型，与
 *      上面 evict、显存预算两项同一个做法。KMT 传输把中立形状换成那三个结构；
 *      回调传输（D3DDDI_DEVICECALLBACKS）没有这些入口，三项恒 NULL，调用方见
 *      NULL 就拒绝并写原因。 ---- */

/* 问长度。出参四项的含义与 D3DKMT_QUERYRESOURCEINFO 相同
 * [SDK: shared/d3dkmthk.h]。 */
struct pan_wddm_global_resource_info {
   uint32_t hdevice;            /* in：本进程的设备句柄 */
   uint32_t hglobal_share;      /* in：全局共享句柄（IDXGIResource::GetSharedHandle） */
   uint32_t runtime_priv_size;  /* out：本次打开要给运行时私有数据的字节数 */
   uint32_t total_priv_size;    /* out：各分配私有数据的总缓冲字节数 */
   uint32_t res_priv_size;      /* out：资源级私有数据字节数 */
   uint32_t num_allocations;    /* out：分配个数 */
};

/* 打开。字段与 D3DKMT_OPENRESOURCE 一一对应
 * [SDK: shared/d3dkmthk.h]。全局句柄的打开没有键控互斥的两个出参
 * （该结构没有这两个字段）带键控互斥的资源把两者的全局句柄记在运行时私有
 * 数据里，调用方另按 open_keyed_mutex2 与 open_synchronization_object 打开。 */
struct pan_wddm_global_open_args {
   uint32_t hdevice;
   uint32_t hglobal_share;
   D3DDDI_OPENALLOCATIONINFO2 *alloc_info; /* in/out：一个元素，内核回填 hAllocation */
   uint32_t runtime_priv_size;
   void *runtime_priv;
   uint32_t res_priv_size;
   void *res_priv;
   uint32_t total_priv_size;  /* in/out：调用后为实际写入的字节数 */
   void *total_priv;
   uint32_t h_resource;       /* out：本进程的资源句柄 */
};

/* 按名字取本进程的 NT 句柄 [SDK: shared/d3dkmthk.h]。name 是 Win32
 * 名字（"Local\xxx"、"Global\xxx" 或不带前缀）KMT 传输按本进程的会话号把它换成
 * 对象管理器的完整路径（pan_wddm_nt_name.h）再放进 OBJECT_ATTRIBUTES.ObjectName。
 * 名字为空、过长或取不到会话号时，传输回 STATUS_OBJECT_NAME_INVALID（0xC0000033），
 * 不调系统入口。 */
struct pan_wddm_open_nt_name_args {
   uint32_t desired_access;  /* in：Win32 访问位（GENERIC_ALL 为 0x10000000） */
   const uint16_t *name;     /* in：UTF-16 Win32 名字（Windows 的 wchar_t） */
   void *nt_handle;          /* out：本进程的 NT 句柄；成功时由调用方 CloseHandle */
   uint32_t session_id;      /* out：换路径用的会话号，取不到时为 UINT32_MAX（日志用） */
};

/* ---- 导出共享对象与键控互斥（中立形状，两个传输各自换成 D3DKMT 结构）。
 *      Linux 来宾档的 ABI 头里没有 D3DKMTShareObjects、
 *      D3DKMT_ACQUIREKEYEDMUTEX2、D3DKMT_RELEASEKEYEDMUTEX2 用的类型，与上面
 *      几项同一个做法：本头只写中立形状，KMT 传输把名字、安全描述符与句柄换进
 *      D3DKMT 结构。回调传输没有这三项（它不导出、不开带键控互斥的资源），
 *      恒 NULL，调用方见 NULL 就拒绝并写原因。 ---- */

/* 把一组对象共享成一个 NT 句柄。name 非空时是 Win32 名字，KMT 传输按本进程的
 * 会话号换成对象管理器的完整路径（pan_wddm_nt_name.h，与按名字打开同一换法）再放进
 * OBJECT_ATTRIBUTES.ObjectName（不置 OBJ_CASE_INSENSITIVE：Win32 的对象名区分
 * 大小写）名字为空、过长或取不到会话号时回 STATUS_OBJECT_NAME_INVALID
 * （0xC0000033），不调系统入口。security_attributes 非空时取它的
 * lpSecurityDescriptor。两者都由调用方给，传输侧不保存。
 * [SDK: shared/d3dkmthk.h] */
struct pan_wddm_share_objects_args {
   uint32_t count;                  /* in：对象个数（1..D3DKMT_MAX_OBJECTS_PER_HANDLE） */
   const uint32_t *objects;         /* in：D3DKMT_HANDLE 数组 */
   uint32_t desired_access;         /* in：Win32 访问位（GENERIC_ALL 为 0x10000000） */
   const uint16_t *name;            /* in：UTF-16 Win32 对象名，NULL = 匿名对象 */
   const void *security_attributes; /* in：SECURITY_ATTRIBUTES*，NULL = 缺省安全 */
   uint32_t attributes;             /* in：OBJECT_ATTRIBUTES.Attributes 原值。本驱动
                                     * 导出恒为 0：导出的句柄由驱动留存，交给
                                     * 应用的副本由 DuplicateHandle 按
                                     * bInheritHandle 置继承位 */
   void *nt_handle;                 /* out：本进程的 NT 句柄，归调用方 */
   uint32_t session_id;             /* out：有名字时换路径用的会话号，取不到时为
                                     * UINT32_MAX（日志用） */
};

/* 一次取得或释放键控互斥。timeout_100ns 指向 NT 相对时间（负的 100 ns 单位，
 * 0 = 不等待），NULL = 无限等待（pTimeout 传 NULL）只有取得看它。
 * fence_value 在取得时是出参（GPU 同步对象的当前值），释放时是入参（新值）。
 * [SDK: shared/d3dkmthk.h] */
struct pan_wddm_keyed_mutex_args {
   uint32_t h_keyed_mutex;
   uint64_t key;
   const int64_t *timeout_100ns;
   uint64_t fence_value;
};

/* 按全局共享句柄打开键控互斥或同步对象：in 为全局句柄，out 为本进程的句柄。
 * 键控互斥的私有数据由 KMT 传输按 D3D12 运行时的打法给 4 字节、清零的缓冲
 * [SDK: shared/d3dkmthk.h 的
 * D3DKMT_OPENKEYEDMUTEX2 与 D3DKMT_OPENSYNCHRONIZATIONOBJECT] */
struct pan_wddm_open_shared_sync_args {
   uint32_t h_shared; /* in：全局共享句柄 */
   uint32_t h_local;  /* out：本进程的句柄 */
};

/* 中立操作 → D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION（KMT、回调与 dxcore 三路
 * 共用，实现在 pan_wddm_kmod.c；Linux 来宾档的结构在 pan_wddm_abi_alloc.h）。 */
void pan_wddm_update_va_op_to_ddi(const struct pan_kmod_va_update_op *in,
                                  D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION *out);

struct pan_wddm_xport {
   /* ---- 适配器 / 设备建拆（回调传输没有：运行时代办， ；故 ctx 可为
    *      NULL，KMT 实现不读）。enum_adapters 的 *out_adapters 归调用方 free() ---- */
   int      (*enum_adapters)(void *ctx, D3DKMT_ADAPTERINFO **out_adapters,
                             ULONG *out_count);
   NTSTATUS (*open_adapter_from_luid)(void *ctx, D3DKMT_OPENADAPTERFROMLUID *args);
   NTSTATUS (*create_device)(void *ctx, D3DKMT_CREATEDEVICE *args);
   NTSTATUS (*destroy_device)(void *ctx, D3DKMT_DESTROYDEVICE *args);
   NTSTATUS (*close_adapter)(void *ctx, D3DKMT_CLOSEADAPTER *args);
   NTSTATUS (*query_adapter_info)(void *ctx, D3DKMT_QUERYADAPTERINFO *args);

   /* ---- 分配与 CPU 映射 ---- */
   NTSTATUS (*create_allocation2)(void *ctx, D3DKMT_CREATEALLOCATION *args);
   /* rk3588gpu-win：第三参 h_rt_resource = 回调侧按资源销毁的运行时句柄
    * （D3DDDICB_DEALLOCATE2.hResource，指针宽——回调结构里的 HANDLE 与
    * D3DKMT_DESTROYALLOCATION2 里 32 位的 hResource 不是一回事，装不下，才像
    * hContext 一样提成独立参数）。0 = 按句柄表销毁（现状：args 的
    * phAllocationList/AllocationCount 逐字段搬）。非 0 时回调侧忽略 args 里的
    * 句柄表（D3DDDICB_DEALLOCATE2：hResource 非 NULL 时 NumAllocations /
    * HandleList 都被运行时忽略）。KMT 传输无运行时句柄，恒忽略第三参。 */
   NTSTATUS (*destroy_allocation2)(void *ctx, D3DKMT_DESTROYALLOCATION2 *args,
                                   uint64_t h_rt_resource);
   NTSTATUS (*lock2)(void *ctx, D3DKMT_LOCK2 *args);
   NTSTATUS (*unlock2)(void *ctx, D3DKMT_UNLOCK2 *args);

   /* ---- 让出与收回（rk3588gpu-win ， U1）。
    *      参数用 KMT 侧结构：KMT 传输直通 D3DKMTOfferAllocations /
    *      D3DKMTReclaimAllocations2；回调传输换成
    *      D3DDDICB_OFFERALLOCATIONS2 / D3DDDICB_RECLAIMALLOCATIONS3（新版回调
    *      缺时退到旧回调）。两条约定：
    *      1. 只接受按分配句柄（HandleList）。回调侧的 pResources 是运行时资源
    *         HANDLE，本后端没有 32 位分配句柄 ↔ 资源句柄的映射，传入即拒绝。
    *      2. reclaim 的 pResults 与 PagingFenceValue 由传输回填，在返回 0 或
    *         STATUS_PENDING 时有效；其它返回值不得读结果。优先级只接受 1～4
    *         */
   NTSTATUS (*offer_allocations)(void *ctx, D3DKMT_OFFERALLOCATIONS *args);
   NTSTATUS (*reclaim_allocations)(void *ctx, D3DKMT_RECLAIMALLOCATIONS2 *args);

   /* ---- 分页队列 / GPU VA / 驻留（D3DDDI_* 结构两种 API 同布局，透传） ---- */
   NTSTATUS (*create_paging_queue)(void *ctx, D3DKMT_CREATEPAGINGQUEUE *args);
   NTSTATUS (*destroy_paging_queue)(void *ctx, D3DDDI_DESTROYPAGINGQUEUE *args);
   NTSTATUS (*map_gpu_virtual_address)(void *ctx, D3DDDI_MAPGPUVIRTUALADDRESS *args);
   NTSTATUS (*free_gpu_virtual_address)(void *ctx, D3DKMT_FREEGPUVIRTUALADDRESS *args);
   NTSTATUS (*make_resident)(void *ctx, D3DDDI_MAKERESIDENT *args);
   /* ---- 导入共享分配的驻留管理 ----
    * evict：从本设备的驻留名单逐出一批分配（一次一块）。KMT 传输直通
    * D3DKMTEvict，回调传输走 pfnEvictCb（D3DDDICB_EVICT）。回调传输没给这个
    * 回调时 evict 为 NULL，调用方按"逐不出"处理并写原因。
    * query_video_memory_info：本地段组的 Budget 与 CurrentUsage。只有 KMT 传输
    * 有（D3DKMTQueryVideoMemoryInfo）D3DDDI_DEVICECALLBACKS 里没有等价的预算
    * 查询，回调传输的这一项为 NULL，调用方改用 KMT 传输直查（见
    * pan_wddm_kmod.c 的 wddm_resid_budget_sample）。结构用中立形状（不引
    * D3DDDI_EVICT / D3DKMT_QUERYVIDEOMEMORYINFO：Linux 来宾档的 ABI 头里没有
    * 这两个类型）。 */
   NTSTATUS (*evict)(void *ctx, struct pan_wddm_evict_args *args);
   NTSTATUS (*query_video_memory_info)(
      void *ctx, struct pan_wddm_memory_info_args *args);

   /* ---- 同步对象（monitored fence 原语，pan_wddm_fence.c；建/毁/CPU
    *      信号/D3DKMT 结构透传。回调侧 D3DDDICB_ 版无 hDevice 字段——首参
    *      hRTDevice 由传输从 xctx 取，见文件头注） ---- */
   NTSTATUS (*create_synchronization_object2)(
      void *ctx, D3DKMT_CREATESYNCHRONIZATIONOBJECT2 *args);
   NTSTATUS (*destroy_synchronization_object)(
      void *ctx, D3DKMT_DESTROYSYNCHRONIZATIONOBJECT *args);
   NTSTATUS (*signal_synchronization_object_from_cpu)(
      void *ctx, D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU *args);

   /* ---- CPU 等同步对象（分页 fence 与 fence 原语都用它） ---- */
   NTSTATUS (*wait_for_synchronization_object_from_cpu)(
      void *ctx, D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *args);

   /* GPU 等 / 信号：hContext 提成 uint64_t（文件头注的 6 入口之二——KMT 侧
    * D3DKMT_*_FROMGPU.hContext 是 32 位（d3dkmthk.h），回调侧
    * D3DDDICB_*_FROMGPU.hContext 是 HANDLE 指针宽）等待的 args.hContext 字段
    * 由传输按参数填（同 escape 的约定）。
    * 信号用带 D3DDDICB_SIGNALFLAGS 的二版结构——一版没有
    * Flags，排队值抬高系统认定的当前值时只能被拒（0xC000000D）。二版结构没有
    * hContext 字段，上下文经广播数组携带：调用方把 BroadcastContextCount 定为
    * 1 并指向自己的一个元素，传输把第 0 项填成参数给的句柄（KMT 侧元素是 32
    * 位 D3DKMT_HANDLE，回调侧元素是指针宽 HANDLE、要另用一个数组再填，同硬件
    * 队列信号的约定） */
   NTSTATUS (*wait_for_synchronization_object_from_gpu)(
      void *ctx, D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU *args,
      uint64_t hcontext);
   NTSTATUS (*signal_synchronization_object_from_gpu)(
      void *ctx, D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *args,
      uint64_t hcontext);

   /* ---- Escape / 上下文 / 提交（hContext 中立化为 uint64_t，见文件头）。
    *      escape 的 args 由调用方填 hAdapter/hDevice/Type/私有数据，hContext
    *      字段由传输按参数填；submit_command 的 BroadcastContext 同理由传输填 ---- */
   NTSTATUS (*escape)(void *ctx, D3DKMT_ESCAPE *args, uint64_t hcontext);
   NTSTATUS (*create_context_virtual)(void *ctx, D3DKMT_CREATECONTEXTVIRTUAL *args,
                                      uint64_t *out_hcontext);
   NTSTATUS (*destroy_context)(void *ctx, uint64_t hcontext);
   NTSTATUS (*submit_command)(void *ctx, D3DKMT_SUBMITCOMMAND *args,
                               uint64_t hcontext);

   /* ---- 按 NT 句柄打开共享资源（rk3588gpu-win ，  第 5 行）。
    *      KMT 传输直通 D3DKMTQueryResourceInfoFromNtHandle /
    *      D3DKMTOpenResourceFromNtHandle，结构由调用方填（同上面各透传项）
    *      回调传输（D3DDDI_DEVICECALLBACKS）没有对应入口，两项恒 NULL——
    *      调用方见 NULL 就拒绝并写一行原因。放在表尾：前面的入口偏移不动，
    *      已有初始化（含回调传输）不用改。 ---- */
   NTSTATUS (*query_resource_info_from_nt_handle)(
      void *ctx, D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE *args);
   NTSTATUS (*open_resource_from_nt_handle)(
      void *ctx, D3DKMT_OPENRESOURCEFROMNTHANDLE *args);

   /* ---- GPU VA 预留（D3DKMTReserveGpuVirtualAddress，D3DDDI 结构透传）。
    *      两路都接：KMT 传输直调 D3DKMTReserveGpuVirtualAddress，按
    *      wdev->hAdapter 预留；回调传输经 pfnReserveGpuVirtualAddressCb，
    *      hAdapter 传 0，运行时按它为本次调用填内核句柄
    *      [网页: https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/
    *      d3dumddi/nc-d3dumddi-pfnd3dddi_reservegpuvirtualaddresscb]。
    *      不带 AUTO_VA 的 VM 把自管的 VA 区间整段预留，避免同进程别的设备
    *      按 BaseAddress 0 映射时被 VidMm 放进来；平铺资源的身份分配也按资源
    *      预留一段（pan_wddm_kmod_bo_alloc_gpu_va）。VM 或 BO 销毁时按预留
    * 点 Free 整段；预留区里的 UNMAP 不用它，按 NoAccess 重新映射。
    *      D3D12 传输的这一项经 pan_wddm_xport_d3dddi_reserve_gpu_virtual_address
    *      调回调传输的同一个实现。运行时的回调为 NULL 时回调传输回
    *      PAN_WDDM_NT_ENTRY_ABSENT。放在表尾，理由同上 ---- */
   NTSTATUS (*reserve_gpu_virtual_address)(
      void *ctx, D3DDDI_RESERVEGPUVIRTUALADDRESS *args);

   /* ---- 键控互斥的销毁（rk3588gpu-win）。按 NT 句柄打开带键控互斥的共享
    *      资源时，Open 另外回 hKeyedMutex 与 hSyncObject；两个句柄按进程各算
    *      各的，关资源（DestroyAllocation2 带 hResource）不代关，所以 BO 释放
    *      时自己关。同步对象用上面已有的 destroy_synchronization_object，这里
    *      只补键控互斥的入口 [SDK: d3dkmthk.h]。回调传输恒 NULL：
    *      它没有打开入口，走不到这里。放在表尾，理由同上 ---- */
   NTSTATUS (*destroy_keyed_mutex)(void *ctx, D3DKMT_DESTROYKEYEDMUTEX *args);

   /* ---- 硬件队列（UMC-KMOD-HWQ）。系统打开了硬件调度时，每个组（上下文）
    *      建成后紧接着建一个硬件队列，组拆除时先拆它；打开时的提交走
    *      submit_command_to_hw_queue。
    *
    *      队列句柄按 hContext 的既有做法提成独立参数：KMT 侧的
    *      D3DKMT_CREATEHWQUEUE.hHwQueue、D3DKMT_DESTROYHWQUEUE.hHwQueue 与
    *      D3DKMT_SUBMITCOMMANDTOHWQUEUE.hHwQueue 是 32 位 D3DKMT_HANDLE
    *      （d3dkmthk.h、5212-5230），回调侧的 hHwQueue 是 HANDLE、
    *      指针宽（d3dumddi.h、4131-4134、4148-4164），装不进 32 位。
    *      因此 hHwContext 与 hHwQueue 都由传输按参数填：KMT 传输截断写入，
    *      回调传输原样传。create 的出参按 64 位保存回填的队列句柄；destroy
    *      由传输自己拼 D3DKMT_DESTROYHWQUEUE（同 destroy_context）。
    *
    *      D3D 运行时回调的传输已接上这五项（建队列、拆队列、经队列提交、
    *      队列上的等与信号）。运行时的回调缺任一项时，建设备即把设备定为
    *      未打开；共享代码见到 NULL 仍按"未打开"处理：不带 HwQueueSupported
    *      建上下文、不建队列。
    *      放在表尾，理由同上（已有初始化不用改）。 ---- */
   NTSTATUS (*create_hw_queue)(void *ctx, D3DKMT_CREATEHWQUEUE *args,
                               uint64_t hhwcontext, uint64_t *out_hhwqueue);
   NTSTATUS (*destroy_hw_queue)(void *ctx, uint64_t hhwqueue);
   NTSTATUS (*submit_command_to_hw_queue)(
      void *ctx, D3DKMT_SUBMITCOMMANDTOHWQUEUE *args, uint64_t hhwqueue);

   /* ---- 打开时 GPU 侧的等与信号（UMC-KMOD-HWQ）排在组的硬件队列上，
    *      不排在上下文上。队列句柄按上面三项的约定提成 uint64_t：KMT 侧的
    *      D3DKMT_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE.hHwQueue 与
    *      D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE.BroadcastHwQueueArray 的元素
    *      是 32 位（d3dkmthk.h、5251-5267），回调侧的队列句柄是指针
    *      宽 HANDLE（d3dumddi.h）。
    *
    *      等：结构里的 hHwQueue 由传输按参数填。信号：结构里的
    *      BroadcastHwQueueCount 恒为 1、BroadcastHwQueueArray 指向调用方的
    *      一个元素，传输把第 0 项填成参数给的句柄（KMT 侧就是这一次赋值；
    *      回调侧的数组元素是指针宽 HANDLE，要另用一个数组再填）。
    *
    *      回调传输的这两项同样已接上（五项缺任一项时设备在建设备时定为
    *      未打开）。共享的栅栏代码见到 NULL 仍按"未打开"处理，在上下文上
    *      等与信号，调用与改动前相同。放在表尾，理由同上 ---- */
   NTSTATUS (*submit_wait_for_sync_objects_to_hw_queue)(
      void *ctx, D3DKMT_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE *args,
      uint64_t hhwqueue);
   NTSTATUS (*submit_signal_sync_objects_to_hw_queue)(
      void *ctx, D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE *args,
      uint64_t hhwqueue);

   /* ---- 进程级 GPU VA 记账的键（UMC-KMOD-DEV）。设备的 LUID 非 0 时用 LUID；
    *      LUID 为 0（回调传输的运行时设备没有 LUID）时改用运行时适配器句柄，
    *      避免同进程里两个运行时适配器上的设备并进同一份地址池。KMT 传输不设
    *      这一项：它的 LUID 恒非 0。返回 0 表示没有可用的键，此时同键的设备
    *      共用一份记账（限制见 device-memory/README.md）。 ---- */
   uint64_t (*va_share_key)(void *ctx);

   /* ---- 页表更新（平铺资源的 GPU 地址更新）。
    *      两路都接：KMT 传输把参数组成 D3DKMT_UPDATEGPUVIRTUALADDRESS 后直调
    *      D3DKMTUpdateGpuVirtualAddress；回调传输组成
    *      D3DDDICB_UPDATEGPUVIRTUALADDRESS（hContext 用组 id 换运行时的上下文
    *      HANDLE）后调 pfnUpdateGpuVirtualAddressCb；D3D12 的传输转发给回调
    *      传输的这一项；Linux 来宾的 dxcore 传输照 KMT 传输透传 libdxcore.so 的
    *      D3DKMTUpdateGpuVirtualAddress（缺这个导出时回 STATUS_NOT_SUPPORTED）。
    *      表项为 NULL 或调用失败时共享代码退回立即映射（提交并等 GPU 空闲、映射
    *      后等分页栅栏），不静默失败。放在表尾，理由同上 ---- */
   NTSTATUS (*update_gpu_virtual_address)(
      void *ctx, const struct pan_wddm_update_va_args *args);

   /* ---- 按全局句柄打开共享资源，以及按名字取 NT 句柄。三者用中立形状（见上面
    *      三个结构的注）KMT 传输换成 D3DKMT 结构后直通，回调传输三项恒 NULL。
    *      放在表尾，理由同上（已有初始化不用改）。 ---- */
   NTSTATUS (*query_resource_info)(
      void *ctx, struct pan_wddm_global_resource_info *args);
   NTSTATUS (*open_resource2)(void *ctx, struct pan_wddm_global_open_args *args);
   NTSTATUS (*open_nt_handle_from_name)(
      void *ctx, struct pan_wddm_open_nt_name_args *args);

   /* ---- 导出共享对象与键控互斥（中立形状见上面两个结构）。KMT 传输换成
    *      D3DKMTShareObjects / D3DKMT_ACQUIREKEYEDMUTEX2 /
    *      D3DKMT_RELEASEKEYEDMUTEX2 的结构直通；回调传输三项恒 NULL，调用方见
    *      NULL 就拒绝并写原因。放在表尾，理由同上（已有初始化不用改）。 ---- */
   NTSTATUS (*share_objects)(void *ctx,
                             struct pan_wddm_share_objects_args *args);
   NTSTATUS (*acquire_keyed_mutex2)(void *ctx,
                                    struct pan_wddm_keyed_mutex_args *args);
   NTSTATUS (*release_keyed_mutex2)(void *ctx,
                                    struct pan_wddm_keyed_mutex_args *args);

   /* ---- 按全局句柄打开键控互斥与它的同步对象（中立形状见
    *      pan_wddm_open_shared_sync_args）。全局句柄打开共享资源时
    *      D3DKMTOpenResource2 不交回这两个对象，两个全局句柄记在资源的运行时
    *      私有数据里（pan_wddm_rt_priv.h）。KMT 传输换成 D3DKMT_OPENKEYEDMUTEX2 与
    *      D3DKMT_OPENSYNCHRONIZATIONOBJECT 直通；回调传输两项恒 NULL，调用方见
    *      NULL 就不打开并写原因。放在表尾，理由同上 ---- */
   NTSTATUS (*open_keyed_mutex2)(void *ctx,
                                 struct pan_wddm_open_shared_sync_args *args);
   NTSTATUS (*open_synchronization_object)(
      void *ctx, struct pan_wddm_open_shared_sync_args *args);

   /* ---- 带标记的提交。入参与 submit_command 相同，另带一次
    *      提交的标记数据（见 pan_wddm_markers.h）。回调传输把它填进
    *      D3DDDICB_SUBMITCOMMAND 的标记尾部（MarkerLogType、RenderCBSequence、
    *      批量标记数组与历史缓冲句柄）后调 pfnSubmitCommandCb；D3D12 的传输
    *      转给回调传输的同一实现。KMT、dxcore 与离线三个传输没有这个入口
    *      （它们的提交结构里没有标记字段），不填本项（留空）调用方见空就
    *      丢弃标记、仍然走 submit_command。数组与结构由调用方持有，回调同步
    *      返回之前一直有效。放在表尾，理由同上 ---- */
   NTSTATUS (*submit_command_markers)(
      void *ctx, D3DKMT_SUBMITCOMMAND *args, uint64_t hcontext,
      const struct pan_wddm_submit_markers *markers);
};

/*
 * 两段式适配器枚举（pan_wddm_xport_enum.c），KMT 传输与 dxcore 传输的
 * enum_adapters 都调它，两个传输只负责取得函数指针。enum3 可为 NULL（导出
 * 不存在），enum2 不可为 NULL。xport 是写进失败日志的传输名（"kmt"、
 * "dxcore"）。先用 enum3（Filter 含计算专用与显示专用适配器），不存在、失败或
 * 没有适配器时改用 enum2。返回 0 表示成功，*out_adapters 归调用方 free()，
 * 各 hAdapter 由调用方关闭；返回 -1 表示枚举失败，出参为 NULL 与 0，失败原因
 * （传输名、导出名、段、NTSTATUS）已写进日志，同一原因只写第一次。
 * 函数指针的形参照 SDK 原型（d3dkmthk.h 的 D3DKMTEnumAdapters2 带 CONST）。
 */
#ifdef _WIN32
#define PAN_WDDM_XPORT_ENUM_CALL APIENTRY
#else
#define PAN_WDDM_XPORT_ENUM_CALL
#endif
typedef NTSTATUS (PAN_WDDM_XPORT_ENUM_CALL *pan_wddm_enum_adapters3_fn)(
   D3DKMT_ENUMADAPTERS3 *args);
typedef NTSTATUS (PAN_WDDM_XPORT_ENUM_CALL *pan_wddm_enum_adapters2_fn)(
   const D3DKMT_ENUMADAPTERS2 *args);
int pan_wddm_xport_enum_adapters(const char *xport,
                                 pan_wddm_enum_adapters3_fn enum3,
                                 pan_wddm_enum_adapters2_fn enum2,
                                 D3DKMT_ADAPTERINFO **out_adapters,
                                 ULONG *out_count);

/* KMT 传输（pan_wddm_xport_kmt.c）现有 D3DKMT 调用原样搬入，逐项透传 */
extern const struct pan_wddm_xport pan_wddm_xport_kmt;

/* Linux 来宾档的传输（pan_wddm_xport_dxcore.c）dlopen libdxcore.so，
 * 32 项经 dlsym 转发，实现在 pan_wddm_xport_dxcore.c；本头只声明。 */
extern const struct pan_wddm_xport pan_wddm_xport_dxcore;

/* 建拆设备走的缺省传输：Windows 档 = KMT 直调；Linux 来宾档 = libdxcore。
 * pan_wddm_kmod.c 的两个入口用它，不直接写传输实例名。 */
#ifdef _WIN32
#define PAN_WDDM_DEFAULT_XPORT (&pan_wddm_xport_kmt)
#else
#define PAN_WDDM_DEFAULT_XPORT (&pan_wddm_xport_dxcore)
#endif

/*
 * 回调传输（pan_wddm_xport_d3dddi.c）D3D UMD 用——能映射的
 * 入口经 D3DDDI_DEVICECALLBACKS / D3DDDI_ADAPTERCALLBACKS 实现，返回的
 * HRESULT 集中折算成 NTSTATUS（E_PENDING → STATUS_PENDING 等）
 * 建拆 5 入口置 NULL（运行时代办）。xctx = 该文件私有的
 * {hRTAdapter, hRTDevice, 回调表, 32 位组句柄 ↔ 运行时 HANDLE 映射}，只经
 * pan_wddm_kmod_dev_create_from_rt()（pan_wddm_kmod.h）创建；dev 销毁后由
 * 调用方用 ctx_free 释放（wddm_dev_destroy 不动 xctx——KMT 传输的恒 NULL）
 */
extern const struct pan_wddm_xport pan_wddm_xport_d3dddi;
void pan_wddm_xport_d3dddi_ctx_free(void *xctx);

/* 运行时适配器句柄（`hRTAdapter`）作为进程级 GPU VA 记账的键：设备 LUID 为 0
 * （回调传输）时用它。xctx 为 NULL 回 0。 */
uint64_t pan_wddm_xport_d3dddi_rt_adapter_key(void *xctx);

/* GPU VA 预留：调运行时设备回调表的 pfnReserveGpuVirtualAddressCb，首参是运行时
 * 设备句柄，结构直传。D3D12 传输的表项经这里调用；回调传输自己的表项
 * （D3D10/11 平铺资源的身份分配用）指向同一个实现。
 * 结构里的 hAdapter 填 0：按网页的约定，运行时会把它换成内核的 D3DKMT_HANDLE，
 * 第一次调用时把取值写进日志。回调为 NULL 时写一行原因并返回
 * PAN_WDDM_NT_ENTRY_ABSENT，建 VM 的调用方按"传输没有预留入口"处理（不预留、
 * 不进 [1 GiB, 4 GiB) 的退路、不使建 VM 失败）平铺资源的身份分配按失败拒绝。 */
NTSTATUS pan_wddm_xport_d3dddi_reserve_gpu_virtual_address(
   void *xctx, D3DDDI_RESERVEGPUVIRTUALADDRESS *args);

/*
 * 建回调传输的上下文与建设备分两段，供 D3D12 的回调传输
 * （pan_wddm_xport_d3d12.c）复用。它出一张自己的函数表，十项之外的入口转发给
 * 本传输，因此要另建一个本传输的上下文；建完设备之后与硬件队列有关的处置也要
 * 与这里一致。两段不改本传输的行为：pan_wddm_kmod_dev_create_from_rt() 仍按既有
 * 次序调它们。
 */

/* 建本传输的上下文，不建设备、不登记呈现表。前置条件：调用方已按 19 项必备
 * 回调（见 pan_wddm_xport_d3dddi.c 的 rt_callbacks_ok）查过、非 NULL。失败返回
 * NULL 并写一行原因 */
void *pan_wddm_xport_d3dddi_ctx_create(void *h_rt_adapter, void *h_rt_device,
                                       const void *kt_callbacks,
                                       const void *adapter_callbacks);

/* 建完设备之后按硬件队列的回调齐全与否处置：缺项时写一行说明缺的是哪几项，并把
 * 设备定为未打开（pan_wddm_kmod_dev_set_hw_sch_disabled） */
void pan_wddm_xport_d3dddi_dev_check_hwq(struct pan_kmod_dev *dev,
                                         const void *kt_callbacks);

/*
 * D3D12 的回调传输（pan_wddm_xport_d3d12.c，模块文档
 * rk3588gpu-win/docs/d3d12/backend/transport/）D3D12 运行时给出核心层与设备两套回调表。
 * 每个入口走哪张表按对象归属固定：建拆上下文、建硬件队列（0050 版起）、建拆分配
 * 走核心层回调，其余入口（分页队列、驻留、让出、收回、拆硬件队列与经硬件队列
 * 提交、同步对象、映射、Escape 与提交）调上面这张回调传输的表。没有开关。0003 版
 * 核心层回调表没有建分配与拆分配，在该版本上拒绝建设备。
 * xctx = 该文件私有的 {回调传输的上下文, 核心层回调, 协商版本, 区段与上下文记录}，只经
 * pan_wddm_kmod_dev_create_from_d3d12()（pan_wddm_kmod.h）创建；dev 销毁之后由
 * 调用方用 pan_wddm_xport_d3d12_ctx_free 释放。
 */
extern const struct pan_wddm_xport pan_wddm_xport_d3d12;
void pan_wddm_xport_d3d12_ctx_free(void *xctx);

/* 本传输的运行时适配器句柄，作为进程级 GPU VA 记账的键（见
 * pan_wddm_xport_d3dddi_rt_adapter_key）。xctx 为 NULL 回 0。 */
uint64_t pan_wddm_xport_d3d12_rt_adapter_key(void *xctx);

/*
 * 32 位组 id → 运行时上下文 HANDLE（指针宽，不截断）。D3D12 的建拆上下文走核心层
 * 回调，但交回的运行时上下文登记进内嵌回调传输的同一张组句柄表，因此这里取的就是
 * pan_wddm_xport_d3dddi_ctx_lookup 的那张表。未登记、已注销、xctx 为 NULL 回 NULL。
 * kmod 的 pan_wddm_kmod_group_runtime_handle 对 D3D12 传输取它（回调传输取它自己那
 * 一份），两者是两条回调路线各自的入口、同一套登记。
 */
void *pan_wddm_xport_d3d12_ctx_lookup(void *xctx, uint32_t hcontext);

/*
 * 按队列登记运行时命令队列句柄（D3D12DDI_HRTCOMMANDQUEUE，单成员结构，按 HANDLE
 * 传）。D3D12 运行时只认经 pfnCreateContextVirtualCb(hRTCommandQueue, …) 建的上下文
 * 属于哪个队列，因此建队列的一方在建设之前调 begin 登记该队列的句柄，建完调 end。
 *
 * begin 取传输的区段锁，记下句柄与调用线程；end 清掉并放锁。同一时间只有一个
 * 区段，建队列因此串行。只有登记线程在区段内建上下文能拿到句柄；区段外或别的
 * 线程建上下文、区段登记的句柄为 NULL 时，建上下文返回 STATUS_INVALID_PARAMETER
 * 并写一行原因，不调运行时。每个建成的上下文按组 id 记下建成时用的句柄，建硬件
 * 队列与拆上下文都用记下的那个，因此拆队列不必再开区段，也不取区段锁。
 *
 * 区段不可嵌套：同一线程在区段内再次 begin 只累加深度并写一行原因，区段并入外层，
 * 配平的 end 次数到 0 才放锁。不是登记线程调 end 时写一行原因后忽略，不放锁。
 *
 * 锁次序：调用方在区段内可以再取自己的锁（D3D12 队列建拆锁在区段锁之后取）
 * 拆队列的一方不取区段锁。
 *
 * xctx 为 NULL 时两个函数什么都不做。
 */
void pan_wddm_xport_d3d12_queue_begin(void *xctx, void *h_rt_command_queue);
void pan_wddm_xport_d3d12_queue_end(void *xctx);

/*
 * D3D 前端的呈现按运行时上下文 HANDLE 取该组的硬件队列。
 * h_rt_context 是 pfnCreateContextVirtualCb 交出的运行时上下文句柄（前端经
 * panfrost_wddm_context_runtime_hcontext 取得）。
 *
 * pan_wddm_xport_d3dddi_group_hw_queue 只取队列句柄，给 2.5.2 的呈现回调（它不带
 * 进度值、由系统推进栅栏）。
 *
 * pan_wddm_xport_d3dddi_group_hw_queue_present 给 2.4.2 的呈现回调：按提交的取号
 * 规则取一个进度值，连同队列句柄交给 present，present 返回 0（系统接受）之后才
 * 把进度值存回该队列的计数器，拒绝时计数器不变。取号、present 与存回在设备
 * hwq_lock 的同一个临界区里，与提交按进度值排序。present 的类型与
 * pan_wddm_kmod.h 的 pan_wddm_hwq_present_fn 相同，约束见那里。
 *
 * 没有（未打开、组已拆、不是回调传输、句柄未登记）时两者都返回 false，前者不动
 * 出参，后者不调 present。
 */
bool pan_wddm_xport_d3dddi_group_hw_queue(void *h_rt_context,
                                          uint64_t *out_hwqueue);
bool pan_wddm_xport_d3dddi_group_hw_queue_present(
   void *h_rt_context,
   int32_t (*present)(void *arg, uint64_t hhwqueue, uint64_t progress),
   void *arg);

/* 设备拆除时从呈现的登记表里摘掉这个传输上下文（清除组记录对应的设备指针）。
 * 必须在设备内存释放之前调用；xctx 为 NULL 时什么都不做。 */
void pan_wddm_xport_d3dddi_dev_destroyed(void *xctx);

/* rk3588gpu-win：32 位组 id → 运行时上下文 HANDLE（pfnCreateContextVirtualCb 的
 * 出参；原值，不截断）。未登记 / 已注销 / xctx 为 NULL 回 NULL。pfnPresentCb
 * hContext 要它（前端经 pan_wddm_kmod_group_runtime_handle 取） */
void *pan_wddm_xport_d3dddi_ctx_lookup(void *xctx, uint32_t hcontext);

/*
 * 组句柄映射的登记与注销（实现在 pan_wddm_xport_d3dddi.c，与该文件的
 * rt_ctx_insert、rt_ctx_remove 是同一张表）。D3D12 的回调传输用核心层回调建拆
 * 上下文，出参是运行时的上下文句柄：建好后用登记换得 32 位组 id，拆之前用注销
 * 摘掉。登记返回组 id，0 表示表满或参数无效；注销对未登记的 id 不做任何事。
 */
uint32_t pan_wddm_xport_d3dddi_ctx_insert(void *xctx, void *h_rt_context);
void pan_wddm_xport_d3dddi_ctx_remove(void *xctx, uint32_t hcontext);

/*
 * 以 xport + 上下文建设备的内部入口（回调传输用它；Windows 档 KMT
 * 传输与 Linux 来宾档 dxcore 传输都接它）分配 dev、记 xport/xctx，做 Escape
 * 0xC00 DEV_QUERY × 4 填 props。
 * kmt_hadapter/kmt_hdevice 只是 KMT 传输已打开的句柄（回调传输传 0，它的
 * 运行时句柄在 xctx 里）。失败返回 NULL。
 */
struct pan_kmod_dev *
pan_wddm_kmod_dev_create_with_xport(const struct pan_wddm_xport *xport, void *xctx,
                                    uint32_t kmt_hadapter, uint32_t kmt_hdevice,
                                    uint64_t luid, uint32_t flags,
                                    const struct pan_kmod_allocator *allocator);

/*
 * 以给定传输枚举、识别适配器的内部入口：pan_wddm_kmod_enumerate_adapters 与
 * pan_wddm_kmod_find_display_adapter 是它们传缺省传输（PAN_WDDM_DEFAULT_XPORT）
 * 包装，行为与返回值见 pan_wddm_kmod.h 的两个公开入口。单测用假传输调它们，
 * 核对选中项、返回码与句柄的关闭次数。传输只用到 enum_adapters、
 * open_adapter_from_luid、close_adapter 与 query_adapter_info 四项。cb 与
 * pan_wddm_kmod.h 的 pan_wddm_kmod_enum_cb 同型（本头不含 pan_wddm_kmod.h）。
 */
int
pan_wddm_kmod_enumerate_adapters_with_xport(const struct pan_wddm_xport *xport,
                                            int (*cb)(uint64_t luid, void *priv),
                                            void *priv);
int
pan_wddm_kmod_find_display_adapter_with_xport(const struct pan_wddm_xport *xport,
                                              uint64_t *luid,
                                              unsigned *num_sources);

/* 一次本地显存预算采样：按 LUID 打开、查询、关闭，每秒最多一次。公开传输参数供
 * 单测从真实采样路径截获查询实参；生产调用仍使用 PAN_WDDM_DEFAULT_XPORT。 */
void
pan_wddm_kmod_resid_budget_sample_with_xport(
   struct pan_kmod_dev *dev, const struct pan_wddm_xport *xport, uint64_t now_ms);

/* 回调传输在建设备时发现运行时的硬件队列回调缺项，把设备定为硬件调度未打开：
 * 缺项时按未打开处理，经上下文提交。只作用于状态为"未确定"的设备。 */
void pan_wddm_kmod_dev_set_hw_sch_disabled(struct pan_kmod_dev *dev);

/*
 * rk3588gpu-win：共享资源按 NT 句柄打开并导入为不拥有的 BO（实现在
 * pan_wddm_kmod.c）。
 *
 * 用途：Vulkan 驱动把一张 D3D11 共享纹理（MISC_SHARED_NTHANDLE）导入成
 * 一块 BO，要同时知道它的线性布局。D3DKMT 层没有"只问大小"的入口，所以
 * 打开动作在这里做完：Query → Open → 核对两级私有数据 → 按分配句柄导入。
 *
 * 返回的 BO 不拥有底层分配：最后一次 pan_kmod_bo_put 关本进程打开得到的
 * 资源句柄，连同这次打开另外拿到的键控互斥与同步对象句柄（带键控互斥的
 * 资源才有，两个句柄按进程各算各的，关资源不代关）D3D 侧的分配归创建方。
 * 同一进程里已导入过同一分配时，本次打开多余的三个句柄在导入后立即关掉，
 * 复用已有 BO。CPU 映射照旧懒走 Lock2，GPU 地址由调用方自己映射。
 *
 * nt_handle      = 对方进程给过来的 NT 句柄（本进程已 DuplicateHandle 或继承）
 * expected_size  = 调用方以为的字节数；0 = 以私有数据里的尺寸为准（RKG_
 *                  ALLOC_PRIV2.Size）。非 0 且与私有数据不符时拒绝
 * out_surf       = 可选（NULL 可以不给）核对过的表面描述，含导入的行距
 *
 * 失败返回 NULL，并写一行原因：句柄、哪一次调用、返回码，或核对不过的字段
 * 与其实际值。两种情况不返回：dev 不是 wddm 后端、nt_handle 为空——都只写
 * 日志。
 *
 * 为什么声明在本文件、不在 pan_wddm_kmod.h：本头已有
 * pan_wddm_kmod_dev_create_with_xport 这类 kmod 级入口，打开入口也放同一处；
 * panvk 只包含本头，而 pan_wddm_kmod.h 的接口约定是不引 Windows 头（名字要用
 * UTF-16 的指针，按本头的平台中立写法在这里放得下）。
 *
 * 未上板：[推断] D3DKMTOpenResourceFromNtHandle 会回填资源级私有数据
 * （pResourcePrivateDriverData）。开发板一旦不回填，本函数按"核对不过"拒绝，
 * 日志里的字段名足以区分。
 */
struct pan_wddm_shared_surf {
   uint32_t width;        /* 像素 */
   uint32_t height;       /* 像素 */
   uint32_t pitch;        /* 字节，256 B 对齐（RKG_SURF_PRIV.Pitch） */
   uint32_t format;       /* DXGI_FORMAT 原值 */
   uint32_t bind_flags;   /* D3D10_DDI_BIND_* 原值 */
   uint32_t misc_flags;   /* D3D10_DDI_RESOURCE_MISC_* 原值 */
   uint64_t size;         /* 分配字节数（RKG_ALLOC_PRIV2.Size） */
   uint64_t modifier;     /* DRM_FORMAT_MOD_LINEAR = 0 */
};

struct pan_kmod_bo *
pan_wddm_kmod_bo_import_shared_nt_handle(struct pan_kmod_dev *dev,
                                         void *nt_handle, uint64_t expected_size,
                                         struct pan_wddm_shared_surf *out_surf);

/*
 * 按全局共享句柄打开 D3D 用户态驱动建的共享资源。D3D10 的
 * D3D10_RESOURCE_MISC_SHARED 与 D3D9Ex 的 pSharedHandle 给出的都是 32 位的旧式
 * 全局句柄（D3D10 没有 NT 句柄标志）先 D3DKMTQueryResourceInfo 问长度，再
 * D3DKMTOpenResource2 打开，核对两级私有数据后导入成不拥有底层分配的 BO，交回
 * 表面描述与 NT 句柄入口同形。
 *
 * 句柄不是进程句柄，任何路径都不 CloseHandle；调用方把 D3D10、D3D9Ex 接口给出
 * HANDLE 截成 32 位，高 32 位不为 0 的由调用方拒绝。打开没有键控互斥与同步
 * 对象的出参；带键控互斥的资源按运行时私有数据里的两个全局句柄另外打开，记在
 * BO 上、释放时关掉，不带的两项为 0。拒绝与失败写句柄、调用名、NTSTATUS 与字段
 * 取值。
 */
struct pan_kmod_bo *
pan_wddm_kmod_bo_import_shared_global_handle(struct pan_kmod_dev *dev,
                                             uint32_t global_handle,
                                             struct pan_wddm_shared_surf *out_surf);

/*
 * 共享资源的三种打开来源（NT 句柄、全局句柄、按名字）与扩充后的
 * 打开入口（实现在 pan_wddm_kmod.c）。
 *
 * 与上面的 NT 句柄入口是同一套步骤：Query 问长度 → Open 拿本进程的三个句柄 →
 * 核对两级私有数据 → 导入为打开档 BO。差别：
 *   - 全局句柄走 D3DKMTQueryResourceInfo + D3DKMTOpenResource2。该打开没有键控
 *     互斥的两个出参（D3DKMT_OPENRESOURCE 结构里没有这两个字段）资源的运行时
 *     私有数据标了键控互斥时，按其中的两个全局句柄调 D3DKMTOpenKeyedMutex2 与
 *     D3DKMTOpenSynchronizationObject，打开得到的句柄与 NT 路径一样交回
 *     （pan_wddm_rt_priv.h）打开失败时整个导入失败。
 *   - 按名字时先用 D3DKMTOpenNtHandleFromName 取本进程的 NT 句柄，再走 NT 路径；
 *     该 NT 句柄在函数返回前关掉（成功与失败都关），不留在 BO 上。
 *   - 私有数据的核对分三档：NT_IMPORT（只收线性、单 mip、单层，D3D11 建的共享
 *     纹理与交换链图像的路）、D3D_OPEN（D3D 用户态驱动打开，多 mip、多层放行）、
 *     VK_IMPORT（Vulkan 按任意句柄导入：资源级私有数据里有合格描述块（长度不小于
 *     56 + sizeof(struct pan_wddm_shared_desc) 且 pan_wddm_shared_desc_check 通过）
 *     时头部字段一个都不核、只核分配级，布局交给调用方按描述块判；头部 56 字节
 *     全 0 时同样只核分配级；头部有效而没有合格描述块时核行距非 0 且 256 字节
 *     对齐、单采样、Modifier == 0，多级 mip 与多层放行；头部非 0 又无效时拒绝）。
 *
 * out 交回资源级私有数据全文（含头部与描述块，上限 PAN_WDDM_SHARED_PRIV_MAX）、
 * 分配级私有数据副本与这次打开拿到的键控互斥与同步对象句柄；out 可以为 NULL，
 * 那时只交回 BO。资源级私有数据不是可信输入：每一处拒绝都写对象、字段与取值。
 */
enum pan_wddm_shared_priv_mode {
   WDDM_SHARED_PRIV_NT_IMPORT = 0,  /* Vulkan、OpenCL 按 NT 句柄导入 */
   WDDM_SHARED_PRIV_D3D_OPEN,       /* D3D 用户态驱动打开共享资源 */
   WDDM_SHARED_PRIV_VK_IMPORT,      /* Vulkan 按任意句柄导入（接受全 0 的头部，或有效头部加合格描述块） */
};

/* 两级私有数据与资源级私有数据长度的上限。只用来挡明显不对的输入
 * （RKG_SURF_PRIV 56 B、另接 144 B 描述块，D3D11 建的只有头部），不按它推布局。 */
#define PAN_WDDM_SHARED_PRIV_MAX 4096u

/* 分配级私有数据（RKG_ALLOC_PRIV2）的字节数，与主仓库契约头的
 * sizeof(RKG_ALLOC_PRIV2) 相同（driver/rk3588gpu_wddm.h 有编译期断言）。 */
#define PAN_WDDM_SHARED_ALLOC_PRIV_BYTES 48u

enum pan_wddm_shared_src_type {
   PAN_WDDM_SHARED_SRC_NT_HANDLE = 0,  /* 本进程已有的 NT 句柄（DuplicateHandle 或继承） */
   PAN_WDDM_SHARED_SRC_GLOBAL_HANDLE,  /* 全局共享句柄（IDXGIResource::GetSharedHandle） */
   PAN_WDDM_SHARED_SRC_NAME,           /* 共享对象名（UTF-16） */
};

/* 一次打开的来源。三个类型互斥，按 type 只读对应的一项。 */
struct pan_wddm_shared_src {
   enum pan_wddm_shared_src_type type;
   void *nt_handle;             /* PAN_WDDM_SHARED_SRC_NT_HANDLE */
   uint32_t global_handle;      /* PAN_WDDM_SHARED_SRC_GLOBAL_HANDLE */
   const uint16_t *name;        /* PAN_WDDM_SHARED_SRC_NAME：UTF-16（Windows 的 wchar_t） */
};

/* 一次打开交回的内容。资源级私有数据按长度复制一份，调用方按不可信输入自己核
 * 描述块；head_valid 为假表示头部 56 字节全 0（此时 surf 只有 size 有效）。 */
struct pan_wddm_shared_import {
   struct pan_kmod_bo *bo;        /* 与返回值同一块 BO */
   struct pan_wddm_shared_surf surf;
   bool head_valid;               /* 资源级前 56 字节是有效的 RKG_SURF_PRIV */
   uint32_t res_priv_size;
   uint8_t res_priv[PAN_WDDM_SHARED_PRIV_MAX];
   uint32_t alloc_priv_size;
   uint8_t alloc_priv[PAN_WDDM_SHARED_ALLOC_PRIV_BYTES];
   uint32_t h_keyed_mutex;        /* 键控互斥句柄，0 = 资源不带；归这块 BO */
   uint32_t h_sync_object;        /* 同步对象句柄，0 = 资源不带；归这块 BO */
};

struct pan_kmod_bo *
pan_wddm_kmod_bo_import_shared(struct pan_kmod_dev *dev,
                               const struct pan_wddm_shared_src *src,
                               uint64_t expected_size,
                               enum pan_wddm_shared_priv_mode mode,
                               struct pan_wddm_shared_import *out);

/* 显式关掉按导入资源拿到的键控互斥与同步对象两个句柄，之后最后一次放 BO 不再
 * 关它们。用于调用方在 BO 仍被引用时就要放掉互斥的场景；参数不合法、不是 wddm
 * 后端的 BO、两个句柄都是 0 时什么都不做（前两种写一行原因）。调用方持有 BO 的
 * 引用，与最后一次放不会并发。 */
void
pan_wddm_kmod_bo_close_keyed_mutex(struct pan_kmod_dev *dev, struct pan_kmod_bo *bo);

/* 按全局句柄导入的资源带键控互斥、而导入时没有打开它的原因
 * （pan_wddm_keyed_mutex_status.h 的 enum pan_wddm_keyed_mutex_skip，按 uint32_t
 * 交回）。打开了键控互斥、资源不带、按 NT 句柄导入与非 wddm 后端的 BO 都回
 * PAN_WDDM_KM_SKIP_NONE。带键控互斥的提交被拒时，拒绝行按它写准确的原因。 */
uint32_t
pan_wddm_kmod_bo_keyed_mutex_skip(struct pan_kmod_dev *dev,
                                  const struct pan_kmod_bo *bo);

/*
 * 可共享分配与导出的原语（实现在 pan_wddm_kmod.c）。声明放在本头而不是
 * pan_wddm_kmod.h，理由同上面的导入入口：PanVK 的 panvk_device_memory.c 只包含
 * 本头，名字按 UTF-16 的 uint16_t 指针传，本头的平台中立写法放得下。
 *
 * 为什么这一步单独成入口：D3DKMT 层没有"建一个能被别人按 NT 句柄打开的资源"的
 * 单独动作，建分配时就要带 CreateResource | CreateShared（要出 NT 句柄时另加
 * NtSecuritySharing）并交出资源级私有数据；导出时 D3DKMTShareObjects 要资源句柄
 * 与必填的 OBJECT_ATTRIBUTES。两者都留在 kmod，PanVK 只给字节与名字。
 */

/* 建一块可共享的分配。D3DKMT_CREATEALLOCATION 带 CreateResource | CreateShared，
 * nt 为真时另置 NtSecuritySharing（只能出 NT 句柄），为假时取出内核回的全局句柄。
 * res_priv 是资源级私有数据（RKG_SURF_PRIV 头部，通常另接描述块），原样交给
 * 内核；长度必须在 sizeof(RKG_SURF_PRIV)..PAN_WDDM_SHARED_PRIV_MAX 之间。分配级
 * 私有数据、BO 标志与大小和不共享的建法相同。res_priv 在头部之后带合格的描述块
 * 时，另按描述块写 0x118 字节的运行时私有数据（pan_wddm_rt_priv.h），D3D12 的
 * OpenSharedHandle 据此把分配打开成堆或资源；描述块不带资源（大于单个缓冲上限）
 * 时不写并写一行原因，这种分配 D3D12 打不开。系统 D3D12 运行时的版本不在运行时
 * 私有数据的版本表内（或读不到）时同样不写、写一行原因，分配照建。
 *
 * 返回的 BO 归本进程所有：最后一次 pan_kmod_bo_put 按资源销毁（DestroyAllocation2
 * 带 hResource），内核一并回收它的分配与 GPU 地址。out_global_share 可为 NULL；
 * nt 为真时置 0（NT 共享不回全局句柄）。
 *
 * 失败返回 NULL 并写一行原因（大小、私有数据指针与长度、或内核返回码）。
 */
struct pan_kmod_bo *
pan_wddm_kmod_bo_alloc_shared(struct pan_kmod_dev *dev, uint64_t size,
                              uint32_t flags, bool nt, const void *res_priv,
                              uint32_t res_priv_size, uint32_t *out_global_share);

/* 把按 NT 共享建的分配共享成一个 NT 句柄（D3DKMTShareObjects，一个对象）。
 * security_attributes 是 SECURITY_ATTRIBUTES*（可为 NULL），name 是 UTF-16 对象
 * 名（可为 NULL，NULL = 匿名），access 为 Win32 访问位，0 时取 GENERIC_ALL。
 * 成功返回 0，*out_nt_handle 是本进程新得到的 NT 句柄，归调用方（应用自己关；
 * 引用同一底层资源，不转移所有权）。失败返回 -1 并写一行原因：分配句柄、建时
 * 共享方式、名字与返回码。BO 不是按 CreateShared | NtSecuritySharing 建的时
 * 拒收（全局句柄的分配导不出 NT 句柄，反向也一样）。
 */
int
pan_wddm_kmod_bo_share_nt(struct pan_kmod_dev *dev, struct pan_kmod_bo *bo,
                          const void *security_attributes, const uint16_t *name,
                          uint32_t access, void **out_nt_handle);

/* 取得键控互斥：h_keyed_mutex 是打开共享资源时内核交回的句柄，key 是应用给的
 * 键，timeout_ms 是应用给的最长等待（UINT32_MAX = 无限）。成功返回 0 并把
 * 内核回的 GPU 同步对象当前值写进 *out_fence；内核回遗弃一段的状态 0x80～0xBF
 * （前一个持有方没有释放就退出）时不算取得，不写 *out_fence，返回 -EOWNERDEAD，
 * 第一次写一行原因（句柄、键、状态、内核交回的值），调用方不得为它等待、发信号
 * 或释放；超时返回 -ETIMEDOUT；设备移除返回 -ENODEV；其余失败返回 -1 并写一行
 * 原因（句柄、键、返回码）。状态的归类见 pan_wddm_keyed_mutex_status.h。 */
int
pan_wddm_kmod_keyed_mutex_acquire(struct pan_kmod_dev *dev,
                                  uint32_t h_keyed_mutex, uint64_t key,
                                  uint32_t timeout_ms, uint64_t *out_fence);

/* 释放键控互斥到 key，并把 GPU 同步对象抬到 fence（取得时拿到的值加一）。成功
 * 返回 0；内核回遗弃一段的状态 0x80～0xBF（开发板实测：持有方遗弃过的互斥回
 * STATUS_ABANDONED）时同样已释放，返回该状态原值（正数），由调用方写警告；设备
 * 移除返回 -ENODEV；其余状态（失败类，以及 STATUS_TIMEOUT、STATUS_PENDING 等
 * 其余成功类非 0 状态）返回 -1 并写一行原因（句柄、键、值、返回码），此时本进程
 * 仍持有。状态的归类见 pan_wddm_keyed_mutex_status.h。 */
int
pan_wddm_kmod_keyed_mutex_release(struct pan_kmod_dev *dev,
                                  uint32_t h_keyed_mutex, uint64_t key,
                                  uint64_t fence);

/* 单测用：系统 D3D12 运行时不在运行时私有数据的版本表内的累计次数。export_skips
 * 是导出时不写运行时私有数据的次数，keyed_skips 是按全局句柄导入时不按运行时私有
 * 数据打开键控互斥的次数。两项都是每次都计、只有第一次写原因行。驱动代码不调用。 */
void
pan_wddm_kmod_rt_version_skips_for_test(unsigned *export_skips,
                                        unsigned *keyed_skips);

#endif /* PAN_WDDM */
