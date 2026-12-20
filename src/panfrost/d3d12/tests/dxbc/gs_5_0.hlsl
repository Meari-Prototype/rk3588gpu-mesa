/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// DXBC 几何着色器的语料：把输入的三角形原样输出（maxvertexcount(3)）。
// 输入与 vs_5_0_interp_two 的输出对位（SV_Position 占寄存器 0，TEXCOORD0 与
// TEXCOORD1 各占寄存器 1 的 xy 与 zw），输出与 ps_5_0_read_one 的输入对位。
// 文档：D12-GSH-DXBC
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
