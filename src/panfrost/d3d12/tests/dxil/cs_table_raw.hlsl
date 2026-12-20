/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 原始 UAV，register(u0, space0)。工作组 1×1×1。
// 配对根签名时按描述符表里的原始 UAV 使用。
// 文档：D12-DXIL-CONT
RWByteAddressBuffer u : register(u0, space0);

[numthreads(1, 1, 1)]
void main()
{
   uint v;

   v = u.Load(0);
   u.Store(0, v + 1u);
}
