/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 外壳与域两个阶段经 src/poly 改写后的 poly 内部指令落法。
 *
 * 两个阶段的程序各按驱动同序的降低走一遍——外壳 poly_nir_lower_tcs、域
 * poly_nir_lower_tes(nir, true)，然后共用的 panfrost_nir_lower_poly_intrinsics
 *（pan_nir_lower_sysvals.c，几何着色器各段也调它）与 panfrost_nir_lower_sysvals
 *（panfrost_shader_compile 里的一步），末了 nir_opt_dce 清一遍（sysval 降低只改
 * 用点不删原指令，死指令由编译进 bifrost 前的优化循环清；panfrost_gs_unsupported_
 * intrinsic 的白名单放参数指针就是按这个口径）——每层断言还剩哪几个 *_poly 内部
 * 指令名，末层断言一条不剩、参数指针都落成 sysval UBO 读。
 *
 * 内部指令的全集读 src/poly 的定义（nir_intrinsics.py 的 *_poly intrinsic 与
 * *_poly 系统值、poly_nir_lower_tess.c 与 poly_nir_lower_gs.c 的改写），两个阶段
 * 各自的出现情形：
 *
 *   指令 外壳改写后 域改写后（硬件变体）
 *   load_tess_param_buffer_poly 有，落 sysval 有，落 sysval
 *   load_vertex_param_buffer_poly 有，落 sysval 没有
 *   load_vs_outputs_poly 有，落顶点参数缓冲 没有
 *   load_geometry_param_buffer_poly、load_stat_query_address_poly、
 *   load_ro_sink_address_poly、ro_to_rw_poly、load_input_topology_poly、
 *   select_vertex_poly、emit_primitive_poly、load_index_size_poly
 *                                     两阶段都没有（poly 只在几何着色器各段发）
 *
 * NIR 按 poly 认的形状手工搭（nir_lower_io 之后的 intrinsic 形态，即
 * poly_nir_lower_tess.c 处理的那批指令；tgsi_to_nir 发的 load_tess_coord 也是
 * 这个形状，poly 开头的 nir_lower_tess_coord_z 负责换算）。声明值取真实语料的
 * 取值：外壳 4 个输出控制点（探针 tess_cp 的 4 控制点补丁）、整数划分级别 4、
 * 三角域（探针 tess_winding）。两个阶段改写后的整链编译（含 fork/merge 语料）
 * 由 d3d10umd 的着色器单测覆盖（ShaderTestHarness.c 的 compile_tcs_panfrost、
 * compile_tes_panfrost）；本卡核的是驱动侧的落法。
 * 文档：D11-TESS-PAN
 */

#include <stdio.h>
#include <string.h>

#include "compiler/nir/nir_builder.h"
#include "pan_compiler.h"
#include "pan_context.h"
#include "poly/nir/poly_nir.h"

/* 本板是 Valhall v10（细分要的计算派发链与 IDVS 绘制都在 v10 的 CSF 路径上）。
 * sysval 降低只按架构分 draw_id 一类，这里两条程序都访问不到，取 10 即可。 */
#define TEST_ARCH 10

static int failures;

/* 断言失败时立刻把消息刷出去：后面的用例可能触发断言而中止，缓冲里的失败消息会丢 */
#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         fflush(stdout);                                                       \
         failures++;                                                           \
      }                                                                        \
   } while (0)

#define MAX_POLY_NAMES 8

/* 一段程序里还剩的 *_poly 内部指令，按名字收拢并计数。名字取
 * nir_intrinsic_infos 的 name 字段（panfrost_gs_unsupported_intrinsic 同一取法），
 * 后缀 _poly 即本卡要核的内部指令。 */
struct poly_names {
   const char *name[MAX_POLY_NAMES];
   unsigned count[MAX_POLY_NAMES];
   unsigned nr;
   unsigned total;
};

static bool
name_is_poly(const char *name)
{
   const size_t len = strlen(name);
   return len > 5 && !strcmp(name + len - 5, "_poly");
}

static void
collect_poly_names(nir_shader *s, struct poly_names *out)
{
   memset(out, 0, sizeof(*out));

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            const char *name = nir_intrinsic_infos
               [nir_instr_as_intrinsic(instr)->intrinsic].name;
            if (!name_is_poly(name))
               continue;

            out->total++;

            unsigned i;
            for (i = 0; i < out->nr; i++) {
               if (!strcmp(out->name[i], name)) {
                  out->count[i]++;
                  break;
               }
            }
            if (i == out->nr && out->nr < MAX_POLY_NAMES) {
               out->name[out->nr] = name;
               out->count[out->nr] = 1;
               out->nr++;
            }
         }
      }
   }
}

/* 断言程序里剩的 *_poly 恰好是 want 里列的那些名字：先逐个核期望的名字都在
 *（全集逐个核），再核没有多出来的。 */
static void
expect_poly_names(nir_shader *s, const char *what, const char *const *want,
                  unsigned n_want)
{
   struct poly_names got;
   collect_poly_names(s, &got);

   for (unsigned i = 0; i < n_want; i++) {
      bool present = false;
      for (unsigned j = 0; j < got.nr; j++)
         present = present || !strcmp(got.name[j], want[i]);
      CHECK(present, "%s: expected %s, none left", what, want[i]);
   }

   for (unsigned j = 0; j < got.nr; j++) {
      bool known = false;
      for (unsigned i = 0; i < n_want; i++)
         known = known || !strcmp(got.name[j], want[i]);
      CHECK(known, "%s: unexpected poly intrinsic %s", what, got.name[j]);
   }
}

static unsigned
count_poly_instrs(nir_shader *s)
{
   struct poly_names got;
   collect_poly_names(s, &got);
   return got.total;
}

/* sysval 表里 type（PAN_SYSVAL_* 的完整编码）所在槽，没有时回 -1 */
static int
sysval_slot(const struct panfrost_sysvals *sysvals, int sysval)
{
   for (unsigned i = 0; i < sysvals->sysval_count; i++) {
      if (sysvals->sysvals[i] == sysval)
         return (int)i;
   }
   return -1;
}

/* 参数指针落成的样子：load_ubo，UBO 号 = PAN_UBO_SYSVALS（sysval 固定在 UBO1），
 * 一分量 64 位，偏移 = 槽号 × 16。slots 是该程序应有的参数指针 sysval 槽号，
 * 断言 UBO 读的条数与每条的偏移都对得上。 */
static void
expect_param_ubo_loads(nir_shader *s, const char *what, const int *slots,
                       unsigned n_slots)
{
   bool hit[8] = {false};
   unsigned found = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_load_ubo)
               continue;

            if (intr->def.bit_size != 64 || intr->def.num_components != 1) {
               CHECK(false, "%s: param load_ubo is not one 64-bit word", what);
               continue;
            }

            if (!nir_src_is_const(intr->src[0]) ||
                nir_src_as_uint(intr->src[0]) != PAN_UBO_SYSVALS)
               continue;

            CHECK(nir_src_is_const(intr->src[1]),
                  "%s: param load_ubo offset is not constant", what);
            if (!nir_src_is_const(intr->src[1]))
               continue;

            const unsigned offset = nir_src_as_uint(intr->src[1]);
            CHECK(offset % 16 == 0, "%s: param load_ubo offset %u not vec4"
                                    " aligned", what, offset);

            const unsigned slot = offset / 16;
            bool expected = false;
            for (unsigned i = 0; i < n_slots; i++)
               expected = expected || slots[i] == (int)slot;
            CHECK(expected, "%s: param load_ubo reads slot %u, expected none"
                            " outside the %u param slots", what, slot, n_slots);

            if (expected && slot < ARRAY_SIZE(hit) && !hit[slot]) {
               hit[slot] = true;
               found++;
            }
         }
      }
   }

   CHECK(found == n_slots, "%s: found %u param load_ubo, expected %u", what,
         found, n_slots);
}

/* 驱动侧的收尾，与 panfrost_shader_compile 的次序相同：先共用的 poly 内部指令
 * 降低，再 sysval 降低。panfrost_nir_lower_sysvals 把参数指针换成 sysval UBO 读后
 * 不删原指令（nir_def_rewrite_uses 只改用点），死指令由编译进 bifrost 前的优化
 * 循环清掉（bi_optimize_nir；panfrost_gs_unsupported_intrinsic 的白名单放参数
 * 指针就是按这个口径）——单测在编译器那一层的位置显式清一遍，核"活的程序里
 * 不剩"。 */
static void
lower_driver_sysvals(nir_shader *s, struct panfrost_sysvals *sysvals)
{
   panfrost_nir_lower_sysvals(s, TEST_ARCH, sysvals);
   nir_opt_dce(s);
}

/* 驱动侧降低的两步连做。外壳的用例要在两步之间核一次，分开调
 * panfrost_nir_lower_poly_intrinsics 与 lower_driver_sysvals。 */
static void
lower_driver_side(nir_shader *s, struct panfrost_sysvals *sysvals)
{
   panfrost_nir_lower_poly_intrinsics(s);
   lower_driver_sysvals(s, sysvals);
}

/* 外壳：控制点阶段读自己的控制点、写控制点输出；分叉阶段写细分因子与补丁
 * 常量、收尾一条屏障。声明值是真实语料的取值（4 个输出控制点、整数划分
 * 级别 4），见文件头。 */
static nir_shader *
build_tcs(const nir_shader_compiler_options *options)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_TESS_CTRL, options,
                                                  "tess-poly-tcs");
   b.shader->info.tess.tcs_vertices_out = 4;

   nir_def *inv = nir_load_invocation_id(&b);
   nir_def *cp = nir_load_per_vertex_input(
      &b, 4, 32, inv, nir_imm_int(&b, 0),
      .io_semantics.location = VARYING_SLOT_VAR0, .io_semantics.num_slots = 1);

   /* 合并阶段读的补丁顶点数（poly 换成读 tess 参数缓冲的 input_patch_size），
    * 并进控制点输出让它活着 */
   nir_def *pvin = nir_load_patch_vertices_in(&b);
   nir_def *x = nir_fadd(&b, nir_channel(&b, cp, 0), nir_i2f32(&b, pvin));
   nir_def *out = nir_vec4(&b, x, nir_channel(&b, cp, 1), nir_channel(&b, cp, 2),
                           nir_channel(&b, cp, 3));
   nir_store_per_vertex_output(
      &b, out, inv, nir_imm_int(&b, 0),
      .io_semantics.location = VARYING_SLOT_VAR0, .io_semantics.num_slots = 1,
      .src_type = nir_type_float32);

   /* 补丁级输出：细分因子（整数划分级别 4 的三边一内）与补丁常量，值用补丁号
    *（poly 换成工作组编号） */
   nir_def *prim = nir_load_primitive_id(&b);
   nir_def *four = nir_imm_float(&b, 4.0f);
   nir_store_output(&b, nir_vec4(&b, four, four, four, four),
                    nir_imm_int(&b, 0), .write_mask = 0xf,
                    .io_semantics.location = VARYING_SLOT_TESS_LEVEL_OUTER,
                    .io_semantics.num_slots = 1, .src_type = nir_type_float32);
   nir_store_output(&b, nir_vec2(&b, four, four), nir_imm_int(&b, 0),
                    .write_mask = 0x3,
                    .io_semantics.location = VARYING_SLOT_TESS_LEVEL_INNER,
                    .io_semantics.num_slots = 1, .src_type = nir_type_float32);
   nir_store_output(&b, nir_i2f32(&b, prim), nir_imm_int(&b, 0),
                    .write_mask = 0x1,
                    .io_semantics.location = VARYING_SLOT_PATCH0,
                    .io_semantics.num_slots = 1, .src_type = nir_type_float32);

   /* 阶段收尾的屏障：poly 删掉（一个补丁落在一个子组里，不需要屏障） */
   nir_barrier(&b, .execution_scope = SCOPE_WORKGROUP,
               .memory_scope = SCOPE_WORKGROUP,
               .memory_semantics = NIR_MEMORY_RELEASE,
               .memory_modes = nir_var_shader_out);

   nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));
   return b.shader;
}

/* 域：域坐标、控制点、补丁常量与细分因子的读，位置输出。声明值是真实语料的
 * 取值（三角域），见文件头。 */
static nir_shader *
build_tes(const nir_shader_compiler_options *options)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_TESS_EVAL, options,
                                                  "tess-poly-tes");
   b.shader->info.tess._primitive_mode = TESS_PRIMITIVE_TRIANGLES;

   nir_def *tc = nir_load_tess_coord(&b);
   nir_def *cp = nir_load_per_vertex_input(
      &b, 4, 32, nir_imm_int(&b, 0), nir_imm_int(&b, 0),
      .io_semantics.location = VARYING_SLOT_VAR0, .io_semantics.num_slots = 1);
   nir_def *patch = nir_load_input(
      &b, 4, 32, nir_imm_int(&b, 0),
      .io_semantics.location = VARYING_SLOT_PATCH0, .io_semantics.num_slots = 1);
   /* 因子读用输入的形状（tgsi_to_nir 把 TESSOUTER/TESSINNER 落成 TESS_LEVEL_*
    * 槽位的输入，tgsi_to_nir.c 的语义映射；domain/design.md 的因子输入映射表）。
    * nir_load_tess_level_outer 是系统值指令、没有 io_semantics，poly 的域改写按
    * 输入那一支读 io_semantics，本管线的程序里不会出现它。 */
   nir_def *lo = nir_load_input(
      &b, 4, 32, nir_imm_int(&b, 0),
      .io_semantics.location = VARYING_SLOT_TESS_LEVEL_OUTER,
      .io_semantics.num_slots = 1);
   nir_def *pi = nir_load_primitive_id(&b);
   nir_def *pvin = nir_load_patch_vertices_in(&b);

   nir_def *x = nir_fadd(&b, nir_channel(&b, tc, 0), nir_channel(&b, cp, 0));
   x = nir_fadd(&b, x, nir_channel(&b, patch, 1));
   x = nir_fadd(&b, x, nir_channel(&b, lo, 2));
   x = nir_fadd(&b, x, nir_i2f32(&b, pi));
   x = nir_fadd(&b, x, nir_i2f32(&b, pvin));
   nir_def *pos =
      nir_vec4(&b, x, nir_channel(&b, tc, 1), nir_imm_float(&b, 0.0f),
               nir_imm_float(&b, 1.0f));
   nir_store_output(&b, pos, nir_imm_int(&b, 0),
                    .io_semantics.location = VARYING_SLOT_POS,
                    .io_semantics.num_slots = 1, .src_type = nir_type_float32);

   nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));
   return b.shader;
}

static void
test_tcs(const nir_shader_compiler_options *options)
{
   /* poly_nir_lower_tcs 之后剩三条：tess 参数指针（各助手函数都在用）、顶点
    * 参数指针与顶点输出掩码（tcs_load_input 经 poly_load_per_vertex_input 的
    * TCS 分支发） */
   static const char *after_poly[] = {
      "load_tess_param_buffer_poly",
      "load_vertex_param_buffer_poly",
      "load_vs_outputs_poly",
   };
   /* 共用的驱动侧降低之后：顶点输出掩码已落成对顶点参数缓冲的读，剩两个参数
    * 指针等 sysval */
   static const char *after_lower[] = {
      "load_tess_param_buffer_poly",
      "load_vertex_param_buffer_poly",
   };

   nir_shader *s = build_tcs(options);
   nir_validate_shader(s, "tess poly test: TCS as built");
   CHECK(count_poly_instrs(s) == 0, "TCS as built already has poly intrinsics");

   poly_nir_lower_tcs(s);
   nir_validate_shader(s, "tess poly test: TCS after poly_nir_lower_tcs");
   expect_poly_names(s, "TCS after poly_nir_lower_tcs", after_poly,
                     ARRAY_SIZE(after_poly));

   /* 驱动侧降低（lower_driver_side 的两步）分开做：先只降 poly 内部指令，核剩下的
    * 两个参数指针；再降 sysval。 */
   panfrost_nir_lower_poly_intrinsics(s);
   nir_validate_shader(s, "tess poly test: TCS after the poly intrinsics lowering");
   expect_poly_names(s, "TCS after the poly intrinsics lowering", after_lower,
                     ARRAY_SIZE(after_lower));

   struct panfrost_sysvals sysvals;
   lower_driver_sysvals(s, &sysvals);
   nir_validate_shader(s, "tess poly test: TCS after the driver lowerings");
   expect_poly_names(s, "TCS after the driver lowerings", NULL, 0);
   CHECK(count_poly_instrs(s) == 0,
         "TCS still has poly intrinsics after the driver lowerings");

   /* 恰好两个参数指针 sysval：vertex 与 tess 各一个（几何参数、统计地址只在
    * poly 拆出的几何着色器各段里出现）。两个都是无参 sysval，表里存的就是
    * PAN_SYSVAL_POLY_* 的原值 */
   CHECK(sysvals.sysval_count == 2, "TCS mapped %u sysvals, expected 2",
         sysvals.sysval_count);
   const int vs_slot = sysval_slot(&sysvals, PAN_SYSVAL_POLY_VERTEX_PARAMS);
   const int tess_slot = sysval_slot(&sysvals, PAN_SYSVAL_POLY_TESS_PARAMS);
   CHECK(vs_slot >= 0, "TCS did not map PAN_SYSVAL_POLY_VERTEX_PARAMS");
   CHECK(tess_slot >= 0, "TCS did not map PAN_SYSVAL_POLY_TESS_PARAMS");

   if (vs_slot >= 0 && tess_slot >= 0) {
      const int slots[2] = {vs_slot, tess_slot};
      expect_param_ubo_loads(s, "TCS param pointers", slots, 2);
   }

   ralloc_free(s);
   printf("pan_tess_poly_test: hull (TCS) ok: 2 param pointers -> sysvals,"
          " no poly intrinsics left\n");
}

static void
test_tes(const nir_shader_compiler_options *options)
{
   /* 硬件变体里 poly 的各助手函数只读 tess 参数缓冲：顶点参数、几何参数都不出现 */
   static const char *after_poly[] = {
      "load_tess_param_buffer_poly",
   };

   nir_shader *s = build_tes(options);
   nir_validate_shader(s, "tess poly test: TES as built");
   CHECK(count_poly_instrs(s) == 0, "TES as built already has poly intrinsics");

   poly_nir_lower_tes(s, true);
   nir_validate_shader(s, "tess poly test: TES after poly_nir_lower_tes");
   expect_poly_names(s, "TES after poly_nir_lower_tes", after_poly,
                     ARRAY_SIZE(after_poly));
   CHECK(s->info.stage == MESA_SHADER_VERTEX && s->info.vs.tes_poly,
         "TES hardware variant did not become a vertex program");

   struct panfrost_sysvals sysvals;
   lower_driver_side(s, &sysvals);
   nir_validate_shader(s, "tess poly test: TES after the driver lowerings");
   CHECK(count_poly_instrs(s) == 0,
         "TES still has poly intrinsics after the driver lowerings");

   CHECK(sysvals.sysval_count == 1, "TES mapped %u sysvals, expected 1",
         sysvals.sysval_count);
   const int tess_slot = sysval_slot(&sysvals, PAN_SYSVAL_POLY_TESS_PARAMS);
   CHECK(tess_slot >= 0, "TES did not map PAN_SYSVAL_POLY_TESS_PARAMS");

   if (tess_slot >= 0) {
      expect_param_ubo_loads(s, "TES param pointer", &tess_slot, 1);
   }

   ralloc_free(s);
   printf("pan_tess_poly_test: domain (TES) ok: 1 param pointer -> sysval,"
          " no poly intrinsics left\n");
}

int
main(void)
{
   const nir_shader_compiler_options *options =
      pan_get_nir_shader_compiler_options(TEST_ARCH);

   CHECK(options != NULL, "panfrost returned no compiler options");
   if (!options)
      return 1;

   test_tcs(options);
   test_tes(options);

   if (failures) {
      fprintf(stderr, "pan_tess_poly_test: %d check(s) failed\n", failures);
      return 1;
   }

   return 0;
}
