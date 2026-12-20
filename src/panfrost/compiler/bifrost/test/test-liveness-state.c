/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 活跃性分析的结果不影响其后各步的单测。
 *
 * bi_compute_liveness_ssa 在块上写 ssa_live_in、ssa_live_out、ssa_max_live，在
 * 源上写 kill_ssa（这一次读是不是这个值的最后一次读）。调试构建里 bi_validate
 * 在各步之间都调它，发布构建（NDEBUG）与 BIFROST_MESA_DEBUG=novalidate 时不调，
 * 这些结果因此随构建而不同。编译结果要与此无关：
 *
 * 1. ssa_max_live 只取决于最近一次分析时的程序：程序的压力降下来之后再分析一
 *    次，它随之降下来。SSA 预溢出按它定循环头收不收路过的值。
 * 2. CSE 合并只在 kill_ssa 上不同的两条指令。
 * 3. 双纹理合并只在坐标的 kill_ssa 上不同的两条采样。
 * 4. 取优的剪枝比较两份程序时不看 kill_ssa（bi_ir_state_same_instrs）。
 *
 * 后三个用例在做那一步之前先调一次 bi_compute_liveness_ssa，与调试构建里
 * bi_validate 做的相同，并先核对这次分析确实把两条指令的 kill_ssa 写成了不同。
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

static bi_builder *
test_builder(void *memctx)
{
   bi_builder *b = bit_builder(memctx);

   b->shader->arch = 10;
   return b;
}

static void
report(bi_context *ctx, const char *name, int before)
{
   if (failures != before) {
      printf("%s: shader after the pass:\n", name);
      bi_print_shader(ctx, stdout);
   }
}

/* 两个由常量算出的值，作 x、y 用。源只有常量，不经过别的值 */
static void
make_two_values(bi_builder *b, bi_index *x, bi_index *y)
{
   *x = bi_iadd_imm_i32(b, bi_zero(), 1);
   *y = bi_iadd_imm_i32(b, bi_zero(), 2);
}

/*
 * 8 个值同时活着、再逐个加起来的块，ssa_max_live 至少是 8。删掉其后的指令、只留
 * 第一条之后再分析一次：同时活着的至多 1 个，ssa_max_live 随之降到 1 以下。
 * 不从头求时它留着前一次的最大值，SSA 预溢出看到的循环压力就是以前某个程序的。
 */
static void
test_max_live_recomputed(void *memctx)
{
   const char *name = "max_live_recomputed";
   int before = failures;
   bi_builder *b = test_builder(memctx);
   bi_context *ctx = b->shader;
   bi_block *block = bi_entry_block(ctx);

   bi_index c = bi_iadd_imm_i32(b, bi_zero(), 1);
   bi_instr *first = bi_iadd_imm_i32_to(b, bi_temp(ctx), c, 1);
   bi_index v[8] = {first->dest[0]};
   for (unsigned i = 1; i < ARRAY_SIZE(v); ++i)
      v[i] = bi_iadd_imm_i32(b, c, i + 1);

   bi_index sum = v[0];
   for (unsigned i = 1; i < ARRAY_SIZE(v); ++i)
      sum = bi_iadd_u32(b, sum, v[i], false);
   bi_iadd_u32(b, sum, sum, false);

   bi_compute_liveness_ssa(ctx);
   const uint32_t full = block->ssa_max_live;
   CHECK(full >= ARRAY_SIZE(v), "%s: ssa_max_live %u with %u values live", name,
         full, (unsigned)ARRAY_SIZE(v));

   /* 只留算 c 与第一个 v 的两条：c 只活到第二条之前 */
   bi_foreach_instr_in_block_safe(block, I) {
      if (I != first && !bi_is_equiv(I->dest[0], c))
         bi_remove_instruction(I);
   }

   bi_compute_liveness_ssa(ctx);
   CHECK(block->ssa_max_live <= 1,
         "%s: ssa_max_live %u after the block shrank to 2 instructions (was"
         " %u), want at most 1",
         name, block->ssa_max_live, full);
   report(ctx, name, before);
}

/*
 * a = x + y 与 a2 = x + y 两条相同的指令，后一条是 x、y 的最后一次读。活跃性分析
 * 之后两条的源只在 kill_ssa 上不同，CSE 要把 a2 换成 a。
 */
static void
test_cse_ignores_kill(void *memctx)
{
   const char *name = "cse_ignores_kill";
   int before = failures;
   bi_builder *b = test_builder(memctx);
   bi_context *ctx = b->shader;
   bi_index x, y;

   make_two_values(b, &x, &y);
   bi_instr *first = bi_iadd_u32_to(b, bi_temp(ctx), x, y, false);
   bi_instr *second = bi_iadd_u32_to(b, bi_temp(ctx), x, y, false);
   bi_instr *use =
      bi_iadd_u32_to(b, bi_temp(ctx), first->dest[0], second->dest[0], false);

   bi_compute_liveness_ssa(ctx);
   CHECK(!first->src[0].kill_ssa && second->src[0].kill_ssa,
         "%s: the analysis marked kill_ssa %d on the first read and %d on the"
         " last read of x",
         name, first->src[0].kill_ssa, second->src[0].kill_ssa);

   bi_opt_cse(ctx);
   CHECK(bi_is_equiv(use->src[1], first->dest[0]),
         "%s: the second x + y is not replaced by the first (use reads %u,"
         " first defines %u)",
         name, use->src[1].value, first->dest[0].value);
   report(ctx, name, before);
}

/*
 * 两条坐标相同的 TEXS_2D（计算着色器，零 LOD），后一条是坐标的最后一次读。活跃性
 * 分析之后两条的坐标只在 kill_ssa 上不同，双纹理合并要把它们并成一条 TEXC_DUAL。
 */
static void
test_dual_tex_ignores_kill(void *memctx)
{
   const char *name = "dual_tex_ignores_kill";
   int before = failures;
   bi_builder *b = test_builder(memctx);
   bi_context *ctx = b->shader;
   bi_index u, v;

   ctx->arch = 7;
   ctx->stage = MESA_SHADER_COMPUTE;
   make_two_values(b, &u, &v);
   bi_instr *first = bi_texs_2d_f32_to(b, bi_temp(ctx), u, v, true, 0, 0);
   bi_instr *second = bi_texs_2d_f32_to(b, bi_temp(ctx), u, v, true, 1, 1);

   bi_compute_liveness_ssa(ctx);
   CHECK(!first->src[0].kill_ssa && second->src[0].kill_ssa,
         "%s: the analysis marked kill_ssa %d on the first read and %d on the"
         " last read of the coordinate",
         name, first->src[0].kill_ssa, second->src[0].kill_ssa);

   bi_opt_fuse_dual_texture(ctx);

   unsigned texs = 0, dual = 0;
   bi_foreach_instr_global(ctx, I) {
      texs += I->op == BI_OPCODE_TEXS_2D_F32;
      dual += I->op == BI_OPCODE_TEXC_DUAL;
   }
   CHECK(texs == 0 && dual == 1,
         "%s: %u TEXS_2D_F32 and %u TEXC_DUAL after fusing, want 0 and 1", name,
         texs, dual);
   report(ctx, name, before);
}

/*
 * 存一份程序，再对原来那份做一次活跃性分析：两份只在 kill_ssa 上不同，
 * bi_ir_state_same_instrs 要判为相同。取优里调度排出与前一遍相同的程序时靠它
 * 省掉一遍分配；判为不同时只是多编一遍，但多不多编就随构建而变。
 */
static void
test_same_instrs_ignores_kill(void *memctx)
{
   const char *name = "same_instrs_ignores_kill";
   int before = failures;
   bi_builder *b = test_builder(memctx);
   bi_context *ctx = b->shader;
   bi_index x, y;

   make_two_values(b, &x, &y);
   bi_index a = bi_iadd_u32(b, x, y, false);
   bi_instr *last = bi_iadd_u32_to(b, bi_temp(ctx), a, x, false);

   struct bi_ir_state saved = bi_ir_state_clone(ctx, memctx);

   bi_compute_liveness_ssa(ctx);
   CHECK(last->src[0].kill_ssa,
         "%s: the analysis did not mark the last read of a", name);
   CHECK(bi_ir_state_same_instrs(ctx, &saved),
         "%s: the program differs from its copy only in kill_ssa, but is not"
         " judged the same",
         name);

   bi_ir_state_free_instrs(&saved);
   report(ctx, name, before);
}

int
main(void)
{
   void *memctx = ralloc_context(NULL);

   test_max_live_recomputed(memctx);
   test_cse_ignores_kill(memctx);
   test_dual_tex_ignores_kill(memctx);
   test_same_instrs_ignores_kill(memctx);

   ralloc_free(memctx);

   if (failures) {
      printf("bifrost_liveness_state: %d check(s) failed\n", failures);
      return 1;
   }

   printf("bifrost_liveness_state: all checks passed\n");
   return 0;
}
