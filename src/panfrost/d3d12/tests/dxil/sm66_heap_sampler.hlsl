/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 动态资源的语料一份：纹理取自 ResourceDescriptorHeap、采样器取自
// SamplerDescriptorHeap，SampleLevel 的结果写进取自 ResourceDescriptorHeap 的
// 原始缓冲。
// 文档：D12-DXIL-CONT
[numthreads(16, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID, uint lane : SV_GroupThreadID)
{
    Texture2D<float4> src = ResourceDescriptorHeap[NonUniformResourceIndex(lane)];
    SamplerState samp = SamplerDescriptorHeap[0];
    RWByteAddressBuffer dst = ResourceDescriptorHeap[1];
    float4 value = src.SampleLevel(samp, float2((float)tid.x / 16.0f, 0.5f), 0.0f);
    dst.Store(tid.x * 4, (uint)(value.x * 255.0f));
}
