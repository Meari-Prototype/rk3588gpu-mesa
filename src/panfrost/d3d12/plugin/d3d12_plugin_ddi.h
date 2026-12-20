/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 编译器插件的 DDI 类型（模块文档 rk3588gpu-win/docs/d3d12/cache/compiler-plugin/）。
 *
 * 类型全部取正式插件头 d3d12compilerddi.h：-Dd3d12 档的 INCLUDE 里有 WDK
 * 10.0.28000 的 um 目录（rk3588gpu-win 的 mesa\build.ps1 前插），正式头连同它包含的
 * d3d12umddi.h 直接可用。本头因此不誊写任何结构，只写包含与守卫，并用编译期判定
 * 核对本模块用到的几张表的成员个数与关键偏移：这几张表的内存由调用方按正式头的
 * 大小交出，布局与头不一致时插件会把函数指针写错位置。
 *
 * 规格文档 ShaderCompilerPlugin.md 与正式头有出入（成员名、原型参数）时按正式头，
 * 出处的原文见模块文档 reference.md。
 *
 * 文档：D12-CACH-PLUG
 */

#ifndef D3D12_PLUGIN_DDI_H
#define D3D12_PLUGIN_DDI_H

#include <windows.h>

/* 与 d3d12_adapter.h 同一份处理：WDK 头要 NTSTATUS；四段 const UINT 全局常量的
 * 守卫名整体关掉（C 里 const 全局量是外部链接，多份定义会在链接时报重复符号，
 * 本插件用不到那组值）。 */
#ifndef _NTDEF_
typedef LONG NTSTATUS;
#endif
#define _D3D10_CONSTANTS
#define _D3D10_1_CONSTANTS
#define _D3D12_CONSTANTS
#define _D3D12DDI_CONSTANTS

/* 正式头只有 C++ 能直接包含：值类型标志的 enum 标签叫
 * D3D12DDI_COMPILER_VALUE_TYPE_FLAGS，typedef 名却是
 * D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAGS，而原型只写标签名。
 * C++ 里标签名可以直接当类型名，C 里不行（须写 enum 前缀，而头里没写）。含入之前
 * 把标签名映射到那个 typedef 名：定义处与三处使用处随之同名，含完取消宏。两个名字
 * 指向同一组位，插件在自己的原型里用 typedef 名。 */
#define D3D12DDI_COMPILER_VALUE_TYPE_FLAGS \
   D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAGS
#include <d3d12compilerddi.h>
#undef D3D12DDI_COMPILER_VALUE_TYPE_FLAGS

#include <stddef.h>

#ifdef __cplusplus
#define D3D12_PLUGIN_ASSERT(cond, msg) static_assert(cond, msg)
#else
#define D3D12_PLUGIN_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif

/* 插件报出的唯一 DDI 版本。接口版本取 D3D12DDI_MAJOR_VERSION（12）与插件接口的
 * 次版本（0），构建版本 2；拼法是 ShaderCompilerPlugin.md 的
 * （接口版本 << 32）|（构建版本 << 16），即 0x000c0000_00020000。 */
D3D12_PLUGIN_ASSERT(D3D12DDI_COMPILER_SUPPORTED_0002 == 0x000c000000020000ull,
                    "the plugin DDI version must be 12.0 build 2 of the WDK "
                    "header");

/* 打开插件时交出的表：五项函数指针，顺序与正式头一致。 */
D3D12_PLUGIN_ASSERT(sizeof(D3D12DDI_COMPILER_DDI_FUNCS) == 5 * sizeof(void *),
                    "D3D12DDI_COMPILER_DDI_FUNCS must hold five pointers");
D3D12_PLUGIN_ASSERT(offsetof(D3D12DDI_COMPILER_DDI_FUNCS, pfnFillDDITable) ==
                       3 * sizeof(void *),
                    "pfnFillDDITable is the fourth member");
D3D12_PLUGIN_ASSERT(offsetof(D3D12DDI_COMPILER_DDI_FUNCS,
                             pfnSetCallbackDDITable) == 4 * sizeof(void *),
                    "pfnSetCallbackDDITable is the fifth member");

/* 打开参数的三个成员。 */
D3D12_PLUGIN_ASSERT(sizeof(D3D12DDIARG_COMPILER_OPEN_DDI) == 3 * sizeof(void *),
                    "D3D12DDIARG_COMPILER_OPEN_DDI must hold three pointers");
D3D12_PLUGIN_ASSERT(offsetof(D3D12DDIARG_COMPILER_OPEN_DDI, hCompilerDDI) ==
                       sizeof(void *),
                    "hCompilerDDI follows hRTCompilerDDI");
D3D12_PLUGIN_ASSERT(offsetof(D3D12DDIARG_COMPILER_OPEN_DDI, pDDIFuncs) ==
                       2 * sizeof(void *),
                    "pDDIFuncs is the last member");

/* 能力表七项（表类型 0）与编译表九项（表类型 1）。 */
D3D12_PLUGIN_ASSERT(sizeof(D3D12DDI_COMPILER_CAPABILITIES_FUNCS) ==
                       7 * sizeof(void *),
                    "D3D12DDI_COMPILER_CAPABILITIES_FUNCS must hold seven "
                    "pointers");
D3D12_PLUGIN_ASSERT(offsetof(D3D12DDI_COMPILER_CAPABILITIES_FUNCS,
                             pfnCheckMultisampleQualityLevels) ==
                       6 * sizeof(void *),
                    "pfnCheckMultisampleQualityLevels is the seventh member");
D3D12_PLUGIN_ASSERT(sizeof(D3D12DDI_COMPILER_FUNCS) == 9 * sizeof(void *),
                    "D3D12DDI_COMPILER_FUNCS must hold nine pointers");
D3D12_PLUGIN_ASSERT(offsetof(D3D12DDI_COMPILER_FUNCS, pfnCompilePipelineState) ==
                       3 * sizeof(void *),
                    "pfnCompilePipelineState is the fourth member");
D3D12_PLUGIN_ASSERT(offsetof(D3D12DDI_COMPILER_FUNCS, pfnDestroyStateObject) ==
                       8 * sizeof(void *),
                    "pfnDestroyStateObject is the ninth member");

/* 缓存回调表三项（回调表类型 0），以及两张值结构的首个成员之外的部分。 */
D3D12_PLUGIN_ASSERT(sizeof(D3D12DDI_COMPILER_CACHE_CALLBACKS) ==
                       3 * sizeof(void *),
                    "D3D12DDI_COMPILER_CACHE_CALLBACKS must hold three "
                    "pointers");
D3D12_PLUGIN_ASSERT(sizeof(D3D12DDI_COMPILER_CACHE_VALUE_KEY) ==
                       2 * sizeof(void *),
                    "D3D12DDI_COMPILER_CACHE_VALUE_KEY must hold a pointer and "
                    "a UINT with padding");

/* 族名与目标：族名是 128 个 WCHAR，目标是一个 UINT 加一个 UINT64（按 8 字节
 * 对齐，中间 4 字节填充）。 */
D3D12_PLUGIN_ASSERT(sizeof(D3D12DDI_COMPILER_ADAPTER_FAMILY) == 128 * sizeof(WCHAR),
                    "the adapter family name must hold 128 WCHARs");
D3D12_PLUGIN_ASSERT(sizeof(D3D12DDI_COMPILER_TARGET) == 16,
                    "D3D12DDI_COMPILER_TARGET must be 16 bytes");
D3D12_PLUGIN_ASSERT(offsetof(D3D12DDI_COMPILER_TARGET, ABIVersion) == 8,
                    "ABIVersion follows AdapterFamilyIndex with padding");

#endif /* D3D12_PLUGIN_DDI_H */
