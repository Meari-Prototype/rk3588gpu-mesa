/**************************************************************************
 *
 * Copyright 2012-2021 VMware, Inc.
 * All Rights Reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sub license, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT. IN NO EVENT SHALL
 * THE COPYRIGHT HOLDERS, AUTHORS AND/OR ITS SUPPLIERS BE LIABLE FOR ANY CLAIM,
 * DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE
 * USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * The above copyright notice and this permission notice (including the
 * next paragraph) shall be included in all copies or substantial portions
 * of the Software.
 *
 **************************************************************************/

/*
 * Adpater.cpp --
 *    Driver entry point.
 */


#include "DriverIncludes.h"
#include "Device.h"
#include "State.h"

#include "Debug.h"
#include "UmdPolicy.h"
#include "X3Smoke.h"
#include "FlLimitCheck.h"

/* KMTQAITYPE_ADAPTERTYPE 查询用（D3DKMT_ADAPTERTYPE 与
 * D3DKMT_QUERYADAPTERINFO 在这个头里）。与 DxgiFns.cpp 的多平面叠加同一个头。 */
#include <d3dkmthk.h>

/* 认本 GPU 的私有查询要主仓库共享头的 RKG_QAI_PRIV_HDR 与
 * RKG_QAI_PRIV_MAGIC（§7），与 kmod 的 Windows 后端同一个约定。driver/ 已在
 * meson 的 include 路径里（frontends/d3d10umd/meson.build）。 */
#include "rk3588gpu_wddm.h"
/* AFBC 主表面的内核报告要 VERSION 载荷的 RKGPU_ADAPTER_HW_F_AFBC_*：
 * 共享头不包含 uapi 头，要发这些值的用户 TU 自己再 include（D3D9Adapter.cpp 同款）。 */
#include "rk3588gpu_uapi.h"
#include "VideoCaps.h"       /* 视频节点映射（AdapterPvQuery.h 的节点元数据查询用） */
#include "AdapterPvQuery.h"  /* 一次适配器读数（与 D3D9VideoCaps.cpp 同一份） */

/* 各开关的读取、预核与屏种类的声明在 X3Smoke.h。 */

/* UmdPolicy.h 写死的 DDI 版本值与能力类型对齐 WDK 头（单测不要
 * WDK 头，这里编译时核一遍；做法同 DxgiFns.cpp 对 DDI_MISC_* 的 static_assert）。 */
static_assert(d3d10umd_policy::DDI_SUPPORTED_D3D10_0 == D3D10_0_DDI_SUPPORTED, "DDI version drift");
static_assert(d3d10umd_policy::DDI_SUPPORTED_D3D10_0_X == D3D10_0_x_DDI_SUPPORTED, "DDI version drift");
static_assert(d3d10umd_policy::DDI_SUPPORTED_D3D10_0_7 == D3D10_0_7_DDI_SUPPORTED, "DDI version drift");
static_assert(d3d10umd_policy::DDI_SUPPORTED_D3D10_1 == D3D10_1_DDI_SUPPORTED, "DDI version drift");
static_assert(d3d10umd_policy::DDI_SUPPORTED_D3D10_1_X == D3D10_1_x_DDI_SUPPORTED, "DDI version drift");
static_assert(d3d10umd_policy::DDI_SUPPORTED_D3D10_1_7 == D3D10_1_7_DDI_SUPPORTED, "DDI version drift");
static_assert(d3d10umd_policy::DDI_SUPPORTED_D3D11_1 == D3D11_1_DDI_SUPPORTED, "DDI version drift");
/* D11-OPT：1.3～2.6 五档的版本值 */
static_assert(d3d10umd_policy::DDI_SUPPORTED_D3DWDDM1_3 == D3DWDDM1_3_DDI_SUPPORTED, "DDI version drift");
static_assert(d3d10umd_policy::DDI_SUPPORTED_D3DWDDM2_0 == D3DWDDM2_0_DDI_SUPPORTED, "DDI version drift");
static_assert(d3d10umd_policy::DDI_SUPPORTED_D3DWDDM2_1 == D3DWDDM2_1_DDI_SUPPORTED, "DDI version drift");
static_assert(d3d10umd_policy::DDI_SUPPORTED_D3DWDDM2_2 == D3DWDDM2_2_DDI_SUPPORTED, "DDI version drift");
static_assert(d3d10umd_policy::DDI_SUPPORTED_D3DWDDM2_6 == D3DWDDM2_6_DDI_SUPPORTED, "DDI version drift");
static_assert(d3d10umd_policy::CAPS_TYPE_THREADING == (unsigned)D3D11DDICAPS_THREADING, "caps type drift");
static_assert(d3d10umd_policy::CAPS_TYPE_SHADER == (unsigned)D3D11DDICAPS_SHADER, "caps type drift");
static_assert(d3d10umd_policy::CAPS_TYPE_D3D11_OPTIONS == (unsigned)D3D11_1DDICAPS_D3D11_OPTIONS, "caps type drift");
static_assert(d3d10umd_policy::CAPS_TYPE_ARCHITECTURE_INFO == (unsigned)D3D11_1DDICAPS_ARCHITECTURE_INFO, "caps type drift");
static_assert(d3d10umd_policy::CAPS_TYPE_SHADER_MIN_PRECISION == (unsigned)D3D11_1DDICAPS_SHADER_MIN_PRECISION_SUPPORT, "caps type drift");
/* D11-OPT：WDDM 1.3 的两类能力应答 */
static_assert(d3d10umd_policy::CAPS_TYPE_D3D11_OPTIONS1 == (unsigned)D3DWDDM1_3DDICAPS_D3D11_OPTIONS1, "caps type drift");
static_assert(d3d10umd_policy::CAPS_TYPE_MARKER == (unsigned)D3DWDDM1_3DDICAPS_MARKER, "caps type drift");
/* 132、134、137 的应答值与 D3D9 一侧共用（ArchCaps.h），这里对 D3D11 的枚举。 */
static_assert(d3d10umd_arch::SHADER_MIN_PRECISION ==
                 (unsigned)D3D11_DDI_SHADER_MIN_PRECISION_16_BIT,
              "min precision drift");
static_assert(d3d10umd_arch::MARKER_TYPE ==
                 (unsigned)D3DWDDM1_3DDI_MARKER_TYPE_NONE,
              "marker type drift");
static_assert(d3d10umd_policy::CAPS_SHADER_COMPUTE_4X ==
              D3D11DDICAPS_SHADER_COMPUTE_PLUS_RAW_AND_STRUCTURED_BUFFERS_IN_SHADER_4_X,
              "shader caps drift");
/* D11-OPT-：附加格式的有类型读位与 WDK 宏同判。 */
static_assert(d3d10umd_policy::CAPS_SHADER_TYPED_UAV_LOAD_ADDITIONAL_FORMATS ==
              D3D11DDICAPS_SHADER_TYPED_UAV_LOAD_ADDITIONAL_FORMATS,
              "shader caps drift");
/* WDDM 2.0 能力值与当前 WDK 对齐；146/147 在新版头文件中已被 149/150 替代。 */
static_assert(d3d10umd_policy::CAPS_TYPE_D3D11_OPTIONS2 ==
              (unsigned)D3DWDDM2_0DDICAPS_D3D11_OPTIONS2, "caps type drift");
/* D11-OPT-UMA：类型 145 的应答结构与两个字段（UMA / CacheCoherent）。 */
static_assert(d3d10umd_policy::CAPS_TYPE_MEMORY_ARCHITECTURE ==
              (unsigned)D3DWDDM2_0DDICAPS_MEMORY_ARCHITECTURE, "caps type drift");
static_assert(sizeof(D3DWDDM2_0DDI_MEMORY_ARCHITECTURE_CAPS) == 2 * sizeof(BOOL),
              "WDDM 2.0 memory architecture caps structure drift");
/* D11-OPT-UMA：带 CPU 访问标志的默认缓冲的判定用到的 DDI 值。 */
static_assert(d3d10umd_policy::DDI_MAP_CPU_ACCESS_WRITE ==
              (unsigned)D3D10_DDI_CPU_ACCESS_WRITE, "CPU access flag drift");
static_assert(d3d10umd_policy::DDI_MAP_CPU_ACCESS_READ ==
              (unsigned)D3D10_DDI_CPU_ACCESS_READ, "CPU access flag drift");
static_assert(d3d10umd_policy::DDI_MAP_CPU_ACCESS_MASK ==
              (unsigned)D3D10_DDI_CPU_ACCESS_MASK, "CPU access flag drift");
static_assert(d3d10umd_policy::DDI_BIND_SHADER_RESOURCE ==
              (unsigned)D3D10_DDI_BIND_SHADER_RESOURCE, "bind flag drift");
static_assert(d3d10umd_policy::DDI_BIND_UNORDERED_ACCESS == 0x100u,
              "unordered access bind flag drift");
static_assert(d3d10umd_policy::DDI_DIMENSION_BUFFER ==
              (unsigned)D3D10DDIRESOURCE_BUFFER, "resource dimension drift");
#if D3D11DDI_MINOR_HEADER_VERSION < 6
static_assert(d3d10umd_policy::CAPS_TYPE_TEXTURE_LAYOUT_SETS ==
              (unsigned)D3DWDDM2_0DDICAPS_TEXTURE_LAYOUT_SETS, "caps type drift");
static_assert(d3d10umd_policy::CAPS_TYPE_TEXTURE_LAYOUT_OLD ==
              (unsigned)D3DWDDM2_0DDICAPS_TEXTURE_LAYOUT, "caps type drift");
#else
static_assert(d3d10umd_policy::CAPS_TYPE_TEXTURE_LAYOUT_SETS == 146u &&
              d3d10umd_policy::CAPS_TYPE_TEXTURE_LAYOUT_OLD == 147u,
              "legacy texture layout caps drift");
static_assert(d3d10umd_policy::CAPS_TYPE_TEXTURE_LAYOUT ==
              (unsigned)D3DWDDM2_0DDICAPS_TEXTURE_LAYOUT, "caps type drift");
static_assert(d3d10umd_policy::CAPS_TYPE_SWIZZLE_PATTERN ==
              (unsigned)D3DWDDM2_0DDICAPS_SWIZZLE_PATTERN, "caps type drift");
#endif
static_assert(d3d10umd_policy::CAPS_TYPE_WDDM20_RESERVED == 151u,
              "reserved WDDM 2.0 caps type drift");
#if D3D11DDI_MINOR_HEADER_VERSION >= 7
static_assert(d3d10umd_policy::CAPS_TYPE_D3D11_OPTIONS3 ==
              (unsigned)D3DWDDM2_0DDICAPS_D3D11_OPTIONS3, "caps type drift");
static_assert(sizeof(D3DWDDM2_0DDI_D3D11_OPTIONS3_DATA) == sizeof(UINT),
              "WDDM 2.0 options3 structure drift");
#endif
#if D3D11DDI_MINOR_HEADER_VERSION >= 5
static_assert(sizeof(D3DWDDM2_0DDI_D3D11_OPTIONS2_DATA) == sizeof(UINT),
              "WDDM 2.0 options2 structure drift");
#endif
#if D3D11DDI_MINOR_HEADER_VERSION >= 9
static_assert(d3d10umd_policy::CAPS_TYPE_GPUVA_CAPS ==
              (unsigned)D3DWDDM2_0DDICAPS_GPUVA_CAPS, "caps type drift");
static_assert(sizeof(D3DWDDM2_0DDI_GPUVA_CAPS_DATA) == sizeof(UINT),
              "WDDM 2.0 GPUVA caps structure drift");
static_assert(d3d10umd_policy::CAPS_TYPE_TEXTURE_LAYOUT1 ==
              (unsigned)D3DWDDM2_0DDICAPS_TEXTURE_LAYOUT1, "caps type drift");
#endif
#if D3D11DDI_MINOR_HEADER_VERSION >= 11
static_assert(d3d10umd_policy::CAPS_TYPE_SHADERCACHE ==
              (unsigned)D3DWDDM2_2DDICAPS_SHADERCACHE, "caps type drift");
static_assert(d3d10umd_policy::CAPS_TYPE_TEXTURE_LAYOUT_2_2 ==
              (unsigned)D3DWDDM2_2DDICAPS_TEXTURE_LAYOUT, "caps type drift");
static_assert(d3d10umd_policy::CAPS_TYPE_SWIZZLE_PATTERN_2_2 ==
              (unsigned)D3DWDDM2_2DDICAPS_SWIZZLE_PATTERN, "caps type drift");
/* 156 的应答结构是四个 32 位字段（三个计数 / 两个 BOOL 加 IndexableSwizzlePatterns），
 * 全 0 即 DeviceDependentLayoutCount=0、DeviceDependentSwizzleCount=0、
 * Supports64KStandardSwizzle=FALSE、IndexableSwizzlePatterns=FALSE。 */
static_assert(sizeof(D3DWDDM2_2DDI_TEXTURE_LAYOUT_CAPS) == 4 * sizeof(UINT),
              "WDDM 2.2 texture layout caps structure drift");
/* D11-OPT-CACHE：155 的应答结构是一个 BOOL（RequestRuntimeShaderCache）。 */
static_assert(sizeof(D3DWDDM2_2DDI_SHADERCACHE_DATA) == sizeof(UINT),
              "WDDM 2.2 shader cache caps structure drift");
static_assert(d3d10umd_policy::DDI_INTERFACE_WDDM2_1 ==
              D3DWDDM2_1_DDI_INTERFACE_VERSION, "WDDM 2.1 interface version drift");
static_assert(d3d10umd_policy::DDI_INTERFACE_WDDM2_2 ==
              D3DWDDM2_2_DDI_INTERFACE_VERSION, "WDDM 2.2 interface version drift");
#endif
#if D3D11DDI_MINOR_HEADER_VERSION >= 15
static_assert(d3d10umd_policy::DDI_INTERFACE_WDDM2_6 ==
              D3DWDDM2_6_DDI_INTERFACE_VERSION, "WDDM 2.6 interface version drift");
#endif

/* 注册表查询的三种类型号与四个键号写死在 UmdPolicy.h（单测不带
 * WDK 头），这里编译时核一遍。 */
static_assert(d3d10umd_policy::QUERY_ADAPTER_TYPE_DRIVERPRIVATE == (unsigned)D3DDDI_QUERYADAPTERTYPE_DRIVERPRIVATE, "query type drift");
static_assert(d3d10umd_policy::QUERY_ADAPTER_TYPE_REGISTRY == (unsigned)D3DDDI_QUERYADAPTERTYPE_QUERYREGISTRY, "query type drift");
static_assert(d3d10umd_policy::QUERY_ADAPTER_TYPE_APPBLOB == (unsigned)D3DDDI_QUERYADAPTERTYPE_APPLICATIONSPECIFICDRIVERBLOB, "query type drift");
static_assert(d3d10umd_policy::QUERY_REG_TYPE_SERVICEKEY == (unsigned)D3DDDI_QUERYREGISTRY_SERVICEKEY, "registry key drift");
static_assert(d3d10umd_policy::QUERY_REG_TYPE_ADAPTERKEY == (unsigned)D3DDDI_QUERYREGISTRY_ADAPTERKEY, "registry key drift");
static_assert(d3d10umd_policy::QUERY_REG_TYPE_DRIVERSTOREPATH == (unsigned)D3DDDI_QUERYREGISTRY_DRIVERSTOREPATH, "registry key drift");
static_assert(d3d10umd_policy::QUERY_REG_TYPE_DRIVERIMAGEPATH == (unsigned)D3DDDI_QUERYREGISTRY_DRIVERIMAGEPATH, "registry key drift");
static_assert(d3d10umd_policy::QUERY_REG_STATUS_SUCCESS == (unsigned)D3DDDI_QUERYREGISTRY_STATUS_SUCCESS, "registry status drift");
static_assert(d3d10umd_policy::QUERY_REG_STATUS_BUFFER_OVERFLOW == (unsigned)D3DDDI_QUERYREGISTRY_STATUS_BUFFER_OVERFLOW, "registry status drift");
static_assert(d3d10umd_policy::QUERY_REG_STATUS_FAIL == (unsigned)D3DDDI_QUERYREGISTRY_STATUS_FAIL, "registry status drift");

/* 认本 GPU 的魔数写死在 UmdPolicy.h（单测不带共享头），这里按
 * driver/rk3588gpu_wddm.h §7 对齐；0x88760873 的数值也与 SDK 对齐，日志里的
 * 原因按它判。 */
static_assert(d3d10umd_policy::PV_ADAPTER_QKGR_MAGIC == (unsigned)RKG_QAI_PRIV_MAGIC, "QKGR magic drift");
static_assert(sizeof(RKG_QAI_PRIV_HDR) == 20, "QKGR header size drift");
static_assert((unsigned)D3DDDIERR_INVALIDHANDLE == 0x88760873u, "D3DDDIERR_INVALIDHANDLE drift");
/* AFBC 主表面的内核报告：两位常量与 VERSION 载荷、应答缓冲的偏移按契约头对齐
 * （偏移的核对同 D3D9Adapter.cpp 对 PV_QAI_HW_FLAGS_AT 的写法）。 */
static_assert(d3d10umd_policy::PV_QAI_HW_F_AFBC_KNOWN == RKGPU_ADAPTER_HW_F_AFBC_KNOWN &&
                 d3d10umd_policy::PV_QAI_HW_F_AFBC_SCANOUT == RKGPU_ADAPTER_HW_F_AFBC_SCANOUT,
              "QAI AFBC flags drift");
/* 应用可显示缓冲的两位与两个字段。 */
static_assert(d3d10umd_policy::PV_QAI_HW_F_AFBC_OVL_KNOWN == RKGPU_ADAPTER_HW_F_AFBC_OVL_KNOWN &&
                 d3d10umd_policy::PV_QAI_HW_F_AFBC_OVL_SCANOUT ==
                    RKGPU_ADAPTER_HW_F_AFBC_OVL_SCANOUT &&
                 PAN_WDDM_ADAPTER_HW_AFBC_OVL_PORT_SHIFT == RKGPU_ADAPTER_HW_AFBC_OVL_PORT_SHIFT &&
                 PAN_WDDM_ADAPTER_HW_AFBC_OVL_PORT_MASK == RKGPU_ADAPTER_HW_AFBC_OVL_PORT_MASK &&
                 PAN_WDDM_ADAPTER_HW_AFBC_OVL_WIN_SHIFT == RKGPU_ADAPTER_HW_AFBC_OVL_WIN_SHIFT &&
                 PAN_WDDM_ADAPTER_HW_AFBC_OVL_WIN_MASK == RKGPU_ADAPTER_HW_AFBC_OVL_WIN_MASK,
              "QAI AFBC overlay flags drift");
static_assert(d3d10umd_policy::PV_QAI_LUID_REPLY_BYTES ==
                 RKG_QAI_PRIV_PAYLOAD_OFFSET + RKG_QAI_VERSION_BYTES,
              "QAI VERSION reply size drift");

#include "util/u_memory.h"

/* 分配日志（ETW，provider Microsoft-Windows-D3DUmdLogging）的
 * 注册与注销——首个适配器打开时注册、最后一个关闭时注销。
 * 不在 DllMain 里做：注册与注销只跟适配器的生命周期走，DLL 卸载时适配器照规定
 * 已经关完了。
 *
 * 只在 panfrost 构建里有实现（pan_wddm_umdetw.c 在 kmod 库里）；纯软件构建
 * （panfrost 没编入，本前端静态库照样链进 DLL）靠 /alternatename 落到下面的
 * 空实现，写法同 DxgiFns.cpp 的 panfrost_wddm_context_runtime_hcontext。 */
#include "panfrost/lib/kmod/pan_wddm_umdetw.h"

extern "C" void
d3d10umd_no_umdetw_register(void)
{
}
extern "C" void
d3d10umd_no_umdetw_unregister(void)
{
}
#pragma comment(linker, "/alternatename:pan_wddm_umdetw_register=d3d10umd_no_umdetw_register")
#pragma comment(linker, "/alternatename:pan_wddm_umdetw_unregister=d3d10umd_no_umdetw_unregister")


static HRESULT APIENTRY CloseAdapter(D3D10DDI_HADAPTER hAdapter);

/* 活着的适配器数。注册与注销只在 0→1、1→0 这两个跳变上做，所以要用
 * 互锁增减——运行时的 OpenAdapter 与 CloseAdapter 可能来自不同线程，普通自增
 * 会让两个适配器都看到 1、注销时也看不出真的回到了 0。 */
static volatile LONG numAdapters = 0;
#if 0
static unsigned long memdbg_no = 0;
#endif

/* 本进程最近一次 OpenAdapter 查到的"是不是半虚拟化适配器"
 * （d3d10umd_policy::PvAdapterState）。半虚拟化是这个 Windows 实例的属性，一个
 * 进程里的适配器都来自同一台机器，所以按进程记一个值。几个线程可能同时打开适配器
 * 或建设备，读写都用互锁操作；读的人用 d3d10umd_adapter_pv()。 */
static volatile LONG adapter_pv;

/*
 * ----------------------------------------------------------------------
 *
 * 半虚拟化适配器的识别（枚举后按 'QKGR' 认本 GPU）
 *
 *    打开适配器时枚举所有适配器，认出本 GPU，再问它的 Paravirtualized 位
 *
 * ----------------------------------------------------------------------
 */

/* 三个入口从 gdi32 按名字取：本库的 D3DKMT.cpp 把同名导出做成桩（无条件编译、
 * 目标 link_whole），静态引用会落到桩上——与 DxgiFns.cpp 的多平面叠加拿内核
 * 回答同一个做法。D3DKMTEnumAdapters2 给的 hAdapter 已是打开状态，查完直接关，
 * 不再按 LUID 另开一个。 */
struct AdapterPvKmt
{
   PFND3DKMT_ENUMADAPTERS2 enum_adapters2;
   PFND3DKMT_QUERYADAPTERINFO query_adapter_info;
   PFND3DKMT_CLOSEADAPTER close_adapter;
};

/* 三个导出与缺的那个名字。只由 AdapterPvKmtResolveOnce 写，写完才对其它线程可见
 * （InitOnceExecuteOnce 保证）。 */
static AdapterPvKmt adapter_pv_kmt;
static const char *adapter_pv_kmt_missing;
static INIT_ONCE adapter_pv_kmt_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK
AdapterPvKmtResolveOnce(PINIT_ONCE once, PVOID param, PVOID *context)
{
   HMODULE gdi = GetModuleHandleA("gdi32.dll");

   (void)once;
   (void)param;
   (void)context;
   if (!gdi)
      gdi = LoadLibraryA("gdi32.dll");
   memset(&adapter_pv_kmt, 0, sizeof adapter_pv_kmt);
   if (gdi) {
      adapter_pv_kmt.enum_adapters2 = (PFND3DKMT_ENUMADAPTERS2)(void *)
         GetProcAddress(gdi, "D3DKMTEnumAdapters2");
      adapter_pv_kmt.query_adapter_info = (PFND3DKMT_QUERYADAPTERINFO)(void *)
         GetProcAddress(gdi, "D3DKMTQueryAdapterInfo");
      adapter_pv_kmt.close_adapter = (PFND3DKMT_CLOSEADAPTER)(void *)
         GetProcAddress(gdi, "D3DKMTCloseAdapter");
   }
   if (!adapter_pv_kmt.enum_adapters2)
      adapter_pv_kmt_missing = "D3DKMTEnumAdapters2";
   else if (!adapter_pv_kmt.query_adapter_info)
      adapter_pv_kmt_missing = "D3DKMTQueryAdapterInfo";
   else if (!adapter_pv_kmt.close_adapter)
      adapter_pv_kmt_missing = "D3DKMTCloseAdapter";
   /* 缺导出也算初始化完成：之后每次都回同一个缺的名字，不再重取 */
   return TRUE;
}

/* 取三个导出，每进程只取一次（几个线程同时打开适配器时由 InitOnceExecuteOnce
 * 串行，后到的线程等第一个取完）；缺哪个就把名字写进 *missing。 */
static bool
AdapterPvKmtResolve(AdapterPvKmt *out, const char **missing)
{
   if (!InitOnceExecuteOnce(&adapter_pv_kmt_once, AdapterPvKmtResolveOnce, NULL, NULL)) {
      if (missing)
         *missing = "(InitOnceExecuteOnce failed)";
      return false;
   }
   if (out)
      *out = adapter_pv_kmt;
   if (missing)
      *missing = adapter_pv_kmt_missing;
   return adapter_pv_kmt_missing == NULL;
}

/* 枚举所有适配器，逐个认；句柄来自枚举，查完立刻关。返回 false 表示枚举本身
 * 失败，why 写原因；返回 true 时 entries 与 count 可读，调用方负责 free。
 * 按枚举次序第一个判为本 GPU 渲染侧的适配器（与 SelectPvAdapter 选中的是同一个），
 * 在关它的句柄之前查一次节点元数据，结果进 *nodes；没有这样的适配器时
 * nodes->read 为假。 */
static bool
AdapterPvScanAll(d3d10umd_policy::PvAdapterEntry **entries_out, unsigned *count_out,
                 AdapterPvNodes *nodes, char *why, size_t why_size)
{
   AdapterPvKmt fns;
   const char *missing = NULL;
   D3DKMT_ENUMADAPTERS2 e;
   D3DKMT_ADAPTERINFO *list;
   d3d10umd_policy::PvAdapterEntry *entries;
   NTSTATUS nt;
   unsigned i;

   why[0] = '\0';
   *entries_out = NULL;
   *count_out = 0;
   memset(nodes, 0, sizeof *nodes);
   nodes->map = d3d10umd_vidcaps::VideoNodeMapEmpty();
   if (!AdapterPvKmtResolve(&fns, &missing)) {
      snprintf(why, why_size, "gdi32 export %s is missing",
               missing ? missing : "(unknown)");
      return false;
   }

   memset(&e, 0, sizeof e);
   nt = fns.enum_adapters2(&e);
   /* 第一次给 0 项时内核返回 BUFFER_TOO_SMALL（0xC0000023 / 0x80000005） */
   if ((nt != 0 && nt != (NTSTATUS)0xC0000023L && nt != (NTSTATUS)0x80000005L) ||
       e.NumAdapters == 0) {
      snprintf(why, why_size, "D3DKMTEnumAdapters2 nt=0x%08lx adapters=%lu",
               (unsigned long)nt, (unsigned long)e.NumAdapters);
      return false;
   }
   list = (D3DKMT_ADAPTERINFO *)calloc(e.NumAdapters, sizeof *list);
   if (!list) {
      snprintf(why, why_size, "no memory for a list of %lu adapters",
               (unsigned long)e.NumAdapters);
      return false;
   }
   e.pAdapters = list;
   nt = fns.enum_adapters2(&e);
   if (nt != 0 || e.NumAdapters == 0) {
      snprintf(why, why_size, "D3DKMTEnumAdapters2 (second call) nt=0x%08lx adapters=%lu",
               (unsigned long)nt, (unsigned long)e.NumAdapters);
      free(list);
      return false;
   }

   entries = (d3d10umd_policy::PvAdapterEntry *)calloc(e.NumAdapters, sizeof *entries);
   if (!entries) {
      snprintf(why, why_size, "no memory for %lu adapter records",
               (unsigned long)e.NumAdapters);
      free(list);
      return false;
   }
   for (i = 0; i < e.NumAdapters; i++) {
      D3DKMT_CLOSEADAPTER c;

      AdapterPvQueryEntry(fns.query_adapter_info, list[i].hAdapter,
                          (unsigned)list[i].AdapterLuid.HighPart,
                          (unsigned)list[i].AdapterLuid.LowPart,
                          (unsigned)list[i].NumOfSources, &entries[i]);
      if (!nodes->read &&
          d3d10umd_policy::ClassifyPvAdapterEntry(entries[i]) ==
             d3d10umd_policy::PV_ENTRY_OURS)
         AdapterPvQueryNodes(fns.query_adapter_info, list[i].hAdapter, "OpenAdapter",
                             nodes);
      memset(&c, 0, sizeof c);
      c.hAdapter = list[i].hAdapter;
      fns.close_adapter(&c);
   }
   free(list);

   *entries_out = entries;
   *count_out = (unsigned)e.NumAdapters;
   return true;
}

unsigned
d3d10umd_adapter_pv(void)
{
   return (unsigned)InterlockedCompareExchange(&adapter_pv, 0, 0);
}

/* 进程内一份：最近一次打开适配器时内核经 UMDRIVERPRIVATE 的 VERSION 应答报告的
 * AFBC 扫描能力，打包见 UmdPolicy.h 的 d3d10umd_adapter_afbc_qai。几个线程可能
 * 同时打开适配器，写用 InterlockedExchange64、读用 InterlockedCompareExchange64。 */
static volatile LONG64 adapter_afbc_qai;

unsigned long long
d3d10umd_adapter_afbc_qai(void)
{
   return (unsigned long long)InterlockedCompareExchange64(&adapter_afbc_qai, 0, 0);
}

/* 打开适配器时经 pfnQueryAdapterInfoCb 发一次 UMDRIVERPRIVATE 的 VERSION（照
 * D3D9Adapter.cpp 的 D3D9AdapterReadLuid：缓冲 PV_QAI_LUID_REPLY_BYTES 字节，头
 * 写在缓冲开头），把 qai_ok、PayloadSize 与 hw.flags 打包进进程内状态。qai_ok 按
 * "调用成功且应答头的魔数是 'QKGR'" 判，hw.flags 只在 PayloadSize 不小于 168 时读。
 * 查询失败写一行原因（hr 与 PayloadSize，同一对取值只写第一次），不影响打开适配器
 * ——这是开关的另一半，失败时按内核没有报告处理（AfbcPrimaryWanted）。读到应答时同样写一行
 * PayloadSize 与 hw.flags（取值变了才再写）：资源种类的判定行只在答案压低或解除时写，这一行让上板日志
 * 分得清"应答读到了、内核许可"与"应答没读到、按缺省放行"。 */
static void
AdapterQueryAfbcScanout(HANDLE h_rt_adapter, const D3DDDI_ADAPTERCALLBACKS *callbacks)
{
   using namespace d3d10umd_policy;
   unsigned char reply[PV_QAI_LUID_REPLY_BYTES];
   RKG_QAI_PRIV_HDR h;
   D3DDDICB_QUERYADAPTERINFO q;
   long hr = -1;
   unsigned magic = 0;
   unsigned payload = 0;
   unsigned flags = 0;
   bool qai_ok;
   static bool fail_logged;
   static long fail_hr;
   static unsigned fail_payload;
   static bool read_logged;
   static unsigned read_payload;
   static unsigned read_flags;

   if (callbacks != NULL && callbacks->pfnQueryAdapterInfoCb != NULL) {
      memset(reply, 0, sizeof reply);
      memset(&h, 0, sizeof h);
      h.Magic = RKG_QAI_PRIV_MAGIC;
      h.Version = (uint16_t)RKG_QAI_PRIV_VERSION;
      h.Type = (uint16_t)RKG_QAI_VERSION;
      memcpy(reply, &h, sizeof h);

      memset(&q, 0, sizeof q);
      q.pPrivateDriverData = reply;
      q.PrivateDriverDataSize = (UINT)sizeof reply;
      hr = (long)callbacks->pfnQueryAdapterInfoCb(h_rt_adapter, &q);
      magic = PvQaiReadU32(reply);
      payload = PvQaiReadU32(reply + PV_QAI_PAYLOAD_SIZE_AT);
      if (payload >= 168u)
         flags = PvQaiReadU32(reply + PV_QAI_HW_FLAGS_AT);
   }
   qai_ok = hr >= 0 && magic == PV_ADAPTER_QKGR_MAGIC;

   const unsigned long long packed = (qai_ok ? (1ull << 40) : 0ull) |
                                     ((unsigned long long)(payload & 0xFFu) << 32) |
                                     (unsigned long long)flags;
   InterlockedExchange64(&adapter_afbc_qai, (LONG64)packed);

   if (!qai_ok &&
       (!fail_logged || hr != fail_hr || payload != fail_payload)) {
      fail_logged = true;
      fail_hr = hr;
      fail_payload = payload;
      DebugPrintf("OpenAdapter: afbc scanout not read: object=UMDRIVERPRIVATE VERSION reply "
                  "hr=0x%08lx payload=%u magic=0x%08x -> the kernel did not report, AFBC "
                  "primary follows the env default\n",
                  (unsigned long)hr, payload, magic);
   }
   /* 读到应答：几个线程同时打开适配器时这三个静态量没有锁，最坏多写或漏写一行，与上面失败行的容忍相同 */
   if (qai_ok && (!read_logged || payload != read_payload || flags != read_flags)) {
      read_logged = true;
      read_payload = payload;
      read_flags = flags;
      DebugPrintf("OpenAdapter: afbc scanout read: object=UMDRIVERPRIVATE VERSION reply "
                  "payload=%u hw flags 0x%x%s\n",
                  payload, flags,
                  payload >= 168u ? ""
                                  : " (the payload has no hw facts: AFBC follows the env default)");
   }
}

/* 枚举结果不变的多次打开只写一次逐适配器的行（避免每个适配器每进程重复行占满）；
 * 最终选中的那一行在结果变化时也重写。签名取会影响判定的字段。 */
static unsigned
AdapterPvScanSignature(const d3d10umd_policy::PvAdapterEntry *entries, unsigned count)
{
   unsigned h = 2166136261u;

   h = (h ^ count) * 16777619u;
   for (unsigned i = 0; i < count; i++) {
      h = (h ^ entries[i].luid_high) * 16777619u;
      h = (h ^ entries[i].luid_low) * 16777619u;
      h = (h ^ entries[i].sources) * 16777619u;
      h = (h ^ (unsigned)entries[i].type_nt) * 16777619u;
      h = (h ^ entries[i].type_value) * 16777619u;
      h = (h ^ (unsigned)entries[i].priv_nt) * 16777619u;
      h = (h ^ entries[i].priv_magic) * 16777619u;
   }
   return h;
}

/* 打开适配器时枚举一遍、认一遍、写日志，并把结果留在进程内；节点映射存进
 * 本适配器（没有查时记下原因，汇总行按它写 not-read）。 */
static void
AdapterPvScanAndLog(const char *entry, Adapter *adapter)
{
   d3d10umd_policy::PvAdapterEntry *entries = NULL;
   unsigned count = 0;
   char why[192];
   char text[384];
   char scan_fail[384] = "";
   AdapterPvNodes nodes;
   const bool scan_ok = AdapterPvScanAll(&entries, &count, &nodes, why, sizeof why);
   const d3d10umd_policy::PvAdapterSelection sel =
      scan_ok ? d3d10umd_policy::SelectPvAdapter(entries, count)
              : d3d10umd_policy::PvAdapterSelection{false, 0, 0, false, false};
   const d3d10umd_policy::PvAdapterState pv =
      d3d10umd_policy::PvAdapterStateFor(sel);
   static bool scan_logged;
   static unsigned last_scan;
   static bool pick_logged;
   static bool last_pick_scan_ok;
   static unsigned last_pick_state;
   static unsigned last_pick_index;
   static unsigned last_pick_luid_high;
   static unsigned last_pick_luid_low;

   InterlockedExchange(&adapter_pv, (LONG)pv);

   static_assert(sizeof adapter->video_node_ordinal / sizeof adapter->video_node_ordinal[0] ==
                    (size_t)d3d10umd_vidcaps::VIDEO_UNIT_COUNT,
                 "one ordinal per video unit");
   adapter->video_nodes_read = nodes.read;
   for (int u = 0; u < d3d10umd_vidcaps::VIDEO_UNIT_COUNT; ++u)
      adapter->video_node_ordinal[u] = nodes.map.ordinal[u];
   adapter->video_nodes_queried = nodes.queried;
   adapter->video_nodes_stop_nt = nodes.stop_nt;
   adapter->video_nodes_why[0] = '\0';
   if (!scan_ok)
      snprintf(adapter->video_nodes_why, sizeof adapter->video_nodes_why, "%s", why);
   else if (!nodes.read)
      snprintf(adapter->video_nodes_why, sizeof adapter->video_nodes_why,
               "no adapter answers QKGR with a render side (adapters=%u)", count);

   if (scan_ok) {
      const unsigned sig = AdapterPvScanSignature(entries, count);

      if (!scan_logged || sig != last_scan) {
         DebugPrintf("%s: pv adapter scan: %u adapter(s)\n", entry, count);
         for (unsigned i = 0; i < count; i++) {
            d3d10umd_policy::PvAdapterEntryLogText(text, sizeof text, i, entries[i]);
            DebugPrintf("%s: %s\n", entry, text);
         }
         scan_logged = true;
         last_scan = sig;
      }
      d3d10umd_policy::PvAdapterPickLogText(text, sizeof text, pv, sel, entries, why);
   } else {
      d3d10umd_policy::PvAdapterScanFailLogText(scan_fail, sizeof scan_fail, why);
   }

   {
      const unsigned luid_high = sel.found && entries ? entries[sel.index].luid_high : 0;
      const unsigned luid_low = sel.found && entries ? entries[sel.index].luid_low : 0;

      /* scan_ok 也参与比较：先枚举失败、后成功且结果仍是 UNKNOWN/0/0/0 时，
       * 上板判据要看的那一行不能因为其余字段相同而藏掉。 */
      if (!pick_logged || scan_ok != last_pick_scan_ok ||
          (unsigned)pv != last_pick_state ||
          sel.index != last_pick_index || luid_high != last_pick_luid_high ||
          luid_low != last_pick_luid_low) {
         DebugPrintf("%s: %s\n", entry, scan_ok ? text : scan_fail);
         pick_logged = true;
         last_pick_scan_ok = scan_ok;
         last_pick_state = (unsigned)pv;
         last_pick_index = sel.index;
         last_pick_luid_high = luid_high;
         last_pick_luid_low = luid_low;
      }
   }
   free(entries);
}

/*
 * ----------------------------------------------------------------------
 *
 * 开关的第四处来源：适配器键里的 REG_DWORD
 *
 *    打开适配器时经 pfnQueryAdapterInfoCb2 的注册表查询读一次
 *
 * ----------------------------------------------------------------------
 */

/* 读到的结果（d3d10umd_policy::RegSwitchState）与原因存在适配器上
 * （Adapter::fl100_registry、fl100_registry_why），开关链的读取函数（X3Smoke.h）经
 * 参数收它。why 用来判"要不要在打开返回后再读一次"：只对 0x88760873 再读。 */

/* 发一次适配器键的 REG_DWORD 查询。after_open 只影响解析：返回 0x88760873 时，打开
 * 中的一次记"值不存在或此时读不到"（not read），打开返回后的一次记"键里没这个值"
 *（not set）。换算与依据见 ParseAdapterRegistrySwitch 的注释。 */
static d3d10umd_policy::RegSwitchRead
AdapterQueryRegistryDword(HANDLE h_rt_adapter,
                          const D3DDDI_ADAPTERCALLBACKS *callbacks,
                          const wchar_t *value_name,
                          bool after_open)
{
   /* 回执接在 D3DDDI_QUERYREGISTRY_INFO 之后：联合体自带 8 字节，再多给 8 字节，
    * 这样比 4 字节长的值也能读到实际长度（日志写它，说明不是 REG_DWORD）。 */
   struct
   {
      D3DDDI_QUERYREGISTRY_INFO info;
      BYTE extra[8];
   } q;
   D3DDDICB_QUERYADAPTERINFO2 cb;
   d3d10umd_policy::RegSwitchQuery in;

   memset(&q, 0, sizeof q);
   q.info.QueryType = D3DDDI_QUERYREGISTRY_ADAPTERKEY;
   q.info.QueryFlags.Value = 0;
   q.info.ValueType = REG_DWORD;
   q.info.PhysicalAdapterIndex = 0;
   {
      size_t i = 0;

      /* ValueName 是定长 WCHAR 数组，不要求 NUL 结尾；抄到缓冲末尾 */
      for (; i + 1 < sizeof q.info.ValueName / sizeof q.info.ValueName[0] &&
             value_name[i] != L'\0'; i++)
         q.info.ValueName[i] = value_name[i];
      q.info.ValueName[i] = L'\0';
   }

   memset(&in, 0, sizeof in);
   in.query_type = (unsigned)D3DDDI_QUERYREGISTRY_ADAPTERKEY;
   in.adapter_query_type = (unsigned)D3DDDI_QUERYADAPTERTYPE_QUERYREGISTRY;
   in.after_open = after_open;
   in.cb_present = callbacks != NULL && callbacks->pfnQueryAdapterInfoCb2 != NULL;
   if (in.cb_present) {
      cb.QueryType = D3DDDI_QUERYADAPTERTYPE_QUERYREGISTRY;
      cb.pPrivateDriverData = &q;
      cb.PrivateDriverDataSize = sizeof q;
      in.cb_hr = (long)callbacks->pfnQueryAdapterInfoCb2(h_rt_adapter, &cb);
      in.status = (unsigned)q.info.Status;
      in.size = q.info.OutputValueSize;
      in.dword = q.info.OutputDword;
   }
   return d3d10umd_policy::ParseAdapterRegistrySwitch(in);
}

/* 同一个结果只写第一次，结果变了再写（限频口径）。 */
static bool
AdapterFl100LogChanged(const d3d10umd_policy::RegSwitchRead &read)
{
   static bool logged;
   static unsigned last_state, last_why, last_hr, last_size, last_dword;

   if (logged && read.state == last_state && read.why == last_why &&
       read.hr == last_hr && read.size == last_size && read.dword == last_dword)
      return false;
   logged = true;
   last_state = read.state;
   last_why = read.why;
   last_hr = read.hr;
   last_size = read.size;
   last_dword = read.dword;
   return true;
}

static void
AdapterLogFl100Registry(const d3d10umd_policy::RegSwitchRead &read, const char *entry)
{
   char text[384];

   if (AdapterFl100LogChanged(read)) {
      d3d10umd_policy::RegSwitchLogText(text, sizeof text, read);
      DebugPrintf("%s: %s\n", entry, text);
   }
}

/* 开关链的适配器键查询（X3Smoke.h 的挂钩）：每次调用发一次适配器键的 REG_DWORD
 * 查询，读到 1 时返回 1 并写 value=1，读到别的值返回 1 并写 value=0，没读到返回 0。
 * 各开关的读取函数在环境变量之后调它。 */
long
d3d10umd_query_adapter_reg_dword(void *h_adapter, const void *callbacks,
                     const wchar_t *value_name, unsigned *value)
{
   const d3d10umd_policy::RegSwitchRead read =
      AdapterQueryRegistryDword((HANDLE)h_adapter,
                                (const D3DDDI_ADAPTERCALLBACKS *)callbacks,
                                value_name, false);

   if (read.state == d3d10umd_policy::REG_SWITCH_UNSET)
      return 0;
   *value = read.state == d3d10umd_policy::REG_SWITCH_ON ? 1u : 0u;
   return 1;
}

/* OpenAdapter 里读一次。只读 REG_DWORD：值不是 4 字节、类型与请求不符、值不
 * 存在都按没设处理。读不到不影响打开适配器——这是开关，读不到时回到三处文件
 * 来源。
 *
 * 键选适配器键而非服务键：适配器键是系统按设备实例给的，来宾里也有这一个；
 * 服务键的 Parameters 在来宾里读到的可能是宿主服务安装时的副本 [推断：未上板
 * 确认哪一个读得到，上板用这一行的结果核对]。不翻译路径（QueryFlags 全 0）：
 * 读的是 4 字节的值，不是文件路径。 */
static d3d10umd_policy::RegSwitchRead
AdapterReadFl100Registry(const D3D10DDIARG_OPENADAPTER *pOpenData, const char *entry)
{
   const d3d10umd_policy::RegSwitchRead read =
      AdapterQueryRegistryDword(pOpenData->hRTAdapter.handle,
                                pOpenData->pAdapterCallbacks,
                                D3D10UMD_FL100_REG_VALUE_W, false);

   AdapterLogFl100Registry(read, entry);
   return read;
}

/* OpenAdapter 返回后由 GetSupportedVersions 再读一次。只在打开时拿到
 * D3DDDIERR_INVALIDHANDLE 时做：运行时把内核的 STATUS_OBJECT_NAME_NOT_FOUND
 *（0xC0000034，键里没有这个值）与 STATUS_INVALID_HANDLE 等失败都换成这个码，打开
 * 期间分不出是哪一种；值设了时进程第一次打开也收到它（开发板实测）。读到值就按它
 * 重判 fl101（DDI 版本表还没报，来得及）；仍是 INVALIDHANDLE 时按"键里没有这个值"
 * 写 not set，回到三处文件来源。每个适配器一次。运行时对同一个适配器的
 * GetSupportedVersions 不并发调用 [推断：适配器函数由运行时在打开与建设备的路径上
 * 依次调用]，所以这几个字段不加锁。 */
static bool
AdapterRereadFl100Registry(Adapter *pAdapter, const char *entry)
{
   d3d10umd_policy::RegSwitchRead read;

   if (pAdapter->fl100_reread_done ||
       pAdapter->fl100_registry_why != d3d10umd_policy::REG_SWITCH_WHY_INVALID_HANDLE)
      return false;
   pAdapter->fl100_reread_done = true;
   read = AdapterQueryRegistryDword((HANDLE)pAdapter->hRTAdapter,
                                    &pAdapter->AdapterCallbacks,
                                    D3D10UMD_FL100_REG_VALUE_W, true);
   AdapterLogFl100Registry(read, entry);
   pAdapter->fl100_registry = read.state;
   pAdapter->fl100_registry_why = read.why;
   /* 读到了值或确认没设之后，按四处来源重判一次。d3d10umd_fl101_enabled 只在
    * 答案变化时写 fl101 switch 行，所以这里不会多写一行相同的。 */
   pAdapter->fl101 = d3d10umd_fl101_enabled(pAdapter->fl100_registry, entry);
   return true;
}

/* 功能等级与屏种类一处求值（参考 [参考: ref/virtio-win-mesa/src/gallium/frontends/
 * d3d10umd/Adapter.cpp:250-280] 的打开适配器时一处求值）。读一次各开关与预核，
 * 结论存进 Adapter（State.h 的 Adapter::d3d11 等）；GetSupportedVersions、GetCaps
 * 与 CreateDevice 只读它。打开适配器时调一次；GetSupportedVersions 重读注册表、
 * 回退开关的答案可能变时再调一次。各开关的读取函数自己按采样口径写开关行；
 * 档位行由 GetCaps 的类型 130 按这里的结论写。 */
static void
AdapterDecideLevels(Adapter *pAdapter, const char *entry)
{
   pAdapter->d3d11 = d3d10umd_d3d11_enabled(pAdapter->fl100_registry, entry);
   pAdapter->fl11_test = d3d10umd_fl11_enabled(pAdapter->fl100_registry, entry);
   pAdapter->ddi_limit = (unsigned)d3d10umd_ddi_limit(entry);
   pAdapter->screen_kind = d3d10umd_screen_kind();
   pAdapter->rk_gs = d3d10umd_rk_gs_enabled();
   d3d10umd_fllevel_cap(&pAdapter->level_cap, &pAdapter->level_source);
   pAdapter->level = d3d10umd_flcheck::DecideLevels(
      pAdapter->fl11_test, d3d10umd_flcheck_precheck_highest(pAdapter->fl100_registry),
      pAdapter->level_cap);
}

/*
 * ----------------------------------------------------------------------
 *
 * OpenAdapterCommon --
 *
 *    Common code for OpenAdapter10 and OpenAdapter10_2
 *
 * ----------------------------------------------------------------------
 */


static HRESULT
OpenAdapterCommon(__inout D3D10DDIARG_OPENADAPTER *pOpenData,   // IN
                  bool fl101,                                    // IN
                  const d3d10umd_policy::RegSwitchRead &fl100_read,  // IN
                  const char *entry)                             // IN
{
#if 0
   if (numAdapters == 0) {
      memdbg_no = debug_memory_begin();
   }
#endif
   /* 0→1 = 本进程第一个适配器，注册分配日志的 provider。先注册
    * 再建适配器记录：计数一旦到 1 就必须已经注册，不然中途失败会让后面的打开者
    * 以为有人注册过。 */
   if (InterlockedIncrement(&numAdapters) == 1)
      pan_wddm_umdetw_register();

   Adapter *pAdaptor = (Adapter *)calloc(sizeof *pAdaptor, 1);
   if (!pAdaptor) {
      if (InterlockedDecrement(&numAdapters) == 0)
         pan_wddm_umdetw_unregister();
      return E_OUTOFMEMORY;
   }

   /* 每个 D3D 设备一个 screen，CreateDevice 时经 d3d10_create_device_screen
    *（Device.cpp）建。这里只记运行时的适配器身份（panfrost 屏的 kmod dev 建时
    * 要）；回调表存副本，不存运行时指针（它活多久文档没写）。 */
   pAdaptor->hRTAdapter = pOpenData->hRTAdapter.handle;
   if (pOpenData->pAdapterCallbacks)
      pAdaptor->AdapterCallbacks = *pOpenData->pAdapterCallbacks;
   pAdaptor->fl101 = fl101;
   pAdaptor->fl100_registry = fl100_read.state;
   pAdaptor->fl100_registry_why = fl100_read.why;
   pAdaptor->fl100_reread_done = false;
   AdapterDecideLevels(pAdaptor, entry);

   /* 本适配器是不是半虚拟化适配器。每次打开适配器枚举一遍、
    * 按 'QKGR' 认出本 GPU，再读它的 Paravirtualized 位；上板判据认 `pv adapter:`
    * 这一行的 0 / 1。一个都不是本驱动时按宿主处理，行里写原因。认出的那个适配器
    * 关句柄之前还查一次节点元数据，视频节点映射存进本适配器。 */
   AdapterPvScanAndLog(entry, pAdaptor);

   /* AFBC 主表面的内核报告：StartDevice 已把两个口的桌面窗口定好（第一个口的换窗
    * 也在那一笔里），这时问一次，建资源那一侧按它与环境变量合判（Resource.cpp）。
    * 重启 GPU 设备后 dwm 重新打开适配器会再取一次。 */
   AdapterQueryAfbcScanout(pOpenData->hRTAdapter.handle, pOpenData->pAdapterCallbacks);

   pOpenData->hAdapter.pDrvPrivate = pAdaptor;

   pOpenData->pAdapterFuncs->pfnCalcPrivateDeviceSize = CalcPrivateDeviceSize;
   pOpenData->pAdapterFuncs->pfnCreateDevice = CreateDevice;
   pOpenData->pAdapterFuncs->pfnCloseAdapter = CloseAdapter;

   return S_OK;
}


/*
 * ----------------------------------------------------------------------
 *
 * OpenAdapter10 --
 *
 *    The OpenAdapter10 function creates a graphics adapter object
 *    that is referenced in subsequent calls.
 *
 * ----------------------------------------------------------------------
 */


EXTERN_C HRESULT APIENTRY
OpenAdapter10(__inout D3D10DDIARG_OPENADAPTER *pOpenData)   // IN
{
   LOG_ENTRYPOINT();

   /* 记下运行时实际请求的接口与版本。 */
   DebugPrintf("%s: Interface=0x%08x Version=0x%08x\n",
               __func__, pOpenData->Interface, pOpenData->Version);

   /* 开关链从这里开始可以读适配器键（X3Smoke.h 的挂钩）：总开关、回退开关与
    * D3D11/FL/DDI 各开关在环境变量之后、旧版本的固定路径文件之前读它。 */
   d3d10umd_set_adapter_reg_query(d3d10umd_query_adapter_reg_dword,
                                  pOpenData->hRTAdapter.handle,
                                  pOpenData->pAdapterCallbacks);

   /* 只允许名单内的进程打开本适配器；其余进程回退到 WARP，不在软件屏的驱动上
    * 崩溃。 */
   if (!d3d10umd_process_allowed(__func__)) {
      return E_FAIL;
   }

   /* 10.1 接口只在回退开关关着时收
    * 先读注册表那一路，开关链里它在三处文件来源之后 */
   const d3d10umd_policy::RegSwitchRead fl100_read =
      AdapterReadFl100Registry(pOpenData, __func__);
   const bool fl101 = d3d10umd_fl101_enabled(fl100_read.state, __func__);

   /*
    * This is checked here and not on the common code because MSDN docs
    * state that it should be ignored on OpenAdapter10_2.
    */
   bool ok = false;
   switch (pOpenData->Interface) {
   case D3D10_0_DDI_INTERFACE_VERSION:
   case D3D10_0_x_DDI_INTERFACE_VERSION:
   case D3D10_0_7_DDI_INTERFACE_VERSION:
      ok = true;
      break;
#if SUPPORT_D3D10_1
   case D3D10_1_DDI_INTERFACE_VERSION:
   case D3D10_1_x_DDI_INTERFACE_VERSION:
   case D3D10_1_7_DDI_INTERFACE_VERSION:
      ok = fl101;
      break;
#endif
#if SUPPORT_D3D11
   case D3D11_0_DDI_INTERFACE_VERSION:
   case D3D11_0_7_DDI_INTERFACE_VERSION:
      ok = true;
      break;
#endif
   default:
      break;
   }
   if (!ok) {
      DebugPrintf("%s: REJECT Interface=0x%08x Version=0x%08x "
                  "(SUPPORTED: D3D10_0/x/7%s)\n",
                  __func__, pOpenData->Interface, pOpenData->Version,
                  fl101 ? " + D3D10_1/x/7" : " only, fl101 switch off");
      return E_FAIL;
   }
   DebugPrintf("%s: ACCEPT Interface=0x%08x\n",
               __func__, pOpenData->Interface);

   return OpenAdapterCommon(pOpenData, fl101, fl100_read, __func__);
}


/* 前 3 项 = 10.0 DDI（回退开关开着时只报这些），
 * 后 3 项 = 10.1 DDI。D3D11 运行时按报的最高 DDI 定特性级别：10.0 → FL 10_0，
 * 10.1 → FL 10_1；CreateDevice 拿到的 Interface 是它选中的那一项（Win7+ 运行时
 * 用 _7 那项：开发板 10.0 时是 0x000a0009 = D3D10_0_7）。
 * 这张表在 UmdPolicy 的纯函数 SupportedDDIVersions 里（单测逐项
 * 核过，值对 WDK 头的 static_assert 在本文件开头）：开关 RK_UMD_D3D11 打开时
 * 在 10.1 之后追加 D3D11.1 一项，运行时按最高项走 11.1 接口。11.0 的两个接口
 * 不报：只实现 11.1 的设备函数表（UmdPolicy.h 的 DdiInterfaceIsPre11_1）。 */


/*
 * ----------------------------------------------------------------------
 *
 * GetSupportedVersions --
 *
 *    Return a list of interface versions supported by the graphics
 *    adapter.
 *
 * ----------------------------------------------------------------------
 */

static HRESULT APIENTRY
GetSupportedVersions(D3D10DDI_HADAPTER hAdapter,
                     UINT32 *puEntries,
                     UINT64 *pSupportedDDIInterfaceVersions)
{
   LOG_ENTRYPOINT();

   /* 回退开关开着（Adapter::fl101 = false）只报 10.0 那几项。
    * D3D11.1 开关开着（且回退开关没开）再追加 11.1 一项。
    * OpenAdapter 里注册表那一路返回 INVALIDHANDLE（值不存在或此时读不到）时，这里
    * 是运行时收下适配器后的第一次回调，再读一次并重判 fl101。 */
   Adapter *pAdapter = CastAdapter(hAdapter);

   if (AdapterRereadFl100Registry(pAdapter, __func__))
      AdapterDecideLevels(pAdapter, __func__);
   /* 接口档来自 RK_UMD_DDI 与两处关闭文件（缺省 26，报 12 项；关闭开关命中时
    * 回到 111 的 7 项；）。容量是上限 12 项（7 项
    * 加 1.3～2.6 五项）。 */
   unsigned long long versions[12];
   const unsigned count = d3d10umd_policy::SupportedDDIVersions(
      pAdapter->fl101, pAdapter->d3d11, (d3d10umd_policy::DdiLimit)pAdapter->ddi_limit,
      versions);

   DebugPrintf("%s: reporting %u versions\n", __func__, count);
   for (unsigned i = 0; i < count; ++i) {
      DebugPrintf("%s:   [%u] 0x%016llx\n",
                  __func__, i,
                  (unsigned long long)versions[i]);
   }

   if (pSupportedDDIInterfaceVersions && *puEntries < count) {
      return E_OUTOFMEMORY;
   }

   *puEntries = count;

   if (pSupportedDDIInterfaceVersions) {
      memcpy(pSupportedDDIInterfaceVersions,
             versions,
             count * sizeof versions[0]);
   }

   return S_OK;
}


/*
 * ----------------------------------------------------------------------
 *
 * GetCaps --
 *
 *    Return the capabilities of the graphics adapter.
 *
 * ----------------------------------------------------------------------
 */

static HRESULT APIENTRY
GetCaps(D3D10DDI_HADAPTER hAdapter,
        const D3D10_2DDIARG_GETCAPS *pData)
{
   LOG_ENTRYPOINT();

   DebugPrintf("%s: Type=%u DataSize=%u\n", __func__, pData->Type, pData->DataSize);

   memset(pData->pData, 0, pData->DataSize);

   /* D3D11DDICAPS_3DPIPELINESUPPORT（Type 130，开发板运行时每次
    * OpenAdapter10_2 都问，DataSize = 4）报 10_0 | 10_1；回退开关开着时返回 0。
    * 返回 0 也建得出 FL 10_0 设备：运行时对只报 10.x DDI 的驱动按 DDI
    * 版本定级 [推断]。
    * D3D11.1 开关本身不改这个值——它只决定报不报 11.x 的 DDI 接口；功能等级由下面的最高档与 130 的位决定。
    * D11：第二段起缺省不再只报
    * 10_1。报告的最高档 = min(11_1, 两个关闭开关给的上限, 预核结论)；预核结论由
    * FlLimitCheck.h 的 PrecheckHighest 给出，回退开关与 D3D11.1 接口关闭在里面最
    * 优先。功能等级测试开关 RK_UMD_FL11=1 仍照报到 11_1，预核与整套核对只写
    * 日志、不拒；关闭开关的上限压着它。开关不设、预核只到 10_x（软件屏、几何
    * 着色器关、回退开关）时仍只报 10_1（0x3）。
    * 档位行写最高档、来源（关闭开关的那一处或测试开关）与预核结论，限频同其它
    * 开关行（前 3 次全写，之后按采样口径，结论或来源变了必写）。 */
   if (pData->Type == D3D11DDICAPS_3DPIPELINESUPPORT &&
       pData->DataSize >= sizeof(D3D11DDI_3DPIPELINESUPPORT_CAPS)) {
      D3D11DDI_3DPIPELINESUPPORT_CAPS *caps =
         (D3D11DDI_3DPIPELINESUPPORT_CAPS *)pData->pData;
      const Adapter *pAdapter = CastAdapter(hAdapter);
      const d3d10umd_flcheck::LevelDecision &l = pAdapter->level;
      const bool fl11_test = pAdapter->fl11_test;
      const unsigned precheck = l.precheck;
      const unsigned switch_source = pAdapter->level_source;
      const d3d10umd_flcheck::Mode mode = l.mode;
      const unsigned highest = l.highest;

      if (mode == d3d10umd_flcheck::MODE_TEST &&
          precheck < d3d10umd_flcheck::LEVEL_11_1) {
         static unsigned log_cnt;

         if (d3d10umd_log_slot(&log_cnt)) {
            DebugPrintf("%s: flcheck precheck: highest FL %s; the test "
                        "switch reports 11_1 anyway\n", __func__,
                        d3d10umd_policy::Fl3DPipelineLevelName(precheck));
         }
      }
      /* 报到的档取适配器的结论（FlLimitCheck.h 的 DecideLevels）；PipelineSupportCaps
       * 编码（10_0 与 10_1 恒报，回退开关开着时整组返回 0）。类型 129 与 136 用同一个
       * 结论。 */
      const unsigned reported = l.reported;
      caps->Caps = d3d10umd_policy::PipelineSupportCaps(pAdapter->fl101, reported);
      DebugPrintf("%s: 3DPIPELINESUPPORT Caps=0x%x\n", __func__, caps->Caps);

      {
         static LONG last = -1;   /* -1 = 还没判过；之后是上次的编码 */
         static unsigned log_cnt;
         const LONG now = (LONG)((mode << 12) | (highest << 8) | switch_source);
         const LONG prev = InterlockedExchange(&last, now);

         if (prev != now || d3d10umd_log_slot(&log_cnt)) {
            DebugPrintf("%s: fl level: highest %s (%u) (source %s, precheck "
                        "%s, test switch %s)%s\n", __func__,
                        d3d10umd_policy::Fl3DPipelineLevelName(highest), highest,
                        d3d10umd_fllevel_source_name(switch_source, fl11_test),
                        d3d10umd_policy::Fl3DPipelineLevelName(precheck),
                        fl11_test ? "on" : "off",
                        prev >= 0 && prev != now ? " [changed]" : "");
         }
      }
   }

   /* 开关 RK_UMD_D3D11 打开时，11.1 新增的能力类型按 UmdPolicy 的
    * 纯函数 D3D11CapsAnswer 答（应答的值与理由见那里）；开关关着或类型不在表内
    * 不进这里，出参保持上面 memset 的全 0。DataSize
    * 放不下应答时不写（同上面 130 的写法），返回 S_OK。
    * D11：129（D3D11DDICAPS_SHADER）的计算位按第二段的决定答——报告
    * 的最高档到 11_0 及以上时报（测试开关、缺省模式下 11_x 两档都算），只报
    * 10_x 时仍全 0。运行时拿这一位核 11_0 与 11_1 档的计算
    * 支持（UmdPolicy.h 的 CAPS_SHADER_COMPUTE_4X）。136（WDDM 1.3 的 D3D11 选项）
    * 的平铺档用同一个判定，软件屏返回 0。 */
   {
      unsigned words[d3d10umd_policy::D3D11_CAPS_MAX_WORDS];
      unsigned nwords;
      const Adapter *pAdapter = CastAdapter(hAdapter);
      /* 129 的计算位（11_0 与 11_1 的设备都要这一位）与 136 的平铺档（平铺资源
       * Tier 1 从 11_0 起才有）都跟着报到的档；136 在软件屏上返回 0，pan10 仿真按硬件
       * 回答（UmdPolicy.h 的 ScreenKindAnswersAsHardware）。 */
      const bool fl11_caps = pAdapter->level.reported >= d3d10umd_flcheck::LEVEL_11_0;
      const bool software_screen = !d3d10umd_policy::ScreenKindAnswersAsHardware(
         (d3d10umd_policy::ScreenKind)pAdapter->screen_kind);

      if (d3d10umd_policy::D3D11CapsAnswer((unsigned)pData->Type,
                                           pAdapter->d3d11,
                                           fl11_caps,
                                           words, &nwords, software_screen) &&
          d3d10umd_policy::CapsAnswerFitsDataSize(pData->DataSize, nwords)) {
         memcpy(pData->pData, words, nwords * sizeof(unsigned));
         DebugPrintf("%s: D3D11.1 caps type=%u words=%u w0=0x%x w1=0x%x\n",
                     __func__, (unsigned)pData->Type, nwords, words[0],
                     nwords > 1 ? words[1] : 0);
      }
   }

   /* WDDM 2.0 起的类型（143～157）走纯函数 Wddm20CapsAnswer；154、156、157
    * （2.1 / 2.2 的纹理布局与 swizzle 查询）回全 0。
    * 类型 145 返回 UMA=TRUE、CacheCoherent=FALSE，类型 153 回
    * 40 位 GPU 虚拟地址上限。类型 152（D3D11_OPTIONS3）的
    * VPAndRTArrayIndexFromAnyShaderFeedingRasterizer 按屏能力回答：panfrost 在 v10
    * 且几何着色器模拟开着时报 16 个视口与 vs_layer_viewport、tes_layer_viewport，
    * 返回 TRUE；RK_GS=0 时屏只报 1 个视口、两项都不报，返回 FALSE 并写一行原因。
    * 软件屏同类型 136 返回 FALSE，pan10 仿真按硬件回答（UmdPolicy.h 的
    * VpRtIndexFromAnyShaderSupported）。
    * GetCaps 早于建设备、还没有屏，所以按 pan_screen.c 的同一个开关推出；本驱动
    * 只装在 RK3588（Mali-G610，v10）上，架构一项恒满足。运行时只在接口序号
    * 大于 7（2.1 起）或序号为 7（2.0）且构建号不小于 7 时询问这一项，本驱动报的
    * 2.0 是构建 9，判据见 UmdPolicy.h 的 VpRtIndexFromAnyShaderQueried。
    * 类型 155（着色器缓存）在运行时询问时返回 RequestRuntimeShaderCache = TRUE
    * ：询问判据是接口序号大于 9，或序号为 9 且构建号不小于
    * 2（RuntimeShaderCacheQueried），本驱动报的 2.2（构建 5）与 2.6 都满足。
    * 类型 156 必须返回 S_OK：运行时在接口 2.2 起的建设备里询问它，回错误码会把
    * 建设备判成失败（0x887a0020）；这里无论答不答都落到下面的 return S_OK，
    * 出参已按 DataSize 清零，全 0 即"没有设备相关布局、不支持标准交错"。 */
   if ((unsigned)pData->Type >= d3d10umd_policy::CAPS_TYPE_D3D11_OPTIONS2 &&
       (unsigned)pData->Type <= d3d10umd_policy::CAPS_TYPE_SWIZZLE_PATTERN_2_2 &&
       CastAdapter(hAdapter)->ddi_limit >= (unsigned)d3d10umd_policy::DDI_LIMIT_20 &&
       CastAdapter(hAdapter)->d3d11) {
      const d3d10umd_policy::DdiLimit limit =
         (d3d10umd_policy::DdiLimit)CastAdapter(hAdapter)->ddi_limit;
      const bool runtime_shader_cache =
         d3d10umd_policy::RuntimeShaderCacheQueried(
            d3d10umd_policy::DdiLimitVersion(limit));
      const Adapter *pAdapter = CastAdapter(hAdapter);
      const d3d10umd_policy::ScreenKind screen_kind =
         (d3d10umd_policy::ScreenKind)pAdapter->screen_kind;
      const bool vp_rt_any = d3d10umd_policy::VpRtIndexFromAnyShaderSupported(
         pAdapter->rk_gs, screen_kind);
      unsigned words[d3d10umd_policy::WDDM20_CAPS_MAX_WORDS] = {0, 0};
      unsigned nwords;

      if ((unsigned)pData->Type == d3d10umd_policy::CAPS_TYPE_D3D11_OPTIONS3 &&
          !vp_rt_any) {
         static LONG logged;

         if (InterlockedExchange(&logged, 1) == 0) {
            DebugPrintf("%s: caps type=152 VPAndRTArrayIndexFromAnyShader"
                        "FeedingRasterizer=FALSE: %s (logged once per "
                        "process)\n", __func__,
                        !d3d10umd_policy::ScreenKindAnswersAsHardware(screen_kind)
                           ? "software screen (RK_D3D10_SW=1), answered like "
                             "caps type 136"
                           : "RK_GS=0 turns geometry emulation off, the screen "
                             "then reports 1 viewport and no "
                             "vs_layer_viewport/tes_layer_viewport");
         }
      }
      if (d3d10umd_policy::Wddm20CapsAnswer((unsigned)pData->Type,
                                            pData->DataSize,
                                            runtime_shader_cache, vp_rt_any,
                                            words, &nwords)) {
         if (nwords != 0)
            memcpy(pData->pData, words, nwords * sizeof(unsigned));
         DebugPrintf("%s: WDDM 2.0 caps type=%u DataSize=%u words=%u "
                     "w0=0x%x w1=0x%x\n",
                     __func__, (unsigned)pData->Type, pData->DataSize,
                     nwords, words[0], words[1]);
      }
   }
   return S_OK;
}


/*
 * ----------------------------------------------------------------------
 *
 * OpenAdapter10_2 --
 *
 *    The OpenAdapter10_2 function creates a graphics adapter object
 *    that is referenced in subsequent calls.
 *
 * ----------------------------------------------------------------------
 */


EXTERN_C HRESULT APIENTRY
OpenAdapter10_2(__inout D3D10DDIARG_OPENADAPTER *pOpenData)   // IN
{
   LOG_ENTRYPOINT();

   /* MSDN 说明这里忽略 Interface，仅记下收到的值。 */
   DebugPrintf("%s: Interface=0x%08x Version=0x%08x\n",
               __func__, pOpenData->Interface, pOpenData->Version);

   /* 开关链读适配器键的挂钩，同 OpenAdapter10。 */
   d3d10umd_set_adapter_reg_query(d3d10umd_query_adapter_reg_dword,
                                  pOpenData->hRTAdapter.handle,
                                  pOpenData->pAdapterCallbacks);

   /* 按进程的允许名单，同 OpenAdapter10。 */
   if (!d3d10umd_process_allowed(__func__)) {
      return E_FAIL;
   }

   /* GetSupportedVersions 报不报 10.1 由这次读到的开关定
    * 先读注册表那一路，开关链里它在三处文件来源之后 */
   const d3d10umd_policy::RegSwitchRead fl100_read =
      AdapterReadFl100Registry(pOpenData, __func__);
   HRESULT hr = OpenAdapterCommon(pOpenData,
                                  d3d10umd_fl101_enabled(fl100_read.state, __func__),
                                  fl100_read, __func__);

   if (SUCCEEDED(hr)) {
      pOpenData->pAdapterFuncs_2->pfnGetSupportedVersions = GetSupportedVersions;
      pOpenData->pAdapterFuncs_2->pfnGetCaps = GetCaps;
   }

   DebugPrintf("%s: %s hr=0x%08lx\n", __func__,
               SUCCEEDED(hr) ? "ACCEPT" : "REJECT", (unsigned long)hr);

   return hr;
}


/*
 * ----------------------------------------------------------------------
 *
 * CloseAdapter --
 *
 *    The CloseAdapter function releases resources for a
 *    graphics adapter object.
 *
 * ----------------------------------------------------------------------
 */

HRESULT APIENTRY
CloseAdapter(D3D10DDI_HADAPTER hAdapter)  // IN
{
   LOG_ENTRYPOINT();

   /* 屏归各 Device（CreateDevice 建 / DestroyDevice 毁），
    * 这里只拆适配器记录。 */
   Adapter *pAdapter = CastAdapter(hAdapter);
   free(pAdapter);

   /* 1→0 = 本进程最后一个适配器关掉了，注销分配日志的 provider。
    * 注销只关开关与句柄，登记表照旧维护到各 BO 释放（会话在这里看到停点）。 */
   if (InterlockedDecrement(&numAdapters) == 0)
      pan_wddm_umdetw_unregister();
#if 0
   if (numAdapters == 0) {
      debug_memory_end(memdbg_no);
   }
#endif

   return S_OK;
}
