/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* D3D12 前端用到的能力结构与十二张函数表结构的尺寸与字段位移，由静态断言写在
 * 这里（模块文档 rk3588gpu-win/docs/d3d12/loading/build-load/testing.md 的"各架构的
 * 结构大小与字段位移"）。同目录的 d3d12_layout_probe.c 包含本文件并打印实际取值。
 *
 * 取值是电脑上编出并运行打印的结果，按指针宽度分两支：x86_64 与 aarch64 的指针
 * 都是 8 字节，共用下面 64 位的一支；i686 的指针是 4 字节，用 _M_IX86 那一支。
 * 每一支的取值都是该架构下的实际值，只有入参结构、着色器型号结构与函数表这几项
 * 随指针宽度变。
 *
 * 核对办法是三个目标各编一次：按 x86_64-pc-windows-msvc 与 i686-pc-windows-msvc
 * 各编出并运行，按 aarch64-pc-windows-msvc 只编（静态断言即核对）。三次都过，
 * 三个架构的结构大小与字段位移就与这里的取值相同。
 *
 * 为什么必须相同：运行时按自己的结构填 pData 与函数表，驱动按自己的结构写与读。
 * 两个实体对同一段内存的解释不同时，其中一个架构会收到 E_INVALIDARG，或者被运行
 * 时判为不合格而销毁设备。
 *
 * 不属于任何构建目标：驱动产物与单测都不包含本文件。改了 WDK 头或换了编译器之
 * 后要按 rk3588gpu-win/docs/d3d12/loading/build-load/testing.md 的核对命令
 * 运行一次。覆盖的范围是开发板上运行时查过的每一类能力
 * （含 1004 的 64 字节版与 1006 的 124 字节版）、DXGI 三版与视频五张表在内十二张
 * 函数表的大小。
 */
// 文档：D12-LOAD-BUILD

#ifndef D3D12_LAYOUT_ASSERT_H
#define D3D12_LAYOUT_ASSERT_H

#include <windows.h>

/* d3d12umddi.h 连带的 d3dkmddi.h 要 NTSTATUS；WIN32_LEAN_AND_MEAN 下 windows.h
 * 不给。定义法与 d3d12_adapter.h 相同。 */
#ifndef _NTDEF_
typedef LONG NTSTATUS;
#endif

/* 头末尾四段 const UINT 全局量在本前端用不到，与 d3d12_adapter.h 一样整体关掉，
 * 避免 C 里两个编译单元各定义一份。 */
#define _D3D10_CONSTANTS
#define _D3D10_1_CONSTANTS
#define _D3D12_CONSTANTS
#define _D3D12DDI_CONSTANTS

#include <d3d12umddi.h>
#include <stddef.h>

#if defined(_M_IX86)

/* ---- 32 位（i686-pc-windows-msvc） ------------------------------------------ */

/* 能力查询的入参：两个指针各 4 字节，整个结构 16 字节。 */
_Static_assert(sizeof(D3D12DDIARG_GETCAPS) == 16, "D3D12DDIARG_GETCAPS sizeof");
_Static_assert(offsetof(D3D12DDIARG_GETCAPS, Type) == 0,
               "D3D12DDIARG_GETCAPS.Type offsetof");
_Static_assert(offsetof(D3D12DDIARG_GETCAPS, DataSize) == 12,
               "D3D12DDIARG_GETCAPS.DataSize offsetof");
_Static_assert(offsetof(D3D12DDIARG_GETCAPS, pData) == 8,
               "D3D12DDIARG_GETCAPS.pData offsetof");
_Static_assert(offsetof(D3D12DDIARG_GETCAPS, pInfo) == 4,
               "D3D12DDIARG_GETCAPS.pInfo offsetof");

/* 1002 内存架构：两版结构只有 UINT 与 BOOL，大小与 64 位相同。 */
_Static_assert(sizeof(D3D12DDI_MEMORY_ARCHITECTURE_CAPS) == 12,
               "D3D12DDI_MEMORY_ARCHITECTURE_CAPS sizeof");
_Static_assert(sizeof(D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041) == 20,
               "D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041 sizeof");
_Static_assert(offsetof(D3D12DDI_MEMORY_ARCHITECTURE_CAPS, UMA) == 0,
               "D3D12DDI_MEMORY_ARCHITECTURE_CAPS.UMA offsetof");
_Static_assert(offsetof(D3D12DDI_MEMORY_ARCHITECTURE_CAPS, IOCoherent) == 4,
               "D3D12DDI_MEMORY_ARCHITECTURE_CAPS.IOCoherent offsetof");
_Static_assert(offsetof(D3D12DDI_MEMORY_ARCHITECTURE_CAPS, CacheCoherent) == 8,
               "D3D12DDI_MEMORY_ARCHITECTURE_CAPS.CacheCoherent offsetof");
_Static_assert(offsetof(D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041, UMA) == 0,
               "D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041.UMA offsetof");
_Static_assert(offsetof(D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041, HeapSerializationTier) == 12,
               "D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041.HeapSerializationTier offsetof");
_Static_assert(offsetof(D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041, ResourceSerializationTier) == 16,
               "D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041.ResourceSerializationTier offsetof");

/* 1003 纹理布局集合、1059 命令队列标志、1082 三个描述符堆上限。 */
_Static_assert(sizeof(D3D12DDI_ROW_MAJOR_LAYOUT_CAPS) == 20,
               "D3D12DDI_ROW_MAJOR_LAYOUT_CAPS sizeof");
_Static_assert(sizeof(D3D12DDI_COMMAND_QUEUE_FLAGS) == 4,
               "D3D12DDI_COMMAND_QUEUE_FLAGS sizeof");
_Static_assert(sizeof(D3D12DDI_OPTIONS_DATA_0102) == 16,
               "D3D12DDI_OPTIONS_DATA_0102 sizeof");

/* 1006 选项：0003 版是各版共同字段的位移基准，0089 版是开发板上给的 124 字节。 */
_Static_assert(sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0003) == 28,
               "D3D12DDI_D3D12_OPTIONS_DATA_0003 sizeof");
_Static_assert(sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0089) == 124,
               "D3D12DDI_D3D12_OPTIONS_DATA_0089 sizeof");
_Static_assert(offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0003, ResourceBindingTier) == 0,
               "D3D12DDI_D3D12_OPTIONS_DATA_0003.ResourceBindingTier offsetof");
_Static_assert(offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0003, ResourceHeapTier) == 24,
               "D3D12DDI_D3D12_OPTIONS_DATA_0003.ResourceHeapTier offsetof");

/* 1004 着色器能力：0012 版是波宽字段的位移基准，0084 版是开发板上给的 64 字节。 */
_Static_assert(sizeof(D3D12DDI_SHADER_CAPS_0012) == 36,
               "D3D12DDI_SHADER_CAPS_0012 sizeof");
_Static_assert(sizeof(D3D12DDI_SHADER_CAPS_0084) == 64,
               "D3D12DDI_SHADER_CAPS_0084 sizeof");
_Static_assert(offsetof(D3D12DDI_SHADER_CAPS_0012, MinPrecision) == 0,
               "D3D12DDI_SHADER_CAPS_0012.MinPrecision offsetof");
_Static_assert(offsetof(D3D12DDI_SHADER_CAPS_0012, TypedUAVLoadAdditionalFormats) == 12,
               "D3D12DDI_SHADER_CAPS_0012.TypedUAVLoadAdditionalFormats offsetof");
_Static_assert(offsetof(D3D12DDI_SHADER_CAPS_0012, WaveOps) == 20,
               "D3D12DDI_SHADER_CAPS_0012.WaveOps offsetof");
_Static_assert(offsetof(D3D12DDI_SHADER_CAPS_0012, WaveLaneCountMin) == 24,
               "D3D12DDI_SHADER_CAPS_0012.WaveLaneCountMin offsetof");
_Static_assert(offsetof(D3D12DDI_SHADER_CAPS_0012, TotalLaneCount) == 32,
               "D3D12DDI_SHADER_CAPS_0012.TotalLaneCount offsetof");

/* 1012 着色器型号：一个指针 4 字节，整个结构 8 字节。 */
_Static_assert(sizeof(D3D12DDI_D3D12_SHADER_MODELS_DATA_0011) == 8,
               "D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 sizeof");

/* 1074 等级支持、1005 架构信息、1013 工作图档位、1062 与 1067 两格队列能力。 */
_Static_assert(sizeof(D3D12DDI_3DPIPELINESUPPORT1_DATA_0081) == 8,
               "D3D12DDI_3DPIPELINESUPPORT1_DATA_0081 sizeof");
_Static_assert(sizeof(D3D12DDI_ARCHITECTURE_INFO_DATA) == 4,
               "D3D12DDI_ARCHITECTURE_INFO_DATA sizeof");
_Static_assert(sizeof(D3D12DDI_OPTIONS_DATA_0103) == 4,
               "D3D12DDI_OPTIONS_DATA_0103 sizeof");
_Static_assert(sizeof(D3D12DDICAPS_UMD_BASED_COMMAND_QUEUE_PRIORITY_DATA_0023) == 4,
               "D3D12DDICAPS_UMD_BASED_COMMAND_QUEUE_PRIORITY_DATA_0023 sizeof");
_Static_assert(sizeof(D3D12DDICAPS_HARDWARE_SCHEDULING_CAPS_0050) == 4,
               "D3D12DDICAPS_HARDWARE_SCHEDULING_CAPS_0050 sizeof");

/* 1077～1081、1087、1088：回答全 0 的几类，大小决定回答哪一个版本。 */
_Static_assert(sizeof(D3D12DDI_OPTIONS_DATA_0090) == 4, "D3D12DDI_OPTIONS_DATA_0090 sizeof");
_Static_assert(sizeof(D3D12DDI_OPTIONS_DATA_0091) == 16, "D3D12DDI_OPTIONS_DATA_0091 sizeof");
_Static_assert(sizeof(D3D12DDI_OPTIONS_DATA_0093) == 8, "D3D12DDI_OPTIONS_DATA_0093 sizeof");
_Static_assert(sizeof(D3D12DDI_OPTIONS_DATA_0098) == 4, "D3D12DDI_OPTIONS_DATA_0098 sizeof");
_Static_assert(sizeof(D3D12DDI_OPTIONS_DATA_0101) == 4, "D3D12DDI_OPTIONS_DATA_0101 sizeof");
_Static_assert(sizeof(D3D12DDI_OPTIONS_DATA_0109) == 4, "D3D12DDI_OPTIONS_DATA_0109 sizeof");
_Static_assert(sizeof(D3D12DDI_OPTIONS_DATA_0110) == 4, "D3D12DDI_OPTIONS_DATA_0110 sizeof");

/* 十二张函数表：运行时按 TableSize 核对，驱动按同一张结构填。每项一个函数指针，
 * 每槽 4 字节；表类型的 32 位大小见 ddi-tables/design.md 的"表大小"。 */
_Static_assert(sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0109) == 496,
               "D3D12DDI_DEVICE_FUNCS_CORE_0109 sizeof");
_Static_assert(sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0108) == 300,
               "D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 sizeof");
_Static_assert(sizeof(D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001) == 28,
               "D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 sizeof");
_Static_assert(sizeof(D3D12DDI_EXTENDED_FEATURES_FUNCS_0096) == 16,
               "D3D12DDI_EXTENDED_FEATURES_FUNCS_0096 sizeof");
_Static_assert(sizeof(DXGI1_4_DDI_BASE_FUNCTIONS) == 84, "DXGI1_4_DDI_BASE_FUNCTIONS sizeof");
_Static_assert(sizeof(DXGI1_5_DDI_BASE_FUNCTIONS) == 88, "DXGI1_5_DDI_BASE_FUNCTIONS sizeof");
_Static_assert(sizeof(DXGI1_6_1_DDI_BASE_FUNCTIONS) == 88,
               "DXGI1_6_1_DDI_BASE_FUNCTIONS sizeof");
_Static_assert(sizeof(D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0) == 104,
               "D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0 sizeof");
_Static_assert(sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_DECODE_0094) == 60,
               "D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_DECODE_0094 sizeof");
_Static_assert(sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094) == 60,
               "D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094 sizeof");
_Static_assert(sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094) == 72,
               "D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094 sizeof");
_Static_assert(sizeof(D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020) == 20,
               "D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020 sizeof");

#else

/* ---- 64 位（x86_64-pc-windows-msvc 与 aarch64-pc-windows-msvc） ------------- */

_Static_assert(sizeof(D3D12DDIARG_GETCAPS) == 32, "D3D12DDIARG_GETCAPS sizeof");
_Static_assert(offsetof(D3D12DDIARG_GETCAPS, Type) == 0,
               "D3D12DDIARG_GETCAPS.Type offsetof");
_Static_assert(offsetof(D3D12DDIARG_GETCAPS, DataSize) == 24,
               "D3D12DDIARG_GETCAPS.DataSize offsetof");
_Static_assert(offsetof(D3D12DDIARG_GETCAPS, pData) == 16,
               "D3D12DDIARG_GETCAPS.pData offsetof");
_Static_assert(offsetof(D3D12DDIARG_GETCAPS, pInfo) == 8,
               "D3D12DDIARG_GETCAPS.pInfo offsetof");

_Static_assert(sizeof(D3D12DDI_MEMORY_ARCHITECTURE_CAPS) == 12,
               "D3D12DDI_MEMORY_ARCHITECTURE_CAPS sizeof");
_Static_assert(sizeof(D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041) == 20,
               "D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041 sizeof");
_Static_assert(offsetof(D3D12DDI_MEMORY_ARCHITECTURE_CAPS, UMA) == 0,
               "D3D12DDI_MEMORY_ARCHITECTURE_CAPS.UMA offsetof");
_Static_assert(offsetof(D3D12DDI_MEMORY_ARCHITECTURE_CAPS, IOCoherent) == 4,
               "D3D12DDI_MEMORY_ARCHITECTURE_CAPS.IOCoherent offsetof");
_Static_assert(offsetof(D3D12DDI_MEMORY_ARCHITECTURE_CAPS, CacheCoherent) == 8,
               "D3D12DDI_MEMORY_ARCHITECTURE_CAPS.CacheCoherent offsetof");
_Static_assert(offsetof(D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041, UMA) == 0,
               "D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041.UMA offsetof");
_Static_assert(offsetof(D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041, HeapSerializationTier) == 12,
               "D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041.HeapSerializationTier offsetof");
_Static_assert(offsetof(D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041, ResourceSerializationTier) == 16,
               "D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041.ResourceSerializationTier offsetof");

_Static_assert(sizeof(D3D12DDI_ROW_MAJOR_LAYOUT_CAPS) == 20,
               "D3D12DDI_ROW_MAJOR_LAYOUT_CAPS sizeof");
_Static_assert(sizeof(D3D12DDI_COMMAND_QUEUE_FLAGS) == 4,
               "D3D12DDI_COMMAND_QUEUE_FLAGS sizeof");
_Static_assert(sizeof(D3D12DDI_OPTIONS_DATA_0102) == 16,
               "D3D12DDI_OPTIONS_DATA_0102 sizeof");

_Static_assert(sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0003) == 28,
               "D3D12DDI_D3D12_OPTIONS_DATA_0003 sizeof");
_Static_assert(sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0089) == 124,
               "D3D12DDI_D3D12_OPTIONS_DATA_0089 sizeof");
_Static_assert(offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0003, ResourceBindingTier) == 0,
               "D3D12DDI_D3D12_OPTIONS_DATA_0003.ResourceBindingTier offsetof");
_Static_assert(offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0003, ResourceHeapTier) == 24,
               "D3D12DDI_D3D12_OPTIONS_DATA_0003.ResourceHeapTier offsetof");

_Static_assert(sizeof(D3D12DDI_SHADER_CAPS_0012) == 36,
               "D3D12DDI_SHADER_CAPS_0012 sizeof");
_Static_assert(sizeof(D3D12DDI_SHADER_CAPS_0084) == 64,
               "D3D12DDI_SHADER_CAPS_0084 sizeof");
_Static_assert(offsetof(D3D12DDI_SHADER_CAPS_0012, MinPrecision) == 0,
               "D3D12DDI_SHADER_CAPS_0012.MinPrecision offsetof");
_Static_assert(offsetof(D3D12DDI_SHADER_CAPS_0012, TypedUAVLoadAdditionalFormats) == 12,
               "D3D12DDI_SHADER_CAPS_0012.TypedUAVLoadAdditionalFormats offsetof");
_Static_assert(offsetof(D3D12DDI_SHADER_CAPS_0012, WaveOps) == 20,
               "D3D12DDI_SHADER_CAPS_0012.WaveOps offsetof");
_Static_assert(offsetof(D3D12DDI_SHADER_CAPS_0012, WaveLaneCountMin) == 24,
               "D3D12DDI_SHADER_CAPS_0012.WaveLaneCountMin offsetof");
_Static_assert(offsetof(D3D12DDI_SHADER_CAPS_0012, TotalLaneCount) == 32,
               "D3D12DDI_SHADER_CAPS_0012.TotalLaneCount offsetof");

_Static_assert(sizeof(D3D12DDI_D3D12_SHADER_MODELS_DATA_0011) == 16,
               "D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 sizeof");

_Static_assert(sizeof(D3D12DDI_3DPIPELINESUPPORT1_DATA_0081) == 8,
               "D3D12DDI_3DPIPELINESUPPORT1_DATA_0081 sizeof");
_Static_assert(sizeof(D3D12DDI_ARCHITECTURE_INFO_DATA) == 4,
               "D3D12DDI_ARCHITECTURE_INFO_DATA sizeof");
_Static_assert(sizeof(D3D12DDI_OPTIONS_DATA_0103) == 4,
               "D3D12DDI_OPTIONS_DATA_0103 sizeof");
_Static_assert(sizeof(D3D12DDICAPS_UMD_BASED_COMMAND_QUEUE_PRIORITY_DATA_0023) == 4,
               "D3D12DDICAPS_UMD_BASED_COMMAND_QUEUE_PRIORITY_DATA_0023 sizeof");
_Static_assert(sizeof(D3D12DDICAPS_HARDWARE_SCHEDULING_CAPS_0050) == 4,
               "D3D12DDICAPS_HARDWARE_SCHEDULING_CAPS_0050 sizeof");

_Static_assert(sizeof(D3D12DDI_OPTIONS_DATA_0090) == 4, "D3D12DDI_OPTIONS_DATA_0090 sizeof");
_Static_assert(sizeof(D3D12DDI_OPTIONS_DATA_0091) == 16, "D3D12DDI_OPTIONS_DATA_0091 sizeof");
_Static_assert(sizeof(D3D12DDI_OPTIONS_DATA_0093) == 8, "D3D12DDI_OPTIONS_DATA_0093 sizeof");
_Static_assert(sizeof(D3D12DDI_OPTIONS_DATA_0098) == 4, "D3D12DDI_OPTIONS_DATA_0098 sizeof");
_Static_assert(sizeof(D3D12DDI_OPTIONS_DATA_0101) == 4, "D3D12DDI_OPTIONS_DATA_0101 sizeof");
_Static_assert(sizeof(D3D12DDI_OPTIONS_DATA_0109) == 4, "D3D12DDI_OPTIONS_DATA_0109 sizeof");
_Static_assert(sizeof(D3D12DDI_OPTIONS_DATA_0110) == 4, "D3D12DDI_OPTIONS_DATA_0110 sizeof");

_Static_assert(sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0109) == 992,
               "D3D12DDI_DEVICE_FUNCS_CORE_0109 sizeof");
_Static_assert(sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0108) == 600,
               "D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 sizeof");
_Static_assert(sizeof(D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001) == 56,
               "D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 sizeof");
_Static_assert(sizeof(D3D12DDI_EXTENDED_FEATURES_FUNCS_0096) == 32,
               "D3D12DDI_EXTENDED_FEATURES_FUNCS_0096 sizeof");
_Static_assert(sizeof(DXGI1_4_DDI_BASE_FUNCTIONS) == 168, "DXGI1_4_DDI_BASE_FUNCTIONS sizeof");
_Static_assert(sizeof(DXGI1_5_DDI_BASE_FUNCTIONS) == 176, "DXGI1_5_DDI_BASE_FUNCTIONS sizeof");
_Static_assert(sizeof(DXGI1_6_1_DDI_BASE_FUNCTIONS) == 176,
               "DXGI1_6_1_DDI_BASE_FUNCTIONS sizeof");
_Static_assert(sizeof(D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0) == 208,
               "D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0 sizeof");
_Static_assert(sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_DECODE_0094) == 120,
               "D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_DECODE_0094 sizeof");
_Static_assert(sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094) == 120,
               "D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094 sizeof");
_Static_assert(sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094) == 144,
               "D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094 sizeof");
_Static_assert(sizeof(D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020) == 40,
               "D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020 sizeof");

#endif /* _M_IX86 */

#endif /* D3D12_LAYOUT_ASSERT_H */
