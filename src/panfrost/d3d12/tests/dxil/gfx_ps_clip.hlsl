/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 读裁剪距离的像素着色器：输入 SV_Position 与一个分量的 SV_ClipDistance0（与
// gfx_vs_clip 的裁剪距离输出同形），输出 SV_Target0。D3D 允许像素着色器读裁剪
// 距离，翻译库把它发成 Vulkan 的 ClipDistance 内建变量（片元输入）。
// 文档：D12-DXIL-CONT
float4 main(float4 position : SV_Position, float clip : SV_ClipDistance0)
   : SV_Target
{
   return float4(clip, 0.0, 0.0, 1.0);
}
