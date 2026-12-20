/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 三个输入的像素着色器：TEXCOORD0、TEXCOORD1、TEXCOORD2。与只写前两个的
// gfx_vs_interp_two 配对时，TEXCOORD2 在顶点输出里没有，阶段链接按"未写的输入
// 读 0"处理并写一行。
// 文档：D12-DXIL-CONT
struct PSIn {
   float4 position : SV_Position;
   float2 uv : TEXCOORD0;
   float2 extra : TEXCOORD1;
   float2 missing : TEXCOORD2;
};

float4 main(PSIn i) : SV_Target
{
   float2 sum = i.uv + i.extra + i.missing;

   return float4(sum, 0.0, 1.0);
}
