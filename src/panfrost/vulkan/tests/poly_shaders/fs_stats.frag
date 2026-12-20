/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 片元着色器统计的用例：一个最简片元着色器，写一个颜色。
 *
 * 编译（在本目录下）：
 *   C:\VulkanSDK\1.4.363.0\Bin\glslc.exe --target-env=vulkan1.2 -fshader-stage=frag -o fs_stats.spv fs_stats.frag
 *   python ..\..\..\..\..\..\..\tests\tools\spv2h.py fs_stats.spv fs_stats_spv.h fs_stats_spv
 *
 * 要点：片元调用计数由驱动在编译时插进入口，GLSL 里看不到。用最简的着色器，
 * 编出的二进制只随"插不插统计"变化。
 */
// 文档：VK-GTS-STATS
#version 450

layout(location = 0) out vec4 o_color;

void main()
{
   o_color = vec4(1.0, 0.0, 1.0, 1.0);
}
