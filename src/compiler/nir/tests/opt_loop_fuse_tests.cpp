/*
 * SPDX-License-Identifier: MIT
 */

/* nir_opt_loop_fuse 的单测：用 nir_builder 直接造出
 *
 *    for (uint i = 0; i < limit; i++)
 *       body(i);
 *
 * 形式的循环（循环头只有下标的 phi 与 uge 比较，其后是 if (cmp) break，
 * 循环体是一个基本块，以 iadd(i, 1) 结尾），检查相邻两个循环在哪些条件下
 * 合并、在哪些条件下保持不变。
 * 文档：UMC-CC-SM6
 */

#include "nir_test.h"

namespace {

/* 循环体里对函数临时数组做的操作。 */
enum body_kind {
   /* tmp[i] = tmp[i] + 1 */
   BODY_ADD_ONE,
   /* tmp[i] = tmp[i] * 2 */
   BODY_MUL_TWO,
   /* tmp[i] = tmp[i + 1] * 2：读的是相邻一项，不是同一次迭代写的那一项 */
   BODY_MUL_TWO_NEXT,
   /* 先放一条工作组 barrier，再做 BODY_ADD_ONE */
   BODY_BARRIER_ADD_ONE,
};

class nir_opt_loop_fuse_test : public nir_test {
protected:
   nir_opt_loop_fuse_test();

   nir_loop *build_loop(unsigned limit, enum body_kind kind);
   unsigned count_top_level_loops();
   unsigned count_intrinsics(nir_intrinsic_op op);
   char *print_shader();

   nir_variable *tmp;
   nir_variable *out;
};

nir_opt_loop_fuse_test::nir_opt_loop_fuse_test()
   : nir_test::nir_test("nir_opt_loop_fuse_test")
{
   /* 数组长 16，比任一用例的循环次数加 1 都大，下标 i + 1 也不越界。 */
   tmp = nir_local_variable_create(b->impl,
                                   glsl_array_type(glsl_uint_type(), 16, 0),
                                   "tmp");
   out = nir_local_variable_create(b->impl, glsl_uint_type(), "out");
}

/* 在当前游标处造一个次数为 limit 的循环，返回该循环。
 * 下标的初值 0 与上限都放在循环之前的块里（即循环的前置块），
 * 这正是合并时要求的形式：phi 的初值来自前置块且为常量 0。
 */
nir_loop *
nir_opt_loop_fuse_test::build_loop(unsigned limit, enum body_kind kind)
{
   nir_def *zero = nir_imm_int(b, 0);
   nir_def *lim = nir_imm_int(b, limit);

   nir_loop *loop = nir_push_loop(b);
   nir_block *preheader =
      nir_cf_node_as_block(nir_cf_node_prev(&loop->cf_node));
   nir_block *header = nir_loop_first_block(loop);

   nir_phi_instr *phi = nir_phi_instr_create(b->shader);
   nir_def_init(&phi->instr, &phi->def, 1, 32);
   nir_phi_instr_add_src(phi, preheader, zero);

   /* 循环头：uge(i, limit) 为真时跳出。 */
   nir_break_if(b, nir_uge(b, &phi->def, lim));

   /* 循环体：一个基本块。 */
   nir_def *i = &phi->def;
   if (kind == BODY_BARRIER_ADD_ONE) {
      nir_barrier(b, SCOPE_WORKGROUP, SCOPE_WORKGROUP,
                  NIR_MEMORY_ACQ_REL, nir_var_mem_shared);
   }

   nir_def *src_index = i;
   if (kind == BODY_MUL_TWO_NEXT)
      src_index = nir_iadd_imm(b, i, 1);

   nir_def *val =
      nir_load_deref(b, nir_build_deref_array(b, nir_build_deref_var(b, tmp),
                                              src_index));
   nir_def *res;
   if (kind == BODY_MUL_TWO || kind == BODY_MUL_TWO_NEXT)
      res = nir_imul_imm(b, val, 2);
   else
      res = nir_iadd_imm(b, val, 1);
   nir_store_deref(b, nir_build_deref_array(b, nir_build_deref_var(b, tmp), i),
                   res, 0x1);

   /* 循环体的最后一条是 iadd(i, 1)，作为 phi 的回边来源。 */
   nir_def *next = nir_iadd(b, i, nir_imm_int(b, 1));
   nir_phi_instr_add_src(phi, nir_cursor_current_block(b->cursor), next);

   nir_pop_loop(b, loop);

   /* phi 的两个来源齐备后再插进循环头，游标随后回到循环之后。 */
   nir_cursor after_loop = b->cursor;
   b->cursor = nir_after_phis(header);
   nir_builder_instr_insert(b, &phi->instr);
   b->cursor = after_loop;

   return loop;
}

unsigned
nir_opt_loop_fuse_test::count_top_level_loops()
{
   unsigned count = 0;
   foreach_list_typed(nir_cf_node, node, node, &b->impl->body) {
      if (node->type == nir_cf_node_loop)
         count++;
   }
   return count;
}

unsigned
nir_opt_loop_fuse_test::count_intrinsics(nir_intrinsic_op op)
{
   unsigned count = 0;
   nir_foreach_block(block, b->impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type == nir_instr_type_intrinsic &&
             nir_instr_as_intrinsic(instr)->intrinsic == op)
            count++;
      }
   }
   return count;
}

/* 把着色器打印成字符串，用于比较 pass 前后 NIR 是否逐字相同。
 * 返回的字符串由调用方 free。
 */
char *
nir_opt_loop_fuse_test::print_shader()
{
   nir_index_ssa_defs(b->impl);

   char *result = NULL;
   size_t result_size = 0;
   struct u_memstream mem;
   if (!u_memstream_open(&mem, &result, &result_size))
      return NULL;
   nir_print_shader(b->shader, u_memstream_get(&mem));
   u_memstream_close(&mem);
   return result;
}

} /* namespace */

/* 两个相邻循环次数都是 8，第二个读第一个写的同一项：合并成一个循环，
 * 两条写入都留在合并后的循环里。
 */
TEST_F(nir_opt_loop_fuse_test, same_limit_same_element_fused)
{
   build_loop(8, BODY_ADD_ONE);
   build_loop(8, BODY_MUL_TWO);
   nir_validate_shader(b->shader, NULL);
   ASSERT_EQ(count_top_level_loops(), 2u);

   EXPECT_TRUE(nir_opt_loop_fuse(b->shader));
   nir_validate_shader(b->shader, NULL);

   EXPECT_EQ(count_top_level_loops(), 1u);
   EXPECT_EQ(count_intrinsics(nir_intrinsic_load_deref), 2u);
   EXPECT_EQ(count_intrinsics(nir_intrinsic_store_deref), 2u);
}

/* 次数一个 8 一个 5：上限不同，不合并。 */
TEST_F(nir_opt_loop_fuse_test, different_limit_not_fused)
{
   build_loop(8, BODY_ADD_ONE);
   build_loop(5, BODY_MUL_TWO);
   nir_validate_shader(b->shader, NULL);

   EXPECT_FALSE(nir_opt_loop_fuse(b->shader));
   EXPECT_EQ(count_top_level_loops(), 2u);
}

/* 第二个循环读第一个循环写的第 i + 1 项：跨迭代的依赖，不合并。 */
TEST_F(nir_opt_loop_fuse_test, next_element_not_fused)
{
   build_loop(8, BODY_ADD_ONE);
   build_loop(8, BODY_MUL_TWO_NEXT);
   nir_validate_shader(b->shader, NULL);

   EXPECT_FALSE(nir_opt_loop_fuse(b->shader));
   EXPECT_EQ(count_top_level_loops(), 2u);
}

/* 两个循环之间有一条读第一个循环结果（tmp[0]）的指令：函数临时变量的
 * load_deref 不能重排，不能挪到第一个循环之前，不合并。
 */
TEST_F(nir_opt_loop_fuse_test, read_between_loops_not_fused)
{
   build_loop(8, BODY_ADD_ONE);
   nir_def *first =
      nir_load_deref(b, nir_build_deref_array_imm(b, nir_build_deref_var(b, tmp), 0));
   build_loop(8, BODY_MUL_TWO);
   nir_store_var(b, out, first, 0x1);
   nir_validate_shader(b->shader, NULL);

   EXPECT_FALSE(nir_opt_loop_fuse(b->shader));
   EXPECT_EQ(count_top_level_loops(), 2u);
}

/* 只有一个循环：没有可合并的对象，返回假，NIR 逐字不变。 */
TEST_F(nir_opt_loop_fuse_test, single_loop_unchanged)
{
   build_loop(8, BODY_ADD_ONE);
   nir_validate_shader(b->shader, NULL);

   char *before = print_shader();
   ASSERT_NE(before, nullptr);

   EXPECT_FALSE(nir_opt_loop_fuse(b->shader));

   char *after = print_shader();
   ASSERT_NE(after, nullptr);
   EXPECT_STREQ(before, after);
   free(before);
   free(after);
}

/* 第一个循环体里有 barrier：body_is_supported 只接受 ALU、load_const、
 * deref 与 load_deref/store_deref 这几类指令，其余 intrinsic（含 barrier）
 * 使循环不是候选，不合并。
 */
TEST_F(nir_opt_loop_fuse_test, barrier_in_body_not_fused)
{
   build_loop(8, BODY_BARRIER_ADD_ONE);
   build_loop(8, BODY_MUL_TWO);
   nir_validate_shader(b->shader, NULL);

   EXPECT_FALSE(nir_opt_loop_fuse(b->shader));
   EXPECT_EQ(count_top_level_loops(), 2u);
   EXPECT_EQ(count_intrinsics(nir_intrinsic_barrier), 1u);
}
