/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * poly heap 描述符单元的分发与清零的主机单测（csf/panvk_poly_heap.h）。
 *
 * 现场：dEQP-VK.transform_feedback.primitives_generated_query.concurrent.
 * pgq_secondary_cmd_buffers.*.draw 40 条在开发板上 vkEndCommandBuffer 返回
 * VK_ERROR_OUT_OF_DEVICE_MEMORY（同一组的 .indirect 40 条全过）。次级命令缓冲里录制
 * 一笔要走几何链的直接绘制时，驱动只把"用过 heap"记下来，没有分单元；主命令缓冲执行
 * 这条次级时没有地址可清，就记了一次内存不足。
 *
 * 本文件按驱动两步的状态机核对（不建设备、不发命令）：
 *   1. panvk_poly_heap_init_plan：首次用到 heap、force 的每次绘制、已用过的绘制，
 *      主命令缓冲与次级命令缓冲各要做什么；凡是走到堆上就必须分单元；
 *   2. 按驱动的字段（uses_poly_heap、poly_heap_cell）走一遍"次级录制 → 主命令缓冲
 *      执行"，核对不报错、清零落在次级的单元上；
 *   3. 单元真的分不到时仍然报 VK_ERROR_OUT_OF_DEVICE_MEMORY（这一层是真用尽）；
 *   4. panvk_poly_heap_exec_plan：次级没留下单元时改按主命令缓冲的单元清，录制继续。
 */
// 文档：VK-GTS-GEOM

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "csf/panvk_poly_heap.h"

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

/* 录制期分到的单元地址（开发板上是命令缓冲内存里的一段，这里只要非 0）。 */
#define SECONDARY_CELL 0x1f00000100ull
#define PRIMARY_CELL   0x1f00020000ull

/* 驱动里与本单有关的两项状态：csf/panvk_cmd_buffer.h 的 uses_poly_heap 与
 * poly_heap_cell。 */
struct heap_model {
   bool uses;
   uint64_t cell;
   /* 这一次分单元成不成（命令缓冲内存分尽时不成）。 */
   bool alloc_ok;
   /* 录制期记下的错误码，0 表示没有。 */
   int error;
   /* 主命令缓冲执行次级时清了哪条单元，0 表示没清。 */
   uint64_t reset_cell;
};

/* panvk_vX_cmd_buffer.c 的 cmd_init_poly_heap：按 plan 分单元、按 plan 决定在哪儿清。 */
static void
model_record_draw(struct heap_model *m, bool force, bool secondary)
{
   const struct panvk_poly_heap_init plan =
      panvk_poly_heap_init_plan(m->uses, force, secondary);

   if (!plan.alloc_cell)
      return;

   if (!m->alloc_ok) {
      m->error = -1; /* VK_ERROR_OUT_OF_DEVICE_MEMORY，见下面的用例 */
      return;
   }

   m->cell = secondary ? SECONDARY_CELL : PRIMARY_CELL;
   m->uses = true;
   /* 次级里的就地清零不在本模型里看：那一支只影响命令流，不影响状态 */
}

/* panvk_vX_cmd_buffer.c 的 CmdExecuteCommands：按 plan 清次级或主命令缓冲的单元。 */
static void
model_execute_secondary(struct heap_model *primary, const struct heap_model *sec)
{
   const enum panvk_poly_heap_exec exec =
      panvk_poly_heap_exec_plan(sec->uses, sec->cell);

   if (exec == PANVK_POLY_HEAP_EXEC_SKIP)
      return;

   if (exec == PANVK_POLY_HEAP_EXEC_PRIMARY_CELL) {
      /* 主命令缓冲补一条自己的单元 */
      if (!primary->alloc_ok) {
         primary->error = -1;
         return;
      }

      primary->cell = PRIMARY_CELL;
   }

   primary->reset_cell =
      exec == PANVK_POLY_HEAP_EXEC_SECONDARY_CELL ? sec->cell : primary->cell;
}

/* 首次用到 heap 的判定：主命令缓冲与次级命令缓冲、force 的每次绘制与已用过的绘制。 */
static void
test_init_plan(void)
{
   /* 主命令缓冲：首次用到时分单元并就地清；第二次不再动。 */
   struct panvk_poly_heap_init p = panvk_poly_heap_init_plan(false, false, false);
   CHECK(p.alloc_cell && p.reset_here,
         "primary first use: alloc %d reset %d", p.alloc_cell, p.reset_here);

   p = panvk_poly_heap_init_plan(true, false, false);
   CHECK(!p.alloc_cell && !p.reset_here, "primary repeat: alloc %d reset %d",
         p.alloc_cell, p.reset_here);

   /* 次级命令缓冲：首次用到时要分单元（地址在执行前就定下来），清零交给主命令缓冲。 */
   p = panvk_poly_heap_init_plan(false, false, true);
   CHECK(p.alloc_cell && !p.reset_here,
         "secondary first use: alloc %d reset %d", p.alloc_cell, p.reset_here);

   p = panvk_poly_heap_init_plan(true, false, true);
   CHECK(!p.alloc_cell && !p.reset_here, "secondary repeat: alloc %d reset %d",
         p.alloc_cell, p.reset_here);

   /* force（间接绘制与图元重启的每一次绘制）在两边都分单元并就地清。 */
   p = panvk_poly_heap_init_plan(false, true, false);
   CHECK(p.alloc_cell && p.reset_here, "primary forced: alloc %d reset %d",
         p.alloc_cell, p.reset_here);

   p = panvk_poly_heap_init_plan(true, true, false);
   CHECK(p.alloc_cell && p.reset_here, "primary forced repeat: alloc %d reset %d",
         p.alloc_cell, p.reset_here);

   p = panvk_poly_heap_init_plan(false, true, true);
   CHECK(p.alloc_cell && p.reset_here, "secondary forced: alloc %d reset %d",
         p.alloc_cell, p.reset_here);

   p = panvk_poly_heap_init_plan(true, true, true);
   CHECK(p.alloc_cell && p.reset_here, "secondary forced repeat: alloc %d reset %d",
         p.alloc_cell, p.reset_here);

   /* 8 种组合的合取：凡是走到堆上就分单元，只有非 force 的次级不在自己这里清。 */
   for (unsigned used = 0; used < 2; used++) {
      for (unsigned force = 0; force < 2; force++) {
         for (unsigned sec = 0; sec < 2; sec++) {
            p = panvk_poly_heap_init_plan(used, force, sec);
            const bool reaches_heap = force || !used;

            CHECK(p.alloc_cell == reaches_heap,
                  "used %u force %u secondary %u: alloc_cell %d", used, force,
                  sec, p.alloc_cell);
            CHECK(p.reset_here == (reaches_heap && (force || !sec)),
                  "used %u force %u secondary %u: reset_here %d", used, force,
                  sec, p.reset_here);
         }
      }
   }
}

/* 一致性测试的形状：次级命令缓冲里一笔直接绘制（图元生成查询在渲染通道里开关，
 * 应用带几何着色器，走几何链的首次用堆），主命令缓冲执行它后结束录制。 */
static void
test_secondary_direct_draw(void)
{
   struct heap_model secondary = {.alloc_ok = true};
   struct heap_model primary = {.alloc_ok = true};

   /* 次级里 vkCmdBeginQuery / vkCmdDraw / vkCmdEndQuery：直接绘制，force 为假 */
   model_record_draw(&secondary, false, true);

   CHECK(secondary.uses, "secondary recorded a heap user but uses_poly_heap is %d",
         secondary.uses);
   CHECK(secondary.cell != 0,
         "secondary uses the heap but left no cell: the primary has no address "
         "to reset");
   CHECK(secondary.error == 0, "recording the secondary reported %d",
         secondary.error);

   /* 主命令缓冲 vkCmdExecuteCommands：补清零 */
   model_execute_secondary(&primary, &secondary);

   CHECK(primary.error == 0,
         "vkEndCommandBuffer would return VK_ERROR_OUT_OF_DEVICE_MEMORY");
   CHECK(primary.reset_cell == SECONDARY_CELL,
         "the primary reset cell 0x%llx, expected the secondary's 0x%llx",
         (unsigned long long)primary.reset_cell,
         (unsigned long long)SECONDARY_CELL);

   /* 次级里再画一笔：不再分单元、不再清（次级自己不清，主命令缓冲每次执行前清一次） */
   model_record_draw(&secondary, false, true);
   CHECK(secondary.cell == SECONDARY_CELL && secondary.error == 0,
         "the second draw reallocated the cell 0x%llx (error %d)",
         (unsigned long long)secondary.cell, secondary.error);
}

/* 次级命令缓冲里的间接绘制：force 为真，每次绘制都清，单元在第一次就分到。 */
static void
test_secondary_indirect_draw(void)
{
   struct heap_model secondary = {.alloc_ok = true};
   struct heap_model primary = {.alloc_ok = true};

   model_record_draw(&secondary, true, true);
   model_record_draw(&secondary, true, true);

   CHECK(secondary.uses && secondary.cell == SECONDARY_CELL && !secondary.error,
         "secondary indirect: uses %d cell 0x%llx error %d", secondary.uses,
         (unsigned long long)secondary.cell, secondary.error);

   model_execute_secondary(&primary, &secondary);

   /* 间接绘制这一组在开发板上本来就能过：主命令缓冲照样按次级的单元补一次 */
   CHECK(primary.error == 0 && primary.reset_cell == SECONDARY_CELL,
         "primary after indirect: error %d cell 0x%llx", primary.error,
         (unsigned long long)primary.reset_cell);
}

/* 主命令缓冲里的同一笔绘制（没有次级）：首次用到时自己清。 */
static void
test_primary_direct_draw(void)
{
   struct heap_model primary = {.alloc_ok = true};

   model_record_draw(&primary, false, false);

   CHECK(primary.uses && primary.cell == PRIMARY_CELL && !primary.error,
         "primary direct: uses %d cell 0x%llx error %d", primary.uses,
         (unsigned long long)primary.cell, primary.error);
}

/* 单元真的分不到（命令缓冲内存分尽）：仍然报内存不足，这是本单之外的真原因。 */
static void
test_allocation_failure(void)
{
   struct heap_model secondary = {.alloc_ok = false};

   model_record_draw(&secondary, false, true);

   CHECK(secondary.error != 0,
         "a failed cell allocation must still report out of device memory");
   CHECK(!secondary.uses, "a failed allocation must not mark the heap as used");
}

/* 次级没留下单元（记录中断）：改按主命令缓冲的单元清，录制继续，不报内存不足。 */
static void
test_exec_without_cell(void)
{
   struct heap_model primary = {.alloc_ok = true};
   struct heap_model secondary = {.uses = true, .cell = 0, .alloc_ok = true};

   model_execute_secondary(&primary, &secondary);

   CHECK(primary.error == 0,
         "a secondary without a cell must not fail the primary recording");
   CHECK(primary.reset_cell == PRIMARY_CELL,
         "the primary reset cell 0x%llx, expected its own 0x%llx",
         (unsigned long long)primary.reset_cell,
         (unsigned long long)PRIMARY_CELL);

   /* 次级根本没用过堆时一条清零也不发 */
   struct heap_model unused = {.uses = false, .cell = 0, .alloc_ok = true};

   model_execute_secondary(&primary, &unused);
   CHECK(primary.reset_cell == PRIMARY_CELL,
         "a secondary that never used the heap emitted a reset");

   /* 两种 plan 的直接核对 */
   CHECK(panvk_poly_heap_exec_plan(false, 0) == PANVK_POLY_HEAP_EXEC_SKIP,
         "exec plan for an unused secondary");
   CHECK(panvk_poly_heap_exec_plan(true, SECONDARY_CELL) ==
            PANVK_POLY_HEAP_EXEC_SECONDARY_CELL,
         "exec plan for a secondary with a cell");
   CHECK(panvk_poly_heap_exec_plan(true, 0) == PANVK_POLY_HEAP_EXEC_PRIMARY_CELL,
         "exec plan for a secondary without a cell");

   /* 主命令缓冲连自己的单元也分不到：这才是真的命令缓冲内存分尽 */
   struct heap_model tight = {.alloc_ok = false};

   model_execute_secondary(&tight, &secondary);
   CHECK(tight.error != 0,
         "a primary that cannot allocate its own cell must still report out of "
         "device memory");
}

int
main(void)
{
   test_init_plan();
   fflush(stdout);
   test_secondary_direct_draw();
   fflush(stdout);
   test_secondary_indirect_draw();
   fflush(stdout);
   test_primary_direct_draw();
   fflush(stdout);
   test_allocation_failure();
   fflush(stdout);
   test_exec_without_cell();
   fflush(stdout);

   printf("RESULT %s (%d failure(s))\n", failures ? "fail" : "pass", failures);
   return failures ? 1 : 0;
}
