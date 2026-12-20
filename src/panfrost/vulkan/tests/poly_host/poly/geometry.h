/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 在主机上编译 src/poly/cl/tessellator.h 用的替身头（原因见同目录
 * tessellator.h 开头）。只提供细分器用到的三样：补丁号步长、heap 结构与 heap 分配。
 * 步长与分配的对齐照 src/poly/geometry.h（POLY_TES_PATCH_ID_STRIDE、
 * poly_heap_alloc_offs）；越界时置 POLY_HEAP_OVERFLOW、返回 0，与 GPU 一侧改成
 * 丢弃这次绘制之后的行为相同（不再 printf + abort）。
 */
// 文档：VK-GTS-TESS

#pragma once

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define POLY_TES_PATCH_ID_STRIDE 8192

struct poly_heap {
   uint8_t *base;
   uint32_t bottom, size;
};

#define POLY_HEAP_OVERFLOW (1u << 31)

static inline bool
poly_heap_overflowed(struct poly_heap *heap)
{
   return (heap->bottom & POLY_HEAP_OVERFLOW) != 0;
}

static inline uint32_t
poly_heap_alloc_offs(struct poly_heap *heap, uint32_t size_B)
{
   if (size_B <= heap->size) {
      size_B = (size_B + 15u) & ~15u;

      uint32_t offs = heap->bottom;
      if (offs <= heap->size && size_B <= heap->size - offs) {
         heap->bottom += size_B;
         return offs;
      }
   }

   heap->bottom |= POLY_HEAP_OVERFLOW;
   return 0;
}
