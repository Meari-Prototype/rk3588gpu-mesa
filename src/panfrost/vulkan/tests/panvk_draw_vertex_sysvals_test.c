/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 硬件顶点阶段推常量重打包判定的单测（panvk_draw_vertex_sysvals.h）。
 *
 * 绘制准备（panvk_vX_cmd_draw.c 的 cmd_prepare_draw_sysvals）按这两个函数取硬件
 * 顶点阶段读的 sysval 位图，再与脏位图相与。不建设备，只传入位图。
 *
 * 用例：
 *   1. 开发板实测的形状：vkgeom -mesh 的 mesh-tri。网格管线没有顶点着色器，顶点
 *      着色器指针为空；光栅段位图 {0x00000000, 0x0000200c}，脏位图
 *      {0x0ffffe70, 0x00000008}。取出的位图必须是光栅段那一份，结果为"要重打包"。
 *      按顶点着色器取位图时得到空指针，驱动在这里读空指针访问违例。
 *   2. 网格光栅段与脏位图没有交集：结果为"不重打包"（光栅段的推常量另由
 *      prepare_ms 每绘制重打包）。
 *   3. 普通绘制：没有网格着色器，取顶点着色器的位图，按交集判。
 *   4. 网格优先：两者都给出时取光栅段的位图。
 *   5. 两者都没有：按"要重打包"处理，不读位图。
 */
// 文档：VK-CMD-GFX

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "panvk_draw_vertex_sysvals.h"

/* 开发板 MAX_SYSVAL_FAUS 对应的位图是两个 32 位字（转储里 used_sysvals 的类型
 * 是 unsigned int [2]）。 */
#define BOARD_WORDS 2u

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         failures++;                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
      }                                                                        \
   } while (0)

/* 开发板实测（vkgeom -mesh，mesh-tri，第一次绘制）：光栅段读的 sysval、片元着色器
 * 读的 sysval 与这次绘制的脏位图。 */
static const BITSET_WORD board_mesh_rast_used[BOARD_WORDS] = {0x00000000u,
                                                              0x0000200cu};
static const BITSET_WORD board_fs_used[BOARD_WORDS] = {0x80000203u, 0x00000071u};
static const BITSET_WORD board_dirty[BOARD_WORDS] = {0x0ffffe70u, 0x00000008u};

static void
test_board_mesh_tri(void)
{
   const BITSET_WORD *used =
      panvk_draw_vertex_used_sysvals(board_mesh_rast_used, NULL);

   CHECK(used == board_mesh_rast_used,
         "board mesh-tri: the bitmap must come from the mesh rasterization "
         "variant, got %p",
         (const void *)used);
   CHECK(panvk_draw_vertex_push_dirty(used, board_dirty, BOARD_WORDS),
         "board mesh-tri: dirty word 1 0x%08x and used word 1 0x%08x intersect",
         board_dirty[1], board_mesh_rast_used[1]);

   /* 片元着色器一侧的判定照旧，与网格无关：同一份脏位图与片元位图有交集 */
   CHECK(panvk_draw_vertex_push_dirty(board_fs_used, board_dirty, BOARD_WORDS),
         "board mesh-tri: fragment bitmap must intersect the dirty bitmap");
}

static void
test_mesh_no_intersection(void)
{
   const BITSET_WORD dirty[BOARD_WORDS] = {0x0ffffe70u, 0x00000000u};
   const BITSET_WORD *used =
      panvk_draw_vertex_used_sysvals(board_mesh_rast_used, NULL);

   CHECK(!panvk_draw_vertex_push_dirty(used, dirty, BOARD_WORDS),
         "mesh rasterization variant without dirty sysvals must not repack");
}

static void
test_plain_vertex_shader(void)
{
   const BITSET_WORD vs_used[BOARD_WORDS] = {0x00000070u, 0x00000000u};
   const BITSET_WORD dirty_hit[BOARD_WORDS] = {0x00000010u, 0x00000000u};
   const BITSET_WORD dirty_miss[BOARD_WORDS] = {0x00000100u, 0x00000008u};
   const BITSET_WORD *used = panvk_draw_vertex_used_sysvals(NULL, vs_used);

   CHECK(used == vs_used, "plain draw: the bitmap must come from the vertex "
                          "shader");
   CHECK(panvk_draw_vertex_push_dirty(used, dirty_hit, BOARD_WORDS),
         "plain draw: an intersecting dirty bit must repack");
   CHECK(!panvk_draw_vertex_push_dirty(used, dirty_miss, BOARD_WORDS),
         "plain draw: disjoint dirty bits must not repack");
}

static void
test_mesh_first(void)
{
   const BITSET_WORD vs_used[BOARD_WORDS] = {0xffffffffu, 0xffffffffu};

   CHECK(panvk_draw_vertex_used_sysvals(board_mesh_rast_used, vs_used) ==
            board_mesh_rast_used,
         "a bound mesh shader must take precedence over the vertex shader");
}

static void
test_no_stage(void)
{
   const BITSET_WORD *used = panvk_draw_vertex_used_sysvals(NULL, NULL);

   CHECK(used == NULL, "no stage: the bitmap must be NULL");
   CHECK(panvk_draw_vertex_push_dirty(used, board_dirty, BOARD_WORDS),
         "no stage: the decision must repack without reading a bitmap");
}

int
main(void)
{
   test_board_mesh_tri();
   test_mesh_no_intersection();
   test_plain_vertex_shader();
   test_mesh_first();
   test_no_stage();

   printf("RESULT %s (%d failure(s))\n", failures ? "fail" : "pass", failures);
   return failures ? 1 : 0;
}
