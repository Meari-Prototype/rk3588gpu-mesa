/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 细分链顶点与外壳两段参数填法的 PC 单测（meson test，仅 x64 host）。
 *
 * 填法与驱动共用一份：pan_tess_chain.h 的四个静态函数把每笔绘制的计划
 *（pan_tess_plan.h）与两个阶段的声明（pan_tess_params.h）落成 poly 的
 * poly_vertex_params 与 poly_tess_params，并给出 rast 段的绘制图元、面朝向位与
 * 点大小。本机没有能执行细分的设备，单测是本机唯一能核这两份参数的途径；细分器
 * 内核按固定偏移读整份 poly_tess_params，字段错一个就是开发板读错缓冲。
 *
 * 输出拓扑与绕向的换算（pan_tess_rast_state）按 D3D 的规则逐组合核：四种输出
 * 拓扑 × 剔除正面与背面 × FrontCounterClockwise 两值，由送出去的面朝向位推出的
 * 硬件结果与"声明的输出拓扑决定哪一面是正面"逐项相同；八种组合里四种画，与探针
 * tess_winding 在 WARP 上的八区域（各自满色或全黑、两边逐位一致）同形。
 *
 * 真实输入取开发板实测的细分器输出绘制参数（rk3588gpu-win/docs/vulkan/gs-tess-so/
 * tessellation/testing.md 的"细分器输出快照的参照"与"四边形域的参照"两节）：
 * 三角域级别 4 是 {72,1,0,0,0}、四边形域级别 4 是 {96,1,0,0,0}、四边形域级别
 * 5.4 的点模式那一笔是 {216,1,0,0,0}。五个字的第二个字是实例数，与计划的实例
 * 维一致；输出步长按 poly 的布局取（六个因子的 float 加每个输出控制点一个
 * 位置 vec4），与 pan_tess_plan_test.c 同一组字节数。声明取探针实测的域、划分
 * 与输出拓扑（三角 / 四边形域、整数划分、点输出拓扑，WARP 上逐组比对过的那几笔）。
 *
 * 带索引的补丁绘制由 GPU 取索引：软件顶点参数的三件套（索引缓冲在起始索引处的
 * 地址、索引宽度、可用项数）由 pan_tess_chain_fill_vertex_params 填，驱动与单测
 * 共用一份。这组的真实输入取探针 tess_idx 的负载：4 控制点补丁、起始索引 4、基准
 * 顶点 -2，索引缓冲的内容是 {0..7}（16 位与 32 位各一次），即 8 个索引、从第 4 个起
 * 可用 4 个。基准顶点由软件变体在 GPU 上加（load_first_vertex），不进参数。
 *
 * 越界按单测要求逐值输入：域与划分的未指定（0）与保留值（4 以上）、输出控制
 * 点数 0 与 33、补丁常量数超过 32、点模式与等值线下的绕向。每条用例注明期望值
 * 的来历。
 * 文档：D11-TESS-CHAIN
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pan_tess_chain.h"

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

/* 只写 gl_Position 的掩码：软件顶点输出缓冲每个顶点一个 vec4，外壳的逐顶点
 * 输出掩码同值（外壳只透传位置）。 */
#define POS_ONLY (UINT64_C(1) << VARYING_SLOT_POS)

/* 合法的原型：三角域、等值划分（整数）、3 个输出控制点、输出步长 72 字节、
 * 只写位置。各用例只改自己那一项。 */
static struct pan_tess_declaration
valid_decl(void)
{
   return (struct pan_tess_declaration){
      .domain = TESS_PRIMITIVE_TRIANGLES,
      .spacing = TESS_SPACING_EQUAL,
      .point_mode = false,
      .ccw = false,
      .output_cp_count = 3,
      .patch_constants = 0,
   };
}

static struct pan_tess_draw_info
valid_info(void)
{
   return (struct pan_tess_draw_info){
      .vertex_count = 3,
      .instance_count = 1,
      .input_cp_count = 3,
      .output_cp_count = 3,
      .output_stride = 72,
      .vertex_outputs = POS_ONLY,
   };
}

/* 按计划分配后的地址（合成的基址，核四块依次排布与 heap 两件的填写）。 */
static struct pan_tess_chain
chain_for(const struct pan_tess_draw_plan *plan)
{
   const uint64_t base = UINT64_C(0x10000000);

   return (struct pan_tess_chain){
      .vertex_output = UINT64_C(0x08000000),
      .tcs_buffer = base,
      .coord_allocs = base + plan->tcs_output_bytes,
      .counts = base + plan->tcs_output_bytes + plan->coord_alloc_bytes,
      .out_draws = base + plan->tcs_output_bytes + plan->coord_alloc_bytes +
                   plan->count_bytes,
      .heap_desc = UINT64_C(0x20000000),
      .heap_base = UINT64_C(0x30000000),
   };
}

/* 填一份参数。输入的每补丁控制点数、输出步长取计划的那份绘制（真实用例里
 * 两者与声明的输出控制点数配套：只写 gl_Position 时步长是 (6 + 控制点数) × 4
 * 再加补丁常量的 16 字节每个，3 个控制点是 72 字节、4 个是 88）。内核先写成
 * 越界哨兵，失败时它必须保持不动。 */
static enum pan_tess_params_status
fill(struct poly_tess_params *tp, enum pan_tess_kernel *kernel,
     const struct pan_tess_declaration *decl,
     const struct pan_tess_draw_plan *plan, const struct pan_tess_chain *chain,
     const struct pan_tess_draw_info *in)
{
   *kernel = (enum pan_tess_kernel)99;
   return pan_tess_chain_fill_params(tp, kernel, decl, plan, chain,
                                     in->input_cp_count, in->output_stride,
                                     POS_ONLY);
}

/* ---- 1. 真实输入：开发板实测的三笔 ---- */

static void
test_real_draws(void)
{
   /* 开发板实测的输出绘制参数：索引数、实例数、首个索引、顶点偏移、首个实例 */
   static const uint32_t out_tri4[5] = { 72, 1, 0, 0, 0 };
   static const uint32_t out_quad4[5] = { 96, 1, 0, 0, 0 };
   static const uint32_t out_quad_point4[5] = { 216, 1, 0, 0, 0 };

   static const struct {
      const char *name;
      struct pan_tess_declaration decl;
      struct pan_tess_draw_info in;
      const uint32_t *measured_out_draw;
      enum pan_tess_kernel want_kernel;
      enum poly_tess_partitioning want_partitioning;
      unsigned want_tcs_stride_el;
      bool want_points_mode;
   } cases[] = {
      /* 开发板实测 {72,1,0,0,0}：三角域、整数划分、级别 4，3 个控制点 */
      { "tri integer 4",
        { TESS_PRIMITIVE_TRIANGLES, TESS_SPACING_EQUAL, false, false, 3, 0 },
        { 3, 1, 3, 3, 72, POS_ONLY }, out_tri4,
        PAN_TESS_KERNEL_TRI, POLY_TESS_PARTITIONING_INTEGER, 72 / 4, false },
      /* 开发板实测 {96,1,0,0,0}：四边形域、整数划分、级别 4，4 个控制点 */
      { "quad integer 4",
        { TESS_PRIMITIVE_QUADS, TESS_SPACING_EQUAL, false, false, 4, 0 },
        { 4, 1, 4, 4, 88, POS_ONLY }, out_quad4,
        PAN_TESS_KERNEL_QUAD, POLY_TESS_PARTITIONING_INTEGER, 88 / 4, false },
      /* 开发板实测 {216,1,0,0,0}：四边形域、级别 5.4（奇分数划分）、点输出
       * 拓扑。点模式下绕向不适用：声明里带 ccw 也落 0 */
      { "quad point 5.4",
        { TESS_PRIMITIVE_QUADS, TESS_SPACING_FRACTIONAL_ODD, true, true, 4, 0 },
        { 4, 1, 4, 4, 88, POS_ONLY }, out_quad_point4,
        PAN_TESS_KERNEL_QUAD, POLY_TESS_PARTITIONING_FRACTIONAL_ODD, 88 / 4,
        true },
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      struct pan_tess_draw_plan plan;
      CHECK(pan_tess_plan_draw(&plan, &cases[i].in) == PAN_TESS_PLAN_OK);

      struct pan_tess_chain chain = chain_for(&plan);
      struct poly_tess_params tp;
      enum pan_tess_kernel kernel;

      /* 先把整份写成全 1：填法必须整份清零，本驱动不填的字段（包括结构末尾
       * 的 flip_v）才会是 0，而不是栈上的残留 */
      memset(&tp, 0xFF, sizeof(tp));

      CHECK(fill(&tp, &kernel, &cases[i].decl, &plan, &chain,
                 &cases[i].in) == PAN_TESS_PARAMS_OK);
      CHECK(kernel == cases[i].want_kernel);

      /* 实测的输出绘制参数与计划的实例维一致（第二个字是实例数） */
      CHECK(plan.hull_grid[1] == cases[i].measured_out_draw[1]);
      CHECK(plan.vs_grid[1] == cases[i].measured_out_draw[1]);

      /* 静态字段：内核、划分与输出拓扑 */
      CHECK(tp.partitioning == cases[i].want_partitioning);
      CHECK(tp.points_mode == (cases[i].want_points_mode ? 1u : 0u));
      CHECK(tp.isolines == 0);
      CHECK(tp.ccw == 0);
      CHECK(tp.output_patch_size == cases[i].decl.output_cp_count);
      CHECK(tp.tcs_patch_constants == 0);

      /* 每笔绘制才定的字段 */
      CHECK(tp.input_patch_size == cases[i].in.input_cp_count);
      CHECK(tp.patches_per_instance == plan.patches_per_instance);
      CHECK(tp.nr_patches == plan.patch_count);
      CHECK(tp.tcs_stride_el == cases[i].want_tcs_stride_el);
      CHECK(tp.tcs_per_vertex_outputs == POS_ONLY);

      /* 地址：heap 两件原样，四块按计划依次排布 */
      CHECK(tp.heap == chain.heap_desc);
      CHECK(tp.patch_coord_buffer == chain.heap_base);
      CHECK(tp.tcs_buffer == chain.tcs_buffer);
      CHECK(tp.coord_allocs == chain.coord_allocs);
      CHECK(tp.counts == chain.counts);
      CHECK(tp.out_draws == chain.out_draws);
      CHECK(chain.coord_allocs == chain.tcs_buffer + plan.tcs_output_bytes);
      CHECK(chain.counts == chain.coord_allocs + plan.coord_alloc_bytes);
      CHECK(chain.out_draws == chain.counts + plan.count_bytes);

      /* 本驱动不填的两类：索引缓冲由前缀和写、D3D 没有缺省因子。统计地址跟着
       * 链走：没有查询时链里为 0（内核据此不累加），查询进行中才有地址，见
       * pan_tess_stats_test.c 与下面的 test_statistic_address */
      CHECK(tp.index_buffer == 0);
      CHECK(tp.statistic == chain.statistic);
      for (unsigned l = 0; l < 4; l++)
         CHECK(tp.tess_level_outer_default[l] == 0.0f);
      for (unsigned l = 0; l < 2; l++)
         CHECK(tp.tess_level_inner_default[l] == 0.0f);

      /* 域点的 v 轴不翻：flip_v 是保留字，细分器内核与降低后的域着色器都不读
       * 它。域原点只改绕向的解释（落进 ccw），不改域坐标，所以这里恒写 0 */
      CHECK(tp.flip_v == 0);
   }
}

/* 统计地址：查询进行中时 poly_tess_params::statistic 取链里那一格（细分器按
 * 原子加累加域点数），没有查询时保持 0。C 的两个计数地址不进 poly_tess_params
 * （它们是前缀和内核的参数，派发时另传）。 */
static void
test_statistic_address(void)
{
   struct pan_tess_draw_info in = valid_info();
   struct pan_tess_draw_plan plan;
   CHECK(pan_tess_plan_draw(&plan, &in) == PAN_TESS_PLAN_OK);

   struct pan_tess_chain chain = chain_for(&plan);
   struct pan_tess_declaration decl = valid_decl();
   struct poly_tess_params tp;
   enum pan_tess_kernel kernel;

   /* 没有查询：链里清零，参数里也是 0 */
   CHECK(chain.statistic == 0);
   CHECK(fill(&tp, &kernel, &decl, &plan, &chain, &in) == PAN_TESS_PARAMS_OK);
   CHECK(tp.statistic == 0);

   /* 查询进行中：上下文计数缓冲里域点那一格 */
   chain.statistic = UINT64_C(0x40000010);
   chain.c_primitives = UINT64_C(0x40000004);
   chain.c_invocations = UINT64_C(0x40000008);
   chain.increment_stats = 1;
   CHECK(fill(&tp, &kernel, &decl, &plan, &chain, &in) == PAN_TESS_PARAMS_OK);
   CHECK(tp.statistic == UINT64_C(0x40000010));

   /* 没有查询时链里为 0，C 的两个地址也不填：前缀和的累加开关为 0 */
   chain.statistic = 0;
   chain.c_primitives = 0;
   chain.c_invocations = 0;
   chain.increment_stats = 0;
   CHECK(fill(&tp, &kernel, &decl, &plan, &chain, &in) == PAN_TESS_PARAMS_OK);
   CHECK(tp.statistic == 0);
}

/* ---- 2. 划分：四种间隔与未指定、保留值 ---- */

static void
test_partitioning(void)
{
   static const struct {
      unsigned spacing;
      enum poly_tess_partitioning want;
   } cases[] = {
      /* 等值与未指定都落整数（未指定按 D3D 的缺省取整数划分）；2 的幂划分
       * 由外壳把因子取到 2 的幂，同为等值 */
      { TESS_SPACING_EQUAL, POLY_TESS_PARTITIONING_INTEGER },
      { TESS_SPACING_UNSPECIFIED, POLY_TESS_PARTITIONING_INTEGER },
      { TESS_SPACING_FRACTIONAL_ODD, POLY_TESS_PARTITIONING_FRACTIONAL_ODD },
      { TESS_SPACING_FRACTIONAL_EVEN, POLY_TESS_PARTITIONING_FRACTIONAL_EVEN },
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      struct pan_tess_draw_plan plan;
      struct pan_tess_draw_info in = valid_info();
      CHECK(pan_tess_plan_draw(&plan, &in) == PAN_TESS_PLAN_OK);

      struct pan_tess_declaration decl = valid_decl();
      decl.spacing = cases[i].spacing;

      struct pan_tess_chain chain = chain_for(&plan);
      struct poly_tess_params tp;
      enum pan_tess_kernel kernel;

      CHECK(fill(&tp, &kernel, &decl, &plan, &chain, &in) ==
            PAN_TESS_PARAMS_OK);
      CHECK(kernel == PAN_TESS_KERNEL_TRI);
      CHECK(tp.partitioning == cases[i].want);
   }

   /* 保留值：没有对应的间隔方式，拒绝并写取值 */
   struct pan_tess_draw_plan plan;
   struct pan_tess_draw_info in = valid_info();
   CHECK(pan_tess_plan_draw(&plan, &in) == PAN_TESS_PLAN_OK);
   struct pan_tess_chain chain = chain_for(&plan);

   for (unsigned spacing = 4; spacing <= 5; spacing++) {
      struct pan_tess_declaration decl = valid_decl();
      decl.spacing = spacing;

      struct poly_tess_params tp;
      enum pan_tess_kernel kernel;
      CHECK(fill(&tp, &kernel, &decl, &plan, &chain, &in) ==
            PAN_TESS_PARAMS_SPACING);
      CHECK(pan_tess_params_fail_value(&decl, PAN_TESS_PARAMS_SPACING) ==
            spacing);
   }
}

/* ---- 3. 域与内核：三种域、未指定与保留值 ---- */

static void
test_kernel_selection(void)
{
   struct pan_tess_draw_plan plan;
   struct pan_tess_draw_info in = valid_info();
   CHECK(pan_tess_plan_draw(&plan, &in) == PAN_TESS_PLAN_OK);
   struct pan_tess_chain chain = chain_for(&plan);

   /* 三角与四边形域 */
   struct pan_tess_declaration decl = valid_decl();
   struct poly_tess_params tp;
   enum pan_tess_kernel kernel;
   CHECK(fill(&tp, &kernel, &decl, &plan, &chain, &in) == PAN_TESS_PARAMS_OK);
   CHECK(kernel == PAN_TESS_KERNEL_TRI);
   CHECK(tp.isolines == 0);

   decl.domain = TESS_PRIMITIVE_QUADS;
   CHECK(fill(&tp, &kernel, &decl, &plan, &chain, &in) == PAN_TESS_PARAMS_OK);
   CHECK(kernel == PAN_TESS_KERNEL_QUAD);
   CHECK(tp.isolines == 0);

   /* 等值线域：等值线内核，isolines 置位；绕向对线段不适用，声明带 ccw 也落 0 */
   decl.domain = TESS_PRIMITIVE_ISOLINES;
   decl.ccw = true;
   CHECK(fill(&tp, &kernel, &decl, &plan, &chain, &in) == PAN_TESS_PARAMS_OK);
   CHECK(kernel == PAN_TESS_KERNEL_ISOLINE);
   CHECK(tp.isolines == 1);
   CHECK(tp.ccw == 0);

   /* 未指定（0，外壳没发域属性时 NIR 落的值）与保留值（4 以上）：没有内核，
    * 拒绝并写取值，不按三角域回退 */
   for (unsigned domain = 0; domain <= 4; domain++) {
      if (domain == TESS_PRIMITIVE_TRIANGLES ||
          domain == TESS_PRIMITIVE_QUADS || domain == TESS_PRIMITIVE_ISOLINES)
         continue;

      decl = valid_decl();
      decl.domain = domain;

      struct poly_tess_params tp2;
      enum pan_tess_kernel kernel2;
      CHECK(fill(&tp2, &kernel2, &decl, &plan, &chain, &in) ==
            PAN_TESS_PARAMS_DOMAIN);
      CHECK(kernel2 == (enum pan_tess_kernel)99);
      CHECK(pan_tess_params_fail_value(&decl, PAN_TESS_PARAMS_DOMAIN) ==
            domain);
      /* 失败时参数结构已清零：内核不派发，也不会有残留地址被谁读到 */
      CHECK(tp2.input_patch_size == 0);
      CHECK(tp2.heap == 0);
   }
}

/* ---- 4. 输出拓扑与绕向：点、线、三角顺 / 逆时针 ---- */

static void
test_winding(void)
{
   struct pan_tess_draw_plan plan;
   struct pan_tess_draw_info in = valid_info();
   CHECK(pan_tess_plan_draw(&plan, &in) == PAN_TESS_PLAN_OK);
   struct pan_tess_chain chain = chain_for(&plan);

   /* 三角域：顺时针（ccw 假）与逆时针（ccw 真）各落 0 / 1 */
   struct pan_tess_declaration decl = valid_decl();
   struct poly_tess_params tp;
   enum pan_tess_kernel kernel;
   CHECK(fill(&tp, &kernel, &decl, &plan, &chain, &in) == PAN_TESS_PARAMS_OK);
   CHECK(tp.ccw == 0);

   decl.ccw = true;
   CHECK(fill(&tp, &kernel, &decl, &plan, &chain, &in) == PAN_TESS_PARAMS_OK);
   CHECK(tp.ccw == 1);

   /* 四边形域：绕向同样进位（输出拓扑是三角时 poly 按这一位交换顶点次序） */
   decl.domain = TESS_PRIMITIVE_QUADS;
   CHECK(fill(&tp, &kernel, &decl, &plan, &chain, &in) == PAN_TESS_PARAMS_OK);
   CHECK(tp.ccw == 1);

   /* 点模式：绕向不适用，置 0（poly 按这一位改写索引次序，点没有次序） */
   decl.point_mode = true;
   CHECK(fill(&tp, &kernel, &decl, &plan, &chain, &in) == PAN_TESS_PARAMS_OK);
   CHECK(tp.points_mode == 1);
   CHECK(tp.ccw == 0);
}

/* ---- 5. 输出控制点数与补丁常量数的边界 ---- */

static void
test_output_counts(void)
{
   struct pan_tess_draw_plan plan;
   struct pan_tess_draw_info in = valid_info();
   CHECK(pan_tess_plan_draw(&plan, &in) == PAN_TESS_PLAN_OK);
   struct pan_tess_chain chain = chain_for(&plan);

   /* 越界：33（D3D 的补丁最大 32 个控制点） */
   {
      struct pan_tess_declaration decl = valid_decl();
      decl.output_cp_count = 33;

      struct poly_tess_params tp;
      enum pan_tess_kernel kernel;
      CHECK(fill(&tp, &kernel, &decl, &plan, &chain, &in) ==
            PAN_TESS_PARAMS_OUTPUT_CP_COUNT);
      CHECK(pan_tess_params_fail_value(&decl,
                                       PAN_TESS_PARAMS_OUTPUT_CP_COUNT) == 33);
   }

   /* 0 个输出控制点合法（D3D11 功能规范第 22.3.19 节）：原样进 output_patch_size */
   {
      struct pan_tess_declaration decl = valid_decl();
      decl.output_cp_count = 0;

      struct poly_tess_params tp;
      enum pan_tess_kernel kernel;
      CHECK(fill(&tp, &kernel, &decl, &plan, &chain, &in) ==
            PAN_TESS_PARAMS_OK);
      CHECK(tp.output_patch_size == 0);
   }

   /* 补丁常量数：声明里的槽数原样进参数（0～32），超过 32 拒绝 */
   struct pan_tess_declaration decl = valid_decl();
   decl.patch_constants = 2;
   struct poly_tess_params tp;
   enum pan_tess_kernel kernel;
   CHECK(fill(&tp, &kernel, &decl, &plan, &chain, &in) == PAN_TESS_PARAMS_OK);
   CHECK(tp.tcs_patch_constants == 2);

   decl.patch_constants = PAN_TESS_MAX_SHADER_PATCH_VARYINGS + 1;
   CHECK(fill(&tp, &kernel, &decl, &plan, &chain, &in) ==
         PAN_TESS_PARAMS_PATCH_CONSTANTS);
   CHECK(pan_tess_params_fail_value(&decl,
                                    PAN_TESS_PARAMS_PATCH_CONSTANTS) ==
         PAN_TESS_MAX_SHADER_PATCH_VARYINGS + 1);
}

/* ---- 6. 顶点参数：网格、掩码与缓冲地址 ---- */

static void
test_vertex_params(void)
{
   struct pan_tess_draw_info in = valid_info();
   in.vertex_count = 9;
   in.instance_count = 2;
   in.input_cp_count = 4;
   in.output_cp_count = 4;
   in.output_stride = 88;

   struct pan_tess_draw_plan plan;
   CHECK(pan_tess_plan_draw(&plan, &in) == PAN_TESS_PLAN_OK);

   /* 网格取计划的三段网格：工作组 1×1×1、工作组数（顶点数，实例数，1）；
    * grid[3..5] 是派发的组内大小（poly 的"indirect local"格式，直绘也照填） */
   struct poly_vertex_params vp;
   pan_tess_chain_fill_vertex_params(&vp, &plan, POS_ONLY,
                                     UINT64_C(0x08000000), 0, 0, 0);

   CHECK(vp.verts_per_instance == plan.vs_grid[0]);
   CHECK(vp.grid[0] == plan.vs_grid[0]);
   CHECK(vp.grid[1] == plan.vs_grid[1]);
   CHECK(vp.grid[2] == 1);
   CHECK(vp.grid[3] == 1);
   CHECK(vp.grid[4] == 1);
   CHECK(vp.grid[5] == 1);
   CHECK(vp.outputs == POS_ONLY);
   CHECK(vp.output_buffer == UINT64_C(0x08000000));

   /* 不带索引的取数三件套保持 0（带索引归绘制形态那一单），保留字也是 0 */
   CHECK(vp.index_buffer == 0);
   CHECK(vp.index_size_B == 0);
   CHECK(vp.index_buffer_range_el == 0);
   CHECK(vp._pad == 0);

   /* 多位掩码原样进参数：输出缓冲的布局与外壳读控制点的位置都以它排 */
   const uint64_t two_outs = POS_ONLY | (UINT64_C(1) << VARYING_SLOT_VAR0);
   pan_tess_chain_fill_vertex_params(&vp, &plan, two_outs, 0, 0, 0, 0);
   CHECK(vp.outputs == two_outs);

   /* 带索引：索引缓冲地址、宽度与可用项数进三件套（32 位索引） */
   pan_tess_chain_fill_vertex_params(&vp, &plan, POS_ONLY,
                                     UINT64_C(0x08000000),
                                     UINT64_C(0x0c000000), 4, 9);
   CHECK(vp.index_buffer == UINT64_C(0x0c000000));
   CHECK(vp.index_size_B == 4);
   CHECK(vp.index_buffer_range_el == 9);
   CHECK(vp.verts_per_instance == plan.vs_grid[0]);
   CHECK(vp.output_buffer == UINT64_C(0x08000000));

   /* 地址为 0 时宽度不置位：软件变体据此不取索引（非索引绘制的取数三件套） */
   pan_tess_chain_fill_vertex_params(&vp, &plan, POS_ONLY, 0, 0, 0, 0);
   CHECK(vp.index_buffer == 0);
   CHECK(vp.index_size_B == 0);

   /* 原型只写位置（一个输出）：9 顶点 × 2 实例 × 1 输出 × 16 字节，与计划的
    * 软件顶点输出缓冲同式 */
   CHECK(plan.vertex_output_bytes == 9 * 2 * 1 * 16);
}

/* ---- 6b. 带索引：GPU 取索引的三件套 ---- */

static void
test_index_buffer_params(void)
{
   /* 探针 tess_idx：一个 4 控制点补丁、起始索引 4，索引缓冲 8 项。驱动交给填法的是
    * 起始索引处的地址（基址 + 4 × 宽度）与从那里起的可用项数 8 - 4 = 4 */
   struct pan_tess_draw_plan plan;
   memset(&plan, 0, sizeof(plan));
   plan.vs_grid[0] = 4;
   plan.vs_grid[1] = 1;
   plan.vs_grid[2] = 1;

   const uint64_t ib_base = UINT64_C(0x0c000000);
   const unsigned widths[] = {2, 4};

   for (unsigned w = 0; w < sizeof(widths) / sizeof(widths[0]); w++) {
      struct poly_vertex_params vp;
      const uint64_t at_start = ib_base + 4u * widths[w];

      pan_tess_chain_fill_vertex_params(&vp, &plan, POS_ONLY,
                                        UINT64_C(0x08000000), at_start,
                                        widths[w], 4);
      CHECK(vp.index_buffer == at_start);
      CHECK(vp.index_size_B == widths[w]);
      CHECK(vp.index_buffer_range_el == 4);
      CHECK(vp.verts_per_instance == 4);
   }

   /* 地址为 0（不带索引）：宽度与项数都不置位，软件变体按线程号取顶点 */
   struct poly_vertex_params vp;
   pan_tess_chain_fill_vertex_params(&vp, &plan, POS_ONLY,
                                     UINT64_C(0x08000000), 0, 2, 4);
   CHECK(vp.index_buffer == 0);
   CHECK(vp.index_size_B == 0);
   CHECK(vp.index_buffer_range_el == 0);
}

/* ---- 7. rast 段的绘制图元：点模式、等值线域与三角 / 四边形域 ---- */

static void
test_rast_prim(void)
{
   /* 点模式输出点：域是什么都一样（点模式由外壳声明，优先于域的取值） */
   struct pan_tess_declaration decl = valid_decl();
   decl.point_mode = true;
   CHECK(pan_tess_rast_prim(decl.point_mode, decl.domain) ==
         MESA_PRIM_POINTS);
   decl.domain = TESS_PRIMITIVE_ISOLINES;
   CHECK(pan_tess_rast_prim(decl.point_mode, decl.domain) ==
         MESA_PRIM_POINTS);
   decl.domain = TESS_PRIMITIVE_QUADS;
   CHECK(pan_tess_rast_prim(decl.point_mode, decl.domain) ==
         MESA_PRIM_POINTS);

   /* 等值线域输出线（点模式关）：与 poly_tess_params::isolines 同一个判定 */
   decl = valid_decl();
   decl.domain = TESS_PRIMITIVE_ISOLINES;
   CHECK(pan_tess_rast_prim(decl.point_mode, decl.domain) == MESA_PRIM_LINES);

   /* 三角与四边形域输出三角形；绕向（顺 / 逆时针）不改图元，落在 tiler 的
    * 面朝向状态里 */
   decl = valid_decl();
   CHECK(pan_tess_rast_prim(decl.point_mode, decl.domain) ==
         MESA_PRIM_TRIANGLES);
   decl.ccw = true;
   CHECK(pan_tess_rast_prim(decl.point_mode, decl.domain) ==
         MESA_PRIM_TRIANGLES);
   decl.domain = TESS_PRIMITIVE_QUADS;
   CHECK(pan_tess_rast_prim(decl.point_mode, decl.domain) ==
         MESA_PRIM_TRIANGLES);

   /* 域未指定（0，外壳没发域属性）到不了 rast（参数换算先拒绝）；这里落
    * u_reduced_prim 的缺省支路（三角形），不由本函数挡 */
   CHECK(pan_tess_rast_prim(false, 0) == MESA_PRIM_TRIANGLES);
}

/* ---- 8. rast 段的面朝向与点大小：四种输出拓扑 × FrontCounterClockwise × 剔除 ---- */

/* D3D 一侧的判据：按声明的输出拓扑判正反面——FrontCounterClockwise 为真时逆时针
 * 面是正面，为假时顺时针面是正面；剔除方式按这个判据剔正面或背面。点与线不是
 * 多边形，不论剔除方式都画。这一笔在 D3D 的规则下因此画不画。 */
static bool
d3d_keeps_face(bool declared_ccw, bool front_counter_clockwise,
               bool cull_front, bool cull_back, enum mesa_prim prim)
{
   if (prim != MESA_PRIM_TRIANGLES)
      return true;

   const bool front_facing = declared_ccw == front_counter_clockwise;

   return front_facing ? !cull_front : !cull_back;
}

/* 硬件一侧的结果：细分器总按它自己的顺时针次序写三角形的索引，硬件因此把每个
 * 三角形看成顺时针面；送出去的面朝向位为真时硬件的正面是逆时针，这个顺时针面
 * 就成了背面。剔除位只在三角形上置（csf_emit_draw_state 按图元类型挡掉），点与
 * 线不进剔除。取的面朝向与图元由 pan_tess_rast_state 算。 */
static bool
hw_keeps_face(const struct pan_tess_rast_state *state, bool cull_front,
              bool cull_back)
{
   if (state->prim != MESA_PRIM_TRIANGLES)
      return true;

   const bool back_facing = state->front_ccw;

   return back_facing ? !cull_back : !cull_front;
}

static void
test_rast_state(void)
{
   /* 四种输出拓扑 × FrontCounterClockwise 两值：绘制图元、面朝向位与点大小。
    * 声明取合法的原型（三角域、3 个输出控制点），只改输出拓扑对应的两个位。 */

   /* 三角顺时针：细分器写出的次序就是声明的次序，面朝向位取光栅化状态的原值 */
   struct pan_tess_declaration decl = valid_decl();
   struct pan_tess_rast_state st =
      pan_tess_rast_state(decl.point_mode, decl.ccw, decl.domain, false);
   CHECK(st.prim == MESA_PRIM_TRIANGLES);
   CHECK(st.front_ccw == false);

   st = pan_tess_rast_state(decl.point_mode, decl.ccw, decl.domain, true);
   CHECK(st.prim == MESA_PRIM_TRIANGLES);
   CHECK(st.front_ccw == true);

   /* 三角逆时针：细分器仍按顺时针写，与声明差一次换序，面朝向位取反 */
   decl.ccw = true;
   st = pan_tess_rast_state(decl.point_mode, decl.ccw, decl.domain, false);
   CHECK(st.prim == MESA_PRIM_TRIANGLES);
   CHECK(st.front_ccw == true);

   st = pan_tess_rast_state(decl.point_mode, decl.ccw, decl.domain, true);
   CHECK(st.prim == MESA_PRIM_TRIANGLES);
   CHECK(st.front_ccw == false);

   /* 点输出拓扑：点、点大小 1，面朝向位原样传（点没有面朝向，剔除位也置不上） */
   decl = valid_decl();
   decl.point_mode = true;
   st = pan_tess_rast_state(decl.point_mode, decl.ccw, decl.domain, false);
   CHECK(st.prim == MESA_PRIM_POINTS);
   CHECK(st.front_ccw == false);
   CHECK(st.point_size == PAN_TESS_POINT_SIZE);
   CHECK(st.point_size == 1.0f);

   st = pan_tess_rast_state(decl.point_mode, decl.ccw, decl.domain, true);
   CHECK(st.prim == MESA_PRIM_POINTS);
   CHECK(st.front_ccw == true);
   CHECK(st.point_size == 1.0f);

   /* 点模式带绕向位：参数换算不会这么填（ccw 只在三角图元上置位），这里核
    * 换算不因它改面朝向——点没有面朝向 */
   st = pan_tess_rast_state(true, true, TESS_PRIMITIVE_QUADS, false);
   CHECK(st.prim == MESA_PRIM_POINTS);
   CHECK(st.front_ccw == false);

   /* 等值线域（输出线）：线、面朝向位原样传；绕向位同样不换算 */
   decl = valid_decl();
   decl.domain = TESS_PRIMITIVE_ISOLINES;
   st = pan_tess_rast_state(decl.point_mode, decl.ccw, decl.domain, true);
   CHECK(st.prim == MESA_PRIM_LINES);
   CHECK(st.front_ccw == true);

   st = pan_tess_rast_state(false, true, TESS_PRIMITIVE_ISOLINES, true);
   CHECK(st.prim == MESA_PRIM_LINES);
   CHECK(st.front_ccw == true);

   /* 八种组合（探针 tess_winding 的负载：顺时针与逆时针 × 剔除背面与正面 ×
    * FrontCounterClockwise 两值，WARP 上八区域各自满色或全黑、两边逐位一致）：
    * 由换算出的面朝向位推出的硬件结果与 D3D 的规则逐项相同。四种组合画、
    * 四种组合被剔除，与"八区域各自满色或全黑"同形。 */
   unsigned drawn = 0;

   for (unsigned winding = 0; winding < 2; winding++) {
      decl = valid_decl();
      decl.ccw = winding != 0;

      for (unsigned cull = 0; cull < 2; cull++) {
         const bool cull_front = cull == 0;
         const bool cull_back = cull != 0;

         for (unsigned fcc = 0; fcc < 2; fcc++) {
            st = pan_tess_rast_state(decl.point_mode, decl.ccw, decl.domain,
                                     fcc != 0);

            const bool d3d = d3d_keeps_face(decl.ccw, fcc != 0, cull_front,
                                            cull_back, st.prim);
            const bool hw = hw_keeps_face(&st, cull_front, cull_back);

            CHECK(st.prim == MESA_PRIM_TRIANGLES);
            CHECK(hw == d3d);

            if (hw)
               drawn++;
         }
      }
   }

   /* 八种组合里正好四种画：全黑或全画两种极端都说明换算没看声明或没看
    * FrontCounterClockwise */
   CHECK(drawn == 4);

   /* 点与线的输出拓扑下剔除方式不起作用（探针的三角形负载只走上面那八种） */
   for (unsigned cull = 0; cull < 2; cull++) {
      st = pan_tess_rast_state(true, false, TESS_PRIMITIVE_QUADS, false);
      CHECK(hw_keeps_face(&st, cull == 0, cull != 0));
      st = pan_tess_rast_state(false, false, TESS_PRIMITIVE_ISOLINES, false);
      CHECK(hw_keeps_face(&st, cull == 0, cull != 0));
   }
}

/* ---- 10. 几何着色器的输入图元声明与细分输出的图元 ---- */

/* 声明的取值来自 D3D 的 DCL_GS_INPUT_PRIMITIVE（D3D10_SB_PRIMITIVE_*），前端的
 * ShaderTGSI.c 落成 TGSI_PROPERTY_GS_INPUT_PRIM，tgsi_to_nir 再落成
 * nir->info.gs.input_primitive：
 *   POINT(1)        → MESA_PRIM_POINTS
 *   LINE(2)         → MESA_PRIM_LINES
 *   TRIANGLE(3)     → MESA_PRIM_TRIANGLES
 *   LINE_ADJ(6)     → MESA_PRIM_LINES_ADJACENCY
 *   TRIANGLE_ADJ(7) → MESA_PRIM_TRIANGLES_ADJACENCY
 *   UNDEFINED(0)    → 与 MESA_PRIM_POINTS 同值（两侧都是 0）
 * 细分输出的图元只有点、线、三角形（pan_tess_rast_prim），所以只有前三个能与声明
 * 相符；邻接要多给两个相邻顶点，细分器不产出它们。 */
static void
test_gs_input_declaration(void)
{
   /* 相符的三种：探针 tess_gs 那一笔是"细分输出三角形 + 几何着色器声明三角形"，
    * 点与线两种输出拓扑同理 */
   CHECK(pan_tess_gs_input_matches(MESA_PRIM_TRIANGLES, MESA_PRIM_TRIANGLES));
   CHECK(pan_tess_gs_input_matches(MESA_PRIM_LINES, MESA_PRIM_LINES));
   CHECK(pan_tess_gs_input_matches(MESA_PRIM_POINTS, MESA_PRIM_POINTS));

   /* 图元不同类：几何链按声明取顶点，每图元顶点数（1、2、3）随之不同 */
   CHECK(!pan_tess_gs_input_matches(MESA_PRIM_TRIANGLES, MESA_PRIM_LINES));
   CHECK(!pan_tess_gs_input_matches(MESA_PRIM_POINTS, MESA_PRIM_TRIANGLES));
   CHECK(!pan_tess_gs_input_matches(MESA_PRIM_LINES, MESA_PRIM_POINTS));

   /* 邻接族的声明：没有细分时的绘制侧画得出邻接，细分输出给不出相邻顶点 */
   CHECK(!pan_tess_gs_input_matches(MESA_PRIM_TRIANGLES_ADJACENCY,
                                    MESA_PRIM_TRIANGLES));
   CHECK(!pan_tess_gs_input_matches(MESA_PRIM_LINES_ADJACENCY,
                                    MESA_PRIM_LINES));

   /* 条带与补丁拓扑不是几何着色器能声明的输入图元（翻译层落成列表或直接报错），
    * 细分输出也不会是它们：判为不符 */
   CHECK(!pan_tess_gs_input_matches(MESA_PRIM_TRIANGLE_STRIP,
                                    MESA_PRIM_TRIANGLES));
   CHECK(!pan_tess_gs_input_matches(MESA_PRIM_PATCHES, MESA_PRIM_TRIANGLES));

   /* 声明没落位的一档：D3D10_SB_PRIMITIVE_UNDEFINED = 0，而 mesa 侧 0 就是
    * MESA_PRIM_POINTS。两者同值，没落位的声明因此等于"声明点"：点模式的细分输出
    * 会被接受，线与三角形的输出判为不符。翻译层对 UNDEFINED 走 assert(0)
    *（ShaderTGSI.c 的 dcl_inputprimitive），发行构建里属性不发出、NIR 留 0，这一
    * 条把取值钉住。 */
   CHECK((enum mesa_prim)0 == MESA_PRIM_POINTS);
   CHECK(pan_tess_gs_input_matches((enum mesa_prim)0, MESA_PRIM_POINTS));
   CHECK(!pan_tess_gs_input_matches((enum mesa_prim)0, MESA_PRIM_LINES));
   CHECK(!pan_tess_gs_input_matches((enum mesa_prim)0, MESA_PRIM_TRIANGLES));
}

int
main(void)
{
   test_real_draws();
   test_statistic_address();
   test_partitioning();
   test_kernel_selection();
   test_winding();
   test_output_counts();
   test_vertex_params();
   test_index_buffer_params();
   test_rast_prim();
   test_rast_state();
   test_gs_input_declaration();

   if (g_failures) {
      fprintf(stderr, "pan_tess_chain_test: %d check(s) failed\n", g_failures);
      return 1;
   }

   printf("pan_tess_chain_test: all checks passed\n");
   return 0;
}
