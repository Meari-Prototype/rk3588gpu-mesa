/*
 * Copyright (c) 2016 The Khronos Group Inc.
 * SPDX-License-Identifier: Apache-2.0
 */

// 带细分的管线写裁剪距离的外壳着色器。
//
// 与 dEQP-VK.clipping.user_defined.clip_distance.vert_tess 的外壳阶段相同：输入与
// 输出两个 gl_PerVertex 块都声明 gl_ClipDistance[1]，逐调用复制。
//
// 编译（Vulkan SDK 1.4.363.0，SPIR-V 1.3）：
//   glslc --target-env=vulkan1.1 -O clip_tess.tesc -o clip_tess.spv
//   python ../tools/spv2h.py clip_tess.spv clip_tess_spv.h clip_tess_spv
// 文档：VK-GTS-TESS
#version 450

layout(vertices = 3) out;

layout(location = 0) in vec4 in_color[];
layout(location = 0) out vec4 out_color[];

in gl_PerVertex {
   vec4 gl_Position;
   float gl_ClipDistance[1];
} gl_in[gl_MaxPatchVertices];

out gl_PerVertex {
   vec4 gl_Position;
   float gl_ClipDistance[1];
} gl_out[];

void main() {
   gl_TessLevelInner[0] = 1.0;
   gl_TessLevelInner[1] = 1.0;

   gl_TessLevelOuter[0] = 1.0;
   gl_TessLevelOuter[1] = 1.0;
   gl_TessLevelOuter[2] = 1.0;
   gl_TessLevelOuter[3] = 1.0;

   gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;
   out_color[gl_InvocationID] = in_color[gl_InvocationID];

   gl_out[gl_InvocationID].gl_ClipDistance[0] =
      gl_in[gl_InvocationID].gl_ClipDistance[0];
}
