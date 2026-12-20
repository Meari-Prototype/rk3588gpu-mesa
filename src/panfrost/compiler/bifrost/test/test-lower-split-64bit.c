/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * Valhall 拆分 64 位源降级（va_lower_split_64bit）在 SSA 预溢出之后的单测。
 *
 * 这一趟按 SSA 值编号建一张"写出指令"表，表长取进入时的 ssa_alloc。分配寄存器
 * 时 SSA 预溢出之后还要再运行一遍，这时溢出进线程栈的 phi 的目的是线程栈里的字：
 * 类型为 BI_INDEX_FAU、memory 为真、value 是线程栈里的字节偏移，不是 SSA 值。
 * 这种目的不能进表：字节偏移不小于表长时写到表外，踩坏紧挨着的堆块；小于表长
 * 时把另一个 SSA 值的写出指令盖成这个 phi，同一条 SPLIT 拆出的两半就认不出来。
 *
 * 每个用例用 bi_builder 直接造中间表示，调 va_lower_split_64bit 之后逐条核对。
 * 第一个用例的表长与字节偏移取自开发板上出错的片元着色器（vkray 的 rq.frag，
 * 片元段用光线查询）：同一份 SPIR-V 在电脑上按 Mali-G610 离线编译，SSA 预溢出
 * 之后进入这一趟时 ssa_alloc 为 1213，线程栈里的 phi 目的有字节偏移 1252、1256、
 * 1260、1264 四个，都不小于 1213。
 * 文档：UMC-CC-COMP
 */

#include <stdio.h>
#include <stdlib.h>

#include "bi_builder.h"
#include "bi_test.h"
#include "compiler.h"
#include "va_compiler.h"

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

/* 块里的指令条数，用来核降级插没插 COLLECT 与 SPLIT */
static unsigned
count_instrs(bi_block *block)
{
   unsigned n = 0;

   bi_foreach_instr_in_block(block, I)
      n++;
   return n;
}

/* 两个块：入口算出地址的两半，第二个块开头是目的在线程栈里的 phi，之后是
 * 以这两半为 64 位地址的 LOAD.i32。 */
struct split_ir {
   bi_context *ctx;
   bi_block *entry, *body;
   bi_instr *split; /* 入口里拆出地址两半的 SPLIT，没有时为 NULL */
   bi_instr *load;  /* body 末尾的 LOAD.i32 */
   bi_index lo, hi; /* LOAD 的两个地址源 */
};

/* 地址两半来自同一条 SPLIT（same_split 为真），或来自两条互不相干的加法 */
static void
split_ir_init(struct split_ir *ir, void *memctx, bool same_split)
{
   bi_builder *b = bit_builder(memctx);

   ir->ctx = b->shader;
   ir->ctx->arch = 10;
   ir->entry = list_first_entry(&ir->ctx->blocks, bi_block, link);
   ir->body = bit_block(ir->ctx);
   bi_block_add_successor(ir->entry, ir->body);

   if (same_split) {
      bi_index lo = bi_iadd_imm_i32(b, bi_zero(), 16);
      bi_index hi = bi_iadd_imm_i32(b, bi_zero(), 0);
      bi_instr *collect = bi_collect_i32_to(b, bi_temp(ir->ctx), 2);

      collect->src[0] = lo;
      collect->src[1] = hi;
      ir->lo = bi_temp(ir->ctx);
      ir->hi = bi_temp(ir->ctx);
      ir->split = bi_split_i32_to(b, 2, collect->dest[0]);
      ir->split->dest[0] = ir->lo;
      ir->split->dest[1] = ir->hi;
   } else {
      ir->split = NULL;
      ir->lo = bi_iadd_imm_i32(b, bi_zero(), 16);
      ir->hi = bi_iadd_imm_i32(b, bi_zero(), 0);
   }
}

/* 在 body 开头放一个目的在线程栈里 byte_offset 处的 phi，源是入口里的一个常数 */
static bi_instr *
add_mem_phi(struct split_ir *ir, unsigned byte_offset)
{
   bi_builder b = bi_init_builder(ir->ctx, bi_before_block(ir->body));
   bi_instr *phi = bi_phi_to(&b, mem_word(byte_offset), 1);

   phi->src[0] = bi_imm_u32(byte_offset);
   return phi;
}

static void
add_load(struct split_ir *ir)
{
   bi_builder b = bi_init_builder(ir->ctx, bi_after_block(ir->body));

   ir->load = bi_load_i32_to(&b, bi_temp(ir->ctx), ir->lo, ir->hi,
                             BI_SEG_NONE, 0);
}

static void
check_mem_phi_kept(const char *name, bi_instr *phi, unsigned byte_offset)
{
   CHECK(phi->dest[0].type == BI_INDEX_FAU && phi->dest[0].memory &&
            phi->dest[0].value == byte_offset,
         "%s: phi destination changed (type %u, memory %u, value %u; want "
         "thread-local word %u)",
         name, (unsigned)phi->dest[0].type, (unsigned)phi->dest[0].memory,
         phi->dest[0].value, byte_offset);
}

/* 开发板上出错的着色器的表长与字节偏移，外加一个远在表外的偏移。表只能按 SSA
 * 值记，线程栈里的 phi 目的一个也不进表；地址两半来自两条加法，LOAD 正常降级
 * 成 COLLECT 加 SPLIT，取 SPLIT 拆出的两个新值。 */
static void
test_mem_phi_offsets_beyond_table(void *memctx)
{
   const char *name = "mem_phi_offsets_beyond_table";
   /* 前四个是开发板上出错的着色器的取值（见文件头）；最后一个让表外写入
    * 落在离表 2 GiB 远的地方 */
   static const unsigned offsets[] = {1252, 1256, 1260, 1264, 1u << 28};
   bi_instr *phis[ARRAY_SIZE(offsets)];
   struct split_ir ir;

   split_ir_init(&ir, memctx, false);
   for (unsigned i = 0; i < ARRAY_SIZE(offsets); i++)
      phis[i] = add_mem_phi(&ir, offsets[i]);
   add_load(&ir);

   CHECK(ir.ctx->ssa_alloc <= 1213, "%s: test IR uses %u SSA values", name,
         ir.ctx->ssa_alloc);
   ir.ctx->ssa_alloc = 1213;

   const unsigned before = count_instrs(ir.body);
   va_lower_split_64bit(ir.ctx);

   for (unsigned i = 0; i < ARRAY_SIZE(offsets); i++)
      check_mem_phi_kept(name, phis[i], offsets[i]);

   CHECK(count_instrs(ir.body) == before + 2,
         "%s: want COLLECT and SPLIT before the LOAD, block has %u -> %u "
         "instruction(s)",
         name, before, count_instrs(ir.body));

   bi_instr *split = bi_prev_op(ir.load);
   CHECK(split != NULL && split->op == BI_OPCODE_SPLIT_I32 &&
            bi_is_equiv(ir.load->src[0], split->dest[0]) &&
            bi_is_equiv(ir.load->src[1], split->dest[1]),
         "%s: LOAD address is not read from the inserted SPLIT", name);
   CHECK(ir.load->src[0].value >= 1213 && ir.load->src[1].value >= 1213,
         "%s: SPLIT destinations %u, %u are not new values", name,
         ir.load->src[0].value, ir.load->src[1].value);
}

/* 地址两半来自同一条 SPLIT 时不用降级。线程栈里的 phi 的字节偏移恰好等于其中
 * 一半的 SSA 编号，phi 又排在 SPLIT 之后：这个 phi 不能把表里那一半的写出指令
 * 盖掉，否则两半认不出来自同一条 SPLIT，会多插一对 COLLECT 与 SPLIT。 */
static void
test_mem_phi_does_not_hide_split(void *memctx)
{
   const char *name = "mem_phi_does_not_hide_split";
   struct split_ir ir;

   split_ir_init(&ir, memctx, true);
   bi_instr *phi = add_mem_phi(&ir, ir.lo.value);
   add_load(&ir);

   const unsigned before = count_instrs(ir.body);
   va_lower_split_64bit(ir.ctx);

   check_mem_phi_kept(name, phi, ir.lo.value);
   CHECK(count_instrs(ir.body) == before,
         "%s: LOAD with both halves from one SPLIT was lowered (%u -> %u "
         "instruction(s))",
         name, before, count_instrs(ir.body));
   CHECK(bi_is_equiv(ir.load->src[0], ir.lo) &&
            bi_is_equiv(ir.load->src[1], ir.hi),
         "%s: LOAD address sources were rewritten", name);
}

/* 没有线程栈里的 phi 时的两种基本情况：两半来自同一条 SPLIT 不降级，来自两条
 * 加法降级。 */
static void
test_without_mem_phi(void *memctx)
{
   const char *name = "without_mem_phi";
   struct split_ir same, apart;

   split_ir_init(&same, memctx, true);
   add_load(&same);
   unsigned before = count_instrs(same.body);
   va_lower_split_64bit(same.ctx);
   CHECK(count_instrs(same.body) == before,
         "%s: LOAD with both halves from one SPLIT was lowered", name);

   split_ir_init(&apart, memctx, false);
   add_load(&apart);
   before = count_instrs(apart.body);
   va_lower_split_64bit(apart.ctx);
   CHECK(count_instrs(apart.body) == before + 2,
         "%s: LOAD with halves from two ADDs was not lowered (%u -> %u "
         "instruction(s))",
         name, before, count_instrs(apart.body));
}

int
main(void)
{
   void *memctx = ralloc_context(NULL);

   test_without_mem_phi(memctx);
   test_mem_phi_does_not_hide_split(memctx);
   test_mem_phi_offsets_beyond_table(memctx);

   ralloc_free(memctx);

   if (failures) {
      printf("%d check(s) failed\n", failures);
      return 1;
   }

   printf("all checks passed\n");
   return 0;
}
