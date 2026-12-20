/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 只做原子、而且用了原子返回值的顶点着色器。返回值进了位置，
 * 编译器不会把它折成"结果没用到的原子"（那一种另由 bifrost_nir_lower_vs_atomics
 * 处理，见 src/panfrost/compiler/bifrost/bifrost_compile.c）。
 *
 * 编译（在 src\panfrost\vulkan\tests\poly_shaders 下）：
 *   C:\VulkanSDK\1.4.363.0\Bin\glslc.exe --target-env=vulkan1.1 -o vs_sidefx_atomic.spv vs_sidefx_atomic.vert
 *   python ..\..\..\..\..\..\..\tests\tools\spv2h.py vs_sidefx_atomic.spv vs_sidefx_atomic_spv.h vs_sidefx_atomic_spv
 */
// 文档：VK-GTS-VSSE
#version 450

layout(std430, set = 0, binding = 1) buffer Counters { uint counter; };

void main()
{
   const uint old = atomicAdd(counter, 1u);
   const uint id = uint(gl_VertexIndex);

   const vec2 p = vec2(float(id & 1u), float((id >> 1u) & 1u));
   /* 原子返回值折进位置的亚像素偏移：用上了返回值，原子就不能省。 */
   gl_Position = vec4(p + vec2(float(old & 1u) * 1e-6, 0.0), 0.0, 1.0);
}
