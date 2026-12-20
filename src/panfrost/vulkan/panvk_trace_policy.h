/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-DEV

#ifndef PANVK_TRACE_POLICY_H
#define PANVK_TRACE_POLICY_H

#include <stdbool.h>

/* rk3588gpu-win：RKVKTRACE 的取值判定。环境变量不设（NULL）、空串与恰好
 * "0" 时不开跟踪；其余非空文本（含 "1"）都开。纯函数，单测
 * tests/panvk_trace_switch_test.c 逐个传入取值；系统侧读环境变量在
 * panvk_instance.c 的 panvk_trace_on。 */
static inline bool
panvk_trace_switch_on(const char *text)
{
   return text != NULL && text[0] != '\0' &&
          !(text[0] == '0' && text[1] == '\0');
}

#endif /* PANVK_TRACE_POLICY_H */
