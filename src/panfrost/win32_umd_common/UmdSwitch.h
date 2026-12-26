/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * UmdSwitch.h --
 *    职责：开关读数的三个小判定：环境变量恰为 "1"（EnvFlagIsOne）、恰为 "0"
 *    （EnvFlagIsZero），开关文件的 GetFileAttributesA 结果（SwitchAttrsEnabled）。
 *    D3D10/11 前端（d3d10umd 的 UmdCaps.h、UmdResPolicy.h 与本目录的 UmdDeny.h）与
 *    D3D12 前端（src/panfrost/d3d12/d3d12_policy.cpp）共用；只依赖标准头。
 *    C++ 专用（命名空间 d3d10umd_policy）。
 * 文档：D3D
 */
#pragma once

#ifndef WIN32_UMD_COMMON_UMD_SWITCH_H
#define WIN32_UMD_COMMON_UMD_SWITCH_H

#include <stddef.h>

namespace d3d10umd_policy {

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

/* GetFileAttributesA 的返回值 → 开 / 关：存在且不是目录 = 开。
 * INVALID_FILE_ATTRIBUTES = 0xFFFFFFFF，FILE_ATTRIBUTE_DIRECTORY = 0x10 */
inline bool
SwitchAttrsEnabled(unsigned long attrs)
{
   return attrs != 0xFFFFFFFFul && !(attrs & 0x10ul);
}

} /* namespace d3d10umd_policy */

#endif /* WIN32_UMD_COMMON_UMD_SWITCH_H */
