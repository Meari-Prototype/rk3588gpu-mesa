/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 类型化纹理数组上的 64 位原子（SM 6.6）：RWTexture2DArray<uint64_t>，资源格式
// R32G32_UINT。运算与 sm66_typed_i64_tex2d 相同，坐标多一维数组层号 t / 16。
// 只做编译覆盖。工作组 16×1×1。
// 文档：D12-DXIL-CONT
RWTexture2DArray<uint64_t> tex : register(u0, space0);

[numthreads(16, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
   uint t = id.x;
   uint i = t % 16u;
   uint3 c = uint3(i % 4u, i / 4u, t / 16u);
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
