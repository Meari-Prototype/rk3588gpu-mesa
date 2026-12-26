/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * TileMapping.h --
 *    平铺资源 Tier 1 的映射表与 `UpdateTileMappings` 的解析。
 *
 *    一、只做解析与用户态映射表
 *    本文件把 DDI 的 `pfnUpdateTileMappings` 参数（区域数组、范围数组、平铺池
 *    块号）解析成"资源里的哪一块设为哪一条映射"，并把结果写进一份按资源块号
 *    索引的用户态映射表。每条映射是 NULL，或平铺池里某次分配的某一块。
 *    块到 GPU 地址段的换算、页表更新与次序不在本文件：它们由后续的纯函数与
 *    传输层负责，见主仓库的 `rk3588gpu-win/docs/d3d11/optional/tile-gpuva/`。
 *
 *    二、依据
 *    区域与范围的语义取自 D3D11.3 功能规格 5.9.3.1 与 DDI 的
 *    `D3DWDDM1_3DDI_UPDATETILEMAPPINGS`：
 *      - 区域用起点坐标（x、y、z、子资源号）与区域大小描述；大小数组为 NULL
 *        时每个区域一块 [DDI 5.9.5.4]（API 层的“单区域、起点与大小都为空”
 *        由运行时先把整资源大小填好再传 DDI）；
 *      - `bUseBox` 为真时 Width × Height × Depth 必须等于 NumTiles，区域不跨
 *        mip，Depth 可以跨数组切片；为假时按 x、y、z、子资源次序线性铺开，
 *        可以跨 mip 与数组；
 *      - 范围标志只有 0（平铺池里连续块）、NULL、SKIP、REUSE_SINGLE_TILE；
 *        `pRangeFlags` 为 NULL 时全按 0；`pRangeTileCounts` 为 NULL 时每个
 *        范围一块 [DDI 5.9.5.4]（单范围的“取区域总块数”是 API 层默认）；
 *      - 所有范围覆盖的块数与所有区域覆盖的块数必须相等；
 *      - 指定新的平铺池时先清空该资源的全部映射，再应用本次的映射；同一个
 *        平铺池则只覆盖本次涉及的块；
 *      - 打包 mip 的块在资源里是一段连续块号，任何打包 mip 的子资源号都指向
 *        同一段；打包部分必须整体映射或整体不映射 [规格 5.9.7.1.1]。
 *
 *    三、不依赖 WDK、D3D 与 gallium
 *    本文件只包含 `TileLayout.h` 与标准头，单测（TileMapping_test.cpp）直接
 *    #include 本头。DDI 结构由接线层逐字段拷进本文件的中性结构，字段名与
 *    取值保持原样。
 * 文档：D11-OPT-TMAP
 */

#ifndef D3D10UMD_TILE_MAPPING_H
#define D3D10UMD_TILE_MAPPING_H

#include "TileLayout.h"

#include <stdint.h>
#include <stdio.h>

namespace d3d10umd_tmap {

using d3d10umd_tile::MipDimension;
using d3d10umd_tile::TextureTiling;
using d3d10umd_tile::TileCountForMip;
using d3d10umd_tile::TilesForDimension;

/* 范围标志。值取自 `D3DWDDM1_3DDI_TILE_RANGE_FLAG`。0 表示平铺池里连续块。 */
static const uint32_t RANGE_FLAG_NULL = 0x00000001u;
static const uint32_t RANGE_FLAG_SKIP = 0x00000002u;
static const uint32_t RANGE_FLAG_REUSE_SINGLE_TILE = 0x00000004u;
static const uint32_t RANGE_FLAG_MASK = 0x00000007u;

/* UpdateTileMappings 的 Flags。只有 NO_OVERWRITE 一位，本文件只校验取值，
 * 它影响页表更新的次序，不影响映射表的结果。 */
static const uint32_t MAPPING_FLAG_NO_OVERWRITE = 0x00000001u;

/* 平铺池的一段连续块，由一次分配承担。平铺池可以增长，所以池是若干段；
 * `allocation` 是调用方给这次分配的身份，在整个进程内唯一，`first_tile` 是
 * 池内块号。`refs` 是还有多少条映射指向这次分配（TILE_POOL_REFS_PINNED 表示
 * 计数失衡后钉住，见 AdjustTilePoolRef）。缩小时整段都在新大小之外、且没有
 * 映射引用的分配可以释放；再增长先复用还在的段。解析不看这个字段。 */
struct TilePoolSegment {
   uint32_t first_tile;
   uint32_t tile_count;
   uint32_t allocation;
   uint32_t refs;
};

/* 平铺池的块空间。`total_tiles` 是当前可用块数，段只在其中。 */
struct TilePool {
   const TilePoolSegment *segments;
   uint32_t segment_count;
   uint64_t total_tiles;
};

/* 一条映射：NULL（mapped 为假），或平铺池里 `allocation` 的第 `tile_index`
 * 块。tile_index 是分配内的块号，不是池内块号。 */
struct TileMapping {
   uint32_t allocation;
   uint32_t tile_index;
   bool mapped;
};

/* 每个平铺资源一张映射表，按资源内的块号（0 起）索引。`pool_id` 是当前映射
 * 指向的平铺池身份，由调用方保证同一个池每次传同一个非 0 值、不同的池（含
 * 旧池释放后在同一地址新建的池）取不同的值；0 表示还没有池。换池时整张表
 * 清空。 */
struct TileMappingTable {
   TileMapping *entries;
   uint64_t capacity;
   uint64_t tile_count;
   bool has_pool;
   uint32_t pool_id;
};

/* 区域起点，字段与 `D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE` 同序同宽。 */
struct RegionCoordinate {
   uint32_t x;
   uint32_t y;
   uint32_t z;
   uint32_t subresource;
};

/* 区域大小，字段与 `D3DWDDM1_3DDI_TILE_REGION_SIZE` 同序同宽（Height 与
 * Depth 是 16 位）。 */
struct RegionSize {
   uint32_t num_tiles;
   bool use_box;
   uint32_t width;
   uint16_t height;
   uint16_t depth;
};

/* 一条块级结果：资源内块号与这条块的新映射。平铺资源的 GPU 地址更新用它
 * 生成页表更新。 */
struct TileMappingUpdate {
   uint64_t resource_tile;
   TileMapping mapping;
};

enum TileMappingVerdict {
   TMAP_OK = 0,
   /* 资源布局不成立（mip 级数或数组大小为 0，打包 mip 配数组大于 1）。 */
   TMAP_REJECT_TILING,
   /* 映射表或输出数组的容量不成立。 */
   TMAP_REJECT_TABLE,
   /* 区域数组与区域个数不成立。 */
   TMAP_REJECT_REGIONS,
   /* 盒区域的 Width × Height × Depth 与 NumTiles 不等。 */
   TMAP_REJECT_REGION_BOX,
   /* 区域越出资源、子资源号越界、二维纹理的 Z 不为 0。 */
   TMAP_REJECT_REGION_FIT,
   /* 盒区域落在打包 mip，或线性区域在打包 mip 的坐标不合法。 */
   TMAP_REJECT_REGION_PACKED,
   /* 范围标志不是 0 或三个单标志之一。 */
   TMAP_REJECT_RANGE_FLAGS,
   /* 需要起始块号的连续范围缺少 pool_start_offsets 数组。 */
   TMAP_REJECT_RANGE_ARRAYS,
   /* 范围覆盖的块数与区域覆盖的块数不等。 */
   TMAP_REJECT_RANGE_COUNT,
   /* 范围要映射到平铺池，但没有指定平铺池。 */
   TMAP_REJECT_POOL_MISSING,
   /* 平铺池块号越界，或落在没有分配的洞。 */
   TMAP_REJECT_POOL_RANGE,
   /* 打包部分最终只映射了一部分。 */
   TMAP_REJECT_PACKED_PARTIAL,
   /* UpdateTileMappings 的 Flags 有 NO_OVERWRITE 以外的位。 */
   TMAP_REJECT_MAPPING_FLAGS,
};

/* 拒绝时的对象、字段与取值。region 与 range 是数组下标（0xffffffff 表示该
 * 项不适用）；subresource 是区域起点的子资源号；value 是触发拒绝的取值，
 * limit 是相关的上限或应有值。接线层按本结构写日志的对象、字段与取值。 */
struct TileMappingFailure {
   TileMappingVerdict verdict;
   uint32_t region;
   uint32_t range;
   uint32_t subresource;
   uint64_t value;
   uint64_t limit;
};

/* 一块的映射结果文本（日志与单测共用；程序输出用英文）。 */
inline const char *
TileMappingVerdictText(TileMappingVerdict v)
{
   switch (v) {
   case TMAP_REJECT_TILING:
      return "the tiled resource layout is inconsistent";
   case TMAP_REJECT_TABLE:
      return "the mapping table or the block result buffer is too small";
   case TMAP_REJECT_REGIONS:
      return "the region arrays do not match NumTiledResourceRegions";
   case TMAP_REJECT_REGION_BOX:
      return "Width * Height * Depth does not equal NumTiles";
   case TMAP_REJECT_REGION_FIT:
      return "the region does not fit in the tiled resource";
   case TMAP_REJECT_REGION_PACKED:
      return "a box region or a bad coordinate addresses packed mips";
   case TMAP_REJECT_RANGE_FLAGS:
      return "the range flags are not 0, NULL, SKIP or REUSE_SINGLE_TILE";
   case TMAP_REJECT_RANGE_ARRAYS:
      return "the tile pool start offset array is missing";
   case TMAP_REJECT_RANGE_COUNT:
      return "the ranges cover a different tile count than the regions";
   case TMAP_REJECT_POOL_MISSING:
      return "a range maps to the tile pool but no tile pool is specified";
   case TMAP_REJECT_POOL_RANGE:
      return "the tile pool offset is outside the pool or in an unallocated hole";
   case TMAP_REJECT_PACKED_PARTIAL:
      return "the packed mips are neither fully mapped nor fully unmapped";
   case TMAP_REJECT_MAPPING_FLAGS:
      return "Flags has bits other than NO_OVERWRITE";
   case TMAP_OK:
   default:
      return "ok";
   }
}

/* 拒绝的完整一行：对象（区域、范围、子资源号）、字段与取值。
 * 日志由后面接 DDI 的路径写，本文件只给出文本。 */
inline void
TileMappingFailureText(char *buf, size_t len, const TileMappingFailure &f)
{
   switch (f.verdict) {
   case TMAP_REJECT_TILING:
      snprintf(buf, len, "resource tiling: mip_levels and array_size must be "
               "non-zero (value=%llu), and packed mips need array_size=1 "
               "(limit=%llu)", (unsigned long long)f.value,
               (unsigned long long)f.limit);
      break;
   case TMAP_REJECT_TABLE:
      snprintf(buf, len, "mapping table or block result buffer: entries may be "
               "NULL; capacity=%llu required=%llu",
               (unsigned long long)f.value, (unsigned long long)f.limit);
      break;
   case TMAP_REJECT_REGIONS:
      snprintf(buf, len, "regions: NumTiledResourceRegions=%llu without "
               "pTiledResourceRegionStartCoordinates (limit=%llu)",
               (unsigned long long)f.value, (unsigned long long)f.limit);
      break;
   case TMAP_REJECT_REGION_BOX:
      snprintf(buf, len, "region %u: NumTiles=%llu does not equal "
               "Width*Height*Depth=%llu", f.region,
               (unsigned long long)f.value, (unsigned long long)f.limit);
      break;
   case TMAP_REJECT_REGION_FIT:
      snprintf(buf, len, "region %u subresource=%u: X, Y, NumTiles or the "
               "subresource number is outside the resource (value=%llu "
               "limit=%llu)", f.region, f.subresource,
               (unsigned long long)f.value, (unsigned long long)f.limit);
      break;
   case TMAP_REJECT_REGION_PACKED:
      snprintf(buf, len, "region %u subresource=%u: packed mips need bUseBox="
               "FALSE, Y=Z=0 and X inside the packed range (value=%llu "
               "limit=%llu)", f.region, f.subresource,
               (unsigned long long)f.value, (unsigned long long)f.limit);
      break;
   case TMAP_REJECT_RANGE_FLAGS:
      snprintf(buf, len, "range %u: RangeFlags=0x%llx is not one of 0, "
               "NULL(0x1), SKIP(0x2), REUSE_SINGLE_TILE(0x4) (limit=0x%llx)",
               f.range, (unsigned long long)f.value,
               (unsigned long long)f.limit);
      break;
   case TMAP_REJECT_RANGE_ARRAYS:
      snprintf(buf, len, "range %u: pool_start_offsets is missing for flag "
               "0x%llx over %llu ranges", f.range,
               (unsigned long long)f.value, (unsigned long long)f.limit);
      break;
   case TMAP_REJECT_RANGE_COUNT:
      snprintf(buf, len, "ranges cover %llu tiles but the regions cover %llu",
               (unsigned long long)f.value, (unsigned long long)f.limit);
      break;
   case TMAP_REJECT_POOL_MISSING:
      snprintf(buf, len, "range %u: %llu tiles map to a tile pool but "
               "hTilePool is NULL (limit=%llu)", f.range,
               (unsigned long long)f.value, (unsigned long long)f.limit);
      break;
   case TMAP_REJECT_POOL_RANGE:
      snprintf(buf, len, "range %u: tile pool offset %llu is outside the "
               "available pool tiles (limit=%llu)", f.range,
               (unsigned long long)f.value, (unsigned long long)f.limit);
      break;
   case TMAP_REJECT_PACKED_PARTIAL:
      snprintf(buf, len, "subresource=%u: the packed area has %llu mapped "
               "tiles; it must have 0 or %llu", f.subresource,
               (unsigned long long)f.value, (unsigned long long)f.limit);
      break;
   case TMAP_REJECT_MAPPING_FLAGS:
      snprintf(buf, len, "Flags=0x%llx sets bits other than NO_OVERWRITE "
               "(limit=0x%llx)", (unsigned long long)f.value,
               (unsigned long long)f.limit);
      break;
   case TMAP_OK:
   default:
      snprintf(buf, len, "ok");
      break;
   }
}

/* 清空映射表。表建立时全部是 NULL [规格 5.9.2.2]。 */
inline void
InitTileMappingTable(TileMappingTable *table, TileMapping *entries,
                     uint64_t capacity, uint64_t tile_count)
{
   if (table == nullptr)
      return;

   table->entries = entries;
   table->capacity = capacity;
   table->tile_count = tile_count;
   table->has_pool = false;
   table->pool_id = 0;

   if (entries == nullptr)
      return;
   for (uint64_t i = 0; i < tile_count && i < capacity; ++i) {
      entries[i].allocation = 0;
      entries[i].tile_index = 0;
      entries[i].mapped = false;
   }
}

/* 一次映射表更新的回滚点。调用方在 UpdateTileMappings 改表之前用
 * CaptureTileMappingRollback 把表的内容与池身份记下来；之后任何一步失败
 * （页表操作分配、块到地址段换算、映射身份校验、页表更新）都用
 * RestoreTileMappingTable 恢复到调用前的状态 [规格 5.9.5.4：分配失败时映射
 * 保持调用前的状态]。备份数组由调用方提供，表为空时可以为 NULL。 */
struct TileMappingRollback {
   TileMapping *entries;
   uint64_t tile_count;
   bool has_pool;
   uint32_t pool_id;
};

inline TileMappingRollback
CaptureTileMappingRollback(const TileMappingTable &table, TileMapping *backup)
{
   TileMappingRollback rollback;

   rollback.entries = backup;
   rollback.tile_count = table.tile_count;
   rollback.has_pool = table.has_pool;
   rollback.pool_id = table.pool_id;
   if (backup != nullptr && table.entries != nullptr) {
      for (uint64_t i = 0; i < table.tile_count; ++i)
         backup[i] = table.entries[i];
   }
   return rollback;
}

inline void
RestoreTileMappingTable(TileMappingTable *table,
                        const TileMappingRollback &rollback)
{
   if (table == nullptr)
      return;
   if (rollback.entries != nullptr && table->entries != nullptr) {
      for (uint64_t i = 0; i < rollback.tile_count && i < table->tile_count; ++i)
         table->entries[i] = rollback.entries[i];
   }
   table->has_pool = rollback.has_pool;
   table->pool_id = rollback.pool_id;
}

/* 平铺池块号 → （分配，分配内块号）。块号越界或落在段与段之间的洞时返回
 * false。 */
inline bool
PoolTileForOffset(const TilePool *pool, uint64_t pool_tile,
                  TileMapping *mapping)
{
   if (pool == nullptr || mapping == nullptr || pool_tile >= pool->total_tiles)
      return false;
   if (pool->segment_count != 0 && pool->segments == nullptr)
      return false;

   for (uint32_t i = 0; i < pool->segment_count; ++i) {
      const TilePoolSegment &segment = pool->segments[i];
      const uint64_t end = (uint64_t)segment.first_tile + segment.tile_count;
      if (pool_tile < segment.first_tile || pool_tile >= end)
         continue;
      mapping->allocation = segment.allocation;
      mapping->tile_index = (uint32_t)(pool_tile - segment.first_tile);
      mapping->mapped = true;
      return true;
   }
   return false;
}

/* 一个标准 mip 在资源里的块数。打包 mip 的块数只由 `packed_tiles` 给出，
 * 按子资源算不出来，返回 0；mip 越界时也返回 0。 */
inline uint64_t
MipTileCount(const TextureTiling &tiling, uint32_t mip)
{
   if (mip >= tiling.mip_levels || mip >= tiling.standard_mips)
      return 0;
   return TileCountForMip(MipDimension(tiling.base_width, mip),
                          MipDimension(tiling.base_height, mip),
                          tiling.shape);
}

/* 一个 mip 的第一个块在切片内的块号（切片内从 0 起）。 */
inline uint64_t
MipStartTile(const TextureTiling &tiling, uint32_t mip)
{
   uint64_t start = 0;

   for (uint32_t level = 0; level < mip && level < tiling.mip_levels; ++level)
      start += MipTileCount(tiling, level);
   return start;
}

/* 一个 mip 的块尺寸（单位是块）。 */
struct MipTileExtent {
   uint64_t width;
   uint64_t height;
};

inline MipTileExtent
MipTileExtentFor(const TextureTiling &tiling, uint32_t mip)
{
   MipTileExtent extent;

   extent.width = TilesForDimension(MipDimension(tiling.base_width, mip),
                                    tiling.shape.width);
   extent.height = TilesForDimension(MipDimension(tiling.base_height, mip),
                                     tiling.shape.height);
   return extent;
}

/* 一个资源块在 GPU 地址上的段，以及这一段在池块（或占位块）里的偏移。
 * `alloc_offset_B` 是段长按次序累加的结果：一个 64 KiB 池块里，块的各段依次
 * 紧排，与 PanVK 的稀疏绑定同一口径（每行一段、段依次紧排）。 */
struct ResourceTileSegment {
   uint64_t offset_B;
   uint64_t size_B;
   uint64_t alloc_offset_B;
};

struct ResourceTileSegments {
   uint32_t count;
   ResourceTileSegment segments[d3d10umd_tile::TILE_MAX_ADDRESS_SEGMENTS];
};

/* 资源块号（0 起，按切片、mip、块内 x 先 y 后）→ 它在 GPU 地址上的段。
 * 标准 mip 的块按块坐标取逐行段；打包部分的块是一段 64 KiB。层与级的起点、
 * 行距与采样平面步长取自 panfrost 实际排出的布局 `image`。资源块号越界、
 * 布局不成立或块坐标算不出来时返回 TileAddressVerdict 的拒绝值。 */
inline d3d10umd_tile::TileAddressVerdict
ResourceTileAddressSegments(const TextureTiling &tiling,
                            const d3d10umd_tile::FormatDesc &format,
                            uint32_t sample_count, uint32_t width,
                            uint32_t height, uint32_t mip_levels,
                            uint32_t array_size,
                            const d3d10umd_tile::TiledImageLayout &image,
                            uint64_t resource_tile,
                            ResourceTileSegments *out)
{
   d3d10umd_tile::TileAddressSegments raw;
   d3d10umd_tile::TileAddressVerdict verdict;
   uint64_t in_slice, alloc_offset = 0;

   if (out == nullptr)
      return d3d10umd_tile::TILE_ADDRESS_REJECT_TILE;
   out->count = 0;

   if (tiling.tiles_per_slice == 0 || resource_tile >= tiling.total_tiles)
      return d3d10umd_tile::TILE_ADDRESS_REJECT_TILE;

   const uint32_t slice = (uint32_t)(resource_tile / tiling.tiles_per_slice);
   in_slice = resource_tile % tiling.tiles_per_slice;

   if (in_slice >= tiling.standard_tiles) {
      verdict = d3d10umd_tile::TileAddressSegmentsForPackedTile(
         format, sample_count, width, height, mip_levels, tiling.packed_tiles,
         image, in_slice - tiling.standard_tiles, &raw);
   } else {
      uint32_t mip = 0;
      while (mip + 1 < tiling.standard_mips &&
             in_slice >= MipStartTile(tiling, mip + 1))
         ++mip;
      const uint64_t local = in_slice - MipStartTile(tiling, mip);
      const MipTileExtent extent = MipTileExtentFor(tiling, mip);
      if (extent.width == 0)
         return d3d10umd_tile::TILE_ADDRESS_REJECT_TILE;
      const uint32_t tile_x = (uint32_t)(local % extent.width);
      const uint32_t tile_y = (uint32_t)(local / extent.width);
      verdict = d3d10umd_tile::TileAddressSegmentsForTextureTile(
         format, sample_count, width, height, mip_levels, array_size, image,
         mip, slice, tile_x, tile_y, &raw);
   }

   if (verdict != d3d10umd_tile::TILE_ADDRESS_OK)
      return verdict;

   for (uint32_t i = 0; i < raw.count; ++i) {
      out->segments[i].offset_B = raw.segments[i].offset_B;
      out->segments[i].size_B = raw.segments[i].size_B;
      out->segments[i].alloc_offset_B = alloc_offset;
      alloc_offset += raw.segments[i].size_B;
   }
   out->count = raw.count;
   return d3d10umd_tile::TILE_ADDRESS_OK;
}

/* 一个区域的展开方式。`use_box` 为真时按 x、y、z（切片）枚举；为假时从
 * `start_tile` 起连续 `tile_count` 个资源块号。 */
struct RegionPlan {
   bool use_box;
   uint64_t start_tile;
   uint64_t tile_count;
   uint32_t x;
   uint32_t y;
   uint32_t width;
   uint32_t height;
   uint32_t depth;
   uint64_t row_tiles;
   uint64_t mip_base;
   uint32_t slice;
};

/* 校验一个区域并算出它的块号范围。调用方先填 failure->region。区域大小为
 * NULL 时的默认值已由调用方展开成 RegionSize。 */
inline TileMappingVerdict
PlanRegion(const TextureTiling &tiling, const RegionCoordinate &coord,
           const RegionSize &size, RegionPlan *plan,
           TileMappingFailure *failure)
{
   if (tiling.mip_levels == 0 || tiling.array_size == 0)
      return TMAP_REJECT_TILING;

   const uint64_t subresources =
      (uint64_t)tiling.mip_levels * tiling.array_size;
   if ((uint64_t)coord.subresource >= subresources) {
      failure->value = coord.subresource;
      failure->limit = subresources;
      return TMAP_REJECT_REGION_FIT;
   }
   /* 二维纹理（含数组、立方）的 Z 不用，必须为 0。 */
   if (coord.z != 0) {
      failure->value = coord.z;
      failure->limit = 0;
      return TMAP_REJECT_REGION_FIT;
   }

   const uint32_t mip = coord.subresource % tiling.mip_levels;
   const uint32_t slice = coord.subresource / tiling.mip_levels;

   plan->use_box = size.use_box;
   plan->start_tile = 0;
   plan->tile_count = size.num_tiles;
   plan->x = coord.x;
   plan->y = coord.y;
   plan->width = size.width;
   plan->height = size.height;
   plan->depth = size.depth;
   plan->row_tiles = 0;
   plan->mip_base = 0;
   plan->slice = slice;

   if (size.use_box) {
      const uint64_t product =
         (uint64_t)size.width * size.height * size.depth;
      if (product != size.num_tiles) {
         failure->value = size.num_tiles;
         failure->limit = product;
         return TMAP_REJECT_REGION_BOX;
      }
      /* 打包 mip 不能用盒区域，0 块的盒区域也一样。 */
      if (mip >= tiling.standard_mips) {
         failure->value = (uint64_t)size.use_box;
         failure->limit = 0;
         return TMAP_REJECT_REGION_PACKED;
      }
      if (size.num_tiles == 0)
         return TMAP_OK;

      const MipTileExtent extent = MipTileExtentFor(tiling, mip);
      if ((uint64_t)coord.x + size.width > extent.width) {
         failure->value = (uint64_t)coord.x + size.width;
         failure->limit = extent.width;
         return TMAP_REJECT_REGION_FIT;
      }
      if ((uint64_t)coord.y + size.height > extent.height) {
         failure->value = (uint64_t)coord.y + size.height;
         failure->limit = extent.height;
         return TMAP_REJECT_REGION_FIT;
      }
      if ((uint64_t)slice + size.depth > tiling.array_size) {
         failure->value = (uint64_t)slice + size.depth;
         failure->limit = tiling.array_size;
         return TMAP_REJECT_REGION_FIT;
      }

      plan->row_tiles = extent.width;
      plan->mip_base = MipStartTile(tiling, mip);
      plan->start_tile = (uint64_t)slice * tiling.tiles_per_slice +
                         plan->mip_base + (uint64_t)coord.y * extent.width +
                         coord.x;
      return TMAP_OK;
   }

   if (mip >= tiling.standard_mips) {
      /* 打包 mip：任何打包 mip 的子资源号都指向同一段连续块；X 是这段里的
       * 平铺块内偏移，Y 与 Z 必须为 0 [规格 5.9.3.1]。 */
      if (coord.y != 0 || coord.z != 0) {
         failure->value = coord.y != 0 ? coord.y : coord.z;
         failure->limit = 0;
         return TMAP_REJECT_REGION_PACKED;
      }
      if ((uint64_t)coord.x >= tiling.packed_tiles) {
         failure->value = coord.x;
         failure->limit = tiling.packed_tiles;
         return TMAP_REJECT_REGION_PACKED;
      }
      if (size.num_tiles > tiling.packed_tiles - coord.x) {
         failure->value = size.num_tiles;
         failure->limit = tiling.packed_tiles - coord.x;
         return TMAP_REJECT_REGION_FIT;
      }
      plan->start_tile = (uint64_t)slice * tiling.tiles_per_slice +
                         tiling.standard_tiles + coord.x;
   } else {
      const MipTileExtent extent = MipTileExtentFor(tiling, mip);
      if (coord.x >= extent.width) {
         failure->value = coord.x;
         failure->limit = extent.width;
         return TMAP_REJECT_REGION_FIT;
      }
      if (coord.y >= extent.height) {
         failure->value = coord.y;
         failure->limit = extent.height;
         return TMAP_REJECT_REGION_FIT;
      }
      plan->start_tile = (uint64_t)slice * tiling.tiles_per_slice +
                         MipStartTile(tiling, mip) +
                         (uint64_t)coord.y * extent.width + coord.x;
   }

   if (plan->start_tile > tiling.total_tiles ||
       size.num_tiles > tiling.total_tiles - plan->start_tile) {
      failure->value = size.num_tiles;
      failure->limit = plan->start_tile < tiling.total_tiles ?
         tiling.total_tiles - plan->start_tile : 0;
      return TMAP_REJECT_REGION_FIT;
   }
   return TMAP_OK;
}

/* 一块在本次更新之后的映射：最后一次覆盖它的结果；没有覆盖时按 `clearing`
 * 取旧表或 NULL。UpdateTileMappings 与 CopyTileMappings 的打包检查共用。 */
inline TileMapping
MappingAfterUpdates(const TileMappingTable &table, bool clearing,
                    const TileMappingUpdate *updates, uint64_t update_count,
                    uint64_t tile)
{
   for (uint64_t k = update_count; k > 0; --k) {
      if (updates[k - 1].resource_tile == tile)
         return updates[k - 1].mapping;
   }
   if (clearing || table.entries == nullptr)
      return TileMapping{ 0, 0, false };
   return table.entries[tile];
}

/* 打包段整体映射的检查：本次调用结束后，每个切片的打包段要么 0 块映射，
 * 要么全部映射 [规格 5.9.7.1.1]。同一块被后面的结果覆盖时以最后一条为准；
 * `clearing` 为真时未出现在 `updates` 里的块按 NULL 算。 */
inline TileMappingVerdict
CheckPackedArea(const TextureTiling &tiling, const TileMappingTable &table,
                bool clearing, const TileMappingUpdate *updates,
                uint64_t update_count, TileMappingFailure *failure)
{
   if (tiling.packed_tiles == 0)
      return TMAP_OK;

   for (uint32_t slice = 0; slice < tiling.array_size; ++slice) {
      const uint64_t base = (uint64_t)slice * tiling.tiles_per_slice +
                            tiling.standard_tiles;
      uint64_t mapped = 0;

      for (uint64_t p = 0; p < tiling.packed_tiles; ++p) {
         if (MappingAfterUpdates(table, clearing, updates, update_count,
                                 base + p).mapped)
            ++mapped;
      }
      if (mapped != 0 && mapped != tiling.packed_tiles) {
         failure->verdict = TMAP_REJECT_PACKED_PARTIAL;
         failure->region = 0xffffffffu;
         failure->range = 0xffffffffu;
         failure->subresource = slice * tiling.mip_levels +
                                tiling.standard_mips;
         failure->value = mapped;
         failure->limit = tiling.packed_tiles;
         return failure->verdict;
      }
   }
   return TMAP_OK;
}

/* `UpdateTileMappings` 的全部参数。指针为空表示该数组为空，含义按规格
 * 5.9.3.1 与 DDI 5.9.5.4：只有一个区域时起点可以为空；大小为空时每个区域
 * 一块；范围计数为空时每个范围一块。`pool_id` 是平铺池身份，0 表示还没有
 * 池。 */
struct UpdateTileMappingsArgs {
   uint32_t region_count;
   const RegionCoordinate *region_starts;
   const RegionSize *region_sizes;
   const TilePool *pool;
   uint32_t pool_id;
   uint32_t range_count;
   const uint32_t *range_flags;
   const uint32_t *pool_start_offsets;
   const uint32_t *range_tile_counts;
   uint32_t mapping_flags;
};

/* 把区域大小为空的情况展开成 RegionSize：按 DDI 5.9.5.4，每个区域一块。
 * API 层“单个区域、起点与大小都为空”时，运行时先把整资源大小填好再传
 * DDI，所以 DDI 不会看到空的大小数组表示整资源。 */
inline RegionSize
ResolveRegionSize(const TextureTiling &tiling, uint32_t region_count,
                  uint32_t region_index)
{
   RegionSize size = {};

   (void)tiling;
   (void)region_count;
   (void)region_index;
   size.num_tiles = 1;
   size.use_box = false;
   return size;
}

/* 一个范围的块数。`pRangeTileCounts` 为空时每个范围一块 [DDI 5.9.5.4]；
 * 只有一个范围时取全部区域的总块数，这是 API 层的默认，运行时会把总块数
 * 填好，DDI 不会看到空计数的单范围。 */
inline uint32_t
RangeTileCount(const UpdateTileMappingsArgs &args, uint32_t index,
               uint64_t region_tiles)
{
   if (args.range_tile_counts != nullptr)
      return args.range_tile_counts[index];
   if (args.range_count == 1)
      return (uint32_t)region_tiles;
   return 1;
}

/* 解析一次 UpdateTileMappings，并把结果写进映射表。
 *
 * 返回值是 TMAP_OK 或一条拒绝原因。拒绝时不改映射表；`updates` 的内容仅供
 * 调用方查看，可能是写到一半的结果。成功时更新 `*update_count` 条块级结果，
 * 调用方应遍历 `updates[0..*update_count)` 去做页表更新。
 *
 * `updates` 至少要能放"所有区域覆盖的块数"条，因为每个块最多产生一条结果，
 * SKIP 不产生。`updates_capacity` 不够时按 TMAP_REJECT_TABLE 拒绝。 */
inline TileMappingVerdict
UpdateTileMappings(const TextureTiling &tiling, TileMappingTable *table,
                   const UpdateTileMappingsArgs &args,
                   TileMappingUpdate *updates, uint64_t updates_capacity,
                   uint64_t *update_count, TileMappingFailure *failure)
{
   if (update_count != nullptr)
      *update_count = 0;

   if (failure != nullptr) {
      failure->verdict = TMAP_OK;
      failure->region = 0xffffffffu;
      failure->range = 0xffffffffu;
      failure->subresource = 0;
      failure->value = 0;
      failure->limit = 0;
   }

   if (table == nullptr || failure == nullptr) {
      if (failure != nullptr) {
         failure->verdict = TMAP_REJECT_TABLE;
         failure->value = 0;
         failure->limit = 1;
      }
      return TMAP_REJECT_TABLE;
   }
   if (tiling.mip_levels == 0) {
      failure->verdict = TMAP_REJECT_TILING;
      failure->value = tiling.mip_levels;
      failure->limit = 1;
      return failure->verdict;
   }
   if (tiling.array_size == 0) {
      failure->verdict = TMAP_REJECT_TILING;
      failure->value = tiling.array_size;
      failure->limit = 1;
      return failure->verdict;
   }
   if (tiling.packed_tiles != 0 && tiling.array_size > 1) {
      failure->verdict = TMAP_REJECT_TILING;
      failure->value = tiling.array_size;
      failure->limit = 1;
      return failure->verdict;
   }
   if (table->entries == nullptr && tiling.total_tiles != 0) {
      failure->verdict = TMAP_REJECT_TABLE;
      failure->value = table->capacity;
      failure->limit = tiling.total_tiles;
      return failure->verdict;
   }
   if (table->tile_count != tiling.total_tiles) {
      failure->verdict = TMAP_REJECT_TABLE;
      failure->value = table->tile_count;
      failure->limit = tiling.total_tiles;
      return failure->verdict;
   }
   if (table->capacity < tiling.total_tiles) {
      failure->verdict = TMAP_REJECT_TABLE;
      failure->value = table->capacity;
      failure->limit = tiling.total_tiles;
      return failure->verdict;
   }

   if ((args.mapping_flags & ~MAPPING_FLAG_NO_OVERWRITE) != 0) {
      failure->verdict = TMAP_REJECT_MAPPING_FLAGS;
      failure->value = args.mapping_flags;
      failure->limit = MAPPING_FLAG_NO_OVERWRITE;
      return failure->verdict;
   }

   /* 区域数组：只有 1 个区域时起点可以为空（全 0）。 */
   if (args.region_count > 1 && args.region_starts == nullptr) {
      failure->verdict = TMAP_REJECT_REGIONS;
      failure->value = args.region_count;
      failure->limit = 1;
      return failure->verdict;
   }

   /* 第一遍：校验每个区域并求区域总块数。 */
   uint64_t region_tiles = 0;
   for (uint32_t i = 0; i < args.region_count; ++i) {
      RegionCoordinate coord = { 0, 0, 0, 0 };

      if (args.region_starts != nullptr)
         coord = args.region_starts[i];

      RegionSize size;
      if (args.region_sizes != nullptr)
         size = args.region_sizes[i];
      else
         size = ResolveRegionSize(tiling, args.region_count, i);

      RegionPlan plan;
      failure->region = i;
      failure->subresource = coord.subresource;
      const TileMappingVerdict verdict =
         PlanRegion(tiling, coord, size, &plan, failure);
      if (verdict != TMAP_OK) {
         failure->verdict = verdict;
         return verdict;
      }
      region_tiles += plan.tile_count;
   }

   if (updates == nullptr && region_tiles != 0) {
      failure->verdict = TMAP_REJECT_TABLE;
      failure->value = 0;
      failure->limit = region_tiles;
      return failure->verdict;
   }
   if (updates_capacity < region_tiles) {
      failure->verdict = TMAP_REJECT_TABLE;
      failure->value = updates_capacity;
      failure->limit = region_tiles;
      return failure->verdict;
   }

   /* 第二遍：校验范围数组与标志。 */
   uint64_t range_tiles = 0;
   for (uint32_t i = 0; i < args.range_count; ++i) {
      const uint32_t flag =
         args.range_flags != nullptr ? args.range_flags[i] : 0;

      if (((flag & ~RANGE_FLAG_MASK) != 0) ||
          (flag != 0 && (flag & (flag - 1)) != 0)) {
         failure->verdict = TMAP_REJECT_RANGE_FLAGS;
         failure->range = i;
         failure->value = flag;
         failure->limit = RANGE_FLAG_MASK;
         return failure->verdict;
      }

      range_tiles += RangeTileCount(args, i, region_tiles);
   }

   if (range_tiles != region_tiles) {
      failure->verdict = TMAP_REJECT_RANGE_COUNT;
      failure->region = 0xffffffffu;
      failure->range = 0xffffffffu;
      failure->value = range_tiles;
      failure->limit = region_tiles;
      return failure->verdict;
   }

   /* 第三遍：每个范围需要的平铺池块号必须在池内；NULL 与 SKIP 不需要池，
    * 其起始偏移被忽略 [规格 5.9.3.1]。 */
   for (uint32_t i = 0; i < args.range_count; ++i) {
      const uint32_t flag =
         args.range_flags != nullptr ? args.range_flags[i] : 0;
      const uint32_t count = RangeTileCount(args, i, region_tiles);

      if (count == 0 || flag == RANGE_FLAG_NULL || flag == RANGE_FLAG_SKIP)
         continue;

      if (args.pool_start_offsets == nullptr) {
         failure->verdict = TMAP_REJECT_RANGE_ARRAYS;
         failure->range = i;
         failure->value = flag;
         failure->limit = args.range_count;
         return failure->verdict;
      }
      if (args.pool == nullptr) {
         failure->verdict = TMAP_REJECT_POOL_MISSING;
         failure->range = i;
         failure->value = count;
         failure->limit = 0;
         return failure->verdict;
      }

      const uint64_t offset = args.pool_start_offsets[i];
      if (offset >= args.pool->total_tiles) {
         failure->verdict = TMAP_REJECT_POOL_RANGE;
         failure->range = i;
         failure->value = offset;
         failure->limit = args.pool->total_tiles;
         return failure->verdict;
      }
      if (flag == 0 && count > args.pool->total_tiles - offset) {
         failure->verdict = TMAP_REJECT_POOL_RANGE;
         failure->range = i;
         failure->value = count;
         failure->limit = args.pool->total_tiles - offset;
         return failure->verdict;
      }
   }

   /* 换池时整张表清空；本次的映射应用到新池上 [规格 5.9.3.1]。 */
   const bool clearing = args.pool != nullptr &&
      (!table->has_pool || table->pool_id != args.pool_id);

   /* 第四遍：按区域与范围的先后次序生成块级结果。区域与范围的分组不必对齐，
    * 只要总块数相等。 */
   uint64_t produced = 0;
   uint32_t range_index = 0;
   uint64_t range_used = 0;
   uint64_t range_limit = 0;
   bool have_range = false;

   /* 跳过块数为 0 的范围：它们不占块级结果。 */
   if (args.range_count != 0) {
      while (range_index < args.range_count) {
         range_limit = RangeTileCount(args, range_index, region_tiles);
         if (range_limit != 0) {
            have_range = true;
            break;
         }
         ++range_index;
      }
   }

   for (uint32_t i = 0; i < args.region_count; ++i) {
      RegionCoordinate coord = { 0, 0, 0, 0 };
      if (args.region_starts != nullptr)
         coord = args.region_starts[i];

      RegionSize size;
      if (args.region_sizes != nullptr)
         size = args.region_sizes[i];
      else
         size = ResolveRegionSize(tiling, args.region_count, i);

      RegionPlan plan;
      const TileMappingVerdict verdict =
         PlanRegion(tiling, coord, size, &plan, failure);
      if (verdict != TMAP_OK) {
         failure->verdict = verdict;
         return verdict;
      }

      for (uint64_t t = 0; t < plan.tile_count; ++t) {
         if (!have_range)
            break;

         const uint32_t flag =
            args.range_flags != nullptr ? args.range_flags[range_index] : 0;

         uint64_t resource_tile;
         if (plan.use_box) {
            const uint64_t x = t % plan.width;
            const uint64_t rest = t / plan.width;
            const uint64_t y = rest % plan.height;
            const uint64_t z = rest / plan.height;
            resource_tile = ((uint64_t)plan.slice + z) * tiling.tiles_per_slice +
                            plan.mip_base +
                            (uint64_t)(plan.y + y) * plan.row_tiles +
                            (plan.x + x);
         } else {
            resource_tile = plan.start_tile + t;
         }

         if (flag != RANGE_FLAG_SKIP) {
            TileMapping mapping = {};
            if (flag != RANGE_FLAG_NULL) {
               const uint64_t offset = flag == RANGE_FLAG_REUSE_SINGLE_TILE ?
                  args.pool_start_offsets[range_index] :
                  (uint64_t)args.pool_start_offsets[range_index] + range_used;
               if (!PoolTileForOffset(args.pool, offset, &mapping)) {
                  failure->verdict = TMAP_REJECT_POOL_RANGE;
                  failure->range = range_index;
                  failure->value = offset;
                  failure->limit = args.pool != nullptr ?
                     args.pool->total_tiles : 0;
                  return failure->verdict;
               }
            }
            updates[produced].resource_tile = resource_tile;
            updates[produced].mapping = mapping;
            ++produced;
         }

         ++range_used;
         if (range_used == range_limit) {
            range_used = 0;
            have_range = false;
            ++range_index;
            while (range_index < args.range_count) {
               range_limit = RangeTileCount(args, range_index, region_tiles);
               if (range_limit != 0) {
                  have_range = true;
                  break;
               }
               ++range_index;
            }
         }
      }
   }

   const TileMappingVerdict packed_verdict =
      CheckPackedArea(tiling, *table, clearing, updates, produced, failure);
   if (packed_verdict != TMAP_OK)
      return packed_verdict;

   if (clearing) {
      for (uint64_t i = 0; i < table->tile_count; ++i) {
         table->entries[i].allocation = 0;
         table->entries[i].tile_index = 0;
         table->entries[i].mapped = false;
      }
      table->has_pool = true;
      table->pool_id = args.pool_id;
   }

   for (uint64_t i = 0; i < produced; ++i) {
      const TileMappingUpdate &update = updates[i];
      table->entries[update.resource_tile] = update.mapping;
   }
   if (update_count != nullptr)
      *update_count = produced;
   return TMAP_OK;
}

/* `CopyTileMappings` 的全部参数。源与目的各有一份布局、一张表与一个区域
 * 起点；区域大小是同一个 [规格 5.9.3.1]。目的表可写，源表只读。 */
struct CopyTileMappingsArgs {
   const TextureTiling *dest_tiling;
   const TextureTiling *source_tiling;
   TileMappingTable *dest_table;
   const TileMappingTable *source_table;
   RegionCoordinate dest_coord;
   RegionCoordinate source_coord;
   RegionSize size;
   uint32_t mapping_flags;
};

/* CopyTileMappings 是否换池：目的表与源表的池身份不同（含只有一边有池）。
 * 换池时目的表整张清空，调用后的映射块都来自源的池 [规格 5.9.3.1]。解析与
 * 接线层（Tiled.cpp 选调用后的池）都按这一个判定。在解析改表之前调用。 */
inline bool
CopyTileMappingsChangesPool(const TileMappingTable &dest,
                            const TileMappingTable &source)
{
   return dest.has_pool != source.has_pool || dest.pool_id != source.pool_id;
}

/* 解析一次 CopyTileMappings 并把结果写进目的表。
 *
 * 源与目的区域都按 `PlanRegion` 校验；两边覆盖的块数相同。逐块读出源映射，
 * 按目的区域的块号次序生成 `updates`，再整体写进目的表。源与目的可以重叠：
 * 先把源映射全部读进 `updates`，再写目的表，结果等同"源先存到临时再写到
 * 目的" [规格 5.9.3.1]。
 *
 * 目的资源与源资源不在同一个平铺池时，先把目的表清成 NULL，再把源映射应用
 * 上去；同一个池只覆盖本次涉及的块 [规格 5.9.3.1]。打包段在写表之前按
 * `CheckPackedArea` 检查，部分映射时拒绝且不改表。
 *
 * `failure->region` 在 CopyTileMappings 里表示哪一侧：0 是源、1 是目的。 */
inline TileMappingVerdict
CopyTileMappings(const CopyTileMappingsArgs &args, TileMappingUpdate *updates,
                 uint64_t updates_capacity, uint64_t *update_count,
                 TileMappingFailure *failure)
{
   if (update_count != nullptr)
      *update_count = 0;

   if (failure != nullptr) {
      failure->verdict = TMAP_OK;
      failure->region = 0xffffffffu;
      failure->range = 0xffffffffu;
      failure->subresource = 0;
      failure->value = 0;
      failure->limit = 0;
   }

   if (failure == nullptr || args.dest_tiling == nullptr ||
       args.source_tiling == nullptr || args.dest_table == nullptr ||
       args.source_table == nullptr) {
      if (failure != nullptr) {
         failure->verdict = TMAP_REJECT_TABLE;
         failure->value = 0;
         failure->limit = 1;
      }
      return TMAP_REJECT_TABLE;
   }

   const TextureTiling &dest_tiling = *args.dest_tiling;
   const TextureTiling &source_tiling = *args.source_tiling;

   if (dest_tiling.mip_levels == 0 || source_tiling.mip_levels == 0) {
      failure->verdict = TMAP_REJECT_TILING;
      failure->value = dest_tiling.mip_levels == 0 ? dest_tiling.mip_levels
                                                    : source_tiling.mip_levels;
      failure->limit = 1;
      return failure->verdict;
   }
   if (dest_tiling.array_size == 0 || source_tiling.array_size == 0) {
      failure->verdict = TMAP_REJECT_TILING;
      failure->value = dest_tiling.array_size == 0 ? dest_tiling.array_size
                                                    : source_tiling.array_size;
      failure->limit = 1;
      return failure->verdict;
   }
   if ((dest_tiling.packed_tiles != 0 && dest_tiling.array_size > 1) ||
       (source_tiling.packed_tiles != 0 && source_tiling.array_size > 1)) {
      failure->verdict = TMAP_REJECT_TILING;
      failure->value = dest_tiling.array_size > 1 ? dest_tiling.array_size
                                                  : source_tiling.array_size;
      failure->limit = 1;
      return failure->verdict;
   }

   if ((args.mapping_flags & ~MAPPING_FLAG_NO_OVERWRITE) != 0) {
      failure->verdict = TMAP_REJECT_MAPPING_FLAGS;
      failure->value = args.mapping_flags;
      failure->limit = MAPPING_FLAG_NO_OVERWRITE;
      return failure->verdict;
   }

   if ((args.dest_table->entries == nullptr && dest_tiling.total_tiles != 0) ||
       (args.source_table->entries == nullptr &&
        source_tiling.total_tiles != 0)) {
      failure->verdict = TMAP_REJECT_TABLE;
      failure->value = args.dest_table->capacity;
      failure->limit = dest_tiling.total_tiles;
      return failure->verdict;
   }
   if (args.dest_table->tile_count != dest_tiling.total_tiles ||
       args.dest_table->capacity < dest_tiling.total_tiles) {
      failure->verdict = TMAP_REJECT_TABLE;
      failure->value = args.dest_table->tile_count;
      failure->limit = dest_tiling.total_tiles;
      return failure->verdict;
   }
   if (args.source_table->tile_count != source_tiling.total_tiles ||
       args.source_table->capacity < source_tiling.total_tiles) {
      failure->verdict = TMAP_REJECT_TABLE;
      failure->value = args.source_table->tile_count;
      failure->limit = source_tiling.total_tiles;
      return failure->verdict;
   }

   RegionPlan source_plan;
   failure->region = 0;
   failure->subresource = args.source_coord.subresource;
   TileMappingVerdict verdict =
      PlanRegion(source_tiling, args.source_coord, args.size, &source_plan,
                 failure);
   if (verdict != TMAP_OK) {
      failure->verdict = verdict;
      return verdict;
   }

   RegionPlan dest_plan;
   failure->region = 1;
   failure->subresource = args.dest_coord.subresource;
   verdict = PlanRegion(dest_tiling, args.dest_coord, args.size, &dest_plan,
                        failure);
   if (verdict != TMAP_OK) {
      failure->verdict = verdict;
      return verdict;
   }

   if (source_plan.tile_count != dest_plan.tile_count) {
      failure->verdict = TMAP_REJECT_REGION_BOX;
      failure->value = source_plan.tile_count;
      failure->limit = dest_plan.tile_count;
      return failure->verdict;
   }

   const uint64_t tile_count = dest_plan.tile_count;
   if (updates == nullptr && tile_count != 0) {
      failure->verdict = TMAP_REJECT_TABLE;
      failure->value = 0;
      failure->limit = tile_count;
      return failure->verdict;
   }
   if (updates_capacity < tile_count) {
      failure->verdict = TMAP_REJECT_TABLE;
      failure->value = updates_capacity;
      failure->limit = tile_count;
      return failure->verdict;
   }

   for (uint64_t t = 0; t < tile_count; ++t) {
      uint64_t source_tile;
      if (source_plan.use_box) {
         const uint64_t x = t % source_plan.width;
         const uint64_t rest = t / source_plan.width;
         const uint64_t y = rest % source_plan.height;
         const uint64_t z = rest / source_plan.height;
         source_tile = ((uint64_t)source_plan.slice + z) *
                          source_tiling.tiles_per_slice +
                       source_plan.mip_base +
                       (uint64_t)(source_plan.y + y) * source_plan.row_tiles +
                       (source_plan.x + x);
      } else {
         source_tile = source_plan.start_tile + t;
      }

      uint64_t dest_tile;
      if (dest_plan.use_box) {
         const uint64_t x = t % dest_plan.width;
         const uint64_t rest = t / dest_plan.width;
         const uint64_t y = rest % dest_plan.height;
         const uint64_t z = rest / dest_plan.height;
         dest_tile = ((uint64_t)dest_plan.slice + z) *
                        dest_tiling.tiles_per_slice +
                     dest_plan.mip_base +
                     (uint64_t)(dest_plan.y + y) * dest_plan.row_tiles +
                     (dest_plan.x + x);
      } else {
         dest_tile = dest_plan.start_tile + t;
      }

      TileMapping mapping = { 0, 0, false };
      if (args.source_table->has_pool && args.source_table->entries != nullptr)
         mapping = args.source_table->entries[source_tile];
      updates[t].resource_tile = dest_tile;
      updates[t].mapping = mapping;
   }

   const bool clearing =
      CopyTileMappingsChangesPool(*args.dest_table, *args.source_table);

   failure->region = 0xffffffffu;
   failure->subresource = 0;
   verdict = CheckPackedArea(dest_tiling, *args.dest_table, clearing, updates,
                             tile_count, failure);
   if (verdict != TMAP_OK)
      return verdict;

   if (clearing) {
      for (uint64_t i = 0; i < args.dest_table->tile_count; ++i) {
         args.dest_table->entries[i].allocation = 0;
         args.dest_table->entries[i].tile_index = 0;
         args.dest_table->entries[i].mapped = false;
      }
      args.dest_table->has_pool = args.source_table->has_pool;
      args.dest_table->pool_id = args.source_table->pool_id;
   }

   for (uint64_t i = 0; i < tile_count; ++i) {
      const TileMappingUpdate &update = updates[i];
      args.dest_table->entries[update.resource_tile] = update.mapping;
   }
   if (update_count != nullptr)
      *update_count = tile_count;
   return TMAP_OK;
}

/* 平铺池调整的纯计划。`total_tiles` 是调整后的可用块数。增长时若现有段
 * （含缩小时留下、仍有映射引用的段）已经覆盖到新大小，就只把可用大小推上去，
 * 不新建分配；不够的部分由一次新分配承担。缩小时统计整段都在新大小之外、
 * 且没有映射引用的段数，只用于单测与日志核对；实际释放由调用方把可用大小
 * 降下来后调 TiledPoolReleaseUnused 完成，调用方不读 `freed_segments`。 */
struct TilePoolResizePlan {
   uint64_t total_tiles;
   uint32_t new_allocation;
   uint64_t new_allocation_tiles;
   uint64_t append_tile;
   uint32_t reused_tiles;
   uint32_t freed_segments;
};

inline TilePoolResizePlan
PlanTilePoolResize(const TilePoolSegment *segments, uint32_t segment_count,
                   uint64_t current_total_tiles, uint64_t new_total_tiles,
                   uint32_t next_allocation)
{
   TilePoolResizePlan plan = {};

   plan.total_tiles = new_total_tiles;

   uint64_t end = 0;
   for (uint32_t i = 0; i < segment_count; ++i) {
      const uint64_t segment_end = (uint64_t)segments[i].first_tile +
                                   segments[i].tile_count;
      if (segment_end > end)
         end = segment_end;
   }

   if (new_total_tiles > current_total_tiles) {
      const uint64_t old_end =
         current_total_tiles < end ? current_total_tiles : end;
      const uint64_t new_end = new_total_tiles < end ? new_total_tiles : end;
      if (new_end > old_end)
         plan.reused_tiles = (uint32_t)(new_end - old_end);
      if (new_total_tiles > end) {
         plan.new_allocation = next_allocation;
         plan.new_allocation_tiles = new_total_tiles - end;
         plan.append_tile = end;
      }
   } else if (new_total_tiles < current_total_tiles) {
      for (uint32_t i = 0; i < segment_count; ++i) {
         if (segments[i].first_tile >= new_total_tiles &&
             segments[i].refs == 0)
            ++plan.freed_segments;
      }
   }

   return plan;
}

/* 一张表里指向某次分配的映射条数。纯逻辑单测用它核对引用计数：任何一串
 * 调用之后，一次分配的 `refs` 都应等于全部平铺资源的表里指向它的块数。 */
inline uint32_t
TilePoolAllocationRefs(const TileMappingTable &table, uint32_t allocation)
{
   uint32_t refs = 0;

   if (table.entries == nullptr)
      return 0;
   for (uint64_t i = 0; i < table.tile_count; ++i) {
      if (table.entries[i].mapped && table.entries[i].allocation == allocation)
         ++refs;
   }
   return refs;
}

/* ---- 映射变化：调用前后两张表的逐块差 ----------------------------------
 *
 * UpdateTileMappings 与 CopyTileMappings 改表之后，页表操作与引用计数都按
 * "调用前的表"与"调用后的表"逐块比较得出：两者不同的块各下发一次页表操作
 * （新映射为 NULL 时映到占位分配），旧映射减一次引用、新映射加一次引用。
 * 换池时整张表先清空 [规格 5.9.3.1]，区域外调用前已映射的块在差里同样出现，
 * 页表与引用计数随之更新，不会留下仍指向旧池的页。
 *
 * 分配身份在整个进程内唯一（接线层用单调递增的计数分配，见 Tiled.cpp），
 * 所以比较 (allocation, tile_index) 就能区分不同池的同号块。 */

/* 两条映射是否不同。都是 NULL 时相同。 */
inline bool
TileMappingDiffers(const TileMapping &a, const TileMapping &b)
{
   if (a.mapped != b.mapped)
      return true;
   if (!a.mapped)
      return false;
   return a.allocation != b.allocation || a.tile_index != b.tile_index;
}

/* 一次映射变化的统计。`changed_tiles` 是要下发页表操作的块数；
 * `mapped_before` 与 `mapped_after` 是前后两张表里映射到池的块数：调用后
 * 为 0 时该资源不再引用任何池。 */
struct TileMappingChange {
   uint64_t changed_tiles;
   uint64_t mapped_before;
   uint64_t mapped_after;
};

/* 逐块比较调用前（`before`）与调用后（`after`）的表。`before` 为 NULL 时
 * 按全部 NULL 算。`changed` 不为 NULL 时按块号升序写出不同的块，最多
 * `changed_capacity` 个；统计不受容量限制，调用方按 `tile_count` 分配即可
 * 放下全部。 */
inline TileMappingChange
PlanTileMappingChange(const TileMapping *before, const TileMapping *after,
                      uint64_t tile_count, uint64_t *changed,
                      uint64_t changed_capacity)
{
   TileMappingChange change = { 0, 0, 0 };
   const TileMapping null_mapping = { 0, 0, false };

   for (uint64_t i = 0; i < tile_count; ++i) {
      const TileMapping &old_mapping =
         before != nullptr ? before[i] : null_mapping;
      const TileMapping &new_mapping =
         after != nullptr ? after[i] : null_mapping;

      if (old_mapping.mapped)
         ++change.mapped_before;
      if (new_mapping.mapped)
         ++change.mapped_after;
      if (!TileMappingDiffers(old_mapping, new_mapping))
         continue;
      if (changed != nullptr && change.changed_tiles < changed_capacity)
         changed[change.changed_tiles] = i;
      ++change.changed_tiles;
   }
   return change;
}

/* ---- 池分配的引用计数 ---------------------------------------------------
 *
 * 一次分配的 `refs` 是全部平铺资源的映射表里指向它的块数。计数失衡（要减
 * 的分配不在池里、减到 0 以下、加到上限）说明表与计数不一致，这时把该段
 * 钉住：`refs` 置为 TILE_POOL_REFS_PINNED，之后不再加减，缩小时也不放掉，
 * 直到池的存储整体结束（那时已没有任何表指向这个池）。宁可多留一段内存，
 * 也不放掉仍可能被页表引用的段。调用方按返回值写一行原因。 */
static const uint32_t TILE_POOL_REFS_PINNED = 0xffffffffu;

enum TilePoolRefVerdict {
   TPOOL_REF_OK = 0,
   /* 池里没有这次分配。 */
   TPOOL_REF_UNKNOWN_ALLOCATION,
   /* 计数已是 0 还要减。 */
   TPOOL_REF_UNDERFLOW,
   /* 计数加到上限。 */
   TPOOL_REF_OVERFLOW,
   /* 该段之前已因失衡钉住，本次不加减。 */
   TPOOL_REF_PINNED,
};

inline const char *
TilePoolRefVerdictText(TilePoolRefVerdict v)
{
   switch (v) {
   case TPOOL_REF_UNKNOWN_ALLOCATION:
      return "the allocation is not in the tile pool";
   case TPOOL_REF_UNDERFLOW:
      return "the reference count is already 0";
   case TPOOL_REF_OVERFLOW:
      return "the reference count reached its limit";
   case TPOOL_REF_PINNED:
      return "the segment was pinned by an earlier imbalance";
   case TPOOL_REF_OK:
   default:
      return "ok";
   }
}

/* 按分配身份找段。找不到返回 NULL。 */
inline TilePoolSegment *
FindTilePoolSegment(TilePoolSegment *segments, uint32_t segment_count,
                    uint32_t allocation)
{
   if (segments == nullptr)
      return nullptr;
   for (uint32_t i = 0; i < segment_count; ++i) {
      if (segments[i].allocation == allocation)
         return &segments[i];
   }
   return nullptr;
}

/* 一次分配加（`add` 为真）或减一个引用。失衡时钉住该段并返回原因；
 * `refs_before` 不为 NULL 时写出调用前的计数，供日志使用。 */
inline TilePoolRefVerdict
AdjustTilePoolRef(TilePoolSegment *segments, uint32_t segment_count,
                  uint32_t allocation, bool add, uint32_t *refs_before)
{
   TilePoolSegment *segment =
      FindTilePoolSegment(segments, segment_count, allocation);

   if (refs_before != nullptr)
      *refs_before = segment != nullptr ? segment->refs : 0;
   if (segment == nullptr)
      return TPOOL_REF_UNKNOWN_ALLOCATION;
   if (segment->refs == TILE_POOL_REFS_PINNED)
      return TPOOL_REF_PINNED;
   if (add) {
      if (segment->refs + 1 == TILE_POOL_REFS_PINNED) {
         segment->refs = TILE_POOL_REFS_PINNED;
         return TPOOL_REF_OVERFLOW;
      }
      ++segment->refs;
      return TPOOL_REF_OK;
   }
   if (segment->refs == 0) {
      segment->refs = TILE_POOL_REFS_PINNED;
      return TPOOL_REF_UNDERFLOW;
   }
   --segment->refs;
   return TPOOL_REF_OK;
}

/* 不经计数直接钉住一次分配所在的段，用于页表与映射表已不一致、计数不再可信
 * 的场合（页表撤回失败）。钉住之后同样不再加减、缩小时不放。池里没有这次
 * 分配时返回 false。 */
inline bool
PinTilePoolSegment(TilePoolSegment *segments, uint32_t segment_count,
                   uint32_t allocation)
{
   TilePoolSegment *segment =
      FindTilePoolSegment(segments, segment_count, allocation);

   if (segment == nullptr)
      return false;
   segment->refs = TILE_POOL_REFS_PINNED;
   return true;
}

/* 一段能否放掉：整段都在可用大小之外，且没有映射引用（钉住的段不放）。 */
inline bool
TilePoolSegmentReleasable(const TilePoolSegment &segment, uint64_t total_tiles)
{
   return segment.first_tile >= total_tiles && segment.refs == 0;
}

/* ---- 池存储的生存期 -----------------------------------------------------
 *
 * 规格 5.9.2.7：池的生存期按引用计数，映射也算引用；应用不再引用池、映射
 * 全部消失且 GPU 访问完成后池才释放。运行时可能在仍有映射时就对池调
 * DestroyResource，所以池的存储（各次分配与段表）与池对象分开：池对象算一个
 * 持有者，每个映射表里还有映射块的平铺资源各算一个持有者。池对象销毁只去掉
 * 前者；存储在两者都没有之后才放。 */
struct TilePoolLifetime {
   bool object_alive;
   uint32_t mapping_holders;
};

inline bool
TilePoolStorageEnded(const TilePoolLifetime &life)
{
   return !life.object_alive && life.mapping_holders == 0;
}

/* 池对象销毁：去掉池对象这个持有者。返回 true 时存储的生存期结束，调用方
 * 放掉存储。 */
inline bool
TilePoolLifetimeObjectDestroyed(TilePoolLifetime *life)
{
   life->object_alive = false;
   return TilePoolStorageEnded(*life);
}

/* 一个平铺资源开始映射到这个池：多一个持有者。页表撤回失败时池的存储也多计
 * 一个持有者且不再放手，存储保留到进程结束。 */
inline void
TilePoolLifetimeHold(TilePoolLifetime *life)
{
   ++life->mapping_holders;
}

enum TilePoolReleaseVerdict {
   /* 少了一个持有者，存储还有别的持有者。 */
   TPOOL_RELEASE_KEPT = 0,
   /* 少了一个持有者，存储的生存期结束，调用方放掉存储。 */
   TPOOL_RELEASE_ENDED,
   /* 持有者已是 0 还要放手：计数失衡，不改计数，存储保留。 */
   TPOOL_RELEASE_IMBALANCE,
};

/* 一个平铺资源不再映射到这个池：少一个持有者。 */
inline TilePoolReleaseVerdict
TilePoolLifetimeRelease(TilePoolLifetime *life)
{
   if (life->mapping_holders == 0)
      return TPOOL_RELEASE_IMBALANCE;
   --life->mapping_holders;
   return TilePoolStorageEnded(*life) ? TPOOL_RELEASE_ENDED : TPOOL_RELEASE_KEPT;
}

/* ---- 映射变化之后的引用计数与持有者 -------------------------------------
 *
 * UpdateTileMappings、CopyTileMappings 页表更新成功之后，以及平铺资源销毁时，
 * 接线层（Tiled.cpp）都按下面两个函数调整：先按前后两张表的逐块差调引用计数，
 * 再按调用后表里还有没有映射块决定资源对哪个池的存储持有一个名额。单测按同一
 * 两个函数驱动各种次序。 */

/* 一次调整里引用计数失衡的统计：失衡的次数与第一次失衡的分配、调用前的计数、
 * 操作与原因。`count` 为 0 时其余字段无意义。 */
struct TilePoolRefImbalance {
   uint32_t count;
   uint32_t allocation;
   uint32_t refs_before;
   bool add;
   TilePoolRefVerdict verdict;
};

/* 按调用前（`before`）与调用后（`after`）两张表的逐块差调整引用计数：前后
 * 不同的块，旧映射在旧池里减一次，新映射在新池里加一次。`before` 或 `after`
 * 为 NULL 时按全部 NULL 算（资源销毁时 `after` 为 NULL）；旧池或新池的段表
 * 可以为 NULL（没有那个池）。失衡时 AdjustTilePoolRef 已钉住该段。 */
inline TilePoolRefImbalance
ApplyTileMappingRefs(const TileMapping *before, const TileMapping *after,
                     uint64_t tile_count, TilePoolSegment *old_segments,
                     uint32_t old_count, TilePoolSegment *new_segments,
                     uint32_t new_count)
{
   TilePoolRefImbalance imbalance = { 0, 0, 0, false, TPOOL_REF_OK };
   const TileMapping null_mapping = { 0, 0, false };

   for (uint64_t i = 0; i < tile_count; ++i) {
      const TileMapping &old_mapping =
         before != nullptr ? before[i] : null_mapping;
      const TileMapping &new_mapping =
         after != nullptr ? after[i] : null_mapping;

      if (!TileMappingDiffers(old_mapping, new_mapping))
         continue;
      for (int side = 0; side < 2; ++side) {
         const bool add = side == 1;
         const TileMapping &mapping = add ? new_mapping : old_mapping;
         uint32_t refs_before = 0;

         if (!mapping.mapped)
            continue;
         const TilePoolRefVerdict verdict = AdjustTilePoolRef(
            add ? new_segments : old_segments, add ? new_count : old_count,
            mapping.allocation, add, &refs_before);
         if (verdict == TPOOL_REF_OK)
            continue;
         if (imbalance.count == 0) {
            imbalance.allocation = mapping.allocation;
            imbalance.refs_before = refs_before;
            imbalance.add = add;
            imbalance.verdict = verdict;
         }
         ++imbalance.count;
      }
   }
   return imbalance;
}

/* 资源对池存储的持有怎样变化。`holder` 是调用后资源持有的池（调用后表里
 * 没有映射块时为 NULL）；`hold` 为真时 `holder` 多一个持有者；`release` 不为
 * NULL 时那个池少一个持有者。先 hold 后 release：同一个池时两者都不做。 */
template <typename Pool>
struct TilePoolHolderChange {
   Pool *holder;
   bool hold;
   Pool *release;
};

template <typename Pool>
inline TilePoolHolderChange<Pool>
PlanTilePoolHolder(Pool *old_pool, Pool *new_pool, uint64_t mapped_after)
{
   TilePoolHolderChange<Pool> change;

   change.holder = mapped_after != 0 ? new_pool : nullptr;
   if (change.holder == old_pool) {
      change.hold = false;
      change.release = nullptr;
   } else {
      change.hold = change.holder != nullptr;
      change.release = old_pool;
   }
   return change;
}

/* TiledResourceBarrier 的次序：先提交待执行批次，再加内存屏障。不做逐块
 * 跟踪 [规格 5.9.3.5]。 */
struct TileBarrierPlan {
   bool submit_pending;
   bool memory_barrier;
};

inline TileBarrierPlan
PlanTileBarrier()
{
   TileBarrierPlan plan;

   plan.submit_pending = true;
   plan.memory_barrier = true;
   return plan;
}

/* 一次页表更新的提交计划。`NO_OVERWRITE` 时调用方承诺本次覆盖的块没有被
 * 待执行的批次使用；不先提交待执行批次。其余情况先提交，页表更新排在它们
 * 之后。两种情况都在返回前等完成点（分页上下文把栅栏推到完成点）。 */
struct TileGpuVaPlan {
   bool submit_pending;
   bool wait_completion;
};

inline TileGpuVaPlan
PlanTileGpuVa(uint32_t mapping_flags)
{
   TileGpuVaPlan plan;

   plan.submit_pending = (mapping_flags & MAPPING_FLAG_NO_OVERWRITE) == 0;
   plan.wait_completion = true;
   return plan;
}

/* 资源建立时覆盖全部地址的占位映射：一次重复映射，分配范围是一个 64 KiB
 * 占位块。`kmtsmoke -UpdateVa` 的 `updva_repeat` 已在开发板证明重复映射
 * 可用；按重复映射做，不按 64 KiB 循环。 */
struct TilePlaceholderCover {
   uint64_t size_B;
   uint64_t alloc_size_B;
   uint64_t alloc_offset_B;
};

inline TilePlaceholderCover
PlaceholderCoverFor(uint64_t reservation_bytes)
{
   TilePlaceholderCover cover;

   cover.size_B = reservation_bytes;
   cover.alloc_size_B = d3d10umd_tile::TILE_BYTES;
   cover.alloc_offset_B = 0;
   return cover;
}

/* 销毁平铺资源前的等待次序：先提交待执行批次，再等本上下文的监视栅栏，然后
 * 等 VM 时间线（同 VM 上其它上下文的提交），最后等分页队列（页表更新）。
 * 都到点后放掉预留，未完成的访问才不会落到已释放的地址上。 */
enum TileDestroyWait {
   TILE_DESTROY_FLUSH = 0,
   TILE_DESTROY_CONTEXT_FENCE,
   TILE_DESTROY_VM_TIMELINE,
   TILE_DESTROY_PAGING_QUEUE,
   TILE_DESTROY_WAIT_COUNT,
};

inline void
TileDestroyWaitOrder(TileDestroyWait out[TILE_DESTROY_WAIT_COUNT])
{
   out[0] = TILE_DESTROY_FLUSH;
   out[1] = TILE_DESTROY_CONTEXT_FENCE;
   out[2] = TILE_DESTROY_VM_TIMELINE;
   out[3] = TILE_DESTROY_PAGING_QUEUE;
}

} /* namespace d3d10umd_tmap */

#endif /* D3D10UMD_TILE_MAPPING_H */
