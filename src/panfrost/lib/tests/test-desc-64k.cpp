/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 64 KiB 交错布局（DRM_FORMAT_MOD_ARM_INTERLEAVED_64K）的描述符核对：经 v10 修饰符
 * 处理表项的发射函数写纹理平面与颜色、深度、模板目标，再按打包结构解包，核对布局
 * 字段（clump_ordering 或 block_format 为 8，指针、行距、面距、大小等于布局值）。
 * 期望值按 pan_mod.c 的 64K 布局规则算出（块宽高只按块字节数取，行距 = 宽方向块数
 * × 65536，面距 = 高方向块数 × 行距），与 test-layout.cpp 的 64K 用例同一套数值；
 * 各级的起点、字节数、行距与面距都按这条规则逐级累加（前级字节数 = 高方向块数 ×
 * 行距，级与级首尾相接），不依赖外部脚本。
 * Mali-G610 是 v10。电脑上只能核打包的字段值，硬件按这些字段寻址的结果要在开发板
 * 上验证。
 *
 * 发射函数经处理表的函数指针调用：pan_desc.h 与 pan_texture.h 没有 C 链接声明，
 * 从 C++ 直接调 GENX 函数会按 C++ 名字修饰去找符号。解包在 test-desc-64k-unpack.c
 * （见 test-desc-64k.h）。这里定义 PAN_ARCH 只为取得 pan_desc.h 中 v10 的结构定义。
 * 文档：VK-DEV-SPARS
 */

#define PAN_ARCH 10

#include "genxml/gen_macros.h"

#include "pan_desc.h"
#include "pan_image.h"
#include "pan_layout.h"
#include "pan_mod.h"
#include "test-desc-64k.h"

#include <gtest/gtest.h>

#define IL64K_TILE 0x10000u
/* 平面基址取一个 64 KiB 对齐、高 32 位不为 0 的值，核对 64 位指针整段写入 */
#define IL64K_BASE 0x100000000ull

struct il64k_image {
   struct pan_image_plane plane;
   struct pan_image image;
};

static bool
il64k_image_init(struct il64k_image *img, enum pipe_format format,
                 unsigned width, unsigned height, unsigned levels,
                 unsigned layers)
{
   memset(img, 0, sizeof(*img));
   img->image.props.modifier = DRM_FORMAT_MOD_ARM_INTERLEAVED_64K;
   img->image.props.format = format;
   img->image.props.extent_px.width = width;
   img->image.props.extent_px.height = height;
   img->image.props.extent_px.depth = 1;
   img->image.props.nr_samples = 1;
   img->image.props.dim = MALI_TEXTURE_DIMENSION_2D;
   img->image.props.nr_slices = levels;
   img->image.props.array_size = layers;
   img->image.mod_handler =
      pan_mod_get_handler(PAN_ARCH, DRM_FORMAT_MOD_ARM_INTERLEAVED_64K);
   img->image.planes[0] = &img->plane;
   img->plane.base = IL64K_BASE;

   if (!img->image.mod_handler)
      return false;

   return pan_image_layout_init(PAN_ARCH, &img->image, 0, NULL);
}

static void
il64k_view_init(struct pan_image_view *view, struct il64k_image *img,
                unsigned level)
{
   memset(view, 0, sizeof(*view));
   view->format = img->image.props.format;
   view->dim = MALI_TEXTURE_DIMENSION_2D;
   view->first_level = level;
   view->last_level = level;
   view->first_layer = 0;
   view->last_layer = img->image.props.array_size - 1;
   view->swizzle[0] = PIPE_SWIZZLE_X;
   view->swizzle[1] = PIPE_SWIZZLE_Y;
   view->swizzle[2] = PIPE_SWIZZLE_Z;
   view->swizzle[3] = PIPE_SWIZZLE_W;
   view->planes[0].image = &img->image;
   view->planes[0].plane_idx = 0;
   view->nr_samples = 1;
}

/* 处理表项的四个发射函数都已填上，枚举值与上游 genxml 相同 */
TEST(Interleaved64kDesc, HandlerAndEnums)
{
   const struct pan_mod_handler *h =
      pan_mod_get_handler(PAN_ARCH, DRM_FORMAT_MOD_ARM_INTERLEAVED_64K);

   ASSERT_NE(h, nullptr);
   EXPECT_NE(h->emit_tex_payload_entry, nullptr);
   EXPECT_NE(h->emit_color_attachment, nullptr);
   EXPECT_NE(h->emit_zs_attachment, nullptr);
   EXPECT_NE(h->emit_s_attachment, nullptr);

   EXPECT_EQ(il64k_v10_block_format_interleaved_64k(), 8u);
   EXPECT_EQ(il64k_v10_clump_ordering_interleaved_64k(), 8u);
}

/* 开发板实测输入：D3D12 保留纹理 Format=71（BC1_UNORM）2048x2048 12 级，PanVK
 * 格式查询 format=133（BC1_RGBA_UNORM_BLOCK）同一尺寸。块 512x256 像素。
 * 第 0 级 4x8 块：起点 0、行距 0x40000、字节数 0x200000；第 1 级 2x4 块：
 * 起点 0x200000、行距 0x20000、字节数 0x80000。二维单采样纹理的平面层距字段
 * 写 0（与线性、U 形交错同一取法）。 */
TEST(Interleaved64kDesc, TexturePlaneBC1Board)
{
   struct il64k_image img;
   ASSERT_TRUE(il64k_image_init(&img, PIPE_FORMAT_DXT1_RGBA, 2048, 2048, 12, 1));

   const struct {
      unsigned level;
      uint64_t offset, size;
      uint32_t row_stride;
      unsigned width, height;
   } cases[] = {
      {0, 0x0, 0x200000, 0x40000, 2048, 2048},
      {1, 0x200000, 0x80000, 0x20000, 1024, 1024},
      {3, 0x2a0000, IL64K_TILE, IL64K_TILE, 256, 256},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      struct pan_image_view view;
      il64k_view_init(&view, &img, cases[i].level);

      alignas(64) uint8_t payload[256] = {};
      void *cursor = payload;
      img.image.mod_handler->emit_tex_payload_entry(&view, cases[i].level, 0, 0,
                                                    &cursor);
      EXPECT_EQ((unsigned)((uint8_t *)cursor - payload), il64k_v10_plane_size());

      struct il64k_plane_fields p;
      il64k_v10_unpack_generic_plane(payload, &p);
      EXPECT_EQ(p.clump_ordering, il64k_v10_clump_ordering_interleaved_64k())
         << "level " << cases[i].level;
      EXPECT_EQ(p.pointer, IL64K_BASE + cases[i].offset)
         << "level " << cases[i].level;
      EXPECT_EQ(p.size, cases[i].size) << "level " << cases[i].level;
      EXPECT_EQ(p.row_stride, cases[i].row_stride)
         << "level " << cases[i].level;
      EXPECT_EQ(p.slice_stride, 0u) << "level " << cases[i].level;
      EXPECT_EQ(p.width, cases[i].width) << "level " << cases[i].level;
      EXPECT_EQ(p.height, cases[i].height) << "level " << cases[i].level;
   }
}

/* 颜色目标：R8G8B8A8_UNORM 512x512 1 级 layers 层。块 128x128 像素，4x4 块：
 * 行距 0x40000、面距 0x100000、层距 0x100000。第 n 层的基址在第 0 层之后 n 个层距。 */
static void
il64k_check_color_attachment(unsigned layers)
{
   struct il64k_image img;
   ASSERT_TRUE(
      il64k_image_init(&img, PIPE_FORMAT_R8G8B8A8_UNORM, 512, 512, 1, layers));
   ASSERT_EQ(img.plane.layout.array_stride_B, 0x100000u);

   struct pan_image_view view;
   il64k_view_init(&view, &img, 0);

   struct pan_fb_info fb;
   memset(&fb, 0, sizeof(fb));
   fb.width = 512;
   fb.height = 512;
   fb.nr_samples = 1;
   fb.rt_count = 1;
   fb.rts[0].view = &view;
   fb.tile_size = 16 * 16;

   for (unsigned layer = 0; layer < layers; layer++) {
      alignas(64) uint8_t payload[256] = {};
      ASSERT_LE(il64k_v10_rt_size(), sizeof(payload));
      img.image.mod_handler->emit_color_attachment(&fb, 0, layer, 0, payload);

      struct il64k_target_fields rt;
      il64k_v10_unpack_rgb_rt(payload, &rt);
      EXPECT_EQ(rt.write_enable, 1u) << "layer " << layer;
      EXPECT_EQ(rt.block_format, il64k_v10_block_format_interleaved_64k())
         << "layer " << layer;
      EXPECT_EQ(rt.msaa, il64k_v10_msaa_single()) << "layer " << layer;
      EXPECT_EQ(rt.base, IL64K_BASE + layer * 0x100000ull) << "layer " << layer;
      EXPECT_EQ(rt.row_stride, 0x40000u) << "layer " << layer;
      EXPECT_EQ(rt.surface_stride, 0x100000u) << "layer " << layer;
   }
}

/* 开发板实测输入：vkcompute -sparse 的稀疏图像，R8G8B8A8_UNORM 512x512 1 级 1 层 */
TEST(Interleaved64kDesc, ColorAttachmentBoard)
{
   il64k_check_color_attachment(1);
}

/* 2 层：第 1 层的基址按层距前移 */
TEST(Interleaved64kDesc, ColorAttachmentTwoLayers)
{
   il64k_check_color_attachment(2);
}

/* 深度目标：D32_SFLOAT 512x512 1 级，块 128x128 像素，4x4 块：行距 0x40000、
 * 面距 0x100000 */
TEST(Interleaved64kDesc, DepthAttachment)
{
   struct il64k_image img;
   ASSERT_TRUE(il64k_image_init(&img, PIPE_FORMAT_Z32_FLOAT, 512, 512, 1, 1));

   struct pan_image_view view;
   il64k_view_init(&view, &img, 0);

   struct pan_fb_info fb;
   memset(&fb, 0, sizeof(fb));
   fb.zs.view.zs = &view;

   alignas(64) uint8_t payload[256] = {};
   ASSERT_LE(il64k_v10_zs_target_size(), sizeof(payload));
   img.image.mod_handler->emit_zs_attachment(&fb, 0, payload);

   struct il64k_target_fields zs;
   il64k_v10_unpack_zs_target(payload, &zs);
   EXPECT_EQ(zs.block_format, il64k_v10_block_format_interleaved_64k());
   EXPECT_EQ(zs.write_format, il64k_v10_zs_format_d32());
   EXPECT_EQ(zs.msaa, il64k_v10_msaa_single());
   EXPECT_EQ(zs.base, IL64K_BASE);
   EXPECT_EQ(zs.row_stride, 0x40000u);
   EXPECT_EQ(zs.surface_stride, 0x100000u);
}

/* 模板目标：S8_UINT 512x512 1 级，块 256x256 像素，2x2 块：行距 0x20000、
 * 面距 0x40000 */
TEST(Interleaved64kDesc, StencilAttachment)
{
   struct il64k_image img;
   ASSERT_TRUE(il64k_image_init(&img, PIPE_FORMAT_S8_UINT, 512, 512, 1, 1));

   struct pan_image_view view;
   il64k_view_init(&view, &img, 0);

   struct pan_fb_info fb;
   memset(&fb, 0, sizeof(fb));
   fb.zs.view.s = &view;

   alignas(64) uint8_t payload[256] = {};
   ASSERT_LE(il64k_v10_s_target_size(), sizeof(payload));
   img.image.mod_handler->emit_s_attachment(&fb, 0, payload);

   struct il64k_target_fields s;
   il64k_v10_unpack_s_target(payload, &s);
   EXPECT_EQ(s.block_format, il64k_v10_block_format_interleaved_64k());
   EXPECT_EQ(s.write_format, il64k_v10_s_format_s8());
   EXPECT_EQ(s.msaa, il64k_v10_msaa_single());
   EXPECT_EQ(s.base, IL64K_BASE);
   EXPECT_EQ(s.row_stride, 0x20000u);
   EXPECT_EQ(s.surface_stride, 0x40000u);
}
