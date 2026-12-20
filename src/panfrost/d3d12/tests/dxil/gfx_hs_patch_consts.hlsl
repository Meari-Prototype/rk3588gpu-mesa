/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 补丁常量语料的外壳：三角域、整数划分、顺时针三角、3 个输入与输出控制点。
// 控制点输出签名是 SV_Position（寄存器 0）、TEXCOORD0（寄存器 1）与
// TEXCOORD1（float4，寄存器 2：dxc 对 float2 会把它并进寄存器 1 的 zw，取
// float4 才占新的一行），补丁常量位置偏移按"寄存器 + 1"的最大值取 3；
// 除细分因子外另有两个用户量（USER0、USER1），配对的域段把它们读出来。
// 文档：D12-DXIL-CONT
struct HSIn {
   float4 position : SV_Position;
   float2 uv : TEXCOORD0;
};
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
   o.extra = float4(patch[id].uv + 1.0, 0.0, 0.0);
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
