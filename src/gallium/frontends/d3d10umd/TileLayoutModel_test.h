/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * TileLayoutModel_test.h --
 *    单测用的 panfrost U 形交错布局模型（TileLayout_test.cpp 与
 *    TileMapping_test.cpp 共用，产品代码不包含本头）。
 *
 *    产品代码的块到地址段按 panfrost 建立后经 resource_get_param 给出的实际
 *    布局（TiledImageLayout）分段。单测没有 panfrost，这里按 panfrost 的排布
 *    规则算出同一组参数（U 形交错、row_align_B = 4096、array_align_B =
 *    64 KiB、不用 CRC）下 resource_get_param 会回答的 OFFSET、STRIDE 与
 *    LAYER_STRIDE，以及 panfrost_resource_gpu_va_sample_stride 会回答的采样
 *    平面步长，再经产品的 TiledMipLayoutFromParams 换算，作为期望值的来源。
 *    产品代码不按这组公式估字节数，下面的 UinterleavedSliceBytes 与
 *    PackedMipBytesFor 只在单测里用作对照：
 *      - 一级的微块行距 = 微块字节数 × 一行的微块数，向上取整到 4096；
 *        STRIDE = 微块行距 ÷ 微块高；该级字节数 = 行距 × 微块行数，向上取整
 *        到 64，再乘采样数 [参考: src/panfrost/lib/pan_mod.c]；
 *      - 各级起点逐级累加，起点按 64 字节对齐（pan_image_slice_align）；层距 =
 *        整条链向上取整到 64，再按 64 KiB 取整
 *        [参考: src/panfrost/lib/pan_layout.c]。
 *
 *    下面的 Model* 包装保持旧单测的调用形状：先按模型建 TiledImageLayout，再
 *    调产品的分段函数，旧的期望值原样核对。
 * 文档：D11-OPT-TMAP
 */

#ifndef D3D10UMD_TILE_LAYOUT_MODEL_TEST_H
#define D3D10UMD_TILE_LAYOUT_MODEL_TEST_H

#include "TileLayout.h"

namespace d3d10umd_tile_model {

using namespace d3d10umd_tile;

/* 一级的微块行距。格式表外或宽度为 0 时返回 0。 */
inline uint64_t
ModelRowStride(TileFormat format, uint32_t width)
{
   UinterleavedMicrotile microtile;

   if (width == 0 || !UinterleavedMicrotileFor(format, &microtile))
      return 0;
   const uint64_t per_row =
      ((uint64_t)width + microtile.width_px - 1) / microtile.width_px;
   return AlignUp(microtile.bytes * per_row, 4096);
}

/* 一级的一个采样平面的字节数（panfrost 的 surface_stride_B）。 */
inline uint64_t
ModelSampleStride(TileFormat format, uint32_t width, uint32_t height)
{
   UinterleavedMicrotile microtile;

   if (height == 0 || !UinterleavedMicrotileFor(format, &microtile))
      return 0;
   const uint64_t rows =
      ((uint64_t)height + microtile.height_px - 1) / microtile.height_px;
   return AlignUp(ModelRowStride(format, width) * rows, 64);
}

/* 一级的字节数（含全部采样平面）。 */
inline uint64_t
ModelLevelBytes(TileFormat format, uint32_t width, uint32_t height,
                uint32_t samples)
{
   return ModelSampleStride(format, width, height) * samples;
}

/* 一个 mip 在 U 形交错布局里的字节数（含全部采样平面），格式表外或尺寸、
 * 采样数为 0 时返回 0。单测用它核标准块恰好 64 KiB 与打包段的期望块数。 */
inline uint64_t
UinterleavedSliceBytes(TileFormat format, uint32_t width, uint32_t height,
                       uint32_t sample_count)
{
   if (width == 0 || sample_count == 0)
      return 0;
   return ModelLevelBytes(format, width, height, sample_count);
}

/* 打包 mip 那一段的字节数：从第一个打包的 mip（含）到最粗的 mip 逐级求和。
 * `first_packed` 不小于级数时返回 0。 */
inline uint64_t
PackedMipBytesFor(TileFormat format, uint32_t width, uint32_t height,
                  uint32_t mip_levels, uint32_t first_packed,
                  uint32_t sample_count)
{
   uint64_t bytes = 0;

   if (mip_levels == 0 || first_packed >= mip_levels)
      return 0;
   for (uint32_t level = first_packed; level < mip_levels; ++level)
      bytes += UinterleavedSliceBytes(format, MipDimension(width, level),
                                      MipDimension(height, level),
                                      sample_count);
   return bytes;
}

/* 按模型建 panfrost 的布局。参数不成立的级留 0（产品函数会先按形状、mip 等
 * 拒绝，不会读到这些级）。 */
inline TiledImageLayout
ModelImageLayout(TileFormat format, uint32_t samples, uint32_t width,
                 uint32_t height, uint32_t mip_levels, uint32_t array_size)
{
   TiledImageLayout image = {};
   UinterleavedMicrotile microtile;
   uint64_t offset = 0;

   image.mip_levels = mip_levels;
   image.array_size = array_size;
   image.sample_count = samples;
   if (!UinterleavedMicrotileFor(format, &microtile))
      return image;

   for (uint32_t m = 0; m < mip_levels && m < TILE_MAX_MIP_LEVELS; ++m) {
      const uint32_t w = MipDimension(width, m);
      const uint32_t h = MipDimension(height, m);
      const uint64_t wsi_stride = ModelRowStride(format, w) / microtile.height_el;

      offset = AlignUp(offset, 64);
      TiledMipLayoutFromParams(format, offset, wsi_stride,
                               ModelSampleStride(format, w, h), &image.mips[m]);
      offset += ModelLevelBytes(format, w, h, samples);
   }
   image.layer_stride_B = AlignUp(AlignUp(offset, 64), TILE_BYTES);
   return image;
}

/* 一级在切片内的起点；mip 等于级数时是整条链的字节数，超过时返回 0。 */
inline uint64_t
ModelSliceOffset(TileFormat format, uint32_t width, uint32_t height,
                 uint32_t mip_levels, uint32_t mip, uint32_t samples)
{
   uint64_t offset = 0;

   if (mip > mip_levels)
      return 0;
   for (uint32_t m = 0; m < mip; ++m)
      offset += ModelLevelBytes(format, MipDimension(width, m),
                                MipDimension(height, m), samples);
   return offset;
}

inline uint64_t
ModelChainBytes(TileFormat format, uint32_t width, uint32_t height,
                uint32_t mip_levels, uint32_t samples)
{
   return ModelSliceOffset(format, width, height, mip_levels, mip_levels,
                           samples);
}

inline uint64_t
ModelArrayStride(TileFormat format, uint32_t width, uint32_t height,
                 uint32_t mip_levels, uint32_t samples)
{
   return AlignUp(ModelChainBytes(format, width, height, mip_levels, samples),
                  TILE_BYTES);
}

/* 打包段起点：第一个打包 mip 的起点；没有打包 mip 或参数不成立时返回 0。 */
inline uint64_t
ModelPackedOffset(const FormatDesc &format, uint32_t width, uint32_t height,
                  uint32_t mip_levels, uint32_t samples)
{
   TileShape shape;

   if (TileShapeFor(RESOURCE_TEXTURE_2D, format, samples, &shape) !=
       TILE_SHAPE_OK)
      return 0;
   if (mip_levels == 0 || mip_levels > MipLevelsFor(width, height))
      return 0;
   const uint32_t first_packed = FirstPackedMip(width, height, mip_levels, shape);
   if (first_packed >= mip_levels)
      return 0;
   return ModelSliceOffset(format.format, width, height, mip_levels,
                           first_packed, samples);
}

/* 打包块数：模型布局上第一个打包 mip 起到链尾的字节数取整到 64 KiB，与建立
 * 路径从实际布局取（PackedBytesFromImageLayout）的结果相同。 */
inline uint64_t
ModelPackedTiles(const FormatDesc &format, uint32_t width, uint32_t height,
                 uint32_t mip_levels, uint32_t samples)
{
   TileShape shape;

   if (TileShapeFor(RESOURCE_TEXTURE_2D, format, samples, &shape) !=
       TILE_SHAPE_OK)
      return 0;
   return PackedTileCount(PackedMipBytesFor(
      format.format, width, height, mip_levels,
      FirstPackedMip(width, height, mip_levels, shape), samples));
}

inline TileAddressVerdict
ModelSegmentsForTextureTile(const FormatDesc &format, uint32_t samples,
                            uint32_t width, uint32_t height,
                            uint32_t mip_levels, uint32_t array_size,
                            uint32_t mip, uint32_t array_slice, uint32_t tile_x,
                            uint32_t tile_y, TileAddressSegments *out)
{
   const TiledImageLayout image = ModelImageLayout(
      format.format, samples, width, height, mip_levels, array_size);
   return TileAddressSegmentsForTextureTile(format, samples, width, height,
                                            mip_levels, array_size, image, mip,
                                            array_slice, tile_x, tile_y, out);
}

inline TileAddressVerdict
ModelSegmentsForPackedTile(const FormatDesc &format, uint32_t samples,
                           uint32_t width, uint32_t height,
                           uint32_t mip_levels, uint64_t tile_index,
                           TileAddressSegments *out)
{
   const TiledImageLayout image = ModelImageLayout(
      format.format, samples, width, height, mip_levels, 1);
   return TileAddressSegmentsForPackedTile(
      format, samples, width, height, mip_levels,
      ModelPackedTiles(format, width, height, mip_levels, samples), image,
      tile_index, out);
}

} /* namespace d3d10umd_tile_model */

#endif /* D3D10UMD_TILE_LAYOUT_MODEL_TEST_H */
