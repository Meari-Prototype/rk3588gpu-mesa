/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 软件顶点着色器变体的离线编译用例。
 *
 * 编译（在 本目录 下）：
 *   C:\VulkanSDK\1.4.363.0\Bin\glslc.exe --target-env=vulkan1.2 -fshader-stage=vert -o sw_vs.spv sw_vs.vert
 *   python ..\..\..\..\..\..\..\tests\tools\spv2h.py sw_vs.spv sw_vs_spv.h sw_vs_spv
 *
 * 用例要点：读一个属性、写 gl_Position 与一个 varying，并读 gl_VertexIndex 与
 * gl_InstanceIndex。软件变体要替换这两个号，所以两个都要在 NIR 里出现。
 */
// 文档：VK-RAST-CLIP
#version 450

layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec2 a_uv;

layout(location = 0) out vec2 v_uv;
layout(location = 1) flat out int v_index;

void main()
{
   v_index = gl_VertexIndex + gl_InstanceIndex;
   v_uv = a_uv;
   gl_Position = vec4(a_pos, 1.0);
}
