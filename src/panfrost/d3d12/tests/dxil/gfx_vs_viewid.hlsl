/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 视图实例化的语料：只输出 SV_Position、x 分量取 SV_ViewID 的顶点着色器（vs_6_1）。
// 没有 SV_RenderTargetArrayIndex 输出，翻译库按特化常量从 ViewIndex 反查视图号。
// 文档：D12-DXIL-CONT
float4 main(uint view : SV_ViewID) : SV_Position
{
   return float4((float)view, 0.0, 0.0, 0.0);
}
