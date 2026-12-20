/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 像素语料：覆盖掩码输出 oMask（SV_Coverage）。
// 由 tests/dxbc/gen_dxbc_corpus.py 用 fxc 编成 DXBC 容器。
// 文档：D12-GSH-DXBC

uint main(float4 pos : SV_Position) : SV_Coverage
{
    return 0xffffffffu;
}
