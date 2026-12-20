/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 文档：D12-DXIL-CONT
RWStructuredBuffer<float4> o : register(u0);
Texture2D<float> t : register(t0);
SamplerState s : register(s0);

[numthreads(8,8,1)]
void main(uint3 id : SV_GroupThreadID)
{
   float f = id.x * id.y + id.x * id.x;
   float2 uv = (float2(id.xy) + 0.5) / 8.0;
   float lod = t.CalculateLevelOfDetailUnclamped(s, uv);
   float sample = t.Sample(s, uv);
   o[id.y * 8 + id.x] = float4(ddx_fine(f), ddy_fine(f), lod, sample) +
                        float4(ddx_coarse(f), ddy_coarse(f), 0.0, 0.0);
}
