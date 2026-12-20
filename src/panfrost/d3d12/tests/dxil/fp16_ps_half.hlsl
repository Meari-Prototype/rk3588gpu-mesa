/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 原生 16 位的像素着色器（ps_6_2，按 -enable-16bit-types 编）：与 fp16_ps_min16
// 同样的结构，颜色、纹理与渲染目标都是 float16_t4。输入与 fp16_vs_half 的输出对位。
// 文档：D12-DXIL-CONT
Texture2D<float16_t4> tex : register(t0, space0);
SamplerState samp : register(s0, space0);

struct PSIn {
   float4 position : SV_Position;
   float16_t4 color : COLOR0;
   float2 uv : TEXCOORD0;
};

float16_t4 main(PSIn i) : SV_Target
{
   float16_t4 t = tex.Sample(samp, i.uv);
   return t * i.color + i.color.wzyx;
}
