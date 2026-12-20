/*
 * Copyright 2024 Valve Corporation
 * SPDX-License-Identifier: MIT
 */
// 文档：CMP-AI-PERF

#include <stdlib.h>
#include "compiler.h"

void
bi_reindex_ssa(bi_context *ctx)
{
   unsigned *remap = calloc(ctx->ssa_alloc, sizeof(*remap));

   ctx->ssa_alloc = 0;

   /* rk3588gpu-win：输入里一个值可以有几处定义（bi_repair_ssa 并掉新加的 phi 之后
    * 被溢出的值如此），同一个值只编一次号。remap 里存的是新编号加 1，0 表示
    * 还没有编号。
    */
   bi_foreach_instr_global(ctx, I) {
      bi_foreach_ssa_dest(I, d) {
         if (!remap[I->dest[d].value])
            remap[I->dest[d].value] = ++ctx->ssa_alloc;

         I->dest[d].value = remap[I->dest[d].value] - 1;
      }
   }

   bi_foreach_instr_global(ctx, I) {
      bi_foreach_ssa_src(I, s) {
         I->src[s].value = remap[I->src[s].value] - 1;
      }
   }

   free(remap);
}
