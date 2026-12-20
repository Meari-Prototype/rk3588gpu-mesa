/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 等值线域外壳：分数偶划分、线输出、2 个输入与输出控制点。dxc 对等值线的
// 写法是 SV_TessFactor 一个数组带两项（线密度与线细节），没有 SV_InsideTessFactor。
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
   float factors[2] : SV_TessFactor;
   float user0 : USER0;
   float user1 : USER1;
};

[domain("isoline")]
[partitioning("fractional_even")]
[outputtopology("line")]
[outputcontrolpoints(2)]
[patchconstantfunc("PatchConst")]
HSOut main(InputPatch<HSIn, 2> patch, uint id : SV_OutputControlPointID)
{
   HSOut o;
   o.position = patch[id].position;
   o.uv = patch[id].uv;
   return o;
}

HSConst PatchConst(InputPatch<HSIn, 2> patch)
{
   HSConst c;
   c.factors[0] = 4.0;
   c.factors[1] = 4.0;
   c.user0 = 1.0;
   c.user1 = 2.0;
   return c;
}
