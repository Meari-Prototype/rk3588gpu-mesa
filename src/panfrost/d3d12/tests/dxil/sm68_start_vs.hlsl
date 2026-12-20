/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 文档：D12-DXIL-CONT
struct O
{
   float4 p : SV_Position;
   nointerpolation uint2 v : V;
};

O main(uint vid : SV_VertexID, int sv : SV_StartVertexLocation,
       uint si : SV_StartInstanceLocation)
{
   O o;
   o.p = float4(vid == 1 ? 3 : -1, vid == 2 ? 3 : -1, 0, 1);
   o.v = uint2(sv, si);
   return o;
}
