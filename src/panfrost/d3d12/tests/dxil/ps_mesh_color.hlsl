/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 网格管线的像素着色器：读网格段每顶点输出的 COLOR0，原样写 SV_Target0。
// 输入签名两项（SV_Position 与 COLOR0），与 ms_tri 的顶点输出按语义名对位。
// 文档：D12-DXIL-CONT
float4 main(float4 position : SV_Position, float4 color : COLOR0) : SV_Target
{
   return color;
}
