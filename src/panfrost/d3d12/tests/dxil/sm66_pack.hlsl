/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 文档：D12-DXIL-CONT
RWStructuredBuffer<uint4> o : register(u0);

[numthreads(64,1,1)]
void main(uint i : SV_GroupIndex)
{
   int4 a = int4(i, -1, 100, -100);
   uint4 b = uint4(i, 1, 200, 255);
   uint packed = pack_s8(a) ^ pack_u8(b) ^ pack_clamp_s8(a) ^
                 pack_clamp_u8(int4(300, -1, 100, 200));
   int4 s = unpack_s8s32(packed);
   uint4 u = unpack_u8u32(packed);
   o[i] = uint4(packed, (uint)s.x, u.y, (uint)s.w);
}
