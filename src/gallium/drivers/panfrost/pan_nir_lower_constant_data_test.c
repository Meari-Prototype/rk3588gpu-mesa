/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 着色器常量数据（pan_nir_lower_constant_data.c）的 PC 单测。
 *
 * 着色器的形状照 tgsi_to_nir 对相对下标读立即数的落法：一个 vec4 临时数组，函数
 * 开头逐格写常量，之后按动态下标读（D3D 的 icb[r0.w + n]）。各步按驱动的次序走：
 * 建状态时挪表、pan_preprocess_nir、改读、pan_postprocess_nir、系统值、资源编号、
 * 编译 v10、放常量数据。
 *
 * 用例：
 *   1. 60 个 vec4 的表、三条动态下标读、没有系统值：编出的程序不用线程栈，读落在
 *      PAN_UBO_CONSTANT_DATA 上，常量数据按 16 字节对齐接在程序后面、内容与表相同；
 *   2. 同一张表、另读一个系统值：常量数据的 UBO 与应用的 UBO 一样后移一位；
 *   3. 对照：不挪表时同一个程序要用线程栈（这一条不成立时用例 1 测不出问题）；
 *   4. 只用常量下标读：常量折叠把读折回立即数，不留常量数据，也不加 UBO；
 *   5. 8 个 vec4 的小表按动态下标读：小于门限不挪，仍不用线程栈。
 * 文档：D3D-GAL-PANF
 */

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "compiler/nir/nir_builder.h"
#include "pan_compiler.h"
#include "pan_context.h"
#include "pan_nir.h"

/* 开发板的设备：Mali-G610，Valhall v10。 */
#define TEST_ARCH   10
#define TEST_GPU_ID 0xa8670000u

/* 投屏宿主的像素着色器里立即数常量表的大小（60 个 vec4）。 */
#define BIG_TABLE   60
#define SMALL_TABLE 8

static int failures;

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

struct case_desc {
   const char *name;
   unsigned entries;
   bool dynamic;
   bool sysval;
   bool move;
};

static uint32_t
table_word(unsigned entry, unsigned comp)
{
   return 0x3f800000u + entry * 4u + comp;
}

/* 表格写在函数开头；三条读的下标为 base + 1、base + 7、base + entries - 1，
 * dynamic 时 base 取缓冲 1 的第一个字（sysval 时再加工作组数的 x），否则为 0。
 * 三条读的和写进缓冲 0 的开头。 */
static nir_shader *
build_shader(const nir_shader_compiler_options *options,
             const struct case_desc *c)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, options,
                                                  "%s", c->name);
   nir_variable *table = nir_variable_create(
      b.shader, nir_var_shader_temp,
      glsl_array_type(glsl_vec4_type(), c->entries, 0), "imm_array");

   for (unsigned i = 0; i < c->entries; i++) {
      nir_store_deref(&b,
                      nir_build_deref_array_imm(
                         &b, nir_build_deref_var(&b, table), i),
                      nir_imm_ivec4(&b, table_word(i, 0), table_word(i, 1),
                                    table_word(i, 2), table_word(i, 3)),
                      0xf);
   }

   nir_def *base = nir_imm_int(&b, 0);
   if (c->dynamic) {
      base = nir_load_ssbo(&b, 1, 32, nir_imm_int(&b, 1), nir_imm_int(&b, 0),
                           .align_mul = 4);
   }
   if (c->sysval)
      base = nir_iadd(&b, base, nir_channel(&b, nir_load_num_workgroups(&b), 0));

   const unsigned offs[] = {1, 7, c->entries - 1};
   nir_def *sum = nir_imm_ivec4(&b, 0, 0, 0, 0);
   for (unsigned i = 0; i < ARRAY_SIZE(offs); i++) {
      nir_def *idx = nir_iadd_imm(&b, base, offs[i]);
      nir_def *val = nir_load_deref(
         &b, nir_build_deref_array(&b, nir_build_deref_var(&b, table), idx));
      sum = nir_iadd(&b, sum, val);
   }
   nir_store_ssbo(&b, sum, nir_imm_int(&b, 0), nir_imm_int(&b, 0),
                  .write_mask = 0xf, .align_mul = 16);

   b.shader->info.num_ssbos = 2;
   b.shader->info.num_ubos = 1;
   b.shader->info.first_ubo_is_default_ubo = true;
   return b.shader;
}

static unsigned
count_intrinsic(nir_shader *s, nir_intrinsic_op op)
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

/* 下标为常量 ubo 的 load_ubo 条数 */
static unsigned
count_ubo_loads(nir_shader *s, unsigned ubo)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic == nir_intrinsic_load_ubo &&
                nir_src_is_const(intr->src[0]) &&
                nir_src_as_uint(intr->src[0]) == ubo)
               n++;
         }
      }
   }
   return n;
}

struct case_result {
   unsigned tls_size;
   unsigned ubo_count;
   unsigned const_ubo_loads;
   unsigned constant_data_offset;
   unsigned constant_data_size;
   unsigned code_size;
   bool data_matches;
};

static void
run_case(const nir_shader_compiler_options *options, const struct case_desc *c,
         struct case_result *r)
{
   nir_shader *s = build_shader(options, c);
   struct panfrost_sysvals sysvals;
   struct pan_compile_inputs inputs = {
      .gpu_id = TEST_GPU_ID,
      .gpu_variant = 0,
      .pushable_ubos = BITFIELD_BIT(0),
   };

   memset(r, 0, sizeof(*r));
   memset(&sysvals, 0, sizeof(sysvals));

   if (c->move)
      panfrost_nir_move_large_constants(s);
   pan_preprocess_nir(s, TEST_GPU_ID);
   panfrost_nir_lower_load_constant(s);
   CHECK(count_intrinsic(s, nir_intrinsic_load_constant) == 0,
         "%s: load_constant left after the lowering", c->name);
   pan_postprocess_nir(s, TEST_GPU_ID);

   panfrost_nir_lower_sysvals(s, TEST_ARCH, &sysvals);
   if (sysvals.sysval_count)
      inputs.pushable_ubos |= BITFIELD_BIT(PAN_UBO_SYSVALS);
   /* 系统值降低把后移的 UBO 编号写成 iadd(编号, 1)，折叠后才是常量；编译器
    * 里同样会折叠。 */
   nir_opt_constant_folding(s);
   nir_validate_shader(s, c->name);

   const bool has_sysvals = sysvals.sysval_count != 0;
   r->const_ubo_loads =
      count_ubo_loads(s, PAN_UBO_CONSTANT_DATA + (has_sysvals ? 1 : 0));

   panfrost_nir_lower_res_indices(s, &inputs);

   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;
   memset(&info, 0, sizeof(info));
   pan_shader_compile(s, &inputs, &binary, &info);
   CHECK(binary.size > 0, "%s: empty panfrost binary", c->name);
   r->code_size = binary.size;

   struct panfrost_constant_data placed;
   panfrost_place_constant_data(s, has_sysvals, &info, &binary, &placed);

   r->tls_size = info.tls_size;
   r->ubo_count = info.ubo_count;
   r->constant_data_offset = placed.offset;
   r->constant_data_size = placed.size;

   if (placed.size == c->entries * 16 &&
       binary.size == placed.offset + placed.size) {
      const uint32_t *words =
         (const uint32_t *)((const uint8_t *)binary.data + placed.offset);
      r->data_matches = true;
      for (unsigned i = 0; i < c->entries; i++) {
         for (unsigned comp = 0; comp < 4; comp++)
            r->data_matches &= words[i * 4 + comp] == table_word(i, comp);
      }
   }

   util_dynarray_fini(&binary);
   ralloc_free(s);
}

static void
check_moved(const struct case_desc *c, const struct case_result *r)
{
   const unsigned ubo = PAN_UBO_CONSTANT_DATA + (c->sysval ? 1 : 0);

   CHECK(r->tls_size == 0, "%s: program uses %u bytes of thread storage",
         c->name, r->tls_size);
   CHECK(r->const_ubo_loads > 0, "%s: no load_ubo on UBO %u", c->name, ubo);
   CHECK(r->ubo_count == ubo + 1, "%s: ubo_count %u, want %u", c->name,
         r->ubo_count, ubo + 1);
   CHECK(r->constant_data_size == c->entries * 16,
         "%s: constant data %u bytes, want %u", c->name, r->constant_data_size,
         c->entries * 16);
   CHECK(r->constant_data_offset % 16 == 0 &&
            r->constant_data_offset >= r->code_size,
         "%s: constant data at %u, code is %u bytes", c->name,
         r->constant_data_offset, r->code_size);
   CHECK(r->data_matches, "%s: constant data differs from the table", c->name);
}

int
main(void)
{
   glsl_type_singleton_init_or_ref();

   const nir_shader_compiler_options *options =
      pan_get_nir_shader_compiler_options(TEST_ARCH);

   CHECK(options != NULL, "panfrost returned no compiler options");
   if (!options)
      return 1;

   struct case_result r;

   const struct case_desc big = {"big table, dynamic", BIG_TABLE, true, false,
                                 true};
   run_case(options, &big, &r);
   check_moved(&big, &r);

   const struct case_desc big_sysval = {"big table, dynamic, sysval",
                                        BIG_TABLE, true, true, true};
   run_case(options, &big_sysval, &r);
   check_moved(&big_sysval, &r);

   const struct case_desc control = {"big table, not moved", BIG_TABLE, true,
                                     false, false};
   run_case(options, &control, &r);
   CHECK(r.tls_size > 0,
         "%s: no thread storage without the move, the cases above prove "
         "nothing",
         control.name);
   CHECK(r.constant_data_size == 0, "%s: %u bytes of constant data",
         control.name, r.constant_data_size);

   const struct case_desc direct = {"big table, constant index", BIG_TABLE,
                                    false, false, true};
   run_case(options, &direct, &r);
   CHECK(r.constant_data_size == 0 && r.const_ubo_loads == 0,
         "%s: %u bytes of constant data, %u UBO loads", direct.name,
         r.constant_data_size, r.const_ubo_loads);
   CHECK(r.ubo_count <= PAN_UBO_CONSTANT_DATA, "%s: ubo_count %u",
         direct.name, r.ubo_count);
   CHECK(r.tls_size == 0, "%s: program uses %u bytes of thread storage",
         direct.name, r.tls_size);

   const struct case_desc small = {"small table, dynamic", SMALL_TABLE, true,
                                   false, true};
   run_case(options, &small, &r);
   CHECK(r.constant_data_size == 0 && r.const_ubo_loads == 0,
         "%s: %u bytes of constant data, %u UBO loads", small.name,
         r.constant_data_size, r.const_ubo_loads);
   CHECK(r.tls_size == 0, "%s: program uses %u bytes of thread storage",
         small.name, r.tls_size);

   glsl_type_singleton_decref();

   if (failures) {
      printf("pan_nir_lower_constant_data: %d failure(s)\n", failures);
      return 1;
   }
   printf("pan_nir_lower_constant_data: all cases passed\n");
   return 0;
}
