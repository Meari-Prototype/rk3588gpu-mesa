/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 读 payload 的网格着色器（与 as_basic 配对）：一个工作组 3 个线程，输出 1 个
// 三角形；三角形按组号左右错开，COLOR0 的红色分量取 payload 的值。
// 文档：D12-DXIL-CONT
struct Payload {
   uint value;
};

struct VOut {
   float4 position : SV_Position;
   float4 color : COLOR0;
};

[outputtopology("triangle")]
[numthreads(3, 1, 1)]
void main(uint tid : SV_GroupThreadID,
          uint gid : SV_GroupID,
          in payload Payload pl,
          out vertices VOut verts[3],
          out indices uint3 tris[1])
{
   SetMeshOutputCounts(3, 1);
   float x = (float)gid - 1.0 + (tid == 1 ? 1.0 : 0.0);
   float y = tid == 2 ? 1.0 : -1.0;
   verts[tid].position = float4(x, y, 0.0, 1.0);
   verts[tid].color = float4((float)pl.value / 255.0, 0.0, 0.0, 1.0);
   if (tid == 0)
      tris[0] = uint3(0, 1, 2);
}
