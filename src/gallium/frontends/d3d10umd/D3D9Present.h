/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9Present.h --
 *    D3D9 Present 交运行时回调（pfnPresentCb）的纯判定
 *    （D3D9Resource.cpp 调用，单测 D3D9Present_test.cpp）。
 *
 *    参考实现（ref/virtio-win-mesa）的 Present 走 winsys 的
 *    flush_frontbuffer（参考实现 winsys 层的 present 源码）：前端把 Present
 *    信息结构当 context_private 传进去，winsys 用 KMD 垫片把源分配交出去。
 *    本项目没有这两层：panfrost 屏不设 flush_frontbuffer，批次由
 *    pipe->flush 提交，交帧的出口是运行时的 pfnPresentCb——D3D10/11 前端
 *    DxgiFns.cpp 的 PresentCbSubmit 同一条路，D3D9 用
 *    D3DDDI_DEVICECALLBACKS::pfnPresentCb 与 D3DDDICB_PRESENT（不是 DXGI DDI
 *    的 DXGIDDICB_PRESENT）。
 *
 *    字段口径 [SDK: um/d3dumddi.h 的 PFND3DDDI_PRESENTCB、D3DDDICB_PRESENT、
 *    D3DDDI_PRESENTFLAGS]：
 *      hSrcAllocation = 源子资源的 KMT 分配句柄（呈现用的表面走自建分配，
 *        存在 surfaces[].allocation，口径见 D3D9Alloc.h 的 presentable_
 *        surface）；
 *      hDstAllocation = 运行时给了目的资源时它的分配句柄，否则 0（目的由
 *        内核定）[SDK: um/d3dumddi.h]；
 *      hContext = 渲染所用的运行时上下文（panfrost_wddm_context_runtime_
 *        hcontext，呈现包排在已提交渲染之后）；BroadcastContextCount = 0。
 *
 *    这里只收不依赖 windows.h / WDK 头 / gallium 的判定；位值写死并注明
 *    出处，D3D9Resource.cpp 用 static_assert 对齐（做法同 D3D9Lock.h）。
 *
 *    另收交帧前的拷贝程序登记判定（DecideKitGate 一节）：Blt
 *    帧要求交帧的上下文已登记 GPU 拷贝程序，没登记成功就写原因不交。
 *
 *    另收 WDDM1_3 块两个呈现入口的入参判定——翻页间隔的
 *    定义域（FlipIntervalDefined）、Flush1 的标志（Flush1TrimRequested /
 *    Flush1UnknownBits）。交帧本体与 Flush 共用 D3D9Resource.cpp 的现有路径。
 *    Present1 的源数组与脏矩形的核对、每源日志的节奏与 D3D10/11 前端共用
 *    UmdPolicy.h 的 CheckPresent1Args 与 Present1LogDue，不在本头。
 *
 *    另收全屏翻页的三块判定——呈现模型（只带 Flip 一类的
 *    帧是全屏翻页，PresentModelFor）、翻页间隔与立即翻页标志的照传
 *    （BuildFlipPassThrough：原值原样收下、只解码立即位）、主表面的扫描格式
 *    （PrimaryScanoutFormatOk / PrimaryScanoutDxgi：内核翻页只扫 32 位 RGB
 *    两档）。
 *
 *    另收换模式的处置（DecideModeSwitch / DisplayModeState）
 *    与 pfnSetDisplayModeCb 的私有格式失败码（SetDisplayModeHrNeedsPrivateFormat）。
 *    主表面的重建在运行时的 CreateResource 里完成，SetDisplayMode 只核对与
 *    记录；主表面的重建与 SetDisplayMode 分开。
 * 文档：D9-PRES-WIN
 */

#ifndef D3D10UMD_D3D9_PRESENT_H
#define D3D10UMD_D3D9_PRESENT_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "PresentKitScreen.h"

namespace d3d10umd_d9present {

/* ------------------------------------------------------------------ */
/* D3DDDI_PRESENTFLAGS 的位值 [SDK: um/d3dumddi.h 注释列]        */
/* ------------------------------------------------------------------ */

static const unsigned PRESENT_BLT = 0x00000001u;
static const unsigned PRESENT_COLORFILL = 0x00000002u;
static const unsigned PRESENT_FLIP = 0x00000004u;
static const unsigned PRESENT_ALLOW_TEARING = 0x00000008u;
static const unsigned PRESENT_ALLOW_FLEXIBLE_REFRESH = 0x00000010u;
static const unsigned PRESENT_RESERVED = 0xFFFFFFE0u;

/* ------------------------------------------------------------------ */
/* Present 交给哪个出口                                                 */
/* ------------------------------------------------------------------ */

/* PRESENT_RUNTIME_CB 是唯一能交帧的出口；其余值同时是"交不出去"的日志
 * 原因编号（D3D9Resource.cpp 里写对象与取值，同一原因只写第一次后计数，
 * 复用 D3D9Lock.h 的 RejectSlot）。 */
enum PresentPath {
   PRESENT_RUNTIME_CB = 0,     /* 交 pfnPresentCb */
   PRESENT_SKIP_NO_CB,         /* 设备没有 pfnPresentCb。防御：建设备已拒过
                                  版本不够的运行时（D3D9FuncTable.h 的门
                                  槛），走到这里说明回调表收坏了 */
   PRESENT_SKIP_NO_SRC_ALLOC,  /* 源子资源没有 KMT 分配句柄。自建分配只收
                                  呈现用的表面（D3D9Alloc.h 的 own_path：
                                  交换链表面与可呈现的普通渲染目标），屏建
                                  资源（渲染目标纹理、D3D9Ex flip 模型的后
                                  备缓冲）与纯 CPU 资源都没有分配句柄 */
   PRESENT_SKIP_MSAA,          /* 源是多采样面。own_path 不收 MSAA，带分配
                                  句柄的多采样面（打开的共享面）交出去的是
                                  未解析内容，宁拒不交 */
   PRESENT_SKIP_NO_HCONTEXT,   /* 拿不到运行时上下文：组丢失（reinit 后
                                  group_handle 清零）或软件屏（panfrost 的
                                  hcontext 入口按空实现返回 NULL） */
};

struct PresentQuery {
   unsigned flags_value;       /* D3DDDI_PRESENTFLAGS.Value，只进日志 */
   unsigned src_allocation;    /* 源子资源的 KMT 分配句柄，0 = 没有 */
   unsigned dst_allocation;    /* 目的子资源的 KMT 分配句柄，0 = 无目的 */
   bool msaa_source;           /* 源 pipe_resource 的采样数大于 1 */
   bool has_present_cb;        /* pfnPresentCb 非空 */
   bool has_hcontext;          /* 拿得到运行时上下文 HANDLE */
};

/* 判定顺序：回调、源分配、MSAA、运行时上下文——按"缺什么报什么"，靠前的
 * 原因把后面的遮住（没有回调时别的条件核不了）。 */
inline PresentPath
DecidePath(const PresentQuery &q)
{
   if (!q.has_present_cb)
      return PRESENT_SKIP_NO_CB;
   if (!q.src_allocation)
      return PRESENT_SKIP_NO_SRC_ALLOC;
   if (q.msaa_source)
      return PRESENT_SKIP_MSAA;
   if (!q.has_hcontext)
      return PRESENT_SKIP_NO_HCONTEXT;
   return PRESENT_RUNTIME_CB;
}

/* ------------------------------------------------------------------ */
/* D3DDDICB_PRESENT 的分配字段（WIN7 档布局）                            */
/* ------------------------------------------------------------------ */

/* hContext 与 BroadcastContextCount 由调用方填（HANDLE 不进纯逻辑）。
 * Blt 与 Flip 走同一条回调路：D3DDDICB_PRESENT 没有"呈现模型"字段，全屏
 * 与窗口化的区别只落在源分配（主表面 / 后备缓冲）与目的（Flip 无目的分
 * 配）上 （D3DDDICB_PRESENT 字段表，出处见文件头）[推断]。 */
struct PresentCbArgs {
   uint32_t h_src_allocation;
   uint32_t h_dst_allocation;
};

inline PresentCbArgs
BuildCbArgs(const PresentQuery &q)
{
   PresentCbArgs out;
   out.h_src_allocation = (uint32_t)q.src_allocation;
   out.h_dst_allocation = (uint32_t)q.dst_allocation;
   return out;
}

/* 交不出去时 D3D9Present 返回 E_FAIL（0x80004005 [SDK: shared/winerror.h:
 * 30489]）：运行时把驱动 Present 的失败按呈现失败交回应用，前端没有 GDI
 * 读回一类的退路（D3D10/11 前端的退路在这里没有对应物）。 */
static const uint32_t STATUS_E_FAIL = 0x80004005u;

/* ------------------------------------------------------------------ */
/* 全屏翻页：呈现模型、标志照传与扫描格式                        */
/* ------------------------------------------------------------------ */

/* 呈现模型：只带 Flip 一类标志（不含 Blt 与 ColorFill）的帧是全屏翻页——
 * 应用独占全屏，交换链缓冲直接翻到屏上。带 Blt 或 ColorFill 的帧走 GPU 拷贝
 * 或填充，不是翻页。内核的归类同一口径：Blt 或 ColorFill 置位时即使 Flip 也
 * 在也不算翻页（driver/dispout_calc.c）。
 *
 * 全屏翻页帧交给 pfnPresentCb 后，dxgkrnl 用它自己的呈现结构把这一帧送进内核
 * 的翻页路径：驱动只给源分配句柄，不写扫描地址、不写寄存器（内核侧的 flip
 * 类 Present 见 driver/ddi.c，扫描地址的写入口见
 * driver/dispout_flip.c 的 RkgDispSetVidPnSourceAddress）。所以这类帧不看 GPU
 * 拷贝程序的登记（DecideKitGate 的第 1 条）。 */
enum PresentModel {
   PRESENT_MODEL_NONE = 0,   /* 没有 Flip，也没有 Blt/ColorFill：运行时的其它呈现 */
   PRESENT_MODEL_BLT,        /* 带 Blt 或 ColorFill：GPU 拷贝或填充，要登记拷贝程序 */
   PRESENT_MODEL_FLIP,       /* 只带 Flip 一类标志：交内核翻页，不看拷贝程序登记 */
};

inline PresentModel
PresentModelFor(unsigned flags_value)
{
   if (flags_value & (PRESENT_BLT | PRESENT_COLORFILL))
      return PRESENT_MODEL_BLT;
   if (flags_value & PRESENT_FLIP)
      return PRESENT_MODEL_FLIP;
   return PRESENT_MODEL_NONE;
}

inline const char *
PresentModelName(PresentModel model)
{
   switch (model) {
   case PRESENT_MODEL_NONE: return "none";
   case PRESENT_MODEL_BLT:  return "blt";
   case PRESENT_MODEL_FLIP: return "flip";
   default:                 return "unknown";
   }
}

inline bool
FlipFrame(unsigned flags_value)
{
   return PresentModelFor(flags_value) == PRESENT_MODEL_FLIP;
}

/* 立即翻页：D3DDDI_PRESENTFLAGS 的 AllowTearing 位（0x8）。D3D9Ex 的
 * D3DPRESENT_INTERVAL_IMMEDIATE 与 DXGI_PRESENT_ALLOW_TEARING 落到这一位
 * [SDK: um/d3dumddi.h]。Present1 的 FlipInterval 0（IMMEDIATE）是同一个
 * 意图的另一条路径 [SDK: shared/d3dukmdt.h]。 */
inline bool
FlipImmediate(unsigned flags_value)
{
   return (flags_value & PRESENT_ALLOW_TEARING) != 0;
}

/* D3DDDI_FLIPINTERVAL_TYPE 的取值 [SDK: shared/d3dukmdt.h]：Present1
 * 的 FlipInterval 只接受 0～4（IMMEDIATE 到 FOUR）。5 是
 * IMMEDIATE_ALLOW_TEARING，SDK 注释限定它只用于 PresentCb 的
 * SyncIntervalOverride 字段 [SDK: shared/d3dukmdt.h]，在 Present1 里
 * 算超范围；6 起未定义。 */
static const unsigned FLIP_INTERVAL_IMMEDIATE = 0u;
static const unsigned FLIP_INTERVAL_MAX_DEFINED = 4u;

/* 翻页间隔与立即翻页标志的照传：这两个值由运行时送进内核的呈现结构
 * D3DKMT_PRESENT [SDK: shared/d3dkmthk.h]。驱动的交帧回调
 * D3DDDICB_PRESENT 在 WDDM1_3 档没有这两个字段（WDDM2_2_2 起才多出
 * SyncIntervalOverrideValid / SyncIntervalOverride），本前端按 0x4002 档编译
 * [SDK: um/d3dumddi.h]。驱动能做的就是原样收、不改写：
 * flags 原值进交帧判定与日志，Present 与 Present1 的 FlipInterval 原值进日志，
 * 两者都不参与拒绝（超范围只记一次原因，见 FlipIntervalDefined）。
 *
 * 结构里留原值与解码出的立即位，交帧日志按它写、单测按它核。两个入口都带
 * FlipInterval（Present 的 D3DDDIARG_PRESENT 见 [SDK: um/d3dumddi.h]，
 * Present1 见 [SDK: um/d3dumddi.h]），调用方都传 interval_valid=true。 */
struct FlipPassThrough {
   unsigned flags_value;       /* D3DDDI_PRESENTFLAGS 原值，不增不减 */
   unsigned flip_interval;     /* 入口的 FlipInterval 原值（Present 与 Present1 都带） */
   bool interval_valid;        /* 这帧的入口带不带 FlipInterval（两个入口都传 true） */
   bool immediate;             /* 立即翻页：AllowTearing 位，或间隔 0 */
};

inline FlipPassThrough
BuildFlipPassThrough(unsigned flags_value, bool interval_valid,
                     unsigned flip_interval)
{
   FlipPassThrough out;
   out.flags_value = flags_value;
   out.flip_interval = flip_interval;
   out.interval_valid = interval_valid;
   out.immediate = FlipImmediate(flags_value) ||
                   (interval_valid && flip_interval == FLIP_INTERVAL_IMMEDIATE);
   return out;
}

/* 主表面的扫描格式：内核的翻页与模式核对只接受 32 位 RGB 两档——A8R8G8B8
 * （21）与 X8R8G8B8（22）；别的格式要经 Blt 改格式，翻页路径不接
 * （driver/dispout_vidpn.c、driver/dispout_calc.c）。
 * 自建分配的 RKG_SURF_PRIV.Format 按 D3D9Alloc.h 的 format_to_dxgi 写
 * （21 → 87 B8G8R8A8_UNORM，22 → 88 B8G8R8X8_UNORM），内核再换回
 * D3DDDIFORMAT 与提交模式比对（driver/surfdesc.h）。
 * 全屏的应用主表面由运行时按显示模式建，正常只会是这两档；别的格式按原因
 * 记一次，资源照建（Present 仍要有分配句柄），翻页由内核按"格式与提交模式
 * 不符"降级。 */
static const unsigned SCANOUT_FMT_A8R8G8B8 = 21u;
static const unsigned SCANOUT_FMT_X8R8G8B8 = 22u;
static const unsigned SCANOUT_DXGI_B8G8R8A8_UNORM = 87u;  /* [SDK: shared/dxgiformat.h] */
static const unsigned SCANOUT_DXGI_B8G8R8X8_UNORM = 88u;  /* [SDK: shared/dxgiformat.h] */

inline bool
PrimaryScanoutFormatOk(unsigned d3d9_format)
{
   return d3d9_format == SCANOUT_FMT_A8R8G8B8 ||
          d3d9_format == SCANOUT_FMT_X8R8G8B8;
}

/* 主表面在 RKG_SURF_PRIV.Format 里的 DXGI 值；不可扫描时返回 0（调用方写
 * 原因）。X8R8G8B8 装无 alpha 的 B8G8R8X8，与 D3D9Alloc.h 的映射一致。 */
inline unsigned
PrimaryScanoutDxgi(unsigned d3d9_format)
{
   switch (d3d9_format) {
   case SCANOUT_FMT_A8R8G8B8: return SCANOUT_DXGI_B8G8R8A8_UNORM;
   case SCANOUT_FMT_X8R8G8B8: return SCANOUT_DXGI_B8G8R8X8_UNORM;
   default:                   return 0u;
   }
}

/* ------------------------------------------------------------------ */
/* 换模式：SetDisplayMode 的入参核对与当前主表面记录             */
/* ------------------------------------------------------------------ */

/* 运行时换显示模式时，先用 CreateResource 按新模式建好主表面，再调驱动的
 * SetDisplayMode，驱动把这份主表面的分配交给 pfnSetDisplayModeCb
 * [网页: https://learn.microsoft.com/windows-hardware/drivers/ddi/d3dumddi/
 * nc-d3dumddi-pfnd3dddi_setdisplaymode]。所以主表面的重建发生在运行时的
 * CreateResource 里，本前端在那条路上按新模式的几何与格式建自建分配
 * （D3D9CreateOwnAllocResource）；SetDisplayMode 只核这份资源能
 * 不能交给扫描、调回调，成功后把当前扫描主表面记下来。
 *
 * D3DDDIARG_SETDISPLAYMODE 只有 hResource 与 SubResourceIndex
 * [SDK: um/d3dumddi.h]，没有宽高、格式与刷新率：宽高与格式取自资源
 * 的子资源，刷新率只有内核看得到。所以"换模式"的判定是三件事：
 *   - 资源带没带 Flags.Primary。主表面的分配才置 D3DDDI_ALLOCATIONINFO2 的
 *     Primary 位，没带的分配交上去会被 dxgkrnl 拒；
 *   - 格式是不是内核能扫的 32 位 RGB 两档（PrimaryScanoutFormatOk）；
 *   - 分配句柄在不在。建资源时已按原因记过一次不可扫描的格式；
 *     换模式时再记一次，带上这一次模式的取值，详细日志里另带 scannable。
 * 换模式本身不改分辨率、不改刷新率：模式由运行时的 CreateResource 与内核的
 * VidPn 提交决定（D3D10/11 前端的 _SetDisplayMode 同一立场）。 */
struct DisplayModePrimary {
   unsigned format;       /* 新主表面的 D3DDDIFORMAT */
   unsigned width;        /* 子资源的宽 */
   unsigned height;       /* 子资源的高 */
   bool primary_flag;     /* 建资源时带 Flags.Primary */
   bool shared;           /* 建资源时带 Flags.SharedResource */
   unsigned allocation;   /* 子资源的 KMT 分配句柄 */
};

/* 能当显示模式的格式：与扫描格式同一对（21、22）。名字分开是为了让调用点
 * 读得出这是"模式与格式的应答"里的一条。 */
inline bool
DisplayModeFormatOk(unsigned d3d9_format)
{
   return PrimaryScanoutFormatOk(d3d9_format);
}

/* 上一次成功交给扫描的主表面。valid 为假表示设备还没交过一次。DDI 不带
 * 刷新率，只换刷新率且分配不变时这里看不出变化。 */
struct DisplayModeState {
   bool valid;
   unsigned allocation;
   unsigned format;
   unsigned width;
   unsigned height;
};

/* 处置：提交给回调，或拒绝。SUBMIT_DEGRADED 与 SUBMIT_NOT_PRIMARY 都照交，
 * 由回调与内核裁决；前两个只是要写一次原因。 */
enum ModeSwitchDecision {
   MODE_SWITCH_SUBMIT = 0,          /* 主表面标志、分配、扫描格式都对 */
   MODE_SWITCH_SUBMIT_DEGRADED,     /* 格式不可扫描：翻页会被内核降级 */
   MODE_SWITCH_SUBMIT_NOT_PRIMARY,  /* 资源没带 Flags.Primary：分配缺 Primary 位 */
   MODE_SWITCH_REJECT_NO_ALLOCATION,/* 子资源没有 KMT 分配句柄 */
};

/* 同一个新主表面按分配、格式、宽高比一次：任一变化都算换模式。 */
inline bool
DisplayModeChanged(const DisplayModePrimary &primary,
                   const DisplayModeState &previous)
{
   return !previous.valid ||
          previous.allocation != primary.allocation ||
          previous.format != primary.format ||
          previous.width != primary.width ||
          previous.height != primary.height;
}

inline ModeSwitchDecision
DecideModeSwitch(const DisplayModePrimary &primary,
                 const DisplayModeState &previous, bool *mode_changed)
{
   if (mode_changed)
      *mode_changed = DisplayModeChanged(primary, previous);

   if (!primary.allocation)
      return MODE_SWITCH_REJECT_NO_ALLOCATION;
   if (!primary.primary_flag)
      return MODE_SWITCH_SUBMIT_NOT_PRIMARY;
   if (!PrimaryScanoutFormatOk(primary.format))
      return MODE_SWITCH_SUBMIT_DEGRADED;
   return MODE_SWITCH_SUBMIT;
}

inline const char *
ModeSwitchDecisionName(ModeSwitchDecision decision)
{
   switch (decision) {
   case MODE_SWITCH_SUBMIT:              return "submit";
   case MODE_SWITCH_SUBMIT_DEGRADED:     return "submit-degraded";
   case MODE_SWITCH_SUBMIT_NOT_PRIMARY:  return "submit-not-primary";
   case MODE_SWITCH_REJECT_NO_ALLOCATION:return "reject-no-allocation";
   default:                              return "unknown";
   }
}

/* pfnSetDisplayModeCb 的一个失败码：D3DDDIERR_INCOMPATIBLEPRIVATEFORMAT
 * （0x8876087A，MAKE_D3DDDIHRESULT(2170) [SDK: um/d3dumddi.h]）。回调回它
 * 时，出参 PrivateDriverFormatAttribute 给出内核要求的
 * 私有格式属性，SDK 要求驱动把主表面转成那个属性后再调一次
 * [网页: https://learn.microsoft.com/windows-hardware/drivers/ddi/d3dumddi/
 * nc-d3dumddi-pfnd3dddi_setdisplaymodecb]。
 *
 * 本前端不做这个转换：自建分配只有标准 DXGI 格式加线性修饰符，没有私有格式
 * 属性可用；内核的 DescribeAllocation 又固定返回 PrivateDriverFormatAttribute = 0
 * （driver/alloc.c），开发板不会走到这个失败码。收到时写一次原因
 * （含内核要的属性）后把返回码原样交回运行时，不循环重试——没有可换的
 * 格式，重试只会第二次得到同一个码。 */
static const unsigned D3DDDIERR_INCOMPATIBLEPRIVATEFORMAT_VALUE = 0x8876087Au;

inline bool
SetDisplayModeHrNeedsPrivateFormat(unsigned long hr)
{
   return (unsigned)hr == D3DDDIERR_INCOMPATIBLEPRIVATEFORMAT_VALUE;
}

/* ------------------------------------------------------------------ */
/* 交帧上下文的拷贝程序登记                                     */
/* ------------------------------------------------------------------ */

/* GPU 内核驱动只在登记过拷贝模板（Escape 0xC41）的普通上下文上受理 Blt 与
 * ColorFill 呈现，没登记返回 STATUS_NOT_SUPPORTED（"blt/fill on a non-null
 * context without a present blt registration"）；只带 Flip 一类标志的帧不看
 * 登记（driver/ddi.c）。前端在交帧前按下面的判定建拷贝程序、
 * 登记，或者写原因不交，不让内核去拒。
 *
 * 拷贝程序与登记按设备记（D3D9Device 的 present_kit_* 字段）：每台设备的 pipe
 * 有自己的 panfrost 组，即自己的运行时上下文，登记落在哪个上下文就只在那个
 * 上下文上有效。组重建（panfrost_context_reinit）后上下文句柄会变，旧上下文
 * 随之销毁、内核里的登记一并释放，所以登记时记下上下文句柄，交帧时比对。 */
enum KitState {
   KIT_NOT_BUILT = 0,         /* 还没建：这台设备还没交过要登记的帧 */
   KIT_REGISTERED,            /* 已建好并登记在 registered_context 上 */
   KIT_BUILD_FAILED,          /* PresentKit_Create 回空 */
   KIT_REGISTER_FAILED,       /* 建好了但登记没成（含上下文换了之后的再登记） */
};

/* 交帧前对拷贝程序做什么。KIT_GATE_SKIP_FIRST 及以后都是"不交帧、回
 * E_FAIL"，同时是原因编号（日志按原因写第一次、之后只计数）。 */
enum KitGate {
   KIT_GATE_NOT_NEEDED = 0,   /* 没有 Blt / ColorFill 位：不经内核的拷贝，不看登记 */
   KIT_GATE_USE,              /* 已登记在这次交帧的上下文上：仍然交帧 */
   KIT_GATE_BUILD,            /* 建拷贝程序并登记给这次交帧的上下文 */
   KIT_GATE_REREGISTER,       /* 已建好，但交帧的上下文换了：登记给新上下文 */
   KIT_GATE_SKIP_FIRST,
   KIT_GATE_SKIP_COLORFILL = KIT_GATE_SKIP_FIRST,
                              /* 带 ColorFill：内核的 GPU 拷贝路线只做 Blt */
   KIT_GATE_SKIP_FORMAT,      /* 源格式不在 GPU 拷贝接的范围里 */
   KIT_GATE_SKIP_UNAVAILABLE, /* 这份 DLL 没编拷贝程序（软件档） */
   KIT_GATE_SKIP_BUILD_FAILED,      /* 本设备建拷贝程序失败过 */
   KIT_GATE_SKIP_REGISTER_FAILED,   /* 本设备登记失败过 */
   KIT_GATE_SKIP_PROCESS_OFF, /* 本进程别的设备失败过，本设备不再建 */
   KIT_GATE_COUNT,
};

static const unsigned KIT_GATE_SKIP_COUNT =
   (unsigned)KIT_GATE_COUNT - (unsigned)KIT_GATE_SKIP_FIRST;

/* D3DDDIFORMAT 值 [SDK: shared/d3dukmdt.h]。窗口后备缓冲走自建分配，
 * 分配记录里的格式经 D3D9Alloc.h 的 format_to_dxgi 换成 DXGI 值，内核再换回
 * D3DDDIFORMAT 选模板：21 / 22 走普通模板，31 走 10 位转换模板（第 2 版登记）；
 * 16 位与 8 位格式内核按"格式不认识"拒（driver/surfdesc.h、
 * driver/dispout_calc.c）。 */
static const unsigned KIT_FMT_A8R8G8B8 = 21u;
static const unsigned KIT_FMT_X8R8G8B8 = 22u;
static const unsigned KIT_FMT_A2B10G10R10 = 31u;

inline bool
GpuCopyFormatOk(unsigned d3d9_format)
{
   return d3d9_format == KIT_FMT_A8R8G8B8 || d3d9_format == KIT_FMT_X8R8G8B8 ||
          d3d9_format == KIT_FMT_A2B10G10R10;
}

struct KitQuery {
   unsigned flags_value;          /* D3DDDI_PRESENTFLAGS.Value */
   unsigned src_format;           /* 源资源的 D3DDDIFORMAT 原值 */
   bool kit_compiled;             /* DLL 里有 PresentKit.cpp */
   unsigned state;                /* 本设备的 KitState */
   bool process_off;              /* 本进程已有设备建或登记失败 */
   uint64_t registered_context;   /* 登记时的运行时上下文句柄（KIT_REGISTERED 时有效） */
   uint64_t present_context;      /* 这次交帧的运行时上下文句柄 */
};

/* 调用前 DecidePath 已返回 PRESENT_RUNTIME_CB（回调、源分配、非多采样、上下文
 * 都在）：交不出去的帧不该触发建拷贝程序。判定顺序：要不要登记 → 帧本身能
 * 不能走 GPU 拷贝（ColorFill、格式）→ DLL 有没有拷贝程序 → 本设备的失败状态
 * → 建、用还是再登记。
 *
 * 最后一步与 D3D10/11 前端共用 PresentKitScreen.h 的 PresentKitStepFor（还没建
 * 时建，已登记时比对登记与交帧的上下文）。两个前端对整进程停用的取舍不同：
 * D3D10/11 有 GDI 读回可退，整进程停用连已登记的设备一起退；D3D9 的 Blt 帧没有
 * 别的路，已登记的设备不受整进程停用影响（它的登记在自己的上下文上仍然有效），
 * 所以只对还没建的设备把 process_off 交给 PresentKitStepFor。 */
inline KitGate
DecideKitGate(const KitQuery &q)
{
   if (!(q.flags_value & (PRESENT_BLT | PRESENT_COLORFILL)))
      return KIT_GATE_NOT_NEEDED;
   if (q.flags_value & PRESENT_COLORFILL)
      return KIT_GATE_SKIP_COLORFILL;
   if (!GpuCopyFormatOk(q.src_format))
      return KIT_GATE_SKIP_FORMAT;
   if (!q.kit_compiled)
      return KIT_GATE_SKIP_UNAVAILABLE;
   if (q.state == KIT_BUILD_FAILED)
      return KIT_GATE_SKIP_BUILD_FAILED;
   if (q.state == KIT_REGISTER_FAILED)
      return KIT_GATE_SKIP_REGISTER_FAILED;

   const bool registered = q.state == KIT_REGISTERED;
   switch (PresentKitStepFor(
              registered ? 1u : 0u, !registered && q.process_off,
              (const void *)(uintptr_t)q.registered_context,
              (const void *)(uintptr_t)q.present_context)) {
   case PRESENT_KIT_STEP_USE:
      return KIT_GATE_USE;
   case PRESENT_KIT_STEP_BUILD:
      return KIT_GATE_BUILD;
   case PRESENT_KIT_STEP_REREGISTER:
      return KIT_GATE_REREGISTER;
   default:
      /* 还没建且整进程停用（交帧的上下文由 DecidePath 保证不为空） */
      return KIT_GATE_SKIP_PROCESS_OFF;
   }
}

/* KIT_GATE_BUILD / KIT_GATE_REREGISTER 做完之后本设备的状态。built 只对
 * KIT_GATE_BUILD 有意义（再登记时拷贝程序已经在）。 */
inline KitState
KitStateAfter(KitGate action, bool built, bool registered)
{
   if (action == KIT_GATE_BUILD && !built)
      return KIT_BUILD_FAILED;
   return registered ? KIT_REGISTERED : KIT_REGISTER_FAILED;
}

/* 建或登记失败一次就停用整个进程的建：失败原因（屏、架构、编译、内核拒登记）
 * 对同进程的其它设备一样成立，每台设备重试只会重复同一串日志（与 D3D10/11
 * 前端同一口径）。 */
inline bool
KitFailureStopsProcess(KitState state)
{
   return state == KIT_BUILD_FAILED || state == KIT_REGISTER_FAILED;
}

inline const char *
KitStateName(unsigned state)
{
   switch (state) {
   case KIT_NOT_BUILT:       return "not-built";
   case KIT_REGISTERED:      return "registered";
   case KIT_BUILD_FAILED:    return "build-failed";
   case KIT_REGISTER_FAILED: return "register-failed";
   default:                  return "unknown";
   }
}

/* 日志里的名字：reason=<名字>。KIT_GATE_NOT_NEEDED 与 USE / BUILD / REREGISTER
 * 不写 skip 行，名字只用于设备销毁时的汇总行。 */
inline const char *
KitGateName(KitGate gate)
{
   switch (gate) {
   case KIT_GATE_NOT_NEEDED:           return "not-needed";
   case KIT_GATE_USE:                  return "registered";
   case KIT_GATE_BUILD:                return "build";
   case KIT_GATE_REREGISTER:           return "reregister";
   case KIT_GATE_SKIP_COLORFILL:       return "colorfill-not-on-gpu-copy";
   case KIT_GATE_SKIP_FORMAT:          return "format-not-on-gpu-copy";
   case KIT_GATE_SKIP_UNAVAILABLE:     return "no-copy-program-in-this-build";
   case KIT_GATE_SKIP_BUILD_FAILED:    return "copy-program-build-failed";
   case KIT_GATE_SKIP_REGISTER_FAILED: return "present-blt-register-failed";
   case KIT_GATE_SKIP_PROCESS_OFF:     return "copy-program-off-in-process";
   default:                            return "unknown";
   }
}

/* present skipped 行里与帧有关的字段（D3D9Resource.cpp 写这一行）。放在纯逻辑
 * 头里，单测能按开发板的取值核对写出来的样子。返回 snprintf 的返回值。 */
inline int
FormatKitSkipFields(char *out, size_t cap, KitGate gate, unsigned state,
                    unsigned format, unsigned width, unsigned height,
                    unsigned flags_value)
{
   return snprintf(out, cap, "reason=%s kit_state=%s format=%u %ux%u flags=0x%08x",
                   KitGateName(gate), KitStateName(state), format, width, height,
                   flags_value);
}

/* ------------------------------------------------------------------ */
/* Present1 的翻页间隔                                                  */
/* ------------------------------------------------------------------ */

/* 翻页间隔的定义域（常量值在全屏翻页一节）：翻页间隔由运行时送进内核的呈现
 * 结构，驱动的交帧回调没有这个字段 [SDK: um/d3dumddi.h]，前端只记
 * 超范围取值，不据此拒绝。 */
inline bool
FlipIntervalDefined(unsigned interval)
{
   return interval <= FLIP_INTERVAL_MAX_DEFINED;
}

/* ------------------------------------------------------------------ */
/* Flush1 的标志                                                        */
/* ------------------------------------------------------------------ */

/* D3DDDI_FLUSH_FLAGS 只定义 TRIM_MEMORY（0x2），0 是普通 flush，其余位未定义
 * [SDK: um/d3dumddi.h]。本前端没有驻留管理：TRIM 请求只能照冲并
 * 记一次原因；头文件未规定未定义位的处置，按保守口径照冲 [推断]，记一次
 * 取值。两个判定都按 SDK 取值逐个进单测。 */
static const unsigned FLUSH1_TRIM_MEMORY = 0x00000002u;

inline bool
Flush1TrimRequested(unsigned flags)
{
   return (flags & FLUSH1_TRIM_MEMORY) != 0;
}

inline unsigned
Flush1UnknownBits(unsigned flags)
{
   return flags & ~FLUSH1_TRIM_MEMORY;
}

} /* namespace d3d10umd_d9present */

#endif /* D3D10UMD_D3D9_PRESENT_H */
