/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 像素语料：模板参考值输出 oStencilRef（SV_StencilRef，操作数类型 41）。
// 由 tests/dxbc/gen_dxbc_corpus.py 用 fxc 编成 DXBC 容器。
// 文档：D12-GSH-DXBC

uint main(float4 pos : SV_Position) : SV_StencilRef
{
    return 0x1fu;
}
