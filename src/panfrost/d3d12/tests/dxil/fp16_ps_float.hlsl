/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 全精度的像素着色器（ps_6_0）：与 fp16_ps_min16 的输入签名逐项对位（SV_Position、
// COLOR0 的 4 个分量、TEXCOORD0 的 2 个分量），只是 COLOR0、纹理与渲染目标都是
// float4。与 fp16_vs_min16 一起编时，顶点段的 COLOR0 按 32 位写；与 fp16_ps_min16
// 一起编时按 16 位写，用于着色器缓存两段配对的位宽核对。
// 文档：D12-DXIL-CONT
Texture2D<float4> tex : register(t0, space0);
SamplerState samp : register(s0, space0);

struct PSIn {
   float4 position : SV_Position;
   float4 color : COLOR0;
   float2 uv : TEXCOORD0;
};

float4 main(PSIn i) : SV_Target
{
   float4 t = tex.Sample(samp, i.uv);
   return t * i.color + i.color.wzyx;
}
