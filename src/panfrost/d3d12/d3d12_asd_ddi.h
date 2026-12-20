/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 预编译着色器数据库（Advanced Shader Delivery）用到的用户态 DDI 类型。
 *
 * 来源：WDK 10.0.28000.2526 的 um/d3d12umddi.h（着色器缓存的
 * 0114 与 0118 两节）与表类型 30 一节；结构大小与关键偏移由 static_assert
 * 核对，数值与该头文件一致。
 *
 * 本驱动构建用的 WDK 头是 10.0.28000（d3d12_device.h 的 #error 要求不低于它），
 * 带 0114 与 0118 两节与 D3D12DDI_SHADERCACHE_CALLBACKS_0021。这里把本驱动用
 * 到的宏、枚举、结构与函数指针类型照头文件原样抄一份，只在头文件没有这一节时生效：
 * 头文件带 D3D12DDI_FEATURE_VERSION_SHADERCACHE_0118_0 时整段让位，改用头文件里
 * 的定义，两份定义不会同时出现。当前构建走头文件里的定义，本文件只剩下面的大小
 * 与偏移断言。
 *
 * 抄写的内容与头文件逐字对应，注释里的字段含义照
 * DirectX-Specs/d3d/ShaderCompilerPlugin.md 与
 * ShaderCacheRegistrationAPI.md。断言在 64 位目标上核全部结构的大小与偏移（指针
 * 宽度跟着平台变的三项只在指针为 8 字节时断言）。
 *
 * 文档：D12-CACH-SHC
 */

#ifndef D3D12_ASD_DDI_H
#define D3D12_ASD_DDI_H

#include <stddef.h>
#include <stdint.h>

/* DDI 类型与 DEFINE_ENUM_FLAG_OPERATORS 由这个头引入（d3d12umddi.h 与
 * windows.h），本文件不单独包含 WDK 头：入口一律先包含 d3d12_adapter.h。 */
#include "d3d12_adapter.h"

#ifndef D3D12DDI_FEATURE_VERSION_SHADERCACHE_0118_0

/* 0114 一节（d3d12umddi.h）。 */

#define D3D12DDI_FEATURE_VERSION_SHADERCACHE_0114_0 2u

typedef enum D3D12DDI_SHADER_CACHE_GET_VALUE_FLAGS {
   D3D12DDI_SHADER_CACHE_GET_VALUE_FLAG_NONE = 0x00000000,
   D3D12DDI_SHADER_CACHE_GET_VALUE_FLAG_STORED_VALUES_ONLY = 0x00000001,
   D3D12DDI_SHADER_CACHE_GET_VALUE_FLAG_0118_PSDB_MISS_EXPECTED = 0x00000002,

} D3D12DDI_SHADER_CACHE_GET_VALUE_FLAGS;
DEFINE_ENUM_FLAG_OPERATORS(D3D12DDI_SHADER_CACHE_GET_VALUE_FLAGS);

/* 一个缓存值：pValue 为空时只问长度，ValueSize 出参是所需长度；第二次调用时
 * ValueSize 入参是缓冲容量，出参是实际长度。 */
typedef struct D3D12DDI_SHADER_CACHE_VALUE {
   void *pValue;
   SIZE_T ValueSize;
} D3D12DDI_SHADER_CACHE_VALUE;

typedef VOID *(APIENTRY *PFND3D12DDI_SHADERCACHEALLOCATIONFUNC)(
   SIZE_T SizeInBytes, void *pContext);

/* 四段版本号：Version 的高 16 位是第一段，VersionParts[3] 是第一段。 */
typedef union D3D12DDI_VERSION_NUMBER {
   UINT64 Version;
   UINT16 VersionParts[4];
} D3D12DDI_VERSION_NUMBER;

typedef enum D3D12DDICAPS_TYPE_SHADERCACHE {
   D3D12DDICAPS_TYPE_SHADERCACHE_ABI_SUPPORT = 0,
} D3D12DDICAPS_TYPE_SHADERCACHE;

typedef struct D3D12DDIARG_SHADERCACHE_GETCAPS {
   D3D12DDICAPS_TYPE_SHADERCACHE Type;
   VOID *pInfo;
   VOID *pData;
   UINT DataSize;
} D3D12DDIARG_SHADERCACHE_GETCAPS;

/* 0114 版的 ABI 能力：族名与两个 32 位 ABI 版本。 */
typedef struct D3D12DDI_SHADERCACHE_ABI_SUPPORT_DATA {
   WCHAR szAdapterFamily[128];
   UINT32 MinimumABISupportVersion;
   UINT32 MaximumABISupportVersion;
} D3D12DDI_SHADERCACHE_ABI_SUPPORT_DATA;

typedef HRESULT(APIENTRY *PFND3D12DDI_SHADERCACHE_GETCAPS)(
   D3D12DDI_HDEVICE hDrvDevice,
   const D3D12DDIARG_SHADERCACHE_GETCAPS *pArgs);

typedef HRESULT(APIENTRY CALLBACK *PFND3D12DDI_SHADERCACHEGETVALUE_CB_0114)(
   D3D12DDI_HRTDEVICE hRTDevice, D3D12DDI_HANDLE_AND_TYPE hRTObject,
   const void *pKey, SIZE_T KeyLen,
   D3D12DDI_SHADER_CACHE_GET_VALUE_FLAGS Flags,
   D3D12DDI_SHADER_CACHE_VALUE *pObjectCode,
   D3D12DDI_SHADER_CACHE_VALUE *pCompilerMetadata,
   PFND3D12DDI_SHADERCACHEALLOCATIONFUNC pCallbackFunc, void *pContext);

typedef HRESULT(APIENTRY CALLBACK *PFND3D12DDI_SHADERCACHESTOREVALUE_CB_0114)(
   D3D12DDI_HRTDEVICE hRTDevice, D3D12DDI_HANDLE_AND_TYPE hRTObject,
   const void *pKey, SIZE_T KeyLen,
   const D3D12DDI_SHADER_CACHE_VALUE *pObjectCode,
   const D3D12DDI_SHADER_CACHE_VALUE *pCompilerMetadata);

/* 0118 一节（d3d12umddi.h）。 */

#define D3D12DDI_FEATURE_VERSION_SHADERCACHE_0118_0 3u

typedef enum D3D12DDI_SHADER_CACHE_UNUSED_VALUE_FLAGS {
   D3D12DDI_SHADER_CACHE_UNUSED_VALUE_FLAG_NONE = 0x00000000,

} D3D12DDI_SHADER_CACHE_UNUSED_VALUE_FLAGS;
DEFINE_ENUM_FLAG_OPERATORS(D3D12DDI_SHADER_CACHE_UNUSED_VALUE_FLAGS);

/* 0118 版的 ABI 能力：族名、两个 64 位 ABI 版本、编译器版本与应用配置版本。 */
typedef struct D3D12DDI_SHADERCACHE_ABI_SUPPORT_DATA_0118 {
   WCHAR szAdapterFamily[128];
   UINT64 MinimumABISupportVersion;
   UINT64 MaximumABISupportVersion;
   D3D12DDI_VERSION_NUMBER CompilerVersion;
   D3D12DDI_VERSION_NUMBER ApplicationProfileVersion;
} D3D12DDI_SHADERCACHE_ABI_SUPPORT_DATA_0118;

/* 一份取回来的值没有用上时告诉运行时：键与值的对象由前一次取值给出。 */
typedef HRESULT(APIENTRY CALLBACK *PFND3D12DDI_SHADERCACHEUNUSEDVALUE_CB)(
   D3D12DDI_HRTDEVICE hRTDevice, D3D12DDI_HANDLE_AND_TYPE hRTObject,
   const void *pKey, SIZE_T KeySize,
   D3D12DDI_SHADER_CACHE_UNUSED_VALUE_FLAGS Flags);

/* 表类型 10 的 0118 版回调表：两个取值与存值回调沿用 0114 的原型，另加未用回调。 */
typedef struct D3D12DDI_SHADERCACHE_CALLBACKS_0118 {
   PFND3D12DDI_SHADERCACHEGETVALUE_CB_0114 pfnShaderCacheGetValueCb;
   PFND3D12DDI_SHADERCACHESTOREVALUE_CB_0114 pfnShaderCacheStoreValueCb;
   PFND3D12DDI_SHADERCACHEUNUSEDVALUE_CB pfnShaderCacheUnusedValueCb;
} D3D12DDI_SHADERCACHE_CALLBACKS_0118;

/* 表类型 30（D3D12DDI_TABLE_TYPE_0114_SHADERCACHE_FUNCS）的 0118 版函数表。 */
typedef struct D3D12DDI_SHADERCACHE_FUNCS_0118 {
   PFND3D12DDI_SHADERCACHE_GETCAPS pfnShaderCacheGetCaps;
} D3D12DDI_SHADERCACHE_FUNCS_0118;

/* 表类型 30 的取值（d3d12umddi.h）：0114 节的着色器缓存函数表。 */
#define D3D12DDI_TABLE_TYPE_0114_SHADERCACHE_FUNCS 30

#endif /* D3D12DDI_FEATURE_VERSION_SHADERCACHE_0118_0 */

/* 大小与偏移跟着 DDI 头的结构走，断言里的数值就是 64 位目标上的实际数值。
 * 指针宽度跟着平台变的三个结构只在 64 位目标上断言（x86 上 GetCapsArgs 为
 * 16、Callbacks0118 为 12、Funcs0118 为 4 字节）。 */
_Static_assert(sizeof(D3D12DDI_SHADERCACHE_ABI_SUPPORT_DATA_0118) == 288,
               "ABI support 0118 is 288 bytes");
_Static_assert(offsetof(D3D12DDI_SHADERCACHE_ABI_SUPPORT_DATA_0118,
                        MinimumABISupportVersion) == 256,
               "MinimumABISupportVersion is at 256");
_Static_assert(offsetof(D3D12DDI_SHADERCACHE_ABI_SUPPORT_DATA_0118,
                        MaximumABISupportVersion) == 264,
               "MaximumABISupportVersion is at 264");
_Static_assert(offsetof(D3D12DDI_SHADERCACHE_ABI_SUPPORT_DATA_0118,
                        CompilerVersion) == 272,
               "CompilerVersion is at 272");
_Static_assert(offsetof(D3D12DDI_SHADERCACHE_ABI_SUPPORT_DATA_0118,
                        ApplicationProfileVersion) == 280,
               "ApplicationProfileVersion is at 280");

_Static_assert(sizeof(D3D12DDI_SHADERCACHE_ABI_SUPPORT_DATA) == 264,
               "ABI support 0114 is 264 bytes");
_Static_assert(offsetof(D3D12DDI_SHADERCACHE_ABI_SUPPORT_DATA,
                        MinimumABISupportVersion) == 256,
               "MinimumABISupportVersion is at 256 in 0114");
_Static_assert(offsetof(D3D12DDI_SHADERCACHE_ABI_SUPPORT_DATA,
                        MaximumABISupportVersion) == 260,
               "MaximumABISupportVersion is at 260 in 0114");

_Static_assert(sizeof(D3D12DDI_SHADER_CACHE_VALUE) == 2 * sizeof(void *),
               "a shader cache value is a pointer and a SIZE_T");

#if UINTPTR_MAX > 0xFFFFFFFFu
_Static_assert(sizeof(D3D12DDIARG_SHADERCACHE_GETCAPS) == 32,
               "GetCaps arguments are 32 bytes on 64-bit targets");
_Static_assert(offsetof(D3D12DDIARG_SHADERCACHE_GETCAPS, Type) == 0,
               "Type is at 0");
_Static_assert(offsetof(D3D12DDIARG_SHADERCACHE_GETCAPS, pInfo) == 8,
               "pInfo is at 8");
_Static_assert(offsetof(D3D12DDIARG_SHADERCACHE_GETCAPS, pData) == 16,
               "pData is at 16");
_Static_assert(offsetof(D3D12DDIARG_SHADERCACHE_GETCAPS, DataSize) == 24,
               "DataSize is at 24");

_Static_assert(sizeof(D3D12DDI_SHADERCACHE_CALLBACKS_0118) == 24,
               "the 0118 callback table is 24 bytes on 64-bit targets");
_Static_assert(offsetof(D3D12DDI_SHADERCACHE_CALLBACKS_0118,
                        pfnShaderCacheGetValueCb) == 0,
               "pfnShaderCacheGetValueCb is at 0");
_Static_assert(offsetof(D3D12DDI_SHADERCACHE_CALLBACKS_0118,
                        pfnShaderCacheStoreValueCb) == 8,
               "pfnShaderCacheStoreValueCb is at 8");
_Static_assert(offsetof(D3D12DDI_SHADERCACHE_CALLBACKS_0118,
                        pfnShaderCacheUnusedValueCb) == 16,
               "pfnShaderCacheUnusedValueCb is at 16");

_Static_assert(sizeof(D3D12DDI_SHADERCACHE_FUNCS_0118) == 8,
               "the 0118 function table is 8 bytes on 64-bit targets");
_Static_assert(offsetof(D3D12DDI_SHADERCACHE_FUNCS_0118,
                        pfnShaderCacheGetCaps) == 0,
               "pfnShaderCacheGetCaps is at 0");
#endif

/* 表类型 30 在带 0114/0118 两节的头文件里由枚举给出，这里只核取值。 */
_Static_assert((unsigned long)D3D12DDI_TABLE_TYPE_0114_SHADERCACHE_FUNCS == 30ul,
               "the shader cache function table type is 30");

#endif /* D3D12_ASD_DDI_H */
