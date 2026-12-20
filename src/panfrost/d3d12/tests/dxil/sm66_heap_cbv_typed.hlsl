/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 动态资源的语料一份：常量缓冲与可写缓冲都取自 ResourceDescriptorHeap。常量缓冲
// 的结构体由 shader(...) 的 cbv 一项核对（程序里不保留静态绑定），写入的缓冲是
// 类型化缓冲。
// 文档：D12-DXIL-CONT
struct Params
{
    uint a;
    uint b;
};

[numthreads(16, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID, uint lane : SV_GroupThreadID)
{
    ConstantBuffer<Params> params = ResourceDescriptorHeap[NonUniformResourceIndex(lane)];
    RWBuffer<uint> dst = ResourceDescriptorHeap[0];
    dst[tid.x] = params.a + params.b;
}
