/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 几何着色器四段拆分的离线编译用例：线输入、线带输出，静态数量。
 *
 * 编译（在本目录下）：
 *   C:\VulkanSDK\1.4.363.0\Bin\glslc.exe --target-env=vulkan1.2 -fshader-stage=geom -o gs_static_lines.spv gs_static_lines.geom
 *   python ..\..\..\..\..\..\..\tests\tools\spv2h.py gs_static_lines.spv gs_static_lines_spv.h gs_static_lines_spv
 *
 * 用例要点：
 *   - 每次调用恒发两个顶点组成一条线，数量是常数。
 *   - 输出线带：rast 的图元大小与索引由 poly 的静态形状决定。
 */
// 文档：VK-GTS-GEOM
#version 450

layout(lines) in;
layout(line_strip, max_vertices = 2) out;

layout(location = 0) in vec4 v_color[];

layout(location = 0) out vec3 g_color;

void main()
{
   for (int i = 0; i < 2; i++) {
      gl_Position = gl_in[i].gl_Position;
      g_color = v_color[i].rgb;
      EmitVertex();
   }

   EndPrimitive();
}
