/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 顶点语料：没有输入，只输出 SV_Position（4 个分量）。
// 由 tests/dxbc/gen_dxbc_corpus.py 用 fxc 编成 DXBC 容器。
// 文档：D12-GSH-DXBC

float4 main() : SV_Position
{
    return float4(1.0, 2.0, 3.0, 4.0);
}
