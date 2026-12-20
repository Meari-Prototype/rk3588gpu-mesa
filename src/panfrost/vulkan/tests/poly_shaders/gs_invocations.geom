/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 几何着色器四段拆分的离线编译用例：invocations = 4。
 *
 * 编译（在本目录下）：
 *   C:\VulkanSDK\1.4.363.0\Bin\glslc.exe --target-env=vulkan1.2 -fshader-stage=geom -o gs_invocations.spv gs_invocations.geom
 *   python ..\..\..\..\..\..\..\tests\tools\spv2h.py gs_invocations.spv gs_invocations_spv.h gs_invocations_spv
 *
 * 用例要点：
 *   - 每次调用的 4 个实例各发一个点，层号取实例号：poly 要先展开实例再选形状。
 */
// 文档：VK-GTS-GEOM
#version 450

layout(invocations = 4) in;
layout(points) in;
layout(points, max_vertices = 1) out;

layout(location = 0) in vec4 v_color[];

layout(location = 0) out vec3 g_color;

void main()
{
   gl_Position = gl_in[0].gl_Position;
   g_color = v_color[0].rgb;
   gl_Layer = gl_InvocationID;
   EmitVertex();
   EndPrimitive();
}
