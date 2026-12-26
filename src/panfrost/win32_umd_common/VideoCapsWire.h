/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoCapsWire.h --
 *    视频能力接线的前端一步：把一次适配器键开关读数
 *    （d3d10umd_policy::RegSwitchRead，即 UmdAdapterRules.h 的
 *    ParseAdapterRegistrySwitch 的结果）换成公共层 VideoCaps.h 的 SwitchKind。
 *    从种类到能力计划的入参（SwitchPresentFromKind / SwitchValueFromKind）、
 *    VpHwAllowed 与汇总行的短词（SwitchKindText）仍在公共层。
 *
 *    为什么放在前端一侧：读数类型属于前端（同目录的 UmdAdapterRules.h），视频
 *    公共层（src/rockchip/vcore）不得包含前端的头；依赖方向是"前端 → 公共层"。
 *    函数仍放在命名空间 d3d10umd_vidcaps 里，调用点的代码不用改。
 *
 *    调用方三个：D3D11 的 VideoCaps.cpp、D3D9 的 D3D9VideoCaps.cpp（这两处经
 *    d3d10umd 的 VideoCapsWire.h 转发头）、D3D12 的
 *    src/panfrost/d3d12/d3d12_video_facts.cpp。单测：D3D9VideoCaps_test.cpp 第 22、26 组。
 *
 *    只包含定义读数的同目录 UmdAdapterRules.h（能单独编译），不包含 d3d10umd 的
 *    聚合头 UmdPolicy.h。"VideoCaps.h" 经包含方已有的 src/rockchip/vcore 包含目录
 *    解析；它要 dxva.h，包含本头之前先有 <windows.h>。C++ 专用。
 */
// 文档：VID-D11V-CAPS

#pragma once

#ifndef WIN32_UMD_COMMON_VIDEO_CAPS_WIRE_H
#define WIN32_UMD_COMMON_VIDEO_CAPS_WIRE_H

#include "UmdAdapterRules.h"
#include "VideoCaps.h"

namespace d3d10umd_vidcaps {

inline int
SwitchKindFromRead(const ::d3d10umd_policy::RegSwitchRead &r)
{
   if (r.state == ::d3d10umd_policy::REG_SWITCH_ON)
      return SWITCH_KIND_ON;
   if (r.state == ::d3d10umd_policy::REG_SWITCH_OFF)
      return SWITCH_KIND_OFF_VALUE;
   switch (r.why) {
   case ::d3d10umd_policy::REG_SWITCH_WHY_INVALID_HANDLE:
      return SWITCH_KIND_NOT_READY;
   case ::d3d10umd_policy::REG_SWITCH_WHY_NOT_DWORD:
      return SWITCH_KIND_WRONG_TYPE;
   case ::d3d10umd_policy::REG_SWITCH_WHY_NO_CALLBACK:
      return SWITCH_KIND_NO_CALLBACK;
   case ::d3d10umd_policy::REG_SWITCH_WHY_CALL_FAILED:
      return SWITCH_KIND_CALL_FAILED;
   case ::d3d10umd_policy::REG_SWITCH_WHY_STATUS:
      return SWITCH_KIND_BAD_STATUS;
   default: /* NO_VALUE_HANDLE / NOT_FOUND / WRONG_QUERY / NOT_READ 都按键里没值 */
      return SWITCH_KIND_MISSING;
   }
}

} /* namespace d3d10umd_vidcaps */

#endif /* WIN32_UMD_COMMON_VIDEO_CAPS_WIRE_H */
