/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// rk3588gpu-win/mesa/tests/vkgeom/clip_cull_tess.tese：同时写裁剪距离与剔除距离的域着色器。
//
// 输入与输出两个 gl_PerVertex 块都声明 gl_ClipDistance[1] 与 gl_CullDistance[1]，
// 按重心坐标插值后写自己的输出。合计 2 个距离，不超过设备的
// maxCombinedClipAndCullDistances（8）。
//
// 编译（Vulkan SDK 1.4.363.0，SPIR-V 1.3）：
//   glslc --target-env=vulkan1.1 -O clip_cull_tess.tese -o clip_cull_tess.spv
//   python ../tools/spv2h.py clip_cull_tess.spv clip_cull_tess_spv.h clip_cull_tess_spv
// 文档：VK-GTS-TESS
#version 450

layout(triangles, equal_spacing, ccw) in;

layout(location = 0) in vec4 in_color[];
layout(location = 0) out vec4 out_color;

in gl_PerVertex {
   vec4 gl_Position;
   float gl_ClipDistance[1];
   float gl_CullDistance[1];
} gl_in[gl_MaxPatchVertices];

out gl_PerVertex {
   vec4 gl_Position;
   float gl_ClipDistance[1];
   float gl_CullDistance[1];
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

   gl_CullDistance[0] = gl_TessCoord.x * gl_in[0].gl_CullDistance[0]
                      + gl_TessCoord.y * gl_in[1].gl_CullDistance[0]
                      + gl_TessCoord.z * gl_in[2].gl_CullDistance[0];
}
