/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 外壳段的波操作（hs_6_0）：在 gfx_hs_tri_integer_cw 的形状上，控制点段把
// WaveActiveCountBits(true) 加进 TEXCOORD0 的输出。控制点输入与 gfx_vs_patch 的
// 输出对位，控制点输出与补丁常量与 gfx_ds_tri_integer_cw 的输入对位。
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
   o.uv = patch[id].uv + (float)WaveActiveCountBits(true);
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
