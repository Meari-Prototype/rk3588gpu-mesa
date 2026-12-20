/*
 * Copyright (c) 2015 The Khronos Group Inc.
 * Copyright (c) 2015 Samsung Electronics Co., Ltd.
 * Copyright (c) 2016 The Android Open Source Project
 * Copyright (c) 2018 The Khronos Group Inc.
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * 开发板 dEQP-VK.transform_feedback.fuzz.2_level_array.vec4.vertex 的顶点着色器。
 * 用例日志不记着色器源码，这一份按一致性测试的生成规则写出
 * （vktTransformFeedbackFuzzLayoutCase.cpp 的 generateTestShader、generateDeclaration
 * 与 generateAssignment；用例定义在 vktTransformFeedbackFuzzLayoutTests.cpp 的
 * 2_level_array 一段）：一个带 xfb_buffer 与 xfb_offset 的输出块，成员是
 * highp vec4 var[2][2]，main 逐个元素赋常数，不写 gl_Position。
 *
 * 块布局与 16 个常数取开发板实测的用例日志：
 *   Block { buffer = 0, offset = 0, size = 64 }
 *   var[0][0] { type = vec4, arraySize = 2, offset = 0, arrayStride = 16 }
 *   var[1][0] { type = vec4, arraySize = 2, offset = 32, arrayStride = 16 }
 *   Expected 的 64 字节按小端 float 读出就是下面 16 个数。
 *
 * 编译（在 src\panfrost\vulkan\tests\poly_shaders 下）：
 *   C:\VulkanSDK\1.4.363.0\Bin\glslc.exe --target-env=vulkan1.0 -o xfb_fuzz_2_level_array_vec4.spv xfb_fuzz_2_level_array_vec4.vert
 *   python ..\..\..\..\..\..\..\tests\tools\spv2h.py xfb_fuzz_2_level_array_vec4.spv xfb_fuzz_2_level_array_vec4_spv.h xfb_fuzz_2_level_array_vec4_spv
 */
// 文档：VK-GTS-XFB
#version 450

layout(location = 0, xfb_buffer = 0, xfb_offset = 0) out Block // sizeInBytes=64 sizeInLocations=4
{
	highp vec4 var[2][2];
};

void main (void)
{
	var[0][0] = vec4(-89.0f, 30.0f, -70.0f, -60.0f);
	var[0][1] = vec4(72.0f, -102.0f, -100.0f, 84.0f);
	var[1][0] = vec4(-31.0f, 68.0f, 104.0f, 14.0f);
	var[1][1] = vec4(83.0f, -117.0f, 75.0f, 12.0f);
}
