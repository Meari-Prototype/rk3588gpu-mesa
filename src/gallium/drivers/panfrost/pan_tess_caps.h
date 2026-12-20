/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 外壳（TCS）与域（TES）两个阶段的能力判定与边界的纯逻辑。
 *
 * pan_screen.c 用它决定报不报这两个阶段的着色器能力与细分相关的屏能力，pan_tess.c
 * 的 set_patch_vertices 用它核每补丁控制点数。判定放进头文件里的纯函数，主机单测
 *（pan_tess_caps_test.c）与驱动用的是同一份。
 *
 * 开关只用 RK_GS，没有另设一个细分开关：细分的两个阶段与几何着色器的模拟共用软件
 * 顶点着色器（pan_gs.c 的 panfrost_gs_compile_vs_sw）与计算派发链（pan_csf.c 的
 * csf_launch_gs_compute / csf_launch_gs_rast），关掉几何着色器等于关掉这条链，细分
 * 单独打开没有可走的执行路径。口径见 rk3588gpu-win/docs/d3d-umd/gs-so/gs-compile/README.md 的
 * "开关"一节：RK_GS 缺省打开、只在 Mali v10 及以上打开，只有字符串 "0" 关闭。
 */
// 文档：D11-TESS、D11-TESS-CHAIN

#ifndef PAN_TESS_CAPS_H
#define PAN_TESS_CAPS_H

#include <stdbool.h>
#include <string.h>

/* 细分两个阶段的最低架构。与几何着色器相同：v10（Mali-G610，本项目唯一的被测设备）
 * 及以上；更早的架构在本项目的 Windows 构建里根本不建（meson.build 的
 * panfrost_versions），判定留在函数里，单测逐值核架构号一侧的边界。 */
#define PAN_TESS_ARCH_MIN 10

/* 声明的域的可用取值上界：nir->info.tess._primitive_mode 的
 * TESS_PRIMITIVE_UNSPECIFIED(0) / TRIANGLES(1) / QUADS(2) / ISOLINES(3)
 *（src/compiler/shader_enums.h 的 enum tess_primitive_mode）。
 * 这个字段是域，不是输出拓扑：外壳与域各声明一份（dcl_tess_domain），经
 * TGSI_PROPERTY_TES_PRIM_MODE 发进各自的阶段
 *（ShaderTGSI_hs.c 的 hs_emit_tes_properties），tgsi_to_nir 对 TCS 与 TES 都收
 * 这一属性（tgsi_to_nir.c）；外壳没声明域时为 UNSPECIFIED(0)——所以 0 在
 * 这里放行，在建状态处拒 0 会拒掉这种程序。输出拓扑与绕向不在这一字段，在
 * point_mode 与 ccw 两个位段（同一函数的 point mode 与 winding 分支发出），
 * 落到绘制图元的换算在 pan_tess_chain.h 的 pan_tess_rast_state。上界之外的取值在
 * 细分内核那一侧没有对应的一个（libpan 的细分器只编了 isoline / tri / quad 三个）。 */
#define PAN_TESS_MAX_PRIMITIVE_MODE 3

/* 声明的划分的可用取值上界：nir->info.tess.spacing 的
 * TESS_SPACING_UNSPECIFIED(0) / EQUAL(1) / FRACTIONAL_ODD(2) / FRACTIONAL_EVEN(3)
 *（src/compiler/shader_enums.h 的 enum gl_tess_spacing）。SDK 的整数与
 * 2 的幂划分都由前端落成等值（2 的幂由外壳把细分因子取到 2 的幂），奇分数与
 * 偶分数各自对应；上界之外的取值没有对应的间隔方式。 */
#define PAN_TESS_MAX_SPACING 3

/* 每补丁控制点数的范围：D3D11 的 33～64 号拓扑是 1～32 个控制点的补丁列表
 *（前端 InputAssembly.cpp 按同号换算后经 pipe 的 set_patch_vertices 交给屏）。
 * 上限与外壳声明的输出控制点数上限相同（D3D11 的
 * D3D11_HS_MAX_OUTPUT_CONTROL_POINT_COUNT = 32）。 */
#define PAN_TESS_MIN_PATCH_VERTICES 1
#define PAN_TESS_MAX_PATCH_VERTICES 32

/* 补丁级 varyings 的上限，即外壳输出给域的补丁常量个数。对照 asahi 的
 * agx_pipe.c（agx_init_screen_caps）里 caps->max_shader_patch_varyings = 32：
 * 两边都是 D3D11 补丁常量寄存器数（o0～o31）与 GL_MAX_PATCH_VARYINGS 的同一个数。 */
#define PAN_TESS_MAX_SHADER_PATCH_VARYINGS 32

/* RK_GS 的关闭判定：只有字符串 "0" 关闭；没设（NULL）与设成别的值都是打开。
 * pan_screen.c 的几何着色器与细分用同一个判定，两个阶段的开关状态不会分叉。 */
static inline bool
pan_rk_gs_off(const char *rk_gs)
{
   return rk_gs != NULL && strcmp(rk_gs, "0") == 0;
}

/* 细分两个阶段是否打开：架构到 v10 且 RK_GS 不为 0。
 * rk_gs 是 os_get_option("RK_GS") 的原样返回值，本函数不读环境变量，
 * 单测因此能把每个取值各传一遍。 */
static inline bool
pan_tess_enabled(unsigned arch, const char *rk_gs)
{
   return arch >= PAN_TESS_ARCH_MIN && !pan_rk_gs_off(rk_gs);
}

/* pipe 的 set_patch_vertices 收到的每补丁控制点数是否可用。0 是"非补丁拓扑"，
 * 前端每次设拓扑都调（补丁拓扑传 1～32，其余传 0），所以 0 是合法值；
 * 33～255 越界，返回 false 让调用方写原因，不夹到 32。 */
static inline bool
pan_tess_patch_vertices_ok(unsigned patch_vertices)
{
   if (patch_vertices == 0)
      return true;

   return patch_vertices >= PAN_TESS_MIN_PATCH_VERTICES &&
          patch_vertices <= PAN_TESS_MAX_PATCH_VERTICES;
}

/* 建状态时核的声明取值：域（两个阶段共用 NIR 的 _primitive_mode 字段，取值与
 * 归属见 PAN_TESS_MAX_PRIMITIVE_MODE 的注释）。越界不回落到 TRIANGLES——细分器
 * 按它选内核，选错就是画错。 */
static inline bool
pan_tess_primitive_mode_ok(unsigned mode)
{
   return mode <= PAN_TESS_MAX_PRIMITIVE_MODE;
}

/* 建状态时核的声明取值：划分（gl_tess_spacing）。只判合法性，不折算——SDK 的
 * 未定义与保留值在带 D3D 字节码的一路已被翻译层回错，"未指定时按域取缺省"的
 * 换算在 pan_tess_params.h 的参数换算里。 */
static inline bool
pan_tess_spacing_ok(unsigned spacing)
{
   return spacing <= PAN_TESS_MAX_SPACING;
}

/* 外壳声明的输出控制点数（nir->info.tess.tcs_vertices_out）的上限与输入侧相同（32）。
 * 下限是 0：D3D11 功能规范第 22.3.19 节 dcl_output_control_point_count {0..32}，"the Hull
 * Shader can output 0 control points if they are not needed"；输出 0 个控制点时外壳只写
 * 细分因子与补丁常量，域着色器只读补丁常量。外壳计算程序的工作组宽度按
 * MAX2(输出控制点数, 1) 取，poly 按 0 个逐顶点输出算步长（poly/geometry.h 的
 * poly_tcs_out_stride）。超过 32 时建状态失败并写取值：派发链按这个数定工作组宽度与
 * 输出缓冲步长，没有可夹的合法值。 */
static inline bool
pan_tess_output_cp_count_ok(unsigned output_cp_count)
{
   return output_cp_count <= PAN_TESS_MAX_PATCH_VERTICES;
}

#endif /* PAN_TESS_CAPS_H */
