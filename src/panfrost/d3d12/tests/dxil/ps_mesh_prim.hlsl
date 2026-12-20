/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 网格管线的像素着色器：读网格段每图元输出的 PRIMCOLOR0 与 SV_PrimitiveID
// （与 ms_prim 的图元输出按语义名对位），按图元号加亮后写 SV_Target0。
// 文档：D12-DXIL-CONT
float4 main(float4 position : SV_Position,
            nointerpolation float4 color : PRIMCOLOR0,
            uint id : SV_PrimitiveID) : SV_Target
{
   return color + (float)id * 0.25;
}
