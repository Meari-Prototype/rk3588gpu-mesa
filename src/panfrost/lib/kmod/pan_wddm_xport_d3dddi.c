/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD

/*
 * rk3588gpu-win：回调传输——xport 入口经 D3D
 * 运行时回调（D3DDDI_DEVICECALLBACKS / D3DDDI_ADAPTERCALLBACKS）实现。D3D UMD
 * 不能直调 D3DKMT（内核调用全走运行时回调），用
 * pan_wddm_kmod_dev_create_from_rt() 拿本传输建的 kmod dev；PanVK 继续走 KMT
 * 传输（pan_wddm_xport_kmt.c），行为不变。本传输是 D3D 用户态驱动在开发板
 * 实际使用的路径：建设备时运行时给的回调表先过 rt_callbacks_ok 的核对，之后建
 * 上下文、分配与映射显存、提交命令都经这些回调。入口与字段对照见传输层与
 * 同步原语的实现注释。
 *
 * 本文件不 include <d3dumddi.h>：该 WDK 头只在 -D3d10umd 档进 INCLUDE，而那
 * 一档 panthor-win=disabled（lib/kmod 不编）主档（编本文件）没有 WDK 头。
 * 回调表与 D3DDDICB_* 结构按 WDK 26100.6584 um/d3dumddi.h 逐成员誊写（行号
 * 逐处标注），两条布局约定：
 *   1. D3DDDI_DEVICECALLBACKS / ADAPTERCALLBACKS 只在尾部追加（#if 版本块
 *      递增，）这里誊前缀到 WDDM2_5_2 块的 pfnSubmitPresentToHwQueueCb
 *      （补齐 pfnAcquireResourceCb / pfnReleaseResourceCb
 *      与硬件队列成员），只读前缀内成员——调用方按任何 ≥ WDDM2_2_1 的接口版本
 *      编译，这些成员偏移都相同（开发板已证 CreateDevice 时刻 WDDM2 回调全非空，
 *      接口版本 ≥ 2.0）。接口版本低于 WDDM2_2_1 的运行时不分配硬件队列槽位，
 *      五个回调读到的不一定是回调指针，此时按"指针为 NULL 时按未打开处理"的
 *      口径处理，见 pan_wddm_kmod_dev_create_from_rt()。
 *   2. D3DDDICB_*（传给回调的参数结构）按"不小于运行时布局"誊写：整块
 *      memset 0 后只填用到的字段；FROMGPU 的尾部联合不逐字段誊，折成定长零填
 *      reserved_tail（全 0 = 空数组 / NULL 指针，:3859-3893 逐成员核过），运行时
 *      按它自己的（≤ 本布局的）大小读不越界。SUBMITCOMMAND 按 WDK 逐字段
 *      誊写标记尾部的两个联合保留联合形式
 *      （照 FROMGPU 的先例），64 位与 32 位（x86）的偏移各有一组 static_assert。
 *   rk3588gpu-win：本文件也编 32 位 x86（WoW64 进程的 UMD）。誊写的成员用
 *   HANDLE / 指针 / UINT 原类型，偏移随位数变化与 WDK 一致；FROMGPU 的尾部
 *   联合照 WDK 保留联合形式（对齐由 UINT64 成员决定）。i686 / x86_64 /
 *   aarch64 三档逐成员对过 WDK。
 */

#ifdef _WIN32

#include <assert.h>
#include <inttypes.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "c11/threads.h"
#include "util/u_atomic.h"

#include "pan_wddm_xport.h"
#include "pan_wddm_kmod.h"

/* ---- 传给回调的参数结构（誊写自 d3dumddi.h；字段类型全用 d3dukmdt.h 的共享
 *      类型——SDK 有，经 d3dkmthk.h 可见） ---- */

typedef struct _D3DDDICB_ALLOCATE {                   /*  */
   const VOID *pPrivateDriverData;
   UINT PrivateDriverDataSize;
   HANDLE hResource;             /* 运行时资源句柄；本后端恒 NULL（设备分配） */
   D3DKMT_HANDLE hKMResource;
   UINT NumAllocations;
   D3DDDI_ALLOCATIONINFO2 *pAllocationInfo2;   /* in/out：hAllocation 写回数组 */
} D3DDDICB_ALLOCATE;

typedef struct _D3DDDICB_DEALLOCATE2 {                /*  */
   HANDLE hResource;              /* NULL = 按句柄表销毁；自有导入 BO 填 hRTResource */
   UINT NumAllocations;
   const D3DKMT_HANDLE *HandleList;
   D3DDDICB_DESTROYALLOCATION2FLAGS Flags;
} D3DDDICB_DEALLOCATE2;

typedef struct _D3DDDICB_LOCK2 {                      /*  */
   D3DKMT_HANDLE hAllocation;
   D3DDDICB_LOCK2FLAGS Flags;
   PVOID pData;                   /* out */
} D3DDDICB_LOCK2;

typedef struct _D3DDDICB_UNLOCK2 {                    /*  */
   D3DKMT_HANDLE hAllocation;
} D3DDDICB_UNLOCK2;

typedef struct _D3DDDICB_CREATEPAGINGQUEUE {          /*  */
   D3DDDI_PAGINGQUEUE_PRIORITY Priority;
   D3DKMT_HANDLE hPagingQueue;    /* out */
   D3DKMT_HANDLE hSyncObject;     /* out */
   VOID *FenceValueCPUVirtualAddress;   /* out */
   UINT PhysicalAdapterIndex;
} D3DDDICB_CREATEPAGINGQUEUE;

typedef struct _D3DDDICB_FREEGPUVIRTUALADDRESS {      /*  */
   D3DGPU_VIRTUAL_ADDRESS BaseAddress;
   D3DGPU_SIZE_T Size;
} D3DDDICB_FREEGPUVIRTUALADDRESS;

/* 页表更新的参数，照 d3dumddi.h 的 D3DDDICB_UPDATEGPUVIRTUALADDRESS 逐成员
 * 誊写（hContext 是运行时上下文句柄，指针宽）。 */
typedef struct _D3DDDICB_UPDATEGPUVIRTUALADDRESS {
   HANDLE hContext;                                    /* 运行时上下文句柄（指针宽） */
   D3DKMT_HANDLE hFenceObject;
   UINT NumOperations;
   D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION *Operations;
   UINT Reserved0;
   UINT64 Reserved1;
   UINT64 FenceValue;
   union {
      struct {
         UINT DoNotWait : 1;
         UINT Reserved : 31;
      };
      UINT Value;
   } Flags;
} D3DDDICB_UPDATEGPUVIRTUALADDRESS;

typedef struct _D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 {  /*  */
   D3DDDI_SYNCHRONIZATIONOBJECTINFO2 Info;   /* in/out：CPU VA 在联合体内写回 */
   D3DKMT_HANDLE hSyncObject;                /* out */
} D3DDDICB_CREATESYNCHRONIZATIONOBJECT2;

typedef struct _D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT {  /*  */
   D3DKMT_HANDLE hSyncObject;
} D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT;

typedef struct _D3DDDICB_EVICT {                        /*  */
   UINT NumAllocations;
   CONST D3DKMT_HANDLE *AllocationList;
   D3DDDI_EVICT_FLAGS Flags;
   UINT64 NumBytesToTrim;              /* out：还要让出多少字节才能满足新预算 */
} D3DDDICB_EVICT;

typedef struct D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMCPU {  /*  */
   UINT ObjectCount;
   const D3DKMT_HANDLE *ObjectHandleArray;
   const UINT64 *FenceValueArray;
} D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMCPU;

typedef struct D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU {  /*  */
   UINT ObjectCount;
   const D3DKMT_HANDLE *ObjectHandleArray;
   const UINT64 *FenceValueArray;
   HANDLE hAsyncEvent;
   D3DDDI_WAITFORSYNCHRONIZATIONOBJECTFROMCPU_FLAGS Flags;
} D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU;

typedef struct D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU {   /*  */
   HANDLE hContext;               /* 运行时上下文句柄（指针宽） */
   UINT ObjectCount;
   const D3DKMT_HANDLE *ObjectHandleArray;
   union {                        /* WDK 此处是 64 B 联合（MonitoredFenceValueArray /
                                   * FenceValue / Reserved[8]）。rk3588gpu-win：照誊
                                   * 联合——UINT64 成员使它 8 字节对齐，32 位 x86 上
                                   * 在偏移 16；指针单独誊会落在 12（运行时读到 0）。
                                   * 64 位两档偏移 24、总长 88 不变 */
      const UINT64 *MonitoredFenceValueArray;
      UINT64 reserved_tail[8];
   };
} D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU;

typedef struct D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU {   /* （一版：
                                                                * 回调表成员仍在，本传输
                                                                * 不再调用） */
   HANDLE hContext;
   UINT ObjectCount;
   const D3DKMT_HANDLE *ObjectHandleArray;
   union {                        /* WDK 尾部联合（Reserved[8]）同上 */
      const UINT64 *MonitoredFenceValueArray;
      UINT64 reserved_tail[8];
   };
} D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU;

typedef struct D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 {  /*  */
   UINT ObjectCount;
   const D3DKMT_HANDLE *ObjectHandleArray;
   D3DDDICB_SIGNALFLAGS Flags;    /* 二版结构才带 Flags（AllowFenceRewind） */
   ULONG BroadcastContextCount;
   const HANDLE *BroadcastContextArray;   /* 元素指针宽；运行时上下文另用一个元素数组填 */
   union {                        /* WDK 尾部联合（FenceValue / CpuEventHandle /
                                   * MonitoredFenceValueArray / Reserved[8]）同上：
                                   * UINT64 成员使联合 8 字节对齐 */
      const UINT64 *MonitoredFenceValueArray;
      UINT64 reserved_tail[8];
   };
} D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2;

typedef struct _D3DDDICB_ESCAPE {                     /*  */
   HANDLE hDevice;                /* 运行时设备句柄：KMD 按它定位 */
   D3DDDI_ESCAPEFLAGS Flags;
   VOID *pPrivateDriverData;
   UINT PrivateDriverDataSize;
   HANDLE hContext;               /* 运行时上下文句柄；无上下文 NULL */
} D3DDDICB_ESCAPE;

typedef struct _D3DDDICB_CREATECONTEXTVIRTUAL {       /*  */
   UINT NodeOrdinal;
   UINT EngineAffinity;
   D3DDDI_CREATECONTEXTFLAGS Flags;
   VOID *pPrivateDriverData;
   UINT PrivateDriverDataSize;
   HANDLE hContext;               /* out：运行时句柄（指针宽） */
} D3DDDICB_CREATECONTEXTVIRTUAL;

typedef struct _D3DDDICB_DESTROYCONTEXT {             /*  */
   HANDLE hContext;
} D3DDDICB_DESTROYCONTEXT;

typedef struct _D3DDDICB_SUBMITCOMMANDFLAGS {         /*  */
   union {
      struct {
         UINT NullRendering : 1;
         UINT Reserved : 31;
      };
      UINT Value;
   };
} D3DDDICB_SUBMITCOMMANDFLAGS;

/* 标记日志类型的取值 [SDK: um/d3dumddi.h]。本文件不 include
 * d3dumddi.h（它只编进 -D3d10umd 档），按 WDK 誊写一份 */
typedef enum _D3DDDI_MARKERLOGTYPE {
   D3DDDIMLT_NONE = 0,
   D3DDDIMLT_PROFILE = 1,
   D3DDDIMLT_FT_PROFILE = 2,
   D3DDDIMLT_BATCHED = 3,
} D3DDDI_MARKERLOGTYPE;

/* 批量标记的一项 [SDK: um/d3dumddi.h]，与 pan_wddm_markers.h 的
 * struct pan_wddm_batched_marker 同布局（大小与偏移两处各核一次） */
typedef struct _D3DDDI_BATCHEDMARKERDATA {            /*  */
   HANDLE hRTCommandListHandle;
   UINT FirstAPISequenceNumberHigh;
   UINT CompletedAPISequenceNumberLowSize;
   CONST UINT *pCompletedAPISequenceNumberLow;
} D3DDDI_BATCHEDMARKERDATA;

typedef struct _D3DDDICB_SUBMITCOMMAND {              /*  */
   D3DGPU_VIRTUAL_ADDRESS Commands;
   UINT CommandLength;
   D3DDDICB_SUBMITCOMMANDFLAGS Flags;
   UINT BroadcastContextCount;
   HANDLE BroadcastContext[D3DDDI_MAX_BROADCAST_CONTEXT];
   VOID *pPrivateDriverData;
   UINT PrivateDriverDataSize;
   UINT NumPrimaries;
   D3DKMT_HANDLE WrittenPrimaries[D3DDDI_MAX_WRITTEN_PRIMARIES];
   D3DDDI_MARKERLOGTYPE MarkerLogType;                /*  */
   UINT RenderCBSequence;                             /*  */
   union {                                            /* ：D3D9/11 的
                                                        * 序号数组或批量项个数 */
      struct {
         UINT FirstAPISequenceNumberHigh;
         UINT CompletedAPISequenceNumberLow0Size;
         UINT CompletedAPISequenceNumberLow1Size;
         UINT BegunAPISequenceNumberLow0Size;
         UINT BegunAPISequenceNumberLow1Size;
      };
      UINT BatchedMarkerDataCount;
   };
   union {                                            /* ：四个低位数组
                                                        * 或批量项数组 */
      struct {
         CONST UINT *pCompletedAPISequenceNumberLow0;
         CONST UINT *pCompletedAPISequenceNumberLow1;
         CONST UINT *pBegunAPISequenceNumberLow0;
         CONST UINT *pBegunAPISequenceNumberLow1;
      };
      CONST D3DDDI_BATCHEDMARKERDATA *pBatchedMarkerData;
   };
   UINT Reserved;                                     /*  */
   UINT NumHistoryBuffers;                            /*  */
   D3DKMT_HANDLE *HistoryBufferArray;                 /*  */
   void *pReserved;      /* ：接口版本大于 WDDM2_1_2 时的成员；恰为
                         * WDDM2_1_2 时是 HANDLE hSyncToken，同为指针宽 */
} D3DDDICB_SUBMITCOMMAND;

/* SUBMITCOMMAND 标记与历史缓冲字段的偏移，按 WDK
 * 1 的 um/d3dumddi.h 核。64 位（x64、ARM64）与 32 位
 * （x86）的布局不同，各写一组 */
#if defined(_WIN64) || defined(__x86_64__) || defined(__aarch64__)
static_assert(offsetof(D3DDDICB_SUBMITCOMMAND, MarkerLogType) == 616,
              "SUBMITCOMMAND.MarkerLogType 的偏移不对");
static_assert(offsetof(D3DDDICB_SUBMITCOMMAND, RenderCBSequence) == 620,
              "SUBMITCOMMAND.RenderCBSequence 的偏移不对");
static_assert(offsetof(D3DDDICB_SUBMITCOMMAND, BatchedMarkerDataCount) == 624,
              "SUBMITCOMMAND.BatchedMarkerDataCount 的偏移不对");
static_assert(offsetof(D3DDDICB_SUBMITCOMMAND, pBatchedMarkerData) == 648,
              "SUBMITCOMMAND.pBatchedMarkerData 的偏移不对");
static_assert(offsetof(D3DDDICB_SUBMITCOMMAND, Reserved) == 680,
              "SUBMITCOMMAND.Reserved 的偏移不对");
static_assert(offsetof(D3DDDICB_SUBMITCOMMAND, NumHistoryBuffers) == 684,
              "SUBMITCOMMAND.NumHistoryBuffers 的偏移不对");
static_assert(offsetof(D3DDDICB_SUBMITCOMMAND, HistoryBufferArray) == 688,
              "SUBMITCOMMAND.HistoryBufferArray 的偏移不对");
static_assert(offsetof(D3DDDICB_SUBMITCOMMAND, pReserved) == 696,
              "SUBMITCOMMAND.pReserved 的偏移不对");
static_assert(sizeof(D3DDDICB_SUBMITCOMMAND) == 704,
              "SUBMITCOMMAND 的大小不对（64 位）");
#else
static_assert(offsetof(D3DDDICB_SUBMITCOMMAND, MarkerLogType) == 352,
              "SUBMITCOMMAND.MarkerLogType 的偏移不对");
static_assert(offsetof(D3DDDICB_SUBMITCOMMAND, RenderCBSequence) == 356,
              "SUBMITCOMMAND.RenderCBSequence 的偏移不对");
static_assert(offsetof(D3DDDICB_SUBMITCOMMAND, BatchedMarkerDataCount) == 360,
              "SUBMITCOMMAND.BatchedMarkerDataCount 的偏移不对");
static_assert(offsetof(D3DDDICB_SUBMITCOMMAND, pBatchedMarkerData) == 380,
              "SUBMITCOMMAND.pBatchedMarkerData 的偏移不对");
static_assert(offsetof(D3DDDICB_SUBMITCOMMAND, Reserved) == 396,
              "SUBMITCOMMAND.Reserved 的偏移不对");
static_assert(offsetof(D3DDDICB_SUBMITCOMMAND, NumHistoryBuffers) == 400,
              "SUBMITCOMMAND.NumHistoryBuffers 的偏移不对");
static_assert(offsetof(D3DDDICB_SUBMITCOMMAND, HistoryBufferArray) == 404,
              "SUBMITCOMMAND.HistoryBufferArray 的偏移不对");
static_assert(offsetof(D3DDDICB_SUBMITCOMMAND, pReserved) == 408,
              "SUBMITCOMMAND.pReserved 的偏移不对");
static_assert(sizeof(D3DDDICB_SUBMITCOMMAND) == 416,
              "SUBMITCOMMAND 的大小不对（32 位）");
#endif

static_assert(sizeof(D3DDDI_BATCHEDMARKERDATA) ==
              (sizeof(void *) == 8 ? 24 : 16),
              "D3DDDI_BATCHEDMARKERDATA 的大小不对");
static_assert(offsetof(D3DDDI_BATCHEDMARKERDATA,
                       pCompletedAPISequenceNumberLow) ==
              (sizeof(void *) == 8 ? 16 : 12),
              "D3DDDI_BATCHEDMARKERDATA 低位数组的偏移不对");

typedef struct _D3DDDICB_QUERYADAPTERINFO {           /*  */
   VOID *pPrivateDriverData;
   UINT PrivateDriverDataSize;
} D3DDDICB_QUERYADAPTERINFO;

/* ---- 硬件队列：结构与 d3dumddi.h 逐成员誊写，队列句柄
 *      是指针宽 HANDLE（KMT 侧的 D3DKMT_* 结构里是 32 位，由传输前置/后置搬运） ---- */

typedef struct _D3DDDICB_CREATEHWQUEUE {              /*  */
   HANDLE hHwContext;                                 /* 运行时上下文句柄 */
   D3DDDI_CREATEHWQUEUEFLAGS Flags;
   UINT PrivateDriverDataSize;
   VOID *pPrivateDriverData;
   HANDLE hHwQueue;                                   /* out */
   D3DKMT_HANDLE hHwQueueProgressFence;               /* out */
   VOID *HwQueueProgressFenceCPUVirtualAddress;       /* out */
   D3DGPU_VIRTUAL_ADDRESS HwQueueProgressFenceGPUVirtualAddress;  /* out */
} D3DDDICB_CREATEHWQUEUE;

typedef struct _D3DDDICB_DESTROYHWQUEUE {             /*  */
   HANDLE hHwQueue;
} D3DDDICB_DESTROYHWQUEUE;

typedef struct _D3DDDICB_SUBMITCOMMANDTOHWQUEUEFLAGS {  /*  */
   union {
      struct {
         UINT Reserved : 32;
      };
      UINT Value;
   };
} D3DDDICB_SUBMITCOMMANDTOHWQUEUEFLAGS;

typedef struct _D3DDDICB_SUBMITCOMMANDTOHWQUEUE {     /*  */
   HANDLE hHwQueue;
   UINT64 HwQueueProgressFenceId;
   D3DGPU_VIRTUAL_ADDRESS Commands;
   UINT CommandLength;
   D3DDDICB_SUBMITCOMMANDTOHWQUEUEFLAGS Flags;
   UINT PrivateDriverDataSize;
   VOID *pPrivateDriverData;
   UINT NumPrimaries;
   const D3DKMT_HANDLE *WrittenPrimaries;
} D3DDDICB_SUBMITCOMMANDTOHWQUEUE;

typedef struct _D3DDDICB_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE {  /*  */
   HANDLE hHwQueue;
   UINT ObjectCount;
   const D3DKMT_HANDLE *ObjectHandleArray;
   const UINT64 *FenceValueArray;
} D3DDDICB_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE;

typedef struct _D3DDDICB_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE {   /*  */
   D3DDDICB_SIGNALFLAGS Flags;
   ULONG BroadcastHwQueueCount;
   const HANDLE *BroadcastHwQueueArray;
   UINT ObjectCount;
   const D3DKMT_HANDLE *ObjectHandleArray;
   const UINT64 *FenceValueArray;
} D3DDDICB_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE;

/* ---- 让出与收回的参数（五个结构全誊，新旧回调各一套） ---- */

typedef struct _D3DDDICB_OFFERALLOCATIONS {           /* （WIN8 块） */
   const HANDLE *pResources;
   const D3DKMT_HANDLE *HandleList;
   UINT NumAllocations;
   D3DDDI_OFFER_PRIORITY Priority;
} D3DDDICB_OFFERALLOCATIONS;

typedef struct _D3DDDICB_RECLAIMALLOCATIONS {         /*  */
   const HANDLE *pResources;
   const D3DKMT_HANDLE *HandleList;
   BOOL *pDiscarded;              /* out：TRUE = 内容已丢弃 */
   UINT NumAllocations;
} D3DDDICB_RECLAIMALLOCATIONS;

typedef struct _D3DDDICB_RECLAIMALLOCATIONS2 {        /* （WDDM2_0 块） */
   D3DKMT_HANDLE PagingQueue;     /* in：换入用的分页队列 */
   UINT NumAllocations;
   const HANDLE *pResources;
   const D3DKMT_HANDLE *HandleList;
   BOOL *pDiscarded;              /* out（二态，不是结果枚举） */
   UINT64 PagingFenceValue;       /* out：提交引用它的工作前要等的分页 fence */
} D3DDDICB_RECLAIMALLOCATIONS2;

typedef struct D3DDDICB_OFFERALLOCATIONS2 {           /* （WDDM2_1_1 块） */
   const HANDLE *pResources;
   const D3DKMT_HANDLE *HandleList;
   UINT NumAllocations;
   D3DDDI_OFFER_PRIORITY Priority;
   D3DDDI_OFFER_FLAGS Flags;      /* AllowDecommit；没有 OfferImmediately 位 */
} D3DDDICB_OFFERALLOCATIONS2;

typedef struct _D3DDDICB_RECLAIMALLOCATIONS3 {        /* （WDDM2_1_2 块） */
   D3DKMT_HANDLE PagingQueue;
   UINT NumAllocations;
   const HANDLE *pResources;
   const D3DKMT_HANDLE *HandleList;
   D3DDDI_RECLAIM_RESULT *pResults;   /* out：OK / DISCARDED / NOT_COMMITTED 三态 */
   UINT64 PagingFenceValue;
} D3DDDICB_RECLAIMALLOCATIONS3;

/* ---- 回调签名（誊写自 d3dumddi.h 的 PFND3DDDI_*CB，:4303-4421；HRESULT 返回、
 *      首参 = 运行时句柄（hRTDevice；Escape 是 hRTAdapter）。本传输用到的设备
 *      回调（含 D3D12 传输也经本传输调用的 pfnReserveGpuVirtualAddressCb，
 *      与 1 个适配器回调都给真实签名，其余成员占位 ---- */
#define RT_PFN(name, param_type) \
   typedef HRESULT (APIENTRY CALLBACK *rt_pfn_##name)(HANDLE, param_type *);

RT_PFN(allocate_cb, D3DDDICB_ALLOCATE)                          /*  */
RT_PFN(deallocate2_cb, const D3DDDICB_DEALLOCATE2)              /*  */
RT_PFN(lock2_cb, D3DDDICB_LOCK2)                                /*  */
RT_PFN(unlock2_cb, const D3DDDICB_UNLOCK2)                      /*  */
RT_PFN(escape_cb, const D3DDDICB_ESCAPE)                        /*  */
RT_PFN(destroy_context_cb, const D3DDDICB_DESTROYCONTEXT)       /*  */
RT_PFN(create_sync2_cb, D3DDDICB_CREATESYNCHRONIZATIONOBJECT2)  /*  */
RT_PFN(destroy_sync_cb, const D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT) /*  */
RT_PFN(wait_sync_cpu_cb, const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU) /*  */
RT_PFN(signal_sync_cpu_cb, const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMCPU) /*  */
RT_PFN(wait_sync_gpu_cb, const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU)  /*  */
RT_PFN(signal_sync_gpu_cb, const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU) /*  */
RT_PFN(signal_sync_gpu2_cb, const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2) /*  */
RT_PFN(create_paging_queue_cb, D3DDDICB_CREATEPAGINGQUEUE)      /*  */
RT_PFN(destroy_paging_queue_cb, const D3DDDI_DESTROYPAGINGQUEUE) /*  */
RT_PFN(reserve_gpuva_cb, D3DDDI_RESERVEGPUVIRTUALADDRESS)        /*  */
RT_PFN(map_gpuva_cb, D3DDDI_MAPGPUVIRTUALADDRESS)               /*  */
RT_PFN(free_gpuva_cb, const D3DDDICB_FREEGPUVIRTUALADDRESS)     /*  */
RT_PFN(update_gpuva_cb, D3DDDICB_UPDATEGPUVIRTUALADDRESS)       /* pfnUpdateGpuVirtualAddressCb */
RT_PFN(make_resident_cb, D3DDDI_MAKERESIDENT)                   /*  */
RT_PFN(evict_cb, D3DDDICB_EVICT)                                /*  */
RT_PFN(create_context_virtual_cb, D3DDDICB_CREATECONTEXTVIRTUAL) /*  */
RT_PFN(submit_command_cb, const D3DDDICB_SUBMITCOMMAND)         /*  */
RT_PFN(query_adapter_info_cb, const D3DDDICB_QUERYADAPTERINFO)  /*  */
/* 让出与收回：旧回调两个 + WDDM2_0 的 Reclaim2 + WDDM2_1 的两个 */
RT_PFN(offer_allocations_cb, const D3DDDICB_OFFERALLOCATIONS)      /*  */
RT_PFN(reclaim_allocations_cb, const D3DDDICB_RECLAIMALLOCATIONS)  /*  */
RT_PFN(reclaim_allocations2_cb, D3DDDICB_RECLAIMALLOCATIONS2)      /*  */
RT_PFN(offer_allocations2_cb, const D3DDDICB_OFFERALLOCATIONS2)    /*  */
RT_PFN(reclaim_allocations3_cb, D3DDDICB_RECLAIMALLOCATIONS3)      /*  */
/* 硬件队列五项（UMC-KMOD-HWQ；WDDM 2.2.1）建队列入参是进出结构 */
RT_PFN(create_hw_queue_cb, D3DDDICB_CREATEHWQUEUE)                 /*  */
RT_PFN(destroy_hw_queue_cb, const D3DDDICB_DESTROYHWQUEUE)         /*  */
RT_PFN(submit_command_to_hw_queue_cb, const D3DDDICB_SUBMITCOMMANDTOHWQUEUE) /*  */
RT_PFN(submit_wait_sync_hwq_cb, const D3DDDICB_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE) /*  */
RT_PFN(submit_signal_sync_hwq_cb, const D3DDDICB_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE) /*  */

/* 占位成员（保偏移用，本传输不调）统一按 (HANDLE, void *) 存指针值 */
typedef HRESULT (APIENTRY CALLBACK *rt_pfn_unused_cb)(HANDLE, void *);

/* ---- 运行时回调表前缀（誊写自 WDK d3dumddi.h / ；只誊
 *      到 WDDM2_0 块尾，只读前缀内成员（布局约定见文件头注）。用到的成员用
 *      上面的真实签名，其余占位 ---- */
typedef struct D3DDDI_DEVICECALLBACKS {
   rt_pfn_allocate_cb pfnAllocateCb;                  /*  */
   rt_pfn_unused_cb pfnDeallocateCb;
   rt_pfn_unused_cb pfnSetPriorityCb;
   rt_pfn_unused_cb pfnQueryResidencyCb;
   rt_pfn_unused_cb pfnSetDisplayModeCb;
   rt_pfn_unused_cb pfnPresentCb;
   rt_pfn_unused_cb pfnRenderCb;
   rt_pfn_unused_cb pfnLockCb;
   rt_pfn_unused_cb pfnUnlockCb;
   rt_pfn_escape_cb pfnEscapeCb;                      /*  首参 hRTAdapter */
   rt_pfn_unused_cb pfnCreateOverlayCb;
   rt_pfn_unused_cb pfnUpdateOverlayCb;
   rt_pfn_unused_cb pfnFlipOverlayCb;
   rt_pfn_unused_cb pfnDestroyOverlayCb;
   rt_pfn_unused_cb pfnCreateContextCb;
   rt_pfn_destroy_context_cb pfnDestroyContextCb;     /*  */
   rt_pfn_unused_cb pfnCreateSynchronizationObjectCb;
   rt_pfn_destroy_sync_cb pfnDestroySynchronizationObjectCb;  /*  */
   rt_pfn_unused_cb pfnWaitForSynchronizationObjectCb;
   rt_pfn_unused_cb pfnSignalSynchronizationObjectCb;
   rt_pfn_unused_cb pfnSetAsyncCallbacksCb;
   rt_pfn_unused_cb pfnSetDisplayPrivateDriverFormatCb;
   rt_pfn_offer_allocations_cb pfnOfferAllocationsCb;  /* WIN8 块起  */
   rt_pfn_reclaim_allocations_cb pfnReclaimAllocationsCb;   /*  */
   rt_pfn_create_sync2_cb pfnCreateSynchronizationObject2Cb;  /*  */
   rt_pfn_unused_cb pfnWaitForSynchronizationObject2Cb;
   rt_pfn_unused_cb pfnSignalSynchronizationObject2Cb;
   rt_pfn_unused_cb pfnPresentMultiPlaneOverlayCb;
   rt_pfn_unused_cb pfnLogUMDMarkerCb;                /* WDDM1_3 块  */
   rt_pfn_make_resident_cb pfnMakeResidentCb;         /* WDDM2_0 块起  */
   rt_pfn_evict_cb pfnEvictCb;                        /* WDDM2_0 块  */
   rt_pfn_wait_sync_cpu_cb pfnWaitForSynchronizationObjectFromCpuCb;  /*  */
   rt_pfn_signal_sync_cpu_cb pfnSignalSynchronizationObjectFromCpuCb; /*  */
   rt_pfn_wait_sync_gpu_cb pfnWaitForSynchronizationObjectFromGpuCb;  /*  */
   rt_pfn_signal_sync_gpu_cb pfnSignalSynchronizationObjectFromGpuCb; /*  */
   rt_pfn_create_paging_queue_cb pfnCreatePagingQueueCb;        /*  */
   rt_pfn_destroy_paging_queue_cb pfnDestroyPagingQueueCb;      /*  */
   rt_pfn_lock2_cb pfnLock2Cb;                        /*  */
   rt_pfn_unlock2_cb pfnUnlock2Cb;                    /*  */
   rt_pfn_unused_cb pfnInvalidateCacheCb;
   rt_pfn_reserve_gpuva_cb pfnReserveGpuVirtualAddressCb;  /*  */
   rt_pfn_map_gpuva_cb pfnMapGpuVirtualAddressCb;     /*  */
   rt_pfn_free_gpuva_cb pfnFreeGpuVirtualAddressCb;   /*  */
   rt_pfn_update_gpuva_cb pfnUpdateGpuVirtualAddressCb;  /* pfnUpdateGpuVirtualAddressCb */
   rt_pfn_create_context_virtual_cb pfnCreateContextVirtualCb;  /*  */
   rt_pfn_submit_command_cb pfnSubmitCommandCb;       /*  */
   rt_pfn_deallocate2_cb pfnDeallocate2Cb;            /*  */
   rt_pfn_signal_sync_gpu2_cb pfnSignalSynchronizationObjectFromGpu2Cb;  /*  */
   rt_pfn_reclaim_allocations2_cb pfnReclaimAllocations2Cb;  /*  */
   rt_pfn_unused_cb pfnGetResourcePresentPrivateDriverDataCb;  /* WDDM2_0 块尾 */
   /* WDDM2_1_1 块与 WDDM2_1_2 块的前三项：本传输按
    * 前缀读，运行时接口版本低于 WDDM2_1_2 时这些槽位不存在（文件头注） */
   rt_pfn_unused_cb pfnUpdateAllocationPropertyCb;    /*  */
   rt_pfn_offer_allocations2_cb pfnOfferAllocations2Cb;    /*  */
   rt_pfn_reclaim_allocations3_cb pfnReclaimAllocations3Cb;  /*  */
   /* WDDM2_1_2 块尾与 WDDM2_1_3 块硬件队列成员之前的两项，
    * 缺了它们后面所有成员的偏移都错位（reference.md 的"回调表的位置"） */
   rt_pfn_unused_cb pfnAcquireResourceCb;             /*  */
   rt_pfn_unused_cb pfnReleaseResourceCb;             /*  */
   /* WDDM2_2_1 块建拆硬件上下文两项本后端不调（D3DKMTCreateHwContext
    * 是常量桩），只占位 */
   rt_pfn_unused_cb pfnCreateHwContextCb;             /*  */
   rt_pfn_unused_cb pfnDestroyHwContextCb;            /*  */
   rt_pfn_create_hw_queue_cb pfnCreateHwQueueCb;      /*  */
   rt_pfn_destroy_hw_queue_cb pfnDestroyHwQueueCb;    /*  */
   rt_pfn_submit_command_to_hw_queue_cb pfnSubmitCommandToHwQueueCb;      /*  */
   rt_pfn_submit_wait_sync_hwq_cb pfnSubmitWaitForSyncObjectsToHwQueueCb; /*  */
   rt_pfn_submit_signal_sync_hwq_cb pfnSubmitSignalSyncObjectsToHwQueueCb;/*  */
   /* WDDM2_4_2 / WDDM2_5_2 块呈现由 d3d10umd 前端直接读它自己的
    * 回调表副本，本传输不调，只占位以补齐前缀 */
   rt_pfn_unused_cb pfnSubmitPresentBltToHwQueueCb;   /*  */
   rt_pfn_unused_cb pfnSubmitPresentToHwQueueCb;      /*  */
} D3DDDI_DEVICECALLBACKS;

/* 成员序号：D3D9 前端按序号收回调副本（D3D9FuncTable.h 的 RT_CALLBACK_COUNT、
 * RT_CALLBACK_HWQ_COUNT、RT_CALLBACK_CAP），三处要与这张誊写表一致 */
static_assert(offsetof(D3DDDI_DEVICECALLBACKS, pfnReclaimAllocations3Cb) ==
                 52 * sizeof(void *),
              "D3D9 RT_CALLBACK_COUNT is 53");
static_assert(offsetof(D3DDDI_DEVICECALLBACKS,
                       pfnSubmitSignalSyncObjectsToHwQueueCb) ==
                 61 * sizeof(void *),
              "D3D9 RT_CALLBACK_HWQ_COUNT is 62");
static_assert(sizeof(D3DDDI_DEVICECALLBACKS) == 64 * sizeof(void *),
              "D3D9 RT_CALLBACK_CAP is 64");

typedef struct D3DDDI_ADAPTERCALLBACKS {              /*  前缀 */
   rt_pfn_query_adapter_info_cb pfnQueryAdapterInfoCb;  /*  首参 hRTAdapter */
} D3DDDI_ADAPTERCALLBACKS;

/* ---- 传输上下文：运行时句柄 + 回调表 + 组句柄映射（选型：
 *      group API 对外 uint32_t 组句柄（pan_wddm_kmod.h），回调侧上下文句柄是
 *      指针宽 HANDLE——在传输内做 32 位 id ↔ HANDLE 映射，而不是加宽 group
 *      API：加宽要动 panvk 与  的每个调用点（PanVK 行为不许动），映射只
 *      活在本传输里；组数 = 队列数量级，64 槽线性查足够。id = 槽下标 + 1，
 *      恒非 0（0 保持"无上下文"约定，escape 的 hcontext==0 → NULL） ---- */
#define PAN_WDDM_RT_MAX_CONTEXTS   64

struct pan_wddm_xport_rt {
   HANDLE h_rt_adapter;    /* pfnEscapeCb 首参 */
   HANDLE h_rt_device;     /* 其余回调首参；D3DDDICB_ESCAPE.hDevice 也填它 */
   const D3DDDI_DEVICECALLBACKS *kt;
   const D3DDDI_ADAPTERCALLBACKS *adapter;    /* 可 NULL：只有 QAI 用 */
   struct pan_kmod_dev *dev;   /* ：呈现按组记录取队列；设备拆除时清空 */
   simple_mtx_t lock;      /* 组句柄映射的锁（提交可多线程并发） */
   /* 正在调运行时呈现回调的次选呈现个数，rt_devs_lock 保护。拆除设备时摘掉
    * 登记之后等它归零，dev 才可以释放 */
   uint32_t presents_in_flight;
   HANDLE ctx_handles[PAN_WDDM_RT_MAX_CONTEXTS];   /* NULL = 空槽 */
};

/* D3D 前端的呈现只拿得到运行时上下文 HANDLE（panfrost 桥给
 * 值），没有 kmod dev。这里按进程登记传输上下文，再由上下文 HANDLE 反查
 * 所属设备与组号。登记在建设备成功后，设备拆除时摘掉（清 dev 指针）。 */
#define PAN_WDDM_RT_MAX_DEVS   16
static struct pan_wddm_xport_rt *rt_devs[PAN_WDDM_RT_MAX_DEVS];
/* 登记表的锁。锁内只查找与登记，不调运行时的回调：它是进程内所有 D3D 设备
 * 共用的，回调在锁内阻塞会把别的设备的呈现查找、登记与拆除都排在后面。
 * rt_devs_idle 在某个设备的 presents_in_flight 降到 0 时广播。mtx_t 没有静态
 * 初始化写法，第一次用时经 call_once 建立 */
static mtx_t rt_devs_lock;
static cnd_t rt_devs_idle;
static once_flag rt_devs_once = ONCE_FLAG_INIT;

static void
rt_devs_init(void)
{
   mtx_init(&rt_devs_lock, mtx_plain);
   cnd_init(&rt_devs_idle);
}

static void
rt_devs_lock_take(void)
{
   call_once(&rt_devs_once, rt_devs_init);
   mtx_lock(&rt_devs_lock);
}
/* 登记表满的原因只写第一次，之后只计数 */
static unsigned rt_devs_full_logs;

static void
rt_devs_add(struct pan_wddm_xport_rt *rt)
{
   bool added = false;

   rt_devs_lock_take();
   for (uint32_t i = 0; i < PAN_WDDM_RT_MAX_DEVS; i++) {
      if (!rt_devs[i]) {
         rt_devs[i] = rt;
         added = true;
         break;
      }
   }
   mtx_unlock(&rt_devs_lock);

   if (!added && ++rt_devs_full_logs == 1)
      mesa_loge("pan_wddm_xport_d3dddi: device registration table is full "
                "(device %p, capacity %u); present falls back to pfnPresentCb",
                (void *)rt, PAN_WDDM_RT_MAX_DEVS);
}

/* 摘掉登记之后查找就找不到这个设备，不会再有新的次选呈现；再等已经开始的
 * 次选呈现返回，dev 在本函数返回之后才可以释放 */
static void
rt_devs_remove(struct pan_wddm_xport_rt *rt)
{
   rt_devs_lock_take();
   for (uint32_t i = 0; i < PAN_WDDM_RT_MAX_DEVS; i++) {
      if (rt_devs[i] == rt) {
         rt_devs[i] = NULL;
         break;
      }
   }
   while (rt->presents_in_flight > 0)
      cnd_wait(&rt_devs_idle, &rt_devs_lock);
   rt->dev = NULL;
   mtx_unlock(&rt_devs_lock);
}

/* 返回码折算（唯一一处）回调回 HRESULT，消费文件按 NTSTATUS 分支。
 * E_PENDING → STATUS_PENDING
 *
 * E_INVALIDARG → INVALID_PARAMETER、D3DDDIERR_DEVICEREMOVED
 * （0x88760870，[SDK: um/d3dumddi.h]）→ STATUS_DEVICE_REMOVED
 * （各 Cb 页 Return value 列了这两个）；DXGI_ERROR_DEVICE_REMOVED（0x887A0005，
 * [SDK: shared/winerror.h]）同样折成 STATUS_DEVICE_REMOVED（0xC00002B6，
 * [SDK: shared/ntstatus.h]）[推断]：两者都表示设备已移除，只是取自 D3DDDI 与
 * DXGI 两个错误码族；设备已移除不进 4 GiB 以下的退路、也不再试下一窗，必须按
 * 设备移除认出来。DXGI 的另外三个移除码 DXGI_ERROR_DEVICE_HUNG（0x887A0006）、
 * _DEVICE_RESET（0x887A0007）、_DRIVER_INTERNAL_ERROR（0x887A0020）的说明是"GPU
 * 不再响应命令"与"驱动状态已不可信，应用不应继续" [SDK: shared/winerror.h 各码的
 * MessageText]，同样折成 STATUS_DEVICE_REMOVED，与 D3D12 传输的核心层一侧
 * （d12_hr_to_nt）一致。
 * E_ACCESSDENIED → ACCESS_DENIED [推断]——
 * 运行时把内核 ACCESS_DENIED 折成哪个 HRESULT 没查到，
 * 按 HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED) 的常规编码 0x80070005 折；
 * 两种内存不足按 KMT 传输同一操作会回的 NTSTATUS 折：D3DDDIERR_OUTOFVIDEOMEMORY
 * （0x8876017C，[SDK: d3dumddi.h]）→ STATUS_GRAPHICS_NO_VIDEO_MEMORY
 * （0xC01E0100，[SDK: ntstatus.h]），E_OUTOFMEMORY → STATUS_NO_MEMORY
 * （0xC0000017，[SDK: ntstatus.h]）；E_FAIL → STATUS_UNSUCCESSFUL（0xC0000001）
 * [推断]：开发板实测，同一进程里按 BaseAddress 预留一段已被预留的 GPU 地址，
 * KMT 传输直接拿到 0xC0000001，回调传输拿到的是 E_FAIL，运行时把
 * STATUS_UNSUCCESSFUL 折成 E_FAIL；建 VM 的选址按 0xC0000001 判"区间不空闲"、
 * 改试下一窗。
 * 表里没有的失败码由各入口决定交回什么（rt_hr_to_nt 与
 * rt_reserve_gpu_virtual_address），原始 HRESULT 由 rt_hr_log_unlisted 写出。
 * 返回 true = 表里有，*out 为折后的值 */
static bool
rt_hr_listed(HRESULT hr, NTSTATUS *out)
{
   if (hr >= 0) {
      *out = (NTSTATUS)0;
      return true;
   }
   switch ((ULONG)(uintptr_t)hr) {
   case E_PENDING:
      *out = (NTSTATUS)0x00000103L;
      return true;
   case E_INVALIDARG:
      *out = (NTSTATUS)0xC000000DL;
      return true;
   case E_ACCESSDENIED:
      *out = (NTSTATUS)0xC0000022L;
      return true;
   case (ULONG)(uintptr_t)MAKE_HRESULT(1, 0x876, 2160):   /* D3DDDIERR_DEVICEREMOVED */
   case 0x887A0005UL:                                     /* DXGI_ERROR_DEVICE_REMOVED */
   case 0x887A0006UL:                                     /* DXGI_ERROR_DEVICE_HUNG */
   case 0x887A0007UL:                                     /* DXGI_ERROR_DEVICE_RESET */
   case 0x887A0020UL:                                     /* DXGI_ERROR_DRIVER_INTERNAL_ERROR */
      *out = (NTSTATUS)0xC00002B6L;
      return true;
   case (ULONG)(uintptr_t)MAKE_HRESULT(1, 0x876, 380):    /* D3DDDIERR_OUTOFVIDEOMEMORY */
      *out = (NTSTATUS)0xC01E0100L;
      return true;
   case E_OUTOFMEMORY:
      *out = (NTSTATUS)0xC0000017L;
      return true;
   case E_FAIL:
      *out = (NTSTATUS)0xC0000001L;
      return true;
   default:
      return false;
   }
}

/* 表里没有的 HRESULT：每个码只在第一次出现时写一行（原始值只在这里还看得到，
 * 调用方日志只有交回的 nt），同一个码再出现不写。最多记 RT_HR_UNLISTED_SLOTS 个
 * 不同的码；记满之后新出现的码每次都写、不登记：多写几行比吞掉原因更可查（与
 * pan_wddm_xport_d3d12.c 的 d12_hr_code_once 取舍相同）。进程内所有传输上下文
 * 共用这张表，登记用原子比较交换，几个线程同时遇到时不会写过表尾 */
#define RT_HR_UNLISTED_SLOTS 8u

static uint32_t rt_hr_unlisted_code[RT_HR_UNLISTED_SLOTS];

static bool
rt_hr_unlisted_first(HRESULT hr)
{
   const uint32_t code = (uint32_t)hr;

   for (uint32_t i = 0; i < RT_HR_UNLISTED_SLOTS; i++) {
      uint32_t cur = p_atomic_read(&rt_hr_unlisted_code[i]);

      /* 空位（0 不是失败码）先占；被别的线程抢先时按它占到的码再比一次 */
      if (cur == 0) {
         cur = p_atomic_cmpxchg(&rt_hr_unlisted_code[i], 0u, code);
         if (cur == 0)
            return true;
      }
      if (cur == code)
         return false;
   }
   return true;
}

static void
rt_hr_log_unlisted(HRESULT hr, const char *reported_as)
{
   if (rt_hr_unlisted_first(hr))
      mesa_loge("pan_wddm_xport_d3dddi: HRESULT 0x%08lX not mapped, "
                "reported as %s (later ones with the same code are not "
                "logged)", (unsigned long)(uint32_t)hr, reported_as);
}

/* 表里没有的失败码报 STATUS_UNSUCCESSFUL，消费方按"其它失败"处理 */
static NTSTATUS
rt_hr_to_nt(HRESULT hr)
{
   NTSTATUS nt;

   if (rt_hr_listed(hr, &nt))
      return nt;
   rt_hr_log_unlisted(hr, "STATUS_UNSUCCESSFUL");
   return (NTSTATUS)0xC0000001L;
}

/* 组句柄映射：登记（失败返回 0）/ 反查 / 注销。id = 槽下标 + 1 */
static uint32_t
rt_ctx_insert(struct pan_wddm_xport_rt *rt, HANDLE handle)
{
   uint32_t id = 0;

   simple_mtx_lock(&rt->lock);
   for (uint32_t i = 0; i < PAN_WDDM_RT_MAX_CONTEXTS; i++) {
      if (!rt->ctx_handles[i]) {
         rt->ctx_handles[i] = handle;
         id = i + 1;
         break;
      }
   }
   simple_mtx_unlock(&rt->lock);
   return id;
}

static HANDLE
rt_ctx_lookup(struct pan_wddm_xport_rt *rt, uint64_t hcontext)
{
   HANDLE handle = NULL;

   if (!hcontext || hcontext > PAN_WDDM_RT_MAX_CONTEXTS)
      return NULL;
   simple_mtx_lock(&rt->lock);
   handle = rt->ctx_handles[(uint32_t)hcontext - 1];
   simple_mtx_unlock(&rt->lock);
   return handle;
}

static void
rt_ctx_remove(struct pan_wddm_xport_rt *rt, uint64_t hcontext)
{
   if (!hcontext || hcontext > PAN_WDDM_RT_MAX_CONTEXTS)
      return;
   simple_mtx_lock(&rt->lock);
   rt->ctx_handles[(uint32_t)hcontext - 1] = NULL;
   simple_mtx_unlock(&rt->lock);
}

/* 运行时上下文 HANDLE → 32 位组 id（0 = 未登记）。呈现只有 HANDLE，按它反查 */
static uint32_t
rt_ctx_find(struct pan_wddm_xport_rt *rt, HANDLE handle)
{
   uint32_t id = 0;

   if (!handle)
      return 0;
   simple_mtx_lock(&rt->lock);
   for (uint32_t i = 0; i < PAN_WDDM_RT_MAX_CONTEXTS; i++) {
      if (rt->ctx_handles[i] == handle) {
         id = i + 1;
         break;
      }
   }
   simple_mtx_unlock(&rt->lock);
   return id;
}

/* 让出与收回的拒绝日志按原因计数：同一个原因只写第一次全文，之后只累加计数、
 * 不再写日志。计数不加锁——多线程下偶尔多写一行，
 * 不影响判读；逐次失败的数量由 kmod 层（计数器）出。 */
static unsigned rt_offer_prio_refusals;
static unsigned rt_offer_rsrc_refusals;
static unsigned rt_offer_missing_cb;
static unsigned rt_reclaim_rsrc_refusals;
static unsigned rt_reclaim_result_refusals;
static unsigned rt_reclaim_missing_cb;
static unsigned rt_reclaim_legacy_pending;

/* 第一次遇到该原因返回 true（调用方写全文），之后只计数 */
static bool
rt_log_now(unsigned *counter)
{
   return ++(*counter) == 1;
}

/* ---- xport 入口：D3DKMT 结构 → D3DDDICB 结构逐字段搬运，HRESULT 折算后返回
 *      NTSTATUS。args 里 KMT 侧的 hAdapter/hDevice 一律忽略（回调首参 =
 *      xctx 的运行时句柄）出参（CPU VA / 句柄 / fence 值）拷回。 */

static NTSTATUS
rt_query_adapter_info(void *ctx, D3DKMT_QUERYADAPTERINFO *args)
{
   struct pan_wddm_xport_rt *rt = ctx;
   D3DDDICB_QUERYADAPTERINFO q = {
      .pPrivateDriverData = args->pPrivateDriverData,
      .PrivateDriverDataSize = args->PrivateDriverDataSize,
   };

   /* Type 不搬：回调侧无该字段（= KMTQAITYPE_UMDRIVERPRIVATE 的专用回调），
    *  验收已注：只有 KMT 枚举路径用 QAI，本后端识别走它 */
   if (!rt->adapter || !rt->adapter->pfnQueryAdapterInfoCb)
      return (NTSTATUS)0xC0000002L;   /* STATUS_NOT_IMPLEMENTED */

   return rt_hr_to_nt(rt->adapter->pfnQueryAdapterInfoCb(rt->h_rt_adapter, &q));
}

static NTSTATUS
rt_create_allocation2(void *ctx, D3DKMT_CREATEALLOCATION *args)
{
   struct pan_wddm_xport_rt *rt = ctx;
   D3DDDICB_ALLOCATE a = {
      .pPrivateDriverData = args->pPrivateDriverData,
      .PrivateDriverDataSize = args->PrivateDriverDataSize,
      .NumAllocations = args->NumAllocations,
      .pAllocationInfo2 = args->pAllocationInfo2,
   };

   return rt_hr_to_nt(rt->kt->pfnAllocateCb(rt->h_rt_device, &a));
}

static NTSTATUS
rt_destroy_allocation2(void *ctx, D3DKMT_DESTROYALLOCATION2 *args,
                       uint64_t h_rt_resource)
{
   struct pan_wddm_xport_rt *rt = ctx;
   D3DDDICB_DEALLOCATE2 d;

   memset(&d, 0, sizeof(d));
   if (h_rt_resource) {
      /* rk3588gpu-win：按资源销毁（自有导入 BO，带 hRTResource 建的分配）
       * hResource 非 NULL 时运行时忽略 NumAllocations / HandleList
       *
       * 两成员留 0 / NULL。Flags 0：不用 AssumeNotInUse（VidMm 缺省等已排队
       * 命令运行完再毁， 不加 GPU 等待靠它）、不用 SynchronousDestroy */
      d.hResource = (HANDLE)(uintptr_t)h_rt_resource;
   } else {
      d.NumAllocations = args->AllocationCount;
      d.HandleList = args->phAllocationList;
      d.Flags = args->Flags;
   }

   return rt_hr_to_nt(rt->kt->pfnDeallocate2Cb(rt->h_rt_device, &d));
}

static NTSTATUS
rt_lock2(void *ctx, D3DKMT_LOCK2 *args)
{
   struct pan_wddm_xport_rt *rt = ctx;
   D3DDDICB_LOCK2 l = {
      .hAllocation = args->hAllocation,
      .Flags = args->Flags,
   };
   NTSTATUS nt = rt_hr_to_nt(rt->kt->pfnLock2Cb(rt->h_rt_device, &l));

   args->pData = l.pData;
   return nt;
}

static NTSTATUS
rt_unlock2(void *ctx, D3DKMT_UNLOCK2 *args)
{
   struct pan_wddm_xport_rt *rt = ctx;
   D3DDDICB_UNLOCK2 u = { .hAllocation = args->hAllocation };

   return rt_hr_to_nt(rt->kt->pfnUnlock2Cb(rt->h_rt_device, &u));
}

/* ---- 让出与收回。两个入口都只接按分配句柄的请求；拒绝时按
 *       写清对象、字段与取值 ---- */

/* 老回调的 pDiscarded（BOOL）借用调用方的结果数组：两者都是 4 字节 */
static_assert(sizeof(BOOL) == sizeof(D3DDDI_RECLAIM_RESULT),
              "BOOL 与 D3DDDI_RECLAIM_RESULT 不同宽");

/* 收回结果只认 0～2（OK / DISCARDED / NOT_COMMITTED）。越界的值按 DISCARDED
 * 处理：内容按无效对待，宁可让调用方重画，也不回读可能已失效的内容 */
static void
rt_reclaim_check_results(const D3DKMT_HANDLE *handles, uint32_t count,
                         D3DDDI_RECLAIM_RESULT *results)
{
   for (uint32_t i = 0; i < count; i++) {
      if ((unsigned)results[i] <= D3DDDI_RECLAIM_RESULT_NOT_COMMITTED)
         continue;
      if (rt_log_now(&rt_reclaim_result_refusals))
         mesa_loge("pan_wddm_xport_d3dddi: reclaim result out of range, "
                   "alloc=0x%x index=%u value=%d, treated as DISCARDED",
                   handles[i], i, (int)results[i]);
      results[i] = D3DDDI_RECLAIM_RESULT_DISCARDED;
   }
}

/* 老回调的 BOOL 数组折成三态结果：旧接口只有"丢弃 / 未丢弃"两态 */
static void
rt_reclaim_bools_to_results(uint32_t count, const BOOL *discarded,
                            D3DDDI_RECLAIM_RESULT *results)
{
   for (uint32_t i = 0; i < count; i++) {
      results[i] = discarded[i] ? D3DDDI_RECLAIM_RESULT_DISCARDED
                                : D3DDDI_RECLAIM_RESULT_OK;
   }
}

static NTSTATUS
rt_offer_allocations(void *ctx, D3DKMT_OFFERALLOCATIONS *args)
{
   struct pan_wddm_xport_rt *rt = ctx;
   HRESULT hr;

   if (args->NumAllocations == 0)
      return 0;
   /* 优先级只取 LOW(1)～AUTO(4)：0（NONE）与越界值 VidMm 都回 0xC000000D
    * 先在传输层挡掉 */
   if (args->Priority < D3DKMT_OFFER_PRIORITY_LOW ||
       args->Priority > D3DKMT_OFFER_PRIORITY_AUTO) {
      if (rt_log_now(&rt_offer_prio_refusals))
         mesa_loge("pan_wddm_xport_d3dddi: offer refused, priority=%u "
                   "out of 1..4, n=%u", (unsigned)args->Priority,
                   args->NumAllocations);
      return (NTSTATUS)0xC000000DL;   /* STATUS_INVALID_PARAMETER */
   }
   /* 只支持按分配句柄：回调侧的 pResources 是运行时资源 HANDLE，本后端没有
    * 32 位分配句柄 ↔ 资源句柄的映射（kmod 一律按分配句柄让出） */
   if (args->pResources || !args->HandleList) {
      if (rt_log_now(&rt_offer_rsrc_refusals))
         mesa_loge("pan_wddm_xport_d3dddi: offer refused, pResources=%p "
                   "HandleList=%p n=%u, only HandleList is supported",
                   (void *)args->pResources, (const void *)args->HandleList,
                   args->NumAllocations);
      return (NTSTATUS)0xC000000DL;
   }

   if (rt->kt->pfnOfferAllocations2Cb) {
      /* 新回调：带 Flags。OfferImmediately 在 DDI 结构里没有对应位
       * [SDK: shared/d3dukmdt.h 只有 AllowDecommit；
       * um/d3dumddi.h]，丢掉只影响让出的时机（VidMm 仍按已提交的工作
       * 排队），不影响结果 */
      D3DDDICB_OFFERALLOCATIONS2 o;

      memset(&o, 0, sizeof(o));
      o.HandleList = args->HandleList;
      o.NumAllocations = args->NumAllocations;
      o.Priority = (D3DDDI_OFFER_PRIORITY)args->Priority;
      o.Flags.AllowDecommit = args->Flags.AllowDecommit;
      hr = rt->kt->pfnOfferAllocations2Cb(rt->h_rt_device, &o);
   } else if (rt->kt->pfnOfferAllocationsCb) {
      D3DDDICB_OFFERALLOCATIONS o;

      memset(&o, 0, sizeof(o));
      o.HandleList = args->HandleList;
      o.NumAllocations = args->NumAllocations;
      o.Priority = (D3DDDI_OFFER_PRIORITY)args->Priority;
      hr = rt->kt->pfnOfferAllocationsCb(rt->h_rt_device, &o);
   } else {
      if (rt_log_now(&rt_offer_missing_cb))
         mesa_loge("pan_wddm_xport_d3dddi: offer refused, no runtime offer "
                   "callback, dev=%p n=%u", (void *)rt->h_rt_device,
                   args->NumAllocations);
      return (NTSTATUS)0xC0000002L;   /* STATUS_NOT_IMPLEMENTED */
   }

   return rt_hr_to_nt(hr);
}

static NTSTATUS
rt_reclaim_allocations(void *ctx, D3DKMT_RECLAIMALLOCATIONS2 *args)
{
   struct pan_wddm_xport_rt *rt = ctx;
   HRESULT hr;

   /* 成功与 E_PENDING 时拷回结果与 fence，其它返回值的 fence 保持 0。fence 只在
    * E_PENDING 时是内核写的，记不记分页点由 pan_wddm_kmod_bo_reclaim 按返回码定 */
   args->PagingFenceValue = 0;
   if (args->NumAllocations == 0)
      return 0;
   if (args->pResources || !args->HandleList || !args->pResults) {
      if (rt_log_now(&rt_reclaim_rsrc_refusals))
         mesa_loge("pan_wddm_xport_d3dddi: reclaim refused, pResources=%p "
                   "HandleList=%p pResults=%p n=%u, need HandleList plus "
                   "pResults", (void *)args->pResources,
                   (const void *)args->HandleList, (void *)args->pResults,
                   args->NumAllocations);
      return (NTSTATUS)0xC000000DL;
   }

   /* 带分页 fence 的 Reclaim2/3 在 E_PENDING 时出参仍有效 */
   if (rt->kt->pfnReclaimAllocations3Cb) {
      D3DDDICB_RECLAIMALLOCATIONS3 r;

      memset(&r, 0, sizeof(r));
      r.PagingQueue = args->hPagingQueue;
      r.NumAllocations = args->NumAllocations;
      r.HandleList = args->HandleList;
      r.pResults = args->pResults;
      hr = rt->kt->pfnReclaimAllocations3Cb(rt->h_rt_device, &r);
      if (hr >= 0 || hr == E_PENDING) {
         args->PagingFenceValue = r.PagingFenceValue;
         rt_reclaim_check_results(args->HandleList, args->NumAllocations,
                                  args->pResults);
      }
   } else if (rt->kt->pfnReclaimAllocations2Cb) {
      /* WDDM2_0 的回调：带分页队列与 fence，但结果是二态 BOOL。BOOL 与结果
       * 枚举同为 4 字节（上面的 STATIC_ASSERT），直接借用调用方的数组 */
      D3DDDICB_RECLAIMALLOCATIONS2 r;
      BOOL *discarded = (BOOL *)args->pResults;

      memset(discarded, 0, args->NumAllocations * sizeof(*discarded));
      memset(&r, 0, sizeof(r));
      r.PagingQueue = args->hPagingQueue;
      r.NumAllocations = args->NumAllocations;
      r.HandleList = args->HandleList;
      r.pDiscarded = discarded;
      hr = rt->kt->pfnReclaimAllocations2Cb(rt->h_rt_device, &r);
      if (hr >= 0 || hr == E_PENDING) {
         args->PagingFenceValue = r.PagingFenceValue;
         rt_reclaim_bools_to_results(args->NumAllocations, discarded,
                                     args->pResults);
      }
   } else if (rt->kt->pfnReclaimAllocationsCb) {
      /* 最早的回调：没有分页队列、也不回 fence（PagingFenceValue 保持 0，
       * 调用方按"不等"处理） */
      D3DDDICB_RECLAIMALLOCATIONS r;
      BOOL *discarded = (BOOL *)args->pResults;

      memset(discarded, 0, args->NumAllocations * sizeof(*discarded));
      memset(&r, 0, sizeof(r));
      r.NumAllocations = args->NumAllocations;
      r.HandleList = args->HandleList;
      r.pDiscarded = discarded;
      hr = rt->kt->pfnReclaimAllocationsCb(rt->h_rt_device, &r);
      if (hr >= 0)
         rt_reclaim_bools_to_results(args->NumAllocations, discarded,
                                     args->pResults);
      else if (hr == E_PENDING) {
         /* 旧回调没有分页 fence，无法给后续提交排序，不能把 pending 当成功 */
         if (rt_log_now(&rt_reclaim_legacy_pending))
            mesa_loge("pan_wddm_xport_d3dddi: reclaim failed, legacy "
                      "ReclaimAllocationsCb returned hr=0x%08lX E_PENDING "
                      "without PagingFenceValue, alloc=0x%x n=%u, treated as "
                      "STATUS_UNSUCCESSFUL", (unsigned long)hr,
                      args->HandleList[0], args->NumAllocations);
         return (NTSTATUS)0xC0000001L;
      }
   } else {
      if (rt_log_now(&rt_reclaim_missing_cb))
         mesa_loge("pan_wddm_xport_d3dddi: reclaim refused, no runtime "
                   "reclaim callback, dev=%p n=%u", (void *)rt->h_rt_device,
                   args->NumAllocations);
      return (NTSTATUS)0xC0000002L;
   }

   return rt_hr_to_nt(hr);
}

static NTSTATUS
rt_create_paging_queue(void *ctx, D3DKMT_CREATEPAGINGQUEUE *args)
{
   struct pan_wddm_xport_rt *rt = ctx;
   D3DDDICB_CREATEPAGINGQUEUE pq = {
      .Priority = args->Priority,
      .PhysicalAdapterIndex = args->PhysicalAdapterIndex,
   };
   NTSTATUS nt = rt_hr_to_nt(rt->kt->pfnCreatePagingQueueCb(rt->h_rt_device, &pq));

   args->hPagingQueue = pq.hPagingQueue;
   args->hSyncObject = pq.hSyncObject;
   args->FenceValueCPUVirtualAddress = pq.FenceValueCPUVirtualAddress;
   return nt;
}

/* Map / MakeResident / DestroyPagingQueue：两侧同名同布局（d3dukmdt.h 共享
 * 类型），结构直传——出参（VirtualAddress / PagingFenceValue）由
 * 回调直接写进调用方的结构，免拷贝 */
static NTSTATUS
rt_map_gpu_virtual_address(void *ctx, D3DDDI_MAPGPUVIRTUALADDRESS *args)
{
   struct pan_wddm_xport_rt *rt = ctx;

   return rt_hr_to_nt(rt->kt->pfnMapGpuVirtualAddressCb(rt->h_rt_device, args));
}

static NTSTATUS
rt_free_gpu_virtual_address(void *ctx, D3DKMT_FREEGPUVIRTUALADDRESS *args)
{
   struct pan_wddm_xport_rt *rt = ctx;
   D3DDDICB_FREEGPUVIRTUALADDRESS f = {
      .BaseAddress = args->BaseAddress,
      .Size = args->Size,
   };

   return rt_hr_to_nt(rt->kt->pfnFreeGpuVirtualAddressCb(rt->h_rt_device, &f));
}

static NTSTATUS
rt_make_resident(void *ctx, D3DDDI_MAKERESIDENT *args)
{
   struct pan_wddm_xport_rt *rt = ctx;

   return rt_hr_to_nt(rt->kt->pfnMakeResidentCb(rt->h_rt_device, args));
}

/* 从本设备的驻留名单逐出分配。运行时没给 pfnEvictCb 时回
 * PAN_WDDM_NT_ENTRY_ABSENT，调用方按"逐不出"处理并写一行原因（对象、句柄、
 * 大小、返回码），状态不变。 */
static NTSTATUS
rt_evict(void *ctx, struct pan_wddm_evict_args *args)
{
   struct pan_wddm_xport_rt *rt = ctx;
   D3DDDICB_EVICT e;
   NTSTATUS nt;

   if (!rt->kt->pfnEvictCb)
      return PAN_WDDM_NT_ENTRY_ABSENT;

   memset(&e, 0, sizeof(e));
   e.NumAllocations = args->allocation_count;
   e.AllocationList = (const D3DKMT_HANDLE *)args->allocation_list;
   e.Flags.Value = args->flags;
   nt = rt_hr_to_nt(rt->kt->pfnEvictCb(rt->h_rt_device, &e));
   if (nt == 0)
      args->num_bytes_to_trim = e.NumBytesToTrim;
   return nt;
}


/* 运行时回调表里的预留入口与本进程的 hAdapter 取值各只写第一次 */
static unsigned rt_reserve_hadapter_logged;
static unsigned rt_reserve_absent_logged;

/* GPU VA 预留：D3DDDI_RESERVEGPUVIRTUALADDRESS 是共享类型，结构直传。两处调用
 * 走这里：本表的 reserve_gpu_virtual_address（D3D10/11 平铺资源的身份分配按
 * 资源预留一段），以及 D3D12 传输经 pan_wddm_xport_d3dddi_reserve_gpu_virtual_
 * address 调用（内部逻辑设备预留整窗）。结构里的 hAdapter 填 0，运行时会换成
 * 内核的 D3DKMT_HANDLE [网页: https://learn.microsoft.com/en-us/windows-hardware/
 * drivers/ddi/d3dumddi/nc-d3dumddi-pfnd3dddi_reservegpuvirtualaddresscb]（查不到
 * 给非 0 取值的依据）KMT 传输那一路由 wdev->hAdapter 填。回调为 NULL 时回
 * PAN_WDDM_NT_ENTRY_ABSENT（"传输没有预留入口"）建 VM 不预留、仍然建，
 * 平铺资源的身份分配按失败拒绝 */
static NTSTATUS
rt_reserve_gpu_virtual_address(void *ctx, D3DDDI_RESERVEGPUVIRTUALADDRESS *args)
{
   struct pan_wddm_xport_rt *rt = ctx;
   HRESULT hr;
   NTSTATUS nt;

   /* 对象 = 运行时设备回调表，入口 = pfnReserveGpuVirtualAddressCb，取值 = 空 */
   if (!rt->kt->pfnReserveGpuVirtualAddressCb) {
      if (rt_log_now(&rt_reserve_absent_logged))
         mesa_loge("pan_wddm_xport_d3dddi: D3DDDI_DEVICECALLBACKS.pfnReserveGpu"
                   "VirtualAddressCb is NULL; the transport has no GPU VA "
                   "reservation entry (requested [0x%" PRIX64 ", +0x%" PRIX64
                   "), device %p, adapter %p); a VM goes on without a "
                   "reservation, a GPU-address-only allocation is refused",
                   (uint64_t)args->BaseAddress, (uint64_t)args->Size,
                   (void *)rt->h_rt_device, (void *)rt->h_rt_adapter);
      return PAN_WDDM_NT_ENTRY_ABSENT;
   }

   args->hAdapter = 0;   /* 运行时换成内核句柄；这里只写 0 并记下取值 */
   if (rt_log_now(&rt_reserve_hadapter_logged))
      mesa_logi("pan_wddm_xport_d3dddi: D3DDDI_RESERVEGPUVIRTUALADDRESS.hAdapter="
                "0 (the runtime replaces it with the kernel D3DKMT_HANDLE; first "
                "reservation [0x%" PRIX64 ", +0x%" PRIX64 "), device %p)",
                (uint64_t)args->BaseAddress, (uint64_t)args->Size,
                (void *)rt->h_rt_device);
   hr = rt->kt->pfnReserveGpuVirtualAddressCb(rt->h_rt_device, args);
   if (rt_hr_listed(hr, &nt))
      return nt;
   /* 表里没有的失败码按原值交回，不折成 STATUS_UNSUCCESSFUL：建 VM 的选址只在
    * 0xC0000001（区间不空闲）上改试下一窗，别的码说明不了换一窗就能成功，
    * 应当进 4 GiB 以下的退路。HRESULT 的失败值最高位为 1，当作 NTSTATUS 同样
    * 判为失败；它的最高 4 位是 0x8，不会与表里折出的 0xC 开头的值相撞。退路的
    * 原因行里 nt= 一栏即原始 HRESULT */
   rt_hr_log_unlisted(hr, "the HRESULT value itself (GPU VA reservation)");
   return (NTSTATUS)hr;
}

/* 页表更新：回调侧的 D3DDDICB_UPDATEGPUVIRTUALADDRESS。hContext 是运行时
 * 上下文 HANDLE（指针宽），传进来的是本传输的 32 位组 id，先按组句柄映射
 * 换回运行时句柄；组 id 未登记时拒绝并写出对象、字段与取值。回调为空时
 * 拒绝，共享代码见到失败按回调不可用处理，退回立即映射并写一行原因。 */
static unsigned rt_update_va_missing_cb;
static unsigned rt_update_va_bad_ctx;

static NTSTATUS
rt_update_gpu_virtual_address(void *ctx,
                              const struct pan_wddm_update_va_args *args)
{
   struct pan_wddm_xport_rt *rt = ctx;
   D3DDDICB_UPDATEGPUVIRTUALADDRESS up;
   D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION ops[PAN_WDDM_UPDATE_VA_MAX_OPS];
   HANDLE h_rt_context;

   if (!rt->kt->pfnUpdateGpuVirtualAddressCb) {
      if (rt_log_now(&rt_update_va_missing_cb))
         mesa_loge("pan_wddm_xport_d3dddi: page table update refused, runtime "
                   "device callbacks entry pfnUpdateGpuVirtualAddressCb is NULL "
                   "(ops=%u segment=[0x%" PRIX64 ", +0x%" PRIX64 "] "
                   "hcontext=0x%" PRIX64 " fence=0x%x value=%" PRIu64 ")",
                   args->op_count, (uint64_t)args->ops[0].va.start,
                   (uint64_t)args->ops[0].va.size, args->hcontext,
                   args->fence_handle, args->fence_value);
      return (NTSTATUS)0xC0000002L;
   }

   h_rt_context = rt_ctx_lookup(rt, args->hcontext);
   if (!h_rt_context) {
      if (rt_log_now(&rt_update_va_bad_ctx))
         mesa_loge("pan_wddm_xport_d3dddi: page table update refused, "
                   "object=rendering context field=hcontext value=0x%" PRIX64
                   " has no runtime context handle (ops=%u segment=[0x%" PRIX64
                   ", +0x%" PRIX64 "])",
                   args->hcontext, args->op_count,
                   (uint64_t)args->ops[0].va.start,
                   (uint64_t)args->ops[0].va.size);
      return (NTSTATUS)0xC000000DL;
   }

   assert(args->op_count <= PAN_WDDM_UPDATE_VA_MAX_OPS);
   for (uint32_t i = 0; i < args->op_count; i++)
      pan_wddm_update_va_op_to_ddi(&args->ops[i], &ops[i]);

   memset(&up, 0, sizeof(up));
   up.hContext = h_rt_context;
   up.hFenceObject = args->fence_handle;
   up.NumOperations = args->op_count;
   up.Operations = ops;
   up.FenceValue = args->fence_value;
   up.Flags.DoNotWait = args->do_not_wait ? 1 : 0;
   return rt_hr_to_nt(rt->kt->pfnUpdateGpuVirtualAddressCb(rt->h_rt_device,
                                                           &up));
}

static NTSTATUS
rt_create_synchronization_object2(void *ctx,
                                   D3DKMT_CREATESYNCHRONIZATIONOBJECT2 *args)
{
   struct pan_wddm_xport_rt *rt = ctx;
   D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 s = { .Info = args->Info };
   NTSTATUS nt =
      rt_hr_to_nt(rt->kt->pfnCreateSynchronizationObject2Cb(rt->h_rt_device, &s));

   /* Info 是进出参数：CPU/GPU VA 在联合体内，连同 hSyncObject 拷回
    * （验收结论见实现） */
   args->Info = s.Info;
   args->hSyncObject = s.hSyncObject;
   return nt;
}

static NTSTATUS
rt_destroy_synchronization_object(void *ctx,
                                  D3DKMT_DESTROYSYNCHRONIZATIONOBJECT *args)
{
   struct pan_wddm_xport_rt *rt = ctx;
   D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT d = { .hSyncObject = args->hSyncObject };

   return rt_hr_to_nt(rt->kt->pfnDestroySynchronizationObjectCb(rt->h_rt_device,
                                                                &d));
}

static NTSTATUS
rt_signal_synchronization_object_from_cpu(
   void *ctx, D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU *args)
{
   struct pan_wddm_xport_rt *rt = ctx;
   D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMCPU s = {
      .ObjectCount = args->ObjectCount,
      .ObjectHandleArray = args->ObjectHandleArray,
      .FenceValueArray = args->FenceValueArray,
   };

   /* hDevice 不搬（回调首参）Flags 不搬（回调结构无该字段，恒 0 丢弃无损，
* */
   return rt_hr_to_nt(rt->kt->pfnSignalSynchronizationObjectFromCpuCb(rt->h_rt_device,
                                                                      &s));
}

static NTSTATUS
rt_wait_for_synchronization_object_from_cpu(
   void *ctx, D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *args)
{
   struct pan_wddm_xport_rt *rt = ctx;
   D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU w = {
      .ObjectCount = args->ObjectCount,
      .ObjectHandleArray = args->ObjectHandleArray,
      .FenceValueArray = args->FenceValueArray,
      .hAsyncEvent = args->hAsyncEvent,
      .Flags = args->Flags,
   };

   return rt_hr_to_nt(rt->kt->pfnWaitForSynchronizationObjectFromCpuCb(rt->h_rt_device,
                                                                       &w));
}

/* 下面两个入口整段照搬尾部联合：两侧的联合长度必须相同 */
static_assert(sizeof(((D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU *)0)->reserved_tail) ==
                 sizeof(((D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU *)0)->Reserved),
              "wait-from-GPU tail union size");
static_assert(sizeof(((D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *)0)->reserved_tail) ==
                 sizeof(((D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *)0)->Reserved),
              "signal-from-GPU tail union size");

static NTSTATUS
rt_wait_for_synchronization_object_from_gpu(
   void *ctx, D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU *args, uint64_t hcontext)
{
   struct pan_wddm_xport_rt *rt = ctx;
   HANDLE handle = rt_ctx_lookup(rt, hcontext);
   D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU w;

   if (!handle)
      return (NTSTATUS)0xC000000DL;   /* 未知组句柄：防御（建组经本传输才有 id） */
   memset(&w, 0, sizeof(w));
   w.hContext = handle;
   w.ObjectCount = args->ObjectCount;
   w.ObjectHandleArray = args->ObjectHandleArray;
   /* 尾部联合整段照搬（64 字节）旧式同步对象用 64 位的 FenceValue，监视栅栏用
    * 指针 MonitoredFenceValueArray，两者共用这段。只按指针赋值时 32 位 x86 上只
    * 拷到 FenceValue 的低 32 位 [SDK: shared/d3dkmthk.h 的
    * D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU 与 _SIGNALSYNCHRONIZATIONOBJECTFROMGPU2] */
   memcpy(w.reserved_tail, args->Reserved, sizeof(w.reserved_tail));
   return rt_hr_to_nt(rt->kt->pfnWaitForSynchronizationObjectFromGpuCb(rt->h_rt_device,
                                                                       &w));
}

static NTSTATUS
rt_signal_synchronization_object_from_gpu(
   void *ctx, D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *args, uint64_t hcontext)
{
   struct pan_wddm_xport_rt *rt = ctx;
   HANDLE handle = rt_ctx_lookup(rt, hcontext);
   /* 二版回调（D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 带
    * Flags）。回调侧没有 hContext 字段，上下文经广播数组携带——元素是指针宽
    * HANDLE，另用一个本函数的数组再填（同硬件队列信号的广播数组） */
   HANDLE contexts[1] = { handle };
   D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 s;

   if (!handle)
      return (NTSTATUS)0xC000000DL;
   memset(&s, 0, sizeof(s));
   s.ObjectCount = args->ObjectCount;
   s.ObjectHandleArray = args->ObjectHandleArray;
   s.Flags = args->Flags;
   s.BroadcastContextCount = 1;
   s.BroadcastContextArray = contexts;
   /* 尾部联合整段照搬，理由同上面的等待 */
   memcpy(s.reserved_tail, args->Reserved, sizeof(s.reserved_tail));
   return rt_hr_to_nt(rt->kt->pfnSignalSynchronizationObjectFromGpu2Cb(rt->h_rt_device,
                                                                       &s));
}

static NTSTATUS
rt_escape(void *ctx, D3DKMT_ESCAPE *args, uint64_t hcontext)
{
   struct pan_wddm_xport_rt *rt = ctx;
   HANDLE handle = hcontext ? rt_ctx_lookup(rt, hcontext) : NULL;
   D3DDDICB_ESCAPE e;

   if (hcontext && !handle)
      return (NTSTATUS)0xC000000DL;
   memset(&e, 0, sizeof(e));
   /* 首参 = hRTAdapterhDevice 必须填 hRTDevice——KMD 的 VM_GET_STATE /
    * GROUP_GET_STATE / TILER_HEAP_* 都按 pEscape->hDevice 定位（driver/escape.c
    * /），此时 wdev->hDevice 恒 0，调用方填的值不作数；
    * hAdapter/hContext（KMT 句柄语义）与 Type 都不搬（回调侧无/换成运行时句柄） */
   e.hDevice = rt->h_rt_device;
   e.Flags = args->Flags;
   e.pPrivateDriverData = args->pPrivateDriverData;
   e.PrivateDriverDataSize = args->PrivateDriverDataSize;
   e.hContext = handle;
   return rt_hr_to_nt(rt->kt->pfnEscapeCb(rt->h_rt_adapter, &e));
}

static NTSTATUS
rt_create_context_virtual(void *ctx, D3DKMT_CREATECONTEXTVIRTUAL *args,
                          uint64_t *out_hcontext)
{
   struct pan_wddm_xport_rt *rt = ctx;
   D3DDDICB_CREATECONTEXTVIRTUAL cc;
   NTSTATUS nt;
   uint32_t id;

   /* 逐字段填，先清零：未打开时字段值与私有数据逐字节同改动前；结构里的填充
    * 字节由未定改为 0（运行时只读字段，不读填充字节） */
   memset(&cc, 0, sizeof(cc));
   cc.NodeOrdinal = args->NodeOrdinal;
   cc.EngineAffinity = args->EngineAffinity;
   cc.Flags = args->Flags;
   cc.pPrivateDriverData = args->pPrivateDriverData;
   cc.PrivateDriverDataSize = args->PrivateDriverDataSize;
   nt = rt_hr_to_nt(rt->kt->pfnCreateContextVirtualCb(rt->h_rt_device, &cc));

   /* ClientHint 不搬（回调结构无该字段；KMD 不看）。出参是指针宽
    * HANDLE：登记映射、对外给 32 位 id（group API 截断问题）
    * 表满按失败处理 */
   *out_hcontext = 0;
   if (nt != 0)
      return nt;
   if (!cc.hContext)
      return (NTSTATUS)0xC0000001L;   /* S_OK 却无句柄：按失败（否则组 id 0 被当成功） */
   id = rt_ctx_insert(rt, cc.hContext);
   if (!id) {
      D3DDDICB_DESTROYCONTEXT d = { .hContext = cc.hContext };
      rt->kt->pfnDestroyContextCb(rt->h_rt_device, &d);
      return (NTSTATUS)0xC000009AL;   /* STATUS_INSUFFICIENT_RESOURCES */
   }
   *out_hcontext = id;
   return nt;
}

static NTSTATUS
rt_destroy_context(void *ctx, uint64_t hcontext)
{
   struct pan_wddm_xport_rt *rt = ctx;
   HANDLE handle = rt_ctx_lookup(rt, hcontext);
   D3DDDICB_DESTROYCONTEXT d;

   if (!handle)
      return (NTSTATUS)0xC000000DL;
   /* 先注销再调回调：失败也不回插（上下文对运行时已不可救，泄漏归设备拆除
    * 最后的处理， teardown 同口径尽力清理） */
   rt_ctx_remove(rt, hcontext);
   memset(&d, 0, sizeof(d));
   d.hContext = handle;
   return rt_hr_to_nt(rt->kt->pfnDestroyContextCb(rt->h_rt_device, &d));
}

/* 把 KMT 侧的提交参数搬进 D3DDDICB_SUBMITCOMMAND 的公共字段，标记字段由两个
 * 提交入口按需填。hcontext 反查不到运行时上下文句柄时回参数无效，不调回调
 * （标记入口与 submit_command 共用这一段，两条路的公共字段逐字节相同）。 */
static NTSTATUS
rt_fill_submit_command(struct pan_wddm_xport_rt *rt, D3DKMT_SUBMITCOMMAND *args,
                       uint64_t hcontext, D3DDDICB_SUBMITCOMMAND *sc)
{
   HANDLE handle = rt_ctx_lookup(rt, hcontext);

   if (!handle)
      return (NTSTATUS)0xC000000DL;
   memset(sc, 0, sizeof(*sc));
   /* BroadcastContext 由传输填（单上下文广播，不填 VidSch 拒收；
    * 元素是指针宽 HANDLE） */
   sc->Commands = args->Commands;
   sc->CommandLength = args->CommandLength;
   /* Flags：两侧都是 UINT 位域但成员不同（KMT 侧无 .Value 联合）——逐位搬
    * NullRendering（PresentRedirected/NoKmdAccess 是 present 专用位，本后端
    * 恒 0 不搬；调用方本来就 memset 过 sc） */
   sc->Flags.NullRendering = args->Flags.NullRendering;
   sc->BroadcastContextCount = 1;
   sc->BroadcastContext[0] = handle;
   sc->pPrivateDriverData = args->pPrivateDriverData;
   sc->PrivateDriverDataSize = args->PrivateDriverDataSize;
   /* 写到的可显示分配（翻页模型交换链缓冲与主表面）原样搬：系统靠它让写入排在
    * 显示一侧用完之后 [SDK: um/d3dumddi.h 的 D3DDDICB_SUBMITCOMMAND.WrittenPrimaries]。
    * 两侧都是 D3DDDI_MAX_WRITTEN_PRIMARIES 项的定长数组；超出时回参数无效、
    * 不调回调（kmod 提交层已先拦） */
   static_assert(D3DDDI_MAX_WRITTEN_PRIMARIES == PAN_WDDM_MAX_WRITTEN_PRIMARIES,
                 "WrittenPrimaries limit");
   if (args->NumPrimaries > D3DDDI_MAX_WRITTEN_PRIMARIES)
      return (NTSTATUS)0xC000000DL;
   sc->NumPrimaries = args->NumPrimaries;
   for (UINT i = 0; i < args->NumPrimaries; i++)
      sc->WrittenPrimaries[i] = args->WrittenPrimaries[i];
   return 0;
}

static NTSTATUS
rt_submit_command(void *ctx, D3DKMT_SUBMITCOMMAND *args, uint64_t hcontext)
{
   struct pan_wddm_xport_rt *rt = ctx;
   D3DDDICB_SUBMITCOMMAND sc;
   NTSTATUS nt = rt_fill_submit_command(rt, args, hcontext, &sc);

   if (nt != 0)
      return nt;
   return rt_hr_to_nt(rt->kt->pfnSubmitCommandCb(rt->h_rt_device, &sc));
}

/* 带标记的提交。公共字段与 rt_submit_command 同一份填法，另把
 * 标记数据逐字段填进尾部：MarkerLogType、RenderCBSequence、批量项个数与数组、
 * 历史缓冲个数与句柄数组。指针原样传——pan_wddm_batched_marker 与
 * D3DDDI_BATCHEDMARKERDATA 的成员次序与类型相同（大小与偏移由
 * pan_wddm_markers.h 与本文件的 static_assert 各核一次）历史缓冲句柄数组是
 * 32 位的 D3DKMT_HANDLE。markers 为空时与 rt_submit_command 完全相同。 */
static NTSTATUS
rt_submit_command_markers(void *ctx, D3DKMT_SUBMITCOMMAND *args,
                          uint64_t hcontext,
                          const struct pan_wddm_submit_markers *markers)
{
   struct pan_wddm_xport_rt *rt = ctx;
   D3DDDICB_SUBMITCOMMAND sc;
   NTSTATUS nt;

   if (markers == NULL)
      return rt_submit_command(ctx, args, hcontext);
   nt = rt_fill_submit_command(rt, args, hcontext, &sc);
   if (nt != 0)
      return nt;
   sc.MarkerLogType = (D3DDDI_MARKERLOGTYPE)markers->log_type;
   sc.RenderCBSequence = markers->render_cb_sequence;
   sc.BatchedMarkerDataCount = markers->batch_count;
   sc.pBatchedMarkerData =
      (const D3DDDI_BATCHEDMARKERDATA *)markers->batches;
   sc.NumHistoryBuffers = markers->history_buffer_count;
   sc.HistoryBufferArray = (D3DKMT_HANDLE *)(void *)markers->history_buffers;
   return rt_hr_to_nt(rt->kt->pfnSubmitCommandCb(rt->h_rt_device, &sc));
}

/* ---- 硬件队列五项：D3DKMT 结构 → D3DDDICB 结构逐字段搬运。
 *      上下文与队列句柄都由传输填：KMT 参数侧的 hHwContext/hHwQueue 是 32 位，
 *      回调侧是指针宽 HANDLE，按参数给的值原样传（见 pan_wddm_xport.h 的表尾注）。 */

/* 回调回 S_OK 却没给队列句柄：按失败处理，原因只写第一次 */
static uint32_t rt_hwq_no_handle;

static NTSTATUS
rt_create_hw_queue(void *ctx, D3DKMT_CREATEHWQUEUE *args, uint64_t hhwcontext,
                   uint64_t *out_hhwqueue)
{
   struct pan_wddm_xport_rt *rt = ctx;
   HANDLE hctx = rt_ctx_lookup(rt, hhwcontext);
   D3DDDICB_CREATEHWQUEUE q;
   NTSTATUS nt;

   *out_hhwqueue = 0;
   if (!hctx)
      return (NTSTATUS)0xC000000DL;   /* 未知组句柄：防御（建组经本传输才有 id） */
   if (!rt->kt->pfnCreateHwQueueCb)
      return (NTSTATUS)0xC0000002L;

   memset(&q, 0, sizeof(q));
   q.hHwContext = hctx;
   q.Flags.Value = args->Flags.Value;
   q.PrivateDriverDataSize = args->PrivateDriverDataSize;
   q.pPrivateDriverData = args->pPrivateDriverData;
   nt = rt_hr_to_nt(rt->kt->pfnCreateHwQueueCb(rt->h_rt_device, &q));
   if (nt == 0 && !q.hHwQueue) {
      if (rt_log_now(&rt_hwq_no_handle))
         mesa_loge("pan_wddm_xport_d3dddi: hw queue create returned S_OK without "
                   "a queue handle (context %p, flags=0x%x, private %u bytes), "
                   "reported as STATUS_UNSUCCESSFUL",
                   (void *)hctx, q.Flags.Value, q.PrivateDriverDataSize);
      nt = (NTSTATUS)0xC0000001L;     /* S_OK 却无句柄：按失败（同建上下文） */
   }
   if (nt != 0)
      return nt;

   /* hHwQueue 是指针宽，KMT 参数侧的 32 位字段装不下：走 out 参数。其余三个
    * 出参与 KMT 侧类型相同 */
   args->hHwQueue = 0;
   args->hHwQueueProgressFence = q.hHwQueueProgressFence;
   args->HwQueueProgressFenceCPUVirtualAddress = q.HwQueueProgressFenceCPUVirtualAddress;
   args->HwQueueProgressFenceGPUVirtualAddress = q.HwQueueProgressFenceGPUVirtualAddress;
   *out_hhwqueue = (uint64_t)(uintptr_t)q.hHwQueue;
   return 0;
}

static NTSTATUS
rt_destroy_hw_queue(void *ctx, uint64_t hhwqueue)
{
   struct pan_wddm_xport_rt *rt = ctx;
   D3DDDICB_DESTROYHWQUEUE d = {
      .hHwQueue = (HANDLE)(uintptr_t)hhwqueue,
   };

   if (!rt->kt->pfnDestroyHwQueueCb)
      return (NTSTATUS)0xC0000002L;
   return rt_hr_to_nt(rt->kt->pfnDestroyHwQueueCb(rt->h_rt_device, &d));
}

static NTSTATUS
rt_submit_command_to_hw_queue(void *ctx, D3DKMT_SUBMITCOMMANDTOHWQUEUE *args,
                              uint64_t hhwqueue)
{
   struct pan_wddm_xport_rt *rt = ctx;
   D3DDDICB_SUBMITCOMMANDTOHWQUEUE q;

   if (!rt->kt->pfnSubmitCommandToHwQueueCb)
      return (NTSTATUS)0xC0000002L;
   memset(&q, 0, sizeof(q));
   q.hHwQueue = (HANDLE)(uintptr_t)hhwqueue;
   q.HwQueueProgressFenceId = args->HwQueueProgressFenceId;
   q.Commands = args->CommandBuffer;
   q.CommandLength = args->CommandLength;
   q.Flags.Value = 0;
   q.PrivateDriverDataSize = args->PrivateDriverDataSize;
   q.pPrivateDriverData = args->pPrivateDriverData;
   q.NumPrimaries = args->NumPrimaries;
   q.WrittenPrimaries = args->WrittenPrimaries;
   return rt_hr_to_nt(rt->kt->pfnSubmitCommandToHwQueueCb(rt->h_rt_device, &q));
}

static NTSTATUS
rt_submit_wait_for_sync_objects_to_hw_queue(
   void *ctx, D3DKMT_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE *args, uint64_t hhwqueue)
{
   struct pan_wddm_xport_rt *rt = ctx;
   D3DDDICB_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE w;

   if (!rt->kt->pfnSubmitWaitForSyncObjectsToHwQueueCb)
      return (NTSTATUS)0xC0000002L;
   memset(&w, 0, sizeof(w));
   w.hHwQueue = (HANDLE)(uintptr_t)hhwqueue;
   w.ObjectCount = args->ObjectCount;
   w.ObjectHandleArray = args->ObjectHandleArray;
   w.FenceValueArray = args->FenceValueArray;
   return rt_hr_to_nt(
      rt->kt->pfnSubmitWaitForSyncObjectsToHwQueueCb(rt->h_rt_device, &w));
}

/* 广播数不为 1 时拒绝：接口允许一次多个队列，但本后端恒一个；照原样传会让
 * 运行时读一个元素以外的数组（越界） */
static uint32_t rt_hwq_broadcast_refusals;

static NTSTATUS
rt_submit_signal_sync_objects_to_hw_queue(
   void *ctx, D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE *args, uint64_t hhwqueue)
{
   struct pan_wddm_xport_rt *rt = ctx;
   HANDLE queues[1] = { (HANDLE)(uintptr_t)hhwqueue };
   D3DDDICB_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE s;

   if (!rt->kt->pfnSubmitSignalSyncObjectsToHwQueueCb)
      return (NTSTATUS)0xC0000002L;
   if (args->BroadcastHwQueueCount != 1) {
      if (rt_log_now(&rt_hwq_broadcast_refusals))
         mesa_loge("pan_wddm_xport_d3dddi: hw queue signal refused, "
                   "BroadcastHwQueueCount=%lu (only 1 is supported), queue=0x%llX",
                   (unsigned long)args->BroadcastHwQueueCount,
                   (unsigned long long)hhwqueue);
      return (NTSTATUS)0xC000000DL;
   }
   memset(&s, 0, sizeof(s));
   s.Flags = args->Flags;
   s.BroadcastHwQueueCount = 1;
   s.BroadcastHwQueueArray = queues;
   s.ObjectCount = args->ObjectCount;
   s.ObjectHandleArray = args->ObjectHandleArray;
   s.FenceValueArray = args->FenceValueArray;
   return rt_hr_to_nt(
      rt->kt->pfnSubmitSignalSyncObjectsToHwQueueCb(rt->h_rt_device, &s));
}

/* 按运行时上下文 HANDLE 找登记的传输上下文与 32 位组号。调用方持 rt_devs_lock，
 * 返回的传输上下文在放锁之前不会被设备拆除摘掉。找不到返回 NULL。 */
static struct pan_wddm_xport_rt *
rt_devs_find_context_locked(void *h_rt_context, uint32_t *out_id)
{
   for (uint32_t i = 0; i < PAN_WDDM_RT_MAX_DEVS; i++) {
      uint32_t id;

      if (!rt_devs[i] || !rt_devs[i]->dev)
         continue;
      id = rt_ctx_find(rt_devs[i], (HANDLE)h_rt_context);
      if (id) {
         *out_id = id;
         return rt_devs[i];
      }
   }
   return NULL;
}

/* 呈现按运行时上下文 HANDLE 取渲染所用组的硬件队列。只读
 * 队列句柄，给不带进度值的主选呈现（由系统推进栅栏）。 */
bool
pan_wddm_xport_d3dddi_group_hw_queue(void *h_rt_context, uint64_t *out_hwqueue)
{
   struct pan_wddm_xport_rt *rt;
   uint32_t id = 0;
   bool ok = false;

   if (!h_rt_context || !out_hwqueue)
      return false;

   rt_devs_lock_take();
   rt = rt_devs_find_context_locked(h_rt_context, &id);
   if (rt)
      ok = pan_wddm_kmod_group_hw_queue(rt->dev, id, out_hwqueue);
   mtx_unlock(&rt_devs_lock);
   return ok;
}

/* 带进度值的次选呈现：在 rt_devs_lock 内找到设备与组号，并给设备记一次进行中
 * 呈现，放开 rt_devs_lock 之后交给 pan_wddm_kmod_group_hw_queue_present：取号、
 * present 与存回计数器在设备 hwq_lock 的同一个临界区里。进行中的计数使拆除设备
 * 等到 present 返回（rt_devs_remove），设备在调用期间不会被释放。 */
bool
pan_wddm_xport_d3dddi_group_hw_queue_present(void *h_rt_context,
                                             pan_wddm_hwq_present_fn present,
                                             void *arg)
{
   struct pan_wddm_xport_rt *rt;
   uint32_t id = 0;
   bool ok = false;

   if (!h_rt_context || !present)
      return false;

   struct pan_kmod_dev *dev = NULL;

   rt_devs_lock_take();
   rt = rt_devs_find_context_locked(h_rt_context, &id);
   if (rt) {
      dev = rt->dev;
      rt->presents_in_flight++;
   }
   mtx_unlock(&rt_devs_lock);
   if (!rt)
      return false;

   ok = pan_wddm_kmod_group_hw_queue_present(dev, id, present, arg);

   rt_devs_lock_take();
   if (--rt->presents_in_flight == 0)
      cnd_broadcast(&rt_devs_idle);
   mtx_unlock(&rt_devs_lock);
   return ok;
}

/* 设备拆除时摘掉登记：呈现不再找到这个设备。设备内存释放之后登记表里不能
 * 留着悬空指针。 */
void
pan_wddm_xport_d3dddi_dev_destroyed(void *xctx)
{
   struct pan_wddm_xport_rt *rt = xctx;

   if (rt)
      rt_devs_remove(rt);
}
static NTSTATUS
rt_destroy_paging_queue(void *ctx, D3DDDI_DESTROYPAGINGQUEUE *args)
{
   struct pan_wddm_xport_rt *rt = ctx;

   return rt_hr_to_nt(rt->kt->pfnDestroyPagingQueueCb(rt->h_rt_device, args));
}

/* 建拆 5 入口（枚举 / OpenAdapterFromLuid / CreateDevice / DestroyDevice /
 * CloseAdapter）回调侧没有（运行时代办）置 NULL。wddm_dev_destroy
 * 已判空跳过（pan_wddm_kmod.c/），且回调传输下 wdev->hAdapter/hDevice
 * 恒 0，双重不触发。
 *
 * 硬件队列的五项（create_hw_queue / destroy_hw_queue / submit_command_to_hw_queue /
 * submit_wait_for_sync_objects_to_hw_queue / submit_signal_sync_objects_to_hw_queue，
 * pan_wddm_xport.h 表尾）在  接上。运行时缺任一回调时设备在
 * 建立时定为未打开（见 pan_wddm_kmod_dev_create_from_rt()），共享代码按未打开处理
 * ——建上下文不带 HwQueueSupported、不建队列，GPU 侧的等与信号仍在上下文上，
 * 调用与改动前相同 */
const struct pan_wddm_xport pan_wddm_xport_d3dddi = {
   .query_adapter_info = rt_query_adapter_info,
   .create_allocation2 = rt_create_allocation2,
   .destroy_allocation2 = rt_destroy_allocation2,
   .lock2 = rt_lock2,
   .unlock2 = rt_unlock2,
   .offer_allocations = rt_offer_allocations,
   .reclaim_allocations = rt_reclaim_allocations,
   .create_paging_queue = rt_create_paging_queue,
   .destroy_paging_queue = rt_destroy_paging_queue,
   .reserve_gpu_virtual_address = rt_reserve_gpu_virtual_address,
   .map_gpu_virtual_address = rt_map_gpu_virtual_address,
   .free_gpu_virtual_address = rt_free_gpu_virtual_address,
   .make_resident = rt_make_resident,
   .evict = rt_evict,
   .create_synchronization_object2 = rt_create_synchronization_object2,
   .destroy_synchronization_object = rt_destroy_synchronization_object,
   .signal_synchronization_object_from_cpu = rt_signal_synchronization_object_from_cpu,
   .wait_for_synchronization_object_from_cpu = rt_wait_for_synchronization_object_from_cpu,
   .wait_for_synchronization_object_from_gpu = rt_wait_for_synchronization_object_from_gpu,
   .signal_synchronization_object_from_gpu = rt_signal_synchronization_object_from_gpu,
   .escape = rt_escape,
   .create_context_virtual = rt_create_context_virtual,
   .destroy_context = rt_destroy_context,
   .submit_command = rt_submit_command,
   .submit_command_markers = rt_submit_command_markers,
   .create_hw_queue = rt_create_hw_queue,
   .destroy_hw_queue = rt_destroy_hw_queue,
   .submit_command_to_hw_queue = rt_submit_command_to_hw_queue,
   .submit_wait_for_sync_objects_to_hw_queue =
      rt_submit_wait_for_sync_objects_to_hw_queue,
   .submit_signal_sync_objects_to_hw_queue =
      rt_submit_signal_sync_objects_to_hw_queue,
   /* 回调传输的设备没有 LUID（pan_wddm_kmod_dev_get_luid64 回 0）地址池与
    * 退路记录改用运行时适配器句柄作键，见 pan_wddm_xport.h 的 va_share_key */
   .va_share_key = pan_wddm_xport_d3dddi_rt_adapter_key,
   .update_gpu_virtual_address = rt_update_gpu_virtual_address,
   /* 前端收得到 pfnTrimResidencySet，设备开驻留管理；运行时没有导出/打开同步
    * 对象的回调，共享栅栏拒绝。拆设备时摘呈现登记表，组号经本传输的表查运行时
    * 上下文 */
   .kind = PAN_WDDM_KMOD_XPORT_D3DDDI,
   .caps = PAN_WDDM_XPORT_CAP_RESIDENCY | PAN_WDDM_XPORT_CAP_NO_SHARED_FENCE,
   .dev_destroyed = pan_wddm_xport_d3dddi_dev_destroyed,
   .ctx_lookup = pan_wddm_xport_d3dddi_ctx_lookup,
};

void *
pan_wddm_xport_d3dddi_ctx_lookup(void *xctx, uint32_t hcontext)
{
   if (!xctx)
      return NULL;
   return rt_ctx_lookup(xctx, hcontext);
}

/* 把运行时上下文句柄登记进组句柄映射，返回 32 位组 id（0 = 表满或参数无效）。
 * D3D12 的回调传输用核心层回调建上下文，出参要经同一张表换成组 id 才能提交与
 * 拆组，见 pan_wddm_xport.h 的同名声明 */
uint32_t
pan_wddm_xport_d3dddi_ctx_insert(void *xctx, void *h_rt_context)
{
   if (!xctx || !h_rt_context)
      return 0;
   return rt_ctx_insert(xctx, (HANDLE)h_rt_context);
}

/* 注销组句柄映射。D3D12 的回调传输用核心层回调拆上下文时先调它，理由同
 * rt_destroy_context：失败也不回插 */
void
pan_wddm_xport_d3dddi_ctx_remove(void *xctx, uint32_t hcontext)
{
   if (!xctx)
      return;
   rt_ctx_remove(xctx, hcontext);
}

void
pan_wddm_xport_d3dddi_ctx_free(void *xctx)
{
   struct pan_wddm_xport_rt *rt = xctx;

   if (!rt)
      return;
   /* 设备已拆时这里只是把登记摘掉（dev_destroyed 已摘过）设备没拆就调
    * ctx_free 的只有单测，一并清掉，避免登记表留着已释放的指针 */
   rt_devs_remove(rt);
   simple_mtx_destroy(&rt->lock);
   free(rt);
}

uint64_t
pan_wddm_xport_d3dddi_rt_adapter_key(void *xctx)
{
   const struct pan_wddm_xport_rt *rt = xctx;

   return rt ? (uint64_t)(uintptr_t)rt->h_rt_adapter : 0;
}

NTSTATUS
pan_wddm_xport_d3dddi_reserve_gpu_virtual_address(
   void *xctx, D3DDDI_RESERVEGPUVIRTUALADDRESS *args)
{
   if (!xctx)
      return PAN_WDDM_NT_ENTRY_ABSENT;
   return rt_reserve_gpu_virtual_address(xctx, args);
}

/* 建传输上下文用的回调齐全判据：下面列出的 19 个，是本传输分配与映射显存、
 * 同步对象、换页队列、escape、建拆上下文与提交各入口要调用的全部回调。
 * 让出与收回的 5 个不在此列：它们是可选入口，缺时由调用方按"不支持"处理，
 * 不让整个设备建不起来 */
static bool
rt_callbacks_ok(const D3DDDI_DEVICECALLBACKS *kt)
{
   /* GPU 信号要求二版回调（信号换 D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2，
    * 一版的 pfnSignalSynchronizationObjectFromGpuCb 本传输不再调用）。两个回调同属
    * WDDM2_0 块，运行时表给一版就给二版 */
   return kt->pfnAllocateCb && kt->pfnDeallocate2Cb && kt->pfnLock2Cb &&
          kt->pfnUnlock2Cb && kt->pfnEscapeCb && kt->pfnDestroyContextCb &&
          kt->pfnCreateSynchronizationObject2Cb &&
          kt->pfnDestroySynchronizationObjectCb &&
          kt->pfnWaitForSynchronizationObjectFromCpuCb &&
          kt->pfnSignalSynchronizationObjectFromCpuCb &&
          kt->pfnWaitForSynchronizationObjectFromGpuCb &&
          kt->pfnSignalSynchronizationObjectFromGpu2Cb &&
          kt->pfnCreatePagingQueueCb && kt->pfnDestroyPagingQueueCb &&
          kt->pfnMapGpuVirtualAddressCb && kt->pfnFreeGpuVirtualAddressCb &&
          kt->pfnMakeResidentCb && kt->pfnCreateContextVirtualCb &&
          kt->pfnSubmitCommandCb;
}

static void *rt_zalloc(const struct pan_kmod_allocator *a, size_t s, bool t)
{
   (void)a; (void)t; return calloc(1, s);
}
static void rt_free(const struct pan_kmod_allocator *a, void *p)
{
   (void)a; free(p);
}

/* 硬件队列五项是否齐全。缺一项时按 design.md 的"按未打开
 * 处理"：设备不定为未确定、不探测，建上下文不带 HwQueueSupported、不建队列。
 * 运行时的接口版本低于 WDDM2.2.1 时这些槽位不存在，读到的值同样按缺项处理 */
static bool
rt_hwq_callbacks_ok(const D3DDDI_DEVICECALLBACKS *kt)
{
   return kt->pfnCreateHwQueueCb && kt->pfnDestroyHwQueueCb &&
          kt->pfnSubmitCommandToHwQueueCb &&
          kt->pfnSubmitWaitForSyncObjectsToHwQueueCb &&
          kt->pfnSubmitSignalSyncObjectsToHwQueueCb;
}

/* 回调传输的建立拆成两段写在这里，供 D3D12 的回调传输复用（声明与用法见
 * pan_wddm_xport.h）。分段不改本传输的行为：下面 create_from_rt 按原来的次序调
 * 这两段，日志与失败时的处置都与分段前相同。 */

void *
pan_wddm_xport_d3dddi_ctx_create(void *h_rt_adapter, void *h_rt_device,
                                 const void *kt_callbacks,
                                 const void *adapter_callbacks)
{
   struct pan_wddm_xport_rt *rt = calloc(1, sizeof(*rt));

   if (!rt) {
      mesa_loge("failed to allocate a pan_wddm_xport_rt object");
      return NULL;
   }
   rt->h_rt_adapter = (HANDLE)h_rt_adapter;
   rt->h_rt_device = (HANDLE)h_rt_device;
   rt->kt = kt_callbacks;
   rt->adapter = adapter_callbacks;
   simple_mtx_init(&rt->lock, mtx_plain);
   return rt;
}

void
pan_wddm_xport_d3dddi_dev_check_hwq(struct pan_kmod_dev *dev,
                                    const void *kt_callbacks)
{
   const D3DDDI_DEVICECALLBACKS *kt = kt_callbacks;

   /* 运行时的硬件队列回调缺项时，本设备按未打开处理（不探测，见
    * rt_hwq_callbacks_ok）。写清缺的是哪几项 */
   if (rt_hwq_callbacks_ok(kt))
      return;
   mesa_loge("pan_wddm_xport_d3dddi: hardware queue callbacks are incomplete, "
             "hardware scheduling treated as off for device %p (create=%u "
             "destroy=%u submit=%u wait=%u signal=%u)",
             (void *)dev, kt->pfnCreateHwQueueCb ? 1u : 0u,
             kt->pfnDestroyHwQueueCb ? 1u : 0u,
             kt->pfnSubmitCommandToHwQueueCb ? 1u : 0u,
             kt->pfnSubmitWaitForSyncObjectsToHwQueueCb ? 1u : 0u,
             kt->pfnSubmitSignalSyncObjectsToHwQueueCb ? 1u : 0u);
   pan_wddm_kmod_dev_set_hw_sch_disabled(dev);
}

struct pan_kmod_dev *
pan_wddm_kmod_dev_create_from_rt(void *h_rt_adapter, void *h_rt_device,
                                 const void *kt_callbacks,
                                 const void *adapter_callbacks, void **out_xctx,
                                 uint32_t flags,
                                 const struct pan_kmod_allocator *allocator)
{
   static const struct pan_kmod_allocator default_allocator = {
      .zalloc = rt_zalloc, .free = rt_free,
   };
   const D3DDDI_DEVICECALLBACKS *kt = kt_callbacks;
   struct pan_wddm_xport_rt *rt;
   struct pan_kmod_dev *dev;

   if (out_xctx)
      *out_xctx = NULL;
   if (!kt || !rt_callbacks_ok(kt)) {
      mesa_loge("pan_wddm_kmod_dev_create_from_rt: a required runtime callback "
                "is NULL (need 19, got KTCallbacks=%p)", kt);
      return NULL;
   }
   if (!out_xctx) {   /* 不取 xctx 就没法 ctx_free（泄漏），直接拒 */
      mesa_loge("pan_wddm_kmod_dev_create_from_rt: out_xctx is required");
      return NULL;
   }
   if (!allocator)
      allocator = &default_allocator;

   rt = pan_wddm_xport_d3dddi_ctx_create(h_rt_adapter, h_rt_device, kt,
                                        adapter_callbacks);
   if (!rt)
      return NULL;

   /* 0xC00 DEV_QUERY × 4 在 create_with_xport 里立即运行（回调表
    * 备齐后马上调它）——经 pfnEscapeCb + D3DDDICB_ESCAPE.hDevice（hRTDevice）
    * kmt 句柄/LUID 传 0（回调传输没有：luid 只供 Vulkan deviceLUID 用，
    *  验收 [推断]）。失败时 xctx 归本函数释放 */
   dev = pan_wddm_kmod_dev_create_with_xport(&pan_wddm_xport_d3dddi, rt, 0, 0, 0,
                                             flags, allocator);
   if (!dev) {
      pan_wddm_xport_d3dddi_ctx_free(rt);
      return NULL;
   }

   pan_wddm_xport_d3dddi_dev_check_hwq(dev, kt);

   /* 呈现只拿得到运行时上下文 HANDLE，登记后按它反查设备与组号（见上面的
    * rt_devs 说明） */
   rt->dev = dev;
   rt_devs_add(rt);

   *out_xctx = rt;
   return dev;
}

#endif /* _WIN32 */
