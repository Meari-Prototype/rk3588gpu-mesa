/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 带每图元输出的网格着色器：一个工作组 4 个线程，输出 4 个顶点与 2 个三角形。
// 顶点只写 SV_Position；每个图元写 SV_PrimitiveID、SV_CullPrimitive（第 2 个
// 三角形剔除）与 PRIMCOLOR0。翻译后 SV_CullPrimitive 是 BuiltIn CullPrimitiveEXT，
// 每图元的输出带 PerPrimitiveEXT 修饰。
// 文档：D12-DXIL-CONT
struct VOut {
   float4 position : SV_Position;
};

struct POut {
   uint id : SV_PrimitiveID;
   bool cull : SV_CullPrimitive;
   float4 color : PRIMCOLOR0;
};

[outputtopology("triangle")]
[numthreads(4, 1, 1)]
void main(uint tid : SV_GroupThreadID,
          out vertices VOut verts[4],
          out indices uint3 tris[2],
          out primitives POut prims[2])
{
   SetMeshOutputCounts(4, 2);
   float2 p = float2(tid & 1, tid >> 1);
   verts[tid].position = float4(p * 2.0 - 1.0, 0.0, 1.0);
   if (tid < 2) {
      tris[tid] = tid == 0 ? uint3(0, 1, 2) : uint3(2, 1, 3);
      prims[tid].id = tid;
      prims[tid].cull = tid == 1;
      prims[tid].color = float4(1.0 - tid, tid, 0.25, 1.0);
   }
}
