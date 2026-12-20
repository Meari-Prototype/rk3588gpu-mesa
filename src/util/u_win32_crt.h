/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：D12-PVK-LINK

/*
 * 驱动 DLL 私有 C 运行库（CRT）实例的错误输出设置（只在 Windows 上编译）。
 *
 * 用途：驱动按 debugoptimized 构建，assert 生效。UCRT 的 assert 在错误模式为
 * _OUT_TO_DEFAULT 时按本 CRT 实例的程序类型决定输出：控制台程序写标准错误，其余
 * 弹 "Abort/Retry/Ignore" 消息框（UCRT 源码 startup/assert.cpp 的 common_assert）。
 * 静态链接进 DLL 的 CRT 实例没有人调用 _set_app_type（只有 EXE 的启动代码调用），
 * 程序类型停在"未知"，于是即使应用是控制台程序，驱动里的 assert 也弹消息框；经
 * ssh 运行时无人应答，进程挂住到超时。本函数把这个私有实例的错误模式改为
 * _OUT_TO_STDERR，assert 失败时写一行到标准错误后仍然 abort。
 *
 * 只在本模块的 UCRT 静态链接进 DLL（CRT 实例为本 DLL 私有）时设置：UCRT 来自
 * 系统共享的 ucrtbase.dll 时，错误模式与 abort 行为是整个进程共用的，改了会改变
 * 应用自己的 CRT 行为。判定由构建系统按 b_vscrt 与链接参数给出编译宏
 * MESA_WIN32_PRIVATE_UCRT（src/util/meson.build 写明判定方法）。
 *
 * 保留 _CALL_REPORTFAULT：abort 时仍以快速失败（__fastfail，
 * FAST_FAIL_FATAL_APP_EXIT）结束进程，WER 仍然生成转储；转储是开发板上定位驱动内
 * assert 的依据，不能关。
 *
 * 只写 CRT 的两个全局量，不加载库、不取锁，可以在 DllMain 的
 * DLL_PROCESS_ATTACH 里调用。
 */

#ifndef U_WIN32_CRT_H
#define U_WIN32_CRT_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifdef _WIN32

/*
 * 本模块的 CRT 为私有实例时，把错误模式设为 _OUT_TO_STDERR、清掉
 * _WRITE_ABORT_MSG（保留 _CALL_REPORTFAULT），返回 true；CRT 为进程共享时什么
 * 都不改，返回 false。每个 DLL 在 DLL_PROCESS_ATTACH 里调用一次。
 */
bool
util_win32_crt_report_to_stderr(void);

#endif /* _WIN32 */

#ifdef __cplusplus
}
#endif

#endif /* U_WIN32_CRT_H */
