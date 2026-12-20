/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

// rk3588gpu-win/mesa/src/panfrost/vulkan/tests/poly_shaders/tess_modes.tese：离线单测的域、间隔与点模式用例
//
// 同一份源码按宏编成九个模块，把"域三个 × 间隔三个 × 点模式开/关"补齐：
//   - 域：不给宏是四边形（quads），DOMAIN_TRI 是三角形（triangles），DOMAIN_ISO 是等值线（isolines）；
//   - 间隔：不给宏是等距（equal_spacing），SPACING_EVEN 是分数偶数，SPACING_ODD 是分数奇数；
//   - 点模式：POINT_MODE 加上 point_mode。
// 等距与不点模式的那三份已由 tess_tri.tese、tess_quad.tese、tess_iso.tese 覆盖，这里只编
// 缺的九份：每个域各编分数偶数、分数奇数、点模式（点模式配等距间隔）。
// 位置按控制点插值，颜色取 0 号控制点，与那三份的写法一致。
// 编译（在 poly_shaders 目录下执行；Vulkan SDK 1.4.363.0，SPIR-V 1.3。spv2h.py 在
// 主仓库的 mesa/tests/tools/：本目录向上七级是主仓库的 mesa，再从那里进 tests/tools）：
//   glslc --target-env=vulkan1.1 -O -DDOMAIN_TRI -DSPACING_EVEN tess_modes.tese -o tess_modes_tri_even.spv
//   glslc --target-env=vulkan1.1 -O -DDOMAIN_TRI -DSPACING_ODD  tess_modes.tese -o tess_modes_tri_odd.spv
//   glslc --target-env=vulkan1.1 -O -DDOMAIN_TRI -DPOINT_MODE  tess_modes.tese -o tess_modes_tri_point.spv
//   glslc --target-env=vulkan1.1 -O -DSPACING_EVEN             tess_modes.tese -o tess_modes_quad_even.spv
//   glslc --target-env=vulkan1.1 -O -DSPACING_ODD              tess_modes.tese -o tess_modes_quad_odd.spv
//   glslc --target-env=vulkan1.1 -O -DPOINT_MODE               tess_modes.tese -o tess_modes_quad_point.spv
//   glslc --target-env=vulkan1.1 -O -DDOMAIN_ISO -DSPACING_EVEN tess_modes.tese -o tess_modes_iso_even.spv
//   glslc --target-env=vulkan1.1 -O -DDOMAIN_ISO -DSPACING_ODD  tess_modes.tese -o tess_modes_iso_odd.spv
//   glslc --target-env=vulkan1.1 -O -DDOMAIN_ISO -DPOINT_MODE  tess_modes.tese -o tess_modes_iso_point.spv
//   python ../../../../../../../tests/tools/spv2h.py tess_modes_<名>.spv tess_modes_<名>_spv.h tess_modes_<名>_spv
// 文档：VK-GTS-TESS
#version 450

#if defined(DOMAIN_TRI)
#  define DOMAIN triangles
#elif defined(DOMAIN_ISO)
#  define DOMAIN isolines
#else
#  define DOMAIN quads
#endif

#if defined(SPACING_EVEN)
#  define SPACING fractional_even_spacing
#elif defined(SPACING_ODD)
#  define SPACING fractional_odd_spacing
#else
#  define SPACING equal_spacing
#endif

#if defined(POINT_MODE)
#  define POINT_QUAL , point_mode
#else
#  define POINT_QUAL
#endif

layout(DOMAIN, SPACING, ccw POINT_QUAL) in;

layout(location = 0) in vec3 tc_col[];
layout(location = 0) out vec3 te_col;

void main() {
#if defined(DOMAIN_ISO)
   // 四个控制点是两条线的端点：0、1 是第一段，2、3 是第二段
   vec2 t = gl_TessCoord.xy;
   vec4 a = mix(gl_in[0].gl_Position, gl_in[1].gl_Position, t.x);
   vec4 b = mix(gl_in[2].gl_Position, gl_in[3].gl_Position, t.x);
   gl_Position = mix(a, b, t.y);
#elif defined(DOMAIN_TRI)
   vec3 b = gl_TessCoord;
   gl_Position = b.x * gl_in[0].gl_Position + b.y * gl_in[1].gl_Position +
                 b.z * gl_in[2].gl_Position;
#else
   // 0 左上、1 右上、2 右下、3 左下
   vec2 t = gl_TessCoord.xy;
   vec4 a = mix(gl_in[0].gl_Position, gl_in[1].gl_Position, t.x);
   vec4 b = mix(gl_in[3].gl_Position, gl_in[2].gl_Position, t.x);
   gl_Position = mix(a, b, t.y);
#endif
   te_col = tc_col[0];
}
