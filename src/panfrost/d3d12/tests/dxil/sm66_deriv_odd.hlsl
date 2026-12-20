/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 文档：D12-DXIL-CONT
RWStructuredBuffer<float4> o : register(u0);

[numthreads(3,1,1)]
void main(uint i : SV_GroupIndex)
{
   float f = (float)i * 2.0;
   o[i] = float4(ddx_fine(f), ddy_fine(f), ddx_coarse(f), ddy_coarse(f));
}
