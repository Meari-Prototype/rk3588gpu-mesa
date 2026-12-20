/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// WaveMatch（SM 6.5）：每个通道取与自身取值相同的通道掩码（uint4），四个字写入
// 原始 UAV。工作组 8×8×1。
// 结果没有写入 UAV 时，dxc 会删掉这次比较。
// 文档：D12-DXIL-CONT
RWByteAddressBuffer u : register(u0, space0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_GroupThreadID)
{
   uint v = id.x + id.y;
   uint4 mask = WaveMatch(v);
   uint at = (id.y * 8u + id.x) * 16u;

   u.Store(at, mask.x);
   u.Store(at + 4u, mask.y);
   u.Store(at + 8u, mask.z);
   u.Store(at + 12u, mask.w);
}
