/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 几何着色器的语料（gs_6_0）：把输入的三角形原样输出，最多输出 3 个顶点（三角形带）。
// 输入与输出都与 fp16_vs_min16 的输出、fp16_ps_min16 的输入对位：SV_Position、
// min16float4 的 COLOR0 与 float2 的 TEXCOORD0。
// 文档：D12-DXIL-CONT
struct VSOut {
   float4 position : SV_Position;
   min16float4 color : COLOR0;
   float2 uv : TEXCOORD0;
};

[maxvertexcount(3)]
void main(triangle VSOut input[3], inout TriangleStream<VSOut> output)
{
   for (int i = 0; i < 3; i++)
      output.Append(input[i]);
}
