/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 高级纹理操作的六个变体（6.7）：16 位与 64 位原始 gather、立方体与二维数组的
// SampleCmpLevel、三维纹理 Load 与二维数组 SampleLevel 的可编程偏移、有符号整数
// 纹理的采样。每个入口把结果写进 register(u0) 的结构化缓冲，结果被读取，编译器
// 不会把整条采样删掉。
//
// 16 位原始 gather 要原生 16 位类型（-enable-16bit-types），它的资源声明由
// SM67_TEXOPS_16BIT 把关：同一份源文件里只有这一份加该宏与该选项，其余入口按不带
// 该选项编，编出的字节与不带宏时相同。
//
// 偏移取 b0 的常量缓冲：三维纹理的偏移是三分量，二维数组的偏移是二分量。翻译库
// 对变量偏移取低 4 位的有符号数；三维的 Load 把偏移加在整数坐标上，二维数组的
// 采样把偏移放进 ImageOperands 的 Offset。
//
// 入口名与 gen_dxil_corpus.py 的条目一一对应。
// 文档：D12-DXIL-CONT

RWStructuredBuffer<uint4> o : register(u0);
#ifdef SM67_TEXOPS_16BIT
Texture2D<uint16_t> g16 : register(t0);
#endif
Texture2D<uint64_t> g64 : register(t0);
Texture2DArray<float> a : register(t0);
TextureCube<float> c : register(t0);
Texture3D<float> v : register(t0);
Texture2D<int> si : register(t0);
SamplerComparisonState sc : register(s0);
SamplerState ss : register(s0);
cbuffer Offsets : register(b0) { int2 off2; int3 off3; };

// 16 位原始 gather：一次取出四个 16 位的原始元素（资源视图是 R16_UINT）。
[numthreads(8, 8, 1)]
void sm67_gather_raw16(uint3 id : SV_GroupThreadID)
{
#ifdef SM67_TEXOPS_16BIT
   float2 uv = (float2(id.xy) + 0.5) / 8.0;
   uint16_t4 g = g16.GatherRaw(ss, uv);
   o[id.y * 8 + id.x] = uint4((uint)g.x, (uint)g.y, (uint)g.z, (uint)g.w);
#endif
}

// 64 位原始 gather：翻译库把四个 64 位元素拆成两次 gather（分量 0 与 1），再按
// 32 位的两半拼回 64 位。
[numthreads(8, 8, 1)]
void sm67_gather_raw64(uint3 id : SV_GroupThreadID)
{
   float2 uv = (float2(id.xy) + 0.5) / 8.0;
   uint64_t4 g = g64.GatherRaw(ss, uv);
   o[id.y * 8 + id.x] = uint4((uint)g.x, (uint)(g.x >> 32), (uint)g.y,
                              (uint)(g.y >> 32));
}

// 立方体的 SampleCmpLevel：带显式 LOD 1.5 的比较采样，立方体没有偏移参数。
[numthreads(8, 8, 1)]
void sm67_cmp_level_cube(uint3 id : SV_GroupThreadID)
{
   float2 uv = (float2(id.xy) + 0.5) / 8.0;
   float3 dir = float3(uv, 1.0);
   float r = c.SampleCmpLevel(sc, dir, 0.5, 1.5);
   o[id.y * 8 + id.x] = uint4((uint)(r * 255.0), 0, 0, 0);
}

// 二维数组的 SampleCmpLevel：坐标三分量，层号是第 3 分量。
[numthreads(8, 8, 1)]
void sm67_cmp_level_array(uint3 id : SV_GroupThreadID)
{
   float2 uv = (float2(id.xy) + 0.5) / 8.0;
   float layer = (float)(id.x & 1);
   float r = a.SampleCmpLevel(sc, float3(uv, layer), 0.5, 1.5);
   o[id.y * 8 + id.x] = uint4((uint)(r * 255.0), 0, 0, 0);
}

// 三维纹理的 Load：坐标是整数四分量的形状（xyz 与 mip），偏移是三分量，取 b0 的
// 变量。翻译库把偏移加到整数坐标上（三个分量都取低 4 位的有符号数）。
[numthreads(8, 8, 1)]
void sm67_offset_3d(uint3 id : SV_GroupThreadID)
{
   int3 loc = int3(id.x, id.y, 0);
   float r = v.Load(int4(loc, 0), off3);
   o[id.y * 8 + id.x] = uint4((uint)(r * 255.0), 0, 0, 0);
}

// 二维数组的 SampleLevel：偏移是二分量的变量，翻译库把它放进 ImageOperands 的
// Offset 并取低 4 位的有符号数。
[numthreads(8, 8, 1)]
void sm67_offset_array(uint3 id : SV_GroupThreadID)
{
   float2 uv = (float2(id.xy) + 0.5) / 8.0;
   float layer = (float)(id.x & 1);
   float r = a.SampleLevel(ss, float3(uv, layer), 0.0, off2);
   o[id.y * 8 + id.x] = uint4((uint)(r * 255.0), 0, 0, 0);
}

// 有符号整数纹理的采样：采样器由根签名给整数边框色（shader 码流里没有边框色）。
[numthreads(8, 8, 1)]
void sm67_int_sample_sint(uint3 id : SV_GroupThreadID)
{
   float2 uv = (float2(id.xy) + 0.5) / 8.0;
   int4 r = si.SampleLevel(ss, uv, 0.0);
   o[id.y * 8 + id.x] = uint4((uint)r.x, 0, 0, 0);
}
