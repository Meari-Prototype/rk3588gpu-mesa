/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 原生 16 位类型（SM 6.2，按 -enable-16bit-types 编）：float16_t 的乘、加与比较。
// 操作数来自原始 UAV，编译时不折成常量；乘积与比较结果写入 UAV。
// 工作组 1×1×1。
// 文档：D12-DXIL-CONT
RWByteAddressBuffer u : register(u0, space0);

[numthreads(1, 1, 1)]
void main()
{
   float16_t a = (float16_t)u.Load(0);
   float16_t b = (float16_t)u.Load(4);
   float16_t c = a * b + a;

   u.Store(8, (uint)c);
   u.Store(12, (uint)(a < b));
}
