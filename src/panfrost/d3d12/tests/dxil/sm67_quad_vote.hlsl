/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 文档：D12-DXIL-CONT
RWStructuredBuffer<uint> o : register(u0);

[numthreads(64,1,1)]
void main(uint i : SV_GroupIndex)
{
   o[i] = QuadAny(i % 5 == 0) | (QuadAll(i < 32) << 1);
}
