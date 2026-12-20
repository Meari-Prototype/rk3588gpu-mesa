/*
 * Copyright 2023-2024 Alyssa Rosenzweig
 * Copyright 2023-2024 Valve Corporation
 * Copyright 2022,2025 Collabora Ltd.
 * Copyright 2025 Arm Ltd.
 * SPDX-License-Identifier: MIT
 */

#include "c99_alloca.h" /* rk3588gpu-win：alloca（Windows 在 <malloc.h>；x64 上碰巧经 SSE 头带进来，ARM64 没有） */
#include "util/bitset.h"
#include "util/hash_table.h"
#include "util/ralloc.h"
#include "util/u_dynarray.h"
#include "util/u_qsort.h"
#include "bi_builder.h"
#include "bifrost_nir.h"
#include "compiler.h"

/* allow at least this many temporaries for spilling */
#define MIN_TEMPS_FOR_SPILL 4

/* 求循环头的入口集合时至多试做这么多遍，见 choose_loop_entry_sets。语料上
 * 1、2、4、8 遍的溢出代价合计是 993580、991310、987510、987510：第 4 遍之后
 * 不再有新的值要排除 */
#define LOOP_ENTRY_DRY_RUNS 4

/*
 * An implementation of "Register Spilling and Live-Range Splitting for SSA-Form
 * Programs" by Braun and Hack.
 */

/*
 * Next-use distances are logically in ℤ ∪ {∞}. Modeled as saturating uint32 and
 * referred to as dist_t.
 *
 * next_uses represents a next-use map. This is a sparse data structure mapping
 * variable names to next-use dist_t's. Variables with no later use (infinite
 * next-use distance) are not stored explicitly, making the time/space
 * requirements O(live variables). This is important for performance and memory
 * usage on big shaders with many blocks.
 *
 * For now, next_uses is backed by a Mesa hash table, but it could be optimized
 * to something more specialized in the future.
 */
#define DIST_INFINITY (UINT32_MAX)
typedef uint32_t dist_t;

static dist_t
dist_sum(dist_t A, dist_t B)
{
   return (A + B < A) ? DIST_INFINITY : (A + B);
}

struct next_uses {
   struct hash_table_u64 *ht;
};

static void
init_next_uses(struct next_uses *nu, void *memctx)
{
   nu->ht = _mesa_hash_table_u64_create(memctx);
}

static void
destroy_next_uses(struct next_uses *nu)
{
   _mesa_hash_table_u64_destroy(nu->ht);
}

static void
clear_next_uses(struct next_uses *nu)
{
   _mesa_hash_table_u64_clear(nu->ht);
}

static void
copy_next_uses(struct next_uses *nu, const struct next_uses *from)
{
   clear_next_uses(nu);

   hash_table_u64_foreach(from->ht, use) {
      _mesa_hash_table_u64_insert(nu->ht, use.key, use.data);
   }
}

static void
set_next_use(struct next_uses *nu, unsigned node, dist_t dist)
{
   if (dist == DIST_INFINITY) {
      _mesa_hash_table_u64_remove(nu->ht, node);
   } else {
      uintptr_t as_ptr = (uintptr_t)(dist + 1);
      assert(as_ptr != 0 && "non-NULL");

      _mesa_hash_table_u64_insert(nu->ht, node, (void *)as_ptr);
   }
}

static dist_t
search_next_uses(const struct next_uses *nu, unsigned node)
{
   void *ent = _mesa_hash_table_u64_search(nu->ht, node);
   if (!ent)
      return DIST_INFINITY;

   return ((uintptr_t)ent) - 1;
}

#define foreach_next_use(nu, node, dist)                                       \
   hash_table_u64_foreach((nu)->ht, use_)                                      \
      for (uint32_t _terminator = 1, node = use_.key,                          \
                    UNUSED dist = ((uintptr_t)use_.data) - 1;                  \
           _terminator != 0; _terminator = 0)

/*
 * Calculate the minimum of two next-use sets. Values absent from one of the
 * underlying sets are infinity so do not contribute to the minimum, instead
 * acting like a set union.
 */
static bool
minimum_next_uses(struct next_uses *nu, const struct next_uses *from)
{
   bool progress = false;

   foreach_next_use(from, node, from_dist) {
      dist_t nu_dist = search_next_uses(nu, node);

      if (from_dist < nu_dist) {
         set_next_use(nu, node, from_dist);
         progress = true;
      }
   }

   return progress;
}

static uint32_t
instr_cycles(const bi_instr *I)
{
   return 1;
}

struct spill_block {
   /* Set of values available in the register file at the end */
   unsigned W_exit[BI_MAX_REGS];
   unsigned nW_exit;

   unsigned W_entry[BI_MAX_REGS];
   unsigned nW_entry;

   /* Set of live-out spilled values at the end of the block */
   unsigned *S_exit;
   unsigned nS_exit;

   unsigned *S_entry;
   unsigned nS_entry;

   /* Estimate */
   uint32_t cycles;

   /* Next-use maps at the start/end of the block */
   struct next_uses next_use_in;
   struct next_uses next_use_out;
};

/*
 * 着色器里的各个循环：headers[i] 是第 i 个循环的头，blocks[i] 是这个循环的块
 * 位图。
 */
struct spill_loops {
   unsigned count;
   bi_block **headers;
   BITSET_WORD **blocks;

   /* 每个块的循环深度（bi_calc_block_loop_depths），下标是 bi_block::index */
   uint32_t *depth;
};

/* 要先求出支配关系（bi_calc_dominance） */
static struct spill_loops
find_spill_loops(bi_context *ctx, void *memctx)
{
   struct spill_loops loops = {0};

   bi_foreach_block(ctx, block)
      loops.count += block->loop_header;

   loops.depth = bi_calc_block_loop_depths(ctx, memctx);
   loops.headers = rzalloc_array(memctx, bi_block *, loops.count);
   loops.blocks = rzalloc_array(memctx, BITSET_WORD *, loops.count);

   unsigned n = 0;

   bi_foreach_block(ctx, header) {
      if (!header->loop_header)
         continue;

      loops.headers[n] = header;
      loops.blocks[n] = BITSET_RZALLOC(memctx, ctx->num_blocks);
      bi_find_loop_blocks(ctx, header, loops.blocks[n]);
      n++;
   }

   return loops;
}

/* 以 header 为头的循环是第几个 */
static unsigned
spill_loop_index(const struct spill_loops *loops, const bi_block *header)
{
   for (unsigned i = 0; i < loops->count; ++i) {
      if (loops->headers[i] == header)
         return i;
   }

   UNREACHABLE("not a loop header");
}

struct spill_ctx {
   void *memctx;
   bi_context *shader;
   bi_block *block;

   /* Set of values currently available in the register file */
   BITSET_WORD *W;

   /* |W| = Current register pressure */
   unsigned nW;

   /* Local IPs of next-use */
   dist_t *next_uses;

   /* Current local IP relative to the start of the block */
   uint32_t ip;

   /* Set of live values that have been spilled. Contrary to the paper, this
    * is not a subset of W: the definition in the paper is bogus.
    */
   BITSET_WORD *S;

   /* Widths of vectors */
   uint32_t *size;

   /* Mapping of rematerializable values to their definitions, or NULL for nodes
    * that are not materializable.
    */
   bi_instr **remat;

   /* Maximum register pressure allowed */
   unsigned k;

   /* Number of variables allocated */
   unsigned n_alloc;

   /* Information on blocks indexed in source order */
   struct spill_block *blocks;

   /* first FAU index for spilled registers */
   unsigned spill_base;

   /* Max index reserved for spilled indices */
   uint32_t spill_max;

   /* count of spilled bytes */
   uint32_t spill_bytes;

   /* mapping of registers to spill locations，下标是 slot_rep 给出的代表 */
   uint32_t *spill_map;

   /* 合用线程栈同一段的值分成组：slot_rep[v] 是 v 所在组的代表，slot_next[v]
    * 把同组的值串成一条链（以 ~0 结束，链头是代表）。见 coalesce_phi_slots */
   uint32_t *slot_rep;
   uint32_t *slot_next;

   /* 每个值的定义指令在它所在块里的序号 */
   uint32_t *def_pos;
   /* used to mark if a location has been stored to already. */
   BITSET_WORD *spill_map_store;

   /* Instruction that defines an SSA value. */
   bi_instr **ssa_defs;

   /* Block that defines an SSA value. */
   bi_block **ssa_def_blocks;

   /* architecture */
   unsigned arch;

   /* 着色器里的各个循环 */
   const struct spill_loops *loops;

   /* 试做：只走一遍选值的过程，不改程序，用来求 entry_veto */
   bool dry_run;

   /* 试做用的时钟：每处理一个循环头、每读一个值加一 */
   uint32_t *clock;

   /* last_read[v] 是值 v 最近一次被读时的时钟，没有读过为 0 */
   uint32_t *last_read;

   /* entry_clock[i] 是这一遍处理第 i 个循环的头时的时钟；entry_taken[i] 是
    * 这一遍它的入口集合收的值 */
   uint32_t *entry_clock;
   BITSET_WORD **entry_taken;

   /* entry_veto[i] 是第 i 个循环的头的入口集合不收的值；entry_lost[i] 是这
    * 一遍试做里进了第 i 个循环、没等到读就离开寄存器的值，一遍做完后由
    * confirm_entry_vetoes 筛进 entry_veto */
   BITSET_WORD **entry_veto;
   BITSET_WORD **entry_lost;
};

static inline struct spill_block *
spill_block(const struct spill_ctx *ctx, bi_block *block)
{
   return &ctx->blocks[block->index];
}

/* Calculate the register demand of a node. This should be rounded up to
 * a power-of-two to match the equivalent calculations in RA.
 */
static inline unsigned
node_size(struct spill_ctx *ctx, unsigned node)
{
   return ctx->size[node];
}

/*
 * Map a control flow edge to a block. Assumes no critical edges.
 */
static bi_block *
bi_edge_to_block(bi_block *pred, bi_block *succ)
{
   /* End of predecessor is unique if there's a single successor */
   if (bi_num_successors(pred) == 1)
      return pred;

   /* The predecessor has multiple successors, meaning this is not the only
    * edge leaving the predecessor. Therefore, it is the only edge entering
    * the successor (otherwise the edge would be critical), so the start of
    * the successor is unique.
    */
   assert(bi_num_predecessors(succ) == 1 && "critical edge detected");
   return succ;
}

/*
 * Get a cursor to insert along a control flow edge: either at the start of the
 * successor or the end of the predecessor. This relies on the control flow
 * graph having no critical edges.
 */
static bi_cursor
bi_along_edge(bi_block *pred, bi_block *succ)
{
   bi_block *to = bi_edge_to_block(pred, succ);

   if (to == pred)
      return bi_after_block_logical(pred);
   else
      return bi_before_block(succ);
}

static bool bi_idx_is_memory(bi_index idx) {
//   return (idx.type == BI_INDEX_FAU);
   return idx.memory;
}

/* 一个值在线程栈里占几个 32 位字：它占几个寄存器就占几个字。预溢出自己造的
 * 临时值（给 phi 备的源）没有登记宽度，都是一个寄存器 */
static unsigned
spill_words(const struct spill_ctx *ctx, unsigned node)
{
   return MAX2(ctx->size[node], 1);
}

static bi_index
bi_index_as_mem(bi_index idx, struct spill_ctx *ctx)
{
   assert(idx.type == BI_INDEX_NORMAL);
   idx.type = BI_INDEX_FAU;

   assert(idx.value < ctx->spill_max);

   /* 同一组的值合用一段，段记在代表名下；同组的值一样宽 */
   const unsigned val = ctx->slot_rep[idx.value];

   assert(spill_words(ctx, val) == spill_words(ctx, idx.value));

   if (ctx->spill_map[val] == 0xFFFFFFFFU) {
      /* 每组值按宽度分一段，存与取都按整个值做。段按 4、8 或 16 字节
       * 对齐：Valhall 的线程栈访存不能跨 16 字节的边界，与 bi_spill_register
       * 对齐相同。一次访存至多 128 位。
       */
      const unsigned words = spill_words(ctx, val);
      const unsigned align = words == 1 ? 4 : words == 2 ? 8 : 16;

      assert(words <= 4 && "value too wide to spill in one access");

      uint32_t remap = ALIGN_POT(ctx->spill_bytes, align);
      ctx->spill_bytes = remap + 4 * words;
      ctx->spill_map[val] = remap;
   }
   idx.value = ctx->spill_map[val];
   idx.memory = true;
   return idx;
}

static bi_index
reconstruct_index(struct spill_ctx *ctx, unsigned node)
{
   bi_index r = bi_get_index(node);
   /* do we need to reconstruct the swizzle here? */
   return r;
}

static bool
only_const_sources(bi_instr *I)
{
   bool res = true;
   for (uint32_t s = 0; s < I->nr_srcs && res; ++s) {
      bi_index src = I->src[s];
      enum bi_index_type t = src.type;
      res &= t == BI_INDEX_CONSTANT || t == BI_INDEX_FAU;
   }
   return res;
}

static bool
can_remat(bi_instr *I)
{
   switch (I->op) {
   case BI_OPCODE_IADD_IMM_I32:
   case BI_OPCODE_IADD_IMM_V2I16:
      return only_const_sources(I);
   case BI_OPCODE_LD_PKA_I8:
   case BI_OPCODE_LD_PKA_I16:
   case BI_OPCODE_LD_PKA_I24:
   case BI_OPCODE_LD_PKA_I32:
      /* TODO: Allow loads that write >1 reg. */
      return only_const_sources(I);
   case BI_OPCODE_MOV_I32:
      assert(!I->src[0].memory);
      assert(!I->dest[0].memory);
      assert(I->dest[0].type == BI_INDEX_NORMAL);
      enum bi_index_type t = I->src[0].type;
      return t == BI_INDEX_CONSTANT || t == BI_INDEX_FAU;
   default:
      return false;
   }
}

static bi_instr *
remat_to(bi_builder *b, bi_index dst, struct spill_ctx *ctx, unsigned node)
{
   assert(dst.type == BI_INDEX_NORMAL);
   assert(node < ctx->spill_max);
   bi_instr *I = ctx->remat[node];
   assert(can_remat(I));

   switch (I->op) {
   case BI_OPCODE_IADD_IMM_I32:
      return bi_iadd_imm_i32_to(b, dst, I->src[0], I->index);
   case BI_OPCODE_IADD_IMM_V2I16:
      return bi_iadd_imm_v2i16_to(b, dst, I->src[0], I->index);
   case BI_OPCODE_LD_PKA_I8:
      return bi_ld_pka_i8_to(b, dst, I->src[0], I->src[1]);
   case BI_OPCODE_LD_PKA_I16:
      return bi_ld_pka_i16_to(b, dst, I->src[0], I->src[1]);
   case BI_OPCODE_LD_PKA_I24:
      return bi_ld_pka_i24_to(b, dst, I->src[0], I->src[1]);
   case BI_OPCODE_LD_PKA_I32:
      return bi_ld_pka_i32_to(b, dst, I->src[0], I->src[1]);
   case BI_OPCODE_MOV_I32:
      assert(I->src[0].type == BI_INDEX_CONSTANT ||
             I->src[0].type == BI_INDEX_FAU);
      return bi_mov_i32_to(b, dst, I->src[0]);
   default:
      UNREACHABLE("invalid remat");
   }
}

/* This tries to return a cursor in the block in which 'node' is defined.
 * Returns the fallback position if the block that defines 'node' equals
 * 'current_block'.
 *
 * 'current_block' if called from:
 * - min_algorithm: ctx->block
 * - insert_coupling_code: current_block should be the block in which the spill
 *   is needed (i.e. not ctx->block, if ctx->block == succ, but the spill is
 *   required from pred). The reason for this is, if a value defined in succ
 *   needs to be spilled first along the backedge back to succ from pred, the
 *   spilled version can be undefined at the place of a later use.
 */
static bi_cursor
choose_spill_position(struct spill_ctx *ctx, unsigned node, bi_cursor fallback,
                      bi_block *current_block)
{
   bi_instr *producer = ctx->ssa_defs[node];
   bi_block *block = ctx->ssa_def_blocks[node];

   assert(producer);
   assert(block);

   if (current_block == block)
      return fallback;

   /* Don't insert spills in the middle of the PHI block. This breaks the
    * assumption that phis are together at the start of each block. */
   if (producer->op == BI_OPCODE_PHI) {
      return bi_after_block_logical(block);
   } else {
      return bi_after_instr(producer);
   }
}

static void
insert_spill(bi_builder *b, struct spill_ctx *ctx, unsigned node)
{
   assert(node < ctx->spill_max);

   if (ctx->dry_run)
      return;

   if (!ctx->remat[node] && !BITSET_TEST(ctx->spill_map_store, node)) {
      bi_index idx = reconstruct_index(ctx, node);
      bi_index mem = bi_index_as_mem(idx, ctx);
      /* 占几个寄存器就存几个字：只存第一个字的话，其余的寄存器其实一直
       * 占着，溢出没有腾出记在账上的那么多寄存器 */
      unsigned bits = 32 * spill_words(ctx, node);

      bi_store_tl(b, bits, idx, mem.value, BI_TL_SPILL_SSA);

      b->shader->spills++;
      /* We only need the extra registers reserved if we actually spilled
       * instead of just remat.
       */
      b->shader->has_spill_pcopy_reserved = true;

      BITSET_SET(ctx->spill_map_store, node);
   }
}

static void
insert_reload(struct spill_ctx *ctx, bi_block *block, bi_cursor cursor,
              unsigned node)
{
   if (ctx->dry_run)
      return;

   bi_builder b = bi_init_builder(ctx->shader, cursor);
   bi_index idx = reconstruct_index(ctx, node);

   /* 取回定义成值原来的名字，一个值因此有几处定义。要不要给各次取回起新
    * 名字由调用方定（bi_repair_ssa），见 bi_register_allocate */
   assert(node < ctx->spill_max);
   if (ctx->remat[node]) {
      remat_to(&b, idx, ctx, node);
      b.shader->spill_stats.remats++;
   } else {
      bi_index mem = bi_index_as_mem(idx, ctx);
      unsigned bits = 32 * spill_words(ctx, node);
      bi_load_tl(&b, bits, idx, mem.value, BI_TL_SPILL_SSA);
      b.shader->fills++;
   }
}

/* 值 v 被读了一次（指令的源，或目的在寄存器里的 phi 的源） */
static void
note_read(struct spill_ctx *ctx, unsigned v)
{
   ctx->last_read[v] = ++*ctx->clock;
}

/*
 * 值 v 在当前块里离开了寄存器：被 limit 挤出去，没有进这个块的入口集合，或
 * 只作为目的在线程栈里的 phi 的源。对每个含当前块、入口集合收了 v 的循环，
 * v 从进这个循环到现在没有被读过时，它在循环头占的寄存器白占了：各条进入
 * 边（含回边）都要把它放进寄存器，下一遍这个循环头不再收它。
 */
static void
note_lost(struct spill_ctx *ctx, unsigned v)
{
   if (!ctx->dry_run)
      return;

   for (unsigned i = 0; i < ctx->loops->count; ++i) {
      if (!BITSET_TEST(ctx->loops->blocks[i], ctx->block->index) ||
          !BITSET_TEST(ctx->entry_taken[i], v) ||
          ctx->last_read[v] > ctx->entry_clock[i])
         continue;

      BITSET_SET(ctx->entry_lost[i], v);
   }
}

/* Insert into the register file */
static void
insert_W(struct spill_ctx *ctx, unsigned v)
{
   assert(v < ctx->n_alloc);
   assert(!BITSET_TEST(ctx->W, v));

   BITSET_SET(ctx->W, v);
   ctx->nW += node_size(ctx, v);
}

/* Remove from the register file */
static void
remove_W(struct spill_ctx *ctx, unsigned v)
{
   assert(v < ctx->n_alloc);
   assert(BITSET_TEST(ctx->W, v));

   BITSET_CLEAR(ctx->W, v);
   ctx->nW -= node_size(ctx, v);
}

static void
remove_W_if_present(struct spill_ctx *ctx, unsigned v)
{
   assert(v < ctx->n_alloc);

   if (BITSET_TEST(ctx->W, v))
      remove_W(ctx, v);
}

#define bi_worklist_init(ctx, w)        u_worklist_init(w, ctx->num_blocks, ctx)
#define bi_worklist_push_head(w, block) u_worklist_push_head(w, block, index)
#define bi_worklist_push_tail(w, block) u_worklist_push_tail(w, block, index)
#define bi_worklist_peek_head(w)        u_worklist_peek_head(w, bi_block, index)
#define bi_worklist_pop_head(w)         u_worklist_pop_head(w, bi_block, index)
#define bi_worklist_peek_tail(w)        u_worklist_peek_tail(w, bi_block, index)
#define bi_worklist_pop_tail(w)         u_worklist_pop_tail(w, bi_block, index)

struct candidate {
   unsigned node;
   dist_t dist;
};

static int
cmp_dist(const void *left_, const void *right_, void *ctx_)
{
   struct spill_ctx *ctx = ctx_;
   const struct candidate *left = left_;
   const struct candidate *right = right_;
   unsigned ldist = left->dist;
   unsigned rdist = right->dist;
   /* We assume that rematerializing - even before every instruction - is
    * cheaper than spilling. As long as one of the nodes is rematerializable
    * (with distance > 0), we choose it over spilling. Within a class of nodes
    * (rematerializable or not), compare by next-use-distance.
    */
   assert(left->node < ctx->n_alloc);
   assert(right->node < ctx->n_alloc);
   bool remat_left = ctx->remat[left->node] != NULL && ldist > 0;
   bool remat_right = ctx->remat[right->node] != NULL && rdist > 0;

   if (remat_left != remat_right)
      return remat_left ? 1 : -1;
   else
      return (ldist > rdist) - (ldist < rdist);
}

/*
 * Insert coupling code on block boundaries. This must ensure:
 *
 *    - anything live-in we expect to have spilled is spilled
 *    - anything live-in we expect to have filled is filled
 *    - phi sources are spilled if the destination is spilled
 *    - phi sources are filled if the destination is not spilled
 *
 * The latter two requirements ensure correct pressure calculations for phis.
 */
static ATTRIBUTE_NOINLINE void
insert_coupling_code(struct spill_ctx *ctx, bi_block *pred, bi_block *succ)
{
   struct spill_block *sp = spill_block(ctx, pred);
   struct spill_block *ss = spill_block(ctx, succ);

   bi_foreach_phi_in_block(succ, I) {
      if (!bi_idx_is_memory(I->dest[0]))
         continue;

      bi_builder b =
         bi_init_builder(ctx->shader, bi_before_function(ctx->shader));

      unsigned s = bi_predecessor_index(succ, pred);

      /* 常量与 FAU 的源保持原样，bi_out_of_ssa 在边上把它直接存进目的。边上
       * 拷贝本来就要一个临时寄存器，先在函数开头存进线程栈、到边上再取
       * 出来只是多一次取。
       */
      if (!bi_idx_is_memory(I->src[s]) &&
          (I->src[s].type == BI_INDEX_CONSTANT ||
           I->src[s].type == BI_INDEX_FAU))
         continue;

      /* Copy the remaining non-SSA phi sources (preloaded registers) to
       * memory variables at the start of the program, where pressure is zero
       * and hence the copy is legal. 到边上时寄存器里可能已经是别的内容。
       */
      if (I->src[s].type != BI_INDEX_NORMAL) {
         assert(I->src[s].type == BI_INDEX_REGISTER);

         bi_index gpr = bi_temp(ctx->shader);
         unsigned bits = 32;

         assert(gpr.type == BI_INDEX_NORMAL);
         bi_mov_i32_to(&b, gpr, I->src[s]);
         bi_index mem = bi_index_as_mem(gpr, ctx);
         bi_store_tl(&b, bits, gpr, mem.value, BI_TL_SPILL_PHI);
         I->src[s] = mem;
         continue;
      }

      /* phi 与它的源都只占一个寄存器，见 bi_spill_ssa 里 sizes 的求法 */
      assert(spill_words(ctx, I->src[s].value) == 1 &&
             "phi source wider than one register");

      bool spilled = false;
      for (unsigned i = 0; i < sp->nS_exit; ++i) {
         if (sp->S_exit[i] == I->src[s].value) {
            spilled = true;
            break;
         }
      }

      if (!spilled) {
         bi_cursor c = choose_spill_position(
            ctx, I->src[s].value, bi_after_block_logical(pred), pred);
         bi_builder b = bi_init_builder(ctx->shader, c);

         insert_spill(&b, ctx, I->src[s].value);
      }

      if (ctx->remat[I->src[s].value]) {
         unsigned node = I->src[s].value;
         bi_index idx = reconstruct_index(ctx, node);
         bi_index tmp = bi_temp(ctx->shader);
         unsigned bits = 32;

         remat_to(&b, tmp, ctx, node);
         bi_store_tl(&b, bits, tmp, bi_index_as_mem(idx, ctx).value,
                     BI_TL_SPILL_PHI);
      }

      /* Use the spilled version */
      I->src[s] = bi_index_as_mem(I->src[s], ctx);
   }

   /* Anything assumed to be spilled at the start of succ must be spilled along
    * all edges.
    */
   for (unsigned i = 0; i < ss->nS_entry; ++i) {
      unsigned v = ss->S_entry[i];

      bool spilled = false;
      for (unsigned j = 0; j < sp->nS_exit; ++j) {
         if (sp->S_exit[j] == v) {
            spilled = true;
            break;
         }
      }

      /* We handle spilling phi destinations separately：succ 自己的 phi 的
       * 目的由边上的拷贝写（目的在线程栈里时），或在 succ 里才被存 */
      if (ctx->ssa_def_blocks[v] == succ &&
          ctx->ssa_defs[v]->op == BI_OPCODE_PHI)
         spilled = true;

      if (spilled)
         continue;

      bi_cursor c = choose_spill_position(ctx, v, bi_along_edge(pred, succ),
                                          bi_edge_to_block(pred, succ));
      bi_builder b = bi_init_builder(ctx->shader, c);
      insert_spill(&b, ctx, v);
   }

   /* Variables in W at the start of succ must be defined along the edge. */
   for (unsigned i = 0; i < ss->nW_entry; ++i) {
      unsigned node = ss->W_entry[i];
      bool defined = false;

      /* Variables live at the end of the predecessor are live along the edge */
      for (unsigned j = 0; j < sp->nW_exit; ++j) {
         if (sp->W_exit[j] == node) {
            defined = true;
            break;
         }
      }

      /* Phis are defined along the edge */
      bi_foreach_phi_in_block(succ, phi) {
         if (phi->dest[0].value == node) {
            defined = true;
            break;
         }
      }

      if (defined)
         continue;

      /* Otherwise, inserting a reload defines the variable along the edge */
      bi_block *reload_block = bi_edge_to_block(pred, succ);
      insert_reload(ctx, reload_block, bi_along_edge(pred, succ), node);
   }

   bi_foreach_phi_in_block(succ, I) {
      if (bi_idx_is_memory(I->dest[0]))
         continue;

      unsigned s = bi_predecessor_index(succ, pred);

      /* Treat immediate/uniform phi sources as registers for pressure
       * accounting and phi lowering purposes. Parallel copy lowering can handle
       * a copy from a immediate/uniform to a register, but not from an
       * immediate/uniform directly to memory.
       */
      if (I->src[s].type != BI_INDEX_NORMAL && !I->src[s].memory) {
         assert(I->src[s].type == BI_INDEX_CONSTANT ||
                I->src[s].type == BI_INDEX_REGISTER ||
                I->src[s].type == BI_INDEX_FAU
            );

         continue;
      }

      bool live = false;
      for (unsigned i = 0; i < sp->nW_exit; ++i) {
         if (sp->W_exit[i] == I->src[s].value) {
            live = true;
            break;
         }
      }

      /* Fill the phi source in the predecessor */
      if (!live) {
         bi_block *reload_block = bi_edge_to_block(pred, succ);
         insert_reload(ctx, reload_block, bi_along_edge(pred, succ),
                       I->src[s].value);
      }

      /* Leave as-is for the GPR version */
      assert(!bi_idx_is_memory(I->src[s]));
   }
}

/*
 * Produce an array of next-use IPs relative to the start of the block. This is
 * an array of dist_t scalars, representing the next-use IP of each SSA dest
 * (right-to-left) and SSA source (left-to-right) of each instruction in the
 * block (bottom-to-top). Its size equals the # of SSA sources in the block.
 */
static ATTRIBUTE_NOINLINE void
calculate_local_next_use(struct spill_ctx *ctx, struct util_dynarray *out)
{
   struct spill_block *sb = spill_block(ctx, ctx->block);
   unsigned ip = sb->cycles;

   *out = UTIL_DYNARRAY_INIT;

   struct next_uses nu;
   init_next_uses(&nu, NULL);

   foreach_next_use(&sb->next_use_out, i, dist) {
      set_next_use(&nu, i, dist_sum(ip, dist));
   }

   bi_foreach_instr_in_block_rev(ctx->block, I) {
      ip -= instr_cycles(I);

      if (I->op != BI_OPCODE_PHI) {
         bi_foreach_ssa_dest_rev(I, d) {
            unsigned v = I->dest[d].value;
            dist_t next_dist = search_next_uses(&nu, v);
            util_dynarray_append(out, next_dist);
         }

         bi_foreach_ssa_src(I, s) {
            unsigned v = I->src[s].value;
            dist_t next_dist = search_next_uses(&nu, v);
            util_dynarray_append(out, next_dist);
            assert((next_dist == DIST_INFINITY) == I->src[s].kill_ssa);
            set_next_use(&nu, v, ip);
         }
      }
   }

   assert(ip == 0 && "cycle counting is consistent");
   destroy_next_uses(&nu);
}

/*
 * 当前块是循环头，loop_block 是这个循环的块。值 node 沿每条从循环外进入的
 * 边到达时是否已经在寄存器里：在前驱的 W_exit 里；node 是本块的 phi 时看它
 * 在这条边上的源，源是常量、FAU 时算在（边上现做）。从循环外进入的前驱都排
 * 在循环头之前，已经处理过。
 */
static bool
in_register_on_loop_entry(struct spill_ctx *ctx, const BITSET_WORD *loop_block,
                          unsigned node)
{
   bi_instr *def = ctx->ssa_defs[node];
   const bool is_phi = def && def->op == BI_OPCODE_PHI &&
                       ctx->ssa_def_blocks[node] == ctx->block;

   bi_foreach_predecessor(ctx->block, pred) {
      if (BITSET_TEST(loop_block, (*pred)->index))
         continue;

      unsigned v = node;

      if (is_phi) {
         const bi_index src =
            def->src[bi_predecessor_index(ctx->block, *pred)];

         if (src.type != BI_INDEX_NORMAL)
            continue;

         v = src.value;
      }

      const struct spill_block *sp = spill_block(ctx, *pred);
      bool found = false;

      for (unsigned i = 0; i < sp->nW_exit && !found; ++i)
         found = sp->W_exit[i] == v;

      if (!found)
         return false;
   }

   return true;
}

/*
 * Let I_B be the set of live-in variables plus the set of variables defined
 * by phis. Then W_entry will contain variables
 * - I_B & <variables used in the loop>
 * - I_B & <variables live-through the loop> (if there is space left)
 */
static ATTRIBUTE_NOINLINE void
compute_w_entry_loop_header(struct spill_ctx *ctx)
{
   bi_block *block = ctx->block;
   struct spill_block *sb = spill_block(ctx, block);

   const uint32_t flags_len = ctx->n_alloc;
   bool *flag_mem = calloc(2 * flags_len, sizeof(bool));
   bool *alive = flag_mem;
   bool *used_in_loop = flag_mem + flags_len;

   /* alive := live-in + defined by phis */
   uint32_t i = 0;
   BITSET_FOREACH_SET(i, ctx->block->ssa_live_in, ctx->n_alloc) {
      alive[i] = true;
   }
   bi_foreach_phi_in_block(ctx->block, phi)
   {
      alive[phi->dest[0].value] = true;
   }

   /* Start with candidates := { v : v ∈ alive and used_in_loop(v) }. */
   struct candidate *candidates =
      calloc(ctx->n_alloc, sizeof(struct candidate));
   uint32_t n_ca = 0;

   uint32_t max_loop_pressure = 0;
   const unsigned loop = spill_loop_index(ctx->loops, ctx->block);
   const BITSET_WORD *loop_block = ctx->loops->blocks[loop];
   const BITSET_WORD *veto = ctx->entry_veto[loop];

   ctx->entry_clock[loop] = ++*ctx->clock;

   bi_foreach_block(ctx->shader, block) {
      if (BITSET_TEST(loop_block, block->index)) {
         bi_foreach_instr_in_block(block, I) {
            max_loop_pressure = MAX2(max_loop_pressure, block->ssa_max_live);

            bi_foreach_src(I, s) {
               const uint32_t v = I->src[s].value;
               const bool is_reg = I->src[s].type == BI_INDEX_NORMAL;

               /* Only add live register values, and only add them once. */
               if (!is_reg || !alive[v] || used_in_loop[v])
                  continue;

               const dist_t d = search_next_uses(&sb->next_use_in, v);
               candidates[n_ca++] = (struct candidate){.node = v, .dist = d};
               used_in_loop[v] = true;
            }
         }
      }
   }

   /* Sort by next-use distance. */
   util_qsort_r(candidates, n_ca, sizeof(struct candidate), cmp_dist, ctx);

   const uint32_t n_ca_loop = n_ca;

   /* Find live-through values in case we want to add any. */
   if (n_ca < ctx->k) {
      for (i = 0; i < ctx->n_alloc; ++i) {
         const bool live_through = alive[i] && !used_in_loop[i];
         if (live_through) {
            const dist_t d = search_next_uses(&sb->next_use_in, i);
            candidates[n_ca++] = (struct candidate){.node = i, .dist = d};
         }
      }
   }
   const uint32_t n_lt = n_ca - n_ca_loop;

   /* Sort live-through variables by next-use distance. */
   util_qsort_r(candidates + n_ca_loop, n_lt, sizeof(struct candidate),
                cmp_dist, ctx);

   assert(max_loop_pressure >= n_lt);
   /* If the pressure caused by vars inside the loop t is < k, we have space
    * for more variables to put in W_entry. */
   const uint32_t t = max_loop_pressure - n_lt;
   if (t < ctx->k)
      n_ca = CLAMP(n_ca_loop + (ctx->k - t), 0, n_ca);
   else
      n_ca = n_ca_loop;

   /* Take as much as we can. 试做里进了循环、没等到读就离开寄存器的值不收 */
   for (unsigned i = 0; i < n_ca; ++i) {
      unsigned node = candidates[i].node;
      unsigned comps = node_size(ctx, node);

      if (BITSET_TEST(veto, node))
         continue;

      /* 只是路过循环的值，进循环时不在寄存器里的不收：收了要在进入的边上
       * 取回，而循环里并不读它 */
      if (i >= n_ca_loop && !in_register_on_loop_entry(ctx, loop_block, node))
         continue;

      if ((ctx->nW + comps) <= ctx->k) {
         insert_W(ctx, node);
         sb->W_entry[sb->nW_entry++] = node;
         BITSET_SET(ctx->entry_taken[loop], node);
      }
   }

   assert(ctx->nW <= ctx->k && "invariant");

   /* 统计：循环里用到、却没能留在寄存器里的值。它们进了循环还要取回或重算 */
   for (unsigned i = 0; i < n_ca_loop && !ctx->dry_run; ++i) {
      if (!BITSET_TEST(ctx->W, candidates[i].node))
         ctx->shader->spill_stats.loop_entry_spilled++;
   }

   free(candidates);
   free(flag_mem);
}

/*
 * The W_entry will contain variables that are W_exit in
 * - all predecessors
 * - some predecessors, sorted by next-use distance
 */
static ATTRIBUTE_NOINLINE void
compute_w_entry_usual(struct spill_ctx *ctx)
{
   bi_block *block = ctx->block;
   struct spill_block *sb = spill_block(ctx, block);

   unsigned *freq = calloc(ctx->n_alloc, sizeof(unsigned));

   /* Record what's written at the end of each predecessor */
   bi_foreach_predecessor(ctx->block, P) {
      struct spill_block *sp = spill_block(ctx, *P);

      for (unsigned i = 0; i < sp->nW_exit; ++i) {
         unsigned v = sp->W_exit[i];
         freq[v]++;
      }
   }

   struct candidate *candidates = calloc(ctx->n_alloc, sizeof(struct candidate));
   unsigned j = 0;

   /* Variables that are in all predecessors are assumed in W_entry. Phis and
    * variables in some predecessors are scored by next-use.
    */
   foreach_next_use(&sb->next_use_in, i, dist) {
      if (freq[i] == bi_num_predecessors(ctx->block)) {
         insert_W(ctx, i);
      } else if (freq[i]) {
         candidates[j++] = (struct candidate){.node = i, .dist = dist};
      }
   }

   bi_foreach_phi_in_block(ctx->block, I) {
      bool all_found = true;

      bi_foreach_predecessor(ctx->block, pred) {
         struct spill_block *sp = spill_block(ctx, *pred);
         bool found = false;

         bi_index src = I->src[bi_predecessor_index(ctx->block, *pred)];
         if (src.type != BI_INDEX_NORMAL)
            continue;

         unsigned v = src.value;
         for (unsigned i = 0; i < sp->nW_exit; ++i) {
            if (sp->W_exit[i] == v) {
               found = true;
               break;
            }
         }

         all_found &= found;
      }

      /* Heuristic: if any phi source is spilled, spill the whole phi. This is
       * suboptimal, but it massively reduces pointless fill/spill chains with
       * massive phi webs.
       */
      if (!all_found)
         continue;

      candidates[j++] = (struct candidate){
         .node = I->dest[0].value,
         .dist = search_next_uses(&sb->next_use_in, I->dest[0].value),
      };
   }

   /* Sort by next-use distance */
   util_qsort_r(candidates, j, sizeof(struct candidate), cmp_dist, ctx);

   /* Take as much as we can */
   for (unsigned i = 0; i < j; ++i) {
      unsigned node = candidates[i].node;
      unsigned comps = node_size(ctx, node);

      if ((ctx->nW + comps) <= ctx->k) {
         insert_W(ctx, node);
         sb->W_entry[sb->nW_entry++] = node;
      }
   }

   assert(ctx->nW <= ctx->k && "invariant");

   free(freq);
   free(candidates);
}

/*
 * Compute W_entry for a block. Section 4.2 in the paper.
 */
static ATTRIBUTE_NOINLINE void
compute_w_entry(struct spill_ctx *ctx)
{
   bi_block *block = ctx->block;

   /* Nothing to do for start blocks */
   if (bi_num_predecessors(block) == 0)
      return;

   /* Loop headers have a different heuristic */
   if (block->loop_header) {
      compute_w_entry_loop_header(ctx);
   } else {
      compute_w_entry_usual(ctx);
   }
}

/*
 * 当前块的 phi 的源：phi 的目的在寄存器里时，源在边上要在寄存器里，算读到；
 * 目的在线程栈里时源不必在寄存器里，算离开了寄存器。要在 compute_w_entry
 * 之后调用（那时才知道哪些 phi 的目的在寄存器里）。
 */
static void
note_phi_sources(struct spill_ctx *ctx)
{
   bi_foreach_phi_in_block(ctx->block, phi) {
      const bool in_reg = BITSET_TEST(ctx->W, phi->dest[0].value);

      bi_foreach_ssa_src(phi, s) {
         if (in_reg)
            note_read(ctx, phi->src[s].value);
         else
            note_lost(ctx, phi->src[s].value);
      }
   }
}

/*
 * We initialize S with the union of S at the exit of (forward edge)
 * predecessors and the complement of W, intersected with the live-in set. The
 * former propagates S forward. The latter ensures we spill along the edge when
 * a live value is not selected for the entry W.
 */
static ATTRIBUTE_NOINLINE void
compute_s_entry(struct spill_ctx *ctx)
{
   unsigned v;

   bi_foreach_predecessor(ctx->block, pred) {
      struct spill_block *sp = spill_block(ctx, *pred);

      for (unsigned i = 0; i < sp->nS_exit; ++i) {
         v = sp->S_exit[i];

         if (BITSET_TEST(ctx->block->ssa_live_in, v))
            BITSET_SET(ctx->S, v);
      }
   }

   BITSET_FOREACH_SET(v, ctx->block->ssa_live_in, ctx->n_alloc) {
      if (!BITSET_TEST(ctx->W, v)) {
         BITSET_SET(ctx->S, v);
         note_lost(ctx, v);
      }
   }

   /* Copy ctx->S to S_entry for later look-ups with coupling code */
   struct spill_block *sb = spill_block(ctx, ctx->block);
   unsigned nS = __bitset_count(ctx->S, BITSET_WORDS(ctx->n_alloc));
   sb->S_entry = ralloc_array(ctx->memctx, unsigned, nS);

   int i;
   BITSET_FOREACH_SET(i, ctx->S, ctx->n_alloc)
      sb->S_entry[sb->nS_entry++] = i;

   assert(sb->nS_entry == nS);
}

static ATTRIBUTE_NOINLINE void
global_next_use_distances(bi_context *ctx, void *memctx,
                          struct spill_block *blocks)
{
   u_worklist worklist;
   u_worklist_init(&worklist, ctx->num_blocks, NULL);

   bi_foreach_block(ctx, block) {
      struct spill_block *sb = &blocks[block->index];

      init_next_uses(&sb->next_use_in, memctx);
      init_next_uses(&sb->next_use_out, memctx);

      bi_foreach_instr_in_block(block, I) {
         sb->cycles += instr_cycles(I);
      }

      bi_worklist_push_head(&worklist, block);
   }

   /* Definitions that have been seen */
   BITSET_WORD *defined =
      malloc(BITSET_WORDS(ctx->ssa_alloc) * sizeof(BITSET_WORD));

   struct next_uses dists;
   init_next_uses(&dists, NULL);

   /* Iterate the work list in reverse order since liveness is backwards */
   while (!u_worklist_is_empty(&worklist)) {
      bi_block *blk = bi_worklist_pop_head(&worklist);
      struct spill_block *sb = &blocks[blk->index];

      /* Definitions that have been seen */
      memset(defined, 0, BITSET_WORDS(ctx->ssa_alloc) * sizeof(BITSET_WORD));

      /* Initialize all distances to infinity */
      clear_next_uses(&dists);

      uint32_t cycle = 0;

      /* Calculate dists. Phis are handled separately. */
      bi_foreach_instr_in_block(blk, I) {
         if (I->op == BI_OPCODE_PHI) {
            cycle++;
            continue;
         }

         /* Record first use before def. Phi sources are handled
          * above, because they logically happen in the
          * predecessor.
          */
         bi_foreach_ssa_src(I, s) {
            if (BITSET_TEST(defined, I->src[s].value))
               continue;
            if (search_next_uses(&dists, I->src[s].value) < DIST_INFINITY)
               continue;

            assert(I->src[s].value < ctx->ssa_alloc);
            set_next_use(&dists, I->src[s].value, cycle);
         }

         /* Record defs */
         bi_foreach_ssa_dest(I, d) {
            assert(I->dest[d].value < ctx->ssa_alloc);
            BITSET_SET(defined, I->dest[d].value);
         }

         cycle += instr_cycles(I);
      }

      /* Apply transfer function to get our entry state. */
      foreach_next_use(&sb->next_use_out, node, dist) {
         set_next_use(&sb->next_use_in, node, dist_sum(dist, sb->cycles));
      }

      foreach_next_use(&dists, node, dist) {
         set_next_use(&sb->next_use_in, node, dist);
      }

      int i;
      BITSET_FOREACH_SET(i, defined, ctx->ssa_alloc) {
         set_next_use(&sb->next_use_in, i, DIST_INFINITY);
      }

      /* Propagate the live in of the successor (blk) to the live out of
       * predecessors.
       *
       * Phi nodes are logically on the control flow edge and act in parallel.
       * To handle when propagating, we kill writes from phis and make live the
       * corresponding sources.
       */
      bi_foreach_predecessor(blk, pred) {
         struct spill_block *sp = &blocks[(*pred)->index];
         copy_next_uses(&dists, &sb->next_use_in);

         /* Kill write */
         bi_foreach_phi_in_block(blk, I) {
            assert(I->dest[0].type == BI_INDEX_NORMAL);
            set_next_use(&dists, I->dest[0].value, DIST_INFINITY);
         }

         /* Make live the corresponding source */
         bi_foreach_phi_in_block(blk, I) {
            bi_index operand = I->src[bi_predecessor_index(blk, *pred)];
            if (operand.type == BI_INDEX_NORMAL)
               set_next_use(&dists, operand.value, 0);
         }

         /* Join by taking minimum */
         if (minimum_next_uses(&sp->next_use_out, &dists))
            bi_worklist_push_tail(&worklist, *pred);
      }
   }

   free(defined);
   u_worklist_fini(&worklist);
   destroy_next_uses(&dists);
}

static ATTRIBUTE_NOINLINE void
validate_next_use_info(UNUSED bi_context *ctx,
                       UNUSED struct spill_block *blocks)
{
#ifndef NDEBUG
   int i;

   bi_foreach_block(ctx, blk) {
      struct spill_block *sb = &blocks[blk->index];

      /* Invariant: next-use distance is finite iff the node is live */
      BITSET_FOREACH_SET(i, blk->ssa_live_in, ctx->ssa_alloc)
         assert(search_next_uses(&sb->next_use_in, i) < DIST_INFINITY);

      BITSET_FOREACH_SET(i, blk->ssa_live_out, ctx->ssa_alloc)
         assert(search_next_uses(&sb->next_use_out, i) < DIST_INFINITY);

      foreach_next_use(&sb->next_use_in, i, _)
         assert(BITSET_TEST(blk->ssa_live_in, i));

      foreach_next_use(&sb->next_use_out, i, _)
         assert(BITSET_TEST(blk->ssa_live_out, i));
   }
#endif
}

/*
 * Limit the register file W to maximum size m by evicting registers.
 */
static ATTRIBUTE_NOINLINE void
limit(struct spill_ctx *ctx, bi_instr *I, unsigned m)
{
   /* Nothing to do if we're already below the limit */
   if (ctx->nW <= m)
      return;

   /* Gather candidates for eviction. Note that next_uses gives IPs whereas
    * cmp_dist expects relative distances. This requires us to subtract ctx->ip
    * to ensure that cmp_dist works properly. Even though logically it shouldn't
    * affect the sorted order, practically this matters for correctness with
    * rematerialization. See the dist=0 test in cmp_dist.
    */
   struct candidate *candidates = alloca(ctx->nW * sizeof(struct candidate));
   unsigned j = 0;

   int i;
   BITSET_FOREACH_SET(i, ctx->W, ctx->n_alloc) {
      assert(j < ctx->nW);

      dist_t next_use = ctx->next_uses[i];
      if (next_use < DIST_INFINITY && next_use >= ctx->ip)
         next_use -= ctx->ip;
      else
         next_use = DIST_INFINITY;
      candidates[j++] = (struct candidate){
         .node = i,
         .dist = next_use,
      };
   }

   /* Sort by next-use distance */
   util_qsort_r(candidates, j, sizeof(struct candidate), cmp_dist, ctx);

   /* Evict what doesn't fit */
   unsigned new_weight = 0;

   for (i = 0; i < j; ++i) {
      unsigned v = candidates[i].node;
      unsigned comps = node_size(ctx, v);

      if ((new_weight + comps) <= m) {
         new_weight += comps;
      } else {
         /* Insert a spill if we haven't spilled before and there is
          * another use
          */
         if (!BITSET_TEST(ctx->S, v) && candidates[i].dist < DIST_INFINITY) {
            bi_cursor c =
               choose_spill_position(ctx, v, bi_before_instr(I), ctx->block);
            bi_builder b = bi_init_builder(ctx->shader, c);
            insert_spill(&b, ctx, v);
            BITSET_SET(ctx->S, v);
         }

         remove_W(ctx, v);
         note_lost(ctx, v);

         /* We keep going in case we can pack in a scalar */
      }
   }
}


/*
 * validation code for next_ip info
 */
static void
validate_next_ip(struct spill_ctx *ctx, struct util_dynarray *local_next_ip)
{
#ifndef NDEBUG
   dist_t *next_ips = util_dynarray_element(local_next_ip, dist_t, 0);
   unsigned next_use_cursor =
      util_dynarray_num_elements(local_next_ip, dist_t);

   bi_foreach_instr_in_block(ctx->block, I) {
      if (I->op == BI_OPCODE_PHI)
         continue;
      bi_foreach_ssa_src_rev(I, s) {
         assert(next_use_cursor >= 1);

         unsigned next_ip = next_ips[--next_use_cursor];
         assert((next_ip == DIST_INFINITY) == I->src[s].kill_ssa);
      }
      bi_foreach_ssa_dest(I, d) {
         assert(next_use_cursor >= 1);
         unsigned next_ip = next_ips[--next_use_cursor];
         (void)next_ip;
      }
   }
   assert(next_use_cursor == 0 && "exactly sized");
#endif
}

/*
 * Insert spills/fills for a single basic block, following Belady's algorithm.
 * Corresponds to minAlgorithm from the paper.
 */
static ATTRIBUTE_NOINLINE void
min_algorithm(struct spill_ctx *ctx)
{
   struct spill_block *sblock = spill_block(ctx, ctx->block);
   struct util_dynarray local_next_ip;
   calculate_local_next_use(ctx, &local_next_ip);

   validate_next_ip(ctx, &local_next_ip);

   /* next_uses gives the distance from the start of the block, so prepopulate
    * with next_use_in.
    */
   foreach_next_use(&sblock->next_use_in, key, dist) {
      assert(key < ctx->n_alloc);
      ctx->next_uses[key] = dist;
   }

   dist_t *next_ips = util_dynarray_element(&local_next_ip, dist_t, 0);
   unsigned next_use_cursor =
      util_dynarray_num_elements(&local_next_ip, dist_t);

   /* Iterate each instruction in forward order */
   bi_foreach_instr_in_block(ctx->block, I) {
      assert(ctx->nW <= ctx->k && "invariant");

      /* Debug to check against our RA demand calculations */
      if (0) {
         printf("%u: ", ctx->nW);
         bi_print_instr(I, stdout);
      }

      /* Phis are special since they happen along the edge. When we initialized
       * W and S, we implicitly chose which phis are spilled. So, here we just
       * need to rewrite the phis to write into memory.
       *
       * Phi sources are handled later.
       */
      if (I->op == BI_OPCODE_PHI) {
         if (!BITSET_TEST(ctx->W, I->dest[0].value) && !ctx->dry_run)
            I->dest[0] = bi_index_as_mem(I->dest[0], ctx);

         ctx->ip += instr_cycles(I);
         continue;
      }

      /* Any source that is not in W needs to be reloaded. Gather the set R of
       * such values.
       */
      unsigned R[BI_MAX_SRCS];
      unsigned nR = 0;

      bi_foreach_ssa_src(I, s) {
         unsigned node = I->src[s].value;

         /* 读到了：它在循环头占的寄存器没有白占 */
         note_read(ctx, node);

         if (BITSET_TEST(ctx->W, node))
            continue;

         /* Mark this variable as needing a reload. */
         assert(node < ctx->n_alloc);
         assert(BITSET_TEST(ctx->S, node) && "must have been spilled");
         assert(nR < ARRAY_SIZE(R) && "maximum source count");
         R[nR++] = node;

         /* The inserted reload will add the value to the register file. */
         insert_W(ctx, node);
      }

      /* Limit W to make space for the sources we just added */
      limit(ctx, I, ctx->k);

      /* Update next-use distances for this instruction. Unlike the paper, we
       * prune dead values from W as we go. This doesn't affect correctness, but
       * it speeds up limit() on average.
       */
      bi_foreach_ssa_src_rev(I, s) {
         assert(next_use_cursor >= 1);

         unsigned next_ip = next_ips[--next_use_cursor];
         assert((next_ip == DIST_INFINITY) == I->src[s].kill_ssa);

         if (next_ip == DIST_INFINITY)
            remove_W_if_present(ctx, I->src[s].value);
         else
            ctx->next_uses[I->src[s].value] = next_ip;
      }

      bi_foreach_ssa_dest(I, d) {
         assert(next_use_cursor >= 1);
         unsigned next_ip = next_ips[--next_use_cursor];

         if (next_ip == DIST_INFINITY)
            remove_W_if_present(ctx, I->dest[d].value);
         else
            ctx->next_uses[I->dest[d].value] = next_ip;
      }

      /* Count how many registers we need for destinations. Because of
       * SSA form, destinations are unique.
       */
      unsigned dest_size = 0;
      bi_foreach_ssa_dest(I, d) {
         dest_size += node_size(ctx, I->dest[d].value);
      }

      /* Limit W to make space for the destinations. */
      limit(ctx, I, ctx->k - dest_size);

      /* Destinations are now in the register file */
      bi_foreach_ssa_dest(I, d) {
         insert_W(ctx, I->dest[d].value);
      }

      /* Add reloads for the sources in front of the instruction. We need to be
       * careful around exports, hoisting the reloads to before all exports.
       *
       * This is legal since all exports happen in parallel and all registers
       * are dead after the exports. The register file
       * must be big enough for everything exported, so it must be big enough
       * for all the reloaded values right before the parallel exports.
       */
      for (unsigned i = 0; i < nR; ++i) {
         insert_reload(ctx, ctx->block, bi_before_instr(I),
                       R[i]);
      }

      ctx->ip += instr_cycles(I);
   }

   assert(next_use_cursor == 0 && "exactly sized");

   int i;
   BITSET_FOREACH_SET(i, ctx->W, ctx->n_alloc)
      sblock->W_exit[sblock->nW_exit++] = i;

   unsigned nS = __bitset_count(ctx->S, BITSET_WORDS(ctx->n_alloc));
   sblock->S_exit = ralloc_array(ctx->memctx, unsigned, nS);

   BITSET_FOREACH_SET(i, ctx->S, ctx->n_alloc)
      sblock->S_exit[sblock->nS_exit++] = i;

   assert(nS == sblock->nS_exit);
   util_dynarray_fini(&local_next_ip);
}

static void
record_ssa_defs(bi_context *ctx, bi_instr **defs, bi_block **blocks)
{
   bi_foreach_block(ctx, b) {
      bi_foreach_instr_in_block(b, I) {
         if (I->nr_dests > 0 && bi_is_ssa(I->dest[0])) {
            for (uint32_t vi = 0; vi < I->nr_dests; ++vi) {
               const uint32_t v = I->dest[vi].value;

               if (defs[v] != NULL || blocks[v] != NULL) {
                  bi_print_instr(I, stderr);
                  fprintf(stderr, "before\n");
                  bi_print_instr(defs[v], stderr);
               }
               assert(defs[v] == NULL && "violating SSA");
               assert(blocks[v] == NULL && "violating SSA");
               defs[v] = I;
               blocks[v] = b;
            }
         }
      }
   }
}

/* y 在 phi 值 x 的定义处（x 所在块的各条进入的边上）是否还要用 */
static bool
value_used_at_phi_def(const struct spill_ctx *ctx, unsigned x, unsigned y)
{
   bi_block *block = ctx->ssa_def_blocks[x];

   /* y 在块的入口活着。ssa_live_in 含本块 phi 的目的，同块的另一个 phi 也
    * 落在这里 */
   if (BITSET_TEST(block->ssa_live_in, y))
      return true;

   /* y 是同块另一个 phi 的源：那条边上 y 还要被读（取回，或拷进另一个 phi 的
    * 目的），而同一条边上 x 的段也要被写 */
   bi_foreach_phi_in_block(block, phi) {
      if (phi == ctx->ssa_defs[x])
         continue;

      bi_foreach_ssa_src(phi, s) {
         if (phi->src[s].value == y)
            return true;
      }
   }

   return false;
}

/*
 * 两个值的活跃范围是否相交（保守：拿不准时答"相交"）。
 *
 * 严格的 SSA 形式下，两个值相交当且仅当定义在前（定义支配另一个的定义）的
 * 那个值在另一个的定义处还活着。phi 的定义处是它所在块的各条进入的边：另
 * 一个值在块入口活着、或在这些边上还要用（是同块别的 phi 的源），都算相交。
 * 同一条指令的几个目的、同一个块的两个 phi 算相交。
 */
static bool
spill_values_interfere(const struct spill_ctx *ctx, unsigned a, unsigned b)
{
   bi_instr *da = ctx->ssa_defs[a], *db = ctx->ssa_defs[b];

   if (!da || !db || da == db)
      return true;

   if (da->op == BI_OPCODE_PHI && value_used_at_phi_def(ctx, a, b))
      return true;

   if (db->op == BI_OPCODE_PHI && value_used_at_phi_def(ctx, b, a))
      return true;

   bi_block *ba = ctx->ssa_def_blocks[a], *bb = ctx->ssa_def_blocks[b];
   bool a_first;

   if (ba == bb) {
      /* 同块的两个 phi 已经在上面答了"相交"；phi 排在块的最前面 */
      a_first = ctx->def_pos[a] < ctx->def_pos[b];
   } else if (bi_block_dominates(ba, bb)) {
      a_first = true;
   } else if (bi_block_dominates(bb, ba)) {
      a_first = false;
   } else {
      /* 两处定义互不支配：一个值活着的地方都被它的定义支配，两者没有公共
       * 点 */
      return false;
   }

   if (!a_first) {
      SWAP(a, b);
      SWAP(da, db);
      SWAP(ba, bb);
   }

   /* a 定义在前。b 是 phi 时，a 在 b 的定义处是否活着已经由
    * value_used_at_phi_def 答过 */
   if (db->op == BI_OPCODE_PHI)
      return false;

   /* a 在 b 的定义之后是否还活着：活出这个块，或块里 b 的定义之后还有读 */
   if (BITSET_TEST(bb->ssa_live_out, a))
      return true;

   for (bi_instr *I = bi_next_op(db); &I->link != &bb->instructions;
        I = bi_next_op(I)) {
      bi_foreach_ssa_src(I, s) {
         if (I->src[s].value == a)
            return true;
      }
   }

   return false;
}

/* 一个 phi 的（目的，源）对，与这条边所在的循环深度 */
struct slot_candidate {
   uint32_t dest, src;
   uint32_t depth;
   uint32_t seq;
};

static int
cmp_slot_candidate(const void *left_, const void *right_)
{
   const struct slot_candidate *left = left_, *right = right_;

   if (left->depth != right->depth)
      return left->depth > right->depth ? -1 : 1;

   return (left->seq > right->seq) - (left->seq < right->seq);
}

/*
 * 让 phi 的目的与它的源合用线程栈里的同一段。
 *
 * 一个 phi 被放进线程栈时，每条进入的边上要把源的段拷进目的的段（一取一存，
 * bi_out_of_ssa 的 bi_lower_memory_phis）循环头上的 phi 在回边上每一轮各做
 * 一次。目的与源合用一段时这条拷贝不用做：循环携带、每轮只更新一次的值（累
 * 加器）在线程栈里就只剩"用之前取、算完之后存"两次访存。
 *
 * 条件是合用一段的值两两活跃范围不相交（spill_values_interfere）。此时合用
 * 是对的，论证如下。预溢出对一个值 v 的段的读写只有这几种：
 *
 * - 存（insert_spill）全程序只有一条，在 v 的定义之后、v 还活着的地方，并
 *   且 v 的定义每执行一次，其后读 v 的段之前必定执行到它（放在定义之后，或
 *   定义所在块里稍后的位置，或 phi 所在块的末尾）。
 * - phi 的目的在线程栈里时，各条进入的边上写它的段：这是 v 的定义处。
 * - 取回（insert_reload）与边上读 phi 的源的段：都在 v 活着的地方。
 *
 * 设某次读 v 的段时，段里最后写进去的是同组另一个值 u。写的那一点 q 上 u
 * 活着或正被定义。从 q 到读的那一点 v 没有被重新定义（否则 v 的存会在其间
 * 再执行一次，最后写的就是 v），而读的那一点 v 活着，所以 v 在 q 也活着。
 * u 在 q 活着时两者在 q 同时活着；q 是 u 的定义处（phi 的边）时，v 在这条边
 * 上还要用。两种情形 spill_values_interfere 都答"相交"，与同组的条件矛盾。
 *
 * 不参加合用的值：
 *
 * - 可重算的值。它不经 insert_spill；作为线程栈里的 phi 的源时，它的段在函数
 *   开头写一次（insert_coupling_code），那里它并不活着，上面的论证不适用。
 * - 宽度不同的值：一段的宽度是固定的。
 *
 * 合用只改段的位置，不改哪些值被溢出、在哪里存取。候选是每个 phi 的（目的，
 * 源）对，按边所在的循环深度从深到浅试（深处的拷贝执行得最多），一对能并
 * 就并：两组的值两两不相交时并成一组。
 */
static void
coalesce_phi_slots(const struct spill_ctx *ctx)
{
   const struct spill_loops *loops = ctx->loops;
   bi_context *shader = ctx->shader;
   struct util_dynarray cands = UTIL_DYNARRAY_INIT;
   uint32_t seq = 0;

   bi_foreach_block(shader, block) {
      uint32_t pos = 0;

      bi_foreach_instr_in_block(block, I) {
         bi_foreach_ssa_dest(I, d)
            ctx->def_pos[I->dest[d].value] = pos;

         pos++;
      }
   }

   bi_foreach_block(shader, block) {
      bi_foreach_phi_in_block(block, phi) {
         if (phi->dest[0].type != BI_INDEX_NORMAL)
            continue;

         bi_foreach_predecessor(block, pred) {
            const bi_index src = phi->src[bi_predecessor_index(block, *pred)];

            if (src.type != BI_INDEX_NORMAL)
               continue;

            const bi_block *edge = bi_edge_to_block(*pred, block);

            struct slot_candidate c = {
               .dest = phi->dest[0].value,
               .src = src.value,
               .depth = loops->depth[edge->index],
               .seq = seq++,
            };

            util_dynarray_append(&cands, c);
         }
      }
   }

   qsort(util_dynarray_begin(&cands),
         util_dynarray_num_elements(&cands, struct slot_candidate),
         sizeof(struct slot_candidate), cmp_slot_candidate);

   util_dynarray_foreach(&cands, struct slot_candidate, c) {
      const uint32_t ra = ctx->slot_rep[c->dest], rb = ctx->slot_rep[c->src];

      if (ra == rb)
         continue;

      if (ctx->remat[c->dest] || ctx->remat[c->src] ||
          spill_words(ctx, c->dest) != spill_words(ctx, c->src))
         continue;

      bool ok = true;

      for (uint32_t x = ra; x != ~0u && ok; x = ctx->slot_next[x]) {
         for (uint32_t y = rb; y != ~0u && ok; y = ctx->slot_next[y])
            ok = !spill_values_interfere(ctx, x, y);
      }

      if (!ok)
         continue;

      /* 把 rb 一组接到 ra 一组的链尾，代表都改成 ra */
      uint32_t tail = ra;

      while (ctx->slot_next[tail] != ~0u)
         tail = ctx->slot_next[tail];

      ctx->slot_next[tail] = rb;

      for (uint32_t y = rb; y != ~0u; y = ctx->slot_next[y])
         ctx->slot_rep[y] = ra;
   }

   util_dynarray_fini(&cands);
}

/*
 * 一遍试做之后，把"进了循环、没等到读就离开寄存器"的值（entry_lost）里值得
 * 排除的筛进 entry_veto，返回有没有新加的。
 *
 * 循环头的入口集合收一个值 v，就要求 v 沿每条进入的边到达时在寄存器里。v
 * 进循环之后没等到读就被挤出去时，收不收它在循环里的访存分两种情形：
 *
 * - 回边上 v（v 是循环头的 phi 时是它在回边上的源）本来就在寄存器里：收它，
 *   每轮是"挤出去时存一次、读之前取一次"；不收，每轮是"读之前取一次、源定
 *   义之后存一次"。一样多。不收还要在进入循环的边上多存一次、循环之后多取
 *   一次，所以照旧收。
 * - 回边上它不在寄存器里：收它，回边上每轮还要多取一次。不收省掉这一次，
 *   排除。
 */
static bool
confirm_entry_vetoes(const struct spill_ctx *ctx)
{
   const struct spill_loops *loops = ctx->loops;
   bool progress = false;

   for (unsigned l = 0; l < loops->count; ++l) {
      bi_block *header = loops->headers[l];
      unsigned v;

      BITSET_FOREACH_SET(v, ctx->entry_lost[l], ctx->n_alloc) {
         bi_instr *def = ctx->ssa_defs[v];
         const bool is_phi = def && def->op == BI_OPCODE_PHI &&
                             ctx->ssa_def_blocks[v] == header;
         bool reloaded_on_back_edge = false;

         bi_foreach_predecessor(header, pred) {
            if (!BITSET_TEST(loops->blocks[l], (*pred)->index))
               continue;

            unsigned node = v;

            if (is_phi) {
               const bi_index src =
                  def->src[bi_predecessor_index(header, *pred)];

               if (src.type != BI_INDEX_NORMAL)
                  continue;

               node = src.value;
            }

            const struct spill_block *sp = spill_block(ctx, *pred);
            bool in_reg = false;

            for (unsigned i = 0; i < sp->nW_exit && !in_reg; ++i)
               in_reg = sp->W_exit[i] == node;

            reloaded_on_back_edge |= !in_reg;
         }

         if (reloaded_on_back_edge && !BITSET_TEST(ctx->entry_veto[l], v)) {
            BITSET_SET(ctx->entry_veto[l], v);
            progress = true;
         }
      }
   }

   return progress;
}

/*
 * 逐块选值：求每个块的入口集合，再逐条指令按"最远下次使用"决定谁留在寄存
 * 器里（min_algorithm）。dry_run 为假时随手插入存与取、把被溢出的 phi 的目的
 * 改到线程栈；为真时只走选值的过程、不改程序，留下各块的 W_exit 与各循环的
 * entry_lost。spill_bytes 是线程栈已经用到的字节数，返回这一遍之后的值。
 */
static unsigned
spill_blocks(const struct spill_ctx *base, bool dry_run, unsigned spill_bytes)
{
   bi_context *shader = base->shader;
   const unsigned n = base->spill_max;
   uint32_t clock = 0;

   memset(base->last_read, 0, sizeof(uint32_t) * n);

   for (unsigned i = 0; i < base->loops->count; ++i) {
      memset(base->entry_taken[i], 0, BITSET_BYTES(n));
      memset(base->entry_lost[i], 0, BITSET_BYTES(n));
   }

   bi_foreach_block(shader, block) {
      struct spill_block *sb = &base->blocks[block->index];

      sb->nW_exit = sb->nW_entry = sb->nS_exit = sb->nS_entry = 0;
   }

   bi_foreach_block(shader, block) {
      memset(base->W, 0, BITSET_BYTES(n));
      memset(base->S, 0, BITSET_BYTES(n));

      struct spill_ctx sctx = *base;

      sctx.block = block;
      sctx.dry_run = dry_run;
      sctx.clock = &clock;
      sctx.spill_bytes = spill_bytes;

      compute_w_entry(&sctx);
      note_phi_sources(&sctx);
      compute_s_entry(&sctx);
      min_algorithm(&sctx);
      spill_bytes = MAX2(spill_bytes, sctx.spill_bytes);
   }

   return spill_bytes;
}

/*
 * 定各循环头的入口集合不收哪些值（entry_veto）。
 *
 * 循环头的入口集合是在处理循环体之前定的：按下次使用的先后收循环里用到的
 * 值，收到寄存器满。收进去的值沿每条进入的边（含回边）到达时都要在寄存器
 * 里。循环体的压力高时，其中一些值进了循环、没等到读就被挤出去，到回边上
 * 又不在寄存器里：回边上每一轮都要为它取一次，取回来下一轮又被挤出去。
 *
 * 这里先试做几遍选值（不改程序），把这样的值记下来（note_lost 与
 * confirm_entry_vetoes），下一遍循环头不收它们：它们在循环头就在线程栈里，
 * 到读之前才取。排除一个值会改变其后的选择，所以要重做；没有新的值要排除，
 * 或做满 LOOP_ENTRY_DRY_RUNS 遍时停下。
 *
 * 正确性：入口集合取"入口处活着的值"的任何一个不超过上限的子集，预溢出的
 * 结果都是对的——不在入口集合里的活值由 compute_s_entry 记成已溢出，各条边
 * 上的存与取由 insert_coupling_code 按 W、S 补齐。这里只是从原来的集合里
 * 去掉几个值。
 */
static void
choose_loop_entry_sets(const struct spill_ctx *base)
{
   if (!base->loops->count)
      return;

   for (unsigned run = 0; run < LOOP_ENTRY_DRY_RUNS; ++run) {
      spill_blocks(base, true, 0);

      if (!confirm_entry_vetoes(base))
         break;
   }
}

/*
 * spill to keep the number of registers in use
 * below `k`
 * returns number of registers spilled
 *
 * 返回时程序不再是 SSA：每次取回（与到场重算）把值定义成它原来的名字。
 */

unsigned
bi_spill_ssa(bi_context *ctx, unsigned k, unsigned spill_base)
{
   void *memctx = ralloc_context(NULL);
   unsigned spill_count = spill_base;
   unsigned max_temps = MIN_TEMPS_FOR_SPILL;

   /* calculate how many temporaries we may need */
   bi_foreach_instr_global(ctx, I) {
      /* we may need a temp to re-materialize */
      if (can_remat(I))
         max_temps++;
      /* we also may need temps to handle phis */
      if (I->op == BI_OPCODE_PHI)
         max_temps++;
   }

   dist_t *next_uses = rzalloc_array(memctx, dist_t, ctx->ssa_alloc + max_temps);
   bi_instr **remat = rzalloc_array(memctx, bi_instr *, ctx->ssa_alloc + max_temps);
   uint32_t *sizes = rzalloc_array(memctx, uint32_t, ctx->ssa_alloc + max_temps);

   /* now record instructions that can be easily re-materialized */
   /* while we're at it, calculate sizes too */
   bi_foreach_instr_global(ctx, I) {
      if (I->nr_dests == 0 || I->dest[0].type != BI_INDEX_NORMAL)
         continue;
      unsigned idx = I->dest[0].value;
      if (can_remat(I))
         remat[idx] = I;
      bi_foreach_ssa_dest(I, d) {
         idx = I->dest[d].value;
         assert(sizes[idx] == 0 && "SSA broken");
         /* phi 也按这一条算，是一个寄存器 */
         sizes[idx] = bi_count_write_registers(I, d);
      }
   }

#ifndef NDEBUG
   /* phi 只占一个寄存器：前端只建 32 位以内的 phi（bifrost_compile.c 的
    * bi_emit_phi_deferred），预溢出在 bi_repair_ssa 之前运行，只见到这些 phi，
    * 它们的源也只占一个寄存器。 */
   bi_foreach_instr_global(ctx, I) {
      if (I->op != BI_OPCODE_PHI)
         continue;

      bi_foreach_ssa_src(I, s)
         assert(sizes[I->src[s].value] <= 1 &&
                "phi source wider than one register");
   }
#endif
   struct spill_block *blocks =
      rzalloc_array(memctx, struct spill_block, ctx->num_blocks);

   /* Required for finding blocks belonging to loops. */
   bi_calc_dominance(ctx);

   const struct spill_loops loops = find_spill_loops(ctx, memctx);

   /* Step 1. Compute global next-use distances */
   global_next_use_distances(ctx, memctx, blocks);
   validate_next_use_info(ctx, blocks);

   /* we may need to allocate some temporaries for spilling PHIs, hence the max_temps */
   unsigned n = ctx->ssa_alloc + max_temps;
   BITSET_WORD *W = ralloc_array(memctx, BITSET_WORD, BITSET_WORDS(n));
   BITSET_WORD *S = ralloc_array(memctx, BITSET_WORD, BITSET_WORDS(n));
   uint32_t *spill_map = ralloc_array(memctx, uint32_t, n);
   uint32_t *slot_rep = ralloc_array(memctx, uint32_t, n);
   uint32_t *slot_next = ralloc_array(memctx, uint32_t, n);
   uint32_t *def_pos = rzalloc_array(memctx, uint32_t, n);
   BITSET_WORD *spill_map_store = BITSET_RZALLOC(memctx, n);

   bi_instr **ssa_defs = rzalloc_array(memctx, bi_instr *, n);
   bi_block **ssa_def_blocks = rzalloc_array(memctx, bi_block *, n);
   record_ssa_defs(ctx, ssa_defs, ssa_def_blocks);

   /* initialize to FFFFFFFF */
   memset(spill_map, 0xff, sizeof(uint32_t) * n);
   memset(slot_next, 0xff, sizeof(uint32_t) * n);

   for (unsigned i = 0; i < n; ++i)
      slot_rep[i] = i;

   uint32_t *last_read = rzalloc_array(memctx, uint32_t, n);
   uint32_t *entry_clock = rzalloc_array(memctx, uint32_t, loops.count);
   BITSET_WORD **entry_taken =
      rzalloc_array(memctx, BITSET_WORD *, loops.count);
   BITSET_WORD **entry_veto =
      rzalloc_array(memctx, BITSET_WORD *, loops.count);
   BITSET_WORD **entry_lost =
      rzalloc_array(memctx, BITSET_WORD *, loops.count);

   for (unsigned i = 0; i < loops.count; ++i) {
      entry_taken[i] = BITSET_RZALLOC(memctx, n);
      entry_veto[i] = BITSET_RZALLOC(memctx, n);
      entry_lost[i] = BITSET_RZALLOC(memctx, n);
   }

   /* 各步共用的状态。逐块处理时另填 block，W、S 从空集开始 */
   const struct spill_ctx base = {
      .memctx = memctx,
      .shader = ctx,
      .n_alloc = ctx->ssa_alloc,
      .remat = remat,
      .next_uses = next_uses,
      .blocks = blocks,
      .k = k,
      .W = W,
      .S = S,
      .size = sizes,
      .spill_max = n,
      .spill_base = spill_base,
      .spill_map = spill_map,
      .spill_map_store = spill_map_store,
      .slot_rep = slot_rep,
      .slot_next = slot_next,
      .def_pos = def_pos,
      .ssa_defs = ssa_defs,
      .ssa_def_blocks = ssa_def_blocks,
      .arch = ctx->arch,
      .loops = &loops,
      .last_read = last_read,
      .entry_clock = entry_clock,
      .entry_taken = entry_taken,
      .entry_veto = entry_veto,
      .entry_lost = entry_lost,
   };

   coalesce_phi_slots(&base);

   /* Step 2. 先定各循环头的入口集合不收哪些值，再逐块选值、插入存与取 */
   choose_loop_entry_sets(&base);
   spill_count = spill_blocks(&base, false, spill_count);

   /* Now that all blocks are processed separately, stitch it together */
   bi_foreach_block(ctx, block) {
      struct spill_ctx sctx = base;

      sctx.block = block;
      sctx.spill_bytes = spill_count;

      bi_foreach_predecessor(block, pred) {
         /* After spilling phi sources, insert coupling code */
         insert_coupling_code(&sctx, *pred, block);
      }
      spill_count = MAX2(spill_count, sctx.spill_bytes);
   }

   ralloc_free(memctx);

   return spill_count;
}
