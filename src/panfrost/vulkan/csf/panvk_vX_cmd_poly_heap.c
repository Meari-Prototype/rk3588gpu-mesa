/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：VK-GTS-GEOM
 */

/* csf/panvk_vX_cmd_buffer.c 里的 poly heap 描述符单元（W3-9 第二期）：单元的分配、
 * 首次使用时的清零与 base 补写。CmdExecuteCommands（csf/panvk_vX_cmd_buffer.c）为
 * 次级命令缓冲补发清零时调 panvk_per_arch(cmd_reset_poly_heap_cell)，原型在
 * csf/panvk_cmd_buffer.h。
 *
 * include 照抄 csf/panvk_vX_cmd_buffer.c，去掉它 PAN_WDDM 的一块（一致性判别实验的
 * 开关查询，搬来的代码不用），所以本文件不写平台条件。 */

#include <inttypes.h>
#include <stdio.h>

#include "drm-uapi/panthor_drm.h"

#include "genxml/gen_macros.h"

#include "panvk_buffer.h"
#include "panvk_cmd_alloc.h"
#include "panvk_cmd_buffer.h"
#include "panvk_cmd_desc_state.h"
#include "panvk_cmd_gs.h"
#include "panvk_cmd_pool.h"
#include "panvk_cmd_push_constant.h"
#include "panvk_cmd_tess_chain.h"
#include "panvk_cmd_ts.h"
#include "panvk_cmd_query_ts.h"
#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_instance.h"
#include "panvk_instr.h"
#include "panvk_meta.h"
#include "panvk_physical_device.h"
#include "panvk_poly_heap.h"
#include "panvk_priv_bo.h"
#include "panvk_tls_layout.h"
#include "panvk_tracepoints.h"
#include "panvk_utrace.h"

#include "pan_desc.h"
#include "pan_encoder.h"

#include "pan_props.h"
#include "pan_samples.h"
#include "poly/geometry.h"

#include "util/bitscan.h"
#include "util/log.h"
#include "util/u_atomic.h"
#include "vk_descriptor_update_template.h"
#include "vk_format.h"
#include "vk_synchronization.h"

/* rk3588gpu-win：把一个堆描述符单元的 base 补写成执行队列堆的起点、
 * bottom 清零。内核与参数块引用的都是这个单元（录制期地址已知），执行队列的堆
 * 录制期不知道，base 因此在执行时从子队列上下文取。清零写在使用 heap 的子队列
 * 上（顶点/分块）：几何与细分的计算都在它上面。清零之前不等前面的作业：它只写
 * 单元的 base 与 bottom、不写堆的内容，从堆分块的绘制各自先等再清（调用方的
 * force 语义）。
 */
void
panvk_per_arch(cmd_reset_poly_heap_cell)(struct panvk_cmd_buffer *cmdbuf,
                                         uint64_t cell)
{
   panvk_per_arch(cmd_flush_pending_sync)(cmdbuf,
                                          PANVK_SUBQUEUE_VERTEX_TILER);
   struct cs_builder *b =
      panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_VERTEX_TILER);
   struct cs_index cell_addr = cs_scratch_reg64(b, 0);
   struct cs_index heap_base = cs_scratch_reg64(b, 2);
   struct cs_index zero = cs_scratch_reg32(b, 4);

   cs_move64_to(b, cell_addr, cell);
   cs_load64_to(b, heap_base, cs_subqueue_ctx_reg(b),
                offsetof(struct panvk_cs_subqueue_context, poly_heap_buffer));
   cs_store64(b, heap_base, cell_addr, offsetof(struct poly_heap, base));
   cs_move32_to(b, zero, 0);
   cs_store32(b, zero, cell_addr, offsetof(struct poly_heap, bottom));
   cs_flush_stores(b);
}

uint64_t
panvk_per_arch(cmd_poly_heap_cell)(struct panvk_cmd_buffer *cmdbuf)
{
   if (cmdbuf->state.poly_heap_cell)
      return cmdbuf->state.poly_heap_cell;

   struct pan_ptr mem = panvk_cmd_alloc_dev_mem(cmdbuf, desc,
                                                sizeof(struct poly_heap), 16);
   if (!mem.gpu)
      return 0;

   panvk_poly_heap_cell_init(mem.cpu, PANVK_POLY_HEAP_SIZE);

   cmdbuf->state.poly_heap_cell = mem.gpu;
   return mem.gpu;
}

/* rk3588gpu-win：第一次用到本命令缓冲的堆描述符单元。堆本身
 * 每条 GPU 队列一块（csf/panvk_vX_gpu_queue.c 建队列时分配），命令缓冲引用的是
 * 自己的单元；每个主命令缓冲第一次用到时把单元的 bottom 清零、base 从子队列
 * 上下文补写成执行队列堆的起点，前一次提交的分配不累积到这一次。
 *
 * 次级命令缓冲记录时不发这第一次清零：它可能先于主命令缓冲的其他绘制执行，
 * 清零会抹掉前面已经分出去的块。单元本身照分（内核与参数块引用它的地址，执行期
 * 才填 base），清零由主命令缓冲在执行它之前按这条单元补（CmdExecuteCommands）。
 *
 * force 为真时不管本命令缓冲是否用过都发清零：间接绘制与图元重启的每次绘制
 * 都从堆的起点分块，不清会一次一次累积到 64 MiB。次级命令缓冲里也发；调用方在
 * 它之前已经等过这条命令流上的上一次绘制，清零不会抹掉还在读的块。
 */
VkResult
panvk_per_arch(cmd_init_poly_heap)(struct panvk_cmd_buffer *cmdbuf, bool force)
{
   const bool secondary =
      cmdbuf->vk.level == VK_COMMAND_BUFFER_LEVEL_SECONDARY;
   const struct panvk_poly_heap_init plan = panvk_poly_heap_init_plan(
      cmdbuf->state.uses_poly_heap, force, secondary);

   /* 已经用过 heap，也不必每次清 */
   if (!plan.alloc_cell)
      return VK_SUCCESS;

   /* 次级命令缓冲记录期只推迟清零，单元照分：执行它的主命令缓冲要按这条单元清零与
    * 补写 base，没有单元就无法执行（见 panvk_poly_heap.h） */
   const uint64_t cell = panvk_per_arch(cmd_poly_heap_cell)(cmdbuf);
   if (!cell)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   if (plan.reset_here)
      panvk_per_arch(cmd_reset_poly_heap_cell)(cmdbuf, cell);

   cmdbuf->state.uses_poly_heap = true;

   return VK_SUCCESS;
}
