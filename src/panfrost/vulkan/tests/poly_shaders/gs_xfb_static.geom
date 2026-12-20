/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 几何着色器四段拆分的离线编译用例：带流输出，输出数量固定。
 *
 * 编译（在本目录下）：
 *   C:\VulkanSDK\1.4.363.0\Bin\glslc.exe --target-env=vulkan1.2 -fshader-stage=geom -o gs_xfb_static.spv gs_xfb_static.geom
 *   python ..\..\..\..\..\..\..\tests\tools\spv2h.py gs_xfb_static.spv gs_xfb_static_spv.h gs_xfb_static_spv
 *
 * 用例要点：
 *   - 每次调用恒发两个顶点，输出数量是常数：不需要 count 段，pre-GS 仍要推进偏移。
 *   - 流输出的变量带 XfbBuffer / XfbOffset 装饰，运行库据此建 nir_xfb_info。
 */
// 文档：VK-GTS-XFB
#version 450

layout(triangles) in;
layout(triangle_strip, max_vertices = 2) out;

layout(location = 0) in vec4 v_color[];

layout(location = 0, xfb_buffer = 0, xfb_offset = 0) out vec3 g_color;

void main()
{
   for (int i = 0; i < 2; i++) {
      gl_Position = gl_in[i].gl_Position;
      g_color = v_color[i].rgb;
      EmitVertex();
   }

   EndPrimitive();
}
