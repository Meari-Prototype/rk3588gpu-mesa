/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 像素语料：带资源声明（纹理 SRV t0、采样器 s0、常量缓冲 b0）。
// 由 tests/dxbc/gen_dxbc_corpus.py 用 fxc 编成 DXBC 容器。
// 文档：D12-GSH-DXBC

Texture2D g_tex : register(t0);
SamplerState g_sam : register(s0);
cbuffer g_cbv : register(b0)
{
    float4 g_cbv_data;
}

float4 main(float4 pos : SV_Position) : SV_Target
{
    return g_tex.Sample(g_sam, pos.xy) * g_cbv_data.x;
}
