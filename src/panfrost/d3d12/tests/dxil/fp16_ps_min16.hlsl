/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 最小精度的像素着色器（ps_6_0）：读 min16float4 的 COLOR0，用 register(s0, space0)
// 的采样器按 TEXCOORD0 采样 register(t0, space0) 的 Texture2D<min16float4>，乘加后
// 写 min16float4 的 SV_Target0。输入与 fp16_vs_min16 的输出对位。
// 文档：D12-DXIL-CONT
Texture2D<min16float4> tex : register(t0, space0);
SamplerState samp : register(s0, space0);

struct PSIn {
   float4 position : SV_Position;
   min16float4 color : COLOR0;
   float2 uv : TEXCOORD0;
};

min16float4 main(PSIn i) : SV_Target
{
   min16float4 t = tex.Sample(samp, i.uv);
   return t * i.color + i.color.wzyx;
}
