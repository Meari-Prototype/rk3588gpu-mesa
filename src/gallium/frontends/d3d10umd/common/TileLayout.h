/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * TileLayout.h --
 *    平铺资源 Tier 1 的纯布局：标准块形状、mip 与块坐标、打包 mip、块数，
 *    以及 64 KiB 块的线性 CPU 布局。
 *
 *    一、只做布局与地址段，不写页表
 *    本文件回答"一个资源要多少块、每块多大、第几个 mip 从哪个块开始、CPU
 *    线性缓冲里像素落在哪一字节"，以及"一个块在 Mali 的 U 形布局里落在哪些
 *    地址段"。块在平铺池里的（分配、块号）与映射表不在本文件（在
 *    `TileMapping.h`）；页表更新与次序也不在本文件。地址段是相对资源起点的
 *    字节偏移与长度，由后续的页表更新路径交给运行时。
 *
 *    地址段按 panfrost 实际排出的布局（TiledImageLayout：每级起点、微块
 *    行距、采样平面步长与层距，建立后取得）分段，本文件不复写 panfrost 的
 *    布局公式。预留段长由 panfrost 按自己的布局定；打包块数在建立之后由
 *    实际布局算出（PackedBytesFromImageLayout）。建立之前只按 D3D 的块形状、
 *    mip 链与 U 形交错修饰符的微块定义判定（CheckTexture2DTilingShape），
 *    不估字节数。
 *
 *    二、依据
 *    块形状与打包规则取自 D3D11.3 功能规格第 5.9 节：
 *      - 二维纹理的块形状表、每像素位宽、4 个采样时宽高各除 2、128 位不支持
 *        4 个采样：5.9.2.8.2；
 *      - 缓冲按 64 KiB 分块：5.9.2.8.4；
 *      - 第一个不是块尺寸整数倍的 mip 与更粗的 mip 打包，打包部分整体映射，
 *        有打包 mip 时数组大小不能大于 1：5.9.7.1.1；
 *      - 块内布局自定、块内布局与块映射位置无关：5.9.2.8；
 *      - 线性 CPU 布局：块内按行主序、行距按整块宽、多重采样按采样号交错、
 *        小 mip 在 CPU 线性布局里各占一块：5.9.3.3。
 *    Tier 1 只支持 Texture2D[Array] 与缓冲，只有 1 与 4 个采样，96 位、视频、
 *    R1_UNORM 一类格式不支持 [规格 5.9.2.8.2、5.9.7.1]。
 *
 *    三、打包 mip 的块数
 *    打包部分在 GPU 上是连续的一段，块数 N 由建立之后 panfrost 的实际布局
 *    （第一个打包 mip 的起点到最后一级的末尾）的字节数向上取整到 64 KiB，
 *    `PackedTileCount` 只做这个取整。CPU 线性缓冲里的打包
 *    mip 按由细到粗逐 mip 紧密相连，行距按 mip 自身的宽度，用于暂存上传；
 *    两者不是一回事，前者由 panfrost 的 U 形交错布局给出。N 与打包 mip 的
 *    个数由 `pfnGetMipPacking` 回答 [SDK: um/d3d10umddi.h 的 pfnGetMipPacking]。
 *
 *    四、不依赖 WDK、D3D 与 gallium
 *    本文件只含 <stdint.h>、<stdio.h> 与纯 C 头 panfrost/lib/pan_d3d_tile_shape.h
 *    （按相对路径包含，标准块形状表与首个打包 mip 判据与 d3d12 共用这一份），
 *    单测（TileLayout_test.cpp）直接 #include 本头。
 * 文档：D11-OPT-TILE
 */

#ifndef D3D10UMD_TILE_LAYOUT_H
#define D3D10UMD_TILE_LAYOUT_H

#include <stdint.h>
#include <stdio.h>

/* 相对路径：单测与 UmdPolicy.h 的传递包含方都不用加包含目录（先例 AfbcPrimary.h）。 */
#include "../../../../panfrost/lib/pan_d3d_tile_shape.h"

namespace d3d10umd_tile {

/* 标准块是 64 KiB，不随格式变化 [规格 5.9.2.8]。 */
static const uint32_t TILE_BYTES = 64u * 1024u;

/* 打包 mip 的子资源在 GetResourceTiling 里填这个值 [规格 5.9.3.2]。 */
static const uint32_t PACKED_TILE = 0xffffffffu;

/* 资源维度。Tier 1 只支持二维纹理（含数组、立方）与缓冲 [规格 5.9.7.1]。 */
enum ResourceKind {
   RESOURCE_BUFFER,
   RESOURCE_TEXTURE_1D,
   RESOURCE_TEXTURE_2D,
   RESOURCE_TEXTURE_3D,
};

/* 标准块形状按每像素位宽分档 [规格 5.9.2.8.2]。BC1 与 BC4 的块是 4×4 像素
 * 8 字节（4 位/像素），BC2、BC3、BC5、BC6、BC7 是 4×4 像素 16 字节（8 位/
 * 像素）。其余位宽（1、24、96 位）与视频格式没有标准块形状。 */
enum TileFormat {
   TILE_FMT_BPP8,
   TILE_FMT_BPP16,
   TILE_FMT_BPP32,
   TILE_FMT_BPP64,
   TILE_FMT_BPP128,
   TILE_FMT_BC1,
   TILE_FMT_BC2,
   TILE_FMT_BC3,
   TILE_FMT_BC4,
   TILE_FMT_BC5,
   TILE_FMT_BC6,
   TILE_FMT_BC7,
   TILE_FMT_BPP96,
   TILE_FMT_VIDEO,
   TILE_FMT_OTHER,
};

/* 格式描述。`has_stencil` 为真时整份资源不能平铺 [规格 5.9.2.3、网页
 * tier-1]；这里只管"含模板"，模板平面与深度平面分开平铺的做法 D3D11 不用。 */
struct FormatDesc {
   TileFormat format;
   bool has_stencil;
};

/* DXGI 格式号 → 平铺格式档。只做分类，能不能建由 TileShapeFor 判。
 * 号取自 shared/dxgiformat.h；几档易错的号（68、69、66、45、20、94、98、100）
 * 在 Resource.cpp 用 static_assert 与 DXGI_FORMAT 对齐。
 *
 * 三个特例：
 *   - 66（R1_UNORM）是 1 位格式，没有标准块形状，归到表外；
 *   - 68、69（R8G8_B8G8_UNORM、G8R8_G8B8_UNORM）把两个像素打包在一个 32 位
 *     字里，不是 16 位可平铺格式，归到视频档（按表外拒绝）；
 *   - 100 起是视频格式，同样归到视频档。
 * 19～22、44～47 是 R32G8X24 与 R24G8 两族，整族含模板通道，整份资源不能
 * 平铺 [规格 5.9.2.5.1、5.9.2.8]。21（R32_FLOAT_X8X24_TYPELESS）与 46
 * （R24_UNORM 加 8 位填充的 TYPELESS）虽然把模板位写成填充/模板通道，规格按整族排除，
 * 不按"没有模板"收下。 */
inline FormatDesc
TileFormatForDxgi(uint32_t format)
{
   FormatDesc desc = { TILE_FMT_OTHER, false };

   switch (format) {
   /* R32G32B32A32：128 位 */
   case 1: case 2: case 3: case 4:
      desc.format = TILE_FMT_BPP128;
      break;
   /* R32G32B32：96 位，没有标准块形状 */
   case 5: case 6: case 7: case 8:
      desc.format = TILE_FMT_BPP96;
      break;
   /* R16G16B16A16：64 位 */
   case 9: case 10: case 11: case 12: case 13: case 14:
      desc.format = TILE_FMT_BPP64;
      break;
   /* R32G32：64 位 */
   case 15: case 16: case 17: case 18:
      desc.format = TILE_FMT_BPP64;
      break;
   /* R32G8X24：64 位，19～22 整族含模板 */
   case 19:
   case 20:
   case 21:
   case 22:
      desc.format = TILE_FMT_BPP64;
      desc.has_stencil = true;
      break;
   /* R10G10B10A2、R11G11B10：32 位 */
   case 23: case 24: case 25: case 26:
      desc.format = TILE_FMT_BPP32;
      break;
   /* R8G8B8A8：32 位 */
   case 27: case 28: case 29: case 30: case 31: case 32:
      desc.format = TILE_FMT_BPP32;
      break;
   /* R16G16：32 位 */
   case 33: case 34: case 35: case 36: case 37: case 38:
      desc.format = TILE_FMT_BPP32;
      break;
   /* R32：32 位；40 是 D32_FLOAT，没有模板 */
   case 39: case 40: case 41: case 42: case 43:
      desc.format = TILE_FMT_BPP32;
      break;
   /* R24G8：32 位，44～47 整族含模板 */
   case 44:
   case 45:
   case 46:
   case 47:
      desc.format = TILE_FMT_BPP32;
      desc.has_stencil = true;
      break;
   /* R8G8：16 位 */
   case 48: case 49: case 50: case 51: case 52:
      desc.format = TILE_FMT_BPP16;
      break;
   /* R16：16 位；55 是 D16_UNORM，没有模板 */
   case 53: case 54: case 55: case 56: case 57: case 58: case 59:
      desc.format = TILE_FMT_BPP16;
      break;
   /* R8、A8：8 位 */
   case 60: case 61: case 62: case 63: case 64: case 65:
      desc.format = TILE_FMT_BPP8;
      break;
   /* R1_UNORM：1 位，归到表外 */
   case 66:
      desc.format = TILE_FMT_OTHER;
      break;
   /* R9G9B9E5：32 位 */
   case 67:
      desc.format = TILE_FMT_BPP32;
      break;
   /* R8G8_B8G8、G8R8_G8B8：两个像素打包在一个 32 位字里，不是 16 位格式 */
   case 68:
   case 69:
      desc.format = TILE_FMT_VIDEO;
      break;
   /* BC1 */
   case 70: case 71: case 72:
      desc.format = TILE_FMT_BC1;
      break;
   /* BC2 */
   case 73: case 74: case 75:
      desc.format = TILE_FMT_BC2;
      break;
   /* BC3 */
   case 76: case 77: case 78:
      desc.format = TILE_FMT_BC3;
      break;
   /* BC4 */
   case 79: case 80: case 81:
      desc.format = TILE_FMT_BC4;
      break;
   /* BC5 */
   case 82: case 83: case 84:
      desc.format = TILE_FMT_BC5;
      break;
   /* B5G6R5、B5G5R5A1：16 位 */
   case 85:
   case 86:
      desc.format = TILE_FMT_BPP16;
      break;
   /* B8G8R8A8、B8G8R8X8、R10G10B10_XR_BIAS_A2：32 位 */
   case 87: case 88: case 89: case 90: case 91: case 92: case 93:
      desc.format = TILE_FMT_BPP32;
      break;
   /* BC6H */
   case 94: case 95: case 96:
      desc.format = TILE_FMT_BC6;
      break;
   /* BC7 */
   case 97: case 98: case 99:
      desc.format = TILE_FMT_BC7;
      break;
   /* 视频格式 [SDK: shared/dxgiformat.h 的 DXGI_FORMAT_AYUV 起]；115 是 B4G4R4A4_UNORM，
    * 16 位。其余表外的号归表外。 */
   case 115:
      desc.format = TILE_FMT_BPP16;
      break;
   case 100: case 101: case 102: case 103: case 104: case 105: case 106:
   case 107: case 108: case 109: case 110: case 111: case 112: case 113:
   case 114:
   case 130: case 131: case 132:
      desc.format = TILE_FMT_VIDEO;
      break;
   default:
      break;
   }

   return desc;
}

/* 块形状查询的结果。判定次序：维度、采样数、格式、模板、两种组合、
 * 缓冲与二维表的其余项。一个请求命中几条时返回排在前面的那条。 */
enum TileShapeVerdict {
   TILE_SHAPE_OK = 0,
   /* 一维、三维纹理；缓冲用字节块，没有像素形状（用 BufferTileCount）。 */
   TILE_SHAPE_REJECT_DIMENSION,
   /* 不是 1 或 4 个采样。Tier 1 只允许这两种。 */
   TILE_SHAPE_REJECT_SAMPLES,
   /* 96 位、视频、1 位等表外位宽；缓冲上的 BC 也归这一档。 */
   TILE_SHAPE_REJECT_FORMAT,
   /* 含模板的格式。 */
   TILE_SHAPE_REJECT_STENCIL,
   /* 128 位格式配 4 个采样。 */
   TILE_SHAPE_REJECT_128BPP_MSAA,
   /* BC 格式配多重采样（D3D 没有 BC 的多重采样格式）。 */
   TILE_SHAPE_REJECT_BC_MSAA,
   /* 打包 mip 配数组大小大于 1。 */
   TILE_SHAPE_REJECT_ARRAY_PACKED,
   /* mip 级数超过尺寸允许的链长。 */
   TILE_SHAPE_REJECT_MIP_LEVELS,
   /* 数组大小为 0。 */
   TILE_SHAPE_REJECT_ARRAY_SIZE,
   /* 有打包 mip 却没有给打包部分的字节数。 */
   TILE_SHAPE_REJECT_PACKED_BYTES,
   /* 该格式与采样数的一个标准块在 U 形布局里的地址段不是整 4 KiB 页，块不能
    * 按页映到平铺池的一个 64 KiB 块（TileBlockFitsPoolBlock）。 */
   TILE_SHAPE_REJECT_BLOCK_BYTES,
};

/* 块形状，单位是像素（BC 也是像素，不是 4×4 块）。深度对二维纹理为 1。
 * 缓冲的块形状另算：一个块是 65536 字节。 */
struct TileShape {
   uint32_t width;
   uint32_t height;
   uint32_t depth;
};

inline bool
TileFormatCompressed(TileFormat format)
{
   return format == TILE_FMT_BC1 || format == TILE_FMT_BC2 ||
          format == TILE_FMT_BC3 || format == TILE_FMT_BC4 ||
          format == TILE_FMT_BC5 || format == TILE_FMT_BC6 ||
          format == TILE_FMT_BC7;
}

/* 每像素位宽。BC1 与 BC4 是 4，其余 BC 是 8；表外的位宽返回 0。 */
inline uint32_t
TileFormatBitsPerPixel(TileFormat format)
{
   switch (format) {
   case TILE_FMT_BPP8:
      return 8;
   case TILE_FMT_BPP16:
      return 16;
   case TILE_FMT_BPP32:
      return 32;
   case TILE_FMT_BPP64:
      return 64;
   case TILE_FMT_BPP128:
      return 128;
   case TILE_FMT_BC1:
   case TILE_FMT_BC4:
      return 4;
   case TILE_FMT_BC2:
   case TILE_FMT_BC3:
   case TILE_FMT_BC5:
   case TILE_FMT_BC6:
   case TILE_FMT_BC7:
      return 8;
   default:
      return 0;
   }
}

/* 线性布局的寻址单位：非压缩格式是一个像素，BC 是一个 4×4 块。 */
struct TileBlockLayout {
   uint32_t width;
   uint32_t height;
   uint32_t bytes;
};

/* 非压缩格式的块是 1×1 像素；BC 是 4×4 像素。表外格式返回 false。 */
inline bool
TileBlockLayoutFor(TileFormat format, TileBlockLayout *layout)
{
   if (layout == nullptr)
      return false;

   switch (format) {
   case TILE_FMT_BPP8:
   case TILE_FMT_BPP16:
   case TILE_FMT_BPP32:
   case TILE_FMT_BPP64:
   case TILE_FMT_BPP128:
      layout->width = 1;
      layout->height = 1;
      layout->bytes = TileFormatBitsPerPixel(format) / 8;
      return true;
   case TILE_FMT_BC1:
   case TILE_FMT_BC4:
      layout->width = 4;
      layout->height = 4;
      layout->bytes = 8;
      return true;
   case TILE_FMT_BC2:
   case TILE_FMT_BC3:
   case TILE_FMT_BC5:
   case TILE_FMT_BC6:
   case TILE_FMT_BC7:
      layout->width = 4;
      layout->height = 4;
      layout->bytes = 16;
      return true;
   default:
      return false;
   }
}

/* 标准块形状。二维纹理按每像素位宽查表，4 个采样时宽高各除以 2（表与除法在
 * pan_d3d_tile_shape.h 的 pan_d3d_tile_shape，与 d3d12 共用）。缓冲的块
 * 是 65536 字节（"一个 texel 就是一个字节"），没有像素形状，仍然返回
 * OK 并填 {65536, 1, 1}，调用点按字节用。任何拒绝都不写 *shape。 */
inline TileShapeVerdict
TileShapeFor(ResourceKind kind, const FormatDesc &format, uint32_t sample_count,
             TileShape *shape)
{
   if (shape == nullptr)
      return TILE_SHAPE_REJECT_DIMENSION;
   if (kind == RESOURCE_TEXTURE_1D || kind == RESOURCE_TEXTURE_3D)
      return TILE_SHAPE_REJECT_DIMENSION;
   if (sample_count != 1 && sample_count != 4)
      return TILE_SHAPE_REJECT_SAMPLES;
   if (format.format == TILE_FMT_BPP96 || format.format == TILE_FMT_VIDEO ||
       format.format == TILE_FMT_OTHER)
      return TILE_SHAPE_REJECT_FORMAT;
   if (format.has_stencil)
      return TILE_SHAPE_REJECT_STENCIL;

   /* BC 与 128 位配 4 个采样先于缓冲分支判（缓冲上同样拒）。表外的格式号
    * （枚举以外的值）不查表：缓冲照旧按字节块，纹理在下面判 FORMAT。 */
   TileBlockLayout layout;
   const bool in_table = TileBlockLayoutFor(format.format, &layout);
   uint32_t width = 0, height = 0;

   if (in_table) {
      switch (pan_d3d_tile_shape(layout.bytes, TileFormatCompressed(format.format),
                                 sample_count, &width, &height)) {
      case PAN_D3D_TILE_SHAPE_OK:
         break;
      case PAN_D3D_TILE_SHAPE_BC_MSAA:
         return TILE_SHAPE_REJECT_BC_MSAA;
      case PAN_D3D_TILE_SHAPE_128BPP_MSAA:
         return TILE_SHAPE_REJECT_128BPP_MSAA;
      default:
         /* BAD_SAMPLES、BAD_BLOCK：采样数与格式档上面已判过，到不了。 */
         return TILE_SHAPE_REJECT_FORMAT;
      }
   }

   if (kind == RESOURCE_BUFFER) {
      if (TileFormatCompressed(format.format))
         return TILE_SHAPE_REJECT_FORMAT;
      if (sample_count != 1)
         return TILE_SHAPE_REJECT_SAMPLES;
      shape->width = TILE_BYTES;
      shape->height = 1;
      shape->depth = 1;
      return TILE_SHAPE_OK;
   }

   if (!in_table)
      return TILE_SHAPE_REJECT_FORMAT;

   shape->width = width;
   shape->height = height;
   shape->depth = 1;
   return TILE_SHAPE_OK;
}

/* 块形状判定结果的文本（日志与单测共用；程序输出用英文）。 */
inline void
TileShapeVerdictText(char *buf, size_t len, TileShapeVerdict v)
{
   switch (v) {
   case TILE_SHAPE_REJECT_DIMENSION:
      snprintf(buf, len, "tier 1 tiles only Texture2D[Array] and buffers "
               "(not Texture1D or Texture3D)");
      break;
   case TILE_SHAPE_REJECT_SAMPLES:
      snprintf(buf, len, "tier 1 allows only 1 or 4 samples");
      break;
   case TILE_SHAPE_REJECT_FORMAT:
      snprintf(buf, len, "the format has no standard 64 KiB tile shape "
               "(96-bit, video, 1-bit and table-out formats)");
      break;
   case TILE_SHAPE_REJECT_STENCIL:
      snprintf(buf, len, "formats with stencil cannot be tiled");
      break;
   case TILE_SHAPE_REJECT_128BPP_MSAA:
      snprintf(buf, len, "128-bit formats cannot be tiled with 4 samples");
      break;
   case TILE_SHAPE_REJECT_BC_MSAA:
      snprintf(buf, len, "BC formats have no multisampled variant");
      break;
   case TILE_SHAPE_REJECT_ARRAY_PACKED:
      snprintf(buf, len, "a resource with packed mips cannot have an array "
               "size larger than 1");
      break;
   case TILE_SHAPE_REJECT_MIP_LEVELS:
      snprintf(buf, len, "the mip level count is 0 or longer than the "
               "dimensions allow");
      break;
   case TILE_SHAPE_REJECT_ARRAY_SIZE:
      snprintf(buf, len, "the array size is 0");
      break;
   case TILE_SHAPE_REJECT_PACKED_BYTES:
      snprintf(buf, len, "packed mips need a non-zero byte count");
      break;
   case TILE_SHAPE_REJECT_BLOCK_BYTES:
      snprintf(buf, len, "the format and sample count give tile address "
               "segments that are not whole 4 KiB pages");
      break;
   case TILE_SHAPE_OK:
   default:
      snprintf(buf, len, "the tile shape is valid");
      break;
   }
}

/* mip 的边长：每级向下取整，最小为 1。base 为 0 时返回 0（无效尺寸）。 */
inline uint32_t
MipDimension(uint32_t base, uint32_t level)
{
   if (base == 0)
      return 0;
   for (uint32_t i = 0; i < level; ++i)
      base = base > 1 ? base >> 1 : 1;
   return base;
}

/* 尺寸允许的最多 mip 级数：floor(log2(max(width, height))) + 1。 */
inline uint32_t
MipLevelsFor(uint32_t width, uint32_t height)
{
   uint32_t max_dim;

   if (width == 0 || height == 0)
      return 0;

   max_dim = width > height ? width : height;

   uint32_t levels = 1;
   while (max_dim > 1) {
      max_dim >>= 1;
      ++levels;
   }
   return levels;
}

/* 一个方向上要几个块：向上取整。size 或 tile 为 0 时返回 0。 */
inline uint64_t
TilesForDimension(uint32_t size, uint32_t tile)
{
   if (size == 0 || tile == 0)
      return 0;
   return ((uint64_t)size + tile - 1) / tile;
}

/* 一个 mip 的块数 = 两个方向块数的乘积。形状的深度必须为 1。 */
inline uint64_t
TileCountForMip(uint32_t width, uint32_t height, const TileShape &shape)
{
   if (shape.width == 0 || shape.height == 0)
      return 0;
   return TilesForDimension(width, shape.width) *
          TilesForDimension(height, shape.height);
}

/* 像素所在的块坐标：两个方向各除以块尺寸。 */
inline void
TileCoordForPixel(uint32_t x, uint32_t y, const TileShape &shape,
                  uint32_t *tile_x, uint32_t *tile_y)
{
   if (tile_x != nullptr)
      *tile_x = shape.width != 0 ? x / shape.width : 0;
   if (tile_y != nullptr)
      *tile_y = shape.height != 0 ? y / shape.height : 0;
}

/* 一个块覆盖的像素矩形，按 mip 的边缘裁掉超出部分。块坐标越界时返回 false。 */
struct PixelRect {
   uint32_t x;
   uint32_t y;
   uint32_t width;
   uint32_t height;
};

inline bool
PixelRectForTile(uint32_t tile_x, uint32_t tile_y, uint32_t mip_width,
                 uint32_t mip_height, const TileShape &shape, PixelRect *rect)
{
   if (rect == nullptr || shape.width == 0 || shape.height == 0 ||
       mip_width == 0 || mip_height == 0)
      return false;

   const uint64_t start_x = (uint64_t)tile_x * shape.width;
   const uint64_t start_y = (uint64_t)tile_y * shape.height;

   if (start_x >= mip_width || start_y >= mip_height)
      return false;

   rect->x = (uint32_t)start_x;
   rect->y = (uint32_t)start_y;
   rect->width = mip_width - rect->x;
   rect->height = mip_height - rect->y;
   if (rect->width > shape.width)
      rect->width = shape.width;
   if (rect->height > shape.height)
      rect->height = shape.height;
   return true;
}

/* 某个 mip 是否用标准块形状：两个方向都是块尺寸的整数倍。 */
inline bool
MipUsesStandardShape(uint32_t width, uint32_t height, const TileShape &shape)
{
   if (shape.width == 0 || shape.height == 0)
      return false;
   return width % shape.width == 0 && height % shape.height == 0;
}

/* 第一个打包的 mip 的下标。由最细的 mip 起查，第一个有任何一维不是块尺寸
 * 整数倍的 mip 就是打包的开始，它和更粗的 mip 一起打包 [规格 5.9.7.1.1]。
 * 全部 mip 都符合标准形状时返回 mip_levels。逐级判据是 pan_d3d_tile_shape.h 的
 * pan_d3d_tile_first_packed（Tier 1，与 d3d12 共用）。
 *
 * 块形状有一边为 0、mip_levels 为 0 时返回 0。宽或高为 0 也返回 0：生产调用点
 * 之前都先过 mip_levels > MipLevelsFor(width, height) 这道闸（宽或高为 0 时
 * MipLevelsFor 返回 0，整条拒），Tiled.cpp 传的是 gallium 资源的 width0/height0，
 * 宽高为 0 的输入在生产路径上不可达。 */
inline uint32_t
FirstPackedMip(uint32_t width, uint32_t height, uint32_t mip_levels,
               const TileShape &shape)
{
   if (shape.width == 0 || shape.height == 0 || mip_levels == 0)
      return 0;
   if (width == 0 || height == 0)
      return 0;
   return pan_d3d_tile_first_packed(width, height, mip_levels, shape.width,
                                    shape.height, false);
}

/* 缓冲的块数：按字节向上取整到 64 KiB [规格 5.9.2.8.4]。 */
inline uint64_t
BufferTileCount(uint64_t size_bytes)
{
   if (size_bytes == 0)
      return 0;
   return (size_bytes + TILE_BYTES - 1) / TILE_BYTES;
}

/* 打包部分的块数：把这段连续地址的字节数向上取整到 64 KiB。字节数由建资源
 * 时的实际布局给出；这里只取整。 */
inline uint64_t
PackedTileCount(uint64_t packed_bytes)
{
   if (packed_bytes == 0)
      return 0;
   return (packed_bytes + TILE_BYTES - 1) / TILE_BYTES;
}

/* 向上取整到 align 的倍数。align 为 0 时返回 v。 */
inline uint64_t
AlignUp(uint64_t v, uint64_t align)
{
   if (align == 0 || v == 0)
      return v;
   return ((v + align - 1) / align) * align;
}

/* 一个块在资源起点之后的地址段。U 形布局里一个块是若干段：每段是一个微块
 * 行在该块覆盖的列范围内的连续字节。段内按行映射，因此块内布局与块映射到
 * 平铺池的哪一块无关。偏移相对整份资源（含数组切片与 mip）的起点。 */
struct TileAddressSegment {
   uint64_t offset_B;
   uint64_t size_B;
};

/* 一个块最多 32 段。受支持的组合最多 16 段：8 位格式 1 个采样是 16 行、4 个
 * 采样是 4 行 × 4 个采样平面；8 位格式 4 个采样按布局写出是 8 行 × 4 个采样
 * 平面 = 32 段，每段 2 KiB，不是整页，建立与采样数查询都按不支持拒绝
 * （TileBlockFitsPoolBlock）。 */
static const uint32_t TILE_MAX_ADDRESS_SEGMENTS = 32;

struct TileAddressSegments {
   uint32_t count;
   TileAddressSegment segments[TILE_MAX_ADDRESS_SEGMENTS];
};

/* 块到地址段的判定。 */
enum TileAddressVerdict {
   TILE_ADDRESS_OK = 0,
   /* 块形状不合法（维度、采样数、格式、模板或组合），或没有标准形状。 */
   TILE_ADDRESS_REJECT_SHAPE,
   /* mip 号超出条数或超出尺寸允许的链长。 */
   TILE_ADDRESS_REJECT_MIP,
   /* 该 mip 是打包 mip，改用 TileAddressSegmentsForPackedTile。 */
   TILE_ADDRESS_REJECT_PACKED,
   /* 数组切片号超出数组大小。 */
   TILE_ADDRESS_REJECT_ARRAY,
   /* 块坐标超出该 mip 的块数，或打包块号超出打包块数；缓冲块号超出块数。 */
   TILE_ADDRESS_REJECT_TILE,
   /* panfrost 的布局（TiledImageLayout）的级数、层数或采样数与资源不符。 */
   TILE_ADDRESS_REJECT_LAYOUT,
};

/* 块到地址段判定结果的文本（日志与单测共用；程序输出用英文）。 */
inline void
TileAddressVerdictText(char *buf, size_t len, TileAddressVerdict v)
{
   switch (v) {
   case TILE_ADDRESS_REJECT_SHAPE:
      snprintf(buf, len, "the tile shape has no standard 64 KiB layout "
               "(sample count, format, stencil or combination)");
      break;
   case TILE_ADDRESS_REJECT_MIP:
      snprintf(buf, len, "the mip index or mip level count is past the "
               "resource limits");
      break;
   case TILE_ADDRESS_REJECT_PACKED:
      snprintf(buf, len, "the mip is packed (use the packed tile entry), or "
               "the resource has no packed mip");
      break;
   case TILE_ADDRESS_REJECT_ARRAY:
      snprintf(buf, len, "the array slice index is past the array size");
      break;
   case TILE_ADDRESS_REJECT_TILE:
      snprintf(buf, len, "the tile coordinate or block index is past the "
               "count, or the output is null");
      break;
   case TILE_ADDRESS_REJECT_LAYOUT:
      snprintf(buf, len, "the panfrost layout does not describe this "
               "resource (mip levels, array size or sample count)");
      break;
   case TILE_ADDRESS_OK:
   default:
      snprintf(buf, len, "the tile address segments are valid");
      break;
   }
}

/* U 形交错的微块：16×16 个寻址单位（非压缩格式是像素，BC 是 4×4 像素块），
 * 在一个微块行里按列紧排。这是修饰符 DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED
 * 的定义 [参考: mesa/src/mesa-26.0.8/src/panfrost/lib/pan_layout.h 的
 * pan_u_interleaved_tile_size_el]，不随布局参数变化。`width_el`、`height_el`
 * 是一个微块的寻址单位数，`width_px` 是它覆盖的像素宽。 */
struct UinterleavedMicrotile {
   uint32_t width_el;
   uint32_t height_el;
   uint32_t width_px;
   uint32_t height_px;
   uint64_t bytes;
};

inline bool
UinterleavedMicrotileFor(TileFormat format, UinterleavedMicrotile *out)
{
   TileBlockLayout block;

   if (out == nullptr || !TileBlockLayoutFor(format, &block))
      return false;
   if (TileFormatCompressed(format)) {
      out->width_el = 4;
      out->height_el = 4;
   } else {
      out->width_el = 16;
      out->height_el = 16;
   }
   out->width_px = out->width_el * block.width;
   out->height_px = out->height_el * block.height;
   out->bytes = (uint64_t)out->width_el * out->height_el * block.bytes;
   return true;
}

/* panfrost 为一个平铺纹理排出的布局，建立之后逐级取得（Tiled.cpp 的
 * TiledQueryImageLayout）：
 *   - `offset_B`：PIPE_RESOURCE_PARAM_OFFSET，第 0 层该级的起点，相对资源起点；
 *   - `row_stride_B`：一个微块行的字节数 = PIPE_RESOURCE_PARAM_STRIDE（按
 *     寻址单位行计的行距）× 微块高；
 *   - `sample_stride_B`：相邻采样平面的距离。gallium 的 resource_get_param
 *     没有这一项，取 panfrost 的私有查询 panfrost_resource_gpu_va_sample_stride；
 *   - `layer_stride_B`：PIPE_RESOURCE_PARAM_LAYER_STRIDE，相邻数组层的距离。
 * 第 n 层第 m 级的起点 = n × layer_stride_B + mips[m].offset_B。 */
static const uint32_t TILE_MAX_MIP_LEVELS = 16;

struct TiledMipLayout {
   uint64_t offset_B;
   uint64_t row_stride_B;
   uint64_t sample_stride_B;
};

struct TiledImageLayout {
   uint32_t mip_levels;
   uint32_t array_size;
   uint32_t sample_count;
   uint64_t layer_stride_B;
   TiledMipLayout mips[TILE_MAX_MIP_LEVELS];
};

/* 由一级的实际取值换算出 TiledMipLayout。
 *
 * gallium 的 STRIDE 对 U 形交错是"微块行距 ÷ 微块高"
 * [参考: mesa/src/mesa-26.0.8/src/panfrost/lib/pan_mod.c:460-468 的
 * pan_mod_u_tiled_get_wsi_row_pitch]，乘回微块高即微块行距。采样平面步长原样
 * 取 panfrost 给出的值，不按公式推；它与行距是否相容由 CheckTiledImageLayout
 * 核对。`wsi_stride_B` 或 `sample_stride_B` 为 0、格式表外时返回 false。 */
inline bool
TiledMipLayoutFromParams(TileFormat format, uint64_t offset_B,
                         uint64_t wsi_stride_B, uint64_t sample_stride_B,
                         TiledMipLayout *out)
{
   UinterleavedMicrotile microtile;

   if (out == nullptr || wsi_stride_B == 0 || sample_stride_B == 0 ||
       !UinterleavedMicrotileFor(format, &microtile))
      return false;

   out->offset_B = offset_B;
   out->row_stride_B = wsi_stride_B * microtile.height_el;
   out->sample_stride_B = sample_stride_B;
   return true;
}

/* 打包部分在 GPU 上连续那一段的字节数：从第一个打包 mip（`first_packed`，
 * FirstPackedMip 的结果）的起点到最后一级的末尾，按 panfrost 的实际布局算。
 * 一级的末尾 = 起点 + 采样平面步长 × 采样数。全部 mip 都是标准形状
 * （first_packed 不小于级数）或级数为 0 时返回 0。有打包 mip 时数组大小为 1
 * [规格 5.9.7.1.1]，只看第 0 层。 */
inline uint64_t
PackedBytesFromImageLayout(const TiledImageLayout &image, uint32_t first_packed)
{
   if (image.mip_levels == 0 || image.mip_levels > TILE_MAX_MIP_LEVELS ||
       first_packed >= image.mip_levels)
      return 0;

   const TiledMipLayout &last = image.mips[image.mip_levels - 1];
   const uint64_t end =
      last.offset_B + last.sample_stride_B * (uint64_t)image.sample_count;
   const uint64_t start = image.mips[first_packed].offset_B;
   return end > start ? end - start : 0;
}

/* 建立之后对照块号空间（TextureTiling，打包块数由同一份布局算出）核对 panfrost 的
 * 实际布局。块到地址段按实际布局分段，下面任一条不成立时块会映到错误的
 * 地址或与相邻块重叠，因此拒绝建立并写出级号、字段与两边的取值。 */
enum TiledLayoutVerdict {
   TILED_LAYOUT_OK = 0,
   /* 级数、层数或采样数与块号空间不同，或级数超过 TILE_MAX_MIP_LEVELS。 */
   TILED_LAYOUT_REJECT_SHAPE,
   /* 标准 mip 的起点不在 64 KiB 边界上。 */
   TILED_LAYOUT_REJECT_OFFSET,
   /* 标准 mip 的微块行距不是 4 KiB 的整数倍，或放不下一行的块。 */
   TILED_LAYOUT_REJECT_ROW_STRIDE,
   /* 采样平面步长放不下该级的全部微块行。 */
   TILED_LAYOUT_REJECT_SAMPLE_STRIDE,
   /* 该级的末尾越过下一级的起点（最后一级越过层距）。 */
   TILED_LAYOUT_REJECT_OVERLAP,
   /* 打包段的起点不在 64 KiB 边界上，或打包的级排在起点之前。 */
   TILED_LAYOUT_REJECT_PACKED_START,
   /* 打包部分超出打包块数 × 64 KiB。 */
   TILED_LAYOUT_REJECT_PACKED_END,
   /* 多层资源的层距为 0、不是 64 KiB 的整数倍，或小于一层的字节数。 */
   TILED_LAYOUT_REJECT_LAYER_STRIDE,
   /* 全部层超出预留段长。 */
   TILED_LAYOUT_REJECT_RESERVATION,
};

struct TiledLayoutFailure {
   TiledLayoutVerdict verdict;
   uint32_t mip;
   uint64_t value;
   uint64_t limit;
};

inline void
TiledLayoutFailureText(char *buf, size_t len, const TiledLayoutFailure &f)
{
   const char *field;

   switch (f.verdict) {
   case TILED_LAYOUT_REJECT_SHAPE:
      field = "mip levels, array size or sample count";
      break;
   case TILED_LAYOUT_REJECT_OFFSET:
      field = "offset (needs 64 KiB alignment)";
      break;
   case TILED_LAYOUT_REJECT_ROW_STRIDE:
      field = "row stride (needs 4 KiB alignment and room for a tile row)";
      break;
   case TILED_LAYOUT_REJECT_SAMPLE_STRIDE:
      field = "sample stride (needs room for all microtile rows)";
      break;
   case TILED_LAYOUT_REJECT_OVERLAP:
      field = "end of level (overlaps the next level or layer)";
      break;
   case TILED_LAYOUT_REJECT_PACKED_START:
      field = "packed start (needs 64 KiB alignment)";
      break;
   case TILED_LAYOUT_REJECT_PACKED_END:
      field = "packed end (past the packed tiles)";
      break;
   case TILED_LAYOUT_REJECT_LAYER_STRIDE:
      field = "layer stride";
      break;
   case TILED_LAYOUT_REJECT_RESERVATION:
      field = "layout size (past the reservation)";
      break;
   case TILED_LAYOUT_OK:
   default:
      snprintf(buf, len, "the panfrost layout matches the tile layout");
      return;
   }
   snprintf(buf, len, "the panfrost layout does not match the tile layout: "
            "mip %u field=%s value=%llu limit=%llu", f.mip, field,
            (unsigned long long)f.value, (unsigned long long)f.limit);
}

/* 该格式与采样数的一个标准块能否按 4 KiB 页映到平铺池的一个 64 KiB 块。
 *
 * U 形交错里一个块拆成若干段：每段是一个微块行在块覆盖的列范围内的连续字节
 * （TileAddressSegmentsForTextureTile），段长 = 微块字节数 × 块的微块列数，
 * 同一微块行里第 x 个块的段从 x × 段长开始；微块行的起点按 row_align_B = 4096
 * 对齐。GPU 地址按 4 KiB 页映射，所以段长必须是 4096 的整数倍，块的每一段才
 * 落在整页上。按 D3D 的标准块形状 [规格 5.9.2.8.2] 与微块定义算，各格式的段长：
 * 8 位 1 个采样 4 KiB、4 个采样（128×128）2 KiB；16、32、64 位 1 与 4 个采样
 * 4～16 KiB；128 位 16 KiB；BC 4～16 KiB。只有 8 位格式的 4 个采样不成立，按
 * 不支持处理。没有标准块形状的格式返回 false。建立路径、平铺资源的多重采样
 * 查询与 `FORMAT_SUPPORT_TILED` 的上报共用本判定。 */
inline bool
TileBlockFitsPoolBlock(const FormatDesc &format, uint32_t sample_count)
{
   TileShape shape;
   UinterleavedMicrotile microtile;

   if (TileShapeFor(RESOURCE_TEXTURE_2D, format, sample_count, &shape) !=
       TILE_SHAPE_OK ||
       !UinterleavedMicrotileFor(format.format, &microtile) ||
       shape.width % microtile.width_px != 0 ||
       shape.height % microtile.height_px != 0)
      return false;

   const uint64_t segment_B =
      (uint64_t)(shape.width / microtile.width_px) * microtile.bytes;
   return segment_B != 0 && segment_B % 4096 == 0;
}

/* 平铺资源的多重采样查询（`CheckMultisampleQualityLevels` 的 TILED 位）的
 * 判定：1 与 4 个采样、标准块形状、不含模板、128 位与 BC 没有 4 个采样、
 * 块的地址段是整 4 KiB 页。设备对该格式该采样数的支持另由屏的
 * `is_format_supported` 回答。 */
enum TiledMultisampleVerdict {
   TILED_MULTISAMPLE_OK = 0,
   /* 采样数、格式、模板、128 位 4 采样或 BC 4 采样之一不成立。 */
   TILED_MULTISAMPLE_REJECT_SHAPE,
   /* 块的地址段不是整 4 KiB 页（8 位格式的 4 个采样，见 TileBlockFitsPoolBlock）。 */
   TILED_MULTISAMPLE_REJECT_BLOCK_BYTES,
};

inline TiledMultisampleVerdict
TiledMultisampleVerdictFor(const FormatDesc &format, uint32_t sample_count)
{
   TileShape shape;

   if (TileShapeFor(RESOURCE_TEXTURE_2D, format, sample_count, &shape) !=
       TILE_SHAPE_OK)
      return TILED_MULTISAMPLE_REJECT_SHAPE;
   if (!TileBlockFitsPoolBlock(format, sample_count))
      return TILED_MULTISAMPLE_REJECT_BLOCK_BYTES;
   return TILED_MULTISAMPLE_OK;
}

/* 二维纹理里一个标准块的地址段，按 panfrost 实际排出的布局（`image`）分段。
 * 块按 mip 的整行微块取段：一个微块行在块覆盖的列范围内是连续的一段，
 * 段长 = 微块字节数 × 块的微块列数。4 个采样时按采样平面排列，每个采样平面
 * 各有一份同样的行分段。层与级的起点、微块行距与采样平面步长都取自
 * `image`。打包 mip 不在本函数内，见 TileAddressSegmentsForPackedTile。
 *
 * 本入口是纯布局函数，可为不支持的组合按布局写出：8 位格式的 4 个采样每段
 * 2 KiB、不是整 4 KiB 页，仍能给出段，但建立路径与采样数查询按不支持
 * 拒绝（TileBlockFitsPoolBlock）。`image` 的级数、层数或采样数与参数不同时
 * 返回 TILE_ADDRESS_REJECT_LAYOUT。 */
inline TileAddressVerdict
TileAddressSegmentsForTextureTile(const FormatDesc &format,
                                  uint32_t sample_count, uint32_t width,
                                  uint32_t height, uint32_t mip_levels,
                                  uint32_t array_size,
                                  const TiledImageLayout &image, uint32_t mip,
                                  uint32_t array_slice, uint32_t tile_x,
                                  uint32_t tile_y, TileAddressSegments *out)
{
   TileShape shape;
   UinterleavedMicrotile microtile;
   uint32_t mip_width, mip_height;

   if (out == nullptr)
      return TILE_ADDRESS_REJECT_TILE;
   out->count = 0;

   if (TileShapeFor(RESOURCE_TEXTURE_2D, format, sample_count, &shape) !=
       TILE_SHAPE_OK)
      return TILE_ADDRESS_REJECT_SHAPE;
   if (mip >= mip_levels || mip >= MipLevelsFor(width, height))
      return TILE_ADDRESS_REJECT_MIP;
   if (mip >= FirstPackedMip(width, height, mip_levels, shape))
      return TILE_ADDRESS_REJECT_PACKED;
   if (array_slice >= array_size)
      return TILE_ADDRESS_REJECT_ARRAY;

   mip_width = MipDimension(width, mip);
   mip_height = MipDimension(height, mip);

   if (tile_x >= TilesForDimension(mip_width, shape.width) ||
       tile_y >= TilesForDimension(mip_height, shape.height))
      return TILE_ADDRESS_REJECT_TILE;

   if (!UinterleavedMicrotileFor(format.format, &microtile) ||
       shape.width % microtile.width_px != 0 ||
       shape.height % microtile.height_px != 0)
      return TILE_ADDRESS_REJECT_SHAPE;
   if (image.mip_levels != mip_levels || image.array_size != array_size ||
       image.sample_count != sample_count || mip >= TILE_MAX_MIP_LEVELS)
      return TILE_ADDRESS_REJECT_LAYOUT;

   const TiledMipLayout &level = image.mips[mip];
   const uint32_t block_microtiles_x = shape.width / microtile.width_px;
   const uint32_t block_microtiles_y = shape.height / microtile.height_px;
   const uint64_t base = (uint64_t)array_slice * image.layer_stride_B +
                         level.offset_B;
   const uint64_t column_offset =
      (uint64_t)tile_x * block_microtiles_x * microtile.bytes;
   const uint64_t first_row = (uint64_t)tile_y * block_microtiles_y;
   const uint64_t segment_B = (uint64_t)block_microtiles_x * microtile.bytes;

   for (uint32_t sample = 0; sample < sample_count; ++sample) {
      for (uint32_t row = 0; row < block_microtiles_y; ++row) {
         if (out->count >= TILE_MAX_ADDRESS_SEGMENTS) {
            out->count = 0;
            return TILE_ADDRESS_REJECT_SHAPE;
         }
         out->segments[out->count].offset_B =
            base + (uint64_t)sample * level.sample_stride_B +
            (first_row + row) * level.row_stride_B + column_offset;
         out->segments[out->count].size_B = segment_B;
         ++out->count;
      }
   }
   return TILE_ADDRESS_OK;
}

/* 平铺缓冲的一个块：一段线性地址，按 64 KiB 分块，最后一块可以是完整的
 * 64 KiB（超出缓冲大小的部分是平铺池里的块空间）。 */
inline TileAddressVerdict
TileAddressSegmentsForBuffer(uint64_t size_bytes, uint64_t tile_index,
                             TileAddressSegments *out)
{
   uint64_t tile_count;

   if (out == nullptr)
      return TILE_ADDRESS_REJECT_TILE;
   out->count = 0;

   tile_count = BufferTileCount(size_bytes);
   if (tile_count == 0 || tile_index >= tile_count)
      return TILE_ADDRESS_REJECT_TILE;

   out->segments[0].offset_B = tile_index * TILE_BYTES;
   out->segments[0].size_B = TILE_BYTES;
   out->count = 1;
   return TILE_ADDRESS_OK;
}

/* 打包部分的一个块：打包段从第一个打包 mip 的实际起点（`image`，64 KiB
 * 对齐，见 CheckTiledImageLayout）开始连续排下去，所以每个块就是一段
 * 64 KiB，不与标准 mip 的块交错 [规格 5.9.7.1.1]。`packed_tiles` 是块号空间
 * 的打包块数（TextureTiling::packed_tiles）。有打包 mip 时数组大小为 1，
 * 打包段只在第 0 层。 */
inline TileAddressVerdict
TileAddressSegmentsForPackedTile(const FormatDesc &format,
                                 uint32_t sample_count, uint32_t width,
                                 uint32_t height, uint32_t mip_levels,
                                 uint64_t packed_tiles,
                                 const TiledImageLayout &image,
                                 uint64_t tile_index,
                                 TileAddressSegments *out)
{
   TileShape shape;
   uint32_t first_packed;

   if (out == nullptr)
      return TILE_ADDRESS_REJECT_TILE;
   out->count = 0;

   if (TileShapeFor(RESOURCE_TEXTURE_2D, format, sample_count, &shape) !=
       TILE_SHAPE_OK)
      return TILE_ADDRESS_REJECT_SHAPE;
   /* 与纹理入口一致：mip 级数先过尺寸允许的链长，再谈打包段。 */
   if (mip_levels == 0 || mip_levels > MipLevelsFor(width, height))
      return TILE_ADDRESS_REJECT_MIP;

   first_packed = FirstPackedMip(width, height, mip_levels, shape);
   if (first_packed >= mip_levels || packed_tiles == 0)
      return TILE_ADDRESS_REJECT_PACKED;
   if (tile_index >= packed_tiles)
      return TILE_ADDRESS_REJECT_TILE;
   if (image.mip_levels != mip_levels || image.sample_count != sample_count ||
       first_packed >= TILE_MAX_MIP_LEVELS)
      return TILE_ADDRESS_REJECT_LAYOUT;

   out->segments[0].offset_B =
      image.mips[first_packed].offset_B + tile_index * TILE_BYTES;
   out->segments[0].size_B = TILE_BYTES;
   out->count = 1;
   return TILE_ADDRESS_OK;
}

/* CPU 线性布局：一块的行距是整块宽度的字节数，不是 mip 宽的字节数，右缘
 * 不满一块时有空洞 [规格 5.9.3.3]。BC 的一行是整块宽度除以 4 个块。 */
inline uint64_t
LinearRowPitch(const TileShape &shape, const FormatDesc &format,
               uint32_t sample_count)
{
   TileBlockLayout block;

   if (!TileBlockLayoutFor(format.format, &block) || shape.width == 0 ||
       shape.width % block.width != 0)
      return 0;
   return (uint64_t)(shape.width / block.width) * block.bytes * sample_count;
}

/* CPU 线性布局里第 tile_index 个块的起点：块按 x 先、y 后的次序紧密排列，
 * 每个块占满 64 KiB [规格 5.9.3.3]。 */
inline uint64_t
LinearTileOffset(uint64_t tile_index)
{
   return tile_index * TILE_BYTES;
}

/* 块内一个寻址单位的字节偏移。非压缩格式的单位是像素，BC 的单位是 4×4 块；
 * 坐标越界、采样号越界或格式没有标准形状时返回 false。
 *
 * 多重采样按采样号交错：一个单位的所有采样在前，才轮到下一个单位
 * [规格 5.9.3.3]。 */
inline bool
LinearBlockOffsetInTile(uint32_t block_x, uint32_t block_y, uint32_t sample,
                        const TileShape &shape, const FormatDesc &format,
                        uint32_t sample_count, uint64_t *offset)
{
   TileBlockLayout block;
   uint64_t blocks_per_row;

   if (offset == nullptr || !TileBlockLayoutFor(format.format, &block))
      return false;
   if (shape.width == 0 || shape.height == 0 ||
       shape.width % block.width != 0 || shape.height % block.height != 0)
      return false;

   if (block_x >= shape.width / block.width ||
       block_y >= shape.height / block.height || sample >= sample_count)
      return false;

   blocks_per_row = shape.width / block.width;
   *offset = (((uint64_t)block_y * blocks_per_row + block_x) * sample_count +
              sample) * block.bytes;
   return true;
}

/* 一个子资源的 CPU 线性布局字节数：块数 × 64 KiB。 */
inline uint64_t
LinearSubresourceBytes(uint64_t tile_count)
{
   return tile_count * TILE_BYTES;
}

/* 整份二维纹理的布局。`standard_mips` 之前的 mip 按标准块形状布局；从
 * `standard_mips` 起（含）的 mip 打包成 `packed_tiles` 个块。数组资源每个
 * 切片的块依次排列，`packed_start_tile` 是第一个切片的打包块在整份资源里
 * 的下标（等于该切片的标准块数）。 */
struct TextureTiling {
   TileShape shape;
   uint32_t base_width;
   uint32_t base_height;
   uint32_t mip_levels;
   uint32_t array_size;
   uint32_t standard_mips;
   uint32_t packed_mips;
   uint64_t standard_tiles;
   uint64_t packed_tiles;
   uint64_t tiles_per_slice;
   uint64_t total_tiles;
   uint64_t packed_start_tile;
};

/* 建立之前对一份二维纹理（含数组）的判定，不需要 panfrost 的布局：块形状
 * （维度、采样数、格式、模板、组合）、块的地址段是整页、mip 级数、数组大小、
 * 有打包 mip 时数组大小为 1。成功时 `shape` 是标准块形状。 */
inline TileShapeVerdict
CheckTexture2DTilingShape(const FormatDesc &format, uint32_t sample_count,
                          uint32_t width, uint32_t height, uint32_t mip_levels,
                          uint32_t array_size, TileShape *shape)
{
   TileShape local;
   TileShape &out = shape != nullptr ? *shape : local;
   const TileShapeVerdict verdict =
      TileShapeFor(RESOURCE_TEXTURE_2D, format, sample_count, &out);

   if (verdict != TILE_SHAPE_OK)
      return verdict;
   if (!TileBlockFitsPoolBlock(format, sample_count))
      return TILE_SHAPE_REJECT_BLOCK_BYTES;
   if (mip_levels == 0 || mip_levels > MipLevelsFor(width, height))
      return TILE_SHAPE_REJECT_MIP_LEVELS;
   if (array_size == 0)
      return TILE_SHAPE_REJECT_ARRAY_SIZE;
   /* 有打包 mip 时数组大小不能大于 1 [规格 5.9.7.1.1]。 */
   if (array_size > 1 &&
       FirstPackedMip(width, height, mip_levels, out) < mip_levels)
      return TILE_SHAPE_REJECT_ARRAY_PACKED;
   return TILE_SHAPE_OK;
}

/* 算出一份二维纹理（含数组）的块号空间。`packed_bytes_per_slice` 是打包 mip
 * 在 GPU 上连续的一段字节数，由建立之后的实际布局给出
 * （PackedBytesFromImageLayout）；没有打包 mip 时忽略。先按
 * CheckTexture2DTilingShape 判定，再要求有打包 mip 时打包字节数不为 0。 */
inline TileShapeVerdict
DescribeTexture2DTiling(const FormatDesc &format, uint32_t sample_count,
                        uint32_t width, uint32_t height, uint32_t mip_levels,
                        uint32_t array_size, uint64_t packed_bytes_per_slice,
                        TextureTiling *tiling)
{
   TileShapeVerdict verdict;
   uint64_t standard_tiles = 0;

   if (tiling == nullptr)
      return TILE_SHAPE_REJECT_DIMENSION;

   verdict = CheckTexture2DTilingShape(format, sample_count, width, height,
                                       mip_levels, array_size, &tiling->shape);
   if (verdict != TILE_SHAPE_OK)
      return verdict;

   const uint32_t standard_mips =
      FirstPackedMip(width, height, mip_levels, tiling->shape);
   const uint32_t packed_mips = mip_levels - standard_mips;

   for (uint32_t level = 0; level < standard_mips; ++level) {
      standard_tiles += TileCountForMip(MipDimension(width, level),
                                        MipDimension(height, level),
                                        tiling->shape);
   }

   if (packed_mips != 0 && packed_bytes_per_slice == 0)
      return TILE_SHAPE_REJECT_PACKED_BYTES;

   const uint64_t packed_tiles =
      packed_mips != 0 ? PackedTileCount(packed_bytes_per_slice) : 0;

   tiling->base_width = width;
   tiling->base_height = height;
   tiling->mip_levels = mip_levels;
   tiling->array_size = array_size;
   tiling->standard_mips = standard_mips;
   tiling->packed_mips = packed_mips;
   tiling->standard_tiles = standard_tiles;
   tiling->packed_tiles = packed_tiles;
   tiling->tiles_per_slice = standard_tiles + packed_tiles;
   tiling->total_tiles = tiling->tiles_per_slice * array_size;
   tiling->packed_start_tile = standard_tiles;
   return TILE_SHAPE_OK;
}

/* 一个子资源的 GetResourceTiling 结果。打包 mip 的子资源全填 0，只有
 * `start_tile_index` 是 PACKED_TILE [规格 5.9.3.2]。 */
struct SubresourceTiling {
   uint64_t width_in_tiles;
   uint64_t height_in_tiles;
   uint64_t depth_in_tiles;
   uint64_t start_tile_index;
};

/* 子资源号按 D3D 的次序：mip 变化最快，数组切片在外层
 * （subresource = mip + slice * mip_levels）。子资源号越界时返回 false。 */
inline bool
SubresourceTilingFor(const TextureTiling &tiling, uint32_t subresource,
                     SubresourceTiling *out)
{
   if (out == nullptr || tiling.mip_levels == 0)
      return false;
   if ((uint64_t)subresource >=
       (uint64_t)tiling.array_size * tiling.mip_levels)
      return false;

   const uint32_t mip = subresource % tiling.mip_levels;
   const uint32_t slice = subresource / tiling.mip_levels;
   out->width_in_tiles = 0;
   out->height_in_tiles = 0;
   out->depth_in_tiles = 0;

   if (mip >= tiling.standard_mips) {
      out->start_tile_index = PACKED_TILE;
      return true;
   }

   out->width_in_tiles = TilesForDimension(
      MipDimension(tiling.base_width, mip), tiling.shape.width);
   out->height_in_tiles = TilesForDimension(
      MipDimension(tiling.base_height, mip), tiling.shape.height);
   out->depth_in_tiles = 1;

   uint64_t start = (uint64_t)slice * tiling.tiles_per_slice;
   for (uint32_t level = 0; level < mip; ++level) {
      start += TileCountForMip(MipDimension(tiling.base_width, level),
                               MipDimension(tiling.base_height, level),
                               tiling.shape);
   }
   out->start_tile_index = start;
   return true;
}

/* 开发板有没有某个格式族：非压缩格式不看纹理特性位；BC 族看 GPU 号折算的
 * 架构与纹理特性位。位数表取自 genxml v10 的纹理特性枚举：BC1 第 7 位、
 * BC2 第 8 位、BC3 第 9 位、BC4 第 10 位、BC5 第 12 位、BC6H 第 14 位、
 * BC7 第 16 位 [参考: mesa/src/mesa-26.0.8/src/panfrost/genxml/v10.xml:100-109]。
 * 只回答格式族在不在，报不报 FORMAT_SUPPORT_TILED 与平铺资源的 Tier 由
 * 上报一侧决定。 */
inline bool
TiledFormatPresentOnGpu(uint32_t gpu_arch, uint32_t tex_features,
                        TileFormat format)
{
   if (!TileFormatCompressed(format))
      return true;

   /* 只有 v10 与 v12 的纹理特性枚举是这一套编号。 */
   if (gpu_arch != 10 && gpu_arch != 12)
      return false;

   uint32_t bit;
   switch (format) {
   case TILE_FMT_BC1:
      bit = 7;
      break;
   case TILE_FMT_BC2:
      bit = 8;
      break;
   case TILE_FMT_BC3:
      bit = 9;
      break;
   case TILE_FMT_BC4:
      bit = 10;
      break;
   case TILE_FMT_BC5:
      bit = 12;
      break;
   case TILE_FMT_BC6:
      /* BC6H 有 UF16（第 14 位）与 SF16（第 15 位）两个格式，有一位在场
       * 就能用这一族。 */
      return (tex_features & ((1u << 14) | (1u << 15))) != 0;
   case TILE_FMT_BC7:
      bit = 16;
      break;
   default:
      return false;
   }
   return (tex_features & (1u << bit)) != 0;
}

/* 建立之后核对 panfrost 的实际布局（`image`）与块号空间（`tiling`，打包块数
 * 由同一份布局算出）。各项见 TiledLayoutVerdict。`width`、`height` 是第 0 级的像素
 * 尺寸，`reservation_B` 是 panfrost 实际预留的段长。成功时 `failure` 不改。 */
inline TiledLayoutVerdict
CheckTiledImageLayout(const TextureTiling &tiling, const FormatDesc &format,
                      uint32_t width, uint32_t height,
                      const TiledImageLayout &image, uint64_t reservation_B,
                      TiledLayoutFailure *failure)
{
   TiledLayoutFailure local = { TILED_LAYOUT_OK, 0, 0, 0 };
   TiledLayoutFailure &f = failure != nullptr ? *failure : local;
   UinterleavedMicrotile microtile;
   const uint32_t samples = image.sample_count;

   const auto reject = [&f](TiledLayoutVerdict v, uint32_t mip, uint64_t value,
                            uint64_t limit) {
      f.verdict = v;
      f.mip = mip;
      f.value = value;
      f.limit = limit;
      return v;
   };

   if (image.mip_levels != tiling.mip_levels ||
       image.mip_levels > TILE_MAX_MIP_LEVELS || image.mip_levels == 0)
      return reject(TILED_LAYOUT_REJECT_SHAPE, 0, image.mip_levels,
                    tiling.mip_levels);
   if (image.array_size != tiling.array_size)
      return reject(TILED_LAYOUT_REJECT_SHAPE, 0, image.array_size,
                    tiling.array_size);
   if (samples == 0 || !UinterleavedMicrotileFor(format.format, &microtile))
      return reject(TILED_LAYOUT_REJECT_SHAPE, 0, samples, 1);

   /* 每一级：标准 mip 的起点与行距要能按 64 KiB 块逐行分段；每一级的末尾
    * 不越过下一级的起点。 */
   const uint32_t last = image.mip_levels - 1;
   for (uint32_t m = 0; m < image.mip_levels; ++m) {
      const TiledMipLayout &level = image.mips[m];
      const uint32_t mip_width = MipDimension(width, m);
      const uint32_t mip_height = MipDimension(height, m);
      const uint64_t rows =
         ((uint64_t)mip_height + microtile.height_px - 1) / microtile.height_px;
      const uint64_t row_bytes =
         (((uint64_t)mip_width + microtile.width_px - 1) / microtile.width_px) *
         microtile.bytes;

      if (level.row_stride_B < row_bytes)
         return reject(TILED_LAYOUT_REJECT_ROW_STRIDE, m, level.row_stride_B,
                       row_bytes);
      if (level.sample_stride_B < level.row_stride_B * rows)
         return reject(TILED_LAYOUT_REJECT_SAMPLE_STRIDE, m,
                       level.sample_stride_B, level.row_stride_B * rows);
      if (m < tiling.standard_mips) {
         if (level.offset_B % TILE_BYTES != 0)
            return reject(TILED_LAYOUT_REJECT_OFFSET, m, level.offset_B,
                          TILE_BYTES);
         if (level.row_stride_B % 4096 != 0)
            return reject(TILED_LAYOUT_REJECT_ROW_STRIDE, m,
                          level.row_stride_B, 4096);
      }

      const uint64_t end = level.offset_B + level.sample_stride_B * samples;
      if (m < last) {
         if (end > image.mips[m + 1].offset_B)
            return reject(TILED_LAYOUT_REJECT_OVERLAP, m, end,
                          image.mips[m + 1].offset_B);
      } else if (image.array_size > 1 &&
                 end - image.mips[0].offset_B > image.layer_stride_B) {
         return reject(TILED_LAYOUT_REJECT_LAYER_STRIDE, m,
                       image.layer_stride_B, end - image.mips[0].offset_B);
      }
   }

   const uint64_t chain_end =
      image.mips[last].offset_B + image.mips[last].sample_stride_B * samples;

   /* 打包部分：从第一个打包 mip 起连续，落在打包块数 × 64 KiB 之内。 */
   if (tiling.packed_tiles != 0) {
      const uint32_t first_packed = tiling.standard_mips;
      if (first_packed >= image.mip_levels)
         return reject(TILED_LAYOUT_REJECT_SHAPE, first_packed, first_packed,
                       image.mip_levels);
      const uint64_t start = image.mips[first_packed].offset_B;
      if (start % TILE_BYTES != 0)
         return reject(TILED_LAYOUT_REJECT_PACKED_START, first_packed, start,
                       TILE_BYTES);
      const uint64_t limit = start + tiling.packed_tiles * TILE_BYTES;
      if (chain_end > limit)
         return reject(TILED_LAYOUT_REJECT_PACKED_END, last, chain_end, limit);
   }

   /* 多层：层距按 64 KiB 对齐，后面各层的块才落在 64 KiB 边界上。 */
   if (image.array_size > 1 &&
       (image.layer_stride_B == 0 || image.layer_stride_B % TILE_BYTES != 0))
      return reject(TILED_LAYOUT_REJECT_LAYER_STRIDE, 0, image.layer_stride_B,
                    TILE_BYTES);

   const uint64_t total =
      (uint64_t)(image.array_size - 1) * image.layer_stride_B + chain_end;
   if (total > reservation_B)
      return reject(TILED_LAYOUT_REJECT_RESERVATION, last, total,
                    reservation_B);
   return TILED_LAYOUT_OK;
}

} /* namespace d3d10umd_tile */

#endif /* D3D10UMD_TILE_LAYOUT_H */
