/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 只读其中一个输入的像素着色器：声明 TEXCOORD0 与 TEXCOORD1，只读 TEXCOORD0。
// 未读的 TEXCOORD1 被 dxc 打包进寄存器 1 的高两个分量（掩码 0xc），顶点着色器
// 在寄存器 1 只写低两个分量，阶段链接按"未写的输入读 0"处理这一项。
// 文档：D12-DXIL-CONT
struct PSIn {
   float4 position : SV_Position;
   float2 uv : TEXCOORD0;
   float2 extra : TEXCOORD1;
};

float4 main(PSIn i) : SV_Target
{
   return float4(i.uv, 0.0, 1.0);
}
