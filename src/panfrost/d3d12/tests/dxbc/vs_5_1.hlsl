/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 顶点语料（SM 5.1）：没有输入，只输出 SV_Position。容器的签名部件是
// ISGN/OSGN（24 字节条目），与 vs_5_0 的旧形式相同。
// 由 tests/dxbc/gen_dxbc_corpus.py 用 fxc 编成 DXBC 容器。
// 文档：D12-GSH-DXBC

float4 main() : SV_Position
{
    return float4(1.0, 2.0, 3.0, 4.0);
}
