/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 像素语料：没有输入，输出常量颜色到 SV_Target0。与 vs_5_0（只输出
// SV_Position）配成一条两段都是 DXBC 的管线。
// 由 tests/dxbc/gen_dxbc_corpus.py 用 fxc 编成 DXBC 容器。
// 文档：D12-GSH-DXBC

float4 main() : SV_Target
{
    return float4(0.25, 0.5, 0.75, 1.0);
}
