/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 几何着色器各段与软件顶点着色器的离线编译单测。
 *
 * 用例来自 GLSL 编好的 SPIR-V（poly_shaders/ 下的 .geom / .vert，命令写在文件头），
 * 经 spirv_to_nir 进 NIR，再走驱动同序的降低（panvk_nir_lower_poly.c 与
 * panvk_nir_lower_gs.c），最后用 pan_shader_compile 按 v10 编一遍。断言四件事：
 *   1. 本测试该降的内部指令降干净了，剩下的只是留给 sysval 的那几条；
 *   2. 拿 sysval 的替身值降掉之后，一条 *_poly 内部指令都不剩；
 *   3. 各段编出非空二进制（静态形状的主 GS 允许为空，见下）；
 *   4. rast 输出修正的字段与流输出写的段判断按设计改过；
 *   5. 软件顶点着色器按驱动的次序降低后，写进顶点输出缓冲的 gl_Position 没做视口
 *      变换。
 *   6. 主体为空的计算着色器编出 0 字节，驱动据此跳过派发，计算调用统计不能跟着
 *      跳过。
 *   7. 软件顶点着色器里逐实例属性的顶点号操作数按掩码换成实例号
 *      （test_sw_vs_instance_attribs，用 vkgeom gs-inst-attr 的顶点着色器）。
 *
 * 驱动里取这些地址与动态状态的是 panvk_lower_sysvals（本测试接上）；这里用固定值
 * 代替，统计地址走驱动同一个算式。离线编译只关心指令没了、编出码，不关心运行时
 * 地址。
 */
// 文档：VK-RAST-FILL


#include "panvk_nir_lower_poly_test.h"

int failures;

int
glsl_type_size(const struct glsl_type *type, bool bindless)
{
   return glsl_count_attribute_slots(type, false);
}

/* 打印一段程序的 NIR。核对"没有副作用的几何着色器生成的 NIR 逐字不变"时，用环境
 * 变量 PANVK_TEST_DUMP_NIR 打开，把标准输出重定向到文件后比较两次导出的结果。 */
void
dump_nir(nir_shader *s, const char *where)
{
   if (s == NULL || getenv("PANVK_TEST_DUMP_NIR") == NULL)
      return;

   printf("=== %s ===\n", where);
   nir_print_shader(s, stdout);
   printf("=== end %s ===\n", where);
   fflush(stdout);
}

nir_shader *
spirv_to_nir_for_test(const uint32_t *words, unsigned word_count,
                      mesa_shader_stage stage)
{
   struct spirv_to_nir_options opts = {
      .environment = NIR_SPIRV_VULKAN,
   };

   nir_shader *nir = spirv_to_nir(words, word_count, NULL, 0, stage, "main",
                                  &opts,
                                  pan_get_nir_shader_compiler_options(GPU_ARCH));
   CHECK(nir != NULL, "spirv_to_nir returned NULL for %s",
         mesa_shader_stage_name(stage));
   return nir;
}

/* CTS 的 SPIR-V 带函数调用、函数内与私有变量的初值。驱动拿到的 NIR 已经由 Vulkan
 * 运行库内联并去掉这些（vk_nir.c 的 vk_spirv_to_nir），这里照同样的次序做一遍。 */
void
vk_nir_cleanup_for_test(nir_shader *nir)
{
   nir_lower_variable_initializers(nir, nir_var_function_temp);
   nir_lower_returns(nir);
   nir_inline_functions(nir);
   nir_opt_copy_prop(nir);
   nir_opt_constant_folding(nir);
   nir_opt_deref(nir);
   nir_remove_non_entrypoints(nir);
   nir_lower_variable_initializers(nir, ~0);
   nir_split_var_copies(nir);
   nir_split_per_member_structs(nir);
   nir_remove_dead_variables(nir,
                             nir_var_shader_in | nir_var_shader_out |
                                nir_var_system_value,
                             NULL);
}

nir_shader *
spirv_to_nir_vk_for_test(const uint32_t *words, unsigned word_count,
                         mesa_shader_stage stage)
{
   nir_shader *nir = spirv_to_nir_for_test(words, word_count, stage);
   if (nir == NULL)
      return NULL;

   vk_nir_cleanup_for_test(nir);
   return nir;
}

/* 记录的指令名是否属于"本测试要降干净的"一类：*_poly 内部指令，以及由 sysval 取得的
 * 两个动态状态。参数缓冲与统计缓冲的地址不算（那几个是 sysval 内容）。 */
static bool
intr_name_interesting(nir_intrinsic_op op, const char **name_out)
{
   const char *name = nir_intrinsic_infos[op].name;
   size_t len = strlen(name);

   if ((len > 5 && !strcmp(name + len - 5, "_poly")) ||
       op == nir_intrinsic_load_provoking_last ||
       op == nir_intrinsic_load_rasterization_stream) {
      *name_out = name;
      return true;
   }

   return false;
}

/* 本测试不降、留给 sysval 取值的五条：参数缓冲与统计缓冲的地址，以及两个动态状态。
 * 各段用到的只是其中一部分，最后要求四条程序合起来把五条都用上。 */
static const char *const sysval_intrinsics[] = {
   "load_vertex_param_buffer_poly",
   "load_geometry_param_buffer_poly",
   "load_stat_query_address_poly",
   "load_provoking_last",
   "load_rasterization_stream",
};

static unsigned sysval_intrinsic_seen[ARRAY_SIZE(sysval_intrinsics)];

/* 断言本测试降完之后只剩上面五条（allow_sysvals 为假表示一条都不许剩）。 */
void
check_leftover_intrinsics(nir_shader *s, bool allow_sysvals, const char *where)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            const char *name;
            if (!intr_name_interesting(nir_instr_as_intrinsic(instr)->intrinsic,
                                       &name))
               continue;

            bool listed = false;
            for (unsigned i = 0; allow_sysvals && i < ARRAY_SIZE(sysval_intrinsics);
                 i++) {
               if (!strcmp(name, sysval_intrinsics[i])) {
                  sysval_intrinsic_seen[i]++;
                  listed = true;
               }
            }

            CHECK(listed, "%s: intrinsic %s left after lowering", where, name);
         }
      }
   }
}

void
check_all_sysvals_exercised(void)
{
   for (unsigned i = 0; i < ARRAY_SIZE(sysval_intrinsics); i++) {
      CHECK(sysval_intrinsic_seen[i] > 0,
            "test: no segment uses %s, the four-segment output changed",
            sysval_intrinsics[i]);
   }
}

/* 视口 sysval 的替身。后处理里的视口变换会新生成这两条。 */
static bool
substitute_graphics_sysvals(nir_builder *b, nir_intrinsic_instr *intr,
                            UNUSED void *data)
{
   b->cursor = nir_before_instr(&intr->instr);

   switch (intr->intrinsic) {
   case nir_intrinsic_load_viewport_scale:
      /* 视口变换用的一组比例与偏移，取 1 与 0 即可，编出的码与真实取值同形 */
      nir_def_replace(&intr->def, nir_imm_vec3(b, 1.0f, 1.0f, 1.0f));
      return true;

   case nir_intrinsic_load_viewport_offset:
      nir_def_replace(&intr->def, nir_imm_vec3(b, 0.0f, 0.0f, 0.0f));
      return true;

   default:
      return false;
   }
}

/* 代替驱动里的 panvk_lower_sysvals 与 sysval 接线：离线编译给固定地址与
 * 固定取值。运行时这些值来自图形 sysval 缓冲，写不写内存不影响编出的码。
 * 统计地址用驱动同一个算式（panvk_nir_stat_query_address），所以这里也测到它。 */
static bool
lower_stat_query_for_test(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_stat_query_address_poly)
      return false;

   const uint32_t flags = *(const uint32_t *)data;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def *addr = panvk_nir_stat_query_address(
      b, nir_imm_int64(b, 0x30000000ull), nir_imm_int(b, flags),
      nir_intrinsic_base(intr), nir_imm_int(b, 1));
   nir_def_replace(&intr->def, addr);
   return true;
}

void
substitute_sysvals_for_test_with(nir_shader *s, uint32_t provoking_last,
                                 uint32_t rasterization_stream)
{
   /* 返回值只表示这一趟有没有改动，这里不看 */
   nir_inline_sysval(s, nir_intrinsic_load_vertex_param_buffer_poly,
                     0x10000000ull);
   nir_inline_sysval(s, nir_intrinsic_load_geometry_param_buffer_poly,
                     0x20000000ull);
   /* 细分的参数缓冲。驱动在绘制时接上 sysval，这里给固定
    * 地址；外壳与域着色器降完之后只剩这一条要驱动的地址。 */
   nir_inline_sysval(s, nir_intrinsic_load_tess_param_buffer_poly,
                     0x40000000ull);
   nir_inline_sysval(s, nir_intrinsic_load_provoking_last, provoking_last);
   nir_inline_sysval(s, nir_intrinsic_load_rasterization_stream,
                     rasterization_stream);
   nir_inline_sysval(s, nir_intrinsic_load_first_vertex, 0);
   nir_inline_sysval(s, nir_intrinsic_load_base_instance, 0);
   nir_inline_sysval(s, nir_intrinsic_load_noperspective_varyings_pan, 0);

   /* 统计的每一位都开，编出的码与运行时全开统计时同形 */
   uint32_t stat_flags = 0x7ff;

   nir_shader_intrinsics_pass(s, lower_stat_query_for_test,
                              nir_metadata_control_flow, &stat_flags);
   nir_shader_intrinsics_pass(s, substitute_graphics_sysvals,
                              nir_metadata_control_flow, NULL);
}

void
substitute_sysvals_for_test(nir_shader *s)
{
   substitute_sysvals_for_test_with(s, 0, 0);
}

/* 已经做过 pan_postprocess_nir 的程序：替身 sysval 后按 v10 编译。 */
void
compile_v10_postprocessed(nir_shader *s, bool no_idvs, bool allow_empty,
                          const char *where)
{
   struct pan_compile_inputs inputs = {
      .gpu_id = BOARD_GPU_ID,
      .gpu_variant = 0,
      .no_idvs = no_idvs,
   };
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;

   /* 后处理里的视口变换会新生成取 sysval 的指令，这里再替身一次 */
   substitute_sysvals_for_test(s);
   pan_shader_compile(s, &inputs, &binary, &info);

   unsigned size = util_dynarray_num_elements(&binary, uint8_t);
   /* 静态形状的主 GS 允许为空：poly 的静态拓扑优化会把它整个折掉，绘制时按
    * main == NULL 不派发。
    */
   CHECK(allow_empty || size > 0, "%s: compiled to an empty binary", where);

   /* 设 PANVK_TEST_DUMP_ASM 时打印编出的指令，人工核对操作数用 */
   if (size > 0 && getenv("PANVK_TEST_DUMP_ASM") != NULL) {
      printf("=== asm %s ===\n", where);
      pan_disassemble(stdout, binary.data, size, BOARD_GPU_ID, false);
      printf("=== end asm %s ===\n", where);
      fflush(stdout);
   }

   util_dynarray_fini(&binary);
}

void
compile_v10(nir_shader *s, bool no_idvs, bool allow_empty, const char *where)
{
   pan_postprocess_nir(s, BOARD_GPU_ID);
   compile_v10_postprocessed(s, no_idvs, allow_empty, where);
}

/* 程序里有几条取视口 sysval 的指令。有就说明做过视口变换。 */
unsigned
count_viewport_sysvals(nir_shader *s)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_op op = nir_instr_as_intrinsic(instr)->intrinsic;
            if (op == nir_intrinsic_load_viewport_scale ||
                op == nir_intrinsic_load_viewport_offset)
               n++;
         }
      }
   }

   return n;
}

/* 代替驱动里的 panvk_lower_load_vs_input（静态函数）：把 load_input 降成
 * load_attribute_pan(顶点号, 实例号, 偏移)。软件变体要换的就是这两个号。 */
bool
lower_vs_input_to_attribute(nir_builder *b, nir_intrinsic_instr *intr,
                            UNUSED void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_input)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def *ld = nir_load_attribute_pan(
      b, intr->def.num_components, intr->def.bit_size,
      PAN_ARCH < 9 ? nir_load_raw_vertex_id_pan(b) : nir_load_vertex_id(b),
      nir_load_instance_id(b), nir_get_io_offset_src(intr)->ssa,
      .base = nir_intrinsic_base(intr),
      .component = nir_intrinsic_component(intr),
      .dest_type = nir_intrinsic_dest_type(intr));
   nir_def_replace(&intr->def, ld);
   return true;
}

#define TEST_INSTANCE_BASE_OFFS 72u

struct instance_base_sub {
   uint32_t value;
   unsigned replaced;
};

/* 把取实例基数的那条 load_push_constant 换成常数。 */
static bool
substitute_instance_base(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   struct instance_base_sub *sub = data;

   if (intr->intrinsic != nir_intrinsic_load_push_constant ||
       nir_intrinsic_base(intr) != TEST_SYSVAL_BASE ||
       !nir_src_is_const(intr->src[0]) ||
       nir_src_as_uint(intr->src[0]) != TEST_INSTANCE_BASE_OFFS)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def_replace(&intr->def, nir_imm_int(b, (int32_t)sub->value));
   sub->replaced++;
   return true;
}

/* 驱动的 panvk_nir_lower_vs_sw，实例基数代成 instance_base。返回代掉的条数：
 * 程序用到实例号（行号、gl_InstanceIndex、属性的实例号操作数）时不为 0。 */
unsigned
lower_vs_sw_for_test_with(nir_shader *vs, uint32_t instance_base)
{
   struct instance_base_sub sub = {.value = instance_base};

   panvk_nir_lower_vs_sw(vs, TEST_SYSVAL_BASE, TEST_INSTANCE_BASE_OFFS);
   nir_shader_intrinsics_pass(vs, substitute_instance_base,
                              nir_metadata_control_flow, &sub);
   return sub.replaced;
}

/* 只派发一次的绘制：实例基数是 0。 */
void
lower_vs_sw_for_test(nir_shader *vs)
{
   (void)lower_vs_sw_for_test_with(vs, 0);
}

void
inject_global_store(nir_shader *s)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(s);
   nir_builder b = nir_builder_create(impl);

   b.cursor = nir_before_block(nir_start_block(impl));
   nir_store_global(&b, nir_imm_int(&b, 1), nir_imm_int64(&b, 0x1000),
                    .write_mask = 0x1);
}

/* 插一条全局原子。used 为真时结果被另一条写用到，用来核对"结果被用到的原子不包进
 * 条件"。 */
void
inject_global_atomic(nir_shader *s, bool used)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(s);
   nir_builder b = nir_builder_create(impl);

   b.cursor = nir_before_block(nir_start_block(impl));
   nir_def *res = nir_global_atomic(&b, 32, nir_imm_int64(&b, 0x2000),
                                    nir_imm_int(&b, 1),
                                    .atomic_op = nir_atomic_op_iadd);

   if (used) {
      nir_store_global(&b, res, nir_imm_int64(&b, 0x3000), .write_mask = 0x1);
   }
}

/* if 的条件是 load_shader_output_pan & 1：guard_rast_writes_impl 写的形式。 */
bool
if_tests_position_stage(nir_if *nif)
{
   nir_scalar cond = nir_scalar_resolved(nif->condition.ssa, 0);

   /* nir_i2b 在 NIR 里是 ne(x, 0)。 */
   if (nir_scalar_is_alu(cond) && nir_scalar_alu_op(cond) == nir_op_ine) {
      nir_scalar rhs = nir_scalar_chase_alu_src(cond, 1);

      if (nir_scalar_is_const(rhs) && nir_scalar_as_uint(rhs) == 0)
         cond = nir_scalar_chase_alu_src(cond, 0);
   }

   if (!nir_scalar_is_alu(cond) || nir_scalar_alu_op(cond) != nir_op_iand)
      return false;

   bool load_stage = false;
   bool imm_one = false;

   for (unsigned i = 0; i < 2; i++) {
      nir_scalar src = nir_scalar_chase_alu_src(cond, i);

      if (nir_scalar_is_intrinsic(src) &&
          nir_scalar_intrinsic_op(src) == nir_intrinsic_load_shader_output_pan)
         load_stage = true;
      else if (nir_scalar_is_const(src) && nir_scalar_as_uint(src) == 1)
         imm_one = true;
   }

   return load_stage && imm_one;
}

/* 主 GS 的整段越界线程条件：iand(ult(x, 网格.x), ult(y, 网格.y))，网格是从几何参数
 * 缓冲读来的两个 32 位字（panvk_nir_guard_poly_threads）。网格是运行时读的值，不是
 * 编译时常量：直接绘制时 CPU 填，间接绘制与细分接几何着色器时 setup 内核在 GPU 上
 * 填。主 GS 里应用的写套在这层条件里，每次调用恰好执行一遍，两种绘制相同。 */
bool
if_tests_thread_grid(nir_if *nif)
{
   nir_scalar cond = nir_scalar_resolved(nif->condition.ssa, 0);

   if (!nir_scalar_is_alu(cond) || nir_scalar_alu_op(cond) != nir_op_iand)
      return false;

   for (unsigned i = 0; i < 2; i++) {
      nir_scalar src = nir_scalar_chase_alu_src(cond, i);

      if (!nir_scalar_is_alu(src) || nir_scalar_alu_op(src) != nir_op_ult)
         return false;

      /* 网格的两个分量经 mov 取出，要先越过 mov。 */
      nir_scalar grid = nir_scalar_chase_movs(nir_scalar_chase_alu_src(src, 1));
      if (!nir_scalar_is_intrinsic(grid) ||
          nir_scalar_intrinsic_op(grid) != nir_intrinsic_load_global_constant ||
          grid.def->num_components != 2)
         return false;
   }

   return true;
}

/* 这条指令外面是否套着条件满足 guard 的 if。 */
static bool
in_guard_scope(nir_block *block, bool (*guard)(nir_if *))
{
   if (guard == NULL)
      return false;

   for (nir_cf_node *n = block->cf_node.parent; n != NULL; n = n->parent) {
      if (n->type == nir_cf_node_if && guard(nir_cf_node_as_if(n)))
         return true;
   }

   return false;
}

/* 测试侧的分类与 poly 的 strip_app_side_effect 一致：原子按结果有没有被用到
 * 分两类，其余写（存储缓冲写、图像写）算一类。 */
static bool
is_atomic_op(nir_intrinsic_op op)
{
   switch (op) {
   case nir_intrinsic_deref_atomic:
   case nir_intrinsic_deref_atomic_swap:
   case nir_intrinsic_ssbo_atomic:
   case nir_intrinsic_ssbo_atomic_swap:
   case nir_intrinsic_global_atomic:
   case nir_intrinsic_global_atomic_swap:
   case nir_intrinsic_image_atomic:
   case nir_intrinsic_image_atomic_swap:
   case nir_intrinsic_image_deref_atomic:
   case nir_intrinsic_image_deref_atomic_swap:
   case nir_intrinsic_bindless_image_atomic:
   case nir_intrinsic_bindless_image_atomic_swap:
      return true;

   default:
      return false;
   }
}

/* 数 rast 里的内存写，按类分开，并数其中被 guard 套住的条数。 */
void
count_rast_writes(nir_shader *s, bool (*guard)(nir_if *),
                  struct write_stats *st)
{
   memset(st, 0, sizeof(*st));

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (!nir_intrinsic_writes_external_memory(intr))
               continue;

            bool guarded = in_guard_scope(block, guard);

            if (is_atomic_op(intr->intrinsic)) {
               if (list_is_empty(&intr->def.uses)) {
                  st->atomic_unused++;
                  st->atomic_unused_guarded += guarded;
               } else {
                  st->atomic_used++;
                  st->atomic_used_guarded += guarded;
               }
            } else {
               st->store++;
               st->store_guarded += guarded;
            }
         }
      }
   }
}

/* 这条写是不是 poly 自己的：主 GS 写输出索引缓冲用的是 store_global，地址由几何参数
 * 里的指针算出，不是常数。用例里应用的写要么是 SPIR-V 描述符形式（store_deref、
 * image_deref_store、deref_atomic、store_ssbo 等），要么是 inject_global_* 插的常数
 * 地址的 store_global / global_atomic，与 poly 的写分得开。 */
static bool
is_poly_index_store(nir_intrinsic_instr *intr)
{
   return intr->intrinsic == nir_intrinsic_store_global &&
          !nir_src_is_const(intr->src[1]);
}

/* 数一段程序里应用的内存写（不算 poly 自己的输出索引缓冲写），按类分开，并数其中
 * 被 guard 套住的条数。分类同 count_rast_writes。 */
void
count_app_writes(nir_shader *s, bool (*guard)(nir_if *), struct write_stats *st)
{
   memset(st, 0, sizeof(*st));

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (!nir_intrinsic_writes_external_memory(intr) ||
                is_poly_index_store(intr))
               continue;

            bool guarded = in_guard_scope(block, guard);

            if (is_atomic_op(intr->intrinsic)) {
               if (list_is_empty(&intr->def.uses)) {
                  st->atomic_unused++;
                  st->atomic_unused_guarded += guarded;
               } else {
                  st->atomic_used++;
                  st->atomic_used_guarded += guarded;
               }
            } else {
               st->store++;
               st->store_guarded += guarded;
            }
         }
      }
   }
}

/* 一段程序里写外部内存的指令总条数，含 poly 自己的写。rast 里没有流输出时应为 0。 */
unsigned
count_external_writes(nir_shader *s)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_intrinsic_writes_external_memory(
                   nir_instr_as_intrinsic(instr)))
               n++;
         }
      }
   }

   return n;
}

/* 数 rast 里的 store_global，以及不在位置段条件里的条数。 */
void
count_global_stores(nir_shader *s, unsigned *total, unsigned *unguarded)
{
   *total = 0;
   *unguarded = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic ||
                nir_instr_as_intrinsic(instr)->intrinsic !=
                   nir_intrinsic_store_global)
               continue;

            (*total)++;

            bool guarded = false;

            for (nir_cf_node *n = block->cf_node.parent; n != NULL;
                 n = n->parent) {
               if (n->type == nir_cf_node_if &&
                   if_tests_position_stage(nir_cf_node_as_if(n)))
                  guarded = true;
            }

            if (!guarded)
               (*unguarded)++;
         }
      }
   }
}

static uint64_t
collect_store_output_mask(nir_shader *s)
{
   uint64_t mask = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic == nir_intrinsic_store_output) {
               mask |= BITFIELD64_BIT(
                  nir_intrinsic_io_semantics(intr).location);
            }
         }
      }
   }

   return mask;
}

/* rast 输出修正：槽数、base 编号、分量类型，层号与图元号只留 .x。io16 是几何着色器
 * 原来写 16 位的槽，这些槽的分量类型是 16 位（panvk_io16_rast_src_type）。 */
void
check_rast_outputs_io16(nir_shader *s, struct panvk_io16_slots io16)
{
   uint64_t mask = collect_store_output_mask(s);

   CHECK(s->info.outputs_written == mask,
         "rast: outputs_written 0x%" PRIx64 " does not match stores 0x%" PRIx64,
         s->info.outputs_written, mask);

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_output)
               continue;

            nir_io_semantics sem = nir_intrinsic_io_semantics(intr);
            unsigned expected_base =
               util_bitcount64(mask & BITFIELD64_MASK(sem.location));
            bool scalar_int = sem.location == VARYING_SLOT_LAYER ||
                              sem.location == VARYING_SLOT_VIEWPORT ||
                              sem.location == VARYING_SLOT_PRIMITIVE_ID;

            CHECK(sem.num_slots == 1, "rast: location %u has %u slots",
                  sem.location, sem.num_slots);
            CHECK(nir_intrinsic_base(intr) == expected_base,
                  "rast: location %u base %u, want %u", sem.location,
                  nir_intrinsic_base(intr), expected_base);
            const nir_alu_type want_type =
               panvk_io16_rast_src_type(sem.location, io16);

            CHECK(nir_intrinsic_src_type(intr) == want_type &&
                     nir_src_bit_size(intr->src[0]) ==
                        nir_alu_type_get_type_size(want_type),
                  "rast: location %u has the wrong src_type", sem.location);
            CHECK(scalar_int == (want_type == nir_type_uint32),
                  "rast: location %u is typed as a scalar integer slot",
                  sem.location);

            if (scalar_int) {
               CHECK(intr->num_components == 1,
                     "rast: scalar location %u has %u components", sem.location,
                     intr->num_components);
            }
         }
      }
   }
}

void
check_rast_outputs(nir_shader *s)
{
   const struct panvk_io16_slots none = {0, 0};

   check_rast_outputs_io16(s, none);
}

/* 一段程序里某种 intrinsic 的条数。 */
unsigned
count_intrinsics(nir_shader *s, nir_intrinsic_op op)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_instr_as_intrinsic(instr)->intrinsic == op)
               n++;
         }
      }
   }

   return n;
}

void
free_segs(struct panvk_gs_nir *segs)
{
   ralloc_free(segs->count);
   ralloc_free(segs->rast);
   ralloc_free(segs->pre);
}

/* ============== 外壳与域着色器的离线编译用例 ============== */

/* 用例的着色器来自主仓库 mesa/tests/vkgeom 的细分组，.spv 逐字节相同的副本：
 *   tess_tesc.tesc、tess_tesc1/4/32.tesc   输出补丁 1、3、4、32 个控制点
 *   tess_tesc_patch.tesc                   逐顶点输出加一个补丁输出
 *   tess_tri/quad/iso.tese                 三角形、四边形、等值线域
 *   tess_patch.tese                        读补丁输入
 *   tess_iso_xfb.tese                      带流输出（要软件变体）
 * 间隔在 vkgeom 里是同一份 tess_quad.tese 按宏编成三个模块，这里用同一个模块改
 * NIR 里的执行模式，编译器看到的差别相同。编译命令写在各自的 .tesc/.tese 文件头。
 */

/* 与 panvk_preprocess_nir 同序。描述符降低要设备，离线不做；推常量与 I/O 的降低
 * 在 tess_lower_io 里，两步之间是驱动存取细分信息的位置。
 */
nir_shader *
tess_prepare(const uint32_t *spv, unsigned words, mesa_shader_stage stage)
{
   nir_shader *nir = spirv_to_nir_for_test(spv, words, stage);
   if (nir == NULL)
      return NULL;

   nir_lower_io_vars_to_temporaries(nir, nir_shader_get_entrypoint(nir),
                                    nir_var_shader_out);
   nir_lower_system_values(nir);
   pan_preprocess_nir(nir, BOARD_GPU_ID);

   /* 驱动在 panvk_lower_nir 的末尾收集一次，outputs_written 与
    * patch_outputs_written 这时才算出来；描述符降低要设备，离线只做这一步。 */
   nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));

   return nir;
}

/* 与 panvk_lower_nir 的推常量一段、panvk_lower_nir_io 同序。 */
void
tess_lower_io(nir_shader *nir)
{
   nir_lower_explicit_io(nir, nir_var_mem_push_const,
                         nir_address_format_32bit_offset);

   nir_lower_var_copies(nir);
   nir_assign_io_var_locations(nir, nir_var_shader_in);
   nir_assign_io_var_locations(nir, nir_var_shader_out);
   nir_lower_io(nir, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);
}

/* 读 shader 输入的 I/O intrinsic 还有几条。 */
unsigned
count_input_io(nir_shader *s)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            switch (nir_instr_as_intrinsic(instr)->intrinsic) {
            case nir_intrinsic_load_input:
            case nir_intrinsic_load_per_vertex_input:
               n++;
               break;
            default:
               break;
            }
         }
      }
   }

   return n;
}

/* 写 shader 输出（或读 shader 输出）的 I/O intrinsic 还有几条。 */
unsigned
count_output_io(nir_shader *s)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            switch (nir_instr_as_intrinsic(instr)->intrinsic) {
            case nir_intrinsic_store_output:
            case nir_intrinsic_store_per_vertex_output:
            case nir_intrinsic_load_output:
            case nir_intrinsic_load_per_vertex_output:
               n++;
               break;
            default:
               break;
            }
         }
      }
   }

   return n;
}

static bool
substitute_tess_pc_impl(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   const struct tess_pc *pc = data;

   if (intr->intrinsic != nir_intrinsic_load_push_constant ||
       nir_intrinsic_base(intr) != 0 || intr->def.bit_size != 32 ||
       !nir_src_is_const(intr->src[0]))
      return false;

   const unsigned offset = nir_src_as_uint(intr->src[0]);
   const unsigned n = intr->def.num_components;

   if (n > 4 || offset + 4 * n > 32)
      return false;

   b->cursor = nir_before_instr(&intr->instr);

   nir_def *vals[4];
   for (unsigned c = 0; c < n; c++) {
      const unsigned byte = offset + 4 * c;
      const float v =
         byte < 16 ? pc->outer[byte / 4] : pc->inner[(byte - 16) / 4];
      vals[c] = nir_imm_float(b, v);
   }

   nir_def *repl = n == 1 ? vals[0] : nir_vec(b, vals, n);
   nir_def_replace(&intr->def, repl);
   return true;
}

void
substitute_tess_pc(nir_shader *s, const struct tess_pc *pc)
{
   nir_shader_intrinsics_pass(s, substitute_tess_pc_impl,
                              nir_metadata_control_flow, (void *)pc);
}

/* 还有几条取推常量的指令。驱动把它们收进 FAU（lower_load_push_consts）之后才
 * 交给后端；离线用例直接把用到的都代成常数，代不掉的在这里看得出来。
 */
unsigned
count_push_const_loads(nir_shader *s)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_load_push_constant)
               continue;

            n++;
         }
      }
   }

   return n;
}

/* 降完的程序里有没有把某个 float 常量写进全局。细分级别的写在 poly 降完之后就是
 * 这种 store_global。 */
bool
has_constant_global_store_float(nir_shader *s, float want)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_global)
               continue;

            nir_scalar v = nir_scalar_resolved(intr->src[0].ssa, 0);
            if (!nir_scalar_is_const(v))
               continue;

            const float got = nir_scalar_as_float(v);
            if (isnan(want) ? isnan(got) : got == want)
               return true;
         }
      }
   }

   return false;
}

bool
has_constant_global_store_uint(nir_shader *s, uint32_t want)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_global)
               continue;

            nir_scalar v = nir_scalar_resolved(intr->src[0].ssa, 0);
            if (nir_scalar_is_const(v) && nir_scalar_as_uint(v) == want)
               return true;
         }
      }
   }

   return false;
}

/* 外壳着色器降成计算程序之后的收尾：改阶段、降内部指令、替身 sysval、编译。 */
void
finish_tcs_and_compile(nir_shader *nir, const char *where)
{
   /* workgroup_size 要在清 info 之前取，它与 info.tess 在同一个联合体里 */
   const unsigned wg = MAX2(1u, (unsigned)nir->info.tess.tcs_vertices_out);

   panvk_nir_lower_poly_to_compute(nir, wg);
   panvk_nir_lower_poly_intrinsics(nir);

   CHECK(nir->info.stage == MESA_SHADER_COMPUTE,
         "%s: the TCS is not compiled as a compute program", where);
   CHECK(nir->info.workgroup_size[0] == wg && nir->info.workgroup_size[1] == 1 &&
            nir->info.workgroup_size[2] == 1,
         "%s: workgroup size %ux%ux%u, want %ux1x1", where,
         nir->info.workgroup_size[0], nir->info.workgroup_size[1],
         nir->info.workgroup_size[2], wg);

   substitute_sysvals_for_test(nir);
   check_leftover_intrinsics(nir, false, where);
   compile_v10(nir, false, false, where);
}

/* 程序里有几条写某个输出的 I/O 指令。点模式的硬件变体写的点大小是一条这样的写。 */
unsigned
count_output_stores(nir_shader *s, gl_varying_slot location)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_output &&
                intr->intrinsic != nir_intrinsic_store_per_vertex_output)
               continue;

            if (nir_intrinsic_io_semantics(intr).location == location)
               n++;
         }
      }
   }

   return n;
}

bool
has_output_store(nir_shader *s, gl_varying_slot location)
{
   return count_output_stores(s, location) > 0;
}

/* 写输出的指令里有没有某个分量是常数 want（域着色器降完之后输出仍是 I/O 指令，
 * 补丁控制点数、补丁号这些运行时的值折叠之后就成了常量）。
 */
bool
has_constant_output_component(nir_shader *s, float want)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_output &&
                intr->intrinsic != nir_intrinsic_store_per_vertex_output)
               continue;

            for (unsigned c = 0; c < intr->src[0].ssa->num_components; c++) {
               nir_scalar v = nir_scalar_resolved(intr->src[0].ssa, c);
               if (nir_scalar_is_const(v) && nir_scalar_as_float(v) == want)
                  return true;
            }
         }
      }
   }

   return false;
}

/* 把参数缓冲里某个字段的取值换成常数。驱动的绘制路径在绘制时填这些字段，离线用例
 * 给固定值；代完之后地址算术与取值都能折叠成常数，可以直接核对落在哪个字节。
 */
struct param_imm {
   uint64_t addr;
   uint64_t value;
   unsigned bit_size;
   unsigned replaced;
};

static bool
substitute_param_imm_impl(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   struct param_imm *sub = data;

   if (intr->intrinsic != nir_intrinsic_load_global_constant &&
       intr->intrinsic != nir_intrinsic_load_global)
      return false;

   const nir_const_value *addr = nir_src_as_const_value(intr->src[0]);
   if (addr == NULL || addr->u64 != sub->addr)
      return false;

   b->cursor = nir_before_instr(&intr->instr);

   if (sub->bit_size == 64 && intr->def.bit_size == 32 &&
       intr->def.num_components == 2) {
      /* 64 位的字段在有的路径上被拆成两个 32 位分量（低字在前） */
      nir_def_replace(&intr->def,
                      nir_vec2(b, nir_imm_int(b, (int32_t)sub->value),
                               nir_imm_int(b, (int32_t)(sub->value >> 32))));
      sub->replaced++;
      return true;
   }

   if (intr->def.bit_size != sub->bit_size || intr->def.num_components != 1)
      return false;

   nir_def *imm = sub->bit_size == 64 ? nir_imm_int64(b, (int64_t)sub->value)
                                      : nir_imm_int(b, (int32_t)sub->value);
   nir_def_replace(&intr->def, imm);
   sub->replaced++;
   return true;
}

/* 代一个字段；返回代掉的条数（同一个字段被读两次时是 2）。 */
unsigned
substitute_param_imm(nir_shader *s, uint64_t addr, uint64_t value,
                     unsigned bit_size)
{
   struct param_imm sub = {
      .addr = addr,
      .value = value,
      .bit_size = bit_size,
   };

   nir_shader_intrinsics_pass(s, substitute_param_imm_impl,
                              nir_metadata_control_flow, &sub);
   return sub.replaced;
}

/* 把一条取线程号、工作组号或顶点号的系统值换成常数：poly 降出来的控制点访问用它们
 * 算行号，代成常数之后才能核对地址。
 */
struct sysval_imm {
   nir_intrinsic_op op;
   uint32_t value[3];
   unsigned replaced;
};

static bool
substitute_sysval_imm_impl(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   struct sysval_imm *sub = data;

   if (intr->intrinsic != sub->op)
      return false;

   b->cursor = nir_before_instr(&intr->instr);

   nir_def *vals[3];
   const unsigned n = intr->def.num_components;
   assert(n <= 3);
   for (unsigned i = 0; i < n; i++)
      vals[i] = nir_imm_int(b, (int32_t)sub->value[i]);

   nir_def_replace(&intr->def, n == 1 ? vals[0] : nir_vec(b, vals, n));
   sub->replaced++;
   return true;
}

unsigned
substitute_sysval_imm(nir_shader *s, nir_intrinsic_op op, uint32_t x,
                      uint32_t y, uint32_t z)
{
   struct sysval_imm sub = {
      .op = op,
      .value = {x, y, z},
   };

   nir_shader_intrinsics_pass(s, substitute_sysval_imm_impl,
                              nir_metadata_control_flow, &sub);
   return sub.replaced;
}

/* poly 给"补丁常量与细分级别"的写传 undef 当顶点号：那几个分支按 location 丢掉，
 * 用不到顶点号。常数折叠要求每条源都是 load_const，undef 会让整条地址算术留在寄存
 * 器里折不动，地址就核不了。这里把 undef 代成 0：它只出现在被丢掉的分支里，代 0
 * 不改变取到的地址。
 */
void
substitute_undef_with_zero(nir_shader *s)
{
   nir_foreach_function_impl(impl, s) {
      nir_builder b = nir_builder_create(impl);

      nir_foreach_block(block, impl) {
         nir_foreach_instr_safe(instr, block) {
            if (instr->type != nir_instr_type_undef)
               continue;

            nir_def *def = &nir_instr_as_undef(instr)->def;
            b.cursor = nir_before_instr(instr);
            nir_def_replace(def,
                            nir_imm_zero(&b, def->num_components, def->bit_size));
         }
      }
   }
}

/* 把常数算术折到不动点。一趟折叠会生成新的常量加法与选择（代进去的地址与取值
 * 先变成 load_const，再被折成一层 iadd、bcsel），要再折一趟才落到立即数上。
 */
void
fold_constants_to_fixpoint(nir_shader *s)
{
   for (unsigned i = 0; i < 8; i++) {
      if (!nir_opt_constant_folding(s))
         break;
   }
}

/* 程序里还剩几条某条内部指令（屏障这类 poly 会去掉的用它）。 */
unsigned
count_intrinsic(nir_shader *s, nir_intrinsic_op op)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            if (nir_instr_as_intrinsic(instr)->intrinsic == op)
               n++;
         }
      }
   }

   return n;
}

/* 程序里有几条工作组范围的屏障：执行范围与内存范围都是工作组，内存模式含按地址
 * 访问的全局内存（外壳输出缓冲按地址读写，向量化那一趟按这个模式在屏障处断开）。 */
unsigned
count_workgroup_barriers(nir_shader *s)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_barrier)
               continue;

            if (nir_intrinsic_execution_scope(intr) == SCOPE_WORKGROUP &&
                nir_intrinsic_memory_scope(intr) == SCOPE_WORKGROUP &&
                (nir_intrinsic_memory_modes(intr) & nir_var_mem_global))
               n++;
         }
      }
   }

   return n;
}

/* 编出的 v10 程序里有几条 BARRIER 指令。Valhall 的指令是 64 位一条，主操作码在
 * 第 48～56 位，BARRIER 是 0x45（src/panfrost/compiler/bifrost/valhall/ISA.xml）。 */
unsigned
count_v10_barrier_instrs(const struct util_dynarray *binary)
{
   const unsigned words = util_dynarray_num_elements(binary, uint64_t);
   const uint64_t *code = binary->data;
   unsigned n = 0;

   for (unsigned i = 0; i < words; i++) {
      if (((code[i] >> 48) & 0x1ff) == 0x45)
         n++;
   }

   return n;
}

void
collect_global_addrs(nir_shader *s, struct global_addrs *out)
{
   memset(out, 0, sizeof(*out));

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            const bool is_store = intr->intrinsic == nir_intrinsic_store_global;
            const bool is_load =
               intr->intrinsic == nir_intrinsic_load_global ||
               intr->intrinsic == nir_intrinsic_load_global_constant;

            if (!is_load && !is_store)
               continue;

            const nir_src *addr = &intr->src[is_store ? 1 : 0];
            const nir_const_value *v = nir_src_as_const_value(*addr);
            if (v == NULL || addr->ssa->bit_size != 64)
               continue;

            if (is_load && out->nr_loads < ARRAY_SIZE(out->load))
               out->load[out->nr_loads++] = v->u64;
            else if (is_store && out->nr_stores < ARRAY_SIZE(out->store))
               out->store[out->nr_stores++] = v->u64;
         }
      }
   }
}

static bool
addrs_has(const uint64_t *addr, unsigned n, uint64_t want)
{
   for (unsigned i = 0; i < n; i++) {
      if (addr[i] == want)
         return true;
   }

   return false;
}

bool
addrs_has_load(const struct global_addrs *a, uint64_t want)
{
   return addrs_has(a->load, a->nr_loads, want);
}

bool
addrs_has_store(const struct global_addrs *a, uint64_t want)
{
   return addrs_has(a->store, a->nr_stores, want);
}

/* 两次收集的全局读写地址是否逐项相同。不同时把第一处不同的项写进 what 与
 * got/want：调用点据此写出是哪一类访问、两边各是什么地址。 */
bool
same_global_addrs(const struct global_addrs *a, const struct global_addrs *b,
                  const char **what, uint64_t *got, uint64_t *want)
{
   if (a->nr_stores != b->nr_stores) {
      *what = "store count";
      *got = a->nr_stores;
      *want = b->nr_stores;
      return false;
   }

   if (a->nr_loads != b->nr_loads) {
      *what = "load count";
      *got = a->nr_loads;
      *want = b->nr_loads;
      return false;
   }

   for (unsigned i = 0; i < a->nr_stores; i++) {
      if (a->store[i] != b->store[i]) {
         *what = "store address";
         *got = a->store[i];
         *want = b->store[i];
         return false;
      }
   }

   for (unsigned i = 0; i < a->nr_loads; i++) {
      if (a->load[i] != b->load[i]) {
         *what = "load address";
         *got = a->load[i];
         *want = b->load[i];
         return false;
      }
   }

   return true;
}

/* 控制点缓冲里一个访问的地址。布局见 src/poly/geometry.h 的布局注释：每补丁以
 * 4 个外层加 2 个内层细分级别的字开头，接着是补丁常量，再接着按输出写得最靠后的
 * 那个位图排逐顶点输出，每个输出 4 个字；补丁之间按整段跨过去。
 */
uint64_t
tcs_out_test_addr(unsigned patch, unsigned vtx, gl_varying_slot location,
                  unsigned nr_patch_out, unsigned patch_size, uint64_t mask)
{
   const uint32_t offs_el =
      poly_tcs_out_offs_el(vtx, location, nr_patch_out, mask);
   const uint32_t stride_el =
      poly_tcs_out_stride_el(nr_patch_out, patch_size, mask);

   return TCS_OUT_TEST_ADDR + ((uint64_t)patch * stride_el + offs_el) * 4;
}

/* 地址为 addr 的全局写里，第 channel 个分量是不是常数 want。 */
bool
global_store_channel_is(nir_shader *s, uint64_t addr, unsigned channel,
                        float want)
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
            if (v == NULL || v->u64 != addr ||
                channel >= intr->src[0].ssa->num_components)
               continue;

            nir_scalar s = nir_scalar_resolved(intr->src[0].ssa, channel);
            if (nir_scalar_is_const(s) && nir_scalar_as_float(s) == want)
               return true;
         }
      }
   }

   return false;
}

int
main(void)
{
   /* SPIR-V 的降低要用 glsl 类型表，进程里用之前先引用一次（驱动在建设备时做） */
   glsl_type_singleton_init_or_ref();

   test_software_vs();
   fflush(stdout);
   test_sw_vs_position_board();
   fflush(stdout);
   test_sw_vs_instance_attribs();
   fflush(stdout);
   test_geometry_shader();
   fflush(stdout);
   test_gs_expand_off();
   test_gs_expand_strip();
   test_gs_expand_lines();
   test_gs_expand_points();
   test_rast_corner_first();
   test_gs_expand_xfb();

   test_stat_query_address();
   fflush(stdout);
   test_fs_stats();
   fflush(stdout);
   test_empty_compute_shader();
   fflush(stdout);
   test_poly_dynamic_values();
   fflush(stdout);
   test_ro_to_rw();
   fflush(stdout);
   test_tess_info_merge();
   fflush(stdout);
   test_tess_merge_nir_info();
   fflush(stdout);
   test_tess_variants_needed();
   fflush(stdout);
   test_tess_control_shader();
   fflush(stdout);
   test_tess_levels();
   fflush(stdout);
   test_tess_patch_vertices_dynamic();
   fflush(stdout);
   test_tess_eval_shader();
   fflush(stdout);
   test_tes_primid_sw();
   fflush(stdout);
   test_tes_primid_hw();
   fflush(stdout);
   test_gs_primid();
   fflush(stdout);
   test_tess_clip_cull_distance();
   fflush(stdout);
   test_tes_domain_spacings();
   fflush(stdout);
   test_tes_point_mode_no_outputs();
   fflush(stdout);
   test_tess_control_neighbors();

   test_tess_control_barrier();
   fflush(stdout);
   test_wg_z_ignored_sw_vs();
   fflush(stdout);
   test_sw_vs_instance_chunks();
   fflush(stdout);
   test_wg_z_ignored_tcs();
   fflush(stdout);
   test_wg_z_ignored_gs();
   fflush(stdout);
   test_wg_fold_restores_instances();
   fflush(stdout);
   test_tess_control_patch_constants();
   fflush(stdout);
   test_tess_eval_patch_constants();
   fflush(stdout);
   test_tes_execution_modes();
   fflush(stdout);
   test_tess_serialize();
   fflush(stdout);
   test_io16();
   test_gs_rast_point_size();
   fflush(stdout);
   test_view_index_non_multiview();
   fflush(stdout);

   glsl_type_singleton_decref();

   printf("RESULT %s (%d failure(s))\n", failures ? "fail" : "pass", failures);
   return failures ? 1 : 0;
}
