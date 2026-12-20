/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 工作组内存降低（panvk_nir_lower_shared.c）的主机单测。
 *
 * 用 nir_builder 建计算着色器，共享变量按两种布局：
 *   - 显式布局：变量是接口类型，块内是一个 std430 的 uint 数组；两个块带或不带
 *     aliased_shared_memory 两种排法；
 *   - 普通布局：两个 uint 数组。
 * 每个用例核对：
 *   1. 调用一次之后的 info.shared_size（第一份着色器只降到显式类型，留着变量读
 *      driver_location；整份降低之后变量已被删掉，位置查不到）；
 *   2. 两个变量的 driver_location；
 *   3. 再调用一次之后 info.shared_size 不变，且共享变量已删光。
 *
 * 期望值按排布规则算出：两个别名块取较大者 128（从头排起，都落在 0）；
 * 两个非别名块 64 之后接 128 得 192（位置 0 与 64）；普通布局 uint[16] 与 uint[32]
 * 同为 192；已有 16 字节时别名区从 16 起，得 144。第二次调用若没删掉变量，两种
 * 布局都会把 shared_size 再加一遍（得到 256、384、384、272），后面一条核对因此
 * 有守卫力。
 */
// 文档：VK-CMD-SPV

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "compiler/glsl_types.h"
#include "compiler/nir/nir.h"
#include "panfrost/compiler/pan_compiler.h"
#include "panvk_nir_lower_shared.h"

/* mesa 的 nir_builder.h 有一处缩进告警，与本测无关；这里只关掉这一条 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 块类型：std430 的接口，内含一个显式步长 4 的 uint 数组。数组的字节数是
 * 4 × 个数，接口的字节数与对齐沿用它。 */
static const glsl_type *
make_uint_block(const char *name, unsigned elems)
{
   glsl_struct_field field = {
      .type = glsl_array_type(glsl_uint_type(), elems, 4),
      .name = "data",
      .location = -1,
      .component = -1,
      .offset = 0,
      .xfb_buffer = -1,
      .xfb_stride = -1,
   };

   return glsl_interface_type(&field, 1, GLSL_INTERFACE_PACKING_STD430,
                              false, name);
}

/* 加一个共享变量。写一份第 0 项，让变量在降低之前确有引用；降低删掉解引用指令
 * 之后它才成为无引用的变量，由删变量一步收走。 */
static nir_variable *
add_shared_var(nir_builder *b, const glsl_type *type, const char *name,
               bool aliased, bool write)
{
   nir_variable *var =
      nir_variable_create(b->shader, nir_var_mem_shared, type, name);
   var->data.aliased_shared_memory = aliased;

   if (write) {
      nir_deref_instr *deref = nir_build_deref_var(b, var);

      if (glsl_type_is_interface(type))
         deref = nir_build_deref_struct(b, deref, 0);

      deref = nir_build_deref_array(b, deref, nir_imm_int(b, 0));
      nir_store_deref(b, deref, nir_imm_int(b, 0x12345678), 1);
   }

   return var;
}

static void
init_compute_shader(nir_builder *b)
{
   /* 用驱动的真实编译器选项：显式 IO 的降低会读 options 里的字段（例如
    * max_offset_shift），选项为 NULL 时取不到。 */
   *b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE,
                                       pan_get_nir_shader_compiler_options(PAN_ARCH),
                                       "shared_layout_test");

   b->shader->info.workgroup_size[0] = 4;
   b->shader->info.workgroup_size[1] = 1;
   b->shader->info.workgroup_size[2] = 1;
}

/* 显式布局、两个块：第一个块有写入，第二个块不引用。aliased 决定两个块的
 * aliased_shared_memory 位，initial_size 是降低前的 shared_size。 */
static nir_shader *
build_explicit_shader(unsigned elems_a, unsigned elems_b, bool aliased,
                      unsigned initial_size)
{
   nir_builder b;

   init_compute_shader(&b);

   b.shader->info.shared_memory_explicit_layout = true;
   b.shader->info.shared_size = initial_size;

   add_shared_var(&b, make_uint_block("BlockA", elems_a), "block_a",
                  aliased, true);
   add_shared_var(&b, make_uint_block("BlockB", elems_b), "block_b",
                  aliased, false);

   return b.shader;
}

/* 普通布局、两个 uint 数组。 */
static nir_shader *
build_plain_shader(void)
{
   nir_builder b;

   init_compute_shader(&b);

   add_shared_var(&b, glsl_array_type(glsl_uint_type(), 16, 0), "block_a",
                  false, true);
   add_shared_var(&b, glsl_array_type(glsl_uint_type(), 32, 0), "block_b",
                  false, false);

   return b.shader;
}

static unsigned
collect_shared_vars(nir_shader *shader, nir_variable **vars, unsigned max)
{
   unsigned count = 0;

   nir_foreach_variable_with_modes(var, shader, nir_var_mem_shared) {
      if (count < max)
         vars[count] = var;
      count++;
   }

   return count;
}

/* 一个用例：先在一份克隆上只降类型读位置，再在原份上整份降低两次读大小。 */
static void
run_case(const char *label, nir_shader *shader, unsigned want_size_once,
         unsigned want_size_twice, const unsigned *want_locs, unsigned want_vars)
{
   nir_variable *vars[4];

   /* 位置：只运行到显式类型与显式 IO 两步，变量留着 */
   nir_shader *type_shader =
      nir_shader_clone(ralloc_parent(shader), shader);
   unsigned count = collect_shared_vars(type_shader, vars, 4);

   CHECK(count == want_vars, "%s: %u shared variables before lowering, want %u",
         label, count, want_vars);

   nir_lower_vars_to_explicit_types(type_shader, nir_var_mem_shared,
                                    panvk_shared_type_info);
   nir_validate_shader(type_shader, "after lowering shared types");

   CHECK(type_shader->info.shared_size == want_size_once,
         "%s: shared_size after one lowering is %u, want %u", label,
         type_shader->info.shared_size, want_size_once);

   for (unsigned i = 0; i < count && i < want_vars; i++) {
      CHECK(vars[i]->data.driver_location == want_locs[i],
            "%s: variable %u is at %u, want %u", label, i,
            vars[i]->data.driver_location, want_locs[i]);
   }

   ralloc_free(type_shader);

   /* 大小：整份降低一次，变量应已删光；再一次，大小不变 */
   (void)panvk_lower_shared_memory(shader);
   nir_validate_shader(shader, "after panvk_lower_shared_memory");

   CHECK(shader->info.shared_size == want_size_once,
         "%s: shared_size is %u, want %u", label, shader->info.shared_size,
         want_size_once);

   count = collect_shared_vars(shader, vars, 4);
   CHECK(count == 0, "%s: %u shared variables are left, want 0", label, count);

   (void)panvk_lower_shared_memory(shader);
   nir_validate_shader(shader, "after the second panvk_lower_shared_memory");

   CHECK(shader->info.shared_size == want_size_twice,
         "%s: shared_size after the second lowering is %u, want %u", label,
         shader->info.shared_size, want_size_twice);

   ralloc_free(shader);
}

int
main(void)
{
   glsl_type_singleton_init_or_ref();

   /* 显式布局、两个别名块：64 与 128 字节，都从 0 排起，取较大者。 */
   run_case("explicit aliased", build_explicit_shader(16, 32, true, 0),
            128, 128, (const unsigned[]){0, 0}, 2);

   /* 显式布局、两个非别名块：64 之后接 128。 */
   run_case("explicit distinct", build_explicit_shader(16, 32, false, 0),
            192, 192, (const unsigned[]){0, 64}, 2);

   /* 普通布局：uint[16] 与 uint[32]。 */
   run_case("plain", build_plain_shader(), 192, 192,
            (const unsigned[]){0, 64}, 2);

   /* 显式布局、别名块，前面已有 16 字节：别名区从 16 排起。 */
   run_case("explicit aliased after 16 bytes",
            build_explicit_shader(16, 32, true, 16),
            144, 144, (const unsigned[]){16, 16}, 2);

   glsl_type_singleton_decref();

   if (failures) {
      printf("panvk_shared_layout_test: %d checks failed\n", failures);
      return 1;
   }

   printf("panvk_shared_layout: all checks passed\n");
   return 0;
}
