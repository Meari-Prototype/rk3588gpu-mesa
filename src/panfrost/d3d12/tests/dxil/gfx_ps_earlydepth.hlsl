/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 图形阶段的像素着色器：[earlydepthstencil] 强制提前深度。翻译库把程序标志
// 的 EARLY_DEPTH_STENCIL 位发成 EarlyFragmentTests 执行模式（D12-GSH-PSSV）。
// 文档：D12-DXIL-CONT
[earlydepthstencil]
float4 main(float4 pos : SV_Position) : SV_Target
{
   return pos;
}
