/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 类型化缓冲上的 64 位原子（SM 6.6）：RWBuffer<uint64_t>，资源格式 R32G32_UINT，
// 16 个元素。线程号 t 的目标元素 i = t % 16，运算与 sm66_typed_i64_tex2d 相同：
// 按 i / 4 选加、取大、或、异或。工作组 16×1×1，按 Dispatch(4, 1, 1) 使用。
// 文档：D12-DXIL-CONT
RWBuffer<uint64_t> buf : register(u0, space0);

[numthreads(16, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
   uint t = id.x;
   uint i = t % 16u;
   uint64_t t64 = (uint64_t)t;
   uint row = i / 4u;

   if (row == 0u)
      InterlockedAdd(buf[i], 0x0000000100000001ull * (t64 + 1ull));
   else if (row == 1u)
      InterlockedMax(buf[i], (t64 << 40) | t64);
   else if (row == 2u)
      InterlockedOr(buf[i], 1ull << t64);
   else
      InterlockedXor(buf[i], t64 * 0x9E3779B97F4A7C15ull);
}
