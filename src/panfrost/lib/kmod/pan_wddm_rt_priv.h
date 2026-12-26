/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-DEV-W32X

/*
 * 共享资源的运行时私有数据（D3DKMT_CREATEALLOCATION.pPrivateRuntimeData，打开时
 * 由 D3DKMTQueryResourceInfo* 报长度、D3DKMTOpenResource* 交回原文）的两项用途：
 *
 *   1. 本驱动导出可共享分配时写一份 D3D12 运行时认得的运行时私有数据，D3D12 的
 *      ID3D12Device::OpenSharedHandle 才会把它当作堆（或提交资源）打开。
 *   2. 按全局共享句柄打开 D3D11 建的带键控互斥的共享纹理时，从运行时私有数据里
 *      取出键控互斥与同步对象的全局句柄（全局句柄的打开入口不交回这两个句柄）。
 *
 * 格式没有公开文档 [推断依据见下]，取自开发板的 D3D12 运行时
 * （System32\D3D12Core.dll 与 SysWOW64\D3D12Core.dll，Windows 11 IoT 企业版
 * LTSC 2024 版本 26100）按微软公开符号的反汇编：
 *
 *   - 读：CDevice::QueryAndOpenSharedResource 把运行时私有数据按"块"逐个拷进
 *     0x118 字节的 SD3D12SharedResourceCreationArgs::SKernelOwnedData。每块以
 *     uint32 长度、uint32 类型开头：类型 4 且长度不小于 0x68 是 D3D11 资源描述，
 *     拷到偏移 0；类型 6、第 8 字节起的子类型为 0 且长度不小于 0x48 是 D3D12
 *     堆，拷到偏移 0x68；类型 6 的其余情形是 D3D12 资源，拷 0x68 字节到偏移
 *     0xB0；其余类型、长度不小于 0x38 的按旧式描述拷 0x38 字节到偏移 0。剩余
 *     字节不足 8 时停止。
 *   - 判定：CDevice::OpenResourceAndHeapImpl 先看堆块是否存在。存在时按堆块里的
 *     D3D12_HEAP_DESC 建堆、按资源块里的 D3D12_SHARED_RESOURCE::PortableResourceDesc
 *     还原资源描述；资源块末尾的内部资源标志第 1 位（0x2）置位时交回 ID3D12Heap，
 *     未置位时交回堆上偏移 0 的 ID3D12Resource。没有堆块时按 D3D11 描述或旧式描述
 *     建一个二维纹理、只交回 ID3D12Resource。CDevice::OpenSharedHandle 再对交回的
 *     对象 QueryInterface 应用要的接口：没有运行时私有数据的分配被当作二维纹理，
 *     按 ID3D12Heap 打开得到 E_NOINTERFACE（0x80004002），按 ID3D12Resource 打开
 *     得到 Width 0、Format 0 的描述（开发板实测两者都是这样）。
 *   - 写：D3D12 自己建的共享堆与共享提交资源，运行时私有数据都是 0x118 字节的
 *     SKernelOwnedData 原样（NDXGI::CDevice::AllocateCB_0022 取创建参数偏移 0x10
 * 0x118 字节交给 D3DKMTCreateAllocation；开发板实测 D3D12 建的堆与纹理的
 *     运行时私有数据都是 280 字节）。创建参数由 CDevice::CreateTestResourceAndHeap_Worker
 *     填（CreateHeap、CreateCommittedResource 与 CreatePlacedResource 都调它）
 *     CDevice::OpenExistingHeapFromAddressImpl 按同一格式就地构造一份堆的数据交给
 *     打开路径。打包时各字段取哪一处的写法、哪些是推断，逐项写在
 *     pan_wddm_rt_priv_pack 的注里。
 *   - 旧式描述与 D3D11 描述的偏移 0x1C、0x20、0x24 是"带键控互斥"、键控互斥的
 *     全局句柄、同步对象的全局句柄：QueryAndOpenSharedResource 在 0x1C 非 0 时
 *     以 0x20 调 D3DKMTOpenKeyedMutex2、以 0x24 调 D3DKMTOpenSynchronizationObject。
 *     开发板实测 D3D11 建的带键控互斥的 KMT 共享纹理运行时私有数据 104 字节，
 *     偏移 28 为 1，偏移 32、36 两个值分别被 D3DKMTOpenKeyedMutex2 与
 *     D3DKMTOpenSynchronizationObject 打开成功；不带键控互斥的同类纹理三项为 0。
 *
 * 块里的 D3D12_HEAP_DESC 与资源描述在 x86 与 64 位上布局相同（运行时以
 * "Portable" 命名，UINT64 字段按 8 字节对齐），本文件按字节偏移写，不依赖编译器
 * 结构布局。
 *
 * 格式只对版本表（pan_wddm_rt_priv_runtime_row）里的运行时核实过。系统运行时的
 * 版本按 pan_wddm_rt_priv_runtime_class 分三档（取版本见 pan_wddm_rt_version.h）：
 *
 *   - 核实（VERIFIED，精确匹配表内一行）：导出写运行时私有数据，按全局句柄导入时
 *     按它打开键控互斥。
 *   - 同族未核实修订号（SAME_FAMILY，主次版本与生成号同表内一行，只差修订号）：
 *     按全局句柄导入时凭结构校验（pan_wddm_rt_priv_keyed_mutex 回 FOUND）打开键控
 *     互斥，打开失败时降级为不带键控互斥导入；导出只在本进程按 NT 句柄导入过
 *     D3D12 自建的共享对象、且它的运行时私有数据与 pan_wddm_rt_priv_pack 逐双字
 *     比对一致（pan_wddm_rt_priv_compare，结论存在 pan_wddm_rt_version.h）时才写。
 *   - 表外（UNKNOWN，其余版本与读不到版本）：导出不写，按全局句柄导入时不按它
 *     打开键控互斥。
 *
 * 各种不写、不打开都写一行原因。
 *
 * 纯函数，只依赖标准头与 pan_wddm_shared_desc.h，C 与 C++ 都能包含。
 */

#ifndef PAN_WDDM_RT_PRIV_H
#define PAN_WDDM_RT_PRIV_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "pan_wddm_shared_desc.h"

#if defined(__cplusplus)
extern "C" {
#endif

/* ---- 块的格式 ------------------------------------------------------------- */

/* 三块依次排列的总长，与 D3D12 运行时自己写的长度相同 */
#define PAN_WDDM_RT_PRIV_BYTES 0x118u

#define PAN_WDDM_RT_CHUNK_LEGACY_BYTES 0x68u   /* 偏移 0 的旧式描述块 */
#define PAN_WDDM_RT_CHUNK_HEAP_BYTES 0x48u     /* 偏移 0x68 的堆块 */
#define PAN_WDDM_RT_CHUNK_RESOURCE_BYTES 0x68u /* 偏移 0xB0 的资源块 */

/* 运行时按"旧式描述"读的最短长度，以及块头（长度、类型）的长度 */
#define PAN_WDDM_RT_CHUNK_LEGACY_MIN 0x38u
#define PAN_WDDM_RT_CHUNK_HEADER 8u

#define PAN_WDDM_RT_TYPE_LEGACY 0u
#define PAN_WDDM_RT_TYPE_D3D11 4u
#define PAN_WDDM_RT_TYPE_D3D12 6u

#define PAN_WDDM_RT_SUBTYPE_HEAP 0u
#define PAN_WDDM_RT_SUBTYPE_RESOURCE 1u

/* 旧式描述与 D3D11 描述里与键控互斥有关的三个字段 */
#define PAN_WDDM_RT_LEGACY_OFF_KEYED 0x1Cu
#define PAN_WDDM_RT_LEGACY_OFF_KEYED_MUTEX 0x20u
#define PAN_WDDM_RT_LEGACY_OFF_SYNC_OBJECT 0x24u
/* 旧式描述的两个标志字（取值见 pan_wddm_rt_priv_pack 的注） */
#define PAN_WDDM_RT_LEGACY_OFF_FLAG_28 0x28u
#define PAN_WDDM_RT_LEGACY_OFF_FLAG_30 0x30u
/* 类型 4（D3D11 描述）时的宽、高、格式、层数，以及 D3D11 的维度与
 * D3D11_TEXTURE2D_DESC 的起点 */
#define PAN_WDDM_RT_LEGACY_OFF_WIDTH 0x08u
#define PAN_WDDM_RT_LEGACY_OFF_HEIGHT 0x0Cu
#define PAN_WDDM_RT_LEGACY_OFF_FORMAT 0x10u
#define PAN_WDDM_RT_LEGACY_OFF_ARRAY 0x14u
#define PAN_WDDM_RT_D3D11_OFF_DIMENSION 0x38u
#define PAN_WDDM_RT_D3D11_OFF_DESC 0x3Cu
#define PAN_WDDM_RT_D3D11_DIMENSION_TEXTURE2D 3u /* D3D11_RESOURCE_DIMENSION_TEXTURE2D */
#define PAN_WDDM_RT_D3D11_MISC_SHARED 0x2u         /* D3D11_RESOURCE_MISC_SHARED */
#define PAN_WDDM_RT_D3D11_MISC_SHARED_NTHANDLE 0x800u

/* 堆块内的偏移（块起点为 0） */
#define PAN_WDDM_RT_HEAP_OFF_SUBTYPE 0x08u
#define PAN_WDDM_RT_HEAP_OFF_SIZE 0x10u        /* UINT64 SizeInBytes */
#define PAN_WDDM_RT_HEAP_OFF_TYPE 0x18u        /* D3D12_HEAP_PROPERTIES.Type */
#define PAN_WDDM_RT_HEAP_OFF_CPU_PAGE 0x1Cu
#define PAN_WDDM_RT_HEAP_OFF_POOL 0x20u
#define PAN_WDDM_RT_HEAP_OFF_CREATION_NODE 0x24u
#define PAN_WDDM_RT_HEAP_OFF_VISIBLE_NODE 0x28u
#define PAN_WDDM_RT_HEAP_OFF_ALIGNMENT 0x30u   /* UINT64 */
#define PAN_WDDM_RT_HEAP_OFF_FLAGS 0x38u       /* D3D12_HEAP_FLAGS */
#define PAN_WDDM_RT_HEAP_OFF_INTERNAL 0x40u    /* 运行时内部的堆标志 */

/* 资源块内的偏移：0x10是 PortableResourceDesc（D3D12_RESOURCE_DESC1 的字段
 * 依次排列，之后 16 字节为 0），0x60 是运行时内部的资源标志 */
#define PAN_WDDM_RT_RES_OFF_SUBTYPE 0x08u
#define PAN_WDDM_RT_RES_OFF_DIMENSION 0x10u
#define PAN_WDDM_RT_RES_OFF_ALIGNMENT 0x18u    /* UINT64 */
#define PAN_WDDM_RT_RES_OFF_WIDTH 0x20u        /* UINT64 */
#define PAN_WDDM_RT_RES_OFF_HEIGHT 0x28u
#define PAN_WDDM_RT_RES_OFF_DEPTH 0x2Cu        /* UINT16 DepthOrArraySize */
#define PAN_WDDM_RT_RES_OFF_MIPS 0x2Eu         /* UINT16 MipLevels */
#define PAN_WDDM_RT_RES_OFF_FORMAT 0x30u
#define PAN_WDDM_RT_RES_OFF_SAMPLE_COUNT 0x34u
#define PAN_WDDM_RT_RES_OFF_SAMPLE_QUALITY 0x38u
#define PAN_WDDM_RT_RES_OFF_LAYOUT 0x3Cu
#define PAN_WDDM_RT_RES_OFF_FLAGS 0x40u        /* D3D12_RESOURCE_FLAGS */
#define PAN_WDDM_RT_RES_OFF_INTERNAL 0x60u

/* 运行时内部的资源标志：第 1 位置位时 OpenSharedHandle 交回堆 */
#define PAN_WDDM_RT_RES_INTERNAL_OPEN_AS_HEAP 0x00000002u
/* 运行时内部的堆标志：提交资源的隐含堆（IntHeapFlagsToDDIHeapFlags 把它换成
 * DDI 的 0115_IMPLICIT） */
#define PAN_WDDM_RT_HEAP_INTERNAL_IMPLICIT 0x10000000u

/* D3D12 API 的取值 [SDK: ext-src/ms-directx-headers d3d12.h 的
 * D3D12_HEAP_TYPE、D3D12_CPU_PAGE_PROPERTY、D3D12_MEMORY_POOL、
 * D3D12_HEAP_FLAGS、D3D12_RESOURCE_DIMENSION、D3D12_TEXTURE_LAYOUT 与
 * D3D12_RESOURCE_FLAGS]。运行时私有数据记 API 一侧的取值，描述块记 DDI 一侧的
 * 取值，两者的位不同。 */
#define PAN_WDDM_RT_HEAP_TYPE_DEFAULT 1u
#define PAN_WDDM_RT_HEAP_TYPE_CUSTOM 4u
#define PAN_WDDM_RT_CPU_PAGE_UNKNOWN 0u
#define PAN_WDDM_RT_CPU_PAGE_WRITE_COMBINE 2u
#define PAN_WDDM_RT_CPU_PAGE_WRITE_BACK 3u
#define PAN_WDDM_RT_POOL_UNKNOWN 0u
#define PAN_WDDM_RT_POOL_L0 1u
#define PAN_WDDM_RT_HEAP_FLAG_SHARED 0x1u
#define PAN_WDDM_RT_HEAP_FLAG_DENY_BUFFERS 0x4u
#define PAN_WDDM_RT_HEAP_FLAG_DENY_RT_DS_TEXTURES 0x40u
#define PAN_WDDM_RT_HEAP_FLAG_DENY_NON_RT_DS_TEXTURES 0x80u
#define PAN_WDDM_RT_DIMENSION_BUFFER 1u
#define PAN_WDDM_RT_DIMENSION_TEXTURE2D 3u
#define PAN_WDDM_RT_LAYOUT_UNKNOWN 0u
#define PAN_WDDM_RT_LAYOUT_ROW_MAJOR 1u
#define PAN_WDDM_RT_RF_ALLOW_RENDER_TARGET 0x1u
#define PAN_WDDM_RT_RF_ALLOW_DEPTH_STENCIL 0x2u
#define PAN_WDDM_RT_RF_ALLOW_UNORDERED_ACCESS 0x4u
#define PAN_WDDM_RT_RF_DENY_SHADER_RESOURCE 0x8u
#define PAN_WDDM_RT_RF_ALLOW_SIMULTANEOUS_ACCESS 0x20u

/* ---- 核实过的运行时版本 --------------------------------------------------- */

/* 一个核实过的 D3D12Core.dll：VS_FIXEDFILEINFO 的 dwFileVersionMS 与
 * dwFileVersionLS（高 16 位生成号、低 16 位修订号） */
struct pan_wddm_rt_known_runtime {
   uint32_t ms;
   uint32_t ls;
   const char *name; /* 架构与版本，写进日志（英文） */
};

/* 按"主.次.生成.修订"打印版本的四个数，与 printf 的 "%u.%u.%u.%u" 配用 */
#define PAN_WDDM_RT_VERSION_PARTS(ms, ls)                                      \
   (unsigned)((ms) >> 16), (unsigned)((ms) & 0xFFFFu),                         \
      (unsigned)((ls) >> 16), (unsigned)((ls) & 0xFFFFu)

/*
 * 版本表（全文件只有这一张）。一行进表的条件：本文件写的读法与打包取自这一份
 * 运行时的反汇编，并且样本库（单测专用的 pan_wddm_rt_priv_samples.h）里有这一份
 * 运行时自建的缓冲类与纹理类共享对象的运行时私有数据原文，按
 * pan_wddm_rt_priv_compare 逐双字比对一致。单测 pan_wddm_rt_priv 对每一行核这
 * 一条：在表里加行而不贴样本，单测过不了。
 *
 *   - ARM64X 10.0.26100.9457：开发板 System32\D3D12Core.dll（ARM64 与 x64 进程
 *     装载同一份）。读法按它反汇编；开发板实测 ARM64 与 x64 进程里 D3D12 自建的
 *     12 类共享对象各 280 字节，堆、提交缓冲与提交纹理三类的原文在样本库里。
 *
 * 不进表的：开发板 SysWOW64\D3D12Core.dll（x86，10.0.26100.9278，ms=0x000A0000
 * ls=0x65F4243E）与驱动包随 d3d12probe-agility.exe 发布的 Agility 运行时
 * （1.620.2.0，ms=0x0001026C ls=0x00020000）样本库里还没有它们自建对象的原文
 * （取样见 d3d12probe -share -rtpriv）。x86 那一份与表内一行同族（见
 * pan_wddm_rt_priv_runtime_class），Agility 那一份不同族。
 *
 * 第 i 行，越界回 NULL。
 */
static inline const struct pan_wddm_rt_known_runtime *
pan_wddm_rt_priv_runtime_row(size_t i)
{
   static const struct pan_wddm_rt_known_runtime table[] = {
      { 0x000A0000u, 0x65F424F1u, "ARM64X 10.0.26100.9457" },
   };

   return i < sizeof(table) / sizeof(table[0]) ? &table[i] : NULL;
}

/* 精确匹配版本表的一行。回不为空表示核实过（与 pan_wddm_rt_priv_runtime_class
 * 回 VERIFIED 同义） */
static inline const struct pan_wddm_rt_known_runtime *
pan_wddm_rt_priv_runtime_known(uint32_t ms, uint32_t ls)
{
   const struct pan_wddm_rt_known_runtime *row;

   for (size_t i = 0; (row = pan_wddm_rt_priv_runtime_row(i)) != NULL; i++) {
      if (row->ms == ms && row->ls == ls)
         return row;
   }
   return NULL;
}

/* 运行时版本的三档（用法见文件头） */
enum pan_wddm_rt_runtime_class {
   PAN_WDDM_RT_RUNTIME_UNKNOWN = 0,     /* 表外，或读不到版本 */
   PAN_WDDM_RT_RUNTIME_SAME_FAMILY = 1, /* 同族，修订号没有核实 */
   PAN_WDDM_RT_RUNTIME_VERIFIED = 2,    /* 精确匹配表内一行 */
};

/*
 * 按版本表判三档：
 *   - 精确匹配一行：VERIFIED，*ref 指那一行；
 *   - 否则有一行 ms 相同、ls 的高 16 位（生成号）也相同，只差 ls 的低 16 位
 *     （修订号）：SAME_FAMILY，*ref 指那一行（多行同族时取第一行）；
 *   - 其余：UNKNOWN，*ref 为 NULL。
 * ref 可以为空。同一生成号的累积更新只改修订号（开发板 x86 9278 与 ARM64X 9457、
 * 电脑上的 9818 都是 10.0.26100.x），Agility 运行时（1.620.2.0）的主次版本不同。
 * 读不到版本时调用方直接按 UNKNOWN 处理，不调本函数。
 */
static inline enum pan_wddm_rt_runtime_class
pan_wddm_rt_priv_runtime_class(uint32_t ms, uint32_t ls,
                               const struct pan_wddm_rt_known_runtime **ref)
{
   const struct pan_wddm_rt_known_runtime *row, *family = NULL;

   if (ref != NULL)
      *ref = NULL;
   for (size_t i = 0; (row = pan_wddm_rt_priv_runtime_row(i)) != NULL; i++) {
      if (row->ms != ms || (row->ls >> 16) != (ls >> 16))
         continue;
      if (row->ls == ls) {
         if (ref != NULL)
            *ref = row;
         return PAN_WDDM_RT_RUNTIME_VERIFIED;
      }
      if (family == NULL)
         family = row;
   }
   if (family == NULL)
      return PAN_WDDM_RT_RUNTIME_UNKNOWN;
   if (ref != NULL)
      *ref = family;
   return PAN_WDDM_RT_RUNTIME_SAME_FAMILY;
}

/* ---- 小工具 --------------------------------------------------------------- */

static inline void
pan_wddm_rt_put32(unsigned char *p, uint32_t off, uint32_t v)
{
   memcpy(p + off, &v, sizeof(v));
}

static inline void
pan_wddm_rt_put16(unsigned char *p, uint32_t off, uint16_t v)
{
   memcpy(p + off, &v, sizeof(v));
}

static inline void
pan_wddm_rt_put64(unsigned char *p, uint32_t off, uint64_t v)
{
   memcpy(p + off, &v, sizeof(v));
}

static inline uint32_t
pan_wddm_rt_get32(const unsigned char *p, uint32_t off)
{
   uint32_t v;

   memcpy(&v, p + off, sizeof(v));
   return v;
}

/* 描述块的 DDI 资源标志换成 D3D12 API 的资源标志。DENY_SHADER_RESOURCE 只在
 * 深度模板资源上出现（D3D12 要求它与 ALLOW_DEPTH_STENCIL 同时给） */
static inline uint32_t
pan_wddm_rt_api_resource_flags(uint32_t ddi_flags)
{
   uint32_t api = 0;

   if (ddi_flags & PAN_WDDM_SHARED_RF_RENDER_TARGET)
      api |= PAN_WDDM_RT_RF_ALLOW_RENDER_TARGET;
   if (ddi_flags & PAN_WDDM_SHARED_RF_DEPTH_STENCIL) {
      api |= PAN_WDDM_RT_RF_ALLOW_DEPTH_STENCIL;
      if ((ddi_flags & PAN_WDDM_SHARED_RF_SHADER_RESOURCE) == 0)
         api |= PAN_WDDM_RT_RF_DENY_SHADER_RESOURCE;
   }
   if (ddi_flags & PAN_WDDM_SHARED_RF_UNORDERED_ACCESS)
      api |= PAN_WDDM_RT_RF_ALLOW_UNORDERED_ACCESS;
   if (ddi_flags & PAN_WDDM_SHARED_RF_SIMULTANEOUS_ACCESS)
      api |= PAN_WDDM_RT_RF_ALLOW_SIMULTANEOUS_ACCESS;
   return api;
}

/* 描述块的 DDI 堆标志换成 D3D12 API 的堆标志：DDI 的三位是"允许"，API 的三位
 * 是"不允许"；SHARED 恒置（打开方会另外置上） */
static inline uint32_t
pan_wddm_rt_api_heap_flags(uint32_t ddi_flags)
{
   uint32_t api = PAN_WDDM_RT_HEAP_FLAG_SHARED;

   if ((ddi_flags & PAN_WDDM_SHARED_HEAP_FLAG_BUFFERS) == 0)
      api |= PAN_WDDM_RT_HEAP_FLAG_DENY_BUFFERS;
   if ((ddi_flags & PAN_WDDM_SHARED_HEAP_FLAG_RT_DS_TEXTURES) == 0)
      api |= PAN_WDDM_RT_HEAP_FLAG_DENY_RT_DS_TEXTURES;
   if ((ddi_flags & PAN_WDDM_SHARED_HEAP_FLAG_NON_RT_DS_TEXTURES) == 0)
      api |= PAN_WDDM_RT_HEAP_FLAG_DENY_NON_RT_DS_TEXTURES;
   return api;
}

/* ---- 打包：本驱动导出的分配 ----------------------------------------------- */

/* 描述块只记录了二维纹理以外的资源，或者没有资源（只有堆）时，打开方只能按堆
 * 打开；带二维纹理时按提交资源打开。回 1 表示二维纹理 */
static inline int
pan_wddm_rt_priv_desc_is_texture(const struct pan_wddm_shared_desc *desc)
{
   return (desc->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) != 0 &&
          desc->resource_type == PAN_WDDM_SHARED_RT_TEXTURE2D;
}

/* 二维纹理是否按 D3D11 描述写旧式描述块（类型 4）。CreateTestResourceAndHeap_Worker
 * 里写类型 4 的一支要求 IsCrossApiShareableFormat 为真、布局为 UNKNOWN、资源标志不含
 * 深度模板与拒绝采样一类位，但进这一支的完整条件没有查全 [推断]：开发板实测 D3D12
 * 自建的 12 类共享对象（含 64x64 R8G8B8A8_UNORM 的普通、渲染目标与 UAV 纹理）都写
 * 类型 0。类型 4 的排法取自 D3D11 建的共享纹理（见 pan_wddm_rt_priv_pack 的注），
 * 是给 D3D11 打开方还原纹理描述用的。本驱动的条件：单采样、布局 UNDEFINED、不是
 * 深度模板、格式非 0；格式是否跨 API 可共享不另判（D3D 用户态驱动按描述块的
 * CROSS_API 位自己决定能不能打开） */
static inline int
pan_wddm_rt_priv_writes_d3d11(const struct pan_wddm_shared_desc *desc)
{
   return pan_wddm_rt_priv_desc_is_texture(desc) && desc->sample_count == 1 &&
          desc->layout == PAN_WDDM_SHARED_TEXTURE_LAYOUT_UNDEFINED &&
          (desc->resource_flags & PAN_WDDM_SHARED_RF_DEPTH_STENCIL) == 0 &&
          desc->format != 0;
}

/* D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT [SDK: um/d3d12.h] */
#define PAN_WDDM_RT_SMALL_RESOURCE_ALIGNMENT 4096u

/* 小资源判定的第 0 级门槛：D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT
 * [SDK: um/d3d12.h]，即 64 KiB */
#define PAN_WDDM_RT_SMALL_MIP0_MAX ((uint64_t)64 * 1024)

/* 第 0 级在一层、一个平面上的字节数：宽高各按块向上取整后乘每块字节。格式的块
 * 几何为"未知"时回 0（见 pan_wddm_shared_dxgi_block_geometry） */
static inline uint64_t
pan_wddm_rt_priv_mip0_bytes(const struct pan_wddm_shared_desc *desc)
{
   struct pan_wddm_shared_dxgi_block block;
   uint64_t blocks_x, blocks_y;

   if (!pan_wddm_shared_dxgi_block_geometry(desc->format, &block))
      return 0;
   blocks_x = ((uint64_t)desc->width + block.width - 1u) / block.width;
   blocks_y = ((uint64_t)desc->height + block.height - 1u) / block.height;
   return blocks_x * blocks_y * block.bytes;
}

/*
 * 二维纹理能不能按 4 KiB 小资源对齐。资源描述的 Alignment 取 4096 而不满足下列
 * 条件时，运行时把整个描述当作无效：GetCopyableFootprints 的总数回 UINT64_MAX，
 * 调用方拿它建回读缓冲时被拒绝。条件取自 D3D12_RESOURCE_DESC 的文档：
 * "Textures with UNKNOWN layout without MSAA and without render-target nor
 * depth-stencil flags may be created with 4KB Alignment (again, passing the small
 * size restriction)." 与 "If the number of tiles is equal to or less than 16, then
 * the application can create a 4KB aligned resource."（16 个 4 KiB 即 64 KiB）
 * [参考: ext-src/ms-sdk-api-d3d12/sdk-api-src/content/d3d12/ns-d3d12-d3d12_resource_desc.md]：
 *   1. 单采样；
 *   2. 布局为 UNDEFINED（API 的 UNKNOWN）
 *   3. 不带渲染目标与深度模板；
 *   4. 第 0 级在一层、一个平面上的字节数不超过 64 KiB，块压缩格式按块计，层数
 *      与级数不计入。口径与 vkd3d-proton 的小资源判定相同
 *      [参考: ext-src/vkd3d-proton/libs/vkd3d/resource.c]，与 D3D12
 *      前端回答放置对齐时的 D3D12_LAYOUT_SMALL_MIP0_MAX 同一门槛。格式的块几何
 *      为"未知"时（视频格式等）按不满足处理：缺省对齐总是有效的。前三条都满足、
 *      只因块几何"未知"而不满足时，pan_wddm_rt_priv_pack 在返回值里另置
 *      PAN_WDDM_RT_PRIV_PACK_FORMAT_UNKNOWN，由调用方写原因行（格式值）。
 * 电脑上 WARP 实测（结果与适配器无关，见模块文档
 * rk3588gpu-win/docs/vulkan/device-memory/win32-external/platform.md）256x256、7 级、R8G8B8A8_UNORM
 * 第 0 级 256 KiB，Alignment 为 4096 时总数为 UINT64_MAX，为 0 或 65536 时有效；
 * 128x128 单级（正好 64 KiB）与 64x64 四层取 4096 都有效。
 */
static inline int
pan_wddm_rt_priv_small_shape(const struct pan_wddm_shared_desc *desc)
{
   /* 上面的条件 1～3 */
   return desc->sample_count == 1 &&
          desc->layout == PAN_WDDM_SHARED_TEXTURE_LAYOUT_UNDEFINED &&
          (desc->resource_flags & (PAN_WDDM_SHARED_RF_RENDER_TARGET |
                                   PAN_WDDM_SHARED_RF_DEPTH_STENCIL)) == 0;
}

static inline int
pan_wddm_rt_priv_small_texture(const struct pan_wddm_shared_desc *desc)
{
   const uint64_t mip0 = pan_wddm_rt_priv_mip0_bytes(desc);

   return pan_wddm_rt_priv_small_shape(desc) && mip0 != 0 &&
          mip0 <= PAN_WDDM_RT_SMALL_MIP0_MAX;
}

/* pan_wddm_rt_priv_pack 的返回值：0 表示不写；非 0 表示已写，PACKED 位恒置，
 * FORMAT_UNKNOWN 位表示资源块的 Alignment 只因格式（desc->format）的块几何
 * "未知"而写 0 */
#define PAN_WDDM_RT_PRIV_PACKED 0x1
#define PAN_WDDM_RT_PRIV_PACK_FORMAT_UNKNOWN 0x2

/* 描述块的 DDI 资源标志换成 D3D11 的 BindFlags（D3D11_BIND_SHADER_RESOURCE 0x8、
 * D3D11_BIND_RENDER_TARGET 0x20、D3D11_BIND_UNORDERED_ACCESS 0x80
 * [SDK: um/d3d11.h 的 D3D11_BIND_FLAG]） */
static inline uint32_t
pan_wddm_rt_d3d11_bind_flags(uint32_t ddi_flags)
{
   uint32_t bind = 0;

   if (ddi_flags & PAN_WDDM_SHARED_RF_SHADER_RESOURCE)
      bind |= 0x8u;
   if (ddi_flags & PAN_WDDM_SHARED_RF_RENDER_TARGET)
      bind |= 0x20u;
   if (ddi_flags & PAN_WDDM_SHARED_RF_UNORDERED_ACCESS)
      bind |= 0x80u;
   return bind;
}

/*
 * 按已经核对过的描述块（pan_wddm_shared_desc_check 合格）写出 0x118 字节的运行时
 * 私有数据。nt 为真表示分配按 NT 句柄共享。out_size 不足、或描述块不带资源时
 * 不写并回 0（见下面"不写"一条）写了时回 PAN_WDDM_RT_PRIV_PACKED，资源块的
 * Alignment 只因格式的块几何"未知"而写 0 时另置
 * PAN_WDDM_RT_PRIV_PACK_FORMAT_UNKNOWN（本头文件不写日志，原因行由调用方写）。
 *
 * 各字段的来源（"建"指 D3D12 自建共享堆与共享提交资源的
 * CDevice::CreateTestResourceAndHeap_Worker，两个模板实例按同一写法；"开"指
 * CDevice::OpenExistingHeapFromAddressImpl 就地构造的那一份；"读"指
 * CDevice::OpenResourceAndHeapImpl 怎样用这个字段）
 *
 *   旧式描述块（偏移 0）
 *   - 长度 0x68：建与开相同。
 *   - 类型：二维纹理且满足 pan_wddm_rt_priv_writes_d3d11 时写 4，否则写 0（建的
 *     写法）。类型 4 时 0x08、0x0C、0x10、0x14 写宽、高、格式、层数，0x38 写 3
 *     （D3D11 的二维纹理），0x3C 11 个双字照 D3D11_TEXTURE2D_DESC 写：宽、高、
 *     级数、层数、格式、采样数、采样质量、Usage 0（DEFAULT）、BindFlags（按资源
 *     标志换算）、CPUAccessFlags 0、MiscFlags（SHARED 0x2，NT 时另加
 *     SHARED_NTHANDLE 0x800）。前五项的位置取自建；0x38的排法与开发板实测 D3D11
 *     建的 256x256 共享纹理运行时私有数据逐项对得上（km_kmt_fact：
 *     3、256、256、1、1、87、1、0、0、0x28、0、2）MiscFlags 的取值是推断。
 *     D3D12 读的时候只在没有堆块时用这些字段，有堆块时只用下面三项。D3D12 自建
 *     对象写类型 0（开发板实测），类型 4 一支与它们没有可比的原文。
 *   - 0x1C（带键控互斥）、0x20、0x24：写 0，不带键控互斥。
 *   - 0x28：写 1。开发板实测 D3D12 自建的 12 类对象都是 1，堆标志带 DENY_BUFFERS
 *     提交纹理（API 堆标志 0x45、0x85）同样是 1；开也写 1。读：非 0 时运行时给
 *     堆另加内部标志 0x2，为 0 时加 0x4。
 *   - 0x30：写 0（开发板实测 12 类对象都是 0；开写 1，那是"按现有内存建堆"的
 *     路径，不适用）。
 *   - 0x08～0x14 在类型 0 时写 0。开发板实测 D3D12 自建的带渲染目标的纹理在类型 0
 *     时也写宽、高、格式与层数，有堆块时运行时不读这几项，本驱动不写。
 *
 *   堆块（偏移 0x68）
 *   - 长度 0x48、类型 6、子类型 0：建与开相同。
 *   - SizeInBytes 与 Alignment：取描述块的堆字段（建取堆描述，开取现有内存的大小
 *     与对齐）。
 *   - Properties：CPU 不可访问时 DEFAULT 堆（页属性与内存池写 UNKNOWN），可访问时
 *     CUSTOM 堆（WRITE_COMBINE 或 WRITE_BACK，L0）节点掩码写 1。推断：建取应用的
 *     堆属性，读时非 CUSTOM 的堆另经 GetCustomHeapProperties 换算。
 *   - Flags：描述块的三个"允许"位换成 API 的 SHARED 加"不允许"位。D3D12 自建
 *     对象这里记应用给的 API 堆标志（开发板实测：ALLOW_ONLY_BUFFERS 的堆 0xC1，
 *     提交缓冲 0xC1、提交纹理 0x45、带渲染目标的提交纹理 0x85），交给 D3D12 用户
 *     态驱动的 DDI 堆标志却是"三类都允许"（0x26，提交资源 0xA6），所以这几个
 *     "不允许"位不能从描述块还原。PanVK 导出的描述块三类都允许，写 SHARED。
 *   - 0x40 内部堆标志：专用于二维纹理时写隐含堆 0x10000000（运行时换成 DDI 的
 *     0115_IMPLICIT），其余写 0。开发板实测 D3D12 自建的堆写 0x2，提交资源写
 *     0x10000102：0x2 是读方按 0x28 另加的那一位，0x100 的含义没有查明，本驱动
 *     不写这两位；开发板实测不带它们时堆与纹理都能打开。开写 0x12：0x10 与 0x2
 *     来自它自己的堆标志（按现有内存建的堆）。
 *
 *   资源块（偏移 0xB0）
 *   - 长度 0x68、类型 6、子类型 1：建与开相同。
 *   - 二维纹理：照描述块的类型、格式、宽高、层数、级数、采样与布局写；资源标志
 *     换成 API 位。Alignment：满足 pan_wddm_rt_priv_small_texture（单采样、布局
 *     UNDEFINED、不带渲染目标与深度模板、第 0 级不超过 64 KiB）时写 4096
 *     （D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT），其余写 0（缺省对齐，单采样
 *     64 KiB、多重采样 4 MiB）。不满足而写 4096 的描述是无效描述，运行时的各个
 *     入口都按无效处理（GetCopyableFootprints 回 UINT64_MAX）。运行时以资源描述的
 *     Alignment 作 AlignmentRestriction 调 pfnCheckResourceAllocationInfo，再把资源
 *     放进按堆块建的堆。PanVK 的导出分配是图像的实际字节数，不按 64 KiB 取整：
 *     第 0 级不超过 64 KiB 的小纹理按缺省对齐查到的大小会大于堆（单测
 *     d3d12_texture_panvk_cases 的 64x64 R8G8B8A8_SRGB：对齐 0 时 65536、4096 时
 *     20480，分配 20480），所以要写 4096。第 0 级超过 64 KiB 时只能按缺省对齐，
 *     开发板实测的一例查到的大小等于分配（256x256、7 级 R8G8B8A8_UNORM：
 *     pfnCheckExistingResourceAllocationInfo 回 size=360448、alignment=65536，分配
 *     360448）。带渲染目标的小纹理仍按 64 KiB 回答，可能大于分配
 *     [推断]。D3D12 自建的提交纹理
 *     这里记解析后的对齐（开发板实测 65536），与本驱动按分配写的值不可比。0x60
 *     内部资源标志写 0（建：堆标志不带"建堆"位时为 0），打开得到 ID3D12Resource。
 *   - 其余情形：覆盖整个堆的缓冲，Alignment 取堆的对齐、Width 取描述块的
 *     buffer_byte_size（64 位，4 GiB 以上照写；PanVK 导出的缓冲恰好是整个堆）、
 *     ROW_MAJOR、资源标志 0（开的写法：CD3DX12_RESOURCE_DESC2 的 Flags 参数为 0），0x60 写
 *     OPEN_AS_HEAP（开写 2），打开得到 ID3D12Heap。资源块必须写：没有资源块时运行
 *     时把 0x60 当作 0，会按资源打开一个空描述的资源。
 *
 *   不写：描述块不带资源（只建堆的描述块；PanVK 导出总写资源，不论分配多大）。
 *   这样的分配即使写了运行时私有数据，D3D12 运行时打开时仍给驱动资源私有内存，
 *   D3D12 用户态驱动按"描述块不带资源"拒绝，打不开；不写时运行时按二维纹理打开，
 *   按 ID3D12Heap 打开回 E_NOINTERFACE。调用方写原因行。
 */
static inline int
pan_wddm_rt_priv_pack(const struct pan_wddm_shared_desc *desc, int nt,
                      void *out, size_t out_size)
{
   unsigned char *p = (unsigned char *)out;
   unsigned char *legacy, *heap, *res;
   int texture, d3d11, result = PAN_WDDM_RT_PRIV_PACKED;
   uint32_t heap_type, cpu_page, pool, api_heap_flags, internal;

   if (desc == NULL || p == NULL || out_size < PAN_WDDM_RT_PRIV_BYTES)
      return 0;
   if ((desc->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) == 0)
      return 0;
   texture = pan_wddm_rt_priv_desc_is_texture(desc);
   d3d11 = pan_wddm_rt_priv_writes_d3d11(desc);
   api_heap_flags = pan_wddm_rt_api_heap_flags(desc->heap_flags);

   memset(p, 0, PAN_WDDM_RT_PRIV_BYTES);
   legacy = p;
   heap = p + PAN_WDDM_RT_CHUNK_LEGACY_BYTES;
   res = heap + PAN_WDDM_RT_CHUNK_HEAP_BYTES;

   pan_wddm_rt_put32(legacy, 0, PAN_WDDM_RT_CHUNK_LEGACY_BYTES);
   pan_wddm_rt_put32(legacy, 4,
                     d3d11 ? PAN_WDDM_RT_TYPE_D3D11 : PAN_WDDM_RT_TYPE_LEGACY);
   pan_wddm_rt_put32(legacy, PAN_WDDM_RT_LEGACY_OFF_FLAG_28, 1);
   if (d3d11) {
      pan_wddm_rt_put32(legacy, PAN_WDDM_RT_LEGACY_OFF_WIDTH, desc->width);
      pan_wddm_rt_put32(legacy, PAN_WDDM_RT_LEGACY_OFF_HEIGHT, desc->height);
      pan_wddm_rt_put32(legacy, PAN_WDDM_RT_LEGACY_OFF_FORMAT, desc->format);
      pan_wddm_rt_put32(legacy, PAN_WDDM_RT_LEGACY_OFF_ARRAY,
                        desc->depth_or_array_size);
      pan_wddm_rt_put32(legacy, PAN_WDDM_RT_D3D11_OFF_DIMENSION,
                        PAN_WDDM_RT_D3D11_DIMENSION_TEXTURE2D);
      pan_wddm_rt_put32(legacy, PAN_WDDM_RT_D3D11_OFF_DESC + 0x00, desc->width);
      pan_wddm_rt_put32(legacy, PAN_WDDM_RT_D3D11_OFF_DESC + 0x04, desc->height);
      pan_wddm_rt_put32(legacy, PAN_WDDM_RT_D3D11_OFF_DESC + 0x08,
                        desc->mip_levels);
      pan_wddm_rt_put32(legacy, PAN_WDDM_RT_D3D11_OFF_DESC + 0x0C,
                        desc->depth_or_array_size);
      pan_wddm_rt_put32(legacy, PAN_WDDM_RT_D3D11_OFF_DESC + 0x10, desc->format);
      pan_wddm_rt_put32(legacy, PAN_WDDM_RT_D3D11_OFF_DESC + 0x14,
                        desc->sample_count);
      pan_wddm_rt_put32(legacy, PAN_WDDM_RT_D3D11_OFF_DESC + 0x18,
                        desc->sample_quality);
      /* +0x1C Usage 与 +0x24 CPUAccessFlags 为 0 */
      pan_wddm_rt_put32(legacy, PAN_WDDM_RT_D3D11_OFF_DESC + 0x20,
                        pan_wddm_rt_d3d11_bind_flags(desc->resource_flags));
      pan_wddm_rt_put32(legacy, PAN_WDDM_RT_D3D11_OFF_DESC + 0x28,
                        PAN_WDDM_RT_D3D11_MISC_SHARED |
                           (nt ? PAN_WDDM_RT_D3D11_MISC_SHARED_NTHANDLE : 0u));
   }

   switch (desc->heap_cpu_page_property) {
   case PAN_WDDM_SHARED_CPU_PAGE_WRITE_COMBINE:
      heap_type = PAN_WDDM_RT_HEAP_TYPE_CUSTOM;
      cpu_page = PAN_WDDM_RT_CPU_PAGE_WRITE_COMBINE;
      pool = PAN_WDDM_RT_POOL_L0;
      break;
   case PAN_WDDM_SHARED_CPU_PAGE_WRITE_BACK:
      heap_type = PAN_WDDM_RT_HEAP_TYPE_CUSTOM;
      cpu_page = PAN_WDDM_RT_CPU_PAGE_WRITE_BACK;
      pool = PAN_WDDM_RT_POOL_L0;
      break;
   default:
      heap_type = PAN_WDDM_RT_HEAP_TYPE_DEFAULT;
      cpu_page = PAN_WDDM_RT_CPU_PAGE_UNKNOWN;
      pool = PAN_WDDM_RT_POOL_UNKNOWN;
      break;
   }

   internal = texture ? PAN_WDDM_RT_HEAP_INTERNAL_IMPLICIT : 0;

   pan_wddm_rt_put32(heap, 0, PAN_WDDM_RT_CHUNK_HEAP_BYTES);
   pan_wddm_rt_put32(heap, 4, PAN_WDDM_RT_TYPE_D3D12);
   pan_wddm_rt_put32(heap, PAN_WDDM_RT_HEAP_OFF_SUBTYPE,
                     PAN_WDDM_RT_SUBTYPE_HEAP);
   pan_wddm_rt_put64(heap, PAN_WDDM_RT_HEAP_OFF_SIZE, desc->heap_byte_size);
   pan_wddm_rt_put32(heap, PAN_WDDM_RT_HEAP_OFF_TYPE, heap_type);
   pan_wddm_rt_put32(heap, PAN_WDDM_RT_HEAP_OFF_CPU_PAGE, cpu_page);
   pan_wddm_rt_put32(heap, PAN_WDDM_RT_HEAP_OFF_POOL, pool);
   pan_wddm_rt_put32(heap, PAN_WDDM_RT_HEAP_OFF_CREATION_NODE, 1);
   pan_wddm_rt_put32(heap, PAN_WDDM_RT_HEAP_OFF_VISIBLE_NODE, 1);
   pan_wddm_rt_put64(heap, PAN_WDDM_RT_HEAP_OFF_ALIGNMENT,
                     desc->heap_alignment);
   pan_wddm_rt_put32(heap, PAN_WDDM_RT_HEAP_OFF_FLAGS, api_heap_flags);
   pan_wddm_rt_put32(heap, PAN_WDDM_RT_HEAP_OFF_INTERNAL, internal);

   pan_wddm_rt_put32(res, 0, PAN_WDDM_RT_CHUNK_RESOURCE_BYTES);
   pan_wddm_rt_put32(res, 4, PAN_WDDM_RT_TYPE_D3D12);
   pan_wddm_rt_put32(res, PAN_WDDM_RT_RES_OFF_SUBTYPE,
                     PAN_WDDM_RT_SUBTYPE_RESOURCE);
   if (texture) {
      struct pan_wddm_shared_dxgi_block block;

      if (pan_wddm_rt_priv_small_shape(desc) &&
          !pan_wddm_shared_dxgi_block_geometry(desc->format, &block))
         result |= PAN_WDDM_RT_PRIV_PACK_FORMAT_UNKNOWN;
      pan_wddm_rt_put32(res, PAN_WDDM_RT_RES_OFF_DIMENSION,
                        PAN_WDDM_RT_DIMENSION_TEXTURE2D);
      pan_wddm_rt_put64(res, PAN_WDDM_RT_RES_OFF_ALIGNMENT,
                        pan_wddm_rt_priv_small_texture(desc)
                           ? PAN_WDDM_RT_SMALL_RESOURCE_ALIGNMENT
                           : 0);
      pan_wddm_rt_put64(res, PAN_WDDM_RT_RES_OFF_WIDTH, desc->width);
      pan_wddm_rt_put32(res, PAN_WDDM_RT_RES_OFF_HEIGHT, desc->height);
      pan_wddm_rt_put16(res, PAN_WDDM_RT_RES_OFF_DEPTH,
                        (uint16_t)desc->depth_or_array_size);
      pan_wddm_rt_put16(res, PAN_WDDM_RT_RES_OFF_MIPS,
                        (uint16_t)desc->mip_levels);
      pan_wddm_rt_put32(res, PAN_WDDM_RT_RES_OFF_FORMAT, desc->format);
      pan_wddm_rt_put32(res, PAN_WDDM_RT_RES_OFF_SAMPLE_COUNT,
                        desc->sample_count);
      pan_wddm_rt_put32(res, PAN_WDDM_RT_RES_OFF_SAMPLE_QUALITY,
                        desc->sample_quality);
      pan_wddm_rt_put32(res, PAN_WDDM_RT_RES_OFF_LAYOUT,
                        desc->layout == PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR
                           ? PAN_WDDM_RT_LAYOUT_ROW_MAJOR
                           : PAN_WDDM_RT_LAYOUT_UNKNOWN);
      pan_wddm_rt_put32(res, PAN_WDDM_RT_RES_OFF_FLAGS,
                        pan_wddm_rt_api_resource_flags(desc->resource_flags));
      pan_wddm_rt_put32(res, PAN_WDDM_RT_RES_OFF_INTERNAL, 0);
   } else {
      pan_wddm_rt_put32(res, PAN_WDDM_RT_RES_OFF_DIMENSION,
                        PAN_WDDM_RT_DIMENSION_BUFFER);
      pan_wddm_rt_put64(res, PAN_WDDM_RT_RES_OFF_ALIGNMENT,
                        desc->heap_alignment);
      pan_wddm_rt_put64(res, PAN_WDDM_RT_RES_OFF_WIDTH, desc->buffer_byte_size);
      pan_wddm_rt_put32(res, PAN_WDDM_RT_RES_OFF_HEIGHT, 1);
      pan_wddm_rt_put16(res, PAN_WDDM_RT_RES_OFF_DEPTH, 1);
      pan_wddm_rt_put16(res, PAN_WDDM_RT_RES_OFF_MIPS, 1);
      pan_wddm_rt_put32(res, PAN_WDDM_RT_RES_OFF_SAMPLE_COUNT, 1);
      pan_wddm_rt_put32(res, PAN_WDDM_RT_RES_OFF_LAYOUT,
                        PAN_WDDM_RT_LAYOUT_ROW_MAJOR);
      pan_wddm_rt_put32(res, PAN_WDDM_RT_RES_OFF_FLAGS, 0);
      pan_wddm_rt_put32(res, PAN_WDDM_RT_RES_OFF_INTERNAL,
                        PAN_WDDM_RT_RES_INTERNAL_OPEN_AS_HEAP);
   }

   return result;
}

/* ---- 打开形态的核对 ------------------------------------------------------- */

/*
 * D3D12 打开方收到的形态与 Vulkan 导出的描述块是否相符。本驱动给带资源的描述块
 * 写的运行时私有数据总带资源块：二维纹理按资源打开，其余（覆盖整个堆的缓冲）
 * 按堆打开并连带这块缓冲，两种情形运行时都交来资源私有内存（开发板实测：打开
 * Vulkan 导出的堆时 pfnOpenHeapAndResource 收到缓冲，打开导出的图像时收到纹理）。
 * has_resource 为假（hResource 为空）表示运行时没有按这份数据的资源块打开，可能
 * 是打开方装载的运行时（例如应用带的 Agility 运行时）读法不同 [推断]。导出方没有
 * 写这份数据时运行时按旧式二维纹理处理，不调到这里（开发板实测本驱动收不到打开
 * 调用）。
 *
 * 不是 Vulkan 导出、描述块不带资源（打开方另按"描述块不带资源"处理）或相符时
 * 回 NULL；不符时回英文原因（写进日志），*field 交回描述块里不符的字段名。
 * 打开入口拿不到运行时还原的资源描述（D3D12DDIARG_OPENHEAP_0003 只有私有数据与
 * 句柄），所以"运行时交来的资源类型与描述块不同"一类不符在这里查不出。
 */
static inline const char *
pan_wddm_rt_priv_open_shape_mismatch(const struct pan_wddm_shared_desc *desc,
                                     int has_resource, const char **field)
{
   if (field != NULL)
      *field = NULL;
   if (desc == NULL || (desc->flags & PAN_WDDM_SHARED_DESC_F_VK_EXPORT) == 0 ||
       (desc->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) == 0 || has_resource)
      return NULL;
   if (field != NULL)
      *field = "resource_type";
   return pan_wddm_rt_priv_desc_is_texture(desc)
             ? "the description block is a 2D texture exported by Vulkan, the "
               "runtime opened a heap without a resource"
             : "the description block is a heap with a buffer over it exported "
               "by Vulkan, the runtime opened a heap without the buffer";
}

/* ---- 与 D3D12 自建对象的原文比对 ------------------------------------------ */

/*
 * D3D12 自建的共享对象，运行时私有数据是运行时自己写的 280 字节；同一对象的资源级
 * 私有数据里的描述块是本项目的 D3D12 用户态驱动写的（不带 VK_EXPORT）。拿描述块
 * 经 pan_wddm_rt_priv_pack 打包，与运行时写的那份逐双字比，就知道本文件的打包在
 * 这一份运行时上对不对。两处用它：单测按样本库（pan_wddm_rt_priv_samples.h）里的
 * 开发板原文比；kmod 按 NT 句柄导入 D3D12 自建对象时在活数据上比，比对结论决定
 * 同族未核实修订号的运行时能不能导出（见文件头）。
 *
 * 比对规则只写在这里：不比的双字（pan_wddm_rt_priv_cmp_skip）、可比对象的分类
 * （pan_wddm_rt_priv_cmp_class）与各类有意不同的双字（pan_wddm_rt_priv_cmp_own）。
 */

/* 运行时私有数据的双字个数（70） */
#define PAN_WDDM_RT_PRIV_DWORDS (PAN_WDDM_RT_PRIV_BYTES / 4u)

/*
 * 不比的双字（字节偏移，4 的倍数）。依据是运行时的读法（文件头注），不是"值
 * 不同"：
 *   - 旧式描述块里除长度、类型、0x1C、0x28、0x30 以外的 21 个双字：有堆块时运行时
 *     只用后三项。类型 0 时它只拷前 0x38 字节，0x38 起不进 SKernelOwnedData；0x1C
 *     为 0 时 0x20、0x24 不读。开发板原文里这些位置是进程地址与栈上残留（ARM64 的
 *     heap 一份在 0x34 起是 UTF-16 串），两个进程不同。
 *   - 结构里的 7 个对齐填充：堆块与资源块的 0x0C（子类型之后、UINT64 之前）；堆块
 *     0x2C（D3D12_HEAP_PROPERTIES 之后、Alignment 之前）；堆块 0x3C（D3D12_HEAP_DESC
 *     的尾部填充：自 0x10 起 44 字节，按 UINT64 对齐到 48，Flags 之后的 4 字节）；
 *     资源块 0x14（Dimension 之后、Alignment 之前）；两块末尾内部标志之后的 4 字节
 *     （堆块 0x44、资源块 0x64）。D3D12_HEAP_DESC 与 D3D12_RESOURCE_DESC1 按 UINT64
 *     对齐 [SDK: um/d3d12.h]。运行时不清这些填充：开发板六份样本的堆块 0x3C 碰巧都
 *     是 0，电脑 10.0.26100.9818 上同建法的堆与缓冲是 1（x64）与 0x00ffffff（x86），
 *     同一进程里各适配器也不一样。
 * 偏移相对整份数据；块内偏移加块起点（堆块 0x68、资源块 0xB0）。回 1 表示不比。
 */
static inline int
pan_wddm_rt_priv_cmp_skip(uint32_t off)
{
   const uint32_t heap = PAN_WDDM_RT_CHUNK_LEGACY_BYTES;
   const uint32_t res = heap + PAN_WDDM_RT_CHUNK_HEAP_BYTES;

   if (off < PAN_WDDM_RT_CHUNK_LEGACY_BYTES)
      return off != 0x00 && off != 0x04 && off != PAN_WDDM_RT_LEGACY_OFF_KEYED &&
             off != PAN_WDDM_RT_LEGACY_OFF_FLAG_28 &&
             off != PAN_WDDM_RT_LEGACY_OFF_FLAG_30;
   return off == heap + 0x0C || /* 堆块：子类型之后的填充 */
          off == heap + 0x2C || /* 堆块：Properties 之后的填充 */
          off == heap + 0x3C || /* 堆块：D3D12_HEAP_DESC 的尾部填充 */
          off == heap + 0x44 || /* 堆块：内部堆标志之后的填充 */
          off == res + 0x0C ||  /* 资源块：子类型之后的填充 */
          off == res + 0x14 ||  /* 资源块：Dimension 之后的填充 */
          off == res + 0x64;    /* 资源块：内部资源标志之后的填充 */
}

/* 可比对象的分类：只认样本库覆盖的两类，其余一律 NONE，不下结论 */
enum pan_wddm_rt_cmp_class {
   PAN_WDDM_RT_CMP_NONE = 0,
   PAN_WDDM_RT_CMP_BUFFER = 1,  /* 带资源、资源类型是缓冲（堆与提交缓冲） */
   PAN_WDDM_RT_CMP_TEXTURE = 2, /* 带资源、二维、单采样、ROW_MAJOR、不带 RT/DS */
};

/* 有意不同的双字表里"适用的类"的位 */
#define PAN_WDDM_RT_CMP_CLASS_BIT(cls) (1u << (unsigned)(cls))

/*
 * 描述块属于哪一类。纹理类的条件取自样本库里的 tex_plain64（64x64
 * R8G8B8A8_UNORM，不带资源标志）：D3D12 用户态驱动给这类纹理记的 DDI 布局是
 * ROW_MAJOR；带渲染目标、深度模板或多重采样的纹理布局与对齐另有规则，样本库没有
 * 它们的原文。desc 为空回 NONE。
 */
static inline enum pan_wddm_rt_cmp_class
pan_wddm_rt_priv_cmp_class(const struct pan_wddm_shared_desc *desc)
{
   if (desc == NULL || (desc->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) == 0)
      return PAN_WDDM_RT_CMP_NONE;
   if (desc->resource_type == PAN_WDDM_SHARED_RT_BUFFER)
      return PAN_WDDM_RT_CMP_BUFFER;
   if (desc->resource_type == PAN_WDDM_SHARED_RT_TEXTURE2D &&
       desc->sample_count == 1 &&
       desc->layout == PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR &&
       (desc->resource_flags & (PAN_WDDM_SHARED_RF_RENDER_TARGET |
                                PAN_WDDM_SHARED_RF_DEPTH_STENCIL)) == 0)
      return PAN_WDDM_RT_CMP_TEXTURE;
   return PAN_WDDM_RT_CMP_NONE;
}

/* 有意不同的一行：偏移、适用的类（PAN_WDDM_RT_CMP_CLASS_BIT 的或）与理由 */
struct pan_wddm_rt_cmp_own_row {
   uint32_t off;
   uint32_t classes;
   const char *why; /* 英文 */
};

/*
 * 本驱动的打包与 D3D12 自建对象的原文有意不同的双字。这些位置在 D3D12 自建对象
 * 上记的是应用的 API 参数或运行时解析后的值，描述块里没有，本驱动按导出的需要
 * 写；运行时比对时不比，单测按样本逐项核本驱动的值与原文确实不同：
 *   - 0xA0 堆块 Flags：运行时记应用给的 API 堆标志（ALLOW_ONLY_BUFFERS 0xC1、提交
 *     纹理 0x45），交给 D3D12 用户态驱动的 DDI 堆标志是三类都允许（0x26 或
 *     0xA6），"不允许"位不能从描述块还原；PanVK 导出三类都允许，写 SHARED。
 *   - 0xA8 堆块内部堆标志：0x2 由读方按旧式块 0x28 另加，0x100 的含义没有查明，
 *     本驱动只写隐含堆位（纹理）。
 *   - 0x110 资源块内部资源标志（缓冲类）：提交缓冲交回资源（原文 0），本驱动的
 *     缓冲描述块是导出的整块内存，总按堆打开（写 2）；堆的原文也是 2。
 *   - 0xC8 资源块 Alignment（纹理类）：运行时记解析后的 64 KiB 对齐，本驱动写资源
 *     描述的 Alignment（ROW_MAJOR 布局取缺省对齐，写 0；见
 *     pan_wddm_rt_priv_small_texture）。
 *   - 0xEC 资源块 Layout（纹理类）：描述块记 DDI 的 Layout（运行时按
 *     pfnCheckResourceAllocationInfo 的答复交 ROW_MAJOR），运行时私有数据记 API 的
 *     UNKNOWN。
 * 第 i 行，越界回 NULL。
 */
static inline const struct pan_wddm_rt_cmp_own_row *
pan_wddm_rt_priv_cmp_own_row(size_t i)
{
#define PAN_WDDM_RT_CMP_BOTH                                                   \
   (PAN_WDDM_RT_CMP_CLASS_BIT(PAN_WDDM_RT_CMP_BUFFER) |                        \
    PAN_WDDM_RT_CMP_CLASS_BIT(PAN_WDDM_RT_CMP_TEXTURE))
   static const struct pan_wddm_rt_cmp_own_row table[] = {
      { 0xA0u, PAN_WDDM_RT_CMP_BOTH,
        "API heap deny bits are not in the DDI heap flags" },
      { 0xA8u, PAN_WDDM_RT_CMP_BOTH,
        "internal heap flags 0x2 and 0x100 are not written" },
      { 0x110u, PAN_WDDM_RT_CMP_CLASS_BIT(PAN_WDDM_RT_CMP_BUFFER),
        "a buffer description is opened as a heap" },
      { 0xC8u, PAN_WDDM_RT_CMP_CLASS_BIT(PAN_WDDM_RT_CMP_TEXTURE),
        "the runtime records the resolved alignment, a row-major texture takes "
        "the default alignment" },
      { 0xECu, PAN_WDDM_RT_CMP_CLASS_BIT(PAN_WDDM_RT_CMP_TEXTURE),
        "the description records the DDI layout" },
   };
#undef PAN_WDDM_RT_CMP_BOTH

   return i < sizeof(table) / sizeof(table[0]) ? &table[i] : NULL;
}

/* off 在 cls 类里是不是有意不同的双字；是时 *why 交回理由（why 可以为空） */
static inline int
pan_wddm_rt_priv_cmp_own(enum pan_wddm_rt_cmp_class cls, uint32_t off,
                         const char **why)
{
   const struct pan_wddm_rt_cmp_own_row *row;

   if (why != NULL)
      *why = NULL;
   if (cls == PAN_WDDM_RT_CMP_NONE)
      return 0;
   for (size_t i = 0; (row = pan_wddm_rt_priv_cmp_own_row(i)) != NULL; i++) {
      if (row->off == off && (row->classes & PAN_WDDM_RT_CMP_CLASS_BIT(cls))) {
         if (why != NULL)
            *why = row->why;
         return 1;
      }
   }
   return 0;
}

/* pan_wddm_rt_priv_compare 的结果 */
enum pan_wddm_rt_cmp_result {
   PAN_WDDM_RT_CMP_NOT_COMPARABLE = 0,
   PAN_WDDM_RT_CMP_EQUAL = 1,
   PAN_WDDM_RT_CMP_DIFFERENT = 2,
};

struct pan_wddm_rt_cmp {
   enum pan_wddm_rt_cmp_class cls;
   const char *why_not;            /* NOT_COMPARABLE 的原因（英文） */
   uint32_t compared;              /* 比了的双字个数 */
   uint32_t bad_off, mine, theirs; /* DIFFERENT 时第一个不同的双字 */
};

/*
 * 拿 D3D12 自建对象的描述块打包，与运行时交回的运行时私有数据逐双字比。
 *
 * 以下情形回 NOT_COMPARABLE，out->why_not 写原因：
 *   - desc 为空、不带资源，或带 VK_EXPORT（不是 D3D12 自建）；
 *   - 分类为 NONE；
 *   - runtime_data 为空，或 size 不是 280（D3D11 建的共享纹理是 104 字节）；
 *   - 运行时的数据在 0x68 处没有"长度 0x48、类型 6、子类型 0"的堆块头，或在 0xB0
 *     处没有"长度 0x68、类型 6"的资源块头；
 *   - pan_wddm_rt_priv_pack 不写。
 * D3D12 只按 NT 句柄共享，打包时 nt 固定为 1；两类对象都不走类型 4，nt 不影响
 * 结果。
 *
 * 其余情形：70 个双字里去掉不比的与该类有意不同的，逐个比（按现有样本缓冲类 39
 * 个、纹理类 38 个），全相等回 EQUAL；否则回 DIFFERENT，out 交回第一个不同的偏移
 * 与两边的值（mine 是打包的、theirs 是运行时的）。out 可以为空。
 */
static inline enum pan_wddm_rt_cmp_result
pan_wddm_rt_priv_compare(const struct pan_wddm_shared_desc *desc,
                         const void *runtime_data, size_t size,
                         struct pan_wddm_rt_cmp *out)
{
   const unsigned char *theirs = (const unsigned char *)runtime_data;
   const uint32_t heap = PAN_WDDM_RT_CHUNK_LEGACY_BYTES;
   const uint32_t res = heap + PAN_WDDM_RT_CHUNK_HEAP_BYTES;
   unsigned char mine[PAN_WDDM_RT_PRIV_BYTES];
   enum pan_wddm_rt_cmp_result result = PAN_WDDM_RT_CMP_EQUAL;
   struct pan_wddm_rt_cmp local;

   if (out == NULL)
      out = &local;
   memset(out, 0, sizeof(*out));

#define PAN_WDDM_RT_CMP_NOT(r)                                                 \
   do {                                                                        \
      out->why_not = (r);                                                      \
      return PAN_WDDM_RT_CMP_NOT_COMPARABLE;                                   \
   } while (0)

   if (desc == NULL)
      PAN_WDDM_RT_CMP_NOT("there is no description block");
   if ((desc->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) == 0)
      PAN_WDDM_RT_CMP_NOT("the description block carries no resource");
   if ((desc->flags & PAN_WDDM_SHARED_DESC_F_VK_EXPORT) != 0)
      PAN_WDDM_RT_CMP_NOT("the description block is a Vulkan export, not a "
                          "D3D12-created object");
   out->cls = pan_wddm_rt_priv_cmp_class(desc);
   if (out->cls == PAN_WDDM_RT_CMP_NONE)
      PAN_WDDM_RT_CMP_NOT("the object is neither a buffer nor a single-sampled "
                          "row-major 2D texture without render target or depth "
                          "stencil, no samples cover it");
   if (theirs == NULL)
      PAN_WDDM_RT_CMP_NOT("there is no runtime private data");
   if (size != PAN_WDDM_RT_PRIV_BYTES)
      PAN_WDDM_RT_CMP_NOT("the runtime private data is not 280 bytes");
   if (pan_wddm_rt_get32(theirs, heap) != PAN_WDDM_RT_CHUNK_HEAP_BYTES ||
       pan_wddm_rt_get32(theirs, heap + 4) != PAN_WDDM_RT_TYPE_D3D12 ||
       pan_wddm_rt_get32(theirs, heap + PAN_WDDM_RT_HEAP_OFF_SUBTYPE) !=
          PAN_WDDM_RT_SUBTYPE_HEAP)
      PAN_WDDM_RT_CMP_NOT("the runtime private data has no heap chunk at "
                          "0x68");
   if (pan_wddm_rt_get32(theirs, res) != PAN_WDDM_RT_CHUNK_RESOURCE_BYTES ||
       pan_wddm_rt_get32(theirs, res + 4) != PAN_WDDM_RT_TYPE_D3D12)
      PAN_WDDM_RT_CMP_NOT("the runtime private data has no resource chunk at "
                          "0xb0");
   if (!pan_wddm_rt_priv_pack(desc, 1, mine, sizeof(mine)))
      PAN_WDDM_RT_CMP_NOT("pan_wddm_rt_priv_pack writes nothing for this "
                          "description block");
#undef PAN_WDDM_RT_CMP_NOT

   for (uint32_t i = 0; i < PAN_WDDM_RT_PRIV_DWORDS; i++) {
      const uint32_t off = i * 4u;
      uint32_t m, t;

      if (pan_wddm_rt_priv_cmp_skip(off) ||
          pan_wddm_rt_priv_cmp_own(out->cls, off, NULL))
         continue;
      m = pan_wddm_rt_get32(mine, off);
      t = pan_wddm_rt_get32(theirs, off);
      out->compared++;
      if (m != t && result == PAN_WDDM_RT_CMP_EQUAL) {
         result = PAN_WDDM_RT_CMP_DIFFERENT;
         out->bad_off = off;
         out->mine = m;
         out->theirs = t;
      }
   }
   return result;
}

/* ---- 解析：打开时取键控互斥 ----------------------------------------------- */

/* pan_wddm_rt_priv_keyed_mutex 的结果 */
enum pan_wddm_rt_keyed_status {
   PAN_WDDM_RT_KEYED_NONE = 0,      /* 没有带键控互斥的描述块 */
   PAN_WDDM_RT_KEYED_FOUND = 1,     /* 两个全局句柄已交回 */
   PAN_WDDM_RT_KEYED_MALFORMED = 2, /* 块长度不合格，或标了键控互斥而句柄为 0 */
};

/*
 * 照运行时的读法逐块走一遍运行时私有数据，在旧式描述或 D3D11 描述（类型不是 6、
 * 长度不小于 0x38）里找"带键控互斥"。找到时把键控互斥与同步对象的全局句柄写进
 * 两个出参。块长度小于 8 或超出剩余字节时回 MALFORMED（运行时按同样的长度前进，
 * 长度为 0 的块会让它停在原处），*bad_offset 交回出错块的偏移。
 */
static inline enum pan_wddm_rt_keyed_status
pan_wddm_rt_priv_keyed_mutex(const void *data, size_t size,
                             uint32_t *out_keyed_mutex,
                             uint32_t *out_sync_object, uint32_t *bad_offset)
{
   const unsigned char *p = (const unsigned char *)data;
   size_t off = 0;

   *out_keyed_mutex = 0;
   *out_sync_object = 0;
   if (bad_offset != NULL)
      *bad_offset = 0;
   if (p == NULL)
      return PAN_WDDM_RT_KEYED_NONE;

   while (size - off >= PAN_WDDM_RT_CHUNK_HEADER) {
      const uint32_t len = pan_wddm_rt_get32(p + off, 0);
      const uint32_t type = pan_wddm_rt_get32(p + off, 4);

      if (len < PAN_WDDM_RT_CHUNK_HEADER || len > size - off) {
         if (bad_offset != NULL)
            *bad_offset = (uint32_t)off;
         return PAN_WDDM_RT_KEYED_MALFORMED;
      }
      if (type != PAN_WDDM_RT_TYPE_D3D12 && len >= PAN_WDDM_RT_CHUNK_LEGACY_MIN &&
          pan_wddm_rt_get32(p + off, PAN_WDDM_RT_LEGACY_OFF_KEYED) != 0) {
         const uint32_t km =
            pan_wddm_rt_get32(p + off, PAN_WDDM_RT_LEGACY_OFF_KEYED_MUTEX);
         const uint32_t sync =
            pan_wddm_rt_get32(p + off, PAN_WDDM_RT_LEGACY_OFF_SYNC_OBJECT);

         if (km == 0 || sync == 0) {
            if (bad_offset != NULL)
               *bad_offset = (uint32_t)off;
            return PAN_WDDM_RT_KEYED_MALFORMED;
         }
         *out_keyed_mutex = km;
         *out_sync_object = sync;
         return PAN_WDDM_RT_KEYED_FOUND;
      }
      off += len;
   }

   return PAN_WDDM_RT_KEYED_NONE;
}

#if defined(__cplusplus)
} /* extern "C" */
#endif

#endif /* PAN_WDDM_RT_PRIV_H */
