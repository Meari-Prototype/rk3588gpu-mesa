/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// uint64_t 的加、乘与移位。操作数来自原始 UAV，编译时不折成常量。
// 工作组 1×1×1。
// 文档：D12-DXIL-CONT
RWByteAddressBuffer u : register(u0, space0);

[numthreads(1, 1, 1)]
void main()
{
   uint64_t a;
   uint64_t b;
   uint64_t c;

   a = (uint64_t)u.Load(0) | ((uint64_t)u.Load(4) << 32);
   b = (uint64_t)u.Load(8) | ((uint64_t)u.Load(12) << 32);
   c = (a + b) * b;
   c = c << 2;
   u.Store(16, (uint)c);
   u.Store(20, (uint)(c >> 32));
}
