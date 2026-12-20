/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 动态资源的语料一份：带计数器的结构化缓冲取自 ResourceDescriptorHeap，
// IncrementCounter 让翻译库取它的计数器地址。
// 文档：D12-DXIL-CONT
[numthreads(16, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    RWStructuredBuffer<uint> dst = ResourceDescriptorHeap[0];
    uint count;
    uint stride;
    dst.IncrementCounter();
    dst.GetDimensions(count, stride);
    dst[tid.x] = count + stride + tid.x;
}
