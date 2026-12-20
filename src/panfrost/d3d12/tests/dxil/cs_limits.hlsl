/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 工作组 1024×1×1，groupshared 为 8192 个 uint。
// 下标来自原始 UAV。当编译器能确定最大下标时，groupshared 会按该下标缩小。
// 因此下标取 UAV 中的值，并用 8191 取模，声明的 8192 个元素整块保留。
// 文档：D12-DXIL-CONT
groupshared uint gs[8192];
RWByteAddressBuffer u : register(u0, space0);

[numthreads(1024, 1, 1)]
void main(uint3 id : SV_GroupThreadID)
{
   uint idx;

   idx = u.Load(0);
   gs[id.x] = id.x;
   GroupMemoryBarrierWithGroupSync();
   u.Store(4, gs[idx & 8191u]);
}
