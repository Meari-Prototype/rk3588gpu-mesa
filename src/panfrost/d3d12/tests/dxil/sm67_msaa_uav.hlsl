/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 文档：D12-DXIL-CONT
RWTexture2DMS<uint, 4> ms : register(u0);
RWStructuredBuffer<uint> o : register(u1);

[numthreads(8,8,1)]
void main(uint3 id : SV_GroupThreadID)
{
   uint prev;
   InterlockedAdd(o[id.y * 8 + id.x], id.x + id.y, prev);
   ms.sample[id.x & 3][id.xy] = prev + 1u;
}
