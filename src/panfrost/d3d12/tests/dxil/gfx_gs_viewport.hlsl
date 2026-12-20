/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 几何着色器的语料：把输入的三角形原样输出（3 个顶点），并写出
// SV_ViewportArrayIndex。翻译库把它发成 Vulkan 的 ViewportIndex 内建变量；
// 输入与 gfx_vs_interp_two 的输出对位，其余输出与 gfx_ps_read_one 的输入对位。
// 文档：D12-DXIL-CONT
struct VSOut {
   float4 position : SV_Position;
   float2 uv : TEXCOORD0;
};

struct GSOut {
   float4 position : SV_Position;
   float2 uv : TEXCOORD0;
   uint viewport : SV_ViewportArrayIndex;
};

[maxvertexcount(3)]
void main(triangle VSOut input[3], inout TriangleStream<GSOut> output)
{
   GSOut vertex;

   for (int i = 0; i < 3; i++) {
      vertex.position = input[i].position;
      vertex.uv = input[i].uv;
      vertex.viewport = 0;
      output.Append(vertex);
   }
}
