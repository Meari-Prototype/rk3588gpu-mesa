/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 像素语料：深度输出 oDepth（SV_Depth）。
// 由 tests/dxbc/gen_dxbc_corpus.py 用 fxc 编成 DXBC 容器。
// 文档：D12-GSH-DXBC

float main(float4 pos : SV_Position) : SV_Depth
{
    return pos.x;
}
