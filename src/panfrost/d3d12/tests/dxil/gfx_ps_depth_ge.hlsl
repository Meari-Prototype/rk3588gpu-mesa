/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 图形阶段的像素着色器：写 SV_DepthGreaterEqual。翻译库发 FragDepth 内建变量
// 与 DepthReplacing、DepthGreater 两个执行模式（D12-GSH-PSSV 的系统值表）。
// 文档：D12-DXIL-CONT
struct PSOut {
   float4 color : SV_Target0;
   float depth : SV_DepthGreaterEqual;
};

PSOut main()
{
   PSOut o;
   o.color = float4(0.25, 0.5, 0.75, 1.0);
   o.depth = 0.5f;
   return o;
}
