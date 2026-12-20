/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 八分量的长向量（SM 6.9）：读入 32 字节的八个 float，乘 2 加 1 后写出。向量
// 经 dx.op.rawBufferVectorLoad.v8f32 与 rawBufferVectorStore.v8f32 进出，译出的
// SPIR-V 声明能力 5425（LongVectorEXT）与扩展 SPV_EXT_long_vector；本驱动在
// PanVK 一侧拒绝。工作组 16×1×1。
// 文档：D12-DXIL-CONT
RWByteAddressBuffer o : register(u0, space0);
ByteAddressBuffer i : register(t0, space0);

[numthreads(16, 1, 1)]
void main(uint id : SV_DispatchThreadID)
{
   vector<float, 8> a = i.Load< vector<float, 8> >(id * 32);
   vector<float, 8> b = a * 2.0 + 1.0;
   o.Store< vector<float, 8> >(id * 32, b);
}
