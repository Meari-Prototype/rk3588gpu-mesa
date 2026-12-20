/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 图形阶段的像素着色器：写 SV_StencilRef。翻译库发 FragStencilRefEXT 内建
// 变量、StencilRefReplacingEXT 执行模式与 StencilExportEXT 能力（D12-GSH-PSSV
// 的系统值表）。驱动不把该能力报成已支持，SPIR-V 前端只按不支持警告，模板输出
// 仍然编进 Mali 二进制（ps-sysvals 的"PanVK 一侧"）。
// 文档：D12-DXIL-CONT
struct PSOut {
   float4 color : SV_Target0;
   uint stencil : SV_StencilRef;
};

PSOut main()
{
   PSOut o;
   o.color = float4(0.25, 0.5, 0.75, 1.0);
   o.stencil = 0x3u;
   return o;
}
