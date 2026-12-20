/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 图形阶段的像素着色器：用 register(s0, space0) 的采样器采样
// register(t0, space0) 的纹理。资源按根签名映射：采样器落第 1 套堆或静态
// 采样的第 3 套（D12-GSH-LOWER）。
// 文档：D12-DXIL-CONT
Texture2D<float4> tex : register(t0, space0);
SamplerState samp : register(s0, space0);

float4 main() : SV_Target
{
   return tex.Sample(samp, float2(0.5, 0.5));
}
