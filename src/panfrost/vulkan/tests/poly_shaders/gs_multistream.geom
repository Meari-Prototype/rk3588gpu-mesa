/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 几何着色器四段拆分的离线编译用例：两条流。
 *
 * 编译（在本目录下）：
 *   C:\VulkanSDK\1.4.363.0\Bin\glslc.exe --target-env=vulkan1.2 -fshader-stage=geom -o gs_multistream.spv gs_multistream.geom
 *   python ..\..\..\..\..\..\..\tests\tools\spv2h.py gs_multistream.spv gs_multistream_spv.h gs_multistream_spv
 *
 * 用例要点：
 *   - 流 0 发三角形带，流 1 发一条线：poly 要把流号编进输出索引，
 *     rast 要从索引里取回流号（load_rasterization_stream）。
 */
// 文档：VK-GTS-GEOM
#version 450

layout(triangles) in;
layout(triangle_strip, max_vertices = 6) out;

layout(location = 0) in vec4 v_color[];

layout(location = 0) out vec3 g_color;
layout(stream = 1, location = 1) out vec3 g_stream1_color;

void main()
{
   for (int i = 0; i < 3; i++) {
      gl_Position = gl_in[i].gl_Position;
      g_color = v_color[i].rgb;
      EmitStreamVertex(0);
   }

   EndStreamPrimitive(0);

   gl_Position = gl_in[0].gl_Position;
   g_stream1_color = v_color[0].rgb;
   EmitStreamVertex(1);
   EndStreamPrimitive(1);
}
