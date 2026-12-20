/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 细分器参数换算的 PC 单测（meson test，仅 x64 host）。
 *
 * 换算与驱动共用一份：pan_tess_params.h 的 pan_tess_fill_static_params 把外壳与
 * 域的声明落成 poly_tess_params 的静态字段并选出细分内核。本机没有能执行细分的
 * 设备，核这条换算的办法是把换出来的参数交给 CPU 上的同一份参考细分器
 *（gallium 的 auxiliary/tessellator，微软的参考实现），按索引数核对：两份程序
 * 都能直接编进测试目标，Windows 档的 libgallium 只在带 LLVM 时编它们。
 *
 * 两部分的取值都按开发板与 Vulkan 侧的实测：
 * - 索引数取 rk3588gpu-win/docs/vulkan/gs-tess-so/tessellation/testing.md 的参照（开发板实测的
 *   {72,1,0,0,0}、{96,1,0,0,0}、{216,1,0,0,0}）与同一份文档的 CPU 参照；
 * - 枚举取值按 SDK 头逐值输入（含每个未定义与保留值），每条注明落到 NIR 的字段
 *   与取值。
 * 文档：D11-TESS-CHAIN
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pan_tess_params.h"
#include "tessellator/p_tessellator.h"

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

/* 六个字段都合法的原型：三角域、整数划分、四个输出控制点、无补丁常量。各用例
 * 只改自己要测的那一项，其余保持合法，失败原因不会串。 */
static struct pan_tess_declaration
valid_declaration(void)
{
   return (struct pan_tess_declaration){
      .domain = TESS_PRIMITIVE_TRIANGLES,
      .spacing = TESS_SPACING_EQUAL,
      .point_mode = false,
      .ccw = false,
      .output_cp_count = 4,
      .patch_constants = 0,
   };
}

/* 换算一次；成功时把内核与参数写进出参。失败时出参不动，因此先清零再断言没被写。 */
static enum pan_tess_params_status
convert(const struct pan_tess_declaration *decl,
        enum pan_tess_kernel *kernel, struct poly_tess_params *params)
{
   memset(params, 0, sizeof(*params));
   *kernel = (enum pan_tess_kernel)0xFFFF;
   return pan_tess_fill_static_params(decl, params, kernel);
}

/* ---- 1. 与参数结构的布局对齐 ---- */

/* poly_tess_params 是 35 个字，细分器内核按固定偏移读它。这些偏移取自
 * poly/tessellator.h 的结构体，同时与 Vulkan 侧 panvk_cmd_gs_params_test.c 的
 * 断言同值；预编译产物换了参数结构时这里先失败，避免驱动的换算写到内核不读的
 * 位置上。末尾的 flip_v 是保留字，细分器内核与降低后的域着色器都不读它，填法
 * 恒写 0；它只占位以保持结构体的字节布局，见 pan_tess_chain_test.c 的真实输入
 * 一组。 */
_Static_assert(offsetof(struct poly_tess_params, input_patch_size) == 96,
               "input_patch_size slot");
_Static_assert(offsetof(struct poly_tess_params, output_patch_size) == 100,
               "output_patch_size slot");
_Static_assert(offsetof(struct poly_tess_params, tcs_patch_constants) == 104,
               "tcs_patch_constants slot");
_Static_assert(offsetof(struct poly_tess_params, partitioning) == 120,
               "partitioning slot");
_Static_assert(offsetof(struct poly_tess_params, points_mode) == 124,
               "points_mode slot");
_Static_assert(offsetof(struct poly_tess_params, isolines) == 128,
               "isolines slot");
_Static_assert(offsetof(struct poly_tess_params, ccw) == 132, "ccw slot");
_Static_assert(offsetof(struct poly_tess_params, flip_v) == 136, "flip_v slot");

static void
test_layout(void)
{
   CHECK(sizeof(struct poly_tess_params) == 35 * 4);
}

/* ---- 2. 域选内核：SDK 逐值与 NIR 的落点 ---- */

/* SDK 的 D3D11_SB_TESSELLATOR_DOMAIN_*（DirectX-Headers 的
 * D3D12TokenizedProgramFormat.hpp，前端引用的 WDK 头是同名枚举），经前端
 *（hs_emit_tes_properties）发进 TGSI_PROPERTY_TES_PRIM_MODE，tgsi_to_nir 落成
 * nir->info.tess._primitive_mode（外壳与域两个阶段都收这一属性）：
 *   UNDEFINED(0)    → 到不了 NIR：翻译层返回错误（"must be 1..3"）；
 *   ISOLINE(1)      → TESS_PRIMITIVE_ISOLINES(3) → 等值线内核；
 *   TRI(2)          → TESS_PRIMITIVE_TRIANGLES(1) → 三角内核；
 *   QUAD(3)         → TESS_PRIMITIVE_QUADS(2)     → 四边形内核；
 *   保留值（4 起，WDK 头的 RESERVED4）→ 翻译层返回错误，到不了 NIR。
 * NIR 里还有 TESS_PRIMITIVE_UNSPECIFIED(0)：外壳没声明域时为它。
 * 未指定与保留值都没有内核，拒绝在这里做并写取值。 */
static void
test_domain_selects_kernel(void)
{
   struct pan_tess_declaration decl = valid_declaration();
   enum pan_tess_kernel kernel;
   struct poly_tess_params params;

   decl.domain = TESS_PRIMITIVE_TRIANGLES;
   CHECK(convert(&decl, &kernel, &params) == PAN_TESS_PARAMS_OK);
   CHECK(kernel == PAN_TESS_KERNEL_TRI);
   CHECK(params.isolines == 0);

   decl.domain = TESS_PRIMITIVE_QUADS;
   CHECK(convert(&decl, &kernel, &params) == PAN_TESS_PARAMS_OK);
   CHECK(kernel == PAN_TESS_KERNEL_QUAD);
   CHECK(params.isolines == 0);

   decl.domain = TESS_PRIMITIVE_ISOLINES;
   CHECK(convert(&decl, &kernel, &params) == PAN_TESS_PARAMS_OK);
   CHECK(kernel == PAN_TESS_KERNEL_ISOLINE);
   CHECK(params.isolines == 1);

   /* 未指定、保留值与枚举之外的取值：返回原因，两个出参都不改动 */
   static const unsigned bad[] = { 0, 4, 5, 255, 0xFFFFFFFFu };
   for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
      decl = valid_declaration();
      decl.domain = bad[i];
      memset(&params, 0, sizeof(params));
      kernel = (enum pan_tess_kernel)0xFFFF;
      CHECK(pan_tess_fill_static_params(&decl, &params, &kernel) ==
            PAN_TESS_PARAMS_DOMAIN);
      CHECK(pan_tess_params_fail_value(&decl, PAN_TESS_PARAMS_DOMAIN) ==
            bad[i]);
      CHECK(kernel == (enum pan_tess_kernel)0xFFFF);
      CHECK(params.partitioning == 0);
      CHECK(params.output_patch_size == 0);
   }
}

/* ---- 3. 划分：SDK 逐值与 NIR 的落点 ---- */

/* SDK 的 D3D11_SB_TESSELLATOR_PARTITIONING_*，经前端发进 TGSI_PROPERTY_TES_SPACING
 *（enum pipe_tess_spacing），tgsi_to_nir 落成 nir->info.tess.spacing
 *（enum gl_tess_spacing，编号与 pipe 一侧不能按取模互逆）：
 *   INTEGER(1)         → 等值 → TESS_SPACING_EQUAL(1)          → 整数划分；
 *   POW2(2)            → 等值 → TESS_SPACING_EQUAL(1)          → 整数划分；
 *   FRACTIONAL_ODD(3)  → 奇分数 → TESS_SPACING_FRACTIONAL_ODD(2) → 奇分数划分；
 *   FRACTIONAL_EVEN(4) → 偶分数 → TESS_SPACING_FRACTIONAL_EVEN(3) → 偶分数划分；
 *   UNDEFINED(0) 与保留值（5、6）在外壳一路由翻译层返回错误，到不了 NIR。
 * 2 的幂落整数划分：poly 没有这一档，外壳已把因子取到 2 的幂，等值细分的结果与
 * 它相同。NIR 的 UNSPECIFIED(0)（外壳没声明划分时）按 D3D 的缺省取整数划分。 */
static void
test_spacing_maps_partitioning(void)
{
   struct pan_tess_declaration decl;
   enum pan_tess_kernel kernel;
   struct poly_tess_params params;

   static const struct {
      unsigned spacing;
      enum poly_tess_partitioning want;
   } map[] = {
      { TESS_SPACING_UNSPECIFIED, POLY_TESS_PARTITIONING_INTEGER },
      { TESS_SPACING_EQUAL, POLY_TESS_PARTITIONING_INTEGER },
      { TESS_SPACING_FRACTIONAL_ODD, POLY_TESS_PARTITIONING_FRACTIONAL_ODD },
      { TESS_SPACING_FRACTIONAL_EVEN, POLY_TESS_PARTITIONING_FRACTIONAL_EVEN },
   };

   for (unsigned i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
      decl = valid_declaration();
      decl.spacing = map[i].spacing;
      CHECK(convert(&decl, &kernel, &params) == PAN_TESS_PARAMS_OK);
      CHECK(params.partitioning == map[i].want);
   }

   /* 枚举之外的取值：建状态已拒 4 以上，直接给 NIR 的越界值在这里拒绝 */
   static const unsigned bad[] = { 4, 5, 6, 255, 0xFFFFFFFFu };
   for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
      decl = valid_declaration();
      decl.spacing = bad[i];
      CHECK(convert(&decl, &kernel, &params) == PAN_TESS_PARAMS_SPACING);
      CHECK(pan_tess_params_fail_value(&decl, PAN_TESS_PARAMS_SPACING) ==
            bad[i]);
   }
}

/* ---- 4. 输出拓扑：点模式、等值线与绕向 ---- */

/* SDK 的 D3D11_SB_TESSELLATOR_OUTPUT_*，经前端发进 TGSI_PROPERTY_TES_POINT_MODE
 * 与 TGSI_PROPERTY_TES_VERTEX_ORDER_CW，tgsi_to_nir 落成 nir->info.tess 的
 * point_mode 与 ccw：
 *   UNDEFINED(0)    → 翻译层返回错误；
 *   POINT(1)        → point_mode 1；
 *   LINE(2)         → 不发属性，point_mode 0、ccw 0（细分器按域自己决定）；
 *   TRIANGLE_CW(3)  → ccw 0；
 *   TRIANGLE_CCW(4) → ccw 1；
 *   保留值（5）     → 翻译层返回错误。
 * poly 的 ccw 是"送给几何着色器时三角形应为逆时针"：细分器固定产出顺时针三角形，
 * 由域着色器按这一位交换顶点。点与等值线没有面朝向，这一位置 1 会改掉点与线段的
 * 次序，因此只在三角图元上落位。与光栅化绕向的组合由域着色器绘制那一侧定。 */
static void
test_output_topology(void)
{
   static const struct {
      bool point_mode;
      bool ccw;
   } topologies[] = {
      { true, false },   /* POINT */
      { false, false },  /* LINE 与 TRIANGLE_CW */
      { false, true },   /* TRIANGLE_CCW */
   };

   static const unsigned domains[] = {
      TESS_PRIMITIVE_TRIANGLES,
      TESS_PRIMITIVE_QUADS,
      TESS_PRIMITIVE_ISOLINES,
   };

   for (unsigned d = 0; d < sizeof(domains) / sizeof(domains[0]); d++) {
      for (unsigned t = 0; t < sizeof(topologies) / sizeof(topologies[0]);
           t++) {
         struct pan_tess_declaration decl = valid_declaration();
         enum pan_tess_kernel kernel;
         struct poly_tess_params params;

         decl.domain = domains[d];
         decl.point_mode = topologies[t].point_mode;
         decl.ccw = topologies[t].ccw;

         CHECK(convert(&decl, &kernel, &params) == PAN_TESS_PARAMS_OK);
         CHECK(params.points_mode == (decl.point_mode ? 1u : 0u));
         CHECK(params.isolines ==
               (decl.domain == TESS_PRIMITIVE_ISOLINES ? 1u : 0u));

         const bool winding_applies =
            decl.ccw && !decl.point_mode &&
            decl.domain != TESS_PRIMITIVE_ISOLINES;
         CHECK(params.ccw == (winding_applies ? 1u : 0u));
      }
   }

   /* 绕向取外壳声明的输出拓扑，接不接几何着色器同值（pan_tess_params.h 的注释）：
    * 声明 TRIANGLE_CW(3) 的 ccw 为 0、TRIANGLE_CCW(4) 的为 1，两种都由 poly 的域
    * 变体按这一位换后两个索引，几何着色器按行号取到的次序因此与声明一致。改前的
    * 写法在接了几何着色器时一律取 1，声明顺时针的那一组于是把后两个顶点换了过来
    *（开发板 tess_gs 的透传记录次序相反）。 */
   static const bool declared_ccw[] = { false, true };

   for (unsigned i = 0; i < sizeof(declared_ccw) / sizeof(declared_ccw[0]); i++) {
      struct pan_tess_declaration decl = valid_declaration();
      enum pan_tess_kernel kernel;
      struct poly_tess_params params;

      decl.domain = TESS_PRIMITIVE_TRIANGLES;
      decl.ccw = declared_ccw[i];
      CHECK(convert(&decl, &kernel, &params) == PAN_TESS_PARAMS_OK);
      CHECK(params.ccw == (declared_ccw[i] ? 1u : 0u));
   }

   /* 点与等值线域没有面朝向：接了几何着色器也不换顶点（poly 按这一位换索引的次序，
    * 在点与线段上换会改掉它们的次序） */
   struct pan_tess_declaration decl = valid_declaration();
   enum pan_tess_kernel kernel;
   struct poly_tess_params params;

   decl.point_mode = true;
   decl.ccw = false;
   CHECK(convert(&decl, &kernel, &params) == PAN_TESS_PARAMS_OK);
   CHECK(params.ccw == 0);

   decl = valid_declaration();
   decl.domain = TESS_PRIMITIVE_ISOLINES;
   decl.ccw = false;
   CHECK(convert(&decl, &kernel, &params) == PAN_TESS_PARAMS_OK);
   CHECK(params.ccw == 0);
}

/* ---- 5. 输出控制点数与补丁常量数 ---- */

/* 输出控制点数决定外壳计算程序的工作组宽度与输出缓冲的步长：1～32 是 D3D11 的
 * 合法段（D3D11_HS_MAX_OUTPUT_CONTROL_POINT_COUNT），0 与 33 以上没有可用的取值，
 * 不夹到邻近的合法值。补丁常量槽数是外壳输出的补丁级 varying 数，上界与屏能力
 * max_shader_patch_varyings（32）同一个数。 */
static void
test_counts(void)
{
   struct pan_tess_declaration decl;
   enum pan_tess_kernel kernel;
   struct poly_tess_params params;

   /* 0 合法：D3D11 功能规范第 22.3.19 节 dcl_output_control_point_count {0..32}，外壳
    * 可以不输出控制点 */
   for (unsigned n = 0; n <= PAN_TESS_MAX_PATCH_VERTICES; n++) {
      decl = valid_declaration();
      decl.output_cp_count = n;
      CHECK(convert(&decl, &kernel, &params) == PAN_TESS_PARAMS_OK);
      CHECK(params.output_patch_size == n);
   }

   static const unsigned bad_cp[] = { 33, 64, 255, 0xFFFFFFFFu };
   for (unsigned i = 0; i < sizeof(bad_cp) / sizeof(bad_cp[0]); i++) {
      decl = valid_declaration();
      decl.output_cp_count = bad_cp[i];
      CHECK(convert(&decl, &kernel, &params) ==
            PAN_TESS_PARAMS_OUTPUT_CP_COUNT);
      CHECK(pan_tess_params_fail_value(
               &decl, PAN_TESS_PARAMS_OUTPUT_CP_COUNT) == bad_cp[i]);
   }

   for (unsigned n = 0; n <= PAN_TESS_MAX_SHADER_PATCH_VARYINGS; n++) {
      decl = valid_declaration();
      decl.patch_constants = n;
      CHECK(convert(&decl, &kernel, &params) == PAN_TESS_PARAMS_OK);
      CHECK(params.tcs_patch_constants == n);
   }

   static const unsigned bad_pc[] = { 33, 64, 255, 0xFFFFFFFFu };
   for (unsigned i = 0; i < sizeof(bad_pc) / sizeof(bad_pc[0]); i++) {
      decl = valid_declaration();
      decl.patch_constants = bad_pc[i];
      CHECK(convert(&decl, &kernel, &params) ==
            PAN_TESS_PARAMS_PATCH_CONSTANTS);
      CHECK(pan_tess_params_fail_value(&decl,
                                       PAN_TESS_PARAMS_PATCH_CONSTANTS) ==
            bad_pc[i]);
   }
}

/* ---- 6. CPU 参照：换算后的参数得出的索引数 ---- */

/* 参照是 gallium 的微软参考细分器（auxiliary/tessellator）。它按域选入口、按间隔
 * 方式钳位因子、按点模式决定产出点还是三角形，与本驱动在 GPU 上运行的那份内核是
 * 同一个算法。下面把换算结果逐项映射成它的入参：内核→图元、划分→间隔方式、
 * ccw→顶点次序、points_mode→点模式。 */
struct cpu_tess {
   uint32_t indices;
   uint32_t points;
};

static void
cpu_tessellate(const struct poly_tess_params *params,
               enum pan_tess_kernel kernel, const float outer[4],
               const float inner[2], struct cpu_tess *out)
{
   enum mesa_prim prim;
   switch (kernel) {
   case PAN_TESS_KERNEL_TRI:
      prim = MESA_PRIM_TRIANGLES;
      break;
   case PAN_TESS_KERNEL_QUAD:
      prim = MESA_PRIM_QUADS;
      break;
   default:
      prim = MESA_PRIM_LINES;
      break;
   }

   enum pipe_tess_spacing spacing;
   switch (params->partitioning) {
   case POLY_TESS_PARTITIONING_INTEGER:
      spacing = PIPE_TESS_SPACING_EQUAL;
      break;
   case POLY_TESS_PARTITIONING_FRACTIONAL_ODD:
      spacing = PIPE_TESS_SPACING_FRACTIONAL_ODD;
      break;
   default:
      spacing = PIPE_TESS_SPACING_FRACTIONAL_EVEN;
      break;
   }

   struct pipe_tessellation_factors factors = { 0 };
   for (unsigned i = 0; i < 4; i++)
      factors.outer_tf[i] = outer[i];
   for (unsigned i = 0; i < 2; i++)
      factors.inner_tf[i] = inner[i];

   /* 参照的末一参是"顶点次序顺时针"，与 poly 的 ccw 相反 */
   struct pipe_tessellator *ts = p_tess_init(prim, spacing, !params->ccw,
                                            params->points_mode != 0);
   struct pipe_tessellator_data data = { 0 };
   p_tessellate(ts, &factors, &data);

   out->indices = data.num_indices;
   out->points = data.num_domain_points;

   p_tess_destroy(ts);
}

struct real_case {
   const char *name;
   unsigned domain;
   unsigned spacing;
   bool point_mode;
   bool ccw;
   float outer[4];
   float inner[2];
   uint32_t want_indices;
   /* 参照产出的域点数；0 表示这一条不核点数（只有文档有取值的才核） */
   uint32_t want_points;
};

/* 真实输入。前四条的索引数是开发板实测的输出绘制参数
 *（rk3588gpu-win/docs/vulkan/gs-tess-so/tessellation/testing.md 的"细分器输出快照的参照"与
 * "四边形域的参照"两节）：三角形域级别 4 是 72、四边形域级别 4 是 96、四边形域
 * 级别 5.4（点光栅化那一笔）是 216；同文档的设计一节记的 CPU 参照里，三角形域
 * 级别 5.4 是 162。四边形域级别 4 的点输出拓扑是探针在 WARP 上实测的每条记录数
 * 25；等值线域级别 4 是 Vulkan 侧参照的 16 条线段、32 个顶点。
 * 域点数只在文档有取值时核：三角域级别 4 是 19（快照里的外环 12 个加内环与中心
 * 7 个），四边形是 25 与 49，点输出拓扑是 25，等值线是 20（4 条线各 5 个点）。
 * 两个分数划分的索引数由参照的每边段数推得：级别 5.4 下偶分数是 6 段、奇分数是
 * 7 段，四边形域每边 n 段的索引数是 2·n²·3。 */
static void
test_cpu_reference(void)
{
   static const struct real_case cases[] = {
      /* 开发板实测 {72, 1, 0, 0, 0}：三角域、整数划分、级别 4 */
      { "tri integer 4", TESS_PRIMITIVE_TRIANGLES, TESS_SPACING_EQUAL, false,
        false, { 4, 4, 4, 0 }, { 4, 0 }, 72, 19 },
      /* 开发板实测 {96, 1, 0, 0, 0}：四边形域、整数划分、级别 4 */
      { "quad integer 4", TESS_PRIMITIVE_QUADS, TESS_SPACING_EQUAL, false,
        false, { 4, 4, 4, 4 }, { 4, 4 }, 96, 25 },
      /* 开发板实测 {216, 1, 0, 0, 0}：四边形域、整数划分、级别 5.4（取整到 6 段） */
      { "quad integer 5.4", TESS_PRIMITIVE_QUADS, TESS_SPACING_EQUAL, false,
        false, { 5.4f, 5.4f, 5.4f, 5.4f }, { 5.4f, 5.4f }, 216, 49 },
      /* CPU 参照：三角域、整数划分、级别 5.4（取整到 6 段） */
      { "tri integer 5.4", TESS_PRIMITIVE_TRIANGLES, TESS_SPACING_EQUAL, false,
        false, { 5.4f, 5.4f, 5.4f, 0 }, { 5.4f, 0 }, 162, 0 },
      /* 探针在 WARP 上实测的每条记录数 25：四边形域、点输出拓扑、级别 4 */
      { "quad point 4", TESS_PRIMITIVE_QUADS, TESS_SPACING_EQUAL, true, false,
        { 4, 4, 4, 4 }, { 4, 4 }, 25, 25 },
      /* Vulkan 侧参照的 16 条线段、32 个顶点：等值线域、级别 4 */
      { "isoline 4", TESS_PRIMITIVE_ISOLINES, TESS_SPACING_EQUAL, false, false,
        { 4, 4, 0, 0 }, { 0, 0 }, 32, 20 },
      /* 四边形域、级别 5.4、偶分数（6 段） */
      { "quad frac even 5.4", TESS_PRIMITIVE_QUADS,
        TESS_SPACING_FRACTIONAL_EVEN, false, false,
        { 5.4f, 5.4f, 5.4f, 5.4f }, { 5.4f, 5.4f }, 216, 49 },
      /* 四边形域、级别 5.4、奇分数（7 段） */
      { "quad frac odd 5.4", TESS_PRIMITIVE_QUADS,
        TESS_SPACING_FRACTIONAL_ODD, false, false,
        { 5.4f, 5.4f, 5.4f, 5.4f }, { 5.4f, 5.4f }, 294, 64 },
      /* 三角图元逆时针绕向不影响索引数，只影响域着色器交换顶点 */
      { "quad integer 4 ccw", TESS_PRIMITIVE_QUADS, TESS_SPACING_EQUAL, false,
        true, { 4, 4, 4, 4 }, { 4, 4 }, 96, 25 },
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const struct real_case *c = &cases[i];
      struct pan_tess_declaration decl = valid_declaration();
      enum pan_tess_kernel kernel;
      struct poly_tess_params params;
      struct cpu_tess cpu;

      decl.domain = c->domain;
      decl.spacing = c->spacing;
      decl.point_mode = c->point_mode;
      decl.ccw = c->ccw;

      if (pan_tess_fill_static_params(&decl, &params, &kernel) !=
          PAN_TESS_PARAMS_OK) {
         fprintf(stderr, "FAIL %s: conversion rejected\n", c->name);
         ++g_failures;
         continue;
      }

      cpu_tessellate(&params, kernel, c->outer, c->inner, &cpu);

      if (cpu.indices != c->want_indices) {
         fprintf(stderr, "FAIL %s: %u indices, want %u\n", c->name,
                 cpu.indices, c->want_indices);
         ++g_failures;
      }
      if (c->want_points != 0 && cpu.points != c->want_points) {
         fprintf(stderr, "FAIL %s: %u points, want %u\n", c->name, cpu.points,
                 c->want_points);
         ++g_failures;
      }
   }
}

/* ---- 7. 原因字符串与失败取值 ---- */

static void
test_status_strings(void)
{
   static const enum pan_tess_params_status statuses[] = {
      PAN_TESS_PARAMS_OK,
      PAN_TESS_PARAMS_DOMAIN,
      PAN_TESS_PARAMS_SPACING,
      PAN_TESS_PARAMS_OUTPUT_CP_COUNT,
      PAN_TESS_PARAMS_PATCH_CONSTANTS,
   };

   for (unsigned i = 0; i < sizeof(statuses) / sizeof(statuses[0]); i++)
      CHECK(pan_tess_params_status_str(statuses[i]) != NULL);

   CHECK(strcmp(pan_tess_params_status_str((enum pan_tess_params_status)99),
                "unknown reason") == 0);

   /* 成功与未知状态没有对应的失败字段，取值返回 0 */
   struct pan_tess_declaration decl = valid_declaration();
   CHECK(pan_tess_params_fail_value(&decl, PAN_TESS_PARAMS_OK) == 0);
   CHECK(pan_tess_params_fail_value(&decl, (enum pan_tess_params_status)99) ==
         0);
}

/* ---- 与 PanVK 共用的纯函数（src/panfrost/lib/pan_tess_draw.h） ---- */

/* 两个驱动只在两个 API 给的取值上不同：划分未指定时的缺省（gallium 取整数、Vulkan
 * 照 hk 取偶分数）与域原点（只有 Vulkan 的 LOWER_LEFT 为真）。同一份声明在两侧的
 * 取值都核一遍；划分取 enum gl_tess_spacing 的四个值与一个越界值（SDK 头的
 * D3D11_SB_TESSELLATOR_PARTITIONING_UNDEFINED 由前端拒绝，落不到这里）。 */
static void
test_shared_helpers(void)
{
   CHECK(pan_tess_partitioning(TESS_SPACING_UNSPECIFIED,
                               POLY_TESS_PARTITIONING_INTEGER) ==
         POLY_TESS_PARTITIONING_INTEGER);
   CHECK(pan_tess_partitioning(TESS_SPACING_UNSPECIFIED,
                               POLY_TESS_PARTITIONING_FRACTIONAL_EVEN) ==
         POLY_TESS_PARTITIONING_FRACTIONAL_EVEN);
   CHECK(pan_tess_partitioning(TESS_SPACING_EQUAL,
                               POLY_TESS_PARTITIONING_FRACTIONAL_EVEN) ==
         POLY_TESS_PARTITIONING_INTEGER);
   CHECK(pan_tess_partitioning(TESS_SPACING_FRACTIONAL_ODD,
                               POLY_TESS_PARTITIONING_INTEGER) ==
         POLY_TESS_PARTITIONING_FRACTIONAL_ODD);
   CHECK(pan_tess_partitioning(TESS_SPACING_FRACTIONAL_EVEN,
                               POLY_TESS_PARTITIONING_INTEGER) ==
         POLY_TESS_PARTITIONING_FRACTIONAL_EVEN);
   CHECK(pan_tess_partitioning((enum gl_tess_spacing)4,
                               POLY_TESS_PARTITIONING_INTEGER) ==
         POLY_TESS_PARTITIONING_INTEGER);

   /* 绕向：声明的逆时针与域原点异或；点模式与等值线域不换 */
   CHECK(!pan_tess_winding_swap(TESS_PRIMITIVE_TRIANGLES, false, false, false));
   CHECK(pan_tess_winding_swap(TESS_PRIMITIVE_TRIANGLES, false, true, false));
   CHECK(pan_tess_winding_swap(TESS_PRIMITIVE_QUADS, false, false, true));
   CHECK(!pan_tess_winding_swap(TESS_PRIMITIVE_QUADS, false, true, true));
   CHECK(!pan_tess_winding_swap(TESS_PRIMITIVE_TRIANGLES, true, true, false));
   CHECK(!pan_tess_winding_swap(TESS_PRIMITIVE_ISOLINES, false, true, false));

   /* 尺寸：开发板探针 tess_cp 的形态（4 控制点补丁、外壳 4 个输出控制点，步长按
    * poly_tcs_out_stride 取 (6 + 4 × 1) 个字，设想的 2 个补丁 × 3 个实例）；0 个补丁
    * 不是失败；补丁数超过 32 位报 PATCHES */
   struct pan_tess_sizes sizes;

   CHECK(pan_tess_draw_sizes(&sizes, 8, 3, 4, 10) == PAN_TESS_SIZE_OK);
   CHECK(sizes.patches_per_instance == 2 && sizes.nr_patches == 6);
   CHECK(sizes.tcs_buffer_size == 6 * 10 * 4);
   CHECK(sizes.coord_allocs_size == 24 && sizes.counts_size == 24);
   CHECK(sizes.out_draws_size == 20);
   CHECK(sizes.total_size == 240 + 24 + 24 + 20);

   CHECK(pan_tess_draw_sizes(&sizes, 3, 1, 4, 10) == PAN_TESS_SIZE_OK);
   CHECK(sizes.nr_patches == 0);

   CHECK(pan_tess_draw_sizes(&sizes, 0xFFFFFFFFu, 2, 1, 6) ==
         PAN_TESS_SIZE_PATCHES);
   CHECK(sizes.fail_value == UINT64_C(8589934590));
}

int
main(void)
{
   test_shared_helpers();
   test_layout();
   test_domain_selects_kernel();
   test_spacing_maps_partitioning();
   test_output_topology();
   test_counts();
   test_cpu_reference();
   test_status_strings();

   if (g_failures) {
      fprintf(stderr, "pan_tess_params_test: %d check(s) failed\n", g_failures);
      return 1;
   }

   printf("pan_tess_params_test: all checks passed\n");
   return 0;
}
