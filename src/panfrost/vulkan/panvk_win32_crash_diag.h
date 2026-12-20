/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK

#ifndef PANVK_WIN32_CRASH_DIAG_H
#define PANVK_WIN32_CRASH_DIAG_H

#include <stdbool.h>

/* 进程崩溃前往标准错误写一行原因的诊断，只在 Windows 上有。
 *
 * 用途：一致性测试的进程中途退出、标准错误里没有断言或异常行时，查不出是哪个
 * 模块的哪条指令出的错。环境变量 RK_VK_CRASH_DIAG=1 时，建第一个 Vulkan 实例
 * 时登记两个处理器，之后进程里的致命异常（访问违例、栈溢出、非法指令、除零、堆
 * 损坏等）与 abort() 各写一行：异常码、访问违例的读写与目标地址、出错指令所在的
 * 模块名与偏移，以及调用栈每一帧的模块名与偏移。处理器只写这一行，不处理异常：
 * 异常仍然交给后面的处理器，进程仍然退出。只写前 4 次。
 *
 * 不设环境变量时什么都不登记。处理器对整个进程生效，应用自己处理的访问违例也
 * 会被写出来，因此不作缺省。
 */

/* 建实例时调用；进程内只登记一次。返回登记了没有 */
bool panvk_win32_crash_diag_init(void);

#endif
