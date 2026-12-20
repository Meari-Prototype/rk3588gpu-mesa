/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 像素语料：输入 SV_Position，输出 SV_Target0。
// 由 tests/dxbc/gen_dxbc_corpus.py 用 fxc 编成 DXBC 容器。
// 文档：D12-GSH-DXBC

float4 main(float4 pos : SV_Position) : SV_Target
{
    return pos;
}
