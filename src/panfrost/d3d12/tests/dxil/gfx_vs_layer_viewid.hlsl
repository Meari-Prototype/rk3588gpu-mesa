/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 视图实例化的语料：在 gfx_vs_layer 的形状上读 SV_ViewID（vs_6_1）。声明了
// SV_RenderTargetArrayIndex 输出的一段读视图号时，翻译库改从动态视图实例化的
// 常量缓冲取视图号（不论这一段是不是最后一个光栅化前的阶段）。
// 文档：D12-DXIL-CONT
struct VSOut {
   float4 position : SV_Position;
   uint layer : SV_RenderTargetArrayIndex;
};

VSOut main(uint id : SV_VertexID, uint view : SV_ViewID)
{
   VSOut o;
   o.position = float4((float)view, 0.0, 0.0, 0.0);
   o.layer = id / 3;
   return o;
}
