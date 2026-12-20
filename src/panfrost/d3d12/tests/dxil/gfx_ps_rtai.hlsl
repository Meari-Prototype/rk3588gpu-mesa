/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 图形阶段的像素着色器：读 SV_RenderTargetArrayIndex（像素输入）。像素输入
// 的渲染目标数组下标归多视口与裁剪距离（D12-GTS-VPCLP），翻译前按签名元数据
// 拒绝（D12-GSH-PSSV 的系统值表）。
// 文档：D12-DXIL-CONT
float4 main(uint index : SV_RenderTargetArrayIndex) : SV_Target
{
   return float4(index, 0.0, 0.0, 1.0);
}
