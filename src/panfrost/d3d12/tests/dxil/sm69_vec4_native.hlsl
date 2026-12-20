/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 四分量的原生向量（SM 6.9）：读入 16 字节的四个 float，乘 2 加 1 后写出。
// 向量经 dx.op.rawBufferVectorLoad.v4f32 与 rawBufferVectorStore.v4f32 进出，
// 译出的 SPIR-V 是普通的四分量向量，不声明长向量的能力。工作组 16×1×1。
// 文档：D12-DXIL-CONT
RWByteAddressBuffer o : register(u0, space0);
ByteAddressBuffer i : register(t0, space0);

[numthreads(16, 1, 1)]
void main(uint id : SV_DispatchThreadID)
{
   vector<float, 4> a = i.Load< vector<float, 4> >(id * 16);
   vector<float, 4> b = a * 2.0 + 1.0;
   o.Store< vector<float, 4> >(id * 16, b);
}
