/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// 带裁剪距离与剔除距离的顶点着色器：两项各一个分量，在寄存器里按分量掩码相邻。
// 阶段链接把它们映射到 Vulkan 的 ClipDistance 与 CullDistance 内建变量。
// 文档：D12-DXIL-CONT
struct VSOut {
   float4 position : SV_Position;
   float clip : SV_ClipDistance;
   float cull : SV_CullDistance;
};

VSOut main()
{
   VSOut o;
   o.position = float4(0.0, 0.0, 0.0, 0.0);
   o.clip = 0.0;
   o.cull = 0.0;
   return o;
}
