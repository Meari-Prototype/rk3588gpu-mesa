/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 写渲染目标数组下标的顶点着色器：与 gfx_vs_viewport 同形，输出
// SV_RenderTargetArrayIndex 代替 SV_ViewportArrayIndex。翻译库把它译成 Vulkan
// 的 Layer 内建输出，另加 ShaderViewportIndexLayerEXT 与 Geometry 两项能力。
// 文档：D12-DXIL-CONT
struct VSOut {
   float4 position : SV_Position;
   uint layer : SV_RenderTargetArrayIndex;
};

VSOut main(uint id : SV_VertexID)
{
   VSOut o;
   o.position = float4(0.0, 0.0, 0.0, 0.0);
   o.layer = id / 3;
   return o;
}
