/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-COM

/*
 * RBSP 的位读出器，H.264 与 HEVC 的片头解析共用。
 *
 * 位从字节的最高位数起。防竞争字节在取字节时去掉：前两个字节是 00 00 时，随后的
 * 03 丢弃。码流耗尽或 ue(v) 的前导 0 超过 31 个时置 Error，此后的读取都返回 0。
 */

#ifndef VCODEC_RBSP_H
#define VCODEC_RBSP_H

#include <stdint.h>

/* Cur 是当前字节剩下的高位，Left 是它的位数。 */
typedef struct VCODEC_RBSP {
   const uint8_t *Data;
   uint32_t       Size;
   uint32_t       Pos;           /* 下一个原始字节 */
   uint32_t       Zeroes;        /* 已读到的连续 0 字节数，用于防竞争 */
   uint32_t       Cur;
   uint32_t       Left;
   uint32_t       Bits;          /* 已读掉的位数 */
   uint32_t       Error;         /* 码流耗尽或 ue 的前缀过长 */
} VCODEC_RBSP;

static inline void
vcodec_rbsp_init (VCODEC_RBSP *R, const uint8_t *Data, uint32_t Size)
{
   R->Data = Data;
   R->Size = Size;
   R->Pos = 0u;
   R->Zeroes = 0u;
   R->Cur = 0u;
   R->Left = 0u;
   R->Bits = 0u;
   R->Error = 0u;
}

/* 取下一个 RBSP 字节。 */
static inline uint32_t
vcodec_rbsp_byte (VCODEC_RBSP *R)
{
   while (R->Pos < R->Size) {
      uint32_t Byte = R->Data[R->Pos++];

      if (R->Zeroes >= 2u && Byte == 0x03u) {
         R->Zeroes = 0u;
         continue;
      }
      R->Zeroes = (Byte == 0u) ? R->Zeroes + 1u : 0u;
      return Byte;
   }
   R->Error = 1u;
   return 0u;
}

static inline uint32_t
vcodec_rbsp_bit (VCODEC_RBSP *R)
{
   uint32_t Bit;

   if (R->Error != 0u)
      return 0u;
   if (R->Left == 0u) {
      R->Cur = vcodec_rbsp_byte(R);
      R->Left = 8u;
      if (R->Error != 0u)
         return 0u;
   }
   Bit = (R->Cur >> 7) & 1u;
   R->Cur = (R->Cur << 1) & 0xFFu;
   R->Left--;
   R->Bits++;
   return Bit;
}

/* 读 Width 位（不大于 32），高位在前。 */
static inline uint32_t
vcodec_rbsp_bits (VCODEC_RBSP *R, uint32_t Width)
{
   uint32_t Value = 0u;
   uint32_t i;

   for (i = 0u; i < Width; i++) {
      if (R->Error != 0u)
         return 0u;
      Value = (Value << 1) | vcodec_rbsp_bit(R);
   }
   return Value;
}

/* 读 ue(v)：前导 0 的个数加 1 位，再接同样位数的值。前缀读不出时返回 0，不写 Value；
 * 码流在值的中间耗尽时返回 1 而 Error 为 1，取值不可用，调用方要看 Error。 */
static inline uint32_t
vcodec_rbsp_ue (VCODEC_RBSP *R, uint32_t *Value)
{
   uint32_t Zeroes = 0u;
   uint32_t Bit;
   uint32_t Code;

   while (1) {
      Bit = vcodec_rbsp_bit(R);
      if (R->Error != 0u)
         return 0u;
      if (Bit != 0u)
         break;
      Zeroes++;
      if (Zeroes > 31u) {
         R->Error = 1u;
         return 0u;
      }
   }
   Code = (1u << Zeroes) - 1u;
   if (Zeroes != 0u)
      Code += vcodec_rbsp_bits(R, Zeroes);
   *Value = Code;
   return 1u;
}

#endif /* VCODEC_RBSP_H */
