/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// SM 5.0 的四边形域域段：读补丁常量的两个用户量（配对外壳的 USER0、USER1），
// 输出 SV_ViewportArrayIndex。控制点输入与外壳的控制点输出对位。
// 文档：D12-GSH-DXBC
struct HSOut {
   float4 position : SV_Position;
   float2 uv : TEXCOORD0;
};
struct HSConst {
   float edges[4] : SV_TessFactor;
   float inside[2] : SV_InsideTessFactor;
   float user0 : USER0;
   float user1 : USER1;
};
struct DSOut {
   float4 position : SV_Position;
   float2 uv : TEXCOORD0;
   uint viewport : SV_ViewportArrayIndex;
};

[domain("quad")]
DSOut main(HSConst consts, OutputPatch<HSOut, 4> patch, float2 loc : SV_DomainLocation)
{
   DSOut o;
   o.position = lerp(lerp(patch[0].position, patch[1].position, loc.x),
                     lerp(patch[3].position, patch[2].position, loc.x), loc.y);
   o.uv = lerp(lerp(patch[0].uv, patch[1].uv, loc.x),
               lerp(patch[3].uv, patch[2].uv, loc.x), loc.y);
   o.viewport = (uint)(consts.user0 + consts.user1);
   return o;
}
