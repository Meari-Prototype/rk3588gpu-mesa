/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 几何着色器四段拆分的离线编译用例：三角形输入、三角形带输出。
 *
 * 编译（在本目录下）：
 *   C:\VulkanSDK\1.4.363.0\Bin\glslc.exe --target-env=vulkan1.2 -fshader-stage=geom -o gs_dynamic.spv gs_dynamic.geom
 *   python ..\..\..\..\..\..\..\tests\tools\spv2h.py gs_dynamic.spv gs_dynamic_spv.h gs_dynamic_spv
 *
 * 用例要点：
 *   - 写 gl_Layer 与 gl_PrimitiveID，rast 输出修正要处理这两个单分量整数。
 *   - 最后一个顶点按输入位置决定发不发，输出数量不是常数：形状为动态，
 *     主 GS 必须编出非空二进制。
 */
// 文档：VK-GTS-GEOM
#version 450

layout(triangles) in;
layout(triangle_strip, max_vertices = 6) out;

layout(location = 0) in vec3 v_color[];

layout(location = 0) out vec3 g_color;

void main()
{
   for (int i = 0; i < 3; i++) {
      gl_Position = gl_in[i].gl_Position;
      g_color = v_color[i];
      gl_Layer = 1;
      gl_PrimitiveID = gl_PrimitiveIDIn;
      EmitVertex();
   }

   if (gl_in[0].gl_Position.x > 0.5) {
      gl_Position = gl_in[2].gl_Position;
      g_color = v_color[2];
      gl_Layer = 1;
      gl_PrimitiveID = gl_PrimitiveIDIn;
      EmitVertex();
   }

   EndPrimitive();
}
