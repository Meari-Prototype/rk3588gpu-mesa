/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * UmdCaps.h --
 *    职责：功能等级、11.1 接口与能力上报、着色器缓存、屏种类及对应开关。
 */
#pragma once

#ifndef D3D10UMD_UMD_CAPS_H
#define D3D10UMD_UMD_CAPS_H

#include <stdint.h>

#include "ArchCaps.h"
#include "ThreadPolicy.h"

namespace d3d10umd_policy {

/* 只报 D3D10.0 DDI 的回退开关 */
#define D3D10UMD_FL100_SWITCH_PATH "C:\\rock5t\\rk_umd_fl100.txt"
#define D3D10UMD_FL100_SWITCH_NAME "rk_umd_fl100.txt"
/* 同一个开关的适配器键来源——适配器键里的 REG_DWORD */
#define D3D10UMD_FL100_REG_VALUE "RK_UMD_FL100"
#define D3D10UMD_FL100_REG_VALUE_W L"RK_UMD_FL100"

/* 报 D3D11.1 DDI 的开关。缺省开，
 * 环境变量、适配器键与两处文件任一处关即关；旧的打开文件只用来在日志里注明"已不需要" */
#define D3D10UMD_D3D11_SWITCH_ENV "RK_UMD_D3D11"
#define D3D10UMD_D3D11_OFF_SWITCH_PATH "C:\\rock5t\\rk_umd_d3d11_off.txt"
#define D3D10UMD_D3D11_OFF_SWITCH_NAME "rk_umd_d3d11_off.txt"
#define D3D10UMD_D3D11_LEGACY_ON_PATH "C:\\rock5t\\rk_umd_d3d11.txt"
#define D3D10UMD_D3D11_LEGACY_ON_NAME "rk_umd_d3d11.txt"

/* D11：功能等级测试开关。只有进程环境变量一路、
 * 取值恰为 "1"，没有文件与缺省开的写法——dwm 不受影响。 */
#define D3D10UMD_FL11_SWITCH_ENV "RK_UMD_FL11"

/* 缺省改档：退到 10_1 的关闭开关。环境变量与上面的测试
 * 开关同一条：恰好 "1" 是测试开关，恰好 "0" 是关闭开关，其它取值按不设。
 * 适配器键的 RK_UMD_FL11=1 与两处文件（与第八节的 D3D11.1 关闭文件同判：
 * 存在且不是目录 = 关）也把上限压到 10_1。 */
#define D3D10UMD_FL11_OFF_SWITCH_PATH "C:\\rock5t\\rk_umd_fl11_off.txt"
#define D3D10UMD_FL11_OFF_SWITCH_NAME "rk_umd_fl11_off.txt"

/* 退到 11_0 的关闭开关：环境变量、适配器键 RK_UMD_FL111=1 与两处文件，没有测试开关。 */
#define D3D10UMD_FL111_SWITCH_ENV "RK_UMD_FL111"
#define D3D10UMD_FL111_OFF_SWITCH_PATH "C:\\rock5t\\rk_umd_fl111_off.txt"
#define D3D10UMD_FL111_OFF_SWITCH_NAME "rk_umd_fl111_off.txt"

/* D11-OPT：接口档开关。环境变量一路选上限，
 * 另有适配器键 RK_UMD_DDI111=1 与两处关闭文件把上限压回 111；缺省 26。 */
#define D3D10UMD_DDI_SWITCH_ENV "RK_UMD_DDI"
#define D3D10UMD_DDI_OFF_SWITCH_PATH "C:\\rock5t\\rk_umd_ddi111.txt"
#define D3D10UMD_DDI_OFF_SWITCH_NAME "rk_umd_ddi111.txt"

/* GetCaps(D3D11DDICAPS_3DPIPELINESUPPORT) 的值 =
 * D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(level) 的或（d3d10umddi.h：10_0 = 0、
 * 10_1 = 1、11_0 = 2、11_1 = 3，编码 1 << level）。回退开关开着时
 * 返回 0，即回退到只报 10.0 时的上报；0x1 只在电脑上验证过，开发板没有运行过。
 * D11：fl101 = 回退开关没开（报 10.0 与 10.1 两套
 * DDI）；highest = 报告的档（D3D11DDI_3DPIPELINELEVEL 的取值，调用点传适配器结论
 * FlLimitCheck.h 的 DecideLevels 给出的 reported：最终最高档 = min(11_1, 关闭开关的
 * 上限, 预核结论)、测试开关只免预核，OFF 模式下折成 10_1）。
 * 10_0 与 10_1 恒报（highest 低于 10_1 时也报这两档：fl101 开着就是两套 DDI）；
 * highest 到 11_0 加 11_0 位，到 11_1 加 11_1 位。12_x 及以上按 11_1 算：本驱动
 * 不报 12_x。fl101 = false 返回 0（回退开关开着时的老行为，与最高档无关）。 */
inline unsigned
PipelineSupportCaps(bool fl101, unsigned highest)
{
   unsigned caps;

   if (!fl101)
      return 0u;
   caps = (1u << 0) | (1u << 1);   /* 10_0 | 10_1 */
   if (highest >= 2u)              /* 11_0 */
      caps |= 1u << 2;
   if (highest >= 3u)              /* 11_1；12_x 及以上也落在这里 */
      caps |= 1u << 3;
   return caps;
}

/* ---- 3D 管线等级的取出（D11 工作流，文件头第二十节；CreateDevice 调用） ---- */

/* CREATEDEVICE_FLAG_3DPIPELINESUPPORT 的 5 位摊在 Flags 的 0xCE 上：低 3 位在
 * 0xE（移 1 位）、高 2 位在 0xC0（移 3 位）[SDK: um/d3d10umddi.h]。
 * 写死避免单测要 WDK 头（Device.cpp 拿真实宏 D3D11DDI_EXTRACT_3DPIPELINELEVEL_
 * FROM_FLAGS 用 static_assert 在代表性 Flags 上同判，做法同 DDI_SUPPORTED_*）。 */
static const unsigned CREATEDEV_FL3D_SHIFT = 0x1u;
static const unsigned CREATEDEV_FL3D_MASK = 0x7u << 0x1u;
static const unsigned CREATEDEV_FL3D_SHIFT2 = 0x3u;
static const unsigned CREATEDEV_FL3D_MASK2 = 0x18u << 0x3u;

/* D3D10DDIARG_CREATEDEVICE 的 Flags → D3D11DDI_3DPIPELINELEVEL（0 = 10_0、
 * 1 = 10_1、2 = 11_0、3 = 11_1、4～6 = 9_1/9_2/9_3、7/8 = 12_0/12_1）。constexpr：
 * Device.cpp 的 static_assert 要在编译期调它。无关标志位（SINGLE_THREADED 等）
 * 不影响结果。 */
constexpr unsigned
Extract3DPipelineLevel(unsigned flags)
{
   return ((flags & CREATEDEV_FL3D_MASK) >> CREATEDEV_FL3D_SHIFT) |
          ((flags & CREATEDEV_FL3D_MASK2) >> CREATEDEV_FL3D_SHIFT2);
}

/* 等级的日志名（与既有日志 "(FL 10_1)" 一路的写法一致）。超出本驱动认识的
 * 枚举段回 "?"——调用点的行里另带数值，名字丢了不丢信息。 */
inline const char *
Fl3DPipelineLevelName(unsigned level)
{
   switch (level) {
   case 0u: return "10_0";
   case 1u: return "10_1";
   case 2u: return "11_0";
   case 3u: return "11_1";
   case 4u: return "9_1";
   case 5u: return "9_2";
   case 6u: return "9_3";
   case 7u: return "12_0";
   case 8u: return "12_1";
   default: return "?";
   }
}

/* ---- D3D11.1 接口上报 ---------------------- */

/* d3d10umddi.h 的 64 位版本值（高 32 位接口版本 << 32 | build 版本 << 16）写死，
 * 避免单测要 WDK 头（Adapter.cpp 用 static_assert 对齐，做法同 DDI_MISC_*；
 * DxgiFns.cpp 首创）。开关关时报前 6 项，与 10.x 的上报逐项相同。 */
static const unsigned long long DDI_SUPPORTED_D3D10_0 = 0x000a000100040000ull;
static const unsigned long long DDI_SUPPORTED_D3D10_0_X = 0x000a000600000000ull;
static const unsigned long long DDI_SUPPORTED_D3D10_0_7 = 0x000a000900000000ull;
static const unsigned long long DDI_SUPPORTED_D3D10_1 = 0x000a000200010000ull;
static const unsigned long long DDI_SUPPORTED_D3D10_1_X = 0x000a000700000000ull;
static const unsigned long long DDI_SUPPORTED_D3D10_1_7 = 0x000a000a00000000ull;
static const unsigned long long DDI_SUPPORTED_D3D11_1 = 0x000b000f00000000ull;

/* 11.1 之前的 11.x 接口（11.0 = 0x000b000a、11.0_7 = 0x000b000b、11.1 RC =
 * 0x000b000e）：本驱动只实现 11.1 的设备函数表。11.0 表以 pfnRecycleDestroyCommandList
 * 结尾，比 11.1 表少 5 项，其中 16 个槽的函数类型与 11.1 表不同（例如
 * pfnVsSetConstantBuffers 是 PFND3D10DDI_SETCONSTANTBUFFERS）[SDK: um/d3d10umddi.h:
 * 2386-2561、:2812-2995]，按 11.1 表填会越界写、按错的签名调用。不报，也不收：
 * CreateDevice 遇到时写原因返回 E_FAIL。 */
inline bool
DdiInterfaceIsPre11_1(unsigned interface32)
{
   return (interface32 >> 16) == 11u && (interface32 & 0xffffu) < 0x0fu;
}
/* D11-OPT：11.1 之后可追加的五个接口档，按
 * RK_UMD_DDI 的取值报。值同 WDK 头（接口版本 << 32 | 构建号 << 16），
 * Adapter.cpp 用 static_assert 对齐。 */
static const unsigned long long DDI_SUPPORTED_D3DWDDM1_3 = 0x000b001000010000ull;
/* 2.0 的次要版本在本 WDK 头里是 32（0x20，头里"upcoming changes"那一段改写
 * 了最初的 17），构建号 9；值以头文件为准，Adapter.cpp 的 static_assert 核
 * 的就是它。 */
static const unsigned long long DDI_SUPPORTED_D3DWDDM2_0 = 0x000b002000090000ull;
static const unsigned long long DDI_SUPPORTED_D3DWDDM2_1 = 0x000b002200020000ull;
static const unsigned long long DDI_SUPPORTED_D3DWDDM2_2 = 0x000b002300050000ull;
static const unsigned long long DDI_SUPPORTED_D3DWDDM2_6 = 0x000b002700040000ull;

/* 接口版本值的构建号（低 32 位的高 16 位）。 */
inline unsigned
DdiVersionBuild(unsigned long long version)
{
   return (unsigned)((version >> 16) & 0xffffu);
}

/* 运行时把接口版本折算成序号（反汇编，见 ddi-2-x/design.md 的"运行时判据"）：
 * 11.1 为 5，1.3 为 6，2.0 为 7，2.1 为 8，2.2 为 9（构建号小于 5）或 10，
 * 2.6 为 15。本驱动只报到 2.6；表外的值返回 0。 */
inline unsigned
DdiVersionRank(unsigned long long version)
{
   switch ((unsigned)(version >> 32)) {
   case 0x000b000f: return 5;    /* 11.1 */
   case 0x000b0010: return 6;    /* 1.3 */
   case 0x000b0020: return 7;    /* 2.0 */
   case 0x000b0022: return 8;    /* 2.1 */
   case 0x000b0023:              /* 2.2 */
      return DdiVersionBuild(version) < 5 ? 9 : 10;
   case 0x000b0027: return 15;   /* 2.6 */
   default: return 0;
   }
}

/* 类型 152（VPAndRTArrayIndexFromAnyShaderFeedingRasterizer）的运行时询问判据：
 * 接口序号大于 7，或序号为 7（2.0）且构建号不小于 7。本驱动报的 2.0 是构建 9，
 * 2.1 起序号都大于 7，所以 2.0 起的每一档都满足；1.3 及以下运行时不询问这一项。
 * 判据只用于核对（GetCaps 的回答在 Wddm20CapsAnswer），见 vp-rt-index/design.md。 */
inline bool
VpRtIndexFromAnyShaderQueried(unsigned long long version)
{
   const unsigned rank = DdiVersionRank(version);

   return rank > 7 || (rank == 7 && DdiVersionBuild(version) >= 7);
}

/* 类型 155（运行时着色器缓存）的运行时询问判据：接口序号大于 9，或序号为 9
 * （2.2 的早期构建号）且构建号不小于 2。本驱动报的 2.2 是构建 5（序号 10）、
 * 2.6 是序号 15，两档都询问；2.1 及以下运行时不询问这一项。判据与
 * VpRtIndexFromAnyShaderQueried 同源（反汇编，见 ddi-2-x/design.md 的
 * "运行时判据"）。 */
inline bool
RuntimeShaderCacheQueried(unsigned long long version)
{
   const unsigned rank = DdiVersionRank(version);

   return rank > 9 || (rank == 9 && DdiVersionBuild(version) >= 2);
}

/* D11-OPT：设备函数表的接口值，Device.cpp 的表分派
 * 与 static_assert 用。1.3 是 0x000b0010；2.0 起是 0x000b0020（WDK 头
 * "upcoming changes" 那一段给出 2.0 的次要版本 32，与
 * 上面 DDI_SUPPORTED_D3DWDDM2_0 的 0x20 一致）。两者写死，Device.cpp 用真实
 * WDK 宏核对。 */
static const unsigned DDI_INTERFACE_WDDM1_3 = 0x000b0010;
static const unsigned DDI_INTERFACE_WDDM2_0 = 0x000b0020;
/* 2.1 / 2.2 / 2.6 三档的接口值（minor 34 / 35 / 39，[SDK: um/d3d10umddi.h:
 * 7865、:7879、:7915]）；2.0 起的表由 DeviceFuncsWddm.cpp 各档的填表入口处理。 */
static const unsigned DDI_INTERFACE_WDDM2_1 = 0x000b0022;
static const unsigned DDI_INTERFACE_WDDM2_2 = 0x000b0023;
static const unsigned DDI_INTERFACE_WDDM2_6 = 0x000b0027;

/* WDDM 2.0 接口带入的字段，旧实现只承接零平面、关闭保守光栅化，以及落在 3D 上下文上的
 * 刷新与查询。 */
static const unsigned WDDM20_CONSERVATIVE_RASTERIZATION_OFF = 0u;
static const unsigned WDDM20_CONTEXTTYPE_ALL = 0x00000000u;
static const unsigned WDDM20_CONTEXTTYPE_3D = 0x00000001u;
static const unsigned WDDM20_CONTEXTTYPE_COMPUTE = 0x00000002u;
static const unsigned WDDM20_CONTEXTTYPE_COPY = 0x00000004u;
static const unsigned WDDM20_CONTEXTTYPE_VIDEO = 0x00000008u;

inline bool
Wddm20PlaneSliceSupported(unsigned plane_slice)
{
   return plane_slice == 0u;
}

inline bool
Wddm20ConservativeRasterizationSupported(unsigned mode)
{
   return mode == WDDM20_CONSERVATIVE_RASTERIZATION_OFF;
}

/* pfnFlush 与 pfnCreateQuery 的 ContextType（D3DWDDM2_0DDI_CONTEXTTYPE_FLAG，位标志：
 * ALL = 0、3D = 1、COMPUTE = 2、COPY = 4、VIDEO = 8 [SDK: um/d3d10umddi.h]）。
 * 本驱动每台设备只有一个 3D 上下文，计算派发与拷贝都提交到它上面：ALL、3D、COMPUTE、
 * COPY 及它们的组合都落在这个上下文上，仍然处理（Flush(COMPUTE) 冲的正是排着计算派发
 * 的那个上下文）。运行时给 Flush 的是 ALL（开发板实测：dwm 的 Flush 收到
 * ContextType=0）；应用经 CreateQuery 建的查询缺省是 D3D11_CONTEXT_TYPE_ALL
 * [SDK: um/d3d11_3.h]。VIDEO 位要求视频引擎的上下文，本驱动的 D3D11
 * 设备没有；未定义位（0x10 起）不知道含义。这两种调用方拒绝并写原因。 */
inline bool
Wddm20ContextTypeServed(unsigned context_type)
{
   return (context_type & ~(WDDM20_CONTEXTTYPE_3D | WDDM20_CONTEXTTYPE_COMPUTE |
                            WDDM20_CONTEXTTYPE_COPY)) == 0u;
}

/* WDDM 2.1 的同步令牌入口 pfnAcquireResource / pfnReleaseResource（PFND3DWDDM2_1DDI_SYNC_TOKEN
 * [SDK: um/d3d10umddi.h]）。运行时把 ID3D11DeviceContext4::Wait 交成 AcquireResource（资源为空，
 * 开发板实测：令牌 1，UMD 日志 AcquireResourceWddm2_1），呈现批处理也用这一对入口。驱动先交出此前
 * 记下的工作，再经 pfnAcquireResourceCb / pfnReleaseResourceCb（D3DDDICB_SYNCTOKEN：令牌与之后要
 * 往里提交的上下文 [SDK: um/d3dumddi.h]）把令牌和上下文交给运行时：取用时运行时在这些上下文上排
 * GPU 等待，放开时在它们已交的工作之后发信号。不调回调时等待根本没有排进去，Wait 之后的工作仍然
 * 执行。本驱动每台设备只有一个渲染上下文，交的就是它。
 * 返回怎么处理这一次：交给运行时，或交不了的原因（只写日志，入口仍然返回）。 */
static const unsigned SYNC_TOKEN_TO_RUNTIME = 0u;
static const unsigned SYNC_TOKEN_DEVICE_LOST = 1u;
static const unsigned SYNC_TOKEN_NO_CALLBACK = 2u;
static const unsigned SYNC_TOKEN_NO_CONTEXT = 3u;

inline unsigned
SyncTokenPlan(bool device_lost, bool have_callback, bool have_context)
{
   if (device_lost)
      return SYNC_TOKEN_DEVICE_LOST;
   if (!have_callback)
      return SYNC_TOKEN_NO_CALLBACK;
   if (!have_context)
      return SYNC_TOKEN_NO_CONTEXT;
   return SYNC_TOKEN_TO_RUNTIME;
}

/* SyncTokenPlan 不是 SYNC_TOKEN_TO_RUNTIME 时写进日志的原因 */
inline const char *
SyncTokenSkipReason(unsigned plan)
{
   switch (plan) {
   case SYNC_TOKEN_DEVICE_LOST:
      return "the device is lost, nothing more is submitted";
   case SYNC_TOKEN_NO_CALLBACK:
      return "the runtime gave no pfnAcquireResourceCb / pfnReleaseResourceCb in the device callbacks";
   case SYNC_TOKEN_NO_CONTEXT:
      return "the device has no runtime context (software screen or a failed context reinit)";
   default:
      return "none";
   }
}

/* 拒绝时写进日志的原因 */
inline const char *
Wddm20ContextTypeRejectReason(unsigned context_type)
{
   if (context_type & WDDM20_CONTEXTTYPE_VIDEO)
      return "the VIDEO context type needs a video engine context, the device has only "
             "its 3D context";
   return "undefined ContextType bits (only ALL, 3D, COMPUTE, COPY and VIDEO are defined)";
}

/* d3d10umddi.h 的 D3D10DDIRESOURCE_TYPE 枚举值；DeviceFuncsWddm.cpp 用
 * static_assert 与真实 WDK 枚举逐项核对。该枚举没有 0 成员，最后一项是 6；
 * 0 覆盖零初始化的未指定输入，7 覆盖紧随枚举范围的未分配输入。 */
static const unsigned WDDM20_RESOURCE_DIMENSION_UNSPECIFIED = 0u;
static const unsigned WDDM20_RESOURCE_DIMENSION_BUFFER = 1u;
static const unsigned WDDM20_RESOURCE_DIMENSION_TEXTURE1D = 2u;
static const unsigned WDDM20_RESOURCE_DIMENSION_TEXTURE2D = 3u;
static const unsigned WDDM20_RESOURCE_DIMENSION_TEXTURE3D = 4u;
static const unsigned WDDM20_RESOURCE_DIMENSION_TEXTURECUBE = 5u;
static const unsigned WDDM20_RESOURCE_DIMENSION_BUFFEREX = 6u;
static const unsigned WDDM20_RESOURCE_DIMENSION_OUT_OF_RANGE = 7u;

inline bool
Wddm20ShaderResourceDimensionSupported(unsigned dimension)
{
   switch (dimension) {
   case WDDM20_RESOURCE_DIMENSION_BUFFER:
   case WDDM20_RESOURCE_DIMENSION_TEXTURE1D:
   case WDDM20_RESOURCE_DIMENSION_TEXTURE2D:
   case WDDM20_RESOURCE_DIMENSION_TEXTURE3D:
   case WDDM20_RESOURCE_DIMENSION_TEXTURECUBE:
   case WDDM20_RESOURCE_DIMENSION_BUFFEREX:
      return true;
   default:
      return false;
   }
}

inline bool
Wddm20RenderTargetDimensionSupported(unsigned dimension)
{
   switch (dimension) {
   case WDDM20_RESOURCE_DIMENSION_BUFFER:
   case WDDM20_RESOURCE_DIMENSION_TEXTURE1D:
   case WDDM20_RESOURCE_DIMENSION_TEXTURE2D:
   case WDDM20_RESOURCE_DIMENSION_TEXTURE3D:
   case WDDM20_RESOURCE_DIMENSION_TEXTURECUBE:
      return true;
   default:
      return false;
   }
}

inline bool
Wddm20UnorderedAccessDimensionSupported(unsigned dimension)
{
   switch (dimension) {
   case WDDM20_RESOURCE_DIMENSION_BUFFER:
   case WDDM20_RESOURCE_DIMENSION_TEXTURE1D:
   case WDDM20_RESOURCE_DIMENSION_TEXTURE2D:
   case WDDM20_RESOURCE_DIMENSION_TEXTURE3D:
      return true;
   default:
      return false;
   }
}

/* D11-OPT：接口档上限（RK_UMD_DDI 的六个取值）。枚举次序就是版本
 * 高低次序，SupportedDDIVersions 用 > / >= 比较来决定追加到哪一档。 */
enum DdiLimit {
   DDI_LIMIT_111 = 0,   /* 起点：只报 10.x 与 11.1 */
   DDI_LIMIT_13,        /* WDDM 1.3 */
   DDI_LIMIT_20,        /* WDDM 2.0 */
   DDI_LIMIT_21,        /* WDDM 2.1 */
   DDI_LIMIT_22,        /* WDDM 2.2 */
   DDI_LIMIT_26,        /* WDDM 2.6 */
};

/* 环境变量 RK_UMD_DDI 的原文 → 接口档上限。六个字面量
 * 逐字符比较：不认前后空格、多余字符与其它写法。没设（NULL）回缺省 26；
 * 其它取值（含空串）也回缺省 26，*invalid 置真，调用点据此限频写一行原因。
 * 第三个出参这个名字说明它只表示"设了一个不认得的值"，不表示解析失败。
 * 关闭文件与最终取值的判定在下面的 EvaluateDdiLimit。 */
inline DdiLimit
DdiLimitFromEnv(const char *v, bool *invalid)
{
   *invalid = false;
   if (v == NULL)
      return DDI_LIMIT_26;
   if (v[0] == '1' && v[1] == '1' && v[2] == '1' && v[3] == '\0')
      return DDI_LIMIT_111;
   if (v[0] == '1' && v[1] == '3' && v[2] == '\0')
      return DDI_LIMIT_13;
   if (v[0] == '2' && v[1] == '0' && v[2] == '\0')
      return DDI_LIMIT_20;
   if (v[0] == '2' && v[1] == '1' && v[2] == '\0')
      return DDI_LIMIT_21;
   if (v[0] == '2' && v[1] == '2' && v[2] == '\0')
      return DDI_LIMIT_22;
   if (v[0] == '2' && v[1] == '6' && v[2] == '\0')
      return DDI_LIMIT_26;
   *invalid = true;
   return DDI_LIMIT_26;
}

/* 接口档的判定结果：上限与起作用的那一处（日志写它）。 */
enum DdiSwitchSource {
   DDI_SWITCH_DEFAULT = 0,      /* 没设、适配器键与两处关闭文件都不在：缺省 26 */
   DDI_SWITCH_ENV,              /* 环境变量选了一档（111 也是） */
   DDI_SWITCH_OFF_ADAPTER_KEY,  /* 适配器键 RK_UMD_DDI111=1 */
   DDI_SWITCH_OFF_FIXED_FILE,   /* 旧版本：C:\rock5t\rk_umd_ddi111.txt */
   DDI_SWITCH_OFF_DLL_FILE,     /* DLL 同目录的 rk_umd_ddi111.txt */
   DDI_SWITCH_INVALID_ENV,      /* 环境变量不认得：按不设处理，落到文件或缺省 */
};

/* 接口档的判定（纯逻辑，进单测；系统侧取输入在 X3Smoke.cpp）。
 * env_value = RK_UMD_DDI 原文（没设给 NULL）；adapter_key = 适配器键
 * RK_UMD_DDI111 恰为 1；fixed_off / dll_off = 两处关闭文件存在且不是目录
 * （SwitchAttrsEnabled 的结果）。次序同 D3D11.1 接口的关闭开关：环境变量 →
 * 适配器键 → 旧固定路径 → DLL 同目录，前面的赢；环境变量不认得时按不设处理
 * （*invalid 置真），继续看适配器键与两处文件，都没有时取缺省 26。 */
inline DdiLimit
EvaluateDdiLimit(const char *env_value, bool fixed_off, bool dll_off,
                 bool *invalid, DdiSwitchSource *source,
                 bool adapter_key = false)
{
   bool bad = false;
   const DdiLimit env_limit = DdiLimitFromEnv(env_value, &bad);

   *invalid = bad;
   if (env_value != NULL && !bad) {
      *source = DDI_SWITCH_ENV;
      return env_limit;
   }
   if (adapter_key) {
      *source = DDI_SWITCH_OFF_ADAPTER_KEY;
      return DDI_LIMIT_111;
   }
   if (fixed_off) {
      *source = DDI_SWITCH_OFF_FIXED_FILE;
      return DDI_LIMIT_111;
   }
   if (dll_off) {
      *source = DDI_SWITCH_OFF_DLL_FILE;
      return DDI_LIMIT_111;
   }
   *source = bad ? DDI_SWITCH_INVALID_ENV : DDI_SWITCH_DEFAULT;
   return DDI_LIMIT_26;
}

/* 接口档的日志名（环境变量里的写法），用于开关行的文本。 */
inline const char *
DdiLimitName(DdiLimit limit)
{
   switch (limit) {
   case DDI_LIMIT_111: return "111";
   case DDI_LIMIT_13: return "13";
   case DDI_LIMIT_20: return "20";
   case DDI_LIMIT_21: return "21";
   case DDI_LIMIT_22: return "22";
   case DDI_LIMIT_26: return "26";
   default: return "?";
   }
}

/* 某一档上限报出的最高接口版本（SupportedDDIVersions 的最后一项）。运行时的
 * 询问判据（RuntimeShaderCacheQueried 等）按这个版本算：GetCaps 在适配器上
 * 回答，拿不到设备的接口值，用适配器报的最高档。 */
inline unsigned long long
DdiLimitVersion(DdiLimit limit)
{
   switch (limit) {
   case DDI_LIMIT_111: return DDI_SUPPORTED_D3D11_1;
   case DDI_LIMIT_13: return DDI_SUPPORTED_D3DWDDM1_3;
   case DDI_LIMIT_20: return DDI_SUPPORTED_D3DWDDM2_0;
   case DDI_LIMIT_21: return DDI_SUPPORTED_D3DWDDM2_1;
   case DDI_LIMIT_22: return DDI_SUPPORTED_D3DWDDM2_2;
   case DDI_LIMIT_26: return DDI_SUPPORTED_D3DWDDM2_6;
   default: return DDI_SUPPORTED_D3D11_1;
   }
}

/* GetSupportedVersions 报哪些接口版本。fl101 = 回退开关没开（报 10.1 的三项），
 * d3d11 = RK_UMD_D3D11 开着（在 10.1 之后追加 D3D11.1 一项，运行时按报的最高项
 * 走 11.1 接口；11.0 的两个接口不报，见 DdiInterfaceIsPre11_1）。fl101 = false
 * （回退到 10.0）时 d3d11 不追加。limit = 接口档开关的取值（文件
 * 头第二十一节，缺省 26）：只在 11.1 之后按档追加 1.3、2.0、2.1、2.2、2.6，低档
 * 各项仍全部列出；111（关闭开关命中）不追加，列表是 7 项。out 容量至少 12 项，
 * 返回条数。 */
inline unsigned
SupportedDDIVersions(bool fl101, bool d3d11, DdiLimit limit,
                     unsigned long long *out)
{
   unsigned n = 0;

   out[n++] = DDI_SUPPORTED_D3D10_0;
   out[n++] = DDI_SUPPORTED_D3D10_0_X;
   out[n++] = DDI_SUPPORTED_D3D10_0_7;
   if (fl101) {
      out[n++] = DDI_SUPPORTED_D3D10_1;
      out[n++] = DDI_SUPPORTED_D3D10_1_X;
      out[n++] = DDI_SUPPORTED_D3D10_1_7;
      if (d3d11) {
         out[n++] = DDI_SUPPORTED_D3D11_1;
         if (limit >= DDI_LIMIT_13)
            out[n++] = DDI_SUPPORTED_D3DWDDM1_3;
         if (limit >= DDI_LIMIT_20)
            out[n++] = DDI_SUPPORTED_D3DWDDM2_0;
         if (limit >= DDI_LIMIT_21)
            out[n++] = DDI_SUPPORTED_D3DWDDM2_1;
         if (limit >= DDI_LIMIT_22)
            out[n++] = DDI_SUPPORTED_D3DWDDM2_2;
         if (limit >= DDI_LIMIT_26)
            out[n++] = DDI_SUPPORTED_D3DWDDM2_6;
      }
   }
   return n;
}

/* D3D10_2DDICAPS_TYPE 的枚举值写死（单测不要 WDK 头；Adapter.cpp 用
 * static_assert 对齐）。130（3DPIPELINESUPPORT）不在这张表里：它走上面的
 * PipelineSupportCaps，值按第二十八节的最终最高档报（回退开关、两个关闭开关
 * 与预核结论都影响它；测试开关只免预核）。 */
static const unsigned CAPS_TYPE_THREADING = 128;            /* D3D11DDICAPS_THREADING */
static const unsigned CAPS_TYPE_SHADER = 129;               /* D3D11DDICAPS_SHADER */
static const unsigned CAPS_TYPE_D3D11_OPTIONS = 131;        /* D3D11_1DDICAPS_D3D11_OPTIONS */
static const unsigned CAPS_TYPE_ARCHITECTURE_INFO = 132;    /* D3D11_1DDICAPS_ARCHITECTURE_INFO */
static const unsigned CAPS_TYPE_SHADER_MIN_PRECISION = 134; /* D3D11_1DDICAPS_SHADER_MIN_PRECISION_SUPPORT */
static const unsigned CAPS_TYPE_D3D11_OPTIONS1 = 136;       /* D3DWDDM1_3DDICAPS_D3D11_OPTIONS1 */
static const unsigned CAPS_TYPE_MARKER = 137;               /* D3DWDDM1_3DDICAPS_MARKER */
static const unsigned CAPS_TYPE_D3D11_OPTIONS2 = 143;       /* D3DWDDM2_0DDICAPS_D3D11_OPTIONS2 */
static const unsigned CAPS_TYPE_MEMORY_ARCHITECTURE = 145;  /* D3DWDDM2_0DDICAPS_MEMORY_ARCHITECTURE */
static const unsigned CAPS_TYPE_TEXTURE_LAYOUT_SETS = 146;  /* D3DWDDM2_0DDICAPS_TEXTURE_LAYOUT_SETS */
static const unsigned CAPS_TYPE_TEXTURE_LAYOUT_OLD = 147;   /* D3DWDDM2_0DDICAPS_TEXTURE_LAYOUT */
static const unsigned CAPS_TYPE_TEXTURE_LAYOUT = 149;       /* D3DWDDM2_0DDICAPS_TEXTURE_LAYOUT */
static const unsigned CAPS_TYPE_SWIZZLE_PATTERN = 150;      /* D3DWDDM2_0DDICAPS_SWIZZLE_PATTERN */
static const unsigned CAPS_TYPE_WDDM20_RESERVED = 151;      /* 当前 WDK 未定义枚举名 */
static const unsigned CAPS_TYPE_D3D11_OPTIONS3 = 152;       /* D3DWDDM2_0DDICAPS_D3D11_OPTIONS3 */
static const unsigned CAPS_TYPE_GPUVA_CAPS = 153;           /* D3DWDDM2_0DDICAPS_GPUVA_CAPS */
/* 2.1 / 2.2 一档的能力类型 [SDK: um/d3d10umddi.h]：154 是 2.0 的
 * 纹理布局逐布局查询（2.2 起被 156 顶替），155/156/157 是 2.2 的着色器缓存、
 * 纹理布局与 swizzle 逐模式查询。 */
static const unsigned CAPS_TYPE_TEXTURE_LAYOUT1 = 154;      /* D3DWDDM2_0DDICAPS_TEXTURE_LAYOUT1 */
static const unsigned CAPS_TYPE_SHADERCACHE = 155;          /* D3DWDDM2_2DDICAPS_SHADERCACHE */
static const unsigned CAPS_TYPE_TEXTURE_LAYOUT_2_2 = 156;   /* D3DWDDM2_2DDICAPS_TEXTURE_LAYOUT */
static const unsigned CAPS_TYPE_SWIZZLE_PATTERN_2_2 = 157;  /* D3DWDDM2_2DDICAPS_SWIZZLE_PATTERN */
static const unsigned WDDM20_GPUVA_BITS_PER_RESOURCE = 40;
/* 类型 145 的回答：内存统一、缓存不一致。GPU 与 CPU 共用同一份物理内存，
 * 但 GPU 的写要经缓存维护才对 CPU 可见，所以 CacheCoherent 为 FALSE。依据：
 * rk3588gpu-win/docs/external/mali-g610/paging.md 的"缓存一致性"；D3D12 一侧同样回答
 * UMA=TRUE、CacheCoherent=FALSE（rk3588gpu-win/docs/d3d12/loading/caps/reference.md）。 */
static const unsigned WDDM20_MEMORY_UMA = 1;
static const unsigned WDDM20_MEMORY_CACHE_COHERENT = 0;
/* 类型 152 支持时的取值：VPAndRTArrayIndexFromAnyShaderFeedingRasterizer = TRUE。
 * 顶点、域、几何任一阶段写 SV_ViewportArrayIndex / SV_RenderTargetArrayIndex 都可用：
 * 顶点与域两条路在 panfrost 侧已接上（pan_screen.c 报 vs_layer_viewport /
 * tes_layer_viewport，pan_gs.c 的内部直通几何着色器补搬这两个输出），类型 152
 * 只在 2.0 起的接口档回答，运行时判据见上面的 VpRtIndexFromAnyShaderQueried。
 * 支持与否由调用方按屏能力的同一条件给出（Wddm20CapsAnswer 的
 * vp_rt_index_from_any_shader）。 */
static const unsigned WDDM20_VP_RT_INDEX_FROM_ANY_SHADER = 1;
/* 2.2 的着色器缓存（类型 155）的回答：请求运行时着色器缓存。会话入口已接上
 * （ShaderCache.cpp），运行时会创建缓存会话；运行时只在 2.2 起询问这一项
 * （RuntimeShaderCacheQueried），更低的接口档不回答。 */
static const unsigned WDDM22_RUNTIME_SHADER_CACHE = 1;

/* D3D11.1 能力应答最多写几个 32 位字（这几类结构都是 UINT/BOOL 的平坦小结构，
 * 最大的 D3D11_1DDI_D3D11_OPTIONS_DATA 与 ..._MIN_PRECISION_SUPPORT_DATA 两个） */
static const unsigned D3D11_CAPS_MAX_WORDS = 2;

/* GetCaps 的拷贝条件：DataSize 放得下应答的 word_count 个 32 位字。类型 136、
 * 137 的结构是 4 字节，DataSize 为 0～3 时不写，调用点保持 memset 的 0；这是
 * "DataSize 比结构小"的唯一处理（单测第 43 节核边界）。 */
inline bool
CapsAnswerFitsDataSize(unsigned data_size, unsigned word_count)
{
   return data_size >= word_count * sizeof(unsigned);
}

/* D3D11DDICAPS_SHADER 的计算位 [SDK: um/d3d10umddi.h]。D11：FL 11_0
 * 的设备必须有计算支持，运行时在核 11_0 档时读 129 类、这一位不在就不建设备
 *（PC 实测：129 全 0 时 caps 130 报了 11_0 位，运行时问完 128/129 就关适配器，
 * D3D11CreateDevice 返回 0x887a0020；报这一位后 11_0 设备建成。参照
 * ref/virtio-win-mesa 的 GetCaps 同位接法，MIT）。名字里的 "IN_SHADER_4_X" 是
 * 10_x 带计算那档的旧语义，运行时对 11_0 档也拿它当计算在场的判据。 */
static const unsigned CAPS_SHADER_COMPUTE_4X = 0x2u;

/* D3D11DDICAPS_SHADER 的模板参考值位 [SDK: um/d3d10umddi.h]：像素着色器
 * 可以写 SV_StencilRef（D3D11.1）。运行时的 PSSpecifiedStencilRefSupported 在
 * 等级不低于 11_1、接口不低于 2.0 时读这一位；11_x 一档报它，10_1 档不报。 */
static const unsigned CAPS_SHADER_SPECIFIED_STENCIL_REF = 0x10u;

/* D3D11DDICAPS_SHADER 的附加格式有类型读位 [SDK: um/d3d10umddi.h]：15 个
 * 成组格式与可选格式的有类型读可用。运行时的 TypedUAVLoadAdditionalFormats 在
 * 等级不低于 11_0、接口不低于 2.0 时读这一位；11_x 一档报它，10_1 档不报。
 * 格式集合见 UavFormatCaps.h 的 TypedUavLoadFormat。 */
static const unsigned CAPS_SHADER_TYPED_UAV_LOAD_ADDITIONAL_FORMATS = 0x20u;

/* D3DWDDM1_3DDI_TILED_RESOURCES_SUPPORT_FLAG 的 Tier 1 位
 * [SDK: um/d3d10umddi.h]。类型 136 的
 * `TiledResourcesSupportFlags` 在平铺档上报这一位；Tier 2 位（0x2）不报，
 * 硬件做不到（rk3588gpu-win/docs/d3d11/fl11-1/reporting-11-1/README.md）。 */
static const unsigned CAPS_TILED_RESOURCES_TIER_1 = 0x00000001u;

/* 开关打开时这几类能力怎么答。开关关着（d3d11 = false）或类型
 * 不在表内 → 返回 false，调用方照现有做法留全 0（GetCaps 进来先 memset）。
 *   128 线程：开关开时报自由线程与命令列表构建版本 2（0x5），关时报 0——关时
 *      运行时不调命令列表与延迟上下文入口，由它自己串行化并模拟命令列表
 *   129 着色器：最终最高档仍在 10_x 时全 0（双精度不报，Mali 没有 FP64；
 *      10_x 档不暴露计算）；最终最高档到 11_0 或 11_1 时另报 COMPUTE 位——
 *      运行时拿它核 11_x 档的计算支持，不报就不认 11_x 设备（文件头第二十
 *      节）。参数 fl11_caps 由调用点传入"最终最高档 >= 11_0"。双精度照旧不报。
 *      同一档还报模板参考值位：11_x 的像素着色器可以写 SV_StencilRef；以及
 *      附加格式的有类型读位：15 个成组格式与可选格式的有类型读可用
 *     （D11-OPT-TUAV）
 *   131 11.1 选项：逻辑运算（OutputMergerLogicOp）与调试二进制都报支持；
 *      对应的入口（混合状态逻辑运算、AssignDebugBinary）已实现。
 *      DDI 结构 D3D11_1DDI_D3D11_OPTIONS_DATA 只有这两项；应用看到的
 *      D3D11_FEATURE_DATA_D3D11_OPTIONS 其余字段（ClearView、常量缓冲偏移、
 *      MultisampleRTVWithForcedSampleCountOne 等）由运行时按接口版本与功能
 *      等级自己填，驱动改不了（见文件头第十一节）
 *   132 架构信息：TileBasedDeferredRenderer = TRUE（Mali 是分块渲染器）
 *   134 最低精度：像素与其余阶段都报 16 位最低精度（Mali 有 FP16）
 *      132、134、137 三类的取值与 D3D9 一侧同一来源（ArchCaps.h）
 *   136 WDDM 1.3 的 D3D11 选项：平铺档上报 Tier 1
 *      （`D3DWDDM1_3DDI_TILED_RESOURCES_TIER_1_SUPPORTED`，文件头第二十三节）。
 *      "平铺档"是最终最高档不低于 11_0（参数 fl11_caps，调用点对 129 与 136
 *      用同一个判定）且不是软件屏（`RK_D3D10_SW=1`）；运行时也只在等级不低于
 *      11_0 时询问类型 136。报
 *      Tier 1 之后 D3D11_FEATURE_DATA_D3D11_OPTIONS1 的 TiledResourcesTier 为 1、
 *      ClearViewAlsoSupportsDepthOnlyFormats 为 1（回答 & 1），MinMaxFiltering
 *      仍为 0（回答 & 6 为 0，Tier 2 才报）
 *   137 WDDM 1.3 的标记：回答 MARKER_TYPE_NONE，即不支持时间戳标记 */
inline bool
D3D11CapsAnswer(unsigned caps_type, bool d3d11, bool fl11_caps,
                unsigned *words, unsigned *count,
                bool software_screen = false)
{
   *count = 0;
   if (!d3d11)
      return false;
   switch (caps_type) {
   case CAPS_TYPE_THREADING:
      /* 自由线程与命令列表构建版本 2：开关开时报 0x5，关时报 0。取能力时还没有
       * 设备，开关由 d3d10umd_threading_enabled（ThreadPolicy.h 的接口，实现在
       * Device.cpp）读；建设备时装不装加锁转发所用的
       * d3d10umd_lock::ThreadingEnabled 与它取自同一份开关描述，两处取值一致。 */
      words[0] = d3d10umd_thread::ThreadingCaps(
         d3d10umd_threading_enabled("D3D11DDICAPS_THREADING"), false);
      *count = 1;
      return true;
   case CAPS_TYPE_SHADER:
      words[0] = fl11_caps ? (CAPS_SHADER_COMPUTE_4X |
                              CAPS_SHADER_SPECIFIED_STENCIL_REF |
                              CAPS_SHADER_TYPED_UAV_LOAD_ADDITIONAL_FORMATS) : 0u;
      *count = 1;
      return true;
   case CAPS_TYPE_D3D11_OPTIONS:
      words[0] = 1;   /* OutputMergerLogicOp = TRUE */
      words[1] = 1;   /* AssignDebugBinarySupport = TRUE */
      *count = 2;
      return true;
   case CAPS_TYPE_ARCHITECTURE_INFO:
      words[0] = d3d10umd_arch::TILE_BASED_DEFERRED_RENDERER;
      *count = 1;
      return true;
   case CAPS_TYPE_SHADER_MIN_PRECISION:
      words[0] = d3d10umd_arch::SHADER_MIN_PRECISION;   /* PixelShaderMinPrecision */
      words[1] = d3d10umd_arch::SHADER_MIN_PRECISION;   /* AllOtherStagesMinPrecision */
      *count = 2;
      return true;
   case CAPS_TYPE_D3D11_OPTIONS1:
      /* 平铺资源 Tier 1：只在最终最高档不低于 11_0（fl11_caps，与 129 同一
       * 判定）且不是软件屏时报。运行时只在等级不低于 11_0 时询问类型 136，报
       * Tier 1 之后 ClearViewAlsoSupportsDepthOnlyFormats 由回答的 & 1 置 1。 */
      words[0] = (fl11_caps && !software_screen) ? CAPS_TILED_RESOURCES_TIER_1 : 0u;
      *count = 1;
      return true;
   case CAPS_TYPE_MARKER:
      words[0] = d3d10umd_arch::MARKER_TYPE;   /* NONE：不支持时间戳标记 */
      *count = 1;
      return true;
   default:
      return false;
   }
}

/* WDDM 2.0 的新能力只给四项非零值：类型 153 的 GPU 虚拟地址上限（40 位）、
 * 类型 145 的内存架构（UMA=TRUE、CacheCoherent=FALSE）、类型 155 的运行时
 * 着色器缓存请求（运行时询问时返回 TRUE）与类型 152 的任意阶段写视口号与层号
 * （屏能力支持时返回 TRUE）。
 * GetCaps 先清零整个 DataSize；这里仅返回可安全拷入的 DWORD 数，未覆盖部分继续为 0。
 * WDDM 2.1 / 2.2 的其余三类（154、156、157）全 0：本驱动没有设备相关布局、
 * 不支持标准 64 KiB 交错。全 0 的结构不写也能保持 0（调用点已按 DataSize
 * 清零），因此 DataSize 比结构小时没有越界写的路径；类型 156 必须回答成功
 * （回错时运行时把建设备判成失败 0x887a0020）。
 * vp_rt_index_from_any_shader：屏能力里顶点、域阶段能否写视口号与层号且有多个
 * 视口。panfrost 在 v10 且几何着色器模拟开着时报 vs_layer_viewport、
 * tes_layer_viewport 与 16 个视口，RK_GS=0 时全不报；GetCaps 时还没有屏，
 * 调用方按同一个开关推出（Adapter.cpp）。 */
static const unsigned WDDM20_CAPS_MAX_WORDS = 2;

inline bool
Wddm20CapsAnswer(unsigned caps_type, unsigned data_size,
                 bool runtime_shader_cache, bool vp_rt_index_from_any_shader,
                 unsigned *words, unsigned *count)
{
   *count = 0;
   switch (caps_type) {
   case CAPS_TYPE_D3D11_OPTIONS2:
   case CAPS_TYPE_TEXTURE_LAYOUT_SETS:
   case CAPS_TYPE_TEXTURE_LAYOUT_OLD:
   case CAPS_TYPE_TEXTURE_LAYOUT:
   case CAPS_TYPE_SWIZZLE_PATTERN:
   case CAPS_TYPE_WDDM20_RESERVED:
      words[0] = 0;
      words[1] = 0;
      *count = data_size / (unsigned)sizeof(unsigned);
      if (*count > WDDM20_CAPS_MAX_WORDS)
         *count = WDDM20_CAPS_MAX_WORDS;
      return true;
   case CAPS_TYPE_D3D11_OPTIONS3:
      /* 只有一个 BOOL：VPAndRTArrayIndexFromAnyShaderFeedingRasterizer。屏能力
       * 不支持时返回 FALSE，运行时只允许几何阶段写这两个下标。 */
      words[0] = data_size >= sizeof(unsigned) && vp_rt_index_from_any_shader
                    ? WDDM20_VP_RT_INDEX_FROM_ANY_SHADER : 0u;
      words[1] = 0;
      *count = data_size / (unsigned)sizeof(unsigned);
      if (*count > WDDM20_CAPS_MAX_WORDS)
         *count = WDDM20_CAPS_MAX_WORDS;
      return true;
   case CAPS_TYPE_SHADERCACHE:
      /* 只有一个 BOOL：RequestRuntimeShaderCache。运行时只在 2.2 起询问
       * （RuntimeShaderCacheQueried）；不询问时返回 0，不请求缓存。 */
      words[0] = data_size >= sizeof(unsigned) && runtime_shader_cache
                    ? WDDM22_RUNTIME_SHADER_CACHE : 0u;
      words[1] = 0;
      *count = data_size / (unsigned)sizeof(unsigned);
      if (*count > WDDM20_CAPS_MAX_WORDS)
         *count = WDDM20_CAPS_MAX_WORDS;
      return true;
   case CAPS_TYPE_TEXTURE_LAYOUT1:
   case CAPS_TYPE_TEXTURE_LAYOUT_2_2:
   case CAPS_TYPE_SWIZZLE_PATTERN_2_2:
      /* 布局与 swizzle 查询全 0。 */
      words[0] = 0;
      words[1] = 0;
      *count = data_size / (unsigned)sizeof(unsigned);
      if (*count > WDDM20_CAPS_MAX_WORDS)
         *count = WDDM20_CAPS_MAX_WORDS;
      return true;
   case CAPS_TYPE_GPUVA_CAPS:
      words[0] = data_size >= sizeof(unsigned)
                    ? WDDM20_GPUVA_BITS_PER_RESOURCE : 0u;
      words[1] = 0;
      *count = data_size >= sizeof(unsigned) ? 1u : 0u;
      return true;
   case CAPS_TYPE_MEMORY_ARCHITECTURE:
      /* {BOOL UMA; BOOL CacheCoherent;}：两个 32 位字，DataSize 只放得下一个时
       * 只写 UMA（调用方按 *count 拷）。放不下一个时不写。 */
      words[0] = data_size >= sizeof(unsigned) ? WDDM20_MEMORY_UMA : 0u;
      words[1] = WDDM20_MEMORY_CACHE_COHERENT;
      *count = data_size / (unsigned)sizeof(unsigned);
      if (*count > WDDM20_CAPS_MAX_WORDS)
         *count = WDDM20_CAPS_MAX_WORDS;
      return true;
   default:
      return false;
   }
}

/* ---- 运行时着色器缓存会话（D11-OPT，文件头第二十七节） ------------- */

/* 会话切换的回调：AddRef 延长运行时缓存的寿命，Release 放开。参数 rt_session
 * 是 D3DWDDM2_2DDI_HRTCACHESESSION.handle；context 由调用方给（设备指针），
 * 回调为空表示运行时的这一版构建号没有这两项，只改记录、不调用。 */
struct ShaderCacheCallbacks {
   void (*addref)(void *context, void *rt_session);
   void (*release)(void *context, void *rt_session);
   void *context;
};

/* 设备上的当前会话。current 是运行时的会话句柄，NULL = 没有当前会话。 */
struct ShaderCacheState {
   void *current;
};

/* 把当前会话换成 rt_session（NULL = 清空）。换掉的旧会话先 Release，新的再
 * AddRef；同一个会话重复设置不再加引用（否则每次设置都加一次、换掉时只放一次，
 * 引用会泄漏）。回调为空时只改记录。 */
inline void
ShaderCacheSetCurrent(ShaderCacheState *state, void *rt_session,
                      const ShaderCacheCallbacks *callbacks)
{
   if (state->current == rt_session)
      return;
   if (state->current != NULL && callbacks->release != NULL)
      callbacks->release(callbacks->context, state->current);
   state->current = rt_session;
   if (rt_session != NULL && callbacks->addref != NULL)
      callbacks->addref(callbacks->context, rt_session);
}

/* 销毁会话时调用：它正是当前会话才 Release 并清空（已经被换掉的会话在换掉时
 * 就放过了，这里不再放）。 */
inline void
ShaderCacheForgetSession(ShaderCacheState *state, void *rt_session,
                         const ShaderCacheCallbacks *callbacks)
{
   if (rt_session == NULL || state->current != rt_session)
      return;
   if (callbacks->release != NULL)
      callbacks->release(callbacks->context, state->current);
   state->current = NULL;
}

/* 环境变量的值恰好 "1"（0、空串、yes、"1 "、" 1"、"10"、没设都不算）。
 * RK_UMD_D3D11=1 只是旧的打开写法（等同缺省）。
 * v 是从进程环境块读到的原文（没设时给 NULL）。 */
inline bool
EnvFlagIsOne(const char *v)
{
   return v != NULL && v[0] == '1' && v[1] == '\0';
}

/* 环境变量的值恰好 "0" 才算关（与 EnvFlagIsOne 同样严格：空串、"00"、"0 "、
 * no 都不算，按缺省开）。关闭开关只认这一个值，避免写错的值把接口悄悄关掉。 */
inline bool
EnvFlagIsZero(const char *v)
{
   return v != NULL && v[0] == '0' && v[1] == '\0';
}

/* ---- 屏种类 -------------------------------------------------------------------
 * 建屏（targets/d3d10umd/d3d10_gdi.c）、预核与 GetCaps 的类型 136 都按这一个判定：
 *   环境变量 RK_D3D10_SW 恰好为 "1"            软件屏（llvmpipe / softpipe）；
 *   同时 RK_D3D10_FAKE_SCREEN 恰好为 "pan10"   仍建软件屏，但能力与格式问答按
 *                                               panfrost v10 回答（电脑上的测试钩子）；
 *   其余                                        硬件屏（panfrost）。
 * 建设备之后判"是不是 panfrost 屏"一律看 Device::screen_cookie，判仿真看
 * Device::screen_kind，不再读环境变量。 */
enum ScreenKind {
   SCREEN_KIND_HARDWARE = 0,
   SCREEN_KIND_SOFTWARE = 1,
   SCREEN_KIND_PAN10_EMULATION = 2,
};

/* sw_env / fake_env = 两个环境变量的原文（没设、空串或超长给 NULL） */
inline ScreenKind
ScreenKindFor(const char *sw_env, const char *fake_env)
{
   if (!EnvFlagIsOne(sw_env))
      return SCREEN_KIND_HARDWARE;
   if (fake_env != NULL && fake_env[0] == 'p' && fake_env[1] == 'a' && fake_env[2] == 'n' &&
       fake_env[3] == '1' && fake_env[4] == '0' && fake_env[5] == '\0')
      return SCREEN_KIND_PAN10_EMULATION;
   return SCREEN_KIND_SOFTWARE;
}

/* 能力应答（预核、类型 136）按硬件回答：硬件屏与 pan10 仿真 */
inline bool
ScreenKindAnswersAsHardware(ScreenKind kind)
{
   return kind != SCREEN_KIND_SOFTWARE;
}

/* 类型 152（D3D11_OPTIONS3）的 VPAndRTArrayIndexFromAnyShaderFeedingRasterizer：
 * 几何着色器模拟开着（rk_gs，panfrost 才报 vs_layer_viewport、tes_layer_viewport
 * 与 16 个视口），且屏按硬件回答（同类型 136 的软件屏判定）。软件屏返回 FALSE。 */
inline bool
VpRtIndexFromAnyShaderSupported(bool rk_gs, ScreenKind kind)
{
   return rk_gs && ScreenKindAnswersAsHardware(kind);
}

/* ---- 功能等级测试开关 RK_UMD_FL11（D11 工作流，文件头第二十节） ---------- */

/* FL11 测试开关的判定（纯逻辑，进单测；系统侧取输入在 X3Smoke.cpp）。
 * 三道前置按次序：
 *   fl100 = 回退到 10.0（四处回退开关或进程内退路）——最优先，它开着时上报与
 *           能力整段回到 10.0，FL11 不能单独把 11_0 报出来；
 *   d3d11 = D3D11.1 接口开关开着（11_0 的设备要靠 11.x 的 DDI 接口收）；
 *   env_value = RK_UMD_FL11 的原文（没设给 NULL），取值恰为 "1" 才算开。
 * 只认进程环境变量、不认文件（与其它开关不同）：dwm 的环境变量改不了，正好
 * 不受影响。 */
inline bool
Fl11SwitchIsOn(bool fl100, bool d3d11, const char *env_value)
{
   return !fl100 && d3d11 && EnvFlagIsOne(env_value);
}

/* ---- 缺省改档的两个关闭开关 ------------------------- */

/* 关闭开关把最高档压到哪一档：数值同 D3D11DDI_3DPIPELINELEVEL（1 = 10_1、
 * 2 = 11_0、3 = 11_1）。source 是起作用的那一处，日志写它。 */
enum FlLevelCapSource {
   FL_CAP_SOURCE_DEFAULT = 0,   /* 没有关闭开关：11_1 */
   FL_CAP_SOURCE_ENV_FL11,      /* 环境变量 RK_UMD_FL11 恰好 "0" */
   FL_CAP_SOURCE_ADAPTER_FL11,  /* 适配器键 RK_UMD_FL11 = 1 */
   FL_CAP_SOURCE_FIXED_FL11,    /* 旧版本：C:\rock5t\rk_umd_fl11_off.txt */
   FL_CAP_SOURCE_DLL_FL11,      /* DLL 同目录的 rk_umd_fl11_off.txt */
   FL_CAP_SOURCE_ENV_FL111,     /* 环境变量 RK_UMD_FL111 恰好 "0" */
   FL_CAP_SOURCE_ADAPTER_FL111, /* 适配器键 RK_UMD_FL111 = 1 */
   FL_CAP_SOURCE_FIXED_FL111,   /* 旧版本：C:\rock5t\rk_umd_fl111_off.txt */
   FL_CAP_SOURCE_DLL_FL111,     /* DLL 同目录的 rk_umd_fl111_off.txt */
};

struct FlLevelCap {
   unsigned highest;            /* 1 = 10_1、2 = 11_0、3 = 11_1 */
   FlLevelCapSource source;
};

/* 日志用的来源串（英文）。default 是"没有关闭开关"，不是一处来源。 */
inline const char *
FlLevelCapSourceName(FlLevelCapSource s)
{
   switch (s) {
   case FL_CAP_SOURCE_DEFAULT: return "default";
   case FL_CAP_SOURCE_ENV_FL11: return "env RK_UMD_FL11=0";
   case FL_CAP_SOURCE_ADAPTER_FL11: return "adapter key RK_UMD_FL11=1";
   case FL_CAP_SOURCE_FIXED_FL11:
      return "file C:\\rock5t\\rk_umd_fl11_off.txt";
   case FL_CAP_SOURCE_DLL_FL11:
      return "file <DLL directory>\\rk_umd_fl11_off.txt";
   case FL_CAP_SOURCE_ENV_FL111: return "env RK_UMD_FL111=0";
   case FL_CAP_SOURCE_ADAPTER_FL111: return "adapter key RK_UMD_FL111=1";
   case FL_CAP_SOURCE_FIXED_FL111:
      return "file C:\\rock5t\\rk_umd_fl111_off.txt";
   case FL_CAP_SOURCE_DLL_FL111:
      return "file <DLL directory>\\rk_umd_fl111_off.txt";
   }
   return "?";
}

/* 系统侧读到的原样：两个环境变量的原文（没设给 NULL；读到的长度超出上限时
 * 也按 NULL），两处关闭文件与两个适配器键的结论（SwitchAttrsEnabled /
 * d3d10umd_adapter_key_on 的结果）。 */
struct FlLevelSwitchInputs {
   const char *fl11_env;
   bool fl11_fixed_file;
   bool fl11_dll_file;
   const char *fl111_env;
   bool fl111_fixed_file;
   bool fl111_dll_file;
   /* 适配器键里的 REG_DWORD 恰为 1。加在末尾，旧的按位置初始化不用改。 */
   bool fl11_adapter_key = false;
   bool fl111_adapter_key = false;
};

/* 两个关闭开关给的上限，以及起作用的那一处（纯逻辑，进单测；系统侧读值在
 * X3Smoke.cpp）。退到 10_1 的一档先判：两个开关同时在场时它把上限压得更低，
 * 是起作用的那一处。同一开关内的次序同第八节的 D3D11.1 开关：env → 适配器键
 * → 旧固定路径 → DLL 同目录，前面的赢；环境变量不是恰好 "0" 时按不设处理。 */
inline FlLevelCap
FlLevelCapFor(const FlLevelSwitchInputs &in)
{
   if (EnvFlagIsZero(in.fl11_env))
      return FlLevelCap{1u, FL_CAP_SOURCE_ENV_FL11};
   if (in.fl11_adapter_key)
      return FlLevelCap{1u, FL_CAP_SOURCE_ADAPTER_FL11};
   if (in.fl11_fixed_file)
      return FlLevelCap{1u, FL_CAP_SOURCE_FIXED_FL11};
   if (in.fl11_dll_file)
      return FlLevelCap{1u, FL_CAP_SOURCE_DLL_FL11};
   if (EnvFlagIsZero(in.fl111_env))
      return FlLevelCap{2u, FL_CAP_SOURCE_ENV_FL111};
   if (in.fl111_adapter_key)
      return FlLevelCap{2u, FL_CAP_SOURCE_ADAPTER_FL111};
   if (in.fl111_fixed_file)
      return FlLevelCap{2u, FL_CAP_SOURCE_FIXED_FL111};
   if (in.fl111_dll_file)
      return FlLevelCap{2u, FL_CAP_SOURCE_DLL_FL111};
   return FlLevelCap{3u, FL_CAP_SOURCE_DEFAULT};
}

/* D3D11.1 开关的判定结果：开或关，以及起作用的那一处（日志写它） */
enum D3D11SwitchSource {
   D3D11_SWITCH_ON_DEFAULT = 0,  /* 各处都没关，也没有旧的打开写法：缺省开 */
   D3D11_SWITCH_ON_LEGACY,       /* 各处都没关，旧的打开写法在场：等同缺省 */
   D3D11_SWITCH_OFF_FL100,       /* 回退到 10.0（RK_UMD_FL100 或进程内退路） */
   D3D11_SWITCH_OFF_ENV,         /* 环境变量 RK_UMD_D3D11=0 */
   D3D11_SWITCH_OFF_ADAPTER_KEY, /* 适配器键 RK_UMD_D3D11=1 */
   D3D11_SWITCH_OFF_FIXED_FILE,  /* 旧版本：C:\rock5t\rk_umd_d3d11_off.txt */
   D3D11_SWITCH_OFF_DLL_FILE,    /* DLL 同目录的 rk_umd_d3d11_off.txt */
};

inline bool
D3D11SwitchIsOn(D3D11SwitchSource s)
{
   return s == D3D11_SWITCH_ON_DEFAULT || s == D3D11_SWITCH_ON_LEGACY;
}

/* D3D11.1 开关的判定（纯逻辑，进单测；系统侧取输入在 X3Smoke.cpp）。
 * fl100 = 回退到 10.0（四处回退开关或进程内退路，同 d3d10umd_fl101_enabled）；
 * env_value = RK_UMD_D3D11 原文（没设给 NULL）；fixed_off / dll_off = 两处关闭
 * 文件存在且不是目录（SwitchAttrsEnabled 的结果）；legacy_on_file = 旧的打开
 * 文件 rk_umd_d3d11.txt 在固定路径或 DLL 同目录；adapter_off = 适配器键
 * RK_UMD_D3D11 恰为 1。
 * 回退开关最优先（开着时上报里本来就没有 11.x 项，能力也不该答）；其后次序
 * 同回退开关：环境变量 → 适配器键 → 旧固定路径 → DLL 同目录，任一处关即关，
 * 前面的赢。旧的打开写法不改结果，只换个来源让日志注明它已不需要。 */
inline D3D11SwitchSource
EvaluateD3D11Switch(bool fl100, const char *env_value, bool fixed_off,
                    bool dll_off, bool legacy_on_file, bool adapter_off = false)
{
   if (fl100)
      return D3D11_SWITCH_OFF_FL100;
   if (EnvFlagIsZero(env_value))
      return D3D11_SWITCH_OFF_ENV;
   if (adapter_off)
      return D3D11_SWITCH_OFF_ADAPTER_KEY;
   if (fixed_off)
      return D3D11_SWITCH_OFF_FIXED_FILE;
   if (dll_off)
      return D3D11_SWITCH_OFF_DLL_FILE;
   if (EnvFlagIsOne(env_value) || legacy_on_file)
      return D3D11_SWITCH_ON_LEGACY;
   return D3D11_SWITCH_ON_DEFAULT;
}

/* GetFileAttributesA 的返回值 → 开 / 关：存在且不是目录 = 开。
 * INVALID_FILE_ATTRIBUTES = 0xFFFFFFFF，FILE_ATTRIBUTE_DIRECTORY = 0x10 */
inline bool
SwitchAttrsEnabled(unsigned long attrs)
{
   return attrs != 0xFFFFFFFFul && !(attrs & 0x10ul);
}

/* ---- 11.x 常量缓冲的窗口（Shader.cpp 调用，文件头第九节） ---- */

/* 一个着色器常数的字节数（float4 = 16 B）。pFirstConstant / pNumConstants 的
 * 单位是常数 [SDK: um/d3d10umddi.h]，乘它折成字节。 */
static const unsigned CB_CONSTANT_BYTES = 16;

/* 一个常量缓冲窗口的计算结果：offset / size 接到 pipe_constant_buffer 的
 * buffer_offset / buffer_size；size = 0 是空窗口（没绑缓冲、个数 0 或偏移
 * 越界）。out_of_range 单独置位：有缓冲但 first*16 起在缓冲外——运行时按
 * API 约定不该送（偏移 + 个数必须在缓冲内），送了就是驱动要接住的输入，
 * 调用点记原因日志。 */
struct CbWindow {
   unsigned offset;          /* 字节 */
   unsigned size;            /* 字节；0 = 空窗口 */
   bool out_of_range;        /* 偏移越界（有缓冲才置） */
};

/* has_buffer = 槽里绑了缓冲（phBuffers[i] 非空句柄；buffer_bytes 是它的
 * width0）；has_first / has_num = pFirstConstant / pNumConstants 数组给没给
 *（10.x 语义的调用两样都不给：整个缓冲）。个数钳到缓冲剩余长度（上限），
 * 偏移按 64 位算再比较：first 是 32 位值，乘 16 会把 32 位撑爆，不能先乘
 * 完再比。 */
inline CbWindow
CbWindowFor(bool has_buffer, unsigned buffer_bytes,
            bool has_first, unsigned first_constants,
            bool has_num, unsigned num_constants)
{
   CbWindow w = { 0, 0, false };

   if (!has_buffer)
      return w;   /* 没绑缓冲：同 10.x 路径（size 0），slot 解绑 */

   const unsigned long long off =
      has_first ? (unsigned long long)first_constants * CB_CONSTANT_BYTES : 0;
   if (off >= buffer_bytes) {
      w.out_of_range = true;
      return w;   /* 空窗口：整个窗口在缓冲外 */
   }
   w.offset = (unsigned)off;

   const unsigned long long available = buffer_bytes - w.offset;
   const unsigned long long want =
      has_num ? (unsigned long long)num_constants * CB_CONSTANT_BYTES : available;
   w.size = (unsigned)(want < available ? want : available);
   return w;
}

} /* namespace d3d10umd_policy */

#endif /* D3D10UMD_UMD_CAPS_H */
