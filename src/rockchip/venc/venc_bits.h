/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-H264、VID-ENC-HEVC、VID-ENC-JPEG

/*
 * H.264 码流的位写入器。
 *
 * 按 Annex B 的字节流写法输出：每个 NAL 单元先写四字节起始码 00 00 00 01，再写
 * NAL 头与 RBSP 的内容。内容里出现 00 00 后跟 00 至 03 时，在这个字节前插入防
 * 竞争字节 0x03（Annex B 的 emulation_prevention_three_byte），解码端去掉它之后
 * 恢复出 RBSP。语法元素按 7.3 的顺序写：定长用 put_bits，指数哥伦布用 put_ue、
 * put_se；一个 RBSP 写完之后调用 rbsp_trailing 写停止位与补齐的零位。
 *
 * 缓冲由调用方给，本层不分配；容量不足时置 Failed 并继续计数，Len 停在真实需要
 * 的字节数上，调用方据此写拒绝原因。位按高位在前（MSB first）写入。函数都在
 * 头文件里内联，避免为一个几十行的写入器多一个编译单元。
 */

#ifndef VENC_BITS_H
#define VENC_BITS_H

#include <stddef.h>
#include <stdint.h>

/* 四字节起始码的长度。 */
#define VENC_BITS_START_CODE_LEN 4u

/* 一字节最多容纳的位数。 */
#define VENC_BITS_BYTE_BITS      8u

/*
 * 一份写出状态。Data、Cap 由调用方给；Len 是已写出的字节数（含起始码与防竞争
 * 字节），容量不足时继续计数，因此可能大于 Cap；Acc、AccBits 是尚未写满一个字节
 * 的位，低位对齐；ZeroRun 是本 NAL 内字节流末尾连续零字节的个数（插入的 0x03
 * 使它归零，所以最多到 2），防竞争字节按它判断；Failed 非 0 表示入参越界或容量不足，此后不再写 Data。
 */
typedef struct VENC_BITS {
   uint8_t  *Data;
   size_t    Cap;
   size_t    Len;
   uint32_t  Acc;
   uint32_t  AccBits;
   uint32_t  ZeroRun;
   uint32_t  Failed;
} VENC_BITS;

/*
 * 写入一个字节。容量够时写进 Data，不够时只置 Failed；两种情况下 Len 都加一，
 * 让调用方能报出所需的字节数。写入的是字节流里的字节，不做防竞争。
 */
static inline void
venc_bits_emit (VENC_BITS *Bits, uint32_t Byte)
{
   if (Bits->Len < Bits->Cap)
      Bits->Data[Bits->Len] = (uint8_t)Byte;
   else
      Bits->Failed = 1u;
   Bits->Len++;
}

/*
 * 写入一个 RBSP 字节，必要时先插防竞争字节。ZeroRun 数的是字节流里紧挨着的零字节：
 * 解码端按 7.3.1 的 nal_unit() 解析，读到 00 00 03 就丢掉 0x03，并从下一个字节
 * 起重新数零，所以插入 0x03 之后 ZeroRun 清零，再计当前字节。RBSP 的
 * 00 00 00 01 写成 00 00 03 00 01；连续 n 个零字节每两个之后插一个 0x03。
 */
static inline void
venc_bits_emit_rbsp (VENC_BITS *Bits, uint32_t Byte)
{
   if (Bits->ZeroRun >= 2u && Byte <= 3u) {
      venc_bits_emit(Bits, 0x03u);
      Bits->ZeroRun = 0u;
   }
   venc_bits_emit(Bits, Byte);
   if (Byte == 0u)
      Bits->ZeroRun++;
   else
      Bits->ZeroRun = 0u;
}

/* 从头开始写。Data 可省（NULL），此时只统计长度，用来量所需容量。 */
static inline void
venc_bits_init (VENC_BITS *Bits, uint8_t *Data, size_t Cap)
{
   Bits->Data = Data;
   Bits->Cap = (Data != NULL) ? Cap : 0u;
   Bits->Len = 0u;
   Bits->Acc = 0u;
   Bits->AccBits = 0u;
   Bits->ZeroRun = 0u;
   Bits->Failed = 0u;
}

/*
 * 写四字节起始码并开始一个 NAL 单元。起始码本身不进防竞争的处理，零字节计数从
 * 零起算：NAL 单元的头一个字节之前没有 RBSP 字节。
 */
static inline void
venc_bits_start_nal (VENC_BITS *Bits)
{
   venc_bits_emit(Bits, 0x00u);
   venc_bits_emit(Bits, 0x00u);
   venc_bits_emit(Bits, 0x00u);
   venc_bits_emit(Bits, 0x01u);
   Bits->Acc = 0u;
   Bits->AccBits = 0u;
   Bits->ZeroRun = 0u;
}

/* 写 Count 位定长值，取 Value 的低 Count 位，高位在前；Count 为 0 至 32。 */
static inline void
venc_bits_put_bits (VENC_BITS *Bits, uint32_t Value, uint32_t Count)
{
   uint32_t I;

   if (Count > 32u) {
      Bits->Failed = 1u;
      return;
   }

   for (I = Count; I > 0u; I--) {
      Bits->Acc = (Bits->Acc << 1) | ((Value >> (I - 1u)) & 1u);
      Bits->AccBits++;
      if (Bits->AccBits == VENC_BITS_BYTE_BITS) {
         venc_bits_emit_rbsp(Bits, Bits->Acc);
         Bits->Acc = 0u;
         Bits->AccBits = 0u;
      }
   }
}

/* 按码号写指数哥伦布码：码号加一的二进制位数减一个零前缀，再接它的全部位。 */
static inline void
venc_bits_put_code_num (VENC_BITS *Bits, uint32_t CodeNum)
{
   uint32_t Value = CodeNum + 1u;
   uint32_t Len = 0u;
   uint32_t T;

   for (T = Value; T > 1u; T >>= 1)
      Len++;

   venc_bits_put_bits(Bits, 0u, Len);
   venc_bits_put_bits(Bits, Value, Len + 1u);
}

/*
 * 写 ue(v)：码号就是 Value 本身。Value 大于 0xFFFFFFFD 时加一会溢出，按出错处理。
 */
static inline void
venc_bits_put_ue (VENC_BITS *Bits, uint32_t Value)
{
   if (Value > 0xFFFFFFFDu) {
      Bits->Failed = 1u;
      return;
   }
   venc_bits_put_code_num(Bits, Value);
}

/*
 * 写 se(v)：正数映射到奇数、零与负数映射到偶数，再按码号写。取值超出 ±2^30 时
 * 码号装不进 32 位，按出错处理（本库的 se(v) 只用到 0）。
 */
static inline void
venc_bits_put_se (VENC_BITS *Bits, int32_t Value)
{
   int64_t Wide = (int64_t)Value;
   uint32_t CodeNum;

   if (Wide > 1073741824 || Wide < -1073741824) {
      Bits->Failed = 1u;
      return;
   }
   if (Wide > 0)
      CodeNum = (uint32_t)(2 * Wide - 1);
   else
      CodeNum = (uint32_t)(-2 * Wide);
   venc_bits_put_code_num(Bits, CodeNum);
}

/*
 * 写 rbsp_trailing_bits：一个停止位 1，再补零到这个字节的末尾。Acc 里只剩 0 至
 * 7 位，所以补位之后一定落在字节边界上。
 */
static inline void
venc_bits_rbsp_trailing (VENC_BITS *Bits)
{
   venc_bits_put_bits(Bits, 1u, 1u);
   if (Bits->AccBits != 0u)
      venc_bits_put_bits(Bits, 0u, VENC_BITS_BYTE_BITS - Bits->AccBits);
}

/* 已写出的字节数（含起始码与防竞争字节）。 */
static inline size_t
venc_bits_len (const VENC_BITS *Bits)
{
   return Bits->Len;
}

/*
 * 写完一个 RBSP 之后核对：容量够、入参都合法、没有半个字节留在 Acc 里。
 * 返回 1 表示 Buffer 里的 venc_bits_len 个字节就是完整的字节流。
 */
static inline int
venc_bits_ok (const VENC_BITS *Bits)
{
   return Bits->Failed == 0u && Bits->AccBits == 0u;
}

#endif /* VENC_BITS_H */
