/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 像素着色器：按 TEXCOORD0 的坐标从 register(t0, space0) 读纹理，并向
// register(u0, space0) 的 MinMip 反馈纹理写一次采样器反馈。
//
// 反馈纹理在 DXIL 里是 UAV 的一种（dumpbin 的 Dim 是 fbtex2d、Format 是
// invalid），翻译库把它声明成 R64ui 的存储图像，每次写入是一次 64 位整数
// 原子或。纹理与采样器各一项，输入是两个分量的 TEXCOORD0，输出 SV_Target0
// 的四个分量。
// 文档：D12-DXIL-CONT
Texture2D<float4> tex : register(t0, space0);
SamplerState samp : register(s0, space0);
FeedbackTexture2D<SAMPLER_FEEDBACK_MIN_MIP> feedback : register(u0, space0);

float4 main(float2 uv : TEXCOORD0) : SV_Target
{
   feedback.WriteSamplerFeedback(tex, samp, uv);
   return tex.Sample(samp, uv);
}
