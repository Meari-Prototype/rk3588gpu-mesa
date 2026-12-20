/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 32 个控制点的四边形域的域段：读补丁常量的两个用户量，输出
// SV_ViewportArrayIndex。
// 文档：D12-DXIL-CONT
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
DSOut main(HSConst consts, OutputPatch<HSOut, 32> patch, float2 loc : SV_DomainLocation)
{
   DSOut o;
   o.position = lerp(patch[0].position, patch[31].position, loc.x);
   o.uv = lerp(patch[0].uv, patch[31].uv, loc.y);
   o.viewport = (uint)(consts.user0 + consts.user1);
   return o;
}
