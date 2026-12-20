/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 波操作：WaveActiveSum、WavePrefixSum、WaveReadLaneAt、QuadReadAcrossX。
// 工作组 8×8×1。结果写入原始 UAV。
// 当结果没有写入 UAV 时，dxc 会删除这四条运算。
// 文档：D12-DXIL-CONT
RWByteAddressBuffer u : register(u0, space0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_GroupThreadID)
{
   uint v;
   uint s;

   v = id.x + id.y;
   s = WaveActiveSum(v);
   s += WavePrefixSum(v);
   s += WaveReadLaneAt(v, 0);
   s += QuadReadAcrossX(v);
   u.Store((id.y * 8u + id.x) * 4u, s);
}
