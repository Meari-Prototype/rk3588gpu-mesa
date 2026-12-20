/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 顶点语料：输出 SV_Position 与两个插值量（TEXCOORD0、TEXCOORD1）。
// 与 ps_5_0_read_one 配成一条两段都是 DXBC 的管线：两侧的签名形状相同，
// fxc 把两个 float2 打进同一寄存器（o1/v1 的 xy 与 zw）。
// 由 tests/dxbc/gen_dxbc_corpus.py 用 fxc 编成 DXBC 容器。
// 文档：D12-GSH-DXBC

struct VSOut
{
    float4 pos : SV_Position;
    float2 uv0 : TEXCOORD0;
    float2 uv1 : TEXCOORD1;
};

VSOut main()
{
    VSOut o;
    o.pos = float4(1.0, 2.0, 3.0, 4.0);
    o.uv0 = float2(0.5, 0.25);
    o.uv1 = float2(0.75, 0.125);
    return o;
}
