/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 文档：D12-DXIL-CONT
RWStructuredBuffer<float> o : register(u0);
Texture2D<float> d : register(t1);
SamplerComparisonState sc : register(s0);

[numthreads(8,8,1)]
void main(uint3 id : SV_GroupThreadID)
{
   float2 uv = (float2(id.xy) + 0.5) / 8.0;
   float grad = d.SampleCmpGrad(sc, uv, 0.25, float2(4.0 / 8, 0),
                               float2(0, 4.0 / 8));
   float bias = d.SampleCmpBias(sc, uv, 0.25, 2.0);
   o[id.y * 8 + id.x] = grad + bias;
}
