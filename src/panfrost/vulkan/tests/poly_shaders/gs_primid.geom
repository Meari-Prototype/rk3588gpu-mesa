/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 细分之后图元号的离线用例：几何段只读 gl_PrimitiveIDIn，不读任何逐顶点输入。
 * 细分链里它是补丁号（poly_nir_lower_gs 的 load_tes_primitive_id 把它换成读域段
 * 写在 VARYING_SLOT_PRIMITIVE_ID 输出里的值），不接细分时是调用号。
 *
 * 编译（在 src\panfrost\vulkan\tests\poly_shaders 下）：
 *   C:\VulkanSDK\1.4.363.0\Bin\glslc.exe --target-env=vulkan1.2 -fshader-stage=geom -o gs_primid.spv gs_primid.geom
 *   python <mesa>\tests\tools\spv2h.py gs_primid.spv gs_primid_spv.h gs_primid_spv
 *
 * 用例要点：
 *   - 不读逐顶点输入：前一段是域段时主 GS 里要有顶点输出缓冲的读（补丁号），
 *     否则主 GS 一条都不该有，单测按两种前一段各降一遍，数
 *     load_vertex_param_buffer_poly 的条数核对。
 *   - 输入图元是三角形：细分（三角形域）接几何段时的输入图元。
 */
// 文档：VK-GTS-GEOM
#version 450

layout(triangles) in;
layout(triangle_strip, max_vertices = 3) out;

void main() {
   for (int i = 0; i < 3; i++) {
      gl_Position = vec4(float(gl_PrimitiveIDIn) * 0.001, 0.0, 0.0, 1.0);
      EmitVertex();
   }
   EndPrimitive();
}
