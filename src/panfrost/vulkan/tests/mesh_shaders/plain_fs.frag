/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 普通的片元着色器：把顶点段传下来的颜色原样写进颜色附件。
 *
 * 与 plain_vs.vert 配对，供 panvk_mesh_compile_test 编译后取二进制的摘要：它不用
 * 网格与任务着色器，改动这两段的代码不应改变它的编译结果。
 *
 * 编译（Vulkan SDK 1.4.363.0，在本目录下执行）：
 *   C:\VulkanSDK\1.4.363.0\Bin\glslc.exe --target-env=vulkan1.2 -o plain_fs.spv plain_fs.frag
 *   python -I ..\..\..\..\..\..\..\tests\tools\spv2h.py plain_fs.spv plain_fs_spv.h plain_fs_spv
 */
// 文档：VK-GTS-MESH
#version 450

layout(location = 0) in vec4 v_color;
layout(location = 0) out vec4 o_color;

void main()
{
   o_color = v_color;
}
