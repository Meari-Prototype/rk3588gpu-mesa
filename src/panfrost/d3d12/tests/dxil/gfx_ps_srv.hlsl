/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 图形阶段的像素着色器：从 register(t0, space0) 的纹理取一个纹素。纹理只经
// 描述符表进第 0 套堆（D12-GSH-LOWER）。
// 文档：D12-DXIL-CONT
Texture2D<float4> tex : register(t0, space0);

float4 main() : SV_Target
{
   return tex.Load(int3(0, 0, 0));
}
