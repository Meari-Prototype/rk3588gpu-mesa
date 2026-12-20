/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// rk3588gpu-win/mesa/tests/vkgeom/clip_cull_tess.tesc：同时写裁剪距离与剔除距离的外壳着色器。
//
// 两个 gl_PerVertex 块都声明 gl_ClipDistance[1] 与 gl_CullDistance[1]，逐调用复制。
// 合计 2 个距离，不超过设备的 maxCombinedClipAndCullDistances（8）。
//
// 编译（Vulkan SDK 1.4.363.0，SPIR-V 1.3）：
//   glslc --target-env=vulkan1.1 -O clip_cull_tess.tesc -o clip_cull_tess.spv
//   python ../tools/spv2h.py clip_cull_tess.spv clip_cull_tess_spv.h clip_cull_tess_spv
// 文档：VK-GTS-TESS
#version 450

layout(vertices = 3) out;

layout(location = 0) in vec4 in_color[];
layout(location = 0) out vec4 out_color[];

in gl_PerVertex {
   vec4 gl_Position;
   float gl_ClipDistance[1];
   float gl_CullDistance[1];
} gl_in[gl_MaxPatchVertices];

out gl_PerVertex {
   vec4 gl_Position;
   float gl_ClipDistance[1];
   float gl_CullDistance[1];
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
   gl_out[gl_InvocationID].gl_CullDistance[0] =
      gl_in[gl_InvocationID].gl_CullDistance[0];
}
