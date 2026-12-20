/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视图类别与"二维图像建在缓冲上"的布局换算，主机单测。
 *
 * 主机上建不了 panfrost 屏，这里只调 pan_tex2d_from_buf.h 的纯函数；驱动里发射
 * 采样视图、图像描述符与取大小的系统值时调的是同一组函数。
 *
 * 输入：
 *   - 开发板实测：OpenCL 一致性测试的二维图像内核读写在 CL_LUMINANCE
 *     CL_SIGNED_INT32（每像素 4 字节）与 CL_DEPTH CL_UNORM_INT16（每像素 2 字节）
 *     两种格式上，对二维图像、二维数组图像与建在缓冲上的二维图像各取一次图像
 *     大小。前两种的资源目标是 PIPE_TEXTURE_2D、PIPE_TEXTURE_2D_ARRAY；第三种的
 *     资源目标是 PIPE_BUFFER 且带二维标志，开发板上在这一种取大小时断言
 *     dim == 1 失败。
 *   - pipe_texture_target 的每个取值各输入一遍，带与不带二维标志。
 *   - 布局：行距 64 像素的整数倍（设备报的行距对齐），以及零尺寸、行距小于宽、
 *     行距与偏移未对齐、超出缓冲各一组。
 * 文档：CMP-FEAT-EXT
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "pipe/p_defines.h"

#include "pan_tex2d_from_buf.h"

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

/* 开发板实测的两种格式每像素的字节数 */
#define BPP_LUMINANCE_SINT32 4
#define BPP_DEPTH_UNORM16    2

/* 线性纹理的行距与起点对齐，Mali v7 及以后是 64 字节 */
#define ALIGN_B 64

static void
test_kind_board(void)
{
   /* 二维图像与二维数组图像建在纹理资源上，取大小的维度由着色器指令定 */
   CHECK(pan_view_kind(PIPE_TEXTURE_2D, false) == PAN_VIEW_KIND_TEXTURE,
         "2D image: kind %d", pan_view_kind(PIPE_TEXTURE_2D, false));
   CHECK(pan_view_kind(PIPE_TEXTURE_2D_ARRAY, false) == PAN_VIEW_KIND_TEXTURE,
         "2D array image: kind %d",
         pan_view_kind(PIPE_TEXTURE_2D_ARRAY, false));
   CHECK(pan_view_kind_size_dims(PAN_VIEW_KIND_TEXTURE) == 0,
         "texture view must not restrict the size dims");

   /* 建在缓冲上的二维图像：资源目标是缓冲，类别是二维图像，按 2 维取大小 */
   enum pan_view_kind kind = pan_view_kind(PIPE_BUFFER, true);
   CHECK(kind == PAN_VIEW_KIND_TEX2D_FROM_BUF,
         "2D image from buffer: kind %d, want %d", kind,
         PAN_VIEW_KIND_TEX2D_FROM_BUF);
   CHECK(pan_view_kind_size_dims(kind) == 2,
         "2D image from buffer: size dims %u, want 2",
         pan_view_kind_size_dims(kind));

   /* 一维纹素缓冲不变：类别是缓冲，按 1 维取大小 */
   kind = pan_view_kind(PIPE_BUFFER, false);
   CHECK(kind == PAN_VIEW_KIND_BUFFER, "texel buffer: kind %d", kind);
   CHECK(pan_view_kind_size_dims(kind) == 1,
         "texel buffer: size dims %u, want 1", pan_view_kind_size_dims(kind));
}

static void
test_kind_all_targets(void)
{
   /* 二维标志只对缓冲资源有意义，纹理资源带不带它都是纹理 */
   for (unsigned t = 0; t < PIPE_MAX_TEXTURE_TYPES; t++) {
      if (t == PIPE_BUFFER)
         continue;

      CHECK(pan_view_kind(t, false) == PAN_VIEW_KIND_TEXTURE,
            "target %u without flag: kind %d", t, pan_view_kind(t, false));
      CHECK(pan_view_kind(t, true) == PAN_VIEW_KIND_TEXTURE,
            "target %u with flag: kind %d", t, pan_view_kind(t, true));
   }
}

static void
test_layout_ok(void)
{
   struct pan_tex2d_from_buf_layout l;
   const char *why;

   /* 48×32，行距 64 像素，从缓冲起点开始，每像素 4 字节 */
   why = pan_tex2d_from_buf_layout_init(BPP_LUMINANCE_SINT32, ALIGN_B, 8192, 0,
                                        64, 48, 32, &l);
   CHECK(why == NULL, "sint32 48x32: rejected (%s)", why ? why : "");
   CHECK(l.width_px == 48 && l.height_px == 32, "sint32 extent %ux%u",
         l.width_px, l.height_px);
   CHECK(l.row_stride_B == 256, "sint32 row_stride_B %u", l.row_stride_B);
   CHECK(l.offset_B == 0, "sint32 offset_B %" PRIu64, l.offset_B);
   CHECK(l.size_B == 256 * 31 + 48 * 4, "sint32 size_B %" PRIu64, l.size_B);

   /* 同一尺寸，每像素 2 字节，从第 64 个像素开始 */
   why = pan_tex2d_from_buf_layout_init(BPP_DEPTH_UNORM16, ALIGN_B, 8192, 64,
                                        64, 48, 32, &l);
   CHECK(why == NULL, "unorm16 48x32: rejected (%s)", why ? why : "");
   CHECK(l.row_stride_B == 128, "unorm16 row_stride_B %u", l.row_stride_B);
   CHECK(l.offset_B == 128, "unorm16 offset_B %" PRIu64, l.offset_B);
   CHECK(l.size_B == 128 * 31 + 48 * 2, "unorm16 size_B %" PRIu64, l.size_B);

   /* 缓冲恰好装到最后一个像素：最后一行不要求留满行距 */
   why = pan_tex2d_from_buf_layout_init(BPP_LUMINANCE_SINT32, ALIGN_B,
                                        256 * 31 + 48 * 4, 0, 64, 48, 32, &l);
   CHECK(why == NULL, "exact fit: rejected (%s)", why ? why : "");

   /* 宽度等于行距、最大的 16 位尺寸：字节数不能在 32 位里回绕 */
   why = pan_tex2d_from_buf_layout_init(BPP_LUMINANCE_SINT32, ALIGN_B,
                                        UINT64_MAX, 0, 65472, 65472, 65535, &l);
   CHECK(why == NULL, "max extent: rejected (%s)", why ? why : "");
   CHECK(l.size_B == (uint64_t)65472 * 4 * 65535,
         "max extent size_B %" PRIu64, l.size_B);
}

static void
expect_reject(const char *name, const char *want, unsigned bpp,
              uint64_t buf_size, unsigned offset, unsigned row_stride,
              unsigned width, unsigned height)
{
   struct pan_tex2d_from_buf_layout l;
   const char *why = pan_tex2d_from_buf_layout_init(
      bpp, ALIGN_B, buf_size, offset, row_stride, width, height, &l);

   CHECK(why != NULL && !strcmp(why, want), "%s: got \"%s\", want \"%s\"",
         name, why ? why : "(accepted)", want);
}

static void
test_layout_reject(void)
{
   expect_reject("zero width", "extent", BPP_LUMINANCE_SINT32, 8192, 0, 64, 0,
                 32);
   expect_reject("zero height", "extent", BPP_DEPTH_UNORM16, 8192, 0, 64, 48,
                 0);
   expect_reject("stride below width", "row_stride smaller than width",
                 BPP_LUMINANCE_SINT32, 8192, 0, 32, 48, 32);
   /* 50 像素 × 2 字节 = 100 字节，不是 64 的倍数 */
   expect_reject("stride unaligned", "row_stride alignment", BPP_DEPTH_UNORM16,
                 8192, 0, 50, 48, 32);
   /* 偏移 8 像素 × 4 字节 = 32 字节 */
   expect_reject("offset unaligned", "offset alignment", BPP_LUMINANCE_SINT32,
                 16384, 8, 64, 48, 32);
   /* 比恰好装下少 1 字节 */
   expect_reject("one byte short", "range exceeds buffer",
                 BPP_LUMINANCE_SINT32, 256 * 31 + 48 * 4 - 1, 0, 64, 48, 32);
   /* 偏移在缓冲之外 */
   expect_reject("offset past end", "range exceeds buffer", BPP_DEPTH_UNORM16,
                 64, 64, 64, 48, 32);
   expect_reject("zero block size", "format block size", 0, 8192, 0, 64, 48,
                 32);
}

int
main(void)
{
   test_kind_board();
   test_kind_all_targets();
   test_layout_ok();
   test_layout_reject();

   if (failures) {
      printf("pan_tex2d_from_buf_test: %d failure(s)\n", failures);
      return 1;
   }

   printf("pan_tex2d_from_buf_test: ok\n");
   return 0;
}
