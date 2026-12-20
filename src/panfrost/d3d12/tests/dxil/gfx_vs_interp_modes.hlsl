/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 五种插值方式各一个输出：TEXCOORD0 线性（缺省）、NORMAL0 无插值、
// TEXCOORD1 无透视、TEXCOORD2 质心、TEXCOORD3 按采样。插值方式写在产出侧的
// 输出签名里，像素着色器按同样的修饰声明输入。
// 文档：D12-DXIL-CONT
struct VSOut {
   float4 position : SV_Position;
   float2 linear_value : TEXCOORD0;
   nointerpolation float3 constant_value : NORMAL0;
   noperspective float2 no_perspective_value : TEXCOORD1;
   centroid float2 centroid_value : TEXCOORD2;
   sample float2 sample_value : TEXCOORD3;
};

VSOut main()
{
   VSOut o;
   o.position = float4(0.0, 0.0, 0.0, 0.0);
   o.linear_value = float2(0.0, 0.0);
   o.constant_value = float3(0.0, 0.0, 0.0);
   o.no_perspective_value = float2(0.0, 0.0);
   o.centroid_value = float2(0.0, 0.0);
   o.sample_value = float2(0.0, 0.0);
   return o;
}
