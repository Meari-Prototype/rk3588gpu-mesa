/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 输出随顶点号变化的 TEXCOORD0 与位置的顶点着色器：输入 SV_VertexID，输出
// SV_Position 与 TEXCOORD0（寄存器 1 的两个分量）。位置的 w 随顶点号变化，
// 因此"按片元段的 noperspective 掩码给输出预乘 w"不会被常量折叠掉：与
// gfx_ps_uv_linear、gfx_ps_uv_noperspective 分别一起编时，编出的顶点段程序
// 不同，用来核对掩码确实固化进了顶点段。
// 文档：D12-DXIL-CONT
struct VSOut {
   float4 position : SV_Position;
   float2 uv : TEXCOORD0;
};

VSOut main(uint id : SV_VertexID)
{
   VSOut o;
   float2 uv = float2((float)(id & 1u), (float)(id >> 1));

   o.position = float4(uv * 2.0 - 1.0, 0.0, 1.0 + uv.x);
   o.uv = uv;
   return o;
}
