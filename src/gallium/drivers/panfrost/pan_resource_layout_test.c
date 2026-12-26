/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 资源布局对外给出的层距、偏移与平铺资源布局核对（pan_resource_layout.h）的主机
 * 单测（meson test，仅 x64 host）。
 *
 * 判定与驱动共用一份：pan_resource.c 的 panfrost_resource_get_param 与
 * pan_resource_wddm.c 的 panfrost_resource_create_gpu_va 调用它们。主机上建不了 panfrost
 * 屏幕，这里的布局量按 panfrost 的 16x16 交错布局规则逐级算出（pan_mod.c 的
 * pan_mod_u_tiled_init_slice_layout：行距 = 微块字节数 × 一行微块数，向上取整到
 * row_align_B；切片 = 行距 × 微块行数，向上取整到 64；各级逐级相接；层距按
 * array_align_B 取整）：
 *   - 128x128 R8G8B8A8 共 8 级：D3D 标准块形状，第 0 级正好一块 64 KiB；
 *   - 128x128 R8 4 个采样：唯一一种一级占两块的组合（行距取整到 4096 后翻倍）；
 *   - 256x256 BC1：块压缩，微块是 4x4 个块。
 * 这几种组合还没有在开发板上建过平铺资源，取值为按规则算出的值。另输入几组
 * 各违反一条前提的布局，核对报出的原因与级号。
 *
 * 块拷贝的按块寻址（pan_block_offset）与 pan_tiling.c 的软件平铺
 * （pan_store_tiled_image）逐块核对：非压缩的 1、4、12、16 字节格式，宽高是与
 * 不是 16 的倍数；块压缩的 BC1、BC3，块数不是 4 的倍数与只有一个块的末级。
 * 文档：D3D-GAL-PANF
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/format/u_format.h"
#include "util/macros.h"

#include "pan_resource_layout.h"
#include "pan_tiling.h"

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

#define ALIGN_UP(v, a) ((((v) + (a) - 1) / (a)) * (a))
#define TILE_ROW_ALIGN 4096u
#define TILE_ARRAY_ALIGN 65536u

/* 按交错布局规则排一个 2D 纹理的各级。el_w、el_h 是第 0 级的寻址单位数（像素或
 * 块），tile_el 是微块边长（非压缩 16，块压缩 4），unit_B 是一个单位的字节数。 */
static unsigned
build_u_tiled(struct pan_resource_level_layout *levels, uint32_t *tile_rows,
              unsigned nr_levels, unsigned px_w, unsigned px_h, unsigned blk,
              unsigned unit_B, unsigned samples, uint64_t *chain_end)
{
   const unsigned tile_el = blk == 1 ? 16 : 4;
   uint64_t offset = 0;

   for (unsigned l = 0; l < nr_levels; l++) {
      const unsigned w = (px_w >> l) ? (px_w >> l) : 1;
      const unsigned h = (px_h >> l) ? (px_h >> l) : 1;
      const unsigned el_w = (w + blk - 1) / blk;
      const unsigned el_h = (h + blk - 1) / blk;
      const uint32_t tile_B = tile_el * tile_el * unit_B;
      const uint32_t row =
         ALIGN_UP(tile_B * ((el_w + tile_el - 1) / tile_el), TILE_ROW_ALIGN);

      tile_rows[l] = (el_h + tile_el - 1) / tile_el;
      levels[l].offset_B = offset;
      levels[l].row_stride_B = row;
      levels[l].surface_stride_B = ALIGN_UP((uint64_t)row * tile_rows[l], 64);
      levels[l].size_B = levels[l].surface_stride_B * samples;
      offset += levels[l].size_B;
   }

   *chain_end = offset;
   return nr_levels;
}

static void
test_standard_tile_shape(void)
{
   struct pan_resource_level_layout levels[8];
   uint32_t rows[8];
   uint64_t end;
   unsigned bad;

   build_u_tiled(levels, rows, 8, 128, 128, 1, 4, 1, &end);

   /* 第 0 级正好一块 64 KiB，第 1 级起点在 64 KiB */
   CHECK(levels[0].size_B == 65536);
   CHECK(levels[0].row_stride_B == 8192);
   CHECK(levels[1].offset_B == 65536);

   const uint64_t array_stride = ALIGN_UP(end, TILE_ARRAY_ALIGN);

   /* 6 层（立方）全部落在预留段里 */
   CHECK(pan_gpu_va_layout_check(levels, rows, 8, 1, array_stride, 6,
                                 TILE_ROW_ALIGN, TILE_ARRAY_ALIGN,
                                 array_stride * 6, &bad) ==
         PAN_GPU_VA_LAYOUT_OK);

   /* 预留段少 64 KiB：最后一层超出 */
   CHECK(pan_gpu_va_layout_check(levels, rows, 8, 1, array_stride, 6,
                                 TILE_ROW_ALIGN, TILE_ARRAY_ALIGN,
                                 array_stride * 6 - 65536, &bad) ==
         PAN_GPU_VA_LAYOUT_RESERVATION);
   CHECK(bad == 8);

   /* 层距不按 64 KiB 对齐（一条 mip 链 110592 字节，没取整） */
   CHECK(end == 110592);
   CHECK(pan_gpu_va_layout_check(levels, rows, 8, 1, end, 6, TILE_ROW_ALIGN,
                                 TILE_ARRAY_ALIGN, array_stride * 6, &bad) ==
         PAN_GPU_VA_LAYOUT_ARRAY_STRIDE);
}

static void
test_msaa_r8(void)
{
   struct pan_resource_level_layout levels[1];
   uint32_t rows[1];
   uint64_t end;
   unsigned bad;

   build_u_tiled(levels, rows, 1, 128, 128, 1, 1, 4, &end);

   /* 行距 8 个微块 x 256 字节 = 2048，取整到 4096；8 行微块一个采样 32 KiB，
    * 4 个采样 128 KiB = 两块 */
   CHECK(levels[0].row_stride_B == 4096);
   CHECK(levels[0].surface_stride_B == 32768);
   CHECK(levels[0].size_B == 131072);
   CHECK(pan_gpu_va_layout_check(levels, rows, 1, 4, 131072, 1, TILE_ROW_ALIGN,
                                 TILE_ARRAY_ALIGN, 131072, &bad) ==
         PAN_GPU_VA_LAYOUT_OK);

   /* 采样数给错：字节数不等于切片 x 采样数 */
   CHECK(pan_gpu_va_layout_check(levels, rows, 1, 1, 131072, 1, TILE_ROW_ALIGN,
                                 TILE_ARRAY_ALIGN, 131072, &bad) ==
         PAN_GPU_VA_LAYOUT_LEVEL_SIZE);
   CHECK(bad == 0);
}

static void
test_bc1(void)
{
   struct pan_resource_level_layout levels[9];
   uint32_t rows[9];
   uint64_t end;
   unsigned bad;

   /* BC1：4x4 像素一个块 8 字节，微块 4x4 个块 */
   build_u_tiled(levels, rows, 9, 256, 256, 4, 8, 1, &end);
   CHECK(levels[0].row_stride_B == 4096); /* 16 个微块 x 128 = 2048 → 4096 */
   CHECK(rows[0] == 16);

   const uint64_t array_stride = ALIGN_UP(end, TILE_ARRAY_ALIGN);

   CHECK(pan_gpu_va_layout_check(levels, rows, 9, 1, array_stride, 1,
                                 TILE_ROW_ALIGN, TILE_ARRAY_ALIGN, array_stride,
                                 &bad) == PAN_GPU_VA_LAYOUT_OK);
}

/* 各违反一条前提的布局 */
static void
test_violations(void)
{
   struct pan_resource_level_layout levels[8];
   uint32_t rows[8];
   uint64_t end;
   unsigned bad;

   build_u_tiled(levels, rows, 8, 128, 128, 1, 4, 1, &end);
   const uint64_t stride = ALIGN_UP(end, TILE_ARRAY_ALIGN);

   struct pan_resource_level_layout v[8];

   for (unsigned i = 0; i < 8; i++)
      v[i] = levels[i];
   v[0].offset_B = 64;
   CHECK(pan_gpu_va_layout_check(v, rows, 8, 1, stride, 1, TILE_ROW_ALIGN,
                                 TILE_ARRAY_ALIGN, stride, &bad) ==
         PAN_GPU_VA_LAYOUT_FIRST_OFFSET);
   CHECK(bad == 0);

   for (unsigned i = 0; i < 8; i++)
      v[i] = levels[i];
   v[3].offset_B += 4096;
   CHECK(pan_gpu_va_layout_check(v, rows, 8, 1, stride, 1, TILE_ROW_ALIGN,
                                 TILE_ARRAY_ALIGN, stride, &bad) ==
         PAN_GPU_VA_LAYOUT_OFFSET_CHAIN);
   CHECK(bad == 3);

   for (unsigned i = 0; i < 8; i++)
      v[i] = levels[i];
   v[2].row_stride_B = 2048; /* 没有取整到 4096 */
   CHECK(pan_gpu_va_layout_check(v, rows, 8, 1, stride, 1, TILE_ROW_ALIGN,
                                 TILE_ARRAY_ALIGN, stride, &bad) ==
         PAN_GPU_VA_LAYOUT_ROW_ALIGN);
   CHECK(bad == 2);

   for (unsigned i = 0; i < 8; i++)
      v[i] = levels[i];
   v[1].surface_stride_B += 64;
   CHECK(pan_gpu_va_layout_check(v, rows, 8, 1, stride, 1, TILE_ROW_ALIGN,
                                 TILE_ARRAY_ALIGN, stride, &bad) ==
         PAN_GPU_VA_LAYOUT_SURFACE_STRIDE);
   CHECK(bad == 1);

   for (unsigned i = 0; i < 8; i++)
      v[i] = levels[i];
   v[4].size_B += 64; /* 字节数不等于切片距离 × 采样数 */
   CHECK(pan_gpu_va_layout_check(v, rows, 8, 1, stride, 1, TILE_ROW_ALIGN,
                                 TILE_ARRAY_ALIGN, stride, &bad) ==
         PAN_GPU_VA_LAYOUT_LEVEL_SIZE);
   CHECK(bad == 4);

   /* 层距不是 64 KiB 的倍数 */
   CHECK(pan_gpu_va_layout_check(levels, rows, 8, 1, stride + 4096, 2,
                                 TILE_ROW_ALIGN, TILE_ARRAY_ALIGN,
                                 (stride + 4096) * 2, &bad) ==
         PAN_GPU_VA_LAYOUT_ARRAY_STRIDE);

   /* 最后一层超出预留段 1 个 64 KiB */
   CHECK(pan_gpu_va_layout_check(levels, rows, 8, 1, stride, 2, TILE_ROW_ALIGN,
                                 TILE_ARRAY_ALIGN, stride + end - 65536,
                                 &bad) == PAN_GPU_VA_LAYOUT_RESERVATION);

   /* 层距短于一条 mip 链 */
   CHECK(pan_gpu_va_layout_check(levels, rows, 8, 1, 65536, 2, TILE_ROW_ALIGN,
                                 TILE_ARRAY_ALIGN, stride * 2, &bad) ==
         PAN_GPU_VA_LAYOUT_ARRAY_STRIDE);
   CHECK(bad == 8);

   /* 0 层 */
   CHECK(pan_gpu_va_layout_check(levels, rows, 8, 1, stride, 0, TILE_ROW_ALIGN,
                                 TILE_ARRAY_ALIGN, stride, &bad) ==
         PAN_GPU_VA_LAYOUT_RESERVATION);

   /* 每个取值都有自己的原因串（日志直接引用），越界的取值回 "unknown" */
   for (unsigned s = PAN_GPU_VA_LAYOUT_OK; s <= PAN_GPU_VA_LAYOUT_RESERVATION;
        s++) {
      const char *name =
         pan_gpu_va_layout_status_name((enum pan_gpu_va_layout_status)s);

      CHECK(name[0] != '\0' && name[0] != 'u');
      for (unsigned t = PAN_GPU_VA_LAYOUT_OK; t < s; t++)
         CHECK(name != pan_gpu_va_layout_status_name(
                          (enum pan_gpu_va_layout_status)t));
   }
   CHECK(pan_gpu_va_layout_status_name((enum pan_gpu_va_layout_status)99)[0] ==
         'u');
}

/* 层距与 (level, layer) 的起点 */
static void
test_layer_params(void)
{
   /* 256x256x6 的 R8G8B8A8 线性二维数组：一层 256 x 4 x 256 = 262144 字节 */
   const struct pan_resource_level_layout lin0 = {
      .offset_B = 0, .size_B = 262144, .row_stride_B = 1024,
      .surface_stride_B = 262144,
   };
   const struct pan_resource_level_layout lin1 = {
      .offset_B = 262144, .size_B = 65536, .row_stride_B = 512,
      .surface_stride_B = 65536,
   };
   const uint64_t array_stride = 262144 + 65536;

   CHECK(pan_resource_layer_stride(false, array_stride, &lin0) == array_stride);
   CHECK(pan_resource_layer_offset(false, array_stride, &lin0, 0) == 0);
   CHECK(pan_resource_layer_offset(false, array_stride, &lin1, 5) ==
         262144 + 5 * array_stride);

   /* 3D：层是深度切片，取该级的切片距离 */
   const struct pan_resource_level_layout vol = {
      .offset_B = 4096, .size_B = 64 * 16384, .row_stride_B = 256,
      .surface_stride_B = 16384,
   };

   CHECK(pan_resource_layer_stride(true, 1u << 30, &vol) == 16384);
   CHECK(pan_resource_layer_offset(true, 1u << 30, &vol, 3) ==
         4096 + 3 * 16384);
}

/* 按块寻址（pan_block_offset）与 pan_tiling.c 的软件平铺逐块核对：线性源图里每个
 * 块填自己独有的字节，pan_store_tiled_image 平铺之后，按 pan_block_offset 取出的
 * 每一块都要与源图里的同一块逐字节相同。 */
static void
check_block_offsets(enum pipe_format format, unsigned width_px,
                    unsigned height_px)
{
   const unsigned bw = util_format_get_blockwidth(format);
   const unsigned bh = util_format_get_blockheight(format);
   const unsigned block_B = util_format_get_blocksize(format);
   const unsigned shift = util_format_is_compressed(format) ? 2 : 4;
   const unsigned tile = 1u << shift;
   const unsigned wb = DIV_ROUND_UP(width_px, bw);
   const unsigned hb = DIV_ROUND_UP(height_px, bh);
   const unsigned tiles_x = DIV_ROUND_UP(wb, tile);
   const unsigned tiles_y = DIV_ROUND_UP(hb, tile);
   const uint32_t tiled_row_B = tiles_x * tile * tile * block_B;
   const uint32_t linear_row_B = wb * block_B;
   uint8_t *linear = calloc(hb, linear_row_B);
   uint8_t *tiled = calloc(tiles_y, tiled_row_B);
   unsigned bad = 0;

   CHECK(linear && tiled);
   if (!linear || !tiled) {
      free(linear);
      free(tiled);
      return;
   }

   for (unsigned i = 0; i < hb * linear_row_B; i++)
      linear[i] = (uint8_t)(i * 7 + i / 251 + 1);

   pan_store_tiled_image(tiled, linear, 0, 0, width_px, height_px, tiled_row_B,
                         linear_row_B, format, PAN_INTERLEAVE_NONE);

   for (unsigned by = 0; by < hb; by++) {
      for (unsigned bx = 0; bx < wb; bx++) {
         const uint64_t t = pan_block_offset(shift, tiled_row_B, block_B, bx, by);
         const uint64_t l = pan_block_offset(0, linear_row_B, block_B, bx, by);

         if (l != (uint64_t)by * linear_row_B + (uint64_t)bx * block_B ||
             t + block_B > (uint64_t)tiles_y * tiled_row_B ||
             memcmp(tiled + t, linear + l, block_B) != 0)
            bad++;
      }
   }
   if (bad) {
      fprintf(stderr, "FAIL block offsets: %s %ux%u, %u of %u blocks differ\n",
              util_format_name(format), width_px, height_px, bad, wb * hb);
      ++g_failures;
   }

   free(linear);
   free(tiled);
}

static void
test_block_offsets(void)
{
   /* 交错位：x 每一位间隔展开，y 每一位复制成两位，两者异或 */
   CHECK(pan_block_space4(0) == 0 && pan_block_space4(1) == 1 &&
         pan_block_space4(2) == 4 && pan_block_space4(0xf) == 0x55);

   /* 非压缩：宽高不是 16 的倍数（走 pan_tiling.c 的不对齐路径）与 16 的倍数
    * （对齐路径）；块字节数 1、4、12（96 位）、16 */
   check_block_offsets(PIPE_FORMAT_R8G8B8A8_UNORM, 37, 21);
   check_block_offsets(PIPE_FORMAT_R8G8B8A8_UNORM, 64, 32);
   check_block_offsets(PIPE_FORMAT_R8_UNORM, 33, 17);
   check_block_offsets(PIPE_FORMAT_R32G32B32_FLOAT, 19, 35);
   check_block_offsets(PIPE_FORMAT_R32G32B32A32_FLOAT, 16, 48);
   /* 块压缩（微块 4x4 个块）：BC1 8 字节、BC3 16 字节，块数不是 4 的倍数，
    * 以及只有一个块的末级 */
   check_block_offsets(PIPE_FORMAT_DXT1_RGBA, 72, 40);
   check_block_offsets(PIPE_FORMAT_DXT5_RGBA, 72, 40);
   check_block_offsets(PIPE_FORMAT_DXT1_RGBA, 4, 4);
   check_block_offsets(PIPE_FORMAT_DXT5_RGBA, 256, 256);
}

/* WDDM 共享的单级线性表面：行距 = 一行块的字节数按对齐值向上取整，行数是块行数
 * （pan_wddm_shared_linear_pitch，pan_resource_wddm.c 的 panfrost_wddm_shared_linear_layout
 * 用它）。输入：开发板实测的可显示缓冲 1920×1080 与 1366×768 B8G8R8A8_UNORM（线性
 * 行距 7680 与 5632，内核的主表面行距同值）、R16G16B16A16_FLOAT 1920×1080（行距
 * 15360）、块压缩 BC1 与 BC3 的 256×256（改前按像素宽乘块字节、乘像素高，行距与行数
 * 各多 4 倍）、宽高不是 4 的倍数的 BC1、R8 的 1 像素宽。对齐值取内核显示路径的
 * 256，另核对齐值 0、1 与超出 32 位行距的拒绝。 */
static void
check_shared_linear(enum pipe_format format, unsigned width, unsigned height,
                    uint32_t want_pitch, uint64_t want_size)
{
   uint32_t pitch = 0;
   uint64_t size = 0;

   CHECK(pan_wddm_shared_linear_pitch(util_format_get_stride(format, width),
                                      util_format_get_nblocksy(format, height),
                                      256, &pitch, &size));
   CHECK(pitch == want_pitch);
   CHECK(size == want_size);
}

static void
test_shared_linear_pitch(void)
{
   uint32_t pitch = 0;
   uint64_t size = 0;

   check_shared_linear(PIPE_FORMAT_B8G8R8A8_UNORM, 1920, 1080, 7680,
                       7680ull * 1080);
   check_shared_linear(PIPE_FORMAT_B8G8R8A8_UNORM, 1366, 768, 5632,
                       5632ull * 768);
   check_shared_linear(PIPE_FORMAT_R16G16B16A16_FLOAT, 1920, 1080, 15360,
                       15360ull * 1080);
   /* BC1：256 宽是 64 个块 × 8 字节 = 512，64 个块行；改前是 256 × 8 = 2048、256 行 */
   check_shared_linear(PIPE_FORMAT_DXT1_RGBA, 256, 256, 512, 512ull * 64);
   /* BC3：64 个块 × 16 字节 = 1024，64 个块行 */
   check_shared_linear(PIPE_FORMAT_DXT5_RGBA, 256, 256, 1024, 1024ull * 64);
   /* BC1 的 70×30：18 个块 × 8 = 144 → 256，8 个块行 */
   check_shared_linear(PIPE_FORMAT_DXT1_RGBA, 70, 30, 256, 256ull * 8);
   /* R8 的 1×1：一行 1 字节 → 256 */
   check_shared_linear(PIPE_FORMAT_R8_UNORM, 1, 1, 256, 256);

   /* 对齐值 1：行距就是一行块的字节数 */
   CHECK(pan_wddm_shared_linear_pitch(5464, 768, 1, &pitch, &size));
   CHECK(pitch == 5464 && size == 5464ull * 768);
   /* 对齐值 0 与超出 32 位的行距拒绝，出参不写 */
   pitch = 7;
   size = 7;
   CHECK(!pan_wddm_shared_linear_pitch(7680, 1080, 0, &pitch, &size));
   CHECK(!pan_wddm_shared_linear_pitch(0x100000000ull, 1, 256, &pitch, &size));
   CHECK(pitch == 7 && size == 7);
}

int
main(void)
{
   test_shared_linear_pitch();
   test_standard_tile_shape();
   test_msaa_r8();
   test_bc1();
   test_violations();
   test_layer_params();
   test_block_offsets();

   printf("pan_resource_layout_test: %s (%d checks failed)\n",
          g_failures ? "FAIL" : "PASS", g_failures);
   return g_failures ? 1 : 0;
}
