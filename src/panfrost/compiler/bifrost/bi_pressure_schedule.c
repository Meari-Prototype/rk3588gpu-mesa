/*
 * Copyright (C) 2022 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

/* Bottom-up local scheduler to reduce register pressure */

#include "util/dag.h"
#include "util/set.h"
#include "compiler.h"

struct sched_ctx {
   /* Dependency graph */
   struct dag *dag;

   /* Live set */
   BITSET_WORD *live;
};

struct sched_node {
   struct dag_node dag;

   /* Instruction this node represents */
   bi_instr *instr;
};

static void
add_dep(struct sched_node *a, struct sched_node *b)
{
   if (a && b)
      dag_add_edge(&a->dag, &b->dag, 0);
}

/*
 * 访存之间的依赖。调度只在一个块里重排，没有别名分析，任何两次访存都按"可能
 * 是同一处"处理。依赖只加在这几种先后上：
 *
 * - 读排在它之前最近的一个写之后（先写后读）。
 * - 写排在它之前的每一条读之后（先读后写），并排在之前最近的一个写之后（写与
 *   写）。
 * - 原子操作、屏障、丢弃与调度屏障（scheduling_barrier 的 NOP）当作既读又写：
 *   排在之前的全部读与写之后，之后的读与写都排在它之后。
 * - load_reorderable 为假的读（原子读、易变的读，以及发射处不知道访问标记的
 *   读）彼此保持程序次序。
 *
 * 读与读之间不加别的依赖：读不改内存，同一个线程的两条读交换先后，读到的值
 * 不变（理由见 bifrost_compile.c 的 bi_access_load_reorderable）。早先的写法
 * 让每条读依赖上一条读，把一个块里的读串成一条链：写只依赖最后一条读，经这条
 * 链才排在更早的读之后。链同时把读与读的先后也固定了，压力调度不能把读挪到
 * 用它的指令旁边，读出的值从读到用一直占着寄存器。现在写直接依赖它之前的每一
 * 条读，读与读之间的先后放开。
 *
 * "之前的每一条读"不必逐条加边：一个写依赖了它之前的全部读，排在这个写之后
 * 指令也就排在那些读之后，写与写之间又有依赖。因此只记"还没有被任何写依赖
 * 读"（reads），每遇到一个写就让它依赖其中每一条，然后清空。ATEST 排在之前
 * 写之后、不依赖之前的读，不清空 reads。
 */
struct mem_deps {
   /* 最近一个写内存的指令（写、原子操作、屏障、丢弃、调度屏障、ATEST）。
    * 其后的读与写都依赖它 */
   struct sched_node *last_write;

   /* 还没有被任何写依赖的读，struct sched_node * 的数组 */
   struct util_dynarray reads;

   /* 最近一条要保持程序次序的读 */
   struct sched_node *last_ordered_read;
};

static void
mem_read(struct mem_deps *m, struct sched_node *node, bool chain_reads)
{
   add_dep(node, m->last_write);

   if (chain_reads || !node->instr->load_reorderable) {
      add_dep(node, m->last_ordered_read);
      m->last_ordered_read = node;
   }

   util_dynarray_append(&m->reads, node);
}

/* 写、原子操作、屏障、丢弃与调度屏障 */
static void
mem_write(struct mem_deps *m, struct sched_node *node)
{
   util_dynarray_foreach(&m->reads, struct sched_node *, read)
      add_dep(node, *read);

   util_dynarray_clear(&m->reads);
   add_dep(node, m->last_write);
   m->last_write = node;
}

/*
 * chain_reads 为真时全部读都按程序次序串起来，得到的图比为假时多出读与读之间
 * 边，同样正确，只是约束更多。pressure_schedule_block 两种图各排一遍。
 */
static struct dag *
create_dag(bi_context *ctx, bi_block *block, void *memctx, bool chain_reads)
{
   struct dag *dag = dag_create(ctx);

   struct sched_node **last_write =
      calloc(ctx->ssa_alloc, sizeof(struct sched_node *));
   struct sched_node *coverage = NULL;
   struct sched_node *preload = NULL;

   struct mem_deps mem = {0};
   util_dynarray_init(&mem.reads, memctx);

   bi_foreach_instr_in_block(block, I) {
      /* Leave branches at the end */
      if (I->op == BI_OPCODE_JUMP || bi_get_opcode_props(I)->branch)
         break;

      assert(I->branch_target == NULL);

      struct sched_node *node = rzalloc(memctx, struct sched_node);
      node->instr = I;
      dag_init_node(dag, &node->dag);

      /* Reads depend on writes, no other hazards in SSA */
      bi_foreach_ssa_src(I, s)
         add_dep(node, last_write[I->src[s].value]);

      bi_foreach_dest(I, d)
         last_write[I->dest[d].value] = node;

      add_dep(node, preload);

      switch (bi_get_opcode_props(I)->message) {
      case BIFROST_MESSAGE_LOAD:
         /* Regular memory loads needs to be serialized against
          * other memory access. However, UBO memory is read-only
          * so it can be moved around freely.
          *
          * 纹素缓冲的读（LD_CVT）的 NIR 访问标记在降级时丢掉，
          * load_reorderable 为假，彼此保持程序次序。
          */
         if (I->seg != BI_SEG_UBO)
            mem_read(&mem, node, chain_reads);

         break;

      case BIFROST_MESSAGE_ATTRIBUTE:
         /* Regular attribute loads can be reordered, but
          * writeable attributes can't be. Our one use of
          * writeable attributes are images.
          */
         if ((I->op == BI_OPCODE_LD_TEX) || (I->op == BI_OPCODE_LD_TEX_IMM) ||
             (I->op == BI_OPCODE_LD_ATTR_TEX))
            mem_read(&mem, node, chain_reads);

         break;

      case BIFROST_MESSAGE_STORE:
         assert(I->seg != BI_SEG_UBO);
         mem_write(&mem, node);
         break;

      case BIFROST_MESSAGE_ATOMIC:
      case BIFROST_MESSAGE_BARRIER:
         mem_write(&mem, node);
         break;

      case BIFROST_MESSAGE_BLEND:
      case BIFROST_MESSAGE_Z_STENCIL:
      case BIFROST_MESSAGE_TILE:
         add_dep(node, coverage);
         coverage = node;
         break;

      case BIFROST_MESSAGE_ATEST:
         /* ATEST signals the end of shader side effects
          *
          * 它只排在之前的写之后，不依赖之前的读，因此不清空 mem.reads：
          * 下一个写仍依赖这些读。
          */
         add_dep(node, mem.last_write);
         mem.last_write = node;

         /* ATEST also updates coverage */
         add_dep(node, coverage);
         coverage = node;
         break;
      default:
         break;
      }

      if (I->op == BI_OPCODE_DISCARD_F32) {
         /* Serialize against ATEST */
         add_dep(node, coverage);
         coverage = node;
      }
      if (I->op == BI_OPCODE_DISCARD_F32 ||
          bi_is_scheduling_barrier(I)) {
         /* Serialize against memory operations and barriers.
          *
          * TODO: This is *not* quite sufficient in the case of a scheduling
          * barrier. We need to serialize against *all* operations with
          * side-effects in that case.
          */
         mem_write(&mem, node);
      }
      if ((I->op == BI_OPCODE_PHI) ||
          (I->op == BI_OPCODE_MOV_I32 &&
           I->src[0].type == BI_INDEX_REGISTER)) {
         preload = node;
      }
   }

   free(last_write);
   util_dynarray_fini(&mem.reads);

   return dag;
}

/*
 * Calculate the change in register pressure from scheduling a given
 * instruction. Equivalently, calculate the difference in the number of live
 * registers before and after the instruction, given the live set after the
 * instruction. This calculation follows immediately from the dataflow
 * definition of liveness:
 *
 *      live_in = (live_out - KILL) + GEN
 */
static signed
calculate_pressure_delta(bi_instr *I, BITSET_WORD *live)
{
   signed delta = 0;

   /* Destinations must be unique */
   bi_foreach_dest(I, d) {
      if (BITSET_TEST(live, I->dest[d].value))
         delta -= bi_count_write_registers(I, d);
   }

   bi_foreach_ssa_src(I, src) {
      /* Filter duplicates */
      bool dupe = false;

      for (unsigned i = 0; i < src; ++i) {
         if (bi_is_equiv(I->src[i], I->src[src])) {
            dupe = true;
            break;
         }
      }

      if (!dupe && !BITSET_TEST(live, I->src[src].value))
         delta += bi_count_read_registers(I, src);
   }

   return delta;
}

/*
 * Choose the next instruction, bottom-up. For now we use a simple greedy
 * heuristic: choose the instruction that has the best effect on liveness.
 */
static struct sched_node *
choose_instr(struct sched_ctx *s)
{
   int32_t min_delta = INT32_MAX;
   struct sched_node *best = NULL;

   list_for_each_entry(struct sched_node, n, &s->dag->heads, dag.link) {
      int32_t delta = calculate_pressure_delta(n->instr, s->live);

      if (delta < min_delta) {
         best = n;
         min_delta = delta;
      }
   }

   return best;
}

/* 一个块的一种次序的压力 */
struct sched_cost {
   /* 最大压力。从块尾往上数，以块尾活着的值为 0，各种次序差同一个常数 */
   signed max;

   /* 逐条指令之前活着的寄存器数超出 BI_MAX_REGS 的部分之和。超出的部分要由
    * SSA 预溢出放进线程栈 */
   uint64_t excess;
};

/*
 * 按依赖图自下而上贪心地排一遍，不改块：schedule 依次是自下而上选出的结点。
 * live_out_regs 是块尾活着的值占的寄存器数，用来把压力换算成寄存器数。
 */
static struct sched_cost
greedy_schedule(bi_context *ctx, bi_block *block, struct sched_ctx *s,
                signed live_out_regs, struct sched_node **schedule)
{
   /* off by a constant, that's ok */
   struct sched_cost cost = {0};
   signed pressure = 0;
   unsigned nr_ins = 0;

   memcpy(s->live, block->ssa_live_out, BITSET_BYTES(ctx->ssa_alloc));

   while (!list_is_empty(&s->dag->heads)) {
      struct sched_node *node = choose_instr(s);
      pressure += calculate_pressure_delta(node->instr, s->live);
      cost.max = MAX2(pressure, cost.max);
      cost.excess += MAX2(live_out_regs + pressure - BI_MAX_REGS, 0);
      dag_prune_head(s->dag, &node->dag);

      schedule[nr_ins++] = node;
      bi_liveness_ins_update_ssa(s->live, node->instr);
   }

   return cost;
}

/* 超出 BI_MAX_REGS 的部分少的好，相同时最大压力低的好 */
static bool
cost_better(struct sched_cost a, struct sched_cost b)
{
   if (a.excess != b.excess)
      return a.excess < b.excess;
   return a.max < b.max;
}

/*
 * 一个块的次序在三种里选：原次序；读串成链的图（create_dag 的 chain_reads
 * 为真）上贪心排出的次序；读与读之间不加依赖的图上贪心排出的次序。
 *
 * 前两种之间按原有的规则：贪心的最大压力低于原次序才用贪心的。第三种只在块里
 * 有两条以上可以交换先后的读时才排，并且要比前两种选出的那一种好
 * （cost_better），最大压力也要低于原次序。原因：贪心不随余地单调变好。读的
 * 先后放开之后，它在少数块上排出的次序最大压力略低，超出 64 个寄存器的部分却
 * 更多、持续更久，SSA 预溢出要多存多取：一个 flash_attn 着色器的一个块，原次序
 * 最大压力 246、超出部分 280194，放开之后 241、288505，溢出代价由 17170 升到
 * 25820。按超出部分比较之后这个块保留原次序。寄存器够用的块超出部分都是 0，
 * 只比最大压力。
 *
 * 前两种的规则不变，没有可以交换先后的读的块排出的次序与读串成链时相同。
 *
 * cfg 换掉其中两处规则（见 struct bi_alloc_config）pressure_excess_first 时
 * 前两种之间也按 cost_better 比；pressure_chain_reads 时不排第三种。块内超出
 * 部分少不一定预示 SSA 预溢出与逐次溢出之后的结果好，几种规则在不同的着色器上
 * 各有胜负，由 bi_compile_variant_nir 各编一遍取优。
 */
static void
pressure_schedule_block(bi_context *ctx, bi_block *block, BITSET_WORD *live,
                        const uint8_t *widths, void *memctx,
                        const struct bi_alloc_config *cfg)
{
   /* off by a constant, that's ok */
   signed pressure = 0;
   signed orig_max_pressure = 0;
   unsigned nr_ins = 0;
   unsigned nr_reorderable_reads = 0;
   signed live_out_regs = 0;

   {
      unsigned i;
      BITSET_FOREACH_SET(i, block->ssa_live_out, ctx->ssa_alloc)
         live_out_regs += widths[i];
   }

   memcpy(live, block->ssa_live_out, BITSET_BYTES(ctx->ssa_alloc));

   struct sched_cost orig = {0};
   bi_foreach_instr_in_block_rev(block, I) {
      pressure += calculate_pressure_delta(I, live);
      orig_max_pressure = MAX2(pressure, orig_max_pressure);
      orig.excess += MAX2(live_out_regs + pressure - BI_MAX_REGS, 0);
      bi_liveness_ins_update_ssa(live, I);
      nr_ins++;
      nr_reorderable_reads += I->load_reorderable;
   }
   orig.max = orig_max_pressure;

   struct sched_node **schedule = calloc(nr_ins, sizeof(struct sched_node *));
   struct sched_ctx s = {.dag = create_dag(ctx, block, memctx, true),
                         .live = live};
   struct sched_cost cost =
      greedy_schedule(ctx, block, &s, live_out_regs, schedule);

   /* 用不用贪心排出的次序，缺省的标准与上游相同 */
   bool have = cfg->pressure_excess_first ? cost_better(cost, orig)
                                          : cost.max < orig_max_pressure;
   if (!have)
      cost = orig;

   if (nr_reorderable_reads >= 2 && !cfg->pressure_chain_reads) {
      struct sched_node **unchained =
         calloc(nr_ins, sizeof(struct sched_node *));
      s.dag = create_dag(ctx, block, memctx, false);
      struct sched_cost unchained_cost =
         greedy_schedule(ctx, block, &s, live_out_regs, unchained);

      if (unchained_cost.max < orig_max_pressure &&
          cost_better(unchained_cost, cost)) {
         free(schedule);
         schedule = unchained;
         cost = unchained_cost;
         have = true;
      } else {
         free(unchained);
      }
   }

   /* Bail if it looks like it's worse */
   if (!have) {
      free(schedule);
      return;
   }

   /* Apply the schedule */
   for (unsigned i = 0; i < nr_ins && schedule[i]; ++i) {
      bi_remove_instruction(schedule[i]->instr);
      list_add(&schedule[i]->instr->link, &block->instructions);
   }

   free(schedule);
}

void
bi_pressure_schedule(bi_context *ctx, const struct bi_alloc_config *cfg)
{
   bi_compute_liveness_ssa(ctx);
   void *memctx = ralloc_context(ctx);
   BITSET_WORD *live =
      ralloc_array(memctx, BITSET_WORD, BITSET_WORDS(ctx->ssa_alloc));

   /* 各值占几个寄存器，用来把块尾活着的值换算成寄存器数 */
   uint8_t *widths = rzalloc_array(memctx, uint8_t, ctx->ssa_alloc);
   bi_foreach_instr_global(ctx, I) {
      bi_foreach_ssa_dest(I, d)
         widths[I->dest[d].value] = bi_count_write_registers(I, d);
   }

   bi_foreach_block(ctx, block)
      pressure_schedule_block(ctx, block, live, widths, memctx, cfg);

   ralloc_free(memctx);
}

/*
 * 单测用：按 create_dag 的规则给 block 建依赖图，不改块。*order 依次是参与调度
 * 指令（块尾分支之前的全部指令），返回它们的条数 n；(*deps)[i * n + j] 为真
 * 表示第 i 条直接依赖第 j 条，即第 i 条必须排在第 j 条之后。两个数组分配在
 * memctx 上。
 */
unsigned
bi_pressure_schedule_deps(bi_context *ctx, bi_block *block, void *memctx,
                          bi_instr ***order, bool **deps)
{
   void *dagctx = ralloc_context(NULL);
   struct dag *dag = create_dag(ctx, block, dagctx, false);
   unsigned n = 0;

   bi_foreach_instr_in_block(block, I) {
      if (I->op == BI_OPCODE_JUMP || bi_get_opcode_props(I)->branch)
         break;
      n++;
   }

   *order = ralloc_array(memctx, bi_instr *, n);
   *deps = rzalloc_array(memctx, bool, n * n);

   unsigned i = 0;
   bi_foreach_instr_in_block(block, I) {
      if (i == n)
         break;
      (*order)[i++] = I;
   }

   /* 从 heads 出发沿边走遍全部结点；结点没有序号，按指令在 order 里的位置
    * 换算 */
   struct util_dynarray stack;
   util_dynarray_init(&stack, dagctx);
   list_for_each_entry(struct sched_node, head, &dag->heads, dag.link)
      util_dynarray_append(&stack, head);

   struct set *seen = _mesa_pointer_set_create(dagctx);
   while (util_dynarray_num_elements(&stack, struct sched_node *)) {
      struct sched_node *node = util_dynarray_pop(&stack, struct sched_node *);
      if (_mesa_set_search(seen, node))
         continue;
      _mesa_set_add(seen, node);

      unsigned from = 0;
      while ((*order)[from] != node->instr)
         from++;

      util_dynarray_foreach(&node->dag.edges, struct dag_edge, edge) {
         struct sched_node *child = (struct sched_node *)edge->child;
         unsigned to = 0;
         while ((*order)[to] != child->instr)
            to++;

         (*deps)[from * n + to] = true;
         util_dynarray_append(&stack, child);
      }
   }

   ralloc_free(dagctx);
   return n;
}
