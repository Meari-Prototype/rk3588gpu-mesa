/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 顶点缓冲描述符的可取字节数（pan_vb_range.h）的主机单测。
 *
 * 输入按本仓读数构造（WebGL CTS 的
 * out-of-bounds-array-buffers 那一页）：属性缓冲 24 B、属性 0 的缓冲 9600 B、
 * 绑定偏移 0 与越过缓冲末尾的偏移；资源宽度是 64 位（panfrost 的
 * pipe_resource.width0 是 unsigned，但 D3D 一侧与共享路径能给出 64 位的描述），
 * 描述符的 Size 只有 32 位。
 *
 * 判的是：
 *   1. 正常情形原样：宽度减偏移；
 *   2. 偏移等于宽度时是 0（一个字节也取不到）；
 *   3. 偏移越过宽度时是 0，不是回绕出来的接近 4 GiB 的大小（这一条是回归点：
 *      旧写法 width0 - offset 按 unsigned 回绕，硬件据此认为整段可取）；
 *   4. 超过 32 位时饱和到 UINT32_MAX；
 *   5. 属性描述的地址基数 = 资源基址 + 偏移，不回绕。
 * 文档：D3D-GAL-PANF
 */

#include <inttypes.h>
#include <stdio.h>

#include "pan_vb_range.h"

static int failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
         ++failures;                                                           \
      }                                                                        \
   } while (0)

/* 板上那两页的两个顶点缓冲。 */
static void
test_board_shapes(void)
{
   /* 属性 1 的缓冲：24 B、偏移 0 */
   CHECK(pan_vb_desc_size(24, 0) == 24);
   /* 属性 0 的缓冲：200 个四边形 × 12 个 float × 4 B */
   CHECK(pan_vb_desc_size(9600, 0) == 9600);
   /* d3d10umd 的 null_vb：4096 B 全零 */
   CHECK(pan_vb_desc_size(4096, 0) == 4096);
   /* 绑定时给的偏移（IASetVertexBuffers 的 pOffsets[i]）参与：偏移 16 的 24 B 缓冲 */
   CHECK(pan_vb_desc_size(24, 16) == 8);
   CHECK(pan_vb_desc_size(24, 20) == 4);
}

/* 偏移正好等于宽度、或越过宽度。 */
static void
test_offset_at_or_past_end(void)
{
   CHECK(pan_vb_desc_size(24, 24) == 0);
   CHECK(pan_vb_desc_size(24, 25) == 0);
   CHECK(pan_vb_desc_size(4096, 4097) == 0);
   /* 旧写法在这一档回绕成 0xFFFFFFE8 一类的数：这里必须是 0 */
   CHECK(pan_vb_desc_size(24, 0xFFFFFFFFu) == 0);
   CHECK(pan_vb_desc_size(0, 0) == 0);
   CHECK(pan_vb_desc_size(0, 16) == 0);
}

/* 32 位字段的饱和。 */
static void
test_saturate(void)
{
   CHECK(pan_vb_desc_size(UINT32_MAX, 0) == UINT32_MAX);
   CHECK(pan_vb_desc_size(0x100000000ull, 0) == UINT32_MAX);
   /* 减掉偏移之后落回 32 位之内：按减完的数，不按饱和 */
   CHECK(pan_vb_desc_size(0x100000000ull, 16) == 0xFFFFFFF0u);
   CHECK(pan_vb_desc_size(0x100000000ull + 0x100000000ull, 16) == UINT32_MAX);
   CHECK(pan_vb_desc_size(UINT32_MAX, 1) == UINT32_MAX - 1u);
   CHECK(pan_vb_desc_size(0xFFFFFFFFull + 32768ull, 32768) == UINT32_MAX);
}

/* 属性描述的地址基数：基址加偏移，按 64 位算。 */
static void
test_attr_base(void)
{
   const uint64_t base = 0x11463000ull;

   CHECK(pan_vb_attr_base(base, 0) == base);
   CHECK(pan_vb_attr_base(base, 16) == base + 16);
   /* 偏移越过缓冲末尾时地址照算（大小是 0 的描述符取不到字节） */
   CHECK(pan_vb_attr_base(base, 0xFFFFFFFFu) == base + 0xFFFFFFFFull);
}

int
main(void)
{
   test_board_shapes();
   test_offset_at_or_past_end();
   test_saturate();
   test_attr_base();

   if (failures) {
      fprintf(stderr, "pan_vb_range: %d failure(s)\n", failures);
      return 1;
   }
   printf("pan_vb_range: all passed\n");
   return 0;
}
