/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9Lost.h --
 *    D3D9 设备丢失与移除的纯判定（D3D9State.cpp、
 *    D3D9Resource.cpp、D3D9Draw.cpp 调用，单测 D3D9Lost_test.cpp）。
 *
 *    三种进入方式：
 *      1. 运行时回调返回"设备已走"一类错误码（pfnPresentCb、pfnAllocateCb、
 *         pfnDeallocateCb、pfnSetDisplayModeCb）。D3DDDIERR_DEVICEREMOVED
 *         [SDK: um/d3dumddi.h 的 D3DDDIERR_DEVICEREMOVED] 与内核的 STATUS_DEVICE_REMOVED
 *         （0xC00002B6）是终态；D3D9 运行时给应用看的 D3DERR_DEVICELOST 一族
 *         按可恢复的丢失处理（DDI 回调通常不返回它们，收到时也照判）。
 *      2. 全屏翻页（只带 Flip 一类标志的帧，D3D9Present.h 的 PresentModelFor）
 *         交帧失败。全屏独占失去焦点时运行时会先把设备置成丢失，之后
 *         Reset 重建资源；驱动侧把这次失败记成可恢复的丢失，运行时 Reset
 *         重建主表面（CreateResource 带 Flags.Primary）时清除。
 *      3. pipe 的复位状态：pipe->get_device_reset_status 读到非 PIPE_NO_RESET
 *         （p_defines.h 的 PIPE_RESET_STATUS 取值）即按设备移除处理。panfrost 置这个状态的来源
 *         不只内核：内核报组故障、组超时、设备移除或栅栏读到 TDR 饱和值时置，
 *         用户态在提交失败之后读回被拒、查组状态失败时也置。移除行按
 *         FormatResetCause 写出来源与最近一次提交失败的原因，不把用户态的
 *         失败写成内核复位。
 *
 *    状态机：OK → LOST（可恢复，运行时 Reset 重建主表面时返回 OK）→ REMOVED
 *    （终态，任何后续 Reset 都不清）。REMOVED 一旦进入就不再降级。
 *
 *    之后各入口的返回：LOST 与 REMOVED 都返回 D3DDDIERR_DEVICEREMOVED
 *    （0x88760870，D3D9 DDI 唯一的"设备已走"错误码；运行时把它交给应用时
 *    就是 D3DERR_DEVICEREMOVED 0x88760870）。资源创建与 SetDisplayMode 在
 *    LOST 下放行——运行时 Reset 的资源重建只以 CreateResource/SetDisplayMode
 *    的形式到达驱动，挡住它们设备就恢复不了；REMOVED 下仍挡住。
 *
 *    这里不依赖 windows.h / WDK 头 / gallium，码值写死并注明出处，
 *    D3D9State.cpp 用 static_assert 与 SDK 头对齐。
 *
 *    开发板未收到过 D3D9 的丢失与移除返回码（D3D9 探针 -removed/-fs 也
 *    未收到）。单测按 SDK 逐值输入，实收值未验证；判定口径见
 *    rk3588gpu-win/docs/d3d9/present/device-lost/。
 * 文档：D9-PRES-LOST
 */

#ifndef D3D10UMD_D3D9_LOST_H
#define D3D10UMD_D3D9_LOST_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace d3d10umd_d9lost {

/* ------------------------------------------------------------------ */
/* 1. SDK 的错误码                                                      */
/* ------------------------------------------------------------------ */

/* D3DDDIERR_*：MAKE_HRESULT(1, 0x876, code) = 0x88760000 | code
 * [SDK: um/d3dumddi.h 的 D3DDDIERR_*]。逐个写死，单测逐值核对；用到哪几个由
 * ClassifyCallbackHr 决定，其余值只为"按各返回码输入"的覆盖与以后查表。
 * 最后两个不走 MAKE_D3DDDIHRESULT，直接取内核的图形错误码
 * [SDK: um/d3dumddi.h 的 D3DDDIERR_* 与 shared/winerror.h 的内核图形错误码]。 */
static const unsigned long D3DDDIERR_OUTOFVIDEOMEMORY_VALUE = 0x8876017Cu;
static const unsigned long D3DDDIERR_WASSTILLDRAWING_VALUE = 0x8876021Cu;
static const unsigned long D3DDDIERR_NOTAVAILABLE_VALUE = 0x8876086Au;
static const unsigned long D3DDDIERR_INVALIDCALL_VALUE = 0x8876086Cu;
static const unsigned long D3DDDIERR_DEVICEREMOVED_VALUE = 0x88760870u;
static const unsigned long D3DDDIERR_PRIVILEGEDINSTRUCTION_VALUE = 0x88760871u;
static const unsigned long D3DDDIERR_INVALIDINSTRUCTION_VALUE = 0x88760872u;
static const unsigned long D3DDDIERR_INVALIDHANDLE_VALUE = 0x88760873u;
static const unsigned long D3DDDIERR_CANTEVICTPINNEDALLOCATION_VALUE = 0xC0262109u;
static const unsigned long D3DDDIERR_CANTRENDERLOCKEDALLOCATION_VALUE = 0xC0262111u;
static const unsigned long D3DDDIERR_INVALIDUSERBUFFER_VALUE = 0x88760879u;
static const unsigned long D3DDDIERR_INCOMPATIBLEPRIVATEFORMAT_VALUE = 0x8876087Au;
static const unsigned long D3DDDIERR_UNSUPPORTEDOVERLAY_VALUE = 0x8876087Bu;
static const unsigned long D3DDDIERR_UNSUPPORTEDOVERLAYFORMAT_VALUE = 0x8876087Cu;
static const unsigned long D3DDDIERR_UNSUPPORTEDCRYPTO_VALUE = 0x8876087Eu;
static const unsigned long D3DDDIERR_APPLICATIONERROR_VALUE = 0x88760885u;
static const unsigned long D3DDDIERR_OUTOFHWPROTECTEDMEMORY_VALUE = 0x88760887u;

/* 内核侧的设备移除码。d3d9 运行时把查询回的 0xC00002B6 折成
 * D3DERR_DEVICEREMOVED（0x88760870）[推断]；
 * 回调表把它原样交给用户态驱动时，pan_wddm_xport_d3dddi.c 也按这个码折算。
 * 值见 include/winddk/winddk_compat.h 的 STATUS_DEVICE_REMOVED。 */
static const unsigned long STATUS_DEVICE_REMOVED_VALUE = 0xC00002B6u;

/* D3D9 运行时给应用看的设备状态码 （开发板实测）。DDI 回调正常
 * 只返回 D3DDDIERR_*，这四个值收进来只为防御：回调把运行时码透传上来时
 * 仍能判。DEVICELOST / DEVICENOTRESET / DEVICEHUNG 是可恢复的丢失
 * （运行时允许 Reset），DRIVERINTERNALERROR 也按丢失处理，Reset 后可再试。 */
static const unsigned long D3DERR_DEVICELOST_VALUE = 0x88760868u;
static const unsigned long D3DERR_DEVICENOTRESET_VALUE = 0x88760869u;
static const unsigned long D3DERR_DEVICEHUNG_VALUE = 0x88760874u;
static const unsigned long D3DERR_DRIVERINTERNALERROR_VALUE = 0x88760827u;

/* ------------------------------------------------------------------ */
/* 2. 回调结果的分类                                                    */
/* ------------------------------------------------------------------ */

enum CallbackResult {
   CALLBACK_OK = 0,          /* 成功：不改设备状态 */
   CALLBACK_FAILED,          /* 失败，但与设备是否还在无关 */
   CALLBACK_DEVICE_LOST,     /* 可恢复的丢失：Reset 重建资源后清 */
   CALLBACK_DEVICE_REMOVED,  /* 终态：之后的入口一直回错误码 */
};

/* 把回调的 HRESULT 分类。成功按符号位判（S_FALSE 一类也是成功）；设备
 * 移除只有两个码：DDI 的 D3DDDIERR_DEVICEREMOVED 与内核的
 * STATUS_DEVICE_REMOVED。其余失败一律 CALLBACK_FAILED——只有全屏翻页失败
 * 才在 StateForCallback 里升级成丢失，别的失败不该锁死设备。 */
inline CallbackResult
ClassifyCallbackHr(unsigned long hr)
{
   if ((int32_t)hr >= 0)
      return CALLBACK_OK;
   if (hr == D3DDDIERR_DEVICEREMOVED_VALUE ||
       hr == STATUS_DEVICE_REMOVED_VALUE)
      return CALLBACK_DEVICE_REMOVED;
   if (hr == D3DERR_DEVICELOST_VALUE ||
       hr == D3DERR_DEVICENOTRESET_VALUE ||
       hr == D3DERR_DEVICEHUNG_VALUE ||
       hr == D3DERR_DRIVERINTERNALERROR_VALUE)
      return CALLBACK_DEVICE_LOST;
   return CALLBACK_FAILED;
}

/* ------------------------------------------------------------------ */
/* 3. 设备状态机                                                        */
/* ------------------------------------------------------------------ */

enum DeviceState {
   DEVICE_OK = 0,
   DEVICE_LOST,       /* 可恢复：全屏丢失；Reset 重建主表面时清 */
   DEVICE_REMOVED,    /* 终态：整卡复位、适配器移除 */
};

/* 两个状态合并：REMOVED 优先，其次 LOST。OK 不与任何东西合并掉已有状态
 * （LOST/REMOVED 粘滞到清除点）。 */
inline unsigned
NextState(unsigned current, unsigned incoming)
{
   if (current == DEVICE_REMOVED || incoming == DEVICE_REMOVED)
      return DEVICE_REMOVED;
   if (current == DEVICE_LOST || incoming == DEVICE_LOST)
      return DEVICE_LOST;
   return DEVICE_OK;
}

/* 一次回调之后的状态。fullscreen_flip = 这帧是全屏翻页（只带 Flip 一类
 * 标志，不是窗口 Blt）。全屏翻页失败按丢失处理：全屏独占的 Present 失败
 * 就是失去焦点/独占模式那一类，运行时随后会用 Reset 重建；窗口帧的普通
 * 失败不改设备状态，回设备移除/丢失码时照判，窗口路径与加本判定之前相同。 */
inline unsigned
StateForCallback(unsigned state, unsigned long hr, bool fullscreen_flip)
{
   switch (ClassifyCallbackHr(hr)) {
   case CALLBACK_DEVICE_REMOVED:
      return NextState(state, DEVICE_REMOVED);
   case CALLBACK_DEVICE_LOST:
      return NextState(state, DEVICE_LOST);
   case CALLBACK_FAILED:
      return fullscreen_flip ? NextState(state, DEVICE_LOST) : state;
   case CALLBACK_OK:
   default:
      return state;
   }
}

/* 运行时 Reset 的资源重建观察点：新主表面（CreateResource 带
 * Flags.Primary）建出来时调用。可恢复的丢失在这里清除；REMOVED 是终态，
 * 不清（移除后运行时的 Reset 也无法创建资源）。 */
inline unsigned
StateAfterResetRebuild(unsigned state)
{
   return state == DEVICE_LOST ? DEVICE_OK : state;
}

/* ------------------------------------------------------------------ */
/* 4. 之后的入口怎么回                                                  */
/* ------------------------------------------------------------------ */

/* allow_lost：这条入口在可恢复的丢失下是否放行。资源创建、OpenResource 与
 * SetDisplayMode 放行（运行时 Reset 的重建只经这几条路到达驱动），其余
 * 提交与状态入口都挡。REMOVED 下一切入口都挡。返回 0 = S_OK。 */
inline unsigned long
EntryResultHr(unsigned state, bool allow_lost)
{
   if (state == DEVICE_REMOVED)
      return D3DDDIERR_DEVICEREMOVED_VALUE;
   if (state == DEVICE_LOST && !allow_lost)
      return D3DDDIERR_DEVICEREMOVED_VALUE;
   return 0;
}

inline bool
EntryAllowed(unsigned state, bool allow_lost)
{
   return EntryResultHr(state, allow_lost) == 0;
}

/* ------------------------------------------------------------------ */
/* 5. 整卡复位的判定                                                    */
/* ------------------------------------------------------------------ */

/* pipe_reset_status 的 PIPE_NO_RESET = 0，其余三个（guilty / innocent /
 * unknown）都是"组被复位过"（p_defines.h 的 PIPE_RESET_STATUS 取值）。
 * D3D10/11 前端的 CheckDeviceLost 对任一非零状态报
 * D3DDDIERR_DEVICEREMOVED，D3D9 同口径：整卡复位后
 * 设备按移除处理。 */
static const unsigned RESET_STATUS_NONE = 0u;

inline bool
PipeResetIsRemoval(unsigned reset_status)
{
   return reset_status != RESET_STATUS_NONE;
}

/* pipe_reset_status 的名字（p_defines.h 的次序：0 无、1 guilty、
 * 2 innocent、3 unknown），日志用。 */
inline const char *
ResetStatusName(unsigned reset_status)
{
   switch (reset_status) {
   case 0u:
      return "none";
   case 1u:
      return "guilty";
   case 2u:
      return "innocent";
   case 3u:
      return "unknown";
   default:
      return "out-of-range";
   }
}

/* panfrost 记下的复位来源是不是内核报的：来源串以 "kernel-" 开头的（组故障、
 * 组超时、设备移除、栅栏等待报设备丢失）是内核侧，其余（读回被拒、查组状态
 * 失败、故障注入）是用户态判出来的。来源为 NULL（没记）时回 -1。 */
inline int
ResetSourceIsKernel(const char *source)
{
   if (!source)
      return -1;
   return strncmp(source, "kernel-", 7) == 0 ? 1 : 0;
}

/* 设备移除行的来源细节：status=<名字> cause=<来源> kernel=yes|no|unknown，
 * 有提交失败时再加 last_submit_failure="<原因>"。source 与 submit_failure
 * 可为 NULL（软件屏、没记来源、从没提交失败）。buf 至少 1 字节；写不下时截断。 */
inline void
FormatResetCause(char *buf, size_t size, unsigned reset_status,
                 const char *source, const char *submit_failure)
{
   const int kernel = ResetSourceIsKernel(source);

   if (!buf || size == 0)
      return;
   if (submit_failure) {
      snprintf(buf, size,
               "status=%s cause=%s kernel=%s last_submit_failure=\"%s\"",
               ResetStatusName(reset_status), source ? source : "unrecorded",
               kernel < 0 ? "unknown" : (kernel ? "yes" : "no"),
               submit_failure);
   } else {
      snprintf(buf, size, "status=%s cause=%s kernel=%s",
               ResetStatusName(reset_status), source ? source : "unrecorded",
               kernel < 0 ? "unknown" : (kernel ? "yes" : "no"));
   }
}

/* ------------------------------------------------------------------ */
/* 6. 日志用的名字（程序输出用英文）                                    */
/* ------------------------------------------------------------------ */

inline const char *
DeviceStateName(unsigned state)
{
   switch (state) {
   case DEVICE_OK:
      return "ok";
   case DEVICE_LOST:
      return "lost";
   case DEVICE_REMOVED:
      return "removed";
   default:
      return "unknown";
   }
}

inline const char *
CallbackResultName(unsigned result)
{
   switch (result) {
   case CALLBACK_OK:
      return "ok";
   case CALLBACK_FAILED:
      return "failed";
   case CALLBACK_DEVICE_LOST:
      return "device-lost";
   case CALLBACK_DEVICE_REMOVED:
      return "device-removed";
   default:
      return "unknown";
   }
}

} /* namespace d3d10umd_d9lost */

#endif /* D3D10UMD_D3D9_LOST_H */
