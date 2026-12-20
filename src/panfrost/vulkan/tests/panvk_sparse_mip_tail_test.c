/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 稀疏驻留图像 mip 尾的主机单测：修饰符选择、布局与 mip 尾三步接起来测。
 *
 * 1. 修饰符：照 panvk_image.c 的 panvk_image_find_mod_in_list 与
 *    panvk_image_mod_unusable_reason，按 PAN_SUPPORTED_MODIFIERS 的次序、先只取最优
 *    再放宽，逐个交 panvk_image_mod_rules_check；规则交处理表再判（CHECK_HANDLER）
 *    的修饰符交 pan_image_test_props（v10 Mali-G610，用途照 get_iusage：带稀疏驻留
 *    位时置 standard_sparse_mapping_granularity）。用途与创建标志取 panvk_image_init
 *    补过元操作之后的值。稀疏驻留图像只选 64 KiB 交错布局，不带稀疏驻留位的图像不选。
 * 2. 布局：取 pan_image_layout_init 的真实结果，修饰符用第 1 步选出的那个，约束与
 *    panvk_image.c 建稀疏驻留图像时相同（层距按 64 KiB 对齐）。
 * 3. mip 尾：交 panvk_sparse_ops_mip_tail。期望值按 64K 布局与 Vulkan 规范的
 *    ALIGNED_MIP_SIZE 规则（sparsemem.adoc 的规则）：第一个宽或高不是块形状
 *    整数倍的级起进尾，尾的偏移是该级的偏移，大小是层距减去偏移，步长是层距；没有
 *    这样的级时起点等于级数、另三项为 0。
 *
 * 期望值按上游 64K 布局规则算出：每级
 * nx = ceil(宽 / 块像素宽)、ny = ceil(高 / 块像素高)，行距 = nx x 65536，
 * 级字节数 = ny x 行距，各级首尾相接，层距按 64 KiB 向上取整。
 *
 * 开发板实测输入：vkcompute -sparse 的 R8G8B8A8_UNORM 512x512 1 级 1 层 OPTIMAL，
 * 用途 TRANSFER_SRC | TRANSFER_DST（补元操作用途后加上 COLOR_ATTACHMENT 与
 * SAMPLED）；d3d12probe -tile 的 BC1（VK_FORMAT_BC1_RGBA_UNORM_BLOCK = 133）
 * 2048x2048 12 级，flags=0x3（SPARSE_BINDING | SPARSE_RESIDENCY），usage=0x7
 * （TRANSFER_SRC | TRANSFER_DST | SAMPLED），驱动补 MUTABLE_FORMAT 与
 * BLOCK_TEXEL_VIEW_COMPATIBLE。
 *
 * 最后一组把开发板两幅图像的真实布局交 panvk_sparse_ops_image_block，核对块换算
 * 读到的级起点、块行距与层距（偏移 = 级起点 + (块行 × 每行块数 + 块列) × 65536，
 * 每行块数 = ceil(宽 / 块像素宽)；越过块网格按 x 拒绝）。
 */
// 文档：VK-DEV-SPARS

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "drm-uapi/drm_fourcc.h"
#include "pan_format.h"
#include "pan_image.h"
#include "pan_layout.h"
#include "pan_mod.h"
#include "panvk_image_mod_rules.h"
#include "panvk_sparse_ops.h"

#include "util/format/u_format.h"
#include "util/u_math.h"

#define BLOCK_BYTES 0x10000u

/* Mali-G610 的 GPU ID，pan_arch 取 10 */
#define TEST_GPU_ID 0xa8670005u

static int failures;
/* mip 尾一项的失败数（单独计数，失败行另行汇总） */
static int tail_failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

#define CHECK_TAIL(cond, ...)                                                  \
   do {                                                                        \
      if (!(cond))                                                             \
         tail_failures++;                                                      \
      CHECK(cond, __VA_ARGS__);                                                \
   } while (0)

#define SPARSE_RESIDENCY                                                       \
   (VK_IMAGE_CREATE_SPARSE_BINDING_BIT | VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT)

/* 补元操作后的颜色图像用途：传输目的补 COLOR_ATTACHMENT，COLOR_ATTACHMENT 补
 * SAMPLED（panvk_image_pre_mod_select_meta_adjustments） */
#define COLOR_XFER_USAGE                                                       \
   (VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |        \
    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT)

/* 补元操作后的深度图像用途：传输目的补 DEPTH_STENCIL_ATTACHMENT，深度附件补
 * SAMPLED */
#define DEPTH_XFER_USAGE                                                       \
   (VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |        \
    VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT)

struct level_expect {
   uint64_t offset;
   uint64_t size;
   uint64_t row_stride;
};

struct tail_case {
   const char *name;
   enum pipe_format format;
   uint32_t width, height, levels, layers;
   uint32_t block_w, block_h; /* 标准块形状，纹素 */
   uint32_t usage;            /* 补元操作之后的用途 */
   uint32_t create_flags;     /* 补元操作之后的创建标志 */
   uint64_t expect_mod;       /* 期望选出的修饰符 */
   const struct level_expect *expect_levels; /* 逐级期望，levels 项 */
   uint64_t expect_array_stride;
   struct panvk_sparse_mip_tail expect;
};

/* 照 panvk_image.c 的 get_iusage 取处理表的用途 */
static struct pan_image_usage
iusage_of(uint32_t usage, uint32_t create_flags)
{
   struct pan_image_usage iusage = {0};

   if (usage & (VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT))
      iusage.bind |= PAN_BIND_SAMPLER_VIEW;
   if (usage & VK_IMAGE_USAGE_STORAGE_BIT)
      iusage.bind |= PAN_BIND_STORAGE_IMAGE;
   if (usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)
      iusage.bind |= PAN_BIND_DEPTH_STENCIL;
   if (usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
      iusage.bind |= PAN_BIND_RENDER_TARGET;

   iusage.standard_sparse_mapping_granularity =
      (create_flags & VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT) != 0;
   return iusage;
}

/* 照 panvk_image_find_mod_in_list 与 panvk_image_mod_unusable_reason 选修饰符：
 * 第一轮只取最优、第二轮放宽；规则放行（USABLE）的直接选中，交处理表
 * （CHECK_HANDLER）的按 pan_image_test_props 的结果。找不到回
 * DRM_FORMAT_MOD_INVALID。 */
static uint64_t
select_mod(const struct panvk_image_mod_facts *facts, enum pipe_format format,
           uint32_t width, uint32_t height, uint32_t levels, uint32_t layers,
           uint32_t samples)
{
   PAN_SUPPORTED_MODIFIERS(mods);
   struct pan_kmod_dev_props dprops = {0};
   const struct pan_image_usage iusage =
      iusage_of(facts->usage, facts->create_flags);

   dprops.gpu_id = TEST_GPU_ID;

   for (unsigned pass = 0; pass < 2; pass++) {
      for (unsigned i = 0; i < sizeof(mods) / sizeof(mods[0]); i++) {
         const char *reason = NULL;

         switch (panvk_image_mod_rules_check(facts, mods[i], &reason)) {
         case PANVK_IMAGE_MOD_RULE_REJECT:
            continue;
         case PANVK_IMAGE_MOD_RULE_USABLE:
            return mods[i];
         case PANVK_IMAGE_MOD_RULE_CHECK_HANDLER:
            break;
         }

         const struct pan_image_props iprops = {
            .modifier = mods[i],
            .format = format,
            .dim = MALI_TEXTURE_DIMENSION_2D,
            .extent_px = {.width = width, .height = height, .depth = 1},
            .array_size = layers,
            .nr_samples = samples,
            .nr_slices = levels,
         };
         const enum pan_mod_support s =
            pan_image_test_props(&dprops, &iprops, &iusage);

         if (s == PAN_MOD_NOT_SUPPORTED ||
             (s == PAN_MOD_NOT_OPTIMAL && pass == 0))
            continue;
         return mods[i];
      }
   }

   return DRM_FORMAT_MOD_INVALID;
}

static struct panvk_image_mod_facts
facts_of(const struct tail_case *c)
{
   return (struct panvk_image_mod_facts){
      .arch = 10,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .image_type = VK_IMAGE_TYPE_2D,
      .usage = c->usage,
      .create_flags = c->create_flags,
      .format_plane_count = 1,
   };
}

/* 按 panvk_image.c 建稀疏驻留图像的约束（panvk_image_init_layouts 只设层距按
 * 64 KiB 对齐）排第 0 平面。成功返回 true。 */
static bool
layout_plane(const char *name, enum pipe_format format, uint32_t width,
             uint32_t height, uint32_t levels, uint32_t layers, uint64_t mod,
             struct pan_image_plane *plane)
{
   const unsigned arch = 10;
   struct pan_image img = {
      .props = {
         .modifier = mod,
         .format = format,
         .dim = MALI_TEXTURE_DIMENSION_2D,
         .extent_px = {
            .width = width,
            .height = height,
            .depth = 1,
         },
         .array_size = layers,
         .nr_samples = 1,
         .nr_slices = levels,
      },
      .mod_handler = pan_mod_get_handler(arch, mod),
   };
   struct pan_image_layout_constraints constraints = {
      .offset_B = 0,
      .array_align_B = BLOCK_BYTES,
   };

   *plane = (struct pan_image_plane){0};
   img.planes[0] = plane;

   if (!img.mod_handler ||
       !pan_image_layout_init(arch, &img, 0, &constraints)) {
      CHECK(false, "%s: pan_image_layout_init refused", name);
      return false;
   }

   return true;
}

/* 选修饰符、排第 0 平面，再算 mip 尾。 */
static void
run_case(const struct tail_case *c)
{
   const struct panvk_image_mod_facts facts = facts_of(c);
   const uint64_t mod = select_mod(&facts, c->format, c->width, c->height,
                                   c->levels, c->layers, 1);

   CHECK(mod == c->expect_mod,
         "%s: selected modifier 0x%" PRIx64 ", expected 0x%" PRIx64, c->name,
         mod, c->expect_mod);
   if (mod == DRM_FORMAT_MOD_INVALID)
      return;

   struct pan_image_plane plane;

   if (!layout_plane(c->name, c->format, c->width, c->height, c->levels,
                     c->layers, mod, &plane))
      return;

   const struct util_format_description *desc =
      util_format_description(c->format);
   struct panvk_sparse_level levels[MAX_MIP_LEVELS];

   /* 标准块形状一块正好 64 KiB（sparsemem.adoc 的标准块形状表） */
   CHECK((uint64_t)(c->block_w / desc->block.width) *
               (c->block_h / desc->block.height) * (desc->block.bits / 8) ==
            BLOCK_BYTES,
         "%s: block %ux%u is not 64 KiB", c->name, c->block_w, c->block_h);

   for (uint32_t l = 0; l < c->levels; l++) {
      const struct pan_image_slice_layout *s = &plane.layout.slices[l];

      levels[l] = (struct panvk_sparse_level){
         .width = u_minify(c->width, l),
         .height = u_minify(c->height, l),
         .offset = s->offset_B,
      };

      CHECK(s->offset_B == c->expect_levels[l].offset &&
               s->size_B == c->expect_levels[l].size &&
               s->tiled_or_linear.row_stride_B ==
                  c->expect_levels[l].row_stride,
            "%s level %u: offset 0x%" PRIx64 " size 0x%" PRIx64
            " row_stride 0x%" PRIx64,
            c->name, l, s->offset_B, s->size_B,
            (uint64_t)s->tiled_or_linear.row_stride_B);
   }

   CHECK(plane.layout.array_stride_B == c->expect_array_stride,
         "%s: array stride 0x%" PRIx64 ", expected 0x%" PRIx64, c->name,
         plane.layout.array_stride_B, c->expect_array_stride);

   /* 64K 布局一块的像素宽高等于标准块形状（格式查询报的 imageGranularity） */
   const struct pan_image_block_size tile_el =
      pan_interleaved_64k_tile_size_el(c->format);
   CHECK(tile_el.width * desc->block.width == c->block_w &&
            tile_el.height * desc->block.height == c->block_h,
         "%s: 64K tile %ux%u texels, standard block %ux%u", c->name,
         tile_el.width * desc->block.width,
         tile_el.height * desc->block.height, c->block_w, c->block_h);

   struct panvk_sparse_mip_tail tail;
   panvk_sparse_ops_mip_tail(levels, c->levels, c->block_w, c->block_h,
                             plane.layout.array_stride_B, &tail);

   CHECK_TAIL(tail.first_lod == c->expect.first_lod &&
                 tail.offset == c->expect.offset &&
                 tail.size == c->expect.size &&
                 tail.stride == c->expect.stride,
              "%s: tail first_lod %u offset 0x%" PRIx64 " size 0x%" PRIx64
              " stride 0x%" PRIx64 ", expected %u 0x%" PRIx64 " 0x%" PRIx64
              " 0x%" PRIx64,
              c->name, tail.first_lod, tail.offset, tail.size, tail.stride,
              c->expect.first_lod, c->expect.offset, c->expect.size,
              c->expect.stride);

   /* mip 尾的起点与大小都是块的整数倍（sparsemem.adoc 的 imageMipTailSize） */
   CHECK(tail.offset % BLOCK_BYTES == 0 && tail.size % BLOCK_BYTES == 0,
         "%s: tail offset 0x%" PRIx64 " size 0x%" PRIx64
         " not block aligned",
         c->name, tail.offset, tail.size);
}

/* 规则本身：稀疏驻留图像只留 64K 交处理表判，其余修饰符（U 形、线性、AFBC、
 * AFRC）都拒绝并给出原因；不带稀疏驻留位的图像（普通图像与只带稀疏绑定位的）
 * 拒绝 64K；只带稀疏绑定位的图像拒绝 AFBC。 */
static void
test_rules(void)
{
   PAN_SUPPORTED_MODIFIERS(mods);
   struct panvk_image_mod_facts facts = {
      .arch = 10,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .image_type = VK_IMAGE_TYPE_2D,
      .usage = COLOR_XFER_USAGE,
      .create_flags = SPARSE_RESIDENCY,
      .format_plane_count = 1,
   };

   for (unsigned i = 0; i < sizeof(mods) / sizeof(mods[0]); i++) {
      const char *reason = NULL;
      const enum panvk_image_mod_rule rule =
         panvk_image_mod_rules_check(&facts, mods[i], &reason);

      if (mods[i] == DRM_FORMAT_MOD_ARM_INTERLEAVED_64K) {
         CHECK(rule == PANVK_IMAGE_MOD_RULE_CHECK_HANDLER,
               "residency: 64k rule %d reason %s", rule,
               reason ? reason : "none");
      } else {
         CHECK(rule == PANVK_IMAGE_MOD_RULE_REJECT && reason &&
                  strstr(reason, "sparse residency") != NULL,
               "residency: modifier 0x%" PRIx64 " rule %d reason %s", mods[i],
               rule, reason ? reason : "none");
      }
   }

   /* 块压缩加传输用途补的 BLOCK_TEXEL_VIEW_COMPATIBLE 不挡 64K */
   facts.create_flags = SPARSE_RESIDENCY | VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT |
                        VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT;
   {
      const char *reason = NULL;

      CHECK(panvk_image_mod_rules_check(&facts,
                                        DRM_FORMAT_MOD_ARM_INTERLEAVED_64K,
                                        &reason) ==
               PANVK_IMAGE_MOD_RULE_CHECK_HANDLER,
            "residency + BLOCK_TEXEL_VIEW_COMPATIBLE: 64k reason %s",
            reason ? reason : "none");
   }

   /* 可别名到 YUV 平面的稀疏驻留图像：64K 也拒绝，建图选不到修饰符 */
   facts.create_flags = SPARSE_RESIDENCY | VK_IMAGE_CREATE_ALIAS_BIT;
   facts.can_alias_yuv_plane = true;
   {
      const char *reason = NULL;

      CHECK(panvk_image_mod_rules_check(&facts,
                                        DRM_FORMAT_MOD_ARM_INTERLEAVED_64K,
                                        &reason) ==
                  PANVK_IMAGE_MOD_RULE_REJECT &&
               reason && strstr(reason, "YUV plane") != NULL,
            "residency + alias to YUV plane: 64k reason %s",
            reason ? reason : "none");
      CHECK(select_mod(&facts, PIPE_FORMAT_R8_UNORM, 512, 512, 1, 1, 1) ==
               DRM_FORMAT_MOD_INVALID,
            "residency + alias to YUV plane: a modifier was selected");
   }
   facts.can_alias_yuv_plane = false;

   facts.create_flags = VK_IMAGE_CREATE_SPARSE_BINDING_BIT;
   for (unsigned i = 0; i < sizeof(mods) / sizeof(mods[0]); i++) {
      const char *reason = NULL;

      if (!panvk_image_mod_rules_is_afbc(mods[i]))
         continue;

      CHECK(panvk_image_mod_rules_check(&facts, mods[i], &reason) ==
                  PANVK_IMAGE_MOD_RULE_REJECT &&
               reason && strstr(reason, "does not use AFBC") != NULL,
            "binding: AFBC 0x%" PRIx64 " reason %s", mods[i],
            reason ? reason : "none");
   }

   /* 不带稀疏驻留位：64K 拒绝 */
   const uint32_t plain_flags[2] = {0, VK_IMAGE_CREATE_SPARSE_BINDING_BIT};
   for (unsigned i = 0; i < 2; i++) {
      const char *reason = NULL;

      facts.create_flags = plain_flags[i];
      CHECK(panvk_image_mod_rules_check(&facts,
                                        DRM_FORMAT_MOD_ARM_INTERLEAVED_64K,
                                        &reason) ==
                  PANVK_IMAGE_MOD_RULE_REJECT &&
               reason && strstr(reason, "only for sparse residency") != NULL,
            "flags 0x%x: 64k reason %s", plain_flags[i],
            reason ? reason : "none");
   }

   /* 不带稀疏位时 AFBC 照旧交处理表判，稀疏两条不影响普通图像 */
   facts.create_flags = 0;
   {
      const char *reason = NULL;

      CHECK(panvk_image_mod_rules_check(&facts, mods[0], &reason) ==
               PANVK_IMAGE_MOD_RULE_CHECK_HANDLER,
            "plain image: AFBC reason %s", reason ? reason : "none");
   }
}

/* 不带稀疏驻留位的图像，修饰符选择与 64K 加入之前相同：
 *   - 非稀疏 BC1 带传输用途（补 MUTABLE_FORMAT 与 BLOCK_TEXEL_VIEW_COMPATIBLE）：
 *     U 形被规则挡掉，AFBC 不收块压缩格式，选线性；
 *   - 非稀疏 R8G8B8A8_UNORM OPTIMAL：AFBC 或 U 形；
 *   - 只带稀疏绑定位的 R8G8B8A8_UNORM：AFBC 被规则挡掉，选 U 形。
 * 三种都不选 64K。 */
static void
test_non_sparse(void)
{
   struct panvk_image_mod_facts facts = {
      .arch = 10,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .image_type = VK_IMAGE_TYPE_2D,
      .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
               VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
      .create_flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT |
                      VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT,
      .format_plane_count = 1,
   };
   uint64_t mod;

   mod = select_mod(&facts, PIPE_FORMAT_DXT1_RGBA, 2048, 2048, 12, 1, 1);
   CHECK(mod == DRM_FORMAT_MOD_LINEAR,
         "plain bc1 transfer: selected 0x%" PRIx64 ", expected linear", mod);

   facts.usage = COLOR_XFER_USAGE;
   facts.create_flags = 0;
   mod = select_mod(&facts, PIPE_FORMAT_R8G8B8A8_UNORM, 512, 512, 1, 1, 1);
   CHECK(panvk_image_mod_rules_is_afbc(mod) ||
            mod == DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED,
         "plain rgba8: selected 0x%" PRIx64 ", expected AFBC or u-interleaved",
         mod);

   facts.create_flags = VK_IMAGE_CREATE_SPARSE_BINDING_BIT;
   mod = select_mod(&facts, PIPE_FORMAT_R8G8B8A8_UNORM, 512, 512, 1, 1, 1);
   CHECK(mod == DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED,
         "sparse binding rgba8: selected 0x%" PRIx64
         ", expected u-interleaved",
         mod);
}

/* 稀疏驻留格式查询的 64K 判定（panvk_physical_device.c 的
 * sparse_residency_layout_refusal 按同一组输入调 pan_interleaved_64k_check：用途置
 * standard_sparse_mapping_granularity，图像格式查询按单采样，稀疏格式查询按它的
 * samples）。
 *   - 开发板实测输入 BC1（format=133 flags=0x3 usage=0x7）：支持，块形状 512x256；
 *   - vkcompute -sparse 的 R8G8B8A8_UNORM：支持，块形状 128x128；
 *   - 4 倍采样（稀疏格式查询 samples=4）：拒绝，原因是多重采样；
 *   - YUV（单平面 subsampled 的 G8B8G8R8_422 即 PIPE_FORMAT_G8B8_G8R8_UNORM 与
 *     两平面的 NV12）：拒绝，原因是 YUV。
 * 建图一侧：同一组输入的稀疏驻留图像选出 64K（见 main 的用例）；4 倍采样的
 * 稀疏驻留图像选不到修饰符。 */
static void
test_query(void)
{
   const struct pan_image_usage usage = {
      .bind = PAN_BIND_SAMPLER_VIEW,
      .standard_sparse_mapping_granularity = true,
   };
   struct pan_image_props p = {
      .format = PIPE_FORMAT_DXT1_RGBA,
      .nr_samples = 1,
   };
   struct pan_image_block_size el;

   CHECK(pan_interleaved_64k_check(&p, &usage) ==
            PAN_INTERLEAVED_64K_SUPPORTED,
         "query bc1: refused (%s)",
         pan_interleaved_64k_refusal_reason(
            pan_interleaved_64k_check(&p, &usage)));
   el = pan_interleaved_64k_tile_size_el(p.format);
   CHECK(el.width * 4 == 512 && el.height * 4 == 256,
         "query bc1: 64K tile %ux%u blocks", el.width, el.height);

   p.format = PIPE_FORMAT_R8G8B8A8_UNORM;
   CHECK(pan_interleaved_64k_check(&p, &usage) ==
            PAN_INTERLEAVED_64K_SUPPORTED,
         "query rgba8: refused");
   el = pan_interleaved_64k_tile_size_el(p.format);
   CHECK(el.width == 128 && el.height == 128, "query rgba8: 64K tile %ux%u",
         el.width, el.height);

   p.nr_samples = 4;
   CHECK(pan_interleaved_64k_check(&p, &usage) ==
               PAN_INTERLEAVED_64K_REFUSE_MSAA &&
            strstr(pan_interleaved_64k_refusal_reason(
                      PAN_INTERLEAVED_64K_REFUSE_MSAA),
                   "multisampled") != NULL,
         "query rgba8 4 samples: not refused as multisampled");
   p.nr_samples = 1;

   const enum pipe_format yuv[2] = {PIPE_FORMAT_G8B8_G8R8_UNORM,
                                    PIPE_FORMAT_NV12};
   for (unsigned i = 0; i < 2; i++) {
      p.format = yuv[i];
      CHECK(pan_interleaved_64k_check(&p, &usage) ==
               PAN_INTERLEAVED_64K_REFUSE_YUV,
            "query %s: not refused as YUV", util_format_name(yuv[i]));
   }

   /* 建图：4 倍采样的稀疏驻留图像，64K 被处理表拒绝，选不到修饰符 */
   const struct panvk_image_mod_facts facts = {
      .arch = 10,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .image_type = VK_IMAGE_TYPE_2D,
      .usage = COLOR_XFER_USAGE,
      .create_flags = SPARSE_RESIDENCY,
      .format_plane_count = 1,
   };
   CHECK(select_mod(&facts, PIPE_FORMAT_R8G8B8A8_UNORM, 512, 512, 1, 1, 4) ==
            DRM_FORMAT_MOD_INVALID,
         "residency rgba8 4 samples: a modifier was selected");
}

/* 照 panvk_sparse.c 的 panvk_sparse_image_layout，从真实布局取某一级的块换算
 * 输入 */
static struct panvk_sparse_img_layout
img_layout_of(const struct pan_image_plane *plane, enum pipe_format format,
              uint32_t width, uint32_t height, uint32_t level)
{
   const struct util_format_description *desc = util_format_description(format);
   const struct pan_image_block_size tile_el =
      pan_interleaved_64k_tile_size_el(format);
   const uint32_t tile_w = tile_el.width * desc->block.width;
   const uint32_t tile_h = tile_el.height * desc->block.height;
   const struct pan_image_slice_layout *s = &plane->layout.slices[level];

   return (struct panvk_sparse_img_layout){
      .tile_w = tile_w,
      .tile_h = tile_h,
      .tiles_x = DIV_ROUND_UP(u_minify(width, level), tile_w),
      .tiles_y = DIV_ROUND_UP(u_minify(height, level), tile_h),
      .tiles_z = 1,
      .level_offset = s->offset_B,
      .row_stride = s->tiled_or_linear.row_stride_B,
      .surface_stride = s->tiled_or_linear.surface_stride_B,
      .array_stride = plane->layout.array_stride_B,
   };
}

struct board_block {
   uint32_t level;
   uint32_t x, y;      /* 纹素 */
   bool ok;            /* 期望换算成功 */
   uint64_t offset;    /* 成功时的段偏移 */
   const char *field;  /* 拒绝时的字段 */
};

/* 把一幅图像的块逐个换算：成功的块是一段 64 KiB、偏移按期望，并通过 4 KiB 与越界
 * 核对（段长取一层，即建图像时预留的段长）；拒绝的块字段按期望。 */
static void
check_board_blocks(const char *name, enum pipe_format format, uint32_t width,
                   uint32_t height, uint32_t levels,
                   const struct board_block *blocks, uint32_t count)
{
   struct pan_image_plane plane;

   if (!layout_plane(name, format, width, height, levels, 1,
                     DRM_FORMAT_MOD_ARM_INTERLEAVED_64K, &plane))
      return;

   for (uint32_t i = 0; i < count; i++) {
      const struct board_block *e = &blocks[i];
      const struct panvk_sparse_img_layout layout =
         img_layout_of(&plane, format, width, height, e->level);
      const struct panvk_sparse_img_block block = {
         .layer = 0, .x = e->x, .y = e->y, .mem_offset = i * BLOCK_BYTES};
      struct panvk_sparse_seg seg = {0};
      const char *field = NULL;
      uint64_t value = 0;
      const bool ok =
         panvk_sparse_ops_image_block(&layout, &block, &seg, &field, &value);

      if (!e->ok) {
         CHECK(!ok && field && strcmp(field, e->field) == 0,
               "%s level %u texel (%u,%u): ok %d field %s, expected refused "
               "field %s",
               name, e->level, e->x, e->y, ok, field ? field : "none",
               e->field);
         continue;
      }

      CHECK(ok && seg.offset == e->offset && seg.size == BLOCK_BYTES &&
               seg.mem_offset == i * BLOCK_BYTES,
            "%s level %u texel (%u,%u): ok %d offset 0x%" PRIx64
            " size 0x%" PRIx64 ", expected 0x%" PRIx64,
            name, e->level, e->x, e->y, ok, seg.offset, seg.size, e->offset);
      if (ok)
         CHECK(panvk_sparse_ops_check(&seg, plane.layout.array_stride_B,
                                      &field, &value),
               "%s level %u texel (%u,%u) refused: %s 0x%" PRIx64, name,
               e->level, e->x, e->y, field ? field : "none", value);
   }
}

/* 开发板的两幅图像按真实布局换算块：
 *   - vkcompute -sparse 的 R8G8B8A8_UNORM 512x512 1 级：块 (0,0) 与纹素 (256,128)
 *     的块 (2,1)；
 *   - d3d12probe -tile 的 BC1 2048x2048 12 级：第 0 级块 (3,7)、第 2 级块 (0,1)、
 *     最后一级块 (0,0)，第 0 级块 (4,0) 越过块网格。 */
static void
test_board_blocks(void)
{
   static const struct board_block rgba8[] = {
      {0, 0, 0, true, 0x0, NULL},
      {0, 256, 128, true, 0x60000, NULL},
   };
   static const struct board_block bc1[] = {
      {0, 1536, 1792, true, 0x1f0000, NULL},
      {2, 0, 256, true, 0x290000, NULL},
      {11, 0, 0, true, 0x320000, NULL},
      {0, 2048, 0, false, 0, "x"},
   };

   check_board_blocks("board rgba8 blocks", PIPE_FORMAT_R8G8B8A8_UNORM, 512,
                      512, 1, rgba8, sizeof(rgba8) / sizeof(rgba8[0]));
   check_board_blocks("board bc1 blocks", PIPE_FORMAT_DXT1_RGBA, 2048, 2048, 12,
                      bc1, sizeof(bc1) / sizeof(bc1[0]));
}

int
main(void)
{
   const uint64_t k = DRM_FORMAT_MOD_ARM_INTERLEAVED_64K;
   static const struct level_expect board[] = {
      {0x0, 0x100000, 0x40000},
   };
   static const struct level_expect ten[] = {
      {0x0, 0x100000, 0x40000},    {0x100000, 0x40000, 0x20000},
      {0x140000, 0x10000, 0x10000}, {0x150000, 0x10000, 0x10000},
      {0x160000, 0x10000, 0x10000}, {0x170000, 0x10000, 0x10000},
      {0x180000, 0x10000, 0x10000}, {0x190000, 0x10000, 0x10000},
      {0x1a0000, 0x10000, 0x10000}, {0x1b0000, 0x10000, 0x10000},
   };
   static const struct level_expect three[] = {
      {0x0, 0x40000, 0x20000},
      {0x40000, 0x10000, 0x10000},
      {0x50000, 0x10000, 0x10000},
   };
   static const struct level_expect odd[] = {
      {0x0, 0x40000, 0x20000},
   };
   static const struct level_expect rgba16[] = {
      {0x0, 0x40000, 0x20000},
      {0x40000, 0x10000, 0x10000},
   };
   static const struct level_expect r8[] = {
      {0x0, 0x40000, 0x20000},
      {0x40000, 0x10000, 0x10000},
   };
   static const struct level_expect rgba32f[] = {
      {0x0, 0x100000, 0x40000},     {0x100000, 0x40000, 0x20000},
      {0x140000, 0x10000, 0x10000}, {0x150000, 0x10000, 0x10000},
      {0x160000, 0x10000, 0x10000}, {0x170000, 0x10000, 0x10000},
      {0x180000, 0x10000, 0x10000}, {0x190000, 0x10000, 0x10000},
      {0x1a0000, 0x10000, 0x10000},
   };
   static const struct level_expect bc1[] = {
      {0x0, 0x40000, 0x20000},
      {0x40000, 0x10000, 0x10000},
   };
   static const struct level_expect bc1_xfer[] = {
      {0x0, 0x40000, 0x20000},
   };
   static const struct level_expect d16[] = {
      {0x0, 0x40000, 0x20000},
   };
   static const struct level_expect d32[] = {
      {0x0, 0x40000, 0x20000},
      {0x40000, 0x10000, 0x10000},
   };
   static const struct level_expect bc1_board[] = {
      {0x0, 0x200000, 0x40000},      {0x200000, 0x80000, 0x20000},
      {0x280000, 0x20000, 0x10000},  {0x2a0000, 0x10000, 0x10000},
      {0x2b0000, 0x10000, 0x10000},  {0x2c0000, 0x10000, 0x10000},
      {0x2d0000, 0x10000, 0x10000},  {0x2e0000, 0x10000, 0x10000},
      {0x2f0000, 0x10000, 0x10000},  {0x300000, 0x10000, 0x10000},
      {0x310000, 0x10000, 0x10000},  {0x320000, 0x10000, 0x10000},
   };
   static const struct level_expect rgba8_11[] = {
      {0x0, 0x400000, 0x80000},      {0x400000, 0x100000, 0x40000},
      {0x500000, 0x40000, 0x20000},  {0x540000, 0x10000, 0x10000},
      {0x550000, 0x10000, 0x10000},  {0x560000, 0x10000, 0x10000},
      {0x570000, 0x10000, 0x10000},  {0x580000, 0x10000, 0x10000},
      {0x590000, 0x10000, 0x10000},  {0x5a0000, 0x10000, 0x10000},
      {0x5b0000, 0x10000, 0x10000},
   };
   static const struct level_expect rgba8_3x2[] = {
      {0x0, 0x100000, 0x40000},
      {0x100000, 0x40000, 0x20000},
      {0x140000, 0x10000, 0x10000},
   };
   static const struct level_expect rgba16f_10[] = {
      {0x0, 0x100000, 0x40000},      {0x100000, 0x40000, 0x20000},
      {0x140000, 0x10000, 0x10000},  {0x150000, 0x10000, 0x10000},
      {0x160000, 0x10000, 0x10000},  {0x170000, 0x10000, 0x10000},
      {0x180000, 0x10000, 0x10000},  {0x190000, 0x10000, 0x10000},
      {0x1a0000, 0x10000, 0x10000},  {0x1b0000, 0x10000, 0x10000},
   };
   static const struct level_expect r8_13[] = {
      {0x0, 0x1000000, 0x100000},      {0x1000000, 0x400000, 0x80000},
      {0x1400000, 0x100000, 0x40000},  {0x1500000, 0x40000, 0x20000},
      {0x1540000, 0x10000, 0x10000},   {0x1550000, 0x10000, 0x10000},
      {0x1560000, 0x10000, 0x10000},   {0x1570000, 0x10000, 0x10000},
      {0x1580000, 0x10000, 0x10000},   {0x1590000, 0x10000, 0x10000},
      {0x15a0000, 0x10000, 0x10000},   {0x15b0000, 0x10000, 0x10000},
      {0x15c0000, 0x10000, 0x10000},
   };
   /* 块压缩加传输用途在建图时补的创建标志 */
   const uint32_t bc_xfer_flags = SPARSE_RESIDENCY |
                                  VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT |
                                  VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT;
   const uint32_t bc_xfer_usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                  VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                  VK_IMAGE_USAGE_SAMPLED_BIT;
   const struct tail_case cases[] = {
      /* 开发板 vkcompute -sparse 的图像：选 64K，第 0 级是 4x4 块，没有 mip 尾 */
      {"board 512x512 rgba8 1 level", PIPE_FORMAT_R8G8B8A8_UNORM, 512, 512, 1,
       1, 128, 128, COLOR_XFER_USAGE, SPARSE_RESIDENCY, k, board, 0x100000,
       {1, 0, 0, 0}},
      /* 512、256、128 三级单独绑定，64x64 起进 mip 尾，每级一块，尾部 7 块 */
      {"512x512 rgba8 10 levels", PIPE_FORMAT_R8G8B8A8_UNORM, 512, 512, 10, 1,
       128, 128, COLOR_XFER_USAGE, SPARSE_RESIDENCY, k, ten, 0x1c0000,
       {3, 0x150000, 0x70000, 0x1c0000}},
      /* 两层：每层一个 mip 尾，步长是层距 */
      {"256x256 rgba8 3 levels 2 layers", PIPE_FORMAT_R8G8B8A8_UNORM, 256,
       256, 3, 2, 128, 128, COLOR_XFER_USAGE, SPARSE_RESIDENCY, k, three,
       0x60000, {2, 0x50000, 0x10000, 0x60000}},
      /* 宽高不是块的整数倍：第 0 级起整幅进 mip 尾（ALIGNED_MIP_SIZE） */
      {"200x200 rgba8 1 level", PIPE_FORMAT_R8G8B8A8_UNORM, 200, 200, 1, 1,
       128, 128, COLOR_XFER_USAGE, SPARSE_RESIDENCY, k, odd, 0x40000,
       {0, 0, 0x40000, 0x40000}},
      /* 8 字节格式的块是 128x64：两级都单独绑定 */
      {"256x128 rgba16 2 levels", PIPE_FORMAT_R16G16B16A16_UNORM, 256, 128, 2,
       1, 128, 64, COLOR_XFER_USAGE, SPARSE_RESIDENCY, k, rgba16, 0x50000,
       {2, 0, 0, 0}},
      /* 8 位格式的块是 256x256：两级都单独绑定 */
      {"512x512 r8 2 levels", PIPE_FORMAT_R8_UNORM, 512, 512, 2, 1, 256, 256,
       COLOR_XFER_USAGE, SPARSE_RESIDENCY, k, r8, 0x50000, {2, 0, 0, 0}},
      /* 128 位格式的块是 64x64：256、128、64 三级单独绑定，32x32 起进 mip 尾 */
      {"256x256 rgba32f 9 levels", PIPE_FORMAT_R32G32B32A32_FLOAT, 256, 256, 9,
       1, 64, 64, COLOR_XFER_USAGE, SPARSE_RESIDENCY, k, rgba32f, 0x1b0000,
       {3, 0x150000, 0x60000, 0x1b0000}},
      /* BC1 只采样：块是 512x256 纹素，两级都单独绑定 */
      {"1024x512 bc1 2 levels sampled", PIPE_FORMAT_DXT1_RGB, 1024, 512, 2, 1,
       512, 256, VK_IMAGE_USAGE_SAMPLED_BIT, SPARSE_RESIDENCY, k, bc1, 0x50000,
       {2, 0, 0, 0}},
      /* BC1 带传输用途：驱动补 MUTABLE_FORMAT 与 BLOCK_TEXEL_VIEW_COMPATIBLE，64K
       * 不受这一位限制 */
      {"1024x512 bc1 transfer", PIPE_FORMAT_DXT1_RGB, 1024, 512, 1, 1, 512,
       256, bc_xfer_usage, bc_xfer_flags, k, bc1_xfer, 0x40000, {1, 0, 0, 0}},
      /* D16：块 256x128，单级单独绑定 */
      {"512x256 d16 1 level", PIPE_FORMAT_Z16_UNORM, 512, 256, 1, 1, 256, 128,
       DEPTH_XFER_USAGE, SPARSE_RESIDENCY, k, d16, 0x40000, {1, 0, 0, 0}},
      /* D32：块 128x128，两级单独绑定 */
      {"256x256 d32 2 levels", PIPE_FORMAT_Z32_FLOAT, 256, 256, 2, 1, 128, 128,
       DEPTH_XFER_USAGE, SPARSE_RESIDENCY, k, d32, 0x50000, {2, 0, 0, 0}},
      /* 开发板 d3d12probe -tile 的 BC1（format=133 flags=0x3 usage=0x7）：选 64K；
       * 前 3 级单独绑定，第 3 级（256x256）起 9 级进 mip 尾，每层 51 块 */
      {"board 2048x2048 bc1 12 levels", PIPE_FORMAT_DXT1_RGBA, 2048, 2048, 12,
       1, 512, 256, bc_xfer_usage, bc_xfer_flags, k, bc1_board, 0x330000,
       {3, 0x2a0000, 0x90000, 0x330000}},
      /* 第 4 级（64x64）起进 mip 尾：偏移 85 块，大小 7 块 */
      {"1024x1024 rgba8 11 levels", PIPE_FORMAT_R8G8B8A8_UNORM, 1024, 1024, 11,
       1, 128, 128, COLOR_XFER_USAGE, SPARSE_RESIDENCY, k, rgba8_11, 0x5c0000,
       {4, 0x550000, 0x70000, 0x5c0000}},
      /* 三级都是块的整数倍，没有 mip 尾；两层，层距 21 块 */
      {"512x512 rgba8 3 levels 2 layers", PIPE_FORMAT_R8G8B8A8_UNORM, 512,
       512, 3, 2, 128, 128, COLOR_XFER_USAGE, SPARSE_RESIDENCY, k, rgba8_3x2,
       0x150000, {3, 0, 0, 0}},
      /* 8 字节格式 512x256 10 级：第 3 级（64x32）起进 mip 尾 */
      {"512x256 rgba16f 10 levels", PIPE_FORMAT_R16G16B16A16_FLOAT, 512, 256,
       10, 1, 128, 64, COLOR_XFER_USAGE, SPARSE_RESIDENCY, k, rgba16f_10,
       0x1c0000, {3, 0x150000, 0x70000, 0x1c0000}},
      /* 8 位格式 4096x4096 13 级：第 5 级（128x128）起进 mip 尾 */
      {"4096x4096 r8 13 levels", PIPE_FORMAT_R8_UNORM, 4096, 4096, 13, 1, 256,
       256, COLOR_XFER_USAGE, SPARSE_RESIDENCY, k, r8_13, 0x15d0000,
       {5, 0x1550000, 0x80000, 0x15d0000}},
   };

   test_rules();
   test_non_sparse();
   test_query();

   for (uint32_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
      run_case(&cases[i]);

   test_board_blocks();

   if (failures) {
      printf("panvk_sparse_mip_tail: %d mip tail check(s) failed, %d other "
             "check(s) failed\n",
             tail_failures, failures - tail_failures);
      printf("panvk_sparse_mip_tail: %d check(s) failed\n", failures);
      return 1;
   }

   printf("panvk_sparse_mip_tail: all checks passed\n");
   return 0;
}
