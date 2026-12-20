/*
 * Copyright (c) 2020 The Khronos Group Inc.
 * Copyright (c) 2020 Valve Corporation.
 * Copyright (c) 2023 LunarG, Inc.
 * Copyright (c) 2023 Nintendo
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * 开发板 np1 / np4 的顶点着色器原样副本——显式声明
 * gl_PerVertex 块（位置、点大小、裁剪与剔除距离），函数体只做一次原子加，不写位置。
 * 开发板的用例是 dEQP-VK.pipeline.monolithic.no_position.explicit_declarations.
 * ssbo_writes.single_view.v0：
 * np4.qpa 的 ShaderSource）。
 *
 * 只去掉了一处：开发板的声明块后面带 `;`（`};`），glslc 接受，这里照抄。
 *
 * 编译（在 src\panfrost\vulkan\tests\poly_shaders 下）：
 *   C:\VulkanSDK\1.4.363.0\Bin\glslc.exe --target-env=vulkan1.1 -o vs_sidefx_nopos_explicit.spv vs_sidefx_nopos_explicit.vert
 *   python ..\..\..\..\..\..\..\tests\tools\spv2h.py vs_sidefx_nopos_explicit.spv vs_sidefx_nopos_explicit_spv.h vs_sidefx_nopos_explicit_spv
 */
// 文档：VK-GTS-VSSE
#version 450

layout (set=0, binding=0, std430) buffer StorageBlock { uint counters[4]; } ssbo;
layout (location=0) in vec4 in_pos;

out gl_PerVertex
{
    vec4 gl_Position;
    float gl_PointSize;
    float gl_ClipDistance[];
    float gl_CullDistance[];
};

void main (void)
{
    atomicAdd(ssbo.counters[0], 1);
}
