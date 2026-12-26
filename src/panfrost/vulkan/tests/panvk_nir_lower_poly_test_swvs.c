/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 软件顶点着色器与实例派发网格相关的离线编译单测用例。
 */
// 文档：VK-RAST-FILL

#include "panvk_nir_lower_poly_test.h"

#include "poly_shaders/tess_tesc_neighbors_spv.h"
#include "poly_shaders/gs_xfb_dynamic_spv.h"
#include "poly_shaders/sw_vs_spv.h"
#include "poly_shaders/inst_vs_vkgeom_spv.h"

/* 软件顶点着色器的用例：GLSL 的 VS 走驱动的预处理与 I/O 降低，再按
 * panvk_compile_nir 的次序走本测试的降低：后处理（含改输出），再降输入与换号。 */
void
test_software_vs(void)
{
   nir_shader *vs =
      spirv_to_nir_for_test(sw_vs_spv, SW_VS_SPV_WORDS, MESA_SHADER_VERTEX);
   if (vs == NULL)
      return;

   nir_lower_io_vars_to_temporaries(vs, nir_shader_get_entrypoint(vs),
                                    nir_var_shader_out);
   /* 与 panvk_preprocess_nir 同序：gl_VertexIndex 这类系统值先降成 intrinsic */
   nir_lower_system_values(vs);
   pan_preprocess_nir(vs, BOARD_GPU_ID);
   nir_assign_io_var_locations(vs, nir_var_shader_out);
   nir_lower_io(vs, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);

   /* 驱动的 panvk_compile_nir 调的同一个函数 */
   panvk_nir_postprocess(vs, BOARD_GPU_ID, true);

   /* 写进顶点输出缓冲的 gl_Position 是裁剪坐标，没做
    * 视口变换。 */
   CHECK(count_viewport_sysvals(vs) == 0,
         "sw vs: the vertex output buffer gets a viewport-transformed position");

   nir_shader_intrinsics_pass(vs, lower_vs_input_to_attribute,
                              nir_metadata_control_flow, NULL);
   lower_vs_sw_for_test(vs);

   /* 顶点号、实例号、行号都换过了，只留参数缓冲地址给 sysval */
   check_leftover_intrinsics(vs, true, "sw vs");

   substitute_sysvals_for_test(vs);
   check_leftover_intrinsics(vs, false, "sw vs after sysvals");

   /* 软件变体按 VERTEX 阶段、非 IDVS 编，由 RUN_COMPUTE 派发 */
   compile_v10_postprocessed(vs, true, false, "sw vs");

   ralloc_free(vs);
}

/* vkgeom 的视口（64×64、深度 0～1）：比例 (32, 32, 1)、偏移 (32, 32, 0)，取法见
 * panvk_vX_cmd_draw.c 的视口 sysval。 */
static bool
substitute_vkgeom_viewport(nir_builder *b, nir_intrinsic_instr *intr,
                           UNUSED void *data)
{
   b->cursor = nir_before_instr(&intr->instr);

   switch (intr->intrinsic) {
   case nir_intrinsic_load_viewport_scale:
      nir_def_replace(&intr->def, nir_imm_vec3(b, 32.0f, 32.0f, 1.0f));
      return true;
   case nir_intrinsic_load_viewport_offset:
      nir_def_replace(&intr->def, nir_imm_vec3(b, 32.0f, 32.0f, 0.0f));
      return true;
   default:
      return false;
   }
}

/* 只写常量 gl_Position 的 VS 走软件变体的降低，读出写进顶点输出缓冲的 4 个分量。
 * driver_order 为真时走驱动的 panvk_nir_postprocess，为假时走 vk-gts-geom.t1 的
 * 次序（先后处理、再改输出）。读不出常量时返回 false。 */
static bool
sw_vs_stored_position(const float pos[4], bool driver_order, float out[4])
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_VERTEX, pan_get_nir_shader_compiler_options(GPU_ARCH),
      "sw vs position");
   nir_shader *s = b.shader;

   nir_store_output(&b, nir_imm_vec4(&b, pos[0], pos[1], pos[2], pos[3]),
                    nir_imm_int(&b, 0), .base = 0, .write_mask = 0xf,
                    .src_type = nir_type_float32,
                    .io_semantics.location = VARYING_SLOT_POS,
                    .io_semantics.num_slots = 1);
   s->info.outputs_written = VARYING_BIT_POS;

   if (driver_order) {
      panvk_nir_postprocess(s, BOARD_GPU_ID, true);
   } else {
      pan_postprocess_nir(s, BOARD_GPU_ID);
      panvk_nir_lower_vs_sw_outputs(s);
   }

   nir_shader_intrinsics_pass(s, substitute_vkgeom_viewport,
                              nir_metadata_control_flow, NULL);
   nir_opt_constant_folding(s);

   /* 后处理可能把 vec4 的写拆成几次，按指令次序（即地址次序）拼回 4 个分量。 */
   unsigned comps = 0;
   bool ok = true;
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_global)
               continue;

            for (unsigned c = 0; c < intr->src[0].ssa->num_components; c++) {
               nir_scalar v = nir_scalar_resolved(intr->src[0].ssa, c);

               if (comps >= 4 || !nir_scalar_is_const(v)) {
                  ok = false;
                  continue;
               }
               out[comps++] = (float)nir_scalar_as_float(v);
            }
         }
      }
   }

   ralloc_free(s);
   return ok && comps == 4;
}

/* 开发板 xfb-streams2 的 0 号流三个顶点读到 (12,12)、
 * (52,12)、(52,52)，后两个的 z 是 0，期望是 (±0.625,±0.625) 的裁剪坐标：读到的是按 vkgeom 视口变换
 * 后的窗口坐标。gs-static 的几何段读到同样的窗口坐标，当裁剪坐标再变换一次就落到
 * 画布外，一个像素都画不上。这里按开发板的三个顶点各走两种次序：错误次序得到开发板读到的
 * 值（w 开发板没打，按变换式是 1/w = 1），正确次序是原值。 */
void
test_sw_vs_position_board(void)
{
   static const struct {
      float pos[4];
      float board[4];
   } cases[] = {
      {{-0.625f, -0.625f, 0.0f, 1.0f}, {12.0f, 12.0f, 0.0f, 1.0f}},
      {{0.625f, -0.625f, 0.0f, 1.0f}, {52.0f, 12.0f, 0.0f, 1.0f}},
      {{0.625f, 0.625f, 0.0f, 1.0f}, {52.0f, 52.0f, 0.0f, 1.0f}},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      float got[4] = {0};

      CHECK(sw_vs_stored_position(cases[i].pos, true, got),
            "sw vs position %u: no constant store after the driver order", i);
      for (unsigned c = 0; c < 4; c++) {
         CHECK(got[c] == cases[i].pos[c],
               "sw vs position %u component %u: stored %f, want %f", i, c,
               got[c], cases[i].pos[c]);
      }

      CHECK(sw_vs_stored_position(cases[i].pos, false, got),
            "sw vs position %u: no constant store after the old order", i);
      for (unsigned c = 0; c < 4; c++) {
         CHECK(got[c] == cases[i].board[c],
               "sw vs position %u component %u: old order stored %f, the "
               "board read %f",
               i, c, got[c], cases[i].board[c]);
      }
   }
}

/* 逐实例属性掩码在推常量里的位置：单测自定的值，驱动里是图形 sysval 的
 * vs.instance_attribs（SYSVALS_PUSH_CONST_BASE 与它的偏移）。 */
#define TEST_INSTANCE_MASK_OFFS 68u

/* 把取掩码的那条 load_push_constant 换成常数。 */
static bool
substitute_instance_mask(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_push_constant ||
       nir_intrinsic_base(intr) != TEST_SYSVAL_BASE ||
       !nir_src_is_const(intr->src[0]) ||
       nir_src_as_uint(intr->src[0]) != TEST_INSTANCE_MASK_OFFS)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def_replace(&intr->def, nir_imm_int(b, *(const uint32_t *)data));
   return true;
}

/* 程序里的 load_attribute_pan，按出现次序最多取 max 条。 */
static unsigned
collect_attribute_loads(nir_shader *s, nir_intrinsic_instr **out, unsigned max)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_load_attribute_pan)
               continue;

            if (n < max)
               out[n] = intr;
            n++;
         }
      }
   }

   return n;
}

/* 降低前的软件顶点着色器：与 test_software_vs 同一套前处理，再降输入、换号。
 * SPIR-V 按 Vulkan 运行库的次序转成 NIR（spirv_to_nir_vk_for_test）：gl_PerVertex
 * 拆成逐成员的变量，outputs_written 与驱动一致，只含真正写到的槽；不拆时整个块
 * 占 POS 起的 4 个槽，顶点输出缓冲的列偏移与驱动不同。 */
static nir_shader *
sw_vs_lowered_with(const uint32_t *spv, unsigned words, uint32_t instance_base)
{
   nir_shader *vs = spirv_to_nir_vk_for_test(spv, words, MESA_SHADER_VERTEX);
   if (vs == NULL)
      return NULL;

   nir_lower_io_vars_to_temporaries(vs, nir_shader_get_entrypoint(vs),
                                    nir_var_shader_out);
   nir_lower_system_values(vs);
   pan_preprocess_nir(vs, BOARD_GPU_ID);

   /* 与驱动（panvk_vX_shader.c 编顶点着色器的那一段）相同：属性的驱动位置就是
    * 它的 location，load_attribute_pan 的 base 因此是属性号。这里的 SPIR-V 没经
    * 运行时改成 VERT_ATTRIB_GENERIC0 起的编号，location 直接是 0、1。 */
   nir_foreach_shader_in_variable(var, vs) {
      var->data.driver_location =
         var->data.location >= VERT_ATTRIB_GENERIC0
            ? var->data.location - VERT_ATTRIB_GENERIC0
            : var->data.location;
   }

   nir_assign_io_var_locations(vs, nir_var_shader_out);
   nir_lower_io(vs, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);
   /* 驱动在 panvk_lower_nir 的末尾收集一次，outputs_written 在该处算出来；改输出
    * （poly_nir_lower_vs_before_gs）按它算顶点输出缓冲里的列偏移。 */
   nir_shader_gather_info(vs, nir_shader_get_entrypoint(vs));
   panvk_nir_postprocess(vs, BOARD_GPU_ID, true);
   nir_shader_intrinsics_pass(vs, lower_vs_input_to_attribute,
                              nir_metadata_control_flow, NULL);
   (void)lower_vs_sw_for_test_with(vs, instance_base);
   return vs;
}

/* 只派发一次的绘制：实例基数是 0。 */
static nir_shader *
sw_vs_lowered(const uint32_t *spv, unsigned words)
{
   return sw_vs_lowered_with(spv, words, 0);
}

/* 软件顶点着色器的逐实例属性：每条 load_attribute_pan 的顶点号操作数按掩码换成
 * 实例号。用例是 vkgeom gs-inst-attr 的顶点着色器（inst_vs.vert 编出的 SPIR-V 原样
 * 拷来）：位置与颜色两个属性都取自按实例前进的 0 号绑定。
 *
 * 掩码按真实输入各代一遍：0x3 是开发板 gs-inst-attr 的顶点输入（两个属性都按
 * 实例，第 2 个实例起取不到自己那一项），0x0 是同一个着色器配按顶点前进的绑定，
 * 0x1 只换位置。代进常数、折叠之后，置位的属性的顶点号操作数就是实例号操作数，
 * 没置位的保持原顶点号；最后按 v10、非 IDVS 编一遍。 */
void
test_sw_vs_instance_attribs(void)
{
   nir_shader *vs = sw_vs_lowered(inst_vs_vkgeom_spv, INST_VS_VKGEOM_SPV_WORDS);
   if (vs == NULL)
      return;

   nir_intrinsic_instr *before[4];
   const unsigned n_before = collect_attribute_loads(vs, before, 4);
   nir_def *old_vertex[4];

   CHECK(n_before == 2, "inst vs: %u attribute loads, want 2 (a_pos, a_col)",
         n_before);
   for (unsigned i = 0; i < n_before && i < 4; i++)
      old_vertex[i] = before[i]->src[0].ssa;

   CHECK(panvk_nir_lower_vs_sw_instance_attribs(vs, TEST_SYSVAL_BASE,
                                                TEST_INSTANCE_MASK_OFFS),
         "inst vs: the instance attribute pass made no progress");

   /* 每条的顶点号操作数都成了 bcsel(条件, 实例号操作数, 原顶点号) */
   nir_intrinsic_instr *after[4];
   const unsigned n_after = collect_attribute_loads(vs, after, 4);

   CHECK(n_after == n_before, "inst vs: %u attribute loads after the pass, "
         "want %u", n_after, n_before);
   for (unsigned i = 0; i < n_after && i < 4 && i < n_before; i++) {
      nir_alu_instr *sel = nir_def_as_alu_or_null(after[i]->src[0].ssa);

      CHECK(sel != NULL && sel->op == nir_op_bcsel &&
               sel->src[1].src.ssa == after[i]->src[1].ssa &&
               sel->src[2].src.ssa == old_vertex[i],
            "inst vs attribute load %u: vertex operand is not "
            "bcsel(mask bit, instance, vertex)", i);
   }
   dump_nir(vs, "sw vs instance attribs");

   static const struct {
      uint32_t mask;
      bool swapped[2]; /* 按属性号：a_pos（0 号属性）、a_col（1 号属性） */
      const char *what;
   } masks[] = {
      {0x3, {true, true}, "vkgeom gs-inst-attr (both per-instance)"},
      {0x0, {false, false}, "per-vertex binding"},
      {0x1, {true, false}, "only a_pos per-instance"},
   };

   for (unsigned m = 0; m < ARRAY_SIZE(masks); m++) {
      nir_shader *s = nir_shader_clone(NULL, vs);
      uint32_t mask = masks[m].mask;

      nir_shader_intrinsics_pass(s, substitute_instance_mask,
                                 nir_metadata_control_flow, &mask);
      /* 两个操作数各自从 load_global_invocation_id 取 y 分量，CSE 之后才是同一个
       * 值；条件代成常数后 bcsel 由代数化简折掉 */
      bool progress;
      do {
         progress = false;
         progress |= nir_opt_copy_prop(s);
         progress |= nir_opt_constant_folding(s);
         progress |= nir_opt_algebraic(s);
         progress |= nir_opt_cse(s);
         progress |= nir_opt_dce(s);
      } while (progress);

      nir_intrinsic_instr *ld[4];
      const unsigned n = collect_attribute_loads(s, ld, 4);
      uint32_t seen = 0;

      CHECK(n == 2, "%s: %u attribute loads after folding, want 2",
            masks[m].what, n);
      for (unsigned i = 0; i < n && i < 2; i++) {
         const unsigned attrib =
            pan_res_handle_get_index(nir_intrinsic_base(ld[i]));
         const bool same = ld[i]->src[0].ssa == ld[i]->src[1].ssa;

         CHECK(attrib < 2, "%s: attribute load %u has attribute %u",
               masks[m].what, i, attrib);
         if (attrib >= 2)
            continue;

         seen |= 1u << attrib;
         CHECK(same == masks[m].swapped[attrib],
               "%s: attribute %u vertex operand %s the instance operand",
               masks[m].what, attrib, same ? "is" : "is not");
      }
      CHECK(seen == 0x3, "%s: attribute loads cover attributes 0x%x, want 0x3",
            masks[m].what, seen);

      dump_nir(s, masks[m].what);
      compile_v10_postprocessed(s, true, false, masks[m].what);
      ralloc_free(s);
   }

   ralloc_free(vs);
}

/* 三处还原点在逻辑实例数不超过派发网格上限时应当忽略工作组号的 z：同一个程序按
 * z=0 与 z=1 各降一遍、各把参数缓冲字段与系统值代成常数，比较全局读写的常数地址
 * 集合——地址里编着实例号、补丁号与写进缓冲的行号，两组逐项相同即三者都与 z 无关。
 * 实例数取 1 与 3，3 时另运行实例 1（第二个实例的行号也要出现）。
 */

/* 软件顶点着色器（panvk_nir_lower_vs_sw）：行号 = 实例号 × 每实例顶点数 + 顶点号。 */
void
test_wg_z_ignored_sw_vs(void)
{
   /* 与 vkgeom 的三角形补丁同形：每实例 3 个顶点，顶点号取 1 */
   const uint32_t verts = 3;
   const uint32_t vertex = 1;
   /* sw_vs.vert 写 gl_Position 与 location 0、1 两个 varying；行里的列偏移按这组
    * 输出位算，降低之后应当不变 */
   const uint64_t want_outputs =
      VARYING_BIT_POS | BITFIELD64_BIT(VARYING_SLOT_VAR0) |
      BITFIELD64_BIT(VARYING_SLOT_VAR1);

   static const struct {
      const char *name;
      uint32_t instances;
      uint32_t instance;
   } cases[] = {
      {"sw vs, 1 instance", 1, 0},
      {"sw vs, 3 instances, instance 0", 3, 0},
      {"sw vs, 3 instances, instance 1", 3, 1},
   };

   for (unsigned c = 0; c < ARRAY_SIZE(cases); c++) {
      struct global_addrs ref[2];
      uint64_t mask = 0;

      for (unsigned z = 0; z <= 1; z++) {
         nir_shader *vs = sw_vs_lowered(sw_vs_spv, SW_VS_SPV_WORDS);
         if (vs == NULL)
            return;

         mask = vs->info.outputs_written;
         CHECK(mask == want_outputs,
               "%s: outputs 0x%" PRIx64 ", want 0x%" PRIx64, cases[c].name,
               mask, want_outputs);

         substitute_sysvals_for_test(vs);
         fold_constants_to_fixpoint(vs);

         CHECK(SUBSTITUTE_PARAM_FIELD(vs, VERTEX_PARAM_TEST_ADDR,
                                      struct poly_vertex_params, output_buffer,
                                      VERTEX_OUT_TEST_ADDR, 64) > 0,
               "%s: no read of poly_vertex_params::output_buffer",
               cases[c].name);
         SUBSTITUTE_PARAM_FIELD(vs, VERTEX_PARAM_TEST_ADDR,
                                struct poly_vertex_params, verts_per_instance,
                                verts, 32);
         SUBSTITUTE_PARAM_FIELD(vs, VERTEX_PARAM_TEST_ADDR,
                                struct poly_vertex_params, grid[0], verts, 32);
         SUBSTITUTE_PARAM_FIELD(vs, VERTEX_PARAM_TEST_ADDR,
                                struct poly_vertex_params, grid[1],
                                cases[c].instances, 32);
         SUBSTITUTE_PARAM_FIELD(vs, VERTEX_PARAM_TEST_ADDR,
                                struct poly_vertex_params, index_size_B, 0, 32);

         substitute_sysval_imm(vs, nir_intrinsic_load_raw_vertex_id_pan, vertex,
                               0, 0);
         substitute_sysval_imm(vs, nir_intrinsic_load_global_invocation_id,
                               vertex, cases[c].instance, z);
         substitute_sysval_imm(vs, nir_intrinsic_load_workgroup_id, 0,
                               cases[c].instance, z);
         substitute_undef_with_zero(vs);
         fold_constants_to_fixpoint(vs);
         dump_nir(vs, cases[c].name);

         collect_global_addrs(vs, &ref[z]);
         ralloc_free(vs);
      }

      const char *what = "";
      uint64_t got = 0, want = 0;
      CHECK(same_global_addrs(&ref[0], &ref[1], &what, &got, &want),
            "%s: wg.z changes the global %s (0x%" PRIx64 " with z=0, 0x%" PRIx64
            " with z=1)", cases[c].name, what, got, want);

      /* 写到的行号：实例号 × 每实例顶点数 + 顶点号 */
      const uint64_t row_addr =
         VERTEX_OUT_TEST_ADDR +
         (uint64_t)poly_tcs_in_offs_el(cases[c].instance * verts + vertex,
                                       VARYING_SLOT_POS, mask) * 16;
      CHECK(addrs_has_store(&ref[0], row_addr),
            "%s: no store of gl_Position at row %u", cases[c].name,
            cases[c].instance * verts + vertex);
   }
}

/* 地址为 addr 的全局写的第 0 个分量是不是整数常数 want。 */
static bool
global_store_uint_is(nir_shader *s, uint64_t addr, uint32_t want)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_global)
               continue;

            const nir_const_value *v = nir_src_as_const_value(intr->src[1]);
            if (v == NULL || v->u64 != addr)
               continue;

            nir_scalar value = nir_scalar_resolved(intr->src[0].ssa, 0);
            if (nir_scalar_is_const(value) &&
                (uint32_t)nir_scalar_as_uint(value) == want)
               return true;
         }
      }
   }

   return false;
}

/* 软件顶点着色器按实例分次派发（实例数超过派发网格一维的上限）：实例号 = 线程 y +
 * 这一次派发的实例基数，程序不读工作组号。
 *
 * 输入是 dEQP-VK.tessellation.misc_draw.tess_factor_barrier_bug 的那一笔：每实例
 * 4 个顶点（一个补丁的 4 个控制点）、524288 个实例（开发板实测；这一笔在开发板一个
 * 图元都没有画出）。着色器是 sw_vs.vert：与用例的顶点着色器一样把
 * gl_InstanceIndex 写进一个 flat 输出。
 *
 * 分次按驱动的纯函数（panvk_sw_vs_chunk）取：9 次，抽第 1、2 次与最后一次，各取
 * 这一次的第一个与最后一个线程 y。每个抽样把工作组号的 z 代两个值：0，以及 3。
 * 软件变体按 VERTEX 阶段编、由 RUN_COMPUTE 执行，工作组号的寄存器在这个阶段不是
 * 工作组号，开发板读到的不是 0；程序的结果不能随它变。核对三项：
 * - 写 gl_Position 的行号是（基数 + 线程 y）× 每实例顶点数 + 顶点号；
 * - 写进 flat 输出的值是 gl_VertexIndex + gl_InstanceIndex，其中实例号是
 *   基数 + 线程 y；
 * - 程序里没有 load_workgroup_id，按 v10 编出的程序不预载工作组号的三个寄存器
 *   （r57～r59），预载线程 y（r61）。
 */
void
test_sw_vs_instance_chunks(void)
{
   const uint32_t verts = 4;
   const uint32_t instances = 524288;
   const uint32_t vertex = 3;
   const uint32_t chunks = panvk_sw_vs_chunk_count(instances);

   CHECK(chunks == 9, "sw vs chunks: %u instances give %u dispatches, want 9",
         instances, chunks);
   if (chunks != 9)
      return;

   static const uint32_t chunk_samples[] = {0, 1, 8};
   static const uint32_t wg_z_samples[] = {0, 3};

   for (unsigned c = 0; c < ARRAY_SIZE(chunk_samples); c++) {
      const struct panvk_sw_vs_chunk chunk =
         panvk_sw_vs_chunk(instances, chunk_samples[c]);
      const uint32_t y_samples[] = {0, chunk.count - 1};

      for (unsigned yi = 0; yi < ARRAY_SIZE(y_samples); yi++) {
         for (unsigned zi = 0; zi < ARRAY_SIZE(wg_z_samples); zi++) {
            const uint32_t y = y_samples[yi];
            const uint32_t wg_z = wg_z_samples[zi];
            const uint32_t instance = chunk.base + y;

            nir_shader *vs = sw_vs_lowered_with(sw_vs_spv, SW_VS_SPV_WORDS,
                                                chunk.base);
            if (vs == NULL)
               return;

            const uint64_t mask = vs->info.outputs_written;
            const unsigned wg_loads =
               count_intrinsic(vs, nir_intrinsic_load_workgroup_id);

            CHECK(wg_loads == 0,
                  "sw vs chunks: the program reads the workgroup id %u time(s); "
                  "a VERTEX-stage program run by RUN_COMPUTE has no workgroup "
                  "id register", wg_loads);

            substitute_sysvals_for_test(vs);
            fold_constants_to_fixpoint(vs);

            SUBSTITUTE_PARAM_FIELD(vs, VERTEX_PARAM_TEST_ADDR,
                                   struct poly_vertex_params, output_buffer,
                                   VERTEX_OUT_TEST_ADDR, 64);
            SUBSTITUTE_PARAM_FIELD(vs, VERTEX_PARAM_TEST_ADDR,
                                   struct poly_vertex_params, verts_per_instance,
                                   verts, 32);
            SUBSTITUTE_PARAM_FIELD(vs, VERTEX_PARAM_TEST_ADDR,
                                   struct poly_vertex_params, grid[0], verts, 32);
            SUBSTITUTE_PARAM_FIELD(vs, VERTEX_PARAM_TEST_ADDR,
                                   struct poly_vertex_params, grid[1], instances,
                                   32);
            SUBSTITUTE_PARAM_FIELD(vs, VERTEX_PARAM_TEST_ADDR,
                                   struct poly_vertex_params, index_size_B, 0,
                                   32);

            /* 硬件给这个程序的两个号：顶点号寄存器是线程 x，实例号寄存器是这
             * 一次派发里的线程 y。 */
            substitute_sysval_imm(vs, nir_intrinsic_load_raw_vertex_id_pan,
                                  vertex, 0, 0);
            substitute_sysval_imm(vs, nir_intrinsic_load_instance_id, y, 0, 0);
            substitute_sysval_imm(vs, nir_intrinsic_load_global_invocation_id,
                                  vertex, y, 0);
            substitute_sysval_imm(vs, nir_intrinsic_load_workgroup_id, vertex,
                                  y, wg_z);
            substitute_undef_with_zero(vs);
            fold_constants_to_fixpoint(vs);

            /* 不带索引的绘制：取索引缓冲的那一支是死分支。去掉它，顶点号才从
             * 选择里落成常数，写进 flat 输出的值才能核对。 */
            nir_opt_dead_cf(vs);
            nir_opt_remove_phis(vs);
            nir_opt_copy_prop(vs);
            fold_constants_to_fixpoint(vs);
            dump_nir(vs, "sw vs chunks");

            struct global_addrs addrs;
            collect_global_addrs(vs, &addrs);

            const uint32_t row = instance * verts + vertex;
            const uint64_t pos_addr =
               VERTEX_OUT_TEST_ADDR +
               (uint64_t)poly_tcs_in_offs_el(row, VARYING_SLOT_POS, mask) * 16;
            const uint64_t index_addr =
               VERTEX_OUT_TEST_ADDR +
               (uint64_t)poly_tcs_in_offs_el(row, VARYING_SLOT_VAR1, mask) * 16;

            CHECK(addrs_has_store(&addrs, pos_addr),
                  "sw vs chunks: dispatch %u (base %u), thread y %u, workgroup "
                  "z register %u: no store of gl_Position at row %u "
                  "(instance %u)", chunk_samples[c], chunk.base, y, wg_z, row,
                  instance);
            CHECK(global_store_uint_is(vs, index_addr, vertex + instance),
                  "sw vs chunks: dispatch %u (base %u), thread y %u, workgroup "
                  "z register %u: the flat output is not gl_VertexIndex %u + "
                  "gl_InstanceIndex %u", chunk_samples[c], chunk.base, y, wg_z,
                  vertex, instance);

            ralloc_free(vs);
         }
      }
   }

   /* 编出的程序预载哪些寄存器。 */
   nir_shader *vs = sw_vs_lowered(sw_vs_spv, SW_VS_SPV_WORDS);
   if (vs == NULL)
      return;

   struct pan_compile_inputs inputs = {
      .gpu_id = BOARD_GPU_ID,
      .gpu_variant = 0,
      .no_idvs = true,
   };
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;

   substitute_sysvals_for_test(vs);
   pan_shader_compile(vs, &inputs, &binary, &info);

   const uint64_t wg_regs =
      BITFIELD64_BIT(57) | BITFIELD64_BIT(58) | BITFIELD64_BIT(59);

   CHECK(util_dynarray_num_elements(&binary, uint8_t) > 0,
         "sw vs chunks: compiled to an empty binary");
   CHECK((info.preload & wg_regs) == 0,
         "sw vs chunks: the compiled program preloads workgroup id registers "
         "(preload 0x%" PRIx64 ", r57-r59 mask 0x%" PRIx64 ")", info.preload,
         info.preload & wg_regs);
   CHECK((info.preload & BITFIELD64_BIT(61)) != 0,
         "sw vs chunks: the compiled program does not preload r61 (thread y, "
         "preload 0x%" PRIx64 ")", info.preload);

   util_dynarray_fini(&binary);
   ralloc_free(vs);
}

/* 外壳着色器（poly_nir_lower_tcs 与 poly_nir_guard_tcs_patches）：补丁号 =
 * 实例号 × 每实例补丁数 + 工作组号的 x。 */
void
test_wg_z_ignored_tcs(void)
{
   const uint64_t mask = TCS_PER_VERTEX_OUT;
   const uint32_t patches_per_instance = 2;
   const uint32_t inv = 1;

   static const struct {
      const char *name;
      uint32_t instances;
      uint32_t instance;
   } cases[] = {
      {"tcs, 1 instance", 1, 0},
      {"tcs, 3 instances, instance 0", 3, 0},
      {"tcs, 3 instances, instance 1", 3, 1},
   };

   for (unsigned c = 0; c < ARRAY_SIZE(cases); c++) {
      struct global_addrs ref[2];

      for (unsigned z = 0; z <= 1; z++) {
         nir_shader *nir = tess_prepare(tess_tesc_neighbors_spv,
                                        TESS_TESC_NEIGHBORS_SPV_WORDS,
                                        MESA_SHADER_TESS_CTRL);
         if (nir == NULL)
            return;

         tess_lower_io(nir);
         nir_opt_constant_folding(nir);
         (void)poly_nir_lower_tcs(nir);
         /* 驱动的次序：poly_nir_lower_tcs 之后、降 *_poly 内部指令之前 */
         poly_nir_guard_tcs_patches(nir);
         panvk_nir_lower_poly_intrinsics(nir);
         substitute_sysvals_for_test(nir);
         fold_constants_to_fixpoint(nir);

         CHECK(SUBSTITUTE_TESS_FIELD(tcs_buffer, TCS_OUT_TEST_ADDR, 64) > 0,
               "%s: no read of poly_tess_params::tcs_buffer", cases[c].name);
         SUBSTITUTE_TESS_FIELD(patches_per_instance, patches_per_instance, 32);
         SUBSTITUTE_TESS_FIELD(nr_patches, patches_per_instance * cases[c].instances,
                               32);
         SUBSTITUTE_TESS_FIELD(input_patch_size, 3, 32);
         SUBSTITUTE_TESS_FIELD(output_patch_size, 3, 32);
         CHECK(SUBSTITUTE_VP_FIELD(output_buffer, VERTEX_OUT_TEST_ADDR, 64) > 0,
               "%s: no read of poly_vertex_params::output_buffer",
               cases[c].name);
         SUBSTITUTE_VP_FIELD(outputs, mask, 64);

         substitute_sysval_imm(nir, nir_intrinsic_load_local_invocation_id, inv,
                               0, 0);
         substitute_sysval_imm(nir, nir_intrinsic_load_workgroup_id, 1,
                               cases[c].instance, z);
         substitute_undef_with_zero(nir);
         fold_constants_to_fixpoint(nir);

         collect_global_addrs(nir, &ref[z]);
         ralloc_free(nir);
      }

      const char *what = "";
      uint64_t got = 0, want = 0;
      CHECK(same_global_addrs(&ref[0], &ref[1], &what, &got, &want),
            "%s: wg.z changes the global %s (0x%" PRIx64 " with z=0, 0x%" PRIx64
            " with z=1)", cases[c].name, what, got, want);

      /* 写到所在补丁的那一段里：补丁号 = 实例号 × 每实例补丁数 + 工作组号的 x */
      const unsigned patch = cases[c].instance * patches_per_instance + 1;
      CHECK(addrs_has_store(&ref[0], tcs_out_test_addr(patch, inv,
                                                       VARYING_SLOT_POS, 0, 3,
                                                       mask)),
            "%s: no store of gl_out[%u].gl_Position in patch %u", cases[c].name,
            inv, patch);
   }
}

/* 几何链（poly_nir_lower_gs）：count 段的地址 = 实例号 × 每实例图元数 + 图元号，
 * 主段写输出索引缓冲同样按这个号。 */
void
test_wg_z_ignored_gs(void)
{
   const uint32_t prims_per_instance = 1;

   static const struct {
      const char *name;
      uint32_t instances;
      uint32_t instance;
   } cases[] = {
      {"gs count/main, 1 instance", 1, 0},
      {"gs count/main, 3 instances, instance 0", 3, 0},
      {"gs count/main, 3 instances, instance 1", 3, 1},
   };

   for (unsigned c = 0; c < ARRAY_SIZE(cases); c++) {
      struct global_addrs count_ref[2], main_ref[2];
      unsigned count_stores = 0, main_loads = 0;

      for (unsigned z = 0; z <= 1; z++) {
         nir_shader *gs = spirv_to_nir_for_test(gs_xfb_dynamic_spv,
                                                GS_XFB_DYNAMIC_SPV_WORDS,
                                                MESA_SHADER_GEOMETRY);
         if (gs == NULL)
            return;

         nir_shader_gather_xfb_info(gs);
         nir_lower_system_values(gs);
         pan_preprocess_nir(gs, BOARD_GPU_ID);
         pan_nir_lower_texture_early(gs, BOARD_GPU_ID);

         struct panvk_gs_nir segs;
         if (!panvk_nir_lower_gs(gs, &segs)) {
            CHECK(false, "%s: panvk_nir_lower_gs failed", cases[c].name);
            ralloc_free(gs);
            return;
         }

         /* count 段：带流输出、前缀和，按实例号写 count 缓冲 */
         nir_shader *count = segs.count;
         if (count != NULL) {
            substitute_sysvals_for_test(count);
            fold_constants_to_fixpoint(count);
            CHECK(SUBSTITUTE_PARAM_FIELD(count, GEO_PARAM_TEST_ADDR,
                                         struct poly_geometry_params,
                                         count_buffer, COUNT_BUF_TEST_ADDR,
                                         64) > 0,
                  "%s: no read of poly_geometry_params::count_buffer",
                  cases[c].name);
            SUBSTITUTE_PARAM_FIELD(count, GEO_PARAM_TEST_ADDR,
                                   struct poly_geometry_params, grid[0],
                                   prims_per_instance, 32);
            SUBSTITUTE_PARAM_FIELD(count, GEO_PARAM_TEST_ADDR,
                                   struct poly_geometry_params, grid[1],
                                   cases[c].instances, 32);
            substitute_sysval_imm(count, nir_intrinsic_load_workgroup_id, 0,
                                  cases[c].instance, z);
            substitute_sysval_imm(count, nir_intrinsic_load_global_invocation_id,
                                  0, cases[c].instance, z);
            substitute_undef_with_zero(count);
            fold_constants_to_fixpoint(count);
            collect_global_addrs(count, &count_ref[z]);
            count_stores += count_ref[z].nr_stores;
         } else {
            memset(&count_ref[z], 0, sizeof(count_ref[z]));
         }

         /* 主段：动态形状，写输出索引缓冲 */
         substitute_sysvals_for_test(gs);
         fold_constants_to_fixpoint(gs);
         SUBSTITUTE_PARAM_FIELD(gs, GEO_PARAM_TEST_ADDR,
                                struct poly_geometry_params,
                                output_index_buffer, OUTPUT_INDEX_TEST_ADDR, 64);
         SUBSTITUTE_PARAM_FIELD(gs, GEO_PARAM_TEST_ADDR,
                                struct poly_geometry_params, grid[0],
                                prims_per_instance, 32);
         SUBSTITUTE_PARAM_FIELD(gs, GEO_PARAM_TEST_ADDR,
                                struct poly_geometry_params, grid[1],
                                cases[c].instances, 32);
         SUBSTITUTE_PARAM_FIELD(gs, GEO_PARAM_TEST_ADDR,
                                struct poly_geometry_params, primitives_log2, 0,
                                32);
         SUBSTITUTE_PARAM_FIELD(gs, VERTEX_PARAM_TEST_ADDR,
                                struct poly_vertex_params, output_buffer,
                                VERTEX_OUT_TEST_ADDR, 64);
         SUBSTITUTE_PARAM_FIELD(gs, VERTEX_PARAM_TEST_ADDR,
                                struct poly_vertex_params, outputs,
                                TCS_PER_VERTEX_OUT, 64);
         SUBSTITUTE_PARAM_FIELD(gs, VERTEX_PARAM_TEST_ADDR,
                                struct poly_vertex_params, grid[0], 3, 32);
         substitute_sysval_imm(gs, nir_intrinsic_load_workgroup_id, 0,
                               cases[c].instance, z);
         substitute_sysval_imm(gs, nir_intrinsic_load_global_invocation_id, 0,
                               cases[c].instance, z);
         substitute_undef_with_zero(gs);
         fold_constants_to_fixpoint(gs);
         collect_global_addrs(gs, &main_ref[z]);
         main_loads += main_ref[z].nr_loads;

         ralloc_free(segs.rast);
         ralloc_free(segs.pre);
         ralloc_free(segs.count);
         ralloc_free(gs);
      }

      CHECK(count_stores > 0, "%s: %u count stores, want the count segment to "
            "write the count buffer", cases[c].name, count_stores);
      CHECK(main_loads > 0, "%s: %u main reads, want the main segment to read "
            "the vertex output buffer", cases[c].name, main_loads);

      const char *what = "";
      uint64_t got = 0, want = 0;
      CHECK(same_global_addrs(&count_ref[0], &count_ref[1], &what, &got, &want),
            "%s: wg.z changes the count segment's global %s (0x%" PRIx64
            " with z=0, 0x%" PRIx64 " with z=1)", cases[c].name, what, got, want);
      CHECK(same_global_addrs(&main_ref[0], &main_ref[1], &what, &got, &want),
            "%s: wg.z changes the main segment's global %s (0x%" PRIx64
            " with z=0, 0x%" PRIx64 " with z=1)", cases[c].name, what, got, want);
   }
}

/* 实例数 65536 时派发网格折过（z 维是 2）：实例号是工作组号的 y 加 z × 65535，
 * 覆盖 0～65535 且不重复。拼法按 NIR 抽样核对（每个 (y, z) 代进去，count 段的地址
 * 必须落在实例号 × 每实例图元数那一段），整张网格的覆盖按同一个拼法在 C 里枚举
 * ——逐点过 NIR 是 131070 次折叠，用例运行不完。
 */
void
test_wg_fold_restores_instances(void)
{
   const uint32_t instances = 65536;
   const uint32_t prims_per_instance = 1;

   struct {
      uint32_t y;
      uint32_t z;
      uint32_t want_instance;
   } samples[] = {
      {0, 0, 0},
      {1, 0, 1},
      {65534, 0, 65534},
      {0, 1, 65535},
   };

   uint64_t base = 0;
   unsigned count_words = 0;

   for (unsigned s = 0; s < ARRAY_SIZE(samples); s++) {
      nir_shader *gs = spirv_to_nir_for_test(gs_xfb_dynamic_spv,
                                             GS_XFB_DYNAMIC_SPV_WORDS,
                                             MESA_SHADER_GEOMETRY);
      if (gs == NULL)
         return;

      nir_shader_gather_xfb_info(gs);
      nir_lower_system_values(gs);
      pan_preprocess_nir(gs, BOARD_GPU_ID);
      pan_nir_lower_texture_early(gs, BOARD_GPU_ID);

      struct panvk_gs_nir segs;
      if (!panvk_nir_lower_gs(gs, &segs)) {
         CHECK(false, "fold 65536: panvk_nir_lower_gs failed");
         ralloc_free(gs);
         return;
      }

      CHECK(segs.count != NULL, "fold 65536: no count segment");
      if (segs.count == NULL) {
         ralloc_free(segs.rast);
         ralloc_free(segs.pre);
         ralloc_free(gs);
         return;
      }

      /* 前缀和让 count 段的地址随实例号走（不是固定写 0 号） */
      CHECK(segs.info.prefix_sum, "fold 65536: the count segment is not "
            "prefix summed, the address would not carry the instance id");

      substitute_sysvals_for_test(segs.count);
      fold_constants_to_fixpoint(segs.count);
      CHECK(SUBSTITUTE_PARAM_FIELD(segs.count, GEO_PARAM_TEST_ADDR,
                                   struct poly_geometry_params, count_buffer,
                                   COUNT_BUF_TEST_ADDR, 64) > 0,
            "fold 65536: no read of poly_geometry_params::count_buffer");
      SUBSTITUTE_PARAM_FIELD(segs.count, GEO_PARAM_TEST_ADDR,
                             struct poly_geometry_params, grid[0],
                             prims_per_instance, 32);
      SUBSTITUTE_PARAM_FIELD(segs.count, GEO_PARAM_TEST_ADDR,
                             struct poly_geometry_params, grid[1], instances,
                             32);
      substitute_sysval_imm(segs.count, nir_intrinsic_load_workgroup_id, 0,
                            samples[s].y, samples[s].z);
      substitute_sysval_imm(segs.count, nir_intrinsic_load_global_invocation_id,
                            0, samples[s].y, samples[s].z);
      substitute_undef_with_zero(segs.count);
      fold_constants_to_fixpoint(segs.count);

      struct global_addrs addrs;
      collect_global_addrs(segs.count, &addrs);

      CHECK(addrs.nr_stores == 1, "fold 65536: %u count stores, want 1",
            addrs.nr_stores);

      if (s == 0) {
         /* 实例 0 的地址作为基准；count_words 是每实例图元的字数 */
         base = addrs.store[0];
         count_words = segs.info.count_words;
      }

      const uint64_t want_addr =
         base + (uint64_t)samples[s].want_instance * prims_per_instance *
                   count_words * 4;
      CHECK(addrs.nr_stores == 1 && addrs.store[0] == want_addr,
            "fold 65536: (y %u, z %u) gives address 0x%" PRIx64
            ", want 0x%" PRIx64 " (instance %u)", samples[s].y, samples[s].z,
            addrs.store[0], want_addr, samples[s].want_instance);

      ralloc_free(segs.rast);
      ralloc_free(segs.pre);
      ralloc_free(segs.count);
      ralloc_free(gs);
   }

   /* 整张网格（65535 × 2）按同一个拼法枚举：实例号覆盖 0～65535、不重复 */
   CHECK(poly_wg_folded(instances), "fold 65536: the fold flag is off");
   uint8_t *seen = calloc(instances, 1);
   CHECK(seen != NULL, "fold 65536: out of memory");
   if (seen != NULL) {
      unsigned covered = 0;
      for (uint32_t z = 0; z < 2; z++) {
         for (uint32_t y = 0; y < POLY_WG_COUNT_MAX; y++) {
            const uint32_t instance = poly_wg_unfold_y(y, z, instances);

            /* 最后一层比实例数多出来的实例由着色器按实例号挡掉 */
            if (instance >= instances)
               continue;

            CHECK(!seen[instance], "fold 65536: instance %u appears twice",
                  instance);
            seen[instance] = 1;
            covered++;
         }
      }
      CHECK(covered == instances, "fold 65536: %u instances covered, want %u",
            covered, instances);
      free(seen);
   }
}

