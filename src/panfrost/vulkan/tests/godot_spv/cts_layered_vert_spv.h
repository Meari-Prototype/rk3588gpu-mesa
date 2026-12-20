/*
 * Copyright (c) 2019 Google Inc.
 * Copyright (c) 2019 The Khronos Group Inc.
 * Copyright (c) 2014 The Android Open Source Project
 * SPDX-License-Identifier: Apache-2.0
 */

/* gpu-win：CTS dEQP-VK.geometry.layered.*.render_to_default_layer（源码 vktGeometryLayeredRenderingTests.cpp
 * 的 initPrograms）：顶点着色器是空的 main，什么也不写。
 * 编译命令 glslc --target-env=vulkan1.1 -O。 */
#pragma once

#include <stdint.h>

#define CTS_LAYERED_VERT_SPV_WORDS 35u

static const uint32_t cts_layered_vert_spv[] = {
   0x07230203u, 0x00010300u, 0x000d000bu, 0x00000006u, 0x00000000u, 0x00020011u,
   0x00000001u, 0x0006000bu, 0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu,
   0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u, 0x0005000fu, 0x00000000u,
   0x00000004u, 0x6e69616du, 0x00000000u, 0x00020013u, 0x00000002u, 0x00030021u,
   0x00000003u, 0x00000002u, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u,
   0x00000003u, 0x000200f8u, 0x00000005u, 0x000100fdu, 0x00010038u,
};
