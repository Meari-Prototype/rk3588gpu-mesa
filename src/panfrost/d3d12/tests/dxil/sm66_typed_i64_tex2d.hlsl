/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 类型化纹理上的 64 位原子（SM 6.6）：RWTexture2D<uint64_t>，资源格式按 D3D12 的
// 规定是 R32G32_UINT，4x4。线程号 t 的目标纹素下标 i = t % 16、坐标 (i % 4, i / 4)，
// 按 i / 4 选运算：0 行加、1 行取大、2 行或、3 行异或。四种运算可交换，终值与
// 线程的执行次序无关。工作组 16×1×1，按 Dispatch(4, 1, 1) 使用。
// 文档：D12-DXIL-CONT
RWTexture2D<uint64_t> tex : register(u0, space0);

[numthreads(16, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
   uint t = id.x;
   uint i = t % 16u;
   uint2 c = uint2(i % 4u, i / 4u);
   uint64_t t64 = (uint64_t)t;
   uint row = i / 4u;

   if (row == 0u)
      InterlockedAdd(tex[c], 0x0000000100000001ull * (t64 + 1ull));
   else if (row == 1u)
      InterlockedMax(tex[c], (t64 << 40) | t64);
   else if (row == 2u)
      InterlockedOr(tex[c], 1ull << t64);
   else
      InterlockedXor(tex[c], t64 * 0x9E3779B97F4A7C15ull);
}
