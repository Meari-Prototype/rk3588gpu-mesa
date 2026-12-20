/*
 * Copyright (C) 2026 Collabora, Ltd.
 * SPDX-License-Identifier: MIT
 *
 * 显式层距导入的布局核对：二维数组（R8、R8G8）在给定行距、偏移与层距时，
 * 每层的偏移与总大小按显式值落位；层距小于自然层大小、或层距不满足层起点
 * 对齐时导入失败。行距与偏移仍走既有的显式布局核对，本文件只针对层距。
 * 文档：VID-D11V-FMT
 */

#include "pan_image.h"
#include "pan_layout.h"
#include "pan_mod.h"

#include "util/os_misc.h"

#include <gtest/gtest.h>

static bool
explicit_layout_init(unsigned arch, const struct pan_image_props *props,
                     unsigned plane_idx,
                     const struct pan_image_layout_constraints *wsi_layout,
                     struct pan_image_layout *layout)
{
   struct pan_image_plane plane = {
   };
   struct pan_image img = {
      .props = *props,
      .mod_handler = pan_mod_get_handler(arch, props->modifier),
   };

   img.planes[plane_idx] = &plane;

   if (!pan_image_layout_init(arch, &img, plane_idx, wsi_layout))
      return false;

   *layout = plane.layout;
   return true;
}

/* 一层的自然字节数：线性单层 = 行距 × 高，按 64 B 取整。与 pan_mod 的
 * linear 路线一致，测试自己算，不从被测代码读回来。 */
static uint64_t
natural_layer_bytes(uint32_t row_pitch_B, uint32_t height_px)
{
   uint64_t raw = (uint64_t)row_pitch_B * height_px;

   return (raw + 63) & ~63ull;
}

struct array_case {
   enum pipe_format format;
   unsigned width_px;
   unsigned height_px;
   unsigned array_size;
   uint32_t row_pitch_B;
   uint32_t offset_B;
};

/* 给定显式层距，核对首层偏移、层距、逐层起点与总大小。每层起点由驱动按
 * "首层偏移 + 层号 × 层距"落位（见 pan_resource.c 的 array_stride 用法），
 * 首层偏移与层距核对了，即核对了每一层的偏移。 */
static void
expect_array(const struct array_case *c, uint64_t array_stride_B)
{
   struct pan_image_props props = {
      .modifier = DRM_FORMAT_MOD_LINEAR,
      .format = c->format,
      .extent_px = {
         .width = c->width_px,
         .height = c->height_px,
         .depth = 1,
      },
      .nr_samples = 1,
      .dim = MALI_TEXTURE_DIMENSION_2D,
      .nr_slices = 1,
      .array_size = c->array_size,
   };
   struct pan_image_layout_constraints wsi = {
      .offset_B = c->offset_B,
      .wsi_row_pitch_B = c->row_pitch_B,
      .wsi_array_stride_B = array_stride_B,
   };
   struct pan_image_layout layout = {};

   ASSERT_TRUE(explicit_layout_init(7, &props, 0, &wsi, &layout));

   uint64_t layer_bytes = natural_layer_bytes(c->row_pitch_B, c->height_px);

   /* 首层偏移取调用方给的偏移，层距取调用方给的显式层距。 */
   EXPECT_EQ(layout.slices[0].offset_B, (uint64_t)c->offset_B);
   EXPECT_EQ(layout.slices[0].size_B, layer_bytes);
   EXPECT_EQ(layout.array_stride_B, array_stride_B);

   /* 最后一层只取到它自己的自然大小，总大小不含尾部填充。 */
   uint64_t want = (uint64_t)(c->array_size - 1) * array_stride_B + layer_bytes;

   EXPECT_EQ(layout.data_size_B, want);
}

/* 层距等于自然层大小：逐层首尾相接。 */
TEST(Layout, ExplicitArrayStrideEqual)
{
   os_set_option("MESA_LOG", "null", false);

   const struct array_case r8 = {
      .format = PIPE_FORMAT_R8_UNORM,
      .width_px = 16, .height_px = 16, .array_size = 3,
      .row_pitch_B = 64, .offset_B = 0,
   };
   expect_array(&r8, natural_layer_bytes(r8.row_pitch_B, r8.height_px));

   const struct array_case r8g8 = {
      .format = PIPE_FORMAT_R8G8_UNORM,
      .width_px = 16, .height_px = 16, .array_size = 4,
      .row_pitch_B = 128, .offset_B = 0,
   };
   expect_array(&r8g8, natural_layer_bytes(r8g8.row_pitch_B, r8g8.height_px));
}

/* 层距大于自然层大小：层之间留出填充，总大小仍按层距铺开。非零偏移时首层
 * 从偏移起，逐层再按层距推进。 */
TEST(Layout, ExplicitArrayStrideGreater)
{
   os_set_option("MESA_LOG", "null", false);

   const struct array_case r8 = {
      .format = PIPE_FORMAT_R8_UNORM,
      .width_px = 16, .height_px = 16, .array_size = 3,
      .row_pitch_B = 64, .offset_B = 0,
   };
   expect_array(&r8, 2048u);

   const struct array_case r8g8 = {
      .format = PIPE_FORMAT_R8G8_UNORM,
      .width_px = 16, .height_px = 16, .array_size = 4,
      .row_pitch_B = 128, .offset_B = 4096,
   };
   expect_array(&r8g8, 4096u);
}

/* 层距小于自然层大小、或不满足 64 B 层对齐时，导入失败。 */
TEST(Layout, ExplicitArrayStrideFail)
{
   /* EXPECT_FALSE 路径会触发被测代码的日志，静音之。 */
   os_set_option("MESA_LOG", "null", false);

   const struct pan_image_props r8 = {
      .modifier = DRM_FORMAT_MOD_LINEAR,
      .format = PIPE_FORMAT_R8_UNORM,
      .extent_px = { .width = 16, .height = 16, .depth = 1 },
      .nr_samples = 1,
      .dim = MALI_TEXTURE_DIMENSION_2D,
      .nr_slices = 1,
      .array_size = 3,
   };
   struct pan_image_layout layout = {};

   /* 自然层大小 1024：层距小于它，相邻层会重叠。 */
   const struct pan_image_layout_constraints less = {
      .offset_B = 0, .wsi_row_pitch_B = 64, .wsi_array_stride_B = 512,
   };
   EXPECT_FALSE(explicit_layout_init(7, &r8, 0, &less, &layout));

   /* 不小于自然层大小但不满足 64 B 层对齐（1056 % 64 = 32）。 */
   const struct pan_image_layout_constraints unaligned = {
      .offset_B = 0, .wsi_row_pitch_B = 64, .wsi_array_stride_B = 1056,
   };
   EXPECT_FALSE(explicit_layout_init(7, &r8, 0, &unaligned, &layout));

   /* R8G8：自然层大小 2048，层距小于它。 */
   struct pan_image_props r8g8 = r8;
   r8g8.format = PIPE_FORMAT_R8G8_UNORM;

   const struct pan_image_layout_constraints r8g8_less = {
      .offset_B = 0, .wsi_row_pitch_B = 128, .wsi_array_stride_B = 1024,
   };
   EXPECT_FALSE(explicit_layout_init(7, &r8g8, 0, &r8g8_less, &layout));
}

/* 显式层距没有上界：257 层、层距 2^56 时"256 × 层距"在 64 位下回绕成 0，总大小
 * 会算成一层的 1024 字节。这种层距按不可信输入拒绝；不回绕的大层距正常落位。 */
TEST(Layout, ExplicitArrayStrideOverflow)
{
   os_set_option("MESA_LOG", "null", false);

   struct pan_image_props r8 = {
      .modifier = DRM_FORMAT_MOD_LINEAR,
      .format = PIPE_FORMAT_R8_UNORM,
      .extent_px = { .width = 16, .height = 16, .depth = 1 },
      .nr_samples = 1,
      .dim = MALI_TEXTURE_DIMENSION_2D,
      .nr_slices = 1,
      .array_size = 257,
   };
   const struct pan_image_layout_constraints wrap = {
      .offset_B = 0, .wsi_row_pitch_B = 64, .wsi_array_stride_B = 1ull << 56,
   };
   struct pan_image_layout layout = {};

   EXPECT_FALSE(explicit_layout_init(7, &r8, 0, &wrap, &layout));

   /* 2 层、层距 2^62：总大小 2^62 + 1024，不回绕 */
   r8.array_size = 2;
   const struct pan_image_layout_constraints big = {
      .offset_B = 0, .wsi_row_pitch_B = 64, .wsi_array_stride_B = 1ull << 62,
   };
   ASSERT_TRUE(explicit_layout_init(7, &r8, 0, &big, &layout));
   EXPECT_EQ(layout.data_size_B, (1ull << 62) + 1024);

   /* 0 层：拒绝，不按"层数 - 1"回绕 */
   r8.array_size = 0;
   EXPECT_FALSE(explicit_layout_init(7, &r8, 0, &big, &layout));
}
