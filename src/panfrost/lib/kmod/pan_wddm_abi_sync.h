/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VRT-LNX-DXG

/*
 * Linux 来宾的 WDDM 后端：同步对象、上下文、Escape、提交与硬件队列的 ABI 结构。
 *
 * 覆盖以下传输入口用到的全部结构：
 *   create_synchronization_object2、destroy_synchronization_object、
 *   signal_synchronization_object_from_cpu、wait_for_synchronization_object_from_cpu、
 *   wait_for_synchronization_object_from_gpu、signal_synchronization_object_from_gpu
 *   （二版结构）、
 *   escape、create_context_virtual、destroy_context、submit_command、
 *   create_hw_queue、submit_command_to_hw_queue、
 *   submit_wait_for_sync_objects_to_hw_queue、
 *   submit_signal_sync_objects_to_hw_queue。
 *
 * 结构按 Windows SDK 头的字段顺序与名字声明，不包含 SDK 头；每个结构旁写
 * [SDK: 头文件:行号]，声明后核对大小与关键字段偏移。期望值按 Windows 的
 * 64 位 ABI 手算（宽度规则见 pan_wddm_abi.h）。这些结构都没有字符串字段，
 * 不涉及 WCHAR 宽度。
 *
 * hContext：传输层把 escape、create_context_virtual、destroy_context、
 * submit_command 与 GPU 等/信号同步对象的上下文提成 uint64_t；本文件仍按 SDK
 * 声明结构里的字段（GPU 信号的二版结构没有 hContext，上下文经
 * BroadcastContextCount=1 + BroadcastContextArray[0] 携带）。escape、GPU 等待与
 * 二版 GPU 信号由传输在调用前写入；create_context_virtual 的 hContext 是出参，
 * 由传输在调用后读出；destroy_context 的传输只收 uint64_t，不填本头的结构；
 * submit_command 与二版 GPU 信号的传输不填 hContext 字段，改填广播个数与
 * 广播数组第 0 项。
 *
 * hHwQueue 与 hHwContext 同上：四个硬件队列入口的队列句柄在传输表里也是独立的
 * uint64_t 参数，结构里保持 SDK 的 32 位 D3DKMT_HANDLE。建队列的 hHwContext 由
 * 传输在调用前写入、出参 hHwQueue 在调用后读出；队列提交与队列上的等待由传输
 * 在调用前写入 hHwQueue；信号由传输把 BroadcastHwQueueArray[0] 填成参数给的句柄。
 *
 * 只在 Linux 来宾档生效；Windows 档包含它不产生任何声明，类型仍由
 * windows.h 与 d3dkmthk.h 提供。
 */

#pragma once

/* UINT64、D3DGPU_VIRTUAL_ADDRESS 等辅助类型来自分配头；重复声明会编译报错，
 * 所以直接包含它，不在这里重定义。 */
#include "pan_wddm_abi_alloc.h"

#if defined(PAN_WDDM) && !defined(_WIN32)

/* [SDK: shared/d3dukmdt.h]：视频呈现目标标识是 UINT。
 * 只有 PeriodicMonitoredFence 用到它；分配头声明的是 SOURCE_ID，不重复。 */
typedef UINT D3DDDI_VIDEO_PRESENT_TARGET_ID;

/* ---- 同步对象 ---- */

/* [SDK: shared/d3dukmdt.h]。后端只用 D3DDDI_MONITORED_FENCE；
 * 其余取值按 SDK 列出，便于日后核对。 */
typedef enum {
   D3DDDI_SYNCHRONIZATION_MUTEX    = 1,
   D3DDDI_SEMAPHORE                = 2,
   D3DDDI_FENCE                    = 3,
   D3DDDI_CPU_NOTIFICATION         = 4,
   D3DDDI_MONITORED_FENCE          = 5,
   D3DDDI_PERIODIC_MONITORED_FENCE = 6,
   D3DDDI_NATIVE_FENCE             = 7,
   D3DDDI_SYNCHRONIZATION_TYPE_LIMIT,
} D3DDDI_SYNCHRONIZATIONOBJECT_TYPE;

/* [SDK: shared/d3dukmdt.h]：一个 32 位位域联合体 = 4。
 * 字段按 SDK 默认接口版本（WDDM3_2）排列；后端置 NoGPUAccess，可共享的栅栏
 * 另置 Shared 与 NtSecuritySharing 两位，日志按 Value 整值打印。 */
typedef struct {
   union {
      struct {
         UINT Shared                          : 1;
         UINT NtSecuritySharing               : 1;
         UINT CrossAdapter                    : 1;
         UINT TopOfPipeline                   : 1;
         UINT NoSignal                        : 1;
         UINT NoWait                          : 1;
         UINT NoSignalMaxValueOnTdr           : 1;
         UINT NoGPUAccess                     : 1;
         UINT SignalByKmd                     : 1;
         UINT Unused                          : 1;
         UINT UnwaitCpuWaitersOnlyOnDestroy   : 1;
         UINT Reserved                        : 20;
         UINT Reserved0                       : 1;
      };
      UINT Value;                                     /* 偏移 0 */
   };
} D3DDDI_SYNCHRONIZATIONOBJECT_FLAGS;

/* [SDK: shared/d3dukmdt.h]：
 * Type 4 + Flags 4 + 联合体 64（Reserved[8] 最大，按 8 对齐）+ SharedHandle 4
 * = 76，补齐到 80。后端填 MonitoredFence 一支。 */
typedef struct {
   D3DDDI_SYNCHRONIZATIONOBJECT_TYPE  Type;           /* 偏移 0 */
   D3DDDI_SYNCHRONIZATIONOBJECT_FLAGS Flags;          /* 偏移 4 */
   union {
      struct {
         BOOL InitialState;
      } SynchronizationMutex;
      struct {
         UINT MaxCount;
         UINT InitialCount;
      } Semaphore;
      struct {
         UINT64 FenceValue;
      } Fence;
      struct {
         HANDLE Event;
      } CPUNotification;
      struct {
         UINT64                 InitialFenceValue;              /* 偏移 8 */
         void                  *FenceValueCPUVirtualAddress;     /* 偏移 16 */
         D3DGPU_VIRTUAL_ADDRESS FenceValueGPUVirtualAddress;     /* 偏移 24 */
         UINT                   EngineAffinity;                  /* 偏移 32 */
         UINT                   Padding;                         /* 偏移 36 */
      } MonitoredFence;
      struct {
         D3DKMT_HANDLE                  hAdapter;
         D3DDDI_VIDEO_PRESENT_TARGET_ID VidPnTargetId;
         UINT64                         Time;
         void                          *FenceValueCPUVirtualAddress;
         D3DGPU_VIRTUAL_ADDRESS         FenceValueGPUVirtualAddress;
         UINT                           EngineAffinity;
         UINT                           Padding;
      } PeriodicMonitoredFence;
      struct {
         UINT64 Reserved[8];
      } Reserved;
   };
   D3DKMT_HANDLE SharedHandle;                        /* 偏移 72 */
} D3DDDI_SYNCHRONIZATIONOBJECTINFO2;

/* [SDK: shared/d3dkmthk.h]：4 + 4 填充 + 80 + 4 + 4 填充 = 96 */
typedef struct {
   D3DKMT_HANDLE                   hDevice;           /* 偏移 0 */
   D3DDDI_SYNCHRONIZATIONOBJECTINFO2 Info;            /* 偏移 8 */
   D3DKMT_HANDLE                   hSyncObject;       /* 偏移 88 */
} D3DKMT_CREATESYNCHRONIZATIONOBJECT2;

/* [SDK: shared/d3dkmthk.h] */
typedef struct {
   D3DKMT_HANDLE hSyncObject;                         /* 偏移 0 */
} D3DKMT_DESTROYSYNCHRONIZATIONOBJECT;

/* [SDK: shared/d3dukmdt.h]：一个 32 位位域联合体 = 4。
 * 后端只置 AllowFenceRewind；DXGK_SIGNAL_FLAG_INTERNAL0 是系统内部位。 */
typedef struct {
   union {
      struct {
         UINT SignalAtSubmission          : 1;
         UINT EnqueueCpuEvent             : 1;
         UINT AllowFenceRewind            : 1;
         UINT Reserved                    : 28;
         UINT DXGK_SIGNAL_FLAG_INTERNAL0  : 1;
      };
      UINT Value;                                     /* 偏移 0 */
   };
} D3DDDICB_SIGNALFLAGS;

/* [SDK: shared/d3dkmthk.h]：
 * 4 + 4 + 指针 8 + 指针 8 + 4 = 28，按 8 对齐补齐到 32 */
typedef struct {
   D3DKMT_HANDLE        hDevice;                      /* 偏移 0 */
   UINT                 ObjectCount;                  /* 偏移 4 */
   const D3DKMT_HANDLE *ObjectHandleArray;            /* 偏移 8 */
   const UINT64        *FenceValueArray;              /* 偏移 16 */
   D3DDDICB_SIGNALFLAGS Flags;                        /* 偏移 24 */
} D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU;

/* [SDK: shared/d3dukmdt.h]：一个 32 位位域联合体 = 4 */
typedef struct {
   union {
      struct {
         UINT WaitAny  : 1;
         UINT Reserved : 31;
      };
      UINT Value;                                     /* 偏移 0 */
   };
} D3DDDI_WAITFORSYNCHRONIZATIONOBJECTFROMCPU_FLAGS;

/* [SDK: shared/d3dkmthk.h]：
 * 4 + 4 + 指针 8 + 指针 8 + 指针 8 + 4 = 36，按 8 对齐补齐到 40 */
typedef struct {
   D3DKMT_HANDLE        hDevice;                      /* 偏移 0 */
   UINT                 ObjectCount;                  /* 偏移 4 */
   const D3DKMT_HANDLE *ObjectHandleArray;            /* 偏移 8 */
   const UINT64        *FenceValueArray;              /* 偏移 16 */
   HANDLE               hAsyncEvent;                  /* 偏移 24 */
   D3DDDI_WAITFORSYNCHRONIZATIONOBJECTFROMCPU_FLAGS Flags; /* 偏移 32 */
} D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU;

/* [SDK: shared/d3dkmthk.h]：
 * 4 + 4 + 指针 8 + 联合体 64（Reserved[8] 最大，按 8 对齐）= 80 */
typedef struct {
   D3DKMT_HANDLE        hContext;                     /* 偏移 0 */
   UINT                 ObjectCount;                  /* 偏移 4 */
   const D3DKMT_HANDLE *ObjectHandleArray;            /* 偏移 8 */
   union {
      const UINT64 *MonitoredFenceValueArray;         /* 偏移 16 */
      UINT64        FenceValue;                       /* 偏移 16 */
      UINT64        Reserved[8];                      /* 偏移 16 */
   };
} D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU;

/* [SDK: shared/d3dkmthk.h]（GPU 信号换二版结构——一版
 * D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU 没有 Flags 字段，同一栅栏上排着更大
 * 信号值时发更小的点会被系统拒绝；二版带 D3DDDICB_SIGNALFLAGS，可置
 * AllowFenceRewind）
 * 4 + 4 填充 + 指针 8 + 4 + 4 + 4 填充 + 指针 8 + 联合体 64 = 96。
 * 没有 hContext 字段：上下文经 BroadcastContextCount=1 + BroadcastContextArray[0]
 * 携带，由传输按 uint64_t 参数写入。 */
typedef struct {
   UINT                 ObjectCount;                  /* 偏移 0 */
   const D3DKMT_HANDLE *ObjectHandleArray;            /* 偏移 8 */
   D3DDDICB_SIGNALFLAGS Flags;                        /* 偏移 16 */
   ULONG                BroadcastContextCount;        /* 偏移 20 */
   const D3DKMT_HANDLE *BroadcastContextArray;        /* 偏移 24 */
   union {
      const UINT64 *MonitoredFenceValueArray;         /* 偏移 32 */
      UINT64        FenceValue;                       /* 偏移 32 */
      UINT64        Reserved[8];                      /* 偏移 32 */
   };
} D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2;

/* ---- Escape ---- */

/* [SDK: shared/d3dkmthk.h]。后端只用驱动私有 Escape。 */
typedef enum {
   D3DKMT_ESCAPE_DRIVERPRIVATE = 0,
} D3DKMT_ESCAPETYPE;

/* [SDK: shared/d3dukmdt.h]：一个 32 位位域联合体 = 4。
 * 后端只 memset 清零，不置位。 */
typedef struct {
   union {
      struct {
         UINT HardwareAccess              : 1;
         UINT DeviceStatusQuery           : 1;
         UINT ChangeFrameLatency          : 1;
         UINT NoAdapterSynchronization    : 1;
         UINT Reserved                    : 1;
         UINT VirtualMachineData          : 1;
         UINT DriverKnownEscape           : 1;
         UINT DriverCommonEscape          : 1;
         UINT Reserved2                   : 24;
      };
      UINT Value;                                     /* 偏移 0 */
   };
} D3DDDI_ESCAPEFLAGS;

/* [SDK: shared/d3dkmthk.h]：
 * 4 + 4 + 4 + 4 + 指针 8 + 4 + 4 = 32。hContext 由传输按 uint64_t 参数填。 */
typedef struct {
   D3DKMT_HANDLE      hAdapter;                       /* 偏移 0 */
   D3DKMT_HANDLE      hDevice;                        /* 偏移 4 */
   D3DKMT_ESCAPETYPE  Type;                           /* 偏移 8 */
   D3DDDI_ESCAPEFLAGS Flags;                          /* 偏移 12 */
   void              *pPrivateDriverData;             /* 偏移 16 */
   UINT               PrivateDriverDataSize;          /* 偏移 24 */
   D3DKMT_HANDLE      hContext;                       /* 偏移 28 */
} D3DKMT_ESCAPE;

/* ---- 上下文 ---- */

/* [SDK: shared/d3dukmdt.h]：一个 32 位位域联合体 = 4。
 * 字段按 SDK 默认接口版本（WDDM3_2）排列；后端只清零。 */
typedef struct {
   union {
      struct {
         UINT NullRendering       : 1;
         UINT InitialData         : 1;
         UINT DisableGpuTimeout   : 1;
         UINT SynchronizationOnly : 1;
         UINT HwQueueSupported    : 1;
         UINT NoKmdAccess         : 1;
         UINT TestContext         : 1;
         UINT Reserved            : 25;
      };
      UINT Value;                                     /* 偏移 0 */
   };
} D3DDDI_CREATECONTEXTFLAGS;

/* [SDK: shared/d3dkmthk.h]。后端只填 UNKNOWN。 */
typedef enum {
   D3DKMT_CLIENTHINT_UNKNOWN = 0,
} D3DKMT_CLIENTHINT;

/* [SDK: shared/d3dkmthk.h]：
 * 4×4 + 指针 8 + 4 + 4 + 4 = 36，按 8 对齐补齐到 40。hContext 是出参，
 * 由传输在调用后交给调用方。 */
typedef struct {
   D3DKMT_HANDLE             hDevice;                 /* 偏移 0 */
   UINT                      NodeOrdinal;             /* 偏移 4 */
   UINT                      EngineAffinity;          /* 偏移 8 */
   D3DDDI_CREATECONTEXTFLAGS Flags;                   /* 偏移 12 */
   void                     *pPrivateDriverData;      /* 偏移 16 */
   UINT                      PrivateDriverDataSize;   /* 偏移 24 */
   D3DKMT_CLIENTHINT         ClientHint;              /* 偏移 28 */
   D3DKMT_HANDLE             hContext;                /* 偏移 32 */
} D3DKMT_CREATECONTEXTVIRTUAL;

/* [SDK: shared/d3dkmthk.h] */
typedef struct {
   D3DKMT_HANDLE hContext;                            /* 偏移 0 */
} D3DKMT_DESTROYCONTEXT;

/* ---- 提交 ---- */

/* [SDK: shared/d3dkmthk.h]：一个 32 位位域结构 = 4 */
typedef struct {
   UINT NullRendering     : 1;
   UINT PresentRedirected : 1;
   UINT NoKmdAccess       : 1;
   UINT Reserved          : 29;
} D3DKMT_SUBMITCOMMANDFLAGS;

/* [SDK: shared/d3dkmthk.h]：
 * Commands 8 + CommandLength 4 + Flags 4 + PresentHistoryToken 8 +
 * BroadcastContextCount 4 + BroadcastContext[64] 256（偏移 28）+
 * 4 填充 + pPrivateDriverData 8 + PrivateDriverDataSize 4 + NumPrimaries 4 +
 * WrittenPrimaries[16] 64 + NumHistoryBuffers 4 + 4 填充 +
 * HistoryBufferArray 8 = 384。
 * 传输填 BroadcastContextCount = 1 与 BroadcastContext[0]。 */
typedef struct {
   D3DGPU_VIRTUAL_ADDRESS       Commands;              /* 偏移 0 */
   UINT                         CommandLength;         /* 偏移 8 */
   D3DKMT_SUBMITCOMMANDFLAGS    Flags;                 /* 偏移 12 */
   ULONGLONG                    PresentHistoryToken;   /* 偏移 16 */
   UINT                         BroadcastContextCount; /* 偏移 24 */
   D3DKMT_HANDLE                BroadcastContext[64];  /* 偏移 28 */
   void                        *pPrivateDriverData;    /* 偏移 288 */
   UINT                         PrivateDriverDataSize; /* 偏移 296 */
   UINT                         NumPrimaries;          /* 偏移 300 */
   D3DKMT_HANDLE                WrittenPrimaries[16];  /* 偏移 304 */
   UINT                         NumHistoryBuffers;     /* 偏移 368 */
   D3DKMT_HANDLE               *HistoryBufferArray;    /* 偏移 376 */
} D3DKMT_SUBMITCOMMAND;

/* ---- 硬件队列 ---- */

/* [SDK: shared/d3dukmdt.h]：一个 32 位位域联合体 = 4。
 * 后端只 memset 清零，不置位。 */
typedef struct {
   union {
      struct {
         UINT DisableGpuTimeout   : 1;
         UINT NoBroadcastSignal   : 1;
         UINT NoBroadcastWait     : 1;
         UINT NoKmdAccess         : 1;
         UINT UserModeSubmission  : 1;
         UINT NativeProgressFence : 1;
         UINT TestQueue           : 1;
         UINT Reserved            : 25;
      };
      UINT Value;                                     /* 偏移 0 */
   };
} D3DDDI_CREATEHWQUEUEFLAGS;

/* [SDK: shared/d3dkmthk.h]：
 * 4 + 4 + 4 + 4 填充 + 指针 8 + 4 + 4 + 指针 8 + 8 = 48。
 * hHwContext 与出参 hHwQueue 在传输表里提成 uint64_t 参数，结构里仍按 SDK
 * 32 位 D3DKMT_HANDLE 声明，由传输写入与读出。 */
typedef struct {
   D3DKMT_HANDLE                hHwContext;            /* 偏移 0 */
   D3DDDI_CREATEHWQUEUEFLAGS    Flags;                 /* 偏移 4 */
   UINT                         PrivateDriverDataSize; /* 偏移 8 */
   void                        *pPrivateDriverData;    /* 偏移 16 */
   D3DKMT_HANDLE                hHwQueue;              /* 偏移 24 */
   D3DKMT_HANDLE                hHwQueueProgressFence; /* 偏移 28 */
   void                        *HwQueueProgressFenceCPUVirtualAddress;  /* 偏移 32 */
   D3DGPU_VIRTUAL_ADDRESS       HwQueueProgressFenceGPUVirtualAddress;  /* 偏移 40 */
} D3DKMT_CREATEHWQUEUE;

/* [SDK: shared/d3dkmthk.h]：
 * 4 + 4 填充 + 8 + 8 + 4 + 4 + 指针 8 + 4 + 4 填充 + 指针 8 = 56。
 * WrittenPrimaries 在 SDK 里是指针（不是 D3DKMT_SUBMITCOMMAND 那样的定长数组）。
 * hHwQueue 由传输按 uint64_t 参数填。 */
typedef struct {
   D3DKMT_HANDLE                hHwQueue;              /* 偏移 0 */
   UINT64                       HwQueueProgressFenceId;/* 偏移 8 */
   D3DGPU_VIRTUAL_ADDRESS       CommandBuffer;         /* 偏移 16 */
   UINT                         CommandLength;         /* 偏移 24 */
   UINT                         PrivateDriverDataSize; /* 偏移 28 */
   void                        *pPrivateDriverData;    /* 偏移 32 */
   UINT                         NumPrimaries;          /* 偏移 40 */
   const D3DKMT_HANDLE         *WrittenPrimaries;      /* 偏移 48 */
} D3DKMT_SUBMITCOMMANDTOHWQUEUE;

/* [SDK: shared/d3dkmthk.h]：
 * 4 + 4 + 指针 8 + 指针 8 = 24。hHwQueue 由传输按 uint64_t 参数填。 */
typedef struct {
   D3DKMT_HANDLE                hHwQueue;              /* 偏移 0 */
   UINT                         ObjectCount;           /* 偏移 4 */
   const D3DKMT_HANDLE         *ObjectHandleArray;     /* 偏移 8 */
   const UINT64                *FenceValueArray;       /* 偏移 16 */
} D3DKMT_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE;

/* [SDK: shared/d3dkmthk.h]：
 * 4 + 4 + 指针 8 + 4 + 4 填充 + 指针 8 + 指针 8 = 40。
 * BroadcastHwQueueCount 恒 1，BroadcastHwQueueArray 指向调用方的一个元素，
 * 第 0 项由传输按 uint64_t 参数填。 */
typedef struct {
   D3DDDICB_SIGNALFLAGS         Flags;                 /* 偏移 0 */
   ULONG                        BroadcastHwQueueCount; /* 偏移 4 */
   const D3DKMT_HANDLE         *BroadcastHwQueueArray; /* 偏移 8 */
   UINT                         ObjectCount;           /* 偏移 16 */
   const D3DKMT_HANDLE         *ObjectHandleArray;     /* 偏移 24 */
   const UINT64                *FenceValueArray;       /* 偏移 32 */
} D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE;

_Static_assert(sizeof(D3DDDI_SYNCHRONIZATIONOBJECT_TYPE) == 4,
               "D3DDDI_SYNCHRONIZATIONOBJECT_TYPE must be 4 bytes");
_Static_assert(sizeof(D3DDDI_SYNCHRONIZATIONOBJECT_FLAGS) == 4,
               "D3DDDI_SYNCHRONIZATIONOBJECT_FLAGS must be 4 bytes");
_Static_assert(sizeof(D3DDDI_SYNCHRONIZATIONOBJECTINFO2) == 80,
               "D3DDDI_SYNCHRONIZATIONOBJECTINFO2 must be 80 bytes");
_Static_assert(offsetof(D3DDDI_SYNCHRONIZATIONOBJECTINFO2, Type) == 0,
               "D3DDDI_SYNCHRONIZATIONOBJECTINFO2.Type offset");
_Static_assert(offsetof(D3DDDI_SYNCHRONIZATIONOBJECTINFO2, Flags) == 4,
               "D3DDDI_SYNCHRONIZATIONOBJECTINFO2.Flags offset");
_Static_assert(offsetof(D3DDDI_SYNCHRONIZATIONOBJECTINFO2, MonitoredFence) == 8,
               "D3DDDI_SYNCHRONIZATIONOBJECTINFO2.MonitoredFence offset");
_Static_assert(offsetof(D3DDDI_SYNCHRONIZATIONOBJECTINFO2,
                        MonitoredFence.InitialFenceValue) == 8,
               "D3DDDI_SYNCHRONIZATIONOBJECTINFO2.MonitoredFence.InitialFenceValue offset");
_Static_assert(offsetof(D3DDDI_SYNCHRONIZATIONOBJECTINFO2,
                        MonitoredFence.FenceValueCPUVirtualAddress) == 16,
               "D3DDDI_SYNCHRONIZATIONOBJECTINFO2.MonitoredFence.FenceValueCPUVirtualAddress offset");
_Static_assert(offsetof(D3DDDI_SYNCHRONIZATIONOBJECTINFO2,
                        MonitoredFence.FenceValueGPUVirtualAddress) == 24,
               "D3DDDI_SYNCHRONIZATIONOBJECTINFO2.MonitoredFence.FenceValueGPUVirtualAddress offset");
_Static_assert(offsetof(D3DDDI_SYNCHRONIZATIONOBJECTINFO2,
                        MonitoredFence.EngineAffinity) == 32,
               "D3DDDI_SYNCHRONIZATIONOBJECTINFO2.MonitoredFence.EngineAffinity offset");
_Static_assert(offsetof(D3DDDI_SYNCHRONIZATIONOBJECTINFO2,
                        MonitoredFence.Padding) == 36,
               "D3DDDI_SYNCHRONIZATIONOBJECTINFO2.MonitoredFence.Padding offset");
_Static_assert(offsetof(D3DDDI_SYNCHRONIZATIONOBJECTINFO2, SharedHandle) == 72,
               "D3DDDI_SYNCHRONIZATIONOBJECTINFO2.SharedHandle offset");
_Static_assert(sizeof(D3DKMT_CREATESYNCHRONIZATIONOBJECT2) == 96,
               "D3DKMT_CREATESYNCHRONIZATIONOBJECT2 must be 96 bytes");
_Static_assert(offsetof(D3DKMT_CREATESYNCHRONIZATIONOBJECT2, Info) == 8,
               "D3DKMT_CREATESYNCHRONIZATIONOBJECT2.Info offset");
_Static_assert(offsetof(D3DKMT_CREATESYNCHRONIZATIONOBJECT2, hSyncObject) == 88,
               "D3DKMT_CREATESYNCHRONIZATIONOBJECT2.hSyncObject offset");
_Static_assert(sizeof(D3DKMT_DESTROYSYNCHRONIZATIONOBJECT) == 4,
               "D3DKMT_DESTROYSYNCHRONIZATIONOBJECT must be 4 bytes");
_Static_assert(sizeof(D3DDDICB_SIGNALFLAGS) == 4,
               "D3DDDICB_SIGNALFLAGS must be 4 bytes");
_Static_assert(sizeof(D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU) == 32,
               "D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU must be 32 bytes");
_Static_assert(offsetof(D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU,
                        ObjectCount) == 4,
               "D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU.ObjectCount offset");
_Static_assert(offsetof(D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU,
                        ObjectHandleArray) == 8,
               "D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU.ObjectHandleArray offset");
_Static_assert(offsetof(D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU,
                        FenceValueArray) == 16,
               "D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU.FenceValueArray offset");
_Static_assert(offsetof(D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU,
                        Flags) == 24,
               "D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU.Flags offset");
_Static_assert(sizeof(D3DDDI_WAITFORSYNCHRONIZATIONOBJECTFROMCPU_FLAGS) == 4,
               "D3DDDI_WAITFORSYNCHRONIZATIONOBJECTFROMCPU_FLAGS must be 4 bytes");
_Static_assert(sizeof(D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU) == 40,
               "D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU must be 40 bytes");
_Static_assert(offsetof(D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU,
                        hAsyncEvent) == 24,
               "D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU.hAsyncEvent offset");
_Static_assert(offsetof(D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU,
                        Flags) == 32,
               "D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU.Flags offset");
_Static_assert(sizeof(D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU) == 80,
               "D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU must be 80 bytes");
_Static_assert(offsetof(D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU,
                        ObjectCount) == 4,
               "D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU.ObjectCount offset");
_Static_assert(offsetof(D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU,
                        ObjectHandleArray) == 8,
               "D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU.ObjectHandleArray offset");
_Static_assert(offsetof(D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU,
                        MonitoredFenceValueArray) == 16,
               "D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU.MonitoredFenceValueArray offset");
_Static_assert(sizeof(D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2) == 96,
               "D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 must be 96 bytes");
_Static_assert(offsetof(D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2,
                        ObjectHandleArray) == 8,
               "D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2.ObjectHandleArray offset");
_Static_assert(offsetof(D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2,
                        Flags) == 16,
               "D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2.Flags offset");
_Static_assert(offsetof(D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2,
                        BroadcastContextCount) == 20,
               "D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2.BroadcastContextCount offset");
_Static_assert(offsetof(D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2,
                        BroadcastContextArray) == 24,
               "D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2.BroadcastContextArray offset");
_Static_assert(offsetof(D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2,
                        MonitoredFenceValueArray) == 32,
               "D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2.MonitoredFenceValueArray offset");
_Static_assert(sizeof(D3DDDI_ESCAPEFLAGS) == 4,
               "D3DDDI_ESCAPEFLAGS must be 4 bytes");
_Static_assert(sizeof(D3DKMT_ESCAPE) == 32,
               "D3DKMT_ESCAPE must be 32 bytes");
_Static_assert(offsetof(D3DKMT_ESCAPE, Type) == 8,
               "D3DKMT_ESCAPE.Type offset");
_Static_assert(offsetof(D3DKMT_ESCAPE, Flags) == 12,
               "D3DKMT_ESCAPE.Flags offset");
_Static_assert(offsetof(D3DKMT_ESCAPE, pPrivateDriverData) == 16,
               "D3DKMT_ESCAPE.pPrivateDriverData offset");
_Static_assert(offsetof(D3DKMT_ESCAPE, PrivateDriverDataSize) == 24,
               "D3DKMT_ESCAPE.PrivateDriverDataSize offset");
_Static_assert(offsetof(D3DKMT_ESCAPE, hContext) == 28,
               "D3DKMT_ESCAPE.hContext offset");
_Static_assert(sizeof(D3DDDI_CREATECONTEXTFLAGS) == 4,
               "D3DDDI_CREATECONTEXTFLAGS must be 4 bytes");
_Static_assert(sizeof(D3DKMT_CREATECONTEXTVIRTUAL) == 40,
               "D3DKMT_CREATECONTEXTVIRTUAL must be 40 bytes");
_Static_assert(offsetof(D3DKMT_CREATECONTEXTVIRTUAL, NodeOrdinal) == 4,
               "D3DKMT_CREATECONTEXTVIRTUAL.NodeOrdinal offset");
_Static_assert(offsetof(D3DKMT_CREATECONTEXTVIRTUAL, EngineAffinity) == 8,
               "D3DKMT_CREATECONTEXTVIRTUAL.EngineAffinity offset");
_Static_assert(offsetof(D3DKMT_CREATECONTEXTVIRTUAL, Flags) == 12,
               "D3DKMT_CREATECONTEXTVIRTUAL.Flags offset");
_Static_assert(offsetof(D3DKMT_CREATECONTEXTVIRTUAL,
                        pPrivateDriverData) == 16,
               "D3DKMT_CREATECONTEXTVIRTUAL.pPrivateDriverData offset");
_Static_assert(offsetof(D3DKMT_CREATECONTEXTVIRTUAL,
                        PrivateDriverDataSize) == 24,
               "D3DKMT_CREATECONTEXTVIRTUAL.PrivateDriverDataSize offset");
_Static_assert(offsetof(D3DKMT_CREATECONTEXTVIRTUAL, ClientHint) == 28,
               "D3DKMT_CREATECONTEXTVIRTUAL.ClientHint offset");
_Static_assert(offsetof(D3DKMT_CREATECONTEXTVIRTUAL, hContext) == 32,
               "D3DKMT_CREATECONTEXTVIRTUAL.hContext offset");
_Static_assert(sizeof(D3DKMT_DESTROYCONTEXT) == 4,
               "D3DKMT_DESTROYCONTEXT must be 4 bytes");
_Static_assert(sizeof(D3DKMT_SUBMITCOMMANDFLAGS) == 4,
               "D3DKMT_SUBMITCOMMANDFLAGS must be 4 bytes");
_Static_assert(sizeof(D3DKMT_SUBMITCOMMAND) == 384,
               "D3DKMT_SUBMITCOMMAND must be 384 bytes");
_Static_assert(offsetof(D3DKMT_SUBMITCOMMAND, CommandLength) == 8,
               "D3DKMT_SUBMITCOMMAND.CommandLength offset");
_Static_assert(offsetof(D3DKMT_SUBMITCOMMAND, Flags) == 12,
               "D3DKMT_SUBMITCOMMAND.Flags offset");
_Static_assert(offsetof(D3DKMT_SUBMITCOMMAND, PresentHistoryToken) == 16,
               "D3DKMT_SUBMITCOMMAND.PresentHistoryToken offset");
_Static_assert(offsetof(D3DKMT_SUBMITCOMMAND, BroadcastContextCount) == 24,
               "D3DKMT_SUBMITCOMMAND.BroadcastContextCount offset");
_Static_assert(offsetof(D3DKMT_SUBMITCOMMAND, BroadcastContext) == 28,
               "D3DKMT_SUBMITCOMMAND.BroadcastContext offset");
_Static_assert(offsetof(D3DKMT_SUBMITCOMMAND, pPrivateDriverData) == 288,
               "D3DKMT_SUBMITCOMMAND.pPrivateDriverData offset");
_Static_assert(offsetof(D3DKMT_SUBMITCOMMAND, PrivateDriverDataSize) == 296,
               "D3DKMT_SUBMITCOMMAND.PrivateDriverDataSize offset");
_Static_assert(offsetof(D3DKMT_SUBMITCOMMAND, NumPrimaries) == 300,
               "D3DKMT_SUBMITCOMMAND.NumPrimaries offset");
_Static_assert(offsetof(D3DKMT_SUBMITCOMMAND, WrittenPrimaries) == 304,
               "D3DKMT_SUBMITCOMMAND.WrittenPrimaries offset");
_Static_assert(offsetof(D3DKMT_SUBMITCOMMAND, NumHistoryBuffers) == 368,
               "D3DKMT_SUBMITCOMMAND.NumHistoryBuffers offset");
_Static_assert(offsetof(D3DKMT_SUBMITCOMMAND, HistoryBufferArray) == 376,
               "D3DKMT_SUBMITCOMMAND.HistoryBufferArray offset");

_Static_assert(sizeof(D3DDDI_CREATEHWQUEUEFLAGS) == 4,
               "D3DDDI_CREATEHWQUEUEFLAGS must be 4 bytes");
_Static_assert(sizeof(D3DKMT_CREATEHWQUEUE) == 48,
               "D3DKMT_CREATEHWQUEUE must be 48 bytes");
_Static_assert(offsetof(D3DKMT_CREATEHWQUEUE, hHwContext) == 0,
               "D3DKMT_CREATEHWQUEUE.hHwContext offset");
_Static_assert(offsetof(D3DKMT_CREATEHWQUEUE, Flags) == 4,
               "D3DKMT_CREATEHWQUEUE.Flags offset");
_Static_assert(offsetof(D3DKMT_CREATEHWQUEUE, PrivateDriverDataSize) == 8,
               "D3DKMT_CREATEHWQUEUE.PrivateDriverDataSize offset");
_Static_assert(offsetof(D3DKMT_CREATEHWQUEUE, pPrivateDriverData) == 16,
               "D3DKMT_CREATEHWQUEUE.pPrivateDriverData offset");
_Static_assert(offsetof(D3DKMT_CREATEHWQUEUE, hHwQueue) == 24,
               "D3DKMT_CREATEHWQUEUE.hHwQueue offset");
_Static_assert(offsetof(D3DKMT_CREATEHWQUEUE, hHwQueueProgressFence) == 28,
               "D3DKMT_CREATEHWQUEUE.hHwQueueProgressFence offset");
_Static_assert(offsetof(D3DKMT_CREATEHWQUEUE,
                        HwQueueProgressFenceCPUVirtualAddress) == 32,
               "D3DKMT_CREATEHWQUEUE.HwQueueProgressFenceCPUVirtualAddress offset");
_Static_assert(offsetof(D3DKMT_CREATEHWQUEUE,
                        HwQueueProgressFenceGPUVirtualAddress) == 40,
               "D3DKMT_CREATEHWQUEUE.HwQueueProgressFenceGPUVirtualAddress offset");

_Static_assert(sizeof(D3DKMT_SUBMITCOMMANDTOHWQUEUE) == 56,
               "D3DKMT_SUBMITCOMMANDTOHWQUEUE must be 56 bytes");
_Static_assert(offsetof(D3DKMT_SUBMITCOMMANDTOHWQUEUE, hHwQueue) == 0,
               "D3DKMT_SUBMITCOMMANDTOHWQUEUE.hHwQueue offset");
_Static_assert(offsetof(D3DKMT_SUBMITCOMMANDTOHWQUEUE,
                        HwQueueProgressFenceId) == 8,
               "D3DKMT_SUBMITCOMMANDTOHWQUEUE.HwQueueProgressFenceId offset");
_Static_assert(offsetof(D3DKMT_SUBMITCOMMANDTOHWQUEUE, CommandBuffer) == 16,
               "D3DKMT_SUBMITCOMMANDTOHWQUEUE.CommandBuffer offset");
_Static_assert(offsetof(D3DKMT_SUBMITCOMMANDTOHWQUEUE, CommandLength) == 24,
               "D3DKMT_SUBMITCOMMANDTOHWQUEUE.CommandLength offset");
_Static_assert(offsetof(D3DKMT_SUBMITCOMMANDTOHWQUEUE,
                        PrivateDriverDataSize) == 28,
               "D3DKMT_SUBMITCOMMANDTOHWQUEUE.PrivateDriverDataSize offset");
_Static_assert(offsetof(D3DKMT_SUBMITCOMMANDTOHWQUEUE,
                        pPrivateDriverData) == 32,
               "D3DKMT_SUBMITCOMMANDTOHWQUEUE.pPrivateDriverData offset");
_Static_assert(offsetof(D3DKMT_SUBMITCOMMANDTOHWQUEUE, NumPrimaries) == 40,
               "D3DKMT_SUBMITCOMMANDTOHWQUEUE.NumPrimaries offset");
_Static_assert(offsetof(D3DKMT_SUBMITCOMMANDTOHWQUEUE, WrittenPrimaries) == 48,
               "D3DKMT_SUBMITCOMMANDTOHWQUEUE.WrittenPrimaries offset");

_Static_assert(sizeof(D3DKMT_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE) == 24,
               "D3DKMT_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE must be 24 bytes");
_Static_assert(offsetof(D3DKMT_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE,
                        hHwQueue) == 0,
               "D3DKMT_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE.hHwQueue offset");
_Static_assert(offsetof(D3DKMT_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE,
                        ObjectCount) == 4,
               "D3DKMT_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE.ObjectCount offset");
_Static_assert(offsetof(D3DKMT_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE,
                        ObjectHandleArray) == 8,
               "D3DKMT_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE.ObjectHandleArray offset");
_Static_assert(offsetof(D3DKMT_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE,
                        FenceValueArray) == 16,
               "D3DKMT_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE.FenceValueArray offset");

_Static_assert(sizeof(D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE) == 40,
               "D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE must be 40 bytes");
_Static_assert(offsetof(D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE, Flags) == 0,
               "D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE.Flags offset");
_Static_assert(offsetof(D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE,
                        BroadcastHwQueueCount) == 4,
               "D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE.BroadcastHwQueueCount offset");
_Static_assert(offsetof(D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE,
                        BroadcastHwQueueArray) == 8,
               "D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE.BroadcastHwQueueArray offset");
_Static_assert(offsetof(D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE,
                        ObjectCount) == 16,
               "D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE.ObjectCount offset");
_Static_assert(offsetof(D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE,
                        ObjectHandleArray) == 24,
               "D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE.ObjectHandleArray offset");
_Static_assert(offsetof(D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE,
                        FenceValueArray) == 32,
               "D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE.FenceValueArray offset");

#endif /* PAN_WDDM && !_WIN32 */
