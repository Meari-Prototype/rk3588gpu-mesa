/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 图形阶段的像素着色器：discard。D3D12 的语义是此后按辅助线程继续执行、丢弃
// 输出，翻译库把它译成 OpDemoteToHelperInvocation（D12-GSH-PSSV 的三个输出
// 选项之一：降为辅助线程恒开）。
// 文档：D12-DXIL-CONT
float4 main() : SV_Target
{
   discard;
   return float4(0.0, 0.0, 0.0, 0.0);
}
