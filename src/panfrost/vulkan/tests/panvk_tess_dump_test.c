/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 细分器输出快照（panvk_tess_dump.h）的主机单测。
 *
 * 输入有两类：
 *   - 参照快照：src/poly/cl/tessellator.h 的细分器在 CPU 上按 vkgeom 的
 *     tess-domain-tri（三角形域、等距间隔、外层与内层级别都是 4、1 个补丁）得出
 *     的索引缓冲与域点，heap 布局与 GPU 上相同（前缀和先分 72 个索引，细分器再分
 *     19 个域点，坐标分配表是 36）。开发板快照与它逐字比对。
 *   - 开发板实测：四边形域该次绘制的页错误地址 0x9FB311100、poly heap 起点
 *     0x1FB400000、heap 描述符地址 0x1FFFE2220，两种域各自的坐标分配表与
 *     poly_tess_params 地址。页错误地址能由两种坏值得出（分配表里是描述符地址的
 *     低 32 位；或索引是 0x10000、补丁号 8 越过分配表读到参数缓冲的第一个字），
 *     单测核对快照能把两种都解读到这个地址。
 *   - 开发板实测的坏输出：三角形域那一次细分器读错外环上下文，索引与外环域点
 *     与参照不同，单测用这份输出核对解读的补丁号与坏掉的范围。
 * 不建设备，不发命令。
 */
// 文档：VK-GTS-TESS

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "panvk_tess_dump.h"

#include "poly/geometry.h"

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

/* 开发板实测：poly heap 起点、heap 描述符地址（RK_VK_TESS_DIAG=1 的 tess diag
 * 行），四边形域该次绘制的页错误地址（内核日志，读，exception 0xc1） */
#define BOARD_HEAP_BASE 0x1FB400000ull
#define BOARD_HEAP_DESC 0x1FFFE2220ull
#define BOARD_FAULT     0x9FB311100ull

/* 三角形域级别 4 的参照：72 个索引（heap 字 0～71），19 个域点从元素 36 起
 * （heap 字 72～109），heap 用到 448 字节。由 CPU 上编译的 src/poly 细分器生成 */
#define TRI_INDICES      72u
#define TRI_COORD_ALLOC  36u
#define TRI_HEAP_BOTTOM  448u
static const uint32_t tri_heap[] = {
   0x00000000, 0x00000001, 0x0000000c, 0x0000000c, 0x00000001, 0x0000000d,
   0x00000001, 0x00000002, 0x0000000d, 0x00000002, 0x00000003, 0x0000000d,
   0x0000000d, 0x00000003, 0x0000000e, 0x00000003, 0x00000004, 0x0000000e,
   0x00000004, 0x00000005, 0x0000000e, 0x0000000e, 0x00000005, 0x0000000f,
   0x00000005, 0x00000006, 0x0000000f, 0x00000006, 0x00000007, 0x0000000f,
   0x0000000f, 0x00000007, 0x00000010, 0x00000007, 0x00000008, 0x00000010,
   0x00000008, 0x00000009, 0x00000010, 0x00000010, 0x00000009, 0x00000011,
   0x00000009, 0x0000000a, 0x00000011, 0x0000000a, 0x0000000b, 0x00000011,
   0x00000011, 0x0000000b, 0x0000000c, 0x0000000b, 0x00000000, 0x0000000c,
   0x0000000c, 0x0000000d, 0x00000012, 0x0000000d, 0x0000000e, 0x00000012,
   0x0000000e, 0x0000000f, 0x00000012, 0x0000000f, 0x00000010, 0x00000012,
   0x00000010, 0x00000011, 0x00000012, 0x00000011, 0x0000000c, 0x00000012,
   /* 域点 (u, v)，16.16 定点 */
   0x00000000, 0x00010000, 0x00000000, 0x0000c000, 0x00000000, 0x00008000,
   0x00000000, 0x00004000, 0x00000000, 0x00000000, 0x00004000, 0x00000000,
   0x00008000, 0x00000000, 0x0000c000, 0x00000000, 0x00010000, 0x00000000,
   0x0000c000, 0x00004000, 0x00008000, 0x00008000, 0x00004000, 0x0000c000,
   0x00002aab, 0x0000aaaa, 0x00002aab, 0x00006aaa, 0x00002aaa, 0x00002aab,
   0x00006aaa, 0x00002aab, 0x0000aaaa, 0x00002aab, 0x00006aaa, 0x00006aab,
   0x00005555, 0x00005555,
};

static uint32_t snap[PANVK_TESS_DUMP_WORDS];

/* 开发板实测（RK_VK_TESS_DIAG=1 的 tess diag 行）：三角形域那笔的坐标分配表在
 * 0x1FB3F0078、poly_tess_params 在 0x1FB3F0098；四边形域各笔的坐标分配表在
 * 0x1FB3F0098、poly_tess_params 在 0x1FB3F00B8。分配表到输出绘制参数末尾都是
 * 7 个字（分配表 1、计数 1、输出绘制参数 5） */
#define TRI_COORD_ALLOCS_VA  0x1FB3F0078ull
#define TRI_PARAMS_VA        0x1FB3F0098ull
#define QUAD_COORD_ALLOCS_VA 0x1FB3F0098ull
#define QUAD_PARAMS_VA       0x1FB3F00B8ull
#define BOARD_COORD_WORDS    7u

/* 按命令流的拷法拼一份快照：先全部预填，再写各段。分配表拷 7 个字：表本身、
 * 计数、输出绘制参数；poly_tess_params 只填 heap 字段（描述符地址） */
static struct panvk_tess_dump_rec
build_snapshot(uint64_t coord_allocs_va, uint64_t params_va,
               uint32_t coord_alloc, uint32_t first_index)
{
   for (uint32_t i = 0; i < PANVK_TESS_DUMP_WORDS; i++)
      snap[i] = PANVK_TESS_DUMP_UNWRITTEN;

   snap[PANVK_TESS_DUMP_HEAP_DESC + 0] = (uint32_t)BOARD_HEAP_BASE;
   snap[PANVK_TESS_DUMP_HEAP_DESC + 1] = (uint32_t)(BOARD_HEAP_BASE >> 32);
   snap[PANVK_TESS_DUMP_HEAP_DESC + 2] = TRI_HEAP_BOTTOM;
   snap[PANVK_TESS_DUMP_HEAP_DESC + 3] = 64u << 20;

   const uint32_t draw[5] = {TRI_INDICES, 1, first_index, 0, 0};
   memcpy(&snap[PANVK_TESS_DUMP_OUT_DRAW], draw, sizeof(draw));

   snap[PANVK_TESS_DUMP_COUNTS] = TRI_INDICES;

   snap[PANVK_TESS_DUMP_COORD_ALLOCS + 0] = coord_alloc;
   snap[PANVK_TESS_DUMP_COORD_ALLOCS + 1] = TRI_INDICES;
   memcpy(&snap[PANVK_TESS_DUMP_COORD_ALLOCS + 2], draw, sizeof(draw));

   memset(&snap[PANVK_TESS_DUMP_PARAMS], 0,
          PANVK_TESS_DUMP_PARAMS_WORDS * sizeof(uint32_t));
   snap[PANVK_TESS_DUMP_PARAMS + 0] = (uint32_t)BOARD_HEAP_DESC;
   snap[PANVK_TESS_DUMP_PARAMS + 1] = (uint32_t)(BOARD_HEAP_DESC >> 32);

   memset(&snap[PANVK_TESS_DUMP_HEAP], 0,
          PANVK_TESS_DUMP_HEAP_WORDS * sizeof(uint32_t));
   memcpy(&snap[PANVK_TESS_DUMP_HEAP], tri_heap, sizeof(tri_heap));

   return (struct panvk_tess_dump_rec){
      .cpu = snap,
      .coord_allocs = coord_allocs_va,
      .params = params_va,
      .coord_words = BOARD_COORD_WORDS,
      .seq = 1,
      .nr_patches = 1,
   };
}

/* 布局：段不重叠；整块的字节偏移放得进命令流 LOAD_MULTIPLE/STORE_MULTIPLE 的
 * 16 位有符号偏移 */
static void
test_layout(void)
{
   CHECK(PANVK_TESS_DUMP_OUT_DRAW >= PANVK_TESS_DUMP_HEAP_DESC + 4,
         "heap descriptor overlaps the output draw");
   CHECK(PANVK_TESS_DUMP_COUNTS >= PANVK_TESS_DUMP_OUT_DRAW + 5,
         "output draw overlaps the counts");
   CHECK(PANVK_TESS_DUMP_COORD_ALLOCS >=
            PANVK_TESS_DUMP_COUNTS + PANVK_TESS_DUMP_PATCHES,
         "counts overlap the coordinate allocations");
   CHECK(PANVK_TESS_DUMP_PARAMS >=
            PANVK_TESS_DUMP_COORD_ALLOCS + PANVK_TESS_DUMP_PATCHES,
         "coordinate allocations overlap poly_tess_params");
   CHECK(PANVK_TESS_DUMP_HEAP >=
            PANVK_TESS_DUMP_PARAMS + PANVK_TESS_DUMP_PARAMS_WORDS,
         "poly_tess_params overlaps the heap words");
   CHECK(PANVK_TESS_DUMP_WORDS * 4 <= 32767, "snapshot of %u bytes",
         PANVK_TESS_DUMP_WORDS * 4);
   CHECK(sizeof(tri_heap) == TRI_HEAP_BOTTOM - 8,
         "reference heap is %zu bytes", sizeof(tri_heap));
   /* 开发板分配表到输出绘制参数末尾的字数 */
   CHECK((TRI_PARAMS_VA - 4 - TRI_COORD_ALLOCS_VA) / 4 == BOARD_COORD_WORDS,
         "triangle layout");
   CHECK((QUAD_PARAMS_VA - 4 - QUAD_COORD_ALLOCS_VA) / 4 == BOARD_COORD_WORDS,
         "quad layout");
}

/* 域点地址：开发板页错误的地址倒推回分配表的值，正是 heap 描述符地址的低
 * 32 位 */
static void
test_coord_addr(void)
{
   uint64_t addr =
      panvk_tess_coord_addr(BOARD_HEAP_BASE, (uint32_t)BOARD_HEAP_DESC, 0);

   CHECK(addr == BOARD_FAULT, "coordinate address 0x%" PRIx64 ", want 0x%"
         PRIx64, addr, BOARD_FAULT);

   /* 正常值：三角形域最后一个域点 */
   addr = panvk_tess_coord_addr(BOARD_HEAP_BASE, TRI_COORD_ALLOC, 18);
   CHECK(addr == BOARD_HEAP_BASE + (36 + 18) * 8, "coordinate address 0x%"
         PRIx64, addr);

   /* 下标在 32 位里相加后绕回 */
   addr = panvk_tess_coord_addr(BOARD_HEAP_BASE, 0xFFFFFFFFu, 1);
   CHECK(addr == BOARD_HEAP_BASE, "wrapped coordinate address 0x%" PRIx64,
         addr);
}

/* 参照快照逐个索引解读：补丁号 0、域点都在快照里，坐标与参照相同 */
static void
test_reference(void)
{
   struct panvk_tess_dump_rec rec =
      build_snapshot(TRI_COORD_ALLOCS_VA, TRI_PARAMS_VA, TRI_COORD_ALLOC, 0);

   CHECK(panvk_tess_dump_unwritten(snap, PANVK_TESS_DUMP_HEAP_DESC, 9) == 0,
         "header has unwritten words");

   for (uint32_t i = 0; i < TRI_INDICES; i++) {
      struct panvk_tess_dump_vertex v;

      CHECK(panvk_tess_dump_vertex(&rec, i, &v), "index %u not in snapshot",
            i);
      CHECK(v.index == tri_heap[i] && v.patch == 0 && v.vertex == tri_heap[i],
            "index %u: 0x%x patch %u vertex %u", i, v.index, v.patch,
            v.vertex);
      CHECK(v.has_alloc && v.coord_el == TRI_COORD_ALLOC + v.vertex,
            "index %u: coordinate element %u", i, v.coord_el);
      CHECK(v.has_point && v.u == tri_heap[2 * v.coord_el] &&
               v.v == tri_heap[2 * v.coord_el + 1],
            "index %u: point (0x%x, 0x%x)", i, v.u, v.v);
   }

   /* 抽三个点逐值核对：0 号是 V=1 的角，12 号在内环上，18 号是中心 */
   struct panvk_tess_dump_vertex v;
   panvk_tess_dump_vertex(&rec, 0, &v);
   CHECK(v.u == 0 && v.v == 0x10000, "point 0 (0x%x, 0x%x)", v.u, v.v);
   panvk_tess_dump_vertex(&rec, 2, &v);
   CHECK(v.vertex == 12 && v.u == 0x2aab && v.v == 0xaaaa,
         "point 12 (0x%x, 0x%x)", v.u, v.v);
   panvk_tess_dump_vertex(&rec, TRI_INDICES - 1, &v);
   CHECK(v.vertex == 18 && v.u == 0x5555 && v.v == 0x5555,
         "point 18 (0x%x, 0x%x)", v.u, v.v);
}

/* 两个补丁（三角形域、等距间隔、级别 4、补丁内 19 个域点）的参照 heap，由 CPU 上
 * 编译的 src/poly 细分器按 GPU 上的次序生成：COUNT 两个补丁 → 前缀和 → 前缀和从
 * heap 起点分 144 个索引（576 字节）→ WITH_COUNTS 两个补丁。索引 0～71 是 0 号
 * 补丁（索引值 0～18，域点从元素 72 起），72～143 是 1 号补丁（索引值 0x2000 +
 * 补丁内号，域点从元素 92 起），heap 用到 896 字节。
 */
#define TRI2_INDICES      144u
#define TRI2_COORD_ALLOC0 72u
#define TRI2_COORD_ALLOC1 92u
static const uint32_t tri2_heap[224] = {
   0x00000000, 0x00000001, 0x0000000c, 0x0000000c, 0x00000001, 0x0000000d,
   0x00000001, 0x00000002, 0x0000000d, 0x00000002, 0x00000003, 0x0000000d,
   0x0000000d, 0x00000003, 0x0000000e, 0x00000003, 0x00000004, 0x0000000e,
   0x00000004, 0x00000005, 0x0000000e, 0x0000000e, 0x00000005, 0x0000000f,
   0x00000005, 0x00000006, 0x0000000f, 0x00000006, 0x00000007, 0x0000000f,
   0x0000000f, 0x00000007, 0x00000010, 0x00000007, 0x00000008, 0x00000010,
   0x00000008, 0x00000009, 0x00000010, 0x00000010, 0x00000009, 0x00000011,
   0x00000009, 0x0000000a, 0x00000011, 0x0000000a, 0x0000000b, 0x00000011,
   0x00000011, 0x0000000b, 0x0000000c, 0x0000000b, 0x00000000, 0x0000000c,
   0x0000000c, 0x0000000d, 0x00000012, 0x0000000d, 0x0000000e, 0x00000012,
   0x0000000e, 0x0000000f, 0x00000012, 0x0000000f, 0x00000010, 0x00000012,
   0x00000010, 0x00000011, 0x00000012, 0x00000011, 0x0000000c, 0x00000012,
   0x00002000, 0x00002001, 0x0000200c, 0x0000200c, 0x00002001, 0x0000200d,
   0x00002001, 0x00002002, 0x0000200d, 0x00002002, 0x00002003, 0x0000200d,
   0x0000200d, 0x00002003, 0x0000200e, 0x00002003, 0x00002004, 0x0000200e,
   0x00002004, 0x00002005, 0x0000200e, 0x0000200e, 0x00002005, 0x0000200f,
   0x00002005, 0x00002006, 0x0000200f, 0x00002006, 0x00002007, 0x0000200f,
   0x0000200f, 0x00002007, 0x00002010, 0x00002007, 0x00002008, 0x00002010,
   0x00002008, 0x00002009, 0x00002010, 0x00002010, 0x00002009, 0x00002011,
   0x00002009, 0x0000200a, 0x00002011, 0x0000200a, 0x0000200b, 0x00002011,
   0x00002011, 0x0000200b, 0x0000200c, 0x0000200b, 0x00002000, 0x0000200c,
   0x0000200c, 0x0000200d, 0x00002012, 0x0000200d, 0x0000200e, 0x00002012,
   0x0000200e, 0x0000200f, 0x00002012, 0x0000200f, 0x00002010, 0x00002012,
   0x00002010, 0x00002011, 0x00002012, 0x00002011, 0x0000200c, 0x00002012,
   0x00000000, 0x00010000, 0x00000000, 0x0000c000, 0x00000000, 0x00008000,
   0x00000000, 0x00004000, 0x00000000, 0x00000000, 0x00004000, 0x00000000,
   0x00008000, 0x00000000, 0x0000c000, 0x00000000, 0x00010000, 0x00000000,
   0x0000c000, 0x00004000, 0x00008000, 0x00008000, 0x00004000, 0x0000c000,
   0x00002aab, 0x0000aaaa, 0x00002aab, 0x00006aaa, 0x00002aaa, 0x00002aab,
   0x00006aaa, 0x00002aab, 0x0000aaaa, 0x00002aab, 0x00006aaa, 0x00006aab,
   0x00005555, 0x00005555, 0x00000000, 0x00000000, 0x00000000, 0x00010000,
   0x00000000, 0x0000c000, 0x00000000, 0x00008000, 0x00000000, 0x00004000,
   0x00000000, 0x00000000, 0x00004000, 0x00000000, 0x00008000, 0x00000000,
   0x0000c000, 0x00000000, 0x00010000, 0x00000000, 0x0000c000, 0x00004000,
   0x00008000, 0x00008000, 0x00004000, 0x0000c000, 0x00002aab, 0x0000aaaa,
   0x00002aab, 0x00006aaa, 0x00002aaa, 0x00002aab, 0x00006aaa, 0x00002aab,
   0x0000aaaa, 0x00002aab, 0x00006aaa, 0x00006aab, 0x00005555, 0x00005555,
   0x00000000, 0x00000000,
};

/* 按 GPU 上的次序取两个补丁的域坐标集合：绘制位置 p 的索引是 heap[p]，补丁号 =
 * 索引 ÷ POLY_TES_PATCH_ID_STRIDE，域点 = heap[coord_allocs[补丁号] + 补丁内号]。
 * 两个补丁的细分级別相同，读出来的坐标必须逐个相同——这是"一次绘制多个补丁时
 * 相同细分级別的补丁生成相同的域坐标"的参照。
 */
static void
test_two_patches(void)
{
   const uint32_t allocs[2] = {TRI2_COORD_ALLOC0, TRI2_COORD_ALLOC1};
   const uint32_t base[2] = {0, TRI2_INDICES / 2};
   uint32_t coords[2][TRI2_INDICES / 2][2];
   uint32_t nr[2] = {0, 0};

   for (uint32_t p = 0; p < 2; p++) {
      for (uint32_t i = 0; i < TRI2_INDICES / 2; i++) {
         const uint32_t pos = base[p] + i;
         const uint32_t raw = tri2_heap[pos];
         const uint32_t patch = raw / POLY_TES_PATCH_ID_STRIDE;
         const uint32_t vtx = raw % POLY_TES_PATCH_ID_STRIDE;

         CHECK(patch == p, "position %u: index 0x%x decodes to patch %u", pos,
               raw, patch);
         CHECK(vtx < 19, "position %u: vertex %u past the patch", pos, vtx);

         coords[p][nr[p]][0] = tri2_heap[2 * (allocs[patch] + vtx)];
         coords[p][nr[p]][1] = tri2_heap[2 * (allocs[patch] + vtx) + 1];
         nr[p]++;
      }
   }

   CHECK(nr[0] == nr[1], "patch 0 has %u indices, patch 1 has %u", nr[0],
         nr[1]);

   for (uint32_t i = 0; i < nr[0] && i < nr[1]; i++) {
      CHECK(coords[0][i][0] == coords[1][i][0] &&
               coords[0][i][1] == coords[1][i][1],
            "position %u: patch 0 (0x%x, 0x%x) but patch 1 (0x%x, 0x%x)", i,
            coords[0][i][0], coords[0][i][1], coords[1][i][0],
            coords[1][i][1]);
   }
}
/* 开发板的页错误能由两种坏值得出，快照都能分辨：
 *   (a) 分配表里是 heap 描述符地址的低 32 位，索引 0；
 *   (b) 索引是 0x10000（16.16 定点的 1.0，即域点坐标被当成索引），补丁号 8 越过
 *       分配表，读到的正好是四边形域布局里 poly_tess_params 的第一个字。
 * 两种的读坐标地址都是内核日志里的 0x9FB311100 */
static void
test_board_fault_readings(void)
{
   struct panvk_tess_dump_vertex v;
   struct panvk_tess_dump_rec rec =
      build_snapshot(QUAD_COORD_ALLOCS_VA, QUAD_PARAMS_VA,
                     (uint32_t)BOARD_HEAP_DESC, 0);

   CHECK(panvk_tess_dump_vertex(&rec, 0, &v), "index 0 not in snapshot");
   CHECK(v.has_alloc && !v.has_point, "(a) alloc %d point %d", v.has_alloc,
         v.has_point);
   CHECK(v.coord_el == (uint32_t)BOARD_HEAP_DESC, "(a) element 0x%x",
         v.coord_el);
   CHECK(panvk_tess_coord_addr(BOARD_HEAP_BASE, v.coord_el - v.vertex,
                               v.vertex) == BOARD_FAULT,
         "(a) coordinate address does not match the board fault");

   rec = build_snapshot(QUAD_COORD_ALLOCS_VA, QUAD_PARAMS_VA, 48, 0);
   snap[PANVK_TESS_DUMP_HEAP + 1] = 0x10000;
   CHECK(panvk_tess_dump_vertex(&rec, 1, &v), "index 1 not in snapshot");
   CHECK(v.patch == 8 && v.vertex == 0 && v.has_alloc && !v.has_point,
         "(b) patch %u vertex %u alloc %d point %d", v.patch, v.vertex,
         v.has_alloc, v.has_point);
   CHECK(v.coord_el == (uint32_t)BOARD_HEAP_DESC, "(b) element 0x%x",
         v.coord_el);
   CHECK(panvk_tess_coord_addr(BOARD_HEAP_BASE, v.coord_el - v.vertex,
                               v.vertex) == BOARD_FAULT,
         "(b) coordinate address does not match the board fault");

   /* 同一个索引在三角形域的布局里读的是参数缓冲的另一个字：poly_tess_params
    * 从 0x1FB3F0098 起，补丁号 8 的分配表地址是 0x1FB3F0078 + 0x20 = 0x1FB3F0098，
    * 即参数缓冲的第一个字，也是 heap 描述符地址的低 32 位 */
   rec = build_snapshot(TRI_COORD_ALLOCS_VA, TRI_PARAMS_VA, TRI_COORD_ALLOC, 0);
   snap[PANVK_TESS_DUMP_HEAP + 1] = 0x10000;
   CHECK(panvk_tess_dump_vertex(&rec, 1, &v) && v.has_alloc &&
            v.coord_el == (uint32_t)BOARD_HEAP_DESC,
         "(b) on the triangle layout: element 0x%x", v.coord_el);
}

/* 开发板实测的 tess-domain-tri 快照（RK_VK_TESS_DIAG=2）：输出绘制参数、计数、
 * 坐标分配表与参照相同，索引与外环域点不同。外环的 12 个域点塌成三个角值与边的
 * 中点，72 个索引里有 38 个 0。这里用这份坏输出当输入，核对两件事：快照能把 72 个
 * 索引全部解读成补丁号 0 的合法域点（坏的是细分器的取数，不是索引里的补丁号）；
 * 坏的范围是索引 0～53 与域点 0～11，54～71 相同，域点 12～18 与参照网格的 7 个
 * 常量相同（常量从 testing.md 的参照抄来，不取 tri_heap）。 */
static void
test_board_tri_snapshot(void)
{
   /* 开发板实测的 72 个索引（tess dump #1 的五行） */
   static const uint32_t board_indices[TRI_INDICES] = {
      12, 0,  13, 13, 0,  14, 0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
      0,  0,  14, 4,  15, 15, 4,  16, 0,  0,  0,  0,  0,  0,  0,  0,
      0,  0,  0,  0,  16, 8,  17, 17, 8,  12, 0,  0,  0,  0,  0,  0,
      0,  0,  0,  0,  0,  0,  12, 13, 18, 13, 14, 18, 14, 15, 18, 15,
      16, 18, 16, 17, 18, 17, 12, 18,
   };

   /* 开发板实测的外环 12 个域点：(0,1) 四次、(0.5,0) 一次、(1,0) 七次 */
   static const uint32_t board_outer_points[12][2] = {
      {0x00000000, 0x00010000}, {0x00000000, 0x00010000},
      {0x00000000, 0x00010000}, {0x00000000, 0x00010000},
      {0x00008000, 0x00000000}, {0x00010000, 0x00000000},
      {0x00010000, 0x00000000}, {0x00010000, 0x00000000},
      {0x00010000, 0x00000000}, {0x00010000, 0x00000000},
      {0x00010000, 0x00000000}, {0x00010000, 0x00000000},
   };

   /* 参照网格的内环 7 个点与中心（testing.md"细分器输出快照的参照"的域点 12～
    * 18：(0.1667,0.6667) (0.1667,0.4167) (0.1667,0.1667) (0.4167,0.1667)
    * (0.6667,0.1667) (0.4167,0.4167) (0.3333,0.3333)），16.16 定点。
    * 1/6 = 0x2aab（14 号点的 u 因逐点累加取整为 0x2aaa）、2/3 = 0xaaaa、
    * 5/12 = 0x6aaa 或 0x6aab、1/3 = 0x5555，与参照的取整一致 */
   static const uint32_t ref_inner_points[7][2] = {
      {0x00002aab, 0x0000aaaa}, {0x00002aab, 0x00006aaa},
      {0x00002aaa, 0x00002aab}, {0x00006aaa, 0x00002aab},
      {0x0000aaaa, 0x00002aab}, {0x00006aaa, 0x00006aab},
      {0x00005555, 0x00005555},
   };

   /* 坏输出与参照在索引 0～53 上不同，54～71 相同 */
   unsigned different = 0;
   uint32_t last_different = 0;

   for (uint32_t i = 0; i < TRI_INDICES; i++) {
      if (board_indices[i] != tri_heap[i]) {
         different++;
         last_different = i;
      }
   }
   CHECK(different == 53 && last_different == 53,
         "%u indices differ from the reference, last at %u", different,
         last_different);

   struct panvk_tess_dump_rec rec =
      build_snapshot(TRI_COORD_ALLOCS_VA, TRI_PARAMS_VA, TRI_COORD_ALLOC, 0);

   memcpy(&snap[PANVK_TESS_DUMP_HEAP], board_indices, sizeof(board_indices));
   /* 域点从 heap 字的 TRI_INDICES 处起，每个点 (u, v) 两个字 */
   for (unsigned i = 0; i < 12; i++) {
      snap[PANVK_TESS_DUMP_HEAP + TRI_INDICES + 2 * i + 0] =
         board_outer_points[i][0];
      snap[PANVK_TESS_DUMP_HEAP + TRI_INDICES + 2 * i + 1] =
         board_outer_points[i][1];
   }

   /* 域点 12～18 按参照网格的常量写进快照，覆盖 memcpy 进来的 tri_heap 内容，
    * 这 7 个点的核对因此不依赖 tri_heap 本身 */
   for (unsigned i = 0; i < 7; i++) {
      snap[PANVK_TESS_DUMP_HEAP + TRI_INDICES + 2 * (12 + i) + 0] =
         ref_inner_points[i][0];
      snap[PANVK_TESS_DUMP_HEAP + TRI_INDICES + 2 * (12 + i) + 1] =
         ref_inner_points[i][1];
   }

   for (uint32_t i = 0; i < TRI_INDICES; i++) {
      struct panvk_tess_dump_vertex v;

      CHECK(panvk_tess_dump_vertex(&rec, i, &v), "board index %u not decoded",
            i);
      CHECK(v.index == board_indices[i] && v.patch == 0 && v.has_point,
            "board index %u: 0x%x patch %u alloc %d", i, v.index, v.patch,
            v.has_alloc);
   }

   /* 域点 0～11 是开发板塌掉的值；12～18（内环与中心）与参照网格的 7 个常量相同：
    * 先核对写进快照的值，再挑一个引用该点的索引，核对解码出的坐标也等于常量 */
   for (uint32_t i = 0; i < 19; i++) {
      const uint32_t *p = &snap[PANVK_TESS_DUMP_HEAP + TRI_INDICES + 2 * i];

      if (i < 12) {
         CHECK(p[0] == board_outer_points[i][0] &&
                  p[1] == board_outer_points[i][1],
               "board point %u (0x%x, 0x%x)", i, p[0], p[1]);
      } else {
         const uint32_t j = i - 12;
         bool referenced = false;

         CHECK(p[0] == ref_inner_points[j][0] &&
                  p[1] == ref_inner_points[j][1],
               "board point %u (0x%x, 0x%x) differs from the reference", i,
               p[0], p[1]);

         for (uint32_t k = 0; k < TRI_INDICES; k++) {
            struct panvk_tess_dump_vertex v;

            if (!panvk_tess_dump_vertex(&rec, k, &v) || !v.has_point ||
                v.vertex != i)
               continue;
            referenced = true;
            CHECK(v.u == ref_inner_points[j][0] &&
                     v.v == ref_inner_points[j][1],
                  "board point %u decodes to (0x%x, 0x%x)", i, v.u, v.v);
            break;
         }
         CHECK(referenced, "no board index references point %u", i);
      }
   }
}

/* 快照边界：首个索引越过快照、补丁号落在分配表段（读到计数）、补丁号超出快照、
 * 整块没被写过 */
static void
test_bounds(void)
{
   struct panvk_tess_dump_vertex v;
   struct panvk_tess_dump_rec rec =
      build_snapshot(TRI_COORD_ALLOCS_VA, TRI_PARAMS_VA, TRI_COORD_ALLOC,
                     PANVK_TESS_DUMP_HEAP_WORDS);
   CHECK(!panvk_tess_dump_vertex(&rec, 0, &v),
         "first index past the snapshot was decoded");

   rec = build_snapshot(TRI_COORD_ALLOCS_VA, TRI_PARAMS_VA, TRI_COORD_ALLOC, 0);
   snap[PANVK_TESS_DUMP_HEAP + 5] = 1 * PANVK_TESS_PATCH_ID_STRIDE + 3;
   CHECK(panvk_tess_dump_vertex(&rec, 5, &v) && v.patch == 1 &&
            v.has_alloc && v.coord_el == TRI_INDICES + 3,
         "patch 1 reads the count: alloc %d element %u", v.has_alloc,
         v.coord_el);

   snap[PANVK_TESS_DUMP_HEAP + 5] = 100 * PANVK_TESS_PATCH_ID_STRIDE + 3;
   CHECK(panvk_tess_dump_vertex(&rec, 5, &v) && v.patch == 100 &&
            v.vertex == 3 && !v.has_alloc && !v.has_point,
         "patch 100: alloc %d point %d", v.has_alloc, v.has_point);

   for (uint32_t i = 0; i < PANVK_TESS_DUMP_WORDS; i++)
      snap[i] = PANVK_TESS_DUMP_UNWRITTEN;
   CHECK(panvk_tess_dump_unwritten(snap, PANVK_TESS_DUMP_HEAP_DESC, 9) == 9,
         "unwritten header not detected");
}

/* 转储命令的六段拷贝（panvk_tess_dump_copy_plan）。两笔输入：
 *   - 点模式那一笔（vkgeom 的 tess-point-equal，多边形模式 POINT 的细分）走"细分接
 *     几何着色器"：细分链的六段地址由 cmd_tess_upload_direct_params 填好、几何链整份
 *     带进 cmd_tess_launch_chain，`tess dump #4` 因此拷得出来。地址取开发板实测的
 *     四边形域布局（坐标分配表 0x1FB3F0098、计数 +4、输出绘制参数 +8、参数缓冲
 *     0x1FB3F00B8、heap 描述符 0x1FFFE2220、heap 起点 0x1FB400000，单补丁）。
 *   - 只带 params 与两个补丁数（其余是 0）的传法：命令流按 0 去拷，GPU 在地址 0
 *     缺页。plan 必须一段都不发，并报出缺的那一段。 */
static void
test_copy_plan(void)
{
   /* 开发板实测：四边形域那笔的四块命令缓冲内存与 poly heap。计数与输出绘制参数
    * 紧跟坐标分配表，分配表到输出绘制参数末尾是 7 个字 */
   const uint64_t coord_allocs = QUAD_COORD_ALLOCS_VA;
   const uint64_t counts = coord_allocs + 4;
   const uint64_t out_draws = coord_allocs + 8;

   const struct panvk_tess_dump_sources board = {
      .heap_desc = BOARD_HEAP_DESC,
      .out_draws = out_draws,
      .counts = counts,
      .coord_allocs = coord_allocs,
      .params = QUAD_PARAMS_VA,
      .heap_base = BOARD_HEAP_BASE,
      .nr_patches = 1,
   };
   struct panvk_tess_dump_copy copies[PANVK_TESS_DUMP_COPY_KIND_COUNT];
   const char *missing = NULL;

   CHECK(panvk_tess_dump_copy_plan(&board, copies, &missing),
         "point-mode plan refused: %s", missing ? missing : "nothing missing");
   CHECK(missing == NULL, "plan succeeded but reports a missing source");

   /* 六段按次序：来源、快照里的起始字号、字数 */
   const struct panvk_tess_dump_copy want[PANVK_TESS_DUMP_COPY_KIND_COUNT] = {
      {BOARD_HEAP_DESC, PANVK_TESS_DUMP_HEAP_DESC, 4},
      {out_draws, PANVK_TESS_DUMP_OUT_DRAW, 5},
      {counts, PANVK_TESS_DUMP_COUNTS, 1},
      {coord_allocs, PANVK_TESS_DUMP_COORD_ALLOCS, BOARD_COORD_WORDS},
      {QUAD_PARAMS_VA, PANVK_TESS_DUMP_PARAMS, PANVK_TESS_DUMP_PARAMS_WORDS},
      {BOARD_HEAP_BASE, PANVK_TESS_DUMP_HEAP, PANVK_TESS_DUMP_HEAP_WORDS},
   };

   for (unsigned k = 0; k < PANVK_TESS_DUMP_COPY_KIND_COUNT; k++) {
      CHECK(copies[k].src == want[k].src &&
               copies[k].dst_word == want[k].dst_word &&
               copies[k].words == want[k].words,
            "copy %u: src 0x%" PRIx64 " word %u count %u", k, copies[k].src,
            copies[k].dst_word, copies[k].words);
      CHECK(copies[k].dst_word + copies[k].words <= PANVK_TESS_DUMP_WORDS,
            "copy %u runs past the snapshot", k);
      if (k > 0)
         CHECK(copies[k].dst_word >=
                  copies[k - 1].dst_word + copies[k - 1].words,
               "copy %u overlaps copy %u", k, k - 1);
   }

   /* 补丁数多于快照的 16 个字时截到 16；补丁数为 0 时计数一段不发 */
   struct panvk_tess_dump_sources many = board;

   many.nr_patches = 100;
   CHECK(panvk_tess_dump_copy_plan(&many, copies, &missing) &&
            copies[PANVK_TESS_DUMP_COPY_COUNTS].words ==
               PANVK_TESS_DUMP_PATCHES,
         "100 patches copy %u count words",
         copies[PANVK_TESS_DUMP_COPY_COUNTS].words);

   many.nr_patches = 0;
   CHECK(panvk_tess_dump_copy_plan(&many, copies, &missing) &&
            copies[PANVK_TESS_DUMP_COPY_COUNTS].words == 0,
         "0 patches copy %u count words",
         copies[PANVK_TESS_DUMP_COPY_COUNTS].words);

   /* 分配表不在输出绘制参数之前（不该出现）：分配表一段不拷，仍算齐全 */
   struct panvk_tess_dump_sources swapped = board;

   swapped.out_draws = coord_allocs - 4;
   CHECK(panvk_tess_dump_copy_plan(&swapped, copies, &missing) &&
            copies[PANVK_TESS_DUMP_COPY_COORD_ALLOCS].words == 0,
         "reversed layout copies %u allocation words",
         copies[PANVK_TESS_DUMP_COPY_COORD_ALLOCS].words);

   /* 只带 params 与补丁数：一段都不发，报出缺的第一段 */
   struct panvk_tess_dump_sources partial = {
      .params = QUAD_PARAMS_VA,
      .nr_patches = 1,
   };

   missing = "not set";
   CHECK(!panvk_tess_dump_copy_plan(&partial, copies, &missing),
         "a plan without the heap descriptor was accepted");
   CHECK(missing != NULL && strcmp(missing, "poly heap descriptor") == 0,
         "missing source reported as %s", missing ? missing : "nothing");

   /* 六段逐个缺一次：每次都拒，且报出的名字各不相同 */
   static const char *const names[PANVK_TESS_DUMP_COPY_KIND_COUNT] = {
      "poly heap descriptor", "output draw parameters", "patch counts",
      "coordinate allocations", "poly_tess_params", "poly heap start",
   };

   for (unsigned k = 0; k < PANVK_TESS_DUMP_COPY_KIND_COUNT; k++) {
      struct panvk_tess_dump_sources one = board;

      switch (k) {
      case PANVK_TESS_DUMP_COPY_HEAP_DESC:
         one.heap_desc = 0;
         break;
      case PANVK_TESS_DUMP_COPY_OUT_DRAW:
         one.out_draws = 0;
         break;
      case PANVK_TESS_DUMP_COPY_COUNTS:
         one.counts = 0;
         break;
      case PANVK_TESS_DUMP_COPY_COORD_ALLOCS:
         one.coord_allocs = 0;
         break;
      case PANVK_TESS_DUMP_COPY_PARAMS:
         one.params = 0;
         break;
      default:
         one.heap_base = 0;
         break;
      }

      CHECK(!panvk_tess_dump_copy_plan(&one, copies, &missing),
            "a plan without the %s was accepted", names[k]);
      CHECK(missing != NULL && strcmp(missing, names[k]) == 0,
            "missing source %u reported as %s", k,
            missing ? missing : "nothing");
   }
}

int
main(void)
{
   test_layout();
   test_coord_addr();
   test_reference();
   test_two_patches();
   test_board_fault_readings();
   test_board_tri_snapshot();
   test_bounds();
   test_copy_plan();

   if (failures) {
      printf("panvk_tess_dump: %d check(s) failed\n", failures);
      return 1;
   }

   printf("panvk_tess_dump: coordinate allocation 0x%08x reads 0x%" PRIx64
          " (board fault 0x%" PRIx64 ")\n",
          (uint32_t)BOARD_HEAP_DESC,
          panvk_tess_coord_addr(BOARD_HEAP_BASE, (uint32_t)BOARD_HEAP_DESC, 0),
          BOARD_FAULT);
   printf("panvk_tess_dump: all checks passed\n");
   return 0;
}
