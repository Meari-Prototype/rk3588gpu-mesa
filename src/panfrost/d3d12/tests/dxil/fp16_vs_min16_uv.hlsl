/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 最小精度的顶点着色器（vs_6_0）：输入 SV_VertexID，输出 SV_Position、min16float4
// 的 COLOR0、min16float2 的 TEXCOORD0 与 min16float4 的 COLOR1，四个输出都由顶点号
// 算出，编译时不折成常量。与 fp16_ps_min16_uv 的输入对位：三个 varying 在顶点段
// 都是最小精度，像素段把 TEXCOORD0 当采样坐标、按 noperspective 插值读 COLOR1。
// 文档：D12-DXIL-CONT
struct VSOut {
   float4 position : SV_Position;
   min16float4 color : COLOR0;
   min16float2 uv : TEXCOORD0;
   min16float4 extra : COLOR1;
};

VSOut main(uint id : SV_VertexID)
{
   VSOut o;
   float2 uv = float2((id << 1) & 2, id & 2);
   min16float u = (min16float)uv.x;
   min16float v = (min16float)uv.y;

   o.position = float4(uv * 2.0 - 1.0, 0.0, 1.0);
   o.color = min16float4(u, v, u * v + (min16float)0.5, (min16float)1.0);
   o.uv = min16float2(u, v);
   o.extra = min16float4(v, u, (min16float)0.25, u + v);
   return o;
}
