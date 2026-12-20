/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// rk3588gpu-win/mesa/src/panfrost/vulkan/tests/poly_shaders/tess_patch_consts.tese：离线单测的补丁常量与级读取用例
//
// 域的四个输入都从这里取一遍，离线单测核对每一条的取数地址：
//   - 补丁常量 p_info（上次外壳着色器写的每补丁输出，location 1）；
//   - gl_TessLevelOuter、gl_TessLevelInner（外壳着色器写在每补丁那一段的开头）；
//   - gl_PrimitiveID（补丁号，poly 从域点坐标的顶点号算）；
//   - gl_PatchVerticesIn（输出补丁顶点数，驱动从 poly_tess_params 取）。
// 级别与补丁号写成输出 varying，读回后可以判值；位置仍按重心坐标插值。
// 间隔取分数偶数，与 tess_quad.tese 的 -DSPACING_EVEN 变体同一个写法。
// 编译（在 poly_shaders 目录下执行；Vulkan SDK 1.4.363.0，SPIR-V 1.3。spv2h.py 在
// 主仓库的 mesa/tests/tools/：本目录向上七级是主仓库的 mesa，再从那里进 tests/tools）：
//   glslc --target-env=vulkan1.1 -O tess_patch_consts.tese -o tess_patch_consts.spv
//   python ../../../../../../../tests/tools/spv2h.py tess_patch_consts.spv tess_patch_consts_spv.h tess_patch_consts_spv
// 文档：VK-GTS-TESS
#version 450

layout(triangles, fractional_even_spacing, ccw) in;

layout(location = 0) in vec3 tc_col[];
layout(location = 0) out vec3 te_col;

layout(location = 1) patch in vec4 p_info;

// 级别与控制点数、补丁号各占一个输出，离线单测按分量核对
layout(location = 1) out vec4 te_patch;
layout(location = 2) out float te_patch_id;

void main() {
   vec3 b = gl_TessCoord;
   gl_Position = b.x * gl_in[0].gl_Position + b.y * gl_in[1].gl_Position +
                 b.z * gl_in[2].gl_Position;
   te_col = p_info.xyz;
   te_patch = vec4(gl_TessLevelOuter[1], gl_TessLevelOuter[3],
                   gl_TessLevelInner[0], float(gl_PatchVerticesIn));
   te_patch_id = float(gl_PrimitiveID);
}
