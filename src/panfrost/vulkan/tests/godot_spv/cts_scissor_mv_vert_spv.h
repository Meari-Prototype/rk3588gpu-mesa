/*
 * Copyright (c) 2016 The Khronos Group Inc.
 * Copyright (c) 2014 The Android Open Source Project
 * SPDX-License-Identifier: Apache-2.0
 */

/* gpu-win：CTS dEQP-VK.fragment_operations.scissor.multi_viewport.*（源码
 * vktFragmentOperationsScissorMultiViewportTests.cpp 的 initPrograms）的顶点着色器：
 * 只把颜色传给几何着色器，不写 gl_Position。
 * 编译命令 glslc --target-env=vulkan1.1 -O。 */
#pragma once

#include <stdint.h>

#define CTS_SCISSOR_MV_VERT_SPV_WORDS 75u

static const uint32_t cts_scissor_mv_vert_spv[] = {
   0x07230203u, 0x00010300u, 0x000d000bu, 0x0000000du, 0x00000000u, 0x00020011u,
   0x00000001u, 0x0006000bu, 0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu,
   0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u, 0x0007000fu, 0x00000000u,
   0x00000004u, 0x6e69616du, 0x00000000u, 0x00000009u, 0x0000000bu, 0x00040047u,
   0x00000009u, 0x0000001eu, 0x00000000u, 0x00040047u, 0x0000000bu, 0x0000001eu,
   0x00000000u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u,
   0x00030016u, 0x00000006u, 0x00000020u, 0x00040017u, 0x00000007u, 0x00000006u,
   0x00000004u, 0x00040020u, 0x00000008u, 0x00000003u, 0x00000007u, 0x0004003bu,
   0x00000008u, 0x00000009u, 0x00000003u, 0x00040020u, 0x0000000au, 0x00000001u,
   0x00000007u, 0x0004003bu, 0x0000000au, 0x0000000bu, 0x00000001u, 0x00050036u,
   0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200f8u, 0x00000005u,
   0x0004003du, 0x00000007u, 0x0000000cu, 0x0000000bu, 0x0003003eu, 0x00000009u,
   0x0000000cu, 0x000100fdu, 0x00010038u,
};
