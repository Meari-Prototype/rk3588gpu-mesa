/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 图形阶段的像素着色器：SampleGrad 采样（mip 由梯度决定）。最小 LOD 的钳制把
// 梯度换成按梯度算出的显式 LOD 再取 fmax（D12-GSH-LOWER）。
// 文档：D12-DXIL-CONT
Texture2D<float4> tex : register(t0, space0);
SamplerState samp : register(s0, space0);

float4 main() : SV_Target
{
   return tex.SampleGrad(samp, float2(0.5, 0.5),
                         float2(0.1, 0.0), float2(0.0, 0.1));
}
