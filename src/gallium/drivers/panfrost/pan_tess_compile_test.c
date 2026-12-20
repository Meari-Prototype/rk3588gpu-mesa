/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 外壳编成计算程序——驱动侧编译函数的 NIR 产物与因子槽落点。
 *
 * 走驱动侧编译入口的 NIR 一侧（pan_tess.h 的 panfrost_tcs_compile_nir：
 * nir_lower_io → poly_nir_lower_tcs → 计算程序 → poly 内部指令降低），逐项断言：
 *   - 阶段与工作组宽度：改写后是计算程序，工作组宽度 = 外壳声明的输出控制点数
 *     （poly 把调用号落在组内线程号上、补丁号落在工作组编号上，见
 *     poly_nir_lower_tess.c 的 lower_tcs_impl）。宽度取 1、4、32：1 与 32 是
 *     D3D11 的边界（D3D11_HS_MAX_OUTPUT_CONTROL_POINT_COUNT = 32），4 是探针
 *     tess_cp 的 4 控制点补丁——真实语料的取值；
 *   - 输出布局：per_vertex_outputs（逐顶点输出位图）与 output_stride（每个补丁在
 *     tess 参数缓冲里占的字节步长 = 因子 6 个 float + 补丁常量 + 逐顶点输出，
 *     poly/geometry.h 的 poly_tcs_out_stride）；
 *   - 因子槽落点：折叠后从写 tess 参数缓冲的地址里读常量偏移，outer 落每补丁第
 *     0～3 个 float、inner 落第 4、5 个、补丁常量从第 6 个起、逐顶点输出在更后面
 *     ——与 rk3588gpu-win/docs/d3d11/sm5/hull/design.md 中讲经 src/poly 生成计算程序的整链一节
 *     逐项一致（poly/geometry.h 的 poly_tcs_out_offs_el）；
 *   - 产物能编：panfrost_shader_compile 对计算程序的那几步（preprocess、sysval、
 *     资源序号、纹理晚降）走完后 pan_shader_compile 编出非空二进制（v10 的 GPU 号）。
 *
 * 域的硬件变体也从这里核（pan_tess.h 的 panfrost_tes_compile_nir：
 * nir_lower_io → poly_nir_lower_tes(nir, true) → 点大小写挪槽 → poly 内部指令
 * 降低）。三种域 × 点模式开关各编一遍，逐项断言：
 *   - 阶段与属性：改写后是顶点程序、置 info.vs.tes_poly（IDVS 的顶点着色器）；
 *   - 点大小写：poly 只在点模式下补一条 gl_PointSize 的写，它的槽号要等于其它
 *     输出的最大槽号加一、num_slots 为 1、源类型是 float32——不挪槽会与位置的槽
 *     合并，32 位的位置与 16 位的点大小混在一个向量里触发位宽断言；
 *   - 输出与内部指令：位置与 varying 两个槽不变；poly 内部指令只剩 tess 参数
 *     指针，驱动侧降低后一条不剩，sysval 恰一个；
 *   - 产物能编：图形阶段的那几步（preprocess、早期纹理降低、后处理、sysval、
 *     资源序号、纹理晚降）走完后 pan_shader_compile 编出非空二进制，且按 IDVS
 *     编（info.vs.idvs）。
 *
 * 域的软件变体（pan_tess.h 的 panfrost_tes_sw_compile_nir：
 * nir_lower_io → poly_nir_lower_tes(nir, false) → poly_nir_lower_vs_before_gs →
 * 越界线程判断 → poly 内部指令降低）三种域各一遍，逐项断言：
 *   - 形态：阶段是顶点程序、不置 info.vs.tes_poly；输出一条 store_output 不剩，
 *     全部降低为写顶点输出缓冲的 store_global（位置与 varying 两条，各 4 个分量）；
 *   - 行号：输出行号取全局调用号（poly 的 lower_vs_before_gs 在阶段不是顶点时
 *     用全局调用号），越界线程判断取原始顶点号与实例号（顶点参数缓冲的网格）；
 *   - 内部指令与 sysval：poly 内部指令只剩 tess 与 vertex 两个参数指针，sysval
 *     降低后一条不剩（恰两条 sysval，没有视口缩放与偏移——输出是全局写，后处理的
 *     视口变换只认 store_output，视口变换归几何链的 rast 段）；
 *   - 产物能编：按非 IDVS 的顶点程序编出非空二进制（info.vs.idvs 为假，与硬件
 *     变体那一组的断言相反，也就是键 sw_before_gs / sw_before_tcs 的效果）。
 *
 * 分工：外壳语料（含 fork/merge）与域语料经 poly 改写编过 panfrost v10 的整链由
 * d3d10umd 的着色器单测覆盖（ShaderTestHarness.c 的 compile_tcs_panfrost、
 * compile_tes_panfrost，x64t 档）；本单测核驱动侧编译函数本身。NIR 按 poly 认的
 * 形态手工搭（nir_lower_io 之后的 intrinsic 形态，即 poly_nir_lower_tess.c 处理的
 * 那批指令；本单测的程序没有变量，三个编译函数开头的 nir_lower_io 什么也不做——
 * 变量形态的 io 降低由上面的整链用真实语料覆盖）。带缓存的编译入口
 * panfrost_tcs_compile、panfrost_tes_compile、panfrost_tes_compile_sw 要 pipe
 * 上下文，本机没有能执行细分的设备，不在单测里运行；给外壳供控制点的顶点着色器
 * 软件变体（pan_gs.c 的 panfrost_gs_compile_vs_sw 与它的键）同样要上下文，它产出的
 * NIR 形态由 d3d10umd 的 `--vs-sw` 离线编译用例覆盖（公共自测 6）。
 *
 * 另核 vary 缓冲的槽号：写层号、视口号、裁剪距离的顶点程序与片段着色器读普通 varying
 * 的槽号相同（固定槽掩码、多视口变体的取舍、裁剪距离丢弃的取舍、LD_VAR_BUF 的取舍）；
 * 读层号的片段着色器改读层号原值的副本，写层号的顶点程序写副本并把越界的层号换成 0；
 * 写裁剪距离时片段着色器编进裁剪距离的丢弃；多视口时域的硬件变体按多视口的键编；
 * 写剔除距离的顶点程序另写剔除插值量（按值核：不小于 0 为 1、NaN 为 0），片段着色器
 * 读插值量并按"为 0 且导数为 0"丢弃，导数排在所有丢弃之前。
 * 都能编。输入取开发板上运行的（或探针里待上板的）着色器的输出掩码。
 *
 * 顶点一侧的输出集合与片元一侧的输入集合不一致的配对（顶点程序写颜色、TEX0～7 等固定
 * 槽而片段着色器只读普通 varying，视频合成器与 D3D9 的形状）：片元键的
 * vs_fixed_varyings 让片段着色器经描述符读，两边槽号相同；两个取值各编一遍。
 * 文档：D11-TESS-DS
 */

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/nir/nir_builder.h"
#include "pan_compiler.h"
#include "pan_context.h"
#include "pan_nir.h"
#include "pan_tess.h"
#include "poly/nir/poly_nir.h"

/* 本板是 Valhall v10（细分要的计算派发链与 IDVS 绘制都在 v10 的 CSF 路径上）。
 * GPU 号与 d3d10umd 着色器单测的 TEST_GPU_ID 同值：Mali-G610（RK3588）。 */
#define TEST_ARCH 10
#define TEST_GPU_ID 0xa8670000u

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

/* 一个普通 varying 在 vary 缓冲里的槽号：固定槽在前、紧排，普通 varying 在后、
 * 按从 VAR0 起的编号排。顶点程序写输出与片段着色器用 LD_VAR_BUF 读输入都按这个
 * 算式取偏移（bifrost_compile.c 的 bi_varying_base_bytes，再除以每槽 16 字节），
 * 两边各用自己的固定槽掩码。 */
static unsigned
generic_slot(uint32_t fixed_mask, gl_varying_slot location)
{
   return util_bitcount(fixed_mask) + (unsigned)(location - VARYING_SLOT_VAR0);
}

/* 写层号的顶点程序与只读普通 varying 的片段着色器：普通 varying 的槽号两边相同。
 * vs_outputs 是顶点程序的 outputs_written，fs_inputs 是片段着色器的 inputs_read，
 * 片段着色器一侧的掩码与 panfrost_shader_compile 给片段阶段的取法相同。 */
static void
check_generic_slot_match(const char *what, uint64_t vs_outputs,
                         uint64_t fs_inputs, gl_varying_slot location)
{
   const unsigned vs_slot =
      generic_slot(pan_tess_varying_fixed_mask(vs_outputs), location);
   const unsigned fs_slot =
      generic_slot(pan_get_fixed_varying_mask(fs_inputs), location);

   CHECK(vs_slot == fs_slot,
         "%s: the vertex program writes VAR%u to slot %u, the fragment shader"
         " reads slot %u", what, (unsigned)(location - VARYING_SLOT_VAR0),
         vs_slot, fs_slot);
}

/* 一次绘制里普通 varying 的槽号，顶点程序写的与片段着色器读的相同。slot_count 是绘制
 * 取的视口槽数。两侧的掩码按 panfrost_shader_compile 的取法：按多视口的变体编时
 *（pan_viewport_multi_variant），顶点一侧补视口号的输出（panfrost_nir_init_viewport_index，
 * 已写时不变），片元一侧补视口号的输入（pan_shader.c 的 panfrost_lower_fs_viewport_scissor）。片段
 * 着色器只读普通 varying 时用 LD_VAR_BUF，按自己的掩码算偏移；读了固定槽时经描述符，
 * 描述符按顶点程序的掩码换算（panfrost_emit_varying_descriptors），与顶点一侧相同。 */
static void
check_draw_slot_match(const char *what, unsigned slot_count,
                      uint64_t vs_outputs, uint64_t fs_inputs,
                      gl_varying_slot location)
{
   const bool multi = pan_viewport_multi_variant(
      slot_count, (vs_outputs & VARYING_BIT_VIEWPORT) != 0);

   if (multi) {
      vs_outputs |= VARYING_BIT_VIEWPORT;
      fs_inputs |= VARYING_BIT_VIEWPORT;
   }

   const unsigned vs_slot =
      generic_slot(pan_tess_varying_fixed_mask(vs_outputs), location);
   const bool ld_var_buf = pan_fs_use_ld_var_buf(fs_inputs);
   const unsigned fs_slot =
      ld_var_buf ? generic_slot(pan_get_fixed_varying_mask(fs_inputs), location)
                 : vs_slot;

   CHECK(vs_slot == fs_slot,
         "%s (%u viewport slot(s), %s variant): the vertex program writes VAR%u"
         " to slot %u, the fragment shader reads slot %u through %s",
         what, slot_count, multi ? "multi-viewport" : "single-viewport",
         (unsigned)(location - VARYING_SLOT_VAR0), vs_slot, fs_slot,
         ld_var_buf ? "LD_VAR_BUF" : "attribute descriptors");
}

/* 程序里剩的 *_poly 内部指令，按名字收拢（名字取 nir_intrinsic_infos，与
 * panfrost_gs_unsupported_intrinsic 同一取法）。参数指针按使用点各发一条
 *（poly 的取数函数每次现取），所以这里核名字的集合，不核条数。 */
#define MAX_POLY_NAMES 4

struct poly_names {
   const char *name[MAX_POLY_NAMES];
   unsigned nr;
};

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
            const size_t len = strlen(name);

            if (len <= 5 || strcmp(name + len - 5, "_poly"))
               continue;

            unsigned i;
            for (i = 0; i < out->nr; i++) {
               if (!strcmp(out->name[i], name))
                  break;
            }
            if (i == out->nr) {
               CHECK(out->nr < MAX_POLY_NAMES, "more poly intrinsic names than"
                                               " expected (%s)", name);
               if (out->nr < MAX_POLY_NAMES)
                  out->name[out->nr++] = name;
            }
         }
      }
   }
}

/* 断言程序里剩的 *_poly 恰好是 want 里列的那些名字 */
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

/* 外壳：控制点阶段读自己的控制点、写自己的控制点输出，补丁级写细分因子（逐
 * 分量标量写，fxc 对因子只发 .x 写）、补丁常量与逐顶点输出。输出控制点数是参数
 *（4 个的取值来自探针 tess_cp 的 4 控制点补丁），划分置等值，其余声明字段留 0；
 * 三角域那一份在 pan_tess_poly_test.c。 */
static nir_shader *
build_tcs(const nir_shader_compiler_options *options, unsigned output_cp)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_TESS_CTRL, options,
                                                  "tess-compile-tcs");
   b.shader->info.tess.tcs_vertices_out = output_cp;
   b.shader->info.tess.spacing = TESS_SPACING_EQUAL;

   nir_def *inv = nir_load_invocation_id(&b);

   /* 控制点输入读自己那一份（poly 换成按展开调用号读前一级顶点程序的输出
    * 缓冲），并进控制点输出让它活着：poly 改写后落 tess 参数缓冲的逐顶点区。
    * 0 个输出控制点的外壳（D3D11 功能规范 22.3.19 节允许）没有控制点输出 */
   if (output_cp) {
      nir_def *cp_in = nir_load_per_vertex_input(
         &b, 4, 32, inv, nir_imm_int(&b, 0),
         .io_semantics.location = VARYING_SLOT_VAR0,
         .io_semantics.num_slots = 1);
      nir_def *x = nir_i2f32(&b, nir_iadd_imm(&b, inv, 100));
      nir_def *out = nir_vec4(&b, x, nir_channel(&b, cp_in, 0),
                              nir_channel(&b, cp_in, 1),
                              nir_channel(&b, cp_in, 2));
      nir_store_per_vertex_output(
         &b, out, inv, nir_imm_int(&b, 0),
         .io_semantics.location = VARYING_SLOT_VAR0,
         .io_semantics.num_slots = 1, .src_type = nir_type_float32);
   }

   /* 细分因子：逐分量标量写（D3D 的因子是标量 .x 写，hull/design.md 的因子排列）。
    * 值取 1～6，与槽位对上，折叠后从地址常量里逐个核落点。 */
   for (unsigned i = 0; i < 4; i++) {
      nir_store_output(&b, nir_imm_float(&b, (float)(i + 1)), nir_imm_int(&b, 0),
                       .write_mask = 0x1, .component = i,
                       .io_semantics.location = VARYING_SLOT_TESS_LEVEL_OUTER,
                       .io_semantics.num_slots = 1,
                       .src_type = nir_type_float32);
   }
   for (unsigned i = 0; i < 2; i++) {
      nir_store_output(&b, nir_imm_float(&b, (float)(i + 5)), nir_imm_int(&b, 0),
                       .write_mask = 0x1, .component = i,
                       .io_semantics.location = VARYING_SLOT_TESS_LEVEL_INNER,
                       .io_semantics.num_slots = 1,
                       .src_type = nir_type_float32);
   }

   /* 补丁常量一个（PATCH0），值用补丁号（poly 换成工作组编号）。0 个输出控制点时
    * 补丁常量阶段另读第 0 个输入控制点（D3D 的补丁常量阶段可以读 vicp），让控制点
    * 输入与 1 个以上输出控制点时一样经顶点参数缓冲读 */
   nir_def *prim = nir_i2f32(&b, nir_load_primitive_id(&b));
   if (!output_cp) {
      nir_def *cp0 = nir_load_per_vertex_input(
         &b, 1, 32, nir_imm_int(&b, 0), nir_imm_int(&b, 0),
         .io_semantics.location = VARYING_SLOT_VAR0,
         .io_semantics.num_slots = 1);
      prim = nir_fadd(&b, prim, cp0);
   }
   nir_store_output(&b, prim, nir_imm_int(&b, 0),
                    .write_mask = 0x1,
                    .io_semantics.location = VARYING_SLOT_PATCH0,
                    .io_semantics.num_slots = 1, .src_type = nir_type_float32);

   /* 从头建的程序没经过 tgsi_to_nir 的 nir_lower_uniforms_to_ubo，补上
    * panfrost_shader_compile 断言的 first_ubo_is_default_ubo（它不读 UBO；
    * panfrost_gs_lower_nir 对 poly 建的 pre-GS 同样补这一位） */
   b.shader->info.first_ubo_is_default_ubo = true;

   nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));
   return b.shader;
}

/* 地址里的常量部分。动态量（参数缓冲的载入、工作组与调用号）按 0 算，剩下的
 * 加数就是 poly 摆因子用的常量偏移（与 d3d10umd 着色器单测的 tess_addr_const_part
 * 同一取法：驱动侧参数指针降成 sysval UBO 读，动态项乘、加 0 之后只剩槽号 × 4）。 */
static int64_t
addr_const_part(nir_def *def)
{
   nir_load_const_instr *lc = nir_def_as_load_const_or_null(def);

   if (lc)
      return def->bit_size == 64 ? (int64_t)lc->value[0].u64
                                 : (int64_t)lc->value[0].u32;

   nir_alu_instr *alu = nir_def_as_alu_or_null(def);
   if (!alu)
      return 0;

   int64_t a = addr_const_part(alu->src[0].src.ssa);
   int64_t b = nir_op_infos[alu->op].num_inputs > 1
                  ? addr_const_part(alu->src[1].src.ssa)
                  : 0;

   switch (alu->op) {
   case nir_op_mov:
   case nir_op_u2u64:
   case nir_op_i2i64:
      return a;
   case nir_op_iadd:
      return a + b;
   case nir_op_isub:
      return a - b;
   case nir_op_imul:
      return a * b;
   case nir_op_ishl:
      return (int64_t)((uint64_t)a << (b & 63));
   default:
      return 0;
   }
}

/* 折叠两轮（poly 把槽号内联成一串常量运算与选择，折叠后地址里的常量偏移才读得
 * 出来；与驱动进编译前的优化一致，ShaderTestHarness.c 的 tess_lower_tcs 同法）。 */
static void
fold_addresses(nir_shader *s)
{
   for (unsigned i = 0; i < 2; i++) {
      nir_opt_algebraic(s);
      nir_opt_constant_folding(s);
      nir_opt_dce(s);
   }
}

/* 收写 tess 参数缓冲的地址槽（float 为单位，地址常量部分 / 4）与写掩码的分量数。
 * 改写后的程序里每条输出都是一条 store_global。 */
static void
collect_out_slots(nir_shader *s, int64_t *slots, unsigned *widths,
                  unsigned max, unsigned *nr)
{
   *nr = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_global)
               continue;

            CHECK(*nr < max, "more store_global than expected (%u)", max);
            if (*nr >= max)
               return;

            slots[*nr] = addr_const_part(intr->src[1].ssa) / 4;
            widths[*nr] = util_bitcount(nir_intrinsic_write_mask(intr));
            (*nr)++;
         }
      }
   }
}

static void
run_case(const nir_shader_compiler_options *options, unsigned output_cp)
{
   nir_shader *s = build_tcs(options, output_cp);
   nir_validate_shader(s, "tess compile test: TCS as built");

   /* 驱动侧编译函数的 NIR 一侧 */
   struct panfrost_tcs_layout layout = {0};
   panfrost_tcs_compile_nir(s, &layout);
   nir_validate_shader(s, "tess compile test: TCS after panfrost_tcs_compile_nir");

   CHECK(s->info.stage == MESA_SHADER_COMPUTE,
         "cp %u: stage is %s, want compute", output_cp,
         mesa_shader_stage_name(s->info.stage));
   /* 工作组宽度是声明的输出控制点数，0 个时取 1（一个调用写因子与补丁常量，
    * pan_tess.h 的 panfrost_tcs_compile_nir） */
   const unsigned want_wg = MAX2(output_cp, 1u);
   CHECK(s->info.workgroup_size[0] == want_wg,
         "cp %u: workgroup.x %u, want %u", output_cp,
         s->info.workgroup_size[0], want_wg);
   CHECK(s->info.workgroup_size[1] == 1 && s->info.workgroup_size[2] == 1,
         "cp %u: workgroup.yz = %u, %u, want 1, 1", output_cp,
         s->info.workgroup_size[1], s->info.workgroup_size[2]);

   /* 布局：逐顶点输出只有 VAR0 一个（0 个输出控制点时没有）；每补丁步长 = 6 个
    * 因子 float + 1 个补丁常量 vec4 + 每控制点 1 个 vec4（poly_tcs_out_stride 的
    * 算式，0 个输出控制点时是 24 + 16 × 补丁常量数） */
   const uint64_t want_per_vertex =
      output_cp ? BITFIELD64_BIT(VARYING_SLOT_VAR0) : 0;
   CHECK(layout.per_vertex_outputs == want_per_vertex,
         "cp %u: per_vertex_outputs 0x%" PRIx64 ", want 0x%" PRIx64, output_cp,
         layout.per_vertex_outputs, want_per_vertex);
   const unsigned want_stride = (6 + 4 + 4 * output_cp) * 4;
   CHECK(layout.output_stride == want_stride,
         "cp %u: output_stride %u, want %u", output_cp, layout.output_stride,
         want_stride);

   /* poly 内部指令：共用的驱动侧降低后，活着的是两个参数指针（vertex 与 tess，
    * 等 panfrost_nir_lower_sysvals 降成 sysval）。参数指针按使用点各发一条；
    * 顶点输出掩码那条（load_vs_outputs_poly）已落成对顶点参数缓冲的读、原指令
    * 死了，由编译进 bifrost 前的优化循环清（bi_optimize_nir）——单测在编译器
    * 那一层的位置显式清一遍再核（pan_tess_poly_test.c 同一口径） */
   nir_opt_dce(s);
   static const char *after_compile[] = {
      "load_tess_param_buffer_poly",
      "load_vertex_param_buffer_poly",
   };
   expect_poly_names(s, "TCS after panfrost_tcs_compile_nir", after_compile,
                     ARRAY_SIZE(after_compile));

   /* 因子槽落点：8 条写 tess 参数缓冲——outer 4 条（标量写）落每补丁第 0～3 个
    * float、inner 2 条落第 4、5 个、补丁常量 1 条落第 6 个、逐顶点输出（vec4）
    * 在第 6 + 4×补丁常量槽数 = 10 个 float 起。指令顺序跟程序的书写顺序
    *（控制点输出先写），所以按槽号配对，不按出现顺序。 */
   fold_addresses(s);
   int64_t slots[16];
   unsigned widths[16], nr = 0;
   collect_out_slots(s, slots, widths, ARRAY_SIZE(slots), &nr);
   const unsigned want_nr = output_cp ? 8 : 7;
   CHECK(nr == want_nr, "cp %u: %u store_global, want %u (%u per-vertex + 4"
                        " outer + 2 inner + 1 patch)",
         output_cp, nr, want_nr, want_nr - 7);

   static const int64_t want_slot[8] = {0, 1, 2, 3, 4, 5, 6, 10};
   static const unsigned want_width[8] = {1, 1, 1, 1, 1, 1, 1, 4};
   for (unsigned w = 0; w < want_nr; w++) {
      unsigned hits = 0;
      for (unsigned i = 0; i < nr; i++) {
         if (slots[i] == want_slot[w]) {
            hits++;
            CHECK(widths[i] == want_width[w],
                  "cp %u: per-patch float %" PRIi64 " is written by %u"
                  " components, want %u",
                  output_cp, slots[i], widths[i], want_width[w]);
         }
      }
      CHECK(hits == 1,
            "cp %u: per-patch float %" PRIi64 " written by %u stores, want 1"
            " (hull design's 整链 table: outer 0..3, inner 4..5, patch const"
            " 6, per-vertex after the patch constants)",
            output_cp, want_slot[w], hits);
   }
   for (unsigned i = 0; i < nr; i++) {
      bool known = false;
      for (unsigned w = 0; w < want_nr; w++)
         known = known || slots[i] == want_slot[w];
      CHECK(known, "cp %u: store lands in per-patch float %" PRIi64
                   ", outside the documented slots", output_cp, slots[i]);
   }

   /* 编译入口产物（panfrost_compile_one_variant 一套的末段）：panfrost_shader_compile
    * 对计算程序的那几步，次序相同 */
   struct panfrost_sysvals sysvals;
   pan_preprocess_nir(s, TEST_GPU_ID);
   pan_nir_lower_texture_early(s, TEST_GPU_ID);
   pan_postprocess_nir(s, TEST_GPU_ID);
   panfrost_nir_lower_sysvals(s, TEST_ARCH, &sysvals);

   CHECK(sysvals.sysval_count == 2,
         "cp %u: %u sysvals, want 2 (vertex and tess param pointers)",
         output_cp, sysvals.sysval_count);
   bool have_vertex = false, have_tess = false;
   for (unsigned i = 0; i < sysvals.sysval_count; i++) {
      have_vertex |= sysvals.sysvals[i] == PAN_SYSVAL_POLY_VERTEX_PARAMS;
      have_tess |= sysvals.sysvals[i] == PAN_SYSVAL_POLY_TESS_PARAMS;
   }
   CHECK(have_vertex && have_tess,
         "cp %u: param pointer sysvals missing (vertex %d tess %d)", output_cp,
         have_vertex, have_tess);

   /* sysval 降低只改用点不删原指令，死的 *_poly 由编译进 bifrost 前的优化循环
    * 清（bi_optimize_nir）——单测在编译器那一层的位置显式清一遍再核 */
   nir_opt_dce(s);
   expect_poly_names(s, "TCS after the sysval lowering", NULL, 0);

   struct pan_compile_inputs inputs = {
      .gpu_id = TEST_GPU_ID,
      .gpu_variant = 0,
      .pushable_ubos = BITFIELD_BIT(0),
   };
   if (sysvals.sysval_count)
      inputs.pushable_ubos |= BITFIELD_BIT(PAN_UBO_SYSVALS);
   panfrost_nir_lower_res_indices(s, &inputs);
   pan_nir_lower_texture_late(s, inputs.gpu_id);
   inputs.robust_descriptors = true;

   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;
   memset(&info, 0, sizeof(info));
   pan_shader_compile(s, &inputs, &binary, &info);

   CHECK(binary.size > 0, "cp %u: empty panfrost binary for the compute hull",
         output_cp);

   util_dynarray_fini(&binary);
   ralloc_free(s);

   printf("pan_tess_compile_test: hull with %u output control points ok:"
          " workgroup %u x 1 x 1, stride %u B, 6 factor + 1 patch + %u"
          " per-vertex slots, compiled (%u sysvals)\n",
          output_cp, want_wg, want_stride, want_nr - 7, sysvals.sysval_count);
}

/* 域：域坐标、控制点、补丁常量与因子各读一处，写位置与一个 varying。三种域各
 * 编一遍（poly 对三角域要换域坐标的 z，四边形与等值线不换），声明值取 D3D 的
 * 三种域。输出带驱动位置（base 0 的位置、base 3 的 varying），点大小挪槽的断言
 * 按它们算的槽号核。 */
static nir_shader *
build_tes(const nir_shader_compiler_options *options,
          enum tess_primitive_mode domain)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_TESS_EVAL, options,
                                                  "tess-compile-tes");
   b.shader->info.tess._primitive_mode = domain;
   b.shader->info.tess.spacing = TESS_SPACING_EQUAL;

   nir_def *tc = nir_load_tess_coord(&b);
   nir_def *cp = nir_load_per_vertex_input(
      &b, 4, 32, nir_imm_int(&b, 0), nir_imm_int(&b, 0),
      .io_semantics.location = VARYING_SLOT_VAR0, .io_semantics.num_slots = 1);
   nir_def *patch = nir_load_input(
      &b, 4, 32, nir_imm_int(&b, 0),
      .io_semantics.location = VARYING_SLOT_PATCH0, .io_semantics.num_slots = 1);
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
   nir_store_output(&b, pos, nir_imm_int(&b, 0), .base = 0,
                    .io_semantics.location = VARYING_SLOT_POS,
                    .io_semantics.num_slots = 1, .src_type = nir_type_float32);

   nir_def *vary = nir_vec4(&b, nir_channel(&b, cp, 1),
                            nir_channel(&b, cp, 2), nir_channel(&b, tc, 0),
                            nir_channel(&b, tc, 1));
   nir_store_output(&b, vary, nir_imm_int(&b, 0), .base = 3,
                    .io_semantics.location = VARYING_SLOT_VAR0,
                    .io_semantics.num_slots = 1, .src_type = nir_type_float32);

   /* 从头建的程序没经过 tgsi_to_nir 的 nir_lower_uniforms_to_ubo，补上
    * panfrost_shader_compile 断言的 first_ubo_is_default_ubo（同 build_tcs） */
   b.shader->info.first_ubo_is_default_ubo = true;

   nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));
   return b.shader;
}

struct out_store {
   gl_varying_slot location;
   int base;
   unsigned offset;
   unsigned num_slots;
   unsigned write_mask;
   nir_alu_type src_type;
};

static unsigned
collect_out_stores(nir_shader *s, struct out_store *out, unsigned max)
{
   unsigned nr = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_output)
               continue;

            CHECK(nr < max, "more store_output than expected (%u)", max);
            if (nr >= max)
               return nr;

            const nir_src *offset = nir_get_io_offset_src(intr);
            out[nr].location = nir_intrinsic_io_semantics(intr).location;
            out[nr].base = nir_intrinsic_base(intr);
            out[nr].offset = offset != NULL && nir_src_is_const(*offset)
                                ? nir_src_as_uint(*offset)
                                : 0;
            out[nr].num_slots = nir_intrinsic_io_semantics(intr).num_slots;
            out[nr].write_mask = nir_intrinsic_write_mask(intr);
            out[nr].src_type = nir_intrinsic_src_type(intr);
            nr++;
         }
      }
   }

   return nr;
}

static const char *
tes_domain_name(enum tess_primitive_mode domain)
{
   switch (domain) {
   case TESS_PRIMITIVE_TRIANGLES: return "triangle";
   case TESS_PRIMITIVE_QUADS: return "quad";
   case TESS_PRIMITIVE_ISOLINES: return "isoline";
   default: return "?";
   }
}

/* 某条 intrinsic 在程序里出现的条数 */
static unsigned
count_intrinsic(nir_shader *s, nir_intrinsic_op op)
{
   unsigned nr = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_instr_as_intrinsic(instr)->intrinsic == op)
               nr++;
         }
      }
   }

   return nr;
}

static void
run_tes_case(const nir_shader_compiler_options *options,
             enum tess_primitive_mode domain, bool point_mode,
             bool fs_reads_primid)
{
   const char *dname = tes_domain_name(domain);
   nir_shader *s = build_tes(options, domain);
   nir_validate_shader(s, "tess compile test: TES as built");

   /* 驱动侧编译函数的 NIR 一侧：点模式来自外壳声明的输出拓扑、补丁号输出开关
    * 来自像素着色器读不读 SV_PrimitiveID，都由调用方给 */
   panfrost_tes_compile_nir(s, point_mode, fs_reads_primid);
   nir_validate_shader(s, "tess compile test: TES after panfrost_tes_compile_nir");

   CHECK(s->info.stage == MESA_SHADER_VERTEX && s->info.vs.tes_poly,
         "%s %s mode%s: not a hardware vertex program (stage %s, tes_poly %d)",
         dname, point_mode ? "point" : "polygon",
         fs_reads_primid ? " with patch id" : "",
         mesa_shader_stage_name(s->info.stage), s->info.vs.tes_poly);

   /* 输出：位置与一个 varying 两个槽（像素着色器读图元编号时多一条补丁号写）；
    * 点模式下 poly 补一条点大小写，槽号要排在其它输出之后，否则与位置的槽合并
    * 时触发位宽断言（pan_nir_poly.h 的 pan_nir_move_point_size_after_outputs） */
   struct out_store stores[8];
   const unsigned nr = collect_out_stores(s, stores, ARRAY_SIZE(stores));
   unsigned non_psiz = 0, psiz = 0, max_slot = 0;
   const struct out_store *psiz_store = NULL;
   const struct out_store *primid_store = NULL;
   bool have_pos = false, have_var = false;

   for (unsigned i = 0; i < nr; i++) {
      if (stores[i].location == VARYING_SLOT_PSIZ) {
         psiz++;
         psiz_store = &stores[i];
      } else {
         non_psiz++;
         max_slot = MAX2(max_slot, (unsigned)stores[i].base + stores[i].offset);
         have_pos |= stores[i].location == VARYING_SLOT_POS;
         have_var |= stores[i].location == VARYING_SLOT_VAR0;
         if (stores[i].location == VARYING_SLOT_PRIMITIVE_ID)
            primid_store = &stores[i];
      }
   }

   const unsigned want_stores = fs_reads_primid ? 3 : 2;
   CHECK(non_psiz == want_stores && have_pos && have_var,
         "%s %s mode%s: %u non-point-size stores (position %d, varying %d),"
         " want %u",
         dname, point_mode ? "point" : "polygon",
         fs_reads_primid ? " with patch id" : "", non_psiz, have_pos, have_var,
         want_stores);
   CHECK(max_slot == (fs_reads_primid ? 4 : 3),
         "%s %s mode%s: largest output slot %u, want %u (the varying's"
         " driver location, plus the patch id store when present)",
         dname, point_mode ? "point" : "polygon",
         fs_reads_primid ? " with patch id" : "", max_slot,
         fs_reads_primid ? 4 : 3);

   /* 补丁号输出：单分量 .x、uint32、占一个槽、槽号排在位置（0）与 varying（3）
    * 之后；poly 改写之后程序里不再有 load_primitive_id——应用读的 vPrim 与
    * 补给像素着色器的那一条都落成从 tess 参数缓冲算补丁号（poly_tes_patch_id，
    * 逐实例从 0 起算） */
   if (fs_reads_primid) {
      CHECK(primid_store != NULL,
            "%s %s mode: no patch id output for a fragment shader reading"
            " SV_PrimitiveID", dname, point_mode ? "point" : "polygon");
      if (primid_store) {
         CHECK(primid_store->base == 4,
               "%s %s mode: patch id store in slot %d, want 4 (after"
               " position 0 and the varying 3)",
               dname, point_mode ? "point" : "polygon", primid_store->base);
         CHECK(primid_store->write_mask == 0x1 && primid_store->num_slots == 1,
               "%s %s mode: patch id store writes mask 0x%x over %u slots,"
               " want .x of one slot",
               dname, point_mode ? "point" : "polygon",
               primid_store->write_mask, primid_store->num_slots);
         CHECK(primid_store->src_type == nir_type_uint32,
               "%s %s mode: patch id store source type %u, want uint32",
               dname, point_mode ? "point" : "polygon",
               (unsigned)primid_store->src_type);
      }
   } else {
      CHECK(primid_store == NULL,
            "%s %s mode: unexpected patch id output without a fragment shader"
            " reading SV_PrimitiveID", dname, point_mode ? "point" : "polygon");
   }
   CHECK(count_intrinsic(s, nir_intrinsic_load_primitive_id) == 0,
         "%s %s mode%s: %u load_primitive_id left after the poly rewrite"
         " (the app read and the patch id output both get the patch number)",
         dname, point_mode ? "point" : "polygon",
         fs_reads_primid ? " with patch id" : "",
         count_intrinsic(s, nir_intrinsic_load_primitive_id));

   if (point_mode) {
      CHECK(psiz == 1, "%s point mode: %u point-size stores, want 1", dname,
            psiz);
      if (psiz_store) {
         CHECK(psiz_store->base == (int)max_slot + 1,
               "%s point mode: point-size store in slot %d, want %u (after the"
               " existing outputs)",
               dname, psiz_store->base, max_slot + 1);
         CHECK(psiz_store->num_slots == 1,
               "%s point mode: point-size store covers %u slots, want 1", dname,
               psiz_store->num_slots);
         CHECK(psiz_store->src_type == nir_type_float32,
               "%s point mode: point-size store source type %u, want float32",
               dname, (unsigned)psiz_store->src_type);
      }
   } else {
      CHECK(psiz == 0, "%s polygon mode: %u point-size stores, want 0", dname,
            psiz);
   }

   /* 硬件变体里 poly 只留 tess 参数指针一条（其余 *_poly 指令只在几何着色器
    * 各段出现；顶点参数与顶点输出掩码是外壳才读的） */
   static const char *after_compile[] = {"load_tess_param_buffer_poly"};
   nir_opt_dce(s);
   expect_poly_names(s, "TES after panfrost_tes_compile_nir", after_compile,
                     ARRAY_SIZE(after_compile));

   /* 图形阶段的预处理与后处理：驱动入口在做完 poly 改写之后补（图形阶段不像
    * 计算程序那样由 panfrost_shader_compile 代劳） */
   struct panfrost_sysvals sysvals;
   pan_preprocess_nir(s, TEST_GPU_ID);
   pan_nir_lower_texture_early(s, TEST_GPU_ID);
   pan_postprocess_nir(s, TEST_GPU_ID);
   panfrost_nir_lower_sysvals(s, TEST_ARCH, &sysvals);

   /* sysval：域自己只读 tess 参数缓冲的指针；另外两条是 nir_lower_viewport_transform
    * 给所有顶点程序加的视口缩放与偏移（图形阶段的后处理，计算程序没有） */
   unsigned tess_sysvals = 0, viewport_sysvals = 0, other_sysvals = 0;
   for (unsigned i = 0; i < sysvals.sysval_count; i++) {
      if (sysvals.sysvals[i] == PAN_SYSVAL_POLY_TESS_PARAMS)
         tess_sysvals++;
      else if (sysvals.sysvals[i] == PAN_SYSVAL_VIEWPORT_SCALE ||
               sysvals.sysvals[i] == PAN_SYSVAL_VIEWPORT_OFFSET)
         viewport_sysvals++;
      else
         other_sysvals++;
   }
   CHECK(tess_sysvals == 1,
         "%s %s mode: %u tess param pointer sysvals, want 1", dname,
         point_mode ? "point" : "polygon", tess_sysvals);
   CHECK(viewport_sysvals == 2 && other_sysvals == 0,
         "%s %s mode: %u viewport and %u other sysvals, want 2 and 0 (the"
         " graphics postprocess adds the viewport pair)",
         dname, point_mode ? "point" : "polygon", viewport_sysvals,
         other_sysvals);

   nir_opt_dce(s);
   expect_poly_names(s, "TES after the sysval lowering", NULL, 0);

   struct pan_compile_inputs inputs = {
      .gpu_id = TEST_GPU_ID,
      .gpu_variant = 0,
      .pushable_ubos = BITFIELD_BIT(0),
   };
   if (sysvals.sysval_count)
      inputs.pushable_ubos |= BITFIELD_BIT(PAN_UBO_SYSVALS);
   panfrost_nir_lower_res_indices(s, &inputs);
   pan_nir_lower_texture_late(s, inputs.gpu_id);
   inputs.robust_descriptors = true;

   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;
   memset(&info, 0, sizeof(info));
   pan_shader_compile(s, &inputs, &binary, &info);

   CHECK(binary.size > 0, "%s %s mode: empty panfrost binary for the hardware"
                          " domain variant",
         dname, point_mode ? "point" : "polygon");
   CHECK(info.vs.idvs, "%s %s mode: the domain variant was not compiled as IDVS",
         dname, point_mode ? "point" : "polygon");

   util_dynarray_fini(&binary);
   ralloc_free(s);

   printf("pan_tess_compile_test: domain (%s, %s mode%s) ok: %u stores, %s"
          " point-size slot, %u sysvals, compiled as IDVS\n",
          dname, point_mode ? "point" : "polygon",
          fs_reads_primid ? ", patch id output" : "", nr,
          point_mode ? "relocated" : "no", sysvals.sysval_count);
}

/* 域的软件变体：细分接几何着色器与流输出时用，输出先进顶点输出缓冲。三种域各
 * 一遍（poly 对三种域的域坐标处理不同，软件变体同样要走这三支）。 */
static void
run_tes_sw_case(const nir_shader_compiler_options *options,
                enum tess_primitive_mode domain)
{
   const char *dname = tes_domain_name(domain);
   nir_shader *s = build_tes(options, domain);
   nir_validate_shader(s, "tess compile test: TES software variant as built");

   panfrost_tes_sw_compile_nir(s);
   nir_validate_shader(s, "tess compile test: TES after panfrost_tes_sw_compile_nir");

   /* 软件变体按非 IDVS 的顶点程序编、由计算作业派发：不复用硬件变体的 tes_poly */
   CHECK(s->info.stage == MESA_SHADER_VERTEX && !s->info.vs.tes_poly,
         "%s software variant: stage %s, tes_poly %d, want a plain vertex"
         " program",
         dname, mesa_shader_stage_name(s->info.stage), s->info.vs.tes_poly);

   /* 输出全部为写顶点输出缓冲：没有 store_output，位置与 varying 各一条
    * store_global */
   struct out_store stores[8];
   const unsigned nr_stores = collect_out_stores(s, stores, ARRAY_SIZE(stores));
   const unsigned nr_globals = count_intrinsic(s, nir_intrinsic_store_global);
   CHECK(nr_stores == 0, "%s software variant: %u store_output left, want 0"
                         " (the outputs go to the vertex output buffer)",
         dname, nr_stores);
   CHECK(nr_globals == 2, "%s software variant: %u store_global, want 2"
                          " (position and varying)",
         dname, nr_globals);

   /* 行号取全局调用号（poly 在阶段不是顶点时这么选），越界线程判断取原始顶点号
    * （网格取自顶点参数缓冲）——两者都在，说明改写与判断各就各位 */
   CHECK(count_intrinsic(s, nir_intrinsic_load_global_invocation_id) > 0,
         "%s software variant: no global invocation id read, want the output row"
         " taken from the dispatch position",
         dname);
   CHECK(count_intrinsic(s, nir_intrinsic_load_raw_vertex_id_pan) > 0,
         "%s software variant: no raw vertex id read, want the out-of-range"
         " thread guard",
         dname);

   /* poly 内部指令：活着的是两个参数指针（tess 与 vertex）；点大小写不在这一份里
    * （poly 只在 to_hw_vs 时补），所以没有 PSIZ 的输出写可核 */
   nir_opt_dce(s);
   static const char *after_compile[] = {
      "load_tess_param_buffer_poly",
      "load_vertex_param_buffer_poly",
   };
   expect_poly_names(s, "TES software variant after panfrost_tes_sw_compile_nir",
                     after_compile, ARRAY_SIZE(after_compile));

   /* 图形阶段的预处理与后处理，次序与 panfrost_tes_compile_sw 相同 */
   struct panfrost_sysvals sysvals;
   pan_preprocess_nir(s, TEST_GPU_ID);
   pan_nir_lower_texture_early(s, TEST_GPU_ID);
   pan_postprocess_nir(s, TEST_GPU_ID);
   panfrost_nir_lower_sysvals(s, TEST_ARCH, &sysvals);

   unsigned tess_sysvals = 0, vertex_sysvals = 0, other_sysvals = 0;
   for (unsigned i = 0; i < sysvals.sysval_count; i++) {
      if (sysvals.sysvals[i] == PAN_SYSVAL_POLY_TESS_PARAMS)
         tess_sysvals++;
      else if (sysvals.sysvals[i] == PAN_SYSVAL_POLY_VERTEX_PARAMS)
         vertex_sysvals++;
      else
         other_sysvals++;
   }
   CHECK(tess_sysvals == 1 && vertex_sysvals == 1,
         "%s software variant: %u tess and %u vertex param pointer sysvals,"
         " want 1 and 1 (the outputs go to the vertex output buffer, whose"
         " inputs the guard reads)",
         dname, tess_sysvals, vertex_sysvals);
   /* 输出已经是全局写，后处理里的视口变换（nir_lower_viewport_transform）只认
    * store_output，对这一份不起作用：位置保持裁剪空间原值，视口变换由几何链的
    * rast 段做。因此没有视口缩放与偏移两条 sysval */
   CHECK(other_sysvals == 0,
         "%s software variant: %u other sysvals, want 0 (no viewport pair: the"
         " outputs are global stores, the viewport transform belongs to the"
         " geometry chain)",
         dname, other_sysvals);

   nir_opt_dce(s);
   expect_poly_names(s, "TES software variant after the sysval lowering",
                     NULL, 0);

   struct pan_compile_inputs inputs = {
      .gpu_id = TEST_GPU_ID,
      .gpu_variant = 0,
      .pushable_ubos = BITFIELD_BIT(0),
      /* 键 sw_before_gs / sw_before_tcs 在 panfrost_shader_compile 里的唯一作用 */
      .no_idvs = true,
   };
   if (sysvals.sysval_count)
      inputs.pushable_ubos |= BITFIELD_BIT(PAN_UBO_SYSVALS);
   panfrost_nir_lower_res_indices(s, &inputs);
   pan_nir_lower_texture_late(s, inputs.gpu_id);
   inputs.robust_descriptors = true;

   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;
   memset(&info, 0, sizeof(info));
   pan_shader_compile(s, &inputs, &binary, &info);

   CHECK(binary.size > 0, "%s software variant: empty panfrost binary", dname);
   CHECK(!info.vs.idvs, "%s software variant: compiled as IDVS, want the"
                        " non-IDVS software form",
         dname);

   util_dynarray_fini(&binary);
   ralloc_free(s);

   printf("pan_tess_compile_test: domain (%s) software variant ok: %u"
          " store_global, %u sysvals, compiled without IDVS\n",
          dname, nr_globals, sysvals.sysval_count);
}

/* 阶段之间按寄存器号对接（D3D11 功能规范 4.4.3）。前端把带系统值的输出寄存器
 * 另写一份到 GENERIC[r]（VARYING_SLOT_VAR0 + r，d3d10umd 的 output_mirror_value），
 * 驱动按像素着色器读不读 v<r> 留或删（panfrost_vs_key_mirror_strip 与
 * panfrost_nir_strip_register_mirrors）。
 *
 * 开发板实测（探针 tess_raster，参照设备 WARP）：域把 SV_Position 写在 o0、TU/TV/TW
 * 写在 o1.xyz，像素着色器把 v0.xy 当普通输入读，参照图在 (0,0) 读到 R=0x00、
 * G=0xfb，即 v0 拿到的是 o0 的位置值。前端于是给域加一条 VAR0 的另写份，像素读
 * v0 时留下；另输入不读 v0 的像素着色器，这一份被删掉，VAR1 原样留着。 */
static nir_shader *
build_tes_mirror_shader(const nir_shader_compiler_options *options)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_TESS_EVAL, options,
                                                   "tess-compile-tes-mirror");
   b.shader->info.tess._primitive_mode = TESS_PRIMITIVE_QUADS;
   b.shader->info.tess.spacing = TESS_SPACING_EQUAL;

   nir_def *tc = nir_load_tess_coord(&b);
   nir_def *pos =
      nir_vec4(&b, nir_channel(&b, tc, 0), nir_channel(&b, tc, 1),
               nir_imm_float(&b, 0.0f), nir_imm_float(&b, 1.0f));
   nir_store_output(&b, pos, nir_imm_int(&b, 0), .base = 0,
                    .io_semantics.location = VARYING_SLOT_POS,
                    .io_semantics.num_slots = 1, .src_type = nir_type_float32);

   nir_def *vary =
      nir_vec3(&b, nir_channel(&b, tc, 0), nir_channel(&b, tc, 1),
               nir_imm_float(&b, 0.0f));
   nir_store_output(&b, vary, nir_imm_int(&b, 0), .base = 1,
                    .io_semantics.location = VARYING_SLOT_VAR1,
                    .io_semantics.num_slots = 1, .src_type = nir_type_float32);

   /* 前端的另写份：同一个位置值写到 GENERIC[0]，驱动位置排在全部声明之后。 */
   nir_store_output(&b, pos, nir_imm_int(&b, 0), .base = 2,
                    .io_semantics.location = VARYING_SLOT_VAR0,
                    .io_semantics.num_slots = 1, .src_type = nir_type_float32);

   b.shader->info.first_ubo_is_default_ubo = true;
   nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));
   return b.shader;
}

static void
run_tes_register_mirror_case(const nir_shader_compiler_options *options)
{
   /* 前端交的另写表：寄存器 0（位置）。像素一侧的两种：读 v0（tess_raster 的像素
    * 着色器）与只读 v1。 */
   struct panfrost_uncompiled_shader domain, fs_reads_v0, fs_reads_v1;
   memset(&domain, 0, sizeof(domain));
   memset(&fs_reads_v0, 0, sizeof(fs_reads_v0));
   memset(&fs_reads_v1, 0, sizeof(fs_reads_v1));
   domain.register_mirrors = 0x1;
   fs_reads_v0.generic_inputs_read = 0x1;
   fs_reads_v1.generic_inputs_read = 0x2;

   CHECK(panfrost_vs_key_mirror_strip(&domain, &fs_reads_v0) == 0,
         "register mirror case: the pixel shader reads v0, nothing may be"
         " dropped (got 0x%x)", panfrost_vs_key_mirror_strip(&domain,
                                                             &fs_reads_v0));
   CHECK(panfrost_vs_key_mirror_strip(&domain, &fs_reads_v1) == 0x1,
         "register mirror case: the pixel shader does not read v0, the mirror"
         " must be dropped (got 0x%x)",
         panfrost_vs_key_mirror_strip(&domain, &fs_reads_v1));
   CHECK(panfrost_vs_key_mirror_strip(&domain, NULL) == 0x1,
         "register mirror case: no pixel shader bound, the mirror must be"
         " dropped");
   CHECK(panfrost_vs_key_mirror_strip(NULL, &fs_reads_v0) == 0,
         "register mirror case: no producer");

   for (unsigned k = 0; k < 2; k++) {
      const uint32_t strip = panfrost_vs_key_mirror_strip(
         &domain, k == 0 ? &fs_reads_v0 : &fs_reads_v1);
      nir_shader *s = build_tes_mirror_shader(options);

      panfrost_tes_compile_nir(s, false, false);
      const bool progress = panfrost_nir_strip_register_mirrors(s, strip);
      nir_validate_shader(s, "tess compile test: TES after the mirror strip");

      struct out_store stores[8];
      const unsigned nr = collect_out_stores(s, stores, ARRAY_SIZE(stores));
      bool have_pos = false, have_var0 = false;
      unsigned var0_mask = 0, var1_mask = 0;

      for (unsigned i = 0; i < nr; i++) {
         have_pos |= stores[i].location == VARYING_SLOT_POS;
         if (stores[i].location == VARYING_SLOT_VAR0) {
            have_var0 = true;
            var0_mask = stores[i].write_mask;
         }
         if (stores[i].location == VARYING_SLOT_VAR1)
            var1_mask = stores[i].write_mask;
      }

      CHECK(have_pos, "register mirror case %u: the position store disappeared",
            k);
      CHECK(var1_mask == 0x7,
            "register mirror case %u: VAR1 write mask 0x%x, want 0x7 (the"
            " domain's own outputs are never touched)", k, var1_mask);
      if (k == 0) {
         CHECK(!progress && have_var0 && var0_mask == 0xf,
               "register mirror case 0: the mirror read by v0 must stay"
               " (present %d, mask 0x%x, progress %d)", have_var0, var0_mask,
               progress);
         CHECK(s->info.outputs_written & BITFIELD64_BIT(VARYING_SLOT_VAR0),
               "register mirror case 0: outputs_written lost VAR0");
      } else {
         CHECK(progress && !have_var0,
               "register mirror case 1: the unread mirror must be dropped"
               " (present %d, progress %d)", have_var0, progress);
         CHECK(!(s->info.outputs_written & BITFIELD64_BIT(VARYING_SLOT_VAR0)),
               "register mirror case 1: outputs_written 0x%llx still has VAR0",
               (unsigned long long)s->info.outputs_written);
      }

      ralloc_free(s);
   }
   printf("pan_tess_compile_test: register mirrors kept for a reader, dropped"
          " otherwise ok\n");
}

/* 开发板判据的布局：域的 o0 是 SV_ClipDistance、o1 是 SV_Position，前端两个寄存器都
 * 另写（register_mirrors = 0x3：GENERIC[0] 是裁剪距离的值，GENERIC[1] 是位置的
 * 值，d3d10umd 的 ShaderTGSI_test 的 mirror_clip_o0_pos_o1 核前端一侧）。像素着色器
 * 把 v0 当普通输入读时，VAR0 留下、VAR1 删去，裁剪距离与位置本身不动。 */
static nir_shader *
build_tes_clip_mirror_shader(const nir_shader_compiler_options *options)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_TESS_EVAL, options,
                                                   "tess-compile-tes-clip-mirror");
   b.shader->info.tess._primitive_mode = TESS_PRIMITIVE_QUADS;
   b.shader->info.tess.spacing = TESS_SPACING_EQUAL;
   b.shader->info.clip_distance_array_size = 4;

   nir_def *tc = nir_load_tess_coord(&b);
   nir_def *clip =
      nir_vec4(&b, nir_channel(&b, tc, 0), nir_channel(&b, tc, 1),
               nir_imm_float(&b, 0.5f), nir_imm_float(&b, 0.25f));
   nir_def *pos =
      nir_vec4(&b, nir_channel(&b, tc, 1), nir_channel(&b, tc, 0),
               nir_imm_float(&b, 0.0f), nir_imm_float(&b, 1.0f));

   nir_store_output(&b, clip, nir_imm_int(&b, 0), .base = 0,
                    .io_semantics.location = VARYING_SLOT_CLIP_DIST0,
                    .io_semantics.num_slots = 1, .src_type = nir_type_float32);
   nir_store_output(&b, pos, nir_imm_int(&b, 0), .base = 1,
                    .io_semantics.location = VARYING_SLOT_POS,
                    .io_semantics.num_slots = 1, .src_type = nir_type_float32);
   /* 前端的两份另写份，驱动位置排在全部声明之后 */
   nir_store_output(&b, clip, nir_imm_int(&b, 0), .base = 2,
                    .io_semantics.location = VARYING_SLOT_VAR0,
                    .io_semantics.num_slots = 1, .src_type = nir_type_float32);
   nir_store_output(&b, pos, nir_imm_int(&b, 0), .base = 3,
                    .io_semantics.location = VARYING_SLOT_VAR1,
                    .io_semantics.num_slots = 1, .src_type = nir_type_float32);

   b.shader->info.first_ubo_is_default_ubo = true;
   nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));
   return b.shader;
}

static void
run_tes_clip_mirror_case(const nir_shader_compiler_options *options)
{
   struct panfrost_uncompiled_shader domain, fs;
   memset(&domain, 0, sizeof(domain));
   memset(&fs, 0, sizeof(fs));
   domain.register_mirrors = 0x3;
   fs.generic_inputs_read = 0x1;

   const uint32_t strip = panfrost_vs_key_mirror_strip(&domain, &fs);
   CHECK(strip == 0x2,
         "clip mirror case: strip 0x%x, want 0x2 (v0 is read, v1 is not)",
         strip);

   nir_shader *s = build_tes_clip_mirror_shader(options);
   panfrost_tes_compile_nir(s, false, false);
   const bool progress = panfrost_nir_strip_register_mirrors(s, strip);
   nir_validate_shader(s, "tess compile test: TES after the clip mirror strip");

   struct out_store stores[8];
   const unsigned nr = collect_out_stores(s, stores, ARRAY_SIZE(stores));
   unsigned pos_mask = 0, clip_mask = 0, var0_mask = 0, var1_mask = 0;

   for (unsigned i = 0; i < nr; i++) {
      if (stores[i].location == VARYING_SLOT_POS)
         pos_mask |= stores[i].write_mask;
      else if (stores[i].location == VARYING_SLOT_CLIP_DIST0)
         clip_mask |= stores[i].write_mask;
      else if (stores[i].location == VARYING_SLOT_VAR0)
         var0_mask |= stores[i].write_mask;
      else if (stores[i].location == VARYING_SLOT_VAR1)
         var1_mask |= stores[i].write_mask;
   }

   CHECK(progress && pos_mask == 0xf && clip_mask == 0xf && var0_mask == 0xf &&
            var1_mask == 0,
         "clip mirror case: progress %d, masks POS 0x%x CLIP_DIST0 0x%x VAR0 "
         "0x%x VAR1 0x%x, want 1, 0xf 0xf 0xf 0", progress, pos_mask,
         clip_mask, var0_mask, var1_mask);
   CHECK((s->info.outputs_written & BITFIELD64_BIT(VARYING_SLOT_VAR0)) &&
            !(s->info.outputs_written & BITFIELD64_BIT(VARYING_SLOT_VAR1)) &&
            (s->info.outputs_written & BITFIELD64_BIT(VARYING_SLOT_CLIP_DIST0)),
         "clip mirror case: outputs_written 0x%llx, want VAR0 and CLIP_DIST0 "
         "without VAR1", (unsigned long long)s->info.outputs_written);

   ralloc_free(s);
   printf("pan_tess_compile_test: clip distance in o0 and position in o1:"
          " VAR0 kept for v0, VAR1 dropped, CLIP_DIST0 untouched ok\n");
}

/* 域自己写通用寄存器 0、SV_Position 排在后面的寄存器（DirectX SDK SubD11 的
 * BezierEvalDS 与 SmoothPS，取 SubD11.hlsl 的 DS_OUTPUT 与 PS_INPUT）：域输出
 * o0 POSITION.xyz、o1 NORMAL.xyz、o2 TEXCOORD.xy、o3 TANGENT.xyz、o4 BITANGENT.xyz、
 * o5 SV_Position；像素输入 v0～v4 与之逐个同号、不读 SV_Position。d3d10umd 把
 * o0～o4 落成 VAR0～VAR4、o5 落成位置，像素 v0～v4 同样落成 VAR0～VAR4，两边按
 * 寄存器号本来已经对上。前端给 o5 的位置另写一份 VAR5（寄存器 5），像素不读 v5，
 * 驱动删掉它。
 *
 * 程序里不能有两条写同一个 VAR 的输出、驱动位置不同：编译时
 * pan_nir_collect_varyings 断言 "slots[location].index == index" 失败，进程以
 * 0xC0000409 结束（开发板曾见于按"像素读 v0"另写位置的旧做法）。本用例整条编过
 * v10，核 VAR0 只有域自己那一条写、VAR5 被删、产物的 varying 表里 VAR0～VAR4 各
 * 一项。 */
static void
run_tes_domain_owns_register0_case(const nir_shader_compiler_options *options)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_TESS_EVAL, options,
                                                   "tess-compile-tes-own-v0");
   b.shader->info.tess._primitive_mode = TESS_PRIMITIVE_QUADS;
   b.shader->info.tess.spacing = TESS_SPACING_EQUAL;

   /* o0～o4 的分量数取开发板这一对着色器的签名；驱动位置按 d3d10umd 的声明次序
    *（o0～o4 先声明，o5 的 SV_Position 最后），即 VAR0～VAR4 为 0～4、位置为 5。 */
   static const unsigned ds_comps[] = {3, 3, 2, 3, 3};
   nir_def *tc = nir_load_tess_coord(&b);

   for (unsigned r = 0; r < ARRAY_SIZE(ds_comps); r++) {
      nir_def *v = nir_vec4(&b, nir_channel(&b, tc, 0), nir_channel(&b, tc, 1),
                            nir_imm_float(&b, (float)r), nir_imm_float(&b, 1.0f));
      nir_store_output(&b, nir_trim_vector(&b, v, ds_comps[r]),
                       nir_imm_int(&b, 0), .base = r,
                       .io_semantics.location = VARYING_SLOT_VAR0 + r,
                       .io_semantics.num_slots = 1,
                       .src_type = nir_type_float32);
   }

   nir_def *pos =
      nir_vec4(&b, nir_channel(&b, tc, 0), nir_channel(&b, tc, 1),
               nir_imm_float(&b, 0.5f), nir_imm_float(&b, 1.0f));
   nir_store_output(&b, pos, nir_imm_int(&b, 0), .base = ARRAY_SIZE(ds_comps),
                    .io_semantics.location = VARYING_SLOT_POS,
                    .io_semantics.num_slots = 1, .src_type = nir_type_float32);
   /* 前端给 o5（SV_Position）的另写份 VAR5。 */
   nir_store_output(&b, pos, nir_imm_int(&b, 0),
                    .base = ARRAY_SIZE(ds_comps) + 1,
                    .io_semantics.location = VARYING_SLOT_VAR5,
                    .io_semantics.num_slots = 1, .src_type = nir_type_float32);

   b.shader->info.first_ubo_is_default_ubo = true;
   nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));

   nir_shader *s = b.shader;

   /* 另写表：寄存器 5；像素读 v0～v4（开发板日志里像素从 VAR0 起读 5 个通用输入）。 */
   struct panfrost_uncompiled_shader domain, fs;
   memset(&domain, 0, sizeof(domain));
   memset(&fs, 0, sizeof(fs));
   domain.register_mirrors = BITFIELD_BIT(5);
   fs.generic_inputs_read = BITFIELD_MASK(5);
   const uint32_t strip = panfrost_vs_key_mirror_strip(&domain, &fs);
   CHECK(strip == BITFIELD_BIT(5),
         "domain owns register 0 case: strip mask 0x%x, want 0x20", strip);

   panfrost_tes_compile_nir(s, false, false);
   (void)panfrost_nir_strip_register_mirrors(s, strip);
   nir_validate_shader(s, "tess compile test: TES that owns register 0");

   struct out_store stores[8];
   const unsigned nr = collect_out_stores(s, stores, ARRAY_SIZE(stores));
   unsigned var0_stores = 0, var5_stores = 0;
   for (unsigned i = 0; i < nr; i++) {
      var0_stores += stores[i].location == VARYING_SLOT_VAR0;
      var5_stores += stores[i].location == VARYING_SLOT_VAR5;
   }
   CHECK(var0_stores == 1,
         "domain owns register 0 case: %u VAR0 stores, want only the"
         " domain's own one", var0_stores);
   CHECK(var5_stores == 0,
         "domain owns register 0 case: %u VAR5 stores, want the unread mirror"
         " dropped", var5_stores);

   /* 整条编过 v10：图形阶段的预处理与后处理同 run_tes_case；pan_shader_compile 里
    * 的 pan_nir_collect_varyings 就是开发板断言的位置。 */
   struct panfrost_sysvals sysvals;
   pan_preprocess_nir(s, TEST_GPU_ID);
   pan_nir_lower_texture_early(s, TEST_GPU_ID);
   pan_postprocess_nir(s, TEST_GPU_ID);
   panfrost_nir_lower_sysvals(s, TEST_ARCH, &sysvals);

   struct pan_compile_inputs inputs = {
      .gpu_id = TEST_GPU_ID,
      .gpu_variant = 0,
      .pushable_ubos = BITFIELD_BIT(0),
   };
   if (sysvals.sysval_count)
      inputs.pushable_ubos |= BITFIELD_BIT(PAN_UBO_SYSVALS);
   panfrost_nir_lower_res_indices(s, &inputs);
   pan_nir_lower_texture_late(s, inputs.gpu_id);
   inputs.robust_descriptors = true;

   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;
   memset(&info, 0, sizeof(info));
   pan_shader_compile(s, &inputs, &binary, &info);

   CHECK(binary.size > 0,
         "domain owns register 0 case: empty panfrost binary");

   /* varying 表按驱动位置排：VAR0～VAR4 各一项，没有第二个 VAR0。 */
   unsigned seen[ARRAY_SIZE(ds_comps)] = {0};
   for (unsigned i = 0; i < info.varyings.output_count; i++) {
      const unsigned loc = info.varyings.output[i].location;
      if (loc >= VARYING_SLOT_VAR0 &&
          loc < VARYING_SLOT_VAR0 + ARRAY_SIZE(ds_comps))
         seen[loc - VARYING_SLOT_VAR0]++;
   }
   for (unsigned r = 0; r < ARRAY_SIZE(ds_comps); r++) {
      CHECK(seen[r] == 1,
            "domain owns register 0 case: VAR%u appears %u times in the"
            " compiled varying table, want 1", r, seen[r]);
   }

   util_dynarray_fini(&binary);
   ralloc_free(s);
   printf("pan_tess_compile_test: domain that writes its own generic register 0"
          " ok: strip 0x%x, %u stores, VAR0..VAR%u once each, compiled\n",
          strip, nr, (unsigned)ARRAY_SIZE(ds_comps) - 1);
}

/* 某个位置的 varying 读（load_input 与 load_interpolated_input）在程序里的条数 */
static unsigned
count_input_loads(nir_shader *s, gl_varying_slot location)
{
   unsigned nr = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if ((intr->intrinsic == nir_intrinsic_load_input ||
                 intr->intrinsic == nir_intrinsic_load_interpolated_input) &&
                nir_intrinsic_io_semantics(intr).location == location)
               nr++;
         }
      }
   }

   return nr;
}

/* 读层号的像素着色器（pan_tess.h 的 panfrost_nir_lower_fs_layer_input）。形状取探针
 * opt_rtidx_psread 的像素着色器：v1 的颜色（VAR1，透视插值）与 v2.x 的层号
 *（SV_RenderTargetArrayIndex，tgsi_to_nir 落成 VARYING_SLOT_LAYER 的平面读，分量 0），
 * 输出 (颜色.x, 颜色.y, (40 + 13 × 层号) / 255, 1)。前一阶段是几何链的 rast 段，
 * 输出掩码 rast_outputs 取开发板上运行的 opt_rtidx_* 的 rast 段（位置、VAR1、层号；
 * opt_rtidx_psread 用同一个几何着色器）。
 *
 * 层号不在 vary 缓冲里：改写后片段着色器一条层号的 varying 读都不剩、改读层号原值的
 * 副本（PAN_LAYER_COPY_SLOT），输入里只有副本一个固定槽，不用 LD_VAR_BUF、经描述符读；
 * 片段着色器读层号时 rast 段按键的 fs_reads_layer 写副本（panfrost_nir_store_layer_copy），
 * 两侧的固定槽掩码都只有副本，VAR1 的槽号相同。读帧缓冲描述符给的层号（load_layer_id）
 * 时越界的层号读到夹过的 0，下面的副本读断言失败。 */
static void
run_fs_layer_case(const nir_shader_compiler_options *options,
                  uint64_t rast_outputs)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT, options,
                                                  "tess-compile-fs-layer");

   nir_def *bary =
      nir_load_barycentric_pixel(&b, 32, .interp_mode = INTERP_MODE_SMOOTH);
   nir_def *col = nir_load_interpolated_input(
      &b, 4, 32, bary, nir_imm_int(&b, 0), .base = 0,
      .io_semantics.location = VARYING_SLOT_VAR1, .io_semantics.num_slots = 1,
      .dest_type = nir_type_float32);
   nir_def *layer = nir_load_input(
      &b, 1, 32, nir_imm_int(&b, 0), .base = 1,
      .io_semantics.location = VARYING_SLOT_LAYER, .io_semantics.num_slots = 1,
      .dest_type = nir_type_float32);
   nir_def *blue = nir_fmul_imm(
      &b, nir_u2f32(&b, nir_iadd_imm(&b, nir_imul_imm(&b, layer, 13), 40)),
      1.0 / 255.0);
   nir_def *color = nir_vec4(&b, nir_channel(&b, col, 0), nir_channel(&b, col, 1),
                             blue, nir_imm_float(&b, 1.0f));
   nir_store_output(&b, color, nir_imm_int(&b, 0), .base = 0,
                    .io_semantics.location = FRAG_RESULT_DATA0,
                    .io_semantics.num_slots = 1, .src_type = nir_type_float32);

   /* 同 build_tcs：从头建的程序补 first_ubo_is_default_ubo */
   b.shader->info.first_ubo_is_default_ubo = true;
   nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));

   nir_shader *s = b.shader;
   CHECK(s->info.inputs_read & VARYING_BIT_LAYER,
         "fs layer case: the fragment shader as built does not read the layer");

   /* 驱动的次序：建状态时的预处理与后处理，编变体时先改写层号读、再算固定槽 */
   pan_preprocess_nir(s, TEST_GPU_ID);
   pan_postprocess_nir(s, TEST_GPU_ID);
   panfrost_nir_lower_fs_layer_input(s);
   nir_validate_shader(s, "tess compile test: FS after the layer input lowering");

   const uint32_t fixed = pan_get_fixed_varying_mask(s->info.inputs_read);
   const uint32_t copy_bit = BITFIELD_BIT(PAN_LAYER_COPY_SLOT);
   /* 片段着色器读层号，rast 段按键写副本（panfrost_fs_reads_layer 与驱动同一判断） */
   const uint64_t rast_with_copy =
      rast_outputs | BITFIELD64_BIT(PAN_LAYER_COPY_SLOT);
   const uint32_t rast_fixed = pan_tess_varying_fixed_mask(rast_with_copy);
   const bool ld_var_buf = pan_fs_use_ld_var_buf(s->info.inputs_read);
   const unsigned rast_slot = generic_slot(rast_fixed, VARYING_SLOT_VAR1);
   const unsigned fs_slot =
      ld_var_buf ? generic_slot(fixed, VARYING_SLOT_VAR1) : rast_slot;

   CHECK(count_input_loads(s, VARYING_SLOT_LAYER) == 0,
         "fs layer case: %u layer reads from the varying buffer left, want 0",
         count_input_loads(s, VARYING_SLOT_LAYER));
   CHECK(count_input_loads(s, PAN_LAYER_COPY_SLOT) == 1,
         "fs layer case: %u reads of the layer copy, want 1 (the frame"
         " descriptor's layer is clamped, an out-of-range layer must read the"
         " written value)", count_input_loads(s, PAN_LAYER_COPY_SLOT));
   CHECK(count_intrinsic(s, nir_intrinsic_load_layer_id) == 0,
         "fs layer case: %u load_layer_id, want 0",
         count_intrinsic(s, nir_intrinsic_load_layer_id));
   CHECK(fixed == copy_bit && rast_fixed == copy_bit,
         "fs layer case: fixed varying masks fragment 0x%x, rast 0x%x, want"
         " 0x%x (only the layer copy)", fixed, rast_fixed, copy_bit);
   CHECK(!ld_var_buf,
         "fs layer case: inputs 0x%" PRIx64 " use LD_VAR_BUF, want attribute"
         " descriptors (the copy is a fixed slot)", s->info.inputs_read);
   CHECK(rast_slot == fs_slot,
         "fs layer case: the rast program writes VAR1 to slot %u, the fragment"
         " shader reads slot %u", rast_slot, fs_slot);

   /* 产物能编：副本按平面读的整数 varying */
   struct panfrost_sysvals sysvals;
   panfrost_nir_lower_sysvals(s, TEST_ARCH, &sysvals);

   struct pan_compile_inputs inputs = {
      .gpu_id = TEST_GPU_ID,
      .gpu_variant = 0,
      .pushable_ubos = BITFIELD_BIT(0),
      .fixed_varying_mask = fixed,
   };
   if (sysvals.sysval_count)
      inputs.pushable_ubos |= BITFIELD_BIT(PAN_UBO_SYSVALS);
   panfrost_nir_lower_res_indices(s, &inputs);
   pan_nir_lower_texture_late(s, inputs.gpu_id);
   inputs.valhall.use_ld_var_buf = pan_fs_use_ld_var_buf(s->info.inputs_read);
   inputs.robust_descriptors = true;

   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;
   memset(&info, 0, sizeof(info));
   pan_shader_compile(s, &inputs, &binary, &info);

   CHECK(binary.size > 0, "fs layer case: empty panfrost binary");
   CHECK(info.varyings.fixed_varyings == copy_bit,
         "fs layer case: the compiled fixed varyings are 0x%x, want 0x%x",
         info.varyings.fixed_varyings, copy_bit);

   util_dynarray_fini(&binary);
   ralloc_free(s);
   printf("pan_tess_compile_test: fragment shader reading the layer ok: reads the"
          " layer copy, fixed mask 0x%x on both sides, VAR1 in slot %u, compiled\n",
          copy_bit, fs_slot);
}

/* 写或不写层号的顶点程序在片段着色器读层号时的两步（pan_tess.h）：
 * panfrost_nir_store_layer_copy 把原值另写到副本的槽，panfrost_nir_clamp_layer_output
 * 把位置流里的层号按帧缓冲层数夹取。形状取探针 opt_rtidx_psread 与 opt_vprt_oor 的
 * 顶点着色器：位置、VAR1 的颜色、层号取实例号（opt_vprt_oor 写 4、0xffffffff 与 257）。
 * writes_layer 为假时是 opt_vpidx_one 一类不写层号的顶点程序配读层号的片段着色器：
 * 副本写常量 0（没有阶段写层号时层号为 0）。 */
static void
run_vs_layer_case(const nir_shader_compiler_options *options, bool writes_layer)
{
   const char *what = writes_layer ? "vs layer case" : "vs no-layer case";
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_VERTEX, options,
                                                  "tess-compile-vs-layer");

   nir_def *iid = nir_load_instance_id(&b);
   nir_def *pos = nir_vec4(&b, nir_imm_float(&b, -1.0f), nir_imm_float(&b, 3.0f),
                           nir_imm_float(&b, 0.0f), nir_imm_float(&b, 1.0f));
   nir_store_output(&b, pos, nir_imm_int(&b, 0), .base = 0,
                    .io_semantics.location = VARYING_SLOT_POS,
                    .io_semantics.num_slots = 1, .src_type = nir_type_float32);
   nir_def *col = nir_vec4(&b, nir_u2f32(&b, iid), nir_imm_float(&b, 0.5f),
                           nir_imm_float(&b, 0.25f), nir_imm_float(&b, 1.0f));
   nir_store_output(&b, col, nir_imm_int(&b, 0), .base = 1,
                    .io_semantics.location = VARYING_SLOT_VAR1,
                    .io_semantics.num_slots = 1, .src_type = nir_type_float32);
   if (writes_layer) {
      nir_store_output(&b, iid, nir_imm_int(&b, 0), .base = 2,
                       .io_semantics.location = VARYING_SLOT_LAYER,
                       .io_semantics.num_slots = 1, .src_type = nir_type_uint32);
   }

   b.shader->info.first_ubo_is_default_ubo = true;
   nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));
   nir_shader *s = b.shader;

   /* 驱动的次序：建状态时的预处理与后处理；编变体时先写副本、再算固定槽，系统值降低
    * 之后夹层号（pan_shader.c 的 panfrost_shader_compile） */
   pan_preprocess_nir(s, TEST_GPU_ID);
   pan_postprocess_nir(s, TEST_GPU_ID);
   panfrost_nir_store_layer_copy(s);
   nir_validate_shader(s, "tess compile test: VS after the layer copy");

   const uint32_t copy_bit = BITFIELD_BIT(PAN_LAYER_COPY_SLOT);
   const uint32_t fixed = pan_tess_varying_fixed_mask(s->info.outputs_written);
   CHECK(fixed == copy_bit,
         "%s: the vertex program's fixed varying mask is 0x%x, want 0x%x (only"
         " the layer copy; the layer itself goes to the position stream)",
         what, fixed, copy_bit);

   struct panfrost_sysvals sysvals;
   panfrost_nir_lower_sysvals(s, TEST_ARCH, &sysvals);
   const unsigned count_slot = sysvals.sysval_count;
   const bool clamped = panfrost_nir_clamp_layer_output(
      s, PAN_UBO_SYSVALS, count_slot * PAN_SYSVAL_UBO_STRIDE);
   if (clamped)
      sysvals.sysvals[sysvals.sysval_count++] = PAN_SYSVAL_LAYER_COUNT;
   nir_validate_shader(s, "tess compile test: VS after the layer clamp");

   CHECK(clamped == writes_layer,
         "%s: layer clamp %s, want %s", what, clamped ? "applied" : "skipped",
         writes_layer ? "applied" : "skipped");

   /* 每条输出写的来源：层号写的是 bcsel（越界换 0），副本写的是 bcsel 夹取之前的原值
    *（bcsel 的第二个源，同一个 SSA 值），不写层号时是常量 0 */
   unsigned layer_stores = 0, copy_stores = 0;
   nir_alu_instr *layer_bcsel = NULL;
   nir_intrinsic_instr *copy_store = NULL;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_output)
               continue;

            const gl_varying_slot loc = nir_intrinsic_io_semantics(intr).location;
            nir_instr *src = nir_def_instr(intr->src[0].ssa);

            if (loc == VARYING_SLOT_LAYER) {
               layer_stores++;
               if (src->type == nir_instr_type_alu &&
                   nir_instr_as_alu(src)->op == nir_op_bcsel)
                  layer_bcsel = nir_instr_as_alu(src);
            } else if (loc == PAN_LAYER_COPY_SLOT) {
               copy_stores++;
               copy_store = intr;
            }
         }
      }
   }

   const bool copy_is_raw =
      copy_store != NULL &&
      (writes_layer ? layer_bcsel != NULL &&
                         layer_bcsel->src[1].src.ssa == copy_store->src[0].ssa
                    : nir_src_is_const(copy_store->src[0]) &&
                         nir_src_as_uint(copy_store->src[0]) == 0);
   const bool layer_is_bcsel = layer_bcsel != NULL;

   CHECK(layer_stores == (writes_layer ? 1u : 0u),
         "%s: %u layer stores, want %u", what, layer_stores, writes_layer ? 1 : 0);
   CHECK(!writes_layer || layer_is_bcsel,
         "%s: the layer store is not clamped to 0 when out of range", what);
   CHECK(copy_stores == 1 && copy_is_raw,
         "%s: %u layer copy stores (raw value %d), want one carrying %s", what,
         copy_stores, copy_is_raw,
         writes_layer ? "the written layer before clamping" : "0");

   struct pan_compile_inputs inputs = {
      .gpu_id = TEST_GPU_ID,
      .gpu_variant = 0,
      .pushable_ubos = BITFIELD_BIT(0) | BITFIELD_BIT(PAN_UBO_SYSVALS),
      .fixed_varying_mask = fixed,
   };
   panfrost_nir_lower_res_indices(s, &inputs);
   pan_nir_lower_texture_late(s, inputs.gpu_id);
   inputs.robust_descriptors = true;

   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;
   memset(&info, 0, sizeof(info));
   pan_shader_compile(s, &inputs, &binary, &info);

   CHECK(binary.size > 0, "%s: empty panfrost binary", what);
   CHECK(info.vs.idvs, "%s: not compiled as IDVS", what);

   util_dynarray_fini(&binary);
   ralloc_free(s);
   printf("pan_tess_compile_test: %s ok: layer copy in fixed mask 0x%x, %s,"
          " compiled as IDVS\n",
          what, fixed, writes_layer ? "layer clamped by the layer count sysval"
                                    : "copy is 0");
}

/* 写裁剪距离的顶点程序与只读普通 varying 的片段着色器：片段着色器按插值后的裁剪
 * 距离丢弃（pan_context.h 的 pan_fs_clip_plane_enable 给出半空间，nir_lower_clip_fs
 * 编进去），读了裁剪距离的固定槽，经描述符读普通 varying，与顶点程序的槽号相同。
 * written 是顶点程序写的裁剪距离个数，rast_enable 是光栅状态的 clip_plane_enable。 */
static void
check_clip_slot_match(const char *what, unsigned slot_count, uint64_t vs_outputs,
                      unsigned written, unsigned rast_enable, uint64_t fs_inputs,
                      gl_varying_slot location)
{
   const unsigned enable = pan_fs_clip_plane_enable(rast_enable, written);

   if (enable & 0x0f)
      fs_inputs |= BITFIELD64_BIT(VARYING_SLOT_CLIP_DIST0);
   if (enable & 0xf0)
      fs_inputs |= BITFIELD64_BIT(VARYING_SLOT_CLIP_DIST1);

   check_draw_slot_match(what, slot_count, vs_outputs, fs_inputs, location);
}

/* 读两个普通 varying 的像素着色器（探针 opt_clipdist、opt_vpidx_one 的 opt_ps_ab）
 * 编进裁剪距离的丢弃：两个裁剪距离（opt_clipdist 写 float2 的 SV_ClipDistance0，
 * d3d10umd 按分量计成 2 个）。核读裁剪距离的固定槽、不用 LD_VAR_BUF、能编。 */
static void
run_fs_clip_case(const nir_shader_compiler_options *options)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT, options,
                                                  "tess-compile-fs-clip");

   nir_def *bary =
      nir_load_barycentric_pixel(&b, 32, .interp_mode = INTERP_MODE_SMOOTH);
   nir_def *a = nir_load_interpolated_input(
      &b, 4, 32, bary, nir_imm_int(&b, 0), .base = 0,
      .io_semantics.location = VARYING_SLOT_VAR1, .io_semantics.num_slots = 1,
      .dest_type = nir_type_float32);
   nir_def *c = nir_load_interpolated_input(
      &b, 4, 32, bary, nir_imm_int(&b, 0), .base = 1,
      .io_semantics.location = VARYING_SLOT_VAR2, .io_semantics.num_slots = 1,
      .dest_type = nir_type_float32);
   nir_def *color = nir_vec4(&b, nir_channel(&b, a, 0), nir_channel(&b, c, 1),
                             nir_channel(&b, a, 2), nir_imm_float(&b, 1.0f));
   nir_store_output(&b, color, nir_imm_int(&b, 0), .base = 0,
                    .io_semantics.location = FRAG_RESULT_DATA0,
                    .io_semantics.num_slots = 1, .src_type = nir_type_float32);

   b.shader->info.first_ubo_is_default_ubo = true;
   nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));
   nir_shader *s = b.shader;

   pan_preprocess_nir(s, TEST_GPU_ID);
   pan_postprocess_nir(s, TEST_GPU_ID);

   /* D3D11 的光栅状态不打开位（d3d10umd 填 0），顶点程序写 2 个裁剪距离 */
   const unsigned enable = pan_fs_clip_plane_enable(0, 2);
   CHECK(enable == 0x3, "fs clip case: clip plane enable 0x%x, want 0x3", enable);
   nir_lower_clip_fs(s, enable, false, true);
   nir_recompute_io_bases(s, nir_var_shader_in);
   nir_validate_shader(s, "tess compile test: FS after the clip lowering");

   const uint32_t fixed = pan_get_fixed_varying_mask(s->info.inputs_read);
   CHECK(fixed == BITFIELD_BIT(VARYING_SLOT_CLIP_DIST0),
         "fs clip case: the fragment shader's fixed varying mask is 0x%x, want"
         " the first clip distance slot", fixed);
   CHECK(!pan_fs_use_ld_var_buf(s->info.inputs_read),
         "fs clip case: inputs 0x%" PRIx64 " use LD_VAR_BUF", s->info.inputs_read);
   CHECK(s->info.fs.uses_discard, "fs clip case: no discard compiled in");

   struct panfrost_sysvals sysvals;
   panfrost_nir_lower_sysvals(s, TEST_ARCH, &sysvals);

   struct pan_compile_inputs inputs = {
      .gpu_id = TEST_GPU_ID,
      .gpu_variant = 0,
      .pushable_ubos = BITFIELD_BIT(0),
      .fixed_varying_mask = fixed,
   };
   if (sysvals.sysval_count)
      inputs.pushable_ubos |= BITFIELD_BIT(PAN_UBO_SYSVALS);
   panfrost_nir_lower_res_indices(s, &inputs);
   pan_nir_lower_texture_late(s, inputs.gpu_id);
   inputs.valhall.use_ld_var_buf = pan_fs_use_ld_var_buf(s->info.inputs_read);
   inputs.robust_descriptors = true;

   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;
   memset(&info, 0, sizeof(info));
   pan_shader_compile(s, &inputs, &binary, &info);

   CHECK(binary.size > 0, "fs clip case: empty panfrost binary");
   CHECK(info.varyings.fixed_varyings == BITFIELD_BIT(VARYING_SLOT_CLIP_DIST0),
         "fs clip case: the compiled fixed varyings are 0x%x",
         info.varyings.fixed_varyings);

   util_dynarray_fini(&binary);
   ralloc_free(s);
   printf("pan_tess_compile_test: fragment shader with clip distance discard ok:"
          " reads the clip distance slot through attribute descriptors, compiled\n");
}

/* 常量折叠到底：剔除距离插值量的写在折叠之后是常量，按值核 */
static void
fold_constants(nir_shader *s)
{
   bool progress;

   do {
      progress = false;
      progress |= nir_opt_copy_prop(s);
      progress |= nir_opt_constant_folding(s);
      progress |= nir_opt_algebraic(s);
      progress |= nir_opt_dce(s);
   } while (progress);
}

/* 写剔除距离的顶点程序（pan_tess.h 的 panfrost_nir_store_cull_inside）：每个剔除距离的
 * "在内"插值量（不小于 0 为 1.0，否则 0.0，NaN 为 0.0）写进 PAN_CULL_INSIDE_SLOT0 起的
 * 固定槽，一个槽一条分量从 0 起的写。dist 是 CLIP_DIST0/1 两个槽的 8 个分量（合并编号：
 * 裁剪距离在前），clip、cull 是两个个数，want 是期望的 cull 个插值量。形状：
 *   - 探针 opt_culldist 的顶点着色器（fxc：dcl_output_siv o3.x, clip_distance 与
 *     o3.yz, cull_distance）：1 个裁剪距离、2 个剔除距离，实例 0 的 0 号顶点 (+1, -3)；
 *   - 剔除距离跨两个槽：2 个裁剪距离、4 个剔除距离，取 0.0、-0.0、NaN 与 -1；
 *   - 只有剔除距离：0 个裁剪距离、6 个剔除距离，占两个插值量槽。 */
static void
run_vs_cull_case(const nir_shader_compiler_options *options, const char *what,
                 const float dist[8], unsigned clip, unsigned cull,
                 const float want[8])
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_VERTEX, options,
                                                  "tess-compile-vs-cull");
   const unsigned used = clip + cull;

   nir_def *pos = nir_vec4(&b, nir_imm_float(&b, -1.0f), nir_imm_float(&b, 3.0f),
                           nir_imm_float(&b, 0.0f), nir_imm_float(&b, 1.0f));
   nir_store_output(&b, pos, nir_imm_int(&b, 0), .base = 0,
                    .io_semantics.location = VARYING_SLOT_POS,
                    .io_semantics.num_slots = 1, .src_type = nir_type_float32);
   nir_store_output(&b, pos, nir_imm_int(&b, 0), .base = 1,
                    .io_semantics.location = VARYING_SLOT_VAR1,
                    .io_semantics.num_slots = 1, .src_type = nir_type_float32);
   for (unsigned slot = 0; slot < DIV_ROUND_UP(used, 4); slot++) {
      nir_def *v = nir_vec4(&b, nir_imm_float(&b, dist[slot * 4 + 0]),
                            nir_imm_float(&b, dist[slot * 4 + 1]),
                            nir_imm_float(&b, dist[slot * 4 + 2]),
                            nir_imm_float(&b, dist[slot * 4 + 3]));
      nir_store_output(&b, v, nir_imm_int(&b, 0), .base = 2 + slot,
                       .write_mask = BITFIELD_MASK(MIN2(used - 4 * slot, 4)),
                       .io_semantics.location = VARYING_SLOT_CLIP_DIST0 + slot,
                       .io_semantics.num_slots = 1, .src_type = nir_type_float32);
   }

   b.shader->info.first_ubo_is_default_ubo = true;
   nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));
   b.shader->info.clip_distance_array_size = clip;
   b.shader->info.cull_distance_array_size = cull;
   nir_shader *s = b.shader;

   pan_preprocess_nir(s, TEST_GPU_ID);
   pan_postprocess_nir(s, TEST_GPU_ID);

   const unsigned count = pan_cull_inside_count(clip, cull);
   CHECK(count == cull, "%s: %u cull distances counted, want %u", what, count,
         cull);
   const bool changed = panfrost_nir_store_cull_inside(s, clip, count);
   nir_validate_shader(s, "tess compile test: VS after the cull inside stores");
   CHECK(changed, "%s: no cull inside store added", what);

   const uint64_t inside = pan_cull_inside_bits(count);
   CHECK((s->info.outputs_written & inside) == inside,
         "%s: outputs 0x%" PRIx64 " miss the cull inside slots 0x%" PRIx64, what,
         s->info.outputs_written, inside);

   fold_constants(s);
   nir_validate_shader(s, "tess compile test: VS after folding");

   unsigned stores[PAN_CULL_INSIDE_SLOTS] = {0};

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_output)
               continue;

            const gl_varying_slot loc = nir_intrinsic_io_semantics(intr).location;
            if (loc < PAN_CULL_INSIDE_SLOT0 ||
                loc >= PAN_CULL_INSIDE_SLOT0 + PAN_CULL_INSIDE_SLOTS)
               continue;

            const unsigned k = loc - PAN_CULL_INSIDE_SLOT0;
            const unsigned mask = BITFIELD_MASK(MIN2(count - 4 * k, 4));

            stores[k]++;
            CHECK(nir_intrinsic_component(intr) == 0 &&
                     nir_intrinsic_write_mask(intr) == mask,
                  "%s: cull inside slot %u stored at component %u mask 0x%x,"
                  " want component 0 mask 0x%x",
                  what, k, nir_intrinsic_component(intr),
                  nir_intrinsic_write_mask(intr), mask);

            u_foreach_bit(c, mask) {
               nir_scalar sc = nir_scalar_resolved(intr->src[0].ssa, c);
               const unsigned i = 4 * k + c;

               CHECK(nir_scalar_is_const(sc) &&
                        nir_scalar_as_float(sc) == want[i],
                     "%s: cull distance %u (%g) gives inside %g, want %g", what,
                     i, dist[clip + i],
                     nir_scalar_is_const(sc) ? nir_scalar_as_float(sc) : -99.0,
                     want[i]);
            }
         }
      }
   }

   for (unsigned k = 0; k < DIV_ROUND_UP(count, 4); k++)
      CHECK(stores[k] == 1, "%s: %u stores to cull inside slot %u, want 1", what,
            stores[k], k);

   const uint32_t fixed = pan_tess_varying_fixed_mask(s->info.outputs_written);
   const uint32_t want_fixed =
      (uint32_t)inside |
      (uint32_t)BITFIELD64_RANGE(VARYING_SLOT_CLIP_DIST0, DIV_ROUND_UP(used, 4));
   CHECK(fixed == want_fixed,
         "%s: the vertex program's fixed varying mask is 0x%x, want 0x%x", what,
         fixed, want_fixed);

   struct panfrost_sysvals sysvals;
   panfrost_nir_lower_sysvals(s, TEST_ARCH, &sysvals);

   struct pan_compile_inputs inputs = {
      .gpu_id = TEST_GPU_ID,
      .gpu_variant = 0,
      .pushable_ubos = BITFIELD_BIT(0) | BITFIELD_BIT(PAN_UBO_SYSVALS),
      .fixed_varying_mask = fixed,
   };
   panfrost_nir_lower_res_indices(s, &inputs);
   pan_nir_lower_texture_late(s, inputs.gpu_id);
   inputs.robust_descriptors = true;

   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;
   memset(&info, 0, sizeof(info));
   pan_shader_compile(s, &inputs, &binary, &info);

   CHECK(binary.size > 0, "%s: empty panfrost binary", what);
   CHECK(info.vs.idvs, "%s: not compiled as IDVS", what);

   util_dynarray_fini(&binary);
   ralloc_free(s);
   printf("pan_tess_compile_test: %s ok: %u cull inside value(s) in fixed mask"
          " 0x%x, compiled as IDVS\n",
          what, count, fixed);
}

/* 按剔除距离丢弃整个图元的片段着色器（pan_tess.h 的 panfrost_nir_lower_fs_cull）：探针
 * opt_culldist 的像素着色器 opt_ps_ab 读两个普通 varying，片元键有 1 个裁剪距离
 *（clip_plane_enable 0x1）与 2 个剔除距离。核读剔除插值量的固定槽、每个剔除距离一对
 * 导数、导数在所有丢弃之前、不用 LD_VAR_BUF、能编。 */
static void
run_fs_cull_case(const nir_shader_compiler_options *options)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT, options,
                                                  "tess-compile-fs-cull");

   nir_def *bary =
      nir_load_barycentric_pixel(&b, 32, .interp_mode = INTERP_MODE_SMOOTH);
   nir_def *a = nir_load_interpolated_input(
      &b, 4, 32, bary, nir_imm_int(&b, 0), .base = 0,
      .io_semantics.location = VARYING_SLOT_VAR1, .io_semantics.num_slots = 1,
      .dest_type = nir_type_float32);
   nir_def *c = nir_load_interpolated_input(
      &b, 4, 32, bary, nir_imm_int(&b, 0), .base = 1,
      .io_semantics.location = VARYING_SLOT_VAR2, .io_semantics.num_slots = 1,
      .dest_type = nir_type_float32);
   nir_def *color = nir_vec4(&b, nir_channel(&b, a, 0), nir_channel(&b, c, 1),
                             nir_channel(&b, a, 2), nir_imm_float(&b, 1.0f));
   nir_store_output(&b, color, nir_imm_int(&b, 0), .base = 0,
                    .io_semantics.location = FRAG_RESULT_DATA0,
                    .io_semantics.num_slots = 1, .src_type = nir_type_float32);

   b.shader->info.first_ubo_is_default_ubo = true;
   nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));
   nir_shader *s = b.shader;

   pan_preprocess_nir(s, TEST_GPU_ID);
   pan_postprocess_nir(s, TEST_GPU_ID);

   /* 驱动的次序（panfrost_shader_compile）：裁剪距离的丢弃先编，剔除距离的一段后编、
    * 插在程序最前面 */
   nir_lower_clip_fs(s, pan_fs_clip_plane_enable(0, 1), false, true);
   nir_recompute_io_bases(s, nir_var_shader_in);
   const unsigned count = pan_cull_inside_count(1, 2);
   CHECK(panfrost_nir_lower_fs_cull(s, count), "fs cull case: nothing compiled in");
   nir_validate_shader(s, "tess compile test: FS after the cull lowering");

   const uint32_t fixed = pan_get_fixed_varying_mask(s->info.inputs_read);
   const uint32_t want_fixed = BITFIELD_BIT(VARYING_SLOT_CLIP_DIST0) |
                               BITFIELD_BIT(PAN_CULL_INSIDE_SLOT0);
   CHECK(fixed == want_fixed,
         "fs cull case: the fragment shader's fixed varying mask is 0x%x, want"
         " 0x%x", fixed, want_fixed);
   CHECK(!pan_fs_use_ld_var_buf(s->info.inputs_read),
         "fs cull case: inputs 0x%" PRIx64 " use LD_VAR_BUF", s->info.inputs_read);
   CHECK(s->info.fs.uses_discard, "fs cull case: no discard compiled in");

   /* 程序次序：插值量读与两对导数在第一条丢弃之前 */
   unsigned inside_loads = 0, ddx = 0, ddy = 0, discards = 0;
   unsigned deriv_after_discard = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            switch (intr->intrinsic) {
            case nir_intrinsic_load_interpolated_input:
               if (nir_intrinsic_io_semantics(intr).location ==
                   PAN_CULL_INSIDE_SLOT0)
                  inside_loads++;
               break;
            case nir_intrinsic_ddx:
            case nir_intrinsic_ddx_fine:
            case nir_intrinsic_ddx_coarse:
               ddx++;
               deriv_after_discard += discards != 0;
               break;
            case nir_intrinsic_ddy:
            case nir_intrinsic_ddy_fine:
            case nir_intrinsic_ddy_coarse:
               ddy++;
               deriv_after_discard += discards != 0;
               break;
            case nir_intrinsic_terminate_if:
            case nir_intrinsic_demote_if:
               discards++;
               break;
            default:
               break;
            }
         }
      }
   }

   CHECK(inside_loads == 1 && ddx == count && ddy == count,
         "fs cull case: %u cull inside load(s), %u ddx, %u ddy; want 1, %u, %u",
         inside_loads, ddx, ddy, count, count);
   CHECK(discards == 2 && deriv_after_discard == 0,
         "fs cull case: %u discard(s), %u derivative(s) after a discard; want 2"
         " discards (cull, clip) and every derivative before them",
         discards, deriv_after_discard);

   struct panfrost_sysvals sysvals;
   panfrost_nir_lower_sysvals(s, TEST_ARCH, &sysvals);

   struct pan_compile_inputs inputs = {
      .gpu_id = TEST_GPU_ID,
      .gpu_variant = 0,
      .pushable_ubos = BITFIELD_BIT(0),
      .fixed_varying_mask = fixed,
   };
   if (sysvals.sysval_count)
      inputs.pushable_ubos |= BITFIELD_BIT(PAN_UBO_SYSVALS);
   panfrost_nir_lower_res_indices(s, &inputs);
   pan_nir_lower_texture_late(s, inputs.gpu_id);
   inputs.valhall.use_ld_var_buf = pan_fs_use_ld_var_buf(s->info.inputs_read);
   inputs.robust_descriptors = true;

   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;
   memset(&info, 0, sizeof(info));
   pan_shader_compile(s, &inputs, &binary, &info);

   CHECK(binary.size > 0, "fs cull case: empty panfrost binary");
   CHECK(info.varyings.fixed_varyings == want_fixed,
         "fs cull case: the compiled fixed varyings are 0x%x, want 0x%x",
         info.varyings.fixed_varyings, want_fixed);

   util_dynarray_fini(&binary);
   ralloc_free(s);
   printf("pan_tess_compile_test: fragment shader with cull distance discard ok:"
          " reads the cull inside slot, derivatives before every discard,"
          " compiled\n");
}

/* 顶点一侧的输出集合与片元一侧的输入集合不一致的一次绘制：片段着色器读的每个 varying，
 * 读的槽号与顶点程序写的槽号相同。vs_outputs 是光栅化前最后一个阶段的 outputs_written，
 * fs_inputs 是片段着色器的 inputs_read。取法与驱动相同：片元键的 vs_fixed_varyings
 *（pan_fs_vs_fixed_varyings）定 LD_VAR_BUF 的取舍（pan_fs_use_ld_var_buf_linked）；用
 * LD_VAR_BUF 时读偏移按片段着色器自己的掩码算（generic_slot，编译器的算式），不用时经
 * 描述符、按顶点程序的掩码算（pan_varying_buffer_slot，panfrost_emit_varying_descriptors
 * 的取法）。顶点程序没写的输入不核：读到的内容没有定义。want_ld_var_buf 是期望的取舍。 */
static void
check_linked_slot_match(const char *what, unsigned arch, uint64_t vs_outputs,
                        uint64_t fs_inputs, bool want_ld_var_buf)
{
   const uint32_t vs_mask = pan_tess_varying_fixed_mask(vs_outputs);
   const bool key_bit = pan_fs_vs_fixed_varyings(arch, vs_outputs);
   const bool ld_var_buf = pan_fs_use_ld_var_buf_linked(fs_inputs, key_bit);
   const uint64_t in_vary_buffer = ~(uint64_t)(VARYING_BIT_POS | VARYING_BIT_PSIZ |
                                               VARYING_BIT_PRIMITIVE_ID |
                                               VARYING_BIT_LAYER);

   CHECK(ld_var_buf == want_ld_var_buf,
         "%s: the fragment shader %s LD_VAR_BUF (key bit %d), want %s", what,
         ld_var_buf ? "uses" : "does not use", key_bit,
         want_ld_var_buf ? "LD_VAR_BUF" : "attribute descriptors");

   u_foreach_bit64(location, fs_inputs & vs_outputs & in_vary_buffer) {
      const unsigned vs_slot = pan_varying_buffer_slot(vs_mask, location);
      unsigned fs_slot;

      if (!ld_var_buf) {
         fs_slot = pan_varying_buffer_slot(vs_mask, location);
      } else if (location >= VARYING_SLOT_VAR0) {
         fs_slot = generic_slot(pan_get_fixed_varying_mask(fs_inputs), location);
      } else {
         CHECK(false, "%s: fixed slot %u read through LD_VAR_BUF", what,
               (unsigned)location);
         continue;
      }

      CHECK(vs_slot == fs_slot,
            "%s: the vertex program writes varying slot %u to buffer slot %u,"
            " the fragment shader reads buffer slot %u through %s", what,
            (unsigned)location, vs_slot, fs_slot,
            ld_var_buf ? "LD_VAR_BUF" : "attribute descriptors");
   }
}

/* 只读 VAR0 的片段着色器（视频合成器的颜色矩阵着色器、D3D9 只读一个非颜色非纹理坐标
 * 输入的像素着色器的形状）按片元键 vs_fixed_varyings 的两个取值各编一遍：都能编，
 * 两份二进制不同（一份 LD_VAR_BUF，一份经描述符的 LD_VAR），固定槽掩码都是 0。 */
static size_t
compile_generic_only_fs(const nir_shader_compiler_options *options,
                        bool vs_fixed_varyings, uint8_t **binary_out)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT, options,
                                                  "tess-compile-fs-linked");
   nir_def *bary = nir_load_barycentric_pixel(&b, 32, .interp_mode = INTERP_MODE_SMOOTH);
   nir_def *tc = nir_load_interpolated_input(
      &b, 4, 32, bary, nir_imm_int(&b, 0), .base = 0,
      .io_semantics.location = VARYING_SLOT_VAR0, .io_semantics.num_slots = 1,
      .dest_type = nir_type_float32);
   nir_store_output(&b, tc, nir_imm_int(&b, 0), .base = 0,
                    .io_semantics.location = FRAG_RESULT_DATA0,
                    .io_semantics.num_slots = 1, .src_type = nir_type_float32);

   b.shader->info.first_ubo_is_default_ubo = true;
   nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));
   nir_shader *s = b.shader;

   pan_preprocess_nir(s, TEST_GPU_ID);
   pan_postprocess_nir(s, TEST_GPU_ID);

   struct panfrost_sysvals sysvals;
   panfrost_nir_lower_sysvals(s, TEST_ARCH, &sysvals);

   struct pan_compile_inputs inputs = {
      .gpu_id = TEST_GPU_ID,
      .gpu_variant = 0,
      .pushable_ubos = BITFIELD_BIT(0),
      .fixed_varying_mask = pan_get_fixed_varying_mask(s->info.inputs_read),
   };
   if (sysvals.sysval_count)
      inputs.pushable_ubos |= BITFIELD_BIT(PAN_UBO_SYSVALS);
   panfrost_nir_lower_res_indices(s, &inputs);
   pan_nir_lower_texture_late(s, inputs.gpu_id);
   inputs.valhall.use_ld_var_buf =
      pan_fs_use_ld_var_buf_linked(s->info.inputs_read, vs_fixed_varyings);
   inputs.robust_descriptors = true;

   CHECK(inputs.fixed_varying_mask == 0,
         "linked fs case: the fragment shader's fixed varying mask is 0x%x",
         inputs.fixed_varying_mask);
   CHECK(inputs.valhall.use_ld_var_buf == !vs_fixed_varyings,
         "linked fs case: key bit %d gives LD_VAR_BUF %d", vs_fixed_varyings,
         inputs.valhall.use_ld_var_buf);

   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;
   memset(&info, 0, sizeof(info));
   pan_shader_compile(s, &inputs, &binary, &info);

   CHECK(binary.size > 0, "linked fs case: empty panfrost binary (key bit %d)",
         vs_fixed_varyings);
   CHECK(info.varyings.input_count == 1 && info.varyings.fixed_varyings == 0,
         "linked fs case: compiled inputs %u general, fixed 0x%x; want 1 and 0",
         info.varyings.input_count, info.varyings.fixed_varyings);

   const size_t size = binary.size;
   *binary_out = malloc(size ? size : 1);
   if (size)
      memcpy(*binary_out, binary.data, size);
   util_dynarray_fini(&binary);
   ralloc_free(s);
   return size;
}

static void
run_linked_varying_cases(const nir_shader_compiler_options *options)
{
   const uint64_t pos = BITFIELD64_BIT(VARYING_SLOT_POS);
   const uint64_t col0 = BITFIELD64_BIT(VARYING_SLOT_COL0);
   const uint64_t bfc0 = BITFIELD64_BIT(VARYING_SLOT_BFC0);
   const uint64_t tex0 = BITFIELD64_BIT(VARYING_SLOT_TEX0);
   const uint64_t tex7 = BITFIELD64_BIT(VARYING_SLOT_TEX7);
#define VAR(n) BITFIELD64_BIT(VARYING_SLOT_VAR0 + (n))

   /* 视频合成器（vl_compositor_gfx.c）：顶点着色器写顶点颜色与三组取样坐标；颜色矩阵
    * 着色器只读 VAR0，隔行的只读 VAR1 与 VAR2，带颜色的两项都读。 */
   const uint64_t vl_vs = pos | col0 | VAR(0) | VAR(1) | VAR(2);

   check_linked_slot_match("vl video buffer", TEST_ARCH, vl_vs, VAR(0), false);
   check_linked_slot_match("vl weave", TEST_ARCH, vl_vs, VAR(1) | VAR(2), false);
   check_linked_slot_match("vl rgba", TEST_ARCH, vl_vs, col0 | VAR(0), false);

   /* 对照：不看顶点一侧时（片元键没有这一位），只读 VAR0 的片段着色器用 LD_VAR_BUF
    * 读第 0 槽，顶点程序把 VAR0 写在第 1 槽，第 0 槽是顶点颜色。 */
   uint64_t vl_fs = VAR(0);

   CHECK(pan_fs_use_ld_var_buf(vl_fs) &&
            generic_slot(pan_get_fixed_varying_mask(vl_fs), VARYING_SLOT_VAR0) == 0 &&
            pan_varying_buffer_slot(pan_tess_varying_fixed_mask(vl_vs),
                                    VARYING_SLOT_VAR0) == 1 &&
            pan_varying_buffer_slot(pan_tess_varying_fixed_mask(vl_vs),
                                    VARYING_SLOT_COL0) == 0,
         "the unlinked layout of the video compositor pair changed: the control"
         " for the linked cases no longer shows the one-slot difference");

   /* D3D9（D3D9NineShader.c 的语义映射）：COLOR0 是 COL0，TEXCOORD0～7 是 TEX0～7，
    * COLOR1 是 VAR8，雾是 VAR16，法线是 VAR21。顶点着色器写得多、像素着色器读得少。 */
   const uint64_t d9_vs = pos | col0 | tex0 | VAR(8) | VAR(16);
   const uint64_t d9_vs_sm3 = pos | tex0 | tex7 | VAR(21);

   check_linked_slot_match("d3d9 fog only", TEST_ARCH, d9_vs, VAR(16), false);
   check_linked_slot_match("d3d9 specular and fog", TEST_ARCH, d9_vs,
                           VAR(8) | VAR(16), false);
   check_linked_slot_match("d3d9 texcoord only", TEST_ARCH, d9_vs, tex0, false);
   check_linked_slot_match("d3d9 all", TEST_ARCH, d9_vs,
                           col0 | tex0 | VAR(8) | VAR(16), false);
   check_linked_slot_match("d3d9 no input", TEST_ARCH, d9_vs, 0, false);
   check_linked_slot_match("d3d9 sm3 normal only", TEST_ARCH, d9_vs_sm3, VAR(21),
                           false);
   check_linked_slot_match("d3d9 sm3 last texcoord", TEST_ARCH, d9_vs_sm3,
                           tex7 | VAR(21), false);

   /* 背面颜色、裁剪距离（片段着色器没编进裁剪丢弃时）同理 */
   check_linked_slot_match("two-sided colour", TEST_ARCH,
                           pos | col0 | bfc0 | VAR(0), VAR(0), false);
   check_linked_slot_match("clip distance writer", TEST_ARCH,
                           pos | BITFIELD64_BIT(VARYING_SLOT_CLIP_DIST0) | VAR(1),
                           VAR(1), false);

   /* 片段着色器读了顶点程序没写的固定槽：顶点程序写了的普通 varying 仍对齐 */
   check_linked_slot_match("fs reads an unwritten colour", TEST_ARCH,
                           pos | VAR(0), col0 | VAR(0), false);

   /* 顶点程序不写占 vary 缓冲固定槽的输出：仍用 LD_VAR_BUF，与没有这一位时相同。
    * 写得多（VAR0～2）读得少（VAR1）、只写位置流里的层号与图元编号都属这一类。 */
   check_linked_slot_match("generic only", TEST_ARCH, pos | VAR(0) | VAR(1) | VAR(2),
                           VAR(1), true);
   check_linked_slot_match("layer and primitive id writer", TEST_ARCH,
                           pos | VARYING_BIT_LAYER | VARYING_BIT_PRIMITIVE_ID | VAR(1),
                           VAR(1), true);
   CHECK(!pan_fs_vs_fixed_varyings(TEST_ARCH, pos | VARYING_BIT_PSIZ | VAR(3)),
         "position and point size count as fixed varying buffer slots");

   /* v9 之前不用 LD_VAR_BUF，键位恒为假，不多出变体 */
   CHECK(!pan_fs_vs_fixed_varyings(7, vl_vs) && !pan_fs_vs_fixed_varyings(5, vl_vs),
         "the key bit is set before v9");
   CHECK(pan_fs_vs_fixed_varyings(9, vl_vs) && pan_fs_vs_fixed_varyings(12, vl_vs),
         "the key bit is not set on v9 or v12");
#undef VAR

   uint8_t *ld_var_buf_bin = NULL, *desc_bin = NULL;
   const size_t ld_var_buf_size =
      compile_generic_only_fs(options, false, &ld_var_buf_bin);
   const size_t desc_size = compile_generic_only_fs(options, true, &desc_bin);

   CHECK(ld_var_buf_size != desc_size ||
            memcmp(ld_var_buf_bin, desc_bin, desc_size) != 0,
         "linked fs case: the two variants compiled to the same %zu-byte binary",
         desc_size);
   free(ld_var_buf_bin);
   free(desc_bin);

   printf("pan_tess_compile_test: mismatched vertex output / fragment input sets"
          " ok: buffer slots agree on both sides, the fragment shader compiles"
          " with LD_VAR_BUF (%zu bytes) and with attribute descriptors (%zu"
          " bytes)\n", ld_var_buf_size, desc_size);
}

/* 顶点着色器软件变体的源 NIR 要在 pan_postprocess_nir 之前取（pan_shader.c 的
 * panfrost_create_shader_state 保存 vs_sw_nir 的位置）。后处理对顶点程序做视口变换
 *（读视口缩放与偏移）、点大小转 16 位与 noperspective 输出乘 w，这些只属于硬件
 * 变体；软件变体写进顶点输出缓冲的位置要是裁剪空间原值，外壳与几何链再读它。
 * 按驱动的次序：先克隆一份，再对 CSO 的 NIR 做后处理。CSO 的那份出现视口缩放的读，
 * 克隆的一份没有；从已后处理的 NIR 再克隆（改前接外壳那份软件变体的取法）带着
 * 这条读。程序只写 SV_Position 的 xyzw 一条（设想的最小形态）。 */
static void
run_vs_sw_source_case(const nir_shader_compiler_options *options)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_VERTEX, options,
                                                  "tess-compile-vs-sw-source");
   nir_store_output(&b, nir_imm_vec4(&b, 0.25, -0.5, 0.5, 1.0),
                    nir_imm_int(&b, 0), .base = 0,
                    .io_semantics.location = VARYING_SLOT_POS,
                    .io_semantics.num_slots = 1, .src_type = nir_type_float32);
   nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));

   nir_shader *source = nir_shader_clone(NULL, b.shader);

   pan_postprocess_nir(b.shader, TEST_GPU_ID);

   nir_shader *late = nir_shader_clone(NULL, b.shader);

   CHECK(count_intrinsic(b.shader, nir_intrinsic_load_viewport_scale) > 0,
         "the post-processed vertex program has no viewport transform; the"
         " check below proves nothing");
   CHECK(count_intrinsic(source, nir_intrinsic_load_viewport_scale) == 0,
         "the software variant source taken before post-processing reads the"
         " viewport scale (%u reads); it must keep clip-space positions",
         count_intrinsic(source, nir_intrinsic_load_viewport_scale));
   CHECK(count_intrinsic(late, nir_intrinsic_load_viewport_scale) > 0,
         "a clone of the post-processed program lost the viewport transform");

   ralloc_free(late);
   ralloc_free(source);
   ralloc_free(b.shader);
}

/* 某个槽上 store_output 的条数 */
static unsigned
count_output_stores(nir_shader *s, gl_varying_slot location)
{
   unsigned nr = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic == nir_intrinsic_store_output &&
                nir_intrinsic_io_semantics(intr).location == location)
               nr++;
         }
      }
   }

   return nr;
}

/* 预编变体的另写份去留与绘制时相同（pan_shader.c 的 pan_create_shader_state、pan_gs.c
 * 的 pan_gs_compile_rast 按 panfrost_vs_key_mirror_strip(so, NULL) 预编，绘制时
 * panfrost_build_vs_key 按 panfrost_vs_key_mirror_strip(so, fs) 取）：像素着色器不按
 * 通用输入读另写的寄存器时两者相等，预编的那一份就是绘制用的，同一个顶点着色器只编
 * 一次；像素着色器按通用输入读另写的寄存器时（位置在 o3、像素读 v3 的那一种）
 * 两者不等，绘制时另编一份留下这一项的变体。真实输入：语料里 25 个顶点着色器的 o0 是
 * SV_Position、前端另写 GENERIC[0]（掩码 0x1），像素着色器读 v1、v2（通用输入位 0x6）；
 * 位置在 o3 的那一份掩码 0x8、像素着色器读 v3（0x8）。 */
static void
run_mirror_precompile_key_case(void)
{
   struct panfrost_uncompiled_shader vs;
   struct panfrost_uncompiled_shader fs;

   memset(&vs, 0, sizeof(vs));
   memset(&fs, 0, sizeof(fs));

   vs.register_mirrors = 0x1;
   fs.generic_inputs_read = 0x6;
   CHECK(panfrost_vs_key_mirror_strip(&vs, NULL) ==
            panfrost_vs_key_mirror_strip(&vs, &fs),
         "mirror precompile: o0 SV_Position, PS reads v1 v2: precompile strip"
         " 0x%x, draw strip 0x%x",
         panfrost_vs_key_mirror_strip(&vs, NULL),
         panfrost_vs_key_mirror_strip(&vs, &fs));

   vs.register_mirrors = 0x8;
   fs.generic_inputs_read = 0x8;
   CHECK(panfrost_vs_key_mirror_strip(&vs, NULL) == 0x8 &&
            panfrost_vs_key_mirror_strip(&vs, &fs) == 0,
         "mirror precompile: position in o3, PS reads v3: precompile strip"
         " 0x%x, draw strip 0x%x (want 0x8 and 0)",
         panfrost_vs_key_mirror_strip(&vs, NULL),
         panfrost_vs_key_mirror_strip(&vs, &fs));

   /* 没有另写份（D3D9 前端与 GL 经 gallium 的建状态入口）：预编按 0，与绘制相同 */
   vs.register_mirrors = 0;
   CHECK(panfrost_vs_key_mirror_strip(&vs, NULL) == 0 &&
            panfrost_vs_key_mirror_strip(&vs, &fs) == 0,
         "mirror precompile: no mirrors: strips not 0");
}

/* 某种指令的条数；stream 不为 ~0u 时只数这条流的 emit_vertex / end_primitive */
static unsigned
count_gs_intrinsic(nir_shader *s, nir_intrinsic_op op, unsigned stream)
{
   unsigned nr = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic != op)
               continue;
            if (stream != ~0u && nir_intrinsic_stream_id(intr) != stream)
               continue;
            nr++;
         }
      }
   }

   return nr;
}

/* 输出三角形带的几何着色器，形态照 panfrost_gs_prepare_nir 之后的 NIR（IO 已降成
 * load_per_vertex_input / store_output，没有变量）。每个输出顶点写位置与 o1，各发一次
 * 流 0 的 EmitVertex；two_streams 时另给流 1 写 o2 并发一次流 1 的 EmitVertex；最后
 * CutVertex。side_effects 时再写一条结果不被读的 SSBO 与一条结果写进 o3 的 SSBO 原子。
 * 输出顶点数取 TriangleStream 的两种常见写法：一个三角形 3 个、一个四边形 4 个。 */
static nir_shader *
build_strip_gs(const nir_shader_compiler_options *options, unsigned verts,
               bool two_streams, bool side_effects)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_GEOMETRY, options,
                                                  "tess-compile-wire-gs");
   nir_shader *s = b.shader;
   nir_def *zero = nir_imm_int(&b, 0);

   s->info.gs.input_primitive = MESA_PRIM_TRIANGLES;
   s->info.gs.output_primitive = MESA_PRIM_TRIANGLE_STRIP;
   s->info.gs.vertices_in = 3;
   s->info.gs.vertices_out = verts;
   s->info.gs.invocations = 1;
   s->info.gs.active_stream_mask = two_streams ? 0x3 : 0x1;

   nir_def *counter = NULL;

   if (side_effects) {
      nir_store_ssbo(&b, nir_imm_int(&b, 7), zero, zero, .write_mask = 0x1,
                     .align_mul = 4);
      counter = nir_ssbo_atomic(&b, 32, zero, nir_imm_int(&b, 4),
                                nir_imm_int(&b, 1),
                                .atomic_op = nir_atomic_op_iadd);
   }

   for (unsigned v = 0; v < verts; v++) {
      nir_def *pos = nir_load_per_vertex_input(
         &b, 4, 32, nir_imm_int(&b, v % 3), zero,
         .io_semantics.location = VARYING_SLOT_POS, .io_semantics.num_slots = 1);
      nir_def *col = nir_load_per_vertex_input(
         &b, 4, 32, nir_imm_int(&b, v % 3), zero,
         .io_semantics.location = VARYING_SLOT_VAR1, .io_semantics.num_slots = 1);

      nir_store_output(&b, pos, zero, .io_semantics.location = VARYING_SLOT_POS,
                       .io_semantics.num_slots = 1,
                       .src_type = nir_type_float32);
      nir_store_output(&b, col, zero, .io_semantics.location = VARYING_SLOT_VAR1,
                       .io_semantics.num_slots = 1,
                       .src_type = nir_type_float32);
      if (counter) {
         nir_store_output(&b, counter, zero,
                          .io_semantics.location = VARYING_SLOT_VAR3,
                          .io_semantics.num_slots = 1,
                          .src_type = nir_type_uint32, .write_mask = 0x1);
      }
      nir_emit_vertex(&b, 0);

      if (two_streams) {
         nir_store_output(&b, col, zero,
                          .io_semantics.location = VARYING_SLOT_VAR2,
                          .io_semantics.num_slots = 1,
                          .io_semantics.gs_streams = 0x55,
                          .src_type = nir_type_float32);
         nir_emit_vertex(&b, 1);
      }
   }

   nir_end_primitive(&b, 0);
   if (two_streams)
      nir_end_primitive(&b, 1);

   nir_shader_gather_info(s, nir_shader_get_entrypoint(s));
   return s;
}

/* 点填充（D3D9 的 D3DFILL_POINT，前端译成两面 PIPE_POLYGON_MODE_POINT）：键按 D3D9
 * 前端建光栅化状态的写法构造（D3D9Draw.cpp 的 D3D9CreateRasterizerState：两面同一
 * 填充模式、clip_halfz、只置 offset_tri；D3DRS_CULLMODE 取设备缺省 D3DCULL_CCW，
 * 正面为顺时针时剔除背面 [SDK: d3d9types.h 的 D3DCULL]），深度附件取 D24S8。
 * 多边形模式几何着色器每个三角形输出 3 个点并原样搬点大小；由应用几何着色器改写的
 * 一份每凑满一个三角形输出 3 个点。 */
static void
run_point_fill_gs_case(const nir_shader_compiler_options *options,
                       const struct panfrost_polygon_mode_key *line_key)
{
   struct pipe_rasterizer_state rast;

   memset(&rast, 0, sizeof(rast));
   rast.fill_front = PIPE_POLYGON_MODE_POINT;
   rast.fill_back = PIPE_POLYGON_MODE_POINT;
   rast.cull_face = PIPE_FACE_BACK;
   rast.clip_halfz = 1;
   rast.offset_tri = 1;
   rast.offset_units = 16.0f;
   rast.offset_scale = 1.0f;

   struct panfrost_polygon_mode_key key =
      panfrost_polygon_mode_key_init(&rast, PIPE_FORMAT_Z24_UNORM_S8_UINT);

   CHECK(key.point_mode && key.bias && !key.float_r &&
            key.cull_face == PIPE_FACE_BACK && key.clip_halfz,
         "point fill key: point %d bias %d float %d cull %u halfz %d",
         key.point_mode, key.bias, key.float_r, key.cull_face, key.clip_halfz);
   CHECK(key.constant == ldexpf(16.0f, -24),
         "point fill key: constant %g, want 16 x 2^-24", (double)key.constant);

   /* 线框的键与点填充的键不相等：两者在缓存里各占一条 */
   CHECK(memcmp(&key, line_key, sizeof(key)) != 0,
         "point fill key equals the wireframe key");

   /* 多边形模式几何着色器：顶点着色器写位置、点大小与 VAR1 */
   {
      const uint64_t vs_outputs = BITFIELD64_BIT(VARYING_SLOT_POS) |
                                  BITFIELD64_BIT(VARYING_SLOT_PSIZ) |
                                  BITFIELD64_BIT(VARYING_SLOT_VAR1);
      nir_shader *gs = panfrost_polygon_mode_gs_nir(
         options, &key, MESA_PRIM_TRIANGLES, vs_outputs, 0, 0);

      nir_validate_shader(gs, "tess compile test: point fill GS");
      CHECK(gs->info.gs.output_primitive == MESA_PRIM_POINTS &&
               gs->info.gs.vertices_out == 3,
            "point fill GS: output primitive %u with %u vertices, want points"
            " (%u) with 3", (unsigned)gs->info.gs.output_primitive,
            gs->info.gs.vertices_out, (unsigned)MESA_PRIM_POINTS);
      CHECK(count_gs_intrinsic(gs, nir_intrinsic_emit_vertex, 0) == 3,
            "point fill GS: %u emits, want 3",
            count_gs_intrinsic(gs, nir_intrinsic_emit_vertex, 0));
      CHECK(count_output_stores(gs, VARYING_SLOT_PSIZ) == 3,
            "point fill GS: %u point size stores, want 3 (one per point)",
            count_output_stores(gs, VARYING_SLOT_PSIZ));
      ralloc_free(gs);
   }

   /* 由应用几何着色器改写：3 与 4 个顶点的三角形带，1 与 2 个三角形 */
   for (unsigned verts = 3; verts <= 4; verts++) {
      nir_shader *gs = build_strip_gs(options, verts, false, false);
      const char *why = "unset";
      nir_shader *w = panfrost_gs_wireframe_nir(gs, &key, 0, &why);

      CHECK(w != NULL && why == NULL,
            "point fill GS from the app GS (%u vertices): not built: %s", verts,
            why ? why : "(no reason)");
      if (w) {
         nir_validate_shader(w, "tess compile test: point fill GS from app GS");
         CHECK(w->info.gs.output_primitive == MESA_PRIM_POINTS &&
                  w->info.gs.vertices_out == 3 * (verts - 2),
               "point fill GS from the app GS (%u vertices): output %u with %u"
               " vertices, want points with %u", verts,
               (unsigned)w->info.gs.output_primitive, w->info.gs.vertices_out,
               3 * (verts - 2));
         CHECK(count_gs_intrinsic(w, nir_intrinsic_emit_vertex, 0) == 3 * verts,
               "point fill GS from the app GS (%u vertices): %u emits, want %u",
               verts, count_gs_intrinsic(w, nir_intrinsic_emit_vertex, 0),
               3 * verts);
         ralloc_free(w);
      }
      ralloc_free(gs);
   }
}

/* 由应用几何着色器改写的线框几何着色器（pan_polygon_mode_gs.c 的
 * panfrost_gs_wireframe_nir）：只留送光栅化的那条流，每个 EmitVertex 至多展开一个
 * 三角形的三条边（线带 4 个顶点），去掉流输出声明与结果不被读的内存写，poly 正常能
 * 拆成各段。另核多边形模式几何着色器带邻接的三角形输入（只取第 0、2、4 个顶点）。 */
static void
run_wireframe_gs_case(const nir_shader_compiler_options *options)
{
   struct panfrost_polygon_mode_key key;

   /* 剔除与绕向取 D3D11_RASTERIZER_DESC 的缺省值（CullMode BACK、
    * FrontCounterClockwise FALSE）；像素着色器读 SV_IsFrontFace */
   memset(&key, 0, sizeof(key));
   key.cull_face = PIPE_FACE_BACK;
   key.front_ccw = false;
   key.facing = true;

   /* 单流、3 与 4 个顶点的三角形带：1 与 2 个三角形，最多 4 与 8 个输出顶点 */
   for (unsigned verts = 3; verts <= 4; verts++) {
      nir_shader *gs = build_strip_gs(options, verts, false, false);
      const char *why = "unset";
      nir_shader *w = panfrost_gs_wireframe_nir(gs, &key, 0, &why);

      CHECK(w != NULL && why == NULL,
            "wireframe GS (%u vertices): not built: %s", verts,
            why ? why : "(no reason)");
      if (!w) {
         ralloc_free(gs);
         continue;
      }

      nir_validate_shader(w, "tess compile test: wireframe GS");

      CHECK(w->info.gs.output_primitive == MESA_PRIM_LINE_STRIP,
            "wireframe GS (%u vertices): output primitive %u, want line strip"
            " (%u)", verts, (unsigned)w->info.gs.output_primitive,
            (unsigned)MESA_PRIM_LINE_STRIP);
      CHECK(w->info.gs.vertices_out == 4 * (verts - 2),
            "wireframe GS (%u vertices): max %u output vertices, want %u",
            verts, w->info.gs.vertices_out, 4 * (verts - 2));
      CHECK(w->info.gs.input_primitive == MESA_PRIM_TRIANGLES,
            "wireframe GS (%u vertices): input primitive %u changed", verts,
            (unsigned)w->info.gs.input_primitive);
      /* 输入着色器的每个 EmitVertex 换成一段"凑满三角形时输出线带"：4 个 EmitVertex、
       * 1 个 CutVertex、4 次朝向写；输入着色器的 CutVertex 去掉 */
      CHECK(count_gs_intrinsic(w, nir_intrinsic_emit_vertex, 0) == 4 * verts,
            "wireframe GS (%u vertices): %u emits, want %u", verts,
            count_gs_intrinsic(w, nir_intrinsic_emit_vertex, 0), 4 * verts);
      CHECK(count_gs_intrinsic(w, nir_intrinsic_end_primitive, 0) == verts,
            "wireframe GS (%u vertices): %u cuts, want %u", verts,
            count_gs_intrinsic(w, nir_intrinsic_end_primitive, 0), verts);
      CHECK(count_output_stores(w, PAN_POLYGON_FACING_SLOT) == 4 * verts,
            "wireframe GS (%u vertices): %u facing stores, want %u", verts,
            count_output_stores(w, PAN_POLYGON_FACING_SLOT), 4 * verts);
      CHECK(w->info.outputs_written & BITFIELD64_BIT(PAN_POLYGON_FACING_SLOT),
            "wireframe GS (%u vertices): outputs_written lacks the facing slot",
            verts);
      CHECK(w->xfb_info == NULL,
            "wireframe GS (%u vertices): stream output kept", verts);

      /* 驱动建 CSO 时的建时步骤之后 poly 能拆成 count / rast / pre-GS 各段 */
      pan_preprocess_nir(w, TEST_GPU_ID);
      nir_validate_shader(w, "tess compile test: wireframe GS preprocessed");

      nir_shader *count = NULL, *rast = NULL, *pre_gs = NULL;
      struct poly_gs_info info;
      struct poly_gs_debug debug = {0};

      memset(&info, 0, sizeof(info));
      poly_nir_lower_gs(w, &count, &rast, &pre_gs, &info, &debug);
      CHECK(rast != NULL && pre_gs != NULL,
            "wireframe GS (%u vertices): poly did not split it", verts);

      ralloc_free(count);
      ralloc_free(rast);
      ralloc_free(pre_gs);
      ralloc_free(w);
      ralloc_free(gs);
   }

   /* 两条流、送光栅化的是流 1：流 0 的 EmitVertex 与 CutVertex 去掉，展开写流 0 */
   {
      nir_shader *gs = build_strip_gs(options, 4, true, false);
      const char *why = NULL;
      nir_shader *w = panfrost_gs_wireframe_nir(gs, &key, 1, &why);

      CHECK(w != NULL, "wireframe GS (stream 1): not built: %s",
            why ? why : "(no reason)");
      if (w) {
         nir_validate_shader(w, "tess compile test: wireframe GS stream 1");
         CHECK(count_gs_intrinsic(w, nir_intrinsic_emit_vertex, 1) == 0 &&
                  count_gs_intrinsic(w, nir_intrinsic_end_primitive, 1) == 0,
               "wireframe GS (stream 1): stream 1 emits or cuts left");
         CHECK(count_gs_intrinsic(w, nir_intrinsic_emit_vertex, 0) == 16,
               "wireframe GS (stream 1): %u stream 0 emits, want 16",
               count_gs_intrinsic(w, nir_intrinsic_emit_vertex, 0));
         CHECK(w->info.gs.active_stream_mask == 0x1,
               "wireframe GS (stream 1): stream mask 0x%x, want 0x1",
               w->info.gs.active_stream_mask);
         ralloc_free(w);
      }
      ralloc_free(gs);
   }

   /* 写外部内存：结果不被读的 SSBO 写去掉，结果写进输出的原子留下 */
   {
      nir_shader *gs = build_strip_gs(options, 3, false, true);
      const char *why = NULL;
      nir_shader *w = panfrost_gs_wireframe_nir(gs, &key, 0, &why);

      CHECK(w != NULL, "wireframe GS (side effects): not built: %s",
            why ? why : "(no reason)");
      if (w) {
         nir_validate_shader(w, "tess compile test: wireframe GS side effects");
         CHECK(count_gs_intrinsic(w, nir_intrinsic_store_ssbo, ~0u) == 0,
               "wireframe GS (side effects): the SSBO store is kept");
         CHECK(count_gs_intrinsic(w, nir_intrinsic_ssbo_atomic, ~0u) == 1,
               "wireframe GS (side effects): the atomic whose result is read"
               " is removed");
         ralloc_free(w);
      }
      ralloc_free(gs);
   }

   /* 改写不了的形式：输出三角形以外的图元、送光栅化的流不是程序写的流 */
   {
      nir_shader *gs = build_strip_gs(options, 3, false, false);
      const char *why = NULL;

      CHECK(panfrost_gs_wireframe_nir(gs, &key, 2, &why) == NULL && why,
            "wireframe GS: an unwritten rasterized stream is accepted");
      gs->info.gs.output_primitive = MESA_PRIM_LINE_STRIP;
      why = NULL;
      CHECK(panfrost_gs_wireframe_nir(gs, &key, 0, &why) == NULL && why,
            "wireframe GS: a line strip output is accepted");
      ralloc_free(gs);
   }

   /* 多边形模式几何着色器的带邻接三角形输入：6 个输入顶点，位置读第 0、2、4 个 */
   {
      const uint64_t vs_outputs = BITFIELD64_BIT(VARYING_SLOT_POS) |
                                  BITFIELD64_BIT(VARYING_SLOT_VAR1);
      nir_shader *gs = panfrost_polygon_mode_gs_nir(
         options, &key, MESA_PRIM_TRIANGLES_ADJACENCY, vs_outputs, 0, 0);

      nir_validate_shader(gs, "tess compile test: polygon mode GS adjacency");
      CHECK(gs->info.gs.vertices_in == 6 &&
               gs->info.gs.input_primitive == MESA_PRIM_TRIANGLES_ADJACENCY,
            "polygon mode GS (adjacency): %u input vertices, input primitive %u",
            gs->info.gs.vertices_in, (unsigned)gs->info.gs.input_primitive);

      bool odd_vertex_read = false;

      nir_foreach_function_impl(impl, gs) {
         nir_foreach_block(block, impl) {
            nir_foreach_instr(instr, block) {
               if (instr->type != nir_instr_type_intrinsic)
                  continue;

               nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

               if (intr->intrinsic == nir_intrinsic_load_per_vertex_input &&
                   nir_src_is_const(intr->src[0]) &&
                   (nir_src_as_uint(intr->src[0]) & 1))
                  odd_vertex_read = true;
            }
         }
      }

      CHECK(!odd_vertex_read,
            "polygon mode GS (adjacency): an adjacency vertex is read");
      ralloc_free(gs);
   }

   run_point_fill_gs_case(options, &key);
}

/* 线框画的线按原三角形的朝向给正反面（D3D11.3 功能规范 15.12 节）：多边形模式几何
 * 着色器（pan_polygon_mode_gs.c）在键的 facing 为真时给每个输出顶点写原三角形的朝向
 *（pan_gs.h 的 PAN_POLYGON_FACING_SLOT），片段着色器在片元键的 polygon_facing 为真时
 * 改读这个槽（pan_tess.h 的 panfrost_nir_lower_fs_polygon_facing）。
 * 形状：顶点着色器写位置与 VAR1 的颜色（D3D11 线框立方体的最小形态），像素着色器读
 * VAR1 与 SV_IsFrontFace，正面输出颜色、背面输出黑色。 */
static void
run_polygon_facing_case(const nir_shader_compiler_options *options)
{
   const uint64_t vs_outputs = BITFIELD64_BIT(VARYING_SLOT_POS) |
                               BITFIELD64_BIT(VARYING_SLOT_VAR1);
   const nir_shader_compiler_options *gs_options = options;

   /* 几何着色器一侧：facing 为真时线带的 4 个输出顶点各写一次朝向，输出掩码带
    * 这个槽；为假时一条都不写 */
   for (unsigned facing = 0; facing < 2; facing++) {
      struct panfrost_polygon_mode_key key;

      memset(&key, 0, sizeof(key));
      key.cull_face = PIPE_FACE_NONE;
      key.facing = facing;

      nir_shader *gs = panfrost_polygon_mode_gs_nir(
         gs_options, &key, MESA_PRIM_TRIANGLES, vs_outputs, 0, 0);
      nir_validate_shader(gs, "tess compile test: polygon mode GS");

      const unsigned stores = count_output_stores(gs, PAN_POLYGON_FACING_SLOT);
      const bool in_mask =
         (gs->info.outputs_written & BITFIELD64_BIT(PAN_POLYGON_FACING_SLOT)) != 0;

      CHECK(stores == (facing ? 4u : 0u),
            "polygon facing case: facing=%u: %u stores of the facing slot, want"
            " %u", facing, stores, facing ? 4u : 0u);
      CHECK(in_mask == (facing != 0),
            "polygon facing case: facing=%u: outputs_written has the facing"
            " slot: %d", facing, (int)in_mask);
      ralloc_free(gs);
   }

   /* 片段着色器一侧 */
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT, options,
                                                  "tess-compile-fs-facing");

   nir_def *bary =
      nir_load_barycentric_pixel(&b, 32, .interp_mode = INTERP_MODE_SMOOTH);
   nir_def *col = nir_load_interpolated_input(
      &b, 4, 32, bary, nir_imm_int(&b, 0), .base = 0,
      .io_semantics.location = VARYING_SLOT_VAR1, .io_semantics.num_slots = 1,
      .dest_type = nir_type_float32);
   nir_def *front = nir_load_front_face(&b, 1);
   nir_def *color = nir_bcsel(&b, front, col, nir_imm_vec4(&b, 0, 0, 0, 1));
   nir_store_output(&b, color, nir_imm_int(&b, 0), .base = 0,
                    .io_semantics.location = FRAG_RESULT_DATA0,
                    .io_semantics.num_slots = 1, .src_type = nir_type_float32);

   b.shader->info.first_ubo_is_default_ubo = true;
   nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));

   nir_shader *s = b.shader;
   CHECK(BITSET_TEST(s->info.system_values_read, SYSTEM_VALUE_FRONT_FACE),
         "polygon facing case: the fragment shader as built does not read the"
         " front face");

   pan_preprocess_nir(s, TEST_GPU_ID);
   pan_postprocess_nir(s, TEST_GPU_ID);
   CHECK(panfrost_nir_lower_fs_polygon_facing(s),
         "polygon facing case: the lowering made no progress");
   nir_validate_shader(s, "tess compile test: FS after the facing lowering");

   const uint32_t fixed = pan_get_fixed_varying_mask(s->info.inputs_read);
   const uint32_t face_bit = BITFIELD_BIT(PAN_POLYGON_FACING_SLOT);
   /* rast 段的输出 = 几何着色器的输出（位置、VAR1、朝向） */
   const uint32_t rast_fixed = pan_tess_varying_fixed_mask(
      vs_outputs | BITFIELD64_BIT(PAN_POLYGON_FACING_SLOT));
   const bool ld_var_buf = pan_fs_use_ld_var_buf(s->info.inputs_read);
   const unsigned rast_slot = generic_slot(rast_fixed, VARYING_SLOT_VAR1);
   const unsigned fs_slot =
      ld_var_buf ? generic_slot(fixed, VARYING_SLOT_VAR1) : rast_slot;

   CHECK(count_intrinsic(s, nir_intrinsic_load_front_face) == 0,
         "polygon facing case: %u load_front_face left, want 0",
         count_intrinsic(s, nir_intrinsic_load_front_face));
   CHECK(count_input_loads(s, PAN_POLYGON_FACING_SLOT) == 1,
         "polygon facing case: %u reads of the facing slot, want 1",
         count_input_loads(s, PAN_POLYGON_FACING_SLOT));
   CHECK(fixed == face_bit && rast_fixed == face_bit,
         "polygon facing case: fixed varying masks fragment 0x%x, rast 0x%x,"
         " want 0x%x (only the facing slot)", fixed, rast_fixed, face_bit);
   CHECK(!ld_var_buf,
         "polygon facing case: inputs 0x%" PRIx64 " use LD_VAR_BUF, want"
         " attribute descriptors (the facing slot is a fixed slot)",
         s->info.inputs_read);
   CHECK(rast_slot == fs_slot,
         "polygon facing case: the rast program writes VAR1 to slot %u, the"
         " fragment shader reads slot %u", rast_slot, fs_slot);

   /* 产物能编 */
   struct panfrost_sysvals sysvals;
   panfrost_nir_lower_sysvals(s, TEST_ARCH, &sysvals);

   struct pan_compile_inputs inputs = {
      .gpu_id = TEST_GPU_ID,
      .gpu_variant = 0,
      .pushable_ubos = BITFIELD_BIT(0),
      .fixed_varying_mask = fixed,
   };
   if (sysvals.sysval_count)
      inputs.pushable_ubos |= BITFIELD_BIT(PAN_UBO_SYSVALS);
   panfrost_nir_lower_res_indices(s, &inputs);
   pan_nir_lower_texture_late(s, inputs.gpu_id);
   inputs.valhall.use_ld_var_buf = ld_var_buf;
   inputs.robust_descriptors = true;

   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;
   memset(&info, 0, sizeof(info));
   pan_shader_compile(s, &inputs, &binary, &info);

   CHECK(binary.size > 0, "polygon facing case: empty panfrost binary");
   CHECK(info.varyings.fixed_varyings == face_bit,
         "polygon facing case: the compiled fixed varyings are 0x%x, want 0x%x",
         info.varyings.fixed_varyings, face_bit);

   util_dynarray_fini(&binary);
   ralloc_free(s);
   printf("pan_tess_compile_test: wireframe facing ok: the polygon mode GS writes"
          " the facing slot, the fragment shader reads it, fixed mask 0x%x on"
          " both sides, compiled\n", face_bit);
}

int
main(void)
{
   const nir_shader_compiler_options *options =
      pan_get_nir_shader_compiler_options(TEST_ARCH);

   CHECK(options != NULL, "panfrost returned no compiler options");
   if (!options)
      return 1;

   /* 顶点一侧的输出集合与片元一侧的输入集合不一致的绘制：两边的槽号相同 */
   run_linked_varying_cases(options);

   /* 顶点着色器软件变体的源 NIR 取在后处理之前 */
   run_vs_sw_source_case(options);

   /* 固定槽掩码：位置与点大小各有自己的缓冲（pan_get_fixed_varying_mask 扣），
    * 补丁号也落进位置流不占 vary 缓冲的槽（pan_tess_varying_fixed_mask 再扣）；
    * 裁剪距离与其它固定槽保留，一般 varying（32 号起）不在掩码范围里 */
   CHECK(pan_tess_varying_fixed_mask(BITFIELD64_BIT(VARYING_SLOT_POS) |
                                     BITFIELD64_BIT(VARYING_SLOT_PSIZ) |
                                     BITFIELD64_BIT(VARYING_SLOT_PRIMITIVE_ID)) == 0,
         "the fixed varying mask counts position / point size / primitive id,"
         " none of which occupies a varying buffer slot");
   CHECK(pan_tess_varying_fixed_mask(BITFIELD64_BIT(VARYING_SLOT_CLIP_DIST0) |
                                     BITFIELD64_BIT(VARYING_SLOT_VAR0)) ==
            BITFIELD_BIT(VARYING_SLOT_CLIP_DIST0),
         "the fixed varying mask drops clip distances or keeps generics");

   /* 层号同样落进位置流（bi_emit_store_vary 写位置流属性部分的第 2 字节），不占
    * vary 缓冲的槽；视口号写 vary 缓冲，保留。下面的输出掩码取自开发板上运行的
    * 顶点程序，普通 varying 的编号就是 HLSL 的输出寄存器号（fl11probe_opt.h）：
    *   - opt_rtidx_gs、opt_rtidx_ir、opt_rtidx_cube 的几何链 rast 段：位置、o1 的
    *     颜色与层号；像素着色器读 v0 的位置与 v1 的颜色。开发板实测：单视口时这
    *     三项每层读回 0x00000000（读到没写过的槽），先画过 16 个视口之后通过；
    *   - u_blitter 分层清屏的顶点着色器（util_make_layered_clear_vertex_shader：
    *     位置、GENERIC[0] 的清屏色、层号），配读 GENERIC[0] 的直通像素着色器；
    *   - opt_vprt_vs 的顶点着色器：位置、o1 的颜色、视口号与层号，只留视口号一个
    *     固定槽。 */
   const uint64_t rast_rtidx = BITFIELD64_BIT(VARYING_SLOT_POS) |
                               BITFIELD64_BIT(VARYING_SLOT_VAR1) |
                               BITFIELD64_BIT(VARYING_SLOT_LAYER);
   const uint64_t blit_layered = BITFIELD64_BIT(VARYING_SLOT_POS) |
                                 BITFIELD64_BIT(VARYING_SLOT_VAR0) |
                                 BITFIELD64_BIT(VARYING_SLOT_LAYER);
   const uint64_t vs_vprt = BITFIELD64_BIT(VARYING_SLOT_POS) |
                            BITFIELD64_BIT(VARYING_SLOT_VAR1) |
                            BITFIELD64_BIT(VARYING_SLOT_VIEWPORT) |
                            BITFIELD64_BIT(VARYING_SLOT_LAYER);

   CHECK(pan_tess_varying_fixed_mask(rast_rtidx) == 0,
         "the fixed varying mask of the layered rast program is 0x%x, want 0",
         pan_tess_varying_fixed_mask(rast_rtidx));
   CHECK(pan_tess_varying_fixed_mask(vs_vprt) == VARYING_BIT_VIEWPORT,
         "the fixed varying mask of a vertex shader writing both indices is"
         " 0x%x, want only the viewport index",
         pan_tess_varying_fixed_mask(vs_vprt));

   check_generic_slot_match("opt_rtidx rast program", rast_rtidx,
                            BITFIELD64_BIT(VARYING_SLOT_POS) |
                               BITFIELD64_BIT(VARYING_SLOT_VAR1),
                            VARYING_SLOT_VAR1);
   check_generic_slot_match("u_blitter layered clear", blit_layered,
                            BITFIELD64_BIT(VARYING_SLOT_VAR0),
                            VARYING_SLOT_VAR0);

   /* 视口号写进 vary 缓冲的固定槽（bi_emit_store_vary 按 VA_SHADER_OUTPUT_VARY 写），
    * 不论这次绘制有几个视口槽。只设一个视口时写视口号的顶点程序也要配多视口的片段
    * 着色器变体（pan_viewport_multi_variant），否则只读普通 varying 的片段着色器按
    * 不含视口号的掩码用 LD_VAR_BUF 读、整体低一槽。输出掩码：
    *   - opt_vpidx_one 的顶点着色器与几何链 rast 段（两者同形）：位置、o1 与 o2 两个
    *     普通 varying、视口号；像素着色器读 v1 与 v2。这一项尚未上板；
    *   - opt_vp16 的 rast 段（开发板实测通过）：位置、o1 的颜色、视口号，16 个视口槽；
    *   - opt_rtidx_* 的 rast 段（开发板实测通过）：不写视口号，单视口变体不变。 */
   const uint64_t vpidx_vs = BITFIELD64_BIT(VARYING_SLOT_POS) |
                             BITFIELD64_BIT(VARYING_SLOT_VAR1) |
                             BITFIELD64_BIT(VARYING_SLOT_VAR2) |
                             BITFIELD64_BIT(VARYING_SLOT_VIEWPORT);
   const uint64_t vpidx_fs = BITFIELD64_BIT(VARYING_SLOT_VAR1) |
                             BITFIELD64_BIT(VARYING_SLOT_VAR2);
   const uint64_t rast_vp16 = BITFIELD64_BIT(VARYING_SLOT_POS) |
                              BITFIELD64_BIT(VARYING_SLOT_VAR1) |
                              BITFIELD64_BIT(VARYING_SLOT_VIEWPORT);

   CHECK(!pan_viewport_multi_variant(1, false),
         "a draw with one viewport slot and no viewport index writer left the"
         " single-viewport variant");
   CHECK(pan_viewport_multi_variant(1, true),
         "a viewport index writer with one viewport slot kept the single-viewport"
         " variant");
   CHECK(pan_viewport_multi_variant(16, false),
         "a draw with 16 viewport slots kept the single-viewport variant");

   check_draw_slot_match("opt_vpidx_one", 1, vpidx_vs, vpidx_fs,
                         VARYING_SLOT_VAR1);
   check_draw_slot_match("opt_vpidx_one", 1, vpidx_vs, vpidx_fs,
                         VARYING_SLOT_VAR2);
   check_draw_slot_match("opt_vp16 rast program", 16, rast_vp16,
                         BITFIELD64_BIT(VARYING_SLOT_VAR1), VARYING_SLOT_VAR1);
   check_draw_slot_match("opt_rtidx rast program", 1, rast_rtidx,
                         BITFIELD64_BIT(VARYING_SLOT_VAR1), VARYING_SLOT_VAR1);

   /* 读层号的像素着色器配 opt_rtidx_* 的 rast 段；写层号与不写层号的顶点程序在片段
    * 着色器读层号时写副本、夹层号（opt_vprt_oor 写 4、0xffffffff、257 的那一类） */
   run_fs_layer_case(options, rast_rtidx);
   /* 线框画的线按原三角形的朝向给正反面 */
   run_polygon_facing_case(options);
   run_wireframe_gs_case(options);
   run_mirror_precompile_key_case();
   run_vs_layer_case(options, true);
   run_vs_layer_case(options, false);

   /* 裁剪距离：光栅状态的打开位为 0（D3D10/11，d3d10umd 填 0）时，光栅化前最后一个
    * 阶段写的裁剪距离全部生效；打开位不为 0（D3D9 的 D3DRS_CLIPPLANEENABLE、GL 经
    * st/mesa）时按打开位。D3D9 的取值取探针常用的面 0 与面 2（0x5）与全部 8 个面。 */
   CHECK(pan_fs_clip_plane_enable(0, 0) == 0,
         "no clip distance written and no enable bit: 0x%x, want 0",
         pan_fs_clip_plane_enable(0, 0));
   CHECK(pan_fs_clip_plane_enable(0, 2) == 0x3,
         "two clip distances written, no enable bit: 0x%x, want 0x3",
         pan_fs_clip_plane_enable(0, 2));
   CHECK(pan_fs_clip_plane_enable(0, 8) == 0xff,
         "eight clip distances written, no enable bit: 0x%x, want 0xff",
         pan_fs_clip_plane_enable(0, 8));
   CHECK(pan_fs_clip_plane_enable(0x5, 3) == 0x5,
         "D3D9 planes 0 and 2 enabled, three distances written: 0x%x, want 0x5",
         pan_fs_clip_plane_enable(0x5, 3));
   CHECK(pan_fs_clip_plane_enable(0xff, 8) == 0xff,
         "all eight planes enabled: 0x%x, want 0xff",
         pan_fs_clip_plane_enable(0xff, 8));

   /* 写裁剪距离的顶点程序与只读普通 varying 的片段着色器：opt_clipdist 的三种顶点
    * 程序（顶点着色器、几何链的 rast 段、域的硬件变体）同形：位置、o1 与 o2 两个普通
    * varying、两个裁剪距离（CLIP_DIST0）；像素着色器读 v1 与 v2。一个视口与 16 个视口
    * 各核一遍。这一项尚未上板。片段着色器不编进裁剪距离的丢弃时只读普通 varying、
    * 用 LD_VAR_BUF，按不含裁剪距离的掩码读低一槽。 */
   const uint64_t clip_vs = BITFIELD64_BIT(VARYING_SLOT_POS) |
                            BITFIELD64_BIT(VARYING_SLOT_VAR1) |
                            BITFIELD64_BIT(VARYING_SLOT_VAR2) |
                            BITFIELD64_BIT(VARYING_SLOT_CLIP_DIST0);

   check_clip_slot_match("opt_clipdist", 1, clip_vs, 2, 0, vpidx_fs,
                         VARYING_SLOT_VAR1);
   check_clip_slot_match("opt_clipdist", 1, clip_vs, 2, 0, vpidx_fs,
                         VARYING_SLOT_VAR2);
   check_clip_slot_match("opt_clipdist", 16, clip_vs, 2, 0, vpidx_fs,
                         VARYING_SLOT_VAR1);
   run_fs_clip_case(options);

   /* 剔除距离：要判的个数是光栅化前最后一个阶段写的剔除距离个数，与裁剪距离合计至多
    * 8 个分量（pan_context.h 的 pan_cull_inside_count）；插值量每 4 个占一个固定槽。
    * 取值：探针 opt_culldist 的 1 + 2、只有剔除距离的 0 + 8、两者各半、裁剪距离已占满
    * 与超出 8 个分量的两种非法组合。 */
   CHECK(pan_cull_inside_count(1, 2) == 2, "1 clip + 2 cull distances: %u",
         pan_cull_inside_count(1, 2));
   CHECK(pan_cull_inside_count(0, 8) == 8, "8 cull distances: %u",
         pan_cull_inside_count(0, 8));
   CHECK(pan_cull_inside_count(4, 4) == 4, "4 clip + 4 cull distances: %u",
         pan_cull_inside_count(4, 4));
   CHECK(pan_cull_inside_count(8, 0) == 0, "8 clip distances, no cull: %u",
         pan_cull_inside_count(8, 0));
   CHECK(pan_cull_inside_count(3, 8) == 5, "3 clip + 8 cull distances: %u, want 5",
         pan_cull_inside_count(3, 8));
   CHECK(pan_cull_inside_count(9, 1) == 0, "9 clip distances: %u",
         pan_cull_inside_count(9, 1));
   CHECK(pan_cull_inside_bits(0) == 0 &&
            pan_cull_inside_bits(2) == BITFIELD64_BIT(PAN_CULL_INSIDE_SLOT0) &&
            pan_cull_inside_bits(5) ==
               BITFIELD64_RANGE(PAN_CULL_INSIDE_SLOT0, 2),
         "cull inside slot bits 0x%" PRIx64 " 0x%" PRIx64 " 0x%" PRIx64,
         pan_cull_inside_bits(0), pan_cull_inside_bits(2),
         pan_cull_inside_bits(5));

   /* opt_culldist 的顶点程序与像素着色器：位置、o1 与 o2 两个普通 varying、o3.x 的
    * 裁剪距离与 o3.yz 的剔除距离（CLIP_DIST0）、剔除插值量；像素着色器读 v1 与 v2，
    * 片元键 1 个裁剪距离、2 个剔除距离，两侧都多读写插值量的固定槽。这一项尚未上板。 */
   const uint64_t cull_bits = pan_cull_inside_bits(pan_cull_inside_count(1, 2));

   check_clip_slot_match("opt_culldist", 1, clip_vs | cull_bits, 1, 0,
                         vpidx_fs | cull_bits, VARYING_SLOT_VAR1);
   check_clip_slot_match("opt_culldist", 1, clip_vs | cull_bits, 1, 0,
                         vpidx_fs | cull_bits, VARYING_SLOT_VAR2);

   {
      /* opt_culldist 实例 0 的 0 号顶点：裁剪距离 0.5，剔除距离 (+1, -3) */
      static const float d_probe[8] = {0.5f, 1.0f, -3.0f};
      static const float w_probe[8] = {1.0f, 0.0f};
      /* 2 个裁剪距离、4 个剔除距离跨 CLIP_DIST0 与 CLIP_DIST1 */
      const float d_span[8] = {1.0f, 1.0f, 0.0f, -0.0f, NAN, -1.0f};
      static const float w_span[8] = {1.0f, 1.0f, 0.0f, 0.0f};
      /* 只有剔除距离，6 个，占两个插值量槽 */
      static const float d_cull6[8] = {-1.0f, -1.0f, -1.0f, -1.0f, 2.0f, -2.0f};
      static const float w_cull6[8] = {0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};

      run_vs_cull_case(options, "vs cull case (opt_culldist)", d_probe, 1, 2,
                       w_probe);
      run_vs_cull_case(options, "vs cull case (two slots)", d_span, 2, 4,
                       w_span);
      run_vs_cull_case(options, "vs cull case (cull only)", d_cull6, 0, 6,
                       w_cull6);
   }
   run_fs_cull_case(options);

   /* 没写剔除距离的顶点程序一步不多走 */
   {
      nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_VERTEX, options,
                                                     "tess-compile-vs-nocull");
      nir_store_output(&b, nir_imm_vec4(&b, 0.0, 0.0, 0.0, 1.0),
                       nir_imm_int(&b, 0), .base = 0,
                       .io_semantics.location = VARYING_SLOT_POS,
                       .io_semantics.num_slots = 1, .src_type = nir_type_float32);
      nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));
      b.shader->info.clip_distance_array_size = 2;
      CHECK(!panfrost_nir_store_cull_inside(b.shader, 2,
                                            pan_cull_inside_count(2, 0)),
            "a vertex program without cull distances got cull inside stores");
      ralloc_free(b.shader);
   }

   /* 域的硬件变体是光栅化前的最后一个阶段，按与普通顶点着色器同一取法的键编
    *（pan_shader.c 的 panfrost_build_vs_key，经 panfrost_vs_key_link 填三项）。
    * opt_vp16_ds：16 个视口槽、域只写位置与 o1、o2 两个普通 varying、不写视口号。
    * 多视口的绘制里它要补常量 0 的视口号，片元阶段的逐视口裁剪才取到 16 个槽、按 0 号
    * 视口与 0 号裁剪框裁；不补时槽数为 0，图元只按全部槽的并集裁。这一项尚未上板。 */
   const uint64_t ds_ab = BITFIELD64_BIT(VARYING_SLOT_POS) |
                          BITFIELD64_BIT(VARYING_SLOT_VAR1) |
                          BITFIELD64_BIT(VARYING_SLOT_VAR2);
   const bool ds_multi = pan_viewport_multi_variant(16, false);
   struct panfrost_shader_key ds_key;

   memset(&ds_key, 0, sizeof(ds_key));
   panfrost_vs_key_link(&ds_key.vs, 0, ds_multi, false);

   const bool ds_writes_vp = pan_vs_variant_writes_viewport(
      false, ds_key.vs.multi_viewport, true);

   CHECK(ds_key.vs.multi_viewport && !ds_key.vs.fs_reads_layer &&
            !ds_key.vs.sw_before_gs && !ds_key.vs.sw_before_tcs &&
            !ds_key.vs.is_xfb && ds_key.vs.noperspective_varyings == 0,
         "opt_vp16_ds: the domain hardware key is multi %d, layer copy %d,"
         " sw %d/%d, xfb %d, noperspective 0x%x; want only the multi-viewport"
         " bit",
         ds_key.vs.multi_viewport, ds_key.vs.fs_reads_layer,
         ds_key.vs.sw_before_gs, ds_key.vs.sw_before_tcs, ds_key.vs.is_xfb,
         ds_key.vs.noperspective_varyings);
   CHECK(pan_fs_viewport_scissor_slots(ds_writes_vp) == 16,
         "opt_vp16_ds: the per-viewport scissor sees %u slots, want 16 (the"
         " domain variant must write viewport index 0)",
         pan_fs_viewport_scissor_slots(ds_writes_vp));
   check_draw_slot_match("opt_vp16_ds domain variant", 16, ds_ab, vpidx_fs,
                         VARYING_SLOT_VAR1);

   /* 像素着色器的 linear noperspective 输入（设想值：v1 一个，掩码按 VAR0 起算为
    * 0x2）进域硬件变体的键；改前域的键恒为 0，域一侧不乘 w、像素一侧按
    * noperspective 除，插值错。层号副本与单视口两项同一个入口。 */
   struct panfrost_shader_key np_key;

   memset(&np_key, 0, sizeof(np_key));
   panfrost_vs_key_link(&np_key.vs, 0x2, pan_viewport_multi_variant(1, false),
                        true);
   CHECK(np_key.vs.noperspective_varyings == 0x2,
         "the domain hardware key drops the noperspective mask (0x%x)",
         np_key.vs.noperspective_varyings);
   CHECK(np_key.vs.fs_reads_layer,
         "the domain hardware key drops the layer copy bit");
   CHECK(!np_key.vs.multi_viewport,
         "a one-viewport tessellation draw left the single-viewport domain"
         " variant");

   /* 1 与 32 是 D3D11 的输出控制点边界，4 是探针 tess_cp 的 4 控制点补丁
    *（真实语料的取值） */
   run_case(options, 0);
   run_case(options, 1);
   run_case(options, 4);
   run_case(options, 32);

   /* 算数一遍的外壳变体：外部写删掉、外壳自己的输出保留 */

   /* 域硬件变体与像素通用寄存器 0 的配对（开发板实测 tess_raster），以及域自己
    * 写通用寄存器 0 时不复制（开发板实测 SubD11） */
   run_tes_register_mirror_case(options);
   run_tes_clip_mirror_case(options);
   run_tes_domain_owns_register0_case(options);

   /* 三种域 × 点模式开关 × 补丁号输出开关：点模式只改 poly 补的点大小写，补丁号
    * 输出只加一条 flat 写（像素着色器读 SV_PrimitiveID 的绘制），域本身不变，
    * 组合都要编 */
   static const enum tess_primitive_mode domains[] = {
      TESS_PRIMITIVE_TRIANGLES,
      TESS_PRIMITIVE_QUADS,
      TESS_PRIMITIVE_ISOLINES,
   };
   for (unsigned i = 0; i < ARRAY_SIZE(domains); i++) {
      run_tes_case(options, domains[i], false, false);
      run_tes_case(options, domains[i], false, true);
      run_tes_case(options, domains[i], true, false);
      run_tes_case(options, domains[i], true, true);
   }

   /* 域的软件变体：点模式不进这一份，三种域各一遍 */
   for (unsigned i = 0; i < ARRAY_SIZE(domains); i++)
      run_tes_sw_case(options, domains[i]);

   if (failures) {
      fprintf(stderr, "pan_tess_compile_test: %d check(s) failed\n", failures);
      return 1;
   }

   return 0;
}
