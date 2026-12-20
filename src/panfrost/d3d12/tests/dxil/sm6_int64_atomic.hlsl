/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 64 位整数原子（SM 6.6）：原始缓冲上的 InterlockedAdd64 与
// InterlockedCompareExchange64。两个操作数都来自同一个原始 UAV 的低地址，原值写回
// 高位地址。工作组 1×1×1。
// 文档：D12-DXIL-CONT
RWByteAddressBuffer u : register(u0, space0);

[numthreads(1, 1, 1)]
void main()
{
   uint64_t addend;
   uint64_t compare;
   uint64_t original;

   addend = ((uint64_t)u.Load(0)) | (((uint64_t)u.Load(4)) << 32);
   compare = ((uint64_t)u.Load(8)) | (((uint64_t)u.Load(12)) << 32);
   u.InterlockedAdd64(16u, addend, original);
   u.Store(24, (uint)original);
   u.Store(28, (uint)(original >> 32));
   u.InterlockedCompareExchange64(16u, compare, addend, original);
   u.Store(32, (uint)original);
   u.Store(36, (uint)(original >> 32));
}
