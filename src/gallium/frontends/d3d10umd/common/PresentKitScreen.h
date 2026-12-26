/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * PresentKitScreen.h --
 *    认 panfrost 屏的纯逻辑（PC 单测 PresentKitScreen_test.cpp，
 *    不依赖 D3D / gallium）。
 *
 *    拷贝程序只有 panfrost 屏能建：Mali 的编码只有 panfrost 有。认屏要比
 *    screen->get_device_vendor()，而它返回的不是驱动名：panfrost 固定回
 *    "Arm"，llvmpipe 与 softpipe 指向 get_vendor、回 "mesa"。拿驱动名
 *    "panfrost" 去比，Mali 屏也会被拒。
 *
 *    用驱动名比对时出现过这个情形：开发板日志写 `present kit: screen vendor
 *    Arm is not panfrost; the present path keeps GDI readback`，拷贝程序没有
 *    建成，内核的登记、GPU 拷贝与提交路径都没有走到（开发板实测）。
 * 文档：D3D-PRES-BLT
 */

#ifndef D3D10UMD_PRESENT_KIT_SCREEN_H
#define D3D10UMD_PRESENT_KIT_SCREEN_H

#include <string.h>

/* 厂商串是不是 panfrost 屏。panfrost 的 get_device_vendor 固定回 "Arm"
 * （src/gallium/drivers/panfrost/pan_screen.c）；本树里只有这一处回
 * "Arm"。软件屏把 get_device_vendor 指向 get_vendor，回 "mesa"
 * （src/gallium/drivers/llvmpipe/lp_screen.c 与
 * src/gallium/drivers/softpipe/sp_screen.c）。
 * 空指针 = 调用方没取到厂商串，按不通过处理。 */
inline bool
ScreenVendorIsPanfrost(const char *device_vendor)
{
   return device_vendor && strcmp(device_vendor, "Arm") == 0;
}

/* 交帧前对本设备拷贝程序的处理，两个前端共用：D3D10/11 前端的 Device.cpp
 * d3d10umd_present_kit 与 D3D9 前端的 D3D9Present.h DecideKitGate（它先判帧本身与
 * 失败状态，再调本函数）。state：0 = 还没建，1 = 已建并登记，2 = 建或登记失败；
 * process_off = 这台设备按整进程停用处理（本进程有设备建或登记失败过；D3D9 前端
 * 只对还没建的设备这样传）；registered_context / present_context = 登记时与这一帧
 * 交帧用的运行时上下文。panfrost 的组重建后上下文换了，旧上下文连同登记一起没了，
 * 要在新上下文上再登记。 */
enum PresentKitStep {
   PRESENT_KIT_STEP_NONE = 0,     /* 不用拷贝程序：失败过，或没有交帧上下文 */
   PRESENT_KIT_STEP_USE,          /* 已登记在这个上下文上，直接用 */
   PRESENT_KIT_STEP_BUILD,        /* 第一次用：建并登记 */
   PRESENT_KIT_STEP_REREGISTER,   /* 已建，上下文换了：在新上下文上再登记 */
};

inline PresentKitStep
PresentKitStepFor(unsigned state, bool process_off, const void *registered_context,
                  const void *present_context)
{
   if (state == 2 || process_off || !present_context)
      return PRESENT_KIT_STEP_NONE;
   if (state == 0)
      return PRESENT_KIT_STEP_BUILD;
   return registered_context == present_context ? PRESENT_KIT_STEP_USE
                                                : PRESENT_KIT_STEP_REREGISTER;
}

#endif /* D3D10UMD_PRESENT_KIT_SCREEN_H */
