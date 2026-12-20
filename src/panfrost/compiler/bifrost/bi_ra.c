/*
 * Copyright (C) 2020,2025 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#include <inttypes.h>

#include "util/log.h"
#include "util/u_memory.h"
#include "bi_builder.h"
#include "compiler.h"
#include "nodearray.h"

struct lcra_state {
   unsigned node_count;
   uint64_t *affinity;

   /* Linear constraints imposed. For each node there there is a
    * 'nodearray' structure, which changes between a sparse and dense
    * array depending on the number of elements.
    *
    * Each element is itself a bit field denoting whether (c_j - c_i) bias
    * is present or not, including negative biases.
    *
    * We support up to 8 components so the bias is in range
    * [-7, 7] encoded by a 16-bit field
    */
   nodearray *linear;

   /* Before solving, forced registers; after solving, solutions. */
   unsigned *solutions;

   /** Node which caused register allocation to fail */
   unsigned spill_node;
};

/* This module is an implementation of "Linearly Constrained
 * Register Allocation". The paper is available in PDF form
 * (https://people.collabora.com/~alyssa/LCRA.pdf) as well as Markdown+LaTeX
 * (https://gitlab.freedesktop.org/alyssa/lcra/blob/master/LCRA.md)
 */

static struct lcra_state *
lcra_alloc_equations(unsigned node_count)
{
   struct lcra_state *l = calloc(1, sizeof(*l));

   l->node_count = node_count;

   l->linear = calloc(sizeof(l->linear[0]), node_count);
   l->solutions = calloc(sizeof(l->solutions[0]), node_count);
   l->affinity = calloc(sizeof(l->affinity[0]), node_count);

   memset(l->solutions, ~0, sizeof(l->solutions[0]) * node_count);

   return l;
}

static void
lcra_free(struct lcra_state *l)
{
   for (unsigned i = 0; i < l->node_count; ++i)
      nodearray_reset(&l->linear[i]);

   free(l->linear);
   free(l->affinity);
   free(l->solutions);
   free(l);
}

static void
lcra_add_node_interference(struct lcra_state *l, unsigned i, unsigned cmask_i,
                           unsigned j, unsigned cmask_j)
{
   if (i == j)
      return;

   nodearray_value constraint_fw = 0;
   nodearray_value constraint_bw = 0;

   /* The constraint bits are reversed from lcra.c so that register
    * allocation can be done in parallel for every possible solution,
    * with lower-order bits representing smaller registers. */

   for (unsigned D = 0; D < 8; ++D) {
      if (cmask_i & (cmask_j << D)) {
         constraint_fw |= (1 << (7 + D));
         constraint_bw |= (1 << (7 - D));
      }

      if (cmask_i & (cmask_j >> D)) {
         constraint_bw |= (1 << (7 + D));
         constraint_fw |= (1 << (7 - D));
      }
   }

   /* Use dense arrays after adding 256 elements */
   nodearray_orr(&l->linear[j], i, constraint_fw, 256, l->node_count);
   nodearray_orr(&l->linear[i], j, constraint_bw, 256, l->node_count);
}

static bool
lcra_test_linear(struct lcra_state *l, unsigned *solutions, unsigned i)
{
   signed constant = solutions[i];

   if (nodearray_is_sparse(&l->linear[i])) {
      nodearray_sparse_foreach(&l->linear[i], elem) {
         unsigned j = nodearray_sparse_key(elem);
         nodearray_value constraint = nodearray_sparse_value(elem);

         if (solutions[j] == ~0)
            continue;

         signed lhs = constant - solutions[j];

         if (lhs < -7 || lhs > 7)
            continue;

         if (constraint & (1 << (lhs + 7)))
            return false;
      }

      return true;
   }

   nodearray_value *row = l->linear[i].dense;

   for (unsigned j = 0; j < l->node_count; ++j) {
      if (solutions[j] == ~0)
         continue;

      signed lhs = constant - solutions[j];

      if (lhs < -7 || lhs > 7)
         continue;

      if (row[j] & (1 << (lhs + 7)))
         return false;
   }

   return true;
}

/* 约束 constraint 的结点已经分到 reg 时，给另一个结点禁掉的寄存器：第 k 位表示
 * 两者之差不能是 k - 7（见 lcra_add_node_interference），差的范围是 -7～7 */
static inline uint64_t
lcra_forbidden_by(nodearray_value constraint, unsigned reg)
{
   const uint64_t bits = constraint & BITFIELD_MASK(15);
   const int base = (int)reg - 7;

   return base >= 0 ? bits << base : bits >> -base;
}

/*
 * 结点 i 在现有的解之下不能用的寄存器，第 r 位为 1 表示 r 不能用。与对每个 r 调
 * lcra_test_linear 的结果相同：两者都看全部已有解的结点 j 的约束，r 不能用当且
 * 仅当某个 j 的约束有 r - solutions[j] + 7 这一位。i 自身不在自己的约束里。
 * 一次求出全部 64 个寄存器，约束是稠密数组的结点不必为每个寄存器各扫一遍。
 */
static uint64_t
lcra_forbidden(struct lcra_state *l, unsigned i)
{
   uint64_t forbidden = 0;

   if (nodearray_is_sparse(&l->linear[i])) {
      nodearray_sparse_foreach(&l->linear[i], elem) {
         const unsigned j = nodearray_sparse_key(elem);

         if (l->solutions[j] != ~0)
            forbidden |=
               lcra_forbidden_by(nodearray_sparse_value(elem), l->solutions[j]);
      }
   } else {
      const nodearray_value *row = l->linear[i].dense;

      for (unsigned j = 0; j < l->node_count; ++j) {
         if (row[j] && l->solutions[j] != ~0)
            forbidden |= lcra_forbidden_by(row[j], l->solutions[j]);
      }
   }

   return forbidden;
}

/*
 * 首次适配：按结点编号依次取亲和寄存器里第一个不冲突的。分配不成时 spill_node
 * 是这个结点，它的 solutions 是亲和寄存器里编号最大的一个（逐个试寄存器时最后
 * 试的那个）。
 */
static bool
lcra_solve(struct lcra_state *l)
{
   for (unsigned step = 0; step < l->node_count; ++step) {
      if (l->solutions[step] != ~0)
         continue;
      if (l->affinity[step] == 0)
         continue;

      const uint64_t usable = l->affinity[step] & ~lcra_forbidden(l, step);

      /* Out of registers - prepare to spill */
      if (!usable) {
         l->solutions[step] = util_last_bit64(l->affinity[step]) - 1;
         l->spill_node = step;
         return false;
      }

      l->solutions[step] = ffsll(usable) - 1;
   }

   return true;
}

/* Register spilling is implemented with a cost-benefit system. Costs are set
 * by the user. Benefits are calculated from the constraints. */

static unsigned
lcra_count_constraints(struct lcra_state *l, unsigned i)
{
   unsigned count = 0;
   nodearray *constraints = &l->linear[i];

   if (nodearray_is_sparse(constraints)) {
      nodearray_sparse_foreach(constraints, elem)
         count += util_bitcount(nodearray_sparse_value(elem));
   } else {
      nodearray_dense_foreach_64(constraints, elem)
         count += util_bitcount64(*elem);
   }

   return count;
}

/* Liveness analysis is a backwards-may dataflow analysis pass. Within a block,
 * we compute live_out from live_in. The intrablock pass is linear-time. It
 * returns whether progress was made. */

static void
bi_liveness_ins_update_ra(uint8_t *live, bi_instr *ins)
{
   /* live_in[s] = GEN[s] + (live_out[s] - KILL[s]) */

   bi_foreach_dest(ins, d) {
      live[ins->dest[d].value] &= ~bi_writemask(ins, d);
   }

   bi_foreach_ssa_src(ins, src) {
      unsigned count = bi_count_read_registers(ins, src);
      unsigned rmask = BITFIELD_MASK(count);

      live[ins->src[src].value] |= (rmask << ins->src[src].offset);
   }
}

static bool
liveness_block_update(bi_block *blk, unsigned temp_count)
{
   bool progress = false;

   /* live_out[s] = sum { p in succ[s] } ( live_in[p] ) */
   bi_foreach_successor(blk, succ) {
      for (unsigned i = 0; i < temp_count; ++i)
         blk->live_out[i] |= succ->live_in[i];
   }

   uint8_t *live = ralloc_array(blk, uint8_t, temp_count);
   memcpy(live, blk->live_out, temp_count);

   bi_foreach_instr_in_block_rev(blk, ins)
      bi_liveness_ins_update_ra(live, ins);

   /* To figure out progress, diff live_in */

   for (unsigned i = 0; (i < temp_count) && !progress; ++i)
      progress |= (blk->live_in[i] != live[i]);

   ralloc_free(blk->live_in);
   blk->live_in = live;

   return progress;
}

/* Globally, liveness analysis uses a fixed-point algorithm based on a
 * worklist. We initialize a work list with the exit block. We iterate the work
 * list to compute live_in from live_out for each block on the work list,
 * adding the predecessors of the block to the work list if we made progress.
 */

static void
bi_compute_liveness_ra(bi_context *ctx)
{
   u_worklist worklist;
   bi_worklist_init(ctx, &worklist);

   bi_foreach_block(ctx, block) {
      ralloc_free(block->live_in);
      ralloc_free(block->live_out);

      block->live_in = rzalloc_array(block, uint8_t, ctx->ssa_alloc);
      block->live_out = rzalloc_array(block, uint8_t, ctx->ssa_alloc);

      bi_worklist_push_tail(&worklist, block);
   }

   while (!u_worklist_is_empty(&worklist)) {
      /* Pop off in reverse order since liveness is backwards */
      bi_block *blk = bi_worklist_pop_tail(&worklist);

      /* Update liveness information. If we made progress, we need to
       * reprocess the predecessors
       */
      if (liveness_block_update(blk, ctx->ssa_alloc)) {
         bi_foreach_predecessor(blk, pred)
            bi_worklist_push_head(&worklist, *pred);
      }
   }

   u_worklist_fini(&worklist);
}

/* Construct an affinity mask such that the vector with `count` elements does
 * not intersect any of the registers in the bitset `clobber`. In other words,
 * an allocated register r needs to satisfy for each i < count: a + i != b.
 * Equivalently that's a != b - i, so we need a \ne { b - i : i < n }. For the
 * entire clobber set B, we need a \ne union b \in B { b - i : i < n }, where
 * that union is the desired clobber set. That may be written equivalently as
 * the union over i < n of (B - i), where subtraction is defined elementwise
 * and corresponds to a shift of the entire bitset.
 *
 * EVEN_BITS_MASK is an affinity mask for aligned register pairs. Interpreted
 * as a bit set, it is { x : 0 <= x < 64 if x is even }
 */

#define EVEN_BITS_MASK (0x5555555555555555ull)

static uint64_t
bi_make_affinity(uint64_t clobber, unsigned count, bool split_file)
{
   uint64_t clobbered = 0;

   for (unsigned i = 0; i < count; ++i)
      clobbered |= (clobber >> i);

   /* Don't allocate past the end of the register file */
   if (count > 1) {
      unsigned excess = count - 1;
      uint64_t mask = BITFIELD_MASK(excess);
      clobbered |= mask << (64 - excess);

      if (split_file)
         clobbered |= mask << (16 - excess);
   }

   /* Don't allocate the middle if we split out the middle */
   if (split_file)
      clobbered |= BITFIELD64_MASK(32) << 16;

   /* We can use a register iff it's not clobberred */
   return ~clobbered;
}

/*
 * 与 bi_liveness_ins_update_ra 相同地更新 live，另维护 live_set：live[i] 不为 0
 * 结点 i 在 live_set 里都有，live_set 里的结点 live[i] 可以是 0。
 */
static void
bi_liveness_ins_update_ra_set(uint8_t *live, BITSET_WORD *live_set,
                              bi_instr *ins)
{
   bi_foreach_dest(ins, d) {
      const unsigned node = ins->dest[d].value;

      live[node] &= ~bi_writemask(ins, d);
      if (!live[node])
         BITSET_CLEAR(live_set, node);
   }

   bi_foreach_ssa_src(ins, src) {
      const unsigned node = ins->src[src].value;
      const unsigned count = bi_count_read_registers(ins, src);
      const unsigned rmask = BITFIELD_MASK(count);

      live[node] |= (rmask << ins->src[src].offset);
      if (live[node])
         BITSET_SET(live_set, node);
   }
}

/*
 * 逐次溢出相邻两轮之间变了的结点：被溢出的结点、这一轮新造的结点（取回的临时
 * 值），以及要求源与目的同一个寄存器的指令（bi_is_tied）的源与目的，
 * bi_coalesce_tied 每一轮都在这些指令前插入拷贝。其余结点的定义与读都没有变。
 */
struct bi_ra_dirty {
   /* 下标是结点编号，大小是现在的结点数 */
   BITSET_WORD *set;

   /* 同一批结点，编号从小到大 */
   unsigned *list;
   unsigned count;

   /* 上一轮的结点数：编号不小于它的是新结点 */
   unsigned old_count;
};

/* 结点 i 要记干涉：全部记（dirty 为 NULL）或 i 变了 */
static inline bool
bi_ra_node_dirty(const struct bi_ra_dirty *dirty, unsigned i)
{
   return !dirty || BITSET_TEST(dirty->set, i);
}

/* 定义 node 的指令 ins（第 d 个目的）与 i 的干涉，i 在 ins 之后活着的分量是 r */
static void
bi_mark_def_interference(struct lcra_state *l, bi_instr *ins, unsigned d,
                         unsigned node, unsigned i, uint8_t r)
{
   /* Nodes only interfere if they occupy /different values/ at the same time
    * (Boissinot). In particular, sources of moves do not interfere with their
    * destinations. This enables a limited form of coalescing.
    */
   if (ins->op == BI_OPCODE_MOV_I32 && bi_is_ssa(ins->src[0]) &&
       i == ins->src[0].value) {

      r &= ~BITFIELD_BIT(ins->src[0].offset);
   }

   if (r)
      lcra_add_node_interference(l, node, bi_writemask(ins, d), i, r);
}

/*
 * 给一个块记干涉与亲和寄存器。live 是块出口处各结点活着的分量，走完是入口处的。
 *
 * dirty 为 NULL 时记全部结点：只在活着的结点之间记，按编号从小到大走 live_set，
 * 跳过的结点 live[i] 都是 0，逐个走全部结点时它们本来也不记，所以记下的约束与
 * 逐个走时相同。
 *
 * dirty 不为 NULL 时只记至少一端在 dirty 里的结点对，亲和寄存器也只改 dirty 里的
 * 结点：逐次溢出的下一轮在上一轮的干涉上增量更新，见 bi_reallocate_registers。
 * 约束是各处的贡献按位或起来的，与记的先后无关。
 *
 * pairs 为假时只求亲和寄存器、不记干涉（dirty 须为 NULL）干涉与寄存器堆的大小
 * 无关，按 32 个寄存器分配不成时，按 64 个的一次沿用已经记好的干涉。
 */
static void
bi_mark_interference(bi_block *block, struct lcra_state *l, uint8_t *live,
                     uint64_t preload_live, unsigned node_count, bool is_blend,
                     bool split_file, bool aligned_sr, bool pairs,
                     const struct bi_ra_dirty *dirty)
{
   BITSET_WORD *live_set = NULL;

   assert(pairs || !dirty);
   if (pairs && !dirty) {
      live_set = BITSET_CALLOC(node_count);

      for (unsigned i = 0; i < node_count; ++i) {
         if (live[i])
            BITSET_SET(live_set, i);
      }
   }

   bi_foreach_instr_in_block_rev(block, ins) {
      /* Mark all registers live after the instruction as
       * interfering with the destination */

      bi_foreach_dest(ins, d) {
         unsigned node = ins->dest[d].value;
         unsigned node_first = ins->dest[0].value;

         if (dirty && !BITSET_TEST(dirty->set, node)) {
            /* 定义的结点没有变：只补它与活着的 dirty 结点的干涉 */
            for (unsigned k = 0; k < dirty->count; ++k) {
               const unsigned i = dirty->list[k];

               if (live[i])
                  bi_mark_def_interference(l, ins, d, node, i, live[i]);
            }

            if (d == 1 && BITSET_TEST(dirty->set, node_first)) {
               lcra_add_node_interference(l, node, bi_writemask(ins, 1),
                                          node_first, bi_writemask(ins, 0));
            }

            continue;
         }

         /* Don't allocate to anything that's read later as a
          * preloaded register. The affinity is the intersection
          * of affinity masks for each write. Since writes have
          * offsets, but the affinity is for the whole node, we
          * need to offset the affinity opposite the write
          * offset, so we shift right. */
         unsigned count = bi_count_write_registers(ins, d);
         unsigned offset = ins->dest[d].offset;
         uint64_t affinity =
            bi_make_affinity(preload_live, count, split_file) >> offset;
         /* Valhall needs >= 64-bit staging writes to be pair-aligned */
         if (aligned_sr && (count >= 2 || offset))
            affinity &= EVEN_BITS_MASK;

         l->affinity[node] &= affinity;

         if (!pairs)
            continue;

         if (live_set) {
            unsigned i;
            BITSET_FOREACH_SET(i, live_set, node_count)
               bi_mark_def_interference(l, ins, d, node, i, live[i]);
         } else {
            /* 定义的结点变了，它在 dirty 结点之外的干涉也要重记。这样的定义
             * 每轮只有几处，逐个看全部结点 */
            for (unsigned i = 0; i < node_count; ++i) {
               if (live[i])
                  bi_mark_def_interference(l, ins, d, node, i, live[i]);
            }
         }

         if (d == 1) {
            lcra_add_node_interference(l, node, bi_writemask(ins, 1),
                                       node_first, bi_writemask(ins, 0));
         }
      }

      /* MMUL 的结果不能写进乘法的操作数 A、B 的寄存器，累加数 C 可以复用。 */
      if (ins->op == BI_OPCODE_MMUL_F32 ||
          ins->op == BI_OPCODE_MMUL_V2F16 ||
          ins->op == BI_OPCODE_MMUL_V4S8 ||
          ins->op == BI_OPCODE_MMUL_V4U8) {
         const unsigned dnode = ins->dest[0].value;
         const unsigned dmask = bi_writemask(ins, 0);

         for (unsigned s = 0; s < 2; ++s) {
            if (bi_is_ssa(ins->src[s]))
               lcra_add_node_interference(l, dnode, dmask, ins->src[s].value,
                                          dmask);
         }
      }

      /* Valhall needs >= 64-bit reads to be pair-aligned */
      if (aligned_sr) {
         bi_foreach_ssa_src(ins, s) {
            if (bi_count_read_registers(ins, s) >= 2 &&
                bi_ra_node_dirty(dirty, ins->src[s].value))
               l->affinity[ins->src[s].value] &= EVEN_BITS_MASK;
         }
      }

      if (!is_blend && ins->op == BI_OPCODE_BLEND) {
         /* Blend shaders might clobber r0-r15, r48. */
         uint64_t clobber = BITFIELD64_MASK(16) | BITFIELD64_BIT(48);

         for (unsigned i = 0; i < node_count; ++i) {
            if (live[i] && bi_ra_node_dirty(dirty, i))
               l->affinity[i] &= ~clobber;
         }
      }

      /* Update live_in */
      preload_live = bi_postra_liveness_ins(preload_live, ins);
      if (live_set)
         bi_liveness_ins_update_ra_set(live, live_set, ins);
      else
         bi_liveness_ins_update_ra(live, ins);
   }

   block->reg_live_in = preload_live;
   free(live_set);
}

/* 给各块记干涉与亲和寄存器，pairs 与 dirty 的含义见 bi_mark_interference。块的
 * live_out 与 reg_live_out 要已经求好 */
static void
bi_mark_all_interference(bi_context *ctx, struct lcra_state *l, bool full_regs,
                         bool pairs, const struct bi_ra_dirty *dirty)
{
   bi_foreach_block_rev(ctx, blk) {
      uint8_t *live = mem_dup(blk->live_out, ctx->ssa_alloc);

      bi_mark_interference(blk, l, live, blk->reg_live_out, ctx->ssa_alloc,
                           ctx->inputs->is_blend, !full_regs, ctx->arch >= 9,
                           pairs, dirty);

      free(live);
   }
}

/* Blend shaders are restricted to R0-R15. Other shaders at full occupancy also
 * can access R48-R63. At half occupancy they can access the whole file. */
static uint64_t
bi_default_affinity(bi_context *ctx, bool full_regs)
{
   uint64_t default_affinity =
      ctx->inputs->is_blend ? BITFIELD64_MASK(16)
      : full_regs           ? BITFIELD64_MASK(64)
                  : (BITFIELD64_MASK(16) | (BITFIELD64_MASK(16) << 48));

   /* To test spilling, mimic a small register file */
   if (bifrost_debug & BIFROST_DBG_SPILL && !ctx->inputs->is_blend && (bifrost_debug & BIFROST_DBG_NOSSARA))
      default_affinity &= BITFIELD64_MASK(48) << 8;

   return default_affinity;
}

/*
 * 各目的的亲和寄存器先设成整个寄存器堆（其后记干涉时再收窄），定死寄存器的结点
 * 写进 solutions。dirty 不为 NULL 时只设 dirty 里的结点的亲和寄存器，solutions
 * 照样全部设。
 */
static void
bi_init_registers(bi_context *ctx, struct lcra_state *l, bool full_regs,
                  const struct bi_ra_dirty *dirty)
{
   const uint64_t default_affinity = bi_default_affinity(ctx, full_regs);

   bi_foreach_instr_global(ctx, ins) {
      bi_foreach_dest(ins, d) {
         if (bi_ra_node_dirty(dirty, ins->dest[d].value))
            l->affinity[ins->dest[d].value] = default_affinity;
      }

      /* Blend shaders expect the src colour to be in r0-r3 */
      if (ins->op == BI_OPCODE_BLEND && !ctx->inputs->is_blend) {
         assert(bi_is_ssa(ins->src[0]));
         l->solutions[ins->src[0].value] = 0;

         /* Dual source blend input in r4-r7 */
         if (bi_is_ssa(ins->src[4]))
            l->solutions[ins->src[4].value] = 4;

         /* Writes to R48 */
         if (!bi_is_null(ins->dest[0]))
            l->solutions[ins->dest[0].value] = 48;
      }

      /* Coverage mask writes stay in R60 */
      if ((ins->op == BI_OPCODE_ATEST || ins->op == BI_OPCODE_ZS_EMIT) &&
          !bi_is_null(ins->dest[0])) {
         l->solutions[ins->dest[0].value] = 60;
      }

      /* Experimentally, it seems coverage masks inputs to ATEST must
       * be in R60. Otherwise coverage mask writes do not work with
       * early-ZS with pixel-frequency-shading (this combination of
       * settings is legal if depth/stencil writes are disabled).
       * Allowing a FAU index also seems to work on Valhall, at least.
       */
      if (ins->op == BI_OPCODE_ATEST) {
         assert(bi_is_ssa(ins->src[0]) || ins->src[0].type == BI_INDEX_FAU);
         if (bi_is_ssa(ins->src[0]))
            l->solutions[ins->src[0].value] = 60;
      }
   }
}

/* 干涉记好之后：把从寄存器拷来的结点并到那个寄存器上，再首次适配 */
static bool
bi_solve_registers(bi_context *ctx, struct lcra_state *l)
{
   /* Coalesce register moves if we're allowed. We need to be careful due
    * to the restricted affinity induced by the blend shader ABI.
    */
   bi_foreach_instr_global(ctx, I) {
      if (I->op != BI_OPCODE_MOV_I32)
         continue;
      if (I->src[0].type != BI_INDEX_REGISTER)
         continue;

      unsigned reg = I->src[0].value;
      unsigned node = I->dest[0].value;

      if (l->solutions[node] != ~0)
         continue;

      uint64_t affinity = l->affinity[node];

      if (ctx->inputs->is_blend) {
         /* We're allowed to coalesce the moves to these */
         affinity |= BITFIELD64_BIT(48);
         affinity |= BITFIELD64_BIT(60);
      }

      /* Try to coalesce */
      if (affinity & BITFIELD64_BIT(reg)) {
         l->solutions[node] = reg;

         if (!lcra_test_linear(l, l->solutions, node))
            l->solutions[node] = ~0;
      }
   }

   return lcra_solve(l);
}

static struct lcra_state *
bi_allocate_registers(bi_context *ctx, bool *success, bool full_regs)
{
   struct lcra_state *l = lcra_alloc_equations(ctx->ssa_alloc);

   bi_init_registers(ctx, l, full_regs, NULL);
   bi_compute_liveness_ra(ctx);
   bi_postra_liveness(ctx);
   bi_mark_all_interference(ctx, l, full_regs, true, NULL);

   *success = bi_solve_registers(ctx, l);
   return l;
}

/*
 * 按 32 个寄存器分配不成之后，对同一个程序按 64 个再分配一次，结果与
 * bi_allocate_registers(ctx, success, true) 相同：干涉只取决于程序与活跃性，
 * 沿用 l 里记好的；亲和寄存器与解随寄存器堆变，从头求。各块的活跃性仍是 l 求的
 * 那一份。
 */
static bool
bi_reallocate_full_regs(bi_context *ctx, struct lcra_state *l)
{
   memset(l->affinity, 0, sizeof(l->affinity[0]) * l->node_count);
   memset(l->solutions, ~0, sizeof(l->solutions[0]) * l->node_count);
   bi_init_registers(ctx, l, true, NULL);
   bi_mark_all_interference(ctx, l, true, false, NULL);
   return bi_solve_registers(ctx, l);
}

/* ---- 逐次溢出各轮之间的增量更新 ---- */

/* 把 l 的结点数扩到 count：新结点没有约束、亲和寄存器为 0；稠密的约束数组也
 * 扩到 count 项，新结点的位置是 0 */
static void
lcra_grow(struct lcra_state *l, unsigned count)
{
   const unsigned old = l->node_count;

   if (count == old)
      return;

   assert(count > old);
   l->linear = realloc(l->linear, sizeof(l->linear[0]) * count);
   l->affinity = realloc(l->affinity, sizeof(l->affinity[0]) * count);
   l->solutions = realloc(l->solutions, sizeof(l->solutions[0]) * count);
   memset(l->linear + old, 0, sizeof(l->linear[0]) * (count - old));
   memset(l->affinity + old, 0, sizeof(l->affinity[0]) * (count - old));

   for (unsigned i = 0; i < old; ++i) {
      nodearray *a = &l->linear[i];

      if (nodearray_is_sparse(a))
         continue;

      /* 稠密数组按 NODEARRAY_DENSE_ALIGN(size) 项分配，多出的几项是 0 */
      const unsigned have = NODEARRAY_DENSE_ALIGN(a->size);
      const unsigned want = NODEARRAY_DENSE_ALIGN(count);

      a->dense = realloc(a->dense, sizeof(nodearray_value) * want);
      memset(a->dense + have, 0, sizeof(nodearray_value) * (want - have));
      a->size = count;
   }

   l->node_count = count;
}

/* 把结点 j 的约束里与 i 的一项置 0。稀疏数组里留下取值为 0 的一项：读约束的
 * 各处（lcra_test_linear、lcra_count_constraints、lcra_forbidden、
 * bi_pick_spill_node）对取值为 0 的项都不起作用 */
static void
lcra_clear_pair(struct lcra_state *l, unsigned j, unsigned i)
{
   nodearray *a = &l->linear[j];

   if (!nodearray_is_sparse(a)) {
      a->dense[i] = 0;
      return;
   }

   if (!a->size)
      return;

   nodearray_sparse *elem;
   nodearray_sparse_search(a, i, &elem);
   if (nodearray_sparse_key(elem) == i)
      *elem &= ~(nodearray_sparse)NODEARRAY_MAX_VALUE;
}

/* 去掉 dirty 里的旧结点的全部约束，两个方向都去 */
static void
lcra_clear_dirty(struct lcra_state *l, const struct bi_ra_dirty *dirty)
{
   for (unsigned k = 0; k < dirty->count; ++k) {
      const unsigned i = dirty->list[k];
      nodearray *a = &l->linear[i];

      if (i >= dirty->old_count)
         break;

      if (nodearray_is_sparse(a)) {
         nodearray_sparse_foreach(a, elem)
            lcra_clear_pair(l, nodearray_sparse_key(elem), i);
      } else {
         for (unsigned j = 0; j < a->size; ++j) {
            if (a->dense[j])
               lcra_clear_pair(l, j, i);
         }
      }

      nodearray_reset(a);
   }
}

/*
 * 只重求 dirty 里的结点的活跃性（各块的 live_in、live_out），其余结点的留用上一
 * 轮的。活跃性逐个结点独立：一个结点的取值只由它自己的定义与读决定，不是 dirty
 * 结点定义与读都没有变，控制流图也没有变，上一轮求出的最小不动点仍是这一轮的。
 * dirty 里的结点从 0用与 bi_compute_liveness_ra 相同的传递函数迭代到不动点。
 */
static void
bi_update_liveness_ra(bi_context *ctx, const struct bi_ra_dirty *dirty)
{
   const unsigned count = ctx->ssa_alloc, nd = dirty->count;
   const unsigned nb = ctx->num_blocks;
   int *slot = malloc(sizeof(int) * count);
   uint8_t *in = calloc((size_t)nb * nd, 1);
   uint8_t *out = calloc((size_t)nb * nd, 1);
   uint8_t *live = malloc(MAX2(nd, 1));

   memset(slot, -1, sizeof(int) * count);
   for (unsigned k = 0; k < nd; ++k)
      slot[dirty->list[k]] = k;

   u_worklist worklist;
   bi_worklist_init(ctx, &worklist);

   bi_foreach_block(ctx, block)
      bi_worklist_push_tail(&worklist, block);

   while (!u_worklist_is_empty(&worklist)) {
      bi_block *blk = bi_worklist_pop_tail(&worklist);
      uint8_t *blk_out = out + (size_t)blk->index * nd;
      uint8_t *blk_in = in + (size_t)blk->index * nd;

      bi_foreach_successor(blk, succ) {
         const uint8_t *succ_in = in + (size_t)succ->index * nd;

         for (unsigned k = 0; k < nd; ++k)
            blk_out[k] |= succ_in[k];
      }

      memcpy(live, blk_out, nd);

      /* 与 bi_liveness_ins_update_ra 相同，只算 dirty 里的结点 */
      bi_foreach_instr_in_block_rev(blk, ins) {
         bi_foreach_dest(ins, d) {
            const int s = slot[ins->dest[d].value];

            if (s >= 0)
               live[s] &= ~bi_writemask(ins, d);
         }

         bi_foreach_ssa_src(ins, src) {
            const int s = slot[ins->src[src].value];

            if (s >= 0) {
               const unsigned rmask =
                  BITFIELD_MASK(bi_count_read_registers(ins, src));

               live[s] |= (rmask << ins->src[src].offset);
            }
         }
      }

      if (memcmp(blk_in, live, nd) != 0) {
         memcpy(blk_in, live, nd);

         bi_foreach_predecessor(blk, pred)
            bi_worklist_push_head(&worklist, *pred);
      }
   }

   u_worklist_fini(&worklist);

   bi_foreach_block(ctx, block) {
      const size_t base = (size_t)block->index * nd;

      block->live_in = rerzalloc(block, block->live_in, uint8_t,
                                 dirty->old_count, count);
      block->live_out = rerzalloc(block, block->live_out, uint8_t,
                                  dirty->old_count, count);

      for (unsigned k = 0; k < nd; ++k) {
         block->live_in[dirty->list[k]] = in[base + k];
         block->live_out[dirty->list[k]] = out[base + k];
      }
   }

   free(live);
   free(out);
   free(in);
   free(slot);
}

/*
 * 逐次溢出的下一轮：在上一轮的 l 上增量更新干涉与亲和寄存器，再分配一次，结果与
 * 对现在的程序调 bi_allocate_registers(ctx, success, true) 相同。
 *
 * 干涉的约束是每条定义处的贡献按位或起来的：定义结点 a 的指令处，a 与之后活着的
 * 每个结点 b 各有一份贡献，取决于这条指令与 b 活着的分量。两端都不在 dirty 里的
 * 结点对，定义它们的指令没有变（新插入的指令只定义 dirty 里的结点），它们在各处
 * 活着的分量也没有变（见 bi_update_liveness_ra），约束因此不变；寄存器号的约束
 * （preload 的活跃性）只看寄存器操作数，新插入的指令没有。所以先去掉 dirty 里的
 * 结点的全部约束，再只补至少一端在 dirty 里的结点对。亲和寄存器同理，只重求
 * dirty 里的结点的。solutions 每轮从头求。
 */
static bool
bi_reallocate_registers(bi_context *ctx, struct lcra_state *l,
                        const struct bi_ra_dirty *dirty)
{
   lcra_grow(l, ctx->ssa_alloc);
   lcra_clear_dirty(l, dirty);

   memset(l->solutions, ~0, sizeof(l->solutions[0]) * l->node_count);
   for (unsigned k = 0; k < dirty->count; ++k)
      l->affinity[dirty->list[k]] = 0;

   bi_init_registers(ctx, l, true, dirty);
   bi_update_liveness_ra(ctx, dirty);
   bi_postra_liveness(ctx);
   bi_mark_all_interference(ctx, l, true, true, dirty);

   return bi_solve_registers(ctx, l);
}

static bi_index
bi_reg_from_index(bi_context *ctx, struct lcra_state *l, bi_index index)
{
   /* Offsets can only be applied when we register allocated an index, or
    * alternatively for FAU's encoding */

   ASSERTED bool is_offset = (index.offset > 0) && (index.type != BI_INDEX_FAU);

   /* Did we run RA for this index at all */
   if (!bi_is_ssa(index)) {
      assert(!is_offset);
      return index;
   }

   /* LCRA didn't bother solving this index (how lazy!) */
   signed solution = l->solutions[index.value];
   if (solution < 0) {
      assert(0 && "no solution for index");
      return index;
   }

   /* todo: do we want to compose with the subword swizzle? */
   bi_index new_index = bi_register(solution + index.offset);
   new_index.swizzle = index.swizzle;
   new_index.abs = index.abs;
   new_index.neg = index.neg;
   return new_index;
}

/* Dual texture instructions write to two sets of staging registers, modeled as
 * two destinations in the IR. The first set is communicated with the usual
 * staging register mechanism. The second set is encoded in the texture
 * operation descriptor. This is quite unusual, and requires the following late
 * fixup.
 */
static void
bi_fixup_dual_tex_register(bi_instr *I)
{
   assert(I->dest[1].type == BI_INDEX_REGISTER);
   assert(I->src[3].type == BI_INDEX_CONSTANT);

   struct bifrost_dual_texture_operation desc = {
      .secondary_register = I->dest[1].value,
   };

   I->src[3].value |= bi_dual_tex_as_u32(desc);
}

static void
bi_install_registers(bi_context *ctx, struct lcra_state *l)
{
   bi_foreach_instr_global(ctx, ins) {
      bi_foreach_dest(ins, d)
         ins->dest[d] = bi_reg_from_index(ctx, l, ins->dest[d]);

      bi_foreach_src(ins, s)
         ins->src[s] = bi_reg_from_index(ctx, l, ins->src[s]);

      if (ins->op == BI_OPCODE_TEXC_DUAL)
         bi_fixup_dual_tex_register(ins);
   }
}

static void
bi_rewrite_index_src_single(bi_instr *ins, bi_index old, bi_index new)
{
   bi_foreach_src(ins, i) {
      if (bi_is_equiv(ins->src[i], old)) {
         ins->src[i].type = new.type;
         ins->src[i].value = new.value;
      }
   }
}

/*
 * 一条线程栈访存的代价：循环外计 10，每多一层循环多计 10。溢出代价的统计与选
 * 溢出对象时的加权都用这一个口径。
 */
static inline uint32_t
bi_tl_access_cost(uint32_t loop_depth)
{
   return 10 * (loop_depth + 1);
}

/*
 * 分配失败之后选溢出对象的规则。两种规则各有胜负，bi_register_allocate 两种都
 * 做一遍，留下溢出代价小的一遍。
 */
enum bi_spill_rule {
   /* 与失败结点冲突的结点里约束最多的一个 */
   BI_SPILL_RULE_CONSTRAINTS,

   /* "约束数 ÷ 溢出它新增的线程栈访存代价"最大的一个，候选是失败结点自身与
    * 同它冲突、已经分到寄存器的结点 */
   BI_SPILL_RULE_COST_WEIGHTED,
};

/* 选溢出对象时哪些结点可以选、各自的代价 */
struct bi_spill_candidates {
   /* 不能溢出的结点，见 bi_spill_register 的前提 */
   BITSET_WORD *no_spill;

   /* 溢出每个结点新增的线程栈访存代价；为 NULL 时各结点的代价相同 */
   uint32_t *costs;

   /* 只选已经分到寄存器的结点 */
   bool assigned_only;
};

struct bi_spill_choice {
   signed node;
   uint64_t benefit;
   uint64_t cost;
};

/*
 * 结点 i 的"收益 ÷ 代价"大于目前最好的就换上，相等时留先遇到的。收益是它的约束
 * 数。两个比值交叉相乘来比，只用整数：电脑上的重放与开发板的驱动要选出同一个
 * 结点。
 */
static void
bi_consider_spill_node(struct lcra_state *l,
                       const struct bi_spill_candidates *cand, unsigned i,
                       struct bi_spill_choice *best)
{
   if (BITSET_TEST(cand->no_spill, i))
      return;

   const uint64_t benefit = lcra_count_constraints(l, i);
   const uint64_t cost = cand->costs ? MAX2(cand->costs[i], 1) : 1;

   if (benefit * best->cost > best->benefit * cost) {
      best->node = i;
      best->benefit = benefit;
      best->cost = cost;
   }
}

/*
 * 在与失败结点冲突的结点里选一个。consider_failing 为真时失败结点自身也是
 * 候选，并且排在最前。没有可选的结点时返回 -1。
 */
static signed
bi_pick_spill_node(struct lcra_state *l,
                   const struct bi_spill_candidates *cand, bool consider_failing)
{
   struct bi_spill_choice best = {.node = -1, .benefit = 0, .cost = 1};

   if (consider_failing)
      bi_consider_spill_node(l, cand, l->spill_node, &best);

   /* Only spill nodes that interfere with the node failing
    * register allocation. It's pointless to spill anything else */
   if (nodearray_is_sparse(&l->linear[l->spill_node])) {
      nodearray_sparse_foreach(&l->linear[l->spill_node], elem) {
         const unsigned i = nodearray_sparse_key(elem);

         if (!nodearray_sparse_value(elem))
            continue;

         if (cand->assigned_only && l->solutions[i] == ~0)
            continue;

         bi_consider_spill_node(l, cand, i, &best);
      }
   } else {
      nodearray_value *row = l->linear[l->spill_node].dense;

      for (unsigned i = 0; i < l->node_count; ++i) {
         if (!row[i])
            continue;

         if (cand->assigned_only && l->solutions[i] == ~0)
            continue;

         bi_consider_spill_node(l, cand, i, &best);
      }
   }

   return best.node;
}

/*
 * If register allocation fails, find the best spill node
 *
 * depths 是 bi_calc_block_loop_depths 的结果。
 *
 * BI_SPILL_RULE_COST_WEIGHTED 的依据：
 *
 * - 代价。bi_spill_register 在结点的每次写之后存一次、每条读它的指令之前取
 *   一次，所以溢出一个结点新增的代价是它每次写、每条读它的指令所在块的
 *   bi_tl_access_cost 之和。循环外定义、循环之后才用的值代价最小，循环里反复
 *   读写的值代价大。
 * - 候选只取已经分到寄存器的结点。lcra_solve 按结点编号依次分配，失败时编号
 *   在失败结点之后的结点还没有分到寄存器，失败结点要的寄存器不是它们占着的：
 *   溢出它们多出访存，却不能让失败结点分配成功。
 * - 失败结点自身也是候选：它的代价小而约束多时，溢出它比溢出挡住它的结点
 *   划算。
 */
static signed
bi_choose_spill_node(bi_context *ctx, struct lcra_state *l,
                     enum bi_spill_rule rule, const uint32_t *depths)
{
   const bool weighted = rule == BI_SPILL_RULE_COST_WEIGHTED;
   struct bi_spill_candidates cand = {
      .no_spill = BITSET_CALLOC(l->node_count),
      .costs = weighted ? calloc(l->node_count, sizeof(uint32_t)) : NULL,
      .assigned_only = weighted,
   };

   bi_foreach_block(ctx, block) {
      const uint32_t cost = bi_tl_access_cost(depths[block->index]);

      bi_foreach_instr_in_block(block, ins) {
         bi_foreach_dest(ins, d) {
            /* Pick a node satisfying bi_spill_register's preconditions.
             *
             * Don't allow spilling coverage mask writes because the
             * register preload logic assumes it will stay in R60.
             * This could be optimized.
             */
            if (ins->no_spill || ins->op == BI_OPCODE_ATEST ||
                ins->op == BI_OPCODE_ZS_EMIT ||
                (ins->op == BI_OPCODE_MOV_I32 &&
                 ins->src[0].type == BI_INDEX_REGISTER &&
                 ins->src[0].value == 60)) {
               BITSET_SET(cand.no_spill, ins->dest[d].value);
            }

            if (weighted)
               cand.costs[ins->dest[d].value] += cost;
         }

         if (!weighted)
            continue;

         /* 一条指令几次读同一个结点，只取回一次 */
         bi_foreach_ssa_src(ins, s) {
            bool seen = false;

            for (unsigned t = 0; t < s; ++t)
               seen |= bi_is_equiv(ins->src[t], ins->src[s]);

            if (!seen)
               cand.costs[ins->src[s].value] += cost;
         }
      }
   }

   signed node = bi_pick_spill_node(l, &cand, weighted);

   /* 已经分到寄存器的冲突结点都不能溢出时，退回到在全部冲突结点里选 */
   if (node < 0 && cand.assigned_only) {
      cand.assigned_only = false;
      node = bi_pick_spill_node(l, &cand, weighted);
   }

   free(cand.costs);
   free(cand.no_spill);
   return node;
}

static unsigned
bi_count_read_index(bi_instr *I, bi_index index)
{
   unsigned max = 0;

   bi_foreach_src(I, s) {
      if (bi_is_equiv(I->src[s], index)) {
         unsigned count = bi_count_read_registers(I, s);
         max = MAX2(max, count + I->src[s].offset);
      }
   }

   return max;
}

/*
 * Wrappers to emit loads/stores to thread-local storage in an appropriate way
 * for the target, so the spill/fill code becomes architecture-independent.
 */

/* Valhall LOAD/STORE 的偏移立即数是 16 位有符号整数，非负区间为 [0, 0x7fff] */
#define BI_VALHALL_TL_IMM_MAX 0x7fffu

/*
 * 每线程 TLS 字节数上限（2 GiB）LOCAL_STORAGE.TLS Size 是 5 位 log2 字段，
 * 驱动按 uint32_t 对 16 字节对齐后取 2 的幂，超过 2^31 会回绕；同时保证
 * offset + 访存字节数不回绕 32 位。
 */
#define BI_VALHALL_TL_MAX_SIZE (1u << 31)

/* 着色器在日志里的名字 */
static const char *
bi_shader_name(const bi_context *ctx)
{
   return ctx->nir && ctx->nir->info.name ? ctx->nir->info.name : "(unnamed)";
}

static bi_index
bi_tls_ptr(bool hi)
{
   return bi_fau(BIR_FAU_TLS_PTR, hi);
}

/*
 * 核对 Valhall 线程栈访存的偏移在可表示范围之内。发布构建里没有 assert，
 * 超界时必须写出原因并中止编译，不能悄悄把偏移折成负数或回绕。
 */
static void
bi_check_valhall_tl_offset(const bi_context *ctx, unsigned offset,
                           unsigned bits)
{
   const unsigned bytes = bits / 8;

   if (bytes == 0 || (bits % 8) != 0 ||
       offset > BI_VALHALL_TL_MAX_SIZE - bytes) {
      mesa_loge("bifrost: %s %s: Valhall thread-local spill offset 0x%x "
                "(%u bytes) exceeds representable limit 0x%x",
                _mesa_shader_stage_to_string(ctx->stage), bi_shader_name(ctx),
                offset, bytes, BI_VALHALL_TL_MAX_SIZE);
      abort();
   }
}

/*
 * Valhall 64 位段基址（tls_ptr / wls_ptr）加 32 位无符号偏移（带 64 位进位）
 *   1. lo    = IADD_IMM.i32 base.w0, #imm   （offset 为常量）
 *            | IADD.u32     base.w0, offset （offset 为非常量）
 *   2. carry = ICMP_OR.u32.lt.i1 lo, base.w0, 0x0   (无符号回绕即 lo < base.w0)
 *   3. hi    = IADD.u32 base.w1, carry
 *
 * 后端不启用 IADD.u64（valhall.c.py 跳过、bi_opcodes.h 未生成、va_pack 也不支持
 * 64 位整数 ALU），TLS 池（与 WLS 池）可能跨 4 GiB 边界，低字加偏移必须把无符号
 * 进位加到高字，不能原样拷贝 base.w1。本函数由 bi_handle_segment（TLS / WLS
 * 非常量或大常量段地址）与 bi_valhall_tl_addr（>= 0x8000 溢出路径）共用：
 *   - paired 为假（SSA 阶段：bi_handle_segment 与 bi_spill_ssa）lo/carry/hi 用
 *     三个独立 SSA 临时值，保持合法 SSA 供优化、bi_repair_ssa 与
 *     va_lower_split_64bit 处理，随后的 bi_lower_vector 在单用途且紧邻 COLLECT 时
 *     原地融合回 1 对寄存器、消除多余 MOV。
 *   - paired 为真（va_lower_split_64bit 之后：bi_out_of_ssa 与 LCRA 逐次溢出）
 *     直接复用同一个 2 字临时值的 offset 0 与 1（carry 暂存进 offset 1 再原地加
 *     base.w1），仅占 1 对偶数对齐寄存器，满足 Valhall 64 位地址寄存器对要求。
 */
void
bi_valhall_add_seg_addr(bi_builder *b, enum bir_fau fau, bi_index offset,
                        bool paired, bool no_spill, bi_index *addr_lo,
                        bi_index *addr_hi)
{
   assert(fau == BIR_FAU_TLS_PTR || fau == BIR_FAU_WLS_PTR);

   const bi_index base_lo = bi_fau(fau, false);
   const bi_index base_hi = bi_fau(fau, true);
   const bi_index zero = bi_fau(BIR_FAU_IMMEDIATE | 0, false);

   bi_index lo, carry, hi;
   if (paired) {
      bi_index addr = bi_temp(b->shader);
      lo = addr;
      hi = addr;
      hi.offset = 1;
      carry = hi;
   } else {
      lo = bi_temp(b->shader);
      carry = bi_temp(b->shader);
      hi = bi_temp(b->shader);
   }

   bi_instr *i_lo;
   if (offset.type == BI_INDEX_CONSTANT)
      i_lo = bi_iadd_imm_i32_to(b, lo, base_lo, offset.value);
   else
      i_lo = bi_iadd_u32_to(b, lo, base_lo, offset, false);

   bi_instr *i_carry = bi_icmp_or_u32_to(b, carry, lo, base_lo, zero,
                                         BI_CMPF_LT, BI_RESULT_TYPE_I1);
   bi_instr *i_hi = bi_iadd_u32_to(b, hi, base_hi, carry, false);

   if (no_spill) {
      i_lo->no_spill = true;
      i_carry->no_spill = true;
      i_hi->no_spill = true;
   }

   *addr_lo = lo;
   *addr_hi = hi;
}

/*
 * Valhall 线程栈访存的 64 位地址与立即数偏移：
 * - offset <= 0x7fff：快路径，直接用 FAU tls_ptr 与 16 位有符号立即数偏移（硬件
 *   按 64 位加，零额外开销）。
 * - offset >= 0x8000：调 bi_valhall_add_seg_addr 发出 3 指令带进位序列，访存
 *   byte_offset 置 0，全部标 no_spill。
 */
static void
bi_valhall_tl_addr(bi_builder *b, unsigned offset, unsigned bits, bool paired,
                   bi_index *addr_lo, bi_index *addr_hi, int32_t *byte_offset)
{
   bi_check_valhall_tl_offset(b->shader, offset, bits);

   if (offset <= BI_VALHALL_TL_IMM_MAX) {
      *addr_lo = bi_tls_ptr(false);
      *addr_hi = bi_tls_ptr(true);
      *byte_offset = (int32_t)offset;
      return;
   }

   bi_valhall_add_seg_addr(b, BIR_FAU_TLS_PTR, bi_imm_u32(offset), paired, true,
                           addr_lo, addr_hi);
   *byte_offset = 0;
}

/* origin 记在指令上，溢出统计按它把线程栈访存归到各个来源 */
static bi_instr *
bi_load_tl_impl(bi_builder *b, unsigned bits, bi_index dst, unsigned offset,
                enum bi_tl_origin origin, bool paired)
{
   bi_instr *I;

   if (b->shader->arch >= 9) {
      bi_index addr_lo, addr_hi;
      int32_t byte_offset;

      bi_valhall_tl_addr(b, offset, bits, paired, &addr_lo, &addr_hi,
                         &byte_offset);
      I = bi_load_to(b, bits, dst, addr_lo, addr_hi, BI_SEG_TL, byte_offset);
   } else {
      I = bi_load_to(b, bits, dst, bi_imm_u32(offset), bi_zero(), BI_SEG_TL, 0);
   }

   I->tl_origin = origin;
   return I;
}

static bi_instr *
bi_store_tl_impl(bi_builder *b, unsigned bits, bi_index src, unsigned offset,
                 enum bi_tl_origin origin, bool paired)
{
   bi_instr *I;

   if (b->shader->arch >= 9) {
      bi_index addr_lo, addr_hi;
      int32_t byte_offset;

      bi_valhall_tl_addr(b, offset, bits, paired, &addr_lo, &addr_hi,
                         &byte_offset);
      I = bi_store(b, bits, src, addr_lo, addr_hi, BI_SEG_TL, byte_offset);
   } else {
      I = bi_store(b, bits, src, bi_imm_u32(offset), bi_zero(), BI_SEG_TL, 0);
   }

   I->tl_origin = origin;
   return I;
}

bi_instr *
bi_load_tl(bi_builder *b, unsigned bits, bi_index dst, unsigned offset,
           enum bi_tl_origin origin)
{
   return bi_load_tl_impl(b, bits, dst, offset, origin, false);
}

bi_instr *
bi_store_tl(bi_builder *b, unsigned bits, bi_index src, unsigned offset,
            enum bi_tl_origin origin)
{
   return bi_store_tl_impl(b, bits, src, offset, origin, false);
}

static void
bi_compute_reg_alignment(bi_context *ctx)
{
   unsigned idx;
   unsigned count;
   ctx->reg_alignment = rzalloc_array(ctx, uint8_t, ctx->ssa_alloc);
   bi_foreach_instr_global(ctx, I) {
      bi_foreach_ssa_dest(I, d) {
         idx = I->dest[d].value;
         count = bi_count_write_registers(I, d);
         if (count == 3) count = 4;
         assert(idx < ctx->ssa_alloc);
         ctx->reg_alignment[idx] = MAX2(count*4, ctx->reg_alignment[idx]);
      }
      bi_foreach_ssa_src(I, s) {
         idx = I->src[s].value;
         count = bi_count_read_index(I, I->src[s]);
         if (count == 3) count = 4;
         assert(idx < ctx->ssa_alloc);
         ctx->reg_alignment[idx] = MAX2(count*4, ctx->reg_alignment[idx]);
      }
   }
}

/* Once we've chosen a spill node, spill it and return new (aligned) offset */

static unsigned
bi_spill_register(bi_context *ctx, bi_index index, uint32_t offset,
                  bi_index spill_point)
{
   bi_builder b = {.shader = ctx};
   unsigned alignment = 4;
   unsigned channels = 0;

   /* first figure out the alignment we will need, based on the
    * maximum count we see
    */
   if (ctx->arch >= 9) {
      if (!ctx->reg_alignment)
         bi_compute_reg_alignment(ctx);
      assert(index.value < ctx->ssa_alloc);
      alignment = ctx->reg_alignment[index.value];
      if (offset > BI_VALHALL_TL_MAX_SIZE - alignment)
         bi_check_valhall_tl_offset(ctx, offset, alignment * 8);
   }
   offset = ALIGN_POT(offset, alignment);

   /* Spill after every store, fill before every load */
   bi_foreach_block(ctx, block) {
      bool fill = true;
      bool found_spill_point = false;
      /* 本块里已经取回过 index、其后还没有再写它：只用于统计 */
      bool filled_in_block = false;
      bi_foreach_instr_in_block_safe(block, I) {
         bool writes_index = false;

         bi_foreach_dest(I, d) {
            if (bi_is_equiv(I->dest[d], spill_point)) {
               found_spill_point = true;
               fill = true;
            }
            if (!bi_is_equiv(I->dest[d], index))
               continue;

            writes_index = true;

            unsigned count = bi_count_write_registers(I, d);
            unsigned extra = I->dest[d].offset;

            channels = MAX2(channels, extra + count);
            I->no_spill = true;

            if (channels == extra + count) {
               b.cursor = bi_after_instr(I);
               bi_store_tl_impl(&b, channels * 32, index, offset,
                                BI_TL_SPILL_LCRA, true);

               ctx->spills++;
               /* Don't disable filling if spill_point is before index. */
               fill = found_spill_point;
            }
         }

         if (bi_has_arg(I, index) && fill) {
            b.cursor = bi_before_instr(I);
            bi_index tmp = bi_temp(ctx);

            unsigned bits = bi_count_read_index(I, index) * 32;
            bi_rewrite_index_src_single(I, index, tmp);

            bi_instr *ld =
               bi_load_tl_impl(&b, bits, tmp, offset, BI_TL_SPILL_LCRA, true);
            ld->no_spill = true;
            ctx->fills++;

            ctx->spill_stats.lcra_refills += filled_in_block;
            filled_in_block = true;
         }

         /* 指令先读后写：这条指令自己的取回算在写之前 */
         if (writes_index)
            filled_in_block = false;
      }
   }

   return offset + (channels * 4);
}

/*
 * For transition, lower collects and splits before RA, rather than after RA.
 * LCRA knows how to deal with offsets (broken SSA), but not how to coalesce
 * these vector moves.
 */
static void
bi_lower_vector(bi_context *ctx, unsigned first_reg)
{
   bi_index *remap = calloc(ctx->ssa_alloc, sizeof(bi_index));
   uint32_t *use_count = calloc(ctx->ssa_alloc, sizeof(uint32_t));

   bi_foreach_instr_global(ctx, I) {
      bi_foreach_ssa_src(I, s) {
         assert(I->src[s].value < ctx->ssa_alloc);
         use_count[I->src[s].value]++;
      }
   }

   bi_foreach_block(ctx, block) {
      bi_foreach_instr_in_block_safe(block, I) {
         bi_builder b = bi_init_builder(ctx, bi_after_instr(I));

         if (I->op == BI_OPCODE_SPLIT_I32) {
            bi_index src = I->src[0];
            assert(src.offset == 0);

            bi_foreach_dest(I, i) {
               src.offset = i;
               bi_mov_i32_to(&b, I->dest[i], src);

               if (I->dest[i].value < first_reg)
                  remap[I->dest[i].value] = src;
            }

            bi_remove_instruction(I);
         } else if (I->op == BI_OPCODE_COLLECT_I32) {
            bi_index dest = I->dest[0];
            assert(dest.offset == 0);
            assert(((dest.value < first_reg) || I->nr_srcs == 1) &&
                   "nir_lower_phis_to_scalar");

            /*
             * bi_valhall_add_seg_addr（bi_spill_ssa 与 bi_handle_segment）发出
             * 3 指令带进位段地址序列：
             *   lo    = IADD_IMM.i32 base.w0, #imm  | IADD.u32 base.w0, off
             *   carry = ICMP_OR.u32.lt.i1 lo, base.w0, 0x0
             *   hi    = IADD.u32 base.w1, carry
             * 经 va_lower_split_64bit 配对后会紧跟一条 2 元 COLLECT_I32。
             * 当三个中间 SSA 值仅在本序列与 COLLECT 里单用，且 dest 原本即
             * no_spill（溢出路径）或仅由紧跟的 SPLIT+访存立刻消费（活跃期仅这
             * 4 条指令，标 no_spill 不阻塞其它值溢出且避免 bi_spill_register
             * 溢出多写 dest.1）时，原地改写为写 dest.0 / dest.1（carry 复用
             * dest.1）省掉 2 条 MOV，总计只占 1 对 64 位地址寄存器。
             */
            if (I->nr_srcs == 2 && bi_is_ssa(I->src[0]) &&
                bi_is_ssa(I->src[1]) && I->src[0].offset == 0 &&
                I->src[1].offset == 0 && I->src[0].value < first_reg &&
                I->src[1].value < first_reg &&
                I->src[0].swizzle == BI_SWIZZLE_H01 && !I->src[0].neg &&
                !I->src[0].abs && I->src[1].swizzle == BI_SWIZZLE_H01 &&
                !I->src[1].neg && !I->src[1].abs &&
                !bi_is_equiv(I->src[0], I->src[1]) &&
                I->link.prev != &block->instructions) {
               bi_instr *p_hi = bi_prev_op(I);
               bi_instr *p_carry = p_hi->link.prev != &block->instructions
                                      ? bi_prev_op(p_hi)
                                      : NULL;
               bi_instr *p_lo =
                  (p_carry && p_carry->link.prev != &block->instructions)
                     ? bi_prev_op(p_carry)
                     : NULL;

               const bool p_lo_fau_ok =
                  p_lo && p_lo->src[0].type == BI_INDEX_FAU &&
                  (p_lo->src[0].value == BIR_FAU_TLS_PTR ||
                   p_lo->src[0].value == BIR_FAU_WLS_PTR) &&
                  p_lo->src[0].offset == 0 &&
                  p_lo->src[0].swizzle == BI_SWIZZLE_H01 &&
                  !p_lo->src[0].neg && !p_lo->src[0].abs;
               const unsigned fau = p_lo_fau_ok ? p_lo->src[0].value : 0;
               const bool p_lo_op_ok =
                  p_lo_fau_ok &&
                  (p_lo->op == BI_OPCODE_IADD_IMM_I32 ||
                   (p_lo->op == BI_OPCODE_IADD_U32 && !p_lo->saturate));

               if (p_lo_op_ok && bi_is_word_equiv(p_lo->dest[0], I->src[0]) &&
                   p_lo->dest[0].swizzle == BI_SWIZZLE_H01 &&
                   p_carry->op == BI_OPCODE_ICMP_OR_U32 &&
                   p_carry->cmpf == BI_CMPF_LT &&
                   p_carry->result_type == BI_RESULT_TYPE_I1 &&
                   bi_is_ssa(p_carry->dest[0]) && p_carry->dest[0].offset == 0 &&
                   p_carry->dest[0].value < first_reg &&
                   p_carry->dest[0].swizzle == BI_SWIZZLE_H01 &&
                   bi_is_word_equiv(p_carry->src[0], I->src[0]) &&
                   p_carry->src[0].swizzle == BI_SWIZZLE_H01 &&
                   !p_carry->src[0].neg && !p_carry->src[0].abs &&
                   p_carry->src[1].type == BI_INDEX_FAU &&
                   p_carry->src[1].value == fau &&
                   p_carry->src[1].offset == 0 &&
                   p_carry->src[1].swizzle == BI_SWIZZLE_H01 &&
                   !p_carry->src[1].neg && !p_carry->src[1].abs &&
                   p_carry->src[2].type == BI_INDEX_FAU &&
                   p_carry->src[2].value == (BIR_FAU_IMMEDIATE | 0) &&
                   p_carry->src[2].offset == 0 &&
                   p_hi->op == BI_OPCODE_IADD_U32 && !p_hi->saturate &&
                   bi_is_word_equiv(p_hi->dest[0], I->src[1]) &&
                   p_hi->dest[0].swizzle == BI_SWIZZLE_H01 &&
                   p_hi->src[0].type == BI_INDEX_FAU &&
                   p_hi->src[0].value == fau && p_hi->src[0].offset == 1 &&
                   p_hi->src[0].swizzle == BI_SWIZZLE_H01 &&
                   !p_hi->src[0].neg && !p_hi->src[0].abs &&
                   bi_is_word_equiv(p_hi->src[1], p_carry->dest[0]) &&
                   p_hi->src[1].swizzle == BI_SWIZZLE_H01 &&
                   !p_hi->src[1].neg && !p_hi->src[1].abs &&
                   use_count[I->src[0].value] == 2 &&
                   use_count[p_carry->dest[0].value] == 1 &&
                   use_count[I->src[1].value] == 1) {
                  bool can_fuse =
                     p_lo->no_spill && p_carry->no_spill && p_hi->no_spill;

                  if (!can_fuse && dest.value < first_reg &&
                      use_count[dest.value] == 1 &&
                      I->link.next != &block->instructions) {
                     bi_instr *s = bi_next_op(I);
                     if (s->op == BI_OPCODE_SPLIT_I32 && s->nr_dests == 2 &&
                         bi_is_word_equiv(s->src[0], dest) &&
                         bi_is_ssa(s->dest[0]) && bi_is_ssa(s->dest[1]) &&
                         s->dest[0].value < first_reg &&
                         s->dest[1].value < first_reg &&
                         use_count[s->dest[0].value] == 1 &&
                         use_count[s->dest[1].value] == 1 &&
                         s->link.next != &block->instructions) {
                        bi_instr *m = bi_next_op(s);
                        if (m->op != BI_OPCODE_SPLIT_I32 &&
                            m->op != BI_OPCODE_COLLECT_I32 &&
                            bi_has_arg(m, s->dest[0]) &&
                            bi_has_arg(m, s->dest[1]))
                           can_fuse = true;
                     }
                  }

                  if (can_fuse) {
                     bi_index dest_hi = dest;
                     dest_hi.offset = 1;

                     p_lo->dest[0] = dest;
                     p_carry->dest[0] = dest_hi;
                     p_carry->src[0] = dest;
                     p_hi->dest[0] = dest_hi;
                     p_hi->src[1] = dest_hi;
                     p_lo->no_spill = true;
                     p_carry->no_spill = true;
                     p_hi->no_spill = true;
                     bi_remove_instruction(I);
                     continue;
                  }
               }
            }

            bi_foreach_src(I, i) {
               if (bi_is_null(I->src[i]))
                  continue;

               dest.offset = i;
               bi_mov_i32_to(&b, dest, I->src[i]);
            }

            bi_remove_instruction(I);
         }
      }
   }

   bi_foreach_instr_global(ctx, I) {
      bi_foreach_ssa_src(I, s) {
         if (I->src[s].value < first_reg && !bi_is_null(remap[I->src[s].value]))
            bi_replace_src(I, s, remap[I->src[s].value]);
      }
   }

   free(use_count);
   free(remap);

   /* After generating a pile of moves, clean up */
   bi_compute_liveness_ra(ctx);

   bi_foreach_block_rev(ctx, block) {
      uint8_t *live = rzalloc_array(block, uint8_t, ctx->ssa_alloc);

      bi_foreach_successor(block, succ) {
         for (unsigned i = 0; i < ctx->ssa_alloc; ++i)
            live[i] |= succ->live_in[i];
      }

      bi_foreach_instr_in_block_safe_rev(block, ins) {
         bool all_null = true;

         bi_foreach_dest(ins, d) {
            if (live[ins->dest[d].value] & bi_writemask(ins, d))
               all_null = false;
         }

         if (all_null && !bi_side_effects(ins)) {
            /* 预溢出插入的取已经计入 ctx->fills；在这里被删掉的另记一笔，
             * 细分统计才能与 ctx->fills 对上 */
            if (ins->tl_origin == BI_TL_SPILL_SSA)
               ctx->spill_stats.dead_fills++;

            bi_remove_instruction(ins);
         } else {
            bi_liveness_ins_update_ra(live, ins);
         }
      }

      ralloc_free(block->live_in);
      block->live_in = live;
   }
}

/*
 * Check if the instruction requires a "tied" operand. Such instructions MUST
 * allocate their source and destination to the same register. This is a
 * constraint on RA, and may require extra moves.
 *
 * In particular, this is the case for Bifrost instructions that both read and
 * write with the staging register mechanism.
 */
static bool
bi_is_tied(const bi_instr *I)
{
   return (I->op == BI_OPCODE_TEXC || I->op == BI_OPCODE_TEXC_DUAL ||
           I->op == BI_OPCODE_ATOM_RETURN_I32 || I->op == BI_OPCODE_AXCHG_I32 ||
           I->op == BI_OPCODE_ACMPXCHG_I32 || I->op == BI_OPCODE_AXCHG_I64 ||
           I->op == BI_OPCODE_ACMPXCHG_I64) &&
          !bi_is_null(I->src[0]);
}

/*
 * For transition, coalesce tied operands together, as LCRA knows how to handle
 * non-SSA operands but doesn't know about tied operands.
 *
 * This breaks the SSA form of the program, but that doesn't matter for LCRA.
 */
static void
bi_coalesce_tied(bi_context *ctx)
{
   if (ctx->reg_alignment) {
      ralloc_free(ctx->reg_alignment);
      ctx->reg_alignment = NULL;
   }
   bi_foreach_instr_global(ctx, I) {
      if (!bi_is_tied(I))
         continue;

      bi_builder b = bi_init_builder(ctx, bi_before_instr(I));
      unsigned n = bi_count_read_registers(I, 0);

      bi_index dst = I->dest[0], src = I->src[0];
      assert(dst.offset == 0);
      for (unsigned i = 0; i < n; ++i) {
         bi_mov_i32_to(&b, dst, src);
         dst.offset++;
         src.offset++;
      }

      bi_replace_src(I, 0, I->dest[0]);
   }
}

static unsigned
find_or_allocate_temp(unsigned *map, unsigned value, unsigned *alloc)
{
   if (!map[value])
      map[value] = ++(*alloc);

   assert(map[value]);
   return map[value] - 1;
}

/* Reassigns numbering to get rid of gaps in the indices and to prioritize
 * smaller register classes */

static void
squeeze_index(bi_context *ctx)
{
   unsigned *map = rzalloc_array(ctx, unsigned, ctx->ssa_alloc);
   ctx->ssa_alloc = 0;

   bi_foreach_instr_global(ctx, I) {
      bi_foreach_dest(I, d)
         I->dest[d].value =
            find_or_allocate_temp(map, I->dest[d].value, &ctx->ssa_alloc);

      bi_foreach_ssa_src(I, s)
         I->src[s].value =
            find_or_allocate_temp(map, I->src[s].value, &ctx->ssa_alloc);
   }

   ralloc_free(map);
}

/*
 * phi 降级之后，把 phi 所在块里对目的值 dest 的读换成 phi 的寄存器 reg，使块头
 * 拷贝 copy（dest = MOV reg）没有人读、随后被删掉。
 *
 * 只在"reg 与 dest 的值相同、并且读到的 dest 来自这条拷贝"的一段里替换。这一段
 * 从拷贝之后开始，到下面两种指令之一为止，这条指令自己的源照样替换（它读的仍是
 * 旧值）
 *
 * 1. 重新定义 dest 的指令。出 SSA 之前只有 SSA 预溢出会让一个值有第二处定义：
 *    dest 被放进线程栈之后，取回指令把它取进原来的名字（phi 的目的值不能重算，
 *    只会是取回）。取回出现在块内某条读 dest 的指令之前，或块尾、分支之前（后继
 *    块的入口要求它在寄存器里）。取回的值与 reg 相同：线程栈里存的就是 dest，
 *    存它的指令在取回之前、已经换成读 reg。越过取回继续替换，读到的值没有错，
 *    但 reg 要一直占到块里最后一次读，取回成了没有人读的指令被删掉，线程栈里
 *    那一次存白做，预溢出为这一段腾出的寄存器没有腾出来。停在取回处，reg 在
 *    取回之前的最后一次读之后就空出来，其后的读用取回的值。
 * 2. 写 reg 的指令。块是自己的前驱（只有一个块的循环）时，下一轮的值在块尾、
 *    分支之前拷进 reg。其后的指令（分支）读 dest 时要的是本轮的值，而 reg 里
 *    已经是下一轮的值，继续替换会读错；dest 在块头拷贝里留有本轮的值，保持读它。
 *    现在的前端生成的单块循环以无条件跳转结尾，跳转不读值，这种读还没有出现过。
 *
 * 块头其余还没有降级的 phi 跳过：phi 的源在前驱的末尾读，不是这个块里的读。
 */
static void
bi_propagate_phi_copy(bi_block *block, bi_instr *copy, bi_index dest,
                      bi_index reg)
{
   bi_foreach_instr_in_block_from(block, prop, bi_next_op(copy)) {
      if (prop->op == BI_OPCODE_PHI)
         continue;

      bi_foreach_src(prop, s) {
         if (bi_is_equiv(prop->src[s], dest))
            bi_replace_src(prop, s, reg);
      }

      bool ends_range = false;

      bi_foreach_dest(prop, d) {
         if (bi_is_equiv(prop->dest[d], dest) || bi_is_equiv(prop->dest[d], reg))
            ends_range = true;
      }

      if (ends_range)
         break;
   }
}

#ifndef NDEBUG
/*
 * 每个 phi 只占一个寄存器：前端只建 32 位以内的 phi（bifrost_compile.c 的
 * bi_emit_phi_deferred），SSA 预溢出在 bi_repair_ssa 之前运行、只见到这些 phi，
 * bi_repair_ssa 加的 phi 在它返回之前并掉（repair_coalesce_new_phis）。出 SSA 的
 * 拷贝因此都是一个字；这里核对 phi 的源都不是占几个寄存器的值。
 */
static void
bi_check_single_register_phis(bi_context *ctx)
{
   BITSET_WORD *wide = BITSET_CALLOC(ctx->ssa_alloc + 1);

   bi_foreach_instr_global(ctx, I) {
      if (I->op == BI_OPCODE_PHI)
         continue;

      bi_foreach_ssa_dest(I, d) {
         if (I->dest[d].offset + bi_count_write_registers(I, d) > 1)
            BITSET_SET(wide, I->dest[d].value);
      }
   }

   bi_foreach_instr_global(ctx, I) {
      if (I->op != BI_OPCODE_PHI)
         continue;

      bi_foreach_ssa_src(I, s)
         assert(!BITSET_TEST(wide, I->src[s].value) &&
                "phi source wider than one register");
   }

   free(wide);
}
#endif

/* 一个字的常量写进 dest。no_spill 为真时这条指令的目的不能再被选去溢出。 */
static void
bi_emit_phi_constant(bi_builder *b, bi_index dest, uint32_t value, bool no_spill)
{
   bi_instr *I;

   /* MOV of immediate needs lowering on Valhall */
   if (b->shader->arch >= 9) {
      I = bi_iadd_imm_i32_to(b, dest, bi_fau(BIR_FAU_IMMEDIATE | 0, false),
                             value);
   } else {
      I = bi_mov_i32_to(b, dest, bi_imm_u32(value));
   }

   I->no_spill = no_spill;
}

/* 目的在线程栈里的 phi 在一条边上要做的一次拷贝，一个字 */
struct bi_mem_phi_copy {
   /* 目的的字节偏移 */
   unsigned dest;

   /* 源。memory 为真时在线程栈里（value 是字节偏移），否则是寄存器里的值、
    * 常量或 FAU */
   bi_index src;

   bool done;
};

/* 发出一次拷贝。源在线程栈里时经过一个只活两条指令的临时值 */
static void
bi_emit_mem_phi_copy(bi_builder *b, const struct bi_mem_phi_copy *copy)
{
   bi_index src = copy->src;

   assert(!src.abs && !src.neg && src.swizzle == BI_SWIZZLE_H01);

   if (src.type != BI_INDEX_NORMAL || src.memory) {
      /* 这个值定义之后立刻存走，溢出它不会让它活得更短 */
      bi_index tmp = bi_temp(b->shader);

      if (src.memory) {
         bi_load_tl_impl(b, 32, tmp, src.value, BI_TL_SPILL_PHI, true)->no_spill =
            true;
      } else if (src.type == BI_INDEX_CONSTANT) {
         bi_emit_phi_constant(b, tmp, src.value, true);
      } else {
         bi_mov_i32_to(b, tmp, src)->no_spill = true;
      }

      src = tmp;
   }

   bi_store_tl_impl(b, 32, src, copy->dest, BI_TL_SPILL_PHI, true);
}

/*
 * 在光标处发出一组同时进行的拷贝，目的都在线程栈里（各不相同）。
 *
 * phi 的语义是一个块的各 phi 同时取值：每个源读到的都是进入这条边之前的值。
 * 一个拷贝的目的可以同时是另一个拷贝的源（循环头上两个被溢出的 phi 互为源，
 * 或一个 phi 的源是同块另一个 phi 的目的），所以要排次序：
 *
 * - 一个拷贝的目的不再被任何没做的拷贝读时才做它，做完后它的源少一个读者。
 * - 剩下的拷贝的目的都还有读者时，它们成环（每个目的恰被环上的下一个读）。
 *   取其中一个，把它的目的的旧值取进一个临时值，读它的拷贝改读临时值，它就
 *   没有读者了；环随之解开。每个环只多用一个临时值。
 * - 目的与源是线程栈里同一处的拷贝不用做。
 *
 * 源是寄存器里的值、常量或 FAU 的拷贝不读线程栈，只受"目的还有读者"一条
 * 约束。临时值与寄存器里的源在这段指令里都不被改写，因此每个源读到的都是
 * 拷贝开始之前的值。线程栈里的段互不重叠（预溢出让不同时活着的值合用一段
 * 时，合用的值一样宽、偏移相同），两个拷贝读写的是不是同一处，看字节偏移是否
 * 相同就够。同一个块的两个 phi 同时活着，预溢出不让它们合用，目的各不相同。
 */
static void
bi_emit_mem_phi_copies(bi_builder *b, struct bi_mem_phi_copy *copies, unsigned n)
{
   unsigned left = 0;

   for (unsigned c = 0; c < n; ++c) {
      copies[c].done =
         copies[c].src.memory && copies[c].src.value == copies[c].dest;
      left += !copies[c].done;
   }

   while (left) {
      bool progress = false;

      for (unsigned c = 0; c < n; ++c) {
         bool has_reader = false;

         if (copies[c].done)
            continue;

         for (unsigned k = 0; k < n && !has_reader; ++k) {
            has_reader = !copies[k].done && k != c && copies[k].src.memory &&
                         copies[k].src.value == copies[c].dest;
         }

         if (has_reader)
            continue;

         bi_emit_mem_phi_copy(b, &copies[c]);
         copies[c].done = true;
         progress = true;
         left--;
      }

      if (progress)
         continue;

      /* 剩下的都在环上：保存第一个的目的的旧值 */
      unsigned c = 0;

      while (copies[c].done)
         c++;

      bi_index saved = bi_temp(b->shader);

      bi_load_tl_impl(b, 32, saved, copies[c].dest, BI_TL_SPILL_PHI,
                      true)->no_spill = true;

      for (unsigned k = 0; k < n; ++k) {
         if (!copies[k].done && copies[k].src.memory &&
             copies[k].src.value == copies[c].dest)
            copies[k].src = saved;
      }
   }
}

/*
 * 把块 block 里目的在线程栈的 phi（phis，共 n 个）降级，并删掉它们。
 *
 * SSA 预溢出把一个 phi 放进线程栈时，目的在线程栈里；它的源随之也在线程栈
 * 里，或是常量、FAU（insert_coupling_code）。每条进入的边上把源拷进目的，
 * 拷贝放在这条边独占的位置：
 *
 * - 前驱只有一个后继时放在前驱的末尾、分支之前。
 * - 前驱有几个后继时放在 block 的开头。控制流图没有关键边，这时 block 只有
 *   这一个前驱。不能放在前驱的末尾：那里的指令在去往别的后继的路径上也会
 *   执行，而目的里上一次进入 block 时放的值在那些路径上可能还要读。
 *
 * 拷贝在这条边上取后即存：源取进一个临时值，下一条指令就存进目的，临时值
 * 不跨边。N 个被溢出的 phi 因此在边上总共只占一个临时值（成环时两个），而
 * 不是各占一个寄存器到块头才存。
 *
 * 与同一条边上其它指令的次序：
 *
 * - 目的在寄存器的 phi 把源取进各自的寄存器，这些指令在前驱的末尾、先于这里
 *   发出的拷贝（bi_out_of_ssa 先处理它们），读到的是拷贝之前的值。
 * - 预溢出放在边上的存与取针对的是别的值，它们读写的段不是这些 phi 的目的
 *   段：与 phi 的目的合用一段的只有不与它同时活着的值，在这条边上还要读的
 *   值（块入口活着的值、同块别的 phi 的源）不在其内，见 bi_spill_ssa.c 的
 *   coalesce_phi_slots。
 */
static void
bi_lower_memory_phis(bi_context *ctx, bi_block *block, bi_instr **phis,
                     unsigned n)
{
   struct bi_mem_phi_copy *copies = calloc(n, sizeof(*copies));

   bi_foreach_predecessor(block, pred) {
      const unsigned i = bi_predecessor_index(block, *pred);
      bi_builder b;

      if (bi_num_successors(*pred) == 1) {
         b = bi_init_builder(ctx, bi_after_block_logical(*pred));
      } else {
         assert(bi_num_predecessors(block) == 1 && "critical edge detected");
         b = bi_init_builder(ctx, bi_before_instr(phis[0]));
      }

      for (unsigned k = 0; k < n; ++k) {
         copies[k] = (struct bi_mem_phi_copy){
            .dest = phis[k]->dest[0].value,
            .src = phis[k]->src[i],
         };
      }

      bi_emit_mem_phi_copies(&b, copies, n);
   }

   for (unsigned k = 0; k < n; ++k)
      bi_remove_instruction(phis[k]);

   free(copies);
}

/*
 * Brainless out-of-SSA pass. The eventual goal is to go out-of-SSA after RA and
 * coalesce implicitly with biased colouring in a tree scan allocator. For now,
 * this should be good enough for LCRA.
 *
 * 每个 phi 只占一个寄存器（bi_check_single_register_phis），前驱末尾与块头的
 * 拷贝都是一条 32 位的 MOV，与上游相同。
 */
unsigned
bi_out_of_ssa(bi_context *ctx)
{
   unsigned first_reg = ctx->ssa_alloc;
   struct util_dynarray mem_phis;

#ifndef NDEBUG
   bi_check_single_register_phis(ctx);
#endif

   util_dynarray_init(&mem_phis, NULL);

   /* Trivially lower phis */
   bi_foreach_block(ctx, block) {
      util_dynarray_clear(&mem_phis);

      bi_foreach_instr_in_block_safe(block, I) {
         if (I->op != BI_OPCODE_PHI)
            break;

         /* 目的在线程栈里的 phi 留到这个块的其余 phi 之后，按边一起降级 */
         if (I->dest[0].memory) {
            util_dynarray_append(&mem_phis, I);
            continue;
         }

         /* Assign a register for the phi */
         bi_index reg = bi_temp(ctx);
         assert(reg.value >= first_reg);

         /* Lower to a move in each predecessor. The destinations
          * cannot interfere so these can be sequentialized
          * in arbitrary order.
          */
         bi_foreach_predecessor(block, pred) {
            bi_builder b = bi_init_builder(ctx, bi_after_block_logical(*pred));
            unsigned i = bi_predecessor_index(block, *pred);

            assert(!I->src[i].abs);
            assert(!I->src[i].neg);
            assert(I->src[i].swizzle == BI_SWIZZLE_H01);

            if (I->src[i].memory) {
               /* spilled register, need to un-spill */
               bi_load_tl_impl(&b, 32, reg, I->src[i].value, BI_TL_SPILL_PHI,
                               true);
            } else if (I->src[i].type == BI_INDEX_CONSTANT) {
               bi_emit_phi_constant(&b, reg, I->src[i].value, false);
            } else {
               bi_mov_i32_to(&b, reg, I->src[i]);
            }
         }

         /* Replace the phi with a move */
         bi_index dest = I->dest[0];
         bi_builder b = bi_init_builder(ctx, bi_before_instr(I));
         bi_instr *copy = bi_mov_i32_to(&b, dest, reg);

         bi_remove_instruction(I);

         /* Propagate that move within the block. The move itself will
          * be DCE'd if possible in the next pass.
          */
         bi_propagate_phi_copy(block, copy, dest, reg);
      }

      const unsigned nr_mem_phis =
         util_dynarray_num_elements(&mem_phis, bi_instr *);

      if (nr_mem_phis) {
         bi_lower_memory_phis(ctx, block, util_dynarray_begin(&mem_phis),
                              nr_mem_phis);
      }
   }

   util_dynarray_fini(&mem_phis);

   /* Try to locally propagate the moves we created. We need to be extra
    * careful because we're not in SSA at this point, as such this
    * algorithm is quadratic. This will go away when we go out of SSA after
    * RA.
    */
   BITSET_WORD *used = BITSET_CALLOC(ctx->ssa_alloc);
   BITSET_WORD *multiple_uses = BITSET_CALLOC(ctx->ssa_alloc);

   bi_foreach_instr_global(ctx, I) {
      bi_foreach_ssa_src(I, s) {
         if (BITSET_TEST(used, I->src[s].value))
            BITSET_SET(multiple_uses, I->src[s].value);
         else
            BITSET_SET(used, I->src[s].value);
      }
   }

   bi_foreach_block(ctx, block) {
      bi_foreach_instr_in_block_safe_rev(block, mov) {
         /* Match "reg = ssa" */
         if (mov->op != BI_OPCODE_MOV_I32)
            continue;
         if (mov->dest[0].type != BI_INDEX_NORMAL)
            continue;
         if (mov->dest[0].value < first_reg)
            continue;
         if (!bi_is_ssa(mov->src[0]))
            continue;
         if (mov->src[0].value >= first_reg)
            continue;

         bool found = false;

         /* Look locally for the write of the SSA */
         bi_foreach_instr_in_block_rev(block, I) {
            if (BITSET_TEST(multiple_uses, mov->src[0].value))
               break;

            bool bail = false;

            bi_foreach_src(I, s) {
               /* Bail: write-after-read */
               if (bi_is_equiv(I->src[s], mov->dest[0]))
                  bail = true;
            }

            if (bail)
               break;

            bi_foreach_dest(I, d) {
               /* Bail: write-after-write */
               if (bi_is_equiv(I->dest[d], mov->dest[0]))
                  break;

               if (!bi_is_equiv(I->dest[d], mov->src[0]))
                  continue;

               /* We found it, replace */
               I->dest[d] = bi_replace_index(I->dest[d], mov->dest[0]);
               found = true;
               break;
            }

            if (found)
               break;
         }

         if (found)
            bi_remove_instruction(mov);
      }
   }

   free(used);
   free(multiple_uses);
   return first_reg;
}

static bool
op_is_store(enum bi_opcode op)
{
   switch (op) {
   case BI_OPCODE_STORE_I8:
   case BI_OPCODE_STORE_I16:
   case BI_OPCODE_STORE_I24:
   case BI_OPCODE_STORE_I32:
   case BI_OPCODE_STORE_I48:
   case BI_OPCODE_STORE_I64:
   case BI_OPCODE_STORE_I96:
   case BI_OPCODE_STORE_I128:
      return true;
   default:
      return false;
   }
}

static bool
op_is_load(enum bi_opcode op)
{
   switch (op) {
   case BI_OPCODE_LOAD_I8:
   case BI_OPCODE_LOAD_I16:
   case BI_OPCODE_LOAD_I24:
   case BI_OPCODE_LOAD_I32:
   case BI_OPCODE_LOAD_I48:
   case BI_OPCODE_LOAD_I64:
   case BI_OPCODE_LOAD_I96:
   case BI_OPCODE_LOAD_I128:
      return true;
   default:
      return false;
   }
}

static bool
bi_is_tl_access(const bi_instr *I)
{
   return (op_is_store(I->op) || op_is_load(I->op)) && I->seg == BI_SEG_TL;
}

/* 现在的指令的溢出代价，定义见 bi_gather_spill_stats */
static uint64_t
bi_calc_spill_cost(bi_context *ctx, const uint32_t *depths)
{
   uint64_t cost = 0;

   bi_foreach_block(ctx, block) {
      bi_foreach_instr_in_block(block, I) {
         if (bi_is_tl_access(I))
            cost += bi_tl_access_cost(depths[block->index]);
      }
   }

   return cost;
}

/*
 * 分配结束后数一遍线程栈访存，得到溢出代价与溢出的细分。
 *
 * 溢出代价：每条线程栈访存计 bi_tl_access_cost(所在块的循环深度)，着色器自身的
 * 访存也计在内。细分按指令上的来源标记（enum bi_tl_origin）与循环深度归类。
 *
 * 细分是从最终的指令数出来的，ctx->spills、ctx->fills 是插入时累加的：两边相等
 * 说明每条计了数的存取都带着来源标记，并且要么留到了分配结束，要么记进了
 * dead_fills。
 */
static void
bi_gather_spill_stats(bi_context *ctx, const uint32_t *depths)
{
   struct pan_spill_stats *s = &ctx->spill_stats;
   uint32_t *spills_by_depth[] = {&s->spills_d0, &s->spills_d1, &s->spills_d2};
   uint32_t *fills_by_depth[] = {&s->fills_d0, &s->fills_d1, &s->fills_d2};
   uint64_t cost = 0;

   bi_foreach_block(ctx, block) {
      const uint32_t depth = depths[block->index];
      const uint32_t weight = bi_tl_access_cost(depth);
      const unsigned bucket = MIN2(depth, 2);

      bi_foreach_instr_in_block(block, I) {
         const bool store = op_is_store(I->op);

         if (!bi_is_tl_access(I))
            continue;

         cost += weight;

         switch (I->tl_origin) {
         case BI_TL_SHADER:
            s->cost_tls += weight;
            continue;
         case BI_TL_SPILL_PHI:
            s->cost_phi += weight;
            (*(store ? &s->phi_stores : &s->phi_loads))++;
            continue;
         case BI_TL_SPILL_SSA:
            s->cost_ssa += weight;
            (*(store ? &s->ssa_spills : &s->ssa_fills))++;
            break;
         case BI_TL_SPILL_LCRA:
            s->cost_lcra += weight;
            (*(store ? &s->lcra_spills : &s->lcra_fills))++;
            break;
         }

         (*(store ? spills_by_depth : fills_by_depth)[bucket])++;
      }
   }

   ctx->spill_cost = cost;

   assert(s->ssa_spills + s->lcra_spills == ctx->spills);
   assert(s->ssa_fills + s->lcra_fills + s->dead_fills == ctx->fills);
   assert(s->spills_d0 + s->spills_d1 + s->spills_d2 == ctx->spills);
   assert(s->fills_d0 + s->fills_d1 + s->fills_d2 + s->dead_fills ==
          ctx->fills);
   assert((uint64_t)s->cost_ssa + s->cost_lcra + s->cost_phi + s->cost_tls ==
          cost);
}

/*
 * 溢出 spill_node 之后、bi_coalesce_tied 之前调，记下这一轮变了的结点：被溢出的
 * 结点，溢出新造的结点（编号从 old_count），要求源与目的同一个寄存器的指令的
 * 源与目的（bi_coalesce_tied 在这些指令前插入从源到目的的拷贝，再把源换成目的；
 * 它不造新结点）。
 */
static void
bi_ra_dirty_collect(bi_context *ctx, struct bi_ra_dirty *dirty,
                    unsigned spill_node, unsigned old_count)
{
   const unsigned count = ctx->ssa_alloc;

   dirty->set = BITSET_CALLOC(count);
   dirty->old_count = old_count;

   BITSET_SET(dirty->set, spill_node);
   for (unsigned i = old_count; i < count; ++i)
      BITSET_SET(dirty->set, i);

   bi_foreach_instr_global(ctx, I) {
      if (!bi_is_tied(I))
         continue;

      BITSET_SET(dirty->set, I->dest[0].value);
      if (bi_is_ssa(I->src[0]))
         BITSET_SET(dirty->set, I->src[0].value);
   }

   dirty->list = malloc(sizeof(unsigned) * count);
   dirty->count = 0;

   unsigned i;
   BITSET_FOREACH_SET(i, dirty->set, count)
      dirty->list[dirty->count++] = i;
}

static void
bi_ra_dirty_fini(struct bi_ra_dirty *dirty)
{
   free(dirty->set);
   free(dirty->list);
   memset(dirty, 0, sizeof(*dirty));
}

/* 结点 i 的约束里与 j 的一项，没有时为 0 */
static nodearray_value
lcra_get_pair(const struct lcra_state *l, unsigned i, unsigned j)
{
   const nodearray *a = &l->linear[i];

   if (!nodearray_is_sparse(a))
      return j < a->size ? a->dense[j] : 0;

   if (!a->size)
      return 0;

   nodearray_sparse *elem;
   nodearray_sparse_search(a, j, &elem);
   return nodearray_sparse_key(elem) == j ? nodearray_sparse_value(elem) : 0;
}

/* a 的每个约束都在 b 里且取值相同（取值为 0 的项不算） */
static bool
lcra_linear_included(const struct lcra_state *a, const struct lcra_state *b,
                     unsigned i, unsigned *bad)
{
   const nodearray *row = &a->linear[i];

   if (nodearray_is_sparse(row)) {
      nodearray_sparse_foreach(row, elem) {
         const unsigned j = nodearray_sparse_key(elem);
         const nodearray_value v = nodearray_sparse_value(elem);

         if (v && lcra_get_pair(b, i, j) != v) {
            *bad = j;
            return false;
         }
      }
   } else {
      for (unsigned j = 0; j < row->size; ++j) {
         if (row->dense[j] && lcra_get_pair(b, i, j) != row->dense[j]) {
            *bad = j;
            return false;
         }
      }
   }

   return true;
}

/*
 * 溢出自检（BIFROST_MESA_DEBUG=spillcheck）时核对增量更新：对现在的程序从头建
 * 一遍干涉并分配，各块的活跃性、每个结点的约束与亲和寄存器、分配的结果都要与
 * 增量的相同，不同时写出第一处不同并中止编译。
 */
static void
bi_check_reallocation(bi_context *ctx, struct lcra_state *l, bool success)
{
   const unsigned count = ctx->ssa_alloc;
   void *mem_ctx = ralloc_context(NULL);
   uint8_t **live_in = ralloc_array(mem_ctx, uint8_t *, ctx->num_blocks);
   uint8_t **live_out = ralloc_array(mem_ctx, uint8_t *, ctx->num_blocks);

   bi_foreach_block(ctx, block) {
      live_in[block->index] =
         ralloc_memdup(mem_ctx, block->live_in, count);
      live_out[block->index] =
         ralloc_memdup(mem_ctx, block->live_out, count);
   }

   bool fresh_success = false;
   struct lcra_state *fresh = bi_allocate_registers(ctx, &fresh_success, true);
   unsigned bad = 0;

   bi_foreach_block(ctx, block) {
      if (memcmp(live_in[block->index], block->live_in, count) ||
          memcmp(live_out[block->index], block->live_out, count)) {
         fprintf(stderr, "bi_spill_check: incremental liveness differs in"
                 " block %u\n", block->index);
         abort();
      }
   }

   for (unsigned i = 0; i < count; ++i) {
      if (l->affinity[i] != fresh->affinity[i]) {
         fprintf(stderr, "bi_spill_check: incremental affinity of node %u is"
                 " 0x%" PRIx64 ", from scratch 0x%" PRIx64 "\n",
                 i, l->affinity[i], fresh->affinity[i]);
         abort();
      }

      if (!lcra_linear_included(l, fresh, i, &bad) ||
          !lcra_linear_included(fresh, l, i, &bad)) {
         fprintf(stderr, "bi_spill_check: incremental constraint between nodes"
                 " %u and %u is 0x%x, from scratch 0x%x\n",
                 i, bad, lcra_get_pair(l, i, bad), lcra_get_pair(fresh, i, bad));
         abort();
      }
   }

   if (success != fresh_success ||
       memcmp(l->solutions, fresh->solutions, sizeof(unsigned) * count) ||
       (!success && l->spill_node != fresh->spill_node)) {
      fprintf(stderr, "bi_spill_check: incremental allocation differs (success"
              " %d/%d, spill node %u/%u)\n", success, fresh_success,
              l->spill_node, fresh->spill_node);
      abort();
   }

   lcra_free(fresh);
   ralloc_free(mem_ctx);
}

/* 逐次溢出最多做这么多轮 */
#define BI_MAX_SPILL_ROUNDS 2000

/* l 的一份副本，约束、亲和寄存器与解都复制 */
static struct lcra_state *
lcra_clone(const struct lcra_state *l)
{
   struct lcra_state *c = lcra_alloc_equations(l->node_count);

   memcpy(c->affinity, l->affinity, sizeof(l->affinity[0]) * l->node_count);
   memcpy(c->solutions, l->solutions, sizeof(l->solutions[0]) * l->node_count);
   c->spill_node = l->spill_node;

   for (unsigned i = 0; i < l->node_count; ++i) {
      const nodearray *a = &l->linear[i];
      nodearray *b = &c->linear[i];

      if (nodearray_is_sparse(a)) {
         if (!a->size)
            continue;

         b->sparse = malloc(sizeof(nodearray_sparse) * a->size);
         memcpy(b->sparse, a->sparse, sizeof(nodearray_sparse) * a->size);
         b->size = b->sparse_capacity = a->size;
      } else {
         const unsigned n = NODEARRAY_DENSE_ALIGN(a->size);

         b->dense = malloc(sizeof(nodearray_value) * n);
         memcpy(b->dense, a->dense, sizeof(nodearray_value) * n);
         b->size = a->size;
         b->sparse_capacity = ~0U;
      }
   }

   return c;
}

/* 各块的 live_in、live_out 的一份副本（bi_compute_liveness_ra 的结果） */
struct bi_ra_liveness {
   unsigned count;
   uint8_t **live_in, **live_out;
};

static void
bi_ra_liveness_save(bi_context *ctx, struct bi_ra_liveness *s, void *mem_ctx)
{
   s->count = ctx->ssa_alloc;
   s->live_in = ralloc_array(mem_ctx, uint8_t *, ctx->num_blocks);
   s->live_out = ralloc_array(mem_ctx, uint8_t *, ctx->num_blocks);

   bi_foreach_block(ctx, block) {
      s->live_in[block->index] =
         ralloc_memdup(mem_ctx, block->live_in, s->count);
      s->live_out[block->index] =
         ralloc_memdup(mem_ctx, block->live_out, s->count);
   }
}

static void
bi_ra_liveness_restore(bi_context *ctx, const struct bi_ra_liveness *s)
{
   assert(ctx->ssa_alloc == s->count);

   bi_foreach_block(ctx, block) {
      ralloc_free(block->live_in);
      ralloc_free(block->live_out);
      block->live_in = ralloc_memdup(block, s->live_in[block->index], s->count);
      block->live_out =
         ralloc_memdup(block, s->live_out[block->index], s->count);
   }
}

/*
 * 按 64 个寄存器分配；分配不成就按 rule 选一个结点溢出、再分配，直到成功。
 * 返回成功时的解。选不出溢出对象、溢出代价超过 cost_limit，或做满
 * BI_MAX_SPILL_ROUNDS 轮仍分配不成时返回 NULL。*spill_count 是线程栈已用的
 * 字节数，随溢出增加。
 *
 * first 是对现在的程序按 64 个寄存器分配不成的结果（bi_allocate_registers），
 * 各块的活跃性也是它求的那一份，交给本函数释放；为 NULL 时第一轮自己分配。
 */
static struct lcra_state *
bi_allocate_with_spilling(bi_context *ctx, enum bi_spill_rule rule,
                          const uint32_t *depths, uint64_t cost_limit,
                          unsigned *spill_count, struct lcra_state *first)
{
   const bool check = bifrost_debug & BIFROST_DBG_SPILLCHECK;
   struct lcra_state *l = first;
   struct bi_ra_dirty dirty = {0};

   for (unsigned round = 0; round < BI_MAX_SPILL_ROUNDS; ++round) {
      bool success = false;

      if (round == 0 && l) {
         /* 第一轮的分配已经由调用方做过 */
      } else if (!l) {
         l = bi_allocate_registers(ctx, &success, true);
      } else {
         success = bi_reallocate_registers(ctx, l, &dirty);
         if (check)
            bi_check_reallocation(ctx, l, success);
      }

      if (success) {
         bi_ra_dirty_fini(&dirty);
         return l;
      }

      signed spill_node = bi_choose_spill_node(ctx, l, rule, depths);

      /* 分配失败的结点与它的冲突结点都不能溢出。给了代价上限时调用方另有一遍
       * 结果可用；不限代价时这是编译器的缺陷，bi_register_allocate 随后中止 */
      if (spill_node == -1) {
         mesa_loge("bifrost: %s %s: no spill candidate in spill round %u "
                   "(rule %u, failed node %u, ssa_alloc %u, cost limit %s)",
                   _mesa_shader_stage_to_string(ctx->stage), bi_shader_name(ctx),
                   round, (unsigned)rule, l->spill_node, ctx->ssa_alloc,
                   cost_limit == UINT64_MAX ? "none" : "set");
         break;
      }

      if (ctx->inputs->is_blend)
         UNREACHABLE("Blend shaders may not spill");

      const unsigned old_count = ctx->ssa_alloc;

      *spill_count =
         bi_spill_register(ctx, bi_get_index(spill_node), *spill_count,
                           bi_get_index(l->spill_node));
      ctx->spill_stats.lcra_rounds++;

      /* In case the spill affected an instruction with tied
       * operands, we need to fix up.
       */
      bi_ra_dirty_fini(&dirty);
      bi_ra_dirty_collect(ctx, &dirty, spill_node, old_count);
      bi_coalesce_tied(ctx);

      /* 溢出只增加线程栈访存：已经超过上限，再做下去也不会回到上限之内 */
      if (bi_calc_spill_cost(ctx, depths) > cost_limit)
         break;

      if (round + 1 == BI_MAX_SPILL_ROUNDS) {
         mesa_loge("bifrost: %s %s: register allocation still fails after %u "
                   "spill rounds (rule %u, last spilled node %d, ssa_alloc %u, "
                   "cost limit %s)",
                   _mesa_shader_stage_to_string(ctx->stage), bi_shader_name(ctx),
                   BI_MAX_SPILL_ROUNDS, (unsigned)rule, spill_node,
                   ctx->ssa_alloc, cost_limit == UINT64_MAX ? "none" : "set");
      }
   }

   bi_ra_dirty_fini(&dirty);
   lcra_free(l);
   return NULL;
}

static void
bi_swap_lists(struct list_head *a, struct list_head *b)
{
   struct list_head tmp;

   list_inithead(&tmp);
   list_splicetail(a, &tmp);
   list_inithead(a);
   list_splicetail(b, a);
   list_inithead(b);
   list_splicetail(&tmp, b);
}

/* 把 ctx 现在的状态复制一份：指令逐条克隆，ctx 仍用原来的指令。表头数组挂在
 * mem_ctx 上；克隆出的指令与其它指令一样挂在 ctx 上，可以换进 ctx 留用 */
struct bi_ir_state
bi_ir_state_clone(bi_context *ctx, void *mem_ctx)
{
   struct bi_ir_state state = {
      .num_blocks = ctx->num_blocks,
      .instrs = ralloc_array(mem_ctx, struct list_head, ctx->num_blocks),
      .ssa_alloc = ctx->ssa_alloc,
      .spills = ctx->spills,
      .fills = ctx->fills,
      .tls_size = ctx->info.tls_size,
      .work_reg_count = ctx->info.work_reg_count,
      .spill_cost = ctx->spill_cost,
      .has_spill_pcopy_reserved = ctx->has_spill_pcopy_reserved,
      .stats = ctx->spill_stats,
   };

   bi_foreach_block(ctx, block) {
      struct list_head *list = &state.instrs[block->index];

      list_inithead(list);

      bi_foreach_instr_in_block(block, I) {
         /* 指令的目的与源紧跟在结构体后面，见 bi_builder.h.py */
         const size_t size =
            sizeof(bi_instr) + sizeof(bi_index) * (I->nr_dests + I->nr_srcs);
         bi_instr *clone = rzalloc_size(ctx, size);

         memcpy(clone, I, sizeof(bi_instr));
         clone->dest = (bi_index *)(&clone[1]);
         clone->src = clone->dest + I->nr_dests;
         memcpy(clone->dest, I->dest, sizeof(bi_index) * I->nr_dests);
         memcpy(clone->src, I->src, sizeof(bi_index) * I->nr_srcs);
         list_addtail(&clone->link, list);
      }
   }

   return state;
}

/* 把 ctx 的状态与 state 互换 */
void
bi_ir_state_swap(bi_context *ctx, struct bi_ir_state *state)
{
   bi_foreach_block(ctx, block)
      bi_swap_lists(&block->instructions, &state->instrs[block->index]);

   SWAP(ctx->ssa_alloc, state->ssa_alloc);
   SWAP(ctx->spills, state->spills);
   SWAP(ctx->fills, state->fills);
   SWAP(ctx->info.tls_size, state->tls_size);
   SWAP(ctx->info.work_reg_count, state->work_reg_count);
   SWAP(ctx->spill_cost, state->spill_cost);
   SWAP(ctx->has_spill_pcopy_reserved, state->has_spill_pcopy_reserved);
   SWAP(ctx->spill_stats, state->stats);

   /* 按值编号存的表是从换走的指令算出来的，下次用到时重算 */
   ralloc_free(ctx->reg_alignment);
   ctx->reg_alignment = NULL;
}

/* n 个操作数逐个相同，不看活跃性分析的标注 kill_ssa */
static bool
bi_indices_same(const bi_index *a, const bi_index *b, unsigned n)
{
   for (unsigned i = 0; i < n; ++i) {
      const bi_index x = bi_index_without_kill(a[i]);
      const bi_index y = bi_index_without_kill(b[i]);

      if (memcmp(&x, &y, sizeof(x)) != 0)
         return false;
   }

   return true;
}

/*
 * 两条指令的内容相同：操作码、修饰、目的与源逐字节相同。只比字节，内容相同而
 * 字节不同时判为不同，不会把不同的指令判为相同。
 *
 * 源上的 kill_ssa 不比：它是最近一次活跃性分析的结果，压力调度重排之后过时，调试
 * 构建里 bi_validate 又会重求一遍，比它时同一个程序是否判为相同就随构建而变。
 * 寄存器分配里读它的两步（需求的估算与 SSA 预溢出）之前重求一遍活跃性，它不影响
 * 分配的结果。
 */
static bool
bi_instr_same(const bi_instr *a, const bi_instr *b)
{
   const size_t head = offsetof(bi_instr, op);

   return a->nr_dests == b->nr_dests && a->nr_srcs == b->nr_srcs &&
          memcmp((const char *)a + head, (const char *)b + head,
                 sizeof(bi_instr) - head) == 0 &&
          bi_indices_same(a->dest, b->dest, a->nr_dests) &&
          bi_indices_same(a->src, b->src, a->nr_srcs);
}

/* ctx 现在各块的指令与 state 里的逐条相同 */
bool
bi_ir_state_same_instrs(bi_context *ctx, const struct bi_ir_state *state)
{
   bi_foreach_block(ctx, block) {
      const struct list_head *other = &state->instrs[block->index];
      const struct list_head *pos = other->next;

      bi_foreach_instr_in_block(block, I) {
         if (pos == other || !bi_instr_same(I, (const bi_instr *)pos))
            return false;
         pos = pos->next;
      }

      if (pos != other)
         return false;
   }

   return true;
}

/* 释放 state 里的指令：这一份不再换回 ctx 时用。指令挂在 ctx 上，不释放也会随
 * ctx 一起释放，只是在编译结束之前一直占着内存 */
void
bi_ir_state_free_instrs(struct bi_ir_state *state)
{
   for (unsigned i = 0; i < state->num_blocks; ++i) {
      list_for_each_entry_safe(bi_instr, I, &state->instrs[i], link) {
         list_del(&I->link);
         ralloc_free(I);
      }
   }
}

/*
 * 64 个寄存器分配不成时的逐次溢出。两种选溢出对象的规则在不同的着色器上各有
 * 胜负，所以从同一个起点各做一遍，留下溢出代价小的一遍；相等时留
 * BI_SPILL_RULE_CONSTRAINTS 的一遍。这样溢出代价不会高于只用其中任何一种规则。
 * 返回留下的一遍的解，两遍都分配不成时返回 NULL。
 *
 * first 是起点的程序按 64 个寄存器分配不成的结果，各块的活跃性是它求的那一份，
 * 交给本函数释放。两遍的第一轮都从它开始，不再各自从头分配一次：从头分配只取决
 * 于程序，结果与它相同。
 */
static struct lcra_state *
bi_allocate_best_spilling(bi_context *ctx, const uint32_t *depths,
                          unsigned *spill_count, uint64_t cost_limit,
                          struct lcra_state *first)
{
   void *mem_ctx = ralloc_context(NULL);
   struct bi_ir_state other = bi_ir_state_clone(ctx, mem_ctx);
   struct lcra_state *first_copy = lcra_clone(first);
   struct bi_ra_liveness start_liveness;

   bi_ra_liveness_save(ctx, &start_liveness, mem_ctx);

   /* cost_limit 是调用方已经有的另一种结果的溢出代价：两遍里哪一遍超过它
    * 就停下，都超过时返回 NULL */
   unsigned weighted_count = *spill_count;
   struct lcra_state *weighted =
      bi_allocate_with_spilling(ctx, BI_SPILL_RULE_COST_WEIGHTED, depths,
                                cost_limit, &weighted_count, first);
   const uint64_t weighted_cost =
      weighted ? bi_calc_spill_cost(ctx, depths) : cost_limit;

   /* ctx 回到起点，other 里是加权规则的结果；活跃性也回到起点的 */
   bi_ir_state_swap(ctx, &other);
   bi_ra_liveness_restore(ctx, &start_liveness);

   /* 这一遍的代价一超过加权规则的结果就停下：它已经不会被留下 */
   unsigned plain_count = *spill_count;
   struct lcra_state *plain =
      bi_allocate_with_spilling(ctx, BI_SPILL_RULE_CONSTRAINTS, depths,
                                weighted_cost, &plain_count, first_copy);

   struct lcra_state *kept = plain;
   *spill_count = plain_count;

   if (!plain) {
      bi_ir_state_swap(ctx, &other);
      kept = weighted;
      *spill_count = weighted_count;
   } else if (weighted) {
      lcra_free(weighted);
   }

   /* other 里是没有留下的一遍 */
   bi_ir_state_free_instrs(&other);
   ralloc_free(mem_ctx);
   return kept;
}

/*
 * 溢出自检的一个核对点：snap 不为 NULL（BIFROST_MESA_DEBUG=spillcheck）时核对
 * 现在的程序，不通过就中止编译。
 */
static void
bi_spill_check_or_abort(bi_context *ctx, struct bi_spill_check *snap,
                        const char *stage)
{
   if (!snap || bi_spill_check_run(ctx, snap, stage))
      return;

   if (bifrost_debug & BIFROST_DBG_VERBOSE)
      bi_print_shader(ctx, stderr);

   fprintf(stderr, "bi_spill_check: failed after %s\n", stage);
   abort();
}

/* 从预溢出之后走到分配完成的一遍的结果 */
struct bi_alloc_result {
   /* 分配成时的解，分配不成时为 NULL */
   struct lcra_state *l;

   /* 线程栈已用的字节数 */
   unsigned spill_count;

   /* 用到的寄存器堆：32 个或 BI_MAX_REGS 个 */
   unsigned work_reg_count;

   /* 分配成时指令的溢出代价 */
   uint64_t cost;

   /* 64 个寄存器一次分配不成，做了逐次溢出 */
   bool iterative;
};

/*
 * 从 SSA 形式的程序走到分配完成：出 SSA、向量降级、先按 32 个寄存器再按 64 个
 * 分配，分配不成做逐次溢出。
 *
 * spilled：程序做过 SSA 预溢出。rename_reloads：预溢出的各次取回先起新名字
 * （bi_repair_ssa），只在 spilled 时用。cost_limit：逐次溢出的代价超过它就
 * 放弃，结果的 l 为 NULL。snap 是预溢出之前拍的自检快照，可以为 NULL。
 */
static struct bi_alloc_result
bi_allocate_from_ssa(bi_context *ctx, bool spilled, bool rename_reloads,
                     unsigned spill_count, const uint32_t *depths,
                     uint64_t cost_limit, struct bi_spill_check *snap)
{
   struct bi_alloc_result res = {.spill_count = spill_count};
   bool success = false;

   if (rename_reloads)
      bi_repair_ssa(ctx);

   /* 64 位的源要占相邻的一对寄存器，va_lower_split_64bit 为此让两个字来自
    * 同一条 SPLIT。预溢出把其中一个字单独放进线程栈、再取回之后，取回的值
    * 不再是那条 SPLIT 的目的：重新配一次对，已经配好的源不动。
    */
   if (spilled && ctx->arch >= 9)
      va_lower_split_64bit(ctx);

   if (spilled)
      bi_spill_check_or_abort(ctx, snap, "SSA spilling");

   /* Lower tied operands. SSA is broken from here on. */
   unsigned first_reg = bi_out_of_ssa(ctx);
   bi_spill_check_or_abort(ctx, snap, "out of SSA");

   bi_lower_vector(ctx, first_reg);
   bi_coalesce_tied(ctx);
   squeeze_index(ctx);

   /* 自检的第二段：分配失败后的逐次溢出 */
   struct bi_spill_check *lcra_snap =
      snap ? bi_spill_check_begin(ctx) : NULL;

   /* Try with reduced register pressure to improve thread count */
   if (ctx->arch >= 7) {
      res.l = bi_allocate_registers(ctx, &success, false);

      ctx->spill_stats.ra32_ok = success;

      if (success)
         res.work_reg_count = 32;
   }

   /* 下面只能用 64 个寄存器。SSA 预溢出的访存已经让溢出代价超过上限时，这一
    * 遍分配得成也比调用方手里的结果差（线程数不多，代价更高），不必再分配 */
   if (!success && cost_limit != UINT64_MAX &&
       bi_calc_spill_cost(ctx, depths) > cost_limit) {
      if (res.l)
         lcra_free(res.l);
      res.l = NULL;
      ralloc_free(lcra_snap);
      return res;
   }

   /* Otherwise, use the register file and spill until we succeed */
   if (!success) {
      /* 按 32 个寄存器分配过时沿用它记好的干涉 */
      if (res.l) {
         success = bi_reallocate_full_regs(ctx, res.l);
         if (bifrost_debug & BIFROST_DBG_SPILLCHECK)
            bi_check_reallocation(ctx, res.l, success);
      } else {
         res.l = bi_allocate_registers(ctx, &success, true);
      }

      if (!success) {
         res.iterative = true;
         res.l = bi_allocate_best_spilling(ctx, depths, &res.spill_count,
                                           cost_limit, res.l);
         success = res.l != NULL;
      }

      res.work_reg_count = BI_MAX_REGS;
   }

   if (success) {
      res.cost = bi_calc_spill_cost(ctx, depths);
      bi_spill_check_or_abort(ctx, lcra_snap, "LCRA spilling");
   }

   ralloc_free(lcra_snap);
   return res;
}

bool
bi_register_allocate(bi_context *ctx, const struct bi_alloc_config *cfg,
                     uint64_t cost_limit)
{
   const bool check = bifrost_debug & BIFROST_DBG_SPILLCHECK;
   bool spilled = false;

   /* Number of bytes of memory we've spilled into. 起点的对齐由调用点负责：
    * bifrost_compile.c 给出的 info->tls_size 已向上对齐到 16 字节（见那里的
    * ALIGN_POT(nir->scratch_size, PAN_SCRATCH_TLS_ROW)），16 字节宽的溢出槽因此
    * 落在 packed TLS 的行首；这里不再重复对齐这一处，只在末尾把整段对齐一次。 */
   unsigned spill_count = ctx->info.tls_size;

   if (ctx->arch >= 9)
      va_lower_split_64bit(ctx);

   /* 自检的第一段：从预溢出之前到出 SSA 之后 */
   struct bi_spill_check *snap = check ? bi_spill_check_begin(ctx) : NULL;

   /* get estimate of register demand (must be done in SSA form)
    * and do a preliminary spill; this doesn't have to be perfect,
    * since register allocation can spill too, but RA is really slow
    * so the closer we get to having enough registers free, the better
    */
   if (!(bifrost_debug & BIFROST_DBG_NOSSARA)) {
      unsigned regs_to_use = BI_MAX_REGS;

      /* 混合着色器不能溢出，按满寄存器堆估 */
      if (!ctx->inputs->is_blend) {
         if (bifrost_debug & BIFROST_DBG_SPILL)
            regs_to_use = 16;
         else if (cfg->ssa_spill_regs)
            regs_to_use = cfg->ssa_spill_regs;
      }
      bool verbose = bifrost_debug & BIFROST_DBG_VERBOSE;

      bi_compute_liveness_ssa(ctx);
      if (verbose) {
         bi_print_shader(ctx, stdout);
      }
      unsigned register_demand = bi_calc_register_demand(ctx);
      ctx->spill_stats.demand = register_demand;
      if (register_demand > regs_to_use) {
         /* spill registers if we can */
         if (ctx->inputs->is_blend)
            UNREACHABLE("Blend shaders may not spill");

         spill_count = bi_spill_ssa(ctx, regs_to_use, spill_count);
         spilled = true;

         /* By default, we use packed TLS addressing on Valhall.
          * We cannot cross 16 byte boundaries with packed TLS
          * addressing. Align to ensure this doesn't happen. This
          * could be optimized a bit.
          */
         if (ctx->arch >= 9) {
            if (spill_count > BI_VALHALL_TL_MAX_SIZE) {
               mesa_loge("bifrost: %s %s: Valhall thread-local size 0x%x "
                         "exceeds representable limit 0x%x",
                         _mesa_shader_stage_to_string(ctx->stage),
                         bi_shader_name(ctx), spill_count,
                         BI_VALHALL_TL_MAX_SIZE);
               abort();
            }
            spill_count = ALIGN_POT(spill_count, 16);
         }
         if (verbose) {
            printf("\nspill_registers=%d\n", spill_count);
            bi_print_shader(ctx, stdout);
         }
      }
   }

   /* 循环深度只取决于控制流图，分配不增删块：求一次，选溢出对象与统计都用它 */
   void *depths_ctx = ralloc_context(NULL);
   const uint32_t *depths = bi_calc_block_loop_depths(ctx, depths_ctx);
   struct bi_alloc_result res;

   if (!spilled) {
      res = bi_allocate_from_ssa(ctx, false, false, spill_count, depths,
                                 cost_limit, snap);
   } else {
      /*
       * 预溢出的取回把值定义成它原来的名字，一个被溢出的值有几处定义。出
       * SSA 之后寄存器分配把一个名字当一个结点：这些定义要用同一个寄存器，
       * 干涉是各段的并集，预溢出压到上限以内的需求在分配时又高出去。
       *
       * bi_repair_ssa 给不与别的定义汇合的取回各起一个新名字，各段分开
       * 分配。多数着色器这样分配得成，或逐次溢出的代价低得多；也有着色器
       * 相反：结点切细之后逐次溢出每一轮腾出的寄存器少，代价反而高。所以
       * 先按"起新名字"做一遍，它进了逐次溢出时再从同一个起点按"不起新名字"
       * 做一遍，留下溢出代价小的一遍，相等时留前一遍。两遍都是同一个程序的
       * 合法分配，读到的值相同（各自由溢出自检核对）。
       *
       * 第二遍的逐次溢出代价一超过第一遍就停下。两遍都受 cost_limit 限制。
       */
      void *mem_ctx = ralloc_context(NULL);
      struct bi_ir_state other = bi_ir_state_clone(ctx, mem_ctx);

      res = bi_allocate_from_ssa(ctx, true, true, spill_count, depths,
                                 cost_limit, snap);

      if (res.iterative || !res.l) {
         /* ctx 回到预溢出之后的起点，other 里是第一遍的结果 */
         bi_ir_state_swap(ctx, &other);

         struct bi_alloc_result alt = bi_allocate_from_ssa(
            ctx, true, false, spill_count, depths,
            res.l ? MIN2(res.cost, cost_limit) : cost_limit, snap);

         if (alt.l && (!res.l || alt.cost < res.cost)) {
            if (res.l)
               lcra_free(res.l);

            res = alt;
         } else {
            if (alt.l)
               lcra_free(alt.l);

            bi_ir_state_swap(ctx, &other);
         }
      }

      /* other 里是没有用上的起点，或没有留下的一遍 */
      bi_ir_state_free_instrs(&other);
      ralloc_free(mem_ctx);
   }

   ralloc_free(snap);

   if (!res.l) {
      /* 给了上限时放弃是正常的结果。不限时分配不成是编译器的缺陷：写出原因，
       * 调用方（bi_schedule_and_allocate_best）中止 */
      if (cost_limit == UINT64_MAX) {
         mesa_loge("bifrost: %s %s: register allocation failed without a cost "
                   "limit (ssa_spill_regs %u, register demand %u, LCRA spill "
                   "rounds %u, SSA spills %u)",
                   _mesa_shader_stage_to_string(ctx->stage), bi_shader_name(ctx),
                   cfg->ssa_spill_regs, ctx->spill_stats.demand,
                   ctx->spill_stats.lcra_rounds, ctx->spill_stats.ssa_spills);
      }

      ralloc_free(depths_ctx);
      return false;
   }

   ctx->info.work_reg_count = res.work_reg_count;

   bi_gather_spill_stats(ctx, depths);
   ralloc_free(depths_ctx);

   spill_count = res.spill_count;

   if (ctx->arch >= 9) {
      if (spill_count > BI_VALHALL_TL_MAX_SIZE) {
         mesa_loge("bifrost: %s %s: Valhall thread-local size 0x%x exceeds "
                   "representable limit 0x%x",
                   _mesa_shader_stage_to_string(ctx->stage),
                   bi_shader_name(ctx), spill_count, BI_VALHALL_TL_MAX_SIZE);
         abort();
      }
      spill_count = ALIGN_POT(spill_count, 16);
   }
   ctx->info.tls_size = spill_count;
   bi_install_registers(ctx, res.l);

   lcra_free(res.l);
   return true;
}
