/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 图形阶段的像素着色器：读 SV_Coverage（输入侧的覆盖掩码）。翻译库发
// SampleMask 内建变量（D12-GSH-PSSV 的系统值表；输出侧见 gfx_ps_coverage）。
// 文档：D12-DXIL-CONT
float4 main(uint coverage : SV_Coverage) : SV_Target
{
   return float4(coverage & 1u, (coverage >> 1) & 1u, (coverage >> 2) & 1u,
                 1.0);
}
