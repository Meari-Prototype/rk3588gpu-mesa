/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// SM 5.0 的四边形域外壳：分数偶划分、顺时针三角输出、4 个输入与输出控制点。
// 控制点阶段重排控制点（fxc 因此写出真正的控制点阶段），补丁常量函数逐个读
// 控制点（fxc 因此写出分叉阶段，每个补丁常量输出一个实例）；补丁常量除因子
// 外有两个用户量（USER0、USER1），配对的域段把它们读出来。
// 文档：D12-GSH-DXBC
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
[partitioning("fractional_even")]
[outputtopology("triangle_cw")]
[outputcontrolpoints(4)]
[patchconstantfunc("PatchConst")]
HSOut main(InputPatch<HSIn, 4> patch, uint id : SV_OutputControlPointID)
{
   HSOut o;
   o.position = patch[id].position * 0.5;
   o.uv = patch[id].uv + 0.25;
   return o;
}

HSConst PatchConst(InputPatch<HSIn, 4> patch)
{
   HSConst c;
   c.edges[0] = patch[0].position.x + 2.0;
   c.edges[1] = patch[1].position.y + 2.0;
   c.edges[2] = patch[2].uv.x + 2.0;
   c.edges[3] = patch[3].uv.y + 2.0;
   c.inside[0] = (patch[0].position.x + patch[1].position.x + patch[2].position.x +
                  patch[3].position.x) * 0.25 + 1.0;
   c.inside[1] = (patch[0].uv.x + patch[1].uv.x + patch[2].uv.x + patch[3].uv.x) *
                    0.25 + 1.0;
   c.user0 = patch[1].position.y;
   c.user1 = patch[2].uv.y;
   return c;
}
