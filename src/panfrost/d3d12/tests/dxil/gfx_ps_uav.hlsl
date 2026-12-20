/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 图形阶段的像素着色器：读写 register(u0, space0) 的 UAV。资源按根签名映射
// （D12-GSH-LOWER）。
// 文档：D12-DXIL-CONT
RWTexture2D<float4> uav : register(u0, space0);

float4 main() : SV_Target
{
   float4 v = uav[uint2(0, 0)];
   uav[uint2(0, 0)] = v + 1.0;
   return v;
}
