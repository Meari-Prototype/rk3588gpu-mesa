/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 8 位点积（SM 6.4）：dot4add_u8packed 把两个 32 位字的各四个字节相乘后求和，
// 再加第三个操作数。三个操作数都来自原始 UAV，结果写入 UAV。工作组 1×1×1。
// 文档：D12-DXIL-CONT
RWByteAddressBuffer u : register(u0, space0);

[numthreads(1, 1, 1)]
void main()
{
   uint a = u.Load(0);
   uint b = u.Load(4);
   uint c = u.Load(8);

   u.Store(12, dot4add_u8packed(a, b, c));
}
