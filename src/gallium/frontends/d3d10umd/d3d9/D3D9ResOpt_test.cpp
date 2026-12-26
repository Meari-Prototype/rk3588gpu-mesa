/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9ResOpt_test.cpp --
 *    D3D9ResOpt.h 纯判定的 PC 单测：系统内存上传的目的框与源字节数、
 *    丢弃的子资源范围、单色卷积核的宽高、按位合成的参数。四组之外另核对
 *    复制标志的位值。输入取 D3D9 运行时实际会送的形态（整面框由尺寸填、
 *    缓冲只有字节偏移、块压缩的框按块对齐），数值取 A8R8G8B8、R5G6B5、
 *    DXT1 与三维纹理的标准行距。
 *
 *    源字节数的期望值按行距与层距逐项写死：整面 64x64 A8R8G8B8、行距 256
 *    为 16384；框 (8,4)-(40,20) 为 3968；64x64 DXT1、行距 128 为 2048；
 *    框 (0,0)-(16,8) 的 R5G6B5、行距 32 为 256；16x16x4 的 A8R8G8B8、
 *    行距 64、层距 1024 为 4096。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build（仅 x64 host，同
 *    D3D9Present_test.cpp）。
 * 文档：D9-RES-OPT
 */

#include "D3D9ResOpt.h"

#include <stdio.h>
#include <string.h>

using namespace d3d10umd_d9resopt;

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

/* ------------------------------------------------------------------ */
/* 复制标志的位值 */
/* ------------------------------------------------------------------ */

static void
test_copy_flag_bits(void)
{
   /* D3DDDIARG_COPYFLAGS 的位 [SDK: um/d3dumddi.h 的 D3DDDIARG_COPYFLAGS]：
    * NoOverwrite 0x00000001、Discard 0x00000002、BoxValid 0x01000000，其余
    * 是保留位。 */
   CHECK(COPY_NO_OVERWRITE == 0x00000001u);
   CHECK(COPY_DISCARD == 0x00000002u);
   CHECK(COPY_BOX_VALID == 0x01000000u);

   /* 保留位不改变 BoxValid 的含义（入口只看这一位） */
   CHECK((0x00FFFFFCu & COPY_BOX_VALID) == 0);
   CHECK((0xFE000000u & COPY_BOX_VALID) == 0);
}

/* ------------------------------------------------------------------ */
/* 1. 系统内存上传 */
/* ------------------------------------------------------------------ */

/* 一个 64x64 的单层 A8R8G8B8 二维子资源，行距 256 字节。depth 填 0：判定
 * 按 depth 为 0 时算 1 层。 */
static UpGeometry
Rect64(void)
{
   UpGeometry geometry = {};

   geometry.kind = UP_FORMAT_REGULAR;
   geometry.width = 64;
   geometry.height = 64;
   geometry.depth = 0;
   geometry.unit_bytes = 4;
   return geometry;
}

static void
test_update_whole(void)
{
   /* 整面：BoxValid 为 0，目的框由尺寸填 (0,0,0)-(64,64,1) */
   {
      const UpGeometry geometry = Rect64();
      const UpBox junk = { 0xdeadbeefu, 0xdeadbeefu, 0xdeadbeefu,
                           0xdeadbeefu, 0xdeadbeefu, 0xdeadbeefu };
      const UpPlan plan = UpdateUpPlan(geometry, false, junk, 256, 0);

      CHECK(plan.reject == UP_OK);
      CHECK(plan.dst.left == 0 && plan.dst.top == 0 && plan.dst.front == 0);
      CHECK(plan.dst.right == 64);
      CHECK(plan.dst.bottom == 64);
      CHECK(plan.dst.back == 1);
      /* 64 行、每行 64 像素 x 4 字节 = 256 字节：(64-1) x 256 + 256 */
      CHECK(plan.src_bytes == 16384u);
   }

   /* 同一个子资源给一个合法的整面框，答案相同 */
   {
      const UpGeometry geometry = Rect64();
      const UpBox box = { 0, 0, 0, 64, 64, 1 };
      const UpPlan plan = UpdateUpPlan(geometry, true, box, 256, 0);

      CHECK(plan.reject == UP_OK);
      CHECK(plan.src_bytes == 16384u);
   }

   /* 16x16x4 的三维子资源，行距 64、层距 1024：
    * (4-1) x 1024 + (16-1) x 64 + 16 x 4 */
   {
      UpGeometry geometry = {};
      geometry.kind = UP_FORMAT_REGULAR;
      geometry.width = 16;
      geometry.height = 16;
      geometry.depth = 4;
      geometry.unit_bytes = 4;

      const UpPlan plan = UpdateUpPlan(geometry, false, UpBox(), 64, 1024);

      CHECK(plan.reject == UP_OK);
      CHECK(plan.dst.back == 4);
      CHECK(plan.src_bytes == 4096u);
   }

   /* 64x64 的 DXT1：每块 8 字节，块行 16 行、每行 16 块 x 8 字节 = 128 字节，
    * 行距 128：(16-1) x 128 + 16 x 8 */
   {
      UpGeometry geometry = {};
      geometry.kind = UP_FORMAT_BLOCK;
      geometry.width = 64;
      geometry.height = 64;
      geometry.depth = 1;
      geometry.unit_bytes = 8;

      const UpPlan plan = UpdateUpPlan(geometry, false, UpBox(), 128, 0);

      CHECK(plan.reject == UP_OK);
      CHECK(plan.src_bytes == 2048u);
   }
}

static void
test_update_box(void)
{
   /* 帧缓冲里的子矩形 (8,4)-(40,20)，行距 256：
    * (20-4-1) x 256 + 32 x 4 = 3840 + 128 */
   {
      const UpGeometry geometry = Rect64();
      const UpBox box = { 8, 4, 0, 40, 20, 1 };
      const UpPlan plan = UpdateUpPlan(geometry, true, box, 256, 0);

      CHECK(plan.reject == UP_OK);
      CHECK(plan.dst.left == 8 && plan.dst.top == 4);
      CHECK(plan.dst.right == 40 && plan.dst.bottom == 20);
      CHECK(plan.src_bytes == 3968u);
   }

   /* R5G6B5，每像素 2 字节，框 (0,0)-(16,8)，行距 32：
    * (8-1) x 32 + 16 x 2 */
   {
      UpGeometry geometry = {};
      geometry.kind = UP_FORMAT_REGULAR;
      geometry.width = 32;
      geometry.height = 32;
      geometry.depth = 1;
      geometry.unit_bytes = 2;

      const UpBox box = { 0, 0, 0, 16, 8, 1 };
      const UpPlan plan = UpdateUpPlan(geometry, true, box, 32, 0);

      CHECK(plan.reject == UP_OK);
      CHECK(plan.src_bytes == 256u);
   }

   /* 空框（left == right）拒绝 */
   {
      const UpGeometry geometry = Rect64();
      const UpBox box = { 8, 4, 0, 8, 20, 1 };
      const UpPlan plan = UpdateUpPlan(geometry, true, box, 256, 0);

      CHECK(plan.reject == UP_BOX_ORDER);
      CHECK(plan.src_bytes == 0);
   }

   /* 顶、底相等与前一后相等同样拒绝 */
   {
      const UpGeometry geometry = Rect64();
      const UpBox flat_y = { 0, 8, 0, 64, 8, 1 };
      const UpBox flat_z = { 0, 0, 1, 64, 64, 1 };

      CHECK(UpdateUpPlan(geometry, true, flat_y, 256, 0).reject ==
            UP_BOX_ORDER);
      CHECK(UpdateUpPlan(geometry, true, flat_z, 256, 0).reject ==
            UP_BOX_ORDER);
   }

   /* 框越过右边一个像素 */
   {
      const UpGeometry geometry = Rect64();
      const UpBox box = { 0, 0, 0, 65, 64, 1 };
      const UpPlan plan = UpdateUpPlan(geometry, true, box, 256, 0);

      CHECK(plan.reject == UP_BOX_RANGE);
      CHECK(plan.src_bytes == 0);
   }

   /* 底边与层数同样核 */
   {
      const UpGeometry geometry = Rect64();
      const UpBox tall = { 0, 0, 0, 64, 65, 1 };
      const UpBox deep = { 0, 0, 0, 64, 64, 2 };

      CHECK(UpdateUpPlan(geometry, true, tall, 256, 0).reject ==
            UP_BOX_RANGE);
      CHECK(UpdateUpPlan(geometry, true, deep, 256, 0).reject ==
            UP_BOX_RANGE);
   }

   /* 框合法、框的终点等于边长，且行距比行字节数大：只读用到的字节 */
   {
      const UpGeometry geometry = Rect64();
      const UpBox box = { 60, 60, 0, 64, 64, 1 };
      const UpPlan plan = UpdateUpPlan(geometry, true, box, 256, 0);

      CHECK(plan.reject == UP_OK);
      CHECK(plan.src_bytes == 3u * 256u + 16u);
   }
}

static void
test_update_block_align(void)
{
   /* 64x64 的 DXT1，框起点 (2,0) 不在块边界上：拒绝 */
   {
      UpGeometry geometry = {};
      geometry.kind = UP_FORMAT_BLOCK;
      geometry.width = 64;
      geometry.height = 64;
      geometry.depth = 1;
      geometry.unit_bytes = 8;

      const UpBox box = { 2, 0, 0, 16, 16, 1 };
      const UpPlan plan = UpdateUpPlan(geometry, true, box, 128, 0);

      CHECK(plan.reject == UP_BLOCK_ALIGN);
   }

   /* 起点在块边界、终点不在块边界又不是边长：拒绝 */
   {
      UpGeometry geometry = {};
      geometry.kind = UP_FORMAT_BLOCK;
      geometry.width = 64;
      geometry.height = 64;
      geometry.depth = 1;
      geometry.unit_bytes = 8;

      const UpBox box = { 0, 0, 0, 10, 16, 1 };
      CHECK(UpdateUpPlan(geometry, true, box, 128, 0).reject ==
            UP_BLOCK_ALIGN);
   }

   /* 6x6 的 mip：边长不是 4 的倍数，框的终点等于边长合格。块数 2x2，
    * 每行 2 块 x 8 字节，行距 16：(2-1) x 16 + 2 x 8 */
   {
      UpGeometry geometry = {};
      geometry.kind = UP_FORMAT_BLOCK;
      geometry.width = 6;
      geometry.height = 6;
      geometry.depth = 1;
      geometry.unit_bytes = 8;

      const UpBox box = { 0, 0, 0, 6, 6, 1 };
      const UpPlan plan = UpdateUpPlan(geometry, true, box, 16, 0);

      CHECK(plan.reject == UP_OK);
      CHECK(plan.src_bytes == 32u);
   }

   /* 同一个 6x6 的 mip，整面同样按 2x2 个块算 */
   {
      UpGeometry geometry = {};
      geometry.kind = UP_FORMAT_BLOCK;
      geometry.width = 6;
      geometry.height = 6;
      geometry.depth = 1;
      geometry.unit_bytes = 8;

      const UpPlan plan = UpdateUpPlan(geometry, false, UpBox(), 16, 0);

      CHECK(plan.reject == UP_OK);
      CHECK(plan.src_bytes == 32u);
   }

   /* 未压缩格式不受块对齐约束：框的终点可以取任意像素 */
   {
      const UpGeometry geometry = Rect64();
      const UpBox box = { 2, 1, 0, 6, 3, 1 };

      CHECK(UpdateUpPlan(geometry, true, box, 256, 0).reject == UP_OK);
   }
}

static void
test_update_buffer(void)
{
   /* 缓冲只有一个字节维度：运行时填 Left/Right，顶、底、前、后为 0。
    * unit_bytes 故意与 width 取不同的值：缓冲的字节数只从 width 取。 */
   {
      UpGeometry geometry = {};
      geometry.kind = UP_FORMAT_BUFFER;
      geometry.width = 4096;
      geometry.height = 1;
      geometry.depth = 1;
      geometry.unit_bytes = 64;

      const UpBox box = { 256, 0, 0, 2304, 0, 0 };
      const UpPlan plan = UpdateUpPlan(geometry, true, box, 0, 0);

      CHECK(plan.reject == UP_OK);
      CHECK(plan.src_bytes == 2048u);
   }

   /* 整面：整个缓冲 */
   {
      UpGeometry geometry = {};
      geometry.kind = UP_FORMAT_BUFFER;
      geometry.width = 4096;
      geometry.height = 1;
      geometry.depth = 1;
      geometry.unit_bytes = 64;

      const UpPlan plan = UpdateUpPlan(geometry, false, UpBox(), 0, 0);

      CHECK(plan.reject == UP_OK);
      CHECK(plan.dst.right == 4096);
      CHECK(plan.src_bytes == 4096u);
   }

   /* 缓冲的空区间与越界 */
   {
      UpGeometry geometry = {};
      geometry.kind = UP_FORMAT_BUFFER;
      geometry.width = 4096;
      geometry.height = 1;
      geometry.depth = 1;
      geometry.unit_bytes = 64;

      const UpBox empty = { 128, 0, 0, 128, 0, 0 };
      const UpBox over = { 4000, 0, 0, 4097, 0, 0 };

      CHECK(UpdateUpPlan(geometry, true, empty, 0, 0).reject == UP_BOX_ORDER);
      CHECK(UpdateUpPlan(geometry, true, over, 0, 0).reject == UP_BOX_RANGE);
   }
}

/* ------------------------------------------------------------------ */
/* 2. 丢弃的子资源范围 */
/* ------------------------------------------------------------------ */

static void
test_discard_range(void)
{
   CHECK(DiscardRangeOk(0, 1, 1));
   CHECK(!DiscardRangeOk(1, 1, 1));
   CHECK(!DiscardRangeOk(0, 0, 1));
   CHECK(!DiscardRangeOk(0, 1, 0));
   CHECK(DiscardRangeOk(0, 2, 2));
   CHECK(DiscardRangeOk(1, 2, 3));
   CHECK(!DiscardRangeOk(2, 1, 2));
   CHECK(!DiscardRangeOk(0, 3, 2));

   /* 多级多层的资源：子资源数 7 级 x 4 层 = 28，首子资源 24 取 4 层合格 */
   CHECK(DiscardRangeOk(24, 4, 28));
   CHECK(!DiscardRangeOk(24, 5, 28));
}

/* ------------------------------------------------------------------ */
/* 3. 单色卷积核 */
/* ------------------------------------------------------------------ */

static void
test_conv_kernel(void)
{
   /* 1x1 到 7x7 */
   CHECK(!ConvKernelOk(0, 1));
   CHECK(ConvKernelOk(1, 1));
   CHECK(ConvKernelOk(7, 7));
   CHECK(!ConvKernelOk(8, 1));

   CHECK(!ConvKernelOk(1, 0));
   CHECK(!ConvKernelOk(1, 8));

   CHECK(ConvKernelOk(1, 7));
   CHECK(ConvKernelOk(7, 1));
   CHECK(ConvKernelOk(3, 3));
   CHECK(ConvKernelOk(5, 5));

   /* 位宽顶端：0xffffffff 不在 1～7 */
   CHECK(!ConvKernelOk(0xffffffffu, 3));
   CHECK(!ConvKernelOk(3, 0xffffffffu));
}

/* ------------------------------------------------------------------ */
/* 4. 按位合成的参数 */
/* ------------------------------------------------------------------ */

static ComposeRectsArgs
BaseCompose(void)
{
   static int src_resource;
   static int dst_resource;
   ComposeRectsArgs args = {};

   args.src_resource = &src_resource;
   args.dst_resource = &dst_resource;
   args.num_rects = 1;
   args.operation = COMPOSE_RECTS_COPY;
   return args;
}

static void
test_compose_rects(void)
{
   /* 底稿合格 */
   {
      const ComposeRectsArgs args = BaseCompose();
      CHECK(ComposeRectsArgsOk(args) == nullptr);
   }

   /* 源与目的句柄 */
   {
      ComposeRectsArgs args = BaseCompose();
      args.src_resource = nullptr;
      CHECK(ComposeRectsArgsOk(args) != nullptr);

      args = BaseCompose();
      args.dst_resource = nullptr;
      CHECK(ComposeRectsArgsOk(args) != nullptr);

      args = BaseCompose();
      args.dst_resource = args.src_resource;
      CHECK(ComposeRectsArgsOk(args) != nullptr);
   }

   /* 矩形数 0、0xFFFF 合格，0x10000 与顶端拒绝 */
   {
      ComposeRectsArgs args = BaseCompose();
      args.num_rects = 0;
      CHECK(ComposeRectsArgsOk(args) == nullptr);

      args.num_rects = 0xFFFFu;
      CHECK(ComposeRectsArgsOk(args) == nullptr);

      args.num_rects = 0x10000u;
      CHECK(ComposeRectsArgsOk(args) != nullptr);

      args.num_rects = 0xffffffffu;
      CHECK(ComposeRectsArgsOk(args) != nullptr);
   }

   /* 操作 1～4 合格；0、5 与 FORCE_UINT（0x7fffffff）拒绝 */
   {
      ComposeRectsArgs args = BaseCompose();

      args.operation = COMPOSE_RECTS_COPY;
      CHECK(ComposeRectsArgsOk(args) == nullptr);
      args.operation = COMPOSE_RECTS_OR;
      CHECK(ComposeRectsArgsOk(args) == nullptr);
      args.operation = COMPOSE_RECTS_AND;
      CHECK(ComposeRectsArgsOk(args) == nullptr);
      args.operation = COMPOSE_RECTS_NEG;
      CHECK(ComposeRectsArgsOk(args) == nullptr);

      args.operation = 0;
      CHECK(ComposeRectsArgsOk(args) != nullptr);
      args.operation = 5;
      CHECK(ComposeRectsArgsOk(args) != nullptr);
      args.operation = 0x7fffffffu;
      CHECK(ComposeRectsArgsOk(args) != nullptr);
      args.operation = 0xffffffffu;
      CHECK(ComposeRectsArgsOk(args) != nullptr);
   }

   /* 多项都不合时只报第一个：源句柄为空优先于矩形数与操作。调用点把这个名字
    * 写进日志，所以逐项核对字段名。 */
   {
      ComposeRectsArgs args = BaseCompose();
      args.src_resource = nullptr;
      args.num_rects = 0x10000u;
      args.operation = 9;
      CHECK(strcmp(ComposeRectsArgsOk(args), "source-resource") == 0);

      args = BaseCompose();
      args.dst_resource = args.src_resource;
      CHECK(strcmp(ComposeRectsArgsOk(args), "same-resource") == 0);

      args = BaseCompose();
      args.num_rects = 0x10000u;
      CHECK(strcmp(ComposeRectsArgsOk(args), "rect-count") == 0);

      args = BaseCompose();
      args.operation = 0x7fffffffu;
      CHECK(strcmp(ComposeRectsArgsOk(args), "operation") == 0);

      args = BaseCompose();
      args.src_resource = nullptr;
      CHECK(strcmp(ComposeRectsArgsOk(args), "source-resource") == 0);

      args = BaseCompose();
      args.dst_resource = nullptr;
      CHECK(strcmp(ComposeRectsArgsOk(args), "destination-resource") == 0);
   }
}

int
main(void)
{
   test_copy_flag_bits();
   test_update_whole();
   test_update_box();
   test_update_block_align();
   test_update_buffer();
   test_discard_range();
   test_conv_kernel();
   test_compose_rects();

   if (g_failures) {
      fprintf(stderr, "d3d10umd_d3d9_resopt_test: FAIL (%d checks failed)\n",
              g_failures);
      return 1;
   }
   printf("d3d10umd_d3d9_resopt_test: PASS (0 checks failed)\n");
   return 0;
}
