/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 图形阶段的顶点着色器：没有输入，只输出 SV_Position。形状与开发板实测的
// 运行时内部着色器相同（vs_6_0、没有输入、一个 SV_Position 输出）。四个分量
// 都写 0，与开发板实测的程序一致。
// 文档：D12-DXIL-CONT
struct VSOut {
   float4 position : SV_Position;
};

VSOut main()
{
   VSOut o;
   o.position = float4(0.0, 0.0, 0.0, 0.0);
   return o;
}
