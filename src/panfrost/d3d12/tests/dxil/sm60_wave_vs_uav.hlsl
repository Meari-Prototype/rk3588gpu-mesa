/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 顶点段的波操作另写内存（vs_6_0）：与 sm60_wave_vs 相同的三个结果写进 TEXCOORD0，
// 同时按顶点号写进 register(u0, space0) 的原始 UAV（每个顶点 12 字节），供探针
// 读回与 TEXCOORD0 对照。
// 文档：D12-DXIL-CONT
RWByteAddressBuffer u : register(u0, space0);

struct VSOut {
   float4 position : SV_Position;
   nointerpolation uint3 wave : TEXCOORD0;
};

VSOut main(uint id : SV_VertexID)
{
   VSOut o;

   o.position = float4((float)(id & 1u), (float)(id >> 1), 0.0, 1.0);
   o.wave = uint3(WaveActiveSum(id), WavePrefixCountBits(true),
                  WaveReadLaneFirst(id));
   u.Store3(id * 12u, o.wave);
   return o;
}
