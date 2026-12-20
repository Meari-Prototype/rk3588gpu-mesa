#version 310 es
// 文档：VK-GTS-TESS
// （#version 必须在 ES 着色器的第一行，文件说明因此排在它之后）
// rk3588gpu-win/mesa/src/panfrost/vulkan/tests/poly_shaders/tess_tesc_barrier.tesc：离线单测的调用间屏障用例
//
// 着色器正文取自一致性测试 dEQP-VK.tessellation.shader_input_output.barrier() 的外壳
// 着色器（VK-GL-CTS 1.4.4.2，vktTessellationShaderInputOutputTests.cpp 的
// Barrier::initPrograms），只把常量 NUM_VERTICES 代成 32。输出补丁是 32 个控制点，六条 barrier() 把各调用
// 对补丁输出与逐顶点输出的读写分成七段：每一段里读到的必须是所有调用在上一段写完
// 的值。例如 5 号调用在第二段把补丁输出写成 0.5，全部调用在第三段读它；31 号调用在
// 第四段又把它写成 31。
// 离线单测据此核对：外壳着色器降成计算程序后六条屏障都还在、范围是工作组，编出的
// v10 程序里有六条 BARRIER 指令。
// 编译（在 poly_shaders 目录下执行；Vulkan SDK 1.4.363.0。不带 -O，与一致性测试
// 编这个着色器的方式相同。spv2h.py 在主仓库的 mesa/tests/tools/：本目录向上七级是
// 主仓库的 mesa，再从那里进 tests/tools）：
//   glslc --target-env=vulkan1.0 tess_tesc_barrier.tesc -o tess_tesc_barrier.spv
//   python ../../../../../../../tests/tools/spv2h.py tess_tesc_barrier.spv tess_tesc_barrier_spv.h tess_tesc_barrier_spv
/*
 * Copyright (c) 2014 The Android Open Source Project
 * Copyright (c) 2016 The Khronos Group Inc.
 * SPDX-License-Identifier: Apache-2.0
 */

#extension GL_EXT_tessellation_shader : require

layout(vertices = 32) out;

layout(location = 0) in  highp float in_tc_attr[];
layout(location = 0) out highp float in_te_attr[];

layout(location = 1) patch out highp float in_te_patchAttr;

void main (void)
{
    in_te_attr[gl_InvocationID] = in_tc_attr[gl_InvocationID];
    in_te_patchAttr = 0.0f;

    barrier();

    if (gl_InvocationID == 5)
        in_te_patchAttr = float(gl_InvocationID)*0.1;

    barrier();

    highp float temp = in_te_patchAttr + in_te_attr[gl_InvocationID];

    barrier();

    if (gl_InvocationID == 32-1)
        in_te_patchAttr = float(gl_InvocationID);

    barrier();

    in_te_attr[gl_InvocationID] = temp;

    barrier();

    temp = temp + in_te_attr[(gl_InvocationID+1) % 32];

    barrier();

    in_te_attr[gl_InvocationID] = 0.25*temp;

    gl_TessLevelInner[0] = 32.0;
    gl_TessLevelInner[1] = 32.0;

    gl_TessLevelOuter[0] = 32.0;
    gl_TessLevelOuter[1] = 32.0;
    gl_TessLevelOuter[2] = 32.0;
    gl_TessLevelOuter[3] = 32.0;
}
