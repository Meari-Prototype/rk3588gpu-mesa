/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 压缩头的布尔解码器、差分更新与解析（前半：变换模式、变换概率、系数概
 * 率、skip 概率；后半：帧间模式、插值滤波、帧内/帧间、参考方式与参考概
 * 率、y 模式、分割、运动矢量）。布尔解码与差分更新的算法语义对照 libvpx
 * （BSD-3 许可，标签 v1.17.0）的只读源码自写：vpx_dsp/bitreader.c 与
 * bitreader.h（值窗口、区间与分裂）、vp9/decoder/vp9_dsubexp.c（term-
 * subexp、均匀分布与差分映射）、vp9/decoder/vp9_decodeframe.c 的
 * read_compressed_header（各项的次序与帧间分支的条件）；实现、函数名与
 * 注释均自写，不复制其代码段。其中差分映射表
 * inv_map_table 一张逐值取自 vp9/decoder/vp9_dsubexp.c，libvpx 对该表的
 * 版权与许可声明原文以及完整的 BSD-3 许可正文（该目录的 LICENSE）与专利
 * 许可（PATENTS）都在下面保留。
 *
 *   Copyright (c) 2010 The WebM project authors. All Rights Reserved.
 *
 *   Use of this source code is governed by a BSD-style license
 *   that can be found in the LICENSE file in the root of the source
 *   tree. An additional intellectual property rights grant can be found
 *   in the file PATENTS.  All contributing project authors may
 *   be found in the AUTHORS file in the root of the source tree.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are
 * met:
 *
 *   * Redistributions of source code must retain the above copyright
 *     notice, this list of conditions and the following disclaimer.
 *
 *   * Redistributions in binary form must reproduce the above copyright
 *     notice, this list of conditions and the following disclaimer in
 *     the documentation and/or other materials provided with the
 *     distribution.
 *
 *   * Neither the name of Google, nor the WebM Project, nor the names
 *     of its contributors may be used to endorse or promote products
 *     derived from this software without specific prior written
 *     permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
 * A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
 * HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 * SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
 * LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *
 * 几点实现决定：
 *   - 值窗口固定 64 位（uint64_t），与 libvpx 用指针宽度（32 位平台上是
 *     32 位窗口）不同；算法与位数核对（窗口 64 位、计数一次加 8）两处都
 *     按 64 位常量写，行为在两种宽度上等价。
 *   - 归一化移位用循环算出（区间长度移到 128～255），不落 256 项的表：
 *     区间分裂后至少为 1，最多 7 次移位，每次读一位的代价可忽略。
 *   - 差分更新的结果两种存法都留：映射前的原始差分值给差分表（系数与模
 *     式概率硬件按当前帧上下文自己换算），映射后的概率给 CPU 侧的对照与
 *     单测；运动矢量概率不走映射，直接存 7 位换算出的绝对概率。
 *   - 码流耗尽后 libvpx 的读法是继续解码并置出错标志，解析入口在末尾一
 *     次性核对，不做逐位报错；越界之后解出的值不再有意义，调用方不得
 *     使用。
 *   - 压缩头后半（帧间各项）的读法与帧间分支完全一致：帧间模式 7×3、
 *     插值滤波只在可切换时、帧内/帧间 4 项、参考方式（复合参考允许由
 *     三个参考的符号偏置定，允许时读一位、为 1 再读一位）、参考概率三
 *     组按方式取舍、y 模式 4×9、分割 16×3、运动矢量（高精度两位只在非
 *     压缩头给了允许时读）。次序以 libvpx 的 read_compressed_header 为
 *     准，与 MPP 解析器同名函数逐段核对过。
 *
 * 本层不分配内存、不写日志、没有全局可写状态，结果只取决于入参。
 */
// 文档：VID-REG-VP9

#include <string.h>

#include "vcodec_vp9.h"

static const char *const vp9_hdr_reason[] = {
   "OK",
   "POINTER",
   "SIZE",
   "MARKER",
   "RANGE",
   "FILTER",
};

const char *
vcodec_vp9_hdr_reason_name (uint32_t Code)
{
   if (Code < VCODEC_VP9_HDR_REJ_TOTAL)
      return vp9_hdr_reason[Code];
   return "?";
}

static uint32_t
reject (VCODEC_LAYOUT_ERROR *Err, uint32_t Code, const char *Field,
        uint32_t Value)
{
   if (Err != NULL) {
      Err->Code = Code;
      Err->Field = Field;
      Err->Value = Value;
   }
   return Code;
}

/*
 * 差分映射表：下标是 term-subexp 解出的原始差分值（0～254），值是映射的
 * 中间量，再围绕旧概率重排（inv_remap_prob）。逐值取自 libvpx 的
 * vp9_dsubexp.c。
 */
static const uint8_t inv_map_table[255] = {
   /*   0～ 14 */   7,  20,  33,  46,  59,  72,  85,  98, 111, 124, 137, 150, 163, 176, 189,
   /*  15～ 29 */ 202, 215, 228, 241, 254,   1,   2,   3,   4,   5,   6,   8,   9,  10,  11,
   /*  30～ 44 */  12,  13,  14,  15,  16,  17,  18,  19,  21,  22,  23,  24,  25,  26,  27,
   /*  45～ 59 */  28,  29,  30,  31,  32,  34,  35,  36,  37,  38,  39,  40,  41,  42,  43,
   /*  60～ 74 */  44,  45,  47,  48,  49,  50,  51,  52,  53,  54,  55,  56,  57,  58,  60,
   /*  75～ 89 */  61,  62,  63,  64,  65,  66,  67,  68,  69,  70,  71,  73,  74,  75,  76,
   /*  90～104 */  77,  78,  79,  80,  81,  82,  83,  84,  86,  87,  88,  89,  90,  91,  92,
   /* 105～119 */  93,  94,  95,  96,  97,  99, 100, 101, 102, 103, 104, 105, 106, 107, 108,
   /* 120～134 */ 109, 110, 112, 113, 114, 115, 116, 117, 118, 119, 120, 121, 122, 123, 125,
   /* 135～149 */ 126, 127, 128, 129, 130, 131, 132, 133, 134, 135, 136, 138, 139, 140, 141,
   /* 150～164 */ 142, 143, 144, 145, 146, 147, 148, 149, 151, 152, 153, 154, 155, 156, 157,
   /* 165～179 */ 158, 159, 160, 161, 162, 164, 165, 166, 167, 168, 169, 170, 171, 172, 173,
   /* 180～194 */ 174, 175, 177, 178, 179, 180, 181, 182, 183, 184, 185, 186, 187, 188, 190,
   /* 195～209 */ 191, 192, 193, 194, 195, 196, 197, 198, 199, 200, 201, 203, 204, 205, 206,
   /* 210～224 */ 207, 208, 209, 210, 211, 212, 213, 214, 216, 217, 218, 219, 220, 221, 222,
   /* 225～239 */ 223, 224, 225, 226, 227, 229, 230, 231, 232, 233, 234, 235, 236, 237, 238,
   /* 240～254 */ 239, 240, 242, 243, 244, 245, 246, 247, 248, 249, 250, 251, 252, 253, 253,
};

static uint32_t
inv_recenter_nonneg (uint32_t v, uint32_t m)
{
   if (v > 2u * m)
      return v;
   return (v & 1u) ? m - ((v + 1u) >> 1) : m + (v >> 1);
}

/* 差分值到概率：先查表，再围绕旧概率 Old 重排（旧概率小于等于 128 往小
 * 处靠，否则往大处靠）。 */
static uint32_t
inv_remap_prob (uint32_t v, uint32_t Old)
{
   uint32_t m = Old - 1u;

   v = inv_map_table[v];
   if ((m << 1) <= 255u)
      return 1u + inv_recenter_nonneg(v, m);
   return 255u - inv_recenter_nonneg(v, 255u - 1u - m);
}

/*
 * 布尔解码器。
 */

/* 归一化移位：把区间长度移到 8 位的高段（128～255）。区间分裂后至少为
 * 1，取值与 libvpx、MPP 各自的 norm 表逐项相同；区间为 0 不会出现，表项
 * 0 也约定不移位。 */
static uint32_t
norm_shift8 (uint32_t Range)
{
   uint32_t Shift = 0u;

   while (Range != 0u && Range < 128u) {
      Range <<= 1u;
      Shift++;
   }
   return Shift;
}

/* 按大端一次装 8 字节：值窗口按位序消费，高位字节先进窗口。 */
static uint64_t
load_be64 (const uint8_t *p)
{
   return ((uint64_t)p[0] << 56) | ((uint64_t)p[1] << 48) |
          ((uint64_t)p[2] << 40) | ((uint64_t)p[3] << 32) |
          ((uint64_t)p[4] << 24) | ((uint64_t)p[5] << 16) |
          ((uint64_t)p[6] << 8) | (uint64_t)p[7];
}

static void
fill (VCODEC_VP9_HDR_READER *R)
{
   const uint8_t *Pos = R->Pos;
   uint64_t Value = R->Value;
   int32_t Count = R->Count;
   uint32_t BitsLeft = (uint32_t)(R->End - Pos) * 8u;
   /* 窗口顶到下一个空位的距离：64 位窗口减去顶上参与判别的 8 位，再减
    * 计数里记着的位数。 */
   int32_t Shift = 64 - 8 - (Count + 8);

   if (BitsLeft > 64u) {
      /* 字节还多：按字节对齐一次装到窗口顶。 */
      const int32_t Bits = (Shift & ~7) + 8;
      uint64_t Big = load_be64(Pos);

      Value |= (Big >> (64u - (uint32_t)Bits)) << ((uint32_t)Shift & 7u);
      Count += Bits;
      Pos += (uint32_t)Bits >> 3;
   } else {
      /* 剩余不足 8 字节：逐字节装；装完仍不够时计数加一大笔（远大于窗
       * 口位数）作耗尽标记，之后越界由计数查出。 */
      const int32_t BitsOver = Shift + 8 - (int32_t)BitsLeft;
      int32_t LoopEnd = 0;

      if (BitsOver >= 0) {
         Count += (int32_t)VCODEC_VP9_HDR_LOTS_OF_BITS;
         LoopEnd = BitsOver;
      }
      if (BitsOver < 0 || BitsLeft != 0u) {
         while (Shift >= LoopEnd) {
            Count += 8;
            Value |= (uint64_t)*Pos++ << (uint32_t)Shift;
            Shift -= 8;
         }
      }
   }

   R->Pos = Pos;
   R->Value = Value;
   R->Count = Count;
}

uint32_t
vcodec_vp9_hdr_reader_init (VCODEC_VP9_HDR_READER *R, const uint8_t *Data,
                            uint32_t Size, VCODEC_LAYOUT_ERROR *Err)
{
   if (Err != NULL) {
      Err->Code = VCODEC_VP9_HDR_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }
   if (Data == NULL)
      return reject(Err, VCODEC_VP9_HDR_REJ_POINTER, "data", 0u);
   if (Size == 0u)
      return reject(Err, VCODEC_VP9_HDR_REJ_SIZE, "size", Size);

   R->Value = 0u;
   R->Range = 255u;
   R->Count = -8;
   R->Pos = Data;
   R->End = Data + Size;
   fill(R);
   return VCODEC_VP9_HDR_OK;
}

uint32_t
vcodec_vp9_hdr_read (VCODEC_VP9_HDR_READER *R, uint32_t Prob)
{
   /* 分裂：区间按概率切成两半，值窗口落在上半则读出 1 并把窗口平移。 */
   uint32_t Split = (R->Range * Prob + (256u - Prob)) >> 8;
   uint32_t Range;
   uint32_t Bit = 0u;
   uint32_t Shift;
   uint64_t Value;
   int32_t Count;

   if (R->Count < 0)
      fill(R);

   Value = R->Value;
   Count = R->Count;

   Range = Split;
   if (Value >= (uint64_t)Split << 56) {
      Range = R->Range - Split;
      Value -= (uint64_t)Split << 56;
      Bit = 1u;
   }

   Shift = norm_shift8(Range);
   Range <<= Shift;
   Value <<= Shift;
   Count -= (int32_t)Shift;

   R->Value = Value;
   R->Count = Count;
   R->Range = Range;
   return Bit;
}

uint32_t
vcodec_vp9_hdr_read_bit (VCODEC_VP9_HDR_READER *R)
{
   return vcodec_vp9_hdr_read(R, 128u);
}

uint32_t
vcodec_vp9_hdr_read_literal (VCODEC_VP9_HDR_READER *R, uint32_t Bits)
{
   uint32_t Value = 0u;
   uint32_t b;

   for (b = Bits; b > 0u; b--)
      Value |= vcodec_vp9_hdr_read_bit(R) << (b - 1u);
   return Value;
}

int32_t
vcodec_vp9_hdr_read_signed (VCODEC_VP9_HDR_READER *R, uint32_t Bits)
{
   uint32_t Value = vcodec_vp9_hdr_read_literal(R, Bits);

   return vcodec_vp9_hdr_read_bit(R) ? -(int32_t)Value : (int32_t)Value;
}

uint32_t
vcodec_vp9_hdr_reader_error (const VCODEC_VP9_HDR_READER *R)
{
   /* 计数超过窗口位数且未到耗尽标记：耗尽之后又读过位。 */
   return (R->Count > 64 &&
           R->Count < (int32_t)VCODEC_VP9_HDR_LOTS_OF_BITS) ? 1u : 0u;
}

/*
 * 差分更新。
 */

/* 7 位均匀分布：前 65 个值直接装下，之后的值拆成 7 位与 1 位两段。 */
static uint32_t
read_uniform (VCODEC_VP9_HDR_READER *R)
{
   const uint32_t Half = 65u;   /* (1 << 8) - 191 */
   uint32_t v = vcodec_vp9_hdr_read_literal(R, 7);

   if (v < Half)
      return v;
   return (v << 1) - Half + vcodec_vp9_hdr_read_bit(R);
}

/* term-subexp：三个前缀位分四段，各段 4、4、5 位起步，末段是均匀分布
 * 加 64。 */
static uint32_t
read_term_subexp (VCODEC_VP9_HDR_READER *R)
{
   if (vcodec_vp9_hdr_read_bit(R) == 0u)
      return vcodec_vp9_hdr_read_literal(R, 4);
   if (vcodec_vp9_hdr_read_bit(R) == 0u)
      return vcodec_vp9_hdr_read_literal(R, 4) + 16u;
   if (vcodec_vp9_hdr_read_bit(R) == 0u)
      return vcodec_vp9_hdr_read_literal(R, 5) + 32u;
   return read_uniform(R) + 64u;
}

uint32_t
vcodec_vp9_hdr_diff_update (VCODEC_VP9_HDR_READER *R, uint32_t Old,
                            uint32_t *Raw, uint32_t *Updated)
{
   uint32_t Flag = vcodec_vp9_hdr_read(R, VCODEC_VP9_DIFF_UPDATE_PROB);

   *Updated = Flag;
   if (Flag == 0u) {
      *Raw = 0u;
      return Old;
   }
   *Raw = read_term_subexp(R);
   return inv_remap_prob(*Raw, Old);
}

uint32_t
vcodec_vp9_hdr_mv_update (VCODEC_VP9_HDR_READER *R, uint32_t Old,
                          uint32_t *Updated)
{
   *Updated = vcodec_vp9_hdr_read(R, VCODEC_VP9_MV_UPDATE_PROB);
   if (*Updated != 0u)
      return (vcodec_vp9_hdr_read_literal(R, 7) << 1) | 1u;
   return Old;
}

/*
 * 压缩头前半的解析。
 */

/* 系数四张缺省表的展平指针：维数与 vcodec_vp9_ctx.c 里写缺省表用的一
 * 致，[平面][参考] 按主序连排，每块 108 字节。 */
static const uint8_t *const vp9_coef_tables[4] = {
   (const uint8_t *)vcodec_vp9_coef_probs_4x4,
   (const uint8_t *)vcodec_vp9_coef_probs_8x8,
   (const uint8_t *)vcodec_vp9_coef_probs_16x16,
   (const uint8_t *)vcodec_vp9_coef_probs_32x32,
};

void
vcodec_vp9_hdr_base_default (VCODEC_VP9_HDR_BASE *Base)
{
   uint32_t Tx, Plane, Ref;

   memcpy(Base->Tx8x8, vcodec_vp9_tx_probs_8x8, sizeof(Base->Tx8x8));
   memcpy(Base->Tx16x16, vcodec_vp9_tx_probs_16x16, sizeof(Base->Tx16x16));
   memcpy(Base->Tx32x32, vcodec_vp9_tx_probs_32x32, sizeof(Base->Tx32x32));
   memcpy(Base->Skip, vcodec_vp9_skip_probs, sizeof(Base->Skip));
   memcpy(Base->InterMode, vcodec_vp9_inter_mode_probs, sizeof(Base->InterMode));
   memcpy(Base->InterpFilter, vcodec_vp9_interp_filter_probs,
          sizeof(Base->InterpFilter));
   memcpy(Base->IntraInter, vcodec_vp9_intra_inter_probs,
          sizeof(Base->IntraInter));
   memcpy(Base->CompInter, vcodec_vp9_comp_inter_probs, sizeof(Base->CompInter));
   memcpy(Base->SingleRef, vcodec_vp9_single_ref_probs, sizeof(Base->SingleRef));
   memcpy(Base->CompRef, vcodec_vp9_comp_ref_probs, sizeof(Base->CompRef));
   memcpy(Base->YMode, vcodec_vp9_y_mode_probs, sizeof(Base->YMode));
   memcpy(Base->Partition, vcodec_vp9_partition_probs, sizeof(Base->Partition));
   Base->Mv = vcodec_vp9_mv_probs;
   for (Tx = 0u; Tx < 4u; Tx++) {
      for (Plane = 0u; Plane < 2u; Plane++) {
         for (Ref = 0u; Ref < 2u; Ref++) {
            memcpy(Base->Coef[Tx][Plane][Ref],
                   vp9_coef_tables[Tx] + (Plane * 2u + Ref) * 108u,
                   6u * 6u * 3u);
         }
      }
   }
}

/* 运动矢量的结果整份装上基准值：字段次序与码流（差分表的运动矢量段）
 * 相同。 */
static void
mv_fill_from_base (VCODEC_VP9_HDR_MV *Dst, const VCODEC_VP9_MV_PROBS *B)
{
   uint32_t k, I, J;

   for (k = 0u; k < 3u; k++) {
      Dst->Joint[k].Update = 0u;
      Dst->Joint[k].Raw = 0u;
      Dst->Joint[k].Prob = B->Joint[k];
   }
   for (I = 0u; I < 2u; I++) {
      VCODEC_VP9_HDR_MV_COMPONENT *C = &Dst->Comp[I];
      const VCODEC_VP9_MV_COMPONENT *O = &B->Comp[I];

      C->Sign.Update = 0u;
      C->Sign.Raw = 0u;
      C->Sign.Prob = O->Sign;
      for (J = 0u; J < 10u; J++) {
         C->Classes[J].Update = 0u;
         C->Classes[J].Raw = 0u;
         C->Classes[J].Prob = O->Classes[J];
      }
      C->Class0.Update = 0u;
      C->Class0.Raw = 0u;
      C->Class0.Prob = O->Class0;
      for (J = 0u; J < 10u; J++) {
         C->Bits[J].Update = 0u;
         C->Bits[J].Raw = 0u;
         C->Bits[J].Prob = O->Bits[J];
      }
      for (J = 0u; J < 2u; J++) {
         for (k = 0u; k < 3u; k++) {
            C->Class0Fp[J][k].Update = 0u;
            C->Class0Fp[J][k].Raw = 0u;
            C->Class0Fp[J][k].Prob = O->Class0Fp[J][k];
         }
      }
      for (k = 0u; k < 3u; k++) {
         C->Fp[k].Update = 0u;
         C->Fp[k].Raw = 0u;
         C->Fp[k].Prob = O->Fp[k];
      }
      C->Class0Hp.Update = 0u;
      C->Class0Hp.Raw = 0u;
      C->Class0Hp.Prob = O->Class0Hp;
      C->Hp.Update = 0u;
      C->Hp.Raw = 0u;
      C->Hp.Prob = O->Hp;
   }
}

/* 结果整份装上基准值：未读、未更新的项与基准相同（更新标志 0、原始值
 * 0）。 */
static void
out_fill_from_base (VCODEC_VP9_HDR *Out, const VCODEC_VP9_HDR_BASE *B)
{
   uint32_t Tx, Plane, Ref, Band, Ctx, Node, k, I, J;

   for (Ctx = 0u; Ctx < 2u; Ctx++) {
      for (Node = 0u; Node < 1u; Node++) {
         Out->Tx8x8[Ctx][Node].Update = 0u;
         Out->Tx8x8[Ctx][Node].Raw = 0u;
         Out->Tx8x8[Ctx][Node].Prob = B->Tx8x8[Ctx][Node];
      }
      for (Node = 0u; Node < 2u; Node++) {
         Out->Tx16x16[Ctx][Node].Update = 0u;
         Out->Tx16x16[Ctx][Node].Raw = 0u;
         Out->Tx16x16[Ctx][Node].Prob = B->Tx16x16[Ctx][Node];
      }
      for (Node = 0u; Node < 3u; Node++) {
         Out->Tx32x32[Ctx][Node].Update = 0u;
         Out->Tx32x32[Ctx][Node].Raw = 0u;
         Out->Tx32x32[Ctx][Node].Prob = B->Tx32x32[Ctx][Node];
      }
   }
   for (k = 0u; k < 3u; k++) {
      Out->Skip[k].Update = 0u;
      Out->Skip[k].Raw = 0u;
      Out->Skip[k].Prob = B->Skip[k];
   }
   for (Tx = 0u; Tx < 4u; Tx++) {
      for (Plane = 0u; Plane < 2u; Plane++) {
         for (Ref = 0u; Ref < 2u; Ref++) {
            for (Band = 0u; Band < 6u; Band++) {
               for (Ctx = 0u; Ctx < 6u; Ctx++) {
                  for (Node = 0u; Node < 3u; Node++) {
                     Out->Coef[Tx][Plane][Ref][Band][Ctx][Node].Update = 0u;
                     Out->Coef[Tx][Plane][Ref][Band][Ctx][Node].Raw = 0u;
                     Out->Coef[Tx][Plane][Ref][Band][Ctx][Node].Prob =
                        B->Coef[Tx][Plane][Ref][Band][Ctx][Node];
                  }
               }
            }
         }
      }
   }
   /* 帧间各组：帧内帧（关键帧与 intra_only）不读，全部停在基准值。 */
   for (I = 0u; I < 7u; I++) {
      for (J = 0u; J < 3u; J++) {
         Out->InterMode[I][J].Update = 0u;
         Out->InterMode[I][J].Raw = 0u;
         Out->InterMode[I][J].Prob = B->InterMode[I][J];
      }
   }
   for (I = 0u; I < 4u; I++) {
      for (J = 0u; J < 2u; J++) {
         Out->InterpFilter[I][J].Update = 0u;
         Out->InterpFilter[I][J].Raw = 0u;
         Out->InterpFilter[I][J].Prob = B->InterpFilter[I][J];
      }
   }
   for (I = 0u; I < 4u; I++) {
      Out->IntraInter[I].Update = 0u;
      Out->IntraInter[I].Raw = 0u;
      Out->IntraInter[I].Prob = B->IntraInter[I];
   }
   for (I = 0u; I < 5u; I++) {
      Out->CompInter[I].Update = 0u;
      Out->CompInter[I].Raw = 0u;
      Out->CompInter[I].Prob = B->CompInter[I];
      Out->CompRef[I].Update = 0u;
      Out->CompRef[I].Raw = 0u;
      Out->CompRef[I].Prob = B->CompRef[I];
      for (J = 0u; J < 2u; J++) {
         Out->SingleRef[I][J].Update = 0u;
         Out->SingleRef[I][J].Raw = 0u;
         Out->SingleRef[I][J].Prob = B->SingleRef[I][J];
      }
   }
   for (I = 0u; I < 4u; I++) {
      for (J = 0u; J < 9u; J++) {
         Out->YMode[I][J].Update = 0u;
         Out->YMode[I][J].Raw = 0u;
         Out->YMode[I][J].Prob = B->YMode[I][J];
      }
   }
   for (I = 0u; I < 16u; I++) {
      for (J = 0u; J < 3u; J++) {
         Out->Partition[I][J].Update = 0u;
         Out->Partition[I][J].Raw = 0u;
         Out->Partition[I][J].Prob = B->Partition[I][J];
      }
   }
   mv_fill_from_base(&Out->Mv, &B->Mv);
}

/* 读一项差分更新并落进结果；Out 省略时只读不写。 */
static void
update_item (VCODEC_VP9_HDR_READER *R, VCODEC_VP9_HDR_PROB *Item,
             uint32_t Old)
{
   uint32_t Raw = 0u;
   uint32_t Updated = 0u;
   uint32_t New = vcodec_vp9_hdr_diff_update(R, Old, &Raw, &Updated);

   if (Item != NULL) {
      Item->Update = (uint8_t)Updated;
      Item->Raw = (uint8_t)Raw;
      Item->Prob = (uint8_t)New;
   }
}

/* 读一项运动矢量概率更新并落进结果：不走映射，Prob 存 (7 位 << 1) | 1
 * 的绝对值，Raw 恒 0。Item 省略时只读不写。 */
static void
mv_update_item (VCODEC_VP9_HDR_READER *R, VCODEC_VP9_HDR_PROB *Item,
                uint32_t Old)
{
   uint32_t Updated = 0u;
   uint32_t New = vcodec_vp9_hdr_mv_update(R, Old, &Updated);

   if (Item != NULL) {
      Item->Update = (uint8_t)Updated;
      Item->Raw = 0u;
      Item->Prob = (uint8_t)New;
   }
}

uint32_t
vcodec_vp9_hdr_parse (const VCODEC_VP9_HDR_INPUT *In,
                      const VCODEC_VP9_HDR_BASE *Base, VCODEC_VP9_HDR *Out,
                      VCODEC_LAYOUT_ERROR *Err)
{
   VCODEC_VP9_HDR_READER R;
   VCODEC_VP9_HDR_BASE LocalBase;
   const VCODEC_VP9_HDR_BASE *B;
   uint32_t MaxTx;
   uint32_t Tx, Plane, Ref, Band, Ctx, Node, k, I, J;
   uint32_t RefMode;
   uint32_t Ret;

   if (Err != NULL) {
      Err->Code = VCODEC_VP9_HDR_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }
   if (In == NULL)
      return reject(Err, VCODEC_VP9_HDR_REJ_POINTER, "input", 0u);
   if (In->Data == NULL)
      return reject(Err, VCODEC_VP9_HDR_REJ_POINTER, "data", 0u);
   if (In->Size == 0u)
      return reject(Err, VCODEC_VP9_HDR_REJ_SIZE, "size", In->Size);

   /* 标志类参数（IntraOnly、AllowHighPrecisionMv、RefSignBias）按"非 0
    * 为真"归一：判断只看是否为 0，入参给 0、1 之外的值同样成立。插值滤
    * 波不是标志，是非压缩头带来的 3 位字段，只收 0～4，保留值 5～7 按原
    * 因拒绝。 */
   if (In->InterpFilter > VCODEC_VP9_INTERP_SWITCHABLE)
      return reject(Err, VCODEC_VP9_HDR_REJ_FILTER, "interp_filter",
                    In->InterpFilter);

   if (Base != NULL) {
      B = Base;
   } else {
      vcodec_vp9_hdr_base_default(&LocalBase);
      B = &LocalBase;
   }
   if (Out != NULL) {
      out_fill_from_base(Out, B);
      Out->TxMode = VCODEC_VP9_TX_ONLY_4X4;
      Out->TxProbsRead = 0u;
      Out->InterpProbsRead = 0u;
      Out->ReferenceMode = VCODEC_VP9_REF_SINGLE;
      for (Tx = 0u; Tx < 4u; Tx++)
         Out->CoefUpdate[Tx] = 0u;
   }

   Ret = vcodec_vp9_hdr_reader_init(&R, In->Data, In->Size, NULL);
   if (Ret != VCODEC_VP9_HDR_OK)
      return Ret;

   /* 首位是标记位，非 0 的码流不是压缩头。 */
   if (vcodec_vp9_hdr_read_bit(&R) != 0u)
      return reject(Err, VCODEC_VP9_HDR_REJ_MARKER, "marker", 1u);

   /* 变换模式：无损帧不读，固定 ONLY_4X4；否则 2 位，32×32 档之后再跟
    * 一位区分固定 32×32 与逐块选择。TX_MODE_SELECT 的系数档仍是 32×32。 */
   if (In->Lossless != 0u) {
      MaxTx = 0u;
   } else {
      uint32_t TxMode = vcodec_vp9_hdr_read_literal(&R, 2);

      if (TxMode == VCODEC_VP9_TX_ALLOW_32X32)
         TxMode += vcodec_vp9_hdr_read_bit(&R);
      if (Out != NULL)
         Out->TxMode = TxMode;
      MaxTx = (TxMode < VCODEC_VP9_TX_ALLOW_32X32) ? TxMode
                                                   : VCODEC_VP9_TX_ALLOW_32X32;

      /* 变换概率的差分只随逐块选择出现；次序 8×8、16×16、32×32。 */
      if (TxMode == VCODEC_VP9_TX_MODE_SELECT) {
         if (Out != NULL)
            Out->TxProbsRead = 1u;
         for (Ctx = 0u; Ctx < 2u; Ctx++)
            for (Node = 0u; Node < 1u; Node++)
               update_item(&R, Out != NULL ? &Out->Tx8x8[Ctx][Node] : NULL,
                           B->Tx8x8[Ctx][Node]);
         for (Ctx = 0u; Ctx < 2u; Ctx++)
            for (Node = 0u; Node < 2u; Node++)
               update_item(&R, Out != NULL ? &Out->Tx16x16[Ctx][Node] : NULL,
                           B->Tx16x16[Ctx][Node]);
         for (Ctx = 0u; Ctx < 2u; Ctx++)
            for (Node = 0u; Node < 3u; Node++)
               update_item(&R, Out != NULL ? &Out->Tx32x32[Ctx][Node] : NULL,
                           B->Tx32x32[Ctx][Node]);
      }
   }

   /* 系数概率：不大于本帧最大档的各档先读一个更新标志，更新时按平面、
    * 参考、频带、上下文、节点逐项差分；第 0 频带只有 3 个上下文。 */
   for (Tx = 0u; Tx <= MaxTx; Tx++) {
      uint32_t Flag = vcodec_vp9_hdr_read_bit(&R);

      if (Out != NULL)
         Out->CoefUpdate[Tx] = Flag;
      if (Flag != 0u) {
         for (Plane = 0u; Plane < 2u; Plane++) {
            for (Ref = 0u; Ref < 2u; Ref++) {
               for (Band = 0u; Band < 6u; Band++) {
                  uint32_t CtxCount = (Band == 0u) ? 3u : 6u;

                  for (Ctx = 0u; Ctx < CtxCount; Ctx++) {
                     for (Node = 0u; Node < 3u; Node++) {
                        update_item(&R,
                                    Out != NULL
                                       ? &Out->Coef[Tx][Plane][Ref][Band][Ctx][Node]
                                       : NULL,
                                    B->Coef[Tx][Plane][Ref][Band][Ctx][Node]);
                     }
                  }
               }
            }
         }
      }
   }

   /* skip 概率：3 个上下文逐项差分，随后帧内帧结束、帧间帧继续读后半。 */
   for (k = 0u; k < 3u; k++)
      update_item(&R, Out != NULL ? &Out->Skip[k] : NULL, B->Skip[k]);

   /*
    * 帧间各项：关键帧与 intra_only 帧没有这一段（In->IntraOnly 非 0 时
    * 整段不读），结果整份停在基准值。次序照 read_compressed_header 的帧
    * 间分支。
    */
   if (In->IntraOnly == 0u) {
      /* 帧间模式概率：7 个上下文 × 3 节点。 */
      for (I = 0u; I < 7u; I++) {
         for (J = 0u; J < 3u; J++) {
            update_item(&R, Out != NULL ? &Out->InterMode[I][J] : NULL,
                        B->InterMode[I][J]);
         }
      }

      /* 插值滤波概率：非压缩头给了可切换（4）才有，4 个上下文 × 2 节点。 */
      if (In->InterpFilter == VCODEC_VP9_INTERP_SWITCHABLE) {
         if (Out != NULL)
            Out->InterpProbsRead = 1u;
         for (I = 0u; I < 4u; I++) {
            for (J = 0u; J < 2u; J++) {
               update_item(&R, Out != NULL ? &Out->InterpFilter[I][J] : NULL,
                           B->InterpFilter[I][J]);
            }
         }
      }

      /* 帧内/帧间概率：4 个上下文。 */
      for (I = 0u; I < 4u; I++)
         update_item(&R, Out != NULL ? &Out->IntraInter[I] : NULL,
                     B->IntraInter[I]);

      /* 参考方式：复合参考只在 GOLDEN、ALTREF 的符号偏置与 LAST 不同时
       * 允许；允许时读一位，为 1 再读一位区分纯复合与选择；不允许时不
       * 读、固定单参考。 */
      RefMode = VCODEC_VP9_REF_SINGLE;
      if (In->RefSignBias[1] != In->RefSignBias[0] ||
          In->RefSignBias[2] != In->RefSignBias[0]) {
         RefMode = vcodec_vp9_hdr_read_bit(&R);
         if (RefMode != 0u)
            RefMode += vcodec_vp9_hdr_read_bit(&R);
         if (Out != NULL)
            Out->ReferenceMode = RefMode;
      }

      /* 参考方式的概率按方式取舍：复合运动概率只随选择方式；单参考概率
       * 除纯复合外都读；复合参考概率除纯单参考外都读。 */
      if (RefMode == VCODEC_VP9_REF_SELECT) {
         for (I = 0u; I < 5u; I++)
            update_item(&R, Out != NULL ? &Out->CompInter[I] : NULL,
                        B->CompInter[I]);
      }
      if (RefMode != VCODEC_VP9_REF_COMPOUND) {
         for (I = 0u; I < 5u; I++) {
            for (J = 0u; J < 2u; J++) {
               update_item(&R, Out != NULL ? &Out->SingleRef[I][J] : NULL,
                           B->SingleRef[I][J]);
            }
         }
      }
      if (RefMode != VCODEC_VP9_REF_SINGLE) {
         for (I = 0u; I < 5u; I++)
            update_item(&R, Out != NULL ? &Out->CompRef[I] : NULL,
                        B->CompRef[I]);
      }

      /* y 模式概率：4 个块组 × 9 节点。 */
      for (I = 0u; I < 4u; I++) {
         for (J = 0u; J < 9u; J++) {
            update_item(&R, Out != NULL ? &Out->YMode[I][J] : NULL,
                        B->YMode[I][J]);
         }
      }

      /* 分割概率：16 个上下文（8×8 组在前）× 3 节点。 */
      for (I = 0u; I < 16u; I++) {
         for (J = 0u; J < 3u; J++) {
            update_item(&R, Out != NULL ? &Out->Partition[I][J] : NULL,
                        B->Partition[I][J]);
         }
      }

      /* 运动矢量概率：联合 3 项，两个分量各符号 1、类别树 10、类别 0 一
       * 项、高位逐位 10、类别 0 小数位 2×3、小数位 3，最后高精度两位只
       * 随非压缩头给的允许标志。 */
      for (k = 0u; k < 3u; k++)
         mv_update_item(&R, Out != NULL ? &Out->Mv.Joint[k] : NULL,
                        B->Mv.Joint[k]);
      for (I = 0u; I < 2u; I++) {
         mv_update_item(&R,
                        Out != NULL ? &Out->Mv.Comp[I].Sign : NULL,
                        B->Mv.Comp[I].Sign);
         for (J = 0u; J < 10u; J++)
            mv_update_item(&R,
                           Out != NULL ? &Out->Mv.Comp[I].Classes[J] : NULL,
                           B->Mv.Comp[I].Classes[J]);
         mv_update_item(&R, Out != NULL ? &Out->Mv.Comp[I].Class0 : NULL,
                        B->Mv.Comp[I].Class0);
         for (J = 0u; J < 10u; J++)
            mv_update_item(&R, Out != NULL ? &Out->Mv.Comp[I].Bits[J] : NULL,
                           B->Mv.Comp[I].Bits[J]);
      }
      for (I = 0u; I < 2u; I++) {
         for (J = 0u; J < 2u; J++) {
            for (k = 0u; k < 3u; k++) {
               mv_update_item(&R,
                              Out != NULL ?
                                 &Out->Mv.Comp[I].Class0Fp[J][k] : NULL,
                              B->Mv.Comp[I].Class0Fp[J][k]);
            }
         }
         for (k = 0u; k < 3u; k++) {
            mv_update_item(&R, Out != NULL ? &Out->Mv.Comp[I].Fp[k] : NULL,
                           B->Mv.Comp[I].Fp[k]);
         }
      }
      if (In->AllowHighPrecisionMv != 0u) {
         for (I = 0u; I < 2u; I++) {
            mv_update_item(&R, Out != NULL ? &Out->Mv.Comp[I].Class0Hp : NULL,
                           B->Mv.Comp[I].Class0Hp);
            mv_update_item(&R, Out != NULL ? &Out->Mv.Comp[I].Hp : NULL,
                           B->Mv.Comp[I].Hp);
         }
      }
   }

   if (vcodec_vp9_hdr_reader_error(&R) != 0u)
      return reject(Err, VCODEC_VP9_HDR_REJ_RANGE, "size", In->Size);

   return VCODEC_VP9_HDR_OK;
}
