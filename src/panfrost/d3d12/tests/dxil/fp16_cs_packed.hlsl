/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 原生 16 位的计算着色器（cs_6_2，按 -enable-16bit-types 编）：从 register(t0, space0)
// 的结构化缓冲读 float16_t4 与 float16_t2 各两项，做乘加与 min、max，结果写进
// register(u0, space0) 的同一结构的结构化缓冲。工作组 16×1×1，每个线程处理一项。
// 文档：D12-DXIL-CONT
struct Data {
   float16_t4 a;
   float16_t4 b;
   float16_t2 c;
   float16_t2 d;
};

StructuredBuffer<Data> src : register(t0, space0);
RWStructuredBuffer<Data> dst : register(u0, space0);

[numthreads(16, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
   Data i = src[tid.x];
   Data o;

   o.a = i.a * i.b + i.a;
   o.b = max(min(i.a, i.b), (float16_t4)0.0);
   o.c = mad(i.c, i.d, i.c);
   o.d = max(i.c, i.d);
   dst[tid.x] = o;
}
