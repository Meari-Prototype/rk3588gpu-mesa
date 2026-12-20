/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 只写存储缓冲的顶点着色器。用来核对"顶点阶段写内存"这条选路
 * 与软件变体的编译。
 *
 * 没有顶点输入：单测不必模拟驱动的属性降低（panvk_lower_load_vs_input 是静态函数），
 * 位置直接由顶点号算出。
 *
 * 编译（在 src\panfrost\vulkan\tests\poly_shaders 下）：
 *   C:\VulkanSDK\1.4.363.0\Bin\glslc.exe --target-env=vulkan1.1 -o vs_sidefx_store.spv vs_sidefx_store.vert
 *   python ..\..\..\..\..\..\..\tests\tools\spv2h.py vs_sidefx_store.spv vs_sidefx_store_spv.h vs_sidefx_store_spv
 */
// 文档：VK-GTS-VSSE
#version 450

layout(std430, set = 0, binding = 0) buffer Store { uint store[]; };

void main()
{
   const uint id = uint(gl_VertexIndex);
   store[id] = id * 3u + 1u;

   const vec2 p = vec2(float(id & 1u), float((id >> 1u) & 1u));
   gl_Position = vec4(p, 0.0, 1.0);
}
