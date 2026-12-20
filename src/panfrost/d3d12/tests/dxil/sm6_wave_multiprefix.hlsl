/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// WaveMultiPrefixSum（SM 6.5）：掩码取自 WaveMatch，前缀和只累加同一取值集合里的
// 通道，结果写入原始 UAV。工作组 8×8×1。
// 文档：D12-DXIL-CONT
RWByteAddressBuffer u : register(u0, space0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_GroupThreadID)
{
   uint v = id.x + id.y;
   uint4 mask = WaveMatch(v);
   uint sum = WaveMultiPrefixSum(v, mask);
   uint at = (id.y * 8u + id.x) * 4u;

   u.Store(at, sum);
}
