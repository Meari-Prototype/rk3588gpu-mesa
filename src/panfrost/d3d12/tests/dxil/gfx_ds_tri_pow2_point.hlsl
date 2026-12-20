/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 三角域点输出的域段：读补丁常量的两个用户量，输出 SV_ViewportArrayIndex。
// 文档：D12-DXIL-CONT
struct HSOut {
   float4 position : SV_Position;
};
struct HSConst {
   float edges[3] : SV_TessFactor;
   float inside : SV_InsideTessFactor;
   float user0 : USER0;
   float user1 : USER1;
};
struct DSOut {
   float4 position : SV_Position;
   uint viewport : SV_ViewportArrayIndex;
};

[domain("tri")]
DSOut main(HSConst consts, OutputPatch<HSOut, 1> patch, float3 loc : SV_DomainLocation)
{
   DSOut o;
   o.position = patch[0].position;
   o.viewport = (uint)(consts.user0 + consts.user1);
   return o;
}
