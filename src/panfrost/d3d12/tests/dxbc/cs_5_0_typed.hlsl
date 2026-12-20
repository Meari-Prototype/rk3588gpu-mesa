/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 类型化 UAV，RWBuffer<uint>，register(u0)。工作组 1×1×1。
// 配对根签名时按描述符表里的类型化 UAV 使用；与 DXIL 的 cs_table_typed 同形。
// 文档：D12-GSH-DXBC
RWBuffer<uint> buf : register(u0);

[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
   buf[id.x] = id.x + 1u;
}
