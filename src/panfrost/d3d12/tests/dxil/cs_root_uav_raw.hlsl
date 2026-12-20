/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 原始 UAV，register(u0, space0)。工作组 1×1×1。
// 配对根签名时按根 UAV 使用。
// 文档：D12-DXIL-CONT
RWByteAddressBuffer u : register(u0, space0);

[numthreads(1, 1, 1)]
void main()
{
   u.Store(0, 1u);
}
