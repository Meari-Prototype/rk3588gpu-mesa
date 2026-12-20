/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 16 位特殊值判断的四位（SM 6.9）：读一个 half，isnan、isinf、isfinite 与
// isnormal 各占一位（1、2、4、8），写进 u0 的一个 uint。dxc 按
// -enable-16bit-types 发 dx.op.isSpecialFloat.f16（操作码 8～11），译出的 SPIR-V
// 是 16 位浮点的 OpIsNan 与 OpIsInf。工作组 16×1×1。
// 文档：D12-DXIL-CONT
RWByteAddressBuffer o : register(u0, space0);
ByteAddressBuffer i : register(t0, space0);

[numthreads(16, 1, 1)]
void main(uint id : SV_DispatchThreadID)
{
   half h = i.Load<half>(id * 2);
   uint r = (isnan(h) ? 1u : 0u) | (isinf(h) ? 2u : 0u) |
            (isfinite(h) ? 4u : 0u) | (isnormal(h) ? 8u : 0u);
   o.Store(id * 4, r);
}
