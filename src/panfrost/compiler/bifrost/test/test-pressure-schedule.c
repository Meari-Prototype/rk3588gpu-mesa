/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 压力调度（bi_pressure_schedule）访存依赖的单测。
 *
 * 压力调度在一个块里重排指令，访存之间只靠依赖图保持先后。规则（见
 * bi_pressure_schedule.c 的 create_dag）：读排在之前的写之后；写排在之前的每
 * 一条读与之前的写之后；原子操作、屏障、调度屏障与丢弃排在之前的全部访存之后，
 * 之后的访存排在它们之后；原子读与易变的读彼此保持程序次序；别的读之间不加
 * 依赖。
 *
 * 用例用 bi_builder 直接造一个块，地址与写入的值都取常数，指令之间没有数据
 * 依赖，图里的边全来自访存的规则。用 bi_pressure_schedule_deps 取出依赖图，按
 * "沿边可达"核对先后：两条指令之间有一条路径，调度就不会交换它们。最后一个
 * 用例调 bi_pressure_schedule，核对它确实利用了读之间的余地，并且排出的次序
 * 仍满足上面的规则。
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

/* 一个块的依赖图与它的可达关系 */
struct graph {
   unsigned n;
   bi_instr **order;
   bool *deps;
   bool *reach; /* reach[i * n + j]：第 i 条沿边能到第 j 条，即 i 要排在 j 之后 */
};

static struct graph
graph_build(bi_context *ctx, void *memctx)
{
   struct graph g;
   bi_block *block = list_first_entry(&ctx->blocks, bi_block, link);

   g.n = bi_pressure_schedule_deps(ctx, block, memctx, &g.order, &g.deps);
   g.reach = rzalloc_array(memctx, bool, g.n * g.n);
   memcpy(g.reach, g.deps, g.n * g.n * sizeof(bool));

   /* Floyd–Warshall 求传递闭包 */
   for (unsigned k = 0; k < g.n; ++k) {
      for (unsigned i = 0; i < g.n; ++i) {
         if (!g.reach[i * g.n + k])
            continue;
         for (unsigned j = 0; j < g.n; ++j)
            g.reach[i * g.n + j] |= g.reach[k * g.n + j];
      }
   }

   return g;
}

static unsigned
graph_index(const struct graph *g, const bi_instr *I)
{
   for (unsigned i = 0; i < g->n; ++i) {
      if (g->order[i] == I)
         return i;
   }

   return ~0u;
}

/* later 必须排在 earlier 之后 */
static bool
ordered_after(const struct graph *g, const bi_instr *later,
              const bi_instr *earlier)
{
   unsigned i = graph_index(g, later), j = graph_index(g, earlier);
   return i < g->n && j < g->n && g->reach[i * g->n + j];
}

static bool
direct_dep(const struct graph *g, const bi_instr *later, const bi_instr *earlier)
{
   unsigned i = graph_index(g, later), j = graph_index(g, earlier);
   return i < g->n && j < g->n && g->deps[i * g->n + j];
}

static bool
unordered(const struct graph *g, const bi_instr *a, const bi_instr *b)
{
   return !ordered_after(g, a, b) && !ordered_after(g, b, a);
}

static bi_builder *
block_init(void *memctx)
{
   bi_builder *b = bit_builder(memctx);

   b->shader->arch = 10;
   return b;
}

/* 一条可以与别的读交换先后的读，与 bi_emit_load 对普通的读的置位相同 */
static bi_instr *
emit_read(bi_builder *b, enum bi_seg seg, uint32_t addr)
{
   bi_instr *I = bi_load_i32_to(b, bi_temp(b->shader), bi_imm_u32(addr),
                                bi_zero(), seg, 0);
   I->load_reorderable = true;
   return I;
}

/* 原子读或易变的读：load_reorderable 为假 */
static bi_instr *
emit_ordered_read(bi_builder *b, uint32_t addr)
{
   return bi_load_i32_to(b, bi_temp(b->shader), bi_imm_u32(addr), bi_zero(),
                         BI_SEG_NONE, 0);
}

static bi_instr *
emit_write(bi_builder *b, uint32_t addr)
{
   return bi_store_i32(b, bi_imm_u32(7), bi_imm_u32(addr), bi_zero(),
                       BI_SEG_NONE, 0);
}

static void
report(bi_builder *b, const char *name, int before)
{
   if (failures != before) {
      printf("%s: block:\n", name);
      bi_print_shader(b->shader, stdout);
   }
}

/*
 * 全局、共享内存、线程栈的读与图像的读之间都不加依赖：读不改内存，交换先后
 * 读到的值不变。读串成链时这一项不通过。
 */
static void
test_reads_unordered(void *memctx)
{
   const char *name = "reads_unordered";
   int before = failures;
   bi_builder *b = block_init(memctx);

   bi_instr *reads[4];
   reads[0] = emit_read(b, BI_SEG_NONE, 0x100);
   reads[1] = emit_read(b, BI_SEG_WLS, 0x40);
   reads[2] = emit_read(b, BI_SEG_TL, 0x10);
   reads[3] = bi_ld_tex_imm_to(b, bi_temp(b->shader), bi_imm_u32(0),
                               bi_imm_u32(0), BI_REGISTER_FORMAT_AUTO,
                               BI_VECSIZE_NONE, 0);
   reads[3]->load_reorderable = true;

   struct graph g = graph_build(b->shader, memctx);

   for (unsigned i = 0; i < 4; ++i) {
      for (unsigned j = i + 1; j < 4; ++j) {
         CHECK(unordered(&g, reads[i], reads[j]),
               "%s: reads %u and %u are ordered against each other", name, i, j);
      }
   }

   report(b, name, before);
}

/*
 * 写排在它之前的每一条读之后（先读后写），其后的读排在它之后（先写后读），
 * 写与写保持先后。写对上一个写之后的每一条读都有直接的边。
 */
static void
test_write_after_reads(void *memctx)
{
   const char *name = "write_after_reads";
   int before = failures;
   bi_builder *b = block_init(memctx);

   bi_instr *r0 = emit_read(b, BI_SEG_NONE, 0x100);
   bi_instr *r1 = emit_read(b, BI_SEG_WLS, 0x40);
   bi_instr *r2 = emit_read(b, BI_SEG_NONE, 0x200);
   bi_instr *w0 = emit_write(b, 0x100);
   bi_instr *r3 = emit_read(b, BI_SEG_NONE, 0x100);
   bi_instr *r4 = emit_read(b, BI_SEG_NONE, 0x300);
   bi_instr *w1 = emit_write(b, 0x300);

   struct graph g = graph_build(b->shader, memctx);
   bi_instr *first_reads[] = {r0, r1, r2};

   for (unsigned i = 0; i < 3; ++i) {
      CHECK(ordered_after(&g, w0, first_reads[i]),
            "%s: first write is not after read %u", name, i);
      CHECK(direct_dep(&g, w0, first_reads[i]),
            "%s: first write has no edge to read %u", name, i);
      CHECK(ordered_after(&g, w1, first_reads[i]),
            "%s: second write is not after read %u", name, i);
   }

   CHECK(ordered_after(&g, r3, w0), "%s: read after the write moved above it", name);
   CHECK(ordered_after(&g, r4, w0), "%s: read after the write moved above it", name);
   CHECK(ordered_after(&g, w1, w0), "%s: the two writes are not ordered", name);
   CHECK(ordered_after(&g, w1, r3) && ordered_after(&g, w1, r4),
         "%s: second write is not after the reads before it", name);
   CHECK(unordered(&g, r3, r4), "%s: reads between the writes are ordered", name);

   report(b, name, before);
}

/*
 * 原子操作、工作组屏障、调度屏障与丢弃：之前的读与写都排在它之前，之后的读与
 * 写都排在它之后。
 */
enum fence_kind { FENCE_ATOMIC, FENCE_BARRIER, FENCE_SCHED_BARRIER, FENCE_DISCARD };

static bi_instr *
emit_fence(bi_builder *b, enum fence_kind kind)
{
   switch (kind) {
   case FENCE_ATOMIC:
      return bi_atom_return_i32_to(b, bi_temp(b->shader), bi_imm_u32(1),
                                   bi_imm_u32(0x500), bi_zero(),
                                   BI_ATOM_OPC_AADD, 1);
   case FENCE_BARRIER:
      return bi_barrier(b);
   case FENCE_SCHED_BARRIER: {
      bi_instr *I = bi_nop(b);
      I->scheduling_barrier = true;
      return I;
   }
   case FENCE_DISCARD:
      return bi_discard_f32(b, bi_zero(), bi_zero(), BI_CMPF_EQ);
   }

   return NULL;
}

static void
test_fence(void *memctx, enum fence_kind kind, const char *name)
{
   int before = failures;
   bi_builder *b = block_init(memctx);

   bi_instr *w0 = emit_write(b, 0x80);
   bi_instr *r0 = emit_read(b, BI_SEG_NONE, 0x100);
   bi_instr *r1 = emit_read(b, BI_SEG_WLS, 0x40);
   bi_instr *fence = emit_fence(b, kind);
   bi_instr *r2 = emit_read(b, BI_SEG_NONE, 0x100);
   bi_instr *w1 = emit_write(b, 0x200);

   struct graph g = graph_build(b->shader, memctx);

   CHECK(ordered_after(&g, fence, w0), "%s: write before the fence moved below it", name);
   CHECK(ordered_after(&g, fence, r0) && ordered_after(&g, fence, r1),
         "%s: a read before the fence can move below it", name);
   CHECK(ordered_after(&g, r2, fence), "%s: read after the fence can move above it", name);
   CHECK(ordered_after(&g, w1, fence), "%s: write after the fence can move above it", name);

   report(b, name, before);
}

/*
 * 原子读与易变的读（load_reorderable 为假）彼此保持程序次序：同一处的两次原子读，
 * 后一次不能读到更早的值。它们与普通的读之间不加依赖。
 */
static void
test_ordered_reads(void *memctx)
{
   const char *name = "ordered_reads";
   int before = failures;
   bi_builder *b = block_init(memctx);

   bi_instr *a0 = emit_ordered_read(b, 0x100);
   bi_instr *plain = emit_read(b, BI_SEG_NONE, 0x200);
   bi_instr *a1 = emit_ordered_read(b, 0x100);
   bi_instr *w = emit_write(b, 0x100);

   struct graph g = graph_build(b->shader, memctx);

   CHECK(ordered_after(&g, a1, a0), "%s: the two ordered reads can be swapped", name);
   CHECK(unordered(&g, plain, a0) && unordered(&g, plain, a1),
         "%s: a plain read is ordered against the ordered reads", name);
   CHECK(ordered_after(&g, w, a0) && ordered_after(&g, w, a1) &&
            ordered_after(&g, w, plain),
         "%s: the write is not after every read", name);

   report(b, name, before);
}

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

/*
 * 调度之后的次序。程序次序是先读 a0～a3、再读 b0～b3；b 的和先算出来，再逐个
 * 加上 a，最后两次写。读串成链时 a 的读只能排在 b 的读之前，a 的 4 个值要一直
 * 活到 b 的和算完；读的先后放开之后，调度把 a 的读挪到 b 的和之后、各自的加法
 * 之前，同时活着的值变少。两次写仍在全部读之后。
 *
 * chain_reads 为真时按 struct bi_alloc_config 的 pressure_chain_reads 调度：只用
 * 读串成链的图，8 条读保持程序次序。
 */
static void
test_schedule_uses_freedom(void *memctx, bool chain_reads)
{
   const char *name = chain_reads ? "schedule_chain_reads_keeps_order"
                                  : "schedule_uses_freedom";
   int before = failures;
   bi_builder *b = block_init(memctx);
   bi_context *ctx = b->shader;
   bi_block *block = list_first_entry(&ctx->blocks, bi_block, link);

   bi_instr *a[4], *bv[4];
   for (unsigned i = 0; i < 4; ++i)
      a[i] = emit_read(b, BI_SEG_NONE, 0x100 + 4 * i);
   for (unsigned i = 0; i < 4; ++i)
      bv[i] = emit_read(b, BI_SEG_NONE, 0x200 + 4 * i);

   bi_index sum_b = bi_iadd_u32(b, bv[0]->dest[0], bv[1]->dest[0], false);
   sum_b = bi_iadd_u32(b, sum_b, bv[2]->dest[0], false);
   sum_b = bi_iadd_u32(b, sum_b, bv[3]->dest[0], false);
   bi_index sum = sum_b;
   for (unsigned i = 0; i < 4; ++i)
      sum = bi_iadd_u32(b, sum, a[i]->dest[0], false);
   bi_instr *w0 = bi_store_i32(b, sum, bi_imm_u32(0x300), bi_zero(),
                               BI_SEG_NONE, 0);
   bi_instr *w1 = bi_store_i32(b, sum_b, bi_imm_u32(0x304), bi_zero(),
                               BI_SEG_NONE, 0);

   bi_pressure_schedule(ctx,
                        &(struct bi_alloc_config){.pressure_chain_reads =
                                                     chain_reads});

   int last_b = -1, first_a = 1 << 30;
   for (unsigned i = 0; i < 4; ++i) {
      last_b = MAX2(last_b, position(block, bv[i]));
      first_a = MIN2(first_a, position(block, a[i]));
   }

   if (chain_reads) {
      bi_instr *reads[8] = {a[0], a[1], a[2], a[3], bv[0], bv[1], bv[2], bv[3]};

      for (unsigned i = 1; i < 8; ++i) {
         CHECK(position(block, reads[i - 1]) < position(block, reads[i]),
               "%s: read %u (position %d) is no longer before read %u"
               " (position %d)",
               name, i - 1, position(block, reads[i - 1]), i,
               position(block, reads[i]));
      }
   } else {
      CHECK(last_b < first_a,
            "%s: the a reads (first at %d) were not moved below the b reads (last at %d)",
            name, first_a, last_b);
   }

   for (unsigned i = 0; i < 4; ++i) {
      CHECK(position(block, a[i]) < position(block, w0) &&
               position(block, bv[i]) < position(block, w0),
            "%s: read %u moved below the first write", name, i);
   }
   CHECK(position(block, w0) < position(block, w1), "%s: the writes were swapped", name);

   report(b, name, before);
}

int
main(void)
{
   void *memctx = ralloc_context(NULL);

   test_reads_unordered(memctx);
   test_write_after_reads(memctx);
   test_fence(memctx, FENCE_ATOMIC, "fence_atomic");
   test_fence(memctx, FENCE_BARRIER, "fence_barrier");
   test_fence(memctx, FENCE_SCHED_BARRIER, "fence_scheduling_barrier");
   test_fence(memctx, FENCE_DISCARD, "fence_discard");
   test_ordered_reads(memctx);
   test_schedule_uses_freedom(memctx, false);
   test_schedule_uses_freedom(memctx, true);

   ralloc_free(memctx);

   if (failures) {
      printf("%d check(s) failed\n", failures);
      return 1;
   }

   printf("all checks passed\n");
   return 0;
}
