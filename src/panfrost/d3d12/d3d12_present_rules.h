/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 呈现、DXGI 参数与可显示资源的纯函数（模块文档
 * rk3588gpu-win/docs/d3d12/present/ 的 dxgi-ddi/ 与 displayable/）。
 *
 * DXGI 表里按固定值回答的入口的取值、显示模式与驻留的判定、让出与收回的优先级
 * 与参数换算，翻页呈现（pfnPresent）的面与出参的判定、同步间隔与撕裂标志的取值
 * 核对，多平面叠加的能力折算与格式表，交换链缓冲的可显示判定与建法计划，以及这份
 * 计划能不能作直接翻转的候选都不做系统调用、不读模块状态，只用参数计算结果，全收
 * 在本头文件（header-only，static inline）。入口的实现使用本头文件，单测直接
 * include 本文件逐个输入取值。
 *
 * 依赖 D3D12 DDI 头与主仓库的共享契约头：前者经 d3d12_adapter.h 一并引入
 * windows.h、NTSTATUS、四个 const 守卫与 dxgiddi.h 的参数结构，后者是
 * rk3588gpu_wddm.h（RKG_SURF_PRIV、RKG_ALLOC_PRIV_F_*）与 surfdesc.h
 * （RkgSurfValidate、RkgSurfAfbcSize、RkgSurfDxgiToD3dddi）。表面描述的自核用
 * 内核核对的同一份 RkgSurfValidate。能扫描的格式、dwm 的直接翻转询问与多平面
 * 能力的折算是与 D3D 用户态驱动共用的显示规则，取自 kmod 目录的
 * pan_wddm_display.h，本文件不另写一份。本文件不写日志。
 *
 * 文档：D12-PRES
 */

#ifndef D3D12_PRESENT_RULES_H
#define D3D12_PRESENT_RULES_H

#include "d3d12_adapter.h"
#include "d3d12_format.h"
#include "d3d12_tcopy_rules.h"
#include "rk3588gpu_wddm.h"
#include "surfdesc.h"

#include "util/format/u_format.h"

#include "../win32_umd_common/pan_wddm_display.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* 伽马曲线的控制点数：DXGI_1 的斜坡是 1025 个点，含 0 与 1 两个端点。系统的
 * DXGI_GAMMA_CONTROL_CAPABILITIES 里控制点数组就这个容量，d3d12_dxgi.c 在编译期
 * 核对两者相等。 */
#define D3D12_PRESENT_GAMMA_CONTROL_POINTS 1025

/* 位置的分母是区间数 1024，不是点数：第 i 个控制点的横坐标是 i/1024，末点才
 * 正好落在 1.0 上。 */
#define D3D12_PRESENT_GAMMA_POSITION_INTERVALS \
   (D3D12_PRESENT_GAMMA_CONTROL_POINTS - 1)

/* pfnGetGammaCaps 报的四个标量。取值与 D3D 用户态驱动相同：两边报的是同一个
 * DXGI_1 斜坡，内核的伽马表是 1024 项 10 位表，相邻两个控制点之间的一段对应表
 * 里的一项。 */
struct d3d12_present_gamma_caps {
   bool scale_and_offset_supported;
   float min_converted_value;
   float max_converted_value;
   unsigned num_control_points;
};

static inline struct d3d12_present_gamma_caps
d3d12_present_gamma_caps(void)
{
   struct d3d12_present_gamma_caps caps;

   /* 斜坡带 Scale 与 Offset，内核换算时先作用在输入上再查曲线，因此报支持。 */
   caps.scale_and_offset_supported = true;
   /* 换算后的取值范围 [0, 1]，对应 10 位表项的满量程。 */
   caps.min_converted_value = 0.0f;
   caps.max_converted_value = 1.0f;
   caps.num_control_points = D3D12_PRESENT_GAMMA_CONTROL_POINTS;
   return caps;
}

/* 第 index 个控制点的横坐标：index/1024。超出 0～1024 的取值由调用方拦住。 */
static inline float
d3d12_present_gamma_position(unsigned index)
{
   return (float)index / (float)D3D12_PRESENT_GAMMA_POSITION_INTERVALS;
}

/* 填位置表，返回写入的点数。容量不够 1025 项时一项也不写并返回 0：这样点数
 * 改大之后不会越界写系统的固定数组。 */
static inline unsigned
d3d12_present_gamma_fill_positions(float *positions, unsigned capacity)
{
   unsigned i;

   if (positions == NULL || capacity < D3D12_PRESENT_GAMMA_CONTROL_POINTS)
      return 0;
   for (i = 0; i < D3D12_PRESENT_GAMMA_CONTROL_POINTS; i++)
      positions[i] = d3d12_present_gamma_position(i);
   return D3D12_PRESENT_GAMMA_CONTROL_POINTS;
}

/* pfnCheckPresentDurationSupport 的回答。自定义呈现时长（LUID 交替刷新一类）的
 * 答案在 GPU 内核驱动：内核按显示源回两个最接近的可达时长与原因码，本驱动只转发。
 * 内核拿不到回答时（Escape 发不出或被拒）两个最接近的时长都写 0——运行时的约定是
 * 两个值都为 0 时按不支持处理、走常规的 Present [SDK: um/dxgiddi.h]。 */
struct d3d12_present_duration_reply {
   /* Escape 发出且内核收下；假时下面三项不看，原因用 channel_reason。 */
   bool ok;
   uint32_t closest_smaller;
   uint32_t closest_larger;
   /* 内核的原因码（driver/dispout_vrr.h 的 RKG_PDUR_REASON_*，0 = 支持）。 */
   uint32_t reason;
   /* ok 为假时的原因串（调用点给静态串）：发不出、被拒、没有 kmod 设备、设备已
    * 移除。ok 为真时不看。 */
   const char *channel_reason;
};

struct d3d12_present_duration_answer {
   bool supported;
   uint32_t closest_smaller;
   uint32_t closest_larger;
   uint32_t reason;
   const char *reason_name;
};

/* 原因码的英文名。数值与名称照内核 driver/dispout_vrr.h 的 RKG_PDUR_REASON_* 与
 * driver/dispout_vrr_calc.c 的 RkgVrrCalcPdurReasonName（用户态不引内核头，这里是
 * 同值镜像）；不认识的值回 "unknown"。 */
static inline const char *
d3d12_present_duration_reason_name(uint32_t reason)
{
   switch (reason) {
   case 0u: return "ok";
   case 1u: return "duration max";
   case 2u: return "target not capable";
   case 3u: return "clone timings differ";
   case 4u: return "no nominal timing";
   case 5u: return "no reachable duration";
   default: return "unknown";
   }
}

static inline struct d3d12_present_duration_answer
d3d12_present_duration_support(const struct d3d12_present_duration_reply *reply)
{
   struct d3d12_present_duration_answer answer;

   if (reply != NULL && reply->ok) {
      answer.closest_smaller = reply->closest_smaller;
      answer.closest_larger = reply->closest_larger;
      answer.reason = reply->reason;
      /* 两个回答都为 0 时原因码说明为什么（例如链路不支持可变刷新率）。 */
      answer.supported = reply->reason == 0u && reply->closest_smaller != 0u &&
                         reply->closest_larger != 0u;
   } else {
      answer.closest_smaller = 0;
      answer.closest_larger = 0;
      answer.reason = 0;
      answer.supported = false;
      answer.reason_name = (reply != NULL && reply->channel_reason != NULL)
                              ? reply->channel_reason
                              : "escape failed";
      return answer;
   }
   answer.reason_name = d3d12_present_duration_reason_name(answer.reason);
   return answer;
}

/* pfnTrimResidencySet 的 TrimFlags 三个位：位 0 PeriodicTrim、位 1
 * RestartPeriodicTrim、位 2 TrimToBudget，其余 29 位保留。本驱动没有驻留集，
 * 三位都只进日志、不改任何状态；保留位非零时照样收下，取值写进日志。 */
struct d3d12_present_trim_flags {
   bool periodic_trim;
   bool restart_periodic_trim;
   bool trim_to_budget;
   unsigned reserved_bits;
};

static inline struct d3d12_present_trim_flags
d3d12_present_trim_flags(uint32_t value)
{
   struct d3d12_present_trim_flags flags;

   flags.periodic_trim = (value & 0x1u) != 0;
   flags.restart_periodic_trim = (value & 0x2u) != 0;
   flags.trim_to_budget = (value & 0x4u) != 0;
   flags.reserved_bits = (unsigned)(value >> 3);
   return flags;
}

/* ---- 显示模式、优先级与驻留 --------------------------------------------- */

/* pfnSetDisplayMode 收下的条件，照 D3D 用户态驱动 _SetDisplayMode：资源须是可
 * 显示资源（pfnCreateHeapAndResource 按可显示计划建出的交换链缓冲），所在堆有
 * 核心层分配句柄可以交给 dxgkrnl，子资源为 0。一个资源只有一个分配，子资源 0
 * 就是它；其它子资源没有独立的分配句柄，同样拒绝。
 *
 * 拒绝的码分两类：调用错误（资源为空、对象没有建出）返回 E_INVALIDARG；这条路径
 * 上没有可扫描的分配（不是可显示资源、堆没有分配句柄、子资源不为 0）回
 * DXGI_DDI_ERR_UNSUPPORTED。与 D3D 用户态驱动同名分支的取舍一致：资源为空回
 * E_INVALIDARG，取不到分配句柄与子资源不为 0 返回 DXGI_DDI_ERR_UNSUPPORTED。 */
enum d3d12_present_display_mode_reject {
   D3D12_PRESENT_DISPLAY_MODE_OK = 0,
   /* hResource 为空。 */
   D3D12_PRESENT_DISPLAY_MODE_REJECT_NULL_RESOURCE,
   /* 资源对象没有建出（私有内存全零）。 */
   D3D12_PRESENT_DISPLAY_MODE_REJECT_NOT_CREATED,
   /* 资源建出了但不是可显示资源，没有可扫描的分配。 */
   D3D12_PRESENT_DISPLAY_MODE_REJECT_NOT_DISPLAYABLE,
   /* 可显示资源，但所在堆没有核心层分配句柄。 */
   D3D12_PRESENT_DISPLAY_MODE_REJECT_NO_ALLOCATION,
   /* 子资源不为 0。 */
   D3D12_PRESENT_DISPLAY_MODE_REJECT_SUBRESOURCE,
};

struct d3d12_present_display_mode_check {
   enum d3d12_present_display_mode_reject reason;
   HRESULT hr;
   /* 通过时可以交给 pfnSetDisplayModeCb 的分配句柄；拒绝时为 0。 */
   D3DKMT_HANDLE allocation;
};

static inline const char *
d3d12_present_display_mode_reason_name(
   enum d3d12_present_display_mode_reject reason)
{
   switch (reason) {
   case D3D12_PRESENT_DISPLAY_MODE_OK:
      return "ok";
   case D3D12_PRESENT_DISPLAY_MODE_REJECT_NULL_RESOURCE:
      return "null resource";
   case D3D12_PRESENT_DISPLAY_MODE_REJECT_NOT_CREATED:
      return "resource not created";
   case D3D12_PRESENT_DISPLAY_MODE_REJECT_NOT_DISPLAYABLE:
      return "not a displayable resource";
   case D3D12_PRESENT_DISPLAY_MODE_REJECT_NO_ALLOCATION:
      return "resource has no allocation";
   case D3D12_PRESENT_DISPLAY_MODE_REJECT_SUBRESOURCE:
      return "sub-resource index is not 0";
   }
   return "unknown";
}

/* 判定次序与上一条相同：资源为空 → 没有建出 → 不是可显示资源 → 堆没有分配句柄
 * → 子资源不为 0。created 为假时 allocation 与 displayable 都不看。 */
static inline struct d3d12_present_display_mode_check
d3d12_present_display_mode_check(UINT subresource, bool resource_present,
                                 bool resource_created, bool displayable,
                                 D3DKMT_HANDLE allocation)
{
   struct d3d12_present_display_mode_check check;

   check.allocation = 0;
   check.hr = S_OK;
   if (!resource_present) {
      check.reason = D3D12_PRESENT_DISPLAY_MODE_REJECT_NULL_RESOURCE;
      check.hr = E_INVALIDARG;
   } else if (!resource_created) {
      check.reason = D3D12_PRESENT_DISPLAY_MODE_REJECT_NOT_CREATED;
      check.hr = E_INVALIDARG;
   } else if (!displayable) {
      check.reason = D3D12_PRESENT_DISPLAY_MODE_REJECT_NOT_DISPLAYABLE;
      check.hr = DXGI_DDI_ERR_UNSUPPORTED;
   } else if (allocation == 0) {
      check.reason = D3D12_PRESENT_DISPLAY_MODE_REJECT_NO_ALLOCATION;
      check.hr = DXGI_DDI_ERR_UNSUPPORTED;
   } else if (subresource != 0) {
      check.reason = D3D12_PRESENT_DISPLAY_MODE_REJECT_SUBRESOURCE;
      check.hr = DXGI_DDI_ERR_UNSUPPORTED;
   } else {
      check.reason = D3D12_PRESENT_DISPLAY_MODE_OK;
      check.allocation = allocation;
   }
   return check;
}

/* pfnQueryResourceResidency 的回答换算：pfnQueryResidencyCb 交回的
 * D3DDDI_RESIDENCYSTATUS 三个取值到 DXGI_DDI_RESIDENCY 的同名取值（1 在显存、
 * 2 在共享内存、3 不在）。表外取值让 known 为假，调用方写一行原因，并按"不在"
 * 回答：运行时据此把资源重新变成驻留，比回一个无效值更不容易让应用停住。 */
struct d3d12_present_residency_answer {
   DXGI_DDI_RESIDENCY status;
   bool known;
};

static inline struct d3d12_present_residency_answer
d3d12_present_residency_answer(D3DDDI_RESIDENCYSTATUS status)
{
   struct d3d12_present_residency_answer answer;

   answer.known = true;
   switch (status) {
   case D3DDDI_RESIDENCYSTATUS_RESIDENTINGPUMEMORY:
      answer.status = DXGI_DDI_RESIDENCY_FULLY_RESIDENT;
      break;
   case D3DDDI_RESIDENCYSTATUS_RESIDENTINSHAREDMEMORY:
      answer.status = DXGI_DDI_RESIDENCY_RESIDENT_IN_SHARED_MEMORY;
      break;
   case D3DDDI_RESIDENCYSTATUS_NOTRESIDENT:
      answer.status = DXGI_DDI_RESIDENCY_EVICTED_TO_DISK;
      break;
   default:
      answer.status = DXGI_DDI_RESIDENCY_EVICTED_TO_DISK;
      answer.known = false;
      break;
   }
   return answer;
}

/* pfnSetResourcePriority 的优先级不改写：DXGI 交来的值原样交给 pfnSetPriorityCb
 * 的 pPriorities，不夹取、不换算。两边是同一组数：IDXGIResource 的
 * DXGI_RESOURCE_PRIORITY_MINIMUM/LOW/NORMAL/HIGH/MAXIMUM（shared/dxgi.h）
 * 与分配优先级 D3DDDI_ALLOCATIONPRIORITY_* （shared/d3dukmdt.h）都是
 * 0x28000000、0x50000000、0x78000000、0xA0000000、0xC8000000，因此原样转交即可；
 * 五档之间的值也是合法的优先级，同样原样交下。 */

/* ---- 让出与收回 --------------------------------------------------------- */

/* pfnOfferResources1 的 Flags（D3DDDI_OFFER_FLAGS）：位 0 AllowDecommit，其余
 * 31 位保留。AllowDecommit 让 VidMm 丢掉分配的内容、把提交退回未提交状态；本驱动
 * 的让出经运行时的核心层回调（d3d12_residency_offer），让出的是 BO 的 CPU 映射与
 * 驻留记账，没有把提交退回未提交状态这一步，因此这一位只进日志、不改做法。保留位
 * 非零时照样收下：头文件把他位标为保留，但没有依据说明运行时不会置位，拒绝会改变
 * 运行的路径。 */
struct d3d12_present_offer_flags {
   bool allow_decommit;
   unsigned reserved_bits;
};

static inline struct d3d12_present_offer_flags
d3d12_present_offer_flags(uint32_t value)
{
   struct d3d12_present_offer_flags flags;

   flags.allow_decommit = (value & 0x1u) != 0;
   flags.reserved_bits = (unsigned)(value >> 1);
   return flags;
}

/* DXGI 的让出参数换成设备核心表 pfnOfferResources 的参数。资源数组由调用方照原样
 * 换成资源对象的数组（入口在 d3d12_dxgi.c，本头文件不读对象），这里只把资源数、
 * 对象数组与优先级填进描述：两边都是 D3DDDI_OFFER_PRIORITY，不需要换算；优先级的
 * 取值范围由设备核心表的让出实现核对（d3d12_residency_offer_as）。 */
static inline D3D12DDIARG_OFFERRESOURCES
d3d12_present_offer_desc(UINT resources,
                         const D3D12DDI_HANDLE_AND_TYPE *objects,
                         D3DDDI_OFFER_PRIORITY priority)
{
   D3D12DDIARG_OFFERRESOURCES desc;

   desc.NumObjects = resources;
   desc.pObjects = objects;
   desc.Priority = priority;
   return desc;
}

/* pfnReclaimResources1 的结果：设备核心表的收回逐对象返回 BOOL（TRUE = 内容已
 * 丢弃），1.5 与 1.6.1 表要 D3DDDI_RECLAIM_RESULT。本驱动的分配都建在 VidMm 上、
 * 一直是已提交状态，NOT_COMMITTED 不会出现，因此只写 OK 与 DISCARDED 两个值。 */
static inline D3DDDI_RECLAIM_RESULT
d3d12_present_reclaim_result(BOOL discarded)
{
   return discarded ? D3DDDI_RECLAIM_RESULT_DISCARDED
                    : D3DDDI_RECLAIM_RESULT_OK;
}

/* ---- 可显示资源 --------------------------------------------------------- */

/* 可显示的格式：DXGI 翻页模型交换链的四种缓冲格式，连同能转换出的 _SRGB
 * 视图。R16G16B16A16_FLOAT 与 R10G10B10A2_UNORM 没有 _SRGB 变体，表里
 * 因此是六个格式。数值取内核共享头 surfdesc.h 的 RKG_DXGI_*（同 dxgiformat.h），
 * 打开缓冲的 D3D 用户态驱动按同一组数值判可显示。B8G8R8X8（88）与它的 _SRGB
 * 视图不在表里：D3D 用户态驱动能按 AFBC 建它们，但 D3D12 的翻页模型交换链没有
 * 这两个缓冲格式。 */
#define D3D12_DISPLAYABLE_FORMAT_R16G16B16A16_FLOAT  RKG_DXGI_R16G16B16A16_FLOAT
#define D3D12_DISPLAYABLE_FORMAT_R10G10B10A2_UNORM   RKG_DXGI_R10G10B10A2_UNORM
#define D3D12_DISPLAYABLE_FORMAT_R8G8B8A8_UNORM      RKG_DXGI_R8G8B8A8_UNORM
#define D3D12_DISPLAYABLE_FORMAT_R8G8B8A8_UNORM_SRGB RKG_DXGI_R8G8B8A8_UNORM_SRGB
#define D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM      RKG_DXGI_B8G8R8A8_UNORM
#define D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM_SRGB RKG_DXGI_B8G8R8A8_UNORM_SRGB

/* D3D10 DDI 的绑定与杂项位（d3d10umddi.h 的 D3D10_DDI_BIND_* 与
 * D3D10_DDI_RESOURCE_MISC_*）。D3D12 的资源标志换成这几位写进
 * RKG_SURF_PRIV.BindFlags 与 .MiscFlags：dwm 由 D3D 用户态驱动按同一份位还原
 * 资源，位不对时打开缓冲被拒。 */
#define D3D12_DISPLAYABLE_BIND_SHADER_RESOURCE     0x00000008u
#define D3D12_DISPLAYABLE_BIND_RENDER_TARGET       0x00000020u
#define D3D12_DISPLAYABLE_BIND_PRESENT             0x00000080u
#define D3D12_DISPLAYABLE_BIND_UNORDERED_ACCESS    0x00000100u
#define D3D12_DISPLAYABLE_MISC_SHARED              0x00000002u
#define D3D12_DISPLAYABLE_MISC_DISPLAYABLE_SURFACE 0x00020000u

/* 开关 RK_D3D12_DISPLAYABLE 的四个档位。档位只改建法，不改判定与格式表。 */
enum d3d12_displayable_mode {
   /* 缺省：8 位与 10 位扫描格式写 F_DISPLAYABLE|F_NO_CPU_VISIBLE（0x21），
    * 内核只把分配放进第 2 段、不报 CpuVisible；R16G16B16A16_FLOAT 写 0。另置分配
    * 的 PRIMARY 标志，VidPnSourceId 写 0：dxgkrnl 只给带这一位的共享交换链缓冲置
    * "直接翻转主表面"内部位，没有它时 dwm 不固定缓冲，直接翻转与叠加平面都进不去
    * （模块文档 direct-flip/platform.md）。 */
   D3D12_DISPLAYABLE_MODE_PRIMARY = 0,
   /* 同缺省，但不置分配的 PRIMARY 标志：作对照。 */
   D3D12_DISPLAYABLE_MODE_SEG2,
   /* 私有标志一律 0、不置 PRIMARY 标志：分配按普通共享建，作对照。 */
   D3D12_DISPLAYABLE_MODE_PLAIN,
   /* 一律按线性建，私有标志与 PRIMARY 标志同 seg2：作 AFBC 与线性的对照。 */
   D3D12_DISPLAYABLE_MODE_LINEAR,
};

/* 档位的解析结果。未设环境变量按 primary 且算认识；值不认识时按 primary 并令
 * known 为 0，调用方据此写一行原因。 */
struct d3d12_displayable_mode_choice {
   enum d3d12_displayable_mode mode;
   int known;
};

static inline const char *
d3d12_displayable_mode_name(enum d3d12_displayable_mode mode)
{
   switch (mode) {
   case D3D12_DISPLAYABLE_MODE_SEG2: return "seg2";
   case D3D12_DISPLAYABLE_MODE_PLAIN: return "plain";
   case D3D12_DISPLAYABLE_MODE_LINEAR: return "linear";
   case D3D12_DISPLAYABLE_MODE_PRIMARY: break;
   }
   return "primary";
}

/* 环境串恰好是四个档位名之一才算认识（区分大小写，与 D3D 用户态驱动的档位
 * 解析同口径）。 */
static inline struct d3d12_displayable_mode_choice
d3d12_displayable_mode_for(const char *value)
{
   struct d3d12_displayable_mode_choice choice;

   choice.mode = D3D12_DISPLAYABLE_MODE_PRIMARY;
   choice.known = 1;
   if (value == NULL || strcmp(value, "primary") == 0)
      return choice;
   if (strcmp(value, "seg2") == 0) {
      choice.mode = D3D12_DISPLAYABLE_MODE_SEG2;
      return choice;
   }
   if (strcmp(value, "plain") == 0) {
      choice.mode = D3D12_DISPLAYABLE_MODE_PLAIN;
      return choice;
   }
   if (strcmp(value, "linear") == 0) {
      choice.mode = D3D12_DISPLAYABLE_MODE_LINEAR;
      return choice;
   }
   choice.known = 0;
   return choice;
}

/* 内核是否允许 AFBC 主表面：计划的一项输入。取数与 D3D 用户态驱动相同——打开
 * 适配器时经适配器私有信息的 VERSION 应答读一次，按进程记一个打包值：bit 40 =
 * 应答可用（回调成功且魔数是 'QKGR'），bit 39..32 = 应答头的 PayloadSize，
 * bit 31..0 = 硬件事实的 hw.flags（载荷不足 168 字节时为 0）。D3D12 没有 dwm 主
 * 表面（dwm 用 D3D 用户态驱动），可显示资源都是应用的交换链缓冲，规则是两个前端
 * 共用的 pan_wddm_afbc_app_kernel_allows：桌面窗口与每个有叠加池的口的第一层
 * 叠加窗口都要是 Cluster 窗口；内核没有报告叠加窗口一件（旧内核）时只看桌面窗口，
 * 。
 *
 * 与 D3D 用户态驱动的唯一不同：应答不可用（没人打开过适配器、回调失败或魔数不对）
 * 时 D3D12 按"不允许"建线性，并给出原因串。线性缓冲在任何窗口上都能扫描，取不到
 * 内核回答时选它不会建出扫不出来的主表面。 */
struct d3d12_displayable_afbc_input {
   /* 1：内核允许按 AFBC 建；0：按线性建，why 是原因串。 */
   int allowed;
   /* 1：应答可用；0：应答不可用（打包值 bit 40 为 0）。 */
   int kernel_read;
   /* 应答里的 hw.flags（日志用）。 */
   unsigned hw_flags;
   /* 不允许时的原因串（英文，写进日志行）；允许时为 NULL。 */
   const char *why;
};

/* 应答不可用时的原因串。 */
#define D3D12_DISPLAYABLE_AFBC_NOT_READ \
   "the kernel AFBC report was not read (no usable 'QKGR' answer to the adapter " \
   "private info query), displayable resources are created linear"

/* 由打包值算出计划的 AFBC 输入。纯函数。 */
static inline struct d3d12_displayable_afbc_input
d3d12_displayable_afbc_from_qai(unsigned long long packed)
{
   struct d3d12_displayable_afbc_input in;
   const bool qai_ok = (packed >> 40) != 0ull;
   const unsigned payload = (unsigned)((packed >> 32) & 0xFFull);

   in.hw_flags = (unsigned)(packed & 0xFFFFFFFFull);
   in.kernel_read = qai_ok ? 1 : 0;
   in.why = NULL;
   if (!qai_ok) {
      in.allowed = 0;
      in.why = D3D12_DISPLAYABLE_AFBC_NOT_READ;
      return in;
   }
   in.allowed =
      pan_wddm_afbc_app_kernel_allows(true, payload, in.hw_flags, &in.why)
         ? 1
         : 0;
   return in;
}

/* "内核允许 AFBC"的输入：应答可用，hw.flags 报 KNOWN 与 SCANOUT（开发板实测
 * 桌面都在 Cluster 窗口上时的报告）与 OVL_KNOWN、OVL_SCANOUT（每个有叠加池的口
 * 第一层叠加窗口都是 Cluster 窗口）。d3d12_displayable_plan 用它。 */
static inline struct d3d12_displayable_afbc_input
d3d12_displayable_afbc_allowed(void)
{
   struct d3d12_displayable_afbc_input in;

   in.allowed = 1;
   in.kernel_read = 1;
   in.hw_flags = PAN_WDDM_ADAPTER_HW_F_AFBC_KNOWN |
                 PAN_WDDM_ADAPTER_HW_F_AFBC_SCANOUT |
                 PAN_WDDM_ADAPTER_HW_F_AFBC_OVL_KNOWN |
                 PAN_WDDM_ADAPTER_HW_F_AFBC_OVL_SCANOUT;
   in.why = NULL;
   return in;
}

/* 计划的布局类别。 */
enum d3d12_displayable_layout {
   D3D12_DISPLAYABLE_LAYOUT_AFBC = 0,
   D3D12_DISPLAYABLE_LAYOUT_LINEAR,
};

static inline const char *
d3d12_displayable_layout_name(enum d3d12_displayable_layout layout)
{
   return layout == D3D12_DISPLAYABLE_LAYOUT_AFBC ? "afbc" : "linear";
}

/* 判定的结果原因。除 SURFACE 外都按第一个不合格的字段回答；SURFACE 是得出
 * 计划后 RkgSurfValidate 不过，原因串取自它。 */
enum d3d12_displayable_reject {
   D3D12_DISPLAYABLE_OK = 0,
   D3D12_DISPLAYABLE_REJECT_NO_HEAP,
   D3D12_DISPLAYABLE_REJECT_NOT_PRIMARY,
   D3D12_DISPLAYABLE_REJECT_HEAP_ONLY_PRIMARY,
   D3D12_DISPLAYABLE_REJECT_PRIMARY_BUFFER,
   D3D12_DISPLAYABLE_REJECT_NOT_TEXTURE2D,
   D3D12_DISPLAYABLE_REJECT_SIZE,
   D3D12_DISPLAYABLE_REJECT_MIP,
   D3D12_DISPLAYABLE_REJECT_ARRAY,
   D3D12_DISPLAYABLE_REJECT_SAMPLES,
   D3D12_DISPLAYABLE_REJECT_LAYOUT,
   D3D12_DISPLAYABLE_REJECT_FORMAT,
   D3D12_DISPLAYABLE_REJECT_SURFACE,
};

/* 拒绝的原因串（英文，直接写进日志行）。 */
static inline const char *
d3d12_displayable_reject_name(enum d3d12_displayable_reject reason)
{
   switch (reason) {
   case D3D12_DISPLAYABLE_OK: break;
   case D3D12_DISPLAYABLE_REJECT_NO_HEAP:
      return "the heap description is NULL";
   case D3D12_DISPLAYABLE_REJECT_NOT_PRIMARY:
      return "has no D3D12DDI_HEAP_FLAG_PRIMARY";
   case D3D12_DISPLAYABLE_REJECT_HEAP_ONLY_PRIMARY:
      return "a PRIMARY heap is created without a resource description";
   case D3D12_DISPLAYABLE_REJECT_PRIMARY_BUFFER:
      return "is D3D12DDI_RT_BUFFER, a buffer cannot be a swap chain buffer";
   case D3D12_DISPLAYABLE_REJECT_NOT_TEXTURE2D:
      return "is not D3D12DDI_RT_TEXTURE2D";
   case D3D12_DISPLAYABLE_REJECT_SIZE:
      return "is zero or above 16384";
   case D3D12_DISPLAYABLE_REJECT_MIP:
      return "is not 1";
   case D3D12_DISPLAYABLE_REJECT_ARRAY:
      return "is not 1";
   case D3D12_DISPLAYABLE_REJECT_SAMPLES:
      return "is not 1";
   case D3D12_DISPLAYABLE_REJECT_LAYOUT:
      return "is not D3D12DDI_TL_UNDEFINED or D3D12DDI_TL_ROW_MAJOR";
   case D3D12_DISPLAYABLE_REJECT_FORMAT:
      return "is not one of the four flip model swap chain formats or an "
             "_SRGB view of them";
   case D3D12_DISPLAYABLE_REJECT_SURFACE:
      return "the surface description does not pass RkgSurfValidate";
   }
   return "displayable";
}

/* 拒绝时写进日志的字段与取值；收下时 field 与 reason 为空、hr 为 S_OK。 */
struct d3d12_displayable_error {
   const char *field;
   unsigned long long value;
   const char *reason;
   HRESULT hr;
};

struct d3d12_displayable_verdict {
   int displayable;
   enum d3d12_displayable_reject reason;
   struct d3d12_displayable_error error;
};

static inline struct d3d12_displayable_verdict
d3d12_displayable_verdict_reject(struct d3d12_displayable_verdict verdict,
                         enum d3d12_displayable_reject reason,
                         const char *field, unsigned long long value)
{
   verdict.displayable = 0;
   verdict.reason = reason;
   verdict.error.field = field;
   verdict.error.value = value;
   verdict.error.reason = d3d12_displayable_reject_name(reason);
   verdict.error.hr = E_INVALIDARG;
   return verdict;
}

/* 格式是不是可显示格式（六个）。 */
static inline int
d3d12_displayable_format_ok(unsigned format)
{
   switch (format) {
   case D3D12_DISPLAYABLE_FORMAT_R16G16B16A16_FLOAT:
   case D3D12_DISPLAYABLE_FORMAT_R10G10B10A2_UNORM:
   case D3D12_DISPLAYABLE_FORMAT_R8G8B8A8_UNORM:
   case D3D12_DISPLAYABLE_FORMAT_R8G8B8A8_UNORM_SRGB:
   case D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM:
   case D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM_SRGB:
      return 1;
   default:
      return 0;
   }
}

/* 格式能不能按 AFBC 16×16|YTR|SPARSE 建：可显示格式之中，内核认 AFBC 布局的
 * 那些（RkgSurfAfbcFormatOk，与内核建分配时的判定是同一个函数）。表里的六个中
 * 除 R16G16B16A16_FLOAT 都在其中，它按线性建、行距 256 字节对齐。 */
static inline int
d3d12_displayable_format_afbc_ok(unsigned format)
{
   return d3d12_displayable_format_ok(format) && RkgSurfAfbcFormatOk(format);
}

/* 按布局能不能交给显示控制器扫描：32 位 RGB 格式线性即可扫描，
 * R10G10B10A2_UNORM 只有按 AFBC 建才算可扫描，R16G16B16A16_FLOAT 两种都不
 * 行（换算格式不能扫描，内核把这类可显示候选降回普通共享的段）。规则是与 D3D
 * 用户态驱动共用的 pan_wddm_display_format_scannable，决定分配私有标志取哪一档。 */
static inline int
d3d12_displayable_scannable(unsigned format,
                            enum d3d12_displayable_layout layout)
{
   return pan_wddm_display_format_scannable(
      format, layout == D3D12_DISPLAYABLE_LAYOUT_AFBC);
}

/* 线性行距：宽 × 每像素字节向上对齐到 PAN_WDDM_DISPLAY_PITCH_ALIGN（256 字节，
 * 与 D3D 用户态驱动的共享资源同一个常量）。每像素字节取自 surfdesc.h 的
 * RkgSurfDxgiToD3dddi，与内核按 D3DDDIFORMAT 换算的口径相同。 */
static inline unsigned
d3d12_displayable_linear_pitch(unsigned width, unsigned bytes_per_pixel)
{
   return (unsigned)(((unsigned long long)width * bytes_per_pixel +
                      (PAN_WDDM_DISPLAY_PITCH_ALIGN - 1)) &
                     ~(unsigned long long)(PAN_WDDM_DISPLAY_PITCH_ALIGN - 1));
}

/* 分配私有标志（RKG_ALLOC_PRIV_F_*）。扫描格式写 F_DISPLAYABLE|F_NO_CPU_VISIBLE
 * （0x21）：置 F_DISPLAYABLE 时运行库把分配按共享可显示交给内核，内核据
 * F_NO_CPU_VISIBLE 只放第 2 段且不报 CpuVisible；不置 F_NO_CPU_VISIBLE 时内核
 * 报 CpuVisible 并给出含第 1 段的段集合，建分配被 dxgmms2 拒（开发板实测：
 * 0x20 单独写时 pfnAllocateCb 返回 0x80070057）。plain 档一律 0；不能扫描的
 * 格式（R16G16B16A16_FLOAT，以及按线性建的 R10G10B10A2_UNORM）也写 0，与
 * D3D 用户态驱动按同一判定分档的做法相同。 */
static inline unsigned
d3d12_displayable_priv_flags(unsigned format,
                             enum d3d12_displayable_layout layout,
                             enum d3d12_displayable_mode mode)
{
   if (mode == D3D12_DISPLAYABLE_MODE_PLAIN)
      return 0;
   if (!d3d12_displayable_scannable(format, layout))
      return 0;
   return RKG_ALLOC_PRIV_F_DISPLAYABLE | RKG_ALLOC_PRIV_F_NO_CPU_VISIBLE;
}

/* RKG_SURF_PRIV.BindFlags：渲染目标位按资源标志的 RENDER_TARGET 置，UAV 位按
 * UNORDERED_ACCESS 置，着色器资源位与 PRESENT 位恒置。开发板实测应用的翻页
 * 模型缓冲为 BindFlags=0xa8（资源标志 0x11 即 RENDER_TARGET|SHADER_RESOURCE
 * 时正是这一组位）。 */
static inline unsigned
d3d12_displayable_bind_flags(unsigned resource_flags)
{
   unsigned bind = D3D12_DISPLAYABLE_BIND_SHADER_RESOURCE |
                   D3D12_DISPLAYABLE_BIND_PRESENT;

   if ((resource_flags &
        (unsigned)D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET) != 0)
      bind |= D3D12_DISPLAYABLE_BIND_RENDER_TARGET;
   if ((resource_flags &
        (unsigned)D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS) != 0)
      bind |= D3D12_DISPLAYABLE_BIND_UNORDERED_ACCESS;
   return bind;
}

/* 可显示的判定：堆描述带 D3D12DDI_HEAP_FLAG_PRIMARY 的提交资源才是可显示
 * 资源。没有资源描述的 PRIMARY 堆（只有堆、资源另建）与缓冲各写一条原因。
 * 其余条件按二维纹理、宽高 1～16384、单 mip、单层、单采样、行主序布局与可
 * 显示格式逐个判，次序固定。采样数只收 1，与纹理规则同一口径
 * （d3d12_texture_rules_sample_desc_valid 拒绝 0），内核按 SampleCount 1 核对。 */
static inline struct d3d12_displayable_verdict
d3d12_displayable_judge(const D3D12DDIARG_CREATEHEAP_0001 *heap_desc,
                        const D3D12DDIARG_CREATERESOURCE_0109 *resource_desc)
{
   struct d3d12_displayable_verdict verdict;
   unsigned flags;

   verdict.displayable = 0;
   verdict.reason = D3D12_DISPLAYABLE_OK;
   verdict.error.field = NULL;
   verdict.error.value = 0;
   verdict.error.reason = NULL;
   verdict.error.hr = S_OK;

   if (heap_desc == NULL)
      return d3d12_displayable_verdict_reject(
         verdict, D3D12_DISPLAYABLE_REJECT_NO_HEAP, "pHeapDesc", 0);
   flags = (unsigned)heap_desc->Flags;
   if ((flags & (unsigned)D3D12DDI_HEAP_FLAG_PRIMARY) == 0)
      return d3d12_displayable_verdict_reject(
         verdict, D3D12_DISPLAYABLE_REJECT_NOT_PRIMARY, "Flags", flags);
   if (resource_desc == NULL)
      return d3d12_displayable_verdict_reject(
         verdict, D3D12_DISPLAYABLE_REJECT_HEAP_ONLY_PRIMARY,
         "pResourceDesc", 0);
   if (resource_desc->ResourceType == D3D12DDI_RT_BUFFER)
      return d3d12_displayable_verdict_reject(
         verdict, D3D12_DISPLAYABLE_REJECT_PRIMARY_BUFFER, "ResourceType",
         (unsigned)resource_desc->ResourceType);
   if (resource_desc->ResourceType != D3D12DDI_RT_TEXTURE2D)
      return d3d12_displayable_verdict_reject(
         verdict, D3D12_DISPLAYABLE_REJECT_NOT_TEXTURE2D, "ResourceType",
         (unsigned)resource_desc->ResourceType);
   if (resource_desc->Width == 0 || resource_desc->Width > RKG_SURF_MAX_DIM)
      return d3d12_displayable_verdict_reject(
         verdict, D3D12_DISPLAYABLE_REJECT_SIZE, "Width",
         resource_desc->Width);
   if (resource_desc->Height == 0 || resource_desc->Height > RKG_SURF_MAX_DIM)
      return d3d12_displayable_verdict_reject(
         verdict, D3D12_DISPLAYABLE_REJECT_SIZE, "Height",
         resource_desc->Height);
   if (resource_desc->MipLevels != 1)
      return d3d12_displayable_verdict_reject(
         verdict, D3D12_DISPLAYABLE_REJECT_MIP, "MipLevels",
         resource_desc->MipLevels);
   if (resource_desc->DepthOrArraySize != 1)
      return d3d12_displayable_verdict_reject(
         verdict, D3D12_DISPLAYABLE_REJECT_ARRAY, "DepthOrArraySize",
         resource_desc->DepthOrArraySize);
   if (resource_desc->SampleDesc.Count != 1)
      return d3d12_displayable_verdict_reject(
         verdict, D3D12_DISPLAYABLE_REJECT_SAMPLES, "SampleDesc.Count",
         resource_desc->SampleDesc.Count);
   /* 行主序与"未指定"都收：本驱动只有行主序一种布局，运行时建的交换链缓冲
    * 交下的是 ROW_MAJOR（开发板实测 Layout=1），未指定按行主序建。两种 64 KB
    * 平铺与设备自选的布局都不收。 */
   if (resource_desc->Layout != D3D12DDI_TL_UNDEFINED &&
       resource_desc->Layout != D3D12DDI_TL_ROW_MAJOR)
      return d3d12_displayable_verdict_reject(
         verdict, D3D12_DISPLAYABLE_REJECT_LAYOUT, "Layout",
         (unsigned)resource_desc->Layout);
   if (!d3d12_displayable_format_ok((unsigned)resource_desc->Format))
      return d3d12_displayable_verdict_reject(
         verdict, D3D12_DISPLAYABLE_REJECT_FORMAT, "Format",
         (unsigned)resource_desc->Format);

   verdict.displayable = 1;
   return verdict;
}

/* 建法计划：由资源描述、堆描述与开关档位计算布局类别、行距、最小分配大小、
 * 分配私有标志、是否置分配的 PRIMARY 标志、RKG_SURF_PRIV 的全部字段。判定不
 * 过时 displayable 为 0、reason 与 error 由判定填，其余字段为 0。
 *
 * 得出的表面描述用 RkgSurfValidate 按最小分配大小自核，不过时把它的原因串填
 * 进 error（field 为 "surface"）。调用方据此分派到建堆与建图像，并按后端查询
 * 得到的大小重核一次。 */
struct d3d12_displayable_plan {
   int displayable;
   enum d3d12_displayable_reject reason;
   struct d3d12_displayable_error error;

   enum d3d12_displayable_mode mode;
   enum d3d12_displayable_layout layout;
   /* 资源标志带 UNORDERED_ACCESS：布局因此取线性（日志行写出）。 */
   int unordered_access;
   /* 计算计划时的 AFBC 输入（内核是否允许 AFBC 主表面），日志行据此写出布局的
    * 来源。 */
   struct d3d12_displayable_afbc_input afbc_input;
   unsigned width;
   unsigned height;
   unsigned format;
   /* 行距：线性为 256 字节对齐的 (宽 × 每像素字节)；AFBC 为 ⌈宽 ÷ 16⌉ × 64。 */
   unsigned pitch;
   /* 最小分配大小：线性为行距 × 高，AFBC 为 RkgSurfAfbcSize 的总长。实际分
    * 配大小取它与后端查询大小中的大者。 */
   uint64_t size;
   /* 分配私有数据 RKG_ALLOC_PRIV2.Base.Flags 的 RKG_ALLOC_PRIV_F_* 位。 */
   unsigned priv_flags;
   /* 置 D3DDDI_ALLOCATIONINFO2.Flags.Primary；VidPnSourceId 恒写 0（见
    * d3d12_displayable_plan_with_afbc 里的说明）。 */
   int allocation_primary;
   uint32_t vidpn_source_id;
   /* 资源级私有数据：随建堆请求交给 dxgkrnl，dwm 打开缓冲时按它还原资源。 */
   RKG_SURF_PRIV surface;
};

/* afbc 是内核是否允许 AFBC 主表面（d3d12_displayable_afbc_from_qai）；为 NULL 时按
 * 应答不可用处理。 */
static inline struct d3d12_displayable_plan
d3d12_displayable_plan_with_afbc(
   const D3D12DDIARG_CREATEHEAP_0001 *heap_desc,
   const D3D12DDIARG_CREATERESOURCE_0109 *resource_desc,
   enum d3d12_displayable_mode mode,
   const struct d3d12_displayable_afbc_input *afbc_input)
{
   struct d3d12_displayable_plan plan;
   struct d3d12_displayable_verdict verdict;
   RKG_SURF_AFBC_SIZE afbc_size;
   RKG_SURF_DESC surface;
   const char *why = NULL;
   unsigned bytes_per_pixel = 0;
   int afbc;

   memset(&plan, 0, sizeof(plan));
   if (afbc_input != NULL) {
      plan.afbc_input = *afbc_input;
   } else {
      plan.afbc_input.allowed = 0;
      plan.afbc_input.kernel_read = 0;
      plan.afbc_input.hw_flags = 0;
      plan.afbc_input.why = D3D12_DISPLAYABLE_AFBC_NOT_READ;
   }
   verdict = d3d12_displayable_judge(heap_desc, resource_desc);
   plan.displayable = verdict.displayable;
   plan.reason = verdict.reason;
   plan.error = verdict.error;
   plan.mode = mode;
   if (!verdict.displayable)
      return plan;

   plan.width = (unsigned)resource_desc->Width;
   plan.height = (unsigned)resource_desc->Height;
   plan.format = (unsigned)resource_desc->Format;

   /* 布局类别：linear 档一律线性；内核不允许应用的可显示缓冲按 AFBC 建（某个口的
    * 桌面窗口或某个有叠加池的口的第一层叠加窗口不是 Cluster 窗口，或读不到内核的
    * 回答）时线性：VOP2 的 Esmart 窗口没有 AFBC 解码器，缓冲上屏的窗口扫不了 AFBC，
    * dwm 的交换链缓冲这时也按线性建，同布局才可能直接翻转；R16G16B16A16_FLOAT
    * 各档都按线性建；带 UNORDERED_ACCESS 的缓冲按线性建：这一位使建图像参数带
    * STORAGE 用途，PanVK 对存储图像不用 AFBC（panvk_image.c 的
    * panvk_image_can_use_afbc、pan_mod.c 的 pan_mod_afbc_test_props），按 AFBC
    * 计划建会在前置判定失败。D3D12 的翻页模型交换链允许
    * DXGI_USAGE_UNORDERED_ACCESS。 */
   plan.unordered_access =
      ((unsigned)resource_desc->Flags &
       (unsigned)D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS) != 0;
   afbc = mode != D3D12_DISPLAYABLE_MODE_LINEAR &&
          plan.afbc_input.allowed &&
          !plan.unordered_access &&
          d3d12_displayable_format_afbc_ok(plan.format);
   plan.layout = afbc ? D3D12_DISPLAYABLE_LAYOUT_AFBC
                      : D3D12_DISPLAYABLE_LAYOUT_LINEAR;

   (void)RkgSurfDxgiToD3dddi(plan.format, &bytes_per_pixel);
   if (afbc) {
      RkgSurfAfbcSize(plan.width, plan.height, &afbc_size);
      plan.pitch = (unsigned)afbc_size.Pitch;
      plan.size = afbc_size.Total;
   } else {
      plan.pitch = d3d12_displayable_linear_pitch(plan.width, bytes_per_pixel);
      plan.size = (uint64_t)plan.pitch * (uint64_t)plan.height;
   }

   plan.priv_flags =
      d3d12_displayable_priv_flags(plan.format, plan.layout, mode);
   plan.allocation_primary = mode == D3D12_DISPLAYABLE_MODE_PRIMARY;
   /* D3D12 的建堆 DDI 不带主表面描述（D3D12DDIARG_CREATEHEAP_0001 与资源描述都没有
    * 显示源号，源号只在呈现时的 D3D12DDIARG_PRESENT_0001 里出现），驱动没有源号可
    * 取：按"没有源号"交给两个前端共用的规则（pan_wddm_display.h），得到适配器的
    * 第一个显示源 0。 */
   plan.vidpn_source_id =
      pan_wddm_display_primary_source_id(PAN_WDDM_DDI_ID_UNINITIALIZED);

   plan.surface.Magic = RKG_SURF_PRIV_MAGIC;
   plan.surface.Version = RKG_SURF_PRIV_VERSION;
   plan.surface.Flags = 0;
   plan.surface.Width = plan.width;
   plan.surface.Height = plan.height;
   plan.surface.Pitch = plan.pitch;
   plan.surface.Format = plan.format;
   plan.surface.BindFlags =
      d3d12_displayable_bind_flags((unsigned)resource_desc->Flags);
   /* 打开方按这两位认出可显示的共享表面，走与 D3D 用户态驱动同样的打开路径
    * （开发板实测应用的翻页模型缓冲为 MiscFlags=0x20002）。 */
   plan.surface.MiscFlags = D3D12_DISPLAYABLE_MISC_SHARED |
                            D3D12_DISPLAYABLE_MISC_DISPLAYABLE_SURFACE;
   plan.surface.MipLevels = 1;
   plan.surface.ArraySize = 1;
   /* 判定只收单采样。 */
   plan.surface.SampleCount = 1;
   plan.surface.Reserved = 0;
   plan.surface.Modifier = afbc ? RKG_SURF_MOD_AFBC : RKG_SURF_MOD_LINEAR;

   if (!RkgSurfValidate(&plan.surface, plan.size, &surface, &why)) {
      plan.displayable = 0;
      plan.reason = D3D12_DISPLAYABLE_REJECT_SURFACE;
      plan.error.field = "surface";
      plan.error.value = plan.size;
      plan.error.reason = why;
      plan.error.hr = E_INVALIDARG;
   }
   return plan;
}

/* 内核允许 AFBC 主表面时的计划（d3d12_displayable_afbc_allowed）。驱动的建立与分配
 * 信息两个入口按实际的内核回答调 d3d12_displayable_plan_with_afbc。 */
static inline struct d3d12_displayable_plan
d3d12_displayable_plan(const D3D12DDIARG_CREATEHEAP_0001 *heap_desc,
                       const D3D12DDIARG_CREATERESOURCE_0109 *resource_desc,
                       enum d3d12_displayable_mode mode)
{
   const struct d3d12_displayable_afbc_input afbc_input =
      d3d12_displayable_afbc_allowed();

   return d3d12_displayable_plan_with_afbc(heap_desc, resource_desc, mode,
                                           &afbc_input);
}

/* ---- 直接翻转的候选----------------------------------------------------- */

/* 直接翻转的候选类别，名字与内核的翻页分类同口径（driver/dispout_calc.c 的
 * RkgDispCalcFlipClassName）：内核把翻页的分配分成 dwm 主表面、可显示分配与其它
 * 三类，只有落进"可显示分配"的交换链缓冲可能被 dwm 直接翻到屏上。本驱动只回答
 * 计划本身够不够格，真正的决定在 dwm 的询问与内核的段选择。 */
enum d3d12_displayable_flip_class {
   /* 不能作直接翻转的候选。 */
   D3D12_DISPLAYABLE_FLIP_CLASS_OTHER = 0,
   /* 能作直接翻转的候选：内核翻页分类里的"可显示分配"。 */
   D3D12_DISPLAYABLE_FLIP_CLASS_DISPLAYABLE = 1,
};

/* 类别的名字（英文，写进 `displayable resource:` 行），与内核的分类名相同。 */
static inline const char *
d3d12_displayable_flip_class_name(enum d3d12_displayable_flip_class flip_class)
{
   return flip_class == D3D12_DISPLAYABLE_FLIP_CLASS_DISPLAYABLE
             ? "displayable allocation"
             : "other";
}

/* dwm 打开这份缓冲后，它的 D3D 用户态驱动在直接翻转询问里看到的事实：格式、
 * 宽高与行距取 RKG_SURF_PRIV（打开方按它还原资源，行距原样作资源的行距），修饰符
 * 按布局取 AFBC 或线性，单级单层单采样的二维纹理，有 KMT 分配。 */
static inline struct pan_wddm_dflip_resource
d3d12_displayable_dflip_resource(const struct d3d12_displayable_plan *plan)
{
   struct pan_wddm_dflip_resource r;

   memset(&r, 0, sizeof(r));
   r.present = true;
   r.has_allocation = true;
   r.format = plan->surface.Format;
   r.width = plan->surface.Width;
   r.height = plan->surface.Height;
   r.pitch = plan->surface.Pitch;
   r.mip_levels = plan->surface.MipLevels;
   r.array_size = plan->surface.ArraySize;
   r.samples = plan->surface.SampleCount;
   r.target = PAN_WDDM_DFLIP_TARGET_2D;
   r.modifier = plan->surface.Modifier;
   return r;
}

/* 计划能不能作直接翻转的候选。三项条件，次序固定，第一个不合格的项写进
 * *reason（`displayable resource:` 行据此写出结论与原因）：
 *
 *   1. dwm 的直接翻转询问对这份缓冲与一份同尺寸、同格式、同布局的 dwm 缓冲回
 *      TRUE：询问与 D3D 用户态驱动回答 dwm 的是同一个函数
 *      （pan_wddm_display.h 的 pan_wddm_dflip_check），格式能否扫描按内核显示一侧
 *      的段选择——32 位 RGB 线性与 AFBC 都能扫描，R10G10B10A2_UNORM 只在 AFBC 时
 *      能扫描，R16G16B16A16_FLOAT 不能扫描。不通过时原因串取询问的原因串。
 *   2. 分配私有标志是 F_DISPLAYABLE | F_NO_CPU_VISIBLE（0x21）：内核据此只把
 *      分配放进第 2 段、不报 CpuVisible，dwm 直接翻转的分配必须落在可扫描段。
 *      plain 档与不能扫描的格式是 0。
 *   3. 表面描述过 RkgSurfValidate（内核核对分配用的同一份）：修饰符与行距按内核
 *      的口径再核一遍，AFBC 的行距是 ⌈宽 ÷ 16⌉ × 64，线性是 256 字节对齐的每行
 *      字节数。
 *
 * 计划本身不可显示（判定已拒绝）时也回其它，原因说明这一点。成功的结论只说明
 * D3D12 一侧的计划够格：dwm 自己的缓冲是否同尺寸、同布局由真实的询问判，内核按
 * 私有标志选段并在翻页时核对窗口与提交模式（10 位 AFBC 要 Cluster 窗口，模块文档
 * direct-flip/platform.md）。
 */
static inline enum d3d12_displayable_flip_class
d3d12_displayable_direct_flip_class(const struct d3d12_displayable_plan *plan,
                                    const char **reason)
{
   RKG_SURF_DESC surface;
   const char *why = NULL;
   struct pan_wddm_dflip_resource resource;
   struct pan_wddm_dflip_decision query;

   if (reason != NULL)
      *reason = NULL;
   if (plan == NULL || !plan->displayable) {
      if (reason != NULL)
         *reason = "the plan is not a displayable plan";
      return D3D12_DISPLAYABLE_FLIP_CLASS_OTHER;
   }

   resource = d3d12_displayable_dflip_resource(plan);
   query = pan_wddm_dflip_check(&resource, &resource, 0);
   if (!query.supported) {
      if (reason != NULL)
         *reason = pan_wddm_dflip_reason_name(query.reason);
      return D3D12_DISPLAYABLE_FLIP_CLASS_OTHER;
   }

   if (plan->priv_flags != (unsigned)(RKG_ALLOC_PRIV_F_DISPLAYABLE |
                                      RKG_ALLOC_PRIV_F_NO_CPU_VISIBLE)) {
      if (reason != NULL)
         *reason = "the allocation private flags are not 0x21 "
                   "(F_DISPLAYABLE | F_NO_CPU_VISIBLE)";
      return D3D12_DISPLAYABLE_FLIP_CLASS_OTHER;
   }

   if (!RkgSurfValidate(&plan->surface, plan->size, &surface, &why)) {
      if (reason != NULL)
         *reason = why != NULL ? why : "the surface description does not pass "
                                        "RkgSurfValidate";
      return D3D12_DISPLAYABLE_FLIP_CLASS_OTHER;
   }

   return D3D12_DISPLAYABLE_FLIP_CLASS_DISPLAYABLE;
}

/* ---- 翻页呈现（pfnPresent） --------------------------------------------- */

/* 一个要呈现的面（源或目的）的判定输入。入口先把句柄解引用成资源对象，再把
 * 事实按这个结构交给判定：句柄非空、对象建出、是可显示资源（交换链缓冲）、
 * 子资源为 0，以及资源所在堆的核心层分配句柄。目的面只在 hDstResource 非空时
 * 出现，handle_present 记的就是这一件事。 */
struct d3d12_present_surface {
   bool handle_present;
   bool created;
   bool displayable;
   UINT subresource;
   D3DKMT_HANDLE allocation;
   /* Blt 呈现的源不是可显示资源时按这几项判能不能经中转资源交出：资源类型、
    * 格式、采样数、mip 级数与数组层数（取自资源描述；mip 级数是解析后的值，
    * 描述的 MipLevels 为 0 时是完整链的级数）。翻页呈现不看。 */
   unsigned resource_type;
   unsigned format;
   unsigned samples;
   unsigned mip_levels;
   unsigned array_size;
};

/* 判定的结果原因。除 SURFACE_COUNT 外都按第一个不合格的条件回答；每一条都在
 * 入口处写进日志行（对象、字段与取值），同一原因只写第一次。 */
enum d3d12_present_reject {
   D3D12_PRESENT_OK = 0,
   /* phSurfacesToPresent 为空。 */
   D3D12_PRESENT_REJECT_NULL_SURFACES,
   /* SurfacesToPresent 为 0：没有面可呈现。 */
   D3D12_PRESENT_REJECT_NO_SURFACE,
   /* SurfacesToPresent 大于 1：本驱动一次只呈现一个面（立体呈现不在本驱动）。 */
   D3D12_PRESENT_REJECT_SURFACE_COUNT,
   /* phSurfacesToPresent[0].hSurface 为空。 */
   D3D12_PRESENT_REJECT_NULL_SURFACE,
   /* 源资源对象没有建出。 */
   D3D12_PRESENT_REJECT_SURFACE_NOT_CREATED,
   /* 源资源建出了但不是可显示资源，没有可扫描的分配。 */
   D3D12_PRESENT_REJECT_SURFACE_NOT_DISPLAYABLE,
   /* 源资源是可显示资源，但所在堆没有核心层分配句柄。 */
   D3D12_PRESENT_REJECT_SURFACE_NO_ALLOCATION,
   /* 源的子资源不为 0。 */
   D3D12_PRESENT_REJECT_SURFACE_SUBRESOURCE,
   /* 目的资源对象没有建出。 */
   D3D12_PRESENT_REJECT_DST_NOT_CREATED,
   /* 目的资源建出了但不是可显示资源。 */
   D3D12_PRESENT_REJECT_DST_NOT_DISPLAYABLE,
   /* 目的资源是可显示资源，但所在堆没有核心层分配句柄。 */
   D3D12_PRESENT_REJECT_DST_NO_ALLOCATION,
   /* 目的的子资源不为 0。 */
   D3D12_PRESENT_REJECT_DST_SUBRESOURCE,
   /* Blt 呈现：源不是可显示资源，也不是二维纹理，拷不进中转资源。 */
   D3D12_PRESENT_REJECT_BLT_SOURCE_TYPE,
   /* Blt 呈现：源的格式不在内核拷贝程序认的格式里（8 位 BGRA、RGBA 两族与
    * R10G10B10A2_UNORM），或是无类型格式。 */
   D3D12_PRESENT_REJECT_BLT_SOURCE_FORMAT,
   /* Blt 呈现：源子资源超出 mip 级数 × 数组层数。 */
   D3D12_PRESENT_REJECT_BLT_SOURCE_SUBRESOURCE,
};

/* 拒绝的原因串（英文，直接写进日志行）。 */
static inline const char *
d3d12_present_reject_name(enum d3d12_present_reject reason)
{
   switch (reason) {
   case D3D12_PRESENT_OK:
      break;
   case D3D12_PRESENT_REJECT_NULL_SURFACES:
      return "the surface array is NULL";
   case D3D12_PRESENT_REJECT_NO_SURFACE:
      return "no surface is presented";
   case D3D12_PRESENT_REJECT_SURFACE_COUNT:
      return "only one surface can be presented at a time";
   case D3D12_PRESENT_REJECT_NULL_SURFACE:
      return "the surface handle is NULL";
   case D3D12_PRESENT_REJECT_SURFACE_NOT_CREATED:
      return "the source resource is not created";
   case D3D12_PRESENT_REJECT_SURFACE_NOT_DISPLAYABLE:
      return "the source resource is not a displayable resource";
   case D3D12_PRESENT_REJECT_SURFACE_NO_ALLOCATION:
      return "the source resource has no allocation";
   case D3D12_PRESENT_REJECT_SURFACE_SUBRESOURCE:
      return "the source sub-resource index is not 0";
   case D3D12_PRESENT_REJECT_DST_NOT_CREATED:
      return "the destination resource is not created";
   case D3D12_PRESENT_REJECT_DST_NOT_DISPLAYABLE:
      return "the destination resource is not a displayable resource";
   case D3D12_PRESENT_REJECT_DST_NO_ALLOCATION:
      return "the destination resource has no allocation";
   case D3D12_PRESENT_REJECT_DST_SUBRESOURCE:
      return "the destination sub-resource index is not 0";
   case D3D12_PRESENT_REJECT_BLT_SOURCE_TYPE:
      return "the blt source is not a 2D texture";
   case D3D12_PRESENT_REJECT_BLT_SOURCE_FORMAT:
      return "the blt source format cannot be copied by the kernel copy program";
   case D3D12_PRESENT_REJECT_BLT_SOURCE_SUBRESOURCE:
      return "the blt source sub-resource is out of range";
   }
   return "presentable";
}

/* 判定的结果：拒绝的原因为上表的一项，收下时换上两个要交给运行时的分配
 * 句柄。源与目的都只有一个分配（各自所在堆的那一个），子资源 0 就是它。
 * 目的句柄只在 hDstResource 非空时出现：has_dst 为假时 dst_allocation 为 0。 */
struct d3d12_present_check {
   enum d3d12_present_reject reason;
   HRESULT hr;
   D3DKMT_HANDLE src_allocation;
   D3DKMT_HANDLE dst_allocation;
   bool has_dst;
   /* Blt 呈现的源要先经 GPU 拷进中转资源（不是可显示资源的源）：staging 为真时
    * src_allocation 为 0，由入口换成中转资源的分配。staging_format 是中转资源的
    * DXGI 格式，src_mip 与 src_layer 是源子资源拆出的 mip 级与数组层；resolve 为
    * 真表示源是多重采样，拷贝按解析做。 */
   bool staging;
   bool resolve;
   unsigned staging_format;
   unsigned src_mip;
   unsigned src_layer;
};

/* Blt 呈现的中转资源格式：源格式按内存序归到内核拷贝程序认的那一族
 * （rk3588gpu-win/docs/display/present/blt-present/ 的"模板选择"：8 位 BGRA 族、RGBA 族与
 * R10G10B10A2，内核按两块表面的格式选普通、红蓝交换或 10 位转换模板）。
 * B8G8R8X8 归到 B8G8R8A8（同内存序，X 通道在窗口合成里不用），_SRGB 保持
 * _SRGB（逐位拷贝，不换色彩空间）。无类型格式与其余格式返回 0（不收）。 */
static inline unsigned
d3d12_present_blt_staging_format(unsigned format)
{
   switch (format) {
   case RKG_DXGI_B8G8R8A8_UNORM:
   case RKG_DXGI_B8G8R8X8_UNORM:
      return RKG_DXGI_B8G8R8A8_UNORM;
   case RKG_DXGI_B8G8R8A8_UNORM_SRGB:
   case RKG_DXGI_B8G8R8X8_UNORM_SRGB:
      return RKG_DXGI_B8G8R8A8_UNORM_SRGB;
   case RKG_DXGI_R8G8B8A8_UNORM:
      return RKG_DXGI_R8G8B8A8_UNORM;
   case RKG_DXGI_R8G8B8A8_UNORM_SRGB:
      return RKG_DXGI_R8G8B8A8_UNORM_SRGB;
   case RKG_DXGI_R10G10B10A2_UNORM:
      return RKG_DXGI_R10G10B10A2_UNORM;
   default:
      return 0;
   }
}

/* 判定次序固定：面数组为空 → 面数为 0 → 面数大于 1 → 源句柄为空 → 源没有
 * 建出 → 源不是可显示资源 → 源没有分配 → 源子资源不为 0 → 目的没有建出 →
 * 目的不是可显示资源 → 目的没有分配 → 目的子资源不为 0。目的的四条只在
 * dst.handle_present 为真时看。拒绝一律返回 E_INVALIDARG：入口没有返回值，这个
 * 码经命令列表的错误回调交给运行时。 */
static inline struct d3d12_present_check
d3d12_present_check_route(bool blt, bool surfaces_present,
                          UINT surfaces_to_present,
                          struct d3d12_present_surface src,
                          struct d3d12_present_surface dst)
{
   struct d3d12_present_check check;
   unsigned subresources;

   memset(&check, 0, sizeof(check));
   check.reason = D3D12_PRESENT_OK;
   check.hr = S_OK;
   check.has_dst = dst.handle_present;

   /* Blt 呈现的源不是可显示资源：拷进中转资源交出（判定次序见 flip-present 的
    * design.md"Blt 呈现"）。二维纹理、内核认的格式、子资源在范围内三条依次判；
    * 多重采样的源按解析拷，单采样按拷贝。源判完之后按可显示源的那几条判目的。 */
   subresources = src.mip_levels * (src.array_size != 0 ? src.array_size : 1u);
   if (blt && surfaces_present && surfaces_to_present == 1 &&
       src.handle_present && src.created && !src.displayable) {
      if (src.resource_type != (unsigned)D3D12DDI_RT_TEXTURE2D) {
         check.reason = D3D12_PRESENT_REJECT_BLT_SOURCE_TYPE;
      } else if (d3d12_present_blt_staging_format(src.format) == 0) {
         check.reason = D3D12_PRESENT_REJECT_BLT_SOURCE_FORMAT;
      } else if (src.mip_levels == 0 || src.subresource >= subresources) {
         check.reason = D3D12_PRESENT_REJECT_BLT_SOURCE_SUBRESOURCE;
      } else {
         check.staging = true;
         check.resolve = src.samples > 1;
         check.staging_format = d3d12_present_blt_staging_format(src.format);
         check.src_mip = src.subresource % src.mip_levels;
         check.src_layer = src.subresource / src.mip_levels;
         src.displayable = true;
         src.allocation = (D3DKMT_HANDLE)1;
         src.subresource = 0;
      }
      if (check.reason != D3D12_PRESENT_OK) {
         check.hr = E_INVALIDARG;
         check.has_dst = false;
         return check;
      }
   }

   if (!surfaces_present) {
      check.reason = D3D12_PRESENT_REJECT_NULL_SURFACES;
   } else if (surfaces_to_present == 0) {
      check.reason = D3D12_PRESENT_REJECT_NO_SURFACE;
   } else if (surfaces_to_present != 1) {
      check.reason = D3D12_PRESENT_REJECT_SURFACE_COUNT;
   } else if (!src.handle_present) {
      check.reason = D3D12_PRESENT_REJECT_NULL_SURFACE;
   } else if (!src.created) {
      check.reason = D3D12_PRESENT_REJECT_SURFACE_NOT_CREATED;
   } else if (!src.displayable) {
      check.reason = D3D12_PRESENT_REJECT_SURFACE_NOT_DISPLAYABLE;
   } else if (src.allocation == 0) {
      check.reason = D3D12_PRESENT_REJECT_SURFACE_NO_ALLOCATION;
   } else if (src.subresource != 0) {
      check.reason = D3D12_PRESENT_REJECT_SURFACE_SUBRESOURCE;
   } else if (dst.handle_present && !dst.created) {
      check.reason = D3D12_PRESENT_REJECT_DST_NOT_CREATED;
   } else if (dst.handle_present && !dst.displayable) {
      check.reason = D3D12_PRESENT_REJECT_DST_NOT_DISPLAYABLE;
   } else if (dst.handle_present && dst.allocation == 0) {
      check.reason = D3D12_PRESENT_REJECT_DST_NO_ALLOCATION;
   } else if (dst.handle_present && dst.subresource != 0) {
      check.reason = D3D12_PRESENT_REJECT_DST_SUBRESOURCE;
   } else {
      check.src_allocation = check.staging ? 0 : src.allocation;
      check.dst_allocation = dst.handle_present ? dst.allocation : 0;
      return check;
   }
   check.hr = E_INVALIDARG;
   check.has_dst = false;
   check.staging = false;
   check.resolve = false;
   check.staging_format = 0;
   return check;
}

/* 翻页呈现的判定（源必须是可显示资源，次序见上）。 */
static inline struct d3d12_present_check
d3d12_present_check(bool surfaces_present, UINT surfaces_to_present,
                    struct d3d12_present_surface src,
                    struct d3d12_present_surface dst)
{
   return d3d12_present_check_route(false, surfaces_present,
                                    surfaces_to_present, src, dst);
}

/* ---- Blt 呈现的中转资源 -------------------------------------------------- */

/* 中转资源的建法：线性、行距 256 字节对齐、单 mip 单层单采样的二维纹理，资源级
 * 私有数据是 RKG_SURF_PRIV（内核按它记表面的宽高、行距与格式，Blt 呈现的拷贝
 * 程序与 dxgkrnl 的描述分配都要它）。计划借可显示资源的线性计划算行距、大小与
 * 表面描述（与内核同一份 RkgSurfValidate 自核），再改三处：不置可显示与 PRIMARY
 * 两种标志（中转资源不扫描、不共享），MiscFlags 写 0。heap_desc 是建堆用的描述
 * （默认池、CPU 不可见、只放非渲染目标纹理），resource_desc 是建图像用的描述。
 * 格式不是 d3d12_present_blt_staging_format 的结果、宽高为 0 或超过 16384 时
 * plan.displayable 为 0，原因在 plan.error。 */
struct d3d12_present_staging_plan {
   struct d3d12_displayable_plan plan;
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;
};

static inline struct d3d12_present_staging_plan
d3d12_present_staging_plan(unsigned format, unsigned width, unsigned height)
{
   struct d3d12_present_staging_plan out;
   D3D12DDIARG_CREATEHEAP_0001 judge_heap;

   memset(&out, 0, sizeof(out));
   out.resource_desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   out.resource_desc.Width = width;
   out.resource_desc.Height = height;
   out.resource_desc.DepthOrArraySize = 1;
   out.resource_desc.MipLevels = 1;
   out.resource_desc.Format = (DXGI_FORMAT)format;
   out.resource_desc.SampleDesc.Count = 1;
   out.resource_desc.Layout = D3D12DDI_TL_UNDEFINED;
   out.resource_desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0;

   /* 判定只看 PRIMARY 一位：借可显示的判定与线性计划。 */
   memset(&judge_heap, 0, sizeof(judge_heap));
   judge_heap.Flags = (D3D12DDI_HEAP_FLAGS)D3D12DDI_HEAP_FLAG_PRIMARY;
   out.plan = d3d12_displayable_plan_with_afbc(&judge_heap, &out.resource_desc,
                                               D3D12_DISPLAYABLE_MODE_LINEAR,
                                               NULL);
   if (!out.plan.displayable)
      return out;
   if (d3d12_present_blt_staging_format(format) != format) {
      out.plan.displayable = 0;
      out.plan.reason = D3D12_DISPLAYABLE_REJECT_FORMAT;
      out.plan.error.field = "Format";
      out.plan.error.value = format;
      out.plan.error.reason = "is not a blt staging format";
      out.plan.error.hr = E_INVALIDARG;
      return out;
   }
   out.plan.priv_flags = 0;
   out.plan.allocation_primary = 0;
   out.plan.vidpn_source_id = 0;
   out.plan.surface.MiscFlags = 0;

   out.heap_desc.ByteSize = (out.plan.size + 0xffffull) & ~0xffffull;
   out.heap_desc.Alignment = 65536;
   out.heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
   out.heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   out.heap_desc.Flags =
      (D3D12DDI_HEAP_FLAGS)D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES;
   out.heap_desc.CreationNodeMask = 1;
   out.heap_desc.VisibleNodeMask = 1;
   return out;
}

/* 已有的中转资源能不能给这一帧用：格式与宽高都相同才复用，否则重建
 * （D3D12TranslationLayer 的按窗口中转资源同一做法：格式或尺寸不符时重建）。 */
static inline bool
d3d12_present_staging_reusable(unsigned have_format, unsigned have_width,
                               unsigned have_height, unsigned want_format,
                               unsigned want_width, unsigned want_height)
{
   return have_format == want_format && have_width == want_width &&
          have_height == want_height;
}

/* 被换下的中转资源能不能释放：换下时记下队列的下一个提交点，它最后一次交给内核
 * 的呈现排在这个点之前；内核按提交次序报完成（退役表按序推进），这个点完成即
 * 说明更早交出的那一帧呈现已经读完。point_done 是后端对这个点的回答：S_OK 已
 * 完成，S_FALSE 未完成；设备已移除时 GPU 不再读它，也可以释放。 */
static inline bool
d3d12_present_staging_releasable(HRESULT point_done)
{
   return point_done == S_OK || point_done == DXGI_ERROR_DEVICE_REMOVED;
}

/* ---- 同步间隔、撕裂与立体 ----------------------------------------------- */

/* DXGI_DDI_PRESENT_FLAGS 的七位与保留位：位 0 Blt、位 1 Flip、位 2 PreferRight、
 * 位 3 TemporaryMono、位 4 AllowTearing、位 5 AllowFlexibleRefresh、位 6
 * NoScanoutTransform，位 7～31 保留 [SDK: um/dxgiddi.h]。
 *
 * 只有 AllowTearing 参与判定：翻页模型的 D3D12 呈现要的是不跟垂直同步的撕裂。其
 * 余六位描述的是 blt 呈现、左右眼与临时的全屏行为，D3D12 的呈现路径上没有对应的
 * 做法，本驱动不按它们改写任何取值；保留位非零照样收下，取值进日志。 */
struct d3d12_present_flags {
   bool blt;
   bool flip;
   bool prefer_right;
   bool temporary_mono;
   bool allow_tearing;
   bool allow_flexible_refresh;
   bool no_scanout_transform;
   unsigned reserved_bits;
};

static inline struct d3d12_present_flags
d3d12_present_flags(uint32_t value)
{
   struct d3d12_present_flags flags;

   flags.blt = (value & 0x00000001u) != 0;
   flags.flip = (value & 0x00000002u) != 0;
   flags.prefer_right = (value & 0x00000004u) != 0;
   flags.temporary_mono = (value & 0x00000008u) != 0;
   flags.allow_tearing = (value & 0x00000010u) != 0;
   flags.allow_flexible_refresh = (value & 0x00000020u) != 0;
   flags.no_scanout_transform = (value & 0x00000040u) != 0;
   flags.reserved_bits = (unsigned)(value >> 7);
   return flags;
}

/* 同步间隔的核对结果，只用于日志：本驱动不覆盖同步间隔（SyncIntervalOverrideValid
 * 为假），运行时与内核收到的总是 FlipInterval 的原值。表内 0～5 known 为真；表外
 * 值 known 为假，由调用方写一行原因，仍然呈现（pfnPresent 没有返回值，拒绝一帧
 * 会让应用停在一幅画面上）。表外值时 interval 写 ONE（1），只是撕裂判定与日志里
 * 取名的占位，不交给运行时。
 *
 * tearing_mismatch 记 AllowTearing 与 IMMEDIATE_ALLOW_TEARING（5）两侧不一致：
 * 置了撕裂位而间隔不是 5，或间隔是 5 而没有置撕裂位。两侧都不改写（间隔不覆盖，
 * 标志原样交给运行时），不一致只写一行日志。表外间隔不判不一致——那一种由表外值
 * 的原因行说明。 */
struct d3d12_present_interval {
   DXGI_DDI_FLIP_INTERVAL_TYPE interval;
   bool known;
   bool allow_tearing;
   bool tearing_mismatch;
};

static inline struct d3d12_present_interval
d3d12_present_interval_check(uint32_t value, uint32_t flags_value)
{
   struct d3d12_present_interval interval;

   interval.allow_tearing = d3d12_present_flags(flags_value).allow_tearing;
   interval.known =
      value <= (uint32_t)DXGI_DDI_FLIP_INTERVAL_IMMEDIATE_ALLOW_TEARING;
   interval.interval = interval.known ? (DXGI_DDI_FLIP_INTERVAL_TYPE)value
                                     : DXGI_DDI_FLIP_INTERVAL_ONE;
   interval.tearing_mismatch =
      interval.known &&
      interval.allow_tearing !=
         (interval.interval == DXGI_DDI_FLIP_INTERVAL_IMMEDIATE_ALLOW_TEARING);
   return interval;
}

/* 间隔的名字，写进日志行。表外取值回 out-of-table。 */
static inline const char *
d3d12_present_interval_name(DXGI_DDI_FLIP_INTERVAL_TYPE interval)
{
   switch (interval) {
   case DXGI_DDI_FLIP_INTERVAL_IMMEDIATE:
      return "immediate";
   case DXGI_DDI_FLIP_INTERVAL_ONE:
      return "one";
   case DXGI_DDI_FLIP_INTERVAL_TWO:
      return "two";
   case DXGI_DDI_FLIP_INTERVAL_THREE:
      return "three";
   case DXGI_DDI_FLIP_INTERVAL_FOUR:
      return "four";
   case DXGI_DDI_FLIP_INTERVAL_IMMEDIATE_ALLOW_TEARING:
      return "immediate-allow-tearing";
   }
   return "out-of-table";
}

/* 脏矩形的摘要。本驱动不按脏矩形裁剪（帧整面交给内核），个数与数组指针只进详细
 * 行。个数非 0 而数组为空是运行时的问题：照样呈现，但在详细行里标出来
 * （inconsistent），避免排障时把"没有脏矩形"与"指针丢了"看成一件事。 */
struct d3d12_present_dirty_rects {
   unsigned count;
   bool array_present;
   bool inconsistent;
};

static inline struct d3d12_present_dirty_rects
d3d12_present_dirty_rects(UINT count, bool array_present)
{
   struct d3d12_present_dirty_rects rects;

   rects.count = (unsigned)count;
   rects.array_present = array_present;
   rects.inconsistent = count != 0 && !array_present;
   return rects;
}

/* ---- 多平面能力 --------------------------------------------------------- */

/* pfnGetMultiplaneOverlayCaps 的两个出参（pan_wddm_display.h 的
 * struct pan_wddm_mpo_caps 的同名字段）。 */
struct d3d12_present_mpo_caps {
   unsigned max_planes;
   unsigned num_capability_groups;
};

/* 能力折算：与 D3D 用户态驱动共用的 pan_wddm_mpo_caps_for（内核没有答成、或两个
 * 平面数有一项为 0 时报 0 个平面与 0 个能力组；否则报 min(MaxPlanes,
 * MaxRGBPlanes)，超过 8 截到 8，能力组报 1 组）。call_ok 是内核查询的 NTSTATUS
 * 为 0；两个平面数取自内核的 MaxPlanes 与 MaxRGBPlanes。 */
static inline struct d3d12_present_mpo_caps
d3d12_present_mpo_caps(bool call_ok, unsigned max_planes,
                       unsigned max_rgb_planes)
{
   struct pan_wddm_mpo_kernel_caps kernel;
   struct pan_wddm_mpo_caps shared;
   struct d3d12_present_mpo_caps caps;

   memset(&kernel, 0, sizeof(kernel));
   kernel.call_ok = call_ok;
   kernel.max_planes = max_planes;
   kernel.max_rgb_planes = max_rgb_planes;
   shared = pan_wddm_mpo_caps_for(&kernel);
   caps.max_planes = shared.max_planes;
   caps.num_capability_groups = shared.num_capability_groups;
   return caps;
}

/* 源号是否在这台适配器的显示源范围内：源的编号从 0 起，个数取自
 * D3DKMT_ADAPTERINFO 的 NumOfSources [SDK: shared/d3dkmthk.h]。越界
 * 的源号（含未初始化的 D3DDDI_ID_UNINITIALIZED）不交给内核查询：内核按口找源，
 * 越界的源号只会回一个错码，写不出是哪个字段不对。 */
static inline bool
d3d12_present_mpo_source_ok(unsigned source, unsigned num_sources)
{
   return source < num_sources;
}

/* 格式能力位 MULTIPLANE_OVERLAY 的格式表：B8G8R8A8、B8G8R8X8、R8G8B8A8 三族的
 * 九个成员（TYPELESS、UNORM 与 _SRGB），与 D3D 用户态驱动共用
 * pan_wddm_mpo_overlay_format。这一位只说格式本身；能不能叠由内核的叠加能力与
 * 逐平面核对回答。 */
static inline bool
d3d12_present_mpo_overlay_format(unsigned format)
{
   return pan_wddm_mpo_overlay_format(format);
}

_Static_assert(PAN_WDDM_DXGI_B8G8R8A8_UNORM == DXGI_FORMAT_B8G8R8A8_UNORM &&
                  PAN_WDDM_DXGI_B8G8R8X8_TYPELESS ==
                     DXGI_FORMAT_B8G8R8X8_TYPELESS &&
                  PAN_WDDM_DXGI_R8G8B8A8_TYPELESS ==
                     DXGI_FORMAT_R8G8B8A8_TYPELESS &&
                  PAN_WDDM_DXGI_R10G10B10A2_UNORM ==
                     DXGI_FORMAT_R10G10B10A2_UNORM,
               "DXGI format values match the shared display rules");
_Static_assert(PAN_WDDM_DXGI_MPO_RGB ==
                     DXGI_DDI_MULTIPLANE_OVERLAY_FEATURE_CAPS_RGB &&
                  PAN_WDDM_DXGI_MPO_ROTATION ==
                     DXGI_DDI_MULTIPLANE_OVERLAY_FEATURE_CAPS_ROTATION &&
                  PAN_WDDM_DXGI_MPO_PLANE0_FOR_VIRTUAL_MODE_ONLY ==
                     DXGI_DDI_MULTIPLANE_OVERLAY_FEATURE_CAPS_PLANE0_FOR_VIRTUAL_MODE_ONLY &&
                  PAN_WDDM_MPO_MAX_PLANES ==
                     D3DKMT_MAX_MULTIPLANE_OVERLAY_PLANES,
               "multiplane overlay values match dxgiddi.h and d3dkmthk.h");

/* ---- 命令列表 Blt -------------------------------------------------------- */

/* 命令列表表下标 18 的 pfnBlt（D3D12DDIARG_BLT）的分派与核对。三条路的分派按
 * 呈现的核定：同尺寸同格式按纹理拷贝；尺寸或格式不同按 blit（要线性过滤）；
 * 源多采样、目的单采样、同尺寸同族格式按解析。其余采样数组合（源单目的多、
 * 两端多采样而尺寸或格式不同）拒绝。
 *
 * 这里核的是 PanVK 一侧不核的几条（panvk_d3d12_present.c 文件头的"前端另须核
 * 对"）：同一图像的区域重叠、整数与深度格式只用点采样、两端格式的 BLIT 特性
 * 与旋转。blit 一路的格式与特性规则取 Vulkan 的 blit_image_common 有效用法
 * [参考: ext-src/vulkan-docs/chapters/commonvalidity/blit_image_common.adoc]。
 * 深度模板比 Vulkan 更严：Vulkan 只要求两端深度模板格式相同
 * （VUID-{refpage}-srcImage-00231），本驱动一律不走 blit——同格式同尺寸的走
 * 拷贝，其余拒绝。整数没有 SAMPLED_IMAGE_FILTER_LINEAR 特性，按
 * VUID-{refpage}-filter-02001 不能线性过滤，一律点采样；非整数的 blit 要线
 * 性，源没有线性过滤特性时降为点采样而不是拒绝：降级比拒绝更接近应用的意图，
 * 拉伸结果仍正确，只是不平滑 [推断]。同一资源同一子资源的区域重叠按
 * VUID-{refpage}-pRegions-00217 拒绝（拷贝与解析同样不收重叠）。
 *
 * 旋转收 DXGI_DDI_MODE_ROTATION_UNSPECIFIED 与 IDENTITY：两者都表示不旋转，
 * D3D 用户态驱动的 BltCommon 同样把两者都收下
 * [参考: src/gallium/frontends/d3d10umd/DxgiFns.cpp 的 BltCommon]，其余取值
 * 拒绝。
 *
 * Flags 的 Resolve、Convert、Stretch、Present 四位是运行时给的提示，不参与
 * 路径判定：路径按两端资源的实际属性判，提示位与实际属性矛盾时以实际属性为
 * 准 [推断：DDI 头没有写提示位与属性冲突时的规则]；只核保留位（位 4 起）必须
 * 为 0。
 *
 * 特性位与 Vulkan 的 VkFormatFeatureFlags2 同值（vulkan_core.h）：前端的
 * d3d12_format_support.h 只有线性过滤一位、没有 BLIT 两位，这里自定三个常量，
 * 不改那个头。函数不访问设备、不写日志；路径与拒绝原因只回答给调用方，由入
 * 口写日志。 */

/* 格式特性位（与 VkFormatFeatureFlags2 同值）：Blt 的 blit 一路要的三位。 */
#define D3D12_PRESENT_BLT_FEATURE_BLIT_SRC 0x400ull
#define D3D12_PRESENT_BLT_FEATURE_BLIT_DST 0x800ull
#define D3D12_PRESENT_BLT_FEATURE_FILTER_LINEAR 0x1000ull

/* 过滤方式（与 VkFilter 同值）。 */
#define D3D12_PRESENT_BLT_FILTER_NEAREST 0u
#define D3D12_PRESENT_BLT_FILTER_LINEAR 1u

/* 三条路。 */
enum d3d12_present_blt_path {
   D3D12_PRESENT_BLT_COPY = 1,
   D3D12_PRESENT_BLT_BLIT = 2,
   D3D12_PRESENT_BLT_RESOLVE = 3,
};

/* 拒绝与出错的原因，按判定次序排列。 */
enum d3d12_present_blt_error {
   D3D12_PRESENT_BLT_OK = 0,
   /* Rotate 不是 UNSPECIFIED 或 IDENTITY。 */
   D3D12_PRESENT_BLT_ERR_ROTATE,
   /* Flags 的保留位（位 4 起）非 0。 */
   D3D12_PRESENT_BLT_ERR_FLAGS,
   /* 两端资源有一端不是二维纹理。 */
   D3D12_PRESENT_BLT_ERR_DIMENSION,
   /* 两端有一端子资源拆不出来（下标越界，或 mip 级数、层数、平面数为 0）。 */
   D3D12_PRESENT_BLT_ERR_SUBRESOURCE,
   /* 源矩形为空或越出源子资源的 mip 尺寸。 */
   D3D12_PRESENT_BLT_ERR_SRC_RECT,
   /* 目的矩形为空或越出目的子资源的 mip 尺寸。 */
   D3D12_PRESENT_BLT_ERR_DST_RECT,
   /* 同一资源同一子资源而两端矩形相交。 */
   D3D12_PRESENT_BLT_ERR_OVERLAP,
   /* 采样数组合落不进拷贝、blit 或解析三条路。 */
   D3D12_PRESENT_BLT_ERR_SAMPLES,
   /* 解析这一路带了拉伸（尺寸不同）或换格式族（族不同）。 */
   D3D12_PRESENT_BLT_ERR_RESOLVE_STRETCH,
   /* 解析这一路的源是整数格式或源子资源不是颜色平面。 */
   D3D12_PRESENT_BLT_ERR_RESOLVE_INTEGER,
   /* blit 一路任一端不是颜色平面（深度模板不走 blit）。 */
   D3D12_PRESENT_BLT_ERR_DEPTH,
   /* blit 一路两端的整数类别（无符号、有符号、非整数）不一致。 */
   D3D12_PRESENT_BLT_ERR_INTEGER_MISMATCH,
   /* 源格式没有 BLIT_SRC 特性。 */
   D3D12_PRESENT_BLT_ERR_SRC_FEATURES,
   /* 目的格式没有 BLIT_DST 特性。 */
   D3D12_PRESENT_BLT_ERR_DST_FEATURES,
};

/* Blt 的一次输入：DDI 参数原样、两端建资源的描述、"是不是同一资源"与两端格
 * 式的特性位。特性位由调用方按图像格式与布局查出（建出的 VkImage 的格式特
 * 性），本节不查。 */
struct d3d12_present_blt_input {
   const D3D12DDIARG_BLT *args;
   const D3D12DDIARG_CREATERESOURCE_0109 *src;
   const D3D12DDIARG_CREATERESOURCE_0109 *dst;
   bool same_resource;
   uint64_t src_features; /* 源图像格式在它的布局下的特性位 */
   uint64_t dst_features;
};

/* 一次 Blt 的计划：三条路之一、两端的子资源与矩形（按纹素计，终点不含）、过
 * 滤方式。矩形只交起点与终点，z 取 0 与 1（二维纹理），与 Vulkan 的
 * VkImageBlit2 同一口径。拒绝时 out 为全零，path 不取三条路的名字。 */
struct d3d12_present_blt_plan {
   enum d3d12_present_blt_path path;
   unsigned src_mip, src_layer, src_aspects;
   unsigned dst_mip, dst_layer, dst_aspects;
   int32_t src_rect[2][3]; /* 起点与终点（终点不含），z 取 0 与 1 */
   int32_t dst_rect[2][3];
   uint32_t filter;        /* D3D12_PRESENT_BLT_FILTER_* */
   bool filter_degraded;   /* 要线性但源没有线性过滤特性，降为点采样 */
};

/* 拒绝与出错的原因串（英文，直接写进日志行）。 */
static inline const char *
d3d12_present_blt_error_name(enum d3d12_present_blt_error err)
{
   switch (err) {
   case D3D12_PRESENT_BLT_OK:
      return "ok";
   case D3D12_PRESENT_BLT_ERR_ROTATE:
      return "blt rotation";
   case D3D12_PRESENT_BLT_ERR_FLAGS:
      return "blt reserved flags";
   case D3D12_PRESENT_BLT_ERR_DIMENSION:
      return "blt dimension";
   case D3D12_PRESENT_BLT_ERR_SUBRESOURCE:
      return "blt subresource";
   case D3D12_PRESENT_BLT_ERR_SRC_RECT:
      return "blt source rect";
   case D3D12_PRESENT_BLT_ERR_DST_RECT:
      return "blt destination rect";
   case D3D12_PRESENT_BLT_ERR_OVERLAP:
      return "blt overlap";
   case D3D12_PRESENT_BLT_ERR_SAMPLES:
      return "blt sample count";
   case D3D12_PRESENT_BLT_ERR_RESOLVE_STRETCH:
      return "blt resolve with stretch or conversion";
   case D3D12_PRESENT_BLT_ERR_RESOLVE_INTEGER:
      return "blt resolve of an integer format";
   case D3D12_PRESENT_BLT_ERR_DEPTH:
      return "blt depth stencil stretch or conversion";
   case D3D12_PRESENT_BLT_ERR_INTEGER_MISMATCH:
      return "blt integer class mismatch";
   case D3D12_PRESENT_BLT_ERR_SRC_FEATURES:
      return "blt source format cannot be blitted";
   case D3D12_PRESENT_BLT_ERR_DST_FEATURES:
      return "blt destination format cannot be blitted";
   default:
      return "unknown";
   }
}

/* 分派与核对，按次序：旋转 → Flags 保留位 → 两端都是二维纹理 → 两端子资源 →
 * 源矩形 → 目的矩形 → 同一图像的重叠 → 采样数与三条路 → 填计划。子资源的拆
 * 分与 mip 尺寸取 d3d12_tcopy_subresource_plan；矩形的核对按 UINT 比，mip 尺
 * 寸按纹素计。 */
static inline enum d3d12_present_blt_error
d3d12_present_blt_plan_make(const struct d3d12_present_blt_input *in,
                            struct d3d12_present_blt_plan *out)
{
   const D3D12DDIARG_BLT *a = in->args;
   unsigned src_mip, src_layer, dst_mip, dst_layer;
   uint32_t src_extent[3], dst_extent[3];
   uint32_t src_aspects, dst_aspects;
   UINT ns, nd;
   bool same_size;
   bool same_family;
   bool src_ds;
   uint32_t filter;
   bool filter_degraded;
   enum d3d12_present_blt_path path;

   memset(out, 0, sizeof(*out));

   if (a->Rotate != DXGI_DDI_MODE_ROTATION_UNSPECIFIED &&
       a->Rotate != DXGI_DDI_MODE_ROTATION_IDENTITY)
      return D3D12_PRESENT_BLT_ERR_ROTATE;

   if ((a->Flags.Value & ~0xFu) != 0)
      return D3D12_PRESENT_BLT_ERR_FLAGS;

   if (in->src->ResourceType != D3D12DDI_RT_TEXTURE2D ||
       in->dst->ResourceType != D3D12DDI_RT_TEXTURE2D)
      return D3D12_PRESENT_BLT_ERR_DIMENSION;

   if (d3d12_tcopy_subresource_plan(in->src, a->SrcSubresource, &src_mip,
                                    &src_layer, src_extent, &src_aspects) !=
          D3D12_TCOPY_OK ||
       d3d12_tcopy_subresource_plan(in->dst, a->DstSubresource, &dst_mip,
                                    &dst_layer, dst_extent, &dst_aspects) !=
          D3D12_TCOPY_OK)
      return D3D12_PRESENT_BLT_ERR_SUBRESOURCE;

   if (!(a->SrcLeft < a->SrcRight && a->SrcTop < a->SrcBottom &&
         a->SrcRight <= src_extent[0] && a->SrcBottom <= src_extent[1]))
      return D3D12_PRESENT_BLT_ERR_SRC_RECT;
   if (!(a->DstLeft < a->DstRight && a->DstTop < a->DstBottom &&
         a->DstRight <= dst_extent[0] && a->DstBottom <= dst_extent[1]))
      return D3D12_PRESENT_BLT_ERR_DST_RECT;

   if (in->same_resource && a->SrcSubresource == a->DstSubresource &&
       a->SrcLeft < a->DstRight && a->DstLeft < a->SrcRight &&
       a->SrcTop < a->DstBottom && a->DstTop < a->SrcBottom)
      return D3D12_PRESENT_BLT_ERR_OVERLAP;

   same_size = (a->SrcRight - a->SrcLeft == a->DstRight - a->DstLeft) &&
               (a->SrcBottom - a->SrcTop == a->DstBottom - a->DstTop);
   ns = in->src->SampleDesc.Count;
   nd = in->dst->SampleDesc.Count;
   filter = D3D12_PRESENT_BLT_FILTER_NEAREST;
   filter_degraded = false;
   path = D3D12_PRESENT_BLT_COPY;
   src_ds = ((unsigned)in->src->Flags &
             (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0;

   if (ns > 1 && nd == 1) {
      /* 解析：源多采样、目的单采样。尺寸不同或格式族不同时取不了平均，
       * 源是整数（平均无意义）或不是颜色平面时同样不能解析。 */
      struct d3d12_format_family_info src_family, dst_family;
      enum pipe_format src_pipe;

      d3d12_format_family(in->src->Format, &src_family);
      d3d12_format_family(in->dst->Format, &dst_family);
      same_family = src_family.id == dst_family.id &&
                    (src_family.id != D3D12_FORMAT_FAMILY_NONE ||
                     in->src->Format == in->dst->Format);
      if (!same_size || !same_family)
         return D3D12_PRESENT_BLT_ERR_RESOLVE_STRETCH;
      src_pipe = d3d12_format_resource_pipe(in->src->Format, src_ds);
      if (util_format_is_pure_uint(src_pipe) ||
          util_format_is_pure_sint(src_pipe) ||
          src_aspects != D3D12_TCOPY_ASPECT_COLOR)
         return D3D12_PRESENT_BLT_ERR_RESOLVE_INTEGER;
      path = D3D12_PRESENT_BLT_RESOLVE;
   } else if (ns != nd) {
      return D3D12_PRESENT_BLT_ERR_SAMPLES;
   } else if (ns > 1) {
      /* 两端多采样：多采样不能 blit，只收同尺寸同格式的整面拷贝。 */
      if (!same_size || in->src->Format != in->dst->Format)
         return D3D12_PRESENT_BLT_ERR_SAMPLES;
      path = D3D12_PRESENT_BLT_COPY;
   } else if (same_size && in->src->Format == in->dst->Format) {
      path = D3D12_PRESENT_BLT_COPY;
   } else {
      /* blit：按 Vulkan 的有效性核平面、整数类别与两端特性。整数类别一致才
       * 走得下去（VUID-{refpage}-srcImage-00229/-00230）；整数一律点采样，
       * 其余要线性，源没有线性特性时降为点采样。 */
      enum pipe_format src_pipe, dst_pipe;
      bool src_uint, src_sint, dst_uint, dst_sint;

      if (src_aspects != D3D12_TCOPY_ASPECT_COLOR ||
          dst_aspects != D3D12_TCOPY_ASPECT_COLOR)
         return D3D12_PRESENT_BLT_ERR_DEPTH;
      src_pipe = d3d12_format_resource_pipe(in->src->Format, src_ds);
      dst_pipe = d3d12_format_resource_pipe(
         in->dst->Format,
         ((unsigned)in->dst->Flags &
          (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0);
      src_uint = util_format_is_pure_uint(src_pipe);
      src_sint = util_format_is_pure_sint(src_pipe);
      dst_uint = util_format_is_pure_uint(dst_pipe);
      dst_sint = util_format_is_pure_sint(dst_pipe);
      if ((src_uint || src_sint || dst_uint || dst_sint) &&
          (src_uint != dst_uint || src_sint != dst_sint))
         return D3D12_PRESENT_BLT_ERR_INTEGER_MISMATCH;
      if ((in->src_features & D3D12_PRESENT_BLT_FEATURE_BLIT_SRC) == 0)
         return D3D12_PRESENT_BLT_ERR_SRC_FEATURES;
      if ((in->dst_features & D3D12_PRESENT_BLT_FEATURE_BLIT_DST) == 0)
         return D3D12_PRESENT_BLT_ERR_DST_FEATURES;
      filter = (src_uint || src_sint) ? D3D12_PRESENT_BLT_FILTER_NEAREST
                                      : D3D12_PRESENT_BLT_FILTER_LINEAR;
      if (filter == D3D12_PRESENT_BLT_FILTER_LINEAR &&
          (in->src_features & D3D12_PRESENT_BLT_FEATURE_FILTER_LINEAR) == 0) {
         filter = D3D12_PRESENT_BLT_FILTER_NEAREST;
         filter_degraded = true;
      }
      path = D3D12_PRESENT_BLT_BLIT;
   }

   out->path = path;
   out->src_mip = src_mip;
   out->src_layer = src_layer;
   out->src_aspects = src_aspects;
   out->dst_mip = dst_mip;
   out->dst_layer = dst_layer;
   out->dst_aspects = dst_aspects;
   out->src_rect[0][0] = (int32_t)a->SrcLeft;
   out->src_rect[0][1] = (int32_t)a->SrcTop;
   out->src_rect[0][2] = 0;
   out->src_rect[1][0] = (int32_t)a->SrcRight;
   out->src_rect[1][1] = (int32_t)a->SrcBottom;
   out->src_rect[1][2] = 1;
   out->dst_rect[0][0] = (int32_t)a->DstLeft;
   out->dst_rect[0][1] = (int32_t)a->DstTop;
   out->dst_rect[0][2] = 0;
   out->dst_rect[1][0] = (int32_t)a->DstRight;
   out->dst_rect[1][1] = (int32_t)a->DstBottom;
   out->dst_rect[1][2] = 1;
   out->filter = filter;
   out->filter_degraded = filter_degraded;
   return D3D12_PRESENT_BLT_OK;
}

#endif /* D3D12_PRESENT_RULES_H */
