/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 图形阶段的像素着色器：输出常量颜色与覆盖掩码。翻译库发 SampleMask 内建
// 变量（D12-GSH-PSSV 的系统值表；输入侧见 gfx_ps_coverage_in）。
// 文档：D12-DXIL-CONT
struct PSOut {
   float4 color : SV_Target0;
   uint coverage : SV_Coverage;
};

PSOut main()
{
   PSOut o;
   o.color = float4(1.0, 0.0, 0.0, 1.0);
   o.coverage = 0xFF;
   return o;
}
