/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VRT-LNX-DXG

/*
 * Linux 来宾的 WDDM 后端：适配器与设备的 ABI 结构。
 *
 * 覆盖枚举适配器、按 LUID 打开适配器、建设备/拆设备、查询适配器信息几条
 * 调用用到的结构。结构按 Windows SDK 头的字段顺序与名字声明，不包含 SDK
 * 头；每个结构旁写 [SDK: 头文件:行号]，声明后核对大小与关键字段偏移。
 *
 * 期望值按 Windows 的 64 位 ABI 手算（见 pan_wddm_abi.h 的宽度规则），并
 * 与探针 dxgprobe.c 已在电脑 WSL 上验证通过的大小一致。本文件没有字符串
 * 字段，所以不涉及 WCHAR 宽度。
 *
 * 只在 Linux 来宾档生效；Windows 档包含它不产生任何声明。
 */

#pragma once

#include "pan_wddm_abi.h"

#if defined(PAN_WDDM) && !defined(_WIN32)

/* 查询适配器信息的类型 [SDK: shared/d3dkmthk.h]。
 * 本后端只用这三项：UMDRIVERPRIVATE 认本驱动的 'QKGR' 应答头，
 * ADAPTERTYPE 排除间接显示适配器与显示侧适配器，WDDM_2_7_CAPS 查硬件调度
 * 能力。来宾档传输拒绝最后一项，见 pan_wddm_xport_dxcore.c。 */
typedef enum {
   KMTQAITYPE_UMDRIVERPRIVATE = 0,
   KMTQAITYPE_ADAPTERTYPE     = 15,
   KMTQAITYPE_WDDM_2_7_CAPS   = 70,
} KMTQUERYADAPTERINFOTYPE;

/* [SDK: shared/d3dkmthk.h]：4 + 8 + 4 + 4 = 20，对齐 4 */
typedef struct {
   D3DKMT_HANDLE hAdapter;
   LUID          AdapterLuid;                       /* 偏移 4 */
   ULONG         NumOfSources;                      /* 偏移 12 */
   BOOL          bPrecisePresentRegionsPreferred;   /* 偏移 16 */
} D3DKMT_ADAPTERINFO;

/* [SDK: shared/d3dkmthk.h]：4 + 4 填充 + 指针 8 = 16 */
typedef struct {
   ULONG               NumAdapters;
   D3DKMT_ADAPTERINFO *pAdapters;                   /* 偏移 8 */
} D3DKMT_ENUMADAPTERS2;

/* [SDK: shared/d3dkmthk.h]：一个 64 位位域联合体 = 8。
 * 两个 Include 位在 dumps 里置 1 才枚举计算专用与显示专用适配器。 */
typedef union {
   struct {
      ULONGLONG IncludeComputeOnly    : 1;
      ULONGLONG IncludeDisplayOnly    : 1;
      ULONGLONG IncludeVirtualGpuOnly : 1;
      ULONGLONG Reserved              : 61;
   };
   ULONGLONG Value;                                 /* 偏移 0 */
} D3DKMT_ENUMADAPTERS_FILTER;

/* [SDK: shared/d3dkmthk.h]：8 + 4 + 4 填充 + 指针 8 = 24 */
typedef struct {
   D3DKMT_ENUMADAPTERS_FILTER Filter;               /* 偏移 0 */
   ULONG                      NumAdapters;          /* 偏移 8 */
   D3DKMT_ADAPTERINFO        *pAdapters;            /* 偏移 16 */
} D3DKMT_ENUMADAPTERS3;

/* [SDK: shared/d3dkmthk.h]：8 + 4 = 12，对齐 4 */
typedef struct {
   LUID          AdapterLuid;                       /* 偏移 0 */
   D3DKMT_HANDLE hAdapter;                          /* 偏移 8 */
} D3DKMT_OPENADAPTERFROMLUID;

/* [SDK: shared/d3dkmthk.h]：一个 32 位位域结构 = 4。
 * SDK 里是 struct，没有整值成员。本后端只 memset 清零，不置位；日后要按
 * 整值读时，把它包进联合体或逐位拼装，不在这里加 Value 成员。 */
typedef struct {
   UINT LegacyMode         : 1;
   UINT RequestVSync       : 1;
   UINT DisableGpuTimeout  : 1;
   UINT TestDevice         : 1;
   UINT Reserved           : 28;
} D3DKMT_CREATEDEVICEFLAGS;

/* [SDK: shared/d3dkmthk.h]：
 * 联合体 8（hAdapter 4 + 填充，或 pAdapter 8）+ 4 + 4 + 8 + 4(+4) + 8 +
 * 4(+4) + 8 + 4(+4) = 64。后五个字段是 D3D10 兼容字段，本后端只清零。 */
typedef struct {
   union {
      D3DKMT_HANDLE hAdapter;
      void         *pAdapter;
   };
   D3DKMT_CREATEDEVICEFLAGS Flags;                  /* 偏移 8 */
   D3DKMT_HANDLE            hDevice;                /* 偏移 12 */
   void                    *pCommandBuffer;         /* 偏移 16 */
   UINT                     CommandBufferSize;      /* 偏移 24 */
   void                    *pAllocationList;        /* 偏移 32 */
   UINT                     AllocationListSize;     /* 偏移 40 */
   void                    *pPatchLocationList;     /* 偏移 48 */
   UINT                     PatchLocationListSize;  /* 偏移 56 */
} D3DKMT_CREATEDEVICE;

/* [SDK: shared/d3dkmthk.h] */
typedef struct {
   D3DKMT_HANDLE hDevice;                           /* 偏移 0 */
} D3DKMT_DESTROYDEVICE;

/* [SDK: shared/d3dkmthk.h] */
typedef struct {
   D3DKMT_HANDLE hAdapter;                          /* 偏移 0 */
} D3DKMT_CLOSEADAPTER;

/* [SDK: shared/d3dkmthk.h]：4 + 4 + 指针 8 + 4 + 4 填充 = 24 */
typedef struct {
   D3DKMT_HANDLE        hAdapter;                   /* 偏移 0 */
   KMTQUERYADAPTERINFOTYPE Type;                    /* 偏移 4 */
   void                *pPrivateDriverData;         /* 偏移 8 */
   UINT                 PrivateDriverDataSize;      /* 偏移 16 */
} D3DKMT_QUERYADAPTERINFO;

/* [SDK: shared/d3dkmthk.h]：一个 32 位位域联合体 = 4。
 * 字段按 SDK 最新接口版本的排列；判定只看 Value、RenderSupported、
 * DisplaySupported、IndirectDisplayDevice 四项。 */
typedef union {
   struct {
      UINT RenderSupported        : 1;
      UINT DisplaySupported       : 1;
      UINT SoftwareDevice         : 1;
      UINT PostDevice             : 1;
      UINT HybridDiscrete         : 1;
      UINT HybridIntegrated       : 1;
      UINT IndirectDisplayDevice  : 1;
      UINT Paravirtualized        : 1;
      UINT ACGSupported           : 1;
      UINT SupportSetTimingsFromVidPn : 1;
      UINT Detachable             : 1;
      UINT ComputeOnly            : 1;
      UINT Prototype              : 1;
      UINT RuntimePowerManagement : 1;
      UINT Reserved               : 18;
   };
   UINT Value;                                      /* 偏移 0 */
} D3DKMT_ADAPTERTYPE;

/* 硬件调度能力，KMTQAITYPE_WDDM_2_7_CAPS 的应答
 * [SDK: shared/d3dkmdt.h]：一个 32 位位域联合体 = 4。
 * 后端读三个整位（HwSchSupported、HwSchEnabled、HwSchEnabledByDefault）与
 * Value；HwSchEnabled 决定本设备按打开还是未打开选路。 */
typedef struct {
   union {
      struct {
         UINT HwSchSupported        : 1;
         UINT HwSchEnabled          : 1;
         UINT HwSchEnabledByDefault : 1;
         UINT IndependentVidPnVSyncControl : 1;
         UINT Reserved              : 28;
      };
      UINT Value;                                     /* 偏移 0 */
   };
} D3DKMT_WDDM_2_7_CAPS;

_Static_assert(sizeof(KMTQUERYADAPTERINFOTYPE) == 4,
               "KMTQUERYADAPTERINFOTYPE must be 4 bytes");
_Static_assert(sizeof(D3DKMT_ADAPTERINFO) == 20,
               "D3DKMT_ADAPTERINFO must be 20 bytes");
_Static_assert(offsetof(D3DKMT_ADAPTERINFO, AdapterLuid) == 4,
               "D3DKMT_ADAPTERINFO.AdapterLuid offset");
_Static_assert(offsetof(D3DKMT_ADAPTERINFO, NumOfSources) == 12,
               "D3DKMT_ADAPTERINFO.NumOfSources offset");
_Static_assert(offsetof(D3DKMT_ADAPTERINFO,
                        bPrecisePresentRegionsPreferred) == 16,
               "D3DKMT_ADAPTERINFO.bPrecisePresentRegionsPreferred offset");
_Static_assert(sizeof(D3DKMT_ENUMADAPTERS2) == 16,
               "D3DKMT_ENUMADAPTERS2 must be 16 bytes");
_Static_assert(offsetof(D3DKMT_ENUMADAPTERS2, pAdapters) == 8,
               "D3DKMT_ENUMADAPTERS2.pAdapters offset");
_Static_assert(sizeof(D3DKMT_ENUMADAPTERS_FILTER) == 8,
               "D3DKMT_ENUMADAPTERS_FILTER must be 8 bytes");
_Static_assert(sizeof(D3DKMT_ENUMADAPTERS3) == 24,
               "D3DKMT_ENUMADAPTERS3 must be 24 bytes");
_Static_assert(offsetof(D3DKMT_ENUMADAPTERS3, NumAdapters) == 8,
               "D3DKMT_ENUMADAPTERS3.NumAdapters offset");
_Static_assert(offsetof(D3DKMT_ENUMADAPTERS3, pAdapters) == 16,
               "D3DKMT_ENUMADAPTERS3.pAdapters offset");
_Static_assert(sizeof(D3DKMT_OPENADAPTERFROMLUID) == 12,
               "D3DKMT_OPENADAPTERFROMLUID must be 12 bytes");
_Static_assert(offsetof(D3DKMT_OPENADAPTERFROMLUID, hAdapter) == 8,
               "D3DKMT_OPENADAPTERFROMLUID.hAdapter offset");
_Static_assert(sizeof(D3DKMT_CREATEDEVICEFLAGS) == 4,
               "D3DKMT_CREATEDEVICEFLAGS must be 4 bytes");
_Static_assert(sizeof(D3DKMT_CREATEDEVICE) == 64,
               "D3DKMT_CREATEDEVICE must be 64 bytes");
_Static_assert(offsetof(D3DKMT_CREATEDEVICE, Flags) == 8,
               "D3DKMT_CREATEDEVICE.Flags offset");
_Static_assert(offsetof(D3DKMT_CREATEDEVICE, hDevice) == 12,
               "D3DKMT_CREATEDEVICE.hDevice offset");
_Static_assert(offsetof(D3DKMT_CREATEDEVICE, pCommandBuffer) == 16,
               "D3DKMT_CREATEDEVICE.pCommandBuffer offset");
_Static_assert(offsetof(D3DKMT_CREATEDEVICE, CommandBufferSize) == 24,
               "D3DKMT_CREATEDEVICE.CommandBufferSize offset");
_Static_assert(offsetof(D3DKMT_CREATEDEVICE, pAllocationList) == 32,
               "D3DKMT_CREATEDEVICE.pAllocationList offset");
_Static_assert(offsetof(D3DKMT_CREATEDEVICE, AllocationListSize) == 40,
               "D3DKMT_CREATEDEVICE.AllocationListSize offset");
_Static_assert(offsetof(D3DKMT_CREATEDEVICE, pPatchLocationList) == 48,
               "D3DKMT_CREATEDEVICE.pPatchLocationList offset");
_Static_assert(offsetof(D3DKMT_CREATEDEVICE, PatchLocationListSize) == 56,
               "D3DKMT_CREATEDEVICE.PatchLocationListSize offset");
_Static_assert(sizeof(D3DKMT_DESTROYDEVICE) == 4,
               "D3DKMT_DESTROYDEVICE must be 4 bytes");
_Static_assert(sizeof(D3DKMT_CLOSEADAPTER) == 4,
               "D3DKMT_CLOSEADAPTER must be 4 bytes");
_Static_assert(sizeof(D3DKMT_QUERYADAPTERINFO) == 24,
               "D3DKMT_QUERYADAPTERINFO must be 24 bytes");
_Static_assert(offsetof(D3DKMT_QUERYADAPTERINFO, Type) == 4,
               "D3DKMT_QUERYADAPTERINFO.Type offset");
_Static_assert(offsetof(D3DKMT_QUERYADAPTERINFO, pPrivateDriverData) == 8,
               "D3DKMT_QUERYADAPTERINFO.pPrivateDriverData offset");
_Static_assert(offsetof(D3DKMT_QUERYADAPTERINFO, PrivateDriverDataSize) == 16,
               "D3DKMT_QUERYADAPTERINFO.PrivateDriverDataSize offset");
_Static_assert(sizeof(D3DKMT_ADAPTERTYPE) == 4,
               "D3DKMT_ADAPTERTYPE must be 4 bytes");
_Static_assert(sizeof(D3DKMT_WDDM_2_7_CAPS) == 4,
               "D3DKMT_WDDM_2_7_CAPS must be 4 bytes");
_Static_assert(offsetof(D3DKMT_WDDM_2_7_CAPS, Value) == 0,
               "D3DKMT_WDDM_2_7_CAPS.Value offset");

#endif /* PAN_WDDM && !_WIN32 */
