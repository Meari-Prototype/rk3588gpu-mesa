/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 固定波宽 16（SM 6.6）：[WaveSize(16)] 与 GPU 的固定子组宽相同，驱动仍然翻译。
// 工作组 16×1×1。
// 文档：D12-DXIL-CONT
RWByteAddressBuffer u : register(u0, space0);

[WaveSize(16)]
[numthreads(16, 1, 1)]
void main(uint3 id : SV_GroupThreadID)
{
   u.Store(id.x * 4u, id.x + 1u);
}
