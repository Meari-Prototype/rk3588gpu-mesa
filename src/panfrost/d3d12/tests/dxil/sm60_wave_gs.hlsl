/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 几何段的波操作（gs_6_0）：在 gfx_gs_passthrough 的形状上读 SV_PrimitiveID，
// WaveActiveSum 的结果写进每个发出顶点的 TEXCOORD2（平直插值）。输入与
// gfx_vs_interp_two 的输出对位。rast 段为每个输出顶点重新执行几何着色器，结果由
// 主 GS 算一次、经转交区交给 rast 段。
// 文档：D12-DXIL-CONT
struct VSOut {
   float4 position : SV_Position;
   float2 uv : TEXCOORD0;
   float2 extra : TEXCOORD1;
};
struct GSOut {
   float4 position : SV_Position;
   float2 uv : TEXCOORD0;
   float2 extra : TEXCOORD1;
   nointerpolation uint wave : TEXCOORD2;
};

[maxvertexcount(3)]
void main(triangle VSOut input[3], uint primitive : SV_PrimitiveID,
          inout TriangleStream<GSOut> output)
{
   const uint sum = WaveActiveSum(primitive);

   for (int i = 0; i < 3; i++) {
      GSOut o;
      o.position = input[i].position;
      o.uv = input[i].uv;
      o.extra = input[i].extra;
      o.wave = sum;
      output.Append(o);
   }
}
