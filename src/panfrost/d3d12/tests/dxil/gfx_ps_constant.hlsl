/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 图形阶段的像素着色器：没有输入，只输出常量颜色到 SV_Target0。
// 文档：D12-DXIL-CONT
float4 main() : SV_Target
{
   return float4(0.25, 0.5, 0.75, 1.0);
}
