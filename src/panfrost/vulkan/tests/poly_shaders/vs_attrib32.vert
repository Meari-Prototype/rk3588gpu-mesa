/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 读 32 个顶点属性（位置 0～31）的顶点着色器。形状同一致性测试
 * pipeline.*.vertex_input.max_attributes.32_attributes：每个位置一个输入，全部参与
 * 输出，编译器不会删掉任何一个。用来核对驱动把位置 16～31 换成属性号 16～31。
 *
 * 编译（在 src\panfrost\vulkan\tests\poly_shaders 下）：
 *   C:\VulkanSDK\1.4.363.0\Bin\glslc.exe --target-env=vulkan1.1 -o vs_attrib32.spv vs_attrib32.vert
 *   python ..\..\..\..\..\..\..\tests\tools\spv2h.py vs_attrib32.spv vs_attrib32_spv.h vs_attrib32_spv
 */
// 文档：VK-CMD-GFX
#version 450

layout(location = 0) in vec4 a0;
layout(location = 1) in vec4 a1;
layout(location = 2) in vec4 a2;
layout(location = 3) in vec4 a3;
layout(location = 4) in vec4 a4;
layout(location = 5) in vec4 a5;
layout(location = 6) in vec4 a6;
layout(location = 7) in vec4 a7;
layout(location = 8) in vec4 a8;
layout(location = 9) in vec4 a9;
layout(location = 10) in vec4 a10;
layout(location = 11) in vec4 a11;
layout(location = 12) in vec4 a12;
layout(location = 13) in vec4 a13;
layout(location = 14) in vec4 a14;
layout(location = 15) in vec4 a15;
layout(location = 16) in vec4 a16;
layout(location = 17) in vec4 a17;
layout(location = 18) in vec4 a18;
layout(location = 19) in vec4 a19;
layout(location = 20) in vec4 a20;
layout(location = 21) in vec4 a21;
layout(location = 22) in vec4 a22;
layout(location = 23) in vec4 a23;
layout(location = 24) in vec4 a24;
layout(location = 25) in vec4 a25;
layout(location = 26) in vec4 a26;
layout(location = 27) in vec4 a27;
layout(location = 28) in vec4 a28;
layout(location = 29) in vec4 a29;
layout(location = 30) in vec4 a30;
layout(location = 31) in vec4 a31;

void main()
{
   vec4 s = a0 + a1 + a2 + a3 + a4 + a5 + a6 + a7;
   s += a8 + a9 + a10 + a11 + a12 + a13 + a14 + a15;
   s += a16 + a17 + a18 + a19 + a20 + a21 + a22 + a23;
   s += a24 + a25 + a26 + a27 + a28 + a29 + a30 + a31;
   gl_Position = s;
}
