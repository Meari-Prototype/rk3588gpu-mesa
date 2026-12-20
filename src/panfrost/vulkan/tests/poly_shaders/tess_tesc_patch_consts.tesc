/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// rk3588gpu-win/mesa/src/panfrost/vulkan/tests/poly_shaders/tess_tesc_patch_consts.tesc：离线单测的补丁常量用例
//
// 把两个运行时才有的值写成补丁常量：gl_PatchVerticesIn（管线状态的补丁控制点数，
// 驱动做动态状态）与 gl_PrimitiveID（补丁号，poly 取工作组号）。同一段里把细分级别
// 写成常数，于是这份外壳着色器的补丁常量区同时有动态值与常量值，离线单测能分开核对。
// 离线单测把 poly_tess_params::input_patch_size 与工作组号代成常数、折叠之后，
// 核对补丁常量写到的位置与写进去的值。
// 编译（在 poly_shaders 目录下执行；Vulkan SDK 1.4.363.0，SPIR-V 1.3。spv2h.py 在
// 主仓库的 mesa/tests/tools/：本目录向上七级是主仓库的 mesa，再从那里进 tests/tools）：
//   glslc --target-env=vulkan1.1 -O tess_tesc_patch_consts.tesc -o tess_tesc_patch_consts.spv
//   python ../../../../../../../tests/tools/spv2h.py tess_tesc_patch_consts.spv tess_tesc_patch_consts_spv.h tess_tesc_patch_consts_spv
// 文档：VK-GTS-TESS
#version 450

layout(vertices = 3) out;

layout(location = 0) in vec3 v_col[];
layout(location = 0) out vec3 tc_col[];

// 补丁常量：x 是补丁控制点数，y 是补丁号，z、w 是两个定值，读回后与级别分开核对
layout(location = 1) patch out vec4 p_info;

void main() {
   tc_col[gl_InvocationID] = v_col[gl_InvocationID];
   gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;

   // 六个级别互不相同（外层 1、2、3、4，内层 5、6）：写到别的字或交换分量都能看出来
   if (gl_InvocationID == 0) {
      p_info = vec4(float(gl_PatchVerticesIn), float(gl_PrimitiveID), 2.0, 1.0);
      gl_TessLevelOuter[0] = 1.0;
      gl_TessLevelOuter[1] = 2.0;
      gl_TessLevelOuter[2] = 3.0;
      gl_TessLevelOuter[3] = 4.0;
      gl_TessLevelInner[0] = 5.0;
      gl_TessLevelInner[1] = 6.0;
   }
}
