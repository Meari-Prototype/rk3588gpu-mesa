/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：CMP-AI-PERF

/*
 * 溢出代码的自检：核对"每条指令读到的仍是它原来要读的那个值"。
 *
 * 寄存器溢出把值存进线程栈、再取回，出错时着色器照样运行，只是算出错的结果，
 * 在电脑上重编看不出来。本文件在两个时刻之间做一次抽象解释，把这类错误在编译
 * 时查出来。BIFROST_MESA_DEBUG=spillcheck 时由 bi_register_allocate 调用，缺省
 * 不运行。
 *
 * 用法：
 *
 * 1. bi_spill_check_begin 给当时的每条指令编号（bi_instr::check_id），并记下它
 *    目的与源。这一刻的程序称为原程序，它的每个（值编号，寄存器分量）是一个
 *    原变量。
 * 2. 中间的各步只做这几件事：插入新指令（编号为 0）、改原指令的操作数的名字、
 *    删指令。原指令不换块，在块里的先后不变。
 * 3. bi_spill_check_run 把原程序与现在的程序放在一起做前向数据流分析。状态有
 *    两半：每个原变量现在的值，与每个位置现在的值。位置是现在的（值编号，
 *    寄存器分量）与线程栈里溢出用的每个 32 位字。值用值号表示，值号相同就是
 *    同一个值。
 *
 * 值号有三种，另用 0 表示没有值（没有写过，或各路径上的值对不上）
 *
 * - 一条原指令的一个目的分量算出的值，每条指令的每个分量一个。
 * - 源全是常量或 FAU 的可重算运算的值：运算与源相同的归成一个，它在着色器
 *   运行期间不变。到场重算、给 phi 备的常量都落在这里。
 * - 几条边汇合处的值，见下面"汇合"。
 *
 * 各种指令对状态的作用：
 *
 * - 原指令（编号不为 0）先核对每个源，源所在位置的值号必须等于原程序里这个
 *   源的原变量的值号，否则报错；再给目的原变量与现在的目的位置记上这条指令
 *   值号。原指令本身是拷贝（MOV_I32，或更早的一步留下的溢出存取）时，目的
 *   得到的是源的值号：快照时已经有的溢出用的线程栈字也算原变量。
 * - 插入的拷贝（MOV_I32、COLLECT_I32、SPLIT_I32、线程栈的存与取）目的位置
 *   值号换成源位置的。
 * - 插入的、源全是常量或 FAU 的可重算运算：目的位置记上那一类常量的值号。
 * - 插入的其它指令：目的位置记 0。
 * - phi 在边上起作用，一个块的各 phi 同时进行。原程序的 phi 把源原变量的值号
 *   给目的原变量（目的或源在线程栈里时，原变量是那个字）现在的程序里还
 *   没有降级的 phi（原有的，或重建 SSA 时新加的）把源位置的值号给目的位置。
 * - 原指令在现在的程序里被删掉时（出 SSA 把拷贝并进源的定义），它对原变量的
 *   作用照样补上；没有目的的原指令（存、分支）被删掉算错。
 *
 * 汇合：一个块有几个前驱时，一个原变量沿各条边的值号相同就保留；不同时（它
 * 是 phi 的目的，或出 SSA 之后在几处定义）得到一个"块，原变量"的汇合值号。
 * 沿各条边的值号逐条相同的原变量得到同一个汇合值号。一个位置沿各条边的值号
 * 相同就保留；不同时，如果有原变量沿各条边的值号与它逐条相同，就得到那个原
 * 变量的汇合值号，否则记 0。循环里再次执行同一条指令时值号与上一轮相同，上
 * 一轮留下的拷贝在循环头的汇合处与本轮的对不上，记 0，不会被当成本轮的值。
 *
 * 因此通过检查说明：沿任何一条执行路径，每条原指令的每个源读到的都是原程序里
 * 那个变量当时的值；每条取回读的线程栈字，在所有到达它的路径上存的都是要取
 * 那个值（否则取回的值号对不上，读它的指令报错）。
 *
 * 没有覆盖的：插入的拷贝指令本身的编码；着色器自身的线程栈访存与溢出用的字
 * 互不重叠（由分配偏移的代码保证，溢出的偏移从着色器自身用量之后开始）
 * 到场重算的读内存指令（LD_PKA，地址是常量）读到的内容不变，这是 can_remat 的
 * 前提。原程序读一个没有值的原变量时不核对。
 */

#include "util/bitset.h"
#include "util/ralloc.h"
#include "util/u_dynarray.h"
#include "bi_builder.h"
#include "compiler.h"

/* 每个块最多重算这么多次，超过算作没有收敛 */
#define BI_CHECK_MAX_VISITS 64

/* 原指令对原变量的作用分三种 */
enum chk_kind {
   /* 算出新值：每个目的分量得到这条指令自己的值号 */
   CHK_DEFINE,
   /* MOV_I32，源与目的都是寄存器里的值：目的得到源的值号 */
   CHK_COPY,
   /* 溢出代码的线程栈存或取：线程栈的字与寄存器里的值之间拷贝 */
   CHK_SPILL_STORE,
   CHK_SPILL_LOAD,
};

/* 快照里的一条原指令：目的在前、源在后，原样保存 */
struct chk_instr {
   enum bi_opcode op;
   uint8_t nr_dests, nr_srcs;
   bi_index *ops;

   enum chk_kind kind;

   /* 第 d 个目的占 dest_words[d] 个寄存器，第 c 个分量的值号是
    * def_val[d] + c */
   uint8_t dest_words[BI_MAX_DESTS];
   uint32_t def_val[BI_MAX_DESTS];

   /* 线程栈存取的字数与字节偏移 */
   uint8_t tl_words;
   uint32_t tl_offset;
};

/* 快照里的一个 phi，只占一个寄存器（前端只建 32 位以内的 phi，见
 * bifrost_compile.c 的 bi_emit_phi_deferred）。沿第 i 个前驱进入时：src_name[i]
 * 不为 0 时取这个原变量的值号，为 0 时源是常量或 FAU，值号是 src_const[i] */
struct chk_phi {
   uint32_t dest_name;
   uint32_t *src_name;
   uint32_t *src_const;
};

/* "运算与源都相同、源全是常量或 FAU"的一类值的键 */
struct chk_const_key {
   enum bi_opcode op;
   uint64_t src[2];
   uint32_t imm;
};

struct bi_spill_check {
   unsigned nr_instrs;
   struct chk_instr *instrs; /* 下标是 check_id，0 不用 */

   /* 每个块的 phi：phis[phi_first[b]] phi_count[b] 个 */
   unsigned num_blocks;
   unsigned *phi_first, *phi_count;
   struct chk_phi *phis;

   /* 每个块的原指令的编号是连续的：instr_first[b] instr_count[b] 个，
    * 次序就是块里的次序 */
   unsigned *instr_first, *instr_count;

   /* 原变量的名字：name_base[值编号] + 分量 + 1，0 不用。快照时已经有的溢出
    * 用的线程栈字也是原变量，名字是 slot_name_base + 字节偏移 / 4 */
   unsigned ssa_alloc;
   uint32_t *name_base;
   uint32_t slot_name_base, nr_names;

   /* 常量类，第 i 类的值号是 i + 1 */
   struct util_dynarray const_keys;

   /* 值号：常量类之后是各指令的目的，再之后是汇合值号 */
   uint32_t join_base;
};

/* 分析时的状态 */
struct chk_state {
   bi_context *ctx;
   struct bi_spill_check *snap;
   const char *stage;

   /* 位置：loc_base[值编号] + 分量；线程栈的字在 slot_base 之后。comps 是每个
    * 值编号用到的分量数 */
   uint32_t *loc_base, *comps;
   uint32_t slot_base, nr_locs;

   /* 当前状态：names[名字]、locs[位置] 是值号 */
   uint32_t *names, *locs;

   /* 每个块出口的状态，没有算过的块为 NULL */
   uint32_t **out_names, **out_locs;

   bool report;
   unsigned errors;
};

static unsigned
chk_tl_load_words(const bi_instr *I)
{
   switch (I->op) {
   case BI_OPCODE_LOAD_I32:
      return 1;
   case BI_OPCODE_LOAD_I64:
      return 2;
   case BI_OPCODE_LOAD_I96:
      return 3;
   case BI_OPCODE_LOAD_I128:
      return 4;
   default:
      return 0;
   }
}

static unsigned
chk_tl_store_words(const bi_instr *I)
{
   switch (I->op) {
   case BI_OPCODE_STORE_I32:
      return 1;
   case BI_OPCODE_STORE_I64:
      return 2;
   case BI_OPCODE_STORE_I96:
      return 3;
   case BI_OPCODE_STORE_I128:
      return 4;
   default:
      return 0;
   }
}

/* 溢出代码的线程栈访存的字数；不是这种指令时返回 0 */
static unsigned
chk_spill_access_words(const bi_instr *I, bool *is_store)
{
   if (I->tl_origin == BI_TL_SHADER)
      return 0;

   unsigned words = chk_tl_load_words(I);
   *is_store = false;

   if (!words) {
      words = chk_tl_store_words(I);
      *is_store = true;
   }

   return (words && I->seg == BI_SEG_TL) ? words : 0;
}

static bool
chk_is_zero(bi_index idx)
{
   return (idx.type == BI_INDEX_CONSTANT && idx.value == 0) ||
          (idx.type == BI_INDEX_FAU && idx.value == (BIR_FAU_IMMEDIATE | 0) &&
           idx.offset == 0);
}

static bool
chk_is_tls_ptr(bi_index idx, unsigned half)
{
   return idx.type == BI_INDEX_FAU && idx.value == BIR_FAU_TLS_PTR &&
          idx.offset == half;
}

static bool
chk_writes_word(const bi_instr *P, bi_index idx)
{
   if (idx.type != BI_INDEX_NORMAL)
      return false;

   bi_foreach_ssa_dest(P, d) {
      if (!bi_is_equiv(P->dest[d], idx))
         continue;
      const unsigned n = bi_count_write_registers(P, d);
      if (idx.offset >= P->dest[d].offset &&
          idx.offset < P->dest[d].offset + n)
         return true;
   }

   return false;
}

/* 线程栈访存的字节偏移，写法见 bi_load_tl、bi_store_tl；地址形态非法时返回 false */
static bool
chk_tl_offset(const bi_context *ctx, const bi_block *block, const bi_instr *I,
              bool is_store, unsigned *offset_out)
{
   if (ctx->arch < 9) {
      *offset_out = I->src[is_store ? 1 : 0].value;
      return true;
   }

   if (I->byte_offset < 0 || I->byte_offset >= 0x8000)
      return false;

   const unsigned addr_s = is_store ? 1 : 0;
   bi_index lo = I->src[addr_s];
   bi_index hi = I->src[addr_s + 1];

   if (lo.type == BI_INDEX_FAU) {
      if (!chk_is_tls_ptr(lo, 0) || !chk_is_tls_ptr(hi, 1))
         return false;
      *offset_out = (unsigned)I->byte_offset;
      return true;
   }

   if (lo.type != BI_INDEX_NORMAL || hi.type != BI_INDEX_NORMAL)
      return false;

   /*
    * Valhall 上偏移不小于 0x8000 时，bi_load_tl / bi_store_tl 发出带进位的
    * 64 位地址计算序列：
    *   lo    = IADD_IMM.i32 tls_ptr.w0, offset
    *   carry = ICMP_OR.u32.lt.i1 lo, tls_ptr.w0, 0x0
    *   hi    = IADD.u32 tls_ptr.w1, carry
    * 访存指令的 byte_offset 记 0；SSA 预溢出与向量降级之间，
    * va_lower_split_64bit 会在中间插 COLLECT_I32 与 SPLIT_I32。
    * 在本块里往回同时核对高字进位链与低字 IADD_IMM，缺进位或被改写时返回 false。
    */
   enum {
      HI_WANT_ADD,
      HI_WANT_CARRY,
      HI_DONE,
   } hi_stage = HI_WANT_ADD;
   bi_index carry = bi_null();

   for (const struct list_head *cur = I->link.prev; cur != &block->instructions;
        cur = cur->prev) {
      const bi_instr *P = list_entry(cur, bi_instr, link);

      if (P->op == BI_OPCODE_SPLIT_I32) {
         bi_index next_lo = lo, next_hi = hi;

         for (unsigned d = 0; d < P->nr_dests; ++d) {
            if (bi_is_word_equiv(P->dest[d], lo)) {
               next_lo = P->src[0];
               next_lo.offset = d;
            }
            if (hi_stage == HI_WANT_ADD && bi_is_word_equiv(P->dest[d], hi)) {
               next_hi = P->src[0];
               next_hi.offset = d;
            }
         }

         lo = next_lo;
         hi = next_hi;
         continue;
      }

      if (P->op == BI_OPCODE_COLLECT_I32) {
         bi_index next_lo = lo, next_hi = hi;

         if (bi_is_equiv(P->dest[0], lo)) {
            if (lo.offset >= P->nr_srcs)
               return false;
            next_lo = P->src[lo.offset];
         }
         if (hi_stage == HI_WANT_ADD && bi_is_equiv(P->dest[0], hi)) {
            if (hi.offset >= P->nr_srcs)
               return false;
            next_hi = P->src[hi.offset];
         }

         lo = next_lo;
         hi = next_hi;
         if (lo.type != BI_INDEX_NORMAL ||
             (hi_stage == HI_WANT_ADD && hi.type != BI_INDEX_NORMAL))
            return false;
         continue;
      }

      if (P->op == BI_OPCODE_MOV_I32) {
         bool touched = false;

         if (hi_stage == HI_WANT_ADD && chk_writes_word(P, hi)) {
            if (!bi_is_word_equiv(P->dest[0], hi) ||
                P->src[0].type != BI_INDEX_NORMAL)
               return false;
            hi = P->src[0];
            touched = true;
         } else if (hi_stage == HI_WANT_CARRY && chk_writes_word(P, carry)) {
            if (!bi_is_word_equiv(P->dest[0], carry) ||
                P->src[0].type != BI_INDEX_NORMAL)
               return false;
            carry = P->src[0];
            touched = true;
         }

         if (chk_writes_word(P, lo)) {
            if (!bi_is_word_equiv(P->dest[0], lo) ||
                P->src[0].type != BI_INDEX_NORMAL)
               return false;
            lo = P->src[0];
            touched = true;
         }

         if (touched)
            continue;
      }

      if (P->op == BI_OPCODE_IADD_U32 && hi_stage == HI_WANT_ADD &&
          chk_writes_word(P, hi)) {
         if (P->saturate || !bi_is_word_equiv(P->dest[0], hi))
            return false;

         if (chk_is_tls_ptr(P->src[0], 1) && P->src[1].type == BI_INDEX_NORMAL)
            carry = P->src[1];
         else if (chk_is_tls_ptr(P->src[1], 1) &&
                  P->src[0].type == BI_INDEX_NORMAL)
            carry = P->src[0];
         else
            return false;

         hi_stage = HI_WANT_CARRY;
         continue;
      }

      if (P->op == BI_OPCODE_ICMP_OR_U32 && hi_stage == HI_WANT_CARRY &&
          chk_writes_word(P, carry)) {
         const bool cmp_lt = P->cmpf == BI_CMPF_LT &&
                             bi_is_word_equiv(P->src[0], lo) &&
                             chk_is_tls_ptr(P->src[1], 0);
         const bool cmp_gt = P->cmpf == BI_CMPF_GT &&
                             chk_is_tls_ptr(P->src[0], 0) &&
                             bi_is_word_equiv(P->src[1], lo);

         if (!bi_is_word_equiv(P->dest[0], carry) ||
             P->result_type != BI_RESULT_TYPE_I1 || !chk_is_zero(P->src[2]) ||
             !(cmp_lt || cmp_gt))
            return false;

         hi_stage = HI_DONE;
         continue;
      }

      if (P->op == BI_OPCODE_IADD_IMM_I32 && chk_writes_word(P, lo)) {
         if (hi_stage != HI_DONE || !bi_is_word_equiv(P->dest[0], lo) ||
             !chk_is_tls_ptr(P->src[0], 0))
            return false;

         *offset_out = P->index + (unsigned)I->byte_offset;
         return true;
      }

      if (chk_writes_word(P, lo) ||
          (hi_stage == HI_WANT_ADD && chk_writes_word(P, hi)) ||
          (hi_stage == HI_WANT_CARRY && chk_writes_word(P, carry)))
         return false;
   }

   return false;
}

static uint64_t
chk_index_bits(bi_index idx)
{
   uint64_t bits = 0;

   idx.kill_ssa = false;
   idx.discard = false;
   idx.padding = 0;
   memcpy(&bits, &idx, MIN2(sizeof(bits), sizeof(idx)));
   return bits;
}

/* 一个常量或 FAU 当作值时的键，与"MOV_I32 这个源"的键相同 */
static struct chk_const_key
chk_key_for_operand(bi_index idx)
{
   /* FAU 里的立即数 0 与常量 0 是同一个值 */
   if (idx.type == BI_INDEX_CONSTANT || chk_is_zero(idx)) {
      return (struct chk_const_key){
         .op = BI_OPCODE_MOV_I32,
         .imm = idx.type == BI_INDEX_CONSTANT ? idx.value : 0,
      };
   }

   return (struct chk_const_key){
      .op = BI_OPCODE_MOV_I32,
      .src = {chk_index_bits(idx), 0},
   };
}

/*
 * 指令是"源全是常量或 FAU、写一个寄存器"的可重算运算时给出键。"0 加立即数"
 * 与"MOV 常量"是同一个值，归成一个键。
 */
static bool
chk_const_key(const bi_instr *I, struct chk_const_key *key)
{
   if (I->nr_dests != 1 || I->nr_srcs > 2 ||
       I->dest[0].type != BI_INDEX_NORMAL ||
       bi_count_write_registers(I, 0) != 1)
      return false;

   bi_foreach_src(I, s) {
      if (I->src[s].type != BI_INDEX_CONSTANT && I->src[s].type != BI_INDEX_FAU)
         return false;
   }

   switch (I->op) {
   case BI_OPCODE_MOV_I32:
      *key = chk_key_for_operand(I->src[0]);
      return true;
   case BI_OPCODE_IADD_IMM_I32:
      if (chk_is_zero(I->src[0])) {
         *key = chk_key_for_operand(bi_imm_u32(I->index));
         return true;
      }
      FALLTHROUGH;
   case BI_OPCODE_IADD_IMM_V2I16:
   case BI_OPCODE_LD_PKA_I8:
   case BI_OPCODE_LD_PKA_I16:
   case BI_OPCODE_LD_PKA_I24:
   case BI_OPCODE_LD_PKA_I32:
      *key = (struct chk_const_key){
         .op = I->op,
         .src = {chk_index_bits(I->src[0]),
                 I->nr_srcs > 1 ? chk_index_bits(I->src[1]) : 0},
         .imm = I->index,
      };
      return true;
   default:
      return false;
   }
}

/* 键对应的常量值号；没有这一类时，create 为真则新建，否则返回 0 */
static uint32_t
chk_const_val(struct bi_spill_check *snap, const struct chk_const_key *key,
              bool create)
{
   uint32_t val = 1;

   util_dynarray_foreach(&snap->const_keys, struct chk_const_key, k) {
      if (k->op == key->op && k->src[0] == key->src[0] &&
          k->src[1] == key->src[1] && k->imm == key->imm)
         return val;

      val++;
   }

   if (!create)
      return 0;

   util_dynarray_append(&snap->const_keys, *key);
   return val;
}

static uint32_t
chk_name(const struct bi_spill_check *snap, bi_index idx, unsigned comp)
{
   assert(idx.type == BI_INDEX_NORMAL && idx.value < snap->ssa_alloc);
   return snap->name_base[idx.value] + idx.offset + comp + 1;
}

/* phi 的一个操作数的原变量：寄存器里的值或线程栈里的字；常量、FAU 返回 0 */
static uint32_t
chk_phi_operand_name(const struct bi_spill_check *snap, bi_index idx)
{
   if (idx.memory)
      return snap->slot_name_base + idx.value / 4;

   if (idx.type == BI_INDEX_NORMAL)
      return chk_name(snap, idx, 0);

   return 0;
}

/* 每个值编号用到的寄存器分量数。phi 只占一个寄存器（bi_out_of_ssa 在调试构建里
 * 核对） */
static void
chk_count_components(bi_context *ctx, uint32_t *comps)
{
   bi_foreach_instr_global(ctx, I) {
      bi_foreach_ssa_dest(I, d) {
         const unsigned n = bi_count_write_registers(I, d);
         uint32_t *c = &comps[I->dest[d].value];
         *c = MAX2(*c, I->dest[d].offset + n);
      }

      bi_foreach_ssa_src(I, s) {
         const unsigned n = I->op == BI_OPCODE_PHI
                               ? 1 : bi_count_read_registers(I, s);
         uint32_t *c = &comps[I->src[s].value];
         *c = MAX2(*c, I->src[s].offset + n);
      }
   }
}

/* 给现在的每条指令编号并记下操作数。返回的快照是一个 ralloc 上下文 */
struct bi_spill_check *
bi_spill_check_begin(bi_context *ctx)
{
   struct bi_spill_check *snap = rzalloc(NULL, struct bi_spill_check);
   unsigned nr_instrs = 0, nr_phis = 0;

   bi_foreach_instr_global(ctx, I) {
      nr_instrs++;
      nr_phis += (I->op == BI_OPCODE_PHI);
   }

   snap->nr_instrs = nr_instrs;
   snap->instrs = rzalloc_array(snap, struct chk_instr, nr_instrs + 1);
   snap->num_blocks = ctx->num_blocks;
   snap->phi_first = rzalloc_array(snap, unsigned, ctx->num_blocks);
   snap->phi_count = rzalloc_array(snap, unsigned, ctx->num_blocks);
   snap->phis = rzalloc_array(snap, struct chk_phi, nr_phis + 1);
   snap->instr_first = rzalloc_array(snap, unsigned, ctx->num_blocks);
   snap->instr_count = rzalloc_array(snap, unsigned, ctx->num_blocks);
   snap->ssa_alloc = ctx->ssa_alloc;
   snap->name_base = rzalloc_array(snap, uint32_t, ctx->ssa_alloc + 1);
   util_dynarray_init(&snap->const_keys, snap);

   /* 名字：每个值编号按它的分量数占一段 */
   uint32_t *comps = rzalloc_array(snap, uint32_t, ctx->ssa_alloc + 1);
   chk_count_components(ctx, comps);

   for (unsigned v = 0; v < ctx->ssa_alloc; ++v) {
      snap->name_base[v] = snap->nr_names;
      snap->nr_names += comps[v];
   }

   snap->nr_names += 1;

   unsigned tl_bytes = 0;

   bi_foreach_block(ctx, block) {
      bi_foreach_instr_in_block(block, I) {
         bool is_store;
         const unsigned words = chk_spill_access_words(I, &is_store);

         if (words) {
            unsigned off = 0;

            if (chk_tl_offset(ctx, block, I, is_store, &off))
               tl_bytes = MAX2(tl_bytes, off + words * 4);
         }

         if (I->op == BI_OPCODE_PHI) {
            /* 目的或源在线程栈里的 phi 占一个字 */
            if (I->dest[0].memory)
               tl_bytes = MAX2(tl_bytes, I->dest[0].value + 4);

            bi_foreach_src(I, s) {
               if (I->src[s].memory)
                  tl_bytes = MAX2(tl_bytes, I->src[s].value + 4);
            }
         }
      }
   }

   snap->slot_name_base = snap->nr_names;
   snap->nr_names += DIV_ROUND_UP(tl_bytes, 4);

   /* 给指令编号并保存操作数 */
   unsigned id = 0;

   bi_foreach_block(ctx, block) {
      snap->instr_first[block->index] = id + 1;

      bi_foreach_instr_in_block(block, I) {
         struct chk_instr *S = &snap->instrs[++id];
         bool is_store;

         I->check_id = id;
         S->op = I->op;
         S->nr_dests = I->nr_dests;
         S->nr_srcs = I->nr_srcs;
         S->ops = ralloc_array(snap, bi_index, I->nr_dests + I->nr_srcs + 1);
         memcpy(S->ops, I->dest, sizeof(bi_index) * I->nr_dests);
         memcpy(S->ops + I->nr_dests, I->src, sizeof(bi_index) * I->nr_srcs);

         if (I->op == BI_OPCODE_PHI)
            continue;

         assert(I->nr_dests <= BI_MAX_DESTS);

         bi_foreach_dest(I, d)
            S->dest_words[d] = bi_count_write_registers(I, d);

         S->tl_words = chk_spill_access_words(I, &is_store);

         if (S->tl_words) {
            const bi_index reg = is_store ? I->src[0] : I->dest[0];
            unsigned off = 0;
            ASSERTED const bool ok =
               chk_tl_offset(ctx, block, I, is_store, &off);

            assert(ok && "invalid Valhall TLS spill address");
            S->tl_offset = off;

            if (reg.type == BI_INDEX_NORMAL)
               S->kind = is_store ? CHK_SPILL_STORE : CHK_SPILL_LOAD;
         } else if (I->op == BI_OPCODE_MOV_I32 &&
                    I->dest[0].type == BI_INDEX_NORMAL &&
                    I->src[0].type == BI_INDEX_NORMAL) {
            S->kind = CHK_COPY;
         }
      }

      snap->instr_count[block->index] =
         id + 1 - snap->instr_first[block->index];
   }

   /* 常量类先全部建好，值号才能排在最前 */
   bi_foreach_instr_global(ctx, I) {
      struct chk_const_key key;

      if (I->op == BI_OPCODE_PHI) {
         bi_foreach_src(I, s) {
            if (I->src[s].type != BI_INDEX_NORMAL && !I->src[s].memory) {
               key = chk_key_for_operand(I->src[s]);
               chk_const_val(snap, &key, true);
            }
         }
      } else if (chk_const_key(I, &key)) {
         chk_const_val(snap, &key, true);
      }
   }

   uint32_t next_val =
      util_dynarray_num_elements(&snap->const_keys, struct chk_const_key) + 1;

   bi_foreach_instr_global(ctx, I) {
      struct chk_instr *S = &snap->instrs[I->check_id];
      struct chk_const_key key;

      if (I->op == BI_OPCODE_PHI)
         continue;

      if (chk_const_key(I, &key)) {
         S->def_val[0] = chk_const_val(snap, &key, false);
         continue;
      }

      bi_foreach_dest(I, d) {
         S->def_val[d] = next_val;
         next_val += S->dest_words[d];
      }
   }

   snap->join_base = next_val;

   /* phi 表 */
   unsigned p = 0;

   bi_foreach_block(ctx, block) {
      snap->phi_first[block->index] = p;

      bi_foreach_phi_in_block(block, I) {
         struct chk_phi *phi = &snap->phis[p++];

         phi->dest_name = chk_phi_operand_name(snap, I->dest[0]);
         phi->src_name = rzalloc_array(snap, uint32_t, I->nr_srcs + 1);
         phi->src_const = rzalloc_array(snap, uint32_t, I->nr_srcs + 1);
         assert(phi->dest_name != 0);

         bi_foreach_src(I, s) {
            phi->src_name[s] = chk_phi_operand_name(snap, I->src[s]);

            if (!phi->src_name[s]) {
               struct chk_const_key k = chk_key_for_operand(I->src[s]);
               phi->src_const[s] = chk_const_val(snap, &k, false);
            }
         }
      }

      snap->phi_count[block->index] = p - snap->phi_first[block->index];
   }

   ralloc_free(comps);
   return snap;
}

static uint32_t
st_loc(const struct chk_state *st, bi_index idx, unsigned comp)
{
   assert(idx.type == BI_INDEX_NORMAL && idx.value < st->ctx->ssa_alloc);
   return st->loc_base[idx.value] + idx.offset + comp;
}

static uint32_t
st_slot(const struct chk_state *st, unsigned byte_offset, unsigned word)
{
   const uint32_t loc = st->slot_base + byte_offset / 4 + word;

   assert(loc < st->nr_locs);
   return loc;
}

static void
st_error(struct chk_state *st, const bi_block *block, const bi_instr *I,
         const char *what, unsigned operand, unsigned component,
         uint32_t want, uint32_t have)
{
   if (!st->report)
      return;

   if (st->errors++ >= 16)
      return;

   fprintf(stderr,
           "bi_spill_check: stage=%s block=%u %s operand=%u component=%u "
           "want_value=%u have_value=%u\n  ",
           st->stage, block->index, what, operand, component, want, have);
   bi_print_instr(I, stderr);
}

/* 插入的指令（编号为 0） */
static void
st_exec_inserted(struct chk_state *st, const bi_block *block, const bi_instr *I)
{
   uint32_t tmp[4];
   bool is_store;
   const unsigned words = chk_spill_access_words(I, &is_store);

   if (words) {
      unsigned offset = 0;

      if (!chk_tl_offset(st->ctx, block, I, is_store, &offset)) {
         st_error(st, block, I, "invalid Valhall TLS spill address", 0, 0, 0,
                  0);
         return;
      }

      for (unsigned w = 0; w < words; ++w) {
         if (is_store && I->src[0].type != BI_INDEX_NORMAL)
            tmp[w] = 0;
         else if (is_store)
            tmp[w] = st->locs[st_loc(st, I->src[0], w)];
         else
            tmp[w] = st->locs[st_slot(st, offset, w)];
      }

      for (unsigned w = 0; w < words; ++w) {
         if (is_store)
            st->locs[st_slot(st, offset, w)] = tmp[w];
         else if (I->dest[0].type == BI_INDEX_NORMAL)
            st->locs[st_loc(st, I->dest[0], w)] = tmp[w];
      }

      return;
   }

   if (I->op == BI_OPCODE_MOV_I32 && I->src[0].type == BI_INDEX_NORMAL &&
       I->dest[0].type == BI_INDEX_NORMAL) {
      st->locs[st_loc(st, I->dest[0], 0)] = st->locs[st_loc(st, I->src[0], 0)];
      return;
   }

   /* 插入的 COLLECT_I32、SPLIT_I32 也是拷贝：把几个标量并成相邻的寄存器，
    * 或反过来（预溢出之后给 64 位的源重新配对时插入）。源先全部读出 */
   if (I->op == BI_OPCODE_COLLECT_I32 && I->dest[0].type == BI_INDEX_NORMAL) {
      uint32_t vals[BI_MAX_VEC] = {0};

      assert(I->nr_srcs <= BI_MAX_VEC);

      bi_foreach_src(I, s) {
         if (I->src[s].type == BI_INDEX_NORMAL) {
            vals[s] = st->locs[st_loc(st, I->src[s], 0)];
         } else if (!bi_is_null(I->src[s])) {
            struct chk_const_key key = chk_key_for_operand(I->src[s]);
            vals[s] = chk_const_val(st->snap, &key, false);
         }
      }

      bi_foreach_src(I, s)
         st->locs[st_loc(st, I->dest[0], s)] = vals[s];

      return;
   }

   if (I->op == BI_OPCODE_SPLIT_I32 && I->src[0].type == BI_INDEX_NORMAL) {
      uint32_t vals[BI_MAX_DESTS] = {0};

      bi_foreach_dest(I, d)
         vals[d] = st->locs[st_loc(st, I->src[0], d)];

      bi_foreach_ssa_dest(I, d)
         st->locs[st_loc(st, I->dest[d], 0)] = vals[d];

      return;
   }

   /* 其余的：可重算的常量运算记那一类的值号，别的记 0 */
   struct chk_const_key key;
   uint32_t val = 0;

   if (chk_const_key(I, &key))
      val = chk_const_val(st->snap, &key, false);

   bi_foreach_ssa_dest(I, d) {
      const unsigned n = bi_count_write_registers(I, d);

      for (unsigned c = 0; c < n; ++c)
         st->locs[st_loc(st, I->dest[d], c)] = val;
   }
}

/*
 * 原指令 S 对原变量的作用。只看快照，与现在的程序无关：现在的程序里这条指令
 * 被删掉时（出 SSA 把拷贝并进源的定义），原变量照样得到它的值。
 */
static void
st_apply_original(struct chk_state *st, const struct chk_instr *S)
{
   const struct bi_spill_check *snap = st->snap;
   const uint32_t slot_name = snap->slot_name_base + S->tl_offset / 4;
   uint32_t vals[4];

   switch (S->kind) {
   case CHK_SPILL_STORE:
      for (unsigned w = 0; w < S->tl_words; ++w)
         vals[w] = st->names[chk_name(snap, S->ops[0], w)];

      for (unsigned w = 0; w < S->tl_words; ++w)
         st->names[slot_name + w] = vals[w];

      return;

   case CHK_SPILL_LOAD:
      for (unsigned w = 0; w < S->tl_words; ++w)
         st->names[chk_name(snap, S->ops[0], w)] = st->names[slot_name + w];

      return;

   case CHK_COPY:
      st->names[chk_name(snap, S->ops[0], 0)] =
         st->names[chk_name(snap, S->ops[1], 0)];
      return;

   case CHK_DEFINE:
      if (S->op == BI_OPCODE_PHI)
         return;

      for (unsigned d = 0; d < S->nr_dests; ++d) {
         if (S->ops[d].type != BI_INDEX_NORMAL)
            continue;

         for (unsigned c = 0; c < S->dest_words[d]; ++c)
            st->names[chk_name(snap, S->ops[d], c)] = S->def_val[d] + c;
      }

      return;
   }
}

/* 原指令：核对源，再让原变量与现在的目的位置都得到它的值 */
static void
st_exec_original(struct chk_state *st, const bi_block *block, const bi_instr *I)
{
   const struct bi_spill_check *snap = st->snap;
   const struct chk_instr *S = &snap->instrs[I->check_id];
   uint32_t have[4] = {0};

   if (S->op != I->op || S->nr_dests != I->nr_dests ||
       S->nr_srcs != I->nr_srcs) {
      st_error(st, block, I, "instruction was rewritten", 0, 0, 0, 0);
      return;
   }

   bi_foreach_src(I, s) {
      const bi_index was = S->ops[S->nr_dests + s];

      if (was.type != BI_INDEX_NORMAL) {
         if (chk_index_bits(was) != chk_index_bits(I->src[s]))
            st_error(st, block, I, "non-register source changed", s, 0, 0, 0);
         continue;
      }

      if (I->src[s].type != BI_INDEX_NORMAL) {
         st_error(st, block, I, "source is no longer a register", s, 0, 0, 0);
         continue;
      }

      const unsigned n = bi_count_read_registers(I, s);

      for (unsigned c = 0; c < n; ++c) {
         const uint32_t want = st->names[chk_name(snap, was, c)];
         const uint32_t got = st->locs[st_loc(st, I->src[s], c)];

         if (want != 0 && want != got) {
            st_error(st, block, I, "source does not hold its value", s, c,
                     want, got);
         }

         if (s == 0 && c < ARRAY_SIZE(have))
            have[c] = got;
      }
   }

   /* 取回读的线程栈字要放着原程序里这个字的值 */
   if (S->kind == CHK_SPILL_LOAD) {
      unsigned offset = 0;

      if (!chk_tl_offset(st->ctx, block, I, false, &offset)) {
         st_error(st, block, I, "invalid Valhall TLS spill address", 0, 0, 0,
                  0);
      } else {
         for (unsigned w = 0; w < S->tl_words; ++w) {
            const uint32_t want =
               st->names[snap->slot_name_base + S->tl_offset / 4 + w];

            have[w] = st->locs[st_slot(st, offset, w)];

            if (want != 0 && want != have[w]) {
               st_error(st, block, I, "spill slot does not hold its value", 0,
                        w, want, have[w]);
            }
         }
      }
   }

   st_apply_original(st, S);

   /* 现在的程序这一侧。拷贝搬的是位置上实际的值号 */
   switch (S->kind) {
   case CHK_SPILL_STORE: {
      unsigned offset = 0;

      if (!chk_tl_offset(st->ctx, block, I, true, &offset)) {
         st_error(st, block, I, "invalid Valhall TLS spill address", 0, 0, 0,
                  0);
         return;
      }

      for (unsigned w = 0; w < S->tl_words; ++w)
         st->locs[st_slot(st, offset, w)] = have[w];
      return;
   }

   case CHK_SPILL_LOAD:
   case CHK_COPY:
      if (I->dest[0].type == BI_INDEX_NORMAL) {
         const unsigned n = S->kind == CHK_COPY ? 1 : S->tl_words;

         for (unsigned w = 0; w < n; ++w)
            st->locs[st_loc(st, I->dest[0], w)] = have[w];
      }
      return;

   case CHK_DEFINE:
      bi_foreach_ssa_dest(I, d) {
         for (unsigned c = 0; c < S->dest_words[d]; ++c)
            st->locs[st_loc(st, I->dest[d], c)] = S->def_val[d] + c;
      }
      return;
   }
}

/*
 * 执行一个块。原指令在块里的次序与快照相同，编号连续：现在的程序里遇到编号 k
 * 时，快照里排在它前面、还没有执行的原指令是被删掉了的，先补上它们对原变量
 * 作用。
 */
static void
st_exec_block(struct chk_state *st, bi_block *block)
{
   const struct bi_spill_check *snap = st->snap;
   unsigned next = snap->instr_first[block->index];
   const unsigned end = next + snap->instr_count[block->index];

   bi_foreach_instr_in_block(block, I) {
      if (I->op == BI_OPCODE_PHI)
         continue;

      if (!I->check_id) {
         st_exec_inserted(st, block, I);
         continue;
      }

      if (I->check_id < next || I->check_id >= end) {
         st_error(st, block, I, "instruction moved or reordered", 0, 0, 0, 0);
         continue;
      }

      for (; next < I->check_id; ++next)
         st_apply_original(st, &snap->instrs[next]);

      st_exec_original(st, block, I);
      next++;
   }

   for (; next < end; ++next)
      st_apply_original(st, &snap->instrs[next]);
}

/* phi 的一个操作数所在的位置；常量或 FAU 没有位置，返回 ~0 */
static uint32_t
st_phi_operand_loc(const struct chk_state *st, bi_index idx)
{
   if (idx.memory)
      return st_slot(st, idx.value, 0);

   if (idx.type == BI_INDEX_NORMAL)
      return st_loc(st, idx, 0);

   return ~0u;
}

/*
 * 沿边 pred -> succ：把 pred 出口的状态变成进入 succ 时的状态，写进 names、
 * locs。原程序的 phi 作用在原变量上，现在的程序里的 phi 作用在位置上；各自
 * 同时进行，先全部读、再全部写。
 */
static void
st_edge(struct chk_state *st, bi_block *pred, bi_block *succ, uint32_t *names,
        uint32_t *locs)
{
   struct bi_spill_check *snap = st->snap;
   const unsigned pi = bi_predecessor_index(succ, pred);
   const uint32_t *from_names = st->out_names[pred->index];
   const uint32_t *from_locs = st->out_locs[pred->index];
   const struct chk_phi *phis = &snap->phis[snap->phi_first[succ->index]];
   const unsigned nr_phis = snap->phi_count[succ->index];

   memcpy(names, from_names, sizeof(uint32_t) * snap->nr_names);
   memcpy(locs, from_locs, sizeof(uint32_t) * st->nr_locs);

   for (unsigned j = 0; j < nr_phis; ++j) {
      const uint32_t src = phis[j].src_name[pi];

      names[phis[j].dest_name] = src ? from_names[src] : phis[j].src_const[pi];
   }

   bi_foreach_phi_in_block(succ, I) {
      const uint32_t dest = st_phi_operand_loc(st, I->dest[0]);
      const uint32_t src = st_phi_operand_loc(st, I->src[pi]);

      if (dest == ~0u)
         continue;

      if (src != ~0u) {
         locs[dest] = from_locs[src];
      } else {
         struct chk_const_key key = chk_key_for_operand(I->src[pi]);
         locs[dest] = chk_const_val(snap, &key, false);
      }
   }
}

/* 汇合时"沿各条边的值号"的散列表：键是各边值号的元组，值是代表的原变量 */
struct chk_join_table {
   uint32_t size; /* 2 的幂 */
   uint32_t *rep; /* 0 表示空 */
};

static uint32_t
chk_tuple_hash(uint32_t *const *edges, unsigned nr_edges, uint32_t index)
{
   uint32_t h = 2166136261u;

   for (unsigned e = 0; e < nr_edges; ++e) {
      h ^= edges[e][index];
      h *= 16777619u;
      h ^= h >> 15;
   }

   return h;
}

/*
 * 算块入口的状态，写进 st->names、st->locs。只看已经算过出口状态的前驱：第一
 * 遍到循环头时回边还没有状态，先按其余的边算，回边有了状态之后再重算。
 */
static void
st_enter_block(struct chk_state *st, bi_block *block, void *mem)
{
   struct bi_spill_check *snap = st->snap;
   const unsigned max_edges = bi_num_predecessors(block);
   uint32_t **e_names = ralloc_array(mem, uint32_t *, max_edges + 1);
   uint32_t **e_locs = ralloc_array(mem, uint32_t *, max_edges + 1);
   unsigned nr_edges = 0;

   bi_foreach_predecessor(block, pred) {
      if (!st->out_names[(*pred)->index])
         continue;

      e_names[nr_edges] = ralloc_array(mem, uint32_t, snap->nr_names);
      e_locs[nr_edges] = ralloc_array(mem, uint32_t, st->nr_locs);
      st_edge(st, *pred, block, e_names[nr_edges], e_locs[nr_edges]);
      nr_edges++;
   }

   if (nr_edges == 0) {
      memset(st->names, 0, sizeof(uint32_t) * snap->nr_names);
      memset(st->locs, 0, sizeof(uint32_t) * st->nr_locs);
      return;
   }

   memcpy(st->names, e_names[0], sizeof(uint32_t) * snap->nr_names);
   memcpy(st->locs, e_locs[0], sizeof(uint32_t) * st->nr_locs);

   if (nr_edges == 1)
      return;

   /* 沿各条边值号不全相同的原变量：按元组归类，同一类用最小的名字作代表 */
   struct chk_join_table table = {.size = 64};

   while (table.size < 2 * snap->nr_names)
      table.size *= 2;

   table.rep = rzalloc_array(mem, uint32_t, table.size);

   const uint32_t join_base =
      snap->join_base + block->index * snap->nr_names;

   for (uint32_t n = 1; n < snap->nr_names; ++n) {
      bool same = true;

      for (unsigned e = 1; e < nr_edges; ++e)
         same &= e_names[e][n] == e_names[0][n];

      if (same)
         continue;

      uint32_t h = chk_tuple_hash(e_names, nr_edges, n) & (table.size - 1);

      for (;; h = (h + 1) & (table.size - 1)) {
         const uint32_t rep = table.rep[h];

         if (!rep) {
            table.rep[h] = n;
            st->names[n] = join_base + n;
            break;
         }

         bool equal = true;

         for (unsigned e = 0; e < nr_edges; ++e)
            equal &= e_names[e][rep] == e_names[e][n];

         if (equal) {
            st->names[n] = join_base + rep;
            break;
         }
      }
   }

   for (uint32_t loc = 0; loc < st->nr_locs; ++loc) {
      bool same = true;

      for (unsigned e = 1; e < nr_edges; ++e)
         same &= e_locs[e][loc] == e_locs[0][loc];

      if (same)
         continue;

      uint32_t h = chk_tuple_hash(e_locs, nr_edges, loc) & (table.size - 1);

      st->locs[loc] = 0;

      for (;; h = (h + 1) & (table.size - 1)) {
         const uint32_t rep = table.rep[h];

         if (!rep)
            break;

         bool equal = true;

         for (unsigned e = 0; e < nr_edges; ++e)
            equal &= e_names[e][rep] == e_locs[e][loc];

         if (equal) {
            st->locs[loc] = join_base + rep;
            break;
         }
      }
   }
}

/* 每条原指令在现在的程序里至多出现一次；没有目的的原指令（存、分支等）都有
 * 副作用，不能丢 */
static void
st_check_presence(struct chk_state *st)
{
   uint8_t *seen = calloc(st->snap->nr_instrs + 1, 1);

   bi_foreach_block(st->ctx, block) {
      bi_foreach_instr_in_block(block, I) {
         if (!I->check_id)
            continue;

         if (I->check_id > st->snap->nr_instrs || seen[I->check_id])
            st_error(st, block, I, "instruction duplicated", 0, 0, 0, 0);
         else
            seen[I->check_id] = 1;
      }
   }

   for (unsigned id = 1; id <= st->snap->nr_instrs; ++id) {
      const struct chk_instr *S = &st->snap->instrs[id];

      if (!seen[id] && S->nr_dests == 0 && st->errors++ < 16) {
         fprintf(stderr,
                 "bi_spill_check: stage=%s instruction id=%u op=%u without "
                 "destination was removed\n",
                 st->stage, id, S->op);
      }
   }

   free(seen);
}

/*
 * 核对现在的程序与快照。可以对同一份快照在几个时刻各调一次；快照用完由调用方
 * ralloc_free。stage 只用于报错。通过时返回 true。
 */
bool
bi_spill_check_run(bi_context *ctx, struct bi_spill_check *snap,
                   const char *stage)
{
   struct chk_state st = {.ctx = ctx, .snap = snap, .stage = stage};
   void *mem = ralloc_context(NULL);

   assert(ctx->num_blocks == snap->num_blocks);

   /* 位置：值编号的各分量，然后是溢出用的线程栈字 */
   uint32_t *comps = rzalloc_array(mem, uint32_t, ctx->ssa_alloc + 1);
   unsigned tl_bytes = 0;

   chk_count_components(ctx, comps);
   st.comps = comps;
   st.loc_base = rzalloc_array(mem, uint32_t, ctx->ssa_alloc + 1);

   for (unsigned v = 0; v < ctx->ssa_alloc; ++v) {
      st.loc_base[v] = st.nr_locs;
      st.nr_locs += comps[v];
   }

   bi_foreach_block(ctx, block) {
      bi_foreach_instr_in_block(block, I) {
         bool is_store;
         const unsigned words = chk_spill_access_words(I, &is_store);

         if (words) {
            unsigned off = 0;

            if (chk_tl_offset(ctx, block, I, is_store, &off))
               tl_bytes = MAX2(tl_bytes, off + words * 4);
         }

         if (I->op == BI_OPCODE_PHI) {
            /* 目的或源在线程栈里的 phi 占一个字 */
            if (I->dest[0].memory)
               tl_bytes = MAX2(tl_bytes, I->dest[0].value + 4);

            bi_foreach_src(I, s) {
               if (I->src[s].memory)
                  tl_bytes = MAX2(tl_bytes, I->src[s].value + 4);
            }
         }
      }
   }

   st.slot_base = st.nr_locs;
   st.nr_locs += DIV_ROUND_UP(tl_bytes, 4) + 1;

   st.names = rzalloc_array(mem, uint32_t, snap->nr_names);
   st.locs = rzalloc_array(mem, uint32_t, st.nr_locs);
   st.out_names = rzalloc_array(mem, uint32_t *, ctx->num_blocks);
   st.out_locs = rzalloc_array(mem, uint32_t *, ctx->num_blocks);

   BITSET_WORD *dirty = BITSET_RZALLOC(mem, ctx->num_blocks);
   unsigned *visits = rzalloc_array(mem, unsigned, ctx->num_blocks);
   bool converged = true;

   /* 入口块从空状态开始，其余的块等前驱算出状态后再算。别的没有前驱的块到
    * 不了，不算：把它们当入口会让汇合处多出一条"什么都没有定义"的边 */
   BITSET_SET(dirty, bi_start_block(&ctx->blocks)->index);

   bool progress = true;

   while (progress && converged) {
      progress = false;

      bi_foreach_block(ctx, block) {
         const unsigned b = block->index;

         if (!BITSET_TEST(dirty, b))
            continue;

         BITSET_CLEAR(dirty, b);
         progress = true;

         if (visits[b]++ >= BI_CHECK_MAX_VISITS) {
            converged = false;
            break;
         }

         void *tmp = ralloc_context(mem);

         st_enter_block(&st, block, tmp);
         st_exec_block(&st, block);
         ralloc_free(tmp);

         const size_t names_size = sizeof(uint32_t) * snap->nr_names;
         const size_t locs_size = sizeof(uint32_t) * st.nr_locs;

         if (st.out_names[b] &&
             !memcmp(st.out_names[b], st.names, names_size) &&
             !memcmp(st.out_locs[b], st.locs, locs_size))
            continue;

         if (!st.out_names[b]) {
            st.out_names[b] = ralloc_array(mem, uint32_t, snap->nr_names);
            st.out_locs[b] = ralloc_array(mem, uint32_t, st.nr_locs);
         }

         memcpy(st.out_names[b], st.names, names_size);
         memcpy(st.out_locs[b], st.locs, locs_size);

         bi_foreach_successor(block, succ)
            BITSET_SET(dirty, succ->index);
      }
   }

   /* 状态定下来之后再走一遍，这一遍才报错 */
   st.report = true;

   if (!converged) {
      fprintf(stderr, "bi_spill_check: stage=%s did not converge\n", stage);
      st.errors++;
   }

   st_check_presence(&st);

   bi_foreach_block(ctx, block) {
      if (!converged || !st.out_names[block->index])
         continue;

      void *tmp = ralloc_context(mem);

      st_enter_block(&st, block, tmp);
      st_exec_block(&st, block);
      ralloc_free(tmp);
   }

   if (st.errors) {
      fprintf(stderr, "bi_spill_check: stage=%s errors=%u\n", stage,
              st.errors);
   }

   ralloc_free(mem);
   return st.errors == 0;
}
