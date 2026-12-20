/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 按 noperspective 插值读一个输入的像素着色器：与 gfx_ps_uv_linear 的输入签名
// 逐项相同，只把 TEXCOORD0 声明为 noperspective。片元段编出的
// noperspective 掩码因此有 TEXCOORD0 所在的一位，缺省插值的那一份为 0。
// 文档：D12-DXIL-CONT
struct PSIn {
   float4 position : SV_Position;
   noperspective float2 uv : TEXCOORD0;
};

float4 main(PSIn i) : SV_Target
{
   return float4(i.uv, 0.0, 1.0);
}
