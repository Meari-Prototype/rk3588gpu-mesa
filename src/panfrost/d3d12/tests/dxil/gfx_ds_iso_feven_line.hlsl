/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 等值线域的域段：读补丁常量的两个用户量，输出 SV_ViewportArrayIndex。
// 等值线的 SV_DomainLocation 是 float4。
// 文档：D12-DXIL-CONT
struct HSOut {
   float4 position : SV_Position;
   float2 uv : TEXCOORD0;
};
struct HSConst {
   float factors[2] : SV_TessFactor;
   float user0 : USER0;
   float user1 : USER1;
};
struct DSOut {
   float4 position : SV_Position;
   float2 uv : TEXCOORD0;
   uint viewport : SV_ViewportArrayIndex;
};

[domain("isoline")]
DSOut main(HSConst consts, OutputPatch<HSOut, 2> patch, float4 loc : SV_DomainLocation)
{
   DSOut o;
   o.position = lerp(patch[0].position, patch[1].position, loc.x);
   o.uv = lerp(patch[0].uv, patch[1].uv, loc.x);
   o.viewport = (uint)(consts.user0 + consts.user1);
   return o;
}
