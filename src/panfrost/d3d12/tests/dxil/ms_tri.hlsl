/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 网格着色器：一个工作组 4 个线程，输出 4 个顶点与 2 个三角形（拼成覆盖整个
// 视口的四边形）。每个顶点写 SV_Position 与 COLOR0，没有每图元输出、没有资源。
// 顶点输出签名两项（各 4 个分量），图元输出签名为空。
// 文档：D12-DXIL-CONT
struct VOut {
   float4 position : SV_Position;
   float4 color : COLOR0;
};

[outputtopology("triangle")]
[numthreads(4, 1, 1)]
void main(uint tid : SV_GroupThreadID,
          out vertices VOut verts[4],
          out indices uint3 tris[2])
{
   SetMeshOutputCounts(4, 2);
   float2 p = float2(tid & 1, tid >> 1);
   verts[tid].position = float4(p * 2.0 - 1.0, 0.0, 1.0);
   verts[tid].color = float4(p, 0.5, 1.0);
   if (tid < 2)
      tris[tid] = tid == 0 ? uint3(0, 1, 2) : uint3(2, 1, 3);
}
