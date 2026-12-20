/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 结构化 SRV，register(t0, space0)。工作组 1×1×1。
// 配对根签名时按描述符表使用。
// 加载结果写入 register(u0, space0) 的原始 UAV。
// 当加载结果没有写入 UAV 时，dxc 不保留这个 SRV。
// 文档：D12-DXIL-CONT
StructuredBuffer<uint> buf : register(t0, space0);
RWByteAddressBuffer u : register(u0, space0);

[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
   u.Store(0, buf[id.x]);
}
