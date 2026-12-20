/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 像素语料：保守深度输出 oDepthGE（SV_DepthGreaterEqual）。
// fxc 规定输出 oDepthGE 时 SV_Position 输入的插值模式须是
// linear_noperspective_centroid（模式 5），SV_Position 加 centroid 修饰符满足。
// 由 tests/dxbc/gen_dxbc_corpus.py 用 fxc 编成 DXBC 容器。
// 文档：D12-GSH-DXBC

float main(centroid float4 pos : SV_Position) : SV_DepthGreaterEqual
{
    return pos.x;
}
