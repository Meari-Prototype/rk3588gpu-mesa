/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9Mpo.h --
 *    D3D9 多平面叠加与直接翻转的纯换算（D3D9Mpo.cpp 的入口调用，PC 单测
 *   D3D9Mpo_test.cpp，不依赖 windows.h / WDK 头 / gallium）。
 *
 *    D3D9 的入口只做两件事：把 D3DDDIARG_* 里的结构换成两个前端共用的输入，
 *    把共用函数的答案换成 D3DDDI 的出参。判定（次序、平面数上限、格式白名单、
 *    能力折算、直接翻转的条件与原因串）只有两处：MpoPresent.h（DXGI 1.2 三个
 *    叠加入口的纯逻辑）与 pan_wddm_display.h（两个前端共用的显示规则）。本文件
 *    只放结构与数值的换算，不另写判定。
 *
 *    D3D11 一侧的呈现清单只收 0 号子资源；D3D9 一侧平面按 (hResource,
 *    SubResourceIndex) 取该子资源的分配（D3D9SubResource::allocation，本驱动
 *    创建路径目前给全部子资源填同一个句柄），子资源号另带进交帧回调。子资源号
 *    在范围内、该子资源所在的资源有分配，这两条由 D3D9MpoCheckPlanes 判；呈现
 *    清单据此不再判子资源号（MpoPresent.h 的 BuildPresentList 只收 0 号子资源）。
 *
 *    一、平面属性（D3DDDI_MULTIPLANE_OVERLAY_ATTRIBUTES → 内核第 3 版属性）
 *    标志只留两位翻转；旋转 0（头里没有这个取值，运行时可能送）落成恒等，1～4
 *    原样，其余落成恒等并置越界标记；混合 0、1 原样，其余落成不透明并置标记；
 *    拉伸质量 1、2 原样，0（未定）与其余落成双线性并置标记。颜色空间：RGB 平面
 *    写全范围 G22 P709，NV12 与 YUY2 平面按 YCbCrFlags 换算，换不出来（xvYCC 或
 *    未定义的位）时 color_space_ok 为假，核对与呈现据此都不收这一次
 *    rects 与脏矩形由调用点原样抄进内核结构；
 *    第 3 版没有视频帧格式字段，取值不影响换算。
 *
 *    二、核对与呈现之前的资源检查（D3D9MpoCheckPlanes）
 *    次序：平面数 1～8、平面表非空、资源存在、子资源号小于该资源的子资源数、
 *    该子资源所在的资源有分配、属性换算出的颜色空间存在。逐平面的结论与第一个
 *    不合格的平面号、原因串交给调用点写日志。两种入口共用这一处：核对在调内核
 *    之前，呈现在建清单之前。
 *
 *    三、呈现清单（D3D9MpoPresentList）
 *    交给 MpoPresent.h 的 BuildPresentList 判：开关、平面数、开着的平面没有
 *    分配、颜色空间。结果照它的口径带分配数组（顺序与平面表相同、没开着的平面
 *    写 0）与 layer_order_differs 标记；层号不判、不重排。另带每个平面的子资源
 *    号原值，供调用点填 D3DDDICB_PRESENTMULTIPLANEOVERLAY 的 AllocationInfo。
 *
 *    四、能力类型 47、49（D3D9MpoCapsAnswer、D3D9MpoGroupCapsAnswer）
 *    判定次序：DataSize 与出参结构大小不符 → E_INVALIDARG；开关关 → E_NOTIMPL；
 *    内核查询失败或内核报 0 个平面 → E_NOTIMPL；否则按 MpoPresent.h 的
 *    CapsFor / GroupCapsFor 折算。类型 49 另判组号不小于能力组数 →
 *    E_INVALIDARG。D3DDDI 的能力位与 DXGI 的位取值不同（D3DDDI 的 RGB 是
 *    0x10、双线性是 0x40、旋转是 0x1），答案按项换成 D3DDDI 的位；DXGI 的
 *    ROTATION_WITHOUT_INDEPENDENT_FLIP、SHARED、IMMEDIATE、
 *    PLANE0_FOR_VIRTUAL_MODE_ONLY 在 D3DDDI 的枚举里没有对应项，D3DDDI 的
 *    DEINTERLACE 内核不报，五项不出现。
 *
 *    五、直接翻转快照（D3D9DirectFlipFill）
 *    把 D3D9 资源的事实换成 pan_wddm_display.h 的 pan_wddm_dflip_resource：
 *    格式经 D3D9Alloc.h 的 format_to_dxgi 换成 DXGI 值，换不出时为 0，共用函数
 *    按格式不能扫描拒绝。能否直接翻转由 pan_wddm_dflip_check 判，本函数不判。
 * 文档：D9-PRES-MPO
 */

#ifndef D3D10UMD_D3D9_MPO_H
#define D3D10UMD_D3D9_MPO_H

#include <stdint.h>

#include "../../../../panfrost/win32_umd_common/pan_wddm_display.h"
#include "D3D9Alloc.h"
#include "MpoPresent.h"

namespace d3d10umd_d9mpo {

/* 每个源最多几个平面：与共用规则同一个上限（D3DKMT 的平面上限）。 */
enum { MAX_PLANES = d3d10umd_mpo::MAX_PLANES };

/* ------------------------------------------------------------------ */
/* 一、平面属性换算                                                     */
/* ------------------------------------------------------------------ */

/* D3DDDI_MULTIPLANE_OVERLAY_STRETCH_QUALITY 的取值
 * [SDK: um/d3dumddi.h]。0 头里没有定义，运行时可能当"未定"送来。 */
static const unsigned STRETCH_BILINEAR = 1u;

/* D3DDDI_MULTIPLANE_OVERLAY_ATTRIBUTES 里由换算决定的字段，加平面资源的
 * DXGI 格式 [SDK: um/d3dumddi.h]。video_frame_format 不进第 3 版属性，留着只为
 * 按 SDK 逐个取值核对"这个字段不影响换算"。 */
struct D3D9MpoAttrIn {
   unsigned dxgi_format;
   unsigned flags;
   unsigned rotation;
   unsigned blend;
   unsigned stretch_quality;
   unsigned ycbcr_flags;
   unsigned video_frame_format;
};

/* 第 3 版属性里由本文件决定的字段 [SDK: shared/d3dkmthk.h 的
 * D3DKMT_MULTIPLANE_OVERLAY_ATTRIBUTES3]。clamped 标记写出"送来的是越界值、
 * 已按缺省处理"，调用点据此限频记一行。 */
struct D3D9MpoKernelAttr {
   unsigned flags;
   unsigned rotation;
   unsigned blend;
   unsigned stretch_quality;
   unsigned color_space;
   bool color_space_ok;
   bool rotation_clamped;
   bool blend_clamped;
   bool stretch_clamped;
};

/* 属性换算：枚举到枚举的换算全部走 MpoPresent.h 的同名函数，
 * 越界取值的落法与标记在本函数。 */
inline D3D9MpoKernelAttr
D3D9MpoAttrToShared(const D3D9MpoAttrIn &in)
{
   D3D9MpoKernelAttr out = {};

   out.flags = d3d10umd_mpo::CheckFlagsFor(in.flags);

   /* 0 是"未定"，落成恒等且不算越界（D3D11 一侧同一口径） */
   if (in.rotation <= 4u) {
      out.rotation = d3d10umd_mpo::KernelRotation(in.rotation);
   } else {
      out.rotation = d3d10umd_mpo::KernelRotation(0);
      out.rotation_clamped = true;
   }

   /* 0 不透明、1 混合；头里只定义这两个取值 */
   out.blend = d3d10umd_mpo::KernelBlend(in.blend);
   out.blend_clamped = in.blend > 1u;

   if (in.stretch_quality == STRETCH_BILINEAR || in.stretch_quality == 2u) {
      out.stretch_quality =
         d3d10umd_mpo::KernelStretchQuality(in.stretch_quality);
   } else {
      out.stretch_quality =
         d3d10umd_mpo::KernelStretchQuality(STRETCH_BILINEAR);
      out.stretch_clamped = true;
   }

   out.color_space_ok = d3d10umd_mpo::ColorSpaceFromPlaneAttributes(
      in.dxgi_format, in.ycbcr_flags, &out.color_space);
   return out;
}

/* ------------------------------------------------------------------ */
/* 二、核对与呈现之前的资源检查                                         */
/* ------------------------------------------------------------------ */

/* 拒绝原因。名字是英文短串，调用点写进 reason= 一项。核对与呈现共用这一份，
 * 所以子资源号的两条（范围、分配）在这里，呈现清单不再判。 */
enum D3D9MpoReject {
   D3D9_MPO_OK = 0,
   D3D9_MPO_OFF_SWITCH,       /* 开关关着 */
   D3D9_MPO_PLANE_COUNT,      /* 平面数 0 或超过上限 */
   D3D9_MPO_NO_PLANES,        /* 平面数为正但平面表为空 */
   D3D9_MPO_NO_RESOURCE,      /* 平面没有资源 */
   D3D9_MPO_SUBRESOURCE_RANGE,/* 子资源号不小于该资源的子资源数 */
   D3D9_MPO_NO_ALLOCATION,    /* 该子资源所在的资源没有 KMT 分配 */
   D3D9_MPO_YCBCR_FLAGS,      /* YCbCrFlags 带 xvYCC 或未定义的位 */
   /* 共用清单的子资源口径。本层交给 BuildPresentList 的子资源号恒为 0，范围又已
    * 由 D3D9MpoCheckPlanes 判过，这一项与下文 switch 里的
    * PRESENT_BAD_SUBRESOURCE 分支都不可达，保留为不可达分支。 */
   D3D9_MPO_SUBRESOURCE,
};

inline const char *
D3D9MpoRejectName(D3D9MpoReject reject)
{
   switch (reject) {
   case D3D9_MPO_OK:                 return "ok";
   case D3D9_MPO_OFF_SWITCH:         return "switch-off";
   case D3D9_MPO_PLANE_COUNT:        return "plane-count";
   case D3D9_MPO_NO_PLANES:          return "no-planes";
   case D3D9_MPO_NO_RESOURCE:        return "no-resource";
   case D3D9_MPO_SUBRESOURCE_RANGE:  return "subresource-out-of-range";
   case D3D9_MPO_NO_ALLOCATION:      return "no-allocation";
   case D3D9_MPO_YCBCR_FLAGS:        return "ycbcr-flags";
   case D3D9_MPO_SUBRESOURCE:        return "subresource";
   }
   return "?";
}

/* 一个平面的资源事实与属性。子资源数与"有没有分配"由调用点按 D3D9Resource
 * 的 surfaces 数组填：子资源数即 surfaces 的项数，分配取该子资源的分配
 * （本驱动创建路径目前给全部子资源填同一个句柄）。 */
struct D3D9MpoCheckPlane {
   bool resource_present;
   unsigned subresource_index;
   unsigned subresource_count;
   bool has_allocation;
   D3D9MpoAttrIn attr;
};

/* 逐平面的结论与换算出的属性，加第一个不合格的平面。reject 不是 OK 时
 * bad_plane 是原因所在的平面（平面数不合时写 0）。 */
struct D3D9MpoCheckList {
   D3D9MpoReject reject;
   unsigned bad_plane;
   bool ok[MAX_PLANES];
   D3D9MpoKernelAttr attr[MAX_PLANES];
};

inline D3D9MpoCheckList
D3D9MpoCheckPlanes(const D3D9MpoCheckPlane *planes, unsigned count)
{
   D3D9MpoCheckList out = {};

   out.reject = D3D9_MPO_OK;
   if (count == 0 || count > MAX_PLANES) {
      out.reject = D3D9_MPO_PLANE_COUNT;
      return out;
   }
   if (planes == nullptr) {
      out.reject = D3D9_MPO_NO_PLANES;
      return out;
   }

   for (unsigned i = 0; i < count; ++i) {
      out.attr[i] = D3D9MpoAttrToShared(planes[i].attr);
      out.bad_plane = i;
      if (!planes[i].resource_present) {
         out.reject = D3D9_MPO_NO_RESOURCE;
         return out;
      }
      if (planes[i].subresource_index >= planes[i].subresource_count) {
         out.reject = D3D9_MPO_SUBRESOURCE_RANGE;
         return out;
      }
      if (!planes[i].has_allocation) {
         out.reject = D3D9_MPO_NO_ALLOCATION;
         return out;
      }
      if (!out.attr[i].color_space_ok) {
         out.reject = D3D9_MPO_YCBCR_FLAGS;
         return out;
      }
      out.ok[i] = true;
   }
   return out;
}

/* ------------------------------------------------------------------ */
/* 三、呈现清单                                                         */
/* ------------------------------------------------------------------ */

/* 平面表的一个平面：层号不参与判定，allocation 是该平面资源的分配句柄，
 * sub_resource 是平面给 SubResourceIndex，两者由调用点从 D3D9Resource 取。 */
struct D3D9MpoPresentPlane {
   unsigned layer;
   bool enabled;
   unsigned allocation;
   unsigned sub_resource;
   unsigned dxgi_format;
   unsigned ycbcr_flags;
};

/* 交给回调的清单。分配与子资源号按平面表次序排，没开着的平面分配写 0；
 * layer_order_differs 为真表示有开着的平面层号不等于数组下标，调用点另写一行
 * 每个平面的层号与分配句柄，上板与内核翻页行对照。 */
struct D3D9MpoPresentPlan {
   unsigned count;
   unsigned allocation[MAX_PLANES];
   unsigned sub_resource[MAX_PLANES];
   unsigned color_space[MAX_PLANES];
   bool layer_order_differs;
   D3D9MpoReject reject;
   unsigned bad_plane;
};

inline D3D9MpoPresentPlan
D3D9MpoPresentList(bool switch_on, const D3D9MpoPresentPlane *planes,
                   unsigned count)
{
   D3D9MpoPresentPlan out = {};
   d3d10umd_mpo::PresentPlane shared[MAX_PLANES] = {};

   out.reject = D3D9_MPO_OK;
   for (unsigned i = 0; planes != nullptr && i < count && i < MAX_PLANES; ++i) {
      shared[i].enabled = planes[i].enabled;
      shared[i].has_allocation = planes[i].allocation != 0;
      shared[i].allocation = planes[i].allocation;
      /* 子资源号由 D3D9MpoCheckPlanes 核过；共用的清单只收 0 号（文件头） */
      shared[i].sub_resource = 0;
      shared[i].layer = planes[i].layer;
      shared[i].format = planes[i].dxgi_format;
      shared[i].ycbcr_flags = planes[i].ycbcr_flags;
   }

   const d3d10umd_mpo::PresentList list =
      d3d10umd_mpo::BuildPresentList(switch_on, planes != nullptr ? shared : nullptr,
                                     count);

   switch (list.reject) {
   case d3d10umd_mpo::PRESENT_OK:                 out.reject = D3D9_MPO_OK; break;
   case d3d10umd_mpo::PRESENT_OFF_SWITCH:         out.reject = D3D9_MPO_OFF_SWITCH; break;
   case d3d10umd_mpo::PRESENT_BAD_COUNT:          out.reject = D3D9_MPO_PLANE_COUNT; break;
   case d3d10umd_mpo::PRESENT_NULL_PLANES:        out.reject = D3D9_MPO_NO_PLANES; break;
   case d3d10umd_mpo::PRESENT_PLANE_NO_ALLOC:     out.reject = D3D9_MPO_NO_ALLOCATION; break;
   case d3d10umd_mpo::PRESENT_BAD_SUBRESOURCE:    out.reject = D3D9_MPO_SUBRESOURCE; break;
   case d3d10umd_mpo::PRESENT_YCBCR_FLAGS:        out.reject = D3D9_MPO_YCBCR_FLAGS; break;
   default:                                       out.reject = D3D9_MPO_PLANE_COUNT; break;
   }

   for (unsigned i = 0; i < list.count; ++i) {
      out.allocation[i] = list.allocation[i];
      out.color_space[i] = list.color_space[i];
      /* 没开着的平面没有分配，子资源号同样写 0（与分配的写法一致） */
      out.sub_resource[i] = planes[i].enabled ? planes[i].sub_resource : 0;
   }
   out.count = list.count;
   out.layer_order_differs = list.layer_order_differs;

   /* 原因所在的平面：与 MpoPresent.h 的调用点同一口径，找第一个开着的、
    * 缺分配或颜色空间换算不出的平面 */
   if (out.reject != D3D9_MPO_OK && planes != nullptr) {
      const unsigned scanned = count < MAX_PLANES ? count : MAX_PLANES;
      for (unsigned i = 0; i < scanned; ++i) {
         if (!planes[i].enabled)
            continue;
         if (planes[i].allocation == 0 ||
             (out.reject == D3D9_MPO_YCBCR_FLAGS &&
              !d3d10umd_mpo::ColorSpaceFromPlaneAttributes(
                 planes[i].dxgi_format, planes[i].ycbcr_flags, nullptr))) {
            out.bad_plane = i;
            break;
         }
      }
   }
   return out;
}

/* ------------------------------------------------------------------ */
/* 四、能力类型 47 与 49                                                */
/* ------------------------------------------------------------------ */

/* 出参结构的大小 [SDK: um/d3dumddi.h]：D3DDDI_MULTIPLANE_OVERLAY_CAPS 是两个
 * UINT；D3DDDI_MULTIPLANE_OVERLAY_GROUP_CAPS 是一个 UINT、两个 float、一个
 * UINT，没有立体能力字段。调用点用 static_assert 与 SDK 结构核对。 */
static const unsigned CAPS_SIZE = 8u;
static const unsigned GROUP_CAPS_SIZE = 16u;

/* D3DDDI_MULTIPLANE_OVERLAY_FEATURE_CAPS 的位 [SDK: um/d3dumddi.h]。与 DXGI 的
 * 同名项取值不同，答案按项换过来。 */
static const unsigned CAPS_ROTATION = 0x0001u;
static const unsigned CAPS_VERTICAL_FLIP = 0x0002u;
static const unsigned CAPS_HORIZONTAL_FLIP = 0x0004u;
static const unsigned CAPS_DEINTERLACE = 0x0008u;
static const unsigned CAPS_RGB = 0x0010u;
static const unsigned CAPS_YUV = 0x0020u;
static const unsigned CAPS_BILINEAR_FILTER = 0x0040u;
static const unsigned CAPS_HIGH_FILTER = 0x0100u;

/* DXGI 的能力位换成 D3DDDI 的位：同名项逐个换，DXGI 有而 D3DDDI 没有的项
 * （旋转但不独立翻转、共享、立即、只在虚拟模式下用平面 0）丢掉。 */
inline unsigned
D3D9MpoFeatureCaps(unsigned dxgi_caps)
{
   unsigned caps = 0;

   if (dxgi_caps & PAN_WDDM_DXGI_MPO_VERTICAL_FLIP)
      caps |= CAPS_VERTICAL_FLIP;
   if (dxgi_caps & PAN_WDDM_DXGI_MPO_HORIZONTAL_FLIP)
      caps |= CAPS_HORIZONTAL_FLIP;
   if (dxgi_caps & PAN_WDDM_DXGI_MPO_RGB)
      caps |= CAPS_RGB;
   if (dxgi_caps & PAN_WDDM_DXGI_MPO_YUV)
      caps |= CAPS_YUV;
   if (dxgi_caps & PAN_WDDM_DXGI_MPO_BILINEAR_FILTER)
      caps |= CAPS_BILINEAR_FILTER;
   if (dxgi_caps & PAN_WDDM_DXGI_MPO_HIGH_FILTER)
      caps |= CAPS_HIGH_FILTER;
   if (dxgi_caps & PAN_WDDM_DXGI_MPO_ROTATION)
      caps |= CAPS_ROTATION;
   return caps;
}

/* 一次内核能力查询的答案（D3DKMTGetMultiPlaneOverlayCaps 的字段），
 * call_ok 为 NTSTATUS == 0 [SDK: shared/d3dkmthk.h]。 */
struct D3D9MpoKernel {
   bool call_ok;
   unsigned max_planes;
   unsigned max_rgb_planes;
   unsigned max_yuv_planes;
   unsigned overlay_caps;
   float max_stretch_factor;
   float max_shrink_factor;
};

/* 答案的三类：成功、参数无效、不支持。调用点换成 S_OK、E_INVALIDARG、
 * E_NOTIMPL 并写 why 与字段取值。 */
enum D3D9MpoAnswer {
   D3D9_MPO_ANSWER_OK = 0,
   D3D9_MPO_ANSWER_INVALIDARG,
   D3D9_MPO_ANSWER_NOTIMPL,
};

struct D3D9MpoCapsResult {
   D3D9MpoAnswer answer;
   unsigned max_planes;
   unsigned num_capability_groups;
   const char *why;
};

struct D3D9MpoGroupCapsResult {
   D3D9MpoAnswer answer;
   unsigned num_planes;
   float max_stretch_factor;
   float max_shrink_factor;
   unsigned overlay_caps;
   const char *why;
};

inline d3d10umd_mpo::KernelCaps
D3D9MpoSharedKernel(const D3D9MpoKernel &kernel)
{
   d3d10umd_mpo::KernelCaps shared = d3d10umd_mpo::KernelCaps();

   shared.call_ok = kernel.call_ok;
   shared.max_planes = kernel.max_planes;
   shared.max_rgb_planes = kernel.max_rgb_planes;
   shared.overlay_caps = kernel.overlay_caps;
   shared.max_stretch_factor = kernel.max_stretch_factor;
   shared.max_shrink_factor = kernel.max_shrink_factor;
   return shared;
}

/* 能力类型 47。 */
inline D3D9MpoCapsResult
D3D9MpoCapsAnswer(bool switch_on, const D3D9MpoKernel &kernel, unsigned data_size)
{
   D3D9MpoCapsResult out = {};

   out.answer = D3D9_MPO_ANSWER_OK;
   out.why = "";
   if (data_size != CAPS_SIZE) {
      out.answer = D3D9_MPO_ANSWER_INVALIDARG;
      out.why = "DataSize is not sizeof(D3DDDI_MULTIPLANE_OVERLAY_CAPS)";
      return out;
   }
   if (!switch_on) {
      out.answer = D3D9_MPO_ANSWER_NOTIMPL;
      out.why = "the overlay switch is off";
      return out;
   }

   const d3d10umd_mpo::Caps caps = d3d10umd_mpo::CapsFor(
      true, D3D9MpoSharedKernel(kernel), kernel.max_yuv_planes);
   if (caps.max_planes == 0) {
      out.answer = D3D9_MPO_ANSWER_NOTIMPL;
      out.why = kernel.call_ok ? "the kernel reports no overlay plane"
                               : "the kernel overlay caps query failed";
      return out;
   }
   out.max_planes = caps.max_planes;
   out.num_capability_groups = caps.num_capability_groups;
   return out;
}

/* 能力类型 49。组号越界在开关与内核都正常之后才判：内核没答成
 * 时没有能力组可比，按不支持回答。 */
inline D3D9MpoGroupCapsResult
D3D9MpoGroupCapsAnswer(bool switch_on, const D3D9MpoKernel &kernel,
                       unsigned data_size, unsigned group_index)
{
   D3D9MpoGroupCapsResult out = {};

   out.answer = D3D9_MPO_ANSWER_OK;
   out.why = "";
   if (data_size != GROUP_CAPS_SIZE) {
      out.answer = D3D9_MPO_ANSWER_INVALIDARG;
      out.why = "DataSize is not sizeof(D3DDDI_MULTIPLANE_OVERLAY_GROUP_CAPS)";
      return out;
   }
   if (!switch_on) {
      out.answer = D3D9_MPO_ANSWER_NOTIMPL;
      out.why = "the overlay switch is off";
      return out;
   }

   const d3d10umd_mpo::Caps caps = d3d10umd_mpo::CapsFor(
      true, D3D9MpoSharedKernel(kernel), kernel.max_yuv_planes);
   if (caps.max_planes == 0) {
      out.answer = D3D9_MPO_ANSWER_NOTIMPL;
      out.why = kernel.call_ok ? "the kernel reports no overlay plane"
                               : "the kernel overlay caps query failed";
      return out;
   }
   if (group_index >= caps.num_capability_groups) {
      out.answer = D3D9_MPO_ANSWER_INVALIDARG;
      out.why = "GroupIndex is not below the capability group count";
      return out;
   }

   d3d10umd_mpo::GroupCaps group = d3d10umd_mpo::GroupCaps();
   if (d3d10umd_mpo::GroupCapsFor(true, D3D9MpoSharedKernel(kernel),
                                  kernel.max_yuv_planes, group_index,
                                  &group) != PAN_WDDM_MPO_GROUP_OK) {
      out.answer = D3D9_MPO_ANSWER_NOTIMPL;
      out.why = "the kernel answers no capability group";
      return out;
   }
   out.num_planes = group.num_planes;
   out.max_stretch_factor = group.max_stretch_factor;
   out.max_shrink_factor = group.max_shrink_factor;
   out.overlay_caps = D3D9MpoFeatureCaps(group.overlay_caps);
   return out;
}

/* ------------------------------------------------------------------ */
/* 五、直接翻转快照                                                     */
/* ------------------------------------------------------------------ */

/* 一份 D3D9 资源的事实：格式是 D3DDDIFORMAT 原值，其余取自该子资源所在的
 * pipe 资源（宽高、级数、层数、采样数、目标类型、行距、修饰符），
 * has_allocation 是第 0 个子资源的分配非 0。present 由调用点按句柄是否非空填。 */
struct D3D9MpoDirectFlipSource {
   unsigned d3d9_format;
   bool has_allocation;
   unsigned width;
   unsigned height;
   unsigned pitch;
   unsigned mip_levels;
   unsigned array_size;
   unsigned samples;
   unsigned target;
   uint64_t modifier;
};

/* 快照：格式经 D3D9Alloc.h 的同一张表换成 DXGI 值，换不出时
 * 为 0。能否直接翻转由 pan_wddm_dflip_check 判。 */
inline pan_wddm_dflip_resource
D3D9DirectFlipFill(bool present, const D3D9MpoDirectFlipSource &src)
{
   pan_wddm_dflip_resource out = {};

   out.present = present;
   out.has_allocation = src.has_allocation;
   out.format = d3d10umd_d9alloc::format_to_dxgi(src.d3d9_format);
   out.width = src.width;
   out.height = src.height;
   out.pitch = src.pitch;
   out.mip_levels = src.mip_levels;
   out.array_size = src.array_size;
   out.samples = src.samples;
   out.target = src.target;
   out.modifier = src.modifier;
   return out;
}

} /* namespace d3d10umd_d9mpo */

#endif /* D3D10UMD_D3D9_MPO_H */
