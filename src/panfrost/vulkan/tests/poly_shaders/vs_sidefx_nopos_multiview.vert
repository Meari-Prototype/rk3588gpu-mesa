/*
 * Copyright (c) 2020 The Khronos Group Inc.
 * Copyright (c) 2020 Valve Corporation.
 * Copyright (c) 2023 LunarG, Inc.
 * Copyright (c) 2023 Nintendo
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * 开发板 np3 的顶点着色器原样副本——隐式声明（不声明
 * gl_PerVertex 块），多视图渲染通道里按 gl_ViewIndex 给每个视图各一个计数槽，函数体
 * 只做一次原子加，不写位置。开发板的用例是 dEQP-VK.pipeline.monolithic.no_position.
 * implicit_declarations.ssbo_writes.multiview.v0（ShaderSource）：
 *
 *
 * 编译（在 src\panfrost\vulkan\tests\poly_shaders 下）：
 *   C:\VulkanSDK\1.4.363.0\Bin\glslc.exe --target-env=vulkan1.1 -o vs_sidefx_nopos_multiview.spv vs_sidefx_nopos_multiview.vert
 *   python ..\..\..\..\..\..\..\tests\tools\spv2h.py vs_sidefx_nopos_multiview.spv vs_sidefx_nopos_multiview_spv.h vs_sidefx_nopos_multiview_spv
 */
// 文档：VK-GTS-VSSE
#version 450
#extension GL_EXT_multiview : require

layout (set=0, binding=0, std430) buffer StorageBlock { uint counters[8]; } ssbo;
layout (location=0) in vec4 in_pos;

void main (void)
{
    atomicAdd(ssbo.counters[0 * 2 + gl_ViewIndex], 1);
}
