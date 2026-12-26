/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * TileLayout_test.cpp --
 *    平铺资源 Tier 1 布局的 PC 单测（TileLayout.h）。
 *
 *    判据都用真实输入：
 *      1. 开发板实测的设备 Mali-G610：GPU 号 0xa8670005（架构 10），纹理
 *         特性寄存器原值 0xc1ffff9e。GPU 号折算成架构的写法与
 *         d3d12_arch_from_gpu_id 相同。
 *      2. 块形状表（1 个采样、4 个采样）逐行核对，含 8、16、32、64、128 位
 *         与 BC1～BC7；4 个采样时宽高各除以 2。
 *      3. 非法组合逐个核对：128 位 4 采样、96 位、视频、1 位、含模板、一维、
 *         三维、2/8/16 采样、BC 配 4 采样、缓冲上的 BC。
 *      4. 打包 mip 的起点、块数取整、数组限制与整份资源打包。
 *      5. 线性 CPU 布局：整块宽行距、多重采样按采样号交错、BC 按 4×4 块、
 *         右缘与下缘不满一块时的空洞 [规格 5.9.3.3]。
 *      6. 建立路径加的：DXGI 格式号逐档映射（含 68、69 按视频拒绝）、映射后的块
 *         形状与非法组合、Mali U 形布局的标准块 64 KiB 与打包段字节数、
 *         1024×1024 32 位的打包起点与块数、平铺资源采样数查询的支持判定
 *         （第 13～16 节）。
 *      7. 块到 GPU 地址段：U 形布局的 mip 偏移与数组步长、标准块逐行分段
 *         （32 位 8 KiB × 8 行、8 位 4 KiB × 16 行、64 位 16 KiB × 4 行、
 *         BC1 4 KiB × 16 行）、4 个采样按采样平面、打包段与标准 mip 的边界、
 *         平铺缓冲一段、数组切片与 mip 及块坐标的组合、开发板实测的 BC1、
 *         BC2（第 17～24 节）。
 *      8. 打包尾部逐级的起点与字节数：开发板 fl11probe -tile 的 tile_mips 纹理
 *         （512×512 R8G8B8A8_UNORM、10 级，第 3～9 级打包）与 128×128 的 8 级链，
 *         每级落在打包段的一个 64 KiB 块内（第 25 节）。期望值与 panfrost 的
 *         pan_image_layout_init 在同一组参数下排出的偏移逐项相同。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build 的 d3d10umd_tile_layout。只包含
 *    TileLayout.h，不依赖 WDK、D3D、gallium 与 meson 的其它目标。
 * 文档：D11-OPT-TILE
 */

#include "TileLayout.h"
#include "TileLayoutModel_test.h"

#include <stdio.h>
#include <string.h>

using namespace d3d10umd_tile;
using namespace d3d10umd_tile_model;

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

static FormatDesc
Fmt(TileFormat format, bool stencil = false)
{
   FormatDesc desc = {};

   desc.format = format;
   desc.has_stencil = stencil;
   return desc;
}

static void
ExpectShape(TileFormat format, uint32_t sample_count, uint32_t width,
            uint32_t height)
{
   TileShape shape = {};
   const TileShapeVerdict verdict =
      TileShapeFor(RESOURCE_TEXTURE_2D, Fmt(format), sample_count, &shape);

   if (verdict != TILE_SHAPE_OK || shape.width != width ||
       shape.height != height || shape.depth != 1) {
      fprintf(stderr,
              "FAIL shape: format %d samples %u -> verdict %d %ux%u%u, "
              "expected 2D %ux%u1\n",
              (int)format, sample_count, (int)verdict, shape.width,
              shape.height, shape.depth, width, height);
      ++g_failures;
   }
}

static void
ExpectVerdict(TileFormat format, bool stencil, uint32_t sample_count,
              ResourceKind kind, TileShapeVerdict expected)
{
   TileShape shape = {};
   const TileShapeVerdict verdict =
      TileShapeFor(kind, Fmt(format, stencil), sample_count, &shape);

   if (verdict != expected) {
      fprintf(stderr,
              "FAIL verdict: format %d stencil %d samples %u kind %d -> %d, "
              "expected %d\n",
              (int)format, stencil, sample_count, (int)kind, (int)verdict,
              (int)expected);
      ++g_failures;
   }
}

/* ---- 1. 块形状表：1 个采样与 4 个采样 --------------------------------- */

static void
TestShapeTable1Sample(void)
{
   ExpectShape(TILE_FMT_BPP8, 1, 256, 256);
   ExpectShape(TILE_FMT_BPP16, 1, 256, 128);
   ExpectShape(TILE_FMT_BPP32, 1, 128, 128);
   ExpectShape(TILE_FMT_BPP64, 1, 128, 64);
   ExpectShape(TILE_FMT_BPP128, 1, 64, 64);
   ExpectShape(TILE_FMT_BC1, 1, 512, 256);
   ExpectShape(TILE_FMT_BC2, 1, 256, 256);
   ExpectShape(TILE_FMT_BC3, 1, 256, 256);
   ExpectShape(TILE_FMT_BC4, 1, 512, 256);
   ExpectShape(TILE_FMT_BC5, 1, 256, 256);
   ExpectShape(TILE_FMT_BC6, 1, 256, 256);
   ExpectShape(TILE_FMT_BC7, 1, 256, 256);
}

static void
TestShapeTable4Samples(void)
{
   /* 4 个采样时宽高各除以 2 [规格 5.9.2.8.2]。 */
   ExpectShape(TILE_FMT_BPP8, 4, 128, 128);
   ExpectShape(TILE_FMT_BPP16, 4, 128, 64);
   ExpectShape(TILE_FMT_BPP32, 4, 64, 64);
   ExpectShape(TILE_FMT_BPP64, 4, 64, 32);

   /* 128 位不支持 4 个采样；BC 没有多重采样格式。 */
   ExpectVerdict(TILE_FMT_BPP128, false, 4, RESOURCE_TEXTURE_2D,
                 TILE_SHAPE_REJECT_128BPP_MSAA);
   ExpectVerdict(TILE_FMT_BC1, false, 4, RESOURCE_TEXTURE_2D,
                 TILE_SHAPE_REJECT_BC_MSAA);
   ExpectVerdict(TILE_FMT_BC7, false, 4, RESOURCE_TEXTURE_2D,
                 TILE_SHAPE_REJECT_BC_MSAA);
}

/* ---- 2. 非法组合 ------------------------------------------------------- */

static void
TestShapeRejects(void)
{
   /* 表外位宽：96 位、视频、1 位等其余位宽。 */
   ExpectVerdict(TILE_FMT_BPP96, false, 1, RESOURCE_TEXTURE_2D,
                 TILE_SHAPE_REJECT_FORMAT);
   ExpectVerdict(TILE_FMT_VIDEO, false, 1, RESOURCE_TEXTURE_2D,
                 TILE_SHAPE_REJECT_FORMAT);
   ExpectVerdict(TILE_FMT_OTHER, false, 1, RESOURCE_TEXTURE_2D,
                 TILE_SHAPE_REJECT_FORMAT);

   /* 含模板的格式不支持平铺。 */
   ExpectVerdict(TILE_FMT_BPP32, true, 1, RESOURCE_TEXTURE_2D,
                 TILE_SHAPE_REJECT_STENCIL);
   ExpectVerdict(TILE_FMT_BPP128, true, 4, RESOURCE_TEXTURE_2D,
                 TILE_SHAPE_REJECT_STENCIL);

   /* 一维、三维纹理不支持；缓冲走字节块。 */
   ExpectVerdict(TILE_FMT_BPP32, false, 1, RESOURCE_TEXTURE_1D,
                 TILE_SHAPE_REJECT_DIMENSION);
   ExpectVerdict(TILE_FMT_BPP32, false, 1, RESOURCE_TEXTURE_3D,
                 TILE_SHAPE_REJECT_DIMENSION);
   ExpectVerdict(TILE_FMT_BPP8, false, 1, RESOURCE_TEXTURE_3D,
                 TILE_SHAPE_REJECT_DIMENSION);

   /* Tier 1 只有 1 与 4 个采样。 */
   ExpectVerdict(TILE_FMT_BPP32, false, 0, RESOURCE_TEXTURE_2D,
                 TILE_SHAPE_REJECT_SAMPLES);
   ExpectVerdict(TILE_FMT_BPP32, false, 2, RESOURCE_TEXTURE_2D,
                 TILE_SHAPE_REJECT_SAMPLES);
   ExpectVerdict(TILE_FMT_BPP32, false, 3, RESOURCE_TEXTURE_2D,
                 TILE_SHAPE_REJECT_SAMPLES);
   ExpectVerdict(TILE_FMT_BPP32, false, 8, RESOURCE_TEXTURE_2D,
                 TILE_SHAPE_REJECT_SAMPLES);
   ExpectVerdict(TILE_FMT_BPP32, false, 16, RESOURCE_TEXTURE_2D,
                 TILE_SHAPE_REJECT_SAMPLES);
}

static void
TestBufferShape(void)
{
   TileShape shape = {};
   const TileShapeVerdict verdict =
      TileShapeFor(RESOURCE_BUFFER, Fmt(TILE_FMT_BPP32), 1, &shape);

   CHECK(verdict == TILE_SHAPE_OK);
   CHECK(shape.width == 65536);
   CHECK(shape.height == 1);
   CHECK(shape.depth == 1);

   /* 缓冲没有多重采样，也没有压缩格式与模板格式。 */
   ExpectVerdict(TILE_FMT_BPP32, false, 4, RESOURCE_BUFFER,
                 TILE_SHAPE_REJECT_SAMPLES);
   ExpectVerdict(TILE_FMT_BPP32, true, 1, RESOURCE_BUFFER,
                 TILE_SHAPE_REJECT_STENCIL);
   ExpectVerdict(TILE_FMT_BC1, false, 1, RESOURCE_BUFFER,
                 TILE_SHAPE_REJECT_FORMAT);
}

/* ---- 3. mip 与块坐标 --------------------------------------------------- */

static void
TestMipChain(void)
{
   CHECK(MipDimension(512, 0) == 512);
   CHECK(MipDimension(512, 1) == 256);
   CHECK(MipDimension(512, 2) == 128);
   CHECK(MipDimension(512, 3) == 64);
   CHECK(MipDimension(512, 4) == 32);
   CHECK(MipDimension(512, 8) == 2);
   CHECK(MipDimension(512, 9) == 1);
   CHECK(MipDimension(512, 10) == 1);
   CHECK(MipDimension(3, 0) == 3);
   CHECK(MipDimension(3, 1) == 1);
   CHECK(MipDimension(1, 7) == 1);
   CHECK(MipDimension(0, 0) == 0);

   CHECK(MipLevelsFor(512, 512) == 10);
   CHECK(MipLevelsFor(512, 1) == 10);
   CHECK(MipLevelsFor(300, 200) == 9);
   CHECK(MipLevelsFor(3, 1) == 2);
   CHECK(MipLevelsFor(1, 1) == 1);
   CHECK(MipLevelsFor(0, 16) == 0);
}

static void
TestTileCounts(void)
{
   const TileShape shape = {128, 128, 1};

   CHECK(TilesForDimension(300, 128) == 3);
   CHECK(TilesForDimension(128, 128) == 1);
   CHECK(TilesForDimension(129, 128) == 2);
   CHECK(TilesForDimension(1, 128) == 1);
   CHECK(TilesForDimension(0, 128) == 0);
   CHECK(TilesForDimension(300, 0) == 0);

   CHECK(TileCountForMip(512, 512, shape) == 16);
   CHECK(TileCountForMip(256, 256, shape) == 4);
   CHECK(TileCountForMip(300, 200, shape) == 6);
   CHECK(TileCountForMip(1, 1, shape) == 1);
   CHECK(TileCountForMip(0, 128, shape) == 0);
}

static void
TestCoordinates(void)
{
   const TileShape shape = {128, 128, 1};
   uint32_t tx = 99;
   uint32_t ty = 99;
   PixelRect rect = {};

   TileCoordForPixel(0, 0, shape, &tx, &ty);
   CHECK(tx == 0 && ty == 0);
   TileCoordForPixel(127, 127, shape, &tx, &ty);
   CHECK(tx == 0 && ty == 0);
   TileCoordForPixel(128, 128, shape, &tx, &ty);
   CHECK(tx == 1 && ty == 1);
   TileCoordForPixel(300, 200, shape, &tx, &ty);
   CHECK(tx == 2 && ty == 1);

   CHECK(PixelRectForTile(0, 0, 300, 200, shape, &rect));
   CHECK(rect.x == 0 && rect.y == 0 && rect.width == 128 && rect.height == 128);
   CHECK(PixelRectForTile(2, 0, 300, 200, shape, &rect));
   CHECK(rect.x == 256 && rect.y == 0);
   CHECK(rect.width == 44 && rect.height == 128);
   CHECK(PixelRectForTile(2, 1, 300, 200, shape, &rect));
   CHECK(rect.x == 256 && rect.y == 128);
   CHECK(rect.width == 44 && rect.height == 72);

   CHECK(!PixelRectForTile(3, 0, 300, 200, shape, &rect));
   CHECK(!PixelRectForTile(0, 2, 300, 200, shape, &rect));
   CHECK(!PixelRectForTile(0, 0, 0, 200, shape, &rect));

   CHECK(MipUsesStandardShape(512, 256, shape));
   CHECK(!MipUsesStandardShape(512, 192, shape));
}

/* ---- 4. 打包 mip ------------------------------------------------------- */

static void
TestPacking(void)
{
   const TileShape bpp32_shape = {128, 128, 1};
   const TileShape bpp8_shape = {256, 256, 1};

   /* 512×512 的 32 位链：512、256、128 是整数倍，64 起不是。 */
   CHECK(FirstPackedMip(512, 512, 10, bpp32_shape) == 3);
   CHECK(FirstPackedMip(512, 512, 3, bpp32_shape) == 3);
   CHECK(FirstPackedMip(512, 512, 4, bpp32_shape) == 3);
   CHECK(FirstPackedMip(128, 128, 1, bpp32_shape) == 1);

   /* 512×256 的 8 位链：最细一维 256 是块高，第二级 256×128 的 128 不是
    * 块高的整数倍。 */
   CHECK(FirstPackedMip(512, 256, 10, bpp8_shape) == 1);

   CHECK(PackedTileCount(0) == 0);
   CHECK(PackedTileCount(1) == 1);
   CHECK(PackedTileCount(65535) == 1);
   CHECK(PackedTileCount(65536) == 1);
   CHECK(PackedTileCount(65537) == 2);
   CHECK(PackedTileCount(200001) == 4);

   CHECK(BufferTileCount(0) == 0);
   CHECK(BufferTileCount(1) == 1);
   CHECK(BufferTileCount(65535) == 1);
   CHECK(BufferTileCount(65536) == 1);
   CHECK(BufferTileCount(65537) == 2);
   CHECK(BufferTileCount(1048576) == 16);
}

/* ---- 5. 整份资源的布局 ------------------------------------------------- */

static void
TestTiling(void)
{
   TextureTiling tiling = {};

   /* 512×512、32 位、5 级 mip：前三级标准（16+4+1 块），后两级打包（2 块）。 */
   CHECK(DescribeTexture2DTiling(Fmt(TILE_FMT_BPP32), 1, 512, 512, 5, 1,
                                 70000, &tiling) == TILE_SHAPE_OK);
   CHECK(tiling.shape.width == 128 && tiling.shape.height == 128);
   CHECK(tiling.base_width == 512 && tiling.base_height == 512);
   CHECK(tiling.standard_mips == 3);
   CHECK(tiling.packed_mips == 2);
   CHECK(tiling.standard_tiles == 21);
   CHECK(tiling.packed_tiles == 2);
   CHECK(tiling.tiles_per_slice == 23);
   CHECK(tiling.total_tiles == 23);
   CHECK(tiling.packed_start_tile == 21);

   /* 同样的尺寸只取前三级 mip：全部标准，数组大小 6（立方）可以。 */
   CHECK(DescribeTexture2DTiling(Fmt(TILE_FMT_BPP32), 1, 512, 512, 3, 6, 0,
                                 &tiling) == TILE_SHAPE_OK);
   CHECK(tiling.standard_mips == 3);
   CHECK(tiling.packed_mips == 0);
   CHECK(tiling.standard_tiles == 21);
   CHECK(tiling.packed_tiles == 0);
   CHECK(tiling.tiles_per_slice == 21);
   CHECK(tiling.total_tiles == 126);
   CHECK(tiling.packed_start_tile == 21);

   /* 有打包 mip 时数组大小不能大于 1。 */
   CHECK(DescribeTexture2DTiling(Fmt(TILE_FMT_BPP32), 1, 512, 512, 5, 2,
                                 70000, &tiling) ==
         TILE_SHAPE_REJECT_ARRAY_PACKED);

   /* 有打包 mip 但没给字节数。 */
   CHECK(DescribeTexture2DTiling(Fmt(TILE_FMT_BPP32), 1, 512, 512, 5, 1, 0,
                                 &tiling) == TILE_SHAPE_REJECT_PACKED_BYTES);

   /* mip 级数超过链长。 */
   CHECK(DescribeTexture2DTiling(Fmt(TILE_FMT_BPP32), 1, 512, 512, 11, 1, 0,
                                 &tiling) == TILE_SHAPE_REJECT_MIP_LEVELS);
   CHECK(DescribeTexture2DTiling(Fmt(TILE_FMT_BPP32), 1, 512, 512, 0, 1, 0,
                                 &tiling) == TILE_SHAPE_REJECT_MIP_LEVELS);

   /* 数组大小为 0。 */
   CHECK(DescribeTexture2DTiling(Fmt(TILE_FMT_BPP32), 1, 512, 512, 3, 0, 0,
                                 &tiling) == TILE_SHAPE_REJECT_ARRAY_SIZE);

   /* 128 位 4 采样在建资源这一层就拒绝。 */
   CHECK(DescribeTexture2DTiling(Fmt(TILE_FMT_BPP128), 4, 512, 512, 1, 1, 0,
                                 &tiling) == TILE_SHAPE_REJECT_128BPP_MSAA);

   /* 整份资源都打包：300×200 的 32 位，最细一级 300 就不是 128 的整数倍。 */
   CHECK(DescribeTexture2DTiling(Fmt(TILE_FMT_BPP32), 1, 300, 200, 9, 1,
                                 250000, &tiling) == TILE_SHAPE_OK);
   CHECK(tiling.standard_mips == 0);
   CHECK(tiling.packed_mips == 9);
   CHECK(tiling.standard_tiles == 0);
   CHECK(tiling.packed_tiles == 4);
   CHECK(tiling.tiles_per_slice == 4);
   CHECK(tiling.total_tiles == 4);
   CHECK(tiling.packed_start_tile == 0);
}

static void
TestSubresourceTiling(void)
{
   TextureTiling tiling = {};
   SubresourceTiling sub = {};

   CHECK(DescribeTexture2DTiling(Fmt(TILE_FMT_BPP32), 1, 512, 512, 5, 1,
                                 70000, &tiling) == TILE_SHAPE_OK);

   CHECK(SubresourceTilingFor(tiling, 0, &sub));
   CHECK(sub.width_in_tiles == 4 && sub.height_in_tiles == 4);
   CHECK(sub.depth_in_tiles == 1 && sub.start_tile_index == 0);

   CHECK(SubresourceTilingFor(tiling, 1, &sub));
   CHECK(sub.width_in_tiles == 2 && sub.height_in_tiles == 2);
   CHECK(sub.start_tile_index == 16);

   CHECK(SubresourceTilingFor(tiling, 2, &sub));
   CHECK(sub.width_in_tiles == 1 && sub.height_in_tiles == 1);
   CHECK(sub.start_tile_index == 20);

   /* 打包 mip 的子资源：三个方向都是 0，起点是 PACKED_TILE。 */
   CHECK(SubresourceTilingFor(tiling, 3, &sub));
   CHECK(sub.width_in_tiles == 0 && sub.height_in_tiles == 0);
   CHECK(sub.depth_in_tiles == 0 && sub.start_tile_index == PACKED_TILE);
   CHECK(SubresourceTilingFor(tiling, 4, &sub));
   CHECK(sub.start_tile_index == PACKED_TILE);

   CHECK(!SubresourceTilingFor(tiling, 5, &sub));

   /* 数组：mip 变化最快，切片在外层。 */
   CHECK(DescribeTexture2DTiling(Fmt(TILE_FMT_BPP32), 1, 512, 512, 3, 6, 0,
                                 &tiling) == TILE_SHAPE_OK);
   CHECK(SubresourceTilingFor(tiling, 3, &sub));
   CHECK(sub.width_in_tiles == 4 && sub.start_tile_index == 21);
   CHECK(SubresourceTilingFor(tiling, 5, &sub));
   CHECK(sub.width_in_tiles == 1 && sub.start_tile_index == 41);
   CHECK(!SubresourceTilingFor(tiling, 18, &sub));
}

/* ---- 6. 线性 CPU 布局 -------------------------------------------------- */

static void
TestLinearLayout(void)
{
   const TileShape bpp32 = {128, 128, 1};
   const TileShape bpp32_msaa4 = {64, 64, 1};
   const TileShape bpp8 = {256, 256, 1};
   const TileShape bc1 = {512, 256, 1};
   uint64_t offset = 0;

   /* 非压缩：行距是整块宽度的字节数，右缘不满一块不缩短行距。 */
   CHECK(LinearRowPitch(bpp32, Fmt(TILE_FMT_BPP32), 1) == 512);
   CHECK(LinearRowPitch(bpp8, Fmt(TILE_FMT_BPP8), 1) == 256);
   CHECK(LinearRowPitch(bpp32_msaa4, Fmt(TILE_FMT_BPP32), 4) == 1024);
   CHECK(LinearRowPitch(bc1, Fmt(TILE_FMT_BC1), 1) == 1024);
   CHECK(LinearRowPitch(bpp32, Fmt(TILE_FMT_BPP96), 1) == 0);

   CHECK(LinearTileOffset(0) == 0);
   CHECK(LinearTileOffset(1) == 65536);
   CHECK(LinearTileOffset(3) == 196608);
   CHECK(LinearSubresourceBytes(3) == 196608);

   CHECK(LinearBlockOffsetInTile(0, 0, 0, bpp32, Fmt(TILE_FMT_BPP32), 1,
                                 &offset));
   CHECK(offset == 0);
   CHECK(LinearBlockOffsetInTile(1, 0, 0, bpp32, Fmt(TILE_FMT_BPP32), 1,
                                 &offset));
   CHECK(offset == 4);
   CHECK(LinearBlockOffsetInTile(0, 1, 0, bpp32, Fmt(TILE_FMT_BPP32), 1,
                                 &offset));
   CHECK(offset == 512);
   CHECK(LinearBlockOffsetInTile(127, 127, 0, bpp32, Fmt(TILE_FMT_BPP32), 1,
                                 &offset));
   CHECK(offset == 65532);

   /* 多重采样按采样号交错：一个像素的 4 个采样在前，才轮到下一个像素。 */
   CHECK(LinearBlockOffsetInTile(0, 0, 1, bpp32_msaa4, Fmt(TILE_FMT_BPP32), 4,
                                 &offset));
   CHECK(offset == 4);
   CHECK(LinearBlockOffsetInTile(0, 0, 2, bpp32_msaa4, Fmt(TILE_FMT_BPP32), 4,
                                 &offset));
   CHECK(offset == 8);
   CHECK(LinearBlockOffsetInTile(0, 0, 3, bpp32_msaa4, Fmt(TILE_FMT_BPP32), 4,
                                 &offset));
   CHECK(offset == 12);
   CHECK(LinearBlockOffsetInTile(1, 0, 0, bpp32_msaa4, Fmt(TILE_FMT_BPP32), 4,
                                 &offset));
   CHECK(offset == 16);
   CHECK(LinearBlockOffsetInTile(0, 1, 0, bpp32_msaa4, Fmt(TILE_FMT_BPP32), 4,
                                 &offset));
   CHECK(offset == 1024);

   /* BC 的寻址单位是 4×4 块：一行 128 个块，每块 8 字节。 */
   CHECK(LinearBlockOffsetInTile(1, 0, 0, bc1, Fmt(TILE_FMT_BC1), 1, &offset));
   CHECK(offset == 8);
   CHECK(LinearBlockOffsetInTile(0, 1, 0, bc1, Fmt(TILE_FMT_BC1), 1, &offset));
   CHECK(offset == 1024);
   CHECK(LinearBlockOffsetInTile(127, 63, 0, bc1, Fmt(TILE_FMT_BC1), 1,
                                 &offset));
   CHECK(offset == 65528);
   CHECK(LinearBlockOffsetInTile(64, 0, 0, bc1, Fmt(TILE_FMT_BC2), 1, &offset));
   CHECK(offset == 1024);

   /* 坐标越界、采样号越界、表外格式都返回 false。 */
   CHECK(!LinearBlockOffsetInTile(128, 0, 0, bpp32, Fmt(TILE_FMT_BPP32), 1,
                                  &offset));
   CHECK(!LinearBlockOffsetInTile(0, 128, 0, bpp32, Fmt(TILE_FMT_BPP32), 1,
                                  &offset));
   CHECK(!LinearBlockOffsetInTile(0, 0, 1, bpp32, Fmt(TILE_FMT_BPP32), 1,
                                  &offset));
   CHECK(!LinearBlockOffsetInTile(0, 0, 0, bpp32, Fmt(TILE_FMT_BPP96), 1,
                                  &offset));
}

/* ---- 7. 开发板的格式族 --------------------------------------------------- */

static void
TestHardwareFormats(void)
{
   /* 开发板：GPU 号 0xa8670005 是 Mali-G610、架构 10；特性寄存器 0xc1ffff9e
    * 的 BC1～BC7 位全为 1。 */
   CHECK(BOARD_GPU_ID == 0xa8670005u);
   CHECK(BOARD_ARCH == 10);
   CHECK((BOARD_TEXFEAT & (1u << 7)) != 0);
   CHECK((BOARD_TEXFEAT & (1u << 8)) != 0);
   CHECK((BOARD_TEXFEAT & (1u << 9)) != 0);
   CHECK((BOARD_TEXFEAT & (1u << 10)) != 0);
   CHECK((BOARD_TEXFEAT & (1u << 12)) != 0);
   CHECK((BOARD_TEXFEAT & (1u << 14)) != 0);
   CHECK((BOARD_TEXFEAT & (1u << 16)) != 0);

   const TileFormat bc_formats[] = {
      TILE_FMT_BC1, TILE_FMT_BC2, TILE_FMT_BC3, TILE_FMT_BC4,
      TILE_FMT_BC5, TILE_FMT_BC6, TILE_FMT_BC7,
   };
   for (uint32_t i = 0; i < sizeof bc_formats / sizeof bc_formats[0]; ++i) {
      CHECK(TiledFormatPresentOnGpu(BOARD_ARCH, BOARD_TEXFEAT, bc_formats[i]));
   }

   /* 非压缩格式不看特性位。 */
   CHECK(TiledFormatPresentOnGpu(BOARD_ARCH, BOARD_TEXFEAT, TILE_FMT_BPP8));
   CHECK(TiledFormatPresentOnGpu(0, 0, TILE_FMT_BPP32));

   /* 清掉 BC1 的位：只有 BC1 不在，其余 BC 仍在。 */
   const uint32_t no_bc1 = BOARD_TEXFEAT & ~(1u << 7);
   CHECK(!TiledFormatPresentOnGpu(BOARD_ARCH, no_bc1, TILE_FMT_BC1));
   CHECK(TiledFormatPresentOnGpu(BOARD_ARCH, no_bc1, TILE_FMT_BC2));
   CHECK(TiledFormatPresentOnGpu(BOARD_ARCH, no_bc1, TILE_FMT_BC4));

   /* BC6H 的 UF16 与 SF16 任一位在场即可用这一族。 */
   const uint32_t bc6_sf16_only =
      (BOARD_TEXFEAT & ~(1u << 14)) | (1u << 15);
   CHECK(TiledFormatPresentOnGpu(BOARD_ARCH, bc6_sf16_only, TILE_FMT_BC6));
   CHECK(!TiledFormatPresentOnGpu(
      BOARD_ARCH, BOARD_TEXFEAT & ~((1u << 14) | (1u << 15)), TILE_FMT_BC6));

   /* 特性位全 0：所有 BC 族都不在。 */
   for (uint32_t i = 0; i < sizeof bc_formats / sizeof bc_formats[0]; ++i)
      CHECK(!TiledFormatPresentOnGpu(BOARD_ARCH, 0, bc_formats[i]));

   /* 没有这一套纹理特性枚举的架构：BC 族不报，非压缩格式照旧。 */
   CHECK(!TiledFormatPresentOnGpu(9, BOARD_TEXFEAT, TILE_FMT_BC1));
   CHECK(TiledFormatPresentOnGpu(9, BOARD_TEXFEAT, TILE_FMT_BPP32));
}

/* ---- 13. DXGI 格式号映射：每档位宽、BC 族、视频与表外 ------------------ */

static void
ExpectDxgi(uint32_t dxgi, TileFormat expected, bool stencil)
{
   const FormatDesc desc = TileFormatForDxgi(dxgi);

   if (desc.format != expected || desc.has_stencil != stencil) {
      fprintf(stderr,
              "FAIL dxgi %u -> format %d stencil %d, expected %d %d\n", dxgi,
              (int)desc.format, (int)desc.has_stencil, (int)expected,
              (int)stencil);
      ++g_failures;
   }
}

static void
ExpectDxgiShape(uint32_t dxgi, uint32_t sample_count, uint32_t width,
                uint32_t height)
{
   TileShape shape = {};
   const FormatDesc desc = TileFormatForDxgi(dxgi);
   const TileShapeVerdict verdict =
      TileShapeFor(RESOURCE_TEXTURE_2D, desc, sample_count, &shape);

   if (verdict != TILE_SHAPE_OK || shape.width != width ||
       shape.height != height) {
      fprintf(stderr,
              "FAIL dxgi shape: %u samples %u -> verdict %d %ux%u, expected "
              "%ux%u\n", dxgi, sample_count, (int)verdict, shape.width,
              shape.height, width, height);
      ++g_failures;
   }
}

static void
TestDxgiClassification(void)
{
   /* R32G32B32A32：128 位；R32G32B32：96 位；R16G16B16A16 与 R32G32：64 位 */
   for (uint32_t i = 1; i <= 4; ++i)
      ExpectDxgi(i, TILE_FMT_BPP128, false);
   for (uint32_t i = 5; i <= 8; ++i)
      ExpectDxgi(i, TILE_FMT_BPP96, false);
   for (uint32_t i = 9; i <= 14; ++i)
      ExpectDxgi(i, TILE_FMT_BPP64, false);
   for (uint32_t i = 15; i <= 18; ++i)
      ExpectDxgi(i, TILE_FMT_BPP64, false);

   /* R32G8X24：19～22 整族带模板位（21 的 X8X24 是模板填充位） */
   ExpectDxgi(19, TILE_FMT_BPP64, true);
   ExpectDxgi(20, TILE_FMT_BPP64, true);
   ExpectDxgi(21, TILE_FMT_BPP64, true);
   ExpectDxgi(22, TILE_FMT_BPP64, true);

   /* R10G10B10A2、R11G11B10、R8G8B8A8、R16G16、R32：32 位 */
   for (uint32_t i = 23; i <= 43; ++i)
      ExpectDxgi(i, TILE_FMT_BPP32, false);

   /* R24G8（44～47）整族带模板位（46 的 8 位填充为模板位） */
   ExpectDxgi(44, TILE_FMT_BPP32, true);
   ExpectDxgi(45, TILE_FMT_BPP32, true);
   ExpectDxgi(46, TILE_FMT_BPP32, true);
   ExpectDxgi(47, TILE_FMT_BPP32, true);

   /* R8G8、R16：16 位；R8、A8：8 位 */
   for (uint32_t i = 48; i <= 52; ++i)
      ExpectDxgi(i, TILE_FMT_BPP16, false);
   for (uint32_t i = 53; i <= 59; ++i)
      ExpectDxgi(i, TILE_FMT_BPP16, false);
   for (uint32_t i = 60; i <= 65; ++i)
      ExpectDxgi(i, TILE_FMT_BPP8, false);

   /* R1_UNORM 是表外；R9G9B9E5 是 32 位 */
   ExpectDxgi(66, TILE_FMT_OTHER, false);
   ExpectDxgi(67, TILE_FMT_BPP32, false);

   /* 68、69 把两个像素打包在一个 32 位字里：归到视频档，按表外拒绝 */
   ExpectDxgi(68, TILE_FMT_VIDEO, false);
   ExpectDxgi(69, TILE_FMT_VIDEO, false);

   /* BC1～BC7 */
   for (uint32_t i = 70; i <= 72; ++i)
      ExpectDxgi(i, TILE_FMT_BC1, false);
   for (uint32_t i = 73; i <= 75; ++i)
      ExpectDxgi(i, TILE_FMT_BC2, false);
   for (uint32_t i = 76; i <= 78; ++i)
      ExpectDxgi(i, TILE_FMT_BC3, false);
   for (uint32_t i = 79; i <= 81; ++i)
      ExpectDxgi(i, TILE_FMT_BC4, false);
   for (uint32_t i = 82; i <= 84; ++i)
      ExpectDxgi(i, TILE_FMT_BC5, false);

   /* B5G6R5、B5G5R5A1、B4G4R4A4：16 位；B8G8R8A8 族与 XR_BIAS：32 位 */
   ExpectDxgi(85, TILE_FMT_BPP16, false);
   ExpectDxgi(86, TILE_FMT_BPP16, false);
   for (uint32_t i = 87; i <= 93; ++i)
      ExpectDxgi(i, TILE_FMT_BPP32, false);

   /* BC6H、BC7 */
   for (uint32_t i = 94; i <= 96; ++i)
      ExpectDxgi(i, TILE_FMT_BC6, false);
   for (uint32_t i = 97; i <= 99; ++i)
      ExpectDxgi(i, TILE_FMT_BC7, false);

   /* 100～114 是视频格式；115 是 B4G4R4A4_UNORM（16 位）；130～132 是
    * P208/V208/V408 三个视频格式；0（UNKNOWN）、189、190、191 与表外的大值
    * 归表外（191 的 A4B4G4R4 本驱动没有映射）。 */
   for (uint32_t i = 100; i <= 114; ++i)
      ExpectDxgi(i, TILE_FMT_VIDEO, false);
   ExpectDxgi(115, TILE_FMT_BPP16, false);
   for (uint32_t i = 130; i <= 132; ++i)
      ExpectDxgi(i, TILE_FMT_VIDEO, false);
   ExpectDxgi(0, TILE_FMT_OTHER, false);
   ExpectDxgi(189, TILE_FMT_OTHER, false);
   ExpectDxgi(191, TILE_FMT_OTHER, false);
   ExpectDxgi(0xFFFFFFFFu, TILE_FMT_OTHER, false);

   /* 位宽与采样数逐档：用映射后的 FormatDesc 查块形状 */
   ExpectDxgiShape(28, 1, 128, 128);    /* R8G8B8A8_UNORM */
   ExpectDxgiShape(28, 4, 64, 64);
   ExpectDxgiShape(61, 1, 256, 256);    /* R8_UNORM */
   ExpectDxgiShape(61, 4, 128, 128);
   ExpectDxgiShape(56, 1, 256, 128);    /* R16_UNORM */
   ExpectDxgiShape(56, 4, 128, 64);
   ExpectDxgiShape(10, 1, 128, 64);     /* R16G16B16A16_FLOAT */
   ExpectDxgiShape(10, 4, 64, 32);
   ExpectDxgiShape(2, 1, 64, 64);       /* R32G32B32A32_FLOAT */
   ExpectDxgiShape(71, 1, 512, 256);    /* BC1_UNORM */
   ExpectDxgiShape(74, 1, 256, 256);    /* BC2_UNORM */
   ExpectDxgiShape(77, 1, 256, 256);    /* BC3_UNORM */
   ExpectDxgiShape(80, 1, 512, 256);    /* BC4_UNORM */
   ExpectDxgiShape(83, 1, 256, 256);    /* BC5_UNORM */
   ExpectDxgiShape(95, 1, 256, 256);    /* BC6H_UF16 */
   ExpectDxgiShape(98, 1, 256, 256);    /* BC7_UNORM */

   /* 非法组合：96 位、1 位、视频（含 68、69）、含模板、一维、三维、128 位
    * 配 4 采样、BC 配 4 采样。 */
   {
      TileShape shape = {};
      const TileShapeVerdict data_96 =
         TileShapeFor(RESOURCE_TEXTURE_2D, TileFormatForDxgi(6), 1, &shape);
      const TileShapeVerdict r1 =
         TileShapeFor(RESOURCE_TEXTURE_2D, TileFormatForDxgi(66), 1, &shape);
      const TileShapeVerdict video_68 =
         TileShapeFor(RESOURCE_TEXTURE_2D, TileFormatForDxgi(68), 1, &shape);
      const TileShapeVerdict video_69 =
         TileShapeFor(RESOURCE_TEXTURE_2D, TileFormatForDxgi(69), 1, &shape);
      const TileShapeVerdict stencil =
         TileShapeFor(RESOURCE_TEXTURE_2D, TileFormatForDxgi(45), 1, &shape);
      const TileShapeVerdict d1 =
         TileShapeFor(RESOURCE_TEXTURE_1D, TileFormatForDxgi(28), 1, &shape);
      const TileShapeVerdict d3 =
         TileShapeFor(RESOURCE_TEXTURE_3D, TileFormatForDxgi(28), 1, &shape);
      const TileShapeVerdict bpp128_4 =
         TileShapeFor(RESOURCE_TEXTURE_2D, TileFormatForDxgi(2), 4, &shape);
      const TileShapeVerdict bc1_4 =
         TileShapeFor(RESOURCE_TEXTURE_2D, TileFormatForDxgi(71), 4, &shape);

      CHECK(data_96 == TILE_SHAPE_REJECT_FORMAT);
      CHECK(r1 == TILE_SHAPE_REJECT_FORMAT);
      CHECK(video_68 == TILE_SHAPE_REJECT_FORMAT);
      CHECK(video_69 == TILE_SHAPE_REJECT_FORMAT);
      CHECK(stencil == TILE_SHAPE_REJECT_STENCIL);
      CHECK(d1 == TILE_SHAPE_REJECT_DIMENSION);
      CHECK(d3 == TILE_SHAPE_REJECT_DIMENSION);
      CHECK(bpp128_4 == TILE_SHAPE_REJECT_128BPP_MSAA);
      CHECK(bc1_4 == TILE_SHAPE_REJECT_BC_MSAA);
   }

   /* 开发板实测的纹理特性寄存器 0xc1ffff9e 覆盖全部 BC 族：映射出来的格式档
    * 在开发板都能用。 */
   {
      const uint32_t bc_dxgi[] = { 71, 74, 77, 80, 83, 95, 98 };
      for (uint32_t i = 0; i < sizeof bc_dxgi / sizeof bc_dxgi[0]; ++i) {
         const FormatDesc desc = TileFormatForDxgi(bc_dxgi[i]);
         CHECK(TileFormatCompressed(desc.format));
         CHECK(TiledFormatPresentOnGpu(BOARD_ARCH, BOARD_TEXFEAT, desc.format));
      }
   }
}

/* ---- 14. Mali 的 U 形交错布局：标准块 64 KiB、打包段逐级求和 ---------- */

static void
TestUinterleavedBytes(void)
{
   /* 标准块形状的 mip 恰好是 64 KiB：位宽 8/16/32/64/128 与 BC1～BC7，
    * 1 与 4 个采样。 */
   {
      const TileFormat formats[] = {
         TILE_FMT_BPP8, TILE_FMT_BPP16, TILE_FMT_BPP32, TILE_FMT_BPP64,
         TILE_FMT_BPP128, TILE_FMT_BC1, TILE_FMT_BC2, TILE_FMT_BC3,
         TILE_FMT_BC4, TILE_FMT_BC5, TILE_FMT_BC6, TILE_FMT_BC7,
      };
      for (uint32_t i = 0; i < sizeof formats / sizeof formats[0]; ++i) {
         TileShape shape = {};
         const FormatDesc desc = Fmt(formats[i]);

         CHECK(TileShapeFor(RESOURCE_TEXTURE_2D, desc, 1, &shape) ==
               TILE_SHAPE_OK);
         CHECK(UinterleavedSliceBytes(formats[i], shape.width, shape.height,
                                      1) == TILE_BYTES);

         /* BC 没有多重采样版本，128 位不支持 4 个采样：只测单采样。 */
         if (TileFormatCompressed(formats[i]) || formats[i] == TILE_FMT_BPP128)
            continue;
         CHECK(TileShapeFor(RESOURCE_TEXTURE_2D, desc, 4, &shape) ==
               TILE_SHAPE_OK);
         /* 8 位格式的 4 采样块是 128×128 像素：微块行是 2048 字节，行距向上
          * 取整到 4096 会翻倍，一个 D3D 块占 128 KiB 而不是 64 KiB。其余位宽
          * 的 4 采样块正好 64 KiB。 */
         CHECK(UinterleavedSliceBytes(formats[i], shape.width, shape.height, 4) ==
               (formats[i] == TILE_FMT_BPP8 ? 2u * TILE_BYTES : TILE_BYTES));
      }
   }

   /* 1024×1024 的 32 位纹理，11 级 mip：前 4 级是标准块，从第 5 级起打包。
    * 打包段 = 16K + 8K + 4K×5 = 45056 字节 → 1 个块。 */
   {
      TileShape shape = {};
      CHECK(TileShapeFor(RESOURCE_TEXTURE_2D, Fmt(TILE_FMT_BPP32), 1,
                        &shape) == TILE_SHAPE_OK);
      const uint32_t first = FirstPackedMip(1024, 1024, 11, shape);
      const uint64_t bytes = PackedMipBytesFor(TILE_FMT_BPP32, 1024, 1024, 11,
                                               first, 1);
      CHECK(first == 4);
      CHECK(bytes == 45056);
      CHECK(PackedTileCount(bytes) == 1);
   }

   /* 表外格式与 0 尺寸回 0。 */
   CHECK(UinterleavedSliceBytes(TILE_FMT_BPP96, 256, 256, 1) == 0);
   CHECK(UinterleavedSliceBytes(TILE_FMT_VIDEO, 256, 256, 1) == 0);
   CHECK(UinterleavedSliceBytes(TILE_FMT_OTHER, 256, 256, 1) == 0);
   CHECK(UinterleavedSliceBytes(TILE_FMT_BPP32, 0, 256, 1) == 0);
   CHECK(UinterleavedSliceBytes(TILE_FMT_BPP32, 256, 0, 1) == 0);
   CHECK(UinterleavedSliceBytes(TILE_FMT_BPP32, 256, 256, 0) == 0);
}

/* ---- 15. 建立路径的布局：块数与预留字节数 ------------------------- */

static void
TestTiledCreationLayout(void)
{
   /* 512×512 的 R8G8B8A8_UNORM、1 级 mip：标准块 128×128，4×4 = 16 块，
    * 没有打包 mip。 */
   {
      TextureTiling tiling = {};
      const FormatDesc desc = TileFormatForDxgi(28);
      CHECK(DescribeTexture2DTiling(desc, 1, 512, 512, 1, 1, 0, &tiling) ==
            TILE_SHAPE_OK);
      CHECK(tiling.standard_mips == 1);
      CHECK(tiling.packed_mips == 0);
      CHECK(tiling.total_tiles == 16);
      CHECK(tiling.packed_tiles == 0);
   }

   /* 1024×1024、11 级 mip：标准块 85 个，打包 1 个，整份 86 个块；
    * GPU 上预留 86 × 64 KiB。 */
   {
      TextureTiling tiling = {};
      const FormatDesc desc = TileFormatForDxgi(28);
      const uint64_t packed =
         PackedMipBytesFor(TILE_FMT_BPP32, 1024, 1024, 11,
                           FirstPackedMip(1024, 1024, 11, TileShape{128, 128, 1}),
                           1);
      CHECK(DescribeTexture2DTiling(desc, 1, 1024, 1024, 11, 1, packed,
                                    &tiling) == TILE_SHAPE_OK);
      CHECK(tiling.standard_tiles == 85);
      CHECK(tiling.packed_tiles == 1);
      CHECK(tiling.total_tiles == 86);
      CHECK(tiling.total_tiles * TILE_BYTES == 86u * 65536u);

      /* 预留段长 = 整条 mip 链的 U 形布局字节数向上取整到 64 KiB：
       * 85 个标准 mip 各 64 KiB，加打包段 45056 字节 → 86 个 64 KiB。 */
      uint64_t chain = 0;
      for (uint32_t level = 0; level < 11; ++level)
         chain += UinterleavedSliceBytes(TILE_FMT_BPP32, MipDimension(1024, level),
                                         MipDimension(1024, level), 1);
      CHECK(chain == 85u * TILE_BYTES + 45056u);
      CHECK(AlignUp(chain, TILE_BYTES) == 86u * TILE_BYTES);
   }

   /* 8 位格式 4 采样：一个 D3D 块（128×128 像素）× 4 个采样在 U 形布局里
    * 占 128 KiB，超过池里一个 64 KiB 块，不在支持组合内；TileShapeFor 仍按
    * 规格回 128×128。 */
   {
      TileShape shape = {};
      CHECK(TileShapeFor(RESOURCE_TEXTURE_2D, Fmt(TILE_FMT_BPP8), 4, &shape) ==
            TILE_SHAPE_OK);
      CHECK(shape.width == 128 && shape.height == 128);
      const uint64_t chain = UinterleavedSliceBytes(TILE_FMT_BPP8, shape.width,
                                                    shape.height, 4);
      CHECK(chain == 2u * TILE_BYTES);
      CHECK(!TileBlockFitsPoolBlock(Fmt(TILE_FMT_BPP8), 4));
      CHECK(TiledMultisampleVerdictFor(Fmt(TILE_FMT_BPP8), 4) ==
            TILED_MULTISAMPLE_REJECT_BLOCK_BYTES);
      /* 同一格式 1 个采样恰好一块。 */
      CHECK(TileBlockFitsPoolBlock(Fmt(TILE_FMT_BPP8), 1));
      CHECK(TiledMultisampleVerdictFor(Fmt(TILE_FMT_BPP8), 1) ==
            TILED_MULTISAMPLE_OK);
      /* 建立路径对同一组合按池块字节上限拒绝（块形状本身合法）。 */
      TextureTiling tiling = {};
      CHECK(DescribeTexture2DTiling(Fmt(TILE_FMT_BPP8), 4, 128, 128, 1, 1, 0,
                                    &tiling) == TILE_SHAPE_REJECT_BLOCK_BYTES);
   }

   /* R8G8_B8G8 / G8R8_G8B8 按视频档拒绝（格式分类在建立路径同样拒绝）。 */
   {
      TextureTiling tiling = {};
      CHECK(DescribeTexture2DTiling(TileFormatForDxgi(68), 1, 256, 256, 1, 1,
                                    0, &tiling) == TILE_SHAPE_REJECT_FORMAT);
      CHECK(DescribeTexture2DTiling(TileFormatForDxgi(69), 1, 256, 256, 1, 1,
                                    0, &tiling) == TILE_SHAPE_REJECT_FORMAT);
   }
}

/* ---- 16. 平铺资源采样数查询的支持判定 --------------------------------- */

static void
TestTiledMultisample(void)
{
   /* 可用组合：二维纹理、1 与 4 个采样，标准块形状且一块不超过 64 KiB。 */
   CHECK(TiledMultisampleVerdictFor(TileFormatForDxgi(28), 1) ==
         TILED_MULTISAMPLE_OK); /* R8G8B8A8_UNORM */
   CHECK(TiledMultisampleVerdictFor(TileFormatForDxgi(28), 4) ==
         TILED_MULTISAMPLE_OK);
   CHECK(TiledMultisampleVerdictFor(TileFormatForDxgi(10), 4) ==
         TILED_MULTISAMPLE_OK); /* R16G16B16A16_FLOAT，64 位 */
   CHECK(TiledMultisampleVerdictFor(TileFormatForDxgi(71), 1) ==
         TILED_MULTISAMPLE_OK); /* BC1_UNORM */

   /* 采样数只有 1 与 4 */
   CHECK(TiledMultisampleVerdictFor(TileFormatForDxgi(28), 0) ==
         TILED_MULTISAMPLE_REJECT_SHAPE);
   CHECK(TiledMultisampleVerdictFor(TileFormatForDxgi(28), 2) ==
         TILED_MULTISAMPLE_REJECT_SHAPE);
   CHECK(TiledMultisampleVerdictFor(TileFormatForDxgi(28), 8) ==
         TILED_MULTISAMPLE_REJECT_SHAPE);

   /* 含模板的整族（19～22、44～47）都不能平铺 */
   CHECK(TiledMultisampleVerdictFor(TileFormatForDxgi(20), 1) ==
         TILED_MULTISAMPLE_REJECT_SHAPE); /* D32_FLOAT_S8X24_UINT */
   CHECK(TiledMultisampleVerdictFor(TileFormatForDxgi(21), 4) ==
         TILED_MULTISAMPLE_REJECT_SHAPE); /* R32_FLOAT_X8X24_TYPELESS */
   CHECK(TiledMultisampleVerdictFor(TileFormatForDxgi(46), 1) ==
         TILED_MULTISAMPLE_REJECT_SHAPE); /* R24_UNORM 加 8 位填充的 TYPELESS */

   /* 128 位配 4 个采样、BC 配 4 个采样、表外位宽 */
   CHECK(TiledMultisampleVerdictFor(TileFormatForDxgi(1), 4) ==
         TILED_MULTISAMPLE_REJECT_SHAPE); /* R32G32B32A32_FLOAT */
   CHECK(TiledMultisampleVerdictFor(TileFormatForDxgi(71), 4) ==
         TILED_MULTISAMPLE_REJECT_SHAPE); /* BC1_UNORM */
   CHECK(TiledMultisampleVerdictFor(TileFormatForDxgi(98), 4) ==
         TILED_MULTISAMPLE_REJECT_SHAPE); /* BC7_UNORM */
   CHECK(TiledMultisampleVerdictFor(TileFormatForDxgi(5), 1) ==
         TILED_MULTISAMPLE_REJECT_SHAPE); /* R32G32B32_FLOAT，96 位 */
   CHECK(TiledMultisampleVerdictFor(TileFormatForDxgi(66), 1) ==
         TILED_MULTISAMPLE_REJECT_SHAPE); /* R1_UNORM */

   /* 8 位格式的 4 个采样：形状合法但一块占 128 KiB，按池块字节上限拒绝 */
   CHECK(TiledMultisampleVerdictFor(TileFormatForDxgi(61), 4) ==
         TILED_MULTISAMPLE_REJECT_BLOCK_BYTES); /* R8_UNORM */
   CHECK(TileBlockFitsPoolBlock(TileFormatForDxgi(61), 1));
}

/* ---- 17. U 形布局的 mip 偏移、数组步长与打包段起点 -------------------- */
static void
TestInterleavedOffsets(void)
{
   /* 512×512 的 32 位、3 级 mip：1 MiB + 256 KiB + 64 KiB = 21 个块。 */
   CHECK(ModelSliceOffset(TILE_FMT_BPP32, 512, 512, 3, 0, 1) == 0);
   CHECK(ModelSliceOffset(TILE_FMT_BPP32, 512, 512, 3, 1, 1) ==
         1048576u);
   CHECK(ModelSliceOffset(TILE_FMT_BPP32, 512, 512, 3, 2, 1) ==
         1310720u);
   CHECK(ModelSliceOffset(TILE_FMT_BPP32, 512, 512, 3, 3, 1) ==
         1376256u);
   CHECK(ModelSliceOffset(TILE_FMT_BPP32, 512, 512, 3, 4, 1) == 0);
   CHECK(ModelChainBytes(TILE_FMT_BPP32, 512, 512, 3, 1) == 1376256u);
   CHECK(ModelArrayStride(TILE_FMT_BPP32, 512, 512, 3, 1) == 1376256u);

   /* 1024×1024 的 32 位、11 级 mip：前 4 级是标准块（64+16+4+1 = 85 个），
    * 全链 5,570,560 + 45,056 = 5,615,616 字节，向上取整到 86 个块。 */
   {
      const uint64_t chain =
         ModelChainBytes(TILE_FMT_BPP32, 1024, 1024, 11, 1);
      CHECK(chain == 5615616u);
      CHECK(AlignUp(chain, TILE_BYTES) == 5636096u);
      CHECK(ModelArrayStride(TILE_FMT_BPP32, 1024, 1024, 11, 1) ==
            5636096u);
      CHECK(ModelSliceOffset(TILE_FMT_BPP32, 1024, 1024, 11, 4, 1) ==
            5570560u);
      CHECK(ModelPackedOffset(Fmt(TILE_FMT_BPP32), 1024, 1024, 11, 1) ==
            5570560u);
      CHECK((ModelPackedOffset(Fmt(TILE_FMT_BPP32), 1024, 1024, 11, 1) &
             (TILE_BYTES - 1)) == 0);
   }

   /* 300×200 的 9 级 mip 整份打包：打包段从 0 开始。全部标准形状时没有打包段，
    * 返回 0。 */
   CHECK(ModelPackedOffset(Fmt(TILE_FMT_BPP32), 300, 200, 9, 1) == 0);
   CHECK(ModelPackedOffset(Fmt(TILE_FMT_BPP32), 512, 512, 3, 1) == 0);

   /* 数组步长按切片走：同一尺寸的 6 个切片，第 5 个切片的标准块起点是 5 个
    * 步长。 */
   CHECK(ModelSliceOffset(TILE_FMT_BPP32, 512, 512, 3, 0, 1) +
         5u * ModelArrayStride(TILE_FMT_BPP32, 512, 512, 3, 1) ==
         6881280u);

   /* 尺寸为 0 的链回 0。 */
   CHECK(ModelChainBytes(TILE_FMT_BPP32, 0, 256, 1, 1) == 0);
   CHECK(ModelArrayStride(TILE_FMT_BPP32, 0, 256, 1, 1) == 0);
}

/* ---- 18. 标准块的地址段：逐行、逐段核 ---------------------------------- */

static void
ExpectSegments(const TileAddressSegments &segments, uint32_t expected_count,
               uint64_t base, uint64_t stride, uint64_t size)
{
   if (segments.count != expected_count) {
      fprintf(stderr, "FAIL segments: count %u, expected %u\n", segments.count,
              expected_count);
      ++g_failures;
      return;
   }
   for (uint32_t i = 0; i < expected_count; ++i) {
      if (segments.segments[i].offset_B != base + (uint64_t)i * stride ||
          segments.segments[i].size_B != size) {
         fprintf(stderr,
                 "FAIL segment %u: offset 0x%llx size 0x%llx, expected "
                 "0x%llx 0x%llx\n",
                 i, (unsigned long long)segments.segments[i].offset_B,
                 (unsigned long long)segments.segments[i].size_B,
                 (unsigned long long)(base + (uint64_t)i * stride),
                 (unsigned long long)size);
         ++g_failures;
      }
   }
}

static void
TestTextureSegments(void)
{
   TileAddressSegments segments = {};

   /* 8 位、1 个采样、256×256：微块 256 字节，一行 16 个微块 4 KiB，16 行。 */
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BPP8), 1, 256, 256, 1,
                                           1, 0, 0, 0, 0, &segments) ==
         TILE_ADDRESS_OK);
   ExpectSegments(segments, 16, 0, 4096, 4096);

   /* 同一形状在 512 宽的 mip 里：行距是 8 KiB，块只占一行的前 4 KiB。 */
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BPP8), 1, 512, 256, 1,
                                           1, 0, 0, 1, 0, &segments) ==
         TILE_ADDRESS_OK);
   ExpectSegments(segments, 16, 4096, 8192, 4096);

   /* 16 位、256×128：微块 512 字节，一行 16 个微块 8 KiB，8 行。 */
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BPP16), 1, 256, 128, 1,
                                           1, 0, 0, 0, 0, &segments) ==
         TILE_ADDRESS_OK);
   ExpectSegments(segments, 8, 0, 8192, 8192);

   /* 32 位、128×128：微块 1 KiB，一行 8 个微块 8 KiB，8 行。 */
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BPP32), 1, 128, 128, 1,
                                           1, 0, 0, 0, 0, &segments) ==
         TILE_ADDRESS_OK);
   ExpectSegments(segments, 8, 0, 8192, 8192);

   /* 32 位在 512×512 的第 (1,1) 块：mip 行距 32 KiB，块从第 8 个微块行、
    * 第 1 个块列（8 KiB）起。 */
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BPP32), 1, 512, 512, 1,
                                           1, 0, 0, 1, 1, &segments) ==
         TILE_ADDRESS_OK);
   ExpectSegments(segments, 8, 8u * 32768u + 8192u, 32768, 8192);

   /* 64 位、128×64：微块 2 KiB，一行 8 个微块 16 KiB，4 行。 */
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BPP64), 1, 128, 64, 1,
                                           1, 0, 0, 0, 0, &segments) ==
         TILE_ADDRESS_OK);
   ExpectSegments(segments, 4, 0, 16384, 16384);

   /* 128 位、64×64：微块 4 KiB，一行 4 个微块 16 KiB，4 行。 */
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BPP128), 1, 64, 64, 1,
                                           1, 0, 0, 0, 0, &segments) ==
         TILE_ADDRESS_OK);
   ExpectSegments(segments, 4, 0, 16384, 16384);

   /* BC1、512×256：微块 128 字节，一行 32 个微块 4 KiB，16 行。 */
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BC1), 1, 512, 256, 1,
                                           1, 0, 0, 0, 0, &segments) ==
         TILE_ADDRESS_OK);
   ExpectSegments(segments, 16, 0, 4096, 4096);

   /* BC2、256×256：微块 256 字节，一行 16 个微块 4 KiB，16 行。 */
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BC2), 1, 256, 256, 1,
                                           1, 0, 0, 0, 0, &segments) ==
         TILE_ADDRESS_OK);
   ExpectSegments(segments, 16, 0, 4096, 4096);

   /* 段数与段长逐档核对：每一档的段数等于微块行数，段长等于块的微块列数
    * 乘微块字节数；段长之和与 UinterleavedSliceBytes 的标准块 64 KiB 一致。 */
   {
      const TileFormat formats[] = {
         TILE_FMT_BPP8, TILE_FMT_BPP16, TILE_FMT_BPP32, TILE_FMT_BPP64,
         TILE_FMT_BPP128, TILE_FMT_BC1, TILE_FMT_BC2, TILE_FMT_BC3,
         TILE_FMT_BC4, TILE_FMT_BC5, TILE_FMT_BC6, TILE_FMT_BC7,
      };
      for (uint32_t i = 0; i < sizeof formats / sizeof formats[0]; ++i) {
         TileShape shape = {};
         CHECK(TileShapeFor(RESOURCE_TEXTURE_2D, Fmt(formats[i]), 1, &shape) ==
               TILE_SHAPE_OK);
         CHECK(UinterleavedSliceBytes(formats[i], shape.width, shape.height,
                                      1) == TILE_BYTES);
         CHECK(ModelSegmentsForTextureTile(Fmt(formats[i]), 1,
                                                shape.width, shape.height, 1,
                                                1, 0, 0, 0, 0,
                                                &segments) == TILE_ADDRESS_OK);
         uint64_t total = 0;
         for (uint32_t s = 0; s < segments.count; ++s)
            total += segments.segments[s].size_B;
         CHECK(total == TILE_BYTES);
         CHECK(segments.segments[0].size_B % 4096 == 0);
      }
   }
}

/* 多块 mip 的段长之和：512×512 的 32 位有 4×4 个块。逐块取段，整级所有
 * 块的段长之和等于该 mip 的 U 形布局字节数（1 MiB），块与块之间不留双计
 * 的段。 */
static void
TestMultiTileSegmentSums(void)
{
   TileAddressSegments segments = {};
   uint64_t total = 0;

   CHECK(UinterleavedSliceBytes(TILE_FMT_BPP32, 512, 512, 1) == 1048576u);
   for (uint32_t tile_y = 0; tile_y < 4; ++tile_y) {
      for (uint32_t tile_x = 0; tile_x < 4; ++tile_x) {
         CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BPP32), 1, 512,
                                                 512, 1, 1, 0, 0, tile_x,
                                                 tile_y, &segments) ==
               TILE_ADDRESS_OK);
         for (uint32_t s = 0; s < segments.count; ++s)
            total += segments.segments[s].size_B;
      }
   }
   CHECK(total == UinterleavedSliceBytes(TILE_FMT_BPP32, 512, 512, 1));
}

/* ---- 19. 4 个采样按采样平面 ------------------------------------------- */

static void
TestMultisampleSegments(void)
{
   TileAddressSegments segments = {};

   /* 32 位、4 个采样：块 64×64，微块 1 KiB，一块占 4 个微块列。mip 的
    * 一个采样平面是 8 行 × 8 KiB = 64 KiB；一个块的一个采样平面是
    * 4 行 × 4 KiB，4 个采样平面共 16 段。 */
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BPP32), 4, 128, 128, 1,
                                           1, 0, 0, 0, 0, &segments) ==
         TILE_ADDRESS_OK);
   CHECK(segments.count == 16);
   for (uint32_t sample = 0; sample < 4; ++sample) {
      for (uint32_t row = 0; row < 4; ++row) {
         const uint32_t i = sample * 4 + row;
         CHECK(segments.segments[i].offset_B ==
               (uint64_t)sample * 65536u + (uint64_t)row * 8192u);
         CHECK(segments.segments[i].size_B == 4096u);
      }
   }

   /* 16 位、4 个采样：块 128×64，微块 512 字节，一行 8 个微块 4 KiB，
    * 一个采样平面 4 行 16 KiB，4 个平面各 4 段。 */
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BPP16), 4, 128, 64, 1,
                                           1, 0, 0, 0, 0, &segments) ==
         TILE_ADDRESS_OK);
   CHECK(segments.count == 16);
   for (uint32_t sample = 0; sample < 4; ++sample) {
      for (uint32_t row = 0; row < 4; ++row) {
         const uint32_t i = sample * 4 + row;
         CHECK(segments.segments[i].offset_B ==
               (uint64_t)sample * 16384u + (uint64_t)row * 4096u);
         CHECK(segments.segments[i].size_B == 4096u);
      }
   }

   /* 64 位、4 个采样：块 64×32，微块 2 KiB，一块占 4 个微块列。mip 的
    * 一个采样平面是 4 行 × 16 KiB = 64 KiB；一个块的一个采样平面是
    * 2 行 × 8 KiB = 16 KiB 的段长和，4 个采样平面共 8 段。 */
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BPP64), 4, 128, 64, 1,
                                           1, 0, 0, 0, 0, &segments) ==
         TILE_ADDRESS_OK);
   CHECK(segments.count == 8);
   for (uint32_t sample = 0; sample < 4; ++sample) {
      for (uint32_t row = 0; row < 2; ++row) {
         const uint32_t i = sample * 2 + row;
         CHECK(segments.segments[i].offset_B ==
               (uint64_t)sample * 65536u + (uint64_t)row * 16384u);
         CHECK(segments.segments[i].size_B == 8192u);
      }
   }

   /* 8 位、4 个采样：建立与采样数查询已按不支持拒绝（一个资源块占
    * 128 KiB），但按布局仍能写出：块 128×128，微块 256 字节，一块占
    * 8 个微块列。mip 的采样平面是 8 行 × 4 KiB = 32 KiB（行距 4 KiB，
    * 每行只用 2 KiB）；一个块的一个采样平面是 8 行 × 2 KiB = 16 KiB 的
    * 段长和、8 行 × 4 KiB = 32 KiB 的地址跨度；4 个采样平面共 32 段。 */
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BPP8), 4, 128, 128, 1,
                                           1, 0, 0, 0, 0, &segments) ==
         TILE_ADDRESS_OK);
   CHECK(segments.count == 32);
   for (uint32_t sample = 0; sample < 4; ++sample) {
      for (uint32_t row = 0; row < 8; ++row) {
         const uint32_t i = sample * 8 + row;
         CHECK(segments.segments[i].offset_B ==
               (uint64_t)sample * 32768u + (uint64_t)row * 4096u);
         CHECK(segments.segments[i].size_B == 2048u);
      }
   }

   /* 与建立路径的判定一致：布局能写出，但支持判定不放过。 */
   CHECK(!TileBlockFitsPoolBlock(Fmt(TILE_FMT_BPP8), 4));
   CHECK(TiledMultisampleVerdictFor(Fmt(TILE_FMT_BPP8), 4) ==
         TILED_MULTISAMPLE_REJECT_BLOCK_BYTES);
   CHECK(UinterleavedSliceBytes(TILE_FMT_BPP8, 128, 128, 4) == 2u * TILE_BYTES);

   /* 128 位与 BC 的 4 个采样在块形状这一层就拒绝，地址段同样不给。 */
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BPP128), 4, 128, 128,
                                           1, 1, 0, 0, 0, 0, &segments) ==
         TILE_ADDRESS_REJECT_SHAPE);
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BC1), 4, 512, 256, 1,
                                           1, 0, 0, 0, 0, &segments) ==
         TILE_ADDRESS_REJECT_SHAPE);
}

/* ---- 20. 非法组合与越界 ----------------------------------------------- */

static void
TestSegmentRejects(void)
{
   TileShape shape = {};
   TileAddressSegments segments = {};

   /* 96 位、视频、表外、含模板。 */
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BPP96), 1, 256, 256, 1,
                                           1, 0, 0, 0, 0, &segments) ==
         TILE_ADDRESS_REJECT_SHAPE);
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_VIDEO), 1, 256, 256, 1,
                                           1, 0, 0, 0, 0, &segments) ==
         TILE_ADDRESS_REJECT_SHAPE);
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_OTHER), 1, 256, 256, 1,
                                           1, 0, 0, 0, 0, &segments) ==
         TILE_ADDRESS_REJECT_SHAPE);
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BPP32, true), 1, 128,
                                           128, 1, 1, 0, 0, 0, 0,
                                           &segments) ==
         TILE_ADDRESS_REJECT_SHAPE);
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BPP32), 8, 128, 128, 1,
                                           1, 0, 0, 0, 0, &segments) ==
         TILE_ADDRESS_REJECT_SHAPE);

   /* 一维、三维纹理没有形状；地址函数只收二维，块形状判定先拒绝。 */
   CHECK(TileShapeFor(RESOURCE_TEXTURE_1D, Fmt(TILE_FMT_BPP32), 1, &shape) ==
         TILE_SHAPE_REJECT_DIMENSION);
   CHECK(TileShapeFor(RESOURCE_TEXTURE_3D, Fmt(TILE_FMT_BPP32), 1, &shape) ==
         TILE_SHAPE_REJECT_DIMENSION);

   /* mip 越界、打包 mip、数组切片越界、块坐标越界。 */
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BPP32), 1, 512, 512, 3,
                                           1, 3, 0, 0, 0, &segments) ==
         TILE_ADDRESS_REJECT_MIP);
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BPP32), 1, 512, 512, 5,
                                           1, 3, 0, 0, 0, &segments) ==
         TILE_ADDRESS_REJECT_PACKED);
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BPP32), 1, 512, 512, 3,
                                           6, 0, 6, 0, 0, &segments) ==
         TILE_ADDRESS_REJECT_ARRAY);
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BPP32), 1, 512, 512, 3,
                                           1, 0, 0, 4, 0, &segments) ==
         TILE_ADDRESS_REJECT_TILE);
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BPP32), 1, 512, 512, 3,
                                           1, 0, 0, 0, 4, &segments) ==
         TILE_ADDRESS_REJECT_TILE);
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BPP32), 1, 0, 512, 1,
                                           1, 0, 0, 0, 0, &segments) ==
         TILE_ADDRESS_REJECT_MIP);
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BPP32), 1, 128, 128, 1,
                                           1, 0, 0, 0, 0, nullptr) ==
         TILE_ADDRESS_REJECT_TILE);
}

/* 块到地址段判定结果的文本：每个 verdict 一句英文，日志与单测共用。 */
static void
TestAddressVerdictText(void)
{
   char buf[256];

   TileAddressVerdictText(buf, sizeof buf, TILE_ADDRESS_OK);
   CHECK(strcmp(buf, "the tile address segments are valid") == 0);
   TileAddressVerdictText(buf, sizeof buf, TILE_ADDRESS_REJECT_SHAPE);
   CHECK(strcmp(buf, "the tile shape has no standard 64 KiB layout "
                "(sample count, format, stencil or combination)") ==
         0);
   TileAddressVerdictText(buf, sizeof buf, TILE_ADDRESS_REJECT_MIP);
   CHECK(strcmp(buf, "the mip index or mip level count is past the "
                "resource limits") == 0);
   TileAddressVerdictText(buf, sizeof buf, TILE_ADDRESS_REJECT_PACKED);
   CHECK(strcmp(buf, "the mip is packed (use the packed tile entry), or "
                "the resource has no packed mip") == 0);
   TileAddressVerdictText(buf, sizeof buf, TILE_ADDRESS_REJECT_ARRAY);
   CHECK(strcmp(buf, "the array slice index is past the array size") == 0);
   TileAddressVerdictText(buf, sizeof buf, TILE_ADDRESS_REJECT_TILE);
   CHECK(strcmp(buf, "the tile coordinate or block index is past the "
                "count, or the output is null") == 0);
   TileAddressVerdictText(buf, sizeof buf, TILE_ADDRESS_REJECT_LAYOUT);
   CHECK(strcmp(buf, "the panfrost layout does not describe this "
                "resource (mip levels, array size or sample count)") == 0);

   /* 每个 verdict 的文本都不为空且互不相同。 */
   const TileAddressVerdict verdicts[] = {
      TILE_ADDRESS_OK, TILE_ADDRESS_REJECT_SHAPE, TILE_ADDRESS_REJECT_MIP,
      TILE_ADDRESS_REJECT_PACKED, TILE_ADDRESS_REJECT_ARRAY,
      TILE_ADDRESS_REJECT_TILE, TILE_ADDRESS_REJECT_LAYOUT,
   };
   for (uint32_t i = 0; i < sizeof verdicts / sizeof verdicts[0]; ++i) {
      char a[256], b[256];

      TileAddressVerdictText(a, sizeof a, verdicts[i]);
      CHECK(a[0] != '\0');
      if (i != 0) {
         TileAddressVerdictText(b, sizeof b, verdicts[i - 1]);
         CHECK(strcmp(a, b) != 0);
      }
   }
}

/* ---- 21. 打包部分与标准 mip 的边界 ------------------------------------ */

static void
TestPackedSegments(void)
{
   TileAddressSegments segments = {};
   const uint64_t packed_offset = 5570560u; /* 85 个标准块 */

   /* 1024×1024、11 级 mip：最后一个标准 mip（第 3 级）是一块 64 KiB，它的
    * 末尾正好是打包段起点；打包块从 64 KiB 对齐的地址开始，连续排。 */
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BPP32), 1, 1024, 1024,
                                           11, 1, 3, 0, 0, 0, &segments) ==
         TILE_ADDRESS_OK);
   CHECK(segments.count == 8);
   CHECK(segments.segments[7].offset_B + segments.segments[7].size_B ==
         packed_offset);

   CHECK(ModelSegmentsForPackedTile(Fmt(TILE_FMT_BPP32), 1, 1024, 1024,
                                         11, 0, &segments) == TILE_ADDRESS_OK);
   CHECK(segments.count == 1);
   CHECK(segments.segments[0].offset_B == packed_offset);
   CHECK(segments.segments[0].size_B == TILE_BYTES);
   CHECK(ModelSegmentsForPackedTile(Fmt(TILE_FMT_BPP32), 1, 1024, 1024,
                                         11, 1, &segments) ==
         TILE_ADDRESS_REJECT_TILE);

   /* 整份资源都打包：打包段从 0 开始，块号连续；块数与 U 形布局的字节数
    * 一致。 */
   {
      const uint64_t bytes =
         PackedMipBytesFor(TILE_FMT_BPP32, 300, 200, 9,
                           FirstPackedMip(300, 200, 9, TileShape{128, 128, 1}),
                           1);
      const uint64_t tiles = PackedTileCount(bytes);
      CHECK(ModelPackedOffset(Fmt(TILE_FMT_BPP32), 300, 200, 9, 1) == 0);
      CHECK(tiles == 7);
      CHECK(ModelSegmentsForPackedTile(Fmt(TILE_FMT_BPP32), 1, 300, 200,
                                             9, 0, &segments) ==
            TILE_ADDRESS_OK);
      CHECK(segments.segments[0].offset_B == 0);
      CHECK(ModelSegmentsForPackedTile(Fmt(TILE_FMT_BPP32), 1, 300, 200,
                                             9, tiles - 1, &segments) ==
            TILE_ADDRESS_OK);
      CHECK(segments.segments[0].offset_B == (tiles - 1) * TILE_BYTES);
      CHECK(segments.segments[0].offset_B + segments.segments[0].size_B ==
            tiles * TILE_BYTES);
   }

   /* mip 级数为 0 或超过尺寸允许的链长时，与纹理入口一样先拒绝。 */
   CHECK(ModelSegmentsForPackedTile(Fmt(TILE_FMT_BPP32), 1, 1024, 1024,
                                          0, 0, &segments) ==
          TILE_ADDRESS_REJECT_MIP);
   CHECK(ModelSegmentsForPackedTile(Fmt(TILE_FMT_BPP32), 1, 1024, 1024,
                                          12, 0, &segments) ==
          TILE_ADDRESS_REJECT_MIP);
   CHECK(ModelPackedOffset(Fmt(TILE_FMT_BPP32), 1024, 1024, 0, 1) == 0);
   CHECK(ModelPackedOffset(Fmt(TILE_FMT_BPP32), 1024, 1024, 12, 1) ==
         0);

   /* 没有打包 mip：打包函数拒绝，标准块正常。 */
   CHECK(ModelSegmentsForPackedTile(Fmt(TILE_FMT_BPP32), 1, 512, 512, 3,
                                         0, &segments) ==
         TILE_ADDRESS_REJECT_PACKED);
   CHECK(ModelSegmentsForPackedTile(Fmt(TILE_FMT_BPP96), 1, 512, 512, 5,
                                         0, &segments) ==
         TILE_ADDRESS_REJECT_SHAPE);
   CHECK(ModelSegmentsForPackedTile(Fmt(TILE_FMT_BPP32), 1, 512, 512, 5,
                                         128, &segments) ==
         TILE_ADDRESS_REJECT_TILE);
}

/* ---- 22. 平铺缓冲：一段线性 64 KiB ------------------------------------ */

static void
TestBufferSegments(void)
{
   TileAddressSegments segments = {};

   CHECK(TileAddressSegmentsForBuffer(1048576, 0, &segments) ==
         TILE_ADDRESS_OK);
   CHECK(segments.count == 1);
   CHECK(segments.segments[0].offset_B == 0);
   CHECK(segments.segments[0].size_B == TILE_BYTES);

   CHECK(TileAddressSegmentsForBuffer(1048576, 3, &segments) ==
         TILE_ADDRESS_OK);
   CHECK(segments.count == 1);
   CHECK(segments.segments[0].offset_B == 196608u);
   CHECK(segments.segments[0].size_B == TILE_BYTES);

   CHECK(TileAddressSegmentsForBuffer(1048576, 15, &segments) ==
         TILE_ADDRESS_OK);
   CHECK(segments.segments[0].offset_B == 983040u);

   /* 最后一块不满 64 KiB 也按完整的池块给出；块号越界、大小 0 拒绝。 */
   CHECK(TileAddressSegmentsForBuffer(65537, 1, &segments) == TILE_ADDRESS_OK);
   CHECK(segments.segments[0].offset_B == 65536u);
   CHECK(TileAddressSegmentsForBuffer(1048576, 16, &segments) ==
         TILE_ADDRESS_REJECT_TILE);
   CHECK(TileAddressSegmentsForBuffer(0, 0, &segments) ==
         TILE_ADDRESS_REJECT_TILE);
   CHECK(TileAddressSegmentsForBuffer(65536, 1, &segments) ==
         TILE_ADDRESS_REJECT_TILE);
   CHECK(TileAddressSegmentsForBuffer(65536, 0, nullptr) ==
         TILE_ADDRESS_REJECT_TILE);
}

/* ---- 23. 数组切片、mip 与块坐标的组合 --------------------------------- */

static void
TestSliceMipTileCombinations(void)
{
   TileAddressSegments segments = {};

   /* 512×512 的 32 位、3 级 mip、2 个数组切片的块 (0,0)。mip 1 的起点比
    * mip 0 多一个 mip 0 的字节数；切片 1 的起点比切片 0 多一个数组步长。 */
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BPP32), 1, 512, 512,
                                           3, 2, 0, 0, 0, 0, &segments) ==
         TILE_ADDRESS_OK);
   ExpectSegments(segments, 8, 0, 32768, 8192);

   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BPP32), 1, 512, 512,
                                           3, 2, 1, 0, 0, 0, &segments) ==
         TILE_ADDRESS_OK);
   ExpectSegments(segments, 8, 1048576u, 16384, 8192);

   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BPP32), 1, 512, 512,
                                           3, 2, 0, 1, 0, 0, &segments) ==
         TILE_ADDRESS_OK);
   ExpectSegments(segments, 8, 1376256u, 32768, 8192);

   /* 切片 1、mip 1 的块 (1,1)：起点 = 数组步长 + mip 1 起点 + 第 8 个
    * 微块行 × 16 KiB 行距 + 第 1 个块列 × 4 个微块 × 1 KiB。 */
   CHECK(ModelSegmentsForTextureTile(Fmt(TILE_FMT_BPP32), 1, 512, 512,
                                           3, 2, 1, 1, 1, 1, &segments) ==
         TILE_ADDRESS_OK);
   ExpectSegments(segments, 8, 2564096u, 16384, 8192);
}

/* ---- 24. 开发板实测的格式 --------------------------------------------- */

static void
TestBoardSegments(void)
{
   TileAddressSegments segments = {};

   /* 开发板实测：GPU 号 0xa8670005（Mali-G610、架构 10），纹理特性寄存器
    * 0xc1ffff9e。BC1 与 BC2 在这块开发板有，按各自的块形状给地址段。 */
   CHECK(BOARD_GPU_ID == 0xa8670005u);
   CHECK(BOARD_ARCH == 10);
   CHECK(BOARD_TEXFEAT == 0xc1ffff9eu);
   CHECK(TiledFormatPresentOnGpu(BOARD_ARCH, BOARD_TEXFEAT, TILE_FMT_BC1));
   CHECK(TiledFormatPresentOnGpu(BOARD_ARCH, BOARD_TEXFEAT, TILE_FMT_BC2));

   CHECK(ModelSegmentsForTextureTile(TileFormatForDxgi(71), 1, 512, 256,
                                           1, 1, 0, 0, 0, 0, &segments) ==
         TILE_ADDRESS_OK);
   ExpectSegments(segments, 16, 0, 4096, 4096);
   CHECK(ModelSegmentsForTextureTile(TileFormatForDxgi(74), 1, 256, 256,
                                           1, 1, 0, 0, 0, 0, &segments) ==
         TILE_ADDRESS_OK);
   ExpectSegments(segments, 16, 0, 4096, 4096);

   /* 开发板常用的 R8G8B8A8_UNORM 512×512：8 段 8 KiB，段起点按 32 KiB 的行距。 */
   CHECK(ModelSegmentsForTextureTile(TileFormatForDxgi(28), 1, 512, 512,
                                           1, 1, 0, 0, 0, 0, &segments) ==
         TILE_ADDRESS_OK);
   ExpectSegments(segments, 8, 0, 32768, 8192);
}

/* ---- 25. 打包尾部逐级的起点：探针 tile_mips 的纹理与 128×128 -------------- */

/* 一条 mip 链逐级核起点与字节数，再核打包部分的每一级都落在打包段的块内。
 * offsets 与 bytes 是逐级的期望值，取值与 panfrost 的 pan_image_layout_init
 * 在同一组参数（U 形交错、row_align_B = 4096、array_align_B = 64 KiB、架构
 * 10）下排出的 slices[].offset_B、slices[].size_B 逐项相同。 */
static void
ExpectPackedTail(uint32_t width, uint32_t height, uint32_t mip_levels,
                 const uint64_t *offsets, const uint64_t *bytes,
                 uint32_t want_first_packed, uint64_t want_packed_offset,
                 uint64_t want_packed_tiles)
{
   const FormatDesc desc = TileFormatForDxgi(28); /* R8G8B8A8_UNORM */
   TileShape shape = {};
   TileAddressSegments segments = {};

   CHECK(TileShapeFor(RESOURCE_TEXTURE_2D, desc, 1, &shape) == TILE_SHAPE_OK);
   const uint32_t first_packed = FirstPackedMip(width, height, mip_levels, shape);
   const uint64_t packed_offset =
      ModelPackedOffset(desc, width, height, mip_levels, 1);
   const uint64_t packed_bytes = PackedMipBytesFor(
      desc.format, width, height, mip_levels, first_packed, 1);
   const uint64_t packed_tiles = PackedTileCount(packed_bytes);

   CHECK(first_packed == want_first_packed);
   CHECK(packed_offset == want_packed_offset);
   CHECK(packed_offset % TILE_BYTES == 0);
   CHECK(packed_tiles == want_packed_tiles);

   for (uint32_t m = 0; m < mip_levels; ++m) {
      const uint64_t off = ModelSliceOffset(desc.format, width, height,
                                                   mip_levels, m, 1);
      const uint64_t size = UinterleavedSliceBytes(
         desc.format, MipDimension(width, m), MipDimension(height, m), 1);
      CHECK(off == offsets[m]);
      CHECK(size == bytes[m]);
      if (off != offsets[m] || size != bytes[m])
         fprintf(stderr, "  %ux%u mip %u: offset %llu size %llu, want %llu %llu\n",
                 width, height, m, (unsigned long long)off,
                 (unsigned long long)size, (unsigned long long)offsets[m],
                 (unsigned long long)bytes[m]);
      if (m < first_packed)
         continue;

      /* 打包部分的一级：整段在打包段之内，所在的打包块就是起点所在的那一块
       * （一级 mip 不跨两个 64 KiB 块，读与写落在同一个池块里）。 */
      CHECK(off >= packed_offset);
      CHECK(off + size <= packed_offset + packed_tiles * TILE_BYTES);
      const uint64_t block = (off - packed_offset) / TILE_BYTES;
      CHECK((off + size - 1 - packed_offset) / TILE_BYTES == block);
      CHECK(ModelSegmentsForPackedTile(desc, 1, width, height, mip_levels,
                                             block, &segments) ==
            TILE_ADDRESS_OK);
      CHECK(segments.count == 1);
      CHECK(segments.segments[0].offset_B <= off);
      CHECK(off + size <=
            segments.segments[0].offset_B + segments.segments[0].size_B);
   }

   /* 打包段之后没有别的块。 */
   CHECK(ModelSegmentsForPackedTile(desc, 1, width, height, mip_levels,
                                          packed_tiles, &segments) ==
         TILE_ADDRESS_REJECT_TILE);
}

static void
TestPackedTailOffsets(void)
{
   /* 开发板实测（fl11probe -tile 的 tile_mips，ARM64、x64、x86 三次相同）：
    * 512×512 的 R8G8B8A8_UNORM、10 级 mip，GetResourceTiling 回
    * tiles=22 packed_mips=7 packed_tiles=1 packed_start=21 standard_mips=3，
    * 建立时预留的段长 0x160000（日志原文 "first reservation [0x0, +0x160000)"）。
    * 第 0～2 级是标准块（16 + 4 + 1），第 3～9 级打包成 1 块，起点 21 × 64 KiB。
    * 第 3 级起每级的行距都是 4096（一行微块不满 4 KiB 时向上取整），因此第 5～9
    * 级各占 4 KiB；第 6 级（8×8）在打包块内的起点是 28 KiB，整级落在第一个
    * 64 KiB 块里。 */
   {
      static const uint64_t offsets[10] = {
         0, 1048576, 1310720, 1376256, 1392640,
         1400832, 1404928, 1409024, 1413120, 1417216,
      };
      static const uint64_t bytes[10] = {
         1048576, 262144, 65536, 16384, 8192, 4096, 4096, 4096, 4096, 4096,
      };
      ExpectPackedTail(512, 512, 10, offsets, bytes, 3, 21u * TILE_BYTES, 1);

      /* 打包块内的相对起点：第 3～9 级依次 0、16、24、28、32、36、40 KiB，
       * 尾部共 44 KiB。 */
      static const uint64_t in_block[7] = {
         0, 16384, 24576, 28672, 32768, 36864, 40960,
      };
      for (uint32_t m = 3; m < 10; ++m)
         CHECK(offsets[m] - 21u * TILE_BYTES == in_block[m - 3]);
      CHECK(offsets[9] + bytes[9] - 21u * TILE_BYTES == 45056u);

      /* 与开发板上 GetResourceTiling、pfnGetMipPacking 的回答与预留段长一致。 */
      TextureTiling tiling = {};
      CHECK(DescribeTexture2DTiling(TileFormatForDxgi(28), 1, 512, 512, 10, 1,
                                    45056u, &tiling) == TILE_SHAPE_OK);
      CHECK(tiling.total_tiles == 22);
      CHECK(tiling.packed_mips == 7);
      CHECK(tiling.packed_tiles == 1);
      CHECK(tiling.packed_start_tile == 21);
      CHECK(tiling.standard_mips == 3);
      CHECK(AlignUp(ModelChainBytes(TILE_FMT_BPP32, 512, 512, 10, 1),
                    TILE_BYTES) == 0x160000u);

      /* 第 3～9 级的子资源都回打包标记，块数全 0。 */
      for (uint32_t m = 3; m < 10; ++m) {
         SubresourceTiling sub = {};
         CHECK(SubresourceTilingFor(tiling, m, &sub));
         CHECK(sub.start_tile_index == PACKED_TILE);
         CHECK(sub.width_in_tiles == 0 && sub.height_in_tiles == 0 &&
               sub.depth_in_tiles == 0);
      }
   }

   /* 128×128 的 R8G8B8A8_UNORM、8 级 mip：第 0 级是一个标准块，第 1～7 级
    * （64×64 到 1×1）打包成 1 块，起点 64 KiB。 */
   {
      static const uint64_t offsets[8] = {
         0, 65536, 81920, 90112, 94208, 98304, 102400, 106496,
      };
      static const uint64_t bytes[8] = {
         65536, 16384, 8192, 4096, 4096, 4096, 4096, 4096,
      };
      ExpectPackedTail(128, 128, 8, offsets, bytes, 1, TILE_BYTES, 1);
   }
}

/* ---- 26. resource_get_param 的取值换算成实际布局 -------------------------- */

static void
TestPanfrostLayoutParams(void)
{
   TiledMipLayout level = {};

   /* R8G8B8A8_UNORM 512×512 第 0 级：STRIDE 是每像素行 2048 字节，乘微块高
    * 16 得微块行距 32 KiB；panfrost 给的采样平面步长 1 MiB 原样取。模型按
    * 32 个微块行算出同一步长。 */
   CHECK(TiledMipLayoutFromParams(TILE_FMT_BPP32, 0, 2048, 1048576, &level));
   CHECK(level.offset_B == 0);
   CHECK(level.row_stride_B == 32768);
   CHECK(level.sample_stride_B == 1048576);
   CHECK(ModelSampleStride(TILE_FMT_BPP32, 512, 512) == 1048576);

   /* BC1 512×256：STRIDE 是每 4×4 块行 1024 字节，微块高 4 个块，行距 4 KiB；
    * 微块覆盖 16 像素高，16 行，64 KiB。 */
   CHECK(TiledMipLayoutFromParams(TileFormatForDxgi(71).format, 4096, 1024,
                                  65536, &level));
   CHECK(level.offset_B == 4096);
   CHECK(level.row_stride_B == 4096);
   CHECK(level.sample_stride_B == 65536);
   CHECK(ModelSampleStride(TileFormatForDxgi(71).format, 512, 256) == 65536);

   /* 打包尾部的 8×8 一级：一行微块不满 4 KiB 也按 4 KiB，1 行。 */
   CHECK(TiledMipLayoutFromParams(TILE_FMT_BPP32, 1404928, 256, 4096, &level));
   CHECK(level.row_stride_B == 4096);
   CHECK(level.sample_stride_B == 4096);
   CHECK(ModelSampleStride(TILE_FMT_BPP32, 8, 8) == 4096);

   /* 采样平面步长原样取，不按行距重推：panfrost 给出更大的步长时照用，是否
    * 放得下各行由 CheckTiledImageLayout 核。 */
   CHECK(TiledMipLayoutFromParams(TILE_FMT_BPP32, 0, 2048, 2097152, &level));
   CHECK(level.sample_stride_B == 2097152);

   /* 取值不成立：STRIDE 为 0、采样平面步长为 0、表外格式、输出为空。 */
   CHECK(!TiledMipLayoutFromParams(TILE_FMT_BPP32, 0, 0, 1048576, &level));
   CHECK(!TiledMipLayoutFromParams(TILE_FMT_BPP32, 0, 2048, 0, &level));
   CHECK(!TiledMipLayoutFromParams(TILE_FMT_BPP96, 0, 2048, 1048576, &level));
   CHECK(!TiledMipLayoutFromParams(TILE_FMT_VIDEO, 0, 2048, 1048576, &level));
   CHECK(!TiledMipLayoutFromParams(TILE_FMT_BPP32, 0, 2048, 1048576, nullptr));

   /* 开发板实测（fl11probe -tile 的 tile_mips）：512×512、10 级，预留段长
    * 0x160000，打包段起点 21 × 64 KiB。模型给出的层距与起点与之相同。 */
   const TiledImageLayout image =
      ModelImageLayout(TILE_FMT_BPP32, 1, 512, 512, 10, 1);
   CHECK(image.layer_stride_B == 0x160000u);
   CHECK(image.mips[3].offset_B == 21u * TILE_BYTES);
   CHECK(image.mips[9].row_stride_B == 4096);

   /* 打包块数在建立之后从实际布局算：第 3 级（第一个打包 mip）起到第 9 级末尾，
    * 取整后 1 块，与预留段长 22 块减去起点 21 块一致；与模型的逐级求和相同。 */
   const uint64_t packed_actual = PackedBytesFromImageLayout(image, 3);
   CHECK(packed_actual ==
         PackedMipBytesFor(TILE_FMT_BPP32, 512, 512, 10, 3, 1));
   CHECK(PackedTileCount(packed_actual) == 1);
   CHECK(PackedBytesFromImageLayout(image, 10) == 0);
   CHECK(PackedBytesFromImageLayout(TiledImageLayout{}, 0) == 0);

   /* 建立之前的判定不需要布局：块形状、地址段整页、mip 级数、数组大小与打包
    * mip 配数组。 */
   TileShape pre_shape = {};
   CHECK(CheckTexture2DTilingShape(Fmt(TILE_FMT_BPP32), 1, 512, 512, 10, 1,
                                   &pre_shape) == TILE_SHAPE_OK);
   CHECK(pre_shape.width == 128 && pre_shape.height == 128);
   CHECK(CheckTexture2DTilingShape(Fmt(TILE_FMT_BPP8), 4, 512, 512, 1, 1,
                                   nullptr) == TILE_SHAPE_REJECT_BLOCK_BYTES);
   CHECK(CheckTexture2DTilingShape(Fmt(TILE_FMT_BPP32), 1, 512, 512, 10, 2,
                                   nullptr) == TILE_SHAPE_REJECT_ARRAY_PACKED);
   CHECK(CheckTexture2DTilingShape(Fmt(TILE_FMT_BPP32), 1, 512, 512, 2, 2,
                                   nullptr) == TILE_SHAPE_OK);
   CHECK(CheckTexture2DTilingShape(Fmt(TILE_FMT_BPP32), 1, 512, 512, 0, 1,
                                   nullptr) == TILE_SHAPE_REJECT_MIP_LEVELS);
   CHECK(CheckTexture2DTilingShape(Fmt(TILE_FMT_BPP32), 1, 512, 512, 1, 0,
                                   nullptr) == TILE_SHAPE_REJECT_ARRAY_SIZE);

   /* 块能否按页映到池块（段长是 4 KiB 的整数倍）与模型的"标准块的 U 形布局
    * 恰好 64 KiB"逐格式、逐采样数相同。 */
   static const TileFormat fit_formats[] = {
      TILE_FMT_BPP8, TILE_FMT_BPP16, TILE_FMT_BPP32, TILE_FMT_BPP64,
      TILE_FMT_BPP128,
   };
   static const uint32_t fit_samples[] = {1, 4};
   for (uint32_t f = 0; f < sizeof(fit_formats) / sizeof(fit_formats[0]); ++f) {
      for (uint32_t k = 0; k < 2; ++k) {
         TileShape fit_shape = {};
         const bool shape_ok =
            TileShapeFor(RESOURCE_TEXTURE_2D, Fmt(fit_formats[f]),
                         fit_samples[k], &fit_shape) == TILE_SHAPE_OK;
         const bool model_fits =
            shape_ok && UinterleavedSliceBytes(fit_formats[f], fit_shape.width,
                                               fit_shape.height,
                                               fit_samples[k]) == TILE_BYTES;
         CHECK(TileBlockFitsPoolBlock(Fmt(fit_formats[f]), fit_samples[k]) ==
               model_fits);
      }
   }
   CHECK(TileBlockFitsPoolBlock(TileFormatForDxgi(71), 1));  /* BC1 */
   CHECK(TileBlockFitsPoolBlock(TileFormatForDxgi(77), 1));  /* BC3 */

   /* 布局的级数、层数或采样数与参数不同时，分段函数不读布局。 */
   TileAddressSegments segments = {};
   TiledImageLayout wrong = image;
   wrong.mip_levels = 9;
   CHECK(TileAddressSegmentsForTextureTile(Fmt(TILE_FMT_BPP32), 1, 512, 512,
                                           10, 1, wrong, 0, 0, 0, 0,
                                           &segments) ==
         TILE_ADDRESS_REJECT_LAYOUT);
   CHECK(TileAddressSegmentsForPackedTile(Fmt(TILE_FMT_BPP32), 1, 512, 512, 10,
                                          1, wrong, 0, &segments) ==
         TILE_ADDRESS_REJECT_LAYOUT);
   wrong = image;
   wrong.sample_count = 4;
   CHECK(TileAddressSegmentsForTextureTile(Fmt(TILE_FMT_BPP32), 1, 512, 512,
                                           10, 1, wrong, 0, 0, 0, 0,
                                           &segments) ==
         TILE_ADDRESS_REJECT_LAYOUT);
   wrong = image;
   wrong.array_size = 2;
   CHECK(TileAddressSegmentsForTextureTile(Fmt(TILE_FMT_BPP32), 1, 512, 512,
                                           10, 1, wrong, 0, 0, 0, 0,
                                           &segments) ==
         TILE_ADDRESS_REJECT_LAYOUT);

   /* 打包块号按块号空间的打包块数核：1 块时块号 1 越界。 */
   CHECK(TileAddressSegmentsForPackedTile(Fmt(TILE_FMT_BPP32), 1, 512, 512, 10,
                                          1, image, 1, &segments) ==
         TILE_ADDRESS_REJECT_TILE);
   CHECK(TileAddressSegmentsForPackedTile(Fmt(TILE_FMT_BPP32), 1, 512, 512, 10,
                                          0, image, 0, &segments) ==
         TILE_ADDRESS_REJECT_PACKED);
}

/* ---- 27. 建立时核对 panfrost 的实际布局 --------------------------------- */

static TextureTiling
TilingFor(const FormatDesc &desc, uint32_t samples, uint32_t width,
          uint32_t height, uint32_t mip_levels, uint32_t array_size)
{
   TextureTiling tiling = {};
   TileShape shape = {};

   CHECK(TileShapeFor(RESOURCE_TEXTURE_2D, desc, samples, &shape) ==
         TILE_SHAPE_OK);
   const uint64_t packed = PackedMipBytesFor(
      desc.format, width, height, mip_levels,
      FirstPackedMip(width, height, mip_levels, shape), samples);
   CHECK(DescribeTexture2DTiling(desc, samples, width, height, mip_levels,
                                 array_size, packed, &tiling) == TILE_SHAPE_OK);
   return tiling;
}

static void
ExpectLayoutReject(const TextureTiling &tiling, const FormatDesc &desc,
                   uint32_t width, uint32_t height,
                   const TiledImageLayout &image, uint64_t reservation,
                   TiledLayoutVerdict want, uint32_t want_mip)
{
   TiledLayoutFailure failure = {};
   const TiledLayoutVerdict got = CheckTiledImageLayout(
      tiling, desc, width, height, image, reservation, &failure);

   CHECK(got == want);
   CHECK(failure.verdict == want);
   CHECK(failure.mip == want_mip);
   if (got != want)
      fprintf(stderr, "  layout check: got %u, want %u (mip %u)\n",
              (unsigned)got, (unsigned)want, failure.mip);
}

static void
TestPanfrostLayoutCheck(void)
{
   const FormatDesc rgba = TileFormatForDxgi(28); /* R8G8B8A8_UNORM */
   TiledLayoutFailure failure = {};

   /* 一致的组合：开发板 tile_mips 纹理（预留 0x160000）、1024×1024 的 11 级
    * （86 块）、512×512 的 3 级 6 层、4 个采样的 128×128。 */
   const TextureTiling probe = TilingFor(rgba, 1, 512, 512, 10, 1);
   const TiledImageLayout probe_image =
      ModelImageLayout(TILE_FMT_BPP32, 1, 512, 512, 10, 1);
   CHECK(CheckTiledImageLayout(probe, rgba, 512, 512, probe_image, 0x160000u,
                               &failure) == TILED_LAYOUT_OK);

   const TextureTiling big = TilingFor(rgba, 1, 1024, 1024, 11, 1);
   CHECK(CheckTiledImageLayout(
            big, rgba, 1024, 1024,
            ModelImageLayout(TILE_FMT_BPP32, 1, 1024, 1024, 11, 1),
            86u * TILE_BYTES, &failure) == TILED_LAYOUT_OK);

   const TextureTiling layers = TilingFor(rgba, 1, 512, 512, 3, 6);
   const TiledImageLayout layers_image =
      ModelImageLayout(TILE_FMT_BPP32, 1, 512, 512, 3, 6);
   CHECK(layers_image.layer_stride_B == 1376256u);
   CHECK(CheckTiledImageLayout(layers, rgba, 512, 512, layers_image,
                               6u * 1376256u, &failure) == TILED_LAYOUT_OK);

   const TextureTiling msaa = TilingFor(rgba, 4, 128, 128, 1, 1);
   const TiledImageLayout msaa_image =
      ModelImageLayout(TILE_FMT_BPP32, 4, 128, 128, 1, 1);
   CHECK(msaa_image.mips[0].sample_stride_B == 65536);
   CHECK(CheckTiledImageLayout(msaa, rgba, 128, 128, msaa_image, 4u * TILE_BYTES,
                               &failure) == TILED_LAYOUT_OK);

   /* 级数不同。 */
   TiledImageLayout bad = probe_image;
   bad.mip_levels = 9;
   ExpectLayoutReject(probe, rgba, 512, 512, bad, 0x160000u,
                      TILED_LAYOUT_REJECT_SHAPE, 0);
   bad = layers_image;
   bad.array_size = 1;
   ExpectLayoutReject(layers, rgba, 512, 512, bad, 6u * 1376256u,
                      TILED_LAYOUT_REJECT_SHAPE, 0);

   /* 标准 mip 的起点不在 64 KiB 边界上；文本写出级号与取值。 */
   bad = layers_image;
   bad.mips[1].offset_B += 4096;
   ExpectLayoutReject(layers, rgba, 512, 512, bad, 6u * 1376256u,
                      TILED_LAYOUT_REJECT_OFFSET, 1);
   {
      char text[256];
      CheckTiledImageLayout(layers, rgba, 512, 512, bad, 6u * 1376256u,
                            &failure);
      TiledLayoutFailureText(text, sizeof text, failure);
      CHECK(strstr(text, "mip 1") != nullptr);
      CHECK(strstr(text, "value=1052672") != nullptr);
   }

   /* 行距放不下一行的块；行距不是 4 KiB 的整数倍。 */
   bad = layers_image;
   bad.mips[0].row_stride_B = 16384;
   ExpectLayoutReject(layers, rgba, 512, 512, bad, 6u * 1376256u,
                      TILED_LAYOUT_REJECT_ROW_STRIDE, 0);
   bad = layers_image;
   bad.mips[0].row_stride_B = 32768 + 64;
   bad.mips[0].sample_stride_B = (32768 + 64) * 32;
   ExpectLayoutReject(layers, rgba, 512, 512, bad, 6u * 1376256u,
                      TILED_LAYOUT_REJECT_ROW_STRIDE, 0);

   /* 采样平面步长放不下全部微块行。 */
   bad = msaa_image;
   bad.mips[0].sample_stride_B = 32768;
   ExpectLayoutReject(msaa, rgba, 128, 128, bad, 4u * TILE_BYTES,
                      TILED_LAYOUT_REJECT_SAMPLE_STRIDE, 0);

   /* 一级的末尾越过下一级的起点。 */
   bad = layers_image;
   bad.mips[0].sample_stride_B += TILE_BYTES;
   ExpectLayoutReject(layers, rgba, 512, 512, bad, 6u * 1376256u,
                      TILED_LAYOUT_REJECT_OVERLAP, 0);

   /* 打包段起点不在 64 KiB 边界上（128×128 的 8 级，第 1～7 级整体后移 64）。 */
   {
      const TextureTiling small = TilingFor(rgba, 1, 128, 128, 8, 1);
      bad = ModelImageLayout(TILE_FMT_BPP32, 1, 128, 128, 8, 1);
      CHECK(CheckTiledImageLayout(small, rgba, 128, 128, bad,
                                  2u * TILE_BYTES, &failure) ==
            TILED_LAYOUT_OK);
      for (uint32_t m = 1; m < 8; ++m)
         bad.mips[m].offset_B += 64;
      ExpectLayoutReject(small, rgba, 128, 128, bad, 2u * TILE_BYTES,
                         TILED_LAYOUT_REJECT_PACKED_START, 1);
   }

   /* 打包部分超出打包块数：最后一级后移 64 KiB。 */
   bad = probe_image;
   bad.mips[9].offset_B += TILE_BYTES;
   ExpectLayoutReject(probe, rgba, 512, 512, bad, 0x170000u,
                      TILED_LAYOUT_REJECT_PACKED_END, 9);

   /* 多层：层距不是 64 KiB 的整数倍；层距小于一层的字节数。 */
   bad = layers_image;
   bad.layer_stride_B += 4096;
   ExpectLayoutReject(layers, rgba, 512, 512, bad, 7u * 1376256u,
                      TILED_LAYOUT_REJECT_LAYER_STRIDE, 0);
   bad = layers_image;
   bad.layer_stride_B -= TILE_BYTES;
   ExpectLayoutReject(layers, rgba, 512, 512, bad, 6u * 1376256u,
                      TILED_LAYOUT_REJECT_LAYER_STRIDE, 2);
   bad = layers_image;
   bad.layer_stride_B = 0;
   ExpectLayoutReject(layers, rgba, 512, 512, bad, 6u * 1376256u,
                      TILED_LAYOUT_REJECT_LAYER_STRIDE, 2);

   /* 预留段比布局短：开发板的 0x160000 少 64 KiB。 */
   ExpectLayoutReject(probe, rgba, 512, 512, probe_image, 0x150000u,
                      TILED_LAYOUT_REJECT_RESERVATION, 9);

   /* 一致时的文本。 */
   {
      char text[256];
      TiledLayoutFailure ok = {};
      TiledLayoutFailureText(text, sizeof text, ok);
      CHECK(strcmp(text, "the panfrost layout matches the tile layout") == 0);
   }
}

int
main(void)
{
   TestShapeTable1Sample();
   TestShapeTable4Samples();
   TestShapeRejects();
   TestBufferShape();
   TestMipChain();
   TestTileCounts();
   TestCoordinates();
   TestPacking();
   TestTiling();
   TestSubresourceTiling();
   TestLinearLayout();
   TestHardwareFormats();
   TestDxgiClassification();
   TestUinterleavedBytes();
   TestTiledCreationLayout();
   TestTiledMultisample();
   TestInterleavedOffsets();
   TestTextureSegments();
   TestMultiTileSegmentSums();
   TestMultisampleSegments();
   TestSegmentRejects();
   TestAddressVerdictText();
   TestPackedSegments();
   TestBufferSegments();
   TestSliceMipTileCombinations();
   TestBoardSegments();
   TestPackedTailOffsets();
   TestPanfrostLayoutParams();
   TestPanfrostLayoutCheck();

   if (g_failures) {
      fprintf(stderr, "TileLayout_test: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("TileLayout_test: all passed\n");
   return 0;
}
