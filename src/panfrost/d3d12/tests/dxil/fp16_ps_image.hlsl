/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 16 位图像读改写的像素着色器（ps_6_2，按 -enable-16bit-types 编）：按 SV_Position
// 的像素坐标读 register(u0, space0) 的 RWTexture2D<float16_t4>，乘加后写回同一
// 纹素，并把结果写进 SV_Target0。输入与 gfx_vs_position 的输出对位。
// 文档：D12-DXIL-CONT
RWTexture2D<float16_t4> img : register(u0, space0);

float4 main(float4 pos : SV_Position) : SV_Target
{
   uint2 p = uint2(pos.xy);
   float16_t4 v = img[p];
   float16_t4 r = v * (float16_t)0.5 + (float16_t)0.25;

   img[p] = r;
   return float4(r);
}
