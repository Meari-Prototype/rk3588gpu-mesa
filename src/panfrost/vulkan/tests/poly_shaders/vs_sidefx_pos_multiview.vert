/*
 * Copyright (c) 2020 The Khronos Group Inc.
 * Copyright (c) 2020 Valve Corporation.
 * Copyright (c) 2023 LunarG, Inc.
 * Copyright (c) 2023 Nintendo
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * 开发板多视图渲染通道里既写内存又写位置的顶点着色器原样副本——隐式声明（不
 * 声明 gl_PerVertex 块），按 gl_ViewIndex 给每个视图各一个计数槽，函数体写位置并
 * 做一次原子加。开发板的用例是 dEQP-VK.pipeline.monolithic.no_position.
 * implicit_declarations.ssbo_writes.multiview.v1（两个视图，3 个顶点）；开发板实测
 * 走硬件顶点着色器时每个视图的计数是 4，判据要求 3。
 *
 * 编译（在 src\panfrost\vulkan\tests\poly_shaders 下）：
 *   C:\VulkanSDK\1.4.363.0\Bin\glslc.exe --target-env=vulkan1.1 -o vs_sidefx_pos_multiview.spv vs_sidefx_pos_multiview.vert
 *   python ..\..\..\..\..\..\..\tests\tools\spv2h.py vs_sidefx_pos_multiview.spv vs_sidefx_pos_multiview_spv.h vs_sidefx_pos_multiview_spv
 */
// 文档：VK-GTS-VSSE
#version 450
#extension GL_EXT_multiview : require
layout (set=0, binding=0, std430) buffer StorageBlock { uint counters[8]; } ssbo;
layout (location=0) in vec4 in_pos;
void main (void)
{
    gl_Position = in_pos;
    atomicAdd(ssbo.counters[0 * 2 + gl_ViewIndex], 1);
}
