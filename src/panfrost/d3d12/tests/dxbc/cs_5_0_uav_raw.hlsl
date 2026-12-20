/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 原始 UAV，register(u0)。工作组 1×1×1。
// 配对根签名时按根 UAV 使用；与 DXIL 的 cs_root_uav_raw 同形。
// 文档：D12-GSH-DXBC
RWByteAddressBuffer u : register(u0);

[numthreads(1, 1, 1)]
void main()
{
   u.Store(0, 1u);
}
