/*
 * Copyright (c) 2016 The Khronos Group Inc.
 * SPDX-License-Identifier: Apache-2.0
 */

// rk3588gpu-win/mesa/tests/vkgeom/clip_tess.vert：带细分的管线写裁剪距离的顶点着色器。
//
// 按开发板证据 vkf2-rep/c7.qpa 的顶点阶段改写：把 gl_ClipDistance[0] 声明在
// gl_PerVertex 块里并写一个值，外壳着色器逐调用复制它。简化处：位置输入用
// vec2 a_pos、裁剪距离取 a_pos.x（c7 的顶点阶段用的是别的属性与算式）。
//
// 编译（Vulkan SDK 1.4.363.0，SPIR-V 1.3）：
//   glslc --target-env=vulkan1.1 -O clip_tess.vert -o clip_tess.spv
//   python ../tools/spv2h.py clip_tess.spv clip_tess_spv.h clip_tess_spv
// 文档：VK-GTS-TESS
#version 450

layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec4 in_color;

layout(location = 0) out vec4 out_color;

out gl_PerVertex {
   vec4 gl_Position;
   float gl_ClipDistance[1];
};

void main() {
   out_color = in_color;
   gl_Position = vec4(a_pos, 0.0, 1.0);
   gl_ClipDistance[0] = a_pos.x;
}
