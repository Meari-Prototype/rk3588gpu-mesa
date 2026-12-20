/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 几何着色器的语料：以未细分的 3 控制点补丁为输入（InputPatch，D3D11.3 功能规范
// 11.8.1.1），把三个控制点按三角形原样输出，最多输出 3 个顶点（三角形带）。
// 输入与 gfx_vs_interp_two 的输出对位，输出与 gfx_ps_read_one 的输入对位（与
// gfx_gs_passthrough 相同，只有输入图元不同）。
// 文档：D12-DXIL-CONT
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
