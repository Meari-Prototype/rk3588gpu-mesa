/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 出 SSA（bi_out_of_ssa）时 phi 的块内替换的单测。
 *
 * bi_out_of_ssa 给每个 phi 分一个寄存器 reg：各前驱末尾写 reg，phi 所在的块头
 * 放一条"目的值 = MOV reg"，再把块内对目的值的读换成 reg，使这条 MOV 可以删掉。
 * SSA 预溢出之后，目的值可能在块内被取回指令重新定义（取回沿用原来的名字）。
 * 替换只能做到重新定义为止：其后的读要读取回的值，这样 reg 在重新定义之前的
 * 最后一次读之后就空出来，预溢出才起作用。
 *
 * 每个用例用 bi_builder 直接造三个块的中间表示（入口、循环头、循环尾），
 * 调 bi_out_of_ssa 之后逐条指令核对操作数。
 *
 * 后一半的用例核目的在线程栈里的 phi（SSA 预溢出把 phi 放进线程栈之后的形态）：
 * 每条进入的边上把源拷进目的字，取后即存，一个块的各 phi 同时取值。除逐条核
 * 指令之外，另把这条边上的指令在一个小的模拟器里执行一遍，核每个目的字最后
 * 得到的是进入这条边之前的源；再用溢出自检（bi_spill_check）核一遍。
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

/* 三个块：入口 -> 循环头 -> 循环尾 -> 循环头。循环头上有一个 phi */
struct loop_ir {
   bi_context *ctx;
   bi_block *entry, *header, *latch;
   bi_index init;     /* 入口里算出的初值，phi 的第一个源 */
   bi_index phi_dest; /* phi 的目的值 */
   bi_instr *phi;
};

static bi_builder
builder_at_end(struct loop_ir *ir, bi_block *block)
{
   return bi_init_builder(ir->ctx, bi_after_block(block));
}

static void
loop_ir_init(struct loop_ir *ir, void *memctx)
{
   bi_builder *b = bit_builder(memctx);

   ir->ctx = b->shader;
   ir->ctx->arch = 10;
   ir->entry = list_first_entry(&ir->ctx->blocks, bi_block, link);
   ir->header = bit_block(ir->ctx);
   ir->latch = bit_block(ir->ctx);

   bi_block_add_successor(ir->entry, ir->header);
   bi_block_add_successor(ir->header, ir->latch);
   bi_block_add_successor(ir->latch, ir->header);

   ir->init = bi_iadd_imm_i32(b, bi_zero(), 7);

   bi_builder hb = builder_at_end(ir, ir->header);
   ir->phi_dest = bi_temp(ir->ctx);
   ir->phi = bi_phi_to(&hb, ir->phi_dest, 2);
}

/* phi 的两个源按前驱的次序填：入口的初值与循环尾算出的下一轮的值 */
static void
loop_ir_finish(struct loop_ir *ir, bi_index next)
{
   ir->phi->src[bi_predecessor_index(ir->header, ir->entry)] = ir->init;
   ir->phi->src[bi_predecessor_index(ir->header, ir->latch)] = next;
}

/* 出 SSA 之后循环头的第一条指令是"目的值 = MOV reg"，由它取回 phi 的寄存器 */
static bi_index
phi_register(struct loop_ir *ir, unsigned first_reg, const char *name)
{
   bi_instr *mov = list_first_entry(&ir->header->instructions, bi_instr, link);

   CHECK(mov->op == BI_OPCODE_MOV_I32, "%s: header does not start with MOV",
         name);
   CHECK(bi_is_equiv(mov->dest[0], ir->phi_dest),
         "%s: header MOV does not write the phi destination", name);
   CHECK(mov->src[0].type == BI_INDEX_NORMAL && mov->src[0].value >= first_reg,
         "%s: header MOV does not read a phi register (value %u, first %u)",
         name, mov->src[0].value, first_reg);

   return mov->src[0];
}

static void
report(struct loop_ir *ir, const char *name, int before)
{
   if (failures != before) {
      printf("%s: shader after bi_out_of_ssa:\n", name);
      bi_print_shader(ir->ctx, stdout);
   }
}

/*
 * 块内有取回：重新定义之前的读换成 phi 的寄存器，之后的读保持读目的值。
 * 这是 SSA 预溢出把循环头上的累加器放进线程栈、同一块里稍后又取回的形态。
 */
static void
test_stop_at_reload(void *memctx)
{
   const char *name = "stop_at_reload";
   int before = failures;
   struct loop_ir ir;

   loop_ir_init(&ir, memctx);

   bi_builder hb = builder_at_end(&ir, ir.header);
   bi_instr *use_before = bi_iadd_imm_i32_to(&hb, bi_temp(ir.ctx), ir.phi_dest, 1);
   bi_instr *store = bi_store_tl(&hb, 32, ir.phi_dest, 0, BI_TL_SPILL_SSA);
   bi_instr *reload = bi_load_tl(&hb, 32, ir.phi_dest, 0, BI_TL_SPILL_SSA);
   bi_instr *use_after = bi_iadd_imm_i32_to(&hb, bi_temp(ir.ctx), ir.phi_dest, 2);
   bi_instr *use_after2 = bi_iadd_imm_i32_to(&hb, bi_temp(ir.ctx), ir.phi_dest, 3);

   bi_builder lb = builder_at_end(&ir, ir.latch);
   bi_index sum = bi_iadd_u32(&lb, use_before->dest[0], use_after->dest[0], false);
   bi_instr *next = bi_iadd_u32_to(&lb, bi_temp(ir.ctx), sum, use_after2->dest[0], false);

   loop_ir_finish(&ir, next->dest[0]);

   unsigned first_reg = bi_out_of_ssa(ir.ctx);
   bi_index reg = phi_register(&ir, first_reg, name);

   CHECK(bi_is_equiv(use_before->src[0], reg),
         "%s: read before the reload was not replaced by the phi register", name);
   CHECK(bi_is_equiv(store->src[0], reg),
         "%s: spill store before the reload was not replaced by the phi register",
         name);
   CHECK(bi_is_equiv(reload->dest[0], ir.phi_dest),
         "%s: reload no longer defines the phi destination", name);
   CHECK(bi_is_equiv(use_after->src[0], ir.phi_dest),
         "%s: first read after the reload was replaced (reads value %u, expected %u)",
         name, use_after->src[0].value, ir.phi_dest.value);
   CHECK(bi_is_equiv(use_after2->src[0], ir.phi_dest),
         "%s: second read after the reload was replaced (reads value %u, expected %u)",
         name, use_after2->src[0].value, ir.phi_dest.value);

   /* 两个前驱末尾写 phi 寄存器的拷贝都并进了源的定义 */
   bi_instr *entry_last = list_last_entry(&ir.entry->instructions, bi_instr, link);
   CHECK(bi_is_equiv(entry_last->dest[0], reg),
         "%s: entry block does not end with a write of the phi register", name);
   CHECK(bi_is_equiv(next->dest[0], reg),
         "%s: latch block does not write the phi register", name);

   report(&ir, name, before);
}

/* 块内没有重新定义：对目的值的读全部换成 phi 的寄存器 */
static void
test_no_redefinition(void *memctx)
{
   const char *name = "no_redefinition";
   int before = failures;
   struct loop_ir ir;

   loop_ir_init(&ir, memctx);

   bi_builder hb = builder_at_end(&ir, ir.header);
   bi_instr *use0 = bi_iadd_imm_i32_to(&hb, bi_temp(ir.ctx), ir.phi_dest, 1);
   bi_instr *use1 = bi_iadd_imm_i32_to(&hb, bi_temp(ir.ctx), ir.phi_dest, 2);

   bi_builder lb = builder_at_end(&ir, ir.latch);
   bi_instr *next =
      bi_iadd_u32_to(&lb, bi_temp(ir.ctx), use0->dest[0], use1->dest[0], false);

   loop_ir_finish(&ir, next->dest[0]);

   unsigned first_reg = bi_out_of_ssa(ir.ctx);
   bi_index reg = phi_register(&ir, first_reg, name);

   CHECK(bi_is_equiv(use0->src[0], reg), "%s: first read was not replaced", name);
   CHECK(bi_is_equiv(use1->src[0], reg), "%s: second read was not replaced", name);

   report(&ir, name, before);
}

/*
 * 重新定义目的值的指令自己也读目的值：它读的是旧值，这个源要换成 phi 的寄存器；
 * 替换在这条指令之后停下。
 */
static void
test_redefinition_reads_old_value(void *memctx)
{
   const char *name = "redefinition_reads_old_value";
   int before = failures;
   struct loop_ir ir;

   loop_ir_init(&ir, memctx);

   bi_builder hb = builder_at_end(&ir, ir.header);
   bi_instr *redef = bi_iadd_imm_i32_to(&hb, ir.phi_dest, ir.phi_dest, 1);
   bi_instr *use_after = bi_iadd_imm_i32_to(&hb, bi_temp(ir.ctx), ir.phi_dest, 2);

   bi_builder lb = builder_at_end(&ir, ir.latch);
   bi_instr *next = bi_iadd_imm_i32_to(&lb, bi_temp(ir.ctx), use_after->dest[0], 5);

   loop_ir_finish(&ir, next->dest[0]);

   unsigned first_reg = bi_out_of_ssa(ir.ctx);
   bi_index reg = phi_register(&ir, first_reg, name);

   CHECK(bi_is_equiv(redef->src[0], reg),
         "%s: source of the redefining instruction was not replaced", name);
   CHECK(bi_is_equiv(redef->dest[0], ir.phi_dest),
         "%s: destination of the redefining instruction changed", name);
   CHECK(bi_is_equiv(use_after->src[0], ir.phi_dest),
         "%s: read after the redefinition was replaced (reads value %u, expected %u)",
         name, use_after->src[0].value, ir.phi_dest.value);

   report(&ir, name, before);
}

/*
 * 只有一个块的循环：下一轮的值在块尾、分支之前拷进 phi 的寄存器。拷贝之前的读
 * 换成 phi 的寄存器；拷贝之后的分支要的是本轮的值，保持读目的值。
 */
static void
test_self_loop_branch_reads_current_value(void *memctx)
{
   const char *name = "self_loop_branch_reads_current_value";
   int before = failures;
   bi_builder *b = bit_builder(memctx);
   bi_context *ctx = b->shader;

   ctx->arch = 10;

   bi_block *entry = list_first_entry(&ctx->blocks, bi_block, link);
   bi_block *header = bit_block(ctx);
   bi_block *exit = bit_block(ctx);

   bi_block_add_successor(entry, header);
   bi_block_add_successor(header, header);
   bi_block_add_successor(header, exit);

   bi_index init = bi_iadd_imm_i32(b, bi_zero(), 7);

   bi_builder hb = bi_init_builder(ctx, bi_after_block(header));
   bi_index dest = bi_temp(ctx);
   bi_instr *phi = bi_phi_to(&hb, dest, 2);
   bi_instr *next = bi_iadd_imm_i32_to(&hb, bi_temp(ctx), dest, 1);
   bi_instr *branch = bi_branchz_i16(&hb, dest, bi_zero(), BI_CMPF_NE);

   branch->branch_target = header;
   phi->src[bi_predecessor_index(header, entry)] = init;
   phi->src[bi_predecessor_index(header, header)] = next->dest[0];

   unsigned first_reg = bi_out_of_ssa(ctx);

   bi_instr *mov = list_first_entry(&header->instructions, bi_instr, link);
   CHECK(mov->op == BI_OPCODE_MOV_I32 && bi_is_equiv(mov->dest[0], dest) &&
            mov->src[0].type == BI_INDEX_NORMAL && mov->src[0].value >= first_reg,
         "%s: header does not start with a copy from the phi register", name);
   bi_index reg = mov->src[0];

   CHECK(bi_is_equiv(next->src[0], reg),
         "%s: read before the end-of-block copy was not replaced", name);

   bi_instr *tail_copy = bi_prev_op(branch);
   CHECK(bi_is_equiv(tail_copy->dest[0], reg),
         "%s: the instruction before the branch does not write the phi register",
         name);
   CHECK(bi_is_equiv(branch->src[0], dest),
         "%s: branch after the end-of-block copy reads value %u, expected the "
         "phi destination %u (the phi register already holds the next value)",
         name, branch->src[0].value, dest.value);

   if (failures != before) {
      printf("%s: shader after bi_out_of_ssa:\n", name);
      bi_print_shader(ctx, stdout);
   }
}

/* ---- 目的在线程栈里的 phi ---- */

/* 线程栈里的一个字，写法与 SSA 预溢出的 bi_index_as_mem 相同 */
static bi_index
mem_word(unsigned byte_offset)
{
   bi_index idx = bi_get_index(0);

   idx.type = BI_INDEX_FAU;
   idx.value = byte_offset;
   idx.memory = true;
   return idx;
}

static bool
is_tl_load(const bi_instr *I, unsigned byte_offset)
{
   return I->op == BI_OPCODE_LOAD_I32 && I->seg == BI_SEG_TL &&
          I->byte_offset == byte_offset;
}

static bool
is_tl_store(const bi_instr *I, unsigned byte_offset)
{
   return I->op == BI_OPCODE_STORE_I32 && I->seg == BI_SEG_TL &&
          I->byte_offset == byte_offset;
}

/* 三个块：入口 -> 循环头 -> 循环尾 -> 循环头，循环尾以跳转结尾 */
struct mem_ir {
   bi_context *ctx;
   bi_block *entry, *header, *latch;
   bi_index init;
   bi_instr *jump;
   struct bi_spill_check *snap;
};

static void
mem_ir_init(struct mem_ir *ir, void *memctx)
{
   bi_builder *b = bit_builder(memctx);

   ir->ctx = b->shader;
   ir->ctx->arch = 10;
   ir->entry = list_first_entry(&ir->ctx->blocks, bi_block, link);
   ir->header = bit_block(ir->ctx);
   ir->latch = bit_block(ir->ctx);

   bi_block_add_successor(ir->entry, ir->header);
   bi_block_add_successor(ir->header, ir->latch);
   bi_block_add_successor(ir->latch, ir->header);

   ir->init = bi_iadd_imm_i32(b, bi_zero(), 7);

   /* 字 8、12、16 是各用例里入口那条边的源，先各存一个不同的值 */
   for (unsigned offset = 8; offset <= 16; offset += 4) {
      bi_store_tl(b, 32, bi_iadd_imm_i32(b, bi_zero(), 100 + offset), offset,
                  BI_TL_SPILL_SSA);
   }
}

/* 在循环头加一个 phi；各 phi 要先于循环头的其它指令加 */
static bi_instr *
mem_ir_phi(struct mem_ir *ir, bi_index dest, bi_index from_entry,
           bi_index from_latch)
{
   bi_builder hb = bi_init_builder(ir->ctx, bi_after_block(ir->header));
   bi_instr *phi = bi_phi_to(&hb, dest, 2);

   phi->src[bi_predecessor_index(ir->header, ir->entry)] = from_entry;
   phi->src[bi_predecessor_index(ir->header, ir->latch)] = from_latch;
   return phi;
}

/* 循环头里把线程栈的一个字取回来读一次，目的在线程栈的 phi 才有读者 */
static bi_index
mem_ir_read_word(struct mem_ir *ir, unsigned byte_offset)
{
   bi_builder hb = bi_init_builder(ir->ctx, bi_after_block(ir->header));
   bi_index v = bi_temp(ir->ctx);

   bi_load_tl(&hb, 32, v, byte_offset, BI_TL_SPILL_SSA);
   return bi_iadd_imm_i32(&hb, v, 1);
}

/* 循环尾以跳回循环头结尾，并拍下自检的快照 */
static void
mem_ir_finish(struct mem_ir *ir)
{
   bi_builder lb = bi_init_builder(ir->ctx, bi_after_block(ir->latch));

   ir->jump = bi_jump(&lb, bi_zero());
   ir->jump->branch_target = ir->header;
   ir->snap = bi_spill_check_begin(ir->ctx);
}

static void
mem_ir_check(struct mem_ir *ir, const char *name, int before, bool expect_ok)
{
   const bool ok = bi_spill_check_run(ir->ctx, ir->snap, name);

   CHECK(ok == expect_ok, "%s: bi_spill_check returned %d, expected %d", name,
         ok, expect_ok);
   ralloc_free(ir->snap);

   if (failures != before) {
      printf("%s: shader after bi_out_of_ssa:\n", name);
      bi_print_shader(ir->ctx, stdout);
   }
}

/*
 * 把一个块里的线程栈访存、常量与拷贝执行一遍。线程栈的第 i 个字开始时的值
 * 是 SIM_SLOT + i，值编号 v 开始时的值是 SIM_REG + v，常量 c 的值是
 * SIM_CONST + c。
 */
#define SIM_WORDS 8
#define SIM_REGS  256
#define SIM_SLOT  1000
#define SIM_REG   2000
#define SIM_CONST 5000

struct sim {
   int slot[SIM_WORDS];
   int reg[SIM_REGS];
};

static void
sim_init(struct sim *s)
{
   for (unsigned i = 0; i < SIM_WORDS; ++i)
      s->slot[i] = SIM_SLOT + i;

   for (unsigned v = 0; v < SIM_REGS; ++v)
      s->reg[v] = SIM_REG + v;
}

static void
sim_block(struct sim *s, bi_block *block)
{
   bi_foreach_instr_in_block(block, I) {
      if (I->op == BI_OPCODE_LOAD_I32 && I->seg == BI_SEG_TL) {
         s->reg[I->dest[0].value] = s->slot[I->byte_offset / 4];
      } else if (I->op == BI_OPCODE_STORE_I32 && I->seg == BI_SEG_TL) {
         s->slot[I->byte_offset / 4] = s->reg[I->src[0].value];
      } else if (I->op == BI_OPCODE_IADD_IMM_I32 &&
                 I->src[0].type != BI_INDEX_NORMAL) {
         s->reg[I->dest[0].value] = SIM_CONST + I->index;
      } else if (I->op == BI_OPCODE_MOV_I32 &&
                 I->src[0].type == BI_INDEX_NORMAL) {
         s->reg[I->dest[0].value] = s->reg[I->src[0].value];
      }
   }
}

/* 块里为 phi 做的线程栈访存，按次序收集 */
static unsigned
tl_accesses(bi_block *block, bi_instr **out, unsigned max)
{
   unsigned n = 0;

   bi_foreach_instr_in_block(block, I) {
      if ((I->op == BI_OPCODE_LOAD_I32 || I->op == BI_OPCODE_STORE_I32) &&
          I->seg == BI_SEG_TL && I->tl_origin == BI_TL_SPILL_PHI && n < max)
         out[n++] = I;
   }

   return n;
}

/* 循环头不以"存进线程栈"开头：拷贝都在前驱的末尾做完了 */
static void
check_header_has_no_store(struct mem_ir *ir, const char *name)
{
   bi_foreach_instr_in_block(ir->header, I) {
      CHECK(!(I->op == BI_OPCODE_STORE_I32 && I->seg == BI_SEG_TL),
            "%s: loop header still stores a phi into the thread-local stack",
            name);
   }
}

/*
 * 两个被溢出的 phi 互为源：回边上 A <- B、B <- A。要先把其中一个字的旧值
 * 取出来，两个字才都得到对方进入这条边之前的值。
 */
static void
test_mem_phi_swap(void *memctx)
{
   const char *name = "mem_phi_swap";
   int before = failures;
   struct mem_ir ir;

   mem_ir_init(&ir, memctx);
   mem_ir_phi(&ir, mem_word(0), mem_word(8), mem_word(4));
   mem_ir_phi(&ir, mem_word(4), mem_word(12), mem_word(0));
   mem_ir_read_word(&ir, 0);
   mem_ir_read_word(&ir, 4);
   mem_ir_finish(&ir);

   bi_out_of_ssa(ir.ctx);

   check_header_has_no_store(&ir, name);

   /* 入口的边：两个拷贝互不相干，各自取后即存 */
   bi_instr *tl[8];
   unsigned n = tl_accesses(ir.entry, tl, 8);

   CHECK(n == 4, "%s: entry has %u thread-local accesses, expected 4", name, n);
   if (n == 4) {
      CHECK(is_tl_load(tl[0], 8) && is_tl_store(tl[1], 0) &&
               bi_is_equiv(tl[1]->src[0], tl[0]->dest[0]) &&
               bi_next_op(tl[0]) == tl[1],
            "%s: entry does not load word 8 and store it to word 0 at once",
            name);
      CHECK(is_tl_load(tl[2], 12) && is_tl_store(tl[3], 4) &&
               bi_is_equiv(tl[3]->src[0], tl[2]->dest[0]) &&
               bi_next_op(tl[2]) == tl[3],
            "%s: entry does not load word 12 and store it to word 4 at once",
            name);
      CHECK(tl[0]->no_spill && tl[2]->no_spill,
            "%s: the temporaries of the copies can be spilled again", name);
   }

   /* 回边：取字 0 的旧值；字 4 -> 字 0；旧值 -> 字 4。都在跳转之前 */
   n = tl_accesses(ir.latch, tl, 8);
   CHECK(n == 4, "%s: latch has %u thread-local accesses, expected 4", name, n);
   if (n == 4) {
      CHECK(is_tl_load(tl[0], 0), "%s: latch does not save word 0 first", name);
      CHECK(is_tl_load(tl[1], 4) && is_tl_store(tl[2], 0) &&
               bi_is_equiv(tl[2]->src[0], tl[1]->dest[0]),
            "%s: latch does not copy word 4 to word 0 second", name);
      CHECK(is_tl_store(tl[3], 4) && bi_is_equiv(tl[3]->src[0], tl[0]->dest[0]),
            "%s: latch does not store the saved word 0 to word 4 last", name);
      CHECK(bi_next_op(tl[3]) == ir.jump,
            "%s: the copies are not right before the jump", name);
   }

   struct sim s;

   sim_init(&s);
   sim_block(&s, ir.latch);
   CHECK(s.slot[0] == SIM_SLOT + 1 && s.slot[1] == SIM_SLOT + 0,
         "%s: after the back edge word 0 = %d, word 4 = %d, expected %d, %d",
         name, s.slot[0], s.slot[1], SIM_SLOT + 1, SIM_SLOT + 0);

   mem_ir_check(&ir, name, before, true);
}

/* 三个 phi 成环，外加一个读环上的字的 phi：只多用一个保存旧值的临时值 */
static void
test_mem_phi_cycle_of_three(void *memctx)
{
   const char *name = "mem_phi_cycle_of_three";
   int before = failures;
   struct mem_ir ir;

   mem_ir_init(&ir, memctx);
   mem_ir_phi(&ir, mem_word(0), mem_word(16), mem_word(4));
   mem_ir_phi(&ir, mem_word(4), mem_word(16), mem_word(8));
   mem_ir_phi(&ir, mem_word(8), mem_word(16), mem_word(0));
   mem_ir_phi(&ir, mem_word(12), mem_word(16), mem_word(4));
   mem_ir_read_word(&ir, 0);
   mem_ir_read_word(&ir, 4);
   mem_ir_read_word(&ir, 8);
   mem_ir_read_word(&ir, 12);
   mem_ir_finish(&ir);

   bi_out_of_ssa(ir.ctx);

   check_header_has_no_store(&ir, name);

   bi_instr *tl[16];
   unsigned n = tl_accesses(ir.latch, tl, 16);
   unsigned loads = 0, stores = 0;

   for (unsigned i = 0; i < n; ++i) {
      loads += tl[i]->op == BI_OPCODE_LOAD_I32;
      stores += tl[i]->op == BI_OPCODE_STORE_I32;
   }

   CHECK(stores == 4 && loads == 4,
         "%s: latch has %u loads and %u stores, expected 4 and 4", name, loads,
         stores);

   struct sim s;

   sim_init(&s);
   sim_block(&s, ir.latch);
   CHECK(s.slot[0] == SIM_SLOT + 1 && s.slot[1] == SIM_SLOT + 2 &&
            s.slot[2] == SIM_SLOT + 0 && s.slot[3] == SIM_SLOT + 1,
         "%s: after the back edge the words are %d %d %d %d", name, s.slot[0],
         s.slot[1], s.slot[2], s.slot[3]);

   mem_ir_check(&ir, name, before, true);
}

/*
 * 一个 phi 的源是同块后一个 phi 的目的字（不成环）：读这个字的拷贝要先做，
 * 与 phi 在块里的先后无关。
 */
static void
test_mem_phi_chain(void *memctx)
{
   const char *name = "mem_phi_chain";
   int before = failures;
   struct mem_ir ir;

   mem_ir_init(&ir, memctx);
   /* 先写字 4 的 phi 排在前面，读字 4 的 phi 排在后面 */
   mem_ir_phi(&ir, mem_word(4), mem_word(12), mem_word(8));
   mem_ir_phi(&ir, mem_word(0), mem_word(12), mem_word(4));
   mem_ir_read_word(&ir, 0);
   mem_ir_read_word(&ir, 4);
   mem_ir_finish(&ir);

   bi_out_of_ssa(ir.ctx);

   bi_instr *tl[8];
   unsigned n = tl_accesses(ir.latch, tl, 8);

   CHECK(n == 4, "%s: latch has %u thread-local accesses, expected 4", name, n);
   if (n == 4) {
      CHECK(is_tl_load(tl[0], 4) && is_tl_store(tl[1], 0),
            "%s: latch does not copy word 4 to word 0 first", name);
      CHECK(is_tl_load(tl[2], 8) && is_tl_store(tl[3], 4),
            "%s: latch does not copy word 8 to word 4 second", name);
   }

   struct sim s;

   sim_init(&s);
   sim_block(&s, ir.latch);
   CHECK(s.slot[0] == SIM_SLOT + 1 && s.slot[1] == SIM_SLOT + 2,
         "%s: after the back edge word 0 = %d, word 4 = %d", name, s.slot[0],
         s.slot[1]);

   mem_ir_check(&ir, name, before, true);
}

/* 源是常量：在边上现做出常量、立刻存进目的字，不经过线程栈里的另一个字 */
static void
test_mem_phi_constant_source(void *memctx)
{
   const char *name = "mem_phi_constant_source";
   int before = failures;
   struct mem_ir ir;

   mem_ir_init(&ir, memctx);
   mem_ir_phi(&ir, mem_word(0), bi_imm_u32(5), mem_word(4));
   mem_ir_read_word(&ir, 0);
   mem_ir_finish(&ir);

   bi_out_of_ssa(ir.ctx);

   check_header_has_no_store(&ir, name);

   bi_instr *tl[8];
   unsigned n = tl_accesses(ir.entry, tl, 8);

   CHECK(n == 1 && is_tl_store(tl[0], 0),
         "%s: entry does not end with exactly one store to word 0", name);
   if (n == 1) {
      bi_instr *def = bi_prev_op(tl[0]);

      CHECK(def->op == BI_OPCODE_IADD_IMM_I32 && def->index == 5 &&
               bi_is_equiv(def->dest[0], tl[0]->src[0]) && def->no_spill,
            "%s: the stored value is not the constant made right before",
            name);
   }

   struct sim s;

   sim_init(&s);
   sim_block(&s, ir.entry);
   CHECK(s.slot[0] == SIM_CONST + 5, "%s: word 0 = %d after the entry edge",
         name, s.slot[0]);

   mem_ir_check(&ir, name, before, true);
}

/* 源在寄存器、目的在线程栈：直接存，不取 */
static void
test_mem_phi_register_source(void *memctx)
{
   const char *name = "mem_phi_register_source";
   int before = failures;
   struct mem_ir ir;

   mem_ir_init(&ir, memctx);

   bi_index next = bi_temp(ir.ctx);

   mem_ir_phi(&ir, mem_word(0), ir.init, next);

   bi_index read = mem_ir_read_word(&ir, 0);
   bi_builder lb = bi_init_builder(ir.ctx, bi_after_block(ir.latch));

   bi_iadd_imm_i32_to(&lb, next, read, 3);
   mem_ir_finish(&ir);

   bi_out_of_ssa(ir.ctx);

   check_header_has_no_store(&ir, name);

   bi_instr *tl[8];
   unsigned n = tl_accesses(ir.entry, tl, 8);

   CHECK(n == 1 && is_tl_store(tl[0], 0) && bi_is_equiv(tl[0]->src[0], ir.init),
         "%s: entry does not store the initial value straight to word 0", name);

   n = tl_accesses(ir.latch, tl, 8);
   CHECK(n == 1 && is_tl_store(tl[0], 0) && bi_is_equiv(tl[0]->src[0], next) &&
            bi_next_op(tl[0]) == ir.jump,
         "%s: latch does not store the next value straight to word 0", name);

   mem_ir_check(&ir, name, before, true);
}

/*
 * 目的在寄存器、源在线程栈，而这个字同时是同块另一个 phi 的目的字：取进 phi
 * 寄存器的那条取要先于写这个字的存，读到的才是进入这条边之前的值。
 */
static void
test_mem_phi_register_dest_reads_old_word(void *memctx)
{
   const char *name = "mem_phi_register_dest_reads_old_word";
   int before = failures;
   struct mem_ir ir;

   mem_ir_init(&ir, memctx);

   bi_index x = bi_temp(ir.ctx);

   mem_ir_phi(&ir, mem_word(0), mem_word(12), mem_word(4));
   mem_ir_phi(&ir, x, mem_word(8), mem_word(0));

   bi_builder hb = bi_init_builder(ir.ctx, bi_after_block(ir.header));
   bi_instr *use = bi_iadd_imm_i32_to(&hb, bi_temp(ir.ctx), x, 1);

   mem_ir_read_word(&ir, 0);
   mem_ir_finish(&ir);

   bi_out_of_ssa(ir.ctx);

   bi_index reg = use->src[0];
   bi_instr *tl[8];
   unsigned n = tl_accesses(ir.latch, tl, 8);

   CHECK(n == 3, "%s: latch has %u thread-local accesses, expected 3", name, n);
   if (n == 3) {
      CHECK(is_tl_load(tl[0], 0) && bi_is_equiv(tl[0]->dest[0], reg),
            "%s: latch does not first load word 0 into the phi register", name);
      CHECK(is_tl_load(tl[1], 4) && is_tl_store(tl[2], 0) &&
               bi_is_equiv(tl[2]->src[0], tl[1]->dest[0]),
            "%s: latch does not copy word 4 to word 0 after that", name);
   }

   struct sim s;

   sim_init(&s);
   sim_block(&s, ir.latch);
   CHECK(s.reg[reg.value] == SIM_SLOT + 0 && s.slot[0] == SIM_SLOT + 1,
         "%s: after the back edge the phi register = %d, word 0 = %d", name,
         s.reg[reg.value], s.slot[0]);

   mem_ir_check(&ir, name, before, true);
}

/* 目的字与源字相同：这条边上不产生访存 */
static void
test_mem_phi_same_word(void *memctx)
{
   const char *name = "mem_phi_same_word";
   int before = failures;
   struct mem_ir ir;

   mem_ir_init(&ir, memctx);
   mem_ir_phi(&ir, mem_word(0), mem_word(8), mem_word(0));
   mem_ir_read_word(&ir, 0);
   mem_ir_finish(&ir);

   bi_out_of_ssa(ir.ctx);

   bi_instr *tl[8];

   CHECK(tl_accesses(ir.latch, tl, 8) == 0,
         "%s: latch copies a word onto itself", name);
   CHECK(tl_accesses(ir.entry, tl, 8) == 2,
         "%s: entry does not copy word 8 to word 0", name);

   mem_ir_check(&ir, name, before, true);
}

/*
 * 同一个前驱有两个后继，其中一个后继上有被溢出的 phi：拷贝放在那个后继的
 * 开头，不放在前驱的末尾。放在前驱末尾的话，走另一个后继的路径上目的字也被
 * 改写。
 */
static void
test_mem_phi_pred_with_two_successors(void *memctx)
{
   const char *name = "mem_phi_pred_with_two_successors";
   int before = failures;
   bi_builder *b = bit_builder(memctx);
   bi_context *ctx = b->shader;

   ctx->arch = 10;

   bi_block *entry = list_first_entry(&ctx->blocks, bi_block, link);
   bi_block *left = bit_block(ctx);
   bi_block *right = bit_block(ctx);

   bi_block_add_successor(entry, left);
   bi_block_add_successor(entry, right);

   bi_index cond = bi_iadd_imm_i32(b, bi_zero(), 7);

   bi_store_tl(b, 32, bi_iadd_imm_i32(b, bi_zero(), 100), 0, BI_TL_SPILL_SSA);
   bi_store_tl(b, 32, bi_iadd_imm_i32(b, bi_zero(), 108), 8, BI_TL_SPILL_SSA);

   bi_instr *branch = bi_branchz_i16(b, cond, bi_zero(), BI_CMPF_NE);

   branch->branch_target = right;

   bi_builder lb = bi_init_builder(ctx, bi_after_block(left));
   bi_instr *phi = bi_phi_to(&lb, mem_word(0), 1);

   phi->src[0] = mem_word(8);

   bi_index v = bi_temp(ctx);

   bi_load_tl(&lb, 32, v, 0, BI_TL_SPILL_SSA);
   bi_iadd_imm_i32(&lb, v, 1);

   /* 另一个后继读字 0：它要的是 phi 没有执行时的内容 */
   bi_builder rb = bi_init_builder(ctx, bi_after_block(right));
   bi_index w = bi_temp(ctx);

   bi_load_tl(&rb, 32, w, 0, BI_TL_SPILL_SSA);
   bi_iadd_imm_i32(&rb, w, 2);

   struct bi_spill_check *snap = bi_spill_check_begin(ctx);

   bi_out_of_ssa(ctx);

   bi_instr *tl[8];

   CHECK(tl_accesses(entry, tl, 8) == 0,
         "%s: the copy was put at the end of the predecessor", name);
   CHECK(bi_prev_op(branch) != NULL && bi_prev_op(branch)->op != BI_OPCODE_LOAD_I32,
         "%s: a load was put before the branch of the predecessor", name);

   bi_instr *first = list_first_entry(&left->instructions, bi_instr, link);
   bi_instr *second = bi_next_op(first);

   CHECK(is_tl_load(first, 8) && is_tl_store(second, 0) &&
            bi_is_equiv(second->src[0], first->dest[0]),
         "%s: the successor does not start with the copy of word 8 to word 0",
         name);

   const bool ok = bi_spill_check_run(ctx, snap, name);

   CHECK(ok, "%s: bi_spill_check failed", name);
   ralloc_free(snap);

   if (failures != before) {
      printf("%s: shader after bi_out_of_ssa:\n", name);
      bi_print_shader(ctx, stdout);
   }
}

/*
 * 自检能查出错的拷贝次序：互为源的两个 phi 手工降成"先 字 4 -> 字 0，再
 * 字 0 -> 字 4"，第二个拷贝读到的已经是新值，自检必须报错。
 */
static void
test_spill_check_rejects_sequential_swap(void *memctx)
{
   const char *name = "spill_check_rejects_sequential_swap";
   int before = failures;
   struct mem_ir ir;

   mem_ir_init(&ir, memctx);

   bi_instr *phi_a = mem_ir_phi(&ir, mem_word(0), mem_word(8), mem_word(4));
   bi_instr *phi_b = mem_ir_phi(&ir, mem_word(4), mem_word(12), mem_word(0));

   mem_ir_read_word(&ir, 0);
   mem_ir_read_word(&ir, 4);
   mem_ir_finish(&ir);

   const unsigned from[2][2] = {{8, 12}, {4, 0}};
   bi_block *preds[2] = {ir.entry, ir.latch};

   for (unsigned p = 0; p < 2; ++p) {
      bi_builder b = bi_init_builder(ir.ctx, bi_after_block_logical(preds[p]));

      for (unsigned k = 0; k < 2; ++k) {
         bi_index tmp = bi_temp(ir.ctx);

         bi_load_tl(&b, 32, tmp, from[p][k], BI_TL_SPILL_PHI);
         bi_store_tl(&b, 32, tmp, k * 4, BI_TL_SPILL_PHI);
      }
   }

   bi_remove_instruction(phi_a);
   bi_remove_instruction(phi_b);

   printf("%s: the bi_spill_check lines on stderr are expected\n", name);
   mem_ir_check(&ir, name, before, false);
}

int
main(void)
{
   void *memctx = ralloc_context(NULL);

   test_stop_at_reload(memctx);
   test_no_redefinition(memctx);
   test_redefinition_reads_old_value(memctx);
   test_self_loop_branch_reads_current_value(memctx);
   test_mem_phi_swap(memctx);
   test_mem_phi_cycle_of_three(memctx);
   test_mem_phi_chain(memctx);
   test_mem_phi_constant_source(memctx);
   test_mem_phi_register_source(memctx);
   test_mem_phi_register_dest_reads_old_word(memctx);
   test_mem_phi_same_word(memctx);
   test_mem_phi_pred_with_two_successors(memctx);
   test_spill_check_rejects_sequential_swap(memctx);

   ralloc_free(memctx);

   if (failures) {
      printf("%d check(s) failed\n", failures);
      return 1;
   }

   printf("all checks passed\n");
   return 0;
}
