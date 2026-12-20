/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 补丁常量语料的域段：读补丁常量的两个用户量，输出 SV_ViewportArrayIndex；
// 控制点输入与配对外壳的控制点输出对位（SV_Position、TEXCOORD0、TEXCOORD1）。
// 文档：D12-DXIL-CONT
struct HSOut {
   float4 position : SV_Position;
   float2 uv : TEXCOORD0;
   float4 extra : TEXCOORD1;
};
struct HSConst {
   float edges[3] : SV_TessFactor;
   float inside : SV_InsideTessFactor;
   float user0 : USER0;
   float user1 : USER1;
};
struct DSOut {
   float4 position : SV_Position;
   float2 uv : TEXCOORD0;
   uint viewport : SV_ViewportArrayIndex;
};

[domain("tri")]
DSOut main(HSConst consts, OutputPatch<HSOut, 3> patch, float3 loc : SV_DomainLocation)
{
   DSOut o;
   o.position = patch[0].position * loc.x + patch[1].position * loc.y +
                patch[2].position * loc.z;
   o.uv = patch[0].uv + patch[0].extra.xy;
   o.viewport = (uint)(consts.user0 + consts.user1);
   return o;
}
