/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// rk3588gpu-win/mesa/src/panfrost/vulkan/tests/poly_shaders/tess_tesc_neighbors.tesc：离线单测的相邻调用用例
//
// 外壳着色器可以读写同一补丁里其它调用的输出（gl_out[i]），也能读它们的输入
// （gl_in[i]）。本文件让每个调用写自己那一行，再读下一个调用写的输出与上一个调用的
// 输入，把两者加进自己的输出：这样的写依赖不会被编译器折叠掉。
// 离线单测据此核对驱动程序把三种访问（写 gl_out[self]、读 gl_out[next]、
// 读 gl_in[prev]）降到 poly 的控制点缓冲与顶点输出缓冲的哪一行。
// 细分级别从推常量取，与 tess_tesc.tesc 同一个布局（outer 4 个 float、inner 2 个）。
// 编译（在 poly_shaders 目录下执行；Vulkan SDK 1.4.363.0，SPIR-V 1.3。spv2h.py 在
// 主仓库的 mesa/tests/tools/：本目录向上七级是主仓库的 mesa，再从那里进 tests/tools）：
//   glslc --target-env=vulkan1.1 -O tess_tesc_neighbors.tesc -o tess_tesc_neighbors.spv
//   python ../../../../../../../tests/tools/spv2h.py tess_tesc_neighbors.spv tess_tesc_neighbors_spv.h tess_tesc_neighbors_spv
// 文档：VK-GTS-TESS
#version 450

layout(vertices = 3) out;

layout(location = 0) in vec3 v_col[];
layout(location = 0) out vec3 tc_col[];

layout(push_constant) uniform PC {
   vec4 outer;
   vec4 inner;
} pc;

void main() {
   const int next = (gl_InvocationID + 1) % 3;
   const int prev = (gl_InvocationID + 2) % 3;

   // 先写自己那一行（GLSL 要求写 gl_out[] 的下标就是 gl_InvocationID）
   gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;
   tc_col[gl_InvocationID] = v_col[gl_InvocationID];

   // 同一补丁的各调用之间同步（降成计算程序后是工作组范围的屏障）
   barrier();

   // 读其它调用的写，也读其它调用的输入
   vec4 neighbor_pos = gl_out[next].gl_Position;
   vec3 neighbor_col = tc_col[next];
   vec4 prev_in = gl_in[prev].gl_Position;
   vec3 prev_col = v_col[prev];

   // 自己的输出依赖这三项，写不会被当成无用代码去掉
   gl_out[gl_InvocationID].gl_Position =
      gl_in[gl_InvocationID].gl_Position + 0.125 * neighbor_pos + 0.25 * prev_in;
   tc_col[gl_InvocationID] =
      v_col[gl_InvocationID] + 0.5 * neighbor_col + 0.25 * prev_col;

   if (gl_InvocationID == 0) {
      gl_TessLevelOuter[0] = pc.outer.x;
      gl_TessLevelOuter[1] = pc.outer.y;
      gl_TessLevelOuter[2] = pc.outer.z;
      gl_TessLevelOuter[3] = pc.outer.w;
      gl_TessLevelInner[0] = pc.inner.x;
      gl_TessLevelInner[1] = pc.inner.y;
   }
}
