/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 像素语料：声明 SV_Position 与两个插值量（TEXCOORD0、TEXCOORD1），只读
// TEXCOORD1。与 vs_5_0_interp_two 配成一条两段都是 DXBC 的管线：两侧的签名
// 形状相同，链接按寄存器与分量对位，未读的那一项仍由顶点输出提供。
// 由 tests/dxbc/gen_dxbc_corpus.py 用 fxc 编成 DXBC 容器。
// 文档：D12-GSH-DXBC

struct PSIn
{
    float4 pos : SV_Position;
    float2 uv0 : TEXCOORD0;
    float2 uv1 : TEXCOORD1;
};

float4 main(PSIn i) : SV_Target
{
    return float4(i.uv1, 0.0, 1.0);
}
