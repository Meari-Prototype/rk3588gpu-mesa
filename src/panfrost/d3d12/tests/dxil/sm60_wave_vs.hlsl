/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 顶点段的波操作（vs_6_0，只用 6.0 的波内建函数）：输入 SV_VertexID，WaveActiveSum、
// WavePrefixCountBits 与 WaveReadLaneFirst 三个结果写进 TEXCOORD0 的三个分量（平直
// 插值）。三个结果都取决于同一子组里有哪些顶点，PanVK 为它多编软件变体、在计算上
// 执行。位置由顶点号算出，编译时不折成常量。
// 文档：D12-DXIL-CONT
struct VSOut {
   float4 position : SV_Position;
   nointerpolation uint3 wave : TEXCOORD0;
};

VSOut main(uint id : SV_VertexID)
{
   VSOut o;

   o.position = float4((float)(id & 1u), (float)(id >> 1), 0.0, 1.0);
   o.wave = uint3(WaveActiveSum(id), WavePrefixCountBits(true),
                  WaveReadLaneFirst(id));
   return o;
}
