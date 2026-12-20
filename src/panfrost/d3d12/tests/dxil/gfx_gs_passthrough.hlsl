/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 几何着色器的语料：把输入的三角形原样输出，最多输出 3 个顶点（三角形带）。
// 输入与 gfx_vs_interp_two 的输出对位：SV_Position 占寄存器 0，TEXCOORD0 与
// TEXCOORD1 各占寄存器 1 的 xy 与 zw；输出与 gfx_ps_read_one 的输入对位。
// 文档：D12-DXIL-CONT
struct VSOut {
   float4 position : SV_Position;
   float2 uv : TEXCOORD0;
   float2 extra : TEXCOORD1;
};

[maxvertexcount(3)]
void main(triangle VSOut input[3], inout TriangleStream<VSOut> output)
{
   for (int i = 0; i < 3; i++)
      output.Append(input[i]);
}
