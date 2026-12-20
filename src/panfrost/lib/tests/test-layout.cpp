/*
 * Copyright (C) 2022 Collabora, Ltd.
 * SPDX-License-Identifier: MIT
 */

#include "pan_afbc.h"
#include "pan_afrc.h"
#include "pan_format.h"
#include "pan_image.h"
#include "pan_layout.h"
#include "pan_mod.h"

#include <gtest/gtest.h>

TEST(Align, UTiledLinear)
{
   struct {
      unsigned arch;
      enum pipe_format format;
      unsigned plane_idx;
      unsigned alignment;
   } cases[] = {
      { 6, PIPE_FORMAT_ETC2_RGB8, 0, 8 },
      { 6, PIPE_FORMAT_R32G32B32_FLOAT, 0, 4 },
      { 6, PIPE_FORMAT_R8G8B8A8_UNORM, 0, 1 },
      { 6, PIPE_FORMAT_R5G6B5_UNORM, 0, 2 },
      { 6, PIPE_FORMAT_R8_G8B8_420_UNORM, 0, 1 },
      { 6, PIPE_FORMAT_R8_G8B8_420_UNORM, 1, 2 },
      { 7, PIPE_FORMAT_ETC2_RGB8, 0, 64 },
      { 7, PIPE_FORMAT_R32G32B32_FLOAT, 0, 64 },
      { 7, PIPE_FORMAT_R8G8B8A8_UNORM, 0, 64 },
      { 7, PIPE_FORMAT_R5G6B5_UNORM, 0, 64 },
      { 7, PIPE_FORMAT_R8_G8B8_420_UNORM, 0, 16 },
      { 7, PIPE_FORMAT_R8_G8B8_420_UNORM, 1, 16 },
      { 7, PIPE_FORMAT_R10_G10B10_420_UNORM, 0, 1 },
      { 7, PIPE_FORMAT_R10_G10B10_420_UNORM, 1, 1 },
   };
   for (unsigned i = 0; i < ARRAY_SIZE(cases); ++i) {
      unsigned align = pan_linear_or_tiled_row_align_req(
         cases[i].arch, cases[i].format, cases[i].plane_idx);

      EXPECT_EQ(align, cases[i].alignment);
   }
}

TEST(BlockSize, UInterleavedRegular)
{
   enum pipe_format format[] = {
      PIPE_FORMAT_R32G32B32_FLOAT,
      PIPE_FORMAT_R8G8B8_UNORM,
   };

   for (unsigned i = 0; i < ARRAY_SIZE(format); ++i) {
      struct pan_image_block_size blk =
         pan_u_interleaved_tile_size_el(format[i]);

      EXPECT_EQ(blk.width, 16);
      EXPECT_EQ(blk.height, 16);
   }
}

TEST(BlockSize, UInterleavedBlockCompressed)
{
   enum pipe_format format[] = {PIPE_FORMAT_ETC2_RGB8, PIPE_FORMAT_ASTC_5x5};

   for (unsigned i = 0; i < ARRAY_SIZE(format); ++i) {
      struct pan_image_block_size blk =
         pan_u_interleaved_tile_size_el(format[i]);

      EXPECT_EQ(blk.width, 4);
      EXPECT_EQ(blk.height, 4);
   }
}

TEST(BlockSize, AFBCFormatInvariant16x16)
{
   enum pipe_format format[] = {PIPE_FORMAT_R32G32B32_FLOAT,
                                PIPE_FORMAT_R8G8B8_UNORM};

   uint64_t modifier =
      DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 |
                              AFBC_FORMAT_MOD_SPARSE | AFBC_FORMAT_MOD_YTR);

   for (unsigned i = 0; i < ARRAY_SIZE(format); ++i) {
      struct pan_image_block_size blk =
         pan_afbc_superblock_size_el(format[i], modifier);

      EXPECT_EQ(blk.width, 16);
      EXPECT_EQ(blk.height, 16);
   }
}

TEST(BlockSize, AFBCFormatInvariant32x8)
{
   enum pipe_format format[] = {PIPE_FORMAT_R32G32B32_FLOAT,
                                PIPE_FORMAT_R8G8B8_UNORM};

   uint64_t modifier =
      DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_32x8 |
                              AFBC_FORMAT_MOD_SPARSE | AFBC_FORMAT_MOD_YTR);

   for (unsigned i = 0; i < ARRAY_SIZE(format); ++i) {
      struct pan_image_block_size blk =
         pan_afbc_superblock_size_el(format[i], modifier);

      EXPECT_EQ(blk.width, 32);
      EXPECT_EQ(blk.height, 8);
   }
}

TEST(BlockSize, AFBCSuperblock16x16)
{
   uint64_t modifier =
      DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 |
                              AFBC_FORMAT_MOD_SPARSE | AFBC_FORMAT_MOD_YTR);

   EXPECT_EQ(pan_afbc_superblock_size(modifier).width, 16);
   EXPECT_EQ(pan_afbc_superblock_width(modifier), 16);

   EXPECT_EQ(pan_afbc_superblock_size(modifier).height, 16);
   EXPECT_EQ(pan_afbc_superblock_height(modifier), 16);

   EXPECT_FALSE(pan_afbc_is_wide(modifier));
}

TEST(BlockSize, AFBCSuperblock32x8)
{
   uint64_t modifier = DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_32x8 |
                                               AFBC_FORMAT_MOD_SPARSE);

   EXPECT_EQ(pan_afbc_superblock_size(modifier).width, 32);
   EXPECT_EQ(pan_afbc_superblock_width(modifier), 32);

   EXPECT_EQ(pan_afbc_superblock_size(modifier).height, 8);
   EXPECT_EQ(pan_afbc_superblock_height(modifier), 8);

   EXPECT_TRUE(pan_afbc_is_wide(modifier));
}

TEST(BlockSize, AFBCSuperblock64x4)
{
   uint64_t modifier = DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_64x4 |
                                               AFBC_FORMAT_MOD_SPARSE);

   EXPECT_EQ(pan_afbc_superblock_size(modifier).width, 64);
   EXPECT_EQ(pan_afbc_superblock_width(modifier), 64);

   EXPECT_EQ(pan_afbc_superblock_size(modifier).height, 4);
   EXPECT_EQ(pan_afbc_superblock_height(modifier), 4);

   EXPECT_TRUE(pan_afbc_is_wide(modifier));
}

/* Calculate Bifrost line stride, since we have reference formulas for Bifrost
 * stride calculations.
 */
static uint32_t
pan_afbc_line_stride(enum pipe_format format, uint64_t modifier, uint32_t width)
{
   return pan_afbc_stride_blocks(format, modifier,
                                 pan_afbc_row_stride(format, modifier, width));
}

/* Which form of the stride we specify is hardware specific (row stride for
 * Valhall, line stride for Bifrost). However, the layout code is hardware
 * independent, so we test both row stride and line stride calculations.
 */
TEST(AFBCStride, Linear)
{
   uint64_t modifiers[] = {
      DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 |
                              AFBC_FORMAT_MOD_SPARSE),
      DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_32x8 |
                              AFBC_FORMAT_MOD_SPARSE),
      DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_64x4 |
                              AFBC_FORMAT_MOD_SPARSE),
   };

   for (unsigned m = 0; m < ARRAY_SIZE(modifiers); ++m) {
      uint64_t modifier = modifiers[m];
      enum pipe_format format = PIPE_FORMAT_R8G8B8A8_UNORM;
      uint32_t sw = pan_afbc_superblock_width(modifier);
      uint32_t cases[] = {1, 4, 17, 39};

      for (unsigned i = 0; i < ARRAY_SIZE(cases); ++i) {
         uint32_t width = sw * cases[i];

         EXPECT_EQ(pan_afbc_row_stride(format, modifier, width),
                   16 * DIV_ROUND_UP(width, sw));

         EXPECT_EQ(pan_afbc_line_stride(format, modifier, width),
                   DIV_ROUND_UP(width, sw));
      }
   }
}

TEST(AFBCStride, Tiled)
{
   uint64_t modifiers[] = {
      DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 |
                              AFBC_FORMAT_MOD_TILED | AFBC_FORMAT_MOD_SPARSE),
      DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_32x8 |
                              AFBC_FORMAT_MOD_TILED | AFBC_FORMAT_MOD_SPARSE),
      DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_64x4 |
                              AFBC_FORMAT_MOD_TILED | AFBC_FORMAT_MOD_SPARSE),
   };

   for (unsigned m = 0; m < ARRAY_SIZE(modifiers); ++m) {
      uint64_t modifier = modifiers[m];
      enum pipe_format format = PIPE_FORMAT_R8_UNORM;
      uint32_t sw = pan_afbc_superblock_width(modifier);
      uint32_t cases[] = {1, 4, 17, 39};

      for (unsigned i = 0; i < ARRAY_SIZE(cases); ++i) {
         uint32_t width = sw * 8 * cases[i];

         EXPECT_EQ(pan_afbc_row_stride(format, modifier, width),
                   16 * DIV_ROUND_UP(width, (sw * 8)) * 8 * 8);

         EXPECT_EQ(pan_afbc_line_stride(format, modifier, width),
                   DIV_ROUND_UP(width, sw * 8) * 8);
      }
   }
}

static bool
layout_init(unsigned arch, const struct pan_image_props *props,
            unsigned plane_idx,
            const struct pan_image_layout_constraints *layout_constraints,
            struct pan_image_layout *layout)
{
   /* Pick the first supported arch if it's zero. */
   if (!arch)
      arch = 4;

   struct pan_image_plane plane = {
   };
   struct pan_image img = {
      .props = *props,
      .mod_handler = pan_mod_get_handler(arch, props->modifier),
   };

   img.planes[plane_idx] = &plane;

   if (!pan_image_layout_init(arch, &img, plane_idx, layout_constraints))
      return false;

   *layout = plane.layout;
   return true;
}

/* dEQP-GLES3.functional.texture.format.compressed.etc1_2d_pot */
TEST(Layout, ImplicitLayoutInterleavedETC2)
{
   struct pan_image_props p = {
      .modifier = DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED,
      .format = PIPE_FORMAT_ETC2_RGB8,
      .extent_px = {
         .width = 128,
         .height = 128,
         .depth = 1,
      },
      .nr_samples = 1,
      .dim = MALI_TEXTURE_DIMENSION_2D,
      .nr_slices = 8,
   };
   struct pan_image_layout l = {};

   unsigned offsets[9] = {0,     8192,  10240, 10752, 10880,
                          11008, 11136, 11264, 11392};

   ASSERT_TRUE(layout_init(0, &p, 0, NULL, &l));

   for (unsigned i = 0; i < 8; ++i) {
      unsigned size = (offsets[i + 1] - offsets[i]);
      EXPECT_EQ(l.slices[i].offset_B, offsets[i]);

      if (size == 64)
         EXPECT_TRUE(l.slices[i].size_B < 64);
      else
         EXPECT_EQ(l.slices[i].size_B, size);
   }
}

TEST(Layout, ImplicitLayoutInterleavedASTC5x5)
{
   struct pan_image_props p = {
      .modifier = DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED,
      .format = PIPE_FORMAT_ASTC_5x5,
      .extent_px = {
         .width = 50,
         .height = 50,
         .depth = 1,
      },
      .nr_samples = 1,
      .dim = MALI_TEXTURE_DIMENSION_2D,
      .nr_slices = 1,
   };
   struct pan_image_layout l = {};

   ASSERT_TRUE(layout_init(0, &p, 0, NULL, &l));

   /* The image is 50x50 pixels, with 5x5 blocks. So it is a 10x10 grid of ASTC
    * blocks. 4x4 tiles of ASTC blocks are u-interleaved, so we have to round up
    * to a 12x12 grid. So we need space for 144 ASTC blocks. Each ASTC block is
    * 16 bytes (128-bits), so we require 2304 bytes, with a row stride of 12 *
    * 16 * 4 = 192 bytes.
    */
   EXPECT_EQ(l.slices[0].offset_B, 0);
   EXPECT_EQ(l.slices[0].tiled_or_linear.row_stride_B, 768);
   EXPECT_EQ(l.slices[0].tiled_or_linear.surface_stride_B, 2304);
   EXPECT_EQ(l.slices[0].size_B, 2304);
}

TEST(Layout, ImplicitLayoutLinearASTC5x5)
{
   struct pan_image_props p = {
      .modifier = DRM_FORMAT_MOD_LINEAR,
      .format = PIPE_FORMAT_ASTC_5x5,
      .extent_px = {
         .width = 50,
         .height = 50,
         .depth = 1,
      },
      .nr_samples = 1,
      .dim = MALI_TEXTURE_DIMENSION_2D,
      .nr_slices = 1,
   };
   struct pan_image_layout l = {};

   ASSERT_TRUE(layout_init(0, &p, 0, NULL, &l));

   /* The image is 50x50 pixels, with 5x5 blocks. So it is a 10x10 grid of ASTC
    * blocks. Each ASTC block is 16 bytes, so the row stride is 160 bytes,
    * rounded up to the cache line (192 bytes).  There are 10 rows, so we have
    * 1920 bytes total.
    */
   EXPECT_EQ(l.slices[0].offset_B, 0);
   EXPECT_EQ(l.slices[0].tiled_or_linear.row_stride_B, 192);
   EXPECT_EQ(l.slices[0].tiled_or_linear.surface_stride_B, 1920);
   EXPECT_EQ(l.slices[0].size_B, 1920);
}

/* 64 KiB 交错布局（DRM_FORMAT_MOD_ARM_INTERLEAVED_64K）。期望值用脚本按上游
 * pan_mod.c 的规则算出：块宽高只按块字节数取，每级行距 = 宽方向块数 × 65536，级字节数 = 高方向块数 × 行距，层距 = 各级
 * 字节数之和。Mali-G610 是 v10。 */
#define IL64K_ARCH 10
#define IL64K_TILE 0x10000u
/* Mali-G610 的 GPU_ID（开发板实测） */
#define IL64K_GPU_ID 0xa8670005u

static struct pan_image_props
il64k_props(enum pipe_format format, unsigned width, unsigned height,
            unsigned levels, unsigned layers)
{
   struct pan_image_props p = {
      .modifier = DRM_FORMAT_MOD_ARM_INTERLEAVED_64K,
      .format = format,
      .extent_px = {
         .width = width,
         .height = height,
         .depth = 1,
      },
      .nr_samples = 1,
      .dim = MALI_TEXTURE_DIMENSION_2D,
      .nr_slices = levels,
      .array_size = layers,
   };
   return p;
}

/* 每级的起点、字节数、行距与面距都是整块 */
static void
il64k_expect_tile_aligned(const struct pan_image_props *p,
                          const struct pan_image_layout *l)
{
   for (unsigned i = 0; i < p->nr_slices; i++) {
      EXPECT_EQ(l->slices[i].offset_B % IL64K_TILE, 0) << "level " << i;
      EXPECT_EQ(l->slices[i].size_B % IL64K_TILE, 0) << "level " << i;
      EXPECT_EQ(l->slices[i].tiled_or_linear.row_stride_B % IL64K_TILE, 0)
         << "level " << i;
      EXPECT_EQ(l->slices[i].tiled_or_linear.surface_stride_B % IL64K_TILE, 0)
         << "level " << i;
   }
   EXPECT_EQ(l->array_stride_B % IL64K_TILE, 0);
}

/* 开发板实测输入：D3D12 保留纹理 Format=71（BC1_UNORM）2048x2048 12 级，
 * PanVK 格式查询 format=133（BC1_RGBA_UNORM_BLOCK）同一尺寸。块 512x256 像素。 */
TEST(Layout, Interleaved64kBC1Board)
{
   struct pan_image_props p =
      il64k_props(PIPE_FORMAT_DXT1_RGBA, 2048, 2048, 12, 1);
   struct pan_image_layout l = {};

   ASSERT_TRUE(layout_init(IL64K_ARCH, &p, 0, NULL, &l));

   EXPECT_EQ(l.slices[0].offset_B, 0x0);
   EXPECT_EQ(l.slices[0].size_B, 0x200000);
   EXPECT_EQ(l.slices[0].tiled_or_linear.row_stride_B, 0x40000);
   EXPECT_EQ(l.slices[0].tiled_or_linear.surface_stride_B, 0x200000);
   EXPECT_EQ(l.slices[1].offset_B, 0x200000);
   EXPECT_EQ(l.slices[1].size_B, 0x80000);
   EXPECT_EQ(l.slices[1].tiled_or_linear.row_stride_B, 0x20000);
   EXPECT_EQ(l.slices[2].offset_B, 0x280000);
   EXPECT_EQ(l.slices[2].size_B, 0x20000);
   EXPECT_EQ(l.slices[2].tiled_or_linear.row_stride_B, 0x10000);
   EXPECT_EQ(l.slices[3].offset_B, 0x2a0000);
   /* 第 3～11 级各一块 */
   for (unsigned i = 3; i < 12; i++) {
      EXPECT_EQ(l.slices[i].offset_B, 0x2a0000 + (i - 3) * IL64K_TILE)
         << "level " << i;
      EXPECT_EQ(l.slices[i].size_B, IL64K_TILE) << "level " << i;
   }
   EXPECT_EQ(l.array_stride_B, 0x330000);
   EXPECT_EQ(l.data_size_B, 0x330000);
   il64k_expect_tile_aligned(&p, &l);

   /* 与 BC1 块字节数相同的 UINT 视图格式块宽高相同（按纹素块计） */
   struct pan_image_block_size bc1 =
      pan_interleaved_64k_tile_size_el(PIPE_FORMAT_DXT1_RGBA);
   struct pan_image_block_size rg32 =
      pan_interleaved_64k_tile_size_el(PIPE_FORMAT_R32G32_UINT);
   EXPECT_EQ(bc1.width, 128);
   EXPECT_EQ(bc1.height, 64);
   EXPECT_EQ(rg32.width, bc1.width);
   EXPECT_EQ(rg32.height, bc1.height);
}

TEST(Layout, Interleaved64kOtherFormats)
{
   struct pan_image_layout l = {};

   struct pan_image_props rgba_mips =
      il64k_props(PIPE_FORMAT_R8G8B8A8_UNORM, 256, 256, 9, 1);
   ASSERT_TRUE(layout_init(IL64K_ARCH, &rgba_mips, 0, NULL, &l));
   EXPECT_EQ(l.slices[0].tiled_or_linear.row_stride_B, 0x20000);
   EXPECT_EQ(l.slices[1].offset_B, 0x40000);
   EXPECT_EQ(l.array_stride_B, 0xc0000);
   il64k_expect_tile_aligned(&rgba_mips, &l);

   struct pan_image_props rgba_layers =
      il64k_props(PIPE_FORMAT_R8G8B8A8_UNORM, 512, 512, 3, 2);
   ASSERT_TRUE(layout_init(IL64K_ARCH, &rgba_layers, 0, NULL, &l));
   EXPECT_EQ(l.slices[0].tiled_or_linear.row_stride_B, 0x40000);
   EXPECT_EQ(l.slices[1].offset_B, 0x100000);
   EXPECT_EQ(l.slices[2].offset_B, 0x140000);
   EXPECT_EQ(l.array_stride_B, 0x150000);
   EXPECT_EQ(l.data_size_B, 0x2a0000);
   il64k_expect_tile_aligned(&rgba_layers, &l);

   struct pan_image_props rgba16f =
      il64k_props(PIPE_FORMAT_R16G16B16A16_FLOAT, 512, 256, 10, 1);
   ASSERT_TRUE(layout_init(IL64K_ARCH, &rgba16f, 0, NULL, &l));
   EXPECT_EQ(l.slices[0].tiled_or_linear.row_stride_B, 0x40000);
   EXPECT_EQ(l.slices[0].size_B, 0x100000);
   EXPECT_EQ(l.array_stride_B, 0x1c0000);
   il64k_expect_tile_aligned(&rgba16f, &l);

   struct pan_image_props r8 =
      il64k_props(PIPE_FORMAT_R8_UNORM, 4096, 4096, 13, 1);
   ASSERT_TRUE(layout_init(IL64K_ARCH, &r8, 0, NULL, &l));
   EXPECT_EQ(l.slices[0].tiled_or_linear.row_stride_B, 0x100000);
   EXPECT_EQ(l.slices[4].offset_B, 0x1540000);
   EXPECT_EQ(l.array_stride_B, 0x15d0000);
   il64k_expect_tile_aligned(&r8, &l);
}

/* 显式行距：整块且放得下一行块时照用，否则拒绝 */
TEST(Layout, Interleaved64kExplicitPitch)
{
   /* 拒绝项的原因行不写到 stderr */
   os_set_option("MESA_LOG", "null", false);

   struct pan_image_props p =
      il64k_props(PIPE_FORMAT_R8G8B8A8_UNORM, 512, 512, 1, 1);
   struct pan_image_layout l = {};
   struct pan_image_layout_constraints c = {};

   c.wsi_row_pitch_B = 0x50000;
   ASSERT_TRUE(layout_init(IL64K_ARCH, &p, 0, &c, &l));
   EXPECT_EQ(l.slices[0].tiled_or_linear.row_stride_B, 0x50000);
   EXPECT_EQ(l.slices[0].tiled_or_linear.surface_stride_B, 4 * 0x50000);
   EXPECT_EQ(pan_interleaved_64k_tile_size_el(p.format).width, 128);

   /* 4 块宽要 0x40000 字节 */
   c.wsi_row_pitch_B = 0x30000;
   EXPECT_FALSE(layout_init(IL64K_ARCH, &p, 0, &c, &l));
   c.wsi_row_pitch_B = 0x40001;
   EXPECT_FALSE(layout_init(IL64K_ARCH, &p, 0, &c, &l));
}

/* 处理表的判定：开发板实测输入选得出，每种拒绝项各一例并给出原因。用途都带
 * standard_sparse_mapping_granularity（稀疏驻留图像），不带时的判定见
 * Interleaved64kSparseMappingUsage。 */
TEST(Layout, Interleaved64kTestProps)
{
   os_set_option("MESA_LOG", "null", false);

   struct pan_kmod_dev_props dprops = {};
   dprops.gpu_id = IL64K_GPU_ID;
   ASSERT_EQ(pan_arch(dprops.gpu_id), IL64K_ARCH);

   struct pan_image_usage usage = {};
   usage.bind = PAN_BIND_SAMPLER_VIEW;
   usage.standard_sparse_mapping_granularity = true;

   /* 开发板实测输入：BC1 2048x2048 12 级；vkcompute -sparse 的 R8G8B8A8_UNORM
    * 512x512 1 级 */
   struct pan_image_props bc1 =
      il64k_props(PIPE_FORMAT_DXT1_RGBA, 2048, 2048, 12, 1);
   EXPECT_EQ(pan_interleaved_64k_check(&bc1, &usage),
             PAN_INTERLEAVED_64K_SUPPORTED);
   EXPECT_EQ(pan_image_test_props(&dprops, &bc1, &usage), PAN_MOD_OPTIMAL);
   struct pan_image_props rgba =
      il64k_props(PIPE_FORMAT_R8G8B8A8_UNORM, 512, 512, 1, 1);
   EXPECT_EQ(pan_image_test_props(&dprops, &rgba, &usage), PAN_MOD_OPTIMAL);

   /* 宽不到一块（128 像素）的一半：不是最优，但仍可用 */
   struct pan_image_props thin =
      il64k_props(PIPE_FORMAT_R8G8B8A8_UNORM, 32, 512, 1, 1);
   EXPECT_EQ(pan_image_test_props(&dprops, &thin, &usage),
             PAN_MOD_NOT_OPTIMAL);

   struct pan_image_props msaa = rgba;
   msaa.nr_samples = 4;
   EXPECT_EQ(pan_interleaved_64k_check(&msaa, &usage),
             PAN_INTERLEAVED_64K_REFUSE_MSAA);
   EXPECT_EQ(pan_image_test_props(&dprops, &msaa, &usage),
             PAN_MOD_NOT_SUPPORTED);

   struct pan_image_props nv12 =
      il64k_props(PIPE_FORMAT_NV12, 512, 512, 1, 1);
   EXPECT_EQ(pan_interleaved_64k_check(&nv12, &usage),
             PAN_INTERLEAVED_64K_REFUSE_YUV);
   EXPECT_EQ(pan_image_test_props(&dprops, &nv12, &usage),
             PAN_MOD_NOT_SUPPORTED);

   struct pan_image_props crc = rgba;
   crc.crc = true;
   EXPECT_EQ(pan_interleaved_64k_check(&crc, &usage),
             PAN_INTERLEAVED_64K_REFUSE_CRC);
   EXPECT_EQ(pan_image_test_props(&dprops, &crc, &usage),
             PAN_MOD_NOT_SUPPORTED);

   /* 12 字节的块不是 2 的幂 */
   struct pan_image_props rgb32f =
      il64k_props(PIPE_FORMAT_R32G32B32_FLOAT, 512, 512, 1, 1);
   EXPECT_EQ(pan_interleaved_64k_check(&rgb32f, &usage),
             PAN_INTERLEAVED_64K_REFUSE_BLOCK_SIZE);
   EXPECT_EQ(pan_image_test_props(&dprops, &rgb32f, &usage),
             PAN_MOD_NOT_SUPPORTED);
   EXPECT_EQ(pan_interleaved_64k_tile_size_el(rgb32f.format).width, 0);
   struct pan_image_layout l = {};
   EXPECT_FALSE(layout_init(IL64K_ARCH, &rgb32f, 0, NULL, &l));

   /* 主机拷贝与 WSI 不收 */
   struct pan_image_usage host = usage;
   host.host_copy = true;
   EXPECT_EQ(pan_image_test_props(&dprops, &rgba, &host),
             PAN_MOD_NOT_SUPPORTED);
   struct pan_image_usage wsi = usage;
   wsi.wsi = true;
   EXPECT_EQ(pan_image_test_props(&dprops, &rgba, &wsi),
             PAN_MOD_NOT_SUPPORTED);

   /* 每种拒绝都有原因文字，支持时没有 */
   for (unsigned r = PAN_INTERLEAVED_64K_REFUSE_NOT_SPARSE;
        r < PAN_INTERLEAVED_64K_REFUSE_COUNT; r++)
      EXPECT_NE(pan_interleaved_64k_refusal_reason(
                   (enum pan_interleaved_64k_refusal)r),
                nullptr)
         << "refusal " << r;
   EXPECT_EQ(pan_interleaved_64k_refusal_reason(PAN_INTERLEAVED_64K_SUPPORTED),
             nullptr);

   /* v10 以前没有这一项 */
   EXPECT_EQ(pan_mod_get_handler(9, DRM_FORMAT_MOD_ARM_INTERLEAVED_64K),
             nullptr);
}

/* 用途位 standard_sparse_mapping_granularity：带时只收 64K，U 形交错与线性不收；
 * 不带时 64K 不收，U 形交错与线性照旧。输入是开发板实测的 BC1 2048x2048 12 级，
 * 用途按开发板实测的 usage=0x7（TRANSFER_SRC | TRANSFER_DST | SAMPLED）取
 * PAN_BIND_SAMPLER_VIEW。 */
TEST(Layout, Interleaved64kSparseMappingUsage)
{
   os_set_option("MESA_LOG", "null", false);

   struct pan_kmod_dev_props dprops = {};
   dprops.gpu_id = IL64K_GPU_ID;
   ASSERT_EQ(pan_arch(dprops.gpu_id), IL64K_ARCH);

   struct pan_image_usage plain = {};
   plain.bind = PAN_BIND_SAMPLER_VIEW;
   struct pan_image_usage sparse = plain;
   sparse.standard_sparse_mapping_granularity = true;

   struct pan_image_props il64k =
      il64k_props(PIPE_FORMAT_DXT1_RGBA, 2048, 2048, 12, 1);
   struct pan_image_props u_tiled = il64k;
   u_tiled.modifier = DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED;
   struct pan_image_props linear = il64k;
   linear.modifier = DRM_FORMAT_MOD_LINEAR;

   /* 不带：64K 不收并给出原因；NULL 用途同样按不带判（gallium 的查询走这条） */
   EXPECT_EQ(pan_interleaved_64k_check(&il64k, &plain),
             PAN_INTERLEAVED_64K_REFUSE_NOT_SPARSE);
   EXPECT_EQ(pan_interleaved_64k_check(&il64k, NULL),
             PAN_INTERLEAVED_64K_REFUSE_NOT_SPARSE);
   EXPECT_NE(pan_interleaved_64k_refusal_reason(
                PAN_INTERLEAVED_64K_REFUSE_NOT_SPARSE),
             nullptr);
   EXPECT_EQ(pan_image_test_props(&dprops, &il64k, &plain),
             PAN_MOD_NOT_SUPPORTED);
   EXPECT_EQ(pan_image_test_props(&dprops, &il64k, NULL),
             PAN_MOD_NOT_SUPPORTED);
   EXPECT_FALSE(pan_image_test_modifier_with_format(
      &dprops, DRM_FORMAT_MOD_ARM_INTERLEAVED_64K, PIPE_FORMAT_DXT1_RGBA));

   /* 不带：U 形交错与线性照旧 */
   EXPECT_EQ(pan_image_sparse_mapping_refusal_reason(u_tiled.modifier, &plain),
             nullptr);
   EXPECT_EQ(pan_image_test_props(&dprops, &u_tiled, &plain),
             PAN_MOD_OPTIMAL);
   EXPECT_EQ(pan_image_test_props(&dprops, &linear, &plain), PAN_MOD_OPTIMAL);
   EXPECT_EQ(pan_image_test_props(&dprops, &linear, NULL), PAN_MOD_OPTIMAL);

   /* 带：64K 收，U 形交错与线性不收并给出原因 */
   EXPECT_EQ(pan_image_sparse_mapping_refusal_reason(il64k.modifier, &sparse),
             nullptr);
   EXPECT_EQ(pan_image_test_props(&dprops, &il64k, &sparse), PAN_MOD_OPTIMAL);
   EXPECT_NE(pan_image_sparse_mapping_refusal_reason(u_tiled.modifier, &sparse),
             nullptr);
   EXPECT_EQ(pan_image_test_props(&dprops, &u_tiled, &sparse),
             PAN_MOD_NOT_SUPPORTED);
   EXPECT_NE(pan_image_sparse_mapping_refusal_reason(linear.modifier, &sparse),
             nullptr);
   EXPECT_EQ(pan_image_test_props(&dprops, &linear, &sparse),
             PAN_MOD_NOT_SUPPORTED);
}

/* v10 每级不超过 4 GiB，但各级之和可以超过 4 GiB。第 2 级起点落在 4 GiB 之上，
 * 按 32 位对齐量取整会丢掉起点的高 32 位，使该级与第 0 级重叠。两层，层距按
 * 64 KiB 取整。期望值用脚本算出，RGBA32F 每像素 16 B，三级的宽高为
 * 16384 x 16368、8192 x 8184、4096 x 4092：
 *   - 线性：各级字节数 4290772992、1072693248、268173312；
 *   - 16x16 块交错：高按 16 行取整为 16368、8192、4096，各级字节数
 *     4290772992、1073741824、268435456。
 * 两种的三级之和本身都是 64 KiB 的整数倍，层距等于三级之和。 */
#define ABOVE4G_ARCH 10

static struct pan_image_props
above4g_props(uint64_t modifier, enum pipe_format format, unsigned width,
              unsigned height)
{
   struct pan_image_props p = {
      .modifier = modifier,
      .format = format,
      .extent_px = {
         .width = width,
         .height = height,
         .depth = 1,
      },
      .nr_samples = 1,
      .dim = MALI_TEXTURE_DIMENSION_2D,
      .nr_slices = 3,
      .array_size = 2,
   };
   return p;
}

static void
above4g_expect(const struct pan_image_layout *l, uint64_t size0,
               uint64_t size1, uint64_t size2, uint64_t offset2,
               uint64_t array_stride, uint64_t data_size)
{
   EXPECT_EQ(l->slices[0].offset_B, 0ull);
   EXPECT_EQ(l->slices[0].size_B, size0);
   EXPECT_EQ(l->slices[1].offset_B, size0);
   EXPECT_EQ(l->slices[1].size_B, size1);
   EXPECT_EQ(l->slices[2].offset_B, offset2);
   EXPECT_EQ(l->slices[2].size_B, size2);
   EXPECT_EQ(l->array_stride_B, array_stride);
   EXPECT_EQ(l->data_size_B, data_size);
}

TEST(Layout, Above4GiBSliceOffsetLinear)
{
   struct pan_image_props p = above4g_props(
      DRM_FORMAT_MOD_LINEAR, PIPE_FORMAT_R32G32B32A32_FLOAT, 16384, 16368);
   struct pan_image_layout_constraints c = {};
   struct pan_image_layout l = {};

   c.array_align_B = 0x10000;
   ASSERT_TRUE(layout_init(ABOVE4G_ARCH, &p, 0, &c, &l));
   above4g_expect(&l, 4290772992ull, 1072693248ull, 268173312ull,
                  5363466240ull, 5631639552ull, 11263279104ull);
}

TEST(Layout, Above4GiBSliceOffsetUTiled)
{
   struct pan_image_props p =
      above4g_props(DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED,
                    PIPE_FORMAT_R32G32B32A32_FLOAT, 16384, 16368);
   struct pan_image_layout_constraints c = {};
   struct pan_image_layout l = {};

   c.array_align_B = 0x10000;
   ASSERT_TRUE(layout_init(ABOVE4G_ARCH, &p, 0, &c, &l));
   above4g_expect(&l, 4290772992ull, 1073741824ull, 268435456ull,
                  5364514816ull, 5632950272ull, 11265900544ull);
}

/* AFBC 16x16 RGBA8 32768 x 32000：第 0 级头 65536000 B + 体 4194304000 B，
 * 第 1 级头 16384000 B + 体 1048576000 B，两级都是 4 KiB 的整数倍，各级首尾
 * 相接，第 2 级起点 5324800000 在 4 GiB 之上。 */
TEST(Layout, Above4GiBSliceOffsetAFBC)
{
   struct pan_image_props p = above4g_props(
      DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 |
                              AFBC_FORMAT_MOD_SPARSE),
      PIPE_FORMAT_R8G8B8A8_UNORM, 32768, 32000);
   struct pan_image_layout l = {};

   ASSERT_TRUE(layout_init(ABOVE4G_ARCH, &p, 0, NULL, &l));
   EXPECT_EQ(l.slices[1].offset_B, 4259840000ull);
   EXPECT_EQ(l.slices[2].offset_B, 5324800000ull);
   for (unsigned i = 0; i + 1 < p.nr_slices; i++) {
      EXPECT_EQ(l.slices[i + 1].offset_B,
                l.slices[i].offset_B + l.slices[i].size_B)
         << "level " << i;
   }
}

/* dEQP-GLES3.functional.texture.format.unsized.rgba_unsigned_byte_3d_pot */
TEST(AFBCLayout, Linear3D)
{
   uint64_t modifier = DRM_FORMAT_MOD_ARM_AFBC(
      AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 | AFBC_FORMAT_MOD_SPARSE);

   struct pan_image_props p = {
      .modifier = modifier,
      .format = PIPE_FORMAT_R8G8B8A8_UNORM,
      .extent_px = {
         .width = 8,
         .height = 32,
         .depth = 16,
      },
      .nr_samples = 1,
      .dim = MALI_TEXTURE_DIMENSION_3D,
      .nr_slices = 1,
   };
   struct pan_image_layout l = {};

   ASSERT_TRUE(layout_init(0, &p, 0, NULL, &l));

   /* AFBC Surface size is the size of headers for a single surface. At superblock
    * size 16x16, the 8x32 layer has 1x2 superblocks, so the header size is 2 *
    * 16 = 32 bytes. Body offset needs to be aligned on 64 bytes on v6-.
    * Header/body sections of a 3D image are interleaved, so the surface stride is
    * is the header size, aligned to meet body offset alignment constraints, plus
    * the body of a single surface.
    *
    * There is only 1 superblock per row, so the row stride is the bytes per 1
    * header block = 16.
    *
    * There are 16 layers of size 64 so afbc.header_size = 16 * 64 = 1024.
    *
    * Each 16x16 superblock consumes 16 * 16 * 4 = 1024 bytes. There are 2 * 1 *
    * 16 superblocks in the image, so body size is 32768.
    */
   EXPECT_EQ(l.slices[0].offset_B, 0);
   EXPECT_EQ(l.slices[0].afbc.header.row_stride_B, 16);
   EXPECT_EQ(l.slices[0].afbc.header.surface_size_B, 32);
   EXPECT_EQ(l.slices[0].afbc.surface_stride_B, 64 + 2048);
   EXPECT_EQ(l.slices[0].size_B, (64 + 2048) * 16);
}

TEST(AFBCLayout, Tiled16x16)
{
   uint64_t modifier =
      DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 |
                              AFBC_FORMAT_MOD_TILED | AFBC_FORMAT_MOD_SPARSE);

   struct pan_image_props p = {
      .modifier = modifier,
      .format = PIPE_FORMAT_R8G8B8A8_UNORM,
      .extent_px = {
         .width = 917,
         .height = 417,
         .depth = 1,
      },
      .nr_samples = 1,
      .dim = MALI_TEXTURE_DIMENSION_2D,
      .nr_slices = 1,
   };
   struct pan_image_layout l = {};

   ASSERT_TRUE(layout_init(0, &p, 0, NULL, &l));

   /* The image is 917x417. Superblocks are 16x16, so there are 58x27
    * superblocks. Superblocks are grouped into 8x8 tiles, so there are 8x4
    * tiles of superblocks. So the row stride is 16 * 8 * 8 * 8 = 8192 bytes.
    * There are 4 tiles vertically, so the header is 8192 * 4 = 32768 bytes.
    * This is already 4096-byte aligned.
    *
    * Each tile of superblock contains 128x128 pixels and each pixel is 4 bytes,
    * so tiles are 65536 bytes, meaning the payload is 8 * 4 * 65536 = 2097152
    * bytes.
    *
    * In total, the AFBC surface is 32768 + 2097152 = 2129920 bytes.
    */
   EXPECT_EQ(l.slices[0].offset_B, 0);
   EXPECT_EQ(l.slices[0].afbc.header.row_stride_B, 8192);
   EXPECT_EQ(l.slices[0].afbc.header.surface_size_B, 32768);
   EXPECT_EQ(l.slices[0].afbc.surface_stride_B, 2129920);
   EXPECT_EQ(l.slices[0].size_B, 2129920);
}

TEST(AFBCLayout, Linear16x16Minimal)
{
   uint64_t modifier = DRM_FORMAT_MOD_ARM_AFBC(
      AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 | AFBC_FORMAT_MOD_SPARSE);

   struct pan_image_props p = {
      .modifier = modifier,
      .format = PIPE_FORMAT_R8_UNORM,
      .extent_px = {
         .width = 1,
         .height = 1,
         .depth = 1,
      },
      .nr_samples = 1,
      .dim = MALI_TEXTURE_DIMENSION_2D,
      .nr_slices = 1,
   };
   struct pan_image_layout l = {};

   ASSERT_TRUE(layout_init(0, &p, 0, NULL, &l));

   /* Image is 1x1 to test for correct alignment everywhere. */
   EXPECT_EQ(l.slices[0].offset_B, 0);
   EXPECT_EQ(l.slices[0].afbc.header.row_stride_B, 16);
   EXPECT_EQ(l.slices[0].afbc.header.surface_size_B, 16);
   EXPECT_EQ(l.slices[0].afbc.surface_stride_B, 64 + (32 * 8));
   EXPECT_EQ(l.slices[0].size_B, 64 + (32 * 8));
}

TEST(AFBCLayout, Linear16x16Minimalv6)
{
   uint64_t modifier = DRM_FORMAT_MOD_ARM_AFBC(
      AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 | AFBC_FORMAT_MOD_SPARSE);

   struct pan_image_props p = {
      .modifier = modifier,
      .format = PIPE_FORMAT_R8_UNORM,
      .extent_px = {
         .width = 1,
         .height = 1,
         .depth = 1,
      },
      .nr_samples = 1,
      .dim = MALI_TEXTURE_DIMENSION_2D,
      .nr_slices = 1,
   };
   struct pan_image_layout l = {};

   ASSERT_TRUE(layout_init(6, &p, 0, NULL, &l));

   /* Image is 1x1 to test for correct alignment everywhere. */
   EXPECT_EQ(l.slices[0].offset_B, 0);
   EXPECT_EQ(l.slices[0].afbc.header.row_stride_B, 16);
   EXPECT_EQ(l.slices[0].afbc.header.surface_size_B, 16);
   EXPECT_EQ(l.slices[0].afbc.surface_stride_B, 128 + (32 * 8));
   EXPECT_EQ(l.slices[0].size_B, 128 + (32 * 8));
}

TEST(AFBCLayout, Tiled16x16Minimal)
{
   uint64_t modifier =
      DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 |
                              AFBC_FORMAT_MOD_TILED | AFBC_FORMAT_MOD_SPARSE);

   struct pan_image_props p = {
      .modifier = modifier,
      .format = PIPE_FORMAT_R8_UNORM,
      .extent_px = {
         .width = 1,
         .height = 1,
         .depth = 1,
      },
      .nr_samples = 1,
      .dim = MALI_TEXTURE_DIMENSION_2D,
      .nr_slices = 1,
   };
   struct pan_image_layout l = {};

   ASSERT_TRUE(layout_init(0, &p, 0, NULL, &l));

   /* Image is 1x1 to test for correct alignment everywhere. */
   EXPECT_EQ(l.slices[0].offset_B, 0);
   EXPECT_EQ(l.slices[0].afbc.header.row_stride_B, 16 * 8 * 8);
   EXPECT_EQ(l.slices[0].afbc.header.surface_size_B, 16 * 8 * 8);
   EXPECT_EQ(l.slices[0].afbc.surface_stride_B, 4096 + (32 * 8 * 8 * 8));
   EXPECT_EQ(l.slices[0].size_B, 4096 + (32 * 8 * 8 * 8));
}

static unsigned archs[] = {4, 5, 6, 7, 9, 12, 13};

#define IMAGE_WIDTH  4096
#define IMAGE_HEIGHT 512
#define IMAGE_FORMAT                                                           \
   (PAN_BIND_DEPTH_STENCIL | PAN_BIND_RENDER_TARGET | PAN_BIND_SAMPLER_VIEW |  \
    PAN_BIND_STORAGE_IMAGE)

#define EXPECT_IMPORT_SUCCESS(__arch, __iprops, __plane, __wsi_layout,         \
                              __out_layout, __test_desc)                       \
   do {                                                                        \
      bool __result =                                                          \
         layout_init(__arch, __iprops, __plane, __wsi_layout, __out_layout);   \
      EXPECT_TRUE(__result)                                                    \
         << __test_desc                                                        \
         << " for <format=" << util_format_name((__iprops)->format)            \
         << ",plane=" << __plane << ",mod=" << std::hex                        \
         << (__iprops)->modifier << std::dec << "> rejected (arch=" << __arch  \
         << ")";                                                               \
                                                                               \
      if (!__result)                                                           \
         break;                                                                \
                                                                               \
      struct pan_image_plane img_plane = {                                     \
         .layout = *(__out_layout),                                            \
      };                                                                       \
      struct pan_image img = {                                                 \
         .props = *(__iprops),                                                 \
         .mod_handler = pan_mod_get_handler(__arch, (__iprops)->modifier),     \
      };                                                                       \
      img.planes[__plane] = &img_plane;                                        \
      unsigned __export_row_pitch_B =                                          \
         pan_image_get_wsi_row_pitch(&img, __plane, 0);                        \
      unsigned __export_offset_B = pan_image_get_wsi_offset(&img, __plane, 0); \
      EXPECT_TRUE(__export_row_pitch_B == (__wsi_layout)->wsi_row_pitch_B &&   \
                  __export_offset_B == (__wsi_layout)->offset_B)               \
         << " mismatch between import and export for <format="                 \
         << util_format_name(iprops.format) << ",plane=" << __plane            \
         << ",mod=" << std::hex << (__iprops)->modifier << std::dec            \
         << "> (arch=" << __arch << ")";                                       \
   } while (0)

#define EXPECT_IMPORT_FAIL(__arch, __iprops, __plane, __wsi_layout,            \
                           __out_layout, __test_desc)                          \
   EXPECT_FALSE(                                                               \
      layout_init(__arch, __iprops, __plane, __wsi_layout, __out_layout))      \
      << __test_desc                                                           \
      << " for <format=" << util_format_name((__iprops)->format)               \
      << ",plane=" << __plane << ",mod=" << std::hex << (__iprops)->modifier   \
      << std::dec << "> not rejected (arch=" << __arch << ")"

static bool
format_can_do_mod(unsigned arch, enum pipe_format format, unsigned plane_idx,
                  uint64_t modifier)
{
   if (drm_is_afbc(modifier)) {
      return pan_afbc_format(arch, format, plane_idx) != PAN_AFBC_MODE_INVALID;
   } else if (drm_is_afrc(modifier)) {
      return arch >= 10 && pan_afrc_supports_format(format);
   } else if (modifier == DRM_FORMAT_MOD_ARM_INTERLEAVED_64K) {
      /* 64 KiB 交错布局不做 WSI 导入导出（照上游） */
      return false;
   } else {
      assert(modifier == DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED ||
             modifier == DRM_FORMAT_MOD_LINEAR);

      switch (format) {
      case PIPE_FORMAT_R8G8B8_420_UNORM_PACKED:
      case PIPE_FORMAT_R10G10B10_420_UNORM_PACKED:
         /* Those are only supported with AFBC. */
         return false;

      default:
         return true;
      }
   }
}

static unsigned
offset_align_for_mod(unsigned arch, const struct pan_image_props *iprops,
                     unsigned plane_idx)
{
   uint64_t modifier = iprops->modifier;
   enum pipe_format format = iprops->format;

   if (drm_is_afbc(modifier)) {
      return pan_afbc_header_align(arch, modifier);
   } else if (drm_is_afrc(modifier)) {
      return pan_afrc_buffer_alignment_from_modifier(modifier);
   } else {
      assert(modifier == DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED ||
             modifier == DRM_FORMAT_MOD_LINEAR);

      return pan_linear_or_tiled_row_align_req(arch, format, plane_idx);
   }
}

static unsigned
row_align_for_mod(unsigned arch, const struct pan_image_props *iprops,
                  unsigned plane_idx)
{
   uint64_t modifier = iprops->modifier;
   enum pipe_format format = iprops->format;

   if (drm_is_afbc(modifier)) {
      unsigned hdr_row_align =
         pan_afbc_header_row_stride_align(arch, format, modifier);
      unsigned ntiles = hdr_row_align / AFBC_HEADER_BYTES_PER_TILE;
      unsigned sb_width_el = pan_afbc_superblock_width(modifier) /
                             util_format_get_blockwidth(format);

      assert(pan_afbc_superblock_width(modifier) %
                util_format_get_blockwidth(format) ==
             0);
      return ntiles * sb_width_el *
             pan_format_get_plane_blocksize(format, plane_idx);
   } else if (drm_is_afrc(modifier)) {
      unsigned row_align = pan_afrc_buffer_alignment_from_modifier(modifier);
      struct pan_image_block_size tile_size_px =
         pan_afrc_tile_size(format, modifier);

      assert(row_align % tile_size_px.height == 0);
      return row_align / tile_size_px.height;
   } else {
      assert(modifier == DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED ||
             modifier == DRM_FORMAT_MOD_LINEAR);

      unsigned tile_height_el = modifier == DRM_FORMAT_MOD_LINEAR   ? 1
                                : util_format_is_compressed(format) ? 4
                                                                    : 16;

      return DIV_ROUND_UP(offset_align_for_mod(arch, iprops, plane_idx),
                          tile_height_el);
   }
}

static unsigned
default_wsi_row_pitch(unsigned arch, const struct pan_image_props *iprops,
                      unsigned plane_idx)
{
   uint64_t modifier = iprops->modifier;
   enum pipe_format format = iprops->format;
   unsigned fmt_blksz_B = pan_format_get_plane_blocksize(format, plane_idx);
   unsigned width_px =
      util_format_get_plane_width(format, plane_idx, iprops->extent_px.width);

   assert(width_px % util_format_get_blockwidth(format) == 0);

   if (drm_is_afbc(modifier)) {
      unsigned sb_width_el = pan_afbc_superblock_width(modifier) /
                             util_format_get_blockwidth(format);
      unsigned sb_height_el = pan_afbc_superblock_height(modifier) /
                              util_format_get_blockheight(format);
      unsigned ntiles =
         DIV_ROUND_UP(width_px, pan_afbc_superblock_width(modifier));
      unsigned tile_row_size_B =
         sb_width_el * sb_height_el * fmt_blksz_B * ntiles;

      assert(pan_afbc_superblock_width(modifier) %
                util_format_get_blockwidth(format) ==
             0);
      assert(pan_afbc_superblock_height(modifier) %
                util_format_get_blockheight(format) ==
             0);
      assert(tile_row_size_B % pan_afbc_superblock_height(modifier) == 0);
      return tile_row_size_B / pan_afbc_superblock_height(modifier);
   } else if (drm_is_afrc(modifier)) {
      struct pan_image_block_size tile_size =
         pan_afrc_tile_size(format, modifier);
      unsigned afrc_row_stride_B =
         pan_afrc_row_stride(format, modifier, width_px);

      assert(afrc_row_stride_B % tile_size.height == 0);

      return afrc_row_stride_B / tile_size.height;
   } else {
      assert(modifier == DRM_FORMAT_MOD_LINEAR ||
             modifier == DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED);

      unsigned row_pitch_B =
         (width_px / util_format_get_blockwidth(format)) * fmt_blksz_B;
      struct pan_image_block_size tile_size_el = {1, 1};

      if (modifier == DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED) {
         if (util_format_is_compressed(format)) {
            tile_size_el.width = 4;
            tile_size_el.height = 4;
         } else {
            tile_size_el.width = 16;
            tile_size_el.height = 16;
         }
      }

      assert(width_px %
                (util_format_get_blockwidth(format) * tile_size_el.width) ==
             0);

      return row_pitch_B;
   }
}

TEST(WSI, Import)
{
   /* We don't want to spam stderr with failure messages caused by our
    * EXPECT_FALSE() cases. */
   os_set_option("MESA_LOG", "null", false);

   struct pan_image_layout layout;
   for (unsigned i = 0; i < ARRAY_SIZE(archs); i++) {
      unsigned arch = archs[i];
      const struct pan_format *ftable = pan_format_table(arch);
      PAN_SUPPORTED_MODIFIERS(mods);

      for (unsigned m = 0; m < ARRAY_SIZE(mods); m++) {
         for (unsigned fmt = PIPE_FORMAT_NONE + 1; fmt < PIPE_FORMAT_COUNT;
              fmt++) {
            if (!(ftable[fmt].bind & IMAGE_FORMAT))
               continue;


            struct pan_image_props iprops = {
               .modifier = mods[m],
               .format = (enum pipe_format)fmt,
               .extent_px = {
                  .width = IMAGE_WIDTH,
                  .height = IMAGE_HEIGHT,
                  .depth = 1,
               },
               .nr_samples = 1,
               .dim = MALI_TEXTURE_DIMENSION_2D,
               .nr_slices = 1,
               .array_size = 1,
               .crc = false,
            };

            bool supported = true;
            for (unsigned p = 0; p < util_format_get_num_planes(iprops.format);
                 p++) {
               if (!format_can_do_mod(arch, iprops.format, p,
                                      iprops.modifier)) {
                  supported = false;
                  break;
               }
            }

            if (!supported)
               continue;

            if (util_format_is_compressed(iprops.format)) {
               /* We multiply the image extent by the block extent to make sure
                * things are always aligned on a block. */
               iprops.extent_px.width *=
                  util_format_get_blockwidth(iprops.format);
               iprops.extent_px.height *=
                  util_format_get_blockheight(iprops.format);
            }

            for (unsigned p = 0; p < util_format_get_num_planes(iprops.format);
                 p++) {
               unsigned row_align_req_B =
                  row_align_for_mod(arch, &iprops, p);
               unsigned offset_align_req_B =
                  offset_align_for_mod(arch, &iprops, p);
               unsigned default_row_pitch_B =
                  default_wsi_row_pitch(arch, &iprops, p);

               assert(default_row_pitch_B > row_align_req_B);

               if (row_align_req_B > 1) {
                  struct pan_image_layout_constraints wsi_layout = {
                     .wsi_row_pitch_B = default_row_pitch_B + 1,
                     .strict = true,
                  };

                  EXPECT_IMPORT_FAIL(arch, &iprops, p, &wsi_layout, &layout,
                                     "unaligned WSI row pitch");
               }

               if (offset_align_req_B > 1) {
                  struct pan_image_layout_constraints wsi_layout = {
                     .offset_B = 1,
                     .wsi_row_pitch_B = default_row_pitch_B,
                     .strict = true,
                  };

                  EXPECT_IMPORT_FAIL(arch, &iprops, p, &wsi_layout, &layout,
                                     "unaligned WSI offset");
               }

               /* Exact match. */
               struct pan_image_layout_constraints wsi_layout = {
                  .wsi_row_pitch_B = default_row_pitch_B,
                  .strict = true,
               };

               EXPECT_IMPORT_SUCCESS(arch, &iprops, p, &wsi_layout, &layout,
                                     "tightly packed lines");

               wsi_layout.wsi_row_pitch_B =
                  default_row_pitch_B + row_align_req_B;
               EXPECT_IMPORT_SUCCESS(arch, &iprops, p, &wsi_layout, &layout,
                                     "lines with padding");

               wsi_layout.wsi_row_pitch_B =
                  default_row_pitch_B - row_align_req_B;
               EXPECT_IMPORT_FAIL(arch, &iprops, p, &wsi_layout, &layout,
                                  "partially aliased lines");

               wsi_layout.wsi_row_pitch_B = default_row_pitch_B;
               wsi_layout.offset_B = offset_align_req_B;
               EXPECT_IMPORT_SUCCESS(arch, &iprops, p, &wsi_layout, &layout,
                                     "properly aligned offset");
            }
         }
      }
   }
}

TEST(AFBCP, PayloadLayout)
{
   /* Test pan_afbc_payload_layout_packed(). The test data is a dump of the
    * first resource packed when packing is enabled for Weston. */

   unsigned arch = 7;
   enum pipe_format format = PIPE_FORMAT_R8G8B8A8_UNORM;
   uint64_t modifier = DRM_FORMAT_MOD_ARM_AFBC(
      AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 | AFBC_FORMAT_MOD_SPARSE);
   uint32_t uncompressed_size = pan_afbc_payload_uncompressed_size(
      format, modifier);
   const uint32_t nr_blocks = 241;

   static const uint8_t headers[] = {
      0x00, 0x0f, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0xc0, 0x8e, 0x6c, 0xa7, 0xb1, 0x07, 0x00, 0x00,
      0x00, 0x13, 0x00, 0x00, 0x2c, 0x7b, 0x00, 0x00, 0xc0, 0xb2, 0x5d, 0xb7, 0x69, 0x9e, 0xd7, 0x71,
      0x00, 0x17, 0x00, 0x00, 0xc7, 0x78, 0x00, 0x00, 0x00, 0x00, 0x40, 0xbc, 0xcf, 0x07, 0xcb, 0x1e,
      0x00, 0x1b, 0x00, 0x00, 0x7e, 0x7c, 0x00, 0x00, 0x00, 0xa0, 0x3d, 0xca, 0x9b, 0x24, 0xc7, 0x97,
      0x00, 0x1f, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x23, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x27, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x2b, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x2f, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x33, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x37, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x3b, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x3f, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x43, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x47, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x4b, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x4f, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x53, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x57, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x5b, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x5f, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x63, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x67, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x6b, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x6f, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x73, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x77, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x7b, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x7f, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x83, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x87, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x8b, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x8f, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x93, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x97, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x9b, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x9f, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xa3, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xa7, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xab, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xaf, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xb3, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xb7, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xbb, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xbf, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xc3, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xc7, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xcb, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xcf, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xd3, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xd7, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xdb, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xdf, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xe3, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xe7, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xeb, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xef, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xf3, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xf7, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xfb, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xff, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x03, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x07, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x0b, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x0f, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x13, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x17, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x1b, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x1f, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x23, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x27, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x2b, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x2f, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x33, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x37, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x3b, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x3f, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x43, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x47, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x4b, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x4f, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x53, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x57, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x5b, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x5f, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x63, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x67, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x6b, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x6f, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x73, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x77, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x7b, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x7f, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x83, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x87, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x8b, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x8f, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x93, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x97, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x9b, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x9f, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xa3, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xa7, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xab, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xaf, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xb3, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xb7, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xbb, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xbf, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xc3, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xc7, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x50, 0x5e, 0x07, 0x00, 0x00,
      0x00, 0xcb, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x92, 0xe2, 0x78, 0x00,
      0x00, 0xcf, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x92, 0x26, 0x76, 0x00,
      0x00, 0xd3, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x20, 0x72, 0x63, 0x78, 0x00,
      0x00, 0xd7, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x9c, 0x65, 0x79, 0x00,
      0x00, 0xdb, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x70, 0x96, 0xe4, 0x01, 0x00,
      0x00, 0xdf, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x50, 0x96, 0xe4, 0x79, 0x00,
      0x00, 0xe3, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x20, 0x82, 0xe6, 0x78, 0x00,
      0x00, 0xe7, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x30, 0x96, 0x67, 0x79, 0x00,
      0x00, 0xeb, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x79, 0x00,
      0x00, 0xef, 0x01, 0x00, 0x07, 0x00, 0x00, 0x2c, 0x07, 0xaa, 0xe3, 0x79, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xf3, 0x01, 0x00, 0xe3, 0x78, 0x69, 0x18, 0x07, 0x8e, 0xe7, 0x79, 0x00, 0x00, 0x70, 0x9e,
      0x00, 0xf7, 0x01, 0x00, 0x87, 0xca, 0x1e, 0x28, 0x7f, 0x2e, 0x47, 0x73, 0x00, 0x00, 0x30, 0x1e,
      0x00, 0xfb, 0x01, 0x00, 0xad, 0x3e, 0x92, 0x2e, 0x4f, 0xf1, 0x92, 0x72, 0x00, 0x00, 0x80, 0xde,
      0x00, 0xff, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x03, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x07, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x0b, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x0f, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x13, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x17, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x1b, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x1f, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x23, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x27, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x2b, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x2f, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x33, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x37, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x3b, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x3f, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x43, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x47, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x4b, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x4f, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x53, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x57, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x5b, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x5f, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x63, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x67, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x6b, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x6f, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x73, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x77, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x7b, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x7f, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x83, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x87, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x8b, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x8f, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x93, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x97, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x9b, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x9f, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xa3, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xa7, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xab, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xaf, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xb3, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xb7, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xbb, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xbf, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xc3, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xc7, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xcb, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xcf, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xd3, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xd7, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xdb, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xdf, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xe3, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xe7, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xeb, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xef, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xf3, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xf7, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xfb, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xff, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x03, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x07, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x0b, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x0f, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x13, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x17, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x1b, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x1f, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x23, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x27, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x2b, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x2f, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x33, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x37, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x3b, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x3f, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x43, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x47, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x4b, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x4f, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x53, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x57, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x5b, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x5f, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x63, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x67, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x6b, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x6f, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x73, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x77, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x7b, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x7f, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x83, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x87, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x8b, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x8f, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x93, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x97, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x9b, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x9f, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xa3, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xa7, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00, 0x59, 0x62, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xab, 0x03, 0x00, 0xe5, 0x58, 0x9a, 0xa4, 0x58, 0x92, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xaf, 0x03, 0x00, 0x26, 0x76, 0x94, 0xe7, 0x58, 0x92, 0x07, 0x00, 0x00, 0x00, 0x20, 0x8a,
      0x00, 0xb3, 0x03, 0x00, 0x22, 0x49, 0x96, 0xa2, 0x24, 0x82, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xb7, 0x03, 0x00, 0x63, 0x59, 0x7e, 0xe4, 0x41, 0x92, 0xc7, 0x74, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xbb, 0x03, 0x00, 0x5e, 0x78, 0x90, 0x21, 0x49, 0x96, 0x07, 0x00, 0x00, 0x00, 0x80, 0x1d,
      0x00, 0xbf, 0x03, 0x00, 0x64, 0x49, 0x92, 0x65, 0x58, 0x8e, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xc3, 0x03, 0x00, 0xa2, 0x58, 0x9e, 0xa4, 0x08, 0x7e, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xc7, 0x03, 0x00, 0xa0, 0x68, 0x96, 0xa6, 0x39, 0x92, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xcb, 0x03, 0x00, 0xc7, 0x38, 0x1e, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,

      /* Manual addition. All subblocks have a size of 1 and must be converted to uncompressed. */
      0x00, 0x41, 0x10, 0x04, 0x41, 0x10, 0x04, 0x41, 0x10, 0x04, 0x41, 0x10, 0x04, 0x41, 0x10, 0x04,
   };

   static const struct pan_afbc_payload_extent expected_layout[] = {
      { 240,     0 }, { 416,   240 }, { 320,   656 }, { 528,   976 },
      {  16,  1504 }, {  16,  1520 }, {  16,  1536 }, {  16,  1552 },
      {  16,  1568 }, {  16,  1584 }, {  16,  1600 }, {  16,  1616 },
      {  16,  1632 }, {  16,  1648 }, {  16,  1664 }, {  16,  1680 },
      {  16,  1696 }, {  16,  1712 }, {  16,  1728 }, {  16,  1744 },
      {  16,  1760 }, {  16,  1776 }, {  16,  1792 }, {  16,  1808 },
      {  16,  1824 }, {  16,  1840 }, {  16,  1856 }, {  16,  1872 },
      {  16,  1888 }, {  16,  1904 }, {  16,  1920 }, {  16,  1936 },
      {  16,  1952 }, {  16,  1968 }, {  16,  1984 }, {  16,  2000 },
      {  16,  2016 }, {  16,  2032 }, {  16,  2048 }, {  16,  2064 },
      {  16,  2080 }, {  16,  2096 }, {  16,  2112 }, {  16,  2128 },
      {  16,  2144 }, {  16,  2160 }, {  16,  2176 }, {  16,  2192 },
      {  16,  2208 }, {  16,  2224 }, {  16,  2240 }, {  16,  2256 },
      {  16,  2272 }, {  16,  2288 }, {  16,  2304 }, {  16,  2320 },
      {  16,  2336 }, {  16,  2352 }, {  16,  2368 }, {  16,  2384 },
      {  16,  2400 }, {  16,  2416 }, {  16,  2432 }, {  16,  2448 },
      {  16,  2464 }, {  16,  2480 }, {  16,  2496 }, {  16,  2512 },
      {  16,  2528 }, {  16,  2544 }, {  16,  2560 }, {  16,  2576 },
      {  16,  2592 }, {  16,  2608 }, {  16,  2624 }, {  16,  2640 },
      {  16,  2656 }, {  16,  2672 }, {  16,  2688 }, {  16,  2704 },
      {  16,  2720 }, {  16,  2736 }, {  16,  2752 }, {  16,  2768 },
      {  16,  2784 }, {  16,  2800 }, {  16,  2816 }, {  16,  2832 },
      {  16,  2848 }, {  16,  2864 }, {  16,  2880 }, {  16,  2896 },
      {  16,  2912 }, {  16,  2928 }, {  16,  2944 }, {  16,  2960 },
      {  16,  2976 }, {  16,  2992 }, {  16,  3008 }, {  16,  3024 },
      {  16,  3040 }, {  16,  3056 }, {  16,  3072 }, {  16,  3088 },
      {  16,  3104 }, {  16,  3120 }, {  16,  3136 }, {  16,  3152 },
      {  16,  3168 }, {  16,  3184 }, {  80,  3200 }, { 160,  3280 },
      { 160,  3440 }, { 144,  3600 }, { 128,  3744 }, { 128,  3872 },
      { 176,  4000 }, { 160,  4176 }, { 176,  4336 }, {  64,  4512 },
      { 240,  4576 }, { 416,  4816 }, { 320,  5232 }, { 496,  5552 },
      {  16,  6048 }, {  16,  6064 }, {  16,  6080 }, {  16,  6096 },
      {  16,  6112 }, {  16,  6128 }, {  16,  6144 }, {  16,  6160 },
      {  16,  6176 }, {  16,  6192 }, {  16,  6208 }, {  16,  6224 },
      {  16,  6240 }, {  16,  6256 }, {  16,  6272 }, {  16,  6288 },
      {  16,  6304 }, {  16,  6320 }, {  16,  6336 }, {  16,  6352 },
      {  16,  6368 }, {  16,  6384 }, {  16,  6400 }, {  16,  6416 },
      {  16,  6432 }, {  16,  6448 }, {  16,  6464 }, {  16,  6480 },
      {  16,  6496 }, {  16,  6512 }, {  16,  6528 }, {  16,  6544 },
      {  16,  6560 }, {  16,  6576 }, {  16,  6592 }, {  16,  6608 },
      {  16,  6624 }, {  16,  6640 }, {  16,  6656 }, {  16,  6672 },
      {  16,  6688 }, {  16,  6704 }, {  16,  6720 }, {  16,  6736 },
      {  16,  6752 }, {  16,  6768 }, {  16,  6784 }, {  16,  6800 },
      {  16,  6816 }, {  16,  6832 }, {  16,  6848 }, {  16,  6864 },
      {  16,  6880 }, {  16,  6896 }, {  16,  6912 }, {  16,  6928 },
      {  16,  6944 }, {  16,  6960 }, {  16,  6976 }, {  16,  6992 },
      {  16,  7008 }, {  16,  7024 }, {  16,  7040 }, {  16,  7056 },
      {  16,  7072 }, {  16,  7088 }, {  16,  7104 }, {  16,  7120 },
      {  16,  7136 }, {  16,  7152 }, {  16,  7168 }, {  16,  7184 },
      {  16,  7200 }, {  16,  7216 }, {  16,  7232 }, {  16,  7248 },
      {  16,  7264 }, {  16,  7280 }, {  16,  7296 }, {  16,  7312 },
      {  16,  7328 }, {  16,  7344 }, {  16,  7360 }, {  16,  7376 },
      {  16,  7392 }, {  16,  7408 }, {  16,  7424 }, {  16,  7440 },
      {  16,  7456 }, {  16,  7472 }, {  16,  7488 }, {  16,  7504 },
      {  16,  7520 }, {  16,  7536 }, {  16,  7552 }, {  16,  7568 },
      {  16,  7584 }, {  16,  7600 }, {  16,  7616 }, {  16,  7632 },
      {  16,  7648 }, {  16,  7664 }, {  16,  7680 }, {  16,  7696 },
      {  16,  7712 }, {  16,  7728 }, { 112,  7744 }, { 304,  7856 },
      { 336,  8160 }, { 272,  8496 }, { 288,  8768 }, { 288,  9056 },
      { 304,  9344 }, { 288,  9648 }, { 304,  9936 }, {  96, 10240 },

      /* Manual addition. See headers. */
      {  16 * uncompressed_size, 10240 + 96 },
   };

   const uint32_t expected_body_size = 10240 + 96 + 16 * uncompressed_size;

   struct pan_afbc_payload_extent layout[nr_blocks] = { { 0, 0 }, };
   uint32_t body_size = 0;

   body_size = pan_afbc_payload_layout_packed(
      arch, (struct pan_afbc_headerblock *)headers, layout, nr_blocks, format,
      modifier);

   ASSERT_EQ(body_size, expected_body_size);

   for (unsigned i = 0; i < nr_blocks; i++) {
      ASSERT_EQ(layout[i].size, expected_layout[i].size);
      ASSERT_EQ(layout[i].offset, expected_layout[i].offset);
   }
}

/* ---- AFBC 主表面布局算例 --------------------------------------------------------
 * 宽高是开发板实测的常见模式与两个最小尺寸（1920x1080、3840x2160、2560x1440、
 * 1280x720、1366x768、17x17、16x16），内核单测用同一组数。四个量按下列公式算出：
 * Wb = ⌈宽/16⌉、Hb = ⌈高/16⌉；行距 = Wb × 64；头长 = Wb × Hb × 16；
 * 数据区偏移 = 头长按 128 向上对齐；总长 = 偏移 + Wb × Hb × 1024。
 * 四个量都由 panfrost 自己的布局初始化重算，G610 是 v10（arch = 10）。
 * R10G10B10A2_UNORM 同为每像素 4 字节，布局与 B8G8R8A8_UNORM 逐字节相同。 */
static const uint64_t afbc_primary_modifier =
   DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 |
                           AFBC_FORMAT_MOD_YTR | AFBC_FORMAT_MOD_SPARSE);

/* 修饰符字面量：DRM_FORMAT_MOD_VENDOR_ARM(0x08) + 16x16(1) + YTR(1<<4)
 * + SPARSE(1<<6) = 0x51。[参考: include/drm-uapi/drm_fourcc.h] */
static_assert(afbc_primary_modifier == 0x0800000000000051ull,
              "AFBC primary modifier must match the kernel surface modifier");

struct afbc_primary_example {
   unsigned width, height;
   uint32_t wsi_row_pitch_B;
   uint32_t header_size_B;
   uint32_t body_offset_B;
   uint64_t total_size_B;
};

/* 开发板实测宽高 + 按上面公式算出的数值（行距、头长、总长），偏移按公式补齐。 */
static const struct afbc_primary_example afbc_primary_examples[] = {
   { 1920, 1080,  7680, 130560, 130560,  8486400 },
   { 3840, 2160, 15360, 518400, 518400, 33696000 },
   { 2560, 1440, 10240, 230400, 230400, 14976000 },
   { 1280,  720,  5120,  57600,  57600,  3744000 },
   { 1366,  768,  5504,  66048,  66048,  4293120 },
   {   17,   17,   128,     64,    128,     4224 },
   {   16,   16,    64,     16,    128,     1152 },
};

static bool
afbc_primary_layout_init(enum pipe_format format,
                         const struct afbc_primary_example *c,
                         uint64_t modifier,
                         struct pan_image_layout *layout,
                         uint32_t *wsi_row_pitch_B)
{
   struct pan_image_plane plane = {};
   struct pan_image img = {
      .props = {
         .modifier = modifier,
         .format = format,
         .extent_px = { .width = c->width, .height = c->height, .depth = 1 },
         .nr_samples = 1,
         .dim = MALI_TEXTURE_DIMENSION_2D,
         .nr_slices = 1,
         .array_size = 1,
      },
      .mod_handler = pan_mod_get_handler(10, modifier),
   };
   img.planes[0] = &plane;

   if (!img.mod_handler ||
       !pan_image_layout_init(10, &img, 0, NULL))
      return false;

   *layout = plane.layout;
   *wsi_row_pitch_B = pan_image_get_wsi_row_pitch(&img, 0, 0);
   return true;
}

static void
check_afbc_primary_examples(enum pipe_format format)
{
   for (unsigned i = 0; i < ARRAY_SIZE(afbc_primary_examples); ++i) {
      const struct afbc_primary_example *c = &afbc_primary_examples[i];
      struct pan_image_layout l = {};
      uint32_t wsi = 0;

      ASSERT_TRUE(afbc_primary_layout_init(format, c, afbc_primary_modifier,
                                           &l, &wsi))
         << "example " << i << ": " << c->width << "x" << c->height;
      EXPECT_EQ(wsi, c->wsi_row_pitch_B);
      EXPECT_EQ(l.slices[0].afbc.header.surface_size_B, c->header_size_B);
      EXPECT_EQ(pan_afbc_body_offset(10, afbc_primary_modifier,
                                     l.slices[0].afbc.header.surface_size_B),
                c->body_offset_B);
      EXPECT_EQ(l.slices[0].size_B, c->total_size_B);

      /* 总长 = 数据区偏移 + 数据区长（Wb × Hb × 1024 字节）。 */
      const unsigned wb = (c->width + 15) / 16;
      const unsigned hb = (c->height + 15) / 16;
      EXPECT_EQ(l.slices[0].size_B,
                (uint64_t)c->body_offset_B + (uint64_t)wb * hb * 1024);
   }
}

TEST(AFBCLayout, PrimaryExamplesB8G8R8A8)
{
   check_afbc_primary_examples(PIPE_FORMAT_B8G8R8A8_UNORM);
}

TEST(AFBCLayout, PrimaryExamplesR10G10B10A2)
{
   check_afbc_primary_examples(PIPE_FORMAT_R10G10B10A2_UNORM);
}

TEST(AFBCLayout, PrimaryModifierAndFormat)
{
   /* 算例只认 16x16 | YTR | SPARSE 这一种修饰符；SPLIT、TILED、32x8 与
    * INVALID 的字面量都不同，内核与前端都不认它们做扫描。 */
   EXPECT_EQ(afbc_primary_modifier, 0x0800000000000051ull);
   EXPECT_NE(afbc_primary_modifier,
             DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 |
                                     AFBC_FORMAT_MOD_SPLIT | AFBC_FORMAT_MOD_SPARSE |
                                     AFBC_FORMAT_MOD_YTR));
   EXPECT_NE(afbc_primary_modifier,
             DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 |
                                     AFBC_FORMAT_MOD_TILED | AFBC_FORMAT_MOD_SPARSE |
                                     AFBC_FORMAT_MOD_YTR));
   EXPECT_NE(afbc_primary_modifier,
             DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_32x8 |
                                     AFBC_FORMAT_MOD_SPARSE | AFBC_FORMAT_MOD_YTR));
   EXPECT_NE(afbc_primary_modifier, DRM_FORMAT_MOD_INVALID);

   /* 两种算例格式能作 AFBC，格式表里没有的格式不行。 */
   EXPECT_TRUE(pan_afbc_supports_format(10, PIPE_FORMAT_B8G8R8A8_UNORM));
   EXPECT_TRUE(pan_afbc_supports_format(10, PIPE_FORMAT_R10G10B10A2_UNORM));
   EXPECT_FALSE(pan_afbc_supports_format(10, PIPE_FORMAT_NONE));
}
