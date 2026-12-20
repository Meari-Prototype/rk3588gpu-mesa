/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 五种插值方式各一个输入的像素着色器，与 gfx_vs_interp_modes 的输出签名按
// 寄存器与插值方式逐项对上。
// 文档：D12-DXIL-CONT
struct PSIn {
   float4 position : SV_Position;
   float2 linear_value : TEXCOORD0;
   nointerpolation float3 constant_value : NORMAL0;
   noperspective float2 no_perspective_value : TEXCOORD1;
   centroid float2 centroid_value : TEXCOORD2;
   sample float2 sample_value : TEXCOORD3;
};

float4 main(PSIn i) : SV_Target
{
   float2 sum = i.linear_value + i.constant_value.xy + i.no_perspective_value +
                i.centroid_value + i.sample_value;

   return float4(sum, 0.0, 1.0);
}
