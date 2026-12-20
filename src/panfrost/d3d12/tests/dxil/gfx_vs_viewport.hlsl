/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 写视口数组下标的顶点着色器：输出 SV_Position 与 SV_ViewportArrayIndex，
// 后者取 SV_VertexID / 3（三个顶点一组，一组落在一个视口上）。翻译库把它译成
// Vulkan 的 ViewportIndex 内建输出，另加 ShaderViewportIndexLayerEXT 与
// MultiViewport 两项能力。
// 文档：D12-DXIL-CONT
struct VSOut {
   float4 position : SV_Position;
   uint viewport : SV_ViewportArrayIndex;
};

VSOut main(uint id : SV_VertexID)
{
   VSOut o;
   o.position = float4(0.0, 0.0, 0.0, 0.0);
   o.viewport = id / 3;
   return o;
}
