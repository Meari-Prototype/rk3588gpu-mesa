/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 外壳语料的配对顶点着色器：输出 SV_Position 与一个插值量 TEXCOORD0，与各份
// 外壳的控制点输入签名对位（外壳按同一寄存器号读控制点）。
// 文档：D12-DXIL-CONT
struct VSOut {
   float4 position : SV_Position;
   float2 uv : TEXCOORD0;
};

VSOut main()
{
   VSOut o;
   o.position = float4(0.0, 0.0, 0.0, 1.0);
   o.uv = float2(0.0, 0.0);
   return o;
}
