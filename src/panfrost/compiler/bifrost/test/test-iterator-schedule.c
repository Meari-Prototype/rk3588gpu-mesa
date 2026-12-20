/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 循环计数调度（bi_iterator_schedule）的单测。
 *
 * 这个调度把"源里含循环携带的值、结果是它下一轮的值"的指令（循环计数的自增
 * 是典型）移到块里尽量靠后的位置，使循环携带的值的最后一次读排在它之前，两者
 * 可以共用一个寄存器。它只能移纯运算：读内存的指令越过写内存的指令会读到不同
 * 的值，要留在原位。
 *
 * 只移计数的做法（counters_only 为真）另把"除循环携带的值之外还有寄存器源"的
 * 指令留在原位：累加器的乘加（累加器 = 比例 × 点积 + 累加器）往后移时，它的
 * 另两个源要一直留到块尾。计数（计数 + 立即数或 uniform）照样移。
 *
 * 每个用例用 bi_builder 直接造一个循环体的块，调 bi_iterator_schedule 之后按
 * 指令在块里的位置核对。两种做法都适用的用例各运行一遍。
 * 文档：UMC-CC-COMP
 */

#include <stdio.h>
#include <stdlib.h>

#include "bi_builder.h"
#include "bi_test.h"
#include "compiler.h"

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

/* 指令在块里的位置，从 0 数起；不在块里时返回 -1 */
static int
position(bi_block *block, bi_instr *instr)
{
   int n = 0;

   bi_foreach_instr_in_block(block, I) {
      if (I == instr)
         return n;
      n++;
   }

   return -1;
}

/* 一个循环体的块。块头的 phi 在 loop_phi 里加，第一个源是常数，第二个源
 * （下一轮的值）在指令造好之后填 */
struct loop_body {
   bi_builder *b;
   bi_block *block;
};

static struct loop_body
loop_body_init(void *memctx)
{
   bi_builder *b = bit_builder(memctx);

   b->shader->arch = 10;

   return (struct loop_body){
      .b = b,
      .block = list_first_entry(&b->shader->blocks, bi_block, link),
   };
}

static bi_instr *
loop_phi(struct loop_body *body)
{
   bi_instr *phi = bi_phi_to(body->b, bi_temp(body->b->shader), 2);

   phi->src[0] = bi_zero();
   return phi;
}

/* 块尾：比较读计数，再按比较结果跳回块头 */
static bi_instr *
loop_compare_and_branch(struct loop_body *body, bi_index counter, bi_index limit)
{
   bi_instr *cmp = bi_icmp_or_u32_to(body->b, bi_temp(body->b->shader), counter,
                                     limit, bi_zero(), BI_CMPF_LT,
                                     BI_RESULT_TYPE_M1);
   bi_instr *branch = bi_branchz_i16(body->b, cmp->dest[0], bi_zero(), BI_CMPF_EQ);

   branch->branch_target = body->block;
   return cmp;
}

static void
report(struct loop_body *body, const char *name, int before)
{
   if (failures != before) {
      printf("%s: block after bi_iterator_schedule:\n", name);
      bi_print_shader(body->b->shader, stdout);
   }
}

/*
 * 整数计数的自增移到读计数的比较之后、分支之前。同一个循环体里另有一个浮点
 * 累加器：缺省的做法把它的乘加也移到分支之前（越过其后的一条加法），只移计数
 * 的做法让它留在原位。两种做法下计数的位置都对。
 */
static void
test_counter_moves(void *memctx, bool counters_only)
{
   const char *name = counters_only ? "counter_moves (counters only)"
                                    : "counter_moves";
   int before = failures;
   struct loop_body body = loop_body_init(memctx);
   bi_builder *b = body.b;
   bi_context *ctx = b->shader;

   bi_instr *counter = loop_phi(&body);
   bi_instr *acc = loop_phi(&body);

   bi_index seed = bi_iadd_imm_i32(b, bi_zero(), 3);
   bi_index limit = bi_iadd_imm_i32(b, bi_zero(), 100);
   bi_index scale = bi_fadd_f32(b, seed, seed);
   bi_index dot = bi_fma_f32(b, scale, scale, seed);
   bi_instr *acc_next =
      bi_fma_f32_to(b, bi_temp(ctx), scale, dot, acc->dest[0]);
   bi_instr *counter_next =
      bi_iadd_imm_i32_to(b, bi_temp(ctx), counter->dest[0], 1);
   bi_instr *filler = bi_fadd_f32_to(b, bi_temp(ctx), scale, scale);
   bi_instr *cmp = loop_compare_and_branch(&body, counter->dest[0], limit);

   counter->src[1] = counter_next->dest[0];
   acc->src[1] = acc_next->dest[0];

   const int acc_pos = position(body.block, acc_next);

   bi_iterator_schedule(ctx, counters_only);

   CHECK(position(body.block, counter_next) == position(body.block, cmp) + 1,
         "%s: counter increment is at position %d, expected %d (right after the compare)",
         name, position(body.block, counter_next), position(body.block, cmp) + 1);
   bi_instr *last = list_last_entry(&body.block->instructions, bi_instr, link);
   CHECK(bi_is_branch(last), "%s: block no longer ends with the branch", name);

   if (counters_only) {
      CHECK(position(body.block, acc_next) == acc_pos,
            "%s: accumulator FMA moved from position %d to %d", name, acc_pos,
            position(body.block, acc_next));
      CHECK(position(body.block, acc_next) < position(body.block, filler),
            "%s: accumulator FMA moved past a later instruction", name);
   } else {
      CHECK(position(body.block, acc_next) > position(body.block, filler) &&
               position(body.block, acc_next) < position(body.block, last),
            "%s: accumulator FMA is at position %d, expected after the FADD"
            " at %d and before the branch",
            name, position(body.block, acc_next), position(body.block, filler));
   }

   report(&body, name, before);
}

/* 步长取自 uniform（不占寄存器）的整数自增同样是计数，两种做法都移 */
static void
test_uniform_step_moves(void *memctx, bool counters_only)
{
   const char *name = counters_only ? "uniform_step_moves (counters only)"
                                    : "uniform_step_moves";
   int before = failures;
   struct loop_body body = loop_body_init(memctx);
   bi_builder *b = body.b;
   bi_context *ctx = b->shader;

   bi_instr *counter = loop_phi(&body);

   bi_index limit = bi_iadd_imm_i32(b, bi_zero(), 100);
   bi_instr *counter_next = bi_iadd_s32_to(b, bi_temp(ctx), counter->dest[0],
                                           bi_fau(BIR_FAU_UNIFORM | 2, false),
                                           false);
   bi_instr *cmp = loop_compare_and_branch(&body, counter->dest[0], limit);

   counter->src[1] = counter_next->dest[0];

   bi_iterator_schedule(ctx, counters_only);

   CHECK(position(body.block, counter_next) == position(body.block, cmp) + 1,
         "%s: counter increment is at position %d, expected %d (right after the compare)",
         name, position(body.block, counter_next), position(body.block, cmp) + 1);

   report(&body, name, before);
}

/*
 * 只移计数的做法：加数是另一个寄存器值的整数累加不是计数，往后移会让加数多占
 * 寄存器，留在原位
 */
static void
test_integer_sum_stays(void *memctx)
{
   const char *name = "integer_sum_stays (counters only)";
   int before = failures;
   struct loop_body body = loop_body_init(memctx);
   bi_builder *b = body.b;
   bi_context *ctx = b->shader;

   bi_instr *sum = loop_phi(&body);

   bi_index limit = bi_iadd_imm_i32(b, bi_zero(), 100);
   bi_index term = bi_iadd_imm_i32(b, bi_zero(), 5);
   bi_instr *sum_next =
      bi_iadd_s32_to(b, bi_temp(ctx), sum->dest[0], term, false);
   loop_compare_and_branch(&body, sum->dest[0], limit);

   sum->src[1] = sum_next->dest[0];

   const int sum_pos = position(body.block, sum_next);

   bi_iterator_schedule(ctx, true);

   CHECK(position(body.block, sum_next) == sum_pos,
         "%s: integer sum moved from position %d to %d", name, sum_pos,
         position(body.block, sum_next));

   report(&body, name, before);
}

/*
 * 下一轮的值由读内存得到（沿链表走：指针 = 内存[指针]），其后有一条写内存：
 * 读不能移到写之后，两者的地址可能相同。
 */
static void
test_load_stays_before_store(void *memctx, bool counters_only)
{
   const char *name = counters_only ? "load_stays_before_store (counters only)"
                                    : "load_stays_before_store";
   int before = failures;
   struct loop_body body = loop_body_init(memctx);
   bi_builder *b = body.b;
   bi_context *ctx = b->shader;

   bi_instr *ptr = loop_phi(&body);

   bi_index limit = bi_iadd_imm_i32(b, bi_zero(), 100);
   bi_index base_hi = bi_iadd_imm_i32(b, bi_zero(), 0);
   bi_instr *ptr_next = bi_load_i32_to(b, bi_temp(ctx), ptr->dest[0], base_hi,
                                       BI_SEG_NONE, 0);
   bi_instr *store =
      bi_store_i32(b, limit, ptr->dest[0], base_hi, BI_SEG_NONE, 0);
   loop_compare_and_branch(&body, ptr->dest[0], limit);

   ptr->src[1] = ptr_next->dest[0];

   bi_iterator_schedule(ctx, counters_only);

   CHECK(position(body.block, ptr_next) < position(body.block, store),
         "%s: load (position %d) moved past the store (position %d)", name,
         position(body.block, ptr_next), position(body.block, store));

   report(&body, name, before);
}

int
main(void)
{
   void *memctx = ralloc_context(NULL);

   for (unsigned i = 0; i < 2; ++i) {
      const bool counters_only = i == 1;

      test_counter_moves(memctx, counters_only);
      test_uniform_step_moves(memctx, counters_only);
      test_load_stays_before_store(memctx, counters_only);
   }
   test_integer_sum_stays(memctx);

   ralloc_free(memctx);

   if (failures) {
      printf("%d check(s) failed\n", failures);
      return 1;
   }

   printf("all checks passed\n");
   return 0;
}
