/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 像素语料：强制提前深度（[earlydepthstencil]，全局标志的 EARLY_DEPTH_STENCIL 位）。
// 由 tests/dxbc/gen_dxbc_corpus.py 用 fxc 编成 DXBC 容器。
// 文档：D12-GSH-DXBC

[earlydepthstencil]
float4 main(float4 pos : SV_Position) : SV_Target
{
    return pos;
}
