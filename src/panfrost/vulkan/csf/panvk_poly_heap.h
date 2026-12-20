/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * poly heap 描述符单元的分配与清零：本命令缓冲首次用到 heap 时要做什么，以及主命令
 * 缓冲执行次级命令缓冲时按哪条单元补清零。两个判定都是纯函数，不碰设备，主机单测
 * （tests/panvk_poly_heap_test.c）直接调。
 *
 * 单元本身、heap 的生命周期与"先等再清"的顺序见
 * docs\vulkan\gs-tess-so\geometry\design.md 的 heap 一节。
 */
// 文档：VK-GTS-GEOM

#ifndef PANVK_POLY_HEAP_H
#define PANVK_POLY_HEAP_H

#include <stdbool.h>
#include <stdint.h>

/* 本命令缓冲首次用到 heap（或 force 为真的每一次绘制）时要做的事。
 *
 * alloc_cell 在上面两种情形下恒为真：单元是 CPU 填的 struct poly_heap，内核与参数块
 * 引用它的地址，所以地址要在录制期定下来——主命令缓冲补清零时按它写。次级命令缓冲
 * 也只推迟清零、不推迟分单元：留下"用过 heap 却没有单元"的状态，执行它的主命令缓冲
 * 就没有地址可清。
 *
 * reset_here 为假时清零由主命令缓冲在执行这条次级命令缓冲之前补
 * （panvk_vX_cmd_buffer.c 的 CmdExecuteCommands）：次级可能排在主命令缓冲的其他绘制
 * 之前执行，在它记录的位置清零会抹掉已经分出去的块。force 为真时次级里也要就地清，
 * 调用方已经先等过这条命令流上的上一次绘制。 */
struct panvk_poly_heap_init {
   bool alloc_cell;
   bool reset_here;
};

static inline struct panvk_poly_heap_init
panvk_poly_heap_init_plan(bool already_used, bool force, bool secondary)
{
   if (!force && already_used)
      return (struct panvk_poly_heap_init){.alloc_cell = false,
                                           .reset_here = false};

   return (struct panvk_poly_heap_init){
      .alloc_cell = true,
      .reset_here = !secondary || force,
   };
}

/* 主命令缓冲执行一条次级命令缓冲之前的那次清零按哪条单元发。 */
enum panvk_poly_heap_exec {
   /* 次级没用过 heap：不清。 */
   PANVK_POLY_HEAP_EXEC_SKIP = 0,
   /* 按次级自己的单元清：常态。 */
   PANVK_POLY_HEAP_EXEC_SECONDARY_CELL,
   /* 次级没留下单元：用主命令缓冲自己的单元清。次级的命令流只在数量在 GPU 上的
    * 绘制（间接、图元重启、细分）里引用单元地址，那些路径记录期已经分好，因此剩下
    * 的这条只能来自记录中断（命令缓冲内存分尽），补一条单元就能让这一次执行照常。 */
   PANVK_POLY_HEAP_EXEC_PRIMARY_CELL,
};

static inline enum panvk_poly_heap_exec
panvk_poly_heap_exec_plan(bool secondary_uses_heap, uint64_t secondary_cell)
{
   if (!secondary_uses_heap)
      return PANVK_POLY_HEAP_EXEC_SKIP;

   return secondary_cell ? PANVK_POLY_HEAP_EXEC_SECONDARY_CELL
                         : PANVK_POLY_HEAP_EXEC_PRIMARY_CELL;
}

#endif /* PANVK_POLY_HEAP_H */
