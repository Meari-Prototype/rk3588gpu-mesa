/*
 * Copyright (c) 2016 The Khronos Group Inc.
 * SPDX-License-Identifier: Apache-2.0
 */

// rk3588gpu-win/mesa/tests/vkgeom/clip_tess.tese：带细分的管线写裁剪距离的域着色器。
//
// 按开发板证据 vkf2-rep/c7.qpa 的域阶段改写：输入与输出两个 gl_PerVertex 块都声明
// gl_ClipDistance[1]，按重心坐标插值后写自己的输出。简化处：out_color 取
// in_color[0]（c7 的域阶段用的是别的 varying 算式）。
//
// 编译（Vulkan SDK 1.4.363.0，SPIR-V 1.3）：
//   glslc --target-env=vulkan1.1 -O clip_tess.tese -o clip_tess.spv
//   python ../tools/spv2h.py clip_tess.spv clip_tess_spv.h clip_tess_spv
// 文档：VK-GTS-TESS
#version 450

layout(triangles, equal_spacing, ccw) in;

layout(location = 0) in vec4 in_color[];
layout(location = 0) out vec4 out_color;

in gl_PerVertex {
   vec4 gl_Position;
   float gl_ClipDistance[1];
} gl_in[gl_MaxPatchVertices];

out gl_PerVertex {
   vec4 gl_Position;
   float gl_ClipDistance[1];
};

void main() {
   vec3 px = gl_TessCoord.x * gl_in[0].gl_Position.xyz;
   vec3 py = gl_TessCoord.y * gl_in[1].gl_Position.xyz;
   vec3 pz = gl_TessCoord.z * gl_in[2].gl_Position.xyz;

   gl_Position = vec4(px + py + pz, 1.0);
   out_color = in_color[0];

   gl_ClipDistance[0] = gl_TessCoord.x * gl_in[0].gl_ClipDistance[0]
                      + gl_TessCoord.y * gl_in[1].gl_ClipDistance[0]
                      + gl_TessCoord.z * gl_in[2].gl_ClipDistance[0];
}
