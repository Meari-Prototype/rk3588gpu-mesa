/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 原生 16 位的顶点着色器（vs_6_2，按 -enable-16bit-types 编）：与 fp16_vs_min16
// 同样的结构，COLOR0 是 float16_t4。与 fp16_ps_half 的输入对位。
// 文档：D12-DXIL-CONT
struct VSOut {
   float4 position : SV_Position;
   float16_t4 color : COLOR0;
   float2 uv : TEXCOORD0;
};

VSOut main(uint id : SV_VertexID)
{
   VSOut o;
   float2 uv = float2((id << 1) & 2, id & 2);
   float16_t u = (float16_t)uv.x;
   float16_t v = (float16_t)uv.y;

   o.position = float4(uv * 2.0 - 1.0, 0.0, 1.0);
   o.color = float16_t4(u, v, u * v + (float16_t)0.5, (float16_t)1.0);
   o.uv = uv;
   return o;
}
