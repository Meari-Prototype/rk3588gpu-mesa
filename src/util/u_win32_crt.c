/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：D12-PVK-LINK

/*
 * 驱动 DLL 私有 CRT 实例的错误输出设置。用途、为什么只在静态 CRT 时设、为什么
 * 保留 _CALL_REPORTFAULT，见 u_win32_crt.h。
 */

#include "u_win32_crt.h"

#include <stdlib.h>

/* 编译宏由 src/util/meson.build 按 b_vscrt 与链接参数给出，本文件只在那里编译。
 * 没有这个宏时无法判断 CRT 是不是私有的，宁可编译失败也不猜。 */
#ifndef MESA_WIN32_PRIVATE_UCRT
#error "MESA_WIN32_PRIVATE_UCRT must be defined by src/util/meson.build"
#endif

/* _DLL 表示按 /MD 编译，CRT 一定来自共享的 DLL；与构建系统的判定矛盾时停止。
 * 反过来不成立：混合 CRT（/MT 编译、链接时换成 ucrt.lib）也没有 _DLL，UCRT 却来自
 * ucrtbase.dll，所以不能只凭 _DLL 判定。 */
#if MESA_WIN32_PRIVATE_UCRT && defined(_DLL)
#error "MESA_WIN32_PRIVATE_UCRT is 1 but the CRT is the DLL one (_DLL)"
#endif

bool
util_win32_crt_report_to_stderr(void)
{
#if MESA_WIN32_PRIVATE_UCRT
   /* 错误输出写标准错误，不弹消息框；assert 失败后仍 abort。 */
   _set_error_mode(_OUT_TO_STDERR);
   /* 只清掉写 abort 消息（调试版 CRT 用它弹框）；_CALL_REPORTFAULT 不在掩码里，
    * 保持原值（发行版 UCRT 的初值就是它），abort 仍然快速失败并生成 WER 转储。 */
   _set_abort_behavior(0, _WRITE_ABORT_MSG);
   return true;
#else
   return false;
#endif
}
