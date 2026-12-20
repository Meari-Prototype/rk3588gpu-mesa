/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 域段的波操作（ds_6_0）：在 gfx_ds_tri_integer_cw 的形状上读 SV_PrimitiveID，
// WaveActiveMax 的结果写进 TEXCOORD1（平直插值），取代原来的 SV_ViewportArrayIndex。
// 控制点输入与补丁常量与 gfx_hs_tri_integer_cw 的输出对位。结果取决于同一子组里有
// 哪些域点，PanVK 为它多编软件变体、在计算上执行。
// 文档：D12-DXIL-CONT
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
struct DSOut {
   float4 position : SV_Position;
   float2 uv : TEXCOORD0;
   nointerpolation uint wave : TEXCOORD1;
};

[domain("tri")]
DSOut main(HSConst consts, OutputPatch<HSOut, 3> patch, float3 loc : SV_DomainLocation,
           uint primitive : SV_PrimitiveID)
{
   DSOut o;
   o.position = patch[0].position * loc.x + patch[1].position * loc.y +
                patch[2].position * loc.z;
   o.uv = (patch[0].uv + patch[1].uv + patch[2].uv) / 3.0 +
          (consts.user0 + consts.user1);
   o.wave = WaveActiveMax(primitive);
   return o;
}
