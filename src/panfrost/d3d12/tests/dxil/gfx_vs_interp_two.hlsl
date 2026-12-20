/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 阶段链接用的顶点着色器：没有输入，输出 SV_Position 与两个插值量。
// TEXCOORD0 分到寄存器 1，TEXCOORD1 分到寄存器 2，像素着色器按同一寄存器号
// 对上位置号。
// 文档：D12-DXIL-CONT
struct VSOut {
   float4 position : SV_Position;
   float2 uv : TEXCOORD0;
   float2 extra : TEXCOORD1;
};

VSOut main()
{
   VSOut o;
   o.position = float4(0.0, 0.0, 0.0, 0.0);
   o.uv = float2(0.0, 0.0);
   o.extra = float2(0.0, 0.0);
   return o;
}
