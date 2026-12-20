/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 像素语料：插值声明之"按采样"（sample，插值模式 6 LINEAR_SAMPLE）。
// 由 tests/dxbc/gen_dxbc_corpus.py 用 fxc 编成 DXBC 容器。
// 文档：D12-GSH-DXBC

float4 main(sample float4 v : TEXCOORD0) : SV_Target
{
    return v;
}
