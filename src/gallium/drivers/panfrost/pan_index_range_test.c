/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 索引缓冲可读范围（pan_index_range.h）的主机单测。
 *
 * 输入：
 *   - d3d10umd 为没绑索引缓冲的间接绘制建的全零缓冲：4096 字节、32 位索引
 *     （IndirectDrawPolicy.h 的 ZERO_IB_INDIRECT_BYTES、ZERO_IB_INDEX_BYTES），即
 *     1024 项；参数里的索引数取 2000（超过全零缓冲的项数）。
 *   - 直接绘制的全零缓冲按 IndexCount 建（ZeroIndexBufferBytes），起始索引 0。
 *   - D3D11 的三种索引宽度 1（几何链内部）、2、4 字节；缓冲长度不是索引宽度的
 *     整数倍（width0 = 4098 的 32 位索引）；起始索引越过缓冲末尾；字节数超过 32 位。
 *   - 尚未在开发板上取到这一路的实测值，取值按上述规则构造。
 * 文档：D11-TESS-CHAIN
 */

#include <inttypes.h>
#include <stdio.h>

#include "pan_index_range.h"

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

int
main(void)
{
   static const struct {
      const char *what;
      uint64_t width0, offset;
      unsigned size;
      uint32_t want;
   } ranges[] = {
      { "4 KiB zero buffer, 32-bit, from 0", 4096, 0, 4, 1024 },
      { "4 KiB zero buffer, 16-bit, from 0", 4096, 0, 2, 2048 },
      { "partial trailing element", 4098, 0, 4, 1024 },
      { "offset inside the buffer", 4096, 4000, 4, 24 },
      { "offset at the end", 4096, 4096, 4, 0 },
      { "offset past the end", 4096, 8192, 4, 0 },
      { "index size 0", 4096, 0, 0, 0 },
      { "8-bit indices", 255, 0, 1, 255 },
      { "more than 32 bits of elements", (uint64_t)1 << 34, 0, 1, UINT32_MAX },
   };

   for (unsigned i = 0; i < sizeof(ranges) / sizeof(ranges[0]); i++) {
      uint32_t got = pan_index_range_el(ranges[i].width0, ranges[i].offset,
                                        ranges[i].size);

      CHECK(got == ranges[i].want, "%s: -> %u, want %u", ranges[i].what, got,
            ranges[i].want);
   }

   static const struct {
      const char *what;
      uint64_t width0;
      uint32_t start, count;
      unsigned size;
      uint32_t want;
   } draws[] = {
      /* 间接绘制没绑索引缓冲：2000 个索引，全零缓冲 1024 项，硬件读 4096 字节，
       * 其余 976 个越界读成 0，与全零缓冲的内容相同 */
      { "2000 indices on the 4 KiB zero buffer", 4096, 0, 2000, 4, 4096 },
      /* 直接绘制的全零缓冲按 IndexCount 建，正好盖住 */
      { "zero buffer sized by IndexCount", 2000 * 4, 0, 2000, 4, 8000 },
      { "draw inside the buffer", 4096, 10, 100, 2, 200 },
      { "draw crossing the end", 4096, 1000, 100, 4, 96 },
      { "start past the end", 4096, 2000, 10, 4, 0 },
      { "start * size beyond 32 bits", 4096, 0x80000000u, 4, 4, 0 },
      { "count 0", 4096, 0, 0, 4, 0 },
      { "bytes beyond 32 bits", (uint64_t)1 << 40, 0, UINT32_MAX, 4,
        (UINT32_MAX / 4) * 4 },
   };

   for (unsigned i = 0; i < sizeof(draws) / sizeof(draws[0]); i++) {
      uint32_t got = pan_index_draw_bytes(draws[i].width0, draws[i].start,
                                          draws[i].count, draws[i].size);

      CHECK(got == draws[i].want, "%s: -> %u, want %u", draws[i].what, got,
            draws[i].want);
   }

   if (failures) {
      printf("pan_index_range_test: %d failure(s)\n", failures);
      return 1;
   }

   printf("pan_index_range_test: all checks passed\n");
   return 0;
}
