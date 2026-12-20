/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 固定波宽 32（SM 6.6）：GPU 的子组宽固定为 16，驱动按波大小要求拒绝这份程序。
// 工作组 32×1×1。
// 文档：D12-DXIL-CONT
RWByteAddressBuffer u : register(u0, space0);

[WaveSize(32)]
[numthreads(32, 1, 1)]
void main(uint3 id : SV_GroupThreadID)
{
   u.Store(id.x * 4u, id.x + 1u);
}
