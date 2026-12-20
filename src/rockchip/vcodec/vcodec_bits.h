/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-COM

/*
 * 位写入器。
 *
 * 硬件读参数集格时按字节从低位数起，各字段的取值也从低位先写，与 MPP 的
 * mpp_put_bits 一致。写入按内存字节序进行：第 n 位在 Data[n / 8] 的第
 * n % 8 位（1 为最高位 7）。调用方先把缓冲清 0；本写入器写 1 也写 0，因此
 * 同一位置重复写不会残留旧值。
 *
 * 容量用位数表示，调用方保证要写的位数不超过容量；超出时后续写入被丢弃。
 */

#ifndef VCODEC_BITS_H
#define VCODEC_BITS_H

#include <stdint.h>

typedef struct VCODEC_BITS {
   uint8_t     *Data;
   uint32_t     CapacityBits;
   uint32_t     Pos;             /* 下一位的位置（位） */
} VCODEC_BITS;

/* 在 Size 字节的缓冲上从头开始写。 */
static inline void
vcodec_bits_init (VCODEC_BITS *Bits, void *Data, uint32_t Size)
{
   Bits->Data = (uint8_t *)Data;
   Bits->CapacityBits = Size * 8u;
   Bits->Pos = 0u;
}

/* 写 Value 的低 Width 位，低位先写。 */
static inline void
vcodec_bits_put (VCODEC_BITS *Bits, uint32_t Value, uint32_t Width)
{
   uint32_t i;

   for (i = 0u; i < Width && Bits->Pos < Bits->CapacityBits; i++) {
      uint32_t Pos = Bits->Pos++;
      uint8_t  Mask = (uint8_t)(1u << (Pos % 8u));

      if ((Value >> i) & 1u)
         Bits->Data[Pos / 8u] |= Mask;
      else
         Bits->Data[Pos / 8u] &= (uint8_t)~Mask;
   }
}

/* 补 0 到 AlignBits 的整数倍。 */
static inline void
vcodec_bits_align (VCODEC_BITS *Bits, uint32_t AlignBits)
{
   while (Bits->Pos % AlignBits != 0u &&
          Bits->Pos < Bits->CapacityBits)
      vcodec_bits_put(Bits, 0u, 1u);
}

#endif /* VCODEC_BITS_H */
