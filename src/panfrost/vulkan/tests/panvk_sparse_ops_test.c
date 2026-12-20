/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 稀疏绑定换算的主机单测：图像块换成 64 KiB 的一段、NULL 段的黑洞拆分、段的 4 KiB
 * 对齐与越界核对。图像块的输入是 64 KiB 交错布局下的实际取值（块网格、级起点、块
 * 行距与层距取自上游 64K 布局规则），期望值按 panvk_sparse_ops.h 头注释的公式算出：
 * 段偏移 = 层号 x 层距 + 该级起点 + 块行号 x 块行距 + 块列号 x 65536，段长 65536，
 * 内存偏移是块的内存偏移。期望值按池号与块内偏移的公式算出。黑洞
 * 大小取 Windows 后端的实际值 2 MiB 与 Linux 常见的 64 KiB 各一组。
 *
 * 开发板实测输入：d3d12probe -tile 的 BC1 2048x2048 12 级（块 512x256，第 0 级块网格
 * 4x8、行距 0x40000，第 2 级起点 0x280000、块网格 1x2，层距 0x330000）；vkcompute
 * -sparse 的 R8G8B8A8_UNORM 512x512 1 级（块 128x128，块网格 4x4、行距 0x40000），
 * 它绑定的第二块在纹素 (256,128)。
 *
 * H、I、J 三组测文件末尾的三个判定：设备稀疏上下文建立失败的归类、建立时映不
 * 映射、稀疏能力报不报，期望值逐项写在用例表里。K 组测绑定队列一次提交的排程：
 * 假回调记下调用次序与参数，核对 GPU 等待、稀疏栅栏的信号、页表更新的同步点、
 * 完成点的 GPU 等待与信号的次序，以及各步失败时当前点的去向。
 */
// 文档：VK-DEV-SPARS

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "panvk_sparse_ops.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

#define TILE 0x10000u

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

/* BC1 2048x2048 12 级第 0 级：块 512x256，块网格 4x8，行距 4 块 */
static const struct panvk_sparse_img_layout bc1_level0 = {
   .tile_w = 512, .tile_h = 256,
   .tiles_x = 4, .tiles_y = 8, .tiles_z = 1,
   .level_offset = 0x0, .row_stride = 0x40000, .surface_stride = 0,
   .array_stride = 0x330000,
};

/* 同一图像第 2 级（512x512）：块网格 1x2，起点 40 块 */
static const struct panvk_sparse_img_layout bc1_level2 = {
   .tile_w = 512, .tile_h = 256,
   .tiles_x = 1, .tiles_y = 2, .tiles_z = 1,
   .level_offset = 0x280000, .row_stride = 0x10000, .surface_stride = 0,
   .array_stride = 0x330000,
};

/* 同一图像第 11 级（1x1）：块网格 1x1，起点 50 块 */
static const struct panvk_sparse_img_layout bc1_level11 = {
   .tile_w = 512, .tile_h = 256,
   .tiles_x = 1, .tiles_y = 1, .tiles_z = 1,
   .level_offset = 0x320000, .row_stride = 0x10000, .surface_stride = 0,
   .array_stride = 0x330000,
};

/* R8G8B8A8_UNORM 512x512 1 级：块 128x128，块网格 4x4，行距 4 块 */
static const struct panvk_sparse_img_layout rgba8_512 = {
   .tile_w = 128, .tile_h = 128,
   .tiles_x = 4, .tiles_y = 4, .tiles_z = 1,
   .level_offset = 0x0, .row_stride = 0x40000, .surface_stride = 0,
   .array_stride = 0x100000,
};

/* 换算一块并核对成一段：偏移、长度 64 KiB、内存偏移照传 */
static void
check_block(const char *name, const struct panvk_sparse_img_layout *layout,
            const struct panvk_sparse_img_block *block, uint64_t expect_offset)
{
   struct panvk_sparse_seg seg = {0};
   const char *field = NULL;
   uint64_t value = 0;
   const bool ok =
      panvk_sparse_ops_image_block(layout, block, &seg, &field, &value);

   CHECK(ok, "%s: conversion refused (field %s value %" PRIu64 ")", name,
         field ? field : "none", value);
   if (!ok)
      return;

   CHECK(seg.offset == expect_offset && seg.size == TILE &&
            seg.mem_offset == block->mem_offset && seg.alloc_size == 0 &&
            !seg.null,
         "%s: offset 0x%" PRIx64 " size 0x%" PRIx64 " mem_offset 0x%" PRIx64
         " alloc_size 0x%" PRIx64 " null %d, expected offset 0x%" PRIx64,
         name, seg.offset, seg.size, seg.mem_offset, seg.alloc_size,
         (int)seg.null, expect_offset);
}

/* 换算一块应被拒绝，字段与取值（纹素）按期望 */
static void
check_block_refused(const char *name,
                    const struct panvk_sparse_img_layout *layout,
                    const struct panvk_sparse_img_block *block,
                    const char *expect_field, uint64_t expect_value)
{
   struct panvk_sparse_seg seg = {0};
   const char *field = NULL;
   uint64_t value = 0;

   CHECK(!panvk_sparse_ops_image_block(layout, block, &seg, &field, &value),
         "%s: conversion accepted (offset 0x%" PRIx64 ")", name, seg.offset);
   CHECK(field && strcmp(field, expect_field) == 0 && value == expect_value,
         "%s: field %s value %" PRIu64 ", expected %s %" PRIu64, name,
         field ? field : "none", value, expect_field, expect_value);
}

/* 开发板实测的 BC1 与 R8G8B8A8 图像：每块一段 64 KiB */
static void
test_image_block(void)
{
   const struct panvk_sparse_img_block bc1_l0_3_7 = {
      .layer = 0, .x = 1536, .y = 1792, .mem_offset = 0x30000};
   const struct panvk_sparse_img_block bc1_l2_0_1 = {
      .layer = 0, .x = 0, .y = 256, .mem_offset = 0};
   const struct panvk_sparse_img_block bc1_l2_0_1_layer1 = {
      .layer = 1, .x = 0, .y = 256, .mem_offset = TILE};
   const struct panvk_sparse_img_block bc1_l11 = {
      .layer = 0, .x = 0, .y = 0, .mem_offset = 0};
   const struct panvk_sparse_img_block rgba8_0_0 = {
      .layer = 0, .x = 0, .y = 0, .mem_offset = 0};
   const struct panvk_sparse_img_block rgba8_2_1 = {
      .layer = 0, .x = 256, .y = 128, .mem_offset = TILE};
   const struct panvk_sparse_img_block rgba8_3_3 = {
      .layer = 0, .x = 384, .y = 384, .mem_offset = 0x20000};

   check_block("bc1 level 0 block (3,7)", &bc1_level0, &bc1_l0_3_7, 0x1f0000);
   check_block("bc1 level 2 block (0,1)", &bc1_level2, &bc1_l2_0_1, 0x290000);
   /* 第 1 层：层距进段偏移 */
   check_block("bc1 level 2 block (0,1) layer 1", &bc1_level2,
               &bc1_l2_0_1_layer1, 0x5c0000);
   /* 最后一级只有一块，在层内最后 64 KiB */
   check_block("bc1 level 11 block (0,0)", &bc1_level11, &bc1_l11, 0x320000);
   /* vkcompute -sparse 的两块：(0,0) 与纹素 (256,128) 的块 (2,1) */
   check_block("rgba8 block (0,0)", &rgba8_512, &rgba8_0_0, 0x0);
   check_block("rgba8 block (2,1)", &rgba8_512, &rgba8_2_1, 0x60000);
   check_block("rgba8 block (3,3)", &rgba8_512, &rgba8_3_3, 0xf0000);
}

/* 块坐标越过块网格或不在块边界上：拒绝并交出字段与取值 */
static void
test_image_block_refused(void)
{
   const struct panvk_sparse_img_block bc1_l0_4_0 = {.x = 2048, .y = 0};
   const struct panvk_sparse_img_block bc1_l2_0_2 = {.x = 0, .y = 512};
   const struct panvk_sparse_img_block x_off_edge = {.x = 100, .y = 0};
   const struct panvk_sparse_img_block y_off_edge = {.x = 0, .y = 64};
   const struct panvk_sparse_img_block z_past = {.x = 0, .y = 0, .z = 1};

   check_block_refused("bc1 level 0 block (4,0)", &bc1_level0, &bc1_l0_4_0,
                       "x", 2048);
   check_block_refused("bc1 level 2 block (0,2)", &bc1_level2, &bc1_l2_0_2,
                       "y", 512);
   check_block_refused("rgba8 x not on a tile edge", &rgba8_512, &x_off_edge,
                       "x", 100);
   check_block_refused("rgba8 y not on a tile edge", &rgba8_512, &y_off_edge,
                       "y", 64);
   check_block_refused("rgba8 z past the slices", &rgba8_512, &z_past, "z", 1);
}

/* 段的核对：合法的 64 KiB 段，与五种拒绝（越过段长、段长为 0、分配范围长度不整除
 * 段长、内存偏移没对齐、末端溢出） */
static void
test_check(void)
{
   const char *field = NULL;
   uint64_t value = 0;
   struct panvk_sparse_seg seg = {
      .offset = 0x60000,
      .size = TILE,
      .mem_offset = TILE,
      .alloc_size = 0,
      .null = false,
   };

   /* vkcompute -sparse 的第二块，段长是图像的 1 MiB；末端正好等于段长也通过 */
   CHECK(panvk_sparse_ops_check(&seg, 0x100000, &field, &value),
         "rgba8 block (2,1) refused: %s 0x%" PRIx64, field ? field : "none",
         value);
   seg.offset = 0xf0000;
   CHECK(panvk_sparse_ops_check(&seg, 0x100000, &field, &value),
         "segment ending at the segment size refused: %s 0x%" PRIx64,
         field ? field : "none", value);

   /* 越过段长 */
   CHECK(!panvk_sparse_ops_check(&seg, 0xf8000, &field, &value),
         "segment past the end accepted");
   CHECK(field && strcmp(field, "end") == 0 && value == 0x100000,
         "past end: field %s value 0x%" PRIx64, field ? field : "none", value);

   /* 段长为 0 */
   seg = (struct panvk_sparse_seg){.offset = 0, .size = 0, .mem_offset = 0};
   CHECK(!panvk_sparse_ops_check(&seg, TILE, &field, &value),
         "zero size accepted");
   CHECK(field && strcmp(field, "size") == 0 && value == 0,
         "zero size: field %s value 0x%" PRIx64, field ? field : "none", value);

   /* 分配范围长度不整除段长 */
   seg = (struct panvk_sparse_seg){
      .offset = 0,
      .size = TILE,
      .mem_offset = 0,
      .alloc_size = 0x20000,
      .null = false,
   };
   CHECK(!panvk_sparse_ops_check(&seg, 0x100000, &field, &value),
         "non-dividing alloc_size accepted");
   CHECK(field && strcmp(field, "alloc_size") == 0 && value == 0x20000,
         "alloc_size: field %s value 0x%" PRIx64, field ? field : "none",
         value);

   /* 内存偏移没对齐 */
   seg = (struct panvk_sparse_seg){
      .offset = 0x10000,
      .size = TILE,
      .mem_offset = 0x10800,
      .alloc_size = 0,
      .null = false,
   };
   CHECK(!panvk_sparse_ops_check(&seg, 0x100000, &field, &value),
         "unaligned mem_offset accepted");
   CHECK(field && strcmp(field, "mem_offset") == 0 && value == 0x10800,
         "mem_offset: field %s value 0x%" PRIx64, field ? field : "none",
         value);

   /* offset + size 溢出 */
   seg = (struct panvk_sparse_seg){
      .offset = UINT64_MAX - 0xffff,
      .size = TILE,
      .mem_offset = 0,
      .alloc_size = 0,
      .null = false,
   };
   CHECK(!panvk_sparse_ops_check(&seg, UINT64_MAX, &field, &value),
         "overflow accepted");
   CHECK(field && strcmp(field, "end") == 0 && value == UINT64_MAX,
         "overflow: field %s value 0x%" PRIx64, field ? field : "none", value);
}

/* 核对一组 NULL 段的拆分，null 为真、内存偏移为 0 */
static void
check_null(const char *name, uint64_t offset, uint64_t size,
           uint64_t blackhole_size, const struct panvk_sparse_seg *expect,
           uint32_t count)
{
   struct panvk_sparse_seg segs[2];
   uint32_t got = 0;

   panvk_sparse_ops_null(offset, size, blackhole_size, segs, &got);
   CHECK(got == count, "%s: %u segments, expected %u", name, got, count);
   if (got != count)
      return;

   for (uint32_t i = 0; i < count; i++) {
      CHECK(segs[i].offset == expect[i].offset &&
               segs[i].size == expect[i].size && segs[i].mem_offset == 0 &&
               segs[i].alloc_size == expect[i].alloc_size && segs[i].null,
            "%s segment %u: offset 0x%" PRIx64 " size 0x%" PRIx64
            " alloc_size 0x%" PRIx64 " null %d",
            name, i, segs[i].offset, segs[i].size, segs[i].alloc_size,
            (int)segs[i].null);
   }
}

static void
test_null(void)
{
   /* 黑洞 64 KiB：整数倍一段重复映射，余量单独一段 */
   const struct panvk_sparse_seg e1[] = {{0, 0x30000, 0, 0x10000, true}};
   const struct panvk_sparse_seg e2[] = {{0x0, 0x2000, 0, 0, true}};
   const struct panvk_sparse_seg e3[] = {
      {0, 0x20000, 0, 0x10000, true},
      {0x20000, 0x3000, 0, 0, true},
   };

   /* 黑洞 2 MiB（Windows 后端的实际值）：不超过黑洞的一段，超过的重复映射 */
   const struct panvk_sparse_seg e4[] = {{0, 0x30000, 0, 0, true}};
   const struct panvk_sparse_seg e5[] = {
      {0, 0x400000, 0, 0x200000, true},
      {0x400000, 0x10000, 0, 0, true},
   };

   check_null("E1", 0, 0x30000, 0x10000, e1, ARRAY_SIZE(e1));
   check_null("E2", 0, 0x2000, 0x10000, e2, ARRAY_SIZE(e2));
   check_null("E3", 0, 0x23000, 0x10000, e3, ARRAY_SIZE(e3));
   check_null("E4", 0, 0x30000, 0x200000, e4, ARRAY_SIZE(e4));
   check_null("E5", 0, 0x410000, 0x200000, e5, ARRAY_SIZE(e5));

   /* 起点不是 0 时段偏移随之平移，段长不变 */
   const struct panvk_sparse_seg shifted[] = {
      {0x800000, 0x20000, 0, 0x10000, true},
      {0x820000, 0x3000, 0, 0, true},
   };
   check_null("shifted", 0x800000, 0x23000, 0x10000, shifted,
              ARRAY_SIZE(shifted));

   /* 图像块的空绑定：BC1 第 0 级块 (3,7) 的一段 64 KiB，两种黑洞都是一段 */
   const struct panvk_sparse_seg tile[] = {{0x1f0000, TILE, 0, 0, true}};
   check_null("tile, 2 MiB blackhole", 0x1f0000, TILE, 0x200000, tile,
              ARRAY_SIZE(tile));
   check_null("tile, 64 KiB blackhole", 0x1f0000, TILE, 0x10000, tile,
              ARRAY_SIZE(tile));

   /* 段长为 0 时不产生段 */
   struct panvk_sparse_seg segs[2];
   uint32_t got = 1;

   panvk_sparse_ops_null(0x1000, 0, 0x100000, segs, &got);
   CHECK(got == 0, "zero-size NULL bind produced %u segments", got);
}

/* 图像区域跨两块：R8G8B8A8 512x512 的区域 (128,128) 256x128，块 128x128。切出
 * 块 (1,1) 与 (2,1)，内存偏移按 64 KiB 递增；换算后两段的偏移相差 64 KiB，第二块
 * 是 vkcompute -sparse 绑定的 (256,128)，两段都通过核对。 */
static void
test_image_region(void)
{
   const struct panvk_sparse_img_region region = {
      .layer = 0,
      .x = 128,
      .y = 128,
      .z = 0,
      .width = 256,
      .height = 128,
      .depth = 1,
      .mem_offset = 0x20000,
   };
   const uint64_t expect_offset[2] = {0x50000, 0x60000};
   struct panvk_sparse_img_block blocks[2] = {{0}};
   uint32_t block_count = 0;

   CHECK(!panvk_sparse_ops_region_blocks(&region, 128, 128, 1, TILE, blocks, 1,
                                         &block_count),
         "region with cap 1 should be refused");
   CHECK(block_count == 2, "region with cap 1: %u blocks needed", block_count);
   CHECK(blocks[0].x == 0 && blocks[0].mem_offset == 0,
         "region with cap 1 wrote out[0]");

   CHECK(panvk_sparse_ops_region_blocks(&region, 128, 128, 1, TILE, blocks,
                                        ARRAY_SIZE(blocks), &block_count),
         "region: conversion refused");
   CHECK(block_count == 2, "region: %u blocks", block_count);
   if (block_count != 2)
      return;

   for (uint32_t b = 0; b < 2; b++) {
      struct panvk_sparse_seg seg = {0};
      const char *field = NULL;
      uint64_t value = 0;

      CHECK(blocks[b].x == 128 + b * 128 && blocks[b].y == 128 &&
               blocks[b].z == 0 && blocks[b].mem_offset == 0x20000 + b * TILE,
            "region block %u: (%u,%u,%u) mem 0x%" PRIx64, b, blocks[b].x,
            blocks[b].y, blocks[b].z, blocks[b].mem_offset);
      CHECK(panvk_sparse_ops_image_block(&rgba8_512, &blocks[b], &seg, &field,
                                         &value) &&
               seg.offset == expect_offset[b] && seg.size == TILE &&
               seg.mem_offset == 0x20000 + b * TILE,
            "region block %u: offset 0x%" PRIx64 " size 0x%" PRIx64
            " mem 0x%" PRIx64,
            b, seg.offset, seg.size, seg.mem_offset);
      CHECK(panvk_sparse_ops_check(&seg, 0x100000, &field, &value),
            "region block %u refused: %s 0x%" PRIx64, b,
            field ? field : "none", value);
   }
}

/* H：设备稀疏上下文建立失败的归类。第一项是开发板实测的输入：D3D12 传输在
 * 命令队列区段外拒绝建上下文（NTSTATUS 0xC000000D），kmod 折成 ret=-1。 */
static void
test_ctx_fail(void)
{
   static const struct {
      int ret;
      bool removed;
      enum panvk_sparse_ctx_fail kind;
      bool cache;
   } cases[] = {
      {-1, false, PANVK_SPARSE_CTX_FAIL_UNKNOWN, true},
      {-EACCES, false, PANVK_SPARSE_CTX_FAIL_UNKNOWN, true},
      {-ENOMEM, false, PANVK_SPARSE_CTX_FAIL_OUT_OF_MEMORY, false},
      {-ENODEV, false, PANVK_SPARSE_CTX_FAIL_DEVICE_LOST, true},
      {-1, true, PANVK_SPARSE_CTX_FAIL_DEVICE_LOST, true},
      {-12345, false, PANVK_SPARSE_CTX_FAIL_UNKNOWN, true},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      bool cache = !cases[i].cache;
      const enum panvk_sparse_ctx_fail kind =
         panvk_sparse_ops_ctx_fail(cases[i].ret, cases[i].removed, &cache);

      CHECK(kind == cases[i].kind, "H%u ret=%d removed=%u: kind %d, want %d",
            i, cases[i].ret, cases[i].removed, kind, cases[i].kind);
      CHECK(cache == cases[i].cache, "H%u ret=%d removed=%u: cache %u, want %u",
            i, cases[i].ret, cases[i].removed, cache, cases[i].cache);
   }
}

/* I：建稀疏对象时映不映射，三个布尔量的 8 种组合。开发板 D3D12 前端的保留
 * 资源固定带驻留位，是 residency=1 force=0 caller_orders=1。 */
static void
test_create_map(void)
{
   static const struct {
      bool residency;
      bool force;
      bool caller;
      enum panvk_sparse_create_map want;
   } cases[] = {
      {false, false, false, PANVK_SPARSE_CREATE_MAP_NONE},
      {false, false, true, PANVK_SPARSE_CREATE_MAP_NONE},
      {true, false, false, PANVK_SPARSE_CREATE_MAP_BLACKHOLE},
      {false, true, false, PANVK_SPARSE_CREATE_MAP_BLACKHOLE},
      {true, true, false, PANVK_SPARSE_CREATE_MAP_BLACKHOLE},
      {true, false, true, PANVK_SPARSE_CREATE_MAP_CALLER},
      {false, true, true, PANVK_SPARSE_CREATE_MAP_CALLER},
      {true, true, true, PANVK_SPARSE_CREATE_MAP_CALLER},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const enum panvk_sparse_create_map got = panvk_sparse_ops_create_map(
         cases[i].residency, cases[i].force, cases[i].caller);

      CHECK(got == cases[i].want,
            "I%u residency=%u force=%u caller_orders=%u: %d, want %d", i,
            cases[i].residency, cases[i].force, cases[i].caller, got,
            cases[i].want);
   }

   CHECK(panvk_sparse_ops_create_map(true, false, true) ==
            PANVK_SPARSE_CREATE_MAP_CALLER,
         "I board input (D3D12 reserved resource) should leave the mapping to "
         "the caller");
   CHECK(panvk_sparse_ops_create_map(true, false, false) ==
            PANVK_SPARSE_CREATE_MAP_BLACKHOLE,
         "I Vulkan program input should map to the blackhole at creation");
}

/* J：稀疏能力报不报与原因。开发板的两台设备：D3D12 内部设备（caller_orders
 * 为真）与 Vulkan 程序的设备（vkcompute -sparse，caller_orders 为假）。 */
static void
test_report(void)
{
   static const struct {
      unsigned arch;
      const char *env;
      bool has_reserve;
      bool caller;
      enum panvk_sparse_report want;
   } cases[] = {
      {9, NULL, true, false, PANVK_SPARSE_REPORT_NO_ARCH},
      {10, "0", true, false, PANVK_SPARSE_REPORT_NO_ENV},
      {10, NULL, false, false, PANVK_SPARSE_REPORT_NO_RESERVE},
      {10, NULL, true, true, PANVK_SPARSE_REPORT_CALLER_ORDERS},
      {10, NULL, true, false, PANVK_SPARSE_REPORT_DEVICE_CONTEXT},
      {10, "1", true, false, PANVK_SPARSE_REPORT_DEVICE_CONTEXT},
      {10, "", true, false, PANVK_SPARSE_REPORT_DEVICE_CONTEXT},
      {10, "1", true, true, PANVK_SPARSE_REPORT_CALLER_ORDERS},
      {10, "", true, true, PANVK_SPARSE_REPORT_CALLER_ORDERS},
      {10, "00", true, false, PANVK_SPARSE_REPORT_DEVICE_CONTEXT},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const enum panvk_sparse_report got =
         panvk_sparse_ops_report(cases[i].arch, cases[i].env,
                                 cases[i].has_reserve, cases[i].caller);
      const bool advertised = cases[i].want == PANVK_SPARSE_REPORT_CALLER_ORDERS ||
                              cases[i].want == PANVK_SPARSE_REPORT_DEVICE_CONTEXT;

      CHECK(got == cases[i].want, "J%u arch=%u env=%s: %d, want %d", i,
            cases[i].arch, cases[i].env ? cases[i].env : "(unset)", got,
            cases[i].want);
      CHECK(panvk_sparse_ops_report_advertised(got) == advertised,
            "J%u: advertised %u, want %u", i,
            panvk_sparse_ops_report_advertised(got), advertised);
   }
}

/*
 * K：绑定队列一次提交的排程（panvk_sparse_queue_run）。假回调按调用次序记事件。
 *
 * 假 bind 按真实回调的约定记两件事：csf/panvk_vX_bind_queue.c 的 bind 调
 * panvk_sparse_bind_after 并带 PANVK_SPARSE_BIND_QUEUED，panvk_sparse_update 先以
 * after 为 FenceValue 只排队地交出页表更新（kmod 的 no_cpu_wait：DoNotWait 为 0、
 * 不在 CPU 上等，kmod 一侧由 pan_wddm_kmod_update_va_test 的 test_no_cpu_wait
 * 核对），再在同一上下文上 GPU 等栅栏到达完成点。完成点 = after + 块数，每 128 项
 * 一块。回调表里没有 CPU 等待的入口，事件里也就不会出现 CPU 等待。
 */
enum fake_ev_kind {
   EV_GPU_WAIT,    /* 第 1 步：a = 对象数，b = 第一个对象的点，c = 第二个对象的点 */
   EV_CTX_SIGNAL,  /* 第 2 步：a = N */
   EV_UPDATE,      /* 第 3 步的页表更新：a = FenceValue，b = 操作数，c = DoNotWait */
   EV_CTX_WAIT,    /* 第 3 步的 GPU 等待：a = 完成点 D */
   EV_SIGNAL,      /* 第 4 步：a = 对象数，b = 第一个对象的点 */
};

struct fake_ev {
   enum fake_ev_kind kind;
   uint64_t a, b, c;
};

struct fake_queue {
   /* 输入 */
   uint32_t wait_count;
   uint64_t wait_values[4];
   uint32_t op_counts[4];      /* 每个对象的页表更新操作数 */
   uint32_t signal_count;
   uint64_t signal_values[4];
   /* 注入失败：fail_kind 这一类事件第 fail_at 次（从 0 起）回错 */
   int fail_kind;
   uint32_t fail_at;
   uint32_t fail_chunks;       /* bind 失败时已排出的块数 */
   /* 记录 */
   struct fake_ev ev[32];
   uint32_t ev_count;
   uint32_t bind_calls;
};

static void
fake_push(struct fake_queue *q, enum fake_ev_kind kind, uint64_t a, uint64_t b,
          uint64_t c)
{
   if (q->ev_count < ARRAY_SIZE(q->ev))
      q->ev[q->ev_count] = (struct fake_ev){ kind, a, b, c };
   q->ev_count++;
}

static int
fake_wait_all(void *data)
{
   struct fake_queue *q = data;

   fake_push(q, EV_GPU_WAIT, q->wait_count, q->wait_values[0],
             q->wait_count > 1 ? q->wait_values[1] : 0);
   return q->fail_kind == EV_GPU_WAIT ? -1 : 0;
}

static int
fake_signal_ctx(void *data, uint64_t value)
{
   struct fake_queue *q = data;

   fake_push(q, EV_CTX_SIGNAL, value, 0, 0);
   return q->fail_kind == EV_CTX_SIGNAL ? -19 /* -ENODEV */ : 0;
}

static int
fake_bind(void *data, uint32_t index, uint64_t after, uint64_t *done)
{
   struct fake_queue *q = data;
   const uint32_t ops = q->op_counts[index];
   const uint32_t chunks = (ops + 127) / 128;
   const bool fail = q->fail_kind == EV_UPDATE && q->fail_at == q->bind_calls;

   q->bind_calls++;
   fake_push(q, EV_UPDATE, after, ops, 0 /* DoNotWait */);
   if (fail) {
      /* 前 fail_chunks 块已排出：完成点照样交回，GPU 等待只对已排出部分发 */
      *done = after + q->fail_chunks;
      if (q->fail_chunks > 0)
         fake_push(q, EV_CTX_WAIT, *done, 0, 0);
      return -1;
   }
   *done = after + chunks;
   if (chunks > 0)
      fake_push(q, EV_CTX_WAIT, *done, 0, 0);
   return 0;
}

static int
fake_signal_all(void *data)
{
   struct fake_queue *q = data;

   fake_push(q, EV_SIGNAL, q->signal_count, q->signal_values[0], 0);
   return q->fail_kind == EV_SIGNAL ? -1 : 0;
}

static const struct panvk_sparse_queue_ops fake_ops = {
   .wait_all = fake_wait_all,
   .signal_ctx = fake_signal_ctx,
   .bind = fake_bind,
   .signal_all = fake_signal_all,
};

static uint32_t
fake_bind_count(const struct fake_queue *q)
{
   uint32_t n = 0;

   while (n < ARRAY_SIZE(q->op_counts) && q->op_counts[n] != 0)
      n++;
   return n;
}

static int
fake_run(struct fake_queue *q, uint64_t *point,
         enum panvk_sparse_queue_step *step, uint32_t *index)
{
   return panvk_sparse_queue_run(&fake_ops, q, q->wait_count,
                                 fake_bind_count(q), q->signal_count, point,
                                 step, index);
}

static void
check_events(const char *name, const struct fake_queue *q,
             const struct fake_ev *want, uint32_t want_count)
{
   CHECK(q->ev_count == want_count, "%s: %u events, want %u", name,
         q->ev_count, want_count);
   for (uint32_t i = 0; i < want_count && i < q->ev_count; i++) {
      CHECK(q->ev[i].kind == want[i].kind && q->ev[i].a == want[i].a &&
               q->ev[i].b == want[i].b && q->ev[i].c == want[i].c,
            "%s: event %u = {%d, %" PRIu64 ", %" PRIu64 ", %" PRIu64
            "}, want {%d, %" PRIu64 ", %" PRIu64 ", %" PRIu64 "}",
            name, i, q->ev[i].kind, q->ev[i].a, q->ev[i].b, q->ev[i].c,
            want[i].kind, want[i].a, want[i].b, want[i].c);
   }
}

/* 运行时对二值信号量的换算（vulkan/runtime/vk_sync.c 的 vk_sync_wait_unwrap 与
 * vk_sync_signal_unwrap）：等待落在 next_point，信号先把 next_point 加一再落在
 * 新值。绑定队列收到的就是换算后的（底层时间线，点）。 */
static uint64_t
binary_wait_point(uint64_t next_point)
{
   return next_point;
}

static uint64_t
binary_signal_point(uint64_t *next_point)
{
   return ++*next_point;
}

static void
test_queue_run(void)
{
   enum panvk_sparse_queue_step step;
   uint32_t index;
   uint64_t point;
   int ret;

   /* K1：两个等待信号量（时间线，点 5、7），一个缓冲绑定（2 项），一个信号
    * 信号量（点 9）与一个栅栏；稀疏上下文的当前点 4。 */
   {
      struct fake_queue q = {
         .wait_count = 2, .wait_values = {5, 7},
         .op_counts = {2},
         .signal_count = 2, .signal_values = {9, 0},
         .fail_kind = -1,
      };
      const struct fake_ev want[] = {
         {EV_GPU_WAIT, 2, 5, 7},
         {EV_CTX_SIGNAL, 5, 0, 0},
         {EV_UPDATE, 5, 2, 0},
         {EV_CTX_WAIT, 6, 0, 0},
         {EV_SIGNAL, 2, 9, 0},
      };

      point = 4;
      ret = fake_run(&q, &point, &step, &index);
      CHECK(ret == 0 && step == PANVK_SPARSE_QUEUE_STEP_NONE,
            "K1: ret %d step %d", ret, step);
      CHECK(point == 6, "K1: point %" PRIu64 ", want 6", point);
      check_events("K1", &q, want, ARRAY_SIZE(want));
   }

   /* K2：没有等待信号量时省去第 1 步与稀疏栅栏的信号，更新以当前点为同步点。 */
   {
      struct fake_queue q = {
         .op_counts = {1},
         .signal_count = 1, .signal_values = {3},
         .fail_kind = -1,
      };
      const struct fake_ev want[] = {
         {EV_UPDATE, 6, 1, 0},
         {EV_CTX_WAIT, 7, 0, 0},
         {EV_SIGNAL, 1, 3, 0},
      };

      point = 6;
      ret = fake_run(&q, &point, &step, &index);
      CHECK(ret == 0 && point == 7, "K2: ret %d point %" PRIu64, ret, point);
      check_events("K2", &q, want, ARRAY_SIZE(want));
   }

   /* K3：没有信号对象时省去第 4 步；当前点从 0 起（上下文刚建）。 */
   {
      struct fake_queue q = {
         .wait_count = 1, .wait_values = {1},
         .op_counts = {1},
         .fail_kind = -1,
      };
      const struct fake_ev want[] = {
         {EV_GPU_WAIT, 1, 1, 0},
         {EV_CTX_SIGNAL, 1, 0, 0},
         {EV_UPDATE, 1, 1, 0},
         {EV_CTX_WAIT, 2, 0, 0},
      };

      point = 0;
      ret = fake_run(&q, &point, &step, &index);
      CHECK(ret == 0 && point == 2, "K3: ret %d point %" PRIu64, ret, point);
      check_events("K3", &q, want, ARRAY_SIZE(want));
   }

   /* K4：一次 vkQueueBindSparse 两个 VkBindSparseInfo（运行时拆成两次提交）：
    * 两组依次，第二组的 N 接在第一组的完成点之后。 */
   {
      struct fake_queue q1 = {
         .wait_count = 1, .wait_values = {1},
         .op_counts = {1},
         .signal_count = 1, .signal_values = {2},
         .fail_kind = -1,
      };
      struct fake_queue q2 = {
         .wait_count = 1, .wait_values = {2},
         .op_counts = {1},
         .signal_count = 1, .signal_values = {3},
         .fail_kind = -1,
      };
      const struct fake_ev want1[] = {
         {EV_GPU_WAIT, 1, 1, 0},
         {EV_CTX_SIGNAL, 11, 0, 0},
         {EV_UPDATE, 11, 1, 0},
         {EV_CTX_WAIT, 12, 0, 0},
         {EV_SIGNAL, 1, 2, 0},
      };
      const struct fake_ev want2[] = {
         {EV_GPU_WAIT, 1, 2, 0},
         {EV_CTX_SIGNAL, 13, 0, 0},
         {EV_UPDATE, 13, 1, 0},
         {EV_CTX_WAIT, 14, 0, 0},
         {EV_SIGNAL, 1, 3, 0},
      };

      point = 10;
      ret = fake_run(&q1, &point, &step, &index);
      CHECK(ret == 0 && point == 12, "K4a: ret %d point %" PRIu64, ret, point);
      ret = fake_run(&q2, &point, &step, &index);
      CHECK(ret == 0 && point == 14, "K4b: ret %d point %" PRIu64, ret, point);
      check_events("K4a", &q1, want1, ARRAY_SIZE(want1));
      check_events("K4b", &q2, want2, ARRAY_SIZE(want2));
   }

   /* K5：二值信号量（vk_sync_binary 包装），换算前 next_point 为 3：等待的点是
    * 3；同一次提交信号另一个二值信号量（next_point 为 8），点是 9。
    *
    * 本例只核排程收到换算后的（底层时间线，点）时照原样交给 GPU 等待与 GPU 信号，
    * 期望值与输入同出自 binary_wait_point、binary_signal_point，不核换算本身。
    * 换算由运行时负责：vulkan/runtime/vk_sync.c 的 vk_sync_wait_unwrap 与
    * vk_sync_signal_unwrap 在绑定队列收到提交之前把二值包装换成底层对象与点。 */
   {
      uint64_t signal_next = 8;
      struct fake_queue q = {
         .wait_count = 1, .wait_values = {binary_wait_point(3)},
         .op_counts = {1},
         .signal_count = 1,
         .signal_values = {binary_signal_point(&signal_next)},
         .fail_kind = -1,
      };
      const struct fake_ev want[] = {
         {EV_GPU_WAIT, 1, 3, 0},
         {EV_CTX_SIGNAL, 21, 0, 0},
         {EV_UPDATE, 21, 1, 0},
         {EV_CTX_WAIT, 22, 0, 0},
         {EV_SIGNAL, 1, 9, 0},
      };

      point = 20;
      ret = fake_run(&q, &point, &step, &index);
      CHECK(ret == 0 && point == 22 && signal_next == 9,
            "K5: ret %d point %" PRIu64 " next_point %" PRIu64, ret, point,
            signal_next);
      check_events("K5", &q, want, ARRAY_SIZE(want));
   }

   /* K6：一次提交两个对象，第二个 130 项（两块）：第二个以第一个的完成点为同步
    * 点；全部信号排在最后一次 GPU 等待之后。 */
   {
      struct fake_queue q = {
         .wait_count = 1, .wait_values = {4},
         .op_counts = {3, 130},
         .signal_count = 1, .signal_values = {5},
         .fail_kind = -1,
      };
      const struct fake_ev want[] = {
         {EV_GPU_WAIT, 1, 4, 0},
         {EV_CTX_SIGNAL, 1, 0, 0},
         {EV_UPDATE, 1, 3, 0},
         {EV_CTX_WAIT, 2, 0, 0},
         {EV_UPDATE, 2, 130, 0},
         {EV_CTX_WAIT, 4, 0, 0},
         {EV_SIGNAL, 1, 5, 0},
      };

      point = 0;
      ret = fake_run(&q, &point, &step, &index);
      CHECK(ret == 0 && point == 4, "K6: ret %d point %" PRIu64, ret, point);
      check_events("K6", &q, want, ARRAY_SIZE(want));
   }

   /* K7：有等待、没有绑定（只有信号）：不信号稀疏栅栏，当前点不动。 */
   {
      struct fake_queue q = {
         .wait_count = 1, .wait_values = {6},
         .signal_count = 1, .signal_values = {7},
         .fail_kind = -1,
      };
      const struct fake_ev want[] = {
         {EV_GPU_WAIT, 1, 6, 0},
         {EV_SIGNAL, 1, 7, 0},
      };

      point = 9;
      ret = fake_run(&q, &point, &step, &index);
      CHECK(ret == 0 && point == 9, "K7: ret %d point %" PRIu64, ret, point);
      check_events("K7", &q, want, ARRAY_SIZE(want));
   }

   /* K8：只有信号（vkQueueWaitIdle 与只带栅栏的 vkQueueBindSparse）。 */
   {
      struct fake_queue q = {
         .signal_count = 1, .signal_values = {1},
         .fail_kind = -1,
      };
      const struct fake_ev want[] = {
         {EV_SIGNAL, 1, 1, 0},
      };

      point = 3;
      ret = fake_run(&q, &point, &step, &index);
      CHECK(ret == 0 && point == 3, "K8: ret %d point %" PRIu64, ret, point);
      check_events("K8", &q, want, ARRAY_SIZE(want));
   }

   /* K9：GPU 等待发不出去：后面一步都不做，当前点不动。 */
   {
      struct fake_queue q = {
         .wait_count = 1, .wait_values = {1},
         .op_counts = {1},
         .signal_count = 1, .signal_values = {2},
         .fail_kind = EV_GPU_WAIT,
      };

      point = 5;
      ret = fake_run(&q, &point, &step, &index);
      CHECK(ret == -1 && step == PANVK_SPARSE_QUEUE_STEP_WAIT && point == 5 &&
               q.ev_count == 1,
            "K9: ret %d step %d point %" PRIu64 " events %u", ret, step, point,
            q.ev_count);
   }

   /* K10：稀疏栅栏的信号发不出去（设备已移除）：返回原语的码，不排更新，当前点
    * 不动。 */
   {
      struct fake_queue q = {
         .wait_count = 1, .wait_values = {1},
         .op_counts = {1},
         .signal_count = 1, .signal_values = {2},
         .fail_kind = EV_CTX_SIGNAL,
      };

      point = 5;
      ret = fake_run(&q, &point, &step, &index);
      CHECK(ret == -19 && step == PANVK_SPARSE_QUEUE_STEP_CTX_SIGNAL &&
               point == 5 && q.ev_count == 2,
            "K10: ret %d step %d point %" PRIu64 " events %u", ret, step,
            point, q.ev_count);
   }

   /* K11：第二个对象的第 2 块回错、第 1 块已排出：当前点推进到已排出部分的
    * 完成点，不再信号；失败下标是 1。 */
   {
      struct fake_queue q = {
         .op_counts = {1, 200},
         .signal_count = 1, .signal_values = {2},
         .fail_kind = EV_UPDATE, .fail_at = 1, .fail_chunks = 1,
      };
      const struct fake_ev want[] = {
         {EV_UPDATE, 5, 1, 0},
         {EV_CTX_WAIT, 6, 0, 0},
         {EV_UPDATE, 6, 200, 0},
         {EV_CTX_WAIT, 7, 0, 0},
      };

      point = 5;
      ret = fake_run(&q, &point, &step, &index);
      CHECK(ret == -1 && step == PANVK_SPARSE_QUEUE_STEP_BIND && index == 1 &&
               point == 7,
            "K11: ret %d step %d index %u point %" PRIu64, ret, step, index,
            point);
      check_events("K11", &q, want, ARRAY_SIZE(want));
   }

   /* K12：一块都没排出就回错：当前点不动。 */
   {
      struct fake_queue q = {
         .op_counts = {1},
         .fail_kind = EV_UPDATE, .fail_at = 0, .fail_chunks = 0,
      };

      point = 5;
      ret = fake_run(&q, &point, &step, &index);
      CHECK(ret == -1 && step == PANVK_SPARSE_QUEUE_STEP_BIND && index == 0 &&
               point == 5 && q.ev_count == 1,
            "K12: ret %d step %d point %" PRIu64 " events %u", ret, step,
            point, q.ev_count);
   }

   /* K13：信号对象的信号发不出去：页表更新与 GPU 等待已排出，当前点推进。 */
   {
      struct fake_queue q = {
         .op_counts = {1},
         .signal_count = 1, .signal_values = {2},
         .fail_kind = EV_SIGNAL,
      };

      point = 5;
      ret = fake_run(&q, &point, &step, &index);
      CHECK(ret == -1 && step == PANVK_SPARSE_QUEUE_STEP_SIGNAL && point == 6 &&
               q.ev_count == 3,
            "K13: ret %d step %d point %" PRIu64 " events %u", ret, step,
            point, q.ev_count);
   }

   /* K14：当前点已到上限：不信号稀疏栅栏、不排更新，返回 -ERANGE。 */
   {
      struct fake_queue q = {
         .wait_count = 1, .wait_values = {1},
         .op_counts = {1},
         .fail_kind = -1,
      };

      point = PANVK_SPARSE_QUEUE_POINT_MAX;
      ret = fake_run(&q, &point, &step, &index);
      CHECK(ret == -ERANGE && step == PANVK_SPARSE_QUEUE_STEP_POINT &&
               point == PANVK_SPARSE_QUEUE_POINT_MAX && q.ev_count == 1,
            "K14: ret %d step %d events %u", ret, step, q.ev_count);
   }

   /* K15：每一步都有名字（原因行用），NONE 以外的名字不重复。 */
   for (int s = PANVK_SPARSE_QUEUE_STEP_WAIT; s <= PANVK_SPARSE_QUEUE_STEP_SIGNAL;
        s++) {
      for (int t = s + 1; t <= PANVK_SPARSE_QUEUE_STEP_SIGNAL; t++)
         CHECK(strcmp(panvk_sparse_queue_step_name(s),
                      panvk_sparse_queue_step_name(t)) != 0,
               "K15: steps %d and %d share a name", s, t);
   }
}

int
main(void)
{
   test_image_block();
   test_image_block_refused();
   test_check();
   test_null();
   test_image_region();
   test_ctx_fail();
   test_create_map();
   test_report();
   test_queue_run();

   if (failures) {
      printf("panvk_sparse_ops: %d check(s) failed\n", failures);
      return 1;
   }

   printf("panvk_sparse_ops: all checks passed\n");
   return 0;
}
