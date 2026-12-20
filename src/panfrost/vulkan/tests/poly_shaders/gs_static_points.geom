/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 几何着色器四段拆分的离线编译用例：点输入、点输出，静态数量。
 *
 * 编译（在本目录下）：
 *   C:\VulkanSDK\1.4.363.0\Bin\glslc.exe --target-env=vulkan1.2 -fshader-stage=geom -o gs_static_points.spv gs_static_points.geom
 *   python ..\..\..\..\..\..\..\tests\tools\spv2h.py gs_static_points.spv gs_static_points_spv.h gs_static_points_spv
 *
 * 用例要点：
 *   - 每次调用恒发一个点，数量是常数：形状应当是静态的，主 GS 允许为空。
 *   - 写 gl_Layer、gl_ViewportIndex、gl_PrimitiveID：rast 输出修正要只留 .x。
 */
// 文档：VK-GTS-GEOM
#version 450

layout(points) in;
layout(points, max_vertices = 1) out;

layout(location = 0) in vec4 v_color[];

layout(location = 0) out vec3 g_color;

void main()
{
   gl_Position = gl_in[0].gl_Position;
   g_color = v_color[0].rgb;
   gl_Layer = 2;
   gl_ViewportIndex = 1;
   gl_PrimitiveID = gl_PrimitiveIDIn;
   EmitVertex();
   EndPrimitive();
}
