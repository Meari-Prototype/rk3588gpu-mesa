/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9NonLegacyMath.h --
 *    D3D9 着色器翻译在没有"0 乘任何数得 0"规则的 GPU 上怎样防止出无穷：
 *    翻译器把 RCP 与 POW 的结果夹到 ±D3D9_NONLEGACY_CLAMP_MAX，后续的
 *    乘法里 0 乘它仍得 0，不会变成 NaN。
 *
 *    为什么要夹：D3D9 硬件按"0 乘任何数得 0"（legacy math rules）算乘法，
 *    运行时与应用的着色器都依赖这条规则。例：d3d9.dll 把聚光灯转成的
 *    vs_2_0 着色器按 rcp(cos(Theta/2) - cos(Phi/2)) 求聚光因子，
 *    Theta == Phi 时是 rcp(0) = 无穷，再乘颜色里为 0 的分量；按 IEEE 规则
 *    这些分量都成 NaN，输出颜色夹成 0（黑）。gallium 驱动报
 *    legacy_math_rules 时翻译器不夹，交给硬件的 0 乘规则。
 *
 *    POW 也要夹：上例里 rcp 夹到界以后再乘 (rho - cos(Phi/2))，Falloff 大于
 *    1 时 pow 仍会溢出成无穷，后面同样出 NaN。
 *
 *    本头文件用 C 写（D3D9NineShader.c 是 C），只放钳位界与按翻译结果语义
 *    写的参考算式：翻译器发出的 TGSI 与这里的算式逐项对应，单测
 *    D3D9NonLegacyMath_test.cpp 用它们按运行时实发的着色器逐条复算。
 * 文档：D9-DEV-FF
 */

#ifndef D3D10UMD_D3D9_NONLEGACY_MATH_H
#define D3D10UMD_D3D9_NONLEGACY_MATH_H

#include <float.h>
#include <math.h>

/* 钳位界取 FLT_MAX 的一半：结果再乘一个不超过 2 的数也不溢出（Gallium
 * Nine 的取值，注释写 FLT_MAX 本身在部分游戏里出问题）。 */
#define D3D9_NONLEGACY_CLAMP_MAX (FLT_MAX / 2.0f)

/* 夹到 ±D3D9_NONLEGACY_CLAMP_MAX。NaN 按 fminf/fmaxf 的规则成界值，与
 * GPU 上 MIN/MAX 取非 NaN 一侧的行为一致。 */
static inline float
d3d9_nonlegacy_clamp(float x)
{
   return fmaxf(-D3D9_NONLEGACY_CLAMP_MAX, fminf(D3D9_NONLEGACY_CLAMP_MAX, x));
}

/* 翻译后 RCP 的结果：1/x 再夹。 */
static inline float
d3d9_nonlegacy_rcp(float x)
{
   return d3d9_nonlegacy_clamp(1.0f / x);
}

/* 翻译后 POW 的结果：底数取绝对值（D3D9 的 pow 定义），指数为 0 时恒 1
 * （含 0 的 0 次方），其余 pow 后再夹上界（底数非负，结果不为负）。 */
static inline float
d3d9_nonlegacy_pow(float base, float exponent)
{
   if (exponent == 0.0f)
      return 1.0f;
   return fminf(D3D9_NONLEGACY_CLAMP_MAX, powf(fabsf(base), exponent));
}

#endif /* D3D10UMD_D3D9_NONLEGACY_MATH_H */
