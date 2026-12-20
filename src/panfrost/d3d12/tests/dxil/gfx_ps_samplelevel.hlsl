/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 图形阶段的像素着色器：SampleLevel 采样（显式 LOD）。最小 LOD 的钳制对显式
// LOD 直接取 fmax（D12-GSH-LOWER）。纹理只经描述符表进第 0 套堆。
// 文档：D12-DXIL-CONT
Texture2D<float4> tex : register(t0, space0);
SamplerState samp : register(s0, space0);

float4 main() : SV_Target
{
   return tex.SampleLevel(samp, float2(0.5, 0.5), 1.5f);
}
