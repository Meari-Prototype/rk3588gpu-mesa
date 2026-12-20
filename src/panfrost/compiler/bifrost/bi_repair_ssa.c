/*
 * Copyright 2023 Alyssa Rosenzweig
 * Copyright 2023 Valve Corporation
 * Copyright 2022 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */
// 文档：CMP-AI-PERF、CMP-RCL-BPORT

/*
 * Implementation of "Simple and Efficient
 * Construction of Static Single Assignment Form", also by Braun et al.
 * https://link.springer.com/content/pdf/10.1007/978-3-642-37051-9_6.pdf
 */

#include "util/hash_table.h"
#include "util/ralloc.h"
#include "util/u_dynarray.h"
#include "bi_builder.h"
#include "compiler.h"
#include "bi_opcodes.h"

struct repair_block {
   /* For a loop header, whether phis operands have been added */
   bool sealed;

   /* Sparse map: variable name -> bi_index.
    *
    * Definition of a variable at the end of the block.
    */
   struct hash_table_u64 *defs;
};

struct repair_ctx {
   bi_context *shader;

   /* Number of variables */
   unsigned n;

   /* Information on blocks indexed in source order */
   struct repair_block *blocks;
};

static inline struct repair_block *
repair_block(struct repair_ctx *ctx, bi_block *block)
{
   return &ctx->blocks[block->index];
}

static void
record_write(struct repair_ctx *ctx, bi_block *block, unsigned node,
             bi_index val)
{
   assert(node < ctx->n);

   /* The value always gets used as a source, where we don't want the
    * destination "swizzle" and other modifiers that are applied on write.
    */
   val.swizzle = BI_SWIZZLE_H01;
   val.neg = false;
   val.abs = false;

   struct hash_table_u64 *defs = repair_block(ctx, block)->defs;
   _mesa_hash_table_u64_insert(defs, node,
                               ralloc_memdup(defs, &val, sizeof(val)));
}

static void add_phi_operands(struct repair_ctx *ctx, bi_block *block,
                             bi_instr *phi, bi_index node);

/* rk3588gpu-win：把指令的一个源换成值的新名字。新名字指的是整个值，源读的是它的第
 * 几个寄存器（offset）不变；bi_replace_src 只保留修饰位，不保留 offset。
 */
static void
repair_src(bi_instr *I, unsigned s, bi_index val)
{
   val.offset = I->src[s].offset;
   bi_replace_src(I, s, val);
}

static bi_index
resolve_read(struct repair_ctx *ctx, bi_block *block, bi_index node)
{
   struct repair_block *rb = repair_block(ctx, block);

   /* Local value numbering */
   assert(node.type == BI_INDEX_NORMAL);
   bi_index *local = _mesa_hash_table_u64_search(rb->defs, node.value);

   if (local) {
      assert(!bi_is_null(*local));
      return *local;
   }

   /* Global value numbering. readValueRecursive in the paper */
   unsigned nr_preds = bi_num_predecessors(block);
   bi_index val;

   assert(nr_preds > 0);

   /* Loop headers are not in the "sealedBlock" set in the paper. To
    * handle, we insert an incomplete phi to be filled in after the rest of
    * the loop is processed.
    */
   if (block->loop_header && !rb->sealed) {
      val = bi_temp_like(ctx->shader, node);
      bi_builder b = bi_init_builder(ctx->shader, bi_before_block(block));
      bi_instr *phi = bi_phi_to(&b, val, nr_preds);
      phi->shadow = true;

      /* Stash the variable in for an intrusive incompletePhis map */
      phi->index = node.value + 1;
   } else if (nr_preds == 1) {
      /* No phi needed */
      bi_block *pred =
         *util_dynarray_element(&block->predecessors, bi_block *, 0);
      val = resolve_read(ctx, pred, node);
   } else {
      /* Insert phi first to break cycles */
      val = bi_temp_like(ctx->shader, node);
      bi_builder b = bi_init_builder(ctx->shader, bi_before_block(block));
      bi_instr *phi = bi_phi_to(&b, val, nr_preds);
      phi->shadow = true;
      record_write(ctx, block, node.value, val);
      add_phi_operands(ctx, block, phi, node);
   }

   assert(!bi_is_null(val));
   assert(val.swizzle == BI_SWIZZLE_H01);
   record_write(ctx, block, node.value, val);
   return val;
}

static void
add_phi_operands(struct repair_ctx *ctx, bi_block *block, bi_instr *phi,
                 bi_index node)
{
   /* Add phi operands */
   bi_foreach_predecessor(block, pred) {
      unsigned s = bi_predecessor_index(block, *pred);
      phi->src[s] = resolve_read(ctx, *pred, node);
   }
}

static void
seal_block(struct repair_ctx *ctx, bi_block *block)
{
   bi_foreach_phi_in_block(block, phi) {
      /* We use phi->index as a sideband to pass the variable name. */
      if (phi->index) {
         bi_index var = bi_get_index(phi->index - 1);
         var.memory = phi->dest[0].memory;
         add_phi_operands(ctx, block, phi, var);
         phi->index = 0;
      }
   }

   repair_block(ctx, block)->sealed = true;
}

static void
seal_loop_headers(struct repair_ctx *ctx, struct bi_block *exit)
{
   bi_foreach_successor(exit, succ) {
      /* Only loop headers need to be sealed late */
      if (!succ->loop_header)
         continue;

      /* Check if all predecessors have been processed */
      bool any_unprocessed = false;

      bi_foreach_predecessor(succ, P) {
         if ((*P)->index > exit->index) {
            any_unprocessed = true;
            break;
         }
      }

      /* Seal once all predecessors are processed */
      if (!any_unprocessed)
         seal_block(ctx, succ);
   }
}

static void
bi_opt_trivial_phi(bi_context *ctx)
{
   bi_index *remap = calloc(ctx->ssa_alloc, sizeof(*remap));
   for (;;) {
      bool progress = false;
      memset(remap, 0, ctx->ssa_alloc * sizeof(*remap));

      bi_foreach_block(ctx, block) {
         bi_foreach_phi_in_block_safe(block, phi) {
            bi_index same = bi_null();
            bool all_same = true;

            /* rk3588gpu-win：目的在线程栈里的 phi 不是寄存器里的值，它的 value 是
             * 线程栈的字节偏移，不能拿来当值编号查 remap。这样的 phi 留给
             * bi_out_of_ssa 降级。
             */
            if (phi->dest[0].type != BI_INDEX_NORMAL)
               continue;

            bi_foreach_src(phi, s) {
               const bi_index src = phi->src[s];
               /* TODO: Handle cycles faster */
               if (bi_is_ssa(src) && !bi_is_null(remap[src.value])) {
                  all_same = false;
                  break;
               }

               /* Same value or self-reference */
               if (bi_is_equiv(src, same) ||
                   bi_is_equiv(src, phi->dest[0]))
                  continue;

               if (!bi_is_null(same)) {
                  all_same = false;
                  break;
               }

               same = src;
            }

            /* Only optimize trivial phis with normal sources. It is possible
             * to optimize something like `phi #0, #0` but...
             *
             * 1. It would inadvently propagate constants which may be invalid.
             *    Copyprop knows the rules for this, but we don't here.
             *
             * 2. These trivial phis should be optimized at the NIR level. This
             *    pass is just to clean up spilling.
             *
             * So skip them for correctness in case NIR misses something (which
             * can happen depending on pass order).
             */
            if (all_same && same.type == BI_INDEX_NORMAL) {
               remap[phi->dest[0].value] = same;
               bi_remove_instruction(phi);
               progress = true;
            }
         }
      }

      if (!progress)
         break;

      bi_foreach_instr_global(ctx, I) {
         bi_foreach_ssa_src(I, s) {
            if (!bi_is_null(remap[I->src[s].value])) {
               bi_replace_src(I, s, remap[I->src[s].value]);
            }
         }
      }
   }

   free(remap);
}

/* rk3588gpu-win：并查集里 i 所在一组的代表，顺路把路径压短 */
static unsigned
repair_find(unsigned *parent, unsigned i)
{
   while (parent[i] != i) {
      parent[i] = parent[parent[i]];
      i = parent[i];
   }

   return i;
}

/*
 * rk3588gpu-win：把重建时新加的 phi 并掉：phi 的目的与各个源写成同一个名字，phi
 * 删掉。上游把这些 phi 留给出 SSA 去降级，本地不留。
 *
 * 重建之前一个被溢出的值有几处定义（原来的定义与各次取回）。重建给每处定义
 * 了新名字，几处定义汇合的地方加了 phi。并掉这些 phi 之后的结果是：能汇合
 * 到一起的定义共用一个名字，不与别的定义汇合的定义（取回之后在同一段里用完）
 * 各自一个名字。
 *
 * 为什么可以共用：这些 phi 的目的与源都是同一个被溢出的值的定义。溢出之前这
 * 个值在 SSA 里只有一个，任何一点上至多一处定义是"到达这里的定义"，别的定义
 * 此后不再被读，所以这些定义活着的范围互不重叠。共用名字之后每个读得到的是
 * 最近一次写进这个名字的值，也就是到达它的那处定义，与重建之前相同。
 *
 * 为什么不留 phi：出 SSA 把每个 phi 降级成一个新的寄存器与几条拷贝，寄存器
 * 分配不会主动让拷贝的两端用同一个寄存器，逐次溢出又以结点为单位，一个值被
 * 切成"源、phi 寄存器、目的"几个结点之后，每溢出一个结点腾出的寄存器少，轮数
 * 与访存都多。语料上并掉比留着的溢出代价低（读数见设计文档）。
 *
 * 结果不再是严格的 SSA：共用名字的值有几处定义。其后的出 SSA 与寄存器分配
 * 本来就接受这种形态。
 */
static void
repair_coalesce_new_phis(bi_context *ctx)
{
   unsigned *parent = malloc(sizeof(unsigned) * ctx->ssa_alloc);
   bool any = false;

   for (unsigned i = 0; i < ctx->ssa_alloc; ++i)
      parent[i] = i;

   bi_foreach_block(ctx, block) {
      bi_foreach_phi_in_block_safe(block, phi) {
         if (!phi->shadow)
            continue;

         assert(phi->dest[0].type == BI_INDEX_NORMAL);

         const unsigned root = repair_find(parent, phi->dest[0].value);

         bi_foreach_src(phi, s) {
            assert(phi->src[s].type == BI_INDEX_NORMAL);
            parent[repair_find(parent, phi->src[s].value)] = root;
         }

         bi_remove_instruction(phi);
         any = true;
      }
   }

   if (any) {
      bi_foreach_instr_global(ctx, I) {
         bi_foreach_ssa_dest(I, d)
            I->dest[d].value = repair_find(parent, I->dest[d].value);

         bi_foreach_ssa_src(I, s)
            I->src[s].value = repair_find(parent, I->src[s].value);
      }
   }

   free(parent);
}

/*
 * rk3588gpu-win：本地在上游的基础上改了三处，各处有注释：换名字时保留源读的是第几
 * 个寄存器（repair_src）目的在线程栈里的 phi 不参与平凡 phi 的清除；重建时
 * 新加的 phi 并掉（repair_coalesce_new_phis），因此结果里被溢出的值可以有几处
 * 定义。
 */
void
bi_repair_ssa(bi_context *ctx)
{
   struct repair_block *blocks =
      rzalloc_array(NULL, struct repair_block, ctx->num_blocks);

   bi_foreach_block(ctx, block) {
      struct repair_block *rb = &blocks[block->index];
      rb->defs = _mesa_hash_table_u64_create(blocks);
   }

   unsigned n = ctx->ssa_alloc;

   bi_foreach_block(ctx, block) {
      struct repair_ctx rctx = {
         .shader = ctx,
         .n = n,
         .blocks = blocks,
      };

      bi_foreach_instr_in_block(block, I) {
         /* Repair SSA for the instruction */
         if (I->op != BI_OPCODE_PHI) {
            bi_foreach_ssa_src(I, s) {
               assert(I->src[s].value < n);
               repair_src(I, s, resolve_read(&rctx, block, I->src[s]));
            }
         }

         bi_foreach_ssa_dest(I, d) {
            unsigned handle = I->dest[d].value;

            /* Skip phis that we just created when processing loops */
            if (handle >= n) {
               assert(I->op == BI_OPCODE_PHI);
               continue;
            }

            I->dest[d] =
               bi_replace_index(I->dest[d], bi_temp_like(ctx, I->dest[d]));

            record_write(&rctx, block, handle, I->dest[d]);
         }
      }

      seal_loop_headers(&rctx, block);
   }

   bi_foreach_block(ctx, block) {
      bi_foreach_phi_in_block(block, phi) {
         /* The kill bit is invalid (and meaningless) for phis. Liveness
          * analysis does not produce it. However, we're ingesting broken SSA
          * where we can have random kill bits set on phis. Strip them as part
          * of the SSA repair.
          *
          * The register allocator depends on this for correctness.
          */
         phi->dest[0].kill_ssa = false;

         bi_foreach_src(phi, s) {
            phi->src[s].kill_ssa = false;
         }

         /* Skip the phis that we just created. rk3588gpu-win：标记留到
          * repair_coalesce_new_phis 里清 */
         if (phi->shadow)
            continue;

         bi_foreach_ssa_src(phi, s) {
            /* Phis (uniquely) read their sources in their corresponding
             * predecessors, so chain through for that.
             */
            bi_block *read_block =
               *util_dynarray_element(&block->predecessors, bi_block *, s);

            assert(phi->src[s].value < n);

            struct repair_ctx rctx = {
               .shader = ctx,
               .n = n,
               .blocks = blocks,
            };

            repair_src(phi, s, resolve_read(&rctx, read_block, phi->src[s]));
         }
      }
   }

   ralloc_free(blocks);

   bi_opt_trivial_phi(ctx);
   repair_coalesce_new_phis(ctx);
   bi_reindex_ssa(ctx);
}
