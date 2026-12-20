/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 几何着色器的语料：把一个点扩成四边形，最多输出 4 个顶点（三角形带）。
// 输入是顶点着色器写的一个点；输出 SV_Position 与 TEXCOORD0，比
// gfx_ps_read_one 的输入少一项 TEXCOORD1（阶段链接按"未写"计一次）。
// 文档：D12-DXIL-CONT
struct GSIn {
   float4 position : SV_Position;
};

struct GSOut {
   float4 position : SV_Position;
   float2 uv : TEXCOORD0;
};

[maxvertexcount(4)]
void main(point GSIn input[1], inout TriangleStream<GSOut> output)
{
   GSOut vertex;
   float2 corners[4] = {
      float2(-0.5, -0.5), float2(-0.5, 0.5),
      float2(0.5, -0.5), float2(0.5, 0.5),
   };

   for (int i = 0; i < 4; i++) {
      vertex.position = input[0].position + float4(corners[i], 0.0, 0.0);
      vertex.uv = corners[i] + float2(0.5, 0.5);
      output.Append(vertex);
   }
}
