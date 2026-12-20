/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 最小精度的像素着色器（ps_6_0）：三个 varying 都声明成最小精度，用途各不相同。
// COLOR0 按缺省插值读、只参与运算；TEXCOORD0 直接当 register(t0, space0) 的
// Texture2D<min16float4> 的采样坐标（采样器 register(s0, space0)）；COLOR1 按
// noperspective 插值读。写 min16float4 的 SV_Target0。输入与 fp16_vs_min16_uv 的
// 输出对位。
// 文档：D12-DXIL-CONT
Texture2D<min16float4> tex : register(t0, space0);
SamplerState samp : register(s0, space0);

struct PSIn {
   float4 position : SV_Position;
   min16float4 color : COLOR0;
   min16float2 uv : TEXCOORD0;
   noperspective min16float4 extra : COLOR1;
};

min16float4 main(PSIn i) : SV_Target
{
   min16float4 t = tex.Sample(samp, i.uv);
   return t * i.color + i.extra;
}
