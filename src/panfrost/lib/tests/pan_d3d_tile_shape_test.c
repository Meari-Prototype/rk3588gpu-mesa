/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * pan_d3d_tile_shape_test.c --
 *    D3D 64 KiB 标准块形状表与首个打包 mip 判据（pan_d3d_tile_shape.h）的 PC 单测。
 *    d3d10umd 的 TileLayout.h 与 d3d12 的 d3d12_tile_rules.h 都是这一份的包装，两边
 *    各自的单测按自己的格式与拒绝文本核；这里直接核共用的两张表。
 *      1. 块形状：块字节数 {0,1,2,3,4,8,12,16,32} × 是否块压缩 × 采样数 {0,1,2,4,8}
 *         的每一格，期望值逐格写在 k_shape_rows 里（D3D11.3 功能规范 5.9.2.8.2 的表：
 *         8/16/32/64/128 bpp 是 256×256/256×128/128×128/128×64/64×64，BC1/4 是
 *         512×256，BC2/3/5/6/7 是 256×256，4 采样宽高各除以 2，128 bpp 与块压缩不支持
 *         4 采样）；失败时出参不写。
 *      2. 首个打包 mip：宽 × 高 × mips 1～16 × 表里的各档形状 × Tier 1/2，期望值由本文件
 *         独立写的参考循环算（逐级减半、最小 1，不调被测函数）；另手写 10 条典型值。
 *
 *    构建：lib/meson.build 的 pan_d3d_tile_shape；只 #include pan_d3d_tile_shape.h，
 *    不链别的库。
 * 文档：D11-OPT-TILE、D12-TILE-RSVD
 */

#include "pan_d3d_tile_shape.h"

#include <inttypes.h>
#include <stdio.h>

static int g_failures;
static unsigned g_checks;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      g_checks++;                                                              \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);                 \
         fprintf(stderr, __VA_ARGS__);                                         \
         fprintf(stderr, "\n");                                                \
         g_failures++;                                                         \
      }                                                                        \
   } while (0)

/* 一种块字节数与压缩与否：1 采样与 4 采样的期望。采样数 0、2、8 一律 BAD_SAMPLES。 */
struct shape_row {
   uint32_t bytes;
   bool compressed;
   enum pan_d3d_tile_shape_status st1;
   uint32_t w1, h1;
   enum pan_d3d_tile_shape_status st4;
   uint32_t w4, h4;
};

static const struct shape_row k_shape_rows[] = {
   /* 非压缩：每像素字节数 */
   {0, false, PAN_D3D_TILE_SHAPE_BAD_BLOCK, 0, 0, PAN_D3D_TILE_SHAPE_BAD_BLOCK, 0, 0},
   {1, false, PAN_D3D_TILE_SHAPE_OK, 256, 256, PAN_D3D_TILE_SHAPE_OK, 128, 128},
   {2, false, PAN_D3D_TILE_SHAPE_OK, 256, 128, PAN_D3D_TILE_SHAPE_OK, 128, 64},
   {3, false, PAN_D3D_TILE_SHAPE_BAD_BLOCK, 0, 0, PAN_D3D_TILE_SHAPE_BAD_BLOCK, 0, 0},
   {4, false, PAN_D3D_TILE_SHAPE_OK, 128, 128, PAN_D3D_TILE_SHAPE_OK, 64, 64},
   {8, false, PAN_D3D_TILE_SHAPE_OK, 128, 64, PAN_D3D_TILE_SHAPE_OK, 64, 32},
   /* 96 位格式（12 字节）不在表里 */
   {12, false, PAN_D3D_TILE_SHAPE_BAD_BLOCK, 0, 0, PAN_D3D_TILE_SHAPE_BAD_BLOCK, 0, 0},
   {16, false, PAN_D3D_TILE_SHAPE_OK, 64, 64, PAN_D3D_TILE_SHAPE_128BPP_MSAA, 0, 0},
   {32, false, PAN_D3D_TILE_SHAPE_BAD_BLOCK, 0, 0, PAN_D3D_TILE_SHAPE_BAD_BLOCK, 0, 0},
   /* 块压缩：一个 4×4 块的字节数；4 采样先于字节数判 */
   {0, true, PAN_D3D_TILE_SHAPE_BAD_BLOCK, 0, 0, PAN_D3D_TILE_SHAPE_BC_MSAA, 0, 0},
   {1, true, PAN_D3D_TILE_SHAPE_BAD_BLOCK, 0, 0, PAN_D3D_TILE_SHAPE_BC_MSAA, 0, 0},
   {2, true, PAN_D3D_TILE_SHAPE_BAD_BLOCK, 0, 0, PAN_D3D_TILE_SHAPE_BC_MSAA, 0, 0},
   {3, true, PAN_D3D_TILE_SHAPE_BAD_BLOCK, 0, 0, PAN_D3D_TILE_SHAPE_BC_MSAA, 0, 0},
   {4, true, PAN_D3D_TILE_SHAPE_BAD_BLOCK, 0, 0, PAN_D3D_TILE_SHAPE_BC_MSAA, 0, 0},
   {8, true, PAN_D3D_TILE_SHAPE_OK, 512, 256, PAN_D3D_TILE_SHAPE_BC_MSAA, 0, 0},
   {12, true, PAN_D3D_TILE_SHAPE_BAD_BLOCK, 0, 0, PAN_D3D_TILE_SHAPE_BC_MSAA, 0, 0},
   {16, true, PAN_D3D_TILE_SHAPE_OK, 256, 256, PAN_D3D_TILE_SHAPE_BC_MSAA, 0, 0},
   {32, true, PAN_D3D_TILE_SHAPE_BAD_BLOCK, 0, 0, PAN_D3D_TILE_SHAPE_BC_MSAA, 0, 0},
};

#define SENTINEL 0xA5A5A5A5u

static void
test_shape_table(void)
{
   static const uint32_t samples_list[] = {0, 1, 2, 4, 8};

   for (unsigned r = 0; r < sizeof(k_shape_rows) / sizeof(k_shape_rows[0]); r++) {
      const struct shape_row *row = &k_shape_rows[r];

      for (unsigned s = 0; s < sizeof(samples_list) / sizeof(samples_list[0]); s++) {
         const uint32_t samples = samples_list[s];
         enum pan_d3d_tile_shape_status want = PAN_D3D_TILE_SHAPE_BAD_SAMPLES;
         uint32_t want_w = SENTINEL, want_h = SENTINEL;

         if (samples == 1) {
            want = row->st1;
            if (want == PAN_D3D_TILE_SHAPE_OK) {
               want_w = row->w1;
               want_h = row->h1;
            }
         } else if (samples == 4) {
            want = row->st4;
            if (want == PAN_D3D_TILE_SHAPE_OK) {
               want_w = row->w4;
               want_h = row->h4;
            }
         }

         uint32_t w = SENTINEL, h = SENTINEL;
         const enum pan_d3d_tile_shape_status got =
            pan_d3d_tile_shape(row->bytes, row->compressed, samples, &w, &h);

         CHECK(got == want && w == want_w && h == want_h,
               "shape bytes %u compressed %d samples %u: status %d %ux%u, want "
               "status %d %ux%u",
               row->bytes, (int)row->compressed, samples, (int)got, w, h,
               (int)want, want_w, want_h);
      }
   }
}

/* 参考：逐级减半（最小 1）而不是移位，宽高为 0 按 1 算。 */
static uint64_t
ref_halve(uint64_t v, uint32_t level)
{
   if (v == 0)
      v = 1;
   for (uint32_t i = 0; i < level && v > 1; i++)
      v /= 2;
   return v;
}

static uint32_t
ref_first_packed(uint64_t width, uint32_t height, uint32_t mips, uint32_t sw,
                 uint32_t sh, bool tier2)
{
   for (uint32_t m = 0; m < mips; m++) {
      const uint64_t w = ref_halve(width, m);
      const uint64_t h = ref_halve(height, m);
      const bool standard =
         tier2 ? (w >= sw && h >= sh) : (w % sw == 0 && h % sh == 0);

      if (!standard)
         return m;
   }
   return mips;
}

static void
test_first_packed_matrix(void)
{
   static const uint64_t widths[] = {1,   63,   64,   128,  129,   300,
                                     512, 1000, 4096, 16384, 1ull << 33};
   /* 表里出现的全部形状（含 4 采样减半后的 64×32） */
   static const uint32_t shapes[][2] = {{256, 256}, {256, 128}, {128, 128},
                                        {128, 64},  {64, 64},   {64, 32},
                                        {512, 256}};
   unsigned n = 0;

   for (unsigned wi = 0; wi < sizeof(widths) / sizeof(widths[0]); wi++) {
      /* 高取同一组，不含 2^33 */
      for (unsigned hi = 0; hi + 1 < sizeof(widths) / sizeof(widths[0]); hi++) {
         const uint32_t height = (uint32_t)widths[hi];

         for (uint32_t mips = 1; mips <= 16; mips++) {
            for (unsigned si = 0; si < sizeof(shapes) / sizeof(shapes[0]); si++) {
               for (int tier2 = 0; tier2 <= 1; tier2++) {
                  const uint32_t want = ref_first_packed(
                     widths[wi], height, mips, shapes[si][0], shapes[si][1],
                     tier2 != 0);
                  const uint32_t got = pan_d3d_tile_first_packed(
                     widths[wi], height, mips, shapes[si][0], shapes[si][1],
                     tier2 != 0);

                  CHECK(got == want,
                        "first packed %" PRIu64 "x%u mips %u shape %ux%u tier%d: "
                        "got %u, want %u",
                        widths[wi], height, mips, shapes[si][0], shapes[si][1],
                        tier2 ? 2 : 1, got, want);
                  n++;
               }
            }
         }
      }
   }
   CHECK(n == 11u * 10u * 16u * 7u * 2u, "matrix size %u", n);
}

static void
test_first_packed_typical(void)
{
   /* 512×512 的 32 位链：512、256、128 是整数倍，64 起不是（同 TileLayout_test.cpp） */
   CHECK(pan_d3d_tile_first_packed(512, 512, 10, 128, 128, false) == 3, "512x512 bpp32");
   CHECK(pan_d3d_tile_first_packed(512, 512, 3, 128, 128, false) == 3, "512x512 bpp32 3 mips");
   CHECK(pan_d3d_tile_first_packed(128, 128, 1, 128, 128, false) == 1, "128x128 one mip");
   /* 512×256 的 8 位链：第二级 256×128 的 128 不是块高的整数倍 */
   CHECK(pan_d3d_tile_first_packed(512, 256, 10, 256, 256, false) == 1, "512x256 bpp8");
   /* 300 不是 128 的整数倍：Tier 1 从第 0 级起打包；Tier 2 第 1 级 150×100 的 100 小于块高 */
   CHECK(pan_d3d_tile_first_packed(300, 200, 9, 128, 128, false) == 0, "300x200 tier1");
   CHECK(pan_d3d_tile_first_packed(300, 200, 9, 128, 128, true) == 1, "300x200 tier2");
   /* 1024² 的 32 位链：第 4 级 64 两种判据都不满足 */
   CHECK(pan_d3d_tile_first_packed(1024, 1024, 11, 128, 128, false) == 4, "1024 tier1");
   CHECK(pan_d3d_tile_first_packed(1024, 1024, 11, 128, 128, true) == 4, "1024 tier2");
   /* d3d12 一侧宽高为 0 合法，逐级按 1 算 */
   CHECK(pan_d3d_tile_first_packed(0, 0, 5, 64, 64, true) == 0, "0x0 tier2");
   /* 64 位宽：第 0 级 2^33×64 满足，第 1 级高 32 不是 64 的整数倍 */
   CHECK(pan_d3d_tile_first_packed(1ull << 33, 64, 3, 64, 64, false) == 1, "2^33 wide");
   /* mips 大于 32：高度的移位有闸，不是未定义行为（最小 1，Tier 1 下 1 % 1 == 0） */
   CHECK(pan_d3d_tile_first_packed(1, 1, 40, 1, 1, false) == 40, "40 mips of 1x1");
}

int
main(void)
{
   test_shape_table();
   test_first_packed_matrix();
   test_first_packed_typical();

   if (g_failures) {
      fprintf(stderr, "pan_d3d_tile_shape: %d of %u checks FAILED\n", g_failures,
              g_checks);
      return 1;
   }
   printf("pan_d3d_tile_shape: %u checks passed\n", g_checks);
   return 0;
}
