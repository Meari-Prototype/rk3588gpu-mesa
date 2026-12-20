/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 扩展比较采样的四种变体（6.8 的 SampleCmpGrad 与 SampleCmpBias）：二维数组、
// 立方体、常量与变量偏移、以及带 Clamp 参数的一份。每个入口把两条比较采样的
// 结果相加写进 register(u0) 的结构化缓冲，两条都用到，编译器不会删掉其中一条。
//
// 二维数组与立方体的纹理声明在同一个寄存器上，各入口只用到自己那一条，编出的
// 资源个数因此都是 1 个 SRV、1 个采样器、1 个 UAV。偏移的入口另读 b0 的常量
// 缓冲取出变量偏移。带 Clamp 的一份另声明 int2 的常量偏移（2D 的偏移在 Clamp
// 之前，省略偏移不能只给 Clamp），翻译后声明 SPIR-V 能力 MinLod，内部设备不
// 启用它，由编译单测核对拒绝。
//
// 入口名与 gen_dxil_corpus.py 的条目一一对应。
// 文档：D12-DXIL-CONT

RWStructuredBuffer<float> o : register(u0);
Texture2D<float> d : register(t1);
Texture2DArray<float> a : register(t1);
TextureCube<float> c : register(t1);
SamplerComparisonState sc : register(s0);
cbuffer OffsetConstants : register(b0) { int2 offset; };

// 二维数组：坐标是四分量的形状（层号在第 3 分量），梯度只有两个分量。
[numthreads(8, 8, 1)]
void sm68_cmp_array(uint3 id : SV_GroupThreadID)
{
   float2 uv = (float2(id.xy) + 0.5) / 8.0;
   float layer = (float)(id.x & 1);
   float grad = a.SampleCmpGrad(sc, float3(uv, layer), 0.25,
                                float2(4.0 / 8, 0), float2(0, 4.0 / 8));
   float bias = a.SampleCmpBias(sc, float3(uv, layer), 0.25, 2.0);
   o[id.y * 8 + id.x] = grad + bias;
}

// 立方体：梯度是三分量；Panfrost 的 lower_txd_cube_map 把立方体的梯度采样在
// NIR 上降成显式 LOD。
[numthreads(8, 8, 1)]
void sm68_cmp_cube(uint3 id : SV_GroupThreadID)
{
   float2 uv = (float2(id.xy) + 0.5) / 8.0;
   float3 dir = float3(uv, 1.0);
   float grad = c.SampleCmpGrad(sc, dir, 0.25, float3(4.0 / 8, 0, 0),
                                float3(0, 4.0 / 8, 0));
   float bias = c.SampleCmpBias(sc, dir, 0.25, 2.0);
   o[id.y * 8 + id.x] = grad + bias;
}

// 二维：常量偏移是一条 ConstOffset，变量偏移是一条 Offset（翻译库对非 gather
// 的变量偏移取低 4 位的有符号数）。
[numthreads(8, 8, 1)]
void sm68_cmp_offset(uint3 id : SV_GroupThreadID)
{
   float2 uv = (float2(id.xy) + 0.5) / 8.0;
   float constant = d.SampleCmpBias(sc, uv, 0.25, 2.0, int2(1, -1));
   float variable = d.SampleCmpBias(sc, uv, 0.25, 2.0, offset);
   o[id.y * 8 + id.x] = constant + variable;
}

// 二维，带 Clamp 参数：Clamp 不是 0 时翻译库发 MinLod 图像操作数与 SPIR-V
// 能力 MinLod。
[numthreads(8, 8, 1)]
void sm68_cmp_clamp(uint3 id : SV_GroupThreadID)
{
   float2 uv = (float2(id.xy) + 0.5) / 8.0;
   o[id.y * 8 + id.x] = d.SampleCmpBias(sc, uv, 0.25, 2.0, int2(0, 0), 1.0);
}
