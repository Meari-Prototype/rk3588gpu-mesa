/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 动态资源的语料一份：SRV 与 UAV 都取自 ResourceDescriptorHeap，读一份原始缓冲
// 再写进另一份。读出用的下标经 NonUniformResourceIndex 交给翻译库，写入固定在
// 堆的第 0 项。
// 文档：D12-DXIL-CONT
[numthreads(16, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID, uint lane : SV_GroupThreadID)
{
    ByteAddressBuffer src = ResourceDescriptorHeap[NonUniformResourceIndex(lane)];
    RWByteAddressBuffer dst = ResourceDescriptorHeap[0];
    uint value = src.Load(tid.x * 4);
    dst.Store(tid.x * 4, value + 1);
}
