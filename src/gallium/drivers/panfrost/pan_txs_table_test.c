/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 采样视图的尺寸格、采样数格与相对下标查询表的填法（pan_txs_table.h），主机单测。
 *
 * 主机上建不了 panfrost 屏，这里只调纯函数；驱动的 panfrost_upload_txs_sysval
 * 与 panfrost_upload_texture_table_sysval 调的是同一组函数。
 *
 * 输入：
 *   - 逐类视图核值：一维、二维、三维、立方体与各自的数组视图，非 0 起始级与层
 *     范围，立方体数组按 6 面换算，立方体资源上的二维数组视图按面数报，一维纹素
 *     缓冲（含夹到硬件上限）与缓冲上的二维图像，多重采样视图的采样数。
 *   - 没有绑定：视图为 NULL、视图没有资源、槽号不小于视图槽数。
 *   - pipe_texture_target 的每个取值各输入一遍（尚无开发板上的视图参数读数）。
 *   - 分配不到表时交给着色器的地址与条数。
 * 文档：D11-SM5-T2N
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "util/macros.h"

#include "pan_txs_table.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* v10 的纹素缓冲元素上限按 pan_get_max_texel_buffer_elements 的量级取一个值，
 * 单测只核"夹到调用方给的上限"这一条。 */
#define TEST_MAX_TEXEL_BUFFER_ELEMENTS 65536u

static struct pipe_resource
make_resource(enum pipe_texture_target target, enum pipe_format format,
              unsigned w, unsigned h, unsigned d, unsigned layers,
              unsigned levels, unsigned samples)
{
   struct pipe_resource res;

   memset(&res, 0, sizeof(res));
   res.target = target;
   res.format = format;
   res.width0 = w;
   res.height0 = h;
   res.depth0 = d;
   res.array_size = layers;
   res.last_level = levels - 1;
   res.nr_samples = samples;
   return res;
}

static struct pipe_sampler_view
make_view(struct pipe_resource *res, enum pipe_texture_target target,
          unsigned first_level, unsigned last_level, unsigned first_layer,
          unsigned last_layer)
{
   struct pipe_sampler_view view;

   memset(&view, 0, sizeof(view));
   view.texture = res;
   view.format = res ? res->format : PIPE_FORMAT_NONE;
   view.target = target;
   view.u.tex.first_level = first_level;
   view.u.tex.last_level = last_level;
   view.u.tex.first_layer = first_layer;
   view.u.tex.last_layer = last_layer;
   return view;
}

static void
check_entry(const char *name, const struct pipe_sampler_view *view,
            unsigned dim, bool is_array, uint32_t x, uint32_t y, uint32_t z,
            uint32_t w)
{
   uint32_t got[4];

   memset(got, 0xab, sizeof(got));
   pan_txs_entry(view, dim, is_array, TEST_MAX_TEXEL_BUFFER_ELEMENTS, got);
   CHECK(got[0] == x && got[1] == y && got[2] == z && got[3] == w,
         "%s: got (%u, %u, %u, %u), want (%u, %u, %u, %u)", name, got[0],
         got[1], got[2], got[3], x, y, z, w);
}

static void
test_unbound(void)
{
   struct pipe_sampler_view no_res = make_view(NULL, PIPE_TEXTURE_2D, 0, 0, 0, 0);

   check_entry("NULL view", NULL, 2, false, 0, 0, 0, 0);
   check_entry("NULL view, array", NULL, 2, true, 0, 0, 0, 0);
   check_entry("view without a resource", &no_res, 2, false, 0, 0, 0, 0);
   CHECK(pan_view_samples_entry(NULL) == 0, "NULL view must report 0 samples");
   CHECK(pan_view_samples_entry(&no_res) == 0,
         "a view without a resource must report 0 samples");
}

static void
test_texture_kinds(void)
{
   struct pipe_resource tex1d =
      make_resource(PIPE_TEXTURE_1D_ARRAY, PIPE_FORMAT_R8G8B8A8_UNORM, 300, 1,
                    1, 8, 9, 0);
   struct pipe_resource tex2d =
      make_resource(PIPE_TEXTURE_2D_ARRAY, PIPE_FORMAT_R8G8B8A8_UNORM, 256,
                    128, 1, 10, 9, 0);
   struct pipe_resource tex3d =
      make_resource(PIPE_TEXTURE_3D, PIPE_FORMAT_R16G16B16A16_FLOAT, 64, 32,
                    16, 1, 7, 0);
   struct pipe_resource cube =
      make_resource(PIPE_TEXTURE_CUBE_ARRAY, PIPE_FORMAT_R8G8B8A8_UNORM, 32,
                    32, 1, 18, 6, 0);
   struct pipe_resource ms =
      make_resource(PIPE_TEXTURE_2D, PIPE_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 1,
                    1, 4);

   /* 一维：宽按起始级缩小，数组层数在第 1 个分量 */
   struct pipe_sampler_view v1 = make_view(&tex1d, PIPE_TEXTURE_1D, 1, 8, 0, 0);
   check_entry("1D level 1", &v1, 1, false, 150, 0, 0, 8);
   struct pipe_sampler_view v1a =
      make_view(&tex1d, PIPE_TEXTURE_1D_ARRAY, 0, 8, 2, 6);
   check_entry("1D array layers 2..6", &v1a, 1, true, 300, 5, 0, 9);

   /* 二维：非 0 起始级，层数取视图的层范围，不取资源的 array_size */
   struct pipe_sampler_view v2 = make_view(&tex2d, PIPE_TEXTURE_2D, 2, 8, 0, 0);
   check_entry("2D levels 2..8", &v2, 2, false, 64, 32, 0, 7);
   struct pipe_sampler_view v2a =
      make_view(&tex2d, PIPE_TEXTURE_2D_ARRAY, 3, 3, 3, 7);
   check_entry("2D array levels 3..3 layers 3..7", &v2a, 2, true, 32, 16, 5, 1);
   /* 缩到 1 以下按 1 */
   struct pipe_sampler_view v2s = make_view(&tex2d, PIPE_TEXTURE_2D, 8, 8, 0, 0);
   check_entry("2D level 8", &v2s, 2, false, 1, 1, 0, 1);

   /* 三维：深度也按起始级缩小，没有数组分量 */
   struct pipe_sampler_view v3 = make_view(&tex3d, PIPE_TEXTURE_3D, 1, 6, 0, 0);
   check_entry("3D level 1", &v3, 3, false, 32, 16, 8, 6);

   /* 立方体数组：层范围按面计，按 6 面换算成立方体数 */
   struct pipe_sampler_view vca =
      make_view(&cube, PIPE_TEXTURE_CUBE_ARRAY, 0, 5, 6, 17);
   check_entry("cube array faces 6..17", &vca, 2, true, 32, 32, 2, 6);
   /* 立方体资源上的二维数组视图按面数报 */
   struct pipe_sampler_view vc2 =
      make_view(&cube, PIPE_TEXTURE_2D_ARRAY, 1, 5, 0, 5);
   check_entry("2D array view of a cube", &vc2, 2, true, 16, 16, 6, 5);
   /* 单个立方体：不是数组，只有宽高 */
   struct pipe_sampler_view vc = make_view(&cube, PIPE_TEXTURE_CUBE, 0, 5, 0, 5);
   check_entry("cube", &vc, 2, false, 32, 32, 0, 6);

   /* 采样数：多重采样以外的视图是 1（nr_samples 为 0 也按 1） */
   CHECK(pan_view_samples_entry(&v2) == 1, "single-sample view must report 1");
   struct pipe_sampler_view vms = make_view(&ms, PIPE_TEXTURE_2D, 0, 0, 0, 0);
   CHECK(pan_view_samples_entry(&vms) == 4, "4x view must report 4");
}

static void
test_buffer_kinds(void)
{
   struct pipe_resource buf = make_resource(
      PIPE_BUFFER, PIPE_FORMAT_R32G32B32A32_FLOAT, 1u << 24, 1, 1, 1, 1, 0);
   struct pipe_sampler_view vb;

   memset(&vb, 0, sizeof(vb));
   vb.texture = &buf;
   vb.target = PIPE_BUFFER;
   vb.format = PIPE_FORMAT_R32G32B32A32_FLOAT;
   vb.u.buf.offset = 256;
   vb.u.buf.size = 4096;
   check_entry("texel buffer 4096 B of 16 B", &vb, 1, false, 256, 0, 0, 0);

   vb.format = PIPE_FORMAT_R8_UINT;
   vb.u.buf.size = 1u << 20;
   check_entry("texel buffer clamped to the limit", &vb, 1, false,
               TEST_MAX_TEXEL_BUFFER_ELEMENTS, 0, 0, 0);

   struct pipe_sampler_view vi;

   memset(&vi, 0, sizeof(vi));
   vi.texture = &buf;
   vi.target = PIPE_BUFFER;
   vi.is_tex2d_from_buf = true;
   vi.format = PIPE_FORMAT_R32_SINT;
   vi.u.tex2d_from_buf.row_stride = 128;
   vi.u.tex2d_from_buf.width = 100;
   vi.u.tex2d_from_buf.height = 37;
   check_entry("2D image on a buffer", &vi, 2, false, 100, 37, 0, 1);
}

/* 每个资源目标各一遍：数组位按目标取，层范围 0..5，一级 mip。只核不越过 4 个
 * 分量、未声明的分量为 0 与 w 的级数；缓冲目标的取值由上一组核。 */
static void
test_every_target(void)
{
   for (unsigned t = 0; t < PIPE_MAX_TEXTURE_TYPES; t++) {
      if (t == PIPE_BUFFER)
         continue;

      struct pipe_resource res = make_resource(
         (enum pipe_texture_target)t, PIPE_FORMAT_R8G8B8A8_UNORM, 8, 8, 8, 6,
         1, 0);
      struct pipe_sampler_view v =
         make_view(&res, (enum pipe_texture_target)t, 0, 0, 0, 5);

      for (unsigned dim = 1; dim <= 3; dim++) {
         for (unsigned arr = 0; arr < 2; arr++) {
            uint32_t got[4];

            pan_txs_entry(&v, dim, arr, TEST_MAX_TEXEL_BUFFER_ELEMENTS, got);
            CHECK(got[0] == 8 && got[3] == 1,
                  "target %u dim %u array %u: got x %u w %u, want 8 and 1", t,
                  dim, arr, got[0], got[3]);
            for (unsigned c = dim; c < 3; c++) {
               uint32_t want = 0;

               if (arr && c == dim)
                  want = t == PIPE_TEXTURE_CUBE_ARRAY ? 1 : 6;
               CHECK(got[c] == want,
                     "target %u dim %u array %u: component %u is %u, want %u",
                     t, dim, arr, c, got[c], want);
            }
         }
      }
   }
}

static void
test_table(void)
{
   struct pipe_resource tex2d =
      make_resource(PIPE_TEXTURE_2D_ARRAY, PIPE_FORMAT_R8G8B8A8_UNORM, 256,
                    128, 1, 10, 9, 0);
   struct pipe_resource ms =
      make_resource(PIPE_TEXTURE_2D, PIPE_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 1,
                    1, 8);
   struct pipe_sampler_view a = make_view(&tex2d, PIPE_TEXTURE_2D_ARRAY, 1, 8, 2, 4);
   struct pipe_sampler_view b = make_view(&ms, PIPE_TEXTURE_2D, 0, 0, 0, 0);
   const struct pipe_sampler_view *views[3] = {&a, NULL, &b};
   uint32_t table[4 * 4];

   /* 三个槽、中间一个没有绑定：条数 3，空槽全 0，表之后不写 */
   CHECK(pan_texture_table_entries(3) == 3, "3 views must give 3 entries");
   memset(table, 0xab, sizeof(table));
   pan_texture_table_fill(table, true, views, 3, 2, true,
                          TEST_MAX_TEXEL_BUFFER_ELEMENTS);
   CHECK(table[0] == 128 && table[1] == 64 && table[2] == 3 && table[3] == 8,
         "size table entry 0: got (%u, %u, %u, %u)", table[0], table[1],
         table[2], table[3]);
   CHECK(table[4] == 0 && table[5] == 0 && table[6] == 0 && table[7] == 0,
         "size table entry 1 (unbound) must be 0");
   CHECK(table[8] == 64 && table[9] == 64 && table[10] == 1 && table[11] == 1,
         "size table entry 2: got (%u, %u, %u, %u)", table[8], table[9],
         table[10], table[11]);
   CHECK(table[12] == 0xabababab, "the size table must not write past 3 entries");

   memset(table, 0xab, sizeof(table));
   pan_texture_table_fill(table, false, views, 3, 0, false,
                          TEST_MAX_TEXEL_BUFFER_ELEMENTS);
   CHECK(table[0] == 1 && table[1] == 0 && table[2] == 8,
         "sample count table: got (%u, %u, %u), want (1, 0, 8)", table[0],
         table[1], table[2]);
   CHECK(table[3] == 0xabababab,
         "the sample count table must not write past 3 entries");

   /* 没有绑定视图：一条全 0 */
   CHECK(pan_texture_table_entries(0) == 1, "0 views must give 1 entry");
   memset(table, 0xab, sizeof(table));
   pan_texture_table_fill(table, true, NULL, 0, 2, false,
                          TEST_MAX_TEXEL_BUFFER_ELEMENTS);
   CHECK(table[0] == 0 && table[1] == 0 && table[2] == 0 && table[3] == 0,
         "the only entry of an empty size table must be 0");
   CHECK(table[4] == 0xabababab, "an empty size table has exactly 1 entry");

   /* 分配到时交表的地址与条数；分配不到时地址越界、条数 0，查询读 0 */
   struct pan_texture_table_ref ok =
      pan_texture_table_ref_for(true, 0x1000040ull, 3);
   CHECK(ok.address == 0x1000040ull && ok.entries == 3,
         "allocated table: got 0x%" PRIx64 "/%u", ok.address, ok.entries);
   ok = pan_texture_table_ref_for(true, 0x2000000ull, 0);
   CHECK(ok.entries == 1, "allocated table for 0 views must have 1 entry");
   struct pan_texture_table_ref oom =
      pan_texture_table_ref_for(false, 0, 3);
   CHECK(oom.address == PAN_SHADER_OOB_ADDRESS && oom.entries == 0,
         "unallocated table: got 0x%" PRIx64 "/%u, want the OOB address and 0",
         oom.address, oom.entries);
}

int
main(void)
{
   test_unbound();
   test_texture_kinds();
   test_buffer_kinds();
   test_every_target();
   test_table();

   if (failures) {
      printf("pan_txs_table: %d failure(s)\n", failures);
      return 1;
   }
   printf("pan_txs_table: all passed\n");
   return 0;
}
