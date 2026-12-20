/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 图形阶段的像素着色器：双源混合的形状，SV_Target0 与 SV_Target1 各一份颜色。
// 混合状态的目标 0 用双源因子时（变体键的 dual_source_blending），翻译库把
// 两者发成位置号 0 的 Index 0 与 1（D12-GSH-PSSV；变体键由管线组装填）。
// 文档：D12-DXIL-CONT
struct PSOut {
   float4 color0 : SV_Target0;
   float4 color1 : SV_Target1;
};

PSOut main(float4 pos : SV_Position)
{
   PSOut o;
   o.color0 = float4(0.25, 0.5, 0.75, 1.0);
   o.color1 = pos;
   return o;
}
