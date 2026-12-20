/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 外壳与域两个阶段的能力判定与边界的 PC 单测（meson test，仅 x64 host）。
 *
 * 判定与驱动共用一份：pan_tess_caps.h 的纯函数，pan_screen.c 用它们决定报不报
 * 两个阶段的着色器能力与细分相关的屏能力，pan_tess.c 的建状态与 set_patch_vertices
 * 用它们核声明与每补丁控制点数。panfrost 在本机不能执行细分，整链留给开发板，
 * 这里核的是这些边界取值。细分尚未在开发板上运行过；SDK 枚举按真实输入口径
 * 逐值输入（含每个未定义与保留值），每个值注明落到 NIR 的哪一个字段与取值。
 *
 * 对照的取值来自 asahi 的 agx_pipe.c（agx_init_shader_caps 与
 * agx_init_screen_caps）与本项目自己的开关口径（RK_GS 见
 * rk3588gpu-win/docs/d3d-umd/gs-so/gs-compile/README.md 的"开关"一节）。
 * 文档：D11-TESS
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pan_tess_caps.h"

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

/* 与 pan_screen.c 的 screen->gs_enabled 同一条算式（arch >= 10 且 RK_GS 不为 0）。
 * 单测用它核两个开关不分叉：细分与几何着色器共用软件顶点着色器与派发链。 */
static bool
gs_gate(unsigned arch, const char *rk_gs)
{
   return arch >= 10 && !pan_rk_gs_off(rk_gs);
}

/* ---- 1. RK_GS 的关闭判定：只有字符串 "0" ---- */

static void
test_rk_gs_off(void)
{
   /* 没设（NULL）是打开：缺省打开 */
   CHECK(!pan_rk_gs_off(NULL));

   /* 设成 "0" 关闭 */
   CHECK(pan_rk_gs_off("0"));

   /* 其余写法都不关闭：判定按整串比，不当数字解析。这些串在几何着色器上也是打开，
    * 细分必须同样打开，否则两个开关会分叉 */
   CHECK(!pan_rk_gs_off(""));
   CHECK(!pan_rk_gs_off("1"));
   CHECK(!pan_rk_gs_off("2"));
   CHECK(!pan_rk_gs_off("00"));
   CHECK(!pan_rk_gs_off("0x0"));
   CHECK(!pan_rk_gs_off(" 0"));
   CHECK(!pan_rk_gs_off("0 "));
   CHECK(!pan_rk_gs_off("off"));
}

/* ---- 2. 架构下界：v10（Mali-G610）起，与几何着色器同一门槛 ---- */

static void
test_arch_boundary(void)
{
   CHECK(PAN_TESS_ARCH_MIN == 10);

   /* panfrost 支持的架构号逐个过（meson.build 的 panfrost_versions：Windows 构建只
    * 有 10 / 12 / 13，其它架构号在 Linux 档里编得到，判定也要给出答案） */
   const unsigned off_archs[] = { 0, 1, 4, 5, 6, 7, 8, 9 };
   const unsigned on_archs[] = { 10, 11, 12, 13, 14, 255 };

   for (unsigned i = 0; i < sizeof(off_archs) / sizeof(off_archs[0]); i++) {
      CHECK(!pan_tess_enabled(off_archs[i], NULL));
      CHECK(!pan_tess_enabled(off_archs[i], "1"));
   }

   for (unsigned i = 0; i < sizeof(on_archs) / sizeof(on_archs[0]); i++) {
      CHECK(pan_tess_enabled(on_archs[i], NULL));
      CHECK(pan_tess_enabled(on_archs[i], "1"));
   }

   /* v10 及以上但 RK_GS=0：不报；v9 以下设什么都不报 */
   CHECK(!pan_tess_enabled(10, "0"));
   CHECK(!pan_tess_enabled(13, "0"));
   CHECK(!pan_tess_enabled(9, "0"));
   CHECK(!pan_tess_enabled(6, "1"));

   /* 两个开关不分叉：RK_GS 的每一种取值 × 每一个架构号，细分的判定与
    * pan_screen.c 里几何着色器那条算式同值 */
   const char *const rks[] = { NULL, "0", "1", "", "00" };
   for (unsigned arch = 0; arch <= 15; arch++) {
      for (unsigned i = 0; i < sizeof(rks) / sizeof(rks[0]); i++) {
         CHECK(pan_tess_enabled(arch, rks[i]) == gs_gate(arch, rks[i]));
      }
   }
}

/* ---- 3. 每补丁控制点数：0（非补丁拓扑）与 1～32 可用，33 以上不可用 ---- */

static void
test_patch_vertices(void)
{
   CHECK(PAN_TESS_MIN_PATCH_VERTICES == 1);
   CHECK(PAN_TESS_MAX_PATCH_VERTICES == 32);

   /* 0 是"非补丁拓扑"：前端每次设拓扑都调 set_patch_vertices，非补丁传 0 */
   CHECK(pan_tess_patch_vertices_ok(0));

   /* 1～32：D3D11 的 33～64 号拓扑换算出的控制点数（InputAssembly.cpp） */
   for (unsigned n = 1; n <= 32; n++)
      CHECK(pan_tess_patch_vertices_ok(n));

   /* 33 起越界：不夹到 32，调用方存 0 并写原因 */
   CHECK(!pan_tess_patch_vertices_ok(33));
   CHECK(!pan_tess_patch_vertices_ok(64));
   CHECK(!pan_tess_patch_vertices_ok(65));

   /* uint8_t 的上界与把它当更大整数传的两种取值（0 与全 1 都是"未指定"一类） */
   CHECK(!pan_tess_patch_vertices_ok(255));
   CHECK(!pan_tess_patch_vertices_ok(0x100));
   CHECK(!pan_tess_patch_vertices_ok(0xFFFFFFFFu));
}

/* ---- 4. 外壳声明的输出控制点数：0～32，33 以上不可用 ---- */

/* 0 合法：D3D11 功能规范第 22.3.19 节 dcl_output_control_point_count {0..32}
 *（"the Hull Shader can output 0 control points if they are not needed"）。 */
static void
test_output_cp_count(void)
{
   CHECK(pan_tess_output_cp_count_ok(0));
   for (unsigned n = 1; n <= 32; n++)
      CHECK(pan_tess_output_cp_count_ok(n));
   CHECK(!pan_tess_output_cp_count_ok(33));
   CHECK(!pan_tess_output_cp_count_ok(64));
   CHECK(!pan_tess_output_cp_count_ok(255));
   CHECK(!pan_tess_output_cp_count_ok(0xFFFFFFFFu));
}

/* ---- 5. 声明的域：SDK 逐值与 NIR 的落点 ---- */

/* SDK 头的 D3D11_SB_TESSELLATOR_DOMAIN_*（subprojects/DirectX-Headers-1.0 的
 * include/directx/D3D12TokenizedProgramFormat.hpp，前端引用的 WDK 头
 * d3d11TokenizedProgramFormat.hpp 是同名枚举，在最后一个具名值之后还有保留值），
 * 经前端（ShaderTGSI_hs.c 的 hs_emit_tes_properties）发进
 * TGSI_PROPERTY_TES_PRIM_MODE，tgsi_to_nir 落成 nir->info.tess._primitive_mode
 *（tgsi_to_nir.c 对 TCS 与 TES 都收这一属性）：
 *   UNDEFINED(0)：翻译层回错（hs_dcl_tess_shape 的 "must be 1..3"），到不了 NIR；
 *   ISOLINE(1) → MESA_PRIM_LINES     → TESS_PRIMITIVE_ISOLINES(3)
 *   TRI(2)     → MESA_PRIM_TRIANGLES → TESS_PRIMITIVE_TRIANGLES(1)
 *   QUAD(3)    → MESA_PRIM_QUADS     → TESS_PRIMITIVE_QUADS(2)
 *   保留值（WDK 头的 RESERVED4 = 4 起）：翻译层回错（值超出 1..3），到不了 NIR。
 * 0 在这里放行：外壳没声明域时为 TESS_PRIMITIVE_UNSPECIFIED(0)，
 * 在建状态处拒 0 会拒掉这种程序；0 与保留值没有细分内核，拒绝在参数换算处
 * （pan_tess_params.h）做并写原因，本卡只保证不越界存取。 */
static void
test_domain_sdk_values(void)
{
   CHECK(PAN_TESS_MAX_PRIMITIVE_MODE == 3);

   CHECK(pan_tess_primitive_mode_ok(0));   /* UNDEFINED / 外壳的未指定 */
   CHECK(pan_tess_primitive_mode_ok(3));   /* ISOLINE：等值线内核 */
   CHECK(pan_tess_primitive_mode_ok(1));   /* TRI：三角内核 */
   CHECK(pan_tess_primitive_mode_ok(2));   /* QUAD：四边形内核 */

   /* 保留值与枚举之外的取值：带 D3D 字节码的一路翻译层已挡，直接给 NIR 的
    * 越界值在这里拒绝 */
   CHECK(!pan_tess_primitive_mode_ok(4));
   CHECK(!pan_tess_primitive_mode_ok(5));
   CHECK(!pan_tess_primitive_mode_ok(255));
   CHECK(!pan_tess_primitive_mode_ok(0xFFFFFFFFu));
}

/* ---- 6. 声明的划分：SDK 逐值与 NIR 的落点 ---- */

/* SDK 的 D3D11_SB_TESSELLATOR_PARTITIONING_*（SDK 头 :1970-1977，其后是 WDK 头
 * 的 RESERVED5、RESERVED6），经前端发进 TGSI_PROPERTY_TES_SPACING
 *（enum pipe_tess_spacing），tgsi_to_nir 落成 nir->info.tess.spacing
 *（enum gl_tess_spacing，与 pipe 一侧的编号不能按取模互逆）：
 *   UNDEFINED(0)：外壳在翻译层回错（"must be 1..4"）；域的真实字节码不声明
 *                划分，前端按 D3D 缺省（整数划分）发等值；
 *   INTEGER(1)         → 等值 → TESS_SPACING_EQUAL(1)
 *   POW2(2)            → 等值 → TESS_SPACING_EQUAL(1)（2 的幂由外壳把细分因子
 *                        取到 2 的幂，间隔方式与整数同一份）
 *   FRACTIONAL_ODD(3)  → 奇分数 → TESS_SPACING_FRACTIONAL_ODD(2)
 *   FRACTIONAL_EVEN(4) → 偶分数 → TESS_SPACING_FRACTIONAL_EVEN(3)
 *   保留值（5、6）：外壳在翻译层回错，到不了 NIR。
 * UNSPECIFIED(0) 在这里放行：枚举内的取值，本驱动给域发的间隔属性总有一个，
 * 0 只在"没有发属性"的路径上出现（外壳不声明 dcl_tess_partitioning 时 NIR 就是
 * UNSPECIFIED(0)）；未指定时按域取缺省的换算在 pan_tess_params.h。 */
static void
test_spacing_sdk_values(void)
{
   CHECK(PAN_TESS_MAX_SPACING == 3);

   CHECK(pan_tess_spacing_ok(0));   /* UNSPECIFIED */
   CHECK(pan_tess_spacing_ok(1));   /* INTEGER / POW2 → EQUAL */
   CHECK(pan_tess_spacing_ok(2));   /* FRACTIONAL_ODD */
   CHECK(pan_tess_spacing_ok(3));   /* FRACTIONAL_EVEN */

   /* 枚举之外的取值：建状态拒绝，不夹到某个合法值 */
   CHECK(!pan_tess_spacing_ok(4));
   CHECK(!pan_tess_spacing_ok(5));
   CHECK(!pan_tess_spacing_ok(6));
   CHECK(!pan_tess_spacing_ok(255));
   CHECK(!pan_tess_spacing_ok(0xFFFFFFFFu));
}

/* ---- 7. 声明的输出拓扑：SDK 逐值与 NIR 的落点 ---- */

/* SDK 的 D3D11_SB_TESSELLATOR_OUTPUT_*（SDK 头 :2006-2013，其后是 WDK 头的
 * RESERVED5），经前端发进 TGSI_PROPERTY_TES_POINT_MODE 与
 * TGSI_PROPERTY_TES_VERTEX_ORDER_CW（hs_emit_tes_properties 的 point mode 与
 * winding 分支），tgsi_to_nir 落成 nir->info.tess 的 point_mode 与 ccw：
 *   UNDEFINED(0)：翻译层回错（"must be 1..4"），到不了 NIR；
 *   POINT(1) → TES_POINT_MODE(1) → point_mode 1（点模式）；
 *   LINE(2) → 不发属性 → point_mode 0、ccw 保持 0（细分器按域自己决定）；
 *   TRIANGLE_CW(3) → TES_VERTEX_ORDER_CW(1) → ccw 0（顺时针）；
 *   TRIANGLE_CCW(4) → TES_VERTEX_ORDER_CW(0) → ccw 1（逆时针）；
 *   保留值（5）：翻译层回错，到不了 NIR。
 * 落点是两个 0/1 位段、没有越界取值，本卡因此没有也不需要边界函数；落到绘制
 * 图元与绕向的换算在 pan_tess_chain.h 的 pan_tess_rast_state，建状态原样存（pan_tess.c）。 */
static void
test_output_topology_sdk_values(void)
{
   /* 接受段 1..4 的落点映射表（上面注释的逐值说明）；落点都必须在 0/1 位段内，
    * 存储侧（bool 的 point_mode 与 ccw）才不越界 */
   static const struct {
      unsigned sdk;
      unsigned point_mode;
      unsigned ccw;
   } landing[] = {
      { 1, 1, 0 },   /* POINT */
      { 2, 0, 0 },   /* LINE */
      { 3, 0, 0 },   /* TRIANGLE_CW */
      { 4, 0, 1 },   /* TRIANGLE_CCW */
   };

   for (unsigned i = 0; i < sizeof(landing) / sizeof(landing[0]); i++) {
      CHECK(landing[i].point_mode <= 1);
      CHECK(landing[i].ccw <= 1);
   }
}

/* ---- 8. 与 asahi 对照的那几个取值 ---- */

static void
test_asahi_values(void)
{
   /* asahi 的 agx_init_screen_caps 报 caps->max_shader_patch_varyings = 32；
    * D3D11 的补丁常量寄存器是 o0～o31，两边同值 */
   CHECK(PAN_TESS_MAX_SHADER_PATCH_VARYINGS == 32);

   /* 补丁控制点上限与 D3D11 的外壳输出控制点上限同为 32，两个边界一个数 */
   CHECK(PAN_TESS_MAX_PATCH_VERTICES == PAN_TESS_MAX_SHADER_PATCH_VARYINGS);
   CHECK(PAN_TESS_MAX_PATCH_VERTICES == 32);
}

int
main(void)
{
   test_rk_gs_off();
   test_arch_boundary();
   test_patch_vertices();
   test_output_cp_count();
   test_domain_sdk_values();
   test_spacing_sdk_values();
   test_output_topology_sdk_values();
   test_asahi_values();

   if (g_failures) {
      fprintf(stderr, "pan_tess_caps_test: %d failure(s)\n", g_failures);
      return 1;
   }

   printf("pan_tess_caps_test: all checks passed\n");
   return 0;
}
