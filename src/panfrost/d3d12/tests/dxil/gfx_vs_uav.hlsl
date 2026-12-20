/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 图形阶段的顶点着色器：写 register(u0, space0) 的原始 UAV，并做一次原子加。
// 顶点阶段的写内存只在设备启用 vertexPipelineStoresAndAtomics 时可用，写内存的
// 顶点着色器由软件变体执行（D12-PSO-UAVS）。原子加与写入各一次，程序里保留一项
// 原始 UAV。
// 文档：D12-DXIL-CONT
RWByteAddressBuffer uav : register(u0, space0);

float4 main() : SV_Position
{
   uint old = 0;
   uav.InterlockedAdd(0, 1, old);
   uav.Store(4, old);
   return float4(0.0, 0.0, 0.0, 1.0);
}
