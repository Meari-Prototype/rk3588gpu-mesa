/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9CapsPanBridge.c --
 *    只给 D3D9Caps_test.cpp（单测）用，不编进 DLL。
 *    pan_format.h 的两张 v10 表声明按包含语言给链接，C++ 的测试 TU 直接引
 *    会拿到 C++ 修饰的符号、链不到 C 编译的 pan_format.c，所以经桥函数把
 *    真表地址与 tile buffer 公式递过去；表本身由 pan_format.c（PAN_ARCH=10，
 *    与 DLL 里同一份）编进本测试可执行档。
 * 文档：D9-LOAD-CAPS
 */
#include "pan_format.h"

const void *
d3d9caps_pan_pipe_format_v10(void)
{
   return pan_pipe_format_v10;
}

const void *
d3d9caps_pan_blendable_formats_v10(void)
{
   return pan_blendable_formats_v10;
}
