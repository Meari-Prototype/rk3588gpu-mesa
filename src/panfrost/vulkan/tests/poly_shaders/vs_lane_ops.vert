/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 顶点着色器里结果取决于通道组成的子组运算：subgroupAdd(gl_VertexIndex) 写进一个
 * varying。用来核对驱动的子组判断（panvk_nir_uses_lane_dependent_subgroup_ops）
 * 认得出 SPIR-V 经 spirv_to_nir 之后的形状。
 *
 * 没有顶点输入：位置直接由顶点号算出，理由同 vs_sidefx_store.vert。
 *
 * 编译（在 src\panfrost\vulkan\tests\poly_shaders 下）：
 *   C:\VulkanSDK\1.4.363.0\Bin\glslangValidator.exe -V --target-env vulkan1.1 -o vs_lane_ops.spv vs_lane_ops.vert
 *   python ..\..\..\..\..\..\..\tests\tools\spv2h.py vs_lane_ops.spv vs_lane_ops_spv.h vs_lane_ops_spv
 */
// 文档：VK-GTS-VSSE
#version 450
#extension GL_KHR_shader_subgroup_arithmetic : require

layout(location = 0) flat out uint v_sum;

void main()
{
   const uint id = uint(gl_VertexIndex);
   v_sum = subgroupAdd(id);

   const vec2 p = vec2(float(id & 1u), float((id >> 1u) & 1u));
   gl_Position = vec4(p, 0.0, 1.0);
}
