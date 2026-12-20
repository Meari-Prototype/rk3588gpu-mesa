/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 非对齐派发降低（panvk_nir_lower_unaligned_dispatch.c）的主机单测。
 *
 * 建一份工作组大小 16 的计算着色器，主体是一条写共享内存的指令（有副作用，不被
 * 优化删掉），运行这一步降低，核对：
 *   1. 入口的第一个控制流结点是一条 if，条件是
 *      uge(硬件全局调用号.x + 基工作组号.x × 工作组大小.x, load_push_constant)，
 *      推常量的 base 与偏移是调用方给的 sysval 基址与成员偏移（panfrost 的编译器
 *      选项 has_cs_global_id 为真，硬件的全局调用号从这一片派发的 0 号工作组算起，
 *      算式与驱动预处理对 gl_GlobalInvocationID 的降低相同）；
 *   2. if 的 then 分支以 return 结束，else 分支为空；
 *   3. 主体那条写指令仍在 if 之后；
 *   4. 再做 nir_lower_returns 之后程序通过校验，不留 return，硬件的全局调用号与
 *      基工作组号各读一次。
 * 另按比较的算式核对开发板第一次构建的取值：底层结构的每份几何 1 个图元，叶
 * 结点着色器派 1 个工作组 16 个调用者，只有 0 号调用者不返回；100 个图元派 7 组
 * 112 个调用者，返回的是 100～111 号共 12 个；对齐的派发写 UINT32_MAX，没有调用者
 * 返回。
 * 只编 PAN_ARCH=10 一份，只在 x64 host 运行。不建设备。
 */
// 文档：VK-CMD-COMP

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "compiler/glsl_types.h"
#include "panfrost/compiler/pan_compiler.h"

/* mesa 的 nir_builder.h 有一处缩进告警，与本测无关；这里只关掉这一条 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop

bool panvk_nir_lower_unaligned_dispatch(nir_shader *shader,
                                        uint32_t sysval_base,
                                        uint32_t limit_offset);

/* 单测用的 sysval 基址与成员偏移：取值任意，只核对降低原样用它们。 */
#define TEST_SYSVAL_BASE  256u
#define TEST_LIMIT_OFFSET 84u
#define TEST_LOCAL_SIZE   16u

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                          \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                          \
         printf(__VA_ARGS__);                                                 \
         printf("\n");                                                        \
         failures++;                                                          \
      }                                                                       \
   } while (0)

static nir_shader *
build_shader(void)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(PAN_ARCH),
      "unaligned_dispatch_test");

   b.shader->info.workgroup_size[0] = TEST_LOCAL_SIZE;
   b.shader->info.workgroup_size[1] = 1;
   b.shader->info.workgroup_size[2] = 1;
   b.shader->info.shared_size = 4;

   /* 主体：往共享内存的偏移 0 写一个字。 */
   nir_store_shared(&b, nir_imm_int(&b, 0x1234), nir_imm_int(&b, 0),
                    .write_mask = 1, .align_mul = 4);

   return b.shader;
}

static unsigned
count_intrinsics(nir_shader *shader, nir_intrinsic_op op)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_instr_as_intrinsic(instr)->intrinsic == op)
               count++;
         }
      }
   }
   return count;
}

static unsigned
count_returns(nir_shader *shader)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_jump &&
                nir_instr_as_jump(instr)->type == nir_jump_return)
               count++;
         }
      }
   }
   return count;
}

static void
test_structure(void)
{
   nir_shader *shader = build_shader();
   nir_function_impl *impl = nir_shader_get_entrypoint(shader);

   CHECK(panvk_nir_lower_unaligned_dispatch(shader, TEST_SYSVAL_BASE,
                                            TEST_LIMIT_OFFSET),
         "the pass reports progress");
   nir_validate_shader(shader, "after panvk_nir_lower_unaligned_dispatch");

   /* 入口：一个块，随后是那条 if。 */
   nir_cf_node *first = exec_node_data(
      nir_cf_node, exec_list_get_head(&impl->body), node);
   nir_cf_node *second = nir_cf_node_next(first);

   CHECK(first->type == nir_cf_node_block, "the entry starts with a block");
   CHECK(second != NULL && second->type == nir_cf_node_if,
         "the first control flow node after the entry block is an if");
   if (second == NULL || second->type != nir_cf_node_if) {
      ralloc_free(shader);
      return;
   }

   nir_if *nif = nir_cf_node_as_if(second);
   nir_instr *cond_instr = nir_def_instr(nif->condition.ssa);

   CHECK(cond_instr->type == nir_instr_type_alu &&
            nir_instr_as_alu(cond_instr)->op == nir_op_uge,
         "the if condition is an unsigned greater-or-equal");
   if (cond_instr->type == nir_instr_type_alu &&
       nir_instr_as_alu(cond_instr)->op == nir_op_uge) {
      nir_alu_instr *uge = nir_instr_as_alu(cond_instr);
      nir_instr *lhs = nir_def_instr(uge->src[0].src.ssa);
      nir_instr *rhs = nir_def_instr(uge->src[1].src.ssa);

      /* 左操作数：iadd(硬件全局调用号的 x, imul(基工作组号的 x, 工作组大小的 x))。 */
      CHECK(lhs->type == nir_instr_type_alu &&
               nir_instr_as_alu(lhs)->op == nir_op_iadd,
            "the left operand is an iadd");
      if (lhs->type == nir_instr_type_alu &&
          nir_instr_as_alu(lhs)->op == nir_op_iadd) {
         nir_alu_instr *add = nir_instr_as_alu(lhs);
         nir_scalar x = nir_scalar_resolved(add->src[0].src.ssa,
                                            add->src[0].swizzle[0]);
         nir_instr *x_instr = nir_def_instr(x.def);
         nir_instr *mul = nir_def_instr(add->src[1].src.ssa);

         CHECK(x_instr->type == nir_instr_type_intrinsic &&
                  nir_instr_as_intrinsic(x_instr)->intrinsic ==
                     nir_intrinsic_load_global_invocation_id &&
                  x.comp == 0,
               "the first addend is component x of the hardware global id");
         CHECK(mul->type == nir_instr_type_alu &&
                  nir_instr_as_alu(mul)->op == nir_op_imul,
               "the second addend is base workgroup id x times workgroup "
               "size x");
         if (mul->type == nir_instr_type_alu &&
             nir_instr_as_alu(mul)->op == nir_op_imul) {
            nir_alu_instr *m = nir_instr_as_alu(mul);
            nir_scalar bx = nir_scalar_resolved(m->src[0].src.ssa,
                                                m->src[0].swizzle[0]);
            nir_scalar sx = nir_scalar_resolved(m->src[1].src.ssa,
                                                m->src[1].swizzle[0]);
            nir_instr *b_instr = nir_def_instr(bx.def);
            nir_instr *s_instr = nir_def_instr(sx.def);

            CHECK(b_instr->type == nir_instr_type_intrinsic &&
                     nir_instr_as_intrinsic(b_instr)->intrinsic ==
                        nir_intrinsic_load_base_workgroup_id &&
                     bx.comp == 0,
                  "the factor is component x of the base workgroup id");
            CHECK(s_instr->type == nir_instr_type_intrinsic &&
                     nir_instr_as_intrinsic(s_instr)->intrinsic ==
                        nir_intrinsic_load_workgroup_size &&
                     sx.comp == 0,
                  "the other factor is component x of the workgroup size");
         }
      }

      /* 右操作数：推常量区里 sysval 基址加成员偏移处的一个 32 位字。 */
      CHECK(rhs->type == nir_instr_type_intrinsic &&
               nir_instr_as_intrinsic(rhs)->intrinsic ==
                  nir_intrinsic_load_push_constant,
            "the right operand is a push constant load");
      if (rhs->type == nir_instr_type_intrinsic &&
          nir_instr_as_intrinsic(rhs)->intrinsic ==
             nir_intrinsic_load_push_constant) {
         nir_intrinsic_instr *load = nir_instr_as_intrinsic(rhs);

         CHECK(nir_intrinsic_base(load) == TEST_SYSVAL_BASE,
               "the push constant base is %d, expected %u",
               nir_intrinsic_base(load), TEST_SYSVAL_BASE);
         CHECK(nir_src_is_const(load->src[0]) &&
                  nir_src_as_uint(load->src[0]) == TEST_LIMIT_OFFSET,
               "the push constant offset is the sysval member offset %u",
               TEST_LIMIT_OFFSET);
         CHECK(load->def.num_components == 1 && load->def.bit_size == 32,
               "the limit is one 32-bit word");
      }
   }

   /* then 分支以 return 结束，else 分支没有指令。 */
   nir_block *then_last = nir_if_last_then_block(nif);
   nir_instr *then_tail = nir_block_last_instr(then_last);

   CHECK(then_tail != NULL && then_tail->type == nir_instr_type_jump &&
            nir_instr_as_jump(then_tail)->type == nir_jump_return,
         "the then branch ends with a return");
   CHECK(exec_list_is_empty(&nir_if_first_else_block(nif)->instr_list),
         "the else branch is empty");

   /* 主体的写指令在 if 之后的块里。 */
   nir_cf_node *after = nir_cf_node_next(second);
   bool store_after = false;

   if (after != NULL && after->type == nir_cf_node_block) {
      nir_foreach_instr(instr, nir_cf_node_as_block(after)) {
         if (instr->type == nir_instr_type_intrinsic &&
             nir_instr_as_intrinsic(instr)->intrinsic ==
                nir_intrinsic_store_shared)
            store_after = true;
      }
   }
   CHECK(store_after, "the body store stays after the if");

   /* 调用方随后的一步：return 换成结构化控制流。驱动不再运行
    * nir_lower_compute_system_values（会给预处理降过的调用者号重复加基工作组号）。 */
   NIR_PASS(_, shader, nir_lower_returns);
   nir_validate_shader(shader, "after the caller's follow-up pass");

   CHECK(count_returns(shader) == 0, "no return is left");
   CHECK(count_intrinsics(shader, nir_intrinsic_load_global_invocation_id) == 1,
         "the hardware global invocation id is read once");
   CHECK(count_intrinsics(shader, nir_intrinsic_load_base_workgroup_id) == 1,
         "the lowered invocation id reads the base workgroup id once");
   CHECK(count_intrinsics(shader, nir_intrinsic_store_shared) == 1,
         "the body store is kept");
   CHECK(count_intrinsics(shader, nir_intrinsic_load_push_constant) == 1,
         "the limit load is kept");

   ralloc_free(shader);
}

/* 按比较的算式数一次派发里不返回的调用者：工作组数是调用者个数按组大小向上取整，
 * 调用者号不小于 limit 的返回。 */
static uint32_t
running_invocations(uint32_t invocations_x, uint32_t limit)
{
   const uint32_t groups =
      (invocations_x + TEST_LOCAL_SIZE - 1) / TEST_LOCAL_SIZE;
   uint32_t running = 0;

   for (uint32_t id = 0; id < groups * TEST_LOCAL_SIZE; id++) {
      if (!(id >= limit))
         running++;
   }
   return running;
}

static void
test_counts(void)
{
   /* 开发板的第一次构建：每份几何 1 个图元。 */
   CHECK(running_invocations(1, 1) == 1,
         "1 primitive: 1 of 16 invocations runs, got %u",
         running_invocations(1, 1));
   CHECK(running_invocations(4, 4) == 4, "4 instances: 4 of 16 run");
   CHECK(running_invocations(16, 16) == 16, "16 primitives: all 16 run");
   CHECK(running_invocations(100, 100) == 100,
         "100 primitives: 100 of 112 run, got %u",
         running_invocations(100, 100));
   /* 对齐的派发写 UINT32_MAX：没有调用者返回。 */
   CHECK(running_invocations(64, UINT32_MAX) == 64,
         "an aligned dispatch runs every invocation");
}

int
main(void)
{
   glsl_type_singleton_init_or_ref();

   test_structure();
   test_counts();

   glsl_type_singleton_decref();

   if (failures) {
      printf("panvk_nir_lower_unaligned_dispatch_test: %d failure(s)\n",
             failures);
      return 1;
   }
   printf("panvk_nir_lower_unaligned_dispatch_test: OK\n");
   return 0;
}
