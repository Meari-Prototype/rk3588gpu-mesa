/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 图形阶段的像素着色器：SampleBias 采样（隐式 LOD 加 bias）。最小 LOD 的钳制
// 先求 LOD 加 bias，再取 fmax，指令改成显式 LOD（D12-GSH-LOWER）。
// 文档：D12-DXIL-CONT
Texture2D<float4> tex : register(t0, space0);
SamplerState samp : register(s0, space0);

float4 main() : SV_Target
{
   return tex.SampleBias(samp, float2(0.5, 0.5), 0.25f);
}
