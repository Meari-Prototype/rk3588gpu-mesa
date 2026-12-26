/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * WDDM 共享分配在两个前端共用的布局函数（pan_wddm_shared_layout.h）的主机单测。
 *
 * 对照方式：gallium 的两个现有实现（pan_resource_wddm.c 的
 * panfrost_wddm_shared_linear_layout、panfrost_afbc_primary_layout）都要
 * struct pipe_screen——即一个活的 panfrost 设备（kmod 设备、后端架构、能力），
 * 主机上没有这种设备，单测无法创建；也只有 gallium 的 panfrost 档才编它们，本单测
 * 在 src/panfrost/lib 下的单测，链接不到 gallium 驱动。因此这里用另一种
 * 做法：把这两个函数所用的同一组属性（struct pan_image_props 与
 * struct pan_image_layout_constraints）逐行复刻，再调同一个
 * pan_image_layout_init、取同一批字段，与新函数的结果逐字段比较。复刻处只做了两件
 * 事：arch 由参数给（gallium 从 dev->arch 取，G610 是 v10），显式行距由
 * pan_wddm_shared_linear_pitch 的规则（一行块的字节数按 256 取整）算出。
 *
 * 取值依据：
 *   - 1920x1080 B8G8R8A8 线性行距 7680、1366 宽 5632、AFBC 0x51 的 1366 宽行距
 *     5504 是开发板实测（D3D 用户态驱动建的 dwm 共享面与应用的翻页缓冲、AFBC 主
 *     表面的行距）；其余尺寸与级数按同一规则算出。
 *   - 256x256 R8G8B8A8 的 16x16 交错与 AFBC 带 TILED 位两组按
 *     pan_image_layout_init 自己的公式核（总长、各级偏移相接、行距对齐）。
 * 文档：UMC-KMOD-DEV
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "util/format/u_format.h"
#include "util/macros.h"
#include "util/u_math.h"

#include "pan_afbc.h"
#include "pan_format.h"
#include "pan_image.h"
#include "pan_layout.h"
#include "pan_mod.h"
#include "pan_wddm_shared_layout.h"
#include "kmod/pan_wddm_shared_desc.h"

/* G610 是 v10（panfrost_afbc_primary_layout 的注释里写明）。 */
#define TEST_ARCH 10

#define TEST_AFBC_051                                                          \
   DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 |                  \
                           AFBC_FORMAT_MOD_YTR | AFBC_FORMAT_MOD_SPARSE)

#define TEST_AFBC_TILED                                                        \
   DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 |                  \
                           AFBC_FORMAT_MOD_TILED | AFBC_FORMAT_MOD_SC |        \
                           AFBC_FORMAT_MOD_SPARSE)

#define TEST_AFBC_TILED_YTR                                                    \
   DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 |                  \
                           AFBC_FORMAT_MOD_TILED | AFBC_FORMAT_MOD_SC |        \
                           AFBC_FORMAT_MOD_SPARSE | AFBC_FORMAT_MOD_YTR)

/* 显示路径要求扫描缓冲的行距是 256 字节的倍数（driver/dispout_calc.c 的
 * RkgDispCalcPrimaryPitch），pan_wddm_shared_linear_pitch 的 row_pitch_align 取这
 * 个值。 */
#define TEST_ROW_PITCH_ALIGN 256u

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

#define CHECK_MSG(cond, ...)                                                   \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);                  \
         fprintf(stderr, __VA_ARGS__);                                         \
         fprintf(stderr, "\n");                                                \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

/* ---- 复刻 gallium 的两个实现 ---------------------------------------------- */

/* pan_resource_wddm.c 的 panfrost_wddm_shared_linear_layout：单级单层给显式行距（行距由
 * 一行块的字节数按 row_pitch_align 取整得到），多级或多层走隐式布局。返回第 0 级
 * 行距与总大小。 */
static bool
replica_linear_layout(unsigned arch, enum pipe_format format, unsigned width,
                      unsigned height, unsigned last_level,
                      unsigned array_size, uint32_t row_pitch_align,
                      struct pan_image_layout *out, uint32_t *out_row_stride0)
{
   struct pan_image_layout_constraints explicit_layout = { 0 };
   const bool single = last_level == 0 && array_size == 1;

   if (single) {
      const uint64_t row_bytes = util_format_get_stride(format, width);
      uint32_t pitch;

      if (!row_pitch_align)
         return false;
      pitch = (uint32_t)ALIGN_POT(row_bytes, row_pitch_align);
      if (!pitch)
         return false;
      explicit_layout.wsi_row_pitch_B = pitch;
   }

   struct pan_image_plane plane = { 0 };
   struct pan_image img = {
      .props = {
         .modifier = DRM_FORMAT_MOD_LINEAR,
         .format = format,
         .extent_px = { .width = width, .height = height, .depth = 1 },
         .nr_samples = 1,
         .dim = MALI_TEXTURE_DIMENSION_2D,
         .nr_slices = last_level + 1,
         .array_size = array_size,
      },
      .mod_handler = pan_mod_get_handler(arch, DRM_FORMAT_MOD_LINEAR),
   };
   img.planes[0] = &plane;

   if (!pan_image_layout_init(arch, &img, 0,
                              single ? &explicit_layout : NULL))
      return false;

   *out = plane.layout;
   *out_row_stride0 = plane.layout.slices[0].tiled_or_linear.row_stride_B;
   return true;
}

/* pan_resource_wddm.c 的 panfrost_afbc_primary_layout：修饰符只认 0x51 那一种，单级单
 * 层、二维、单采样，不给显式布局。返回行距（pan_image_get_wsi_row_pitch）、头长与
 * 总长。 */
static bool
replica_afbc_051_layout(unsigned arch, enum pipe_format format, unsigned width,
                        unsigned height, struct pan_image_layout *out,
                        uint32_t *out_row_pitch, uint32_t *out_header_size)
{
   if (!width || !height)
      return false;
   if (!pan_afbc_supports_format(arch, format))
      return false;

   struct pan_image_plane plane = { 0 };
   struct pan_image img = {
      .props = {
         .modifier = TEST_AFBC_051,
         .format = format,
         .extent_px = { .width = width, .height = height, .depth = 1 },
         .nr_samples = 1,
         .dim = MALI_TEXTURE_DIMENSION_2D,
         .nr_slices = 1,
         .array_size = 1,
      },
      .mod_handler = pan_mod_get_handler(arch, TEST_AFBC_051),
   };
   img.planes[0] = &plane;

   if (!img.mod_handler || !pan_image_layout_init(arch, &img, 0, NULL))
      return false;

   *out = plane.layout;
   *out_row_pitch = pan_image_get_wsi_row_pitch(&img, 0, 0);
   *out_header_size = plane.layout.slices[0].afbc.header.surface_size_B;
   return true;
}

/* ---- 比较工具 ------------------------------------------------------------- */

/* 逐字段比较两个布局的前 nr_slices 级：偏移、字节数、行距与切片距离，以及 AFBC
 * 的头行距与头长。两者都是零初始化的结构，没有写到的字段相同。 */
static void
check_same_layout(const char *what, const struct pan_image_layout *got,
                  const struct pan_image_layout *want, unsigned nr_slices)
{
   CHECK_MSG(got->data_size_B == want->data_size_B,
             "%s: data_size_B got %" PRIu64 " want %" PRIu64, what,
             got->data_size_B, want->data_size_B);
   CHECK_MSG(got->array_stride_B == want->array_stride_B,
             "%s: array_stride_B got %" PRIu64 " want %" PRIu64, what,
             got->array_stride_B, want->array_stride_B);

   for (unsigned l = 0; l < nr_slices; l++) {
      const struct pan_image_slice_layout *g = &got->slices[l];
      const struct pan_image_slice_layout *w = &want->slices[l];

      CHECK_MSG(g->offset_B == w->offset_B,
                "%s: level %u offset_B got %" PRIu64 " want %" PRIu64, what, l,
                g->offset_B, w->offset_B);
      CHECK_MSG(g->size_B == w->size_B,
                "%s: level %u size_B got %" PRIu64 " want %" PRIu64, what, l,
                g->size_B, w->size_B);
      CHECK_MSG(g->tiled_or_linear.row_stride_B ==
                   w->tiled_or_linear.row_stride_B,
                "%s: level %u row_stride_B got %u want %u", what, l,
                g->tiled_or_linear.row_stride_B,
                w->tiled_or_linear.row_stride_B);
      CHECK_MSG(g->tiled_or_linear.surface_stride_B ==
                   w->tiled_or_linear.surface_stride_B,
                "%s: level %u surface_stride_B got %" PRIu64 " want %" PRIu64,
                what, l, g->tiled_or_linear.surface_stride_B,
                w->tiled_or_linear.surface_stride_B);
      CHECK_MSG(g->afbc.header.row_stride_B == w->afbc.header.row_stride_B,
                "%s: level %u AFBC header row_stride_B got %u want %u", what, l,
                g->afbc.header.row_stride_B, w->afbc.header.row_stride_B);
      CHECK_MSG(g->afbc.header.surface_size_B == w->afbc.header.surface_size_B,
                "%s: level %u AFBC header surface_size_B got %u want %u", what,
                l, g->afbc.header.surface_size_B,
                w->afbc.header.surface_size_B);
   }
}

/* 隐式布局的自洽条件（pan_image_layout_init 的公式）：第 0 级从平面起点开始，各级
 * 首尾相接（下一级的起点不早于上一级的末尾），层距按 64 字节取整且不小于一条 mip
 * 链，总大小是层距乘层数再按 4096 取整。 */
static void
check_implicit_invariants(const char *what, const struct pan_image_layout *l,
                          unsigned nr_slices, unsigned array_size)
{
   CHECK_MSG(l->slices[0].offset_B == 0, "%s: level 0 offset_B is %" PRIu64,
             what, l->slices[0].offset_B);

   for (unsigned i = 1; i < nr_slices; i++) {
      const uint64_t prev_end =
         l->slices[i - 1].offset_B + l->slices[i - 1].size_B;

      CHECK_MSG(l->slices[i].offset_B >= prev_end,
                "%s: level %u offset_B %" PRIu64 " is before the end of level "
                "%u (%" PRIu64 ")",
                what, i, l->slices[i].offset_B, i - 1, prev_end);
   }

   const unsigned last = nr_slices - 1;
   const uint64_t chain_end =
      l->slices[last].offset_B + l->slices[last].size_B;

   CHECK_MSG(l->array_stride_B == ALIGN_POT(chain_end, 64),
             "%s: array_stride_B %" PRIu64 " is not %" PRIu64
             " aligned to 64",
             what, l->array_stride_B, chain_end);
   CHECK_MSG(l->data_size_B ==
                ALIGN_POT(l->array_stride_B * (uint64_t)array_size, 4096),
             "%s: data_size_B %" PRIu64 " is not the array stride %" PRIu64
             " x %u aligned to 4096",
             what, l->data_size_B, l->array_stride_B, array_size);
}

/* ---- 用例 ----------------------------------------------------------------- */

/* 线性、单级单层、显式行距。gallium 从对齐值算出这个行距，新函数直接从调用方
 * 拿。 */
static void
check_linear_single(enum pipe_format format, unsigned width, unsigned height,
                    uint32_t want_pitch)
{
   char what[96];
   const uint32_t pitch =
      (uint32_t)ALIGN_POT(util_format_get_stride(format, width),
                          TEST_ROW_PITCH_ALIGN);

   snprintf(what, sizeof(what), "linear %s %ux%u", util_format_name(format),
            width, height);

   CHECK_MSG(pitch == want_pitch, "%s: aligned pitch %u is not %u", what, pitch,
             want_pitch);

   struct pan_image_layout got = { 0 };
   CHECK(pan_wddm_shared_layout(TEST_ARCH, format, MALI_TEXTURE_DIMENSION_2D,
                                width, height, 1, 1, DRM_FORMAT_MOD_LINEAR,
                                pitch, &got));

   struct pan_image_layout want = { 0 };
   uint32_t want_stride = 0;
   CHECK(replica_linear_layout(TEST_ARCH, format, width, height, 0, 1,
                               TEST_ROW_PITCH_ALIGN, &want, &want_stride));
   CHECK(want_stride == want_pitch);

   check_same_layout(what, &got, &want, 1);

   /* 显式行距下第 0 级的行距就是调用方给的值，总大小是行距乘块行数。 */
   CHECK_MSG(got.slices[0].tiled_or_linear.row_stride_B == want_pitch,
             "%s: row_stride_B is %u, want the explicit pitch %u", what,
             got.slices[0].tiled_or_linear.row_stride_B, want_pitch);
   CHECK_MSG(got.data_size_B == (uint64_t)want_pitch *
                                     util_format_get_nblocksy(format, height),
             "%s: data_size_B %" PRIu64 " is not pitch x %u block rows", what,
             got.data_size_B, util_format_get_nblocksy(format, height));
}

static void
test_linear_single_mip(void)
{
   /* 开发板实测：dwm 的共享面与应用翻页缓冲都是 1920x1080 B8G8R8A8、线性、行距
      7680；1366 宽线性面的行距 5632。 */
   check_linear_single(PIPE_FORMAT_B8G8R8A8_UNORM, 1920, 1080, 7680);
   check_linear_single(PIPE_FORMAT_B8G8R8A8_UNORM, 1366, 768, 5632);
   /* D3D11 建的 BC1 共享纹理（开发板未实测，D3D 用户态驱动同一算法）：行距按
    * 块行是 512，64 个块行，总长 32768，不是头部的行距 × 像素高 131072。 */
   check_linear_single(PIPE_FORMAT_DXT1_RGBA, 256, 256, 512);

   /* 同一张单级单层图像按隐式与显式（行距相同）各算一次：行距、各级偏移与字节
    * 数相同，隐式总长按 4 KiB 取整、显式不取整。1920x1061 B8G8R8A8（开发板实测
    * 的交换链尺寸）两者是 8151040 与 8148480。布局比较因此要按建方实际用的那
    * 一种算（隐式布局的图像传显式行距 0），打开方按显式重算时只核总长不超过。 */
   struct pan_image_layout implicit = { 0 };
   struct pan_image_layout explicit_layout = { 0 };

   CHECK(pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_B8G8R8A8_UNORM,
                                MALI_TEXTURE_DIMENSION_2D, 1920, 1061, 1, 1,
                                DRM_FORMAT_MOD_LINEAR, 0, &implicit));
   CHECK(pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_B8G8R8A8_UNORM,
                                MALI_TEXTURE_DIMENSION_2D, 1920, 1061, 1, 1,
                                DRM_FORMAT_MOD_LINEAR, 7680, &explicit_layout));
   CHECK_MSG(implicit.data_size_B == 8151040u,
             "implicit 1920x1061: data_size_B %" PRIu64 " is not 8151040",
             implicit.data_size_B);
   CHECK_MSG(explicit_layout.data_size_B == 8148480u,
             "explicit 1920x1061: data_size_B %" PRIu64 " is not 8148480",
             explicit_layout.data_size_B);
   explicit_layout.data_size_B = implicit.data_size_B;
   check_same_layout("1920x1061 explicit against implicit", &explicit_layout,
                     &implicit, 1);
}

static void
test_linear_mips(void)
{
   const char *what = "linear R8G8B8A8 64x64 7 levels 4 layers";
   struct pan_image_layout got = { 0 };

   CHECK(pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM,
                                MALI_TEXTURE_DIMENSION_2D, 64, 64, 4, 7,
                                DRM_FORMAT_MOD_LINEAR, 0, &got));

   struct pan_image_layout want = { 0 };
   uint32_t want_stride = 0;
   CHECK(replica_linear_layout(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM, 64, 64, 6,
                               4, TEST_ROW_PITCH_ALIGN, &want, &want_stride));

   check_same_layout(what, &got, &want, 7);
   check_implicit_invariants(what, &got, 7, 4);

   /* 显式行距给了但级数与层数不是单级单层：按隐式布局算，行距不等于给的值。 */
   struct pan_image_layout ignored = { 0 };
   CHECK(pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM,
                                MALI_TEXTURE_DIMENSION_2D, 64, 64, 4, 7,
                                DRM_FORMAT_MOD_LINEAR, 1024, &ignored));
   check_same_layout("linear 7 levels with an ignored explicit pitch", &ignored,
                     &want, 7);
}

static void
check_afbc_051(enum pipe_format format, unsigned width, unsigned height,
               uint32_t want_pitch)
{
   char what[96];
   struct pan_image_layout got = { 0 };

   snprintf(what, sizeof(what), "AFBC 0x51 %s %ux%u", util_format_name(format),
            width, height);

   CHECK(pan_wddm_shared_layout(TEST_ARCH, format, MALI_TEXTURE_DIMENSION_2D,
                                width, height, 1, 1, TEST_AFBC_051, 0, &got));

   struct pan_image_layout want = { 0 };
   uint32_t want_row_pitch = 0, want_header = 0;
   CHECK(replica_afbc_051_layout(TEST_ARCH, format, width, height, &want,
                                 &want_row_pitch, &want_header));

   check_same_layout(what, &got, &want, 1);

   /* panfrost_afbc_primary_layout 交出去的三项：行距、头长、总长。 */
   struct pan_image_plane plane = { 0 };
   struct pan_image img = {
      .props = {
         .modifier = TEST_AFBC_051,
         .format = format,
         .extent_px = { .width = width, .height = height, .depth = 1 },
         .nr_samples = 1,
         .dim = MALI_TEXTURE_DIMENSION_2D,
         .nr_slices = 1,
         .array_size = 1,
      },
      .mod_handler = pan_mod_get_handler(TEST_ARCH, TEST_AFBC_051),
      .planes = { &plane },
   };
   plane.layout = got;

   CHECK_MSG(pan_image_get_wsi_row_pitch(&img, 0, 0) == want_row_pitch,
             "%s: row pitch is not %u", what, want_row_pitch);
   CHECK_MSG(got.slices[0].afbc.header.surface_size_B == want_header,
             "%s: header size is not %u", what, want_header);
   CHECK_MSG(got.slices[0].size_B == want.slices[0].size_B,
             "%s: total size is not %" PRIu64, what, want.slices[0].size_B);
   /* 单级单层时总大小是层距（= 级大小按 64 取整）再按 4096 取整：AFBC 的级大小
    * 不含这段尾部填充，所以两项不一定相等。 */
   CHECK_MSG(got.data_size_B == ALIGN_POT(got.slices[0].size_B, 4096),
             "%s: data_size_B %" PRIu64 " is not the level 0 size %" PRIu64
             " aligned to 4096",
             what, got.data_size_B, got.slices[0].size_B);

   /* 打开方（PanVK 导入、gallium 打开）按描述里的行距走显式布局重算：各级偏移、
    * 字节数、头部行距与面距与建方的隐式布局逐项相同，只有总长不按 4096 取整，
    * 不大于隐式的总长。打开方因此只核"总长不超过"，不核相等。 */
   struct pan_image_layout reopened = { 0 };
   char what_explicit[128];

   snprintf(what_explicit, sizeof(what_explicit),
            "%s reopened with explicit row pitch %u", what, want_row_pitch);
   CHECK(pan_wddm_shared_layout(TEST_ARCH, format, MALI_TEXTURE_DIMENSION_2D,
                                width, height, 1, 1, TEST_AFBC_051,
                                want_row_pitch, &reopened));
   CHECK_MSG(reopened.data_size_B <= got.data_size_B,
             "%s: data_size_B %" PRIu64 " is larger than the implicit %" PRIu64,
             what_explicit, reopened.data_size_B, got.data_size_B);
   CHECK_MSG(reopened.data_size_B == got.slices[0].size_B,
             "%s: data_size_B %" PRIu64 " is not the level 0 size %" PRIu64,
             what_explicit, reopened.data_size_B, got.slices[0].size_B);
   /* 总长已核过，其余逐项比 */
   reopened.data_size_B = got.data_size_B;
   check_same_layout(what_explicit, &reopened, &got, 1);

   if (want_pitch) {
      CHECK_MSG(want_row_pitch == want_pitch,
                "%s: row pitch %u is not %u (board)", what, want_row_pitch,
                want_pitch);
   }
}

static void
test_afbc_051(void)
{
   /* 1366 宽的行距 5504 是开发板实测（AFBC 主表面，1366 是 86 个 16 像素超块）。 */
   check_afbc_051(PIPE_FORMAT_B8G8R8A8_UNORM, 1366, 768, 5504);
   check_afbc_051(PIPE_FORMAT_B8G8R8A8_UNORM, 1920, 1080, 0);
   check_afbc_051(PIPE_FORMAT_B8G8R8A8_UNORM, 3840, 2160, 0);
}

/* 16x16 交错：新函数自己的结果与复刻的同类调用逐字段相同，再按
 * pan_image_layout_init 的公式核总长、各级偏移与行距对齐。AFBC 带 TILED 位不在
 * 可共享布局表内，新函数拒绝（见 test_u_interleaved_and_tiled_afbc）。 */
static void
check_implicit_modifier(uint64_t modifier, unsigned mip_levels)
{
   char what[128];
   struct pan_image_layout got = { 0 };

   snprintf(what, sizeof(what), "%s 0x%016" PRIx64 " R8G8B8A8 256x256 %u levels",
            drm_is_afbc(modifier) ? "AFBC" : "u-interleaved", modifier,
            mip_levels);

   CHECK(pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM,
                                MALI_TEXTURE_DIMENSION_2D, 256, 256, 1,
                                mip_levels, modifier, 0, &got));

   struct pan_image_plane plane = { 0 };
   struct pan_image img = {
      .props = {
         .modifier = modifier,
         .format = PIPE_FORMAT_R8G8B8A8_UNORM,
         .extent_px = { .width = 256, .height = 256, .depth = 1 },
         .nr_samples = 1,
         .dim = MALI_TEXTURE_DIMENSION_2D,
         .nr_slices = mip_levels,
         .array_size = 1,
      },
      .mod_handler = pan_mod_get_handler(TEST_ARCH, modifier),
   };
   img.planes[0] = &plane;
   CHECK(img.mod_handler &&
         pan_image_layout_init(TEST_ARCH, &img, 0, NULL));

   check_same_layout(what, &got, &plane.layout, mip_levels);
   check_implicit_invariants(what, &got, mip_levels, 1);

   /* 16x16 交错的行距按 64 字节对齐（pan_mod_linear_init_slice_layout 的
    * align_mask 取到 63）。 */
   if (!drm_is_afbc(modifier)) {
      for (unsigned l = 0; l < mip_levels; l++) {
         CHECK_MSG((got.slices[l].tiled_or_linear.row_stride_B % 64) == 0,
                   "%s: level %u row stride %u is not 64-byte aligned", what, l,
                   got.slices[l].tiled_or_linear.row_stride_B);
      }
   }
}

static void
test_u_interleaved_and_tiled_afbc(void)
{
   struct pan_image_layout out = { 0 };

   check_implicit_modifier(DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED, 1);
   check_implicit_modifier(DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED, 7);

   /* AFBC 带 TILED 位（PanVK 给多级图像选的候选）不在可共享布局表内：两个创建方
    * 不建、描述块不收，共用函数拒绝。 */
   CHECK(!pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM,
                                 MALI_TEXTURE_DIMENSION_2D, 256, 256, 1, 1,
                                 TEST_AFBC_TILED, 0, &out));
   CHECK(!pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM,
                                 MALI_TEXTURE_DIMENSION_2D, 256, 256, 1, 7,
                                 TEST_AFBC_TILED_YTR, 0, &out));
}

/* 开发板实测的 D3D11 共享纹理头部（vkinterop -ext d3d11 的 fmt_r8g8b8a8_mips7）：
 * width=256 height=256 pitch=1024 format=28 mips=7 array=1 modifier=0x0
 * alloc_size=352256；同形单级纹理（kmt_import）alloc_size=262144。Vulkan 导入时
 * 按这组属性调共用函数（多级时显式行距为 0），结果必须与 D3D 用户态驱动建时
 * 的布局（复刻的 panfrost_wddm_shared_linear_layout）逐字段相同，总长等于开发板的
 * alloc_size，第 0 级行距等于头部的 pitch。 */
static void
check_board_d3d11_linear(unsigned mip_levels, unsigned layers,
                         uint32_t explicit_pitch, uint64_t want_size)
{
   char what[96];
   struct pan_image_layout got = { 0 };
   struct pan_image_layout want = { 0 };
   uint32_t want_stride = 0;

   snprintf(what, sizeof(what), "board D3D11 R8G8B8A8 256x256 %u levels %u layers",
            mip_levels, layers);

   CHECK(pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM,
                                MALI_TEXTURE_DIMENSION_2D, 256, 256, layers,
                                mip_levels, DRM_FORMAT_MOD_LINEAR,
                                explicit_pitch, &got));
   CHECK(replica_linear_layout(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM, 256, 256,
                               mip_levels - 1, layers, TEST_ROW_PITCH_ALIGN,
                               &want, &want_stride));
   check_same_layout(what, &got, &want, mip_levels);

   CHECK_MSG(got.slices[0].tiled_or_linear.row_stride_B == 1024,
             "%s: level 0 row stride %u is not the header pitch 1024", what,
             got.slices[0].tiled_or_linear.row_stride_B);
   if (want_size) {
      CHECK_MSG(got.data_size_B == want_size,
                "%s: data_size_B %" PRIu64 " is not the board alloc_size %" PRIu64,
                what, got.data_size_B, want_size);
   }
   printf("INFO %s: data_size_B %" PRIu64 " array_stride_B %" PRIu64 "\n", what,
          got.data_size_B, got.array_stride_B);
}

/* PanVK 给 OPTIMAL 图像选的 AFBC 修饰符按隐式布局算出的总长。开发板上 7 级 mip
 * 的最优排布要 360448 字节、单级要大于 262144（被拒的原因行），这里把候选修饰符
 * 逐个算出来并打印 INFO；没有期望值与断言，输出不构成判据。 */
static void
info_afbc_candidates(void)
{
   PAN_SUPPORTED_MODIFIERS(mods);

   for (unsigned i = 0; i < ARRAY_SIZE(mods); i++) {
      if (!drm_is_afbc(mods[i]))
         continue;

      for (unsigned levels = 1; levels <= 7; levels += 6) {
         struct pan_image_plane plane = { 0 };
         struct pan_image img = {
            .props = {
               .modifier = mods[i],
               .format = PIPE_FORMAT_R8G8B8A8_UNORM,
               .extent_px = { .width = 256, .height = 256, .depth = 1 },
               .nr_samples = 1,
               .dim = MALI_TEXTURE_DIMENSION_2D,
               .nr_slices = levels,
               .array_size = 1,
            },
            .mod_handler = pan_mod_get_handler(TEST_ARCH, mods[i]),
         };
         img.planes[0] = &plane;

         if (!img.mod_handler ||
             !pan_afbc_supports_format(TEST_ARCH, img.props.format) ||
             !pan_image_layout_init(TEST_ARCH, &img, 0, NULL)) {
            printf("INFO AFBC 0x%016" PRIx64 " R8G8B8A8 256x256 %u levels: "
                   "no layout\n", mods[i], levels);
            continue;
         }

         printf("INFO AFBC 0x%016" PRIx64 " R8G8B8A8 256x256 %u levels: "
                "data_size_B %" PRIu64 "\n",
                mods[i], levels, plane.layout.data_size_B);
      }
   }
}

static void
test_board_d3d11(void)
{
   check_board_d3d11_linear(7, 1, 0, 352256);
   /* 多级时调用方给了显式行距也被忽略 */
   check_board_d3d11_linear(7, 1, 1024, 352256);
   check_board_d3d11_linear(1, 1, 1024, 262144);
   /* 多层：开发板没有实测，按同一规则与建侧逐字段比较 */
   check_board_d3d11_linear(7, 6, 0, 0);
   check_board_d3d11_linear(1, 4, 0, 0);
   info_afbc_candidates();
}

static void
test_bad_input(void)
{
   struct pan_image_layout out = { 0 };

   /* 宽、高、层数为 0，级数为 0 与越界，架构号没有处理表。 */
   CHECK(!pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM,
                                 MALI_TEXTURE_DIMENSION_2D, 0, 1080, 1, 1,
                                 DRM_FORMAT_MOD_LINEAR, 0, &out));
   CHECK(!pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM,
                                 MALI_TEXTURE_DIMENSION_2D, 64, 0, 1, 1,
                                 DRM_FORMAT_MOD_LINEAR, 0, &out));
   CHECK(!pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM,
                                 MALI_TEXTURE_DIMENSION_2D, 64, 64, 0, 1,
                                 DRM_FORMAT_MOD_LINEAR, 0, &out));
   CHECK(!pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM,
                                 MALI_TEXTURE_DIMENSION_2D, 64, 64, 1, 0,
                                 DRM_FORMAT_MOD_LINEAR, 0, &out));
   CHECK(!pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM,
                                 MALI_TEXTURE_DIMENSION_2D, 64, 64, 1,
                                 MAX_MIP_LEVELS + 1, DRM_FORMAT_MOD_LINEAR, 0,
                                 &out));
   CHECK(!pan_wddm_shared_layout(8, PIPE_FORMAT_R8G8B8A8_UNORM,
                                 MALI_TEXTURE_DIMENSION_2D, 64, 64, 1, 1,
                                 DRM_FORMAT_MOD_LINEAR, 0, &out));

   /* 修饰符不在共享描述携带的三种里：AFRC 只在被显式要求时使用。失败时出参不
    * 写。 */
   memset(&out, 0xAA, sizeof(out));
   struct pan_image_layout before = out;
   CHECK(!pan_wddm_shared_layout(
      TEST_ARCH, PIPE_FORMAT_B8G8R8A8_UNORM, MALI_TEXTURE_DIMENSION_2D, 256,
      256, 1, 1,
      DRM_FORMAT_MOD_ARM_AFRC(
         AFRC_FORMAT_MOD_CU_SIZE_P0(AFRC_FORMAT_MOD_CU_SIZE_16)),
      0, &out));
   CHECK(memcmp(&out, &before, sizeof(out)) == 0);

   /* 64 KiB 交错布局在修饰符偏好表里，但不在可共享布局表里：不能写成共享资源 */
   CHECK(pan_wddm_shared_mod_find(DRM_FORMAT_MOD_ARM_INTERLEAVED_64K) == NULL);
   CHECK(!pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_B8G8R8A8_UNORM,
                                 MALI_TEXTURE_DIMENSION_2D, 256, 256, 1, 1,
                                 DRM_FORMAT_MOD_ARM_INTERLEAVED_64K, 0, &out));
   CHECK(memcmp(&out, &before, sizeof(out)) == 0);
   memset(&out, 0, sizeof(out));

   /* 修饰符与格式不配：AFBC 只压它有内部格式的格式。R32G32B32A32_FLOAT 在 v10 上
    * 没有 AFBC 内部格式（pan_afbc_format 的 v9+ 分支先换成 UNORM 再查表，表里没有
    * R32G32B32A32）。它上面的 16 位浮点 R16G16B16A16_FLOAT 反而能压：v10 把它换成
    * R16G16B16A16_UNORM，那是 PAN_AFBC_MODE_R16G16B16A16，见下一条。 */
   CHECK(!pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_R32G32B32A32_FLOAT,
                                 MALI_TEXTURE_DIMENSION_2D, 256, 256, 1, 1,
                                 TEST_AFBC_051, 0, &out));
   CHECK(pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_R16G16B16A16_FLOAT,
                                MALI_TEXTURE_DIMENSION_2D, 256, 256, 1, 1,
                                TEST_AFBC_051, 0, &out));

   /* 只供 AFBC 的打包 YUV 格式不收线性与交错。 */
   CHECK(!pan_wddm_shared_layout(TEST_ARCH,
                                 PIPE_FORMAT_R8G8B8_420_UNORM_PACKED,
                                 MALI_TEXTURE_DIMENSION_2D, 256, 256, 1, 1,
                                 DRM_FORMAT_MOD_LINEAR, 0, &out));
   CHECK(!pan_wddm_shared_layout(TEST_ARCH,
                                 PIPE_FORMAT_R8G8B8_420_UNORM_PACKED,
                                 MALI_TEXTURE_DIMENSION_2D, 256, 256, 1, 1,
                                 DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED,
                                 0, &out));

   /* 显式行距不够宽（1920 宽要 7680 字节）与没对齐（7681 不是 64 的倍数）。 */
   CHECK(!pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_B8G8R8A8_UNORM,
                                 MALI_TEXTURE_DIMENSION_2D, 1920, 1080, 1, 1,
                                 DRM_FORMAT_MOD_LINEAR, 4096, &out));
   CHECK(!pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_B8G8R8A8_UNORM,
                                 MALI_TEXTURE_DIMENSION_2D, 1920, 1080, 1, 1,
                                 DRM_FORMAT_MOD_LINEAR, 7681, &out));

   /* 不认识的修饰符（高 4 位不是本驱动认的厂商号）同样拒绝。 */
   CHECK(!pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_B8G8R8A8_UNORM,
                                 MALI_TEXTURE_DIMENSION_2D, 64, 64, 1, 1,
                                 DRM_FORMAT_MOD_LINEAR | (1ull << 60), 0,
                                 &out));
}

/* ---- 可共享布局表与唯一行距函数 ----------------------------------------- */

/* pan_wddm_shared_desc_test 里三种表外修饰符的字面值与 DRM 头的宏相同。 */
static void
test_out_of_table_literals(void)
{
   CHECK(DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 |
                                 AFBC_FORMAT_MOD_SPARSE) ==
         0x0800000000000041ull);
   CHECK(DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_32x8 |
                                 AFBC_FORMAT_MOD_SPLIT |
                                 AFBC_FORMAT_MOD_SPARSE) ==
         0x0800000000000062ull);
   CHECK(DRM_FORMAT_MOD_ARM_AFRC(
            AFRC_FORMAT_MOD_CU_SIZE_P0(AFRC_FORMAT_MOD_CU_SIZE_16)) ==
         0x0820000000000001ull);
   CHECK(TEST_AFBC_051 == PAN_WDDM_SHARED_MOD_AFBC_0X51);
   CHECK(DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED ==
         PAN_WDDM_SHARED_MOD_U_INTERLEAVED);
}

/* PanVK 建图的走法：同一组属性调 pan_image_layout_init，取
 * pan_image_get_wsi_row_pitch。唯一行距函数的结果必须与它相同。 */
static uint32_t
panvk_style_wsi_row_pitch(enum pipe_format format, uint64_t modifier,
                          unsigned width, unsigned height,
                          struct pan_image_layout *out)
{
   struct pan_image_plane plane = { 0 };
   struct pan_image img = {
      .props = {
         .modifier = modifier,
         .format = format,
         .extent_px = { .width = width, .height = height, .depth = 1 },
         .nr_samples = 1,
         .dim = MALI_TEXTURE_DIMENSION_2D,
         .nr_slices = 1,
         .array_size = 1,
      },
      .mod_handler = pan_mod_get_handler(TEST_ARCH, modifier),
      .planes = { &plane },
   };

   if (!img.mod_handler || !pan_image_layout_init(TEST_ARCH, &img, 0, NULL))
      return 0;
   *out = plane.layout;
   return pan_image_get_wsi_row_pitch(&img, 0, 0);
}

/* 交叉：v10 上 AFBC 支持的每个单平面格式、宽 64 与 100，共用布局函数 + 唯一行距
 * 函数（D3D12 建共享资源与 PanVK 导出都走这条）= PanVK 建图的
 * pan_image_get_wsi_row_pitch = 超级块列数 × 16 × 每像素字节数。每像素字节数不是
 * 4 的格式另打一行 INFO：按超级块列数 × 64 记的行距在这些格式上与 PanVK 不同。 */
static void
test_wsi_row_pitch_afbc_formats(void)
{
   static const unsigned widths[] = { 64, 100 };
   unsigned formats = 0;

   for (unsigned f = 1; f < PIPE_FORMAT_COUNT; f++) {
      const enum pipe_format format = (enum pipe_format)f;

      /* 打包与子采样的 YUV 格式没有 DXGI 对应、不走共享，超级块的元素也不是
       * 像素，按像素的公式不适用，跳过。 */
      if (util_format_get_num_planes(format) != 1 ||
          util_format_is_compressed(format) || util_format_is_yuv(format) ||
          util_format_get_blockwidth(format) != 1 ||
          !pan_afbc_supports_format(TEST_ARCH, format))
         continue;

      const unsigned bpp = util_format_get_blocksize(format);
      bool counted = false;

      for (unsigned w = 0; w < ARRAY_SIZE(widths); w++) {
         struct pan_image_layout shared = { 0 };
         struct pan_image_layout panvk = { 0 };
         const unsigned width = widths[w];

         if (!pan_wddm_shared_layout(TEST_ARCH, format,
                                     MALI_TEXTURE_DIMENSION_2D, width, 64, 1, 1,
                                     TEST_AFBC_051, 0, &shared))
            continue;

         const uint32_t unique = pan_wddm_shared_wsi_row_pitch(
            TEST_ARCH, format, TEST_AFBC_051, &shared, 0);
         const uint32_t panvk_pitch =
            panvk_style_wsi_row_pitch(format, TEST_AFBC_051, width, 64, &panvk);
         const uint32_t formula = DIV_ROUND_UP(width, 16) * 16 * bpp;

         CHECK_MSG(unique == panvk_pitch && unique == formula,
                   "AFBC 0x51 %s width %u: unique %u, PanVK %u, formula %u",
                   util_format_name(format), width, unique, panvk_pitch,
                   formula);
         CHECK_MSG((unique % pan_wddm_shared_mod_find(TEST_AFBC_051)
                                ->pitch_align) == 0,
                   "AFBC 0x51 %s width %u: pitch %u breaks the table alignment",
                   util_format_name(format), width, unique);
         if (!counted) {
            formats++;
            counted = true;
         }
         if (bpp != 4 && w == 0) {
            printf("INFO AFBC 0x51 %s bpp %u width %u: WSI row pitch %u, "
                   "superblock columns x 64 would be %u\n",
                   util_format_name(format), bpp, width, unique,
                   DIV_ROUND_UP(width, 16) * 64);
         }
      }
   }
   CHECK_MSG(formats > 0, "no AFBC format was checked");
   printf("INFO AFBC 0x51 formats checked: %u\n", formats);

   /* 脚本算出（calc_expect.txt）："W=64 bpp=8: panvk=512"、"W=100 bpp=4:
    * panvk=448"。 */
   struct pan_image_layout layout = { 0 };

   CHECK(pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_R16G16B16A16_FLOAT,
                                MALI_TEXTURE_DIMENSION_2D, 64, 64, 1, 1,
                                TEST_AFBC_051, 0, &layout));
   CHECK(pan_wddm_shared_wsi_row_pitch(TEST_ARCH,
                                       PIPE_FORMAT_R16G16B16A16_FLOAT,
                                       TEST_AFBC_051, &layout, 0) == 512);
   CHECK(pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM,
                                MALI_TEXTURE_DIMENSION_2D, 100, 64, 1, 1,
                                TEST_AFBC_051, 0, &layout));
   CHECK(pan_wddm_shared_wsi_row_pitch(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM,
                                       TEST_AFBC_051, &layout, 0) == 448);
}

/* 线性与 16x16 交错同样交叉：唯一行距函数 = PanVK 建图的行距；16x16 交错是交错块
 * 行字节除以 16（256 宽的 R8G8B8A8 为 16384 / 16 = 1024）。 */
static void
test_wsi_row_pitch_linear_u_tiled(void)
{
   static const uint64_t mods[] = {
      DRM_FORMAT_MOD_LINEAR,
      DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED,
   };
   static const enum pipe_format formats[] = {
      PIPE_FORMAT_R8G8B8A8_UNORM, PIPE_FORMAT_R16G16B16A16_FLOAT,
      PIPE_FORMAT_B5G6R5_UNORM,   PIPE_FORMAT_R8_UNORM,
      PIPE_FORMAT_DXT1_RGBA,
   };
   static const unsigned widths[] = { 64, 100 };

   for (unsigned m = 0; m < ARRAY_SIZE(mods); m++) {
      for (unsigned f = 0; f < ARRAY_SIZE(formats); f++) {
         for (unsigned w = 0; w < ARRAY_SIZE(widths); w++) {
            struct pan_image_layout shared = { 0 };
            struct pan_image_layout panvk = { 0 };
            const unsigned width = widths[w];

            CHECK(pan_wddm_shared_layout(TEST_ARCH, formats[f],
                                         MALI_TEXTURE_DIMENSION_2D, width, 64,
                                         1, 1, mods[m], 0, &shared));
            const uint32_t unique = pan_wddm_shared_wsi_row_pitch(
               TEST_ARCH, formats[f], mods[m], &shared, 0);
            const uint32_t panvk_pitch =
               panvk_style_wsi_row_pitch(formats[f], mods[m], width, 64, &panvk);

            CHECK_MSG(unique != 0 && unique == panvk_pitch,
                      "%s 0x%016" PRIx64 " width %u: unique %u, PanVK %u",
                      util_format_name(formats[f]), mods[m], width, unique,
                      panvk_pitch);
            /* 表里每行的对齐：线性 64、16x16 交错 4（宽 100 的 R8 为 112）。 */
            CHECK_MSG((unique % pan_wddm_shared_mod_find(mods[m])
                                   ->pitch_align) == 0,
                      "%s 0x%016" PRIx64 " width %u: pitch %u breaks the table "
                      "alignment",
                      util_format_name(formats[f]), mods[m], width, unique);
         }
      }
   }

   struct pan_image_layout layout = { 0 };

   CHECK(pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM,
                                MALI_TEXTURE_DIMENSION_2D, 256, 256, 1, 1,
                                DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED, 0,
                                &layout));
   CHECK(pan_wddm_shared_wsi_row_pitch(
            TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM,
            DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED, &layout, 0) == 1024);
}

/* 开发板实测（第 15 包 vki-arm64-d3d12.txt 的 vk_export_image_to_d3d12 desc 行）：
 * "item=bc1_unorm ... width=64 height=64 ... modifier=0x0 image_size=4096
 * row_pitch=128"；"item=r8g8b8a8_srgb ... width=64 height=64 ...
 * modifier=0x800000000000051 image_size=20480 row_pitch=256"。共用布局函数与唯一
 * 行距函数算出同值。 */
static void
test_wsi_row_pitch_board(void)
{
   struct pan_image_layout layout = { 0 };

   CHECK(pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_DXT1_RGBA,
                                MALI_TEXTURE_DIMENSION_2D, 64, 64, 1, 1,
                                DRM_FORMAT_MOD_LINEAR, 0, &layout));
   CHECK_MSG(pan_wddm_shared_wsi_row_pitch(TEST_ARCH, PIPE_FORMAT_DXT1_RGBA,
                                           DRM_FORMAT_MOD_LINEAR, &layout,
                                           0) == 128,
             "board BC1 64x64 linear: row pitch is not 128");
   CHECK_MSG(layout.data_size_B == 4096,
             "board BC1 64x64 linear: data_size_B %" PRIu64 " is not 4096",
             layout.data_size_B);

   CHECK(pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_SRGB,
                                MALI_TEXTURE_DIMENSION_2D, 64, 64, 1, 1,
                                TEST_AFBC_051, 0, &layout));
   CHECK_MSG(pan_wddm_shared_wsi_row_pitch(TEST_ARCH,
                                           PIPE_FORMAT_R8G8B8A8_SRGB,
                                           TEST_AFBC_051, &layout, 0) == 256,
             "board R8G8B8A8_SRGB 64x64 AFBC 0x51: row pitch is not 256");
   CHECK_MSG(layout.data_size_B == 20480,
             "board R8G8B8A8_SRGB 64x64 AFBC 0x51: data_size_B %" PRIu64
             " is not 20480",
             layout.data_size_B);
}

/* 唯一行距函数的拒绝：表外修饰符（布局由 pan_image_layout_init 算得出也不认）、
 * 空布局、级号越界、架构没有处理表，都回 0。 */
static void
test_wsi_row_pitch_rejects(void)
{
   struct pan_image_layout tiled = { 0 };

   CHECK(panvk_style_wsi_row_pitch(PIPE_FORMAT_R8G8B8A8_UNORM, TEST_AFBC_TILED,
                                   256, 256, &tiled) != 0);
   CHECK(pan_wddm_shared_wsi_row_pitch(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM,
                                       TEST_AFBC_TILED, &tiled, 0) == 0);
   CHECK(pan_wddm_shared_wsi_row_pitch(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM,
                                       DRM_FORMAT_MOD_LINEAR, NULL, 0) == 0);
   CHECK(pan_wddm_shared_wsi_row_pitch(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM,
                                       DRM_FORMAT_MOD_LINEAR, &tiled,
                                       MAX_MIP_LEVELS) == 0);
   CHECK(pan_wddm_shared_wsi_row_pitch(8, PIPE_FORMAT_R8G8B8A8_UNORM,
                                       DRM_FORMAT_MOD_LINEAR, &tiled, 0) == 0);
}

/* 两平面深度模板的平面格式与逐平面布局。平面格式照 PanVK 的 select_plane_pfmt；
 * 64×64 的 16x16 交错期望值由 16x16 交错的规则独立算出（行字节 16 行 × 64 宽 ×
 * 每像素字节，按 64 取整；data_size 按 4096 取整）：Z24X8 与 Z32_FLOAT 平面行字节
 * 4096、WSI 行距 256、16384 字节；S8 平面行字节 1024、4096 字节。平面 1 起点是
 * 平面 0 的 data_size（16384），合计 20480。 */
static void
test_depth_stencil_planes(void)
{
   const uint64_t ui = DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED;
   struct pan_image_layout p0 = { 0 };
   struct pan_image_layout p1 = { 0 };
   enum pipe_format f0;
   enum pipe_format f1;

   CHECK(pan_wddm_shared_layout_plane_format(PIPE_FORMAT_Z32_FLOAT, ui, 1, 0) ==
         PIPE_FORMAT_Z32_FLOAT);
   CHECK(pan_wddm_shared_layout_plane_format(PIPE_FORMAT_Z32_FLOAT, ui, 1, 1) ==
         PIPE_FORMAT_NONE);
   CHECK(pan_wddm_shared_layout_plane_format(PIPE_FORMAT_Z24_UNORM_S8_UINT, ui,
                                             2, 0) == PIPE_FORMAT_Z24X8_UNORM);
   CHECK(pan_wddm_shared_layout_plane_format(PIPE_FORMAT_Z24_UNORM_S8_UINT, ui,
                                             2, 1) == PIPE_FORMAT_S8_UINT);
   CHECK(pan_wddm_shared_layout_plane_format(PIPE_FORMAT_Z32_FLOAT_S8X24_UINT,
                                             ui, 2, 0) == PIPE_FORMAT_Z32_FLOAT);
   CHECK(pan_wddm_shared_layout_plane_format(PIPE_FORMAT_Z32_FLOAT_S8X24_UINT,
                                             ui, 2, 1) == PIPE_FORMAT_S8_UINT);
   /* AFBC 下 PanVK 换成打包 Z24，可共享的深度模板不用；非深度模板的两平面与
    * 平面数越界都回 NONE。 */
   CHECK(pan_wddm_shared_layout_plane_format(PIPE_FORMAT_Z24_UNORM_S8_UINT,
                                             TEST_AFBC_051, 2, 0) ==
         PIPE_FORMAT_NONE);
   CHECK(pan_wddm_shared_layout_plane_format(PIPE_FORMAT_R8G8B8A8_UNORM, ui, 2,
                                             0) == PIPE_FORMAT_NONE);
   CHECK(pan_wddm_shared_layout_plane_format(PIPE_FORMAT_Z24_UNORM_S8_UINT, ui,
                                             3, 0) == PIPE_FORMAT_NONE);
   CHECK(pan_wddm_shared_layout_plane_format(PIPE_FORMAT_Z24_UNORM_S8_UINT, ui,
                                             2, 2) == PIPE_FORMAT_NONE);

   f0 = pan_wddm_shared_layout_plane_format(PIPE_FORMAT_Z32_FLOAT_S8X24_UINT, ui,
                                            2, 0);
   f1 = pan_wddm_shared_layout_plane_format(PIPE_FORMAT_Z32_FLOAT_S8X24_UINT, ui,
                                            2, 1);
   CHECK(pan_wddm_shared_layout(TEST_ARCH, f0, MALI_TEXTURE_DIMENSION_2D, 64, 64,
                                1, 1, ui, 0, &p0));
   CHECK(pan_wddm_shared_layout(TEST_ARCH, f1, MALI_TEXTURE_DIMENSION_2D, 64, 64,
                                1, 1, ui, 0, &p1));
   CHECK(p0.slices[0].tiled_or_linear.row_stride_B == 4096u);
   CHECK(p0.data_size_B == 16384u);
   CHECK(pan_wddm_shared_wsi_row_pitch(TEST_ARCH, f0, ui, &p0, 0) == 256u);
   CHECK(p1.slices[0].tiled_or_linear.row_stride_B == 1024u);
   CHECK(p1.data_size_B == 4096u);
   CHECK(p0.data_size_B + p1.data_size_B == 20480u);
}

/* ---- 布局事实与"能否按布局打开" ------------------------------------------ */

/* 按创建方的写法填一份描述块的布局字段（D3D12 建共享资源与 PanVK 导出都按
 * pan_wddm_shared_layout_facts 的六项写）。 */
static void
desc_from_facts(struct pan_wddm_shared_desc *d,
                const struct pan_wddm_shared_layout_facts *f)
{
   memset(d, 0, sizeof(*d));
   d->magic = PAN_WDDM_SHARED_DESC_MAGIC;
   d->version = PAN_WDDM_SHARED_DESC_VERSION;
   d->size = sizeof(*d);
   d->flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE;
   d->resource_type = PAN_WDDM_SHARED_RT_TEXTURE2D;
   d->modifier = f->modifier;
   d->layout_class = pan_wddm_shared_layout_class_of(f->modifier);
   d->plane_count = f->plane_count;
   d->row_pitch = f->row_pitch;
   d->slice_pitch = f->slice_pitch;
   d->plane1_offset = f->plane1_offset;
   d->image_size = f->image_size;
}

/* 开发板实测的两个描述块（第 15 包 vki-arm64-d3d12.txt 的
 * vk_export_image_to_d3d12 desc 行：bc1_unorm 64x64 modifier=0x0 image_size=4096
 * row_pitch=128；r8g8b8a8_srgb 64x64 modifier=0x800000000000051 image_size=20480
 * row_pitch=256）原值对各自重算的布局：接受。 */
static void
test_check_board_descs(void)
{
   struct pan_wddm_shared_layout_facts f;
   struct pan_wddm_shared_desc d;
   struct pan_wddm_shared_diff diff;

   memset(&d, 0, sizeof(d));
   d.modifier = DRM_FORMAT_MOD_LINEAR;
   d.layout_class = PAN_WDDM_SHARED_LAYOUT_LINEAR;
   d.plane_count = 1;
   d.row_pitch = 128;
   d.image_size = 4096;
   CHECK(pan_wddm_shared_layout_recompute(TEST_ARCH, PIPE_FORMAT_DXT1_RGBA,
                                          MALI_TEXTURE_DIMENSION_2D, 64, 64, 1,
                                          1, DRM_FORMAT_MOD_LINEAR, 1, 128, &f));
   CHECK_MSG(pan_wddm_shared_layout_check(&d, &f, &diff),
             "board bc1_unorm: %s recorded %" PRIu64 " local %" PRIu64,
             diff.field ? diff.field : "-", diff.recorded, diff.local);
   CHECK(diff.item == PAN_WDDM_SHARED_DIFF_NONE && diff.field == NULL);

   d.modifier = TEST_AFBC_051;
   d.layout_class = PAN_WDDM_SHARED_LAYOUT_AFBC;
   d.row_pitch = 256;
   d.image_size = 20480;
   /* 创建方（PanVK 导出）是隐式布局，打开方按描述块的行距显式落位：两种都接受 */
   CHECK(pan_wddm_shared_layout_recompute(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_SRGB,
                                          MALI_TEXTURE_DIMENSION_2D, 64, 64, 1,
                                          1, TEST_AFBC_051, 1, 0, &f));
   CHECK_MSG(pan_wddm_shared_layout_check(&d, &f, &diff),
             "board r8g8b8a8_srgb implicit: %s recorded %" PRIu64
             " local %" PRIu64,
             diff.field ? diff.field : "-", diff.recorded, diff.local);
   CHECK(pan_wddm_shared_layout_recompute(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_SRGB,
                                          MALI_TEXTURE_DIMENSION_2D, 64, 64, 1,
                                          1, TEST_AFBC_051, 1, 256, &f));
   CHECK_MSG(pan_wddm_shared_layout_check(&d, &f, &diff),
             "board r8g8b8a8_srgb explicit: %s recorded %" PRIu64
             " local %" PRIu64,
             diff.field ? diff.field : "-", diff.recorded, diff.local);

   /* 本进程选了线性（PANVK_DEBUG=linear 只在一侧设）：修饰符一项拒绝 */
   CHECK(pan_wddm_shared_layout_recompute(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_SRGB,
                                          MALI_TEXTURE_DIMENSION_2D, 64, 64, 1,
                                          1, DRM_FORMAT_MOD_LINEAR, 1, 0, &f));
   CHECK(!pan_wddm_shared_layout_check(&d, &f, &diff) &&
         diff.item == PAN_WDDM_SHARED_DIFF_MODIFIER &&
         strcmp(diff.field, "modifier") == 0 && diff.recorded == TEST_AFBC_051 &&
         diff.local == DRM_FORMAT_MOD_LINEAR);
}

/* 7 级 mip 与 4 层 7 级 mip 的 64x64 R8G8B8A8 线性：按创建方的写法记下描述块后
 * 接受；层距或总长改 64 字节拒绝，差异字段与两侧的值写对。 */
static void
test_check_mips_layers(void)
{
   struct pan_wddm_shared_layout_facts f;
   struct pan_wddm_shared_desc d;
   struct pan_wddm_shared_diff diff;

   CHECK(pan_wddm_shared_layout_recompute(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM,
                                          MALI_TEXTURE_DIMENSION_2D, 64, 64, 1,
                                          7, DRM_FORMAT_MOD_LINEAR, 1, 0, &f));
   CHECK(f.slice_pitch == 0 && f.plane1_offset == 0 && f.row_pitch == 256);
   desc_from_facts(&d, &f);
   CHECK(pan_wddm_shared_layout_check(&d, &f, &diff));

   d.image_size += 64;
   CHECK(!pan_wddm_shared_layout_check(&d, &f, &diff) &&
         diff.item == PAN_WDDM_SHARED_DIFF_IMAGE_SIZE &&
         strcmp(diff.field, "image_size") == 0 &&
         diff.recorded == f.image_size + 64 && diff.local == f.image_size);
   d.image_size -= 64;
   d.slice_pitch = 64;
   CHECK(!pan_wddm_shared_layout_check(&d, &f, &diff) &&
         diff.item == PAN_WDDM_SHARED_DIFF_SLICE_PITCH &&
         strcmp(diff.field, "slice_pitch") == 0 && diff.recorded == 64 &&
         diff.local == 0);

   CHECK(pan_wddm_shared_layout_recompute(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM,
                                          MALI_TEXTURE_DIMENSION_2D, 64, 64, 4,
                                          7, DRM_FORMAT_MOD_LINEAR, 1, 0, &f));
   CHECK(f.slice_pitch != 0 && f.image_size >= 4 * f.slice_pitch);
   desc_from_facts(&d, &f);
   CHECK(pan_wddm_shared_layout_check(&d, &f, &diff));
   d.slice_pitch += 64;
   CHECK(!pan_wddm_shared_layout_check(&d, &f, &diff) &&
         diff.item == PAN_WDDM_SHARED_DIFF_SLICE_PITCH &&
         diff.recorded == f.slice_pitch + 64 && diff.local == f.slice_pitch);
   d.slice_pitch -= 64;
   /* 少 64 字节按 4 KiB 取整后与本进程相同（隐式布局的总长已取整），接受；少一
    * 页拒绝 */
   d.image_size -= 64;
   CHECK(pan_wddm_shared_layout_check(&d, &f, &diff));
   d.image_size -= 4096 - 64;
   CHECK(!pan_wddm_shared_layout_check(&d, &f, &diff) &&
         diff.item == PAN_WDDM_SHARED_DIFF_IMAGE_SIZE);

   /* 总长只按 4 KiB 取整后比：单级 1920x1061 B8G8R8A8 线性的隐式布局记 8151040，
    * 按行距 7680 显式重算是 8148480，接受；记的总长多一页拒绝 */
   CHECK(pan_wddm_shared_layout_recompute(TEST_ARCH, PIPE_FORMAT_B8G8R8A8_UNORM,
                                          MALI_TEXTURE_DIMENSION_2D, 1920, 1061,
                                          1, 1, DRM_FORMAT_MOD_LINEAR, 1, 0, &f));
   CHECK(f.image_size == 8151040u);
   desc_from_facts(&d, &f);
   CHECK(pan_wddm_shared_layout_recompute(TEST_ARCH, PIPE_FORMAT_B8G8R8A8_UNORM,
                                          MALI_TEXTURE_DIMENSION_2D, 1920, 1061,
                                          1, 1, DRM_FORMAT_MOD_LINEAR, 1, 7680,
                                          &f));
   CHECK(f.image_size == 8148480u);
   CHECK(pan_wddm_shared_layout_check(&d, &f, &diff));
   d.image_size += 4096;
   CHECK(!pan_wddm_shared_layout_check(&d, &f, &diff) &&
         diff.item == PAN_WDDM_SHARED_DIFF_IMAGE_SIZE);
}

/* 两平面深度模板：平面 1 起点与合计按逐平面布局（test_depth_stencil_planes 的
 * 16384 与 20480）；平面数、平面 1 起点各改一处拒绝。视频线性的描述块不重算。 */
static void
test_check_planes_and_video(void)
{
   const uint64_t ui = DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED;
   struct pan_wddm_shared_layout_facts f;
   struct pan_wddm_shared_desc d;
   struct pan_wddm_shared_diff diff;

   CHECK(pan_wddm_shared_layout_recompute(
      TEST_ARCH, PIPE_FORMAT_Z32_FLOAT_S8X24_UINT, MALI_TEXTURE_DIMENSION_2D, 64,
      64, 1, 1, ui, 2, 0, &f));
   CHECK(f.plane_count == 2 && f.row_pitch == 256 && f.plane1_offset == 16384 &&
         f.image_size == 20480);
   desc_from_facts(&d, &f);
   CHECK(pan_wddm_shared_layout_check(&d, &f, &diff));
   d.plane1_offset += 4096;
   CHECK(!pan_wddm_shared_layout_check(&d, &f, &diff) &&
         diff.item == PAN_WDDM_SHARED_DIFF_PLANE1_OFFSET &&
         strcmp(diff.field, "plane1_offset") == 0);
   desc_from_facts(&d, &f);
   d.plane_count = 1;
   CHECK(!pan_wddm_shared_layout_check(&d, &f, &diff) &&
         diff.item == PAN_WDDM_SHARED_DIFF_PLANE_COUNT);

   /* 平面格式算不出（两平面而格式不是深度模板）：重算失败，只留修饰符与平面数 */
   CHECK(!pan_wddm_shared_layout_recompute(
      TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM, MALI_TEXTURE_DIMENSION_2D, 64, 64, 1,
      1, ui, 2, 0, &f));
   CHECK(f.modifier == ui && f.plane_count == 2 && f.row_pitch == 0 &&
         f.image_size == 0);

   desc_from_facts(&d, &f);
   d.layout_class = PAN_WDDM_SHARED_LAYOUT_VIDEO_LINEAR;
   CHECK(!pan_wddm_shared_layout_check(&d, &f, &diff) &&
         diff.item == PAN_WDDM_SHARED_DIFF_LAYOUT_CLASS);

   /* 表外修饰符：事实只记修饰符，核对在修饰符一项拒绝 */
   CHECK(pan_wddm_shared_layout_recompute(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM,
                                          MALI_TEXTURE_DIMENSION_2D, 64, 64, 1,
                                          1, DRM_FORMAT_MOD_LINEAR, 1, 0, &f));
   desc_from_facts(&d, &f);
   d.modifier = TEST_AFBC_TILED;
   CHECK(!pan_wddm_shared_layout_check(&d, &f, &diff) &&
         diff.item == PAN_WDDM_SHARED_DIFF_MODIFIER &&
         strcmp(diff.reason, "is not in the shareable layout table") == 0);
   CHECK(!pan_wddm_shared_layout_check(NULL, &f, &diff));
}

/* 头部来源：开发板实测 D3D11 的 256x256 B8G8R8A8 线性头部（行距 1024、分配
 * 262144）与 7 级 mip 头部（分配 352256）。修饰符、行距、总长不超过分配。 */
static void
test_check_head(void)
{
   struct pan_wddm_shared_layout_facts f;
   struct pan_wddm_shared_diff diff;

   CHECK(pan_wddm_shared_layout_recompute(TEST_ARCH, PIPE_FORMAT_B8G8R8A8_UNORM,
                                          MALI_TEXTURE_DIMENSION_2D, 256, 256, 1,
                                          1, DRM_FORMAT_MOD_LINEAR, 1, 1024, &f));
   CHECK(pan_wddm_shared_layout_check_head(DRM_FORMAT_MOD_LINEAR, 1024, 262144,
                                           &f, &diff));
   CHECK(!pan_wddm_shared_layout_check_head(TEST_AFBC_051, 1024, 262144, &f,
                                            &diff) &&
         diff.item == PAN_WDDM_SHARED_DIFF_MODIFIER &&
         strcmp(diff.field, "Modifier") == 0);
   CHECK(!pan_wddm_shared_layout_check_head(DRM_FORMAT_MOD_LINEAR, 1280, 262144,
                                            &f, &diff) &&
         diff.item == PAN_WDDM_SHARED_DIFF_ROW_PITCH &&
         strcmp(diff.field, "Pitch") == 0 && diff.local == 1024);
   CHECK(!pan_wddm_shared_layout_check_head(DRM_FORMAT_MOD_LINEAR, 1024,
                                            262144 - 4096, &f, &diff) &&
         diff.item == PAN_WDDM_SHARED_DIFF_IMAGE_SIZE &&
         strcmp(diff.field, "Size") == 0);

   CHECK(pan_wddm_shared_layout_recompute(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM,
                                          MALI_TEXTURE_DIMENSION_2D, 256, 256, 1,
                                          7, DRM_FORMAT_MOD_LINEAR, 1, 0, &f));
   CHECK(f.image_size == 352256u);
   CHECK(pan_wddm_shared_layout_check_head(DRM_FORMAT_MOD_LINEAR, 1024, 352256,
                                           &f, &diff));
}

/* 本进程建出的布局与共用函数结果的逐项比较：相同回 NULL；改总长、层距、某一级
 * 的偏移或行距各回对应的项与级号。 */
static void
test_compare(void)
{
   struct pan_image_layout a = { 0 };
   struct pan_image_layout b;
   unsigned level = 99;
   uint64_t x = 0, y = 0;

   CHECK(pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM,
                                MALI_TEXTURE_DIMENSION_2D, 64, 64, 1, 7,
                                DRM_FORMAT_MOD_LINEAR, 0, &a));
   b = a;
   CHECK(pan_wddm_shared_layout_compare(&a, &b, 7, DRM_FORMAT_MOD_LINEAR, &level,
                                        &x, &y) == NULL);
   b.data_size_B += 4096;
   CHECK(pan_wddm_shared_layout_compare(&a, &b, 7, DRM_FORMAT_MOD_LINEAR, &level,
                                        &x, &y) != NULL &&
         strcmp(pan_wddm_shared_layout_compare(&a, &b, 7, DRM_FORMAT_MOD_LINEAR,
                                               NULL, NULL, NULL),
                "data size") == 0);
   b = a;
   b.slices[3].offset_B += 64;
   CHECK(strcmp(pan_wddm_shared_layout_compare(&a, &b, 7, DRM_FORMAT_MOD_LINEAR,
                                               &level, &x, &y),
                "mip offset") == 0 &&
         level == 3 && y == x + 64);
   b = a;
   b.slices[5].tiled_or_linear.row_stride_B += 64;
   CHECK(strcmp(pan_wddm_shared_layout_compare(&a, &b, 7, DRM_FORMAT_MOD_LINEAR,
                                               &level, &x, &y),
                "row pitch") == 0 &&
         level == 5);
   /* 偏移按相对第 0 级比：整体平移（多平面图像的后一平面）仍相同 */
   b = a;
   for (unsigned l = 0; l < 7; l++)
      b.slices[l].offset_B += 16384;
   CHECK(pan_wddm_shared_layout_compare(&b, &a, 7, DRM_FORMAT_MOD_LINEAR, NULL,
                                        NULL, NULL) == NULL);
   CHECK(pan_wddm_shared_layout_compare(NULL, &a, 7, DRM_FORMAT_MOD_LINEAR, NULL,
                                        NULL, NULL) != NULL);
}

int
main(void)
{
   test_linear_single_mip();
   test_linear_mips();
   test_afbc_051();
   test_u_interleaved_and_tiled_afbc();
   test_board_d3d11();
   test_bad_input();
   test_out_of_table_literals();
   test_wsi_row_pitch_afbc_formats();
   test_wsi_row_pitch_linear_u_tiled();
   test_wsi_row_pitch_board();
   test_wsi_row_pitch_rejects();
   test_depth_stencil_planes();
   test_check_board_descs();
   test_check_mips_layers();
   test_check_planes_and_video();
   test_check_head();
   test_compare();

   printf("pan_wddm_shared_layout_test: %s (%d checks failed)\n",
          g_failures ? "FAIL" : "PASS", g_failures);
   return g_failures ? 1 : 0;
}
