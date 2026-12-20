/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 图形阶段的顶点着色器：读 register(b0, space0) 的常量缓冲，按它偏移
// SV_Position。资源按根签名映射（缓冲类照计算的映射表落根描述符、根常量或
// 第 0 套堆）。
// 文档：D12-DXIL-CONT
cbuffer Offset : register(b0, space0) {
   float4 offset;
};

float4 main() : SV_Position
{
   return float4(0.0, 0.0, 0.0, 0.0) + offset;
}
