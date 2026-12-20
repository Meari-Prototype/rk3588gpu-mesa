/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 图形阶段的像素着色器：读 register(b0, space0) 的常量缓冲，结果写进 SV_Target0。
// 资源按根签名映射（CBV 落根常量、根描述符或第 0 套堆）。
// 文档：D12-DXIL-CONT
cbuffer Color : register(b0, space0) {
   float4 color;
};

float4 main() : SV_Target
{
   return color;
}
