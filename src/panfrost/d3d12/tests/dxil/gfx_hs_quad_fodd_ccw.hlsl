/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 四边形域外壳：分数奇划分、逆时针三角输出、4 个输入与输出控制点。补丁常量
// 除因子外有两个用户量，配对的域段把它们读出来。
// 文档：D12-DXIL-CONT
struct HSIn {
   float4 position : SV_Position;
   float2 uv : TEXCOORD0;
};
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

[domain("quad")]
[partitioning("fractional_odd")]
[outputtopology("triangle_ccw")]
[outputcontrolpoints(4)]
[patchconstantfunc("PatchConst")]
HSOut main(InputPatch<HSIn, 4> patch, uint id : SV_OutputControlPointID)
{
   HSOut o;
   o.position = patch[id].position;
   o.uv = patch[id].uv;
   return o;
}

HSConst PatchConst(InputPatch<HSIn, 4> patch)
{
   HSConst c;
   c.edges[0] = 2.0;
   c.edges[1] = 2.0;
   c.edges[2] = 2.0;
   c.edges[3] = 2.0;
   c.inside[0] = 1.0;
   c.inside[1] = 1.0;
   c.user0 = 1.0;
   c.user1 = 2.0;
   return c;
}
