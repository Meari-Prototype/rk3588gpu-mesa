/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 三角域外壳：整数划分、顺时针三角输出、3 个输入与输出控制点。补丁常量除
// 细分因子外还有两个用户量（USER0、USER1），配对的域段把它们读出来。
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
   float edges[3] : SV_TessFactor;
   float inside : SV_InsideTessFactor;
   float user0 : USER0;
   float user1 : USER1;
};

[domain("tri")]
[partitioning("integer")]
[outputtopology("triangle_cw")]
[outputcontrolpoints(3)]
[patchconstantfunc("PatchConst")]
HSOut main(InputPatch<HSIn, 3> patch, uint id : SV_OutputControlPointID)
{
   HSOut o;
   o.position = patch[id].position;
   o.uv = patch[id].uv;
   return o;
}

HSConst PatchConst(InputPatch<HSIn, 3> patch)
{
   HSConst c;
   c.edges[0] = 2.0;
   c.edges[1] = 2.0;
   c.edges[2] = 2.0;
   c.inside = 1.0;
   c.user0 = 1.0;
   c.user1 = 2.0;
   return c;
}
