/*
 * Copyright (C) 2021 Collabora Ltd.
 * Copyright (C) 2025 Arm Ltd.
 * SPDX-License-Identifier: MIT
 */

#include "bi_builder.h"
#include "va_compiler.h"

/*
 * Bifrost uses split 64-bit addresses, specified as two consecutive sources.
 * Valhall uses contiguous 64-bit addresses, specified as a single source with
 * an aligned register pair. This simple pass inserts moves to lower split
 * 64-bit sources into a collect, ensuring the register constraints will be
 * respected by RA. This could be optimized, but this is deferred for now.
 */

/*
 * 写出这个 SSA 值的指令。表只有 count 项，按进入本趟时的 ssa_alloc 分配；本趟
 * 插入的 COLLECT 与 SPLIT 写出的临时值编号不小于 count，不在表里，返回 NULL。
 */
static bi_instr *
split_producer(bi_instr **lut, unsigned count, bi_index idx)
{
   return idx.value < count ? lut[idx.value] : NULL;
}

static void
lower_split_src(bi_context *ctx, bi_instr *I, unsigned s, bi_instr **lut,
                unsigned count)
{
   /* Skip sources that are already split properly */
   bi_index offset_fau = I->src[s];
   offset_fau.offset++;

   if (I->src[s].type == BI_INDEX_FAU && I->src[s].offset == 0 &&
       bi_is_value_equiv(offset_fau, I->src[s + 1])) {
      return;
   }

   /* Check if the source regs are already coming from a split. */
   bi_index* src_a = &I->src[s];
   bi_index* src_b = &I->src[s + 1];
   if (bi_is_ssa(*src_a) && bi_is_ssa(*src_b)) {
      bi_instr *src_ins_a = split_producer(lut, count, *src_a);
      bi_instr *src_ins_b = split_producer(lut, count, *src_b);
      if (src_ins_a != NULL && src_ins_a->op == BI_OPCODE_SPLIT_I32 &&
          src_ins_a == src_ins_b)
         return;
   }

   /* Allocate temporary before the instruction */
   bi_builder b = bi_init_builder(ctx, bi_before_instr(I));
   bi_index vec = bi_temp(ctx);
   bi_instr *collect = bi_collect_i32_to(&b, vec, 2);
   bi_instr *split = bi_split_i32_to(&b, 2, vec);

   /* Emit collect */
   for (unsigned w = 0; w < 2; ++w) {
      collect->src[w] = I->src[s + w];

      split->dest[w] = bi_temp(ctx);
      I->src[s + w] = split->dest[w];
   }
}

void
va_lower_split_64bit(bi_context *ctx)
{
   unsigned count = ctx->ssa_alloc;
   bi_instr **lut = rzalloc_array(ctx, bi_instr *, count);

   if (!lut)
      return;

   /* Record producers
    *
    * 表按 SSA 值编号取下标，只记 SSA 目的（类型为 BI_INDEX_NORMAL）。分配寄存器
    * 时 SSA 预溢出之后还要再运行一遍本趟，这时溢出进线程栈的 phi 的目的是线程栈
    * 里的字（bi_index_as_mem：类型为 BI_INDEX_FAU、memory 为真、value 是线程
    * 栈里的字节偏移），不是 SSA 值。按字节偏移记表时，偏移不小于 count 就写到
    * 表外，踩坏紧挨着的堆块；偏移小于 count 时又把别的值的写出指令盖成这个 phi。
    * 空目的的编号是 0，同样不记。
    */
   bi_foreach_block(ctx, block) {
      bi_foreach_instr_in_block(block, I) {
         bi_foreach_ssa_dest(I, d) {
            assert(I->dest[d].value < count);
            lut[I->dest[d].value] = I;
         }
      }
   }

   bi_foreach_instr_global(ctx, I) {
      bi_foreach_src(I, s) {
         if (bi_is_null(I->src[s]) || s >= 4)
            continue;

         struct va_src_info info = va_src_info(I->op, s);

         if (info.size == VA_SIZE_64)
            lower_split_src(ctx, I, s, lut, count);
      }
   }

   ralloc_free(lut);
}
