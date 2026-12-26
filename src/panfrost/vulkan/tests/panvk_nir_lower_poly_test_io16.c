/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 阶段间 16 位输入输出与光栅段点大小的离线编译单测用例。
 */
// 文档：VK-RAST-FILL

#include "panvk_nir_lower_poly_test.h"

#include "poly_shaders/sw_vs_spv.h"
#include "poly_shaders/io16_gs_f16_spv.h"
#include "poly_shaders/io16_gs_i16vec4_spv.h"
#include "poly_shaders/io16_tcs_i16_spv.h"
#include "poly_shaders/io16_tes_i16_spv.h"
#include "poly_shaders/io16_vs_f16_spv.h"
#include "poly_shaders/io16_vs_f16vec4_spv.h"
#include "poly_shaders/io16_vs_i16vec2_spv.h"

/* ---- 阶段之间 16 位输入输出（panvk_io16.h） ---- */

/* 程序里 16 位的全局读写各有几条。poly 那一路的读写放宽之后，读写顶点输出缓冲、
 * 外壳输出缓冲的指令一条 16 位的都不该剩：16 位的向量读写按 2 字节一个分量排，
 * 与 poly 的 4 字节步长对不上。 */
static void
count_global_io16(nir_shader *s, unsigned *loads16, unsigned *stores16)
{
   *loads16 = 0;
   *stores16 = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            switch (intr->intrinsic) {
            case nir_intrinsic_load_global:
            case nir_intrinsic_load_global_constant:
               if (intr->def.bit_size == 16)
                  (*loads16)++;
               break;
            case nir_intrinsic_store_global:
               if (nir_src_bit_size(intr->src[0]) == 16)
                  (*stores16)++;
               break;
            default:
               break;
            }
         }
      }
   }
}

/* 写某个槽的第一条 store_output，没有时返回 NULL。 */
static nir_intrinsic_instr *
find_output_store(nir_shader *s, gl_varying_slot location)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic == nir_intrinsic_store_output &&
                nir_intrinsic_io_semantics(intr).location == location)
               return intr;
         }
      }
   }

   return NULL;
}

/* 与 tess_prepare 相同，只是 SPIR-V 先经 spirv_to_nir_vk_for_test。 */
static nir_shader *
io16_tess_prepare(const uint32_t *spv, unsigned words, mesa_shader_stage stage)
{
   nir_shader *nir = spirv_to_nir_vk_for_test(spv, words, stage);
   if (nir == NULL)
      return NULL;

   nir_lower_io_vars_to_temporaries(nir, nir_shader_get_entrypoint(nir),
                                    nir_var_shader_out);
   nir_lower_system_values(nir);
   pan_preprocess_nir(nir, BOARD_GPU_ID);
   nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));

   return nir;
}

/* 各阶段哪一侧经过 poly 的内存，以及 rast 段各槽的分量类型。 */
static void
test_io16_route(void)
{
   static const struct {
      mesa_shader_stage stage;
      bool sw;
      bool inputs;
      bool outputs;
   } want[] = {
      {MESA_SHADER_VERTEX, false, false, false},
      {MESA_SHADER_VERTEX, true, false, true},
      {MESA_SHADER_TESS_CTRL, false, true, true},
      {MESA_SHADER_TESS_EVAL, false, true, false},
      {MESA_SHADER_TESS_EVAL, true, true, true},
      {MESA_SHADER_GEOMETRY, false, true, true},
      {MESA_SHADER_FRAGMENT, false, false, false},
      {MESA_SHADER_COMPUTE, false, false, false},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(want); i++) {
      struct panvk_io16_route r =
         panvk_io16_route_get(want[i].stage, want[i].sw);
      CHECK(r.inputs == want[i].inputs && r.outputs == want[i].outputs,
            "io16 route of stage %d (sw %d): inputs %d outputs %d, want %d %d",
            want[i].stage, want[i].sw, r.inputs, r.outputs, want[i].inputs,
            want[i].outputs);
   }

   /* CTS 的几何用例把 16 位输出写在 location 2（VAR2）；浮点与整数各一个槽。 */
   const struct panvk_io16_slots io16 = {
      .slots = BITFIELD64_BIT(VARYING_SLOT_VAR2) |
               BITFIELD64_BIT(VARYING_SLOT_VAR3),
      .float_slots = BITFIELD64_BIT(VARYING_SLOT_VAR2),
   };

   CHECK(panvk_io16_rast_src_type(VARYING_SLOT_VAR2, io16) == nir_type_float16,
         "a 16-bit float slot must be written back as float16");
   CHECK(panvk_io16_rast_src_type(VARYING_SLOT_VAR3, io16) == nir_type_uint16,
         "a 16-bit integer slot must be written back as uint16");
   CHECK(panvk_io16_rast_src_type(VARYING_SLOT_VAR4, io16) == nir_type_float32,
         "a 32-bit slot must stay float32");
   CHECK(panvk_io16_rast_src_type(VARYING_SLOT_POS, io16) == nir_type_float32,
         "the position must stay float32");

   const struct panvk_io16_slots none = {0, 0};
   CHECK(panvk_io16_rast_src_type(VARYING_SLOT_LAYER, none) == nir_type_uint32 &&
            panvk_io16_rast_src_type(VARYING_SLOT_VIEWPORT, none) ==
               nir_type_uint32 &&
            panvk_io16_rast_src_type(VARYING_SLOT_PRIMITIVE_ID, none) ==
               nir_type_uint32,
         "layer, viewport and primitive ID must stay uint32");
}

/* CTS 几何用例的几何着色器：16 位输出（以及 16 位输入）。poly 拼输出向量时曾因
 * nir_builder 里断言中止，这里调用 panvk_nir_lower_gs 就是复现。 */
static void
run_io16_gs_case(const uint32_t *spv, unsigned words, const char *name,
                 nir_alu_type want_type, unsigned want_comps)
{
   nir_shader *gs = spirv_to_nir_vk_for_test(spv, words, MESA_SHADER_GEOMETRY);
   if (gs == NULL)
      return;

   nir_shader_gather_xfb_info(gs);
   nir_lower_system_values(gs);
   pan_preprocess_nir(gs, BOARD_GPU_ID);
   pan_nir_lower_texture_early(gs, BOARD_GPU_ID);

   struct panvk_gs_nir segs;
   bool lowered = panvk_nir_lower_gs(gs, &segs);

   CHECK(lowered && segs.rast != NULL && segs.pre != NULL,
         "%s: panvk_nir_lower_gs failed", name);
   if (!lowered || segs.rast == NULL || segs.pre == NULL) {
      ralloc_free(segs.count);
      ralloc_free(segs.rast);
      ralloc_free(segs.pre);
      ralloc_free(gs);
      return;
   }

   unsigned loads16, stores16;
   count_global_io16(gs, &loads16, &stores16);
   CHECK(loads16 == 0 && stores16 == 0,
         "%s: the main GS still has %u 16-bit global loads and %u 16-bit "
         "global stores",
         name, loads16, stores16);

   /* rast 写硬件 varying：原来 16 位的槽写回 16 位，片元着色器按 F16 读；位置照旧
    * 32 位。 */
   nir_intrinsic_instr *st = find_output_store(segs.rast, VARYING_SLOT_VAR2);
   CHECK(st != NULL && nir_src_bit_size(st->src[0]) == 16 &&
            nir_src_num_components(st->src[0]) == want_comps &&
            nir_intrinsic_src_type(st) == want_type,
         "%s: rast writes VAR2 as %u x %u bits, type 0x%x; want %u x 16 bits, "
         "type 0x%x",
         name, st ? nir_src_num_components(st->src[0]) : 0,
         st ? nir_src_bit_size(st->src[0]) : 0,
         st ? (unsigned)nir_intrinsic_src_type(st) : 0, want_comps,
         (unsigned)want_type);

   nir_intrinsic_instr *pos = find_output_store(segs.rast, VARYING_SLOT_POS);
   CHECK(pos != NULL && nir_src_bit_size(pos->src[0]) == 32 &&
            nir_intrinsic_src_type(pos) == nir_type_float32,
         "%s: rast must write the position as float32", name);

   const struct panvk_io16_slots want_io16 = {
      .slots = BITFIELD64_BIT(VARYING_SLOT_VAR2),
      .float_slots = want_type == nir_type_float16
                        ? BITFIELD64_BIT(VARYING_SLOT_VAR2)
                        : 0,
   };
   check_rast_outputs_io16(segs.rast, want_io16);

   const bool static_shape = segs.info.shape != POLY_GS_SHAPE_DYNAMIC_INDEXED;

   check_leftover_intrinsics(gs, true, name);
   substitute_sysvals_for_test(gs);
   check_leftover_intrinsics(gs, false, name);
   compile_v10(gs, false, static_shape, name);

   if (segs.count != NULL) {
      substitute_sysvals_for_test(segs.count);
      compile_v10(segs.count, false, false, "io16 gs count");
   }

   substitute_sysvals_for_test(segs.pre);
   compile_v10(segs.pre, false, false, "io16 pre-gs");

   pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
   substitute_sysvals_for_test(segs.rast);
   check_leftover_intrinsics(segs.rast, false, "io16 gs rast");
   compile_v10(segs.rast, false, false, "io16 gs rast");

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(gs);
}

/* CTS 顶点用例的顶点着色器：写 16 位浮点输出。软件变体写顶点输出缓冲，
 * poly_nir_lower_vs_before_gs 要求值是 32 位，否则中止；硬件变体的输出仍是 16 位。 */
static void
test_io16_vs(void)
{
   nir_shader *vs = spirv_to_nir_vk_for_test(io16_vs_f16_spv, IO16_VS_F16_SPV_WORDS,
                                          MESA_SHADER_VERTEX);
   if (vs == NULL)
      return;

   nir_lower_io_vars_to_temporaries(vs, nir_shader_get_entrypoint(vs),
                                    nir_var_shader_out);
   nir_lower_system_values(vs);
   pan_preprocess_nir(vs, BOARD_GPU_ID);
   nir_assign_io_var_locations(vs, nir_var_shader_out);
   nir_lower_io(vs, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);

   nir_shader *hw = nir_shader_clone(NULL, vs);

   /* 软件变体 */
   panvk_nir_postprocess(vs, BOARD_GPU_ID, true);

   unsigned loads16, stores16;
   count_global_io16(vs, &loads16, &stores16);
   CHECK(count_output_io(vs) == 0 && stores16 == 0,
         "io16 sw vs: %u output writes and %u 16-bit global stores are left",
         count_output_io(vs), stores16);

   nir_shader_intrinsics_pass(vs, lower_vs_input_to_attribute,
                              nir_metadata_control_flow, NULL);
   lower_vs_sw_for_test(vs);
   substitute_sysvals_for_test(vs);
   check_leftover_intrinsics(vs, false, "io16 sw vs");
   compile_v10_postprocessed(vs, true, false, "io16 sw vs");
   ralloc_free(vs);

   /* 硬件变体：16 位输出原样留给硬件 varying */
   panvk_nir_postprocess(hw, BOARD_GPU_ID, false);

   nir_intrinsic_instr *st = find_output_store(hw, VARYING_SLOT_VAR2);
   CHECK(st != NULL && nir_src_bit_size(st->src[0]) == 16,
         "io16 hw vs: VAR2 must still be written as 16 bits");

   nir_shader_intrinsics_pass(hw, lower_vs_input_to_attribute,
                              nir_metadata_control_flow, NULL);
   substitute_sysvals_for_test(hw);
   compile_v10_postprocessed(hw, false, false, "io16 hw vs");
   ralloc_free(hw);
}

/* CTS 外壳用例的外壳与域着色器：逐顶点读写 16 位整数。外壳着色器两侧都在 poly 的
 * 缓冲里；域着色器两个变体都从外壳输出缓冲读，软件变体还写顶点输出缓冲（此处
 * 断言中止），硬件变体的输出仍是 16 位。 */
static void
test_io16_tess(void)
{
   unsigned loads16, stores16;

   nir_shader *tcs = io16_tess_prepare(io16_tcs_i16_spv, IO16_TCS_I16_SPV_WORDS,
                                  MESA_SHADER_TESS_CTRL);
   if (tcs != NULL) {
      tess_lower_io(tcs);
      nir_opt_constant_folding(tcs);

      panvk_nir_widen_io16(tcs,
                           panvk_io16_route_get(MESA_SHADER_TESS_CTRL, false));
      (void)poly_nir_lower_tcs(tcs);

      count_global_io16(tcs, &loads16, &stores16);
      CHECK(loads16 == 0 && stores16 == 0,
            "io16 tcs: %u 16-bit global loads and %u 16-bit global stores "
            "are left",
            loads16, stores16);
      CHECK(count_input_io(tcs) == 0 && count_output_io(tcs) == 0,
            "io16 tcs: I/O intrinsics are left after the poly lowering");

      finish_tcs_and_compile(tcs, "io16 tcs");
      ralloc_free(tcs);
   }

   /* 域着色器的硬件变体 */
   nir_shader *hw = io16_tess_prepare(io16_tes_i16_spv, IO16_TES_I16_SPV_WORDS,
                                 MESA_SHADER_TESS_EVAL);
   if (hw != NULL) {
      tess_lower_io(hw);
      panvk_nir_widen_io16(hw,
                           panvk_io16_route_get(MESA_SHADER_TESS_EVAL, false));
      (void)poly_nir_lower_tes(hw, true);
      pan_nir_move_point_size_after_outputs(hw);

      count_global_io16(hw, &loads16, &stores16);
      CHECK(loads16 == 0,
            "io16 tes hw: %u 16-bit loads from the TCS output buffer", loads16);

      nir_intrinsic_instr *st = find_output_store(hw, VARYING_SLOT_VAR2);
      CHECK(st != NULL && nir_src_bit_size(st->src[0]) == 16,
            "io16 tes hw: VAR2 must still be written as 16 bits");

      panvk_nir_lower_poly_intrinsics(hw);
      substitute_sysvals_for_test(hw);
      check_leftover_intrinsics(hw, false, "io16 tes hw");
      compile_v10(hw, false, false, "io16 tes hw");
      ralloc_free(hw);
   }

   /* 域着色器的软件变体 */
   nir_shader *sw = io16_tess_prepare(io16_tes_i16_spv, IO16_TES_I16_SPV_WORDS,
                                 MESA_SHADER_TESS_EVAL);
   if (sw != NULL) {
      tess_lower_io(sw);
      panvk_nir_widen_io16(sw,
                           panvk_io16_route_get(MESA_SHADER_TESS_EVAL, true));
      (void)poly_nir_lower_tes(sw, false);
      (void)poly_nir_lower_vs_before_gs(sw);
      sw->info.stage = MESA_SHADER_VERTEX;
      memset(&sw->info.vs, 0, sizeof(sw->info.vs));

      count_global_io16(sw, &loads16, &stores16);
      CHECK(loads16 == 0 && stores16 == 0,
            "io16 tes sw: %u 16-bit global loads and %u 16-bit global stores "
            "are left",
            loads16, stores16);

      panvk_nir_postprocess(sw, BOARD_GPU_ID, true);
      lower_vs_sw_for_test(sw);
      substitute_sysvals_for_test(sw);
      check_leftover_intrinsics(sw, false, "io16 tes sw");
      compile_v10_postprocessed(sw, true, false, "io16 tes sw");
      ralloc_free(sw);
   }
}

/* 顶点着色器硬件变体的真实 SPIR-V → 与驱动同序的降低 → varying 输出表
 * （pan_nir_collect_varyings 按 PAN_MEDIUMP_VARY_32BIT 收）。返回的 nir_shader 由
 * 调用方 ralloc_free；SPIR-V 解析不了时返回 NULL，info 全零。
 * test_io16_slots 与 test_io16_fs_layout 共用，两处传入同一份真实输入。 */
static nir_shader *
io16_vs_varyings(const uint32_t *spv, unsigned words,
                 struct pan_shader_info *info)
{
   memset(info, 0, sizeof(*info));

   nir_shader *vs = spirv_to_nir_vk_for_test(spv, words, MESA_SHADER_VERTEX);
   if (vs == NULL)
      return NULL;

   nir_lower_io_vars_to_temporaries(vs, nir_shader_get_entrypoint(vs),
                                    nir_var_shader_out);
   nir_lower_system_values(vs);
   pan_preprocess_nir(vs, BOARD_GPU_ID);
   /* panvk_lower_nir 末尾的同一条重收集：outputs_written 从输出变量收出，
    * 要在 nir_lower_io 之前（变量还在时）做，与管线同序。 */
   nir_shader_gather_info(vs, nir_shader_get_entrypoint(vs));
   nir_assign_io_var_locations(vs, nir_var_shader_out);
   nir_lower_io(vs, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);

   pan_nir_collect_varyings(vs, info, PAN_MEDIUMP_VARY_32BIT);
   return vs;
}

/* 顶点着色器硬件变体的 varying 输出表 → 内部两种几何着色器的"16 位槽"掩码
 * （panvk_io16.h 的 panvk_io16_slots_from_varyings）。表的格式由
 * pan_nir_collect_varyings 按每条 store_output 的分量类型填，bifrost 一侧按
 * PAN_MEDIUMP_VARY_32BIT 收；这里的顶点着色器单独降低，不经链接编译时的 16 位
 * mediump 降低（test_mediump_vary16），所以格式的分量是 16 位就等于这个槽声明成
 * 16 位。
 * 传入真实 SPIR-V：CTS 16 位输入输出子组的三种形状（f16vec4 在 location 0、
 * i16vec2 在 location 1、f16 标量在 location 2），核对格式与掩码的两类。 */
static void
test_io16_slots(const uint32_t *spv, unsigned words, const char *name,
                gl_varying_slot slot, enum pipe_format want_format,
                struct panvk_io16_slots want)
{
   struct pan_shader_info info;
   nir_shader *vs = io16_vs_varyings(spv, words, &info);

   if (vs == NULL)
      return;

   /* 表里也排了位置这类内置输出，所以按 location 找这一项，不按下标当槽号。 */
   const struct pan_shader_varying *var = NULL;

   for (unsigned i = 0; i < info.varyings.output_count; i++) {
      if (info.varyings.output[i].location == slot)
         var = &info.varyings.output[i];
   }

   CHECK(var != NULL, "%s: slot %u is not in the %u varying outputs", name,
         slot, info.varyings.output_count);
   CHECK(var == NULL || var->format == want_format,
         "%s: slot %u format %u, want %u", name, slot,
         var != NULL ? (unsigned)var->format : 0u, (unsigned)want_format);

   const struct panvk_io16_slots io16 = panvk_io16_slots_from_varyings(
      info.varyings.output, info.varyings.output_count);

   CHECK(io16.slots == want.slots && io16.float_slots == want.float_slots,
         "%s: io16 slots 0x%" PRIx64 " float 0x%" PRIx64 ", want 0x%" PRIx64
         " float 0x%" PRIx64,
         name, io16.slots, io16.float_slots, want.slots, want.float_slots);

   ralloc_free(vs);
}

/* rast 段写 16 位槽的布局与片元着色器读这个槽的布局对不对得上：两边各自按自己的表
 * 决定每个分量占几个字节，中间没有别的换算，所以同一个槽的字节数必须相同。
 * - rast 段：panvk_io16_rast_src_type 给出的分量类型，四个分量。
 * - 片元着色器：自己的 varying 输入表（pan_nir_collect_varyings）的格式。
 * 片元着色器只按自己的声明编、驱动改不动它，这一条只能靠 rast 段对齐；内部两种几何
 * 着色器加 16 位槽之前 rast 段一律按 32 位写，这里是 16 字节对 8 字节。
 * 掩码取自 io16_vs_f16vec4_spv 的真实 varying 输出表，不是自设的取值。
 */
static void
test_io16_fs_layout(void)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_FRAGMENT, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "io16 fs layout");
   nir_shader *fs = b.shader;

   nir_variable *in = nir_variable_create(
      fs, nir_var_shader_in, glsl_vector_type(GLSL_TYPE_FLOAT16, 4), "in_f16");
   in->data.location = VARYING_SLOT_VAR0;
   in->data.interpolation = INTERP_MODE_SMOOTH;

   /* 这条读要留在 IR 里：varying 输入表由它的 load 产生，下面不运行删死代码的通道。
    * 读到的值本身不用，(void) 是取到的丢弃。 */
   (void)nir_load_var(&b, in);

   nir_variable *out =
      nir_variable_create(fs, nir_var_shader_out, glsl_vec4_type(), "out_c");
   out->data.location = FRAG_RESULT_DATA0;
   nir_store_var(&b, out, nir_imm_vec4(&b, 0.0f, 0.0f, 0.0f, 1.0f), 0xf);

   nir_assign_io_var_locations(fs, nir_var_shader_in);
   nir_assign_io_var_locations(fs, nir_var_shader_out);
   nir_lower_io(fs, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);

   struct pan_shader_info info = {0};

   pan_nir_collect_varyings(fs, &info, PAN_MEDIUMP_VARY_32BIT);

   const struct pan_shader_varying *var = NULL;

   for (unsigned i = 0; i < info.varyings.input_count; i++) {
      if (info.varyings.input[i].location == VARYING_SLOT_VAR0)
         var = &info.varyings.input[i];
   }

   CHECK(var != NULL && var->format == PIPE_FORMAT_R16G16B16A16_FLOAT,
         "io16 fs layout: the fragment shader reads slot %u as format %u, want "
         "%u",
         VARYING_SLOT_VAR0, var != NULL ? (unsigned)var->format : 0u,
         (unsigned)PIPE_FORMAT_R16G16B16A16_FLOAT);

   /* 掩码按绘制时同一条路算：顶点着色器硬件变体的 varying 输出表 →
    * panvk_io16_slots_from_varyings。表由 io16_vs_f16vec4_spv 决定，掩码的计算一漂移，
    * 下面 rast 段写的字节数就对不上，这条用例失败。 */
   struct pan_shader_info vs_info;
   nir_shader *vs =
      io16_vs_varyings(io16_vs_f16vec4_spv, IO16_VS_F16VEC4_SPV_WORDS, &vs_info);
   struct panvk_io16_slots io16 = {0, 0};

   if (vs != NULL)
      io16 = panvk_io16_slots_from_varyings(vs_info.varyings.output,
                                            vs_info.varyings.output_count);

   CHECK(panvk_io16_slot_is16(VARYING_SLOT_VAR0, io16),
         "io16 fs layout: slot %u is not in the 16-bit mask 0x%" PRIx64
         " of the %u varying outputs of the vertex shader",
         VARYING_SLOT_VAR0, io16.slots, vs_info.varyings.output_count);

   if (vs != NULL)
      ralloc_free(vs);

   const unsigned rast_bits = nir_alu_type_get_type_size(
      panvk_io16_rast_src_type(VARYING_SLOT_VAR0, io16));
   const unsigned rast_bytes = 4 * (rast_bits / 8);
   const unsigned fs_bytes =
      var != NULL ? util_format_get_blocksize(var->format) : 0;

   CHECK(rast_bytes == fs_bytes,
         "io16 fs layout: the rast writes %u bytes of slot %u, the fragment "
         "shader reads %u",
         rast_bytes, VARYING_SLOT_VAR0, fs_bytes);

   ralloc_free(fs);
}

/* ---- 顶点段与片元段链接编译时的 16 位 mediump varying ----------------------
 *
 * 两段按驱动的次序降低（pan_nir.h 的 pan_nir_mediump_vary16_*）：先从顶点段的输出
 * 变量取候选槽，片元段 I/O 降低后从候选里选出按 16 位读的槽，顶点段 I/O 降低后按
 * 同一组槽写。槽的设定：
 *   VAR0：两段都是 mediump vec4、平滑插值                    → 16 位
 *   VAR1：两段都是 mediump vec4，片元段拿它当纹理坐标        → 32 位
 *   VAR2：两段都是 mediump vec4，片元段平直插值              → 32 位
 *   VAR3：顶点段两个 mediump vec2（分量 0、2），片元段分量 0 是 mediump、分量 2 是
 *         highp                                              → 32 位
 *   VAR4：顶点段 highp vec4，片元段 mediump vec4             → 32 位（不是候选）
 *   VAR5：两段都是 mediump vec4，片元段 noperspective 插值   → 32 位（顶点段写出
 *         前乘以 w，16 位时会溢出，见 bifrost_compile.c 的 pan_vary16_gather_other）
 * 期望值由上表直接得出：候选 VAR0～VAR3 与 VAR5，片元段降低 VAR0。 */

static nir_variable *
vary16_var(nir_shader *s, nir_variable_mode mode, const struct glsl_type *type,
           unsigned slot, unsigned component, bool mediump,
           enum glsl_interp_mode interp, const char *name)
{
   nir_variable *var = nir_variable_create(s, mode, type, name);

   var->data.location = slot;
   var->data.location_frac = component;
   var->data.precision = mediump ? GLSL_PRECISION_MEDIUM : GLSL_PRECISION_HIGH;
   var->data.interpolation = interp;
   return var;
}

/* xfb 为真时按带流输出的顶点段建（只置 has_transform_feedback_varyings，候选
 * 函数只看这一项与 xfb_info）。返回 I/O 未降低的顶点段。 */
static nir_shader *
vary16_build_vs(bool xfb)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_VERTEX, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "vary16 vs");
   nir_shader *vs = b.shader;
   const struct glsl_type *vec4 = glsl_vec4_type();
   const struct glsl_type *vec2 = glsl_vector_type(GLSL_TYPE_FLOAT, 2);
   nir_def *v4 = nir_imm_vec4(&b, 0.25f, 0.5f, 0.75f, 1.0f);
   nir_def *v2 = nir_imm_vec2(&b, 0.125f, 0.375f);

   nir_store_var(&b,
                 vary16_var(vs, nir_var_shader_out, vec4, VARYING_SLOT_POS, 0,
                            false, INTERP_MODE_NONE, "pos"),
                 v4, 0xf);
   for (unsigned i = 0; i < 3; i++) {
      nir_store_var(&b,
                    vary16_var(vs, nir_var_shader_out, vec4,
                               VARYING_SLOT_VAR0 + i, 0, true, INTERP_MODE_NONE,
                               "m4"),
                    v4, 0xf);
   }
   nir_store_var(&b,
                 vary16_var(vs, nir_var_shader_out, vec2, VARYING_SLOT_VAR3, 0,
                            true, INTERP_MODE_NONE, "m2a"),
                 v2, 0x3);
   nir_store_var(&b,
                 vary16_var(vs, nir_var_shader_out, vec2, VARYING_SLOT_VAR3, 2,
                            true, INTERP_MODE_NONE, "m2b"),
                 v2, 0x3);
   nir_store_var(&b,
                 vary16_var(vs, nir_var_shader_out, vec4, VARYING_SLOT_VAR4, 0,
                            false, INTERP_MODE_NONE, "h4"),
                 v4, 0xf);
   nir_store_var(&b,
                 vary16_var(vs, nir_var_shader_out, vec4, VARYING_SLOT_VAR5, 0,
                            true, INTERP_MODE_NONE, "np4"),
                 v4, 0xf);

   vs->info.has_transform_feedback_varyings = xfb;
   return vs;
}

static nir_shader *
vary16_build_fs(void)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_FRAGMENT, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "vary16 fs");
   nir_shader *fs = b.shader;
   const struct glsl_type *vec4 = glsl_vec4_type();
   const struct glsl_type *vec2 = glsl_vector_type(GLSL_TYPE_FLOAT, 2);

   nir_def *c0 = nir_load_var(
      &b, vary16_var(fs, nir_var_shader_in, vec4, VARYING_SLOT_VAR0, 0, true,
                     INTERP_MODE_SMOOTH, "c0"));
   nir_def *uv = nir_load_var(
      &b, vary16_var(fs, nir_var_shader_in, vec4, VARYING_SLOT_VAR1, 0, true,
                     INTERP_MODE_SMOOTH, "uv"));
   nir_def *c2 = nir_load_var(
      &b, vary16_var(fs, nir_var_shader_in, vec4, VARYING_SLOT_VAR2, 0, true,
                     INTERP_MODE_FLAT, "c2"));
   nir_def *c3a = nir_load_var(
      &b, vary16_var(fs, nir_var_shader_in, vec2, VARYING_SLOT_VAR3, 0, true,
                     INTERP_MODE_SMOOTH, "c3a"));
   nir_def *c3b = nir_load_var(
      &b, vary16_var(fs, nir_var_shader_in, vec2, VARYING_SLOT_VAR3, 2, false,
                     INTERP_MODE_SMOOTH, "c3b"));
   nir_def *c4 = nir_load_var(
      &b, vary16_var(fs, nir_var_shader_in, vec4, VARYING_SLOT_VAR4, 0, true,
                     INTERP_MODE_SMOOTH, "c4"));
   nir_def *c5 = nir_load_var(
      &b, vary16_var(fs, nir_var_shader_in, vec4, VARYING_SLOT_VAR5, 0, true,
                     INTERP_MODE_NOPERSPECTIVE, "c5"));

   /* VAR1 的 x、y 直接当采样坐标（bi_fp32_varying_mask 认的形状）。 */
   nir_tex_instr *tex = nir_tex_instr_create(fs, 1);
   tex->op = nir_texop_tex;
   tex->sampler_dim = GLSL_SAMPLER_DIM_2D;
   tex->coord_components = 2;
   tex->dest_type = nir_type_float32;
   tex->src[0] = nir_tex_src_for_ssa(nir_tex_src_coord, nir_trim_vector(&b, uv, 2));
   nir_def_init(&tex->instr, &tex->def, 4, 32);
   nir_builder_instr_insert(&b, &tex->instr);

   nir_def *sum = nir_fadd(&b, nir_fadd(&b, c0, c2), nir_fadd(&b, c4, &tex->def));
   sum = nir_fadd(&b, sum, c5);
   sum = nir_fadd(&b, sum, nir_vec4(&b, nir_channel(&b, c3a, 0),
                                    nir_channel(&b, c3a, 1),
                                    nir_channel(&b, c3b, 0),
                                    nir_channel(&b, c3b, 1)));
   nir_store_var(&b,
                 vary16_var(fs, nir_var_shader_out, vec4, FRAG_RESULT_DATA0, 0,
                            false, INTERP_MODE_NONE, "out_c"),
                 sum, 0xf);
   return fs;
}

static void
vary16_lower_io(nir_shader *s)
{
   nir_assign_io_var_locations(s, nir_var_shader_in);
   nir_assign_io_var_locations(s, nir_var_shader_out);
   nir_lower_io(s, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);
}

/* 表里 location 为 slot 的一项的分量位宽；没有这一项时为 0。 */
static unsigned
vary16_bits(const struct pan_shader_varying *table, gl_varying_slot slot)
{
   for (unsigned i = 0; i < PAN_MAX_VARYINGS; i++) {
      if (table[i].format != PIPE_FORMAT_NONE && table[i].location == slot)
         return util_format_get_component_bits(table[i].format,
                                               UTIL_FORMAT_COLORSPACE_RGB, 0);
   }
   return 0;
}

/* 降成 16 位的读写不再带 medium_precision；没降的 mediump 读写保留它。 */
static bool
vary16_io_is_16_without_mediump(nir_shader *s, gl_varying_slot slot)
{
   bool found = false, ok = true;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            unsigned bits;

            if (intr->intrinsic == nir_intrinsic_store_output)
               bits = nir_src_bit_size(intr->src[0]);
            else if (intr->intrinsic == nir_intrinsic_load_interpolated_input ||
                     intr->intrinsic == nir_intrinsic_load_input)
               bits = intr->def.bit_size;
            else
               continue;
            if (nir_intrinsic_io_semantics(intr).location != slot)
               continue;
            found = true;
            ok &= bits == 16 && !nir_intrinsic_io_semantics(intr).medium_precision;
         }
      }
   }
   return found && ok;
}

static void
test_mediump_vary16(void)
{
   const uint64_t var = BITFIELD64_BIT(VARYING_SLOT_VAR0);
   const uint64_t want_candidates =
      BITFIELD64_RANGE(VARYING_SLOT_VAR0, 4) |
      BITFIELD64_BIT(VARYING_SLOT_VAR5); /* VAR0～VAR3 与 VAR5 */

   nir_shader *vs = vary16_build_vs(false);
   nir_shader *fs = vary16_build_fs();

   const uint64_t candidates = pan_nir_mediump_vary16_vs_candidates(vs);
   CHECK(candidates == want_candidates,
         "vary16: candidates 0x%" PRIx64 ", want 0x%" PRIx64, candidates,
         want_candidates);

   vary16_lower_io(fs);
   const uint64_t fs_mask = pan_nir_lower_mediump_vary16_fs(fs, candidates);
   CHECK(fs_mask == var,
         "vary16: the fragment stage lowers 0x%" PRIx64 ", want 0x%" PRIx64
         " (VAR0 only: VAR1 is a texture coordinate, VAR2 is flat, VAR3 has a "
         "highp read, VAR4 is not a candidate, VAR5 is noperspective)",
         fs_mask, var);
   nir_validate_shader(fs, "vary16: fragment stage after the lowering");
   CHECK(vary16_io_is_16_without_mediump(fs, VARYING_SLOT_VAR0),
         "vary16: the fragment reads of VAR0 are 16-bit without mediump");

   struct pan_shader_info fs_info = {0};
   pan_nir_collect_varyings(fs, &fs_info, PAN_MEDIUMP_VARY_32BIT);

   /* 顶点段按片元段表里的 16 位槽写（compile_shaders 的同一取法）。 */
   const uint64_t vs_mask = panvk_io16_slots_from_varyings(
                               fs_info.varyings.input, PAN_MAX_VARYINGS)
                               .slots &
                            candidates;
   CHECK(vs_mask == var,
         "vary16: the 16-bit slots of the fragment input table are 0x%" PRIx64
         ", want 0x%" PRIx64,
         vs_mask, var);

   vary16_lower_io(vs);
   CHECK(pan_nir_lower_mediump_vary16_vs(vs, vs_mask),
         "vary16: the vertex stage lowering reports progress");
   nir_validate_shader(vs, "vary16: vertex stage after the lowering");
   CHECK(vary16_io_is_16_without_mediump(vs, VARYING_SLOT_VAR0),
         "vary16: the vertex writes of VAR0 are 16-bit without mediump");

   struct pan_shader_info vs_info = {0};
   pan_nir_collect_varyings(vs, &vs_info, PAN_MEDIUMP_VARY_32BIT);

   /* 两段的每个一般槽位宽相同：VAR0 是 16 位，其余 32 位。 */
   for (unsigned s = VARYING_SLOT_VAR0; s <= VARYING_SLOT_VAR5; s++) {
      const unsigned want = s == VARYING_SLOT_VAR0 ? 16u : 32u;
      const unsigned vb = vary16_bits(vs_info.varyings.output, s);
      const unsigned fb = vary16_bits(fs_info.varyings.input, s);

      CHECK(vb == want && fb == want,
            "vary16: slot VAR%u vertex %u-bit fragment %u-bit, want %u-bit",
            s - VARYING_SLOT_VAR0, vb, fb, want);
   }

   /* 直通与多边形模式几何着色器按顶点段硬件变体的表取 16 位槽（绘制时的同一取
    * 法）：VAR0 在掩码里，rast 段按 16 位写的字节数等于片元段按表读的字节数。 */
   const struct panvk_io16_slots io16 =
      panvk_poly_buffer_io16_slots(vs_info.varyings.output);
   CHECK(io16.slots == var && io16.float_slots == var,
         "vary16: the internal geometry 16-bit mask is 0x%" PRIx64
         " float 0x%" PRIx64 ", want 0x%" PRIx64,
         io16.slots, io16.float_slots, var);
   const unsigned rast_bytes =
      4 * (nir_alu_type_get_type_size(
              panvk_io16_rast_src_type(VARYING_SLOT_VAR0, io16)) / 8);
   CHECK(rast_bytes == 8,
         "vary16: the rast writes %u bytes of VAR0, the fragment stage reads 8",
         rast_bytes);

   ralloc_free(vs);
   ralloc_free(fs);

   /* 带流输出的顶点段：没有候选，两段都保持 32 位。 */
   nir_shader *xfb_vs = vary16_build_vs(true);
   CHECK(pan_nir_mediump_vary16_vs_candidates(xfb_vs) == 0,
         "vary16: a vertex stage with transform feedback has no candidates");
   ralloc_free(xfb_vs);

   /* 没有候选时片元段不改：结果为 0，VAR0 的读仍带 mediump、仍是 32 位。 */
   nir_shader *fs0 = vary16_build_fs();
   vary16_lower_io(fs0);
   CHECK(pan_nir_lower_mediump_vary16_fs(fs0, 0) == 0 &&
            !vary16_io_is_16_without_mediump(fs0, VARYING_SLOT_VAR0),
         "vary16: without candidates the fragment stage is left unchanged");
   ralloc_free(fs0);
}

/* 开发板实测（vkgfx 的 io16poly 与 io16store，两架构读数相同）：诊断行
 * "16-bit slot mask 0x0 (float16 0x0) out of 1 varying outputs"，同时顶点变体的
 * NIR 里 VAR0 的 store_output 是 float16、编译后的 varying 程序是
 * STORE.i64.vary offset:16（四个 16 位分量，8 字节）。合起来那张表的形状是：
 * output_count 为 1（v9+ 只数一般 varying 的槽），下标 0 是位置
 * （R32G32B32A32_UINT，32 位），VAR0 的 R16G16B16A16_FLOAT 在下标 1，落在
 * output_count 之外。这里按开发板这张表原样传给 panvk_io16_slots_from_varyings，
 * count 与绘制时一致给整张表：VAR0 必须进掩码，位置不得进。按 [0, output_count)
 * 扫就是开发板的错法（掩码 0x0），这条用例在按 count 扫描时失败。 */
static void
test_io16_variant_table(void)
{
   struct pan_shader_info hw = {0};

   hw.varyings.output[0] = (struct pan_shader_varying){
      .location = VARYING_SLOT_POS,
      .format = PIPE_FORMAT_R32G32B32A32_UINT,
   };
   hw.varyings.output[1] = (struct pan_shader_varying){
      .location = VARYING_SLOT_VAR0,
      .format = PIPE_FORMAT_R16G16B16A16_FLOAT,
   };
   /* v10 的实值：诊断行的 "out of 1 varying outputs" */
   hw.varyings.output_count = 1;

   const struct panvk_io16_slots io16 = panvk_io16_slots_from_varyings(
      hw.varyings.output, PAN_MAX_VARYINGS);

   CHECK(panvk_io16_slot_is16(VARYING_SLOT_VAR0, io16) &&
            panvk_io16_slot_is_float(VARYING_SLOT_VAR0, io16),
         "io16 variant table: slot %u is not in the 16-bit mask 0x%" PRIx64
         " (float16 0x%" PRIx64 ") of the board's table shape",
         VARYING_SLOT_VAR0, io16.slots, io16.float_slots);
   CHECK(!panvk_io16_slot_is16(VARYING_SLOT_POS, io16),
         "io16 variant table: the position must not enter the 16-bit mask");

   /* 开发板的取法：按 [0, output_count) 扫，扫到的是位置那项，掩码 0x0——
    * 这一条记录的就是开发板实测的失败形态（诊断行 mask 0x0、count 1）。 */
   const struct panvk_io16_slots by_count = panvk_io16_slots_from_varyings(
      hw.varyings.output, hw.varyings.output_count);

   CHECK(by_count.slots == 0 && by_count.float_slots == 0,
         "io16 variant table: the count-scoped scan gives mask 0x%" PRIx64
         " (float16 0x%" PRIx64 "), want the board's empty mask",
         by_count.slots, by_count.float_slots);
}

/* 替身 push 常量：内部几何着色器朝向与剔除的读数在驱动里走推常量（编译进
 * FAU），harness 没有那一环，后端断言 push 常量的 base 必须是 0。替成 0：这些
 * 值只进剔除与朝向的分支，与 varying 写的位宽无关。 */
static bool
stub_push_const(nir_builder *b, nir_intrinsic_instr *intr, UNUSED void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_push_constant)
      return false;
   if (!nir_src_is_const(intr->src[0]))
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def_replace(&intr->def, nir_imm_zero(b, intr->def.num_components,
                                            intr->def.bit_size));
   return true;
}

static void
stub_push_consts_for_test(nir_shader *s)
{
   nir_shader_intrinsics_pass(s, stub_push_const, nir_metadata_control_flow,
                              NULL);
}

/* 顶点着色器硬件变体的编译，次序照 panvk_vX_shader.c 的顶点一支：I/O 降低之前
 * panvk_lower_nir 末尾的 nir_shader_gather_info（outputs_written 从输出变量收出，
 * 必须在变量还在时做），I/O 降低之后后处理（硬件变体做视口变换），输入降成取
 * 属性，替身 sysval（顶点号与实例号替成常量：硬件变体的这两个号由后端按索引
 * 缓冲取，harness 里不接索引缓冲），最后 pan_shader_compile。返回 NIR（调用方
 * 释放），info 带编译后的 varying 输出表。 */
static nir_shader *
io16_hw_variant_compile(const uint32_t *spv, unsigned words,
                        struct pan_shader_info *info)
{
   nir_shader *vs = io16_vs_varyings(spv, words, info);
   if (vs == NULL)
      return NULL;

   nir_shader *hw = nir_shader_clone(NULL, vs);
   ralloc_free(vs);

   panvk_nir_postprocess(hw, BOARD_GPU_ID, false);
   nir_shader_intrinsics_pass(hw, lower_vs_input_to_attribute,
                              nir_metadata_control_flow, NULL);
   nir_inline_sysval(hw, nir_intrinsic_load_vertex_id, 0);
   nir_inline_sysval(hw, nir_intrinsic_load_instance_id, 0);
   substitute_sysvals_for_test(hw);
   check_leftover_intrinsics(hw, false, "io16 hw variant");

   struct pan_compile_inputs inputs = {
      .gpu_id = BOARD_GPU_ID,
      .gpu_variant = 0,
   };
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;

   pan_shader_compile(hw, &inputs, &binary, info);
   util_dynarray_fini(&binary);

   return hw;
}

/* 绘制时的掩码整条链：真实顶点着色器变体按驱动次序编一遍，取编译后的 varying
 * 输出表（绘制时 panvk_poly_buffer_io16_slots 读的就是它），掩码交给两种内部几何着色器
 * 的键，走 panvk_nir_lower_gs，逐槽核对 rast 写该槽的位宽与编译后的 varying 表。
 * 用真实变体而不是手写表：手写表绕过了"绘制时掩码怎么算出来"这一环。
 *
 * 开发板实测（vkgfx 的 io16poly/io16store，两架构相同）：这张表 output_count 1、
 * 按 [0, output_count) 扫掩码得 0x0，内部几何着色器把 VAR0 按 32 位搬，读回
 * (255, 0, 0, 0)。掩码非空时 rast 段把 VAR0 写成四个 16 位分量（8 字节），读回
 * 应为 (255, 0, 128, 255)。 */
static void
test_io16_internal_gs_mask(void)
{
   struct pan_shader_info compiled;
   nir_shader *hw = io16_hw_variant_compile(io16_vs_f16vec4_spv,
                                            IO16_VS_F16VEC4_SPV_WORDS,
                                            &compiled);

   if (hw == NULL) {
      CHECK(false, "io16 gs mask: the vertex shader SPIR-V did not lower");
      return;
   }

   /* 开发板实值：诊断行的 "out of 1 varying outputs"；下标 0 是位置，
    * VAR0 的 16 位项在下标 1（开发板的 varying 程序 STORE.i64.vary offset:16）。
    * output_count 在 v9+ 只数一般 varying，不含下标 0 的位置项，所以下标 1 的
    * 表项在计数之外——这正是掩码按计数扫表时算成 0x0 的原因。 */
   CHECK(compiled.varyings.output_count == 1,
         "io16 gs mask: the compiled vertex variant counts %u general "
         "varying outputs, want 1",
         compiled.varyings.output_count);
   CHECK(compiled.varyings.output[0].location == VARYING_SLOT_POS,
         "io16 gs mask: table entry 0 is slot %u, want the position",
         (unsigned)compiled.varyings.output[0].location);
   CHECK(compiled.varyings.output[1].location == VARYING_SLOT_VAR0 &&
            compiled.varyings.output[1].format ==
               PIPE_FORMAT_R16G16B16A16_FLOAT,
         "io16 gs mask: table entry 1 is slot %u format %s, want slot %u as "
         "four 16-bit floats",
         (unsigned)compiled.varyings.output[1].location,
         util_format_name(compiled.varyings.output[1].format),
         VARYING_SLOT_VAR0);

   /* 与绘制时同一条调用：扫整张表，再去掉点大小（这个着色器不写点大小，去掉不起
    * 作用） */
   const struct panvk_io16_slots io16 =
      panvk_poly_buffer_io16_slots(compiled.varyings.output);

   CHECK(panvk_io16_slot_is16(VARYING_SLOT_VAR0, io16),
         "io16 gs mask: the compiled vertex variant table does not mark slot "
         "%u as 16-bit (mask 0x%" PRIx64 "); the internal geometry shaders "
         "then move it as 32 bits",
         VARYING_SLOT_VAR0, io16.slots);

   ralloc_free(hw);

   /* 对照组：输出全是 32 位的真实顶点着色器，掩码必须为空 */
   struct pan_shader_info ctrl_info;
   nir_shader *ctrl =
      io16_hw_variant_compile(sw_vs_spv, SW_VS_SPV_WORDS, &ctrl_info);

   if (ctrl != NULL) {
      const struct panvk_io16_slots ctrl_io16 = panvk_io16_slots_from_varyings(
         ctrl_info.varyings.output, PAN_MAX_VARYINGS);

      CHECK(ctrl_io16.slots == 0 && ctrl_io16.float_slots == 0,
            "io16 gs mask: the 32-bit vertex variant produced mask 0x%" PRIx64
            " (float16 0x%" PRIx64 "), want empty",
            ctrl_io16.slots, ctrl_io16.float_slots);

      ralloc_free(ctrl);
   }

   const uint64_t outputs = BITFIELD64_BIT(VARYING_SLOT_POS) |
                            BITFIELD64_BIT(VARYING_SLOT_VAR0);
   const uint16_t xfb_stride[MAX_XFB_BUFFERS] = {0};
   struct panvk_passthrough_gs_key pass_key;
   struct panvk_polygon_mode_gs_key poly_key;

   panvk_passthrough_gs_key_init(&pass_key, MESA_PRIM_TRIANGLES, outputs, io16,
                                 0, 0, NULL, xfb_stride);
   panvk_polygon_mode_gs_key_init(&poly_key, MESA_PRIM_TRIANGLES, outputs,
                                  io16, 0, 0, false);

   /* 开发板实测：开发板该次绘制掩码算成 0x0，两种键的哈希是 0xcf48e479（多边形
    * 模式）与 0xed9ecf4c（直通）。用同一组图元、输出位、距离个数按空掩码填键，
    * 哈希必须逐位对上：键字段有一处与开发板不同，哈希就不是这两个值。直通的键
    * 里 xfb_stride 由 8 位改成了 16 位（A4.1），没有流输出时键的字节数仍含这一
    * 项、多了 4 字节，哈希随之从开发板记录的 0x61b3be61 变成 0xed9ecf4c；多边形
    * 模式键在 xfb_stride 之前结束，字节数与哈希不变。正确的掩码是 {VAR0}，哈希随
    * 之不同——设备级缓存按新键生成新的着色器，rast 段才会收窄。 */
   const struct panvk_io16_slots board_mask = {0, 0};
   struct panvk_passthrough_gs_key pass_board;
   struct panvk_polygon_mode_gs_key poly_board;

   panvk_passthrough_gs_key_init(&pass_board, MESA_PRIM_TRIANGLES, outputs,
                                 board_mask, 0, 0, NULL, xfb_stride);
   panvk_polygon_mode_gs_key_init(&poly_board, MESA_PRIM_TRIANGLES, outputs,
                                  board_mask, 0, 0, false);

   CHECK(panvk_polygon_mode_gs_key_hash(&poly_board) == 0xcf48e479u,
         "io16 gs mask: polygon mode key hash 0x%08x with the board's empty "
         "mask, want 0xcf48e479",
         panvk_polygon_mode_gs_key_hash(&poly_board));
   CHECK(panvk_passthrough_gs_key_hash(&pass_board) == 0xed9ecf4cu,
         "io16 gs mask: passthrough key hash 0x%08x with the board's empty "
         "mask, want 0xed9ecf4c",
         panvk_passthrough_gs_key_hash(&pass_board));
   CHECK(panvk_polygon_mode_gs_key_hash(&poly_key) != 0xcf48e479u &&
            panvk_passthrough_gs_key_hash(&pass_key) != 0xed9ecf4cu,
         "io16 gs mask: the fixed mask must give different keys than the "
         "board's empty-mask ones");

   for (unsigned i = 0; i < 2; i++) {
      const bool polygon = i == 1;
      const char *name = polygon ? "io16 gs mask poly" : "io16 gs mask pass";

      nir_builder b = nir_builder_init_simple_shader(
         MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
         "%s", name);

      if (polygon) {
         static const struct panvk_polygon_mode_gs_layout layout = {
            .sysval_base = 0x1000,
            .cull_mode_offset = 0x10,
            .front_ccw_offset = 0x14,
            .viewport_addr_offset = 0x18,
            .viewport_count_offset = 0x20,
            .viewport_scale_offset = 0x28,
            .viewport_entry_stride = 32,
         };

         panvk_nir_polygon_mode_gs(&b, &poly_key, &layout);
      } else {
         panvk_nir_passthrough_gs(&b, &pass_key);
      }

      struct panvk_gs_nir segs;
      const bool lowered = panvk_nir_lower_gs(b.shader, &segs);

      CHECK(lowered && segs.rast != NULL, "%s: lowering failed", name);
      if (!lowered || segs.rast == NULL) {
         ralloc_free(segs.count);
         ralloc_free(segs.rast);
         ralloc_free(segs.pre);
         ralloc_free(b.shader);
         continue;
      }

      nir_intrinsic_instr *st = find_output_store(segs.rast, VARYING_SLOT_VAR0);

      CHECK(st != NULL && nir_src_bit_size(st->src[0]) == 16 &&
               nir_src_num_components(st->src[0]) == 4 &&
               nir_intrinsic_src_type(st) == nir_type_float16,
            "%s: the rast writes slot %u as %u x %u bits (type 0x%x), want 4 x "
            "16 bits float16: the 16-bit mask did not reach the rast output "
            "fixup",
            name, VARYING_SLOT_VAR0,
            st ? nir_src_num_components(st->src[0]) : 0,
            st ? nir_src_bit_size(st->src[0]) : 0,
            st ? (unsigned)nir_intrinsic_src_type(st) : 0);

      /* 编译后的 rast varying 表也必须是 16 位：驱动按它排 varying 槽。表的下标
       * 含位置，v9+ 的计数不含，按位置扫整张表找。 */
      /* 驱动编 rast 段的次序（panvk_vX_shader.c 的几何一支）：poly 新建的 rast 先
       * pan_preprocess_nir，panvk_compile_nir 再 panvk_nir_postprocess（内部含
       * pan_postprocess_nir 的常量除法降低，rast 里的 udiv/umod 在这里降掉），
       * 替身 sysval 与 push 常量（驱动在 panvk_compile_nir 里换成 FAU，harness
       * 没有那一环），pan_shader_compile。 */
      pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
      panvk_nir_postprocess(segs.rast, BOARD_GPU_ID, false);
      substitute_sysvals_for_test(segs.rast);
      stub_push_consts_for_test(segs.rast);

      struct pan_compile_inputs inputs = {
         .gpu_id = BOARD_GPU_ID,
         .gpu_variant = 0,
      };
      struct util_dynarray rast_binary = UTIL_DYNARRAY_INIT;
      struct pan_shader_info rast_info;

      pan_shader_compile(segs.rast, &inputs, &rast_binary, &rast_info);
      util_dynarray_fini(&rast_binary);

      const struct pan_shader_varying *var = NULL;

      for (unsigned v = 0; v < PAN_MAX_VARYINGS; v++) {
         if (rast_info.varyings.output[v].location == VARYING_SLOT_VAR0 &&
             rast_info.varyings.output[v].format != PIPE_FORMAT_NONE)
            var = &rast_info.varyings.output[v];
      }

      CHECK(var != NULL && util_format_get_blocksize(var->format) == 8,
            "%s: the compiled rast table records slot %u as %s, want four "
            "16-bit components (8 bytes)",
            name, VARYING_SLOT_VAR0,
            var != NULL ? util_format_name(var->format) : "nothing");

      ralloc_free(segs.count);
      ralloc_free(segs.rast);
      ralloc_free(segs.pre);
      ralloc_free(b.shader);
   }
}

/* 开发板 vkf2-rep/c5 与 c1 的顶点着色器：写 gl_Position、gl_PointSize 与一个一般
 * varying；sidefx 为真时再写一次存储缓冲（c1 的 imageStore 在驱动里同样记成写内存）。
 * 按驱动次序编成硬件变体，返回编译后的 varying 输出表。 */
static nir_shader *
point_size_vs_compile(bool sidefx, struct pan_shader_info *info)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_VERTEX, pan_get_nir_shader_compiler_options(GPU_ARCH),
      sidefx ? "psiz sidefx vs" : "psiz vs");
   nir_shader *vs = b.shader;

   nir_variable *pos = nir_variable_create(vs, nir_var_shader_out,
                                           glsl_vec4_type(), "gl_Position");
   pos->data.location = VARYING_SLOT_POS;

   nir_variable *psiz = nir_variable_create(vs, nir_var_shader_out,
                                            glsl_float_type(), "gl_PointSize");
   psiz->data.location = VARYING_SLOT_PSIZ;

   nir_variable *col = nir_variable_create(vs, nir_var_shader_out,
                                           glsl_vec4_type(), "out_color");
   col->data.location = VARYING_SLOT_VAR0;

   nir_store_var(&b, pos, nir_imm_vec4(&b, 0.0f, 0.0f, 0.0f, 1.0f), 0xf);
   nir_store_var(&b, psiz, nir_imm_float(&b, 1.0f), 0x1);
   nir_store_var(&b, col, nir_imm_vec4(&b, 1.0f, 0.0f, 0.0f, 1.0f), 0xf);

   if (sidefx) {
      b.cursor = nir_before_block(nir_start_block(nir_shader_get_entrypoint(vs)));
      nir_store_global(&b, nir_imm_int(&b, 1), nir_imm_int64(&b, 0x1000),
                       .write_mask = 0x1);
   }

   nir_lower_io_vars_to_temporaries(vs, nir_shader_get_entrypoint(vs),
                                    nir_var_shader_out);
   nir_lower_system_values(vs);
   pan_preprocess_nir(vs, BOARD_GPU_ID);
   nir_shader_gather_info(vs, nir_shader_get_entrypoint(vs));
   nir_assign_io_var_locations(vs, nir_var_shader_out);
   nir_lower_io(vs, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);

   memset(info, 0, sizeof(*info));

   nir_shader *hw = nir_shader_clone(NULL, vs);
   ralloc_free(vs);

   panvk_nir_postprocess(hw, BOARD_GPU_ID, false);
   substitute_sysvals_for_test(hw);

   struct pan_compile_inputs inputs = {
      .gpu_id = BOARD_GPU_ID,
      .gpu_variant = 0,
   };
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;

   pan_shader_compile(hw, &inputs, &binary, info);
   util_dynarray_fini(&binary);
   return hw;
}

/* 内部几何着色器的一个键：生成、拆段、核对 rast 把点大小按 32 位写，再按驱动的
 * 次序编 rast 段。掩码里含点大小时这一步会中止：rast 先把它收窄成 16 位，后端
 * nir_lower_point_size 用 32 位常量夹取，触发 nir_builder 的位宽断言。 */
static void
compile_point_size_rast(const struct panvk_passthrough_gs_key *pass_key,
                        const struct panvk_polygon_mode_gs_key *poly_key,
                        const char *name)
{
   static const struct panvk_polygon_mode_gs_layout layout = {
      .sysval_base = 0x1000,
      .cull_mode_offset = 0x10,
      .front_ccw_offset = 0x14,
      .viewport_addr_offset = 0x18,
      .viewport_count_offset = 0x20,
      .viewport_scale_offset = 0x28,
      .viewport_entry_stride = 32,
   };

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "%s", name);

   if (pass_key != NULL)
      panvk_nir_passthrough_gs(&b, pass_key);
   else
      panvk_nir_polygon_mode_gs(&b, poly_key, &layout);

   struct panvk_gs_nir segs;
   const bool lowered = panvk_nir_lower_gs(b.shader, &segs);

   CHECK(lowered && segs.rast != NULL, "%s: lowering failed", name);

   if (lowered && segs.rast != NULL) {
      nir_intrinsic_instr *st = find_output_store(segs.rast, VARYING_SLOT_PSIZ);

      CHECK(st != NULL && nir_src_bit_size(st->src[0]) == 32,
            "%s: the rast writes the point size as %u bits, want 32",
            name, st != NULL ? nir_src_bit_size(st->src[0]) : 0);

      pan_preprocess_nir(segs.rast, BOARD_GPU_ID);
      panvk_nir_postprocess(segs.rast, BOARD_GPU_ID, false);
      substitute_sysvals_for_test(segs.rast);
      stub_push_consts_for_test(segs.rast);

      struct pan_compile_inputs inputs = {
         .gpu_id = BOARD_GPU_ID,
         .gpu_variant = 0,
      };
      struct util_dynarray rast_binary = UTIL_DYNARRAY_INIT;
      struct pan_shader_info rast_info;

      pan_shader_compile(segs.rast, &inputs, &rast_binary, &rast_info);
      util_dynarray_fini(&rast_binary);
   }

   ralloc_free(segs.count);
   ralloc_free(segs.rast);
   ralloc_free(segs.pre);
   ralloc_free(b.shader);
}

/* 写 gl_PointSize 的顶点着色器走三条模拟路径：没有几何着色器的邻接拓扑（开发板
 * vkf2-rep/c5）、写内存的顶点着色器（c1）、没有几何着色器的流输出。三条都绑内部
 * 直通几何着色器，都按顶点着色器硬件变体的 varying 输出表算 16 位槽掩码；多边形
 * 模式那条用同一个掩码。硬件变体的表把点大小记成 16 位（后端把点大小收窄成 f16），
 * 软件变体写进顶点输出缓冲的却是 32 位浮点，所以键里要去掉这一位
 * （panvk_poly_buffer_io16_slots）。不去掉时 rast 段先把点大小收窄成 16 位，后端
 * 随后的 nir_lower_point_size 用 32 位常量夹取，触发 nir_builder 的位宽断言（开发
 * 板实测：这些用例以 0xC0000409 中止）。
 *
 * 流输出那一条的顶点着色器与邻接那条相同：流输出声明只进直通几何着色器的键，不进
 * 掩码，所以这里只按带流输出的键编一遍。
 */
static void
test_point_size_mask(void)
{
   static const struct {
      const char *what;
      bool sidefx;
      bool xfb;
      enum mesa_prim prim;
   } cases[] = {
      {"psiz adjacency", false, false, MESA_PRIM_TRIANGLES_ADJACENCY},
      {"psiz sidefx", true, false, MESA_PRIM_TRIANGLES},
      {"psiz xfb", false, true, MESA_PRIM_TRIANGLES},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const char *what = cases[i].what;
      struct pan_shader_info info;
      nir_shader *hw = point_size_vs_compile(cases[i].sidefx, &info);

      /* 硬件变体的表把点大小记成 16 位；位置与一般 varying 记成 32 位。 */
      const struct pan_shader_varying *psiz_var = NULL;

      for (unsigned v = 0; v < PAN_MAX_VARYINGS; v++) {
         if (info.varyings.output[v].location == VARYING_SLOT_PSIZ &&
             info.varyings.output[v].format != PIPE_FORMAT_NONE)
            psiz_var = &info.varyings.output[v];
      }

      CHECK(psiz_var != NULL && psiz_var->format == PIPE_FORMAT_R16_FLOAT,
            "%s: the compiled vertex table records the point size as %s", what,
            psiz_var != NULL ? util_format_name(psiz_var->format) : "nothing");

      /* 绘制时的取法：扫整张表，再按 panvk_poly_buffer_io16_slots 去掉点大小。 */
      const struct panvk_io16_slots from_hw =
         panvk_io16_slots_from_varyings(info.varyings.output, PAN_MAX_VARYINGS);
      const struct panvk_io16_slots io16 =
         panvk_poly_buffer_io16_slots(info.varyings.output);

      CHECK(panvk_io16_slot_is16(VARYING_SLOT_PSIZ, from_hw),
            "%s: the varying table does not mark the point size as 16-bit "
            "(mask 0x%" PRIx64 ")", what, from_hw.slots);

      /* 回退之前的取法：按 [0, output_count) 扫表。这张表的 output_count 只数一般
       * varying（VAR0），位置与点大小都在计数之外，掩码为空——所以回退之前这三类
       * 用例不中止。扫描范围改成整张表之后点大小才进掩码。 */
      const struct panvk_io16_slots by_count = panvk_io16_slots_from_varyings(
         info.varyings.output, info.varyings.output_count);

      CHECK(by_count.slots == 0 && by_count.float_slots == 0,
            "%s: the count-scoped scan gives mask 0x%" PRIx64
            " (float16 0x%" PRIx64 "), want empty", what, by_count.slots,
            by_count.float_slots);
      CHECK(!panvk_io16_slot_is16(VARYING_SLOT_PSIZ, io16),
            "%s: the point size is still a 16-bit slot (mask 0x%" PRIx64 ")",
            what, io16.slots);
      CHECK(!panvk_io16_slot_is16(VARYING_SLOT_POS, io16) &&
               !panvk_io16_slot_is16(VARYING_SLOT_VAR0, io16),
            "%s: a 32-bit output entered the slot mask 0x%" PRIx64, what,
            io16.slots);

      const uint64_t outputs = BITFIELD64_BIT(VARYING_SLOT_POS) |
                               BITFIELD64_BIT(VARYING_SLOT_PSIZ) |
                               BITFIELD64_BIT(VARYING_SLOT_VAR0);
      /* 键与流输出信息都按"最多一个流输出项"留空间：MSVC 不支持边长数组。 */
      union {
         struct panvk_passthrough_gs_key key;
         uint8_t bytes[sizeof(struct panvk_passthrough_gs_key) +
                       sizeof(nir_xfb_output_info)];
      } pass_key_mem;
      union {
         nir_xfb_info info;
         uint8_t bytes[sizeof(nir_xfb_info) + sizeof(nir_xfb_output_info)];
      } xfb_mem = {0};
      uint16_t xfb_stride[MAX_XFB_BUFFERS] = {0};
      struct panvk_polygon_mode_gs_key poly_key;

      if (cases[i].xfb) {
         nir_xfb_info *xfb_info = &xfb_mem.info;

         xfb_info->buffers_written = 1;
         xfb_info->streams_written = 1;
         xfb_info->buffers[0].stride = 48;
         xfb_info->buffers[0].varying_count = 1;
         xfb_info->buffer_to_stream[0] = 0;
         xfb_info->output_count = 1;
         xfb_info->outputs[0] = (nir_xfb_output_info){
            .buffer = 0,
            .offset = 0,
            .location = VARYING_SLOT_VAR0,
            .component_mask = 0xf,
         };

         for (unsigned s = 0; s < MAX_XFB_BUFFERS; s++)
            xfb_stride[s] = (uint16_t)(xfb_info->buffers[s].stride / 4);
      }

      panvk_passthrough_gs_key_init(
         &pass_key_mem.key, cases[i].prim, outputs, io16, 0, 0,
         cases[i].xfb ? &xfb_mem.info : NULL, xfb_stride);
      panvk_polygon_mode_gs_key_init(&poly_key, MESA_PRIM_TRIANGLES, outputs,
                                     io16, 0, 0, false);

      compile_point_size_rast(&pass_key_mem.key, NULL, what);
      compile_point_size_rast(NULL, &poly_key, what);

      ralloc_free(hw);
   }
}

/* An application GS that writes gl_PointSize while emitting a non-points
 * primitive must not keep PSIZ in rast.  Otherwise the backend emits a PSIZ
 * store for a rasterizer that uses the basic position FIFO, where the store
 * lands in the next vertex's position slot.  Points output still needs PSIZ,
 * and internal GSs use PSIZ as an ordinary passthrough output.  When XFB
 * captures PSIZ, the rast XFB store must still read the real PSIZ value.
 */
static nir_shader *
build_gs_rast_psiz(enum mesa_prim output_prim, bool internal, bool xfb_psiz)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_GEOMETRY, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "gs rast psiz");
   nir_shader *s = b.shader;

   /* Application shaders come from SPIR-V and are not marked internal. */
   s->info.internal = internal;
   s->info.gs.input_primitive = MESA_PRIM_TRIANGLES;
   s->info.gs.output_primitive = output_prim;
   s->info.gs.vertices_in = 3;
   s->info.gs.vertices_out = 3;
   s->info.gs.invocations = 1;
   s->info.gs.active_stream_mask = 1;

   nir_variable *pos = nir_create_variable_with_location(
      s, nir_var_shader_out, VARYING_SLOT_POS, glsl_vec4_type());
   nir_variable *psiz = nir_create_variable_with_location(
      s, nir_var_shader_out, VARYING_SLOT_PSIZ, glsl_float_type());
   nir_variable *col = nir_create_variable_with_location(
      s, nir_var_shader_out, VARYING_SLOT_VAR0, glsl_vec4_type());
   col->data.interpolation = INTERP_MODE_FLAT;

   nir_store_var(&b, pos, nir_imm_vec4(&b, 0.0f, 0.0f, 0.0f, 1.0f), 0xf);
   nir_store_var(&b, psiz, nir_imm_float(&b, 1.0f), 0x1);
   nir_store_var(&b, col, nir_imm_vec4(&b, 1.0f, 0.0f, 0.0f, 1.0f), 0xf);
   nir_emit_vertex(&b, 0);
   nir_end_primitive(&b, 0);

   if (xfb_psiz) {
      nir_xfb_info *xfb = ralloc_size(s, nir_xfb_info_size(2));
      memset(xfb, 0, nir_xfb_info_size(2));
      xfb->buffers_written = 1;
      xfb->streams_written = 1;
      xfb->buffers[0].stride = 20;
      xfb->buffers[0].varying_count = 2;
      xfb->buffer_to_stream[0] = 0;
      xfb->output_count = 2;
      xfb->outputs[0] = (nir_xfb_output_info){
         .buffer = 0,
         .offset = 0,
         .location = VARYING_SLOT_POS,
         .component_mask = 0xf,
      };
      xfb->outputs[1] = (nir_xfb_output_info){
         .buffer = 0,
         .offset = 16,
         .location = VARYING_SLOT_PSIZ,
         .component_mask = 0x1,
      };
      s->xfb_info = xfb;
      s->info.has_transform_feedback_varyings = true;
   }

   pan_preprocess_nir(s, BOARD_GPU_ID);
   return s;
}

struct psiz_def_probe {
   bool reads_selected;
   bool reads_undef;
   unsigned budget;
};

static bool
probe_psiz_src(nir_src *src, void *data);

static void
probe_psiz_def(nir_def *def, struct psiz_def_probe *probe)
{
   if (def == NULL || probe->budget == 0)
      return;
   probe->budget--;

   nir_instr *instr = nir_def_instr(def);
   if (instr->type == nir_instr_type_undef) {
      probe->reads_undef = true;
      return;
   }

   if (instr->type == nir_instr_type_intrinsic) {
      nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
      if (intr->intrinsic == nir_intrinsic_load_deref) {
         nir_deref_instr *deref = nir_src_as_deref(intr->src[0]);
         if (deref != NULL && deref->var != NULL &&
             deref->var->name != NULL &&
             strstr(deref->var->name, "PSIZ-selected") != NULL)
            probe->reads_selected = true;
      }
   }

   (void)nir_foreach_src(instr, probe_psiz_src, probe);
}

static bool
probe_psiz_src(nir_src *src, void *data)
{
   probe_psiz_def(src->ssa, data);
   return true;
}

/* Count the XFB store_globals whose value comes from the selected PSIZ
 * variable, and report whether any global store source reaches an undef. */
static unsigned
count_xfb_psiz_stores(nir_shader *s, bool *any_undef)
{
   unsigned n = 0;
   *any_undef = false;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic ||
                nir_instr_as_intrinsic(instr)->intrinsic !=
                   nir_intrinsic_store_global)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            struct psiz_def_probe probe = {.budget = 256};
            probe_psiz_def(intr->src[0].ssa, &probe);
            if (probe.reads_selected)
               n++;
            if (probe.reads_undef)
               *any_undef = true;
         }
      }
   }

   return n;
}

void
test_gs_rast_point_size(void)
{
   static const struct {
      const char *name;
      enum mesa_prim prim;
      bool internal;
      bool xfb_psiz;
      bool want_psiz;
   } cases[] = {
      {"gs rast strip psiz", MESA_PRIM_TRIANGLE_STRIP, false, false, false},
      {"gs rast points psiz", MESA_PRIM_POINTS, false, false, true},
      {"gs rast strip xfb psiz", MESA_PRIM_TRIANGLE_STRIP, false, true, false},
      {"gs rast internal strip psiz", MESA_PRIM_TRIANGLE_STRIP, true, false,
       true},
      {"gs rast internal points psiz", MESA_PRIM_POINTS, true, false, true},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const char *name = cases[i].name;
      nir_shader *gs =
         build_gs_rast_psiz(cases[i].prim, cases[i].internal, cases[i].xfb_psiz);
      struct panvk_gs_nir segs;

      memset(&segs, 0, sizeof(segs));
      bool lowered = panvk_nir_lower_gs(gs, &segs);
      CHECK(lowered && segs.rast != NULL, "%s: panvk_nir_lower_gs failed",
            name);
      if (!lowered || segs.rast == NULL) {
         free_segs(&segs);
         ralloc_free(gs);
         continue;
      }

      const bool has_psiz =
         (segs.rast->info.outputs_written &
          BITFIELD64_BIT(VARYING_SLOT_PSIZ)) != 0;
      CHECK(has_psiz == cases[i].want_psiz,
            "%s: rast outputs_written 0x%" PRIx64 " %s PSIZ, want %s", name,
            segs.rast->info.outputs_written,
            has_psiz ? "has" : "lacks",
            cases[i].want_psiz ? "PSIZ" : "no PSIZ");
      CHECK((find_output_store(segs.rast, VARYING_SLOT_PSIZ) != NULL) ==
               cases[i].want_psiz,
            "%s: rast PSIZ store should be %s", name,
            cases[i].want_psiz ? "present" : "stripped");
      check_rast_outputs(segs.rast);

      if (cases[i].xfb_psiz) {
         bool any_undef = false;
         const unsigned n = count_xfb_psiz_stores(segs.rast, &any_undef);
         const unsigned want_n =
            (unsigned)mesa_vertices_per_prim(cases[i].prim);
         CHECK(n == want_n && !any_undef,
               "%s: %u XFB global stores read PSIZ-selected%s, want %u and no "
               "undef source",
               name, n, any_undef ? " (with undef)" : "", want_n);
      }

      free_segs(&segs);
      ralloc_free(gs);
   }

   printf("gs rast point size: ok\n");
   fflush(stdout);
}

void
test_io16(void)
{
   test_io16_route();
   test_io16_vs();
   test_io16_fs_layout();
   test_mediump_vary16();

   /* 绘制时的掩码来路：开发板实表形状与真实变体编译后的表 → 两种内部几何着色器 */
   test_io16_variant_table();
   test_io16_internal_gs_mask();
   test_point_size_mask();

   run_io16_gs_case(io16_gs_f16_spv, IO16_GS_F16_SPV_WORDS, "io16 gs f16",
                    nir_type_float16, 4);
   run_io16_gs_case(io16_gs_i16vec4_spv, IO16_GS_I16VEC4_SPV_WORDS,
                    "io16 gs i16vec4", nir_type_uint16, 4);
   test_io16_tess();

   /* 16 位槽掩码：CTS 的三种向量与标量形状各算一遍。 */
   const struct panvk_io16_slots f16vec4 = {
      .slots = BITFIELD64_BIT(VARYING_SLOT_VAR0),
      .float_slots = BITFIELD64_BIT(VARYING_SLOT_VAR0),
   };

   test_io16_slots(io16_vs_f16vec4_spv, IO16_VS_F16VEC4_SPV_WORDS,
                   "io16 vs f16vec4", VARYING_SLOT_VAR0,
                   PIPE_FORMAT_R16G16B16A16_FLOAT, f16vec4);

   /* 16 位整数输出在顶点阶段的表里也记成浮点格式（pan_nir_collect_varyings.c 的
    * auto32 判断只分 32 位与 16 位），后端写 varying 时 16 位一律用 F16 格式，
    * 所以掩码的浮点与整数两类是同一组槽（见 panvk_io16.h）。 */
   const struct panvk_io16_slots i16vec2 = {
      .slots = BITFIELD64_BIT(VARYING_SLOT_VAR1),
      .float_slots = BITFIELD64_BIT(VARYING_SLOT_VAR1),
   };

   test_io16_slots(io16_vs_i16vec2_spv, IO16_VS_I16VEC2_SPV_WORDS,
                   "io16 vs i16vec2", VARYING_SLOT_VAR1,
                   PIPE_FORMAT_R16G16_FLOAT, i16vec2);

   const struct panvk_io16_slots f16 = {
      .slots = BITFIELD64_BIT(VARYING_SLOT_VAR2),
      .float_slots = BITFIELD64_BIT(VARYING_SLOT_VAR2),
   };

   test_io16_slots(io16_vs_f16_spv, IO16_VS_F16_SPV_WORDS, "io16 vs f16",
                   VARYING_SLOT_VAR2, PIPE_FORMAT_R16_FLOAT, f16);
}

