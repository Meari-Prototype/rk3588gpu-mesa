/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 普通的顶点着色器：把一个 2D 位置写到裁剪空间，另写一个随位置变化的颜色给片元段。
 *
 * 供 panvk_mesh_compile_test 编译后取二进制的摘要：它不用网格与任务着色器，
 * 改动这两段的代码不应改变它的编译结果。
 *
 * 编译（Vulkan SDK 1.4.363.0，在本目录下执行）：
 *   C:\VulkanSDK\1.4.363.0\Bin\glslc.exe --target-env=vulkan1.2 -o plain_vs.spv plain_vs.vert
 *   python -I ..\..\..\..\..\..\..\tests\tools\spv2h.py plain_vs.spv plain_vs_spv.h plain_vs_spv
 */
// 文档：VK-GTS-MESH
#version 450

layout(location = 0) in vec2 a_pos;
layout(location = 0) out vec4 v_color;

void main()
{
   gl_Position = vec4(a_pos, 0.0, 1.0);
   v_color = vec4(a_pos * 0.5 + 0.5, 0.25, 1.0);
}
