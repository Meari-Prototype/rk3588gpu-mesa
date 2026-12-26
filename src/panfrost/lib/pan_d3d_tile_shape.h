/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：D11-OPT-TILE、D12-TILE-RSVD

/*
 * D3D 64 KiB 标准块的形状表与首个打包 mip 判据（纯函数），d3d10umd 的 TileLayout.h 与
 * d3d12 的 d3d12_tile_rules.h 共用一份；维度、格式类别、判定次序与拒绝文本留在两边的
 * 包装里。
 *
 * 标准块形状 [D3D11.3 功能规范 5.9.2.8.2]：非压缩按每像素字节数 1/2/4/8/16 查表得
 * 256×256、256×128、128×128、128×64、64×64；块压缩按一个 4×4 块的字节数，8 字节
 * （BC1、BC4）512×256、16 字节（BC2/3/5/6/7）256×256；4 个采样时宽高各除以 2；
 * 块压缩与 16 字节像素不支持 4 个采样。表外的字节数（含 96 位格式的 12 字节）拒绝。
 *
 * 首个打包 mip [规格 5.9.7.1.1]：由最细的 mip 起逐级查，Tier 1 在任一边不是块尺寸
 * 整数倍时起打包，Tier 2 及以上在任一边小于块尺寸时起打包；全部级都满足时返回 mips。
 *
 * 只含 <stdbool.h> 与 <stdint.h>，C 与 C++ 都能编（不用指定初始化、复合字面量与
 * _Static_assert）。
 */

#ifndef PAN_D3D_TILE_SHAPE_H
#define PAN_D3D_TILE_SHAPE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum pan_d3d_tile_shape_status {
   PAN_D3D_TILE_SHAPE_OK = 0,
   /* 不是 1 或 4（两边的包装都先判过，作防御）。 */
   PAN_D3D_TILE_SHAPE_BAD_SAMPLES,
   /* 块压缩配 4 采样。 */
   PAN_D3D_TILE_SHAPE_BC_MSAA,
   /* 16 字节像素配 4 采样。 */
   PAN_D3D_TILE_SHAPE_128BPP_MSAA,
   /* 表外的块字节数（含 96 位的 12 字节）。 */
   PAN_D3D_TILE_SHAPE_BAD_BLOCK,
};

/* 二维纹理的标准块形状，单位是像素（块压缩也是像素，不是 4×4 块）。
 * block_bytes：非压缩是每像素字节数，块压缩是一个 4×4 块的字节数。
 * 次序：采样数不是 1/4；块压缩先判 4 采样再查字节数；非压缩先查字节数，16 字节再判
 * 4 采样；最后 4 采样宽高各除以 2。失败时不写出参。 */
static inline enum pan_d3d_tile_shape_status
pan_d3d_tile_shape(uint32_t block_bytes, bool compressed, uint32_t samples,
                   uint32_t *width, uint32_t *height)
{
   uint32_t w, h;

   if (samples != 1u && samples != 4u)
      return PAN_D3D_TILE_SHAPE_BAD_SAMPLES;

   if (compressed) {
      if (samples == 4u)
         return PAN_D3D_TILE_SHAPE_BC_MSAA;
      if (block_bytes == 8u) {
         w = 512u;
         h = 256u;
      } else if (block_bytes == 16u) {
         w = 256u;
         h = 256u;
      } else {
         return PAN_D3D_TILE_SHAPE_BAD_BLOCK;
      }
   } else {
      switch (block_bytes) {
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
      case 16u:
         if (samples == 4u)
            return PAN_D3D_TILE_SHAPE_128BPP_MSAA;
         w = 64u;
         h = 64u;
         break;
      default:
         return PAN_D3D_TILE_SHAPE_BAD_BLOCK;
      }
   }

   if (samples == 4u) {
      w /= 2u;
      h /= 2u;
   }

   *width = w;
   *height = h;
   return PAN_D3D_TILE_SHAPE_OK;
}

/* 第一个打包的 mip 的下标；全部级都满足标准条件时返回 mips。
 * 前提：shape_w、shape_h、mips 都不为 0（包装先判）。width、height 可以为 0（d3d12 一侧
 * 合法，逐级按 1 算）。逐级 w = (m < 64) ? width >> m : 0（为 0 取 1）、
 * h = (m < 32) ? height >> m : 0（为 0 取 1）；tier2 为假用整数倍判据，为真用"小于"判据。 */
static inline uint32_t
pan_d3d_tile_first_packed(uint64_t width, uint32_t height, uint32_t mips,
                          uint32_t shape_w, uint32_t shape_h, bool tier2)
{
   uint32_t m;

   for (m = 0u; m < mips; m++) {
      uint64_t w = (m < 64u) ? (width >> m) : 0u;
      uint32_t h = (m < 32u) ? (height >> m) : 0u;

      if (w == 0u)
         w = 1u;
      if (h == 0u)
         h = 1u;

      if (!tier2) {
         if ((w % shape_w) != 0u || (h % shape_h) != 0u)
            return m;
      } else {
         if (w < shape_w || h < shape_h)
            return m;
      }
   }

   return mips;
}

#ifdef __cplusplus
}
#endif

#endif /* PAN_D3D_TILE_SHAPE_H */
