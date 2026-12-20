/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 几何着色器四段拆分的离线编译用例：带流输出，输出数量不固定。
 *
 * 编译（在本目录下）：
 *   C:\VulkanSDK\1.4.363.0\Bin\glslc.exe --target-env=vulkan1.2 -fshader-stage=geom -o gs_xfb_dynamic.spv gs_xfb_dynamic.geom
 *   python ..\..\..\..\..\..\..\tests\tools\spv2h.py gs_xfb_dynamic.spv gs_xfb_dynamic_spv.h gs_xfb_dynamic_spv
 *
 * 用例要点：
 *   - 最后一个顶点按输入位置决定发不发，输出数量不是常数：要 count 段与前缀和，
 *     pre-GS 按可用空间截断并推进偏移。
 *   - 流输出的变量带 XfbBuffer / XfbOffset 装饰。
 */
// 文档：VK-GTS-XFB
#version 450

layout(triangles) in;
layout(triangle_strip, max_vertices = 6) out;

layout(location = 0) in vec4 v_color[];

layout(location = 0, xfb_buffer = 0, xfb_offset = 0) out vec3 g_color;

void main()
{
   for (int i = 0; i < 3; i++) {
      gl_Position = gl_in[i].gl_Position;
      g_color = v_color[i].rgb;
      EmitVertex();
   }

   if (gl_in[0].gl_Position.x > 0.5) {
      gl_Position = gl_in[2].gl_Position;
      g_color = v_color[2].rgb;
      EmitVertex();
   }

   EndPrimitive();
}
