/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 保留（平铺）资源规则头：标准块形状、按能力档次的打包起点、块号空间、
 * 区域展开、范围配给与去重、打包段整体检查、CopyTiles 每块像素盒与缓冲偏移，以及
 * TiledResourcesTier 的层级判定。
 *
 * 全部函数为纯规则判定（header-only，static inline），不写日志、不分配内存、
 * 不调后端，也不引入 Vulkan 或 kmod 头文件。唯一例外是文件末尾声明的
 * d3d12_caps_tiled_tier_inputs（定义在 d3d12_caps.c，给层级判定取输入）。只依赖 D3D12 DDI 头（经
 * d3d12_adapter.h 一并引入）、d3d12_format.h 与 d3d12_texture_rules.h。
 * 拒绝时交回 struct d3d12_texture_rules_error（字段名、原值、英文原因与 HRESULT）。
 *
 * 文档：D12-ADV-TIL3D、D12-TILE
 */

#ifndef D3D12_TILE_RULES_H
#define D3D12_TILE_RULES_H

#include "d3d12_adapter.h"
#include "d3d12_format.h"
#include "d3d12_texture_rules.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 一个标准平铺块的字节数固定为 64 KiB。 */
#define D3D12_TILE_SIZE_BYTES 65536u

/* 打包级在子资源块查询结果里的起始块号哨兵（与 D3D12_PACKED_TILE 相同）。 */
#define D3D12_TILE_PACKED_INDEX 0xFFFFFFFFu

/* 二维纹理宽高上限 16384 最多有 15 级 mip，静态数组取 16 足够容纳全部链级。 */
#define D3D12_TILE_MAX_MIPS 16u

/* 已知范围标志位：NULL（0x1）、SKIP（0x2）与 REUSE_SINGLE_TILE（0x4）。 */
#define D3D12_TILE_RANGE_FLAGS_KNOWN                                         \
   ((unsigned)(D3D12DDI_TILE_RANGE_FLAG_NULL |                              \
               D3D12DDI_TILE_RANGE_FLAG_SKIP |                              \
               D3D12DDI_TILE_RANGE_FLAG_REUSE_SINGLE_TILE))

/* 已知映射标志位：只定义了 NO_HAZARD（0x1）。 */
#define D3D12_TILE_MAPPING_FLAGS_KNOWN                                       \
   ((unsigned)D3D12DDI_TILE_MAPPING_FLAG_NO_HAZARD)

/* 已知拷贝标志位：NO_HAZARD（0x1）与两个方向位（0x2、0x4）。 */
#define D3D12_TILE_COPY_FLAGS_KNOWN                                          \
   ((unsigned)(D3D12DDI_TILE_COPY_FLAG_NO_HAZARD |                          \
               D3D12DDI_TILE_COPY_FLAG_LINEAR_BUFFER_TO_SWIZZLED_TILED_RESOURCE | \
               D3D12DDI_TILE_COPY_FLAG_SWIZZLED_TILED_RESOURCE_TO_LINEAR_BUFFER))

#define D3D12_TILE_COPY_DIRECTION_MASK                                       \
   ((unsigned)(D3D12DDI_TILE_COPY_FLAG_LINEAR_BUFFER_TO_SWIZZLED_TILED_RESOURCE | \
               D3D12DDI_TILE_COPY_FLAG_SWIZZLED_TILED_RESOURCE_TO_LINEAR_BUFFER))

/* 一种格式与采样数下的 64 KiB 标准块形状及块内纹素/元素尺度。 */
struct d3d12_tile_shape_info {
   uint32_t width;        /* 纹理按纹素计，缓冲按字节计（65536） */
   uint32_t height;       /* 纹理按纹素计，缓冲为 1 */
   uint32_t depth;        /* 二维与缓冲固定为 1 */
   uint32_t texel_bytes;  /* 非压缩为单像素字节数；BC 为 4x4 块字节数；缓冲为 1 */
   uint32_t block_width;  /* 非压缩与缓冲为 1；BC 为 4 */
   uint32_t block_height; /* 非压缩与缓冲为 1；BC 为 4 */
   uint32_t samples;      /* 采样数（1 或 4） */
   bool is_compressed;
   bool is_buffer;
};

/* 单级 mip 的块号与尺度记录。 */
struct d3d12_tile_mip_info {
   uint32_t width_texels;
   uint32_t height_texels;
   uint32_t width_in_tiles;
   uint32_t height_in_tiles;
   uint32_t start_tile_in_slice; /* 打包级为 D3D12_TILE_PACKED_INDEX */
   uint32_t num_tiles;           /* 标准级为其自身块数；打包级为每切片打包块数 */
   bool is_packed;
};

/* 单个子资源按 D3D12_SUBRESOURCE_TILING 口径的查询结果。 */
struct d3d12_tile_subresource_tiling {
   uint32_t width_in_tiles;
   uint32_t height_in_tiles;
   uint32_t depth_in_tiles;
   uint32_t start_tile_index_in_overall_resource;
};

/* 一个保留资源的完整块号空间（标准级 x->y->mip->slice，每切片标准块后紧跟本切片打包块）。 */
struct d3d12_tile_space {
   struct d3d12_tile_shape_info shape;
   uint64_t width;
   uint32_t height;
   uint32_t array_size;
   uint32_t mip_levels;
   uint32_t num_standard_mips;
   uint32_t num_packed_mips;
   uint32_t packed_tiles_per_slice;
   uint32_t standard_tiles_per_slice;
   uint32_t tiles_per_slice;
   uint32_t total_tiles;
   struct d3d12_tile_mip_info mips[D3D12_TILE_MAX_MIPS];
};

/* UpdateTileMappings 规划出的一条块级更新记录。SKIP 不产出记录。 */
struct d3d12_tile_update {
   uint32_t resource_tile;
   uint32_t heap_tile;
   bool mapped; /* true 表示映到 heap_tile；false 表示映为 NULL */
};

/* CopyTiles 展开出的一块传输项：子资源、裁剪后的像素/字节盒与缓冲位置。 */
struct d3d12_tile_copy_item {
   uint32_t resource_tile;
   uint32_t subresource;
   uint32_t x;
   uint32_t y;
   uint32_t z;
   uint32_t width;
   uint32_t height;
   uint32_t depth;
   uint64_t resource_byte_offset; /* 缓冲时为该块在资源里的起始字节偏移 */
   uint64_t buffer_offset;        /* BufferStartOffsetInBytes + 65536 * i */
   uint32_t buffer_row_pitch;     /* 纹理按整块宽乘块字节，含样本数；缓冲为有效字节数 */
   uint32_t rows;                 /* 有效块行数（非压缩等于 height，BC 按 ceil(height/4)，缓冲为 1） */
   uint32_t valid_bytes;          /* 本块在缓冲端触及的有效字节数 */
};

/* 全部视频格式（含平面与单平面打包视频格式）：d3d12_format_is_video 仅覆盖公共层
 * 收下的四种，其余 DXGI 视频枚举在这里补齐，防止按有字节数的表项误放过 Y410/Y210。 */
static inline bool
d3d12_tile_is_video_format(DXGI_FORMAT format)
{
   if (d3d12_format_is_video(format))
      return true;
   if (d3d12_format_plane_count(format) == 0u)
      return true;

   switch ((unsigned)format) {
   case DXGI_FORMAT_Y410:
   case DXGI_FORMAT_Y416:
   case DXGI_FORMAT_Y210:
   case DXGI_FORMAT_Y216:
   case DXGI_FORMAT_AI44:
   case DXGI_FORMAT_IA44:
   case DXGI_FORMAT_P8:
   case DXGI_FORMAT_A8P8:
      return true;
   default:
      return false;
   }
}

/* 保留资源的纹理布局校验（建资源入口的判定在 d3d12_reserved.c：缓冲用 ROW_MAJOR，
 * 二维纹理收 64KB_TILE_UNDEFINED_SWIZZLE 与 UNDEFINED 两种）。本函数对缓冲只收
 * ROW_MAJOR，对二维纹理只收 64KB_TILE_UNDEFINED_SWIZZLE；UNDEFINED、STANDARD_SWIZZLE
 * 与设备自选布局写原因拒绝。 */
static inline int
d3d12_tile_layout_valid(D3D12DDI_RESOURCE_TYPE dimension,
                        D3D12DDI_TEXTURE_LAYOUT layout,
                        struct d3d12_texture_rules_error *err)
{
   if (dimension == D3D12DDI_RT_BUFFER) {
      if (layout != D3D12DDI_TL_ROW_MAJOR) {
         d3d12_texture_rules_reject(
            err, "Layout", (unsigned long long)layout,
            "reserved buffer resource must use D3D12DDI_TL_ROW_MAJOR",
            E_INVALIDARG);
         return 0;
      }
      return 1;
   }

   if (dimension == D3D12DDI_RT_TEXTURE2D) {
      if (layout != D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE) {
         d3d12_texture_rules_reject(
            err, "Layout", (unsigned long long)layout,
            "reserved 2D texture must use "
            "D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE",
            E_INVALIDARG);
         return 0;
      }
      return 1;
   }

   d3d12_texture_rules_reject(err, "ResourceType",
                              (unsigned long long)dimension,
                              "is not a supported tiled resource dimension",
                              E_INVALIDARG);
   return 0;
}

/* 单个范围标志位校验：只能为 0 或 NULL/SKIP/REUSE_SINGLE_TILE 三个已知位之一。 */
static inline int
d3d12_tile_range_flag_valid(unsigned flag,
                            struct d3d12_texture_rules_error *err)
{
   if ((flag & ~D3D12_TILE_RANGE_FLAGS_KNOWN) != 0u) {
      d3d12_texture_rules_reject(err, "pRangeFlags", flag,
                                 "contains unknown tile range flag bits",
                                 E_INVALIDARG);
      return 0;
   }
   if (flag != 0u && (flag & (flag - 1u)) != 0u) {
      d3d12_texture_rules_reject(
         err, "pRangeFlags", flag,
         "combines multiple tile range flags (only 0 or a single flag bit is "
         "allowed)",
         E_INVALIDARG);
      return 0;
   }
   return 1;
}

/* 映射标志校验：只允许 NONE 与 NO_HAZARD。 */
static inline int
d3d12_tile_mapping_flags_valid(D3D12DDI_TILE_MAPPING_FLAGS flags,
                               struct d3d12_texture_rules_error *err)
{
   unsigned raw = (unsigned)flags;

   if ((raw & ~D3D12_TILE_MAPPING_FLAGS_KNOWN) != 0u) {
      d3d12_texture_rules_reject(err, "Flags", raw,
                                 "contains unknown tile mapping flag bits",
                                 E_INVALIDARG);
      return 0;
   }
   return 1;
}

/* 拷贝标志校验：未知位或同时置两个互斥方向位时拒绝。 */
static inline int
d3d12_tile_copy_flags_valid(D3D12DDI_TILE_COPY_FLAGS flags,
                            struct d3d12_texture_rules_error *err)
{
   unsigned raw = (unsigned)flags;

   if ((raw & ~D3D12_TILE_COPY_FLAGS_KNOWN) != 0u) {
      d3d12_texture_rules_reject(err, "Flags", raw,
                                 "contains unknown tile copy flag bits",
                                 E_INVALIDARG);
      return 0;
   }
   if ((raw & D3D12_TILE_COPY_DIRECTION_MASK) == D3D12_TILE_COPY_DIRECTION_MASK) {
      d3d12_texture_rules_reject(
         err, "Flags", raw,
         "combines mutually exclusive copy direction flags", E_INVALIDARG);
      return 0;
   }
   return 1;
}

/* 标准块形状：缓冲返回 65536x1x1 字节口径；二维纹理按规格 5.9.2.8.2 查表；
 * 一维、三维、视频格式、96 位、带模板格式、非法采样数与 128 位 4x MSAA 写原因拒绝。 */
static inline int
d3d12_tile_shape(DXGI_FORMAT format, unsigned samples,
                 D3D12DDI_RESOURCE_TYPE dimension,
                 struct d3d12_tile_shape_info *out,
                 struct d3d12_texture_rules_error *err)
{
   struct d3d12_format_family_info family;
   struct d3d12_texture_rules_block block;
   uint32_t w = 0, h = 0;

   if (out == NULL) {
      d3d12_texture_rules_reject(err, "out", 0, "tile shape output is NULL",
                                 E_INVALIDARG);
      return 0;
   }
   memset(out, 0, sizeof(*out));

   switch (dimension) {
   case D3D12DDI_RT_BUFFER:
      if (samples != 1u) {
         d3d12_texture_rules_reject(
            err, "SampleDesc.Count", samples,
            "buffer tiled resource must have sample count 1", E_INVALIDARG);
         return 0;
      }
      if (format != DXGI_FORMAT_UNKNOWN) {
         d3d12_texture_rules_reject(
            err, "Format", (unsigned long long)format,
            "buffer tiled resource must use DXGI_FORMAT_UNKNOWN",
            E_INVALIDARG);
         return 0;
      }
      out->width = D3D12_TILE_SIZE_BYTES;
      out->height = 1u;
      out->depth = 1u;
      out->texel_bytes = 1u;
      out->block_width = 1u;
      out->block_height = 1u;
      out->samples = 1u;
      out->is_compressed = false;
      out->is_buffer = true;
      return 1;

   case D3D12DDI_RT_TEXTURE1D:
      d3d12_texture_rules_reject(err, "ResourceType",
                                 (unsigned long long)dimension,
                                 "1D tiled textures are not supported",
                                 E_INVALIDARG);
      return 0;

   case D3D12DDI_RT_TEXTURE3D:
      d3d12_texture_rules_reject(
         err, "ResourceType", (unsigned long long)dimension,
         "3D tiled textures require Tier 3 and are not supported",
         E_INVALIDARG);
      return 0;

   case D3D12DDI_RT_TEXTURE2D:
      break;

   default:
      d3d12_texture_rules_reject(err, "ResourceType",
                                 (unsigned long long)dimension,
                                 "is not a supported tiled resource dimension",
                                 E_INVALIDARG);
      return 0;
   }

   /* 平面与打包视频格式均不能建为平铺资源。 */
   if (d3d12_tile_is_video_format(format)) {
      d3d12_texture_rules_reject(
         err, "Format", (unsigned long long)format,
         "video formats are not supported for tiled resources", E_INVALIDARG);
      return 0;
   }

   /* 规范 5.9.2.5.1：带模板的格式（R24G8 与 R32G8X24 两族全员）不支持平铺。 */
   d3d12_format_family(format, &family);
   if (family.id == D3D12_FORMAT_FAMILY_R24G8 ||
       family.id == D3D12_FORMAT_FAMILY_R32G8X24) {
      d3d12_texture_rules_reject(
         err, "Format", (unsigned long long)format,
         "stencil formats are not supported for tiled resources",
         E_INVALIDARG);
      return 0;
   }

   /* 只收 1 倍与 4 倍采样。 */
   if (samples != 1u && samples != 4u) {
      d3d12_texture_rules_reject(
         err, "SampleDesc.Count", samples,
         "only sample counts 1 and 4 are supported for tiled 2D textures",
         E_INVALIDARG);
      return 0;
   }

   /* 块几何查表：depth_stencil 传 true 以支持无模板深度格式（D16_UNORM、D32_FLOAT）
    * 及全部 TYPELESS 母格式。 */
   d3d12_texture_rules_block_geometry(format, true, &block);
   if (block.bytes == 0u) {
      d3d12_texture_rules_reject(
         err, "Format", (unsigned long long)format,
         "format is not supported for tiled resources", E_INVALIDARG);
      return 0;
   }

   if (block.width > 1u || block.height > 1u) {
      /* 块压缩格式必须是 4x4 块，且不支持多重采样。 */
      if (samples != 1u) {
         d3d12_texture_rules_reject(
            err, "SampleDesc.Count", samples,
            "block-compressed tiled textures do not support multisampling",
            E_INVALIDARG);
         return 0;
      }
      if (block.bytes == 8u) {
         w = 512u;
         h = 256u;
      } else if (block.bytes == 16u) {
         w = 256u;
         h = 256u;
      } else {
         d3d12_texture_rules_reject(
            err, "Format", (unsigned long long)format,
            "unsupported block-compressed byte size for tiled resources",
            E_INVALIDARG);
         return 0;
      }
      out->is_compressed = true;
   } else {
      switch (block.bytes) {
      case 1u:
         w = 256u;
         h = 256u;
         break;
      case 2u:
         w = 256u;
         h = 128u;
         break;
      case 4u:
         w = 128u;
         h = 128u;
         break;
      case 8u:
         w = 128u;
         h = 64u;
         break;
      case 12u:
         d3d12_texture_rules_reject(
            err, "Format", (unsigned long long)format,
            "96-bit formats are not supported for tiled resources",
            E_INVALIDARG);
         return 0;
      case 16u:
         if (samples == 4u) {
            d3d12_texture_rules_reject(
               err, "SampleDesc.Count", samples,
               "128-bit formats do not support 4x multisampled tiled textures",
               E_INVALIDARG);
            return 0;
         }
         w = 64u;
         h = 64u;
         break;
      default:
         d3d12_texture_rules_reject(
            err, "Format", (unsigned long long)format,
            "unsupported texel byte width for tiled resources", E_INVALIDARG);
         return 0;
      }
      out->is_compressed = false;
   }

   if (samples == 4u) {
      w /= 2u;
      h /= 2u;
   }

   out->width = w;
   out->height = h;
   out->depth = 1u;
   out->texel_bytes = block.bytes;
   out->block_width = block.width;
   out->block_height = block.height;
   out->samples = samples;
   out->is_buffer = false;
   return 1;
}

/* 单级 mip 的纹素边长（至少为 1）。 */
static inline uint32_t
d3d12_tile_mip_dim(uint32_t base, unsigned level)
{
   uint32_t dim = (level < 32u) ? (base >> level) : 0u;

   return dim > 0u ? dim : 1u;
}

/* 第一个需要打包的 mip 级：Tier 1 在任意一边不是块尺寸整数倍时起打包；
 * Tier 2 及以上在任意一边小于块尺寸时起打包。全部级都满足标准条件时返回 mips。 */
static inline unsigned
d3d12_tile_first_packed(uint64_t width, uint32_t height, unsigned mips,
                        const struct d3d12_tile_shape_info *shape,
                        D3D12DDI_TILED_RESOURCES_TIER tier)
{
   unsigned m;

   if (shape == NULL || mips == 0u)
      return 0u;
   if (shape->is_buffer)
      return mips;
   if (shape->width == 0u || shape->height == 0u ||
       tier == D3D12DDI_TILED_RESOURCES_TIER_NOT_SUPPORTED)
      return 0u;

   for (m = 0u; m < mips; m++) {
      uint64_t w = (m < 64u) ? (width >> m) : 0u;
      uint32_t h = d3d12_tile_mip_dim(height, m);

      if (w == 0u)
         w = 1u;

      if (tier <= D3D12DDI_TILED_RESOURCES_TIER_1) {
         if ((w % shape->width) != 0u || (h % shape->height) != 0u)
            return m;
      } else {
         if (w < shape->width || h < shape->height)
            return m;
      }
   }

   return mips;
}

/* 按资源描述、块形状与驱动报出的打包级数/每切片打包块数建立块号空间。
 * 标准级按 x 先 y 后、级由细到粗、切片在外排列；每切片标准块之后紧跟本切片打包块。
 * 总块数超过 UINT32_MAX 时拒绝。 */
static inline int
d3d12_tile_space_init(const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                      const struct d3d12_tile_shape_info *shape,
                      uint32_t packed_mips, uint32_t packed_tiles_per_slice,
                      struct d3d12_tile_space *out,
                      struct d3d12_texture_rules_error *err)
{
   unsigned mips, m;
   uint64_t std_tiles_per_slice = 0u;
   uint64_t per_slice64, total64;

   if (desc == NULL) {
      d3d12_texture_rules_reject(err, "desc", 0, "resource desc is NULL",
                                 E_INVALIDARG);
      return 0;
   }
   if (shape == NULL) {
      d3d12_texture_rules_reject(err, "shape", 0, "tile shape is NULL",
                                 E_INVALIDARG);
      return 0;
   }
   if (out == NULL) {
      d3d12_texture_rules_reject(err, "out", 0, "tile space output is NULL",
                                 E_INVALIDARG);
      return 0;
   }
   memset(out, 0, sizeof(*out));

   if (desc->ResourceType == D3D12DDI_RT_BUFFER) {
      uint64_t ntiles64;

      if (!shape->is_buffer || shape->width != D3D12_TILE_SIZE_BYTES ||
          shape->height != 1u || shape->depth != 1u) {
         d3d12_texture_rules_reject(err, "ResourceType", desc->ResourceType,
                                    "tile shape does not match buffer resource",
                                    E_INVALIDARG);
         return 0;
      }
      if (desc->Width == 0u) {
         d3d12_texture_rules_reject(err, "Width", 0,
                                    "buffer Width must be at least 1 byte",
                                    E_INVALIDARG);
         return 0;
      }
      if (desc->Height != 1u) {
         d3d12_texture_rules_reject(err, "Height", desc->Height,
                                    "buffer Height must be 1", E_INVALIDARG);
         return 0;
      }
      if (desc->DepthOrArraySize != 1u) {
         d3d12_texture_rules_reject(err, "DepthOrArraySize",
                                    desc->DepthOrArraySize,
                                    "buffer DepthOrArraySize must be 1",
                                    E_INVALIDARG);
         return 0;
      }
      mips = desc->MipLevels == 0u ? 1u : desc->MipLevels;
      if (mips != 1u) {
         d3d12_texture_rules_reject(err, "MipLevels", desc->MipLevels,
                                    "buffer MipLevels must be 1", E_INVALIDARG);
         return 0;
      }
      if (packed_mips != 0u || packed_tiles_per_slice != 0u) {
         d3d12_texture_rules_reject(
            err, "NumPackedMips", packed_mips,
            "buffer tiled resource cannot have packed mips", E_INVALIDARG);
         return 0;
      }

      /* 按 64 KiB 向上取整（先防 desc->Width + 65535 溢出 uint64_t）。 */
      ntiles64 = (desc->Width - 1ull) / D3D12_TILE_SIZE_BYTES + 1ull;
      if (ntiles64 > (uint64_t)UINT32_MAX) {
         d3d12_texture_rules_reject(
            err, "Width", desc->Width,
            "total tile count exceeds UINT32_MAX", E_INVALIDARG);
         return 0;
      }

      out->shape = *shape;
      out->width = desc->Width;
      out->height = 1u;
      out->array_size = 1u;
      out->mip_levels = 1u;
      out->num_standard_mips = 1u;
      out->num_packed_mips = 0u;
      out->packed_tiles_per_slice = 0u;
      out->standard_tiles_per_slice = (uint32_t)ntiles64;
      out->tiles_per_slice = (uint32_t)ntiles64;
      out->total_tiles = (uint32_t)ntiles64;
      out->mips[0].width_texels = 0u;
      out->mips[0].height_texels = 1u;
      out->mips[0].width_in_tiles = (uint32_t)ntiles64;
      out->mips[0].height_in_tiles = 1u;
      out->mips[0].start_tile_in_slice = 0u;
      out->mips[0].num_tiles = (uint32_t)ntiles64;
      out->mips[0].is_packed = false;
      return 1;
   }

   if (desc->ResourceType != D3D12DDI_RT_TEXTURE2D) {
      d3d12_texture_rules_reject(err, "ResourceType", desc->ResourceType,
                                 "is not a supported tiled resource dimension",
                                 E_INVALIDARG);
      return 0;
   }
   if (shape->is_buffer || shape->width == 0u || shape->height == 0u) {
      d3d12_texture_rules_reject(err, "shape", 0,
                                 "tile shape is invalid for 2D tiled texture",
                                 E_INVALIDARG);
      return 0;
   }
   if (desc->Width == 0u || desc->Width > D3D12_TEXTURE_MAX_DIMENSION_2D) {
      d3d12_texture_rules_reject(
         err, "Width", desc->Width,
         "2D texture Width must be within [1, 16384]", E_INVALIDARG);
      return 0;
   }
   if (desc->Height == 0u || desc->Height > D3D12_TEXTURE_MAX_DIMENSION_2D) {
      d3d12_texture_rules_reject(
         err, "Height", desc->Height,
         "2D texture Height must be within [1, 16384]", E_INVALIDARG);
      return 0;
   }
   if (desc->DepthOrArraySize == 0u ||
       desc->DepthOrArraySize > D3D12_TEXTURE_MAX_ARRAY_SIZE) {
      d3d12_texture_rules_reject(
         err, "DepthOrArraySize", desc->DepthOrArraySize,
         "2D texture array size must be within [1, 2048]", E_INVALIDARG);
      return 0;
   }

   unsigned full_mips =
      d3d12_texture_rules_full_mip_count(desc->Width, desc->Height, 1u);
   mips = d3d12_texture_rules_mip_levels(desc);
   if (mips == 0u || mips > full_mips || mips > D3D12_TILE_MAX_MIPS) {
      d3d12_texture_rules_reject(err, "MipLevels", desc->MipLevels,
                                 "exceeds full mip chain for dimensions",
                                 E_INVALIDARG);
      return 0;
   }
   if (shape->samples > 1u && mips != 1u) {
      d3d12_texture_rules_reject(
         err, "MipLevels", mips,
         "multisampled tiled texture must have 1 mip level", E_INVALIDARG);
      return 0;
   }
   if (packed_mips > mips) {
      d3d12_texture_rules_reject(err, "NumPackedMips", packed_mips,
                                 "exceeds resource MipLevels", E_INVALIDARG);
      return 0;
   }
   if (packed_mips == 0u && packed_tiles_per_slice != 0u) {
      d3d12_texture_rules_reject(
         err, "NumTilesForPackedMips", packed_tiles_per_slice,
         "must be 0 when NumPackedMips is 0", E_INVALIDARG);
      return 0;
   }
   if (packed_mips > 0u && packed_tiles_per_slice == 0u) {
      d3d12_texture_rules_reject(
         err, "NumTilesForPackedMips", packed_tiles_per_slice,
         "must be at least 1 when NumPackedMips > 0", E_INVALIDARG);
      return 0;
   }

   out->shape = *shape;
   out->width = desc->Width;
   out->height = desc->Height;
   out->array_size = desc->DepthOrArraySize;
   out->mip_levels = mips;
   out->num_standard_mips = mips - packed_mips;
   out->num_packed_mips = packed_mips;
   out->packed_tiles_per_slice = packed_tiles_per_slice;

   for (m = 0u; m < mips; m++) {
      uint32_t mw = d3d12_tile_mip_dim((uint32_t)desc->Width, m);
      uint32_t mh = d3d12_tile_mip_dim(desc->Height, m);

      out->mips[m].width_texels = mw;
      out->mips[m].height_texels = mh;

      if (m < out->num_standard_mips) {
         uint32_t wt = (mw + shape->width - 1u) / shape->width;
         uint32_t ht = (mh + shape->height - 1u) / shape->height;
         uint64_t mip_tiles = (uint64_t)wt * (uint64_t)ht;

         if (std_tiles_per_slice + mip_tiles > (uint64_t)UINT32_MAX) {
            d3d12_texture_rules_reject(err, "total_tiles",
                                       std_tiles_per_slice + mip_tiles,
                                       "standard tile count exceeds UINT32_MAX",
                                       E_INVALIDARG);
            return 0;
         }

         out->mips[m].width_in_tiles = wt;
         out->mips[m].height_in_tiles = ht;
         out->mips[m].start_tile_in_slice = (uint32_t)std_tiles_per_slice;
         out->mips[m].num_tiles = (uint32_t)mip_tiles;
         out->mips[m].is_packed = false;
         std_tiles_per_slice += mip_tiles;
      } else {
         out->mips[m].width_in_tiles = 0u;
         out->mips[m].height_in_tiles = 0u;
         out->mips[m].start_tile_in_slice = D3D12_TILE_PACKED_INDEX;
         out->mips[m].num_tiles = packed_tiles_per_slice;
         out->mips[m].is_packed = true;
      }
   }

   per_slice64 = std_tiles_per_slice + (uint64_t)packed_tiles_per_slice;
   if (per_slice64 == 0u || per_slice64 > (uint64_t)UINT32_MAX) {
      d3d12_texture_rules_reject(err, "tiles_per_slice", per_slice64,
                                 "per-slice tile count is invalid",
                                 E_INVALIDARG);
      return 0;
   }

   total64 = per_slice64 * (uint64_t)desc->DepthOrArraySize;
   if (total64 > (uint64_t)UINT32_MAX) {
      d3d12_texture_rules_reject(err, "total_tiles", total64,
                                 "total tile count exceeds UINT32_MAX",
                                 E_INVALIDARG);
      return 0;
   }

   out->standard_tiles_per_slice = (uint32_t)std_tiles_per_slice;
   out->tiles_per_slice = (uint32_t)per_slice64;
   out->total_tiles = (uint32_t)total64;
   return 1;
}

/* 本切片打包段在整张资源里的起始块号。 */
static inline uint32_t
d3d12_tile_space_slice_packed_start(const struct d3d12_tile_space *space,
                                    uint32_t slice)
{
   return slice * space->tiles_per_slice + space->standard_tiles_per_slice;
}

/* 查询单个子资源的块尺寸与在整张资源里的起始块号；打包级返回 D3D12_TILE_PACKED_INDEX。 */
static inline int
d3d12_tile_space_subresource(const struct d3d12_tile_space *space,
                             uint32_t subresource,
                             struct d3d12_tile_subresource_tiling *out,
                             struct d3d12_texture_rules_error *err)
{
   uint32_t total_subresources;
   uint32_t mip, slice;
   const struct d3d12_tile_mip_info *m;

   if (space == NULL || out == NULL) {
      d3d12_texture_rules_reject(err, "space", 0,
                                 "space or output pointer is NULL",
                                 E_INVALIDARG);
      return 0;
   }

   total_subresources = space->mip_levels * space->array_size;
   if (subresource >= total_subresources) {
      d3d12_texture_rules_reject(err, "Subresource", subresource,
                                 "subresource index out of bounds",
                                 E_INVALIDARG);
      return 0;
   }

   mip = subresource % space->mip_levels;
   slice = subresource / space->mip_levels;
   m = &space->mips[mip];

   if (m->is_packed) {
      out->width_in_tiles = 0u;
      out->height_in_tiles = 0u;
      out->depth_in_tiles = 0u;
      out->start_tile_index_in_overall_resource = D3D12_TILE_PACKED_INDEX;
   } else {
      out->width_in_tiles = m->width_in_tiles;
      out->height_in_tiles = m->height_in_tiles;
      out->depth_in_tiles = 1u;
      out->start_tile_index_in_overall_resource =
         slice * space->tiles_per_slice + m->start_tile_in_slice;
   }
   return 1;
}

/* 内部辅助：校验单个区域坐标与尺寸，并求线性模式下的起始块号（UseBox 模式下置 0）。 */
static inline int
d3d12_tile_validate_region(const struct d3d12_tile_space *space,
                           const D3D12DDI_TILED_RESOURCE_COORDINATE *coord,
                           const D3D12DDI_TILE_REGION_SIZE *size,
                           uint32_t *out_linear_start,
                           struct d3d12_texture_rules_error *err)
{
   uint32_t total_subresources, mip, slice, start_tile;
   const struct d3d12_tile_mip_info *m;

   if (space == NULL || space->mip_levels == 0u || space->array_size == 0u) {
      d3d12_texture_rules_reject(err, "space", 0, "tile space is uninitialized",
                                 E_INVALIDARG);
      return 0;
   }
   if (coord == NULL) {
      d3d12_texture_rules_reject(err, "coord", 0,
                                 "tile region coordinate is NULL",
                                 E_INVALIDARG);
      return 0;
   }
   if (size == NULL) {
      d3d12_texture_rules_reject(err, "size", 0, "tile region size is NULL",
                                 E_INVALIDARG);
      return 0;
   }

   total_subresources = space->mip_levels * space->array_size;
   if (coord->Subresource >= total_subresources) {
      d3d12_texture_rules_reject(
         err, "Subresource", coord->Subresource,
         "subresource index exceeds resource subresource count", E_INVALIDARG);
      return 0;
   }

   /* 三维纹理未在本规则头开放，缓冲与二维纹理（含数组）的起点 Z 必须为 0。 */
   if (coord->Z != 0u) {
      d3d12_texture_rules_reject(
         err, "Z", coord->Z,
         "coordinate Z must be 0 for buffer and 2D tiled resources",
         E_INVALIDARG);
      return 0;
   }

   mip = coord->Subresource % space->mip_levels;
   slice = coord->Subresource / space->mip_levels;
   m = &space->mips[mip];

   if (size->UseBox) {
      uint64_t product = (uint64_t)size->Width * (uint64_t)size->Height *
                         (uint64_t)size->Depth;

      if (product != (uint64_t)size->NumTiles) {
         d3d12_texture_rules_reject(
            err, "NumTiles", size->NumTiles,
            "box region Width * Height * Depth does not equal NumTiles",
            E_INVALIDARG);
         return 0;
      }
      if (m->is_packed) {
         d3d12_texture_rules_reject(
            err, "UseBox", 1,
            "box region cannot target packed mip levels", E_INVALIDARG);
         return 0;
      }
      if (size->NumTiles == 0u) {
         if (out_linear_start != NULL)
            *out_linear_start = 0u;
         return 1;
      }
      if ((uint64_t)coord->X + (uint64_t)size->Width > m->width_in_tiles) {
         d3d12_texture_rules_reject(
            err, "X", (uint64_t)coord->X + size->Width,
            "box region X + Width exceeds mip WidthInTiles", E_INVALIDARG);
         return 0;
      }
      if ((uint64_t)coord->Y + (uint64_t)size->Height > m->height_in_tiles) {
         d3d12_texture_rules_reject(
            err, "Y", (uint64_t)coord->Y + size->Height,
            "box region Y + Height exceeds mip HeightInTiles", E_INVALIDARG);
         return 0;
      }
      /* 二维数组的 Depth 步进到同 mip 级的后续切片。 */
      if ((uint64_t)slice + (uint64_t)size->Depth > space->array_size) {
         d3d12_texture_rules_reject(
            err, "Depth", (uint64_t)slice + size->Depth,
            "box region slice + Depth exceeds array size", E_INVALIDARG);
         return 0;
      }
      if (out_linear_start != NULL)
         *out_linear_start = 0u;
      return 1;
   }

   if (m->is_packed) {
      /* DDI 613-622：任何指向打包级的子资源号都指向本切片打包段；Y/Z 必为 0，
       * X 为打包段内偏移。 */
      if (coord->Y != 0u) {
         d3d12_texture_rules_reject(err, "Y", coord->Y,
                                    "packed mip coordinate Y must be 0",
                                    E_INVALIDARG);
         return 0;
      }
      if (coord->X >= space->packed_tiles_per_slice) {
         d3d12_texture_rules_reject(
            err, "X", coord->X,
            "packed mip coordinate X exceeds packed tiles per slice",
            E_INVALIDARG);
         return 0;
      }
      start_tile = d3d12_tile_space_slice_packed_start(space, slice) + coord->X;
   } else {
      if (coord->X >= m->width_in_tiles) {
         d3d12_texture_rules_reject(err, "X", coord->X,
                                    "coordinate X exceeds mip WidthInTiles",
                                    E_INVALIDARG);
         return 0;
      }
      if (coord->Y >= m->height_in_tiles) {
         d3d12_texture_rules_reject(err, "Y", coord->Y,
                                    "coordinate Y exceeds mip HeightInTiles",
                                    E_INVALIDARG);
         return 0;
      }
      start_tile = slice * space->tiles_per_slice + m->start_tile_in_slice +
                   coord->Y * m->width_in_tiles + coord->X;
   }

   if (size->NumTiles > space->total_tiles - start_tile) {
      d3d12_texture_rules_reject(
         err, "NumTiles", size->NumTiles,
         "linear tile region exceeds total tiles in resource", E_INVALIDARG);
      return 0;
   }

   if (out_linear_start != NULL)
      *out_linear_start = start_tile;
   return 1;
}

/* 将一个已校验的局部下标 k（0 <= k < size->NumTiles）换算成资源全局块号。 */
static inline uint32_t
d3d12_tile_region_tile_at(const struct d3d12_tile_space *space,
                          const D3D12DDI_TILED_RESOURCE_COORDINATE *coord,
                          const D3D12DDI_TILE_REGION_SIZE *size,
                          uint32_t linear_start, uint32_t k)
{
   if (!size->UseBox)
      return linear_start + k;

   uint32_t mip = coord->Subresource % space->mip_levels;
   uint32_t slice = coord->Subresource / space->mip_levels;
   const struct d3d12_tile_mip_info *m = &space->mips[mip];
   uint32_t plane_tiles = size->Width * (uint32_t)size->Height;
   uint32_t dz = k / plane_tiles;
   uint32_t rem = k % plane_tiles;
   uint32_t dy = rem / size->Width;
   uint32_t dx = rem % size->Width;

   return (slice + dz) * space->tiles_per_slice + m->start_tile_in_slice +
          (coord->Y + dy) * m->width_in_tiles + (coord->X + dx);
}

/* 展开单个区域的全部资源块号。out_tiles 与 out_count 允许在仅查询计数时二选一留空，
 * 但 out_tiles 非空且 cap 小于块数时拒绝。 */
static inline int
d3d12_tile_expand_region(const struct d3d12_tile_space *space,
                         const D3D12DDI_TILED_RESOURCE_COORDINATE *coord,
                         const D3D12DDI_TILE_REGION_SIZE *size,
                         uint32_t *out_tiles, uint32_t cap,
                         uint32_t *out_count,
                         struct d3d12_texture_rules_error *err)
{
   uint32_t linear_start = 0u;
   uint32_t i;

   if (!d3d12_tile_validate_region(space, coord, size, &linear_start, err))
      return 0;

   if (out_tiles == NULL && cap != 0u) {
      d3d12_texture_rules_reject(err, "out_tiles", 0,
                                 "out_tiles is NULL with non-zero capacity",
                                 E_INVALIDARG);
      return 0;
   }
   if (out_tiles != NULL && cap < size->NumTiles) {
      d3d12_texture_rules_reject(
         err, "cap", cap, "output tile buffer capacity is smaller than NumTiles",
         E_INVALIDARG);
      return 0;
   }

   if (out_tiles != NULL) {
      for (i = 0u; i < size->NumTiles; i++) {
         out_tiles[i] =
            d3d12_tile_region_tile_at(space, coord, size, linear_start, i);
      }
   }

   if (out_count != NULL)
      *out_count = size->NumTiles;
   return 1;
}

/* 内部辅助：解析区域数组第 i 项的坐标与大小（按 UpdateTileMappings API 缺省规则）。 */
static inline void
d3d12_tile_resolve_region(const struct d3d12_tile_space *space,
                          uint32_t region_count,
                          const D3D12DDI_TILED_RESOURCE_COORDINATE *region_coords,
                          const D3D12DDI_TILE_REGION_SIZE *region_sizes,
                          uint32_t index,
                          D3D12DDI_TILED_RESOURCE_COORDINATE *out_coord,
                          D3D12DDI_TILE_REGION_SIZE *out_size)
{
   if (region_coords != NULL) {
      *out_coord = region_coords[index];
   } else {
      memset(out_coord, 0, sizeof(*out_coord));
   }

   if (region_sizes != NULL) {
      *out_size = region_sizes[index];
   } else if (region_count == 1u && region_coords == NULL) {
      /* 单个区域且起点、大小都为空时，覆盖整张资源的所有块。 */
      out_size->NumTiles = space->total_tiles;
      out_size->UseBox = FALSE;
      out_size->Width = 0u;
      out_size->Height = 0u;
      out_size->Depth = 0u;
   } else {
      /* 仅大小为 NULL 时每个区域默认 1 块。 */
      out_size->NumTiles = 1u;
      out_size->UseBox = FALSE;
      out_size->Width = 0u;
      out_size->Height = 0u;
      out_size->Depth = 0u;
   }
}

/* UpdateTileMappings 的块级规划：同步遍历区域数组与范围数组，校验所有标志位、
 * 空数组缺省与两边总块数相等；SKIP 不产出条目；同一块多次出现时以最后一次为准，
 * 原位去重写入 out_results。 */
static inline int
d3d12_tile_plan_update(
   const struct d3d12_tile_space *space, uint32_t region_count,
   const D3D12DDI_TILED_RESOURCE_COORDINATE *region_coords,
   const D3D12DDI_TILE_REGION_SIZE *region_sizes, uint32_t range_count,
   const D3D12DDI_TILE_RANGE_FLAGS *range_flags,
   const UINT *heap_start_offsets, const UINT *range_tile_counts,
   struct d3d12_tile_update *out_results, uint32_t cap, uint32_t *out_count,
   struct d3d12_texture_rules_error *err)
{
   uint64_t total_region_tiles = 0u;
   uint64_t total_range_tiles = 0u;
   uint32_t i;

   if (space == NULL) {
      d3d12_texture_rules_reject(err, "space", 0, "tile space is NULL",
                                 E_INVALIDARG);
      return 0;
   }
   if (region_count > 1u && region_coords == NULL) {
      d3d12_texture_rules_reject(
         err, "pResourceRegionStartCoordinates", 0,
         "is NULL when NumResourceRegions > 1", E_INVALIDARG);
      return 0;
   }

   /* 第一遍：逐个校验区域并求区域总块数。 */
   for (i = 0u; i < region_count; i++) {
      D3D12DDI_TILED_RESOURCE_COORDINATE coord;
      D3D12DDI_TILE_REGION_SIZE size;

      d3d12_tile_resolve_region(space, region_count, region_coords,
                                region_sizes, i, &coord, &size);
      if (!d3d12_tile_validate_region(space, &coord, &size, NULL, err))
         return 0;
      total_region_tiles += (uint64_t)size.NumTiles;
   }

   /* 第二遍：校验范围标志、堆偏移指针与范围块数之和。 */
   for (i = 0u; i < range_count; i++) {
      unsigned flag = range_flags != NULL ? (unsigned)range_flags[i] : 0u;
      uint32_t count;

      if (!d3d12_tile_range_flag_valid(flag, err))
         return 0;

      if (range_tile_counts != NULL) {
         count = range_tile_counts[i];
      } else if (range_count == 1u) {
         if (total_region_tiles > (uint64_t)UINT32_MAX) {
            d3d12_texture_rules_reject(
               err, "NumRanges", total_region_tiles,
               "single-range tile count exceeds UINT32_MAX", E_INVALIDARG);
            return 0;
         }
         count = (uint32_t)total_region_tiles;
      } else {
         count = 1u;
      }

      if ((flag == D3D12DDI_TILE_RANGE_FLAG_NONE ||
           flag == D3D12DDI_TILE_RANGE_FLAG_REUSE_SINGLE_TILE) &&
          count > 0u) {
         if (heap_start_offsets == NULL) {
            d3d12_texture_rules_reject(
               err, "pHeapRangeStartOffsets", 0,
               "heap start offsets array is required for mapped ranges",
               E_INVALIDARG);
            return 0;
         }
         if (flag == D3D12DDI_TILE_RANGE_FLAG_NONE) {
            uint64_t end_tile =
               (uint64_t)heap_start_offsets[i] + (uint64_t)count;
            if (end_tile > (uint64_t)UINT32_MAX + 1ull) {
               d3d12_texture_rules_reject(
                  err, "pHeapRangeStartOffsets", heap_start_offsets[i],
                  "heap tile range exceeds UINT32_MAX", E_INVALIDARG);
               return 0;
            }
         }
      }

      total_range_tiles += (uint64_t)count;
   }

   if (total_range_tiles != total_region_tiles) {
      d3d12_texture_rules_reject(
         err, "NumRanges", total_range_tiles,
         "total range tile count does not equal total region tile count",
         E_INVALIDARG);
      return 0;
   }

   if (total_region_tiles == 0u) {
      if (out_count != NULL)
         *out_count = 0u;
      return 1;
   }

   /* 第三遍：双指针同步展开并按“同块最后一次为准”合并写进 out_results。 */
   {
      uint32_t reg_idx = 0u, reg_pos = 0u, reg_linear = 0u;
      uint32_t rng_idx = 0u, rng_pos = 0u, rng_cnt = 0u;
      unsigned rng_flag = 0u;
      uint32_t rng_heap = 0u;
      D3D12DDI_TILED_RESOURCE_COORDINATE cur_coord = { 0 };
      D3D12DDI_TILE_REGION_SIZE cur_size = { 0 };
      uint32_t emitted = 0u;

      /* 找到第一个非空区域。 */
      while (reg_idx < region_count) {
         d3d12_tile_resolve_region(space, region_count, region_coords,
                                   region_sizes, reg_idx, &cur_coord,
                                   &cur_size);
         if (cur_size.NumTiles > 0u) {
            d3d12_tile_validate_region(space, &cur_coord, &cur_size,
                                       &reg_linear, NULL);
            break;
         }
         reg_idx++;
      }

      while (rng_idx < range_count) {
         uint32_t c = range_tile_counts != NULL ?
            range_tile_counts[rng_idx] :
            (range_count == 1u ? (uint32_t)total_region_tiles : 1u);
         if (c > 0u) {
            rng_cnt = c;
            rng_flag =
               range_flags != NULL ? (unsigned)range_flags[rng_idx] : 0u;
            rng_heap =
               heap_start_offsets != NULL ? heap_start_offsets[rng_idx] : 0u;
            break;
         }
         rng_idx++;
      }

      for (uint64_t step = 0u; step < total_region_tiles; step++) {
         uint32_t res_tile = d3d12_tile_region_tile_at(
            space, &cur_coord, &cur_size, reg_linear, reg_pos);

         if (rng_flag != D3D12DDI_TILE_RANGE_FLAG_SKIP) {
            bool is_mapped = (rng_flag != D3D12DDI_TILE_RANGE_FLAG_NULL);
            uint32_t heap_tile = 0u;
            bool found = false;

            if (rng_flag == D3D12DDI_TILE_RANGE_FLAG_NONE)
               heap_tile = rng_heap + rng_pos;
            else if (rng_flag == D3D12DDI_TILE_RANGE_FLAG_REUSE_SINGLE_TILE)
               heap_tile = rng_heap;

            /* 多区域才可能出现重复块号；原位查找并覆盖，保证最后一次生效。 */
            if (region_count > 1u && out_results != NULL) {
               for (uint32_t j = 0u; j < emitted; j++) {
                  if (out_results[j].resource_tile == res_tile) {
                     out_results[j].heap_tile = heap_tile;
                     out_results[j].mapped = is_mapped;
                     found = true;
                     break;
                  }
               }
            }

            if (!found) {
               if (out_results == NULL || emitted >= cap) {
                  d3d12_texture_rules_reject(
                     err, "cap", cap,
                     "output update array capacity is smaller than emitted "
                     "tile updates",
                     E_INVALIDARG);
                  return 0;
               }
               out_results[emitted].resource_tile = res_tile;
               out_results[emitted].heap_tile = heap_tile;
               out_results[emitted].mapped = is_mapped;
               emitted++;
            }
         }

         reg_pos++;
         if (reg_pos >= cur_size.NumTiles) {
            reg_pos = 0u;
            reg_idx++;
            while (reg_idx < region_count) {
               d3d12_tile_resolve_region(space, region_count, region_coords,
                                         region_sizes, reg_idx, &cur_coord,
                                         &cur_size);
               if (cur_size.NumTiles > 0u) {
                  d3d12_tile_validate_region(space, &cur_coord, &cur_size,
                                             &reg_linear, NULL);
                  break;
               }
               reg_idx++;
            }
         }

         rng_pos++;
         if (rng_pos >= rng_cnt) {
            rng_pos = 0u;
            rng_idx++;
            while (rng_idx < range_count) {
               uint32_t c = range_tile_counts != NULL ?
                  range_tile_counts[rng_idx] :
                  (range_count == 1u ? (uint32_t)total_region_tiles : 1u);
               if (c > 0u) {
                  rng_cnt = c;
                  rng_flag =
                     range_flags != NULL ? (unsigned)range_flags[rng_idx] : 0u;
                  rng_heap = heap_start_offsets != NULL ?
                     heap_start_offsets[rng_idx] : 0u;
                  break;
               }
               rng_idx++;
            }
         }
      }

      if (out_count != NULL)
         *out_count = emitted;
   }

   return 1;
}

/* 打包段整体映射校验（支持先基于已有表和本次更新列表叠算之后再判）：
 * 每个切片的打包段要么 0 块映射，要么全部 packed_tiles_per_slice 块映射，中间值拒绝。 */
static inline int
d3d12_tile_check_packed_after_updates(const struct d3d12_tile_space *space,
                                      const bool *current_mapped, bool clearing,
                                      const struct d3d12_tile_update *updates,
                                      uint32_t update_count,
                                      struct d3d12_texture_rules_error *err)
{
   uint32_t slice;

   if (space == NULL) {
      d3d12_texture_rules_reject(err, "space", 0, "tile space is NULL",
                                 E_INVALIDARG);
      return 0;
   }
   if (space->num_packed_mips == 0u || space->packed_tiles_per_slice == 0u)
      return 1;

   if (current_mapped == NULL && !clearing && update_count == 0u) {
      d3d12_texture_rules_reject(err, "table", 0,
                                 "tile mapping state array is NULL",
                                 E_INVALIDARG);
      return 0;
   }

   for (slice = 0u; slice < space->array_size; slice++) {
      uint32_t base = d3d12_tile_space_slice_packed_start(space, slice);
      uint32_t mapped = 0u;
      uint32_t p;

      for (p = 0u; p < space->packed_tiles_per_slice; p++) {
         uint32_t tile = base + p;
         bool is_mapped =
            (clearing || current_mapped == NULL) ? false : current_mapped[tile];

         if (updates != NULL && update_count > 0u) {
            for (uint32_t k = update_count; k > 0u; k--) {
               if (updates[k - 1u].resource_tile == tile) {
                  is_mapped = updates[k - 1u].mapped;
                  break;
               }
            }
         }
         if (is_mapped)
            mapped++;
      }

      if (mapped != 0u && mapped != space->packed_tiles_per_slice) {
         d3d12_texture_rules_reject(
            err, "packed_tiles", mapped,
            "packed mip tiles in a slice must be either all mapped or all "
            "unmapped",
            E_INVALIDARG);
         return 0;
      }
   }

   return 1;
}

/* 打包段整体映射校验的直接状态版：给定当前每块是否已映射的布尔表。 */
static inline int
d3d12_tile_check_packed(const struct d3d12_tile_space *space,
                        const bool *mapped_tiles,
                        struct d3d12_texture_rules_error *err)
{
   return d3d12_tile_check_packed_after_updates(space, mapped_tiles, false,
                                                NULL, 0u, err);
}

/* CopyTiles 每块拷贝计划：
 *   - BufferStartOffsetInBytes 必须是 65536 的整数倍；
 *   - 打包块（含从打包级起始及线性区域跨入打包段）一律拒绝；
 *   - 每块给出子资源、右下缘裁剪到 mip 尺寸的像素/字节范围、缓冲偏移与整块行距。 */
static inline int
d3d12_tile_copy_plan(const struct d3d12_tile_space *space,
                     const D3D12DDI_TILED_RESOURCE_COORDINATE *coord,
                     const D3D12DDI_TILE_REGION_SIZE *size,
                     uint64_t buffer_start_offset,
                     struct d3d12_tile_copy_item *out_items, uint32_t cap,
                     uint32_t *out_count,
                     struct d3d12_texture_rules_error *err)
{
   uint32_t linear_start = 0u;
   uint32_t i;

   if (space == NULL || coord == NULL || size == NULL) {
      d3d12_texture_rules_reject(err, "space", 0,
                                 "tile copy arguments contain NULL pointer",
                                 E_INVALIDARG);
      return 0;
   }

   if ((buffer_start_offset % D3D12_TILE_SIZE_BYTES) != 0u) {
      d3d12_texture_rules_reject(
         err, "BufferStartOffsetInBytes", buffer_start_offset,
         "BufferStartOffsetInBytes must be a multiple of 65536", E_INVALIDARG);
      return 0;
   }

   if (!d3d12_tile_validate_region(space, coord, size, &linear_start, err))
      return 0;

   /* UseBox == FALSE 时起点落在打包级也要在 NumTiles == 0 时同样拒绝。 */
   {
      uint32_t start_mip = coord->Subresource % space->mip_levels;

      if (space->mips[start_mip].is_packed) {
         d3d12_texture_rules_reject(err, "Subresource", coord->Subresource,
                                    "CopyTiles cannot access packed mip tiles",
                                    E_INVALIDARG);
         return 0;
      }
   }

   if (size->NumTiles == 0u) {
      if (out_count != NULL)
         *out_count = 0u;
      return 1;
   }

   if (out_items == NULL || cap < size->NumTiles) {
      d3d12_texture_rules_reject(
         err, "cap", cap,
         "output copy item array capacity is smaller than NumTiles",
         E_INVALIDARG);
      return 0;
   }

   /* 先检查全部涉及的块（防止线性能跨越到切片末端的打包段）。 */
   for (i = 0u; i < size->NumTiles; i++) {
      uint32_t tile =
         d3d12_tile_region_tile_at(space, coord, size, linear_start, i);
      uint32_t tile_slice = tile / space->tiles_per_slice;
      uint32_t off_in_slice = tile % space->tiles_per_slice;
      struct d3d12_tile_copy_item *item = &out_items[i];
      uint64_t byte_delta = (uint64_t)i * D3D12_TILE_SIZE_BYTES;

      if (off_in_slice >= space->standard_tiles_per_slice) {
         d3d12_texture_rules_reject(
            err, "NumTiles", size->NumTiles,
            "CopyTiles region reaches packed mip tiles", E_INVALIDARG);
         return 0;
      }
      if (buffer_start_offset > UINT64_MAX - byte_delta) {
         d3d12_texture_rules_reject(
            err, "BufferStartOffsetInBytes", buffer_start_offset,
            "buffer copy offset overflows UINT64_MAX", E_INVALIDARG);
         return 0;
      }

      item->resource_tile = tile;
      item->buffer_offset = buffer_start_offset + byte_delta;

      if (space->shape.is_buffer) {
         uint64_t byte_start = (uint64_t)tile * D3D12_TILE_SIZE_BYTES;
         uint64_t rem = space->width - byte_start;
         uint32_t valid = (rem >= D3D12_TILE_SIZE_BYTES) ?
                             D3D12_TILE_SIZE_BYTES : (uint32_t)rem;

         item->subresource = 0u;
         item->x = byte_start <= (uint64_t)UINT32_MAX ? (uint32_t)byte_start : 0u;
         item->y = 0u;
         item->z = 0u;
         item->width = valid;
         item->height = 1u;
         item->depth = 1u;
         item->resource_byte_offset = byte_start;
         item->buffer_row_pitch = valid;
         item->rows = 1u;
         item->valid_bytes = valid;
      } else {
         uint32_t mip_idx = 0u;
         uint32_t m;

         for (m = 0u; m < space->num_standard_mips; m++) {
            uint32_t ms = space->mips[m].start_tile_in_slice;
            uint32_t mc = space->mips[m].num_tiles;
            if (off_in_slice >= ms && off_in_slice < ms + mc) {
               mip_idx = m;
               break;
            }
         }

         const struct d3d12_tile_mip_info *mi = &space->mips[mip_idx];
         uint32_t rel = off_in_slice - mi->start_tile_in_slice;
         uint32_t tx = rel % mi->width_in_tiles;
         uint32_t ty = rel / mi->width_in_tiles;
         uint32_t px = tx * space->shape.width;
         uint32_t py = ty * space->shape.height;
         uint32_t rem_w = mi->width_texels - px;
         uint32_t rem_h = mi->height_texels - py;
         uint32_t pw = rem_w < space->shape.width ? rem_w : space->shape.width;
         uint32_t ph = rem_h < space->shape.height ? rem_h : space->shape.height;
         uint32_t tile_blocks_x = space->shape.width / space->shape.block_width;
         uint32_t row_pitch =
            tile_blocks_x * space->shape.texel_bytes * space->shape.samples;
         uint32_t valid_blocks_x =
            (pw + space->shape.block_width - 1u) / space->shape.block_width;
         uint32_t rows =
            (ph + space->shape.block_height - 1u) / space->shape.block_height;
         uint32_t valid_row_bytes =
            valid_blocks_x * space->shape.texel_bytes * space->shape.samples;

         item->subresource = tile_slice * space->mip_levels + mip_idx;
         item->x = px;
         item->y = py;
         item->z = 0u;
         item->width = pw;
         item->height = ph;
         item->depth = 1u;
         item->resource_byte_offset = 0u;
         item->buffer_row_pitch = row_pitch;
         item->rows = rows;
         item->valid_bytes =
            rows == 0u ? 0u : (rows - 1u) * row_pitch + valid_row_bytes;
      }
   }

   if (out_count != NULL)
      *out_count = size->NumTiles;
   return 1;
}

/* ---- 层级判定 --------------------------------------------------------------
 *
 * 1006 的 TiledResourcesTier 与保留资源各条路径（建资源、TILED 格式位、零页清零）
 * 用同一个判定。判定只看输入，输入由调用方按本驱动编进的代码与后端的报告给出
 * （适配器一侧见 d3d12_caps.c 的 d3d12_caps_tiled_tier_inputs，设备一侧见
 * d3d12_reserved.c）。
 *
 * 层级 1 的条件：
 *   1. 四个块入口（pfnGetMipPacking、pfnUpdateTileMappings、pfnCopyTileMappings、
 *      pfnCopyTiles）都已装表；
 *   2. 后端交回了稀疏特性报告，且报 sparseBinding、sparseResidencyBuffer、
 *      sparseResidencyImage2D 与 residencyStandard2DBlockShape。
 *   sparseResidencyAliased 不作条件：PanVK 报假（上游议题 237，打开后 CTS 失败，
 *   失败的用例未知），而 D3D12 的重复映射以开发板上的块映射与重复映射用例为准。
 * 层级 2 的条件（层级 1 之外，按下面的次序取第一条不满足的写原因）：
 *   1. 原始与结构化缓冲的带状态读可以译出（翻译库对 SSBO 与缓冲设备地址都没有
 *      稀疏反馈，dxil-spirv 的 opcodes/dxil/dxil_buffer.cpp 写 "Cannot use SSBOs
 *      and sparse feedback" 与 "Cannot use BDA and sparse feedback"）；层级 2 要求
 *      所有资源类型的带状态读都可用；
 *   2. 驻留表、视图辅助数组里的驻留表地址与零页清零已编进驱动；
 *   3. 带状态返回的读与逐采样钳制的着色器降级已编进驱动；
 *   4. 后端报 filterMinmaxSingleComponentFormats（归约过滤）；
 *   5. mip 尾规则表（d3d12_tile_tier_mip_cases）每一项，后端的 mip 尾起点不早于
 *      层级 2 的打包起点（第一个有一维小于块尺寸的级）；
 *   6. 报出的功能等级不低于 11_1（规范 5.9.7.2 "Hardware at Feature Level 11.1
 *      minimum"；运行时在 11_0 设备上把驱动答的层级 2 改为 1）。
 * 开关 RK_D3D12_TILED_TIER 只向下截断：回答 = min(判定的层级, 开关)。 */

/* mip 尾规则表的项数。 */
#define D3D12_TILE_TIER_MIP_CASES 8u

/* 开关不截断时的上限（未设或取 "3"）。层级 3 不报，见 1006 的原因行。 */
#define D3D12_TILE_TIER_NO_CAP 3u

/* mip 尾规则表的一项：一张全级二维纹理。 */
struct d3d12_tile_tier_mip_case {
   const char *name;
   DXGI_FORMAT format;
   uint32_t width;
   uint32_t height;
   unsigned mips;
};

/* mip 尾规则表：块号空间期望值的五张纹理 A～E（32、32、BC1、64、8 位每像素），
 * 另加 300x200、640x480、1000x1000 三张 R8G8B8A8_UNORM 全级纹理（宽高不是块尺寸
 * 整数倍、层级 1 与层级 2 的打包起点不同的情形）。"B" 与 "300x200" 两项取值
 * 相同，有意各留一项：前五项与后三项各自对应一组来源（块号空间的五张期望纹理、
 * 三张非块整数倍纹理），每组都完整列出；同一纹理判两次，结论相同。 */
static inline const struct d3d12_tile_tier_mip_case *
d3d12_tile_tier_mip_cases(void)
{
   static const struct d3d12_tile_tier_mip_case cases[D3D12_TILE_TIER_MIP_CASES] = {
      { "A", DXGI_FORMAT_R8G8B8A8_UNORM, 1024u, 1024u, 11u },
      { "B", DXGI_FORMAT_R8G8B8A8_UNORM, 300u, 200u, 9u },
      { "C", DXGI_FORMAT_BC1_UNORM, 2048u, 2048u, 12u },
      { "D", DXGI_FORMAT_R16G16B16A16_FLOAT, 512u, 256u, 10u },
      { "E", DXGI_FORMAT_R8_UNORM, 4096u, 4096u, 13u },
      { "300x200", DXGI_FORMAT_R8G8B8A8_UNORM, 300u, 200u, 9u },
      { "640x480", DXGI_FORMAT_R8G8B8A8_UNORM, 640u, 480u, 10u },
      { "1000x1000", DXGI_FORMAT_R8G8B8A8_UNORM, 1000u, 1000u, 10u },
   };

   return cases;
}

/* 后端对 mip 尾规则表一项交回的 mip 尾起点。known 为假表示没有读数；upper_bound
 * 为真表示 first_lod 只是上界（真实起点不晚于它）。 */
struct d3d12_tile_tier_mip_tail {
   bool known;
   bool upper_bound;
   unsigned first_lod;
};

/* 一个 GPU 架构上 PanVK 报告的稀疏特性。PanVK 在适配器打开时还没有物理设备，
 * 适配器一侧按架构号取这一份（panvk_vX_physical_device.c 的特性与属性表）；
 * 设备一侧以后端表 sparse_features 的报告为准。 */
struct d3d12_tile_sparse_report {
   bool sparse_binding;
   bool sparse_residency_buffer;
   bool sparse_residency_image_2d;
   bool residency_standard_2d_block_shape;
   bool residency_aligned_mip_size;
   bool filter_minmax_single_component_formats;
};

/* 按架构号取 PanVK 的稀疏特性报告。rk_vk_sparse 是 PanVK 的开关 RK_VK_SPARSE
 * 的原文（未设为 NULL）。架构 10、12、13 之外回假（本前端只编这三个架构的表）。
 * PanVK 在 Windows 上报稀疏三项的条件（panvk_sparse_ops.h 的
 * panvk_sparse_ops_report）：架构不小于 10、RK_VK_SPARSE 不是 "0"、kmod 传输层有
 * GPU 虚拟地址预留入口。D3D12 回调传输的预留经运行时的
 * pfnReserveGpuVirtualAddressCb，这一条按满足取；设备一侧的报告不同时由设备一侧
 * 写原因并取小。residencyAlignedMipSize 各架构都报真（宽高不是块形状整数倍的级
 * 放进 mip 尾），归约过滤从架构 10 起报真。 */
static inline bool
d3d12_tile_sparse_report_for_arch(unsigned arch, const char *rk_vk_sparse,
                                  struct d3d12_tile_sparse_report *out)
{
   bool sparse;

   memset(out, 0, sizeof(*out));
   if (arch != 10u && arch != 12u && arch != 13u)
      return false;
   sparse = rk_vk_sparse == NULL || strcmp(rk_vk_sparse, "0") != 0;
   out->sparse_binding = sparse;
   out->sparse_residency_buffer = sparse;
   out->sparse_residency_image_2d = sparse;
   out->residency_standard_2d_block_shape = true;
   out->residency_aligned_mip_size = true;
   out->filter_minmax_single_component_formats = true;
   return true;
}

/* 判定的输入。 */
struct d3d12_tile_tier_inputs {
   /* 层级 1 */
   bool entries;
   bool features_known;
   bool sparse_binding;
   bool sparse_residency_buffer;
   bool sparse_residency_image_2d;
   bool residency_standard_2d_block_shape;
   /* 层级 2 */
   bool buffer_feedback;
   bool residency_table;
   bool shader_lowering;
   bool filter_minmax;
   struct d3d12_tile_tier_mip_tail mip_tails[D3D12_TILE_TIER_MIP_CASES];
   bool level_11_1;
   /* 开关的上限：0、1、2，或 D3D12_TILE_TIER_NO_CAP。 */
   unsigned switch_cap;
};

/* 判定的各条条件（不满足时记下的那一条）。 */
enum d3d12_tile_tier_cond {
   D3D12_TILE_TIER_MET = 0,
   D3D12_TILE_TIER_NO_ENTRIES,
   D3D12_TILE_TIER_NO_FEATURES,
   D3D12_TILE_TIER_NO_SPARSE_BINDING,
   D3D12_TILE_TIER_NO_SPARSE_BUFFER,
   D3D12_TILE_TIER_NO_SPARSE_IMAGE_2D,
   D3D12_TILE_TIER_NO_STANDARD_2D,
   D3D12_TILE_TIER_NO_TIER1,
   D3D12_TILE_TIER_NO_BUFFER_FEEDBACK,
   D3D12_TILE_TIER_NO_RESIDENCY_TABLE,
   D3D12_TILE_TIER_NO_SHADER_LOWERING,
   D3D12_TILE_TIER_NO_FILTER_MINMAX,
   D3D12_TILE_TIER_MIP_TAIL_EARLY,
   D3D12_TILE_TIER_MIP_TAIL_UNKNOWN,
   D3D12_TILE_TIER_LEVEL_BELOW_11_1,
   D3D12_TILE_TIER_COND_COUNT
};

/* 判定的结果。tier2_mask 按 1u << cond 记层级 2 全部不满足的条件；mip_case 是
 * 第一个不满足的规则表项下标（没有时为 -1），mip_tail_lod、mip_tail_bound 与
 * mip_rule_lod 是该项的后端起点、起点是否只是上界与层级 2 的打包起点。 */
struct d3d12_tile_tier_result {
   unsigned judged;
   unsigned reported;
   enum d3d12_tile_tier_cond tier1_unmet;
   enum d3d12_tile_tier_cond tier2_unmet;
   uint32_t tier2_mask;
   int mip_case;
   unsigned mip_tail_lod;
   bool mip_tail_bound;
   unsigned mip_rule_lod;
};

/* 条件的短名（原因行里列出全部不满足的条件时用）。 */
static inline const char *
d3d12_tile_tier_cond_name(enum d3d12_tile_tier_cond cond)
{
   switch (cond) {
   case D3D12_TILE_TIER_MET: return "none";
   case D3D12_TILE_TIER_NO_ENTRIES: return "entries";
   case D3D12_TILE_TIER_NO_FEATURES: return "sparse_features";
   case D3D12_TILE_TIER_NO_SPARSE_BINDING: return "sparseBinding";
   case D3D12_TILE_TIER_NO_SPARSE_BUFFER: return "sparseResidencyBuffer";
   case D3D12_TILE_TIER_NO_SPARSE_IMAGE_2D: return "sparseResidencyImage2D";
   case D3D12_TILE_TIER_NO_STANDARD_2D: return "residencyStandard2DBlockShape";
   case D3D12_TILE_TIER_NO_TIER1: return "tier1";
   case D3D12_TILE_TIER_NO_BUFFER_FEEDBACK: return "buffer_feedback";
   case D3D12_TILE_TIER_NO_RESIDENCY_TABLE: return "residency_table";
   case D3D12_TILE_TIER_NO_SHADER_LOWERING: return "shader_lowering";
   case D3D12_TILE_TIER_NO_FILTER_MINMAX:
      return "filterMinmaxSingleComponentFormats";
   case D3D12_TILE_TIER_MIP_TAIL_EARLY: return "mip_tail";
   case D3D12_TILE_TIER_MIP_TAIL_UNKNOWN: return "mip_tail_unknown";
   case D3D12_TILE_TIER_LEVEL_BELOW_11_1: return "feature_level";
   default: return "unknown";
   }
}

/* 条件不满足时原因行里的一句（英文，经 ssh 传回）。 */
static inline const char *
d3d12_tile_tier_cond_text(enum d3d12_tile_tier_cond cond)
{
   switch (cond) {
   case D3D12_TILE_TIER_MET:
      return "met";
   case D3D12_TILE_TIER_NO_ENTRIES:
      return "the tile entries are not all in the DDI tables (pfnGetMipPacking, "
             "pfnUpdateTileMappings, pfnCopyTileMappings, pfnCopyTiles)";
   case D3D12_TILE_TIER_NO_FEATURES:
      return "the sparse feature report of the backend is not available";
   case D3D12_TILE_TIER_NO_SPARSE_BINDING:
      return "the backend does not report sparseBinding";
   case D3D12_TILE_TIER_NO_SPARSE_BUFFER:
      return "the backend does not report sparseResidencyBuffer";
   case D3D12_TILE_TIER_NO_SPARSE_IMAGE_2D:
      return "the backend does not report sparseResidencyImage2D";
   case D3D12_TILE_TIER_NO_STANDARD_2D:
      return "the backend does not report residencyStandard2DBlockShape";
   case D3D12_TILE_TIER_NO_TIER1:
      return "tier 1 is not met";
   case D3D12_TILE_TIER_NO_BUFFER_FEEDBACK:
      return "status-returning loads from raw and structured buffers cannot be "
             "translated: they map to SSBOs (descriptor heap) or buffer device "
             "addresses (root descriptors), and dxil-spirv has no sparse "
             "feedback for either";
   case D3D12_TILE_TIER_NO_RESIDENCY_TABLE:
      return "the residency table and the zero page clear are not built in";
   case D3D12_TILE_TIER_NO_SHADER_LOWERING:
      return "the shader lowering of status-returning loads and per-sample LOD "
             "clamps is not built in (SparseResidency and MinLod are rejected "
             "at shader compile time)";
   case D3D12_TILE_TIER_NO_FILTER_MINMAX:
      return "the backend does not report filterMinmaxSingleComponentFormats "
             "(min/max reduction filtering)";
   case D3D12_TILE_TIER_MIP_TAIL_EARLY:
      return "the backend mip tail starts before the tier 2 packed mip start";
   case D3D12_TILE_TIER_MIP_TAIL_UNKNOWN:
      return "the backend mip tail start is not known, the tier 2 packed mip "
             "start cannot be checked";
   case D3D12_TILE_TIER_LEVEL_BELOW_11_1:
      return "the reported feature level is below 11_1 (tier 2 needs feature "
             "level 11_1; the runtime answers tier 1 for tier 2 on an 11_0 "
             "device)";
   default:
      return "unknown condition";
   }
}

/* 开关 RK_D3D12_TILED_TIER 的原文换成上限：未设与 "3" 为 D3D12_TILE_TIER_NO_CAP，
 * "0"、"1"、"2" 为对应的上限；其余取值 *known 置假，按 0 截断（取值不认识时
 * 关掉平铺资源，不按猜测的取值回答）。 */
static inline unsigned
d3d12_tile_tier_switch_cap(const char *text, bool *known)
{
   *known = true;
   if (text == NULL || strcmp(text, "3") == 0)
      return D3D12_TILE_TIER_NO_CAP;
   if (strcmp(text, "0") == 0)
      return 0u;
   if (strcmp(text, "1") == 0)
      return 1u;
   if (strcmp(text, "2") == 0)
      return 2u;
   *known = false;
   return 0u;
}

/* 后端报 residencyAlignedMipSize 时 mip 尾起点的上界：宽高不是块形状整数倍的第一
 * 级（即层级 1 的打包起点）及其后各级都进 mip 尾，真实起点不晚于它。PanVK 稀疏
 * 驻留图像的 64 KiB 交错布局下每级都能按块绑定，这一上界就是真实起点。aligned
 * 为假时没有上界，各项记为未知。 */
static inline void
d3d12_tile_tier_mip_tail_bounds(bool aligned,
                                struct d3d12_tile_tier_mip_tail *tails)
{
   const struct d3d12_tile_tier_mip_case *cases = d3d12_tile_tier_mip_cases();
   unsigned i;

   for (i = 0u; i < D3D12_TILE_TIER_MIP_CASES; i++) {
      struct d3d12_tile_shape_info shape;

      memset(&tails[i], 0, sizeof(tails[i]));
      if (!aligned ||
          !d3d12_tile_shape(cases[i].format, 1u, D3D12DDI_RT_TEXTURE2D, &shape,
                            NULL))
         continue;
      tails[i].known = true;
      tails[i].upper_bound = true;
      tails[i].first_lod = d3d12_tile_first_packed(
         cases[i].width, cases[i].height, cases[i].mips, &shape,
         D3D12DDI_TILED_RESOURCES_TIER_1);
   }
}

/* 判定。层级 1 取第一条不满足的条件；层级 2 记全部不满足的条件，tier2_unmet 取
 * 次序最前的一条。mip 尾一项：起点早于层级 2 的打包起点为 MIP_TAIL_EARLY；没有
 * 读数、或只有上界且上界不早于打包起点（真实起点仍可能更早）为
 * MIP_TAIL_UNKNOWN。 */
static inline void
d3d12_tile_tier_verdict(const struct d3d12_tile_tier_inputs *in,
                        struct d3d12_tile_tier_result *out)
{
   const struct d3d12_tile_tier_mip_case *cases = d3d12_tile_tier_mip_cases();
   enum d3d12_tile_tier_cond t1 = D3D12_TILE_TIER_MET;
   enum d3d12_tile_tier_cond mip_cond = D3D12_TILE_TIER_MET;
   uint32_t mask = 0u;
   unsigned i;

   memset(out, 0, sizeof(*out));
   out->mip_case = -1;

   if (!in->entries)
      t1 = D3D12_TILE_TIER_NO_ENTRIES;
   else if (!in->features_known)
      t1 = D3D12_TILE_TIER_NO_FEATURES;
   else if (!in->sparse_binding)
      t1 = D3D12_TILE_TIER_NO_SPARSE_BINDING;
   else if (!in->sparse_residency_buffer)
      t1 = D3D12_TILE_TIER_NO_SPARSE_BUFFER;
   else if (!in->sparse_residency_image_2d)
      t1 = D3D12_TILE_TIER_NO_SPARSE_IMAGE_2D;
   else if (!in->residency_standard_2d_block_shape)
      t1 = D3D12_TILE_TIER_NO_STANDARD_2D;
   out->tier1_unmet = t1;

   if (t1 != D3D12_TILE_TIER_MET)
      mask |= 1u << D3D12_TILE_TIER_NO_TIER1;
   if (!in->buffer_feedback)
      mask |= 1u << D3D12_TILE_TIER_NO_BUFFER_FEEDBACK;
   if (!in->residency_table)
      mask |= 1u << D3D12_TILE_TIER_NO_RESIDENCY_TABLE;
   if (!in->shader_lowering)
      mask |= 1u << D3D12_TILE_TIER_NO_SHADER_LOWERING;
   if (!in->filter_minmax)
      mask |= 1u << D3D12_TILE_TIER_NO_FILTER_MINMAX;

   for (i = 0u; i < D3D12_TILE_TIER_MIP_CASES; i++) {
      const struct d3d12_tile_tier_mip_tail *tail = &in->mip_tails[i];
      struct d3d12_tile_shape_info shape;
      enum d3d12_tile_tier_cond c = D3D12_TILE_TIER_MET;
      unsigned rule = 0u;

      if (!d3d12_tile_shape(cases[i].format, 1u, D3D12DDI_RT_TEXTURE2D, &shape,
                            NULL)) {
         c = D3D12_TILE_TIER_MIP_TAIL_UNKNOWN;
      } else {
         rule = d3d12_tile_first_packed(cases[i].width, cases[i].height,
                                        cases[i].mips, &shape,
                                        D3D12DDI_TILED_RESOURCES_TIER_2);
         if (!tail->known)
            c = D3D12_TILE_TIER_MIP_TAIL_UNKNOWN;
         else if (tail->first_lod < rule)
            c = D3D12_TILE_TIER_MIP_TAIL_EARLY;
         else if (tail->upper_bound)
            c = D3D12_TILE_TIER_MIP_TAIL_UNKNOWN;
      }
      if (c == D3D12_TILE_TIER_MET)
         continue;
      mask |= 1u << c;
      /* 记第一个起点确实早于打包起点的项；都没有时记第一个不能核对的项。 */
      if (mip_cond != D3D12_TILE_TIER_MIP_TAIL_EARLY &&
          (out->mip_case < 0 || c == D3D12_TILE_TIER_MIP_TAIL_EARLY)) {
         mip_cond = c;
         out->mip_case = (int)i;
         out->mip_tail_lod = tail->known ? tail->first_lod : 0u;
         out->mip_tail_bound = tail->known && tail->upper_bound;
         out->mip_rule_lod = rule;
      }
   }
   if (!in->level_11_1)
      mask |= 1u << D3D12_TILE_TIER_LEVEL_BELOW_11_1;

   out->tier2_mask = mask;
   out->tier2_unmet = D3D12_TILE_TIER_MET;
   for (i = (unsigned)D3D12_TILE_TIER_NO_TIER1;
        i < (unsigned)D3D12_TILE_TIER_COND_COUNT; i++) {
      if ((mask & (1u << i)) != 0u) {
         out->tier2_unmet = (enum d3d12_tile_tier_cond)i;
         break;
      }
   }

   out->judged = t1 != D3D12_TILE_TIER_MET ? 0u : (mask != 0u ? 1u : 2u);
   out->reported =
      out->judged < in->switch_cap ? out->judged : in->switch_cap;
}

/* 适配器一侧的判定输入（定义在 d3d12_caps.c，不是纯函数）：四个块入口按装表
 * 函数填一份表核对；驻留表与着色器降级按本驱动编进的代码；缓冲的带状态读按
 * 描述符的映射；稀疏特性、mip 尾上界与归约过滤按 sw->hw 的架构号取 PanVK 的
 * 表值；功能等级取 sw->level；开关读 RK_D3D12_TILED_TIER。sw 为空（没有适配器）
 * 时稀疏特性、mip 尾与功能等级都按未知，调用方按自己的后端报告补稀疏特性。
 * 不写日志（开关取值不认识的原因行由 1006 的回答写）。 */
struct d3d12_caps_switch_state;
void
d3d12_caps_tiled_tier_inputs(const struct d3d12_caps_switch_state *sw,
                             struct d3d12_tile_tier_inputs *out);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_TILE_RULES_H */
