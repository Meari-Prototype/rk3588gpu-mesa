/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 几何着色器四段拆分的离线编译用例：带内存副作用。
 *
 * 编译（在 mesa\src\mesa-vk-rast.t1-t13\src\panfrost\vulkan\tests\poly_shaders 下）：
 *   C:\VulkanSDK\1.4.363.0\Bin\glslc.exe --target-env=vulkan1.2 -fshader-stage=geom -o gs_sidefx.spv gs_sidefx.geom
 *   python ..\..\..\..\..\..\..\tests\tools\spv2h.py gs_sidefx.spv gs_sidefx_spv.h gs_sidefx_spv
 *
 * 用例要点：
 *   - 四类写各一条：存储缓冲写、结果没用到的原子、结果用到的原子、存储图像写。
 *   - 写出现在 EmitVertex 之前，与真实的几何着色器同序（vkgeom 的 sidefx_gs.geom
 *     也是先写、后发顶点）。
 *   - 每次调用恒发三个顶点，但发顶点之前有写存储缓冲的 if，poly 判形状时数不出常数
 *     个索引：形状为动态（离线单测按 POLY_GS_SHAPE_DYNAMIC_INDEXED 断言）。
 */
// 文档：VK-GTS-VSSE
#version 450

layout(std430, set = 0, binding = 0) buffer Store { uint store[]; };
layout(std430, set = 0, binding = 1) buffer Counters { uint counter; };
layout(std430, set = 0, binding = 2) buffer Results { uint result; };

layout(rgba32f, set = 0, binding = 3) uniform image2D img;

layout(triangles) in;
layout(triangle_strip, max_vertices = 3) out;

layout(location = 0) in vec3 v_color[];

layout(location = 0) out vec3 g_color;

void main()
{
   const uint n = uint(gl_PrimitiveIDIn);

   if (n < 4096u)
      store[n] = n * 7u + 3u;

   atomicAdd(counter, 1u);
   result = atomicAdd(counter, 2u);

   imageStore(img, ivec2(int(n) & 63, 0), vec4(1.0, 0.5, 0.25, 1.0));

   for (int i = 0; i < 3; i++) {
      gl_Position = gl_in[i].gl_Position;
      g_color = v_color[i];
      EmitVertex();
   }

   EndPrimitive();
}
