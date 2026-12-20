/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * PresentHwq.h --
 *    系统打开硬件调度时，DXGI 呈现的一帧交给哪个回调。纯逻辑，不依赖
 *    windows.h、D3D 与 gallium；PC 单测是同目录的 PresentHwq_test.cpp。
 *    现场的回调调用与日志在 DxgiFns.cpp 的 PresentHwqCb。
 *
 *    一、两套同名回调，只用 DXGI 回调表的一套
 *    硬件队列的两个呈现回调各有两份，参数结构不同：
 *      DXGI 回调表 DXGI_DDI_BASE_CALLBACKS 的 pfnSubmitPresentToHwQueueCb、
 *      pfnSubmitPresentBltToHwQueueCb，结构里有 pDXGIContext，调用方按
 *      "Fill this with the value in DXGI_DDI_ARG_PRESENT.pDXGIContext" 原样填
 *      [SDK: um/dxgiddi.h 的 DXGIDDICB_SUBMITPRESENTBLTTOHWQUEUE、
 *      DXGIDDICB_SUBMITPRESENTTOHWQUEUE 与 DXGI_DDI_BASE_CALLBACKS]。微软文档把这两个列为 DXGI 回调
 *      [参考: ext-src/windows-driver-docs/windows-driver-docs-pr/display/
 *      supporting-the-dxgi-ddi.md:48]。
 *      设备回调表 D3DDDI_DEVICECALLBACKS 的同名两项，结构里没有 pDXGIContext
 *      [SDK: um/d3dumddi.h 的 D3DDDICB_SUBMITPRESENTBLTTOHWQUEUE、
 *      D3DDDICB_SUBMITPRESENTTOHWQUEUE 与 D3DDDI_DEVICECALLBACKS]。
 *    pDXGIContext 是运行时认出"这一帧属于哪条交换链、哪种呈现模型"的唯一依据
 *    [SDK: um/dxgiddi.h 的 DXGI_DDI_ARG_PRESENT]。DXGI 的三条呈现路（Flip、Blt、合成）交的都是
 *    DXGI 交换链的帧，所以三条路都用 DXGI 表的那一份；设备表那一份认不出交换链，
 *    不用 [推断]。
 *
 *    二、选择规则（SelectPresentHwqCallback）
 *      1. 渲染所用的组没有硬件队列记录（系统没有打开硬件调度）：pfnPresentCb。
 *      2. 否则：DXGI 表的 pfnSubmitPresentToHwQueueCb（WDDM 2.5.2 的广播入口，
 *         本驱动只交一条队列）→ DXGI 表的 pfnSubmitPresentBltToHwQueueCb
 *         （WDDM 2.4.2 的单队列入口）→ pfnPresentCb。
 *    先选广播入口、再选单队列入口的理由见模块文档
 *    rk3588gpu-win/docs/umd-common/kmod-win/hwq-native/design.md 的"呈现"一节。选中的回调
 *    返回失败时由调用方在同一帧改用 pfnPresentCb。
 *
 *    三、DXGI 表里这两项能不能读（DxgiHwqCallbackReadable）
 *    这两项在 DXGI_DDI_BASE_CALLBACKS 的末尾，分别由 WDDM 2.4.2 与 2.5.2 的守卫
 *    包裹 [SDK: um/dxgiddi.h 的 DXGI_DDI_BASE_CALLBACKS]。运行时按驱动建设备时收下的接口给表，
 *    接口低于对应版本时不读这一项，按指针为 NULL 处理：
 *      pfnSubmitPresentBltToHwQueueCb  接口 >= 0x000b0025（WDDM 2.4）
 *      pfnSubmitPresentToHwQueueCb     接口 >= 0x000b0026（WDDM 2.5）
 *    接口值的写法 [SDK: um/d3d10umddi.h 的 D3DWDDM2_4_DDI_INTERFACE_VERSION、
 *    D3DWDDM2_5_DDI_INTERFACE_VERSION]。接口版本与表长的对应关系
 *    没有文档写明 [推断]。
 * 文档：D3D-PRES-BLT
 */

#ifndef D3D10UMD_PRESENT_HWQ_H
#define D3D10UMD_PRESENT_HWQ_H

namespace d3d10umd_present_hwq {

/* 三条交 pfnPresentCb 的呈现路，与 DxgiFns.cpp 的 PresentCbSubmit 的调用处
 * 一一对应。下标也用于日志前缀与每路的首行记录。 */
enum Path {
   PATH_FLIP = 0,
   PATH_BLT = 1,
   PATH_COMPOSE = 2,
   PATH_COUNT = 3,
};

/* 选中的回调。CB_PRESENT_CB = 不走硬件队列，用 DXGI 表的 pfnPresentCb */
enum Callback {
   CB_PRESENT_CB = 0,
   CB_DXGI_SUBMIT_PRESENT,       /* DXGI 表 pfnSubmitPresentToHwQueueCb */
   CB_DXGI_SUBMIT_PRESENT_BLT,   /* DXGI 表 pfnSubmitPresentBltToHwQueueCb */
};

/* 选中 CB_PRESENT_CB 的原因 */
enum Reason {
   REASON_SELECTED = 0,       /* 选中了硬件队列回调 */
   REASON_NO_HW_QUEUE,        /* 组没有硬件队列记录：系统没有打开硬件调度 */
   REASON_CALLBACKS_NULL,     /* DXGI 表里两个回调都不可用 */
};

struct Inputs {
   bool has_hw_queue;           /* 渲染所用的组有硬件队列记录 */
   bool dxgi_submit_present;    /* DXGI 表的项可读且非 NULL */
   bool dxgi_submit_present_blt;
};

struct Decision {
   Callback callback;
   Reason reason;
};

/* 接口门槛：取值见文件头第三节 */
static const unsigned DDI_INTERFACE_WDDM2_4 = 0x000b0025;
static const unsigned DDI_INTERFACE_WDDM2_5 = 0x000b0026;

/* DXGI 表里的硬件队列呈现回调能不能读。broadcast = true 问
 * pfnSubmitPresentToHwQueueCb，false 问 pfnSubmitPresentBltToHwQueueCb。
 * interface32 是 D3D10DDIARG_CREATEDEVICE.Interface。 */
inline bool
DxgiHwqCallbackReadable(unsigned interface32, bool broadcast)
{
   return interface32 >= (broadcast ? DDI_INTERFACE_WDDM2_5 : DDI_INTERFACE_WDDM2_4);
}

/* 日志里一个回调项的状态：0 = 指针为 NULL，1 = 非 NULL，2 = 接口低于门槛、不读 */
inline unsigned
CallbackState(bool readable, bool non_null)
{
   if (!readable)
      return 2u;
   return non_null ? 1u : 0u;
}

inline Decision
SelectPresentHwqCallback(const Inputs &in)
{
   Decision d = { CB_PRESENT_CB, REASON_NO_HW_QUEUE };

   if (!in.has_hw_queue)
      return d;
   if (in.dxgi_submit_present)
      d.callback = CB_DXGI_SUBMIT_PRESENT;
   else if (in.dxgi_submit_present_blt)
      d.callback = CB_DXGI_SUBMIT_PRESENT_BLT;
   d.reason = d.callback == CB_PRESENT_CB ? REASON_CALLBACKS_NULL : REASON_SELECTED;
   return d;
}

/* 选中的回调带不带进度值：只有 2.4.2 的单队列入口带 HwQueueProgressFenceId */
inline bool
CallbackTakesProgress(Callback cb)
{
   return cb == CB_DXGI_SUBMIT_PRESENT_BLT;
}

/* 日志里的回调名 */
inline const char *
CallbackName(Callback cb)
{
   switch (cb) {
   case CB_PRESENT_CB: return "PresentCb";
   case CB_DXGI_SUBMIT_PRESENT: return "dxgi.SubmitPresentToHwQueue";
   case CB_DXGI_SUBMIT_PRESENT_BLT: return "dxgi.SubmitPresentBltToHwQueue";
   }
   return "?";
}

/* 日志里的路名，与 Present(hwq) 行的写法相同 */
inline const char *
PathName(Path path)
{
   switch (path) {
   case PATH_FLIP: return "flip";
   case PATH_BLT: return "blt";
   case PATH_COMPOSE: return "comp";
   case PATH_COUNT: break;
   }
   return "?";
}

/* 日志里的原因 */
inline const char *
ReasonName(Reason r)
{
   switch (r) {
   case REASON_SELECTED: return "hardware queue callback selected";
   case REASON_NO_HW_QUEUE: return "hardware scheduling off: the group has no hardware queue";
   case REASON_CALLBACKS_NULL: return "hardware queue present callbacks unavailable";
   }
   return "?";
}

/* 每台设备、每条路第一次呈现时写一行路径说明：logged 是设备上的位图，
 * 本路第一次时置位并返回 true */
inline bool
PathLogDue(unsigned *logged, Path path)
{
   const unsigned bit = 1u << (unsigned)path;

   if (*logged & bit)
      return false;
   *logged |= bit;
   return true;
}

} /* namespace d3d10umd_present_hwq */

#endif /* D3D10UMD_PRESENT_HWQ_H */
