/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 文档：D12-DXIL-CONT
[WaveOpsIncludeHelperLanes]
uint2 main(float4 p : SV_Position) : SV_Target
{
   uint count = WaveActiveCountBits(true);
   uint helper = IsHelperLane() ? 1u : 0u;
   uint any = QuadAny(p.x > 0.5) ? 1u : 0u;
   return uint2(count, helper + any);
}
