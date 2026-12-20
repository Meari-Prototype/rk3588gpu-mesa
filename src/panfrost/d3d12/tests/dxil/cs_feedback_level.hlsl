/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 计算着色器：从 register(t0, space0) 的纹理数组按层号与 mip 级别取样，并向
// register(u0, space0) 的 MipRegionUsed 反馈纹理数组写一次指定级别的采样器
// 反馈。
//
// 反馈纹理按层号编成数组，每层与配对纹理的 mip 链同形。写入与 MinMip 的一份
// 相同：DXIL 里是 UAV 的一种，翻译库把它声明成 R64ui 的存储图像，每次写入是
// 一次 64 位整数原子或。层号与 mip 级别取自线程号，工作组 8×8×1。
// 文档：D12-DXIL-CONT
Texture2DArray<float4> tex : register(t0, space0);
SamplerState samp : register(s0, space0);
FeedbackTexture2DArray<SAMPLER_FEEDBACK_MIP_REGION_USED> feedback
   : register(u0, space0);

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
   float2 uv = float2(tid.xy) / 64.0f;
   uint layer = tid.x & 3;
   float level = (float)(tid.y & 1);

   feedback.WriteSamplerFeedbackLevel(tex, samp,
                                       float3(uv, (float)layer), level);
}
