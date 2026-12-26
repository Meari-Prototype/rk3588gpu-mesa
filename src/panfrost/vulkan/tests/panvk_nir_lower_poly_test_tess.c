/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 外壳与域着色器（执行模式、图元号、裁剪距离、序列化）离线编译单测用例。
 */
// 文档：VK-RAST-FILL

#include "panvk_nir_lower_poly_test.h"

#include "poly_shaders/clip_cull_tess_tesc_spv.h"
#include "poly_shaders/clip_cull_tess_tese_spv.h"
#include "poly_shaders/clip_tess_tesc_spv.h"
#include "poly_shaders/clip_tess_tese_spv.h"
#include "poly_shaders/clip_tess_vs_spv.h"
#include "poly_shaders/tess_iso_spv.h"
#include "poly_shaders/tess_iso_xfb_spv.h"
#include "poly_shaders/tess_modes_iso_even_spv.h"
#include "poly_shaders/tess_modes_iso_odd_spv.h"
#include "poly_shaders/tess_modes_iso_point_spv.h"
#include "poly_shaders/tess_modes_quad_even_spv.h"
#include "poly_shaders/tess_modes_quad_odd_spv.h"
#include "poly_shaders/tess_modes_quad_point_spv.h"
#include "poly_shaders/tess_modes_tri_even_spv.h"
#include "poly_shaders/tess_modes_tri_odd_spv.h"
#include "poly_shaders/tess_modes_tri_point_spv.h"
#include "poly_shaders/tess_patch_spv.h"
#include "poly_shaders/tess_quad_spv.h"
#include "poly_shaders/tess_tesc1_spv.h"
#include "poly_shaders/tess_tesc32_spv.h"
#include "poly_shaders/tess_tesc4_spv.h"
#include "poly_shaders/tess_tesc_patch_spv.h"
#include "poly_shaders/tess_tesc_spv.h"
#include "poly_shaders/tess_tri_spv.h"
#include "poly_shaders/gs_primid_spv.h"

/* 一个外壳着色器用例：存信息、核对输出布局、序列化往返、降成计算程序、编译。
 * want_patch_outputs 是补丁常量占的槽数（patch_outputs_written 的最高位）。
 */
static void
run_tcs_case(const uint32_t *spv, unsigned words, const char *name,
             unsigned want_vertices_out, uint64_t want_per_vertex,
             unsigned want_patch_outputs)
{
   nir_shader *nir = tess_prepare(spv, words, MESA_SHADER_TESS_CTRL);
   if (nir == NULL)
      return;

   /* 外壳着色器不声明域、间隔与绕向（这三个由管线里的域着色器定），存下来是
    * 未指定；与域着色器的一份合并后取域着色器的值。
    */
   struct panvk_tess_info info;
   struct panvk_tess_layout layout;
   panvk_tess_info_fill(&info, &layout, nir);

   CHECK(info.mode == TESS_PRIMITIVE_UNSPECIFIED,
         "%s: the TCS declares domain %u", name, info.mode);
   CHECK(info.spacing == TESS_SPACING_UNSPECIFIED,
         "%s: the TCS declares spacing %u", name, info.spacing);
   CHECK(!info.ccw && !info.points,
         "%s: the TCS declares a winding or point mode", name);
   CHECK(layout.output_patch_size == want_vertices_out,
         "%s: output patch size %u, want %u", name, layout.output_patch_size,
         want_vertices_out);
   CHECK(layout.per_vertex_outputs == want_per_vertex,
         "%s: per-vertex outputs 0x%" PRIx64 ", want 0x%" PRIx64, name,
         layout.per_vertex_outputs, want_per_vertex);
   CHECK(layout.nr_patch_outputs == want_patch_outputs,
         "%s: patch constant slots %u, want %u", name, layout.nr_patch_outputs,
         want_patch_outputs);

   /* 步长与 poly_tcs_out_stride 的算式相同：补丁头部是细分级别 4+2 个字，加补丁
    * 常量的 4 字节槽，加逐顶点输出的 4 字节 × 输出个数 × 输出补丁顶点数，按
    * 4 字节字算完再乘 4。
    */
   const uint32_t want_stride =
      (6u + 4u * want_patch_outputs +
       4u * want_vertices_out * util_bitcount64(want_per_vertex)) * 4u;
   CHECK(layout.output_stride == want_stride,
         "%s: output stride %u, want %u", name, layout.output_stride,
         want_stride);

   /* 序列化往返：读回的值与存进去的逐字段相同（管道缓存命中后用读回的这一份）。 */
   struct blob blob;
   blob_init(&blob);
   panvk_tess_serialize(&blob, &info, &layout);

   struct blob_reader reader;
   blob_reader_init(&reader, blob.data, blob.size);

   struct panvk_tess_info back_info;
   struct panvk_tess_layout back_layout;
   panvk_tess_deserialize(&reader, &back_info, &back_layout);

   CHECK(!reader.overrun, "%s: the serialized tess info overran", name);
   CHECK(back_info.mode == info.mode && back_info.spacing == info.spacing &&
            back_info.points == info.points && back_info.ccw == info.ccw,
         "%s: the tess info did not survive serialization", name);
   CHECK(back_layout.output_patch_size == layout.output_patch_size &&
            back_layout.nr_patch_outputs == layout.nr_patch_outputs &&
            back_layout.per_vertex_outputs == layout.per_vertex_outputs &&
            back_layout.output_stride == layout.output_stride,
         "%s: the TCS output layout did not survive serialization", name);
   blob_finish(&blob);

   /* 驱动在存取信息之后才做 I/O 降低，信息与布局因此按降低前的 NIR 算 */
   tess_lower_io(nir);
   /* 推常量降成 load_push_constant 之后偏移还是表达式，先折成常数才代得掉 */
   nir_opt_constant_folding(nir);

   /* vkgeom 的外壳着色器从推常量取细分级别（运行时的值）。编译期不关心取哪几个
    * 数，这里代成固定的 4；级别取值的用例见 test_tess_levels。
    */
   const struct tess_pc pc = {
      .outer = {4.0f, 4.0f, 4.0f, 4.0f},
      .inner = {4.0f, 4.0f},
   };
   substitute_tess_pc(nir, &pc);
   nir_opt_constant_folding(nir);

   (void)poly_nir_lower_tcs(nir);

   CHECK(count_push_const_loads(nir) == 0,
         "%s: %u push constant loads are left after the substitution", name,
         count_push_const_loads(nir));

   CHECK(count_input_io(nir) == 0 && count_output_io(nir) == 0,
         "%s: %u input and %u output I/O intrinsics left after the poly "
         "lowering",
         name, count_input_io(nir), count_output_io(nir));

   finish_tcs_and_compile(nir, name);
   ralloc_free(nir);
}

/* 输出补丁 1、3、4、32 个控制点的四个真实外壳着色器；tess_tesc_patch 另写一个
 * 补丁输出（location 1，补丁常量因此占两个槽）。
 */
void
test_tess_control_shader(void)
{
   run_tcs_case(tess_tesc_spv, TESS_TESC_SPV_WORDS, "tesc 3", 3,
                TCS_PER_VERTEX_OUT, 0);
   run_tcs_case(tess_tesc1_spv, TESS_TESC1_SPV_WORDS, "tesc 1", 1,
                TCS_PER_VERTEX_OUT, 0);
   run_tcs_case(tess_tesc4_spv, TESS_TESC4_SPV_WORDS, "tesc 4", 4,
                TCS_PER_VERTEX_OUT, 0);
   run_tcs_case(tess_tesc32_spv, TESS_TESC32_SPV_WORDS, "tesc 32", 32,
                TCS_PER_VERTEX_OUT, 0);
   run_tcs_case(tess_tesc_patch_spv, TESS_TESC_PATCH_SPV_WORDS, "tesc patch",
                3, TCS_PER_VERTEX_OUT, 2);
}

/* 细分级别的六个取值：0、0.5、1、64、65、NaN。级别是运行时的值（vkgeom 由推常量
 * 给，这六个数在它的 tess-level-0/半/1/64/clamp/nan 六项里各运行一次），编译期能核对
 * 的是"poly 降完之后写进外壳输出缓冲的就是这个值，没有被钳"。钳位与取整都在运行时
 * 的细分器里（src/poly/cl/tessellator.h），不在编译期。
 */
void
test_tess_levels(void)
{
   static const float levels[] = {
      0.0f, 0.5f, 1.0f, 64.0f, 65.0f, NAN,
   };
   static const char *const names[] = {"0", "0.5", "1", "64", "65", "NaN"};

   for (unsigned i = 0; i < ARRAY_SIZE(levels); i++) {
      nir_shader *nir = tess_prepare(tess_tesc_spv, TESS_TESC_SPV_WORDS,
                                     MESA_SHADER_TESS_CTRL);
      if (nir == NULL)
         return;

      tess_lower_io(nir);
      nir_opt_constant_folding(nir);

      const struct tess_pc pc = {
         .outer = {levels[i], levels[i], levels[i], levels[i]},
         .inner = {levels[i], levels[i]},
      };

      substitute_tess_pc(nir, &pc);
      nir_opt_constant_folding(nir);

      (void)poly_nir_lower_tcs(nir);

      char where[64];
      snprintf(where, sizeof(where), "tcs level %s", names[i]);

      CHECK(count_push_const_loads(nir) == 0,
            "%s: %u push constant loads are left after the substitution", where,
            count_push_const_loads(nir));

      CHECK(has_constant_global_store_float(nir, levels[i]),
            "%s: the level is not written to the TCS output buffer as-is",
            where);

      finish_tcs_and_compile(nir, where);
      ralloc_free(nir);
   }
}

/* 补丁控制点是动态状态，编译期不知道：poly 把它降成读 poly_tess_params 的
 * input_patch_size（外壳）与 output_patch_size（域）。这里手写一段只把
 * gl_PatchVerticesIn 写成补丁常量的外壳程序，走同一条降低，核对取数的字段位置，
 * 再把参数缓冲里的那个字按 vkgeom 的真实取值 1、3、4、32 代入，核对值原样流进
 * 外壳输出缓冲的写。运行时这四个值由 poly_tess_params 的 input_patch_size 与
 * output_patch_size 提供。
 */
struct param_field_subst {
   uint64_t addr;
   uint32_t value;
   unsigned replaced;
};

static bool
substitute_param_field_impl(nir_builder *b, nir_intrinsic_instr *intr,
                            void *data)
{
   struct param_field_subst *sub = data;

   if ((intr->intrinsic != nir_intrinsic_load_global_constant &&
        intr->intrinsic != nir_intrinsic_load_global) ||
       intr->def.bit_size != 32 || intr->def.num_components != 1)
      return false;

   const nir_const_value *addr = nir_src_as_const_value(intr->src[0]);
   if (addr == NULL || addr->u64 != sub->addr)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def_replace(&intr->def, nir_imm_int(b, (int32_t)sub->value));
   sub->replaced++;
   return true;
}

void
test_tess_patch_vertices_dynamic(void)
{
   static const unsigned values[] = {1, 3, 4, 32};

   for (unsigned i = 0; i < ARRAY_SIZE(values); i++) {
      nir_builder b = nir_builder_init_simple_shader(
         MESA_SHADER_TESS_CTRL, pan_get_nir_shader_compiler_options(GPU_ARCH),
         "tcs patch vertices");
      nir_shader *s = b.shader;

      s->info.tess.tcs_vertices_out = 1;
      s->info.patch_outputs_written = 1;

      /* 补丁常量 location 0：poly 把它写到补丁输出区 */
      nir_store_output(&b, nir_load_patch_vertices_in(&b),
                       nir_imm_int(&b, 0), .base = 0, .write_mask = 0x1,
                       .src_type = nir_type_uint32,
                       .io_semantics.location = VARYING_SLOT_PATCH0,
                       .io_semantics.num_slots = 1);

      (void)poly_nir_lower_tcs(s);

      nir_inline_sysval(s, nir_intrinsic_load_tess_param_buffer_poly,
                        TESS_PARAM_TEST_ADDR);
      nir_opt_constant_folding(s);

      char where[64];
      snprintf(where, sizeof(where), "tcs patch vertices %u", values[i]);

      /* 取数落在 input_patch_size 上 */
      struct param_field_subst sub = {
         .addr = TESS_PARAM_TEST_ADDR +
                 offsetof(struct poly_tess_params, input_patch_size),
         .value = values[i],
      };
      nir_shader_intrinsics_pass(s, substitute_param_field_impl,
                                 nir_metadata_control_flow, &sub);

      CHECK(sub.replaced == 1,
            "%s: %u reads of poly_tess_params::input_patch_size, want 1", where,
            sub.replaced);

      nir_opt_constant_folding(s);
      CHECK(has_constant_global_store_uint(s, values[i]),
            "%s: the value did not reach the TCS output buffer", where);

      substitute_sysvals_for_test(s);
      check_leftover_intrinsics(s, false, where);

      ralloc_free(s);
   }
}

/* 一个域着色器用例：真实输入声明的执行模式、存下来的信息、硬件变体改 VERTEX 后
 * 编一遍；want_sw 时再按软件顶点着色器的编法编一遍（编译期不知道绘制时会不会接
 * 几何着色器，所以两种都核对）。点模式的模块在硬件变体里要补一条点大小写。
 */
static void
run_tes_case(const uint32_t *spv, unsigned words, const char *name,
             enum tess_primitive_mode want_mode,
             enum gl_tess_spacing want_spacing, bool want_points, bool want_sw)
{
   nir_shader *hw = tess_prepare(spv, words, MESA_SHADER_TESS_EVAL);
   if (hw == NULL)
      return;

   CHECK(hw->info.tess._primitive_mode == want_mode,
         "%s: declares domain %u, want %u", name,
         hw->info.tess._primitive_mode, want_mode);
   CHECK(hw->info.tess.spacing == want_spacing,
         "%s: declares spacing %u, want %u", name, hw->info.tess.spacing,
         want_spacing);
   CHECK(hw->info.tess.ccw && hw->info.tess.point_mode == want_points,
         "%s: declares winding %d and point mode %d, want ccw and %d", name,
         hw->info.tess.ccw, hw->info.tess.point_mode, want_points);

   struct panvk_tess_info info;
   struct panvk_tess_layout layout;
   panvk_tess_info_fill(&info, &layout, hw);
   CHECK(info.mode == want_mode && info.spacing == want_spacing && info.ccw &&
            info.points == want_points,
         "%s: the stored tess info does not match the shader", name);
   CHECK(layout.output_patch_size == 0 && layout.per_vertex_outputs == 0,
         "%s: a TES stored a TCS output layout", name);

   /* 驱动在存取信息之后才做 I/O 降低 */
   tess_lower_io(hw);

   /* 硬件变体：改成 VERTEX 阶段，作 IDVS 的顶点着色器 */
   (void)poly_nir_lower_tes(hw, true);
   pan_nir_move_point_size_after_outputs(hw);

   CHECK(hw->info.stage == MESA_SHADER_VERTEX && hw->info.vs.tes_poly,
         "%s: the hardware variant is not a hardware vertex shader", name);

   /* 点模式：poly 补一条 gl_PointSize = 1.0 的写，驱动在编译前把它的槽挪到已有
    * 输出之后（pan_nir_poly.h 的 pan_nir_move_point_size_after_outputs）。没有
    * 点模式的模块不写这一条。
    */
   CHECK(has_output_store(hw, VARYING_SLOT_PSIZ) == want_points,
         "%s: the hardware variant %s a point size write", name,
         want_points ? "does not have" : "has");

   panvk_nir_lower_poly_intrinsics(hw);

   CHECK(count_input_io(hw) == 0,
         "%s: %u inputs are still read through I/O after the TES lowering", name,
         count_input_io(hw));
   CHECK(count_output_io(hw) > 0,
         "%s: the hardware variant writes no vertex output", name);

   substitute_sysvals_for_test(hw);
   check_leftover_intrinsics(hw, false, name);
   compile_v10(hw, false, false, name);
   ralloc_free(hw);

   if (!want_sw)
      return;

   /* 软件变体：留在域阶段时把输出写改成写顶点输出缓冲，再改成 VERTEX 阶段，按
    * 软件顶点着色器编（非 IDVS，由 RUN_COMPUTE 派发）。
    */
   nir_shader *sw = tess_prepare(spv, words, MESA_SHADER_TESS_EVAL);
   tess_lower_io(sw);

   (void)poly_nir_lower_tes(sw, false);
   (void)poly_nir_lower_vs_before_gs(sw);
   sw->info.stage = MESA_SHADER_VERTEX;
   memset(&sw->info.vs, 0, sizeof(sw->info.vs));

   /* 与 panvk_compile_nir 同序：先后处理（含输出改写），再走软件顶点着色器的降低 */
   panvk_nir_postprocess(sw, BOARD_GPU_ID, true);
   lower_vs_sw_for_test(sw);

   CHECK(count_viewport_sysvals(sw) == 0,
         "%s: the software TES stores a viewport-transformed position", name);
   CHECK(count_output_io(sw) == 0,
         "%s: %u shader output writes are left in the software TES", name,
         count_output_io(sw));
   CHECK(sw->xfb_info == NULL,
         "%s: the software TES still carries transform feedback info", name);

   substitute_sysvals_for_test(sw);
   check_leftover_intrinsics(sw, false, name);
   compile_v10_postprocessed(sw, true, false, name);
   ralloc_free(sw);
}

/* 三个域的真实域着色器、读补丁输入的一份、带流输出的一份（要软件变体）。 */
void
test_tess_eval_shader(void)
{
   run_tes_case(tess_tri_spv, TESS_TRI_SPV_WORDS, "tes tri",
                TESS_PRIMITIVE_TRIANGLES, TESS_SPACING_EQUAL, false, false);
   run_tes_case(tess_quad_spv, TESS_QUAD_SPV_WORDS, "tes quad",
                TESS_PRIMITIVE_QUADS, TESS_SPACING_EQUAL, false, false);
   run_tes_case(tess_iso_spv, TESS_ISO_SPV_WORDS, "tes iso",
                TESS_PRIMITIVE_ISOLINES, TESS_SPACING_EQUAL, false, false);
   run_tes_case(tess_patch_spv, TESS_PATCH_SPV_WORDS, "tes patch",
                TESS_PRIMITIVE_TRIANGLES, TESS_SPACING_EQUAL, false, false);
   run_tes_case(tess_iso_xfb_spv, TESS_ISO_XFB_SPV_WORDS, "tes iso xfb",
                TESS_PRIMITIVE_ISOLINES, TESS_SPACING_EQUAL, false, true);
}

/* ============== 细分之后的图元号：域段写、几何段与像素段读 ============== */

/* rast 段里读顶点参数缓冲的条数。几何段的输出由 rast 段重运行同一段程序取（主段只
 * 发索引，输出值被死代码消掉），应用读的 gl_PrimitiveIDIn 在 rast 段活着：前一段
 * 是域段时它是读顶点输出缓冲的补丁号（poly_load_per_vertex_input 每条要取一次
 * 顶点参数缓冲：取输出掩码算槽偏移、取地址），前一段不是域段时取调用号，没有这
 * 些读。 */
static unsigned
count_vertex_param_loads(nir_shader *s)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic == nir_intrinsic_load_vertex_param_buffer_poly)
               n++;
         }
      }
   }

   return n;
}

/* 域段软件变体（下一阶段是几何段）：入口末尾多一条写 VARYING_SLOT_PRIMITIVE_ID
 * 的输出，outputs_written 随之置位；按软件顶点着色器的整条路径编一遍，输出写进
 * 顶点输出缓冲。下一阶段不是几何段时不写（硬件变体直接画细分点，像素段要补丁号
 * 由驱动在编译入口补，见硬件变体那一支）。
 */
void
test_tes_primid_sw(void)
{
   /* 下一阶段是几何段：写补丁号，整条软件路径编一遍 */
   nir_shader *sw = tess_prepare(tess_tri_spv, TESS_TRI_SPV_WORDS,
                                 MESA_SHADER_TESS_EVAL);
   if (sw == NULL)
      return;

   sw->info.next_stage = MESA_SHADER_GEOMETRY;
   tess_lower_io(sw);

   (void)poly_nir_lower_tes(sw, false);
   CHECK(count_output_stores(sw, VARYING_SLOT_PRIMITIVE_ID) == 1,
         "tes sw (next geometry): %u primitive id writes, want 1",
         count_output_stores(sw, VARYING_SLOT_PRIMITIVE_ID));
   CHECK(sw->info.outputs_written & VARYING_BIT_PRIMITIVE_ID,
         "tes sw (next geometry): outputs_written misses the primitive id bit");

   (void)poly_nir_lower_vs_before_gs(sw);
   sw->info.stage = MESA_SHADER_VERTEX;
   memset(&sw->info.vs, 0, sizeof(sw->info.vs));

   panvk_nir_postprocess(sw, BOARD_GPU_ID, true);
   lower_vs_sw_for_test(sw);

   substitute_sysvals_for_test(sw);
   check_leftover_intrinsics(sw, false, "tes sw primid");
   compile_v10_postprocessed(sw, true, false, "tes sw primid");
   ralloc_free(sw);

   /* 下一阶段不是几何段（缺省 NONE）：不写 */
   nir_shader *plain = tess_prepare(tess_tri_spv, TESS_TRI_SPV_WORDS,
                                    MESA_SHADER_TESS_EVAL);
   if (plain == NULL)
      return;

   tess_lower_io(plain);
   (void)poly_nir_lower_tes(plain, false);
   CHECK(count_output_stores(plain, VARYING_SLOT_PRIMITIVE_ID) == 0,
         "tes sw (no next stage): %u primitive id writes, want 0",
         count_output_stores(plain, VARYING_SLOT_PRIMITIVE_ID));
   ralloc_free(plain);
}

/* 后处理（pan_nir_lower_store_component 按 base + 偏移把同槽的写并成一条）之后：
 * 图元号恰好一条、单分量，位置仍是一条四分量的写，两条不同槽。补丁号的写与位置
 * 的写同槽时两条并成一条以 PRIMITIVE_ID 为语义的四分量写，后端在 PRIMITIVE_ID
 * 输出写"单分量、32 位"的断言上中止进程。 */
static void
check_primid_store_alone(nir_shader *s, const char *where)
{
   unsigned primid = 0, primid_comps = 0, primid_base = ~0u;
   unsigned pos = 0, pos_comps = 0, pos_base = ~0u;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_output)
               continue;

            const unsigned loc = nir_intrinsic_io_semantics(intr).location;
            if (loc == VARYING_SLOT_PRIMITIVE_ID) {
               primid++;
               primid_comps = intr->src[0].ssa->num_components;
               primid_base = nir_intrinsic_base(intr);
            } else if (loc == VARYING_SLOT_POS) {
               pos++;
               pos_comps = intr->src[0].ssa->num_components;
               pos_base = nir_intrinsic_base(intr);
            }
         }
      }
   }

   CHECK(primid == 1 && primid_comps == 1,
         "%s: %u primitive id writes with %u components after postprocess, "
         "want 1 with 1",
         where, primid, primid_comps);
   CHECK(pos == 1 && pos_comps == 4,
         "%s: %u position writes with %u components after postprocess, want 1 "
         "with 4",
         where, pos, pos_comps);
   CHECK(primid_base != pos_base,
         "%s: the primitive id and the position share driver location %u",
         where, pos_base);
}

/* 域段硬件变体：驱动在像素段读图元号时，在 I/O 降低之后补一条补丁号输出
 * （pan_nir_poly.h 的 pan_nir_add_primitive_id_output，驱动调同一个函数），poly
 * 改成 VERTEX 之后保留它，outputs_written 带着这一位——绘制时 tiler 的
 * primitive_index_override 按它置位。不补时硬件变体自己不写：不用细分的绘制编出
 * 的二进制因此不变。
 */
void
test_tes_primid_hw(void)
{
   /* 像素段读图元号：驱动补的输出经过 poly 改写与内部指令降低后还在 */
   nir_shader *hw = tess_prepare(tess_tri_spv, TESS_TRI_SPV_WORDS,
                                 MESA_SHADER_TESS_EVAL);
   if (hw == NULL)
      return;

   tess_lower_io(hw);
   pan_nir_add_primitive_id_output(hw);

   (void)poly_nir_lower_tes(hw, true);
   pan_nir_move_point_size_after_outputs(hw);

   CHECK(hw->info.stage == MESA_SHADER_VERTEX && hw->info.vs.tes_poly,
         "tes hw primid: the hardware variant is not a hardware vertex shader");
   CHECK(count_output_stores(hw, VARYING_SLOT_PRIMITIVE_ID) == 1,
         "tes hw primid: %u primitive id writes, want 1",
         count_output_stores(hw, VARYING_SLOT_PRIMITIVE_ID));
   CHECK(hw->info.outputs_written & VARYING_BIT_PRIMITIVE_ID,
         "tes hw primid: outputs_written misses the primitive id bit");

   panvk_nir_lower_poly_intrinsics(hw);
   substitute_sysvals_for_test(hw);
   check_leftover_intrinsics(hw, false, "tes hw primid");
   pan_postprocess_nir(hw, BOARD_GPU_ID);
   check_primid_store_alone(hw, "tes hw primid");
   compile_v10_postprocessed(hw, false, false, "tes hw primid");
   ralloc_free(hw);

   /* 像素段不读图元号：驱动不补，硬件变体自己也不写 */
   nir_shader *plain = tess_prepare(tess_tri_spv, TESS_TRI_SPV_WORDS,
                                    MESA_SHADER_TESS_EVAL);
   if (plain == NULL)
      return;

   tess_lower_io(plain);
   (void)poly_nir_lower_tes(plain, true);
   pan_nir_move_point_size_after_outputs(plain);
   CHECK(count_output_stores(plain, VARYING_SLOT_PRIMITIVE_ID) == 0,
         "tes hw (fs does not read): %u primitive id writes, want 0",
         count_output_stores(plain, VARYING_SLOT_PRIMITIVE_ID));
   ralloc_free(plain);
}

/* 几何段：前一段是域段时读补丁号输入（gs_primid 只读 gl_PrimitiveIDIn；主段只发
 * 索引、输出值被死代码消掉，活着的读在 rast 段——它重运行同一段程序取输出值），
 * rast 段里要有顶点输出缓冲的读；前一段不是域段时图元号取调用号，两条链路的
 * rast 段读顶点参数缓冲的条数差出补丁号那几条。不接细分的几何段 prev_stage 是
 * NONE，poly 的这一趟不动它，主段与 rast 生成的 NIR 应与参照相同（逐字核对用
 * PANVK_TEST_DUMP_NIR 导出）。 */
void
test_gs_primid(void)
{
   nir_shader *gs = spirv_to_nir_for_test(gs_primid_spv, GS_PRIMID_SPV_WORDS,
                                          MESA_SHADER_GEOMETRY);
   if (gs == NULL)
      return;

   nir_lower_system_values(gs);
   pan_preprocess_nir(gs, BOARD_GPU_ID);
   pan_nir_lower_texture_early(gs, BOARD_GPU_ID);

   gs->info.prev_stage = MESA_SHADER_TESS_EVAL;
   struct panvk_gs_nir segs_tes;
   const bool lowered_tes = panvk_nir_lower_gs(gs, &segs_tes);
   CHECK(lowered_tes, "gs after tes: panvk_nir_lower_gs failed");
   if (lowered_tes) {
      substitute_sysvals_for_test(segs_tes.main);
      check_leftover_intrinsics(segs_tes.main, false, "gs after tes main");
      compile_v10(segs_tes.main, false, true, "gs after tes main");
   }

   nir_shader *plain = spirv_to_nir_for_test(
      gs_primid_spv, GS_PRIMID_SPV_WORDS, MESA_SHADER_GEOMETRY);
   if (plain == NULL)
      return;

   nir_lower_system_values(plain);
   pan_preprocess_nir(plain, BOARD_GPU_ID);
   pan_nir_lower_texture_early(plain, BOARD_GPU_ID);

   struct panvk_gs_nir segs_plain;
   const bool lowered_plain = panvk_nir_lower_gs(plain, &segs_plain);
   CHECK(lowered_plain, "gs without tess: panvk_nir_lower_gs failed");
   if (lowered_plain) {
      substitute_sysvals_for_test(segs_plain.main);
      check_leftover_intrinsics(segs_plain.main, false,
                                "gs without tess main");
      compile_v10(segs_plain.main, false, true, "gs without tess main");
   }

   if (lowered_tes && lowered_plain) {
      /* 两条链路的 rast 段各数一遍：细分那一条多出的读就是补丁号。 */
      const unsigned loads_tes = count_vertex_param_loads(segs_tes.rast);
      const unsigned loads_plain = count_vertex_param_loads(segs_plain.rast);
      CHECK(loads_tes > loads_plain,
            "gs after tes: rast has %u vertex param loads, the plain chain has "
            "%u: the primitive id is not read from the vertex output buffer",
            loads_tes, loads_plain);
   }

   ralloc_free(segs_tes.count);
   ralloc_free(segs_tes.rast);
   ralloc_free(segs_tes.pre);
   ralloc_free(gs);
   ralloc_free(segs_plain.count);
   ralloc_free(segs_plain.rast);
   ralloc_free(segs_plain.pre);
   ralloc_free(plain);
}

/* ============== 裁剪与剔除距离：外壳与域着色器 ============== */

/* 还带着 compact 标记的距离变量有几条。裁剪与剔除距离在 SPIR-V 里是紧凑的标量
 * 数组，外壳的输入与输出、域着色器的输入还多一层逐调用或逐顶点的数组。poly 把阶段
 * 改成计算（外壳）或顶点（域着色器的硬件变体）之后，nir_is_arrayed_io 不再认这两个
 * 阶段，nir_validate 的 compact 检查（数组元素必须是标量）因此失败。降成 vec4 槽
 * 之后这些变量要么被换成不紧凑的 vec4 数组，要么被标成函数临时变量。
 */
static unsigned
count_compact_distance_vars(nir_shader *s)
{
   unsigned n = 0;

   nir_foreach_variable_with_modes(var, s,
                                   nir_var_shader_in | nir_var_shader_out) {
      if (var->data.compact &&
          (var->data.location == VARYING_SLOT_CLIP_DIST0 ||
           var->data.location == VARYING_SLOT_CULL_DIST0))
         n++;
   }

   return n;
}

/* 某个 varying 槽上有没有不紧凑的 vec4 数组变量（距离降成 vec4 槽之后的形状）。
 * 逐调用的数组多一层，取到元素再判。
 */
static bool
has_vec4_distance_var(nir_shader *s, gl_varying_slot location)
{
   nir_foreach_variable_with_modes(var, s,
                                   nir_var_shader_in | nir_var_shader_out) {
      if (var->data.location != location || var->data.compact ||
          !glsl_type_is_array(var->type))
         continue;

      const struct glsl_type *elem = glsl_get_array_element(var->type);
      if (glsl_type_is_array(elem))
         elem = glsl_get_array_element(elem);

      if (glsl_type_is_vector(elem) && glsl_get_length(elem) == 4)
         return true;
   }

   return false;
}

/* 与驱动同序走到 I/O 降低之前：先做 vk_nir 的两步（从仍分开的两个内建变量收集
 * 个数、再合并 clip 与 cull），再做 panvk_preprocess_nir 的第一步，最后做驱动在
 * compile_shader 里、panvk_lower_nir 之前做的距离降低。lower_cull_inside 为真时
 * 另给剔除距离补插值量（只有域着色器要，外壳的插值量没人读）。
 */
static nir_shader *
tess_prepare_distances(const uint32_t *spv, unsigned words,
                       mesa_shader_stage stage, bool lower_cull_inside)
{
   nir_shader *nir = spirv_to_nir_vk_for_test(spv, words, stage);
   if (nir == NULL)
      return NULL;

   nir_gather_clip_cull_distance_sizes_from_vars(nir);
   nir_merge_clip_cull_distance_vars(nir);

   nir_lower_io_vars_to_temporaries(nir, nir_shader_get_entrypoint(nir),
                                    nir_var_shader_out);
   nir_lower_system_values(nir);
   pan_preprocess_nir(nir, BOARD_GPU_ID);

   (void)panvk_nir_lower_clip_cull_distance_to_vec4s(nir);
   if (lower_cull_inside)
      (void)panvk_nir_lower_vs_cull_distances(nir);

   /* 与 panvk_lower_nir 的末尾同序：距离降低把紧凑数组标成 shader_temp，这里
    * 把它转成函数临时变量，后端才能降成 SSA 并删掉那条写旧变量的死语句。 */
   nir_lower_global_vars_to_local(nir);

   nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
   return nir;
}

/* 顶点阶段：写 gl_ClipDistance 的顶点着色器走软件变体（细分管线的下一阶段是外壳
 * 着色器，输入是软件顶点着色器写的控制点）。距离降低与硬件变体共用一份 NIR。
 */
static void
run_vs_clip_case(const uint32_t *spv, unsigned words, const char *name)
{
   nir_shader *vs = tess_prepare_distances(spv, words, MESA_SHADER_VERTEX, true);
   if (vs == NULL)
      return;

   CHECK(vs->info.clip_distance_array_size == 1,
         "%s: the vertex shader declares %u clip distances, want 1", name,
         vs->info.clip_distance_array_size);
   CHECK(count_compact_distance_vars(vs) == 0,
         "%s: %u compact distance variables are left in the vertex shader", name,
         count_compact_distance_vars(vs));
   CHECK(has_vec4_distance_var(vs, VARYING_SLOT_CLIP_DIST0),
         "%s: the vertex shader has no vec4 clip distance slot", name);

   nir_assign_io_var_locations(vs, nir_var_shader_out);
   nir_lower_io(vs, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);

   /* 驱动的 panvk_compile_nir 调的同一个函数 */
   panvk_nir_postprocess(vs, BOARD_GPU_ID, true);

   nir_shader_intrinsics_pass(vs, lower_vs_input_to_attribute,
                              nir_metadata_control_flow, NULL);
   lower_vs_sw_for_test(vs);

   substitute_sysvals_for_test(vs);
   check_leftover_intrinsics(vs, false, name);
   dump_nir(vs, name);
   compile_v10_postprocessed(vs, true, false, name);

   ralloc_free(vs);
}

/* 外壳着色器：输出是每调用一份的逐顶点输出，裁剪与剔除距离各占一组 vec4 槽，
 * 与顶点、几何阶段同一套布局。has_cull 为真时另声明剔除距离。
 */
static void
run_tcs_clip_case(const uint32_t *spv, unsigned words, const char *name,
                  bool has_cull)
{
   nir_shader *nir =
      tess_prepare_distances(spv, words, MESA_SHADER_TESS_CTRL, false);
   if (nir == NULL)
      return;

   CHECK(nir->info.clip_distance_array_size == 1,
         "%s: the control shader declares %u clip distances, want 1", name,
         nir->info.clip_distance_array_size);
   CHECK(nir->info.cull_distance_array_size == (has_cull ? 1u : 0u),
         "%s: the control shader declares %u cull distances, want %u", name,
         nir->info.cull_distance_array_size, has_cull ? 1u : 0u);

   CHECK(count_compact_distance_vars(nir) == 0,
         "%s: %u compact distance variables are left in the control shader",
         name, count_compact_distance_vars(nir));
   CHECK(has_vec4_distance_var(nir, VARYING_SLOT_CLIP_DIST0),
         "%s: the control shader has no vec4 clip distance slot", name);
   CHECK(has_vec4_distance_var(nir, VARYING_SLOT_CULL_DIST0) == has_cull,
         "%s: the control shader %s a vec4 cull distance slot", name,
         has_cull ? "has no" : "has");

   /* 逐顶点输出的位图要带上距离的槽：外壳输出缓冲按它算步长与地址，域着色器
    * 按它从外壳输出缓冲取 gl_in[].gl_ClipDistance。
    */
   struct panvk_tess_info info;
   struct panvk_tess_layout layout;
   panvk_tess_info_fill(&info, &layout, nir);

   CHECK(layout.per_vertex_outputs & VARYING_BIT_CLIP_DIST0,
         "%s: CLIP_DIST0 is not a per-vertex output", name);
   CHECK(!!(layout.per_vertex_outputs & VARYING_BIT_CULL_DIST0) == has_cull,
         "%s: CULL_DIST0 %s a per-vertex output", name,
         has_cull ? "is not" : "is");

   tess_lower_io(nir);
   (void)poly_nir_lower_tcs(nir);

   CHECK(count_input_io(nir) == 0 && count_output_io(nir) == 0,
         "%s: %u input and %u output I/O intrinsics left after the poly "
         "lowering",
         name, count_input_io(nir), count_output_io(nir));

   finish_tcs_and_compile(nir, name);
   ralloc_free(nir);
}

/* 域着色器：硬件变体与软件变体。硬件变体的输入从外壳输出缓冲取（逐调用数组），
 * 输出是硬件 varying；软件变体把输出写进顶点输出缓冲，给几何链读。剔除距离另写
 * 一份插值量，片元着色器按它判剔除。
 */
static void
run_tes_clip_case(const uint32_t *spv, unsigned words, const char *name,
                  bool has_cull)
{
   nir_shader *hw =
      tess_prepare_distances(spv, words, MESA_SHADER_TESS_EVAL, true);
   if (hw == NULL)
      return;

   CHECK(hw->info.clip_distance_array_size == 1,
         "%s: the evaluation shader declares %u clip distances, want 1", name,
         hw->info.clip_distance_array_size);
   CHECK(hw->info.cull_distance_array_size == (has_cull ? 1u : 0u),
         "%s: the evaluation shader declares %u cull distances, want %u", name,
         hw->info.cull_distance_array_size, has_cull ? 1u : 0u);

   CHECK(count_compact_distance_vars(hw) == 0,
         "%s: %u compact distance variables are left in the evaluation shader",
         name, count_compact_distance_vars(hw));
   CHECK(has_vec4_distance_var(hw, VARYING_SLOT_CLIP_DIST0),
         "%s: the evaluation shader has no vec4 clip distance slot", name);
   CHECK(has_vec4_distance_var(hw, VARYING_SLOT_CULL_DIST0) == has_cull,
         "%s: the evaluation shader %s a vec4 cull distance slot", name,
         has_cull ? "has no" : "has");

   tess_lower_io(hw);

   /* 剔除距离的原值照写，插值量另写进两个单独的槽（见 panvk_clip_cull.h） */
   CHECK(has_output_store(hw, VARYING_SLOT_CULL_DIST0) == has_cull,
         "%s: the evaluation shader %s the cull distance", name,
         has_cull ? "does not write" : "writes");
   CHECK(has_output_store(hw, PANVK_CULL_INSIDE_SLOT0) == has_cull,
         "%s: the evaluation shader %s the cull inside value", name,
         has_cull ? "does not write" : "writes");

   (void)poly_nir_lower_tes(hw, true);
   pan_nir_move_point_size_after_outputs(hw);

   CHECK(hw->info.stage == MESA_SHADER_VERTEX && hw->info.vs.tes_poly,
         "%s: the hardware variant is not a hardware vertex shader", name);
   CHECK(count_input_io(hw) == 0,
         "%s: %u inputs are still read through I/O after the TES lowering", name,
         count_input_io(hw));

   panvk_nir_lower_poly_intrinsics(hw);
   substitute_sysvals_for_test(hw);
   check_leftover_intrinsics(hw, false, name);
   compile_v10(hw, false, false, name);
   ralloc_free(hw);

   /* 软件变体：下一阶段有几何着色器时编（开发板 vert_tess_geom 那一组）。留在域阶段
    * 时把输出写改成写顶点输出缓冲，再改成 VERTEX 阶段按软件顶点着色器编。
    */
   nir_shader *sw =
      tess_prepare_distances(spv, words, MESA_SHADER_TESS_EVAL, true);
   tess_lower_io(sw);

   (void)poly_nir_lower_tes(sw, false);
   (void)poly_nir_lower_vs_before_gs(sw);
   sw->info.stage = MESA_SHADER_VERTEX;
   memset(&sw->info.vs, 0, sizeof(sw->info.vs));

   panvk_nir_postprocess(sw, BOARD_GPU_ID, true);
   lower_vs_sw_for_test(sw);

   CHECK(count_output_io(sw) == 0,
         "%s: %u shader output writes are left in the software evaluation "
         "shader",
         name, count_output_io(sw));

   substitute_sysvals_for_test(sw);
   check_leftover_intrinsics(sw, false, name);
   compile_v10_postprocessed(sw, true, false, name);
   ralloc_free(sw);
}

/* dEQP-VK.clipping.user_defined.clip_distance.vert_tess 的三个阶段：顶点、外壳、
 * 域着色器都在 gl_PerVertex 块里声明 gl_ClipDistance[1]，外壳逐调用复制、域按
 * 重心坐标插值。另有一组同时声明 gl_ClipDistance 与 gl_CullDistance 的外壳与域
 * 着色器，核对两条距离各占一组槽、剔除距离另写插值量。
 */
void
test_tess_clip_cull_distance(void)
{
   run_vs_clip_case(clip_tess_vs_spv, CLIP_TESS_VS_SPV_WORDS, "clip vs");

   run_tcs_clip_case(clip_tess_tesc_spv, CLIP_TESS_TESC_SPV_WORDS, "clip tesc",
                     false);
   run_tes_clip_case(clip_tess_tese_spv, CLIP_TESS_TESE_SPV_WORDS, "clip tese",
                     false);

   run_tcs_clip_case(clip_cull_tess_tesc_spv, CLIP_CULL_TESS_TESC_SPV_WORDS,
                     "clip cull tesc", true);
   run_tes_clip_case(clip_cull_tess_tese_spv, CLIP_CULL_TESS_TESE_SPV_WORDS,
                     "clip cull tese", true);
}

/* 执行模式的全部取值：域三个（另有未指定）、间隔三种（另有未指定）、绕向两个、
 * 点模式开与关，共 64 种。用真实的三角形域模块改 NIR 里的执行模式。
 */
void
test_tes_execution_modes(void)
{
   static const enum tess_primitive_mode modes[] = {
      TESS_PRIMITIVE_UNSPECIFIED,
      TESS_PRIMITIVE_TRIANGLES,
      TESS_PRIMITIVE_QUADS,
      TESS_PRIMITIVE_ISOLINES,
   };
   static const enum gl_tess_spacing spacings[] = {
      TESS_SPACING_UNSPECIFIED,
      TESS_SPACING_EQUAL,
      TESS_SPACING_FRACTIONAL_ODD,
      TESS_SPACING_FRACTIONAL_EVEN,
   };

   for (unsigned m = 0; m < ARRAY_SIZE(modes); m++) {
      for (unsigned s = 0; s < ARRAY_SIZE(spacings); s++) {
         for (unsigned w = 0; w < 2; w++) {
            for (unsigned p = 0; p < 2; p++) {
               nir_shader *nir = tess_prepare(tess_tri_spv, TESS_TRI_SPV_WORDS,
                                              MESA_SHADER_TESS_EVAL);
               if (nir == NULL)
                  return;

               nir->info.tess._primitive_mode = modes[m];
               nir->info.tess.spacing = spacings[s];
               nir->info.tess.ccw = w != 0;
               nir->info.tess.point_mode = p != 0;

               struct panvk_tess_info info;
               struct panvk_tess_layout layout;
               panvk_tess_info_fill(&info, &layout, nir);
               CHECK(info.mode == modes[m] && info.spacing == spacings[s] &&
                        info.ccw == (w != 0) && info.points == (p != 0),
                     "tes modes %u/%u/%u/%u: the stored info does not match", m,
                     s, w, p);

               tess_lower_io(nir);

               (void)poly_nir_lower_tes(nir, true);
               pan_nir_move_point_size_after_outputs(nir);
               panvk_nir_lower_poly_intrinsics(nir);
               substitute_sysvals_for_test(nir);

               char where[64];
               snprintf(where, sizeof(where), "tes modes %u/%u/%u/%u", m, s, w,
                        p);
               check_leftover_intrinsics(nir, false, where);
               compile_v10(nir, false, false, where);
               ralloc_free(nir);
            }
         }
      }
   }
}

/* 细分信息与输出布局的序列化往返。外壳着色器存的一份是零值（域、间隔、绕向与点
 * 模式全为未指定），run_tcs_case 往返的就是这一份；域着色器的非零四字段此前没经过
 * 序列化。这里按头文件的每个取值各走一遍，共 3 × 3 × 2 × 2 种。等值线、分数奇数
 * 间隔、点模式开、顺时针这一组的四个字节是 3、2、1、0，互不相同，字段次序写错也能
 * 发现。布局取真实外壳着色器的一份，与信息同一趟存。
 */
void
test_tess_serialize(void)
{
   nir_shader *tcs = tess_prepare(tess_tesc32_spv, TESS_TESC32_SPV_WORDS,
                                  MESA_SHADER_TESS_CTRL);
   if (tcs == NULL)
      return;

   struct panvk_tess_info tcs_info;
   struct panvk_tess_layout layout;
   panvk_tess_info_fill(&tcs_info, &layout, tcs);
   ralloc_free(tcs);

   /* 外壳着色器不声明这四个字段，它的这一份只是取布局的副产物 */
   (void)tcs_info;

   static const enum tess_primitive_mode modes[] = {
      TESS_PRIMITIVE_TRIANGLES,
      TESS_PRIMITIVE_QUADS,
      TESS_PRIMITIVE_ISOLINES,
   };
   static const enum gl_tess_spacing spacings[] = {
      TESS_SPACING_EQUAL,
      TESS_SPACING_FRACTIONAL_ODD,
      TESS_SPACING_FRACTIONAL_EVEN,
   };

   for (unsigned m = 0; m < ARRAY_SIZE(modes); m++) {
      for (unsigned s = 0; s < ARRAY_SIZE(spacings); s++) {
         for (unsigned p = 0; p < 2; p++) {
            for (unsigned w = 0; w < 2; w++) {
               const struct panvk_tess_info info = {
                  .mode = modes[m],
                  .spacing = spacings[s],
                  .points = p != 0,
                  .ccw = w != 0,
               };

               struct blob blob;
               blob_init(&blob);
               panvk_tess_serialize(&blob, &info, &layout);

               struct blob_reader reader;
               blob_reader_init(&reader, blob.data, blob.size);

               struct panvk_tess_info back_info;
               struct panvk_tess_layout back_layout;
               panvk_tess_deserialize(&reader, &back_info, &back_layout);

               char where[64];
               snprintf(where, sizeof(where), "tess serialize %u/%u/%u/%u", m, s,
                        p, w);

               CHECK(!reader.overrun, "%s: the serialized blob overran", where);
               CHECK(back_info.mode == info.mode, "%s: mode %u, want %u", where,
                     back_info.mode, info.mode);
               CHECK(back_info.spacing == info.spacing,
                     "%s: spacing %u, want %u", where, back_info.spacing,
                     info.spacing);
               CHECK(back_info.points == info.points,
                     "%s: point mode %d, want %d", where, back_info.points,
                     info.points);
               CHECK(back_info.ccw == info.ccw, "%s: winding %d, want %d", where,
                     back_info.ccw, info.ccw);
               CHECK(back_layout.per_vertex_outputs ==
                           layout.per_vertex_outputs &&
                        back_layout.output_stride == layout.output_stride &&
                        back_layout.output_patch_size ==
                           layout.output_patch_size &&
                        back_layout.nr_patch_outputs == layout.nr_patch_outputs,
                     "%s: the TCS output layout did not survive serialization",
                     where);

               blob_finish(&blob);
            }
         }
      }
   }
}

/* 两个软件变体的判据：顶点着色器在下一阶段是外壳或几何、自己带流输出、多边形
 * 模式或写内存时编；域着色器在下一阶段是几何、自己带流输出、多边形模式
 * （多边形模式几何着色器沿细分接几何链运行，第一步是域着色器
 * 的软件变体）或写内存时编。逐项与组合都核对一遍。
 */
void
test_tess_variants_needed(void)
{
   static const struct {
      VkShaderStageFlags next;
      bool xfb, fill, sidefx;
      bool want_vs, want_tes;
      const char *what;
   } cases[] = {
      {0, false, false, false, false, false, "nothing follows"},
      {VK_SHADER_STAGE_VERTEX_BIT, false, false, false, false, false,
       "vertex stage only"},
      {VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, false, false, false, true,
       false, "vertex to TCS"},
      {VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, false, false, false, false,
       false, "vertex to TES"},
      {VK_SHADER_STAGE_GEOMETRY_BIT, false, false, false, true, true,
       "followed by geometry"},
      {VK_SHADER_STAGE_FRAGMENT_BIT, false, false, false, false, false,
       "fragment stage only"},
      {0, true, false, false, true, true, "transform feedback"},
      {0, false, true, false, true, true, "fillModeNonSolid"},
      {0, false, false, true, true, true, "vertex stage side effects"},
      {VK_SHADER_STAGE_GEOMETRY_BIT, true, true, true, true, true,
       "geometry with transform feedback and side effects"},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      /* 不打开 geometryShader 时按前四项判；打开时邻接拓扑可能出现，一律要编
       * （见 panvk_passthrough_gs_test.c 的 test_vs_chain_criteria）。 */
      CHECK(panvk_vs_sw_variant_needed(cases[i].next, cases[i].xfb,
                                       cases[i].fill, cases[i].sidefx,
                                       false) == cases[i].want_vs,
            "vs sw variant (%s): next 0x%x", cases[i].what, cases[i].next);
      CHECK(panvk_vs_sw_variant_needed(cases[i].next, cases[i].xfb,
                                       cases[i].fill, cases[i].sidefx, true),
            "vs sw variant (%s) with geometryShader enabled: next 0x%x",
            cases[i].what, cases[i].next);
      CHECK(panvk_tes_sw_variant_needed(cases[i].next, cases[i].xfb,
                                        cases[i].fill,
                                        cases[i].sidefx) == cases[i].want_tes,
            "tes sw variant (%s): next 0x%x", cases[i].what, cases[i].next);
   }
}

/* 外壳与域着色器各存一份细分信息，合并取有值的那一份（零值表示未指定）。 */
void
test_tess_info_merge(void)
{
   const struct panvk_tess_info tcs = {0};
   const struct panvk_tess_info tes = {
      .mode = TESS_PRIMITIVE_QUADS,
      .spacing = TESS_SPACING_FRACTIONAL_EVEN,
      .points = true,
      .ccw = true,
   };

   static const struct {
      struct panvk_tess_info a, b;
      const char *what;
   } cases[] = {
      {.a = {0}, .b = {0}, .what = "two empty"},
      {.a = {0}, .b = {.mode = TESS_PRIMITIVE_QUADS,
                       .spacing = TESS_SPACING_FRACTIONAL_EVEN,
                       .points = true, .ccw = true},
       .what = "TCS empty, TES set"},
      {.a = {.mode = TESS_PRIMITIVE_QUADS,
             .spacing = TESS_SPACING_FRACTIONAL_EVEN,
             .points = true, .ccw = true},
       .b = {0},
       .what = "TES set, TCS empty"},
      {.a = {.mode = TESS_PRIMITIVE_ISOLINES,
             .spacing = TESS_SPACING_EQUAL, .ccw = false},
       .b = {.mode = TESS_PRIMITIVE_ISOLINES,
             .spacing = TESS_SPACING_EQUAL, .ccw = false},
       .what = "both set to the same"},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const struct panvk_tess_info a = cases[i].a;
      const struct panvk_tess_info b = cases[i].b;
      const struct panvk_tess_info merged = panvk_tess_info_merge(a, b);

      /* 合并的结果与两份里"有值的那一份"逐字段相同 */
      const struct panvk_tess_info want = {
         .mode = a.mode != TESS_PRIMITIVE_UNSPECIFIED ? a.mode : b.mode,
         .spacing = a.spacing != TESS_SPACING_UNSPECIFIED ? a.spacing
                                                         : b.spacing,
         .points = a.points || b.points,
         .ccw = a.ccw || b.ccw,
      };

      CHECK(merged.mode == want.mode && merged.spacing == want.spacing &&
               merged.points == want.points && merged.ccw == want.ccw,
            "tess merge (%s): got %u/%u/%d/%d, want %u/%u/%d/%d",
            cases[i].what, merged.mode, merged.spacing, merged.points,
            merged.ccw, want.mode, want.spacing, want.points, want.ccw);

      /* 交换次序结果相同 */
      const struct panvk_tess_info swapped = panvk_tess_info_merge(b, a);
      CHECK(merged.mode == swapped.mode &&
               merged.spacing == swapped.spacing &&
               merged.points == swapped.points && merged.ccw == swapped.ccw,
            "tess merge (%s): swapping the two inputs changed the result",
            cases[i].what);
   }

   /* 域着色器的那一份（上面 tes）合并后原样保留 */
   const struct panvk_tess_info merged = panvk_tess_info_merge(tcs, tes);
   CHECK(merged.mode == tes.mode && merged.spacing == tes.spacing &&
            merged.points == tes.points && merged.ccw == tes.ccw,
         "tess merge: the TCS-only values did not come from the TES");
}

/* 降完之后 gl_TessCoord 的 z。nir_lower_tess_coord_z 把整条 load_tess_coord 换成
 * vec3(x, y, z)：前两个分量是同一个 vec2 的第 0、1 个分量（nir_channel 生成的两条
 * mov）。找不到这条 vec3 时返回 NULL。
 */
static nir_def *
find_tess_coord_z(nir_shader *s)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_alu)
               continue;

            nir_alu_instr *vec = nir_instr_as_alu(instr);
            if (vec->op != nir_op_vec3)
               continue;

            nir_alu_instr *x = nir_src_as_alu(vec->src[0].src);
            nir_alu_instr *y = nir_src_as_alu(vec->src[1].src);
            if (x == NULL || y == NULL || x->op != nir_op_mov ||
                y->op != nir_op_mov || x->src[0].src.ssa != y->src[0].src.ssa ||
                x->src[0].src.ssa->num_components != 2 ||
                x->src[0].swizzle[0] != 0 || y->src[0].swizzle[0] != 1)
               continue;

            return vec->src[2].src.ssa;
         }
      }
   }

   return NULL;
}

/* z 是 1 − y − x：外层 fsub 的减数是 x，被减数是 (1 − y) 这条 fsub。 */
static bool
tess_coord_z_is_one_minus_xy(nir_def *z)
{
   nir_alu_instr *sub = nir_def_as_alu_or_null(z);
   if (sub == NULL || sub->op != nir_op_fsub)
      return false;

   nir_alu_instr *one_minus_y = nir_src_as_alu(sub->src[0].src);
   if (one_minus_y == NULL || one_minus_y->op != nir_op_fsub)
      return false;

   nir_scalar one = nir_scalar_resolved(one_minus_y->src[0].src.ssa, 0);
   return nir_scalar_is_const(one) && nir_scalar_as_float(one) == 1.0f;
}

/* 执行模式只在外壳着色器里声明时，编译前把它并进域着色器的 NIR：域着色器的硬件
 * 变体因此补上点大小写，存下来的一份信息也是合并值。三种声明方式各走一遍。
 *
 * 输入是真实的两个模块：外壳着色器用 tess_tesc_spv（3 个控制点，本身不声明执行
 * 模式），域着色器用 tess_tri_spv（本身声明三角形域、等距间隔、逆时针）。声明的
 * 取值照开发板实测：dEQP-VK.tessellation.tesscoord 的
 * triangles_equal_spacing_execution_mode_in_tesc 等 9 条（三角形、四边形、等值线
 * 域各三种间隔），以及 dEQP-VK.tessellation.fractional_spacing 的 hlsl_odd 与
 * hlsl_even 两条。用例名带域与间隔，后缀 execution_mode_in_tesc 表示执行模式只
 * 写在外壳着色器里。本测用的取值是三角形域、等距间隔、逆时针与点模式，与
 * triangles_equal_spacing_execution_mode_in_tesc 一条相同。
 */
void
test_tess_merge_nir_info(void)
{
   static const struct {
      bool in_tcs, in_tes;
      const char *what;
   } cases[] = {
      {.in_tcs = true, .in_tes = false, .what = "declared in the TCS only"},
      {.in_tcs = false, .in_tes = true, .what = "declared in the TES only"},
      {.in_tcs = true, .in_tes = true, .what = "declared in both"},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      nir_shader *tcs = tess_prepare(tess_tesc_spv, TESS_TESC_SPV_WORDS,
                                     MESA_SHADER_TESS_CTRL);
      nir_shader *tes = tess_prepare(tess_tri_spv, TESS_TRI_SPV_WORDS,
                                     MESA_SHADER_TESS_EVAL);
      if (tcs == NULL || tes == NULL)
         return;

      /* 先把两边都清成未指定（外壳着色器的一份本来就是零值，域着色器的模块声明了
       * 三角形域），再按用例设置。 */
      tcs->info.tess._primitive_mode = TESS_PRIMITIVE_UNSPECIFIED;
      tcs->info.tess.spacing = TESS_SPACING_UNSPECIFIED;
      tcs->info.tess.ccw = false;
      tcs->info.tess.point_mode = false;
      tes->info.tess._primitive_mode = TESS_PRIMITIVE_UNSPECIFIED;
      tes->info.tess.spacing = TESS_SPACING_UNSPECIFIED;
      tes->info.tess.ccw = false;
      tes->info.tess.point_mode = false;

      const bool declared = cases[i].in_tcs || cases[i].in_tes;

      if (cases[i].in_tcs) {
         tcs->info.tess._primitive_mode = TESS_PRIMITIVE_TRIANGLES;
         tcs->info.tess.spacing = TESS_SPACING_EQUAL;
         tcs->info.tess.ccw = true;
         tcs->info.tess.point_mode = true;
      }

      if (cases[i].in_tes) {
         tes->info.tess._primitive_mode = TESS_PRIMITIVE_TRIANGLES;
         tes->info.tess.spacing = TESS_SPACING_EQUAL;
         tes->info.tess.ccw = true;
         tes->info.tess.point_mode = true;
      }

      const unsigned tcs_vertices_out = tcs->info.tess.tcs_vertices_out;

      panvk_tess_merge_nir_info(tcs, tes);

      /* 合并后域着色器的一份是声明的取值；没有声明的用例保持未指定 */
      CHECK(tes->info.tess._primitive_mode ==
                   (declared ? TESS_PRIMITIVE_TRIANGLES
                             : TESS_PRIMITIVE_UNSPECIFIED) &&
               tes->info.tess.spacing == (declared ? TESS_SPACING_EQUAL
                                                   : TESS_SPACING_UNSPECIFIED) &&
               tes->info.tess.ccw == declared &&
               tes->info.tess.point_mode == declared,
            "tess merge nir (%s): the TES info is %u/%u/%d/%d", cases[i].what,
            tes->info.tess._primitive_mode, tes->info.tess.spacing,
            tes->info.tess.ccw, tes->info.tess.point_mode);

      /* tcs_vertices_out 是外壳着色器独有的，合并不动它 */
      CHECK(tes->info.tess.tcs_vertices_out == 0 &&
               tcs->info.tess.tcs_vertices_out == tcs_vertices_out,
            "tess merge nir (%s): the merge wrote tcs_vertices_out",
            cases[i].what);

      /* 存下来的一份信息与合并值一致 */
      struct panvk_tess_info info;
      struct panvk_tess_layout layout;
      panvk_tess_info_fill(&info, &layout, tes);
      CHECK(info.mode == tes->info.tess._primitive_mode &&
               info.spacing == tes->info.tess.spacing &&
               info.points == tes->info.tess.point_mode &&
               info.ccw == tes->info.tess.ccw,
            "tess merge nir (%s): the stored TES info does not match",
            cases[i].what);

      /* 硬件变体：点模式由合并值决定，poly 因此补一条点大小写，程序编得出来 */
      tess_lower_io(tes);
      (void)poly_nir_lower_tes(tes, true);
      pan_nir_move_point_size_after_outputs(tes);

      CHECK(has_output_store(tes, VARYING_SLOT_PSIZ) == declared,
            "tess merge nir (%s): the hardware variant %s a point size write",
            cases[i].what, declared ? "does not have" : "has");

      panvk_nir_lower_poly_intrinsics(tes);
      substitute_sysvals_for_test(tes);
      check_leftover_intrinsics(tes, false, cases[i].what);
      compile_v10(tes, false, false, cases[i].what);

      ralloc_free(tes);
      ralloc_free(tcs);
   }

   /* gl_TessCoord 的 z 也按合并后的域算：执行模式只在外壳着色器里声明时，三角形
    * 域 z = 1 − y − x，四边形域 z = 0（nir_lower_tess_coord_z）。 */
   static const struct {
      const uint32_t *spv;
      unsigned words;
      enum tess_primitive_mode mode;
      const char *what;
   } z_cases[] = {
      {.spv = tess_tri_spv, .words = TESS_TRI_SPV_WORDS,
       .mode = TESS_PRIMITIVE_TRIANGLES, .what = "triangles in the TCS only"},
      {.spv = tess_quad_spv, .words = TESS_QUAD_SPV_WORDS,
       .mode = TESS_PRIMITIVE_QUADS, .what = "quads in the TCS only"},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(z_cases); i++) {
      nir_shader *tcs = tess_prepare(tess_tesc_spv, TESS_TESC_SPV_WORDS,
                                     MESA_SHADER_TESS_CTRL);
      nir_shader *tes = tess_prepare(z_cases[i].spv, z_cases[i].words,
                                     MESA_SHADER_TESS_EVAL);
      if (tcs == NULL || tes == NULL)
         return;

      /* 执行模式只写在外壳着色器里：域着色器的一份清成未指定 */
      tcs->info.tess._primitive_mode = z_cases[i].mode;
      tes->info.tess._primitive_mode = TESS_PRIMITIVE_UNSPECIFIED;

      panvk_tess_merge_nir_info(tcs, tes);
      CHECK(tes->info.tess._primitive_mode == z_cases[i].mode,
            "tess merge nir (%s): the TES declares domain %u after the merge",
            z_cases[i].what, tes->info.tess._primitive_mode);

      tess_lower_io(tes);
      (void)poly_nir_lower_tes(tes, true);

      nir_def *z = find_tess_coord_z(tes);
      CHECK(z != NULL, "tess merge nir (%s): gl_TessCoord is not lowered",
            z_cases[i].what);

      if (z != NULL && z_cases[i].mode == TESS_PRIMITIVE_TRIANGLES) {
         CHECK(tess_coord_z_is_one_minus_xy(z),
               "tess merge nir (%s): z is not 1 - y - x", z_cases[i].what);
      } else if (z != NULL) {
         nir_scalar c = nir_scalar_resolved(z, 0);
         CHECK(nir_scalar_is_const(c) && nir_scalar_as_float(c) == 0.0f,
               "tess merge nir (%s): z is not the constant 0", z_cases[i].what);
      }

      ralloc_free(tes);
      ralloc_free(tcs);
   }
}

/* 把着色器里所有写 shader 输出的指令删掉，重新收集 outputs_written。 */
static void
drop_shader_outputs(nir_shader *s)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr_safe(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic == nir_intrinsic_store_output)
               nir_instr_remove(instr);
         }
      }
   }

   nir_shader_gather_info(s, nir_shader_get_entrypoint(s));
}

/* 在入口块的末尾按开发板实测的形态写存储缓冲（`tess-nir/c1.out` 里那份域着色器降完
 * 描述符后的形状）：先对计数原子加取得下标，再按"下标 × 16 + 16"写 gl_TessCoord。
 * 地址是驱动降完描述符后的固定值，与单测其它地方一样。 */
static void
add_board_store(nir_shader *s)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(s);
   nir_builder b = nir_builder_at(nir_after_impl(impl));

   nir_def *base = nir_imm_int64(&b, 0x50000000ull);
   nir_def *count = nir_global_atomic(&b, 32, base, nir_imm_int(&b, 1),
                                      .atomic_op = nir_atomic_op_iadd);
   nir_def *index = nir_u2u64(&b, count);
   nir_def *addr =
      nir_iadd(&b, base, nir_iadd_imm(&b, nir_imul_imm(&b, index, 16), 16));

   nir_store_global(&b, nir_load_tess_coord(&b), addr);
}

/* 点大小写这条指令的槽号与分量类型。 */
static bool
point_size_store_info(nir_shader *s, unsigned *base, nir_alu_type *type)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_output ||
                nir_intrinsic_io_semantics(intr).location != VARYING_SLOT_PSIZ)
               continue;

            *base = nir_intrinsic_base(intr);
            *type = nir_intrinsic_src_type(intr);
            return true;
         }
      }
   }

   return false;
}

/* 点模式、不写位置、一个顶点输出都没有的域着色器（任务单点名的形状：只用原子计数把
 * gl_TessCoord 写进存储缓冲）。硬件变体要补一条点大小写，软件变体把输出写进顶点输出
 * 缓冲，两份都编一遍。
 *
 * 这一份本身不触发内部几何着色器的位宽断言：软件变体一个输出都没有，直通几何着色器的
 * 键里不含点大小（键的输出位取软件变体的 outputs_written）；硬件变体编得出来。断言来自
 * 同一用例里另写 gl_PointSize 的那份域着色器，见 panvk_passthrough_gs_test 的
 * test_point_size。 */
void
test_tes_point_mode_no_outputs(void)
{
   for (unsigned sw = 0; sw < 2; sw++) {
      nir_shader *nir =
         tess_prepare(tess_tri_spv, TESS_TRI_SPV_WORDS, MESA_SHADER_TESS_EVAL);
      if (nir == NULL)
         return;

      nir->info.tess.point_mode = true;
      tess_lower_io(nir);
      drop_shader_outputs(nir);
      add_board_store(nir);
      nir->info.writes_memory = true;

      CHECK(nir->info.outputs_written == 0,
            "tes point no outputs (%s): %" PRIx64 " outputs are still written",
            sw ? "sw" : "hw", nir->info.outputs_written);

      if (sw) {
         (void)poly_nir_lower_tes(nir, false);
         (void)poly_nir_lower_vs_before_gs(nir);
         nir->info.stage = MESA_SHADER_VERTEX;
         memset(&nir->info.vs, 0, sizeof(nir->info.vs));

         panvk_nir_postprocess(nir, BOARD_GPU_ID, true);
         lower_vs_sw_for_test(nir);
         substitute_sysvals_for_test(nir);
         compile_v10_postprocessed(nir, true, false, "tes point no outputs sw");
      } else {
         (void)poly_nir_lower_tes(nir, true);
         pan_nir_move_point_size_after_outputs(nir);

         CHECK(has_output_store(nir, VARYING_SLOT_PSIZ),
               "tes point no outputs (hw): no point size write");

         /* 没有别的输出时点大小占 0 号槽，分量类型是 32 位浮点：后端按 32 位夹取
          * 之后再收窄成 f16。 */
         unsigned base = ~0u;
         nir_alu_type type = nir_type_invalid;
         CHECK(point_size_store_info(nir, &base, &type),
               "tes point no outputs (hw): no point size store");
         CHECK(base == 0,
               "tes point no outputs (hw): the point size is at slot %u, want 0",
               base);
         CHECK(type == nir_type_float32,
               "tes point no outputs (hw): the point size store type is 0x%x",
               (unsigned)type);

         panvk_nir_lower_poly_intrinsics(nir);
         substitute_sysvals_for_test(nir);
         compile_v10(nir, false, false, "tes point no outputs hw");
      }

      ralloc_free(nir);
   }
}

/* 域、间隔与点模式的九份真实模块：等距且不点模式的三份已由 test_tess_eval_shader
 * 覆盖，这里补每个域的分数偶数、分数奇数与点模式（配等距间隔）。
 */
void
test_tes_domain_spacings(void)
{
   static const struct {
      const uint32_t *spv;
      unsigned words;
      const char *name;
      enum tess_primitive_mode mode;
      enum gl_tess_spacing spacing;
      bool points;
   } cases[] = {
      {tess_modes_tri_even_spv, TESS_MODES_TRI_EVEN_SPV_WORDS, "tes tri even",
       TESS_PRIMITIVE_TRIANGLES, TESS_SPACING_FRACTIONAL_EVEN, false},
      {tess_modes_tri_odd_spv, TESS_MODES_TRI_ODD_SPV_WORDS, "tes tri odd",
       TESS_PRIMITIVE_TRIANGLES, TESS_SPACING_FRACTIONAL_ODD, false},
      {tess_modes_tri_point_spv, TESS_MODES_TRI_POINT_SPV_WORDS,
       "tes tri point", TESS_PRIMITIVE_TRIANGLES, TESS_SPACING_EQUAL, true},
      {tess_modes_quad_even_spv, TESS_MODES_QUAD_EVEN_SPV_WORDS, "tes quad even",
       TESS_PRIMITIVE_QUADS, TESS_SPACING_FRACTIONAL_EVEN, false},
      {tess_modes_quad_odd_spv, TESS_MODES_QUAD_ODD_SPV_WORDS, "tes quad odd",
       TESS_PRIMITIVE_QUADS, TESS_SPACING_FRACTIONAL_ODD, false},
      {tess_modes_quad_point_spv, TESS_MODES_QUAD_POINT_SPV_WORDS,
       "tes quad point", TESS_PRIMITIVE_QUADS, TESS_SPACING_EQUAL, true},
      {tess_modes_iso_even_spv, TESS_MODES_ISO_EVEN_SPV_WORDS, "tes iso even",
       TESS_PRIMITIVE_ISOLINES, TESS_SPACING_FRACTIONAL_EVEN, false},
      {tess_modes_iso_odd_spv, TESS_MODES_ISO_ODD_SPV_WORDS, "tes iso odd",
       TESS_PRIMITIVE_ISOLINES, TESS_SPACING_FRACTIONAL_ODD, false},
      {tess_modes_iso_point_spv, TESS_MODES_ISO_POINT_SPV_WORDS,
       "tes iso point", TESS_PRIMITIVE_ISOLINES, TESS_SPACING_EQUAL, true},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      run_tes_case(cases[i].spv, cases[i].words, cases[i].name, cases[i].mode,
                   cases[i].spacing, cases[i].points, false);
   }
}

