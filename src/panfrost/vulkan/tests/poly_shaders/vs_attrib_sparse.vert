/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 只读位置 0、15、16、31 四个顶点属性的顶点着色器。位置 15 是 OpenGL 通用属性的
 * 最后一个（VERT_ATTRIB_GENERIC15），16 换算后与 VERT_ATTRIB_EDGEFLAG 同值，31 是
 * Vulkan 设备报 32 个属性时的最后一个；属性号之间留空洞，核对驱动按位置取属性号、
 * 不按读到的个数紧排。
 *
 * 编译（在 src\panfrost\vulkan\tests\poly_shaders 下）：
 *   C:\VulkanSDK\1.4.363.0\Bin\glslc.exe --target-env=vulkan1.1 -o vs_attrib_sparse.spv vs_attrib_sparse.vert
 *   python ..\..\..\..\..\..\..\tests\tools\spv2h.py vs_attrib_sparse.spv vs_attrib_sparse_spv.h vs_attrib_sparse_spv
 */
// 文档：VK-CMD-GFX
#version 450

layout(location = 0) in vec4 a0;
layout(location = 15) in vec4 a15;
layout(location = 16) in vec4 a16;
layout(location = 31) in vec4 a31;

void main()
{
   gl_Position = a0 + a15 + a16 + a31;
}
