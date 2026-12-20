/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 纹理 SRV，register(t0, space0)，由采样器 register(s0, space0) 采样。
// 工作组 1×1×1。配对根签名时：SRV 按描述符表使用，采样器按静态采样器使用
// （映射进第 3 套的绑定号，D12-GSH-LOWER）。
// 采样结果写入 register(u0, space0) 的原始 UAV。
// 文档：D12-DXIL-CONT
Texture2D<float4> tex : register(t0, space0);
SamplerState samp : register(s0, space0);
RWByteAddressBuffer u : register(u0, space0);

[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
   u.Store(0, asuint(tex.SampleLevel(samp, float2(0.5, 0.5), 0.0f).x));
}
