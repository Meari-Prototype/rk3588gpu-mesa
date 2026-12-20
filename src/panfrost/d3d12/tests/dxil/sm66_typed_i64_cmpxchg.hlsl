/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 类型化纹理上的 64 位比较交换（SM 6.6）：RWTexture2D<uint64_t>，资源格式
// R32G32_UINT，4x4。16 个线程各对一个纹素 (t % 4, t / 4) 做一次
// InterlockedCompareExchange：纹素初值 v0 = (t << 32) | 0xFFFFFFF0，偶数线程以 v0
// 作比较值（交换成功），奇数线程以 v0 + 1 作比较值（交换失败），交换值是
// 0xC0DE000000000000 | t。返回的原值按低 32 位、高 32 位写进 u1 原始缓冲的
// 第 t 个 8 字节。工作组 16×1×1，按 Dispatch(1, 1, 1) 使用。
// 文档：D12-DXIL-CONT
RWTexture2D<uint64_t> tex : register(u0, space0);
RWByteAddressBuffer result : register(u1, space0);

[numthreads(16, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
   uint t = id.x;
   uint64_t t64 = (uint64_t)t;
   uint64_t v0 = (t64 << 32) | 0xFFFFFFF0ull;
   uint64_t compare = (t % 2u == 0u) ? v0 : v0 + 1ull;
   uint64_t original;

   InterlockedCompareExchange(tex[uint2(t % 4u, t / 4u)], compare,
                              0xC0DE000000000000ull | t64, original);
   result.Store2(t * 8u, uint2((uint)original, (uint)(original >> 32)));
}
