/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 写存储图像的顶点着色器。vkgeom 的 -sidefx 组没有图像写的用例
 * （见 rk3588gpu-win/docs/vulkan/gs-tess-so/vs-side-effects/testing.md 的已知限制），这个着色器是
 * 为单测新写的。
 *
 * 编译（在 src\panfrost\vulkan\tests\poly_shaders 下）：
 *   C:\VulkanSDK\1.4.363.0\Bin\glslc.exe --target-env=vulkan1.1 -o vs_sidefx_image.spv vs_sidefx_image.vert
 *   python ..\..\..\..\..\..\..\tests\tools\spv2h.py vs_sidefx_image.spv vs_sidefx_image_spv.h vs_sidefx_image_spv
 */
// 文档：VK-GTS-VSSE
#version 450

layout(rgba8, set = 0, binding = 2) uniform writeonly image2D img;

void main()
{
   const uint id = uint(gl_VertexIndex);
   imageStore(img, ivec2(int(id & 7u), int(id >> 3u)), vec4(1.0, 0.5, 0.25, 1.0));

   const vec2 p = vec2(float(id & 1u), float((id >> 1u) & 1u));
   gl_Position = vec4(p, 0.0, 1.0);
}
