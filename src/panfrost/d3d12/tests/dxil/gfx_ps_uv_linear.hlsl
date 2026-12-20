/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 按缺省插值（透视校正）读一个输入的像素着色器：只声明 SV_Position 与
// TEXCOORD0。与 gfx_ps_uv_noperspective 的输入签名逐项相同（寄存器、掩码、
// 分量类型），只差插值方式；两份配同一个顶点着色器（gfx_vs_uv_vertexid，
// TEXCOORD0 在寄存器 1），用来核对着色器缓存把"与一份像素段一起编出的顶点段"
// 配给另一份时按 noperspective 掩码判不相容。
// 文档：D12-DXIL-CONT
struct PSIn {
   float4 position : SV_Position;
   float2 uv : TEXCOORD0;
};

float4 main(PSIn i) : SV_Target
{
   return float4(i.uv, 0.0, 1.0);
}
