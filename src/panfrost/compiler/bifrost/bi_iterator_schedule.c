/*
 * Copyright (C) 2025 Google LLC.
 * SPDX-License-Identifier: MIT
 */

#include "util/u_dynarray.h"
#include "compiler.h"

struct iterator {
   bi_block *block;
   bi_instr *instr;
};

/*
 * counters_only 为真时只认计数：除循环携带的值本身之外没有别的寄存器源（计数 +
 * 立即数或 uniform）。另有寄存器源的指令（累加器 = 比例 × 点积 + 累加器）往后
 * 移时，这些源要一直留到块尾：矩阵乘的点积结果因此要等到循环体末尾才加进累加
 * 器，寄存器需求高出几十个。为假时这两类都移，与上游相同。两种做法在不同的
 * 着色器上各有胜负，由 bi_compile_variant_nir 各编一遍取优。
 */
static bool
phi_src_is_simple_iterator(bi_instr *phi, bi_instr *phi_src, bi_block *block,
                           bool counters_only)
{
   if (phi_src == NULL || block == NULL || phi_src->nr_dests != 1 ||
       phi_src->op == BI_OPCODE_PHI) {
      return false;
   }

   /* 只移纯运算：结果只取决于源的值，往后移到第一条读它的指令之前，任何指令
    * 读到的值都不变。有副作用的指令与发消息的指令（访存、原子操作、纹理、
    * varying、图块）不移：读内存的指令往后移会越过同一个块里的写内存，读到
    * 写之后的内容；原子操作往后移会改变它与其它访存的先后。例如沿链表走的
    * 循环（指针 = 内存[指针]）与比较并交换的重试循环，下一轮的值都由读循环
    * 携带的值的访存得到。其后的 bi_pressure_schedule 按移动之后的次序建依赖，
    * 不会把次序改回来。只读、不会被着色器写的消息（纹理、varying、UBO）本可以
    * 移，为了判据简单一并不移，代价至多是这样的循环多一条拷贝。
    */
   if (bi_side_effects(phi_src) ||
       bi_get_opcode_props(phi_src)->message != BIFROST_MESSAGE_NONE)
      return false;

   bool reads_phi = false;

   bi_foreach_src(phi_src, idx) {
      bi_index src = phi_src->src[idx];

      /* If phi_src uses phi, then phi_src is a simple iterator */
      if (bi_is_equiv(phi->dest[0], src))
         reads_phi = true;
      else if (counters_only && src.type != BI_INDEX_CONSTANT &&
               src.type != BI_INDEX_FAU && src.type != BI_INDEX_NULL)
         return false;
   }

   return reads_phi;
}

static bi_instr *
get_new_iterator_position(bi_block *block, bi_instr *instr)
{
   bi_instr *prev = NULL;
   bi_foreach_instr_in_block_from(block, I, instr) {
      if (bi_is_branch(I))
         return prev;
      bi_foreach_src(I, s) {
         if (bi_is_equiv(instr->dest[0], I->src[s]))
            return prev;
      }
      prev = I;
   }
   return prev;
}

/* Try to move iterator as close to the end of the block as possible. The goal
 * is to avoid the iterator being used after being updated, to prevent the need
 * for an extra move instruction.
 *
 * Example:
 *   1 = PHI <>, 2
 *   ...
 *   2 = IADD_IMM.i32 1, index:1
 *   3 = ICMP_OR.u32.ge.m1 1, ...
 *
 * Without this pass, after register allocation it can lead to:
 *   r1 = IADD_IMM.i32 r0, index:1
 *   r2 = ICMP_OR.u32.ge.m1 r0, ...
 *   r0 = MOV.i32 r1
 *
 * With this pass, we can get:
 *   r1 = ICMP_OR.u32.ge.m1 r0, ...
 *   r0 = IADD_IMM.i32 r0, index:1
 *
 */
void
bi_iterator_schedule(bi_context *ctx, bool counters_only)
{
   bi_instr **bi_index_to_instr = calloc(ctx->ssa_alloc, sizeof(bi_instr *));
   bi_block **bi_index_to_block = calloc(ctx->ssa_alloc, sizeof(bi_block *));
   bi_foreach_block(ctx, block) {
      bi_foreach_instr_in_block(block, instr) {
         bi_foreach_ssa_dest(instr, idx) {
            uint32_t value = instr->dest[idx].value;
            bi_index_to_instr[value] = instr;
            bi_index_to_block[value] = block;
         }
      }
   }

   struct util_dynarray iterators = UTIL_DYNARRAY_INIT;
   bi_foreach_instr_global(ctx, phi) {
      if (phi->op != BI_OPCODE_PHI || phi->nr_dests != 1)
         continue;

      bi_foreach_ssa_src(phi, phi_src_idx) {
         uint32_t value = phi->src[phi_src_idx].value;
         struct iterator iterator = {.instr = bi_index_to_instr[value],
                                 .block = bi_index_to_block[value]};
         if (!phi_src_is_simple_iterator(phi, iterator.instr, iterator.block,
                                         counters_only))
            continue;
         util_dynarray_append(&iterators, iterator);
      }
   }

   util_dynarray_foreach(&iterators, struct iterator, iterator)
   {
      bi_instr *instr = iterator->instr;
      bi_instr *prev = get_new_iterator_position(iterator->block, instr);
      if (prev == NULL || prev == instr)
         continue;
      bi_remove_instruction(instr);
      list_add(&instr->link, &prev->link);
   }
   util_dynarray_fini(&iterators);

   free(bi_index_to_instr);
   free(bi_index_to_block);
}
