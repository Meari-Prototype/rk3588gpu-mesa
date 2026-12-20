/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 文档：D12-DXIL-CONT
RWStructuredBuffer<uint4> o : register(u0);
Texture2D<uint> t : register(t0);
Texture2D<float> d : register(t1);
SamplerComparisonState sc : register(s0);
SamplerState ss : register(s1);
cbuffer c : register(b0) { int2 off; float lod; };

[numthreads(8,8,1)]
void main(uint3 id : SV_GroupThreadID)
{
   uint4 g = t.GatherRaw(ss, float2(0.5,0.5), int2(0,0));
   uint l = t.Load(int3(8,8,0), off);
   float cmp = d.SampleCmpLevel(sc, float2(0.5,0.5), 0.6, lod);
   o[id.y * 8 + id.x] = uint4(g.x, l, (uint)(cmp * 255.0), g.w);
}
