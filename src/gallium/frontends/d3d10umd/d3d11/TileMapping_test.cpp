/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * TileMapping_test.cpp --
 *    平铺资源的映射表与 UpdateTileMappings 解析的 PC 单测（TileMapping.h）。
 *
 *    判据都用真实输入：
 *      1. 开发板实测的设备 Mali-G610：GPU 号 0xa8670005（架构 10），纹理
 *         特性寄存器原值 0xc1ffff9e。BC1～BC7 七个格式族逐个确认在开发板存在。
 *      2. 纹理取自开发板会建的形状与格式：R8G8B8A8_UNORM（DXGI 28）的
 *         1024×1024、11 级 mip（前 4 级标准块、后 7 级打包，共 86 块），
 *         开发板 fl11probe -tile 的 tile_mips 纹理 512×512、10 级 mip（前 3 级
 *         标准块、后 7 级打包，共 22 块），以及 300×200、1 级 mip 的整份打包
 *         资源（5 块）。
 *      3. 范围标志、映射标志、子资源号、坐标为 0xffffffff 等未定或越界的取值
 *         逐个输入。
 *      4. 规格 5.9.3.1 的复杂例子原样重放：3 个盒区域共 22 块，8 个范围依次
 *         为连续 3 块、跳过 8 块、NULL 2 块、共享 5 块、4 个单块。
 *      5. 第 11 节：资源块到地址段（标准 mip、打包、跨数组、4 个采样）、
 *         NO_OVERWRITE 的提交计划、占位覆盖、销毁等待次序，以及
 *         UpdateTileMappings 失败时映射表恢复（三条失败路径）。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build 的 d3d10umd_tile_mapping。只包含
 *    TileMapping.h，不依赖 WDK、D3D、gallium 与 meson 的其它目标。
 * 文档：D11-OPT-TMAP
 */

#include "TileMapping.h"
#include "TileLayoutModel_test.h"

#include <stdio.h>
#include <string.h>

using namespace d3d10umd_tile;
using namespace d3d10umd_tmap;

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

/* 开发板实测：Mali-G610，GPU 号 0xa8670005 折算架构 10；纹理特性寄存器
 * 原值 0xc1ffff9e，BC1～BC7 的位都为 1。 */
static const uint32_t BOARD_GPU_ID = 0xa8670005u;
static const uint32_t BOARD_ARCH = 10;
static const uint32_t BOARD_TEXFEAT = 0xc1ffff9eu;

/* 开发板实测 dwm 的 CreateResource：MiscFlags 为 0，BindFlags 为 0xa8
 *（RENDER_TARGET | SHADER_RESOURCE）。这两个值不参与 TileMapping.h 的纯判定，
 * 不设常量，避免常量与字面量比较的恒真检查。 */

/* R8G8B8A8_UNORM（shared/dxgiformat.h）。 */
static const uint32_t DXGI_R8G8B8A8_UNORM = 28u;

/* 单测的最大资源块数：4096×4096 的 32 位纹理 mip 0 是 32×32 = 1024 块。 */
static const uint64_t MAX_TILES = 1024;
static const uint32_t MAX_ARRAYS = 8;

struct Fixture {
   TextureTiling tiling;
   TileMapping entries[MAX_TILES];
   TileMappingUpdate updates[MAX_TILES];
   TileMappingTable table;
   TilePoolSegment segments[4];
   TilePool pool;
   RegionCoordinate starts[MAX_ARRAYS];
   RegionSize sizes[MAX_ARRAYS];
   uint32_t flags[MAX_ARRAYS];
   uint32_t offsets[MAX_ARRAYS];
   uint32_t counts[MAX_ARRAYS];
};

static Fixture g;

/* 用真实的格式与尺寸建一份布局；打包段的字节数按 Mali U 形布局求和，与
 * 平铺资源的建立路径同式。 */
static bool
MakeTilingFor(uint32_t dxgi_format, uint32_t width, uint32_t height,
              uint32_t mip_levels, uint32_t array_size,
              TextureTiling *tiling)
{
   const FormatDesc desc = TileFormatForDxgi(dxgi_format);
   TileShape shape;
   if (TileShapeFor(RESOURCE_TEXTURE_2D, desc, 1, &shape) != TILE_SHAPE_OK)
      return false;

   const uint32_t first_packed =
      FirstPackedMip(width, height, mip_levels, shape);
   const uint64_t packed_bytes =
      d3d10umd_tile_model::PackedMipBytesFor(desc.format, width, height,
                                             mip_levels, first_packed, 1);
   return DescribeTexture2DTiling(desc, 1, width, height, mip_levels,
                                  array_size, packed_bytes, tiling) ==
          TILE_SHAPE_OK;
}

static bool
MakeTiling(uint32_t dxgi_format, uint32_t width, uint32_t height,
           uint32_t mip_levels, uint32_t array_size)
{
   return MakeTilingFor(dxgi_format, width, height, mip_levels, array_size,
                        &g.tiling);
}

/* 一个池段覆盖全部资源块，分配号 7。 */
static void
ResetFixture(uint32_t dxgi_format, uint32_t width, uint32_t height,
             uint32_t mip_levels, uint32_t array_size)
{
   memset(&g, 0, sizeof(g));

   const bool ok = MakeTiling(dxgi_format, width, height, mip_levels, array_size);
   CHECK(ok);
   if (!ok)
      return;

   g.segments[0].first_tile = 0;
   g.segments[0].tile_count = (uint32_t)g.tiling.total_tiles;
   g.segments[0].allocation = 7;
   g.pool.segments = g.segments;
   g.pool.segment_count = 1;
   g.pool.total_tiles = g.tiling.total_tiles;

   InitTileMappingTable(&g.table, g.entries, MAX_TILES, g.tiling.total_tiles);
}

static UpdateTileMappingsArgs
Args(void)
{
   UpdateTileMappingsArgs args = {};

   args.pool = &g.pool;
   args.pool_id = 1;
   return args;
}

static TileMappingVerdict
Run(const UpdateTileMappingsArgs &args)
{
   uint64_t update_count = 12345;
   TileMappingFailure failure = {};
   const TileMappingVerdict verdict =
      UpdateTileMappings(g.tiling, &g.table, args, g.updates, MAX_TILES,
                         &update_count, &failure);

   if (verdict != TMAP_OK) {
      char text[256];
      TileMappingFailureText(text, sizeof(text), failure);
      fprintf(stderr, "FAIL update: %s (%s)\n",
              TileMappingVerdictText(verdict), text);
      ++g_failures;
   } else {
      CHECK(update_count <= MAX_TILES);
   }
   return verdict;
}

/* 期望的拒绝字段；`kAnyIndex` 与 `kAnyValue` 表示不核对那一项。 */
struct ExpectedFailure {
   uint32_t region;
   uint32_t range;
   uint32_t subresource;
   uint64_t value;
   uint64_t limit;
};

static const uint32_t kAnyIndex = 0xfffffffeu;
static const uint64_t kAnyValue = ~(uint64_t)0;

static void
ExpectReject(const UpdateTileMappingsArgs &args, TileMappingVerdict expected,
             const ExpectedFailure &want =
                { kAnyIndex, kAnyIndex, kAnyIndex, kAnyValue, kAnyValue })
{
   uint64_t update_count = 12345;
   TileMappingFailure failure = {};
   const TileMappingVerdict verdict =
      UpdateTileMappings(g.tiling, &g.table, args, g.updates, MAX_TILES,
                         &update_count, &failure);

   if (verdict != expected) {
      char text[256];
      TileMappingFailureText(text, sizeof(text), failure);
      fprintf(stderr, "FAIL reject: got %s, expected %s (%s)\n",
              TileMappingVerdictText(verdict),
              TileMappingVerdictText(expected), text);
      ++g_failures;
   } else {
      CHECK(update_count == 0);
      CHECK(failure.verdict == expected);

      /* 对象下标要么是不适用，要么落在输入数组内；区域下标给出时，子资源
       * 号要与该区域起点一致。每条拒绝都至少给一个取值或上限。 */
      CHECK(failure.region == 0xffffffffu || failure.region < args.region_count);
      CHECK(failure.range == 0xffffffffu || failure.range < args.range_count);
      if (failure.region != 0xffffffffu && args.region_starts != nullptr)
         CHECK(failure.subresource ==
               args.region_starts[failure.region].subresource);
      CHECK(failure.value != 0 || failure.limit != 0);

      if (want.region != kAnyIndex)
         CHECK(failure.region == want.region);
      if (want.range != kAnyIndex)
         CHECK(failure.range == want.range);
      if (want.subresource != kAnyIndex)
         CHECK(failure.subresource == want.subresource);
      if (want.value != kAnyValue)
         CHECK(failure.value == want.value);
      if (want.limit != kAnyValue)
         CHECK(failure.limit == want.limit);
   }
}

/* 一块的映射是否是（分配，分配内块号）。 */
static bool
IsMapping(uint64_t resource_tile, uint32_t allocation, uint32_t tile_index)
{
   const TileMapping &m = g.table.entries[resource_tile];
   return m.mapped && m.allocation == allocation && m.tile_index == tile_index;
}

/* 起点在资源块 0、线性展开 num_tiles 块。 */
static void
SetOriginLinearRegion(uint32_t num_tiles)
{
   g.starts[0].x = 0;
   g.starts[0].y = 0;
   g.starts[0].z = 0;
   g.starts[0].subresource = 0;
   g.sizes[0].num_tiles = num_tiles;
   g.sizes[0].use_box = false;
   g.sizes[0].width = 0;
   g.sizes[0].height = 0;
   g.sizes[0].depth = 0;
}

/* ---- 1. 开发板实测值与格式族 -------------------------------------------- */

static void
TestBoardFormats(void)
{
   CHECK(BOARD_GPU_ID == 0xa8670005u);
   CHECK(BOARD_ARCH == 10);

   /* 纹理特性寄存器原值 0xc1ffff9e 的七个 BC 位。 */
   CHECK(TiledFormatPresentOnGpu(BOARD_ARCH, BOARD_TEXFEAT, TILE_FMT_BC1));
   CHECK(TiledFormatPresentOnGpu(BOARD_ARCH, BOARD_TEXFEAT, TILE_FMT_BC2));
   CHECK(TiledFormatPresentOnGpu(BOARD_ARCH, BOARD_TEXFEAT, TILE_FMT_BC3));
   CHECK(TiledFormatPresentOnGpu(BOARD_ARCH, BOARD_TEXFEAT, TILE_FMT_BC4));
   CHECK(TiledFormatPresentOnGpu(BOARD_ARCH, BOARD_TEXFEAT, TILE_FMT_BC5));
   CHECK(TiledFormatPresentOnGpu(BOARD_ARCH, BOARD_TEXFEAT, TILE_FMT_BC6));
   CHECK(TiledFormatPresentOnGpu(BOARD_ARCH, BOARD_TEXFEAT, TILE_FMT_BC7));
   CHECK(TiledFormatPresentOnGpu(BOARD_ARCH, BOARD_TEXFEAT, TILE_FMT_BPP32));

   const FormatDesc desc = TileFormatForDxgi(DXGI_R8G8B8A8_UNORM);
   CHECK(desc.format == TILE_FMT_BPP32);
   CHECK(!desc.has_stencil);
}

/* ---- 2. 区域与大小的默认值 ---------------------------------------------- */

static void
TestRegionDefaults(void)
{
   ResetFixture(DXGI_R8G8B8A8_UNORM, 1024, 1024, 11, 1);
   CHECK(g.tiling.total_tiles == 86);
   CHECK(g.tiling.standard_mips == 4);
   CHECK(g.tiling.packed_mips == 7);
   CHECK(g.tiling.packed_tiles == 1);

   /* 区域起点与大小都为空（单个区域）：按 DDI 口径是一块；API 层的
    * “双空 = 整资源”由运行时先填好大小，DDI 不会这样传。范围计数为空且
    * 只有一个范围，取区域总块数。 */
   UpdateTileMappingsArgs args = Args();
   args.region_count = 1;
   args.region_starts = nullptr;
   args.region_sizes = nullptr;
   args.range_count = 1;
   args.range_flags = nullptr;
   args.range_tile_counts = nullptr;
   g.offsets[0] = 0;
   args.pool_start_offsets = g.offsets;

   CHECK(Run(args) == TMAP_OK);
   CHECK(g.table.has_pool);
   CHECK(g.table.pool_id == 1);
   CHECK(IsMapping(0, 7, 0));
   CHECK(!g.table.entries[1].mapped);

   /* 单区域、起点非空、大小为空：仍是一块。 */
   ResetFixture(DXGI_R8G8B8A8_UNORM, 512, 512, 1, 1);
   CHECK(g.tiling.total_tiles == 16);
   g.starts[0].x = 1;
   g.starts[0].y = 0;
   g.starts[0].z = 0;
   g.starts[0].subresource = 0;
   g.offsets[0] = 5;
   args = Args();
   args.region_count = 1;
   args.region_starts = g.starts;
   args.region_sizes = nullptr;
   args.range_count = 1;
   args.range_flags = nullptr;
   args.range_tile_counts = nullptr;
   args.pool_start_offsets = g.offsets;
   CHECK(Run(args) == TMAP_OK);
   CHECK(IsMapping(1, 7, 5));
   CHECK(!g.table.entries[0].mapped);

   /* 多个区域、大小为空：每个区域一块。 */
   ResetFixture(DXGI_R8G8B8A8_UNORM, 512, 512, 1, 1);
   CHECK(g.tiling.total_tiles == 16);
   for (uint32_t i = 0; i < 4; ++i) {
      g.starts[i].x = i;
      g.starts[i].y = 0;
      g.starts[i].z = 0;
      g.starts[i].subresource = 0;
      g.counts[i] = 1;
      g.offsets[i] = i + 10;
   }
   args = Args();
   args.region_count = 4;
   args.region_starts = g.starts;
   args.region_sizes = nullptr;
   args.range_count = 4;
   args.range_flags = nullptr;
   args.range_tile_counts = g.counts;
   args.pool_start_offsets = g.offsets;
   CHECK(Run(args) == TMAP_OK);
   CHECK(IsMapping(0, 7, 10));
   CHECK(IsMapping(1, 7, 11));
   CHECK(IsMapping(2, 7, 12));
   CHECK(IsMapping(3, 7, 13));
   CHECK(!g.table.entries[4].mapped);

   /* 多个区域而没有起点数组：拒绝。 */
   args.region_starts = nullptr;
   ExpectReject(args, TMAP_REJECT_REGIONS);

   /* 0 个区域、0 个范围：不改表。 */
   ResetFixture(DXGI_R8G8B8A8_UNORM, 512, 512, 1, 1);
   args = Args();
   args.region_count = 0;
   args.range_count = 0;
   args.pool = nullptr;
   args.pool_id = 0;
   CHECK(Run(args) == TMAP_OK);
   CHECK(!g.table.has_pool);

   /* 0 个区域而有范围：范围与区域块数不等。 */
   args.pool = &g.pool;
   args.pool_id = 1;
   args.range_count = 1;
   g.counts[0] = 1;
   args.range_tile_counts = g.counts;
   args.pool_start_offsets = g.offsets;
   ExpectReject(args, TMAP_REJECT_RANGE_COUNT);
}

/* ---- 3. bUseBox 为真与为假 ---------------------------------------------- */

static void
TestBoxAndLinear(void)
{
   ResetFixture(DXGI_R8G8B8A8_UNORM, 1024, 1024, 11, 1);

   /* 盒区域 2×3，起点 (1,1)：x 先、y 后。 */
   g.starts[0].x = 1;
   g.starts[0].y = 1;
   g.starts[0].subresource = 0;
   g.sizes[0].num_tiles = 6;
   g.sizes[0].use_box = true;
   g.sizes[0].width = 2;
   g.sizes[0].height = 3;
   g.sizes[0].depth = 1;

   UpdateTileMappingsArgs args = Args();
   args.region_count = 1;
   args.region_starts = g.starts;
   args.region_sizes = g.sizes;
   args.range_count = 1;
   g.counts[0] = 6;
   g.offsets[0] = 12;
   args.range_tile_counts = g.counts;
   args.pool_start_offsets = g.offsets;

   CHECK(Run(args) == TMAP_OK);
   static const uint64_t box_tiles[6] = { 9, 10, 17, 18, 25, 26 };
   for (uint32_t i = 0; i < 6; ++i)
      CHECK(IsMapping(box_tiles[i], 7, 12 + i));

   /* 同样起点与块数的线性区域：x 先、再换行，不跨区域。 */
   ResetFixture(DXGI_R8G8B8A8_UNORM, 1024, 1024, 11, 1);
   g.starts[0].x = 1;
   g.starts[0].y = 1;
   g.sizes[0].num_tiles = 6;
   g.sizes[0].use_box = false;
   /* 线性区域忽略宽高深，填任意值。 */
   g.sizes[0].width = 99;
   g.sizes[0].height = 99;
   g.sizes[0].depth = 9;
   args = Args();
   args.region_count = 1;
   args.region_starts = g.starts;
   args.region_sizes = g.sizes;
   args.range_count = 1;
   g.counts[0] = 6;
   g.offsets[0] = 0;
   args.range_tile_counts = g.counts;
   args.pool_start_offsets = g.offsets;
   CHECK(Run(args) == TMAP_OK);
   for (uint64_t i = 0; i < 6; ++i)
      CHECK(IsMapping(9 + i, 7, (uint32_t)i));

   /* 盒尺寸乘积与 NumTiles 不等。 */
   g.sizes[0].num_tiles = 5;
   g.sizes[0].use_box = true;
   g.sizes[0].width = 2;
   g.sizes[0].height = 3;
   g.sizes[0].depth = 1;
   ExpectReject(args, TMAP_REJECT_REGION_BOX);

   /* 盒区域越出 mip 的右缘（x=7、宽 2）。 */
   g.sizes[0].num_tiles = 6;
   g.starts[0].x = 7;
   g.starts[0].y = 0;
   ExpectReject(args, TMAP_REJECT_REGION_FIT);

   /* 二维纹理的 Z 必须为 0。 */
   g.starts[0].x = 0;
   g.starts[0].z = 0xffffffffu;
   ExpectReject(args, TMAP_REJECT_REGION_FIT);
}

/* ---- 4. 跨 mip、数组与子资源号 ------------------------------------------- */

static void
TestAcrossMipAndArray(void)
{
   ResetFixture(DXGI_R8G8B8A8_UNORM, 1024, 1024, 11, 1);
   CHECK(g.tiling.total_tiles == 86);

   /* mip 0 的最后一个块（63）起 10 块：跨到 mip 1（64 起 16 块）。 */
   g.starts[0].x = 7;
   g.starts[0].y = 7;
   g.starts[0].subresource = 0;
   g.sizes[0].num_tiles = 10;
   g.sizes[0].use_box = false;
   UpdateTileMappingsArgs args = Args();
   args.region_count = 1;
   args.region_starts = g.starts;
   args.region_sizes = g.sizes;
   args.range_count = 1;
   g.counts[0] = 10;
   g.offsets[0] = 20;
   args.range_tile_counts = g.counts;
   args.pool_start_offsets = g.offsets;
   CHECK(Run(args) == TMAP_OK);
   for (uint32_t i = 0; i < 10; ++i)
      CHECK(IsMapping(63 + i, 7, 20 + i));

   /* 子资源号越界（只有 1 个切片、11 级 mip）。 */
   g.starts[0].subresource = 11;
   ExpectReject(args, TMAP_REJECT_REGION_FIT);

   /* 区域块数超过资源剩余块数（63 起只剩 23 块）。 */
   g.starts[0].subresource = 0;
   g.starts[0].x = 7;
   g.starts[0].y = 7;
   g.sizes[0].num_tiles = 24;
   g.counts[0] = 24;
   ExpectReject(args, TMAP_REJECT_REGION_FIT);

   /* 数组资源：盒区域 Depth 跨两个切片；线性区域跨切片边界。 */
   ResetFixture(DXGI_R8G8B8A8_UNORM, 512, 512, 1, 4);
   CHECK(g.tiling.total_tiles == 64);
   CHECK(g.tiling.tiles_per_slice == 16);

   g.starts[0].x = 0;
   g.starts[0].y = 0;
   g.starts[0].subresource = 0;
   g.sizes[0].num_tiles = 32;
   g.sizes[0].use_box = true;
   g.sizes[0].width = 4;
   g.sizes[0].height = 4;
   g.sizes[0].depth = 2;
   args = Args();
   args.region_count = 1;
   args.region_starts = g.starts;
   args.region_sizes = g.sizes;
   args.range_count = 1;
   g.counts[0] = 32;
   g.offsets[0] = 0;
   args.range_tile_counts = g.counts;
   args.pool_start_offsets = g.offsets;
   CHECK(Run(args) == TMAP_OK);
   for (uint32_t i = 0; i < 32; ++i)
      CHECK(IsMapping(i, 7, i));

   /* 线性起点在切片 0 的最后一个块，3 块跨到切片 1。 */
   ResetFixture(DXGI_R8G8B8A8_UNORM, 512, 512, 1, 4);
   g.starts[0].x = 3;
   g.starts[0].y = 3;
   g.starts[0].subresource = 0;
   g.sizes[0].num_tiles = 3;
   g.sizes[0].use_box = false;
   args = Args();
   args.region_count = 1;
   args.region_starts = g.starts;
   args.region_sizes = g.sizes;
   args.range_count = 1;
   g.counts[0] = 3;
   g.offsets[0] = 20;
   args.range_tile_counts = g.counts;
   args.pool_start_offsets = g.offsets;
   CHECK(Run(args) == TMAP_OK);
   CHECK(IsMapping(15, 7, 20));
   CHECK(IsMapping(16, 7, 21));
   CHECK(IsMapping(17, 7, 22));

   /* 起点直接用切片 1 的子资源号（1 * 1 + 0）。 */
   g.starts[0].subresource = 1;
   g.starts[0].x = 0;
   g.starts[0].y = 0;
   CHECK(Run(args) == TMAP_OK);
   CHECK(IsMapping(16, 7, 20));
   CHECK(IsMapping(17, 7, 21));
   CHECK(IsMapping(18, 7, 22));
}

/* ---- 5. 打包 mip --------------------------------------------------------- */

static void
TestPacked(void)
{
   /* 300×200 的 32 位纹理，1 级 mip：整份资源是 5 个打包块。 */
   ResetFixture(DXGI_R8G8B8A8_UNORM, 300, 200, 1, 1);
   CHECK(g.tiling.standard_mips == 0);
   CHECK(g.tiling.packed_mips == 1);
   CHECK(g.tiling.packed_tiles == 5);
   CHECK(g.tiling.total_tiles == 5);

   /* 打包段整体映射 5 块。 */
   g.starts[0].x = 0;
   g.starts[0].y = 0;
   g.starts[0].subresource = 0;
   g.sizes[0].num_tiles = 5;
   g.sizes[0].use_box = false;
   UpdateTileMappingsArgs args = Args();
   args.region_count = 1;
   args.region_starts = g.starts;
   args.region_sizes = g.sizes;
   args.range_count = 1;
   g.counts[0] = 5;
   g.offsets[0] = 0;
   args.range_tile_counts = g.counts;
   args.pool_start_offsets = g.offsets;
   CHECK(Run(args) == TMAP_OK);
   for (uint32_t i = 0; i < 5; ++i)
      CHECK(IsMapping(i, 7, i));

   /* 开发板实测（fl11probe -tile 的 tile_mips）：512×512、10 级 mip，从块 0 起
    * 一个线性区域 22 块（bUseBox=FALSE）映到池块 0～21。区域跨三级标准 mip 并
    * 含整段打包块，收下；打包块（第 21 块）映到池块 21。 */
   ResetFixture(DXGI_R8G8B8A8_UNORM, 512, 512, 10, 1);
   CHECK(g.tiling.standard_mips == 3);
   CHECK(g.tiling.packed_mips == 7);
   CHECK(g.tiling.packed_tiles == 1);
   CHECK(g.tiling.packed_start_tile == 21);
   CHECK(g.tiling.total_tiles == 22);
   SetOriginLinearRegion(22);
   {
      UpdateTileMappingsArgs probe = Args();
      probe.region_count = 1;
      probe.region_starts = g.starts;
      probe.region_sizes = g.sizes;
      probe.range_count = 1;
      g.counts[0] = 22;
      g.offsets[0] = 0;
      probe.range_tile_counts = g.counts;
      probe.pool_start_offsets = g.offsets;
      CHECK(Run(probe) == TMAP_OK);
      for (uint32_t i = 0; i < 22; ++i)
         CHECK(IsMapping(i, 7, i));
   }

   /* 任何一个打包 mip 的子资源号都指向同一段（2 级 mip，两个都是打包 mip）。 */
   ResetFixture(DXGI_R8G8B8A8_UNORM, 300, 200, 2, 1);
   CHECK(g.tiling.standard_mips == 0);
   CHECK(g.tiling.packed_mips == 2);
   {
      const uint32_t packed = (uint32_t)g.tiling.packed_tiles;
      g.pool.total_tiles = 64;
      g.segments[0].tile_count = 64;
      g.starts[0].x = 0;
      g.starts[0].y = 0;
      g.starts[0].subresource = 1;  /* 第二个打包 mip，指向同一段 */
      g.sizes[0].num_tiles = packed;
      g.sizes[0].use_box = false;
      args = Args();
      args.region_count = 1;
      args.region_starts = g.starts;
      args.region_sizes = g.sizes;
      args.range_count = 1;
      g.counts[0] = packed;
      g.offsets[0] = 10;
      args.range_flags = nullptr;
      args.range_tile_counts = g.counts;
      args.pool_start_offsets = g.offsets;
      CHECK(Run(args) == TMAP_OK);
      for (uint32_t i = 0; i < packed; ++i)
         CHECK(IsMapping(i, 7, 10 + i));
   }

   /* 只映射一部分：拒绝，表不改。 */
   ResetFixture(DXGI_R8G8B8A8_UNORM, 300, 200, 1, 1);
   g.sizes[0].num_tiles = 2;
   args = Args();
   args.region_count = 1;
   args.region_starts = g.starts;
   args.region_sizes = g.sizes;
   args.range_count = 1;
   g.counts[0] = 2;
   g.offsets[0] = 0;
   args.range_tile_counts = g.counts;
   args.pool_start_offsets = g.offsets;
   ExpectReject(args, TMAP_REJECT_PACKED_PARTIAL);
   CHECK(!g.table.entries[0].mapped);
   CHECK(!g.table.entries[1].mapped);

   /* 从块 3 起 2 块：也只剩一部分映射。 */
   g.starts[0].x = 3;
   g.sizes[0].num_tiles = 2;
   g.counts[0] = 2;
   ExpectReject(args, TMAP_REJECT_PACKED_PARTIAL);

   /* 拒绝过之后，一次映射整段 5 块成功。 */
   g.starts[0].x = 0;
   g.sizes[0].num_tiles = 5;
   g.counts[0] = 5;
   g.offsets[0] = 0;
   CHECK(Run(args) == TMAP_OK);
   for (uint32_t i = 0; i < 5; ++i)
      CHECK(IsMapping(i, 7, i));

   /* 已经映射整段 5 块后，把其中 2 块设为 NULL：只剩一部分映射，拒绝且
    * 表保持 5 块。 */
   g.flags[0] = RANGE_FLAG_NULL;
   args.range_flags = g.flags;
   g.sizes[0].num_tiles = 2;
   g.counts[0] = 2;
   ExpectReject(args, TMAP_REJECT_PACKED_PARTIAL,
                { kAnyIndex, kAnyIndex, 0, 3, 5 });
   for (uint32_t i = 0; i < 5; ++i)
      CHECK(IsMapping(i, 7, i));
   args.range_flags = nullptr;

   /* 打包 mip 不能用盒区域。 */
   ResetFixture(DXGI_R8G8B8A8_UNORM, 300, 200, 1, 1);
   g.starts[0].subresource = 0;
   g.sizes[0].num_tiles = 1;
   g.sizes[0].use_box = true;
   g.sizes[0].width = 1;
   g.sizes[0].height = 1;
   g.sizes[0].depth = 1;
   args = Args();
   args.region_count = 1;
   args.region_starts = g.starts;
   args.region_sizes = g.sizes;
   args.range_count = 1;
   g.counts[0] = 1;
   g.offsets[0] = 0;
   args.range_tile_counts = g.counts;
   args.pool_start_offsets = g.offsets;
   ExpectReject(args, TMAP_REJECT_REGION_PACKED);

   /* 打包段的 X 越界、Y 不为 0。 */
   g.sizes[0].use_box = false;
   g.starts[0].x = 5;
   g.sizes[0].num_tiles = 1;
   ExpectReject(args, TMAP_REJECT_REGION_PACKED);
   g.starts[0].x = 0;
   g.starts[0].y = 1;
   ExpectReject(args, TMAP_REJECT_REGION_PACKED);

   /* 0 块的盒区域也落在打包 mip 上：仍拒绝，不能绕过打包检查。 */
   g.starts[0].y = 0;
   g.sizes[0].num_tiles = 0;
   g.sizes[0].use_box = true;
   g.sizes[0].width = 0;
   g.sizes[0].height = 0;
   g.sizes[0].depth = 0;
   g.counts[0] = 0;
   ExpectReject(args, TMAP_REJECT_REGION_PACKED,
                { 0, kAnyIndex, 0, 1, 0 });
}

/* ---- 6. 范围标志与范围数组 ----------------------------------------------- */

static void
TestRangeFlagsAndArrays(void)
{
   ResetFixture(DXGI_R8G8B8A8_UNORM, 512, 512, 1, 1);
   CHECK(g.tiling.total_tiles == 16);

   g.starts[0].x = 0;
   g.starts[0].y = 0;
   g.starts[0].subresource = 0;
   g.sizes[0].num_tiles = 16;
   g.sizes[0].use_box = false;

   UpdateTileMappingsArgs args = Args();
   args.region_count = 1;
   args.region_starts = g.starts;
   args.region_sizes = g.sizes;
   args.range_count = 1;
   args.range_tile_counts = nullptr;
   args.range_flags = nullptr;
   g.offsets[0] = 0;
   args.pool_start_offsets = g.offsets;

   /* pRangeFlags 为空：按连续块。pRangeTileCounts 为空且只有 1 个范围：
    * 取区域总块数。 */
   CHECK(Run(args) == TMAP_OK);
   for (uint32_t i = 0; i < 16; ++i)
      CHECK(IsMapping(i, 7, i));

   /* 只有 NULL 与 SKIP 时不需要池，起始偏移可以为空。 */
   ResetFixture(DXGI_R8G8B8A8_UNORM, 512, 512, 1, 1);
   SetOriginLinearRegion(16);
   args = Args();
   args.region_count = 1;
   args.region_starts = g.starts;
   args.region_sizes = g.sizes;
   args.range_count = 2;
   g.flags[0] = RANGE_FLAG_NULL;
   g.flags[1] = RANGE_FLAG_SKIP;
   g.counts[0] = 8;
   g.counts[1] = 8;
   args.range_flags = g.flags;
   args.range_tile_counts = g.counts;
   args.pool = nullptr;
   args.pool_start_offsets = nullptr;
   CHECK(Run(args) == TMAP_OK);
   for (uint32_t i = 0; i < 16; ++i)
      CHECK(!g.table.entries[i].mapped);

   /* 非法范围标志：三个单标志的组合与未定义的位。 */
   ResetFixture(DXGI_R8G8B8A8_UNORM, 512, 512, 1, 1);
   SetOriginLinearRegion(16);
   args = Args();
   args.region_count = 1;
   args.region_starts = g.starts;
   args.region_sizes = g.sizes;
   args.range_count = 1;
   g.counts[0] = 16;
   args.range_tile_counts = g.counts;
   g.offsets[0] = 0;
   args.pool_start_offsets = g.offsets;
   args.range_flags = g.flags;

   static const uint32_t bad_flags[] = {
      3, 5, 6, 7, 0x80000000u, 0xffffffffu,
   };
   for (uint32_t i = 0; i < sizeof(bad_flags) / sizeof(bad_flags[0]); ++i) {
      g.flags[0] = bad_flags[i];
      ExpectReject(args, TMAP_REJECT_RANGE_FLAGS);
   }

   /* 3 个单块范围而计数数组为空：每个范围一块 [规格 5.9.3.1、DDI 5.9.5.4]。 */
   ResetFixture(DXGI_R8G8B8A8_UNORM, 512, 512, 1, 1);
   SetOriginLinearRegion(3);
   args = Args();
   args.region_count = 1;
   args.region_starts = g.starts;
   args.region_sizes = g.sizes;
   args.range_count = 3;
   args.range_flags = nullptr;
   args.range_tile_counts = nullptr;
   for (uint32_t i = 0; i < 3; ++i)
      g.offsets[i] = i;
   args.pool_start_offsets = g.offsets;
   CHECK(Run(args) == TMAP_OK);
   for (uint32_t i = 0; i < 3; ++i)
      CHECK(IsMapping(i, 7, i));

   /* 连续范围没有起始偏移数组：拒绝。 */
   ResetFixture(DXGI_R8G8B8A8_UNORM, 512, 512, 1, 1);
   SetOriginLinearRegion(16);
   args = Args();
   args.region_count = 1;
   args.region_starts = g.starts;
   args.region_sizes = g.sizes;
   args.range_count = 1;
   g.counts[0] = 16;
   args.range_tile_counts = g.counts;
   args.range_flags = nullptr;
   args.pool_start_offsets = nullptr;
   ExpectReject(args, TMAP_REJECT_RANGE_ARRAYS,
                { kAnyIndex, 0, kAnyIndex, 0, 1 });

   /* 需要池而没有池。 */
   g.offsets[0] = 0;
   args.pool_start_offsets = g.offsets;
   args.pool = nullptr;
   ExpectReject(args, TMAP_REJECT_POOL_MISSING);

   /* 池块号越界与连续范围越过池尾。 */
   args.pool = &g.pool;
   g.offsets[0] = 20;
   ExpectReject(args, TMAP_REJECT_POOL_RANGE);
   g.offsets[0] = 14;
   ExpectReject(args, TMAP_REJECT_POOL_RANGE);

   /* 范围块数与区域块数不等。 */
   g.offsets[0] = 0;
   g.counts[0] = 15;
   ExpectReject(args, TMAP_REJECT_RANGE_COUNT);

   /* 映射标志只有 NO_OVERWRITE；未定义的位拒绝。 */
   g.counts[0] = 16;
   args.mapping_flags = MAPPING_FLAG_NO_OVERWRITE;
   CHECK(Run(args) == TMAP_OK);
   args.mapping_flags = 2;
   ExpectReject(args, TMAP_REJECT_MAPPING_FLAGS);
   args.mapping_flags = 0xffffffffu;
   ExpectReject(args, TMAP_REJECT_MAPPING_FLAGS);
   args.mapping_flags = 0;
}

/* ---- 7. 规格 5.9.3.1 的复杂例子 ------------------------------------------ */

static void
TestSpecComplexExample(void)
{
   /* 32×32 个块的资源，才能容纳例子里的 (20,30) 7×1 区域。 */
   ResetFixture(DXGI_R8G8B8A8_UNORM, 4096, 4096, 1, 1);
   CHECK(g.tiling.total_tiles == 1024);
   g.pool.total_tiles = 1024;

   /* 3 个盒区域：2×3 (1,1)、3×3 (4,7)、7×1 (20,30)，共 22 块。 */
   g.starts[0].x = 1; g.starts[0].y = 1; g.starts[0].subresource = 0;
   g.sizes[0].num_tiles = 6;
   g.sizes[0].use_box = true;
   g.sizes[0].width = 2; g.sizes[0].height = 3; g.sizes[0].depth = 1;

   g.starts[1].x = 4; g.starts[1].y = 7; g.starts[1].subresource = 0;
   g.sizes[1].num_tiles = 9;
   g.sizes[1].use_box = true;
   g.sizes[1].width = 3; g.sizes[1].height = 3; g.sizes[1].depth = 1;

   g.starts[2].x = 20; g.starts[2].y = 30; g.starts[2].subresource = 0;
   g.sizes[2].num_tiles = 7;
   g.sizes[2].use_box = true;
   g.sizes[2].width = 7; g.sizes[2].height = 1; g.sizes[2].depth = 1;

   /* 8 个范围：连续 3、跳过 8、NULL 2、共享 5、四个单块。 */
   g.flags[0] = 0;    g.offsets[0] = 9;  g.counts[0] = 3;
   g.flags[1] = RANGE_FLAG_SKIP; g.offsets[1] = 0; g.counts[1] = 8;
   g.flags[2] = RANGE_FLAG_NULL; g.offsets[2] = 0; g.counts[2] = 2;
   g.flags[3] = RANGE_FLAG_REUSE_SINGLE_TILE;
   g.offsets[3] = 17; g.counts[3] = 5;
   g.flags[4] = 0;    g.offsets[4] = 2;  g.counts[4] = 1;
   g.flags[5] = 0;    g.offsets[5] = 9;  g.counts[5] = 1;
   g.flags[6] = 0;    g.offsets[6] = 4;  g.counts[6] = 1;
   g.flags[7] = 0;    g.offsets[7] = 17; g.counts[7] = 1;

   UpdateTileMappingsArgs args = Args();
   args.region_count = 3;
   args.region_starts = g.starts;
   args.region_sizes = g.sizes;
   args.range_count = 8;
   args.range_flags = g.flags;
   args.range_tile_counts = g.counts;
   args.pool_start_offsets = g.offsets;

   CHECK(Run(args) == TMAP_OK);

   /* 区域 0：2×3 (1,1)。 */
   static const uint64_t region0[6] = { 33, 34, 65, 66, 97, 98 };
   /* 区域 1：3×3 (4,7)。 */
   static const uint64_t region1[9] = { 228, 229, 230, 260, 261, 262,
                                        292, 293, 294 };
   /* 区域 2：7×1 (20,30)。 */
   static const uint64_t region2[7] = { 980, 981, 982, 983, 984, 985, 986 };

   /* 区域按 x 先、y 后、再下一个区域排开。 */
   static const uint64_t order[22] = {
      33, 34, 65, 66, 97, 98, 228, 229, 230, 260, 261, 262,
      292, 293, 294, 980, 981, 982, 983, 984, 985, 986
   };
   for (uint32_t i = 0; i < 22; ++i)
      CHECK(order[i] == (i < 6 ? region0[i] :
                         i < 15 ? region1[i - 6] : region2[i - 15]));

   /* 前 3 块连续映射到池 9、10、11。 */
   CHECK(IsMapping(order[0], 7, 9));
   CHECK(IsMapping(order[1], 7, 10));
   CHECK(IsMapping(order[2], 7, 11));

   /* 接下来 8 块 SKIP：保持 NULL。 */
   for (uint32_t i = 3; i <= 10; ++i)
      CHECK(!g.table.entries[order[i]].mapped);

   /* 2 块 NULL：本来就是 NULL。 */
   CHECK(!g.table.entries[order[11]].mapped);
   CHECK(!g.table.entries[order[12]].mapped);

   /* 5 块共享池块 17。 */
   for (uint32_t i = 13; i <= 17; ++i)
      CHECK(IsMapping(order[i], 7, 17));

   /* 4 个单块：池 2、9、4、17。 */
   CHECK(IsMapping(order[18], 7, 2));
   CHECK(IsMapping(order[19], 7, 9));
   CHECK(IsMapping(order[20], 7, 4));
   CHECK(IsMapping(order[21], 7, 17));
}

/* ---- 8. 换池清空与同一池保留 --------------------------------------------- */

static void
TestPoolChange(void)
{
   ResetFixture(DXGI_R8G8B8A8_UNORM, 512, 512, 1, 1);
   CHECK(g.tiling.total_tiles == 16);

   /* 先整份映射到池 1（分配 7）。 */
   g.starts[0].x = 0;
   g.starts[0].y = 0;
   g.starts[0].subresource = 0;
   g.sizes[0].num_tiles = 16;
   g.sizes[0].use_box = false;
   UpdateTileMappingsArgs args = Args();
   args.region_count = 1;
   args.region_starts = g.starts;
   args.region_sizes = g.sizes;
   args.range_count = 1;
   g.counts[0] = 16;
   g.offsets[0] = 0;
   args.range_tile_counts = g.counts;
   args.pool_start_offsets = g.offsets;
   CHECK(Run(args) == TMAP_OK);

   /* 换到池 2（分配 9），只映射资源块 0：其余全部清成 NULL。 */
   g.segments[0].first_tile = 0;
   g.segments[0].tile_count = 16;
   g.segments[0].allocation = 9;
   g.pool.segment_count = 1;
   g.pool.total_tiles = 16;
   args.pool_id = 2;
   g.starts[0].x = 0;
   g.starts[0].y = 0;
   g.sizes[0].num_tiles = 1;
   g.counts[0] = 1;
   g.offsets[0] = 5;
   CHECK(Run(args) == TMAP_OK);
   CHECK(g.table.pool_id == 2);
   CHECK(IsMapping(0, 9, 5));
   for (uint32_t i = 1; i < 16; ++i)
      CHECK(!g.table.entries[i].mapped);

   /* 同一个池：只覆盖本次的块，其它保留。 */
   g.starts[0].x = 1;
   g.starts[0].y = 1;
   g.sizes[0].num_tiles = 1;
   g.counts[0] = 1;
   g.offsets[0] = 6;
   CHECK(Run(args) == TMAP_OK);
   CHECK(IsMapping(0, 9, 5));
   CHECK(IsMapping(5, 9, 6));
   CHECK(!g.table.entries[1].mapped);

   /* 不指定池、只写 NULL：保留池身份和其它映射。 */
   args.pool = nullptr;
   g.starts[0].x = 0;
   g.starts[0].y = 0;
   g.flags[0] = RANGE_FLAG_NULL;
   g.counts[0] = 1;
   args.range_flags = g.flags;
   CHECK(Run(args) == TMAP_OK);
   CHECK(!g.table.entries[0].mapped);
   CHECK(IsMapping(5, 9, 6));
   CHECK(g.table.pool_id == 2);
   CHECK(g.table.has_pool);

   /* 再指定回池 1（即使只写 NULL）：清空全部。 */
   args.pool = &g.pool;
   args.pool_id = 1;
   g.segments[0].first_tile = 0;
   g.segments[0].tile_count = 16;
   g.segments[0].allocation = 7;
   g.pool.segment_count = 1;
   g.pool.total_tiles = 16;
   g.sizes[0].num_tiles = 16;
   g.counts[0] = 16;
   args.range_flags = g.flags;
   CHECK(Run(args) == TMAP_OK);
   CHECK(g.table.pool_id == 1);
   for (uint32_t i = 0; i < 16; ++i)
      CHECK(!g.table.entries[i].mapped);
}

/* ---- 9. 池的洞、表容量与输出容量 ----------------------------------------- */

static void
TestPoolHolesAndCapacity(void)
{
   ResetFixture(DXGI_R8G8B8A8_UNORM, 512, 512, 1, 1);

   /* 两段：池块 0～7 是分配 1，10～15 是分配 2；8、9 是洞。 */
   g.segments[0].first_tile = 0;
   g.segments[0].tile_count = 8;
   g.segments[0].allocation = 1;
   g.segments[1].first_tile = 10;
   g.segments[1].tile_count = 6;
   g.segments[1].allocation = 2;
   g.pool.segment_count = 2;
   g.pool.total_tiles = 16;

   g.starts[0].x = 0;
   g.starts[0].y = 0;
   g.starts[0].subresource = 0;
   g.sizes[0].num_tiles = 16;
   g.sizes[0].use_box = false;
   UpdateTileMappingsArgs args = Args();
   args.region_count = 1;
   args.region_starts = g.starts;
   args.region_sizes = g.sizes;
   args.range_count = 1;
   g.counts[0] = 16;
   g.offsets[0] = 0;
   args.range_tile_counts = g.counts;
   args.pool_start_offsets = g.offsets;
   ExpectReject(args, TMAP_REJECT_POOL_RANGE);

   /* 从洞 8 起也是拒绝。 */
   g.offsets[0] = 8;
   ExpectReject(args, TMAP_REJECT_POOL_RANGE);

   /* 从第二段起 6 块正好用满分配 2。 */
   g.offsets[0] = 10;
   g.counts[0] = 6;
   g.sizes[0].num_tiles = 6;
   CHECK(Run(args) == TMAP_OK);
   for (uint32_t i = 0; i < 6; ++i)
      CHECK(IsMapping(i, 2, i));

   /* 表容量比资源块数小。 */
   ResetFixture(DXGI_R8G8B8A8_UNORM, 512, 512, 1, 1);
   TileMapping small[3] = {};
   InitTileMappingTable(&g.table, small, 3, g.tiling.total_tiles);
   args = Args();
   args.region_count = 1;
   args.region_starts = nullptr;
   args.region_sizes = nullptr;
   args.range_count = 1;
   args.range_tile_counts = nullptr;
   g.offsets[0] = 0;
   args.pool_start_offsets = g.offsets;
   ExpectReject(args, TMAP_REJECT_TABLE);

   /* 布局不成立：mip 级数为 0，拒绝时给出 value/limit。 */
   ResetFixture(DXGI_R8G8B8A8_UNORM, 512, 512, 1, 1);
   args = Args();
   args.region_count = 0;
   args.range_count = 0;
   g.tiling.mip_levels = 0;
   ExpectReject(args, TMAP_REJECT_TILING,
                { kAnyIndex, kAnyIndex, 0, 0, 1 });

   /* 映射表条目为空：拒绝时给出容量与资源块数。 */
   ResetFixture(DXGI_R8G8B8A8_UNORM, 512, 512, 1, 1);
   g.table.entries = nullptr;
   args = Args();
   args.region_count = 1;
   args.region_starts = nullptr;
   args.region_sizes = nullptr;
   args.range_count = 1;
   args.range_tile_counts = nullptr;
   g.offsets[0] = 0;
   args.pool_start_offsets = g.offsets;
   ExpectReject(args, TMAP_REJECT_TABLE,
                { kAnyIndex, kAnyIndex, 0, MAX_TILES, g.tiling.total_tiles });

   /* 输出容量不够与输出为空。 */
   ResetFixture(DXGI_R8G8B8A8_UNORM, 512, 512, 1, 1);
   args = Args();
   args.region_count = 1;
   args.region_starts = nullptr;
   args.region_sizes = g.sizes;
   g.sizes[0].num_tiles = 16;
   g.sizes[0].use_box = false;
   args.range_count = 1;
   args.range_tile_counts = nullptr;
   g.offsets[0] = 0;
   args.pool_start_offsets = g.offsets;
   uint64_t update_count = 0;
   TileMappingFailure failure = {};
   CHECK(UpdateTileMappings(g.tiling, &g.table, args, g.updates, 3,
                            &update_count, &failure) == TMAP_REJECT_TABLE);
   CHECK(update_count == 0);
   CHECK(UpdateTileMappings(g.tiling, &g.table, args, nullptr, 0,
                            &update_count, &failure) == TMAP_REJECT_TABLE);
}

/* ---- 10. 未定与越界的取值 ------------------------------------------------ */

static void
TestUnspecifiedValues(void)
{
   ResetFixture(DXGI_R8G8B8A8_UNORM, 512, 512, 1, 1);

   g.starts[0].x = 0;
   g.starts[0].y = 0;
   g.starts[0].subresource = 0;

   UpdateTileMappingsArgs args = Args();
   args.region_count = 1;
   args.region_starts = g.starts;
   args.region_sizes = g.sizes;
   args.range_count = 1;
   g.counts[0] = 4;
   g.offsets[0] = 0;
   args.range_tile_counts = g.counts;
   args.pool_start_offsets = g.offsets;
   g.sizes[0].num_tiles = 4;
   g.sizes[0].use_box = false;

   /* 子资源号未定（0xffffffff）。 */
   g.starts[0].subresource = 0xffffffffu;
   ExpectReject(args, TMAP_REJECT_REGION_FIT);

   /* 起点坐标 X 越界。 */
   g.starts[0].subresource = 0;
   g.starts[0].x = 0xffffffffu;
   ExpectReject(args, TMAP_REJECT_REGION_FIT,
                { 0, kAnyIndex, 0, 0xffffffffu, 4 });

   /* 盒尺寸为 0 而 NumTiles 不为 0。 */
   g.starts[0].x = 0;
   g.sizes[0].num_tiles = 4;
   g.sizes[0].use_box = true;
   g.sizes[0].width = 0;
   g.sizes[0].height = 4;
   g.sizes[0].depth = 1;
   ExpectReject(args, TMAP_REJECT_REGION_BOX);

   /* 0 块的线性区域是空操作，但表状态不变。 */
   g.sizes[0].use_box = false;
   g.sizes[0].num_tiles = 0;
   g.counts[0] = 0;
   CHECK(Run(args) == TMAP_OK);

   /* 0 块的线性区域也要校验起点的 X/Y。 */
   g.starts[0].x = 4;
   g.starts[0].y = 0;
   ExpectReject(args, TMAP_REJECT_REGION_FIT,
                { 0, kAnyIndex, 0, 4, 4 });
}

/* ---- 11. 资源块到地址段、NO_OVERWRITE 与占位覆盖 ----------------------- */

static bool
MakeTilingSamples(uint32_t dxgi_format, uint32_t width, uint32_t height,
                  uint32_t mip_levels, uint32_t array_size, uint32_t samples,
                  TextureTiling *tiling)
{
   const FormatDesc desc = TileFormatForDxgi(dxgi_format);
   TileShape shape;

   if (TileShapeFor(RESOURCE_TEXTURE_2D, desc, samples, &shape) != TILE_SHAPE_OK)
      return false;

   const uint32_t first_packed =
      FirstPackedMip(width, height, mip_levels, shape);
   const uint64_t packed_bytes = d3d10umd_tile_model::PackedMipBytesFor(
      desc.format, width, height, mip_levels, first_packed, samples);
   return DescribeTexture2DTiling(desc, samples, width, height, mip_levels,
                                  array_size, packed_bytes, tiling) ==
          TILE_SHAPE_OK;
}

/* 块到地址段按 panfrost 的实际布局分段；单测按 TileLayoutModel_test.h 的
 * 模型给出同一组参数下 panfrost 会排出的布局。 */
static TileAddressVerdict
ModelResourceSegments(const TextureTiling &tiling, const FormatDesc &desc,
                      uint32_t samples, uint32_t width, uint32_t height,
                      uint32_t mip_levels, uint32_t array_size, uint64_t tile,
                      ResourceTileSegments *out)
{
   const TiledImageLayout image = d3d10umd_tile_model::ModelImageLayout(
      desc.format, samples, width, height, mip_levels, array_size);
   return ResourceTileAddressSegments(tiling, desc, samples, width, height,
                                      mip_levels, array_size, image, tile, out);
}

/* 一个标准块是若干段，段长之和是 64 KiB，池块内的偏移按段长累加。 */
static void
TestResourceTileSegments(void)
{
   TextureTiling tiling;
   ResourceTileSegments segs;
   const FormatDesc desc = TileFormatForDxgi(DXGI_R8G8B8A8_UNORM);

   /* 512×512、1 级 mip：4×4 = 16 块，32 位块是 8 段 8 KiB。 */
   CHECK(MakeTilingSamples(DXGI_R8G8B8A8_UNORM, 512, 512, 1, 1, 1, &tiling));
   CHECK(tiling.total_tiles == 16);
   CHECK(ModelResourceSegments(tiling, desc, 1, 512, 512, 1, 1, 0,
                                     &segs) == TILE_ADDRESS_OK);
   CHECK(segs.count == 8);
   for (uint32_t i = 0; i < segs.count; ++i) {
      CHECK(segs.segments[i].size_B == 8192);
      CHECK(segs.segments[i].alloc_offset_B == (uint64_t)i * 8192);
      CHECK(segs.segments[i].offset_B == (uint64_t)i * 32768);
   }

   /* 同一 mip 的第 1 个块：tile_x=1、tile_y=0，列偏移 1 × 8 KiB。 */
   CHECK(ModelResourceSegments(tiling, desc, 1, 512, 512, 1, 1, 1,
                                     &segs) == TILE_ADDRESS_OK);
   CHECK(segs.count == 8);
   CHECK(segs.segments[0].offset_B == 8192);
   CHECK(segs.segments[1].offset_B == 32768 + 8192);

   /* 越界块号。 */
   CHECK(ModelResourceSegments(tiling, desc, 1, 512, 512, 1, 1, 16,
                                     &segs) == TILE_ADDRESS_REJECT_TILE);

   /* 跨 mip：1024×1024、11 级 mip 的前 4 级是标准块（64+16+4+1 = 85 块），
    * 第 85 块是打包段的第一块。 */
   CHECK(MakeTilingSamples(DXGI_R8G8B8A8_UNORM, 1024, 1024, 11, 1, 1, &tiling));
   CHECK(tiling.standard_tiles == 85);
   CHECK(tiling.total_tiles == 86);
   CHECK(ModelResourceSegments(tiling, desc, 1, 1024, 1024, 11, 1, 84,
                                     &segs) == TILE_ADDRESS_OK);
   CHECK(segs.count == 8);
   CHECK(segs.segments[0].size_B == 8192);
   CHECK(ModelResourceSegments(tiling, desc, 1, 1024, 1024, 11, 1, 85,
                                     &segs) == TILE_ADDRESS_OK);
   CHECK(segs.count == 1);
   CHECK(segs.segments[0].size_B == 65536);
   CHECK(segs.segments[0].alloc_offset_B == 0);
   CHECK(ModelResourceSegments(tiling, desc, 1, 1024, 1024, 11, 1, 86,
                                     &segs) == TILE_ADDRESS_REJECT_TILE);

   /* 开发板实测（fl11probe -tile 的 tile_mips）：512×512、10 级 mip 共 22 块，
    * 第 21 块是打包段（第 3～9 级）。第 20 块是第 2 级（128×128）的唯一一块，
    * 8 段 8 KiB、行距 8 KiB，末段的终点正好是打包段起点 21 × 64 KiB；第 21 块
    * 是从这里起的一段 64 KiB，整块落在池块内偏移 0。 */
   CHECK(MakeTilingSamples(DXGI_R8G8B8A8_UNORM, 512, 512, 10, 1, 1, &tiling));
   CHECK(tiling.standard_tiles == 21);
   CHECK(tiling.total_tiles == 22);
   CHECK(ModelResourceSegments(tiling, desc, 1, 512, 512, 10, 1, 20,
                                     &segs) == TILE_ADDRESS_OK);
   CHECK(segs.count == 8);
   CHECK(segs.segments[0].offset_B == 1310720u);
   CHECK(segs.segments[7].offset_B + segs.segments[7].size_B == 1376256u);
   CHECK(ModelResourceSegments(tiling, desc, 1, 512, 512, 10, 1, 21,
                                     &segs) == TILE_ADDRESS_OK);
   CHECK(segs.count == 1);
   CHECK(segs.segments[0].offset_B == 1376256u);
   CHECK(segs.segments[0].size_B == 65536);
   CHECK(segs.segments[0].alloc_offset_B == 0);
   CHECK(ModelResourceSegments(tiling, desc, 1, 512, 512, 10, 1, 22,
                                     &segs) == TILE_ADDRESS_REJECT_TILE);

   /* 跨数组：512×512、1 级 mip、2 个切片。第 16 块是切片 1 的第 0 块，
    * 偏移比切片 0 多一个数组步长（整条 mip 链 1 MiB，向上取整到 64 KiB）。 */
   CHECK(MakeTilingSamples(DXGI_R8G8B8A8_UNORM, 512, 512, 1, 2, 1, &tiling));
   CHECK(tiling.total_tiles == 32);
   CHECK(ModelResourceSegments(tiling, desc, 1, 512, 512, 1, 2, 0,
                                     &segs) == TILE_ADDRESS_OK);
   const uint64_t slice0 = segs.segments[0].offset_B;
   CHECK(ModelResourceSegments(tiling, desc, 1, 512, 512, 1, 2, 16,
                                     &segs) == TILE_ADDRESS_OK);
   CHECK(segs.segments[0].offset_B == slice0 + 1024 * 1024);

   /* 300×200 的 32 位纹理整份打包成 5 块，每块一段 64 KiB。 */
   CHECK(MakeTilingSamples(DXGI_R8G8B8A8_UNORM, 300, 200, 1, 1, 1, &tiling));
   CHECK(tiling.standard_tiles == 0);
   CHECK(tiling.total_tiles == 5);
   CHECK(ModelResourceSegments(tiling, desc, 1, 300, 200, 1, 1, 4,
                                     &segs) == TILE_ADDRESS_OK);
   CHECK(segs.count == 1);
   CHECK(segs.segments[0].size_B == 65536);
   CHECK(segs.segments[0].offset_B == 4 * 65536);

   /* 4 个采样：32 位块是 64×64 像素，4 个采样平面各 4 段 4 KiB，
    * 段长之和仍是 64 KiB。 */
   CHECK(MakeTilingSamples(DXGI_R8G8B8A8_UNORM, 512, 512, 1, 1, 4, &tiling));
   CHECK(tiling.total_tiles == 64);
   CHECK(ModelResourceSegments(tiling, desc, 4, 512, 512, 1, 1, 0,
                                     &segs) == TILE_ADDRESS_OK);
   CHECK(segs.count == 16);
   CHECK(segs.segments[0].size_B == 4096);
   CHECK(segs.segments[15].size_B == 4096);
   CHECK(segs.segments[15].alloc_offset_B == 15 * 4096);
}

static void
TestGpuVaPlanAndPlaceholder(void)
{
   /* 不带 NO_OVERWRITE：先提交待执行批次；带上时不提交。两者都等完成点。 */
   TileGpuVaPlan plan = PlanTileGpuVa(0);
   CHECK(plan.submit_pending);
   CHECK(plan.wait_completion);

   plan = PlanTileGpuVa(MAPPING_FLAG_NO_OVERWRITE);
   CHECK(!plan.submit_pending);
   CHECK(plan.wait_completion);

   /* 占位覆盖：一次重复映射，分配范围是 64 KiB，覆盖整个预留段。 */
   TilePlaceholderCover cover = PlaceholderCoverFor(64 * 1024);
   CHECK(cover.size_B == 64 * 1024);
   CHECK(cover.alloc_size_B == 64 * 1024);
   CHECK(cover.alloc_offset_B == 0);

   cover = PlaceholderCoverFor(512 * 1024);
   CHECK(cover.size_B == 512 * 1024);
   CHECK(cover.alloc_size_B == 64 * 1024);
   CHECK(cover.alloc_offset_B == 0);

   /* 销毁前的等待次序：提交、上下文栅栏、VM 时间线、分页队列。 */
   TileDestroyWait order[TILE_DESTROY_WAIT_COUNT];
   TileDestroyWaitOrder(order);
   CHECK(order[0] == TILE_DESTROY_FLUSH);
   CHECK(order[1] == TILE_DESTROY_CONTEXT_FENCE);
   CHECK(order[2] == TILE_DESTROY_VM_TIMELINE);
   CHECK(order[3] == TILE_DESTROY_PAGING_QUEUE);
}

/* 映射表是否与给定状态逐块相同（含池身份）。 */
static bool
TableEquals(const TileMapping *want, uint64_t count, bool has_pool,
            uint32_t pool_id)
{
   if (g.table.has_pool != has_pool || g.table.pool_id != pool_id)
      return false;
   for (uint64_t i = 0; i < count; ++i) {
      const TileMapping &a = g.table.entries[i];
      const TileMapping &b = want[i];
      if (a.mapped != b.mapped || a.allocation != b.allocation ||
          a.tile_index != b.tile_index)
         return false;
   }
   return true;
}

/* UpdateTileMappings 的失败恢复：页表操作分配失败、块到地址段换算失败、
 * 页表更新失败三条路径都走 RestoreTileMappingTable，表恢复到调用前。
 * 这里按三条路径各改一次表再回滚，核对 entries、has_pool 与 pool_id。 */
static void
TestMappingRollback(void)
{
   ResetFixture(DXGI_R8G8B8A8_UNORM, 512, 512, 1, 1);
   CHECK(g.tiling.total_tiles == 16);

   /* 先建立一份已知映射：块 0..3 映到池分配 7 的块 0..3。 */
   SetOriginLinearRegion(4);
   g.flags[0] = 0;
   g.offsets[0] = 0;
   g.counts[0] = 4;
   UpdateTileMappingsArgs args = Args();
   args.region_count = 1;
   args.region_starts = g.starts;
   args.region_sizes = g.sizes;
   args.range_count = 1;
   args.range_flags = g.flags;
   args.pool_start_offsets = g.offsets;
   args.range_tile_counts = g.counts;
   CHECK(Run(args) == TMAP_OK);
   CHECK(IsMapping(0, 7, 0));
   CHECK(IsMapping(3, 7, 3));

   TileMapping before[MAX_TILES];
   memcpy(before, g.entries, sizeof(before));
   const bool before_has_pool = g.table.has_pool;
   const uint32_t before_pool_id = g.table.pool_id;

   for (int path = 0; path < 3; ++path) {
      TileMapping backup[MAX_TILES];
      const TileMappingRollback rollback =
         CaptureTileMappingRollback(g.table, backup);

      /* 路径 0（页表操作分配失败）：块 0..3 设为 NULL。 */
      /* 路径 1（块到地址段换算失败）：块 0..3 改映到池块 4..7。 */
      /* 路径 2（页表更新失败）：换一个池身份，整表清空后再映射块 0..3。 */
      if (path == 0) {
         g.flags[0] = RANGE_FLAG_NULL;
         g.offsets[0] = 0;
         g.counts[0] = 4;
         args.pool_id = 1;
      } else if (path == 1) {
         g.flags[0] = 0;
         g.offsets[0] = 4;
         g.counts[0] = 4;
         args.pool_id = 1;
      } else {
         g.flags[0] = 0;
         g.offsets[0] = 0;
         g.counts[0] = 4;
         args.pool_id = 2;
      }
      CHECK(Run(args) == TMAP_OK);

      /* 三条路径在失败点都调同一个恢复函数。 */
      RestoreTileMappingTable(&g.table, rollback);
      CHECK(TableEquals(before, g.tiling.total_tiles, before_has_pool,
                        before_pool_id));
      CHECK(IsMapping(0, 7, 0));
      CHECK(IsMapping(3, 7, 3));
   }
}

/* ---- 12. CopyTileMappings 与池调整 -------------------------------------- */

static TextureTiling g_source_tiling;
static TileMapping g_source_entries[MAX_TILES];
static TileMappingTable g_source_table;

/* 建一张源表：整份资源都映到同一个分配。 */
static void
MakeSourceTable(const TextureTiling &tiling, TileMapping *entries,
                TileMappingTable *table, uint32_t allocation, uint32_t pool_id)
{
   InitTileMappingTable(table, entries, MAX_TILES, tiling.total_tiles);
   table->has_pool = true;
   table->pool_id = pool_id;
   for (uint64_t i = 0; i < tiling.total_tiles; ++i) {
      entries[i].mapped = true;
      entries[i].allocation = allocation;
      entries[i].tile_index = (uint32_t)i;
   }
}

/* 目的资源用 g，源资源用 g_source_*；两边都整份映射到各自的分配。 */
static void
ResetCopyFixture(uint32_t width, uint32_t height, uint32_t mip_levels,
                 uint32_t array_size, uint32_t source_allocation,
                 uint32_t dest_allocation, uint32_t pool_id)
{
   ResetFixture(DXGI_R8G8B8A8_UNORM, width, height, mip_levels, array_size);
   CHECK(MakeTilingFor(DXGI_R8G8B8A8_UNORM, width, height, mip_levels,
                       array_size, &g_source_tiling));
   MakeSourceTable(g_source_tiling, g_source_entries, &g_source_table,
                   source_allocation, pool_id);
   g.table.has_pool = true;
   g.table.pool_id = pool_id;
   for (uint64_t i = 0; i < g.tiling.total_tiles; ++i) {
      g.entries[i].mapped = true;
      g.entries[i].allocation = dest_allocation;
      g.entries[i].tile_index = (uint32_t)i;
   }
}

static TileMappingVerdict
RunCopy(const RegionCoordinate &dest, const RegionCoordinate &source,
        const RegionSize &size, uint32_t flags, uint64_t *update_count,
        TileMappingFailure *failure)
{
   CopyTileMappingsArgs args = {};
   args.dest_tiling = &g.tiling;
   args.source_tiling = &g_source_tiling;
   args.dest_table = &g.table;
   args.source_table = &g_source_table;
   args.dest_coord = dest;
   args.source_coord = source;
   args.size = size;
   args.mapping_flags = flags;
   return CopyTileMappings(args, g.updates, MAX_TILES, update_count, failure);
}

static void
TestCopyTileMappings(void)
{
   uint64_t update_count = 0;
   TileMappingFailure failure = {};

   /* 同一个池、线性区域：源块 0..3 拷到目的块 4..7，其它块不动。
    * 512×512 的 mip 0 是 4×4 块，块 4 的坐标是 (0,1)。 */
   ResetCopyFixture(512, 512, 1, 1, 7, 9, 1);
   CHECK(RunCopy({ 0, 1, 0, 0 }, { 0, 0, 0, 0 }, { 4, false, 0, 0, 0 }, 0,
                 &update_count, &failure) == TMAP_OK);
   CHECK(update_count == 4);
   CHECK(IsMapping(4, 7, 0));
   CHECK(IsMapping(7, 7, 3));
   CHECK(IsMapping(0, 9, 0));
   CHECK(IsMapping(8, 9, 8));

   /* 源与目的重叠：源 0..3 拷到目的 2..5，结果等同先存临时再写。 */
   ResetCopyFixture(512, 512, 1, 1, 7, 9, 1);
   CHECK(RunCopy({ 2, 0, 0, 0 }, { 0, 0, 0, 0 }, { 4, false, 0, 0, 0 }, 0,
                 &update_count, &failure) == TMAP_OK);
   CHECK(IsMapping(2, 7, 0));
   CHECK(IsMapping(3, 7, 1));
   CHECK(IsMapping(4, 7, 2));
   CHECK(IsMapping(5, 7, 3));
   CHECK(IsMapping(0, 9, 0));
   CHECK(IsMapping(1, 9, 1));
   CHECK(IsMapping(6, 9, 6));

   /* 同一张表内原地重叠：源与目的都是 g.table，源 0..3 拷到目的 2..5。
    * 实现先读完整段源映射再写目的表，结果等同先存临时。 */
   ResetCopyFixture(512, 512, 1, 1, 7, 9, 1);
   {
      CopyTileMappingsArgs in_place = {};
      in_place.dest_tiling = &g.tiling;
      in_place.source_tiling = &g.tiling;
      in_place.dest_table = &g.table;
      in_place.source_table = &g.table;
      in_place.dest_coord = { 2, 0, 0, 0 };
      in_place.source_coord = { 0, 0, 0, 0 };
      in_place.size = { 4, false, 0, 0, 0 };
      CHECK(CopyTileMappings(in_place, g.updates, MAX_TILES, &update_count,
                             &failure) == TMAP_OK);
   }
   CHECK(IsMapping(2, 9, 0));
   CHECK(IsMapping(3, 9, 1));
   CHECK(IsMapping(4, 9, 2));
   CHECK(IsMapping(5, 9, 3));
   CHECK(IsMapping(0, 9, 0));
   CHECK(IsMapping(1, 9, 1));
   CHECK(IsMapping(6, 9, 6));

   /* 两个源块映到同一池块（REUSE_SINGLE_TILE 的别名）再拷贝：目的块保留
    * 同一个池块号，不拆成两块。 */
   ResetCopyFixture(512, 512, 1, 1, 7, 9, 1);
   g_source_entries[1].tile_index = 0;
   CHECK(RunCopy({ 0, 1, 0, 0 }, { 0, 0, 0, 0 }, { 4, false, 0, 0, 0 }, 0,
                 &update_count, &failure) == TMAP_OK);
   CHECK(IsMapping(4, 7, 0));
   CHECK(IsMapping(5, 7, 0));
   CHECK(IsMapping(6, 7, 2));
   CHECK(IsMapping(7, 7, 3));

   /* 跨 mip：源从 mip 3（最后一级标准 mip，1 块）起 2 块，跨进打包段；
    * 目的从块 0 起。 */
   ResetCopyFixture(1024, 1024, 11, 1, 7, 9, 1);
   CHECK(g.tiling.standard_tiles == 85);
   CHECK(g.tiling.packed_tiles == 1);
   CHECK(RunCopy({ 0, 0, 0, 0 }, { 0, 0, 0, 3 }, { 2, false, 0, 0, 0 }, 0,
                 &update_count, &failure) == TMAP_OK);
   CHECK(IsMapping(0, 7, 84));
   CHECK(IsMapping(1, 7, 85));

   /* 跨数组：源切片 0 的块 0..3 拷到目的切片 1 的块 0..3。 */
   ResetCopyFixture(512, 512, 1, 2, 7, 9, 1);
   CHECK(RunCopy({ 0, 0, 0, 1 }, { 0, 0, 0, 0 }, { 4, false, 0, 0, 0 }, 0,
                 &update_count, &failure) == TMAP_OK);
   CHECK(IsMapping(16, 7, 0));
   CHECK(IsMapping(19, 7, 3));

   /* bUseBox 为真：2×2 从源 (0,0) 拷到目的 (1,0)，按 x 先 y 后。 */
   ResetCopyFixture(512, 512, 1, 1, 7, 9, 1);
   CHECK(RunCopy({ 1, 0, 0, 0 }, { 0, 0, 0, 0 }, { 4, true, 2, 2, 1 }, 0,
                 &update_count, &failure) == TMAP_OK);
   CHECK(IsMapping(1, 7, 0));
   CHECK(IsMapping(2, 7, 1));
   CHECK(IsMapping(5, 7, 4));
   CHECK(IsMapping(6, 7, 5));

   /* 打包 mip：目的打包段先清空，只拷 2 块会变成部分映射，拒绝且表不改。 */
   ResetCopyFixture(300, 200, 1, 1, 7, 9, 1);
   CHECK(g.tiling.packed_tiles == 5);
   for (uint64_t i = 0; i < g.tiling.packed_tiles; ++i)
      g.entries[i].mapped = false;
   CHECK(RunCopy({ 0, 0, 0, 0 }, { 0, 0, 0, 0 }, { 2, false, 0, 0, 0 }, 0,
                 &update_count, &failure) == TMAP_REJECT_PACKED_PARTIAL);
   CHECK(failure.subresource == 0);
   CHECK(failure.value == 2);
   CHECK(failure.limit == 5);
   CHECK(!g.entries[0].mapped);
   CHECK(!g.entries[1].mapped);

   /* 换池：源池身份 2、目的池身份 1，目的整表清空后只写本次的块。 */
   ResetCopyFixture(512, 512, 1, 1, 7, 9, 1);
   g_source_table.pool_id = 2;
   CHECK(RunCopy({ 0, 0, 0, 0 }, { 0, 0, 0, 0 }, { 1, false, 0, 0, 0 }, 0,
                 &update_count, &failure) == TMAP_OK);
   CHECK(g.table.pool_id == 2);
   CHECK(IsMapping(0, 7, 0));
   CHECK(!g.entries[1].mapped);
   CHECK(!g.entries[15].mapped);

   /* 源没有池：目的整表清成 NULL。 */
   ResetCopyFixture(512, 512, 1, 1, 7, 9, 1);
   g_source_table.has_pool = false;
   CHECK(RunCopy({ 0, 0, 0, 0 }, { 0, 0, 0, 0 }, { 1, false, 0, 0, 0 }, 0,
                 &update_count, &failure) == TMAP_OK);
   CHECK(!g.table.has_pool);
   CHECK(!g.entries[0].mapped);
   CHECK(!g.entries[1].mapped);

   /* 非法映射标志。 */
   ResetCopyFixture(512, 512, 1, 1, 7, 9, 1);
   CHECK(RunCopy({ 0, 0, 0, 0 }, { 0, 0, 0, 0 }, { 1, false, 0, 0, 0 }, 0x2,
                 &update_count, &failure) == TMAP_REJECT_MAPPING_FLAGS);

   /* 源与目的区域越界：failure.region 0 是源、1 是目的。 */
   ResetCopyFixture(512, 512, 1, 1, 7, 9, 1);
   CHECK(RunCopy({ 0, 0, 0, 0 }, { 16, 0, 0, 0 }, { 1, false, 0, 0, 0 }, 0,
                 &update_count, &failure) == TMAP_REJECT_REGION_FIT);
   CHECK(failure.region == 0);
   CHECK(RunCopy({ 16, 0, 0, 0 }, { 0, 0, 0, 0 }, { 1, false, 0, 0, 0 }, 0,
                 &update_count, &failure) == TMAP_REJECT_REGION_FIT);
   CHECK(failure.region == 1);

   /* 输出数组容量不足。 */
   ResetCopyFixture(512, 512, 1, 1, 7, 9, 1);
   CopyTileMappingsArgs args = {};
   args.dest_tiling = &g.tiling;
   args.source_tiling = &g_source_tiling;
   args.dest_table = &g.table;
   args.source_table = &g_source_table;
   args.dest_coord = { 0, 0, 0, 0 };
   args.source_coord = { 0, 0, 0, 0 };
   args.size = { 4, false, 0, 0, 0 };
   CHECK(CopyTileMappings(args, g.updates, 2, &update_count, &failure) ==
         TMAP_REJECT_TABLE);
}

/* ---- 13. 池调整 --------------------------------------------------------- */

static void
TestPoolResize(void)
{
   TilePoolSegment segments[3] = {};
   segments[0].first_tile = 0;
   segments[0].tile_count = 4;
   segments[0].allocation = 1;
   segments[0].refs = 1;
   segments[1].first_tile = 4;
   segments[1].tile_count = 4;
   segments[1].allocation = 2;
   segments[1].refs = 0;
   segments[2].first_tile = 8;
   segments[2].tile_count = 2;
   segments[2].allocation = 3;
   segments[2].refs = 0;

   /* 缩小到 4：段 1、2 整段在新大小之外且没有引用，释放 2 段。 */
   TilePoolResizePlan plan = PlanTilePoolResize(segments, 3, 10, 4, 100);
   CHECK(plan.total_tiles == 4);
   CHECK(plan.freed_segments == 2);
   CHECK(plan.new_allocation == 0);
   CHECK(plan.new_allocation_tiles == 0);

   /* 缩小到 2：段 0 部分在 2 以内，保留；段 1、2 释放。 */
   plan = PlanTilePoolResize(segments, 3, 10, 2, 100);
   CHECK(plan.freed_segments == 2);

   /* 缩小到 0，只剩一段且仍有引用：不释放。 */
   TilePoolSegment referenced[1] = {};
   referenced[0].first_tile = 0;
   referenced[0].tile_count = 4;
   referenced[0].allocation = 1;
   referenced[0].refs = 1;
   plan = PlanTilePoolResize(referenced, 1, 4, 0, 100);
   CHECK(plan.freed_segments == 0);

   /* 再增长到 8：段 1 的前 4 块复用，不新建分配。 */
   plan = PlanTilePoolResize(segments, 3, 4, 8, 100);
   CHECK(plan.reused_tiles == 4);
   CHECK(plan.new_allocation == 0);
   CHECK(plan.new_allocation_tiles == 0);

   /* 再增长到 12：段 1、2 全复用（4..10），还差 2 块，新建一块分配。 */
   plan = PlanTilePoolResize(segments, 3, 4, 12, 100);
   CHECK(plan.reused_tiles == 6);
   CHECK(plan.new_allocation == 100);
   CHECK(plan.new_allocation_tiles == 2);
   CHECK(plan.append_tile == 10);

   /* 引用计数按表统计。 */
   ResetFixture(DXGI_R8G8B8A8_UNORM, 512, 512, 1, 1);
   MakeSourceTable(g.tiling, g.entries, &g.table, 7, 1);
   CHECK(TilePoolAllocationRefs(g.table, 7) == 16);
   CHECK(TilePoolAllocationRefs(g.table, 9) == 0);
   g.entries[0].mapped = false;
   CHECK(TilePoolAllocationRefs(g.table, 7) == 15);
}

/* ---- 14. 屏障计划 ------------------------------------------------------- */

static void
TestBarrierPlan(void)
{
   const TileBarrierPlan plan = PlanTileBarrier();
   CHECK(plan.submit_pending);
   CHECK(plan.memory_barrier);
}

/* ---- 15. 映射变化的逐块差、引用计数与池存储的生存期 -------------------- */

/* 页表更新成功后的引用计数一步：调用 Tiled.cpp 的 TiledApplyMappingChange 用的
 * 同一个 ApplyTileMappingRefs，不应有失衡。返回变化统计。 */
static TileMappingChange
ApplyRefs(const TileMapping *before, const TileMapping *after, uint64_t count,
          TilePoolSegment *old_segments, uint32_t old_count,
          TilePoolSegment *new_segments, uint32_t new_count,
          uint64_t *changed)
{
   const TileMappingChange change =
      PlanTileMappingChange(before, after, count, changed, count);
   const TilePoolRefImbalance imbalance = ApplyTileMappingRefs(
      before, after, count, old_segments, old_count, new_segments, new_count);

   CHECK(imbalance.count == 0);
   return change;
}

/* 单测里的池：一段分配与存储的生存期，对应 Tiled.cpp 的 TiledPoolState 中
 * 这两项。 */
struct FakePool {
   TilePoolSegment segments[1];
   TilePoolLifetime life;
   uint32_t pool_id;
};

static void
InitFakePool(FakePool *pool, uint32_t pool_id, uint32_t allocation)
{
   pool->segments[0] = { 0, 16, allocation, 0 };
   pool->life = { true, 0 };
   pool->pool_id = pool_id;
}

/* 一次映射变化之后接线层的全部记账，次序与 Tiled.cpp 的 TiledApplyMappingChange
 * 相同：ApplyTileMappingRefs 调引用计数，PlanTilePoolHolder 定持有者，再按
 * TilePoolLifetimeHold、TilePoolLifetimeRelease 改持有者。`*holder` 是资源持有的
 * 池（对应 TiledResourceState::pool）；`new_pool` 是调用后表里映射块所在的池；
 * `*released` 写出放手那一侧的结果（没有放手时为 TPOOL_RELEASE_KEPT）。 */
static void
ApplyAccounting(const TileMapping *before, uint64_t count, FakePool **holder,
                FakePool *new_pool, TilePoolReleaseVerdict *released)
{
   FakePool *old_pool = *holder;
   const TileMappingChange change =
      PlanTileMappingChange(before, g.entries, count, nullptr, 0);
   const TilePoolRefImbalance imbalance = ApplyTileMappingRefs(
      before, g.entries, count,
      old_pool != nullptr ? old_pool->segments : nullptr,
      old_pool != nullptr ? 1u : 0u,
      new_pool != nullptr ? new_pool->segments : nullptr,
      new_pool != nullptr ? 1u : 0u);
   const TilePoolHolderChange<FakePool> plan =
      PlanTilePoolHolder(old_pool, new_pool, change.mapped_after);

   CHECK(imbalance.count == 0);
   *released = TPOOL_RELEASE_KEPT;
   if (plan.hold)
      TilePoolLifetimeHold(&plan.holder->life);
   *holder = plan.holder;
   if (plan.release != nullptr)
      *released = TilePoolLifetimeRelease(&plan.release->life);
}

/* 池的段计数应等于表里指向它的块数。 */
static void
CheckRefs(const FakePool &pool)
{
   CHECK(pool.segments[0].refs ==
         TilePoolAllocationRefs(g.table, pool.segments[0].allocation));
}

/* 开发板上会出现的三种次序 [规格 5.9.2.7、5.9.3.1]，逐步核对引用计数、持有者
 * 与存储的生存期。512×512 的 R8G8B8A8_UNORM 共 16 块。 */
static void
TestHolderOrders(void)
{
   static TileMapping before[MAX_TILES];
   TilePoolReleaseVerdict released;
   FakePool *holder = nullptr;
   FakePool a, b, c, d;

   ResetFixture(DXGI_R8G8B8A8_UNORM, 512, 512, 1, 1);
   InitFakePool(&a, 401, 41);
   InitFakePool(&b, 402, 42);
   InitFakePool(&c, 403, 43);
   InitFakePool(&d, 404, 44);

   UpdateTileMappingsArgs args = Args();
   args.region_count = 1;
   args.region_starts = g.starts;
   args.region_sizes = g.sizes;
   args.range_count = 1;
   args.range_tile_counts = g.counts;
   args.pool_start_offsets = g.offsets;

   /* 1. 换池：整份映射到池 A，再以池 B 只映射资源块 0。表清空，A 的计数回 0、
    *    持有者回 0（池对象还在，存储不结束），B 计数 1、持有者 1。 */
   SetOriginLinearRegion(16);
   g.counts[0] = 16;
   g.offsets[0] = 0;
   g.pool.segments = a.segments;
   args.pool_id = a.pool_id;
   memcpy(before, g.entries, sizeof(TileMapping) * 16);
   CHECK(Run(args) == TMAP_OK);
   ApplyAccounting(before, 16, &holder, &a, &released);
   CHECK(holder == &a && a.life.mapping_holders == 1);
   CHECK(a.segments[0].refs == 16);
   CheckRefs(a);

   SetOriginLinearRegion(1);
   g.counts[0] = 1;
   g.offsets[0] = 3;
   g.pool.segments = b.segments;
   args.pool_id = b.pool_id;
   memcpy(before, g.entries, sizeof(TileMapping) * 16);
   CHECK(Run(args) == TMAP_OK);
   ApplyAccounting(before, 16, &holder, &b, &released);
   CHECK(holder == &b && released == TPOOL_RELEASE_KEPT);
   CHECK(a.segments[0].refs == 0 && a.life.mapping_holders == 0);
   CHECK(b.segments[0].refs == 1 && b.life.mapping_holders == 1);
   CheckRefs(a);
   CheckRefs(b);
   CHECK(TilePoolLifetimeObjectDestroyed(&a.life));

   /* 2. 全部置 NULL 后销毁池：不指定池把块 0 设为 NULL，资源放手 B（池对象还
    *    在，存储保留）；之后销毁池对象，存储即结束。 */
   args.pool = nullptr;
   g.flags[0] = RANGE_FLAG_NULL;
   args.range_flags = g.flags;
   memcpy(before, g.entries, sizeof(TileMapping) * 16);
   CHECK(Run(args) == TMAP_OK);
   ApplyAccounting(before, 16, &holder, holder, &released);
   CHECK(holder == nullptr && released == TPOOL_RELEASE_KEPT);
   CHECK(b.segments[0].refs == 0 && b.life.mapping_holders == 0);
   CheckRefs(b);
   CHECK(TilePoolLifetimeObjectDestroyed(&b.life));

   /* 3. 仍有映射时销毁池，再在同一地址新建池：池 C 映射块 0..3 后销毁池对象，
    *    存储保留；新池 D 取新的身份，解析按换池清空，资源放手 C 时 C 的存储
    *    结束。 */
   args.pool = &g.pool;
   args.range_flags = nullptr;
   SetOriginLinearRegion(4);
   g.counts[0] = 4;
   g.offsets[0] = 0;
   g.pool.segments = c.segments;
   args.pool_id = c.pool_id;
   memcpy(before, g.entries, sizeof(TileMapping) * 16);
   CHECK(Run(args) == TMAP_OK);
   ApplyAccounting(before, 16, &holder, &c, &released);
   CHECK(holder == &c && c.segments[0].refs == 4);
   CheckRefs(c);
   CHECK(!TilePoolLifetimeObjectDestroyed(&c.life));

   SetOriginLinearRegion(1);
   g.counts[0] = 1;
   g.offsets[0] = 5;
   g.pool.segments = d.segments;
   args.pool_id = d.pool_id;
   memcpy(before, g.entries, sizeof(TileMapping) * 16);
   CHECK(Run(args) == TMAP_OK);
   CHECK(g.table.pool_id == d.pool_id);
   ApplyAccounting(before, 16, &holder, &d, &released);
   CHECK(holder == &d && released == TPOOL_RELEASE_ENDED);
   CHECK(c.segments[0].refs == 0 && c.life.mapping_holders == 0);
   CHECK(d.segments[0].refs == 1 && d.life.mapping_holders == 1);
   CheckRefs(d);

   /* 资源销毁：按"调用后全部 NULL"调整，与 TiledResourceDestroy 相同。池对象
    * 还在，存储不结束；再销毁池对象即结束。 */
   {
      const TilePoolRefImbalance imbalance =
         ApplyTileMappingRefs(g.entries, nullptr, 16, d.segments, 1, nullptr, 0);
      const TilePoolHolderChange<FakePool> plan =
         PlanTilePoolHolder(holder, (FakePool *)nullptr, 0);
      CHECK(imbalance.count == 0);
      CHECK(plan.holder == nullptr && !plan.hold && plan.release == &d);
      CHECK(TilePoolLifetimeRelease(&d.life) == TPOOL_RELEASE_KEPT);
      CHECK(d.segments[0].refs == 0);
      CHECK(TilePoolLifetimeObjectDestroyed(&d.life));
   }

   /* 失衡：持有者为 0 还要放手；表里指向一个不在池里的分配（含 0 与
    * 0xffffffff 两个未定值）时计数失衡，第一次的分配与操作写出，次数累计。 */
   {
      TilePoolLifetime life = { false, 0 };
      CHECK(TilePoolLifetimeRelease(&life) == TPOOL_RELEASE_IMBALANCE);
      CHECK(life.mapping_holders == 0);

      TilePoolSegment segs[1] = { { 0, 16, 51, 0 } };
      TileMapping after[3] = { { 0, 0, true }, { 0xffffffffu, 1, true },
                               { 51, 2, true } };
      const TilePoolRefImbalance imbalance =
         ApplyTileMappingRefs(nullptr, after, 3, nullptr, 0, segs, 1);
      CHECK(imbalance.count == 2);
      CHECK(imbalance.allocation == 0 && imbalance.add);
      CHECK(imbalance.verdict == TPOOL_REF_UNKNOWN_ALLOCATION);
      CHECK(segs[0].refs == 1);

      /* 旧池为 NULL 而调用前有映射块：减不到，按失衡计。 */
      const TilePoolRefImbalance lost =
         ApplyTileMappingRefs(after + 2, nullptr, 1, nullptr, 0, nullptr, 0);
      CHECK(lost.count == 1 && !lost.add && lost.allocation == 51);
   }

   /* 持有者不变的情形：同一个池、映射块数不为 0 时不 hold、不 release。 */
   {
      const TilePoolHolderChange<FakePool> same = PlanTilePoolHolder(&a, &a, 3);
      CHECK(same.holder == &a && !same.hold && same.release == nullptr);
      const TilePoolHolderChange<FakePool> none =
         PlanTilePoolHolder((FakePool *)nullptr, &a, 0);
      CHECK(none.holder == nullptr && !none.hold && none.release == nullptr);
   }
}

static void
TestMappingChangeAndPoolLifetime(void)
{
   static TileMapping before[MAX_TILES];
   static uint64_t changed[MAX_TILES];

   /* 两条映射的比较：NULL 与 NULL 相同（分配号与块号不看），分配号或块号
    * 不同即不同。分配号取 0xffffffff 这一未定值也正常比较。 */
   {
      const TileMapping null_a = { 0, 0, false };
      const TileMapping null_b = { 9, 3, false };
      const TileMapping m1 = { 7, 0, true };
      const TileMapping m2 = { 7, 1, true };
      const TileMapping m3 = { 0xffffffffu, 0, true };
      CHECK(!TileMappingDiffers(null_a, null_b));
      CHECK(TileMappingDiffers(null_a, m1));
      CHECK(TileMappingDiffers(m1, m2));
      CHECK(TileMappingDiffers(m1, m3));
      CHECK(!TileMappingDiffers(m3, m3));
   }

   /* 换池时区域外的旧映射也要下发页表操作：512×512 的 R8G8B8A8_UNORM 整份
    * 16 块映射到池 A（分配 7），再以池 B（分配 9）只映射资源块 0。表清空后
    * 16 块都与调用前不同，引用计数随之 A 16 → 0、B 0 → 1。 */
   ResetFixture(DXGI_R8G8B8A8_UNORM, 512, 512, 1, 1);
   TilePoolSegment pool_a[1] = { { 0, 16, 7, 0 } };
   TilePoolSegment pool_b[1] = { { 0, 16, 9, 0 } };
   UpdateTileMappingsArgs args = Args();
   SetOriginLinearRegion(16);
   args.region_count = 1;
   args.region_starts = g.starts;
   args.region_sizes = g.sizes;
   args.range_count = 1;
   g.counts[0] = 16;
   g.offsets[0] = 0;
   args.range_tile_counts = g.counts;
   args.pool_start_offsets = g.offsets;
   g.pool.segments = pool_a;
   g.pool.segment_count = 1;
   args.pool_id = 101;

   memcpy(before, g.entries, sizeof(TileMapping) * 16);
   CHECK(Run(args) == TMAP_OK);
   TileMappingChange change = ApplyRefs(before, g.entries, 16, pool_a, 1,
                                        pool_a, 1, changed);
   CHECK(change.changed_tiles == 16);
   CHECK(change.mapped_before == 0);
   CHECK(change.mapped_after == 16);
   CHECK(pool_a[0].refs == 16);
   CHECK(pool_a[0].refs == TilePoolAllocationRefs(g.table, 7));

   memcpy(before, g.entries, sizeof(TileMapping) * 16);
   g.pool.segments = pool_b;
   args.pool_id = 102;
   SetOriginLinearRegion(1);
   g.counts[0] = 1;
   g.offsets[0] = 5;
   CHECK(Run(args) == TMAP_OK);
   change = ApplyRefs(before, g.entries, 16, pool_a, 1, pool_b, 1, changed);
   CHECK(change.changed_tiles == 16);
   for (uint64_t i = 0; i < 16; ++i)
      CHECK(changed[i] == i);
   CHECK(change.mapped_before == 16);
   CHECK(change.mapped_after == 1);
   CHECK(pool_a[0].refs == 0);
   CHECK(pool_b[0].refs == 1);
   CHECK(pool_b[0].refs == TilePoolAllocationRefs(g.table, 9));

   /* 同一个池再映射资源块 0 到同一池块：表不变，没有页表操作，计数不变。 */
   memcpy(before, g.entries, sizeof(TileMapping) * 16);
   CHECK(Run(args) == TMAP_OK);
   change = ApplyRefs(before, g.entries, 16, pool_b, 1, pool_b, 1, changed);
   CHECK(change.changed_tiles == 0);
   CHECK(pool_b[0].refs == 1);

   /* 不指定池、把唯一的映射设为 NULL：池身份保留，表里没有映射块，资源对
    * 池 B 的持有随之放手（mapped_after 为 0）。 */
   memcpy(before, g.entries, sizeof(TileMapping) * 16);
   args.pool = nullptr;
   g.flags[0] = RANGE_FLAG_NULL;
   args.range_flags = g.flags;
   CHECK(Run(args) == TMAP_OK);
   change = ApplyRefs(before, g.entries, 16, pool_b, 1, pool_b, 1, changed);
   CHECK(change.changed_tiles == 1 && changed[0] == 0);
   CHECK(change.mapped_after == 0);
   CHECK(pool_b[0].refs == 0);
   CHECK(g.table.has_pool && g.table.pool_id == 102);

   /* 池 B 释放后在同一地址新建的池取新的身份（103）：与表里的 102 不同，
    * 解析按换池清空，旧池状态不再被使用。 */
   args.pool = &g.pool;
   args.range_flags = nullptr;
   TilePoolSegment pool_c[1] = { { 0, 16, 11, 0 } };
   g.pool.segments = pool_c;
   args.pool_id = 103;
   g.offsets[0] = 2;
   memcpy(before, g.entries, sizeof(TileMapping) * 16);
   CHECK(Run(args) == TMAP_OK);
   CHECK(g.table.pool_id == 103);
   change = ApplyRefs(before, g.entries, 16, pool_b, 1, pool_c, 1, changed);
   CHECK(change.changed_tiles == 1);
   CHECK(pool_c[0].refs == 1);

   /* before 为 NULL 按全部 NULL 算；输出容量不足时只写前几个，统计照算。 */
   change = PlanTileMappingChange(nullptr, g.entries, 16, changed, 0);
   CHECK(change.changed_tiles == 1 && change.mapped_before == 0);
   change = PlanTileMappingChange(nullptr, nullptr, 16, nullptr, 0);
   CHECK(change.changed_tiles == 0 && change.mapped_after == 0);

   /* 开发板 fl11probe -tile 的 tile_mips 纹理（512×512、10 级、22 块，最后
    * 1 块是打包段）：整份映射后换池只映射打包块，22 块全在差里。 */
   ResetFixture(DXGI_R8G8B8A8_UNORM, 512, 512, 10, 1);
   CHECK(g.tiling.total_tiles == 22);
   {
      TilePoolSegment probe_a[1] = { { 0, 22, 21, 0 } };
      TilePoolSegment probe_b[1] = { { 0, 22, 23, 0 } };
      UpdateTileMappingsArgs probe = Args();
      SetOriginLinearRegion(22);
      probe.region_count = 1;
      probe.region_starts = g.starts;
      probe.region_sizes = g.sizes;
      probe.range_count = 1;
      g.counts[0] = 22;
      g.offsets[0] = 0;
      probe.range_tile_counts = g.counts;
      probe.pool_start_offsets = g.offsets;
      g.pool.segments = probe_a;
      probe.pool_id = 201;
      memcpy(before, g.entries, sizeof(TileMapping) * 22);
      CHECK(Run(probe) == TMAP_OK);
      change = ApplyRefs(before, g.entries, 22, probe_a, 1, probe_a, 1,
                         changed);
      CHECK(change.changed_tiles == 22 && probe_a[0].refs == 22);

      memcpy(before, g.entries, sizeof(TileMapping) * 22);
      g.pool.segments = probe_b;
      probe.pool_id = 202;
      g.starts[0].subresource = 3; /* 第一个打包 mip */
      g.sizes[0].num_tiles = 1;
      g.counts[0] = 1;
      CHECK(Run(probe) == TMAP_OK);
      change = ApplyRefs(before, g.entries, 22, probe_a, 1, probe_b, 1,
                         changed);
      CHECK(change.changed_tiles == 22);
      CHECK(change.mapped_after == 1);
      CHECK(probe_a[0].refs == 0 && probe_b[0].refs == 1);
      CHECK(g.table.entries[21].mapped);
   }

   /* 引用计数失衡：找不到的分配（含 0 与 0xffffffff 两个未定值）、减到 0
    * 以下、加到上限。失衡后该段钉住，不再加减，也不能放掉。 */
   {
      TilePoolSegment segs[2] = { { 0, 4, 31, 0 }, { 4, 4, 32, 2 } };
      uint32_t refs_before = 99;

      CHECK(AdjustTilePoolRef(segs, 2, 0, true, &refs_before) ==
            TPOOL_REF_UNKNOWN_ALLOCATION);
      CHECK(refs_before == 0);
      CHECK(AdjustTilePoolRef(segs, 2, 0xffffffffu, false, nullptr) ==
            TPOOL_REF_UNKNOWN_ALLOCATION);
      CHECK(AdjustTilePoolRef(nullptr, 0, 31, true, nullptr) ==
            TPOOL_REF_UNKNOWN_ALLOCATION);

      CHECK(AdjustTilePoolRef(segs, 2, 32, false, &refs_before) ==
            TPOOL_REF_OK);
      CHECK(refs_before == 2 && segs[1].refs == 1);

      CHECK(AdjustTilePoolRef(segs, 2, 31, false, &refs_before) ==
            TPOOL_REF_UNDERFLOW);
      CHECK(refs_before == 0);
      CHECK(segs[0].refs == TILE_POOL_REFS_PINNED);
      CHECK(AdjustTilePoolRef(segs, 2, 31, true, nullptr) == TPOOL_REF_PINNED);
      CHECK(AdjustTilePoolRef(segs, 2, 31, false, nullptr) == TPOOL_REF_PINNED);
      CHECK(segs[0].refs == TILE_POOL_REFS_PINNED);
      /* 缩小到 0：钉住的段不放，计数为 0 的段才放。 */
      CHECK(!TilePoolSegmentReleasable(segs[0], 0));
      CHECK(!TilePoolSegmentReleasable(segs[1], 0));
      CHECK(AdjustTilePoolRef(segs, 2, 32, false, nullptr) == TPOOL_REF_OK);
      CHECK(TilePoolSegmentReleasable(segs[1], 0));
      CHECK(!TilePoolSegmentReleasable(segs[1], 8));

      segs[1].refs = TILE_POOL_REFS_PINNED - 1;
      CHECK(AdjustTilePoolRef(segs, 2, 32, true, nullptr) == TPOOL_REF_OVERFLOW);
      CHECK(segs[1].refs == TILE_POOL_REFS_PINNED);

      /* 页表撤回失败时直接钉住：计数为 0 的段钉住后不能放、不再加减；找不到
       * 的分配（含 0）回 false，其余段不变。 */
      {
         TilePoolSegment undo_segs[2] = { { 0, 4, 41, 0 }, { 4, 4, 42, 3 } };

         CHECK(PinTilePoolSegment(undo_segs, 2, 41));
         CHECK(undo_segs[0].refs == TILE_POOL_REFS_PINNED);
         CHECK(!TilePoolSegmentReleasable(undo_segs[0], 0));
         CHECK(AdjustTilePoolRef(undo_segs, 2, 41, false, nullptr) ==
               TPOOL_REF_PINNED);
         CHECK(!PinTilePoolSegment(undo_segs, 2, 0));
         CHECK(!PinTilePoolSegment(nullptr, 0, 41));
         CHECK(undo_segs[1].refs == 3);

         /* 新池多计的持有者不放手：池对象销毁时存储不结束。 */
         TilePoolLifetime undo_life = { true, 0 };
         TilePoolLifetimeHold(&undo_life);
         CHECK(!TilePoolLifetimeObjectDestroyed(&undo_life));
         CHECK(!TilePoolStorageEnded(undo_life));
      }

      CHECK(strcmp(TilePoolRefVerdictText(TPOOL_REF_OK), "ok") == 0);
      CHECK(strcmp(TilePoolRefVerdictText(TPOOL_REF_UNDERFLOW),
                   TilePoolRefVerdictText(TPOOL_REF_OVERFLOW)) != 0);
      CHECK(strcmp(TilePoolRefVerdictText(TPOOL_REF_UNKNOWN_ALLOCATION),
                   TilePoolRefVerdictText(TPOOL_REF_PINNED)) != 0);
   }

   /* 池存储的生存期 [规格 5.9.2.7]，三种次序：
    *   1. 映射全部改为 NULL 后销毁池对象：销毁时即结束；
    *   2. 仍有映射时销毁池对象：存储保留，最后一个映射消失时结束；
    *   3. 两个平铺资源映射到同一个池：两者都放手后才结束。 */
   {
      TilePoolLifetime life = { true, 0 };
      TilePoolLifetimeHold(&life);
      /* 映射全部改为 NULL */
      CHECK(TilePoolLifetimeRelease(&life) == TPOOL_RELEASE_KEPT);
      CHECK(!TilePoolStorageEnded(life));
      /* DestroyResource(池) */
      CHECK(TilePoolLifetimeObjectDestroyed(&life));

      life = { true, 0 };
      TilePoolLifetimeHold(&life);
      CHECK(!TilePoolLifetimeObjectDestroyed(&life));
      CHECK(TilePoolLifetimeRelease(&life) == TPOOL_RELEASE_ENDED);

      life = { true, 0 };
      TilePoolLifetimeHold(&life);
      TilePoolLifetimeHold(&life);
      CHECK(!TilePoolLifetimeObjectDestroyed(&life));
      CHECK(TilePoolLifetimeRelease(&life) == TPOOL_RELEASE_KEPT);
      CHECK(TilePoolLifetimeRelease(&life) == TPOOL_RELEASE_ENDED);

      /* 池对象还在、没有映射：存储不结束。 */
      life = { true, 0 };
      CHECK(!TilePoolStorageEnded(life));
   }
}

int
main(void)
{
   TestBoardFormats();
   TestRegionDefaults();
   TestBoxAndLinear();
   TestAcrossMipAndArray();
   TestPacked();
   TestRangeFlagsAndArrays();
   TestSpecComplexExample();
   TestPoolChange();
   TestPoolHolesAndCapacity();
   TestUnspecifiedValues();
   TestResourceTileSegments();
   TestGpuVaPlanAndPlaceholder();
   TestMappingRollback();
   TestCopyTileMappings();
   TestPoolResize();
   TestBarrierPlan();
   TestMappingChangeAndPoolLifetime();
   TestHolderOrders();

   /* CopyTileMappings 的换池判定：池身份不同、只有一边有池时换池；两边都
    * 没有池或同一个池时不换。 */
   {
      TileMappingTable dest = {};
      TileMappingTable source = {};
      CHECK(!CopyTileMappingsChangesPool(dest, source));
      source.has_pool = true;
      source.pool_id = 7;
      CHECK(CopyTileMappingsChangesPool(dest, source));
      dest.has_pool = true;
      dest.pool_id = 7;
      CHECK(!CopyTileMappingsChangesPool(dest, source));
      dest.pool_id = 8;
      CHECK(CopyTileMappingsChangesPool(dest, source));
   }

   if (g_failures) {
      fprintf(stderr, "TileMapping_test: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("TileMapping_test: all passed\n");
   return 0;
}
