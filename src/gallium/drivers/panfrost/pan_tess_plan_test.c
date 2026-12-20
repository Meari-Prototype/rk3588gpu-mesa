/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 每笔补丁绘制的计划的 PC 单测（meson test，仅 x64 host）。
 *
 * 计划与驱动共用一份：pan_tess_plan.h 的 pan_tess_plan_draw 由绘制的顶点数与实例数、
 * 上下文的每补丁控制点数、外壳的输出控制点数与输出步长，计算每实例补丁数、补丁
 * 总数、各缓冲的字节数与三段网格。本机没有能执行细分的设备，单测是本机唯一能核
 * 这些尺寸与网格的途径。
 *
 * 真实输入取开发板实测的细分器输出绘制参数（rk3588gpu-win/docs/vulkan/gs-tess-so/tessellation/
 * testing.md 的"细分器输出快照的参照"与"四边形域的参照"两节）：三角域级别 4 是
 * {72,1,0,0,0}、四边形域级别 4 是 {96,1,0,0,0}、四边形域级别 5.4 的点模式那一笔
 * 是 {216,1,0,0,0}。五个字的第二个字是实例数，用例用它核对网格的 y 维；补丁数
 * 取补丁绘制的控制点数。索引数与细分级别的参照不进本计划：计划没有索引数字段，
 * 索引数由前缀和写。顶点数按补丁控制点数取（三角 3、四边形 4），
 * 输出步长按 poly 的布局取得：六个细分因子的 float、补丁常量、每个输出控制点的每个
 * 输出各一个 vec4（poly_tcs_out_stride），只写 gl_Position 时输出控制点 3 个是
 * (6 + 3 × 1) × 4 = 72 字节，4 个是 (6 + 4 × 1) × 4 = 88 字节。
 *
 * 后三节核细分 heap 的用量：每补丁的点数与索引数（均匀整数因子 1～64 六档）、每补丁
 * 上界与一笔的上界（含一笔超过整块的用例），以及换批判定与记账（本批剩余空间不够容纳
 * 下一笔时先交出本批）。补丁数与上界按 64 位算，32768 个补丁一例专门核这一点。
 *
 * 越界按单测要求逐值输入：每补丁控制点数 0、1、32、33，输出控制点数 0、1、32、33，
 * 实例数 0、1、2 与探针 tess_inst 的 3，补丁数 0（顶点数不足一个补丁与实例数为 0
 * 两种）与有余数，以及四块尺寸与补丁总数共五个 32 位溢出的出口。每条用例注明期望值的来历。
 * 文档：D11-TESS-CHAIN
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "compiler/shader_enums.h"
#include "pan_tess_plan.h"

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

/* 只写 gl_Position 的软件顶点着色器输出掩码：置位个数为 1，软件顶点输出缓冲每个
 * 顶点占一个 vec4。 */
#define POS_ONLY (UINT64_C(1) << VARYING_SLOT_POS)

/* 探针 tess_inst 的外壳声明两个输出（POSITION 与 IVAL，fl11probe.c 的
 * HLSL_TESS_HS_INSTQ）：每个输出控制点占两个 vec4 槽，软件顶点输出缓冲每个顶点
 * 也占两个。 */
#define POS_AND_IVAL (POS_ONLY | (UINT64_C(1) << VARYING_SLOT_VAR0))

/* 合法的原型：三角域、3 个输出控制点、输出步长 72 字节（六个因子的 float 加 3 个
 * 控制点各一个位置 vec4）、只写位置。各用例只改自己那一项。 */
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

/* 计划的入口先清零，失败时只有 status 与 fail_value 有值。核这一点，避免调用方
 * 按残留的尺寸分配。 */
static enum pan_tess_plan_status
plan(const struct pan_tess_draw_info *in, struct pan_tess_draw_plan *out)
{
   memset(out, 0xA5, sizeof(*out));
   return pan_tess_plan_draw(out, in);
}

/* ---- 1. 真实输入：开发板实测的输出绘制参数对应的绘制 ---- */

/* 三条实测的第二个字都是 1，计划的实例维与之一致。实测的输出绘制参数以字面量
 * 进用例，核对实例维与输出绘制参数的字节数。角度、划分、点模式与细分因子不进
 * 计划：它们只影响细分器写出的索引数，不影响各缓冲的大小与网格。 */
static void
test_real_draws(void)
{
   /* 开发板实测的输出绘制参数：索引数、实例数、首个索引、顶点偏移、首个实例 */
   static const uint32_t out_tri4[5] = { 72, 1, 0, 0, 0 };
   static const uint32_t out_quad4[5] = { 96, 1, 0, 0, 0 };
   static const uint32_t out_quad_point4[5] = { 216, 1, 0, 0, 0 };

   static const struct {
      const char *name;
      struct pan_tess_draw_info in;
      /* 开发板实测的输出绘制参数 */
      const uint32_t *measured_out_draw;
      uint32_t want_patches;
      uint32_t want_vb;
      uint32_t want_tcs;
      uint32_t want_block;
      uint32_t want_hull_wg;
   } cases[] = {
      /* 开发板实测 {72,1,0,0,0}：三角域、整数划分、级别 4，3 个控制点 */
      { "tri integer 4",
        { 3, 1, 3, 3, 72, POS_ONLY }, out_tri4,
        1, 3 * 1 * 16, 72, 72 + 4 + 4 + 20, 3 },
      /* 开发板实测 {96,1,0,0,0}：四边形域、整数划分、级别 4，4 个控制点 */
      { "quad integer 4",
        { 4, 1, 4, 4, 88, POS_ONLY }, out_quad4,
        1, 4 * 1 * 16, 88, 88 + 4 + 4 + 20, 4 },
      /* 开发板实测 {216,1,0,0,0}：四边形域、整数划分、级别 5.4、点输出拓扑，
       * 计划与不点模式的同一笔相同 */
      { "quad point 5.4",
        { 4, 1, 4, 4, 88, POS_ONLY }, out_quad_point4,
        1, 4 * 1 * 16, 88, 88 + 4 + 4 + 20, 4 },
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const struct pan_tess_draw_info *in = &cases[i].in;
      struct pan_tess_draw_plan p;

      CHECK(plan(in, &p) == PAN_TESS_PLAN_OK);
      CHECK(p.patches_per_instance == cases[i].want_patches);
      CHECK(p.patch_count == cases[i].want_patches);
      CHECK(p.vertex_output_bytes == cases[i].want_vb);
      CHECK(p.tcs_output_bytes == cases[i].want_tcs);
      CHECK(p.coord_alloc_bytes == cases[i].want_patches * 4);
      CHECK(p.count_bytes == cases[i].want_patches * 4);
      /* 输出绘制参数照 VkDrawIndexedIndirectCommand 排五个字，与实测取值的
       * 五个字一致 */
      CHECK(p.out_draw_bytes == 5 * sizeof(uint32_t));
      CHECK(p.param_block_bytes == cases[i].want_block);

      CHECK(p.vs_grid[0] == in->vertex_count);
      CHECK(p.vs_grid[1] == in->instance_count);
      CHECK(p.vs_grid[2] == 1);
      CHECK(p.hull_grid[0] == cases[i].want_patches);
      CHECK(p.hull_grid[1] == in->instance_count);
      CHECK(p.hull_grid[2] == 1);
      CHECK(p.hull_wg[0] == cases[i].want_hull_wg);
      CHECK(p.hull_wg[1] == 1);
      CHECK(p.hull_wg[2] == 1);
      CHECK(p.tess_threads == cases[i].want_patches);

      /* 实测的输出绘制参数与计划的实例维一致：第二个字是实例数；五个字共 20
       * 字节，与 out_draw_bytes 相同 */
      if (cases[i].measured_out_draw != NULL) {
         CHECK(p.hull_grid[1] == cases[i].measured_out_draw[1]);
         CHECK(p.vs_grid[1] == cases[i].measured_out_draw[1]);
      }
   }
}

/* ---- 2. 实例化：探针 tess_inst 的真实输入 ---- */

/* 探针 tess_inst 的形状（rk3588gpu-win/docs/d3d11/validation/probe-tess-gs/ 与
 * rk3588gpu-win/mesa/tests/fl11probe/fl11probe.c 的 work_tess_inst）：四边形域、每实例两个
 * 4 控制点补丁（DrawInstanced(8, 3, 0, 1)），实例数 3、起始实例 1，逐实例值
 * {10,20,30,40} 绑在槽 1、步进 1，按 D3D 的语义取槽 1..3（20/30/40）。
 *
 * 计划只按实例数展开，不看起始实例：起始实例只改逐实例数据的取数偏移
 *（PAN_SYSVAL_VERTEX_INSTANCE_OFFSETS 的 u[2]），不改补丁个数与网格。把这一笔
 * 的实例数设为 1 就得到单实例的同一笔，两笔的差只在实例维与乘出来的字节数。
 *
 * 输出步长 88 字节取"只写位置"那一笔（六个细分因子的 float 加 4 个输出控制点各
 * 一个位置 vec4，(6 + 4 × 1) × 4，与 test_real_draws 的四边形域同值），不是
 * tess_inst 的步长：tess_inst 的外壳除 POSITION 还声明 IVAL，每个控制点因此占两个
 * vec4 槽，步长 (6 + 4 × 2) × 4 = 152 字节，用例末尾按这一笔再核一次。
 * 计划本身不看输出掩码的语义，只看它的置位个数与步长。 */
static void
test_instanced_draw(void)
{
   struct pan_tess_draw_info in = {
      .vertex_count = 8,
      .instance_count = 3,
      .input_cp_count = 4,
      .output_cp_count = 4,
      .output_stride = 88,
      .vertex_outputs = POS_ONLY,
   };
   struct pan_tess_draw_plan p;

   CHECK(plan(&in, &p) == PAN_TESS_PLAN_OK);

   /* 每实例 8 ÷ 4 = 2 个补丁，展开 3 个实例共 6 个；细分器每补丁一个线程 */
   CHECK(p.patches_per_instance == 2);
   CHECK(p.patch_count == 6);
   CHECK(p.tess_threads == 6);

   /* 软件顶点：每实例 8 个顶点，实例维 3；外壳：每实例补丁数 2、实例维 3、组宽
    * 取输出控制点数 4 */
   CHECK(p.vs_grid[0] == 8);
   CHECK(p.vs_grid[1] == 3);
   CHECK(p.hull_grid[0] == 2);
   CHECK(p.hull_grid[1] == 3);
   CHECK(p.hull_wg[0] == 4);
   CHECK(p.hull_wg[1] == 1);

   /* 字节数都乘实例数：软件顶点输出 8 × 3 个顶点，外壳输出、坐标分配表与计数按
    * 补丁总数 6 */
   CHECK(p.vertex_output_bytes == 8 * 3 * 16);
   CHECK(p.tcs_output_bytes == 6 * 88);
   CHECK(p.coord_alloc_bytes == 24);
   CHECK(p.count_bytes == 24);
   CHECK(p.out_draw_bytes == 5 * sizeof(uint32_t));
   CHECK(p.param_block_bytes == 6 * 88 + 24 + 24 + 20);

   /* 同一形状的单实例：补丁数与网格的实例维回到 1，其余不变 */
   in.instance_count = 1;
   CHECK(plan(&in, &p) == PAN_TESS_PLAN_OK);
   CHECK(p.patches_per_instance == 2);
   CHECK(p.patch_count == 2);
   CHECK(p.hull_grid[1] == 1);
   CHECK(p.vertex_output_bytes == 8 * 1 * 16);
   CHECK(p.tcs_output_bytes == 2 * 88);

   /* tess_inst 的外壳真实步长：两个输出（POSITION 与 IVAL），每个控制点两个 vec4
    * 槽，步长 152 字节；软件顶点输出缓冲也按两个槽算，补丁数与网格不变 */
   in.instance_count = 3;
   in.output_stride = 152;
   in.vertex_outputs = POS_AND_IVAL;
   CHECK(plan(&in, &p) == PAN_TESS_PLAN_OK);
   CHECK(p.patches_per_instance == 2);
   CHECK(p.patch_count == 6);
   CHECK(p.tcs_output_bytes == 6 * 152);
   CHECK(p.vertex_output_bytes == 8 * 3 * 2 * 16);
   CHECK(p.param_block_bytes == 6 * 152 + 24 + 24 + 20);
}

/* ---- 3. 补丁数：余数丢弃、空绘制、实例数 ---- */

/* 余数丢弃只影响补丁数，不缩软件顶点输出缓冲：顶点数 9、每补丁 4 个控制点时是
 * 2 个补丁、被丢掉的第 9 个顶点仍经过软件顶点着色器（Asahi 的 agx_draw_patches
 * 同样按全部顶点数分配顶点输出缓冲）。实例数 0 与顶点数不足一个补丁都是合法的空
 * 绘制：不分配、不派发，也不写原因日志。 */
static void
test_patch_counts(void)
{
   struct pan_tess_draw_info in;
   struct pan_tess_draw_plan p;

   /* 有余数：9 ÷ 4 = 2，余 1 个顶点丢弃 */
   in = valid_info();
   in.vertex_count = 9;
   in.input_cp_count = 4;
   in.output_cp_count = 4;
   in.output_stride = 88;
   CHECK(plan(&in, &p) == PAN_TESS_PLAN_OK);
   CHECK(p.patches_per_instance == 2);
   CHECK(p.patch_count == 2);
   CHECK(p.vertex_output_bytes == 9 * 1 * 16);
   CHECK(p.tcs_output_bytes == 2 * 88);
   CHECK(p.coord_alloc_bytes == 8);
   CHECK(p.count_bytes == 8);
   CHECK(p.param_block_bytes == 2 * 88 + 8 + 8 + 20);
   CHECK(p.vs_grid[0] == 9);
   CHECK(p.hull_grid[0] == 2);
   CHECK(p.tess_threads == 2);

   /* 顶点数不足一个补丁：3 ÷ 4 = 0 */
   in = valid_info();
   in.vertex_count = 3;
   in.input_cp_count = 4;
   in.output_cp_count = 4;
   in.output_stride = 88;
   CHECK(plan(&in, &p) == PAN_TESS_PLAN_NO_PATCHES);
   CHECK(p.patch_count == 0);
   CHECK(p.param_block_bytes == 0);
   CHECK(p.tess_threads == 0);

   /* 实例数为 0：展开后没有补丁 */
   in = valid_info();
   in.vertex_count = 8;
   in.instance_count = 0;
   in.input_cp_count = 4;
   in.output_cp_count = 4;
   in.output_stride = 88;
   CHECK(plan(&in, &p) == PAN_TESS_PLAN_NO_PATCHES);
   CHECK(p.patch_count == 0);
   CHECK(p.vertex_output_bytes == 0);

   /* 实例数 2：补丁总数与网格的 y 维都乘 2，逐实例的顶点数与补丁数不变 */
   in = valid_info();
   in.vertex_count = 8;
   in.instance_count = 2;
   in.input_cp_count = 4;
   in.output_cp_count = 4;
   in.output_stride = 88;
   CHECK(plan(&in, &p) == PAN_TESS_PLAN_OK);
   CHECK(p.patches_per_instance == 2);
   CHECK(p.patch_count == 4);
   CHECK(p.vertex_output_bytes == 8 * 2 * 16);
   CHECK(p.tcs_output_bytes == 4 * 88);
   CHECK(p.coord_alloc_bytes == 16);
   CHECK(p.count_bytes == 16);
   CHECK(p.param_block_bytes == 4 * 88 + 16 + 16 + 20);
   CHECK(p.vs_grid[0] == 8);
   CHECK(p.vs_grid[1] == 2);
   CHECK(p.hull_grid[0] == 2);
   CHECK(p.hull_grid[1] == 2);
   CHECK(p.tess_threads == 4);
}

/* ---- 4. 控制点数与输出步长：逐值边界 ---- */

/* 每补丁控制点数 0 与 33 以上没有可用的补丁大小，0 是"非补丁拓扑"的记号但不是
 * 一次补丁绘制。输出控制点数同理。输出步长为 0 说明外壳的计算变体还没有编（poly
 * 的布局至少含六个因子的 float），不是 4 的倍数时参数结构里的字步长会丢余数。 */
static void
test_declaration_boundaries(void)
{
   struct pan_tess_draw_info in;
   struct pan_tess_draw_plan p;

   /* 每补丁控制点数：0、1、32、33 */
   in = valid_info();
   in.input_cp_count = 0;
   CHECK(plan(&in, &p) == PAN_TESS_PLAN_INPUT_CP_COUNT);
   CHECK(p.fail_value == 0);
   CHECK(p.patch_count == 0);
   CHECK(p.param_block_bytes == 0);

   in = valid_info();
   in.vertex_count = 32;
   in.input_cp_count = 1;
   in.output_cp_count = 4;
   in.output_stride = 88;
   CHECK(plan(&in, &p) == PAN_TESS_PLAN_OK);
   CHECK(p.patches_per_instance == 32);
   CHECK(p.patch_count == 32);
   CHECK(p.tess_threads == 32);

   in = valid_info();
   in.vertex_count = 32;
   in.input_cp_count = 32;
   in.output_cp_count = 4;
   in.output_stride = 88;
   CHECK(plan(&in, &p) == PAN_TESS_PLAN_OK);
   CHECK(p.patch_count == 1);

   in = valid_info();
   in.input_cp_count = 33;
   CHECK(plan(&in, &p) == PAN_TESS_PLAN_INPUT_CP_COUNT);
   CHECK(p.fail_value == 33);

   /* 输出控制点数：0、1、32、33。0 合法（D3D11 功能规范第 22.3.19 节：外壳可以不输出
    * 控制点），外壳工作组宽度取 1；外壳输出步长只含 6 个因子的 float 与补丁常量
    *（poly_tcs_out_stride 按 0 个逐顶点输出算），这里取只有因子的 24 字节 */
   in = valid_info();
   in.output_cp_count = 0;
   in.output_stride = 24;
   CHECK(plan(&in, &p) == PAN_TESS_PLAN_OK);
   CHECK(p.hull_wg[0] == 1);
   CHECK(p.tcs_output_bytes == 24 * p.patch_count);

   in = valid_info();
   in.output_cp_count = 1;
   CHECK(plan(&in, &p) == PAN_TESS_PLAN_OK);
   CHECK(p.hull_wg[0] == 1);

   in = valid_info();
   in.vertex_count = 32;
   in.input_cp_count = 32;
   in.output_cp_count = 32;
   /* 32 个输出控制点、每个控制点一个位置 vec4： (6 + 32 × 1) × 4 = 152 字节 */
   in.output_stride = 152;
   CHECK(plan(&in, &p) == PAN_TESS_PLAN_OK);
   CHECK(p.hull_wg[0] == 32);
   CHECK(p.tcs_output_bytes == 152);

   in = valid_info();
   in.output_cp_count = 33;
   CHECK(plan(&in, &p) == PAN_TESS_PLAN_OUTPUT_CP_COUNT);
   CHECK(p.fail_value == 33);

   /* 输出步长：0 与不是 4 的倍数都拒绝；4 的倍数放行（步长的内容由 poly 决定，
    * 计划只核对齐） */
   in = valid_info();
   in.output_stride = 0;
   CHECK(plan(&in, &p) == PAN_TESS_PLAN_HULL_LAYOUT);
   CHECK(p.fail_value == 0);

   in = valid_info();
   in.output_stride = 6;
   CHECK(plan(&in, &p) == PAN_TESS_PLAN_HULL_LAYOUT);
   CHECK(p.fail_value == 6);

   in = valid_info();
   in.output_stride = 24;
   CHECK(plan(&in, &p) == PAN_TESS_PLAN_OK);
   CHECK(p.tcs_output_bytes == 24);

   /* 输出掩码为空：软件顶点输出缓冲为 0 字节，仍要派发（没有输出的顶点着色器
    * 什么也不写，与几何着色器路径同一口径） */
   in = valid_info();
   in.vertex_outputs = 0;
   CHECK(plan(&in, &p) == PAN_TESS_PLAN_OK);
   CHECK(p.vertex_output_bytes == 0);
}

/* ---- 5. 32 位溢出：每一块各一条，确认丢弃整笔绘制 ---- */

/* 各尺寸在结构里都是 32 位：超过 32 位时截断会让各段按错误的地址与数量读写。
 * 每条用例都让前一项刚好放得下，确认报出的是后面那一块。 */
static void
test_overflows(void)
{
   struct pan_tess_draw_info in;
   struct pan_tess_draw_plan p;

   /* 补丁总数：每实例 4294967295 个补丁 × 2 个实例 */
   in = valid_info();
   in.vertex_count = UINT32_MAX;
   in.input_cp_count = 1;
   in.output_cp_count = 4;
   in.output_stride = 24;
   in.instance_count = 2;
   CHECK(plan(&in, &p) == PAN_TESS_PLAN_PATCH_COUNT);
   CHECK(p.fail_value == UINT64_C(8589934590));
   CHECK(p.param_block_bytes == 0);
   CHECK(p.tess_threads == 0);

   /* 软件顶点输出缓冲：268435456 个顶点 × 1 个输出 × 16 字节 = 2^32 */
   in = valid_info();
   in.vertex_count = UINT32_C(268435456);
   in.input_cp_count = 32;
   in.output_cp_count = 32;
   in.output_stride = 152;
   in.vertex_outputs = POS_ONLY;
   CHECK(plan(&in, &p) == PAN_TESS_PLAN_VERTEX_OUTPUT_SIZE);
   CHECK(p.fail_value == UINT64_C(4294967296));

   /* 坐标分配表与计数：1073741824 个补丁 × 4 字节 = 2^32。计划先核这一块，所以
    * 报出的是它；同一笔的外壳输出缓冲（24 × 1073741824 字节）也超过 32 位，但
    * 先报先分配的那一块更直接说明问题出在哪 */
   in = valid_info();
   in.vertex_count = UINT32_C(1073741824);
   in.input_cp_count = 1;
   in.output_cp_count = 1;
   in.output_stride = 24;
   in.vertex_outputs = 0;
   CHECK(plan(&in, &p) == PAN_TESS_PLAN_PARAM_BUFFERS);
   CHECK(p.fail_value == UINT64_C(4294967296));

   /* 外壳输出缓冲：178956971 个补丁 × 24 字节 = 4294967304 */
   in = valid_info();
   in.vertex_count = UINT32_C(178956971);
   in.input_cp_count = 1;
   in.output_cp_count = 1;
   in.output_stride = 24;
   in.vertex_outputs = 0;
   CHECK(plan(&in, &p) == PAN_TESS_PLAN_TCS_OUTPUT_SIZE);
   CHECK(p.fail_value == UINT64_C(4294967304));

   /* 总字节数：178956970 个补丁时外壳输出 4294967280 字节放得下，四块相加
    * 5726623060 字节超过 32 位 */
   in = valid_info();
   in.vertex_count = UINT32_C(178956970);
   in.input_cp_count = 1;
   in.output_cp_count = 1;
   in.output_stride = 24;
   in.vertex_outputs = 0;
   CHECK(plan(&in, &p) == PAN_TESS_PLAN_PARAM_BLOCK_SIZE);
   CHECK(p.fail_value == UINT64_C(5726623060));
}

/* ---- 6. 结论字符串 ---- */

static void
test_status_strings(void)
{
   static const enum pan_tess_plan_status statuses[] = {
      PAN_TESS_PLAN_OK,
      PAN_TESS_PLAN_NO_PATCHES,
      PAN_TESS_PLAN_INPUT_CP_COUNT,
      PAN_TESS_PLAN_OUTPUT_CP_COUNT,
      PAN_TESS_PLAN_HULL_LAYOUT,
      PAN_TESS_PLAN_PATCH_COUNT,
      PAN_TESS_PLAN_VERTEX_OUTPUT_SIZE,
      PAN_TESS_PLAN_TCS_OUTPUT_SIZE,
      PAN_TESS_PLAN_PARAM_BUFFERS,
      PAN_TESS_PLAN_PARAM_BLOCK_SIZE,
      PAN_TESS_PLAN_NO_HULL,
   };

   for (unsigned i = 0; i < sizeof(statuses) / sizeof(statuses[0]); i++)
      CHECK(pan_tess_plan_status_str(statuses[i]) != NULL);

   CHECK(strcmp(pan_tess_plan_status_str((enum pan_tess_plan_status)99),
                "unknown reason") == 0);
}

/* ---- 7. 细分 heap：每补丁的点数与索引数 ---- */

/* 整块 heap 的字节数：pan_tess.h 的 PANFROST_TESS_HEAP_SIZE（128 MiB）。计划与上界
 * 的函数不带这个常量（整块大小属于上下文与批次那一侧），单测按值输入。 */
#define HEAP_BYTES UINT64_C(134217728)

/* 均匀整数因子下逐因子核 pan_tess_heap_patch_counts。期望值照
 * src/poly/cl/tessellator.h 的点数与索引数算式逐项复算：因子为奇数时按奇划分、
 * 偶数时按偶划分，与整数划分的取值一致。 */
static void
test_heap_patch_counts(void)
{
   static const struct {
      enum tess_primitive_mode domain;
      uint32_t factor;
      uint32_t points;
      uint32_t indices;
   } cases[] = {
      /* 四边形：一条外环边 f + 1 个点，内部 (f + 1 - 2)^2 个点；索引是
       * 2 × (f + 1 - 1)^2 个三角形 */
      {TESS_PRIMITIVE_QUADS, 1, 4, 6},
      {TESS_PRIMITIVE_QUADS, 2, 9, 24},
      {TESS_PRIMITIVE_QUADS, 8, 81, 384},
      {TESS_PRIMITIVE_QUADS, 16, 289, 1536},
      {TESS_PRIMITIVE_QUADS, 63, 4096, 23814},
      {TESS_PRIMITIVE_QUADS, 64, 4225, 24576},
      /* 三角形：三条外环边的点减去三个重合的顶点，加内环各环的点；因子 1 时只有
       * 三个点、一个三角形 */
      {TESS_PRIMITIVE_TRIANGLES, 1, 3, 3},
      {TESS_PRIMITIVE_TRIANGLES, 2, 7, 18},
      {TESS_PRIMITIVE_TRIANGLES, 8, 61, 288},
      {TESS_PRIMITIVE_TRIANGLES, 16, 217, 1152},
      {TESS_PRIMITIVE_TRIANGLES, 63, 3072, 17859},
      {TESS_PRIMITIVE_TRIANGLES, 64, 3169, 18432},
      /* 等值线：每条线 f + 1 个点、共 f 条线（最后一条线在 V 等于 1 处不画） */
      {TESS_PRIMITIVE_ISOLINES, 1, 2, 2},
      {TESS_PRIMITIVE_ISOLINES, 2, 6, 8},
      {TESS_PRIMITIVE_ISOLINES, 8, 72, 128},
      {TESS_PRIMITIVE_ISOLINES, 16, 272, 512},
      {TESS_PRIMITIVE_ISOLINES, 63, 4032, 7938},
      {TESS_PRIMITIVE_ISOLINES, 64, 4160, 8192},
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const struct pan_tess_heap_patch c = pan_tess_heap_patch_counts(
         cases[i].domain, false, cases[i].factor);
      CHECK(c.points == cases[i].points);
      CHECK(c.indices == cases[i].indices);
   }

   /* 点输出：细分器按点写索引，索引数与点数相同 */
   static const struct {
      enum tess_primitive_mode domain;
      uint32_t points;
   } point_cases[] = {
      {TESS_PRIMITIVE_QUADS, 4225},
      {TESS_PRIMITIVE_TRIANGLES, 3169},
      {TESS_PRIMITIVE_ISOLINES, 4160},
   };

   for (unsigned i = 0; i < sizeof(point_cases) / sizeof(point_cases[0]); i++) {
      const struct pan_tess_heap_patch c =
         pan_tess_heap_patch_counts(point_cases[i].domain, true,
                                    PAN_TESS_HEAP_MAX_FACTOR);
      CHECK(c.points == point_cases[i].points);
      CHECK(c.indices == c.points);
   }

   /* 未指定的域（0）按四边形算：它是点数最多的一种，上界因此不会偏小 */
   CHECK(pan_tess_heap_patch_counts(TESS_PRIMITIVE_UNSPECIFIED, false,
                                    PAN_TESS_HEAP_MAX_FACTOR)
            .points == 4225);
}

/* ---- 8. 细分 heap：每补丁上界与一笔的上界 ---- */

/* 每补丁上界 = align16(8 × 点数) + 4 × 索引数，因子取上界 64
 *（pan_tess_plan.h 的 PAN_TESS_HEAP_MAX_FACTOR）。前六个值即问题单"上界公式"表里的
 * 六行；末一列是 128 MiB 装得下的补丁数，一并核对，改上界时能看出代价。 */
static void
test_heap_bounds(void)
{
   static const struct {
      enum tess_primitive_mode domain;
      bool point_mode;
      uint32_t bound;
      uint32_t patches_per_heap;
   } cases[] = {
      {TESS_PRIMITIVE_QUADS, false, 132112, 1015},
      {TESS_PRIMITIVE_QUADS, true, 50708, 2646},
      {TESS_PRIMITIVE_TRIANGLES, false, 99088, 1354},
      {TESS_PRIMITIVE_TRIANGLES, true, 38036, 3528},
      {TESS_PRIMITIVE_ISOLINES, false, 66048, 2032},
      {TESS_PRIMITIVE_ISOLINES, true, 49920, 2688},
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const uint64_t bound = pan_tess_heap_patch_bound(cases[i].domain,
                                                       cases[i].point_mode);
      CHECK(bound == cases[i].bound);
      CHECK(HEAP_BYTES / bound == cases[i].patches_per_heap);
   }

   /* 一笔的上界：补丁总数 × 每补丁上界，再加 12 字节（整笔的索引缓冲一次分出来，
    * 按 16 字节对齐最多多出 12 字节；每补丁的域点各自对齐，已在每补丁上界里） */
   const enum tess_primitive_mode quad = TESS_PRIMITIVE_QUADS;

   CHECK(pan_tess_heap_draw_bound(quad, false, 0) == 0);
   CHECK(pan_tess_heap_draw_bound(quad, false, 1) == UINT64_C(132124));
   CHECK(pan_tess_heap_draw_bound(quad, false, 1015) == UINT64_C(134093692));
   CHECK(pan_tess_heap_draw_bound(quad, false, 1016) == UINT64_C(134225804));
   CHECK(pan_tess_heap_draw_bound(quad, false, 4096) == UINT64_C(541130764));
   /* 32768 个补丁：4,329,046,028 字节。按 32 位算会绕回成 34,078,732（不到 34 MB），
    * 判定随之当成装得下，所以算式按 64 位算 */
   CHECK(pan_tess_heap_draw_bound(quad, false, 32768) == UINT64_C(4329046028));

   /* 1015 个补丁装得下整块，1016 个超过 */
   CHECK(pan_tess_heap_draw_bound(quad, false, 1015) <= HEAP_BYTES);
   CHECK(pan_tess_heap_draw_bound(quad, false, 1016) > HEAP_BYTES);

   /* 开发板实测（第 50 包，dxut11-DetailTessellation11 的第一笔细分绘制，程序输出的
    * "5000 patches x 1 instances … 3 input control points"）：三角形域 5000 个补丁、
    * 三角形输出。上界 5000 × 99088 + 12 = 495,440,012 字节，超过整块 128 MiB，这一笔
    * 因此放进新批次独占 */
   CHECK(pan_tess_heap_draw_bound(TESS_PRIMITIVE_TRIANGLES, false, 5000) ==
         UINT64_C(495440012));
}

/* ---- 9. 细分 heap：换批判定与记账 ---- */

/* 判定三例取自问题单的"判定"一节；边界值在三例之外各补一组：正好装得下时不移交、
 * 多一个字节就移交。 */
static void
test_heap_decisions(void)
{
   /* 已用 132,112,012（1000 个四边形三角形输出的补丁）、下一笔 16 个补丁的上界
    * 2,113,804，大于剩余 2,105,716 */
   const uint64_t used = UINT64_C(132112012);
   const uint64_t next = UINT64_C(2113804);

   CHECK(HEAP_BYTES - used == UINT64_C(2105716));
   CHECK(pan_tess_heap_decide(used, next, HEAP_BYTES) ==
         PAN_TESS_HEAP_HANDOVER);

   /* 本批还没有细分用量：不移交，这一笔独占并记满整块 */
   CHECK(pan_tess_heap_decide(0, UINT64_C(541130764), HEAP_BYTES) ==
         PAN_TESS_HEAP_KEEP);
   CHECK(pan_tess_heap_account(0, UINT64_C(541130764), HEAP_BYTES) == HEAP_BYTES);

   /* 已用 1 字节、上界是整块加一：先移交，再独占 */
   CHECK(pan_tess_heap_decide(1, HEAP_BYTES + 1, HEAP_BYTES) ==
         PAN_TESS_HEAP_HANDOVER);
   CHECK(pan_tess_heap_account(1, HEAP_BYTES + 1, HEAP_BYTES) == HEAP_BYTES);

   /* 正好装得下时不移交，多一个字节就移交 */
   CHECK(pan_tess_heap_decide(HEAP_BYTES - 100, 100, HEAP_BYTES) ==
         PAN_TESS_HEAP_KEEP);
   CHECK(pan_tess_heap_decide(HEAP_BYTES - 100, 101, HEAP_BYTES) ==
         PAN_TESS_HEAP_HANDOVER);

   /* 本批已按整块记满：之后的每一笔都先移交 */
   CHECK(pan_tess_heap_decide(HEAP_BYTES, 1, HEAP_BYTES) ==
         PAN_TESS_HEAP_HANDOVER);

   /* 上界未知（间接绘制、接几何着色器的细分绘制）：按整块算，先移交再独占 */
   CHECK(pan_tess_heap_decide(1, HEAP_BYTES, HEAP_BYTES) ==
         PAN_TESS_HEAP_HANDOVER);
   CHECK(pan_tess_heap_decide(0, HEAP_BYTES, HEAP_BYTES) == PAN_TESS_HEAP_KEEP);

   /* 记账逐笔累计，不超过整块 */
   CHECK(pan_tess_heap_account(0, UINT64_C(132112), HEAP_BYTES) ==
         UINT64_C(132112));
   CHECK(pan_tess_heap_account(UINT64_C(132112), UINT64_C(132112), HEAP_BYTES) ==
         UINT64_C(264224));

   /* 开发板实测那一笔（三角形域 5000 个补丁）独占新批次，之后本批不再放细分绘制 */
   const uint64_t board =
      pan_tess_heap_draw_bound(TESS_PRIMITIVE_TRIANGLES, false, 5000);

   CHECK(pan_tess_heap_decide(0, board, HEAP_BYTES) == PAN_TESS_HEAP_KEEP);
   CHECK(pan_tess_heap_account(0, board, HEAP_BYTES) == HEAP_BYTES);
   CHECK(pan_tess_heap_decide(HEAP_BYTES, board, HEAP_BYTES) ==
         PAN_TESS_HEAP_HANDOVER);
}

int
main(void)
{
   test_real_draws();
   test_instanced_draw();
   test_patch_counts();
   test_declaration_boundaries();
   test_overflows();
   test_status_strings();
   test_heap_patch_counts();
   test_heap_bounds();
   test_heap_decisions();

   if (g_failures) {
      fprintf(stderr, "pan_tess_plan_test: %d check(s) failed\n", g_failures);
      return 1;
   }

   printf("pan_tess_plan_test: all checks passed\n");
   return 0;
}
