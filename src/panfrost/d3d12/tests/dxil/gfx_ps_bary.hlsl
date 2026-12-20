/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 重心坐标的语料（ps_6_1 与配对的 vs_6_1）：透视与线性两个 SV_Barycentrics、
// 按顶点取平直属性、质心与按采样两种插值方式。同一份文件里的五个入口由
// gen_dxil_corpus.py 按 -E 分别编，入口名与条目名相同。
//
// 像素入口的输出是 SV_Target0 的四个 32 位无符号分量；重心坐标按 asuint 写出，
// 单测据此核对插值方式与读法，不在程序里算值。一个像素着色器最多声明两个
// SV_Barycentrics，一个透视（SV_Barycentrics）与一个线性（SV_Barycentrics1），
// 因此质心与按采样各占一份入口。
// 文档：D12-DXIL-CONT
struct VOut
{
   nointerpolation float attr0 : ATTR0;
   float attr1 : ATTR1;
   noperspective float attr2 : ATTR2;
   float4 pos : SV_Position;
};

// 透视与线性两个重心坐标，另按 GetAttributeAtVertex 读三次平直属性：三个顶点
// 的值经两个重心坐标加权后与插值得到的 attr1、attr2 比较，形状同 vkd3d-proton
// 的 ps_barycentrics.ps_6_1.hlsl。
uint4 sm61_bary_ps(VOut vout,
                   float3 bary_perspective : SV_Barycentrics,
                   noperspective float3 bary_noperspective : SV_Barycentrics1)
    : SV_Target
{
   float result_perspective =
      GetAttributeAtVertex(vout.attr0, 0) * bary_perspective.x +
      GetAttributeAtVertex(vout.attr0, 1) * bary_perspective.y +
      GetAttributeAtVertex(vout.attr0, 2) * bary_perspective.z;
   float result_noperspective =
      GetAttributeAtVertex(vout.attr0, 0) * bary_noperspective.x +
      GetAttributeAtVertex(vout.attr0, 1) * bary_noperspective.y +
      GetAttributeAtVertex(vout.attr0, 2) * bary_noperspective.z;
   float4 res;
   res.x = abs(vout.attr1 - result_perspective) * 20.0;
   res.y = abs(vout.attr2 - result_noperspective) * 20.0;
   res.z = GetAttributeAtVertex(vout.attr0, 0) / 255.0;
   res.w = (64.0 / 255.0) * (dot(bary_perspective, 1.0.xxx) +
                             dot(bary_noperspective, 1.0.xxx));
   return asuint(res);
}

// 屏幕空间（线性）重心坐标一份，不读任何属性。
uint4 sm61_bary_np_ps(noperspective float3 bary : SV_Barycentrics) : SV_Target
{
   return asuint(float4(bary, 0.0f));
}

// 质心调整的屏幕空间重心坐标一份。
uint4 sm61_bary_centroid_ps(centroid noperspective float3 bary : SV_Barycentrics)
    : SV_Target
{
   return asuint(float4(bary, 0.0f));
}

// 按采样计算的重心坐标一份。
uint4 sm61_bary_sample_ps(sample noperspective float3 bary : SV_Barycentrics)
    : SV_Target
{
   return asuint(float4(bary, 0.0f));
}

// 配对的顶点着色器：写三个属性与位置，与四个像素入口的输入签名对位。ATTR0 带
// nointerpolation，像素段的 GetAttributeAtVertex 读它。
VOut sm61_bary_vs(uint vid : SV_VertexID)
{
   VOut vout;
   vout.attr0 = (float)vid;
   vout.attr1 = 1.0f + (float)vid;
   vout.attr2 = 2.0f + (float)vid;
   vout.pos = float4((float)vid, (float)vid, 0.0f, 1.0f);
   return vout;
}
