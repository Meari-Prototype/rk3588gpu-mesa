/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VRT-LNX-DXG

/*
 * Linux 来宾的 WDDM 后端：分配、锁、GPU 地址、驻留与分页队列的 ABI 结构。
 *
 * 覆盖以下传输入口用到的全部结构：
 *   create_allocation2、destroy_allocation2、lock2、unlock2、
 *   offer_allocations、reclaim_allocations、create_paging_queue、
 *   destroy_paging_queue、map_gpu_virtual_address、free_gpu_virtual_address、
 *   make_resident、reserve_gpu_virtual_address、query_resource_info_from_nt_handle、
 *   open_resource_from_nt_handle、destroy_keyed_mutex。
 *
 * 结构按 Windows SDK 头的字段顺序与名字声明，不包含 SDK 头；每个结构旁写
 * [SDK: 头文件:行号]，声明后核对大小与关键字段偏移。期望值按 Windows 的
 * 64 位 ABI 手算（宽度规则见 pan_wddm_abi.h）。这些结构都没有字符串字段，
 * 不涉及 WCHAR 宽度。
 *
 * 只在 Linux 来宾档生效；Windows 档包含它不产生任何声明，类型仍由
 * windows.h 与 d3dkmthk.h 提供。
 */

#pragma once

#include "pan_wddm_abi.h"

#if defined(PAN_WDDM) && !defined(_WIN32)

/* 本文件用到的辅助类型 */
typedef uint64_t D3DGPU_VIRTUAL_ADDRESS;        /* [SDK: shared/d3dukmdt.h] */
typedef uint64_t D3DGPU_SIZE_T;                 /* [SDK: shared/d3dukmdt.h] */
typedef uint64_t UINT64;                        /* [SDK: shared/basetsd.h] */
typedef uint64_t ULONG_PTR;                     /* [SDK: shared/basetsd.h] */
typedef UINT D3DDDI_VIDEO_PRESENT_SOURCE_ID;    /* [SDK: shared/d3dukmdt.h] */

/* ---- 建分配与销毁分配 ---- */

/* [SDK: shared/d3dkmthk.h]：一个 32 位位域结构 = 4。
 * 字段随接口版本增加；这里按 SDK 的默认接口版本（WDDM3_2）声明。后端只
 * memset 清零，不逐位置位。 */
typedef struct {
   UINT CreateResource            : 1;
   UINT CreateShared              : 1;
   UINT NonSecure                 : 1;
   UINT CreateProtected           : 1;
   UINT RestrictSharedAccess      : 1;
   UINT ExistingSysMem            : 1;
   UINT NtSecuritySharing         : 1;
   UINT ReadOnly                  : 1;
   UINT CreateWriteCombined       : 1;
   UINT CreateCached              : 1;
   UINT SwapChainBackBuffer       : 1;
   UINT CrossAdapter              : 1;
   UINT OpenCrossAdapter          : 1;
   UINT PartialSharedCreation     : 1;
   UINT Zeroed                    : 1;
   UINT WriteWatch                : 1;
   UINT StandardAllocation        : 1;
   UINT ExistingSection           : 1;
   UINT AllowNotZeroed            : 1;
   UINT PhysicallyContiguous      : 1;
   UINT NoKmdAccess               : 1;
   UINT SharedDisplayable         : 1;
   UINT NoImplicitSynchronization : 1;
   UINT Reserved                  : 9;
} D3DKMT_CREATEALLOCATIONFLAGS;

/* [SDK: shared/d3dukmdt.h]：4 + 4 填充 + 8 + 8 + 4 + 4 + 4 + 4 填充 +
 * 8 + 8 + 5×8 = 96。GpuVirtualAddress 与 Priority 之后都按 8 对齐。 */
typedef struct {
   D3DKMT_HANDLE hAllocation;                       /* 偏移 0 */
   union {
      HANDLE      hSection;                         /* 偏移 8 */
      const void *pSystemMem;
   };
   void         *pPrivateDriverData;                /* 偏移 16 */
   UINT          PrivateDriverDataSize;             /* 偏移 24 */
   D3DDDI_VIDEO_PRESENT_SOURCE_ID VidPnSourceId;    /* 偏移 28 */
   union {
      struct {
         UINT Primary          : 1;
         UINT Stereo           : 1;
         UINT OverridePriority : 1;
         UINT Reserved         : 29;
      };
      UINT Value;                                   /* 偏移 32 */
   } Flags;
   D3DGPU_VIRTUAL_ADDRESS GpuVirtualAddress;        /* 偏移 40 */
   union {
      UINT    Priority;                             /* 偏移 48 */
      ULONG_PTR Unused;
   };
   ULONG_PTR Reserved[5];                           /* 偏移 56 */
} D3DDDI_ALLOCATIONINFO2;

/* [SDK: shared/d3dkmthk.h]：4 + 4 + 4 + 4 填充 + 8 + 4 + 4 填充 +
 * 8 + 4 + 4 + 8 + 4 + 4 填充 + 8 = 72。两个联合体都按 8 对齐。 */
typedef struct {
   D3DKMT_HANDLE hDevice;                           /* 偏移 0 */
   D3DKMT_HANDLE hResource;                         /* 偏移 4 */
   D3DKMT_HANDLE hGlobalShare;                      /* 偏移 8 */
   const void   *pPrivateRuntimeData;               /* 偏移 16 */
   UINT          PrivateRuntimeDataSize;            /* 偏移 24 */
   union {
      const void *pPrivateDriverData;               /* 偏移 32 */
      uint64_t    AlignUnionTo64_1;
   };
   UINT          PrivateDriverDataSize;             /* 偏移 40 */
   UINT          NumAllocations;                    /* 偏移 44 */
   union {
      D3DDDI_ALLOCATIONINFO2 *pAllocationInfo2;     /* 偏移 48 */
      uint64_t                AlignUnionTo64_2;
   };
   D3DKMT_CREATEALLOCATIONFLAGS Flags;              /* 偏移 56 */
   HANDLE        hPrivateRuntimeResourceHandle;     /* 偏移 64 */
} D3DKMT_CREATEALLOCATION;

/* [SDK: shared/d3dukmdt.h]：一个 32 位位域联合体 = 4 */
typedef union {
   struct {
      UINT AssumeNotInUse     : 1;
      UINT SynchronousDestroy : 1;
      UINT Reserved           : 29;
      UINT SystemUseOnly      : 1;
   };
   UINT Value;                                      /* 偏移 0 */
} D3DDDICB_DESTROYALLOCATION2FLAGS;

/* [SDK: shared/d3dkmthk.h]：4 + 4 + 8 + 4 + 4 = 24，对齐 8 */
typedef struct {
   D3DKMT_HANDLE                     hDevice;       /* 偏移 0 */
   D3DKMT_HANDLE                     hResource;     /* 偏移 4 */
   const D3DKMT_HANDLE              *phAllocationList; /* 偏移 8 */
   UINT                              AllocationCount;  /* 偏移 16 */
   D3DDDICB_DESTROYALLOCATION2FLAGS  Flags;         /* 偏移 20 */
} D3DKMT_DESTROYALLOCATION2;

_Static_assert(sizeof(D3DKMT_CREATEALLOCATIONFLAGS) == 4,
               "D3DKMT_CREATEALLOCATIONFLAGS must be 4 bytes");
_Static_assert(sizeof(D3DDDI_ALLOCATIONINFO2) == 96,
               "D3DDDI_ALLOCATIONINFO2 must be 96 bytes");
_Static_assert(offsetof(D3DDDI_ALLOCATIONINFO2, hSection) == 8,
               "D3DDDI_ALLOCATIONINFO2.hSection offset");
_Static_assert(offsetof(D3DDDI_ALLOCATIONINFO2, pPrivateDriverData) == 16,
               "D3DDDI_ALLOCATIONINFO2.pPrivateDriverData offset");
_Static_assert(offsetof(D3DDDI_ALLOCATIONINFO2, VidPnSourceId) == 28,
               "D3DDDI_ALLOCATIONINFO2.VidPnSourceId offset");
_Static_assert(offsetof(D3DDDI_ALLOCATIONINFO2, Flags) == 32,
               "D3DDDI_ALLOCATIONINFO2.Flags offset");
_Static_assert(offsetof(D3DDDI_ALLOCATIONINFO2, GpuVirtualAddress) == 40,
               "D3DDDI_ALLOCATIONINFO2.GpuVirtualAddress offset");
_Static_assert(offsetof(D3DDDI_ALLOCATIONINFO2, Reserved) == 56,
               "D3DDDI_ALLOCATIONINFO2.Reserved offset");
_Static_assert(sizeof(D3DKMT_CREATEALLOCATION) == 72,
               "D3DKMT_CREATEALLOCATION must be 72 bytes");
_Static_assert(offsetof(D3DKMT_CREATEALLOCATION, hGlobalShare) == 8,
               "D3DKMT_CREATEALLOCATION.hGlobalShare offset");
_Static_assert(offsetof(D3DKMT_CREATEALLOCATION, pPrivateRuntimeData) == 16,
               "D3DKMT_CREATEALLOCATION.pPrivateRuntimeData offset");
_Static_assert(offsetof(D3DKMT_CREATEALLOCATION, pPrivateDriverData) == 32,
               "D3DKMT_CREATEALLOCATION.pPrivateDriverData offset");
_Static_assert(offsetof(D3DKMT_CREATEALLOCATION, PrivateDriverDataSize) == 40,
               "D3DKMT_CREATEALLOCATION.PrivateDriverDataSize offset");
_Static_assert(offsetof(D3DKMT_CREATEALLOCATION, NumAllocations) == 44,
               "D3DKMT_CREATEALLOCATION.NumAllocations offset");
_Static_assert(offsetof(D3DKMT_CREATEALLOCATION, pAllocationInfo2) == 48,
               "D3DKMT_CREATEALLOCATION.pAllocationInfo2 offset");
_Static_assert(offsetof(D3DKMT_CREATEALLOCATION, Flags) == 56,
               "D3DKMT_CREATEALLOCATION.Flags offset");
_Static_assert(offsetof(D3DKMT_CREATEALLOCATION,
                        hPrivateRuntimeResourceHandle) == 64,
               "D3DKMT_CREATEALLOCATION.hPrivateRuntimeResourceHandle offset");
_Static_assert(sizeof(D3DDDICB_DESTROYALLOCATION2FLAGS) == 4,
               "D3DDDICB_DESTROYALLOCATION2FLAGS must be 4 bytes");
_Static_assert(sizeof(D3DKMT_DESTROYALLOCATION2) == 24,
               "D3DKMT_DESTROYALLOCATION2 must be 24 bytes");
_Static_assert(offsetof(D3DKMT_DESTROYALLOCATION2, phAllocationList) == 8,
               "D3DKMT_DESTROYALLOCATION2.phAllocationList offset");
_Static_assert(offsetof(D3DKMT_DESTROYALLOCATION2, AllocationCount) == 16,
               "D3DKMT_DESTROYALLOCATION2.AllocationCount offset");
_Static_assert(offsetof(D3DKMT_DESTROYALLOCATION2, Flags) == 20,
               "D3DKMT_DESTROYALLOCATION2.Flags offset");

/* ---- CPU 映射：Lock2 / Unlock2 ---- */

/* [SDK: shared/d3dukmdt.h]：一个 32 位位域联合体 = 4 */
typedef union {
   struct {
      UINT Reserved : 32;
   };
   UINT Value;                                      /* 偏移 0 */
} D3DDDICB_LOCK2FLAGS;

/* [SDK: shared/d3dkmthk.h]：4 + 4 + 4 + 4 填充 + 8 = 24 */
typedef struct {
   D3DKMT_HANDLE      hDevice;                      /* 偏移 0 */
   D3DKMT_HANDLE      hAllocation;                  /* 偏移 4 */
   D3DDDICB_LOCK2FLAGS Flags;                       /* 偏移 8 */
   void              *pData;                        /* 偏移 16 */
} D3DKMT_LOCK2;

/* [SDK: shared/d3dkmthk.h]：4 + 4 = 8 */
typedef struct {
   D3DKMT_HANDLE hDevice;                           /* 偏移 0 */
   D3DKMT_HANDLE hAllocation;                       /* 偏移 4 */
} D3DKMT_UNLOCK2;

_Static_assert(sizeof(D3DDDICB_LOCK2FLAGS) == 4,
               "D3DDDICB_LOCK2FLAGS must be 4 bytes");
_Static_assert(sizeof(D3DKMT_LOCK2) == 24, "D3DKMT_LOCK2 must be 24 bytes");
_Static_assert(offsetof(D3DKMT_LOCK2, hAllocation) == 4,
               "D3DKMT_LOCK2.hAllocation offset");
_Static_assert(offsetof(D3DKMT_LOCK2, Flags) == 8,
               "D3DKMT_LOCK2.Flags offset");
_Static_assert(offsetof(D3DKMT_LOCK2, pData) == 16,
               "D3DKMT_LOCK2.pData offset");
_Static_assert(sizeof(D3DKMT_UNLOCK2) == 8, "D3DKMT_UNLOCK2 must be 8 bytes");
_Static_assert(offsetof(D3DKMT_UNLOCK2, hAllocation) == 4,
               "D3DKMT_UNLOCK2.hAllocation offset");

/* ---- 让出与收回 ---- */

/* [SDK: shared/d3dkmthk.h]：取值从 1 */
typedef enum {
   D3DKMT_OFFER_PRIORITY_LOW    = 1,
   D3DKMT_OFFER_PRIORITY_NORMAL = 2,
   D3DKMT_OFFER_PRIORITY_HIGH   = 3,
   D3DKMT_OFFER_PRIORITY_AUTO   = 4,
} D3DKMT_OFFER_PRIORITY;

/* [SDK: shared/d3dkmthk.h]：一个 32 位位域联合体 = 4 */
typedef union {
   struct {
      UINT OfferImmediately : 1;
      UINT AllowDecommit    : 1;
      UINT Reserved         : 30;
   };
   UINT Value;                                      /* 偏移 0 */
} D3DKMT_OFFER_FLAGS;

/* [SDK: shared/d3dkmthk.h]：4 + 4 填充 + 8 + 8 + 4 + 4 + 4 + 4 填充
 * = 40 */
typedef struct {
   D3DKMT_HANDLE        hDevice;                    /* 偏移 0 */
   D3DKMT_HANDLE       *pResources;                 /* 偏移 8 */
   const D3DKMT_HANDLE *HandleList;                 /* 偏移 16 */
   UINT                 NumAllocations;             /* 偏移 24 */
   D3DKMT_OFFER_PRIORITY Priority;                  /* 偏移 28 */
   D3DKMT_OFFER_FLAGS   Flags;                      /* 偏移 32 */
} D3DKMT_OFFERALLOCATIONS;

/* [SDK: shared/d3dukmdt.h] */
typedef enum {
   D3DDDI_RECLAIM_RESULT_OK            = 0,
   D3DDDI_RECLAIM_RESULT_DISCARDED     = 1,
   D3DDDI_RECLAIM_RESULT_NOT_COMMITTED = 2,
} D3DDDI_RECLAIM_RESULT;

/* [SDK: shared/d3dkmthk.h]：4 + 4 + 8 + 8 + 8 + 8 = 40。
 * pResults 与 pDiscarded 共用一块 8 字节联合体。 */
typedef struct {
   D3DKMT_HANDLE        hPagingQueue;               /* 偏移 0 */
   UINT                 NumAllocations;             /* 偏移 4 */
   D3DKMT_HANDLE       *pResources;                 /* 偏移 8 */
   const D3DKMT_HANDLE *HandleList;                 /* 偏移 16 */
   D3DDDI_RECLAIM_RESULT *pResults;                 /* 偏移 24 */
   UINT64               PagingFenceValue;           /* 偏移 32 */
} D3DKMT_RECLAIMALLOCATIONS2;

_Static_assert(sizeof(D3DKMT_OFFER_PRIORITY) == 4,
               "D3DKMT_OFFER_PRIORITY must be 4 bytes");
_Static_assert(sizeof(D3DKMT_OFFER_FLAGS) == 4,
               "D3DKMT_OFFER_FLAGS must be 4 bytes");
_Static_assert(sizeof(D3DKMT_OFFERALLOCATIONS) == 40,
               "D3DKMT_OFFERALLOCATIONS must be 40 bytes");
_Static_assert(offsetof(D3DKMT_OFFERALLOCATIONS, pResources) == 8,
               "D3DKMT_OFFERALLOCATIONS.pResources offset");
_Static_assert(offsetof(D3DKMT_OFFERALLOCATIONS, HandleList) == 16,
               "D3DKMT_OFFERALLOCATIONS.HandleList offset");
_Static_assert(offsetof(D3DKMT_OFFERALLOCATIONS, NumAllocations) == 24,
               "D3DKMT_OFFERALLOCATIONS.NumAllocations offset");
_Static_assert(offsetof(D3DKMT_OFFERALLOCATIONS, Priority) == 28,
               "D3DKMT_OFFERALLOCATIONS.Priority offset");
_Static_assert(offsetof(D3DKMT_OFFERALLOCATIONS, Flags) == 32,
               "D3DKMT_OFFERALLOCATIONS.Flags offset");
_Static_assert(sizeof(D3DDDI_RECLAIM_RESULT) == 4,
               "D3DDDI_RECLAIM_RESULT must be 4 bytes");
_Static_assert(sizeof(D3DKMT_RECLAIMALLOCATIONS2) == 40,
               "D3DKMT_RECLAIMALLOCATIONS2 must be 40 bytes");
_Static_assert(offsetof(D3DKMT_RECLAIMALLOCATIONS2, NumAllocations) == 4,
               "D3DKMT_RECLAIMALLOCATIONS2.NumAllocations offset");
_Static_assert(offsetof(D3DKMT_RECLAIMALLOCATIONS2, pResources) == 8,
               "D3DKMT_RECLAIMALLOCATIONS2.pResources offset");
_Static_assert(offsetof(D3DKMT_RECLAIMALLOCATIONS2, HandleList) == 16,
               "D3DKMT_RECLAIMALLOCATIONS2.HandleList offset");
_Static_assert(offsetof(D3DKMT_RECLAIMALLOCATIONS2, pResults) == 24,
               "D3DKMT_RECLAIMALLOCATIONS2.pResults offset");
_Static_assert(offsetof(D3DKMT_RECLAIMALLOCATIONS2, PagingFenceValue) == 32,
               "D3DKMT_RECLAIMALLOCATIONS2.PagingFenceValue offset");

/* ---- 分页队列 ---- */

/* [SDK: shared/d3dukmdt.h] */
typedef enum {
   D3DDDI_PAGINGQUEUE_PRIORITY_BELOW_NORMAL = -1,
   D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL       = 0,
   D3DDDI_PAGINGQUEUE_PRIORITY_ABOVE_NORMAL = 1,
} D3DDDI_PAGINGQUEUE_PRIORITY;

/* [SDK: shared/d3dkmthk.h]：4 + 4 + 4 + 4 + 8 + 4 + 4 填充 = 32 */
typedef struct {
   D3DKMT_HANDLE             hDevice;               /* 偏移 0 */
   D3DDDI_PAGINGQUEUE_PRIORITY Priority;            /* 偏移 4 */
   D3DKMT_HANDLE             hPagingQueue;          /* 偏移 8 */
   D3DKMT_HANDLE             hSyncObject;           /* 偏移 12 */
   void                     *FenceValueCPUVirtualAddress; /* 偏移 16 */
   UINT                      PhysicalAdapterIndex;  /* 偏移 24 */
} D3DKMT_CREATEPAGINGQUEUE;

/* [SDK: shared/d3dukmdt.h] */
typedef struct {
   D3DKMT_HANDLE hPagingQueue;                      /* 偏移 0 */
} D3DDDI_DESTROYPAGINGQUEUE;

_Static_assert(sizeof(D3DDDI_PAGINGQUEUE_PRIORITY) == 4,
               "D3DDDI_PAGINGQUEUE_PRIORITY must be 4 bytes");
_Static_assert(sizeof(D3DKMT_CREATEPAGINGQUEUE) == 32,
               "D3DKMT_CREATEPAGINGQUEUE must be 32 bytes");
_Static_assert(offsetof(D3DKMT_CREATEPAGINGQUEUE, Priority) == 4,
               "D3DKMT_CREATEPAGINGQUEUE.Priority offset");
_Static_assert(offsetof(D3DKMT_CREATEPAGINGQUEUE, hPagingQueue) == 8,
               "D3DKMT_CREATEPAGINGQUEUE.hPagingQueue offset");
_Static_assert(offsetof(D3DKMT_CREATEPAGINGQUEUE, hSyncObject) == 12,
               "D3DKMT_CREATEPAGINGQUEUE.hSyncObject offset");
_Static_assert(offsetof(D3DKMT_CREATEPAGINGQUEUE,
                        FenceValueCPUVirtualAddress) == 16,
               "D3DKMT_CREATEPAGINGQUEUE.FenceValueCPUVirtualAddress offset");
_Static_assert(offsetof(D3DKMT_CREATEPAGINGQUEUE, PhysicalAdapterIndex) == 24,
               "D3DKMT_CREATEPAGINGQUEUE.PhysicalAdapterIndex offset");
_Static_assert(sizeof(D3DDDI_DESTROYPAGINGQUEUE) == 4,
               "D3DDDI_DESTROYPAGINGQUEUE must be 4 bytes");

/* ---- GPU 地址：Map / Free / Reserve ---- */

/* [SDK: shared/d3dukmdt.h]：一个 64 位位域联合体 = 8 */
typedef union {
   struct {
      UINT64 Write         : 1;
      UINT64 Execute       : 1;
      UINT64 Zero          : 1;
      UINT64 NoAccess      : 1;
      UINT64 SystemUseOnly : 1;
      UINT64 Reserved      : 59;
   };
   UINT64 Value;                                    /* 偏移 0 */
} D3DDDIGPUVIRTUALADDRESS_PROTECTION_TYPE;

/* [SDK: shared/d3dukmdt.h]：4 + 4 填充 + 8×3 + 4 + 4 填充 + 8×2 +
 * 8 + 8 + 4 + 4 填充 + 8×3 = 104 */
typedef struct {
   D3DKMT_HANDLE                          hPagingQueue;   /* 偏移 0 */
   D3DGPU_VIRTUAL_ADDRESS                 BaseAddress;    /* 偏移 8 */
   D3DGPU_VIRTUAL_ADDRESS                 MinimumAddress; /* 偏移 16 */
   D3DGPU_VIRTUAL_ADDRESS                 MaximumAddress; /* 偏移 24 */
   D3DKMT_HANDLE                          hAllocation;    /* 偏移 32 */
   D3DGPU_SIZE_T                          OffsetInPages;  /* 偏移 40 */
   D3DGPU_SIZE_T                          SizeInPages;    /* 偏移 48 */
   D3DDDIGPUVIRTUALADDRESS_PROTECTION_TYPE Protection;    /* 偏移 56 */
   UINT64                                 DriverProtection; /* 偏移 64 */
   UINT                                   Reserved0;      /* 偏移 72 */
   UINT64                                 Reserved1;      /* 偏移 80 */
   D3DGPU_VIRTUAL_ADDRESS                 VirtualAddress; /* 偏移 88 */
   UINT64                                 PagingFenceValue; /* 偏移 96 */
} D3DDDI_MAPGPUVIRTUALADDRESS;

/* [SDK: shared/d3dkmthk.h]：4 + 4 填充 + 8 + 8 = 24 */
typedef struct {
   D3DKMT_HANDLE          hAdapter;                 /* 偏移 0 */
   D3DGPU_VIRTUAL_ADDRESS BaseAddress;              /* 偏移 8 */
   D3DGPU_SIZE_T          Size;                     /* 偏移 16 */
} D3DKMT_FREEGPUVIRTUALADDRESS;

/* [SDK: shared/d3dukmdt.h] */
typedef enum {
   D3DDDIGPUVIRTUALADDRESS_RESERVE_NO_ACCESS = 0,
   D3DDDIGPUVIRTUALADDRESS_RESERVE_ZERO      = 1,
   D3DDDIGPUVIRTUALADDRESS_RESERVE_NO_COMMIT = 2,
} D3DDDIGPUVIRTUALADDRESS_RESERVATION_TYPE;

/* [SDK: shared/d3dukmdt.h]：4 + 4 填充 + 8×4 + 4 + 4 填充 + 8×4 =
 * 72。首个联合体是 hPagingQueue 与 hAdapter 同址。 */
typedef struct {
   union {
      D3DKMT_HANDLE hPagingQueue;                   /* 偏移 0 */
      D3DKMT_HANDLE hAdapter;
   };
   D3DGPU_VIRTUAL_ADDRESS                 BaseAddress;    /* 偏移 8 */
   D3DGPU_VIRTUAL_ADDRESS                 MinimumAddress; /* 偏移 16 */
   D3DGPU_VIRTUAL_ADDRESS                 MaximumAddress; /* 偏移 24 */
   D3DGPU_SIZE_T                          Size;           /* 偏移 32 */
   union {
      D3DDDIGPUVIRTUALADDRESS_RESERVATION_TYPE ReservationType; /* 偏移 40 */
      UINT                                     Reserved0;
   };
   union {
      UINT64 DriverProtection;                       /* 偏移 48 */
      UINT64 Reserved1;
   };
   D3DGPU_VIRTUAL_ADDRESS                 VirtualAddress; /* 偏移 56 */
   union {
      UINT64 PagingFenceValue;                       /* 偏移 64 */
      UINT64 Reserved2;
   };
} D3DDDI_RESERVEGPUVIRTUALADDRESS;

_Static_assert(sizeof(D3DDDIGPUVIRTUALADDRESS_PROTECTION_TYPE) == 8,
               "D3DDDIGPUVIRTUALADDRESS_PROTECTION_TYPE must be 8 bytes");
_Static_assert(sizeof(D3DDDI_MAPGPUVIRTUALADDRESS) == 104,
               "D3DDDI_MAPGPUVIRTUALADDRESS must be 104 bytes");
_Static_assert(offsetof(D3DDDI_MAPGPUVIRTUALADDRESS, BaseAddress) == 8,
               "D3DDDI_MAPGPUVIRTUALADDRESS.BaseAddress offset");
_Static_assert(offsetof(D3DDDI_MAPGPUVIRTUALADDRESS, hAllocation) == 32,
               "D3DDDI_MAPGPUVIRTUALADDRESS.hAllocation offset");
_Static_assert(offsetof(D3DDDI_MAPGPUVIRTUALADDRESS, OffsetInPages) == 40,
               "D3DDDI_MAPGPUVIRTUALADDRESS.OffsetInPages offset");
_Static_assert(offsetof(D3DDDI_MAPGPUVIRTUALADDRESS, SizeInPages) == 48,
               "D3DDDI_MAPGPUVIRTUALADDRESS.SizeInPages offset");
_Static_assert(offsetof(D3DDDI_MAPGPUVIRTUALADDRESS, Protection) == 56,
               "D3DDDI_MAPGPUVIRTUALADDRESS.Protection offset");
_Static_assert(offsetof(D3DDDI_MAPGPUVIRTUALADDRESS, DriverProtection) == 64,
               "D3DDDI_MAPGPUVIRTUALADDRESS.DriverProtection offset");
_Static_assert(offsetof(D3DDDI_MAPGPUVIRTUALADDRESS, VirtualAddress) == 88,
               "D3DDDI_MAPGPUVIRTUALADDRESS.VirtualAddress offset");
_Static_assert(offsetof(D3DDDI_MAPGPUVIRTUALADDRESS, PagingFenceValue) == 96,
               "D3DDDI_MAPGPUVIRTUALADDRESS.PagingFenceValue offset");
_Static_assert(sizeof(D3DKMT_FREEGPUVIRTUALADDRESS) == 24,
               "D3DKMT_FREEGPUVIRTUALADDRESS must be 24 bytes");
_Static_assert(offsetof(D3DKMT_FREEGPUVIRTUALADDRESS, BaseAddress) == 8,
               "D3DKMT_FREEGPUVIRTUALADDRESS.BaseAddress offset");
_Static_assert(offsetof(D3DKMT_FREEGPUVIRTUALADDRESS, Size) == 16,
               "D3DKMT_FREEGPUVIRTUALADDRESS.Size offset");
_Static_assert(sizeof(D3DDDIGPUVIRTUALADDRESS_RESERVATION_TYPE) == 4,
               "D3DDDIGPUVIRTUALADDRESS_RESERVATION_TYPE must be 4 bytes");
_Static_assert(sizeof(D3DDDI_RESERVEGPUVIRTUALADDRESS) == 72,
               "D3DDDI_RESERVEGPUVIRTUALADDRESS must be 72 bytes");
_Static_assert(offsetof(D3DDDI_RESERVEGPUVIRTUALADDRESS, hAdapter) == 0,
               "D3DDDI_RESERVEGPUVIRTUALADDRESS.hAdapter offset");
_Static_assert(offsetof(D3DDDI_RESERVEGPUVIRTUALADDRESS, BaseAddress) == 8,
               "D3DDDI_RESERVEGPUVIRTUALADDRESS.BaseAddress offset");
_Static_assert(offsetof(D3DDDI_RESERVEGPUVIRTUALADDRESS, Size) == 32,
               "D3DDDI_RESERVEGPUVIRTUALADDRESS.Size offset");
_Static_assert(offsetof(D3DDDI_RESERVEGPUVIRTUALADDRESS, ReservationType) == 40,
               "D3DDDI_RESERVEGPUVIRTUALADDRESS.ReservationType offset");
_Static_assert(offsetof(D3DDDI_RESERVEGPUVIRTUALADDRESS, VirtualAddress) == 56,
               "D3DDDI_RESERVEGPUVIRTUALADDRESS.VirtualAddress offset");
_Static_assert(offsetof(D3DDDI_RESERVEGPUVIRTUALADDRESS, PagingFenceValue) == 64,
               "D3DDDI_RESERVEGPUVIRTUALADDRESS.PagingFenceValue offset");

/* ---- GPU 地址：页表更新（UpdateGpuVirtualAddress） ---- */

/* [SDK: shared/d3dukmdt.h]（10.0.26100.0） */
typedef enum {
   D3DDDI_UPDATEGPUVIRTUALADDRESS_MAP         = 0,
   D3DDDI_UPDATEGPUVIRTUALADDRESS_UNMAP       = 1,
   D3DDDI_UPDATEGPUVIRTUALADDRESS_COPY        = 2,
   D3DDDI_UPDATEGPUVIRTUALADDRESS_MAP_PROTECT = 3,
} D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION_TYPE;

/* [SDK: shared/d3dukmdt.h]（10.0.26100.0）4 + 4 填充 + 联合体 56 = 64。
 * 联合体里最长的是 MapProtect：8 + 8 + 4 + 4 填充 + 8 + 8 + 8 + 8 = 56；Map 是它的
 * 前 40 字节，Unmap 与 Copy 各 24。 */
typedef struct {
   D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION_TYPE OperationType; /* 偏移 0 */
   union {
      struct {
         D3DGPU_VIRTUAL_ADDRESS BaseAddress;             /* 偏移 8 */
         D3DGPU_SIZE_T          SizeInBytes;             /* 偏移 16 */
         D3DKMT_HANDLE          hAllocation;             /* 偏移 24 */
         D3DGPU_SIZE_T          AllocationOffsetInBytes; /* 偏移 32 */
         D3DGPU_SIZE_T          AllocationSizeInBytes;   /* 偏移 40 */
      } Map;
      struct {
         D3DGPU_VIRTUAL_ADDRESS                  BaseAddress;
         D3DGPU_SIZE_T                           SizeInBytes;
         D3DKMT_HANDLE                           hAllocation;
         D3DGPU_SIZE_T                           AllocationOffsetInBytes;
         D3DGPU_SIZE_T                           AllocationSizeInBytes;
         D3DDDIGPUVIRTUALADDRESS_PROTECTION_TYPE Protection;       /* 偏移 48 */
         UINT64                                  DriverProtection; /* 偏移 56 */
      } MapProtect;
      struct {
         D3DGPU_VIRTUAL_ADDRESS                  BaseAddress;
         D3DGPU_SIZE_T                           SizeInBytes;
         D3DDDIGPUVIRTUALADDRESS_PROTECTION_TYPE Protection;       /* 偏移 24 */
      } Unmap;
      struct {
         D3DGPU_VIRTUAL_ADDRESS SourceAddress;           /* 偏移 8 */
         D3DGPU_SIZE_T          SizeInBytes;             /* 偏移 16 */
         D3DGPU_VIRTUAL_ADDRESS DestAddress;             /* 偏移 24 */
      } Copy;
   };
} D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION;

/* [SDK: shared/d3dkmthk.h]（10.0.26100.0）4 × 4 + 指针 8 + 8 × 3 + 4 +
 * 4 填充 = 56 */
typedef struct {
   D3DKMT_HANDLE hDevice;                           /* 偏移 0 */
   D3DKMT_HANDLE hContext;                          /* 偏移 4 */
   D3DKMT_HANDLE hFenceObject;                      /* 偏移 8 */
   UINT          NumOperations;                     /* 偏移 12 */
   D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION *Operations; /* 偏移 16 */
   UINT64        Reserved0;                         /* 偏移 24（D3DKMT_SIZE_T） */
   UINT64        Reserved1;                         /* 偏移 32 */
   UINT64        FenceValue;                        /* 偏移 40 */
   union {
      struct {
         UINT DoNotWait : 1;
         UINT Reserved  : 31;
      };
      UINT Value;
   } Flags;                                         /* 偏移 48 */
} D3DKMT_UPDATEGPUVIRTUALADDRESS;

_Static_assert(sizeof(D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION_TYPE) == 4,
               "D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION_TYPE must be 4 bytes");
_Static_assert(sizeof(D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION) == 64,
               "D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION must be 64 bytes");
_Static_assert(offsetof(D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION, Map) == 8,
               "D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION.Map offset");
_Static_assert(offsetof(D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION,
                        Map.hAllocation) == 24,
               "D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION.Map.hAllocation offset");
_Static_assert(offsetof(D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION,
                        Map.AllocationOffsetInBytes) == 32,
               "D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION.Map."
               "AllocationOffsetInBytes offset");
_Static_assert(offsetof(D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION,
                        MapProtect.Protection) == 48,
               "D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION.MapProtect.Protection"
               " offset");
_Static_assert(offsetof(D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION,
                        MapProtect.DriverProtection) == 56,
               "D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION.MapProtect."
               "DriverProtection offset");
_Static_assert(offsetof(D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION,
                        Unmap.Protection) == 24,
               "D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION.Unmap.Protection offset");
_Static_assert(offsetof(D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION,
                        Copy.DestAddress) == 24,
               "D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION.Copy.DestAddress offset");
_Static_assert(sizeof(D3DKMT_UPDATEGPUVIRTUALADDRESS) == 56,
               "D3DKMT_UPDATEGPUVIRTUALADDRESS must be 56 bytes");
_Static_assert(offsetof(D3DKMT_UPDATEGPUVIRTUALADDRESS, NumOperations) == 12,
               "D3DKMT_UPDATEGPUVIRTUALADDRESS.NumOperations offset");
_Static_assert(offsetof(D3DKMT_UPDATEGPUVIRTUALADDRESS, Operations) == 16,
               "D3DKMT_UPDATEGPUVIRTUALADDRESS.Operations offset");
_Static_assert(offsetof(D3DKMT_UPDATEGPUVIRTUALADDRESS, FenceValue) == 40,
               "D3DKMT_UPDATEGPUVIRTUALADDRESS.FenceValue offset");
_Static_assert(offsetof(D3DKMT_UPDATEGPUVIRTUALADDRESS, Flags) == 48,
               "D3DKMT_UPDATEGPUVIRTUALADDRESS.Flags offset");

/* ---- 驻留：MakeResident ---- */

/* [SDK: shared/d3dukmdt.h]：一个 32 位位域联合体 = 4 */
typedef union {
   struct {
      UINT CantTrimFurther : 1;
      UINT MustSucceed     : 1;
      UINT Reserved        : 30;
   };
   UINT Value;                                      /* 偏移 0 */
} D3DDDI_MAKERESIDENT_FLAGS;

/* [SDK: shared/d3dukmdt.h]：4 + 4 + 8 + 8 + 4 + 4 填充 + 8 + 8 = 48 */
typedef struct {
   D3DKMT_HANDLE                hPagingQueue;       /* 偏移 0 */
   UINT                         NumAllocations;     /* 偏移 4 */
   const D3DKMT_HANDLE         *AllocationList;     /* 偏移 8 */
   const UINT                  *PriorityList;       /* 偏移 16 */
   D3DDDI_MAKERESIDENT_FLAGS    Flags;              /* 偏移 24 */
   UINT64                       PagingFenceValue;   /* 偏移 32 */
   UINT64                       NumBytesToTrim;     /* 偏移 40 */
} D3DDDI_MAKERESIDENT;

_Static_assert(sizeof(D3DDDI_MAKERESIDENT_FLAGS) == 4,
               "D3DDDI_MAKERESIDENT_FLAGS must be 4 bytes");
_Static_assert(sizeof(D3DDDI_MAKERESIDENT) == 48,
               "D3DDDI_MAKERESIDENT must be 48 bytes");
_Static_assert(offsetof(D3DDDI_MAKERESIDENT, NumAllocations) == 4,
               "D3DDDI_MAKERESIDENT.NumAllocations offset");
_Static_assert(offsetof(D3DDDI_MAKERESIDENT, AllocationList) == 8,
               "D3DDDI_MAKERESIDENT.AllocationList offset");
_Static_assert(offsetof(D3DDDI_MAKERESIDENT, Flags) == 24,
               "D3DDDI_MAKERESIDENT.Flags offset");
_Static_assert(offsetof(D3DDDI_MAKERESIDENT, PagingFenceValue) == 32,
               "D3DDDI_MAKERESIDENT.PagingFenceValue offset");

/* ---- 按 NT 句柄打开共享资源 ---- */

/* [SDK: shared/d3dukmdt.h]：4 + 4 填充 + 8 + 4 + 4 填充 + 8 + 6×8 = 80 */
typedef struct {
   D3DKMT_HANDLE          hAllocation;              /* 偏移 0 */
   const void            *pPrivateDriverData;       /* 偏移 8 */
   UINT                   PrivateDriverDataSize;    /* 偏移 16 */
   D3DGPU_VIRTUAL_ADDRESS GpuVirtualAddress;        /* 偏移 24 */
   ULONG_PTR              Reserved[6];              /* 偏移 32 */
} D3DDDI_OPENALLOCATIONINFO2;

/* [SDK: shared/d3dkmthk.h]：4 + 4 填充 + 8 + 8 + 4 + 4 + 4 + 4 = 40 */
typedef struct {
   D3DKMT_HANDLE hDevice;                           /* 偏移 0 */
   HANDLE        hNtHandle;                         /* 偏移 8 */
   void         *pPrivateRuntimeData;               /* 偏移 16 */
   UINT          PrivateRuntimeDataSize;            /* 偏移 24 */
   UINT          TotalPrivateDriverDataSize;        /* 偏移 28 */
   UINT          ResourcePrivateDriverDataSize;     /* 偏移 32 */
   UINT          NumAllocations;                    /* 偏移 36 */
} D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE;

/* [SDK: shared/d3dkmthk.h]：4 + 4 填充 + 8 + 4 + 4 填充 + 8 + 4 +
 * 4 填充 + 8 + 4 + 4 填充 + 8 + 4 + 4 填充 + 8 + 4 + 4 + 8 + 4 + 4 = 104 */
typedef struct {
   D3DKMT_HANDLE             hDevice;               /* 偏移 0 */
   HANDLE                    hNtHandle;             /* 偏移 8 */
   UINT                      NumAllocations;        /* 偏移 16 */
   D3DDDI_OPENALLOCATIONINFO2 *pOpenAllocationInfo2; /* 偏移 24 */
   UINT                      PrivateRuntimeDataSize; /* 偏移 32 */
   void                     *pPrivateRuntimeData;   /* 偏移 40 */
   UINT                      ResourcePrivateDriverDataSize; /* 偏移 48 */
   void                     *pResourcePrivateDriverData;    /* 偏移 56 */
   UINT                      TotalPrivateDriverDataBufferSize; /* 偏移 64 */
   void                     *pTotalPrivateDriverDataBuffer;    /* 偏移 72 */
   D3DKMT_HANDLE             hResource;             /* 偏移 80 */
   D3DKMT_HANDLE             hKeyedMutex;           /* 偏移 84 */
   void                     *pKeyedMutexPrivateRuntimeData; /* 偏移 88 */
   UINT                      KeyedMutexPrivateRuntimeDataSize; /* 偏移 96 */
   D3DKMT_HANDLE             hSyncObject;           /* 偏移 100 */
} D3DKMT_OPENRESOURCEFROMNTHANDLE;

_Static_assert(sizeof(D3DDDI_OPENALLOCATIONINFO2) == 80,
               "D3DDDI_OPENALLOCATIONINFO2 must be 80 bytes");
_Static_assert(offsetof(D3DDDI_OPENALLOCATIONINFO2, pPrivateDriverData) == 8,
               "D3DDDI_OPENALLOCATIONINFO2.pPrivateDriverData offset");
_Static_assert(offsetof(D3DDDI_OPENALLOCATIONINFO2,
                        PrivateDriverDataSize) == 16,
               "D3DDDI_OPENALLOCATIONINFO2.PrivateDriverDataSize offset");
_Static_assert(offsetof(D3DDDI_OPENALLOCATIONINFO2,
                        GpuVirtualAddress) == 24,
               "D3DDDI_OPENALLOCATIONINFO2.GpuVirtualAddress offset");
_Static_assert(offsetof(D3DDDI_OPENALLOCATIONINFO2, Reserved) == 32,
               "D3DDDI_OPENALLOCATIONINFO2.Reserved offset");
_Static_assert(sizeof(D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE) == 40,
               "D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE must be 40 bytes");
_Static_assert(offsetof(D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE,
                        hNtHandle) == 8,
               "D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE.hNtHandle offset");
_Static_assert(offsetof(D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE,
                        PrivateRuntimeDataSize) == 24,
               "D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE.PrivateRuntimeDataSize offset");
_Static_assert(offsetof(D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE,
                        ResourcePrivateDriverDataSize) == 32,
               "D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE.ResourcePrivateDriverDataSize offset");
_Static_assert(offsetof(D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE,
                        NumAllocations) == 36,
               "D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE.NumAllocations offset");
_Static_assert(sizeof(D3DKMT_OPENRESOURCEFROMNTHANDLE) == 104,
               "D3DKMT_OPENRESOURCEFROMNTHANDLE must be 104 bytes");
_Static_assert(offsetof(D3DKMT_OPENRESOURCEFROMNTHANDLE, hNtHandle) == 8,
               "D3DKMT_OPENRESOURCEFROMNTHANDLE.hNtHandle offset");
_Static_assert(offsetof(D3DKMT_OPENRESOURCEFROMNTHANDLE,
                        pOpenAllocationInfo2) == 24,
               "D3DKMT_OPENRESOURCEFROMNTHANDLE.pOpenAllocationInfo2 offset");
_Static_assert(offsetof(D3DKMT_OPENRESOURCEFROMNTHANDLE,
                        PrivateRuntimeDataSize) == 32,
               "D3DKMT_OPENRESOURCEFROMNTHANDLE.PrivateRuntimeDataSize offset");
_Static_assert(offsetof(D3DKMT_OPENRESOURCEFROMNTHANDLE,
                        pResourcePrivateDriverData) == 56,
               "D3DKMT_OPENRESOURCEFROMNTHANDLE.pResourcePrivateDriverData offset");
_Static_assert(offsetof(D3DKMT_OPENRESOURCEFROMNTHANDLE,
                        pTotalPrivateDriverDataBuffer) == 72,
               "D3DKMT_OPENRESOURCEFROMNTHANDLE.pTotalPrivateDriverDataBuffer offset");
_Static_assert(offsetof(D3DKMT_OPENRESOURCEFROMNTHANDLE,
                        hResource) == 80,
               "D3DKMT_OPENRESOURCEFROMNTHANDLE.hResource offset");
_Static_assert(offsetof(D3DKMT_OPENRESOURCEFROMNTHANDLE,
                        hKeyedMutex) == 84,
               "D3DKMT_OPENRESOURCEFROMNTHANDLE.hKeyedMutex offset");
_Static_assert(offsetof(D3DKMT_OPENRESOURCEFROMNTHANDLE,
                        pKeyedMutexPrivateRuntimeData) == 88,
               "D3DKMT_OPENRESOURCEFROMNTHANDLE.pKeyedMutexPrivateRuntimeData offset");
_Static_assert(offsetof(D3DKMT_OPENRESOURCEFROMNTHANDLE,
                        KeyedMutexPrivateRuntimeDataSize) == 96,
               "D3DKMT_OPENRESOURCEFROMNTHANDLE.KeyedMutexPrivateRuntimeDataSize offset");
_Static_assert(offsetof(D3DKMT_OPENRESOURCEFROMNTHANDLE,
                        hSyncObject) == 100,
               "D3DKMT_OPENRESOURCEFROMNTHANDLE.hSyncObject offset");

/* ---- 键控互斥 ---- */

/* [SDK: shared/d3dkmthk.h] */
typedef struct {
   D3DKMT_HANDLE hKeyedMutex;                       /* 偏移 0 */
} D3DKMT_DESTROYKEYEDMUTEX;

_Static_assert(sizeof(D3DKMT_DESTROYKEYEDMUTEX) == 4,
               "D3DKMT_DESTROYKEYEDMUTEX must be 4 bytes");

#endif /* PAN_WDDM && !_WIN32 */
