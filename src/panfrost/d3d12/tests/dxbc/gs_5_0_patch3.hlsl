/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// DXBC 几何着色器的语料：以未细分的 3 控制点补丁为输入（InputPatch，D3D11.3 功能
// 规范 11.8.1.1），把三个控制点按三角形原样输出（maxvertexcount(3)）。与 gs_5_0
// 同形，只有输入图元不同（dcl_inputprimitive patch3）。
// 文档：D12-GSH-DXBC
struct VSOut {
   float4 position : SV_Position;
   float2 uv : TEXCOORD0;
   float2 extra : TEXCOORD1;
};

[maxvertexcount(3)]
void main(InputPatch<VSOut, 3> input, inout TriangleStream<VSOut> output)
{
   for (int i = 0; i < 3; i++)
      output.Append(input[i]);
}
