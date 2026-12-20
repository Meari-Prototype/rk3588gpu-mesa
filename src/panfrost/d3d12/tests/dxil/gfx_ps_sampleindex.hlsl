/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 图形阶段的像素着色器：读 SV_SampleIndex。翻译库发 SampleId 内建变量、加
// SampleRateShading 能力并置按采样（D12-GSH-PSSV 的系统值表）。
// 文档：D12-DXIL-CONT
float4 main(uint index : SV_SampleIndex) : SV_Target
{
   return float4(index, 0.0, 0.0, 1.0);
}
