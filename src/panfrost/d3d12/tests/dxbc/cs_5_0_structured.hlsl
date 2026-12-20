/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 结构化 SRV，register(t0)。工作组 1×1×1。
// 配对根签名时按描述符表使用；加载结果写入 register(u0) 的原始 UAV。
// 与 DXIL 的 cs_table_structured 同形：当加载结果没有写入 UAV 时，fxc 不保留
// 这个 SRV。
// 文档：D12-GSH-DXBC
StructuredBuffer<uint> buf : register(t0);
RWByteAddressBuffer u : register(u0);

[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
   u.Store(0, buf[id.x]);
}
