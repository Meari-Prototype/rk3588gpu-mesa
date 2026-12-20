/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * SSA 预溢出（bi_spill_ssa）的单测。
 *
 * 每个用例用 bi_builder 直接造中间表示，寄存器的需求高于给预溢出的上限 k，
 * 调 bi_spill_ssa 之后逐条指令核对插入的存与取，再用溢出自检
 * （bi_spill_check）核一遍每条指令读到的仍是原来的值。
 *
 * 预溢出的取回沿用被溢出的值原来的名字。其后 bi_repair_ssa 给各次取回起新
 * 名字：不与别的定义汇合的取回各成一个新值，能汇合到一起的几处定义共用一个
 * 名字（不留 phi）。后几个用例直接造"取回沿用原名"的中间表示，核
 * bi_repair_ssa 的结果。
 * 文档：UMC-CC-COMP
 */

#include <stdio.h>
#include <stdlib.h>

#include "util/set.h"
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

/* 预溢出到 k 个寄存器，前后各拍一次自检 */
static void
spill_and_check(bi_context *ctx, unsigned k, const char *name)
{
   struct bi_spill_check *snap = bi_spill_check_begin(ctx);

   /* bit_block 造的块没有支配边界的集合，预溢出求支配关系时要用 */
   bi_foreach_block(ctx, block)
      _mesa_pointer_set_init(&block->dom_frontier, ctx);

   bi_compute_liveness_ssa(ctx);
   bi_spill_ssa(ctx, k, 0);
   bi_repair_ssa(ctx);

   CHECK(bi_spill_check_run(ctx, snap, name),
         "%s: bi_spill_check failed after bi_spill_ssa", name);
   ralloc_free(snap);
}

static void
report(bi_context *ctx, const char *name, int before)
{
   if (failures != before) {
      printf("%s: shader after bi_spill_ssa:\n", name);
      bi_print_shader(ctx, stdout);
   }
}

static bool
is_ssa_spill_access(const bi_instr *I)
{
   return I->seg == BI_SEG_TL && I->tl_origin == BI_TL_SPILL_SSA;
}

/* 读到的值都有定义；single 为真时另核每个值恰有一处定义（SSA 形式） */
static void
check_defs(bi_context *ctx, const char *name, bool single)
{
   unsigned *defs = calloc(ctx->ssa_alloc + 1, sizeof(unsigned));

   bi_foreach_instr_global(ctx, I) {
      bi_foreach_ssa_dest(I, d)
         defs[I->dest[d].value]++;
   }

   for (unsigned v = 0; v < ctx->ssa_alloc && single; ++v) {
      CHECK(defs[v] <= 1, "%s: value %u is defined %u times", name, v,
            defs[v]);
   }

   bi_foreach_instr_global(ctx, I) {
      bi_foreach_ssa_src(I, s) {
         CHECK(defs[I->src[s].value] >= 1, "%s: value %u is read but not defined",
               name, I->src[s].value);
      }
   }

   free(defs);
}

static unsigned
count_phis(bi_block *block)
{
   unsigned n = 0;

   bi_foreach_phi_in_block(block, I)
      n++;

   return n;
}

/*
 * 占 4 个寄存器的值被溢出：存与取都要按 4 个字做。只存、取第一个字的话，
 * 另外 3 个寄存器一直占着，预溢出记在账上的"腾出 4 个寄存器"没有发生，分配
 * 时的需求仍高于上限。
 *
 * 一个块：先造出 4 个寄存器宽的值 wide，再让 8 个标量同时活着（上限是 8 个
 * 寄存器），最后才读 wide。wide 的下次使用最远，被选去溢出。
 */
static void
test_wide_value_spilled_whole(void *memctx)
{
   const char *name = "wide_value_spilled_whole";
   int before = failures;
   bi_builder *b = test_builder(memctx);
   bi_context *ctx = b->shader;

   /* 标量都由两个寄存器源的加法得到：源是常量的值会被到场重算，不溢出 */
   bi_index c = bi_iadd_imm_i32(b, bi_zero(), 1);
   bi_index t = bi_iadd_u32(b, c, c, false);

   bi_instr *collect = bi_collect_i32_to(b, bi_temp(ctx), 4);

   for (unsigned i = 0; i < 4; ++i)
      collect->src[i] = t;

   bi_index a[8];

   a[0] = bi_iadd_u32(b, t, t, false);
   for (unsigned i = 1; i < 8; ++i)
      a[i] = bi_iadd_u32(b, a[i - 1], a[i - 1], false);

   bi_index sum = a[0];

   for (unsigned i = 1; i < 8; ++i)
      sum = bi_iadd_u32(b, sum, a[i], false);

   bi_instr *use =
      bi_store_i128(b, collect->dest[0], sum, bi_zero(), BI_SEG_WLS, 0);

   spill_and_check(ctx, 8, name);

   bi_instr *store = NULL, *reload = NULL;
   unsigned narrow = 0;

   bi_foreach_instr_global(ctx, I) {
      if (!is_ssa_spill_access(I))
         continue;

      if (I->op == BI_OPCODE_STORE_I128 &&
          bi_is_equiv(I->src[0], collect->dest[0]))
         store = I;
      else if (I->op == BI_OPCODE_LOAD_I128 &&
               bi_is_equiv(I->dest[0], use->src[0]))
         reload = I;
      else if (I->op == BI_OPCODE_STORE_I32 &&
               bi_is_equiv(I->src[0], collect->dest[0]))
         narrow++;
   }

   CHECK(store != NULL, "%s: the 4-register value is not stored as 128 bits",
         name);
   CHECK(reload != NULL,
         "%s: the 4-register value is not reloaded as 128 bits before its use",
         name);
   CHECK(narrow == 0, "%s: only the first word of the value is stored", name);

   if (store && reload) {
      CHECK(store->byte_offset == reload->byte_offset,
            "%s: store at %u, reload at %u", name, store->byte_offset,
            reload->byte_offset);
      CHECK(store->byte_offset % 16 == 0,
            "%s: the 128-bit slot at %u crosses a 16-byte boundary", name,
            store->byte_offset);
      CHECK(!bi_is_equiv(reload->dest[0], store->src[0]),
            "%s: the reload reuses the name of the spilled value", name);
   }

   /* 一个块里没有汇合：每个值仍然只有一处定义 */
   check_defs(ctx, name, true);
   report(ctx, name, before);
}

/*
 * 循环里的压力高于上限：循环之前算出、循环之后才读的 6 个值在循环里没有读，
 * 循环体自己要 7 个寄存器，上限是 8。预溢出之后核自检，再经过出 SSA 核一遍。
 */
static void
test_spill_around_loop(void *memctx)
{
   const char *name = "spill_around_loop";
   int before = failures;
   bi_builder *b = test_builder(memctx);
   bi_context *ctx = b->shader;

   bi_block *entry = list_first_entry(&ctx->blocks, bi_block, link);
   bi_block *header = bit_block(ctx);
   bi_block *latch = bit_block(ctx);
   bi_block *exit = bit_block(ctx);

   header->loop_header = true;
   bi_block_add_successor(entry, header);
   bi_block_add_successor(header, latch);
   bi_block_add_successor(header, exit);
   bi_block_add_successor(latch, header);

   bi_index c = bi_iadd_imm_i32(b, bi_zero(), 1);
   bi_index t = bi_iadd_u32(b, c, c, false);
   bi_index e[6];

   e[0] = bi_iadd_u32(b, t, t, false);
   for (unsigned i = 1; i < 6; ++i)
      e[i] = bi_iadd_u32(b, e[i - 1], e[i - 1], false);

   bi_index init = bi_iadd_u32(b, e[5], e[5], false);

   bi_builder hb = bi_init_builder(ctx, bi_after_block(header));
   bi_index acc = bi_temp(ctx);
   bi_instr *phi = bi_phi_to(&hb, acc, 2);
   bi_index m[6];

   m[0] = bi_iadd_u32(&hb, acc, acc, false);
   for (unsigned i = 1; i < 6; ++i)
      m[i] = bi_iadd_u32(&hb, m[i - 1], acc, false);

   bi_index next = m[0];

   for (unsigned i = 1; i < 6; ++i)
      next = bi_iadd_u32(&hb, next, m[i], false);

   bi_instr *branch = bi_branchz_i16(&hb, next, bi_zero(), BI_CMPF_NE);

   branch->branch_target = exit;
   phi->src[bi_predecessor_index(header, entry)] = init;
   phi->src[bi_predecessor_index(header, latch)] = next;

   bi_builder lb = bi_init_builder(ctx, bi_after_block(latch));

   bi_jump(&lb, bi_zero())->branch_target = header;

   bi_builder xb = bi_init_builder(ctx, bi_after_block(exit));
   bi_index r = bi_iadd_u32(&xb, e[0], acc, false);

   for (unsigned i = 1; i < 6; ++i)
      r = bi_iadd_u32(&xb, r, e[i], false);

   bi_store_i32(&xb, r, bi_zero(), bi_zero(), BI_SEG_WLS, 0);

   spill_and_check(ctx, 8, name);

   unsigned stores = 0, reloads = 0;

   bi_foreach_instr_global(ctx, I) {
      if (!is_ssa_spill_access(I))
         continue;

      stores += I->op == BI_OPCODE_STORE_I32;
      reloads += I->op == BI_OPCODE_LOAD_I32;
   }

   CHECK(stores > 0 && reloads > 0,
         "%s: %u spill stores and %u reloads, expected some of each", name,
         stores, reloads);
   check_defs(ctx, name, false);

   /* 再经过出 SSA，自检仍然通过 */
   struct bi_spill_check *snap = bi_spill_check_begin(ctx);

   bi_out_of_ssa(ctx);
   CHECK(bi_spill_check_run(ctx, snap, name),
         "%s: bi_spill_check failed after bi_out_of_ssa", name);
   ralloc_free(snap);

   report(ctx, name, before);
}

/*
 * 一个循环的四个块：entry → header，header → body 或 exit，body → header。
 * header 放 phi 与出口的分支，循环体在 body 里。
 */
struct loop_cfg {
   bi_context *ctx;
   bi_block *entry, *header, *body, *exit;
};

static void
loop_cfg_init(struct loop_cfg *l, bi_context *ctx)
{
   l->ctx = ctx;
   l->entry = list_first_entry(&ctx->blocks, bi_block, link);
   l->header = bit_block(ctx);
   l->body = bit_block(ctx);
   l->exit = bit_block(ctx);

   l->header->loop_header = true;
   bi_block_add_successor(l->entry, l->header);
   bi_block_add_successor(l->header, l->body);
   bi_block_add_successor(l->header, l->exit);
   bi_block_add_successor(l->body, l->header);
}

/* 块 block 里预溢出插入的存、取各有几条 */
static void
count_ssa_spill_accesses(bi_block *block, unsigned *stores, unsigned *loads)
{
   *stores = *loads = 0;

   bi_foreach_instr_in_block(block, I) {
      if (!is_ssa_spill_access(I))
         continue;

      if (bi_get_opcode_props(I)->message == BIFROST_MESSAGE_STORE)
         (*stores)++;
      else
         (*loads)++;
   }
}

/* 出 SSA 时为目的在线程栈里的 phi 发出的访存（边上的拷贝）有几条 */
static unsigned
count_phi_copy_accesses(bi_context *ctx)
{
   unsigned n = 0;

   bi_foreach_instr_global(ctx, I)
      n += I->seg == BI_SEG_TL && I->tl_origin == BI_TL_SPILL_PHI;

   return n;
}

/*
 * 一个累加器的循环，上限是 4 个寄存器：循环头的入口集合按下次使用的先后收
 * 值，收满 4 个时累加器 acc（循环体的最后才读）排不进去，它的 phi 被放进线程
 * 栈。reuse_acc 为真时循环体在算出下一轮的值 next 之后再读一次 acc。
 */
struct acc_loop {
   struct loop_cfg cfg;
   bi_instr *phi;
   unsigned entry_src, back_src;
};

static void
acc_loop_init(struct acc_loop *al, void *memctx, bool reuse_acc)
{
   bi_builder *b = test_builder(memctx);
   bi_context *ctx = b->shader;

   loop_cfg_init(&al->cfg, ctx);

   bi_index c = bi_iadd_imm_i32(b, bi_zero(), 1);
   bi_index t = bi_iadd_u32(b, c, c, false);
   bi_index a = bi_iadd_u32(b, t, t, false);
   bi_index b2 = bi_iadd_u32(b, a, a, false);
   bi_index c2 = bi_iadd_u32(b, b2, b2, false);
   bi_index init = bi_iadd_u32(b, c2, c2, false);
   bi_index i0 = bi_iadd_u32(b, init, init, false);

   bi_builder hb = bi_init_builder(ctx, bi_after_block(al->cfg.header));
   bi_index i = bi_temp(ctx), acc = bi_temp(ctx);
   bi_instr *phi_i = bi_phi_to(&hb, i, 2);

   al->phi = bi_phi_to(&hb, acc, 2);
   bi_branchz_i16(&hb, i, bi_zero(), BI_CMPF_NE)->branch_target = al->cfg.exit;

   bi_builder bb = bi_init_builder(ctx, bi_after_block(al->cfg.body));
   bi_index p = bi_iadd_u32(&bb, i, a, false);
   bi_index q = bi_iadd_u32(&bb, p, b2, false);
   bi_index r = bi_iadd_u32(&bb, q, c2, false);
   bi_index next = bi_iadd_u32(&bb, acc, r, false);
   bi_index step = reuse_acc ? bi_iadd_u32(&bb, acc, next, false) : r;
   bi_index inext = bi_iadd_u32(&bb, i, step, false);

   bi_jump(&bb, bi_zero())->branch_target = al->cfg.header;

   al->entry_src = bi_predecessor_index(al->cfg.header, al->cfg.entry);
   al->back_src = bi_predecessor_index(al->cfg.header, al->cfg.body);
   phi_i->src[al->entry_src] = i0;
   phi_i->src[al->back_src] = inext;
   al->phi->src[al->entry_src] = init;
   al->phi->src[al->back_src] = next;

   /* 循环之后读 acc，前面垫几条指令：从循环头看，循环之后的这次读比循环体
    * 里的读远 */
   bi_builder xb = bi_init_builder(ctx, bi_after_block(al->cfg.exit));
   bi_index z = bi_iadd_u32(&xb, i, i, false);

   for (unsigned k = 0; k < 6; ++k)
      z = bi_iadd_u32(&xb, z, i, false);

   bi_store_i32(&xb, bi_iadd_u32(&xb, acc, z, false), bi_zero(), bi_zero(),
                BI_SEG_WLS, 0);
}

/*
 * 被放进线程栈的 phi 与它的源合用线程栈里的同一段：acc 在算出 next 的那条
 * 指令之后不再读，两者不同时活着；循环之前的初值也是。phi 的目的与两个源在
 * 同一个偏移上，出 SSA 之后各条边上都没有"取源、存进目的"的拷贝。各占一段
 * 时，回边上每一轮要多一取一存。
 */
static void
test_phi_shares_slot_with_sources(void *memctx)
{
   const char *name = "phi_shares_slot_with_sources";
   int before = failures;
   struct acc_loop al;

   acc_loop_init(&al, memctx, false);

   bi_context *ctx = al.cfg.ctx;

   spill_and_check(ctx, 4, name);

   const bi_index dest = al.phi->dest[0];
   const bi_index back = al.phi->src[al.back_src];
   const bi_index entry = al.phi->src[al.entry_src];

   CHECK(dest.memory, "%s: the accumulator phi was not spilled", name);
   CHECK(back.memory && entry.memory,
         "%s: a source of the spilled phi is not in memory", name);

   if (dest.memory && back.memory && entry.memory) {
      CHECK(back.value == dest.value,
            "%s: the phi is at %u, its back edge source at %u, expected the "
            "same slot",
            name, dest.value, back.value);
      CHECK(entry.value == dest.value,
            "%s: the phi is at %u, its entry source at %u, expected the same "
            "slot",
            name, dest.value, entry.value);
   }

   struct bi_spill_check *snap = bi_spill_check_begin(ctx);

   bi_out_of_ssa(ctx);
   CHECK(bi_spill_check_run(ctx, snap, name),
         "%s: bi_spill_check failed after bi_out_of_ssa", name);
   ralloc_free(snap);

   CHECK(count_phi_copy_accesses(ctx) == 0,
         "%s: %u thread storage accesses were emitted to copy the phi on its "
         "edges, expected 0",
         name, count_phi_copy_accesses(ctx));

   report(ctx, name, before);
}

/*
 * 循环体在算出 next 之后还要读 acc：两者同时活着，不能合用一段（合用的话
 * next 的存会冲掉后面要取回的 acc）。核两者的偏移不同，并用自检核出 SSA
 * 之后每条指令读到的值。
 */
static void
test_phi_slot_not_shared_when_both_live(void *memctx)
{
   const char *name = "phi_slot_not_shared_when_both_live";
   int before = failures;
   struct acc_loop al;

   acc_loop_init(&al, memctx, true);

   bi_context *ctx = al.cfg.ctx;

   spill_and_check(ctx, 4, name);

   const bi_index dest = al.phi->dest[0];
   const bi_index back = al.phi->src[al.back_src];

   CHECK(dest.memory && back.memory,
         "%s: the accumulator phi and its back edge source were not both "
         "spilled",
         name);
   CHECK(!(dest.memory && back.memory) || back.value != dest.value,
         "%s: the phi and its back edge source share the slot at %u although "
         "both are live",
         name, dest.value);

   struct bi_spill_check *snap = bi_spill_check_begin(ctx);

   bi_out_of_ssa(ctx);
   CHECK(bi_spill_check_run(ctx, snap, name),
         "%s: bi_spill_check failed after bi_out_of_ssa", name);
   ralloc_free(snap);

   report(ctx, name, before);
}

/*
 * 循环头的入口集合不收"进了循环、没等到读就被挤出去、到回边上又不在寄存器
 * 里"的值。上限是 4 个寄存器，循环之前算出的 v 在循环体的中间读一次：
 *
 * - 循环体开头同时活着的值多，v 的下次使用最远，被挤出去；
 * - 读 v 之前取回；
 * - 其后压力又高，v（下一轮才读）再被挤出去，到回边上不在寄存器里。
 *
 * 循环头收了 v 的话，回边上每一轮还要为它取一次，取回来下一轮又被挤出去：
 * 循环体里每轮取两次。不收时 v 在循环头就在线程栈里，每轮只在读之前取一次，
 * 循环里没有存。
 */
static void
test_loop_entry_skips_value_evicted_before_use(void *memctx)
{
   const char *name = "loop_entry_skips_value_evicted_before_use";
   int before = failures;
   bi_builder *b = test_builder(memctx);
   bi_context *ctx = b->shader;
   struct loop_cfg l;

   loop_cfg_init(&l, ctx);

   bi_index c = bi_iadd_imm_i32(b, bi_zero(), 1);
   bi_index t = bi_iadd_u32(b, c, c, false);
   bi_index v = bi_iadd_u32(b, t, t, false);
   bi_index i0 = bi_iadd_u32(b, v, v, false);

   bi_builder hb = bi_init_builder(ctx, bi_after_block(l.header));
   bi_index i = bi_temp(ctx);
   bi_instr *phi = bi_phi_to(&hb, i, 2);

   bi_branchz_i16(&hb, i, bi_zero(), BI_CMPF_NE)->branch_target = l.exit;

   bi_builder bb = bi_init_builder(ctx, bi_after_block(l.body));

   /* i、v、a1、a2 同时活着时再定义 a3：v 的下次使用最远 */
   bi_index a1 = bi_iadd_u32(&bb, i, i, false);
   bi_index a2 = bi_iadd_u32(&bb, a1, i, false);
   bi_index a3 = bi_iadd_u32(&bb, a1, a2, false);
   bi_index a4 = bi_iadd_u32(&bb, a1, a2, false);
   bi_index a5 = bi_iadd_u32(&bb, a3, i, false);
   bi_index a6 = bi_iadd_u32(&bb, a4, i, false);

   /* 读 v */
   bi_index g = bi_iadd_u32(&bb, v, a5, false);

   /* i、v、a6、g 同时活着时再定义 h：v 再被挤出去 */
   bi_index h = bi_iadd_u32(&bb, a6, i, false);
   bi_index j = bi_iadd_u32(&bb, a6, g, false);
   bi_index m = bi_iadd_u32(&bb, h, j, false);
   bi_index inext = bi_iadd_u32(&bb, m, i, false);

   bi_jump(&bb, bi_zero())->branch_target = l.header;

   phi->src[bi_predecessor_index(l.header, l.entry)] = i0;
   phi->src[bi_predecessor_index(l.header, l.body)] = inext;

   bi_builder xb = bi_init_builder(ctx, bi_after_block(l.exit));

   bi_store_i32(&xb, i, bi_zero(), bi_zero(), BI_SEG_WLS, 0);

   spill_and_check(ctx, 4, name);

   unsigned stores, loads;

   count_ssa_spill_accesses(l.header, &stores, &loads);
   CHECK(stores == 0 && loads == 0,
         "%s: %u spill stores and %u reloads in the loop header, expected none",
         name, stores, loads);

   count_ssa_spill_accesses(l.body, &stores, &loads);
   CHECK(stores == 0, "%s: %u spill stores in the loop body, expected 0", name,
         stores);
   CHECK(loads == 1,
         "%s: %u reloads in the loop body, expected 1 (before the read of the "
         "value)",
         name, loads);

   struct bi_spill_check *snap = bi_spill_check_begin(ctx);

   bi_out_of_ssa(ctx);
   CHECK(bi_spill_check_run(ctx, snap, name),
         "%s: bi_spill_check failed after bi_out_of_ssa", name);
   ralloc_free(snap);

   report(ctx, name, before);
}

/*
 * 只是路过循环的值，进循环时已经在线程栈里的，循环头的入口集合不收。上限
 * 是 4 个寄存器：e 在循环之前被挤出去，循环里不读它，循环之后才读。循环自己
 * 的压力很低，入口集合有空位；收了 e 就要在进入循环的边上取回，让它在整个
 * 循环里占一个寄存器。不收时到循环之后读它之前才取。
 */
static void
test_loop_entry_skips_spilled_live_through(void *memctx)
{
   const char *name = "loop_entry_skips_spilled_live_through";
   int before = failures;
   bi_builder *b = test_builder(memctx);
   bi_context *ctx = b->shader;
   struct loop_cfg l;

   loop_cfg_init(&l, ctx);

   bi_index c = bi_iadd_imm_i32(b, bi_zero(), 1);
   bi_index t = bi_iadd_u32(b, c, c, false);
   bi_index e = bi_iadd_u32(b, t, t, false);

   /* t、e、x1、x2 同时活着时再定义 x3：e 的下次使用最远，被挤出去 */
   bi_index x1 = bi_iadd_u32(b, t, t, false);
   bi_index x2 = bi_iadd_u32(b, x1, t, false);
   bi_index x3 = bi_iadd_u32(b, x1, x2, false);
   bi_index x4 = bi_iadd_u32(b, x1, x2, false);
   bi_index x5 = bi_iadd_u32(b, x3, x4, false);
   bi_index i0 = bi_iadd_u32(b, x5, t, false);

   bi_builder hb = bi_init_builder(ctx, bi_after_block(l.header));
   bi_index i = bi_temp(ctx);
   bi_instr *phi = bi_phi_to(&hb, i, 2);

   bi_branchz_i16(&hb, i, bi_zero(), BI_CMPF_NE)->branch_target = l.exit;

   bi_builder bb = bi_init_builder(ctx, bi_after_block(l.body));
   bi_index inext = bi_iadd_u32(&bb, i, i, false);

   bi_jump(&bb, bi_zero())->branch_target = l.header;

   phi->src[bi_predecessor_index(l.header, l.entry)] = i0;
   phi->src[bi_predecessor_index(l.header, l.body)] = inext;

   bi_builder xb = bi_init_builder(ctx, bi_after_block(l.exit));

   bi_store_i32(&xb, bi_iadd_u32(&xb, e, i, false), bi_zero(), bi_zero(),
                BI_SEG_WLS, 0);

   spill_and_check(ctx, 4, name);

   unsigned stores, loads;

   count_ssa_spill_accesses(l.entry, &stores, &loads);
   CHECK(stores == 1, "%s: %u spill stores before the loop, expected 1", name,
         stores);
   CHECK(loads == 0,
         "%s: %u reloads before the loop, expected 0 (the value is not read "
         "in the loop)",
         name, loads);

   count_ssa_spill_accesses(l.header, &stores, &loads);
   CHECK(stores == 0 && loads == 0,
         "%s: %u spill stores and %u reloads in the loop header, expected none",
         name, stores, loads);

   count_ssa_spill_accesses(l.body, &stores, &loads);
   CHECK(stores == 0 && loads == 0,
         "%s: %u spill stores and %u reloads in the loop body, expected none",
         name, stores, loads);

   count_ssa_spill_accesses(l.exit, &stores, &loads);
   CHECK(loads == 1, "%s: %u reloads after the loop, expected 1", name, loads);

   report(ctx, name, before);
}

/* 两个分支的菱形：入口定义 x 并存进线程栈，两个分支各取回一次、各读一次 */
struct diamond {
   bi_context *ctx;
   bi_block *join;
   bi_instr *def, *store, *reload_l, *reload_r, *use_l, *use_r;
   bi_index x;
};

static void
diamond_init(struct diamond *dm, void *memctx)
{
   bi_builder *b = test_builder(memctx);
   bi_context *ctx = b->shader;

   bi_block *entry = list_first_entry(&ctx->blocks, bi_block, link);
   bi_block *left = bit_block(ctx);
   bi_block *right = bit_block(ctx);

   dm->ctx = ctx;
   dm->join = bit_block(ctx);

   bi_block_add_successor(entry, left);
   bi_block_add_successor(entry, right);
   bi_block_add_successor(left, dm->join);
   bi_block_add_successor(right, dm->join);

   bi_index c = bi_iadd_imm_i32(b, bi_zero(), 7);

   dm->def = bi_iadd_u32_to(b, bi_temp(ctx), c, c, false);
   dm->x = dm->def->dest[0];
   dm->store = bi_store_tl(b, 32, dm->x, 0, BI_TL_SPILL_SSA);
   bi_branchz_i16(b, c, bi_zero(), BI_CMPF_NE)->branch_target = right;

   bi_builder lb = bi_init_builder(ctx, bi_after_block(left));

   dm->reload_l = bi_load_tl(&lb, 32, dm->x, 0, BI_TL_SPILL_SSA);
   dm->use_l = bi_iadd_imm_i32_to(&lb, bi_temp(ctx), dm->x, 1);
   bi_jump(&lb, bi_zero())->branch_target = dm->join;

   bi_builder rb = bi_init_builder(ctx, bi_after_block(right));

   dm->reload_r = bi_load_tl(&rb, 32, dm->x, 0, BI_TL_SPILL_SSA);
   dm->use_r = bi_iadd_imm_i32_to(&rb, bi_temp(ctx), dm->x, 2);
}

/*
 * 一个值在两个分支里各取回一次，各自用完，汇合之后不再读：两次取回与原来的
 * 定义是三个值，互不相干，各自分配寄存器。
 */
static void
test_repair_separate_reloads(void *memctx)
{
   const char *name = "repair_separate_reloads";
   int before = failures;
   struct diamond dm;

   diamond_init(&dm, memctx);

   struct bi_spill_check *snap = bi_spill_check_begin(dm.ctx);

   bi_repair_ssa(dm.ctx);

   check_defs(dm.ctx, name, true);
   CHECK(!bi_is_equiv(dm.reload_l->dest[0], dm.reload_r->dest[0]) &&
            !bi_is_equiv(dm.reload_l->dest[0], dm.def->dest[0]) &&
            !bi_is_equiv(dm.reload_r->dest[0], dm.def->dest[0]),
         "%s: the definition and the two reloads do not have three names",
         name);
   CHECK(bi_is_equiv(dm.store->src[0], dm.def->dest[0]),
         "%s: the spill store does not read the definition", name);
   CHECK(bi_is_equiv(dm.use_l->src[0], dm.reload_l->dest[0]),
         "%s: the read in the left block does not read the left reload", name);
   CHECK(bi_is_equiv(dm.use_r->src[0], dm.reload_r->dest[0]),
         "%s: the read in the right block does not read the right reload",
         name);
   CHECK(count_phis(dm.join) == 0, "%s: a phi was left in the join block",
         name);

   CHECK(bi_spill_check_run(dm.ctx, snap, name), "%s: bi_spill_check failed",
         name);
   ralloc_free(snap);
   report(dm.ctx, name, before);
}

/*
 * 一个值在两个分支里各取回一次，汇合之后又读：两次取回汇合到一起，共用一个
 * 名字，汇合之后读的就是这个名字，不留 phi。原来的定义只被存读，另是一个值。
 */
static void
test_repair_reloads_read_after_join(void *memctx)
{
   const char *name = "repair_reloads_read_after_join";
   int before = failures;
   struct diamond dm;

   diamond_init(&dm, memctx);

   bi_builder jb = bi_init_builder(dm.ctx, bi_after_block(dm.join));
   bi_instr *use_j = bi_iadd_imm_i32_to(&jb, bi_temp(dm.ctx), dm.x, 3);

   struct bi_spill_check *snap = bi_spill_check_begin(dm.ctx);

   bi_repair_ssa(dm.ctx);

   check_defs(dm.ctx, name, false);
   CHECK(bi_is_equiv(dm.reload_l->dest[0], dm.reload_r->dest[0]),
         "%s: the two reloads that merge do not share a name", name);
   CHECK(!bi_is_equiv(dm.reload_l->dest[0], dm.def->dest[0]),
         "%s: the reloads reuse the name of the definition", name);
   CHECK(bi_is_equiv(dm.store->src[0], dm.def->dest[0]),
         "%s: the spill store does not read the definition", name);
   CHECK(bi_is_equiv(dm.use_l->src[0], dm.reload_l->dest[0]) &&
            bi_is_equiv(dm.use_r->src[0], dm.reload_r->dest[0]) &&
            bi_is_equiv(use_j->src[0], dm.reload_l->dest[0]),
         "%s: a read does not read the merged reloads", name);
   CHECK(count_phis(dm.join) == 0, "%s: a phi was left in the join block",
         name);

   CHECK(bi_spill_check_run(dm.ctx, snap, name), "%s: bi_spill_check failed",
         name);
   ralloc_free(snap);
   report(dm.ctx, name, before);
}

/*
 * 循环里取回：循环头读的值第一轮来自循环之前的定义，以后各轮来自循环尾的
 * 取回。两处定义在循环头汇合，共用一个名字，循环头、循环尾与循环之后读的都
 * 是它；循环头不留 phi。循环里没有重新定义的值另是一个值，也不留 phi。
 */
static void
test_repair_reload_in_loop(void *memctx)
{
   const char *name = "repair_reload_in_loop";
   int before = failures;
   bi_builder *b = test_builder(memctx);
   bi_context *ctx = b->shader;

   bi_block *entry = list_first_entry(&ctx->blocks, bi_block, link);
   bi_block *header = bit_block(ctx);
   bi_block *latch = bit_block(ctx);
   bi_block *exit = bit_block(ctx);

   header->loop_header = true;
   bi_block_add_successor(entry, header);
   bi_block_add_successor(header, latch);
   bi_block_add_successor(header, exit);
   bi_block_add_successor(latch, header);

   bi_index c = bi_iadd_imm_i32(b, bi_zero(), 7);
   bi_instr *def = bi_iadd_u32_to(b, bi_temp(ctx), c, c, false);
   const bi_index x = def->dest[0];
   bi_instr *def_y = bi_iadd_u32_to(b, bi_temp(ctx), c, x, false);

   bi_store_tl(b, 32, x, 0, BI_TL_SPILL_SSA);

   bi_builder hb = bi_init_builder(ctx, bi_after_block(header));
   bi_instr *use_h = bi_iadd_imm_i32_to(&hb, bi_temp(ctx), x, 1);
   bi_instr *use_y = bi_iadd_imm_i32_to(&hb, bi_temp(ctx), def_y->dest[0], 5);

   bi_branchz_i16(&hb, use_h->dest[0], bi_zero(), BI_CMPF_NE)->branch_target =
      exit;

   bi_builder lb = bi_init_builder(ctx, bi_after_block(latch));
   bi_instr *reload = bi_load_tl(&lb, 32, x, 0, BI_TL_SPILL_SSA);
   bi_instr *use_l = bi_iadd_imm_i32_to(&lb, bi_temp(ctx), x, 2);

   bi_jump(&lb, bi_zero())->branch_target = header;

   bi_builder xb = bi_init_builder(ctx, bi_after_block(exit));
   bi_instr *use_x = bi_iadd_imm_i32_to(&xb, bi_temp(ctx), x, 3);

   struct bi_spill_check *snap = bi_spill_check_begin(ctx);

   bi_repair_ssa(ctx);

   check_defs(ctx, name, false);
   CHECK(count_phis(header) == 0, "%s: the loop header has %u phis, expected 0",
         name, count_phis(header));
   CHECK(bi_is_equiv(reload->dest[0], def->dest[0]),
         "%s: the definition and the reload that merge at the loop header do "
         "not share a name",
         name);
   CHECK(bi_is_equiv(use_h->src[0], def->dest[0]) &&
            bi_is_equiv(use_l->src[0], def->dest[0]) &&
            bi_is_equiv(use_x->src[0], def->dest[0]),
         "%s: a read does not read the merged value", name);
   CHECK(bi_is_equiv(use_y->src[0], def_y->dest[0]) &&
            !bi_is_equiv(def_y->dest[0], def->dest[0]),
         "%s: the value that is not redefined in the loop is not read "
         "directly",
         name);

   CHECK(bi_spill_check_run(ctx, snap, name), "%s: bi_spill_check failed",
         name);
   ralloc_free(snap);
   report(ctx, name, before);
}

/*
 * 被放进线程栈的 phi 只占一个字：预溢出不再给 phi 记宽度（bi_instr::table 留 0），
 * 出 SSA 在边上的拷贝都是 32 位的取与存。用的是 acc 与 next 同时活着、各占一段
 * 的循环，回边上一定有拷贝。
 */
static void
test_spilled_phi_is_one_word(void *memctx)
{
   const char *name = "spilled_phi_is_one_word";
   int before = failures;
   struct acc_loop al;

   acc_loop_init(&al, memctx, true);

   bi_context *ctx = al.cfg.ctx;

   spill_and_check(ctx, 4, name);

   CHECK(al.phi->dest[0].memory, "%s: the accumulator phi was not spilled",
         name);
   CHECK(al.phi->table == 0,
         "%s: the spilled phi records a width of %u in table, expected none",
         name, al.phi->table);

   struct bi_spill_check *snap = bi_spill_check_begin(ctx);

   bi_out_of_ssa(ctx);
   CHECK(bi_spill_check_run(ctx, snap, name),
         "%s: bi_spill_check failed after bi_out_of_ssa", name);
   ralloc_free(snap);

   unsigned copies = 0, wide = 0;

   bi_foreach_instr_global(ctx, I) {
      if (I->seg != BI_SEG_TL || I->tl_origin != BI_TL_SPILL_PHI)
         continue;

      copies++;
      wide += I->op != BI_OPCODE_LOAD_I32 && I->op != BI_OPCODE_STORE_I32;
   }

   CHECK(copies > 0, "%s: no phi copy was emitted on the back edge", name);
   CHECK(wide == 0,
         "%s: %u of %u phi copy accesses are wider than 32 bits", name, wide,
         copies);

   report(ctx, name, before);
}

int
main(void)
{
   void *memctx = ralloc_context(NULL);

   test_wide_value_spilled_whole(memctx);
   test_spill_around_loop(memctx);
   test_phi_shares_slot_with_sources(memctx);
   test_phi_slot_not_shared_when_both_live(memctx);
   test_spilled_phi_is_one_word(memctx);
   test_loop_entry_skips_value_evicted_before_use(memctx);
   test_loop_entry_skips_spilled_live_through(memctx);
   test_repair_separate_reloads(memctx);
   test_repair_reloads_read_after_join(memctx);
   test_repair_reload_in_loop(memctx);

   ralloc_free(memctx);

   if (failures) {
      printf("%d check(s) failed\n", failures);
      return 1;
   }

   printf("all checks passed\n");
   return 0;
}
