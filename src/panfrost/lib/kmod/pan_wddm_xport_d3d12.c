/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：D12-PVK-XPORT、UMC-KMOD-SUB

/*
 * D3D12 的回调传输（模块文档 rk3588gpu-win/docs/d3d12/backend/transport/）。
 *
 * D3D12 运行时给驱动两套回调。设备回调表 D3DDDI_DEVICECALLBACKS 与 D3D10/11
 * 相同，由 pan_wddm_xport_d3dddi.c 实现；核心层回调表
 * D3D12DDI_CORELAYER_DEVICECALLBACKS_XXXX 只有 D3D12 有，按 CreateDevice 的
 * 协商版本取四个结构之一，四个结构前缀相同、只在尾部追加成员
 * [SDK: um/d3d12umddi.h、4874-4905、7178-7218、8606-8647]。
 *
 * 每个入口走哪张表是固定的，按对象归属定，没有开关：
 *
 *   | 入口                         | 表                         | 首参                  |
 *   |------------------------------|----------------------------|-----------------------|
 *   | 建上下文、拆上下文           | 核心层                     | 运行时命令队列句柄    |
 *   | 建硬件队列                   | 核心层（0050 版起）        | 运行时命令队列句柄    |
 *   | 建分配、拆分配               | 核心层（0022 版起）        | 运行时设备句柄        |
 *   | 其余入口                     | 设备回调表（回调传输转发） | 运行时设备句柄        |
 *
 * 依据是微软 D3D12 计算示例的分工：绑定运行时命令队列的对象经核心层回调建，首参是
 * 运行时命令队列句柄 [参考: ext-src/graphics-driver-samples/compute-only-sample/
 * cosumd12/CosUmd12CommandQueueGpuVa.cpp]；驱动自有的分页队列与这个分页队列上
 * 驻留经设备回调表 [参考: 同目录 CosUmd12Device.cpp、65，CosUmd12Heap.cpp]。
 * 核心层回调表中建拆上下文与建硬件队列的首参类型是 D3D12DDI_HRTCOMMANDQUEUE
 * [SDK: um/d3d12umddi.h、7172-7175]，运行时据此知道上下文与硬件队列属于
 * 哪条命令队列，Signal 与 Wait 才与这条队列上的提交同序。
 *
 * 各项的具体理由：
 * - 建分配、拆分配走核心层：D3D12 运行时给的设备回调表里这两项为 NULL（开发板
 *   实测，见 platform.md）。0003 版的核心层回调表没有这两项，因此拒绝在 0003 版上
 *   建设备，原因行写出版本与缺的两项。
 * - 分页队列、驻留、让出、收回走设备回调表：这几项的调用者都是 kmod 对驱动自有
 *   分配的处理，参数结构里带的是 kmod 经设备回调表建的内核分页队列
 *   （D3DDDI_MAKERESIDENT.hPagingQueue、D3DKMT_RECLAIMALLOCATIONS2.hPagingQueue），
 *   返回的分页点也属于这个分页队列。核心层的同名项按运行时分页队列
 *   （D3D12DDI_HRTPAGINGQUEUE）工作 [SDK: um/d3d12umddi.h]，返回的分页点
 *   与 kmod 等待的不是同一个栅栏。本运行时的 0062 表里核心层建拆分页队列两项还为
 *   NULL（开发板实测）。应用级的驻留、让出与收回由 D3D12 前端直接调核心层回调，
 *   不经过本传输。
 * - 拆硬件队列：经核心层 pfnCreateHwQueueCb 建出的队列不转给设备回调表——D3D12
 *   的硬件队列生命周期归运行时，核心层没有对应的拆回调；转给
 *   pfnDestroyHwQueueCb 只会拿到 E_INVALIDARG（0xC000000D）。这类拆请求直接返回
 *   成功，第一次写一行说明。只有 pfnCreateHwQueueCb 缺失时经设备回调表建出的旧式
 *   队列才真拆。经硬件队列提交、等待与信号仍走设备回调表：核心层回调表没有这几项。
 * - 建硬件队列：0050 版起核心层有 pfnCreateHwQueueCb；协商到 0003、0022 版，或表里
 *   这一项为 NULL 时，经设备回调表建，原因行写出版本与原因（每种原因写第一次）。
 *
 * 运行时命令队列句柄由区段给出。建队列的 PanVK 一侧与建上下文的 kmod 一侧隔着两层
 * 接口，都不带这个句柄，因此建队列的一方在建设之前调
 * pan_wddm_xport_d3d12_queue_begin 登记该队列的句柄，建完调 _queue_end：begin 取
 * 传输的区段锁并记下句柄与调用线程，end 清掉并放锁，同一时间只有一个区段。只有
 * 登记线程在区段内建的上下文能拿到句柄；区段外（或别的线程）建上下文时不调运行时，
 * 返回 STATUS_INVALID_PARAMETER 并写出设备、NodeOrdinal、EngineAffinity 与原因。
 * 每个建成的上下文按组 id 记下所用的句柄（与组句柄映射平行，记录表有自己的锁），
 * 建硬件队列与拆上下文都取记下的那个，因此拆队列时不必再开区段。建成与拆除各写
 * 一行 context <id> ... on runtime command queue <句柄>。
 *
 * 锁：区段锁 queue_lock 由 begin 取、end 放；记录表锁 ctx_cmdq_lock 只在读写区段
 * 状态与记录表时短暂持有，持有期间不调运行时。拆上下文与建硬件队列只取记录表锁，
 * 不取区段锁。
 *
 * 返回码折算（d12_hr_to_nt）E_PENDING、E_INVALIDARG、E_ACCESSDENIED 三项各有
 * 专门的 NTSTATUS；D3DDDIERR_OUTOFVIDEOMEMORY 折成 STATUS_GRAPHICS_NO_VIDEO_MEMORY，
 * E_OUTOFMEMORY 折成 STATUS_NO_MEMORY；D3DDDIERR_DEVICEREMOVED 与
 * DXGI_ERROR_DEVICE_REMOVED、_DEVICE_HUNG、_DEVICE_RESET、_DRIVER_INTERNAL_ERROR
 * 五个移除码都折成 STATUS_DEVICE_REMOVED；其余失败折成 STATUS_UNSUCCESSFUL。未映射
 * 码与四个 DXGI 移除码都经 d12_hr_code_once 写一行原始 HRESULT，每个码各写第一
 * 次：上板要看运行时实际回的是哪一个码。经设备回调表的入口按回调传输自己的折算
 * （rt_hr_to_nt），那张表对上面这些码折成同样的值，另把 E_FAIL 折成
 * STATUS_UNSUCCESSFUL、不写原始码。
 *
 * 不 include <d3d12umddi.h>：该 WDK 头只在 -D3d12 档进 INCLUDE，而本文件在主档
 * （Vulkan 驱动那一档）也编。回调表与参数结构按 WDK 26100.6584 的
 * um/d3d12umddi.h 与 um/d3dumddi.h 逐成员誊写，结构名加 D12_ 前缀：单测把本
 * 文件与 pan_wddm_xport_d3dddi.c 编进同一个编译单元，不加前缀会与那份誊写冲突。
 * 运行时按它自己的接口版本建表，因此按 WDDM2_5 与之后的结构誊写，只读协商版本
 * 有的成员。
 */

#ifdef _WIN32

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "util/u_atomic.h"

#include "pan_wddm_xport.h"
#include "pan_wddm_kmod.h"

/* ---- 核心层回调的参数结构（誊写自 WDK um/d3dumddi.h 与 um/d3d12umddi.h） ---- */

typedef struct D12_D3DDDICB_CREATECONTEXTVIRTUAL {    /* um/d3dumddi.h */
   UINT NodeOrdinal;
   UINT EngineAffinity;
   D3DDDI_CREATECONTEXTFLAGS Flags;
   VOID *pPrivateDriverData;
   UINT PrivateDriverDataSize;
   HANDLE hContext;               /* out：运行时上下文句柄（指针宽） */
} D12_D3DDDICB_CREATECONTEXTVIRTUAL;

typedef struct D12_D3DDDICB_DESTROYCONTEXT {          /* um/d3dumddi.h */
   HANDLE hContext;
} D12_D3DDDICB_DESTROYCONTEXT;

/* 建硬件队列的参数 [SDK: um/d3dumddi.h]。与回调传输那份誊写逐成员相同 */
typedef struct D12_D3DDDICB_CREATEHWQUEUE {
   HANDLE hHwContext;                                 /* 运行时上下文句柄 */
   D3DDDI_CREATEHWQUEUEFLAGS Flags;
   UINT PrivateDriverDataSize;
   VOID *pPrivateDriverData;
   HANDLE hHwQueue;                                   /* out */
   D3DKMT_HANDLE hHwQueueProgressFence;               /* out */
   VOID *HwQueueProgressFenceCPUVirtualAddress;       /* out */
   D3DGPU_VIRTUAL_ADDRESS HwQueueProgressFenceGPUVirtualAddress;  /* out */
} D12_D3DDDICB_CREATEHWQUEUE;

/* 头文件里的 Flags 是枚举 D3D12DDI_ALLOCATION_INFO_FLAGS_0022（4 字节，
 * PRIMARY=0x1、STEREO=0x2、OVERRIDE_PRIORITY=0x4）。同 D3DDDI_ALLOCATIONINFO2
 * 位域取同一组位值，因此按 UINT 誊写，两个结构逐字段对得上 */
typedef struct D12_D3D12DDI_ALLOCATION_INFO_0022 {    /* um/d3d12umddi.h */
   D3DKMT_HANDLE hAllocation;     /* out */
   CONST VOID *pSystemMem;
   VOID *pPrivateDriverData;
   UINT PrivateDriverDataSize;
   D3DDDI_VIDEO_PRESENT_SOURCE_ID VidPnSourceId;
   UINT Flags;
   D3DGPU_VIRTUAL_ADDRESS GpuVirtualAddress;   /* out */
   UINT Priority;
   ULONG_PTR Reserved[5];
} D12_D3D12DDI_ALLOCATION_INFO_0022;

typedef struct D12_D3D12DDICB_ALLOCATE_0022 {         /* um/d3d12umddi.h */
   CONST VOID *pPrivateDriverData;
   UINT PrivateDriverDataSize;
   HANDLE hResource;              /* 运行时资源句柄；本后端恒 NULL（设备分配） */
   D3DKMT_HANDLE hKMResource;
   UINT NumAllocations;
   D12_D3D12DDI_ALLOCATION_INFO_0022 *pAllocationInfo;   /* in/out：hAllocation 写回 */
} D12_D3D12DDICB_ALLOCATE_0022;

/* 拆分配的标志 D3D12DDI_DEALLOCATE_FLAGS_0022（um/d3d12umddi.h）。位值与
 * D3DDDICB_DESTROYALLOCATION2FLAGS 相同：ASSUME_NOT_IN_USE=0x1、
 * SYNCHRONOUS_DESTROY=0x2 */
typedef enum D12_D3D12DDI_DEALLOCATE_FLAGS_0022 {
   D12_DEALLOCATE_FLAGS_0022_NONE = 0x0,
   D12_DEALLOCATE_FLAGS_0022_ASSUME_NOT_IN_USE = 0x1,
   D12_DEALLOCATE_FLAGS_0022_SYNCHRONOUS_DESTROY = 0x2,
} D12_D3D12DDI_DEALLOCATE_FLAGS_0022;

typedef struct D12_D3D12DDICB_DEALLOCATE_0022 {       /* um/d3d12umddi.h */
   HANDLE hResource;
   UINT NumAllocations;
   CONST D3DKMT_HANDLE *HandleList;
   D12_D3D12DDI_DEALLOCATE_FLAGS_0022 Flags;
} D12_D3D12DDICB_DEALLOCATE_0022;

/* 分配数组的布局：调用方给的是 D3DDDI_ALLOCATIONINFO2 数组，核心层回调要
 * D3D12DDI_ALLOCATION_INFO_0022 数组。两份结构的字段次序与对齐相同，因此原数组
 * 按指针转交，不复制——回调把 hAllocation 与 GpuVirtualAddress 直接写回调用方的
 * 数组。任一处对不上时下面的断言让构建失败 */
static_assert(sizeof(D12_D3D12DDI_ALLOCATION_INFO_0022) ==
                 sizeof(D3DDDI_ALLOCATIONINFO2),
              "两种分配信息结构的长度不同");
static_assert(offsetof(D12_D3D12DDI_ALLOCATION_INFO_0022, GpuVirtualAddress) ==
                 offsetof(D3DDDI_ALLOCATIONINFO2, GpuVirtualAddress),
              "两种分配信息结构的 GpuVirtualAddress 偏移不同");
static_assert(offsetof(D12_D3D12DDI_ALLOCATION_INFO_0022, Priority) ==
                 offsetof(D3DDDI_ALLOCATIONINFO2, Priority),
              "两种分配信息结构的 Priority 偏移不同");
static_assert(offsetof(D12_D3D12DDI_ALLOCATION_INFO_0022, Reserved) ==
                 offsetof(D3DDDI_ALLOCATIONINFO2, Reserved),
              "两种分配信息结构的 Reserved 偏移不同");

/* ---- 核心层回调的签名（誊写自 d3d12umddi.h 的 PFND3D12DDI_*_CB）。首参在头文件
 *      里是单成员结构（成员 .handle），传参规则与指针相同，本文件按 HANDLE 传 ---- */
typedef HRESULT (APIENTRY CALLBACK *d12_pfn_create_context_virtual)(
   HANDLE h_rt_command_queue, D12_D3DDDICB_CREATECONTEXTVIRTUAL *);
typedef HRESULT (APIENTRY CALLBACK *d12_pfn_destroy_context)(
   HANDLE h_rt_command_queue, const D12_D3DDDICB_DESTROYCONTEXT *);
typedef HRESULT (APIENTRY CALLBACK *d12_pfn_allocate)(
   HANDLE h_rt_device, D12_D3D12DDICB_ALLOCATE_0022 *);
typedef HRESULT (APIENTRY CALLBACK *d12_pfn_deallocate)(
   HANDLE h_rt_device, const D12_D3D12DDICB_DEALLOCATE_0022 *);
typedef HRESULT (APIENTRY CALLBACK *d12_pfn_create_hw_queue)(
   HANDLE h_rt_command_queue, D12_D3DDDICB_CREATEHWQUEUE *);

/* 核心层回调表的前缀（誊写自上面四张表）。本传输不调的成员按 void * 占位，只保
 * 偏移。pfnAllocateCb 与 pfnDeallocateCb 是 0022 版起的成员，其后三项是 0050 版
 * 成员：低版本的结构到前面就结束，读它们会读到表外的内存，所以按版本读 */
typedef struct D12_CORELAYER_DEVICECALLBACKS_PREFIX {
   void *pfnSetErrorCb;
   void *pfnSetCommandListErrorCb;
   void *pfnSetCommandListDDITableCb;
   void *pfnCreateContextCb;
   d12_pfn_create_context_virtual pfnCreateContextVirtualCb;
   d12_pfn_destroy_context pfnDestroyContextCb;
   void *pfnCreatePagingQueueCb;
   void *pfnDestroyPagingQueueCb;
   void *pfnMakeResidentCb;
   void *pfnEvictCb;
   void *pfnReclaimAllocations2Cb;
   void *pfnOfferAllocationsCb;
   d12_pfn_allocate pfnAllocateCb;                  /* 0022 版起 */
   d12_pfn_deallocate pfnDeallocateCb;              /* 0022 版起 */
   void *pfnCreateSchedulingGroupContextCb;         /* 0050 版起 */
   void *pfnCreateSchedulingGroupContextVirtualCb;  /* 0050 版起 */
   d12_pfn_create_hw_queue pfnCreateHwQueueCb;      /* 0050 版起 */
} D12_CORELAYER_DEVICECALLBACKS_PREFIX;

/*
 * 传输上下文：回调传输的上下文（设备回调表一侧的入口传它）+ 协商到的核心层回调
 * + 区段与上下文记录。由 pan_wddm_kmod_dev_create_from_d3d12 建，设备拆掉之后由
 * pan_wddm_xport_d3d12_ctx_free 释放（拆的次序见 pan_wddm_kmod.h 的同名声明）。
 */

/* 上下文记录表的容量：与回调传输的组句柄映射（pan_wddm_xport_d3dddi.c 的
 * PAN_WDDM_RT_MAX_CONTEXTS）相同，组 id 就是这张表的下标加一 */
#define D12_MAX_CONTEXTS 64

struct pan_wddm_xport_d3d12 {
   void *rt;           /* pan_wddm_xport_d3dddi_ctx_create 建的上下文 */
   const void *kt;     /* 运行时设备回调表 */
   HANDLE h_rt_device; /* 建分配与拆分配的首参 */
   uint32_t core_version;   /* 协商到的核心层回调表版本 */

   simple_mtx_t queue_lock;      /* 区段锁：begin 取、end 放 */
   simple_mtx_t ctx_cmdq_lock;   /* 区段状态与上下文记录表的锁 */
   HANDLE section_cmdq;          /* 区段内登记的句柄 */
   DWORD section_thread;         /* 区段登记线程 */
   unsigned section_depth;       /* 区段重入深度，0 = 无区段 */
   HANDLE ctx_cmdq[D12_MAX_CONTEXTS];        /* 组 id - 1 → 建成时用的句柄 */
   bool ctx_cmdq_filled[D12_MAX_CONTEXTS];   /* 该组 id 有没有记录 */

   /* 核心层回调里本传输调用的项。前四项建设备时要求非 NULL；建硬件队列一项
    * 0050 版起才读，可以为 NULL（此时经设备回调表建） */
   d12_pfn_create_context_virtual pfnCreateContextVirtualCb;
   d12_pfn_destroy_context pfnDestroyContextCb;
   d12_pfn_allocate pfnAllocateCb;
   d12_pfn_deallocate pfnDeallocateCb;
   d12_pfn_create_hw_queue pfnCreateHwQueueCb;

   /* 经核心层 pfnCreateHwQueueCb 建成的硬件队列条数。拆请求凭它区分核心层建的
    * 队列与经设备回调表回落的旧式队列：前者的生命周期归运行时，拆入口不上报给
    * pfnDestroyHwQueueCb。每设备一份，不跨设备共用 */
   uint32_t hwq_core_create_calls;
   /* 因上一条而直接返回成功的拆请求条数；说明只写第一次 */
   uint32_t hwq_core_destroy_calls;
};

/* 设备回调表一侧的入口要的回调传输上下文 */
static void *
d12_rt(void *ctx)
{
   return ((struct pan_wddm_xport_d3d12 *)ctx)->rt;
}

static const char *
d12_version_name(uint32_t version)
{
   switch (version) {
   case PAN_WDDM_D3D12_CORE_CB_0003: return "0003";
   case PAN_WDDM_D3D12_CORE_CB_0022: return "0022";
   case PAN_WDDM_D3D12_CORE_CB_0050: return "0050";
   case PAN_WDDM_D3D12_CORE_CB_0062: return "0062";
   default: return "unknown";
   }
}

static bool
d12_version_known(uint32_t version)
{
   return version == PAN_WDDM_D3D12_CORE_CB_0003 ||
          version == PAN_WDDM_D3D12_CORE_CB_0022 ||
          version == PAN_WDDM_D3D12_CORE_CB_0050 ||
          version == PAN_WDDM_D3D12_CORE_CB_0062;
}

/* 该版本的核心层回调表有没有 pfnCreateHwQueueCb：0050 版起才有 */
static bool
d12_version_has_hw_queue(uint32_t version)
{
   return version == PAN_WDDM_D3D12_CORE_CB_0050 ||
          version == PAN_WDDM_D3D12_CORE_CB_0062;
}

/* 同一原因只写第一次全文，之后只计数：多建几次设备时日志不被同样的行占满。
 * 各入口可以在多个线程上同时被调用，计数用原子加 */
#define D12_LOG_SLOTS 16
static uint32_t d12_log_counts[D12_LOG_SLOTS];

/* 该原因第一次出现时返回真。slot 由调用方按固定的常量给出，同一处调用共用
 * 一个计数 */
static bool
d12_log_now(unsigned slot)
{
   if (slot >= D12_LOG_SLOTS)
      return false;
   return p_atomic_inc_return(&d12_log_counts[slot]) == 1;
}

/* 未映射的 HRESULT 按码值分别去重：同一个码写第一次，不同的码各写第一次。这些
 * 码由运行时决定，个数不定，因此不占用固定的槽位。查找与追加在一把锁内，几个线程
 * 同时遇到未映射的码时不会写过数组的末尾。记满 D12_LOG_HR_CODES 个码之后，新出现
 * 码每次都写：与 D3D12 日志模块登记表满后的取舍相同，多写几行比吞掉原因更可查 */
#define D12_LOG_HR_CODES 8
static simple_mtx_t d12_hr_codes_lock = SIMPLE_MTX_INITIALIZER;
static ULONG d12_hr_codes[D12_LOG_HR_CODES];
static unsigned d12_hr_code_count;

/* 这个码第一次出现、或表已记满时返回真 */
static bool
d12_hr_code_once(HRESULT hr)
{
   const ULONG code = (ULONG)(uintptr_t)hr;
   bool first = true;

   simple_mtx_lock(&d12_hr_codes_lock);
   for (unsigned i = 0; i < d12_hr_code_count; i++) {
      if (d12_hr_codes[i] == code) {
         first = false;
         break;
      }
   }
   if (first && d12_hr_code_count < D12_LOG_HR_CODES)
      d12_hr_codes[d12_hr_code_count++] = code;
   simple_mtx_unlock(&d12_hr_codes_lock);
   return first;
}

/* ---- 每一处拒绝与失败的原因用固定的槽位计数 ---- */
enum d12_log_slot {
   D12_LOG_CTX_TABLE_FULL = 0,
   D12_LOG_CTX_UNKNOWN,
   D12_LOG_CTX_NO_HANDLE,
   D12_LOG_CTX_NO_SECTION,
   D12_LOG_CTX_NO_RECORD,
   D12_LOG_ALLOCATE_INFO,
   D12_LOG_SECTION_NESTED,
   D12_LOG_SECTION_END_UNOWNED,
   D12_LOG_HWQ_DEVICE_TABLE,
   D12_LOG_HWQ_NO_CONTEXT,
   D12_LOG_HWQ_NO_HANDLE,
   D12_LOG_SLOT_COUNT,
};
static_assert(D12_LOG_SLOT_COUNT <= D12_LOG_SLOTS, "日志槽位不够");

/* 一项核心层回调缺失：present 为假时写一行原因（表名、版本、回调名），返回 1 供
 * 调用方累加缺失的项数。表名按版本写出的结构名与 d3d12umddi.h 一致 */
static unsigned
d12_core_missing(bool present, const char *name, uint32_t version)
{
   if (present)
      return 0;
   mesa_loge("pan_wddm_kmod_dev_create_from_d3d12: "
             "D3D12DDI_CORELAYER_DEVICECALLBACKS_%s (version 0x%04X) has NULL %s, "
             "cannot create the device", d12_version_name(version), version, name);
   return 1;
}

/* 按协商到的版本读核心层回调表，返回缺失的必备项数。必备的是建拆上下文与建拆
 * 分配四项；建硬件队列一项只在 0050 版起读，缺了不拒绝（经设备回调表建）。0003 版
 * 在调用方已经拒绝，走不到这里 */
static unsigned
d12_core_read(struct pan_wddm_xport_d3d12 *d12, const void *callbacks,
              uint32_t version)
{
   const D12_CORELAYER_DEVICECALLBACKS_PREFIX *cb = callbacks;
   unsigned missing = 0;

   d12->core_version = version;
   d12->pfnCreateContextVirtualCb = cb->pfnCreateContextVirtualCb;
   missing += d12_core_missing(d12->pfnCreateContextVirtualCb != NULL,
                               "pfnCreateContextVirtualCb", version);
   d12->pfnDestroyContextCb = cb->pfnDestroyContextCb;
   missing += d12_core_missing(d12->pfnDestroyContextCb != NULL,
                               "pfnDestroyContextCb", version);
   d12->pfnAllocateCb = cb->pfnAllocateCb;
   missing += d12_core_missing(d12->pfnAllocateCb != NULL, "pfnAllocateCb",
                               version);
   d12->pfnDeallocateCb = cb->pfnDeallocateCb;
   missing += d12_core_missing(d12->pfnDeallocateCb != NULL, "pfnDeallocateCb",
                               version);
   d12->pfnCreateHwQueueCb = d12_version_has_hw_queue(version)
                                ? cb->pfnCreateHwQueueCb
                                : NULL;
   return missing;
}

/* 返回码折算（回调回 HRESULT，消费文件按 NTSTATUS 分支）E_PENDING →
 * STATUS_PENDING；E_INVALIDARG → STATUS_INVALID_PARAMETER；E_ACCESSDENIED →
 * STATUS_ACCESS_DENIED；D3DDDIERR_OUTOFVIDEOMEMORY → STATUS_GRAPHICS_NO_VIDEO_MEMORY；
 * E_OUTOFMEMORY → STATUS_NO_MEMORY；D3DDDIERR_DEVICEREMOVED 与 DXGI 的四个移除码 →
 * STATUS_DEVICE_REMOVED；其余失败 → STATUS_UNSUCCESSFUL。两个内存不足码与设备
 * 回调表一侧（rt_hr_to_nt）折成同样的码：提交与建上下文按这两个码报 -ENOMEM
 * （pan_wddm_kmod_submit.c 的 submit_nt_code）。
 * 未映射的码每个写一行原始 HRESULT（d12_hr_code_once）四个 DXGI 移除码同样各写
 * 一线，上板据此看出运行时实际回的是哪一个。两处各写一份的原因见 design.md 的
 * 设计选择。 */
static NTSTATUS
d12_hr_to_nt(HRESULT hr)
{
   if (hr >= 0)
      return (NTSTATUS)0;
   switch ((ULONG)(uintptr_t)hr) {
   case E_PENDING:
      return (NTSTATUS)0x00000103L;
   case E_INVALIDARG:
      return (NTSTATUS)0xC000000DL;
   case E_ACCESSDENIED:
      return (NTSTATUS)0xC0000022L;
   case (ULONG)(uintptr_t)MAKE_HRESULT(1, 0x876, 380):    /* D3DDDIERR_OUTOFVIDEOMEMORY */
      return (NTSTATUS)0xC01E0100L;                       /* STATUS_GRAPHICS_NO_VIDEO_MEMORY */
   case E_OUTOFMEMORY:
      return (NTSTATUS)0xC0000017L;                       /* STATUS_NO_MEMORY */
   case (ULONG)(uintptr_t)MAKE_HRESULT(1, 0x876, 2160):   /* D3DDDIERR_DEVICEREMOVED */
      return (NTSTATUS)0xC00002B6L;
   case (ULONG)(uintptr_t)0x887A0005:                     /* DXGI_ERROR_DEVICE_REMOVED */
   case (ULONG)(uintptr_t)0x887A0006:                     /* DXGI_ERROR_DEVICE_HUNG */
   case (ULONG)(uintptr_t)0x887A0007:                     /* DXGI_ERROR_DEVICE_RESET */
   case (ULONG)(uintptr_t)0x887A0020:                     /* DXGI_ERROR_DRIVER_INTERNAL_ERROR */
      if (d12_hr_code_once(hr))
         mesa_loge("pan_wddm_xport_d3d12: HRESULT 0x%08lX is a device removal "
                   "code, reported as STATUS_DEVICE_REMOVED", (unsigned long)hr);
      return (NTSTATUS)0xC00002B6L;
   default:
      if (d12_hr_code_once(hr))
         mesa_loge("pan_wddm_xport_d3d12: HRESULT 0x%08lX not mapped, "
                   "reported as STATUS_UNSUCCESSFUL", (unsigned long)hr);
      return (NTSTATUS)0xC0000001L;
   }
}

/* ---- 设备回调表一侧的入口：把上下文换成回调传输的上下文，其余参数原样传。
 *      回调传输的行为与参数搬运因此与 D3D10/11 逐字节相同 ---- */

static NTSTATUS
d12_query_adapter_info(void *ctx, D3DKMT_QUERYADAPTERINFO *args)
{
   return pan_wddm_xport_d3dddi.query_adapter_info(d12_rt(ctx), args);
}

static NTSTATUS
d12_lock2(void *ctx, D3DKMT_LOCK2 *args)
{
   return pan_wddm_xport_d3dddi.lock2(d12_rt(ctx), args);
}

static NTSTATUS
d12_unlock2(void *ctx, D3DKMT_UNLOCK2 *args)
{
   return pan_wddm_xport_d3dddi.unlock2(d12_rt(ctx), args);
}

/* 让出与收回：调用方是 kmod 对驱动自有分配的处理，结构里的分页队列是 kmod 的
 * 内核分页队列，返回的分页点属于它（见文件头注） */
static NTSTATUS
d12_offer_allocations(void *ctx, D3DKMT_OFFERALLOCATIONS *args)
{
   return pan_wddm_xport_d3dddi.offer_allocations(d12_rt(ctx), args);
}

static NTSTATUS
d12_reclaim_allocations(void *ctx, D3DKMT_RECLAIMALLOCATIONS2 *args)
{
   return pan_wddm_xport_d3dddi.reclaim_allocations(d12_rt(ctx), args);
}

static NTSTATUS
d12_create_paging_queue(void *ctx, D3DKMT_CREATEPAGINGQUEUE *args)
{
   return pan_wddm_xport_d3dddi.create_paging_queue(d12_rt(ctx), args);
}

static NTSTATUS
d12_destroy_paging_queue(void *ctx, D3DDDI_DESTROYPAGINGQUEUE *args)
{
   return pan_wddm_xport_d3dddi.destroy_paging_queue(d12_rt(ctx), args);
}

static NTSTATUS
d12_map_gpu_virtual_address(void *ctx, D3DDDI_MAPGPUVIRTUALADDRESS *args)
{
   return pan_wddm_xport_d3dddi.map_gpu_virtual_address(d12_rt(ctx), args);
}

static NTSTATUS
d12_free_gpu_virtual_address(void *ctx, D3DKMT_FREEGPUVIRTUALADDRESS *args)
{
   return pan_wddm_xport_d3dddi.free_gpu_virtual_address(d12_rt(ctx), args);
}

/* GPU VA 预留：经导出的函数调回调传输的实现（与回调传输自己的表项是同一个
 * 实现；D3D12 的内部逻辑设备按显式地址建 VM，需要预留整窗） */
static NTSTATUS
d12_reserve_gpu_virtual_address(void *ctx,
                                D3DDDI_RESERVEGPUVIRTUALADDRESS *args)
{
   return pan_wddm_xport_d3dddi_reserve_gpu_virtual_address(d12_rt(ctx), args);
}

/* 驻留：唯一的调用者是 kmod 第一次映射分配时的 MakeResident，结构里的
 * hPagingQueue 是 kmod 的内核分页队列，回调把 PagingFenceValue 与 NumBytesToTrim
 * 直接写回这个结构 */
static NTSTATUS
d12_make_resident(void *ctx, D3DDDI_MAKERESIDENT *args)
{
   return pan_wddm_xport_d3dddi.make_resident(d12_rt(ctx), args);
}

/* 页表更新（平铺资源的 GPU 地址更新）组 id 到运行时上下文句柄的映射用回调
 * 传输那张表，与建上下文时登记的是同一张 */
static NTSTATUS
d12_update_gpu_virtual_address(void *ctx,
                               const struct pan_wddm_update_va_args *args)
{
   return pan_wddm_xport_d3dddi.update_gpu_virtual_address(d12_rt(ctx), args);
}

static NTSTATUS
d12_create_synchronization_object2(
   void *ctx, D3DKMT_CREATESYNCHRONIZATIONOBJECT2 *args)
{
   return pan_wddm_xport_d3dddi.create_synchronization_object2(d12_rt(ctx),
                                                              args);
}

static NTSTATUS
d12_destroy_synchronization_object(
   void *ctx, D3DKMT_DESTROYSYNCHRONIZATIONOBJECT *args)
{
   return pan_wddm_xport_d3dddi.destroy_synchronization_object(d12_rt(ctx),
                                                              args);
}

static NTSTATUS
d12_signal_synchronization_object_from_cpu(
   void *ctx, D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU *args)
{
   return pan_wddm_xport_d3dddi.signal_synchronization_object_from_cpu(
      d12_rt(ctx), args);
}

static NTSTATUS
d12_wait_for_synchronization_object_from_cpu(
   void *ctx, D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *args)
{
   return pan_wddm_xport_d3dddi.wait_for_synchronization_object_from_cpu(
      d12_rt(ctx), args);
}

static NTSTATUS
d12_wait_for_synchronization_object_from_gpu(
   void *ctx, D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU *args, uint64_t hcontext)
{
   return pan_wddm_xport_d3dddi.wait_for_synchronization_object_from_gpu(
      d12_rt(ctx), args, hcontext);
}

static NTSTATUS
d12_signal_synchronization_object_from_gpu(
   void *ctx, D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *args,
   uint64_t hcontext)
{
   return pan_wddm_xport_d3dddi.signal_synchronization_object_from_gpu(
      d12_rt(ctx), args, hcontext);
}

static NTSTATUS
d12_escape(void *ctx, D3DKMT_ESCAPE *args, uint64_t hcontext)
{
   return pan_wddm_xport_d3dddi.escape(d12_rt(ctx), args, hcontext);
}

static NTSTATUS
d12_submit_command(void *ctx, D3DKMT_SUBMITCOMMAND *args, uint64_t hcontext)
{
   return pan_wddm_xport_d3dddi.submit_command(d12_rt(ctx), args, hcontext);
}

/* 带标记的提交转给回调传输的同一实现（D3D12 走回调传输，
 * 标记数据只在这个传输的 D3DDDICB_SUBMITCOMMAND 里有字段） */
static NTSTATUS
d12_submit_command_markers(void *ctx, D3DKMT_SUBMITCOMMAND *args,
                           uint64_t hcontext,
                           const struct pan_wddm_submit_markers *markers)
{
   return pan_wddm_xport_d3dddi.submit_command_markers(d12_rt(ctx), args,
                                                       hcontext, markers);
}

/* 拆硬件队列：经核心层 pfnCreateHwQueueCb 建出的队列不在这里销毁。D3D12 的硬件
 * 队列由运行时的建队列回调持有、生命周期归运行时（[SDK]
 * um/d3d12umddi.h 的 PFND3D12DDI_CREATEHWQUEUE_CB_0050：the lifetimes are managed
 * by the runtime），核心层回调表也没有对应的拆回调。转给设备回调表的
 * pfnDestroyHwQueueCb 只会拿到 E_INVALIDARG（STATUS_INVALID_PARAMETER，
 * 0xC000000D）。这些拆请求直接返回成功，说明只写第一次；只有建队列时因
 * pfnCreateHwQueueCb 缺失而回落到设备回调表的旧式队列才真拆。 */
static NTSTATUS
d12_destroy_hw_queue(void *ctx, uint64_t hhwqueue)
{
   struct pan_wddm_xport_d3d12 *d12 = ctx;

   if (d12->pfnCreateHwQueueCb &&
       p_atomic_read(&d12->hwq_core_create_calls) != 0) {
      if (p_atomic_inc_return(&d12->hwq_core_destroy_calls) == 1)
         mesa_logi("pan_wddm_xport_d3d12: hw queue 0x%llX is not destroyed "
                   "here: the %u queue(s) created through pfnCreateHwQueueCb "
                   "have their lifetimes managed by the runtime, and the "
                   "D3D12 core-layer callbacks have no destroy counterpart "
                   "(device %p); the runtime adapter's pfnDestroyHwQueueCb "
                   "would reject them with E_INVALIDARG. Later destroy calls "
                   "are counted only",
                   (unsigned long long)hhwqueue,
                   (unsigned)p_atomic_read(&d12->hwq_core_create_calls),
                   (void *)d12);
      return 0;
   }

   return pan_wddm_xport_d3dddi.destroy_hw_queue(d12_rt(ctx), hhwqueue);
}

static NTSTATUS
d12_submit_command_to_hw_queue(void *ctx, D3DKMT_SUBMITCOMMANDTOHWQUEUE *args,
                               uint64_t hhwqueue)
{
   return pan_wddm_xport_d3dddi.submit_command_to_hw_queue(d12_rt(ctx), args,
                                                          hhwqueue);
}

static NTSTATUS
d12_submit_wait_for_sync_objects_to_hw_queue(
   void *ctx, D3DKMT_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE *args, uint64_t hhwqueue)
{
   return pan_wddm_xport_d3dddi.submit_wait_for_sync_objects_to_hw_queue(
      d12_rt(ctx), args, hhwqueue);
}

static NTSTATUS
d12_submit_signal_sync_objects_to_hw_queue(
   void *ctx, D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE *args, uint64_t hhwqueue)
{
   return pan_wddm_xport_d3dddi.submit_signal_sync_objects_to_hw_queue(
      d12_rt(ctx), args, hhwqueue);
}

/* ---- 核心层一侧的入口：参数结构从 KMT 侧结构逐字段搬过来，返回码经
 *      d12_hr_to_nt 折算 ---- */

/* 建分配：核心层回调要 D3D12DDICB_ALLOCATE_0022 */
static NTSTATUS
d12_create_allocation2(void *ctx, D3DKMT_CREATEALLOCATION *args)
{
   struct pan_wddm_xport_d3d12 *d12 = ctx;
   D12_D3D12DDICB_ALLOCATE_0022 a = {
      .pPrivateDriverData = args->pPrivateDriverData,
      .PrivateDriverDataSize = args->PrivateDriverDataSize,
      .NumAllocations = args->NumAllocations,
      .pAllocationInfo = (D12_D3D12DDI_ALLOCATION_INFO_0022 *)
                         args->pAllocationInfo2,
   };

   if (args->NumAllocations && !args->pAllocationInfo2) {
      if (d12_log_now(D12_LOG_ALLOCATE_INFO))
         mesa_loge("pan_wddm_xport_d3d12: create allocation refused, "
                   "NumAllocations=%u but pAllocationInfo2 is NULL",
                   args->NumAllocations);
      return (NTSTATUS)0xC000000DL;   /* STATUS_INVALID_PARAMETER */
   }
   return d12_hr_to_nt(d12->pfnAllocateCb(d12->h_rt_device, &a));
}

/* 拆分配：核心层回调要 D3D12DDICB_DEALLOCATE_0022。h_rt_resource 非 0 时按资源
 * 销毁，运行时忽略句柄表（同回调传输的 rt_destroy_allocation2） */
static NTSTATUS
d12_destroy_allocation2(void *ctx, D3DKMT_DESTROYALLOCATION2 *args,
                        uint64_t h_rt_resource)
{
   struct pan_wddm_xport_d3d12 *d12 = ctx;
   D12_D3D12DDICB_DEALLOCATE_0022 d;

   memset(&d, 0, sizeof(d));
   if (h_rt_resource) {
      d.hResource = (HANDLE)(uintptr_t)h_rt_resource;
   } else {
      d.NumAllocations = args->AllocationCount;
      d.HandleList = args->phAllocationList;
      d.Flags = (D12_D3D12DDI_DEALLOCATE_FLAGS_0022)args->Flags.Value;
   }
   return d12_hr_to_nt(d12->pfnDeallocateCb(d12->h_rt_device, &d));
}

/* 本次建上下文要用的运行时命令队列句柄：调用线程正在区段内时取区段登记的句柄并
 * 返回真；不在区段内返回假。读区段状态只取记录表的锁，不取区段锁：别的线程正在
 * 建队列时这里不等它 */
static bool
d12_section_cmdq(struct pan_wddm_xport_d3d12 *d12, HANDLE *out_cmdq)
{
   bool in_section;

   simple_mtx_lock(&d12->ctx_cmdq_lock);
   in_section = d12->section_depth != 0 &&
                d12->section_thread == GetCurrentThreadId();
   *out_cmdq = in_section ? d12->section_cmdq : NULL;
   simple_mtx_unlock(&d12->ctx_cmdq_lock);
   return in_section;
}

/* 按组 id 记下建上下文用的句柄。记录表与组句柄映射平行，容量相同 */
static void
d12_record_context_cmdq(struct pan_wddm_xport_d3d12 *d12, uint32_t id,
                        HANDLE h_cmdq)
{
   if (!id || id > D12_MAX_CONTEXTS)
      return;
   simple_mtx_lock(&d12->ctx_cmdq_lock);
   d12->ctx_cmdq[id - 1] = h_cmdq;
   d12->ctx_cmdq_filled[id - 1] = true;
   simple_mtx_unlock(&d12->ctx_cmdq_lock);
}

/* 读出该组 id 记下的句柄；take 为真时同时清掉记录。没有记录时返回假 */
static bool
d12_context_cmdq(struct pan_wddm_xport_d3d12 *d12, uint32_t id, bool take,
                 HANDLE *out_cmdq)
{
   bool found = false;

   *out_cmdq = NULL;
   if (!id || id > D12_MAX_CONTEXTS)
      return false;
   simple_mtx_lock(&d12->ctx_cmdq_lock);
   if (d12->ctx_cmdq_filled[id - 1]) {
      *out_cmdq = d12->ctx_cmdq[id - 1];
      found = true;
      if (take) {
         d12->ctx_cmdq[id - 1] = NULL;
         d12->ctx_cmdq_filled[id - 1] = false;
      }
   }
   simple_mtx_unlock(&d12->ctx_cmdq_lock);
   return found;
}

/* 建上下文：首参是区段登记的运行时命令队列句柄。不在区段内、或区段登记的句柄为
 * NULL 时不调运行时：运行时只认带命令队列句柄建的上下文，这样建出的上下文上的提交
 * 与运行时的信号、等待对不上。出参是指针宽的运行时上下文句柄，登记进回调传输的组
 * 句柄映射换成 32 位组 id——提交、Escape 与拆组都按组 id 找它；同时按组 id 记下
 * 所用的队列句柄 */
static NTSTATUS
d12_create_context_virtual(void *ctx, D3DKMT_CREATECONTEXTVIRTUAL *args,
                           uint64_t *out_hcontext)
{
   struct pan_wddm_xport_d3d12 *d12 = ctx;
   D12_D3DDDICB_CREATECONTEXTVIRTUAL cc;
   HANDLE h_cmdq;
   bool in_section;
   NTSTATUS nt;
   uint32_t id;

   *out_hcontext = 0;
   in_section = d12_section_cmdq(d12, &h_cmdq);
   if (!in_section || !h_cmdq) {
      if (d12_log_now(D12_LOG_CTX_NO_SECTION))
         mesa_loge("pan_wddm_xport_d3d12: create context refused (device %p, "
                   "NodeOrdinal=%u, EngineAffinity=0x%X): %s, the runtime "
                   "command queue is unknown; reported as "
                   "STATUS_INVALID_PARAMETER",
                   (void *)d12, args->NodeOrdinal, args->EngineAffinity,
                   in_section ? "the queue section registered a NULL "
                                "hRTCommandQueue"
                              : "not in a queue section on this thread");
      return (NTSTATUS)0xC000000DL;   /* STATUS_INVALID_PARAMETER */
   }

   memset(&cc, 0, sizeof(cc));
   cc.NodeOrdinal = args->NodeOrdinal;
   cc.EngineAffinity = args->EngineAffinity;
   cc.Flags = args->Flags;
   cc.pPrivateDriverData = args->pPrivateDriverData;
   cc.PrivateDriverDataSize = args->PrivateDriverDataSize;
   /* ClientHint 不搬：回调结构没有该字段，内核不看 */
   nt = d12_hr_to_nt(d12->pfnCreateContextVirtualCb(h_cmdq, &cc));
   if (nt != 0)
      return nt;
   if (!cc.hContext) {
      if (d12_log_now(D12_LOG_CTX_NO_HANDLE))
         mesa_loge("pan_wddm_xport_d3d12: create context returned S_OK without "
                   "a context handle (device %p, node=%u, affinity=0x%X, "
                   "runtime command queue %p), reported as STATUS_UNSUCCESSFUL",
                   (void *)d12, cc.NodeOrdinal, cc.EngineAffinity,
                   (void *)h_cmdq);
      return (NTSTATUS)0xC0000001L;
   }
   id = pan_wddm_xport_d3dddi_ctx_insert(d12->rt, cc.hContext);
   if (!id) {
      /* 组句柄表满：用建它时的句柄把刚建的上下文拆掉，返回资源不足。表容量见
       * pan_wddm_xport_d3dddi.c 的 PAN_WDDM_RT_MAX_CONTEXTS */
      D12_D3DDDICB_DESTROYCONTEXT d = { .hContext = cc.hContext };

      if (d12_log_now(D12_LOG_CTX_TABLE_FULL))
         mesa_loge("pan_wddm_xport_d3d12: context table is full (device %p, "
                   "%u entries, context %p on runtime command queue %p), the "
                   "new context is destroyed", (void *)d12, D12_MAX_CONTEXTS,
                   (void *)cc.hContext, (void *)h_cmdq);
      d12->pfnDestroyContextCb(h_cmdq, &d);
      return (NTSTATUS)0xC000009AL;   /* STATUS_INSUFFICIENT_RESOURCES */
   }
   d12_record_context_cmdq(d12, id, h_cmdq);
   mesa_logi("pan_wddm_xport_d3d12: context %u created on runtime command queue "
             "%p", id, (void *)h_cmdq);
   *out_hcontext = id;
   return 0;
}

/* 拆上下文：首参是建它时记下的运行时命令队列句柄，因此拆队列不必再开区段。
 * 先注销组句柄映射再调回调：失败也不回插（上下文对运行时已不可救），与回调传输
 * 相同 */
static NTSTATUS
d12_destroy_context(void *ctx, uint64_t hcontext)
{
   struct pan_wddm_xport_d3d12 *d12 = ctx;
   uint32_t id = (uint32_t)hcontext;
   HANDLE handle = pan_wddm_xport_d3dddi_ctx_lookup(d12->rt, id);
   D12_D3DDDICB_DESTROYCONTEXT d;
   HANDLE h_cmdq;

   if (!handle) {
      if (d12_log_now(D12_LOG_CTX_UNKNOWN))
         mesa_loge("pan_wddm_xport_d3d12: destroy context refused, hcontext=%u "
                   "is not registered (device %p)", id, (void *)d12);
      return (NTSTATUS)0xC000000DL;
   }
   if (!d12_context_cmdq(d12, id, true, &h_cmdq)) {
      /* 组句柄映射里有、记录表里没有：只有不经本传输登记的组才会这样。不以 NULL
       * 命令队列句柄调运行时 */
      if (d12_log_now(D12_LOG_CTX_NO_RECORD))
         mesa_loge("pan_wddm_xport_d3d12: destroy context refused, hcontext=%u "
                   "(context %p, device %p) has no recorded runtime command "
                   "queue", id, (void *)handle, (void *)d12);
      return (NTSTATUS)0xC000000DL;
   }
   pan_wddm_xport_d3dddi_ctx_remove(d12->rt, id);
   memset(&d, 0, sizeof(d));
   d.hContext = handle;
   mesa_logi("pan_wddm_xport_d3d12: context %u destroyed on runtime command "
             "queue %p", id, (void *)h_cmdq);
   return d12_hr_to_nt(d12->pfnDestroyContextCb(h_cmdq, &d));
}

/* 建硬件队列：0050 版起经核心层的 pfnCreateHwQueueCb，首参是该上下文按组 id
 * 记下的运行时命令队列句柄 [SDK: um/d3d12umddi.h]。协商版本没有这一项
 * 或表里为 NULL 时经设备回调表建（首参是运行时设备句柄），写一行原因：此时运行时
 * 不知道这条硬件队列属于哪条命令队列。拆硬件队列与经硬件队列提交在核心层没有
 * 对应项，走设备回调表 */
static NTSTATUS
d12_create_hw_queue(void *ctx, D3DKMT_CREATEHWQUEUE *args, uint64_t hhwcontext,
                    uint64_t *out_hhwqueue)
{
   struct pan_wddm_xport_d3d12 *d12 = ctx;
   uint32_t id = (uint32_t)hhwcontext;
   D12_D3DDDICB_CREATEHWQUEUE q;
   HANDLE hctx, h_cmdq;
   NTSTATUS nt;

   if (!d12->pfnCreateHwQueueCb) {
      if (d12_log_now(D12_LOG_HWQ_DEVICE_TABLE))
         mesa_loge("pan_wddm_xport_d3d12: hw queue create on context %u uses the "
                   "runtime device callbacks: "
                   "D3D12DDI_CORELAYER_DEVICECALLBACKS_%s (version 0x%04X) %s "
                   "pfnCreateHwQueueCb (device %p)",
                   id, d12_version_name(d12->core_version), d12->core_version,
                   d12_version_has_hw_queue(d12->core_version)
                      ? "has NULL"
                      : "has no",
                   (void *)d12);
      return pan_wddm_xport_d3dddi.create_hw_queue(d12->rt, args, hhwcontext,
                                                  out_hhwqueue);
   }

   *out_hhwqueue = 0;
   hctx = pan_wddm_xport_d3dddi_ctx_lookup(d12->rt, id);
   if (!hctx || !d12_context_cmdq(d12, id, false, &h_cmdq)) {
      if (d12_log_now(D12_LOG_HWQ_NO_CONTEXT))
         mesa_loge("pan_wddm_xport_d3d12: hw queue create refused, hcontext=%u "
                   "(device %p): %s", id, (void *)d12,
                   hctx ? "no runtime command queue is recorded for it"
                        : "the context is not registered");
      return (NTSTATUS)0xC000000DL;   /* STATUS_INVALID_PARAMETER */
   }

   memset(&q, 0, sizeof(q));
   q.hHwContext = hctx;
   q.Flags.Value = args->Flags.Value;
   q.PrivateDriverDataSize = args->PrivateDriverDataSize;
   q.pPrivateDriverData = args->pPrivateDriverData;
   nt = d12_hr_to_nt(d12->pfnCreateHwQueueCb(h_cmdq, &q));
   if (nt == 0 && !q.hHwQueue) {
      if (d12_log_now(D12_LOG_HWQ_NO_HANDLE))
         mesa_loge("pan_wddm_xport_d3d12: hw queue create returned S_OK without "
                   "a queue handle (context %u, runtime command queue %p, "
                   "flags=0x%x, private %u bytes), reported as "
                   "STATUS_UNSUCCESSFUL", id, (void *)h_cmdq, q.Flags.Value,
                   q.PrivateDriverDataSize);
      nt = (NTSTATUS)0xC0000001L;
   }
   if (nt != 0)
      return nt;

   /* hHwQueue 是指针宽，KMT 参数侧的 32 位字段装不下：走 out 参数。其余三个
    * 出参与 KMT 侧类型相同（同回调传输的 rt_create_hw_queue） */
   args->hHwQueue = 0;
   args->hHwQueueProgressFence = q.hHwQueueProgressFence;
   args->HwQueueProgressFenceCPUVirtualAddress =
      q.HwQueueProgressFenceCPUVirtualAddress;
   args->HwQueueProgressFenceGPUVirtualAddress =
      q.HwQueueProgressFenceGPUVirtualAddress;
   *out_hhwqueue = (uint64_t)(uintptr_t)q.hHwQueue;
   p_atomic_inc(&d12->hwq_core_create_calls);
   mesa_logi("pan_wddm_xport_d3d12: hw queue %p created on context %u, runtime "
             "command queue %p", (void *)q.hHwQueue, id, (void *)h_cmdq);
   return 0;
}

/* 建拆适配器与设备的五入口、按 NT 句柄打开共享资源、键控互斥的销毁：回调侧
 * 都没有对应入口，置 NULL，调用方见 NULL 就拒绝并写一行原因（pan_wddm_xport.h
 * 各处的表尾注）。GPU VA 预留有入口：D3D12 的内部逻辑设备按显式地址建 VM，
 * 表项指向回调传输的实现。 */
const struct pan_wddm_xport pan_wddm_xport_d3d12 = {
   .query_adapter_info = d12_query_adapter_info,

   .create_allocation2 = d12_create_allocation2,
   .destroy_allocation2 = d12_destroy_allocation2,
   .lock2 = d12_lock2,
   .unlock2 = d12_unlock2,

   .offer_allocations = d12_offer_allocations,
   .reclaim_allocations = d12_reclaim_allocations,

   .create_paging_queue = d12_create_paging_queue,
   .destroy_paging_queue = d12_destroy_paging_queue,
   .map_gpu_virtual_address = d12_map_gpu_virtual_address,
   .free_gpu_virtual_address = d12_free_gpu_virtual_address,
   /* GPU VA 预留（D3D12 的内部逻辑设备要预留整窗）指向回调传输的实现，
    * 与回调传输自己的表项（D3D10/11 平铺资源的身份分配用）是同一个实现 */
   .reserve_gpu_virtual_address = d12_reserve_gpu_virtual_address,
   .make_resident = d12_make_resident,

   .create_synchronization_object2 = d12_create_synchronization_object2,
   .destroy_synchronization_object = d12_destroy_synchronization_object,
   .signal_synchronization_object_from_cpu =
      d12_signal_synchronization_object_from_cpu,
   .wait_for_synchronization_object_from_cpu =
      d12_wait_for_synchronization_object_from_cpu,
   .wait_for_synchronization_object_from_gpu =
      d12_wait_for_synchronization_object_from_gpu,
   .signal_synchronization_object_from_gpu =
      d12_signal_synchronization_object_from_gpu,

   .escape = d12_escape,
   .create_context_virtual = d12_create_context_virtual,
   .destroy_context = d12_destroy_context,
   .submit_command = d12_submit_command,
   .submit_command_markers = d12_submit_command_markers,

   .create_hw_queue = d12_create_hw_queue,
   .destroy_hw_queue = d12_destroy_hw_queue,
   .submit_command_to_hw_queue = d12_submit_command_to_hw_queue,
   .submit_wait_for_sync_objects_to_hw_queue =
      d12_submit_wait_for_sync_objects_to_hw_queue,
   .submit_signal_sync_objects_to_hw_queue =
      d12_submit_signal_sync_objects_to_hw_queue,
   /* 本传输建的运行时设备没有 LUID：地址池与退路记录改用运行时适配器句柄 */
   .va_share_key = pan_wddm_xport_d3d12_rt_adapter_key,
   .update_gpu_virtual_address = d12_update_gpu_virtual_address,
   /* caps 为 0：不开驻留管理（D3D12 运行时自己管驻留）、共享栅栏允许；不填
    * dev_destroyed：拆设备时不摘回调传输的呈现登记表。组号查的是内嵌回调传输
    * 的同一张表（pan_wddm_xport_d3d12_ctx_lookup） */
   .kind = PAN_WDDM_KMOD_XPORT_D3D12,
   .ctx_lookup = pan_wddm_xport_d3d12_ctx_lookup,
};

void
pan_wddm_xport_d3d12_ctx_free(void *xctx)
{
   struct pan_wddm_xport_d3d12 *d12 = xctx;

   if (!d12)
      return;
   pan_wddm_xport_d3dddi_ctx_free(d12->rt);
   simple_mtx_destroy(&d12->ctx_cmdq_lock);
   simple_mtx_destroy(&d12->queue_lock);
   free(d12);
}

uint64_t
pan_wddm_xport_d3d12_rt_adapter_key(void *xctx)
{
   const struct pan_wddm_xport_d3d12 *d12 = xctx;

   return d12 ? pan_wddm_xport_d3dddi_rt_adapter_key(d12->rt) : 0;
}

/* 组 id → 运行时上下文 HANDLE。本传输的建上下文走核心层回调，但交回的句柄经
 * pan_wddm_xport_d3dddi_ctx_insert 登记进内嵌回调传输的组句柄表（建上下文那一处的
 * d12_create_context_virtual），因此查的是同一张表、同一把锁；本函数只读那张表，
 * 不另持锁。 */
void *
pan_wddm_xport_d3d12_ctx_lookup(void *xctx, uint32_t hcontext)
{
   const struct pan_wddm_xport_d3d12 *d12 = xctx;

   if (!d12)
      return NULL;
   return pan_wddm_xport_d3dddi_ctx_lookup(d12->rt, hcontext);
}

/* 区段：登记线程在 begin 与 end 之间建的上下文用这次登记的队列句柄。区段锁把建
 * 队列串行化；区段状态与上下文记录表用另一把锁，其它线程读它时不会等在建队列上。
 * 不可嵌套：同一线程重入只累加深度并写一行原因，区段并入外层；少调一次 end 会一直
 * 占着区段锁 */
void
pan_wddm_xport_d3d12_queue_begin(void *xctx, void *h_rt_command_queue)
{
   struct pan_wddm_xport_d3d12 *d12 = xctx;
   DWORD tid;

   if (!d12)
      return;
   tid = GetCurrentThreadId();
   simple_mtx_lock(&d12->ctx_cmdq_lock);
   if (d12->section_depth && d12->section_thread == tid) {
      HANDLE outer = d12->section_cmdq;

      d12->section_depth++;
      simple_mtx_unlock(&d12->ctx_cmdq_lock);
      if (d12_log_now(D12_LOG_SECTION_NESTED))
         mesa_loge("pan_wddm_xport_d3d12: queue section entered twice on thread "
                   "%lu (device %p, handle %p); sections are not nestable, the "
                   "outer handle %p stays in effect",
                   (unsigned long)tid, (void *)d12, h_rt_command_queue,
                   (void *)outer);
      return;
   }
   simple_mtx_unlock(&d12->ctx_cmdq_lock);

   simple_mtx_lock(&d12->queue_lock);
   simple_mtx_lock(&d12->ctx_cmdq_lock);
   d12->section_cmdq = (HANDLE)h_rt_command_queue;
   d12->section_thread = tid;
   d12->section_depth = 1;
   simple_mtx_unlock(&d12->ctx_cmdq_lock);
}

/* 区段结束：只有登记线程的配平调用才放锁。不属于本线程的 end 写一行原因后忽略，
 * 不放锁，避免把别的线程的区段放掉 */
void
pan_wddm_xport_d3d12_queue_end(void *xctx)
{
   struct pan_wddm_xport_d3d12 *d12 = xctx;
   DWORD tid;

   if (!d12)
      return;
   tid = GetCurrentThreadId();
   simple_mtx_lock(&d12->ctx_cmdq_lock);
   if (!d12->section_depth || d12->section_thread != tid) {
      unsigned depth = d12->section_depth;
      DWORD owner = d12->section_thread;

      simple_mtx_unlock(&d12->ctx_cmdq_lock);
      if (d12_log_now(D12_LOG_SECTION_END_UNOWNED))
         mesa_loge("pan_wddm_xport_d3d12: queue section end on thread %lu "
                   "without a section (device %p, owner thread %lu, depth %u); "
                   "ignored", (unsigned long)tid, (void *)d12,
                   (unsigned long)owner, depth);
      return;
   }
   if (--d12->section_depth != 0) {
      simple_mtx_unlock(&d12->ctx_cmdq_lock);
      return;
   }
   d12->section_cmdq = NULL;
   d12->section_thread = 0;
   simple_mtx_unlock(&d12->ctx_cmdq_lock);
   simple_mtx_unlock(&d12->queue_lock);
}

/* allocator 传 NULL 时的缺省（同回调传输的 create_from_rt：调用方一般传
 * pan_kmod 的分配器，单测传 NULL） */
static void *
d12_zalloc(const struct pan_kmod_allocator *a, size_t size, bool temp)
{
   (void)a; (void)temp;
   return calloc(1, size);
}

static void
d12_free(const struct pan_kmod_allocator *a, void *p)
{
   (void)a;
   free(p);
}

static const struct pan_kmod_allocator d12_default_allocator = {
   .zalloc = d12_zalloc,
   .free = d12_free,
};

/* ---- 设备回调表里本传输经回调传输调用的入口。表里全是函数指针，因此序号就是
 *      成员在表里的下标，次序按 d3dumddi.h 的成员声明（誊写见
 *      pan_wddm_xport_d3dddi.c）。这 15 项都要有。建分配、拆分配与建拆上下文走
 *      核心层，不在其中；让出与收回缺项时由回调传输拒绝并写原因，不在其中 ---- */
static const struct {
   const char *name;
   unsigned index;
} d12_kt_required[] = {
   { "pfnLock2Cb", 37 },
   { "pfnUnlock2Cb", 38 },
   { "pfnEscapeCb", 9 },
   { "pfnCreateSynchronizationObject2Cb", 24 },
   { "pfnDestroySynchronizationObjectCb", 17 },
   { "pfnWaitForSynchronizationObjectFromCpuCb", 31 },
   { "pfnSignalSynchronizationObjectFromCpuCb", 32 },
   { "pfnWaitForSynchronizationObjectFromGpuCb", 33 },
   { "pfnSignalSynchronizationObjectFromGpu2Cb", 47 },
   { "pfnCreatePagingQueueCb", 35 },
   { "pfnDestroyPagingQueueCb", 36 },
   { "pfnMapGpuVirtualAddressCb", 41 },
   { "pfnFreeGpuVirtualAddressCb", 42 },
   { "pfnMakeResidentCb", 29 },
   { "pfnSubmitCommandCb", 45 },
};

/* 缺项原因按项与总计计数：第 0 项用于整张表为 NULL 的情形，第 i + 1 项对应
 * d12_kt_required[i]。第一次遇到该原因写全文，之后只累加次数（
 * "拒绝要写原因"）。计数用原子加：几个线程同时建设备时不重复写 */
static uint32_t d12_kt_missing_logs[ARRAY_SIZE(d12_kt_required) + 1];
static uint32_t d12_kt_missing_total;

/* 设备回调表缺了哪几项：把缺的项的名字逐个写出，返回缺的项数。原因行写表名
 * （D3DDDI_DEVICECALLBACKS）、核心层回调表的版本与字段名 */
static unsigned
d12_kt_missing(const void *kt_callbacks, uint32_t version)
{
   const void *const *slot = kt_callbacks;
   unsigned missing = 0;

   if (!kt_callbacks) {
      if (p_atomic_inc_return(&d12_kt_missing_logs[0]) == 1) {
         mesa_loge("pan_wddm_kmod_dev_create_from_d3d12: D3DDDI_DEVICECALLBACKS "
                   "(core-layer callbacks version 0x%04X (%s)) is NULL, cannot "
                   "create the device", version, d12_version_name(version));
      }
      missing = ARRAY_SIZE(d12_kt_required);
      p_atomic_add(&d12_kt_missing_total, missing);
      return missing;
   }
   for (unsigned i = 0; i < ARRAY_SIZE(d12_kt_required); i++) {
      if (slot[d12_kt_required[i].index])
         continue;
      missing++;
      p_atomic_inc(&d12_kt_missing_total);
      if (p_atomic_inc_return(&d12_kt_missing_logs[i + 1]) == 1) {
         mesa_loge("pan_wddm_kmod_dev_create_from_d3d12: D3DDDI_DEVICECALLBACKS "
                   "(core-layer callbacks version 0x%04X (%s)) has NULL %s, cannot "
                   "create the device (KTCallbacks=%p)", version,
                   d12_version_name(version), d12_kt_required[i].name,
                   kt_callbacks);
      }
   }
   return missing;
}

struct pan_kmod_dev *
pan_wddm_kmod_dev_create_from_d3d12(void *h_rt_adapter, void *h_rt_device,
                                    const void *kt_callbacks,
                                    const void *adapter_callbacks,
                                    const void *core_layer_callbacks,
                                    uint32_t core_layer_version,
                                    void **out_xctx, uint32_t flags,
                                    const struct pan_kmod_allocator *allocator)
{
   struct pan_wddm_xport_d3d12 *d12;
   struct pan_kmod_dev *dev;

   if (out_xctx)
      *out_xctx = NULL;
   if (!out_xctx) {   /* 不取 xctx 就没法 ctx_free（泄漏），直接拒 */
      mesa_loge("pan_wddm_kmod_dev_create_from_d3d12: out_xctx is required, "
                "cannot create the device");
      return NULL;
   }
   if (!d12_version_known(core_layer_version)) {
      mesa_loge("pan_wddm_kmod_dev_create_from_d3d12: core-layer callbacks "
                "version 0x%04X is not one of 0x0003, 0x0022, 0x0050, 0x0062, "
                "cannot create the device (KTCallbacks=%p)",
                core_layer_version, kt_callbacks);
      return NULL;
   }
   /* 0003 版的核心层回调表到让出为止，没有建分配与拆分配；D3D12 运行时的设备
    * 回调表里这两项又为 NULL，驱动没有建分配的途径 */
   if (core_layer_version == PAN_WDDM_D3D12_CORE_CB_0003) {
      mesa_loge("pan_wddm_kmod_dev_create_from_d3d12: "
                "D3D12DDI_CORELAYER_DEVICECALLBACKS_0003 (version 0x0003) has no "
                "pfnAllocateCb and no pfnDeallocateCb (both start at version "
                "0x0022), cannot create the device (KTCallbacks=%p)",
                kt_callbacks);
      return NULL;
   }
   if (!core_layer_callbacks) {
      mesa_loge("pan_wddm_kmod_dev_create_from_d3d12: p12UMCallbacks is NULL "
                "for version 0x%04X, cannot create the device "
                "(KTCallbacks=%p)", core_layer_version, kt_callbacks);
      return NULL;
   }
   if (d12_kt_missing(kt_callbacks, core_layer_version) != 0)
      return NULL;
   if (!allocator)
      allocator = &d12_default_allocator;

   d12 = calloc(1, sizeof(*d12));
   if (!d12) {
      mesa_loge("failed to allocate a pan_wddm_xport_d3d12 object");
      return NULL;
   }
   d12->kt = kt_callbacks;
   d12->h_rt_device = (HANDLE)h_rt_device;
   if (d12_core_read(d12, core_layer_callbacks, core_layer_version) != 0) {
      free(d12);
      return NULL;
   }
   simple_mtx_init(&d12->queue_lock, mtx_plain);
   simple_mtx_init(&d12->ctx_cmdq_lock, mtx_plain);

   /* 回调传输的上下文先建：0xC00 DEV_QUERY × 4 由下面的建设备立即执行，经
    * pfnEscapeCb（pan_wddm_xport_d3dddi_ctx_create 只建上下文，不登记呈现表：
    * 那张表按运行时上下文句柄反查设备，D3D12 前端自己持有 kmod 设备，不经过它） */
   d12->rt = pan_wddm_xport_d3dddi_ctx_create(h_rt_adapter, h_rt_device,
                                              kt_callbacks, adapter_callbacks);
   if (!d12->rt) {
      simple_mtx_destroy(&d12->ctx_cmdq_lock);
      simple_mtx_destroy(&d12->queue_lock);
      free(d12);
      return NULL;
   }
   dev = pan_wddm_kmod_dev_create_with_xport(&pan_wddm_xport_d3d12, d12, 0, 0, 0,
                                             flags, allocator);
   if (!dev) {
      pan_wddm_xport_d3d12_ctx_free(d12);
      return NULL;
   }

   /* 拆硬件队列与经硬件队列提交走设备回调表：这几项缺项时设备按未打开处理，判据
    * 与回调传输相同 */
   pan_wddm_xport_d3dddi_dev_check_hwq(dev, kt_callbacks);

   mesa_logi("pan_wddm_xport_d3d12: device %p: core-layer callbacks version "
             "0x%04X (%s); context create and destroy, allocation create and "
             "destroy use the core-layer callbacks; hw queue create uses %s; "
             "the rest use the runtime device callbacks",
             (void *)dev, core_layer_version,
             d12_version_name(core_layer_version),
             d12->pfnCreateHwQueueCb ? "the core-layer callbacks"
                                     : "the runtime device callbacks");

   *out_xctx = d12;
   return dev;
}

#endif /* _WIN32 */
